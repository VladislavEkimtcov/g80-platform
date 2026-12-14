/* g80_json — a small JSON reader (RFC 8259 subset: UTF-8 input, \uXXXX escapes incl. surrogate pairs,
 * numbers as double). Used for app.json manifests and small state files. Spec: apps/specs/20_sdk.md §7.
 * Limits: nesting depth 32, input up to 1 MB. A parse error returns NULL and a message with the byte offset. */
#ifndef G80_JSON_H
#define G80_JSON_H

#include <stddef.h>

typedef enum { G80J_NULL, G80J_BOOL, G80J_NUM, G80J_STR, G80J_ARR, G80J_OBJ } g80j_type;
typedef struct g80j g80j;

g80j       *g80j_parse(const char *text, size_t len, char *err, size_t errlen);
void        g80j_free(g80j *v);
g80j_type   g80j_kind(const g80j *v);                        /* G80J_NULL for v == NULL */
const g80j *g80j_get(const g80j *obj, const char *key);      /* NULL if absent / not an object */
size_t      g80j_len(const g80j *v);                         /* array or object length, else 0 */
const g80j *g80j_at(const g80j *arr, size_t i);              /* NULL if out of range */
const char *g80j_key_at(const g80j *obj, size_t i);          /* object member name i */
const char *g80j_str(const g80j *v, const char *def);        /* def if not a string */
double      g80j_num(const g80j *v, double def);
int         g80j_bool(const g80j *v, int def);
/* Convenience: g80j_str(g80j_get(obj, key), def) etc. */
const char *g80j_gets(const g80j *obj, const char *key, const char *def);
double      g80j_getn(const g80j *obj, const char *key, double def);
int         g80j_getb(const g80j *obj, const char *key, int def);

/* Writer helper: append s as a JSON string literal (quotes, escapes) to buf; returns chars needed. */
size_t      g80j_quote(char *buf, size_t buflen, const char *s);

#endif
