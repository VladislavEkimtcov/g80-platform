/* g80_log.c — bounded log ring (spec 20 §8). Every error is swallowed: logging never fails the caller. */
#include "g80_log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define G80_LOG_LINE_MAX 1024
#define G80_LOG_DEFAULT_MAX (1024u * 1024u)

static int    g_fd = -1;
static size_t g_max = G80_LOG_DEFAULT_MAX;
static char   g_path[512];
static char   g_path1[520];
static int    g_stderr = -1;   /* -1 = not yet read from the environment */

/* mkdir -p for dir (mode 0755); errors ignored. */
static void mkdirs(const char *dir)
{
    char tmp[512];
    size_t n = strlen(dir);
    if (n == 0 || n >= sizeof tmp) return;
    memcpy(tmp, dir, n + 1);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            (void)mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

/* (Re)open g_path for appending; g_fd = -1 on failure. */
static void reopen(void)
{
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    if (!g_path[0]) return;
    int fd = open(g_path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd < 0) return;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    g_fd = fd;
}

/* Open the ring <dir>/<name>.log. dir NULL = $G80_LOG_DIR or /usr_data/g80/log; max 0 = 1 MB. */
void g80_log_open(const char *dir, const char *name, size_t max_bytes)
{
    if (!dir || !*dir) dir = getenv("G80_LOG_DIR");
    if (!dir || !*dir) dir = "/usr_data/g80/log";
    if (!name || !*name) name = "g80";
    g_max = max_bytes ? max_bytes : G80_LOG_DEFAULT_MAX;
    if (g_max < 256) g_max = 256;
    const char *e = getenv("G80_LOG_STDERR");
    g_stderr = (e && strcmp(e, "1") == 0);
    int n = snprintf(g_path, sizeof g_path, "%s/%s.log", dir, name);
    if (n < 0 || (size_t)n >= sizeof g_path) { g_path[0] = 0; reopen(); return; }
    snprintf(g_path1, sizeof g_path1, "%s.1", g_path);
    mkdirs(dir);
    reopen();
}

/* printf-style line with a local timestamp; one write() per line, cut at 1024 bytes. */
void g80_log(const char *fmt, ...)
{
    int saved_errno = errno;
    char line[G80_LOG_LINE_MAX + 1];
    struct timeval tv;
    struct tm tm;
    gettimeofday(&tv, NULL);
    time_t t = tv.tv_sec;
    localtime_r(&t, &tm);
    int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d ", tm.tm_year + 1900,
                     tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(tv.tv_usec / 1000));
    if (n < 0) n = 0;
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    size_t len = (size_t)n + (m < 0 ? 0 : (size_t)m);
    if (len > G80_LOG_LINE_MAX - 1) len = G80_LOG_LINE_MAX - 1;   /* room for the newline */
    for (size_t i = (size_t)n; i < len; i++)                     /* one record = one line */
        if (line[i] == '\n' || line[i] == '\r') line[i] = ' ';
    line[len++] = '\n';

    if (g_stderr < 0) { const char *e = getenv("G80_LOG_STDERR"); g_stderr = (e && strcmp(e, "1") == 0); }
    if (g_stderr) { ssize_t w = write(2, line, len); (void)w; }

    if (g_fd >= 0) {
        struct stat st;
        if (fstat(g_fd, &st) != 0) {
            reopen();
        } else if ((size_t)st.st_size >= g_max) {
            (void)rename(g_path, g_path1);   /* replaces an older .log.1: the ring keeps 2 files */
            reopen();
        }
        if (g_fd >= 0) { ssize_t w = write(g_fd, line, len); (void)w; }
    }
    errno = saved_errno;
}

/* Close the ring; later g80_log calls only mirror to stderr (if enabled). */
void g80_log_close(void)
{
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_path[0] = 0;
}
