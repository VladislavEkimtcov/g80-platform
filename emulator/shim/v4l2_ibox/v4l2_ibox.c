#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <linux/videodev2.h>

#define FRAME_WIDTH 1280
#define FRAME_HEIGHT 720
#define FRAME_SIZE (FRAME_WIDTH * FRAME_HEIGHT * 4)
#define NUM_BUFFERS 4
#define TCP_PORT 5299

static int (*real_open)(const char *pathname, int flags, ...) = NULL;
static int (*real_open64)(const char *pathname, int flags, ...) = NULL;
static int (*real_ioctl)(int fd, unsigned long request, ...) = NULL;
static void* (*real_mmap)(void *addr, size_t length, int prot, int flags, int fd, off_t offset) = NULL;
static void* (*real_mmap64)(void *addr, size_t length, int prot, int flags, int fd, off64_t offset) = NULL;
static int (*real_munmap)(void *addr, size_t length) = NULL;
static int (*real_close)(int fd) = NULL;
static int (*real_dup)(int oldfd) = NULL;
static int (*real_poll)(struct pollfd *fds, nfds_t nfds, int timeout) = NULL;

static uint8_t is_ibox_fd[1024] = {0};
static uint8_t *buffers[NUM_BUFFERS] = {NULL};
static int buffer_queued[NUM_BUFFERS] = {0};
static int streaming = 0;
static uint8_t current_frame[FRAME_SIZE];
static pthread_mutex_t frame_lock = PTHREAD_MUTEX_INITIALIZER;
static int has_external_frame = 0;
static uint32_t frame_counter = 0;

static void init_real_funcs(void) {
    if (!real_open) real_open = dlsym(RTLD_NEXT, "open");
    if (!real_open64) real_open64 = dlsym(RTLD_NEXT, "open64");
    if (!real_ioctl) real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    if (!real_mmap) real_mmap = dlsym(RTLD_NEXT, "mmap");
    if (!real_mmap64) real_mmap64 = dlsym(RTLD_NEXT, "mmap64");
    if (!real_munmap) real_munmap = dlsym(RTLD_NEXT, "munmap");
    if (!real_close) real_close = dlsym(RTLD_NEXT, "close");
    if (!real_dup) real_dup = dlsym(RTLD_NEXT, "dup");
    if (!real_poll) real_poll = dlsym(RTLD_NEXT, "poll");
}

static void generate_standby_frame(uint8_t *dest, uint32_t count) {
    uint32_t *p = (uint32_t *)dest;
    uint32_t bg_color = 0xFF101216; // Dark automotive slate
    uint32_t grid_color = 0xFF1A1E24;
    uint32_t accent = 0xFF2A82E4; // Hyundai Genesis / AA Blue

    for (int y = 0; y < FRAME_HEIGHT; y++) {
        for (int x = 0; x < FRAME_WIDTH; x++) {
            if ((x % 64 == 0) || (y % 64 == 0)) {
                p[y * FRAME_WIDTH + x] = grid_color;
            } else {
                p[y * FRAME_WIDTH + x] = bg_color;
            }
        }
    }

    // Draw active animated pulsing bar at bottom
    int pulse_x = (count * 8) % (FRAME_WIDTH - 200);
    for (int y = FRAME_HEIGHT - 30; y < FRAME_HEIGHT - 20; y++) {
        for (int x = pulse_x; x < pulse_x + 200; x++) {
            p[y * FRAME_WIDTH + x] = accent;
        }
    }
}

static void *tcp_listener_thread(void *arg) {
    (void)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(TCP_PORT);
    sin.sin_addr.s_addr = INADDR_ANY;

    if (bind(srv, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        close(srv);
        return NULL;
    }

    listen(srv, 2);

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t clen = sizeof(client_addr);
        int client = accept(srv, (struct sockaddr *)&client_addr, &clen);
        if (client < 0) continue;

        uint8_t *chunk_buf = malloc(FRAME_SIZE);
        if (!chunk_buf) {
            close(client);
            continue;
        }

        while (1) {
            size_t total = 0;
            while (total < FRAME_SIZE) {
                ssize_t r = read(client, chunk_buf + total, FRAME_SIZE - total);
                if (r <= 0) break;
                total += r;
            }
            if (total != FRAME_SIZE) break;

            pthread_mutex_lock(&frame_lock);
            memcpy(current_frame, chunk_buf, FRAME_SIZE);
            has_external_frame = 1;
            pthread_mutex_unlock(&frame_lock);
        }

        free(chunk_buf);
        close(client);
    }
    return NULL;
}

/* Host frame feed: a raw disk the test bench attaches (`g80emu run --ibox`, second IDE disk).
 * The host writes frames into the backing file (emulator/ibox_feed.py); this thread reads them
 * with O_DIRECT so the guest page cache is bypassed. Layout: one 4096-byte header
 * { "G80IBOXF", u32 seq, u32 x, u32 y, u32 w, u32 h } followed at offset 4096 by w*h BGRX
 * pixels. seq is odd while the host is writing. The area outside x,y,w,h is black. */
#define FEED_MAGIC "G80IBOXF"
#define FEED_HDR 4096
struct feed_hdr { char magic[8]; uint32_t seq, x, y, w, h; };

/* "The screen is being shown" mark for the host: while the head unit is taking pictures from
 * this device (AppIBox in the foreground), a counter at FEED_MARK_OFF on the feed disk changes
 * twice a second. The host uses it to send touches to the picture's source only then
 * (androidauto/tools/aa_session.py). */
#define FEED_MARK "G80IBOXS"
#define FEED_MARK_OFF (6 << 20)
static volatile time_t last_dqbuf;

static int feed_open(void) {
    static const char *cand[] = { "/dev/sdb", "/dev/sdc", "/dev/sdd", "/dev/sde", NULL };
    void *hb;
    if (posix_memalign(&hb, 4096, FEED_HDR)) return -1;
    for (int i = 0; cand[i]; i++) {
        int fd = real_open(cand[i], O_RDWR | O_DIRECT);
        if (fd < 0) fd = real_open(cand[i], O_RDONLY | O_DIRECT);
        if (fd < 0) continue;
        if (pread(fd, hb, FEED_HDR, 0) == FEED_HDR && !memcmp(hb, FEED_MAGIC, 8)) { free(hb); return fd; }
        real_close(fd);
    }
    free(hb);
    return -1;
}

static void *disk_feed_thread(void *arg) {
    (void)arg;
    void *hb, *pb, *mb;
    if (posix_memalign(&hb, 4096, FEED_HDR) || posix_memalign(&pb, 4096, FRAME_SIZE) ||
        posix_memalign(&mb, 4096, 4096)) return NULL;
    int fd = -1;
    uint32_t last = 0, mark = 0, tick = 0;
    while (1) {
        if (fd < 0) { fd = feed_open(); if (fd < 0) { sleep(2); continue; } }
        usleep(40000);
        if (++tick % 12 == 0 && time(NULL) - last_dqbuf <= 1) {
            memset(mb, 0, 4096);
            memcpy(mb, FEED_MARK, 8);
            mark++;
            memcpy((char *)mb + 8, &mark, 4);
            if (pwrite(fd, mb, 4096, FEED_MARK_OFF) != 4096) { /* read-only disk: no mark */ }
        }
        if (!streaming) continue;
        struct feed_hdr h;
        if (pread(fd, hb, FEED_HDR, 0) != FEED_HDR) { real_close(fd); fd = -1; continue; }
        memcpy(&h, hb, sizeof h);
        if (memcmp(h.magic, FEED_MAGIC, 8) || (h.seq & 1) || h.seq == last || h.seq == 0) continue;
        if (h.w == 0 || h.h == 0 || h.x + h.w > FRAME_WIDTH || h.y + h.h > FRAME_HEIGHT) continue;
        size_t n = ((size_t)h.w * h.h * 4 + 4095) & ~(size_t)4095;
        if (pread(fd, pb, n, FEED_HDR) != (ssize_t)n) continue;
        struct feed_hdr h2;
        if (pread(fd, hb, FEED_HDR, 0) != FEED_HDR) continue;
        memcpy(&h2, hb, sizeof h2);
        if (h2.seq != h.seq) continue;              /* the host wrote meanwhile: torn frame */
        pthread_mutex_lock(&frame_lock);
        if (h.w != FRAME_WIDTH || h.h != FRAME_HEIGHT) memset(current_frame, 0, FRAME_SIZE);
        for (uint32_t r = 0; r < h.h; r++)
            memcpy(current_frame + ((size_t)(h.y + r) * FRAME_WIDTH + h.x) * 4,
                   (uint8_t *)pb + (size_t)r * h.w * 4, (size_t)h.w * 4);
        has_external_frame = 1;
        pthread_mutex_unlock(&frame_lock);
        last = h.seq;
    }
    return NULL;
}

__attribute__((constructor))
static void v4l2_ibox_init(void) {
    mkdir("/dev/video", 0755);
    mknod("/dev/video/ibox", S_IFCHR | 0666, makedev(81, 0));
    chmod("/dev/video/ibox", 0666);
    init_real_funcs();
    for (int i = 0; i < NUM_BUFFERS; i++) {
        buffers[i] = malloc(FRAME_SIZE);
        memset(buffers[i], 0, FRAME_SIZE);
    }
    pthread_t th;
    pthread_create(&th, NULL, tcp_listener_thread, NULL);
    pthread_detach(th);
    pthread_t th2;
    pthread_create(&th2, NULL, disk_feed_thread, NULL);
    pthread_detach(th2);
}

/* GStreamer's v4l2src stat()s the device path before opening it. /dev is rebuilt at every boot
 * and the apps do not run as root, so there is no node to find: answer for it here. */
static int fake_stat_mode(const char *path, mode_t *mode, dev_t *rdev) {
    if (!path || !strstr(path, "/dev/video/ibox")) return 0;
    *mode = S_IFCHR | 0666;
    *rdev = makedev(81, 0);
    return 1;
}

int __xstat(int ver, const char *path, struct stat *st) {
    static int (*real)(int, const char *, struct stat *);
    if (!real) real = dlsym(RTLD_NEXT, "__xstat");
    mode_t m; dev_t d;
    if (fake_stat_mode(path, &m, &d)) { memset(st, 0, sizeof *st); st->st_mode = m; st->st_rdev = d; st->st_nlink = 1; return 0; }
    return real(ver, path, st);
}

int __xstat64(int ver, const char *path, struct stat64 *st) {
    static int (*real)(int, const char *, struct stat64 *);
    if (!real) real = dlsym(RTLD_NEXT, "__xstat64");
    mode_t m; dev_t d;
    if (fake_stat_mode(path, &m, &d)) { memset(st, 0, sizeof *st); st->st_mode = m; st->st_rdev = d; st->st_nlink = 1; return 0; }
    return real(ver, path, st);
}

int open(const char *pathname, int flags, ...) {
    init_real_funcs();
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);

    if (strcmp(pathname, "/dev/video/ibox") == 0) {
        int fd = real_open("/dev/zero", O_RDWR);
        if (fd >= 0 && fd < 1024) {
            is_ibox_fd[fd] = 1;
        }
        return fd;
    }
    return real_open(pathname, flags, mode);
}

int open64(const char *pathname, int flags, ...) {
    init_real_funcs();
    va_list ap;
    va_start(ap, flags);
    mode_t mode = va_arg(ap, mode_t);
    va_end(ap);

    if (strcmp(pathname, "/dev/video/ibox") == 0) {
        int fd = real_open("/dev/zero", O_RDWR);
        if (fd >= 0 && fd < 1024) {
            is_ibox_fd[fd] = 1;
        }
        return fd;
    }
    if (!real_open64) real_open64 = dlsym(RTLD_NEXT, "open64");
    if (real_open64) return real_open64(pathname, flags, mode);
    return real_open(pathname, flags, mode);
}

int dup(int oldfd) {
    init_real_funcs();
    int newfd = real_dup(oldfd);
    if (oldfd >= 0 && oldfd < 1024 && is_ibox_fd[oldfd]) {
        if (newfd >= 0 && newfd < 1024) {
            is_ibox_fd[newfd] = 1;
        }
    }
    return newfd;
}

int close(int fd) {
    init_real_funcs();
    if (fd >= 0 && fd < 1024 && is_ibox_fd[fd]) {
        is_ibox_fd[fd] = 0;
        streaming = 0;
    }
    return real_close(fd);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    init_real_funcs();
    if (fd >= 0 && fd < 1024 && is_ibox_fd[fd]) {
        int idx = (int)(offset / FRAME_SIZE);
        if (idx >= 0 && idx < NUM_BUFFERS) {
            return buffers[idx];
        }
        errno = EINVAL;
        return MAP_FAILED;
    }
    return real_mmap(addr, length, prot, flags, fd, offset);
}

void *mmap64(void *addr, size_t length, int prot, int flags, int fd, off64_t offset) {
    init_real_funcs();
    if (fd >= 0 && fd < 1024 && is_ibox_fd[fd]) {
        int idx = (int)(offset / FRAME_SIZE);
        if (idx >= 0 && idx < NUM_BUFFERS) {
            return buffers[idx];
        }
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (!real_mmap64) real_mmap64 = dlsym(RTLD_NEXT, "mmap64");
    if (real_mmap64) return real_mmap64(addr, length, prot, flags, fd, offset);
    return MAP_FAILED;
}

int munmap(void *addr, size_t length) {
    init_real_funcs();
    for (int i = 0; i < NUM_BUFFERS; i++) {
        if (addr == buffers[i]) {
            return 0;
        }
    }
    if (!real_munmap) real_munmap = dlsym(RTLD_NEXT, "munmap");
    return real_munmap(addr, length);
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout) {
    init_real_funcs();
    for (nfds_t i = 0; i < nfds; i++) {
        if (fds[i].fd >= 0 && fds[i].fd < 1024 && is_ibox_fd[fds[i].fd]) {
            fds[i].revents = POLLIN | POLLRDNORM;
            return 1;
        }
    }
    return real_poll(fds, nfds, timeout);
}

int ioctl(int fd, unsigned long request, ...) {
    init_real_funcs();
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);

    if (fd < 0 || fd >= 1024 || !is_ibox_fd[fd]) {
        return real_ioctl(fd, request, arg);
    }

    switch (request) {
        case VIDIOC_QUERYCAP: {
            struct v4l2_capability *cap = (struct v4l2_capability *)arg;
            memset(cap, 0, sizeof(*cap));
            strncpy((char *)cap->driver, "ibox_v4l2", sizeof(cap->driver) - 1);
            strncpy((char *)cap->card, "Genesis G80 iBox E400", sizeof(cap->card) - 1);
            strncpy((char *)cap->bus_info, "platform:ibox", sizeof(cap->bus_info) - 1);
            cap->version = (2 << 16) | (6 << 8) | 37;
            cap->capabilities = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
            return 0;
        }

        case VIDIOC_ENUMINPUT: {
            struct v4l2_input *inp = (struct v4l2_input *)arg;
            if (inp->index > 0) {
                errno = EINVAL;
                return -1;
            }
            memset(inp, 0, sizeof(*inp));
            strncpy((char *)inp->name, "iBox LVDS Stream", sizeof(inp->name) - 1);
            inp->type = V4L2_INPUT_TYPE_CAMERA;
            return 0;
        }

        case VIDIOC_G_INPUT: {
            int *inp = (int *)arg;
            *inp = 0;
            return 0;
        }

        case VIDIOC_S_INPUT: {
            return 0;
        }

        case VIDIOC_ENUM_FMT: {
            struct v4l2_fmtdesc *fmt = (struct v4l2_fmtdesc *)arg;
            if (fmt->index > 0) {
                errno = EINVAL;
                return -1;
            }
            fmt->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            fmt->pixelformat = V4L2_PIX_FMT_RGB32;
            strncpy((char *)fmt->description, "32-bit ARGB", sizeof(fmt->description) - 1);
            return 0;
        }

        case VIDIOC_TRY_FMT:
        case VIDIOC_G_FMT:
        case VIDIOC_S_FMT: {
            struct v4l2_format *fmt = (struct v4l2_format *)arg;
            fmt->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            fmt->fmt.pix.width = FRAME_WIDTH;
            fmt->fmt.pix.height = FRAME_HEIGHT;
            fmt->fmt.pix.pixelformat = V4L2_PIX_FMT_RGB32;
            fmt->fmt.pix.field = V4L2_FIELD_NONE;
            fmt->fmt.pix.bytesperline = FRAME_WIDTH * 4;
            fmt->fmt.pix.sizeimage = FRAME_SIZE;
            return 0;
        }

        case VIDIOC_REQBUFS: {
            struct v4l2_requestbuffers *req = (struct v4l2_requestbuffers *)arg;
            req->count = NUM_BUFFERS;
            req->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            req->memory = V4L2_MEMORY_MMAP;
            return 0;
        }

        case VIDIOC_QUERYBUF: {
            struct v4l2_buffer *buf = (struct v4l2_buffer *)arg;
            if (buf->index >= NUM_BUFFERS) {
                errno = EINVAL;
                return -1;
            }
            buf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf->memory = V4L2_MEMORY_MMAP;
            buf->length = FRAME_SIZE;
            buf->m.offset = buf->index * FRAME_SIZE;
            buf->flags = V4L2_BUF_FLAG_MAPPED;
            return 0;
        }

        case VIDIOC_QBUF: {
            struct v4l2_buffer *buf = (struct v4l2_buffer *)arg;
            if (buf->index >= NUM_BUFFERS) {
                errno = EINVAL;
                return -1;
            }
            buf->flags |= V4L2_BUF_FLAG_QUEUED;
            buf->flags &= ~V4L2_BUF_FLAG_DONE;
            buffer_queued[buf->index] = 1;
            return 0;
        }

        case VIDIOC_DQBUF: {
            struct v4l2_buffer *buf = (struct v4l2_buffer *)arg;
            int chosen = -1;
            for (int i = 0; i < NUM_BUFFERS; i++) {
                if (buffer_queued[i]) {
                    chosen = i;
                    break;
                }
            }
            if (chosen < 0) chosen = 0;

            buffer_queued[chosen] = 0;
            buf->index = chosen;
            buf->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf->memory = V4L2_MEMORY_MMAP;
            buf->length = FRAME_SIZE;
            buf->bytesused = FRAME_SIZE;
            buf->flags = V4L2_BUF_FLAG_MAPPED | V4L2_BUF_FLAG_DONE;
            gettimeofday(&buf->timestamp, NULL);
            last_dqbuf = buf->timestamp.tv_sec;

            pthread_mutex_lock(&frame_lock);
            if (has_external_frame) {
                memcpy(buffers[chosen], current_frame, FRAME_SIZE);
            } else {
                generate_standby_frame(buffers[chosen], frame_counter++);
            }
            pthread_mutex_unlock(&frame_lock);

            // Throttle to ~30 FPS
            usleep(33000);
            return 0;
        }

        case VIDIOC_G_PARM:
        case VIDIOC_S_PARM: {
            struct v4l2_streamparm *parm = (struct v4l2_streamparm *)arg;
            if (parm->type != V4L2_BUF_TYPE_VIDEO_CAPTURE) {
                errno = EINVAL;
                return -1;
            }
            parm->parm.capture.capability = V4L2_CAP_TIMEPERFRAME;
            parm->parm.capture.capturemode = 0;
            parm->parm.capture.timeperframe.numerator = 1;
            parm->parm.capture.timeperframe.denominator = 30;
            return 0;
        }

        case VIDIOC_STREAMON: {
            streaming = 1;
            return 0;
        }

        case VIDIOC_STREAMOFF: {
            streaming = 0;
            return 0;
        }

        default:
            errno = ENOTTY;
            return -1;
    }
}
