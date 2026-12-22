/* shellproto.c — bounded non-blocking line channels, g80shell/1 parsing and key-line validation
 * (spec 10 §7, spec 30 §5, 00_common.md key table). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "launcher.h"
#include "g80app.h"

/* chan_init: adopt fd (may be -1), make it non-blocking and close-on-exec. */
void chan_init(chan *c, int fd)
{
    memset(c, 0, sizeof *c);
    c->fd = fd;
    if (fd >= 0) {
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
}

/* chan_close: close the fd, free the out-buffer; channel becomes inert (fd -1, eof). */
void chan_close(chan *c)
{
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    free(c->out);
    c->out = NULL;
    c->outlen = c->outcap = 0;
    c->inlen = 0;
    c->discarding = 0;
    c->eof = 1;
}

/* line_valid: no control bytes, bounded length. */
int line_valid(const char *s)
{
    size_t i;
    for (i = 0; s[i]; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch == 0x7f) return 0;
        if (i >= L_MAX_LINE) return 0;
    }
    return 1;
}

/* chan_read: read at most 16 chunks (fairness), split into lines, validate, deliver. */
int chan_read(chan *c, chan_line_fn fn, void *ud)
{
    char buf[4096];
    int rounds;
    if (c->fd < 0) return -1;
    for (rounds = 0; rounds < 16; rounds++) {
        ssize_t r = read(c->fd, buf, sizeof buf);
        ssize_t i;
        if (r == 0) { c->eof = 1; return -1; }
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            c->eof = 1;
            return -1;
        }
        for (i = 0; i < r; i++) {
            char ch = buf[i];
            if (ch == '\n') {
                if (c->discarding) {
                    c->discarding = 0;
                    g80_log("line over %d bytes dropped", L_MAX_LINE);
                } else {
                    c->in[c->inlen] = 0;
                    if (c->inlen && c->in[c->inlen - 1] == '\r') c->in[--c->inlen] = 0;
                    if (line_valid(c->in)) fn(ud, c->in);
                    else g80_log("invalid line dropped (%zu bytes)", c->inlen);
                }
                c->inlen = 0;
                if (c->fd < 0) return -1;   /* the handler closed us */
                continue;
            }
            if (c->discarding) continue;
            if (c->inlen >= L_MAX_LINE) { c->discarding = 1; c->inlen = 0; continue; }
            c->in[c->inlen++] = ch;
        }
    }
    return 0;
}

/* chan_flush: write queued bytes until EAGAIN. */
int chan_flush(chan *c)
{
    while (c->fd >= 0 && c->outlen > 0) {
        ssize_t w = write(c->fd, c->out, c->outlen);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            c->eof = 1;
            return -1;
        }
        memmove(c->out, c->out + w, c->outlen - (size_t)w);
        c->outlen -= (size_t)w;
    }
    return 0;
}

/* chan_send: append line + '\n' (bounded), then flush what the socket takes now. */
int chan_send(chan *c, const char *line)
{
    size_t n = strlen(line);
    if (c->fd < 0 || c->eof || !line_valid(line)) return -1;
    if (c->outlen + n + 1 > L_OUTBUF_MAX) {
        g80_log("out-buffer full, line dropped: %.60s", line);
        return -1;
    }
    if (c->outlen + n + 1 > c->outcap) {
        size_t cap = c->outcap ? c->outcap : 1024;
        char *p;
        while (cap < c->outlen + n + 1) cap *= 2;
        if (cap > L_OUTBUF_MAX) cap = L_OUTBUF_MAX;
        p = realloc(c->out, cap);
        if (!p) return -1;
        c->out = p;
        c->outcap = cap;
    }
    memcpy(c->out + c->outlen, line, n);
    c->out[c->outlen + n] = '\n';
    c->outlen += n + 1;
    return chan_flush(c);
}

int chan_pending(const chan *c) { return c->fd >= 0 && c->outlen > 0; }

/* parse_ulong: whole string, decimal or 0x hex, no sign. */
int parse_ulong(const char *s, unsigned long *out)
{
    char *end;
    unsigned long v;
    if (!s || !*s || *s == '-' || *s == '+' || *s == ' ') return -1;
    errno = 0;
    v = strtoul(s, &end, (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10);
    if (errno || *end) return -1;
    *out = v;
    return 0;
}

/* parse_int: whole string, signed decimal in [lo, hi]. */
int parse_int(const char *s, long lo, long hi, long *out)
{
    char *end;
    long v;
    if (!s || !*s || *s == ' ') return -1;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno || *end || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int lang_valid(const char *s)
{
    return s && strlen(s) == 2 && s[0] >= 'a' && s[0] <= 'z' && s[1] >= 'a' && s[1] <= 'z' ? 0 : -1;
}

static const struct { const char *name; int st; } k_status[] = {
    { "press", G80_PRESS }, { "release", G80_RELEASE }, { "long", G80_LONG }, { "cancel", G80_CANCEL },
};

const char *key_status_name(int status)
{
    size_t i;
    for (i = 0; i < sizeof k_status / sizeof k_status[0]; i++)
        if (k_status[i].st == status) return k_status[i].name;
    return "press";
}

/* parse_key: "<name> <status> [<n>]", exactly 2 or 3 tokens. */
int parse_key(const char *body, keyev *k)
{
    char tmp[64], *tok[4], *save = NULL, *t;
    int nt = 0;
    size_t i;
    long n;
    if (strlen(body) >= sizeof tmp) return -1;
    strcpy(tmp, body);
    for (t = strtok_r(tmp, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        if (nt == 4) return -1;
        tok[nt++] = t;
    }
    if (nt < 2 || nt > 3) return -1;
    memset(k, 0, sizeof *k);
    k->key = g80_key_from_name(tok[0]);
    if (k->key == G80_KEY_NONE) return -1;
    k->status = -1;
    for (i = 0; i < sizeof k_status / sizeof k_status[0]; i++)
        if (!strcmp(tok[1], k_status[i].name)) k->status = k_status[i].st;
    if (k->status < 0) return -1;
    if (nt == 3) {
        if (parse_int(tok[2], -1000, 1000, &n)) return -1;
        k->n = (int)n;
        k->has_n = 1;
    }
    return 0;
}

void format_key(const keyev *k, char *out, size_t outlen)
{
    if (k->has_n) snprintf(out, outlen, "key %s %s %d", g80_key_name((g80_key)k->key), key_status_name(k->status), k->n);
    else snprintf(out, outlen, "key %s %s", g80_key_name((g80_key)k->key), key_status_name(k->status));
}

/* shell_parse: one S->L line of g80shell/1 into *m. */
sh_kind shell_parse(const char *line, sh_msg *m)
{
    memset(m, 0, sizeof *m);
    m->fg = -1;
    if (!line_valid(line)) return m->kind = SH_INVALID;
    if (!strcmp(line, "fg")) return m->kind = SH_FG;
    if (!strcmp(line, "bg")) return m->kind = SH_BG;
    if (!strcmp(line, "quit")) return m->kind = SH_QUIT;
    if (!strncmp(line, "key ", 4))
        return m->kind = parse_key(line + 4, &m->key) ? SH_INVALID : SH_KEY;
    if (!strncmp(line, "lang ", 5)) {
        if (lang_valid(line + 5)) return m->kind = SH_INVALID;
        strcpy(m->lang, line + 5);
        return m->kind = SH_LANG;
    }
    if (!strncmp(line, "parked ", 7)) {
        const char *v = line + 7;
        if (!strcmp(v, "1")) m->parked = 1;
        else if (!strcmp(v, "0")) m->parked = 0;
        else if (!strcmp(v, "?")) m->parked = -1;
        else return m->kind = SH_INVALID;
        return m->kind = SH_PARKED;
    }
    if (!strncmp(line, "ping ", 5))
        return m->kind = parse_ulong(line + 5, &m->n) ? SH_INVALID : SH_PING;
    if (!strcmp(line, "popup-hide")) return m->kind = SH_POPUP_HIDE;
    if (!strncmp(line, "popup", 5)) {   /* "popup <seq> <words>", "popup-data <seq> <words...>", "popup-show <seq>" */
        const char *a = strchr(line, ' '), *rest = NULL;
        char num[16];
        size_t k;
        if (!a) return m->kind = SH_INVALID;
        k = strcspn(++a, " ");
        if (k == 0 || k >= sizeof num) return m->kind = SH_INVALID;
        memcpy(num, a, k);
        num[k] = 0;
        if (a[k]) rest = a + k + 1;
        if (parse_ulong(num, &m->n) || m->n > 0xffffffffUL) return m->kind = SH_INVALID;
        if (!strncmp(line, "popup-show ", 11)) return m->kind = rest ? SH_INVALID : SH_POPUP_SHOW;
        if (!rest) return m->kind = SH_INVALID;
        if (!strncmp(line, "popup-data ", 11)) { m->data = rest; return m->kind = SH_POPUP_DATA; }
        if (!strncmp(line, "popup ", 6)) return m->kind = parse_int(rest, 0, 100000, &m->words) ? SH_INVALID : SH_POPUP;
        return m->kind = SH_INVALID;
    }
    if (!strncmp(line, "wid ", 4)) {
        if (parse_ulong(line + 4, &m->wid) || m->wid == 0 || m->wid > 0xffffffffUL) return m->kind = SH_INVALID;
        m->has_wid = 1;
        return m->kind = SH_WID;
    }
    if (!strncmp(line, "ev ", 3)) {   /* ev <id> <src> <cmd> <hex>: only the id is used */
        char idb[16];
        size_t k = strcspn(line + 3, " ");
        if (k == 0 || k >= sizeof idb) return m->kind = SH_INVALID;
        memcpy(idb, line + 3, k);
        idb[k] = 0;
        if (parse_int(idb, 0, 0x7fffffffL, &m->ev)) return m->kind = SH_INVALID;
        return m->kind = SH_EV;
    }
    if (!strncmp(line, "hello ", 6)) {
        char tmp[256], *save = NULL, *t;
        int first = 1;
        if (strlen(line) >= sizeof tmp) return m->kind = SH_INVALID;
        strcpy(tmp, line + 6);
        strcpy(m->lang, "en");
        for (t = strtok_r(tmp, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
            if (first) {
                if (strcmp(t, "g80shell/1")) return m->kind = SH_INVALID;
                first = 0;
            } else if (!strncmp(t, "wid=", 4)) {
                if (parse_ulong(t + 4, &m->wid) || m->wid > 0xffffffffUL) return m->kind = SH_INVALID;
                m->has_wid = 1;
            } else if (!strncmp(t, "lang=", 5)) {
                if (lang_valid(t + 5)) return m->kind = SH_INVALID;
                strcpy(m->lang, t + 5);
            } else if (!strncmp(t, "fg=", 3)) {
                if (strcmp(t + 3, "0") && strcmp(t + 3, "1")) return m->kind = SH_INVALID;
                m->fg = t[3] == '1';
            }   /* unknown key=value pairs: ignored (forward compatible) */
        }
        if (first) return m->kind = SH_INVALID;
        return m->kind = SH_HELLO;
    }
    return m->kind = SH_INVALID;
}
