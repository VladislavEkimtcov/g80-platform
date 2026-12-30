/* g80emu libEGL.so.1 stand-in: EGL 1.4 for X11, implemented on GLX.
 *
 * The car has an Intel EMGD (PowerVR) GPU whose libEGL talks to hardware QEMU
 * does not have. The factory rootfs also ships Mesa 7.9.2 libGL + swrast_dri.so
 * (software OpenGL 2.1 over GLX), which works under the vesa X driver. This
 * library maps the EGL calls Qt 4.8 makes onto GLX 1.2, and the companion
 * libGLESv2.so.2 (gles2.c) maps GLES2 onto desktop GL.
 *
 * Emulator only (SHIMS.md R7). Never install this on the car.
 * Debug: G80GL_DEBUG=1 logs every call to stderr.
 */
#define _GNU_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLClientBuffer;

#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_ALLOC 0x3003
#define EGL_BAD_ATTRIBUTE 0x3004
#define EGL_BAD_CONFIG 0x3005
#define EGL_BAD_CONTEXT 0x3006
#define EGL_BAD_DISPLAY 0x3008
#define EGL_BAD_MATCH 0x3009
#define EGL_BAD_NATIVE_WINDOW 0x300B
#define EGL_BAD_PARAMETER 0x300C
#define EGL_BAD_SURFACE 0x300D

#define EGL_BUFFER_SIZE 0x3020
#define EGL_ALPHA_SIZE 0x3021
#define EGL_BLUE_SIZE 0x3022
#define EGL_GREEN_SIZE 0x3023
#define EGL_RED_SIZE 0x3024
#define EGL_DEPTH_SIZE 0x3025
#define EGL_STENCIL_SIZE 0x3026
#define EGL_CONFIG_CAVEAT 0x3027
#define EGL_CONFIG_ID 0x3028
#define EGL_MAX_PBUFFER_HEIGHT 0x302A
#define EGL_MAX_PBUFFER_PIXELS 0x302B
#define EGL_MAX_PBUFFER_WIDTH 0x302C
#define EGL_NATIVE_RENDERABLE 0x302D
#define EGL_NATIVE_VISUAL_ID 0x302E
#define EGL_NATIVE_VISUAL_TYPE 0x302F
#define EGL_SAMPLES 0x3031
#define EGL_SAMPLE_BUFFERS 0x3032
#define EGL_SURFACE_TYPE 0x3033
#define EGL_TRANSPARENT_TYPE 0x3034
#define EGL_NONE 0x3038
#define EGL_MAX_SWAP_INTERVAL 0x303C
#define EGL_COLOR_BUFFER_TYPE 0x303F
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_CONFORMANT 0x3042
#define EGL_VENDOR 0x3053
#define EGL_VERSION 0x3054
#define EGL_EXTENSIONS 0x3055
#define EGL_HEIGHT 0x3056
#define EGL_WIDTH 0x3057
#define EGL_DRAW 0x3059
#define EGL_BACK_BUFFER 0x3084
#define EGL_RENDER_BUFFER 0x3086
#define EGL_CLIENT_APIS 0x308D
#define EGL_RGB_BUFFER 0x308E
#define EGL_SWAP_BEHAVIOR 0x3093
#define EGL_BUFFER_DESTROYED 0x3095
#define EGL_CONTEXT_CLIENT_TYPE 0x3097
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_PBUFFER_BIT 1
#define EGL_PIXMAP_BIT 2
#define EGL_WINDOW_BIT 4
#define EGL_OPENGL_ES_BIT 1
#define EGL_OPENGL_ES2_BIT 4
#define EGL_DONT_CARE (-1)

enum { GLX_USE_GL = 1, GLX_RGBA = 4, GLX_DOUBLEBUFFER = 5, GLX_RED_SIZE = 8, GLX_GREEN_SIZE,
       GLX_BLUE_SIZE, GLX_ALPHA_SIZE, GLX_DEPTH_SIZE, GLX_STENCIL_SIZE };

typedef struct { XVisualInfo *vi; int id, r, g, b, a, depth, stencil, dbl; } Cfg;
typedef struct { Cfg *cfg; Drawable d; int kind; /* 0 window, 1 pixmap, 2 pbuffer */
                 Window own; Colormap cmap; int w, h; } Surf;
typedef struct Ctx { Cfg *cfg; void *glx; struct Ctx *share; int used; } Ctx;

static struct {
    Display *x; int own_x, inited, screen;
    Cfg *cfg; int ncfg;
} D;
static __thread EGLint t_err = EGL_SUCCESS;
static __thread Ctx *t_ctx;
static __thread Surf *t_draw, *t_read;
static int dbg;

static void *gl;
static int (*xQueryExtension)(Display *, int *, int *);
static int (*xGetConfig)(Display *, XVisualInfo *, int, int *);
static void *(*xCreateContext)(Display *, XVisualInfo *, void *, int);
static void (*xDestroyContext)(Display *, void *);
static int (*xMakeCurrent)(Display *, Drawable, void *);
static void (*xSwapBuffers)(Display *, Drawable);
static XID (*xCreateGLXPixmap)(Display *, XVisualInfo *, Pixmap);
static void (*xDestroyGLXPixmap)(Display *, XID);
static void (*xWaitGL)(void);
static void (*xWaitX)(void);
static void *(*xGetProcAddress)(const unsigned char *);
static void (*gFlush)(void);

#define LOG(...) do { if (dbg) { fprintf(stderr, "g80gl egl: " __VA_ARGS__); fputc('\n', stderr); } } while (0)
#define FAIL(e, r) do { t_err = (e); LOG("%s -> error 0x%x", __func__, (e)); return (r); } while (0)

__attribute__((constructor)) static void init(void)
{
    dbg = getenv("G80GL_DEBUG") != NULL;
    gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!gl) { fprintf(stderr, "g80gl egl: cannot load libGL.so.1: %s\n", dlerror()); return; }
    xQueryExtension = dlsym(gl, "glXQueryExtension");
    xGetConfig = dlsym(gl, "glXGetConfig");
    xCreateContext = dlsym(gl, "glXCreateContext");
    xDestroyContext = dlsym(gl, "glXDestroyContext");
    xMakeCurrent = dlsym(gl, "glXMakeCurrent");
    xSwapBuffers = dlsym(gl, "glXSwapBuffers");
    xCreateGLXPixmap = dlsym(gl, "glXCreateGLXPixmap");
    xDestroyGLXPixmap = dlsym(gl, "glXDestroyGLXPixmap");
    xWaitGL = dlsym(gl, "glXWaitGL");
    xWaitX = dlsym(gl, "glXWaitX");
    xGetProcAddress = dlsym(gl, "glXGetProcAddress");
    gFlush = dlsym(gl, "glFlush");
}

static int cfg_rank(const Cfg *c)
{   /* default visual first, then the more capable (depth + stencil) ones */
    int r = 0;
    if (c->vi->visualid == XVisualIDFromVisual(DefaultVisual(D.x, D.screen))) r -= 100;
    if (!c->dbl) r += 50;
    if (!c->depth) r += 2;
    if (!c->stencil) r += 1;
    return r;
}
static int cfg_cmp(const void *a, const void *b)
{
    const Cfg *x = a, *y = b;
    int d = cfg_rank(x) - cfg_rank(y);
    return d ? d : (int)x->vi->visualid - (int)y->vi->visualid;
}

EGLint eglGetError(void) { EGLint e = t_err; t_err = EGL_SUCCESS; return e; }

EGLDisplay eglGetDisplay(void *native)
{
    if (!D.x) {
        if (native) D.x = native;
        else { D.x = XOpenDisplay(NULL); D.own_x = 1; }
    }
    LOG("eglGetDisplay(%p) -> X %p", native, (void *)D.x);
    return D.x ? (EGLDisplay)&D : NULL;
}

EGLBoolean eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    int eb, ev, n = 0, i;
    XVisualInfo tmpl, *vis;
    if (d != &D || !D.x || !gl) FAIL(EGL_BAD_DISPLAY, 0);
    if (major) *major = 1;
    if (minor) *minor = 4;
    if (D.inited) return 1;
    if (!xQueryExtension(D.x, &eb, &ev)) FAIL(EGL_NOT_INITIALIZED, 0);
    D.screen = DefaultScreen(D.x);
    tmpl.screen = D.screen;
    vis = XGetVisualInfo(D.x, VisualScreenMask, &tmpl, &n);
    D.cfg = calloc(n ? n : 1, sizeof(Cfg));
    for (i = 0; i < n; i++) {
        int use = 0, rgba = 0;
        Cfg *c = &D.cfg[D.ncfg];
        if (xGetConfig(D.x, &vis[i], GLX_USE_GL, &use) || !use) continue;
        if (xGetConfig(D.x, &vis[i], GLX_RGBA, &rgba) || !rgba) continue;
        c->vi = &vis[i];
        xGetConfig(D.x, c->vi, GLX_DOUBLEBUFFER, &c->dbl);
        xGetConfig(D.x, c->vi, GLX_RED_SIZE, &c->r);
        xGetConfig(D.x, c->vi, GLX_GREEN_SIZE, &c->g);
        xGetConfig(D.x, c->vi, GLX_BLUE_SIZE, &c->b);
        xGetConfig(D.x, c->vi, GLX_ALPHA_SIZE, &c->a);
        xGetConfig(D.x, c->vi, GLX_DEPTH_SIZE, &c->depth);
        xGetConfig(D.x, c->vi, GLX_STENCIL_SIZE, &c->stencil);
        D.ncfg++;
    }
    qsort(D.cfg, D.ncfg, sizeof(Cfg), cfg_cmp);
    for (i = 0; i < D.ncfg; i++) D.cfg[i].id = i + 1;
    D.inited = 1;
    LOG("eglInitialize: %d GLX visuals usable as configs", D.ncfg);
    if (!D.ncfg) FAIL(EGL_NOT_INITIALIZED, 0);
    return 1;
}

EGLBoolean eglTerminate(EGLDisplay d) { (void)d; return 1; }   /* Qt re-inits; keep state */
EGLBoolean eglBindAPI(EGLenum api) { if (api != EGL_OPENGL_ES_API) FAIL(EGL_BAD_PARAMETER, 0); return 1; }
EGLenum eglQueryAPI(void) { return EGL_OPENGL_ES_API; }
EGLBoolean eglReleaseThread(void) { return 1; }

const char *eglQueryString(EGLDisplay d, EGLint name)
{
    (void)d;
    switch (name) {
    case EGL_VENDOR: return "g80emu";
    case EGL_VERSION: return "1.4 g80emu EGL-on-GLX stand-in";
    case EGL_EXTENSIONS: return "";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    }
    FAIL(EGL_BAD_PARAMETER, NULL);
}

static Cfg *cfg_of(EGLConfig c)
{
    Cfg *p = c;
    return (D.inited && p >= D.cfg && p < D.cfg + D.ncfg) ? p : NULL;
}

static int cfg_attr(const Cfg *c, EGLint a, EGLint *v)
{
    switch (a) {
    case EGL_BUFFER_SIZE: *v = c->r + c->g + c->b + c->a; break;
    case EGL_RED_SIZE: *v = c->r; break;
    case EGL_GREEN_SIZE: *v = c->g; break;
    case EGL_BLUE_SIZE: *v = c->b; break;
    case EGL_ALPHA_SIZE: *v = c->a; break;
    case EGL_DEPTH_SIZE: *v = c->depth; break;
    case EGL_STENCIL_SIZE: *v = c->stencil; break;
    case EGL_CONFIG_CAVEAT: *v = EGL_NONE; break;
    case EGL_CONFIG_ID: *v = c->id; break;
    case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: *v = 4096; break;
    case EGL_MAX_PBUFFER_PIXELS: *v = 4096 * 4096; break;
    case EGL_NATIVE_RENDERABLE: *v = 1; break;
    case EGL_NATIVE_VISUAL_ID: *v = (EGLint)c->vi->visualid; break;
    case EGL_NATIVE_VISUAL_TYPE: *v = c->vi->class; break;
    case EGL_SURFACE_TYPE: *v = EGL_WINDOW_BIT | EGL_PIXMAP_BIT | EGL_PBUFFER_BIT; break;
    case EGL_TRANSPARENT_TYPE: *v = EGL_NONE; break;
    case EGL_MAX_SWAP_INTERVAL: *v = 1; break;
    case EGL_COLOR_BUFFER_TYPE: *v = EGL_RGB_BUFFER; break;
    case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: *v = EGL_OPENGL_ES2_BIT; break;
    default: *v = 0; break;   /* level, samples, bind-to-texture, masks, ...: none */
    }
    return 1;
}

EGLBoolean eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint a, EGLint *v)
{
    Cfg *p = cfg_of(c);
    (void)d;
    if (!p) FAIL(EGL_BAD_CONFIG, 0);
    if (!v) FAIL(EGL_BAD_PARAMETER, 0);
    return cfg_attr(p, a, v);
}

EGLBoolean eglGetConfigs(EGLDisplay d, EGLConfig *out, EGLint size, EGLint *num)
{
    int i, n = 0;
    (void)d;
    if (!D.inited) FAIL(EGL_NOT_INITIALIZED, 0);
    for (i = 0; i < D.ncfg; i++) { if (out && n < size) out[n] = &D.cfg[i]; if (!out || n < size) n++; }
    if (num) *num = n;
    return 1;
}

EGLBoolean eglChooseConfig(EGLDisplay d, const EGLint *attr, EGLConfig *out, EGLint size, EGLint *num)
{
    int i, n = 0;
    (void)d;
    if (!D.inited) FAIL(EGL_NOT_INITIALIZED, 0);
    for (i = 0; i < D.ncfg; i++) {
        const Cfg *c = &D.cfg[i];
        const EGLint *a;
        int ok = 1;
        for (a = attr; ok && a && a[0] != EGL_NONE; a += 2) {
            EGLint want = a[1], have = 0;
            if (want == EGL_DONT_CARE) continue;
            cfg_attr(c, a[0], &have);
            switch (a[0]) {
            case EGL_BUFFER_SIZE: case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE:
            case EGL_ALPHA_SIZE: case EGL_DEPTH_SIZE: case EGL_STENCIL_SIZE:
            case EGL_SAMPLES: case EGL_SAMPLE_BUFFERS:
                ok = have >= want; break;
            case EGL_SURFACE_TYPE: case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
                ok = (have & want) == want; break;
            case EGL_CONFIG_ID: case EGL_NATIVE_VISUAL_TYPE:
                ok = have == want; break;
            default: break;
            }
        }
        if (!ok) continue;
        if (out && n < size) out[n] = (EGLConfig)c;
        if (!out || n < size) n++;
    }
    if (num) *num = n;
    LOG("eglChooseConfig -> %d configs%s", n, n ? "" : " (none match)");
    return 1;
}

static Surf *new_surf(Cfg *c, Drawable dr, int kind)
{
    Surf *s = calloc(1, sizeof *s);
    s->cfg = c; s->d = dr; s->kind = kind;
    return s;
}

EGLSurface eglCreateWindowSurface(EGLDisplay d, EGLConfig c, Window win, const EGLint *attr)
{
    Cfg *p = cfg_of(c);
    XWindowAttributes wa;
    (void)d; (void)attr;
    if (!p) FAIL(EGL_BAD_CONFIG, NULL);
    if (!XGetWindowAttributes(D.x, win, &wa)) FAIL(EGL_BAD_NATIVE_WINDOW, NULL);
    if (XVisualIDFromVisual(wa.visual) != p->vi->visualid) {
        /* GLX needs the window's own visual. Use the config for that visual instead. */
        int i;
        for (i = 0; i < D.ncfg; i++)
            if (D.cfg[i].vi->visualid == XVisualIDFromVisual(wa.visual)) { p = &D.cfg[i]; break; }
        if (i == D.ncfg) FAIL(EGL_BAD_MATCH, NULL);
        LOG("window 0x%lx visual differs from config; using config %d", win, p->id);
    }
    LOG("eglCreateWindowSurface(win 0x%lx, config %d visual 0x%lx)", win, p->id, p->vi->visualid);
    return new_surf(p, win, 0);
}

EGLSurface eglCreatePixmapSurface(EGLDisplay d, EGLConfig c, Pixmap pix, const EGLint *attr)
{
    Cfg *p = cfg_of(c);
    XID gp;
    (void)d; (void)attr;
    if (!p) FAIL(EGL_BAD_CONFIG, NULL);
    gp = xCreateGLXPixmap(D.x, p->vi, pix);
    if (!gp) FAIL(EGL_BAD_ALLOC, NULL);
    LOG("eglCreatePixmapSurface(pixmap 0x%lx)", pix);
    return new_surf(p, gp, 1);
}

EGLSurface eglCreatePbufferSurface(EGLDisplay d, EGLConfig c, const EGLint *attr)
{
    /* A never-mapped window: swrast renders into its own memory, so this is enough. */
    Cfg *p = cfg_of(c);
    XSetWindowAttributes sa;
    Surf *s;
    int w = 1, h = 1;
    (void)d;
    if (!p) FAIL(EGL_BAD_CONFIG, NULL);
    for (; attr && attr[0] != EGL_NONE; attr += 2) {
        if (attr[0] == EGL_WIDTH) w = attr[1];
        if (attr[0] == EGL_HEIGHT) h = attr[1];
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    memset(&sa, 0, sizeof sa);
    sa.colormap = XCreateColormap(D.x, RootWindow(D.x, D.screen), p->vi->visual, AllocNone);
    sa.override_redirect = True;
    s = new_surf(p, 0, 2);
    s->cmap = sa.colormap; s->w = w; s->h = h;
    s->own = XCreateWindow(D.x, RootWindow(D.x, D.screen), 0, 0, w, h, 0, p->vi->depth, InputOutput,
                           p->vi->visual, CWBorderPixel | CWBackPixel | CWColormap | CWOverrideRedirect, &sa);
    s->d = s->own;
    LOG("eglCreatePbufferSurface(%dx%d) -> hidden window 0x%lx", w, h, s->own);
    return s;
}

EGLBoolean eglDestroySurface(EGLDisplay d, EGLSurface sf)
{
    Surf *s = sf;
    (void)d;
    if (!s) FAIL(EGL_BAD_SURFACE, 0);
    if (s->kind == 1) xDestroyGLXPixmap(D.x, s->d);
    if (s->kind == 2) { XDestroyWindow(D.x, s->own); XFreeColormap(D.x, s->cmap); }
    if (t_draw == s) t_draw = NULL;
    if (t_read == s) t_read = NULL;
    free(s);
    return 1;
}

EGLBoolean eglQuerySurface(EGLDisplay d, EGLSurface sf, EGLint a, EGLint *v)
{
    Surf *s = sf;
    Window root; int x, y; unsigned w = 0, h = 0, bw, dep;
    (void)d;
    if (!s || !v) FAIL(EGL_BAD_SURFACE, 0);
    switch (a) {
    case EGL_WIDTH: case EGL_HEIGHT:
        if (s->kind == 0) XGetGeometry(D.x, s->d, &root, &x, &y, &w, &h, &bw, &dep);
        else { w = s->w; h = s->h; }
        *v = a == EGL_WIDTH ? (EGLint)w : (EGLint)h; break;
    case EGL_CONFIG_ID: *v = s->cfg->id; break;
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; break;
    case EGL_SWAP_BEHAVIOR: *v = EGL_BUFFER_DESTROYED; break;
    default: *v = 0; break;
    }
    return 1;
}

EGLBoolean eglSurfaceAttrib(EGLDisplay d, EGLSurface s, EGLint a, EGLint v) { (void)d; (void)s; (void)a; (void)v; return 1; }
EGLBoolean eglBindTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; FAIL(EGL_BAD_SURFACE, 0); }
EGLBoolean eglReleaseTexImage(EGLDisplay d, EGLSurface s, EGLint b) { (void)d; (void)s; (void)b; FAIL(EGL_BAD_SURFACE, 0); }
EGLBoolean eglSwapInterval(EGLDisplay d, EGLint i) { (void)d; (void)i; return 1; }
EGLBoolean eglCopyBuffers(EGLDisplay d, EGLSurface s, Pixmap p) { (void)d; (void)s; (void)p; FAIL(EGL_BAD_MATCH, 0); }

EGLContext eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attr)
{
    Cfg *p = cfg_of(c);
    Ctx *x, *sh = share;
    (void)d; (void)attr;
    if (!p) FAIL(EGL_BAD_CONFIG, NULL);
    x = calloc(1, sizeof *x);
    x->cfg = p; x->share = sh;
    x->glx = xCreateContext(D.x, p->vi, sh ? sh->glx : NULL, True);
    if (!x->glx) { free(x); FAIL(EGL_BAD_ALLOC, NULL); }
    LOG("eglCreateContext(config %d, share %p) -> %p", p->id, share, (void *)x);
    return x;
}

EGLBoolean eglDestroyContext(EGLDisplay d, EGLContext c)
{
    Ctx *x = c;
    (void)d;
    if (!x) FAIL(EGL_BAD_CONTEXT, 0);
    xDestroyContext(D.x, x->glx);   /* GLX defers this while the context is current */
    if (t_ctx == x) t_ctx = NULL;
    free(x);
    return 1;
}

EGLBoolean eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c)
{
    Ctx *x = c;
    Surf *s = draw;
    (void)d;
    if (!x || !s) {
        xMakeCurrent(D.x, None, NULL);
        t_ctx = NULL; t_draw = t_read = NULL;
        return 1;
    }
    if (x->cfg != s->cfg && !x->used) {
        /* Mesa's software driver makes its XImages in the CONTEXT's visual: a depth-24 context on a depth-32 window = X_PutImage BadMatch on
         * every swap, an empty window. A context that was never current holds nothing yet: make it again in the surface's visual. */
        void *n = xCreateContext(D.x, s->cfg->vi, x->share ? x->share->glx : NULL, True);
        if (n) { xDestroyContext(D.x, x->glx); x->glx = n; x->cfg = s->cfg; LOG("context %p made again for config %d", (void *)x, s->cfg->id); }
    }
    x->used = 1;
    if (!xMakeCurrent(D.x, s->d, x->glx)) FAIL(EGL_BAD_MATCH, 0);
    t_ctx = x; t_draw = s; t_read = read ? read : draw;
    return 1;
}

EGLContext eglGetCurrentContext(void) { return t_ctx; }
EGLSurface eglGetCurrentSurface(EGLint which) { return which == EGL_DRAW ? t_draw : t_read; }
EGLDisplay eglGetCurrentDisplay(void) { return t_ctx ? (EGLDisplay)&D : NULL; }

EGLBoolean eglQueryContext(EGLDisplay d, EGLContext c, EGLint a, EGLint *v)
{
    Ctx *x = c;
    (void)d;
    if (!x || !v) FAIL(EGL_BAD_CONTEXT, 0);
    switch (a) {
    case EGL_CONFIG_ID: *v = x->cfg->id; break;
    case EGL_CONTEXT_CLIENT_TYPE: *v = EGL_OPENGL_ES_API; break;
    case EGL_CONTEXT_CLIENT_VERSION: *v = 2; break;
    case EGL_RENDER_BUFFER: *v = EGL_BACK_BUFFER; break;
    default: FAIL(EGL_BAD_ATTRIBUTE, 0);
    }
    return 1;
}

/* When the last frame before a pause was one that was left out, the window keeps an old picture. This thread then asks for a repaint (an Expose
 * event, on its own X connection). It starts with the first frame that is left out. */
static volatile Window stale_win;
static volatile unsigned stale_seq;

static void *repaint(void *arg)
{
    Display *x = XOpenDisplay(NULL);
    unsigned seen = 0;
    (void)arg;
    if (!x) return NULL;
    for (;;) {
        Window w;
        usleep(400000);
        w = stale_win;
        if (w && stale_seq == seen) { XClearArea(x, w, 0, 0, 0, 0, True); XFlush(x); }
        seen = stale_seq;
    }
    return NULL;
}

static void frame_was_left_out(Window w)
{
    static int started;
    stale_win = w; stale_seq++;
    if (!started) {
        int (*create)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) = dlsym(RTLD_DEFAULT, "pthread_create");
        pthread_t t;
        started = 1;
        if (create) create(&t, NULL, repaint, NULL);
    }
}

EGLBoolean eglSwapBuffers(EGLDisplay d, EGLSurface sf)
{
    static int (*frame_end)(void), looked;
    Surf *s = sf;
    (void)d;
    if (!s) FAIL(EGL_BAD_SURFACE, 0);
    if (!looked) { looked = 1; frame_end = (int (*)(void))dlsym(RTLD_DEFAULT, "g80gl_frame_end"); }
    if (s->kind == 0 && frame_end && frame_end()) { frame_was_left_out(s->d); return 1; }      /* a frame that was left out (gles2.c, /etc/g80gl_skip) */
    if (s->kind == 0) stale_win = 0;
    if (s->kind == 0 && s->cfg->dbl) xSwapBuffers(D.x, s->d);
    else if (gFlush) gFlush();
    return 1;
}

EGLBoolean eglWaitClient(void) { if (t_ctx) xWaitGL(); return 1; }
EGLBoolean eglWaitGL(void) { return eglWaitClient(); }
EGLBoolean eglWaitNative(EGLint engine) { (void)engine; if (t_ctx) xWaitX(); return 1; }

void (*eglGetProcAddress(const char *name))(void)
{
    void *p = dlsym(RTLD_DEFAULT, name);   /* libGLESv2 stand-in exports come first */
    if (!p && xGetProcAddress && strncmp(name, "egl", 3)) p = xGetProcAddress((const unsigned char *)name);
    LOG("eglGetProcAddress(%s) -> %p", name, p);
    return (void (*)(void))p;
}
