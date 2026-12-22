/* win_x11.c — Xlib backend (target only; the host build gets a stub that returns NULL).
 *
 * Shell mode: the launcher window is a CHILD of the shell's toplevel (G80_SHELL_WID) at (0,0) 1280x720 with
 * the parent's depth/visual/colormap; it selects Exposure|ButtonPress|ButtonRelease|ButtonMotion|
 * StructureNotify and is mapped once (the shell maps/unmaps the toplevel on FG/BG; we never touch it).
 * Standalone mode: own 1280x720 toplevel at 0,0 with KeyPress for the dev keyboard mapping.
 * App windows: children of the launcher window, NO input selected (the app selects ButtonPress itself).
 * Drawing: back-buffer Pixmap + cairo_xlib_surface, then XCopyArea + XFlush (never XSync: no blocking). The one XSync
 * is in x_child_create: an app's window must exist before the app starts. */
#include "launcher.h"
#include "g80app.h"

#ifdef G80_TARGET
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <cairo/cairo-xlib.h>

typedef struct x_win {
    win base;
    Display *dpy;
    Window win, parent;
    int standalone;
    int depth;
    Visual *visual;
    Colormap cmap;
    unsigned long bg_pixel;
    Pixmap back;
    cairo_surface_t *surf;
    GC gc;
} x_win;

/* x_error: non-fatal protocol errors (BadWindow for a vanished app window etc.): log, continue. */
static int x_error(Display *d, XErrorEvent *e)
{
    (void)d;
    g80_log("X error code %d request %d resource 0x%lx", e->error_code, e->request_code, e->resourceid);
    return 0;
}

/* x_io_error: the X connection is gone; Xlib would exit() after this returns. Kill our apps, leave. The
 * shell restarts the launcher. */
static int x_io_error(Display *d)
{
    (void)d;
    g80_log("X connection lost: exit 1");
    host_kill_all();
    _exit(1);
    return 0;
}

/* pixel_of: 0xRRGGBB for a TrueColor visual (shifts from the masks); 0 for anything else. */
static unsigned long pixel_of(Visual *v, unsigned rgb)
{
    unsigned long masks[3], out = 0;
    unsigned comp[3];
    int i;
    masks[0] = v->red_mask; masks[1] = v->green_mask; masks[2] = v->blue_mask;
    comp[0] = (rgb >> 16) & 0xff; comp[1] = (rgb >> 8) & 0xff; comp[2] = rgb & 0xff;
    for (i = 0; i < 3; i++) {
        unsigned long m = masks[i];
        int shift = 0, bits = 0;
        if (!m) return 0;
        while (!(m & 1)) { m >>= 1; shift++; }
        while (m & 1) { m >>= 1; bits++; }
        out |= ((unsigned long)(bits >= 8 ? comp[i] << (bits - 8) : comp[i] >> (8 - bits))) << shift;
    }
    return out;
}

static int x_fd(win *w) { return ConnectionNumber(((x_win *)w)->dpy); }

static int key_from_sym(KeySym ks, wev *e)
{
    const char *k = NULL;
    e->n = 0;
    switch (ks) {
    case XK_Left: k = "left"; break;
    case XK_Right: k = "right"; break;
    case XK_Up: k = "up"; break;
    case XK_Down: k = "down"; break;
    case XK_Return: case XK_KP_Enter: k = "push"; break;
    case XK_BackSpace: case XK_Escape: k = "back"; break;
    case XK_Prior: k = "jog"; e->n = -1; break;
    case XK_Next: k = "jog"; e->n = 1; break;
    case XK_m: k = "menu"; break;
    default: return 0;
    }
    strcpy(e->key, k);
    return 1;
}

static int x_next(win *w, wev *e)
{
    x_win *x = (x_win *)w;
    XEvent ev;
    while (XPending(x->dpy) > 0) {
        XNextEvent(x->dpy, &ev);
        memset(e, 0, sizeof *e);
        if (ev.xany.window != x->win) continue;   /* only our window selects input */
        switch (ev.type) {
        case Expose:
            if (ev.xexpose.count == 0) { e->kind = WEV_EXPOSE; return 1; }
            break;
        case ButtonPress:
            if (ev.xbutton.button == Button1) { e->kind = WEV_DOWN; e->x = ev.xbutton.x; e->y = ev.xbutton.y; return 1; }
            if (ev.xbutton.button == Button4 || ev.xbutton.button == Button5) {
                e->kind = WEV_KEY; strcpy(e->key, "jog"); e->n = ev.xbutton.button == Button4 ? -1 : 1; return 1;
            }
            break;
        case ButtonRelease:
            if (ev.xbutton.button == Button1) { e->kind = WEV_UP; e->x = ev.xbutton.x; e->y = ev.xbutton.y; return 1; }
            break;
        case MotionNotify:
            e->kind = WEV_MOVE; e->x = ev.xmotion.x; e->y = ev.xmotion.y; return 1;
        case KeyPress:
            if (x->standalone && key_from_sym(XLookupKeysym(&ev.xkey, 0), e)) { e->kind = WEV_KEY; return 1; }
            break;
        case MapNotify:
            if (x->standalone) XSetInputFocus(x->dpy, x->win, RevertToParent, CurrentTime);
            e->kind = WEV_EXPOSE;
            return 1;
        case DestroyNotify:
            e->kind = WEV_DEAD;   /* our window was destroyed (the shell's toplevel went away) */
            return 1;
        default:
            break;
        }
    }
    return 0;
}

static cairo_t *x_begin(win *w) { return cairo_create(((x_win *)w)->surf); }

static void x_end(win *w, cairo_t *cr)
{
    x_win *x = (x_win *)w;
    cairo_destroy(cr);
    cairo_surface_flush(x->surf);
    XCopyArea(x->dpy, x->back, x->win, x->gc, 0, 0, L_W, L_H, 0, 0);
    XFlush(x->dpy);
}

static unsigned long x_child_create(win *w, int cx, int cy, int cw, int ch)
{
    x_win *x = (x_win *)w;
    XSetWindowAttributes swa;
    Window c;
    memset(&swa, 0, sizeof swa);
    swa.background_pixel = x->bg_pixel;
    swa.border_pixel = 0;
    swa.colormap = x->cmap;
    c = XCreateWindow(x->dpy, x->win, cx, cy, (unsigned)cw, (unsigned)ch, 0, x->depth, InputOutput, x->visual,
                      CWBackPixel | CWBorderPixel | CWColormap, &swa);
    /* no XSelectInput here: the app is the only client that selects ButtonPress on it */
    /* XSync, not XFlush: the app looks the window up over its own connection, and on a busy unit the server may serve
     * that first ("no such window", the app exits 1 and the driver sees "<app> stopped"; 2026-12-22) */
    XSync(x->dpy, False);
    return (unsigned long)c;
}

static void x_child_map(win *w, unsigned long id) { x_win *x = (x_win *)w; XMapWindow(x->dpy, (Window)id); XFlush(x->dpy); }
static void x_child_unmap(win *w, unsigned long id) { x_win *x = (x_win *)w; XUnmapWindow(x->dpy, (Window)id); XFlush(x->dpy); }
static void x_child_destroy(win *w, unsigned long id) { x_win *x = (x_win *)w; XDestroyWindow(x->dpy, (Window)id); XFlush(x->dpy); }
static int x_png(win *w, const char *path) { (void)w; (void)path; return -1; }

static void x_close(win *w)
{
    x_win *x = (x_win *)w;
    cairo_surface_destroy(x->surf);
    XFreePixmap(x->dpy, x->back);
    XFreeGC(x->dpy, x->gc);
    XDestroyWindow(x->dpy, x->win);
    XCloseDisplay(x->dpy);
    free(x);
}

static const win_ops x_ops = { x_fd, x_next, x_begin, x_end, x_child_create, x_child_map, x_child_unmap,
                               x_child_destroy, x_png, x_close };

win *win_x11_open(unsigned long parent)
{
    x_win *x = calloc(1, sizeof *x);
    XWindowAttributes pa;
    XSetWindowAttributes swa;
    long mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | ButtonMotionMask | StructureNotifyMask;
    if (!x) return NULL;
    XSetErrorHandler(x_error);
    XSetIOErrorHandler(x_io_error);
    x->dpy = XOpenDisplay(NULL);
    if (!x->dpy) x->dpy = XOpenDisplay(":0");
    if (!x->dpy) { g80_log("XOpenDisplay failed"); free(x); return NULL; }
    x->standalone = parent == 0;
    x->parent = parent ? (Window)parent : DefaultRootWindow(x->dpy);
    memset(&pa, 0, sizeof pa);
    if (!XGetWindowAttributes(x->dpy, x->parent, &pa)) {
        g80_log("parent window 0x%lx not usable", parent);
        XCloseDisplay(x->dpy);
        free(x);
        return NULL;
    }
    if (x->standalone) {
        x->depth = DefaultDepth(x->dpy, DefaultScreen(x->dpy));
        x->visual = DefaultVisual(x->dpy, DefaultScreen(x->dpy));
        x->cmap = DefaultColormap(x->dpy, DefaultScreen(x->dpy));
        mask |= KeyPressMask;
    } else {
        x->depth = pa.depth;
        x->visual = pa.visual;
        x->cmap = pa.colormap;
    }
    x->bg_pixel = pixel_of(x->visual, 0x06101a);
    memset(&swa, 0, sizeof swa);
    swa.background_pixel = x->bg_pixel;
    swa.border_pixel = 0;
    swa.colormap = x->cmap;
    x->win = XCreateWindow(x->dpy, x->parent, 0, 0, L_W, L_H, 0, x->depth, InputOutput, x->visual,
                           CWBackPixel | CWBorderPixel | CWColormap, &swa);
    if (!x->win) { XCloseDisplay(x->dpy); free(x); return NULL; }
    XSelectInput(x->dpy, x->win, mask);
    if (x->standalone) {
        XClassHint *ch = XAllocClassHint();
        XStoreName(x->dpy, x->win, "g80launcher");
        if (ch) { ch->res_name = (char *)"g80launcher"; ch->res_class = (char *)"g80launcher"; XSetClassHint(x->dpy, x->win, ch); XFree(ch); }
    }
    x->back = XCreatePixmap(x->dpy, x->win, L_W, L_H, (unsigned)x->depth);
    x->gc = XCreateGC(x->dpy, x->win, 0, NULL);
    x->surf = cairo_xlib_surface_create(x->dpy, x->back, x->visual, L_W, L_H);
    if (cairo_surface_status(x->surf) != CAIRO_STATUS_SUCCESS) {
        g80_log("cairo_xlib_surface_create failed");
        XCloseDisplay(x->dpy);
        free(x);
        return NULL;
    }
    if (x->standalone) XMapRaised(x->dpy, x->win);   /* our own toplevel (dev mode only) */
    else XMapWindow(x->dpy, x->win);                 /* a child: visible whenever the shell maps its toplevel */
    XFlush(x->dpy);
    x->base.ops = &x_ops;
    g80_log("window 0x%lx (parent 0x%lx, depth %d, %s)", (unsigned long)x->win, (unsigned long)x->parent, x->depth,
            x->standalone ? "standalone" : "shell");
    return &x->base;
}

#else  /* host build: no Xlib */
win *win_x11_open(unsigned long parent)
{
    (void)parent;
    return NULL;
}
#endif
