#!/usr/bin/env python3
"""can_sim.py: host end of the emulated head unit's can0 (SHIMS.md H15, docs/41 §9.4).

The guest module g80emu_can.ko (emulator/shim/can_uart/) creates can0 and forwards every frame
sent on it over its own pci-serial (02:0a.0) to a QEMU TCP server (g80emu: 4566 + 100*(instance-1)).
Line protocol, ASCII, one frame per line:

    guest -> host   T <id-hex> <dlc> <data-hex>      a frame an app sent on can0
    host  -> guest  R <id-hex> <dlc> <data-hex>      a frame "from the bus", netif_rx()'d onto can0

  id: 3 hex digits = 11-bit, 8 = 29-bit; data: 2*dlc hex digits, omitted for dlc 0, "R" = remote.

Simulator (default mode):
  * logs every frame with a timestamp to stdout; --log FILE appends candump lines
        (<epoch>) can0 <ID>#<HEX>          ("T" frames as sent by the HU; injected ones are
                                           logged too, marked "# injected" on stdout only)
  * --decoder FILE.py: a module exposing decode(can_id, data: bytes) -> str | None; its text is
    printed next to the raw frame (emulator/can_decoders.py is an example: 0x114 media state)
  * control port (--ctl-port, default --port + 1), text lines, one reply line each:
        send <id> <hex>        inject a frame into the guest (also <id>#<hex>)   -> ok | error ...
        wait <id>[,<id>] [s] [since]
                               block until the next frame with one of those IDs -> <ID>#<HEX> | timeout
                               ("next" = after frame number <since>, default: now; get it from count)
        last <id>              the most recent frame seen with that ID             -> <ID>#<HEX> | none
        count [<id>]           frames seen (with that ID); "count" alone = frame number -> <n>
        status                 connected / frame counters
    e.g.  echo "send 5d7 0102" | nc -w1 127.0.0.1 4567

Client one-shots (for scripts; talk to a running simulator's control port):
    can_sim.py --ctl-port 4567 --send 5D7 0102
    can_sim.py --ctl-port 4567 --expect 115 --timeout 30     # prints 115#..., exit 1 on timeout
    n=$(can_sim.py --ctl-port 4567 --count); <make the guest send>; can_sim.py --ctl-port 4567 --expect 115 --since $n
    can_sim.py --ctl-port 4567 --last 114
  or from Python: import can_sim; can_sim.ctl("wait 115 30", port=4567)

Standard library only. Run with: python3 -I emulator/can_sim.py
"""
import argparse, importlib.util, socket, sys, threading, time


def fmt_id(can_id, eff):
    return f"{can_id:08X}" if eff else f"{can_id:03X}"


def parse_id(txt):
    """'115' -> (0x115, False); '18DAF110' -> (0x18DAF110, True)."""
    v = int(txt, 16)
    eff = len(txt) > 3 or v > 0x7FF
    return v, eff


def parse_data(txt):
    txt = txt.replace(" ", "").replace(".", "").replace(":", "")
    if txt.upper() == "R":
        return None
    b = bytes.fromhex(txt) if txt else b""
    if len(b) > 8:
        raise ValueError("more than 8 data bytes")
    return b


def frame_text(can_id, eff, data):
    return f"{fmt_id(can_id, eff)}#" + ("R" if data is None else data.hex().upper())


class Sim:
    def __init__(self, a):
        self.a = a
        self.sock = None
        self.wlock = threading.Lock()
        self.cond = threading.Condition()
        self.seq = 0                       # frames seen (guest -> host)
        self.last = {}                     # id -> (seq, text)
        self.counts = {}
        self.injected = 0
        self.logf = open(a.log, "a", buffering=1) if a.log else None
        self.decoder = None
        if a.decoder:
            spec = importlib.util.spec_from_file_location("can_decoder", a.decoder)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            self.decoder = getattr(mod, "decode")

    def say(self, msg):
        if not self.a.quiet:
            t = time.time()
            print(f"{time.strftime('%H:%M:%S', time.localtime(t))}.{int(t * 1000) % 1000:03d} {msg}", flush=True)

    def decode(self, can_id, data):
        if not self.decoder or data is None:
            return ""
        try:
            d = self.decoder(can_id, data)
        except Exception as e:             # a broken decoder must not stop the log
            d = f"<decoder error: {e}>"
        return f"  {d}" if d else ""

    def on_frame(self, can_id, eff, data, injected=False):
        txt = frame_text(can_id, eff, data)
        now = time.time()
        if self.logf and (not injected or self.a.log_injected):
            self.logf.write(f"({now:.6f}) can0 {txt}\n")
        if injected:
            self.say(f"<- {txt:28s}{self.decode(can_id, data)}  # injected")
            return
        with self.cond:
            self.seq += 1
            self.last[can_id] = (self.seq, txt)
            self.counts[can_id] = self.counts.get(can_id, 0) + 1
            self.cond.notify_all()
        self.say(f"-> {txt:28s}{self.decode(can_id, data)}")

    def parse_line(self, ln):
        p = ln.split()
        if len(p) < 3 or p[0] != "T":
            if ln.strip():
                self.say(f"!! unparsed from guest: {ln.strip()!r}")
            return
        can_id, eff = parse_id(p[1])
        dlc = int(p[2])
        data = parse_data("".join(p[3:])) if len(p) > 3 else b""
        if data is not None:
            data = (data + bytes(8))[:dlc] if len(data) < dlc else data[:dlc]
        self.on_frame(can_id, eff, data)

    def inject(self, can_id, eff, data):
        dlc = 0 if data is None else len(data)
        body = "R" if data is None else data.hex().upper()
        line = f"R {fmt_id(can_id, eff)} {dlc}{' ' + body if body else ''}\n"
        with self.wlock:
            if not self.sock:
                raise ConnectionError("not connected to QEMU")
            self.sock.sendall(line.encode())
            self.injected += 1
        self.on_frame(can_id, eff, data, injected=True)

    def reader(self):
        buf = b""
        while True:
            try:
                d = self.sock.recv(4096)
            except OSError:
                d = b""
            if not d:
                self.say("!! connection closed")
                return
            buf += d
            while b"\n" in buf:
                ln, buf = buf.split(b"\n", 1)
                try:
                    self.parse_line(ln.decode("ascii", "replace"))
                except ValueError as e:
                    self.say(f"!! bad line {ln!r}: {e}")

    # ---------------------------------------------------------------- control port
    def command(self, ln):
        p = ln.split()
        if not p:
            return None
        op = p[0].lower()
        if op == "send":
            if len(p) < 2:
                return "error: send <id> <hex>"
            if "#" in p[1]:
                idt, dt = p[1].split("#", 1)
            else:
                idt, dt = p[1], "".join(p[2:])
            can_id, eff = parse_id(idt)
            try:
                self.inject(can_id, eff, parse_data(dt))
            except ConnectionError as e:
                return f"error: {e}"
            return "ok"
        if op == "wait":
            if len(p) < 2:
                return "error: wait <id>[,<id>] [timeout] [since]"
            ids = {int(x, 16) for x in p[1].split(",") if x}
            tmo = float(p[2]) if len(p) > 2 else 30.0
            end = time.monotonic() + tmo
            with self.cond:
                start = int(p[3]) if len(p) > 3 else self.seq
                while True:
                    hit = [v for k, v in self.last.items() if k in ids and v[0] > start]
                    if hit:
                        return min(hit)[1]
                    left = end - time.monotonic()
                    if left <= 0:
                        return "timeout"
                    self.cond.wait(left)
        if op == "last":
            if len(p) < 2:
                return "error: last <id>"
            with self.cond:
                v = self.last.get(int(p[1], 16))
            return v[1] if v else "none"
        if op == "count":
            with self.cond:
                return str(self.counts.get(int(p[1], 16), 0) if len(p) > 1 else self.seq)
        if op == "status":
            ids = " ".join(f"{k:03X}:{v}" for k, v in sorted(self.counts.items()))
            return (f"{'connected' if self.sock else 'disconnected'} port={self.a.port} "
                    f"rx={self.seq} injected={self.injected} ids={ids or '-'}")
        return "? send <id> <hex> | wait <id>[,<id>] [s] | last <id> | count [<id>] | status"

    def serve_client(self, c):
        try:
            for ln in c.makefile("r"):
                try:
                    r = self.command(ln)
                except (ValueError, IndexError) as e:
                    r = f"error: {e}"
                if r is not None:
                    c.sendall((r + "\n").encode())
        except OSError:
            pass
        finally:
            c.close()

    def control(self):
        srv = socket.socket()
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            srv.bind(("127.0.0.1", self.a.ctl_port))
        except OSError as e:
            self.say(f"!! control port 127.0.0.1:{self.a.ctl_port} unavailable ({e}); send/wait disabled")
            return
        srv.listen(8)
        self.say(f"control port 127.0.0.1:{self.a.ctl_port}")
        while True:
            c, _ = srv.accept()
            threading.Thread(target=self.serve_client, args=(c,), daemon=True).start()

    def main(self):
        threading.Thread(target=self.control, daemon=True).start()
        while True:
            try:
                s = socket.create_connection(("127.0.0.1", self.a.port))
            except OSError:
                time.sleep(1)
                continue
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.sock = s
            self.say(f"connected to QEMU can0 link at 127.0.0.1:{self.a.port}")
            self.reader()
            with self.wlock:
                self.sock = None
            time.sleep(1)


def ctl(cmd, port, timeout=None):
    """One control-port command against a running can_sim.py; returns its reply line."""
    t = timeout
    if t is None:
        p = cmd.split()
        t = (float(p[2]) if p and p[0] == "wait" and len(p) > 2 else 30.0) + 5
    with socket.create_connection(("127.0.0.1", port), timeout=t) as s:
        s.sendall((cmd.strip() + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            d = s.recv(4096)
            if not d:
                break
            buf += d
    return buf.decode(errors="replace").strip()


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=4566, help="QEMU can0 link (g80emu: 4566 + 100*(instance-1))")
    ap.add_argument("--ctl-port", type=int, default=0, help="control port (default --port + 1)")
    ap.add_argument("--log", help="append candump lines '(<epoch>) can0 <ID>#<HEX>' here")
    ap.add_argument("--log-injected", action="store_true", help="also write injected frames to --log")
    ap.add_argument("--decoder", help="python file with decode(can_id, data) -> str | None")
    ap.add_argument("--quiet", action="store_true", help="no stdout frame log")
    g = ap.add_argument_group("client one-shots (against a running simulator)")
    g.add_argument("--send", nargs="+", metavar="ID [HEX]", help="inject one frame: --send 5D7 0102 or 5D7#0102")
    g.add_argument("--expect", metavar="ID[,ID]", help="wait for the next frame with this ID; print it")
    g.add_argument("--last", metavar="ID", help="print the most recent frame with this ID")
    g.add_argument("--count", nargs="?", const="", metavar="ID", help="print frames seen so far (with that ID)")
    g.add_argument("--since", type=int, help="for --expect: a frame number from --count (default: now)")
    g.add_argument("--timeout", type=float, default=30.0, help="for --expect (s)")
    a = ap.parse_args()
    a.ctl_port = a.ctl_port or a.port + 1
    if a.send or a.expect or a.last or a.count is not None:
        try:
            if a.send:
                r = ctl("send " + " ".join(a.send), a.ctl_port)
                print(r)
                sys.exit(0 if r == "ok" else 1)
            if a.expect:
                r = ctl(f"wait {a.expect} {a.timeout}" + (f" {a.since}" if a.since is not None else ""), a.ctl_port)
                print(r)
                sys.exit(0 if "#" in r else 1)
            if a.count is not None:
                r = ctl(f"count {a.count}", a.ctl_port)
                print(r)
                sys.exit(0 if r.isdigit() else 1)
            r = ctl(f"last {a.last}", a.ctl_port)
            print(r)
            sys.exit(0 if "#" in r else 1)
        except OSError as e:
            print(f"error: control port 127.0.0.1:{a.ctl_port}: {e}", file=sys.stderr)
            sys.exit(2)
    try:
        Sim(a).main()
    except KeyboardInterrupt:
        sys.exit(0)
