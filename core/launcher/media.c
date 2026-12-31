/* media.c — the cartridge model's media (spec 70 sections 3 and 5).
 *
 * Apps live on removable media: <root>/g80apps/<id>/ (code) and <root>/Documents/<id>/ (data). The roots are
 * the SD card at /navi, then every mount point under /rw_data/media/ in /proc/mounts order (never "^/media/":
 * /media is a symlink to /rw_data/media). The mounts are re-read every 2 s (always: a stopped background app
 * must die when its card is pulled) and on every shell fg.
 *
 * A medium is made writable while any app from it is alive: before an app starts, a helper runs
 * `sudo -n /bin/mount -n -o remount,rw <root>` (factory sudoers allows /bin/mount for meego); when the last
 * app from it is reaped, a helper runs sync + remount,ro (retried every 5 s on failure). Helpers are children
 * like the apps: started with fork/exec, reaped on SIGCHLD, killed after a deadline. Nothing here waits.
 *
 * A pulled card can stay in /proc/mounts: the kernel cannot unmount it while an app still has its cwd or a
 * file open there (emulator 2026-11-30: `sd eject` with Durak open left /navi mounted rw). So a medium also
 * counts as gone when its block device has left /sys/class/block (mmcblk0p1, sdb1, ...). Such a dead mount on the
 * SD card's folder is then unmounted here (dead_step, launcher 1.9.3): left alone it keeps the old block device
 * alive, the next card becomes mmcblk1, which the factory udev rule does not mount, and UISM misses its update.
 *
 * Test hooks: G80_MOUNTS (a file in /proc/mounts format), G80_MEDIA_ROOTS (colon-separated mount points that
 * count as media, in order; the first is "the SD card"), G80_MOUNT_CMD (run as `<cmd> remount,rw|ro <root>`
 * or `<cmd> umount <device>` instead of sudo mount / umount), G80_SYS_BLOCK (stands in for /sys/class/block;
 * when that folder does not exist, as on the Mac, the device check is skipped). */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "launcher.h"
#include "g80app.h"

#define T_POLL_MS        2000
#define T_HELPER_RW_MS   3000     /* an open never waits longer for its medium */
#define T_HELPER_RO_MS   10000    /* sync may take a while on a busy card */
#define T_RETRY_MS       5000
#define T_UMOUNT_MS      3000     /* sudo umount -l does not touch the card: it ends at once */
#define UMOUNT_TRIES     3
#define MAX_ORPHANS      8

static struct {
    int active;
    char id[33];
    char root[L_MP_LEN];
    uint64_t deadline;
    int tried;
} P;                                   /* an open waiting for its medium */

static struct {
    int active;
    char id[33];
    char name[41];
    char dir[512];
    char root[L_MP_LEN];
    int pinned;
    uint64_t deadline;
    int tried;
} Pin;                                 /* a manifest update waiting for its medium */

static struct {
    int active;
    char root[L_MP_LEN];
    char apps_dir[L_MP_LEN + 16];
    char ids[L_MAX_APPS][33];
    int n;                             /* 0 = delete .order.json (Sort A-Z) */
    char toast[96];
    uint64_t deadline;
    int tried;
} Ord;                                 /* a .order.json update waiting for its medium */

static struct {
    int active;
    char mp[L_MP_LEN];
    char dev[128];
    pid_t pid;                         /* the umount helper, 0 = none */
    uint64_t t;                        /* pid: its deadline; else: the next try */
    int tries;
} D;                                   /* the dead mount of a pulled SD card with apps */

static pid_t orphans[MAX_ORPHANS];     /* helpers of media that were pulled or timed out */

/* ---------------------------------------------------------------- reading the mounts */

/* unescape: /proc/mounts writes ' ' '\t' '\n' '\\' as \040 \011 \012 \134. */
static void unescape(char *s)
{
    char *r = s, *w = s;
    while (*r) {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '3' && r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            *w++ = (char)((r[1] - '0') * 64 + (r[2] - '0') * 8 + (r[3] - '0'));
            r += 4;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

static int has_opt(const char *opts, const char *o)
{
    size_t n = strlen(o);
    const char *s = opts;
    while (s && *s) {
        if (!strncmp(s, o, n) && (s[n] == ',' || s[n] == 0)) return 1;
        s = strchr(s, ',');
        if (s) s++;
    }
    return 0;
}

typedef struct mline { char dev[128]; char mp[L_MP_LEN]; char opts[256]; } mline;

/* read_mounts: up to max lines (mount point + options). -1 if the file cannot be read. */
static int read_mounts(mline *out, int max)
{
    const char *path = getenv("G80_MOUNTS");
    char *text, *line, *save = NULL;
    size_t len = 0;
    int n = 0;
    if (!path || !*path) path = "/proc/mounts";
    text = g80_read_file(path, 256 * 1024, &len);
    if (!text) return -1;
    for (line = strtok_r(text, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        char dev[256], mp[L_MP_LEN], type[64], opts[256];
        if (sscanf(line, "%255s %255s %63s %255s", dev, mp, type, opts) != 4) continue;
        unescape(mp);
        snprintf(out[n].dev, sizeof out[n].dev, "%s", dev);
        snprintf(out[n].mp, sizeof out[n].mp, "%s", mp);
        snprintf(out[n].opts, sizeof out[n].opts, "%s", opts);
        n++;
    }
    free(text);
    return n;
}

/* dev_present: 0 if dev is a /dev/<name> block device that has left /sys/class/block (the card was pulled
 * although its mount is still listed); 1 otherwise (present, not a /dev path, or no sysfs to ask). */
static int dev_present(const char *dev)
{
    const char *sys = getenv("G80_SYS_BLOCK"), *name;
    char p[512];
    struct stat st;
    if (!sys || !*sys) sys = "/sys/class/block";
    if (strncmp(dev, "/dev/", 5) || stat(sys, &st) != 0 || !S_ISDIR(st.st_mode)) return 1;
    name = strrchr(dev, '/') + 1;
    if (!*name) return 1;
    snprintf(p, sizeof p, "%s/%s", sys, name);
    return access(p, F_OK) == 0;
}

/* last_opts: the options of the last mount on mp (a later mount hides an earlier one), or NULL. NULL as well
 * when that mount's device is gone (a pulled card that could not be unmounted). */
static const char *last_opts(const mline *ml, int n, const char *mp)
{
    const mline *m = NULL;
    int i;
    for (i = 0; i < n; i++) if (!strcmp(ml[i].mp, mp)) m = &ml[i];
    if (m && !dev_present(m->dev)) return NULL;
    return m ? m->opts : NULL;
}

static void root_add(medium *out, int *n, const char *mp, const char *opts, int usb)
{
    int i;
    if (*n >= L_MAX_MEDIA) return;
    for (i = 0; i < *n; i++) if (!strcmp(out[i].mp, mp)) return;
    memset(&out[*n], 0, sizeof out[*n]);
    snprintf(out[*n].mp, sizeof out[*n].mp, "%s", mp);
    out[*n].usb = usb;
    out[*n].ro = has_opt(opts, "ro");
    out[*n].noexec = has_opt(opts, "noexec");
    (*n)++;
}

/* dead_mount: 1 if the last mount on mp is of a device that is gone; its device into dev. Only the last one can be
 * unmounted: a card mounted over a dead mount hides it until that card is pulled too. */
static int dead_mount(const char *mp, char *dev, size_t n)
{
    static mline ml[256];
    const mline *m = NULL;
    int nm = read_mounts(ml, 256), i;
    for (i = 0; i < nm; i++) if (!strcmp(ml[i].mp, mp)) m = &ml[i];
    if (!m || dev_present(m->dev)) return 0;
    snprintf(dev, n, "%s", m->dev);
    return 1;
}

/* read_roots: the media roots now mounted, in order. -1 if the mounts cannot be read. */
static int read_roots(medium *out)
{
    static mline ml[256];
    const char *roots = getenv("G80_MEDIA_ROOTS");
    int nm = read_mounts(ml, 256), n = 0, i;
    if (nm < 0) return -1;
    if (roots && *roots) {
        char buf[2048], *tok, *save = NULL;
        int k = 0;
        snprintf(buf, sizeof buf, "%s", roots);
        for (tok = strtok_r(buf, ":", &save); tok; tok = strtok_r(NULL, ":", &save), k++) {
            const char *o = last_opts(ml, nm, tok);
            if (o) root_add(out, &n, tok, o, k > 0);
        }
        return n;
    }
    {
        const char *o = last_opts(ml, nm, "/navi");
        if (o) root_add(out, &n, "/navi", o, 0);
    }
    for (i = 0; i < nm; i++) {
        const char *o;
        if (strncmp(ml[i].mp, "/rw_data/media/", 15) || !ml[i].mp[15]) continue;
        if ((o = last_opts(ml, nm, ml[i].mp)) != NULL) root_add(out, &n, ml[i].mp, o, 1);
    }
    return n;
}

static int dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int apps_dir_of(const medium *m)
{
    char p[L_MP_LEN + 16];
    snprintf(p, sizeof p, "%s/g80apps", m->mp);
    return dir_exists(p);
}

medium *media_find(const char *root)
{
    int i;
    if (!root || !*root) return NULL;
    for (i = 0; i < G.nmedia; i++) if (!strcmp(G.media[i].mp, root)) return &G.media[i];
    return NULL;
}

/* ---------------------------------------------------------------- helpers (remount) */

void media_orphan(pid_t pid)
{
    int i;
    for (i = 0; i < MAX_ORPHANS; i++) if (!orphans[i]) { orphans[i] = pid; return; }
}

static const char *label_of(const medium *m) { return m->usb ? "USB stick" : "SD card"; }

/* media_helper_child: what every forked helper does before its exec: default signals, no stdio, no fds of ours. */
void media_helper_child(void)
{
    struct sigaction sa;
    sigset_t none;
    int fd;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigaction(SIGPIPE, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    fd = open("/dev/null", O_RDWR);
    if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
    for (fd = 3; fd < 1024; fd++) close(fd);
}

/* start_helper: fork a remount helper for m (rw = 1: remount,rw; 0: sync + remount,ro). */
static void start_helper(medium *m, int rw)
{
    const char *cmd = getenv("G80_MOUNT_CMD");
    const char *mode = rw ? "remount,rw" : "remount,ro";
    char mp[L_MP_LEN];
    pid_t pid;
    snprintf(mp, sizeof mp, "%s", m->mp);
    pid = fork();
    if (pid == 0) {
        media_helper_child();
        if (!rw && !G.headless) sync();     /* tests run on a computer: it would wait for every other drive */
        if (cmd && *cmd) execl(cmd, cmd, mode, mp, (char *)NULL);
        else execl("/usr/bin/sudo", "sudo", "-n", "/bin/mount", "-n", "-o", mode, mp, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        g80_log("mount %s %s: fork: %s", mode, m->mp, strerror(errno));
        if (!rw) m->t_retry = now_ms() + T_RETRY_MS;
        return;
    }
    m->helper = pid;
    m->helper_rw = rw;
    m->t_helper = now_ms() + (rw ? T_HELPER_RW_MS : T_HELPER_RO_MS);
    g80_log("mount %s %s (helper pid %d)", mode, m->mp, (int)pid);
    trace("mount %s %s", mode, m->mp);
}

/* dead_step: unmount the dead mount a pulled card left (D), until it is gone or UMOUNT_TRIES failed. The factory
 * sudoers lets meego run /bin/umount. Lazily (-l): a killed app may not be reaped yet. By DEVICE, never by folder:
 * if a new card is mounted over it meanwhile, umount then refuses, instead of taking the new card away. */
static void dead_step(void)
{
    const char *cmd = getenv("G80_MOUNT_CMD");
    if (!D.active || D.pid) return;
    if (!dead_mount(D.mp, D.dev, sizeof D.dev)) {
        g80_log("no dead mount on %s (any more)", D.mp);
        trace("dead-clear %s", D.mp);
        D.active = 0;
        return;
    }
    if (D.tries && now_ms() < D.t) return;
    if (D.tries >= UMOUNT_TRIES) {
        g80_log("the dead mount of %s on %s stays until the next start", D.dev, D.mp);
        trace("dead-stays %s", D.mp);
        D.active = 0;
        ui_toast("Card removed. Restart the car to use it.", 5000);
        return;
    }
    D.tries++;
    D.pid = fork();
    if (D.pid == 0) {
        media_helper_child();
        if (cmd && *cmd) execl(cmd, cmd, "umount", D.dev, (char *)NULL);
        else execl("/usr/bin/sudo", "sudo", "-n", "/bin/umount", "-n", "-l", D.dev, (char *)NULL);
        _exit(127);
    }
    if (D.pid < 0) {
        g80_log("umount %s: fork: %s", D.dev, strerror(errno));
        D.pid = 0;
        D.t = now_ms() + T_POLL_MS;
        return;
    }
    D.t = now_ms() + T_UMOUNT_MS;
    g80_log("umount %s, dead on %s (helper pid %d)", D.dev, D.mp, (int)D.pid);
    trace("umount %s", D.dev);
}

/* media_step: move the pending open and the ro returns forward (called after every state change). */
static void media_step(void)
{
    int i;
    if (P.active) {
        medium *m = media_find(P.root);
        if (!m) {
            P.active = 0;   /* the card went away while we waited (media_poll toasted) */
            trace("pending-cancel %s", P.id);
        } else if (!m->helper) {
            if (m->ro && !P.tried) {
                P.tried = 1;
                m->we_rw = 1;
                start_helper(m, 1);
            }
            if (!m->helper) {
                int k;
                P.active = 0;
                if (m->ro) g80_log("%s is still read-only: starting %s anyway (its writes fail)", m->mp, P.id);
                for (k = 0; k < G.napps; k++) {
                    if (!strcmp(G.apps[k].id, P.id) && !strcmp(G.apps[k].root, P.root)) {
                        manifest mm = G.apps[k];
                        host_spawn(&mm);
                        break;
                    }
                }
                if (k == G.napps) g80_log("open %s: the app is gone from %s", P.id, P.root);
            }
        }
    }
    if (Pin.active) {
        medium *m = media_find(Pin.root);
        if (!m) {
            Pin.active = 0;
            trace("pin-cancel %s", Pin.id);
        } else if (!m->helper) {
            if (m->ro && !Pin.tried) {
                Pin.tried = 1;
                m->we_rw = 1;
                start_helper(m, 1);
            }
            if (!m->helper) {
                char why[96] = "", msg[160];
                Pin.active = 0;
                if (m->ro) {
                    g80_log("%s is read-only: cannot %s %s", m->mp, Pin.pinned ? "pin" : "unpin", Pin.id);
                    snprintf(msg, sizeof msg, "Could not %s %s", Pin.pinned ? "pin" : "unpin", Pin.name);
                    ui_toast(msg, 3000);
                } else if (manifest_set_pinned(Pin.dir, Pin.pinned, why, sizeof why) == 0) {
                    g80_log("%s %s", Pin.pinned ? "pin" : "unpin", Pin.id);
                    trace("%s %s", Pin.pinned ? "pin" : "unpin", Pin.id);
                    apps_rescan();
                    snprintf(msg, sizeof msg, "%s %s", Pin.pinned ? "Pinned" : "Unpinned", Pin.name);
                    ui_toast(msg, 2000);
                } else {
                    g80_log("%s %s failed: %s", Pin.pinned ? "pin" : "unpin", Pin.id, why);
                    snprintf(msg, sizeof msg, "Could not %s %s", Pin.pinned ? "pin" : "unpin", Pin.name);
                    ui_toast(msg, 3000);
                }
            }
        }
    }
    if (Ord.active) {
        medium *m = media_find(Ord.root);
        if (!m) {
            Ord.active = 0;
            trace("order-cancel");
        } else if (!m->helper) {
            if (m->ro && !Ord.tried) {
                Ord.tried = 1;
                m->we_rw = 1;
                start_helper(m, 1);
            }
            if (!m->helper) {
                char why[96] = "";
                Ord.active = 0;
                if (m->ro) {
                    g80_log("%s is read-only: cannot save app order", m->mp);
                    ui_toast("Could not save order", 3000);
                } else if (manifest_save_order(Ord.apps_dir, Ord.ids, Ord.n, why, sizeof why) == 0) {
                    g80_log("order saved on %s (%d entries)", m->mp, Ord.n);
                    trace("order-saved %d", Ord.n);
                    apps_rescan();
                    if (Ord.toast[0]) ui_toast(Ord.toast, 2000);
                } else {
                    g80_log("order save failed on %s: %s", m->mp, why);
                    ui_toast("Could not save order", 3000);
                }
            }
        }
    }
    for (i = 0; i < G.nmedia; i++) {
        medium *m = &G.media[i];
        if (m->helper || !m->we_rw || m->refs > 0) continue;
        if ((P.active && !strcmp(P.root, m->mp)) || (Pin.active && !strcmp(Pin.root, m->mp)) ||
            (Ord.active && !strcmp(Ord.root, m->mp))) continue;
        if (m->ro) { m->we_rw = 0; m->renewed = 0; continue; }   /* already read-only again */
        if (now_ms() < m->t_retry) continue;
        start_helper(m, 0);
    }
}

int media_pending(void) { return P.active || Pin.active || Ord.active || appop_active(); }

/* media_helpers_busy: a remount or umount helper is still running (the test script's settle waits for it) */
int media_helpers_busy(void)
{
    int i;
    if (D.pid || appop_helper_busy()) return 1;
    for (i = 0; i < G.nmedia; i++) if (G.media[i].helper) return 1;
    return 0;
}

void media_start_rw(medium *m)
{
    if (!m || m->helper) return;
    m->we_rw = 1;
    start_helper(m, 1);
}

int media_open(const manifest *mf)
{
    if (P.active || Pin.active || Ord.active) return -1;
    if (!media_find(mf->root)) {
        ui_toast("Apps card removed", 3000);
        return -1;
    }
    memset(&P, 0, sizeof P);
    P.active = 1;
    snprintf(P.id, sizeof P.id, "%s", mf->id);
    snprintf(P.root, sizeof P.root, "%s", mf->root);
    P.deadline = now_ms() + T_HELPER_RW_MS;
    trace("pending %s", mf->id);
    media_step();
    return 0;
}

int media_set_pinned(const manifest *mf, int pinned)
{
    if (P.active || Pin.active || Ord.active) return -1;
    if (!media_find(mf->root)) {
        ui_toast("Apps card removed", 3000);
        return -1;
    }
    memset(&Pin, 0, sizeof Pin);
    Pin.active = 1;
    snprintf(Pin.id, sizeof Pin.id, "%s", mf->id);
    snprintf(Pin.name, sizeof Pin.name, "%s", mf->name);
    snprintf(Pin.dir, sizeof Pin.dir, "%s", mf->dir);
    snprintf(Pin.root, sizeof Pin.root, "%s", mf->root);
    Pin.pinned = pinned ? 1 : 0;
    Pin.deadline = now_ms() + T_HELPER_RW_MS;
    trace("pending-pin %s %d", mf->id, Pin.pinned);
    media_step();
    return 0;
}

int media_set_order(const char *root, char const (*ids)[33], int n, const char *toast)
{
    if (P.active || Pin.active || Ord.active || appop_active()) return -1;
    if (!root || !media_find(root)) {
        ui_toast("Apps card removed", 3000);
        return -1;
    }
    if (n < 0) n = 0;
    if (n > L_MAX_APPS) n = L_MAX_APPS;
    memset(&Ord, 0, sizeof Ord);
    Ord.active = 1;
    snprintf(Ord.root, sizeof Ord.root, "%s", root);
    snprintf(Ord.apps_dir, sizeof Ord.apps_dir, "%s/g80apps", root);
    if (ids && n > 0) memcpy(Ord.ids, ids, sizeof(Ord.ids[0]) * (size_t)n);
    Ord.n = n;
    snprintf(Ord.toast, sizeof Ord.toast, "%s", toast ? toast : "");
    Ord.deadline = now_ms() + T_HELPER_RW_MS;
    trace("pending-order %d", n);
    media_step();
    return 0;
}

void media_cancel_pending(void)
{
    if (P.active) trace("pending-cancel %s", P.id);
    P.active = 0;
    if (Pin.active) trace("pin-cancel %s", Pin.id);
    Pin.active = 0;
    if (Ord.active) trace("order-cancel");
    Ord.active = 0;
}

void media_ref(const char *root)
{
    medium *m = media_find(root);
    if (m) m->refs++;
}

void media_unref(const char *root)
{
    medium *m = media_find(root);
    if (!m || m->refs <= 0) return;
    if (--m->refs == 0) {
        m->renewed = 0;
        trace("media-idle %s", m->mp);
        media_step();
    }
}

int media_reaped(pid_t pid, int st)
{
    int i, ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    for (i = 0; i < MAX_ORPHANS; i++) {
        if (orphans[i] == pid) { orphans[i] = 0; return 1; }
    }
    if (D.pid && D.pid == pid) {
        D.pid = 0;
        D.t = now_ms() + T_POLL_MS;      /* if it failed: the next try */
        g80_log("umount %s: %s (status %d)", D.dev, ok ? "ok" : "FAILED", WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
        trace("umount-done %s %s", D.dev, ok ? "ok" : "fail");
        media_poll(0);
        return 1;
    }
    for (i = 0; i < G.nmedia; i++) {
        medium *m = &G.media[i];
        if (m->helper != pid) continue;
        m->helper = 0;
        g80_log("mount %s %s: %s (status %d)", m->helper_rw ? "remount,rw" : "remount,ro", m->mp,
                ok ? "ok" : "FAILED", WIFEXITED(st) ? WEXITSTATUS(st) : -WTERMSIG(st));
        trace("mount-done %s %s %s", m->helper_rw ? "rw" : "ro", m->mp, ok ? "ok" : "fail");
        if (!m->helper_rw) {
            if (ok) { m->we_rw = 0; m->renewed = 0; }
            else m->t_retry = now_ms() + T_RETRY_MS;
        }
        media_poll(0);   /* re-read the options (and move on) */
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- polling */

void media_poll(int force_scan)
{
    medium now[L_MAX_MEDIA];
    int n = read_roots(now), i, j, changed = 0, pulled_apps = 0;
    if (n < 0) {
        g80_log("cannot read the mounts");
        if (force_scan) apps_rescan();
        return;
    }
    /* media that left: kill what runs from them */
    for (i = 0; i < G.nmedia; i++) {
        medium *o = &G.media[i];
        for (j = 0; j < n; j++) if (!strcmp(now[j].mp, o->mp)) break;
        if (j < n) continue;
        changed = 1;
        g80_log("medium %s is gone (%d app process(es) from it)", o->mp, o->refs);
        trace("medium-gone %s", o->mp);
        if (o->helper) { kill(o->helper, SIGKILL); media_orphan(o->helper); }
        appop_kill_root(o->mp);
        svc_kill_root(o->mp);   /* services hold no ref while they only run: they go without a toast */
        if (host_kill_root(o->mp) || o->napps > 0 || o->refs > 0) pulled_apps = 1;
        /* udev's own umount came while an app still used the card, and nobody else tries again (docs/37 H2). Only
         * for the SD card and only if it had apps: a card that has nothing to do with us is the factory's affair */
        if (!o->usb && (o->has_apps || o->refs > 0) && !D.pid && dead_mount(o->mp, D.dev, sizeof D.dev)) {
            snprintf(D.mp, sizeof D.mp, "%s", o->mp);
            D.active = 1;
            D.tries = 0;
        }
    }
    /* keep the state of media that stayed */
    for (j = 0; j < n; j++) {
        medium *o = media_find(now[j].mp);
        int ro = now[j].ro, noexec = now[j].noexec, usb = now[j].usb;
        if (o) {
            now[j] = *o;
            now[j].ro = ro;
            now[j].noexec = noexec;
            now[j].usb = usb;
        } else {
            changed = 1;
            g80_log("medium %s (%s, %s%s)", now[j].mp, label_of(&now[j]), ro ? "ro" : "rw",
                    noexec ? ", noexec" : "");
            trace("medium-new %s", now[j].mp);
        }
        {
            int ha = apps_dir_of(&now[j]);
            if (!o || ha != o->has_apps) changed = 1;
            now[j].has_apps = ha;
        }
    }
    memcpy(G.media, now, sizeof(medium) * (size_t)n);
    G.nmedia = n;
    if ((P.active && !media_find(P.root)) || (Pin.active && !media_find(Pin.root)) ||
        (Ord.active && !media_find(Ord.root))) media_step();
    /* something else (UISM around a factory update) made a medium read-only under a running app:
     * remount it once, log, and leave it */
    for (i = 0; i < G.nmedia; i++) {
        medium *m = &G.media[i];
        if (m->refs > 0 && m->we_rw && m->ro && !m->renewed && !m->helper) {
            m->renewed = 1;
            g80_log("%s became read-only while apps run: remounting rw once", m->mp);
            start_helper(m, 1);
        }
    }
    if (pulled_apps) ui_toast("Apps card removed", 3000);
    if (changed || force_scan) apps_rescan();
    dead_step();
    media_step();
}

static void check_rw_deadline(const char *root, const char *msg, uint64_t now, uint64_t deadline,
                              int *tried, uint64_t *next)
{
    if (now >= deadline) {
        medium *m = media_find(root);
        if (m && m->helper) {
            g80_log("remount rw of %s takes too long: %s", m->mp, msg);
            kill(m->helper, SIGKILL);
            media_orphan(m->helper);
            m->helper = 0;
        }
        *tried = 1;
    } else if (deadline < *next) {
        *next = deadline;
    }
}

uint64_t media_timers(uint64_t now)
{
    uint64_t next = UINT64_MAX;
    int i;
    if (now >= G.t_mounts) {
        G.t_mounts = now + T_POLL_MS;
        media_poll(0);
        host_cap_stderr();
    }
    next = G.t_mounts;                   /* dead_step's next try waits for this tick */
    if (D.pid) {
        if (now >= D.t) {
            g80_log("umount %s did not finish: killed", D.dev);
            trace("umount-timeout %s", D.dev);
            kill(D.pid, SIGKILL);
            media_orphan(D.pid);
            D.pid = 0;
            D.t = now + T_POLL_MS;
        } else if (D.t < next) {
            next = D.t;
        }
    }
    for (i = 0; i < G.nmedia; i++) {
        medium *m = &G.media[i];
        if (m->helper) {
            if (now >= m->t_helper) {
                g80_log("mount helper for %s did not finish: killed", m->mp);
                trace("mount-timeout %s", m->mp);
                kill(m->helper, SIGKILL);
                media_orphan(m->helper);
                m->helper = 0;
                if (!m->helper_rw) m->t_retry = now + T_RETRY_MS;
            } else if (m->t_helper < next) {
                next = m->t_helper;
            }
        }
        if (!m->helper && m->we_rw && m->refs == 0 && m->t_retry > now && m->t_retry < next) next = m->t_retry;
    }
    if (P.active) {
        char msg[80];
        snprintf(msg, sizeof msg, "starting %s anyway", P.id);
        check_rw_deadline(P.root, msg, now, P.deadline, &P.tried, &next);
    }
    if (Pin.active) {
        char msg[80];
        snprintf(msg, sizeof msg, "cannot %s %s", Pin.pinned ? "pin" : "unpin", Pin.id);
        check_rw_deadline(Pin.root, msg, now, Pin.deadline, &Pin.tried, &next);
    }
    if (Ord.active) {
        check_rw_deadline(Ord.root, "cannot save app order", now, Ord.deadline, &Ord.tried, &next);
    }
    media_step();
    return next;
}

/* ---------------------------------------------------------------- scanning and Settings */

int media_scan_apps(manifest *out, int max, problems *p)
{
    int i, n = 0, usb_no = 0;
    G.order_n = 0;
    G.order_root[0] = 0;
    for (i = 0; i < G.nmedia; i++) {
        medium *m = &G.media[i];
        char dir[L_MP_LEN + 16], prefix[24];
        int k, j, kept;
        m->napps = 0;
        prefix[0] = 0;
        if (m->usb) {
            usb_no++;
            if (usb_no == 1) snprintf(prefix, sizeof prefix, "USB: ");
            else snprintf(prefix, sizeof prefix, "USB %d: ", usb_no);
        }
        if (!m->has_apps) continue;
        if (m->noexec) {
            problem_add(p, "%scannot run apps here (noexec); Documents still works", prefix);
            continue;
        }
        snprintf(dir, sizeof dir, "%s/g80apps", m->mp);
        if (G.order_n == 0) {
            int got = manifest_load_order(dir, G.order_ids, L_MAX_APPS);
            if (got > 0) {
                G.order_n = got;
                snprintf(G.order_root, sizeof G.order_root, "%s", m->mp);
            }
        }
        k = manifest_scan(dir, m->mp, prefix, out + n, max - n, p);
        kept = 0;
        for (j = 0; j < k; j++) {
            manifest *a = &out[n + j];
            int d, dup = 0;
            for (d = 0; d < n && !dup; d++) if (!strcmp(out[d].id, a->id)) dup = 1;
            if (dup) {
                problem_add(p, "%s%s: on another medium already, ignored here", prefix, a->id);
                continue;
            }
            if (kept != j) out[n + kept] = *a;
            kept++;
        }
        m->napps = kept;
        n += kept;
    }
    manifest_sort(out, n, G.order_ids, G.order_n);
    return n;
}

int media_any_apps(void)
{
    int i;
    for (i = 0; i < G.nmedia; i++) if (G.media[i].has_apps) return 1;
    return 0;
}
