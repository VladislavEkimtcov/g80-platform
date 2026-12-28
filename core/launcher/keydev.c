/* keydev.c: the hands of keys.c (spec 30 section 12): a process of its own, "g80launcher --keys", that holds the car's button
 * device while an app has a use for one of its buttons. From CarPlay's lib/cpkeys.c, which did this for CarPlay alone.
 *
 * UISM hears the buttons through Xorg, whatever else reads the device, so SEEK would also change the radio's station
 * under our music. This process grabs the device (EVIOCGRAB) and puts a uinput stand-in in front of Xorg. Every
 * key that is not an app's now goes through at once, unchanged. The voice button is the one key that waits: UISM starts
 * the factory voice recognition on its DOWN edge, so a hold can only be told from a press by holding the press back.
 *
 *   g80launcher --keys [--buttons DEV] [--uinput DEV]
 *   g80launcher --keys --sim     the decisions alone (host tests): "T key CODE VAL" | "T tick" | "T COMMAND N" (as on stdin)
 *
 * stdin, one command per line (its end = give the buttons back and quit):
 *   media 1|0    SEEK is an app's
 *   voice 1|0    the voice button, held, is an app's (from the start: 0, it is the car's alone)
 *   siri 1|0     that app listens: every voice press is its, from its down edge
 *   call 1|0     CALL and END are an app's
 *   menu 1|0     MENU, held for 500 ms, is the app switcher (spec 30 §5.6); a short press is sent on when it is released
 *   pass 1|0     the car is using its microphone (call, own voice command): every key goes to the car
 *   holdms N     from when on a voice press is a hold (200 to 900, 500)
 *   hb           the launcher lives (every line says so; none for 6 s: every key goes to the car until the next one)
 *   quit
 * stdout: ready | pre | hold | up | tap | next 1|0 | prev 1|0 | call 1|0 | end 1|0 | menu hold | error TEXT
 *   pre = held for 250 ms, hold = this press is the app's (now down), up = its release, tap = a short press, sent on
 *   A release always goes the way its press went.
 *
 * Codes: 16 and 17 (panel) and 59 and 76 (voice) were seen on the car; 61 to 65 (wheel) follow from the factory's table, whose
 * 59 was right; so does MENU, 38, next to BACK, 36, and HOME, 37. A wrong one costs nothing: that key keeps doing what the car does with it.
 *
 * It must never cost the driver a button: the grab is taken only when Xorg has the stand-in and no key is held; it
 * is given back only when no key is held (3 s at most); alarm() ends the process if its loop hangs, and the kernel
 * then frees the grab and removes the stand-in. It runs as the launcher does, not as root: the factory's udev rules
 * give meego the event devices (group video) and /dev/uinput.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "launcher.h"

/* ------------------------------------------------------------------ the decisions (no I/O, time given) */
enum { V_IDLE, V_WAIT, V_SIRI, V_PASS };
#define TAP_GAP_MS 60                   /* a sent-on press is this long (the car's own: 102 ms) */

#define K_CALL 61
#define K_MENU 38
#define K_LONGER 74
#define MENU_HOLD_MS 500
#define K_END 62

/* the keys that are ours or the car's as a whole: from their press to their release */
enum { G_MEDIA, G_CALL };
static const struct { int code, group; const char *down, *up; } PLAIN[] = {
    { 16, G_MEDIA, "next 1", "next 0" }, { 64, G_MEDIA, "next 1", "next 0" },
    { 17, G_MEDIA, "prev 1", "prev 0" }, { 65, G_MEDIA, "prev 1", "prev 0" },
    { K_CALL, G_CALL, "call 1", "call 0" }, { K_END, G_CALL, "end 1", "end 0" },
};
#define N_PLAIN ((int)(sizeof PLAIN / sizeof PLAIN[0]))

typedef struct logic {
    int voice, longk, hold_ms, pre_ms;
    int siri, pass, voice_on, media, call;
    int v, pre_said, long_down[2];
    int menu, m;                        /* MENU: wanted; V_*, V_SIRI = this press is the switcher's */
    int64_t m_t0, m_up_at;
    int64_t t0, up_at;                  /* up_at: when a sent-on press is released, 0 = none */
    int taken[N_PLAIN];
} logic;

static void (*emit)(int code, int val);
static void (*say)(const char *s);

static void tap_end(logic *g)
{
    if (g->up_at) {
        g->up_at = 0;
        emit(g->voice, 0);
    }
}

static void menu_tap_end(logic *g)
{
    if (g->m_up_at) {
        g->m_up_at = 0;
        emit(K_MENU, 0);
    }
}

static void menu_tick(logic *g, int64_t now)
{
    if (g->m_up_at && now >= g->m_up_at)
        menu_tap_end(g);
    if (g->m != V_WAIT)
        return;
    if (g->pass || !g->menu) {
        g->m = V_PASS;
        emit(K_MENU, 1);
    } else if (now - g->m_t0 >= MENU_HOLD_MS) {
        g->m = V_SIRI;
        say("menu hold");
    }
}

static void on_menu(logic *g, int val, int64_t now)
{
    int was = g->m;
    if (val == 1) {
        menu_tap_end(g);
        g->m = g->pass || !g->menu ? V_PASS : V_WAIT;
        g->m_t0 = now;
        if (g->m == V_PASS)
            emit(K_MENU, 1);
    } else if (val == 0) {
        g->m = V_IDLE;
        if (was == V_WAIT) {
            emit(K_MENU, 1);
            g->m_up_at = now + TAP_GAP_MS;
        } else if (was == V_PASS) {
            emit(K_MENU, 0);
        }
    } else if (was == V_PASS) {
        emit(K_MENU, val);
    }
}

static int on_plain(logic *g, int code, int val)      /* 1 = it is not the car's */
{
    for (int i = 0; i < N_PLAIN; i++) {
        if (PLAIN[i].code != code)
            continue;
        if (val == 1)
            g->taken[i] = !g->pass && (PLAIN[i].group == G_MEDIA ? g->media : g->call);
        if (!g->taken[i])
            return 0;
        if (val != 2)
            say(val ? PLAIN[i].down : PLAIN[i].up);
        if (val == 0)
            g->taken[i] = 0;
        return 1;
    }
    return 0;
}

static void on_tick(logic *g, int64_t now)
{
    if (g->up_at && now >= g->up_at)
        tap_end(g);
    menu_tick(g, now);
    if (g->v != V_WAIT)
        return;
    if (g->pass || !g->voice_on) {      /* a call came in: the press is the car's after all */
        g->v = V_PASS;
        emit(g->voice, 1);
        return;
    }
    if (!g->pre_said && now - g->t0 >= g->pre_ms) {
        g->pre_said = 1;
        say("pre");
    }
    if (now - g->t0 >= g->hold_ms) {
        g->v = V_SIRI;
        say("hold");
    }
}

static void on_key(logic *g, int code, int val, int64_t now)
{
    on_tick(g, now);
    if (code == g->longk || code == K_LONGER) {
        /* the MICOM's "held" and "held very long" pulses: the first opens Bluetooth Siri in the car. UISM takes them for the last
         * key IT saw: after a MENU we kept that may be BACK, and a held BACK is HOME (docs/33 §9) */
        int ours = g->v == V_SIRI || g->v == V_WAIT || (g->siri && !g->pass && g->voice_on) || g->m == V_SIRI || g->m == V_WAIT;
        int *down = &g->long_down[code == K_LONGER];
        if (val ? ours : !*down)
            return;                     /* and a release goes the way its press went */
        *down = val != 0;
        emit(code, val);
        return;
    }
    if (code == K_MENU) {
        on_menu(g, val, now);
        return;
    }
    if (code != g->voice) {
        if (!on_plain(g, code, val))
            emit(code, val);
        return;
    }
    if (val == 1) {
        tap_end(g);
        if (g->pass || !g->voice_on) {
            g->v = V_PASS;
            emit(code, 1);
        } else if (g->siri) {
            g->v = V_SIRI;
            say("hold");
        } else {
            g->v = V_WAIT;
            g->t0 = now;
            g->pre_said = 0;
        }
    } else if (val == 0) {
        int was = g->v;
        g->v = V_IDLE;
        if (was == V_WAIT) {
            say("tap");
            emit(code, 1);
            g->up_at = now + TAP_GAP_MS;
        } else if (was == V_SIRI) {
            say("up");
        } else if (was == V_PASS) {
            emit(code, 0);
        }                               /* V_IDLE: the press was before the grab */
    } else if (g->v == V_PASS) {
        emit(code, val);
    }
}

/* "NAME N": what keys.c says about the keys. 1 = done, 0 = not one of these. */
static int setting(logic *g, const char *name, int n)
{
    if (!strcmp(name, "holdms")) {
        if (n < 200 || n > 900)
            return 0;
        g->hold_ms = n;
        return 1;
    }
    int *to = !strcmp(name, "siri") ? &g->siri : !strcmp(name, "pass") ? &g->pass : !strcmp(name, "voice") ? &g->voice_on :
              !strcmp(name, "media") ? &g->media : !strcmp(name, "call") ? &g->call :
              !strcmp(name, "menu") ? &g->menu : NULL;
    if (!to || n < 0 || n > 1)
        return 0;
    *to = n;
    return 1;
}

static void say_out(const char *s)
{
    char b[160];
    int n = snprintf(b, sizeof b, "%s\n", s);
    ssize_t r = write(1, b, (size_t)n);     /* non-blocking in the real run: a reader that hangs costs a word only */
    (void)r;
}

/* ------------------------------------------------------------------ host tests */
static void sim_emit(int code, int val)
{
    printf("key %d %d\n", code, val);
    fflush(stdout);
}

static int sim(logic *g)
{
    char line[128], c[16];
    long long t;
    int a, b;
    emit = sim_emit;
    while (fgets(line, sizeof line, stdin)) {
        int n = sscanf(line, "%lld %15s %d %d", &t, c, &a, &b);
        if (n < 2)
            continue;
        /* the real loop wakes at every deadline */
        for (int i = 0; i < 4; i++)
            on_tick(g, t);
        if (!strcmp(c, "key") && n == 4)
            on_key(g, a, b, t);
        else if (n == 3 && setting(g, c, a))
            on_tick(g, t);
        fflush(stdout);
    }
    return 0;
}

#ifdef __linux__
/* ------------------------------------------------------------------ the devices */
#include <dlfcn.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <X11/Xlib.h>

#define NAME "G80 Apps Buttons"
#define BITS (KEY_MAX / 8 + 1)
#define HB_MS 6000

static int ufd = -1, bfd = -1;
static uint8_t held[BITS];              /* what the stand-in has down */

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int64_t next_ms(const logic *g, int64_t now)       /* until on_tick has something to do; -1 = nothing */
{
    int64_t w = -1;
    if (g->v == V_WAIT)
        w = g->t0 + (g->pre_said ? g->hold_ms : g->pre_ms) - now;
    if (g->up_at && (w < 0 || g->up_at - now < w))
        w = g->up_at - now;
    if ((g->v == V_WAIT || g->up_at) && w < 0)
        w = 0;
    int64_t m = g->m_up_at ? g->m_up_at - now : g->m == V_WAIT ? g->m_t0 + MENU_HOLD_MS - now : -1;
    if ((g->m_up_at || g->m == V_WAIT) && m < 0)
        m = 0;
    return w < 0 || (m >= 0 && m < w) ? m : w;
}

static void put(int type, int code, int val)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (uint16_t)type;
    e.code = (uint16_t)code;
    e.value = val;
    /* one event per write: the 2.6.37 uinput takes only the first of a batch */
    if (write(ufd, &e, sizeof e) != (ssize_t)sizeof e)
        _exit(4);                       /* no way to pass keys on: the kernel gives the buttons back */
}

static void dev_emit(int code, int val)
{
    if (code < 0 || code > KEY_MAX)
        return;
    if (val)
        held[code / 8] |= (uint8_t)(1 << (code % 8));
    else
        held[code / 8] &= (uint8_t)~(1 << (code % 8));
    put(EV_KEY, code, val);
    put(EV_SYN, SYN_REPORT, 0);
}

static int any_down(void)               /* the code of a held key of the car's device, 0 = none, -1 = cannot be asked */
{
    uint8_t k[BITS];
    memset(k, 0, sizeof k);
    if (ioctl(bfd, EVIOCGKEY(sizeof k), k) < 0)
        return -1;
    for (int c = 0; c <= KEY_MAX; c++)
        if (k[c / 8] & (1 << (c % 8)))
            return c;
    return 0;
}

static int stand_in(const char *path)
{
    struct uinput_user_dev d;
    uint8_t bits[BITS];
    memset(bits, 0, sizeof bits);
    if (ioctl(bfd, EVIOCGBIT(EV_KEY, sizeof bits), bits) < 0)
        return -1;
    ufd = open(path, O_WRONLY | O_CLOEXEC);
    if (ufd < 0 || ioctl(ufd, UI_SET_EVBIT, EV_KEY) < 0)
        return -1;
    for (int c = 1; c <= KEY_MAX; c++)
        if (bits[c / 8] & (1 << (c % 8)) && ioctl(ufd, UI_SET_KEYBIT, c) < 0)
            return -1;
    memset(&d, 0, sizeof d);
    strcpy(d.name, NAME);
    d.id.bustype = BUS_VIRTUAL;         /* not 016e:0002: udev would name it /dev/input/micom/buttons */
    d.id.vendor = 0x1209;
    d.id.product = 0x5828;
    d.id.version = 1;
    if (write(ufd, &d, sizeof d) != (ssize_t)sizeof d || ioctl(ufd, UI_DEV_CREATE) < 0)
        return -1;
    return 0;
}

/* Does Xorg have the stand-in? Asked from Xorg itself (its device list, libXi): only root may look into its /proc/<pid>/fd.
 * A device is in the list once it is switched on. libXi is loaded here, not linked: the launcher itself has no use for it. */
typedef struct { XID id; Atom type; char *name; int num_classes, use; void *classes; } xdev;   /* = XDeviceInfo */

static int x_has(Display *d, xdev *(*list)(Display *, int *), void (*done)(xdev *))
{
    int n = 0, got = 0;
    xdev *v = list(d, &n);
    for (int i = 0; v && i < n; i++)
        got |= v[i].name && !strcmp(v[i].name, NAME);
    if (v)
        done(v);
    return got;
}

static int wait_for_x(int64_t ms)       /* 0 = it has it */
{
    void *so = dlopen("libXi.so.6", RTLD_NOW), *a = so ? dlsym(so, "XListInputDevices") : NULL,
         *b = so ? dlsym(so, "XFreeDeviceList") : NULL;
    xdev *(*list)(Display *, int *);
    void (*done)(xdev *);
    Display *d = a && b ? XOpenDisplay(NULL) : NULL;
    int64_t t0 = mono_ms();
    int got = 0;
    if (!d)
        return -1;
    memcpy(&list, &a, sizeof list);
    memcpy(&done, &b, sizeof done);
    while (!(got = x_has(d, list, done)) && mono_ms() - t0 < ms)
        usleep(50000);
    XCloseDisplay(d);
    return got ? 0 : -1;
}

static int fail(const char *what)
{
    char b[140];
    snprintf(b, sizeof b, "error %s: %s", what, strerror(errno));
    say_out(b);
    return 3;
}

static volatile sig_atomic_t stop;
static void on_term(int s)
{
    (void)s;
    stop = 1;
}

/* Commands wait in this buffer; returns 0 at the end of stdin. */
static int commands(logic *g, int64_t now, int64_t *hb)
{
    static char b[512];
    static size_t have;
    ssize_t n = read(0, b + have, sizeof b - 1 - have);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))
        return 0;
    if (n < 0)
        return 1;
    have += (size_t)n;
    b[have] = 0;
    char *p = b, *e;
    while ((e = strchr(p, '\n'))) {
        *e = 0;
        *hb = now;
        char *sp = strchr(p, ' ');
        long v;
        if (!strcmp(p, "quit"))
            return 0;
        if (sp) {
            *sp = 0;
            if (parse_int(sp + 1, 0, 1000, &v) || !setting(g, p, (int)v))
                say_out("error bad command");
        } else if (strcmp(p, "hb"))
            say_out("error bad command");
        p = e + 1;
    }
    have = strlen(p);
    if (have >= sizeof b - 1)
        have = 0;
    memmove(b, p, have);
    return 1;
}

static int run(logic *g, const char *buttons, const char *uinput)
{
    int64_t t0 = mono_ms(), hb;
    alarm(10);
    setpriority(PRIO_PROCESS, 0, -15);  /* a button must not wait for a picture; where it is not allowed, it goes on without */
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_term);
    signal(SIGPIPE, SIG_IGN);
    fcntl(1, F_SETFL, fcntl(1, F_GETFL) | O_NONBLOCK);
    fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
    bfd = open(buttons, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (bfd < 0)
        return fail("no button device");
    if (stand_in(uinput) < 0)
        return fail("no stand-in");
    if (wait_for_x(5000) != 0) {
        errno = ETIMEDOUT;
        return fail("Xorg does not have the stand-in");
    }
    usleep(300000);                     /* it opens a device before it has switched it on */
    /* the grab, only between two presses: Xorg must see the release of what it saw go down */
    for (t0 = mono_ms();;) {
        if (!any_down()) {
            if (ioctl(bfd, EVIOCGRAB, 1) < 0)
                return fail("the buttons are in use");
            if (!any_down())
                break;
            ioctl(bfd, EVIOCGRAB, 0);
        }
        if (mono_ms() - t0 > 4000) {
            char b[60];
            snprintf(b, sizeof b, "button %d is held", any_down());
            errno = EBUSY;
            return fail(b);
        }
        usleep(30000);
    }
    struct input_event ev[32];
    while (read(bfd, ev, sizeof ev) > 0)
        ;                               /* what came before the grab has reached Xorg by itself */
    say_out("ready");
    emit = dev_emit;
    hb = mono_ms();
    int open_in = 1;
    int64_t end = 0;
    for (;;) {
        alarm(3);
        int64_t now = mono_ms();
        if ((stop || !open_in) && !end)
            end = now + 3000;
        int alone = end || now - hb > HB_MS, pass = g->pass;
        if (alone)
            g->pass = 1;                /* nobody to answer: the car gets every key */
        on_tick(g, now);
        if (end && ((!any_down() && !g->up_at && !g->m_up_at) || now >= end))
            break;
        int64_t w = next_ms(g, now);
        if (w < 0 || w > 500)
            w = 500;
        if (end && w > 20)
            w = 20;
        struct pollfd p[2] = { { bfd, POLLIN, 0 }, { open_in ? 0 : -1, POLLIN, 0 } };
        int k = poll(p, 2, (int)w);
        now = mono_ms();
        if (k > 0 && p[0].revents) {
            ssize_t n = read(bfd, ev, sizeof ev);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))
                break;                  /* the button device is gone */
            for (int i = 0; n > 0 && i < (int)(n / (ssize_t)sizeof ev[0]); i++)
                if (ev[i].type == EV_KEY)
                    on_key(g, ev[i].code, ev[i].value, now);
        }
        g->pass = pass;
        if (k > 0 && p[1].revents && !commands(g, now, &hb))
            open_in = 0;
    }
    ioctl(bfd, EVIOCGRAB, 0);
    for (int c = 0; c <= KEY_MAX; c++)
        if (held[c / 8] & (1 << (c % 8)))
            dev_emit(c, 0);
    usleep(50000);                      /* Xorg reads the last of it */
    ioctl(ufd, UI_DEV_DESTROY);
    return 0;
}
#else
static int run(logic *g, const char *buttons, const char *uinput)
{
    (void)g, (void)buttons, (void)uinput;
    say_out("error no input devices on this system");
    return 3;
}
#endif

int keydev_main(int argc, char **argv)
{
    logic g;
    const char *buttons = "/dev/input/micom/buttons", *uinput = "/dev/uinput";
    memset(&g, 0, sizeof g);
    g.voice = 59, g.longk = 76, g.hold_ms = 500, g.pre_ms = 250;
    say = say_out;
    if (argc == 1 && !strcmp(argv[0], "--sim"))
        return sim(&g);
    for (; argc >= 2; argc -= 2, argv += 2) {
        if (!strcmp(argv[0], "--buttons"))
            buttons = argv[1];
        else if (!strcmp(argv[0], "--uinput"))
            uinput = argv[1];
        else
            break;
    }
    if (argc) {
        fprintf(stderr, "g80launcher --keys: bad arguments\n");
        return 2;
    }
    return run(&g, buttons, uinput);
}
