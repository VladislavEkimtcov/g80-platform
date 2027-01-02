/* shell_core: decisions of the AppXMData shell (spec 10). See shell_core.h. Pure: no I/O of its own. */
#include "shell_core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FG_RESP_MS      250
#define PING_MS         10000
#define PING_MISSES     3
#define READY_MS        20000   /* spawned with a window -> 'ready'; measured 86-357 ms in the emulator */
#define QUIT_KILL_MS    2000
#define MARKER_EVERY_MS 2000
#define MARKER_FOR_MS   180000
#define NAME_RETRY_MS   1000
#define DEATH_WINDOW_MS 60000
#define UPTIME_RESET_MS 300000
#define BC_LOG_MS       60000
#define EV_HEX_MAX      256

/* ---- small helpers ------------------------------------------------------------------------------- */

/* printf-style line into the action log; never fails. */
static void clog(shell_core *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void clog(shell_core *c, const char *fmt, ...)
{
    char line[640];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (c->a.log) c->a.log(c->a.ctx, line);
}

static int64_t now(shell_core *c) { return c->a.now_ms(c->a.ctx); }

static int launcher_alive(const shell_core *c) { return c->lstate == SH_L_SPAWNED || c->lstate == SH_L_READY; }

/* Little-endian int32 at payload offset 20, or -1 when the payload is shorter than 24 bytes. */
static int payload_int20(const uint8_t *p, int n, int *out)
{
    if (!p || n < 24) return 0;
    *out = (int)((uint32_t)p[20] | ((uint32_t)p[21] << 8) | ((uint32_t)p[22] << 16) | ((uint32_t)p[23] << 24));
    return 1;
}

static void launcher_died(shell_core *c, const char *reason);

/* Send one formatted line to a live launcher; an overflow means the launcher is stuck = death. */
static void lsend(shell_core *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void lsend(shell_core *c, const char *fmt, ...)
{
    char line[SHELL_LINE_MAX];
    va_list ap;
    if (!launcher_alive(c)) return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (c->a.launcher_send(c->a.ctx, line) != 0) launcher_died(c, "out-buffer overflow");
}

/* The status bitmap that matches the current state. */
static int status_now(const shell_core *c)
{
    if (c->off) return SH_ST_OFF;
    if (c->auto_disabled) return SH_ST_UNAVAILABLE;
    return SH_ST_STARTING;
}

/* Redraw the status bitmap if we are in front. */
static void draw_if_fg(shell_core *c)
{
    if (c->fg) c->a.x_draw_status(c->a.ctx, status_now(c));
}

/* EVT_RESPONSE_FG (3, cmd APP_BLENDING_OFF) for the request we owe; at most one per request. */
static void respond_fg(shell_core *c)
{
    c->fg_pending = 0;
    c->a.timer_set(c->a.ctx, SH_T_FGRESP, -1);
    c->a.send_uism(c->a.ctx, EVT_RESPONSE_FG, SHELL_APP_ID, SHELL_UISM_ID, 1, NULL, 0, SHELL_DISPLAY);
    clog(c, "FG response sent");
}

/* EVT_KEY_SOFT_BACK: UISM then sends BG (M0). */
static void soft_back(shell_core *c, const char *why)
{
    c->a.send_uism(c->a.ctx, EVT_KEY_SOFT_BACK, SHELL_APP_ID, 0, -1, NULL, 0, SHELL_DISPLAY);
    clog(c, "SOFT_BACK sent (%s)", why);
}

/* EVT_KEY_SOFT_HOME (61): UISM goes to the car's home screen and sends BG, the same as a HOME press. */
static void soft_home(shell_core *c, const char *why)
{
    c->a.send_uism(c->a.ctx, EVT_KEY_SOFT_HOME, SHELL_APP_ID, 0, -1, NULL, 0, SHELL_DISPLAY);
    clog(c, "SOFT_HOME sent (%s)", why);
}

/* ---- tables ---------------------------------------------------------------------------------------- */

const char *shell_key_name(int id, int *kind)
{
    static const char *const tilt[9] = { "ul", "left", "dl", "up", "push", "down", "ur", "right", "dr" };
    *kind = 0;
    switch (id) {
    case 81: case 20: case 38: return "back";
    case 83: case 22: case 40: return "menu";
    case 82: case 21: case 39: return "home";
    case 104: case 105: *kind = 1; return "jog";
    case 103: *kind = 1; return "tune";
    case 80: return "tunepush";
    case 28: case 58: case 437: return "seek+";
    case 29: case 59: case 438: return "seek-";
    default: break;
    }
    if (id >= 84 && id <= 92) return tilt[id - 84];
    if (id >= 93 && id <= 101) return tilt[id - 93];
    return NULL;
}

const char *shell_lang_code(int lang_id)
{
    switch (lang_id) {
    case 12: return "ru";
    case 8: case 21: return "fr";
    case 11: case 22: return "es";
    default: return "en";      /* 1 EN, 6 EN_GB, 7 EN_US and anything unknown */
    }
}

const char *shell_lang_from_argv(int argc, char **argv)
{
    int i;
    for (i = 1; i < argc; i++)
        if (argv[i] && strncmp(argv[i], "-l:", 3) == 0 && argv[i][3] >= '0' && argv[i][3] <= '9')
            return shell_lang_code(atoi(argv[i] + 3));
    return "en";
}

void kill_switch_decide(int (*exists)(void *ctx, const char *path), int (*media)(void *ctx), void *ctx,
                        ks_result *out)
{
    memset(out, 0, sizeof *out);
    if (exists(ctx, SHELL_DISABLED_AUTO)) out->rename_auto = 1;
    if (exists(ctx, SHELL_DISABLED_ONCE)) out->unlink_once = 1;      /* consumed in any case */
    if (exists(ctx, SHELL_DISABLED)) out->reason = "disabled";
    else if (out->unlink_once) out->reason = "disabled.once";
    else if (exists(ctx, SHELL_NAVI_MARKER)) out->reason = "navi";
    else if (media(ctx)) out->reason = "media";
    out->exec_factory = out->reason != NULL;
}

/* ---- line assembler -------------------------------------------------------------------------------- */

void shell_linebuf_reset(shell_linebuf *lb) { lb->len = 0; lb->discarding = 0; }

void shell_linebuf_feed(shell_linebuf *lb, const char *data, size_t n,
                        void (*cb)(void *ctx, const char *line), void *ctx)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char ch = data[i];
        if (ch == '\n') {
            if (lb->discarding) lb->discarding = 0;
            else {
                if (lb->len && lb->buf[lb->len - 1] == '\r') lb->len--;
                lb->buf[lb->len] = 0;
                cb(ctx, lb->buf);
            }
            lb->len = 0;
        } else if (!lb->discarding) {
            if (lb->len >= SHELL_LINE_MAX) {     /* too long: drop it up to the next '\n' */
                lb->discarding = 1;
                lb->len = 0;
                cb(ctx, NULL);
            } else {
                lb->buf[lb->len++] = ch;
            }
        }
    }
}

/* ---- launcher supervision -------------------------------------------------------------------------- */

/* Fork the launcher unless restarts are over; a failed spawn counts as a death. */
static void spawn(shell_core *c)
{
    if (!c->named || !c->launch_started || c->auto_disabled || c->off || c->exiting || launcher_alive(c) ||
        c->lstate == SH_L_QUITTING) return;
    c->lstate = SH_L_SPAWNED;
    c->spawn_ms = now(c);
    c->lwid = c->wid;
    c->ping_n = c->pong_n = 0;
    c->ping_missed = 0;
    if (c->a.launcher_spawn(c->a.ctx, c->wid, c->lang) != 0) {
        launcher_died(c, "spawn failed");
        return;
    }
    /* SH_T_PING is the liveness timer: the ready deadline while SPAWNED, the ping period once READY.
     * Without a window the launcher cannot draw, so the deadline starts when it gets one (x_up). */
    if (c->lwid) c->a.timer_set(c->a.ctx, SH_T_PING, READY_MS);
    clog(c, "launcher spawned (wid=%lu lang=%s)", c->wid, c->lang);
    lsend(c, "hello g80shell/1 wid=%lu lang=%s fg=%d", c->wid, c->lang, c->fg);
}

/* Send quit, kill the group after 2 s. Used by off, the marker and APP_EXIT. */
static void quit_launcher(shell_core *c)
{
    c->a.timer_set(c->a.ctx, SH_T_RESTART, -1);
    c->a.timer_set(c->a.ctx, SH_T_PING, -1);
    if (!launcher_alive(c)) return;
    lsend(c, "quit");
    if (!launcher_alive(c)) return;       /* the send itself found it dead */
    c->lstate = SH_L_QUITTING;
    c->a.timer_set(c->a.ctx, SH_T_KILL, QUIT_KILL_MS);
}

/* Last act of an exit. SIGTERM (and only SIGTERM, and only while we own the name): release app25 and send
 * EVT_REQUEST_ABNORMAL_TERMINATION so UISM relaunches /app/bin/AppXMData (how the installer swaps it). */
static void finish_exit(shell_core *c)
{
    if (c->term && c->named) {
        c->a.bus_release_name(c->a.ctx);
        c->named = 0;
        c->a.send_uism(c->a.ctx, EVT_REQUEST_ABNORMAL_TERMINATION, SHELL_APP_ID, SHELL_UISM_ID, -1, NULL, 0,
                       SHELL_DISPLAY);
        clog(c, "name released, event 3225 sent (UISM relaunches app 25)");
    }
    clog(c, "exit");
    c->a.request_exit(c->a.ctx);
}

/* Launcher gone (any reason): kill its group, answer a pending FG, then exit / stay off / back off and
 * restart / give up after 3 deaths in 60 s. */
static void launcher_died(shell_core *c, const char *reason)
{
    int was_quitting = c->lstate == SH_L_QUITTING, k, recent = 0;
    int64_t t = now(c);
    if (c->lstate == SH_L_NONE) return;
    c->lstate = SH_L_NONE;
    c->a.launcher_kill(c->a.ctx);
    c->a.timer_set(c->a.ctx, SH_T_PING, -1);
    c->a.timer_set(c->a.ctx, SH_T_KILL, -1);
    clog(c, "launcher died: %s", reason);
    if (c->fg_pending) {
        draw_if_fg(c);
        respond_fg(c);
    }
    if (c->exiting) {
        finish_exit(c);
        return;
    }
    if (was_quitting || c->off) {
        draw_if_fg(c);
        return;
    }
    if (t - c->spawn_ms >= UPTIME_RESET_MS) c->deaths = 0;
    c->deaths++;
    c->death_ms[c->death_i] = t;
    c->death_i = (c->death_i + 1) % 3;
    for (k = 0; k < 3; k++)
        if (c->death_ms[k] != INT64_MIN && t - c->death_ms[k] <= DEATH_WINDOW_MS) recent++;
    if (recent >= 3) {
        char why[200];
        c->auto_disabled = 1;
        snprintf(why, sizeof why, "3 launcher deaths in 60 s, last: %s", reason);
        c->a.write_file(c->a.ctx, SHELL_DISABLED_AUTO, why);
        clog(c, "launcher disabled for this boot (%s)", why);
        draw_if_fg(c);
        return;
    }
    draw_if_fg(c);
    {
        long ms = c->deaths == 1 ? 1000 : c->deaths == 2 ? 5000 : 30000;
        c->a.timer_set(c->a.ctx, SH_T_RESTART, ms);
        clog(c, "launcher restart in %ld ms (death %d)", ms, c->deaths);
    }
}

/* Turn Apps off for this run (marker found / launcher said off). */
static void turn_off(shell_core *c, const char *why)
{
    c->off = 1;
    clog(c, "turned off: %s", why);
    quit_launcher(c);
    if (c->fg_pending) respond_fg(c);
    draw_if_fg(c);
}

/* Leave the process: quit the launcher first (2 s), or at once without one. */
static void do_exit(shell_core *c, const char *why)
{
    if (c->exiting) return;
    c->exiting = 1;
    clog(c, "exit requested: %s", why);
    if (c->lstate == SH_L_QUITTING) return;        /* the pending kill timer finishes the job */
    quit_launcher(c);
    if (c->lstate == SH_L_NONE) finish_exit(c);
}

static const char *park_str(int p) { return p == 1 ? "1" : p == 0 ? "0" : "?"; }

/* Send the current Park state to a live launcher. */
static void send_park(shell_core *c)
{
    if (launcher_alive(c)) lsend(c, "parked %s", park_str(c->parked));
}

void shell_on_park(shell_core *c, int parked)
{
    int v = parked == 1 ? 1 : parked == 0 ? 0 : -1;
    if (c->parked == v) return;
    c->parked = v;
    clog(c, "park state -> %s", park_str(v));
    send_park(c);
}

/* ---- the car's pop-ups (spec 10 §3.1) ----------------------------------------------------------------- */

/* Little-endian int32 of the pop-up at byte offset o (o is always inside SH_POP_MIN). */
static int32_t pop_int(const shell_core *c, int o)
{
    const uint8_t *p = c->pop.raw + o;
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

/* EVT_POPUP_RESPONSE: 7 x int32 = type, button, index, value, popup_type, responsesource, 0. cmd 0 = an
 * answer, cmd 1 = "replaced by another pop-up" (all 0 but the last two), as the factory apps send them. */
static void pop_respond(shell_core *c, int replaced, int btn, int value)
{
    int32_t v[7];
    uint8_t b[28];
    int k;
    memset(v, 0, sizeof v);
    if (!replaced) {
        v[0] = pop_int(c, SH_POP_O_TYPE);
        v[1] = btn;
        v[2] = -1;
        v[3] = value;
    }
    v[4] = pop_int(c, SH_POP_O_POPTYPE);
    v[5] = pop_int(c, SH_POP_O_RESPSRC);
    for (k = 0; k < 28; k++) b[k] = (uint8_t)((uint32_t)v[k / 4] >> (8 * (k % 4)));
    c->a.send_uism(c->a.ctx, EVT_POPUP_RESPONSE, SHELL_APP_ID, SHELL_UISM_ID, replaced ? 1 : 0, b, 28, SHELL_DISPLAY);
    clog(c, "popup %d: %s %d", (int)v[4], replaced ? "replaced, answer" : "answer", btn);
}

/* Hand the pop-up to a ready launcher: "popup <seq> <words>", its int32 words in hex as "popup-data" lines
 * ("zN" = N zero words: most of it is empty), "popup-show <seq>". */
static void pop_send(shell_core *c)
{
    char line[1024];
    size_t head, len;
    int k, n = c->pop.n / 4;
    if (!c->pop.up || c->lstate != SH_L_READY) return;
    lsend(c, "popup %u %d", c->pop.seq, n);
    head = len = (size_t)snprintf(line, sizeof line, "popup-data %u", c->pop.seq);
    for (k = 0; k < n && c->lstate == SH_L_READY;) {
        uint32_t w = (uint32_t)pop_int(c, 4 * k);
        int run = 0;
        while (k + run < n && pop_int(c, 4 * (k + run)) == 0) run++;
        if (run > 0) len += (size_t)snprintf(line + len, sizeof line - len, " z%d", run);
        else len += (size_t)snprintf(line + len, sizeof line - len, " %x", (unsigned)w);
        k += run > 0 ? run : 1;
        if (k >= n || len > sizeof line - 16) {      /* a token is at most 9 bytes */
            lsend(c, "%s", line);
            len = head;
        }
    }
    lsend(c, "popup-show %u", c->pop.seq);
}

static void on_popup(shell_core *c, const uint8_t *p, int n)
{
    int32_t old = pop_int(c, SH_POP_O_POPTYPE);
    int was = c->pop.up;
    if (n < SH_POP_MIN) {
        clog(c, "popup of %d bytes ignored (want %d)", n, SH_POP_BYTES);
        return;
    }
    if (was && old != (int32_t)((uint32_t)p[SH_POP_O_POPTYPE] | ((uint32_t)p[SH_POP_O_POPTYPE + 1] << 8) |
                                ((uint32_t)p[SH_POP_O_POPTYPE + 2] << 16) | ((uint32_t)p[SH_POP_O_POPTYPE + 3] << 24)))
        pop_respond(c, 1, 0, 0);
    c->pop.n = (n > SH_POP_BYTES ? SH_POP_BYTES : n) & ~3;
    memset(c->pop.raw, 0, sizeof c->pop.raw);
    memcpy(c->pop.raw, p, (size_t)c->pop.n);
    c->pop.seq++;
    c->pop.up = pop_int(c, SH_POP_O_TYPE) != 0;      /* type 0 = "none": it only takes the old one away */
    clog(c, "popup %d type %d%s", (int)pop_int(c, SH_POP_O_POPTYPE), (int)pop_int(c, SH_POP_O_TYPE),
         launcher_alive(c) ? "" : " (no launcher to draw it)");
    if (c->pop.up) pop_send(c);
    else if (was) lsend(c, "popup-hide");
}

/* Take the pop-up away: the car closed it (10), or it no longer applies. */
static void pop_drop(shell_core *c)
{
    if (!c->pop.up) return;
    c->pop.up = 0;
    if (c->lstate == SH_L_READY) lsend(c, "popup-hide");
}

/* "popup-answer <seq> <button> <value>" from the launcher. */
static void on_popup_answer(shell_core *c, const char *arg)
{
    unsigned seq;
    int btn, value, end = 0;
    if (sscanf(arg, "%u %d %d%n", &seq, &btn, &value, &end) != 3 || arg[end] || btn < 0 || btn > 9 ||
        value < 0 || value > 1) {
        clog(c, "bad popup answer: %.60s", arg);
        return;
    }
    if (!c->pop.up || seq != c->pop.seq) return;     /* the car took it back, or showed another one, first */
    pop_respond(c, 0, btn, value);
    if (!c->pop.raw[SH_POP_O_KEEP]) c->pop.up = 0;
}

/* ---- lifecycle --------------------------------------------------------------------------------------- */

void shell_init(shell_core *c, const shell_actions *a, const char *lang, int off)
{
    int k;
    memset(c, 0, sizeof *c);
    c->a = *a;
    c->parked = -1;
    snprintf(c->lang, sizeof c->lang, "%s", lang ? lang : "en");
    c->off = off ? 1 : 0;
    for (k = 0; k < 3; k++) c->death_ms[k] = INT64_MIN;
}

/* Try to own app25; on success send Registered(1, 25) (the "Register XMDATA" UISM waits for). */
static void try_name(shell_core *c)
{
    if (c->exiting) return;
    if (c->a.bus_request_name(c->a.ctx)) {
        c->named = 1;
        c->a.bus_registered(c->a.ctx);
        c->registered = 1;
        clog(c, "registered (name com.lge.car.afw.app25, Registered(1, 25) sent)");
        c->name_fails = 0;
        spawn(c);                        /* only an owner of app25 runs a launcher */
    } else {
        if (c->name_fails++ % 30 == 0) clog(c, "bus name not primary owner, retrying every 1 s");
        c->a.timer_set(c->a.ctx, SH_T_NAME, NAME_RETRY_MS);
    }
}

void shell_start(shell_core *c)
{
    c->start_ms = now(c);
    try_name(c);
    c->a.timer_set(c->a.ctx, SH_T_MARKER, MARKER_EVERY_MS);
}

void shell_on_bus_up(shell_core *c)
{
    clog(c, "bus connection back");
    try_name(c);
}

/* We no longer own app25 (NameLost, bus gone): another app 25 is in charge. Kill the launcher (not counted
 * as a death), unmap, answer nothing; retry the name (bus_down: the glue reconnects and calls bus_up). */
static void lose_name(shell_core *c, int retry)
{
    c->named = 0;
    c->fg = 0;
    c->parked = -1;
    c->fg_pending = 0;
    c->pop.up = 0;
    c->a.timer_set(c->a.ctx, SH_T_FGRESP, -1);
    c->a.timer_set(c->a.ctx, SH_T_PING, -1);
    c->a.timer_set(c->a.ctx, SH_T_RESTART, -1);
    c->a.timer_set(c->a.ctx, SH_T_KILL, -1);
    if (c->lstate != SH_L_NONE) {
        c->lstate = SH_L_NONE;
        c->a.launcher_kill(c->a.ctx);
        clog(c, "launcher killed (name lost)");
    }
    c->a.x_unmap(c->a.ctx);
    if (c->exiting) {
        finish_exit(c);
        return;
    }
    if (retry) c->a.timer_set(c->a.ctx, SH_T_NAME, NAME_RETRY_MS);
    else c->a.timer_set(c->a.ctx, SH_T_NAME, -1);
}

void shell_on_name_lost(shell_core *c)
{
    if (!c->named) return;
    clog(c, "NameLost com.lge.car.afw.app25");
    c->name_fails = 0;
    lose_name(c, 1);
}

void shell_on_bus_down(shell_core *c)
{
    clog(c, "bus connection lost");
    lose_name(c, 0);
}

void shell_on_x_up(shell_core *c, unsigned long wid)
{
    c->wid = wid;
    clog(c, "X toplevel 0x%lx", wid);
    if (c->fg) {
        c->a.x_map(c->a.ctx);
        if (c->lstate != SH_L_READY) c->a.x_draw_status(c->a.ctx, status_now(c));
    }
    if (!launcher_alive(c)) return;
    if (c->lwid == 0) {
        c->lwid = wid;
        if (c->lstate == SH_L_SPAWNED) c->a.timer_set(c->a.ctx, SH_T_PING, READY_MS);
        lsend(c, "wid %lu", wid);
    } else if (c->lwid != wid) {               /* X restarted: the launcher's window is gone */
        clog(c, "toplevel changed, restarting launcher (not counted)");
        c->lstate = SH_L_NONE;
        c->a.launcher_kill(c->a.ctx);
        c->a.timer_set(c->a.ctx, SH_T_PING, -1);
        c->a.timer_set(c->a.ctx, SH_T_RESTART, 1000);
    }
}

void shell_on_x_down(shell_core *c)
{
    c->wid = 0;
    clog(c, "X connection lost");
}

void shell_begin_launcher(shell_core *c)
{
    c->launch_started = 1;
    if (c->off) clog(c, "off at start: launcher not started");
    spawn(c);
}

void shell_on_sigterm(shell_core *c)
{
    c->term = 1;              /* also upgrades an APP_EXIT already in progress */
    do_exit(c, "SIGTERM");
}

/* ---- UISM events ------------------------------------------------------------------------------------- */

static void on_fg(shell_core *c)
{
    if (c->fg_pending) respond_fg(c);          /* a second request: settle the first one */
    c->fg = 1;
    c->a.x_map(c->a.ctx);
    clog(c, "FG request");
    pop_drop(c);                               /* as the factory apps: a pop-up does not outlive a FG */
    if (c->lstate == SH_L_READY) {
        lsend(c, "fg");
        if (c->lstate == SH_L_READY) {
            c->fg_pending = 1;
            c->a.timer_set(c->a.ctx, SH_T_FGRESP, FG_RESP_MS);
            return;
        }
    } else if (c->lstate == SH_L_SPAWNED) {
        lsend(c, "fg");
    }
    c->a.x_draw_status(c->a.ctx, status_now(c));
    respond_fg(c);
}

static void on_bg(shell_core *c)
{
    c->fg = 0;
    c->a.x_unmap(c->a.ctx);
    clog(c, "BG request");
    if (c->fg_pending) {
        c->fg_pending = 0;
        c->a.timer_set(c->a.ctx, SH_T_FGRESP, -1);
        clog(c, "pending FG response dropped (BG came first)");
    }
    lsend(c, "bg");
    if (c->pop.up) {                           /* left without an answer: button 0, as the factory apps */
        pop_respond(c, 0, 0, 0);
        pop_drop(c);
    }
}

static void on_key(shell_core *c, int id, int cmd, const uint8_t *p, int n, const char *name, int kind)
{
    static const char *const st_name[5] = { "press", "release", "long", "long", "cancel" };
    const char *st = "press";
    int st_i;
    if (!kind) {
        if (!payload_int20(p, n, &st_i)) clog(c, "key %d: no keyStatus (len %d), taken as press", id, n);
        else if (st_i < 0 || st_i > 4) {
            clog(c, "key %d: unknown keyStatus %d dropped", id, st_i);
            return;
        } else st = st_name[st_i];
    }
    if (c->lstate == SH_L_READY) {
        if (kind) lsend(c, "key %s %s %d", name, st, cmd);
        else lsend(c, "key %s %s", name, st);
        return;
    }
    if (!kind && strcmp(name, "back") == 0 && strcmp(st, "press") == 0) soft_back(c, "BACK, launcher not ready");
}

/* Broadcast logging: at most one line per id per minute (small table, oldest slot reused). */
static void log_broadcast(shell_core *c, int id, int cmd, int n)
{
    int k, slot = -1;
    int64_t t = now(c);
    for (k = 0; k < c->bclog_n; k++)
        if (c->bclog[k].id == id) { slot = k; break; }
    if (slot >= 0 && t - c->bclog[slot].ms < BC_LOG_MS) return;
    if (slot < 0) {
        if (c->bclog_n < (int)(sizeof c->bclog / sizeof c->bclog[0])) slot = c->bclog_n++;
        else {
            slot = 0;
            for (k = 1; k < c->bclog_n; k++) if (c->bclog[k].ms < c->bclog[slot].ms) slot = k;
        }
    }
    c->bclog[slot].id = id;
    c->bclog[slot].ms = t;
    clog(c, "broadcast %d cmd %d len %d", id, cmd, n);
}

void shell_on_event(shell_core *c, int id, int src, int tgt, int cmd, const uint8_t *p, int n, int display,
                    int broadcast)
{
    const char *kname;
    int kind, v;
    if (n < 0 || (n > 0 && !p)) n = 0;
    if (!c->named || c->exiting) return;      /* not the app 25 in charge, or leaving: answer nothing */
    if (tgt != SHELL_APP_ID && tgt != SHELL_APP_ALL) return;
    if (id == EVT_LANGUAGE_CHANGED) {                 /* also honoured as a broadcast */
        if (payload_int20(p, n, &v)) {
            snprintf(c->lang, sizeof c->lang, "%s", shell_lang_code(v));
            clog(c, "language %d -> %s", v, c->lang);
            lsend(c, "lang %s", c->lang);
        } else clog(c, "language event without payload (len %d)", n);
        return;
    }
    if (tgt == SHELL_APP_ALL) {     /* never act on other broadcasts (APP_EXIT included: stay alive) */
        log_broadcast(c, id, cmd, n);
        /* Driving-restriction state (Park interlock, docs/36 §1.1): 600 = not in P, 601 = in P. */
        if (id == EVT_DRS_SHOW) { shell_on_park(c, 0); return; }
        if (id == EVT_DRS_HIDE) { shell_on_park(c, 1); return; }
        /* power off: the launcher closes its app so the card goes back to read-only before the power does
         * (docs/37 M8). Passed on as a plain "ev" line, which launchers before 1.3.2 ignore. */
        if ((id == EVT_POWER_STATE_NORMAL_OFF || id == EVT_POWER_STATE_LOGIC_OFF) && launcher_alive(c)) {
            clog(c, "power off (%d): passed to the launcher", id);
            lsend(c, "ev %d %d %d -", id, src, cmd);
        }
        return;
    }
    switch (id) {
    case EVT_REQUEST_FG: on_fg(c); return;
    case EVT_REQUEST_BG: on_bg(c); return;
    case EVT_REQUEST_PRE_FG: clog(c, "PRE_FG"); return;
    case EVT_SHOW_POPUP: on_popup(c, p, n); return;
    case EVT_HIDE_POPUP: clog(c, "popup closed by the car"); pop_drop(c); return;
    case EVT_REQUEST_APP_EXIT: do_exit(c, "EVT_REQUEST_APP_EXIT"); return;
    default: break;
    }
    kname = shell_key_name(id, &kind);
    if (kname) {
        on_key(c, id, cmd, p, n, kname, kind);
        return;
    }
    if (launcher_alive(c)) {
        char hex[EV_HEX_MAX * 2 + 2];
        int k, m = n > EV_HEX_MAX ? EV_HEX_MAX : n;
        for (k = 0; k < m; k++) snprintf(hex + 2 * k, 3, "%02x", p[k]);
        if (m == 0) strcpy(hex, "-");
        lsend(c, "ev %d %d %d %s", id, src, cmd, hex);
    }
}

/* ---- launcher lines ---------------------------------------------------------------------------------- */

void shell_on_launcher_line(shell_core *c, const char *line)
{
    if (!line) {
        clog(c, "launcher line longer than %d bytes dropped", SHELL_LINE_MAX);
        return;
    }
    if (!launcher_alive(c) && c->lstate != SH_L_QUITTING) return;
    if (strcmp(line, "ready") == 0) {
        if (c->lstate != SH_L_SPAWNED) return;
        c->lstate = SH_L_READY;
        c->ping_missed = 0;
        c->a.timer_set(c->a.ctx, SH_T_PING, PING_MS);
        clog(c, "launcher ready (%lld ms after spawn)", (long long)(now(c) - c->spawn_ms));
        send_park(c);
        pop_send(c);                         /* one that came while there was no launcher */
    } else if (strncmp(line, "popup-answer ", 13) == 0) {
        on_popup_answer(c, line + 13);
    } else if (strcmp(line, "drawn") == 0) {
        if (c->fg_pending) respond_fg(c);
    } else if (strcmp(line, "back") == 0) {
        soft_back(c, "launcher");
    } else if (strcmp(line, "home") == 0) {
        soft_home(c, "launcher");
    } else if (strcmp(line, "want-fg") == 0) {
        uint8_t z[20];
        memset(z, 0, sizeof z);
        c->a.send_uism(c->a.ctx, EVT_SOFT_XM_DATA, SHELL_APP_ID, SHELL_UISM_ID, -1, z, (int)sizeof z, SHELL_DISPLAY);
        clog(c, "want-fg: event 136 sent");
    } else if (strncmp(line, "pong ", 5) == 0) {
        char *end;
        unsigned long v = strtoul(line + 5, &end, 10);
        if (end != line + 5 && *end == 0 && v == c->ping_n) {
            c->pong_n = c->ping_n;
            c->ping_missed = 0;
        }
    } else if (strncmp(line, "log ", 4) == 0) {
        clog(c, "launcher: %.500s", line + 4);
    } else if (strcmp(line, "off") == 0) {
        if (c->lstate != SH_L_QUITTING) turn_off(c, "launcher said off");
    } else {
        clog(c, "unknown launcher line: %.80s", line);
    }
}

void shell_on_launcher_dead(shell_core *c, const char *reason) { launcher_died(c, reason ? reason : "?"); }

/* ---- timers ------------------------------------------------------------------------------------------ */

void shell_on_timer(shell_core *c, int id)
{
    switch (id) {
    case SH_T_FGRESP:
        if (c->fg_pending) {
            clog(c, "no 'drawn' within %d ms", FG_RESP_MS);
            respond_fg(c);
        }
        break;
    case SH_T_RESTART:
        spawn(c);
        break;
    case SH_T_PING:
        if (c->lstate == SH_L_SPAWNED) {         /* alive with a window but never sent 'ready' */
            launcher_died(c, "not ready within 20 s");
            break;
        }
        if (c->lstate != SH_L_READY) break;
        if (c->ping_n != c->pong_n) c->ping_missed++;
        else c->ping_missed = 0;
        if (c->ping_missed >= PING_MISSES) {
            launcher_died(c, "hang (3 missed pongs)");
            break;
        }
        c->ping_n++;
        lsend(c, "ping %u", c->ping_n);
        if (c->lstate == SH_L_READY) c->a.timer_set(c->a.ctx, SH_T_PING, PING_MS);
        break;
    case SH_T_KILL:
        if (c->lstate == SH_L_QUITTING) {
            c->lstate = SH_L_NONE;
            c->a.launcher_kill(c->a.ctx);
            clog(c, "launcher killed after quit");
        }
        if (c->exiting) finish_exit(c);
        else draw_if_fg(c);
        break;
    case SH_T_MARKER:
        if (c->markers_done) break;
        if (now(c) - c->start_ms > MARKER_FOR_MS) {
            c->markers_done = 1;
            break;
        }
        if (c->a.markers_present(c->a.ctx)) {
            c->markers_done = 1;
            c->a.write_file(c->a.ctx, SHELL_DISABLED_ONCE, "g80cp_off marker");
            turn_off(c, "g80cp_off marker found");
        } else {
            c->a.timer_set(c->a.ctx, SH_T_MARKER, MARKER_EVERY_MS);
        }
        break;
    case SH_T_NAME:
        if (!c->named) try_name(c);
        break;
    default:
        break;
    }
}
