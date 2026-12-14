/*
 * gznbd — indexed-gzip read-only NBD server for large .img.gz SD card backups.
 *
 * Uses Mark Adler's zran random-access deflate checkpointing so a 20 GB .img.gz
 * (~32 GB uncompressed) can be served directly to QEMU as a block device with
 * ~16 ms cold seek latency and microseconds for cached spans, needing only a
 * small (~64 MB for 16 MiB span) seek index instead of 32 GB of free disk.
 *
 * Usage:
 *   gznbd index <file.gz> <idx_file> [--span-mb N]
 *   gznbd serve <file.gz> <idx_file> --port <P> [--host 127.0.0.1]
 *               [--span-mb N] [--pow2] [--pidfile <path>] [--daemon]
 */

#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <zlib.h>

#define WINSIZE     32768U
#define CHUNK       262144U
#define CACHE_SLOTS 12
#define GZIDX_MAGIC "GZIDX02\0"

/* NBD fixed-newstyle constants */
#define NBD_MAGIC_STR   "NBDMAGIC"
#define NBD_OPT_MAGIC   0x49484156454F5054ULL /* "IHAVEOPT" */
#define NBD_REP_MAGIC   0x0003e889045565a9ULL
#define NBD_REQ_MAGIC   0x25609513U
#define NBD_REPLY_MAGIC 0x67446698U

#define NBD_FLAG_FIXED_NEWSTYLE (1U << 0)
#define NBD_FLAG_NO_ZEROES      (1U << 1)
#define NBD_FLAG_C_FIXED_NEWSTYLE (1U << 0)
#define NBD_FLAG_C_NO_ZEROES      (1U << 1)

#define NBD_FLAG_HAS_FLAGS (1U << 0)
#define NBD_FLAG_READ_ONLY (1U << 1)

#define NBD_OPT_EXPORT_NAME 1U
#define NBD_OPT_ABORT       2U
#define NBD_OPT_INFO        6U
#define NBD_OPT_GO          7U

#define NBD_REP_ACK         1U
#define NBD_REP_INFO        3U
#define NBD_REP_ERR_UNSUP   ((1U << 31) | 1U)
#define NBD_INFO_EXPORT     0U

#define NBD_CMD_READ        0U
#define NBD_CMD_DISC        2U

typedef struct {
    uint64_t out;
    uint64_t in;
    int32_t  bits;      /* -1 = gzip member start at `in`; 0..7 = raw deflate bit pos */
    uint32_t reserved;
    uint8_t  window[WINSIZE];
} gz_point_t;

typedef struct {
    char     magic[8];
    uint64_t gz_size;
    int64_t  gz_mtime;
    uint64_t raw_size;
    uint32_t span;
    uint32_t npts;
} gz_idx_hdr_t;

typedef struct {
    int         gz_fd;
    uint64_t    gz_size;
    int64_t     gz_mtime;
    uint64_t    raw_size;
    uint64_t    virt_size;
    uint32_t    span;
    uint32_t    npts;
    gz_point_t *pts;
} gz_index_t;

typedef struct {
    uint32_t pt_idx;
    uint64_t lru_seq;
    size_t   len;
    uint8_t *data;
    int      valid;
} cache_slot_t;

static volatile sig_atomic_t g_stop = 0;

static void on_sigterm(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint64_t htonll_u64(uint64_t v) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return ((uint64_t)htonl((uint32_t)(v >> 32))) |
           (((uint64_t)htonl((uint32_t)(v & 0xffffffffU))) << 32);
#else
    return v;
#endif
}

static uint64_t ntohll_u64(uint64_t v) {
    return htonll_u64(v);
}

static int read_exact(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t r = read(fd, p, left);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return 0;
        p += r;
        left -= (size_t)r;
    }
    return 1;
}

static int write_exact(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        left -= (size_t)w;
    }
    return 0;
}

static int pread_exact(int fd, void *buf, size_t n, uint64_t off, ssize_t *got_out) {
    uint8_t *p = (uint8_t *)buf;
    size_t total = 0;
    while (total < n) {
        ssize_t r = pread(fd, p + total, n - total, (off_t)(off + total));
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) break;
        total += (size_t)r;
    }
    if (got_out) *got_out = (ssize_t)total;
    return 0;
}

static uint64_t next_pow2(uint64_t v) {
    if (v <= 512) return 512;
    uint64_t p = 1;
    while (p < v && p < (1ULL << 62)) p <<= 1;
    return p;
}

static int add_point(gz_index_t *idx, uint32_t *cap, uint64_t out, uint64_t in,
                     int32_t bits, const uint8_t *window) {
    if (idx->npts == *cap) {
        uint32_t ncap = *cap ? (*cap * 2U) : 256U;
        gz_point_t *np = (gz_point_t *)realloc(idx->pts, (size_t)ncap * sizeof(gz_point_t));
        if (!np) return -1;
        idx->pts = np;
        *cap = ncap;
    }
    gz_point_t *pt = &idx->pts[idx->npts++];
    memset(pt, 0, sizeof(*pt));
    pt->out = out;
    pt->in = in;
    pt->bits = bits;
    if (window) memcpy(pt->window, window, WINSIZE);
    return 0;
}

static int build_index(const char *gz_path, const char *idx_path, uint32_t span_mb) {
    struct stat st;
    if (stat(gz_path, &st) != 0) {
        fprintf(stderr, "gznbd: stat %s: %s\n", gz_path, strerror(errno));
        return -1;
    }
    int fd = open(gz_path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "gznbd: open %s: %s\n", gz_path, strerror(errno));
        return -1;
    }

    uint32_t span = (span_mb ? span_mb : 16U) * 1024U * 1024U;
    gz_index_t idx;
    memset(&idx, 0, sizeof(idx));
    idx.gz_fd = fd;
    idx.gz_size = (uint64_t)st.st_size;
    idx.gz_mtime = (int64_t)st.st_mtime;
    idx.span = span;

    uint32_t cap = 0;
    uint8_t *inbuf = (uint8_t *)malloc(CHUNK);
    uint8_t *winbuf = (uint8_t *)malloc(2U * WINSIZE);
    if (!inbuf || !winbuf) {
        free(inbuf);
        free(winbuf);
        close(fd);
        return -1;
    }

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    if (inflateInit2(&strm, 47) != Z_OK) {
        fprintf(stderr, "gznbd: inflateInit2 failed\n");
        free(inbuf);
        free(winbuf);
        close(fd);
        return -1;
    }

    /* Checkpoint 0: start of first gzip member */
    if (add_point(&idx, &cap, 0ULL, 0ULL, -1, NULL) != 0) goto err;

    uint64_t totin = 0;
    uint64_t totout = 0;
    uint64_t last_out = 0;
    size_t wpos = 0;
    int ret = Z_OK;

    for (;;) {
        if (strm.avail_in == 0) {
            ssize_t r = 0;
            if (pread_exact(fd, inbuf, CHUNK, totin, &r) != 0) {
                fprintf(stderr, "gznbd: read error on %s\n", gz_path);
                goto err;
            }
            if (r == 0) {
                if (ret == Z_STREAM_END) break;
                fprintf(stderr, "gznbd: unexpected EOF in %s at raw offset %llu\n",
                        gz_path, (unsigned long long)totout);
                goto err;
            }
            strm.next_in = inbuf;
            strm.avail_in = (uInt)r;
            totin += (uint64_t)r;
        }

        if (wpos + WINSIZE > 2U * WINSIZE) {
            memmove(winbuf, winbuf + wpos - WINSIZE, WINSIZE);
            wpos = WINSIZE;
        }
        strm.next_out = winbuf + wpos;
        strm.avail_out = WINSIZE;

        ret = inflate(&strm, Z_BLOCK);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            fprintf(stderr, "gznbd: inflate error %d (%s) at raw=%llu in=%llu\n",
                    ret, strm.msg ? strm.msg : "",
                    (unsigned long long)totout,
                    (unsigned long long)(totin - strm.avail_in));
            goto err;
        }

        uint32_t got = WINSIZE - strm.avail_out;
        totout += got;
        wpos += got;

        uint64_t in_pos = totin - strm.avail_in;

        if (ret == Z_STREAM_END) {
            /* Refill if needed to check for a concatenated gzip member */
            if (strm.avail_in == 0) {
                ssize_t r = 0;
                if (pread_exact(fd, inbuf, CHUNK, totin, &r) != 0) goto err;
                if (r == 0) break;
                strm.next_in = inbuf;
                strm.avail_in = (uInt)r;
                totin += (uint64_t)r;
                in_pos = totin - strm.avail_in;
            }
            if (inflateReset2(&strm, 47) != Z_OK) goto err;
            if (add_point(&idx, &cap, totout, in_pos, -1, NULL) != 0) goto err;
            last_out = totout;
            wpos = 0;
            continue;
        }

        if ((strm.data_type & 128) && !(strm.data_type & 64) &&
            (totout - last_out >= span) && wpos >= WINSIZE) {
            int32_t bits = (int32_t)(strm.data_type & 7);
            if (add_point(&idx, &cap, totout, in_pos, bits, winbuf + wpos - WINSIZE) != 0)
                goto err;
            last_out = totout;
        }
    }

    inflateEnd(&strm);
    idx.raw_size = totout;

    char tmp_path[4096];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", idx_path, (long)getpid());
    int out_fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        fprintf(stderr, "gznbd: create %s: %s\n", tmp_path, strerror(errno));
        goto err_noend;
    }

    gz_idx_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, GZIDX_MAGIC, 8);
    hdr.gz_size = idx.gz_size;
    hdr.gz_mtime = idx.gz_mtime;
    hdr.raw_size = idx.raw_size;
    hdr.span = idx.span;
    hdr.npts = idx.npts;

    if (write_exact(out_fd, &hdr, sizeof(hdr)) != 0 ||
        write_exact(out_fd, idx.pts, (size_t)idx.npts * sizeof(gz_point_t)) != 0 ||
        fsync(out_fd) != 0 || close(out_fd) != 0) {
        fprintf(stderr, "gznbd: write error on %s\n", tmp_path);
        close(out_fd);
        unlink(tmp_path);
        goto err_noend;
    }
    if (rename(tmp_path, idx_path) != 0) {
        fprintf(stderr, "gznbd: rename %s -> %s: %s\n", tmp_path, idx_path, strerror(errno));
        unlink(tmp_path);
        goto err_noend;
    }

    fprintf(stderr, "gznbd: indexed %s -> %s (raw=%llu bytes, %u points, %u MiB span)\n",
            gz_path, idx_path, (unsigned long long)idx.raw_size, idx.npts, span_mb ? span_mb : 16U);

    free(idx.pts);
    free(inbuf);
    free(winbuf);
    close(fd);
    return 0;

err:
    inflateEnd(&strm);
err_noend:
    free(idx.pts);
    free(inbuf);
    free(winbuf);
    close(fd);
    return -1;
}

static int load_index(const char *gz_path, const char *idx_path, int pow2, gz_index_t *out) {
    struct stat gz_st;
    if (stat(gz_path, &gz_st) != 0) {
        fprintf(stderr, "gznbd: stat %s: %s\n", gz_path, strerror(errno));
        return -1;
    }
    int ifd = open(idx_path, O_RDONLY);
    if (ifd < 0) return -1;

    gz_idx_hdr_t hdr;
    if (read_exact(ifd, &hdr, sizeof(hdr)) != 1) {
        close(ifd);
        return -1;
    }
    if (memcmp(hdr.magic, GZIDX_MAGIC, 8) != 0 ||
        hdr.gz_size != (uint64_t)gz_st.st_size ||
        hdr.gz_mtime != (int64_t)gz_st.st_mtime ||
        hdr.npts == 0) {
        close(ifd);
        return -1;
    }

    gz_point_t *pts = (gz_point_t *)malloc((size_t)hdr.npts * sizeof(gz_point_t));
    if (!pts) {
        close(ifd);
        return -1;
    }
    if (read_exact(ifd, pts, (size_t)hdr.npts * sizeof(gz_point_t)) != 1) {
        free(pts);
        close(ifd);
        return -1;
    }
    close(ifd);

    int gfd = open(gz_path, O_RDONLY);
    if (gfd < 0) {
        free(pts);
        return -1;
    }

    out->gz_fd = gfd;
    out->gz_size = hdr.gz_size;
    out->gz_mtime = hdr.gz_mtime;
    out->raw_size = hdr.raw_size;
    out->virt_size = pow2 ? next_pow2(hdr.raw_size) : hdr.raw_size;
    out->span = hdr.span;
    out->npts = hdr.npts;
    out->pts = pts;
    return 0;
}

static uint32_t find_point(const gz_index_t *idx, uint64_t off) {
    uint32_t lo = 0, hi = idx->npts - 1;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo + 1) / 2U;
        if (idx->pts[mid].out <= off) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static int decode_span(const gz_index_t *idx, uint32_t pt_idx, uint8_t **buf_out, size_t *len_out) {
    const gz_point_t *pt = &idx->pts[pt_idx];
    uint64_t end_out = (pt_idx + 1 < idx->npts) ? idx->pts[pt_idx + 1].out : idx->raw_size;
    size_t span_len = (size_t)(end_out - pt->out);

    uint8_t *out = (uint8_t *)malloc(span_len ? span_len : 1);
    uint8_t *inbuf = (uint8_t *)malloc(CHUNK);
    if (!out || !inbuf) {
        free(out);
        free(inbuf);
        return -1;
    }

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    int wbits = (pt->bits < 0) ? 47 : -15;
    if (inflateInit2(&strm, wbits) != Z_OK) {
        free(out);
        free(inbuf);
        return -1;
    }
    if (pt->bits > 0) {
        uint8_t prev = 0;
        ssize_t r = 0;
        if (pt->in == 0 || pread_exact(idx->gz_fd, &prev, 1, pt->in - 1, &r) != 0 || r != 1) {
            inflateEnd(&strm);
            free(out);
            free(inbuf);
            return -1;
        }
        inflatePrime(&strm, pt->bits, prev >> (8 - pt->bits));
    }
    if (pt->bits >= 0) {
        inflateSetDictionary(&strm, pt->window, WINSIZE);
    }

    uint64_t in_off = pt->in;
    size_t out_off = 0;
    strm.avail_in = 0;

    while (out_off < span_len) {
        if (strm.avail_in == 0) {
            ssize_t r = 0;
            if (pread_exact(idx->gz_fd, inbuf, CHUNK, in_off, &r) != 0 || r == 0) {
                inflateEnd(&strm);
                free(out);
                free(inbuf);
                return -1;
            }
            strm.next_in = inbuf;
            strm.avail_in = (uInt)r;
            in_off += (uint64_t)r;
        }
        strm.next_out = out + out_off;
        size_t rem = span_len - out_off;
        strm.avail_out = (rem > 0x40000000U) ? 0x40000000U : (uInt)rem;

        int ret = inflate(&strm, Z_NO_FLUSH);
        out_off = span_len - (rem - (size_t)((rem > 0x40000000U ? 0x40000000U : rem) - strm.avail_out));
        /* Actually track exact bytes written by total_out */
        out_off = (size_t)strm.total_out;

        if (ret == Z_STREAM_END) {
            if (out_off >= span_len) break;
            inflateEnd(&strm);
            free(out);
            free(inbuf);
            return -1;
        }
        if (ret != Z_OK) {
            inflateEnd(&strm);
            free(out);
            free(inbuf);
            return -1;
        }
    }

    inflateEnd(&strm);
    free(inbuf);
    *buf_out = out;
    *len_out = span_len;
    return 0;
}

static int get_span(const gz_index_t *idx, cache_slot_t *cache, uint64_t *seq,
                    uint32_t pt_idx, const uint8_t **data_out, size_t *len_out) {
    int empty = -1;
    int lru = 0;
    for (int i = 0; i < CACHE_SLOTS; i++) {
        if (cache[i].valid && cache[i].pt_idx == pt_idx) {
            cache[i].lru_seq = ++(*seq);
            *data_out = cache[i].data;
            *len_out = cache[i].len;
            return 0;
        }
        if (!cache[i].valid && empty < 0) empty = i;
        if (cache[i].valid && cache[i].lru_seq < cache[lru].lru_seq) lru = i;
    }

    uint8_t *buf = NULL;
    size_t len = 0;
    if (decode_span(idx, pt_idx, &buf, &len) != 0) return -1;

    int slot = (empty >= 0) ? empty : lru;
    free(cache[slot].data);
    cache[slot].data = buf;
    cache[slot].len = len;
    cache[slot].pt_idx = pt_idx;
    cache[slot].lru_seq = ++(*seq);
    cache[slot].valid = 1;

    *data_out = buf;
    *len_out = len;
    return 0;
}

static int read_virtual(const gz_index_t *idx, cache_slot_t *cache, uint64_t *seq,
                        uint64_t offset, size_t len, uint8_t *dst) {
    size_t done = 0;
    while (done < len) {
        uint64_t cur = offset + done;
        if (cur >= idx->raw_size) {
            memset(dst + done, 0, len - done);
            return 0;
        }
        uint32_t pt_idx = find_point(idx, cur);
        const uint8_t *span_data = NULL;
        size_t span_len = 0;
        if (get_span(idx, cache, seq, pt_idx, &span_data, &span_len) != 0) return -1;
        size_t inner_off = (size_t)(cur - idx->pts[pt_idx].out);
        size_t avail = (inner_off < span_len) ? (span_len - inner_off) : 0;
        size_t take = len - done;
        if (take > avail) take = avail;
        if (take == 0) return -1;
        memcpy(dst + done, span_data + inner_off, take);
        done += take;
    }
    return 0;
}

static int send_opt_reply(int fd, uint32_t opt, uint32_t rtype, const void *payload, uint32_t plen) {
    uint8_t hdr[20];
    uint64_t magic = htonll_u64(NBD_REP_MAGIC);
    uint32_t opt_be = htonl(opt);
    uint32_t rtype_be = htonl(rtype);
    uint32_t plen_be = htonl(plen);
    memcpy(hdr + 0, &magic, 8);
    memcpy(hdr + 8, &opt_be, 4);
    memcpy(hdr + 12, &rtype_be, 4);
    memcpy(hdr + 16, &plen_be, 4);
    if (write_exact(fd, hdr, 20) != 0) return -1;
    if (plen && write_exact(fd, payload, plen) != 0) return -1;
    return 0;
}

static void handle_client(int cfd, const gz_index_t *idx, cache_slot_t *cache, uint64_t *seq) {
    int one = 1;
    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    /* Fixed newstyle greeting */
    uint8_t greet[18];
    uint64_t opt_magic = htonll_u64(NBD_OPT_MAGIC);
    uint16_t sflags = htons(NBD_FLAG_FIXED_NEWSTYLE | NBD_FLAG_NO_ZEROES);
    memcpy(greet + 0, NBD_MAGIC_STR, 8);
    memcpy(greet + 8, &opt_magic, 8);
    memcpy(greet + 16, &sflags, 2);
    if (write_exact(cfd, greet, 18) != 0) return;

    uint32_t cflags_be = 0;
    if (read_exact(cfd, &cflags_be, 4) != 1) return;
    uint32_t cflags = ntohl(cflags_be);
    uint16_t tflags = htons(NBD_FLAG_HAS_FLAGS | NBD_FLAG_READ_ONLY);

    uint8_t opt_hdr[16];
    uint8_t opt_buf[4096];
    for (;;) {
        if (read_exact(cfd, opt_hdr, 16) != 1) return;
        uint64_t omagic;
        uint32_t opt, olen;
        memcpy(&omagic, opt_hdr + 0, 8);
        memcpy(&opt, opt_hdr + 8, 4);
        memcpy(&olen, opt_hdr + 12, 4);
        if (ntohll_u64(omagic) != NBD_OPT_MAGIC) return;
        opt = ntohl(opt);
        olen = ntohl(olen);
        if (olen > sizeof(opt_buf)) return;
        if (olen && read_exact(cfd, opt_buf, olen) != 1) return;

        if (opt == NBD_OPT_EXPORT_NAME) {
            uint8_t rep[134];
            memset(rep, 0, sizeof(rep));
            uint64_t sz_be = htonll_u64(idx->virt_size);
            memcpy(rep + 0, &sz_be, 8);
            memcpy(rep + 8, &tflags, 2);
            size_t rlen = (cflags & NBD_FLAG_C_NO_ZEROES) ? 10 : 134;
            if (write_exact(cfd, rep, rlen) != 0) return;
            break;
        } else if (opt == NBD_OPT_INFO || opt == NBD_OPT_GO) {
            uint8_t info[12];
            uint16_t itype = htons(NBD_INFO_EXPORT);
            uint64_t sz_be = htonll_u64(idx->virt_size);
            memcpy(info + 0, &itype, 2);
            memcpy(info + 2, &sz_be, 8);
            memcpy(info + 10, &tflags, 2);
            if (send_opt_reply(cfd, opt, NBD_REP_INFO, info, 12) != 0) return;
            if (send_opt_reply(cfd, opt, NBD_REP_ACK, NULL, 0) != 0) return;
            if (opt == NBD_OPT_GO) break;
        } else if (opt == NBD_OPT_ABORT) {
            send_opt_reply(cfd, opt, NBD_REP_ACK, NULL, 0);
            return;
        } else {
            if (send_opt_reply(cfd, opt, NBD_REP_ERR_UNSUP, NULL, 0) != 0) return;
        }
    }

    size_t iobuf_cap = 256U * 1024U;
    uint8_t *iobuf = (uint8_t *)malloc(iobuf_cap);
    if (!iobuf) return;

    uint8_t req[28];
    while (!g_stop) {
        int rr = read_exact(cfd, req, 28);
        if (rr != 1) break;
        uint32_t rmagic, rflags_cmd, len;
        uint16_t cmd;
        uint64_t handle, offset;
        memcpy(&rmagic, req + 0, 4);
        if (ntohl(rmagic) != NBD_REQ_MAGIC) break;
        memcpy(&rflags_cmd, req + 4, 4);
        cmd = (uint16_t)(ntohl(rflags_cmd) & 0xffffU);
        memcpy(&handle, req + 8, 8);
        memcpy(&offset, req + 16, 8);
        offset = ntohll_u64(offset);
        memcpy(&len, req + 24, 4);
        len = ntohl(len);

        if (cmd == NBD_CMD_DISC) break;

        uint8_t rep[16];
        uint32_t rep_magic = htonl(NBD_REPLY_MAGIC);
        uint32_t err = 0;

        if (cmd != NBD_CMD_READ) {
            if (cmd == 1 || cmd == 4 || cmd == 5) {
                /* Skip write payload if any */
                uint8_t drain[4096];
                size_t rem = (cmd == 1) ? len : 0;
                while (rem > 0) {
                    size_t n = rem > sizeof(drain) ? sizeof(drain) : rem;
                    if (read_exact(cfd, drain, n) != 1) goto out;
                    rem -= n;
                }
            }
            err = htonl(cmd == 3 ? 0 : EROFS);
            memcpy(rep + 0, &rep_magic, 4);
            memcpy(rep + 4, &err, 4);
            memcpy(rep + 8, &handle, 8);
            if (write_exact(cfd, rep, 16) != 0) break;
            continue;
        }

        if (offset > idx->virt_size || len > idx->virt_size - offset || len > 16U * 1024U * 1024U) {
            err = htonl(EINVAL);
            memcpy(rep + 0, &rep_magic, 4);
            memcpy(rep + 4, &err, 4);
            memcpy(rep + 8, &handle, 8);
            if (write_exact(cfd, rep, 16) != 0) break;
            continue;
        }

        if (len > iobuf_cap) {
            uint8_t *nb = (uint8_t *)realloc(iobuf, len);
            if (!nb) break;
            iobuf = nb;
            iobuf_cap = len;
        }

        if (read_virtual(idx, cache, seq, offset, len, iobuf) != 0) {
            err = htonl(EIO);
            memcpy(rep + 0, &rep_magic, 4);
            memcpy(rep + 4, &err, 4);
            memcpy(rep + 8, &handle, 8);
            if (write_exact(cfd, rep, 16) != 0) break;
            continue;
        }

        memcpy(rep + 0, &rep_magic, 4);
        memcpy(rep + 4, &err, 4);
        memcpy(rep + 8, &handle, 8);
        if (write_exact(cfd, rep, 16) != 0) break;
        if (len && write_exact(cfd, iobuf, len) != 0) break;
    }

out:
    free(iobuf);
}

static void usage(void) {
    fprintf(stderr,
        "usage:\n"
        "  gznbd index <file.gz> <idx_file> [--span-mb N]\n"
        "  gznbd serve <file.gz> <idx_file> --port <P> [--host 127.0.0.1] [--span-mb N] [--pow2] [--pidfile <path>] [--daemon]\n");
}

int main(int argc, char **argv) {
    if (argc < 4) { usage(); return 2; }
    const char *cmd = argv[1];
    const char *gz_path = argv[2];
    const char *idx_path = argv[3];

    const char *host = "127.0.0.1";
    int port = 0;
    uint32_t span_mb = 16;
    int pow2 = 0;
    int do_daemon = 0;
    const char *pidfile = NULL;

    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "--span-mb") && i + 1 < argc) span_mb = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--host") && i + 1 < argc) host = argv[++i];
        else if (!strcmp(argv[i], "--pidfile") && i + 1 < argc) pidfile = argv[++i];
        else if (!strcmp(argv[i], "--pow2")) pow2 = 1;
        else if (!strcmp(argv[i], "--daemon")) do_daemon = 1;
        else { usage(); return 2; }
    }

    if (!strcmp(cmd, "index")) {
        return build_index(gz_path, idx_path, span_mb) == 0 ? 0 : 1;
    }

    if (strcmp(cmd, "serve") != 0 || port <= 0) {
        usage();
        return 2;
    }

    gz_index_t idx;
    memset(&idx, 0, sizeof(idx));
    if (load_index(gz_path, idx_path, pow2, &idx) != 0) {
        if (build_index(gz_path, idx_path, span_mb) != 0 ||
            load_index(gz_path, idx_path, pow2, &idx) != 0) {
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return 1; }
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sin.sin_addr) != 1) {
        fprintf(stderr, "gznbd: bad host %s\n", host);
        return 1;
    }
    if (bind(lfd, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        perror("bind");
        return 1;
    }
    if (listen(lfd, 8) != 0) {
        perror("listen");
        return 1;
    }

    if (do_daemon) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid > 0) return 0;
        setsid();
    }

    if (pidfile) {
        FILE *pf = fopen(pidfile, "w");
        if (pf) {
            fprintf(pf, "%ld\n", (long)getpid());
            fclose(pf);
        }
    }

    fprintf(stderr, "gznbd: serving %s on nbd://%s:%d (raw=%llu virt=%llu, %u pts)\n",
            gz_path, host, port, (unsigned long long)idx.raw_size,
            (unsigned long long)idx.virt_size, idx.npts);
    fflush(stderr);

    cache_slot_t cache[CACHE_SLOTS];
    memset(cache, 0, sizeof(cache));
    uint64_t lru_seq = 0;

    while (!g_stop) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        handle_client(cfd, &idx, cache, &lru_seq);
        close(cfd);
    }

    if (pidfile) unlink(pidfile);
    for (int i = 0; i < CACHE_SLOTS; i++) free(cache[i].data);
    free(idx.pts);
    close(lfd);
    close(idx.gz_fd);
    return 0;
}
