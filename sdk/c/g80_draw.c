/* g80_draw.c — drawing helpers (spec 20 §7): fonts (FreeType + cairo-ft, cairo 1.10 API only), text,
 * word-wrapped text boxes, buttons, focus ring, background, toast panel, PNG loading.
 * Usable without a g80_app (the launcher uses these with its own loop). Not thread-safe (process-wide
 * font cache), like the rest of the SDK. */
#include "g80app.h"

#include <cairo/cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- fonts */
static FT_Library         g_ft;
static int                g_ft_state;       /* 0 untried, 1 ok, -1 failed */
static cairo_font_face_t *g_face[2];        /* HDR, HDB (or toy fallback) */
static int                g_face_tried[2];

/* Load (once) the font face for f; never NULL. */
static cairo_font_face_t *face_for(g80_font f)
{
    int i = (f == G80_FONT_BOLD) ? 1 : 0;
    if (g_face[i]) return g_face[i];
    if (!g_face_tried[i]) {
        g_face_tried[i] = 1;
        const char *dir = getenv("G80_FONT_DIR");
        if (!dir || !*dir) dir = "/usr/share/fonts";
        char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, i ? "HDB.ttf" : "HDR.ttf");
        if (g_ft_state == 0) g_ft_state = (FT_Init_FreeType(&g_ft) == 0) ? 1 : -1;
        FT_Face ftf = NULL;
        if (g_ft_state == 1 && FT_New_Face(g_ft, path, 0, &ftf) == 0) {
            cairo_font_face_t *cf = cairo_ft_font_face_create_for_ft_face(ftf, 0);
            if (cairo_font_face_status(cf) == CAIRO_STATUS_SUCCESS) {
                g_face[i] = cf;   /* the FT_Face lives for the whole process, as cairo requires */
                return cf;
            }
            cairo_font_face_destroy(cf);
            FT_Done_Face(ftf);
        }
        g80_log("font: cannot load %s, falling back to 'sans'", path);
    }
    g_face[i] = cairo_toy_font_face_create("sans", CAIRO_FONT_SLANT_NORMAL,
                                           i ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    return g_face[i];
}

/* Set the cairo font face (HDR/HDB) and size in px. */
void g80_font_use(cairo_t *cr, g80_font f, double px)
{
    cairo_set_font_face(cr, face_for(f));
    cairo_set_font_size(cr, px > 0 ? px : 1);
}

/* Set the source colour from 0xRRGGBBAA. */
void g80_set_color(cairo_t *cr, uint32_t rgba)
{
    cairo_set_source_rgba(cr, ((rgba >> 24) & 255) / 255.0, ((rgba >> 16) & 255) / 255.0,
                          ((rgba >> 8) & 255) / 255.0, (rgba & 255) / 255.0);
}

/* Factory-like vertical gradient over 0,0-w,h. */
void g80_fill_background(cairo_t *cr, double w, double h)
{
    cairo_save(cr);
    cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
    cairo_pattern_add_color_stop_rgb(p, 0, 0x06 / 255.0, 0x10 / 255.0, 0x1a / 255.0);
    cairo_pattern_add_color_stop_rgb(p, 1, 0x0d / 255.0, 0x22 / 255.0, 0x36 / 255.0);
    cairo_set_source(cr, p);
    cairo_rectangle(cr, 0, 0, w, h);
    cairo_fill(cr);
    cairo_pattern_destroy(p);
    cairo_restore(cr);
}

/* Rounded-rectangle path (no fill/stroke); r is clamped to half the smaller side. */
void g80_round_rect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    double m = (w < h ? w : h) / 2;
    if (r > m) r = m;
    if (r < 0) r = 0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -1.5707963267948966, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, 1.5707963267948966);
    cairo_arc(cr, x + r, y + h - r, r, 1.5707963267948966, 3.141592653589793);
    cairo_arc(cr, x + r, y + r, r, 3.141592653589793, 4.71238898038469);
    cairo_close_path(cr);
}

/* Advance width of one line of text at px. */
double g80_text_width(cairo_t *cr, g80_font f, double px, const char *utf8)
{
    if (!utf8 || !*utf8) return 0;
    cairo_save(cr);
    g80_font_use(cr, f, px);
    cairo_text_extents_t te;
    cairo_text_extents(cr, utf8, &te);
    cairo_restore(cr);
    return te.x_advance;
}

/* One line, baseline at y; returns the advance width. */
double g80_text(cairo_t *cr, g80_font f, double px, double x, double y, uint32_t rgba, const char *utf8)
{
    if (!utf8 || !*utf8) return 0;
    cairo_save(cr);
    g80_font_use(cr, f, px);
    cairo_text_extents_t te;
    cairo_text_extents(cr, utf8, &te);
    g80_set_color(cr, rgba);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, utf8);
    cairo_restore(cr);
    return te.x_advance;
}

/* ---------------------------------------------------------------- word wrap */
typedef struct { size_t off, len; } span;
typedef struct { span *v; size_t n, cap; } spans;

static int spans_push(spans *s, size_t off, size_t len)
{
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 16;
        span *nv = realloc(s->v, nc * sizeof *nv);
        if (!nv) return -1;
        s->v = nv;
        s->cap = nc;
    }
    s->v[s->n].off = off;
    s->v[s->n].len = len;
    s->n++;
    return 0;
}

/* Byte length of the UTF-8 sequence starting at s (1 for stray bytes). */
static size_t u8len(const char *s)
{
    unsigned char c = (unsigned char)*s;
    size_t n = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) return 1;
    return n;
}

/* Width of text[off, off+len) with the current font (scratch must hold len+1 bytes). */
static double span_w(cairo_t *cr, const char *text, size_t off, size_t len, char *scratch)
{
    if (len == 0) return 0;
    memcpy(scratch, text + off, len);
    scratch[len] = 0;
    cairo_text_extents_t te;
    cairo_text_extents(cr, scratch, &te);
    return te.x_advance;
}

/* Wrap text into lines no wider than w (current font). Spaces at a break are dropped; '\n' breaks;
 * a word wider than w is split between characters (at least one character per line). */
static int wrap(cairo_t *cr, const char *t, double w, spans *out, char *scratch)
{
    size_t n = strlen(t), i = 0;
    out->n = 0;
    while (i <= n) {
        size_t pe = i;   /* paragraph [i, pe) */
        while (pe < n && t[pe] != '\n') pe++;
        size_t ls = i;   /* current line start */
        while (ls < pe && t[ls] == ' ') ls++;
        size_t le = ls;  /* current line end (exclusive), after the last word */
        if (ls == pe) { if (spans_push(out, ls, 0) < 0) return -1; }
        while (le < pe || ls < pe) {
            size_t ws = le;
            while (ws < pe && t[ws] == ' ') ws++;
            if (ws >= pe) { if (spans_push(out, ls, le - ls) < 0) return -1; break; }
            size_t we = ws;
            while (we < pe && t[we] != ' ') we++;
            if (span_w(cr, t, ls, we - ls, scratch) <= w) { le = we; continue; }
            if (le > ls) {                    /* line has words: break before this one */
                if (spans_push(out, ls, le - ls) < 0) return -1;
                ls = le = ws;
                continue;
            }
            /* a single word wider than w: cut by characters */
            size_t c = ls, last = ls;
            while (c < we) {
                size_t nx = c + u8len(t + c);
                if (nx > we) nx = we;
                if (span_w(cr, t, ls, nx - ls, scratch) > w && last > ls) break;
                last = c = nx;
            }
            if (spans_push(out, ls, last - ls) < 0) return -1;
            ls = le = last;
            if (ls >= pe) break;
        }
        i = pe + 1;
    }
    return 0;
}

/* Word-wrapped text in the box (x,y,w,h), vertically centred, shrinking from px in 2 px steps down to
 * min_px until it fits; at min_px extra lines are dropped and the last shown line ends with an ellipsis.
 * '\n' forces a break. Lines are 1.25 x size apart. Returns the size used. */
double g80_text_box(cairo_t *cr, g80_font f, double px, double min_px, double x, double y, double w,
                    double h, g80_align align, uint32_t rgba, const char *utf8)
{
    if (!utf8 || !*utf8 || w <= 0 || h <= 0) return px;
    if (min_px <= 0) min_px = 1;
    if (min_px > px) min_px = px;
    size_t n = strlen(utf8);
    char *scratch = malloc(n + 8);
    if (!scratch) return px;
    spans ls = {0};
    cairo_save(cr);
    double size = px;
    size_t shown = 0;
    for (;;) {
        g80_font_use(cr, f, size);
        if (wrap(cr, utf8, w, &ls, scratch) < 0) { shown = 0; break; }
        double lh = size * 1.25;
        shown = ls.n;
        if (ls.n * lh <= h + 0.01) break;
        if (size - 2 >= min_px) { size -= 2; continue; }
        if (size > min_px) { size = min_px; continue; }
        shown = (size_t)((h + 0.01) / lh);
        if (shown < 1) shown = 1;
        break;
    }
    double lh = size * 1.25;
    cairo_font_extents_t fe;
    cairo_font_extents(cr, &fe);
    double top = y + (h - (double)shown * lh) / 2;
    double base_off = (lh - (fe.ascent + fe.descent)) / 2 + fe.ascent;
    g80_set_color(cr, rgba);
    char *line = malloc(n + 8);
    for (size_t i = 0; line && i < shown; i++) {
        size_t len = ls.v[i].len;
        memcpy(line, utf8 + ls.v[i].off, len);
        line[len] = 0;
        if (i + 1 == shown && shown < ls.n) {   /* ellipsis on the last visible line */
            for (;;) {
                while (len > 0 && line[len - 1] == ' ') len--;
                memcpy(line + len, "\xE2\x80\xA6", 4);
                cairo_text_extents_t te;
                cairo_text_extents(cr, line, &te);
                if (te.x_advance <= w || len == 0) break;
                do { len--; } while (len > 0 && ((unsigned char)line[len] & 0xC0) == 0x80);
            }
            len = strlen(line);
        }
        cairo_text_extents_t te;
        cairo_text_extents(cr, line, &te);
        double lx = x;
        if (align == G80_ALIGN_CENTER) lx = x + (w - te.x_advance) / 2;
        else if (align == G80_ALIGN_RIGHT) lx = x + w - te.x_advance;
        cairo_move_to(cr, lx, top + (double)i * lh + base_off);
        cairo_show_text(cr, line);
    }
    free(line);
    cairo_restore(cr);
    free(ls.v);
    free(scratch);
    return size;
}

/* ---------------------------------------------------------------- buttons, focus, toast */

/* Jog-focus ring around a rounded rect: two wide translucent strokes (glow) under a 3 px stroke. */
void g80_focus_ring(cairo_t *cr, double x, double y, double w, double h, double r)
{
    static const struct { double width, alpha; } pass[3] = { { 15, 0.15 }, { 9, 0.35 }, { 3, 1.0 } };
    cairo_save(cr);
    for (int i = 0; i < 3; i++) {
        g80_round_rect(cr, x, y, w, h, r);
        cairo_set_source_rgba(cr, 0x3f / 255.0, 0xa9 / 255.0, 0xf5 / 255.0, pass[i].alpha);
        cairo_set_line_width(cr, pass[i].width);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

/* A button: panel (fill or G80_COL_PANEL; pressed G80_COL_PRESSED), radius 14, label HDR centred and
 * fitted (wraps to two lines / shrinks to 60 % if needed), 40 % alpha when disabled, focus ring. */
void g80_button_draw(cairo_t *cr, const g80_button *b, double font_px)
{
    if (!b) return;
    if (font_px <= 0) font_px = 30;
    cairo_save(cr);
    if (b->disabled) cairo_push_group(cr);
    g80_round_rect(cr, b->x, b->y, b->w, b->h, 14);
    g80_set_color(cr, b->pressed ? G80_COL_PRESSED : (b->fill ? b->fill : G80_COL_PANEL));
    cairo_fill(cr);
    if (b->label && *b->label) {
        double pad = b->w > 48 ? 12 : 2;
        double minpx = font_px * 0.6 < 12 ? 12 : font_px * 0.6;
        g80_text_box(cr, G80_FONT_REGULAR, font_px, minpx, b->x + pad, b->y + 4, b->w - 2 * pad, b->h - 8,
                     G80_ALIGN_CENTER, G80_COL_TEXT, b->label);
    }
    if (b->disabled) {
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, 0.4);
    }
    if (b->focused && !b->disabled) g80_focus_ring(cr, b->x, b->y, b->w, b->h, 14);
    cairo_restore(cr);
}

/* 1 if (x,y) is inside b and b is not disabled. */
int g80_button_hit(const g80_button *b, int x, int y)
{
    if (!b || b->disabled) return 0;
    return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

/* SDK addition: paint a toast panel (bottom centre of a w x h area, max 900 px wide, 30 px text, up to
 * two lines) with overall opacity alpha (0..1). g80_run uses it for g80_toast; the launcher may too. */
void g80_toast_paint(cairo_t *cr, double w, double h, const char *utf8, double alpha)
{
    if (!utf8 || !*utf8 || alpha <= 0) return;
    if (alpha > 1) alpha = 1;
    double tw = g80_text_width(cr, G80_FONT_REGULAR, 30, utf8);
    double pw = tw + 64;
    double maxw = w - 40 < 900 ? w - 40 : 900;
    int two = 0;
    if (pw > maxw) { pw = maxw; two = 1; }
    double ph = two ? 116 : 76;
    double px = (w - pw) / 2, py = h - ph - 32;
    cairo_save(cr);
    cairo_push_group(cr);
    g80_round_rect(cr, px, py, pw, ph, 18);
    cairo_set_source_rgba(cr, 0x0a / 255.0, 0x18 / 255.0, 0x26 / 255.0, 0.94);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x3fa9f5ff);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
    g80_text_box(cr, G80_FONT_REGULAR, 30, 22, px + 24, py + 6, pw - 48, ph - 12, G80_ALIGN_CENTER,
                 G80_COL_TEXT, utf8);
    cairo_pop_group_to_source(cr);
    cairo_paint_with_alpha(cr, alpha);
    cairo_restore(cr);
}

/* PNG from disk (NULL on any error; the caller destroys the surface). */
cairo_surface_t *g80_png_load(const char *path)
{
    if (!path) return NULL;
    cairo_surface_t *s = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        g80_log("png: cannot load %s: %s", path, cairo_status_to_string(cairo_surface_status(s)));
        cairo_surface_destroy(s);
        return NULL;
    }
    return s;
}
