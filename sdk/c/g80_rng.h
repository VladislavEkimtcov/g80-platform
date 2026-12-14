/* g80_rng: a bit-exact port of CPython 3's `random.Random` (Mersenne Twister MT19937), so that a
 * seeded C run can be compared move by move with the Python originals (gopro.md section 7, 8.3).
 *
 * Matches CPython 3.2 .. 3.13 for:
 *   Random(n) / seed(n) with an int n (abs(n) split into 32-bit words, init_by_array)
 *   random(), getrandbits(k), _randbelow(n) (getrandbits method), randrange(a, b), randint(a, b),
 *   choice(len) (returns the index), shuffle (in place, any element size), uniform(a, b)
 * Not ported: seed from str/bytes/None, sample(), gauss() etc. Add them here if a port needs them,
 * with a test in apps/sdk/test_rng.py.
 *
 * Python 2.6's shuffle and randrange differ from 3.x; the oracle for the diff tests always runs on
 * the host under Python 3, so 3.x is the reference.
 */
#ifndef G80_RNG_H
#define G80_RNG_H

#include <stddef.h>
#include <stdint.h>

typedef struct g80_rng {
    uint32_t mt[624];
    int mti;
} g80_rng;

/* seed with a non-negative or negative integer (CPython uses abs()) up to 64 bits */
void g80_rng_seed(g80_rng *r, int64_t seed);
/* seed with an arbitrary-size non-negative integer given as 32-bit words, least significant first
 * (CPython: key = abs(n) as little-endian 32-bit words; n == 0 gives key [0]) */
void g80_rng_seed_words(g80_rng *r, const uint32_t *words, size_t n);

uint32_t g80_rng_u32(g80_rng *r);                  /* genrand_uint32 */
double   g80_rng_random(g80_rng *r);               /* random(): [0, 1), 53 bits */
uint64_t g80_rng_getrandbits(g80_rng *r, int k);   /* 0 < k <= 64 */
uint64_t g80_rng_below(g80_rng *r, uint64_t n);    /* _randbelow(n); n == 0 returns 0 */
int64_t  g80_rng_randrange(g80_rng *r, int64_t start, int64_t stop);   /* start <= x < stop */
int64_t  g80_rng_randint(g80_rng *r, int64_t a, int64_t b);           /* a <= x <= b */
size_t   g80_rng_choice(g80_rng *r, size_t len);   /* index that random.choice(seq) picks */
double   g80_rng_uniform(g80_rng *r, double a, double b);
/* random.shuffle(x): for i in reversed(range(1, n)): j = _randbelow(i + 1); swap(x[i], x[j]) */
void     g80_rng_shuffle(g80_rng *r, void *base, size_t n, size_t size);

#endif
