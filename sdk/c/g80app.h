/* g80app.h — the app SDK of the "Apps" launcher (libg80app.a, C99). Spec: apps/specs/20_sdk.md.
 *
 * An app is one process with one window: the launcher creates a child X window for it (1280x627, below
 * the launcher's 93 px header) and passes its id in G80_WID, plus a socketpair on fd 3 that speaks the
 * text protocol "g80app/1" (spec 30 §5). The SDK hides both: the app draws with cairo in on_draw and
 * gets keys/touches/lifecycle as callbacks. Without G80_WID it opens its own 1280x627 window (dev runs on
 * the unit); with G80_HEADLESS=<dir> it renders into an image surface and writes PNGs (golden tests on the
 * Mac), driven by a script (G80_SCRIPT, see 20_sdk.md §6).
 *
 * Threading: none. Everything runs on the thread that calls g80_run().
 */
#ifndef G80APP_H
#define G80APP_H

#include <stddef.h>
#include <stdint.h>
#include <cairo/cairo.h>

#include "g80_rng.h"
#include "g80_json.h"
#include "g80_log.h"

#define G80_APP_W 1280
#define G80_APP_H 627

typedef struct g80_app g80_app;

/* ---------------------------------------------------------------- keys (apps/specs/00_common.md) */
typedef enum {
    G80_KEY_NONE = 0,
    G80_KEY_JOG,        /* rotation: n = signed detents (>0 clockwise); state always G80_PRESS */
    G80_KEY_TUNE,       /* head-unit tune knob rotation, n as for JOG */
    G80_KEY_PUSH,       /* jog pressed straight in (CENTER) */
    G80_KEY_UP, G80_KEY_DOWN, G80_KEY_LEFT, G80_KEY_RIGHT,
    G80_KEY_UL, G80_KEY_UR, G80_KEY_DL, G80_KEY_DR,
    G80_KEY_BACK, G80_KEY_MENU, G80_KEY_HOME,
    G80_KEY_SEEK_NEXT, G80_KEY_SEEK_PREV, G80_KEY_TUNE_PUSH,
    G80_KEY_COUNT
} g80_key;

typedef enum { G80_PRESS = 0, G80_RELEASE = 1, G80_LONG = 2, G80_CANCEL = 4 } g80_keystate;

const char *g80_key_name(g80_key k);            /* "push", "jog", ... (protocol names) */
g80_key     g80_key_from_name(const char *name); /* G80_KEY_NONE if unknown */

/* ---------------------------------------------------------------- pointer */
typedef enum { G80_PTR_DOWN, G80_PTR_MOVE, G80_PTR_UP } g80_ptr;

/* ---------------------------------------------------------------- callbacks */
typedef struct g80_callbacks {
    /* Draw the whole 1280x627 content. cr is clipped to the window; the SDK double-buffers
     * (draws into an offscreen surface, then copies) and calls on_draw only after g80_redraw(). */
    void (*on_draw)(g80_app *a, cairo_t *cr, void *ud);
    /* A key. BACK: if the app has nothing to go back to, call g80_back_unhandled() (the launcher then
     * closes the app). An app that ignores BACK entirely is closed after 150 ms by the launcher. */
    void (*on_key)(g80_app *a, g80_key key, g80_keystate state, int n, void *ud);
    /* Raw pointer events in window coordinates (single touch). */
    void (*on_pointer)(g80_app *a, g80_ptr kind, int x, int y, void *ud);
    /* A tap: DOWN and UP within 24 px and 700 ms (synthesised by the SDK after on_pointer(UP)). */
    void (*on_tap)(g80_app *a, int x, int y, void *ud);
    /* Lifecycle. on_bg: stop timers/animation within 100 ms (the SDK also stops calling on_draw).
     * on_quit: save state; the SDK exits with status 0 when the callback returns (2 s budget). */
    void (*on_fg)(g80_app *a, void *ud);
    void (*on_bg)(g80_app *a, void *ud);
    void (*on_quit)(g80_app *a, void *ud);
    /* Language changed ("en", "ru", "fr", "es"). */
    void (*on_lang)(g80_app *a, const char *lang, void *ud);
    /* Vehicle Park state changed: 1 = in P, 0 = not in P, -1 = unknown. */
    void (*on_parked)(g80_app *a, int parked, void *ud);
    /* The car's Bluetooth (below): one answer or event, without its "bt ": "ready", "found 00197D0A1B2C 001F00 OBDII", "lost" ... */
    void (*on_bt)(g80_app *a, const char *line, void *ud);
} g80_callbacks;

/* ---------------------------------------------------------------- lifecycle */
/* app_id: the folder name under <medium>/g80apps (used for the log name).
 * Returns NULL only if no output is possible at all (no X, no headless dir); errors are logged. */
g80_app *g80_init(int *argc, char **argv, const char *app_id);
/* Runs the event loop until quit; returns the process exit code. Sends "ready" after the first frame. */
int      g80_run(g80_app *a, const g80_callbacks *cb, void *ud);
void     g80_quit(g80_app *a);                 /* leave g80_run after the current callback (no on_quit) */
void     g80_redraw(g80_app *a);               /* schedule on_draw (coalesced, at most every 16 ms) */
int      g80_is_fg(const g80_app *a);
int      g80_is_parked(const g80_app *a);      /* 1 = in P, 0 = not in P, -1 = unknown */
const char *g80_lang(const g80_app *a);        /* "en" default; from G80_LANG and "lang" lines */
int      g80_headless(const g80_app *a);       /* 1 in G80_HEADLESS mode */

/* ---------------------------------------------------------------- talking to the launcher */
void g80_back_unhandled(g80_app *a);           /* "back-unhandled": close me, back to the grid */
void g80_set_title(g80_app *a, const char *t); /* "title <t>": state line under the app's tile */
void g80_want_fg(g80_app *a);                  /* "want-fg": bring me to the front (CarPlay) */

/* ---------------------------------------------------------------- the car's Bluetooth (launcher 1.16.0, spec 30 section 13) */
/* For apps with "bluetooth": true in app.json ("phone": also the serial port of a paired phone, for an app with a counterpart there): find, pair and connect a serial Bluetooth device. While an app has the module the
 * phone is paused (no calls, no Bluetooth music), so it is for the app on the screen only and ends by itself when the driver leaves
 * it ("gone screen"). Order: "on" -> on_bt "ready"; "search 20" -> "found ..." and "done search ok"; "pair <addr> auto" -> "done pair ok";
 * "connect <addr>" -> "done connect ok <path>"; then g80_bt_open(path) is the serial line; "off". */
int  g80_bt_there(const g80_app *a);           /* 1 if this launcher has it */
void g80_bt(g80_app *a, const char *cmd);      /* "on", "search 20", ...; the answers come to on_bt */
int  g80_bt_open(const char *path);            /* a non-blocking socket, bytes in and out; its end = the link is gone. -1 on error */

/* ---------------------------------------------------------------- time and timers */
uint64_t g80_now_ms(const g80_app *a);         /* monotonic ms; virtual clock in headless mode */
typedef void (*g80_timer_fn)(g80_app *a, void *ud);
/* Returns a timer id > 0. repeat_ms 0 = one-shot. Timers do not fire while the app is in the background
 * unless G80_TIMER_BG is or-ed into flags. At most 32 timers. */
#define G80_TIMER_BG 1
int  g80_timer_add(g80_app *a, unsigned delay_ms, unsigned repeat_ms, int flags, g80_timer_fn fn, void *ud);
void g80_timer_cancel(g80_app *a, int id);

/* ---------------------------------------------------------------- files */
/* <G80_DATA_DIR>/<name> (the launcher sets <medium>/Documents/<id>; without it <app dir>/save/<name>).
 * Save with g80_write_atomic (temp + fsync + rename). out is a caller buffer. */
const char *g80_save_path(const g80_app *a, const char *name, char *out, size_t outlen);
/* <G80_APP_DIR>/data/<name> (the app folder: <medium>/g80apps/<id>; without G80_APP_DIR the cwd). */
const char *g80_data_path(const g80_app *a, const char *name, char *out, size_t outlen);
/* Atomic write: <path>.tmp, write, fsync, rename, fsync of the directory. 0 on success, -1 on error. */
int  g80_write_atomic(const char *path, const void *data, size_t len);
/* Whole file into a malloc'd buffer (NUL-terminated, *len without the NUL). NULL on error or > maxlen. */
char *g80_read_file(const char *path, size_t maxlen, size_t *len);
/* A file or folder of the card by its real name (UTF-8), or by what readdir said: a path that opens, malloc'd, or NULL. The unit does not take UTF-8
 * names: "Bj\303\266rk" is "Bj\366rk" in readdir and opens only so. The path can be the short name (BJRK~1), so take titles from elsewhere, and what
 * readdir said is not UTF-8: do not draw it. Two files that fit: NULL. Use it wherever a name with accents comes from a list (JSON). */
char *g80_find_file(const char *dir, const char *name);
int   g80_name_matches(const char *want, const char *have);     /* may "have" be how the unit says "want"? */

/* ---------------------------------------------------------------- drawing helpers (cairo) */
typedef enum { G80_FONT_REGULAR = 0, G80_FONT_BOLD = 1 } g80_font;
typedef enum { G80_ALIGN_LEFT = 0, G80_ALIGN_CENTER = 1, G80_ALIGN_RIGHT = 2 } g80_align;

/* colours as 0xRRGGBBAA */
#define G80_COL_BG_TOP    0x06101affu
#define G80_COL_BG_BOTTOM 0x0d2236ffu
#define G80_COL_TEXT      0xffffffffu
#define G80_COL_TEXT2     0x9fb3c8ffu
#define G80_COL_FOCUS     0x3fa9f5ffu
#define G80_COL_PRESSED   0x1f6fb2ffu
#define G80_COL_WARN      0xf5a623ffu
#define G80_COL_OK        0x2ecc71ffu
#define G80_COL_PANEL     0x14283cffu

void   g80_set_color(cairo_t *cr, uint32_t rgba);
void   g80_fill_background(cairo_t *cr, double w, double h);           /* factory-like gradient */
void   g80_round_rect(cairo_t *cr, double x, double y, double w, double h, double r);
/* Set the cairo font face (HDR/HDB via FreeType) and size in px. */
void   g80_font_use(cairo_t *cr, g80_font f, double px);
/* One line, baseline at y; returns the advance width. */
double g80_text(cairo_t *cr, g80_font f, double px, double x, double y, uint32_t rgba, const char *utf8);
double g80_text_width(cairo_t *cr, g80_font f, double px, const char *utf8);
/* Word-wrapped text inside a box, vertically centred; shrinks the size step by step (down to min_px) until
 * it fits; '\n' forces a break. Returns the size used. */
double g80_text_box(cairo_t *cr, g80_font f, double px, double min_px, double x, double y, double w,
                    double h, g80_align align, uint32_t rgba, const char *utf8);

/* A button: rounded panel, centred label, jog-focus ring (glow) when focused, darker when pressed. */
typedef struct g80_button {
    double x, y, w, h;
    const char *label;
    int focused, pressed, disabled;
    uint32_t fill;          /* 0 = default panel colour */
} g80_button;
void g80_button_draw(cairo_t *cr, const g80_button *b, double font_px);
int  g80_button_hit(const g80_button *b, int x, int y);   /* 1 if inside and not disabled */
void g80_focus_ring(cairo_t *cr, double x, double y, double w, double h, double r);

/* A toast: a short message over everything for ms milliseconds (drawn by the SDK after on_draw). */
void g80_toast(g80_app *a, const char *utf8, unsigned ms);

/* PNG from disk as a cairo surface (NULL on error; caller destroys). */
cairo_surface_t *g80_png_load(const char *path);

/* ---------------------------------------------------------------- additions (SDK agent, 2026-11-30) */
/* Paint a toast panel at the bottom centre of a w x h area (max 900 px wide, 30 px text, up to two lines)
 * with opacity alpha 0..1. g80_run draws g80_toast with it; usable without a g80_app (launcher). */
void g80_toast_paint(cairo_t *cr, double w, double h, const char *utf8, double alpha);
/* Send "log <text>" to the launcher (no-op without fd 3; headless: also proto.txt). */
void g80_send_log(g80_app *a, const char *text);

/* ---------------------------------------------------------------- the side menu (g80_side.c, 2026-12-28, spec 20 §7.1)
 * The menu behind the MENU key: a panel at the right edge, G80_SIDE_W wide, one row per item, the screen dimmed beside it.
 * y, h: the strip of the screen it takes, from under the title to the bottom. More rows than fit: it scrolls. */
#define G80_SIDE_W    600
#define G80_SIDE_X    (G80_APP_W - G80_SIDE_W)
#define G80_SIDE_ROW  78        /* row height: 8 rows in G80_APP_H */
#define G80_SIDE_DRAG 20        /* px: a finger that moved this far scrolls and picks nothing */
#define G80_SIDE_BESIDE (-1)    /* g80_side_hit: beside the menu (= close it) */
#define G80_SIDE_EMPTY  (-2)    /* on the panel, but on no row */
typedef enum { G80_SIDE_PLAIN = 0, G80_SIDE_CHECK } g80_side_kind;
typedef struct g80_side_row {
    const char *label;
    const char *value;          /* at the right ("English"), or NULL */
    g80_side_kind kind;         /* G80_SIDE_CHECK: a box, ticked when on */
    int on;
} g80_side_row;
typedef struct g80_side_style { uint32_t panel, line, accent, sel_top, sel_bottom; } g80_side_style;
typedef struct g80_side {
    const g80_side_style *style;        /* NULL = the SDK's blue; set it before g80_side_open, which keeps it */
    int n, sel, top;                    /* rows, the selected one, the first one shown */
    int pressed;                        /* the row under the finger, -1 = none */
    int down, dragged, down_y, down_top;
} g80_side;
void g80_side_open(g80_side *s, int n);                         /* n rows, the first one selected */
void g80_side_move(g80_side *s, double h, int d);               /* the dial: d rows on, it stops at the ends */
int  g80_side_hit(const g80_side *s, double y, double h, int px, int py);   /* the row there, or G80_SIDE_BESIDE / _EMPTY */
/* From on_pointer while it is open: pressed look and scrolling. 1 = redraw. In on_tap, s->dragged = pick nothing. */
int  g80_side_drag(g80_side *s, double y, double h, g80_ptr kind, int px, int py);
void g80_side_draw(cairo_t *cr, const g80_side *s, const g80_side_row *rows, double y, double h);

#endif
