#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Tests for qm_patch.py against the four shipped DHAVN_AppHomeScreen_*.qm (spec 60 section 5).

    python3 apps/tools/test_qm_patch.py        (G80_FW_DIR = unpacked firmware, default ~/Downloads/...)

1. parse -> write without changes = byte-identical, for en, es-na, fr-na, ko
2. en/es-na/fr-na: patch STR_HOME_XMDATA -> "Apps": every other message unchanged (context, source,
   comment, translation), the patched one reads "Apps", every hash still points at the message it
   pointed at before (same source), file re-parses
3. the factory hashes of the inputs are the docs/29 section 4 ones
4. refusals: unknown id, bad magic, truncated file
"""
import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(REPO, 'tools'))
import qm_patch as Q  # noqa: E402

FW = os.environ.get('G80_FW_DIR', os.path.expanduser('~/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked'))
LOC = os.path.join(FW, 'rootfs', 'app', 'share', 'AppHomeMenu', 'localization')
FACTORY = {
    'en': '4062af82cba59bfa3d12265ad99a6ebeebcfa66fcc140a5e9da644104751bd60',
    'es-na': 'a9702b4cb3002389b7321442c42b980afb736a1bbe25a828deaddf9930a7309d',
    'fr-na': 'c8ed077f3fef2066a98a5d4ec8a821ab5b4fb2df04ef87cfcdfbb3e5db3a0ec5',
    'ko': None,
}
OLD = {'en': 'SiriusXM Data', 'es-na': 'Datos SiriusXM', 'fr-na': u'Données SiriusXM'}
FAILS = []


def check(cond, what):
    print('  %s  %s' % ('PASS' if cond else 'FAIL', what))
    if not cond:
        FAILS.append(what)


def key(m):
    return (m.text(Q.T_CTX), m.text(Q.T_SRC), m.text(Q.T_COMMENT), m.get(Q.T_OBS1))


def main():
    if not os.path.exists(os.path.join(LOC, 'DHAVN_AppHomeScreen_en.qm')):
        print('SKIP: factory localization files missing at %s' % LOC)
        return 0
    for lang in ('en', 'es-na', 'fr-na', 'ko'):
        path = os.path.join(LOC, 'DHAVN_AppHomeScreen_%s.qm' % lang)
        if not os.path.exists(path):
            check(False, '%s exists' % path)
            continue
        data = open(path, 'rb').read()
        print(lang)
        if FACTORY[lang]:
            check(hashlib.sha256(data).hexdigest() == FACTORY[lang], 'factory sha256 matches docs/29')
        q = Q.QmFile(data)
        check(q.serialize() == data, 'round trip byte-identical (%d messages, %d hashes)' % (len(q.messages), len(q.hashes)))
        if lang == 'ko':
            continue
        hit = q.find('STR_HOME_XMDATA')
        check(len(hit) == 1 and hit[0].text(Q.T_TRANS) == OLD[lang] and hit[0].text(Q.T_CTX) == 'main',
              'STR_HOME_XMDATA in context main reads %r' % OLD[lang])
        out = Q.patch(data, 'STR_HOME_XMDATA', 'Apps')
        q2 = Q.QmFile(out)
        check(len(q2.messages) == len(q.messages), 'same message count')
        before = dict((key(m), m.text(Q.T_TRANS)) for m in q.messages)
        after = dict((key(m), m.text(Q.T_TRANS)) for m in q2.messages)
        changed = [k for k in before if before[k] != after.get(k)]
        check(len(changed) == 1 and changed[0][1] == 'STR_HOME_XMDATA', 'only STR_HOME_XMDATA changed (%d)' % len(changed))
        check(after[changed[0]] == 'Apps' if changed else False, 'patched message reads Apps')
        # hash -> message identity is preserved
        m1 = dict((m.offset, key(m)) for m in q.messages)
        m2 = dict((m.offset, key(m)) for m in q2.messages)
        same = all(m1[o1] == m2[o2] for (h1, o1), (h2, o2) in zip(q.hashes, q2.hashes)) and \
            [h for h, _ in q.hashes] == [h for h, _ in q2.hashes]
        check(same, 'every hash entry points at the same message after the patch')
        delta = (len('Apps') - len(OLD[lang])) * 2
        check(len(out) == len(data) + delta, 'size changed by %d bytes' % delta)
        check(Q.QmFile(Q.patch(out, 'STR_HOME_XMDATA', OLD[lang])).serialize() == data, 'patching back restores the factory bytes')
    # refusals
    print('refusals')
    data = open(os.path.join(LOC, 'DHAVN_AppHomeScreen_en.qm'), 'rb').read()
    for what, fn in (('unknown id', lambda: Q.patch(data, 'NO_SUCH_ID', 'x')),
                     ('bad magic', lambda: Q.QmFile(b'x' * 16 + data[16:])),
                     ('truncated (cut inside the last section)', lambda: Q.QmFile(data[:-3])),
                     ('ambiguous id (context main)', lambda: Q.patch(data, 'main', 'x'))):
        try:
            fn()
            check(False, 'refuses: ' + what)
        except Q.QmError:
            check(True, 'refuses: ' + what)
    print('test_qm_patch %s' % ('PASS' if not FAILS else 'FAIL (%d)' % len(FAILS)))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
