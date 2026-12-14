/* win_headless.c — image-surface backend for host tests (spec 30 §2 headless mode). No input source of its
 * own (the script in launcher.c injects input); child windows are fake ids with a mapped flag. */
#include <stdlib.h>
#include <string.h>

#include "launcher.h"

#define HL_MAX_CHILD 16

typedef struct hl_win {
    win base;
    cairo_surface_t *surf;
    struct { unsigned long id; int used, mapped; } child[HL_MAX_CHILD];
    unsigned long next_id;
} hl_win;

static int hl_fd(win *w) { (void)w; return -1; }
static int hl_next(win *w, wev *e) { (void)w; (void)e; return 0; }

static cairo_t *hl_begin(win *w)
{
    hl_win *h = (hl_win *)w;
    return cairo_create(h->surf);
}

static void hl_end(win *w, cairo_t *cr)
{
    (void)w;
    cairo_destroy(cr);
}

static unsigned long hl_child_create(win *w, int x, int y, int cw, int ch)
{
    hl_win *h = (hl_win *)w;
    int i;
    (void)x; (void)y; (void)cw; (void)ch;
    for (i = 0; i < HL_MAX_CHILD; i++) {
        if (!h->child[i].used) {
            h->child[i].used = 1;
            h->child[i].mapped = 0;
            h->child[i].id = h->next_id++;
            return h->child[i].id;
        }
    }
    return 0;
}

static void hl_set_mapped(win *w, unsigned long id, int m, int destroy)
{
    hl_win *h = (hl_win *)w;
    int i;
    for (i = 0; i < HL_MAX_CHILD; i++) {
        if (h->child[i].used && h->child[i].id == id) {
            h->child[i].mapped = m;
            if (destroy) h->child[i].used = 0;
        }
    }
}

static void hl_map(win *w, unsigned long id) { hl_set_mapped(w, id, 1, 0); }
static void hl_unmap(win *w, unsigned long id) { hl_set_mapped(w, id, 0, 0); }
static void hl_destroy(win *w, unsigned long id) { hl_set_mapped(w, id, 0, 1); }

static int hl_png(win *w, const char *path)
{
    hl_win *h = (hl_win *)w;
    cairo_surface_flush(h->surf);
    return cairo_surface_write_to_png(h->surf, path) == CAIRO_STATUS_SUCCESS ? 0 : -1;
}

static void hl_close(win *w)
{
    hl_win *h = (hl_win *)w;
    cairo_surface_destroy(h->surf);
    free(h);
}

static const win_ops hl_ops = { hl_fd, hl_next, hl_begin, hl_end, hl_child_create, hl_map, hl_unmap,
                                hl_destroy, hl_png, hl_close };

win *win_headless_open(void)
{
    hl_win *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    h->base.ops = &hl_ops;
    h->next_id = 0x1000;
    h->surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, L_W, L_H);
    if (cairo_surface_status(h->surf) != CAIRO_STATUS_SUCCESS) { free(h); return NULL; }
    return &h->base;
}

int win_headless_child_mapped(win *w, unsigned long *id)
{
    hl_win *h = (hl_win *)w;
    int i;
    if (!w || w->ops != &hl_ops) return 0;
    for (i = 0; i < HL_MAX_CHILD; i++)
        if (h->child[i].used && h->child[i].mapped) { *id = h->child[i].id; return 1; }
    return 0;
}
