#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""Generate a deterministic synthetic factory rootfs and known_versions.txt for host/CI tests.

Usage:
    python3 tests/fixtures/make_fake_rootfs.py <out-dir>

Writes:
  <out-dir>/rootfs/...          synthetic factory tree (AppXMData, .qm labels, .png icons, /etc/version.txt)
  <out-dir>/known_versions.txt  copy of core/install/known_versions.txt with FACTORY and PATCHED hashes
                                computed from the synthetic files (zero OEM bytes).
"""
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
KV_SRC = os.path.join(REPO, 'core', 'install', 'known_versions.txt')

sys.path.insert(0, os.path.join(REPO, 'tools'))
import qm_patch as Q  # noqa: E402

LOC_REL = 'app/share/AppHomeMenu/localization'
IMG_REL = 'app/share/images/AppHome/main'

SYNTHETIC_QM_TEXTS = {
    'en': u'SatXM Data',
    'es-na': u'Datos SatXM',
    'fr-na': u'Données SatXM',
}

_COMMON_MESSAGES = {
    'en': [
        ('main', 'STR_SYNTH_ALPHA', u'Alpha Radio'),
        ('main', 'STR_SYNTH_BRAVO', u'Bravo Media'),
        ('main', 'STR_SYNTH_CHARLIE', u'Charlie Nav'),
        ('main', 'STR_HOME_XMDATA', SYNTHETIC_QM_TEXTS['en']),
    ],
    'es-na': [
        ('main', 'STR_SYNTH_ALPHA', u'Radio Alfa'),
        ('main', 'STR_SYNTH_BRAVO', u'Medios Bravo'),
        ('main', 'STR_SYNTH_CHARLIE', u'Nav Charlie'),
        ('main', 'STR_HOME_XMDATA', SYNTHETIC_QM_TEXTS['es-na']),
    ],
    'fr-na': [
        ('main', 'STR_SYNTH_ALPHA', u'Radio Alpha'),
        ('main', 'STR_SYNTH_BRAVO', u'Média Bravo'),
        ('main', 'STR_SYNTH_CHARLIE', u'Nav Charlie'),
        ('main', 'STR_HOME_XMDATA', SYNTHETIC_QM_TEXTS['fr-na']),
    ],
    'ko': [
        ('main', 'STR_SYNTH_ALPHA', u'알파 라디오'),
        ('main', 'STR_SYNTH_BRAVO', u'브라보 미디어'),
        ('main', 'STR_SYNTH_CHARLIE', u'찰리 내비'),
        ('main', 'STR_SYNTH_OTHER', u'기타 데이터'),
    ],
}


def _makedirs(path):
    if not os.path.isdir(path):
        os.makedirs(path)


def _write_bytes(path, data, mode=None):
    _makedirs(os.path.dirname(path))
    with open(path, 'wb') as f:
        f.write(data)
    if mode is not None:
        os.chmod(path, mode)


def _sha256_bytes(data):
    import hashlib
    return hashlib.sha256(data).hexdigest()


def _qt_elf_hash(data):
    """Qt's elfHash over UTF-8 source + comment bytes."""
    h = 0
    for b in bytearray(data):
        h = ((h << 4) + b) & 0xffffffff
        g = h & 0xf0000000
        if g:
            h ^= g >> 24
        h &= ~g & 0xffffffff
    if h == 0:
        h = 1
    return h


def build_qm(messages):
    """Build a valid Qt 4 .qm binary from [(context, source, translation), ...]."""
    msg_block = bytearray()
    hash_entries = []
    for ctx, src, trans in sorted(messages, key=lambda item: (item[1], item[0])):
        offset = len(msg_block)
        tr_bytes = trans.encode('utf-16-be')
        comment_bytes = b''
        src_bytes = src.encode('utf-8')
        ctx_bytes = ctx.encode('utf-8')

        rec = bytearray()
        rec.append(Q.T_TRANS)
        rec += struct.pack('>I', len(tr_bytes)) + tr_bytes
        rec.append(Q.T_COMMENT)
        rec += struct.pack('>I', len(comment_bytes)) + comment_bytes
        rec.append(Q.T_SRC)
        rec += struct.pack('>I', len(src_bytes)) + src_bytes
        rec.append(Q.T_CTX)
        rec += struct.pack('>I', len(ctx_bytes)) + ctx_bytes
        rec.append(Q.T_END)
        msg_block += rec

        hash_entries.append((_qt_elf_hash(src_bytes + comment_bytes), offset))

    hash_entries.sort()
    hash_block = b''.join(struct.pack('>II', h, off) for h, off in hash_entries)
    msg_bytes = bytes(msg_block)
    numerus_bytes = b'\x00\x00'

    out = bytearray(Q.MAGIC)
    for tag, payload in (
        (Q.SEC_HASHES, hash_block),
        (Q.SEC_MESSAGES, msg_bytes),
        (Q.SEC_NUMERUS, numerus_bytes),
    ):
        out.append(tag)
        out += struct.pack('>I', len(payload)) + payload
    return bytes(out)


def build_png(rgba):
    """Build a tiny deterministic 8x8 RGBA PNG filled with one solid color."""
    w, h = 8, 8
    pixel = struct.pack('BBBB', rgba[0], rgba[1], rgba[2], rgba[3])
    raw = (b'\x00' + pixel * w) * h
    idat = zlib.compress(raw, 9)

    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xffffffff
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', crc)

    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', idat) + chunk(b'IEND', b'')


def build_fake_appxmdata():
    """Build a synthetic factory AppXMData (>1000 bytes for truncation tests, not our shell)."""
    lines = [
        '#!/bin/sh',
        '# Synthetic factory AppXMData fixture (not g80shell).',
        'echo "synthetic factory AppXMData"',
    ]
    # Keep total length > 1000 bytes so `head -c 1000` produces a genuinely truncated backup.
    for i in range(1, 33):
        lines.append('# synthetic factory AppXMData padding line %02d' % i)
    lines.append('exit 0')
    return ('\n'.join(lines) + '\n').encode('ascii')


def _read_supported(kv_lines):
    for line in kv_lines:
        parts = line.split()
        if len(parts) >= 4 and parts[0] == 'SUPPORTED':
            return parts[1], parts[2], parts[3]
    raise RuntimeError('No SUPPORTED line found in %s' % KV_SRC)


def generate(out_dir, kv_src=KV_SRC):
    """Generate <out_dir>/rootfs and <out_dir>/known_versions.txt deterministically."""
    rootfs = os.path.join(out_dir, 'rootfs')
    _makedirs(rootfs)

    with open(kv_src, 'r') as f:
        kv_lines = f.read().splitlines()

    sw_ver, build_date, _kernel = _read_supported(kv_lines)

    # /etc/version.txt: multi-line, target build not on line 1, build date on its own line at the end.
    version_txt = '\n'.join([
        'SYNTH.OTHER.00.001',
        sw_ver,
        'SYNTH.OTHER.00.002',
        build_date,
    ]) + '\n'
    _write_bytes(os.path.join(rootfs, 'etc', 'version.txt'), version_txt.encode('ascii'))

    files = {}
    files['/app/bin/AppXMData'] = build_fake_appxmdata()
    _write_bytes(os.path.join(rootfs, 'app', 'bin', 'AppXMData'), files['/app/bin/AppXMData'], mode=0o755)

    for lang in ('en', 'es-na', 'fr-na', 'ko'):
        qm_bytes = build_qm(_COMMON_MESSAGES[lang])
        rel = '/%s/DHAVN_AppHomeScreen_%s.qm' % (LOC_REL, lang)
        files[rel] = qm_bytes
        _write_bytes(os.path.join(rootfs, LOC_REL, 'DHAVN_AppHomeScreen_%s.qm' % lang), qm_bytes, mode=0o644)

    for suffix, rgba in (('n', (0x20, 0x40, 0x80, 0xff)),
                         ('f', (0x40, 0x80, 0xc0, 0xff)),
                         ('p', (0x10, 0x20, 0x40, 0xff))):
        png_bytes = build_png(rgba)
        rel = '/%s/ico_home_180_sxmdata_%s.png' % (IMG_REL, suffix)
        files[rel] = png_bytes
        _write_bytes(os.path.join(rootfs, IMG_REL, 'ico_home_180_sxmdata_%s.png' % suffix), png_bytes, mode=0o644)

    rel = '/app/share/AppSettings/qml/DHAVN_AppSettings_Sound_Surround.qml'
    files[rel] = b'import QtQuick 1.1\nItem {}\n'
    _write_bytes(os.path.join(rootfs, *rel.split('/')[1:]), files[rel], mode=0o755)

    out_kv = []
    for line in kv_lines:
        stripped = line.strip()
        if not stripped or stripped.startswith('#'):
            out_kv.append(line)
            continue
        parts = line.split()
        kw = parts[0]
        if kw == 'FACTORY' and len(parts) == 4:
            target = parts[1]
            if target not in files:
                raise RuntimeError('Unexpected FACTORY target in %s: %s' % (kv_src, target))
            out_kv.append('%s %s %s %s' % (kw, target, _sha256_bytes(files[target]), parts[3]))
        elif kw == 'PATCHED' and len(parts) >= 6:
            p6 = line.split(None, 5)
            target, _old_sha, ver, msg_id, new_text = p6[1], p6[2], p6[3], p6[4], p6[5]
            if target not in files:
                raise RuntimeError('Unexpected PATCHED target in %s: %s' % (kv_src, target))
            patched_bytes = Q.patch(files[target], msg_id, new_text)
            out_kv.append('%s %s %s %s %s %s' % (kw, target, _sha256_bytes(patched_bytes), ver, msg_id, new_text))
        else:
            out_kv.append(line)

    _write_bytes(os.path.join(out_dir, 'known_versions.txt'), ('\n'.join(out_kv) + '\n').encode('utf-8'))
    return out_dir


def main(argv):
    if len(argv) != 1:
        sys.stderr.write('usage: %s <out-dir>\n' % sys.argv[0])
        return 2
    generate(os.path.abspath(argv[0]))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
