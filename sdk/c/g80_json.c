/* g80_json.c — small JSON reader (see g80_json.h). Strict RFC 8259 grammar, UTF-8 validated,
 * depth <= 32, input <= 1 MB. Values form a tree; arrays/objects own contiguous child arrays.
 * Duplicate object keys: g80j_get returns the LAST one (as Python's json module does).
 * Limitation: "\u0000" is rejected (strings are NUL-terminated C strings). */
#include "g80_json.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G80J_MAX_DEPTH 32
#define G80J_MAX_INPUT (1024u * 1024u)

struct g80j {
    g80j_type type;
    int b;
    double num;
    char *str;          /* G80J_STR: NUL-terminated UTF-8 */
    size_t n;           /* children (array/object) */
    struct g80j *items; /* n values */
    char **keys;        /* object: n keys */
};

typedef struct {
    const char *s;
    size_t len, pos;
    int depth;
    char *err;
    size_t errlen;
    int failed;
} parser;

/* Record the first error with its byte offset. */
static void fail(parser *p, const char *msg)
{
    if (p->failed) return;
    p->failed = 1;
    if (p->err && p->errlen) snprintf(p->err, p->errlen, "offset %zu: %s", p->pos, msg);
}

static void skip_ws(parser *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

/* Free the contents of v (not v itself). */
static void free_inner(g80j *v)
{
    if (!v) return;
    if (v->type == G80J_STR) free(v->str);
    if (v->type == G80J_ARR || v->type == G80J_OBJ) {
        for (size_t i = 0; i < v->n; i++) {
            free_inner(&v->items[i]);
            if (v->keys) free(v->keys[i]);
        }
        free(v->items);
        free(v->keys);
    }
    memset(v, 0, sizeof *v);
}

/* Growable byte buffer for strings. */
typedef struct { char *b; size_t n, cap; } sbuf;
static int sb_put(sbuf *sb, const char *d, size_t n)
{
    if (sb->n + n + 1 > sb->cap) {
        size_t c = sb->cap ? sb->cap : 32;
        while (c < sb->n + n + 1) c *= 2;
        char *nb = realloc(sb->b, c);
        if (!nb) return -1;
        sb->b = nb;
        sb->cap = c;
    }
    memcpy(sb->b + sb->n, d, n);
    sb->n += n;
    sb->b[sb->n] = 0;
    return 0;
}

static int hex4(const char *s, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static size_t utf8_enc(unsigned cp, char *o)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

/* Length of a valid UTF-8 sequence at s (max avail bytes), 0 if invalid. */
static size_t utf8_valid(const unsigned char *s, size_t avail)
{
    unsigned c = s[0];
    size_t n;
    unsigned cp;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) { n = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 4; cp = c & 0x07; }
    else return 0;
    if (avail < n) return 0;
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return 0;
    if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
    return n;
}

/* Parse a string literal at p->pos (which is at '"'); returns malloc'd text or NULL. */
static char *parse_string(parser *p)
{
    sbuf sb = {0};
    p->pos++;   /* opening quote */
    if (sb_put(&sb, "", 0) < 0) { fail(p, "out of memory"); return NULL; }
    for (;;) {
        if (p->pos >= p->len) { fail(p, "unterminated string"); goto bad; }
        unsigned char c = (unsigned char)p->s[p->pos];
        if (c == '"') { p->pos++; return sb.b; }
        if (c < 0x20) { fail(p, "control character in string"); goto bad; }
        if (c == '\\') {
            if (p->pos + 1 >= p->len) { fail(p, "unterminated escape"); goto bad; }
            char e = p->s[p->pos + 1];
            const char *r = NULL;
            switch (e) {
            case '"': r = "\""; break;
            case '\\': r = "\\"; break;
            case '/': r = "/"; break;
            case 'b': r = "\b"; break;
            case 'f': r = "\f"; break;
            case 'n': r = "\n"; break;
            case 'r': r = "\r"; break;
            case 't': r = "\t"; break;
            case 'u': break;
            default: p->pos++; fail(p, "bad escape"); goto bad;
            }
            if (r) {
                if (sb_put(&sb, r, 1) < 0) { fail(p, "out of memory"); goto bad; }
                p->pos += 2;
                continue;
            }
            unsigned cp, lo;
            if (p->pos + 6 > p->len || hex4(p->s + p->pos + 2, &cp) < 0) { fail(p, "bad \\u escape"); goto bad; }
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                if (p->pos + 12 > p->len || p->s[p->pos + 6] != '\\' || p->s[p->pos + 7] != 'u' ||
                    hex4(p->s + p->pos + 8, &lo) < 0 || lo < 0xDC00 || lo > 0xDFFF) {
                    fail(p, "unpaired surrogate"); goto bad;
                }
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                p->pos += 6;
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                fail(p, "unpaired surrogate"); goto bad;
            } else if (cp == 0) {
                fail(p, "\\u0000 not supported"); goto bad;
            }
            char o[4];
            size_t on = utf8_enc(cp, o);
            if (sb_put(&sb, o, on) < 0) { fail(p, "out of memory"); goto bad; }
            p->pos += 6;
            continue;
        }
        size_t n = utf8_valid((const unsigned char *)p->s + p->pos, p->len - p->pos);
        if (!n) { fail(p, "invalid UTF-8"); goto bad; }
        if (sb_put(&sb, p->s + p->pos, n) < 0) { fail(p, "out of memory"); goto bad; }
        p->pos += n;
    }
bad:
    free(sb.b);
    return NULL;
}

/* Parse a number per the JSON grammar into v. */
static int parse_number(parser *p, g80j *v)
{
    size_t st = p->pos, i = p->pos;
    const char *s = p->s;
    if (i < p->len && s[i] == '-') i++;
    if (i >= p->len) { p->pos = i; fail(p, "bad number"); return -1; }
    if (s[i] == '0') i++;
    else if (s[i] >= '1' && s[i] <= '9') { while (i < p->len && s[i] >= '0' && s[i] <= '9') i++; }
    else { p->pos = i; fail(p, "bad number"); return -1; }
    if (i < p->len && s[i] == '.') {
        i++;
        if (i >= p->len || s[i] < '0' || s[i] > '9') { p->pos = i; fail(p, "bad fraction"); return -1; }
        while (i < p->len && s[i] >= '0' && s[i] <= '9') i++;
    }
    if (i < p->len && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < p->len && (s[i] == '+' || s[i] == '-')) i++;
        if (i >= p->len || s[i] < '0' || s[i] > '9') { p->pos = i; fail(p, "bad exponent"); return -1; }
        while (i < p->len && s[i] >= '0' && s[i] <= '9') i++;
    }
    char tmp[64];
    size_t n = i - st;
    char *heap = NULL, *b = tmp;
    if (n >= sizeof tmp) { heap = malloc(n + 1); if (!heap) { fail(p, "out of memory"); return -1; } b = heap; }
    memcpy(b, s + st, n);
    b[n] = 0;
    errno = 0;
    v->type = G80J_NUM;
    v->num = strtod(b, NULL);   /* overflow gives +-HUGE_VAL, underflow 0: accepted */
    free(heap);
    p->pos = i;
    return 0;
}

static int parse_value(parser *p, g80j *v);

/* Append a parsed child (moved) to a container. */
static int push_child(parser *p, g80j *c, size_t *cap, g80j *child, char *key)
{
    if (c->n == *cap) {
        size_t nc = *cap ? *cap * 2 : 4;
        g80j *ni = realloc(c->items, nc * sizeof *ni);
        if (!ni) { fail(p, "out of memory"); return -1; }
        c->items = ni;
        if (c->type == G80J_OBJ) {
            char **nk = realloc(c->keys, nc * sizeof *nk);
            if (!nk) { fail(p, "out of memory"); return -1; }
            c->keys = nk;
        }
        *cap = nc;
    }
    c->items[c->n] = *child;
    if (c->type == G80J_OBJ) c->keys[c->n] = key;
    c->n++;
    return 0;
}

static int parse_container(parser *p, g80j *v, int obj)
{
    if (++p->depth > G80J_MAX_DEPTH) { fail(p, "nesting deeper than 32"); return -1; }
    v->type = obj ? G80J_OBJ : G80J_ARR;
    size_t cap = 0;
    char close = obj ? '}' : ']';
    p->pos++;
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == close) { p->pos++; p->depth--; return 0; }
    for (;;) {
        char *key = NULL;
        skip_ws(p);
        if (obj) {
            if (p->pos >= p->len || p->s[p->pos] != '"') {
                fail(p, p->pos >= p->len ? "truncated object" : "expected string key"); return -1;
            }
            key = parse_string(p);
            if (!key) return -1;
            skip_ws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') { free(key); fail(p, "expected ':'"); return -1; }
            p->pos++;
            skip_ws(p);
        }
        g80j child;
        memset(&child, 0, sizeof child);
        if (parse_value(p, &child) < 0) { free_inner(&child); free(key); return -1; }
        if (push_child(p, v, &cap, &child, key) < 0) { free_inner(&child); free(key); return -1; }
        skip_ws(p);
        if (p->pos >= p->len) { fail(p, obj ? "truncated object" : "truncated array"); return -1; }
        char c = p->s[p->pos];
        if (c == ',') {
            p->pos++;
            skip_ws(p);
            if (p->pos < p->len && p->s[p->pos] == close) { fail(p, "trailing comma"); return -1; }
            continue;
        }
        if (c == close) { p->pos++; p->depth--; return 0; }
        fail(p, obj ? "expected ',' or '}'" : "expected ',' or ']'");
        return -1;
    }
}

static int parse_lit(parser *p, const char *lit)
{
    size_t n = strlen(lit);
    if (p->len - p->pos < n || memcmp(p->s + p->pos, lit, n) != 0) { fail(p, "bad literal"); return -1; }
    p->pos += n;
    return 0;
}

static int parse_value(parser *p, g80j *v)
{
    skip_ws(p);
    if (p->pos >= p->len) { fail(p, "unexpected end of input"); return -1; }
    char c = p->s[p->pos];
    switch (c) {
    case '{': return parse_container(p, v, 1);
    case '[': return parse_container(p, v, 0);
    case '"':
        v->str = parse_string(p);
        if (!v->str) return -1;
        v->type = G80J_STR;
        return 0;
    case 't': if (parse_lit(p, "true") < 0) return -1; v->type = G80J_BOOL; v->b = 1; return 0;
    case 'f': if (parse_lit(p, "false") < 0) return -1; v->type = G80J_BOOL; v->b = 0; return 0;
    case 'n': if (parse_lit(p, "null") < 0) return -1; v->type = G80J_NULL; return 0;
    default:
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(p, v);
        fail(p, "unexpected character");
        return -1;
    }
}

/* Parse len bytes of text (not necessarily NUL-terminated). NULL + "offset N: msg" in err on error. */
g80j *g80j_parse(const char *text, size_t len, char *err, size_t errlen)
{
    parser p;
    memset(&p, 0, sizeof p);
    p.s = text;
    p.len = len;
    p.err = err;
    p.errlen = errlen;
    if (err && errlen) err[0] = 0;
    if (!text) { fail(&p, "no input"); return NULL; }
    if (len > G80J_MAX_INPUT) { fail(&p, "input larger than 1 MB"); return NULL; }
    g80j *root = calloc(1, sizeof *root);
    if (!root) { fail(&p, "out of memory"); return NULL; }
    if (parse_value(&p, root) < 0) { free_inner(root); free(root); return NULL; }
    skip_ws(&p);
    if (p.pos != p.len) { fail(&p, "trailing characters"); free_inner(root); free(root); return NULL; }
    return root;
}

/* Free a tree returned by g80j_parse (NULL is fine). Only the root may be freed. */
void g80j_free(g80j *v)
{
    if (!v) return;
    free_inner(v);
    free(v);
}

g80j_type g80j_kind(const g80j *v) { return v ? v->type : G80J_NULL; }

const g80j *g80j_get(const g80j *obj, const char *key)
{
    if (!obj || obj->type != G80J_OBJ || !key) return NULL;
    for (size_t i = obj->n; i-- > 0;)
        if (strcmp(obj->keys[i], key) == 0) return &obj->items[i];
    return NULL;
}

size_t g80j_len(const g80j *v) { return (v && (v->type == G80J_ARR || v->type == G80J_OBJ)) ? v->n : 0; }

const g80j *g80j_at(const g80j *arr, size_t i)
{
    if (!arr || (arr->type != G80J_ARR && arr->type != G80J_OBJ) || i >= arr->n) return NULL;
    return &arr->items[i];
}

const char *g80j_key_at(const g80j *obj, size_t i)
{
    if (!obj || obj->type != G80J_OBJ || i >= obj->n) return NULL;
    return obj->keys[i];
}

const char *g80j_str(const g80j *v, const char *def) { return (v && v->type == G80J_STR) ? v->str : def; }
double g80j_num(const g80j *v, double def) { return (v && v->type == G80J_NUM) ? v->num : def; }
int g80j_bool(const g80j *v, int def) { return (v && v->type == G80J_BOOL) ? v->b : def; }
const char *g80j_gets(const g80j *obj, const char *key, const char *def) { return g80j_str(g80j_get(obj, key), def); }
double g80j_getn(const g80j *obj, const char *key, double def) { return g80j_num(g80j_get(obj, key), def); }
int g80j_getb(const g80j *obj, const char *key, int def) { return g80j_bool(g80j_get(obj, key), def); }

/* Append s as a JSON string literal to the NUL-terminated string in buf (strncat-like: writes at
 * strnlen(buf, buflen)). The result is always NUL-terminated when buflen > 0; an entry that does not fit
 * is cut. Returns the length of the literal itself (without NUL), so a caller can size its buffer
 * (snprintf-like) or keep a running offset: n += g80j_quote(buf + n, len - n, s) with buf[n] == 0.
 * NULL s is written as "". Control characters become \n \t ... or \u00XX; UTF-8 is copied as is. */
size_t g80j_quote(char *buf, size_t buflen, const char *s)
{
    size_t at = 0, need = 0;
    if (buf && buflen) {
        while (at < buflen && buf[at]) at++;
        if (at == buflen) { buf[buflen - 1] = 0; at = buflen - 1; }
    }
#define PUT(ch) do { if (buf && at + 1 < buflen) buf[at++] = (ch); need++; } while (0)
    PUT('"');
    for (const unsigned char *q = (const unsigned char *)(s ? s : ""); *q; q++) {
        unsigned c = *q;
        const char *e = NULL;
        switch (c) {
        case '"': e = "\\\""; break;
        case '\\': e = "\\\\"; break;
        case '\n': e = "\\n"; break;
        case '\r': e = "\\r"; break;
        case '\t': e = "\\t"; break;
        case '\b': e = "\\b"; break;
        case '\f': e = "\\f"; break;
        default: break;
        }
        if (e) { PUT(e[0]); PUT(e[1]); }
        else if (c < 0x20) {
            char u[7];
            snprintf(u, sizeof u, "\\u%04x", c);
            for (int i = 0; i < 6; i++) PUT(u[i]);
        } else PUT((char)c);
    }
    PUT('"');
#undef PUT
    if (buf && buflen) buf[at] = 0;
    return need;
}
