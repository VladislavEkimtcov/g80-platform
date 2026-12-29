/* switcher.c: hold MENU = switch between the apps used last (spec 30 §5.6, launcher 1.14.0).
 *
 * The first card is always "Apps Launcher", our own grid (SWITCH_HOME). The apps follow in the order in which they were first opened
 * since the launcher started: a card never moves (1.20.0). How recently an app was used decides only whether it is listed, and which
 * card is chosen at first.
 *
 * Inside Apps the launcher times MENU itself, press to release: short = what MENU did before, now on its release; held for
 * T_HOLD_MS = the switcher. On the car's own screens MENU never comes here: there the button helper tells a hold
 * (keydev.c, "menu hold").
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
    struct { char id[33]; unsigned used; } app[L_MAX_APPS];   /* apps that were in front, the first one first; used: a count */
    int n;
    unsigned uses;
    int down;                         /* MENU is down and may still become a hold */
    uint64_t t_down;
    int unreleased;                   /* a press whose release has not come */
    int swallow;                      /* the release of a hold */
    int deaf;                         /* releases do not reach us: MENU acts on its press, no holds */
    char sel[33];                     /* an app, or HOME_ID */
    int prev;                         /* the screen to go back to */
    int from_car, leaving;
    uint64_t t_end;                   /* from_car: the front must have come; leaving: the car must have gone */
} S;

#define HOME_ID "(apps)"              /* no app can be called that */

void switch_used(const char *id)
{
    int i, k, old = 0;
    for (i = 0; i < S.n && strcmp(S.app[i].id, id); i++) {}
    if (i == L_MAX_APPS) {            /* full (cards were changed): the one not used for the longest time goes */
        for (k = 1; k < S.n; k++) if (S.app[k].used < S.app[old].used) old = k;
        memmove(&S.app[old], &S.app[old + 1], (size_t)(S.n - old - 1) * sizeof S.app[0]);
        i = --S.n;
    }
    if (i == S.n) snprintf(S.app[S.n++].id, sizeof S.app[0].id, "%s", id);
    S.app[i].used = ++S.uses;
}

int switch_running(const manifest *m)
{
    return (G.app.active && !strcmp(G.app.m.id, m->id)) || (G.side.active && !strcmp(G.side.m.id, m->id)) || svc_alive(m->id, m->root);
}

/* Among the last RECENT used? */
static int recent(int i)
{
    int k, later = 0;
    for (k = 0; k < S.n; k++) later += S.app[k].used > S.app[i].used;
    return later < RECENT;
}

int switch_list(int *idx)
{
    int i, k, n = 0;
    idx[n++] = SWITCH_HOME;
    for (i = 0; i < S.n; i++) {
        for (k = 0; k < G.napps && strcmp(G.apps[k].id, S.app[i].id); k++) {}
        if (k < G.napps && (recent(i) || switch_running(&G.apps[k]))) idx[n++] = k;
    }
    return n;
}

static const char *card_id(int k) { return k == SWITCH_HOME ? HOME_ID : G.apps[k].id; }

int switch_sel(const int *idx, int n)
{
    int i;
    for (i = 0; i < n; i++) if (!strcmp(card_id(idx[i]), S.sel)) return i;
    return 0;
}

static int app_in_front(void) { return G.app.active && !G.app.parked; }

static void sel_set(int k) { snprintf(S.sel, sizeof S.sel, "%s", card_id(k)); request_redraw(); }

/* The card chosen at first: the app used last, but not the one in front; none = Apps Launcher. */
static int first_choice(const int *idx, int n)
{
    int i, k, best = SWITCH_HOME;
    unsigned used = 0;
    for (i = 1; i < n; i++) {
        if (G.fg && app_in_front() && !strcmp(G.app.m.id, G.apps[idx[i]].id)) continue;
        for (k = 0; k < S.n && strcmp(S.app[k].id, G.apps[idx[i]].id); k++) {}
        if (k < S.n && S.app[k].used > used) { used = S.app[k].used; best = idx[i]; }
    }
    return best;
}

void switch_move(int d)
{
    int idx[SWITCH_MAX], n = switch_list(idx), i;
    if (S.leaving) return;
    i = switch_sel(idx, n) + d;
    sel_set(idx[i < 0 ? 0 : i > n - 1 ? n - 1 : i]);
}

void switch_open(const char *why)
{
    int idx[SWITCH_MAX], n = switch_list(idx);
    if (G.quitting || G.popup || G.screen == SCR_OFF || G.screen == SCR_SWITCH || media_pending()) {
        g80_log("switcher: not now (%s)", why);
        return;
    }
    g80_log("switcher: open (%s), %d apps", why, n - 1);
    trace("switch-open %s", why);
    S.prev = G.screen == SCR_SETTINGS || G.screen == SCR_SERVICES ? G.screen : SCR_GRID;
    S.from_car = !G.fg;
    S.leaving = 0;
    S.t_end = now_ms() + T_FRONT_MS;
    sel_set(first_choice(idx, n));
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

/* "Apps Launcher": the app in front is left as by Minimize or Close, and the grid comes. */
static void pick_home(void)
{
    if (S.leaving || media_pending()) return;
    g80_log("switcher: Apps Launcher");
    trace("switch-pick %s", HOME_ID);
    if (app_in_front() && G.app.m.resident) host_park("switched to Apps Launcher");
    else if (app_in_front()) host_close("switched to Apps Launcher", 0, 2000, 4000);
    ui_set_screen(SCR_GRID);
}

static void pick_app(int k)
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

void switch_pick(int k)
{
    if (k == SWITCH_HOME) pick_home();
    else pick_app(k);
}

void switch_push(void)
{
    int idx[SWITCH_MAX], n = switch_list(idx);
    switch_pick(idx[switch_sel(idx, n)]);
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
