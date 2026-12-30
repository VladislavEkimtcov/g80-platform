#!/usr/bin/env python3
"""bt_sim.py: a stand-in for the head unit's Bluetooth module (the AT dialect of docs/62) with devices around it.

  bt_sim.py <dir> <device program | echo> [scenario ...]     makes a pty, writes "<its name> <phone app pid>" to <dir>/uart, serves until killed

The factory phone app is played by a child process that reads the same pty: whatever it reads while it should be held still is written
to <dir>/stolen. <dir>/log has the commands. The device program is what sits behind the serial link of "OBDII" (stdin/stdout); "echo" sends back
every byte. Scenarios:
  pin (the device wants 9876), full, noserial, busy (first connect fails), dead (module silent), prompt (PIN question from another device in
  the middle), blockread (the phone app sits in a blocking read, as the real one does), incall (a call is on from the start)
  call, dial, drop: after 40 pieces of data (after=N) it rings / a call is dialled on the phone / the link is lost
  old (the device knows no ATFC commands)
  noname (the dongle never tells its name), mute (the dongle does not answer: no line ever comes, as from the real module; with soon: after 0.4 s), nocodes (error numbers are off: a bare ERROR)
  boot (the module connects phones by itself for the first 5 s after the first command)
  other (a phone is connected: no second device, and a pairing gets its OK and then no line at all), leaves=N (it goes N s after the first command)
  autopin (AT&PAIRM=1: the module answers a PIN question by itself with the PIN of AT&PAIRQ; without it, it asks, as the car sets it: AT&PAIRM=2)
  left (the serial link is still up from before)
  names (a search tells what it found only 6 s after its time is over), late (the dongle is not there before the third search), away (it never is), half (it is there in
  every other search), hold (busy, 1004, for 1.5 s after a search was stopped, and at a first search of 5 s)
  phoneapp (the paired phone has a serial port, too: an app is open there; the device program, or phone=<program>, is behind it)
  unit (in the emulator: /dev/ttyPCH0 leads here and the unit's own phone app is the other reader; every unknown command gets OK)
Also runs on the unit's Python 2.6."""
import fcntl
import os
import pty
import random
import re
import select
import signal
import subprocess
import sys
import time
import tty

d, device, sc = sys.argv[1], sys.argv[2], set(sys.argv[3:])
after = int(([x[6:] for x in sc if x.startswith("after=")] or [40])[0])
m, s = pty.openpty()
tty.setraw(s)
tty.setraw(m)
name = os.ttyname(s)
phone = 0 if "unit" in sc else os.fork()
if phone == 0 and "unit" not in sc:          # the phone app: reads whatever comes (not with a blocking read: macOS finishes that one after a SIGSTOP, Linux does not)
    os.close(m)
    if "blockread" not in sc:
        fcntl.fcntl(s, fcntl.F_SETFL, fcntl.fcntl(s, fcntl.F_GETFL) | os.O_NONBLOCK)
    while True:
        if "blockread" not in sc:
            select.select([s], [], [], 0.05)
        try:
            b = os.read(s, 4096)
        except OSError:
            continue
        with open(d + "/stolen", "ab") as f:
            f.write(b)
log = open(d + "/log", "w", buffering=1)
elm = behind = None
OBD, PHONE = "00197D0A1B2C", "A4C3F0112233"
paired = {0: (PHONE, 'Some "Phone', "7A020C")}
if "full" in sc:
    paired.update((i, ("00000000000%d" % i, "Other %d" % i, "7A020C")) for i in range(1, 5))
RULED = {"AT&BDI": "BDI", "AT&PAIRQ": "PAIRQ", "AT&SDP": "SDP", "AT&BSCQ": "BSCQ"}       # only at rest or connected, else 1004
leaves = float(([x[7:] for x in sc if x.startswith("leaves=")] or [1e9])[0])
state = {"pairing": 0.0, "asked": None, "first": 0.0, "call": "incall" in sc, "linked": None, "tx": 0, "fails": 1 if "busy" in sc else 0, "out": b"", "searches": 0, "until": 0.0, "looking": 0.0, "found": 0, "booted": 0.0}
later = []              # (time, bytes)
rnd = random.Random(3)


def send(t, wait=0.0):
    later.append((time.time() + wait, ("\r\n" + t + "\r\n").encode()))


def error(n, c):                # as the module's firmware writes it
    send("ERROR" if "nocodes" in sc else "&ECA:%d:%s" % (n, re.sub(r"[^A-Z].*", "", c[3:])))


def phone_up(now):
    return "other" in sc and now < (state["first"] or now) + leaves


def gap(now):                   # the first number of &BTSTATE: 1 at rest, 3 pairing, 5 connecting what it has paired, 8 connecting by itself, 12 connected
    return 3 if now < state["pairing"] else 5 if now < state["until"] else 8 if now < state["booted"] else 12 if phone_up(now) or state["linked"] else 1


def pin_is(pin, wait):          # the end of a pairing with a PIN; the module's only failure number is 1
    state["pairing"] = time.time() + wait
    if pin == ("9876" if "pin" in sc else "1234"):
        send('&PAIRR:0,R0,P%d,5,"OBDII"' % add_pair(), wait)
    else:
        send("&PAIRR:1,R0", wait)


def add_pair():
    p = min(i for i in range(5) if i not in paired)
    paired[p] = (OBD, "Unknown" if "noname" in sc else "OBDII", "1F00")
    state["until"] = time.time() + 1.5          # it tries to connect what it has paired [length made up]
    return p


def command(c):
    log.write(c + "\n")
    if "dead" in sc:
        return
    now = time.time()
    if not state["booted"]:
        state["first"] = now
        state["booted"] = now + (5 if "boot" in sc else 0)
    looking = now < state["looking"]
    if c.split("=")[0] in RULED and c != "AT&BDI=0" and (now < max(state["booted"], state["until"], state["pairing"]) or looking):
        error(1004, c)
        return
    if c == "AT&LPBD":
        for p, (a, n, cod) in sorted(paired.items()):
            up = state["linked"] == "P%d" % p or p == 0 and phone_up(now)
            send('&LPBD:P%d,%d,"%s",%s,%s,%d,%d' % (p, len(n), n, a, cod, up, p == 0))       # connected now; the last one that was
        send("&LPBD:END")
        send("OK")
    elif c == "AT&CLCC?":           # seen on the car: OK alone when there is no call
        if state["call"]:
            send('&CLCC:1,0,0,0,0,12,"+15550100123",145')
        send("OK")
    elif c == "AT&BTSTATE?":
        send("&BTSTATE:%d,1,1,1,1,1,1,1" % gap(now))
        send("OK")
    elif "hold" in sc and c.startswith("AT&BDI=1,5,") and not state["searches"]:
        state["searches"] += 1
        error(1004, c)
    elif c.startswith("AT&BDI=1"):
        a = [int(x) for x in c.split("=")[1].split(",")] + [15, 20]
        if not (1 <= a[1] <= 600 and 1 <= a[2] <= 20):      # the firmware's own limits
            error(1003, c)
            return
        state["searches"] += 1
        n = state["searches"]
        w = a[1] + 6 if "names" in sc else 0
        send("OK")
        send('&BDIN:I0,5,"Mazda",112233445566,240404', w + 0.1)
        there = not ("away" in sc or "late" in sc and n < 3 or "half" in sc and n % 2 == 0)
        if there:
            send('&BDIN:I1,%s,%s,001f00' % ('7,"Unknown"' if "noname" in sc else '5,"OBDII"', OBD), w + 0.2)
        send('&BDIN:I2,7,"Unknown",0011223344AA,5a020c', w + 0.25)
        send("&BDIN:END", w + 0.5)
        state["looking"], state["found"] = now + w + 0.5, there
    elif c.startswith("AT&BDI=0"):
        if not looking:
            error(1004, c)
            return
        state["looking"] = 0.0
        if "hold" in sc:
            state["until"] = now + 1.5
        later[:] = [x for x in later if b"BDIN" not in x[1]]
        send("OK")
        send("&BDIN:END", 0.05)
    elif c.startswith("AT&PAIRQ="):
        g = re.match(r'AT&PAIRQ=I1,(\d+),"(\d+)"$', c)
        if not g or not state["found"] or len(g.group(1)) > 16:
            error(1003, c)
            return
        send("OK")
        n = len(g.group(1))         # a fault of the module: it copies as many characters of the PIN as the LENGTH has digits, over "0000"
        kept = g.group(2)[:n] + "0000"[n:]
        state["pairing"] = now + 30
        if "mute" in sc:            # the page is not answered. It tells the end of a pairing only if it has asked something before
            state["pairing"] = now + (0.4 if "soon" in sc else 5)
        elif phone_up(now):         # it says no to the dongle by itself
            state["pairing"] = now + 0.8
        elif "prompt" in sc:
            send('&PAIRP:R0,112233445566,5,"Mazda"', 0.05)
            send('&SSPP:R0,1,%s,5,"OBDII",123456' % OBD, 0.1)
            state["asked"] = "ssp"
        elif "autopin" in sc:
            pin_is(kept, 0.2)
        else:
            send('&PAIRP:R0,%s,5,"OBDII"' % OBD, 0.1)
            state["asked"] = "pin"
    elif c.startswith("AT&PAIRP=") and state["asked"] == "pin":
        if c == "AT&PAIRP=R0,1":            # no
            send("OK")
            state["asked"] = None
            pin_is("no", 0.1)
            return
        g = re.match(r'AT&PAIRP=R0,0,(\d+),"(\w+)"$', c)
        if not g:
            error(1003, c)
            return
        send("OK")
        state["asked"] = None
        pin_is(g.group(2)[:int(g.group(1))], 0.2)
    elif c.startswith("AT&SSPP="):
        send("OK")
        if state["asked"] == "ssp":
            state["asked"], state["pairing"] = None, now + 0.1
            if c.endswith(",0"):
                send("&PAIRR:1,R0", 0.1)
                return
            send('&PAIRR:0,R0,P%d,5,"OBDII"' % add_pair(), 0.1)
    elif c.startswith("AT&SDP=P"):
        send("OK")
        bits = 0 if "noserial" in sc else 32
        if c[7:] == "P0":           # an iPhone in a car's log: 31. An Android phone with an SPP server open: 32 more [from code]
            bits = 63 if "phoneapp" in sc else 31
        send("&SDP:%s,0,%d" % (c[7:], bits), 0.1)
    elif c.startswith("AT&BSCQ="):
        p, mode, bits = c[8:].split(",")
        if bits != "32" or (p == "P0" and "phoneapp" not in sc):
            error(1003, c)
            log.write("!! touched another link\n")
            return
        if mode == "0" and phone_up(now) and p != "P0":
            error(1011, c)
            return
        if mode == "0" and "left" in sc:
            sc.discard("left")
            state["linked"] = p
            error(1005, c)
            return
        send("OK")
        if mode == "0":
            if state["fails"]:
                state["fails"] -= 1
                send("&BSCR:%s,0,1,32,4" % p, 0.1)
                return
            send("&BSCR:%s,7" % p)
            send("&BSCR:%s,0,0,32" % p, 0.1)
            state["linked"] = p
        else:
            send("&BSCR:%s,1,0,32" % p, 0.05)
            state["linked"] = None
    elif c.startswith("AT&DPA=P"):
        paired.pop(int(c[8:]), None)
        send("OK")
    else:
        send("OK" if "unit" in sc else "&ECA:1002")


def data(b):            # AT&SPTX
    global elm, behind
    prog = ([x[6:] for x in sc if x.startswith("phone=")] or [device])[0] if state["linked"] == "P0" else device
    if elm and prog != behind:
        elm.kill()
        elm.wait()
        elm = None
    behind = prog
    if not elm and prog != "echo":
        elm = subprocess.Popen([prog], stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    if not state["linked"]:
        error(5001, "AT&SPTX")
        return
    state["tx"] += 1
    if state["tx"] % 17 == 5:
        error(1004, "AT&SPTX")      # still sending: must be tried again
        return
    send("OK")
    if "old" in sc and b.startswith(b"ATFC"):
        state["out"] += b"?\r\r>"
        return
    if elm:
        elm.stdin.write(b)
    else:
        state["out"] += b
    if state["tx"] == after and "call" in sc:
        send("+RING")
    if state["tx"] == after and "dial" in sc:
        state["call"] = True
        send("+CIEV:3,2")
    if state["tx"] == after and "drop" in sc:
        send("&BSCR:%s,1,0,32" % state["linked"])
        state["linked"] = None


if "unit" in sc:
    os.chmod(name, 0o666)
    os.symlink(name, "/dev/ttyPCH0")
with open(d + "/uart.tmp", "w") as f:
    f.write("%s %d\n" % (name, phone))
os.rename(d + "/uart.tmp", d + "/uart")


def bye(*_):
    for p in (phone, elm and elm.pid):
        if p:
            os.kill(p, signal.SIGKILL)
    os._exit(0)


signal.signal(signal.SIGTERM, bye)
buf = b""
end = time.time() + (3600 if "unit" in sc else 240)
while time.time() < end:
    r, _, _ = select.select([m] + ([elm.stdout] if elm else []), [], [], 0.005)
    if m in r:
        buf += os.read(m, 4096)
    if elm and elm.stdout in r:
        state["out"] += os.read(elm.stdout.fileno(), 4096)
    while state["out"] and state["linked"]:     # in pieces of any size, with a line of its own between them now and then
        k = rnd.randint(1, 60)
        b, state["out"] = state["out"][:k], state["out"][k:]
        later.append((time.time(), ('\r\n&SPRX:%d,"' % len(b)).encode() + b + b'"\r\n'))
        if rnd.random() < 0.1:
            send("+CIEV:5,4")
    while buf:
        g = re.match(br'AT&SPTX=(\d+),"', buf)
        if g:
            n = int(g.group(1))
            if len(buf) < g.end() + n + 2:
                break
            data(buf[g.end():g.end() + n])
            buf = buf[g.end() + n + 2:]
            continue
        if b"\r" not in buf:
            break
        l, buf = buf.split(b"\r", 1)
        command(l.decode())
    now = time.time()
    due = b"".join(b for t, b in later if t <= now)
    later[:] = [x for x in later if x[0] > now]
    while due:                                  # and cut anywhere on the way
        k = rnd.randint(1, 300)
        os.write(m, due[:k])
        due = due[k:]
bye()
