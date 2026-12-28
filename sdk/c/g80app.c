/* g80app.c — g80_init / g80_run: event loop, timers, fd-3 protocol "g80app/1", X backend (target only)
 * and headless backend (spec 20 §2-§6, protocol master copy spec 30 §5).
 *
 * Modes:
 *   X           (target, no G80_HEADLESS): draw into G80_WID or an own 1280x627 toplevel at (0,93).
 *   headless    G80_HEADLESS=<dir>: ARGB32 image surface, PNGs and proto.txt in <dir>.
 *     + G80_SCRIPT   virtual clock driven by the script (§6); fd 3 (a socket) is read between the steps.
 *     + fd 3 socket  real clock, real poll loop (the launcher's host tests); <dir>/last.png after each frame.
 *     neither        one frame -> <dir>/initial.png, on_quit, exit 0.
 * Robustness: nothing blocks (fd 3 is non-blocking with a 64 KB output buffer), lines > 4096 bytes are
 * dropped, a launcher that goes away (EOF/error on fd 3) ends the app via on_quit + exit(0). */
#include "g80app.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/un.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef G80_TARGET
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <cairo/cairo-xlib.h>
#endif

#define MAX_TIMERS   32
#define LINE_MAX_IN  4096
#define OUTBUF       65536
#define FRAME_MS     16
#define TAP_PX       24
#define TAP_MS       700
#define TOAST_FADE   300

typedef struct {
    int id;              /* 0 = free slot */
    uint64_t due;
    unsigned repeat;
    int flags;
    g80_timer_fn fn;
    void *ud;
} g80_timer;

struct g80_app {
    char id[40];
    char lang[8];
    int parked;          /* 1 = in P, 0 = not in P, -1 = unknown */
    char app_dir[512];
    char save_dir[512];

    int headless;        /* G80_HEADLESS set */
    char hdir[512];
    char script[512];
    int virt;            /* virtual clock */
    uint64_t vclock;
    int proto_fd;        /* headless: <dir>/proto.txt */

    int fd3;             /* launcher socket or -1 */
    char in[LINE_MAX_IN + 1];
    size_t inlen;
    int in_drop;
    char out[OUTBUF];
    size_t outlen;

    const g80_callbacks *cb;
    void *ud;
    int fg, drawn, redraw, quit_req, exiting;
    int in_back, back_unh;
    uint64_t last_frame;
    int w, h;
    cairo_surface_t *surf;

    g80_timer timers[MAX_TIMERS];
    int next_timer_id;

    char title[256];
    char toast[512];
    uint64_t toast_end;

    int pdown, pfar;
    int px, py;
    uint64_t pt;

#ifdef G80_TARGET
    Display *dpy;
    Window win;
    int own_win;
    int win_gone;
    Pixmap pm;
    GC gc;
    Visual *vis;
    int depth;
    Atom wm_delete;
#endif
};

static g80_app *g_app;   /* for the X error handlers */

static void do_exit(g80_app *a) __attribute__((noreturn));
static void script_fail(g80_app *a, int lineno, const char *msg, int code) __attribute__((noreturn));
static void send_line(g80_app *a, const char *line);

/* ---------------------------------------------------------------- small helpers */

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* Monotonic ms; the virtual clock in headless script mode. */
uint64_t g80_now_ms(const g80_app *a)
{
    if (a && a->virt) return a->vclock;
    return mono_ms();
}

static void mkdirs(const char *dir)
{
    char tmp[512];
    size_t n = strlen(dir);
    if (n == 0 || n >= sizeof tmp) return;
    memcpy(tmp, dir, n + 1);
    for (size_t i = 1; i < n; i++)
        if (tmp[i] == '/') { tmp[i] = 0; (void)mkdir(tmp, 0755); tmp[i] = '/'; }
    (void)mkdir(tmp, 0755);
}

static void copy_str(char *dst, size_t dstlen, const char *src)
{
    snprintf(dst, dstlen, "%s", src ? src : "");
}

/* Copy src into dst (dstlen bytes) replacing control characters by spaces and keeping at most maxcp
 * UTF-8 code points; never cuts inside a UTF-8 sequence. */
static void sanitize(char *dst, size_t dstlen, const char *src, size_t maxcp)
{
    size_t o = 0, cps = 0;
    if (!dstlen) return;
    for (const unsigned char *s = (const unsigned char *)(src ? src : ""); *s && cps < maxcp;) {
        size_t n = 1;
        if (*s >= 0xF0) n = 4; else if (*s >= 0xE0) n = 3; else if (*s >= 0xC0) n = 2;
        for (size_t i = 1; i < n; i++) if ((s[i] & 0xC0) != 0x80) { n = 1; break; }
        if (o + n + 1 > dstlen) break;
        if (n == 1) dst[o++] = (*s < 0x20 || *s == 0x7f) ? ' ' : (char)*s;
        else { memcpy(dst + o, s, n); o += n; }
        s += n;
        cps++;
    }
    dst[o] = 0;
}

static int valid_lang(const char *l)
{
    size_t n = strlen(l);
    if (n < 2 || n > 7) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((l[i] >= 'a' && l[i] <= 'z') || l[i] == '-' || l[i] == '_')) return 0;
    return 1;
}

/* Write the back buffer to path atomically (path.tmp + rename). Headless only. */
static void write_png(g80_app *a, const char *path)
{
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    cairo_status_t st = cairo_surface_write_to_png(a->surf, tmp);
    if (st != CAIRO_STATUS_SUCCESS) { g80_log("png write %s: %s", tmp, cairo_status_to_string(st)); unlink(tmp); return; }
    if (rename(tmp, path) != 0) g80_log("png rename %s: %s", path, strerror(errno));
}

/* ---------------------------------------------------------------- fd 3 output */

static void flush_out(g80_app *a)
{
    while (a->fd3 >= 0 && a->outlen > 0) {
        ssize_t w = write(a->fd3, a->out, a->outlen);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            g80_log("fd3 write: %s", strerror(errno));
            a->outlen = 0;   /* the read side sees EOF/error and ends the app */
            return;
        }
        memmove(a->out, a->out + w, a->outlen - (size_t)w);
        a->outlen -= (size_t)w;
    }
}

/* Send one protocol line (no newline in line). Headless: also appended to <dir>/proto.txt. */
static void send_line(g80_app *a, const char *line)
{
    size_t n = strlen(line);
    if (a->proto_fd >= 0) {
        char buf[LINE_MAX_IN + 2];
        if (n > LINE_MAX_IN) n = LINE_MAX_IN;
        memcpy(buf, line, n);
        buf[n] = '\n';
        ssize_t w = write(a->proto_fd, buf, n + 1);
        (void)w;
    }
    if (a->fd3 < 0) return;
    if (n > LINE_MAX_IN) n = LINE_MAX_IN;
    if (a->outlen + n + 1 > OUTBUF) {
        flush_out(a);
        if (a->outlen + n + 1 > OUTBUF) { g80_log("fd3: output buffer full, dropped '%.40s'", line); return; }
    }
    memcpy(a->out + a->outlen, line, n);
    a->out[a->outlen + n] = '\n';
    a->outlen += n + 1;
    flush_out(a);
}

/* ---------------------------------------------------------------- lifecycle */

/* on_quit (once), flush fd 3 for at most ~200 ms, exit(0). */
static void do_exit(g80_app *a)
{
    if (!a->exiting) {
        a->exiting = 1;
        if (a->cb && a->cb->on_quit) a->cb->on_quit(a, a->ud);
    }
    for (int i = 0; i < 4 && a->fd3 >= 0 && a->outlen > 0; i++) {
        struct pollfd p = { a->fd3, POLLOUT, 0 };
        if (poll(&p, 1, 50) > 0) flush_out(a);
    }
    g80_log("exit 0");
    g80_log_close();
    exit(0);
}

void g80_quit(g80_app *a) { if (a) a->quit_req = 1; }
void g80_redraw(g80_app *a) { if (a) a->redraw = 1; }
int g80_is_fg(const g80_app *a) { return a ? a->fg : 0; }
int g80_is_parked(const g80_app *a) { return a ? a->parked : -1; }
const char *g80_lang(const g80_app *a) { return a ? a->lang : "en"; }
int g80_headless(const g80_app *a) { return a ? a->headless : 0; }

/* "back-unhandled": inside on_key(BACK press) it replaces the automatic "back-handled"; outside it is
 * sent at once (the launcher then closes the app). Standalone X runs (no launcher) exit instead. */
void g80_back_unhandled(g80_app *a)
{
    if (!a) return;
    if (a->in_back) { a->back_unh = 1; return; }
    send_line(a, "back-unhandled");
#ifdef G80_TARGET
    if (!a->headless && a->fd3 < 0) do_exit(a);
#endif
}

/* "title <t>": control characters become spaces, cut to 60 characters. */
void g80_set_title(g80_app *a, const char *t)
{
    if (!a) return;
    sanitize(a->title, sizeof a->title, t, 60);
    char line[300];
    snprintf(line, sizeof line, "title %s", a->title);
    send_line(a, line);
}

void g80_want_fg(g80_app *a) { if (a) send_line(a, "want-fg"); }

/* "log <text>" to the launcher (text sanitised, cut to 1000 characters). */
void g80_send_log(g80_app *a, const char *text)
{
    if (!a) return;
    char t[1100], line[1200];
    sanitize(t, sizeof t, text, 1000);
    snprintf(line, sizeof line, "log %s", t);
    send_line(a, line);
}

/* ---------------------------------------------------------------- files */

const char *g80_save_path(const g80_app *a, const char *name, char *out, size_t outlen)
{
    if (!a || !name || !out || !outlen) return NULL;
    int n = snprintf(out, outlen, "%s/%s", a->save_dir, name);
    if (n < 0 || (size_t)n >= outlen) { out[0] = 0; return NULL; }
    return out;
}

const char *g80_data_path(const g80_app *a, const char *name, char *out, size_t outlen)
{
    if (!a || !name || !out || !outlen) return NULL;
    int n = snprintf(out, outlen, "%s/data/%s", a->app_dir, name);
    if (n < 0 || (size_t)n >= outlen) { out[0] = 0; return NULL; }
    return out;
}

/* ---------------------------------------------------------------- timers */

int g80_timer_add(g80_app *a, unsigned delay_ms, unsigned repeat_ms, int flags, g80_timer_fn fn, void *ud)
{
    if (!a || !fn) return 0;
    for (int i = 0; i < MAX_TIMERS; i++) {
        g80_timer *t = &a->timers[i];
        if (t->id) continue;
        if (++a->next_timer_id <= 0) a->next_timer_id = 1;
        t->id = a->next_timer_id;
        t->due = g80_now_ms(a) + delay_ms;
        t->repeat = repeat_ms;
        t->flags = flags;
        t->fn = fn;
        t->ud = ud;
        return t->id;
    }
    g80_log("timer: all %d slots in use", MAX_TIMERS);
    return 0;
}

void g80_timer_cancel(g80_app *a, int id)
{
    if (!a || id <= 0) return;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (a->timers[i].id == id) { memset(&a->timers[i], 0, sizeof a->timers[i]); return; }
}

static int timer_live(const g80_app *a, const g80_timer *t)
{
    return t->id && (a->fg || (t->flags & G80_TIMER_BG));
}

/* Fire every live timer due at or before now, earliest first (ties: lower id). Bounded. */
static void fire_timers(g80_app *a, uint64_t now)
{
    for (int guard = 0; guard < 1000 && !a->quit_req; guard++) {
        g80_timer *best = NULL;
        for (int i = 0; i < MAX_TIMERS; i++) {
            g80_timer *t = &a->timers[i];
            if (!timer_live(a, t) || t->due > now) continue;
            if (!best || t->due < best->due || (t->due == best->due && t->id < best->id)) best = t;
        }
        if (!best) return;
        g80_timer_fn fn = best->fn;
        void *ud = best->ud;
        if (best->repeat) {
            best->due += best->repeat;
            if (best->due <= now) best->due = now + best->repeat;   /* overdue (e.g. after bg): no burst */
        } else {
            memset(best, 0, sizeof *best);
        }
        fn(a, ud);
    }
}

/* ---------------------------------------------------------------- drawing */

static int can_draw(const g80_app *a)
{
#ifdef G80_TARGET
    if (!a->headless && (a->win_gone || !a->surf)) return 0;
#endif
    return a->surf != NULL;
}

/* Draw one frame: on_draw into the back buffer, toast on top, copy to the window. Sends "ready" after
 * the first frame. */
static void draw_frame(g80_app *a, uint64_t now)
{
    a->redraw = 0;
    a->last_frame = now;
    if (can_draw(a)) {
        cairo_t *cr = cairo_create(a->surf);
        g80_set_color(cr, G80_COL_BG_TOP);
        cairo_paint(cr);
        cairo_rectangle(cr, 0, 0, a->w, a->h);
        cairo_clip(cr);
        cairo_save(cr);
        if (a->cb && a->cb->on_draw) a->cb->on_draw(a, cr, a->ud);
        cairo_restore(cr);
        if (a->toast[0] && now < a->toast_end) {
            uint64_t left = a->toast_end - now;
            double alpha = left >= TOAST_FADE ? 1.0 : (double)left / TOAST_FADE;
            g80_toast_paint(cr, a->w, a->h, a->toast, alpha);
        }
        cairo_destroy(cr);
        cairo_surface_flush(a->surf);
#ifdef G80_TARGET
        if (!a->headless) {
            XCopyArea(a->dpy, a->pm, a->win, a->gc, 0, 0, (unsigned)a->w, (unsigned)a->h, 0, 0);
            XFlush(a->dpy);
        }
#endif
        if (a->headless) {
            char p[600];
            if (!a->drawn) { snprintf(p, sizeof p, "%s/initial.png", a->hdir); write_png(a, p); }
            if (!a->virt) { snprintf(p, sizeof p, "%s/last.png", a->hdir); write_png(a, p); }
        }
    }
    if (!a->drawn) {
        a->drawn = 1;
        send_line(a, "ready");
    }
}

/* Update the toast state and draw if a frame is due (pending, fg or never drawn, >= 16 ms since last). */
static void maybe_draw(g80_app *a, uint64_t now)
{
    if (a->toast[0]) {
        if (now >= a->toast_end) { a->toast[0] = 0; a->redraw = 1; }
        else if (now + TOAST_FADE >= a->toast_end) a->redraw = 1;   /* fading: animate */
    }
    if (!a->redraw || a->quit_req) return;
    if (a->drawn && !a->fg) return;
    if (a->drawn && now < a->last_frame + FRAME_MS) return;
    draw_frame(a, now);
}

/* Earliest future moment something must happen (timer, frame, toast); UINT64_MAX if none. */
static uint64_t next_deadline(const g80_app *a, uint64_t now)
{
    uint64_t d = UINT64_MAX;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timer_live(a, &a->timers[i]) && a->timers[i].due < d) d = a->timers[i].due;
    int may_draw = !a->drawn || a->fg;
    if (may_draw && a->redraw) {
        uint64_t f = a->last_frame + FRAME_MS;
        if (f < d) d = f;
    }
    if (may_draw && a->toast[0]) {
        uint64_t t = a->toast_end > TOAST_FADE ? a->toast_end - TOAST_FADE : 0;
        if (now >= t) t = a->last_frame + FRAME_MS;   /* fading */
        if (t > a->toast_end) t = a->toast_end;
        if (t < d) d = t;
    }
    if (d != UINT64_MAX && d <= now) d = now + 1;
    return d;
}

/* Show utf8 for ms milliseconds over everything (fades out over the last 300 ms). ms 0 clears it. */
void g80_toast(g80_app *a, const char *utf8, unsigned ms)
{
    if (!a) return;
    if (!utf8 || !*utf8 || ms == 0) { a->toast[0] = 0; a->redraw = 1; return; }
    sanitize(a->toast, sizeof a->toast, utf8, 200);
    a->toast_end = g80_now_ms(a) + ms;
    a->redraw = 1;
}

/* ---------------------------------------------------------------- input dispatch */

static void dispatch_key(g80_app *a, g80_key k, g80_keystate st, int n)
{
    int is_back = (k == G80_KEY_BACK && st == G80_PRESS);
    if (is_back) { a->in_back = 1; a->back_unh = 0; }
    if (a->cb && a->cb->on_key) a->cb->on_key(a, k, st, n, a->ud);
    else if (is_back) a->back_unh = 1;
    if (is_back) {
        a->in_back = 0;
        send_line(a, a->back_unh ? "back-unhandled" : "back-handled");
#ifdef G80_TARGET
        if (a->back_unh && !a->headless && a->fd3 < 0) do_exit(a);   /* standalone: BACK leaves */
#endif
    }
}

/* Raw pointer event + tap synthesis (DOWN/UP within 24 px and 700 ms; tap reported at the DOWN point). */
static void dispatch_ptr(g80_app *a, g80_ptr kind, int x, int y)
{
    uint64_t now = g80_now_ms(a);
    if (kind == G80_PTR_DOWN) { a->pdown = 1; a->pfar = 0; a->px = x; a->py = y; a->pt = now; }
    else if (a->pdown) {
        long dx = x - a->px, dy = y - a->py;
        if (dx * dx + dy * dy > (long)TAP_PX * TAP_PX) a->pfar = 1;
    }
    if (a->cb && a->cb->on_pointer) a->cb->on_pointer(a, kind, x, y, a->ud);
    if (kind == G80_PTR_UP) {
        int tap = a->pdown && !a->pfar && now - a->pt <= TAP_MS;
        a->pdown = 0;
        if (tap && a->cb && a->cb->on_tap) a->cb->on_tap(a, a->px, a->py, a->ud);
    }
}

static void set_lang(g80_app *a, const char *l)
{
    if (!valid_lang(l)) { g80_log("ignoring bad lang '%.16s'", l); return; }
    if (strcmp(a->lang, l) == 0) return;
    copy_str(a->lang, sizeof a->lang, l);
    if (a->cb && a->cb->on_lang) a->cb->on_lang(a, a->lang, a->ud);
    a->redraw = 1;
}

static void set_parked(g80_app *a, int parked)
{
    int v = parked == 1 ? 1 : parked == 0 ? 0 : -1;
    if (a->parked == v) return;
    a->parked = v;
    if (a->cb && a->cb->on_parked) a->cb->on_parked(a, a->parked, a->ud);
    a->redraw = 1;
}

static void go_fg(g80_app *a)
{
    a->redraw = 1;
    if (a->fg) return;
    a->fg = 1;
    if (a->cb && a->cb->on_fg) a->cb->on_fg(a, a->ud);
}

static void go_bg(g80_app *a)
{
    if (!a->fg) return;
    a->fg = 0;
    if (a->cb && a->cb->on_bg) a->cb->on_bg(a, a->ud);
}

static int parse_int(const char *s, long *out)
{
    if (!s || !*s) return -1;
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (*end || errno) return -1;
    *out = v;
    return 0;
}

/* Handle one g80app/1 line (launcher -> app; also the script's protocol commands).
 * 0 ok, -1 unknown command, -2 bad arguments. "quit" does not return. */
static int handle_proto(g80_app *a, char *line)
{
    char *save = NULL;
    if (strncmp(line, "bt ", 3) == 0) {
        if (a->cb && a->cb->on_bt) a->cb->on_bt(a, line + 3, a->ud);
        return 0;
    }
    char *cmd = strtok_r(line, " ", &save);
    if (!cmd) return 0;
    if (strcmp(cmd, "hello") == 0) {
        char *proto = strtok_r(NULL, " ", &save);
        char *lang = strtok_r(NULL, " ", &save);
        if (proto && strcmp(proto, "g80app/1") != 0) g80_log("hello: unexpected protocol '%.20s'", proto);
        if (lang) set_lang(a, lang);
        return 0;
    }
    if (strcmp(cmd, "fg") == 0) { go_fg(a); return 0; }
    if (strcmp(cmd, "bg") == 0) { go_bg(a); return 0; }
    if (strcmp(cmd, "quit") == 0) do_exit(a);
    if (strcmp(cmd, "ping") == 0) {
        char *n = strtok_r(NULL, " ", &save);
        long v;
        if (!n || parse_int(n, &v) < 0) return -2;
        char out[64];
        snprintf(out, sizeof out, "pong %ld", v);
        send_line(a, out);
        return 0;
    }
    if (strcmp(cmd, "lang") == 0) {
        char *l = strtok_r(NULL, " ", &save);
        if (!l) return -2;
        set_lang(a, l);
        return 0;
    }
    if (strcmp(cmd, "parked") == 0) {
        char *v = strtok_r(NULL, " ", &save);
        if (!v) return -2;
        if (strcmp(v, "1") == 0) set_parked(a, 1);
        else if (strcmp(v, "0") == 0) set_parked(a, 0);
        else if (strcmp(v, "?") == 0) set_parked(a, -1);
        else return -2;
        return 0;
    }
    if (strcmp(cmd, "key") == 0) {
        char *name = strtok_r(NULL, " ", &save);
        char *st = strtok_r(NULL, " ", &save);
        char *n = strtok_r(NULL, " ", &save);
        if (!name || !st) return -2;
        g80_key k = g80_key_from_name(name);
        if (k == G80_KEY_NONE) return -2;
        g80_keystate s;
        if (strcmp(st, "press") == 0) s = G80_PRESS;
        else if (strcmp(st, "release") == 0) s = G80_RELEASE;
        else if (strcmp(st, "long") == 0) s = G80_LONG;
        else if (strcmp(st, "cancel") == 0) s = G80_CANCEL;
        else return -2;
        long v = 0;
        if (n && parse_int(n, &v) < 0) return -2;
        if (v > 1000) v = 1000;
        if (v < -1000) v = -1000;
        dispatch_key(a, k, s, (int)v);
        return 0;
    }
    return -1;
}

/* ---------------------------------------------------------------- fd 3 input */

static void handle_fd3_line(g80_app *a, char *line)
{
    size_t n = strlen(line);
    if (n && line[n - 1] == '\r') line[n - 1] = 0;
    char copy[64];
    copy_str(copy, sizeof copy, line);
    int r = handle_proto(a, line);
    if (r == -1) g80_log("fd3: unknown line '%s'", copy);
    else if (r == -2) g80_log("fd3: bad arguments '%s'", copy);
}

/* Read everything available on fd 3; EOF or error = the launcher is gone: on_quit + exit(0). */
static void read_fd3(g80_app *a)
{
    char buf[4096];
    for (;;) {
        ssize_t r = read(a->fd3, buf, sizeof buf);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            g80_log("fd3 read: %s; exiting", strerror(errno));
            a->fd3 = -1;
            do_exit(a);
        }
        if (r == 0) {
            g80_log("fd3: launcher closed the socket; exiting");
            close(a->fd3);
            a->fd3 = -1;
            do_exit(a);
        }
        for (ssize_t i = 0; i < r; i++) {
            char c = buf[i];
            if (c == '\n') {
                if (a->in_drop) g80_log("fd3: dropped a line longer than %d bytes", LINE_MAX_IN);
                else { a->in[a->inlen] = 0; handle_fd3_line(a, a->in); }
                a->in_drop = 0;
                a->inlen = 0;
                if (a->quit_req) return;
            } else if (!a->in_drop) {
                if (a->inlen < LINE_MAX_IN) a->in[a->inlen++] = c;
                else a->in_drop = 1;
            }
        }
    }
}

/* ---------------------------------------------------------------- X backend (target) */
#ifdef G80_TARGET

static int x_io_error(Display *d)
{
    (void)d;
    g80_log("X IO error: display connection lost; exit 1");
    g80_log_close();
    _exit(1);
}

static int x_error(Display *d, XErrorEvent *e)
{
    char msg[128];
    XGetErrorText(d, e->error_code, msg, sizeof msg);
    g80_log("X error: %s (request %d, resource 0x%lx)", msg, e->request_code, (unsigned long)e->resourceid);
    if (g_app && e->resourceid == g_app->win && (e->error_code == BadWindow || e->error_code == BadDrawable))
        g_app->win_gone = 1;   /* the launcher destroyed our window first: stop drawing */
    return 0;
}

static void x_free_buffer(g80_app *a)
{
    if (a->surf) cairo_surface_destroy(a->surf);
    a->surf = NULL;
    if (a->pm) XFreePixmap(a->dpy, a->pm);
    a->pm = 0;
}

static int x_make_buffer(g80_app *a)
{
    x_free_buffer(a);
    if (a->w < 1) a->w = 1;
    if (a->h < 1) a->h = 1;
    a->pm = XCreatePixmap(a->dpy, a->win, (unsigned)a->w, (unsigned)a->h, (unsigned)a->depth);
    a->surf = cairo_xlib_surface_create(a->dpy, a->pm, a->vis, a->w, a->h);
    if (cairo_surface_status(a->surf) != CAIRO_STATUS_SUCCESS) {
        g80_log("cairo xlib surface: %s", cairo_status_to_string(cairo_surface_status(a->surf)));
        x_free_buffer(a);
        return -1;
    }
    return 0;
}

static int x_open(g80_app *a)
{
    a->dpy = XOpenDisplay(NULL);
    if (!a->dpy) { g80_log("cannot open X display '%s'", getenv("DISPLAY") ? getenv("DISPLAY") : ""); return -1; }
    XSetIOErrorHandler(x_io_error);
    XSetErrorHandler(x_error);
    long mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | StructureNotifyMask;
    const char *wid = getenv("G80_WID");
    if (wid && *wid) {
        char *end;
        unsigned long v = strtoul(wid, &end, 0);
        if (*end || v == 0) { g80_log("bad G80_WID '%s'", wid); return -1; }
        a->win = (Window)v;
        XWindowAttributes wa;
        if (!XGetWindowAttributes(a->dpy, a->win, &wa)) { g80_log("G80_WID 0x%lx: no such window", v); return -1; }
        XSelectInput(a->dpy, a->win, mask);
        a->w = wa.width;
        a->h = wa.height;
        a->vis = wa.visual;
        a->depth = wa.depth;
    } else {
        int scr = DefaultScreen(a->dpy);
        a->win = XCreateSimpleWindow(a->dpy, RootWindow(a->dpy, scr), 0, 93, G80_APP_W, G80_APP_H, 0, 0, 0x06101a);
        a->own_win = 1;
        a->w = G80_APP_W;
        a->h = G80_APP_H;
        a->vis = DefaultVisual(a->dpy, scr);
        a->depth = DefaultDepth(a->dpy, scr);
        XClassHint ch;
        ch.res_name = a->id;
        ch.res_class = a->id;
        XSetClassHint(a->dpy, a->win, &ch);
        XStoreName(a->dpy, a->win, a->id);
        a->wm_delete = XInternAtom(a->dpy, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(a->dpy, a->win, &a->wm_delete, 1);
        XSelectInput(a->dpy, a->win, mask | KeyPressMask);
        XMapWindow(a->dpy, a->win);
    }
    a->gc = XCreateGC(a->dpy, a->win, 0, NULL);
    if (x_make_buffer(a) < 0) return -1;
    XFlush(a->dpy);
    g80_log("X: window 0x%lx %dx%d depth %d%s", (unsigned long)a->win, a->w, a->h, a->depth,
            a->own_win ? " (own toplevel)" : "");
    return 0;
}

/* Standalone dev keyboard (own toplevel only): arrows = tilts, Return = push, BackSpace/Escape = back,
 * Prior/Next = jog -1/+1, m = menu. */
static void x_key(g80_app *a, XKeyEvent *ke)
{
    KeySym ks = XLookupKeysym(ke, 0);
    g80_key k = G80_KEY_NONE;
    int n = 0;
    switch (ks) {
    case XK_Up: k = G80_KEY_UP; break;
    case XK_Down: k = G80_KEY_DOWN; break;
    case XK_Left: k = G80_KEY_LEFT; break;
    case XK_Right: k = G80_KEY_RIGHT; break;
    case XK_Return: case XK_KP_Enter: k = G80_KEY_PUSH; break;
    case XK_BackSpace: case XK_Escape: k = G80_KEY_BACK; break;
    case XK_Prior: k = G80_KEY_JOG; n = -1; break;
    case XK_Next: k = G80_KEY_JOG; n = 1; break;
    case XK_m: k = G80_KEY_MENU; break;
    default: return;
    }
    dispatch_key(a, k, G80_PRESS, n);
}

static void x_events(g80_app *a)
{
    while (!a->quit_req && XPending(a->dpy)) {
        XEvent ev;
        XNextEvent(a->dpy, &ev);
        switch (ev.type) {
        case Expose:
            if (ev.xexpose.count == 0) a->redraw = 1;
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button1) dispatch_ptr(a, G80_PTR_DOWN, ev.xbutton.x, ev.xbutton.y);
            else if (ev.xbutton.button == Button4) dispatch_key(a, G80_KEY_JOG, G80_PRESS, -1);
            else if (ev.xbutton.button == Button5) dispatch_key(a, G80_KEY_JOG, G80_PRESS, 1);
            break;
        case MotionNotify:
            while (XCheckTypedWindowEvent(a->dpy, a->win, MotionNotify, &ev)) {}
            dispatch_ptr(a, G80_PTR_MOVE, ev.xmotion.x, ev.xmotion.y);
            break;
        case ButtonRelease:
            if (ev.xbutton.button == Button1) dispatch_ptr(a, G80_PTR_UP, ev.xbutton.x, ev.xbutton.y);
            break;
        case ConfigureNotify:
            if (ev.xconfigure.window == a->win && (ev.xconfigure.width != a->w || ev.xconfigure.height != a->h)) {
                a->w = ev.xconfigure.width;
                a->h = ev.xconfigure.height;
                x_make_buffer(a);
                a->redraw = 1;
            }
            break;
        case DestroyNotify:
            if (ev.xdestroywindow.window == a->win) {
                g80_log("X: window destroyed");
                a->win_gone = 1;
                if (a->own_win || a->fd3 < 0) do_exit(a);
            }
            break;
        case KeyPress:
            if (a->own_win) x_key(a, &ev.xkey);
            break;
        case ClientMessage:
            if ((Atom)ev.xclient.data.l[0] == a->wm_delete) do_exit(a);
            break;
        default:
            break;
        }
    }
}
#endif /* G80_TARGET */

/* ---------------------------------------------------------------- init */

g80_app *g80_init(int *argc, char **argv, const char *app_id)
{
    (void)argc;
    (void)argv;
    g80_app *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    /* fd 3: the launcher socket, if it is one. Checked before anything else opens files (the log would
     * get fd 3). Only a connected SOCK_STREAM socket counts: runtimes may open other sockets. */
    int have_fd3 = 0;
    {
        struct stat st;
        int type = 0;
        socklen_t tl = sizeof type;
        struct sockaddr_storage peer;
        socklen_t pl = sizeof peer;
        if (fcntl(3, F_GETFD) != -1 && fstat(3, &st) == 0 && S_ISSOCK(st.st_mode) &&
            getsockopt(3, SOL_SOCKET, SO_TYPE, &type, &tl) == 0 && type == SOCK_STREAM &&
            getpeername(3, (struct sockaddr *)&peer, &pl) == 0)
            have_fd3 = 1;
    }
    a->fd3 = -1;
    a->proto_fd = -1;
    a->fg = 1;
    a->redraw = 1;
    /* app id: [a-z0-9_-]{1,32}; anything else is replaced so paths stay sane */
    sanitize(a->id, sizeof a->id, app_id && *app_id ? app_id : "app", 32);
    for (char *p = a->id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) *p = '_';

    char logname[64];
    snprintf(logname, sizeof logname, "app-%s", a->id);
    g80_log_open(NULL, logname, 1024 * 1024);
    signal(SIGPIPE, SIG_IGN);

    const char *l = getenv("G80_LANG");
    copy_str(a->lang, sizeof a->lang, (l && valid_lang(l)) ? l : "en");
    const char *pk = getenv("G80_PARKED");
    a->parked = (pk && strcmp(pk, "1") == 0) ? 1 : (pk && strcmp(pk, "0") == 0) ? 0 : -1;
    const char *d = getenv("G80_APP_DIR");
    if (d && *d) copy_str(a->app_dir, sizeof a->app_dir, d);
    else if (getcwd(a->app_dir, sizeof a->app_dir) == NULL) copy_str(a->app_dir, sizeof a->app_dir, ".");
    /* spec 70 section 5: the app's data folder is <medium>/Documents/<id> (G80_DATA_DIR, set by the launcher);
     * <app dir>/save only for dev runs without a launcher */
    d = getenv("G80_DATA_DIR");
    if (d && *d) copy_str(a->save_dir, sizeof a->save_dir, d);
    else snprintf(a->save_dir, sizeof a->save_dir, "%s/save", a->app_dir);
    mkdirs(a->save_dir);

    const char *h = getenv("G80_HEADLESS");
    const char *sc = getenv("G80_SCRIPT");
    if (sc && *sc) copy_str(a->script, sizeof a->script, sc);

    if (have_fd3) {
        a->fd3 = 3;
        (void)fcntl(3, F_SETFD, FD_CLOEXEC);
        int fl = fcntl(3, F_GETFL);
        if (fl != -1) (void)fcntl(3, F_SETFL, fl | O_NONBLOCK);
    }

    if (h && *h) {
        a->headless = 1;
        copy_str(a->hdir, sizeof a->hdir, h);
        mkdirs(a->hdir);
        a->virt = a->script[0] || a->fd3 < 0;
        a->w = G80_APP_W;
        a->h = G80_APP_H;
        a->surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, a->w, a->h);
        if (cairo_surface_status(a->surf) != CAIRO_STATUS_SUCCESS) {
            g80_log("headless: cannot create image surface");
            cairo_surface_destroy(a->surf);
            free(a);
            return NULL;
        }
        char p[600];
        snprintf(p, sizeof p, "%s/proto.txt", a->hdir);
        a->proto_fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
        if (a->proto_fd >= 0) (void)fcntl(a->proto_fd, F_SETFD, FD_CLOEXEC);
    } else {
#ifdef G80_TARGET
        g_app = a;
        if (x_open(a) < 0) { g_app = NULL; free(a); return NULL; }
#else
        g80_log("host build has no X backend: set G80_HEADLESS=<dir>");
        free(a);
        return NULL;
#endif
    }
    g_app = a;
    g80_log("start %s lang=%s mode=%s%s fd3=%s", a->id, a->lang, a->headless ? "headless" : "x",
            a->virt ? "/virtual" : "", a->fd3 >= 0 ? "yes" : "no");
    return a;
}

/* ---------------------------------------------------------------- the car's Bluetooth */

int g80_bt_there(const g80_app *a)
{
    const char *e = getenv("G80_BT");
    return a && a->fd3 >= 0 && e && strcmp(e, "1") == 0;
}

void g80_bt(g80_app *a, const char *cmd)
{
    char b[160];
    if (!a || !cmd) return;
    snprintf(b, sizeof b, "bt %s", cmd);
    send_line(a, b);
}

int g80_bt_open(const char *path)
{
    struct sockaddr_un u;
    memset(&u, 0, sizeof u);
    u.sun_family = AF_UNIX;
    if (!path || strlen(path) >= sizeof u.sun_path) return -1;
    strcpy(u.sun_path, path);
    int f = socket(AF_UNIX, SOCK_STREAM, 0);
    if (f < 0) return -1;
    if (connect(f, (struct sockaddr *)&u, sizeof u) != 0) { close(f); return -1; }
    fcntl(f, F_SETFD, FD_CLOEXEC);
    fcntl(f, F_SETFL, fcntl(f, F_GETFL) | O_NONBLOCK);
    return f;
}

/* ---------------------------------------------------------------- headless script (virtual clock) */

static void script_fail(g80_app *a, int lineno, const char *msg, int code)
{
    fprintf(stderr, "%s:%d: %s\n", a->script, lineno, msg);
    g80_log("script %s:%d: %s", a->script, lineno, msg);
    g80_log_close();
    exit(code);
}

/* Process everything due at the current virtual time. */
static void settle(g80_app *a)
{
    struct pollfd p = { a->fd3, POLLIN, 0 };
    if (a->fd3 >= 0 && poll(&p, 1, 0) > 0) read_fd3(a);     /* a test may run a script and speak on fd 3 as well */
    fire_timers(a, a->vclock);
    maybe_draw(a, a->vclock);
}

/* Advance the virtual clock to target, firing timers / frames / toasts in time order. */
static void advance(g80_app *a, uint64_t target)
{
    settle(a);
    for (int guard = 0; guard < 10000000 && !a->quit_req; guard++) {
        uint64_t nd = next_deadline(a, a->vclock);
        if (nd > target) break;
        a->vclock = nd;
        settle(a);
    }
    if (a->vclock < target) a->vclock = target;
    settle(a);
}

static int parse_xy(char **save, int *x, int *y)
{
    long vx, vy;
    char *sx = strtok_r(NULL, " ", save), *sy = strtok_r(NULL, " ", save);
    if (!sx || !sy || parse_int(sx, &vx) < 0 || parse_int(sy, &vy) < 0) return -1;
    if (vx < -10000 || vx > 10000 || vy < -10000 || vy > 10000) return -1;
    *x = (int)vx;
    *y = (int)vy;
    return 0;
}

static int run_script(g80_app *a)
{
    advance(a, a->vclock);   /* first frame -> ready */
    FILE *f = fopen(a->script, "r");
    if (!f) script_fail(a, 0, "cannot open script", 2);
    char line[LINE_MAX_IN + 2];
    int lineno = 0;
    while (!a->quit_req && fgets(line, sizeof line, f)) {
        lineno++;
        size_t n = strlen(line);
        if (n && line[n - 1] == '\n') line[--n] = 0;
        else if (n == sizeof line - 1) script_fail(a, lineno, "line too long", 2);
        if (n && line[n - 1] == '\r') line[--n] = 0;
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#') continue;
        char whole[LINE_MAX_IN + 2];
        copy_str(whole, sizeof whole, s);
        char *save = NULL;
        char *cmd = strtok_r(s, " ", &save);
        if (strcmp(cmd, "wait") == 0) {
            long ms;
            char *v = strtok_r(NULL, " ", &save);
            if (!v || parse_int(v, &ms) < 0 || ms < 0 || ms > 86400000L) script_fail(a, lineno, "bad wait", 2);
            advance(a, a->vclock + (uint64_t)ms);
        } else if (strcmp(cmd, "tap") == 0) {
            int x, y;
            if (parse_xy(&save, &x, &y) < 0) script_fail(a, lineno, "bad tap", 2);
            dispatch_ptr(a, G80_PTR_DOWN, x, y);
            dispatch_ptr(a, G80_PTR_UP, x, y);
            settle(a);
        } else if (strcmp(cmd, "down") == 0 || strcmp(cmd, "move") == 0 || strcmp(cmd, "up") == 0) {
            int x, y;
            if (parse_xy(&save, &x, &y) < 0) script_fail(a, lineno, "bad pointer coordinates", 2);
            dispatch_ptr(a, cmd[0] == 'd' ? G80_PTR_DOWN : cmd[0] == 'm' ? G80_PTR_MOVE : G80_PTR_UP, x, y);
            settle(a);
        } else if (strcmp(cmd, "shot") == 0) {
            char *name = strtok_r(NULL, " ", &save);
            if (!name || strchr(name, '/') || strlen(name) > 64 || name[0] == '.') script_fail(a, lineno, "bad shot name", 2);
            draw_frame(a, a->vclock);
            char p[700];
            snprintf(p, sizeof p, "%s/%s.png", a->hdir, name);
            write_png(a, p);
        } else if (strcmp(cmd, "expect-title") == 0) {
            const char *want = whole + strlen("expect-title");
            while (*want == ' ') want++;
            if (strcmp(want, a->title) != 0) {
                char msg[700];
                snprintf(msg, sizeof msg, "expect-title: want '%.300s', have '%.300s'", want, a->title);
                fclose(f);
                script_fail(a, lineno, msg, 3);
            }
        } else {
            int r = handle_proto(a, whole);   /* key, fg, bg, quit, lang, ping, hello */
            if (r == -1) script_fail(a, lineno, "unknown command", 2);
            if (r == -2) script_fail(a, lineno, "bad arguments", 2);
            settle(a);
        }
    }
    fclose(f);
    if (a->quit_req) return 0;
    do_exit(a);   /* end of script = quit */
}

/* ---------------------------------------------------------------- real loop */

static int run_real(g80_app *a)
{
    while (!a->quit_req) {
#ifdef G80_TARGET
        if (!a->headless) x_events(a);
        if (a->quit_req) break;
#endif
        uint64_t now = mono_ms();
        fire_timers(a, now);
        if (a->quit_req) break;
        maybe_draw(a, now);
        if (a->quit_req) break;

        struct pollfd pf[2];
        int npf = 0, ix = -1, i3 = -1;
#ifdef G80_TARGET
        if (!a->headless) {
            XFlush(a->dpy);
            if (XPending(a->dpy)) continue;
            pf[npf].fd = ConnectionNumber(a->dpy); pf[npf].events = POLLIN; pf[npf].revents = 0; ix = npf++;
        }
#endif
        if (a->fd3 >= 0) {
            pf[npf].fd = a->fd3;
            pf[npf].events = POLLIN | (a->outlen ? POLLOUT : 0);
            pf[npf].revents = 0;
            i3 = npf++;
        }
        now = mono_ms();
        uint64_t nd = next_deadline(a, now);
        int timeout = 1000;
        if (nd != UINT64_MAX && nd - now < 1000) timeout = (int)(nd - now);
        int r = poll(pf, (nfds_t)npf, timeout);
        if (r < 0 && errno != EINTR) { g80_log("poll: %s", strerror(errno)); usleep(10000); }
        (void)ix;
        if (r > 0 && i3 >= 0) {
            if (pf[i3].revents & POLLOUT) flush_out(a);
            if (pf[i3].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) read_fd3(a);
        }
    }
    return 0;
}

/* Run until quit; returns the exit code (0). "quit"/EOF on fd 3 and the end of a script do not return:
 * they call on_quit and exit(0). */
int g80_run(g80_app *a, const g80_callbacks *cb, void *ud)
{
    if (!a) return 1;
    static const g80_callbacks none;
    a->cb = cb ? cb : &none;
    a->ud = ud;
    if (a->headless && a->virt) {
        if (a->script[0]) return run_script(a);
        advance(a, 0);   /* one frame -> initial.png */
        do_exit(a);
    }
    return run_real(a);
}
