#!/usr/bin/env python3
"""test_btdev.py <g80launcher>: the helper of bt.c ("--bt") against emulator/bt_sim.py: finding, pairing, the serial line byte for byte, and
above all that the phone app is never left stopped and loses nothing. The cases run at the same time."""
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

EXE = str(Path(sys.argv[1]).resolve())
SIM = str(Path(__file__).resolve().parents[3] / "emulator/bt_sim.py")
OBD, PHONE = "00197D0A1B2C", "A4C3F0112233"
ALL = []


def state(pid):
    return subprocess.run(["ps", "-o", "state=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()[:1]


class Bench:
    def __init__(self, *sc, up=True, phones=False):
        self.d = Path(tempfile.mkdtemp(prefix="g80bt", dir="/tmp"))
        self.sim = subprocess.Popen([sys.executable, SIM, str(self.d), "echo", *sc])
        while not (self.d / "uart").exists():
            time.sleep(0.02)
        uart, p = (self.d / "uart").read_text().split()
        self.phone, self.beat, self.text, self.pos = int(p), True, "", 0
        self.e = subprocess.Popen([EXE, "--bt", "--uart", uart, "--phone", p, "--sock", str(self.d / "s")], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  env=dict(os.environ, **({"G80_BT_PHONES": "1"} if phones else {})))
        self.phones = phones
        os.set_blocking(self.e.stdout.fileno(), False)
        ALL.append(self)
        threading.Thread(target=self.hb, daemon=True).start()
        if up:
            self.wait("^ready$")
            assert state(self.phone) == "T", "the phone app must be held while we use the line"

    def hb(self):
        while self.e.poll() is None:
            if self.beat:
                try:
                    self.say("hb")
                except (OSError, ValueError):
                    return
            time.sleep(1)

    def say(self, t):
        self.e.stdin.write((t + "\n").encode())
        self.e.stdin.flush()

    def wait(self, rx, secs=20):
        end = time.time() + secs
        while time.time() < end:
            self.text += (self.e.stdout.read() or b"").decode()
            m = re.compile(rx, re.M).search(self.text, self.pos)
            if m:
                self.pos = m.end()
                return m
            time.sleep(0.01)
        raise AssertionError(f"no {rx!r} in:\n{self.text[-1500:]}\nmodule: {self.log()[-500:]}")

    def ask(self, t, rx, secs=20):
        self.say(t)
        return self.wait(r"^done " + t.split()[0] + " " + rx + "$", secs)

    def log(self):
        return (self.d / "log").read_text()

    def link(self, pin="auto"):
        self.ask("search 20", "ok")
        self.ask(f"pair {OBD} {pin}", "ok")
        self.ask(f"serial {OBD}", "ok")
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.ask(f"connect {OBD}", "ok (.*)")[1])
        return s

    def awake(self, secs):
        end = time.time() + secs
        while time.time() < end:
            if state(self.phone) in ("S", "R", "I"):
                return True
            time.sleep(0.02)
        return False

    def close(self, why="off", code=0):
        if self.e.poll() is None and why == "off" and not self.e.stdin.closed:
            self.say("quit")
        self.wait(f"^gone {why}$")
        assert self.awake(0.3), "the phone app was left stopped"
        assert self.e.wait(5) == code
        s = self.d / "stolen"
        assert "!!" not in self.log(), "another device's link was touched"
        assert self.phones or PHONE not in self.text and "Some" not in self.text and "+1555" not in self.text, "something about the phone got out"
        assert "&PAIRQ" not in self.text, "a PIN is in the log"
        assert "&SPRX" not in (s.read_text(errors="replace") if s.exists() else ""), "the phone app read our data"


def echo(s, data):
    s.settimeout(20)
    threading.Thread(target=s.sendall, args=(data,), daemon=True).start()
    got = b""
    while len(got) < len(data):
        b = s.recv(4096)
        assert b, f"the line closed after {len(got)} of {len(data)} bytes"
        got += b
    assert got == data, "bytes changed on the way"


def normal():
    b = Bench()
    b.ask("paired", "ok 1")
    assert "device" not in b.text, "a phone is in the list"
    s = b.link()
    assert re.search(rf"^found {OBD} 001F00 OBDII$", b.text, re.M) and "0011223344AA" not in b.text
    rnd = random.Random(7)
    echo(s, bytes(rnd.randrange(256) for _ in range(6000)) + b'"\r\nOK\r\n&BSCR:P1,1,0,32\r\n+RING\r\n')
    b.ask("disconnect", "ok")
    assert s.recv(10) == b""
    b.ask("paired", "ok 2")
    assert re.search(rf"^device {OBD} 001F00 OBDII$", b.text, re.M)
    s = socket.socket(socket.AF_UNIX)
    s.connect(b.ask(f"connect {OBD}", "ok (.*)")[1])
    echo(s, b"hello")
    s.close()                                   # the app hangs up
    b.wait("^lost$")
    assert b.log().count("AT&BSCQ=P1,1,32") == 2
    b.ask(f"forget {OBD}", "ok")
    b.close()


def refused():
    b = Bench()
    for t, r in ((f"connect {PHONE}", "unknown"), (f"forget {PHONE}", "unknown"), (f"serial {PHONE}", "unknown"), (f"pair {OBD} 1234", "unknown"),
                 (f'pair {OBD} 12"34', "bad"), ("connect 00", "unknown"), ("search 900", "bad"), ("AT&FRST", "bad"), ("dance", "bad")):
        b.ask(t, r)
    assert "DPA" not in b.log() and "FRST" not in b.log() and "BSCQ" not in b.log()
    b.say("search 20")
    b.say("paired")
    b.wait("^done paired busy$")
    b.wait("^done search ok$")
    b.close()


def pins():
    b = Bench("pin")
    b.ask("search 20", "ok")
    b.ask(f"pair {OBD} auto", "pin")
    b.link("9876")
    b.close()
    b = Bench("full")
    b.ask("search 20", "ok")
    b.ask(f"pair {OBD} auto", "full")
    b.close()


def odd_devices():
    b = Bench("noserial", "busy")
    b.ask("search 20", "ok")
    b.ask(f"pair {OBD} auto", "ok")
    b.ask(f"serial {OBD}", "none")
    b.ask(f"connect {OBD}", "ok .*")            # the second try
    b.close()
    b = Bench("prompt")
    b.link()
    assert "code 123456" in b.text and "PAIRP=" not in b.log(), "another device's PIN question was answered"
    b.close()


def calls():
    b = Bench("incall", up=False)
    b.wait("^no call$")
    assert b.awake(0.3) and b.e.wait(5) == 3
    for sc in ("call", "dial"):
        b = Bench(sc, "after=3")
        s = b.link()
        t = time.time()
        for i in range(3):
            s.sendall(b"x")
            time.sleep(0.1)
        b.close("call")
        assert time.time() - t < 2 and s.recv(100)[-1:] in (b"x", b"")
        assert "AT&BSCQ=P1,1,32" in b.log()


def lost():
    b = Bench("drop", "after=2")
    s = b.link()
    s.sendall(b"ab")
    time.sleep(0.2)
    s.sendall(b"cd")
    b.wait("^lost$")
    b.close()


def dead():
    b = Bench("dead", up=False)
    b.wait("^no module$")
    assert b.awake(0.3) and b.e.wait(5) == 3


def in_the_middle():
    b = Bench()
    b.say("search 20")
    b.say("cancel")
    b.wait("^done search (canceled|ok)$")
    b.link()
    b.e.stdin.close()                           # the launcher is gone
    b.close("off")
    assert "AT&BSCQ=P1,1,32" in b.log()


def slow_module():      # the names come long after the time of the search; busy at first, and after a search was stopped
    b = Bench("names")
    b.ask("search 5", "ok")
    assert f"found {OBD} 001F00 OBDII" in b.text, "the search was cut off before the names came"
    assert "log search: 3 answers, 2 devices for the app, 0 not understood" in b.text and "a phone, left out (class 5A020C)" in b.text
    assert "AT&BDI=0" not in b.log()
    b.close()
    b = Bench("hold")
    b.say("search 5")
    b.wait(f"^found {OBD}")
    b.say("cancel")
    b.wait("^done search (canceled|ok)$")
    b.ask(f"pair {OBD} auto", "ok")
    assert b.log().count("AT&BDI=1") == 2
    b.close()


def limits():           # the module refuses a search for more than 20 devices, whole: no search of launcher 1.16.0 to 1.19.0 ever began
    b = Bench("noname")
    b.ask("search 5", "ok")
    n = [int(x) for x in re.findall(r"^AT&BDI=1,5,(\d+)$", b.log(), re.M)]
    assert n and max(n) <= 20, n
    assert f"found {OBD} 001F00 Unknown" in b.text
    assert "log < &BDIN:I1,7,\"..\",00197D......,001f00" in b.text and "Mazda" not in "".join(x for x in b.text.splitlines() if x.startswith("log"))
    b.ask(f"pair {OBD} auto", "ok")
    b.close()


def after_start():      # the car connects its phones by itself: refused (1004) until it is done, then all goes on
    b = Bench("boot")
    t = time.time()
    b.ask("search 5", "ok")
    assert f"found {OBD}" in b.text and time.time() - t > 4
    assert "log < &ECA:1004:BDI" in b.text and "log < &BTSTATE:" in b.text
    b.close()


def error_lines():      # with and without a number; each ends the command at once
    b = Bench("nocodes", "boot")
    t = time.time()
    b.ask("search 5", "failed")
    assert time.time() - t < 2
    b.close()
    b = Bench("left")
    b.link()
    b.close()


def beside_a_phone():   # as on the car, 2026-12-29: AT&PAIRQ gets its OK, the module rejects the dongle and says nothing, for ever
    b = Bench("other", "leaves=6")
    t = time.time()
    b.ask("search 5", "ok")
    b.ask(f"pair {OBD} auto", "refused 1011")
    assert time.time() - t < 4 and "PAIRQ" not in b.log(), "told at once, and nothing is tried that cannot work"
    assert "log pair: P0 is connected" in b.text
    time.sleep(6)
    b.ask(f"pair {OBD} auto", "ok")             # it has gone: the same search still counts
    b.ask(f"serial {OBD}", "ok")
    b.ask(f"connect {OBD}", "ok .*")
    b.close()
    b = Bench("other", "leaves=6")              # paired already: the module says it itself
    b.ask("search 5", "ok")
    time.sleep(6)
    b.ask(f"pair {OBD} auto", "ok")
    b.close()


def no_answer():        # the dongle does not answer: the module says nothing here, too, but its state shows the end
    b = Bench("mute")
    b.ask("search 5", "ok")
    t = time.time()
    b.ask(f"pair {OBD} auto", "timeout", 40)    # not a wrong PIN
    assert b.log().count("PAIRQ") == 2 and time.time() - t < 20, "tried twice, and no longer than it takes"
    assert len(re.findall(r"^log pair: it ended without a word after \d+ ms$", b.text, re.M)) == 2
    b.close()
    b = Bench("mute", "soon")                   # over before one has looked twice
    b.ask("search 5", "ok")
    t = time.time()
    b.ask(f"pair {OBD} auto", "timeout", 40)
    assert time.time() - t < 8
    b.close()


def own_pin():          # the module answers by itself: it keeps as many digits as the length has characters
    b = Bench("autopin")
    b.ask("search 5", "ok")
    b.ask(f"pair {OBD} 1234", "ok")
    assert 'AT&PAIRQ=I1,0004,"1234"' in b.log()
    b.close()


def left_alone():       # the person leaves in the middle of a pairing: the module's question is answered with no, not left to the phone app
    for sc, no in (("normal", "AT&PAIRP=R0,1"), ("prompt", "AT&SSPP=R0,0")):
        b = Bench(sc)
        b.ask("search 5", "ok")
        b.say(f"pair {OBD} auto")
        b.wait("^log > AT&PAIR")
        b.close()
        assert no in b.log(), b.log()


def silence():
    b = Bench()
    b.link()
    b.beat = False                              # the launcher hangs
    b.wait("^gone launcher$", 12)
    b.pos = 0
    b.close("launcher")


def long_link():                                # quiet for longer than any time limit but the idle one
    b = Bench()
    s = b.link()
    time.sleep(8)
    echo(s, b"still there")
    b.close()


def phone_app():                                # app.json "bluetooth": "phone"
    b = Bench(phones=True)                      # an iPhone: known, but it has no serial port
    b.ask("paired", "ok 1")
    assert re.search(rf'^device {PHONE} 7A020C Some "Phone$', b.text, re.M)
    b.ask(f"serial {PHONE}", "none")
    b.ask(f"connect {PHONE}", "refused .*")
    b.ask(f"forget {PHONE}", "unknown")         # never, whatever the app is allowed
    b.ask("search 20", "ok")
    b.ask(f"pair {PHONE} auto", "unknown")
    assert "0011223344AA" not in b.text, "a phone nearby is in the list"
    assert "DPA" not in b.log() and "PAIRQ" not in b.log()
    b.say("quit")
    b.wait("^gone off$")
    assert b.awake(0.3)
    b = Bench("phoneapp", phones=True)
    b.ask(f"serial {PHONE}", "ok")
    s = socket.socket(socket.AF_UNIX)
    s.connect(b.ask(f"connect {PHONE}", "ok (.*)")[1])
    echo(s, bytes(range(256)) * 8)
    b.close()
    assert "AT&BSCQ=P0,1,32" in b.log()         # the serial link only: the phone stays connected otherwise


CASES = [limits, after_start, error_lines, beside_a_phone, no_answer, own_pin, left_alone, slow_module, silence, long_link, phone_app, normal, refused, pins, odd_devices, calls, lost, dead, in_the_middle]


def one(f):
    t = time.time()
    try:
        f()
        return f.__name__, None, time.time() - t
    except Exception as e:      # noqa: BLE001
        return f.__name__, f"{type(e).__name__}: {e}", time.time() - t


with ThreadPoolExecutor(5) as ex:
    res = list(ex.map(one, CASES))
for b in ALL:
    for p in (b.e, b.sim):
        if p.poll() is None:
            p.terminate()
            p.wait(10)
    shutil.rmtree(b.d)
for n, e, t in res:
    print(f"{'FAIL' if e else 'ok  '} {n} ({t:.1f} s)" + (f"\n     {e}" if e else ""))
sys.exit(any(e for _, e, _ in res))
