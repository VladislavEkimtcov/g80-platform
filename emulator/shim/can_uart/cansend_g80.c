/*
 * cansend_g80 — tiny SocketCAN test tool for the emulated head unit (no can-utils on the unit).
 * Built on the Mac with apps/tools/toolchain.sh (xcc/xlink, i686, glibc 2.15); installed by
 * `g80emu can-install` as /usr/bin/cansend_g80 (SHIMS.md R14). Works on any Linux with a can0.
 *
 *   cansend_g80 [-i can0] send <id>#<hex>            one frame, e.g. 115#0011223344556677
 *   cansend_g80 [-i can0] send <id> <hex>            same, id and data as separate words
 *   cansend_g80 [-i can0] dump [-n N] [-t SEC] [-f ID[,ID...]]
 *                                                    print frames as "(epoch) can0 ID#HEX"
 *                                                    until N frames (default: forever) or SEC
 *                                                    seconds; -f keeps only those IDs (hex)
 *
 * id: up to 3 hex digits = 11-bit, more digits or a value > 7FF = 29-bit; data "R" = remote frame.
 * Exit: 0 ok; 1 dump timed out before N frames (or before any with -t and no -n); 2 usage/socket.
 */
#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <linux/can.h>
#include <linux/can/raw.h>

#ifndef PF_CAN
#define PF_CAN 29
#endif
#ifndef SOL_CAN_RAW
#define SOL_CAN_RAW (SOL_CAN_BASE + CAN_RAW)
#endif

static void usage(void) {
    fprintf(stderr, "usage: cansend_g80 [-i IF] send <id>#<hex> | send <id> <hex>\n"
                    "       cansend_g80 [-i IF] dump [-n N] [-t SEC] [-f ID[,ID...]]\n");
    exit(2);
}

static int open_can(const char *ifname) {
    int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) { perror("socket(PF_CAN)"); exit(2); }
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) { fprintf(stderr, "SIOCGIFINDEX %s: %s\n", ifname, strerror(errno)); exit(2); }
    struct sockaddr_can addr;
    memset(&addr, 0, sizeof addr);
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;
    if (bind(s, (struct sockaddr *)&addr, sizeof addr) < 0) { perror("bind"); exit(2); }
    return s;
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_frame(const char *idtxt, size_t idlen, const char *data, struct can_frame *f) {
    unsigned long id = 0;
    size_t i;
    memset(f, 0, sizeof *f);
    if (!idlen || idlen > 8) return -1;
    for (i = 0; i < idlen; i++) { int v = hexv(idtxt[i]); if (v < 0) return -1; id = (id << 4) | (unsigned)v; }
    f->can_id = (canid_t)id;
    if (idlen > 3 || id > CAN_SFF_MASK) f->can_id = (canid_t)((id & CAN_EFF_MASK) | CAN_EFF_FLAG);
    if (data && (data[0] == 'R' || data[0] == 'r') && data[1] == 0) { f->can_id |= CAN_RTR_FLAG; return 0; }
    int n = 0, half = 0;
    for (; data && *data; data++) {
        int v = hexv(*data);
        if (v < 0) { if (*data == '.' || *data == ' ' || *data == ':') continue; return -1; }
        if (n >= 8) return -1;
        if (!half) f->data[n] = (unsigned char)(v << 4); else f->data[n++] |= (unsigned char)v;
        half ^= 1;
    }
    if (half) return -1;
    f->can_dlc = (unsigned char)n;
    return 0;
}

static void print_frame(const char *ifname, const struct can_frame *f) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    char id[16];
    if (f->can_id & CAN_EFF_FLAG) snprintf(id, sizeof id, "%08X", f->can_id & CAN_EFF_MASK);
    else snprintf(id, sizeof id, "%03X", f->can_id & CAN_SFF_MASK);
    printf("(%ld.%06ld) %s %s#", (long)tv.tv_sec, (long)tv.tv_usec, ifname, id);
    if (f->can_id & CAN_RTR_FLAG) printf("R");
    else for (int i = 0; i < f->can_dlc && i < 8; i++) printf("%02X", f->data[i]);
    printf("\n");
    fflush(stdout);
}

int main(int argc, char **argv) {
    const char *ifname = "can0";
    int a = 1;
    if (a + 1 < argc && strcmp(argv[a], "-i") == 0) { ifname = argv[a + 1]; a += 2; }
    if (a >= argc) usage();

    if (strcmp(argv[a], "send") == 0) {
        struct can_frame f;
        const char *hash;
        if (a + 1 >= argc) usage();
        if ((hash = strchr(argv[a + 1], '#')) != NULL) {
            if (parse_frame(argv[a + 1], (size_t)(hash - argv[a + 1]), hash + 1, &f) < 0) usage();
        } else {
            if (parse_frame(argv[a + 1], strlen(argv[a + 1]), a + 2 < argc ? argv[a + 2] : "", &f) < 0) usage();
        }
        int s = open_can(ifname);
        if (write(s, &f, sizeof f) != (ssize_t)sizeof f) { fprintf(stderr, "write %s: %s\n", ifname, strerror(errno)); return 2; }
        print_frame(ifname, &f);
        return 0;
    }

    if (strcmp(argv[a], "dump") == 0) {
        long want = -1;
        double tmo = -1;
        canid_t filt[32];
        int nfilt = 0;
        for (a++; a < argc; a++) {
            if (strcmp(argv[a], "-n") == 0 && a + 1 < argc) want = atol(argv[++a]);
            else if (strcmp(argv[a], "-t") == 0 && a + 1 < argc) tmo = atof(argv[++a]);
            else if (strcmp(argv[a], "-f") == 0 && a + 1 < argc) {
                char *p = argv[++a];
                while (*p && nfilt < 32) {
                    char *e;
                    filt[nfilt++] = (canid_t)strtoul(p, &e, 16);
                    if (e == p) usage();
                    p = (*e == ',') ? e + 1 : e;
                }
            } else usage();
        }
        int s = open_can(ifname);
        struct timeval t0, now;
        gettimeofday(&t0, NULL);
        long got = 0;
        while (want < 0 || got < want) {
            int wait_ms = -1;
            if (tmo >= 0) {
                gettimeofday(&now, NULL);
                double left = tmo - ((now.tv_sec - t0.tv_sec) + (now.tv_usec - t0.tv_usec) / 1e6);
                if (left <= 0) break;
                wait_ms = (int)(left * 1000) + 1;
            }
            struct pollfd p = { s, POLLIN, 0 };
            int r = poll(&p, 1, wait_ms);
            if (r < 0) { if (errno == EINTR) continue; perror("poll"); return 2; }
            if (r == 0) continue;
            struct can_frame f;
            ssize_t n = read(s, &f, sizeof f);
            if (n < 0) {
                if (errno == ENETDOWN) { fprintf(stderr, "%s is down\n", ifname); continue; }
                perror("read"); return 2;
            }
            if (n != (ssize_t)sizeof f) continue;
            if (nfilt) {
                canid_t id = (f.can_id & CAN_EFF_FLAG) ? (f.can_id & CAN_EFF_MASK) : (f.can_id & CAN_SFF_MASK);
                int keep = 0;
                for (int i = 0; i < nfilt; i++) if (filt[i] == id) keep = 1;
                if (!keep) continue;
            }
            print_frame(ifname, &f);
            got++;
        }
        if (want >= 0) return got >= want ? 0 : 1;
        return got > 0 || tmo < 0 ? 0 : 1;
    }
    usage();
    return 2;
}
