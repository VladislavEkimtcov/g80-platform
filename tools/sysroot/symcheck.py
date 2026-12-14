#!/usr/bin/env python3
"""Verify an i686 ELF against the car's symbol manifest (tools/sysroot/symbols/).

Checks:
1. Input file is a 32-bit little-endian Intel 80386 (i686) ELF.
2. Every DT_NEEDED library exists in symbols/.
3. Every undefined dynamic symbol has version <= GLIBC_2.15 (never GLIBC_PRIVATE),
   and every non-WEAK undefined dynamic symbol is exported (with matching version)
   by at least one of the ELF's NEEDED libraries in symbols/.

Exits 0 on pass, 1 on failure (printing the offending library or symbol).
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SYMBOLS = os.path.join(HERE, 'symbols')
DEFAULT_READELF = os.environ.get(
    'G80_READELF',
    '/opt/homebrew/opt/llvm/bin/llvm-readelf'
    if os.path.exists('/opt/homebrew/opt/llvm/bin/llvm-readelf')
    else (shutil.which('llvm-readelf') or 'readelf'),
)

DYNSYM_RE = re.compile(
    r'^\s*\d+:\s+[0-9a-fA-F]+\s+\d+\s+(\S+)\s+(GLOBAL|WEAK|UNIQUE)\s+(\S+)\s+(\S+)\s+(\S+)\s*$'
)
NEEDED_RE = re.compile(r'\(NEEDED\).*\[([^\]]+)\]')
GLIBC_VER_RE = re.compile(r'^GLIBC_(\d+)\.(\d+)(?:\.(\d+))?$')
MAX_GLIBC = (2, 15, 0)


def check_elf_i386(elf_path):
    with open(elf_path, 'rb') as f:
        hdr = f.read(52)
    if len(hdr) < 20 or hdr[:4] != b'\x7fELF':
        return 'not an ELF file: %s' % elf_path
    ei_class = hdr[4]
    ei_data = hdr[5]
    e_type, e_machine = struct.unpack('<HH', hdr[16:20])
    if ei_class != 1 or ei_data != 1 or e_machine != 3:
        return 'not a 32-bit LSB i386 ELF (class=%d data=%d machine=%d): %s' % (
            ei_class, ei_data, e_machine, elf_path)
    if e_type not in (2, 3):
        return 'not an ELF executable or shared object (e_type=%d): %s' % (e_type, elf_path)
    return None


def load_symbols_dir(symbols_dir):
    if not os.path.isdir(symbols_dir):
        raise RuntimeError('symbols directory not found: %s' % symbols_dir)
    libs = {}
    for fn in sorted(os.listdir(symbols_dir)):
        if not fn.endswith('.syms'):
            continue
        soname = fn[:-5]
        exact = set()
        defaults = set()
        with open(os.path.join(symbols_dir, fn), 'r', encoding='utf-8') as f:
            for line in f:
                line = line.rstrip('\n')
                if not line or line.startswith('#'):
                    continue
                parts = line.split('\t')
                if len(parts) != 3:
                    raise RuntimeError('malformed line in %s: %r' % (fn, line))
                name = parts[2]
                if '@@' in name:
                    sym, ver = name.split('@@', 1)
                    exact.add((sym, ver))
                    defaults.add(sym)
                elif '@' in name:
                    sym, ver = name.split('@', 1)
                    exact.add((sym, ver))
                else:
                    exact.add((name, ''))
                    defaults.add(name)
        libs[soname] = (exact, defaults)
    if not libs:
        raise RuntimeError('no *.syms files found in %s' % symbols_dir)
    return libs


def parse_version_ok(ver):
    if not ver:
        return True, None
    if ver == 'GLIBC_PRIVATE':
        return False, 'uses GLIBC_PRIVATE'
    if ver.startswith('GLIBC_'):
        m = GLIBC_VER_RE.match(ver)
        if not m:
            return False, 'unrecognized GLIBC version %s' % ver
        vt = (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0))
        if vt > MAX_GLIBC:
            return False, 'version %s > GLIBC_2.15' % ver
    return True, None


def check_elf(elf_path, symbols_dir=DEFAULT_SYMBOLS, readelf=DEFAULT_READELF):
    if not os.path.isfile(elf_path):
        return ['missing ELF: %s' % elf_path], [], 0
    hdr_err = check_elf_i386(elf_path)
    if hdr_err:
        return [hdr_err], [], 0

    libs = load_symbols_dir(symbols_dir)
    errors = []

    dyn_out = subprocess.check_output([readelf, '-d', elf_path], text=True)
    needed = []
    for line in dyn_out.splitlines():
        m = NEEDED_RE.search(line)
        if m:
            needed.append(m.group(1))

    exact_pool = set()
    default_pool = set()
    for lib in needed:
        if lib not in libs:
            errors.append('NEEDED library %s is not in %s' % (lib, symbols_dir))
        else:
            ex, df = libs[lib]
            exact_pool |= ex
            default_pool |= df

    ver_out = subprocess.check_output([readelf, '--dyn-syms', '-V', elf_path], text=True)
    und_count = 0
    in_dynsym = False
    for line in ver_out.splitlines():
        if line.startswith('Symbol table \'.dynsym\''):
            in_dynsym = True
            continue
        if in_dynsym and line.startswith('Version '):
            in_dynsym = False
        if in_dynsym:
            m = DYNSYM_RE.match(line)
            if not m:
                continue
            _type, bind, _vis, ndx, raw_name = m.groups()
            if ndx != 'UND':
                continue
            und_count += 1
            if '@@' in raw_name:
                sym, ver = raw_name.split('@@', 1)
            elif '@' in raw_name:
                sym, ver = raw_name.split('@', 1)
            else:
                sym, ver = raw_name, ''

            ok_ver, ver_msg = parse_version_ok(ver)
            if not ok_ver:
                errors.append('symbol %s (%s)' % (raw_name, ver_msg))
                continue

            if bind == 'WEAK':
                # Weak undefined CRT hooks (__gmon_start__, _ITM_*, _Jv_RegisterClasses)
                # resolve to NULL at runtime when absent.
                continue

            if ver:
                if (sym, ver) not in exact_pool:
                    errors.append('symbol %s not exported by NEEDED [%s]' % (
                        raw_name, ', '.join(needed)))
            else:
                if sym not in default_pool:
                    errors.append('symbol %s not exported by NEEDED [%s]' % (
                        raw_name, ', '.join(needed)))
        else:
            # Belt-and-suspenders check on .gnu.version_r version strings
            for v in re.findall(r'GLIBC_[A-Za-z0-9_.]+', line):
                ok_ver, ver_msg = parse_version_ok(v)
                if not ok_ver:
                    errors.append('version table references %s (%s)' % (v, ver_msg))

    return errors, needed, und_count


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('elf', help='Path to i686 ELF executable or shared library')
    ap.add_argument('--symbols', default=DEFAULT_SYMBOLS, help='Path to symbols/ directory')
    ap.add_argument('--readelf', default=DEFAULT_READELF, help='Path to llvm-readelf')
    ap.add_argument('-q', '--quiet', action='store_true')
    args = ap.parse_args(argv)

    errors, needed, und_count = check_elf(args.elf, args.symbols, args.readelf)
    if errors:
        for e in errors:
            sys.stderr.write('symcheck FAIL (%s): %s\n' % (args.elf, e))
        return 1
    if not args.quiet:
        print('symcheck OK (%s): NEEDED=[%s], %d UND checked' % (
            os.path.basename(args.elf), ', '.join(needed), und_count))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
