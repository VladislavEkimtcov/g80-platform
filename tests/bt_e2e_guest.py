#!/usr/bin/env python
"""Emulator only (emulator_bt.sh; Python 2.6, as meego): the helper "g80launcher --bt" on /dev/ttyPCH0, where bt_sim.py ("unit") plays
the module and the unit's REAL phone app is the other reader: it must be held whole, be the same process afterwards however the helper ends,
and lose nothing; then a stand-in phone app that sits in a blocking read, which must not take a byte while it is held.
Prints PASS/FAIL lines, then RESULT.   bt_e2e_guest.py [seconds to hold it]"""
import fcntl
import os
import re
import select
import signal
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
EXE = "/usr_data/g80/launcher/g80launcher"
OBD, MOD = "00197D0A1B2C", "/tmp/fakebt"
BAD = [0]


def say(t):
    sys.stdout.write(t + "\n")
    sys.stdout.flush()


def check(what, ok, more=""):
    say("  %s %s %s" % ("PASS" if ok else "FAIL", what, "" if ok else more))
    BAD[0] += not ok


def stat(path):
    return open(path).read().rsplit(")", 1)[1].split()


def threads(pid):
    return set(stat("/proc/%d/task/%s/stat" % (pid, t))[0] for t in os.listdir("/proc/%d/task" % pid))


def lives(what):                # the phone app runs, and it is the process it was
    time.sleep(0.3)
    a = os.path.exists("/proc/%d" % real) and stat("/proc/%d/stat" % real)[0]
    time.sleep(8)               # after a SIGCONT the car had a new one within 5 s
    now = os.path.exists("/proc/%d" % real) and stat("/proc/%d/stat" % real)[19]
    t = now and threads(real) or set()
    check(what, a and a in "SRD" and now == START and not t & set("Tt"), "%s, then %s %s" % (a, now == START and "the same process" or "restarted", t))


class Bench(object):
    def __init__(self, own=None):
        self.m, self.log, self.phone, args = None, MOD + "/log", real, []
        if own:
            d = tempfile.mkdtemp()
            self.m = subprocess.Popen([sys.executable, HERE + "/bt_sim.py", d, "echo"] + own)
            while not os.path.exists(d + "/uart"):
                time.sleep(0.05)
            uart, p = open(d + "/uart").read().split()
            self.phone, self.log, self.d, args = int(p), d + "/log", d, ["--uart", uart, "--phone", p]
        self.p = subprocess.Popen([EXE, "--bt"] + args, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        f = self.p.stdout.fileno()
        fcntl.fcntl(f, fcntl.F_SETFL, fcntl.fcntl(f, fcntl.F_GETFL) | os.O_NONBLOCK)
        self.text, self.pos, self.t = "", 0, 0
        self.wait("^ready$")
        t = threads(self.phone)
        check("every thread of the phone app is held", t <= set("Tt"), str(t))

    def turn(self):
        if time.time() - self.t > 1:
            self.t = time.time()
            self.say("hb")
        if select.select([self.p.stdout], [], [], 0.05)[0]:
            try:
                self.text += os.read(self.p.stdout.fileno(), 4096)
            except OSError:
                pass

    def say(self, t):
        self.p.stdin.write(t + "\n")
        self.p.stdin.flush()

    def wait(self, rx, secs=40):
        end = time.time() + secs
        while time.time() < end:
            m = re.compile(rx, re.M).search(self.text, self.pos)
            if m:
                self.pos = m.end()
                return m
            self.turn()
        check("answer " + rx, False, self.text[-600:])
        say("RESULT %d failed" % BAD[0])
        sys.exit(1)

    def ask(self, t, rx="ok"):
        self.say(t)
        return self.wait("^done %s %s$" % (t.split()[0], rx))

    def link(self):
        self.ask("search 20")
        self.ask("pair %s auto" % OBD)
        self.ask("serial " + OBD)
        s = socket.socket(socket.AF_UNIX)
        s.connect(self.ask("connect " + OBD, "ok (.*)").group(1))
        s.settimeout(10)
        return s

    def talk(self, s, n):       # both devices of bt_sim give back what they get; the ELM says more
        t0, got = time.time(), 0
        for i in range(n):
            s.sendall("ATI\r")
            b = ""
            while "ATI\r" not in b:
                self.turn()
                b += s.recv(4096)
            while select.select([s], [], [], 0.03)[0] and s.recv(4096):
                pass
            got += 1
        return got == n and (time.time() - t0) / n

    def end(self):
        self.say("quit")
        self.wait("^gone off$")
        self.p.wait()

    def stop(self):
        if self.m:
            self.m.send_signal(signal.SIGTERM)
            self.m.wait()


hold = int(sys.argv[1]) if len(sys.argv) > 1 else 30        # as long as a real session: does anything else on the unit suffer?
real = int(subprocess.Popen(["pidof", "AppBtPhone"], stdout=subprocess.PIPE).communicate()[0].split()[0])
START = stat("/proc/%d/stat" % real)[19]
inits = open(MOD + "/log").read().count("ECNRVER=1?")       # it asks this once in its life
say("== the unit's own phone app, pid %d, uid %d; we are uid %d" % (real, os.stat("/proc/%d" % real).st_uid, os.getuid()))
b = Bench()
t0 = time.time()
s = b.link()
say("       found, paired and connected in %.1f s" % (time.time() - t0))
dt = b.talk(s, 20)
check("a serial line: 20 questions, %.0f ms each" % (dt * 1000), dt)
end = time.time() + hold
while time.time() < end:
    b.turn()
check("held %d s more" % hold, threads(real) <= set("Tt"))
check("and still a serial line", b.talk(s, 2))
b.end()
lives("given back: the phone app goes on as if nothing had been")
check("it did not start again", open(MOD + "/log").read().count("ECNRVER=1?") == inits)

say("== the helper is killed: the kernel lets go")
b = Bench()
os.kill(b.p.pid, signal.SIGKILL)
b.p.wait()
lives("the phone app goes on")

say("== the launcher is gone")
b = Bench()
b.p.stdin.close()
b.p.wait()
lives("the phone app goes on")

say("== the launcher hangs")
b = Bench()
b.t = time.time() + 99
b.wait("^gone launcher$", 12)
b.p.wait()
lives("the phone app goes on")
check("no other link was touched", "!!" not in open(MOD + "/log").read())

say("== a phone app that sits in a blocking read")
b = Bench(["blockread"])
s = b.link()
b.talk(s, 10)
f = b.d + "/stolen"
check("it took nothing while it was held", not os.path.exists(f) or not os.path.getsize(f), os.path.exists(f) and repr(open(f).read()[:80]))
b.end()
b.stop()
say("RESULT %d failed" % BAD[0])
