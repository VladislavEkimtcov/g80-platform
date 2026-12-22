#!/usr/bin/env python3
"""Host tests of the Excursion NN card (Python 3, no head unit, no screen). make_card.sh runs them first.

    python3 test_xnn.py

  texts       every instruction <= 8 words and <= 60 characters; at most 6 questions
  budget      the time table: intro 8 s, every step known, the unattended ceiling covers the steps
  survey      on a fake unit root: a complete report, every region line of version.txt kept
  unattended  a run with nobody at the car ends by itself with a complete report (time-scaled)
  hang        a survey that never returns is cut off at its step's limit; the run still ends
  finish      the closing step logs and ends the window
  safety      AppUpgrade never makes / read-write and never names the MICOM or GPS device
  card        make_card.sh: version + 1, .ver CRC lines re-stamped, files on the card, refusals
  lint        py26_lint on every file that runs on the head unit
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
RUN = os.path.join(HERE, 'xnn_run.py')
FAILS = []
PASSES = [0]


def platform_dir():
    p = os.environ.get('G80_PLATFORM')
    if not p:
        m = re.search(r'PLATFORM=\$\{G80_PLATFORM:-(.*)\}', open(os.path.join(HERE, 'make_card.sh')).read())
        p = m.group(1) if m else ''
        if not p or p.startswith('@'):
            p = os.path.normpath(os.path.join(HERE, '..', '..', '..'))   # the template inside g80-platform
    return p


PLATFORM = platform_dir()
GUIDE = os.path.join(PLATFORM, 'sdk', 'python', 'g80guide')
sys.path.insert(0, GUIDE)
import xnn_run as X  # noqa: E402

ON_CARD = [RUN] + [os.path.join(GUIDE, f) for f in ('x15_osd.py', 'x15_ask.py', 'x15_guide.py', 'x15_common.py')]


def check(name, cond, detail=''):
    if cond:
        PASSES[0] += 1
    else:
        FAILS.append('%s %s' % (name, detail))
        print('FAIL %s %s' % (name, detail))


def cards_dir(tmp):
    """The toolset as AppUpgrade copies it to /tmp/g80xnn."""
    d = os.path.join(tmp, 'cards')
    os.makedirs(d)
    for f in ON_CARD:
        shutil.copy(f, d)
    return d


def env(**kw):
    e = dict(os.environ)
    # DISPLAY empty: on a Mac with XQuartz the survey's xwininfo would connect to launchd's socket and start XQuartz
    e.update({'XNN_NO_OSD': '1', 'DISPLAY': ''})
    e.update(kw)
    return e


def t_texts():
    for k, v in X.TEXTS.items():
        check('texts %s <= 60 chars' % k, len(v) <= 60, repr(v))
        check('texts %s <= 8 words' % k, len(v.split()) <= 8, repr(v))
    check('texts at most 6 questions', len(X.QUESTIONS) <= 6)
    for q in X.QUESTIONS:
        check('question %s <= 60 chars' % q['id'], len(q['text']) <= 60, q['text'])
        check('question %s 2-4 options' % q['id'], 2 <= len(q['options']) <= 4)
        check('question %s short options' % q['id'], all(len(o) <= 24 for o in q['options']))


def t_budget():
    ids = [s for s, _ in X.STEPS]
    check('budget every step has a text', all(i in X.TEXTS for i in ids), ids)
    check('budget intro is 8 s', X.secs_of('intro') == 8)
    check('budget N_STEPS', X.N_STEPS == len(X.STEPS))
    steps = sum(s for _, s in X.STEPS) + len(X.QUESTIONS) * X.Q_SECS
    check('budget ceiling covers the steps', X.MAX_RUN_SECS >= steps, (X.MAX_RUN_SECS, steps))
    check('budget run under 5 minutes', X.MAX_RUN_SECS <= 300, X.MAX_RUN_SECS)


def t_survey(tmp):
    root = os.path.join(tmp, 'root')
    os.makedirs(os.path.join(root, 'etc'))
    open(os.path.join(root, 'etc', 'version.txt'), 'w').write('DH.KR.PQ.10.76.56\nDH.USA.SOP.10.031\n')
    cards = cards_dir(os.path.join(tmp, 's'))
    out = os.path.join(tmp, 'out_survey')
    os.makedirs(out)
    r = subprocess.run([sys.executable, os.path.join(cards, 'xnn_run.py'), 'survey', out],
                       env=env(XNN_ROOT=root), capture_output=True, text=True, timeout=120)
    check('survey rc 0', r.returncode == 0, r.stderr[-400:])
    s = open(os.path.join(out, 'SUMMARY.txt')).read()
    check('survey RESULT line', s.startswith('RESULT survey=done '), s[:80])
    facts = dict(l.split('=', 1) for l in open(os.path.join(out, 'facts.txt')).read().splitlines())
    check('survey keeps every region line', facts.get('unit_versions') == 'DH.KR.PQ.10.76.56 DH.USA.SOP.10.031',
          facts.get('unit_versions'))
    os.remove(os.path.join(root, 'etc', 'version.txt'))
    out2 = os.path.join(tmp, 'out_survey2')
    os.makedirs(out2)
    subprocess.run([sys.executable, os.path.join(cards, 'xnn_run.py'), 'survey', out2],
                   env=env(XNN_ROOT=root), capture_output=True, text=True, timeout=120)
    f2 = dict(l.split('=', 1) for l in open(os.path.join(out2, 'facts.txt')).read().splitlines())
    check('survey no version.txt = no version', f2.get('unit_versions') == '-', f2.get('unit_versions'))
    for f in ('unit.txt', 'python.txt', 'storage.txt', 'input.txt', 'display.txt', 'tools.txt', 'processes.txt'):
        check('survey wrote %s' % f, os.path.getsize(os.path.join(out, f)) > 0)
    check('survey under test reaches no X display',
          'DISPLAY=' in open(os.path.join(out, 'display.txt')).read().splitlines())


def run_card(tmp, name, **kw):
    cards = cards_dir(os.path.join(tmp, name))
    out = os.path.join(tmp, 'out_' + name)
    os.makedirs(out)
    t0 = time.time()
    r = subprocess.run([sys.executable, os.path.join(cards, 'xnn_run.py'), 'run', out, cards],
                       env=env(**kw), capture_output=True, text=True, timeout=300)
    return r, out, cards, time.time() - t0


def t_unattended(tmp):
    sc = 0.1
    r, out, cards, secs = run_card(tmp, 'unattended', XNN_TIME_SCALE=str(sc))
    check('unattended rc 0', r.returncode == 0, r.stderr[-400:])
    check('unattended ends within its ceiling', secs <= X.MAX_RUN_SECS * sc + 15, '%.1f s' % secs)
    s = open(os.path.join(out, 'SUMMARY.txt')).read()
    check('unattended survey done', s.startswith('RESULT survey=done'), s[:60])
    g = open(os.path.join(out, 'guide.txt')).read()
    check('unattended intro shown', ' intro shown ' in g, g)
    check('unattended survey ok', ' survey ok ' in g, g)
    a = open(os.path.join(out, 'answers.txt')).read()
    # no window on the host (no PyGTK): the question is recorded as never asked, not answered
    check('unattended every question has a line', all(('%s=' % q['id']) in a for q in X.QUESTIONS), a)
    check('unattended window told to quit', open(os.path.join(cards, 'osd.txt')).read().startswith('QUIT'))


def t_hang(tmp):
    sc = 0.05
    r, out, cards, secs = run_card(tmp, 'hang', XNN_TIME_SCALE=str(sc), XNN_TEST_HANG='1', XNN_NO_ASK='1')
    check('hang rc 0', r.returncode == 0, r.stderr[-400:])
    check('hang cut off in time', secs <= (8 + 60 + 2) * sc + 10, '%.1f s' % secs)
    check('hang RESULT timeout', open(os.path.join(out, 'SUMMARY.txt')).read().startswith('RESULT survey=timeout'))
    check('hang survey timeout logged', ' survey timeout ' in open(os.path.join(out, 'guide.txt')).read())
    check('hang no-answer', open(os.path.join(out, 'answers.txt')).read().strip() == 'readable=no-answer')


def t_finish(tmp):
    cards = cards_dir(os.path.join(tmp, 'fin'))
    r = subprocess.run([sys.executable, os.path.join(cards, 'xnn_run.py'), 'finish', cards, '1', cards],
                       env=env(XNN_TIME_SCALE='0.01'), capture_output=True, text=True, timeout=60)
    check('finish rc 0', r.returncode == 0, r.stderr[-300:])
    check('finish logged', 'finished saved=1' in open(os.path.join(cards, 'guide.txt')).read())
    check('finish window quit', open(os.path.join(cards, 'osd.txt')).read().startswith('QUIT'))


def t_safety():
    a = open(os.path.join(HERE, 'AppUpgrade')).read()
    code = '\n'.join(l for l in a.splitlines() if not l.lstrip().startswith('#'))
    check('safety bash -n', subprocess.run(['bash', '-n', os.path.join(HERE, 'AppUpgrade')]).returncode == 0)
    check('safety never remounts / rw', not re.search(r'remount,rw +/(\s|$|")', code))
    check('safety names no MICOM / GPS device', '/dev/micom' not in code and 'ttyPCH' not in code)
    p = open(RUN).read()
    survey_cmds = ' '.join(c for _, cmds in X.SURVEY for _, c, _ in cmds)
    check('safety survey reads no device node', '/dev/micom' not in survey_cmds and 'ttyPCH' not in survey_cmds
          and '/parameters' not in survey_cmds)
    check('safety survey sends nothing on D-Bus', 'dbus-send --' not in survey_cmds and 'dbus-send -' not in survey_cmds)
    check('safety run script writes no system path', 'remount' not in p)


def crc_signed(path):
    c = zlib.crc32(open(path, 'rb').read()) & 0xFFFFFFFF
    return c - 0x100000000 if c > 0x7FFFFFFF else c


def t_card(tmp):
    src = os.path.join(tmp, 'factory')
    os.makedirs(src)
    open(os.path.join(src, '.lge.upgrade.xml'), 'w', newline='').write(
        '<?xml version="1.0"?>\r\n<upgrade>\r\n<version>DH.TEST.SOP.10.031</version>\r\n'
        '<versionCountry>DH.TEST.SOP.10.031</versionCountry>\r\n<build-date>2023-07-12</build-date>\r\n</upgrade>\r\n')
    open(os.path.join(src, 'TEST_UPDATE.ver'), 'w', newline='').write(
        '+|1|DH.TEST|GN|TEST_UPDATE|3|0\r\nTEST_UPDATE|.lge.upgrade.xml|1|123|10|1\r\n'
        'TEST_UPDATE|AppUpgrade|2|456|20|1\r\nTEST_UPDATE|other.bin|3|789|30|0\r\n')
    out = os.path.join(tmp, 'card')
    os.makedirs(out)
    e = env(XNN_IN_TEST='1', G80_PLATFORM=PLATFORM)
    mk = os.path.join(HERE, 'make_card.sh')
    r = subprocess.run(['bash', mk, out, src], env=e, capture_output=True, text=True, timeout=120)
    check('card built', r.returncode == 0, (r.stdout + r.stderr)[-600:])
    if r.returncode != 0:
        return
    x = open(os.path.join(out, '.lge.upgrade.xml')).read()
    check('card version + 1', '<version>DH.TEST.SOP.10.032</version>' in x and
          '<versionCountry>DH.TEST.SOP.10.032</versionCountry>' in x, x)
    ver = open(os.path.join(out, 'TEST_UPDATE.ver')).read().splitlines()
    for name in ('AppUpgrade', '.lge.upgrade.xml'):
        f = os.path.join(out, name)
        line = [l for l in ver if l.split('|')[1:2] == [name]]
        want = '%d|%d' % (crc_signed(f), os.path.getsize(f))
        check('card .ver line for %s' % name, len(line) == 1 and '|'.join(line[0].split('|')[3:5]) == want,
              (line, want))
    check('card .ver other lines kept', 'TEST_UPDATE|other.bin|3|789|30|0' in ver)
    for f in ('xnn_run.py', 'x15_osd.py', 'x15_ask.py', 'x15_guide.py', 'x15_common.py', 'CARD_ID', 'BUILD.txt'):
        check('card has g80xnn/%s' % f, os.path.isfile(os.path.join(out, 'g80xnn', f)))
    check('card AppUpgrade is ours', open(os.path.join(out, 'AppUpgrade')).read() ==
          open(os.path.join(HERE, 'AppUpgrade')).read())
    # a second build keeps the reports and changes the card id
    os.makedirs(os.path.join(out, 'g80xnn', 'reports', 'xnn_1'))
    first = open(os.path.join(out, 'g80xnn', 'CARD_ID')).read()
    r = subprocess.run(['bash', mk, out, src], env=e, capture_output=True, text=True, timeout=120)
    check('card rebuild keeps reports', r.returncode == 0 and os.path.isdir(os.path.join(out, 'g80xnn', 'reports', 'xnn_1')))
    check('card rebuild new id', open(os.path.join(out, 'g80xnn', 'CARD_ID')).read() != first)
    # refusals
    m = os.path.join(tmp, 'mapcard')
    os.makedirs(os.path.join(m, 'Bin'))
    open(os.path.join(m, 'Bin', 'AppNavi'), 'w').write('x')
    r = subprocess.run(['bash', mk, m, src], env=e, capture_output=True, text=True, timeout=60)
    check('card refuses a map card', r.returncode != 0 and not os.path.exists(os.path.join(m, 'AppUpgrade')))
    c = os.path.join(tmp, 'cartridge')
    os.makedirs(os.path.join(c, 'g80apps', '.installer'))
    open(os.path.join(c, 'g80apps', '.installer', 'STATE'), 'w').write('state armed\naction install\n')
    r = subprocess.run(['bash', mk, c, src], env=e, capture_output=True, text=True, timeout=60)
    check('card refuses an armed cartridge', r.returncode != 0 and not os.path.exists(os.path.join(c, 'AppUpgrade')))


def t_lint():
    r = subprocess.run([sys.executable, os.path.join(GUIDE, 'py26_lint.py')] + ON_CARD, capture_output=True, text=True)
    check('lint py26', r.returncode == 0 and 'py26_lint PASS' in r.stdout, r.stdout[-600:])


def main():
    tmp = tempfile.mkdtemp(prefix='xnn_test_')
    try:
        t_texts()
        t_budget()
        t_survey(tmp)
        t_unattended(tmp)
        t_hang(tmp)
        t_finish(tmp)
        t_safety()
        t_card(tmp)
        t_lint()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print('%d checks, %d failed' % (PASSES[0] + len(FAILS), len(FAILS)))
    print('test_xnn %s' % ('PASS' if not FAILS else 'FAIL'))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
