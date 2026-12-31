#!/usr/bin/env python3
"""Host tests of g80-sound (built by build.sh host, with ASan and UBSan): the real program between stand-ins for aplay and the encoder.
Where ffmpeg is there, its AC-3 encoder and decoder say whether each channel arrives where it belongs."""
import os, shutil, sqlite3, struct, subprocess, sys, tempfile, time
from concurrent.futures import ThreadPoolExecutor
REPO = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
EXE = os.path.join(REPO, 'build/host/sound/g80-sound')
APLAY = '''#!%s
import sys, os, time
n = len([x for x in os.listdir(%r) if x.startswith('play')])
if os.path.exists(%r): sys.exit(1)
o = open(%r + '/play%%d.raw' %% n, 'wb')
due = time.time()
while 1:
    d = os.read(0, 4096)
    if not d: break
    o.write(d); o.flush(); due = max(due, time.time() - 0.2) + len(d) / 192000. / %g
    time.sleep(max(0, due - time.time()))
'''
# a frame is 1792 bytes for 1536 x 6 floats; it carries its number
GST = '''#!%s
import sys, os, struct
n = 0
def rd(k):
    b = b''
    while len(b) < k:
        x = os.read(0, k - len(b))
        if not x: return b
        b += x
    return b
while 1:
    d = rd(36864)
    if len(d) < 36864: break
    os.write(1, b'\\x0b\\x77\\0\\0\\x1e\\x40' + struct.pack('>I', n) + b'\\x5a' * 1782); n += 1
'''
bad = []


def check(ok, what, more=''):
    print('  %s %s%s' % ('PASS' if ok else 'FAIL', what, '' if ok else ': %r' % (more,)), flush=True)
    if not ok: bad.append(what)


class Bench:
    def __init__(self, choice=None, car=0, gst=GST, speed=8.0):
        self.d = tempfile.mkdtemp(prefix='g80sound.'); self.dead = self.d + '/busy'
        self.w('aplay', APLAY % (sys.executable, self.d, self.dead, self.d, speed)); self.w('gst', gst.replace('#!%s', '#!' + sys.executable, 1))
        self.car, self.cho = self.d + '/car.db', self.d + '/choice.db'
        if car is not None: self.set(self.car, 'settings_screen_app', 'key', 'value', 'mSoundSurround', bytes(bytearray([car])))
        if choice: self.choose(choice)

    def w(self, n, s):
        open(self.d + '/' + n, 'w').write(s); os.chmod(self.d + '/' + n, 0o755)

    def set(self, path, t, k, v, key, val):
        c = sqlite3.connect(path); c.execute('CREATE TABLE IF NOT EXISTS %s(%s TEXT PRIMARY KEY, %s)' % (t, k, v))
        c.execute('INSERT OR REPLACE INTO %s VALUES(?, ?)' % t, (key, val)); c.commit(); c.close()

    def choose(self, c): self.set(self.cho, 'c', 'k', 'v', 'choice', c)

    def run(self, pcm, during=None, secs=40):
        self.err = open(self.d + '/err', 'w+')
        p = subprocess.Popen([EXE, '-D', 'x', '--choice', self.cho, '--car', self.car, '--noenc', self.d + '/noenc', '--aplay', self.d + '/aplay', '--gst', self.d + '/gst'],
                             stdin=subprocess.PIPE, stderr=self.err)
        self.p, t = p, time.time()
        try:
            for i in range(0, len(pcm), 4096):
                if during: during(i / 192000.)
                p.stdin.write(pcm[i:i + 4096]); p.stdin.flush()
            p.stdin.close()
        except (BrokenPipeError, OSError): pass
        t = time.time(); rc = p.wait(secs); self.end = time.time() - t; self.err.seek(0); self.said = self.err.read()
        return rc

    def plays(self):
        return [open(self.d + '/play%d.raw' % i, 'rb').read() for i in range(len([x for x in os.listdir(self.d) if x.startswith('play')]))]


def noise(secs): return os.urandom(int(secs * 48000) * 4)


def bursts(b): return len(b) % 6144 == 0 and all(b[i:i + 8] == b'\x72\xf8\x1f\x4e\x01\x00\x00\x38' for i in range(0, len(b), 6144))


def numbers(b): return [struct.unpack('>I', b''.join(bytes([b[i + 15 + k], b[i + 14 + k]]) for k in (0, 2)))[0] for i in range(0, len(b), 6144)]


def t_stereo():
    x = noise(1.003)
    for what, b in (('the car\'s switch is on', Bench('house', 1)), ('All Speakers', Bench('all', 0)), ('no databases', Bench(None, None)), ('an unknown entry', Bench('later', 0))):
        rc = b.run(x); check(rc == 0 and b.plays() == [x], '%s: the same bytes' % what, (rc, [len(q) for q in b.plays()], b.said))


def t_five():
    b = Bench('dry'); x = noise(2); rc = b.run(x); q = b.plays()
    n = len(q[0]) // 6144
    check(rc == 0 and len(q) == 1 and bursts(q[0]) and n >= 62, 'Light Room: whole bursts, the end is not lost', (rc, n, b.said))
    check(numbers(q[0]) == list(range(n)), 'every frame once, in order')


def t_live():
    b = Bench('all', speed=1.0); done = []
    t0 = time.time()
    def d(_):                                              # by the clock: the pipes take sound faster than it plays
        t = time.time() - t0
        if t > 1 and not done: done.append(1); b.choose('house')
        if t > 2.5 and len(done) == 1: done.append(1); b.choose('front')
        if t > 4 and len(done) == 2: done.append(1); b.set(b.car, 'settings_screen_app', 'key', 'value', 'mSoundSurround', b'\x01')
    rc = b.run(noise(9), d); q = b.plays()
    check(rc == 0 and len(q) == 3, 'stereo, 5.1, 5.1, stereo: three players, not four', (rc, len(q), b.said))
    if len(q) == 3: check(not bursts(q[0]) and bursts(q[1]) and not bursts(q[2]) and len(q[0]) % 4 == 0, 'no half burst at a change', [len(z) for z in q])
    check('choice front' in b.said and 'choice car' in b.said, 'it says so', b.said)


def t_locked():
    """The Settings app is writing at the moment we look: asked again at once, not at the next change."""
    b = Bench('front', speed=1.0); st = {}
    def d(t):
        if t > 1 and 'c' not in st:
            b.choose('dry'); st['c'] = sqlite3.connect(b.cho, isolation_level=None); st['c'].execute('BEGIN EXCLUSIVE'); st['t'] = time.time()
        if 'c' in st and st['c'] and time.time() - st['t'] > 1.2: st['c'].execute('COMMIT'); st['c'].close(); st['c'] = None; st['t'] = time.time()
        if st.get('c', 1) is None and 'seen' not in st and 'choice dry' in open(b.d + '/err').read(): st['seen'] = time.time() - st['t']
    b.run(noise(6), d); check(st.get('seen', 9) < 1.0, 'a locked database: read as soon as it is free', (st, b.said))


def t_quick():
    """Two changes within the same second of the file's clock"""
    b = Bench('all', speed=1.0); st = {}
    def d(_):
        now = time.time()
        if not st and now % 1 < .1: b.choose('house'); st['a'] = now
        if 'a' in st and 'b' not in st and now - st['a'] > .5:
            b.choose('front'); st['b'] = now
            m = int(st['a']) * 10**9 + 999000000; os.utime(b.cho, ns=(m, m))
        if 'b' in st and 'seen' not in st and 'choice front' in open(b.d + '/err').read(): st['seen'] = now - st['b']
    b.run(noise(7), d); check(st.get('seen', 9) < 1.2, 'two clicks within one second: the second counts at once', (st, b.said))


def t_broken():
    x = noise(1.5)
    b = Bench('house', gst='#!%s\nimport sys; sys.exit(1)\n'); rc = b.run(x); q = b.plays()
    check(rc == 0 and len(q[-1]) > len(x) * 0.8 and not bursts(q[-1]) and os.path.exists(b.d + '/noenc'), 'no encoder: stereo', (rc, [len(z) for z in q], b.said))
    k = len(q); b.run(x); q = b.plays(); check(len(q) == k + 1 and q[-1] == x, 'and not tried again', [len(z) for z in q])
    b = Bench('house', gst='#!%s\nimport os\nos.write(1, b"x" * 1792)\nwhile os.read(0, 4096): pass\n'); rc = b.run(x); check(rc == 0 and len(b.plays()[-1]) > len(x) * 0.8, 'an encoder that writes nonsense: stereo', (rc, b.said))


def t_hang():
    b = Bench('house', gst='#!%s\nimport time\ntime.sleep(60)\n'); x = noise(2); t = time.time(); rc = b.run(x); check(rc == 0 and 5 < time.time() - t < 12 and len(b.plays()[-1]) > len(x) * 0.5, 'an encoder that hangs: stereo after 6 s', (rc, time.time() - t, b.said))


def t_busy():
    for c in ('all', 'dry'):
        b = Bench(c); open(b.dead, 'w').close(); t = time.time(); rc = b.run(noise(6)); check(rc == 1 and time.time() - t < 4 and not os.path.exists(b.d + '/noenc'), '%s: the device is taken: exit code 1, the encoder is not blamed' % c, (rc, time.time() - t, b.said))


def t_quit():
    b = Bench('dry', speed=1.0); b.run(noise(2)); lim = 1.4 if sys.platform.startswith('linux') else 3.0; check(b.end < lim, 'the end of the music is the end of the program: %.2f s (pipes of a Mac hold more)' % b.end, b.said)


def t_channels():
    import array, math
    if not shutil.which('ffmpeg'): print('  (no ffmpeg: channels not checked)'); return
    b = Bench('front', gst='#!/bin/sh\nexec ffmpeg -v error -f f32le -ar 48000 -ch_layout 5.1 -i - -c:a ac3 -b:a 448k -dialnorm -31 -f ac3 -\n', speed=20)
    open(b.d + '/gst', 'w').write('#!/bin/sh\nexec ffmpeg -v error -f f32le -ar 48000 -ch_layout "5.1(side)" -i - -c:a ac3 -b:a 448k -dialnorm -31 -f ac3 -\n')
    n = 144000; a = array.array('h', [0]) * (2 * n)
    for i in range(n): a[2 * i] = int(9000 * math.sin(i * 2 * math.pi * 440 / 48000)); a[2 * i + 1] = int(4500 * math.sin(i * 2 * math.pi * 1000 / 48000))
    for c in ('front', 'house', 'dry'):
        b.choose(c); rc = b.run(a.tobytes()); raw = b.plays()[-1]
        es = b''.join(bytes(z for i in range(8, 1800, 2) for z in (raw[k + i + 1], raw[k + i])) for k in range(0, len(raw), 6144))
        p = subprocess.run(['ffmpeg', '-v', 'error', '-f', 'ac3', '-i', '-', '-f', 'f32le', '-'], input=es, stdout=subprocess.PIPE)
        y = array.array('f', p.stdout); r = [math.sqrt(sum(v * v for v in y[6 * 48000 + k:6 * 96000 + k:6]) / 48000) for k in range(6)]
        want = 9000 / 32768 / math.sqrt(2)
        if c == 'front': check(rc == 0 and abs(r[0] / want - 1) < .03 and abs(r[1] / want - .5) < .03 and max(r[2:]) < .002, 'Front Stage: left is left, right is right, nothing else plays', r)
        else: check(rc == 0 and r[0] > r[1] > 0.01 and r[4] > .003 and r[5] > .001, '%s: the rear plays, too' % c, r)


if __name__ == '__main__':
    if len(sys.argv) > 1: globals()['t_' + sys.argv[1]]()
    else:
        T = ['stereo', 'five', 'live', 'locked', 'quick', 'broken', 'hang', 'busy', 'quit', 'channels']
        with ThreadPoolExecutor(4) as ex:
            for n, r in zip(T, ex.map(lambda n: subprocess.run([sys.executable, __file__, n], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100), T)):
                print(n + ':\n' + r.stdout.decode(), end='')
                if r.returncode: bad.append(n)
        print('g80-sound: %s' % ('FAILED: ' + ', '.join(bad) if bad else 'all passed'))
    sys.exit(1 if bad else 0)
