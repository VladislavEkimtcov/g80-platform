/* bt.c: the car's Bluetooth for the apps (spec 30 §13, launcher 1.16.0).
 *
 * An app can find, pair and connect a serial Bluetooth device (an OBD dongle, a sensor, a gamepad with a serial mode) without knowing how the
 * car does it: it says "bt on", "bt search", "bt pair ..." on its line and gets a socket that is the serial line.
 *
 * The module has one line and the factory phone app lives on it, so while an app has it there are no calls and no Bluetooth music. That is why
 * only the app on the screen can have it: the driver sees whose doing it is ("Phone paused" in the header), and leaving the app gives the phone
 * back. A service cannot ask. btdev.c does the holding and the talking, in a process of its own, one for each "bt on". */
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

#define T_BEAT_MS   2000              /* the helper gives up after 6 s without a word */
#define T_READY_MS  20000             /* it has told by then whether it has the module */
#define T_QUIT_MS   4000              /* it needs half a second */
#define T_COVER_MS  15000             /* the app is under a pop-up or a menu: so long it may keep the module */

static struct {
    pid_t pid;                        /* the helper */
    chan ch;
    pid_t owner, want;                /* the app it works for; the app that waits until it has ended (0 = none) */
    int ready, told;                  /* it has the module; the app knows that it is over */
    long phone;                       /* the process it holds */
    const char *why;                  /* why we ended it, NULL = we did not */
    uint64_t t_start, t_beat, t_kill, t_cover;
} B = { .ch = { .fd = -1 } };

static void tell_app(const char *line)
{
    char b[L_MAX_LINE];
    snprintf(b, sizeof b, "bt %s", line);
    host_say(B.owner, b);
}

static void say(const char *line)
{
    trace("B> %s", line);
    chan_send(&B.ch, line);
}

/* 2 = the app is what the driver sees, 1 = under a pop-up, its menu or the app switcher, 0 = away */
static int seen(pid_t app)
{
    const hosted *a = &G.app;
    if (!app || G.quitting || !G.fg || !a->active || a->pid != app || a->parked) return 0;
    return a->menu || a->pop ? 1 : 2;
}

static void end(const char *why, uint64_t now)
{
    if (B.pid <= 0 || B.why) return;
    B.why = why;
    B.t_kill = now + T_QUIT_MS;
    say("quit");
}

static void over(const char *line)    /* the last word to the app */
{
    if (!B.told) tell_app(line);
    B.told = 1;
}

static void on_line(void *ud, const char *line)
{
    char b[80];
    (void)ud;
    trace("B< %s", line);
    if (!strncmp(line, "held ", 5)) { B.phone = atol(line + 5); return; }
    if (!strcmp(line, "ready")) {
        B.ready = 1;
        g80_log("bt: ready");
        request_redraw();
    } else if (!strncmp(line, "no ", 3)) {
        g80_log("bt: no: %.40s", line + 3);
        if (B.why && strcmp(B.why, "error")) { snprintf(b, sizeof b, "gone %s", B.why); over(b); }
        else over(line);
        return;
    } else if (!strncmp(line, "gone ", 5)) {
        const char *why = B.why ? B.why : line + 5;
        g80_log("bt: the phone app goes on (%.40s)", why);
        B.phone = 0;
        snprintf(b, sizeof b, "gone %.40s", why);
        over(b);
        return;
    }
    if (!B.why) tell_app(line);
}

static void start(pid_t app, uint64_t now)
{
    const char *cmd = getenv("G80_BT_CMD");      /* tests */
    int sv[2], fd, phones = G.app.m.bluetooth == 2;     /* the app that is seen is the only one that gets here */
    pid_t pid;
    B.owner = app;
    B.want = 0;
    B.told = B.ready = 0;
    B.phone = 0;
    B.why = NULL;
    B.t_cover = 0;
    if ((G.headless && !cmd) || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { over("no device"); return; }
    fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    pid = fork();
    if (pid == 0) {
        struct sigaction sa;
        sigset_t none;
        setpgid(0, 0);                /* it outlives the launcher by the moment it needs to let go of the phone app */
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
        if (phones) setenv("G80_BT_PHONES", "1", 1); else unsetenv("G80_BT_PHONES");
        if (cmd) execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        else execl("/proc/self/exe", "g80launcher", "--bt", (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    if (pid < 0) { close(sv[0]); over("no device"); return; }
    B.pid = pid;
    B.t_start = B.t_beat = now;
    B.t_kill = 0;
    chan_init(&B.ch, sv[0]);
    trace("bt-spawn");
    g80_log("bt: %s wants the car's Bluetooth", G.app.m.id);
}

void bt_line(const hosted *a, const char *p)
{
    static const char *const CMD[] = { "search", "paired", "pair", "serial", "connect", "disconnect", "forget", "cancel" };
    uint64_t now = now_ms();
    size_t i, n = strcspn(p, " ");
    char b[60];
    if (!strcmp(p, "on")) {
        if (B.pid > 0 && B.owner == a->pid && !B.why) { if (B.ready) host_say(a->pid, "bt ready"); return; }
        if (!a->m.bluetooth) host_say(a->pid, "bt no manifest");
        else if (!seen(a->pid)) host_say(a->pid, "bt no screen");
        else if (B.pid > 0) B.want = a->pid;     /* the last one is on its way out */
        else start(a->pid, now);
        return;
    }
    if (!strcmp(p, "off")) {
        if (B.want == a->pid) B.want = 0;
        if (B.pid > 0 && B.owner == a->pid && !B.told) end("off", now);
        else host_say(a->pid, "bt gone off");
        return;
    }
    for (i = 0; i < sizeof CMD / sizeof CMD[0]; i++) if (n == strlen(CMD[i]) && !strncmp(p, CMD[i], n)) break;
    if (i == sizeof CMD / sizeof CMD[0] || strlen(p) > 100) {
        g80_log("app %s: unknown bt line: %.60s", a->m.id, p);
        return;
    }
    if (B.pid > 0 && B.owner == a->pid && B.ready && !B.why) { say(p); return; }
    snprintf(b, sizeof b, "bt done %s off", CMD[i]);
    host_say(a->pid, b);
}

uint64_t bt_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    int s;
    if (B.pid <= 0) {
        pid_t w = B.want;
        B.want = 0;
        if (!w) return next;
        if (seen(w)) start(w, now);
        else host_say(w, "bt no screen");
        if (B.pid <= 0) return next;
    }
    if (!B.why) {
        s = seen(B.owner);
        if (s != 1) B.t_cover = 0;
        else if (!B.t_cover) B.t_cover = now + T_COVER_MS;
        if (!s || (B.t_cover && now >= B.t_cover)) end("screen", now);
        else if (!B.ready && now >= B.t_start + T_READY_MS) end("error", now);
    }
    if (B.why) {
        if (now >= B.t_kill) { g80_log("bt: the helper hangs: killed"); kill(B.pid, SIGKILL); B.t_kill = now + T_QUIT_MS; }
        return B.t_kill;
    }
    if (now >= B.t_beat) { say("hb"); B.t_beat = now + T_BEAT_MS; }
    next = B.t_beat;
    if (B.t_cover && B.t_cover < next) next = B.t_cover;
    return next;
}

int bt_reaped(pid_t p, int st)
{
    char b[60];
    if (B.pid <= 0 || p != B.pid) return 0;
    chan_read(&B.ch, on_line, NULL);  /* its last words say why */
    chan_close(&B.ch);
    if (!B.told) {
        g80_log("bt: the helper ended by itself (%s %d)", WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
        snprintf(b, sizeof b, "gone %s", B.why ? B.why : "error");
        over(!B.ready && (!B.why || !strcmp(B.why, "error")) ? "no device" : b);
    }
    if (B.phone) btdev_rescue(B.phone);          /* it did not say that it had let go */
    snprintf(b, sizeof b, "/tmp/g80bt.%ld", (long)p);
    unlink(b);
    B.pid = 0;
    B.ready = 0;
    B.owner = 0;
    B.why = NULL;
    trace("bt-end");
    request_redraw();
    return 1;
}

int bt_pollfds(struct pollfd *p)
{
    if (B.pid <= 0 || B.ch.fd < 0) return 0;
    p->fd = B.ch.fd;
    p->events = POLLIN | (chan_pending(&B.ch) ? POLLOUT : 0);
    p->revents = 0;
    return 1;
}

void bt_io(struct pollfd *p)
{
    if (B.ch.fd < 0 || B.ch.fd != p->fd) return;
    if (p->revents & POLLOUT) chan_flush(&B.ch);
    if ((p->revents & (POLLIN | POLLHUP | POLLERR)) && chan_read(&B.ch, on_line, NULL) != 0) chan_close(&B.ch);
}

int bt_on(void) { return B.pid > 0 && B.ready && !B.told; }

void bt_state(char *out, size_t n)
{
    snprintf(out, n, "%s", B.pid <= 0 ? "off" : B.why ? "ending" : B.ready ? "ready" : "starting");
}
