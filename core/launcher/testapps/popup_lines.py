#!/usr/bin/env python3
"""The shell's lines for one of the car's pop-ups (spec 10 section 3.1), as headless script commands.

popup_lines.py <seq> <type> <popup_type> [key=value ...]
  title= text= btn=<type>:<text> (repeat, up to 4) timeout=<ms> keep=1 priority=<n> check=<text> checked=1
  words=<n> cuts the struct. "\\n" in a text is a line break.
"""
import struct
import sys

BUTTONS = {3: 0x2148, 6: 0x2114}


def build(ptype, poptype, args):
    b = bytearray(9620)

    def i32(off, v):
        struct.pack_into("<i", b, off, v)

    def text(off, s, cap):
        s = s.replace("\\n", "\n")[:cap - 1]
        b[off:off + 4 * len(s)] = s.encode("utf-32-le")

    i32(0, ptype)
    i32(9608, poptype)
    i32(9612, 1)
    i32(9616, 1)
    btns = []
    for a in args:
        k, v = a.split("=", 1)
        if k == "title":
            text(4, v, 65)
        elif k == "text":
            if ptype in (7, 12):
                text(4, v, 513)
            elif ptype == 1:
                text(8, v, 513)
            elif ptype == 3:
                lines = v.split("\\n")
                i32(4 + 0x104, len(lines))
                for n, s in enumerate(lines):
                    text(4 + 0x108 + 2064 * n, s, 513)
            else:
                text(4 + 0x104, v, 2052 if ptype == 6 else 513)
        elif k == "btn":
            btns.append(v.split(":", 1))
        elif k == "timeout":
            i32(9596, int(v))
        elif k == "keep":
            i32(9600, int(v))
        elif k == "priority":
            i32(9616, int(v))
        elif k == "check":
            text(4 + 0xd2c, v, 65)
        elif k == "checked":
            i32(4 + 0xe40, int(v))
        elif k == "count":
            pass
        elif k != "words":
            raise SystemExit("unknown key " + k)
    base = 4 + BUTTONS.get(ptype, 0x908)
    if ptype not in (1, 7, 12):
        i32(base, len(btns))
        for n, (t, s) in enumerate(btns):
            i32(base + 4 + 4 * n, int(t))
            text(base + 20 + 260 * n, s, 65)
    return bytes(b)


def lines(seq, raw):
    words = struct.unpack("<%dI" % (len(raw) // 4), raw)
    yield "popup %d %d" % (seq, len(words))
    cur, i = "", 0
    while i < len(words):
        run = 0
        while i + run < len(words) and words[i + run] == 0:
            run += 1
        cur += " z%d" % run if run else " %x" % words[i]
        i += run or 1
        if len(cur) > 900 or i == len(words):
            yield "popup-data %d%s" % (seq, cur)
            cur = ""
    yield "popup-show %d" % seq


def main():
    seq, ptype, poptype = (int(x) for x in sys.argv[1:4])
    raw = build(ptype, poptype, sys.argv[4:])
    for a in sys.argv[4:]:
        if a.startswith("words="):
            raw = raw[:4 * int(a[6:])]
    for s in lines(seq, raw):
        print("shell " + s)


main()
