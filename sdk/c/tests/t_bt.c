/* t_bt.c: the car's Bluetooth by the SDK (g80_bt, on_bt, g80_bt_open): finds, pairs and connects the OBD dongle, says "ATI", puts what comes back
 * into its title and its log; again each time it comes to the front. For test_sdk.py and tests/emulator_bt.sh. */
#include "g80app.h"
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char state[120] = "not asked", addr[13];
static int line = -1;

static void show(g80_app *a, const char *t)
{
    snprintf(state, sizeof state, "%s", t);
    g80_set_title(a, t);
    g80_log("bt: %s", t);
    g80_redraw(a);
}

static void draw(g80_app *a, cairo_t *cr, void *ud)
{
    (void)a, (void)ud;
    g80_fill_background(cr, G80_APP_W, G80_APP_H);
    g80_text(cr, G80_FONT_REGULAR, 40, 80, 300, G80_COL_TEXT, state);
}

static void ask(g80_app *a) { if (g80_bt_there(a)) g80_bt(a, "on"); }

static void on_bt(g80_app *a, const char *l, void *ud)
{
    char b[64], t[100];
    int n;
    (void)ud;
    if (!strncmp(l, "log ", 4)) return;
    if (!strcmp(l, "ready")) g80_bt(a, "search 20");
    else if (!strncmp(l, "found ", 6)) { if (strstr(l, " OBD")) snprintf(addr, sizeof addr, "%.12s", l + 6); }
    else if (!strcmp(l, "done search ok") && addr[0]) { snprintf(t, sizeof t, "pair %s auto", addr); g80_bt(a, t); }
    else if (!strcmp(l, "done pair ok")) { snprintf(t, sizeof t, "connect %s", addr); g80_bt(a, t); }
    else if (!strncmp(l, "done connect ok ", 16)) {
        line = g80_bt_open(l + 16);
        struct pollfd p = { line, POLLIN, 0 };
        n = line >= 0 && write(line, "ATI\r", 4) == 4 && poll(&p, 1, 3000) == 1 ? (int)read(line, b, sizeof b) : 0;
        snprintf(t, sizeof t, "got %.*s", n > 3 ? 3 : 0, b);
        show(a, t);
    } else {
        if (line >= 0 && !strncmp(l, "gone", 4)) { close(line); line = -1; }
        show(a, l);
    }
}

static void on_fg(g80_app *a, void *ud) { (void)ud; ask(a); }

int main(int argc, char **argv)
{
    g80_callbacks cb;
    g80_app *a = g80_init(&argc, argv, "tbt");
    if (!a) return 1;
    memset(&cb, 0, sizeof cb);
    cb.on_draw = draw;
    cb.on_bt = on_bt;
    cb.on_fg = on_fg;
    ask(a);
    return g80_run(a, &cb, NULL);
}
