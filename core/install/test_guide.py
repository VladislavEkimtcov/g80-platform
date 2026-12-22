#!/usr/bin/env python3
"""Host tests for apps/install/guide.py (spec 70 section 4.4, spec 60 section 4, AGENTS.md card rules).

    python3 apps/install/test_guide.py

1. TEXTS rules: every instruction <= 8 words and <= 60 characters; time = 4 s reading + the
   action (intros 8 s); progress <= 240 s; final line present.
2. Unattended runs (fake clock, nobody at the car) for every card and every result code end by
   themselves within the bound, show "Step n of N" + a whole-second countdown on every prompt, end
   with "Leave the card in." (job done, card disarmed) or "Bring the card to the Mac." (refused,
   failed, card left armed, no result), and close the screen.
3. Install result: "Launcher installed! Enjoy!" (self-dismissing, no tap step any more) -> final.
3b. The install card's start screen: the installer starts only after "Install Apps launcher"; Cancel or
   no tap (nobody at the car) -> no installer, "Cancelled - nothing was changed", ends by itself.
4. A late installer: the guide shows "Still working" and waits for it (never kills it); one that
   never ends: the guide gives up after STILL_MAX and says the install did not finish.
5. py26_lint on guide.py (x15_guide.py / x15_osd.py are linted by their own suite).
7. Restart (installer says restart=1): closing line, then "Restarting - wait one minute" (Step N of N) and
   the reset request after it; a unit still running -> "Restart the car to finish"; a request that
   could not be sent -> the same at once; never for a card left armed, "already" or without restart=1.
6. The start screen's version block (VersionStatus): texts within the rules; none on the unit, older,
   same, unit newer (launcher / shell), no shell answer, missing card VERSION lines; the factory app's
   --version is never run; the real ShellProbe answer and its 5 s kill.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, 'sdk', 'python', 'g80guide'))
sys.path.insert(0, HERE)
import guide as G  # noqa: E402

FAILS = []


def check(cond, what, detail=''):
    print('  %s  %s%s' % ('PASS' if cond else 'FAIL', what, '' if cond else '  ' + str(detail)))
    if not cond:
        FAILS.append(what)


def words(t):
    return len([w for w in t.split() if re.search(r'[A-Za-z0-9]', w)])


class Clock(object):
    def __init__(self):
        self.t = 1000.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class FakeIO(object):
    """installer_secs: how long the installer runs (None = forever); fg_at: clock time the shell
    logs FG (None = never)."""

    def __init__(self, clock, code, installer_secs=20.0, fg_at=None, ask='install', ask_secs=5.0, restart=None):
        self.clock, self.code, self.secs, self.fg_at = clock, code, installer_secs, fg_at
        self.restart, self.restart_calls = restart, []
        self.answer, self.ask_secs = ask, ask_secs
        self.asked = None
        self.shown = []
        self.started = None
        self.logs = []
        self.killed = False

    def ask(self):
        self.asked = self.clock()
        self.clock.sleep(self.ask_secs if self.answer != 'no-answer' else G.ASK_SECS)
        return self.answer

    def start_installer(self):
        self.started = self.clock()
        return 'h'

    def installer_done(self, h):
        return self.secs is not None and self.clock() - self.started >= self.secs

    def read_status(self):
        st = {'out': '/x', 'code': self.code, 'result': 'R'} if self.code else {'out': '/x'}
        if self.restart:
            st['restart'] = '1'
        return st

    def restart_unit(self, results):
        self.restart_calls.append((self.clock(), results))
        return self.restart

    def mark_fg(self):
        self.fg_mark = self.clock()

    def fg_seen(self):
        return self.fg_at is not None and self.clock() >= self.fg_at

    def show(self, lines):
        self.shown.append((self.clock(), lines))

    def log(self, t):
        self.logs.append(t)


def run(action, code, **kw):
    c = Clock()
    io = FakeIO(c, code, **kw)
    r = G.Runner(action, io, clock=c, sleep=c.sleep)
    out = r.run()
    return c, io, r, out


def screens_ok(io, n):
    """every shown screen: header Step i of n, prompts carry 'N s'."""
    for t, lines in io.shown:
        if lines is None:
            continue
        if not re.match(r'^Step [1-9][0-9]? of %d$' % n, lines[0]):
            return 'bad header %r' % (lines,)
        if len(lines) < 3:
            return 'short %r' % (lines,)
    return None


def main():
    print('1. TEXTS rules')
    for sid, (text, secs, kind) in sorted(G.TEXTS.items()):
        check(words(text) <= 8 and len(text) <= 60, '%s: %r <= 8 words, <= 60 chars' % (sid, text))
        if kind == 'action':
            check(secs == 25, '%s: leave-the-app action = 4 s reading + 21 s = 25 s' % sid)
        if kind == 'progress':
            check(0 < secs <= 240, '%s: progress max %d s <= 240' % (sid, secs))
        if sid.endswith('_intro'):
            check(secs == 8, '%s: intro 8 s' % sid)
        if kind == 'info' and not sid.endswith('_intro'):
            check(3 <= secs <= 8, '%s: result screen 3-8 s' % sid)
    check(words(G.STILL) <= 8 and len(G.STILL) <= 60, 'still-working text within the rules')
    check(G.TEXTS['final'][0] == 'Leave the card in.' and G.TEXTS['final_mac'][0] == 'Bring the card to the Mac.',
          'closing lines: Leave the card in. / Bring the card to the Mac.')
    check(G.TEXTS['i_ok'][0] == 'Launcher installed! Enjoy!' and 'i_tap' not in G.TEXTS,
          'install done: "Launcher installed! Enjoy!", no tap step')
    for sub in G.FINAL_SUB.values():
        check(words(sub) <= 8 and len(sub) <= 60, 'closing sub-line %r within the rules' % sub)
    check(G.TEXTS['i_progress'][0].endswith('do not turn off the car'),
          'progress (install + disarm) says do not turn off the car')
    check(G.ASK['options'] == ['Install Apps launcher', 'Cancel'], 'start screen buttons: Install Apps launcher / Cancel')
    check(words(G.ASK['text']) <= 8 and len(G.ASK['text']) <= 60, 'start question %r within the rules' % G.ASK['text'])
    check(G.ASK_SECS == 30, 'start screen: 4 s reading + 26 s to decide = 30 s, then Cancel')
    sys.path.insert(0, os.path.join(REPO, 'sdk', 'python', 'g80guide'))
    import x15_ask
    check(x15_ask.answer_value(G.ASK['options'][0]) == G.ASK_INSTALL, 'the install answer value matches x15_ask')
    for a in ('install', 'restore', 'stock', 'check'):
        b = G.unattended_bound(a)
        check(b < 1000, '%s: unattended bound %.0f s (incl. %d s late-installer wait)' % (a, b, G.STILL_MAX))

    print('2. unattended runs, every card and result code')
    codes = {'install': ['installed', 'already', 'installed_restart_failed', 'rolledback', 'nochange',
                         'selftest_failed', 'busy', 'rollback_failed', 'unit_newer', 'installed_armed',
                         'already_armed', None],
             'restore': ['restored', 'factory_already', 'restored_restart_failed', 'restore_incomplete', 'nochange',
                         'restored_armed', None],
             'stock': ['apps_off', 'not_installed', 'nochange', 'apps_off_armed', None],
             'check': ['check_ok', 'nochange']}
    done = ('installed', 'already', 'restored', 'factory_already', 'restored_restart_failed', 'apps_off',
            'not_installed', 'check_ok', 'installed_restart_failed')
    for action, cl in sorted(codes.items()):
        for code in cl:
            c, io, r, out = run(action, code)
            n = G.total_steps(action)
            secs = out['secs']
            last = [l for t, l in io.shown if l is not None][-1]
            want = 'Leave the card in.' if code in done else 'Bring the card to the Mac.'
            check(io.shown[-1][1] is None and last[1] == want and last[0] == 'Step %d of %d' % (n, n),
                  '%s/%s ends with %r (Step %d of %d) and closes the screen' % (action, code, want, n, n), last)
            err = screens_ok(io, n)
            check(err is None, '%s/%s every screen has Step n of %d' % (action, code, n), err)
            check(secs <= G.unattended_bound(action), '%s/%s ends by itself in %.0f s' % (action, code, secs))
            want_start = 5.0 if action == 'install' else 0.0   # install: after the tap on the start screen
            check(io.started is not None and out.get('installer_started') == want_start,
                  '%s/%s installer started %s' % (action, code, 'after the tap' if action == 'install' else 'with the intro'),
                  out.get('installer_started'))
            if code == 'installed':
                check(out['branch'] == ['i_ok'], 'install done: only the congratulations screen, no tap step', out)
                check(not any(l and l[2] == XG_SKIP for t, l in io.shown), 'install done: no "No response" screen')
                check(secs < 5 + 20 + 1.5 + 6 + 8 + 2, 'install (nobody at the car) takes %.1f s' % secs)
            if code == 'installed_armed':
                check(out['branch'] == ['i_ok'] and out['final'] == 'final_mac',
                      'installed but card left armed: same screens, then Bring the card to the Mac', out)
            if code == 'unit_newer':
                check(out['branch'] == ['i_newer', 'nochange'], 'unit newer: says so, then Nothing was changed', out)
    # countdown in whole seconds on the progress step
    c, io, r, out = run('install', 'installed', installer_secs=30)
    cds = [l[2] for t, l in io.shown if l and l[1] == G.TEXTS['i_progress'][0]]
    check(cds and all(re.match(r'^\d+ s$', x) or x == 'OK' for x in cds) and cds[0] == '240 s',
          'progress shows a whole-second countdown from 240 s', cds[:3])

    print('3. install result: congratulations screen, then the closing line')
    c, io, r, out = run('install', 'installed', installer_secs=12)
    ok = [l for t, l in io.shown if l and l[1] == 'Launcher installed! Enjoy!']
    shown = [l for t, l in io.shown if l is not None]
    idx = [i for i, l in enumerate(shown) if l[1] == 'Launcher installed! Enjoy!']
    check(ok and ok[0][0].endswith('of %d' % G.total_steps('install')) and ok[0][2] == '6 s' and idx
          and shown[-1][1] == 'Leave the card in.' and idx[0] < len(shown) - 1,
          'congratulations screen "Launcher installed! Enjoy!" (6 s) shown before the closing line', ok[:1])
    check(not any(l and l[2] == XG_SKIP for t, l in io.shown), 'no no-response screen')

    print('3b. start screen: Cancel / no tap')
    for ans in ('cancel', 'no-answer'):
        c, io, r, out = run('install', 'installed', ask=ans)
        last = [l for t, l in io.shown if l is not None][-1]
        check(io.started is None, '%s: the installer never starts' % ans)
        check(out['code'] == 'cancelled' and last[1] == 'Canceled - nothing was changed' and last[0] == 'Step 1 of 1'
              and io.shown[-1][1] is None, '%s: "Cancelled - nothing was changed", screen closed' % ans, (out, last))
        check(out['secs'] <= G.unattended_bound('install'), '%s: ends by itself in %.0f s' % (ans, out['secs']))
    check(G.unattended_bound('install') >= G.ASK_SECS + 15, 'unattended bound covers the start screen and its kill margin')

    print('4. late and stuck installers')
    c, io, r, out = run('install', 'installed', installer_secs=400)
    check(out.get('still_wait') == 'ended' and any(l and l[1] == G.STILL for t, l in io.shown), 'late installer: Still working, waited for it')
    prog = [x for x in r.results if x['id'] == 'i_progress'][0]
    check(prog['outcome'] == 'timeout' and out['code'] == 'installed', 'late installer: its result still used', (prog, out))
    c, io, r, out = run('install', 'installed', installer_secs=None)
    check(out.get('still_wait') == 'gave_up' and out['branch'] == ['i_unfinished'], 'stuck installer: gives up, "Install did not finish"', out)
    check(out['secs'] <= G.unattended_bound('install'), 'stuck installer: still ends in %.0f s' % out['secs'])

    print('5. py26 lint')
    rc = subprocess.call([sys.executable, os.path.join(REPO, 'sdk', 'python', 'g80guide', 'py26_lint.py'),
                          os.path.join(HERE, 'guide.py')])
    check(rc == 0, 'guide.py is Python 2.6 clean')

    print('6. start screen version block')
    versions()

    print('7. restart after an install / restore that changed files')
    restarts()

    print('test_guide %s' % ('PASS' if not FAILS else 'FAIL (%d)' % len(FAILS)))
    return 1 if FAILS else 0


def restarts():
    for k in ('reboot', 'reboot_wait'):
        check(G.TEXTS[k][0] == 'Restarting - wait one minute', '%s: "Restarting - wait one minute"' % k)
    check(G.TEXTS['reboot'][1] == 6 and G.TEXTS['reboot_wait'][1] == G.RESTART_WAIT <= 60,
          'restart: 4 s reading + 2 s, then at most %d s for the reset' % G.RESTART_WAIT)
    check('LgeDBus_ResetHWPeripheral array:byte:0,0' in G.RESET_CALL and '--dest=com.lge.car.micom /System' in G.RESET_CALL,
          'reset call = the factory updater\'s (com.lge.car.micom /System LgeDBus_ResetHWPeripheral [0,0])')
    closing = G.TEXTS['final'][0]
    for action, code in (('install', 'installed'), ('install', 'installed_restart_failed'),
                         ('restore', 'restored'), ('restore', 'restored_restart_failed')):
        c, io, r, out = run(action, code, restart='sent')
        n = G.total_steps(action)
        shown = [(t, l) for t, l in io.shown if l is not None]
        texts = [l[1] for t, l in shown]
        check(len(io.restart_calls) == 1 and out.get('restart') == 'not_done',
              '%s/%s: one reset request; unit still running -> restart=not_done' % (action, code), out)
        fin = [t for t, l in shown if l[1] == closing]
        rb = [l for t, l in shown if l[1] == 'Restarting - wait one minute']
        check(fin and fin[0] < io.restart_calls[0][0] and 'Restart the car to finish' not in texts[:texts.index(closing)],
              '%s/%s: closing line shown before the reset request, no early "Restart the car"' % (action, code), texts)
        check(rb and rb[0][0] == 'Step %d of %d' % (n, n) and rb[0][2] == 'The screen goes dark, then comes back.',
              '%s/%s: "Restarting" is Step %d of %d with its sub-line' % (action, code, n, n), rb[:1])
        check(any(l[3] == '60 s' for l in rb), '%s/%s: the wait counts down from 60 s' % (action, code))
        check(texts[-1] == 'Restart the car to finish' and io.shown[-1][1] is None,
              '%s/%s: still running -> "Restart the car to finish", screen closed' % (action, code), texts[-3:])
        check(screens_ok(io, n) is None, '%s/%s: every screen has Step n of %d' % (action, code, n), screens_ok(io, n))
        check(out['secs'] <= G.unattended_bound(action), '%s/%s: ends by itself in %.0f s' % (action, code, out['secs']))
    c, io, r, out = run('install', 'installed', restart='failed')
    texts = [l[1] for t, l in io.shown if l is not None]
    check(out.get('restart') == 'failed' and texts[-1] == 'Restart the car to finish' and texts.count('Restarting - wait one minute') > 0
          and not any(l and l[-1] == '60 s' for t, l in io.shown), 'request not sent: no 60 s wait, "Restart the car to finish"', texts[-3:])
    for code in ('already', 'installed_armed', 'nochange', 'unit_newer'):
        c, io, r, out = run('install', code, restart='sent')
        check(io.restart_calls == [] and 'restart' not in out, '%s with restart=1: no restart' % code, out)
    for action, code in (('stock', 'apps_off'), ('check', 'check_ok')):
        c, io, r, out = run(action, code, restart='sent')
        check(io.restart_calls == [], '%s/%s: no restart' % (action, code))
    c, io, r, out = run('install', 'installed')
    check(io.restart_calls == [] and [l for t, l in io.shown if l][-1][1] == closing,
          'installed without restart=1 (nothing replaced): ends with the closing line, no restart')


class FakeProbe(object):
    """stands in for ShellProbe: answers after `polls` polls (None = never: the 5 s limit is the
    real probe's job, tested below)."""
    made = []

    def __init__(self, answer, polls=2):
        self.answer, self.polls = answer, polls

    def __call__(self, exe):
        FakeProbe.made.append(exe)
        return self

    def poll(self):
        if self.polls is None:
            return None
        self.polls -= 1
        return self.answer if self.polls <= 0 else None


FACTORY_SHA = 'ab' * 32


OURS = 'ours: hello g80shell/1'


def unit_fixture(tmp, launcher=None, shell=OURS, card=('1.1.1', '1.0'), factory=True):
    """card dir + unit root under tmp. launcher: unit VERSION content (None = no file); shell: None (no
    file), 'factory' (factory hash) or 'ours'; card: (launcher, shell) VERSION lines (None = line missing)."""
    import shutil
    shutil.rmtree(tmp, True)
    cardd, root = os.path.join(tmp, 'card'), os.path.join(tmp, 'root')
    os.makedirs(os.path.join(cardd, 'g80apps', '.installer'))
    os.makedirs(os.path.join(root, 'usr_data', 'g80', 'launcher'))
    os.makedirs(os.path.join(root, 'app', 'bin'))
    m = ['ACTION install']
    if factory:
        m.append('FACTORY /app/bin/AppXMData %s DH.USA.SOP.10.031' % FACTORY_SHA)
    if card[0] is not None:
        m.append('VERSION launcher %s' % card[0])
    if card[1] is not None:
        m.append('VERSION shell %s' % card[1])
    open(os.path.join(cardd, 'g80apps', '.installer', 'manifest'), 'w').write('\n'.join(m) + '\n')
    if launcher is not None:
        open(os.path.join(root, 'usr_data', 'g80', 'launcher', 'VERSION'), 'w').write(launcher)
    if shell is not None:
        open(os.path.join(root, 'app', 'bin', 'AppXMData'), 'w').write(shell)
    return cardd, root


def fake_sha(path):
    return FACTORY_SHA if open(path).read() == 'factory' else 'cd' * 32


def status_run(tmp, answer='1.0', polls=2, **kw):
    cardd, root = unit_fixture(tmp, **kw)
    FakeProbe.made = []
    vs = G.VersionStatus(cardd, root=root, probe=FakeProbe(answer, polls), sha=fake_sha)
    seq = [vs.lines() for _ in range(6)]
    return seq


def versions():
    T = G.VER_TEXTS
    for k, v in sorted(T.items()):
        check(words(v) <= 8 and len(v) <= 60, 'VER_TEXTS %s %r <= 8 words, <= 60 chars' % (k, v))
    longest = 'x' * G.VER_MAX
    for k in ('v_car', 'v_card'):
        for fill in (longest, T['v_checking'], T['v_unknown']):
            t = T[k] % (fill, fill)
            check(len(t) <= 60 and words(t) <= 8, '%s worst case %r <= 60 chars' % (k, t))
    check(G.VER_SECS <= 5, 'shell --version limit %.0f s (screen not held longer)' % G.VER_SECS)
    check(G.clean_ver('1.2.3-very-long-version\x07') == '1.2.3-very-l', 'version strings cut to %d printable chars' % G.VER_MAX)
    check([G.vercmp('1.10', '1.9'), G.vercmp('1.0', '1'), G.vercmp('1.1.0', '1.1.1')] == [1, 0, -1],
          'vercmp as AppUpgrade: 1.10 > 1.9, 1.0 = 1, 1.1.0 < 1.1.1')
    tmp = os.path.join(os.environ.get('TMPDIR', '/tmp'), 'g80_test_guide_%d' % os.getpid())

    seq = status_run(tmp, launcher=None, shell='factory')
    check(seq[0] == ['On car:  launcher none   shell checking', 'On card: launcher 1.1.1   shell 1.0'],
          'first call: shows at once, shell "checking"', seq[0])
    check(seq[-1] == ['On car:  launcher none   shell none', 'On card: launcher 1.1.1   shell 1.0'],
          'none on the unit: none / none, no hint', seq[-1])
    check(FakeProbe.made == [], 'factory app: --version never run')

    seq = status_run(tmp, launcher=None, shell=None)
    check(seq[-1][0] == 'On car:  launcher none   shell none' and FakeProbe.made == [], 'no AppXMData: none, not run', seq[-1])

    seq = status_run(tmp, launcher='1.1.0\n', answer='1.0')
    check(seq[1][0] == 'On car:  launcher 1.1.0   shell checking' and len(seq[1]) == 2,
          'older: "checking" while the probe runs, no hint yet', seq[1])
    check(seq[-1] == ['On car:  launcher 1.1.0   shell 1.0', 'On card: launcher 1.1.1   shell 1.0',
                      'Install will update the car'], 'older launcher: update hint', seq[-1])
    check(len(FakeProbe.made) == 1 and FakeProbe.made[0].endswith('/app/bin/AppXMData'), 'our shell: --version run once')

    seq = status_run(tmp, launcher='1.1.1 \r\n', answer='1.0')
    check(seq[-1] == ['On car:  launcher 1.1.1   shell 1.0', 'On card: launcher 1.1.1   shell 1.0',
                      'Same versions - already installed'], 'same: already-installed hint', seq[-1])

    seq = status_run(tmp, launcher='1.2.0', answer='1.0', polls=None)
    check(seq[0][0] == 'On car:  launcher 1.2.0   shell checking' and seq[0][2] == 'Car is newer - Install changes nothing',
          'unit launcher newer: hint at once, even while the shell is checked', seq[0])
    seq = status_run(tmp, launcher='1.1.1', answer='1.1')
    check(seq[-1][2] == 'Car is newer - Install changes nothing' and seq[-1][0].endswith('shell 1.1'),
          'unit shell newer: newer hint', seq[-1])

    seq = status_run(tmp, launcher='1.1.0', answer='')
    check(seq[-1] == ['On car:  launcher 1.1.0   shell unknown', 'On card: launcher 1.1.1   shell 1.0'],
          'shell gives no answer: unknown, no hint (the installer does not compare it)', seq[-1])
    seq = status_run(tmp, launcher='1.1.0', factory=False)
    check(seq[-1][0].endswith('shell 1.0') and len(FakeProbe.made) == 1,
          'no FACTORY hash on the card: our shell (its mark) is still asked', seq[-1])
    seq = status_run(tmp, launcher='1.1.0', shell='stranger')
    check(seq[-1][0].endswith('shell unknown') and FakeProbe.made == [],
          'not the factory app and not our shell: unknown, never run', seq[-1])
    seq = status_run(tmp, launcher='1.1.0', shell='stranger', factory=False)
    check(seq[-1][0].endswith('shell unknown') and FakeProbe.made == [],
          'no FACTORY hash and not our shell: never run', seq[-1])
    big = os.path.join(tmp, 'big')
    open(big, 'wb').write(b'x' * ((1 << 16) - 5) + G.SHELL_MARK + b'y' * 100)
    check(G.is_our_shell(big) and not G.is_our_shell(os.path.join(tmp, 'nope')),
          'is_our_shell: finds the mark across a block edge; a missing file is not ours')

    for card, want in ((('1.1.1', None), 'On card: launcher 1.1.1   shell unknown'),
                       ((None, '1.0'), 'On card: launcher unknown   shell 1.0'),
                       ((None, None), 'On card: launcher unknown   shell unknown')):
        seq = status_run(tmp, launcher='1.1.0', card=card)
        check(seq[-1][1] == want and seq[-1][2] == 'Card version unknown - Install changes nothing',
              'missing VERSION line(s) %r: unknown + hint' % (card,), seq[-1])
    for ln in [l for shown in seq for l in shown]:
        check(len(ln) <= 60, 'shown line %r <= 60 chars' % ln)

    # the real ShellProbe (G80_TEST_NOSU: no su on the host): answer, and the 5 s limit
    import time as _t
    os.environ['G80_TEST_NOSU'] = '1'
    exe = os.path.join(tmp, 'AppXMData_fake')
    open(exe, 'w').write('#!/bin/sh\necho "AppXMData 1.0.7 built today"\n')
    os.chmod(exe, 0o755)
    p = G.ShellProbe(exe)
    end = _t.time() + 5
    while p.poll() is None and _t.time() < end:
        _t.sleep(0.05)
    check(p.result == '1.0.7', 'ShellProbe: first line, second word', p.result)
    open(exe, 'w').write('#!/bin/sh\nexec sleep 30\n')
    t0 = _t.time()
    p = G.ShellProbe(exe, secs=1.0)
    while p.poll() is None and _t.time() - t0 < 10:
        _t.sleep(0.05)
    check(p.result == '' and _t.time() - t0 < 3 and p.p.poll() is not None,
          'ShellProbe: no answer within the limit -> killed, empty (%.1f s)' % (_t.time() - t0))
    del os.environ['G80_TEST_NOSU']

    import inspect
    import x15_ask
    sig = inspect.signature(x15_ask.main)
    check(sig.parameters['status_fn'].default is None, 'x15_ask.main status_fn is optional (CarPlay card unchanged)')
    src = open(os.path.join(HERE, 'guide.py')).read()
    check("'--ask', answers, self.card]" in src, 'the start screen child gets the card dir')
    # the unit sets its wall clock during an install (16 years in one step, car log 2026-12-09)
    check(src.index('x15_common.steady_time()') < src.index('import x15_guide as XG'),
          'guide.py asks for the steady clock before x15_guide binds clock=time.time')
    out = subprocess.Popen([sys.executable, '-c', """
import sys, time
sys.path.insert(0, sys.argv[1])
real, off, up = time.time, [0.0], [70.0]
time.time = lambda: real() + off[0]
import x15_common as C
C.kuptime = lambda: up[0]
print(C.steady_time())
import x15_guide
a, w = time.time(), time.strftime('%Y')
off[0] = 5e8; b = time.time()
off[0] = -5e8; up[0] += 2; c = time.time()
print(b == a, c == a + 2, a > 1e9, time.strftime('%Y') == w, C.steady_time())
""", os.path.join(REPO, 'sdk', 'python', 'g80guide')], stdout=subprocess.PIPE, stderr=subprocess.STDOUT).communicate()[0]
    check(out.decode().split() == ['True'] * 5 + ['False'], 'steady_time: waits do not follow the wall clock, dates do',
          out.decode())
    import shutil
    shutil.rmtree(tmp, True)


XG_SKIP = G.XG.TEXTS['skip']

if __name__ == '__main__':
    sys.exit(main())
