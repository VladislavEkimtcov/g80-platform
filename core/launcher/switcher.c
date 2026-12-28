/* switcher.c: hold MENU = switch between the apps used last (spec 30 §5.6, launcher 1.14.0).
 *
 * Inside Apps the launcher times MENU itself, press to release: short = what MENU did before, now on its release; held for
 * T_HOLD_MS = the switcher. On the car's own screens MENU never comes here: there the button helper tells a hold
 * (keydev.c, "menu hold"), and only while "Hold Menu for app switch" is on in Settings (G.hold_menu).
 * The open app is hidden meanwhile as under its app menu. Drawing and touch: ui.c. */
#include <stdio.h>
#include <string.h>

#include "launcher.h"
#include "g80app.h"

#define T_HOLD_MS   500
#define T_FRONT_MS  3000              /* asked for the front from a car's screen: no longer than this */
#define T_LEAVE_MS  1000              /* asked the car to go back to its own screen: then close by ourselves */
#define RECENT      6                 /* apps that do not run are listed only among the last so many */

static struct {
    char mru[L_MAX_APPS][33];         /* apps that were in front, the last one first */
    int n;
    int down;                         /* MENU is down and may still become a hold */
    uint64_t t_down;
    int unreleased;                   /* a press whose release has not come */
    int swallow;                      /* the release of a hold */
    int deaf;                         /* releases do not reach us: MENU acts on its press, no holds */
    char sel[33];
    int prev;                         /* the screen to go back to */
    int from_car, leaving;
    uint64_t t_end;                   /* from_car: the front must have come; leaving: the car must have gone */
} S;

void switch_used(const char *id)
{
    char me[33];
    int i;
    snprintf(me, sizeof me, "%s", id);
    for (i = 0; i < S.n && strcmp(S.mru[i], me); i++) {}
    if (i == S.n && S.n < L_MAX_APPS) S.n++;
    if (i >= L_MAX_APPS) i = L_MAX_APPS - 1;
    memmove(S.mru[1], S.mru[0], (size_t)i * sizeof S.mru[0]);
    snprintf(S.mru[0], sizeof S.mru[0], "%s", me);
}

int switch_running(const manifest *m)
{
    return (G.app.active && !strcmp(G.app.m.id, m->id)) || (G.side.active && !strcmp(G.side.m.id, m->id)) || svc_alive(m->id, m->root);
}

int switch_list(int *idx, int max)
{
    int i, k, n = 0;
    for (i = 0; i < S.n && n < max; i++) {
        for (k = 0; k < G.napps && strcmp(G.apps[k].id, S.mru[i]); k++) {}
        if (k < G.napps && (i < RECENT || switch_running(&G.apps[k]))) idx[n++] = k;
    }
    return n;
}

int switch_sel(const int *idx, int n)
{
    int i;
    for (i = 0; i < n; i++) if (!strcmp(G.apps[idx[i]].id, S.sel)) return i;
    return 0;
}

static int app_in_front(void) { return G.app.active && !G.app.parked; }

static void sel_set(int k) { snprintf(S.sel, sizeof S.sel, "%s", G.apps[k].id); request_redraw(); }

void switch_move(int d)
{
    int idx[L_MAX_APPS], n = switch_list(idx, L_MAX_APPS), i;
    if (!n || S.leaving) return;
    i = switch_sel(idx, n) + d;
    sel_set(idx[i < 0 ? 0 : i > n - 1 ? n - 1 : i]);
}

void switch_open(const char *why)
{
    int idx[L_MAX_APPS], n = switch_list(idx, L_MAX_APPS);
    if (G.quitting || G.popup || G.screen == SCR_OFF || G.screen == SCR_SWITCH || media_pending()) {
        g80_log("switcher: not now (%s)", why);
        return;
    }
    if (!n) {                         /* nothing was open yet: the grid is the place to choose */
        if (!G.fg) shell_send("want-fg");
        else ui_toast("No app to switch to yet", 3000);
        return;
    }
    g80_log("switcher: open (%s), %d apps", why, n);
    trace("switch-open %s", why);
    S.prev = G.screen == SCR_SETTINGS ? SCR_SETTINGS : SCR_GRID;
    S.from_car = !G.fg;
    S.leaving = 0;
    S.t_end = now_ms() + T_FRONT_MS;
    sel_set(idx[G.fg && app_in_front() && n > 1 ? 1 : 0]);
    host_cover();
    ui_set_screen(SCR_SWITCH);
    if (!G.fg) shell_send("want-fg");
}

static void cancel(const char *why)
{
    if (G.screen != SCR_SWITCH) return;
    g80_log("switcher: closed (%s)", why);
    trace("switch-close %s", why);
    if (app_in_front()) host_menu_back(why);
    else ui_set_screen(S.prev);
}

/* BACK, MENU, a tap outside: to the app or grid under it. Opened over a screen of the car's: off the screen
 * (the car goes to its home screen, docs/33 §9); its "bg" closes the switcher, so that the app does not come up in between. */
void switch_back(const char *why)
{
    if (!S.from_car || !G.fg || S.leaving) { cancel(why); return; }
    S.leaving = 1;
    S.t_end = now_ms() + T_LEAVE_MS;
    shell_send("back");
}

void switch_pick(int k)
{
    manifest *m = &G.apps[k];
    char buf[96];
    long mb = host_free_mb();
    int runs = (G.app.active && !strcmp(G.app.m.id, m->id)) || host_on_side(m->id, m->root);
    if (S.leaving || media_pending()) return;
    if (!runs && app_in_front() && mb >= 0 && mb < m->min_free_mb) {   /* known before the open one is closed for it */
        snprintf(buf, sizeof buf, "Not enough memory for %s", m->name);
        ui_toast(buf, 3000);
        return;
    }
    g80_log("switcher: %s", m->id);
    trace("switch-pick %s", m->id);
    if (app_in_front() && !strcmp(G.app.m.id, m->id)) { host_menu_back("picked"); return; }
    if (app_in_front() && G.app.m.resident) host_park("switched to another app");
    else if (app_in_front()) host_close("switched to another app", 0, 2000, 4000);
    ui_set_screen(SCR_GRID);
    ui_focus_id(m->id);
    settings_save();
    host_open(k);
}

void switch_push(void)
{
    int idx[L_MAX_APPS], n = switch_list(idx, L_MAX_APPS);
    if (n) switch_pick(idx[switch_sel(idx, n)]);
    else cancel("no app left");
}

void switch_drop(void) { S.down = S.unreleased = S.swallow = 0; }

void switch_bg(void)
{
    switch_drop();
    cancel("another screen came");
}

/* 1 = the key goes no further. */
int switch_key(const keyev *k)
{
    keyev p;
    memset(&p, 0, sizeof p);
    p.key = G80_KEY_MENU;
    p.status = G80_PRESS;
    if (k->key != G80_KEY_MENU) {
        if (S.down && k->status == G80_PRESS) { S.down = 0; deliver_key(&p); }   /* another key: no hold any more */
        return 0;
    }
    if (k->status == G80_PRESS) {
        if (S.unreleased && !S.deaf) {
            S.deaf = 1;
            g80_log("switcher: MENU comes without its release: it acts on the press, no hold");
        }
        if (S.deaf || G.screen == SCR_OFF) return 0;
        S.unreleased = 1;
        S.swallow = 0;
        if (G.screen == SCR_SWITCH) return 0;
        S.down = 1;
        S.t_down = now_ms();
        return 1;
    }
    if (k->status == G80_LONG) {      /* the car's own word for it, if it is quicker than our clock */
        if (S.down) S.t_down = now_ms() - T_HOLD_MS;
        return S.down || S.swallow;
    }
    S.unreleased = 0;
    if (S.swallow) { S.swallow = 0; return 1; }
    if (S.down) {
        S.down = 0;
        if (k->status == G80_CANCEL) return 1;
        deliver_key(&p);
    }
    return 0;
}

uint64_t switch_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    if (S.down) {
        if (now >= S.t_down + T_HOLD_MS) {
            S.down = 0;
            S.swallow = 1;
            switch_open("held");
        } else next = S.t_down + T_HOLD_MS;
    }
    if (G.screen == SCR_SWITCH && (S.leaving || (S.from_car && !G.fg))) {
        if (now >= S.t_end) cancel(S.leaving ? "back" : "the front did not come");
        else if (S.t_end < next) next = S.t_end;
    }
    return next;
}

const char *switch_selected(void) { return G.screen == SCR_SWITCH ? S.sel : "none"; }
