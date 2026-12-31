/* g80_jukebox.h — reusable, fail-safe Jukebox persistent storage for G80 apps (C99).
 * Spec: specs/20_sdk.md §10, specs/70_cartridge.md §1; background: docs/70_jukebox_storage.md.
 *
 * Root layout:
 *   <root>/<app-id>/<entry>
 * where <root> is G80_JUKEBOX_ROOT if set and non-empty, else G80_JUKEBOX_DEFAULT_ROOT
 * ("/usr_data/g80/store"). Everything under /usr_data/g80/ is outside /usr_data/media/,
 * so OEM indexers (Tracker, Gracenote, AppMediaPlayer) never scan it.
 *
 * Important caveat: OEM Format Jukebox and Factory Reset wipe all of /usr_data/g80/.
 */
#ifndef G80_JUKEBOX_H
#define G80_JUKEBOX_H

#include <stddef.h>
#include <stdint.h>

#define G80_JUKEBOX_DEFAULT_ROOT  "/usr_data/g80/store"
#define G80_JUKEBOX_ENV_ROOT      "G80_JUKEBOX_ROOT"
#define G80_JUKEBOX_RESERVE_BYTES (2ULL * 1024ULL * 1024ULL * 1024ULL)  /* 2 GiB free-space floor */
#define G80_JUKEBOX_CHUNK_BYTES   (256U * 1024U)                        /* 256 KiB copy chunk */
#define G80_JUKEBOX_MAX_DEPTH     32
#define G80_JUKEBOX_ID_MAX        32
#define G80_JUKEBOX_NAME_MAX      255

/* Return codes (0 = success, negative = failure). */
enum {
    G80_JB_OK           =  0,
    G80_JB_EINVAL       = -1,   /* bad argument, invalid app_id or entry name, unsupported file type */
    G80_JB_ENOENT       = -2,   /* source or stored entry does not exist */
    G80_JB_EEXIST       = -3,   /* destination already exists and G80_JB_OPT_REPLACE not set */
    G80_JB_ENOSPC       = -4,   /* insufficient free space after reserve floor */
    G80_JB_ECANCEL      = -5,   /* aborted by progress callback */
    G80_JB_ELOOP        = -6,   /* symlink encountered where disallowed */
    G80_JB_EIO          = -7,   /* I/O, short read/write, fsync, or rename failure */
    G80_JB_ENAMETOOLONG = -8,   /* path exceeds caller buffer or internal limit */
    G80_JB_EISDIR       = -9,   /* file/directory type mismatch */
    G80_JB_ERANGE       = -10   /* directory recursion depth exceeded */
};

/* Flags for g80_jb_copy_opts.flags. */
#define G80_JB_OPT_REPLACE        (1U << 0)  /* atomically replace an existing entry */
#define G80_JB_OPT_PRESERVE_MTIME (1U << 1)  /* preserve source mtime/atime on files and dirs */
#define G80_JB_OPT_EXACT_RESERVE  (1U << 2)  /* use reserve_bytes literally (even if 0) */

typedef struct g80_jb_space {
    uint64_t total_bytes;   /* filesystem total bytes */
    uint64_t free_bytes;    /* total unallocated bytes */
    uint64_t avail_bytes;   /* bytes available to unprivileged user (meego) */
} g80_jb_space;

/* Progress / throttle / cancel callback for copy operations.
 * Called after each copied chunk (and once for 0-byte files). Returning non-zero aborts cleanly,
 * removes staging .tmp-*, and causes the copy function to return G80_JB_ECANCEL. */
typedef int (*g80_jb_progress_fn)(uint64_t bytes_done, uint64_t bytes_total,
                                  const char *current_rel, void *ud);

/* copy_dir: called once, when every file is in the staging folder and before it gets its name: the app may add files of its
 * own there (stage_dfd: openat) or set the folder's times. They appear with the copy, or not at all. Must fsync what it
 * writes. Not G80_JB_OK: the copy is given up, and copy_dir returns that. */
typedef int (*g80_jb_prepare_fn)(int stage_dfd, void *ud);

typedef struct g80_jb_copy_opts {
    unsigned           flags;           /* bitmask of G80_JB_OPT_* */
    uint64_t           reserve_bytes;   /* 0 => G80_JUKEBOX_RESERVE_BYTES unless G80_JB_OPT_EXACT_RESERVE */
    g80_jb_progress_fn progress;        /* optional */
    void              *ud;              /* passed to progress and prepare */
    g80_jb_prepare_fn  prepare;         /* optional; copy_dir only */
} g80_jb_copy_opts;

/* Listing callback for g80_jukebox_list.
 * size_bytes is st_size for regular files and 0 for directories.
 * Returning non-zero stops iteration and causes g80_jukebox_list to return G80_JB_ECANCEL. */
typedef int (*g80_jb_list_fn)(const char *name, int is_dir, uint64_t size_bytes, void *ud);

/* Human-readable string for a G80_JB_* code. */
const char *g80_jukebox_strerror(int err);

/* Strict validation helpers. Return 1 if valid, 0 if invalid.
 *   app_id: 1..32 bytes, ASCII [a-z0-9_-] only.
 *   name:   1..255 bytes, no '/', no leading '.', no control chars (< 0x20 or 0x7f). */
int g80_jukebox_valid_app_id(const char *app_id);
int g80_jukebox_valid_name(const char *name);

/* Resolve per-app store path (<root>/<app_id>) into out. Does not create it.
 * Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_root(const char *app_id, char *out, size_t outlen);

/* Query filesystem space for the app's store (walks up to nearest existing ancestor if missing).
 * Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_space(const char *app_id, g80_jb_space *out);

/* Compute total bytes of regular files under path (does not follow symlinks).
 * For a single regular file, writes its st_size. Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_dir_size(const char *path, uint64_t *out_bytes);

/* Return 1 if <store>/<name> exists as a regular file or directory (symlinks return 0), else 0. */
int g80_jukebox_exists(const char *app_id, const char *name);

/* Atomically copy a single regular file into <store>/<name> via .tmp-<name>-<pid>.
 * Refuses symlinks, checks free space + reserve upfront, copies in 256 KiB chunks, verifies byte
 * count, optionally preserves mtime, fsyncs file and parent dir, renames atomically.
 * Never overwrites an existing entry unless G80_JB_OPT_REPLACE is set.
 * Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_copy_file(const char *app_id, const char *src_path, const char *name,
                          const g80_jb_copy_opts *opts);

/* Atomically copy a directory tree into <store>/<name> via .tmp-<name>-<pid>.
 * Same safety guarantees as g80_jukebox_copy_file. When replacing an existing directory, the old
 * directory stays intact until the entire new directory is written and fsynced; only then is it moved
 * to .old-<pid>/<name>, the new one renamed into place, and the old one removed. Cut between the two
 * renames, the next g80_jukebox_cleanup() puts the old one back.
 * Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_copy_dir(const char *app_id, const char *src_dir, const char *name,
                         const g80_jb_copy_opts *opts);

/* Safely remove <store>/<name>: renames to .trash-<name>-<pid>, fsyncs parent, recursively deletes
 * using openat/unlinkat with O_NOFOLLOW (never follows symlinks outside), fsyncs parent.
 * If <name> itself is a symlink, unlinks only the symlink. Returns G80_JB_OK or negative G80_JB_*. */
int g80_jukebox_remove(const char *app_id, const char *name);

/* Remove leftover .tmp-*, .trash-* and .old-* entries directly inside <store> using the safe remover. An
 * entry in .old-* whose name is free is put back first (see g80_jukebox_copy_dir). While a copy or a removal
 * of any process is under way (flock on the store) nothing is touched, and 0 is returned.
 * Normal entries and other dot-prefixed entries are untouched. Missing store returns 0.
 * Returns number of removed orphan entries (>= 0) or negative G80_JB_*. */
int g80_jukebox_cleanup(const char *app_id);

/* List public entries directly inside <store> (ignores all dot-prefixed entries and symlinks).
 * Missing store returns 0. Returns number of entries passed to cb (>= 0) or negative G80_JB_*. */
int g80_jukebox_list(const char *app_id, g80_jb_list_fn cb, void *ud);

#endif
