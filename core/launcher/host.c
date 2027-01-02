/* host.c — hosting apps (spec 30 §5, spec 70 §5): memory guard, child window, fork/exec with fd 3, the
 * g80app/1 conversation, BACK arbitration, bg/fg (SIGSTOP/SIGCONT), pings, closing (quit -> TERM -> KILL)
 * and reaping. Never waits for a child synchronously: reaping is waitpid(-1, WNOHANG) after SIGCHLD.
 * A resident app may "park" (spec 30 §5.1): hidden behind the grid, still running, back on its tile. When
 * another app is opened then, it goes to the side (G.side, §5.5) and runs on there.
 * Apps run from their medium (<root>/g80apps/<id>) and write to it (<root>/Documents/<id>): data, log,
 * HOME, TMPDIR and stderr all land on the card, never on the DIS. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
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

#define T_MAP_MS      3000
#define T_BACK_MS     150
#define T_STOP_MS     100
#define T_PING_MS     10000
#define SIDE_SPARE_MB 100            /* free beyond the new app's min_free_mb, or the parked app is ended as before 1.11.0 */
#define MAX_ENV       256
#define ERR_CAP       (1024 * 1024)

/* mkdir_p: create dir and parents (0755); errors ignored (the caller copes with a missing dir). */
void host_mkdir_p(const char *path)
{
    char tmp[1024];
    size_t i, n = strlen(path);
    if (n == 0 || n >= sizeof tmp) return;
    strcpy(tmp, path);
    for (i = 1; i < n; i++) {
        if (tmp[i] == '/') { tmp[i] = 0; mkdir(tmp, 0755); tmp[i] = '/'; }
    }
    mkdir(tmp, 0755);
}

/* env_keep: inherited variables an app may see; every other G80_* is replaced by ours, and HOME / TMPDIR
 * point at the app's data folder on its medium. */
int host_env_keep(const char *e)
{
    if (!strncmp(e, "HOME=", 5) || !strncmp(e, "TMPDIR=", 7)) return 0;
    if (strncmp(e, "G80_", 4)) return 1;
    return !strncmp(e, "G80_LOG_STDERR=", 15) || !strncmp(e, "G80_FW_DIR=", 11);
}

long host_free_mb(void)
{
    const char *path = getenv("G80_MEMINFO");
    char buf[8192], *line, *save = NULL;
    long total = 0;
    int fd, found = 0;
    ssize_t r;
    size_t got = 0;
    if (!path || !*path) path = "/proc/meminfo";
    fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    while (got < sizeof buf - 1) {
        r = read(fd, buf + got, sizeof buf - 1 - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = 0;
    for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        long kb;
        if (sscanf(line, "MemFree: %ld", &kb) == 1 || sscanf(line, "Buffers: %ld", &kb) == 1 ||
            sscanf(line, "Cached: %ld", &kb) == 1) {
            if (kb > 0 && kb < (1L << 30)) total += kb;
            found++;
        }
    }
    return found ? total / 1024 : -1;
}

/* sig_group: signal the app's process group (only while its leader is not reaped). */
static void sig_group(pid_t pid, int sig, const char *id)
{
    static const char *names[32];
    if (pid <= 0) return;
    if (!names[SIGTERM]) {
        names[SIGTERM] = "TERM"; names[SIGKILL] = "KILL"; names[SIGSTOP] = "STOP"; names[SIGCONT] = "CONT";
    }
    if (kill(-pid, sig) != 0 && errno == ESRCH) kill(pid, sig);
    trace("signal %s %s", id, sig < 32 && names[sig] ? names[sig] : "?");
}

void host_kill_all(void)
{
    int i;
    if (G.app.active && G.app.pid > 0) kill(-G.app.pid, SIGKILL);
    if (G.side.active && G.side.pid > 0) kill(-G.side.pid, SIGKILL);
    for (i = 0; i < L_MAX_CLOSING; i++)
        if (G.cl[i].used && G.cl[i].pid > 0) kill(-G.cl[i].pid, SIGKILL);
    svc_kill_all();
}

static int is_app(const hosted *a, const char *id, const char *root)
{
    return a->active && !strcmp(a->m.id, id) && !strcmp(a->m.root, root);
}

int host_app_alive(const char *id, const char *root)
{
    int i;
    if (is_app(&G.app, id, root) || is_app(&G.side, id, root)) return 1;
    for (i = 0; i < L_MAX_CLOSING; i++)
        if (G.cl[i].used && !strcmp(G.cl[i].id, id) && !strcmp(G.cl[i].root, root)) return 1;
    return 0;
}

int host_idle(void)
{
    int i;
    if (G.app.active || G.side.active) return 0;
    for (i = 0; i < L_MAX_CLOSING; i++) if (G.cl[i].used) return 0;
    return 1;
}

/* app_send: one L->A line (traced); no-op for protocol none / closed channel. */
static void send_to(hosted *a, const char *line)
{
    if (a->ch.fd < 0) return;
    trace("A> %s %s", a->m.id, line);
    if (chan_send(&a->ch, line) != 0) g80_log("app %s: send failed: %.40s", a->m.id, line);
}
static void app_send(const char *line) { send_to(&G.app, line); }

void host_say(pid_t pid, const char *line)
{
    if (pid <= 0) return;
    if (G.app.active && G.app.pid == pid) send_to(&G.app, line);
    else if (G.side.active && G.side.pid == pid) send_to(&G.side, line);
}

static void close_one(hosted *a, const char *why, int kill_now, unsigned term_ms, unsigned kill_ms, int toast_on_crash);

/* ---- the side (spec 30 §5.5). The record moves by copying; nothing keeps a pointer into it, and it never moves
 * while its channel is being read (reading; the side app's want-fg waits in side_want). */
static int reading, side_want;

int host_on_side(const char *id, const char *root) { return is_app(&G.side, id, root); }

/* log_load: what two apps at a time cost, for the log. */
static void log_load(const char *what, const char *id)
{
    char load[64] = "?";
    int fd = open("/proc/loadavg", O_RDONLY | O_NONBLOCK);
    if (fd >= 0) {
        ssize_t r = read(fd, load, sizeof load - 1);
        load[r > 0 ? r : 0] = 0;
        load[strcspn(load, "\n")] = 0;
        close(fd);
    }
    g80_log("side: %s %s (%ld MB free, load %s)", id, what, host_free_mb(), load);
}

static void side_put(void)
{
    if (G.side.active) close_one(&G.side, "another app goes to the side", 0, 2000, 4000, 0);
    G.side = G.app;
    memset(&G.app, 0, sizeof G.app);
    G.app.ch.fd = -1;
    side_want = 0;
    log_load("runs on beside the next app", G.side.m.id);
    trace("side-put %s", G.side.m.id);
}

/* side_back: no other app is open (or about to be) any more: the side app is the parked app again. */
static void side_back(void)
{
    if (!G.side.active || G.app.active || reading || media_pending()) return;
    G.app = G.side;
    memset(&G.side, 0, sizeof G.side);
    G.side.ch.fd = -1;
    side_want = 0;
    log_load("is the parked app again", G.app.m.id);
    trace("side-back %s", G.app.m.id);
    request_redraw();
}

/* host_coverable: closing the open app's screen loses nothing the driver hears: it is no resident app and its own
 * service runs on (a music player). A game is not covered. */
int host_coverable(void)
{
    const hosted *a = &G.app;
    return a->active && !a->parked && !a->menu && !a->m.resident && svc_alive(a->m.id, a->m.root);
}

/* side_front: the side app comes to the front; the open one closes, or takes the side if it can be kept. */
static int side_front(const char *why)
{
    hosted t;
    if (!G.side.active || media_pending()) return -1;
    if (G.app.active && G.app.m.resident) {
        host_park("another app comes");
        t = G.app;
        G.app = G.side;
        G.side = t;
        log_load("runs on beside the next app", G.side.m.id);
        trace("side-swap %s %s", G.app.m.id, G.side.m.id);
    } else {
        if (G.app.active) host_close("another app opened", 0, 2000, 4000);
        side_back();
    }
    side_want = 0;
    host_unpark(why);
    return 0;
}

int host_open(int idx)
{
    const manifest *m;
    long freemb;
    char buf[160];

    if (media_pending() || idx < 0 || idx >= G.napps) return -1;
    m = &G.apps[idx];
    freemb = host_free_mb();
    if (is_app(&G.side, m->id, m->root)) return side_front("tile");
    if (G.app.active && G.app.parked) {
        if (!strcmp(G.app.m.id, m->id)) { host_unpark("tile"); return 0; }
        if (freemb < 0 || freemb >= m->min_free_mb + SIDE_SPARE_MB) {
            side_put();     /* it runs on beside the new one (spec 30 §5.5) */
        } else {            /* not enough memory for both: opening another app ends the parked one */
            g80_log("side: %ld MB free, %s needs %d + %d: %s is closed", freemb, m->id, m->min_free_mb, SIDE_SPARE_MB, G.app.m.id);
            snprintf(buf, sizeof buf, "%s closed", G.app.m.name);
            host_close("another app opened", 0, 2000, 4000);
            ui_toast(buf, 3000);
            freemb = host_free_mb();
        }
    }
    if (G.app.active) return -1;

    if (freemb >= 0 && freemb < m->min_free_mb) {
        snprintf(buf, sizeof buf, "Not enough memory for %s", m->name);
        ui_toast(buf, 3000);
        g80_log("refuse %s: %ld MB free < %d MB", m->id, freemb, m->min_free_mb);
        trace("refuse %s mem %ld < %d", m->id, freemb, m->min_free_mb);
        return -1;
    }
    return media_open(m);   /* the medium is made writable first; then host_spawn */
}

int host_spawn(const manifest *m)
{
    hosted *a = &G.app;
    long freemb = host_free_mb();
    int sv[2] = { -1, -1 }, ne = 0, i;
    char *envp[MAX_ENV + 32], *argv[M_MAX_ARGS + 2];
    char exe[1024], errpath[1100], datadir[1024], hl[1024], buf[1024];
    char e_wid[64], e_id[64], e_dir[1100], e_data[1100], e_lang[32], e_log[1100], e_font[600], e_hl[1100];
    char e_home[1100], e_tmp[1100], *allocd[M_MAX_ENV];
    int nalloc = 0;
    pid_t pid, parent;
    unsigned long wid;

    if (a->active) return -1;
    /* fullscreen (spec 30 §5.2): the app covers the header too */
    wid = m->fullscreen ? G.w->ops->child_create(G.w, 0, 0, L_W, L_H)
                        : G.w->ops->child_create(G.w, 0, L_HDR_H, L_W, L_H - L_HDR_H);
    if (!wid) {
        snprintf(buf, sizeof buf, "Could not start %s", m->name);
        ui_toast(buf, 3000);
        g80_log("refuse %s: no window", m->id);
        return -1;
    }
    if (!m->proto_none && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        G.w->ops->child_destroy(G.w, wid);
        snprintf(buf, sizeof buf, "Could not start %s", m->name);
        ui_toast(buf, 3000);
        g80_log("refuse %s: socketpair: %s", m->id, strerror(errno));
        return -1;
    }
    if (sv[0] >= 0) fcntl(sv[0], F_SETFD, FD_CLOEXEC);

    /* Everything the child needs is prepared before fork (the child only calls async-signal-safe
     * functions). */
    snprintf(exe, sizeof exe, "%s/%s", m->dir, m->exec);
    snprintf(datadir, sizeof datadir, "%s/Documents/%s", m->root, m->id);
    host_mkdir_p(datadir);
    {
        struct stat st;
        if (stat(datadir, &st) == 0 && S_ISDIR(st.st_mode)) snprintf(errpath, sizeof errpath, "%s/stderr.log", datadir);
        else { errpath[0] = 0; g80_log("open %s: no data folder %s (read-only card?)", m->id, datadir); }
    }
    argv[0] = (char *)m->exec;
    for (i = 0; i < m->nargs; i++) argv[i + 1] = (char *)m->args[i];
    argv[m->nargs + 1] = NULL;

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
        snprintf(hl, sizeof hl, "%s/app-%s", G.hl_dir, m->id);
        host_mkdir_p(hl);
        snprintf(e_hl, sizeof e_hl, "G80_HEADLESS=%s", hl);
        envp[ne++] = e_hl;
    } else {
        snprintf(e_wid, sizeof e_wid, "G80_WID=%lu", wid);
        envp[ne++] = e_wid;
    }
    snprintf(e_id, sizeof e_id, "G80_APP_ID=%s", m->id);
    snprintf(e_dir, sizeof e_dir, "G80_APP_DIR=%s", m->dir);
    snprintf(e_data, sizeof e_data, "G80_DATA_DIR=%s", datadir);
    snprintf(e_lang, sizeof e_lang, "G80_LANG=%s", G.lang);
    snprintf(e_log, sizeof e_log, "G80_LOG_DIR=%s", datadir);
    snprintf(e_home, sizeof e_home, "HOME=%s", datadir);
    snprintf(e_tmp, sizeof e_tmp, "TMPDIR=%s", datadir);
    envp[ne++] = e_id; envp[ne++] = e_dir; envp[ne++] = e_data; envp[ne++] = e_lang; envp[ne++] = e_log;
    envp[ne++] = e_home; envp[ne++] = e_tmp; envp[ne++] = "G80_AUDIO=1"; envp[ne++] = "G80_KEYS=1"; envp[ne++] = "G80_BT=1"; envp[ne++] = "G80_HOME=1";      /* spec 30 §11, §12, §13, home */
    if (G.font_dir[0]) { snprintf(e_font, sizeof e_font, "G80_FONT_DIR=%s", G.font_dir); envp[ne++] = e_font; }
    for (i = 0; i < m->nenv; i++) {
        char *kv;
        size_t kvn = strlen(m->env_k[i]) + strlen(m->env_v[i]) + 2;
        if (!strcmp(m->env_k[i], "HOME") || !strcmp(m->env_k[i], "TMPDIR")) continue;   /* ours win */
        kv = malloc(kvn);
        if (!kv) continue;
        snprintf(kv, kvn, "%s=%s", m->env_k[i], m->env_v[i]);
        envp[ne++] = kv;
        allocd[nalloc++] = kv;   /* freed after fork */
    }
    envp[ne] = NULL;

    parent = getpid();
    pid = fork();
    if (pid == 0) {
        struct sigaction sa;
        sigset_t none;
        int fd, maxfd;
        setpgid(0, 0);
#ifdef __linux__
        /* The app is in its own process group, so the shell's kill of the launcher's group (hung
         * launcher, spec 10) would miss it: a stopped (bg) app never sees EOF on fd 3 and would keep its
         * medium rw forever. SIGKILL it when the launcher dies, as the launcher's own exit does. */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);   /* the launcher died before prctl */
#endif
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &sa, NULL);
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        if (chdir(m->dir) != 0) _exit(127);
        fd = open("/dev/null", O_RDONLY);
        if (fd >= 0 && fd != 0) { dup2(fd, 0); close(fd); }
        /* O_APPEND: when the launcher truncates the file (1 MB cap) the app goes on writing at 0 instead
         * of at its old offset (no sparse file / zero fill on FAT) */
        fd = errpath[0] ? open(errpath, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644) : -1;
        if (fd < 0) fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        if (sv[1] >= 0) {
            if (sv[1] != 3) { dup2(sv[1], 3); close(sv[1]); }
            fcntl(3, F_SETFD, 0);
        } else {
            close(3);
        }
        maxfd = (int)sysconf(_SC_OPEN_MAX);
        if (maxfd < 0 || maxfd > 4096) maxfd = 4096;
        for (fd = 4; fd < maxfd; fd++) close(fd);
        execve(exe, argv, envp);
        _exit(127);
    }
    for (i = 0; i < nalloc; i++) free(allocd[i]);
    if (sv[1] >= 0) close(sv[1]);
    if (pid < 0) {
        if (sv[0] >= 0) close(sv[0]);
        G.w->ops->child_destroy(G.w, wid);
        snprintf(buf, sizeof buf, "Could not start %s", m->name);
        ui_toast(buf, 3000);
        g80_log("refuse %s: fork: %s", m->id, strerror(errno));
        return -1;
    }
    setpgid(pid, pid);   /* also in the child: whichever runs first wins, no race */

    memset(a, 0, sizeof *a);
    a->m = *m;
    for (i = 0; i < m->menu_n; i++)
        strcpy(a->menu_labels[i], m->menu_labels[i]);
    a->active = 1;
    a->pid = pid;
    a->wid = wid;
    a->t_open = now_ms();
    a->t_ping = a->t_open + T_PING_MS;
    snprintf(a->errpath, sizeof a->errpath, "%s", errpath);
    chan_init(&a->ch, sv[0]);
    media_ref(m->root);
    g80_log("open %s from %s pid %d (%ld MB free)", m->id, m->root, (int)pid, freemb);
    trace("spawn %s", m->id);
    if (!m->proto_none) {
        snprintf(buf, sizeof buf, "hello g80app/1 %s %d %d", G.lang, L_W, m->fullscreen ? L_H : L_H - L_HDR_H);
        app_send(buf);
        snprintf(buf, sizeof buf, "parked %s", G.parked == 1 ? "1" : G.parked == 0 ? "0" : "?");
        app_send(buf);
    }
    ui_set_screen(SCR_APP);
    /* Apps is in the background (an open asked by a service, spec 30 §10, or a tap whose medium was ready
     * only after HOME): the app learns it at once, as after a shell bg; the shell's fg brings fg + SIGCONT */
    if (!G.fg) host_bg();
    if (G.popup) host_pop_hide();   /* one of the car's pop-ups is up: the app starts behind it */
    request_redraw();
    return 0;
}

/* closing_add: track a child we are closing until it is reaped. */
static closing *closing_add(void)
{
    int i;
    for (i = 0; i < L_MAX_CLOSING; i++)
        if (!G.cl[i].used) { memset(&G.cl[i], 0, sizeof G.cl[i]); G.cl[i].used = 1; return &G.cl[i]; }
    return NULL;
}

/* close_one: common close of the open app or the one on the side; toast_on_crash for an app that dropped fd 3
 * by itself. */
static void close_one(hosted *a, const char *why, int kill_now, unsigned term_ms, unsigned kill_ms, int toast_on_crash)
{
    uint64_t now = now_ms();
    closing *c;
    if (!a->active) return;
    g80_log("close %s: %s", a->m.id, why);
    trace("close %s %s", a->m.id, why);
    app_title_set(a->m.id, "");   /* the tile's state line is live: a closed app has none (owner, 2026-11-30: stale "Your turn") */
    if (a->wid) {
        if (a->mapped) { G.w->ops->child_unmap(G.w, a->wid); trace("unmap %s", a->m.id); }
        G.w->ops->child_destroy(G.w, a->wid);
        a->wid = 0;
        a->mapped = 0;
    }
    if (a->pid > 0) {
        if (a->stopped) { sig_group(a->pid, SIGCONT, a->m.id); a->stopped = 0; }
        if (!kill_now && a->ch.fd >= 0) { send_to(a, "quit"); chan_flush(&a->ch); }
        c = closing_add();
        if (!c || kill_now) {
            sig_group(a->pid, SIGKILL, a->m.id);
            if (c) c->killed = c->termed = 1;
        }
        if (!c) media_unref(a->m.root);   /* untracked from here: its reap cannot be matched */
        if (c) {
            snprintf(c->root, sizeof c->root, "%s", a->m.root);
            c->pid = a->pid;
            snprintf(c->id, sizeof c->id, "%s", a->m.id);
            snprintf(c->name, sizeof c->name, "%s", a->m.name);
            c->t_term = now + term_ms;
            c->t_kill = now + kill_ms;
            c->toast_on_crash = toast_on_crash;
        }
    }
    chan_close(&a->ch);
    a->active = 0;
    a->pid = 0;
    a->back_wait = 0;
    a->t_stop = 0;
    if (a == &G.app && (G.screen == SCR_APP || G.screen == SCR_MENU || (G.screen == SCR_SWITCH && !a->parked))) ui_set_screen(SCR_GRID);   /* a parked app closes behind the grid/settings */
    a->parked = 0;
    a->menu = 0;
    a->pop = 0;
    request_redraw();
}

void host_close(const char *why, int kill_now, unsigned term_ms, unsigned kill_ms)
{
    close_one(&G.app, why, kill_now, term_ms, kill_ms, 0);
}

void host_close_app(const char *id, const char *root, const char *why)
{
    if (is_app(&G.app, id, root)) close_one(&G.app, why, 0, 2000, 4000, 0);
    if (is_app(&G.side, id, root)) close_one(&G.side, why, 0, 2000, 4000, 0);
}

void host_close_all(const char *why, unsigned term_ms, unsigned kill_ms)
{
    close_one(&G.side, why, 0, term_ms, kill_ms, 0);
    close_one(&G.app, why, 0, term_ms, kill_ms, 0);
}

/* map_app: map the app window (on ready or after 3 s). */
static void map_app(void)
{
    hosted *a = &G.app;
    if (!a->active || a->mapped || !a->wid || a->parked || a->menu || a->pop) return;
    G.w->ops->child_map(G.w, a->wid);
    a->mapped = 1;
    trace("map %s", a->m.id);
    request_redraw();
}

void host_park(const char *why)
{
    hosted *a = &G.app;
    if (!a->active || a->parked) return;
    a->menu = 0;
    a->pop = 0;
    if (!a->m.resident) {   /* only a resident app may stay alive out of sight: the others leave */
        g80_log("app %s: park refused (not resident)", a->m.id);
        host_close("park (not resident)", 0, 2000, 4000);
        return;
    }
    g80_log("park %s: %s", a->m.id, why);
    trace("park %s %s", a->m.id, why);
    if (a->mapped && a->wid) { G.w->ops->child_unmap(G.w, a->wid); trace("unmap %s", a->m.id); }
    a->mapped = 0;
    a->parked = 1;
    a->back_wait = 0;
    if (!a->bg_sent) { app_send("bg"); a->bg_sent = 1; }   /* resident: never SIGSTOPped */
    ui_set_screen(SCR_GRID);
    request_redraw();
}

void host_unpark(const char *why)
{
    hosted *a = &G.app;
    if (!a->active || !a->parked) return;
    g80_log("unpark %s: %s", a->m.id, why);
    trace("unpark %s %s", a->m.id, why);
    a->parked = 0;
    ui_set_screen(SCR_APP);
    if (a->ready || now_ms() >= a->t_open + T_MAP_MS) map_app();
    if (G.fg) {   /* in the background the shell's fg sends it later */
        a->bg_sent = 0;
        a->ping_out = 0;
        a->missed = 0;
        a->t_ping = now_ms() + T_PING_MS;
        app_send("fg");
    }
    if (G.popup) host_pop_hide();
    request_redraw();
}

/* host_menu_*: the launcher's app menu over a fullscreen app (spec 30 §5.2). The app is hidden as for a
 * park (window unmapped, "bg"; a non-resident app is SIGSTOPped as for any "bg"), so nothing of it (a
 * video overlay included) is in front of the menu. */
void host_cover(void)
{
    hosted *a = &G.app;
    if (!a->active || a->parked || a->menu) return;
    if (a->mapped && a->wid) { G.w->ops->child_unmap(G.w, a->wid); trace("unmap %s", a->m.id); }
    a->mapped = 0;
    a->back_wait = 0;
    if (!a->bg_sent) {
        app_send("bg");
        a->bg_sent = 1;
        if (!a->m.resident) a->t_stop = now_ms() + T_STOP_MS;
    }
    a->menu = 1;
}

void host_menu_open(void)
{
    hosted *a = &G.app;
    if (!a->active || a->parked || a->menu) return;
    g80_log("menu %s: open", a->m.id);
    trace("appmenu %s", a->m.id);
    host_cover();
    ui_set_screen(SCR_MENU);
}

void host_menu_back(const char *why)
{
    hosted *a = &G.app;
    if (!a->active || !a->menu) return;
    g80_log("menu %s: back (%s)", a->m.id, why);
    trace("appmenu-back %s %s", a->m.id, why);
    a->menu = 0;
    ui_set_screen(SCR_APP);
    if (a->ready || now_ms() >= a->t_open + T_MAP_MS) map_app();
    if (G.fg) host_fg();   /* in the background the shell's fg sends it later */
    request_redraw();
}

void host_menu_minimize(void)
{
    hosted *a = &G.app;
    if (!a->active || !a->menu) return;
    g80_log("menu %s: minimize", a->m.id);
    trace("appmenu-minimize %s", a->m.id);
    host_park("menu");      /* a non-resident app is closed there */
}

/* host_pop_*: one of the car's pop-ups over the open app (spec 30 §5.3), hidden the same way. An app that is
 * parked or under its menu is out of sight already and stays as it is. */
void host_pop_hide(void)
{
    hosted *a = &G.app;
    if (!a->active || a->parked || a->menu || a->pop) return;
    if (a->held != G80_KEY_NONE) {   /* its release will not reach the app any more */
        keyev k;
        char line[64];
        memset(&k, 0, sizeof k);
        k.key = a->held;
        k.status = G80_CANCEL;
        a->held = G80_KEY_NONE;
        format_key(&k, line, sizeof line);
        app_send(line);
    }
    if (a->mapped && a->wid) { G.w->ops->child_unmap(G.w, a->wid); trace("unmap %s", a->m.id); }
    a->mapped = 0;
    a->back_wait = 0;
    if (!a->bg_sent) {
        app_send("bg");
        a->bg_sent = 1;
        if (!a->m.resident) a->t_stop = now_ms() + T_STOP_MS;
    }
    a->pop = 1;
}

void host_pop_show(void)
{
    hosted *a = &G.app;
    if (!a->active || !a->pop) return;
    a->pop = 0;
    if (a->ready || now_ms() >= a->t_open + T_MAP_MS) map_app();
    if (G.fg) host_fg();   /* in the background the shell's fg sends it later */
    request_redraw();
}

static size_t utf8_len(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

/* The app's own menu item (app.json "menu_item" / "menu_items", launcher 1.5.0 / 1.7.0): "menu <id>" to
 * the app; unless menu_stay[slot], return to the app right away. */
void host_menu_item(int slot)
{
    hosted *a = &G.app;
    char line[64];
    if (!a->active || !a->menu || slot < 0 || slot >= a->m.menu_n) return;
    g80_log("menu %s: item %s", a->m.id, a->m.menu_ids[slot]);
    trace("appmenu-item %s %s", a->m.id, a->m.menu_ids[slot]);
    snprintf(line, sizeof line, "menu %s", a->m.menu_ids[slot]);
    app_send(line);
    if (!a->m.menu_stay[slot]) host_menu_back("item");
    else request_redraw();
}

void host_menu_close(void)
{
    hosted *a = &G.app;
    if (!a->active || !a->menu) return;
    g80_log("menu %s: close", a->m.id);
    trace("appmenu-close %s", a->m.id);
    host_close("menu", 0, 2000, 4000);
}

/* host_menu_range: min, max, step of an item that opens the adjuster, or NULL (a plain item; or the app has not said
 * where it stands; or it would be stopped meanwhile). */
const int *host_menu_range(int slot)
{
    const hosted *a = &G.app;
    if (!a->active || !a->menu || slot < 0 || slot >= a->m.menu_n) return NULL;
    if (!a->m.resident || !a->m.menu_range[slot][2] || !a->menu_known[slot]) return NULL;
    return a->m.menu_range[slot];
}

/* host_menu_set: the adjuster's new value to the app: "menu <id> <n>". */
void host_menu_set(int slot, int v)
{
    hosted *a = &G.app;
    char line[64];
    const int *r = host_menu_range(slot);
    if (!r) return;
    if (v < r[0]) v = r[0];
    if (v > r[1]) v = r[1];
    if (v == a->menu_val[slot]) return;
    a->menu_val[slot] = v;
    trace("appmenu-set %s %s %d", a->m.id, a->m.menu_ids[slot], v);
    snprintf(line, sizeof line, "menu %s %d", a->m.menu_ids[slot], v);
    app_send(line);
    request_redraw();
}

/* common_line: title, menu-label, menu-value, log: the same wherever the app is. 1 = it was one of them. */
static int common_line(hosted *a, const char *line)
{
    if (!strncmp(line, "title ", 6) || !strcmp(line, "title")) {
        const char *t = line[5] ? line + 6 : "";
        char tt[61];
        size_t n = strlen(t);
        if (n > 60) {   /* cut at a UTF-8 boundary */
            n = 60;
            while (n > 0 && ((unsigned char)t[n] & 0xc0) == 0x80) n--;
        }
        memcpy(tt, t, n);
        tt[n] = 0;
        app_title_set(a->m.id, tt);
        request_redraw();
    } else if (!strncmp(line, "menu-label ", 11)) {
        const char *p = line + 11, *sp = strchr(p, ' ');
        int i;
        if (sp && sp > p && (size_t)(sp - p) < sizeof a->m.menu_ids[0]) {
            char mid[33];
            const char *ml = sp + 1;
            memcpy(mid, p, (size_t)(sp - p));
            mid[sp - p] = 0;
            if (*ml && utf8_len(ml) <= 30 && strlen(ml) < sizeof a->menu_labels[0] && line_valid(ml)) {
                for (i = 0; i < a->m.menu_n; i++) {
                    if (!strcmp(a->m.menu_ids[i], mid)) {
                        strcpy(a->menu_labels[i], ml);
                        trace("appmenu-label %s %s %s", a->m.id, mid, ml);
                        if (a->menu) request_redraw();
                        break;
                    }
                }
            }
        }
    } else if (!strncmp(line, "menu-value ", 11)) {   /* where an item with a "range" stands (launcher 1.12.0) */
        char mid[33], extra;
        int i, v;
        if (sscanf(line + 11, "%32s %d %c", mid, &v, &extra) == 2) {
            for (i = 0; i < a->m.menu_n; i++) {
                const int *r = a->m.menu_range[i];
                if (!r[2] || strcmp(a->m.menu_ids[i], mid)) continue;
                a->menu_val[i] = v < r[0] ? r[0] : v > r[1] ? r[1] : v;
                a->menu_known[i] = 1;
                trace("appmenu-value %s %s %d", a->m.id, mid, a->menu_val[i]);
                if (a->menu) request_redraw();
                break;
            }
        }
    } else if (!strncmp(line, "log ", 4)) {
        g80_log("app %s: %.400s", a->m.id, line + 4);
    } else {
        return 0;
    }
    return 1;
}

/* on_side_line: an app on the side is out of sight: what it says about itself is kept, and it may ask for the
 * front; everything else (a late back-handled, park, ready, notice) means nothing now. */
static void on_side_line(void *ud, const char *line)
{
    hosted *a = &G.side;
    (void)ud;
    if (!a->active) return;
    trace("A< %s %s", a->m.id, line);
    if (!common_line(a, line) && !strcmp(line, "want-fg")) side_want = 1;
}

/* on_app_line: one validated A->L line. */
static void on_app_line(void *ud, const char *line)
{
    hosted *a = &G.app;
    (void)ud;
    if (!a->active) return;
    trace("A< %s %s", a->m.id, line);
    if (common_line(a, line)) return;
    if (!strcmp(line, "ready")) {
        if (!a->ready) g80_log("ready %s after %llu ms", a->m.id, (unsigned long long)(now_ms() - a->t_open));
        a->ready = 1;
        map_app();
        request_redraw();
    } else if (!strcmp(line, "back-handled")) {
        a->back_wait = 0;
    } else if (!strcmp(line, "park")) {
        host_park("app asked");
    } else if (!strcmp(line, "home")) {
        /* Go to the car's home screen the same way a physical HOME press does: ask the shell to send
         * EVT_KEY_SOFT_HOME to UISM and leave G.fg / window / parked untouched until UISM sends BG back. */
        if (G.fg && !a->parked && !a->menu && !a->pop) shell_send("home");
    } else if (!strcmp(line, "back-unhandled")) {
        a->back_wait = 0;
        host_close("back-unhandled", 0, 2000, 4000);
    } else if (!strncmp(line, "bt ", 3)) {
        bt_line(a, line + 3);
    } else if (!strncmp(line, "notice ", 7)) {   /* only while its owner looks at it or its menu */
        const char *t = line + 7;
        if (G.fg && !a->parked && *t && utf8_len(t) <= 200 && line_valid(t)) popup_notice(a->m.name, t);
        else g80_log("app %s: notice not shown: %.60s", a->m.id, t);
    } else if (!strcmp(line, "want-fg")) {
        if (a->parked) host_unpark("want-fg");   /* under the menu it stays there: the owner is choosing */
        if (!G.fg) shell_send("want-fg");   /* in front already: nothing to do */
    } else if (!strncmp(line, "pong ", 5)) {
        unsigned long n;
        if (!parse_ulong(line + 5, &n) && n == a->ping_n) { a->ping_out = 0; a->missed = 0; }
    } else {
        g80_log("app %s: unknown line: %.60s", a->m.id, line);
    }
}

void host_key(const keyev *k)
{
    hosted *a = &G.app;
    char line[64];
    if (!a->active || a->parked || a->menu || a->pop) return;
    if (a->m.fullscreen && k->key == G80_KEY_MENU) {   /* the launcher's app menu (spec 30 §5.2) */
        if (k->status == G80_PRESS) host_menu_open();
        return;
    }
    if (k->key == G80_KEY_BACK && k->status == G80_PRESS) {
        if (a->ch.fd < 0) { host_close("back (protocol none)", 0, 2000, 4000); return; }
        if (a->back_wait) return;   /* one BACK at a time */
        a->back_wait = 1;
        a->t_back = now_ms() + T_BACK_MS;
    }
    if (k->status == G80_PRESS && !k->has_n) a->held = k->key;
    else if (k->status == G80_RELEASE || k->status == G80_CANCEL) a->held = G80_KEY_NONE;
    format_key(k, line, sizeof line);
    app_send(line);
}

void host_bg(void)
{
    hosted *a = &G.app;
    if (!a->active || a->parked || a->menu || a->pop) return;   /* parked, under the menu or a pop-up: it already has "bg" */
    app_send("bg");
    a->bg_sent = 1;
    if (!a->m.resident) a->t_stop = now_ms() + T_STOP_MS;
}

void host_fg(void)
{
    hosted *a = &G.app;
    if (!a->active || a->parked || a->menu || a->pop) return;   /* parked: until its tile; menu: until Back; pop-up: until it closes */
    a->t_stop = 0;
    if (a->stopped) { sig_group(a->pid, SIGCONT, a->m.id); a->stopped = 0; }
    a->bg_sent = 0;
    a->ping_out = 0;
    a->missed = 0;
    a->t_ping = now_ms() + T_PING_MS;
    app_send("fg");
    host_parked(G.parked);
}

void host_lang(const char *lang)
{
    char line[32];
    snprintf(line, sizeof line, "lang %s", lang);
    if (G.app.active) app_send(line);
    if (G.side.active) send_to(&G.side, line);
}

void host_parked(int parked)
{
    char line[24];
    snprintf(line, sizeof line, "parked %s", parked == 1 ? "1" : parked == 0 ? "0" : "?");
    if (G.app.active) app_send(line);
    if (G.side.active) send_to(&G.side, line);
}

int host_pollfds(struct pollfd *p, int max)
{
    hosted *h[2] = { &G.app, &G.side };
    int i, n = 0;
    for (i = 0; i < 2 && n < max; i++) {
        if (!h[i]->active || h[i]->ch.fd < 0) continue;
        p[n].fd = h[i]->ch.fd;
        p[n].events = POLLIN | (chan_pending(&h[i]->ch) ? POLLOUT : 0);
        p[n].revents = 0;
        n++;
    }
    return n;
}

void host_io(struct pollfd *p, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        hosted *a = p[i].fd == G.app.ch.fd ? &G.app : &G.side;
        if (!p[i].revents || !a->active || a->ch.fd < 0 || p[i].fd != a->ch.fd) continue;
        if (p[i].revents & POLLOUT) chan_flush(&a->ch);
        if (p[i].revents & (POLLIN | POLLHUP | POLLERR)) {
            int r;
            reading = 1;
            r = chan_read(&a->ch, a == &G.app ? on_app_line : on_side_line, NULL);
            reading = 0;
            /* fd 3 closed by the app (exit, crash or a broken app): back to the grid */
            if (r != 0 && a->active && a->ch.eof) close_one(a, "app closed its socket", 0, 2000, 4000, 1);
        }
    }
    if (side_want && G.side.active) {
        int may = !G.app.active || G.app.parked || host_coverable();
        g80_log("app %s: want-fg from the side%s", G.side.m.id, may ? "" : ": not now, another app is open");
        if (may && side_front("want-fg") == 0 && !G.fg) shell_send("want-fg");
    }
    side_want = 0;
}

int host_kill_root(const char *root)
{
    int i, any = 0;
    if (G.app.active && !strcmp(G.app.m.root, root)) {
        close_one(&G.app, "card removed", 1, 0, 0, 0);
        any = 1;
    }
    if (G.side.active && !strcmp(G.side.m.root, root)) {
        close_one(&G.side, "card removed", 1, 0, 0, 0);
        any = 1;
    }
    for (i = 0; i < L_MAX_CLOSING; i++) {
        closing *c = &G.cl[i];
        if (!c->used || c->pid <= 0 || strcmp(c->root, root)) continue;
        any = 1;
        if (!c->killed) { sig_group(c->pid, SIGKILL, c->id); c->killed = c->termed = 1; }
    }
    return any;
}

static void cap_stderr(const hosted *a)
{
    struct stat st;
    if (!a->active || !a->errpath[0]) return;
    if (stat(a->errpath, &st) != 0 || st.st_size <= ERR_CAP) return;
    if (truncate(a->errpath, 0) == 0) {
        g80_log("app %s: stderr over 1 MB, truncated", a->m.id);
        trace("stderr-cap %s", a->m.id);
    }
}

void host_cap_stderr(void) { cap_stderr(&G.app); cap_stderr(&G.side); }

/* describe: "exit=N" / "signal=N" for logs and traces. */
static void describe(int st, char *out, size_t n)
{
    if (WIFEXITED(st)) snprintf(out, n, "exit=%d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st)) snprintf(out, n, "signal=%d", WTERMSIG(st));
    else snprintf(out, n, "status=%d", st);
}

void host_reap(void)
{
    int st, i;
    pid_t p;
    char d[32], buf[128];
    hosted *a;
    while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
        describe(st, d, sizeof d);
        a = G.app.active && p == G.app.pid ? &G.app : G.side.active && p == G.side.pid ? &G.side : NULL;
        if (a) {
            int crash = !(WIFEXITED(st) && WEXITSTATUS(st) == 0);
            g80_log("app %s exited by itself (%s)", a->m.id, d);
            trace("reap %s %s", a->m.id, d);
            a->pid = 0;   /* reaped: never signal this pid again */
            /* a helper the app forked lives on in its group with cwd/stderr.log on the medium, and would
             * keep it from going read-only (docs/37 H5): the group goes with its leader */
            if (kill(-p, SIGKILL) == 0) g80_log("app %s: killed processes it left behind", a->m.id);
            media_unref(a->m.root);
            snprintf(buf, sizeof buf, "%s stopped", a->m.name);
            close_one(a, "exited", 0, 0, 0, 0);
            if (crash) ui_toast(buf, 3000);
            continue;
        }
        for (i = 0; i < L_MAX_CLOSING; i++) {
            closing *c = &G.cl[i];
            if (!c->used || c->pid != p) continue;
            g80_log("closed %s (%s)", c->id, d);
            if (kill(-p, SIGKILL) == 0) g80_log("app %s: killed processes it left behind", c->id);
            media_unref(c->root);
            trace("reap %s %s", c->id, d);
            if (c->toast_on_crash && !c->termed && !c->killed && !(WIFEXITED(st) && WEXITSTATUS(st) == 0)) {
                snprintf(buf, sizeof buf, "%s stopped", c->name);
                ui_toast(buf, 3000);
            }
            c->used = 0;
            break;
        }
        if (i == L_MAX_CLOSING && !svc_reaped(p, st) && !keys_reaped(p, st) && !bt_reaped(p, st) && !media_reaped(p, st) && !appop_reaped(p, st))
            g80_log("reaped unknown pid %d (%s)", (int)p, d);
    }
}

#define NEXT(t) do { if ((t) < next) next = (t); } while (0)

uint64_t host_timers(uint64_t now)
{
    hosted *a = &G.app;
    uint64_t next = UINT64_MAX;
    int i;
    side_back();     /* the app beside it closed (or did not start): the side app is the parked app again */
    if (a->active) {
        if (!a->mapped && !a->parked) {
            if (now >= a->t_open + T_MAP_MS) map_app();
            else NEXT(a->t_open + T_MAP_MS);
        }
        if (!a->ready) {
            if (now < a->t_open + 5000) NEXT(a->t_open + 5000);
            else if (now < a->t_open + 5100) request_redraw();   /* drop the overlay */
        }
        if (a->back_wait) {
            if (now >= a->t_back) {
                g80_log("app %s: no answer to BACK in %d ms", a->m.id, T_BACK_MS);
                trace("back-timeout %s", a->m.id);
                a->back_wait = 0;
                host_close("no answer to BACK", 0, 2000, 4000);
            } else NEXT(a->t_back);
        }
    }
    if (a->active && a->t_stop) {
        if (now >= a->t_stop) {
            a->t_stop = 0;
            sig_group(a->pid, SIGSTOP, a->m.id);
            a->stopped = 1;
        } else NEXT(a->t_stop);
    }
    if (a->active && a->ch.fd >= 0 && !a->stopped && !a->bg_sent) {
        if (now >= a->t_ping) {
            char line[40], buf[96];
            if (a->ping_out) a->missed++;
            if (a->missed >= 3) {
                g80_log("app %s: 3 pings unanswered", a->m.id);
                snprintf(buf, sizeof buf, "%s is not responding", a->m.name);
                host_close("not responding", 1, 0, 0);
                ui_toast(buf, 3000);
            } else {
                a->ping_n++;
                snprintf(line, sizeof line, "ping %lu", a->ping_n);
                app_send(line);
                a->ping_out = 1;
                a->t_ping = now + T_PING_MS;
                NEXT(a->t_ping);
            }
        } else NEXT(a->t_ping);
    }
    for (i = 0; i < L_MAX_CLOSING; i++) {
        closing *c = &G.cl[i];
        if (!c->used) continue;
        if (!c->termed) {
            if (now >= c->t_term) { sig_group(c->pid, SIGTERM, c->id); c->termed = 1; }
            else NEXT(c->t_term);
        }
        if (!c->killed) {
            if (now >= c->t_kill) { sig_group(c->pid, SIGKILL, c->id); c->killed = 1; }
            else NEXT(c->t_kill);
        }
    }
    return next;
}
