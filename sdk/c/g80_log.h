/* g80_log — bounded, always-on log ring: <dir>/<name>.log, rotated to <name>.log.1 at max_bytes (default
 * 1 MB), so a process never uses more than 2 x max_bytes. Never fails the caller, never blocks for long
 * (O_APPEND writes of one line). Spec: apps/specs/20_sdk.md §8. */
#ifndef G80_LOG_H
#define G80_LOG_H

#include <stddef.h>

/* dir NULL = $G80_LOG_DIR or /usr_data/g80/log. Also mirrors to stderr when $G80_LOG_STDERR=1. */
void g80_log_open(const char *dir, const char *name, size_t max_bytes);
/* printf-style; a timestamp "YYYY-mm-dd HH:MM:SS.mmm " and a newline are added. */
void g80_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void g80_log_close(void);

#endif
