/* manifest.c — app.json loading and validation (spec 30 §4). Every rule failure skips the app and
 * produces one problem line "<folder>: <reason>" for the Settings screen. */
#include <dirent.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "launcher.h"
#include "g80app.h"

#define MAX_FOLDERS 64
#define MAX_FILE    (64 * 1024)

/* id_valid: [a-z0-9_-]{1,32}. */
static int id_valid(const char *s)
{
    size_t i, n = strlen(s);
    if (n < 1 || n > 32) return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

/* relpath_valid: relative, non-empty, < 256, no ".." component, no empty component, printable. */
static int relpath_valid(const char *p)
{
    const char *s = p;
    size_t n = strlen(p);
    if (n == 0 || n >= 256 || p[0] == '/' || !line_valid(p)) return 0;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len == 0) return 0;
        if (len == 2 && s[0] == '.' && s[1] == '.') return 0;
        s += len;
        if (*s == '/') s++;
    }
    return 1;
}

/* utf8_chars: number of code points (validates nothing beyond lead bytes). */
static size_t utf8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

/* env_name_ok: [A-Z0-9_]+ (<= 63), not G80_*, DISPLAY, LD_*. */
static int env_name_ok(const char *k)
{
    size_t i, n = strlen(k);
    if (n == 0 || n > 63) return 0;
    for (i = 0; i < n; i++) {
        char c = k[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    if (!strncmp(k, "G80_", 4) || !strcmp(k, "DISPLAY") || !strncmp(k, "LD_", 3)) return 0;
    return 1;
}

/* num_int: a JSON number that is an integer within [lo, hi]. */
static int num_int(const g80j *v, double lo, double hi, long *out)
{
    double d;
    if (g80j_kind(v) != G80J_NUM) return 0;
    d = g80j_num(v, 0);
    if (!(d >= lo && d <= hi) || floor(d) != d) return 0;
    *out = (long)d;
    return 1;
}

/* menu_list: one list of the app's own menu items, appended to what m has. -1 with why. */
static int menu_list(manifest *m, const g80j *v, const char *key, char *why, size_t whylen)
{
#define BAD(...) do { snprintf(why, whylen, __VA_ARGS__); return -1; } while (0)
    size_t nitems, k;
    int j;
    if (g80j_kind(v) != G80J_ARR) BAD("%s must be an array", key);
    nitems = g80j_len(v);
    if (nitems < 1 || nitems + (size_t)m->menu_n > M_MAX_MENU) BAD("%s must have 1-%d items", key, M_MAX_MENU - m->menu_n);
    for (k = 0; k < nitems; k++) {
        const g80j *it = g80j_at(v, k), *sv;
        const char *mid = g80j_gets(it, "id", NULL), *ml = g80j_gets(it, "label", NULL);
        if (g80j_kind(it) != G80J_OBJ || !mid || !id_valid(mid) || strlen(mid) >= sizeof m->menu_ids[0])
            BAD("%s[%zu] must have an id like an app id", key, k);
        if (!ml || !*ml || utf8_chars(ml) > 30 || strlen(ml) >= sizeof m->menu_labels[0] || !line_valid(ml))
            BAD("%s[%zu] label must be 1-30 characters", key, k);
        for (j = 0; j < m->menu_n; j++)
            if (!strcmp(m->menu_ids[j], mid)) BAD("%s[%zu] duplicate id %s", key, k, mid);
        sv = g80j_get(it, "stay");
        if (sv && g80j_kind(sv) != G80J_BOOL) BAD("%s[%zu] stay must be true or false", key, k);
        if ((sv = g80j_get(it, "range")) != NULL) {   /* launcher 1.12.0: [min, max, step] */
            long r[3];
            int ok = g80j_kind(sv) == G80J_ARR && g80j_len(sv) == 3;
            for (j = 0; ok && j < 3; j++) ok = num_int(g80j_at(sv, (size_t)j), -1000, 1000, &r[j]);
            if (!ok || r[0] >= r[1] || r[2] < 1 || (r[1] - r[0]) % r[2] || (r[1] - r[0]) / r[2] > 100)
                BAD("%s[%zu] range must be [min, max, step] with 1-100 whole steps", key, k);
            for (j = 0; j < 3; j++) m->menu_range[m->menu_n][j] = (int)r[j];
        }
        sv = g80j_get(it, "stay");
        strcpy(m->menu_ids[m->menu_n], mid);
        strcpy(m->menu_labels[m->menu_n], ml);
        m->menu_stay[m->menu_n] = sv ? g80j_bool(sv, 0) : 0;
        m->menu_n++;
    }
    return 0;
#undef BAD
}

#define FAIL(...) do { snprintf(why, whylen, __VA_ARGS__); goto fail; } while (0)

int manifest_parse(const char *dir, const char *folder, const char *text, size_t len, manifest *m,
                   char *why, size_t whylen)
{
    char err[96], path[1024];
    g80j *root = NULL;
    const g80j *v;
    const char *s;
    struct stat st;
    long l;
    size_t i;

    memset(m, 0, sizeof *m);
    if (!id_valid(folder)) { snprintf(why, whylen, "folder name is not a valid id"); return -1; }
    root = g80j_parse(text, len, err, sizeof err);
    if (!root) FAIL("app.json is not valid JSON (%s)", err);
    if (g80j_kind(root) != G80J_OBJ) FAIL("app.json is not an object");

    v = g80j_get(root, "id");
    if (g80j_kind(v) != G80J_STR) FAIL("id missing");
    if (strcmp(g80j_str(v, ""), folder)) FAIL("id does not match the folder");
    snprintf(m->id, sizeof m->id, "%s", folder);

    v = g80j_get(root, "name");
    s = g80j_str(v, NULL);
    if (!s) FAIL("name missing");
    if (!*s || utf8_chars(s) > 40 || strlen(s) >= sizeof m->name || !line_valid(s)) FAIL("name must be 1-40 characters");
    strcpy(m->name, s);

    v = g80j_get(root, "version");
    if (v) { if (!num_int(v, 0, 2147483647.0, &l)) FAIL("version must be a whole number"); m->version = l; }

    v = g80j_get(root, "exec");
    s = g80j_str(v, NULL);
    if (!s) FAIL("exec missing");
    if (!relpath_valid(s)) FAIL("exec must be a relative path without '..'");
    strcpy(m->exec, s);
    snprintf(path, sizeof path, "%s/%s", dir, m->exec);
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) FAIL("exec %s not found", m->exec);
    if (access(path, X_OK) != 0) FAIL("exec %s is not executable", m->exec);

    v = g80j_get(root, "args");
    if (v) {
        if (g80j_kind(v) != G80J_ARR) FAIL("args must be a list");
        if (g80j_len(v) > M_MAX_ARGS) FAIL("more than 16 args");
        for (i = 0; i < g80j_len(v); i++) {
            s = g80j_str(g80j_at(v, i), NULL);
            if (!s || strlen(s) >= sizeof m->args[0] || !line_valid(s)) FAIL("args must be short strings");
            strcpy(m->args[i], s);
        }
        m->nargs = (int)g80j_len(v);
    }

    v = g80j_get(root, "icon");
    if (v && g80j_kind(v) != G80J_NULL) {
        s = g80j_str(v, NULL);
        if (!s || !relpath_valid(s)) FAIL("icon must be a relative path without '..'");
        strcpy(m->icon, s);   /* a missing file is not an error: the built-in glyph is used */
    }

    v = g80j_get(root, "protocol");
    s = g80j_str(v, NULL);
    if (!v) FAIL("protocol missing");
    if (!s || (strcmp(s, "g80app/1") && strcmp(s, "none"))) FAIL("protocol must be g80app/1 or none");
    m->proto_none = !strcmp(s, "none");

    v = g80j_get(root, "resident");
    if (v) { if (g80j_kind(v) != G80J_BOOL) FAIL("resident must be true or false"); m->resident = g80j_bool(v, 0); }

    v = g80j_get(root, "pinned");
    if (v) { if (g80j_kind(v) != G80J_BOOL) FAIL("pinned must be true or false"); m->pinned = g80j_bool(v, 0); }

    v = g80j_get(root, "bluetooth");
    if (v) {
        s = g80j_str(v, NULL);
        if (g80j_kind(v) != G80J_BOOL && (!s || strcmp(s, "phone"))) FAIL("bluetooth must be true, false or \"phone\"");
        m->bluetooth = s ? 2 : g80j_bool(v, 0);
    }
    v = g80j_get(root, "fullscreen");
    if (v) { if (g80j_kind(v) != G80J_BOOL) FAIL("fullscreen must be true or false"); m->fullscreen = g80j_bool(v, 0); }

    v = g80j_get(root, "close_label");
    if (v) {
        s = g80j_str(v, NULL);
        if (!s || !*s || utf8_chars(s) > 30 || strlen(s) >= sizeof m->close_label || !line_valid(s))
            FAIL("close_label must be 1-30 characters");
        strcpy(m->close_label, s);
    }

    v = g80j_get(root, "menu_item");
    if (v) {
        const char *mid = g80j_gets(v, "id", NULL), *ml = g80j_gets(v, "label", NULL);
        if (g80j_kind(v) != G80J_OBJ || !mid || !id_valid(mid) || strlen(mid) >= sizeof m->menu_ids[0])
            FAIL("menu_item must have an id like an app id");
        if (!ml || !*ml || utf8_chars(ml) > 30 || strlen(ml) >= sizeof m->menu_labels[0] || !line_valid(ml))
            FAIL("menu_item label must be 1-30 characters");
        strcpy(m->menu_ids[0], mid);
        strcpy(m->menu_labels[0], ml);
        m->menu_stay[0] = 0;
        m->menu_n = 1;
    }

    /* "menu_items" (launcher 1.7.0, spec 30 §5.2): array of {"id","label","stay"?}. When present alongside
     * "menu_item" (kept for older launchers), "menu_items" wins. "menu_more" (1.9.0): more of the same, after
     * them; launchers before 1.9.0 take at most 6 in "menu_items" and do not know "menu_more". */
    if (g80j_get(root, "menu_items")) {
        m->menu_n = 0;
        if (menu_list(m, g80j_get(root, "menu_items"), "menu_items", why, whylen) != 0) goto fail;
    }
    if (g80j_get(root, "menu_more") && menu_list(m, g80j_get(root, "menu_more"), "menu_more", why, whylen) != 0)
        goto fail;

    /* "service": {"exec": "bin/<x>"} (launcher 1.6.0, spec 30 §10): a companion process started at boot.
     * Same rules as exec; other members of the object are ignored (as unknown top-level keys are). */
    v = g80j_get(root, "service");
    if (v && g80j_kind(v) != G80J_NULL) {
        const char *se;
        if (g80j_kind(v) != G80J_OBJ) FAIL("service must be an object with exec");
        se = g80j_gets(v, "exec", NULL);
        if (!se) FAIL("service exec missing");
        if (!relpath_valid(se)) FAIL("service exec must be a relative path without '..'");
        snprintf(path, sizeof path, "%s/%s", dir, se);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) FAIL("service exec %s not found", se);
        if (access(path, X_OK) != 0) FAIL("service exec %s is not executable", se);
        strcpy(m->svc_exec, se);
        /* "keys": ["seek"] (launcher 1.13.0, §12); a word we do not know is a later launcher's */
        for (i = 0; i < g80j_len(g80j_get(v, "keys")) && i < 16; i++)
            if (!strcmp(g80j_str(g80j_at(g80j_get(v, "keys"), i), ""), "seek")) m->svc_seek = 1;
    }

    m->min_free_mb = 16;
    v = g80j_get(root, "min_free_mb");
    if (v) {
        double d;
        if (g80j_kind(v) != G80J_NUM) FAIL("min_free_mb must be a number");
        d = g80j_num(v, 16);
        if (d != d) FAIL("min_free_mb must be a number");
        if (d < 0) d = 0;
        if (d > 400) d = 400;
        m->min_free_mb = (int)d;
    }

    m->order = 100;
    v = g80j_get(root, "order");
    if (v) { if (!num_int(v, -1000000, 1000000, &l)) FAIL("order must be a whole number"); m->order = l; }

    v = g80j_get(root, "lang");
    if (v) {
        if (g80j_kind(v) != G80J_ARR || g80j_len(v) > 16) FAIL("lang must be a list of codes");
        for (i = 0; i < g80j_len(v); i++)
            if (lang_valid(g80j_str(g80j_at(v, i), ""))) FAIL("lang must be a list of codes");
    }

    v = g80j_get(root, "env");
    if (v) {
        if (g80j_kind(v) != G80J_OBJ) FAIL("env must be an object");
        if (g80j_len(v) > M_MAX_ENV) FAIL("more than 16 env entries");
        for (i = 0; i < g80j_len(v); i++) {
            const char *k = g80j_key_at(v, i);
            s = g80j_str(g80j_at(v, i), NULL);
            if (!k || !env_name_ok(k)) FAIL("env name %.30s is not allowed", k ? k : "?");
            if (!s || strlen(s) >= sizeof m->env_v[0] || !line_valid(s)) FAIL("env %.30s must be a short string", k);
            strcpy(m->env_k[i], k);
            strcpy(m->env_v[i], s);
        }
        m->nenv = (int)g80j_len(v);
    }

    if (strlen(dir) >= sizeof m->dir) FAIL("path too long");
    strcpy(m->dir, dir);
    g80j_free(root);
    return 0;
fail:
    g80j_free(root);
    memset(m, 0, sizeof *m);
    return -1;
}

void problem_add(problems *p, const char *fmt, ...)
{
    va_list ap;
    if (p->n >= L_MAX_PROBLEMS) return;
    va_start(ap, fmt);
    vsnprintf(p->line[p->n], sizeof p->line[0], fmt, ap);
    va_end(ap);
    p->n++;
}

static const char *g_prefix = "";
static void add_problem(problems *p, const char *folder, const char *why)
{
    problem_add(p, "%s%.32s: %s", g_prefix, folder, why);
}

static char const (*g_sort_order)[33];
static int g_sort_order_n;

static int ascii_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c; }

static int ascii_casecmp(const char *a, const char *b)
{
    while (*a && *b) {
        int ca = ascii_lower((unsigned char)*a), cb = ascii_lower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    if (*a == *b) return 0;
    return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
}

static int order_pos(const char *id)
{
    int i;
    for (i = 0; i < g_sort_order_n; i++)
        if (!strcmp(g_sort_order[i], id)) return i;
    return g_sort_order_n;
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static int cmp_manifest(const void *a, const void *b)
{
    const manifest *x = a, *y = b;
    int px, py, c;
    if (x->pinned != y->pinned) return x->pinned ? -1 : 1;
    px = order_pos(x->id);
    py = order_pos(y->id);
    if (px != py) return px < py ? -1 : 1;
    c = ascii_casecmp(x->name, y->name);
    if (c) return c;
    c = strcmp(x->name, y->name);
    return c ? c : strcmp(x->id, y->id);
}

/* read_small: whole regular file <= MAX_FILE into a malloc'd NUL-terminated buffer, or NULL. */
static char *read_small(const char *path, size_t *len, int *too_big)
{
    struct stat st;
    char *buf;
    size_t got = 0;
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    *too_big = 0;
    if (fd < 0) return NULL;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return NULL; }
    if (st.st_size > MAX_FILE) { close(fd); *too_big = 1; return NULL; }
    buf = malloc((size_t)st.st_size + 1);
    if (!buf) { close(fd); return NULL; }
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + got, (size_t)st.st_size - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = 0;
    *len = got;
    return buf;
}

int manifest_scan(const char *apps_dir, const char *root, const char *prefix, manifest *out, int max,
                  problems *p)
{
    DIR *d = opendir(apps_dir);
    struct dirent *de;
    char *names[MAX_FOLDERS + 1];
    int nn = 0, i, n = 0, extra = 0;

    g_prefix = prefix ? prefix : "";
    if (!d) return 0;   /* no apps folder = no apps (not a problem) */
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (nn == MAX_FOLDERS) { extra++; continue; }
        names[nn] = strdup(de->d_name);
        if (names[nn]) nn++;
    }
    closedir(d);
    qsort(names, (size_t)nn, sizeof names[0], cmp_str);
    for (i = 0; i < nn; i++) {
        char dir[1024], path[1100], why[96];
        struct stat st;
        size_t len = 0;
        int big = 0;
        char *text;
        snprintf(dir, sizeof dir, "%s/%s", apps_dir, names[i]);
        if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;   /* stray files are ignored */
        if (!id_valid(names[i])) { add_problem(p, names[i], "folder name is not a valid id"); continue; }
        snprintf(path, sizeof path, "%s/app.json", dir);
        text = read_small(path, &len, &big);
        if (!text) { add_problem(p, names[i], big ? "app.json is larger than 64 KB" : "no app.json"); continue; }
        if (n >= max) { add_problem(p, names[i], "too many apps"); free(text); continue; }
        if (manifest_parse(dir, names[i], text, len, &out[n], why, sizeof why) == 0) {
            snprintf(out[n].root, sizeof out[n].root, "%s", root ? root : "");
            n++;
        }
        else add_problem(p, names[i], why);
        free(text);
    }
    for (i = 0; i < nn; i++) free(names[i]);
    if (extra) {
        char why[64];
        snprintf(why, sizeof why, "%d more folders ignored (limit 64)", extra);
        add_problem(p, "apps", why);
    }
    return n;
}

void manifest_sort(manifest *m, int n, char const (*order_ids)[33], int order_n)
{
    g_sort_order = order_ids;
    g_sort_order_n = order_ids && order_n > 0 ? order_n : 0;
    if (n > 1) qsort(m, (size_t)n, sizeof m[0], cmp_manifest);
    g_sort_order = NULL;
    g_sort_order_n = 0;
}

int manifest_load_order(const char *apps_dir, char ids[][33], int max)
{
    char path[1024], err[96];
    char *text;
    g80j *root;
    const g80j *arr;
    size_t len = 0, i, alen;
    int big = 0, n = 0, pn;

    if (!apps_dir || !*apps_dir || max <= 0) return -1;
    pn = snprintf(path, sizeof path, "%s/.order.json", apps_dir);
    if (pn < 0 || (size_t)pn >= sizeof path) return -1;
    text = read_small(path, &len, &big);
    if (!text) return -1;
    root = g80j_parse(text, len, err, sizeof err);
    free(text);
    if (!root || g80j_kind(root) != G80J_OBJ) { g80j_free(root); return -1; }
    arr = g80j_get(root, "order");
    if (!arr || g80j_kind(arr) != G80J_ARR) { g80j_free(root); return -1; }
    alen = g80j_len(arr);
    for (i = 0; i < alen && n < max; i++) {
        const char *s = g80j_str(g80j_at(arr, i), NULL);
        int j, dup = 0;
        if (!s || !id_valid(s)) continue;
        for (j = 0; j < n; j++) if (!strcmp(ids[j], s)) { dup = 1; break; }
        if (dup) continue;
        snprintf(ids[n], 33, "%s", s);
        n++;
    }
    g80j_free(root);
    return n;
}

typedef struct { char *b; size_t n, cap; } msbuf;

static int sb_grow(msbuf *sb, size_t need)
{
    size_t cap;
    char *nb;
    if (sb->n + need + 1 <= sb->cap) return 0;
    cap = sb->cap ? sb->cap : 256;
    while (cap < sb->n + need + 1) {
        if (cap > (size_t)MAX_FILE) return -1;
        cap *= 2;
    }
    nb = realloc(sb->b, cap);
    if (!nb) return -1;
    sb->b = nb;
    sb->cap = cap;
    if (sb->n == 0) sb->b[0] = 0;
    return 0;
}

static int sb_put(msbuf *sb, const char *d, size_t len)
{
    if (sb_grow(sb, len) != 0) return -1;
    memcpy(sb->b + sb->n, d, len);
    sb->n += len;
    sb->b[sb->n] = 0;
    return 0;
}

static int sb_quote(msbuf *sb, const char *s)
{
    size_t need = g80j_quote(NULL, 0, s);
    if (sb_grow(sb, need) != 0) return -1;
    g80j_quote(sb->b + sb->n, sb->cap - sb->n, s);
    sb->n += need;
    return 0;
}

static int sb_json(msbuf *sb, const g80j *v)
{
    size_t i, n;
    switch (g80j_kind(v)) {
    case G80J_NULL: return sb_put(sb, "null", 4);
    case G80J_BOOL: return g80j_bool(v, 0) ? sb_put(sb, "true", 4) : sb_put(sb, "false", 5);
    case G80J_NUM: {
        double d = g80j_num(v, 0);
        char num[64];
        int len;
        if (!isfinite(d)) return -1;
        if (d == 0.0) d = 0.0;
        if (floor(d) == d && d >= -9007199254740992.0 && d <= 9007199254740992.0)
            len = snprintf(num, sizeof num, "%.0f", d);
        else
            len = snprintf(num, sizeof num, "%.17g", d);
        if (len < 0 || (size_t)len >= sizeof num) return -1;
        return sb_put(sb, num, (size_t)len);
    }
    case G80J_STR: return sb_quote(sb, g80j_str(v, ""));
    case G80J_ARR:
        if (sb_put(sb, "[", 1) != 0) return -1;
        n = g80j_len(v);
        for (i = 0; i < n; i++) {
            if (i > 0 && sb_put(sb, ",", 1) != 0) return -1;
            if (sb_json(sb, g80j_at(v, i)) != 0) return -1;
        }
        return sb_put(sb, "]", 1);
    case G80J_OBJ:
        if (sb_put(sb, "{", 1) != 0) return -1;
        n = g80j_len(v);
        for (i = 0; i < n; i++) {
            const char *k = g80j_key_at(v, i);
            if (i > 0 && sb_put(sb, ",", 1) != 0) return -1;
            if (sb_quote(sb, k ? k : "") != 0) return -1;
            if (sb_put(sb, ":", 1) != 0) return -1;
            if (sb_json(sb, g80j_at(v, i)) != 0) return -1;
        }
        return sb_put(sb, "}", 1);
    }
    return -1;
}

int manifest_save_order(const char *apps_dir, char const (*ids)[33], int n, char *why, size_t whylen)
{
    char path[1024];
    msbuf sb;
    int i, pn;

    pn = snprintf(path, sizeof path, "%s/.order.json", apps_dir);
    if (pn < 0 || (size_t)pn >= sizeof path) {
        snprintf(why, whylen, "path too long");
        return -1;
    }
    if (n <= 0) {
        if (unlink(path) != 0 && errno != ENOENT) {
            snprintf(why, whylen, "could not remove .order.json");
            return -1;
        }
        return 0;
    }
    memset(&sb, 0, sizeof sb);
    if (sb_put(&sb, "{\"order\":[", 10) != 0) goto oom;
    for (i = 0; i < n; i++) {
        if (i > 0 && sb_put(&sb, ",", 1) != 0) goto oom;
        if (sb_quote(&sb, ids[i]) != 0) goto oom;
    }
    if (sb_put(&sb, "]}\n", 3) != 0) goto oom;
    if (sb.n > MAX_FILE) {
        snprintf(why, whylen, ".order.json is larger than 64 KB");
        free(sb.b);
        return -1;
    }
    if (g80_write_atomic(path, sb.b, sb.n) != 0) {
        snprintf(why, whylen, "could not write .order.json");
        free(sb.b);
        return -1;
    }
    free(sb.b);
    return 0;
oom:
    snprintf(why, whylen, "out of memory");
    free(sb.b);
    return -1;
}

int manifest_set_pinned(const char *dir, int pinned, char *why, size_t whylen)
{
    char path[1024], err[96];
    char *text = NULL;
    g80j *root = NULL;
    msbuf sb;
    size_t len = 0, i, n;
    int big = 0, first = 1, pn;

    memset(&sb, 0, sizeof sb);
    pn = snprintf(path, sizeof path, "%s/app.json", dir);
    if (pn < 0 || (size_t)pn >= sizeof path) {
        snprintf(why, whylen, "path too long");
        return -1;
    }
    text = read_small(path, &len, &big);
    if (!text) {
        snprintf(why, whylen, "%s", big ? "app.json is larger than 64 KB" : "cannot read app.json");
        return -1;
    }
    root = g80j_parse(text, len, err, sizeof err);
    free(text);
    if (!root) {
        snprintf(why, whylen, "app.json is not valid JSON (%s)", err);
        return -1;
    }
    if (g80j_kind(root) != G80J_OBJ) {
        snprintf(why, whylen, "app.json is not an object");
        g80j_free(root);
        return -1;
    }
    if (sb_put(&sb, "{", 1) != 0) goto oom;
    n = g80j_len(root);
    for (i = 0; i < n; i++) {
        const char *k = g80j_key_at(root, i);
        if (!k || !strcmp(k, "pinned")) continue;
        if (!first && sb_put(&sb, ",", 1) != 0) goto oom;
        first = 0;
        if (sb_quote(&sb, k) != 0 || sb_put(&sb, ":", 1) != 0 || sb_json(&sb, g80j_at(root, i)) != 0) goto oom;
    }
    if (!first && sb_put(&sb, ",", 1) != 0) goto oom;
    if (sb_put(&sb, "\"pinned\":", 9) != 0 ||
        sb_put(&sb, pinned ? "true" : "false", pinned ? 4 : 5) != 0 ||
        sb_put(&sb, "}\n", 2) != 0) goto oom;
    if (sb.n > MAX_FILE) {
        snprintf(why, whylen, "app.json is larger than 64 KB");
        free(sb.b);
        g80j_free(root);
        return -1;
    }
    g80j_free(root);
    if (g80_write_atomic(path, sb.b, sb.n) != 0) {
        snprintf(why, whylen, "could not write app.json");
        free(sb.b);
        return -1;
    }
    free(sb.b);
    return 0;
oom:
    snprintf(why, whylen, "out of memory");
    free(sb.b);
    g80j_free(root);
    return -1;
}
