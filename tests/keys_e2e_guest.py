# -*- coding: utf-8 -*-
"""Emulator only (emulator_keys.sh): SEEK and the wheel's other buttons through the real launcher (1.13.0), Xorg and UISM. The
button device is a uinput stand-in with the car's ids, the app a test service (say.py) that says what is asked here.
Guest root, Python 2.6; the launcher and its helper run as meego.

    keys_e2e_guest.py            the checks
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


def main():
    b = Buttons()
    time.sleep(4)
    car, app, llog = Tail(LOG, r'KEY P\[F\d\]'), Tail(SP + '/recv.txt', r'^(audio|keys) .*'), Tail(LLOG, r'(keys|audio): .*')
    check(helper() == [], 'no app plays: no helper runs')
    b.press(NEXT)
    check(car.new(1.5) == ['KEY P[F6]'] and app.new() == [], 'SEEK is the car\'s, untouched')

    say('audio want music driver')
    check(app.until('audio yes music'), 'the app has the music')
    t = time.time()
    check(llog.until('keys: ready', 10), 'the launcher holds the buttons, after %.1f s' % (time.time() - t))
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
    check(until(lambda: helper() == [], 10), 'and the helper goes')
    b.press(NEXT)
    got = car.new(1.0)
    check(got == ['KEY P[F6]'], 'SEEK without it: %r' % got)

    say('audio want music driver')
    llog.until('keys: ready', 10)
    subprocess.call(['pkill', '-9', '-x', 'g80launcher'])
    check(until(lambda: helper() == [], 5) or len(helper()) < 2, 'the launcher is killed: its helper ends, too')
    time.sleep(1.0)
    car.new()
    b.press(MUTE)
    got = car.new(1.0)
    check(got == ['KEY P[F5]'], 'and the buttons are the car\'s: %r' % got)
    b.press(MUTE)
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
    else:
        sys.exit(main())
