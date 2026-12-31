/* upmix.c: stereo -> 5.1: transform, how alike left and right are in 32 bands, gains from that, synthesis. No network, no learned weights: nine
 * constants. The same sound, bit for bit, as mode CLASSIC of the g80-upmix prototype it was taken from (test.sh golden). */
#include "upmix.h"
#include "up_tables.h"
/* kc pc ks ps w0 x d0 uc us: the shape of the gains, fitted by g80-upmix (up/train.py) */
enum { UP_SPLIT = 12 };                              /* bands from here on are above 600 Hz */
static const float up_classic[9] = {
    1.723775119e-01f, 4.842745066e-01f, 8.500348330e-01f, 2.136320025e-01f, -3.257355392e-01f, -8.158019930e-02f, 1.022491157e-01f,
    1.680606842e+00f, 7.150061131e-01f};
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

enum { N = UP_N, HOP = UP_HOP, BINS = UP_BINS, NB = UP_NB };
#define AL __attribute__((aligned(16)))
#define G 0.70710678118654752f
#define EPS 1e-9f

struct upmix {
    void *raw;
    int mode, next, first;
    float w[N] AL;                                   /* sine window */
    float tw[2 * N] AL;                              /* twiddles of all radix-4 stages, re then im per vector */
    float hist[2][HOP] AL;
    float X[2][2][N] AL;                             /* spectra (re, im) x (L, R), only BINS used */
    float P[2][2][N] AL;                             /* of the frame before */
    float a[2][N] AL, b[2][N] AL;                    /* work */
    float ola[4][HOP] AL;                            /* second halves of the last frame: C, LFE, Ls, Rs */
    float g[8][BINS + 3] AL;
    float iw[BINS + 3] AL; short ib[BINS + 3];       /* gain interpolation */
    float sl[NB], sr[NB], sre[NB], sim[NB];
    float gc[2], gs[2];                              /* the wanted amounts, as factors of the gains */
};

#define ALIGNED(f) _Static_assert(offsetof(upmix, f) % 16 == 0, #f)
ALIGNED(X); ALIGNED(P); ALIGNED(a); ALIGNED(b); ALIGNED(ola); ALIGNED(w); ALIGNED(g);

/* ---- complex FFT of N = 2048 points, Stockham, radix 4 five times and radix 2 once, split re / im ---------------- */
static void fft(upmix *u, float (*x)[N], float (*y)[N])          /* x -> x, y is work */
{
    const float *tw = u->tw;
    float (*in)[N] = x, (*out)[N] = y;
    int s = 1, n = N;
    for (; n >= 4; n /= 4, s *= 4) {
        int m = n / 4;
        const float *xr = in[0], *xi = in[1]; float *yr = out[0], *yi = out[1];
        for (int p = 0; p < m; p++, tw += 6) {
            const float w1r = tw[0], w1i = tw[1], w2r = tw[2], w2i = tw[3], w3r = tw[4], w3i = tw[5];
            int q = 0;
#ifdef __SSE2__
            if (s >= 4) {
                const __m128 W1r = _mm_set1_ps(w1r), W1i = _mm_set1_ps(w1i), W2r = _mm_set1_ps(w2r), W2i = _mm_set1_ps(w2i), W3r = _mm_set1_ps(w3r), W3i = _mm_set1_ps(w3i);
                for (; q < s; q += 4) {
                    int i = s * p + q, o = 4 * s * p + q;
                    __m128 ar = _mm_load_ps(xr + i), ai = _mm_load_ps(xi + i), br = _mm_load_ps(xr + i + s * m), bi = _mm_load_ps(xi + i + s * m);
                    __m128 cr = _mm_load_ps(xr + i + 2 * s * m), ci = _mm_load_ps(xi + i + 2 * s * m), dr = _mm_load_ps(xr + i + 3 * s * m), di = _mm_load_ps(xi + i + 3 * s * m);
                    __m128 e = _mm_add_ps(ar, cr), f = _mm_add_ps(ai, ci), g = _mm_sub_ps(ar, cr), h = _mm_sub_ps(ai, ci);
                    __m128 j = _mm_add_ps(br, dr), k = _mm_add_ps(bi, di), l = _mm_sub_ps(br, dr), r = _mm_sub_ps(bi, di);
                    _mm_store_ps(yr + o, _mm_add_ps(e, j)); _mm_store_ps(yi + o, _mm_add_ps(f, k));
                    __m128 t = _mm_add_ps(g, r), v = _mm_sub_ps(h, l);
                    _mm_store_ps(yr + o + s, _mm_sub_ps(_mm_mul_ps(t, W1r), _mm_mul_ps(v, W1i))); _mm_store_ps(yi + o + s, _mm_add_ps(_mm_mul_ps(t, W1i), _mm_mul_ps(v, W1r)));
                    t = _mm_sub_ps(e, j); v = _mm_sub_ps(f, k);
                    _mm_store_ps(yr + o + 2 * s, _mm_sub_ps(_mm_mul_ps(t, W2r), _mm_mul_ps(v, W2i))); _mm_store_ps(yi + o + 2 * s, _mm_add_ps(_mm_mul_ps(t, W2i), _mm_mul_ps(v, W2r)));
                    t = _mm_sub_ps(g, r); v = _mm_add_ps(h, l);
                    _mm_store_ps(yr + o + 3 * s, _mm_sub_ps(_mm_mul_ps(t, W3r), _mm_mul_ps(v, W3i))); _mm_store_ps(yi + o + 3 * s, _mm_add_ps(_mm_mul_ps(t, W3i), _mm_mul_ps(v, W3r)));
                }
            }
#endif
            for (; q < s; q++) {
                int i = s * p + q, o = 4 * s * p + q;
                float ar = xr[i], ai = xi[i], br = xr[i + s * m], bi = xi[i + s * m], cr = xr[i + 2 * s * m], ci = xi[i + 2 * s * m], dr = xr[i + 3 * s * m], di = xi[i + 3 * s * m];
                float e = ar + cr, f = ai + ci, g = ar - cr, h = ai - ci, j = br + dr, k = bi + di, l = br - dr, r = bi - di, t, v;
                yr[o] = e + j; yi[o] = f + k;
                t = g + r; v = h - l; yr[o + s] = t * w1r - v * w1i; yi[o + s] = t * w1i + v * w1r;
                t = e - j; v = f - k; yr[o + 2 * s] = t * w2r - v * w2i; yi[o + 2 * s] = t * w2i + v * w2r;
                t = g - r; v = h + l; yr[o + 3 * s] = t * w3r - v * w3i; yi[o + 3 * s] = t * w3i + v * w3r;
            }
        }
        float (*z)[N] = in; in = out; out = z;
    }
    for (int q = 0; q < N / 2; q++) {                             /* n == 2; no twiddles; ends in x: five swaps, then this one */
        float ar = in[0][q], ai = in[1][q], br = in[0][q + N / 2], bi = in[1][q + N / 2];
        out[0][q] = ar + br; out[1][q] = ai + bi; out[0][q + N / 2] = ar - br; out[1][q + N / 2] = ai - bi;
    }
}

static void fft_init(upmix *u)
{
    float *tw = u->tw;
    for (int n = N; n >= 4; n /= 4)
        for (int p = 0; p < n / 4; p++)
            for (int k = 1; k <= 3; k++) { double a = -2 * M_PI * p * k / n; *tw++ = (float)cos(a); *tw++ = (float)sin(a); }
}

/* ---- analysis ---------------------------------------------------------------------------------------------------- */
static void analyse(upmix *u, float k[4][NB])
{
    float el[NB], er[NB], re[NB], im[NB];
    const float *lr = u->X[0][0], *li = u->X[0][1], *rr = u->X[1][0], *ri = u->X[1][1];
    for (int b = 0; b < NB; b++) {
        float a = 0, c = 0, d = 0, e = 0; int i = up_edge[b], n = up_edge[b + 1];
#ifdef __SSE2__
        __m128 A = _mm_setzero_ps(), C = A, D = A, E = A;
        for (; i + 4 <= n; i += 4) {
            __m128 x = _mm_loadu_ps(lr + i), y = _mm_loadu_ps(li + i), z = _mm_loadu_ps(rr + i), w = _mm_loadu_ps(ri + i);
            A = _mm_add_ps(A, _mm_add_ps(_mm_mul_ps(x, x), _mm_mul_ps(y, y))); C = _mm_add_ps(C, _mm_add_ps(_mm_mul_ps(z, z), _mm_mul_ps(w, w)));
            D = _mm_add_ps(D, _mm_add_ps(_mm_mul_ps(x, z), _mm_mul_ps(y, w))); E = _mm_add_ps(E, _mm_sub_ps(_mm_mul_ps(y, z), _mm_mul_ps(x, w)));
        }
        float t[4] AL;
        _mm_store_ps(t, A); a = t[0] + t[1] + t[2] + t[3]; _mm_store_ps(t, C); c = t[0] + t[1] + t[2] + t[3];
        _mm_store_ps(t, D); d = t[0] + t[1] + t[2] + t[3]; _mm_store_ps(t, E); e = t[0] + t[1] + t[2] + t[3];
#endif
        for (; i < n; i++) {
            a += lr[i] * lr[i] + li[i] * li[i]; c += rr[i] * rr[i] + ri[i] * ri[i];
            d += lr[i] * rr[i] + li[i] * ri[i]; e += li[i] * rr[i] - lr[i] * ri[i];
        }
        el[b] = a; er[b] = c; re[b] = d; im[b] = e;
    }
    const float A = u->first ? 0.f : 0.70f;
    const float *c = up_classic;              /* kc pc ks ps w0 x d0 uc us */
    for (int b = 0; b < NB; b++) {
        float l = u->sl[b] = A * u->sl[b] + (1 - A) * el[b], r = u->sr[b] = A * u->sr[b] + (1 - A) * er[b];
        float x = u->sre[b] = A * u->sre[b] + (1 - A) * re[b];
        float s = l + r, d = sqrtf(l * r) + EPS;
        float sim = 2 * x / (s + EPS), coh = x / d;
        sim = sim < 1e-4f ? 1e-4f : sim > 1 ? 1 : sim; coh = coh < -1 ? -1 : coh > 1 ? 1 : coh;
        float amb = 1 - coh, a; if (amb < 1e-4f) amb = 1e-4f;
        a = c[2] * powf(amb, c[3]);
        const int hi = b >= UP_SPLIT;
        k[0][b] = c[0] * powf(sim, c[1]) * u->gc[hi]; k[1][b] = (c[6] + 0.25f * a) * u->gs[hi]; k[2][b] = c[5] * k[1][b]; k[3][b] = c[4] + 0.75f * a;
        k[3][b] = k[3][b] < 0 ? 0 : k[3][b] * u->gs[hi];
    }
    u->first = 0;
}

/* ---- synthesis: two real signals per transform ------------------------------------------------------------------- */
/* a = spectrum of (p + j q), given p = a[0..BINS) and q = b[0..BINS): fills all N bins, swapped re / im so that the forward FFT inverts */
static void pack(float (*a)[N], float (*b)[N])
{
    float *ar = a[0], *ai = a[1], *br = b[0], *bi = b[1];
    ai[0] = ai[N / 2] = bi[0] = bi[N / 2] = 0;
    for (int k = 1; k < N / 2; k++) {
        float pr = ar[k], pi = ai[k], qr = br[k], qi = bi[k];
        ar[k] = pr - qi; ai[k] = pi + qr; ar[N - k] = pr + qi; ai[N - k] = qr - pi;
    }
    ai[0] = br[0]; ai[N / 2] = br[N / 2];
}

static void overlap(upmix *u, float (*a)[N], int c, float *o0, float *o1, float (*tmp)[N])
{
    /* inverse by the forward transform: IFFT(z) = swap(FFT(swap(z))) / N */
    float (*z)[N] = a; float sw[1]; (void)sw;
    for (int i = 0; i < N; i++) { float t = z[0][i]; z[0][i] = z[1][i]; z[1][i] = t; }
    fft(u, z, tmp);
    const float *p = z[1], *q = z[0], *w = u->w, s = 1.f / N;
    float *h0 = u->ola[c], *h1 = u->ola[c + 1];
    for (int i = 0; i < HOP; i++) {
        o0[i] = h0[i] + p[i] * w[i] * s; o1[i] = h1[i] + q[i] * w[i] * s;
        h0[i] = p[i + HOP] * w[i + HOP] * s; h1[i] = q[i + HOP] * w[i + HOP] * s;
    }
}

static void to_gains(int mode, float k[4][NB], float g[8][NB])
{
    static const signed char from[8] = {0, 0, 1, 2, 2, 1, 3, 3};
    for (int i = 0; i < 8; i++)
        for (int b = 0; b < NB; b++) g[i][b] = mode == UPMIX_OFF ? 0.f : k[from[i]][b];
}

void upmix_process_f(upmix *u, const float *in, float *const out[UPMIX_CH])
{
    float (*a)[N] = u->a, (*b)[N] = u->b;
    memcpy(u->P, u->X, sizeof u->P);
    for (int i = 0; i < HOP; i++) {
        float l = in[2 * i], r = in[2 * i + 1];
        a[0][i] = u->hist[0][i] * u->w[i]; a[1][i] = u->hist[1][i] * u->w[i];
        a[0][i + HOP] = l * u->w[i + HOP]; a[1][i + HOP] = r * u->w[i + HOP];
        out[UPMIX_FL][i] = u->hist[0][i]; out[UPMIX_FR][i] = u->hist[1][i];      /* the input, one block late */
        u->hist[0][i] = l; u->hist[1][i] = r;
    }
    fft(u, a, b);
    float (*L)[N] = u->X[0], (*R)[N] = u->X[1];
    L[0][0] = a[0][0]; R[0][0] = a[1][0]; L[0][N / 2] = a[0][N / 2]; R[0][N / 2] = a[1][N / 2];
    L[1][0] = R[1][0] = L[1][N / 2] = R[1][N / 2] = 0;
    for (int k = 1; k < N / 2; k++) {
        float r = a[0][k], i = a[1][k], s = a[0][N - k], t = a[1][N - k];
        L[0][k] = 0.5f * (r + s); L[1][k] = 0.5f * (i - t); R[0][k] = 0.5f * (i + t); R[1][k] = 0.5f * (s - r);
    }
    float k[4][NB], g[8][NB];
    analyse(u, k);
    u->mode = u->next;                                            /* overlap-add makes the change of gains a crossfade */
    to_gains(u->mode, k, g);
    for (int i = 0; i < 8; i++) {
        float *d = u->g[i]; const float *s = g[i];
        for (int n = 0; n < BINS; n++) { int j = u->ib[n]; d[n] = s[j] + u->iw[n] * (s[j + 1] - s[j]); }
    }
    const float lf = u->mode == UPMIX_OFF ? 0.f : 0.5f;
    /* C + j LFE */
    for (int c = 0; c < 2; c++) {
        const float *l = L[c], *r = R[c], *g0 = u->g[0], *g1 = u->g[1]; float *o = a[c];
        for (int n = 0; n < BINS; n++) o[n] = g0[n] * l[n] + g1[n] * r[n];
        memset(b[c], 0, sizeof b[c]);
        for (int n = 0; n < UP_LFE_BINS; n++) b[c][n] = lf * up_lfe[n] * (l[n] + r[n]);
    }
    pack(a, b); overlap(u, a, 0, out[UPMIX_FC], out[UPMIX_LFE], b);
    /* Ls + j Rs */
    for (int s = 0; s < 2; s++) {
        float (*o)[N] = s ? b : a; const float *g0 = u->g[2 + 2 * s], *g1 = u->g[3 + 2 * s], *gw = u->g[6 + s];
        const float *pr = s ? up_phR_re : up_phL_re, *pi = s ? up_phR_im : up_phL_im, *xr = u->P[s][0], *xi = u->P[s][1];
        for (int n = 0; n < BINS; n++) {
            o[0][n] = g0[n] * L[0][n] + g1[n] * R[0][n] + gw[n] * (xr[n] * pr[n] - xi[n] * pi[n]);
            o[1][n] = g0[n] * L[1][n] + g1[n] * R[1][n] + gw[n] * (xr[n] * pi[n] + xi[n] * pr[n]);
        }
    }
    pack(a, b); overlap(u, a, 2, out[UPMIX_SL], out[UPMIX_SR], b);
    for (int i = 0; i < HOP; i++) {
        out[UPMIX_FL][i] -= G * (out[UPMIX_FC][i] + out[UPMIX_SL][i]);
        out[UPMIX_FR][i] -= G * (out[UPMIX_FC][i] + out[UPMIX_SR][i]);
    }
}

static void fresh(upmix *u)
{
    memset(u->hist, 0, sizeof u->hist); memset(u->X, 0, sizeof u->X); memset(u->ola, 0, sizeof u->ola);
    memset(u->sl, 0, sizeof u->sl); memset(u->sr, 0, sizeof u->sr); memset(u->sre, 0, sizeof u->sre); memset(u->sim, 0, sizeof u->sim);
    u->first = 1;
}

upmix *upmix_open(void)
{
    void *raw = calloc(1, sizeof(upmix) + 15);
    if (!raw) return NULL;
    upmix *u = (upmix *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    u->raw = raw; u->mode = u->next = UPMIX_OFF;
    for (int i = 0; i < N; i++) u->w[i] = (float)sin(M_PI * (i + 0.5) / N);
    fft_init(u);
    for (int k = 0; k < BINS; k++) {
        float c0 = 0, c1 = 1; int j = 0;
        for (; j < NB - 2 && k >= (up_edge[j + 1] + up_edge[j + 2] - 1) / 2.0f; j++) {}
        c0 = (up_edge[j] + up_edge[j + 1] - 1) / 2.0f; c1 = (up_edge[j + 1] + up_edge[j + 2] - 1) / 2.0f;
        float v = (k - c0) / (c1 - c0); u->ib[k] = (short)j; u->iw[k] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    { static const float house[4] = UPMIX_HOUSE; upmix_set_amounts(u, house); }
    fresh(u);
    return u;
}

void upmix_set_mode(upmix *u, int mode) { u->next = mode; }
void upmix_set_amounts(upmix *u, const float db[4])
{
    for (int i = 0; i < 4; i++) {
        float v = db[i] < -30 ? -30 : db[i] > 6 ? 6 : db[i];
        *(i < 2 ? &u->gc[i] : &u->gs[i - 2]) = powf(10.f, up_classic[i < 2 ? 7 : 8] * (v + 10) / 20);
    }
}
void upmix_close(upmix *u) { if (u) free(u->raw); }
