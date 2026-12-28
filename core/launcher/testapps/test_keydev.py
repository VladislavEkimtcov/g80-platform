#!/usr/bin/env python3
"""test_keydev.py <g80launcher>: what keydev.c does with each button ("--keys --sim"; spec 30 section 12)."""
import subprocess
import sys

bad_n = 0


def check(ok, what):
    global bad_n
    bad_n += not ok
    if not ok:
        print('FAIL ' + what)


def raw(script):
    p = subprocess.run([sys.argv[1], '--keys', '--sim'], input='\n'.join(script).encode() + b'\n', stdout=subprocess.PIPE, timeout=20)
    return [x for x in p.stdout.decode().split('\n') if x]


def sim(script):
    return raw(['0 voice 1'] + script)


D, U = '%d key 59 1', '%d key 59 0'
check(sim([D % 0, U % 100, '200 tick']) == ['tap', 'key 59 1', 'key 59 0'], 'short press: sent on when released')
check(sim([D % 0, U % 499, '600 tick'])[1:] == ['tap', 'key 59 1', 'key 59 0'], 'just under the limit')
car = [D % 0, '950 key 76 1', '950 key 76 0', U % 2000]
check(sim(car) == ['pre', 'hold', 'up'], 'held: the car sees nothing, not even its long-press pulse')
check(sim([D % 0, U % 700, '950 key 76 1', '950 key 76 0', '1000 tick']) ==
      ['pre', 'hold', 'up', 'key 76 1', 'key 76 0'], 'a pulse without a held button is not ours to eat')
check(sim(['0 siri 1', D % 10, U % 90, D % 300, U % 1500]) == ['hold', 'up', 'hold', 'up'],
      'Siri is open: every press is Siri\'s, from its down edge')
check(sim(['0 pass 1'] + car) == ['key 59 1', 'key 76 1', 'key 76 0', 'key 59 0'], 'a call: as if we were not there')
check(sim([D % 0, '300 pass 1', '950 key 76 1', '950 key 76 0', U % 2000]) ==
      ['pre', 'key 59 1', 'key 76 1', 'key 76 0', 'key 59 0'], 'a call while the button is held back')
check(sim([D % 0, '600 tick', '700 pass 1', '950 key 76 1', '951 key 76 0', U % 2000]) == ['pre', 'hold', 'up'],
      'a call during a hold: Siri\'s press stays Siri\'s to its end')
check(sim([D % 0, '100 key 115 1', '150 key 115 0', U % 200, '300 tick']) ==
      ['key 115 1', 'key 115 0', 'tap', 'key 59 1', 'key 59 0'], 'every other key goes through at once')
check(sim([U % 0, '100 tick']) == [], 'a release from before the grab')
check(sim([D % 0, U % 100, D % 120, U % 200, '300 tick']) ==
      ['tap', 'key 59 1', 'key 59 0', 'tap', 'key 59 1', 'key 59 0'], 'two quick presses stay two')
check(sim([D % 0, '300 key 59 2', U % 400, '500 tick']) == ['pre', 'tap', 'key 59 1', 'key 59 0'], 'repeats are dropped')
# whatever happens, every key that went down for the car comes up again
import random
rnd = random.Random(7)
for n in range(60):
    t, down, script = 0, {}, []
    for _ in range(60):
        t += rnd.choice((5, 40, 200, 600))
        k = rnd.choice((59, 59, 63, 63, 76, 30, 64, 61, 38, 38, 74))
        c = rnd.random()
        if c < 0.15:
            script.append('%d siri %d' % (t, rnd.randint(0, 1)))
        elif c < 0.3:
            script.append('%d pass %d' % (t, rnd.randint(0, 1)))
        elif c < 0.45:
            script.append('%d %s %d' % (t, rnd.choice(('voice', 'media', 'call', 'menu')), rnd.randint(0, 1)))
        else:
            down[k] = 1 - down.get(k, 0)
            script.append('%d key %d %d' % (t, k, down[k]))
    for k in (59, 63, 76, 30, 64, 61, 38, 74):
        if down.get(k):
            script.append('%d key %d 0' % (t + 5, k))
    script.append('%d tick' % (t + 500))
    st, bad = {}, 0
    for x in sim(script):
        if x.startswith('key'):
            _, k, v = x.split()
            bad += st.get(k, '0') == v
            st[k] = v
    if bad or '1' in st.values():
        check(False, 'random keys %d: %r\n%s\n%r' % (n, st, ' | '.join(script), sim(script)))
        break
check(True, 'random keys')
# MUTE, SEEK, CALL and END
MD, MU = '%d key 63 1', '%d key 63 0'
check(sim([MD % 0, MU % 100]) == ['key 63 1', 'key 63 0'], 'MUTE: the car\'s, at once')
check(sim([MD % 0, '520 tick', '950 tick', MU % 1900]) == ['key 63 1', 'key 63 0'], 'held: the car\'s as well (owner, 2026-12-24)')
seek = ['%d key 64 1', '%d key 64 0', '%d key 17 1', '%d key 17 0']
check(sim([k % (10 * i + 10) for i, k in enumerate(seek)]) == ['key 64 1', 'key 64 0', 'key 17 1', 'key 17 0'], 'SEEK: the car\'s')
check(sim(['0 media 1'] + [k % (10 * i + 10) for i, k in enumerate(seek)]) == ['next 1', 'next 0', 'prev 1', 'prev 0'], 'or ours')
check(sim(['0 media 1', '10 key 64 1', '20 media 0', '30 key 64 2', '40 key 64 0', '50 key 64 1', '60 media 1', '70 key 64 0']) ==
      ['next 1', 'next 0', 'key 64 1', 'key 64 0'], 'a release goes the way its press went')
check(sim(['0 call 1', '10 key 61 1', '20 key 61 0', '30 key 62 1', '40 call 0', '50 key 62 0', '60 key 61 1', '70 key 61 0']) ==
      ['call 1', 'call 0', 'end 1', 'end 0', 'key 61 1', 'key 61 0'], 'CALL and END')
check(sim(['0 voice 0', D % 10, '700 tick', '950 key 76 1', '950 key 76 0', U % 2000]) ==
      ['key 59 1', 'key 76 1', 'key 76 0', 'key 59 0'], 'the voice button switched off')
check(sim(['0 mute 1', '0 holdms 100', '0 media 2', '0 nonsense 1', MD % 10, MU % 20]) == ['key 63 1', 'key 63 0'], 'bad settings change nothing')
check(raw(['0 key 59 1', '700 tick', '950 key 76 1', '950 key 76 0', '1500 key 59 0']) ==
      ['key 59 1', 'key 76 1', 'key 76 0', 'key 59 0'], 'nobody asked for the voice button: it is the car\'s')
check(sim(['0 holdms 300', D % 0, '320 tick', U % 400]) == ['pre', 'hold', 'up'], 'a shorter hold')
# MENU held = the app switcher (spec 30 section 5.6)
ND, NU = '%d key 38 1', '%d key 38 0'
long_menu = [ND % 10, '950 key 76 1', '950 key 76 0', '3000 key 74 1', '3000 key 74 0', NU % 4000, '4100 tick']
check(raw(long_menu) == ['key 38 1', 'key 76 1', 'key 76 0', 'key 74 1', 'key 74 0', 'key 38 0'], 'MENU, not asked for: the car\'s, at once')
check(raw(['0 menu 1'] + long_menu) == ['menu hold'], 'MENU held: the car sees nothing, not the pulses either (they would be for its last key)')
check(raw(['0 menu 1', ND % 10, NU % 509, '600 tick']) == ['key 38 1', 'key 38 0'], 'a short MENU is sent on when released')
check(raw(['0 menu 1', ND % 10, NU % 100, ND % 120, NU % 200, '300 tick']) == ['key 38 1', 'key 38 0'] * 2, 'two quick ones stay two')
check(raw(['0 menu 1', ND % 10, '200 pass 1', '900 tick', NU % 1000]) == ['key 38 1', 'key 38 0'], 'a call while MENU is held back: the car\'s')
check(raw(['0 menu 1', ND % 10, '200 menu 0', '900 tick', NU % 1000]) == ['key 38 1', 'key 38 0'], 'switched off meanwhile: the car\'s')
check(raw(['0 menu 1', '10 key 36 1', '20 key 36 0', ND % 30, '40 key 36 1', '50 key 36 0', NU % 100, '200 tick']) ==
      ['key 36 1', 'key 36 0', 'key 36 1', 'key 36 0', 'key 38 1', 'key 38 0'], 'BACK never waits')
p = subprocess.run([sys.argv[1], '--keys', '--buttons', '/nonexistent'], input=b'', stdout=subprocess.PIPE, timeout=20)
check(p.returncode == 3 and p.stdout.startswith(b'error'), 'no devices: an error, no hang')
check(subprocess.run([sys.argv[1], '--keys', '--nonsense'], stderr=subprocess.DEVNULL, timeout=20).returncode == 2, 'bad arguments')
sys.exit(bad_n != 0)
