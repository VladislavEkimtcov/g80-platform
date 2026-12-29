/* t_unit.c — host unit tests for g80_json, g80_keys, g80_log, g80_file and g80_text_box (spec 20 §9).
 * Usage: t_unit <scratch dir>. Exit 0 = all pass. */
#include "g80app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static g80j *P(const char *s) { return g80j_parse(s, strlen(s), NULL, 0); }

/* expect a parse error whose message starts with "offset <off>:" */
static void bad(const char *s, size_t len, long off)
{
    char err[128];
    g80j *v = g80j_parse(s, len, err, sizeof err);
    CHECK(v == NULL);
    g80j_free(v);
    if (off >= 0) {
        char want[32];
        snprintf(want, sizeof want, "offset %ld:", off);
        if (strncmp(err, want, strlen(want)) != 0) { fails++; fprintf(stderr, "FAIL bad(%.40s): err '%s', want '%s'\n", s, err, want); }
        checks++;
    }
}

static void test_json(void)
{
    g80j *v = P("{\"a\": [1, 2.5, -3e2, 0.5E-1, true, false, null, \"x\"], \"o\": {\"k\": {}}, \"e\": [], \"a\": 7}");
    CHECK(v && g80j_kind(v) == G80J_OBJ && g80j_len(v) == 4);
    const g80j *arr = g80j_at(v, 0);
    CHECK(g80j_kind(arr) == G80J_ARR && g80j_len(arr) == 8);
    CHECK(g80j_num(g80j_at(arr, 0), 0) == 1);
    CHECK(g80j_num(g80j_at(arr, 1), 0) == 2.5);
    CHECK(g80j_num(g80j_at(arr, 2), 0) == -300);
    CHECK(g80j_num(g80j_at(arr, 3), 0) == 0.05);
    CHECK(g80j_bool(g80j_at(arr, 4), 0) == 1 && g80j_bool(g80j_at(arr, 5), 1) == 0);
    CHECK(g80j_kind(g80j_at(arr, 6)) == G80J_NULL);
    CHECK(strcmp(g80j_str(g80j_at(arr, 7), ""), "x") == 0);
    CHECK(g80j_at(arr, 8) == NULL);
    CHECK(g80j_getn(v, "a", 0) == 7);                  /* duplicate key: last wins */
    CHECK(g80j_kind(g80j_get(g80j_get(v, "o"), "k")) == G80J_OBJ && g80j_len(g80j_get(g80j_get(v, "o"), "k")) == 0);
    CHECK(g80j_kind(g80j_get(v, "e")) == G80J_ARR && g80j_len(g80j_get(v, "e")) == 0);
    CHECK(strcmp(g80j_key_at(v, 1), "o") == 0 && g80j_key_at(v, 9) == NULL);
    /* accessors on wrong types */
    CHECK(g80j_get(arr, "a") == NULL && g80j_at(g80j_get(v, "a"), 0) == NULL);
    CHECK(strcmp(g80j_gets(v, "a", "def"), "def") == 0 && g80j_getb(v, "a", 5) == 5 && g80j_getn(v, "zz", -1) == -1);
    CHECK(g80j_len(g80j_get(v, "a")) == 0 && g80j_kind(NULL) == G80J_NULL && g80j_key_at(arr, 0) == NULL);
    g80j_free(v);

    v = P("\"q\\\"\\\\\\/\\b\\f\\n\\r\\t \\u00e9 \\u0416 \\ud83d\\ude00 \xd0\x96\"");
    CHECK(v && strcmp(g80j_str(v, ""), "q\"\\/\b\f\n\r\t \xc3\xa9 \xd0\x96 \xf0\x9f\x98\x80 \xd0\x96") == 0);
    g80j_free(v);
    v = P("  [ ]  ");
    CHECK(v && g80j_len(v) == 0);
    g80j_free(v);
    v = P("-0");
    CHECK(v && g80j_num(v, 1) == 0);
    g80j_free(v);

    /* depth 32 ok, 33 fails at the 33rd '[' (offset 32) */
    char deep[80];
    for (int n = 32; n <= 33; n++) {
        memset(deep, '[', (size_t)n);
        memset(deep + n, ']', (size_t)n);
        deep[2 * n] = 0;
        v = P(deep);
        if (n == 32) CHECK(v != NULL); else CHECK(v == NULL);
        g80j_free(v);
    }
    bad(deep, strlen(deep), 32);
    bad("[1,2,]", 6, 5);
    bad("{\"a\":1,}", 8, 7);
    bad("\"a\\x\"", 5, 3);
    bad("[1, 2", 5, 5);
    bad("{\"a\": tru", 9, 6);
    bad("\"abc", 4, 4);
    bad("01", 2, 1);
    bad("1.", 2, 2);
    bad("1e+", 3, 3);
    bad("[1] x", 5, 4);
    bad("", 0, 0);
    bad("\"\\ud800\"", 8, -1);
    bad("\"\xff\"", 3, 1);
    bad("\"a\nb\"", 5, 2);
    bad("{1:2}", 5, 1);
    bad("\"\\u0000\"", 8, -1);
    char *big = malloc(1024 * 1024 + 2);
    memset(big, ' ', 1024 * 1024 + 1);
    big[0] = '1';
    bad(big, 1024 * 1024 + 1, 0);
    free(big);

    /* quote */
    char buf[64] = "";
    size_t n = g80j_quote(buf, sizeof buf, "a\"b\\c\n\x01\xd0\x96");
    CHECK(strcmp(buf, "\"a\\\"b\\\\c\\n\\u0001\xd0\x96\"") == 0 && n == strlen(buf));
    size_t at = strlen(buf);
    at += g80j_quote(buf + at, sizeof buf - at, "x");
    CHECK(strcmp(buf, "\"a\\\"b\\\\c\\n\\u0001\xd0\x96\"\"x\"") == 0 && at == strlen(buf));
    char small[4] = "";
    n = g80j_quote(small, sizeof small, "abcdef");
    CHECK(n == 8 && strlen(small) == 3);
    v = P(buf + 0);   /* two literals back to back: invalid */
    CHECK(v == NULL);
}

static void test_keys(void)
{
    for (int k = 1; k < G80_KEY_COUNT; k++) {
        const char *nm = g80_key_name((g80_key)k);
        CHECK(nm && strcmp(nm, "none") != 0);
        CHECK(g80_key_from_name(nm) == (g80_key)k);
    }
    CHECK(g80_key_from_name("bogus") == G80_KEY_NONE && g80_key_from_name(NULL) == G80_KEY_NONE);
    CHECK(strcmp(g80_key_name(G80_KEY_COUNT), "none") == 0);
    CHECK(g80_key_from_name("seek+") == G80_KEY_SEEK_NEXT && g80_key_from_name("tunepush") == G80_KEY_TUNE_PUSH);
}

static long fsize(const char *p) { struct stat st; return stat(p, &st) == 0 ? (long)st.st_size : -1; }

static void test_log(const char *dir)
{
    char d[512], p0[600], p1[600], p2[600];
    snprintf(d, sizeof d, "%s/logs/deeper", dir);
    snprintf(p0, sizeof p0, "%s/t.log", d);
    snprintf(p1, sizeof p1, "%s/t.log.1", d);
    snprintf(p2, sizeof p2, "%s/t.log.2", d);
    g80_log_open(d, "t", 1000);
    for (int i = 0; i < 70; i++) g80_log("line %03d %s", i, "0123456789012345678901234567890123456789");
    g80_log_close();
    CHECK(fsize(p0) > 0 && fsize(p0) < 1100);
    CHECK(fsize(p1) >= 1000 && fsize(p1) < 1100);
    CHECK(fsize(p2) == -1);
    char *t = g80_read_file(p0, 4096, NULL);
    CHECK(t && strstr(t, "line 069") && t[strlen(t) - 1] == '\n');
    free(t);
    /* a very long line is cut at 1024 bytes including the newline */
    char longs[3000];
    memset(longs, 'x', sizeof longs - 1);
    longs[sizeof longs - 1] = 0;
    char d2[600], q[700];
    snprintf(d2, sizeof d2, "%s/logs2", dir);
    snprintf(q, sizeof q, "%s/l.log", d2);
    g80_log_open(d2, "l", 0);
    g80_log("%s", longs);
    g80_log_close();
    CHECK(fsize(q) == 1024);
    /* unwritable dir: no crash */
    g80_log_open("/nonexistent_dir_g80/x/y", "t", 100);
    g80_log("into the void");
    g80_log_close();
    g80_log("never opened: dropped");
}

static void test_file(const char *dir)
{
    char p[600];
    snprintf(p, sizeof p, "%s/atomic.txt", dir);
    CHECK(g80_write_atomic(p, "hello", 5) == 0);
    CHECK(g80_write_atomic(p, "hello world", 11) == 0);
    size_t len = 0;
    char *t = g80_read_file(p, 100, &len);
    CHECK(t && len == 11 && strcmp(t, "hello world") == 0);
    free(t);
    CHECK(g80_read_file(p, 10, &len) == NULL);
    CHECK(g80_read_file(dir, 1000, &len) == NULL);
    CHECK(g80_write_atomic("/nonexistent_dir_g80/f", "x", 1) == -1);
    char tmp[620];
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    CHECK(access(tmp, F_OK) != 0);
}

static void test_text(const char *dir)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 627);
    cairo_t *cr = cairo_create(s);
    g80_fill_background(cr, 1280, 627);
    const char *de = "Donaudampfschifffahrtsgesellschaftskapitänsmützenabzeichen sind außerordentlich "
                     "selten und werden nur bei besonderen Gelegenheiten überreicht, sagt der Kapitän.";
    const char *ru = "Съешь же ещё этих мягких французских булок, да выпей чаю. Широкая электрификация "
                     "южных губерний даст мощный толчок подъёму сельского хозяйства.";
    double sz = g80_text_box(cr, G80_FONT_REGULAR, 40, 20, 40, 40, 600, 200, G80_ALIGN_LEFT, G80_COL_TEXT, de);
    CHECK(sz <= 40 && sz >= 20);
    sz = g80_text_box(cr, G80_FONT_BOLD, 44, 24, 40, 300, 500, 120, G80_ALIGN_CENTER, G80_COL_TEXT, ru);
    CHECK(sz <= 44 && sz >= 24);
    /* too much text for the box: min size + ellipsis, no crash */
    sz = g80_text_box(cr, G80_FONT_REGULAR, 30, 26, 700, 40, 200, 60, G80_ALIGN_RIGHT, G80_COL_TEXT, ru);
    CHECK(sz == 26);
    /* short text keeps its size; one unbreakable long word in a narrow box */
    sz = g80_text_box(cr, G80_FONT_REGULAR, 30, 20, 700, 200, 400, 100, G80_ALIGN_LEFT, G80_COL_TEXT, "OK");
    CHECK(sz == 30);
    sz = g80_text_box(cr, G80_FONT_REGULAR, 30, 30, 700, 320, 50, 300, G80_ALIGN_LEFT, G80_COL_TEXT,
                      "Donaudampfschifffahrtsgesellschaft");
    CHECK(sz == 30);
    g80_text_box(cr, G80_FONT_REGULAR, 30, 20, 0, 0, 0, 0, G80_ALIGN_LEFT, G80_COL_TEXT, de);   /* empty box */
    g80_text_box(cr, G80_FONT_REGULAR, 30, 20, 700, 500, 400, 100, G80_ALIGN_LEFT, G80_COL_TEXT, "a\n\nb\n");
    CHECK(g80_text_width(cr, G80_FONT_REGULAR, 30, "Hello") > 30);
    CHECK(g80_text_width(cr, G80_FONT_BOLD, 30, "") == 0);
    g80_button b = { 100, 500, 300, 100, "Pressed button with a long label", 1, 1, 0, 0 };
    g80_button_draw(cr, &b, 34);
    CHECK(g80_button_hit(&b, 150, 550) && !g80_button_hit(&b, 50, 550));
    b.disabled = 1;
    CHECK(!g80_button_hit(&b, 150, 550));
    g80_toast_paint(cr, 1280, 627, "A toast message", 0.5);
    CHECK(g80_png_load("/nonexistent.png") == NULL);
    char p[600];
    snprintf(p, sizeof p, "%s/text.png", dir);
    CHECK(cairo_surface_write_to_png(s, p) == CAIRO_STATUS_SUCCESS);
    cairo_surface_t *back = g80_png_load(p);
    CHECK(back && cairo_image_surface_get_width(back) == 1280);
    if (back) cairo_surface_destroy(back);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
}

static void test_side(const char *dir)
{
    const double h = 627;       /* 8 rows */
    g80_side_row rows[11];
    g80_side s;
    char p[600];
    int i;
    cairo_surface_t *im = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 720);
    cairo_t *cr = cairo_create(im);
    memset(rows, 0, sizeof rows);
    for (i = 0; i < 11; i++) rows[i].label = "A label that is much longer than its row, whatever the size";
    rows[1].kind = rows[2].kind = G80_SIDE_CHECK; rows[1].on = 1;
    rows[3].label = "Language"; rows[3].value = "English";
    s.style = NULL;
    g80_side_open(&s, 3);
    CHECK(s.n == 3 && s.sel == 0 && s.top == 0 && s.pressed == -1);
    g80_side_move(&s, h, -1); CHECK(s.sel == 0);
    g80_side_move(&s, h, 9); CHECK(s.sel == 2 && s.top == 0);
    CHECK(g80_side_hit(&s, 93, h, 1279, 93) == 0 && g80_side_hit(&s, 93, h, 680, 93 + 78) == 1);
    CHECK(g80_side_hit(&s, 93, h, 679, 100) == G80_SIDE_BESIDE && g80_side_hit(&s, 93, h, 900, 92) == G80_SIDE_BESIDE);
    CHECK(g80_side_hit(&s, 93, h, 900, 93 + 3 * 78) == G80_SIDE_EMPTY);
    CHECK(g80_side_drag(&s, 0, h, G80_PTR_DOWN, 900, 10) == 1 && s.pressed == 0);
    CHECK(g80_side_drag(&s, 0, h, G80_PTR_MOVE, 900, 200) == 1 && s.pressed == 2 && !s.dragged);    /* nothing to scroll */
    CHECK(g80_side_drag(&s, 0, h, G80_PTR_UP, 900, 200) == 1 && s.pressed == -1);
    g80_side_open(&s, 11);
    g80_side_move(&s, h, 8); CHECK(s.sel == 8 && s.top == 1);
    g80_side_move(&s, h, 9); CHECK(s.sel == 10 && s.top == 3);
    CHECK(g80_side_hit(&s, 0, h, 900, 5) == 3 && g80_side_hit(&s, 0, h, 900, 625) == G80_SIDE_EMPTY);
    g80_side_move(&s, h, -8); CHECK(s.sel == 2 && s.top == 2);
    g80_side_drag(&s, 0, h, G80_PTR_DOWN, 900, 300);
    g80_side_drag(&s, 0, h, G80_PTR_MOVE, 900, 315); CHECK(!s.dragged && s.top == 2);
    g80_side_drag(&s, 0, h, G80_PTR_MOVE, 900, 460); CHECK(s.dragged && s.top == 0 && s.sel == 2 && s.pressed == -1);
    g80_side_drag(&s, 0, h, G80_PTR_MOVE, 900, -400); CHECK(s.top == 3 && s.sel == 3);
    g80_side_drag(&s, 0, h, G80_PTR_UP, 900, -400); CHECK(s.dragged);                  /* on_tap still sees it */
    g80_side_drag(&s, 0, h, G80_PTR_DOWN, 900, 10); CHECK(!s.dragged && s.pressed == 3);
    g80_side_drag(&s, 0, h, G80_PTR_UP, 900, 10);
    g80_side_open(&s, 11);
    g80_side_draw(cr, &s, rows, 93, h);
    CHECK(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
    snprintf(p, sizeof p, "%s/side.png", dir);
    CHECK(cairo_surface_write_to_png(im, p) == CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    cairo_surface_destroy(im);
}

static void touch(const char *dir, const char *name)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w");
    if (f) fclose(f);
}

static int found(const char *dir, const char *want, const char *tail)
{
    char *p = g80_find_file(dir, want);
    size_t a = p ? strlen(p) : 0, b = tail ? strlen(tail) : 0;
    int ok = tail ? p && a > b && !strcmp(p + a - b, tail) : !p;
    if (!ok) fprintf(stderr, "find_file(%s): %s\n", want, p ? p : "NULL");
    free(p);
    return ok;
}

static void test_names(const char *scratch)
{
    /* what the unit's readdir says (an accent = one Latin-1 byte, Korean = two bytes each, '?' = not in its set) against the name in a list */
    CHECK(g80_name_matches("07 V\xc3\xadkingur \xc3\x93lafsson.ac3", "07 V?kingur ?lafsson.ac3"));
    CHECK(g80_name_matches("07 Vi\xcc\x81kingur O\xcc\x81lafsson.ac3", "07 V?kingur ?lafsson.ac3"));      /* letter and accent apart */
    CHECK(g80_name_matches("07 V\xc3\xadkingur.ac3", "07 Vi?kingur.ac3"));                                 /* the other way round */
    CHECK(g80_name_matches("07 V\xc3\xadkingur \xc3\x93lafsson.ac3", "07 V\xedkingur \xd3lafsson.ac3"));        /* the unit's own way: one Latin-1 byte */
    CHECK(g80_name_matches("V?kingur", "V?kingur"));
    CHECK(g80_name_matches("\xec\x95\x84\xeb\xa6\xac 1.ac3", "\xbe\xc6\xb8\xae 1.ac3"));
    CHECK(g80_name_matches("plain.ac3", "plain.ac3"));
    CHECK(!g80_name_matches("07 V\xc3\xadkingur.ac3", "08 V?kingur.ac3"));
    CHECK(!g80_name_matches("07 V\xc3\xadkingur.ac3", "07 Vikingur.ac3"));
    CHECK(!g80_name_matches("07 V\xc3\xadkingur.ac3", "07 V?king.ac3"));
    CHECK(!g80_name_matches("\xc3\x81", "") && !g80_name_matches("", "?") && !g80_name_matches("a", "ab"));
    char d[900];
    snprintf(d, sizeof d, "%s/names", scratch);
    mkdir(d, 0755);
    touch(d, "01 plain.ac3"); touch(d, "07 V?kingur.ac3"); touch(d, "Bj?rk"); touch(d, "Bj??rk"); touch(d, "x?.ac3");
    CHECK(found(d, "01 plain.ac3", "/01 plain.ac3"));
    CHECK(found(d, "07 V\xc3\xadkingur.ac3", "/07 V?kingur.ac3"));
    CHECK(found(d, "Bj\xc3\xb6rk", NULL));                      /* two fit: neither */
    CHECK(found(d, "02 none.ac3", NULL));
    CHECK(found(d, "../names/01 plain.ac3", NULL));
    CHECK(found("/nowhere", "V\xc3\xad", NULL));
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: t_unit <scratch dir>\n"); return 2; }
    test_json();
    test_keys();
    test_log(argv[1]);
    test_file(argv[1]);
    test_text(argv[1]);
    test_side(argv[1]);
    test_names(argv[1]);
    printf("t_unit: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
