/* demo.c — small libg80app demo: buttons, a jog list, wrapped text, a toast, keys, a timer, a save file.
 * Used by the SDK tests (headless + fd 3), the launcher agent's tests and the integrator in the emulator.
 *
 * Behaviour (tests depend on it):
 *   main screen: buttons [Toast] [Count +1] [List] (jog / tilts move focus, push or tap activates).
 *     Count +1 -> title "count <n>". Toast -> toast "Hello from the demo" for 2 s. List -> list screen.
 *     BACK on main -> g80_back_unhandled (the launcher closes the app).
 *   list screen: 12 rows, jog moves focus, push/tap -> title "picked <row>"; BACK -> main (handled).
 *   MENU press -> title "ticks=<n>" (n = 1 s timer ticks, timer stops in the background).
 *   SEEK+ press -> title "lang=<code>".  TUNE press -> g80_want_fg + title "want-fg".
 *   on_quit -> save/demo.json {"count": n} (atomic).
 */
#include "g80app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCR_MAIN, SCR_LIST };
#define NROWS 12

typedef struct {
    int screen;
    int focus;        /* main: 0..2 */
    int row;          /* list focus */
    int count;
    int ticks;
    int pressed;      /* main button under the finger, -1 none */
} demo;

static g80_button main_buttons(const demo *d, int i)
{
    static const char *labels[3] = { "Toast", "Count +1", "List" };
    g80_button b;
    memset(&b, 0, sizeof b);
    b.x = 100 + i * 370;
    b.y = 360;
    b.w = 340;
    b.h = 120;
    b.label = labels[i];
    b.focused = (d->focus == i);
    b.pressed = (d->pressed == i);
    return b;
}

static void draw(g80_app *a, cairo_t *cr, void *ud)
{
    demo *d = ud;
    g80_fill_background(cr, G80_APP_W, G80_APP_H);
    int ru = strcmp(g80_lang(a), "ru") == 0;
    if (d->screen == SCR_MAIN) {
        g80_text(cr, G80_FONT_BOLD, 44, 100, 90, G80_COL_TEXT, ru ? "Демо libg80app" : "libg80app demo");
        char s[128];
        snprintf(s, sizeof s, ru ? "Счёт: %d   Тики: %d" : "Count: %d   Ticks: %d", d->count, d->ticks);
        g80_text(cr, G80_FONT_REGULAR, 32, 100, 150, G80_COL_TEXT2, s);
        g80_text_box(cr, G80_FONT_REGULAR, 30, 20, 100, 180, 1080, 150, G80_ALIGN_LEFT, G80_COL_TEXT,
                     ru ? "Поверните джойстик, чтобы выбрать кнопку, и нажмите его. Кнопка НАЗАД закрывает демо."
                        : "Turn the jog dial to pick a button and push it. BACK closes the demo.");
        for (int i = 0; i < 3; i++) {
            g80_button b = main_buttons(d, i);
            g80_button_draw(cr, &b, 34);
        }
    } else {
        g80_text(cr, G80_FONT_BOLD, 40, 100, 70, G80_COL_TEXT, ru ? "Список" : "List");
        int first = d->row - 2;
        if (first < 0) first = 0;
        if (first > NROWS - 5) first = NROWS - 5;
        for (int i = 0; i < 5; i++) {
            int r = first + i;
            double y = 100 + i * 104;
            g80_round_rect(cr, 100, y, 1080, 96, 14);
            g80_set_color(cr, G80_COL_PANEL);
            cairo_fill(cr);
            char s[64];
            snprintf(s, sizeof s, ru ? "Строка %d" : "Row %d", r + 1);
            g80_text(cr, G80_FONT_REGULAR, 34, 130, y + 60, G80_COL_TEXT, s);
            if (r == d->row) g80_focus_ring(cr, 100, y, 1080, 96, 14);
        }
    }
}

static void activate(g80_app *a, demo *d, int i)
{
    char t[64];
    if (i == 0) g80_toast(a, "Hello from the demo", 2000);
    if (i == 1) { d->count++; snprintf(t, sizeof t, "count %d", d->count); g80_set_title(a, t); }
    if (i == 2) { d->screen = SCR_LIST; d->row = 0; }
    g80_redraw(a);
}

static void pick_row(g80_app *a, demo *d)
{
    char t[64];
    snprintf(t, sizeof t, "picked %d", d->row + 1);
    g80_set_title(a, t);
    g80_redraw(a);
}

static void on_key(g80_app *a, g80_key k, g80_keystate st, int n, void *ud)
{
    demo *d = ud;
    char t[64];
    if (st != G80_PRESS) return;
    switch (k) {
    case G80_KEY_BACK:
        if (d->screen == SCR_LIST) { d->screen = SCR_MAIN; g80_redraw(a); }
        else g80_back_unhandled(a);
        return;
    case G80_KEY_MENU:
        snprintf(t, sizeof t, "ticks=%d", d->ticks);
        g80_set_title(a, t);
        return;
    case G80_KEY_SEEK_NEXT:
        snprintf(t, sizeof t, "lang=%s", g80_lang(a));
        g80_set_title(a, t);
        return;
    case G80_KEY_TUNE:
        g80_want_fg(a);
        g80_set_title(a, "want-fg");
        return;
    default:
        break;
    }
    int delta = 0;
    if (k == G80_KEY_JOG) delta = n;
    if (k == G80_KEY_RIGHT || k == G80_KEY_DOWN) delta = 1;
    if (k == G80_KEY_LEFT || k == G80_KEY_UP) delta = -1;
    if (d->screen == SCR_MAIN) {
        if (delta) {
            d->focus += delta;
            if (d->focus < 0) d->focus = 0;
            if (d->focus > 2) d->focus = 2;
            g80_redraw(a);
        } else if (k == G80_KEY_PUSH) activate(a, d, d->focus);
    } else {
        if (delta) {
            d->row += delta;
            if (d->row < 0) d->row = 0;
            if (d->row > NROWS - 1) d->row = NROWS - 1;
            g80_redraw(a);
        } else if (k == G80_KEY_PUSH) pick_row(a, d);
    }
}

static void on_pointer(g80_app *a, g80_ptr kind, int x, int y, void *ud)
{
    demo *d = ud;
    int was = d->pressed;
    d->pressed = -1;
    if (d->screen == SCR_MAIN && kind != G80_PTR_UP)
        for (int i = 0; i < 3; i++) {
            g80_button b = main_buttons(d, i);
            if (g80_button_hit(&b, x, y)) d->pressed = i;
        }
    if (was != d->pressed) g80_redraw(a);
}

static void on_tap(g80_app *a, int x, int y, void *ud)
{
    demo *d = ud;
    if (d->screen == SCR_MAIN) {
        for (int i = 0; i < 3; i++) {
            g80_button b = main_buttons(d, i);
            if (g80_button_hit(&b, x, y)) { d->focus = i; activate(a, d, i); }
        }
    } else {
        int first = d->row - 2;
        if (first < 0) first = 0;
        if (first > NROWS - 5) first = NROWS - 5;
        if (x >= 100 && x < 1180 && y >= 100 && y < 100 + 5 * 104 && (y - 100) % 104 < 96) {
            d->row = first + (y - 100) / 104;
            pick_row(a, d);
        }
    }
}

static void tick(g80_app *a, void *ud)
{
    demo *d = ud;
    d->ticks++;
    g80_redraw(a);
}

static void on_lang(g80_app *a, const char *lang, void *ud)
{
    (void)lang;
    (void)ud;
    g80_redraw(a);
}

static void on_quit(g80_app *a, void *ud)
{
    demo *d = ud;
    char path[512], buf[64];
    if (g80_save_path(a, "demo.json", path, sizeof path)) {
        int n = snprintf(buf, sizeof buf, "{\"count\": %d}\n", d->count);
        g80_write_atomic(path, buf, (size_t)n);
    }
    g80_log("demo quit: count=%d ticks=%d", d->count, d->ticks);
}

int main(int argc, char **argv)
{
    g80_app *a = g80_init(&argc, argv, "demo");
    if (!a) return 1;
    demo d;
    memset(&d, 0, sizeof d);
    d.pressed = -1;
    char path[512];
    if (g80_save_path(a, "demo.json", path, sizeof path)) {
        size_t len;
        char *txt = g80_read_file(path, 4096, &len);
        if (txt) {
            g80j *j = g80j_parse(txt, len, NULL, 0);
            d.count = (int)g80j_getn(j, "count", 0);
            g80j_free(j);
            free(txt);
        }
    }
    g80_timer_add(a, 1000, 1000, 0, tick, &d);
    g80_callbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_draw = draw;
    cb.on_key = on_key;
    cb.on_pointer = on_pointer;
    cb.on_tap = on_tap;
    cb.on_lang = on_lang;
    cb.on_quit = on_quit;
    return g80_run(a, &cb, &d);
}
