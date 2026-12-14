#!/usr/bin/env python3
"""Bit-exactness test of apps/sdk/g80_rng.c against CPython 3's random.Random.

    python3 apps/sdk/test_rng.py        (builds a host helper with clang, runs ~40 seeds)
"""
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

HELPER = r'''
#include <stdio.h>
#include <stdlib.h>
#include "g80_rng.h"
int main(int argc, char **argv) {
    g80_rng r; int i; long long seed = atoll(argv[1]);
    int a[20];
    g80_rng_seed(&r, seed);
    for (i = 0; i < 5; i++) printf("%.17g\n", g80_rng_random(&r));
    for (i = 1; i <= 64; i += 9) printf("%llu\n", (unsigned long long)g80_rng_getrandbits(&r, i));
    for (i = 1; i < 40; i += 3) printf("%llu\n", (unsigned long long)g80_rng_below(&r, (unsigned long long)i * 7 + 1));
    printf("%lld\n", (long long)g80_rng_randrange(&r, -5, 1000));
    printf("%lld\n", (long long)g80_rng_randint(&r, 1, 6));
    printf("%zu\n", g80_rng_choice(&r, 36));
    for (i = 0; i < 20; i++) a[i] = i;
    g80_rng_shuffle(&r, a, 20, sizeof a[0]);
    for (i = 0; i < 20; i++) printf("%d%c", a[i], i == 19 ? '\n' : ' ');
    printf("%.17g\n", g80_rng_uniform(&r, 2.5, 7.0));
    return 0;
}
'''


def expect(seed):
    r = random.Random(seed)
    out = ['%r' % r.random() for _ in range(5)]
    out += [str(r.getrandbits(i)) for i in range(1, 65, 9)]
    out += [str(r._randbelow(i * 7 + 1)) for i in range(1, 40, 3)]
    out.append(str(r.randrange(-5, 1000)))
    out.append(str(r.randint(1, 6)))
    out.append(str(r._randbelow(36)))          # choice(seq) == seq[_randbelow(len(seq))]
    a = list(range(20))
    r.shuffle(a)
    out.append(' '.join(map(str, a)))
    out.append('%r' % r.uniform(2.5, 7.0))
    return out


def norm(line):
    try:
        return repr(float(line)) if ('.' in line or 'e' in line) else line
    except ValueError:
        return line


def main():
    d = tempfile.mkdtemp()
    src = os.path.join(d, 'h.c')
    exe = os.path.join(d, 'h')
    open(src, 'w').write(HELPER)
    subprocess.check_call(['clang', '-O2', '-ffp-contract=off', '-I', HERE, src, os.path.join(HERE, 'g80_rng.c'), '-o', exe])
    seeds = [0, 1, 2, 42, 1000003, -7, 2 ** 31 - 1, 2 ** 32, 2 ** 32 + 5, 2 ** 40 + 3, 2 ** 63 - 1,
             123456789 * 1000003 + 17] + list(range(100, 130))
    bad = 0
    for s in seeds:
        got = [norm(x) for x in subprocess.check_output([exe, str(s)]).decode().split('\n') if x]
        want = expect(s)
        if got != want:
            bad += 1
            for i, (g, w) in enumerate(zip(got, want)):
                if g != w:
                    print('seed %d line %d: got %s want %s' % (s, i, g, w))
                    break
    print('test_rng: %d seeds, %d mismatches -> %s' % (len(seeds), bad, 'PASS' if not bad else 'FAIL'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
