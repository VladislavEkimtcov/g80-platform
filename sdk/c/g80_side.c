/* g80_side.c — the side menu (spec 20 §7.1): a panel at the right edge, one row per item, over the dimmed screen.
 * Surround's menu, as the factory's sound sources have it, for every app and the launcher's app menu.
 * Like g80_draw.c it needs no g80_app; the caller owns the state and does what a picked row says. */
#include "g80app.h"

#include <string.h>

static const g80_side_style DEFAULT = { 0x12161cffu, 0x2b3037ffu, 0x3f8ff0ffu, 0x3f8ff0ffu, 0x1b5fc4ffu };

static int visible(const g80_side *s, double h)
{
    int v = (int)(h / G80_SIDE_ROW);
    return v < s->n ? v : s->n;
}

static void scroll_to(g80_side *s, double h, int top)
{
    int max = s->n - visible(s, h);
    s->top = top > max ? max : top;
    if (s->top < 0) s->top = 0;
}

void g80_side_open(g80_side *s, int n)
{
    const g80_side_style *st = s->style;
    memset(s, 0, sizeof *s);
    s->style = st;
    s->n = n;
    s->pressed = -1;
}

void g80_side_move(g80_side *s, double h, int d)
{
    int v = visible(s, h);
    s->sel += d;
    if (s->sel > s->n - 1) s->sel = s->n - 1;
    if (s->sel < 0) s->sel = 0;
    if (s->sel < s->top) s->top = s->sel;
    else if (s->sel >= s->top + v) s->top = s->sel - v + 1;
    scroll_to(s, h, s->top);
}

int g80_side_hit(const g80_side *s, double y, double h, int px, int py)
{
    int i;
    if (px < G80_SIDE_X || px >= G80_APP_W || py < y || py >= y + h) return G80_SIDE_BESIDE;
    i = (int)((py - y) / G80_SIDE_ROW);
    return i < visible(s, h) ? s->top + i : G80_SIDE_EMPTY;
}

int g80_side_drag(g80_side *s, double y, double h, g80_ptr kind, int px, int py)
{
    int v = visible(s, h), hit = g80_side_hit(s, y, h, px, py), was = s->pressed, top = s->top, d;
    if (kind == G80_PTR_DOWN) {
        s->down = hit >= 0; s->dragged = 0; s->down_y = py; s->down_top = s->top;
        s->pressed = hit >= 0 ? hit : -1;
    } else if (kind == G80_PTR_UP) {
        s->down = 0;
        s->pressed = -1;
    } else if (s->down) {
        d = py - s->down_y;
        if (s->n > v && (d >= G80_SIDE_DRAG || d <= -G80_SIDE_DRAG)) s->dragged = 1;
        if (s->dragged) {
            scroll_to(s, h, s->down_top - (d + (d < 0 ? -G80_SIDE_ROW : G80_SIDE_ROW) / 2) / G80_SIDE_ROW);
            if (s->sel < s->top) s->sel = s->top;           /* the dial goes on from what is on the screen */
            if (s->sel >= s->top + v) s->sel = s->top + v - 1;
        }
        s->pressed = !s->dragged && hit >= 0 ? hit : -1;
    }
    return was != s->pressed || top != s->top;
}

static void rect(cairo_t *cr, double x, double y, double w, double h, uint32_t col)
{
    g80_set_color(cr, col);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

/* One line, no wider than maxw: smaller, down to 22 px, then cut. Returns its width; right: x is its right end. */
static double line(cairo_t *cr, g80_font f, double px, double x, double mid, double maxw, int right, uint32_t col, const char *t)
{
    double w = g80_text_width(cr, f, px, t);
    while (w > maxw && px > 22) { px -= 1; w = g80_text_width(cr, f, px, t); }
    if (w > maxw) w = maxw;
    if (right) x -= w;
    cairo_save(cr);
    cairo_rectangle(cr, x, mid - G80_SIDE_ROW / 2.0, w + 2, G80_SIDE_ROW);
    cairo_clip(cr);
    g80_text(cr, f, px, x, mid + px / 3, col, t);
    cairo_restore(cr);
    return w;
}

void g80_side_draw(cairo_t *cr, const g80_side *s, const g80_side_row *rows, double y, double h)
{
    const g80_side_style *st = s->style ? s->style : &DEFAULT;
    const double x = G80_SIDE_X, w = G80_SIDE_W, rx = x + w - 36;
    int v = visible(s, h), i;
    cairo_save(cr);
    rect(cr, 0, y, x, h, 0x000000a0u);
    rect(cr, x, y, w, h, st->panel);
    for (i = 0; i < v; i++) {
        int r = s->top + i, sel = r == s->sel;
        const g80_side_row *it = &rows[r];
        double ry = y + i * G80_SIDE_ROW, mid = ry + G80_SIDE_ROW / 2.0, used = 0;
        uint32_t dim = sel ? G80_COL_TEXT : 0x8794a1ffu;
        if (r == s->pressed) rect(cr, x, ry, w, G80_SIDE_ROW - 1, G80_COL_PRESSED);
        else if (sel) {
            cairo_pattern_t *g = cairo_pattern_create_linear(0, ry, 0, ry + G80_SIDE_ROW);
            cairo_pattern_add_color_stop_rgb(g, 0, (st->sel_top >> 24) / 255.0, (st->sel_top >> 16 & 255) / 255.0, (st->sel_top >> 8 & 255) / 255.0);
            cairo_pattern_add_color_stop_rgb(g, 1, (st->sel_bottom >> 24) / 255.0, (st->sel_bottom >> 16 & 255) / 255.0, (st->sel_bottom >> 8 & 255) / 255.0);
            cairo_set_source(cr, g);
            cairo_rectangle(cr, x, ry, w, G80_SIDE_ROW - 1);
            cairo_fill(cr);
            cairo_pattern_destroy(g);
        }
        rect(cr, x, ry + G80_SIDE_ROW - 1, w, 1, st->line);
        if (it->kind == G80_SIDE_CHECK) {
            used = 40;
            g80_round_rect(cr, rx - 40, mid - 20, 40, 40, 6);
            g80_set_color(cr, 0x0a0d11ffu);
            cairo_fill_preserve(cr);
            g80_set_color(cr, dim);
            cairo_set_line_width(cr, 3);
            cairo_stroke(cr);
            if (it->on) {
                g80_set_color(cr, sel ? G80_COL_TEXT : st->accent);
                cairo_set_line_width(cr, 7);
                cairo_move_to(cr, rx - 32, mid); cairo_line_to(cr, rx - 23, mid + 10); cairo_line_to(cr, rx - 7, mid - 12);
                cairo_stroke(cr);
            }
        } else if (it->value) {
            used = line(cr, G80_FONT_REGULAR, 32, rx, mid, 260, 1, sel ? G80_COL_TEXT : G80_COL_TEXT2, it->value);
        }
        line(cr, G80_FONT_BOLD, 36, x + 36, mid, w - 72 - (used > 0 ? used + 24 : 0), 0, G80_COL_TEXT, it->label);
    }
    rect(cr, x, y, 3, h, st->accent);
    if (s->n > v) {         /* how much there is, and where this is */
        double bh = v * G80_SIDE_ROW - 16, bx = x + w - 16;
        g80_round_rect(cr, bx, y + 8, 8, bh, 4);
        g80_set_color(cr, st->line);
        cairo_fill(cr);
        g80_round_rect(cr, bx, y + 8 + bh * s->top / s->n, 8, bh * v / s->n, 4);
        g80_set_color(cr, G80_COL_TEXT2);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}
