#!/usr/bin/env python3
"""Listing helper for the Apps cards (spec 60 sections 2 and 6). Host only.

    cardgen.py listing <dir> <out listing>     one line per file: <sha256> <mode> <relative path>
    cardgen.py verify <dir> <listing>          the dir holds exactly the listed files with those hashes

Mode: 755 when the source file has any execute bit, else 644 (a FAT card keeps no modes; the
installer applies the listing's mode). Refuses symlinks, special files, and paths with whitespace
or that are not plain relative paths (the installer reads the listing with `read`).
"""
import hashlib
import os
import re
import stat
import sys

SAFE = re.compile(r'^[A-Za-z0-9._+@-][A-Za-z0-9._+@/-]*$')


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def walk(root):
    """sorted [(relpath, abspath)] of the regular files under root; ValueError on anything else."""
    out = []
    for d, dirs, files in os.walk(root):
        dirs.sort()
        for n in dirs:
            if os.path.islink(os.path.join(d, n)):
                raise ValueError('symlink folder %s' % os.path.join(d, n))
        for n in sorted(files):
            p = os.path.join(d, n)
            rel = os.path.relpath(p, root)
            st = os.lstat(p)
            if not stat.S_ISREG(st.st_mode):
                raise ValueError('not a regular file: %s' % p)
            if not SAFE.match(rel) or '/../' in '/' + rel + '/' or '/./' in '/' + rel + '/':
                raise ValueError('path not allowed in a card tree: %r' % rel)
            out.append((rel, p))
    out.sort()
    return out


def listing(root):
    lines = []
    for rel, p in walk(root):
        mode = '755' if os.stat(p).st_mode & 0o111 else '644'
        lines.append('%s %s %s' % (sha256(p), mode, rel))
    return lines


def verify(root, lst):
    want = {}
    for ln in open(lst):
        parts = ln.split()
        if len(parts) != 3:
            return 'malformed line %r' % ln
        want[parts[2]] = parts[0]
    have = dict((rel, p) for rel, p in walk(root))
    if sorted(have) != sorted(want):
        return 'file sets differ: extra %s, missing %s' % (sorted(set(have) - set(want))[:3], sorted(set(want) - set(have))[:3])
    for rel, h in want.items():
        if sha256(have[rel]) != h:
            return 'hash differs: %s' % rel
    return None


def main(argv):
    if len(argv) == 3 and argv[0] == 'listing':
        try:
            lines = listing(argv[1])
        except ValueError as e:
            sys.stderr.write('cardgen: %s\n' % e)
            return 1
        if not lines:
            sys.stderr.write('cardgen: %s is empty\n' % argv[1])
            return 1
        with open(argv[2], 'w') as f:
            f.write('\n'.join(lines) + '\n')
        return 0
    if len(argv) == 3 and argv[0] == 'verify':
        err = verify(argv[1], argv[2])
        if err:
            sys.stderr.write('cardgen verify %s: %s\n' % (argv[1], err))
            return 1
        return 0
    sys.stderr.write(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
