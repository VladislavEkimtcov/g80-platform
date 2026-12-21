/* shell_main: I/O glue of the AppXMData shell (spec 10): kill switch, D-Bus (libdbus 1.4), X (dlopen),
 * launcher process, files, one poll() loop. All decisions are in shell_core.c.
 * Rules: register on the bus first; never exit while the HMI runs (only on APP_EXIT / SIGTERM); never
 * block (bounded D-Bus calls, non-blocking sockets, WNOHANG); NEEDED = libc, libdbus-1, libdl. */
#include "shell_core.h"
#include "shell_bitmaps.h"

#include <dbus/dbus.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define APP25_NAME   "com.lge.car.afw.app25"
#define UISM_NAME    "com.lge.car.afw.app1"
#define IFACE        "com.lge.car.afw.iface"
#define OBJ_PATH     "/event"
#define MICOM_NAME          "com.lge.car.micom"
#define MICOM_SYSINFO_PATH  "/SysInfo"
#define MICOM_SYSINFO_IFACE "com.lge.car.micom.sysinfo"
#define MICOM_CARIF_PARKING 3
#define MICOM_LAST_PARKING  0x08
#define LOG_DIR      SHELL_G80_DIR "/log"
#define LOG_PATH     LOG_DIR "/shell.log"
#define LOG_MAX      (1024 * 1024)
#define LAUNCHER     "/usr_data/g80/launcher/g80launcher"
#define LAUNCHER_ERR LOG_DIR "/launcher.err"
#define OUTBUF_MAX   (64 * 1024)
#define MAX_WATCH    16
#define BG_PIXEL     0x06101aUL
#define FG_PIXEL     0xffffffUL

extern char **environ;

/* ---- clock + log --------------------------------------------------------------------------------- */

/* Monotonic ms via the raw syscall (clock_gettime lives in librt on glibc 2.15). */
static int64_t mono_ms(void)
{
    struct timespec ts;
    if (syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int g_logfd = -1;
static long g_logsize;
static int64_t g_log_retry_ms = -1;
static int g_log_stderr;

/* Open (create dir, append) the log; failure only disables logging for 10 s. */
static void log_open(void)
{
    struct stat st;
    mkdir(SHELL_G80_DIR, 0755);
    mkdir(LOG_DIR, 0755);
    g_logfd = open(LOG_PATH, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (g_logfd < 0) { g_log_retry_ms = mono_ms() + 10000; return; }
    g_logsize = fstat(g_logfd, &st) == 0 ? (long)st.st_size : 0;
}

/* One log line "<mono ms> <text>\n"; rotates at 1 MB to shell.log.1. Never fails the caller. */
static void slog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void slog(const char *fmt, ...)
{
    char line[768];
    int n, m;
    va_list ap;
    n = snprintf(line, sizeof line, "%lld ", (long long)mono_ms());
    va_start(ap, fmt);
    m = vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;
    line[n++] = '\n';
    if (g_log_stderr) { ssize_t w = write(2, line, n); (void)w; }
    if (g_logfd < 0 && (g_log_retry_ms < 0 || mono_ms() >= g_log_retry_ms)) log_open();
    if (g_logfd < 0) return;
    if (g_logsize + n > LOG_MAX) {
        close(g_logfd);
        g_logfd = -1;
        rename(LOG_PATH, LOG_PATH ".1");
        log_open();
        if (g_logfd < 0) return;
    }
    if (write(g_logfd, line, n) == n) g_logsize += n;
}

/* ---- files ----------------------------------------------------------------------------------------- */

static int path_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

struct ldirent64 { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; };

/* <dir>/<x>/g80cp_off for any entry x; with depth 2 also <dir>/<x>/<y>/g80cp_off. The factory automounter
 * mounts a USB stick at /media/front_usb/<volume label>/ (or rear_usb; car-proven, docs/06), so the stick's
 * root is two levels down; depth 1 covers flat layouts. getdents64 on a stack buffer (no allocation, never
 * blocks long); directories below /media are opened with O_NOFOLLOW (no symlink loops). */
static int marker_below(const char *dir, int depth)
{
    char buf[4096], p[512];
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | (depth < 2 ? O_NOFOLLOW : 0)), found = 0;
    long n, i;
    if (fd < 0) return 0;
    while (!found && (n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0) {
        for (i = 0; i < n && !found;) {
            struct ldirent64 *d = (struct ldirent64 *)(buf + i);
            if (d->reclen == 0) break;
            if (strcmp(d->name, ".") && strcmp(d->name, "..") &&
                (d->type == DT_DIR || d->type == DT_UNKNOWN)) {
                if (snprintf(p, sizeof p, "%s/%s/g80cp_off", dir, d->name) < (int)sizeof p && path_exists(p))
                    found = 1;
                else if (depth > 1 && snprintf(p, sizeof p, "%s/%s", dir, d->name) < (int)sizeof p)
                    found = marker_below(p, depth - 1);
            }
            i += d->reclen;
        }
    }
    close(fd);
    return found;
}

/* Any /media/<x>/g80cp_off or /media/<x>/<y>/g80cp_off? (/media itself is a symlink to /rw_data/media) */
static int media_marker(void) { return marker_below("/media", 2); }

static int ks_exists(void *ctx, const char *p) { return path_exists(p); }
static int ks_media(void *ctx) { return media_marker(); }

/* Atomic "<unix time> <reason>\n" -> path (temp + fsync + rename). */
static void write_marker(const char *path, const char *reason)
{
    char tmp[256], body[320];
    int fd, n;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    n = snprintf(body, sizeof body, "%ld %s\n", (long)time(NULL), reason);
    if (n >= (int)sizeof body) n = (int)sizeof body - 1;
    mkdir(SHELL_G80_DIR, 0755);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) { slog("write %s: %s", tmp, strerror(errno)); return; }
    if (write(fd, body, n) != n || fsync(fd) != 0) {
        slog("write %s failed: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        return;
    }
    close(fd);
    if (rename(tmp, path) != 0) { slog("rename %s: %s", path, strerror(errno)); unlink(tmp); return; }
    slog("wrote %s (%s)", path, reason);
}

static void cloexec_all(void)
{
    int fd;
    for (fd = 3; fd < 1024; fd++) fcntl(fd, F_SETFD, FD_CLOEXEC);
}

/* ---- globals ---------------------------------------------------------------------------------------- */

static shell_core g_core;
static int64_t g_tdue[SH_T_COUNT];
static int g_pipe[2] = { -1, -1 };
static volatile sig_atomic_t g_got_term;
static int g_exit_req;

static void on_signal(int sig)
{
    char b = sig == SIGCHLD ? 'C' : 'T';
    int e = errno;
    if (sig == SIGTERM) g_got_term = 1;
    if (g_pipe[1] >= 0) { ssize_t w = write(g_pipe[1], &b, 1); (void)w; }
    errno = e;
}

/* ---- D-Bus ------------------------------------------------------------------------------------------- */

static DBusConnection *g_conn;
static DBusWatch *g_watch[MAX_WATCH];
static int g_nwatch;
static struct { DBusTimeout *t; int64_t due; } g_tmo[MAX_WATCH];
static int g_ntmo;
static int g_bus_lost;
static int64_t g_bus_retry_ms = -1;

static dbus_bool_t w_add(DBusWatch *w, void *d)
{
    if (g_nwatch >= MAX_WATCH) { slog("dbus: too many watches"); return FALSE; }
    g_watch[g_nwatch++] = w;
    return TRUE;
}
static void w_remove(DBusWatch *w, void *d)
{
    int i;
    for (i = 0; i < g_nwatch; i++)
        if (g_watch[i] == w) { g_watch[i] = g_watch[--g_nwatch]; return; }
}
static void w_toggled(DBusWatch *w, void *d) { /* enabled state is read at each poll */ }

static int tmo_find(DBusTimeout *t)
{
    int i;
    for (i = 0; i < g_ntmo; i++) if (g_tmo[i].t == t) return i;
    return -1;
}
static dbus_bool_t t_add(DBusTimeout *t, void *d)
{
    if (g_ntmo >= MAX_WATCH) { slog("dbus: too many timeouts"); return FALSE; }
    g_tmo[g_ntmo].t = t;
    g_tmo[g_ntmo].due = mono_ms() + dbus_timeout_get_interval(t);
    g_ntmo++;
    return TRUE;
}
static void t_remove(DBusTimeout *t, void *d)
{
    int i = tmo_find(t);
    if (i >= 0) g_tmo[i] = g_tmo[--g_ntmo];
}
static void t_toggled(DBusTimeout *t, void *d)
{
    int i = tmo_find(t);
    if (i >= 0) g_tmo[i].due = mono_ms() + dbus_timeout_get_interval(t);
}

/* ReceiveEvent((iiiiay), i) to UISM, no reply. */
static void a_send_uism(void *ctx, int id, int src, int tgt, int cmd, const uint8_t *p, int n, int display)
{
    DBusMessage *m;
    DBusMessageIter it, st, arr;
    dbus_int32_t v[4] = { id, src, tgt, cmd }, disp = display;
    int k, ok = 1;
    if (!g_conn) { slog("send event %d: no bus", id); return; }
    m = dbus_message_new_method_call(UISM_NAME, OBJ_PATH, IFACE, "ReceiveEvent");
    if (!m) return;
    dbus_message_iter_init_append(m, &it);
    ok &= dbus_message_iter_open_container(&it, DBUS_TYPE_STRUCT, NULL, &st);
    for (k = 0; k < 4; k++) ok &= dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &v[k]);
    ok &= dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, DBUS_TYPE_BYTE_AS_STRING, &arr);
    if (n > 0 && p) ok &= dbus_message_iter_append_fixed_array(&arr, DBUS_TYPE_BYTE, &p, n);
    ok &= dbus_message_iter_close_container(&st, &arr);
    ok &= dbus_message_iter_close_container(&it, &st);
    ok &= dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &disp);
    dbus_message_set_no_reply(m, TRUE);
    if (!ok || !dbus_connection_send(g_conn, m, NULL)) slog("send event %d failed", id);
    else slog("sent event %d src %d tgt %d cmd %d len %d", id, src, tgt, cmd, n);
    dbus_message_unref(m);
}

/* RequestName(app25, DO_NOT_QUEUE), at most 1 s. */
static int a_request_name(void *ctx)
{
    DBusMessage *m, *r;
    DBusError err;
    const char *name = APP25_NAME;
    dbus_uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE, res = 0;
    if (!g_conn) return 0;
    m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "RequestName");
    if (!m) return 0;
    if (!dbus_message_append_args(m, DBUS_TYPE_STRING, &name, DBUS_TYPE_UINT32, &flags, DBUS_TYPE_INVALID)) {
        dbus_message_unref(m);
        return 0;
    }
    dbus_error_init(&err);
    r = dbus_connection_send_with_reply_and_block(g_conn, m, 1000, &err);
    dbus_message_unref(m);
    if (!r) {
        slog("RequestName: %s", err.message ? err.message : "?");
        dbus_error_free(&err);
        return 0;
    }
    if (!dbus_message_get_args(r, &err, DBUS_TYPE_UINT32, &res, DBUS_TYPE_INVALID)) {
        dbus_error_free(&err);
        res = 0;
    }
    dbus_message_unref(r);
    return res == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER || res == DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER;
}

/* ReleaseName(app25), at most 500 ms (SIGTERM path). */
static void a_release_name(void *ctx)
{
    DBusMessage *m, *r;
    DBusError err;
    const char *name = APP25_NAME;
    if (!g_conn) return;
    m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "ReleaseName");
    if (!m) return;
    if (dbus_message_append_args(m, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID)) {
        dbus_error_init(&err);
        r = dbus_connection_send_with_reply_and_block(g_conn, m, 500, &err);
        if (r) dbus_message_unref(r);
        else { slog("ReleaseName: %s", err.message ? err.message : "?"); dbus_error_free(&err); }
    }
    dbus_message_unref(m);
}

/* Registered(int32 1, int32 25) to UISM, no reply. */
static void a_registered(void *ctx)
{
    DBusMessage *m;
    dbus_int32_t disp = SHELL_DISPLAY, app = SHELL_APP_ID;
    if (!g_conn) return;
    m = dbus_message_new_method_call(UISM_NAME, OBJ_PATH, IFACE, "Registered");
    if (!m) return;
    dbus_message_set_no_reply(m, TRUE);
    if (!dbus_message_append_args(m, DBUS_TYPE_INT32, &disp, DBUS_TYPE_INT32, &app, DBUS_TYPE_INVALID) ||
        !dbus_connection_send(g_conn, m, NULL))
        slog("Registered: send failed");
    dbus_message_unref(m);
}

/* Unpack (iiiiay)i and hand it to the core. */
static void deliver_event(DBusMessage *m, int broadcast)
{
    DBusMessageIter it, st, arr;
    dbus_int32_t v[4], disp = 0;
    const unsigned char *p = NULL;
    int n = 0, k;
    if (!dbus_message_has_signature(m, "(iiiiay)i")) {
        slog("event with signature %s ignored", dbus_message_get_signature(m));
        return;
    }
    dbus_message_iter_init(m, &it);
    dbus_message_iter_recurse(&it, &st);
    for (k = 0; k < 4; k++) {
        dbus_message_iter_get_basic(&st, &v[k]);
        dbus_message_iter_next(&st);
    }
    dbus_message_iter_recurse(&st, &arr);
    if (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_BYTE) dbus_message_iter_get_fixed_array(&arr, &p, &n);
    dbus_message_iter_next(&it);
    dbus_message_iter_get_basic(&it, &disp);
    if (!broadcast && v[2] == SHELL_APP_ID) slog("rx event %d src %d cmd %d len %d disp %d", v[0], v[1], v[3], n, disp);
    shell_on_event(&g_core, v[0], v[1], v[2], v[3], p, n, disp, broadcast);
}

static const char INTROSPECT_XML[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node><interface name=\"" IFACE "\">"
    "<method name=\"ReceiveEvent\"><arg type=\"(iiiiay)\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
    "<method name=\"Registered\"><arg type=\"i\" direction=\"in\"/><arg type=\"i\" direction=\"in\"/></method>"
    "<signal name=\"BroadcastEvent\"><arg type=\"(iiiiay)\"/><arg type=\"i\"/></signal></interface>"
    "<interface name=\"org.freedesktop.DBus.Introspectable\"><method name=\"Introspect\">"
    "<arg type=\"s\" direction=\"out\"/></method></interface></node>\n";

static void reply_empty(DBusMessage *m)
{
    DBusMessage *r;
    if (dbus_message_get_no_reply(m)) return;
    r = dbus_message_new_method_return(m);
    if (r) { dbus_connection_send(g_conn, r, NULL); dbus_message_unref(r); }
}

/* Object /event: ReceiveEvent, Registered, Introspect; anything else gets an error reply. */
static DBusHandlerResult obj_handler(DBusConnection *conn, DBusMessage *m, void *d)
{
    if (dbus_message_get_type(m) != DBUS_MESSAGE_TYPE_METHOD_CALL) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    if (dbus_message_is_method_call(m, IFACE, "ReceiveEvent")) {
        reply_empty(m);
        deliver_event(m, 0);
    } else if (dbus_message_is_method_call(m, IFACE, "Registered")) {
        dbus_int32_t a = 0, b = 0;
        reply_empty(m);
        dbus_message_get_args(m, NULL, DBUS_TYPE_INT32, &a, DBUS_TYPE_INT32, &b, DBUS_TYPE_INVALID);
        slog("Registered(%d, %d) called on us", a, b);
    } else if (dbus_message_is_method_call(m, "org.freedesktop.DBus.Introspectable", "Introspect")) {
        DBusMessage *r = dbus_message_new_method_return(m);
        const char *x = INTROSPECT_XML;
        if (r) {
            dbus_message_append_args(r, DBUS_TYPE_STRING, &x, DBUS_TYPE_INVALID);
            if (!dbus_message_get_no_reply(m)) dbus_connection_send(conn, r, NULL);
            dbus_message_unref(r);
        }
    } else {
        DBusMessage *r;
        if (dbus_message_get_no_reply(m)) return DBUS_HANDLER_RESULT_HANDLED;
        r = dbus_message_new_error(m, DBUS_ERROR_UNKNOWN_METHOD, "unknown method");
        if (r) { dbus_connection_send(conn, r, NULL); dbus_message_unref(r); }
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

/* Filter: BroadcastEvent from UISM, EventCarIFStatus from MICOM, NameLost(app25), local Disconnected. */
static DBusHandlerResult filter(DBusConnection *conn, DBusMessage *m, void *d)
{
    if (dbus_message_is_signal(m, IFACE, "BroadcastEvent")) {
        const char *path = dbus_message_get_path(m);
        if (path && strcmp(path, OBJ_PATH) == 0) deliver_event(m, 1);
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_signal(m, MICOM_SYSINFO_IFACE, "LgeDBus_EventCarIFStatus")) {
        unsigned char mode = 0, status = 0;
        DBusError err;
        dbus_error_init(&err);
        if (dbus_message_get_args(m, &err, DBUS_TYPE_BYTE, &mode, DBUS_TYPE_BYTE, &status,
                                  DBUS_TYPE_INVALID)) {
            if (mode == MICOM_CARIF_PARKING)
                shell_on_park(&g_core, status == 1 ? 1 : 0);
        } else {
            slog("micom EventCarIFStatus: %s", err.message ? err.message : "bad args");
            dbus_error_free(&err);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    if (dbus_message_is_signal(m, DBUS_INTERFACE_DBUS, "NameLost")) {
        const char *name = NULL;
        if (dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID) && name &&
            strcmp(name, APP25_NAME) == 0)
            shell_on_name_lost(&g_core);
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    if (dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) {
        slog("dbus: disconnected");
        g_bus_lost = 1;
        return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Async reply for LgeDBus_AskSysLastStatus(): 3-byte QByteArray; byte 2 bit 0x08 = PARKING. */
static void on_park_status_reply(DBusPendingCall *pending, void *user_data)
{
    DBusMessage *r = dbus_pending_call_steal_reply(pending);
    dbus_pending_call_unref(pending);
    (void)user_data;
    if (!r) return;
    if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
        dbus_message_has_signature(r, "ay")) {
        DBusMessageIter it;
        const unsigned char *b = NULL;
        int n = 0;
        dbus_message_iter_init(r, &it);
        if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &it);
            if (dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_BYTE)
                dbus_message_iter_get_fixed_array(&it, &b, &n);
        }
        if (b && n >= 3) {
            int parked = (b[2] & MICOM_LAST_PARKING) ? 1 : 0;
            slog("micom AskSysLastStatus: %02x %02x %02x (parked=%d)", b[0], b[1], b[2], parked);
            /* Never clobber a newer live signal (EventCarIFStatus / EVT_DRS_*). */
            if (g_core.parked == -1) shell_on_park(&g_core, parked);
        } else {
            slog("micom AskSysLastStatus: unexpected length %d", n);
        }
    } else if (dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR) {
        slog("micom AskSysLastStatus: %s", dbus_message_get_error_name(r) ? dbus_message_get_error_name(r) : "error");
    }
    dbus_message_unref(r);
}

/* Non-blocking initial Park query (never delays boot or UISM registration). */
static void query_park_status(void)
{
    DBusMessage *m;
    DBusPendingCall *pending = NULL;
    if (!g_conn) return;
    m = dbus_message_new_method_call(MICOM_NAME, MICOM_SYSINFO_PATH, MICOM_SYSINFO_IFACE,
                                     "LgeDBus_AskSysLastStatus");
    if (!m) return;
    if (dbus_connection_send_with_reply(g_conn, m, &pending, 2000) && pending) {
        if (!dbus_pending_call_set_notify(pending, on_park_status_reply, NULL, NULL))
            dbus_pending_call_unref(pending);
    }
    dbus_message_unref(m);
}

static const DBusObjectPathVTable OBJ_VTABLE = { NULL, obj_handler, NULL, NULL, NULL, NULL };

/* Private session bus connection with our object, filter, match and poll hooks. 1 = ok. */
static int bus_connect(void)
{
    DBusError err;
    DBusConnection *c;
    dbus_error_init(&err);
    c = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!c) {
        static int64_t last = -1000000;
        if (mono_ms() - last >= 30000) {
            slog("session bus: %s (retrying every 500 ms)", err.message ? err.message : "?");
            last = mono_ms();
        }
        dbus_error_free(&err);
        return 0;
    }
    dbus_connection_set_exit_on_disconnect(c, FALSE);
    g_nwatch = g_ntmo = 0;
    if (!dbus_connection_set_watch_functions(c, w_add, w_remove, w_toggled, NULL, NULL) ||
        !dbus_connection_set_timeout_functions(c, t_add, t_remove, t_toggled, NULL, NULL) ||
        !dbus_connection_register_object_path(c, OBJ_PATH, &OBJ_VTABLE, NULL) ||
        !dbus_connection_add_filter(c, filter, NULL, NULL)) {
        slog("dbus: setup failed (out of memory?)");
        dbus_connection_close(c);
        dbus_connection_unref(c);
        g_nwatch = g_ntmo = 0;
        return 0;
    }
    dbus_bus_add_match(c, "type='signal',sender='" UISM_NAME "',path='" OBJ_PATH "',interface='" IFACE
                          "',member='BroadcastEvent'", NULL);
    dbus_bus_add_match(c, "type='signal',sender='" MICOM_NAME "',path='" MICOM_SYSINFO_PATH "',interface='"
                          MICOM_SYSINFO_IFACE "',member='LgeDBus_EventCarIFStatus'", NULL);
    g_conn = c;
    g_bus_lost = 0;
    return 1;
}

static void bus_teardown(void)
{
    if (!g_conn) return;
    dbus_connection_close(g_conn);
    dbus_connection_unref(g_conn);
    g_conn = NULL;
    g_nwatch = g_ntmo = 0;
}

/* ---- X (dlopen) ---------------------------------------------------------------------------------------- */

#define XFUNCS(X) X(XOpenDisplay) X(XCreateSimpleWindow) X(XMapRaised) X(XRaiseWindow) X(XUnmapWindow) \
    X(XStoreName) X(XSetClassHint) X(XAllocClassHint) X(XSelectInput) X(XPending) X(XNextEvent) X(XFlush) \
    X(XConnectionNumber) X(XCreateBitmapFromData) X(XCreateGC) X(XCopyPlane) X(XSetForeground) \
    X(XSetBackground) X(XFillRectangle) X(XFreePixmap) X(XSetErrorHandler) X(XSetIOErrorHandler) X(XFree)
#define XDECL(f) static __typeof__(f) *p_##f;
XFUNCS(XDECL)

static void *g_xlib;
static Display *g_dpy;
static Window g_win;
static GC g_gc;
static Pixmap g_pix[3];
static int g_status = -1, g_mapped;
static int64_t g_x_retry_ms = -1;
static jmp_buf g_xjmp;
static volatile int g_xjmp_armed;

static const struct { const unsigned char *d; int w, h; } BM[3] = {
    { shell_bm_starting, SHELL_BM_starting_W, SHELL_BM_starting_H },
    { shell_bm_unavailable, SHELL_BM_unavailable_W, SHELL_BM_unavailable_H },
    { shell_bm_off, SHELL_BM_off_W, SHELL_BM_off_H },
};

/* X lost: forget the display (its memory is leaked on purpose), retry in 5 s. */
static void x_lost(void)
{
    if (g_dpy) close(p_XConnectionNumber(g_dpy));     /* plain struct read; the Display is abandoned */
    g_dpy = NULL;
    g_win = 0;
    g_gc = 0;
    memset(g_pix, 0, sizeof g_pix);
    g_mapped = 0;
    g_x_retry_ms = mono_ms() + 5000;
    shell_on_x_down(&g_core);
}

/* Xlib would exit() after this handler returns: jump back to the guarded call instead. */
static int x_io_error(Display *d)
{
    slog("X: I/O error, continuing without X");
    if (g_xjmp_armed) { g_xjmp_armed = 0; longjmp(g_xjmp, 1); }
    /* unreachable: every X call that can do I/O, XOpenDisplay included, runs with the guard armed.
     * Kept only so Xlib can never exit() the process (that would leave app 25 unregistered). */
    for (;;) pause();
    return 0;
}

static int x_error(Display *d, XErrorEvent *e)
{
    slog("X: error code %d request %d", e->error_code, e->request_code);
    return 0;
}

/* Guard: run an X block; on an I/O error the longjmp lands here and X is marked dead. */
#define X_GUARD_BEGIN  if (!g_dpy) return; if (setjmp(g_xjmp)) { x_lost(); return; } g_xjmp_armed = 1;
#define X_GUARD_END    g_xjmp_armed = 0;

static void x_paint(void)
{
    int which = g_status;
    X_GUARD_BEGIN
    p_XSetForeground(g_dpy, g_gc, BG_PIXEL);
    p_XFillRectangle(g_dpy, g_win, g_gc, 0, 0, 1280, 720);
    if (which >= 0 && which < 3) {
        if (!g_pix[which])
            g_pix[which] = p_XCreateBitmapFromData(g_dpy, g_win, (const char *)BM[which].d, BM[which].w, BM[which].h);
        if (g_pix[which]) {
            p_XSetForeground(g_dpy, g_gc, FG_PIXEL);
            p_XSetBackground(g_dpy, g_gc, BG_PIXEL);
            p_XCopyPlane(g_dpy, g_pix[which], g_win, g_gc, 0, 0, BM[which].w, BM[which].h,
                         (1280 - BM[which].w) / 2, (720 - BM[which].h) / 2, 1);
        }
    }
    p_XFlush(g_dpy);
    X_GUARD_END
}

/* dlopen libX11 (once) and open the display + our unmapped 1280x720 toplevel. */
static void x_open(void)
{
    const char *disp = getenv("DISPLAY");
    XClassHint *ch;
    Display *d;
    g_x_retry_ms = -1;
    if (!g_xlib) {
        g_xlib = dlopen("libX11.so.6", RTLD_NOW);
        if (!g_xlib) { slog("X: dlopen libX11.so.6: %s", dlerror()); g_x_retry_ms = mono_ms() + 5000; return; }
#define XRES(f) if (!(p_##f = (__typeof__(f) *)dlsym(g_xlib, #f))) { slog("X: no symbol " #f); dlclose(g_xlib); \
                    g_xlib = NULL; g_x_retry_ms = mono_ms() + 5000; return; }
        XFUNCS(XRES)
        p_XSetErrorHandler(x_error);
        p_XSetIOErrorHandler(x_io_error);
    }
    if (!disp || !*disp) disp = ":0";
    /* XOpenDisplay makes round trips of its own (connection setup, RESOURCE_MANAGER, XKB). If X dies
     * during one, the I/O error must land here, never in x_io_error's last resort: the half-open Display
     * is abandoned (leaked, as in x_lost) and the open is retried in 5 s. */
    if (setjmp(g_xjmp)) {
        slog("X: I/O error while opening %s, retrying in 5 s", disp);
        g_x_retry_ms = mono_ms() + 5000;
        return;
    }
    g_xjmp_armed = 1;
    d = p_XOpenDisplay(disp);
    g_xjmp_armed = 0;
    if (!d) {
        static int64_t last = -1000000;
        if (mono_ms() - last >= 60000) { slog("X: cannot open %s, retrying every 5 s", disp); last = mono_ms(); }
        g_x_retry_ms = mono_ms() + 5000;
        return;
    }
    g_dpy = d;
    X_GUARD_BEGIN
    g_win = p_XCreateSimpleWindow(g_dpy, RootWindow(g_dpy, DefaultScreen(g_dpy)), 0, 0, 1280, 720, 0, 0, BG_PIXEL);
    p_XStoreName(g_dpy, g_win, "AppXMData");
    ch = p_XAllocClassHint();
    if (ch) {
        ch->res_name = (char *)"AppXMData";
        ch->res_class = (char *)"AppXMData";
        p_XSetClassHint(g_dpy, g_win, ch);
        p_XFree(ch);
    }
    p_XSelectInput(g_dpy, g_win, ExposureMask | StructureNotifyMask);
    g_gc = p_XCreateGC(g_dpy, g_win, 0, NULL);
    p_XFlush(g_dpy);
    X_GUARD_END
    slog("X: display %s, toplevel 0x%lx", disp, (unsigned long)g_win);
    shell_on_x_up(&g_core, (unsigned long)g_win);
}

static void x_events(void)
{
    XEvent e;
    int n = 0;
    static int need_paint;
    need_paint = 0;
    X_GUARD_BEGIN
    while (n++ < 256 && p_XPending(g_dpy) > 0) {
        p_XNextEvent(g_dpy, &e);
        if (e.type == Expose && e.xexpose.count == 0 && g_status >= 0) need_paint = 1;
        else if (e.type == MapNotify) g_mapped = 1;
        else if (e.type == UnmapNotify) g_mapped = 0;
    }
    X_GUARD_END
    if (need_paint) x_paint();
}

static void a_x_map(void *ctx)
{
    X_GUARD_BEGIN
    p_XMapRaised(g_dpy, g_win);
    p_XRaiseWindow(g_dpy, g_win);
    p_XFlush(g_dpy);
    X_GUARD_END
}

static void a_x_unmap(void *ctx)
{
    X_GUARD_BEGIN
    p_XUnmapWindow(g_dpy, g_win);
    p_XFlush(g_dpy);
    X_GUARD_END
}

static void a_x_draw(void *ctx, int which)
{
    g_status = which;
    x_paint();
}

/* ---- launcher process ------------------------------------------------------------------------------------ */

static pid_t g_lpid, g_lpgid;
static int g_lsock = -1;
static char g_out[OUTBUF_MAX];
static size_t g_outlen;
static shell_linebuf g_lb;

static void l_flush(void)
{
    while (g_lsock >= 0 && g_outlen > 0) {
        ssize_t w = send(g_lsock, g_out, g_outlen, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w <= 0) return;       /* EAGAIN: wait for POLLOUT; errors show up as EOF on read */
        memmove(g_out, g_out + w, g_outlen - (size_t)w);
        g_outlen -= (size_t)w;
    }
}

static int a_lsend(void *ctx, const char *line)
{
    size_t n = strlen(line);
    if (g_lsock < 0) return -1;
    if (g_outlen + n + 1 > OUTBUF_MAX) { slog("launcher out-buffer full (%zu bytes)", g_outlen); return -1; }
    memcpy(g_out + g_outlen, line, n);
    g_out[g_outlen + n] = '\n';
    g_outlen += n + 1;
    l_flush();
    return 0;
}

static void a_lkill(void *ctx)
{
    if (g_lsock >= 0) { close(g_lsock); g_lsock = -1; }
    g_outlen = 0;
    if (g_lpgid > 0) { kill(-g_lpgid, SIGKILL); kill(g_lpgid, SIGKILL); }
    g_lpgid = 0;
    g_lpid = 0;        /* reaped later by the WNOHANG loop */
}

static int a_lspawn(void *ctx, unsigned long wid, const char *lang)
{
    int sv[2], fd;
    pid_t pid;
    const char *path = getenv("G80_SHELL_LAUNCHER");
    char widbuf[32];
    if (!path || !*path) path = LAUNCHER;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { slog("socketpair: %s", strerror(errno)); return -1; }
    fcntl(sv[0], F_SETFD, FD_CLOEXEC);
    fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
    snprintf(widbuf, sizeof widbuf, "%lu", wid);
    pid = fork();
    if (pid < 0) { slog("fork: %s", strerror(errno)); close(sv[0]); close(sv[1]); return -1; }
    if (pid == 0) {
        sigset_t all;
        char *const cargv[] = { (char *)"g80launcher", NULL };
        setpgid(0, 0);
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        if (sv[1] != 3) { dup2(sv[1], 3); }
        fcntl(3, F_SETFD, 0);
        for (fd = 4; fd < 1024; fd++) close(fd);
        fd = open("/dev/null", O_RDONLY);
        if (fd >= 0 && fd != 0) { dup2(fd, 0); close(fd); }
        fd = open(LAUNCHER_ERR, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        setenv("G80_SHELL_FD", "3", 1);
        setenv("G80_SHELL_WID", widbuf, 1);
        setenv("G80_LANG", lang, 1);
        execv(path, cargv);
        _exit(127);
    }
    setpgid(pid, pid);
    close(sv[1]);
    g_lpid = g_lpgid = pid;
    g_lsock = sv[0];
    g_outlen = 0;
    shell_linebuf_reset(&g_lb);
    slog("launcher pid %d (%s)", (int)pid, path);
    return 0;
}

static void on_line(void *ctx, const char *line) { shell_on_launcher_line(&g_core, line); }

static void l_read(void)
{
    char buf[4096];
    int rounds = 0;
    while (g_lsock >= 0 && rounds++ < 16) {
        ssize_t n = recv(g_lsock, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0) { shell_linebuf_feed(&g_lb, buf, (size_t)n, on_line, NULL); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        shell_on_launcher_dead(&g_core, n == 0 ? "socket closed" : "socket error");
        return;
    }
}

static void reap(void)
{
    int st;
    pid_t pid;
    char why[64];
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        if (WIFEXITED(st)) snprintf(why, sizeof why, "exit %d", WEXITSTATUS(st));
        else if (WIFSIGNALED(st)) snprintf(why, sizeof why, "signal %d", WTERMSIG(st));
        else snprintf(why, sizeof why, "status 0x%x", st);
        slog("child %d ended: %s", (int)pid, why);
        if (pid == g_lpid) {
            g_lpid = 0;
            shell_on_launcher_dead(&g_core, why);
        }
    }
}

/* ---- remaining actions -------------------------------------------------------------------------------------- */

static void a_write(void *ctx, const char *path, const char *reason) { write_marker(path, reason); }
static void a_timer(void *ctx, int id, long ms)
{
    if (id >= 0 && id < SH_T_COUNT) g_tdue[id] = ms < 0 ? -1 : mono_ms() + ms;
}
static int64_t a_now(void *ctx) { return mono_ms(); }
static int a_markers(void *ctx) { return path_exists(SHELL_NAVI_MARKER) || media_marker(); }
static void a_exit(void *ctx) { g_exit_req = 1; }
static void a_log(void *ctx, const char *line) { slog("%s", line); }

static const shell_actions ACTIONS = {
    NULL, a_send_uism, a_request_name, a_registered, a_release_name, a_x_map, a_x_unmap, a_x_draw,
    a_lsend, a_lspawn, a_lkill, a_write, a_timer, a_now, a_markers, a_exit, a_log,
};

/* ---- main loop ----------------------------------------------------------------------------------------------- */

static void finish_and_exit(void)
{
    slog("exiting");
    if (g_conn) {
        alarm(3);                         /* the flush is bounded: SIGALRM ends us at worst */
        dbus_connection_flush(g_conn);
    }
    _exit(0);
}

static void loop(void)
{
    for (;;) {
        struct pollfd pf[3 + MAX_WATCH];
        DBusWatch *pw[3 + MAX_WATCH];
        int np = 0, i, k, xi = -1, li = -1, timeout;
        int64_t now, next;

        if (g_conn) {
            int guard = 0;
            while (guard++ < 1000 && dbus_connection_dispatch(g_conn) == DBUS_DISPATCH_DATA_REMAINS) {}
        }
        if (g_exit_req) finish_and_exit();

        pf[np].fd = g_pipe[0]; pf[np].events = POLLIN; pw[np++] = NULL;
        if (g_lsock >= 0) {
            li = np;
            pf[np].fd = g_lsock; pf[np].events = POLLIN | (g_outlen ? POLLOUT : 0); pw[np++] = NULL;
        }
        if (g_dpy) {
            xi = np;
            pf[np].fd = p_XConnectionNumber(g_dpy); pf[np].events = POLLIN; pw[np++] = NULL;
        }
        for (i = 0; g_conn && i < g_nwatch; i++) {
            unsigned fl;
            if (!dbus_watch_get_enabled(g_watch[i])) continue;
            fl = dbus_watch_get_flags(g_watch[i]);
            pf[np].fd = dbus_watch_get_unix_fd(g_watch[i]);
            pf[np].events = (fl & DBUS_WATCH_READABLE ? POLLIN : 0) | (fl & DBUS_WATCH_WRITABLE ? POLLOUT : 0);
            pw[np++] = g_watch[i];
        }

        now = mono_ms();
        next = now + 1000;
        for (k = 0; k < SH_T_COUNT; k++) if (g_tdue[k] >= 0 && g_tdue[k] < next) next = g_tdue[k];
        for (k = 0; k < g_ntmo; k++)
            if (dbus_timeout_get_enabled(g_tmo[k].t) && g_tmo[k].due < next) next = g_tmo[k].due;
        if (g_x_retry_ms >= 0 && g_x_retry_ms < next) next = g_x_retry_ms;
        if (g_bus_retry_ms >= 0 && g_bus_retry_ms < next) next = g_bus_retry_ms;
        timeout = next <= now ? 0 : (int)(next - now);

        if (poll(pf, np, timeout) < 0 && errno != EINTR) {
            struct timespec ts = { 0, 100 * 1000000L };
            nanosleep(&ts, NULL);      /* should not happen; never spin */
            continue;
        }

        if (pf[0].revents & POLLIN) {
            char b[64];
            ssize_t n;
            int chld = 0, term = 0;
            while ((n = read(g_pipe[0], b, sizeof b)) > 0)
                for (i = 0; i < n; i++) { if (b[i] == 'C') chld = 1; else term = 1; }
            if (chld) reap();
            if (term) { slog("SIGTERM"); shell_on_sigterm(&g_core); }
        }
        for (i = 0; i < np; i++) {
            unsigned fl = 0;
            if (!pw[i] || !pf[i].revents) continue;
            for (k = 0; k < g_nwatch && g_watch[k] != pw[i]; k++) {}
            if (k == g_nwatch || !dbus_watch_get_enabled(pw[i])) continue;    /* removed meanwhile */
            if (pf[i].revents & POLLIN) fl |= DBUS_WATCH_READABLE;
            if (pf[i].revents & POLLOUT) fl |= DBUS_WATCH_WRITABLE;
            if (pf[i].revents & POLLERR) fl |= DBUS_WATCH_ERROR;
            if (pf[i].revents & POLLHUP) fl |= DBUS_WATCH_HANGUP;
            dbus_watch_handle(pw[i], fl);
        }
        if (g_conn) {
            int guard = 0;
            while (guard++ < 1000 && dbus_connection_dispatch(g_conn) == DBUS_DISPATCH_DATA_REMAINS) {}
        }
        if (li >= 0 && g_lsock >= 0 && pf[li].fd == g_lsock) {
            if (pf[li].revents & POLLOUT) l_flush();
            if (pf[li].revents & (POLLIN | POLLHUP | POLLERR)) l_read();
        }
        if (xi >= 0 && g_dpy) x_events();

        now = mono_ms();
        for (k = 0; k < g_ntmo; k++) {
            DBusTimeout *t = g_tmo[k].t;
            if (!dbus_timeout_get_enabled(t) || g_tmo[k].due > now) continue;
            g_tmo[k].due = now + dbus_timeout_get_interval(t);
            dbus_timeout_handle(t);          /* may add/remove timeouts: restart the scan */
            k = -1;
            now = mono_ms();
        }
        for (k = 0; k < SH_T_COUNT; k++)
            if (g_tdue[k] >= 0 && g_tdue[k] <= mono_ms()) { g_tdue[k] = -1; shell_on_timer(&g_core, k); }

        if (g_bus_lost && g_conn) {
            bus_teardown();
            shell_on_bus_down(&g_core);
            g_bus_retry_ms = mono_ms() + 500;
        }
        if (!g_conn && g_bus_retry_ms >= 0 && mono_ms() >= g_bus_retry_ms) {
            if (bus_connect()) { g_bus_retry_ms = -1; shell_on_bus_up(&g_core); query_park_status(); }
            else g_bus_retry_ms = mono_ms() + 500;
        }
        if (!g_dpy && g_x_retry_ms >= 0 && mono_ms() >= g_x_retry_ms) x_open();
    }
}

/* The installer's gate (AppUpgrade run_selftest) needs exit 0 AND "selftest ok": both only when every
 * X symbol the shell uses resolves, so a shell that could never draw is not installed (docs/37 M1). */
static int selftest(void)
{
    void *x = dlopen("libX11.so.6", RTLD_NOW);
    int maj = 0, min = 0, mic = 0, bad = 0;
    dbus_get_version(&maj, &min, &mic);
    printf("libdbus %d.%d.%d\n", maj, min, mic);
    if (!x) { printf("dlopen libX11.so.6: FAILED (%s)\n", dlerror()); bad = 1; }
    else {
        printf("dlopen libX11.so.6: ok\n");
#define XCHK(f) if (!dlsym(x, #f)) { printf("libX11.so.6: no symbol %s\n", #f); bad = 1; }
        XFUNCS(XCHK)
#undef XCHK
        dlclose(x);
    }
    if (bad) { printf("g80shell %s selftest FAILED\n", SHELL_VERSION); return 1; }
    printf("g80shell %s selftest ok\n", SHELL_VERSION);
    return 0;
}

int main(int argc, char **argv)
{
    int64_t t0 = mono_ms();
    ks_result ks;
    struct sigaction sa;
    int k, off = 0;
    const char *lang;

    if (argc > 1 && strcmp(argv[1], "--selftest") == 0) return selftest();
    if (argc > 1 && strcmp(argv[1], "--version") == 0) { printf("g80shell %s\n", SHELL_VERSION); return 0; }
    g_log_stderr = getenv("G80_LOG_STDERR") && strcmp(getenv("G80_LOG_STDERR"), "1") == 0;

    /* 1. kill switch, before D-Bus and X */
    log_open();
    slog("g80shell %s start, pid %d, wall %ld", SHELL_VERSION, (int)getpid(), (long)time(NULL));
    kill_switch_decide(ks_exists, ks_media, NULL, &ks);
    if (ks.rename_auto && rename(SHELL_DISABLED_AUTO, SHELL_DISABLED_AUTO_LAST) == 0)
        slog("disabled.auto -> disabled.auto.last");
    if (ks.unlink_once) unlink(SHELL_DISABLED_ONCE);
    if (ks.exec_factory) {
        slog("kill switch (%s): exec %s", ks.reason, SHELL_FACTORY_APP);
        cloexec_all();
        execv(SHELL_FACTORY_APP, argv);
        slog("exec %s failed: %s; staying as the shell (off)", SHELL_FACTORY_APP, strerror(errno));
        off = 1;
    }

    /* signals: self-pipe */
    if (pipe(g_pipe) == 0)
        for (k = 0; k < 2; k++) {
            fcntl(g_pipe[k], F_SETFD, FD_CLOEXEC);
            fcntl(g_pipe[k], F_SETFL, fcntl(g_pipe[k], F_GETFL) | O_NONBLOCK);
        }
    signal(SIGPIPE, SIG_IGN);
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    for (k = 0; k < SH_T_COUNT; k++) g_tdue[k] = -1;

    /* 2. D-Bus first */
    while (!bus_connect()) {
        struct timespec ts = { 0, 500 * 1000000L };
        if (g_got_term) { slog("SIGTERM before the bus came up: exit"); _exit(0); }
        nanosleep(&ts, NULL);
    }
    lang = shell_lang_from_argv(argc, argv);
    shell_init(&g_core, &ACTIONS, lang, off);
    shell_start(&g_core);
    query_park_status();
    slog("bus up, name requested %lld ms after exec (lang %s)", (long long)(mono_ms() - t0), lang);

    /* 3. X, 4. launcher, loop */
    x_open();
    shell_begin_launcher(&g_core);
    loop();
    return 0;
}
