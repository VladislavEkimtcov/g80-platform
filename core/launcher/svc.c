/* svc.c — services (spec 30 §10, launcher 1.6.0): an app's small companion process, declared in its
 * app.json as "service": {"exec": "bin/<x>"}, started by the launcher once it is ready (never before the
 * shell has its "ready": spec 10 M0) and whenever a card with such an app appears.
 *
 * A service runs as the apps do (same user, same environment, its own process group, SIGKILLed when the
 * launcher dies) but holds nothing on its medium while it only runs: cwd "/", stderr in RAM
 * (/tmp/g80svc-<id>.err, 256 KB cap), so a pulled card can always be unmounted, and the medium is not made
 * writable for it. It talks g80svc/1 on fd 3 and may ask for exactly these things:
 *   open        open its own app (never interrupts a game or the owner's screen in Apps; "open driver" may)
 *   rw / ro     its medium writable for a short write (granted at most 10 s), then read-only again
 *   audio ...   the car's sound (audio.c)
 *   keys ...    buttons of the wheel (keys.c)
 * Exit 0 = done (not restarted). Any other end = restarted after 2, 4, 8, 16, 32 s; after 5 restarts in one
 * launcher run (one boot) it is left off, logged, and shown on Settings. Nothing here blocks or waits. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "launcher.h"
#include "g80app.h"

extern char **environ;

#define T_FIRST_MS     1000           /* first starts: this long after the launcher's ready */
#define T_BACKOFF_MS   2000           /* restart n waits T_BACKOFF_MS << (n - 1): 2, 4, 8, 16, 32 s */
#define T_BACKOFF_MAX  60000
#define MAX_RESTARTS   5              /* per service per launcher run (= per boot) */
#define T_RW_WAIT_MS   4000           /* an rw request is answered within this (the helper's 3 s + slack) */
#define T_RW_HOLD_MS   10000          /* a granted rw is taken back after this */
#define T_OPEN_GAP_MS  2000           /* open requests closer than this: "busy too-soon" */
#define T_EOF_MS       1000           /* a service without its line that has the sound: this long to end by itself */
#define T_CAP_MS       2000           /* stderr cap check */
#define MAX_LOG_LINES  200            /* lines a service may put into launcher.log per run */
#define ERR_CAP        (256 * 1024)
#define MAX_ENV        256

enum { SV_FREE = 0, SV_WAIT, SV_RUN, SV_DONE, SV_OFF };

typedef struct service {
    int used;
    manifest m;                       /* copy of the app's manifest at discovery */
    int state;
    pid_t pid;                        /* > 0 while the process is not reaped */
    chan ch;
    uint64_t t_start;                 /* SV_WAIT: not before */
    int stopping, termed, killed;     /* quit sent; TERM / KILL done */
    int held;                         /* appop.c deletes its files: not started until released */
    int removed;                      /* its app or card is gone: the slot is freed on reap */
    uint64_t t_term, t_kill;
    int runs;                         /* starts of this entry (G80_SERVICE_RUN) */
    int rw;                           /* 0 none, 1 asked, 2 granted (1 and 2 hold a medium ref) */
    int rw_tried;
    uint64_t t_rw;                    /* asked: answer deadline; granted: hold deadline */
    uint64_t t_open_next;
    uint64_t t_eof;                   /* it closed its line with the sound in its hands: killed at this time */
    int nlog;
    char errpath[600];
} service;

static service S[L_MAX_SVC];
static struct { char id[33]; int restarts; } budget[L_MAX_APPS];
static uint64_t t_first;              /* first-start time (0 until the launcher sent ready) */
static uint64_t t_cap;
static int all_stopped;               /* launcher quitting: nothing is started any more */

#define NEXT(t) do { if ((t) < next) next = (t); } while (0)

static int *restarts_of(const char *id)
{
    int i, free_i = -1;
    for (i = 0; i < L_MAX_APPS; i++) {
        if (budget[i].id[0] && !strcmp(budget[i].id, id)) return &budget[i].restarts;
        if (!budget[i].id[0] && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = 0;
    snprintf(budget[free_i].id, sizeof budget[free_i].id, "%s", id);
    budget[free_i].restarts = 0;
    return &budget[free_i].restarts;
}

static void describe(int st, char *out, size_t n)
{
    if (WIFEXITED(st)) snprintf(out, n, "exit=%d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st)) snprintf(out, n, "signal=%d", WTERMSIG(st));
    else snprintf(out, n, "status=%d", st);
}

static void sig_svc(service *s, int sig, const char *name)
{
    if (s->pid <= 0) return;
    if (kill(-s->pid, sig) != 0 && errno == ESRCH) kill(s->pid, sig);
    trace("svc-signal %s %s", s->m.id, name);
}

static void reply(service *s, const char *line)
{
    if (s->ch.fd < 0) return;
    trace("V> %s %s", s->m.id, line);
    if (chan_send(&s->ch, line) != 0) g80_log("service %s: send failed: %.40s", s->m.id, line);
}

/* svc_log: a line from (or about) a service into launcher.log, at most MAX_LOG_LINES per run. */
static void svc_log(service *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void svc_log(service *s, const char *fmt, ...)
{
    char buf[480];
    va_list ap;
    if (s->nlog > MAX_LOG_LINES) return;
    if (s->nlog++ == MAX_LOG_LINES) { g80_log("service %s: more log lines dropped (this run)", s->m.id); return; }
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g80_log("service %s: %s", s->m.id, buf);
}

static void rw_drop(service *s)
{
    if (!s->rw) return;
    s->rw = 0;
    media_unref(s->m.root);
    trace("svc-ro %s", s->m.id);
}

static void free_slot(service *s)
{
    chan_close(&s->ch);
    memset(s, 0, sizeof *s);
    s->ch.fd = -1;
}

static void stop(service *s, const char *why, unsigned term_ms, unsigned kill_ms)
{
    uint64_t now = now_ms();
    if (s->pid <= 0 || s->stopping) return;
    g80_log("service %s: stop (%s)", s->m.id, why);
    trace("svc-stop %s %s", s->m.id, why);
    reply(s, "quit");
    if (s->ch.fd >= 0) chan_flush(&s->ch);
    s->stopping = 1;
    s->t_term = now + term_ms;
    s->t_kill = now + kill_ms;
}

/* err_tail: the last bytes of a crashed service's stderr into launcher.log (one line). */
static void err_tail(service *s)
{
    char buf[601];
    int fd, i;
    off_t size;
    ssize_t r;
    if (!s->errpath[0] || (fd = open(s->errpath, O_RDONLY | O_NONBLOCK)) < 0) return;
    size = lseek(fd, 0, SEEK_END);
    if (size > 0) {
        lseek(fd, size > 600 ? size - 600 : 0, SEEK_SET);
        r = read(fd, buf, sizeof buf - 1);
        if (r > 0) {
            buf[r] = 0;
            for (i = 0; i < r; i++) if ((unsigned char)buf[i] < 0x20 || buf[i] == 0x7f) buf[i] = ' ';
            g80_log("service %s: stderr ends: %s", s->m.id, buf);
        }
    }
    close(fd);
}

/* ---------------------------------------------------------------- spawning */

static void spawn(service *s)
{
    const manifest *m = &s->m;
    int sv[2] = { -1, -1 }, ne = 0, i, nalloc = 0;
    char *envp[MAX_ENV + 32], *argv[2], *allocd[M_MAX_ENV];
    char exe[1024], datadir[1024], hl[1024], tmpd[512];
    char e_id[64], e_dir[1100], e_data[1100], e_lang[32], e_log[1100], e_font[600], e_hl[1100];
    char e_home[1100], e_tmp[1100], e_run[48];
    const char *t = getenv("G80_SVC_TMP");
    pid_t pid, parent;

    if (!media_find(m->root)) { s->state = SV_DONE; return; }
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        g80_log("service %s: socketpair: %s (retry in 5 s)", m->id, strerror(errno));
        s->t_start = now_ms() + 5000;
        return;
    }
    fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    snprintf(exe, sizeof exe, "%s/%s", m->dir, m->svc_exec);
    snprintf(datadir, sizeof datadir, "%s/Documents/%s", m->root, m->id);
    snprintf(tmpd, sizeof tmpd, "%s", t && *t ? t : G.headless ? G.hl_dir : "/tmp");
    snprintf(s->errpath, sizeof s->errpath, "%s/g80svc-%s.err", tmpd, m->id);
    argv[0] = (char *)m->svc_exec;
    argv[1] = NULL;

    for (i = 0; environ && environ[i] && ne < MAX_ENV; i++) {
        const char *e = environ[i];
        int j, over = 0;
        if (!host_env_keep(e)) continue;
        if (!strncmp(e, "DISPLAY=", 8) && G.headless) continue;
        for (j = 0; j < m->nenv; j++) {
            size_t kl = strlen(m->env_k[j]);
            if (!strncmp(e, m->env_k[j], kl) && e[kl] == '=') over = 1;
        }
        if (!over) envp[ne++] = (char *)e;
    }
    if (G.headless) {
        snprintf(hl, sizeof hl, "%s/svc-%s", G.hl_dir, m->id);
        host_mkdir_p(hl);
        snprintf(e_hl, sizeof e_hl, "G80_HEADLESS=%s", hl);
        envp[ne++] = e_hl;
    }
    snprintf(e_id, sizeof e_id, "G80_APP_ID=%s", m->id);
    snprintf(e_dir, sizeof e_dir, "G80_APP_DIR=%s", m->dir);
    snprintf(e_data, sizeof e_data, "G80_DATA_DIR=%s", datadir);
    snprintf(e_lang, sizeof e_lang, "G80_LANG=%s", G.lang);
    snprintf(e_log, sizeof e_log, "G80_LOG_DIR=%s", datadir);
    snprintf(e_home, sizeof e_home, "HOME=%s", datadir);
    snprintf(e_tmp, sizeof e_tmp, "TMPDIR=%s", tmpd);   /* RAM: a service writes to its card only after "rw" */
    snprintf(e_run, sizeof e_run, "G80_SERVICE_RUN=%d", s->runs + 1);
    envp[ne++] = e_id; envp[ne++] = e_dir; envp[ne++] = e_data; envp[ne++] = e_lang; envp[ne++] = e_log;
    envp[ne++] = e_home; envp[ne++] = e_tmp; envp[ne++] = "G80_SERVICE=1"; envp[ne++] = e_run;
    envp[ne++] = "G80_AUDIO=1";      /* it may ask for the car's sound (spec 30 §11) */
    envp[ne++] = "G80_KEYS=1";       /* and for buttons (§12) */
    if (G.font_dir[0]) { snprintf(e_font, sizeof e_font, "G80_FONT_DIR=%s", G.font_dir); envp[ne++] = e_font; }
    for (i = 0; i < m->nenv; i++) {
        char *kv;
        size_t kvn = strlen(m->env_k[i]) + strlen(m->env_v[i]) + 2;
        if (!strcmp(m->env_k[i], "HOME") || !strcmp(m->env_k[i], "TMPDIR")) continue;
        kv = malloc(kvn);
        if (!kv) continue;
        snprintf(kv, kvn, "%s=%s", m->env_k[i], m->env_v[i]);
        envp[ne++] = kv;
        allocd[nalloc++] = kv;
    }
    envp[ne] = NULL;

    parent = getpid();
    (void)parent;   /* used on Linux only (PDEATHSIG race check) */
    pid = fork();
    if (pid == 0) {
        struct sigaction sa;
        sigset_t none;
        int fd, maxfd;
        setpgid(0, 0);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);   /* nothing from the card outlives the launcher (spec 70) */
        if (getppid() != parent) _exit(127);
#endif
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &sa, NULL);
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (chdir("/") != 0) _exit(127);    /* no cwd on the card: a pulled card can always be unmounted */
        fd = open("/dev/null", O_RDONLY);
        if (fd >= 0 && fd != 0) { dup2(fd, 0); close(fd); }
        fd = open(s->errpath, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
        if (fd < 0) fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        if (sv[1] != 3) { dup2(sv[1], 3); close(sv[1]); }
        fcntl(3, F_SETFD, 0);
        maxfd = (int)sysconf(_SC_OPEN_MAX);
        if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
        for (fd = 4; fd < maxfd; fd++) close(fd);
        execve(exe, argv, envp);
        _exit(127);
    }
    for (i = 0; i < nalloc; i++) free(allocd[i]);
    close(sv[1]);
    if (pid < 0) {
        close(sv[0]);
        g80_log("service %s: fork: %s (retry in 5 s)", m->id, strerror(errno));
        s->t_start = now_ms() + 5000;
        return;
    }
    setpgid(pid, pid);
    s->pid = pid;
    s->runs++;
    s->state = SV_RUN;
    s->stopping = s->termed = s->killed = 0;
    s->nlog = 0;
    s->rw = 0;
    chan_init(&s->ch, sv[0]);
    g80_log("service %s: start %d from %s pid %d", m->id, s->runs, m->root, (int)pid);
    trace("svc-spawn %s %d", m->id, s->runs);
    {
        char line[48];
        snprintf(line, sizeof line, "hello g80svc/1 %d", s->runs);
        reply(s, line);
    }
}

/* ---------------------------------------------------------------- requests */

static void rw_fail(service *s, const char *why)
{
    char line[64];
    snprintf(line, sizeof line, "rw-fail %s", why);
    svc_log(s, "rw refused: %s", why);
    if (media_find(s->m.root)) rw_drop(s);
    else s->rw = 0;
    reply(s, line);
}

/* rw_step: move an asked rw forward (called on the request and from the timers). */
static void rw_step(service *s, uint64_t now)
{
    medium *md;
    if (s->rw != 1) return;
    md = media_find(s->m.root);
    if (!md) { s->rw = 0; reply(s, "rw-fail gone"); return; }
    if (md->helper) {                    /* a remount runs, maybe the one back to ro: what md->ro says now is about to change */
        if (now >= s->t_rw) rw_fail(s, "timeout");
    } else if (!md->ro) {
        s->rw = 2;
        s->t_rw = now + T_RW_HOLD_MS;
        svc_log(s, "rw granted on %s", md->mp);
        trace("svc-rw %s", s->m.id);
        reply(s, "rw-ok");
    } else if (!s->rw_tried) {
        s->rw_tried = 1;
        media_start_rw(md);
        if (!md->helper) rw_fail(s, "no-helper");
    } else {
        rw_fail(s, "read-only");
    }
}

static void req_rw(service *s)
{
    if (s->rw == 2) { reply(s, "rw-ok"); return; }   /* the hold is not extended: ro, then rw again */
    if (s->rw == 1) return;                         /* the answer comes */
    if (!media_find(s->m.root)) { reply(s, "rw-fail gone"); return; }
    media_ref(s->m.root);                           /* no ro return while asked / granted */
    s->rw = 1;
    s->rw_tried = 0;
    s->t_rw = now_ms() + T_RW_WAIT_MS;
    rw_step(s, now_ms());
}

static void open_busy(service *s, const char *why)
{
    char line[64];
    snprintf(line, sizeof line, "busy %s", why);
    svc_log(s, "open dropped: %s", why);
    reply(s, line);
}

/* req_open: "open" = open the service's own app. The owner is not interrupted: an app in front that would lose
 * something (a game, CarPlay), its menu, Settings / a dialog on the screen, or an open already starting = busy,
 * dropped (the service may ask again later). An app whose own service runs on (a music player) only loses its
 * screen, a parked one goes to the side (spec 30 §5.5). driver ("open driver"): the driver tapped something of
 * this app elsewhere in the car, so whatever is open makes room. Apps in the background: the app opens there
 * and Apps asks the shell for the front (want-fg). */
static void req_open(service *s, int driver)
{
    uint64_t now = now_ms();
    hosted *a = &G.app;
    int own = a->active && !strcmp(a->m.id, s->m.id) && !strcmp(a->m.root, s->m.root), k;
    int side = host_on_side(s->m.id, s->m.root), other = a->active && !own;
    long mb;
    char why[64];

    if (now < s->t_open_next) { open_busy(s, "too-soon"); return; }
    s->t_open_next = now + T_OPEN_GAP_MS;
    if (G.quitting || G.screen == SCR_OFF) { open_busy(s, "off"); return; }
    if (other && !a->parked && !driver && !host_coverable()) { snprintf(why, sizeof why, "app %s", a->m.id); open_busy(s, why); return; }
    if (own && a->menu) { open_busy(s, "menu"); return; }
    if (own && !a->parked) {
        if (!G.fg) shell_send("want-fg");
        svc_log(s, "open: already open%s", G.fg ? "" : " (asked the shell for the front)");
        reply(s, "ok already");
        return;
    }
    if (G.fg && !(other && !a->parked) && (G.screen != SCR_GRID || G.confirm || G.app_menu)) { open_busy(s, "screen"); return; }
    if (!own && media_pending()) { open_busy(s, "starting"); return; }
    for (k = 0; k < G.napps; k++)
        if (!strcmp(G.apps[k].id, s->m.id) && !strcmp(G.apps[k].root, s->m.root)) break;
    if (!own && k == G.napps) { svc_log(s, "open refused: app not listed"); reply(s, "refused gone"); return; }
    if (other && !a->parked) {
        mb = host_free_mb();
        if (!side && mb >= 0 && mb < G.apps[k].min_free_mb) { svc_log(s, "open refused (memory)"); reply(s, "refused"); return; }
        svc_log(s, "open: %s makes room", a->m.id);
        if (a->m.resident) host_park("another app comes");
        else host_close(driver ? "another app opened" : "another app opened, its service runs on", 0, 2000, 4000);
    }
    if (!G.fg && G.screen != SCR_GRID) { G.confirm = 0; ui_set_screen(SCR_GRID); }
    G.app_menu = 0;
    G.confirm = 0;
    if (own) {
        host_unpark("service");
        if (!G.fg) shell_send("want-fg");
        svc_log(s, "open: unparked");
        reply(s, "ok unparked");
        return;
    }
    if (host_open(k) != 0) { svc_log(s, "open refused (memory or card)"); reply(s, "refused"); return; }
    if (!G.fg) shell_send("want-fg");
    svc_log(s, "open: %s %s%s", s->m.id, side ? "back from the side" : "opened", G.fg ? "" : " in the background (asked the shell for the front)");
    reply(s, side ? "ok unparked" : "ok opened");
}

static void on_line(void *ud, const char *line)
{
    service *s = ud;
    trace("V< %s %s", s->m.id, line);
    if (!strcmp(line, "open")) req_open(s, 0);
    else if (!strcmp(line, "open driver")) req_open(s, 1);
    else if (!strcmp(line, "rw")) req_rw(s);
    else if (!strcmp(line, "ro")) { if (s->rw) { svc_log(s, "ro"); rw_drop(s); } reply(s, "ro-ok"); }
    else if (!strncmp(line, "audio ", 6)) { if (audio_line((int)(s - S), line + 6) != 0) svc_log(s, "unknown line: %.60s", line); }
    else if (!strncmp(line, "keys ", 5)) { if (keys_line((int)(s - S), line + 5) != 0) svc_log(s, "unknown line: %.60s", line); }
    else if (!strncmp(line, "log ", 4)) svc_log(s, "%.400s", line + 4);
    else svc_log(s, "unknown line: %.60s", line);
}

/* ---------------------------------------------------------------- for audio.c and keys.c */

const char *svc_id(int slot) { return slot >= 0 && slot < L_MAX_SVC && S[slot].used ? S[slot].m.id : "-"; }
void svc_say(int slot, const char *line) { if (slot >= 0 && slot < L_MAX_SVC && S[slot].used) reply(&S[slot], line); }

int svc_seek(int slot) { return slot >= 0 && slot < L_MAX_SVC && S[slot].used && S[slot].m.svc_seek; }

void svc_kill(int slot, const char *why)
{
    service *s = &S[slot];
    if (slot < 0 || slot >= L_MAX_SVC || !s->used || s->pid <= 0) return;
    g80_log("service %s: killed: %s", s->m.id, why);
    sig_svc(s, SIGKILL, "KILL");       /* reaped as a crash: started again after a while */
}

/* ---------------------------------------------------------------- lifecycle */

void svc_sync(void)
{
    int i, k;
    for (i = 0; i < L_MAX_SVC; i++) {
        service *s = &S[i];
        if (!s->used || s->removed) continue;
        for (k = 0; k < G.napps; k++)
            if (G.apps[k].svc_exec[0] && !strcmp(G.apps[k].id, s->m.id) && !strcmp(G.apps[k].root, s->m.root)) break;
        if (k < G.napps) continue;
        if (s->pid > 0) { s->removed = 1; stop(s, "app gone", 2000, 4000); }
        else free_slot(s);
    }
    for (k = 0; k < G.napps; k++) {
        const manifest *m = &G.apps[k];
        service *s = NULL;
        if (!m->svc_exec[0]) continue;
        for (i = 0; i < L_MAX_SVC; i++)
            if (S[i].used && !S[i].removed && !strcmp(S[i].m.id, m->id) && !strcmp(S[i].m.root, m->root)) break;
        if (i < L_MAX_SVC) continue;
        for (i = 0; i < L_MAX_SVC; i++) if (!S[i].used) { s = &S[i]; break; }
        if (!s) { g80_log("service %s: no slot (at most %d services)", m->id, L_MAX_SVC); continue; }
        memset(s, 0, sizeof *s);
        s->used = 1;
        s->m = *m;
        s->ch.fd = -1;
        s->state = SV_WAIT;
        if (*restarts_of(m->id) >= MAX_RESTARTS) {
            s->state = SV_OFF;
            g80_log("service %s: left off (it was restarted %d times since the launcher started)", m->id, MAX_RESTARTS);
        }
        g80_log("service %s found on %s (%s)", m->id, m->root, m->svc_exec);
        trace("svc-new %s", m->id);
    }
}

static service *of_app(const char *id, const char *root)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++)
        if (S[i].used && !S[i].removed && !strcmp(S[i].m.id, id) && !strcmp(S[i].m.root, root)) return &S[i];
    return NULL;
}

void svc_hold(const char *id, const char *root)
{
    service *s = of_app(id, root);
    if (!s) return;
    s->held = 1;
    stop(s, "its files are being deleted", 2000, 4000);
}

void svc_release(const char *id, const char *root)
{
    service *s = of_app(id, root);
    if (!s || !s->held) return;
    s->held = 0;
    if (s->state == SV_DONE && s->pid <= 0 && !all_stopped) { s->state = SV_WAIT; s->t_start = 0; }
}

int svc_alive(const char *id, const char *root)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++)
        if (S[i].used && S[i].pid > 0 && !strcmp(S[i].m.id, id) && !strcmp(S[i].m.root, root)) return 1;
    return 0;
}

void svc_kill_root(const char *root)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++) {
        service *s = &S[i];
        if (!s->used || strcmp(s->m.root, root)) continue;
        s->rw = 0;                 /* the medium is being dropped: no unref (it would start a helper on it) */
        if (s->pid > 0) {
            g80_log("service %s: card removed, killed", s->m.id);
            if (!s->killed) sig_svc(s, SIGKILL, "KILL");
            s->killed = s->termed = s->stopping = 1;
            s->removed = 1;
        } else {
            free_slot(s);
        }
    }
}

void svc_stop_all(unsigned term_ms, unsigned kill_ms)
{
    int i;
    all_stopped = 1;
    for (i = 0; i < L_MAX_SVC; i++) {
        service *s = &S[i];
        if (!s->used) continue;
        if (s->pid > 0) stop(s, "launcher quit", term_ms, kill_ms);
        else if (s->state == SV_WAIT) s->state = SV_DONE;
    }
}

void svc_kill_all(void)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++) if (S[i].used && S[i].pid > 0) kill(-S[i].pid, SIGKILL);
}

int svc_idle(void)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++) if (S[i].used && S[i].pid > 0) return 0;
    return 1;
}

int svc_reaped(pid_t p, int st)
{
    int i, ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    char d[32];
    for (i = 0; i < L_MAX_SVC; i++) {
        service *s = &S[i];
        if (!s->used || s->pid != p) continue;
        describe(st, d, sizeof d);
        s->pid = 0;
        s->t_eof = 0;
        audio_gone(i);
        keys_gone(i);
        if (kill(-p, SIGKILL) == 0) g80_log("service %s: killed processes it left behind", s->m.id);
        chan_close(&s->ch);
        if (s->rw) rw_drop(s);
        g80_log("service %s ended (%s)", s->m.id, d);
        trace("svc-reap %s %s", s->m.id, d);
        if (!ok && !s->stopping) err_tail(s);
        if (s->removed) {
            free_slot(s);
        } else if (s->stopping || all_stopped) {
            s->state = SV_DONE;
        } else if (ok) {
            s->state = SV_DONE;
            g80_log("service %s: done (exit 0: not restarted)", s->m.id);
            trace("svc-done %s", s->m.id);
        } else {
            int *r = restarts_of(s->m.id);
            if (*r >= MAX_RESTARTS) {
                s->state = SV_OFF;
                g80_log("service %s: left off after %d restarts (until the next start of the car)", s->m.id, *r);
                trace("svc-off %s", s->m.id);
            } else {
                uint64_t delay;
                (*r)++;
                delay = (uint64_t)T_BACKOFF_MS << (*r - 1);
                if (delay > T_BACKOFF_MAX) delay = T_BACKOFF_MAX;
                s->state = SV_WAIT;
                s->t_start = now_ms() + delay;
                g80_log("service %s: restart %d of %d in %llu ms", s->m.id, *r, MAX_RESTARTS, (unsigned long long)delay);
                trace("svc-restart %s %d", s->m.id, *r);
            }
        }
        s->stopping = s->termed = s->killed = 0;
        return 1;
    }
    return 0;
}

uint64_t svc_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    int i, running = 0;
    if (!t_first && G.ready_sent && !all_stopped) t_first = now + T_FIRST_MS;   /* never before ready */
    for (i = 0; i < L_MAX_SVC; i++) {
        service *s = &S[i];
        if (!s->used) continue;
        if (s->state == SV_WAIT && s->pid <= 0 && !s->held && t_first && !all_stopped && !G.quitting) {
            uint64_t at = s->t_start > t_first ? s->t_start : t_first;
            if (now >= at) spawn(s);
            else NEXT(at);
            if (s->state == SV_WAIT && s->t_start > now) NEXT(s->t_start);   /* a failed spawn retries */
        }
        if (s->pid <= 0) continue;
        running = 1;
        if (s->t_eof) {
            if (now >= s->t_eof) { s->t_eof = 0; svc_kill(i, "it closed its line and kept the sound"); }
            else NEXT(s->t_eof);
        }
        if (s->stopping) {
            if (!s->termed) {
                if (now >= s->t_term) { sig_svc(s, SIGTERM, "TERM"); s->termed = 1; }
                else NEXT(s->t_term);
            }
            if (!s->killed) {
                if (now >= s->t_kill) { sig_svc(s, SIGKILL, "KILL"); s->killed = 1; }
                else NEXT(s->t_kill);
            }
        }
        if (s->rw == 1) {
            rw_step(s, now);
            if (s->rw == 1) NEXT(s->t_rw);
        }
        if (s->rw == 2) {
            if (now >= s->t_rw) {
                svc_log(s, "rw held %d s: taken back", T_RW_HOLD_MS / 1000);
                rw_drop(s);
                reply(s, "rw-revoked");
            } else NEXT(s->t_rw);
        }
    }
    if (running) {
        if (now >= t_cap) {
            t_cap = now + T_CAP_MS;
            for (i = 0; i < L_MAX_SVC; i++) {
                struct stat st;
                service *s = &S[i];
                if (!s->used || s->pid <= 0 || !s->errpath[0]) continue;
                if (stat(s->errpath, &st) == 0 && st.st_size > ERR_CAP && truncate(s->errpath, 0) == 0)
                    g80_log("service %s: stderr over %d KB, truncated", s->m.id, ERR_CAP / 1024);
            }
        }
        NEXT(t_cap);
    }
    return next;
}

int svc_pollfds(struct pollfd *p, int max)
{
    int i, n = 0;
    for (i = 0; i < L_MAX_SVC && n < max; i++) {
        service *s = &S[i];
        if (!s->used || s->pid <= 0 || s->ch.fd < 0) continue;
        p[n].fd = s->ch.fd;
        p[n].events = POLLIN | (chan_pending(&s->ch) ? POLLOUT : 0);
        p[n].revents = 0;
        n++;
    }
    return n;
}

void svc_io(struct pollfd *p, int n)
{
    int j, i;
    for (j = 0; j < n; j++) {
        if (!p[j].revents) continue;
        for (i = 0; i < L_MAX_SVC; i++) {
            service *s = &S[i];
            if (!s->used || s->ch.fd < 0 || s->ch.fd != p[j].fd) continue;
            if (p[j].revents & POLLOUT) chan_flush(&s->ch);
            if ((p[j].revents & (POLLIN | POLLHUP | POLLERR)) && chan_read(&s->ch, on_line, s) != 0 && s->ch.eof) {
                trace("svc-eof %s", s->m.id);   /* it may run on without the channel; reaped as usual */
                chan_close(&s->ch);
                keys_gone(i);
                if (audio_holds(i)) s->t_eof = now_ms() + T_EOF_MS;     /* but not with the sound: nobody could ask for it back */
            }
            break;
        }
    }
}

/* ---------------------------------------------------------------- Settings and test state */

int svc_rows(char out[][L_PROBLEM_LEN + 8], int *warn, int max)
{
    int i, n = 0;
    for (i = 0; i < L_MAX_SVC && n < max; i++) {
        const service *s = &S[i];
        const char *st;
        if (!s->used || s->removed) continue;
        warn[n] = 0;
        if (s->pid > 0) st = s->stopping ? "stopping" : "running";
        else if (s->state == SV_WAIT) st = s->runs ? "restarting" : "starting";
        else if (s->state == SV_OFF) { st = "stopped after 5 restarts"; warn[n] = 1; }
        else st = "done";
        snprintf(out[n++], L_PROBLEM_LEN + 8, "%s service: %s", s->m.name, st);
    }
    return n;
}

static const service *find(const char *id)
{
    int i;
    for (i = 0; i < L_MAX_SVC; i++) if (S[i].used && !S[i].removed && !strcmp(S[i].m.id, id)) return &S[i];
    for (i = 0; i < L_MAX_SVC; i++) if (S[i].used && !strcmp(S[i].m.id, id)) return &S[i];
    return NULL;
}

const char *svc_state(const char *id)
{
    const service *s = find(id);
    if (!s) return "none";
    if (s->pid > 0) return s->stopping ? "stopping" : "run";
    switch (s->state) {
    case SV_WAIT: return "wait";
    case SV_OFF: return "off";
    default: return "done";
    }
}

int svc_runs(const char *id) { const service *s = find(id); return s ? s->runs : 0; }
int svc_rw(const char *id) { const service *s = find(id); return s ? s->rw : 0; }
