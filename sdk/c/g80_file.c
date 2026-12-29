/* g80_file.c — atomic writes, bounded whole-file reads, names the car's character set cannot say (g80app.h "files"). No g80_app needed, so the
 * launcher can use them without pulling in the app loop. */
#include "g80app.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

/* Atomic write: <path>.tmp, write all, fsync, rename over path, fsync the directory.
 * 0 on success, -1 on error (the old file is then untouched and the temp file removed). */
int g80_write_atomic(const char *path, const void *data, size_t len)
{
    if (!path || !*path || (len && !data)) return -1;
    char tmp[1024], dir[1024];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof tmp) return -1;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { g80_log("write_atomic: open %s: %s", tmp, strerror(errno)); return -1; }
    const char *p = data;
    size_t left = len;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            g80_log("write_atomic: write %s: %s", tmp, strerror(errno));
            close(fd); unlink(tmp); return -1;
        }
        p += w;
        left -= (size_t)w;
    }
    if (fsync(fd) != 0) { g80_log("write_atomic: fsync %s: %s", tmp, strerror(errno)); close(fd); unlink(tmp); return -1; }
    if (close(fd) != 0) { unlink(tmp); return -1; }
    if (rename(tmp, path) != 0) { g80_log("write_atomic: rename %s: %s", path, strerror(errno)); unlink(tmp); return -1; }
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == dir) slash[1] = 0;
    else if (slash) *slash = 0;
    else snprintf(dir, sizeof dir, ".");
    int dfd = open(dir, O_RDONLY);
    if (dfd >= 0) { (void)fsync(dfd); close(dfd); }
    return 0;
}

/* Whole regular file into a malloc'd, NUL-terminated buffer; *len (if non-NULL) = bytes read.
 * NULL if it cannot be read, is not a regular file, or is larger than maxlen. */
char *g80_read_file(const char *path, size_t maxlen, size_t *len)
{
    if (len) *len = 0;
    if (!path) return NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (unsigned long long)st.st_size > maxlen) {
        close(fd);
        return NULL;
    }
    size_t cap = (size_t)st.st_size + 1, n = 0;
    char *buf = malloc(cap + 1);
    if (!buf) { close(fd); return NULL; }
    for (;;) {   /* the file may grow while we read: never read past maxlen */
        if (n == cap) {
            if (n > maxlen) { free(buf); close(fd); return NULL; }
            size_t nc = cap * 2;
            if (nc > maxlen + 1) nc = maxlen + 1;
            if (nc <= cap) { free(buf); close(fd); return NULL; }
            char *nb = realloc(buf, nc + 1);
            if (!nb) { free(buf); close(fd); return NULL; }
            buf = nb;
            cap = nc;
        }
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; free(buf); close(fd); return NULL; }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (n > maxlen) { free(buf); return NULL; }
    buf[n] = 0;
    if (len) *len = n;
    return buf;
}

/* ---------------------------------------------------------------- names with accents
 * The unit's names are not UTF-8 (iocharset euc-kr or cp949): readdir gives "\xed" for an "i" with an accent, two bytes for a Korean letter, a '?' for what
 * that set does not have, and the UTF-8 name from a list does not open. So compare loosely, and take the short name (07GODM~1.AC3), which always opens; the
 * vfat driver tells it by an ioctl. */
static int is_mark(const unsigned char *p) { return (p[0] == 0xCC && p[1] >= 0x80) || (p[0] == 0xCD && p[1] >= 0x80 && p[1] <= 0xAF); }   /* U+0300 to U+036F */

static size_t seq(const unsigned char *p)        /* bytes of the UTF-8 character at p */
{
    size_t n = p[0] < 0x80 ? 1 : p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : p[0] >= 0xC0 ? 2 : 1, k = 1;
    while (k < n && (p[k] & 0xC0) == 0x80) k++;
    return k;
}

int g80_name_matches(const char *want, const char *have)
{
    const unsigned char *w = (const unsigned char *)want, *h = (const unsigned char *)have;
    for (;;) {
        if (!*w) return !*h;
        size_t n = seq(w);
        int odd = *w >= 0x80 || *w == '?';
        while (w[n] && is_mark(w + n)) { n += 2; odd = 1; }     /* a letter and its accent apart, as a Mac writes them */
        if (!odd) {
            if (*w != *h) return 0;
            w++; h++;
            continue;
        }
        while (w[n] >= 0x80 || w[n] == '?') n += w[n] == '?' ? 1 : seq(w + n);     /* a run of them is one gap */
        int strange = 0;
        for (size_t k = 0; ; k++) {                             /* the gap: at least one byte that is not plain; plain ones only as an accent's letter */
            if (strange && g80_name_matches((const char *)w + n, (const char *)h + k)) return 1;
            if (!h[k] || k >= 4 * n) return 0;
            if (h[k] >= 0x80 || h[k] == '?') strange = 1;
            else if (!((h[k] | 32) >= 'a' && (h[k] | 32) <= 'z')) { if (!(k && h[k - 1] >= 0x80)) return 0; }    /* second byte of a Korean one */
        }
    }
}

#ifdef __linux__
struct fat_name { long ino; long off; unsigned short len; char name[256]; };        /* __fat_dirent */
#define FAT_READ_BOTH _IOR('r', 1, struct fat_name[2])
#endif

char *g80_find_file(const char *dir, const char *name)
{
    struct stat st;
    if (!dir || !name || !*name || strchr(name, '/')) return NULL;
    size_t max = strlen(dir) + strlen(name) + 270;
    char *p = malloc(max), *got = NULL;
    if (!p) return NULL;
    snprintf(p, max, "%s/%s", dir, name);
    if (stat(p, &st) == 0) return p;
    int odd = 0, many = 0;
    for (const char *c = name; *c; c++) odd |= (unsigned char)*c >= 0x80 || *c == '?';
    if (!odd) { free(p); return NULL; }
#ifdef __linux__
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct fat_name d[2];
    memset(d, 0, sizeof d);
    while (fd >= 0 && ioctl(fd, FAT_READ_BOTH, d) > 0 && d[0].len) {
        d[0].name[255] = d[1].name[255] = 0;
        const char *l = d[1].name[0] ? d[1].name : d[0].name;
        if (g80_name_matches(name, l)) {
            snprintf(p, max, "%s/%s", dir, d[0].name);
            if (stat(p, &st) == 0) { many++; free(got); got = strdup(p); }
        }
        memset(d, 0, sizeof d);
    }
    if (fd >= 0) close(fd);
#endif
    if (!got) {                                                 /* not FAT: the same name, written another way */
        DIR *q = opendir(dir);
        for (struct dirent *e; q && (e = readdir(q));) {
            if (strlen(e->d_name) > 255 || !g80_name_matches(name, e->d_name)) continue;
            snprintf(p, max, "%s/%s", dir, e->d_name);
            if (stat(p, &st) == 0) { many++; free(got); got = strdup(p); }
        }
        if (q) closedir(q);
    }
    free(p);
    if (many > 1) { g80_log("find_file: %d files look like %s: none taken", many, name); free(got); return NULL; }
    return got;
}
