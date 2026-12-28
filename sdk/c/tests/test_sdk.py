#!/usr/bin/env python3
"""Host tests for libg80app apps: headless scripts and the fd-3 protocol (spec 20 §9).

Usage: test_sdk.py <host build dir (demo, t_timers)> <scratch dir>
Needs G80_FONT_DIR in the environment (test.sh sets it). Exit 0 = all pass.
"""
import os
import select
import socket
import subprocess
import sys
import time

BUILD, SCRATCH = sys.argv[1], sys.argv[2]
DEMO = os.path.join(BUILD, "demo")
TIMERS = os.path.join(BUILD, "t_timers")
fails = 0
checks = 0


def check(cond, msg):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print("FAIL:", msg)


def env_for(name, script=None):
    d = os.path.join(SCRATCH, name)
    os.makedirs(d, exist_ok=True)
    e = dict(os.environ)
    e.update(G80_HEADLESS=os.path.join(d, "out"), G80_LOG_DIR=os.path.join(d, "log"),
             G80_DATA_DIR=os.path.join(d, "save"), G80_APP_DIR=d)
    e.pop("G80_SCRIPT", None)
    e.pop("G80_LANG", None)
    if script is not None:
        p = os.path.join(d, "script.txt")
        with open(p, "w") as f:
            f.write(script)
        e["G80_SCRIPT"] = p
    return d, e


def close_fd3():
    # The tool harness may hand us an open fd 3: never let it leak into the app.
    try:
        os.close(3)
    except OSError:
        pass


def run_script(exe, name, script, want_rc=0):
    d, e = env_for(name, script)
    p = subprocess.run([exe], env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60,
                       preexec_fn=close_fd3)
    check(p.returncode == want_rc, "%s: rc %d want %d; stderr: %s" % (name, p.returncode, want_rc,
                                                                    p.stderr.decode()[-400:]))
    out = os.path.join(d, "out")
    proto = open(os.path.join(out, "proto.txt")).read().splitlines() if os.path.exists(
        os.path.join(out, "proto.txt")) else []
    return out, proto, p.stderr.decode()


def png(out, n):
    p = os.path.join(out, n + ".png")
    return open(p, "rb").read() if os.path.exists(p) else None


# ------------------------------------------------------------------ headless scripts
def t_demo_script():
    out, proto, _ = run_script(DEMO, "demo1", """
shot s0
key jog press 1
shot s1
key push press
expect-title count 1
tap 640 420
expect-title count 2
tap 270 420
shot toast
wait 2500
shot after_toast
down 640 420
move 900 300
up 900 300
expect-title count 2
key jog press 5
key push press
shot list
key jog press 3
key push press
expect-title picked 4
key back press
key back press
key menu press
expect-title ticks=2
quit
""")
    check(proto and proto[0] == "ready", "demo1: first line ready: %r" % proto[:2])
    check("title count 1" in proto and "title count 2" in proto, "demo1: count titles")
    i_h = proto.index("back-handled") if "back-handled" in proto else -1
    i_u = proto.index("back-unhandled") if "back-unhandled" in proto else -1
    check(0 <= i_h < i_u, "demo1: back-handled then back-unhandled: %r" % proto)
    for n in ("initial", "s0", "s1", "toast", "after_toast", "list"):
        check(png(out, n), "demo1: %s.png exists" % n)
    check(png(out, "s0") != png(out, "s1"), "demo1: focus move changes the picture")
    check(png(out, "toast") != png(out, "after_toast"), "demo1: toast disappears")
    check(png(out, "s0") == png(out, "initial"), "demo1: same state, same picture")
    save = os.path.join(SCRATCH, "demo1", "save", "demo.json")
    check(os.path.exists(save) and '"count": 2' in open(save).read(), "demo1: on_quit saved demo.json")


def t_demo_bg():
    out, proto, _ = run_script(DEMO, "demo_bg", """
wait 3500
key menu press
expect-title ticks=3
bg
shot in_bg
wait 5000
key menu press
expect-title ticks=3
fg
key menu press
expect-title ticks=4
wait 1000
key menu press
expect-title ticks=5
lang ru
key seek+ press
expect-title lang=ru
shot ru
lang en
shot en
""")
    check(proto[0] == "ready", "demo_bg: ready")
    check(png(out, "ru") != png(out, "en"), "demo_bg: language changes the picture")


def t_timer_order():
    _, proto, _ = run_script(TIMERS, "timers1", """
wait 1100
key menu press
expect-title a@100 b@200 r@250 c@300 r@500 r@750 r@1000 bg@1000
key push press
wait 1000
key menu press
expect-title a@100 b@200 r@250 c@300 r@500 r@750 r@1000 bg@1000
""")
    run_script(TIMERS, "timers2", """
bg
wait 1100
fg
key menu press
expect-title bg@1000 a@1100 b@1100 r@1100 c@1100
wait 250
key menu press
expect-title bg@1000 a@1100 b@1100 r@1100 c@1100 r@1350
""")


def t_script_errors():
    _, _, err = run_script(DEMO, "err1", "wait 10\nfrobnicate\n", want_rc=2)
    check(":2:" in err, "err1: line number in error: %r" % err)
    run_script(DEMO, "err2", "key nosuchkey press\n", want_rc=2)
    run_script(DEMO, "err3", "wait -5\n", want_rc=2)
    _, _, err = run_script(DEMO, "err4", "key jog press 1\nkey push press\nexpect-title count 9\n", want_rc=3)
    check("count 1" in err, "err4: message shows the real title")


def t_no_script():
    d, e = env_for("noscript")
    p = subprocess.run([DEMO], env=e, timeout=60, preexec_fn=close_fd3)
    check(p.returncode == 0, "noscript: rc 0")
    check(os.path.exists(os.path.join(d, "out", "initial.png")), "noscript: initial.png")


# ------------------------------------------------------------------ fd 3 protocol
class App:
    def __init__(self, name, exe=None, **more):
        d, e = env_for(name)
        e.update(more)
        self.dir = d
        self.sock, child = socket.socketpair()
        cfd = child.fileno()

        def pre():
            os.dup2(cfd, 3)

        self.p = subprocess.Popen([exe or DEMO], env=e, pass_fds=(3,), preexec_fn=pre)
        child.close()
        self.buf = b""
        self.lines = []

    def send(self, line):
        self.sock.sendall(line.encode() + b"\n")

    def expect(self, pred, timeout):
        """Wait for a line matching pred; returns (line, seconds) or (None, timeout)."""
        t0 = time.monotonic()
        while True:
            while b"\n" in self.buf:
                ln, self.buf = self.buf.split(b"\n", 1)
                s = ln.decode()
                self.lines.append(s)
                if pred(s):
                    return s, time.monotonic() - t0
            left = timeout - (time.monotonic() - t0)
            if left <= 0:
                return None, timeout
            r, _, _ = select.select([self.sock], [], [], left)
            if r:
                data = self.sock.recv(65536)
                if not data:
                    return None, time.monotonic() - t0
                self.buf += data

    def wait_exit(self, timeout):
        try:
            return self.p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            return None


def t_fd3():
    a = App("fd3a")
    a.send("hello g80app/1 en 1280 627")
    ln, _ = a.expect(lambda s: s == "ready", 15)
    check(ln == "ready", "fd3: ready after hello")
    check(os.path.exists(os.path.join(a.dir, "out", "initial.png")), "fd3: headless frame written")
    a.send("ping 7")
    ln, dt = a.expect(lambda s: s.startswith("pong"), 2)
    check(ln == "pong 7" and dt < 0.1, "fd3: pong 7 immediate (%r, %.3f s)" % (ln, dt))
    a.send("key back press")
    ln, dt = a.expect(lambda s: s.startswith("back-"), 1)
    check(ln == "back-unhandled" and dt < 0.15, "fd3: back on main unhandled in 150 ms (%r %.3f)" % (ln, dt))
    a.send("key jog press 2")
    a.send("key push press")
    a.send("key back press")
    ln, dt = a.expect(lambda s: s.startswith("back-"), 1)
    check(ln == "back-handled" and dt < 0.15, "fd3: back on list handled in 150 ms (%r %.3f)" % (ln, dt))
    a.send("key push press")    # main again, focus on List -> list; no: focus is 2 -> opens list
    a.send("key back press")
    a.expect(lambda s: s.startswith("back-"), 1)
    a.send("key menu press")
    ln, _ = a.expect(lambda s: s.startswith("title ticks="), 2)
    check(ln is not None, "fd3: title line")
    a.send("bg")
    time.sleep(0.3)
    a.send("key menu press")
    ln1, _ = a.expect(lambda s: s.startswith("title ticks="), 2)
    time.sleep(2.2)
    a.send("key menu press")
    ln2, _ = a.expect(lambda s: s.startswith("title ticks="), 2)
    check(ln1 is not None and ln1 == ln2, "fd3: timers stopped in bg (%r vs %r)" % (ln1, ln2))
    a.send("fg")
    time.sleep(1.3)
    a.send("key menu press")
    ln3, _ = a.expect(lambda s: s.startswith("title ticks="), 2)
    check(ln3 is not None and ln3 != ln2, "fd3: timers resume in fg (%r)" % ln3)
    a.send("lang ru")
    a.send("key seek+ press")
    ln, _ = a.expect(lambda s: s.startswith("title lang="), 2)
    check(ln == "title lang=ru", "fd3: lang line (%r)" % ln)
    a.send("key tune press 1")
    ln, _ = a.expect(lambda s: s == "want-fg", 2)
    check(ln == "want-fg", "fd3: want-fg")
    a.sock.sendall(b"x" * 6000 + b"\n")
    a.send("garbage line")
    a.send("ping 8")
    ln, _ = a.expect(lambda s: s.startswith("pong"), 2)
    check(ln == "pong 8", "fd3: survives an over-long line and garbage")
    t0 = time.monotonic()
    a.send("quit")
    rc = a.wait_exit(3)
    check(rc == 0 and time.monotonic() - t0 < 2, "fd3: quit -> exit 0 within 2 s (rc %r)" % rc)
    check(os.path.exists(os.path.join(a.dir, "save", "demo.json")), "fd3: on_quit ran")

    b = App("fd3b")
    b.send("hello g80app/1 ru 1280 627")
    ln, _ = b.expect(lambda s: s == "ready", 15)
    check(ln == "ready", "fd3 eof: ready")
    t0 = time.monotonic()
    b.sock.close()
    rc = b.wait_exit(3)
    check(rc == 0 and time.monotonic() - t0 < 2, "fd3: EOF -> exit 0 within 2 s (rc %r)" % rc)
    check(os.path.exists(os.path.join(b.dir, "save", "demo.json")), "fd3 eof: on_quit ran")


def t_bt():
    exe = os.path.join(os.path.dirname(DEMO), "t_bt")
    a = App("bt", exe, G80_BT="1")
    ln, _ = a.expect(lambda s: s.startswith("bt "), 15)
    check(ln == "bt on", "bt: asks (%r)" % ln)
    a.send("bt ready")
    ln, _ = a.expect(lambda s: s.startswith("bt "), 2)
    check(ln == "bt search 20", "bt: on_bt gets the answer (%r)" % ln)
    a.send("bt found 00197D0A1B2C 001F00 OBDII")
    a.send("bt done search ok")
    ln, _ = a.expect(lambda s: s.startswith("bt "), 2)
    check(ln == "bt pair 00197D0A1B2C auto", "bt: pair (%r)" % ln)
    a.send("bt done pair ok")
    ln, _ = a.expect(lambda s: s.startswith("bt "), 2)
    path = "/tmp/g80sdk%d" % os.getpid()
    srv = socket.socket(socket.AF_UNIX)
    srv.bind(path)
    srv.listen(1)
    a.send("bt done connect ok " + path)
    c, _ = srv.accept()
    os.unlink(path)
    got = c.recv(10)
    c.sendall(got + b"!")
    ln, _ = a.expect(lambda s: s.startswith("title "), 5)
    check(ln == "title got ATI", "bt: g80_bt_open (%r)" % ln)
    a.send("bt gone screen")
    ln, _ = a.expect(lambda s: s.startswith("title gone"), 2)
    check(ln == "title gone screen", "bt: words are passed on whole (%r)" % ln)
    a.send("quit")
    check(a.wait_exit(3) == 0, "bt: ends")
    b = App("bt0", exe)
    ln, _ = b.expect(lambda s: s == "ready", 15)
    check(ln and not [x for x in b.lines if x.startswith("bt")], "bt: an older launcher is not asked")
    b.send("quit")
    b.wait_exit(3)


for t in (t_demo_script, t_demo_bg, t_timer_order, t_script_errors, t_no_script, t_fd3, t_bt):
    t()
print("test_sdk.py: %d checks, %d failures" % (checks, fails))
sys.exit(1 if fails else 0)
