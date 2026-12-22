# -*- coding: utf-8 -*-
"""Guided screens for the armed Apps cartridge (spec 70 section 4.4, spec 60 section 4; AGENTS.md "the card
commands the owner").
Head unit Python 2.6 (+ PyGTK for the screen), host tests Python 3 (apps/install/test_guide.py).

    python guide.py <card dir> <installer copy> <guide dir>     (exec'd by AppUpgrade)
    python guide.py --osd <message file>                        (the screen process)
    python guide.py --ask <answers file> [<card dir>]           (the install card's start screen;
                                                                 card dir: show the version block)

Reuses tools/excursion15/x15_guide.py (steps, countdown, OK / no-response) and x15_osd.py (the big
text window) unchanged; both are copied next to this file on the card. The only change to the
screen is its place: x15_osd's module constants are set before its main() runs, so the window sits
at the bottom of the display and does not cover the SiriusXM Data tile (home screen, upper left)
the owner has to tap.

Install card (owner, 2026-11-30): instead of a countdown that starts the install by itself, the first
screen offers two big touch buttons, "Install Apps launcher" and "Cancel" (x15_ask.py, as the CarPlay
card's start screen, with its live countdown). The installer runs only after "Install Apps launcher";
Cancel or no tap within ASK_SECS = nothing changes and the card stays armed (it offers Update again).

Flow: intro (the installer starts as a child at the same moment; on the install card the tap on
"Install Apps launcher" replaces the intro) -> progress (ends when the
installer ends, which includes the disarm of the card: "do not turn off the car" stays up until the
card is disarmed, spec 70 section 4.3; countdown = the installer's maximum time) -> the result screens
for the result code the installer wrote (G80CP_STATUS) -> a closing line: "Leave the card in."
when the job is done and the card disarmed, else "Bring the card to the Mac." The guide never kills
the installer: after the progress time it shows "Still working" until the installer ends (at most
STILL_MAX more seconds, then it ends anyway and says the install did not finish). A run with
nobody at the car ends by itself; the report is the installer's REPORT.txt plus guide.txt.

Restart (owner, 2026-12-01): the home screen reads its icons and labels only at start. When the installer
says restart=1 (an install / restore that replaced files and disarmed the card) the closing line is
followed by "Restarting - wait one minute": the guide first writes restart.txt (its log so far) into the
report folder and syncs, then asks the MICOM to reset the unit exactly as the factory updater does
(DHAVN_Upgrade src/util/reboot.cpp dbusReset; MOSTManager's reset timer sends the same call):
com.lge.car.micom /System LgeDBus_ResetHWPeripheral [0,0] on the session bus, as meego. A unit that is
still running RESTART_WAIT s later shows "Restart the car to finish" and guide.txt says
restart=not_done; a call that could not be sent: restart=failed, same screen.
"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import x15_common  # noqa: E402
x15_common.steady_time()        # before x15_guide: the unit may set its clock during an install
import x15_guide as XG  # noqa: E402

# id: (text, seconds, kind). kind: info (no action), progress (installer runs), action (the owner
# does something; detected), final. One table so test_guide.py can check the rules.
TEXTS = {
    'i_intro': ('Installing Apps', 8, 'info'),
    'i_cancelled': ('Canceled - nothing was changed', 8, 'final'),
    'i_progress': ('Installing - do not turn off the car', 240, 'progress'),
    'i_ok': ('Launcher installed! Enjoy!', 6, 'info'),   # 4 s reading + 2 s, then it dismisses itself
    'i_already': ('Apps is already installed', 3, 'info'),
    'i_newer': ('This car has a newer Apps', 6, 'info'),
    'i_undone': ('Install undone', 6, 'info'),
    'i_unfinished': ('Install did not finish', 6, 'info'),
    'r_intro': ('Restoring SiriusXM Data', 8, 'info'),
    'r_progress': ('Restoring - do not turn off the car', 240, 'progress'),
    'r_ok': ('SiriusXM Data is back', 6, 'info'),
    'r_incomplete': ('Restore not finished', 6, 'info'),
    's_intro': ('Turning Apps off', 8, 'info'),
    's_progress': ('One moment - do not turn off the car', 60, 'progress'),
    's_ok': ('Apps is off from the next start', 6, 'info'),
    's_none': ('Apps is not installed', 6, 'info'),
    'c_intro': ('Checking this car', 8, 'info'),
    'c_progress': ('Checking - do not turn off the car', 120, 'progress'),
    'c_ok': ('Check done - nothing was changed', 6, 'info'),
    'nochange': ('Nothing was changed', 6, 'info'),
    'busy': ('Another update is still running', 6, 'info'),
    'restart': ('Restart the car to finish', 6, 'info'),
    'reboot': ('Restarting - wait one minute', 6, 'info'),          # 4 s reading + 2 s, then the reset
    'reboot_wait': ('Restarting - wait one minute', 60, 'wait'),    # the reset happens during this
    'final': ('Leave the card in.', 8, 'final'),
    'final_mac': ('Bring the card to the Mac.', 8, 'final'),
}
FINAL_SUB = {'final': '', 'final_mac': 'The report is on the card.', 'i_cancelled': '',
             'reboot': 'The screen goes dark, then comes back.',
             'reboot_wait': 'The screen goes dark, then comes back.', 'restart': ''}
# result codes after which the installer may ask for a restart (never with the card left armed)
RESTART_CODES = ('installed', 'installed_restart_failed', 'restored', 'restored_restart_failed')
RESTART_WAIT = 60        # s the guide waits for the reset before it says "Restart the car to finish"
RESET_CALL = ('dbus-send --session --type=method_call --dest=com.lge.car.micom /System '
              'com.lge.car.micom.system.LgeDBus_ResetHWPeripheral array:byte:0,0')
# The install card's first screen (x15_ask.py): one question, two buttons. 4 s reading + 26 s to decide.
ASK = {'id': 'start', 'text': 'Install the Apps launcher on this car?',
       'options': ['Install Apps launcher', 'Cancel']}
ASK_SECS = 30
ASK_HEADER = 'G80 Apps - tap a button'
ASK_INSTALL = 'install-apps-launcher'          # x15_ask.answer_value of the first option
# The start screen's version block (below the buttons, above the countdown): what is on the head unit
# versus on this card, plus one hint line that mirrors the installer's version gate (spec 70 section 4.2;
# the installer decides, these lines only tell). Version strings are cut to VER_MAX characters.
VER_TEXTS = {
    'v_car': 'On car:  launcher %s   shell %s',
    'v_card': 'On card: launcher %s   shell %s',
    'v_none': 'none',                 # not installed on the unit (shell: the factory app is there)
    'v_checking': 'checking',         # the shell's --version is still running (at most VER_SECS)
    'v_unknown': 'unknown',           # no answer / no VERSION line
    'v_newer': 'Car is newer - Install changes nothing',
    'v_same': 'Same versions - already installed',
    'v_update': 'Install will update the car',
    'v_cardbad': 'Card version unknown - Install changes nothing',
}
VER_MAX = 12
VER_SECS = 5.0           # the shell's --version limit (as AppUpgrade run_version)
STILL = 'Still working - do not turn off the car'
STILL_MAX = 600          # extra seconds the guide waits for a late installer (never kills it)
PROGRESS_SKIP = 'Still working - please wait'
TITLE = {'install': 'Apps', 'restore': 'SiriusXM Data', 'stock': 'Apps', 'check': 'Apps'}
PREFIX = {'install': 'i', 'restore': 'r', 'stock': 's', 'check': 'c'}
# result codes after which the card is disarmed (the installer adds "_armed" when the disarm failed)
DONE = ('installed', 'already', 'installed_restart_failed', 'restored', 'factory_already',
        'restored_restart_failed', 'apps_off', 'not_installed')
ALL_CODES = (None, 'busy', 'check_ok', 'nochange', 'selftest_failed', 'rolledback', 'unit_newer') + DONE + tuple(
    c + '_armed' for c in DONE)
FG_RE = os.environ.get('G80CP_FG_RE', r'FG request')
SHELL_LOG = '/usr_data/g80/log/shell.log'


def branch(action, code):
    """Result step ids (before the final step) for the installer's result code (None = no result)."""
    if code == 'busy':
        return ['busy']
    if code and code.endswith('_armed'):
        code = code[:-len('_armed')]         # same screens; only the closing line differs (final_id)
    if action == 'install':
        return {'installed': ['i_ok'], 'already': ['i_already'],
                'installed_restart_failed': ['i_ok', 'restart'], 'rolledback': ['i_undone'],
                'nochange': ['nochange'], 'selftest_failed': ['nochange'],
                'unit_newer': ['i_newer', 'nochange'],
                'check_ok': ['c_ok']}.get(code, ['i_unfinished'])
    if action == 'restore':
        return {'restored': ['r_ok'], 'factory_already': ['r_ok'], 'restored_restart_failed': ['r_ok', 'restart'],
                'nochange': ['nochange'], 'check_ok': ['c_ok']}.get(code, ['r_incomplete'])
    if action == 'stock':
        return {'apps_off': ['s_ok'], 'not_installed': ['s_none']}.get(code, ['nochange'])
    return {'check_ok': ['c_ok']}.get(code, ['nochange'])


def final_id(action, code):
    """The closing line: the card stays in the car when its job is done and it is disarmed (or it was
    only a check); anything else (refused, failed, card left armed, no result) sends it to the Mac."""
    if code in DONE or code == 'check_ok':
        return 'final'
    return 'final_mac'


def total_steps(action):
    """N for "Step n of N": intro (not on the install card: its start screen is the question) +
    progress + the longest result branch + final."""
    longest = 0
    for code in ALL_CODES:
        longest = max(longest, len(branch(action, code)))
    n = (1 if action == 'install' else 2) + longest + 1
    if action in ('install', 'restore'):          # a restart run: result + closing line + "Restarting"
        lr = max([len([s for s in branch(action, c) if s != 'restart']) for c in RESTART_CODES])
        n = max(n, (1 if action == 'install' else 2) + lr + 2)
    return n


def make_step(sid, scale_secs=None):
    text, secs, kind = TEXTS[sid]
    detect = {'progress': 'exit_done', 'action': 'touch'}.get(kind, 'none')
    if kind == 'progress':
        return XG.Step(sid, text, secs, detect, skip_text=PROGRESS_SKIP)
    return XG.Step(sid, text, secs, detect)


def message(view, offset, n_total, final=False):
    """x15_osd message lines for a Guide view; offset = steps shown before this Guide."""
    if view['state'] in ('none', 'done'):
        return None
    head = 'Step %d of %d' % (int(view['step'].split('/')[0]) + offset, n_total)
    text = TEXTS[view['id']][0]
    if final:
        return ['Step %d of %d' % (n_total, n_total), text, FINAL_SUB.get(view['id'], ''), '%d s' % view['left']]
    if view['state'] == 'prompt':
        return [head, text, '%d s' % view['left']]
    return [head, text, view['text']]          # "OK" (green) or the no-response text (amber)


def unattended_bound(action):
    """Upper bound of an unattended run in seconds (the installer runs to its progress maximum)."""
    p = PREFIX.get(action, 'c')
    first = ASK_SECS + 15 if action == 'install' else TEXTS[p + '_intro'][1]   # the ask screen + its kill margin
    t = first + TEXTS[p + '_progress'][1] + XG.SKIP_SECS + STILL_MAX
    if action in ('install', 'restore'):        # a restart that does not happen
        t += TEXTS['reboot'][1] + TEXTS['reboot_wait'][1] + TEXTS['restart'][1]
    worst = 0.0
    for code in ALL_CODES:
        b = TEXTS[final_id(action, code)][1]
        for sid in branch(action, code):
            b += TEXTS[sid][1] + (XG.SKIP_SECS if TEXTS[sid][2] == 'action' else 0)
        worst = max(worst, b)
    return t + worst


class Runner(object):
    """The whole guided run, with every outside effect injected (test_guide.py drives it with a fake
    clock). io: ask() -> 'install' | 'cancel' | 'no-answer' (install card only),
    start_installer() -> handle, installer_done(handle) -> bool, read_status() -> dict,
    fg_seen() -> bool (shell log since mark_fg()), mark_fg(), show(lines or None), log(text),
    restart_unit(results text) -> 'sent' | 'failed' (returns; the unit resets some time later)."""

    def __init__(self, action, io, clock=time.time, sleep=time.sleep, scale=1.0):
        self.action, self.io, self.clock, self.sleep = action, io, clock, sleep
        self.scale = float(scale)
        self.n = total_steps(action)
        self.results = []
        self.outcome = {}

    def _run_guide(self, steps, offset, feed=None, final_ids=()):
        g = XG.Guide(steps, clock=self.clock, log=self.io.log, time_scale=self.scale)
        g.start()
        last_id = None
        while not g.done:
            now = self.clock()
            if feed:
                ev = feed(g)
                if ev:
                    g.feed(ev, now)
            g.tick(now)
            if g.done:
                break
            v = g.view(now)
            if v['id'] != last_id:
                last_id = v['id']
                if self.on_step:
                    self.on_step(v['id'])
            self.io.show(message(v, offset, self.n, final=v['id'] in final_ids))
            self.sleep(0.25)
        self.results.extend(g.results())
        return g

    on_step = None

    def run(self):
        p = PREFIX.get(self.action, 'c')
        t0 = self.clock()
        handle = [None]
        first = [make_step(p + '_intro'), make_step(p + '_progress')]
        if self.action == 'install':
            # the owner decides: nothing runs before "Install Apps launcher" is tapped
            ans = self.io.ask()
            self.outcome['ask'] = ans
            self.io.log('guide: start screen answer %s' % ans)
            if ans != 'install':
                self.outcome['code'] = 'cancelled'
                self.outcome['branch'] = []
                self.outcome['final'] = 'i_cancelled'
                n, self.n = self.n, 1
                self._run_guide([make_step('i_cancelled')], 0, final_ids=('i_cancelled',))
                self.n = n
                self.io.show(None)
                self.outcome['secs'] = round(self.clock() - t0, 2)
                return self.outcome
            first = [make_step(p + '_progress')]

        def start_hook(sid):
            if sid == first[0].id and handle[0] is None:
                handle[0] = self.io.start_installer()
                self.outcome['installer_started'] = round(self.clock() - t0, 2)
        self.on_step = start_hook

        def feed_progress(g):
            if g.i == len(first) - 1 and handle[0] is not None and self.io.installer_done(handle[0]):
                return {'kind': 'exit'}
            return None
        self._run_guide(first, 0, feed_progress)
        self.on_step = None
        # never leave a half-run installer: wait (bounded) with "Still working"
        if handle[0] is not None and not self.io.installer_done(handle[0]):
            self.io.log('guide: installer still running after the progress time')
            end = self.clock() + STILL_MAX * self.scale
            while not self.io.installer_done(handle[0]) and self.clock() < end:
                self.io.show(['Step %d of %d' % (len(first), self.n), STILL, ''])
                self.sleep(0.5)
            self.outcome['still_wait'] = 'ended' if self.io.installer_done(handle[0]) else 'gave_up'
        st = self.io.read_status() if handle[0] is not None else {}
        if handle[0] is not None and not self.io.installer_done(handle[0]):
            st = dict(st)
            st['code'] = None
        code = st.get('code')
        self.outcome['code'] = code
        self.outcome['result'] = st.get('result')
        ids = branch(self.action, code)
        fin = final_id(self.action, code)
        restart = st.get('restart') == '1' and code in RESTART_CODES and handle[0] is not None
        if restart:
            ids = [s for s in ids if s != 'restart']     # the guide restarts the unit itself
            self.n = max(self.n, len(first) + len(ids) + 2)   # total_steps already counts it
        self.outcome['branch'] = ids
        self.outcome['final'] = fin
        steps = [make_step(s) for s in ids] + [make_step(fin)] + ([make_step('reboot')] if restart else [])

        def on_b(sid):
            if TEXTS.get(sid, ('', 0, ''))[2] == 'action':
                self.io.mark_fg()
        self.on_step = on_b

        def feed_b(g):
            if 0 <= g.i < len(steps) and steps[g.i].detect == 'touch' and self.io.fg_seen():
                return {'kind': 'touch', 'px': 0, 'py': 0}
            return None
        offset = len(first)
        self._run_guide(steps, offset, feed_b, final_ids=('reboot',) if restart else ('final', 'final_mac'))
        self.on_step = None
        if restart:
            self.restart()
        self.io.show(None)
        self.outcome['secs'] = round(self.clock() - t0, 2)
        return self.outcome


    def restart(self):
        """Ask for the reset, then wait (bounded) on the "Restarting" screen; still running after that:
        "Restart the car to finish". Never waits forever."""
        r = self.io.restart_unit(XG.format_results(self.results))
        self.io.log('guide: restart request %s' % r)
        if r == 'sent':
            self._run_guide([make_step('reboot_wait')], 0, final_ids=('reboot_wait',))
            r = 'not_done'
            self.io.log('guide: still running %d s after the restart request' % RESTART_WAIT)
        self.outcome['restart'] = r
        self._run_guide([make_step('restart')], 0, final_ids=('restart',))


# ---------------------------------------------------------------- versions for the start screen
def vercmp(a, b):
    """-1, 0 or 1 for dotted numeric versions, as AppUpgrade vercmp (awk x+0: leading digits, else 0)."""
    def num(x):
        m = re.match(r'\s*([0-9]+)', x)
        return int(m.group(1)) if m else 0
    x, y = a.split('.'), b.split('.')
    for i in range(max(len(x), len(y))):
        p = num(x[i]) if i < len(x) else 0
        q = num(y[i]) if i < len(y) else 0
        if p != q:
            return -1 if p < q else 1
    return 0


def clean_ver(v):
    """A version string fit for the screen: printable, no spaces, at most VER_MAX characters."""
    v = ''.join([c for c in (v or '') if 32 < ord(c) < 127])
    return v[:VER_MAX]


def card_versions(manifest):
    """(launcher, shell) from the card's VERSION lines; '' for a missing line or file."""
    got = {'launcher': '', 'shell': ''}
    try:
        for ln in open(manifest):
            p = ln.split()
            if len(p) >= 3 and p[0] == 'VERSION' and p[1] in got and not got[p[1]]:
                got[p[1]] = clean_ver(p[2])
    except (IOError, OSError):
        pass
    return got['launcher'], got['shell']


def factory_shas(manifest, target='/app/bin/AppXMData'):
    out = []
    try:
        for ln in open(manifest):
            p = ln.split()
            if len(p) >= 3 and p[0] == 'FACTORY' and p[1] == target:
                out.append(p[2].lower())
    except (IOError, OSError):
        pass
    return out


def sha256_file(path):
    import hashlib
    h = hashlib.sha256()
    f = open(path, 'rb')
    try:
        while True:
            b = f.read(65536)
            if not b:
                break
            h.update(b)
    finally:
        f.close()
    return h.hexdigest()


def version_hint(unit_l, unit_s, card_l, card_s):
    """The hint id for the start screen, as the installer will decide (spec 70 section 4.2), or None.
    unit_*: a version, '' = not installed, None = not known (still checking / no answer: only a newer
    launcher can be told then)."""
    if not card_l or not card_s:
        return 'v_cardbad'                       # the installer fails its checks: nothing changes
    pairs = [(unit_l, card_l), (unit_s, card_s)]
    for u, c in pairs:
        if u and vercmp(u, c) == 1:
            return 'v_newer'
    if unit_l is None or unit_s is None:
        return None                              # wait for the shell's answer
    if not unit_l and not unit_s:
        return None                              # nothing on the unit: a plain first install
    if unit_l == card_l and unit_s == card_s:
        return 'v_same'
    return 'v_update'


SHELL_MARK = b'hello g80shell/1'


def is_our_shell(path, mark=SHELL_MARK):
    """The file carries the shell's protocol greeting (as AppUpgrade is_our_shell; a file test, nothing
    is run). Never raises."""
    try:
        f = open(path, 'rb')
    except (IOError, OSError):
        return False
    try:
        tail = b''
        while True:
            block = f.read(1 << 16)
            if not block:
                return False
            if mark in tail + block:
                return True
            tail = block[-len(mark):]
    except (IOError, OSError):
        return False
    finally:
        f.close()


class ShellProbe(object):
    """The unit's shell "--version" in the background (as AppUpgrade run_version: as meego, 5 s limit,
    first line, second word). poll() -> None while it runs, then the version ('' = no answer)."""

    def __init__(self, exe, clock=time.time, secs=VER_SECS):
        import subprocess
        import tempfile
        self.clock, self.secs = clock, secs
        self.exe = exe
        self.t0 = clock()
        self.out = tempfile.TemporaryFile()
        if os.environ.get('G80_TEST_NOSU'):
            argv = [exe, '--version']
        else:
            argv = ['su', 'meego', '-c', "'%s' --version" % exe]
        self.p = subprocess.Popen(argv, stdout=self.out, stderr=subprocess.STDOUT, stdin=open(os.devnull),
                                  close_fds=True)
        self.result = None

    def poll(self):
        if self.result is not None:
            return self.result
        if self.p.poll() is None:
            if self.clock() - self.t0 < self.secs:
                return None
            try:
                self.p.kill()
                self.p.wait()
            except OSError:
                pass
            if not os.environ.get('G80_TEST_NOSU'):
                # killing su leaves its child running: end the probe itself, as the installer does (only
                # it has "--version" in its argv; the running app 25 has not)
                os.system("pkill -9 -f '%s --version' >/dev/null 2>&1" % self.exe)
            self.result = ''
            return self.result
        self.out.seek(0)
        first = (self.out.read(4096).decode('latin-1', 'replace').splitlines() or [''])[0].split()
        self.result = clean_ver(first[1]) if len(first) >= 2 else ''
        return self.result


class VersionStatus(object):
    """lines() -> the start screen's version block; called on every tick of the ask screen. The first
    call only shows "checking" (the window comes up at once); the next one hashes the unit's shell and,
    unless it is the factory app (never run that) or missing, starts the --version probe."""

    def __init__(self, card, root=None, probe=ShellProbe, sha=sha256_file):
        self.root = os.environ.get('G80_ROOT', '') if root is None else root
        man = os.path.join(card, 'g80apps', '.installer', 'manifest')
        self.card_l, self.card_s = card_versions(man)
        self.factory = factory_shas(man)
        self.probe_cls, self.sha = probe, sha
        self.unit_l = self._launcher()
        self.unit_s = None                   # None = not known yet
        self.stage = 'init'
        self.probe = None

    def _launcher(self):
        try:
            f = open(os.path.join(self.root + '/usr_data/g80', 'launcher', 'VERSION'))
            first = f.readline()
            f.close()
        except (IOError, OSError):
            return ''
        return clean_ver(first.replace(' ', '').strip())

    def _step(self):
        if self.stage == 'init':
            self.stage = 'start'
            return
        if self.stage == 'start':
            self.stage = 'done'
            exe = self.root + '/app/bin/AppXMData'
            if not os.path.isfile(exe):
                self.unit_s = ''
                return
            try:
                h = self.sha(exe).lower()
            except (IOError, OSError):
                h = ''
            if h and h in self.factory:
                self.unit_s = ''                 # the factory SiriusXM Data app: no shell installed
                return
            if not is_our_shell(exe):
                self.unit_s = 'unknown'          # not our shell (factory app of another version?): never run it
                return
            try:
                self.probe = self.probe_cls(exe)
                self.stage = 'probe'
            except Exception:
                self.unit_s = 'unknown'
            return
        if self.stage == 'probe':
            v = self.probe.poll()
            if v is not None:
                self.unit_s = v or 'unknown'
                self.stage = 'done'

    def lines(self):
        try:
            self._step()
        except Exception:
            self.unit_s, self.stage = 'unknown', 'done'

        def show(v):
            if v is None:
                return VER_TEXTS['v_checking']
            return v or VER_TEXTS['v_none']
        car_s = self.unit_s
        out = [VER_TEXTS['v_car'] % (show(self.unit_l), show(car_s)),
               VER_TEXTS['v_card'] % (self.card_l or VER_TEXTS['v_unknown'], self.card_s or VER_TEXTS['v_unknown'])]
        # checking or no answer: not compared (the installer skips an empty answer too)
        hint = version_hint(self.unit_l, None if car_s in (None, 'unknown') else car_s, self.card_l, self.card_s)
        if hint:
            out.append(VER_TEXTS[hint])
        return out


# ---------------------------------------------------------------- the real head-unit side
class UnitIO(object):
    def __init__(self, card, installer, gdir, action):
        self.card, self.installer, self.gdir, self.action = card, installer, gdir, action
        self.msgf = os.path.join(gdir, 'msg.txt')
        self.statusf = os.path.join(gdir, 'status.txt')
        self.osd = None
        self.osd_starts = 0          # a screen that keeps dying is not restarted forever
        self.lines = []
        self.fg_off = 0
        self.fg_re = re.compile(FG_RE)

    def log(self, text):
        self.lines.append('%.2f %s' % (time.time(), text))

    def show(self, lines):
        try:
            if lines is None:
                self._write(['QUIT'])
                return
            self._write(lines)
            if (self.osd is None or self.osd.poll() is not None) and self.osd_starts < 3:
                self.osd_starts += 1
                import subprocess
                err = open(os.path.join(self.gdir, 'osd_err.txt'), 'a')
                self.osd = subprocess.Popen([sys.executable, os.path.abspath(__file__), '--osd', self.msgf],
                                            stdout=err, stderr=err, close_fds=True)
        except Exception as e:      # a screen problem must never stop the install
            self.log('guide: screen error %r' % (e,))

    def _write(self, lines):
        tmp = self.msgf + '.new'
        f = open(tmp, 'w')
        f.write('\n'.join(lines) + '\n')
        f.close()
        os.rename(tmp, self.msgf)

    def ask(self):
        """The start screen (x15_ask.py in a child process, full screen, two buttons). Bounded: the
        child ends by itself after ASK_SECS; it is killed 15 s later at the latest."""
        import subprocess
        answers = os.path.join(self.gdir, 'ask.txt')
        try:
            os.unlink(answers)
        except OSError:
            pass
        env = dict(os.environ)
        env['X15_TIME_SCALE'] = str(time_scale())
        try:
            out = open(os.path.join(self.gdir, 'ask_out.txt'), 'a')
            p = subprocess.Popen([sys.executable, os.path.abspath(__file__), '--ask', answers, self.card], env=env,
                                 stdout=out, stderr=out, stdin=open(os.devnull), close_fds=True)
        except Exception as e:
            self.log('guide: start screen did not start: %r' % (e,))
            return 'no-answer'
        end = time.time() + ASK_SECS * time_scale() + 15
        while p.poll() is None and time.time() < end:
            time.sleep(0.25)
        if p.poll() is None:
            self.log('guide: start screen did not end: killed')
            try:
                p.kill()
                p.wait()
            except OSError:
                pass
        try:
            for ln in open(answers):
                if ln.startswith(ASK['id'] + '='):
                    v = ln.strip().split('=', 1)[1]
                    return 'install' if v == ASK_INSTALL else ('cancel' if v == 'cancel' else 'no-answer')
        except (IOError, OSError):
            pass
        return 'no-answer'

    def start_installer(self):
        import subprocess
        env = dict(os.environ)
        env['G80CP_CHILD'] = '1'
        env['G80CP_STATUS'] = self.statusf
        out = open(os.path.join(self.gdir, 'installer_out.txt'), 'w')
        self.log('guide: starting the installer')
        try:
            return subprocess.Popen(['/bin/bash', self.installer, '-SD'], env=env, stdout=out, stderr=out,
                                    stdin=open(os.devnull), close_fds=True)
        except Exception as e:
            self.log('guide: installer did not start: %r' % (e,))
            return 'failed'

    def installer_done(self, h):
        return h == 'failed' or h.poll() is not None

    def read_status(self):
        st = {}
        try:
            for ln in open(self.statusf):
                if '=' in ln:
                    k, v = ln.rstrip('\n').split('=', 1)
                    st[k] = v
        except (IOError, OSError):
            pass
        return st

    def restart_unit(self, results):
        """Evidence first (restart.txt in the report folder, synced), then the factory updater's reset.
        'sent' once dbus-send accepted the call, else 'failed'. Never raises."""
        out = self.read_status().get('out') or '/tmp'
        try:
            boot_id = open('/proc/sys/kernel/random/boot_id').read().strip()
        except (IOError, OSError):
            boot_id = 'unknown'
        rw = card_rw(out)
        try:
            f = open(os.path.join(out, 'restart.txt'), 'w')
            f.write('restart requested %s boot_id %s\n' % (time.strftime('%Y-%m-%d %H:%M:%S'), boot_id))
            f.write(results)
            f.write('\n'.join(self.lines) + '\n')
            f.close()
        except (IOError, OSError) as e:
            self.log('guide: restart.txt not written: %r' % (e,))
        if rw:
            os.system('sync; mount -n -o remount,ro %s 2>/dev/null' % shq(rw))
        os.system('sync')
        bus = session_bus()
        if not bus:
            self.log('guide: restart: no session bus address (UISM environment)')
            return 'failed'
        self.log('guide: restart: %s' % RESET_CALL)
        rc = os.system("su meego -c 'env %s %s' </dev/null >/dev/null 2>&1" % (bus, RESET_CALL))
        return 'sent' if rc == 0 else 'failed'

    def mark_fg(self):
        try:
            self.fg_off = os.path.getsize(SHELL_LOG)
        except OSError:
            self.fg_off = 0

    def fg_seen(self):
        try:
            if os.path.getsize(SHELL_LOG) < self.fg_off:
                self.fg_off = 0          # rotated
            f = open(SHELL_LOG)
            f.seek(self.fg_off)
            data = f.read(65536)
            f.close()
        except (IOError, OSError):
            return False
        return bool(self.fg_re.search(data))


def session_bus():
    """DBUS_SESSION_BUS_ADDRESS=... of the UI session, from UISM's environment (as AppUpgrade live_swap),
    or '' when it cannot be found."""
    for d in os.listdir('/proc'):
        if not d.isdigit():
            continue
        try:
            argv0 = open('/proc/%s/cmdline' % d).read().split('\0')[0]
            if not argv0.endswith('UIStateManagerDaemon'):
                continue
            for kv in open('/proc/%s/environ' % d).read().split('\0'):
                if kv.startswith('DBUS_SESSION_BUS_ADDRESS=') and "'" not in kv:
                    return kv
        except (IOError, OSError):
            continue
    return ''


def card_action(card):
    a = os.environ.get('G80CP_ACTION', '')
    if a:
        return a
    try:
        for ln in open(os.path.join(card, 'g80apps', '.installer', 'manifest')):
            p = ln.split()
            if len(p) >= 2 and p[0] == 'ACTION':
                return p[1]
    except (IOError, OSError):
        pass
    return 'check'


def time_scale():
    try:
        s = float(os.environ.get('G80CP_TIME_SCALE', '1'))
    except ValueError:
        s = 1.0
    return min(1.0, max(0.05, s))


def unit_main(card, installer, gdir):
    lock = '/tmp/g80cp_guide.pid'
    action = card_action(card)
    io = UnitIO(card, installer, gdir, action)
    try:
        old = int(open(lock).read().strip() or '0')
    except (IOError, OSError, ValueError):
        old = 0
    if old > 1 and old != os.getpid():
        try:
            os.kill(old, 0)
            alive = True
        except OSError:
            alive = False
        if alive:                    # one guided run at a time: say so and end
            io.show(['Apps', TEXTS['busy'][0], ''])
            time.sleep(6)
            io.show(None)
            return 0
    open(lock, 'w').write('%d\n' % os.getpid())
    outcome = {}
    try:
        r = Runner(action, io, scale=time_scale())
        outcome = r.run()
        results = r.results
    except Exception as e:
        io.log('guide: error %r' % (e,))
        results = []
        io.show(None)
        if not os.path.exists(io.statusf):      # the installer never ran: run it without screens
            h = io.start_installer()
            end = time.time() + 900
            while not io.installer_done(h) and time.time() < end:
                time.sleep(1)
    st = io.read_status()
    out = st.get('out')
    if not out:
        # the installer never ran (Cancel, no tap): the guide's own log still goes into the card's report folder
        out = os.path.join(card, 'g80probe', '%s_%s_%d' % ('cancel' if outcome.get('code') == 'cancelled' else action,
                                                         time.strftime('%Y%m%d_%H%M%S'), os.getpid()))
        rw = card_rw(out)
        try:
            os.makedirs(out)
        except OSError:
            out = '/tmp'
        if rw:
            os.system('sync; mount -n -o remount,ro %s 2>/dev/null' % shq(rw))
    # the installer remounts the card read-only as its last act: write guide.txt inside a short rw window
    remounted = card_rw(out)
    try:
        f = open(os.path.join(out, 'guide.txt'), 'w')
        f.write('guide action=%s outcome=%r\n' % (action, outcome))
        f.write(XG.format_results(results))
        f.write('\n'.join(io.lines) + '\n')
        f.close()
    except (IOError, OSError):
        pass
    if remounted:
        os.system('sync; mount -n -o remount,ro %s 2>/dev/null' % shq(remounted))
    try:
        os.system('sync')
        os.unlink(lock)
    except OSError:
        pass
    if os.path.basename(gdir).startswith('g80cp_guide_') and os.path.dirname(gdir) == '/tmp':
        import shutil
        shutil.rmtree(gdir, True)
    return 0


def shq(path):
    """path as one shell word (a USB stick labelled "NO NAME" mounts at /rw_data/media/NO NAME)."""
    return "'" + path.replace("'", "'\\''") + "'"


def card_rw(path):
    """If path lies on a read-only mount (the card after the installer's finish), remount that mount
    read-write and return its mount point (the caller remounts it ro again); else None. Never raises."""
    try:
        best = ''
        opts = ''
        for line in open('/proc/mounts'):
            f = line.split()
            if len(f) < 4:
                continue
            mp = f[1].replace('\\040', ' ')
            if (path == mp or path.startswith(mp.rstrip('/') + '/')) and len(mp) > len(best):
                best, opts = mp, f[3]
        if best and best != '/' and 'ro' in opts.split(','):
            if os.system('mount -n -o remount,rw %s 2>/dev/null' % shq(best)) == 0:
                return best
    except (IOError, OSError):
        pass
    return None


def ask_main(path, card=None):
    import x15_ask
    status_fn = None
    if card:
        try:
            status_fn = VersionStatus(card).lines
        except Exception as e:      # no version block rather than no start screen
            sys.stderr.write('version status error %r\n' % (e,))
    return x15_ask.main(path, None, build_fn=lambda facts: [ASK], q_secs=ASK_SECS, header=ASK_HEADER,
                        status_fn=status_fn)


def osd_main(path):
    import x15_osd
    x15_osd.H = 250
    x15_osd.Y = 720 - x15_osd.H - 14          # bottom band: the SiriusXM Data / Apps tile stays free
    return x15_osd.main(path)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--osd':
        sys.exit(osd_main(sys.argv[2]))
    if len(sys.argv) in (3, 4) and sys.argv[1] == '--ask':
        sys.exit(ask_main(sys.argv[2], sys.argv[3] if len(sys.argv) == 4 else None))
    if len(sys.argv) != 4:
        sys.stderr.write(__doc__)
        sys.exit(2)
    sys.exit(unit_main(sys.argv[1], sys.argv[2], sys.argv[3]))
