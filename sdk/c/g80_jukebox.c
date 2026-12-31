/* g80_jukebox.c — reusable, fail-safe Jukebox persistent storage (specs/20_sdk.md §10).
 *
 * All writes stage into .tmp-<name>-<pid> inside <root>/<app_id>/, copy in 256 KiB chunks with
 * optional progress/throttle/cancel callback, verify written size, optionally preserve mtime via
 * futimens/utimensat, fsync every file and directory, and atomically rename into place.
 * While at work on the store a process holds a shared flock on it; cleanup needs the exclusive one.
 * Removals rename to .trash-<name>-<pid> and recursively unlink using openat/fstatat/unlinkat
 * with O_NOFOLLOW / AT_SYMLINK_NOFOLLOW (never following symlinks, matching core/launcher/appop.c).
 */
#define _FILE_OFFSET_BITS 64            /* i686: files over 2 GiB */
#include "g80_jukebox.h"
#include "g80app.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#define JB_PATH_MAX    2048
#define JB_TMP_PREFIX  ".tmp-"
#define JB_TRASH_PREFIX ".trash-"
#define JB_OLD_PREFIX  ".old-"
#define JB_CLEAN_BATCH 64

typedef struct jb_copy_ctx {
    const g80_jb_copy_opts *opts;
    unsigned char          *buf;
    uint64_t                bytes_done;
    uint64_t                bytes_total;
} jb_copy_ctx;

/* ---------------------------------------------------------------- errors */

const char *g80_jukebox_strerror(int err)
{
    switch (err) {
    case G80_JB_OK:           return "ok";
    case G80_JB_EINVAL:       return "invalid argument";
    case G80_JB_ENOENT:       return "not found";
    case G80_JB_EEXIST:       return "already exists";
    case G80_JB_ENOSPC:       return "insufficient space";
    case G80_JB_ECANCEL:      return "cancelled";
    case G80_JB_ELOOP:        return "symlink not allowed";
    case G80_JB_EIO:          return "I/O error";
    case G80_JB_ENAMETOOLONG: return "name or path too long";
    case G80_JB_EISDIR:       return "file/directory type mismatch";
    case G80_JB_ERANGE:       return "directory depth limit exceeded";
    default:                  return "unknown error";
    }
}

static int errno_to_jb(int e)
{
    switch (e) {
    case ENOENT:       return G80_JB_ENOENT;
    case EEXIST:       return G80_JB_EEXIST;
    case ENOSPC:       return G80_JB_ENOSPC;
    case ELOOP:        return G80_JB_ELOOP;
    case ENAMETOOLONG: return G80_JB_ENAMETOOLONG;
    case EISDIR:
    case ENOTDIR:      return G80_JB_EISDIR;
    case EINVAL:       return G80_JB_EINVAL;
    default:           return G80_JB_EIO;
    }
}

/* ---------------------------------------------------------------- validation & names */

int g80_jukebox_valid_app_id(const char *app_id)
{
    size_t i;
    if (!app_id || !*app_id) return 0;
    for (i = 0; app_id[i]; i++) {
        unsigned char c = (unsigned char)app_id[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok || i >= G80_JUKEBOX_ID_MAX) return 0;
    }
    return 1;
}

int g80_jukebox_valid_name(const char *name)
{
    size_t i;
    if (!name || !*name) return 0;
    if (name[0] == '.') return 0;  /* rejects ".", "..", ".tmp-*", ".trash-*", hidden names */
    for (i = 0; name[i]; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == '/' || c < 0x20 || c == 0x7f) return 0;
        if (i >= G80_JUKEBOX_NAME_MAX) return 0;
    }
    return 1;
}

static uint64_t fnv1a_64(const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        h ^= (uint64_t)*p++;
        h *= 1099511628211ULL;
    }
    return h;
}

/* Build <prefix><name>-<pid> fitting in G80_JUKEBOX_NAME_MAX bytes (hashes tail if name is long). */
static int make_hidden_name(const char *prefix, const char *name, pid_t pid,
                            char *out, size_t outlen)
{
    char suffix[64];
    int n, sl;
    if (!prefix || !name || !out || outlen == 0) return G80_JB_EINVAL;
    sl = snprintf(suffix, sizeof suffix, "-%ld", (long)pid);
    if (sl < 0 || (size_t)sl >= sizeof suffix) return G80_JB_EIO;
    n = snprintf(out, outlen, "%s%s%s", prefix, name, suffix);
    if (n >= 0 && (size_t)n < outlen && (size_t)n <= G80_JUKEBOX_NAME_MAX)
        return G80_JB_OK;

    /* Too long for verbatim name: keep prefix, truncated name, 16-hex hash, and -pid. */
    char hbuf[32];
    int hl = snprintf(hbuf, sizeof hbuf, "-%016llx-%ld",
                      (unsigned long long)fnv1a_64(name), (long)pid);
    size_t pl = strlen(prefix);
    size_t lim = outlen - 1 < G80_JUKEBOX_NAME_MAX ? outlen - 1 : G80_JUKEBOX_NAME_MAX;
    if (hl < 0 || (size_t)hl >= sizeof hbuf || pl + (size_t)hl >= lim)
        return G80_JB_ENAMETOOLONG;
    size_t keep = lim - pl - (size_t)hl;
    /* Avoid splitting a UTF-8 continuation byte. */
    while (keep > 0 && (((unsigned char)name[keep] & 0xC0) == 0x80))
        keep--;
    n = snprintf(out, outlen, "%s%.*s%s", prefix, (int)keep, name, hbuf);
    if (n < 0 || (size_t)n >= outlen || (size_t)n > G80_JUKEBOX_NAME_MAX)
        return G80_JB_ENAMETOOLONG;
    return G80_JB_OK;
}

/* Make a unique temp name, retrying with a counter suffix if an old entry collides. */
static int make_unique_hidden_name(int store_dfd, const char *prefix, const char *name,
                                   char *out, size_t outlen)
{
    struct stat st;
    pid_t pid = getpid();
    int rc = make_hidden_name(prefix, name, pid, out, outlen);
    if (rc != G80_JB_OK) return rc;
    if (fstatat(store_dfd, out, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT)
        return G80_JB_OK;
    for (unsigned seq = 1; seq < 1000; seq++) {
        char tagged[G80_JUKEBOX_NAME_MAX + 32];
        snprintf(tagged, sizeof tagged, "%s.%u", name, seq);
        rc = make_hidden_name(prefix, tagged, pid, out, outlen);
        if (rc != G80_JB_OK) return rc;
        if (fstatat(store_dfd, out, &st, AT_SYMLINK_NOFOLLOW) != 0 && errno == ENOENT)
            return G80_JB_OK;
    }
    return G80_JB_EEXIST;
}

/* ---------------------------------------------------------------- root & dirs */

static const char *base_root(void)
{
    const char *env = getenv(G80_JUKEBOX_ENV_ROOT);
    if (env && *env) return env;
    return G80_JUKEBOX_DEFAULT_ROOT;
}

int g80_jukebox_root(const char *app_id, char *out, size_t outlen)
{
    const char *base;
    size_t bl;
    int n;
    if (!g80_jukebox_valid_app_id(app_id) || !out || outlen == 0)
        return G80_JB_EINVAL;
    base = base_root();
    bl = strlen(base);
    while (bl > 1 && base[bl - 1] == '/') bl--;
    if (bl == 1 && base[0] == '/')
        n = snprintf(out, outlen, "/%s", app_id);
    else
        n = snprintf(out, outlen, "%.*s/%s", (int)bl, base, app_id);
    if (n < 0 || (size_t)n >= outlen) return G80_JB_ENAMETOOLONG;
    return G80_JB_OK;
}

/* Create directory path (parents included). Allows symlinks in host ancestors (e.g. macOS /var),
 * but rejects a symlink at the final path component. */
static int ensure_store_dir(const char *app_id, char *store_path, size_t outlen, int *out_dfd)
{
    char tmp[JB_PATH_MAX];
    char *p;
    struct stat st;
    int rc = g80_jukebox_root(app_id, store_path, outlen);
    if (rc != G80_JB_OK) return rc;
    if (strlen(store_path) >= sizeof tmp) return G80_JB_ENAMETOOLONG;
    strcpy(tmp, store_path);

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return errno_to_jb(errno);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return errno_to_jb(errno);
    if (lstat(store_path, &st) != 0)
        return errno_to_jb(errno);
    if (S_ISLNK(st.st_mode))
        return G80_JB_ELOOP;
    if (!S_ISDIR(st.st_mode))
        return G80_JB_EISDIR;
    if (out_dfd) {
        int dfd = open(store_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dfd < 0) return errno_to_jb(errno);
        *out_dfd = dfd;
    }
    return G80_JB_OK;
}

/* Open existing store dir without creating it. Returns G80_JB_ENOENT if missing, G80_JB_ELOOP if symlink. */
static int open_store_dir(const char *app_id, int *out_dfd)
{
    char store[JB_PATH_MAX];
    struct stat st;
    int rc = g80_jukebox_root(app_id, store, sizeof store);
    if (rc != G80_JB_OK) return rc;
    if (lstat(store, &st) != 0) return errno_to_jb(errno);
    if (S_ISLNK(st.st_mode)) return G80_JB_ELOOP;
    if (!S_ISDIR(st.st_mode)) return G80_JB_EISDIR;
    int dfd = open(store, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return errno_to_jb(errno);
    *out_dfd = dfd;
    return G80_JB_OK;
}

/* Until store_dfd is closed, also by a crash, cleanup leaves the store alone. Waits for a cleanup to end. */
static void at_work(int store_dfd)
{
    while (flock(store_dfd, LOCK_SH) != 0 && errno == EINTR) { }
}

/* ---------------------------------------------------------------- timestamps */

static void stat_times_to_timespec(const struct stat *st, struct timespec ts[2])
{
#ifdef __APPLE__
    ts[0] = st->st_atimespec;
    ts[1] = st->st_mtimespec;
#else
    ts[0] = st->st_atim;
    ts[1] = st->st_mtim;
#endif
}

/* ---------------------------------------------------------------- space accounting */

static void fill_space_from_statvfs(const struct statvfs *sv, g80_jb_space *out)
{
    uint64_t unit = (uint64_t)(sv->f_frsize ? sv->f_frsize : sv->f_bsize);
    out->total_bytes = (uint64_t)sv->f_blocks * unit;
    out->free_bytes  = (uint64_t)sv->f_bfree  * unit;
    out->avail_bytes = (uint64_t)sv->f_bavail * unit;
}

int g80_jukebox_space(const char *app_id, g80_jb_space *out)
{
    char path[JB_PATH_MAX];
    struct statvfs sv;
    int rc;
    if (!out) return G80_JB_EINVAL;
    memset(out, 0, sizeof *out);
    rc = g80_jukebox_root(app_id, path, sizeof path);
    if (rc != G80_JB_OK) return rc;

    for (;;) {
        if (statvfs(path, &sv) == 0) {
            fill_space_from_statvfs(&sv, out);
            return G80_JB_OK;
        }
        if (errno != ENOENT) return errno_to_jb(errno);
        char *slash = strrchr(path, '/');
        if (!slash) {
            if (strcmp(path, ".") == 0) return G80_JB_ENOENT;
            strcpy(path, ".");
        } else if (slash == path) {
            if (path[1] == '\0') return G80_JB_ENOENT;
            path[1] = '\0';
        } else {
            *slash = '\0';
        }
    }
}

static uint64_t effective_reserve(const g80_jb_copy_opts *opts)
{
    if (!opts) return G80_JUKEBOX_RESERVE_BYTES;
    if (opts->flags & G80_JB_OPT_EXACT_RESERVE) return opts->reserve_bytes;
    return opts->reserve_bytes ? opts->reserve_bytes : G80_JUKEBOX_RESERVE_BYTES;
}

static int check_space_fd(int dfd, uint64_t need_bytes, const g80_jb_copy_opts *opts)
{
    struct statvfs sv;
    g80_jb_space sp;
    uint64_t reserve = effective_reserve(opts);
    if (fstatvfs(dfd, &sv) != 0) return errno_to_jb(errno);
    fill_space_from_statvfs(&sv, &sp);
    if (sp.avail_bytes < need_bytes) return G80_JB_ENOSPC;
    if (sp.avail_bytes - need_bytes < reserve) return G80_JB_ENOSPC;
    return G80_JB_OK;
}

/* ---------------------------------------------------------------- safe recursive delete */

static int rm_at(int dfd, const char *name, int depth)
{
    struct stat st;
    if (depth > G80_JUKEBOX_MAX_DEPTH) return G80_JB_ERANGE;
    if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
        return errno == ENOENT ? G80_JB_OK : errno_to_jb(errno);
    if (!S_ISDIR(st.st_mode))
        return (unlinkat(dfd, name, 0) == 0 || errno == ENOENT) ? G80_JB_OK : errno_to_jb(errno);

    int first_err = G80_JB_OK;
    int again = 1, pass;
    /* Deleting while reading may skip entries on some filesystems: re-scan until clean. */
    for (pass = 0; again && first_err == G80_JB_OK && pass < 1000; pass++) {
        int fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return errno == ENOENT ? G80_JB_OK : errno_to_jb(errno);
        DIR *d = fdopendir(fd);
        if (!d) { int e = errno; close(fd); return errno_to_jb(e); }
        again = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            int rc = rm_at(dirfd(d), de->d_name, depth + 1);
            if (rc != G80_JB_OK) { first_err = rc; break; }
            again = 1;
        }
        closedir(d);
    }
    if (first_err != G80_JB_OK) return first_err;
    if (unlinkat(dfd, name, AT_REMOVEDIR) != 0 && errno != ENOENT)
        return errno_to_jb(errno);
    return G80_JB_OK;
}

/* ---------------------------------------------------------------- dir size / scan */

/* fstatat for a name that readdir gave. On the unit's FAT cards a name with characters its code page does not have reads
 * with '?' and does not open: then the short name does (g80_find_file). opens: the name to open it by. */
static int stat_entry(int dfd, const char *name, struct stat *st, char *opens, size_t len)
{
    if ((size_t)snprintf(opens, len, "%s", name) >= len) return G80_JB_ENAMETOOLONG;
    if (fstatat(dfd, name, st, AT_SYMLINK_NOFOLLOW) == 0) return G80_JB_OK;
    int rc = errno_to_jb(errno);
#ifdef __linux__
    if (rc == G80_JB_ENOENT) {
        char dir[40];
        snprintf(dir, sizeof dir, "/proc/self/fd/%d", dfd);
        char *p = g80_find_file(dir, name);
        const char *base = p ? strrchr(p, '/') : NULL;
        if (base && (size_t)snprintf(opens, len, "%s", base + 1) < len && fstatat(dfd, opens, st, AT_SYMLINK_NOFOLLOW) == 0) rc = G80_JB_OK;
        free(p);
    }
#endif
    return rc;
}

/* strict: what cannot be copied (symlinks, devices) is an error; else it is passed over */
static int scan_tree_fd(int dfd, int depth, int strict, uint64_t *out_bytes)
{
    if (depth > G80_JUKEBOX_MAX_DEPTH) return G80_JB_ERANGE;
    int dupfd = dup(dfd);
    if (dupfd < 0) return errno_to_jb(errno);
    lseek(dupfd, 0, SEEK_SET);
    DIR *d = fdopendir(dupfd);
    if (!d) { int e = errno; close(dupfd); return errno_to_jb(e); }
    rewinddir(d);

    int rc = G80_JB_OK;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char opens[G80_JUKEBOX_NAME_MAX + 1];
        if ((rc = stat_entry(dirfd(d), de->d_name, &st, opens, sizeof opens)) != G80_JB_OK) break;
        if (S_ISLNK(st.st_mode)) {
            if (!strict) continue;
            rc = G80_JB_ELOOP;
            break;
        } else if (S_ISDIR(st.st_mode)) {
            int sfd = openat(dirfd(d), opens, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sfd < 0) { rc = errno_to_jb(errno); break; }
            rc = scan_tree_fd(sfd, depth + 1, strict, out_bytes);
            close(sfd);
            if (rc != G80_JB_OK) break;
        } else if (S_ISREG(st.st_mode)) {
            uint64_t sz = (uint64_t)st.st_size;
            if (UINT64_MAX - *out_bytes < sz) { rc = G80_JB_ERANGE; break; }
            *out_bytes += sz;
        } else if (strict) {
            rc = G80_JB_EINVAL;
            break;
        }
    }
    closedir(d);
    return rc;
}

int g80_jukebox_dir_size(const char *path, uint64_t *out_bytes)
{
    struct stat st;
    if (!path || !*path || !out_bytes) return G80_JB_EINVAL;
    *out_bytes = 0;
    if (lstat(path, &st) != 0) return errno_to_jb(errno);
    if (S_ISLNK(st.st_mode)) return G80_JB_ELOOP;
    if (S_ISREG(st.st_mode)) {
        *out_bytes = (uint64_t)st.st_size;
        return G80_JB_OK;
    }
    if (!S_ISDIR(st.st_mode)) return G80_JB_EINVAL;
    int dfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return errno_to_jb(errno);
    int rc = scan_tree_fd(dfd, 0, 0, out_bytes);
    close(dfd);
    return rc;
}

/* ---------------------------------------------------------------- existence */

int g80_jukebox_exists(const char *app_id, const char *name)
{
    char store[JB_PATH_MAX], full[JB_PATH_MAX];
    struct stat st;
    int n;
    if (!g80_jukebox_valid_name(name)) return 0;
    if (g80_jukebox_root(app_id, store, sizeof store) != G80_JB_OK) return 0;
    n = snprintf(full, sizeof full, "%s/%s", store, name);
    if (n < 0 || (size_t)n >= sizeof full) return 0;
    if (lstat(full, &st) != 0) return 0;
    return S_ISREG(st.st_mode) || S_ISDIR(st.st_mode);
}

/* ---------------------------------------------------------------- chunked copy */

static int write_all(int fd, const unsigned char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return errno_to_jb(errno);
        }
        off += (size_t)w;
    }
    return G80_JB_OK;
}

static int copy_file_fds(int src_fd, const struct stat *src_st, int dst_fd,
                         const char *rel_name, jb_copy_ctx *ctx)
{
    uint64_t src_size = (uint64_t)src_st->st_size;
    uint64_t written = 0;
    g80_jb_progress_fn cb = ctx->opts ? ctx->opts->progress : NULL;
    void *ud = ctx->opts ? ctx->opts->ud : NULL;
    int preserve = ctx->opts && (ctx->opts->flags & G80_JB_OPT_PRESERVE_MTIME);

    for (;;) {
        ssize_t r = read(src_fd, ctx->buf, G80_JUKEBOX_CHUNK_BYTES);
        if (r < 0) {
            if (errno == EINTR) continue;
            return errno_to_jb(errno);
        }
        if (r == 0) break;
        int rc = write_all(dst_fd, ctx->buf, (size_t)r);
        if (rc != G80_JB_OK) return rc;
        written += (uint64_t)r;
        ctx->bytes_done += (uint64_t)r;
        if (cb && cb(ctx->bytes_done, ctx->bytes_total, rel_name, ud) != 0)
            return G80_JB_ECANCEL;
    }
    if (written == 0 && cb) {
        if (cb(ctx->bytes_done, ctx->bytes_total, rel_name, ud) != 0)
            return G80_JB_ECANCEL;
    }
    if (written != src_size)
        return G80_JB_EIO;  /* source changed size during copy */

    if (preserve) {
        struct timespec ts[2];
        stat_times_to_timespec(src_st, ts);
        if (futimens(dst_fd, ts) != 0)
            return errno_to_jb(errno);
    }
    if (fsync(dst_fd) != 0)
        return errno_to_jb(errno);
    return G80_JB_OK;
}

static int copy_dir_at(int src_dfd, int dst_dfd, const char *rel_prefix,
                       int depth, jb_copy_ctx *ctx)
{
    if (depth > G80_JUKEBOX_MAX_DEPTH) return G80_JB_ERANGE;
    int dupfd = dup(src_dfd);
    if (dupfd < 0) return errno_to_jb(errno);
    lseek(dupfd, 0, SEEK_SET);
    DIR *d = fdopendir(dupfd);
    if (!d) { int e = errno; close(dupfd); return errno_to_jb(e); }
    rewinddir(d);

    int rc = G80_JB_OK;
    int preserve = ctx->opts && (ctx->opts->flags & G80_JB_OPT_PRESERVE_MTIME);
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        char rel[JB_PATH_MAX];
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (rel_prefix && *rel_prefix) {
            int n = snprintf(rel, sizeof rel, "%s/%s", rel_prefix, de->d_name);
            if (n < 0 || (size_t)n >= sizeof rel) { rc = G80_JB_ENAMETOOLONG; break; }
        } else {
            int n = snprintf(rel, sizeof rel, "%s", de->d_name);
            if (n < 0 || (size_t)n >= sizeof rel) { rc = G80_JB_ENAMETOOLONG; break; }
        }

        char opens[G80_JUKEBOX_NAME_MAX + 1];
        if ((rc = stat_entry(dirfd(d), de->d_name, &st, opens, sizeof opens)) != G80_JB_OK) break;
        if (S_ISLNK(st.st_mode)) {
            rc = G80_JB_ELOOP;
            break;
        } else if (S_ISDIR(st.st_mode)) {
            if (mkdirat(dst_dfd, de->d_name, 0755) != 0) {
                rc = errno_to_jb(errno);
                break;
            }
            int sub_src = openat(dirfd(d), opens, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub_src < 0) { rc = errno_to_jb(errno); break; }
            int sub_dst = openat(dst_dfd, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub_dst < 0) { rc = errno_to_jb(errno); close(sub_src); break; }
            rc = copy_dir_at(sub_src, sub_dst, rel, depth + 1, ctx);
            if (rc == G80_JB_OK && preserve) {
                struct timespec ts[2];
                stat_times_to_timespec(&st, ts);
                if (futimens(sub_dst, ts) != 0) rc = errno_to_jb(errno);
            }
            if (rc == G80_JB_OK && fsync(sub_dst) != 0)
                rc = errno_to_jb(errno);
            close(sub_dst);
            close(sub_src);
            if (rc != G80_JB_OK) break;
        } else if (S_ISREG(st.st_mode)) {
            int f_src = openat(dirfd(d), opens, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            if (f_src < 0) { rc = errno_to_jb(errno); break; }
            struct stat open_st;
            if (fstat(f_src, &open_st) != 0 || !S_ISREG(open_st.st_mode)) {
                rc = G80_JB_EIO;
                close(f_src);
                break;
            }
            int f_dst = openat(dst_dfd, de->d_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
            if (f_dst < 0) { rc = errno_to_jb(errno); close(f_src); break; }
            rc = copy_file_fds(f_src, &open_st, f_dst, rel, ctx);
            if (close(f_dst) != 0 && rc == G80_JB_OK) rc = errno_to_jb(errno);
            close(f_src);
            if (rc != G80_JB_OK) break;
        } else {
            rc = G80_JB_EINVAL;
            break;
        }
    }
    closedir(d);
    return rc;
}

int g80_jukebox_copy_file(const char *app_id, const char *src_path, const char *name,
                          const g80_jb_copy_opts *opts)
{
    char store[JB_PATH_MAX], tmp_name[G80_JUKEBOX_NAME_MAX + 32];
    struct stat src_st, dst_st;
    int store_dfd = -1, src_fd = -1, dst_fd = -1;
    int rc, replace = opts && (opts->flags & G80_JB_OPT_REPLACE);
    int tmp_created = 0;
    unsigned char *buf = NULL;

    if (!g80_jukebox_valid_app_id(app_id) || !src_path || !*src_path || !g80_jukebox_valid_name(name))
        return G80_JB_EINVAL;

    src_fd = open(src_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (src_fd < 0) return errno_to_jb(errno);
    if (fstat(src_fd, &src_st) != 0) { rc = errno_to_jb(errno); goto out; }
    if (!S_ISREG(src_st.st_mode)) {
        rc = S_ISDIR(src_st.st_mode) ? G80_JB_EISDIR : G80_JB_EINVAL;
        goto out;
    }

    rc = ensure_store_dir(app_id, store, sizeof store, &store_dfd);
    if (rc != G80_JB_OK) goto out;
    at_work(store_dfd);

    if (fstatat(store_dfd, name, &dst_st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(dst_st.st_mode)) { rc = G80_JB_ELOOP; goto out; }
        if (!replace) { rc = G80_JB_EEXIST; goto out; }
        if (S_ISDIR(dst_st.st_mode)) { rc = G80_JB_EISDIR; goto out; }
    } else if (errno != ENOENT) {
        rc = errno_to_jb(errno);
        goto out;
    }

    rc = check_space_fd(store_dfd, (uint64_t)src_st.st_size, opts);
    if (rc != G80_JB_OK) goto out;

    buf = malloc(G80_JUKEBOX_CHUNK_BYTES);
    if (!buf) { rc = G80_JB_EIO; goto out; }

    rc = make_unique_hidden_name(store_dfd, JB_TMP_PREFIX, name, tmp_name, sizeof tmp_name);
    if (rc != G80_JB_OK) goto out;

    dst_fd = openat(store_dfd, tmp_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (dst_fd < 0) { rc = errno_to_jb(errno); goto out; }
    tmp_created = 1;

    jb_copy_ctx ctx = { opts, buf, 0, (uint64_t)src_st.st_size };
    rc = copy_file_fds(src_fd, &src_st, dst_fd, name, &ctx);
    if (close(dst_fd) != 0 && rc == G80_JB_OK) rc = errno_to_jb(errno);
    dst_fd = -1;
    if (rc != G80_JB_OK) goto out;

    if (renameat(store_dfd, tmp_name, store_dfd, name) != 0) {
        rc = errno_to_jb(errno);
        goto out;
    }
    tmp_created = 0;

    if (fsync(store_dfd) != 0)
        rc = errno_to_jb(errno);

out:
    if (dst_fd >= 0) close(dst_fd);
    if (tmp_created && store_dfd >= 0) unlinkat(store_dfd, tmp_name, 0);
    if (store_dfd >= 0) close(store_dfd);
    if (src_fd >= 0) close(src_fd);
    free(buf);
    return rc;
}

int g80_jukebox_copy_dir(const char *app_id, const char *src_dir, const char *name,
                         const g80_jb_copy_opts *opts)
{
    char store[JB_PATH_MAX], tmp_name[G80_JUKEBOX_NAME_MAX + 32], old_name[G80_JUKEBOX_NAME_MAX + 32];
    struct stat src_st, dst_st;
    int store_dfd = -1, src_dfd = -1, stage_dfd = -1, old_dfd = -1;
    int rc, replace = opts && (opts->flags & G80_JB_OPT_REPLACE);
    int preserve = opts && (opts->flags & G80_JB_OPT_PRESERVE_MTIME);
    int dst_exists = 0, tmp_created = 0;
    uint64_t total_bytes = 0;
    unsigned char *buf = NULL;

    if (!g80_jukebox_valid_app_id(app_id) || !src_dir || !*src_dir || !g80_jukebox_valid_name(name))
        return G80_JB_EINVAL;

    if (lstat(src_dir, &src_st) != 0) return errno_to_jb(errno);
    if (S_ISLNK(src_st.st_mode)) return G80_JB_ELOOP;
    if (!S_ISDIR(src_st.st_mode)) return G80_JB_EISDIR;

    src_dfd = open(src_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (src_dfd < 0) return errno_to_jb(errno);

    rc = scan_tree_fd(src_dfd, 0, 1, &total_bytes);
    if (rc != G80_JB_OK) goto out;

    rc = ensure_store_dir(app_id, store, sizeof store, &store_dfd);
    if (rc != G80_JB_OK) goto out;
    at_work(store_dfd);

    if (fstatat(store_dfd, name, &dst_st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(dst_st.st_mode)) { rc = G80_JB_ELOOP; goto out; }
        if (!replace) { rc = G80_JB_EEXIST; goto out; }
        if (!S_ISDIR(dst_st.st_mode)) { rc = G80_JB_EISDIR; goto out; }
        dst_exists = 1;
    } else if (errno != ENOENT) {
        rc = errno_to_jb(errno);
        goto out;
    }

    rc = check_space_fd(store_dfd, total_bytes, opts);
    if (rc != G80_JB_OK) goto out;

    buf = malloc(G80_JUKEBOX_CHUNK_BYTES);
    if (!buf) { rc = G80_JB_EIO; goto out; }

    rc = make_unique_hidden_name(store_dfd, JB_TMP_PREFIX, name, tmp_name, sizeof tmp_name);
    if (rc != G80_JB_OK) goto out;

    if (mkdirat(store_dfd, tmp_name, 0755) != 0) { rc = errno_to_jb(errno); goto out; }
    tmp_created = 1;

    stage_dfd = openat(store_dfd, tmp_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (stage_dfd < 0) { rc = errno_to_jb(errno); goto out; }

    jb_copy_ctx ctx = { opts, buf, 0, total_bytes };
    rc = copy_dir_at(src_dfd, stage_dfd, "", 0, &ctx);
    if (rc != G80_JB_OK) goto out;

    if (preserve) {
        struct timespec ts[2];
        stat_times_to_timespec(&src_st, ts);
        if (futimens(stage_dfd, ts) != 0) { rc = errno_to_jb(errno); goto out; }
    }
    if (opts && opts->prepare && (rc = opts->prepare(stage_dfd, opts->ud)) != G80_JB_OK) goto out;
    if (fsync(stage_dfd) != 0) { rc = errno_to_jb(errno); goto out; }
    close(stage_dfd);
    stage_dfd = -1;

    if (dst_exists) {
        /* The old one waits under its own name in .old-<pid>/ until the new one is in place: cut in between, cleanup finds
         * it there and puts it back. In .trash-* it would be deleted, and the new one in .tmp-* with it. */
        rc = make_unique_hidden_name(store_dfd, JB_OLD_PREFIX, "", old_name, sizeof old_name);
        if (rc != G80_JB_OK) goto out;
        if (mkdirat(store_dfd, old_name, 0755) != 0) { rc = errno_to_jb(errno); goto out; }
        old_dfd = openat(store_dfd, old_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (old_dfd < 0 || fsync(store_dfd) != 0 || renameat(store_dfd, name, old_dfd, name) != 0) {
            rc = errno_to_jb(errno);
            (void)unlinkat(store_dfd, old_name, AT_REMOVEDIR);
            goto out;
        }
        if (renameat(store_dfd, tmp_name, store_dfd, name) != 0) {
            rc = errno_to_jb(errno);
            if (renameat(old_dfd, name, store_dfd, name) == 0) (void)unlinkat(store_dfd, old_name, AT_REMOVEDIR);
            goto out;                                   /* not back: cleanup tries again */
        }
        tmp_created = 0;
        if (fsync(store_dfd) != 0) { rc = errno_to_jb(errno); goto out; }
        (void)rm_at(store_dfd, old_name, 0);
        (void)fsync(store_dfd);
    } else {
        if (renameat(store_dfd, tmp_name, store_dfd, name) != 0) {
            rc = errno_to_jb(errno);
            goto out;
        }
        tmp_created = 0;
        if (fsync(store_dfd) != 0) rc = errno_to_jb(errno);
    }

out:
    if (stage_dfd >= 0) close(stage_dfd);
    if (old_dfd >= 0) close(old_dfd);
    if (tmp_created && store_dfd >= 0) (void)rm_at(store_dfd, tmp_name, 0);
    if (store_dfd >= 0) close(store_dfd);
    if (src_dfd >= 0) close(src_dfd);
    free(buf);
    return rc;
}

/* ---------------------------------------------------------------- safe removal & cleanup */

int g80_jukebox_remove(const char *app_id, const char *name)
{
    char trash_name[G80_JUKEBOX_NAME_MAX + 32];
    struct stat st;
    int store_dfd = -1, rc;

    if (!g80_jukebox_valid_app_id(app_id) || !g80_jukebox_valid_name(name))
        return G80_JB_EINVAL;

    rc = open_store_dir(app_id, &store_dfd);
    if (rc != G80_JB_OK) return rc;
    at_work(store_dfd);

    if (fstatat(store_dfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        rc = errno_to_jb(errno);
        close(store_dfd);
        return rc;
    }
    if (S_ISLNK(st.st_mode)) {
        /* Unlink only the symlink itself; never touch its target. */
        rc = unlinkat(store_dfd, name, 0) == 0 ? G80_JB_OK : errno_to_jb(errno);
        (void)fsync(store_dfd);
        close(store_dfd);
        return rc;
    }

    rc = make_unique_hidden_name(store_dfd, JB_TRASH_PREFIX, name, trash_name, sizeof trash_name);
    if (rc != G80_JB_OK) { close(store_dfd); return rc; }

    if (renameat(store_dfd, name, store_dfd, trash_name) != 0) {
        rc = errno_to_jb(errno);
        close(store_dfd);
        return rc;
    }
    (void)fsync(store_dfd);

    rc = rm_at(store_dfd, trash_name, 0);
    (void)fsync(store_dfd);
    close(store_dfd);
    return rc;
}

static int is_orphan_name(const char *name)
{
    return strncmp(name, JB_TMP_PREFIX, sizeof JB_TMP_PREFIX - 1) == 0 ||
           strncmp(name, JB_TRASH_PREFIX, sizeof JB_TRASH_PREFIX - 1) == 0 ||
           strncmp(name, JB_OLD_PREFIX, sizeof JB_OLD_PREFIX - 1) == 0;
}

/* .old-<pid>/<name>: a replace was cut. Back with it, if its name is free. */
static int put_back(int store_dfd, const char *old_name)
{
    if (strncmp(old_name, JB_OLD_PREFIX, sizeof JB_OLD_PREFIX - 1) != 0) return G80_JB_OK;
    int fd = openat(store_dfd, old_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return G80_JB_OK;                       /* not ours: a file, a symlink */
    DIR *d = fdopendir(fd);
    if (!d) { int e = errno; close(fd); return errno_to_jb(e); }
    int rc = G80_JB_OK;
    struct dirent *de;
    while (rc == G80_JB_OK && (de = readdir(d)) != NULL) {
        struct stat st;
        if (!g80_jukebox_valid_name(de->d_name)) continue;
        if (fstatat(store_dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) continue;
        if (errno != ENOENT || renameat(dirfd(d), de->d_name, store_dfd, de->d_name) != 0) rc = errno_to_jb(errno);
    }
    closedir(d);
    if (rc == G80_JB_OK && fsync(store_dfd) != 0) rc = errno_to_jb(errno);
    return rc;                                          /* not G80_JB_OK: it must not be deleted */
}

int g80_jukebox_cleanup(const char *app_id)
{
    int store_dfd = -1, rc, removed = 0;

    if (!g80_jukebox_valid_app_id(app_id)) return G80_JB_EINVAL;
    rc = open_store_dir(app_id, &store_dfd);
    if (rc == G80_JB_ENOENT) return 0;
    if (rc != G80_JB_OK) return rc;
    if (flock(store_dfd, LOCK_EX | LOCK_NB) != 0) { close(store_dfd); return 0; }      /* somebody is at work: the next start does it */

    int first_err = G80_JB_OK;
    for (;;) {
        char names[JB_CLEAN_BATCH][G80_JUKEBOX_NAME_MAX + 1];
        int n = 0, more = 0;
        int dupfd = dup(store_dfd);
        if (dupfd < 0) { first_err = errno_to_jb(errno); break; }
        lseek(dupfd, 0, SEEK_SET);
        DIR *d = fdopendir(dupfd);
        if (!d) { int e = errno; close(dupfd); first_err = errno_to_jb(e); break; }
        rewinddir(d);

        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!is_orphan_name(de->d_name)) continue;
            if (strlen(de->d_name) > G80_JUKEBOX_NAME_MAX) continue;
            if (n < JB_CLEAN_BATCH) strcpy(names[n++], de->d_name);
            else { more = 1; break; }
        }
        closedir(d);

        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            rc = put_back(store_dfd, names[i]);
            if (rc == G80_JB_OK) rc = rm_at(store_dfd, names[i], 0);
            if (rc != G80_JB_OK) { first_err = rc; break; }
            removed++;
        }
        if (first_err != G80_JB_OK || !more) break;
    }

    (void)fsync(store_dfd);
    close(store_dfd);
    return first_err != G80_JB_OK ? first_err : removed;
}

/* ---------------------------------------------------------------- listing */

int g80_jukebox_list(const char *app_id, g80_jb_list_fn cb, void *ud)
{
    int store_dfd = -1, rc, count = 0;

    if (!g80_jukebox_valid_app_id(app_id) || !cb) return G80_JB_EINVAL;
    rc = open_store_dir(app_id, &store_dfd);
    if (rc == G80_JB_ENOENT) return 0;
    if (rc != G80_JB_OK) return rc;

    DIR *d = fdopendir(store_dfd);
    if (!d) { int e = errno; close(store_dfd); return errno_to_jb(e); }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        if (de->d_name[0] == '.') continue;  /* ignore ., .., .tmp-*, .trash-*, hidden */
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) continue;  /* skip symlinks/special */
        uint64_t sz = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
        if (cb(de->d_name, S_ISDIR(st.st_mode), sz, ud) != 0) {
            closedir(d);
            return G80_JB_ECANCEL;
        }
        count++;
    }
    closedir(d);
    return count;
}
