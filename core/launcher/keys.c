/* keys.c: SEEK and the wheel's other buttons for the apps (spec 30 §12, launcher 1.13.0).
 *
 * SEEK (wheel and panel) means "the next one of what is heard". Who is heard is known here (audio.c), so no app reads the
 * button: while an app has the car's sound for its music, SEEK goes to its service as "audio key next|prev 1|0"; else it is the
 * car's, which seeks the radio or skips on its own USB, disc or Bluetooth as ever.
 *
 * The button device can be held by one process only, so whoever wants another of its buttons (CarPlay: the voice button held,
 * CALL and END during the phone's call) asks here too ("keys ...", one app at a time). keydev.c does the holding, in a
 * process of its own that runs only while there is a use for it: with the car's own source on and no such app, nothing
 * of ours stands between a button and the car. The setting "Hold Menu for app switch" (spec 30 §5.6; off unless the driver
 * turns it on) is such a use, and an all-time one.
 *
 * The setting "SEEK controls app music" (launcher 1.18.0; off unless the driver turns it on) stands before all this until it has
 * been proven in a car. Off: SEEK is the car's, and no helper runs for an app: "keys on" is answered "keys no off" and the app
 * uses a helper of its own. Only one process can hold the device, so while "Hold Menu" has ours running anyway, it serves the apps'
 * buttons, too, but never SEEK. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "launcher.h"
#include "g80app.h"

#define T_LINGER_MS  5000             /* no use for it any more: this long until it ends (a pause between two songs) */
#define T_BEAT_MS    2000             /* it gives every key to the car after 6 s without a word */
#define T_QUIT_MS    5000             /* it waits 3 s for a held key; then it is killed (the kernel frees the buttons) */
#define T_OWNER_MS   6000             /* an app that says nothing for this long has lost its wishes */
#define MAX_FAILS    20               /* log lines about failed starts per launcher run */

enum { F_VOICE = 0, F_SIRI, F_CALL, F_PASS, F_MEDIA, F_MENU, F_N };   /* the last two are not an app's to ask for */
static const char *const FN[F_N] = { "voice", "siri", "call", "pass", "media", "menu" };

static struct {
    pid_t pid;
    chan ch;
    int ready, quitting, fails, busy;
    uint64_t t_start, t_idle, t_beat, t_kill;
    int owner;                        /* the service that asked with "keys on"; -1 */
    uint64_t t_owner;
    int hold_ms;
    int want[F_N], told[F_N];         /* told: -1 = not yet */
    int seek_to[2];                   /* who got the press of next / prev and gets its release; -1 */
    int down[3];                      /* the owner was told of this press (DOWN[]) and gets its release */
    int refused[L_MAX_SVC];           /* was told "keys no off" */
} K = { .ch = { .fd = -1 }, .owner = -1, .seek_to = { -1, -1 } };

static const struct { const char *press, *release; } DOWN[3] = { { "hold", "up" }, { "call 1", "call 0" }, { "end 1", "end 0" } };

/* May our helper run at all? */
static int allowed(void) { return G.seek_apps || G.hold_menu; }

static const char *name(int slot) { return slot < 0 ? "-" : svc_id(slot); }

static void seek(int prev, int down)
{
    char b[32];
    int s = down ? audio_seek() : K.seek_to[prev];
    if (down && s < 0) return;        /* the music ended this very moment */
    K.seek_to[prev] = down ? s : -1;
    if (s < 0) return;
    snprintf(b, sizeof b, "audio key %s %d", prev ? "prev" : "next", down);
    svc_say(s, b);
}

/* A SEEK that came by way of UISM and the shell (when keydev does not run). 1 = it was the music's. */
int keys_shell(const keyev *k)
{
    int prev = k->key == G80_KEY_SEEK_PREV;
    if (!prev && k->key != G80_KEY_SEEK_NEXT) return 0;
    if (k->status == G80_PRESS) {
        if (!G.seek_apps || audio_seek() < 0) return 0;
        seek(prev, 1);
        return 1;
    }
    if (K.seek_to[prev] < 0) return 0;
    if (k->status != G80_LONG) seek(prev, 0);
    return 1;
}

static void lose_owner(void)
{
    K.owner = -1;
    memset(K.want, 0, sizeof K.want);
    memset(K.down, 0, sizeof K.down);
}

/* The helper is gone, maybe with a button down: whoever got the press gets its release. */
static void let_up(void)
{
    char b[32];
    int i;
    for (i = 0; i < 2; i++) seek(i, 0);
    for (i = 0; i < 3; i++) {
        if (!K.down[i]) continue;
        K.down[i] = 0;
        snprintf(b, sizeof b, "keys %s", DOWN[i].release);
        svc_say(K.owner, b);
    }
}

static void refuse(void)
{
    g80_log("keys: %s: switched off in Settings, it may use its own helper", name(K.owner));
    svc_say(K.owner, "keys no off");
    K.refused[K.owner] = 1;
    lose_owner();
}

void keys_setting(void)
{
    int i;
    K.t_start = now_ms();             /* now, not at the end of a wait after a failure */
    K.fails = 0;
    if (!allowed()) return;           /* keys_timers does the rest */
    for (i = 0; i < L_MAX_SVC; i++) {
        if (K.refused[i]) svc_say(i, "keys again");
        K.refused[i] = 0;
    }
}

static void on_line(void *ud, const char *line)
{
    char b[48];
    (void)ud;
    trace("K< %s", line);
    if (!strcmp(line, "ready")) {
        if (K.quitting) return;       /* it was told to quit while it was starting */
        K.ready = 1;
        K.fails = K.busy = 0;
        g80_log("keys: ready");
    } else if (!strcmp(line, "next 1") || !strcmp(line, "next 0")) { seek(0, line[5] == '1'); return; }
    else if (!strcmp(line, "prev 1") || !strcmp(line, "prev 0")) { seek(1, line[5] == '1'); return; }
    else if (!strcmp(line, "menu hold")) { switch_open("held on a screen of the car's or ours"); return; }
    else if (!strncmp(line, "error ", 6)) {
        K.busy = strstr(line, "in use") != NULL;
        if (K.fails < MAX_FAILS) g80_log("keys: %.120s", line + 6);
        return;
    }
    if (K.owner >= 0 && strlen(line) < 16) {
        int i;
        for (i = 0; i < 3; i++) {
            if (!strcmp(line, DOWN[i].press)) K.down[i] = 1;
            if (!strcmp(line, DOWN[i].release)) K.down[i] = 0;
        }
        snprintf(b, sizeof b, "keys %s", line);
        svc_say(K.owner, b);
    }
}

static void say(const char *line)
{
    trace("K> %s", line);
    chan_send(&K.ch, line);
}

static void start(uint64_t now)
{
    const char *cmd = getenv("G80_KEYS_CMD");    /* tests */
    int sv[2], fd;
    pid_t pid;
    K.t_start = now + 60000;
    if (G.headless && !cmd) return;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return;
    fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    pid = fork();
    if (pid == 0) {
        struct sigaction sa;
        sigset_t none;
        setpgid(0, 0);
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &sa, NULL);
        sigaction(SIGCHLD, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        dup2(sv[1], 0);
        dup2(sv[1], 1);
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) dup2(fd, 2);
        for (fd = 3; fd < 1024; fd++) close(fd);
        if (cmd) execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        else execl("/proc/self/exe", "g80launcher", "--keys", (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    if (pid < 0) { close(sv[0]); return; }
    K.pid = pid;
    K.ready = K.quitting = 0;
    K.t_idle = 0;
    memset(K.told, -1, sizeof K.told);
    chan_init(&K.ch, sv[0]);
    trace("keys-spawn");
}

static void tell(uint64_t now)
{
    char b[32];
    int i, beat = now >= K.t_beat;
    if (beat) K.t_beat = now + T_BEAT_MS;
    K.want[F_MEDIA] = G.seek_apps && audio_seek() >= 0;
    K.want[F_MENU] = G.hold_menu;
    if (K.told[F_MEDIA] < 0 && K.owner >= 0) { snprintf(b, sizeof b, "holdms %d", K.hold_ms); say(b); }
    for (i = 0; i < F_N; i++) {
        if (K.told[i] == K.want[i]) continue;
        K.told[i] = K.want[i];
        snprintf(b, sizeof b, "%s %d", FN[i], K.want[i]);
        say(b);
    }
    if (beat) say("hb");
}

uint64_t keys_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    int use;
    if (K.owner >= 0 && now >= K.t_owner + T_OWNER_MS && (K.want[F_VOICE] || K.want[F_SIRI] || K.want[F_CALL] || K.want[F_PASS])) {
        g80_log("keys: %s is silent: its buttons are the car's", name(K.owner));
        memset(K.want, 0, sizeof K.want);
    }
    use = !G.quitting && allowed() && (K.owner >= 0 || audio_seek() >= 0 || G.hold_menu);
    if (K.pid <= 0) {
        if (K.owner >= 0 && !allowed()) refuse();     /* only now: the device is free for the app's own helper */
        if (!use) return next;
        if (now >= K.t_start) start(now);
        if (K.pid <= 0) return K.t_start;
    }
    if (K.quitting) {
        if (now >= K.t_kill) { kill(K.pid, SIGKILL); K.t_kill = now + T_QUIT_MS; }
        return K.t_kill;
    }
    if (!use && !K.t_idle) K.t_idle = now + T_LINGER_MS;
    if (use) K.t_idle = 0;
    if (K.t_idle && (now >= K.t_idle || G.quitting || !allowed())) {
        if (K.ready && !G.quitting) tell(now);
        say("quit");
        K.quitting = 1;
        K.ready = 0;
        K.t_kill = now + T_QUIT_MS;
        return K.t_kill;
    }
    if (K.ready) {
        tell(now);
        next = K.t_beat;
    }
    if (K.t_idle && K.t_idle < next) next = K.t_idle;
    if (K.owner >= 0 && K.t_owner + T_OWNER_MS > now && K.t_owner + T_OWNER_MS < next) next = K.t_owner + T_OWNER_MS;
    return next;
}

int keys_reaped(pid_t p, int st)
{
    static const unsigned wait_s[] = { 2, 10, 60 };
    uint64_t now = now_ms();
    if (K.pid <= 0 || p != K.pid) return 0;
    chan_read(&K.ch, on_line, NULL);  /* its last words say why */
    chan_close(&K.ch);
    K.pid = 0;
    let_up();
    trace("keys-end");
    if (K.quitting) { K.quitting = K.ready = 0; K.t_start = now; return 1; }
    K.ready = 0;
    if (K.fails < MAX_FAILS)
        g80_log("keys: ended by itself (%s %d): the buttons are the car's", WIFSIGNALED(st) ? "signal" : "exit",
                WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
    K.t_start = now + 1000 * wait_s[K.fails < 2 ? K.fails : 2];
    K.fails++;
    if (K.owner >= 0) {               /* it may have a way of its own */
        svc_say(K.owner, K.busy ? "keys no busy" : "keys no device");
        lose_owner();
    }
    return 1;
}

int keys_line(int s, const char *p)
{
    uint64_t now = now_ms();
    long v;
    int i;
    if (!strcmp(p, "on") || !strncmp(p, "on ", 3)) {
        long ms = 500;
        if (p[2] && parse_int(p + 3, 200, 900, &ms)) return -1;
        if (K.owner >= 0 && K.owner != s) { svc_say(s, "keys no busy"); return 0; }
        if (K.owner < 0) g80_log("keys: %s wants buttons of its own", name(s));
        K.owner = s;
        K.refused[s] = 0;
        K.t_owner = now;
        K.hold_ms = (int)ms;
        if (K.pid <= 0) K.t_start = now;
        if (K.ready) {
            char b[32];
            snprintf(b, sizeof b, "holdms %d", K.hold_ms);
            say(b);
            svc_say(s, "keys ready");
        }
        return 0;
    }
    if (!strcmp(p, "off")) { if (K.owner == s) lose_owner(); return 0; }
    for (i = 0; i < F_MEDIA; i++) {
        size_t n = strlen(FN[i]);
        if (strncmp(p, FN[i], n) || p[n] != ' ') continue;
        if (parse_int(p + n + 1, 0, 1, &v)) return -1;
        if (K.owner == s) { K.want[i] = (int)v; K.t_owner = now; }
        return 0;
    }
    return -1;
}

void keys_gone(int s)
{
    int i;
    if (K.owner == s) lose_owner();
    K.refused[s] = 0;
    for (i = 0; i < 2; i++) if (K.seek_to[i] == s) K.seek_to[i] = -1;
}

int keys_pollfds(struct pollfd *p)
{
    if (K.pid <= 0 || K.ch.fd < 0) return 0;
    p->fd = K.ch.fd;
    p->events = POLLIN | (chan_pending(&K.ch) ? POLLOUT : 0);
    p->revents = 0;
    return 1;
}

void keys_io(struct pollfd *p)
{
    if (K.ch.fd < 0 || K.ch.fd != p->fd) return;
    if (p->revents & POLLOUT) chan_flush(&K.ch);
    if ((p->revents & (POLLIN | POLLHUP | POLLERR)) && chan_read(&K.ch, on_line, NULL) != 0) chan_close(&K.ch);
}

void keys_state(char *out, size_t n)
{
    snprintf(out, n, "%s:%s", K.pid <= 0 ? "off" : K.quitting ? "ending" : K.ready ? "ready" : "starting", name(K.owner));
}
