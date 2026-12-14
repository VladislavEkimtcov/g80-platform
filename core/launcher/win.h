/* win.h — the launcher's window/surface backend (spec 30 §1-§2).
 *
 * Two implementations behind one vtable:
 *   win_x11.c       Xlib (target only): child of the shell's toplevel (shell mode) or own toplevel
 *                   (standalone mode); hosted apps get X child windows of the launcher window.
 *   win_headless.c  image surface 1280x720, fake window ids, PNG output (host tests).
 */
#ifndef G80_WIN_H
#define G80_WIN_H

#include <cairo/cairo.h>

enum { WEV_NONE = 0, WEV_EXPOSE, WEV_DOWN, WEV_MOVE, WEV_UP, WEV_KEY, WEV_DEAD };

typedef struct wev {
    int kind;
    int x, y;            /* pointer, launcher-window coordinates */
    char key[16];        /* WEV_KEY: protocol key name ("left", "push", "jog", "back", ...) */
    int n;               /* WEV_KEY jog detents */
} wev;

typedef struct win win;
typedef struct win_ops {
    int  (*fd)(win *w);                                       /* fd to poll, -1 = none */
    int  (*next_event)(win *w, wev *e);                       /* non-blocking; 1 = got one */
    cairo_t *(*begin)(win *w);                                /* back buffer, 1280x720 */
    void (*end)(win *w, cairo_t *cr);                         /* present + flush */
    unsigned long (*child_create)(win *w, int x, int y, int cw, int ch);  /* unmapped; 0 = failed */
    void (*child_map)(win *w, unsigned long id);
    void (*child_unmap)(win *w, unsigned long id);
    void (*child_destroy)(win *w, unsigned long id);
    int  (*write_png)(win *w, const char *path);              /* headless only; 0 = ok */
    void (*close)(win *w);
} win_ops;

struct win { const win_ops *ops; };

/* X: parent = shell toplevel id (shell mode) or 0 (standalone: own mapped toplevel with keyboard).
 * NULL on failure (no display, bad parent) or in a host build without Xlib. */
win *win_x11_open(unsigned long parent);
/* Headless image backend. */
win *win_headless_open(void);
/* Headless only: is this fake child mapped (for the placeholder drawing)? */
int  win_headless_child_mapped(win *w, unsigned long *id);

#endif
