/* tapp.c — a tiny host test app speaking g80app/1 directly on fd 3 (no SDK), so the launcher tests can
 * make it misbehave on purpose. Behaviour from $TAPP_MODE (comma-separated flags):
 *   unhandled   answer BACK with back-unhandled (default: back-handled)
 *   noback      never answer BACK
 *   ignorequit  ignore "quit", EOF and SIGTERM (only SIGKILL ends it)
 *   crashmenu   abort() on "key menu press"
 *   noping      never answer pings
 *   noready     never send ready
 *   wantfg      send want-fg after receiving "bg" (resident apps)
 *   park        answer BACK with back-handled + park (resident apps, spec 30 §5.1)
 *   wantfgmenu  send want-fg on "key menu press" ... and on "lang" (a parked app gets no keys)
 *   menuvalue   "menu-value vol 0" after ready; answers "menu vol <n>" with its label
 *   spew        write 64 KB to stderr every 20 ms (stderr cap test)
 *   forkchild   fork a helper at start that outlives the app (it ignores SIGTERM; pid in child.pid)
 * $TAPP_TITLE: sent as "title <text>" after ready.
 * Reports into $G80_HEADLESS: pid.txt, env.txt (cwd + the spec 70 variables at start), recv.txt (every line received), beat (a counter rewritten every 20 ms of
 * real time: it stops moving while the process is SIGSTOPped). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char dir[600];
static const char *mode = "";

static int has(const char *flag)
{
    const char *p = mode;
    size_t n = strlen(flag);
    while ((p = strstr(p, flag)) != NULL) {
        if ((p == mode || p[-1] == ',') && (p[n] == 0 || p[n] == ',')) return 1;
        p += n;
    }
    return 0;
}

static void say(const char *s)
{
    char buf[512];
    int n = snprintf(buf, sizeof buf, "%s\n", s);
    ssize_t r = write(3, buf, (size_t)n);
    (void)r;
}

static void record(const char *line)
{
    char p[700];
    FILE *f;
    snprintf(p, sizeof p, "%s/recv.txt", dir);
    f = fopen(p, "a");
    if (f) { fprintf(f, "%s\n", line); fclose(f); }
}

static void beat(unsigned long n)
{
    char p[700], t[700];
    FILE *f;
    snprintf(p, sizeof p, "%s/beat", dir);
    snprintf(t, sizeof t, "%s/beat.tmp", dir);
    f = fopen(t, "w");
    if (!f) return;
    fprintf(f, "%lu\n", n);
    fclose(f);
    rename(t, p);
}

static void on_line(const char *line)
{
    char buf[128];
    record(line);
    if (!strncmp(line, "hello ", 6)) {
        if (!has("noready")) say("ready");
        if (has("menuvalue")) { say("menu-value nosuch 3"); say("menu-value vol"); say("menu-value vol 0"); }
        if (getenv("TAPP_TITLE")) { snprintf(buf, sizeof buf, "title %s", getenv("TAPP_TITLE")); say(buf); }
    } else if (!strcmp(line, "key back press")) {
        if (has("noback")) return;
        say(has("unhandled") ? "back-unhandled" : "back-handled");
        if (has("park")) say("park");
    } else if (!strcmp(line, "key menu press") && has("crashmenu")) {
        abort();
    } else if (!strncmp(line, "ping ", 5)) {
        if (has("noping")) return;
        snprintf(buf, sizeof buf, "pong %s", line + 5); say(buf);
    } else if (!strncmp(line, "menu vol ", 9) && has("menuvalue")) {
        snprintf(buf, sizeof buf, "menu-label vol Volume: %s dB", line + 9); say(buf);
        if (!strcmp(line + 9, "12")) say("menu-value vol 5");    /* it took another value */
    } else if (!strncmp(line, "menu ", 5) && has("menutoggle")) {
        static int tog;
        tog = !tog;
        snprintf(buf, sizeof buf, "menu-label %s Bad cable guard: %s", line + 5, tog ? "Off" : "On");
        say(buf);
        if (has("notice")) say("notice Restart the car to apply this fully.");
    } else if (!strncmp(line, "lang ", 5) && has("wantfgmenu")) {
        say("want-fg");
    } else if (!strcmp(line, "bg")) {
        if (has("wantfg")) say("want-fg");
    } else if (!strcmp(line, "quit")) {
        if (!has("ignorequit")) exit(0);
    }
}

int main(void)
{
    char in[8192];
    size_t len = 0;
    unsigned long n = 0;
    int eof = 0;
    const char *h = getenv("G80_HEADLESS"), *m = getenv("TAPP_MODE");
    if (m) mode = m;
    snprintf(dir, sizeof dir, "%s", h ? h : ".");
    if (has("ignorequit")) signal(SIGTERM, SIG_IGN);
    record("start");
    if (has("forkchild")) {
        pid_t c = fork();
        if (c == 0) {
            signal(SIGTERM, SIG_IGN);
            close(3);
            for (;;) pause();
        }
        if (c > 0) {
            char path[700];
            FILE *f;
            snprintf(path, sizeof path, "%s/child.pid", dir);
            if ((f = fopen(path, "w")) != NULL) { fprintf(f, "%d\n", (int)c); fclose(f); }
        }
    }
    {
        static const char *vars[] = { "G80_APP_ID", "G80_APP_DIR", "G80_DATA_DIR", "G80_LOG_DIR", "HOME", "TMPDIR",
                                       "G80_SAVE_DIR", NULL };
        char path[700], cwd[600];
        FILE *f;
        int i;
        snprintf(path, sizeof path, "%s/env.txt", dir);
        f = fopen(path, "w");
        if (f) {
            fprintf(f, "cwd=%s\n", getcwd(cwd, sizeof cwd) ? cwd : "?");
            for (i = 0; vars[i]; i++) fprintf(f, "%s=%s\n", vars[i], getenv(vars[i]) ? getenv(vars[i]) : "(unset)");
            fclose(f);
        }
        snprintf(path, sizeof path, "%s/pid.txt", dir);
        f = fopen(path, "w");
        if (f) { fprintf(f, "%d\n", (int)getpid()); fclose(f); }
    }
    for (;;) {
        struct pollfd p = { 3, POLLIN, 0 };
        int r = poll(&p, eof ? 0 : 1, 20);
        beat(++n);
        if (has("spew")) {
            static char junk[65536];
            ssize_t w;
            if (!junk[0]) memset(junk, 'x', sizeof junk);
            w = write(2, junk, sizeof junk);
            (void)w;
        }
        if (r < 0 && errno != EINTR) return 1;
        if (r > 0 && (p.revents & POLLNVAL)) { eof = 1; continue; }   /* protocol none: no fd 3 */
        if (r > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t k = read(3, in + len, sizeof in - 1 - len);
            if (k <= 0) {
                record("eof");
                if (!has("ignorequit")) return 0;
                eof = 1;
                continue;
            }
            len += (size_t)k;
            for (;;) {
                char *nl = memchr(in, '\n', len);
                size_t used;
                if (!nl) break;
                *nl = 0;
                on_line(in);
                used = (size_t)(nl - in) + 1;
                memmove(in, nl + 1, len - used);
                len -= used;
            }
            if (len == sizeof in - 1) len = 0;
        }
    }
}
