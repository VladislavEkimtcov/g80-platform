/* shell_core: the pure decision logic of the AppXMData shell (spec 10). No I/O, no libdbus, no X: every
 * effect goes through the shell_actions callbacks, every input arrives through a shell_on_* call, so the
 * host tests (test_core.c) can drive it with a fake clock and check the action trace. */
#ifndef SHELL_CORE_H
#define SHELL_CORE_H

#include <stddef.h>
#include <stdint.h>

#define SHELL_VERSION "1.3.0"

#define SHELL_APP_ID    25
#define SHELL_UISM_ID   1
#define SHELL_APP_ALL   1024
#define SHELL_DISPLAY   1

/* UISM event ids (apps/STATUS.md, evt_ids.json) */
#define EVT_REQUEST_BG        1
#define EVT_REQUEST_FG        2
#define EVT_RESPONSE_FG       3
#define EVT_LANGUAGE_CHANGED  8
#define EVT_SHOW_POPUP        9              /* the car's own pop-up: the app in front draws it (spec 10 §3.1) */
#define EVT_HIDE_POPUP        10
#define EVT_KEY_SOFT_BACK     60
#define EVT_KEY_SOFT_HOME     61
#define EVT_POPUP_RESPONSE    128            /* our answer to a pop-up */
#define EVT_REQUEST_PRE_FG    129
#define EVT_SOFT_XM_DATA      136
#define EVT_REQUEST_APP_EXIT  510
#define EVT_DRS_SHOW          600            /* broadcast: driving restriction on (not in P) */
#define EVT_DRS_HIDE          601            /* broadcast: driving restriction off (in P) */
#define EVT_POWER_STATE_NORMAL_OFF 801       /* broadcast: the unit goes to standby */
#define EVT_POWER_STATE_LOGIC_OFF  3211      /* broadcast: ACC off */
#define EVT_REQUEST_ABNORMAL_TERMINATION 3225   /* UISM relaunches app 25 on it (SIGTERM only) */

/* timers (one slot each). SH_T_PING is the launcher liveness timer: the 20 s ready deadline while the
 * launcher is SPAWNED with a window, the 10 s ping period once it is READY. */
enum { SH_T_FGRESP, SH_T_RESTART, SH_T_PING, SH_T_KILL, SH_T_MARKER, SH_T_NAME, SH_T_COUNT };

/* status bitmaps */
enum { SH_ST_STARTING, SH_ST_UNAVAILABLE, SH_ST_OFF };

/* launcher states */
enum { SH_L_NONE, SH_L_SPAWNED, SH_L_READY, SH_L_QUITTING };

/* Paths the core decides about (the glue does the file system work). */
#define SHELL_G80_DIR        "/usr_data/g80"
#define SHELL_DISABLED       SHELL_G80_DIR "/disabled"
#define SHELL_DISABLED_ONCE  SHELL_G80_DIR "/disabled.once"
#define SHELL_DISABLED_AUTO  SHELL_G80_DIR "/disabled.auto"
#define SHELL_DISABLED_AUTO_LAST SHELL_G80_DIR "/disabled.auto.last"
#define SHELL_NAVI_MARKER    "/navi/g80cp_off"
#define SHELL_FACTORY_APP    "/app/g80cp/backup/_app_bin_AppXMData"

#define SHELL_LINE_MAX 4096

/* POPUP_SHOW_T as the unit's UISM sends it: 2405 little-endian int32 (spec 10 §3.1). The shell reads only
 * these; the launcher reads and draws the rest. */
#define SH_POP_BYTES       9620
#define SH_POP_MIN         9616              /* without the last field, "priority" (older firmware) */
#define SH_POP_O_TYPE      0
#define SH_POP_O_KEEP      9600              /* ignoreautoclose: an answer does not close it */
#define SH_POP_O_POPTYPE   9608
#define SH_POP_O_RESPSRC   9612

typedef struct shell_actions {
    void *ctx;
    /* Method call ReceiveEvent((id,src,tgt,cmd,payload), display) to UISM, no reply. */
    void (*send_uism)(void *ctx, int id, int src, int tgt, int cmd, const uint8_t *p, int n, int display);
    /* RequestName(app25, DO_NOT_QUEUE), bounded wait. Returns 1 = primary owner, 0 = not. */
    int  (*bus_request_name)(void *ctx);
    /* Registered(int32 1, int32 25) to UISM, no reply. */
    void (*bus_registered)(void *ctx);
    /* ReleaseName(app25), bounded wait (SIGTERM path only). */
    void (*bus_release_name)(void *ctx);
    void (*x_map)(void *ctx);                 /* map + raise + flush (no-op without X) */
    void (*x_unmap)(void *ctx);
    void (*x_draw_status)(void *ctx, int which);  /* SH_ST_*; glue remembers it for Expose */
    /* Queue one line (no '\n') to the launcher. 0 = queued, -1 = out-buffer overflow / no socket. */
    int  (*launcher_send)(void *ctx, const char *line);
    /* Fork + exec the launcher with G80_SHELL_WID=wid, G80_LANG=lang. 0 = started, -1 = failed. */
    int  (*launcher_spawn)(void *ctx, unsigned long wid, const char *lang);
    void (*launcher_kill)(void *ctx);         /* close socket, SIGKILL the process group; idempotent */
    /* Atomically write "<unix time> <reason>\n" to path. */
    void (*write_file)(void *ctx, const char *path, const char *reason);
    void (*timer_set)(void *ctx, int id, long ms);   /* (re)arm timer id in ms; ms < 0 = cancel */
    int64_t (*now_ms)(void *ctx);             /* monotonic */
    int  (*markers_present)(void *ctx);       /* /navi/g80cp_off or /media/<x>/g80cp_off exists */
    /* Leave the process (flush the bus, bounded, then exit 0) after this call returns. */
    void (*request_exit)(void *ctx);
    void (*log)(void *ctx, const char *line);
} shell_actions;

typedef struct shell_core {
    shell_actions a;
    char lang[4];
    int fg;                 /* UISM says we are in front */
    int parked;             /* vehicle Park state: 1 = in P, 0 = not in P, -1 = unknown */
    int named;              /* primary owner of com.lge.car.afw.app25 */
    int registered;         /* Registered(1, 25) sent at least once */
    unsigned long wid;      /* toplevel window id, 0 = no X yet */
    int lstate;             /* SH_L_* */
    unsigned long lwid;     /* wid the current launcher was told */
    int64_t spawn_ms;
    int deaths;             /* back-off counter */
    int64_t death_ms[3];    /* last three counted deaths (ring) */
    int death_i;
    int auto_disabled;      /* 3 deaths in 60 s: no restarts this boot */
    int off;                /* turned off (marker / launcher 'off' / start-up switch with failed exec) */
    int exiting;            /* APP_EXIT / SIGTERM in progress */
    int term;               /* the exit came from SIGTERM: release name + event 3225 before exit */
    unsigned name_fails;    /* RequestName failures in a row (log 1 of 30) */
    int launch_started;     /* shell_begin_launcher was called */
    int fg_pending;         /* an EVT_RESPONSE_FG is owed */
    unsigned ping_n, pong_n;
    int ping_missed;
    int64_t start_ms;
    int markers_done;
    struct {
        int up;             /* the car waits for an answer to this one */
        unsigned seq;       /* its number towards the launcher */
        int n;              /* bytes kept in raw */
        uint8_t raw[SH_POP_BYTES];
    } pop;
    struct { int id; int64_t ms; } bclog[32];
    int bclog_n;
} shell_core;

/* Key event id -> name. Returns the name or NULL; *kind = 0 plain key, 1 jog encoder ("jog"/"tune",
 * N = command field, status always press). */
const char *shell_key_name(int id, int *kind);
/* LANGUAGE_T number -> "en" "ru" "fr" "es". */
const char *shell_lang_code(int lang_id);
/* argv scan for "-l:<n>"; returns the code ("en" when absent). */
const char *shell_lang_from_argv(int argc, char **argv);

/* Start-up kill switch (spec 10 §2 step 1), pure: exists(ctx, path) answers for files, media(ctx) answers
 * "some /media/<x>/g80cp_off exists". Result flags tell the glue what to do, in this order. */
typedef struct ks_result {
    int rename_auto;        /* rename disabled.auto -> disabled.auto.last */
    int unlink_once;        /* unlink disabled.once (it existed) */
    int exec_factory;       /* exec the factory app instead of being the shell */
    const char *reason;     /* "disabled", "disabled.once", "navi", "media" or NULL */
} ks_result;
void kill_switch_decide(int (*exists)(void *ctx, const char *path), int (*media)(void *ctx), void *ctx,
                        ks_result *out);

/* Line assembler for the launcher socket: one '\n'-terminated line <= SHELL_LINE_MAX bytes; longer lines
 * are discarded up to the next '\n' (and reported once via the callback with line == NULL). */
typedef struct shell_linebuf {
    char buf[SHELL_LINE_MAX + 1];
    size_t len;
    int discarding;
} shell_linebuf;
void shell_linebuf_reset(shell_linebuf *lb);
void shell_linebuf_feed(shell_linebuf *lb, const char *data, size_t n,
                        void (*cb)(void *ctx, const char *line), void *ctx);

/* Lifecycle. init: copy actions, language; off = start-up switch said off but exec failed. */
void shell_init(shell_core *c, const shell_actions *a, const char *lang, int off);
void shell_start(shell_core *c);                 /* request name + Registered, start marker polling */
void shell_on_x_up(shell_core *c, unsigned long wid);   /* toplevel exists (also after an X restart) */
void shell_on_x_down(shell_core *c);
void shell_begin_launcher(shell_core *c);        /* first spawn (after X was tried); waits for the name */
void shell_on_bus_up(shell_core *c);             /* a new bus connection after a disconnect */
void shell_on_bus_down(shell_core *c);

/* Inputs */
void shell_on_event(shell_core *c, int id, int src, int tgt, int cmd, const uint8_t *p, int n, int display,
                    int broadcast);
void shell_on_park(shell_core *c, int parked);   /* 1 = in P, 0 = not in P, -1 = unknown */
void shell_on_launcher_line(shell_core *c, const char *line);   /* NULL = an over-long line was dropped */
void shell_on_launcher_dead(shell_core *c, const char *reason);  /* exit, signal, EOF */
void shell_on_timer(shell_core *c, int id);
void shell_on_sigterm(shell_core *c);
void shell_on_name_lost(shell_core *c);          /* NameLost(app25) from the bus daemon */

#endif
