# -*- coding: utf-8 -*-
"""Emulator, guest side of E12 (emulator_e2e.sh): two tones in real time through the installed g80-sound, while the test turns the Surround Sound
screen. The emulated card has no hw:0,1: aplay plays on plughw:0,0 and what it gets is counted here. `feed SECS`, then `report`. Python 2.6."""
import array
import glob
import math
import os
import subprocess
import sys
import time
D = '/log_data/g80sound_e2e'
HEAD = '\x72\xf8\x1f\x4e\x01\x00\x00\x38'
if sys.argv[1] == 'feed':
    subprocess.call(['rm', '-rf', D]); os.mkdir(D)
    open(D + '/aplay', 'w').write('#!/bin/sh\nn=$(ls %s/out.* 2>/dev/null | wc -l)\ntee %s/out.$n | aplay "$@"\n' % (D, D))
    os.chmod(D + '/aplay', 493)
    a = array.array('h')
    for i in range(48000):
        a.append(int(9000 * math.sin(i * 2 * math.pi * 440 / 48000)))
        a.append(int(4500 * math.sin(i * 2 * math.pi * 1000 / 48000)))
    b, secs = a.tostring() * 2, float(sys.argv[2])
    p = subprocess.Popen(['/usr_data/g80/launcher/g80-sound', '-D', 'plughw:0,0', '--aplay', D + '/aplay'], stdin=subprocess.PIPE, stderr=open(D + '/err', 'w'))
    t0 = time.time()
    for k in range(int(secs * 48000 / 1024)):
        o = k * 4096 % 192000
        p.stdin.write(b[o:o + 4096])
        p.stdin.flush()
        if os.path.exists(D + '/stop'):
            break
    t1 = time.time()
    p.stdin.close()
    open(D + '/end', 'w').write('rc %d, ended %.2f s after the music, %.1f s for %.1f s of sound\n' % (p.wait(), time.time() - t1, t1 - t0, (k + 1) * 1024 / 48000.0))
else:
    for f in sorted(glob.glob(D + '/out.*')):
        d = open(f, 'rb').read()
        five = d[:4] == HEAD[:4]
        good = five and len(d) % 6144 == 0 and not [1 for i in range(0, len(d), 6144) if d[i:i + 8] != HEAD]
        sys.stdout.write('%s ' % (five and (good and 'five' or 'BROKEN') or 'stereo'))
    print(open(D + '/end').read().strip())
