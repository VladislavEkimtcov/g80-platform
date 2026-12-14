/* iBox stand-in on the MOST manager's D-Bus edge (SHIMS.md R11).
 *
 * Full SWDL (Software Download) and HMI stand-in for the Genesis G80 iBox ECU.
 * Simulates the exact D-Bus protocol exposed by DHAVN_MOSTManager on /swdl, /diagnosis,
 * and /hmi so the full iBox flashing sequence (docs/27) can be tested and verified
 * end-to-end inside the emulator without MOST ring hardware.
 *
 * Supported D-Bus interfaces on com.dhavn.mostmanager.qtdbus:
 *   1. /hmi (local.CHMIAdaptor)
 *      - SWVersion_Get -> SWVersionInfo(main, sub)
 *      - SetModeStatusIBOX(target, mode) -> ModeStatusIBOX(target, mode), SystemVisibilityHU(target, source)
 *      - Asserts HMIFunctionBlockVisible(true) and ConnectionStatusIBOX(1) on startup
 *   2. /diagnosis (local.CDiagnosisAdaptor)
 *      - GetMainSWVersion -> MainSWVersionStatus(["PR_DH_NA E400 20230627.", "18.02.20", ""])
 *        (measured on the car, excursion 8: 3 strings, trailing '.' on the main one)
 *   3. /swdl (local.CSWDLAdaptor)
 *      - Asserts iBoxSWDLFBlockVisible(true) on startup
 *      - SetReadHWIdentifier -> ReadHWIdentifier(2, "E400")
 *      - SetReadDevName -> ReadDevName(2, "ibox")
 *      - SetReadHWVersion -> ReadHWVersion(2, "1.0")
 *      - SetReadNumberofModule -> ReadNumberofModule(2, [1, 0, 0])
 *      - SetReadModuleVersion -> ReadModuleVersion(2, (infosize=1, moduletype=1, "E400"))  [flat (uus), OEM operator<< order]
 *      - SetReprogrammingMode(1) -> ReprogrammingMode(mode=1, status=3)
 *      - SetRequestDownload -> RequestDownload(status=3, moduletype, moduleindex, blocksize=63488, swdlchannel=2)
 *        (the iBox's OWN grant - it ignores the 0x8000 the master asks for; measured)
 *      Every SWDL ack carries DeviceID 0x501 (IBOX_DEVICE_ADDRESS), as measured -
 *      not the master's DeviceID 1 (findings F9).
 *      - SetPrepareFileTransferIBOX -> PrepareFileTransfer(status=3, size, name) + TransferDataAMS stream (0..n-1)
 *      - SetRequestTransferExit -> RequestTransferExit(status=3)
 *      - SetCheckActivateModule -> CheckActivateModule(status=3, md5)
 *      - SetReprogrammingMode(0) -> ReprogrammingMode(mode=0, status=3); after a verified module
 *        also UpdateProgressingInfoStatus(2, 1) -> (2, 2). A write-free backout (no module
 *        verified) emits nothing further (car: quiet; F9) unless ibox_swdl.backout_status is set.
 *
 * Test knobs in /tmp:
 *   /tmp/ibox_swdl.hwidentifier   - Custom HW ID string (default "E400")
 *   /tmp/ibox_swdl.swversion      - Custom SW version string (default "PR_DH_NA E400 20230627")
 *   /tmp/ibox_swdl.install_status - Final install status code (default 2 = success; 17 = fail)
 *   /tmp/ibox_swdl.fail_at        - Method name to fail / drop (e.g. SetCheckActivateModule)
 *   /tmp/ibox_swdl.update_cfg     - If present, simulate wedged recovery state: drop SetReprogrammingMode(1) (docs/28)
 *   /tmp/ibox_swdl.delay_ms       - Artificial delay in milliseconds
 *   /tmp/ibox_swdl.blocksize      - RequestDownload grant (default 63488, the measured E400 value)
 *   /tmp/ibox_swdl.backout_status - If set, emit UpdateProgressingInfoStatus(2, N) after a
 *                                   write-free ReprogrammingMode(0) (capture watch-window test)
 *   /tmp/ibox_swdl.reply_device   - Override the reply DeviceID (default 0x501; e.g. 1282 = AMP
 *                                   to test the flasher's genuine-iBox check)
 *   /tmp/ibox_swdl.fblock_drop    - If present, emit iBoxSWDLFBlockVisible(false) at the
 *                                   start of the block pump to simulate the iBox SWDL FBlock
 *                                   dropping mid-transfer (docs/27 §3.6). Content "recover"
 *                                   also re-emits (true) afterwards to exercise the retry path.
 *   /tmp/ibox_swdl.recovery_stuck - If present, the post-flash install always strands the iBox
 *                                   in recovery (even for a good package).
 *   /tmp/ibox_swdl.in_recovery    - STATE, written by the stand-in (F16): the iBox rebooted into
 *                                   recovery and could not install. While it exists every /swdl,
 *                                   /diagnosis and /hmi call gets a bare 'true' and NO signal (the
 *                                   iBox is off MOST). rm it = the root-adb rescue (docs/28).
 *
 * Install model (F16, car 2026-11-24): after mode 0 the iBox reports status 1, leaves MOST
 * (iBoxSWDLFBlockVisible(false)) and reboots into recovery. Recovery's update-binary only reads
 * META-INF/com/google/android/updater-script; the stand-in opens the update.zip path it was
 * handed in PrepareFileTransfer and checks the zip central directory for that entry and the
 * update-binary. Present: back on MOST, status 2 (or the install_status knob), new version.
 * Absent: in_recovery, silent forever (the car's "Installation aborted." + menu loop).
 *
 * Headless self-register (SHIMS R11, findings.md F6):
 *   Normally this .so is LD_PRELOADed into the real DHAVN_MOSTManager, which claims the
 *   service name; we piggyback by hooking dbus_bus_register() to install our filter.
 *   For a headless bench run with NO real MOSTManager, set the env var
 *   G80_IBOX_MOST_SELFREG=1 in the process this .so is preloaded into (e.g.
 *   `G80_IBOX_MOST_SELFREG=1 LD_PRELOAD=libibox_most.so sleep infinity`): a library
 *   constructor then opens the session bus itself, claims com.dhavn.mostmanager.qtdbus,
 *   installs the same filter, and runs a dispatch loop so /swdl and /diagnosis are
 *   reachable with no MOSTManager running. Set it ONLY when no real MOSTManager is up.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <syslog.h>
#include <pthread.h>

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;
typedef struct DBusError DBusError;
typedef struct { void *p[3]; uint32_t d[2]; int pad[9]; void *q; } DBusMessageIter;  /* >= real size */
typedef int (*DBusHandleMessageFunction)(DBusConnection *, DBusMessage *, void *);

extern int dbus_connection_add_filter(DBusConnection *, DBusHandleMessageFunction, void *, void (*)(void *));
extern int dbus_message_get_type(DBusMessage *);
extern const char *dbus_message_get_member(DBusMessage *);
extern const char *dbus_message_get_path(DBusMessage *);
extern const char *dbus_message_get_interface(DBusMessage *);
extern int dbus_message_iter_init(DBusMessage *, DBusMessageIter *);
extern int dbus_message_iter_get_arg_type(DBusMessageIter *);
extern void dbus_message_iter_get_basic(DBusMessageIter *, void *);
extern int dbus_message_iter_next(DBusMessageIter *);
extern int dbus_message_iter_recurse(DBusMessageIter *, DBusMessageIter *);

extern void dbus_message_iter_init_append(DBusMessage *, DBusMessageIter *);
extern int dbus_message_iter_open_container(DBusMessageIter *, int, const char *, DBusMessageIter *);
extern int dbus_message_iter_close_container(DBusMessageIter *, DBusMessageIter *);
extern int dbus_message_iter_append_basic(DBusMessageIter *, int, const void *);
extern int dbus_message_iter_append_fixed_array(DBusMessageIter *, int, const void *, int);

extern DBusMessage *dbus_message_new_signal(const char *, const char *, const char *);
extern DBusMessage *dbus_message_new_method_return(DBusMessage *);
extern int dbus_message_append_args(DBusMessage *, int, ...);
extern int dbus_connection_send(DBusConnection *, DBusMessage *, uint32_t *);
extern void dbus_connection_flush(DBusConnection *);
extern void dbus_message_unref(DBusMessage *);
extern void *dbus_connection_ref(DBusConnection *);
extern void dbus_connection_unref(DBusConnection *);

/* libdbus symbols used only by the headless self-register path (TASK 2 / F6) */
extern void dbus_threads_init_default(void);
extern DBusConnection *dbus_bus_get(int, DBusError *);
extern int dbus_bus_request_name(DBusConnection *, const char *, unsigned int, DBusError *);
extern int dbus_connection_read_write_dispatch(DBusConnection *, int);
extern void dbus_connection_set_exit_on_disconnect(DBusConnection *, int);
extern void dbus_error_init(DBusError *);
extern int dbus_error_is_set(const DBusError *);
extern void dbus_error_free(DBusError *);

#define DBUS_MESSAGE_TYPE_METHOD_CALL 1
#define DBUS_HANDLER_RESULT_HANDLED 0
#define DBUS_HANDLER_RESULT_NOT_YET_HANDLED 1

#define DBUS_TYPE_INVALID 0
#define DBUS_TYPE_BYTE 'y'
#define DBUS_TYPE_BOOLEAN 'b'
#define DBUS_TYPE_INT16 'n'
#define DBUS_TYPE_UINT16 'q'
#define DBUS_TYPE_INT32 'i'
#define DBUS_TYPE_UINT32 'u'
#define DBUS_TYPE_INT64 'x'
#define DBUS_TYPE_UINT64 't'
#define DBUS_TYPE_STRING 's'
#define DBUS_TYPE_ARRAY 'a'
#define DBUS_TYPE_VARIANT 'v'
#define DBUS_TYPE_STRUCT 'r'

#define IBOX_SWDLID 2
/* DeviceID the iBox's replies carry: MOSTManager's IBOX shadow stamps every
 * reply with sourceDeviceID = IBOX_DEVICE_ADDRESS 0x501 (MOSTStructures.h).
 * Measured on the car 2026-11-22 (excursion 8): 1281 on every ack. */
#define DEFAULT_DEVICE_ID 0x501
#define IBOX_GRANT_BLOCKSIZE 63488
#define DEFAULT_SENDER_HANDLE 1
#define STATUS_RESULTACK 3
#define STATUS_ERROR 4

/* Flash-commit tracking: a real iBox reports the NEW firmware version only after
 * a flash is COMMITTED -- CheckActivateModule returns OK (module verified) and
 * then ReprogrammingNormalMode(0) resumes normal operation. We model that so a
 * headless end-to-end flash is observable (version changes). Capture/backout
 * paths drive ReprogrammingMode(0) WITHOUT a prior CheckActivateModule OK, so
 * they never flip this -- a write-free capture must leave the version unchanged. */
static volatile int g_check_activate_ok = 0;  /* module verified+activated this session */
static volatile int g_flash_committed   = 0;  /* ...and normal mode resumed -> new fw live */
static volatile int g_pkg_installable   = -1; /* update.zip layout as recovery reads it; -1 = unseen */

#define RECOVERY_SCRIPT "META-INF/com/google/android/updater-script"
#define RECOVERY_BINARY "META-INF/com/google/android/update-binary"
#define IN_RECOVERY_FLAG "/tmp/ibox_swdl.in_recovery"

/* Does the zip at `path` have a central-directory entry named exactly `name`?
 * 1 = yes, 0 = no, -1 = unreadable / not a zip. Mirrors mzFindZipEntry. */
static int zip_has_entry(const char *path, const char *name) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long len = ftell(f);
    if (len < 22 || len > 64L * 1024 * 1024) { fclose(f); return -1; }
    unsigned char *buf = malloc((size_t)len);
    if (!buf) { fclose(f); return -1; }
    rewind(f);
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    if ((long)got != len) { free(buf); return -1; }
    long eocd = -1;
    for (long i = len - 22; i >= 0 && i >= len - 22 - 65535; i--) {
        if (buf[i] == 'P' && buf[i + 1] == 'K' && buf[i + 2] == 5 && buf[i + 3] == 6) { eocd = i; break; }
    }
    int found = -1;
    if (eocd >= 0) {
        unsigned entries = buf[eocd + 10] | (buf[eocd + 11] << 8);
        unsigned long cd = buf[eocd + 16] | (buf[eocd + 17] << 8) | (buf[eocd + 18] << 16) | ((unsigned long)buf[eocd + 19] << 24);
        size_t nlen = strlen(name);
        found = 0;
        for (unsigned e = 0; e < entries; e++) {
            if (cd + 46 > (unsigned long)len || memcmp(buf + cd, "PK\1\2", 4) != 0) { found = -1; break; }
            unsigned fn = buf[cd + 28] | (buf[cd + 29] << 8);
            unsigned ex = buf[cd + 30] | (buf[cd + 31] << 8);
            unsigned cm = buf[cd + 32] | (buf[cd + 33] << 8);
            if (cd + 46 + fn > (unsigned long)len) { found = -1; break; }
            if (fn == nlen && memcmp(buf + cd + 46, name, nlen) == 0) { found = 1; break; }
            cd += 46 + fn + ex + cm;
        }
    }
    free(buf);
    return found;
}

/* Headless self-register (TASK 2 / F6) */
#define DBUS_BUS_SESSION 0
#define DBUS_NAME_FLAG_DO_NOT_QUEUE 0x4
#define DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER 1
#define DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER 4
#define SERVICE_NAME "com.dhavn.mostmanager.qtdbus"

/* Concrete DBusError layout (opaque above) so the headless path can allocate one
 * on the stack and read .message for logging. Matches libdbus-1's struct DBusError. */
typedef struct { const char *name; const char *message;
                 unsigned int dummies; void *padding1; } DBusErrorReal;

/* Helper: read uint32 from iterator with type flexibility */
static int read_uint(DBusMessageIter *it, uint32_t *out) {
    int t = dbus_message_iter_get_arg_type(it);
    if (t == DBUS_TYPE_UINT32 || t == DBUS_TYPE_INT32) {
        dbus_message_iter_get_basic(it, out);
        return 1;
    }
    if (t == DBUS_TYPE_BYTE) {
        uint8_t b;
        dbus_message_iter_get_basic(it, &b);
        *out = b;
        return 1;
    }
    if (t == DBUS_TYPE_UINT16 || t == DBUS_TYPE_INT16) {
        uint16_t w;
        dbus_message_iter_get_basic(it, &w);
        *out = w;
        return 1;
    }
    return 0;
}

/* Test knobs */
static int should_fail(const char *step_name) {
    char buf[128];
    FILE *f = fopen("/tmp/ibox_swdl.fail_at", "r");
    if (!f) return 0;
    if (fgets(buf, sizeof(buf), f)) {
        size_t l = strlen(buf);
        while (l > 0 && (buf[l - 1] == '\r' || buf[l - 1] == '\n' || buf[l - 1] == ' ')) buf[--l] = '\0';
        if (strstr(buf, step_name)) {
            fclose(f);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: injecting failure for [%s]", step_name);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static unsigned read_knob_uint(const char *path, unsigned def) {
    unsigned v = def;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%u", &v) != 1) v = def;
        fclose(f);
    }
    return v;
}

static uint16_t reply_device(void) {
    return (uint16_t)read_knob_uint("/tmp/ibox_swdl.reply_device", DEFAULT_DEVICE_ID);
}

static unsigned get_install_status(void) {
    unsigned st = 2; /* 2 = success */
    FILE *f = fopen("/tmp/ibox_swdl.install_status", "r");
    if (f) {
        if (fscanf(f, "%u", &st) != 1) st = 2;
        fclose(f);
    }
    return st;
}

static void apply_test_delay(void) {
    unsigned ms = 0;
    FILE *f = fopen("/tmp/ibox_swdl.delay_ms", "r");
    if (f) {
        if (fscanf(f, "%u", &ms) == 1 && ms > 0) {
            usleep(ms * 1000);
        }
        fclose(f);
    }
}

static const char *get_hw_identifier(char *buf, size_t maxlen) {
    const char *def_hw = "E400";
    FILE *f = fopen("/tmp/ibox_swdl.hwidentifier", "r");
    if (f) {
        if (fgets(buf, maxlen, f)) {
            size_t l = strlen(buf);
            while (l > 0 && (buf[l - 1] == '\r' || buf[l - 1] == '\n')) buf[--l] = '\0';
            if (l > 0) { fclose(f); return buf; }
        }
        fclose(f);
    }
    return def_hw;
}

static const char *get_sw_version(char *buf, size_t maxlen) {
    const char *def_sw = "PR_DH_NA E400 20230627";
    FILE *f = fopen("/tmp/ibox_swdl.swversion", "r");
    if (!f) f = fopen("/tmp/ibox_most.swversion", "r");
    if (f) {
        if (fgets(buf, maxlen, f)) {
            size_t l = strlen(buf);
            while (l > 0 && (buf[l - 1] == '\r' || buf[l - 1] == '\n')) buf[--l] = '\0';
            if (l > 0) { fclose(f); return buf; }
        }
        fclose(f);
    }
    return def_sw;
}

/* The sub-build string reported alongside the main SW version. Before a
 * committed flash it is the current build; after one it advances to the next
 * build, modelling a real iBox reporting new firmware post-flash. Both values
 * are file-overridable (/tmp/ibox_swdl.subversion[.after]) for scripted runs. */
static const char *get_sub_version(char *buf, size_t maxlen) {
    const char *path = g_flash_committed ? "/tmp/ibox_swdl.subversion.after"
                                          : "/tmp/ibox_swdl.subversion";
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(buf, maxlen, f)) {
            size_t l = strlen(buf);
            while (l > 0 && (buf[l - 1] == '\r' || buf[l - 1] == '\n')) buf[--l] = '\0';
            if (l > 0) { fclose(f); return buf; }
        }
        fclose(f);
    }
    return g_flash_committed ? "18.02.21" : "18.02.20";
}

static void send_method_return_bool(DBusConnection *conn, DBusMessage *msg, int val) {
    DBusMessage *reply = dbus_message_new_method_return(msg);
    if (!reply) return;
    int bval = val ? 1 : 0;
    dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN, &bval, DBUS_TYPE_INVALID);
    dbus_connection_send(conn, reply, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(reply);
}

/* Signal sender helpers for SWDL */

static void send_signal_variant_struct_5u(DBusConnection *conn, const char *sig_name,
                                         uint32_t s0, uint32_t s1, uint16_t s2, uint32_t s3, uint32_t s4) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", sig_name);
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuquu)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s4);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_request_download(DBusConnection *conn, uint32_t s0, uint32_t s1, uint16_t s2,
                                        uint32_t s3, uint32_t mtype, uint32_t mindex,
                                        uint32_t blksize, uint32_t chan) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "RequestDownload");
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuquuuuu)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &mtype);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &mindex);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &blksize);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &chan);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_prepare_file_transfer(DBusConnection *conn, uint32_t s0, uint32_t s1, uint16_t s2,
                                             uint32_t s3, uint64_t fsize, const char *fname) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "PrepareFileTransfer");
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuquts)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT64, &fsize);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_STRING, &fname);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_transfer_data_ams(DBusConnection *conn, uint32_t s0, uint32_t s1, uint16_t s2,
                                         uint32_t s3, uint64_t blk_cnt) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "TransferDataAMS");
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter, arr_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuqutay)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT64, &blk_cnt);
    dbus_message_iter_open_container(&struct_iter, DBUS_TYPE_ARRAY, "y", &arr_iter);
    dbus_message_iter_close_container(&struct_iter, &arr_iter);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_request_transfer_exit(DBusConnection *conn, uint32_t s0, uint32_t s1, uint16_t s2, uint32_t s3) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "RequestTransferExit");
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuqu)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_check_activate_module(DBusConnection *conn, uint32_t s0, uint32_t s1, uint16_t s2,
                                             uint32_t s3, const uint8_t *checksum16) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "CheckActivateModule");
    if (!sig) return;
    DBusMessageIter iter, var_iter, struct_iter, arr_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uuquay)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s0);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s1);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT16, &s2);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &s3);
    dbus_message_iter_open_container(&struct_iter, DBUS_TYPE_ARRAY, "y", &arr_iter);
    for (int k = 0; k < 16; k++) {
        uint8_t b = checksum16 ? checksum16[k] : 0;
        dbus_message_iter_append_basic(&arr_iter, DBUS_TYPE_BYTE, &b);
    }
    dbus_message_iter_close_container(&struct_iter, &arr_iter);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_read_module_version(DBusConnection *conn, uint32_t swdlid,
                                           uint32_t mtype, const char *mver) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "ReadModuleVersion");
    if (!sig) return;
    /* Ground truth: the OEM operator<< for SModuleVersionListInfo
     * (DHAVN_MOSTManager_MOSTStructures.h) opens ONE struct, writes `infosize`,
     * then loops writing moduletype,moduleversion with NO array/struct wrapper.
     * So one module is a FLAT (infosize:u, moduletype:u, version:s) -> the real
     * E400 car shape (1, 1, 'PR...') captured 2026-11-22 (findings F7/F8, SHIMS R11).
     * The leading field is the COUNT, not the type; for N modules it would be
     * (N, t1, v1, ..., tN, vN) and the variant signature would grow with N. */
    DBusMessageIter iter, var_iter, struct_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &swdlid);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, "(uus)", &var_iter);
    dbus_message_iter_open_container(&var_iter, DBUS_TYPE_STRUCT, NULL, &struct_iter);
    uint32_t infosize = 1;   /* one module */
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &infosize);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_UINT32, &mtype);
    dbus_message_iter_append_basic(&struct_iter, DBUS_TYPE_STRING, &mver);
    dbus_message_iter_close_container(&var_iter, &struct_iter);
    dbus_message_iter_close_container(&iter, &var_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

static void send_signal_read_number_of_module(DBusConnection *conn, uint32_t swdlid,
                                              uint8_t code, uint8_t data, uint8_t boot) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "ReadNumberofModule");
    if (!sig) return;
    DBusMessageIter iter, arr_iter;
    dbus_message_iter_init_append(sig, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &swdlid);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "y", &arr_iter);
    uint8_t bytes[3] = { code, data, boot };
    const uint8_t *pbytes = bytes;
    dbus_message_iter_append_fixed_array(&arr_iter, DBUS_TYPE_BYTE, &pbytes, 3);
    dbus_message_iter_close_container(&iter, &arr_iter);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

/* Background thread to simulate internal iBox flashing completion */
struct InstallSimArgs {
    DBusConnection *conn;
};

static void send_fblock_visible(DBusConnection *conn, int state);

static void *install_sim_thread(void *arg) {
    struct InstallSimArgs *args = (struct InstallSimArgs *)arg;
    DBusConnection *conn = args->conn;
    free(args);

    /* 1. Emit progress: status 1 */
    usleep(250000);
    uint32_t swdlid = IBOX_SWDLID;
    uint32_t st_prog = 1;
    DBusMessage *sig1 = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "UpdateProgressingInfoStatus");
    if (sig1) {
        dbus_message_append_args(sig1, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_UINT32, &st_prog, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, sig1, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig1);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: emitted UpdateProgressingInfoStatus(2, 1)");
    }

    /* 2. The iBox leaves MOST and reboots into recovery (car: +19.6 s, F16) */
    usleep(250000);
    send_fblock_visible(conn, 0);
    syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: iBox off MOST (rebooting into recovery)");
    if (g_pkg_installable != 1 || access("/tmp/ibox_swdl.recovery_stuck", F_OK) == 0) {
        FILE *rf = fopen(IN_RECOVERY_FLAG, "w");
        if (rf) {
            fprintf(rf, "%s\n", g_pkg_installable == 1 ? "recovery_stuck knob"
                                                       : "Installation aborted. (no " RECOVERY_SCRIPT ")");
            fclose(rf);
        }
        syslog(LOG_LOCAL0 | LOG_WARNING, "g80emu ibox swdl shim: recovery could not install -> iBox stays in recovery, silent (F16)");
        dbus_connection_unref(conn);
        return NULL;
    }

    /* 3. Install burns, iBox back on MOST with the new firmware */
    usleep(250000);
    g_flash_committed = 1;
    send_fblock_visible(conn, 1);
    uint32_t final_st = get_install_status();
    DBusMessage *sig2 = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "UpdateProgressingInfoStatus");
    if (sig2) {
        dbus_message_append_args(sig2, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_UINT32, &final_st, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, sig2, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(sig2);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: emitted UpdateProgressingInfoStatus(2, %u)", final_st);
    }

    dbus_connection_unref(conn);
    return NULL;
}

/* Parsers for complex structs in method calls */

static int parse_file_info(DBusMessage *msg, uint32_t *fsize, char *fname, size_t maxlen, uint32_t *blksize,
                           char *fpath, size_t pathlen) {
    DBusMessageIter it, sub, s_it;
    if (!dbus_message_iter_init(msg, &it)) return 0;
    int t = dbus_message_iter_get_arg_type(&it);
    if (t == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &sub);
        if (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&sub, &s_it);
        } else return 0;
    } else if (t == DBUS_TYPE_STRUCT) {
        dbus_message_iter_recurse(&it, &s_it);
    } else return 0;

    if (!read_uint(&s_it, fsize)) return 0;
    if (!dbus_message_iter_next(&s_it)) return 0;
    if (dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING) {
        const char *s = NULL;
        dbus_message_iter_get_basic(&s_it, &s);
        if (s) {
            strncpy(fname, s, maxlen - 1);
            fname[maxlen - 1] = '\0';
        }
    }
    if (!dbus_message_iter_next(&s_it)) return 0;
    if (!read_uint(&s_it, blksize)) return 0;
    /* (ususu): size, name, blocksize, PATH, transfertype */
    if (dbus_message_iter_next(&s_it) && dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING) {
        const char *s = NULL;
        dbus_message_iter_get_basic(&s_it, &s);
        if (s && fpath) {
            strncpy(fpath, s, pathlen - 1);
            fpath[pathlen - 1] = '\0';
        }
    }
    return 1;
}

static int parse_reprogramming_mode(DBusMessage *msg, uint32_t *mode) {
    DBusMessageIter it, sub, s_it;
    if (!dbus_message_iter_init(msg, &it)) return 0;
    int t = dbus_message_iter_get_arg_type(&it);
    if (t == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &sub);
        if (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&sub, &s_it);
        } else return 0;
    } else if (t == DBUS_TYPE_STRUCT) {
        dbus_message_iter_recurse(&it, &s_it);
    } else return 0;

    uint32_t dummy = 0;
    if (!read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, mode)) return 0;
    return 1;
}

static int parse_request_download(DBusMessage *msg, uint32_t *mtype, uint32_t *mindex, uint32_t *blksize, uint32_t *chan) {
    DBusMessageIter it, sub, s_it;
    if (!dbus_message_iter_init(msg, &it)) return 0;
    int t = dbus_message_iter_get_arg_type(&it);
    if (t == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &sub);
        if (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&sub, &s_it);
        } else return 0;
    } else if (t == DBUS_TYPE_STRUCT) {
        dbus_message_iter_recurse(&it, &s_it);
    } else return 0;

    uint32_t dummy = 0;
    if (!read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, mtype)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, mindex)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, blksize)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, chan)) return 0;
    return 1;
}

static int parse_check_activate(DBusMessage *msg, uint8_t *checksum_out) {
    DBusMessageIter it, sub, s_it, arr_it;
    if (!dbus_message_iter_init(msg, &it)) return 0;
    int t = dbus_message_iter_get_arg_type(&it);
    if (t == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &sub);
        if (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRUCT) {
            dbus_message_iter_recurse(&sub, &s_it);
        } else return 0;
    } else if (t == DBUS_TYPE_STRUCT) {
        dbus_message_iter_recurse(&it, &s_it);
    } else return 0;

    uint32_t dummy = 0;
    if (!read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it) || !read_uint(&s_it, &dummy)) return 0;
    if (!dbus_message_iter_next(&s_it)) return 0;
    if (dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&s_it, &arr_it);
        for (int k = 0; k < 16; k++) {
            if (dbus_message_iter_get_arg_type(&arr_it) != DBUS_TYPE_BYTE) break;
            dbus_message_iter_get_basic(&arr_it, &checksum_out[k]);
            dbus_message_iter_next(&arr_it);
        }
    }
    return 1;
}

/* Emit iBoxSWDLFBlockVisible(bool) on /swdl */
static void send_fblock_visible(DBusConnection *conn, int state) {
    DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "iBoxSWDLFBlockVisible");
    if (!sig) return;
    int bval = state ? 1 : 0;
    dbus_message_append_args(sig, DBUS_TYPE_BOOLEAN, &bval, DBUS_TYPE_INVALID);
    dbus_connection_send(conn, sig, NULL);
    dbus_connection_flush(conn);
    dbus_message_unref(sig);
}

/* Error-path knob (docs/27 §3.6): if /tmp/ibox_swdl.fblock_drop exists, simulate the iBox
 * SWDL FBlock dropping mid-transfer by emitting iBoxSWDLFBlockVisible(false). If the file's
 * content contains "recover", also re-emit (true) to exercise the vanilla retry path. */
static void maybe_emit_fblock_drop(DBusConnection *conn) {
    char buf[32] = {0};
    int recover = 0;
    FILE *f = fopen("/tmp/ibox_swdl.fblock_drop", "r");
    if (!f) return;
    if (fgets(buf, sizeof(buf), f) && strstr(buf, "recover")) recover = 1;
    fclose(f);
    send_fblock_visible(conn, 0);
    syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: fblock_drop -> iBoxSWDLFBlockVisible(false)");
    if (recover) {
        send_fblock_visible(conn, 1);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: fblock_drop recover -> iBoxSWDLFBlockVisible(true)");
    }
}

/* Main D-Bus message filter */
static int filter(DBusConnection *conn, DBusMessage *msg, void *data) {
    (void)data;
    if (dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    const char *member = dbus_message_get_member(msg);
    const char *path = dbus_message_get_path(msg);
    if (!member || !path) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    apply_test_delay();

    /* F16: an iBox sitting in recovery is off MOST. MOSTManager still answers the
     * method call (true) but no iBox signal ever comes back. */
    if ((!strcmp(path, "/swdl") || !strcmp(path, "/diagnosis") || !strcmp(path, "/hmi"))
        && access(IN_RECOVERY_FLAG, F_OK) == 0) {
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: %s %s ignored - iBox in recovery (F16)", path, member);
        send_method_return_bool(conn, msg, 1);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    /* -------------------------------------------------------- /diagnosis */
    if (!strcmp(path, "/diagnosis")) {
        if (!strcmp(member, "GetMainSWVersion")) {
            char buf[64], sbuf[64];
            const char *raw_sw = get_sw_version(buf, sizeof(buf));
            const char *sub_sw = get_sub_version(sbuf, sizeof(sbuf));
            const char *empty = "";
            /* measured: the main string ends in '.', and a third empty string follows */
            char dbuf[80];
            size_t rl = strlen(raw_sw);
            snprintf(dbuf, sizeof(dbuf), (rl && raw_sw[rl - 1] == '.') ? "%s" : "%s.", raw_sw);
            const char *main_sw = dbuf;
            DBusMessage *sig = dbus_message_new_signal("/diagnosis", "local.CDiagnosisAdaptor", "MainSWVersionStatus");
            if (sig) {
                DBusMessageIter iter, arr_iter;
                dbus_message_iter_init_append(sig, &iter);
                dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "s", &arr_iter);
                dbus_message_iter_append_basic(&arr_iter, DBUS_TYPE_STRING, &main_sw);
                dbus_message_iter_append_basic(&arr_iter, DBUS_TYPE_STRING, &sub_sw);
                dbus_message_iter_append_basic(&arr_iter, DBUS_TYPE_STRING, &empty);
                dbus_message_iter_close_container(&iter, &arr_iter);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox diagnosis shim: answered MainSWVersionStatus [%s]", main_sw);
            }
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    /* -------------------------------------------------------- /swdl */
    if (!strcmp(path, "/swdl")) {
        if (should_fail(member)) {
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: dropped [%s] due to fail_at knob", member);
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        /* 1. Identification: SetReadHWIdentifier */
        if (!strcmp(member, "SetReadHWIdentifier")) {
            char buf[32];
            const char *hwid = get_hw_identifier(buf, sizeof(buf));
            uint32_t swdlid = IBOX_SWDLID;
            DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "ReadHWIdentifier");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_STRING, &hwid, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReadHWIdentifier [%s]", hwid);
            }
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 2. Identification: SetReadDevName */
        if (!strcmp(member, "SetReadDevName")) {
            const char *dev = "ibox";
            uint32_t swdlid = IBOX_SWDLID;
            DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "ReadDevName");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_STRING, &dev, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReadDevName [%s]", dev);
            }
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 3. Identification: SetReadHWVersion */
        if (!strcmp(member, "SetReadHWVersion")) {
            const char *hwv = "1.0";
            uint32_t swdlid = IBOX_SWDLID;
            DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "ReadHWVersion");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_STRING, &hwv, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReadHWVersion [%s]", hwv);
            }
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 4. Identification: SetReadNumberofModule */
        if (!strcmp(member, "SetReadNumberofModule")) {
            send_signal_read_number_of_module(conn, IBOX_SWDLID, 1, 0, 0);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReadNumberofModule code=1 data=0 boot=0");
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 5. Identification: SetReadModuleVersion */
        if (!strcmp(member, "SetReadModuleVersion")) {
            send_signal_read_module_version(conn, IBOX_SWDLID, 1, "E400");
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReadModuleVersion E400");
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 6. Reprogramming Mode (mode=1 or mode=0) */
        if (!strcmp(member, "SetReprogrammingMode")) {
            uint32_t mode = 1;
            parse_reprogramming_mode(msg, &mode);
            if (mode == 1 && access("/tmp/ibox_swdl.update_cfg", F_OK) == 0) {
                syslog(LOG_LOCAL0 | LOG_WARNING, "g80emu ibox swdl shim: /tmp/ibox_swdl.update_cfg present -> dropping SetReprogrammingMode(1) (stuck state)");
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            }
            send_signal_variant_struct_5u(conn, "ReprogrammingMode", STATUS_RESULTACK, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE, mode);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered ReprogrammingMode mode=%u", mode);

            if (mode == 1) {
                /* Real iBox: mode 1 wipes /update and starts a fresh download
                 * history (docs/27 step 1), so a prior verify no longer counts. */
                g_check_activate_ok = 0;
                g_pkg_installable = -1;
            }
            if (mode == 0) {
                /* Normal mode resumed. If a module was just verified+activated
                 * (real flash, not a write-free capture backout), the new
                 * firmware is now live -> reported version advances. */
                /* (g_flash_committed flips in install_sim_thread once recovery
                 * really installed - a stranded iBox keeps its old version) */
                if (!g_check_activate_ok) {
                    /* Write-free backout (capture / pre-write abort): nothing was
                     * downloaded, so no install runs. The car stayed quiet in the
                     * window we observed (excursion 8); a longer window is open
                     * question F9 - inject a status here to test the watcher. */
                    unsigned bs = read_knob_uint("/tmp/ibox_swdl.backout_status", 0);
                    if (bs) {
                        uint32_t swdlid = IBOX_SWDLID, st = bs;
                        DBusMessage *sig = dbus_message_new_signal("/swdl", "local.CSWDLAdaptor", "UpdateProgressingInfoStatus");
                        if (sig) {
                            dbus_message_append_args(sig, DBUS_TYPE_UINT32, &swdlid, DBUS_TYPE_UINT32, &st, DBUS_TYPE_INVALID);
                            dbus_connection_send(conn, sig, NULL);
                            dbus_connection_flush(conn);
                            dbus_message_unref(sig);
                        }
                        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: backout knob emitted UpdateProgressingInfoStatus(2, %u)", bs);
                    }
                    send_method_return_bool(conn, msg, 1);
                    return DBUS_HANDLER_RESULT_HANDLED;
                }
                /* Mode 0 after a verified module: simulate the iBox-internal install */
                struct InstallSimArgs *args = malloc(sizeof(struct InstallSimArgs));
                if (args) {
                    args->conn = dbus_connection_ref(conn);
                    pthread_t th;
                    pthread_create(&th, NULL, install_sim_thread, args);
                    pthread_detach(th);
                }
            }
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 7. Request Download */
        if (!strcmp(member, "SetRequestDownload")) {
            uint32_t mtype = 1, mindex = 1, blksize = 63488, chan = 2;
            parse_request_download(msg, &mtype, &mindex, &blksize, &chan);
            /* The real iBox answers with ITS OWN block size (63488) whatever the
             * master requested (0x8000) - measured, excursion 8. Never echo. */
            blksize = read_knob_uint("/tmp/ibox_swdl.blocksize", IBOX_GRANT_BLOCKSIZE);
            if (blksize == 0) blksize = IBOX_GRANT_BLOCKSIZE;
            if (chan == 0) chan = 2;
            send_signal_request_download(conn, STATUS_RESULTACK, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE, mtype, mindex, blksize, chan);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered RequestDownload blocksize=%u channel=%u", blksize, chan);
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 8. Prepare File Transfer & Block Pump */
        if (!strcmp(member, "SetPrepareFileTransferIBOX")) {
            uint32_t fsize = 0, blksize = 63488;
            char fname[128] = "unknown";
            char fpath[512] = "";
            parse_file_info(msg, &fsize, fname, sizeof(fname), &blksize, fpath, sizeof(fpath));
            if (blksize == 0) blksize = 63488;
            if (!strcmp(fname, "update.zip") && fpath[0]) {
                /* What the iBox recovery will open after the reboot (F16) */
                int sc = zip_has_entry(fpath, RECOVERY_SCRIPT);
                int bi = zip_has_entry(fpath, RECOVERY_BINARY);
                g_pkg_installable = (sc == 1 && bi == 1);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: update.zip %s: updater-script=%d update-binary=%d -> recovery %s",
                       fpath, sc, bi, g_pkg_installable ? "can install" : "WILL ABORT (F16)");
            }

            /* Send PrepareFileTransfer ResultAck */
            send_signal_prepare_file_transfer(conn, STATUS_RESULTACK, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE, fsize, fname);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered PrepareFileTransfer file=%s size=%u", fname, fsize);

            /* Error-path knob: optionally drop the SWDL FBlock mid-transfer (docs/27 §3.6) */
            maybe_emit_fblock_drop(conn);

            /* Stream TransferDataAMS block ACKs */
            uint64_t total_blocks = (fsize + blksize - 1) / blksize;
            if (fsize == 0) total_blocks = 1;
            for (uint64_t b = 0; b < total_blocks; b++) {
                send_signal_transfer_data_ams(conn, STATUS_RESULTACK, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE, b);
            }
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: streamed %llu TransferDataAMS block ACKs", (unsigned long long)total_blocks);
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 9. Request Transfer Exit */
        if (!strcmp(member, "SetRequestTransferExit")) {
            send_signal_request_transfer_exit(conn, STATUS_RESULTACK, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered RequestTransferExit");
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        /* 10. Check & Activate Module (MD5 verification) */
        if (!strcmp(member, "SetCheckActivateModule")) {
            uint8_t md5[16] = {0};
            parse_check_activate(msg, md5);
            uint32_t status = STATUS_RESULTACK;
            if (should_fail("CheckActivateModule")) {
                status = STATUS_ERROR;
            }
            if (status == STATUS_RESULTACK) g_check_activate_ok = 1;  /* module verified+activated */
            send_signal_check_activate_module(conn, status, IBOX_SWDLID, reply_device(), DEFAULT_SENDER_HANDLE, md5);
            syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: answered CheckActivateModule status=%u", status);
            send_method_return_bool(conn, msg, 1);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    /* -------------------------------------------------------- /hmi */
    if (!strcmp(path, "/hmi")) {
        if (!strcmp(member, "SWVersion_Get")) {
            char buf[64];
            const char *main_sw = get_sw_version(buf, sizeof(buf));
            const char *sub_sw = "";
            DBusMessage *sig = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "SWVersionInfo");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_STRING, &main_sw, DBUS_TYPE_STRING, &sub_sw, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: answered SWVersionInfo [%s]", main_sw);
            }
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        if (!strcmp(member, "SetModeStatusIBOX")) {
            DBusMessageIter it;
            uint32_t target = 0, mode = 0;
            if (!dbus_message_iter_init(msg, &it) || !read_uint(&it, &target) ||
                !dbus_message_iter_next(&it) || !read_uint(&it, &mode)) {
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: SetModeStatusIBOX with unexpected arguments");
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            }

            /* Unregistered error modes */
            if (mode == 191 || mode == 194 || mode == 195 || mode == 198 || mode == 210 || mode == 213 || mode == 223) {
                DBusMessage *err_sig = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "setModeError");
                if (err_sig) {
                    dbus_message_append_args(err_sig, DBUS_TYPE_UINT32, &target, DBUS_TYPE_UINT32, &mode, DBUS_TYPE_INVALID);
                    dbus_connection_send(conn, err_sig, NULL);
                    dbus_connection_flush(conn);
                    dbus_message_unref(err_sig);
                    syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: setModeError T[%u] M[%u]", target, mode);
                }
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            }

            DBusMessage *sig = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "ModeStatusIBOX");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_UINT32, &target, DBUS_TYPE_UINT32, &mode, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: answered ModeStatusIBOX T[%u] M[%u]", target, mode);
            }

            /* iBox requests display picture on that display (source 64 = DataIBox) */
            uint32_t vsource = 64;
            sig = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "SystemVisibilityHU");
            if (sig) {
                dbus_message_append_args(sig, DBUS_TYPE_UINT32, &target, DBUS_TYPE_UINT32, &vsource, DBUS_TYPE_INVALID);
                dbus_connection_send(conn, sig, NULL);
                dbus_connection_flush(conn);
                dbus_message_unref(sig);
                syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: sent SystemVisibilityHU T[%u] S[%u]", target, vsource);
            }
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Assert the iBox liveness/display signals the head unit waits for before it will open an
 * iBox screen or start SWDL. Shared by the LD_PRELOAD path (dbus_bus_register) and the
 * headless self-register path, so both advertise an identical, present iBox. */
static void assert_liveness_signals(DBusConnection *conn) {
    /* 1. Assert iBox function block presence on MOST */
    DBusMessage *vis = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "HMIFunctionBlockVisible");
    if (vis) {
        int bval = 1;
        dbus_message_append_args(vis, DBUS_TYPE_BOOLEAN, &bval, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, vis, NULL);
        dbus_message_unref(vis);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: asserted HMIFunctionBlockVisible(true)");
    }

    /* 2. Assert iBox connection status */
    DBusMessage *cs = dbus_message_new_signal("/hmi", "local.CHMIAdaptor", "ConnectionStatusIBOX");
    if (cs) {
        uint32_t status = 1;
        dbus_message_append_args(cs, DBUS_TYPE_UINT32, &status, DBUS_TYPE_INVALID);
        dbus_connection_send(conn, cs, NULL);
        dbus_message_unref(cs);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: asserted ConnectionStatusIBOX(1)");
    }

    /* 3. Assert iBox SWDL function block visibility */
    send_fblock_visible(conn, 1);
    syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox stand-in: asserted iBoxSWDLFBlockVisible(true)");

    dbus_connection_flush(conn);
}

/* Intercept D-Bus registration of MOSTManager (LD_PRELOAD path). The real MOSTManager has
 * already requested the service name com.dhavn.mostmanager.qtdbus by the time this returns;
 * we add our filter to the same connection and advertise the iBox as present. */
int dbus_bus_register(DBusConnection *conn, DBusError *err) {
    static int (*real)(DBusConnection *, DBusError *);
    if (!real) real = dlsym(RTLD_NEXT, "dbus_bus_register");
    int ok = real(conn, err);
    if (ok) {
        dbus_connection_add_filter(conn, filter, NULL, NULL);
        assert_liveness_signals(conn);
    }
    return ok;
}

/* ------------------------------------------------------------------ headless self-register
 * TASK 2 / findings.md F6. When no real MOSTManager is running (bench / CI), the preload
 * path above never fires because nothing calls dbus_bus_register and, more importantly,
 * nobody claims the service name. This path makes the shim itself claim
 * com.dhavn.mostmanager.qtdbus on the session bus, install the same filter, and pump the
 * connection so the full SWDL (/swdl) and diagnosis (/diagnosis) interfaces are reachable
 * headless. Enabled only when G80_IBOX_MOST_SELFREG is set to a non-"0" value, so it can
 * never collide with a real MOSTManager (which would own the name itself).
 *
 * Note: we do not registerObject() per path. Owning the service name routes every method
 * call addressed to it to this connection, and the filter dispatches by path/member for
 * all methods the flasher (ibox_flash.py) sends. Introspection is not synthesized headless
 * (the flasher's probe falls back to explicit signatures, docs/27 §6.5 item 1); the live
 * flash/capture Set* calls are delivered to the filter and answered normally. */
static void *headless_main(void *arg) {
    (void)arg;
    DBusErrorReal err;
    dbus_error_init((DBusError *)&err);

    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, (DBusError *)&err);
    if (!conn) {
        syslog(LOG_LOCAL0 | LOG_ERR, "g80emu ibox swdl shim: headless dbus_bus_get(session) failed: %s",
               err.message ? err.message : "(no session bus)");
        dbus_error_free((DBusError *)&err);
        return NULL;
    }
    /* Keep running if the bus drops; the host process owns our lifetime. */
    dbus_connection_set_exit_on_disconnect(conn, 0);

    int r = dbus_bus_request_name(conn, SERVICE_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, (DBusError *)&err);
    if (dbus_error_is_set((DBusError *)&err)) {
        syslog(LOG_LOCAL0 | LOG_ERR, "g80emu ibox swdl shim: headless request_name error: %s",
               err.message ? err.message : "(unknown)");
        dbus_error_free((DBusError *)&err);
        return NULL;
    }
    if (r != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER && r != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER) {
        /* Someone else (a real MOSTManager?) owns it — do not fight for the name. */
        syslog(LOG_LOCAL0 | LOG_NOTICE,
               "g80emu ibox swdl shim: headless not claiming %s (already owned, reply=%d)", SERVICE_NAME, r);
        return NULL;
    }

    dbus_connection_add_filter(conn, filter, NULL, NULL);
    assert_liveness_signals(conn);
    syslog(LOG_LOCAL0 | LOG_NOTICE,
           "g80emu ibox swdl shim: headless self-registered %s (/swdl, /diagnosis, /hmi reachable)", SERVICE_NAME);

    /* Dispatch loop: blocks up to 200 ms per iteration, returns 0 on disconnect. */
    while (dbus_connection_read_write_dispatch(conn, 200)) {
        /* nothing: the filter handles everything */
    }
    syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: headless dispatch loop ended");
    return NULL;
}

__attribute__((constructor))
static void ibox_most_selfreg_ctor(void) {
    const char *v = getenv("G80_IBOX_MOST_SELFREG");
    if (!v || !v[0] || !strcmp(v, "0")) return;  /* only when explicitly asked */
    /* Required before using libdbus from a non-main thread: sets up the
     * connection's internal locks. Without it request_name "succeeds" but the
     * ownership never really takes on the bus (name stays ABSENT). */
    dbus_threads_init_default();
    pthread_t th;
    if (pthread_create(&th, NULL, headless_main, NULL) == 0) {
        pthread_detach(th);
        syslog(LOG_LOCAL0 | LOG_NOTICE, "g80emu ibox swdl shim: headless self-register thread started (G80_IBOX_MOST_SELFREG)");
    }
}
