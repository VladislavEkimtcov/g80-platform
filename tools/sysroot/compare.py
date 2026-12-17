#!/usr/bin/env python3
"""Compare NEEDED libraries and undefined dynamic symbols between the sysroot-built
binaries and the monorepo rootfs-built binaries (apps/build/...), and verify all
undefined symbols exist in the car's symbols/ manifest.
"""
import argparse
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_MONOREPO = os.path.expanduser(os.environ.get('G80_LAB', '~/g80_retromod'))
DEFAULT_SYSROOT_APPS = os.path.join(HERE, 'build', 'apps')
DEFAULT_SYMBOLS = os.path.join(HERE, 'symbols')
DEFAULT_READELF = os.environ.get('G80_READELF', '/opt/homebrew/opt/llvm/bin/llvm-readelf')

NEEDED_RE = re.compile(r'\(NEEDED\).*\[([^\]]+)\]')
DYNSYM_RE = re.compile(
    r'^\s*\d+:\s+[0-9a-fA-F]+\s+\d+\s+(\S+)\s+(GLOBAL|WEAK|UNIQUE)\s+(\S+)\s+(\S+)\s+(\S+)\s*$'
)


def inspect_elf(path, readelf):
    dyn = subprocess.check_output([readelf, '-d', path], text=True)
    needed = [m.group(1) for line in dyn.splitlines() for m in [NEEDED_RE.search(line)] if m]

    syms_out = subprocess.check_output([readelf, '--dyn-syms', path], text=True)
    und = {}
    for line in syms_out.splitlines():
        m = DYNSYM_RE.match(line)
        if not m:
            continue
        sym_type, bind, _vis, ndx, name = m.groups()
        if ndx == 'UND':
            und[name] = (bind, sym_type)
    return needed, und


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--monorepo', default=DEFAULT_MONOREPO)
    ap.add_argument('--sysroot-apps', default=DEFAULT_SYSROOT_APPS)
    ap.add_argument('--symbols', default=DEFAULT_SYMBOLS)
    ap.add_argument('--readelf', default=DEFAULT_READELF)
    args = ap.parse_args(argv)

    from symcheck import check_elf

    pairs = [
        ('AppXMData',  'shell/AppXMData',           'apps/build/shell/AppXMData'),
        ('g80launcher','launcher/g80launcher',      'apps/build/launcher/g80launcher'),
        ('durak',      'durak/durak',               'apps/build/durak/bin/durak'),
        ('q20',        'q20/q20',                   'apps/build/q20/bin/q20'),
        ('broadsheet', 'broadsheet/broadsheet',     'apps/build/broadsheet/bin/broadsheet'),
        ('cpstream',   'cpstream/cpstream',         'apps/build/carplay/lib/cpstream'),
    ]

    overall_ok = True
    for name, sys_rel, mono_rel in pairs:
        sys_bin = os.path.join(args.sysroot_apps, sys_rel)
        mono_bin = os.path.join(args.monorepo, mono_rel)
        sys_needed, sys_und = inspect_elf(sys_bin, args.readelf)
        mono_needed, mono_und = inspect_elf(mono_bin, args.readelf)
        errs, _, _ = check_elf(sys_bin, args.symbols, args.readelf)
        mono_errs, _, _ = check_elf(mono_bin, args.symbols, args.readelf)

        only_sys = sorted(set(sys_und) - set(mono_und))
        only_mono = sorted(set(mono_und) - set(sys_und))
        needed_match = (sys_needed == mono_needed)

        print('=== %s ===' % name)
        print('  sysroot  NEEDED: %s' % ', '.join(sys_needed))
        print('  monorepo NEEDED: %s (match=%s)' % (', '.join(mono_needed), needed_match))
        print('  UND counts: sysroot=%d (global=%d, weak=%d) vs monorepo=%d (global=%d, weak=%d)' % (
            len(sys_und),
            sum(1 for b, _ in sys_und.values() if b != 'WEAK'),
            sum(1 for b, _ in sys_und.values() if b == 'WEAK'),
            len(mono_und),
            sum(1 for b, _ in mono_und.values() if b != 'WEAK'),
            sum(1 for b, _ in mono_und.values() if b == 'WEAK'),
        ))
        print('  only in sysroot : %s' % (
            ', '.join('%s (%s)' % (s, sys_und[s][0]) for s in only_sys) if only_sys else 'none'))
        print('  only in monorepo: %s' % (
            ', '.join('%s (%s)' % (s, mono_und[s][0]) for s in only_mono) if only_mono else 'none'))
        print('  symcheck: sysroot=%s, monorepo=%s' % (
            'PASS' if not errs else 'FAIL: %r' % (errs,),
            'PASS' if not mono_errs else 'FAIL: %r' % (mono_errs,),
        ))
        if errs or not needed_match:
            overall_ok = False

    return 0 if overall_ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
