/* t_jukebox.c — host unit tests for g80_jukebox (specs/20_sdk.md §10).
 * Usage: t_jukebox <scratch dir>. Exit 0 = all pass. */
#include "g80_jukebox.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void write_file_bytes(const char *path, size_t n, unsigned char fill, time_t mtime)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    if (fd < 0) return;
    unsigned char buf[4096];
    for (size_t i = 0; i < sizeof buf; i++) buf[i] = (unsigned char)(fill + (i & 0x1f));
    size_t left = n;
    while (left > 0) {
        size_t chunk = left < sizeof buf ? left : sizeof buf;
        ssize_t w = write(fd, buf, chunk);
        CHECK(w == (ssize_t)chunk);
        if (w <= 0) break;
        left -= (size_t)w;
    }
    if (mtime > 0) {
        struct timespec ts[2] = { { mtime, 0 }, { mtime, 0 } };
        CHECK(futimens(fd, ts) == 0);
    }
    close(fd);
}

static time_t file_mtime(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return -1;
    return st.st_mtime;
}

static int file_eq(const char *a, const char *b)
{
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0 || sa.st_size != sb.st_size) return 0;
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    if (!fa || !fb) { if (fa) fclose(fa); if (fb) fclose(fb); return 0; }
    unsigned char ba[4096], bb[4096];
    int ok = 1;
    for (;;) {
        size_t ra = fread(ba, 1, sizeof ba, fa);
        size_t rb = fread(bb, 1, sizeof bb, fb);
        if (ra != rb || memcmp(ba, bb, ra) != 0) { ok = 0; break; }
        if (ra == 0) break;
    }
    fclose(fa);
    fclose(fb);
    return ok;
}

static int count_prefix(const char *dir, const char *prefix)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    int c = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, prefix, strlen(prefix)) == 0) c++;
    }
    closedir(d);
    return c;
}

static void test_validation(void)
{
    CHECK(g80_jukebox_valid_app_id("surround") == 1);
    CHECK(g80_jukebox_valid_app_id("my_app-2") == 1);
    CHECK(g80_jukebox_valid_app_id("a") == 1);
    CHECK(g80_jukebox_valid_app_id("12345678901234567890123456789012") == 1);
    CHECK(g80_jukebox_valid_app_id("123456789012345678901234567890123") == 0);
    CHECK(g80_jukebox_valid_app_id("") == 0);
    CHECK(g80_jukebox_valid_app_id(NULL) == 0);
    CHECK(g80_jukebox_valid_app_id("Bad") == 0);
    CHECK(g80_jukebox_valid_app_id("a/b") == 0);
    CHECK(g80_jukebox_valid_app_id("..") == 0);
    CHECK(g80_jukebox_valid_app_id(".hidden") == 0);
    CHECK(g80_jukebox_valid_app_id("a b") == 0);

    CHECK(g80_jukebox_valid_name("Pink Floyd - Wish You Were Here") == 1);
    CHECK(g80_jukebox_valid_name("album.tar") == 1);
    CHECK(g80_jukebox_valid_name("a..b") == 1);
    CHECK(g80_jukebox_valid_name("") == 0);
    CHECK(g80_jukebox_valid_name(NULL) == 0);
    CHECK(g80_jukebox_valid_name(".") == 0);
    CHECK(g80_jukebox_valid_name("..") == 0);
    CHECK(g80_jukebox_valid_name(".hidden") == 0);
    CHECK(g80_jukebox_valid_name(".tmp-x") == 0);
    CHECK(g80_jukebox_valid_name(".trash-x") == 0);
    CHECK(g80_jukebox_valid_name("a/b") == 0);
    CHECK(g80_jukebox_valid_name("a\nb") == 0);
    CHECK(g80_jukebox_valid_name("a\x7f" "b") == 0);
    char longname[257];
    memset(longname, 'x', 255);
    longname[255] = 0;
    CHECK(g80_jukebox_valid_name(longname) == 1);
    longname[255] = 'y';
    longname[256] = 0;
    CHECK(g80_jukebox_valid_name(longname) == 0);

    CHECK(g80_jukebox_strerror(G80_JB_OK) != NULL);
    CHECK(g80_jukebox_strerror(G80_JB_ENOSPC) != NULL);
    CHECK(g80_jukebox_strerror(-999) != NULL);
}

typedef struct prog_state {
    int calls;
    int cancel_at;
    uint64_t last_done;
    uint64_t last_total;
    char last_rel[256];
} prog_state;

static int on_prog(uint64_t done, uint64_t total, const char *rel, void *ud)
{
    prog_state *ps = ud;
    ps->calls++;
    ps->last_done = done;
    ps->last_total = total;
    snprintf(ps->last_rel, sizeof ps->last_rel, "%s", rel ? rel : "");
    return (ps->cancel_at > 0 && ps->calls >= ps->cancel_at) ? 1 : 0;
}

typedef struct list_state {
    int count;
    int found_file;
    int found_dir;
    int saw_dot;
    int saw_symlink;
    uint64_t file_sz;
    int stop_at;
} list_state;

static int on_list(const char *name, int is_dir, uint64_t size_bytes, void *ud)
{
    list_state *ls = ud;
    ls->count++;
    if (name[0] == '.') ls->saw_dot = 1;
    if (strcmp(name, "sym_entry") == 0) ls->saw_symlink = 1;
    if (strcmp(name, "single.ac3") == 0 && !is_dir) { ls->found_file = 1; ls->file_sz = size_bytes; }
    if (strcmp(name, "Album One") == 0 && is_dir) ls->found_dir = 1;
    return (ls->stop_at > 0 && ls->count >= ls->stop_at) ? 1 : 0;
}

static void test_all(const char *scratch)
{
    char root[512], src[512], store[600], p[1024], q[1024], outside[1024];
    snprintf(root, sizeof root, "%s/jbroot", scratch);
    snprintf(src, sizeof src, "%s/src", scratch);
    mkdir(src, 0755);
    CHECK(setenv(G80_JUKEBOX_ENV_ROOT, root, 1) == 0);

    /* Root resolution (store does not exist yet). */
    CHECK(g80_jukebox_root("surround", store, sizeof store) == G80_JB_OK);
    CHECK(strstr(store, "/jbroot/surround") != NULL);
    CHECK(g80_jukebox_root("../bad", store, sizeof store) == G80_JB_EINVAL);
    CHECK(g80_jukebox_exists("surround", "nope") == 0);
    CHECK(g80_jukebox_cleanup("surround") == 0);
    list_state empty_ls = {0};
    CHECK(g80_jukebox_list("surround", on_list, &empty_ls) == 0);

    /* Space query walks up to existing ancestor even before jbroot exists. */
    g80_jb_space sp;
    CHECK(g80_jukebox_space("surround", &sp) == G80_JB_OK);
    CHECK(sp.total_bytes > 0 && sp.avail_bytes > 0);

    /* Prepare source single file (> 2 chunks = 600 KiB) with an old mtime. */
    time_t old_t = 1577836800;  /* 2020-01-01 00:00:00 UTC */
    snprintf(p, sizeof p, "%s/track.ac3", src);
    write_file_bytes(p, 600U * 1024U, 0x30, old_t);

    /* Insufficient space / reserve floor rejection. */
    g80_jb_copy_opts nospc = {
        .flags = G80_JB_OPT_EXACT_RESERVE,
        .reserve_bytes = sp.avail_bytes + 1ULL,
    };
    CHECK(g80_jukebox_copy_file("surround", p, "single.ac3", &nospc) == G80_JB_ENOSPC);
    CHECK(g80_jukebox_exists("surround", "single.ac3") == 0);

    /* Single file copy with progress + preserve mtime. */
    prog_state ps = {0};
    g80_jb_copy_opts opts = {
        .flags = G80_JB_OPT_EXACT_RESERVE | G80_JB_OPT_PRESERVE_MTIME,
        .reserve_bytes = 0,
        .progress = on_prog,
        .ud = &ps,
    };
    CHECK(g80_jukebox_copy_file("surround", p, "single.ac3", &opts) == G80_JB_OK);
    CHECK(ps.calls == 3 && ps.last_done == 600U * 1024U && ps.last_total == 600U * 1024U);
    CHECK(g80_jukebox_exists("surround", "single.ac3") == 1);
    snprintf(q, sizeof q, "%s/single.ac3", store);
    CHECK(file_eq(p, q));
    CHECK(file_mtime(q) == old_t);
    CHECK(count_prefix(store, ".tmp-") == 0);

    /* Refuse overwrite without G80_JB_OPT_REPLACE. */
    CHECK(g80_jukebox_copy_file("surround", p, "single.ac3", &opts) == G80_JB_EEXIST);
    /* Allow overwrite with G80_JB_OPT_REPLACE. */
    opts.flags |= G80_JB_OPT_REPLACE;
    CHECK(g80_jukebox_copy_file("surround", p, "single.ac3", &opts) == G80_JB_OK);

    /* Long valid name (255 bytes) hashes temp filename cleanly. */
    char longname[256];
    memset(longname, 'a', 255);
    longname[255] = 0;
    CHECK(g80_jukebox_copy_file("surround", p, longname, &opts) == G80_JB_OK);
    CHECK(g80_jukebox_exists("surround", longname) == 1);
    CHECK(g80_jukebox_remove("surround", longname) == G80_JB_OK);
    CHECK(g80_jukebox_exists("surround", longname) == 0);

    /* Mid-copy cancellation removes .tmp-* and leaves no final entry. */
    memset(&ps, 0, sizeof ps);
    ps.cancel_at = 2;
    opts.flags = G80_JB_OPT_EXACT_RESERVE;
    CHECK(g80_jukebox_copy_file("surround", p, "cancelled.ac3", &opts) == G80_JB_ECANCEL);
    CHECK(g80_jukebox_exists("surround", "cancelled.ac3") == 0);
    CHECK(count_prefix(store, ".tmp-") == 0);

    /* Reject symlink source. */
    snprintf(q, sizeof q, "%s/link.ac3", src);
    CHECK(symlink(p, q) == 0);
    CHECK(g80_jukebox_copy_file("surround", q, "fromlink.ac3", &opts) == G80_JB_ELOOP);
    CHECK(g80_jukebox_exists("surround", "fromlink.ac3") == 0);

    /* Reject invalid names. */
    CHECK(g80_jukebox_copy_file("surround", p, "../escape", &opts) == G80_JB_EINVAL);
    CHECK(g80_jukebox_copy_file("surround", p, ".hidden", &opts) == G80_JB_EINVAL);
    CHECK(g80_jukebox_copy_file("surround", p, "a/b", &opts) == G80_JB_EINVAL);

    /* Directory tree copy with nested subdir + mtime preservation. */
    char alb[600], sub[700], f1[800], f2[800];
    snprintf(alb, sizeof alb, "%s/album1", src);
    snprintf(sub, sizeof sub, "%s/sub", alb);
    mkdir(alb, 0755);
    mkdir(sub, 0755);
    snprintf(f1, sizeof f1, "%s/01.ac3", alb);
    snprintf(f2, sizeof f2, "%s/02.ac3", sub);
    write_file_bytes(f1, 300U * 1024U, 0x10, old_t);
    write_file_bytes(f2, 300U * 1024U, 0x20, old_t + 60);
    struct timespec dts[2] = { { old_t, 0 }, { old_t, 0 } };
    CHECK(utimensat(AT_FDCWD, sub, dts, 0) == 0);
    CHECK(utimensat(AT_FDCWD, alb, dts, 0) == 0);

    uint64_t alb_sz = 0;
    CHECK(g80_jukebox_dir_size(alb, &alb_sz) == G80_JB_OK && alb_sz == 600U * 1024U);

    memset(&ps, 0, sizeof ps);
    opts.flags = G80_JB_OPT_EXACT_RESERVE | G80_JB_OPT_PRESERVE_MTIME;
    opts.progress = on_prog;
    opts.ud = &ps;
    CHECK(g80_jukebox_copy_dir("surround", alb, "Album One", &opts) == G80_JB_OK);
    CHECK(g80_jukebox_exists("surround", "Album One") == 1);
    CHECK(ps.last_done == 600U * 1024U && ps.last_total == 600U * 1024U);
    snprintf(q, sizeof q, "%s/Album One/01.ac3", store);
    CHECK(file_eq(f1, q) && file_mtime(q) == old_t);
    snprintf(q, sizeof q, "%s/Album One/sub/02.ac3", store);
    CHECK(file_eq(f2, q) && file_mtime(q) == old_t + 60);
    snprintf(q, sizeof q, "%s/Album One/sub", store);
    CHECK(file_mtime(q) == old_t);
    snprintf(q, sizeof q, "%s/Album One", store);
    CHECK(file_mtime(q) == old_t);
    CHECK(count_prefix(store, ".tmp-") == 0);

    /* Refuse directory overwrite without G80_JB_OPT_REPLACE; replace with it. */
    CHECK(g80_jukebox_copy_dir("surround", alb, "Album One", &opts) == G80_JB_EEXIST);
    opts.flags |= G80_JB_OPT_REPLACE;
    CHECK(g80_jukebox_copy_dir("surround", alb, "Album One", &opts) == G80_JB_OK);
    CHECK(count_prefix(store, ".tmp-") == 0 && count_prefix(store, ".trash-") == 0);

    /* Mid-copy cancel during directory copy cleans .tmp-* and leaves no Album Two. */
    memset(&ps, 0, sizeof ps);
    ps.cancel_at = 2;
    opts.flags = G80_JB_OPT_EXACT_RESERVE;
    CHECK(g80_jukebox_copy_dir("surround", alb, "Album Two", &opts) == G80_JB_ECANCEL);
    CHECK(g80_jukebox_exists("surround", "Album Two") == 0);
    CHECK(count_prefix(store, ".tmp-") == 0);

    /* Symlink inside directory source is refused. */
    char badalb[600], badsym[700];
    snprintf(badalb, sizeof badalb, "%s/badalb", src);
    mkdir(badalb, 0755);
    snprintf(badsym, sizeof badsym, "%s/evil", badalb);
    CHECK(symlink(p, badsym) == 0);
    CHECK(g80_jukebox_copy_dir("surround", badalb, "Bad Album", &opts) == G80_JB_ELOOP);
    CHECK(g80_jukebox_exists("surround", "Bad Album") == 0);
    CHECK(count_prefix(store, ".tmp-") == 0);

    /* Safe removal: directory containing symlink to an OUTSIDE file MUST NOT delete outside target. */
    snprintf(outside, sizeof outside, "%s/outside_keep.txt", scratch);
    write_file_bytes(outside, 128, 0x55, 0);
    snprintf(q, sizeof q, "%s/Album One/outside_link", store);
    CHECK(symlink(outside, q) == 0);
    CHECK(g80_jukebox_remove("surround", "Album One") == G80_JB_OK);
    CHECK(g80_jukebox_exists("surround", "Album One") == 0);
    CHECK(access(outside, F_OK) == 0);  /* outside file MUST still exist! */
    CHECK(count_prefix(store, ".trash-") == 0);

    /* Copy Album One back for list & orphan cleanup tests. */
    opts.progress = NULL;
    CHECK(g80_jukebox_copy_dir("surround", alb, "Album One", &opts) == G80_JB_OK);

    /* Plant orphan .tmp-*, .trash-* (including one containing a symlink to outside), dotfile, and symlink entry. */
    snprintf(q, sizeof q, "%s/.tmp-orphan-123", store);
    mkdir(q, 0755);
    snprintf(p, sizeof p, "%s/partial.bin", q);
    write_file_bytes(p, 32, 0x11, 0);
    snprintf(q, sizeof q, "%s/.trash-old-456", store);
    mkdir(q, 0755);
    snprintf(p, sizeof p, "%s/escape_link", q);
    CHECK(symlink(outside, p) == 0);
    snprintf(q, sizeof q, "%s/.tmp-file-789", store);
    write_file_bytes(q, 16, 0x22, 0);
    snprintf(q, sizeof q, "%s/.keephidden", store);
    write_file_bytes(q, 8, 0x33, 0);
    snprintf(q, sizeof q, "%s/sym_entry", store);
    CHECK(symlink(outside, q) == 0);

    /* List ignores all dot-prefixed entries and symlinks. */
    list_state ls = {0};
    CHECK(g80_jukebox_list("surround", on_list, &ls) == 2);
    CHECK(ls.count == 2 && ls.found_file && ls.found_dir);
    CHECK(!ls.saw_dot && !ls.saw_symlink);
    CHECK(ls.file_sz == 600U * 1024U);

    /* List early stop returns G80_JB_ECANCEL. */
    memset(&ls, 0, sizeof ls);
    ls.stop_at = 1;
    CHECK(g80_jukebox_list("surround", on_list, &ls) == G80_JB_ECANCEL);

    /* Cleanup removes all 3 .tmp-/.trash- orphans, leaves normal entries and .keephidden and outside target. */
    CHECK(g80_jukebox_cleanup("surround") == 3);
    CHECK(count_prefix(store, ".tmp-") == 0 && count_prefix(store, ".trash-") == 0);
    CHECK(g80_jukebox_exists("surround", "Album One") == 1);
    CHECK(g80_jukebox_exists("surround", "single.ac3") == 1);
    snprintf(q, sizeof q, "%s/.keephidden", store);
    CHECK(access(q, F_OK) == 0);
    CHECK(access(outside, F_OK) == 0);

    /* Removing a top-level symlink entry unlinks only the symlink, keeping target intact. */
    CHECK(g80_jukebox_remove("surround", "sym_entry") == G80_JB_OK);
    CHECK(access(outside, F_OK) == 0);

    /* Removing missing entry returns G80_JB_ENOENT. */
    CHECK(g80_jukebox_remove("surround", "does_not_exist") == G80_JB_ENOENT);

    /* Symlink app store dir is refused. */
    char evil_store[600];
    snprintf(evil_store, sizeof evil_store, "%s/symapp", root);
    CHECK(symlink(src, evil_store) == 0);
    CHECK(g80_jukebox_cleanup("symapp") == G80_JB_ELOOP);
    CHECK(g80_jukebox_copy_file("symapp", outside, "x.txt", &opts) == G80_JB_ELOOP);

    unsetenv(G80_JUKEBOX_ENV_ROOT);
}

/* The power goes, or another process is at work: what is on the disk then, and what cleanup makes of it. */
static int cleaned;
static int clean_meanwhile(uint64_t done, uint64_t total, const char *rel, void *ud)
{
    (void)done; (void)total; (void)rel;
    pid_t pid = fork();                                 /* another process of the same app starts */
    if (!pid) _exit(g80_jukebox_cleanup(ud) == 0 ? 0 : 1);
    int st = -1;
    waitpid(pid, &st, 0);
    if (st == 0) cleaned++;
    return 0;
}
static int add_note(int dfd, void *ud)
{
    int fd = openat(dfd, "note.txt", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return G80_JB_EIO;
    ssize_t n = write(fd, ud, strlen(ud));
    close(fd);
    return n == (ssize_t)strlen(ud) ? G80_JB_OK : G80_JB_EIO;
}
static int refuse(int dfd, void *ud) { (void)dfd; (void)ud; return G80_JB_EIO; }

static void test_interrupted(const char *scratch)
{
    char root[300], src[300], store[400], p[600], q[600];
    snprintf(root, sizeof root, "%s/cut", scratch);
    snprintf(src, sizeof src, "%s/cut_src", scratch);
    snprintf(store, sizeof store, "%s/surround", root);
    setenv(G80_JUKEBOX_ENV_ROOT, root, 1);
    mkdir(src, 0755);
    snprintf(p, sizeof p, "%s/01.ac3", src);
    write_file_bytes(p, 700000, 1, 0);
    g80_jb_copy_opts o = { .flags = G80_JB_OPT_EXACT_RESERVE };
    CHECK(g80_jukebox_copy_dir("surround", src, "Album", &o) == G80_JB_OK);

    /* a replace that was cut between its two renames: the old copy was moved away, the new one is not in place */
    snprintf(p, sizeof p, "%s/.old-77", store);
    CHECK(mkdir(p, 0755) == 0);
    snprintf(p, sizeof p, "%s/Album", store);
    snprintf(q, sizeof q, "%s/.old-77/Album", store);
    CHECK(rename(p, q) == 0);
    CHECK(g80_jukebox_exists("surround", "Album") == 0);
    CHECK(g80_jukebox_cleanup("surround") >= 0);
    CHECK(g80_jukebox_exists("surround", "Album") == 1);
    CHECK(count_prefix(store, ".old-") == 0);

    /* cut after the second rename: the new copy counts */
    snprintf(p, sizeof p, "%s/.old-78", store);
    CHECK(mkdir(p, 0755) == 0);
    snprintf(q, sizeof q, "%s/.old-78/Album", store);
    CHECK(mkdir(q, 0755) == 0);
    CHECK(g80_jukebox_cleanup("surround") == 1);
    snprintf(p, sizeof p, "%s/Album/01.ac3", store);
    CHECK(access(p, F_OK) == 0);
    CHECK(count_prefix(store, ".old-") == 0);

    /* a replace that goes through leaves nothing behind */
    o.flags |= G80_JB_OPT_REPLACE;
    CHECK(g80_jukebox_copy_dir("surround", src, "Album", &o) == G80_JB_OK);
    CHECK(count_prefix(store, ".") == 2);               /* "." and ".." */

    /* cleanup in another process does not take the staging folder from under a copy */
    o.progress = clean_meanwhile; o.ud = (void *)"surround";
    CHECK(g80_jukebox_copy_dir("surround", src, "Album Two", &o) == G80_JB_OK);
    CHECK(cleaned > 0);
    snprintf(p, sizeof p, "%s/01.ac3", src);
    snprintf(q, sizeof q, "%s/Album Two/01.ac3", store);
    CHECK(file_eq(p, q));

    /* prepare: something of the app's own comes with the copy, or the copy does not come */
    o.progress = NULL; o.prepare = add_note; o.ud = (void *)"hello";
    CHECK(g80_jukebox_copy_dir("surround", src, "Noted", &o) == G80_JB_OK);
    snprintf(p, sizeof p, "%s/Noted/note.txt", store);
    CHECK(access(p, F_OK) == 0);
    o.prepare = refuse;
    CHECK(g80_jukebox_copy_dir("surround", src, "Refused", &o) == G80_JB_EIO);
    CHECK(g80_jukebox_exists("surround", "Refused") == 0);
    CHECK(count_prefix(store, ".tmp-") == 0);
    unsetenv(G80_JUKEBOX_ENV_ROOT);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: t_jukebox <scratch dir>\n"); return 2; }
    test_validation();
    test_all(argv[1]);
    test_interrupted(argv[1]);
    printf("t_jukebox: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
