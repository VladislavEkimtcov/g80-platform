/* launcher.h — internal declarations shared by the g80launcher sources (spec apps/specs/30_launcher.md).
 *
 * The launcher is single-threaded; all state lives in the one global `G` (launcher.c). Modules:
 *   shellproto.c  line channels (non-blocking, bounded) + g80shell/1 and key-line parsing
 *   manifest.c    app.json loading and validation
 *   media.c       the media roots (SD card, USB sticks), rw while apps run, card pulled (spec 70)
 *   host.c        spawning, the g80app/1 conversation, closing, reaping
 *   appop.c       wipe an app's data / uninstall it, and the facts of its info page (spec 30 §5.4)
 *   svc.c         services: an app's companion process started at boot, g80svc/1 (spec 30 §10)
 *   audio.c       which app may use the car's sound: music, speech, a talk (spec 30 §11)
 *   keys.c        SEEK for the app that has the music, the wheel's other buttons for who asks (spec 30 §12)
 *   keydev.c      "g80launcher --keys": the process that holds the button device for keys.c
 *   bt.c          the car's Bluetooth for the app on the screen (spec 30 §13)
 *   btdev.c       "g80launcher --bt": the process that has the Bluetooth module for bt.c
 *   ui.c          drawing and input on the launcher's own screens
 *   switcher.c    hold MENU: switch between the apps used last (spec 30 §5.6)
 *   popup.c       the car's own pop-ups, drawn over whatever is open (spec 30 §5.3)
 *   launcher.c    main, the poll loop, timers, modes, the headless script
 */
#ifndef G80_LAUNCHER_H
#define G80_LAUNCHER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <poll.h>
#include <cairo/cairo.h>

#include "win.h"

#define L_VERSION      "1.24.0"
#define L_W            1280
#define L_H            720
#define L_HDR_H        93
#define L_MAX_APPS     64
#define L_MAX_PROBLEMS 64
#define L_PROBLEM_LEN  128
#define L_MAX_LINE     4096          /* protocol line limit (bytes, without '\n') */
#define L_OUTBUF_MAX   (64 * 1024)   /* per-channel bounded out-buffer */
#define L_MAX_CLOSING  8
#define L_MAX_MEDIA    8
#define L_MP_LEN       256
#define L_MAX_SVC      8             /* services running or waiting at a time (spec 30 §10) */

/* ---------------------------------------------------------------- line channels (shellproto.c) */
typedef struct chan {
    int fd;                          /* -1 = none / closed */
    char in[L_MAX_LINE + 1];
    size_t inlen;
    int discarding;                  /* inside an over-long line: drop bytes up to the next '\n' */
    char *out;
    size_t outlen, outcap;
    int eof;                         /* peer closed or read error */
} chan;

typedef void (*chan_line_fn)(void *ud, const char *line);

/* Init a channel on fd (set O_NONBLOCK + FD_CLOEXEC). fd may be -1 (inert channel). */
void chan_init(chan *c, int fd);
/* Close the fd and free buffers; the channel becomes inert. */
void chan_close(chan *c);
/* Read what is available (bounded number of reads), call fn for each complete, validated line.
 * Returns 0, or -1 on EOF/error (c->eof set). */
int  chan_read(chan *c, chan_line_fn fn, void *ud);
/* Queue one line (a '\n' is appended) and try to flush without blocking. Returns 0, or -1 if the line
 * was dropped (invalid, channel closed, or the 64 KB out-buffer would overflow). */
int  chan_send(chan *c, const char *line);
/* Flush queued bytes without blocking; -1 on a write error (peer gone). */
int  chan_flush(chan *c);
/* 1 if bytes are queued (poll for POLLOUT). */
int  chan_pending(const chan *c);

/* A line is valid if it has no control bytes (< 0x20 or 0x7f) and is <= L_MAX_LINE. */
int  line_valid(const char *s);

/* Key line body "<name> <status> [<n>]" (after "key "). Validates the name (00_common.md table),
 * status (press/release/long/cancel) and n (|n| <= 1000). Returns 0 or -1. */
typedef struct keyev {
    int key;                         /* g80_key */
    int status;                      /* g80_keystate */
    int n, has_n;
} keyev;
int  parse_key(const char *body, keyev *k);
/* Canonical "key <name> <status>[ <n>]" into out. */
void format_key(const keyev *k, char *out, size_t outlen);
const char *key_status_name(int status);

/* Shell messages (spec 10 §7, S->L). */
#define EVT_POWER_NORMAL_OFF 801L     /* UISM broadcasts, passed on by the shell (DHAVN_AppFramework_Def.h) */
#define EVT_POWER_LOGIC_OFF  3211L
typedef enum { SH_INVALID = 0, SH_HELLO, SH_WID, SH_FG, SH_BG, SH_KEY, SH_LANG, SH_PARKED, SH_EV, SH_PING, SH_QUIT,
               SH_POPUP, SH_POPUP_DATA, SH_POPUP_SHOW, SH_POPUP_HIDE } sh_kind;
typedef struct sh_msg {
    sh_kind kind;
    unsigned long wid;               /* HELLO, WID */
    int has_wid;
    char lang[8];                    /* HELLO, LANG */
    int parked;                      /* PARKED: 1 = in P, 0 = not in P, -1 = unknown */
    int fg;                          /* HELLO: -1 if absent */
    keyev key;                       /* KEY */
    unsigned long n;                 /* PING; POPUP*: the pop-up's number */
    long words;                      /* POPUP: how many int32 words follow */
    const char *data;                /* POPUP_DATA: the words (points into the line) */
    long ev;                         /* EV: the event id */
} sh_msg;
/* Parse one S->L line; returns the kind (SH_INVALID for anything malformed or unknown). */
sh_kind shell_parse(const char *line, sh_msg *m);
/* Parse an unsigned decimal or 0x hex number fully; 0 on success. */
int  parse_ulong(const char *s, unsigned long *out);
/* Parse a signed decimal integer fully within [lo, hi]; 0 on success. */
int  parse_int(const char *s, long lo, long hi, long *out);
/* "en" "ru" "fr" "es" or any [a-z]{2}; 0 if valid. */
int  lang_valid(const char *s);

/* ---------------------------------------------------------------- manifests (manifest.c) */
#define M_MAX_ARGS 16
#define M_MAX_ENV  16
#define M_MAX_MENU 16
typedef struct manifest {
    char id[33];
    char name[41];
    long version;
    char exec[256];
    char args[M_MAX_ARGS][256];
    int nargs;
    char icon[256];                  /* "" = built-in glyph */
    int proto_none;                  /* protocol "none": no fd 3 */
    int resident;
    int pinned;
    int fullscreen;                  /* app.json "fullscreen": the whole 1280x720, no header; MENU = launcher menu */
    char close_label[124];           /* app.json "close_label": the menu's close item ("" = "Close <name>") */
    int menu_n;                      /* app.json "menu_items" (or single "menu_item") + "menu_more": 0..M_MAX_MENU */
    char menu_ids[M_MAX_MENU][33];
    char menu_labels[M_MAX_MENU][124];
    int menu_stay[M_MAX_MENU];       /* 1 = keep the menu open after picking (e.g. a toggle) */
    int menu_range[M_MAX_MENU][3];   /* "range": min, max, step of an item that sets a number (step 0 = it does not) */
    char svc_exec[256];              /* app.json "service": {"exec": ...} ("" = no service; spec 30 §10) */
    int svc_seek;                    /* "service": {"keys": ["seek"]}: it takes "audio key ..." (spec 30 §12) */
    int bluetooth;                   /* app.json "bluetooth": 1 = true: it may use the car's Bluetooth, 2 = "phone": a paired phone's serial port, too (spec 30 §13) */
    int min_free_mb;
    long order;
    char env_k[M_MAX_ENV][64];
    char env_v[M_MAX_ENV][256];
    int nenv;
    char dir[512];                   /* <root>/g80apps/<id> */
    char root[L_MP_LEN];             /* the medium (mount point) it was found on */
} manifest;

typedef struct problems {
    char line[L_MAX_PROBLEMS][L_PROBLEM_LEN];
    int n;
} problems;

/* Validate one parsed app.json text for folder `folder` in dir `dir` (the folder path). Fills *m.
 * Returns 0, or -1 with a reason in why. Pure except for the stat/access of exec and icon. */
int  manifest_parse(const char *dir, const char *folder, const char *text, size_t len, manifest *m,
                    char *why, size_t whylen);
/* Scan apps_dir (<root>/g80apps): at most 64 folders, each app.json <= 64 KB. Valid apps go into
 * out[0..max) with root set; each invalid one appends "<prefix><folder>: <reason>" to p (p is not reset).
 * Returns the count (unsorted: the caller merges the media, then calls manifest_sort). */
int  manifest_scan(const char *apps_dir, const char *root, const char *prefix, manifest *out, int max,
                   problems *p);
/* Sort by pinned, custom order (order_ids[0..order_n)), then name (case-insensitive), name, id. */
void manifest_sort(manifest *m, int n, char const (*order_ids)[33], int order_n);
/* Load <apps_dir>/.order.json ({"order": ["id", ...]}). Returns count (0..max), or -1 if absent/invalid. */
int  manifest_load_order(const char *apps_dir, char ids[][33], int max);
/* Save <apps_dir>/.order.json atomically (n <= 0 deletes the file). 0 on success, -1 with reason in why. */
int  manifest_save_order(const char *apps_dir, char const (*ids)[33], int n, char *why, size_t whylen);
/* Update "pinned" in <dir>/app.json atomically. 0 on success, -1 with reason in why. */
int  manifest_set_pinned(const char *dir, int pinned, char *why, size_t whylen);
/* Append one problem line (bounded). */
void problem_add(problems *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---------------------------------------------------------------- hosting (host.c) */
typedef struct hosted {
    int active;
    manifest m;
    pid_t pid;
    chan ch;                         /* fd 3 peer; fd -1 for protocol none */
    unsigned long wid;
    int mapped, ready, stopped, bg_sent;
    int parked;                      /* resident app hidden behind the grid, still running (spec 30 §5.1) */
    int menu;                        /* fullscreen app hidden under the launcher's app menu (spec 30 §5.2) */
    int pop;                         /* hidden under one of the car's pop-ups (spec 30 §5.3) */
    int held;                        /* key pressed in the app and not released yet (G80_KEY_NONE = none) */
    char menu_labels[M_MAX_MENU][124]; /* live labels (from m->menu_labels; updated by "menu-label") */
    int menu_val[M_MAX_MENU];        /* where an item with a "range" stands ("menu-value") */
    int menu_known[M_MAX_MENU];      /* 1 = the app has said it */
    uint64_t t_open;                 /* when spawned */
    uint64_t t_stop;                 /* SIGSTOP deadline after bg (0 = none) */
    int back_wait;                   /* waiting for back-handled/back-unhandled */
    uint64_t t_back;
    uint64_t t_ping;                 /* next ping */
    unsigned long ping_n;
    int ping_out;                    /* a ping is unanswered */
    int missed;
    char errpath[1100];              /* the app's stderr file on its medium ("" = /dev/null) */
} hosted;

typedef struct closing {
    int used;
    pid_t pid;                       /* process group id == pid */
    char id[33], name[41];
    uint64_t t_term, t_kill;
    int termed, killed;
    int toast_on_crash;              /* closed because it dropped fd 3: toast if it died abnormally */
    char root[L_MP_LEN];             /* its medium (rw refcount) */
} closing;

/* Open app index `idx` of G.apps: memory guard, then the medium is made writable (async, media.c), then
 * host_spawn. 0 if the open started (or is pending), -1 if refused. */
int  host_open(int idx);
/* The spawn part of opening (window, fork/exec, hello), called by media.c once the medium is ready. */
int  host_spawn(const manifest *m);
/* SIGKILL the open app and every closing child that runs from root (the card was pulled). 1 if any. */
int  host_kill_root(const char *root);
/* Truncate the open app's stderr file when it is over 1 MB (called every 2 s). */
void host_cap_stderr(void);
/* Close the open app: unmap + destroy its window now, quit, TERM at +term_ms, KILL at +kill_ms.
 * kill_now: SIGKILL at once (hang). */
void host_close(const char *why, int kill_now, unsigned term_ms, unsigned kill_ms);
/* Park / unpark (spec 30 §5.1): a resident app that answers BACK with "park" is hidden behind the grid and
 * keeps running (window unmapped, it gets "bg"); its tile, or "want-fg" from it, brings it back. */
void host_park(const char *why);
void host_unpark(const char *why);
/* App menu (spec 30 §5.2, launcher 1.4.0): MENU on a fullscreen app hides it (window unmapped, "bg") under
 * the launcher's menu: Minimize (resident: park) or Back to <name> (not resident) / Close (the app's close_label). */
void host_menu_open(void);
void host_cover(void);                       /* hide the open app as its menu does, for another screen of ours */
void host_menu_back(const char *why);
void host_menu_minimize(void);
void host_menu_close(void);
void host_menu_item(int slot);
const int *host_menu_range(int slot);        /* min, max, step if picking it opens the adjuster, or NULL */
void host_menu_set(int slot, int v);         /* the adjuster: "menu <id> <n>" to the app */
/* The car's pop-up (popup.c) opens / closes over the open app: hide it as under the app menu, bring it back. */
void host_pop_hide(void);
void host_pop_show(void);
/* The side (spec 30 §5.5, launcher 1.11.0): a parked resident app goes on running there while another app is
 * open (G.side), and is the parked app again when that one closes. host_on_side: 1 = it is that app. */
int  host_on_side(const char *id, const char *root);
/* 1 if the open app may be covered by one that was not asked for on the screen (a plug-in): its service plays on. */
int  host_coverable(void);
/* Close an app wherever it is (open, parked, on the side); host_close_all: both of them. */
void host_close_app(const char *id, const char *root, const char *why);
void host_close_all(const char *why, unsigned term_ms, unsigned kill_ms);
/* A line to the app with this process id, wherever it is; nothing if it is gone. */
void host_say(pid_t pid, const char *line);
/* Forward a key to the open app (BACK starts the 150 ms answer wait). */
void host_key(const keyev *k);
/* Lifecycle from the shell. */
void host_bg(void);
void host_fg(void);
void host_lang(const char *lang);
void host_parked(int parked);
/* Poll support: fill fds of the open app and the one on the side (max >= 2); handle readiness. */
int  host_pollfds(struct pollfd *p, int max);
void host_io(struct pollfd *p, int n);
/* Reap children after SIGCHLD (waitpid(-1, WNOHANG) loop). */
void host_reap(void);
/* Deadlines: run what is due at now; return the next deadline (UINT64_MAX = none). */
uint64_t host_timers(uint64_t now);
/* 1 while a process of this app is alive (open, parked or closing). */
int  host_app_alive(const char *id, const char *root);
/* 1 if no app is open and no closing child is left. */
int  host_idle(void);
/* SIGKILL every process group we started (exit / X IO error path). Async-signal-safe. */
void host_kill_all(void);
/* Memory: MemFree + Buffers + Cached in MB from $G80_MEMINFO or /proc/meminfo; -1 if unknown. */
long host_free_mb(void);
/* Shared with svc.c: which inherited variables a child keeps; mkdir -p (errors ignored). */
int  host_env_keep(const char *e);
void host_mkdir_p(const char *path);

/* ---------------------------------------------------------------- media (media.c, spec 70 sections 3, 5) */
typedef struct medium {
    char mp[L_MP_LEN];               /* mount point = root */
    int usb;                         /* 0 = the SD card (/navi), 1 = a USB stick */
    int ro, noexec;                  /* from the mount options at the last read */
    int has_apps;                    /* <mp>/g80apps is a folder */
    int napps;                       /* apps listed from it at the last scan */
    int refs;                        /* app processes from this medium still alive (open + closing) */
    int we_rw;                       /* we asked for rw, so we put it back ro when refs drops to 0 */
    int renewed;                     /* re-remounted rw once after something else made it ro */
    pid_t helper;                    /* running mount helper (0 = none) */
    int helper_rw;                   /* 1 = remount,rw helper, 0 = sync + remount,ro */
    uint64_t t_helper;               /* helper deadline (killed after it) */
    uint64_t t_retry;                /* next remount,ro try after a failure */
} medium;

/* Read the mounts and update G.media: pulled media kill their apps (toast), new ones are added; a change
 * of the set (or of a g80apps/ folder) rescans. force_scan: rescan anyway (shell fg). */
void media_poll(int force_scan);
/* Find the medium for a root (NULL if it is not mounted any more). */
medium *media_find(const char *root);
/* Start opening an app: make its medium writable first (async), then host_spawn. 0 or -1. */
int  media_open(const manifest *m);
/* Update "pinned" in m's app.json (making its medium writable first if needed, then returning it ro). */
int  media_set_pinned(const manifest *m, int pinned);
/* Save custom app order to <root>/g80apps/.order.json (n <= 0 deletes it to revert to A-Z), async like pin. */
int  media_set_order(const char *root, char const (*ids)[33], int n, const char *toast);
/* An app process from root started / was reaped. */
void media_ref(const char *root);
void media_unref(const char *root);
/* host_reap hands over pids it does not know; 1 if it was a mount helper. */
int  media_reaped(pid_t pid, int status);
/* Deadlines (helpers, ro retries, the 2 s mount poll); returns the next one. */
uint64_t media_timers(uint64_t now);
/* 1 while an open waits for its medium. */
int  media_pending(void);
int  media_helpers_busy(void);
/* 1 if any mounted medium has a g80apps/ folder. */
int  media_any_apps(void);
/* Scan every medium's g80apps/ into out (duplicates and noexec media become problem lines); sorted. */
int  media_scan_apps(manifest *out, int max, problems *p);
/* Drop a pending open (launcher quitting). */
void media_cancel_pending(void);
/* Start a remount,rw helper for m (a service asked to write; svc.c). No-op while a helper runs. */
void media_start_rw(medium *m);
/* For other forked helpers (appop.c): what the child does first; a killed child that host_reap must still know. */
void media_helper_child(void);
void media_orphan(pid_t pid);

/* ---------------------------------------------------------------- app actions (appop.c, spec 30 §5.4) */
enum { OP_WIPE = 1, OP_UNINSTALL };
/* Start one: stop the app and its service, make the medium writable, delete in a helper, report by toast.
 * 0, or -1 if refused (another one, or an open, is under way; the card is gone). Nothing here waits. */
int  appop_start(const manifest *m, int kind);
int  appop_active(void);
int  appop_helper_busy(void);
/* The card left / the launcher quits: the helper is killed, nothing more is done. */
void appop_kill_root(const char *root);
void appop_cancel(void);
/* host_reap hands over pids it does not know; 1 if it was the delete helper. */
int  appop_reaped(pid_t pid, int status);
uint64_t appop_timers(uint64_t now);
/* 1 if the app has a data folder on its medium. */
int  appop_has_data(const manifest *m);
/* The info page's rows; returns the count. */
int  appop_info_rows(const manifest *m, char out[][L_PROBLEM_LEN + 8], int max);

/* ---------------------------------------------------------------- services (svc.c, spec 30 §10) */
/* After every scan: start entries for new services, stop the ones whose app is gone. */
void svc_sync(void);
/* The card left: SIGKILL every service that runs from root. */
void svc_kill_root(const char *root);
/* Launcher quitting: quit, TERM at +term_ms, KILL at +kill_ms; nothing is started or restarted after. */
void svc_stop_all(unsigned term_ms, unsigned kill_ms);
/* SIGKILL every service group (exit path). Async-signal-safe. */
void svc_kill_all(void);
/* 1 if no service process is left. */
int  svc_idle(void);
/* host_reap hands over pids it does not know; 1 if it was a service. */
int  svc_reaped(pid_t pid, int status);
uint64_t svc_timers(uint64_t now);
int  svc_pollfds(struct pollfd *p, int max);
void svc_io(struct pollfd *p, int n);
/* Rows of Settings, Services ("CarPlay: running"); warn[i] = 1 for a service left off. */
int  svc_rows(char out[][L_PROBLEM_LEN + 8], int *warn, int max);
/* Headless state: "none", "wait", "run", "stopping", "done", "off"; starts of the entry; rw 0/1/2. */
const char *svc_state(const char *id);
int  svc_runs(const char *id);
int  svc_rw(const char *id);
/* Stop an app's service and keep it stopped (its files are about to be deleted) / let it start again. */
void svc_hold(const char *id, const char *root);
void svc_release(const char *id, const char *root);
/* 1 while a process of that app's service is alive. */
int  svc_alive(const char *id, const char *root);

/* For audio.c: slots are indexes of the service table. svc_kill: SIGKILL, restarted as after a crash. */
const char *svc_id(int slot);
void svc_say(int slot, const char *line);
void svc_kill(int slot, const char *why);
int  svc_seek(int slot);             /* its manifest says it takes SEEK */

/* ---------------------------------------------------------------- the car's sound (audio.c, spec 30 §11) */
/* "audio <rest>" from a service; -1 if it is no line of ours. */
int  audio_line(int slot, const char *rest);
/* 1 while that service has the music or speaks. */
int  audio_holds(int slot);
/* The service's process is gone. */
void audio_gone(int slot);
uint64_t audio_timers(uint64_t now);
/* Headless state: "music" -> "surround:held", "voice" -> "carplay:talk". */
void audio_state(const char *key, char *out, size_t n);
/* Who gets SEEK: the service that has the music (or is about to) and takes it; -1 = the car. */
int  audio_seek(void);

/* ---------------------------------------------------------------- the buttons (keys.c, spec 30 §12) */
/* A service's line after "keys ". 0, or -1 if it is not one. */
int  keys_line(int slot, const char *rest);
/* A key from the shell: 1 = SEEK, and it went to the app with the music. */
int  keys_shell(const keyev *k);
/* The service ended or closed its line. */
void keys_gone(int slot);
/* The setting G.seek_apps was changed. */
void keys_setting(void);
/* 1 if the pid was the helper's. */
int  keys_reaped(pid_t pid, int status);
uint64_t keys_timers(uint64_t now);
int  keys_pollfds(struct pollfd *p);
void keys_io(struct pollfd *p);
/* Test state: "<off|starting|ready|ending>:<app with keys on>". */
void keys_state(char *out, size_t n);
/* keydev.c: the helper process ("g80launcher --keys"). */
int  keydev_main(int argc, char **argv);

/* ---------------------------------------------------------------- the car's Bluetooth (bt.c, spec 30 §13) */
/* An app's line after "bt ". */
void bt_line(const hosted *a, const char *rest);
/* 1 if the pid was the helper's. */
int  bt_reaped(pid_t pid, int status);
uint64_t bt_timers(uint64_t now);
int  bt_pollfds(struct pollfd *p);
void bt_io(struct pollfd *p);
int  bt_on(void);                    /* an app has the module: the phone is paused */
void bt_state(char *out, size_t n);  /* test state: off, starting, ready, ending */
/* btdev.c: the helper process ("g80launcher --bt"); wake a phone app that it left stopped. */
int  btdev_main(int argc, char **argv);
void btdev_rescue(long pid);

/* ---------------------------------------------------------------- UI (ui.c) */
enum { SCR_GRID = 0, SCR_APP, SCR_SETTINGS, SCR_OFF, SCR_MENU, SCR_INFO, SCR_SWITCH, SCR_SERVICES };

enum { CONFIRM_OFF = 1, CONFIRM_WIPE, CONFIRM_UNINSTALL };   /* G.confirm; the last two on the grid, for app_menu_id */

void ui_draw(cairo_t *cr);
void ui_key(const keyev *k);                 /* a key while no app is open (grid/settings/dialog) */
int ui_menu_focus(void);                    /* the selected row of the menu on the screen; the first one shown (SCR_MENU) */
int ui_menu_top(void);
void ui_pointer(int kind, int x, int y);     /* WEV_DOWN / WEV_MOVE / WEV_UP in launcher coords */
void ui_set_screen(int scr);
void ui_toast(const char *text, unsigned ms);
void ui_after_scan(void);                    /* keep focus on the same tile id after a rescan */
int  ui_tile_count(void);                    /* apps + Settings */
void ui_focus_id(const char *id);            /* focus the tile with this id ("" = first) */
const char *ui_focused_id(void);
void ui_icons_reload(void);
void ui_icons_free(void);
void ui_pointer_drop(void);                  /* forget a finger that is down (something came over the screen) */
uint64_t ui_timers(uint64_t now);            /* toast expiry, clock minute; returns next deadline */

/* ---------------------------------------------------------------- hold MENU: the app switcher (switcher.c, spec 30 §5.6) */
/* A key on its way to the screen or the app: MENU waits for its release or for the hold. 1 = it goes no further. */
int  switch_key(const keyev *k);
void switch_open(const char *why);           /* also from a screen of the car's: asks for the front */
void switch_used(const char *id);            /* this app is in front now */
/* The cards: SWITCH_HOME ("Apps Launcher"), then indexes of G.apps in the order of their first opening; idx has SWITCH_MAX places.
 * Which of them is chosen. */
#define SWITCH_HOME L_MAX_APPS
#define SWITCH_MAX  (L_MAX_APPS + 1)
int  switch_list(int *idx);
int  switch_sel(const int *idx, int n);
int  switch_running(const manifest *m);      /* its screen or its service */
void switch_move(int d);
void switch_push(void);
void switch_pick(int k);                     /* a card: an index of G.apps or SWITCH_HOME */
void switch_back(const char *why);
void switch_drop(void);                      /* forget a MENU that is down */
void switch_bg(void);                        /* Apps left the screen */
uint64_t switch_timers(uint64_t now);
const char *switch_selected(void);           /* test state */

/* ---------------------------------------------------------------- the car's pop-ups (popup.c, spec 30 §5.3) */
/* The shell's lines "popup", "popup-data", "popup-show"; popup_hide = "popup-hide" and every other end. */
void popup_begin(unsigned seq, int words);
void popup_data(unsigned seq, const char *words);
void popup_show(unsigned seq);
void popup_hide(const char *why);
void popup_car_hide(void);                           /* "popup-hide": not an app's notice */
void popup_notice(const char *title, const char *text);   /* an app's "notice": text + OK */
/* While G.popup is set all input goes here and it is drawn over the screen. */
void popup_draw(cairo_t *cr);
void popup_key(const keyev *k);
void popup_pointer(int kind, int x, int y);
uint64_t popup_timers(uint64_t now);

/* ---------------------------------------------------------------- launcher.c */
typedef struct lstate {
    int headless, standalone, shellmode;
    char hl_dir[512];
    chan shell;
    win *w;
    unsigned long parent_wid;
    int fg;                          /* shell foreground state */
    int ready_sent, need_drawn, dirty, drawn_once;
    int parked;                      /* vehicle Park state from shell: 1 = in P, 0 = not in P, -1 = unknown */
    char lang[8];

    manifest apps[L_MAX_APPS];
    int napps;
    char order_ids[L_MAX_APPS][33];  /* custom app order from <root>/g80apps/.order.json (0 = alphabetical) */
    int order_n;
    char order_root[L_MP_LEN];       /* medium that supplied order_ids ("" = none) */
    problems prob;
    cairo_surface_t *icons[L_MAX_APPS];
    char title_id[L_MAX_APPS][33];
    char title_txt[L_MAX_APPS][61];

    int popup;                       /* one of the car's pop-ups is up, over `screen` (popup.c) */
    int key_swallow;                 /* a pop-up was up: drop key releases until the next press */
    int screen, focus;               /* focus = tile index on the grid */
    int set_focus, set_scroll;
    int seek_apps;                   /* setting: SEEK goes to the app that has the music (spec 30 §12); on by default */
    int confirm, confirm_focus;      /* dialog: CONFIRM_*, 0 = none; focus 0 = do it, 1 = Cancel */
    int app_menu, app_menu_focus;    /* app action menu on SCR_GRID */
    char app_menu_id[33];
    int menu_edit;                   /* the adjuster over SCR_MENU: the app's item + 1, 0 = not shown (spec 30 §5.2) */
    int ptr_target, ptr_down;        /* touch target at DOWN (ui.c) */

    hosted app;
    hosted side;                     /* a parked resident app beside the open one (spec 30 §5.5) */
    closing cl[L_MAX_CLOSING];

    char toast[160];
    uint64_t toast_until;

    int quitting;
    uint64_t t_exit;
    int exit_code;

    medium media[L_MAX_MEDIA];
    int nmedia;
    uint64_t t_mounts;               /* next mount poll */

    char root[400];                  /* $G80_ROOT or /usr_data/g80 */
    char state_path[512], disabled_path[512], log_dir[512], font_dir[512];
    char exe_dir[512];               /* folder of the launcher binary (assets/) */
    uint64_t vclock;                 /* headless virtual clock */
    uint64_t t_last_draw;
} lstate;

extern lstate G;

uint64_t now_ms(void);
/* Headless trace line ("<vms> <text>") into <dir>/trace.txt; no-op otherwise. */
void trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Send one line to the shell (traced; recorded as "last sent" in headless mode). */
void shell_send(const char *line);
void request_redraw(void);
void app_title_set(const char *id, const char *t);
const char *app_title_get(const char *id);
void settings_save(void);
void deliver_key(const keyev *k);    /* to the open app or our own screen */
void do_rescan(void);                /* re-read the media and rescan the apps (shell fg) */
void apps_rescan(void);              /* rescan the apps on the media known now (media.c calls it) */
int  turn_off(void);                 /* write the disabled file, send off; 0 on success */

#endif
