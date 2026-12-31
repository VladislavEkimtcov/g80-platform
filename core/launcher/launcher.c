/* launcher.c — g80launcher main: modes (shell / standalone / headless), the poll loop, timers, the shell
 * conversation (g80shell/1, spec 10 §7), settings state, and the headless test script (spec 30 §2, §8).
 *
 * Nothing here blocks: one poll() over the signal self-pipe, the shell socket, the X fd and the open app's
 * socket; children are reaped with waitpid(-1, WNOHANG) only after SIGCHLD; files are written atomically. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "launcher.h"
#include "g80app.h"

lstate G;

static int sigpipe_fd[2] = { -1, -1 };
static FILE *trace_fp;
static char **trace_lines;
static size_t trace_n, trace_cap, trace_cursor;
static char last_sent[L_MAX_LINE + 1];
static char saved[160];              /* launcher.json as it is on the disk */
static uint64_t t_win_retry;

/* ---------------------------------------------------------------- clock, trace, small helpers */

/* real_ms: monotonic wall-independent milliseconds. */
static uint64_t real_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

uint64_t now_ms(void) { return G.headless ? G.vclock : real_ms(); }

void trace(const char *fmt, ...)
{
    char line[600];
    va_list ap;
    if (!G.headless) return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (trace_fp) { fprintf(trace_fp, "%llu %s\n", (unsigned long long)G.vclock, line); fflush(trace_fp); }
    if (trace_n == trace_cap) {
        size_t cap = trace_cap ? trace_cap * 2 : 256;
        char **p = realloc(trace_lines, cap * sizeof *p);
        if (!p) return;
        trace_lines = p;
        trace_cap = cap;
    }
    trace_lines[trace_n] = strdup(line);
    if (trace_lines[trace_n]) trace_n++;
}

void request_redraw(void) { G.dirty = 1; }

void shell_send(const char *line)
{
    trace("S> %s", line);
    snprintf(last_sent, sizeof last_sent, "%s", line);
    if (G.shell.fd >= 0 && chan_send(&G.shell, line) != 0) g80_log("shell: send failed: %.40s", line);
}

void app_title_set(const char *id, const char *t)
{
    int i, free_i = -1;
    for (i = 0; i < L_MAX_APPS; i++) {
        if (!strcmp(G.title_id[i], id)) { snprintf(G.title_txt[i], sizeof G.title_txt[i], "%s", t); return; }
        if (!G.title_id[i][0] && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = 0;   /* table full (more ids than apps ever): reuse a slot */
    snprintf(G.title_id[free_i], sizeof G.title_id[free_i], "%s", id);
    snprintf(G.title_txt[free_i], sizeof G.title_txt[free_i], "%s", t);
}

const char *app_title_get(const char *id)
{
    int i;
    for (i = 0; i < L_MAX_APPS; i++) if (G.title_id[i][0] && !strcmp(G.title_id[i], id)) return G.title_txt[i];
    return "";
}

static void mkdirs_for(const char *file)
{
    char tmp[600];
    size_t i, n = strlen(file);
    if (n >= sizeof tmp) return;
    strcpy(tmp, file);
    for (i = 1; i < n; i++) if (tmp[i] == '/') { tmp[i] = 0; mkdir(tmp, 0755); tmp[i] = '/'; }
}

/* ---------------------------------------------------------------- settings state (§6) */

static void settings_text(char *out, size_t n, const char *focus)
{
    char q[80] = "";
    g80j_quote(q, sizeof q, focus);
    snprintf(out, n, "{\"focus\": %s, \"seek_to_apps\": %s}\n", q, G.seek_apps ? "true" : "false");
}

void settings_save(void)
{
    char buf[sizeof saved];
    const char *id = ui_focused_id();
    settings_text(buf, sizeof buf, id);
    if (!strcmp(buf, saved)) return;
    mkdirs_for(G.state_path);
    if (g80_write_atomic(G.state_path, buf, strlen(buf)) == 0) {
        memcpy(saved, buf, sizeof saved);
        trace("write state %s", id);
    } else {
        g80_log("could not write %s", G.state_path);
    }
}

/* settings_load: the last focused tile id, or "" (missing/corrupt file = defaults). */
static void settings_load(char *id, size_t n)
{
    size_t len = 0;
    char *text = g80_read_file(G.state_path, 4096, &len), err[64];
    g80j *j;
    const char *s;
    id[0] = 0;
    G.seek_apps = 1;
    if (!text) return;
    j = g80j_parse(text, len, err, sizeof err);
    s = g80j_gets(j, "focus", "");
    if (s && strlen(s) < n && strlen(s) <= 32 && line_valid(s)) snprintf(id, n, "%s", s);
    G.seek_apps = g80j_getb(j, "seek_to_apps", 1);   /* 1.18 to 1.20 wrote "seek_apps", false without being asked */
    settings_text(saved, sizeof saved, id);
    g80j_free(j);
    free(text);
}

static void trace_scan(void)
{
    int i;
    char ids[200];
    size_t o = 0;
    ids[0] = 0;
    for (i = 0; i < G.napps && o < sizeof ids - 40; i++) o += (size_t)snprintf(ids + o, sizeof ids - o, " %s", G.apps[i].id);
    g80_log("scan: %d media, %d apps (%s ), %d problems", G.nmedia, G.napps, ids, G.prob.n);
    for (i = 0; i < G.prob.n; i++) g80_log("problem: %s", G.prob.line[i]);
    trace("scan apps=%d problems=%d", G.napps, G.prob.n);
    for (i = 0; i < G.prob.n; i++) trace("problem %s", G.prob.line[i]);
}

void do_rescan(void) { media_poll(1); }

void apps_rescan(void)
{
    char id[40];
    int had = G.napps;
    snprintf(id, sizeof id, "%s", ui_focused_id());
    ui_icons_free();
    G.prob.n = 0;
    G.napps = media_scan_apps(G.apps, L_MAX_APPS, &G.prob);
    /* apps appear on a grid that had none (a card inserted or put back): the focus was on Settings only
     * because nothing else was there, so it goes to the first app */
    if (had == 0 && G.napps > 0 && !strcmp(id, "settings")) snprintf(id, sizeof id, "%s", G.apps[0].id);
    ui_icons_reload();
    ui_focus_id(id);
    ui_after_scan();
    trace_scan();
    svc_sync();      /* services of new apps wait for their start; those of apps that left are stopped */
    request_redraw();
}

int turn_off(void)
{
    char buf[96];
    snprintf(buf, sizeof buf, "%ld turned off in the launcher\n", (long)time(NULL));
    mkdirs_for(G.disabled_path);
    if (g80_write_atomic(G.disabled_path, buf, strlen(buf)) != 0) {
        g80_log("turn off: could not write %s", G.disabled_path);
        return -1;
    }
    g80_log("turned off by the user (%s written)", G.disabled_path);
    trace("write %s", "disabled");
    shell_send("off");
    return 0;
}

/* ---------------------------------------------------------------- lifecycle */

static void finish(int code) __attribute__((noreturn));
static void finish(int code)
{
    settings_save();
    host_kill_all();
    g80_log("exit %d", code);
    trace("exit %d", code);
    if (G.shell.fd >= 0) chan_flush(&G.shell);
    g80_log_close();
    if (trace_fp) fclose(trace_fp);
    _exit(code);   /* no atexit/X teardown: the X connection closes with the process */
}

static void begin_quit(const char *why)
{
    if (G.quitting) return;
    g80_log("quit: %s", why);
    trace("quit %s", why);
    G.quitting = 1;
    media_cancel_pending();
    appop_cancel();
    settings_save();
    host_close_all("launcher quit", 1000, 1500);
    svc_stop_all(1000, 1500);
    G.t_exit = now_ms() + 1800;   /* exit within 2 s whatever the apps do */
}

static void dispatch_key(const keyev *k)
{
    if (G.quitting || keys_shell(k)) return;
    if (G.popup) { switch_drop(); popup_key(k); return; }
    /* after a pop-up: the release of a key that was pressed on it (or of the BACK the car took to close it)
     * is not the app's */
    if (k->status == G80_PRESS) G.key_swallow = 0;
    else if (G.key_swallow) { switch_drop(); return; }
    if (!switch_key(k)) deliver_key(k);
}

void deliver_key(const keyev *k)
{
    if (G.app.active && G.screen == SCR_APP) host_key(k);
    else ui_key(k);
}

static void on_shell_line(void *ud, const char *line)
{
    sh_msg m;
    char out[64];
    (void)ud;
    trace("S< %s", line);
    switch (shell_parse(line, &m)) {
    case SH_HELLO:
        snprintf(G.lang, sizeof G.lang, "%s", m.lang);
        if (m.fg >= 0) { G.fg = m.fg; if (G.fg) G.need_drawn = 1; }
        if (m.has_wid && m.wid && !G.parent_wid) G.parent_wid = m.wid;
        break;
    case SH_WID:
        if (!G.parent_wid) G.parent_wid = m.wid;
        break;
    case SH_FG:
        G.fg = 1;
        do_rescan();   /* the open app keeps its own manifest copy */
        host_fg();
        G.need_drawn = 1;
        request_redraw();
        break;
    case SH_BG:
        G.fg = 0;
        host_bg();
        switch_bg();
        settings_save();
        break;
    case SH_KEY:
        dispatch_key(&m.key);
        break;
    case SH_LANG:
        snprintf(G.lang, sizeof G.lang, "%s", m.lang);
        host_lang(G.lang);
        break;
    case SH_PARKED:
        G.parked = m.parked;
        host_parked(G.parked);
        break;
    case SH_EV:
        /* power off (the shell passes on these two broadcasts): close the app now, so its medium is
         * synced and read-only again before the power goes (docs/37 M8) */
        if (m.ev == EVT_POWER_NORMAL_OFF || m.ev == EVT_POWER_LOGIC_OFF) {
            g80_log("power off (event %ld): closing the app", m.ev);
            settings_save();
            host_close_all("power off", 1000, 2000);
        }
        break;
    case SH_POPUP: if (!G.quitting) popup_begin((unsigned)m.n, (int)m.words); break;
    case SH_POPUP_DATA: popup_data((unsigned)m.n, m.data); break;
    case SH_POPUP_SHOW: if (!G.quitting) popup_show((unsigned)m.n); break;
    case SH_POPUP_HIDE: popup_car_hide(); break;
    case SH_PING:
        snprintf(out, sizeof out, "pong %lu", m.n);
        shell_send(out);
        break;
    case SH_QUIT:
        begin_quit("shell quit");
        break;
    default:
        g80_log("shell: bad line: %.60s", line);
        break;
    }
}

static void draw_frame(void)
{
    cairo_t *cr;
    if (!G.w) return;
    cr = G.w->ops->begin(G.w);
    ui_draw(cr);
    G.w->ops->end(G.w, cr);
    G.dirty = 0;
    G.drawn_once = 1;
    G.t_last_draw = now_ms();
    if (!G.ready_sent) { G.ready_sent = 1; shell_send("ready"); }
    if (G.need_drawn && G.fg) { G.need_drawn = 0; shell_send("drawn"); }
}

static void on_signal(int sig)
{
    int e = errno;
    char c = sig == SIGCHLD ? 'c' : 't';
    if (sigpipe_fd[1] >= 0) { ssize_t r = write(sigpipe_fd[1], &c, 1); (void)r; }
    errno = e;
}

static void setup_signals(void)
{
    struct sigaction sa;
    int i;
    if (pipe(sigpipe_fd) == 0) {
        for (i = 0; i < 2; i++) {
            fcntl(sigpipe_fd[i], F_SETFL, fcntl(sigpipe_fd[i], F_GETFL) | O_NONBLOCK);
            fcntl(sigpipe_fd[i], F_SETFD, FD_CLOEXEC);
        }
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_NOCLDSTOP | SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
}

/* try_window: create the launcher window once the parent is known (shell mode). */
static void try_window(void)
{
    if (G.w || G.headless) return;
    if (G.shellmode && !G.parent_wid) return;
    if (now_ms() < t_win_retry) return;
    G.w = win_x11_open(G.shellmode ? G.parent_wid : 0);
    if (!G.w) { t_win_retry = now_ms() + 2000; g80_log("no window yet, retry in 2 s"); return; }
    request_redraw();
}

/* pump: one poll() round over all fds, at most timeout_ms; handles everything that is ready.
 * Returns 1 if anything happened. */
static int pump(int timeout_ms)
{
    struct pollfd p[7 + L_MAX_SVC];
    int n = 0, i_sig = -1, i_sh = -1, i_x = -1, i_app, n_app, i_svc = -1, n_svc = 0, i_keys, n_keys, i_bt, n_bt, r, act = 0;
    if (sigpipe_fd[0] >= 0) { p[n].fd = sigpipe_fd[0]; p[n].events = POLLIN; i_sig = n++; }
    if (G.shell.fd >= 0) {
        p[n].fd = G.shell.fd; p[n].events = POLLIN | (chan_pending(&G.shell) ? POLLOUT : 0); i_sh = n++;
    }
    if (G.w && G.w->ops->fd(G.w) >= 0) { p[n].fd = G.w->ops->fd(G.w); p[n].events = POLLIN; i_x = n++; }
    i_app = n;
    n_app = host_pollfds(&p[n], 2);
    n += n_app;
    i_svc = n;
    n_svc = svc_pollfds(&p[n], L_MAX_SVC);
    n += n_svc;
    i_keys = n;
    n_keys = keys_pollfds(&p[n]);
    n += n_keys;
    i_bt = n;
    n_bt = bt_pollfds(&p[n]);
    n += n_bt;
    for (r = 0; r < n; r++) p[r].revents = 0;
    /* Xlib may already hold queued events: do not sleep on them */
    if (G.w && i_x >= 0) {
        wev e;
        while (G.w->ops->next_event(G.w, &e)) {
            act = 1;
            timeout_ms = 0;
            switch (e.kind) {
            case WEV_EXPOSE: request_redraw(); break;
            case WEV_DOWN: case WEV_MOVE: case WEV_UP: if (!G.quitting) ui_pointer(e.kind, e.x, e.y); break;
            case WEV_KEY: {
                keyev k;
                memset(&k, 0, sizeof k);
                k.key = g80_key_from_name(e.key);
                k.status = G80_PRESS;
                if (!strcmp(e.key, "jog")) { k.n = e.n; k.has_n = 1; }
                /* the window's keys have no release, so no hold either */
                if (k.key == G80_KEY_MENU && !G.popup && !G.quitting) deliver_key(&k);
                else if (k.key != G80_KEY_NONE) dispatch_key(&k);
                break;
            }
            case WEV_DEAD: g80_log("our window was destroyed"); finish(1);
            default: break;
            }
        }
    }
    r = poll(p, (nfds_t)n, timeout_ms);
    if (r < 0) return errno == EINTR;
    if (r == 0) return act;
    if (i_sig >= 0 && (p[i_sig].revents & POLLIN)) {
        char buf[64];
        ssize_t k, j;
        while ((k = read(sigpipe_fd[0], buf, sizeof buf)) > 0) {
            for (j = 0; j < k; j++) {
                if (buf[j] == 'c') host_reap();
                else begin_quit("SIGTERM");
            }
        }
        act = 1;
    }
    if (i_sh >= 0 && p[i_sh].revents) {
        act = 1;
        if (p[i_sh].revents & POLLOUT) chan_flush(&G.shell);
        if ((p[i_sh].revents & (POLLIN | POLLHUP | POLLERR)) && chan_read(&G.shell, on_shell_line, NULL) != 0) {
            g80_log("shell socket closed");
            chan_close(&G.shell);
            begin_quit("shell gone");
        }
    }
    if (n_app > 0) {
        for (r = 0; r < n_app; r++) if (p[i_app + r].revents) act = 1;
        host_io(&p[i_app], n_app);
    }
    if (n_svc > 0) {
        for (r = 0; r < n_svc; r++) if (p[i_svc + r].revents) act = 1;
        svc_io(&p[i_svc], n_svc);
    }
    if (n_keys && p[i_keys].revents) { act = 1; keys_io(&p[i_keys]); }
    if (n_bt && p[i_bt].revents) { act = 1; bt_io(&p[i_bt]); }
    return act;
}

/* timers: everything due at now; returns the next deadline. */
static uint64_t timers(uint64_t now)
{
    uint64_t next = host_timers(now), t = ui_timers(now);
    if (t < next) next = t;
    t = switch_timers(now);
    if (t < next) next = t;
    t = popup_timers(now);
    if (t < next) next = t;
    t = svc_timers(now);
    if (t < next) next = t;
    t = audio_timers(now);
    if (t < next) next = t;
    t = keys_timers(now);
    if (t < next) next = t;
    t = bt_timers(now);
    if (t < next) next = t;
    if (!G.quitting) {
        t = appop_timers(now); if (t < next) next = t;
        t = media_timers(now); if (t < next) next = t;
    }
    if (G.quitting) {
        if ((host_idle() && svc_idle()) || now >= G.t_exit) finish(0);
        if (G.t_exit < next) next = G.t_exit;
    }
    if (!G.w && t_win_retry && t_win_retry < next) next = t_win_retry;
    return next;
}

/* run_target: the normal loop (shell and standalone modes). */
static int run_target(void)
{
    for (;;) {
        uint64_t now = now_ms(), next;
        int timeout;
        try_window();
        next = timers(now);
        if (G.w && G.dirty && (G.fg || !G.drawn_once)) {
            if (now >= G.t_last_draw + 16) draw_frame();
            else if (G.t_last_draw + 16 < next) next = G.t_last_draw + 16;
        }
        now = now_ms();
        timeout = next == UINT64_MAX ? 60000 : next <= now ? 0 : (int)((next - now) > 60000 ? 60000 : next - now);
        pump(timeout);
    }
}

/* ---------------------------------------------------------------- headless script (spec 30 §2, §8) */

static int script_line_no;

static void script_fail(int code, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void script_fail(int code, const char *fmt, ...)
{
    va_list ap;
    char msg[600];
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "g80launcher script line %d: %s\n", script_line_no, msg);
    trace("script-fail line %d: %s", script_line_no, msg);
    host_kill_all();
    if (trace_fp) fclose(trace_fp);
    _exit(code);
}

/* settle_step: due timers at the current virtual time, a frame if dirty, one real poll round. */
static int settle_step(int real_timeout)
{
    timers(G.vclock);
    if (G.dirty) draw_frame();
    return pump(real_timeout);
}

/* settle: process real I/O until quiet for 40 ms real and no remount helper is running (a slow machine
 * can take longer than 40 ms to run one); virtual time does not move; bounded. */
static void settle(void)
{
    uint64_t t0 = real_ms();
    while ((settle_step(40) || media_helpers_busy()) && real_ms() - t0 < 5000) {}
    timers(G.vclock);
    if (G.dirty) draw_frame();
}

/* advance: move the virtual clock by ms, stopping at every deadline. */
static void advance(uint64_t ms)
{
    uint64_t end = G.vclock + ms;
    settle();
    for (;;) {
        uint64_t next = timers(G.vclock);
        if (next > end) break;
        if (next > G.vclock) G.vclock = next;
        settle();
    }
    G.vclock = end;
    settle();
}

static int trace_contains_from(size_t from, const char *text, size_t *at)
{
    size_t i;
    for (i = from; i < trace_n; i++) {
        if (trace_lines[i][0] == '#' && trace_lines[i][1] == ' ') continue;   /* the script's own echo */
        if (strstr(trace_lines[i], text)) { if (at) *at = i; return 1; }
    }
    return 0;
}

/* state_value: the value of a state key for expect-state. */
static void state_value(const char *k, char *out, size_t n)
{
    static const char *scr[] = { "grid", "app", "settings", "off", "menu", "info", "switch", "services" };
    out[0] = 0;
    if (!strcmp(k, "screen")) snprintf(out, n, "%s", scr[G.screen]);
    else if (!strcmp(k, "focus")) snprintf(out, n, "%s", ui_focused_id());
    else if (!strcmp(k, "switch")) snprintf(out, n, "%s", switch_selected());
    else if (!strcmp(k, "seekapps")) snprintf(out, n, "%d", G.seek_apps);
    else if (!strcmp(k, "page")) snprintf(out, n, "%d", G.focus / 8);
    else if (!strcmp(k, "open")) snprintf(out, n, "%s", G.app.active ? G.app.m.id : "none");
    else if (!strcmp(k, "ready")) snprintf(out, n, "%d", G.app.active && G.app.ready);
    else if (!strcmp(k, "mapped")) snprintf(out, n, "%d", G.app.active && G.app.mapped);
    else if (!strcmp(k, "stopped")) snprintf(out, n, "%d", G.app.active && G.app.stopped);
    else if (!strcmp(k, "parked")) snprintf(out, n, "%d", G.app.active && G.app.parked);
    else if (!strcmp(k, "side")) snprintf(out, n, "%s", G.side.active ? G.side.m.id : "none");
    else if (!strcmp(k, "appmenu")) snprintf(out, n, "%d", G.app.active && G.app.menu);
    else if (!strcmp(k, "popup")) snprintf(out, n, "%d", G.popup);
    else if (!strcmp(k, "menutop")) snprintf(out, n, "%d", ui_menu_top());
    else if (!strcmp(k, "menuedit")) snprintf(out, n, "%s", G.menu_edit ? G.app.m.menu_ids[G.menu_edit - 1] : "none");
    else if (!strcmp(k, "menufocus")) snprintf(out, n, "%d", ui_menu_focus());
    else if (!strncmp(k, "title:", 6)) snprintf(out, n, "%s", app_title_get(k + 6));
    else if (!strcmp(k, "apps")) snprintf(out, n, "%d", G.napps);
    else if (!strcmp(k, "order")) {
        int i;
        size_t o = 0;
        for (i = 0; i < G.napps && o < n; i++)
            o += (size_t)snprintf(out + o, n - o, "%s%s", i ? "," : "", G.apps[i].id);
    }
    else if (!strcmp(k, "customorder")) snprintf(out, n, "%d", G.order_n > 0);
    else if (!strcmp(k, "problems")) snprintf(out, n, "%d", G.prob.n);
    else if (!strcmp(k, "confirm")) snprintf(out, n, "%d", G.confirm);
    else if (!strcmp(k, "menu")) snprintf(out, n, "%d", G.app_menu);
    else if (!strncmp(k, "pinned:", 7)) {
        int i, p = 0;
        for (i = 0; i < G.napps; i++) if (!strcmp(G.apps[i].id, k + 7)) { p = G.apps[i].pinned; break; }
        snprintf(out, n, "%d", p);
    }
    else if (!strcmp(k, "fg")) snprintf(out, n, "%d", G.fg);
    else if (!strcmp(k, "parked-state")) snprintf(out, n, "%s", G.parked == 1 ? "1" : G.parked == 0 ? "0" : "?");
    else if (!strncmp(k, "svc:", 4)) snprintf(out, n, "%s", svc_state(k + 4));
    else if (!strncmp(k, "svcruns:", 8)) snprintf(out, n, "%d", svc_runs(k + 8));
    else if (!strncmp(k, "svcrw:", 6)) snprintf(out, n, "%d", svc_rw(k + 6));
    else if (!strcmp(k, "music") || !strcmp(k, "voice")) audio_state(k, out, n);
    else if (!strcmp(k, "keys")) keys_state(out, n);
    else if (!strcmp(k, "bt")) bt_state(out, n);
    else if (!strcmp(k, "toast")) snprintf(out, n, "%s", G.toast[0] && now_ms() < G.toast_until ? G.toast : "");
    else if (!strcmp(k, "idle")) snprintf(out, n, "%d", host_idle());
    else if (!strcmp(k, "pending")) snprintf(out, n, "%d", media_pending());
    else if (!strcmp(k, "media")) {
        int i;
        size_t o = 0;
        for (i = 0; i < G.nmedia && o < n; i++)
            o += (size_t)snprintf(out + o, n - o, "%s%s", i ? "," : "", strrchr(G.media[i].mp, '/') + 1);
    } else if (!strncmp(k, "refs:", 5) || !strncmp(k, "rw:", 3)) {
        int i;
        const char *name = strchr(k, ':') + 1;
        snprintf(out, n, "none");
        for (i = 0; i < G.nmedia; i++) {
            const char *b = strrchr(G.media[i].mp, '/') + 1;
            if (strcmp(b, name)) continue;
            if (k[0] == 'r' && k[1] == 'e') snprintf(out, n, "%d", G.media[i].refs);
            else snprintf(out, n, "%d", !G.media[i].ro);
        }
    }
    else snprintf(out, n, "?unknown-key");
}

static int two_ints(const char *s, int *x, int *y)
{
    char extra;
    return sscanf(s, "%d %d %c", x, y, &extra) == 2 && *x >= -10000 && *x <= 10000 && *y >= -10000 && *y <= 10000;
}

static void script_cmd(char *line)
{
    char *arg = strchr(line, ' ');
    long v;
    int x, y;
    if (arg) *arg++ = 0;
    else arg = line + strlen(line);
    if (!strcmp(line, "wait")) {
        if (parse_int(arg, 0, 3600000, &v)) script_fail(2, "bad wait");
        advance((uint64_t)v);
    } else if (!strcmp(line, "key")) {
        keyev k;
        if (parse_key(arg, &k)) script_fail(2, "bad key line");
        dispatch_key(&k);
        settle();
    } else if (!strcmp(line, "tap") || !strcmp(line, "down") || !strcmp(line, "move") || !strcmp(line, "up")) {
        if (!two_ints(arg, &x, &y)) script_fail(2, "bad coordinates");
        if (G.app.active && G.app.mapped && y >= (G.app.m.fullscreen ? 0 : L_HDR_H)) {
            trace("ptr->app %d %d", x, y);   /* the app's window gets it (X) */
        } else if (!strcmp(line, "tap")) {
            ui_pointer(WEV_DOWN, x, y);
            ui_pointer(WEV_UP, x, y);
        } else {
            ui_pointer(!strcmp(line, "down") ? WEV_DOWN : !strcmp(line, "move") ? WEV_MOVE : WEV_UP, x, y);
        }
        settle();
    } else if (!strcmp(line, "shell")) {
        on_shell_line(NULL, arg);
        settle();
    } else if (!strcmp(line, "fg") || !strcmp(line, "bg") || !strcmp(line, "quit")) {
        on_shell_line(NULL, line);
        settle();
    } else if (!strcmp(line, "lang")) {
        char l[16];
        snprintf(l, sizeof l, "lang %s", arg);
        on_shell_line(NULL, l);
        settle();
    } else if (!strcmp(line, "shot")) {
        char path[1100];
        size_t i;
        if (!*arg || strlen(arg) > 64) script_fail(2, "bad shot name");
        for (i = 0; arg[i]; i++) if (arg[i] == '/' || arg[i] == '.') script_fail(2, "bad shot name");
        draw_frame();
        snprintf(path, sizeof path, "%s/%s.png", G.hl_dir, arg);
        if (G.w->ops->write_png(G.w, path) != 0) script_fail(3, "could not write %s", path);
        trace("shot %s", arg);
    } else if (!strcmp(line, "expect-sent")) {
        if (strcmp(last_sent, arg)) script_fail(3, "expect-sent '%s', last sent '%s'", arg, last_sent);
    } else if (!strcmp(line, "expect-trace")) {
        size_t at;
        if (!trace_contains_from(trace_cursor, arg, &at)) script_fail(3, "expect-trace '%s' not found", arg);
        trace_cursor = at + 1;
    } else if (!strcmp(line, "expect-not")) {
        if (trace_contains_from(trace_cursor, arg, NULL)) script_fail(3, "expect-not '%s' found", arg);
    } else if (!strcmp(line, "mark")) {
        trace_cursor = trace_n;
    } else if (!strcmp(line, "expect-state")) {
        char key[32], got[200], *eq = strchr(arg, '=');
        if (!eq || eq - arg >= (long)sizeof key) script_fail(2, "bad expect-state");
        memcpy(key, arg, (size_t)(eq - arg));
        key[eq - arg] = 0;
        state_value(key, got, sizeof got);
        if (strcmp(got, eq + 1)) script_fail(3, "expect-state %s: want '%s' got '%s'", key, eq + 1, got);
    } else if (!strcmp(line, "await")) {
        /* await ready | exit | app <line prefix> | trace <text>   (real time, <= 10 s; virtual clock stands
         * still). "app" and "trace" search from the expect-trace cursor (a line that already arrived counts)
         * and move it. */
        uint64_t t0 = real_ms();
        size_t at = 0;
        char pat[600];
        int kind = !strcmp(arg, "ready") ? 1 : !strcmp(arg, "exit") ? 2 : !strncmp(arg, "app ", 4) ? 3 :
                   !strncmp(arg, "trace ", 6) ? 4 : 0;
        if (!kind) script_fail(2, "bad await");
        if (kind == 3) snprintf(pat, sizeof pat, "A< %s %s", G.app.m.id, arg + 4);
        if (kind == 4) snprintf(pat, sizeof pat, "%s", arg + 6);
        for (;;) {
            if (kind == 1 && G.app.active && G.app.ready) break;
            if (kind == 2 && host_idle()) break;
            if ((kind == 3 || kind == 4) && trace_contains_from(trace_cursor, pat, &at)) { trace_cursor = at + 1; break; }
            if (real_ms() - t0 > 10000) script_fail(3, "await %s: timeout", arg);
            settle_step(20);
        }
        settle();
    } else if (!strcmp(line, "poll-mounts")) {
        media_poll(0);   /* what the 2 s tick does, now (the test changed the G80_MOUNTS file) */
        settle();
    } else if (!strcmp(line, "sleep")) {
        uint64_t t0 = real_ms();
        if (parse_int(arg, 0, 10000, &v)) script_fail(2, "bad sleep");
        while (real_ms() - t0 < (uint64_t)v) settle_step(10);
    } else if (!strcmp(line, "check")) {
        int rc;
        if (!*arg) script_fail(2, "empty check");
        fflush(NULL);
        rc = system(arg);
        trace("check rc=%d %s", rc, arg);
        if (rc != 0) script_fail(3, "check failed (%d): %s", rc, arg);
    } else {
        script_fail(2, "unknown command '%s'", line);
    }
}

static int run_headless(void)
{
    const char *sp = getenv("G80_SCRIPT");
    char *text, *line, *save = NULL;
    size_t len = 0;
    G.fg = 1;
    settle();
    if (!sp || !*sp) {
        char path[1100];
        draw_frame();
        snprintf(path, sizeof path, "%s/initial.png", G.hl_dir);
        G.w->ops->write_png(G.w, path);
        begin_quit("no script");
        for (;;) advance(100);
    }
    text = g80_read_file(sp, 1024 * 1024, &len);
    if (!text) { fprintf(stderr, "g80launcher: cannot read script %s\n", sp); return 2; }
    for (line = text; line && *line; line = save) {
        char *nl = strchr(line, '\n');
        size_t n;
        save = nl ? nl + 1 : NULL;
        if (nl) *nl = 0;
        script_line_no++;
        n = strlen(line);
        while (n && (line[n - 1] == ' ' || line[n - 1] == '\r' || line[n - 1] == '\t')) line[--n] = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (!*line || *line == '#') continue;
        trace("# %s", line);
        script_cmd(line);
    }
    free(text);
    begin_quit("end of script");
    for (;;) advance(100);
}

/* ---------------------------------------------------------------- main */

static void path_setup(void)
{
    const char *r = getenv("G80_ROOT"), *l = getenv("G80_LOG_DIR"), *f = getenv("G80_FONT_DIR");
    snprintf(G.root, sizeof G.root, "%s", r && *r ? r : "/usr_data/g80");
    snprintf(G.state_path, sizeof G.state_path, "%s/state/launcher.json", G.root);
    snprintf(G.disabled_path, sizeof G.disabled_path, "%s/disabled", G.root);
    if (l && *l) snprintf(G.log_dir, sizeof G.log_dir, "%s", l);
    else snprintf(G.log_dir, sizeof G.log_dir, "%s/log", G.root);
    if (f && *f) snprintf(G.font_dir, sizeof G.font_dir, "%s", f);
}

int main(int argc, char **argv)
{
    const char *hl = getenv("G80_HEADLESS"), *sfd = getenv("G80_SHELL_FD"), *swid = getenv("G80_SHELL_WID"),
               *lang = getenv("G80_LANG");
    char focus[40];

    if (argc > 1 && !strcmp(argv[1], "--version")) { printf("g80launcher %s\n", L_VERSION); return 0; }
    if (argc > 1 && !strcmp(argv[1], "--keys")) return keydev_main(argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "--bt")) return btdev_main(argc - 2, argv + 2);
    memset(&G, 0, sizeof G);
    G.parked = -1;
    G.shell.fd = -1;
    G.app.ch.fd = -1;
    G.side.ch.fd = -1;
    path_setup();
    g80_log_open(G.log_dir, "launcher", 1024 * 1024);
    snprintf(G.lang, sizeof G.lang, "%s", lang && !lang_valid(lang) ? lang : "en");
    setup_signals();

    if (hl && *hl) {
        char tp[1100];
        G.headless = 1;
        snprintf(G.hl_dir, sizeof G.hl_dir, "%s", hl);
        mkdir(G.hl_dir, 0755);
        snprintf(tp, sizeof tp, "%s/trace.txt", G.hl_dir);
        trace_fp = fopen(tp, "w");
        G.w = win_headless_open();
        if (!G.w) { fprintf(stderr, "g80launcher: no image surface\n"); return 1; }
    } else if (sfd && *sfd) {
        long fd;
        struct stat st;
        if (parse_int(sfd, 3, 1023, &fd) || fstat((int)fd, &st) != 0 || !S_ISSOCK(st.st_mode)) {
            g80_log("G80_SHELL_FD=%s is not a socket: exit 1", sfd);
            return 1;
        }
        G.shellmode = 1;
        chan_init(&G.shell, (int)fd);
        if (swid && *swid) {
            unsigned long w;
            if (!parse_ulong(swid, &w)) G.parent_wid = w;
        }
    } else {
        G.standalone = 1;
        G.fg = 1;
    }
    g80_log("start %s mode, version %s", G.headless ? "headless" : G.shellmode ? "shell" : "standalone",
            L_VERSION);

    settings_load(focus, sizeof focus);
    g80_log("settings: SEEK controls app music %s at the start", G.seek_apps ? "on" : "off");
    G.screen = SCR_GRID;
    media_poll(1);                      /* the media, then the apps on them */
    G.t_mounts = now_ms() + 2000;
    ui_focus_id(focus);
    ui_after_scan();
    G.dirty = 1;

    if (G.headless) return run_headless();
    return run_target();
}
