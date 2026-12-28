/* appop.c — what the grid's app menu does to an app on its card (spec 30 §5.4, launcher 1.10.0):
 *   Wipe data   <root>/Documents/<id>/ goes; the app stays
 *   Uninstall   <root>/g80apps/<id>/ goes; its data stays (as when the desktop installer leaves an app out)
 *   App info    facts about the app, read when the page opens
 *
 * One action at a time, in steps moved on by the poll loop (nothing here waits): the app and its service are
 * stopped and reaped, the medium is made writable (media.c; our ref keeps it so), a forked helper deletes, the
 * apps are scanned again. The helper first renames the folder to .trash-<id> beside it, so an app or its data is
 * there as a whole or not at all, whenever the card is pulled or the power goes; the scan skips dot folders, and
 * the next action on that medium clears what an interrupted one left. The helper works on directory fds and never
 * follows a symlink, so it cannot leave the two folders it was given. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "launcher.h"
#include "g80app.h"

#define T_STOP_LIMIT_MS 8000      /* app and service: SIGKILL comes at 4 s */
#define T_DELETE_MS     60000     /* a slow card with many files */
#define TRASH           ".trash-"
#define MAX_DEPTH       32
#define DU_MS           150       /* the info page counts sizes for at most this long */
#define LOG_LINES       8         /* the last lines of stderr.log on the info page */

enum { ST_STOP = 1, ST_RW, ST_DELETE };

static struct {
    int active, kind, stage, rw_tried;
    manifest m;
    pid_t pid;                    /* the delete helper */
    uint64_t deadline;
} O;

int appop_active(void) { return O.active; }
int appop_helper_busy(void) { return O.active && O.pid > 0; }

int appop_has_data(const manifest *m)
{
    char p[L_MP_LEN + 64];
    struct stat st;
    snprintf(p, sizeof p, "%s/Documents/%s", m->root, m->id);
    return lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* ---------------------------------------------------------------- the helper (child process) */

/* rm_at: delete name (a file, or a folder with all in it) in dfd. 0 or -1; goes on after an error. */
static int rm_at(int dfd, const char *name, int depth)
{
    struct dirent *de;
    int fd, bad = 0, again = 1, pass;
    DIR *d;
    if (unlinkat(dfd, name, 0) == 0 || errno == ENOENT) return 0;
    if (depth > MAX_DEPTH) return -1;
    /* deleting while reading a folder may skip entries: read again until a pass finds nothing to delete */
    for (pass = 0; again && !bad && pass < 1000; pass++) {
        again = 0;
        fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) return -1;
        d = fdopendir(fd);
        if (!d) { close(fd); return -1; }
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            if (rm_at(dirfd(d), de->d_name, depth + 1) != 0) bad = 1;
            else again = 1;
        }
        closedir(d);
    }
    return unlinkat(dfd, name, AT_REMOVEDIR) == 0 ? 0 : -1;
}

/* clear_trash: what an interrupted action left in <root>/<sub>. Its failure is not this action's. */
static void clear_trash(int dfd)
{
    char names[16][64];
    struct dirent *de;
    int n = 0, i, fd = openat(dfd, ".", O_RDONLY | O_DIRECTORY);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return; }
    while (n < 16 && (de = readdir(d)) != NULL)
        if (!strncmp(de->d_name, TRASH, sizeof TRASH - 1) && strlen(de->d_name) < sizeof names[0])
            strcpy(names[n++], de->d_name);
    closedir(d);
    for (i = 0; i < n; i++) rm_at(dfd, names[i], 0);
}

/* The tests run on a computer: there it would wait for every other drive, for as long as somebody writes to one. */
static void flush(void) { if (!G.headless) sync(); }

static int helper(const char *root, const char *sub, const char *id)
{
    static const char *subs[] = { "g80apps", "Documents" };
    char p[L_MP_LEN + 16], trash[64];
    int i, dfd;
    for (i = 0; i < 2; i++) {
        snprintf(p, sizeof p, "%s/%s", root, subs[i]);
        dfd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (dfd >= 0) { clear_trash(dfd); close(dfd); }
    }
    snprintf(p, sizeof p, "%s/%s", root, sub);
    snprintf(trash, sizeof trash, "%s%s", TRASH, id);
    dfd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) return 2;
    if (renameat(dfd, id, dfd, trash) != 0) return 2;     /* nothing was changed */
    flush();
    i = rm_at(dfd, trash, 0);
    flush();
    return i == 0 ? 0 : 3;                                /* gone from use, but space is still taken */
}

/* ---------------------------------------------------------------- the steps */

static void end(const char *result, const char *toast)
{
    manifest m = O.m;
    g80_log("%s %s: %s", O.kind == OP_WIPE ? "wipe" : "uninstall", m.id, result);
    trace("appop-end %s %s", m.id, result);
    memset(&O, 0, sizeof O);
    svc_release(m.id, m.root);
    apps_rescan();                /* an uninstalled app's service entry goes here, before it could start */
    media_unref(m.root);
    if (toast) ui_toast(toast, 3000);
}

static void fail(const char *why)
{
    char msg[96];
    snprintf(msg, sizeof msg, O.kind == OP_WIPE ? "Could not wipe the data of %s" : "Could not uninstall %s", O.m.name);
    end(why, msg);
}

static void start_delete(void)
{
    const char *sub = O.kind == OP_WIPE ? "Documents" : "g80apps";
    pid_t parent = getpid(), pid = fork();
    (void)parent;                 /* used on Linux only */
    if (pid == 0) {
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != parent) _exit(127);
#endif
        media_helper_child();
        _exit(helper(O.m.root, sub, O.m.id));
    }
    if (pid < 0) { fail("fork failed"); return; }
    O.pid = pid;
    O.stage = ST_DELETE;
    O.deadline = now_ms() + T_DELETE_MS;
    g80_log("deleting %s/%s/%s (helper pid %d)", O.m.root, sub, O.m.id, (int)pid);
    trace("appop-delete %s/%s", sub, O.m.id);
}

int appop_start(const manifest *m, int kind)
{
    char msg[96];
    if (media_pending() || G.quitting) return -1;
    if (!media_find(m->root)) { ui_toast("Apps card removed", 3000); return -1; }
    memset(&O, 0, sizeof O);
    O.active = 1;
    O.kind = kind;
    O.m = *m;
    O.stage = ST_STOP;
    O.deadline = now_ms() + T_STOP_LIMIT_MS;
    media_ref(m->root);           /* no return to read-only until end() */
    g80_log("%s %s asked", kind == OP_WIPE ? "wipe" : "uninstall", m->id);
    trace("appop %s %s", kind == OP_WIPE ? "wipe" : "uninstall", m->id);
    host_close_app(m->id, m->root, "its files are being deleted");     /* it was parked */
    svc_hold(m->id, m->root);
    snprintf(msg, sizeof msg, kind == OP_WIPE ? "Wiping the data of %s\xe2\x80\xa6" : "Removing %s\xe2\x80\xa6", m->name);
    ui_toast(msg, T_STOP_LIMIT_MS + T_DELETE_MS);
    return 0;
}

static void drop_helper(void)
{
    if (O.pid <= 0) return;
    kill(O.pid, SIGKILL);
    media_orphan(O.pid);
    O.pid = 0;
}

void appop_kill_root(const char *root)
{
    if (!O.active || strcmp(O.m.root, root)) return;
    drop_helper();                /* no unref: the medium is being dropped, its refs with it */
    trace("appop-gone %s", O.m.id);
    g80_log("%s: card removed meanwhile", O.m.id);
    memset(&O, 0, sizeof O);
}

void appop_cancel(void)
{
    char root[L_MP_LEN];
    if (!O.active) return;
    drop_helper();
    trace("appop-cancel %s", O.m.id);
    snprintf(root, sizeof root, "%s", O.m.root);
    memset(&O, 0, sizeof O);
    media_unref(root);
}

int appop_reaped(pid_t pid, int st)
{
    char msg[96];
    int rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (!O.active || O.pid <= 0 || O.pid != pid) return 0;
    O.pid = 0;
    if (rc != 0 && rc != 3) { fail("the helper failed"); return 1; }
    snprintf(msg, sizeof msg, O.kind == OP_WIPE ? "Data of %s wiped" : "%s uninstalled", O.m.name);
    if (rc == 3)      /* renamed, so out of use; the next action on this card tries the rest again */
        snprintf(msg, sizeof msg, O.kind == OP_WIPE ? "Not all data of %s could be erased"
                                                   : "%s removed, some files are left", O.m.name);
    end(rc == 3 ? "files left" : "ok", msg);
    return 1;
}

uint64_t appop_timers(uint64_t now)
{
    medium *md;
    if (!O.active) return UINT64_MAX;
    if (O.stage == ST_STOP) {
        if (host_app_alive(O.m.id, O.m.root) || svc_alive(O.m.id, O.m.root)) {
            if (now < O.deadline) return O.deadline;
            fail("the app does not end");
            return UINT64_MAX;
        }
        O.stage = ST_RW;
    }
    if (O.stage == ST_RW) {
        md = media_find(O.m.root);
        if (!md) return UINT64_MAX;                      /* media_poll tells us */
        if (md->helper) return UINT64_MAX;               /* media.c ends it, or kills it at its deadline */
        if (md->ro && !O.rw_tried) {
            O.rw_tried = 1;
            media_start_rw(md);
            if (md->helper) return UINT64_MAX;
        }
        if (md->ro) { fail("the card is read-only"); return UINT64_MAX; }
        start_delete();
        return O.active ? O.deadline : UINT64_MAX;
    }
    if (O.pid > 0 && now >= O.deadline) {
        drop_helper();
        fail("the helper did not finish");
        return UINT64_MAX;
    }
    return O.deadline;
}

/* ---------------------------------------------------------------- the info page */

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* du: bytes in the files under path, until `until`. 1 = counted to the end. */
static int du(const char *path, uint64_t until, int depth, unsigned long long *sum)
{
    DIR *d;
    struct dirent *de;
    int whole = 1;
    if (depth > MAX_DEPTH || !(d = opendir(path))) return depth == 0;
    while (whole && (de = readdir(d)) != NULL) {
        char p[1100];
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (mono_ms() >= until) { whole = 0; break; }
        if (snprintf(p, sizeof p, "%s/%s", path, de->d_name) >= (int)sizeof p || lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) whole = du(p, until, depth + 1, sum);
        else if (S_ISREG(st.st_mode)) *sum += (unsigned long long)st.st_size;
    }
    closedir(d);
    return whole;
}

static void size_text(const char *path, char *out, size_t n)
{
    unsigned long long b = 0;
    const char *over = du(path, mono_ms() + DU_MS, 0, &b) ? "" : "more than ";
    if (b >= 1024 * 1024) snprintf(out, n, "%s%.1f MB", over, (double)b / (1024 * 1024));
    else snprintf(out, n, "%s%llu KB", over, (b + 1023) / 1024);
}

int appop_info_rows(const manifest *m, char out[][L_PROBLEM_LEN + 8], int max)
{
    const size_t w = L_PROBLEM_LEN + 8;
    const medium *md = media_find(m->root);
    char p[L_MP_LEN + 64], sz[48], buf[2049];
    const char *svc = svc_state(m->id);
    long mb = host_free_mb();
    struct stat st;
    int n = 0, fd;

    if (max < 10 + LOG_LINES) return 0;
    snprintf(out[n++], w, "ID: %s", m->id);
    snprintf(out[n++], w, "App file version: %ld", m->version);
    snprintf(out[n++], w, "On the %s: %s", md && md->usb ? "USB stick" : "SD card", m->dir);
    size_text(m->dir, sz, sizeof sz);
    snprintf(out[n++], w, "App size: %s", sz);
    if (appop_has_data(m)) {
        snprintf(p, sizeof p, "%s/Documents/%s", m->root, m->id);
        size_text(p, sz, sizeof sz);
        snprintf(out[n++], w, "Data size: %s", sz);
    } else snprintf(out[n++], w, "Data: none");
    if (mb >= 0) snprintf(out[n++], w, "Memory: needs %d MB, %ld MB free now", m->min_free_mb, mb);
    else snprintf(out[n++], w, "Memory: needs %d MB", m->min_free_mb);
    snprintf(out[n++], w, "Runs in the background: %s", m->resident ? "yes" : "no");
    if (m->bluetooth) snprintf(out[n++], w, m->bluetooth == 2 ? "Uses the car's Bluetooth, and can talk to its own app on your phone" :
                                                             "Uses the car's Bluetooth: the phone pauses meanwhile");
    if (m->svc_exec[0])
        snprintf(out[n++], w, "Service: %s", !strcmp(svc, "run") ? "running" : !strcmp(svc, "wait") ? "starting" : svc);

    snprintf(p, sizeof p, "%s/Documents/%s/stderr.log", m->root, m->id);
    fd = open(p, O_RDONLY | O_NONBLOCK);
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0) {
        snprintf(out[n++], w, "Error log: empty");
    } else {
        ssize_t r;
        char *line[LOG_LINES], *s, *save = NULL;
        int k = 0, i;
        snprintf(out[n++], w, "Error log: %lu KB, its last lines:", ((unsigned long)st.st_size + 1023) / 1024);
        lseek(fd, st.st_size > (off_t)sizeof buf - 1 ? st.st_size - (off_t)(sizeof buf - 1) : 0, SEEK_SET);
        r = read(fd, buf, sizeof buf - 1);
        buf[r > 0 ? r : 0] = 0;
        for (s = buf; s < buf + (r > 0 ? r : 0); s++)      /* any bytes may be in there; cairo wants clean text */
            if (*s != '\n' && ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7e)) *s = *s == '\t' ? ' ' : '?';
        for (s = strtok_r(buf, "\n", &save); s; s = strtok_r(NULL, "\n", &save)) {
            if (k == LOG_LINES) { memmove(line, line + 1, sizeof line - sizeof line[0]); k--; }
            line[k++] = s;
        }
        for (i = 0; i < k && n < max; i++) snprintf(out[n++], w, "%.*s", (int)w - 1, line[i]);
    }
    if (fd >= 0) close(fd);
    return n;
}
