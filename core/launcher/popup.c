/* popup.c — the car's own pop-ups over whatever Apps shows (spec 30 §5.3): "update?", low battery,
 * Navigation unavailable, Bluelink ... UISM hands each one to the app in front, which must draw it and
 * answer. The shell passes on the raw POPUP_SHOW_T (spec 10 §3.1) as int32 words; this file reads it, draws
 * it where the factory draws it (text left, buttons on the right), and sends the choice back.
 *
 * The open app is hidden meanwhile exactly as under its app menu (host_pop_hide / host_pop_show), so no
 * video overlay stays in front, and the screen below is the one from before: nothing else changes.
 *
 * An app's "notice <text>" (launcher 1.10.0) uses the same box: its name, the text, OK. Nobody is answered. */
#include <stdio.h>
#include <string.h>

#include "launcher.h"
#include "g80app.h"

#define POP_WORDS   2405             /* POPUP_SHOW_T of the installed firmware (9620 bytes) */
#define POP_WMIN    2404             /* without its last word, "priority" */
#define POP_BTNS    4
#define POP_TEXT    8300             /* 2051 characters of up to 4 bytes */
#define T_TOAST_MS  3000             /* a message without buttons leaves by itself, as in the factory apps */
#define T_NOTICE_MS 20000            /* an app's notice nobody closes */
#define T_GUARD_MS  400              /* a press that was already on its way does not pick anything */

/* word offsets: the union starts at word 1 */
#define U(o)        (1 + (o) / 4)
#define W_TIMEOUT   (9596 / 4)
#define W_KEEP      (9600 / 4)
#define W_POPTYPE   (9608 / 4)
#define W_PRIORITY  (9616 / 4)

enum { ANS_NONE = 0, ANS_TIMEOUT = 1, ANS_FIRST = 2, ANS_OUTSIDE = 9 };
enum { HIT_NONE = -1, HIT_OUTSIDE = -2, HIT_CHECK = POP_BTNS };

static struct {
    /* being received */
    unsigned rx_seq;
    int rx_n, rx_want;               /* words so far / announced; rx_want 0 = nothing on its way */
    int32_t w[POP_WORDS];
    /* on the screen */
    unsigned seq;
    int type, poptype;
    int notice;                      /* an app's own, not the car's: no answer */
    int keep;                        /* ignoreautoclose: stays after an answer, never times out */
    int outside;                     /* a touch beside it closes it */
    int check, checked;              /* it has a checkbox; its state */
    int nbtn, off[POP_BTNS];         /* off = greyed out */
    char title[300], text[POP_TEXT], checktext[1100], label[POP_BTNS][300];
    int focus, down;                 /* what a finger is on (HIT_*) */
    uint64_t t_shown, t_end;         /* t_end 0 = no limit */
} P;

/* ---------------------------------------------------------------- reading it */

/* utf8: up to max UTF-32 characters from word o, NUL-terminated or full; control characters other than
 * '\n' and anything that is no character are left out. list: '|' ends an item. */
static size_t utf8(char *out, size_t size, size_t at, int o, int max, int list)
{
    int i;
    for (i = 0; i < max && o + i < POP_WORDS && at + 5 < size; i++) {
        uint32_t c = (uint32_t)P.w[o + i];
        if (!c) break;
        if (list && c == '|') c = '\n';
        if ((c < 0x20 && c != '\n') || (c >= 0x7f && c < 0xa0) || c > 0x10ffff || (c >= 0xd800 && c < 0xe000)) continue;
        if (c < 0x80) out[at++] = (char)c;
        else if (c < 0x800) { out[at++] = (char)(0xc0 | c >> 6); out[at++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) {
            out[at++] = (char)(0xe0 | c >> 12); out[at++] = (char)(0x80 | (c >> 6 & 63)); out[at++] = (char)(0x80 | (c & 63));
        } else {
            out[at++] = (char)(0xf0 | c >> 18); out[at++] = (char)(0x80 | (c >> 12 & 63));
            out[at++] = (char)(0x80 | (c >> 6 & 63)); out[at++] = (char)(0x80 | (c & 63));
        }
    }
    out[at] = 0;
    return at;
}

/* The car's texts come in its language; only plain OK / Cancel buttons have none. */
static const char *std_label(int cancel)
{
    if (!cancel) return "OK";
    if (!strcmp(G.lang, "fr")) return "Annuler";
    if (!strcmp(G.lang, "es")) return "Cancelar";
    if (!strcmp(G.lang, "ru")) return "\xd0\x9e\xd1\x82\xd0\xbc\xd0\xb5\xd0\xbd\xd0\xb0";
    return "Cancel";
}

static void read_buttons(int count, int types, int texts)
{
    int i, n = P.w[count];
    if (n < 0) n = 0;
    if (n > POP_BTNS) n = POP_BTNS;
    P.nbtn = n;
    for (i = 0; i < n; i++) {
        int t = P.w[types + i];      /* 0 OK, 1 Cancel, 2 icon, 3 text, 4 text, greyed out */
        utf8(P.label[i], sizeof P.label[i], 0, texts + 65 * i, 65, 0);
        if (t == 0 || t == 1 || !P.label[i][0]) snprintf(P.label[i], sizeof P.label[i], "%s", std_label(t == 1));
        P.off[i] = t == 4;
    }
}

/* read_popup: the received words into what is drawn; 0 = a kind the factory apps do not draw either. */
static int read_popup(void)
{
    size_t at = 0;
    int i, n;
    P.type = P.w[0];
    P.title[0] = P.text[0] = P.checktext[0] = 0;
    P.nbtn = P.check = P.checked = 0;
    switch (P.type) {
    case 2: case 5: case 9: case 10: case 11:        /* title, text, buttons */
        utf8(P.title, sizeof P.title, 0, U(0), 65, 0);
        utf8(P.text, sizeof P.text, 0, U(0x104), 513, 0);
        read_buttons(U(0x908), U(0x90c), U(0x91c));
        if (P.type == 10) {
            P.check = 1;
            P.checked = (P.w[U(0xe40)] & 0xff) != 0;
            utf8(P.checktext, sizeof P.checktext, 0, U(0xd2c), 65, 0);
        }
        break;
    case 1: utf8(P.text, sizeof P.text, 0, U(4), 513, 0); break;
    case 7: case 12: utf8(P.text, sizeof P.text, 0, U(0), 513, 0); break;
    case 3:                                           /* up to 4 lines of their own */
        utf8(P.title, sizeof P.title, 0, U(0), 65, 0);
        n = P.w[U(0x104)];
        for (i = 0; i < n && i < 4; i++) {
            if (at && at + 1 < sizeof P.text) P.text[at++] = '\n';
            at = utf8(P.text, sizeof P.text, at, U(0x108 + 2064 * i), 513, 0);
        }
        read_buttons(U(0x2148), U(0x214c), U(0x215c));
        break;
    case 6:
        utf8(P.title, sizeof P.title, 0, U(0), 65, 0);
        utf8(P.text, sizeof P.text, 0, U(0x104), 2052, 1);
        read_buttons(U(0x2114), U(0x2118), U(0x2128));
        break;
    case 8:                                           /* SiriusXM alert: head, text, date, two buttons */
        utf8(P.title, sizeof P.title, 0, U(0), 65, 0);
        at = utf8(P.text, sizeof P.text, 0, U(0x104), 513, 0);
        if (at && at + 1 < sizeof P.text) P.text[at++] = '\n';
        utf8(P.text, sizeof P.text, at, U(0x908), 65, 0);
        utf8(P.label[0], sizeof P.label[0], 0, U(0xa14), 65, 0);
        utf8(P.label[1], sizeof P.label[1], 0, U(0xb18), 65, 0);
        P.off[0] = P.off[1] = 0;
        P.nbtn = P.label[1][0] ? 2 : 1;
        if (!P.label[0][0]) snprintf(P.label[0], sizeof P.label[0], "%s", std_label(0));
        break;
    default:
        return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------- showing and answering */

static void answer(int btn)
{
    char line[64];
    if (P.notice) return;
    snprintf(line, sizeof line, "popup-answer %u %d %d", P.seq, btn, P.check && P.checked);
    g80_log("popup %d: answer %d", P.poptype, btn);
    shell_send(line);
}

static void focus_first(void)
{
    int i;
    for (i = 0; i < P.nbtn && P.off[i]; i++) {}
    P.focus = i < P.nbtn ? i : P.check ? HIT_CHECK : 0;
}

static void open_box(void)
{
    if (!G.popup) {
        G.popup = 1;
        G.key_swallow = 1;
        ui_pointer_drop();
        host_pop_hide();
    }
    request_redraw();
}

static void show(void)
{
    int was_type = G.popup && !P.notice ? P.poptype : -1, was_focus = P.focus, was_n = P.nbtn;
    uint64_t now = now_ms();
    P.notice = 0;                    /* the car's goes before an app's */
    P.poptype = P.w[W_POPTYPE];
    P.keep = (P.w[W_KEEP] & 0xff) != 0;
    P.outside = P.w[W_PRIORITY] == 0;
    P.seq = P.rx_seq;
    if (!read_popup()) {
        g80_log("popup %d: type %d is not one that is drawn", P.poptype, P.type);
        popup_hide("not drawn");
        return;
    }
    focus_first();
    if (was_type == P.poptype && was_n == P.nbtn && was_focus < P.nbtn && !P.off[was_focus]) P.focus = was_focus;
    else { P.t_shown = now; P.down = HIT_NONE; }     /* the same one with a new text keeps the finger */
    P.t_end = P.nbtn == 0 ? now + T_TOAST_MS : P.w[W_TIMEOUT] > 0 && !P.keep ? now + (uint64_t)P.w[W_TIMEOUT] : 0;
    g80_log("popup %d shown (type %d, %d buttons)", P.poptype, P.type, P.nbtn);
    trace("popup %d type=%d buttons=%d", P.poptype, P.type, P.nbtn);
    open_box();
}

void popup_notice(const char *title, const char *text)
{
    if (G.popup && !P.notice) { g80_log("notice not shown, a pop-up of the car's is up: %s", text); return; }
    P.notice = 1;
    P.type = P.poptype = 0;
    P.keep = P.check = P.checked = 0;
    P.outside = 1;
    snprintf(P.title, sizeof P.title, "%s", title);
    snprintf(P.text, sizeof P.text, "%s", text);
    snprintf(P.label[0], sizeof P.label[0], "%s", std_label(0));
    P.nbtn = 1;
    P.off[0] = 0;
    P.focus = 0;
    P.down = HIT_NONE;
    P.t_shown = now_ms();
    P.t_end = P.t_shown + T_NOTICE_MS;
    g80_log("notice: %s", text);
    trace("notice %s", text);
    open_box();
}

void popup_car_hide(void)
{
    if (G.popup && P.notice) { P.rx_want = 0; return; }
    popup_hide("the car");
}

void popup_hide(const char *why)
{
    P.rx_want = 0;
    if (!G.popup) return;
    G.popup = 0;
    P.down = HIT_NONE;
    g80_log("popup %d closed (%s)", P.poptype, why);
    trace("popup-closed %s", why);
    host_pop_show();
    request_redraw();
}

static void pick(int i)
{
    if (i == HIT_CHECK && P.check) {
        P.checked = !P.checked;
        P.focus = HIT_CHECK;
        request_redraw();
        return;
    }
    if (i < 0 || i >= P.nbtn || P.off[i]) return;
    P.focus = i;
    trace("popup-pick %s", P.label[i]);
    answer(ANS_FIRST + i);
    if (!P.keep) popup_hide("picked");
}

/* ---------------------------------------------------------------- the shell's lines */

void popup_begin(unsigned seq, int words)
{
    P.rx_seq = seq;
    P.rx_n = 0;
    P.rx_want = words >= POP_WMIN && words <= POP_WORDS ? words : 0;
    memset(P.w, 0, sizeof P.w);
    P.w[W_PRIORITY] = 1;             /* firmware without the field: a touch beside it does nothing */
}

void popup_data(unsigned seq, const char *s)
{
    if (!P.rx_want || seq != P.rx_seq) return;
    while (*s) {
        char tok[12];
        size_t k = strcspn(s, " ");
        unsigned long v;
        long run;
        if (k == 0 || k >= sizeof tok - 2) goto bad;
        if (*s == 'z') {
            memcpy(tok, s + 1, k - 1);
            tok[k - 1] = 0;
            if (parse_int(tok, 1, P.rx_want - P.rx_n, &run)) goto bad;
            while (run-- > 0) P.w[P.rx_n++] = 0;
        } else {
            tok[0] = '0'; tok[1] = 'x';
            memcpy(tok + 2, s, k);
            tok[k + 2 < sizeof tok ? k + 2 : sizeof tok - 1] = 0;
            if (k > 8 || P.rx_n >= P.rx_want || parse_ulong(tok, &v) || v > 0xffffffffUL) goto bad;
            P.w[P.rx_n++] = (int32_t)(uint32_t)v;
        }
        s += k;
        while (*s == ' ') s++;
    }
    return;
bad:
    g80_log("popup %u: bad data", seq);
    P.rx_want = 0;
}

void popup_show(unsigned seq)
{
    int whole = P.rx_want && seq == P.rx_seq && P.rx_n == P.rx_want;
    P.rx_want = 0;
    if (whole) show();
    else g80_log("popup %u: incomplete, not shown", seq);
}

/* ---------------------------------------------------------------- where things are */

typedef struct geo { double x, y, w, h, bx, by, bw, bh, gap; } geo;

/* The factory box: 1062 px wide, centred, 272 px high for one or two buttons; higher for more buttons or a
 * long text. Without buttons only as high as its message needs. */
static void geometry(geo *g)
{
    size_t len = 0, lines = 1;
    const char *s;
    double h, need;
    for (s = P.text; *s; s++) {
        if (((unsigned char)*s & 0xc0) != 0x80) len++;
        if (*s == '\n') lines++;
    }
    need = 60.0 + 34.0 * (double)(len / (P.nbtn ? 44 : 62) + lines) + (P.title[0] ? 60 : 0) + (P.check ? 72 : 0);
    h = P.nbtn == 0 ? 150 : P.nbtn <= 2 ? 272 : P.nbtn * 128 + 16;
    if (need > h) h = need;
    if (h > 580) h = 580;
    g->x = 109; g->w = 1062; g->h = h; g->y = (L_H - h) / 2;
    if (g->y < 20) g->y = 20;
    g->gap = 14;
    g->bw = 270;
    g->bx = g->x + g->w - g->bw - g->gap;
    g->by = g->y + g->gap;
    g->bh = P.nbtn ? (h - (P.nbtn + 1) * g->gap) / P.nbtn : 0;
}

static void check_rect(const geo *g, double *x, double *y, double *w, double *h)
{
    *x = g->x + 40; *w = (P.nbtn ? g->bx : g->x + g->w) - *x - 24; *h = 60; *y = g->y + g->h - *h - 16;
}

static int hit(int x, int y)
{
    geo g;
    int i;
    double cx, cy, cw, ch;
    geometry(&g);
    if (x < g.x || x >= g.x + g.w || y < g.y || y >= g.y + g.h) return HIT_OUTSIDE;
    for (i = 0; i < P.nbtn; i++) {
        double by = g.by + i * (g.bh + g.gap);
        if (x >= g.bx && x < g.bx + g.bw && y >= by && y < by + g.bh) return P.off[i] ? HIT_NONE : i;
    }
    if (P.check) {
        check_rect(&g, &cx, &cy, &cw, &ch);
        if (x >= cx && x < cx + cw && y >= cy && y < cy + ch) return HIT_CHECK;
    }
    return HIT_NONE;
}

void popup_draw(cairo_t *cr)
{
    geo g;
    int i;
    double tx, ty, tw, th;
    cairo_pattern_t *pt;
    geometry(&g);
    cairo_rectangle(cr, 0, 0, L_W, L_H);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
    cairo_fill(cr);
    g80_round_rect(cr, g.x, g.y, g.w, g.h, 10);
    pt = cairo_pattern_create_linear(0, g.y, 0, g.y + g.h);
    cairo_pattern_add_color_stop_rgb(pt, 0, 0.09, 0.26, 0.42);
    cairo_pattern_add_color_stop_rgb(pt, 1, 0.04, 0.12, 0.20);
    cairo_set_source(cr, pt);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(pt);
    g80_set_color(cr, 0x7ea6cfffu);
    cairo_set_line_width(cr, 3);
    cairo_stroke(cr);
    tx = g.x + 50; ty = g.y + 20; th = g.h - 40;
    tw = (P.nbtn ? g.bx : g.x + g.w) - tx - (P.nbtn ? 30 : 50);
    if (P.title[0]) {
        g80_text_box(cr, G80_FONT_BOLD, 36, 26, tx, ty, tw, 50, P.nbtn ? G80_ALIGN_LEFT : G80_ALIGN_CENTER, G80_COL_TEXT, P.title);
        ty += 60; th -= 60;
    }
    if (P.check) {
        double x, y, w, h;
        check_rect(&g, &x, &y, &w, &h);
        th -= 72;
        g80_round_rect(cr, x + 10, y + 12, 36, 36, 6);
        g80_set_color(cr, P.down == HIT_CHECK ? G80_COL_PRESSED : G80_COL_PANEL);
        cairo_fill_preserve(cr);
        g80_set_color(cr, G80_COL_TEXT);
        cairo_set_line_width(cr, 3);
        cairo_stroke(cr);
        if (P.checked) {
            cairo_move_to(cr, x + 18, y + 30);
            cairo_line_to(cr, x + 26, y + 39);
            cairo_line_to(cr, x + 40, y + 20);
            cairo_set_line_width(cr, 5);
            cairo_stroke(cr);
        }
        g80_text_box(cr, G80_FONT_REGULAR, 28, 20, x + 62, y, w - 70, h, G80_ALIGN_LEFT, G80_COL_TEXT, P.checktext);
        if (P.focus == HIT_CHECK) g80_focus_ring(cr, x, y, w, h, 10);
    }
    g80_text_box(cr, G80_FONT_REGULAR, 34, 22, tx, ty, tw, th, P.nbtn ? G80_ALIGN_LEFT : G80_ALIGN_CENTER, G80_COL_TEXT, P.text);
    for (i = 0; i < P.nbtn; i++) {
        g80_button b;
        memset(&b, 0, sizeof b);
        b.x = g.bx; b.y = g.by + i * (g.bh + g.gap); b.w = g.bw; b.h = g.bh;
        b.label = P.label[i];
        b.focused = P.focus == i;
        b.pressed = P.down == i;
        b.disabled = P.off[i];
        b.fill = 0x1a5a94ffu;
        g80_button_draw(cr, &b, 34);
    }
}

/* ---------------------------------------------------------------- input, time */

/* move: the jog walks over the buttons that work, then the checkbox. */
static void move(int d)
{
    int order[POP_BTNS + 1], n = 0, i, at = 0;
    for (i = 0; i < P.nbtn; i++) if (!P.off[i]) order[n++] = i;
    if (P.check) order[n++] = HIT_CHECK;
    if (!n) return;
    for (i = 0; i < n; i++) if (order[i] == P.focus) at = i;
    at += d;
    if (at < 0) at = 0;
    if (at > n - 1) at = n - 1;
    if (order[at] != P.focus) { P.focus = order[at]; request_redraw(); }
}

void popup_key(const keyev *k)
{
    if (k->status != G80_PRESS) return;
    switch (k->key) {
    case G80_KEY_JOG: move(k->n); break;
    case G80_KEY_UP: case G80_KEY_LEFT: move(-1); break;
    case G80_KEY_DOWN: case G80_KEY_RIGHT: move(1); break;
    case G80_KEY_PUSH: case G80_KEY_TUNE_PUSH:
        if (now_ms() >= P.t_shown + T_GUARD_MS) pick(P.focus);
        break;
    case G80_KEY_BACK:               /* the car takes BACK itself and closes the pop-up; if it ever does not: */
        answer(ANS_NONE);
        popup_hide("back");
        break;
    default: break;                  /* MENU and the rest do nothing, as over the factory apps */
    }
}

void popup_pointer(int kind, int x, int y)
{
    int t = hit(x, y), was;
    if (kind == WEV_DOWN) {
        P.down = now_ms() >= P.t_shown + T_GUARD_MS ? t : HIT_NONE;
        request_redraw();
    } else if (kind == WEV_UP) {
        was = P.down;
        P.down = HIT_NONE;
        request_redraw();
        if (was == HIT_NONE || t != was) return;
        if (t != HIT_OUTSIDE) pick(t);
        else if (P.outside) {
            answer(ANS_OUTSIDE);
            if (!P.keep) popup_hide("touch outside");
        }
    }
}

uint64_t popup_timers(uint64_t now)
{
    if (!G.popup || !P.t_end) return UINT64_MAX;
    if (now < P.t_end) return P.t_end;
    P.t_end = 0;
    if (!P.keep) answer(ANS_TIMEOUT);
    popup_hide("time");
    return UINT64_MAX;
}
