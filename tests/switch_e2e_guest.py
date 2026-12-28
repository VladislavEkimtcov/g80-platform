# -*- coding: utf-8 -*-
"""Emulator only (emulator_switch.sh): hold MENU = the app switcher (launcher 1.14.0, spec 30 section 5.6), with the real launcher,
shell, Xorg and UISM. Two test apps, swa and swb (fullscreen, each opened by its own service); the button device is
keys_e2e_guest.py's. Guest root, Python 2.6. Leaves the setting as it found it."""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import keys_e2e_guest as K

check, until, out = K.check, K.until, K.out
SLOG, STATE = '/usr_data/g80/log/shell.log', '/usr_data/g80/state/launcher.json'
MENU, BACK, HOME, RADIO, PUSH, LONG = 38, 36, 37, 31, 82, 76


def say(app, line):
    K.SP = '/rw_data/tmp/' + app
    K.say(line)


def hold(b, secs):
    """MENU held as on the car: the MICOM's pulse comes after 0.95 s."""
    b.key(MENU, 1)
    if secs > 1.0:
        time.sleep(0.95)
        b.press(LONG, 0.01)
        secs -= 0.96
    time.sleep(secs)
    b.key(MENU, 0)


def boss():
    p = subprocess.Popen(['pidof', 'g80launcher'], stdout=subprocess.PIPE).communicate()[0].split()
    return [int(x) for x in p if '--keys' not in open('/proc/%s/cmdline' % x).read()]


KILLED = [0]


def kill():
    """Never three in 60 s: the shell would take the launcher for broken and leave it off until the next boot."""
    time.sleep(max(0, KILLED[0] + 62 - time.time()))
    subprocess.call(['pkill', '-9', '-x', 'g80launcher'])
    KILLED[0] = time.time()


def setting(on):
    """As the switch in Settings writes it: the launcher reads it at its start (the shell starts it again)."""
    old = boss()
    kill()
    f = open(STATE, 'w')
    f.write('{"focus": "swa", "hold_menu": %s}\n' % (on and 'true' or 'false'))
    f.close()
    subprocess.call(['chown', '--reference=' + os.path.dirname(STATE), STATE])
    pids = ['/rw_data/tmp/%s/pid.txt' % a for a in ('swa', 'swb')]
    for p in pids:
        if os.path.exists(p):
            os.unlink(p)
    # the shell waits up to 30 s; then the apps' services: a starting one forgets what it was told before
    return until(lambda: boss() and boss() != old and not [p for p in pids if not os.path.exists(p)], 60)


def two_apps(log):
    """swa, then swb over it: swb in front."""
    say('swa', 'open')
    a = log.until('open swa from', 15)
    time.sleep(2)
    say('swb', 'open driver')
    b = log.until('open swb from', 15)
    time.sleep(2)
    return a and b


def main():
    b = K.Buttons()
    time.sleep(4)
    was = os.path.exists(STATE) and open(STATE).read() or None
    log = K.Tail(K.LLOG, r'(switcher|menu sw.|open sw.|keys|park|unpark|close sw.).*')
    front = K.Tail(SLOG, r'(FG response sent|BG request)')
    car = K.Tail(K.LOG, r'KEY P\[\w+\]')
    log.new()
    check(setting(False), 'the launcher runs, the setting is off')
    time.sleep(6)
    b.press(HOME)                    # and closes the car's "Navigation is unavailable" pop-up, which came with our card
    time.sleep(2)
    front.new()
    check(two_apps(log), 'two apps opened one after the other')
    log.new()

    # inside Apps, the button helper not running
    b.press(MENU, 0.1)
    got = log.new(0.8)
    check(got == ['menu swb: open'], 'a short MENU opens the app\'s menu: %r' % got)
    b.press(BACK)
    log.new(0.8)
    hold(b, 0.8)
    got = log.new(0.8)
    check(got == ['switcher: open (held), 2 apps'], 'MENU held for 0.8 s: the switcher: %r' % got)
    b.press(BACK)
    got = log.new(0.8)
    check(got[:1] == ['switcher: closed (back)'], 'BACK closes it: %r' % got)
    hold(b, 3.0)
    got = log.new(0.8)
    check(got == ['switcher: open (held), 2 apps'], 'held for 3 s, with the MICOM\'s pulse: it opens once and stays: %r' % got)
    b.press(PUSH)
    got = log.new(3.0)
    check('switcher: swa' in got and [x for x in got if x.startswith('open swa')], 'a push switches to the other app: %r' % got)
    check(front.new()[-1:] == ['FG response sent'], 'Apps stayed in front')
    check(K.helper() == [], 'no button helper ran for it')

    # a screen of the car's, the setting off: nothing of ours
    b.press(HOME)
    time.sleep(2)
    check(front.new()[-1:] == ['BG request'], 'HOME: the car\'s screen')
    log.new()
    car.new()
    hold(b, 1.5)
    got = log.new(1.5)
    seen = car.new()
    check(got == [] and len(seen) > 0, 'setting off, MENU held on the home screen: the car\'s alone (%r): %r' % (seen, got))

    # the setting on
    check(setting(True), 'the setting is on')
    check(log.until('keys: ready', 20), 'the button helper runs')
    time.sleep(4)
    check(two_apps(log), 'the two apps again')
    b.press(MENU, 0.1)
    got = log.new(0.8)
    check(got == ['menu swb: open'], 'a short MENU still opens the app\'s menu: %r' % got)
    b.press(BACK)
    log.new(0.8)
    hold(b, 1.5)
    got = log.new(0.8)
    check(len(got) == 1 and got[0].startswith('switcher: open'), 'held inside Apps: %r' % got)
    b.press(BACK)
    log.new(0.8)
    for name, key in (('home', HOME), ('radio', RADIO)):
        b.press(key)
        time.sleep(3)
        check(front.new()[-1:] == (key == HOME and ['BG request'] or []), '%s screen: Apps is away' % name)     # radio: since HOME
        log.new()
        car.new()
        hold(b, 1.5)
        got = log.new(1.5)
        check(len(got) == 1 and got[0].startswith('switcher: open'), '%s, MENU held: %r' % (name, got))
        check(front.new()[-1:] == ['FG response sent'], 'and it is in front')
        got = car.new()
        check(got == [], 'the car saw nothing of it: %r' % got)
        b.press(BACK)
        time.sleep(2)
        got = log.new()
        check(front.new()[-1:] == ['BG request'] and [x for x in got if 'another screen came' in x], 'BACK: the car\'s home screen: %r' % got)
        car.new()
        b.press(MENU, 0.1)
        time.sleep(1)
        got = car.new()
        check(len(got) == 1 and front.new() == [], 'a short MENU there is the car\'s: %r' % got)
        time.sleep(1)
    hold(b, 0.8)
    log.new(1.5)
    b.press(PUSH)
    got = log.new(2.0)
    check('switcher: swb' in got and front.new()[-1:] == ['FG response sent'], 'from the car\'s screen a push goes back to the last app: %r' % got)

    # as it was
    kill()
    if was is None:
        os.unlink(STATE)
    else:
        open(STATE, 'w').write(was)
    out('RESULT %d passed, %d failed' % tuple(K.RES))
    return 1 if K.RES[1] else 0


if __name__ == '__main__':
    sys.exit(main())
