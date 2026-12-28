#!/usr/bin/env python3
"""micom_sim.py: stand-in for the G80 DIS MICOM MCU (host side of /dev/micom).

The guest's /dev/micom is a raw UART (pci-serial -> ttyS4) whose host end is a
QEMU TCP server (default 127.0.0.1:4560). micommanager_userspace speaks:

    frame := cmd_hi cmd_lo len_hi len_lo payload[len]     (big-endian)

  * host -> MICOM requests that want an answer expect cmd|0x8000 back
  * (cmd & 0x0300) == 0x0300 with bit 15 set = unsolicited MICOM event
  * the guest reader emits only ONE frame per read(), so we pace our writes

Behaviour:
  * logs every frame both ways (stdout + --log file)
  * auto-replies cmd|0x8000 to every host->MICOM frame whose reply is known
    (REPLIES) or, with --reply-all, to every frame (zeros, --reply-len bytes)
  * --script FILE: lines "<delay_s> <cmd hex> [payload hex bytes...]" sent
    after connect (e.g. ACC on / display on events)
  * 0164 HW Peripheral Reset (LgeDBus_ResetHWPeripheral, the factory updater's reboot): with --mon-port,
    resets the VM after RESET_DELAY s (QEMU monitor system_reset), as the real MICOM resets the unit
  * CPU watchdog (--wdt, default 90 s): UISM's CPUWDTThreadSPI kicks the MICOM with 019a [64] every 5 s.
    When the kicks stop for --wdt s while the VM runs (UISM hung, e.g. its Qt4 D-Bus lock inversion,
    SHIMS M8), the sim resets the VM as the car's MICOM would; it logs "CPU watchdog expired" either way.
    Armed by the first kick, disarmed by 0201 (each boot asks it before UISM runs) and by a lost connection.
  * 0189 CAN-TP Send Msg (LgeDBus_CANTPSendMsg: cluster text, docs/41 §4, SHIMS M10): decoded into the
    log (TP ID, length, opcode, UTF-16LE text) and never answered, not even with --reply-all: micommanager
    forwards it with processDBusCallNoResponse (dtc.cpp:53-59), the real MICOM sends nothing back
  * control port (default 127.0.0.1:4561): send text lines
        send 8395 01 02        inject a frame
        reply 01b0 03 00       set the canned reply payload for request 01b0
        sound 0c 09 0e         the first bytes of the sound settings (0210), as if set earlier
    e.g.  echo "send 8395 01" | nc -w1 127.0.0.1 4561

Standard library only. Run with: python3 -I emulator/micom_sim.py
"""
import argparse, socket, sys, threading, time

RESET_CMD = 0x0164
WDT_KICK = 0x019a           # UISM CPUWDTThreadSPI, payload 64, every 5 s (docs/11 §2.4)
BOOT_ASK = 0x0201           # Ask Sys Boot Type: first thing a booting unit asks; disarms the watchdog
CANTP_SEND = 0x0189         # CAN-TP Send Msg: cluster text, forwarded with no response expected (docs/41 §4)
NO_REPLY = {CANTP_SEND}     # requests the real MICOM never answers: --reply-all must not invent a reply
# TP IDs whose buffer carries a code byte before the text: 0x48F/0x485 (docs/41 §4) and 0x49B, seen in the
# emulator 2026-12-06 with codes F0/F1/F4 (docs/39's Cross Name 0xF0 / Dest Info 0xF4; docs/41 §8)
CANTP_OPCODE_IDS = {0x48F, 0x485, 0x49B}
RESET_DELAY = 1.0           # s between the reset request and the VM reset (the unit's own sync is done by then)

# Names from micommanager_userspace src/micom_manager_table.cpp plus wire probing
# (calling D-Bus methods and watching the stream). Low 15 bits; requests are 0x0xxx,
# responses/events have bit 15 set.
NAMES = {
    0x0110: "Audio Main CH", 0x0111: "Audio Sub CH", 0x0112: "Audio Mixing CH",
    0x0113: "Audio Volume", 0x0114: "Audio Setup", 0x0115: "Audio Beep",
    0x0116: "Audio Mute", 0x0117: "Audio DTMF", 0x0119: "Audio Last Memory",
    0x0120: "Radio Freq", 0x0121: "Radio Preset Recall", 0x0122: "Radio Preset Store",
    0x0123: "Radio Search", 0x0124: "DAB-Following Req", 0x0125: "Radio Ext Diag",
    0x0126: "Radio Preset RestoreAll", 0x0127: "Radio Reorder Preset",
    0x0131: "RDS Option Set", 0x0132: "RDS Info Cancel", 0x0133: "RDS Info Check",
    0x0134: "RDS Search Mode Set", 0x0140: "TMC Manual Freq", 0x0141: "TMC Country/Decode",
    0x0150: "HDR Tune", 0x0151: "HDR iTune Tag", 0x0152: "HDR CA Data",
    0x0153: "HD Module Time", 0x0154: "HDR ReAcquire",
    0x0160: "HW Power Key Control",
    # LgeDBus_ResetHWPeripheral([0,0]) on /System (probed 2026-12-01): the reset the factory updater
    # (DHAVN_Upgrade Reboot::dbusReset) and MOSTManager's reset timer ask for. The real MICOM resets the unit.
    0x0164: "HW Peripheral Reset",
    # LgeDBus_CANTPSendMsg(ay) on /Dtc (dtc.cpp:53-59): the ay bytes are the wire payload, byte for byte
    # (msg_processor.cpp:107-120); cluster/HUD text from the media apps, phone, radio and AppNavi (docs/41 §4)
    0x0189: "CAN-TP Send Msg",
    # UISM's CPUWDTThreadSPI, payload 64, every 5 s: the CPU watchdog kick (SHIMS M8; inferred, docs/11 §2.4)
    0x019a: "CPU WDT Kick",
    # 0x02xx "Ask" requests below were mapped by calling each LgeDBus_Ask* method
    # with dbus-send and watching the wire (docs/11 §2.4).
    0x0201: "Ask Sys Boot Type", 0x0202: "Ask Sys Last Status", 0x0203: "Ask Sys Version",
    0x0204: "Ask Sys Option", 0x0205: "Ask HDRadio Version", 0x0206: "Ask AMP Version",
    0x0290: "Ask LCD Setup Info", 0x0291: "Ask RTC Info", 0x0293: "Ask Language Info",
    0x029f: "Ask BT MAC Addr",
    0x0210: "Ask Sound Setup", 0x0211: "Ask Volume", 0x0212: "Ask Audio Last Mem",
    0x0220: "Ask Broadcast Info", 0x0221: "Ask Preset", 0x0222: "Ask Radio Preset Info",
    0x0223: "Ask Radio Each Preset", 0x0230: "Ask RDS Option",
    0x0250: "Ask HDR OnOff", 0x0251: "Ask HDR Status",
    0x0310: "Volume Step Evt", 0x0314: "Sound Setup Evt", 0x0320: "Radio BSM Evt",
    0x0321: "Radio Search End Evt", 0x0323: "Radio Freq Evt", 0x0340: "TMC Info Evt",
    0x0610: "Diag Info Req", 0x0615: "ANT Mode", 0x0620: "Alignment", 0x0621: "Alignment Req",
    0x0950: "HDM Version", 0x0951: "HDM Update Ready", 0x0952: "HDM Update Reset",
    0x0954: "HDM Update Status",
}

# Canned reply payloads for requests (key = request cmd). Refine as we learn.
# Response sizes from g_CmdTable where known.
REPLIES = {
    0x0111: b"\x00", 0x0212: bytes(8),
    0x0221: b"\x00", 0x0230: b"\x00", 0x0250: b"\x00", 0x0615: b"\x00",
    0x0621: bytes(0x17), 0x0950: bytes(0x24), 0x0951: b"\x00", 0x0952: b"\x00",
    0x0954: b"\x00", 0x0223: bytes(0x91),
    # Ask Sys Boot Type (decoded from UISM DHAVN_PowerManager::UISHHandleAskSysBootType):
    #   b0 boot type (7 is special-cased; 0 = normal)
    #   b1 power status: 0 Normal Off, 1 Normal On, 0x10 Logic Off, 0x11 Logic On
    #   All-zero = "Normal Power Off" -> UISM shows AppStandBy (black screen).
    0x0201: bytes([0x00, 0x01, 0x00, 0x00]),
    # Ask Sys Last Status (UISHHandleAskSysLastStatus):
    #   b0 stored, meaning unknown
    #   b1 0x02 IGN, 0x04 rear monitor L, 0x08 RSE lock, 0x10 rear monitor R,
    #      0x20 front screen backlight on
    #   b2 0x01 ACC, 0x02 ALT, 0x08 parking mode, 0x20 (unknown, tested first)
    0x0202: bytes([0x00, 0x22, 0x03]),
    # Ask Sys Option = the unit's variant coding. UISM treats ANY reply as valid
    # and overwrites /app/data/uish/uish.db with it.
    # Byte 0 = vehicle variant (evv: 0 generic DH, 17 = owner's 2017 G80 DIS 9.2";
    # discovered during Human Excursion 1, 2026-11-16).
    # Byte 1 = country variant (ECountryVariant: 0 Korea, 1 North America,
    # 2 China, 3 General, 4 Middle East, 5 Europe, 6 Canada, 7 Russia, 0xA0
    # Australia); apps are then launched with -cv:<n> and that region's default
    # language (-l:7 en_US for NA). See docs/11 §9.
    # Byte 5 = bit 0x02 enables Blue Link / Telematics on Home carousel & CCP hardkey.
    0x0204: bytes([17, 0x01, 0, 0, 0, 0x02, 0, 0, 0]),
}

COUNTRIES = {"kor": 0, "usa": 1, "chn": 2, "gen": 3, "mes": 4, "eur": 5, "can": 6, "rus": 7, "aus": 0xA0}


def name(cmd):
    n = NAMES.get(cmd & 0x7FFF)
    kind = "rsp/evt" if cmd & 0x8000 else "req"
    return f"{n or '?'} [{kind}]"


def hexs(b):
    return " ".join(f"{x:02x}" for x in b)


def decode_cantp(p):
    """0189 payload (docs/41 §4): [0..1] TP ID (big-endian), [2] byte length, [3] opcode only for the
    CANTP_OPCODE_IDS, then UTF-16LE text (QString::utf16(), at most 0x40 bytes). That is the media apps'
    variant; for other layouts the raw bytes are in the log line above and the rest is shown as hex."""
    if len(p) < 3:
        return "CAN-TP: short payload"
    tp, ln = (p[0] << 8) | p[1], p[2]
    out = f"CAN-TP tp=0x{tp:03X} len={ln}"
    body = p[3:]
    if tp in CANTP_OPCODE_IDS and body:
        out += f" opcode=0x{body[0]:02X}"
        body = body[1:]
    if not any(body):
        return out + " text=(clear)"
    if len(body) % 2 == 0:
        txt = body.decode("utf-16-le", "replace").rstrip("\x00")
        if txt.isprintable():
            return out + f' text="{txt}"'
    return out + f" rest={hexs(body)}"


class Sim:
    def __init__(self, a):
        self.a = a
        self.sock = None
        self.lock = threading.Lock()
        self.logf = open(a.log, "a", buffering=1) if a.log else None
        self.seen = {}
        self.sources = []       # main sources asked for (0110), newest first: the answer to 0212
        # the sound settings, kept as the real one keeps them (docs/63): 0114 <number> <value> changes a byte of the answer to 0210. Bass, mid,
        # treble, balance, fader 0..20 with 10 in the middle, Variable EQ 0x40, speed volume, surround, beep, volume ratio 2, ...
        self.sound = bytearray([10] * 5 + [0x40, 1, 1, 1, 2, 0, 0, 0, 0, 0, 0])
        self.volumes = bytearray([10] * 52)     # 0211: one for each source; 47 is the Jukebox's
        self.wdt_last = None    # time.monotonic() of the last kick; None = disarmed

    def log(self, msg):
        line = f"{time.strftime('%H:%M:%S')}.{int(time.time() * 1000) % 1000:03d} {msg}"
        print(line, flush=True)
        if self.logf:
            self.logf.write(line + "\n")

    def send(self, cmd, payload=b""):
        frame = bytes([cmd >> 8, cmd & 0xFF, len(payload) >> 8, len(payload) & 0xFF]) + payload
        with self.lock:
            if not self.sock:
                self.log(f"!! not connected, dropped {cmd:04x}")
                return
            self.sock.sendall(frame)
            # one frame per guest read(): give the reader time to consume it
            time.sleep(self.a.pace)
        self.log(f"<- {cmd:04x} {name(cmd):34s} len={len(payload):<3d} {hexs(payload)}")

    def on_frame(self, cmd, payload):
        self.seen[cmd] = self.seen.get(cmd, 0) + 1
        new = " NEW" if self.seen[cmd] == 1 else ""
        self.log(f"-> {cmd:04x} {name(cmd):34s} len={len(payload):<3d} {hexs(payload)}{new}")
        if cmd & 0x8000:
            return
        if cmd == CANTP_SEND:
            self.log(f"   {decode_cantp(payload)}")
        if cmd == WDT_KICK:
            if self.wdt_last is None:
                self.log("   CPU watchdog armed (first 019a kick)")
            self.wdt_last = time.monotonic()
        elif cmd == BOOT_ASK:
            self.wdt_last = None
        if cmd == RESET_CMD and self.a.mon_port:
            threading.Thread(target=self.reset_vm, daemon=True).start()
        if cmd == 0x0110 and payload:
            self.sources = [payload[0]] + [s for s in self.sources if s != payload[0]][:7]
        if cmd == 0x0114 and len(payload) == 2 and payload[0] < 12:
            self.sound[payload[0]] = payload[1]
        rep = REPLIES.get(cmd)
        if rep is None and cmd in (0x0210, 0x0211):
            rep = bytes(self.sound if cmd == 0x0210 else self.volumes)
        if cmd == 0x0212 and self.sources and not any(rep):
            rep = bytes(self.sources).ljust(8, b"\x00")
        if rep is None and self.a.reply_all and cmd not in NO_REPLY:
            rep = bytes(self.a.reply_len)
        if rep is not None:
            threading.Thread(target=self.send, args=(cmd | 0x8000, rep), daemon=True).start()

    def monitor(self, cmd):
        """One QEMU human-monitor command; returns its output ('' on any error)."""
        try:
            with socket.create_connection(("127.0.0.1", self.a.mon_port), timeout=3) as s:
                s.settimeout(3)
                buf = b""
                while b"(qemu)" not in buf:
                    d = s.recv(4096)
                    if not d:
                        break
                    buf += d
                s.sendall(cmd.encode() + b"\n")
                buf = b""
                try:
                    while buf.count(b"(qemu)") < 1:
                        d = s.recv(4096)
                        if not d:
                            break
                        buf += d
                except socket.timeout:
                    pass
                return buf.decode(errors="replace")
        except OSError as e:
            self.log(f"!! monitor {cmd}: {e}")
            return ""

    def reset_vm(self, why="HW Peripheral Reset"):
        """The MICOM's answer to HW Peripheral Reset: reset the whole unit (QEMU monitor system_reset)."""
        time.sleep(RESET_DELAY)
        self.wdt_last = None
        if self.monitor("system_reset"):
            self.log(f"   {why}: VM reset (monitor 127.0.0.1:{self.a.mon_port} system_reset)")
        else:
            self.log(f"!! {why}: VM reset failed (monitor 127.0.0.1:{self.a.mon_port})")

    def watchdog(self):
        """The MICOM's CPU watchdog: no 019a kick for --wdt s while the VM runs -> reset, like the car.
        time.monotonic() does not advance while the Mac sleeps; a paused VM (savevm, stop) re-arms it."""
        while True:
            time.sleep(5)
            last = self.wdt_last
            if last is None or time.monotonic() - last < self.a.wdt:
                continue
            if "running" not in self.monitor("info status"):
                self.wdt_last = time.monotonic()      # paused/stopped VM: not UISM's fault
                continue
            gap = int(time.monotonic() - last)
            act = self.a.wdt_action == "reset" and self.a.mon_port
            self.log(f"!! CPU watchdog expired: no 019a kick for {gap} s (UISM hung?) -> "
                     + ("VM reset, as the car's MICOM would" if act else "logged only (--wdt-action log)"))
            self.wdt_last = None
            if act:
                self.reset_vm("CPU watchdog")

    def reader(self):
        buf = b""
        while True:
            try:
                d = self.sock.recv(4096)
            except OSError:
                d = b""
            if not d:
                self.log("!! connection closed")
                return
            buf += d
            while len(buf) >= 4:
                n = (buf[2] << 8) | buf[3]
                if len(buf) < 4 + n:
                    break
                cmd = (buf[0] << 8) | buf[1]
                self.on_frame(cmd, buf[4:4 + n])
                buf = buf[4 + n:]

    def run_script(self, path):
        for ln in open(path):
            ln = ln.split("#")[0].split()
            if not ln:
                continue
            time.sleep(float(ln[0]))
            self.send(int(ln[1], 16), bytes(int(x, 16) for x in ln[2:]))

    def control(self):
        srv = socket.socket()
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            srv.bind(("127.0.0.1", self.a.ctl_port))
        except OSError as e:
            # Keep simulating /dev/micom, but say so: a silent failure here used to send
            # another instance's injected frames to the wrong VM.
            self.log(f"!! control port 127.0.0.1:{self.a.ctl_port} unavailable ({e}); send/reply disabled")
            return
        srv.listen(4)
        self.log(f"control port 127.0.0.1:{self.a.ctl_port}")
        while True:
            c, _ = srv.accept()
            for ln in c.makefile("r"):
                p = ln.split()
                try:
                    if p and p[0] == "send":
                        self.send(int(p[1], 16), bytes(int(x, 16) for x in p[2:]))
                    elif p and p[0] == "reply":
                        REPLIES[int(p[1], 16)] = bytes(int(x, 16) for x in p[2:])
                        self.log(f"   reply for {p[1]} set to {hexs(REPLIES[int(p[1], 16)])}")
                    elif p and p[0] == "sound":
                        b = bytes(int(x, 16) for x in p[1:17])
                        self.sound[:len(b)] = b
                        self.log(f"   sound settings set to {hexs(self.sound)}")
                    elif p:
                        c.sendall(b"? send <cmd> [bytes] | reply <cmd> [bytes] | sound <bytes>\n")
                except (ValueError, IndexError) as e:
                    c.sendall(f"error: {e}\n".encode())
            c.close()

    def main(self):
        threading.Thread(target=self.control, daemon=True).start()
        if self.a.wdt > 0:
            threading.Thread(target=self.watchdog, daemon=True).start()
        while True:
            try:
                s = socket.create_connection(("127.0.0.1", self.a.port))
            except OSError:
                time.sleep(1)
                continue
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self.sock = s
            self.log(f"connected to QEMU /dev/micom at 127.0.0.1:{self.a.port}")
            if self.a.script:
                threading.Thread(target=self.run_script, args=(self.a.script,), daemon=True).start()
            self.reader()
            self.sock = None
            self.wdt_last = None
            time.sleep(1)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=4560)
    ap.add_argument("--ctl-port", type=int, default=4561)
    ap.add_argument("--script")
    ap.add_argument("--log")
    ap.add_argument("--mon-port", type=int, default=0,
                    help="QEMU monitor port: 0164 HW Peripheral Reset resets the VM (0 = only log it)")
    ap.add_argument("--wdt", type=float, default=90,
                    help="CPU watchdog: s without a 019a kick before it fires (0 = off; car's value unknown)")
    ap.add_argument("--wdt-action", choices=("reset", "log"), default="reset",
                    help="reset the VM (needs --mon-port) or only log it")
    ap.add_argument("--reply-all", action="store_true", help="answer every request, zeros if unknown")
    ap.add_argument("--reply-len", type=int, default=16)
    ap.add_argument("--pace", type=float, default=0.03, help="seconds between frames we send")
    ap.add_argument("--sysopt", metavar="HEX",
                    help="whole Ask Sys Option (0204) reply as hex, 9 bytes; overrides --country and --model")
    ap.add_argument("--country", choices=sorted(COUNTRIES), default="usa",
                    help="variant reported in Ask Sys Option (0204); read at boot")
    ap.add_argument("--model", type=int, default=17,
                    help="vehicle variant reported in Ask Sys Option (0204 byte 0; default 17 = 2017 G80)")
    args = ap.parse_args()
    REPLIES[0x0204] = bytes([args.model, COUNTRIES[args.country]]) + REPLIES[0x0204][2:]
    if args.sysopt:
        REPLIES[0x0204] = bytes.fromhex(args.sysopt)
    try:
        Sim(args).main()
    except KeyboardInterrupt:
        sys.exit(0)
