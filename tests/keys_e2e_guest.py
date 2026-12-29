# -*- coding: utf-8 -*-
"""Emulator only (emulator_keys.sh): SEEK and the wheel's other buttons through the real launcher (1.13.0), Xorg and UISM, with the
setting "SEEK controls app music" (1.18.0; on by default since 1.21.0) off and on. The
button device is a uinput stand-in with the car's ids, the app a test service (say.py) that says what is asked here.
Guest root, Python 2.6; the launcher and its helper run as meego.

    keys_e2e_guest.py            the checks (they restart the launcher for the setting, and leave it as they found it)
    keys_e2e_guest.py live       the switch pressed in Settings while music plays: emulator_keys.sh presses it at each "TURN" line
    keys_e2e_guest.py set on|off     only the setting, for other tests: written as Settings does, and the launcher restarted
    keys_e2e_guest.py press CODE [CODE ...]     only the device: once the launcher holds it, these keys, 1.5 s apart
                                 (SHOW=<command>: its output before the first key and after each)"""
import fcntl
import os
import re
import signal
import struct
import subprocess
import sys
import time

LOG, LLOG, SP = '/log_data/log/log.log', '/usr_data/g80/log/launcher.log', '/rw_data/tmp/keysapp'
NEXT, PREV, PANEL_NEXT, MUTE, VOICE = 64, 65, 16, 63, 59
RES = [0, 0]


def out(s):
    sys.stdout.write('%8.2f %s\n' % (time.time() % 10000, s))
    sys.stdout.flush()


def check(good, what):
    RES[0 if good else 1] += 1
    out('%s %s' % ('PASS' if good else 'FAIL', what))


class Buttons(object):
    """The car's button device (016e:0002): udev names it /dev/input/micom/buttons."""

    def __init__(self):
        self.fd = os.open('/dev/uinput', os.O_WRONLY)
        fcntl.ioctl(self.fd, 0x40045564, 1)
        for c in range(1, 256):
            fcntl.ioctl(self.fd, 0x40045565, c)
        os.write(self.fd, struct.pack('80sHHHHi', 'LGE IVI MICOM Buttons (emulated)', 0x19, 0x016E, 2, 1, 0) + '\0' * (4 * 64 * 4))
        fcntl.ioctl(self.fd, 0x5501)

    def key(self, code, val):
        for e in ((1, code, val), (0, 0, 0)):
            os.write(self.fd, struct.pack('llHHi', 0, 0, *e))

    def press(self, code, secs=0.1):
        self.key(code, 1)
        time.sleep(secs)
        self.key(code, 0)


class Tail(object):
    def __init__(self, path, want):
        self.path, self.want = path, re.compile(want)
        self.pos = os.path.exists(path) and os.stat(path).st_size or 0

    def new(self, wait=0.0):
        time.sleep(wait)
        if not os.path.exists(self.path):
            return []
        f = open(self.path)
        f.seek(self.pos)
        d = f.read()
        self.pos = f.tell()
        f.close()
        return [m.group(0) for m in [self.want.search(x) for x in d.split('\n')] if m]

    def until(self, what, secs=8.0):
        got, end = [], time.time() + secs
        while time.time() < end:
            got += self.new(0.1)
            if [x for x in got if what in x]:
                return True
        return False


def say(line):
    n = 1
    while os.path.exists('%s/c%d' % (SP, n)) or os.path.exists('%s/d%d' % (SP, n)):
        n += 1
    f = open(SP + '/t', 'w')
    f.write(line + '\n')
    f.close()
    os.rename(SP + '/t', '%s/c%d' % (SP, n))


def helper():
    """[(pid, uid)] of g80launcher --keys."""
    got = []
    for p in os.listdir('/proc'):
        try:
            if p.isdigit() and '--keys' in open('/proc/%s/cmdline' % p).read().split('\0'):
                got.append((int(p), os.stat('/proc/' + p).st_uid))
        except (IOError, OSError):
            pass
    return got


def until(f, secs):
    end = time.time() + secs
    while time.time() < end and not f():
        time.sleep(0.05)
    return bool(f())


STATE, KILLED = '/usr_data/g80/state/launcher.json', [0]


def boss():
    p = subprocess.Popen(['pidof', 'g80launcher'], stdout=subprocess.PIPE).communicate()[0].split()
    return [int(x) for x in p if '--keys' not in open('/proc/%s/cmdline' % x).read()]


def kill():
    """Never three in 60 s: the shell would take the launcher for broken and leave it off until the next boot."""
    time.sleep(max(0, KILLED[0] + 62 - time.time()))
    subprocess.call(['pkill', '-9', '-x', 'g80launcher'])
    KILLED[0] = time.time()


def setting(text, apps=('keysapp',)):
    """As the switches in Settings write it (text: the file): the launcher reads it at its start (the shell starts it again)."""
    old = boss()
    kill()
    f = open(STATE, 'w')
    f.write(text + '\n')
    f.close()
    subprocess.call(['chown', '--reference=' + os.path.dirname(STATE), STATE])
    pids = ['/rw_data/tmp/%s/pid.txt' % a for a in apps]
    for p in pids:
        if os.path.exists(p):
            os.unlink(p)
    # the shell waits up to 30 s; then the apps' services: a starting one forgets what it was told before
    return until(lambda: boss() and boss() != old and not [p for p in pids if not os.path.exists(p)], 60)


def state():
    return os.path.exists(STATE) and open(STATE).read() or None


def put_back(was):
    kill()
    if was is None:
        os.unlink(STATE)
    else:
        open(STATE, 'w').write(was)


def seek_setting(on, apps=('keysapp',)):
    return setting('{"focus": "settings", "seek_to_apps": %s}' % (on and 'true' or 'false'), apps)


def nobody_holds():
    """The button device can be grabbed, so nobody else has it."""
    fd = os.open('/dev/input/micom/buttons', os.O_RDONLY)
    try:
        try:
            fcntl.ioctl(fd, 0x40044590, 1)                # EVIOCGRAB
            fcntl.ioctl(fd, 0x40044590, 0)
            return True
        except IOError:
            return False
    finally:
        os.close(fd)


def tails():
    return Tail(LOG, r'KEY P\[F\d\]'), Tail(SP + '/recv.txt', r'^(audio|keys) .*'), Tail(LLOG, r'(keys|audio|settings): .*')


def switched_off(b):
    """The setting off: the helper runs (for MENU, launcher 1.19.0), and SEEK is the car's."""
    check(seek_setting(False), 'the launcher runs, the setting is off')
    time.sleep(4)
    car, app, llog = tails()
    say('audio want music driver')
    check(app.until('audio yes music'), 'the app has the music')
    time.sleep(6)
    check(len(helper()) == 1 and not nobody_holds(), 'the helper runs and holds the buttons')
    car.new()
    app.new()
    b.press(NEXT)
    got = car.new(1.5)
    check(got == ['KEY P[F6]'] and app.new() == [], 'SEEK is the car\'s, with the app\'s music on: %r' % got)
    say('keys on')
    check(app.until('keys ready'), 'an app that asks for the other buttons gets them')
    say('keys off')
    say('audio done music end')


def live():
    b = Buttons()
    time.sleep(4)
    was = state()
    check(seek_setting(False), 'the launcher runs, the setting is off')
    time.sleep(4)
    b.press(37)                      # HOME: closes the car's "Navigation is unavailable" pop-up, which came with our card
    time.sleep(2)
    car, app, llog = tails()
    say('audio want music driver')
    check(app.until('audio yes music'), 'the app has the music')
    say('keys on')
    check(app.until('keys ready'), 'and may have the voice button')
    b.press(NEXT)
    got = car.new(1.5)
    check(got == ['KEY P[F6]'] and app.new() == [], 'SEEK is the car\'s: %r' % got)
    out('TURN on')
    check(llog.until('settings: SEEK controls app music on', 60), 'switched on in Settings')
    time.sleep(1)
    car.new()
    app.new()
    b.press(NEXT)
    got = app.new(1.0)
    check(got == ['audio key next 1', 'audio key next 0'] and car.new() == [], 'SEEK is the app\'s: %r' % got)
    out('TURN off')
    check(llog.until('settings: SEEK controls app music off', 60), 'switched off in Settings')
    car.new(0.5)
    app.new()
    for key, name in ((NEXT, 'F6'), (VOICE, 'F1'), (MUTE, 'F5')):
        b.press(key)
        got = car.new(1.5)
        check(got == ['KEY P[%s]' % name], 'the car\'s again: %r' % got)
    b.press(MUTE)
    check(app.new() == [], 'the app hears nothing of them')
    out('TURN on')
    check(llog.until('settings: SEEK controls app music on', 60), 'on once more')
    time.sleep(1)
    car.new()
    app.new()
    b.key(NEXT, 1)
    check(app.until('audio key next 1', 2), 'SEEK is held down')
    out('TURN off')
    check(llog.until('settings: SEEK controls app music off', 60), 'and switched off under it')
    time.sleep(0.5)
    b.key(NEXT, 0)
    check(app.until('audio key next 0', 5), 'its release still comes to the app')
    check(len(helper()) == 1, 'the helper stays')
    got = car.new(0.5)
    check(got == [], 'the car saw nothing of that press: %r' % got)
    b.press(NEXT)
    got = car.new(1.5)
    check(got == ['KEY P[F6]'], 'the next one is the car\'s: %r' % got)
    say('audio done music end')
    put_back(was)
    out('RESULT %d passed, %d failed' % tuple(RES))
    return 1 if RES[1] else 0


def main():
    b = Buttons()
    time.sleep(4)
    was = state()
    switched_off(b)
    check(seek_setting(True), 'the setting is on')
    time.sleep(4)
    car, app, llog = tails()
    check(len(helper()) == 1, 'no app plays: the helper runs')
    b.press(NEXT)
    check(car.new(1.5) == ['KEY P[F6]'] and app.new() == [], 'SEEK is the car\'s')

    say('audio want music driver')
    check(app.until('audio yes music'), 'the app has the music')
    time.sleep(1)
    h = helper()
    check(len(h) == 1 and h[0][1] != 0, 'not as root: %r' % h)
    car.new(0.5)
    b.press(NEXT)
    b.press(PREV)
    b.press(PANEL_NEXT)
    got = app.new(1.5)
    check(got == ['audio key ' + x for x in ('next 1', 'next 0', 'prev 1', 'prev 0', 'next 1', 'next 0')], 'SEEK, wheel and panel, is the app\'s: %r' % got)
    got = car.new()
    check(got == [], 'and the car does not see it: %r' % got)
    b.press(MUTE)
    got = car.new(1.5)
    check(got == ['KEY P[F5]'], 'MUTE is the car\'s: %r' % got)
    b.press(MUTE)
    car.new(1.0)
    b.press(VOICE)
    got = car.new(1.5)
    check(got == ['KEY P[F1]'] and app.new() == [], 'and the voice button, nobody asked for it: %r' % got)
    time.sleep(3)

    say('keys on')
    check(app.until('keys ready'), 'the app asks for the voice button')
    say('keys voice 1')
    time.sleep(0.5)
    car.new()
    app.new()
    b.press(VOICE, 0.9)
    got = app.new(0.6)
    check(got == ['keys pre', 'keys hold', 'keys up'] and car.new() == [], 'held: the app\'s: %r' % got)
    say('keys off')

    # the driver must never be without buttons
    os.kill(helper()[0][0], signal.SIGKILL)
    time.sleep(0.5)
    car.new()
    b.press(NEXT)
    got = car.new(1.0)
    check(got == ['KEY P[F6]'], 'the helper is killed: SEEK is the car\'s: %r' % got)
    check(llog.until('keys: ready', 12), 'and held again after a while')
    pid = helper() and helper()[0][0]
    boss = int(open('/proc/%d/stat' % pid).read().split(')')[1].split()[1])
    app.new(0.3)
    car.new()
    os.kill(boss, signal.SIGSTOP)
    try:
        time.sleep(7.5)
        b.press(NEXT)
        got = car.new(1.0)
    finally:
        os.kill(boss, signal.SIGCONT)
    check(got == ['KEY P[F6]'], 'the launcher hangs: SEEK is the car\'s: %r' % got)
    time.sleep(1.5)
    app.new()
    b.press(NEXT)
    got = app.new(0.8)
    check(got == ['audio key next 1', 'audio key next 0'], 'it goes on: the app\'s again: %r' % got)

    car.new()
    say('audio done music end')
    time.sleep(1.0)
    app.new()
    b.press(NEXT)
    got = car.new(1.0)
    check(got == ['KEY P[F6]'] and app.new() == [], 'the music ended: SEEK is the car\'s at once: %r' % got)

    # the helper dies while an app has the voice button: the car's at once, the app's again by itself
    say('keys on')
    say('keys voice 1')
    check(app.until('keys ready'), 'the app has the voice button')
    old = helper()
    os.kill(old[0][0], signal.SIGKILL)
    check(app.until('keys lost'), 'its helper is killed: the app is told')
    car.new()
    b.press(MUTE)
    got = car.new(1.0)
    check(got == ['KEY P[F5]'], 'the buttons are the car\'s: %r' % got)
    b.press(MUTE)
    check(app.until('keys ready', 15) and helper() not in ([], old), 'and the app has them again, without asking')
    for _ in range(3):
        say('keys voice 1')
        time.sleep(1)
    car.new()
    app.new()
    b.key(VOICE, 1)
    time.sleep(1.2)
    b.key(VOICE, 0)
    got = app.new(1.0)
    check('keys hold' in got and 'keys up' in got and car.new() == [], 'the voice button held is the app\'s, the car sees nothing: %r' % got)
    say('keys off')

    say('audio want music driver')
    kill()
    check(until(lambda: helper() == [], 5) or len(helper()) < 2, 'the launcher is killed: its helper ends, too')
    time.sleep(1.0)
    car.new()
    b.press(MUTE)
    got = car.new(1.0)
    check(got == ['KEY P[F5]'], 'and the buttons are the car\'s: %r' % got)
    b.press(MUTE)
    put_back(was)
    out('RESULT %d passed, %d failed' % tuple(RES))
    return 1 if RES[1] else 0


def press(codes, show):
    b, llog = Buttons(), Tail(LLOG, r'keys: .*')
    car = Tail(LOG, r'KEY P\[F\d\]')
    out('READY %s' % llog.until('keys: ready', 70))
    time.sleep(0.5)

    def shown():
        return show and subprocess.Popen(show, shell=True, stdout=subprocess.PIPE).communicate()[0].strip() or ''
    got = [shown()]
    for c in codes:
        b.press(c)
        time.sleep(1.5)
        got.append(shown())
    out('SHOWN %s' % ' '.join(got))
    out('CAR %r' % car.new())


if __name__ == '__main__':
    if sys.argv[1:2] == ['press']:
        press([int(x) for x in sys.argv[2:] if x.isdigit()], os.environ.get('SHOW'))
    elif sys.argv[1:2] == ['set'] and sys.argv[2:] in (['on'], ['off']):
        check(seek_setting(sys.argv[2] == 'on', ()), 'the setting is ' + sys.argv[2])
        sys.exit(RES[1])
    elif sys.argv[1:] == ['live']:
        sys.exit(live())
    else:
        sys.exit(main())
