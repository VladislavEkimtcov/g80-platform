#!/usr/bin/env python3
"""tkeys.py: stands in for "g80launcher --keys" (G80_KEYS_CMD) in test.sh. Says "ready", then what say.sh KEYS tells it;
recv.txt: every line received. KEYS_MODE=busy: the button device is taken; held: a button is down, "quit" waits for "EXIT 0". "EXIT n" ends it."""
import os, select, sys, time
d = os.environ['G80_HEADLESS'] + '/svc-KEYS'
os.makedirs(d, exist_ok=True)
if os.environ.get('KEYS_MODE') == 'busy':
    os.write(1, b'error the buttons are in use: Device or resource busy\n')
    sys.exit(3)
os.write(1, b'ready\n')
n, rest = 1, b''
while os.path.exists('%s/d%d' % (d, n)):
    n += 1
while True:
    if select.select([0], [], [], 0.02)[0]:
        got = os.read(0, 4096)
        if not got:
            sys.exit(0)
        lines = (rest + got).split(b'\n')
        rest = lines.pop()
        with open(d + '/recv.txt', 'ab') as f:
            f.write(b''.join(x + b'\n' for x in lines))
        if b'quit' in lines and os.environ.get('KEYS_MODE') != 'held':
            sys.exit(0)
    p = '%s/c%d' % (d, n)
    if os.path.exists(p):
        c = open(p).read().strip()
        os.rename(p, '%s/d%d' % (d, n))
        n += 1
        if c.startswith('EXIT'):
            sys.exit(int(c.split()[1]))
        os.write(1, c.encode() + b'\n')
