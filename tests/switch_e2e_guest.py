# -*- coding: utf-8 -*-
"""Emulator only (emulator_switch.sh): hold MENU = the app switcher (launcher 1.14.0, spec 30 section 5.6), with the real launcher,
shell, Xorg and UISM. Two test apps, swa and swb (fullscreen, each opened by its own service); the button device is
keys_e2e_guest.py's. Guest root, Python 2.6. Leaves the launcher's state file as it found it."""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import keys_e2e_guest as K

check, until, out = K.check, K.until, K.out
SLOG = '/usr_data/g80/log/shell.log'
MENU, BACK, HOME, RADIO, PUSH, LONG, LEFT = 38, 36, 37, 31, 82, 76, 75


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


def fresh():
    """The launcher started again, with a file from before 1.19.0: its "hold_menu" has no meaning any more."""
    return K.setting('{"focus": "swa", "hold_menu": false}', ('swa', 'swb'))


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
    was = K.state()
    log = K.Tail(K.LLOG, r'(switcher|menu sw.|open sw.|keys|park|unpark|close sw.).*')
    front = K.Tail(SLOG, r'(FG response sent|BG request)')
    car = K.Tail(K.LOG, r'KEY P\[\w+\]')
    log.new()
    check(fresh(), 'the launcher runs')
    check(log.until('keys: ready', 20), 'and the button helper')
    time.sleep(6)
    b.press(HOME)                    # and closes the car's "Navigation is unavailable" pop-up, which came with our card
    time.sleep(2)
    front.new()
    check(two_apps(log), 'two apps opened one after the other')
    log.new()

    # inside Apps
    b.press(MENU, 0.1)
    got = log.new(0.8)
    check(got == ['menu swb: open'], 'a short MENU opens the app\'s menu: %r' % got)
    b.press(BACK)
    log.new(0.8)
    hold(b, 0.8)
    got = log.new(0.8)
    check(len(got) == 1 and got[0].startswith('switcher: open (held') and got[0].endswith(', 2 apps'), 'MENU held for 0.8 s: the switcher: %r' % got)
    b.press(BACK)
    got = log.new(0.8)
    check(got[:1] == ['switcher: closed (back)'], 'BACK closes it: %r' % got)
    hold(b, 3.0)
    got = log.new(0.8)
    check(len(got) == 1 and got[0].startswith('switcher: open (held') and got[0].endswith(', 2 apps'), 'held for 3 s, with the MICOM\'s pulse: it opens once and stays: %r' % got)
    b.press(PUSH)
    got = log.new(3.0)
    check('switcher: swa' in got and [x for x in got if x.startswith('open swa')], 'a push switches to the other app: %r' % got)
    check(front.new()[-1:] == ['FG response sent'], 'Apps stayed in front')

    # "Apps Launcher" is the first card, swa the second, swb the third and chosen now
    hold(b, 0.8)
    log.new(0.8)
    b.press(LEFT)
    b.press(LEFT)
    b.press(PUSH)
    got = log.new(3.0)
    check('switcher: Apps Launcher' in got and [x for x in got if x.startswith('close swa')], 'two to the left and a push: the grid: %r' % got)
    hold(b, 0.8)
    log.new(0.8)
    b.press(PUSH)
    got = log.new(3.0)
    check('switcher: swa' in got, 'from the grid a push goes back to the last app: %r' % got)

    # the car's own screens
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
    check('switcher: swa' in got and front.new()[-1:] == ['FG response sent'], 'from the car\'s screen a push goes back to the last app: %r' % got)

    b.press(HOME)
    time.sleep(3)
    hold(b, 0.8)
    log.new(1.5)
    front.new()
    b.press(LEFT)
    b.press(PUSH)
    got = log.new(3.0)
    check('switcher: Apps Launcher' in got and front.new() == [], 'from the car\'s screen to the grid: %r' % got)

    # as it was
    K.put_back(was)
    out('RESULT %d passed, %d failed' % tuple(K.RES))
    return 1 if K.RES[1] else 0


if __name__ == '__main__':
    sys.exit(main())
