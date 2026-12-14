/*
 * ibox_framed.c — In-guest Framebuffer Streaming Daemon for G80 iBox ECU
 *
 * Reads 1280x720 32-bpp BGRX raw frames from /dev/graphics/fb0 (or /dev/fb0)
 * and streams them across TCP to the DIS Head Unit (port 5299, libv4l2_ibox.so)
 * rate-limited to 30 FPS (or user-specified rate).
 *
 * Frame dimensions: 1280 x 720 x 4 bytes = 3,686,400 bytes per frame.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/time.h>

#ifdef __linux__
#include <sys/ioctl.h>
#include <linux/fb.h>
#endif

#define FRAME_WIDTH       1280
#define FRAME_HEIGHT      720
#define BYTES_PER_PIXEL   4
#define FRAME_SIZE        (FRAME_WIDTH * FRAME_HEIGHT * BYTES_PER_PIXEL) /* 3,686,400 bytes */

#define DEFAULT_HOST      "172.16.0.100"
#define DEFAULT_PORT      5299
#define DEFAULT_FB_DEV    "/dev/graphics/fb0"
#define FALLBACK_FB_DEV   "/dev/fb0"
#define DEFAULT_FPS       30

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static uint64_t get_time_ns(void) {
    struct timespec ts;
#ifdef CLOCK_MONOTONIC
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    ts.tv_sec = tv.tv_sec;
    ts.tv_nsec = tv.tv_usec * 1000;
#endif
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void sleep_ns(uint64_t ns) {
    if (ns == 0) return;
    struct timespec req;
    req.tv_sec = (time_t)(ns / 1000000000ULL);
    req.tv_nsec = (long)(ns % 1000000000ULL);
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
        if (!g_running) break;
    }
}

/* Synthetic test frame generator (used in test mode or if fb device unavailable) */
static void generate_test_pattern(uint8_t *dest, uint32_t frame_index) {
    uint32_t *p = (uint32_t *)dest;
    uint32_t bg_color = 0xFF141820;    /* Dark Genesis Slate (BGRX) */
    uint32_t grid_color = 0xFF242A36;
    uint32_t accent_color = 0xFF2A82E4;  /* Genesis / AA Blue */

    for (int y = 0; y < FRAME_HEIGHT; y++) {
        for (int x = 0; x < FRAME_WIDTH; x++) {
            if ((x % 64 == 0) || (y % 64 == 0)) {
                p[y * FRAME_WIDTH + x] = grid_color;
            } else {
                p[y * FRAME_WIDTH + x] = bg_color;
            }
        }
    }

    /* Animated horizontal sweep indicator */
    int bar_width = 160;
    int bar_height = 16;
    int sweep_x = (int)((frame_index * 12) % (FRAME_WIDTH - bar_width));
    int bar_y = FRAME_HEIGHT - 40;

    for (int y = bar_y; y < bar_y + bar_height && y < FRAME_HEIGHT; y++) {
        for (int x = sweep_x; x < sweep_x + bar_width && x < FRAME_WIDTH; x++) {
            p[y * FRAME_WIDTH + x] = accent_color;
        }
    }
}

static int open_framebuffer(const char *preferred_path, bool *is_test) {
    int fd = -1;
    if (preferred_path && strlen(preferred_path) > 0) {
        fd = open(preferred_path, O_RDONLY);
        if (fd >= 0) {
            *is_test = false;
            return fd;
        }
    }

    /* Try default android path */
    fd = open(DEFAULT_FB_DEV, O_RDONLY);
    if (fd >= 0) {
        *is_test = false;
        return fd;
    }

    /* Try fallback standard linux path */
    fd = open(FALLBACK_FB_DEV, O_RDONLY);
    if (fd >= 0) {
        *is_test = false;
        return fd;
    }

    *is_test = true;
    return -1;
}

static int connect_to_sink(const char *host, int port) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        return -1;
    }

    int opt = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &sin.sin_addr) <= 0) {
        close(sock);
        return -1;
    }

    if (connect(sock, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        close(sock);
        return -1;
    }

    return sock;
}

static ssize_t send_exact(int sock, const uint8_t *buf, size_t len) {
    size_t total = 0;
    while (total < len && g_running) {
        ssize_t n = send(sock, buf + total, len - total, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                continue;
            }
            return -1;
        }
        total += (size_t)n;
    }
    return (ssize_t)total;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n", prog);
    printf("Options:\n");
    printf("  -h, --host <ip>       Head Unit TCP sink IP (default: %s)\n", DEFAULT_HOST);
    printf("  -p, --port <port>     Head Unit TCP sink port (default: %d)\n", DEFAULT_PORT);
    printf("  -d, --device <path>   Framebuffer device (default: %s)\n", DEFAULT_FB_DEV);
    printf("  -f, --fps <rate>      Target frames per second (default: %d)\n", DEFAULT_FPS);
    printf("  -t, --test            Force synthetic test pattern mode\n");
    printf("  -c, --count <n>       Send N frames and exit (default: 0 = infinite)\n");
    printf("  -v, --verbose         Verbose logging\n");
    printf("  --help                Show this help message\n");
}

int main(int argc, char **argv) {
    const char *host = DEFAULT_HOST;
    int port = DEFAULT_PORT;
    const char *fb_dev = DEFAULT_FB_DEV;
    int target_fps = DEFAULT_FPS;
    bool force_test = false;
    uint32_t max_count = 0;
    bool verbose = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--host")) {
            if (++i < argc) host = argv[i];
        } else if (!strcmp(argv[i], "-p") || !strcmp(argv[i], "--port")) {
            if (++i < argc) port = atoi(argv[i]);
        } else if (!strcmp(argv[i], "-d") || !strcmp(argv[i], "--device")) {
            if (++i < argc) fb_dev = argv[i];
        } else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--fps")) {
            if (++i < argc) target_fps = atoi(argv[i]);
        } else if (!strcmp(argv[i], "-t") || !strcmp(argv[i], "--test")) {
            force_test = true;
        } else if (!strcmp(argv[i], "-c") || !strcmp(argv[i], "--count")) {
            if (++i < argc) max_count = (uint32_t)atoi(argv[i]);
        } else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) {
            verbose = true;
        } else if (!strcmp(argv[i], "--help")) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (target_fps <= 0 || target_fps > 120) target_fps = DEFAULT_FPS;
    uint64_t frame_interval_ns = 1000000000ULL / (uint64_t)target_fps;

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    uint8_t *frame_buffer = malloc(FRAME_SIZE);
    if (!frame_buffer) {
        fprintf(stderr, "Failed to allocate %d bytes for frame buffer\n", FRAME_SIZE);
        return 1;
    }

    bool is_test = force_test;
    int fb_fd = -1;
    if (!force_test) {
        fb_fd = open_framebuffer(fb_dev, &is_test);
        if (fb_fd >= 0) {
            if (verbose) printf("[ibox_framed] Opened framebuffer: %s\n", fb_dev);
        } else {
            if (verbose) printf("[ibox_framed] Framebuffer not accessible, using test pattern generator\n");
            is_test = true;
        }
    } else {
        if (verbose) printf("[ibox_framed] Forced test pattern generator mode\n");
    }

    if (verbose) {
        printf("[ibox_framed] Target: %s:%d | Rate: %d FPS | Frame Size: %d bytes\n",
               host, port, target_fps, FRAME_SIZE);
    }

    uint32_t frame_count = 0;
    while (g_running) {
        int sock = connect_to_sink(host, port);
        if (sock < 0) {
            if (verbose) {
                printf("[ibox_framed] Connect failed to %s:%d, retrying in 1s...\n", host, port);
            }
            sleep_ns(1000000000ULL);
            continue;
        }

        if (verbose) {
            printf("[ibox_framed] Connected to Head Unit sink at %s:%d\n", host, port);
        }

        while (g_running) {
            uint64_t t_start = get_time_ns();

            if (is_test) {
                generate_test_pattern(frame_buffer, frame_count);
            } else {
                off_t off = lseek(fb_fd, 0, SEEK_SET);
                if (off == (off_t)-1) {
                    generate_test_pattern(frame_buffer, frame_count);
                } else {
                    size_t read_bytes = 0;
                    while (read_bytes < FRAME_SIZE && g_running) {
                        ssize_t r = read(fb_fd, frame_buffer + read_bytes, FRAME_SIZE - read_bytes);
                        if (r <= 0) break;
                        read_bytes += (size_t)r;
                    }
                    if (read_bytes < FRAME_SIZE) {
                        generate_test_pattern(frame_buffer, frame_count);
                    }
                }
            }

            ssize_t sent = send_exact(sock, frame_buffer, FRAME_SIZE);
            if (sent < (ssize_t)FRAME_SIZE) {
                if (verbose) printf("[ibox_framed] Send failure (sent %zd), reconnecting...\n", sent);
                break;
            }

            frame_count++;
            if (max_count > 0 && frame_count >= max_count) {
                g_running = 0;
                break;
            }

            uint64_t t_elapsed = get_time_ns() - t_start;
            if (t_elapsed < frame_interval_ns) {
                sleep_ns(frame_interval_ns - t_elapsed);
            }
        }

        close(sock);
    }

    if (fb_fd >= 0) close(fb_fd);
    free(frame_buffer);

    if (verbose) printf("[ibox_framed] Exiting cleanly after %u frames.\n", frame_count);
    return 0;
}
