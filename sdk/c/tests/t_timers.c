/* t_timers.c — headless test app for timer ordering on the virtual clock (spec 20 §9).
 * At start: one-shots at 300, 100, 200 ms (added in that order), a repeating 250 ms timer, and a
 * G80_TIMER_BG one-shot at 1000 ms. Each firing appends "<name>@<now>" to a trace; MENU press sets the
 * title to the trace (last 60 chars), PUSH press cancels the repeating timer. */
#include "g80app.h"

#include <stdio.h>
#include <string.h>

static char trace[4096];
static int rep_id;

typedef struct { const char *name; } tag;

static void fired(g80_app *a, void *ud)
{
    const tag *t = ud;
    char s[64];
    snprintf(s, sizeof s, "%s%s@%llu", trace[0] ? " " : "", t->name, (unsigned long long)g80_now_ms(a));
    if (strlen(trace) + strlen(s) < sizeof trace) strcat(trace, s);
}

static void on_key(g80_app *a, g80_key k, g80_keystate st, int n, void *ud)
{
    if (st != G80_PRESS) return;
    if (k == G80_KEY_MENU) {
        size_t l = strlen(trace);
        g80_set_title(a, l > 60 ? trace + l - 60 : trace);
    }
    if (k == G80_KEY_PUSH) g80_timer_cancel(a, rep_id);
    if (k == G80_KEY_BACK) g80_back_unhandled(a);
}

static void on_draw(g80_app *a, cairo_t *cr, void *ud)
{
    g80_fill_background(cr, G80_APP_W, G80_APP_H);
    g80_text_box(cr, G80_FONT_REGULAR, 30, 20, 40, 40, 1200, 540, G80_ALIGN_LEFT, G80_COL_TEXT, trace);
}

int main(int argc, char **argv)
{
    static tag t300 = { "c" }, t100 = { "a" }, t200 = { "b" }, rep = { "r" }, bgt = { "bg" };
    g80_app *a = g80_init(&argc, argv, "ttimers");
    if (!a) return 1;
    g80_timer_add(a, 300, 0, 0, fired, &t300);
    g80_timer_add(a, 100, 0, 0, fired, &t100);
    g80_timer_add(a, 200, 0, 0, fired, &t200);
    rep_id = g80_timer_add(a, 250, 250, 0, fired, &rep);
    g80_timer_add(a, 1000, 0, G80_TIMER_BG, fired, &bgt);
    g80_callbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_key = on_key;
    cb.on_draw = on_draw;
    return g80_run(a, &cb, NULL);
}
