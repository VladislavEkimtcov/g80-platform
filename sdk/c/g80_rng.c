/* g80_rng: bit-exact port of CPython 3 random.Random (see g80_rng.h). MT19937 reference code by
 * Makoto Matsumoto and Takuji Nishimura (BSD), as used by CPython's _randommodule.c. */
#include "g80_rng.h"

#include <string.h>

#define N 624
#define M 397
#define MATRIX_A 0x9908b0dfU
#define UPPER_MASK 0x80000000U
#define LOWER_MASK 0x7fffffffU

static void init_genrand(g80_rng *r, uint32_t s)
{
    int mti;
    r->mt[0] = s;
    for (mti = 1; mti < N; mti++)
        r->mt[mti] = (1812433253U * (r->mt[mti - 1] ^ (r->mt[mti - 1] >> 30)) + (uint32_t)mti);
    r->mti = mti;
}

static void init_by_array(g80_rng *r, const uint32_t *key, size_t key_length)
{
    size_t i = 1, j = 0, k;
    init_genrand(r, 19650218U);
    k = (N > key_length ? N : key_length);
    for (; k; k--) {
        r->mt[i] = (r->mt[i] ^ ((r->mt[i - 1] ^ (r->mt[i - 1] >> 30)) * 1664525U)) + key[j] + (uint32_t)j;
        i++;
        j++;
        if (i >= N) { r->mt[0] = r->mt[N - 1]; i = 1; }
        if (j >= key_length) j = 0;
    }
    for (k = N - 1; k; k--) {
        r->mt[i] = (r->mt[i] ^ ((r->mt[i - 1] ^ (r->mt[i - 1] >> 30)) * 1566083941U)) - (uint32_t)i;
        i++;
        if (i >= N) { r->mt[0] = r->mt[N - 1]; i = 1; }
    }
    r->mt[0] = 0x80000000U;
}

void g80_rng_seed_words(g80_rng *r, const uint32_t *words, size_t n)
{
    uint32_t zero = 0;
    while (n > 1 && words[n - 1] == 0)   /* CPython drops leading zero words */
        n--;
    if (n == 0) { words = &zero; n = 1; }
    init_by_array(r, words, n);
}

void g80_rng_seed(g80_rng *r, int64_t seed)
{
    uint64_t a = seed < 0 ? (uint64_t)0 - (uint64_t)seed : (uint64_t)seed;
    uint32_t w[2];
    w[0] = (uint32_t)(a & 0xffffffffU);
    w[1] = (uint32_t)(a >> 32);
    g80_rng_seed_words(r, w, 2);
}

uint32_t g80_rng_u32(g80_rng *r)
{
    static const uint32_t mag01[2] = {0x0U, MATRIX_A};
    uint32_t y;
    if (r->mti >= N) {
        int kk;
        for (kk = 0; kk < N - M; kk++) {
            y = (r->mt[kk] & UPPER_MASK) | (r->mt[kk + 1] & LOWER_MASK);
            r->mt[kk] = r->mt[kk + M] ^ (y >> 1) ^ mag01[y & 0x1U];
        }
        for (; kk < N - 1; kk++) {
            y = (r->mt[kk] & UPPER_MASK) | (r->mt[kk + 1] & LOWER_MASK);
            r->mt[kk] = r->mt[kk + (M - N)] ^ (y >> 1) ^ mag01[y & 0x1U];
        }
        y = (r->mt[N - 1] & UPPER_MASK) | (r->mt[0] & LOWER_MASK);
        r->mt[N - 1] = r->mt[M - 1] ^ (y >> 1) ^ mag01[y & 0x1U];
        r->mti = 0;
    }
    y = r->mt[r->mti++];
    y ^= (y >> 11);
    y ^= (y << 7) & 0x9d2c5680U;
    y ^= (y << 15) & 0xefc60000U;
    y ^= (y >> 18);
    return y;
}

double g80_rng_random(g80_rng *r)
{
    uint32_t a = g80_rng_u32(r) >> 5, b = g80_rng_u32(r) >> 6;
    return (a * 67108864.0 + b) * (1.0 / 9007199254740992.0);
}

uint64_t g80_rng_getrandbits(g80_rng *r, int k)
{
    uint64_t lo, hi;
    if (k <= 0)
        return 0;
    if (k <= 32)
        return g80_rng_u32(r) >> (32 - k);
    /* CPython fills 32-bit words least significant first; the last word is shifted down */
    lo = g80_rng_u32(r);
    hi = g80_rng_u32(r) >> (64 - k);
    return lo | (hi << 32);
}

static int bit_length(uint64_t n)
{
    int k = 0;
    while (n) { k++; n >>= 1; }
    return k;
}

uint64_t g80_rng_below(g80_rng *r, uint64_t n)
{
    int k;
    uint64_t v;
    if (n == 0)
        return 0;
    k = bit_length(n);
    v = g80_rng_getrandbits(r, k);
    while (v >= n)
        v = g80_rng_getrandbits(r, k);
    return v;
}

int64_t g80_rng_randrange(g80_rng *r, int64_t start, int64_t stop)
{
    return start + (int64_t)g80_rng_below(r, (uint64_t)(stop - start));
}

int64_t g80_rng_randint(g80_rng *r, int64_t a, int64_t b)
{
    return g80_rng_randrange(r, a, b + 1);
}

size_t g80_rng_choice(g80_rng *r, size_t len)
{
    return (size_t)g80_rng_below(r, (uint64_t)len);
}

double g80_rng_uniform(g80_rng *r, double a, double b)
{
    return a + (b - a) * g80_rng_random(r);
}

void g80_rng_shuffle(g80_rng *r, void *base, size_t n, size_t size)
{
    unsigned char *p = base, tmp[256];
    size_t i;
    if (n < 2 || size == 0 || size > sizeof tmp)
        return;
    for (i = n - 1; i >= 1; i--) {
        size_t j = (size_t)g80_rng_below(r, (uint64_t)i + 1);
        if (j != i) {
            memcpy(tmp, p + i * size, size);
            memcpy(p + i * size, p + j * size, size);
            memcpy(p + j * size, tmp, size);
        }
    }
}
