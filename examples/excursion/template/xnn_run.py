# -*- coding: utf-8 -*-
"""Excursion NN: unit survey, the template excursion (docs/excursion_cookbook.md). Head unit Python 2.6,
host tests Python 3.

A read-only look at the head unit, the first card to run on a unit nobody has measured yet: software
versions, Python and the modules a card can use, storage, input devices, the display, the command-line
tools present. Then one touch question (what only a person can see). Writes nothing outside the report.

    xnn_run.py survey <report dir>                    the measurement (no screen): SUMMARY.txt, facts.txt
    xnn_run.py run <report dir> <card files dir>      steps 1-2 and the question on the screen
    xnn_run.py finish <card files dir> <saved 1|0>    step 3, the closing screen; ends the window

The screen is x15_osd.py (big text, one instruction at a time); the question is x15_ask.py (big buttons).
Environment (tests): XNN_ROOT prefixes every unit path, XNN_TIME_SCALE scales every wait, XNN_NO_OSD=1
runs without a window, XNN_NO_ASK=1 skips the question window, XNN_TEST_HANG=1 makes the survey hang.

To make your own excursion: change SURVEY (what to measure), TEXTS/SUBS/STEPS (what the owner sees),
QUESTIONS (only what the card cannot measure) and summary(). Keep the shape: every step has a time
limit, a run with nobody at the car ends by itself, and the report is complete either way.
"""
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

CARD_VERSION = 'NN.1'
ROOT = os.environ.get('XNN_ROOT', '')
PY = sys.executable or 'python'

# Every instruction on the screen: <= 8 words, <= 60 characters, plain words (the tests check it).
# SUBS are the small lines under the countdown; they are not instructions.
TEXTS = {
    'intro': 'Unit survey',
    'survey': 'Checking - please wait',
    'finished': 'Finished. Remove the card.',
    'finished_unsaved': 'Finished. Report kept in the car.',
    'ok': 'OK',
    'skip': 'No response - moving on',
}
SUBS = {
    'intro': 'About 2 minutes. One question at the end. Nothing in the car changes.',
    'finished': 'Keep this card. Nothing to write down.',
    'finished_unsaved': 'It copies on the next run. Nothing to write down.',
}
# (id, seconds). intro = reading only (8 s); survey = the machine's own work, a few seconds, cut off at
# 60; finished = 12 s. The question comes between 2 and 3 (12 s, x15_ask), then the report is saved.
STEPS = (('intro', 8), ('survey', 60), ('finished', 12))
N_STEPS = 3
OK_SECS = 1.5
SKIP_SECS = 2.0
# What only a person can see: at most 6 questions, 12 s each, no tap = 'no-answer'.
QUESTIONS = [
    {'id': 'readable', 'text': 'Could you read the big text from your seat?',
     'options': ['Yes', 'Too small', 'Did not see it']},
]
Q_SECS = 12
# The whole run with nobody at the car must end by itself within this (seconds, before scaling).
MAX_RUN_SECS = 8 + 60 + 1.5 + len(QUESTIONS) * (Q_SECS + 1) + 10 + 12 + 30

# What the survey measures: (report file, [(title, shell command, deadline s)]). Read-only commands only.
# Never: open /dev/micom or a GPS tty, cat /sys/module/*/parameters (can block forever), send on a bus,
# call an OEM D-Bus method, write outside the report. Missing tools just print "not found".
SURVEY = (
    ('unit.txt', [
        ('version.txt', 'cat %(R)s/etc/version.txt 2>/dev/null || echo "(no /etc/version.txt)"', 3),
        ('uname', 'uname -a', 3),
        ('uptime', 'cat /proc/uptime', 3),
        ('boot id', 'cat /proc/sys/kernel/random/boot_id', 3),
        ('cpu', 'grep -E "model name|^processor" /proc/cpuinfo', 3),
        ('memory', 'head -5 /proc/meminfo', 3),
    ]),
    ('python.txt', [
        ('python', 'python -V', 5),
        ('modules', 'for m in hashlib json sqlite3 ctypes subprocess threading gtk gobject glib dbus; do '
                    'python -c "import $m" >/dev/null 2>&1 && echo "$m yes" || echo "$m no"; done', 40),
    ]),
    ('storage.txt', [
        ('df', 'df', 5),
        ('mounts', 'cat /proc/mounts', 3),
    ]),
    ('input.txt', [
        ('devices', 'cat /proc/bus/input/devices', 3),
        ('nodes', 'ls -lR /dev/input', 3),
    ]),
    ('display.txt', [
        ('DISPLAY', 'echo "DISPLAY=$DISPLAY"', 2),
        ('root window', 'command -v xwininfo >/dev/null && xwininfo -root | grep -E "Width|Height|Depth" '
                        '|| echo "xwininfo not found"', 5),
        ('framebuffer', 'cat /sys/class/graphics/fb*/virtual_size 2>/dev/null', 3),
    ]),
    ('tools.txt', [
        ('tools', 'for t in bash busybox gzip timeout xdotool sha256sum md5sum cmp diff dbus-send gcc strace '
                  'tcpdump sqlite3 xwd xwininfo setsid sudo; do '
                  'p=$(command -v $t 2>/dev/null); echo "$t ${p:-not found}"; done', 10),
    ]),
    ('processes.txt', [
        ('ps', 'ps ax 2>/dev/null || ps', 5),
    ]),
)


def scale():
    try:
        return max(0.001, float(os.environ.get('XNN_TIME_SCALE', '1')))
    except ValueError:
        return 1.0


def secs_of(step_id):
    for i, s in STEPS:
        if i == step_id:
            return s
    raise KeyError(step_id)


def write(path, text):
    tmp = path + '.new'
    f = open(tmp, 'w')
    try:
        f.write(text)
    finally:
        f.close()
    os.rename(tmp, path)


def first_line(path):
    try:
        f = open(path)
        try:
            return f.readline().strip()
        finally:
            f.close()
    except (IOError, OSError):
        return ''


def run_cmd(cmd, timeout):
    import x15_common
    return x15_common.run_cmd(cmd, timeout=timeout)


# ------------------------------------------------------------------ the measurement
def survey(out):
    if os.environ.get('XNN_TEST_HANG') == '1':
        time.sleep(3600)
    t0 = time.time()
    outputs = {}
    for fname, cmds in SURVEY:
        parts = []
        for title, cmd, secs in cmds:
            text = run_cmd(cmd % {'R': ROOT}, secs)
            outputs[title] = text
            parts.append('--- %s ($ %s)\n%s' % (title, cmd % {'R': ROOT}, text.rstrip('\n')))
        write(os.path.join(out, fname), '\n'.join(parts) + '\n')
    facts = summarize(outputs)
    facts['survey_secs'] = '%.1f' % (time.time() - t0)
    keys = sorted(facts)
    write(os.path.join(out, 'facts.txt'), ''.join(['%s=%s\n' % (k, facts[k]) for k in keys]))
    write(os.path.join(out, 'SUMMARY.txt'), summary(facts))
    return 0


def summarize(o):
    """The survey's raw text -> one flat dict of facts (also what decides the next card)."""
    f = {'card_version': CARD_VERSION, 'python': sys.version.split()[0]}
    vers = [l.strip() for l in o.get('version.txt', '').splitlines() if l.strip() and not l.startswith('(')]
    # /etc/version.txt can list every region's build, one per line: never take only the first line
    f['unit_versions'] = ' '.join(vers) or '-'
    mods = {}
    for line in o.get('modules', '').splitlines():
        w = line.split()
        if len(w) == 2:
            mods[w[0]] = w[1]
    for m in ('hashlib', 'gtk', 'dbus', 'sqlite3', 'ctypes'):
        f['py_' + m] = mods.get(m, '?')
    f['input_devices'] = str(o.get('devices', '').count('N: Name='))
    names = []
    for line in o.get('devices', '').splitlines():
        if line.startswith('N: Name='):
            names.append(line[len('N: Name='):].strip().strip('"'))
    f['input_names'] = ','.join(names) or '-'
    w = h = '?'
    for line in o.get('root window', '').splitlines():
        line = line.strip()
        if line.startswith('Width:'):
            w = line.split(':', 1)[1].strip()
        elif line.startswith('Height:'):
            h = line.split(':', 1)[1].strip()
    f['screen'] = '%sx%s' % (w, h)
    missing = []
    for line in o.get('tools', '').splitlines():
        if line.endswith('not found'):
            missing.append(line.split()[0])
    f['tools_missing'] = ','.join(missing) or '-'
    f['killed'] = str(sum([1 for v in o.values() if '(killed after' in v]))
    return f


def summary(f):
    lines = ['RESULT survey=done python=%s gtk=%s screen=%s' % (f['python'], f['py_gtk'], f['screen']),
             '',
             'Unit: %s' % f['unit_versions'],
             'Python %s: hashlib %s, gtk %s, dbus %s, sqlite3 %s, ctypes %s'
             % (f['python'], f['py_hashlib'], f['py_gtk'], f['py_dbus'], f['py_sqlite3'], f['py_ctypes']),
             'Input devices (%s): %s' % (f['input_devices'], f['input_names']),
             'Screen: %s' % f['screen'],
             'Tools missing: %s' % f['tools_missing'],
             'Commands cut off at their deadline: %s' % f['killed']]
    return '\n'.join(lines) + '\n'


# ------------------------------------------------------------------ the screen
class Screen(object):
    """The x15_osd message file: header, big line, countdown/result, small lines."""

    def __init__(self, cards):
        self.path = os.path.join(cards, 'osd.txt')
        self.proc = None
        self.cards = cards

    def show(self, header, big, sub='', extra=''):
        write(self.path, '%s\n%s\n%s\n%s\n' % (header, big, sub, extra))

    def start(self):
        if os.environ.get('XNN_NO_OSD') == '1' or self.proc is not None:
            return
        osd = os.path.join(self.cards, 'x15_osd.py')
        if os.path.isfile(osd):
            self.proc = subprocess.Popen([PY, osd, self.path])
            write(os.path.join(self.cards, 'osd.pid'), '%d\n' % self.proc.pid)

    def quit(self):
        write(self.path, 'QUIT\n')
        if self.proc is not None:
            end = time.time() + 3
            while self.proc.poll() is None and time.time() < end:
                time.sleep(0.05)
            self.proc = None


def header(n):
    return 'Step %d of %d' % (n, N_STEPS)


def countdown(screen, n, step_id, text, done_fn, log, extra=''):
    """Show one step with a live countdown until done_fn() is true or the time is up.
    -> 'ok' | 'timeout' | 'shown' (a reading step with no done_fn)."""
    sc = scale()
    limit = secs_of(step_id) * sc
    t0 = time.time()
    while True:
        left = limit - (time.time() - t0)
        if done_fn is not None and done_fn():
            screen.show(header(n), text, TEXTS['ok'], extra)
            log('%s ok %.1f s' % (step_id, time.time() - t0))
            time.sleep(OK_SECS * sc)
            return 'ok'
        if left <= 0:
            if done_fn is None:
                log('%s shown %.1f s' % (step_id, time.time() - t0))
                return 'shown'
            screen.show(header(n), text, TEXTS['skip'], extra)
            log('%s timeout %.1f s' % (step_id, time.time() - t0))
            time.sleep(SKIP_SECS * sc)
            return 'timeout'
        screen.show(header(n), text, '%d s' % int(left / sc + 0.999), extra)
        time.sleep(min(0.25 * sc, max(0.001, left)))


def ask(out, cards, log):
    """The question window (x15_ask), bounded: no tap = no-answer; a window that cannot open or hangs
    is recorded as such, never waited for."""
    answers = os.path.join(out, 'answers.txt')
    if os.environ.get('XNN_NO_ASK') == '1':
        write(answers, ''.join(['%s=no-answer\n' % q['id'] for q in QUESTIONS]))
        log('ask skipped (XNN_NO_ASK)')
        return
    errf = open(os.path.join(out, 'ask.out'), 'w')
    code = ('import sys; sys.path.insert(0, %r); import xnn_run, x15_ask; '
            'sys.exit(x15_ask.main(%r, None, build_fn=lambda f: xnn_run.QUESTIONS, q_secs=xnn_run.Q_SECS, '
            'header="Question - tap an answer"))' % (cards, answers))
    p = subprocess.Popen([PY, '-c', code], stdout=errf, stderr=errf)
    end = time.time() + (len(QUESTIONS) * (Q_SECS + 1) + 10) * scale()
    while p.poll() is None and time.time() < end:
        time.sleep(0.1 * scale())
    if p.poll() is None:
        try:
            p.kill()
        except OSError:
            pass
        p.wait()
        log('ask killed at its deadline')
    else:
        log('ask rc=%s' % p.returncode)
    errf.close()
    got = {}
    try:
        for line in open(answers):
            if '=' in line:
                k, v = line.strip().split('=', 1)
                got[k] = v
    except (IOError, OSError):
        pass
    # every question gets a line: an answer, no-answer, or unasked (the window never came up)
    write(answers, ''.join(['%s=%s\n' % (q['id'], got.get(q['id'], 'unasked')) for q in QUESTIONS]))


def run(out, cards):
    glog = open(os.path.join(out, 'guide.txt'), 'a')

    def log(msg):
        glog.write('%s %s\n' % (time.strftime('%H:%M:%S'), msg))
        glog.flush()

    screen = Screen(cards)
    screen.show(header(1), TEXTS['intro'], '', SUBS['intro'])
    screen.start()
    log('card %s start' % CARD_VERSION)
    countdown(screen, 1, 'intro', TEXTS['intro'], None, log, SUBS['intro'])

    errf = open(os.path.join(out, 'survey.err'), 'w')
    child = subprocess.Popen([PY, os.path.abspath(__file__), 'survey', out], stdout=errf, stderr=errf)
    res = countdown(screen, 2, 'survey', TEXTS['survey'], lambda: child.poll() is not None, log)
    if res == 'timeout':
        try:
            os.kill(child.pid, 9)
        except OSError:
            pass
        child.wait()
        write(os.path.join(out, 'SUMMARY.txt'), 'RESULT survey=timeout\n\nThe survey did not end in time.\n')
    else:
        log('survey rc=%s' % child.returncode)
        if child.returncode != 0 and not os.path.isfile(os.path.join(out, 'SUMMARY.txt')):
            write(os.path.join(out, 'SUMMARY.txt'), 'RESULT survey=error\n\nThe survey failed (survey.err).\n')
    errf.close()

    screen.quit()                       # one window at a time: the question window takes the screen
    ask(out, cards, log)
    log('save')
    glog.close()
    return 0


def osd_alive(cards):
    try:
        pid = int(first_line(os.path.join(cards, 'osd.pid')))
        os.kill(pid, 0)
        return True
    except (ValueError, OSError):
        return False


def finish(cards, saved, logdir=None):
    screen = Screen(cards)
    key = 'finished' if saved else 'finished_unsaved'
    glog = None
    if logdir:
        glog = open(os.path.join(logdir, 'guide.txt'), 'a')

    def log(msg):
        if glog is not None:
            glog.write('%s %s\n' % (time.strftime('%H:%M:%S'), msg))
            glog.flush()

    screen.show(header(3), TEXTS[key], '', SUBS[key])
    if not osd_alive(cards):
        screen.start()
    countdown(screen, 3, 'finished', TEXTS[key], None, log, SUBS[key])
    log('finished saved=%d' % int(saved))
    screen.quit()
    if glog is not None:
        glog.close()
    return 0


def main(argv):
    import x15_common
    x15_common.steady_time()          # before x15_ask: the unit sets its clock while cards run
    if len(argv) == 2 and argv[0] == 'survey':
        return survey(argv[1])
    if len(argv) == 3 and argv[0] == 'run':
        return run(argv[1], argv[2])
    if len(argv) in (3, 4) and argv[0] == 'finish':
        return finish(argv[1], argv[2] == '1', argv[3] if len(argv) == 4 else None)
    sys.stderr.write(__doc__ or '')
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
