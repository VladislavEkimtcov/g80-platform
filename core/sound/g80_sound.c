/* g80-sound: the player for stereo music that follows the driver's choice in the car's Surround Sound screen (spec 30 section 14).
 *
 *   an app's stereo, S16_LE 48 kHz --stdin--> g80-sound --S16_LE--> aplay                                     Car Surround, All Speakers
 *                                             g80-sound --6 floats--> the unit's AC-3 encoder --> IEC 61937 --> aplay       the others
 *
 * It takes the place of `aplay -D hw:0,1 -t raw -f S16_LE -r 48000 -c 2`: same input, ends when the input ends, same exit code when the
 * device cannot be opened. It decides nothing about who may play: the app has asked the launcher before (spec 30 section 11).
 * The choice: the car's own switch (Settings' database) on = Car Surround, else what core/settings/SurroundPane.qml kept. No database, no
 * entry, no sqlite, no encoder: plain stereo, as without this program.
 *
 * Threads: main reads, upmixes, feeds; one makes bursts out of the encoder's frames; one looks at the choice. The sound card is the clock. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "upmix.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

enum { FRAME = 1792, BURST = 6144, IN_BYTES = UPMIX_BLOCK * 4, START_MS = 6000 };
enum { CAR, ALL, FRONT, DRY, HOUSE, CHOICES };
static const struct { const char *id; int mode; float amount[4], gain; } C[CHOICES] = {      /* gain: equally loud at the seat (docs/63 section 6) */
    {"car", 0, {0}, 1}, {"all", 0, {0}, 1},
    {"front", UPMIX_OFF, UPMIX_HOUSE, 1.f}, {"dry", UPMIX_ON, {-9, -9, -14, -14}, 1.16f}, {"house", UPMIX_ON, UPMIX_HOUSE, 1.10f},
};
static const char *db_choice = "/home/meego/.local/share/data/QML/OfflineStorage/Databases/949b41ea9f3e470936a9b1c0051cf2b0.sqlite";
static const char *db_car = "/app/data/app_settings/SettingsScreenSettings.db";
static const char *no_enc = "/tmp/g80-sound.noenc";       /* the encoder failed since the start of the unit: do not wait for it again */
static const char *dev = "hw:0,1", *p_aplay = "aplay", *p_gst = "gst-launch-0.10";
static volatile int choice = CAR, enc_dead, play_dead;
static volatile unsigned frames;                          /* from the encoder */

static int64_t ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
#define say(...) (fprintf(stderr, "g80-sound: " __VA_ARGS__), fputc('\n', stderr))

/* ---- the choice ------------------------------------------------------------------------------------------------------------ */
typedef struct { int (*open)(const char *, void **, int, const char *); int (*close)(void *); int (*prep)(void *, const char *, int, void **, const char **);
                 int (*step)(void *); const void *(*blob)(void *, int); int (*bytes)(void *, int); int (*fin)(void *); int (*busy)(void *, int); } sql;
static sql Q;

static int sql_load(void)
{
    void *h = dlopen("libsqlite3.so.0", RTLD_NOW);
    if (!h) h = dlopen("libsqlite3.dylib", RTLD_NOW);
    if (!h) return 0;
#define F(f, n) (*(void **)&Q.f = dlsym(h, "sqlite3_" n))
    return F(open, "open_v2") && F(close, "close") && F(prep, "prepare_v2") && F(step, "step") && F(blob, "column_blob") && F(bytes, "column_bytes") &&
           F(fin, "finalize") && F(busy, "busy_timeout");
}

/* one value; its length, 0 = no such file or entry, -1 = ask again (somebody writes) */
static int ask(const char *path, const char *q, char *out, int n)
{
    void *d = NULL, *s = NULL;
    int rc = access(path, R_OK) ? 0 : -1;
    if (rc < 0 && Q.open(path, &d, 1 /* read only */, NULL) == 0) {
        Q.busy(d, 200);
        int e = Q.prep(d, q, -1, &s, NULL);
        if (e == 1) rc = 0;                                                  /* no such table */
        else if (e == 0) {
            e = Q.step(s);
            if (e == 101) rc = 0;
            else if (e == 100) { const void *b = Q.blob(s, 0); rc = Q.bytes(s, 0); rc = !b ? 0 : rc < n ? rc : n; if (rc) memcpy(out, b, (size_t)rc); }
        }
    }
    if (s) Q.fin(s);
    if (d) Q.close(d);
    return rc;
}

static int look(void)                                     /* 0: somebody is writing, ask again */
{
    char v[16];
    int n = ask(db_car, "SELECT value FROM settings_screen_app WHERE key='mSoundSurround'", v, sizeof v), c = ALL;
    if (n < 0) return 0;
    if (n > 0 && v[0] != 0 && v[0] != '0') c = CAR;
    else {
        if ((n = ask(db_choice, "SELECT v FROM c WHERE k='choice'", v, sizeof v)) < 0) return 0;
        for (int i = FRONT; i < CHOICES; i++) if ((int)strlen(C[i].id) == n && !memcmp(C[i].id, v, (size_t)n)) c = i;
    }
    if (c != choice) { choice = c; say("choice %s", C[c].id); }
    return 1;
}

#ifdef __APPLE__
#define NSEC(s) (s).st_mtimespec.tv_nsec
#else
#define NSEC(s) (s).st_mtim.tv_nsec                        /* two turns of the wheel fit into one second */
#endif
static void *looker(void *arg)
{
    struct stat o[2], s[2];
    (void)arg; memset(o, 0, sizeof o);
    for (unsigned n = 1;; n++) {
        usleep(300000);
        memset(s, 0, sizeof s);
        if (stat(db_car, &s[0])) s[0].st_ino = 0;
        if (stat(db_choice, &s[1])) s[1].st_ino = 0;
        int same = n % 10 != 0;                            /* every 3 s in any case: the clock of the unit jumps */
        for (int i = 0; i < 2; i++) same &= s[i].st_mtime == o[i].st_mtime && NSEC(s[i]) == NSEC(o[i]) && s[i].st_ino == o[i].st_ino && s[i].st_size == o[i].st_size;
        if (same) continue;
        if (look()) memcpy(o, s, sizeof o);
    }
    return NULL;
}

/* ---- processes and pipes ------------------------------------------------------------------------------------------------------ */
static void pipe_new(int p[2], int size)
{
    if (pipe(p)) { say("pipe: %s", strerror(errno)); exit(126); }
    for (int i = 0; i < 2; i++) fcntl(p[i], F_SETFD, FD_CLOEXEC);
#ifdef F_SETPIPE_SZ
    fcntl(p[1], F_SETPIPE_SZ, size);
#endif
    (void)size;
}

static pid_t start(char *const argv[], int in, int out)
{
    pid_t me = getpid(), pid = fork();
    if (pid == 0) {
        dup2(in, 0);
        if (out < 0) out = open("/dev/null", O_WRONLY);
        dup2(out, 1);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL);                 /* killed with us: the device is free at once */
#endif
        if (getppid() != me) _exit(1);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

/* its exit code; -1: still there after `wait` ms, and killed */
static int reap(pid_t pid, int wait)
{
    int st;
    if (pid <= 0) return 126;
    for (int64_t end = ms() + wait;; usleep(5000)) {
        if (waitpid(pid, &st, WNOHANG) == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        if (ms() > end) break;
    }
    kill(pid, SIGKILL);
    for (int64_t end = ms() + 200; ms() < end; usleep(5000)) if (waitpid(pid, &st, WNOHANG) == pid) break;
    return -1;
}

static int read_all(int fd, void *b, int n)               /* bytes; less than n only at the end */
{
    int k = 0;
    while (k < n) { ssize_t r = read(fd, (char *)b + k, (size_t)(n - k)); if (r > 0) k += (int)r; else if (r == 0 || errno != EINTR) break; }
    return k;
}

/* 0; -1: the reader is gone; -2: it took nothing until `until` (0 = no limit) while *moved stayed 0 */
static int write_all(int fd, const void *b, int n, int64_t until, volatile unsigned *moved)
{
    const char *p = b;
    while (n > 0) {
        struct pollfd f = {fd, POLLOUT, 0};
        int r = poll(&f, 1, 200);
        if (r < 0 && errno != EINTR) return -1;
        if (r <= 0) { if (until && !*moved && ms() > until) return -2; continue; }
        if (f.revents & (POLLERR | POLLNVAL)) return -1;
        ssize_t k = write(fd, p, (size_t)(n < 4096 ? n : 4096));          /* 4096 always fits when poll says so: never stuck in write() */
        if (k > 0) { p += k; n -= (int)k; }
        else if (k < 0 && errno != EINTR && errno != EAGAIN) return -1;
    }
    return 0;
}

/* ---- the way out --------------------------------------------------------------------------------------------------------------- */
static struct { int five1, to_play, to_enc, from_enc; pid_t play, enc; pthread_t t; int64_t t0; } W;

/* AC-3 frames -> bursts for S/PDIF: F872 4E1F, type, length in bits, the frame as big-endian words, zeros up to 1536 stereo frames */
static void *burster(void *arg)
{
    static uint8_t f[FRAME]; static uint8_t o[BURST];
    (void)arg;
    while (read_all(W.from_enc, f, FRAME) == FRAME) {
        if (f[0] != 0x0b || f[1] != 0x77 || (f[4] & 0xFE) != 30) { say("not a 448 kbit/s AC-3 frame"); break; }    /* 48 kHz, 1792 bytes */
        const uint8_t h[8] = {0x72, 0xF8, 0x1F, 0x4E, 1, f[5] & 7, (FRAME * 8) & 255, (FRAME * 8) >> 8};
        memcpy(o, h, 8);
        for (int i = 0; i < FRAME; i += 2) { o[8 + i] = f[i + 1]; o[9 + i] = f[i]; }
        if (write_all(W.to_play, o, BURST, 0, NULL)) { play_dead = 1; break; }
        frames++;
    }
    enc_dead = 1;
    close(W.from_enc);                                     /* an encoder that still writes ends, and so does our write to it */
    return NULL;
}

static void way_open(int five1)
{
    int p[2], q[2];
    char *play[] = {(char *)p_aplay, "-q", "-D", (char *)dev, "-t", "raw", "-f", "S16_LE", "-r", "48000", "-c", "2", "--buffer-time=120000", "--period-time=20000", NULL};
    char *enc[] = {(char *)p_gst, "-q", "fdsrc", "fd=0", "blocksize=24576", "!", "audio/x-raw-float,rate=48000,channels=6,width=32,endianness=1234", "!",
                   "ffenc_ac3", "bitrate=448000", "!", "fdsink", "fd=1", "sync=false", NULL};
    memset(&W, 0, sizeof W); W.five1 = five1; W.t0 = ms();
    enc_dead = play_dead = 0; frames = 0;
    pipe_new(p, five1 ? 8192 : 4096); W.play = start(play, p[0], -1); close(p[0]); W.to_play = p[1];
    if (five1) {
        pipe_new(p, 32768); pipe_new(q, 4096);
        W.enc = start(enc, p[0], q[1]); close(p[0]); close(q[1]); W.to_enc = p[1]; W.from_enc = q[0];
        if (pthread_create(&W.t, NULL, burster, NULL)) { say("no thread"); exit(126); }
    }
}

/* the end of the input for everybody; plays what is on the way. The player's exit code. */
static int way_close(void)
{
    if (W.five1) {
        close(W.to_enc);
        pthread_join(W.t, NULL);
        reap(W.enc, 100);
    }
    close(W.to_play);
    return reap(W.play, 1000);
}

/* ---- main ------------------------------------------------------------------------------------------------------------------------ */
static upmix *U;

static int send51(const int16_t *in, int c)
{
    if (enc_dead) return -1;                               /* it may go on reading, but nothing good comes out */
    static float x[2 * UPMIX_BLOCK], y[UPMIX_CH][UPMIX_BLOCK] __attribute__((aligned(16))), o[UPMIX_BLOCK * UPMIX_CH], gain = 1;
    float *const p[UPMIX_CH] = {y[0], y[1], y[2], y[3], y[4], y[5]};
    for (int i = 0; i < 2 * UPMIX_BLOCK; i++) x[i] = in[i] * (1 / 32768.f);
    upmix_set_mode(U, C[c].mode); upmix_set_amounts(U, C[c].amount);
    upmix_process_f(U, x, p);
    float g = gain, d = (C[c].gain - gain) / UPMIX_BLOCK;
    for (int i = 0; i < UPMIX_BLOCK; i++, g += d)
        for (int k = 0; k < UPMIX_CH; k++) { float v = y[k][i] * g; o[UPMIX_CH * i + k] = v > 1 ? 1 : v < -1 ? -1 : v; }
    gain = C[c].gain;
    return write_all(W.to_enc, o, sizeof o, W.t0 + START_MS, &frames);
}

int main(int argc, char **argv)
{
    static int16_t in[2 * UPMIX_BLOCK];
    pthread_t t;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "-D")) dev = argv[i + 1];
        else if (!strcmp(argv[i], "--choice")) db_choice = argv[i + 1];
        else if (!strcmp(argv[i], "--car")) db_car = argv[i + 1];
        else if (!strcmp(argv[i], "--noenc")) no_enc = argv[i + 1];
        else if (!strcmp(argv[i], "--aplay")) p_aplay = argv[i + 1];
        else if (!strcmp(argv[i], "--gst")) p_gst = argv[i + 1];
        else { say("unknown option %s", argv[i]); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    if (sql_load()) { look(); pthread_create(&t, NULL, looker, NULL); }
    else say("no sqlite: Car Surround");
    int can51 = access(no_enc, F_OK) != 0 && (U = upmix_open()) != NULL, n;
    say("start, choice %s%s", C[choice].id, can51 ? "" : ", stereo only");
    way_open(can51 && choice >= FRONT);
    while ((n = read_all(0, in, IN_BYTES)) > 0) {
        int c = choice, five1 = can51 && c >= FRONT, e;
        memset((char *)in + n, 0, (size_t)(IN_BYTES - n));
        if (five1 != W.five1) { way_close(); way_open(five1); }            /* the amplifier has to lock again anyway */
        e = five1 ? send51(in, c) : write_all(W.to_play, in, n & ~3, 0, NULL);
        if (e && five1 && !play_dead) {                                      /* the encoder, not the device: stereo until the unit starts again */
            say("the encoder %s: stereo", e == -2 ? "gives nothing" : "ended");
            kill(W.enc, SIGKILL);
            way_close(); can51 = 0;
            int m = open(no_enc, O_CREAT | O_WRONLY, 0644); if (m >= 0) close(m);
            way_open(0);
            e = write_all(W.to_play, in, n & ~3, 0, NULL);
        }
        if (e) { int rc = way_close(); say("the player ended: %d", rc); return rc > 0 ? rc : 1; }
    }
    if (W.five1) { memset(in, 0, sizeof in); for (int i = 0; i < 3; i++) if (send51(in, choice >= FRONT ? choice : FRONT)) break; }   /* what is still inside */
    n = way_close();
    return n < 0 ? 137 : n;
}
