/* btdev.c: the hands of bt.c (spec 30 section 13): a process of its own, "g80launcher --bt", that has the car's Bluetooth module
 * while an app uses it.
 *
 * The module (LGIT) takes AT commands on /dev/ttyPCH0. The factory phone app holds that line open and reads it, and two readers
 * steal bytes from each other, so the phone app is held still meanwhile. AppBtPhone treats every signal it can catch as a crash,
 * SIGCONT too (it ends, and the car starts it again), so it is not stopped with SIGSTOP but held with ptrace, thread by thread,
 * and let go without a signal: the same process goes on. The kernel lets go by itself when this process ends, however it ends.
 *
 *   g80launcher --bt [--uart DEV] [--phone PID] [--sock PATH]
 *
 * stdin, one command per line (its end = give everything back and quit):
 *   search [SECS] | paired | pair ADDR PIN|auto | serial ADDR | connect ADDR | disconnect | forget ADDR | cancel | hb | quit
 * stdout: held PID | ready | no WHY | found ADDR CLASS NAME | device ADDR CLASS NAME | code DIGITS | done COMMAND ok|WHY [MORE]
 *         | lost | gone WHY | log TEXT                                                      (what they mean: spec 30 section 13)
 *
 * It must never cost the driver the phone: it does not start during a call, and lets go when one comes in, when the launcher is
 * silent for 6 s or gone, and when nobody does anything (90 s, connected 10 min); alarm() ends it if its loop hangs. It never touches a phone:
 * not in a list, not by address. With G80_BT_PHONES=1 (app.json "bluetooth": "phone") it lists the paired phones and connects to the serial port
 * of one, for an app that has a counterpart there; it still finds, pairs and forgets none. It changes no setting of the module. Commands and
 * answers: docs/62. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/ptrace.h>
#endif

#include "launcher.h"
#include "g80_log.h"

#define SPP 32                          /* the module's service bit of the standard serial port (0x1101) */
#define PLACES 5                        /* it knows five devices, P0 to P4 */
#define HB_MS 6000
#define IDLE_MS 90000
#define IDLE_LINK_MS 600000
#define NAMES_MS 40000                  /* after a search: for the names of what was found */
#define WAIT_MS 15000                   /* so long a command waits for a module that connects something else (1004) */
#define MOST 20                         /* devices of one search: the module refuses the whole command (1003) if it is asked for more */
#define CHUNK 512                       /* bytes in one AT&SPTX */

typedef struct { char addr[13], name[64]; int idx, cod, up; } dev;      /* up: connected now (only in the list of what is paired) */

static struct {
    int uart, lis, app;                 /* the module; the socket the app connects to; the app */
    int linked, p;                      /* the serial link is up; its place */
    int phones;                         /* the app may talk to a phone's serial port */
    char sock[100];
    /* from the launcher */
    char ctl[512]; size_t nctl;
    char cmd[160];                      /* the next command, "" = none */
    int busy;                           /* one is running */
    int quit, cancel;
    const char *why;                    /* why it ends; NULL = the launcher said so */
    uint64_t hb, used;
    /* from the module */
    uint8_t in[4096]; size_t nin;
    char lines[4096]; size_t nlines;    /* answer lines since the last command */
    int ok, err, code, call, ask_call, prompt, phone_lines;     /* code: the number of its error, 0 = it gave none */
    int sending;                        /* AT&SPTX runs: its answers are not worth a log line */
    char prompt_line[160];
    uint8_t rx[16384]; size_t nrx;      /* from the device, for the app */
    uint8_t tx[CHUNK]; size_t ntx;      /* from the app, for the device */
    dev found[32]; int nfound;
} S;

static uint64_t ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

__attribute__((format(printf, 1, 2)))
static void say(const char *f, ...)
{
    char b[400];
    va_list v;
    va_start(v, f);
    int n = vsnprintf(b, sizeof b - 1, f, v);
    va_end(v);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    for (int i = 0; i < n; i++) if ((unsigned char)b[i] < 32 || b[i] == 127) b[i] = '?';
    b[n++] = '\n';
    ssize_t r = write(1, b, (size_t)n);     /* non-blocking: a launcher that hangs costs a word only */
    (void)r;
}

static void end_for(const char *why) { if (!S.quit) { S.quit = 1; S.why = why; } }
static int stop(void) { return S.quit || S.cancel || S.call; }
static int is_phone(int cod) { return (cod & 0x1F00) == 0x0200; }

/* ------------------------------------------------------------------ the phone app */
#ifdef __linux__
static char proc_state(long pid)
{
    char p[64], b[512], *q;
    snprintf(p, sizeof p, "/proc/%ld/stat", pid);
    int f = open(p, O_RDONLY);
    if (f < 0) return 0;
    ssize_t n = read(f, b, sizeof b - 1);
    close(f);
    b[n > 0 ? n : 0] = 0;
    q = strrchr(b, ')');
    return q && q[1] ? q[2] : 0;
}
#endif

/* The helper ended in some way it should not: a phone app that is still stopped is better started anew than dead. */
void btdev_rescue(long pid)
{
    if (pid <= 1) return;
#ifdef __linux__
    if (proc_state(pid) != 'T') return;
    g80_log("bt: the phone app was left stopped: woken");
#endif
    kill((pid_t)pid, SIGCONT);
}

static long find_phone(void)
{
    DIR *d = opendir("/proc");
    long pid = 0;
    if (!d) return 0;
    for (struct dirent *e; !pid && (e = readdir(d));) {
        char p[300], c[32] = "";
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        int f = open(p, O_RDONLY);
        if (f < 0) continue;
        ssize_t n = read(f, c, sizeof c - 1);
        close(f);
        c[n > 0 ? n : 0] = 0;
        c[strcspn(c, "\n")] = 0;
        if (!strcmp(c, "AppBtPhone")) pid = atol(e->d_name);
    }
    closedir(d);
    return pid;
}

#ifdef __linux__
#define MAXTHREAD 128
static struct { pid_t t[MAXTHREAD]; int n; } held;

static int stopped(pid_t t, int ms)     /* until an attached thread has stopped; other signals on their way are passed on */
{
    for (int st; ms > 0; ms -= 5) {
        pid_t r = waitpid(t, &st, __WALL | WNOHANG);
        if (r < 0 || (r == t && !WIFSTOPPED(st))) return -1;       /* it ended */
        if (r == t && WSTOPSIG(st) == SIGSTOP) return 0;
        if (r == t) ptrace(PTRACE_CONT, t, NULL, (void *)(long)WSTOPSIG(st));
        usleep(5000);
    }
    return -1;
}

static void let_go(long phone)
{
    (void)phone;
    while (held.n > 0) ptrace(PTRACE_DETACH, held.t[--held.n], NULL, NULL);
}

static int hold(long phone)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/%ld/task", phone);
    for (int found = 1, round = 0; found && round < 20; round++) {      /* until no thread is new */
        DIR *d = opendir(p);
        found = 0;
        if (!d) return -1;
        for (struct dirent *e; (e = readdir(d));) {
            pid_t t = (pid_t)atoi(e->d_name);
            int k = 0;
            while (k < held.n && held.t[k] != t) k++;
            if (t <= 0 || k < held.n) continue;
            if (held.n == MAXTHREAD) { closedir(d); return -1; }
            if (ptrace(PTRACE_ATTACH, t, NULL, NULL) != 0) {
                if (errno == ESRCH) continue;                           /* it has just ended */
                closedir(d);
                return -1;
            }
            found = 1;
            if (stopped(t, 1000) == 0) held.t[held.n++] = t;
            else if (kill(t, 0) == 0 && t == phone) { closedir(d); return -1; }
        }
        closedir(d);
    }
    return held.n ? 0 : -1;
}
#else                                   /* host tests: a stand-in that has no such habits */
static void let_go(long phone) { if (phone > 1) kill((pid_t)phone, SIGCONT); }
static int hold(long phone) { return kill((pid_t)phone, SIGSTOP); }
#endif

/* ------------------------------------------------------------------ reading the module */
/* Everything it says goes into the app's own log, without what belongs to people: texts in quotes (names, numbers) and codes to compare are
 * left out, and of an address only the maker's half stays. */
static void log_line(const char *l)
{
    char t[200];
    const char *q = strchr(l, '"'), *z = strrchr(l, '"'), *num = strrchr(l, ',');
    size_t w = 0;
    for (const char *p = l; *p && w + 1 < sizeof t; p++) {
        size_t hex = strspn(p, "0123456789abcdefABCDEF");
        if (p == q && z > q) { w += (size_t)snprintf(t + w, sizeof t - w, "\"..\""); p = z; if (w >= sizeof t) w = sizeof t - 1; continue; }
        if (hex == 12 && p > l && !isalnum((unsigned char)p[-1])) { w += (size_t)snprintf(t + w, sizeof t - w, "%.6s......", p); p += 11; if (w >= sizeof t) w = sizeof t - 1; continue; }
        if (!strncmp(l, "&SSPP:", 6) && p == num) break;
        t[w++] = *p;
    }
    t[w] = 0;
    say("log < %s", t);
}

/* The number of an error line, 0 if it has none, -1 if the line is no error. The module says "&ECA:<number>:<command>", and a plain "ERROR" only
 * when its error numbers are switched off. */
static int error_of(const char *l)
{
    if (!strncmp(l, "&ECA:", 5)) return atoi(l + 5);
    return strncmp(l, "ERROR", 5) ? -1 : l[5] == ':' ? atoi(l + 6) : 0;
}

static void link_down(void)
{
    if (S.lis >= 0) { close(S.lis); unlink(S.sock); }
    if (S.app >= 0) close(S.app);
    S.lis = S.app = -1;
    S.linked = 0;
    S.nrx = S.ntx = 0;
}

static void on_line(const char *l)
{
    int p, a, c, s = 0, err = error_of(l);
    if (!S.sending || (strcmp(l, "OK") && err != 1004)) log_line(l);
    if (!strcmp(l, "OK")) { S.ok = 1; return; }
    if (err >= 0) { S.err = 1; S.code = err; return; }
    if (!strncmp(l, "RING", 4) || !strncmp(l, "+RING", 5) || !strncmp(l, "&RING", 5) || !strncmp(l, "+CLIP", 5) ||
        !strncmp(l, "+CCWA", 5) || !strncmp(l, "&CLCC", 5)) { S.call = 1; return; }
    if (!strncmp(l, "+CIEV", 5)) { S.ask_call = 1; return; }    /* something at the phone changed: is it a call? */
    if (sscanf(l, "&BSCR:P%d,%d,%d,%d", &p, &a, &c, &s) >= 1 && p != S.p) S.phone_lines++;
    else if (S.linked && s == SPP && a == 1 && c == 0) { S.linked = 0; }
    if (!strncmp(l, "&SSPP:", 6) || !strncmp(l, "&PAIRP:", 7)) {
        S.prompt = l[1] == 'S' ? 2 : 1;
        snprintf(S.prompt_line, sizeof S.prompt_line, "%s", l);
    }
    size_t k = strlen(l);
    if (S.nlines + k + 2 < sizeof S.lines) {
        memcpy(S.lines + S.nlines, l, k);
        S.lines[S.nlines + k] = '\n';
        S.nlines += k + 1;
        S.lines[S.nlines] = 0;
    }
}

static void parse(void)
{
    size_t i = 0;
    for (;;) {
        while (i < S.nin && (S.in[i] == '\r' || S.in[i] == '\n')) i++;
        size_t left = S.nin - i;
        const char *s = (const char *)S.in + i;
        if (!left) break;
        if (!memcmp(s, "&SPRX:", left < 6 ? left : 6)) {        /* &SPRX:<n>,"<n bytes, anything>" */
            size_t k = 6, n = 0;
            while (k < left && k < 12 && isdigit((unsigned char)s[k])) n = n * 10 + (size_t)(s[k++] - '0');
            if (left < 6 || k + 2 > left) break;
            if (n > 2048 || s[k] != ',' || s[k + 1] != '"') { i += 6; continue; }
            if (k + 2 + n + 1 > left) break;
            if (S.nrx + n <= sizeof S.rx) { memcpy(S.rx + S.nrx, s + k + 2, n); S.nrx += n; }
            i += k + 2 + n + 1;
            continue;
        }
        size_t k = 0, w = 0;
        while (k < left && s[k] != '\r' && s[k] != '\n') k++;
        if (k == left) break;
        char l[512];
        for (size_t j = 0; j < k && w + 1 < sizeof l; j++) if (s[j]) l[w++] = s[j];
        l[w] = 0;
        i += k;
        if (w) on_line(l);
    }
    memmove(S.in, S.in + i, S.nin - i);
    S.nin -= i;
    if (S.nin == sizeof S.in) S.nin = 0;    /* no line can be this long: start again */
}

/* ------------------------------------------------------------------ the launcher and the app */
static void commands(void)
{
    ssize_t n = read(0, S.ctl + S.nctl, sizeof S.ctl - 1 - S.nctl);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) { S.quit = 1; return; }
    if (n < 0) return;
    S.nctl += (size_t)n;
    S.ctl[S.nctl] = 0;
    char *p = S.ctl, *e;
    while ((e = strchr(p, '\n'))) {
        *e = 0;
        S.hb = ms_now();
        if (!strcmp(p, "quit")) S.quit = 1;
        else if (!strcmp(p, "cancel")) S.cancel = 1;
        else if (*p && strcmp(p, "hb")) {
            if (S.busy || S.cmd[0]) say("done %.*s busy", (int)strcspn(p, " "), p);
            else snprintf(S.cmd, sizeof S.cmd, "%s", p);
        }
        p = e + 1;
    }
    S.nctl = strlen(p);
    if (S.nctl >= sizeof S.ctl - 1) S.nctl = 0;
    memmove(S.ctl, p, S.nctl);
}

/* One round over everything that can come in, at most ms long. */
static void turn(int ms)
{
    struct pollfd p[4] = { { S.uart, POLLIN, 0 }, { 0, POLLIN, 0 }, { S.lis, POLLIN, 0 }, { S.app, 0, 0 } };
    alarm(5);
    if (S.app >= 0) p[3].events = (short)((S.ntx ? 0 : POLLIN) | (S.nrx ? POLLOUT : 0));
    if (S.quit) p[1].fd = -1;           /* a closed line is readable for ever */
    int r = poll(p, 4, ms);
    if (r > 0 && p[0].revents) {
        ssize_t n = read(S.uart, S.in + S.nin, sizeof S.in - S.nin);
        if (n > 0) { S.nin += (size_t)n; parse(); }
        else if (n == 0 || (errno != EAGAIN && errno != EINTR)) { end_for("error"); usleep(2000); }
    }
    if (r > 0 && p[1].revents) commands();
    if (r > 0 && p[2].revents) {
        int c = accept(S.lis, NULL, NULL);
        if (c >= 0) {                   /* the first one is the app; there is no second */
            fcntl(c, F_SETFD, FD_CLOEXEC);
            fcntl(c, F_SETFL, O_NONBLOCK);
            close(S.lis);
            unlink(S.sock);
            S.lis = -1;
            S.app = c;
        }
    }
    if (S.app >= 0 && S.nrx) {          /* also what came just now */
        ssize_t n = send(S.app, S.rx, S.nrx, 0);
        if (n > 0) { memmove(S.rx, S.rx + n, S.nrx - (size_t)n); S.nrx -= (size_t)n; S.used = ms_now(); }
        else if (errno != EAGAIN && errno != EINTR) S.linked = S.linked ? 2 : 0;
    }
    if (r > 0 && S.app >= 0 && S.app == p[3].fd && p[3].revents & (POLLIN | POLLHUP | POLLERR) && !S.ntx) {
        ssize_t n = read(S.app, S.tx, sizeof S.tx);
        if (n > 0) { S.ntx = (size_t)n; S.used = ms_now(); }
        else if (n == 0 || (errno != EAGAIN && errno != EINTR)) S.linked = S.linked ? 2 : 0;    /* 2: the app closed it */
    }
    if (ms_now() - S.hb > HB_MS) end_for("launcher");
}

/* ------------------------------------------------------------------ commands to the module */
static int put(const void *d, size_t n)
{
    const uint8_t *p = d;
    uint64_t end = ms_now() + 3000;
    while (n) {
        ssize_t w = write(S.uart, p, n);
        if (w > 0) { p += w; n -= (size_t)w; continue; }
        if ((w < 0 && errno != EAGAIN && errno != EINTR) || ms_now() > end) { end_for("error"); return -1; }
        struct pollfd q = { S.uart, POLLOUT, 0 };
        alarm(5);
        poll(&q, 1, 200);
    }
    return 0;
}

static int at(int ms, const char *f, ...) __attribute__((format(printf, 2, 3)));
static int at(int ms, const char *f, ...)       /* 1 OK, -1 ERROR, 0 no answer */
{
    char t[128];
    va_list v;
    va_start(v, f);
    int n = vsnprintf(t, sizeof t - 1, f, v);
    va_end(v);
    S.ok = S.err = S.code = 0;
    S.nlines = 0;
    S.lines[0] = 0;
    say("log > %s", strncmp(t, "AT&PAIR", 7) ? t : "AT&PAIR...");
    t[n++] = '\r';
    if (put(t, (size_t)n)) return 0;
    for (uint64_t end = ms_now() + (uint64_t)ms, now; (now = ms_now()) < end;) {
        turn(end - now > 500 ? 500 : (int)(end - now));
        if (S.ok) return 1;
        if (S.err) return -1;
    }
    return 0;
}

static int busy_code(int c) { return c == 1004 || c == 1009 || c == 1014; }     /* wrong state, another command runs, it is starting */

/* at(), again and again while the module is busy. It searches, pairs and connects only when it is at rest or connected, not while it
 * connects: that is what it does by itself after the car has started, and after a pairing. */
static int at_rest(int ms, const char *cmd)
{
    uint64_t end = ms_now() + WAIT_MS;
    for (int i = 0;; i++) {
        int r = at(ms, "%s", cmd);
        if (r != -1 || !busy_code(S.code) || stop() || ms_now() > end) return r;
        if (!i) at(1000, "AT&BTSTATE?");        /* what it is at, for the log */
        for (uint64_t t = ms_now() + 700; !stop() && ms_now() < t;) turn(200);
    }
}

static const char *refused(void)                /* the answer for the app after a command that did not get its OK */
{
    static char r[24];
    if (stop()) return "canceled";
    if (!S.err || !S.code) return "failed";
    snprintf(r, sizeof r, "refused %d", S.code);
    return r;
}

static char *answer(const char *key)            /* a whole line that begins so */
{
    size_t k = strlen(key);
    for (char *l = S.lines, *e; (e = strchr(l, '\n')); l = e + 1) if (!strncmp(l, key, k)) return l;
    return NULL;
}

static int addr_ok(const char *a)
{
    return strlen(a) == 12 && strspn(a, "0123456789ABCDEF") == 12;
}

/* <n>,"<n bytes>",<addr>,<class>[,<connected>,<the last one>]: by length, names may hold quotes */
static int device(const char *l, dev *d)
{
    int n = atoi(l), i;
    const char *q = strchr(l, '"');
    memset(d, 0, sizeof *d);
    if (!q || n < 0 || (size_t)n > strlen(q + 1)) return -1;
    snprintf(d->name, sizeof d->name, "%.*s", n, q + 1);
    q += 1 + n;
    while (*q == '"' || *q == ',') q++;
    for (i = 0; i < 12; i++) {
        if (!isxdigit((unsigned char)q[i])) return -1;
        d->addr[i] = (char)toupper((unsigned char)q[i]);
    }
    char *e;
    if (q[12] == ',') { d->cod = (int)strtol(q + 13, &e, 16); if (*e == ',') d->up = atoi(e + 1); }
    return 0;
}

static int paired(dev *d)               /* the module's list; -1 = it did not say */
{
    int n = 0;
    if (at(3000, "AT&LPBD") != 1) return -1;
    for (uint64_t end = ms_now() + 600; !answer("&LPBD:END") && ms_now() < end;) turn(100);
    for (char *l = S.lines, *e; n < PLACES && (e = strchr(l, '\n')); l = e + 1) {
        int p;
        const char *q;
        *e = 0;
        if (sscanf(l, "&LPBD:P%d,", &p) == 1 && (q = strchr(l, ',')) && !device(q + 1, &d[n])) d[n++].idx = p;
        *e = '\n';
    }
    return n;
}

/* The place of a device we may touch; -1 = the module does not know it, or it is a phone (and those are not ours now); -2 = no answer.
 * other: the place of another device that is connected now, or -1. */
static int place_of(const char *addr, int *count, int phones, int *other)
{
    dev d[PLACES];
    int n = paired(d);
    if (count) *count = n;
    if (other) *other = -1;
    if (n < 0) return -2;
    for (int i = 0; other && i < n; i++) if (d[i].up && strcmp(d[i].addr, addr)) *other = d[i].idx;
    for (int i = 0; i < n; i++) if (!strcmp(d[i].addr, addr)) return is_phone(d[i].cod) && !phones ? -1 : d[i].idx;
    return -1;
}

static int calling(void)                /* the car's own question: OK alone = no call, &CLCC... = one */
{
    S.ask_call = 0;
    at(2000, "AT&CLCC?");
    return S.call;
}

/* ------------------------------------------------------------------ what an app can ask for */
static const char *do_search(const char *arg)
{
    int secs = *arg ? atoi(arg) : 20, r = 0, lines = 0, odd = 0;
    if (secs < 5 || secs > 60) return "bad";
    S.nfound = 0;
    char cmd[32];
    snprintf(cmd, sizeof cmd, "AT&BDI=1,%d,%d", secs, MOST);
    r = at_rest(3000, cmd);
    if (stop()) { if (r == 1) at(1500, "AT&BDI=0"); return "canceled"; }
    if (r != 1) return refused();
    /* its END ends this. The names are asked after the looking around, some seconds for a device that does not answer: a long wait, not a cut */
    for (uint64_t end = ms_now() + (uint64_t)secs * 1000 + NAMES_MS; !stop() && ms_now() < end;) {
        char *e = strchr(S.lines, '\n');
        if (!e) { turn(200); continue; }
        dev d;
        int i, last = !strncmp(S.lines, "&BDIN:END", 9), mine = !last && !strncmp(S.lines, "&BDIN:", 6);
        const char *q;
        *e = 0;
        lines += mine;
        if (mine && sscanf(S.lines, "&BDIN:I%d,", &i) == 1 && (q = strchr(S.lines, ',')) && !device(q + 1, &d)) {
            d.idx = i;
            for (i = 0; i < S.nfound && strcmp(S.found[i].addr, d.addr); i++) { }
            if (is_phone(d.cod)) say("log search: a phone, left out (class %06X)", (unsigned)d.cod);
            else if (i < (int)(sizeof S.found / sizeof S.found[0])) {
                S.found[i] = d;
                if (i == S.nfound) S.nfound++;
                say("found %s %06X %s", d.addr, (unsigned)d.cod, d.name);
            }
        } else odd += mine;
        S.nlines -= (size_t)(e + 1 - S.lines);
        memmove(S.lines, e + 1, S.nlines + 1);
        if (last) { say("log search: %d answers, %d devices for the app, %d not understood", lines, S.nfound, odd); return "ok"; }
    }
    int canceled = stop();
    say("log search: %s after %d answers, %d not understood", canceled ? "stopped" : "no END", lines, odd);
    if (S.quit || S.call) { at(500, "AT&BDI=0"); return "canceled"; }
    at(1500, "AT&BDI=0");
    for (uint64_t end = ms_now() + 1500; !answer("&BDIN:END") && !S.quit && !S.call && ms_now() < end;) turn(100);     /* it takes no order before */
    return canceled ? "canceled" : "ok";
}

static const char *do_paired(void)
{
    static char r[24];
    dev d[PLACES];
    int n = paired(d);
    if (n < 0) return "failed";
    for (int i = 0; i < n; i++) if (S.phones || !is_phone(d[i].cod)) say("device %s %06X %s", d[i].addr, (unsigned)d[i].cod, d[i].name);
    snprintf(r, sizeof r, "ok %d", n);
    return r;
}

/* Is the question it asked (S.prompt) about this device? Only that one gets an answer; the module may ask about a phone at the same moment. */
static int asked_for(const char *addr)
{
    const char *q = strchr(S.prompt_line, ',');
    if (S.prompt == 2 && q) q = strchr(q + 1, ',');
    while (q && (*q == '"' || *q == ',')) q++;
    return S.prompt && q && !strncasecmp(q, addr, 12);
}

/* Stopped in the middle: the question for the PIN gets a no. Without an answer the module stays busy, and the phone app would get the question. */
static void pair_stop(const char *addr)
{
    for (uint64_t end = ms_now() + (S.call ? 200 : 1000); !answer("&PAIRR:") && ms_now() < end; turn(50)) {
        if (!asked_for(addr)) continue;
        int ssp = S.prompt == 2;
        S.prompt = 0;
        at(500, "%s", ssp ? "AT&SSPP=R0,0" : "AT&PAIRP=R0,1");
    }
}

/* AT&PAIRQ always says OK, and says how it ended only if it has asked something before (&PAIRP, &SSPP) or if it worked: when the device does not
 * answer, or when the module itself says no to it, there is never a line (docs/62). Its state tells: the first number of &BTSTATE is 3 while it pairs.
 * 0 paired, 1 failed, mostly a wrong PIN; 3 it ended without a word; 4 no end in 35 s; -1 it did not start, or stopped */
static int pair_once(int inq, const char *addr, const char *pin)
{
    char cmd[80];
    int r, seen = 0, k = (int)strlen(pin);
    S.prompt = 0;
    /* It keeps as many characters of the PIN as the length has DIGITS, a fault of the module: so 0004 for "1234". It matters when it answers a PIN
     * question by itself (AT&PAIRM=1); the car has it ask (AT&PAIRM=2), and we answer. */
    snprintf(cmd, sizeof cmd, "AT&PAIRQ=I%d,%0*d,\"%s\"", inq, k, k, pin);
    if (at_rest(4000, cmd) != 1) return -1;
    uint64_t t0 = ms_now(), look = t0;          /* it is in state 3 before it says OK */
    while (!stop() && ms_now() < t0 + 35000) {
        char *l = answer("&PAIRR:");
        if (l) return atoi(l + 7);
        if (S.prompt) {
            int ssp = S.prompt == 2, mine = asked_for(addr);
            const char *num = strrchr(S.prompt_line, ',');
            S.prompt = 0;
            if (mine && ssp && num && strlen(num + 1) == 6 && isdigit((unsigned char)num[1])) say("code %s", num + 1);
            if (mine && ssp) {
                r = at(3000, "AT&SSPP=R0,1");
                if (r == -1 && !answer("&PAIRR:")) at(3000, "AT&SSPP=P1,1");        /* the form seen in a car's log */
                continue;
            }
            if (mine) { at(3000, "AT&PAIRP=R0,0,%d,\"%s\"", k, pin); continue; }
        }
        if (ms_now() >= look) {
            int g = 0;
            look = ms_now() + 1500;
            r = at(1500, "AT&BTSTATE?");
            for (uint64_t end = ms_now() + 300; r == 1 && !(l = answer("&BTSTATE:")) && ms_now() < end;) turn(50);
            l = answer("&BTSTATE:");
            if (l) g = atoi(l + 9);
            if (g == 3) seen = 1;
            else if (g && seen > 0 && !S.prompt && !answer("&PAIRR:")) {
                int ms = (int)(ms_now() - t0);
                for (uint64_t end = ms_now() + 500; !answer("&PAIRR:") && ms_now() < end;) turn(100);     /* its line may be on the way */
                if (answer("&PAIRR:")) continue;
                say("log pair: it ended without a word after %d ms", ms);
                return 3;
            } else if (g && !seen) { seen = -1; say("log pair: state %d right after the OK", g); }
            continue;
        }
        turn(200);
    }
    if (stop()) { pair_stop(addr); return -1; }
    return 4;
}

static void unlink_dongle(int ms);

static const char *do_pair(const char *addr, const char *pin)
{
    int n, i, p, r = 1, up;
    size_t k = strlen(pin);
    if (!addr_ok(addr) || k < 1 || k > 16 || strspn(pin, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != k) return "bad";
    unlink_dongle(1000);
    p = place_of(addr, &n, 0, &up);
    if (p >= 0) return "ok";
    if (p == -2) return "failed";
    if (n >= PLACES) return "full";
    /* Beside a connected device the module says OK to the pairing, then no to the device, and nothing to us (seen on a car, 2026-12-29) */
    if (up >= 0) { say("log pair: P%d is connected, the module would reject any other device", up); return "refused 1011"; }
    for (i = 0; i < S.nfound && strcmp(S.found[i].addr, addr); i++) { }
    if (i == S.nfound) return "unknown";
    int any = !strcmp(pin, "auto");
    const char *const pins[2] = { any ? "1234" : pin, "0000" };
    for (int j = 0, quiet = 0; j <= any && !stop();) {
        r = pair_once(S.found[i].idx, addr, pins[j]);
        if (r == 1 || r == 2) { j++; quiet = 0; continue; }         /* wrong PIN: the next one */
        if (r != 3 || quiet++) break;                               /* no answer: once more, a single call can be missed */
        if (place_of(addr, NULL, 0, &up) >= 0) return "ok";
        if (up >= 0) { say("log pair: P%d has connected meanwhile", up); return "refused 1011"; }
    }
    if (stop()) return "canceled";
    if (r == -1) return S.code == 1010 ? "full" : S.code == 1003 ? "unknown" : refused();     /* 1003: no such number in its last search */
    if (r == 0 || (r > 2 && place_of(addr, NULL, 0, NULL) >= 0)) return "ok";        /* it may be paired all the same */
    return r < 3 ? "pin" : "timeout";
}

static const char *do_serial(const char *addr)
{
    int p = addr_ok(addr) ? place_of(addr, NULL, S.phones, NULL) : -1, q, res, bits;
    char cmd[32];
    if (p < 0) return "unknown";
    snprintf(cmd, sizeof cmd, "AT&SDP=P%d", p);
    if (at_rest(8000, cmd) != 1) return refused();
    for (uint64_t end = ms_now() + 12000; !stop() && ms_now() < end; turn(200)) {
        char *l = answer("&SDP:");
        if (l && sscanf(l, "&SDP:P%d,%d,%d", &q, &res, &bits) == 3 && q == p) return res == 0 && (bits & SPP) ? "ok" : "none";
    }
    return stop() ? "canceled" : "failed";
}

static int link_try(int p, int *why)            /* 1 up, 0 refused, -1 no answer or stopped */
{
    char cmd[40];
    snprintf(cmd, sizeof cmd, "AT&BSCQ=P%d,0,%d", p, SPP);
    int r = at_rest(5000, cmd);
    if (r == -1) { *why = S.code; return 0; }
    for (uint64_t end = ms_now() + 20000; r == 1 && !stop() && ms_now() < end; turn(200)) {
        for (char *l = S.lines, *e; (e = strchr(l, '\n')); l = e + 1) {
            int q, a, res, s = 0, x = 0;
            if (sscanf(l, "&BSCR:P%d,%d,%d,%d,%d", &q, &a, &res, &s, &x) < 4 || q != p || a != 0 || s != SPP) continue;
            *why = x;
            return res == 0;
        }
    }
    at(1500, "AT&BSCQ=P%d,2,%d", p, SPP);       /* leave nothing half open */
    return -1;
}

static void unlink_dongle(int ms)
{
    if (S.linked && at(ms, "AT&BSCQ=P%d,1,%d", S.p, SPP) == 1)
        for (uint64_t end = ms_now() + (uint64_t)ms; S.linked && ms_now() < end;) turn(50);
    link_down();
}

static const char *do_connect(const char *addr)
{
    static char r[140];
    struct sockaddr_un a;
    int p = addr_ok(addr) ? place_of(addr, NULL, S.phones, NULL) : -1, why = 0, k;
    if (p < 0) return "unknown";
    unlink_dongle(1000);
    S.p = p;
    k = link_try(p, &why);
    if (k == 0 && why == 1005) {        /* it is connected: left so by a helper that was killed */
        at(2000, "AT&BSCQ=P%d,1,%d", p, SPP);
        for (uint64_t end = ms_now() + 1500; !answer("&BSCR:") && !stop() && ms_now() < end;) turn(100);
    }
    if (k == 0 && why != 1011 && !stop()) k = link_try(p, &why);     /* 1011: another device is connected, and the module takes one only */
    if (k != 1) { snprintf(r, sizeof r, "refused %d", why); return stop() ? "canceled" : k ? "timeout" : r; }
    S.linked = 1;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, S.sock, sizeof S.sock);
    unlink(S.sock);
    mode_t um = umask(0077);
    S.lis = socket(AF_UNIX, SOCK_STREAM, 0);
    k = S.lis < 0 || bind(S.lis, (struct sockaddr *)&a, sizeof a) != 0 || listen(S.lis, 1) != 0;
    umask(um);
    if (k) { say("log no socket: %s", strerror(errno)); unlink_dongle(1000); return "failed"; }
    fcntl(S.lis, F_SETFD, FD_CLOEXEC);
    snprintf(r, sizeof r, "ok %s", S.sock);
    return r;
}

static const char *do_forget(const char *addr)
{
    int p = addr_ok(addr) ? place_of(addr, NULL, 0, NULL) : -1;
    if (p < 0) return "unknown";
    if (S.linked && p == S.p) unlink_dongle(1000);
    return at(4000, "AT&DPA=P%d", p) == 1 ? "ok" : "failed";
}

static void run_command(void)
{
    char c[sizeof S.cmd], *v[3] = { c };
    int n = 1;
    memcpy(c, S.cmd, sizeof c);
    S.cmd[0] = 0;
    v[1] = v[2] = c + strlen(c);
    for (char *p = c; *p && n < 3; p++) if (*p == ' ') { *p = 0; v[n++] = p + 1; }
    S.busy = 1;
    S.cancel = 0;
    const char *r = !strcmp(c, "search") ? do_search(v[1]) : !strcmp(c, "paired") ? do_paired() : !strcmp(c, "pair") ? do_pair(v[1], v[2]) :
                    !strcmp(c, "serial") ? do_serial(v[1]) : !strcmp(c, "connect") ? do_connect(v[1]) : !strcmp(c, "forget") ? do_forget(v[1]) :
                    !strcmp(c, "disconnect") ? (unlink_dongle(1000), "ok") : "bad";
    say("done %.20s %s", c, r);
    S.busy = S.cancel = 0;
    S.used = ms_now();
}

/* What the app wrote goes to the device; the module takes one piece at a time. */
static void send_piece(void)
{
    S.sending = 1;
    for (uint64_t last = ms_now() + 5000; S.linked == 1 && !S.quit && !S.call && ms_now() < last;) {
        char t[CHUNK + 40];
        int k = snprintf(t, 32, "AT&SPTX=%d,\"", (int)S.ntx);
        memcpy(t + k, S.tx, S.ntx);
        k += (int)S.ntx;
        t[k++] = '"';
        t[k++] = '\r';
        S.ok = S.err = S.code = 0;
        S.nlines = 0;
        S.lines[0] = 0;
        if (put(t, (size_t)k)) break;
        for (uint64_t end = ms_now() + 2500; !S.ok && !S.err && ms_now() < end;) turn(100);
        if (S.ok) { S.ntx = 0; break; }
        if (S.err && S.code && !busy_code(S.code)) break;       /* 5001: not connected */
        turn(60);                               /* 1004: still sending the last one */
    }
    S.sending = 0;
    if (!S.ntx) return;
    if (S.linked == 1 && !S.quit && !S.call) { say("log the module takes no more data"); S.linked = 2; }
}

static void on_term(int s) { (void)s; S.quit = 1; }

int btdev_main(int argc, char **argv)
{
    const char *uart = "/dev/ttyPCH0";
    long phone = 0;
    memset(&S, 0, sizeof S);
    S.uart = S.lis = S.app = S.p = -1;
    S.phones = getenv("G80_BT_PHONES") != NULL;
    snprintf(S.sock, sizeof S.sock, "/tmp/g80bt.%ld", (long)getpid());
    for (; argc >= 2; argc -= 2, argv += 2) {
        if (!strcmp(argv[0], "--uart")) uart = argv[1];
        else if (!strcmp(argv[0], "--phone")) phone = atol(argv[1]);
        else if (!strcmp(argv[0], "--sock") && strlen(argv[1]) < sizeof S.sock) strcpy(S.sock, argv[1]);
        else break;
    }
    if (argc) { fprintf(stderr, "g80launcher --bt: bad arguments\n"); return 2; }
    alarm(10);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_term);
    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    fcntl(1, F_SETFL, fcntl(1, F_GETFL) | O_NONBLOCK);
    if (!phone) phone = find_phone();
    if (phone <= 1) { say("no phone"); return 3; }          /* it starts about 30 s after the unit */
    S.uart = open(uart, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (S.uart < 0) { say("log %s: %s", uart, strerror(errno)); say("no device"); return 3; }
    for (int i = 0, quiet = 0; i < 60 && quiet < 4; i++) {  /* a pause in the traffic, so that no answer is cut in two */
        int k = 0;
        quiet = ioctl(S.uart, FIONREAD, &k) == 0 && k > 0 ? 0 : quiet + 1;
        usleep(50000);
    }
    say("held %ld", phone);             /* said before it is true: the launcher then knows whom to wake if this process is killed */
    alarm(30);
    if (hold(phone) != 0) { let_go(phone); btdev_rescue(phone); say("no device"); return 3; }
    S.hb = S.used = ms_now();
    usleep(50000);
    S.busy = 1;
    int up = at(2500, "AT&CLCC?") || at(2500, "AT&CLCC?");  /* the first one may have met the end of an old command */
    S.busy = 0;
    if (!up || S.call || S.quit) {
        let_go(phone);
        if (S.call) say("no call");
        else if (!S.quit) say("no module");
        return 3;
    }
    say("log launcher %s", L_VERSION);
    say("ready");
    while (!S.quit && !S.call) {
        if (S.cmd[0]) run_command();
        else if (S.ntx) send_piece();
        else turn(500);
        if (S.p >= 0 && (S.lis >= 0 || S.app >= 0) && S.linked != 1) {      /* gone by itself, or the app closed it */
            if (S.linked) unlink_dongle(1000);
            link_down();
            say("lost");
        }
        if (S.ask_call && !S.quit && !S.call) calling();
        uint64_t idle = ms_now() - S.used;
        if (idle > (S.linked ? IDLE_LINK_MS : IDLE_MS)) end_for("idle");
    }
    if (S.call) S.why = "call";
    unlink_dongle(250);                 /* a call waits for this: half a second at most */
    let_go(phone);
    close(S.uart);
    if (S.phone_lines) say("log %d lines about other devices came meanwhile; the phone app has not seen them", S.phone_lines);
    say("gone %s", S.why ? S.why : "off");
    return 0;
}
