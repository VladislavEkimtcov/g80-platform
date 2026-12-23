#!/usr/bin/env python3
"""tsvc_say.py: a host test service (g80svc/1 on fd 3) that says what the test tells it, for the audio cases of test.sh.
The test writes $G80_HEADLESS/c1, c2 ... (one line each, by say.sh); "EOF" closes the line and lives on, "EXIT n" ends.
recv.txt: every line received; pid.txt; env.txt: G80_AUDIO."""
import os, select, sys, time
d = os.environ['G80_HEADLESS']
open(d + '/pid.txt', 'w').write('%d\n' % os.getpid())
open(d + '/env.txt', 'w').write(os.environ.get('G80_AUDIO', '-') + '\n')
n, fd, rest = 1, 3, b''
while os.path.exists('%s/d%d' % (d, n)):       # said by an earlier run: c1 becomes d1
    n += 1
while True:
    if select.select([fd] if fd is not None else [], [], [], 0.02)[0]:
        got = os.read(fd, 4096)
        if not got:
            sys.exit(0)
        lines = (rest + got).split(b'\n')
        rest = lines.pop()
        with open(d + '/recv.txt', 'ab') as f:
            f.write(b''.join(x + b'\n' for x in lines))
        if b'quit' in lines:
            sys.exit(0)
    p = '%s/c%d' % (d, n)
    if os.path.exists(p):
        c = open(p).read().strip()
        os.rename(p, '%s/d%d' % (d, n))
        n += 1
        if c == 'EOF':
            os.close(3)
            fd = None
        elif c.startswith('EXIT'):
            sys.exit(int(c.split()[1]))
        else:
            os.write(3, c.encode() + b'\n')
