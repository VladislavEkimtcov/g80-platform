/* ui.c — the launcher's own screens (spec 30 §3): header (BACK button, title, clock), the app grid
 * (4x2 per page, page dots), the Settings screen with the turn-off dialog, the "Starting" overlay, the
 * "off" screen and toasts. Drawing uses the SDK helpers (g80_draw.c); input comes as key lines and
 * pointer events. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "launcher.h"
#include "g80app.h"

#define COLS     4
#define ROWS     2
#define PER_PAGE (COLS * ROWS)
#define TILE_W   280
#define TILE_H   250
#define GAP_X    24
#define GAP_Y    16
#define GRID_X   ((L_W - (COLS * TILE_W + (COLS - 1) * GAP_X)) / 2)
#define GRID_Y   (L_HDR_H + 20)
#define DOTS_Y   690

#define ROW_H    96
#define ROW_P    100
#define ROWS_Y   (L_HDR_H + 8)
#define ROWS_VIS 6
#define ROW_X    44
#define ROW_W    (L_W - 2 * ROW_X)

#define T_BACKBTN      (-2)
#define T_TILE         0        /* + tile index */
#define T_ROW          1000     /* + row index */
#define T_DLG_OFF      2000
#define T_DLG_CAN      2001
#define T_ADJ_MINUS    2010     /* the adjuster (spec 30 §5.2) */
#define T_ADJ_PLUS     2011
#define T_ADJ_BAR      2012
#define T_ADJ_OK       2013
#define T_SWITCH       2500     /* + index of G.apps: a card of the switcher (spec 30 §5.6) */
#define T_MENU_DISMISS 2999
#define T_MENU_ITEM    3000     /* + app menu action index */

enum { MENU_ACT_PIN = 0, MENU_ACT_INFO, MENU_ACT_WIPE, MENU_ACT_UNINSTALL, MENU_ACT_RESUME, MENU_ACT_MINIMIZE, MENU_ACT_CLOSE, MENU_ACT_APP = 100 };
#define MENU_MAX       (3 + M_MAX_MENU)
#define MENU_W         760
#define MENU_X         ((L_W - MENU_W) / 2)
#define MENU_HDR_H     104
#define MENU_ROW_H     96
#define MENU_ROW_G     12
#define MENU_PAD_B     36
#define MENU_PAD_X     40
#define MENU_VIS       7        /* rows shown at once; a longer menu scrolls (launcher 1.9.0) */
#define MENU_DRAG_PX   20       /* a finger that moved this far scrolls instead of picking */

/* The adjuster: title, then [-] bar [+], then OK */
#define ADJ_X          140
#define ADJ_Y          206
#define ADJ_W          1000
#define ADJ_H          400
#define ADJ_BTN        110      /* the - and + buttons are square */
#define ADJ_ROW_Y      (ADJ_Y + 118)
#define ADJ_BAR_X0     (ADJ_X + 40 + ADJ_BTN + 60)          /* the bar's ends = min and max */
#define ADJ_BAR_X1     (ADJ_X + ADJ_W - 40 - ADJ_BTN - 60)

#define MAX_ROWS (5 + L_MAX_MEDIA + L_MAX_SVC + L_MAX_PROBLEMS)
enum { R_INFO, R_WARN, R_ACTION, R_HOLD };
static struct { char text[L_PROBLEM_LEN + 8]; int kind; } rows[MAX_ROWS];
static int nrows;
static int ptr_pressed = -1000;   /* target under a held finger (pressed look) */
static int sw_top;                /* the first card shown by the switcher */
static int drag_y, drag_top, dragging;   /* a finger on a menu that scrolls: where it began, the first row then */

int ui_tile_count(void) { return G.napps + 1; }

const char *ui_focused_id(void)
{
    if (G.focus >= 0 && G.focus < G.napps) return G.apps[G.focus].id;
    return "settings";
}

void ui_focus_id(const char *id)
{
    int i;
    G.focus = 0;
    if (!id || !*id) return;
    if (!strcmp(id, "settings")) { G.focus = G.napps; return; }
    for (i = 0; i < G.napps; i++)
        if (!strcmp(G.apps[i].id, id)) { G.focus = i; return; }
}

/* menu_app: the app the grid's menu, its dialogs and the info page are about; -1 = it is gone. */
static int menu_app(void)
{
    int i;
    for (i = 0; i < G.napps; i++)
        if (!strcmp(G.apps[i].id, G.app_menu_id)) return i;
    return -1;
}

static int app_menu_index(void) { return G.app_menu ? menu_app() : -1; }

static int app_menu_items(const manifest *m, const char **labels, int *acts, int max)
{
    int n = 0;
    if (!m || max < 4) return 0;
    labels[n] = m->pinned ? "Unpin" : "Pin";
    acts[n++] = MENU_ACT_PIN;
    labels[n] = "App info"; acts[n++] = MENU_ACT_INFO;
    labels[n] = "Wipe data"; acts[n++] = MENU_ACT_WIPE;
    labels[n] = "Uninstall"; acts[n++] = MENU_ACT_UNINSTALL;
    return n;
}

/* The menu over a fullscreen app (SCR_MENU, spec 30 §5.2). */
static int open_menu_items(const char **labels, int *acts, int max)
{
    static char back[80], close_[160];
    const manifest *m = &G.app.m;
    int n = 0, i;
    if (!G.app.active || max < 3) return 0;
    /* BACK, MENU, the header's BACK and a tap outside go back to the app, so a resident app's menu starts with
     * Minimize. Without Minimize the focus would start on an app item or Close: there "Back to" stays. */
    if (m->resident) { labels[n] = "Minimize"; acts[n++] = MENU_ACT_MINIMIZE; }
    else { snprintf(back, sizeof back, "Back to %s", m->name); labels[n] = back; acts[n++] = MENU_ACT_RESUME; }
    for (i = 0; i < m->menu_n && n < max - 1; i++) {
        labels[n] = G.app.menu_labels[i][0] ? G.app.menu_labels[i] : m->menu_labels[i];
        acts[n++] = MENU_ACT_APP + i;
    }
    if (m->close_label[0]) snprintf(close_, sizeof close_, "%s", m->close_label);
    else snprintf(close_, sizeof close_, "Close %s", m->name);
    if (n < max) { labels[n] = close_; acts[n++] = MENU_ACT_CLOSE; }
    return n;
}

static int menu_vis(int n) { return n > MENU_VIS ? MENU_VIS : n; }

/* menu_scroll_to: the first row shown, kept in range. */
static void menu_scroll_to(int n, int top)
{
    int max = n - menu_vis(n);
    if (top > max) top = max;
    if (top < 0) top = 0;
    if (top != G.app_menu_top) { G.app_menu_top = top; request_redraw(); }
}

/* menu_focus_to: move the focus; the rows follow it. */
static void menu_focus_to(int n, int f)
{
    if (f > n - 1) f = n - 1;
    if (f < 0) f = 0;
    if (f != G.app_menu_focus) { G.app_menu_focus = f; request_redraw(); }
    if (f < G.app_menu_top) menu_scroll_to(n, f);
    else if (f >= G.app_menu_top + menu_vis(n)) menu_scroll_to(n, f - menu_vis(n) + 1);
}

/* The box and its rows: n = the rows shown (menu_vis), i = the place on the screen. */
static void app_menu_metrics(int n, double *hdr, double *row_h, double *gap, double *pad_b, double *font)
{
    if (n <= 4) {
        *hdr = MENU_HDR_H; *row_h = MENU_ROW_H; *gap = MENU_ROW_G; *pad_b = MENU_PAD_B; *font = 30;
    } else {
        double avail = (L_H - L_HDR_H) - 24;
        double rh;
        *hdr = 68; *gap = 8; *pad_b = 20;
        rh = floor((avail - *hdr - *pad_b - (n - 1) * *gap) / n);
        if (rh > MENU_ROW_H) rh = MENU_ROW_H;
        if (rh < 44) rh = 44;
        *row_h = rh;
        *font = rh >= 80 ? 30 : (rh >= 58 ? 26 : 22);
    }
}

static void app_menu_box(int n, double *bx, double *by, double *bw, double *bh)
{
    double hdr, row_h, gap, pad_b, font;
    double h;
    app_menu_metrics(n, &hdr, &row_h, &gap, &pad_b, &font);
    h = hdr + n * row_h + (n > 1 ? (n - 1) * gap : 0) + pad_b;
    *bx = MENU_X;
    *bw = MENU_W;
    *bh = h;
    *by = L_HDR_H + (L_H - L_HDR_H - h) / 2.0;
}

static void app_menu_row_rect(int n, int i, double *rx, double *ry, double *rw, double *rh)
{
    double bx, by, bw, bh, hdr, row_h, gap, pad_b, font;
    app_menu_metrics(n, &hdr, &row_h, &gap, &pad_b, &font);
    app_menu_box(n, &bx, &by, &bw, &bh);
    *rx = bx + MENU_PAD_X;
    *ry = by + hdr + i * (row_h + gap);
    *rw = bw - 2 * MENU_PAD_X;
    *rh = row_h;
}

void ui_after_scan(void)
{
    if (G.focus >= ui_tile_count()) G.focus = ui_tile_count() - 1;
    if (G.focus < 0) G.focus = 0;
    if (G.app_menu && app_menu_index() < 0) G.app_menu = 0;
    if (G.confirm > CONFIRM_OFF && menu_app() < 0) G.confirm = 0;
    if (G.screen == SCR_INFO && menu_app() < 0) ui_set_screen(SCR_GRID);
}

void ui_icons_free(void)
{
    int i;
    for (i = 0; i < L_MAX_APPS; i++) {
        if (G.icons[i]) cairo_surface_destroy(G.icons[i]);
        G.icons[i] = NULL;
    }
}

void ui_icons_reload(void)
{
    int i;
    ui_icons_free();
    for (i = 0; i < G.napps; i++) {
        char path[1024];
        struct stat st;
        cairo_surface_t *s;
        if (!G.apps[i].icon[0]) continue;
        snprintf(path, sizeof path, "%s/%s", G.apps[i].dir, G.apps[i].icon);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 1024 * 1024) continue;
        s = g80_png_load(path);
        if (!s) continue;
        if (cairo_image_surface_get_width(s) < 1 || cairo_image_surface_get_width(s) > 2048 ||
            cairo_image_surface_get_height(s) < 1 || cairo_image_surface_get_height(s) > 2048) {
            cairo_surface_destroy(s);
            continue;
        }
        G.icons[i] = s;
    }
}

void ui_toast(const char *text, unsigned ms)
{
    snprintf(G.toast, sizeof G.toast, "%s", text);
    G.toast_until = now_ms() + ms;
    g80_log("toast: %s", text);
    trace("toast %s", text);
    request_redraw();
}

/* build_rows: the Settings rows, refreshed each time the screen opens. */
static void build_rows(void)
{
    long mb = host_free_mb();
    int i;
    nrows = 0;
    snprintf(rows[nrows].text, sizeof rows[0].text, "Apps %s", L_VERSION); rows[nrows++].kind = R_INFO;
    if (mb >= 0) snprintf(rows[nrows].text, sizeof rows[0].text, "Free memory: %ld MB", mb);
    else snprintf(rows[nrows].text, sizeof rows[0].text, "Free memory: unknown");
    rows[nrows++].kind = R_INFO;
    {
        char mr[L_MAX_MEDIA + 1][L_PROBLEM_LEN + 8];
        int k, nm = media_rows(mr, L_MAX_MEDIA + 1);
        for (k = 0; k < nm && nrows < MAX_ROWS - 1; k++) {
            snprintf(rows[nrows].text, sizeof rows[0].text, "%s", mr[k]);
            rows[nrows++].kind = R_INFO;
        }
    }
    {
        char sr[L_MAX_SVC][L_PROBLEM_LEN + 8];
        int k, warn[L_MAX_SVC], ns = svc_rows(sr, warn, L_MAX_SVC);
        for (k = 0; k < ns && nrows < MAX_ROWS - 1; k++) {
            snprintf(rows[nrows].text, sizeof rows[0].text, "%s", sr[k]);
            rows[nrows++].kind = warn[k] ? R_WARN : R_INFO;
        }
    }
    for (i = 0; i < G.prob.n && nrows < MAX_ROWS - 2; i++) {
        snprintf(rows[nrows].text, sizeof rows[0].text, "%s", G.prob.line[i]);
        rows[nrows++].kind = R_WARN;
    }
    snprintf(rows[nrows].text, sizeof rows[0].text, "Hold Menu for app switch"); rows[nrows++].kind = R_HOLD;
    snprintf(rows[nrows].text, sizeof rows[0].text, "Turn Apps off"); rows[nrows++].kind = R_ACTION;
}

static void build_info(void)
{
    char ir[24][L_PROBLEM_LEN + 8];
    int i = menu_app(), n;
    nrows = 0;
    if (i < 0) return;
    n = appop_info_rows(&G.apps[i], ir, 24);
    for (i = 0; i < n && nrows < MAX_ROWS; i++) {
        snprintf(rows[nrows].text, sizeof rows[0].text, "%s", ir[i]);
        rows[nrows++].kind = R_INFO;
    }
}

void ui_set_screen(int scr)
{
    static const char *names[] = { "grid", "app", "settings", "off", "menu", "info", "switch" };
    if (scr != SCR_GRID) G.confirm = 0;
    if (scr == SCR_SETTINGS || scr == SCR_INFO) {
        if (scr == SCR_INFO) build_info();
        else build_rows();
        G.set_focus = 0;
        G.set_scroll = 0;
    }
    if (scr != SCR_GRID) G.app_menu = 0;
    G.menu_edit = 0;
    if (scr == SCR_MENU && G.screen != SCR_MENU) G.app_menu_focus = G.app_menu_top = 0;
    if (scr == SCR_APP && G.app.active) switch_used(G.app.m.id);
    if (scr == SCR_SWITCH) sw_top = 0;
    if (G.screen != scr) trace("screen %s", names[scr]);
    G.screen = scr;
    ptr_pressed = -1000;
    request_redraw();
}

/* ---------------------------------------------------------------- drawing */

/* fit_line: one line centred at cx (or left at x when !center), shrinking from px to min_px, then
 * ellipsis. */
static void fit_line(cairo_t *cr, g80_font f, double px, double min_px, double x, double y, double maxw,
                     int center, uint32_t col, const char *text)
{
    char buf[256];
    double w;
    size_t n;
    while ((w = g80_text_width(cr, f, px, text)) > maxw && px > min_px) px -= 2;
    snprintf(buf, sizeof buf, "%s", text);
    n = strlen(buf);
    while (w > maxw && n > 0) {
        do n--; while (n > 0 && ((unsigned char)buf[n] & 0xc0) == 0x80);
        if (n + 4 > sizeof buf) break;
        strcpy(buf + n, "\xe2\x80\xa6");
        w = g80_text_width(cr, f, px, buf);
    }
    g80_text(cr, f, px, center ? x - w / 2 : x, y, col, buf);
}

static void tile_rect(int i, double *x, double *y)
{
    int slot = i % PER_PAGE;
    *x = GRID_X + (slot % COLS) * (TILE_W + GAP_X);
    *y = GRID_Y + (slot / COLS) * (TILE_H + GAP_Y);
}

static void draw_gear(cairo_t *cr, double cx, double cy)
{
    int k;
    g80_set_color(cr, G80_COL_TEXT);
    cairo_set_line_width(cr, 10);
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, 30, 0, 2 * M_PI);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 14);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    for (k = 0; k < 8; k++) {
        double a = k * M_PI / 4;
        cairo_move_to(cr, cx + cos(a) * 34, cy + sin(a) * 34);
        cairo_line_to(cr, cx + cos(a) * 48, cy + sin(a) * 48);
    }
    cairo_stroke(cr);
}

static void draw_glyph(cairo_t *cr, double x, double y, const char *name)
{
    char first[8] = "?";
    size_t n = 1;
    if (name[0]) {
        while (name[n] && ((unsigned char)name[n] & 0xc0) == 0x80 && n < sizeof first - 1) n++;
        memcpy(first, name, n);
        first[n] = 0;
    }
    g80_round_rect(cr, x + 6, y + 6, 128, 128, 28);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_set_line_width(cr, 4);
    cairo_stroke(cr);
    {
        double w = g80_text_width(cr, G80_FONT_BOLD, 72, first);
        g80_text(cr, G80_FONT_BOLD, 72, x + 70 - w / 2, y + 96, G80_COL_TEXT, first);
    }
}

static void draw_icon(cairo_t *cr, cairo_surface_t *s, double x, double y)
{
    double iw = cairo_image_surface_get_width(s), ih = cairo_image_surface_get_height(s);
    double sc = fmin(140.0 / iw, 140.0 / ih);
    cairo_save(cr);
    cairo_rectangle(cr, x, y, 140, 140);
    cairo_clip(cr);
    cairo_translate(cr, x + (140 - iw * sc) / 2, y + (140 - ih * sc) / 2);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, s, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_restore(cr);
}

static void draw_pin_badge(cairo_t *cr, double cx, double cy)
{
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, M_PI / 4.0);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_arc(cr, 0, -7, 6, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_rectangle(cr, -7, -2, 14, 4);
    cairo_fill(cr);
    cairo_set_line_width(cr, 3);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, 0, 2);
    cairo_line_to(cr, 0, 12);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void draw_tile_at(cairo_t *cr, int i, double x, double y, const char *state, int target, int focused)
{
    int settings = i >= G.napps;
    const char *name = settings ? "Settings" : G.apps[i].name;
    g80_round_rect(cr, x, y, TILE_W, TILE_H, 18);
    g80_set_color(cr, ptr_pressed == target ? G80_COL_PRESSED : G80_COL_PANEL);
    cairo_fill(cr);
    if (settings) draw_gear(cr, x + TILE_W / 2.0, y + 16 + 70);
    else if (G.icons[i]) draw_icon(cr, G.icons[i], x + (TILE_W - 140) / 2.0, y + 16);
    else draw_glyph(cr, x + (TILE_W - 140) / 2.0, y + 16, name);
    if (!settings && G.apps[i].pinned) draw_pin_badge(cr, x + TILE_W - 28, y + 28);
    fit_line(cr, G80_FONT_REGULAR, 30, 22, x + TILE_W / 2.0, y + 196, TILE_W - 20, 1, G80_COL_TEXT, name);
    if (state && *state) fit_line(cr, G80_FONT_REGULAR, 22, 22, x + TILE_W / 2.0, y + 230, TILE_W - 20, 1, G80_COL_TEXT2, state);
    if (focused) g80_focus_ring(cr, x, y, TILE_W, TILE_H, 18);
}

static void draw_tile(cairo_t *cr, int i)
{
    double x, y;
    tile_rect(i, &x, &y);
    draw_tile_at(cr, i, x, y, i >= G.napps ? "" : app_title_get(G.apps[i].id), T_TILE + i, i == G.focus);
}

static void draw_dots(cairo_t *cr, int n, int at, double y)
{
    double x0 = L_W / 2.0 - (n - 1) * 14.0;
    int i;
    for (i = 0; i < n; i++) {
        cairo_new_path(cr);
        cairo_arc(cr, x0 + i * 28.0, y, 6, 0, 2 * M_PI);
        g80_set_color(cr, i == at ? G80_COL_FOCUS : G80_COL_TEXT2);
        cairo_fill(cr);
    }
}

/* The switcher (spec 30 §5.6): one row of cards, COLS at a time. sw_card: the i-th card shown. */
#define SW_Y (L_HDR_H + 150)
static double sw_card(int i, int vis) { return (L_W - (vis * TILE_W + (vis - 1) * GAP_X)) / 2.0 + i * (TILE_W + GAP_X); }

static void draw_switch(cairo_t *cr)
{
    int idx[L_MAX_APPS], n = switch_list(idx, L_MAX_APPS), sel = switch_sel(idx, n), vis = n < COLS ? n : COLS, i;
    if (sel < sw_top) sw_top = sel;
    if (sel >= sw_top + vis) sw_top = sel - vis + 1;
    if (sw_top > n - vis) sw_top = n - vis;
    for (i = 0; i < vis; i++) {
        const manifest *m = &G.apps[idx[sw_top + i]];
        const char *t = app_title_get(m->id);
        draw_tile_at(cr, idx[sw_top + i], sw_card(i, vis), SW_Y, *t ? t : switch_running(m) ? "Running" : "Starts again",
                     T_SWITCH + idx[sw_top + i], sw_top + i == sel);
    }
    if (n > vis) draw_dots(cr, n, sel, SW_Y + TILE_H + 36);
    fit_line(cr, G80_FONT_REGULAR, 28, 22, L_W / 2.0, SW_Y + TILE_H + 110, 1100, 1, G80_COL_TEXT2,
             "Turn to choose, push to switch, BACK to cancel");
}

static void draw_grid(cairo_t *cr)
{
    int n = ui_tile_count(), page = G.focus / PER_PAGE, pages = (n + PER_PAGE - 1) / PER_PAGE, i;
    for (i = page * PER_PAGE; i < n && i < (page + 1) * PER_PAGE; i++) draw_tile(cr, i);
    if (G.napps == 0 && !media_any_apps()) {   /* spec 70 section 5: no card, only Settings and this line */
        const char *t = "Insert the apps card";
        double w = g80_text_width(cr, G80_FONT_REGULAR, 36, t);
        g80_text(cr, G80_FONT_REGULAR, 36, (L_W - w) / 2, 520, G80_COL_TEXT2, t);
    }
    if (pages > 1) draw_dots(cr, pages, page, DOTS_Y);
}

static void clock_text(char *out, size_t n)
{
    struct tm tm;
    time_t t;
    int h;
    if (G.headless) {
        unsigned long min = (unsigned long)(G.vclock / 60000);
        unsigned long hm = (9 * 60 + 41 + min) % (24 * 60);
        memset(&tm, 0, sizeof tm);
        tm.tm_hour = (int)(hm / 60);
        tm.tm_min = (int)(hm % 60);
    } else {
        t = time(NULL);
        localtime_r(&t, &tm);
    }
    h = tm.tm_hour % 12;
    snprintf(out, n, "%d:%02d %s", h ? h : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
}

static void draw_header(cairo_t *cr)
{
    const char *title = "Apps";
    char clk[16];
    double w;
    if (G.screen == SCR_SETTINGS) title = "Settings";
    else if (G.screen == SCR_SWITCH) title = "Switch app";
    else if (G.screen == SCR_INFO && menu_app() >= 0) title = G.apps[menu_app()].name;
    else if ((G.screen == SCR_APP || G.screen == SCR_MENU) && G.app.active) title = G.app.m.name;
    /* BACK button: rounded panel + a chevron drawn with lines */
    g80_round_rect(cr, 8, 8, 96, 77, 14);
    g80_set_color(cr, ptr_pressed == T_BACKBTN ? G80_COL_PRESSED : G80_COL_PANEL);
    cairo_fill(cr);
    g80_set_color(cr, G80_COL_TEXT);
    cairo_set_line_width(cr, 6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 64, 26);
    cairo_line_to(cr, 44, 46.5);
    cairo_line_to(cr, 64, 67);
    cairo_stroke(cr);
    fit_line(cr, G80_FONT_BOLD, 40, 28, L_W / 2.0, 61, 760, 1, G80_COL_TEXT, title);
    clock_text(clk, sizeof clk);
    w = g80_text_width(cr, G80_FONT_REGULAR, 36, clk);
    g80_text(cr, G80_FONT_REGULAR, 36, L_W - 28 - w, 60, G80_COL_TEXT, clk);
    cairo_rectangle(cr, 0, L_HDR_H - 1, L_W, 1);
    g80_set_color(cr, 0x1d3a55ffu);
    cairo_fill(cr);
}

static void draw_settings(cairo_t *cr)
{
    int i;
    for (i = G.set_scroll; i < nrows && i < G.set_scroll + ROWS_VIS; i++) {
        double y = ROWS_Y + (i - G.set_scroll) * ROW_P;
        uint32_t col = rows[i].kind == R_WARN ? G80_COL_WARN : G80_COL_TEXT;
        g80_round_rect(cr, ROW_X, y, ROW_W, ROW_H, 14);
        g80_set_color(cr, ptr_pressed == T_ROW + i ? G80_COL_PRESSED : G80_COL_PANEL);
        cairo_fill(cr);
        fit_line(cr, G80_FONT_REGULAR, 30, 22, ROW_X + 28, y + 59, ROW_W - 100, 0, col, rows[i].text);
        if (rows[i].kind == R_HOLD) {     /* off, the hold still works inside Apps */
            const char *v = G.hold_menu ? "On: everywhere" : "Off: only inside Apps";
            g80_text(cr, G80_FONT_REGULAR, 28, ROW_X + ROW_W - 32 - g80_text_width(cr, G80_FONT_REGULAR, 28, v), y + 58,
                     G.hold_menu ? G80_COL_FOCUS : G80_COL_TEXT2, v);
        }
        if (rows[i].kind == R_ACTION) {   /* chevron ">" */
            g80_set_color(cr, G80_COL_TEXT2);
            cairo_set_line_width(cr, 5);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, ROW_X + ROW_W - 52, y + 32);
            cairo_line_to(cr, ROW_X + ROW_W - 36, y + 48);
            cairo_line_to(cr, ROW_X + ROW_W - 52, y + 64);
            cairo_stroke(cr);
        }
        if (i == G.set_focus && !G.confirm) g80_focus_ring(cr, ROW_X, y, ROW_W, ROW_H, 14);
    }
}

static void dlg_buttons(g80_button *b)
{
    memset(b, 0, 2 * sizeof *b);
    b[0].x = 300; b[0].y = 500; b[0].w = 320; b[0].h = 96; 
    b[0].label = G.confirm == CONFIRM_WIPE ? "Wipe data" : G.confirm == CONFIRM_UNINSTALL ? "Uninstall" : "Turn off";
    b[1].x = 660; b[1].y = 500; b[1].w = 320; b[1].h = 96; b[1].label = "Cancel";
    b[0].focused = G.confirm_focus == 0;
    b[1].focused = G.confirm_focus == 1;
    b[0].pressed = ptr_pressed == T_DLG_OFF;
    b[1].pressed = ptr_pressed == T_DLG_CAN;
}

static void draw_confirm(cairo_t *cr)
{
    g80_button b[2];
    char title[80] = "Turn Apps off?";
    const char *text = "SiriusXM Data comes back after a restart.";
    if (G.confirm > CONFIRM_OFF) {
        int i = menu_app();
        const char *name = i >= 0 ? G.apps[i].name : "";
        if (G.confirm == CONFIRM_WIPE) {
            snprintf(title, sizeof title, "Wipe data of %s?", name);
            text = "Its saves, settings and logs are erased. This cannot be undone.";
        } else {
            snprintf(title, sizeof title, "Uninstall %s?", name);
            text = "The app is removed from the card. Its data stays: to erase it too, use Wipe data first.";
        }
    }
    cairo_rectangle(cr, 0, L_HDR_H, L_W, L_H - L_HDR_H);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_fill(cr);
    g80_round_rect(cr, 240, 170, 800, 460, 20);
    g80_set_color(cr, 0x0d2236ffu);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x2b4a68ffu);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    fit_line(cr, G80_FONT_BOLD, 42, 30, L_W / 2.0, 270, 720, 1, G80_COL_TEXT, title);
    g80_text_box(cr, G80_FONT_REGULAR, 30, 24, 280, 300, 720, 150, G80_ALIGN_CENTER, G80_COL_TEXT2,
                 text);
    dlg_buttons(b);
    g80_button_draw(cr, &b[0], 30);
    g80_button_draw(cr, &b[1], 30);
}

static void draw_menu_box(cairo_t *cr, const char *title, const char **labels, int n)
{
    int i, all = n;
    double bx, by, bw, bh, hdr, row_h, gap, pad_b, font;
    n = menu_vis(all);
    app_menu_metrics(n, &hdr, &row_h, &gap, &pad_b, &font);
    app_menu_box(n, &bx, &by, &bw, &bh);
    cairo_rectangle(cr, 0, L_HDR_H, L_W, L_H - L_HDR_H);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_fill(cr);
    g80_round_rect(cr, bx, by, bw, bh, 20);
    g80_set_color(cr, 0x0d2236ffu);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x2b4a68ffu);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    fit_line(cr, G80_FONT_BOLD, n <= 4 ? 40 : 32, 24, L_W / 2.0, by + (n <= 4 ? 62 : 46), bw - 80, 1,
             G80_COL_TEXT, title);
    for (i = 0; i < n; i++) {
        g80_button b;
        double rx, ry, rw, rh;
        app_menu_row_rect(n, i, &rx, &ry, &rw, &rh);
        memset(&b, 0, sizeof b);
        b.x = rx; b.y = ry; b.w = rw; b.h = rh;
        b.label = labels[G.app_menu_top + i];
        b.focused = G.app_menu_top + i == G.app_menu_focus;
        b.pressed = ptr_pressed == T_MENU_ITEM + G.app_menu_top + i;
        g80_button_draw(cr, &b, font);
    }
    if (all > n) {   /* scroll bar: how much there is, and where this is */
        double sx = bx + bw - 23, sy = by + hdr, sh = n * row_h + (n - 1) * gap;
        g80_round_rect(cr, sx, sy, 8, sh, 4);
        g80_set_color(cr, G80_COL_PANEL);
        cairo_fill(cr);
        g80_round_rect(cr, sx, sy + sh * G.app_menu_top / all, 8, sh * n / all, 4);
        g80_set_color(cr, G80_COL_TEXT2);
        cairo_fill(cr);
    }
}

static void adj_buttons(g80_button *b)
{
    int i;
    memset(b, 0, 3 * sizeof *b);
    b[0].x = ADJ_X + 40; b[0].label = "\xe2\x80\x93";
    b[1].x = ADJ_X + ADJ_W - 40 - ADJ_BTN; b[1].label = "+";
    for (i = 0; i < 2; i++) { b[i].y = ADJ_ROW_Y; b[i].w = b[i].h = ADJ_BTN; }
    b[2].x = (L_W - 320) / 2.0; b[2].y = ADJ_Y + ADJ_H - 36 - 96; b[2].w = 320; b[2].h = 96; b[2].label = "OK";
    b[0].pressed = ptr_pressed == T_ADJ_MINUS;
    b[1].pressed = ptr_pressed == T_ADJ_PLUS;
    b[2].pressed = ptr_pressed == T_ADJ_OK;
}

static void draw_adjuster(cairo_t *cr)
{
    int slot = G.menu_edit - 1;
    const int *r = host_menu_range(slot);
    double y = ADJ_ROW_Y + ADJ_BTN / 2.0, w = ADJ_BAR_X1 - ADJ_BAR_X0, x;
    g80_button b[3];
    if (!r) return;
    x = ADJ_BAR_X0 + w * (G.app.menu_val[slot] - r[0]) / (r[1] - r[0]);
    cairo_rectangle(cr, 0, L_HDR_H, L_W, L_H - L_HDR_H);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_fill(cr);
    g80_round_rect(cr, ADJ_X, ADJ_Y, ADJ_W, ADJ_H, 20);
    g80_set_color(cr, 0x0d2236ffu);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x2b4a68ffu);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    fit_line(cr, G80_FONT_BOLD, 40, 28, L_W / 2.0, ADJ_Y + 72, ADJ_W - 80, 1, G80_COL_TEXT,
             G.app.menu_labels[slot][0] ? G.app.menu_labels[slot] : G.app.m.menu_labels[slot]);
    g80_round_rect(cr, ADJ_BAR_X0, y - 8, w, 16, 8);
    g80_set_color(cr, G80_COL_PANEL);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x2b4a68ffu);
    cairo_stroke(cr);
    if (x > ADJ_BAR_X0 + 16) {
        g80_round_rect(cr, ADJ_BAR_X0, y - 8, x - ADJ_BAR_X0, 16, 8);
        g80_set_color(cr, G80_COL_FOCUS);
        cairo_fill(cr);
    }
    if (r[0] < 0 && r[1] > 0) {   /* where 0 is */
        cairo_rectangle(cr, ADJ_BAR_X0 + w * -r[0] / (r[1] - r[0]) - 1.5, y + 32, 3, 14);
        g80_set_color(cr, G80_COL_TEXT2);
        cairo_fill(cr);
    }
    cairo_arc(cr, x, y, 24, 0, 2 * M_PI);
    g80_set_color(cr, G80_COL_TEXT);
    cairo_fill_preserve(cr);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_set_line_width(cr, 5);
    cairo_stroke(cr);
    adj_buttons(b);
    g80_button_draw(cr, &b[0], 48);
    g80_button_draw(cr, &b[1], 48);
    g80_button_draw(cr, &b[2], 30);
}

/* menu_rows: the rows of the menu on the screen now, 0 = none. */
static int menu_rows(void)
{
    const char *labels[MENU_MAX];
    int acts[MENU_MAX], idx;
    if (G.screen == SCR_MENU) return open_menu_items(labels, acts, MENU_MAX);
    if (G.screen == SCR_GRID && G.app_menu && (idx = app_menu_index()) >= 0)
        return app_menu_items(&G.apps[idx], labels, acts, MENU_MAX);
    return 0;
}

static void draw_app_menu(cairo_t *cr)
{
    int idx = app_menu_index(), n;
    const char *labels[MENU_MAX];
    int acts[MENU_MAX];
    if (idx < 0) return;
    n = app_menu_items(&G.apps[idx], labels, acts, MENU_MAX);
    draw_menu_box(cr, G.apps[idx].name, labels, n);
}

static void draw_open_menu(cairo_t *cr)
{
    const char *labels[MENU_MAX];
    int acts[MENU_MAX], n = open_menu_items(labels, acts, MENU_MAX);
    if (n > 0) draw_menu_box(cr, G.app.m.name, labels, n);
}

static void draw_toast(cairo_t *cr)
{
    double w, x;
    if (!G.toast[0] || now_ms() >= G.toast_until) return;
    w = g80_text_width(cr, G80_FONT_REGULAR, 30, G.toast) + 64;
    if (w > 900) w = 900;
    x = (L_W - w) / 2;
    g80_round_rect(cr, x, 590, w, 72, 16);
    cairo_set_source_rgba(cr, 0.02, 0.06, 0.10, 0.92);
    cairo_fill_preserve(cr);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    fit_line(cr, G80_FONT_REGULAR, 30, 22, L_W / 2.0, 636, w - 40, 1, G80_COL_TEXT, G.toast);
}

void ui_draw(cairo_t *cr)
{
    char buf[128];
    g80_fill_background(cr, L_W, L_H);
    draw_header(cr);
    switch (G.screen) {
    case SCR_GRID: draw_grid(cr); if (G.app_menu) draw_app_menu(cr); if (G.confirm) draw_confirm(cr); break;
    case SCR_SETTINGS: draw_settings(cr); if (G.confirm) draw_confirm(cr); break;
    case SCR_INFO: draw_settings(cr); break;
    case SCR_SWITCH: draw_switch(cr); break;
    case SCR_MENU: draw_open_menu(cr); if (G.menu_edit) draw_adjuster(cr); break;
    case SCR_APP:
        if (G.app.active && !G.app.ready && now_ms() < G.app.t_open + 5000) {
            snprintf(buf, sizeof buf, "Starting %s\xe2\x80\xa6", G.app.m.name);
            fit_line(cr, G80_FONT_REGULAR, 36, 28, L_W / 2.0, L_HDR_H + 627 / 2.0 + 12, 1100, 1, G80_COL_TEXT, buf);
        }
        if (G.headless) {   /* placeholder for the app's own window (separate process) */
            unsigned long id;
            if (win_headless_child_mapped(G.w, &id)) {
                cairo_rectangle(cr, 4, L_HDR_H + 4, L_W - 8, L_H - L_HDR_H - 8);
                g80_set_color(cr, 0x2b4a68ffu);
                cairo_set_line_width(cr, 4);
                cairo_stroke(cr);
                snprintf(buf, sizeof buf, "[app %s]", G.app.m.id);
                fit_line(cr, G80_FONT_REGULAR, 30, 22, L_W / 2.0, 420, 1100, 1, G80_COL_TEXT2, buf);
            }
        }
        break;
    case SCR_OFF:
        g80_text_box(cr, G80_FONT_BOLD, 42, 30, 140, L_HDR_H + 120, 1000, 380, G80_ALIGN_CENTER, G80_COL_TEXT,
                     "Apps is off. Restart the car.");
        break;
    }
    if (G.popup) popup_draw(cr);
    draw_toast(cr);
}

uint64_t ui_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (G.toast[0]) {
        if (now >= G.toast_until) { G.toast[0] = 0; request_redraw(); }
        else next = G.toast_until;
    }
    if (!G.headless) {   /* clock: redraw on each minute boundary of the wall clock */
        time_t t = time(NULL);
        uint64_t to_min = (uint64_t)(60 - (t % 60)) * 1000;
        static time_t last_min = 0;
        if (t / 60 != last_min) { last_min = t / 60; request_redraw(); }
        if (now + to_min < next) next = now + to_min;
    }
    return next;
}

/* ---------------------------------------------------------------- input */

static void open_tile(int i)
{
    if (i >= G.napps) { ui_set_screen(SCR_SETTINGS); return; }
    settings_save();
    host_open(i);
}

static void move_focus(int to)
{
    int n = ui_tile_count();
    if (to < 0) to = 0;
    if (to > n - 1) to = n - 1;
    if (to != G.focus) {
        G.focus = to;
        trace("focus %d %s", G.focus, ui_focused_id());
        request_redraw();
    }
}

static void grid_back(void)
{
    if (G.standalone) { g80_log("BACK on the grid (standalone): exit"); G.quitting = 1; G.t_exit = now_ms(); return; }
    shell_send("back");
}

static void settings_move(int d)
{
    int f = G.set_focus + d;
    if (f > nrows - 1) f = nrows - 1;
    if (f < 0) f = 0;
    G.set_focus = f;
    if (G.set_focus < G.set_scroll) G.set_scroll = G.set_focus;
    if (G.set_focus >= G.set_scroll + ROWS_VIS) G.set_scroll = G.set_focus - ROWS_VIS + 1;
    request_redraw();
}

static void settings_push(void)
{
    if (G.set_focus >= nrows) return;
    if (rows[G.set_focus].kind == R_ACTION) { G.confirm = CONFIRM_OFF; G.confirm_focus = 1; trace("confirm"); }
    if (rows[G.set_focus].kind == R_HOLD) {
        G.hold_menu = !G.hold_menu;
        g80_log("settings: hold MENU on the car's screens %s", G.hold_menu ? "on" : "off");
        settings_save();
    }
    request_redraw();
}

static void confirm_choose(int which)
{
    int kind = G.confirm, i = menu_app();
    G.confirm = 0;
    if (which == 0 && kind > CONFIRM_OFF) {
        if (i >= 0) {
            manifest m = G.apps[i];   /* a copy: a rescan may move the list */
            appop_start(&m, kind == CONFIRM_WIPE ? OP_WIPE : OP_UNINSTALL);
        }
    } else if (which == 0) {
        trace("turn-off");
        if (turn_off() == 0) ui_set_screen(SCR_OFF);
        else ui_toast("Could not turn Apps off", 3000);
    }
    request_redraw();
}

static void app_menu_close(void)
{
    if (!G.app_menu) return;
    G.app_menu = 0;
    ptr_pressed = -1000;
    trace("menu close");
    request_redraw();
}

static void app_menu_activate(int item)
{
    int idx = app_menu_index(), n;
    const char *labels[MENU_MAX];
    int acts[MENU_MAX];
    if (idx < 0) { app_menu_close(); return; }
    n = app_menu_items(&G.apps[idx], labels, acts, MENU_MAX);
    if (item < 0 || item >= n) return;
    G.app_menu = 0;
    ptr_pressed = -1000;
    if (acts[item] == MENU_ACT_PIN) {
        manifest m = G.apps[idx];
        media_set_pinned(&m, !m.pinned);
    } else if (acts[item] == MENU_ACT_INFO) {
        ui_set_screen(SCR_INFO);
    } else if (acts[item] == MENU_ACT_WIPE && !appop_has_data(&G.apps[idx])) {
        char msg[80];
        snprintf(msg, sizeof msg, "%s has no data", G.apps[idx].name);
        ui_toast(msg, 3000);
    } else {
        G.confirm = acts[item] == MENU_ACT_WIPE ? CONFIRM_WIPE : CONFIRM_UNINSTALL;
        G.confirm_focus = 1;
        trace("confirm %s", G.confirm == CONFIRM_WIPE ? "wipe" : "uninstall");
    }
    request_redraw();
}

/* adj_step: n steps from where it stands; from between two steps to the next one that way. */
static void adj_step(int n)
{
    int slot = G.menu_edit - 1, v;
    const int *r = host_menu_range(slot);
    if (!r || !n) return;
    v = G.app.menu_val[slot] - r[0];
    host_menu_set(slot, r[0] + (v / r[2] + n + (n < 0 && v % r[2] ? 1 : 0)) * r[2]);
}

/* adj_at: the finger is at x on the bar. */
static void adj_at(int x)
{
    int slot = G.menu_edit - 1;
    const int *r = host_menu_range(slot);
    if (!r) return;
    host_menu_set(slot, r[0] + (int)lround((double)(x - ADJ_BAR_X0) / (ADJ_BAR_X1 - ADJ_BAR_X0) * ((r[1] - r[0]) / r[2])) * r[2]);
}

static void adj_close(const char *why)
{
    const char *id = G.app.m.menu_ids[G.menu_edit - 1];
    g80_log("menu %s: %s set to %d (%s)", G.app.m.id, id, G.app.menu_val[G.menu_edit - 1], why);
    trace("appmenu-adjust %s close %s", id, why);
    G.menu_edit = 0;
    ptr_pressed = -1000;
    request_redraw();
}

static void open_menu_activate(int item)
{
    const char *labels[MENU_MAX];
    int acts[MENU_MAX], n = open_menu_items(labels, acts, MENU_MAX);
    ptr_pressed = -1000;
    if (item < 0 || item >= n) return;
    trace("appmenu-pick %s", labels[item]);
    if (acts[item] >= MENU_ACT_APP && host_menu_range(acts[item] - MENU_ACT_APP)) {
        G.app_menu_focus = item;         /* a tap too: the jog goes on from here afterwards */
        G.menu_edit = acts[item] - MENU_ACT_APP + 1;
        g80_log("menu %s: adjust %s", G.app.m.id, G.app.m.menu_ids[G.menu_edit - 1]);
        trace("appmenu-adjust %s open", G.app.m.menu_ids[G.menu_edit - 1]);
    } else if (acts[item] >= MENU_ACT_APP) {
        host_menu_item(acts[item] - MENU_ACT_APP);
    } else switch (acts[item]) {
    case MENU_ACT_RESUME: host_menu_back("picked"); break;
    case MENU_ACT_MINIMIZE: host_menu_minimize(); break;
    case MENU_ACT_CLOSE: host_menu_close(); break;
    default: break;
    }
    request_redraw();
}

void ui_key(const keyev *k)
{
    int n = ui_tile_count(), page, slot;
    if (k->status != G80_PRESS) return;
    if (G.screen == SCR_OFF) { if (k->key == G80_KEY_BACK) shell_send("back"); return; }
    if (G.screen == SCR_SWITCH) {
        switch (k->key) {
        case G80_KEY_JOG: switch_move(k->n); break;
        case G80_KEY_LEFT: switch_move(-1); break;
        case G80_KEY_RIGHT: switch_move(1); break;
        case G80_KEY_PUSH: case G80_KEY_TUNE_PUSH: switch_push(); break;
        case G80_KEY_BACK: switch_back("back"); break;
        case G80_KEY_MENU: switch_back("menu"); break;
        default: break;
        }
        return;
    }
    if (G.screen == SCR_MENU && G.menu_edit) {
        switch (k->key) {
        case G80_KEY_JOG: adj_step(k->n); break;
        case G80_KEY_LEFT: case G80_KEY_DOWN: adj_step(-1); break;
        case G80_KEY_RIGHT: case G80_KEY_UP: adj_step(1); break;
        case G80_KEY_PUSH: case G80_KEY_TUNE_PUSH: adj_close("push"); break;
        case G80_KEY_BACK: adj_close("back"); break;
        case G80_KEY_MENU: adj_close("menu"); break;
        default: break;
        }
        return;
    }
    if (G.screen == SCR_MENU) {
        switch (k->key) {
        case G80_KEY_JOG: menu_focus_to(menu_rows(), G.app_menu_focus + k->n); break;
        case G80_KEY_UP: menu_focus_to(menu_rows(), G.app_menu_focus - 1); break;
        case G80_KEY_DOWN: menu_focus_to(menu_rows(), G.app_menu_focus + 1); break;
        case G80_KEY_PUSH:
        case G80_KEY_TUNE_PUSH:
            open_menu_activate(G.app_menu_focus);
            break;
        case G80_KEY_BACK:
        case G80_KEY_MENU:
            host_menu_back(k->key == G80_KEY_MENU ? "menu" : "back");
            break;
        default: break;
        }
        return;
    }
    if ((G.screen == SCR_SETTINGS || G.screen == SCR_GRID) && G.confirm) {
        switch (k->key) {
        case G80_KEY_JOG: if (k->n) G.confirm_focus = k->n > 0; request_redraw(); break;
        case G80_KEY_LEFT: G.confirm_focus = 0; request_redraw(); break;
        case G80_KEY_RIGHT: G.confirm_focus = 1; request_redraw(); break;
        case G80_KEY_PUSH: confirm_choose(G.confirm_focus); break;
        case G80_KEY_BACK: confirm_choose(1); break;
        default: break;
        }
        return;
    }
    if (G.screen == SCR_SETTINGS || G.screen == SCR_INFO) {
        switch (k->key) {
        case G80_KEY_JOG: settings_move(k->n); break;
        case G80_KEY_UP: settings_move(-1); break;
        case G80_KEY_DOWN: settings_move(1); break;
        case G80_KEY_PUSH: settings_push(); break;
        case G80_KEY_BACK: ui_set_screen(SCR_GRID); break;
        default: break;
        }
        return;
    }
    if (G.screen != SCR_GRID) return;
    if (G.app_menu) {
        if (app_menu_index() < 0) { app_menu_close(); return; }
        switch (k->key) {
        case G80_KEY_JOG: menu_focus_to(menu_rows(), G.app_menu_focus + k->n); break;
        case G80_KEY_UP: menu_focus_to(menu_rows(), G.app_menu_focus - 1); break;
        case G80_KEY_DOWN: menu_focus_to(menu_rows(), G.app_menu_focus + 1); break;
        case G80_KEY_PUSH:
        case G80_KEY_TUNE_PUSH:
            app_menu_activate(G.app_menu_focus);
            break;
        case G80_KEY_BACK:
        case G80_KEY_MENU:
            app_menu_close();
            break;
        default: break;
        }
        return;
    }
    page = G.focus / PER_PAGE;
    slot = G.focus % PER_PAGE;
    switch (k->key) {
    case G80_KEY_JOG: move_focus(G.focus + k->n); break;
    case G80_KEY_LEFT: if (page > 0) move_focus((page - 1) * PER_PAGE + slot); break;
    case G80_KEY_RIGHT: if ((page + 1) * PER_PAGE < n) move_focus((page + 1) * PER_PAGE + slot); break;
    case G80_KEY_UP: if (slot >= COLS) move_focus(G.focus - COLS); break;
    case G80_KEY_DOWN: if (slot < COLS && G.focus + COLS < n) move_focus(G.focus + COLS); break;
    case G80_KEY_PUSH: open_tile(G.focus); break;
    case G80_KEY_MENU:
        if (G.focus >= 0 && G.focus < G.napps && !media_pending()) {
            G.app_menu = 1;
            G.app_menu_focus = G.app_menu_top = 0;
            snprintf(G.app_menu_id, sizeof G.app_menu_id, "%s", G.apps[G.focus].id);
            ptr_pressed = -1000;
            trace("menu %s", G.app_menu_id);
            request_redraw();
        }
        break;
    case G80_KEY_BACK: grid_back(); break;
    default: break;
    }
}

/* menu_drag: a finger moves on a menu that scrolls: the rows go with it, and it picks nothing any more. */
static void menu_drag(int y)
{
    double hdr, row_h, gap, pad_b, font;
    int n = menu_rows(), d = y - drag_y, f;
    if (!dragging && d > -MENU_DRAG_PX && d < MENU_DRAG_PX) return;
    if (!dragging) { dragging = 1; G.ptr_target = -1000; ptr_pressed = -1000; request_redraw(); }
    app_menu_metrics(menu_vis(n), &hdr, &row_h, &gap, &pad_b, &font);
    menu_scroll_to(n, drag_top - (int)lround(d / (row_h + gap)));
    f = G.app_menu_focus;                    /* the focus stays on the screen: the jog goes on from here */
    if (f < G.app_menu_top) f = G.app_menu_top;
    if (f >= G.app_menu_top + menu_vis(n)) f = G.app_menu_top + menu_vis(n) - 1;
    if (f != G.app_menu_focus) { G.app_menu_focus = f; request_redraw(); }
}

/* hit: the target under (x, y) on the current screen, or -1000. */
static int hit(int x, int y)
{
    int i, n, page;
    if (x >= 8 && x < 104 && y >= 8 && y < 85) return T_BACKBTN;
    if (G.screen == SCR_SWITCH) {
        int idx[L_MAX_APPS], vis;
        n = switch_list(idx, L_MAX_APPS);
        vis = n < COLS ? n : COLS;
        for (i = 0; i < vis && sw_top + i < n; i++)
            if (x >= sw_card(i, vis) && x < sw_card(i, vis) + TILE_W && y >= SW_Y && y < SW_Y + TILE_H) return T_SWITCH + idx[sw_top + i];
        return y >= L_HDR_H ? T_MENU_DISMISS : -1000;
    }
    if (G.screen == SCR_MENU && G.menu_edit) {
        g80_button b[3];
        adj_buttons(b);
        for (i = 0; i < 3; i++)
            if (g80_button_hit(&b[i], x, y)) return i == 0 ? T_ADJ_MINUS : i == 1 ? T_ADJ_PLUS : T_ADJ_OK;
        if (y >= ADJ_ROW_Y && y < ADJ_ROW_Y + ADJ_BTN && x >= ADJ_BAR_X0 - 30 && x < ADJ_BAR_X1 + 30) return T_ADJ_BAR;
        if (x >= ADJ_X && x < ADJ_X + ADJ_W && y >= ADJ_Y && y < ADJ_Y + ADJ_H) return -1000;
        return y >= L_HDR_H ? T_MENU_DISMISS : -1000;
    }
    if (G.screen == SCR_MENU || (G.screen == SCR_GRID && G.app_menu)) {
        int vis = menu_vis(menu_rows());
        double bx, by, bw, bh;
        if (G.screen == SCR_GRID && vis == 0) return -1000;
        for (i = 0; i < vis; i++) {
            double rx, ry, rw, rh;
            app_menu_row_rect(vis, i, &rx, &ry, &rw, &rh);
            if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) return T_MENU_ITEM + G.app_menu_top + i;
        }
        app_menu_box(vis, &bx, &by, &bw, &bh);
        if (x >= bx && x < bx + bw && y >= by && y < by + bh) return -1000;
        if (y >= L_HDR_H) return T_MENU_DISMISS;
        return -1000;
    } else if ((G.screen == SCR_SETTINGS || G.screen == SCR_GRID) && G.confirm) {
        g80_button b[2];
        dlg_buttons(b);
        if (g80_button_hit(&b[0], x, y)) return T_DLG_OFF;
        if (g80_button_hit(&b[1], x, y)) return T_DLG_CAN;
    } else if (G.screen == SCR_GRID) {
        n = ui_tile_count();
        page = G.focus / PER_PAGE;
        for (i = page * PER_PAGE; i < n && i < (page + 1) * PER_PAGE; i++) {
            double tx, ty;
            tile_rect(i, &tx, &ty);
            if (x >= tx && x < tx + TILE_W && y >= ty && y < ty + TILE_H) return T_TILE + i;
        }
    } else if (G.screen == SCR_SETTINGS || G.screen == SCR_INFO) {
        for (i = G.set_scroll; i < nrows && i < G.set_scroll + ROWS_VIS; i++) {
            int ry = ROWS_Y + (i - G.set_scroll) * ROW_P;
            if (x >= ROW_X && x < ROW_X + ROW_W && y >= ry && y < ry + ROW_H) return T_ROW + i;
        }
    }
    return -1000;
}

static void activate(int t)
{
    keyev back;
    memset(&back, 0, sizeof back);
    back.key = G80_KEY_BACK;
    back.status = G80_PRESS;
    if (t == T_BACKBTN) {
        trace("tap back");
        if (G.app.active && G.screen == SCR_APP) {   /* not a parked app */
            host_key(&back);
            /* a tap is a whole key: press + release, as the hard key sends */
            back.status = G80_RELEASE;
            if (G.app.active && G.screen == SCR_APP) host_key(&back);
        } else ui_key(&back);
    } else if (G.menu_edit) {
        if (t == T_ADJ_MINUS) adj_step(-1);
        else if (t == T_ADJ_PLUS) adj_step(1);
        else if (t == T_ADJ_OK) adj_close("ok");
        else if (t == T_MENU_DISMISS) adj_close("tap outside");
    } else if (t >= T_MENU_ITEM) {
        if (G.screen == SCR_MENU) open_menu_activate(t - T_MENU_ITEM);
        else app_menu_activate(t - T_MENU_ITEM);
    } else if (t == T_MENU_DISMISS) {
        if (G.screen == SCR_SWITCH) switch_back("tap outside");
        else if (G.screen == SCR_MENU) host_menu_back("tap outside");
        else app_menu_close();
    } else if (t >= T_SWITCH) {
        if (G.screen == SCR_SWITCH && t - T_SWITCH < G.napps) switch_pick(t - T_SWITCH);
    } else if (t >= T_DLG_OFF) {
        confirm_choose(t == T_DLG_OFF ? 0 : 1);
    } else if (t >= T_ROW) {
        G.set_focus = t - T_ROW;
        settings_push();
    } else if (t >= T_TILE && G.screen == SCR_GRID) {
        move_focus(t - T_TILE);
        open_tile(t - T_TILE);
    }
}

void ui_pointer_drop(void)
{
    G.ptr_down = 0;
    dragging = 0;
    ptr_pressed = -1000;
}

void ui_pointer(int kind, int x, int y)
{
    int t;
    if (G.popup) { popup_pointer(kind, x, y); return; }
    t = hit(x, y);
    if (G.screen == SCR_APP && t != T_BACKBTN && kind == WEV_DOWN) { ptr_pressed = -1000; return; }
    if (kind == WEV_DOWN) {
        drag_y = G.menu_edit || t == T_MENU_DISMISS || t == T_BACKBTN || menu_rows() <= MENU_VIS ? -1 : y;
        drag_top = G.app_menu_top;
        dragging = 0;
        G.ptr_target = t;
        G.ptr_down = 1;
        ptr_pressed = t;
        if (t == T_ADJ_BAR) adj_at(x);
        request_redraw();
    } else if (kind == WEV_MOVE) {
        if (G.menu_edit && G.ptr_down && G.ptr_target == T_ADJ_BAR) { adj_at(x); return; }
        if (G.ptr_down && drag_y >= 0 && menu_rows() > MENU_VIS) menu_drag(y);
        if (dragging) return;
        if (G.ptr_down && t != ptr_pressed) { ptr_pressed = t == G.ptr_target ? t : -1000; request_redraw(); }
    } else if (kind == WEV_UP) {
        int was = G.ptr_down ? G.ptr_target : -1000;
        G.ptr_down = 0;
        dragging = 0;
        ptr_pressed = -1000;
        request_redraw();
        if (was != -1000 && t == was) activate(t);
    }
}
