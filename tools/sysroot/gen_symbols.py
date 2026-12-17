#!/usr/bin/env python3
"""Generate tools/sysroot/symbols/ from expect.txt and a read-only factory rootfs.

Reads each LIB line in expect.txt, verifies its sha256 against the factory rootfs,
extracts exported dynamic symbols (with symbol versions) via llvm-readelf, and writes:
  symbols/INDEX.tsv
  symbols/<soname>.syms

Never copies any library out of the factory rootfs.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_EXPECT = os.path.expanduser('~/g80_retromod/build/images/excursion24_sd/g80x24/expect.txt')
DEFAULT_ROOTFS = os.path.expanduser('~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/rootfs')
DEFAULT_SYMBOLS = os.path.join(HERE, 'symbols')
DEFAULT_READELF = os.environ.get('G80_READELF', '/opt/homebrew/opt/llvm/bin/llvm-readelf')

DYNSYM_RE = re.compile(
    r'^\s*\d+:\s+[0-9a-fA-F]+\s+\d+\s+(\S+)\s+(GLOBAL|WEAK|UNIQUE)\s+(DEFAULT|PROTECTED)\s+(\S+)\s+(\S+)\s*$'
)
SONAME_RE = re.compile(r'\(SONAME\).*\[([^\]]+)\]')


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def parse_expect_libs(expect_path):
    libs = []
    with open(expect_path, 'r', encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if not line.startswith('LIB '):
                continue
            parts = line.split()
            if len(parts) != 3:
                raise RuntimeError('malformed LIB line: %r' % line)
            libs.append((parts[1], parts[2].lower()))
    if not libs:
        raise RuntimeError('no LIB lines found in %s' % expect_path)
    return libs


def read_soname(readelf, path, fallback):
    out = subprocess.check_output([readelf, '-d', path], text=True)
    for line in out.splitlines():
        m = SONAME_RE.search(line)
        if m:
            return m.group(1)
    return fallback


def read_exported_dynsyms(readelf, path):
    out = subprocess.check_output([readelf, '--dyn-syms', path], text=True)
    syms = []
    for line in out.splitlines():
        m = DYNSYM_RE.match(line)
        if not m:
            continue
        sym_type, bind, _vis, ndx, name = m.groups()
        if ndx == 'UND':
            continue
        syms.append((sym_type, bind, name))
    # Sort deterministically by symbol name, then type/bind
    syms.sort(key=lambda x: (x[2], x[0], x[1]))
    return syms


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--expect', default=DEFAULT_EXPECT)
    ap.add_argument('--rootfs', default=DEFAULT_ROOTFS)
    ap.add_argument('--out', default=DEFAULT_SYMBOLS)
    ap.add_argument('--readelf', default=DEFAULT_READELF)
    args = ap.parse_args(argv)

    if not os.path.isdir(args.rootfs):
        sys.stderr.write('ERROR: factory rootfs not found: %s\n' % args.rootfs)
        return 1
    if not os.path.isfile(args.expect):
        sys.stderr.write('ERROR: expect.txt not found: %s\n' % args.expect)
        return 1
    if not os.path.isfile(args.readelf):
        sys.stderr.write('ERROR: llvm-readelf not found: %s\n' % args.readelf)
        return 1

    os.makedirs(args.out, exist_ok=True)
    libs = parse_expect_libs(args.expect)
    index_rows = []

    for unit_path, expected_sha in libs:
        rel = unit_path.lstrip('/')
        host_path = os.path.realpath(os.path.join(args.rootfs, rel))
        if not os.path.isfile(host_path):
            sys.stderr.write('ERROR: missing in rootfs: %s\n' % host_path)
            return 1
        actual_sha = sha256_file(host_path)
        if actual_sha != expected_sha:
            sys.stderr.write('ERROR: sha256 mismatch for %s: expected %s, got %s\n' % (
                unit_path, expected_sha, actual_sha))
            return 1
        soname = read_soname(args.readelf, host_path, os.path.basename(unit_path))
        syms = read_exported_dynsyms(args.readelf, host_path)

        sym_file = os.path.join(args.out, '%s.syms' % soname)
        with open(sym_file, 'w', encoding='utf-8') as sf:
            sf.write('# unit_path: %s\n' % unit_path)
            sf.write('# soname: %s\n' % soname)
            sf.write('# sha256: %s\n' % actual_sha)
            for sym_type, bind, name in syms:
                sf.write('%s\t%s\t%s\n' % (sym_type, bind, name))

        index_rows.append((soname, unit_path, actual_sha, len(syms)))

    index_path = os.path.join(args.out, 'INDEX.tsv')
    with open(index_path, 'w', encoding='utf-8') as idx:
        idx.write('# soname\tunit_path\tsha256\texported_symbols\n')
        for soname, unit_path, sha, cnt in index_rows:
            idx.write('%s\t%s\t%s\t%d\n' % (soname, unit_path, sha, cnt))

    print('gen_symbols OK: %d libraries -> %s' % (len(index_rows), args.out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
