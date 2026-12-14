/* g80_file.c — atomic writes and bounded whole-file reads (g80app.h "files"). No g80_app needed, so the
 * launcher can use them without pulling in the app loop. */
#include "g80app.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
