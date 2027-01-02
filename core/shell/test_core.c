/* Host unit tests of shell_core (spec 10 §9 + integrator additions: SIGTERM/3225, name ownership).
 * Every action is recorded as one text line in a trace; a fake monotonic clock fires the timers. */
#include "shell_core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char trace[1 << 16];
static int64_t clk;
static int64_t deadline[SH_T_COUNT];
static int name_ok = 1, spawn_ok = 1, send_fail, markers, exited, fails, auto_pong = 1;
static shell_core C;

static void tr(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tr(const char *fmt, ...)
{
    va_list ap;
    size_t l = strlen(trace);
    va_start(ap, fmt);
    vsnprintf(trace + l, sizeof trace - l, fmt, ap);
    va_end(ap);
    l = strlen(trace);
    if (l + 1 < sizeof trace) { trace[l] = '\n'; trace[l + 1] = 0; }
}

static void f_send_uism(void *x, int id, int src, int tgt, int cmd, const uint8_t *p, int n, int d)
{
    tr("uism %d %d %d %d len=%d d%d", id, src, tgt, cmd, n, d);
    if (id == EVT_POPUP_RESPONSE) {
        char h[80] = "";
        int k;
        for (k = 0; k < n && k < 32; k++) snprintf(h + 2 * k, 3, "%02x", p[k]);
        tr("answer %s", h);
    }
}
static int f_name(void *x) { tr("name"); return name_ok; }
static void f_reg(void *x) { tr("registered"); }
static void f_release(void *x) { tr("release"); }
static void f_map(void *x) { tr("map"); }
static void f_unmap(void *x) { tr("unmap"); }
static void f_draw(void *x, int w) { tr("draw %d", w); }
static char pending_pong[32];
static void pong_later(const char *l) { snprintf(pending_pong, sizeof pending_pong, "pong %s", l + 5); }
static int f_lsend(void *x, const char *l)
{
    tr("lsend %s", l);
    if (send_fail) return -1;
    if (auto_pong && strncmp(l, "ping ", 5) == 0) pong_later(l);
    return 0;
}
static int f_spawn(void *x, unsigned long wid, const char *lang) { tr("spawn %lu %s", wid, lang); return spawn_ok ? 0 : -1; }
static void f_kill(void *x) { tr("kill"); }
static void f_write(void *x, const char *p, const char *r) { tr("write %s", p); }
static void f_timer(void *x, int id, long ms) { deadline[id] = ms < 0 ? -1 : clk + ms; }
static int64_t f_now(void *x) { return clk; }
static int f_markers(void *x) { return markers; }
static void f_exit(void *x) { tr("exit"); exited = 1; }
static void f_log(void *x, const char *l) { (void)l; }

static const shell_actions ACT = { NULL, f_send_uism, f_name, f_reg, f_release, f_map, f_unmap, f_draw,
                                   f_lsend, f_spawn, f_kill, f_write, f_timer, f_now, f_markers, f_exit, f_log };

/* Advance the fake clock by ms, firing due timers in deadline order. */
static void adv(int64_t ms)
{
    int64_t end = clk + ms;
    for (;;) {
        int k, best = -1;
        for (k = 0; k < SH_T_COUNT; k++)
            if (deadline[k] >= 0 && deadline[k] <= end && (best < 0 || deadline[k] < deadline[best])) best = k;
        if (best < 0) break;
        clk = deadline[best];
        deadline[best] = -1;
        shell_on_timer(&C, best);
        if (pending_pong[0]) {
            char l[32];
            snprintf(l, sizeof l, "%s", pending_pong);
            pending_pong[0] = 0;
            shell_on_launcher_line(&C, l);
        }
    }
    clk = end;
}

static void clr(void) { trace[0] = 0; }
static int count(const char *s)
{
    int n = 0;
    const char *p = trace;
    while ((p = strstr(p, s)) != NULL) { n++; p += strlen(s); }
    return n;
}
static int pos(const char *s) { const char *p = strstr(trace, s); return p ? (int)(p - trace) : -1; }

#define CHECK(cond) do { if (!(cond)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\ntrace:\n%s\n", \
                                                         __FILE__, __LINE__, #cond, trace); } } while (0)

static void reset(const char *lang, int off)
{
    int k;
    clk = 1000000;
    for (k = 0; k < SH_T_COUNT; k++) deadline[k] = -1;
    name_ok = spawn_ok = 1;
    send_fail = markers = exited = 0;
    auto_pong = 1;
    pending_pong[0] = 0;
    clr();
    shell_init(&C, &ACT, lang, off);
}

/* boot with X + ready launcher */
static void boot_ready(void)
{
    reset("en", 0);
    shell_start(&C);
    shell_on_x_up(&C, 4194305);
    shell_begin_launcher(&C);
    shell_on_launcher_line(&C, "ready");
    clr();
}

static void ev(int id, int tgt, int cmd, int status)
{
    uint8_t p[24];
    memset(p, 0, sizeof p);
    p[20] = (uint8_t)status;
    shell_on_event(&C, id, 1, tgt, cmd, p, status < 0 ? 0 : 24, 1, 0);
}

static void t1_boot(void)
{
    reset("en", 0);
    shell_start(&C);
    CHECK(strncmp(trace, "name\nregistered\n", 16) == 0);
    shell_on_x_up(&C, 4194305);
    shell_begin_launcher(&C);
    CHECK(pos("registered") < pos("spawn 4194305 en"));
    CHECK(count("lsend hello g80shell/1 wid=4194305 lang=en fg=0") == 1);
    clr();
    ev(88, 25, 0, 0);
    CHECK(count("lsend") == 0);
    shell_on_launcher_line(&C, "ready");
    ev(88, 25, 0, 0);
    CHECK(count("lsend key push press") == 1);
    /* boot without X: wid=0, then 'wid' line */
    reset("en", 0);
    shell_start(&C);
    shell_begin_launcher(&C);
    CHECK(count("lsend hello g80shell/1 wid=0 lang=en fg=0") == 1);
    shell_on_x_up(&C, 77);
    CHECK(count("lsend wid 77") == 1);
    shell_on_x_up(&C, 78);       /* X restarted: uncounted restart */
    CHECK(count("kill") == 1 && C.deaths == 0);
    adv(1000);
    CHECK(count("spawn 78 en") == 1);
}

static void t2_fg(void)
{
    boot_ready();
    ev(2, 25, 0, -1);
    CHECK(count("map") == 1 && count("lsend fg") == 1 && count("uism 3") == 0);
    shell_on_launcher_line(&C, "drawn");
    CHECK(count("uism 3 25 1 1 len=0 d1") == 1);
    shell_on_launcher_line(&C, "drawn");
    adv(1000);
    CHECK(count("uism 3 ") == 1);
    /* no drawn: response at 250 ms */
    boot_ready();
    ev(2, 25, 0, -1);
    adv(249);
    CHECK(count("uism 3 ") == 0);
    adv(1);
    CHECK(count("uism 3 25 1 1") == 1);
    adv(5000);
    shell_on_launcher_line(&C, "drawn");
    CHECK(count("uism 3 ") == 1);
    /* launcher dead: map + status + immediate response */
    boot_ready();
    shell_on_launcher_dead(&C, "exit 1");
    clr();
    ev(2, 25, 0, -1);
    CHECK(count("map") == 1 && count("draw 0") == 1 && count("uism 3 25 1 1") == 1);
    /* launcher dies while the response is pending: answered once, at once */
    boot_ready();
    ev(2, 25, 0, -1);
    shell_on_launcher_dead(&C, "signal 11");
    adv(1000);
    CHECK(count("uism 3 ") == 1);
}

static void t3_bg_back(void)
{
    boot_ready();
    ev(1, 25, 1, -1);
    CHECK(count("unmap") == 1 && count("lsend bg") == 1);
    reset("en", 0);
    shell_start(&C);
    shell_begin_launcher(&C);
    clr();
    ev(81, 25, 0, 0);
    CHECK(count("uism 60 25 0 -1 len=0 d1") == 1);
    ev(81, 25, 0, 1);              /* release: nothing */
    CHECK(count("uism 60") == 1);
    boot_ready();
    shell_on_launcher_line(&C, "back");
    CHECK(count("uism 60 25 0 -1") == 1);
    shell_on_launcher_line(&C, "want-fg");
    CHECK(count("uism 136 25 1 -1 len=20 d1") == 1);
}

static void t4_deaths(void)
{
    boot_ready();
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 1000);
    adv(1000);
    CHECK(count("spawn") == 1);
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 5000);
    adv(5000);
    CHECK(count("spawn") == 2);
    clr();
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(count("write /usr_data/g80/disabled.auto") == 1);
    adv(600000);
    CHECK(count("spawn") == 0);
    ev(2, 25, 0, -1);
    CHECK(count("uism 3 25 1 1") == 1 && count("draw 1") == 1);
    ev(81, 25, 0, 0);
    CHECK(count("uism 60") == 1);
    /* deaths 61 s apart: back-off 1/5/30, never disabled (each restart comes up ready) */
    boot_ready();
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 1000);
    adv(1000); shell_on_launcher_line(&C, "ready"); adv(60000);
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 5000);
    adv(5000); shell_on_launcher_line(&C, "ready"); adv(56000);
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 30000);
    adv(30000); shell_on_launcher_line(&C, "ready"); adv(31000);
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 30000 && count("disabled.auto") == 0);
    /* 5 min uptime resets the counter */
    adv(30000);
    shell_on_launcher_line(&C, "ready");
    adv(300000);
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(deadline[SH_T_RESTART] == clk + 1000);
    /* spawn failure counts as a death */
    boot_ready();
    spawn_ok = 0;
    shell_on_launcher_dead(&C, "exit 1");
    adv(1000); adv(5000);
    CHECK(count("write /usr_data/g80/disabled.auto") == 1);
    /* overflow = death */
    boot_ready();
    send_fail = 1;
    ev(2, 25, 0, -1);
    CHECK(count("kill") == 1 && count("uism 3 ") == 1);
}

static void t5_ping(void)
{
    char l[32];
    boot_ready();
    auto_pong = 0;
    adv(10000);
    CHECK(count("lsend ping 1") == 1);
    snprintf(l, sizeof l, "pong %u", C.ping_n);
    shell_on_launcher_line(&C, l);
    adv(10000);
    CHECK(count("lsend ping 2") == 1);
    adv(20000);
    CHECK(count("kill") == 0);
    adv(10000);
    CHECK(count("kill") == 1 && deadline[SH_T_RESTART] == clk + 1000);
    shell_on_launcher_line(&C, "pong 2");   /* stale line after death: ignored */
    adv(1000);
    CHECK(count("spawn") == 1);
}

static void t6_marker(void)
{
    boot_ready();
    adv(29000);
    markers = 1;
    ev(2, 25, 0, -1);
    shell_on_launcher_line(&C, "drawn");
    clr();
    adv(2000);
    CHECK(count("write /usr_data/g80/disabled.once") == 1 && count("lsend quit") == 1 && count("draw 2") == 1);
    adv(999);                    /* tick at 30 s, now 31 s: kill due at 32 s */
    CHECK(count("kill") == 0);
    adv(1);
    CHECK(count("kill") == 1);
    adv(60000);
    CHECK(count("spawn") == 0 && count("disabled.once") == 1);
    ev(2, 25, 0, -1);
    CHECK(count("uism 3 ") == 1);
    /* marker at 200 s: ignored */
    boot_ready();
    adv(199000);
    markers = 1;
    adv(60000);
    CHECK(count("write") == 0 && count("quit") == 0);
    /* launcher 'off' line */
    boot_ready();
    ev(2, 25, 0, -1);
    shell_on_launcher_line(&C, "drawn");
    shell_on_launcher_line(&C, "off");
    CHECK(count("lsend quit") == 1 && count("draw 2") == 1);
    shell_on_launcher_dead(&C, "exit 0");
    adv(100000);
    CHECK(count("spawn") == 0);
}

static void t7_lang(void)
{
    char *argv[] = { "AppXMData", "bg", "-vext_display", ":0.2", "-l:12", "-cv:1", NULL };
    char *argv2[] = { "AppXMData", "-l:", NULL };
    CHECK(strcmp(shell_lang_from_argv(6, argv), "ru") == 0);
    CHECK(strcmp(shell_lang_from_argv(2, argv2), "en") == 0);
    CHECK(strcmp(shell_lang_code(7), "en") == 0 && strcmp(shell_lang_code(21), "fr") == 0);
    boot_ready();
    ev(8, 25, 0, 22);
    CHECK(count("lsend lang es") == 1);
    ev(8, 1024, 0, 12);
    CHECK(count("lsend lang ru") == 1);
    ev(8, 25, 0, -1);           /* no payload: nothing */
    CHECK(count("lsend lang") == 2);
}

static void t8_exit(void)
{
    boot_ready();
    ev(510, 25, 0, -1);
    CHECK(count("lsend quit") == 1 && !exited);
    adv(1999);
    CHECK(!exited);
    adv(1);
    CHECK(count("kill") == 1 && exited && count("uism 3225") == 0 && count("release") == 0);
    /* broadcast APP_EXIT: stay alive */
    boot_ready();
    ev(510, 1024, 0, -1);
    adv(5000);
    CHECK(!exited && count("quit") == 0);
    /* SIGTERM: quit, kill after 2 s, release name, 3225, exit (in that order) */
    boot_ready();
    shell_on_sigterm(&C);
    CHECK(count("lsend quit") == 1 && !exited);
    adv(2000);
    CHECK(exited && pos("kill") < pos("release") && pos("release") < pos("uism 3225 25 1 -1 len=0 d1") &&
          pos("uism 3225") < pos("exit"));
    /* SIGTERM, launcher leaves early: at once */
    boot_ready();
    shell_on_sigterm(&C);
    shell_on_launcher_dead(&C, "exit 0");
    CHECK(exited && count("uism 3225") == 1);
    /* SIGTERM without a launcher */
    boot_ready();
    shell_on_launcher_dead(&C, "exit 1");
    shell_on_sigterm(&C);
    CHECK(exited && count("uism 3225") == 1 && count("spawn") == 0);
    adv(10000);
    CHECK(count("spawn") == 0);
    /* SIGTERM while not owning the name: no 3225 */
    reset("en", 0);
    name_ok = 0;
    shell_start(&C);
    shell_begin_launcher(&C);
    shell_on_sigterm(&C);
    CHECK(exited && count("uism 3225") == 0 && count("release") == 0);
    /* SIGTERM during APP_EXIT upgrades to the relaunch path */
    boot_ready();
    ev(510, 25, 0, -1);
    shell_on_sigterm(&C);
    adv(2000);
    CHECK(count("uism 3225") == 1 && count("exit\n") == 1);
}

static int lines_got, nulls_got;
static char last_line[64];
static void lb_cb(void *x, const char *l)
{
    if (!l) { nulls_got++; return; }
    lines_got++;
    snprintf(last_line, sizeof last_line, "%s", l);
}

static void t9_malformed(void)
{
    static char big[10240];
    shell_linebuf lb;
    int k;
    boot_ready();
    shell_on_event(&C, 88, 1, 25, 0, NULL, 4, 1, 0);          /* short payload: press assumed */
    CHECK(count("lsend key push press") == 1);
    ev(88, 25, 0, 9);                                           /* unknown status: dropped */
    CHECK(count("lsend key") == 1);
    ev(999, 25, 7, 0);                                          /* unknown id: forwarded as ev */
    CHECK(count("lsend ev 999 1 7 000000") == 1);
    shell_on_event(&C, 1401, 1, 25, 0, NULL, 0, 1, 0);
    CHECK(count("lsend ev 1401 1 0 -") == 1);
    {
        uint8_t p[1000];
        memset(p, 0xab, sizeof p);
        shell_on_event(&C, 600, 1, 25, 0, p, 1000, 1, 0);
        CHECK(count("abababab") > 0 && strlen(strstr(trace, "lsend ev 600")) < 540);
    }
    clr();
    ev(2, 7, 0, -1);                                            /* not for us */
    ev(9109, 1024, 0, -1); ev(9109, 1024, 0, -1);               /* broadcast: not forwarded */
    CHECK(trace[0] == 0);
    ev(801, 1024, 0, -1);                                       /* power off broadcasts: forwarded */
    CHECK(count("lsend ev 801 ") == 1);
    ev(3211, 1024, 0, -1);
    CHECK(count("lsend ev 3211 ") == 1);
    clr();
    shell_on_launcher_line(&C, "drawn");                       /* without FG */
    shell_on_launcher_line(&C, "frobnicate 1 2 3");
    shell_on_launcher_line(&C, "pong x");
    shell_on_launcher_line(&C, "pong");
    shell_on_launcher_line(&C, "");
    shell_on_launcher_line(&C, NULL);
    CHECK(count("uism") == 0);
    /* 10 KB line through the assembler */
    shell_linebuf_reset(&lb);
    memset(big, 'x', sizeof big);
    shell_linebuf_feed(&lb, big, sizeof big, lb_cb, NULL);
    shell_linebuf_feed(&lb, "\nready\r\npo", 10, lb_cb, NULL);
    shell_linebuf_feed(&lb, "ng 3\n", 5, lb_cb, NULL);
    CHECK(nulls_got == 1 && lines_got == 2 && strcmp(last_line, "pong 3") == 0);
    for (k = 0; k < 3; k++) shell_linebuf_feed(&lb, big, 4096, lb_cb, NULL);
    shell_linebuf_feed(&lb, "\nok\n", 4, lb_cb, NULL);
    CHECK(nulls_got == 2 && strcmp(last_line, "ok") == 0);
    shell_linebuf_feed(&lb, big, 4096, lb_cb, NULL);           /* exactly 4096: kept */
    shell_linebuf_feed(&lb, "\n", 1, lb_cb, NULL);
    CHECK(nulls_got == 2 && lines_got == 4);
    /* two FG requests in a row: two responses, never more */
    boot_ready();
    ev(2, 25, 0, -1); ev(2, 25, 0, -1);
    shell_on_launcher_line(&C, "drawn");
    adv(1000);
    CHECK(count("uism 3 ") == 2);
    /* BG before drawn: the pending response is dropped */
    boot_ready();
    ev(2, 25, 0, -1); ev(1, 25, 0, -1);
    shell_on_launcher_line(&C, "drawn");
    adv(1000);
    CHECK(count("uism 3 ") == 0);
}

static void t10_keys(void)
{
    static const struct { int id; const char *name; } T[] = {
        {81,"back"},{20,"back"},{38,"back"},{83,"menu"},{22,"menu"},{40,"menu"},{82,"home"},{21,"home"},{39,"home"},
        {84,"ul"},{85,"left"},{86,"dl"},{87,"up"},{88,"push"},{89,"down"},{90,"ur"},{91,"right"},{92,"dr"},
        {93,"ul"},{94,"left"},{95,"dl"},{96,"up"},{97,"push"},{98,"down"},{99,"ur"},{100,"right"},{101,"dr"},
        {80,"tunepush"},{28,"seek+"},{58,"seek+"},{437,"seek+"},{29,"seek-"},{59,"seek-"},{438,"seek-"},
    };
    static const char *const st[5] = { "press", "release", "long", "long", "cancel" };
    size_t i;
    int s;
    char want[64];
    for (i = 0; i < sizeof T / sizeof T[0]; i++)
        for (s = 0; s < 5; s++) {
            boot_ready();
            ev(T[i].id, 25, 0, s);
            snprintf(want, sizeof want, "lsend key %s %s\n", T[i].name, st[s]);
            CHECK(count(want) == 1);
        }
    boot_ready();
    ev(104, 25, 3, 0); ev(105, 25, -1, 1); ev(103, 25, -2, -1);
    CHECK(count("lsend key jog press 3\n") == 1 && count("lsend key jog press -1\n") == 1 &&
          count("lsend key tune press -2\n") == 1);
    {
        int kind;
        CHECK(shell_key_name(83, &kind) && shell_key_name(102, &kind) == NULL && shell_key_name(0, &kind) == NULL);
    }
}

static void t11_name(void)
{
    reset("en", 0);
    name_ok = 0;
    shell_start(&C);
    shell_on_x_up(&C, 5);
    shell_begin_launcher(&C);
    CHECK(count("registered") == 0 && count("spawn") == 0);
    ev(2, 25, 0, -1);
    ev(81, 25, 0, 0);
    CHECK(count("uism") == 0 && count("map") == 0);
    adv(5000);
    CHECK(count("name") == 6 && count("spawn") == 0);
    name_ok = 1;
    adv(1000);
    CHECK(count("registered") == 1 && count("spawn 5 en") == 1 && pos("registered") < pos("spawn"));
    shell_on_launcher_line(&C, "ready");
    ev(2, 25, 0, -1);
    clr();
    name_ok = 0;
    shell_on_name_lost(&C);
    CHECK(count("kill") == 1 && count("unmap") == 1 && C.deaths == 0 && !C.fg);
    adv(10000);
    CHECK(count("spawn") == 0 && count("uism") == 0);
    ev(2, 25, 0, -1);
    CHECK(count("uism") == 0);
    name_ok = 1;
    adv(1000);
    CHECK(count("registered") == 1 && count("spawn 5 en") == 1);
    /* bus down / up */
    clr();
    shell_on_bus_down(&C);
    CHECK(count("kill") == 1);
    adv(5000);
    CHECK(count("name") == 0);
    shell_on_bus_up(&C);
    CHECK(count("registered") == 1 && count("spawn") == 1);
    /* start-up switch on but the factory exec failed: registered, never a launcher */
    reset("en", 1);
    shell_start(&C);
    shell_begin_launcher(&C);
    CHECK(count("registered") == 1 && count("spawn") == 0);
    ev(2, 25, 0, -1);
    CHECK(count("draw 2") == 1 && count("uism 3 ") == 1);
}

static const char *fs_files[8];
static int fs_media;
static int fs_exists(void *x, const char *p)
{
    int k;
    for (k = 0; fs_files[k]; k++) if (strcmp(fs_files[k], p) == 0) return 1;
    return 0;
}
static int fs_med(void *x) { return fs_media; }

static void t12_killswitch(void)
{
    ks_result r;
    memset(fs_files, 0, sizeof fs_files); fs_media = 0;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(!r.exec_factory && !r.rename_auto && !r.unlink_once);
    fs_files[0] = SHELL_DISABLED_AUTO;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(!r.exec_factory && r.rename_auto);
    fs_files[1] = SHELL_DISABLED_ONCE;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(r.exec_factory && r.unlink_once && strcmp(r.reason, "disabled.once") == 0);
    fs_files[2] = SHELL_DISABLED;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(r.exec_factory && r.unlink_once && strcmp(r.reason, "disabled") == 0);
    memset(fs_files, 0, sizeof fs_files);
    fs_files[0] = SHELL_NAVI_MARKER;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(r.exec_factory && strcmp(r.reason, "navi") == 0);
    fs_files[0] = NULL; fs_media = 1;
    kill_switch_decide(fs_exists, fs_med, NULL, &r);
    CHECK(r.exec_factory && strcmp(r.reason, "media") == 0);
}

/* A launcher that has a window but never sends 'ready' is a death after 20 s (ultrareview 2026-11-30):
 * restarted with back-off, auto-disabled when it hangs at every start. No window = no deadline. */
static void t13_ready(void)
{
    reset("en", 0);
    shell_start(&C);
    shell_on_x_up(&C, 4194305);
    shell_begin_launcher(&C);
    CHECK(count("spawn 4194305 en") == 1);
    clr();
    adv(19999);
    CHECK(count("kill") == 0);
    adv(1);
    CHECK(count("kill") == 1 && deadline[SH_T_RESTART] == clk + 1000);
    adv(1000 + 20000);                     /* respawn at +1 s, second not-ready death */
    adv(5000 + 20000);                     /* respawn at +5 s, third: 3 deaths in 46 s */
    CHECK(count("spawn") == 2 && count("write /usr_data/g80/disabled.auto") == 1);
    adv(600000);
    CHECK(count("spawn") == 2);
    /* ready in time: the deadline turns into the ping period, nothing dies */
    boot_ready();
    adv(120000);
    CHECK(count("kill") == 0 && count("lsend ping") >= 10);
    /* without X there is no deadline; it starts with the 'wid' line */
    reset("en", 0);
    shell_start(&C);
    shell_begin_launcher(&C);
    adv(120000);
    CHECK(count("kill") == 0);
    clr();
    shell_on_x_up(&C, 77);
    CHECK(count("lsend wid 77") == 1);
    adv(19999);
    CHECK(count("kill") == 0);
    adv(1);
    CHECK(count("kill") == 1);
}

static void t14_park(void)
{
    /* Unknown initially -> sends "parked ?" on ready; DRS broadcasts update and forward. */
    reset("en", 0);
    shell_start(&C);
    shell_on_x_up(&C, 4194305);
    shell_begin_launcher(&C);
    clr();
    shell_on_launcher_line(&C, "ready");
    CHECK(count("lsend parked ?") == 1);
    clr();
    ev(EVT_DRS_HIDE, SHELL_APP_ALL, -1, 0);
    CHECK(count("lsend parked 1") == 1);
    ev(EVT_DRS_HIDE, SHELL_APP_ALL, -1, 0);   /* duplicate: ignored */
    CHECK(count("lsend parked 1") == 1);
    ev(EVT_DRS_SHOW, SHELL_APP_ALL, -1, 0);
    CHECK(count("lsend parked 0") == 1);
    shell_on_park(&C, 1);
    CHECK(count("lsend parked 1") == 2);
    /* Lose name resets park state to unknown. */
    shell_on_name_lost(&C);
    CHECK(C.parked == -1);
}

/* ---- the car's pop-ups */
static uint8_t P[9700];
static void p32(int o, int v) { P[o] = (uint8_t)v; P[o + 1] = (uint8_t)(v >> 8); P[o + 2] = (uint8_t)(v >> 16); P[o + 3] = (uint8_t)(v >> 24); }
static void pw(int o, const char *s) { for (; *s; s++, o += 4) p32(o, *s); }
/* The SD card offer (41) / "Navigation unavailable" (26) as captured: type 5, two buttons / one. */
static void popup(int poptype, int nbtn, int keep)
{
    memset(P, 0, sizeof P);
    p32(0, 5);
    pw(4 + 0x104, "Hi A");
    p32(4 + 0x908, nbtn);
    p32(4 + 0x90c, 0); p32(4 + 0x910, 1);
    p32(9600, keep);
    p32(9608, poptype); p32(9612, 1); p32(9616, 1);
}
static void send_popup(int n) { shell_on_event(&C, 9, 1, 25, -1, P, n, 1, 0); }

static void t15_popup(void)
{
    /* the launcher gets the words, runs of zeros folded; nothing goes to the car before an answer */
    boot_ready();
    popup(41, 2, 0);
    send_popup(9620);
    CHECK(count("lsend popup 1 2405\n") == 1);
    CHECK(count("lsend popup-data 1 5 z65 48 69 20 41 z509 2 z1 1 z1820 29 1 1\n") == 1);
    CHECK(count("lsend popup-show 1\n") == 1 && count("uism") == 0 && count("lsend ev") == 0);
    /* Cancel: byte for byte what the factory Home app sent for it (2026-12-22) */
    clr();
    shell_on_launcher_line(&C, "popup-answer 1 3 0");
    CHECK(count("uism 128 25 1 0 len=28 d1") == 1);
    CHECK(count("answer 0500000003000000ffffffff00000000290000000100000000000000\n") == 1);
    CHECK(count("lsend") == 0);
    shell_on_launcher_line(&C, "popup-answer 1 3 0");          /* only one answer */
    ev(1, 25, 0, -1);                                            /* and BG owes nothing */
    CHECK(count("uism 128") == 1);

    /* another pop-up replaces it: the captured "replaced" answer, then only the new number counts */
    boot_ready();
    popup(26, 1, 0); send_popup(9620);
    popup(41, 2, 0); send_popup(9620);
    CHECK(count("uism 128 25 1 1 len=28 d1") == 1);
    CHECK(count("answer 000000000000000000000000000000001a0000000100000000000000\n") == 1);
    CHECK(pos("uism 128") < pos("lsend popup 2"));
    shell_on_launcher_line(&C, "popup-answer 1 2 0");
    CHECK(count("uism 128") == 1);
    /* the same one again (a countdown in its text): no answer, a new number */
    send_popup(9620);
    CHECK(count("uism 128") == 1 && count("lsend popup-show 3") == 1);

    /* the car closes it (BACK, HOME): hidden, no answer */
    clr();
    ev(10, 25, 0, -1);
    CHECK(count("lsend popup-hide") == 1 && count("uism") == 0);
    ev(10, 25, 0, -1);
    CHECK(count("lsend popup-hide") == 1);

    /* BG with it up: button 0; the launcher hears "bg" first, so its app does not wake up in between */
    popup(41, 2, 0); send_popup(9620);
    clr();
    ev(1, 25, 0, -1);
    CHECK(count("answer 0500000000000000ffffffff00000000290000000100000000000000\n") == 1);
    CHECK(pos("lsend bg") >= 0 && pos("lsend bg") < pos("lsend popup-hide"));

    /* FG drops a stale one */
    popup(41, 2, 0); send_popup(9620);
    clr();
    ev(2, 25, 0, -1);
    CHECK(count("lsend popup-hide") == 1 && pos("lsend popup-hide") < pos("lsend fg") && count("uism 128") == 0);

    /* ignoreautoclose: it stays after an answer */
    popup(41, 2, 1); send_popup(9620);
    clr();
    shell_on_launcher_line(&C, "popup-answer 6 2 1");
    shell_on_launcher_line(&C, "popup-answer 6 1 0");
    CHECK(count("uism 128") == 2 && count("answer 0500000002000000ffffffff01000000") == 1);

    /* a launcher that starts late or again gets it when it is ready */
    clr();
    shell_on_launcher_dead(&C, "exit 1");
    CHECK(count("lsend popup") == 0);
    adv(1000);
    shell_on_launcher_line(&C, "ready");
    CHECK(count("lsend popup-show 6") == 1 && pos("lsend parked") < pos("lsend popup 6"));
    /* type 0 = none */
    clr();
    memset(P, 0, sizeof P); send_popup(9620);
    CHECK(count("lsend popup-hide") == 1 && C.pop.up == 0);

    /* odd sizes: too short is ignored, without "priority" and longer are fine; bad answers are dropped */
    boot_ready();
    popup(41, 2, 0);
    send_popup(9615); send_popup(0);
    CHECK(count("lsend popup") == 0 && C.pop.up == 0);
    send_popup(9616);
    CHECK(count("lsend popup 1 2404\n") == 1);
    send_popup(9700);
    CHECK(count("lsend popup 2 2405\n") == 1);
    clr();
    shell_on_launcher_line(&C, "popup-answer 2 10 0");
    shell_on_launcher_line(&C, "popup-answer 2 2 2");
    shell_on_launcher_line(&C, "popup-answer 2 2 0 x");
    shell_on_launcher_line(&C, "popup-answer 2");
    shell_on_launcher_line(&C, "popup-answer ");
    CHECK(count("uism") == 0 && C.pop.up == 1);
    /* full of garbage: all of it arrives, every line within the limit (f_lsend would cut nothing) */
    memset(P, 0xff, sizeof P);
    clr();
    send_popup(9620);
    CHECK(count("ffffffff") == 2405 && count("lsend popup-show 3") == 1);
    /* not ours any more */
    shell_on_name_lost(&C);
    CHECK(C.pop.up == 0);
}

static void t16_home(void)
{
    boot_ready();
    ev(2, 25, 0, -1);
    shell_on_launcher_line(&C, "drawn");
    clr();
    shell_on_launcher_line(&C, "home");
    CHECK(count("uism 61 25 0 -1 len=0") == 1);
    /* State stays fg=1 until UISM replies with EVT_REQUEST_BG, same as a physical HOME press. */
    CHECK(C.fg == 1);
    ev(1, 25, 0, -1);
    CHECK(C.fg == 0 && count("lsend bg") == 1);
}

int main(void)
{
    t1_boot(); t2_fg(); t3_bg_back(); t4_deaths(); t5_ping(); t6_marker(); t7_lang(); t8_exit();
    t9_malformed(); t10_keys(); t11_name(); t12_killswitch(); t13_ready(); t14_park(); t15_popup(); t16_home();
    if (fails) { fprintf(stderr, "test_core: %d FAILED\n", fails); return 1; }
    printf("test_core: all scenarios passed\n");
    return 0;
}
