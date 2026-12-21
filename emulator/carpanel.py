#!/usr/bin/env python3
"""carpanel.py: web control panel for the G80 head unit running in QEMU.

Open it next to the VNC window. It emulates only the car's physical controls:

  hard keys  -> QMP input-send-event, routed by QEMU to the USB keyboard. UISM grabs plain
                X keysyms for every MICOM key (table KEYS below, recovered from the
                static {keysym, front/rear, EVT_*} table in UIStateManagerDaemon).
  jog dial   -> QMP wheel events, routed to the USB tablet. The guest's
                /sbin/g80-jogd grabs the tablet and turns the wheel into the MICOM
                rotary-encoder device (/dev/input/micom/rotary_encoders) that UISM
                reads: wheel = CCP dial, + right button = RRC dial, + middle
                button = head-unit TUNE knob.
  touch      -> QMP absolute pointer events on the tablet (the screen mirror on the
                page). Clicks in the VNC window already act as touches.
  MICOM      -> micom_sim.py control port (raw frames, canned boot replies); its
                log file is streamed to the page.

Standard library only. Run with: emulator/g80emu web   (or python3 -I carpanel.py)
"""
import argparse, json, os, socket, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
# The emulator's SD slot and USB ports (g80emu sd/usb/fatimg). Before the repo split this was the lab's
# tools/manage_images.py, which also held the lab's catalog of card recipes; that catalog stays in the lab,
# so the panel's catalog, build and launcher-card views are empty here (inspect still lists a folder).
import media  # noqa: E402
NO_CATALOG = "no image catalog in g80-platform (the card recipes are lab tooling): give a folder or an .img"
SCREEN_W, SCREEN_H = 1280, 720

# id: (group, label, X keysym, QEMU qcode, UISM event). Order = panel order.
KEYS = [
    # CCP: centre-console controller (jog dial + buttons around it)
    ("ccp_up", "ccp", "▲", "KP_8", "kp_8", "EVT_KEY_CCP_JOG_DIAL_UP"),
    ("ccp_ur", "ccp", "◥", "KP_9", "kp_9", "EVT_KEY_CCP_JOG_DIAL_TOP_RIGHT"),
    ("ccp_right", "ccp", "▶", "KP_6", "kp_6", "EVT_KEY_CCP_JOG_DIAL_RIGHT"),
    ("ccp_dr", "ccp", "◢", "KP_3", "kp_3", "EVT_KEY_CCP_JOG_DIAL_DOWN_RIGHT"),
    ("ccp_down", "ccp", "▼", "KP_2", "kp_2", "EVT_KEY_CCP_JOG_DIAL_DOWN"),
    ("ccp_dl", "ccp", "◣", "KP_1", "kp_1", "EVT_KEY_CCP_JOG_DIAL_DOWN_LEFT"),
    ("ccp_left", "ccp", "◀", "KP_4", "kp_4", "EVT_KEY_CCP_JOG_DIAL_LEFT"),
    ("ccp_ul", "ccp", "◤", "KP_7", "kp_7", "EVT_KEY_CCP_JOG_DIAL_TOP_LEFT"),
    ("ccp_push", "ccp", "OK", "KP_0", "kp_0", "EVT_KEY_CCP_JOG_DIAL_CENTER"),
    ("ccp_back", "ccpbtn", "Back", "j", "j", "EVT_KEY_CCP_BACK"),
    ("ccp_home", "ccpbtn", "Home", "k", "k", "EVT_KEY_CCP_HOME"),
    ("ccp_menu", "ccpbtn", "Menu", "l", "l", "EVT_KEY_CCP_MENU"),
    ("ccp_map", "ccpbtn", "Map", "f", "f", "EVT_KEY_CCP_MAP_INFORM"),
    ("ccp_dest", "ccpbtn", "Dest", "g", "g", "EVT_KEY_CCP_DEST"),
    ("ccp_phone", "ccpbtn", "Phone", "h", "h", "EVT_KEY_CCP_PHONE"),
    ("ccp_media", "ccpbtn", "Media", "d", "d", "EVT_KEY_CCP_MEDIA"),
    ("ccp_radio", "ccpbtn", "Radio", "s", "s", "EVT_KEY_CCP_RADIO"),
    ("ccp_fm", "ccpbtn", "FM", "KP_Multiply", "kp_multiply", "EVT_KEY_CCP_FM"),
    ("ccp_radio_dmb", "ccpbtn", "Radio/DMB", "i", "i", "EVT_KEY_CCP_RADIO_DMB"),
    ("ccp_settings", "ccpbtn", "Setup", "Prior", "pgup", "EVT_KEY_CCP_SETTINGS"),
    ("ccp_bluelink", "ccpbtn", "Blue Link", "a", "a", "EVT_KEY_CCP_BLUELINK"),
    ("ccp_qibla", "ccpbtn", "Qibla", "Next", "pgdn", "EVT_KEY_CCP_QIBLA"),
    ("ccp_sensor", "ccpbtn", "Sensor", "Tab", "tab", "EVT_KEY_CCP_SENSOR"),
    # HU: buttons on the head-unit face
    ("hu_seek_prev", "hu", "Seek ◀◀", "w", "w", "EVT_KEY_HU_SEEK_PREV"),
    ("hu_seek_next", "hu", "Seek ▶▶", "q", "q", "EVT_KEY_HU_SEEK_NEXT"),
    ("hu_tune", "hu", "Tune push", "o", "o", "EVT_KEY_HU_TUNE_PRESSED"),
    ("hu_back", "hu", "Back", "BackSpace", "backspace", "EVT_KEY_HU_BACK"),
    ("hu_navi", "hu", "Navi", "e", "e", "EVT_KEY_HU_NAVI"),
    ("hu_radio", "hu", "Radio", "t", "t", "EVT_KEY_HU_RADIO"),
    ("hu_media", "hu", "Media", "bracketright", "bracket_right", "EVT_KEY_HU_MEDIA"),
    ("hu_phone", "hu", "Phone", "F11", "f11", "EVT_KEY_HU_PHONE"),
    ("hu_settings", "hu", "Setup", "backslash", "backslash", "EVT_KEY_HU_SETTINGS"),
    ("hu_display", "hu", "Display", "r", "r", "EVT_KEY_HU_DISPLAY"),
    ("hu_am_fm", "hu", "AM/FM", "bracketleft", "bracket_left", "EVT_KEY_HU_AM_FM"),
    ("hu_fm", "hu", "FM", "Pause", "pause", "EVT_KEY_HU_FM"),
    ("hu_am", "hu", "AM", "Insert", "insert", "EVT_KEY_HU_AM"),
    ("hu_xm", "hu", "XM", "F12", "f12", "EVT_KEY_HU_XM"),
    ("hu_dmb", "hu", "DMB", "y", "y", "EVT_KEY_HU_DMB"),
    ("hu_dab", "hu", "DAB", "u", "u", "EVT_KEY_HU_DAB"),
    ("hu_eject", "hu", "Eject", "p", "p", "EVT_KEY_HU_EJECT"),
    ("hu_qibla", "hu", "Qibla", "minus", "minus", "EVT_KEY_HU_QIBLA"),
    # SWRC: steering-wheel keys (volume is handled by the MICOM itself)
    ("swrc_mode", "swrc", "Mode", "F2", "f2", "EVT_KEY_SWRC_MODE"),
    ("swrc_mute", "swrc", "Mute", "F5", "f5", "EVT_KEY_SWRC_MUTE"),
    ("swrc_seek_prev", "swrc", "◀◀", "F7", "f7", "EVT_KEY_SWRC_SEEK_PREV"),
    ("swrc_seek_next", "swrc", "▶▶", "F6", "f6", "EVT_KEY_SWRC_SEEK_NEXT"),
    ("swrc_ptt", "swrc", "Voice", "F1", "f1", "EVT_KEY_SWRC_PTT"),
    ("swrc_call", "swrc", "Call", "F3", "f3", "EVT_KEY_SWRC_CALL_SEND"),
    ("swrc_end", "swrc", "End", "F4", "f4", "EVT_KEY_SWRC_CALL_END"),
    # RRC: rear-seat remote controller
    ("rrc_up", "rrc", "▲", "1", "1", "EVT_KEY_RRC_JOG_DIAL_UP"),
    ("rrc_ur", "rrc", "◥", "2", "2", "EVT_KEY_RRC_JOG_DIAL_TOP_RIGHT"),
    ("rrc_right", "rrc", "▶", "3", "3", "EVT_KEY_RRC_JOG_DIAL_RIGHT"),
    ("rrc_dr", "rrc", "◢", "4", "4", "EVT_KEY_RRC_JOG_DIAL_DOWN_RIGHT"),
    ("rrc_down", "rrc", "▼", "5", "5", "EVT_KEY_RRC_JOG_DIAL_DOWN"),
    ("rrc_dl", "rrc", "◣", "6", "6", "EVT_KEY_RRC_JOG_DIAL_DOWN_LEFT"),
    ("rrc_left", "rrc", "◀", "7", "7", "EVT_KEY_RRC_JOG_DIAL_LEFT"),
    ("rrc_ul", "rrc", "◤", "8", "8", "EVT_KEY_RRC_JOG_DIAL_TOP_LEFT"),
    ("rrc_push", "rrc", "OK", "9", "9", "EVT_KEY_RRC_JOG_DIAL_CENTER"),
    ("rrc_back", "rrcbtn", "Back", "comma", "comma", "EVT_KEY_RRC_BACK"),
    ("rrc_home", "rrcbtn", "Home", "period", "dot", "EVT_KEY_RRC_HOME"),
    ("rrc_menu", "rrcbtn", "Menu", "slash", "slash", "EVT_KEY_RRC_MENU"),
    ("rrc_power", "rrcbtn", "Power", "equal", "equal", "EVT_KEY_RRC_POWER"),
    ("rrc_power_l", "rrcbtn", "Power L", "x", "x", "EVT_KEY_RRC_POWER_L"),
    ("rrc_mode", "rrcbtn", "Mode", "z", "z", "EVT_KEY_RRC_MODE"),
    ("rrc_mute", "rrcbtn", "Mute", "m", "m", "EVT_KEY_RRC_MUTE"),
    ("rrc_seek_prev", "rrcbtn", "Seek ◀◀", "v", "v", "EVT_KEY_RRC_SEEK_PREV"),
    ("rrc_seek_next", "rrcbtn", "Seek ▶▶", "c", "c", "EVT_KEY_RRC_SEEK_NEXT"),
    ("rrc_ch_bk", "rrcbtn", "CH −", "Control_R", "ctrl_r", "EVT_KEY_RRC_CH_BK"),
    ("rrc_ch_fw", "rrcbtn", "CH +", "Delete", "delete", "EVT_KEY_RRC_CH_FW"),
    ("rrc_navi", "rrcbtn", "Navi", "n", "n", "EVT_KEY_RRC_NAVI"),
    ("rrc_media", "rrcbtn", "Media", "End", "end", "EVT_KEY_RRC_MEDIA"),
    ("rrc_radio", "rrcbtn", "Radio", "Down", "down", "EVT_KEY_RRC_RADIO"),
    ("rrc_radio_dmb", "rrcbtn", "Radio/DMB", "Left", "left", "EVT_KEY_RRC_RADIO_DMB"),
    ("rrc_fm", "rrcbtn", "FM", "Shift_L", "shift", "EVT_KEY_RRC_FM"),
    ("rrc_am", "rrcbtn", "AM", "Shift_R", "shift_r", "EVT_KEY_RRC_AM"),
    ("rrc_dab", "rrcbtn", "DAB", "Up", "up", "EVT_KEY_RRC_DAB"),
    ("rrc_dmb", "rrcbtn", "DMB", "Right", "right", "EVT_KEY_RRC_DMB"),
    ("rrc_disp", "rrcbtn", "Disp", "Alt_R", "alt_r", "EVT_KEY_RRC_DISP"),
    ("rrc_bluelink", "rrcbtn", "Blue Link", "b", "b", "EVT_KEY_RRC_BLUELINK"),
    ("rrc_qibla", "rrcbtn", "Qibla", "0", "0", "EVT_KEY_RRC_QIBLA"),
]
KEY_BY_ID = {k[0]: k for k in KEYS}


class QMP:
    """Minimal thread-safe QMP client that reconnects on demand."""

    def __init__(self, port):
        self.port, self.sock, self.buf, self.lock = port, None, b"", threading.Lock()

    def _connect(self):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=3)
        self.sock, self.buf = s, b""
        self._read()  # greeting
        self._cmd({"execute": "qmp_capabilities"})

    def _read(self):
        while b"\n" not in self.buf:
            d = self.sock.recv(65536)
            if not d:
                raise OSError("QMP closed")
            self.buf += d
        line, self.buf = self.buf.split(b"\n", 1)
        return json.loads(line)

    def _cmd(self, msg):
        self.sock.sendall(json.dumps(msg).encode() + b"\n")
        while True:
            r = self._read()
            if "return" in r:
                return r["return"]
            if "error" in r:
                raise RuntimeError(r["error"].get("desc", r["error"]))
            # asynchronous event: ignore

    def cmd(self, execute, **args):
        msg = {"execute": execute}
        if args:
            msg["arguments"] = args
        with self.lock:
            for attempt in (1, 2):
                try:
                    if not self.sock:
                        self._connect()
                    return self._cmd(msg)
                except (OSError, ValueError):
                    if self.sock:
                        self.sock.close()
                    self.sock = None
                    if attempt == 2:
                        raise

    def ok(self):
        try:
            self.cmd("query-status")
            return True
        except Exception:
            return False

    def events(self, device, events):
        # QEMU 9.0 aborts (qemu_console_lookup_by_device_name -> error_abort) when
        # input-send-event names a device, so by default we omit it and let QEMU
        # route to the active handler: the USB tablet / keyboard the guest polls.
        if device:
            return self.cmd("input-send-event", device=device, events=events)
        return self.cmd("input-send-event", events=events)


def key_ev(qcode, down):
    return {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}


def btn_ev(button, down):
    return {"type": "btn", "data": {"down": down, "button": button}}


def abs_ev(axis, value):
    return {"type": "abs", "data": {"axis": axis, "value": value}}


class Hub:
    """Fan-out of log lines to every connected SSE client."""

    def __init__(self):
        self.clients, self.lock, self.recent = [], threading.Lock(), []

    def publish(self, kind, text):
        item = json.dumps({"t": time.strftime("%H:%M:%S"), "kind": kind, "text": text})
        with self.lock:
            self.recent = (self.recent + [item])[-200:]
            for q in list(self.clients):
                q.append(item)

    def subscribe(self):
        q = []
        with self.lock:
            q.extend(self.recent)
            self.clients.append(q)
        return q

    def unsubscribe(self, q):
        with self.lock:
            if q in self.clients:
                self.clients.remove(q)


def tail_file(path, hub):
    """Follow micom_sim's log (survives the file appearing later or rotating)."""
    pos, skip_partial = None, False
    while True:
        try:
            size = os.path.getsize(path)
            if pos is None:  # start with the last ~4 KB of history
                pos = max(0, size - 4000)
                skip_partial = pos > 0
            elif size < pos:  # truncated / rotated
                pos = 0
            if size > pos:
                with open(path, "r", errors="replace") as f:
                    f.seek(pos)
                    if skip_partial:
                        f.readline()  # we started mid-line
                        skip_partial = False
                    chunk = f.read()
                    pos = f.tell()
                for ln in chunk.splitlines()[-100:]:
                    if ln.strip():
                        hub.publish("micom", ln)
        except OSError:
            pass
        time.sleep(0.3)


class Panel:
    def __init__(self, a):
        self.a = a
        self.a.mon = getattr(a, "mon", 4556)
        self.a.run_dir = getattr(a, "run_dir", media.DEFAULT_RUN_DIR)
        self.qmp = QMP(a.qmp)
        self.hub = Hub()
        self.shot_lock = threading.Lock()
        self.shot_path = os.path.join(tempfile.gettempdir(), f"g80panel-{os.getpid()}.png")
        # QEMU writes the screenshot. When QEMU runs as root (phone pass-through) and the panel
        # does not, a file QEMU creates is unreadable here; one that already exists keeps its owner.
        open(self.shot_path, "wb").close()
        os.chmod(self.shot_path, 0o644)
        self.touch_down = False
        # Touches are also told to whatever feeds the iBox screen (androidauto/tools/aa_session.py):
        # on the car that screen's touches go to the iBox over MOST, not to a head-unit app.
        self.aa_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM) if a.aa_port else None
        self.usb_keyboard_connected = True

    # -- media manager --------------------------------------------------------
    def media_status(self):
        return media.get_emulator_status(self.a.mon, self.a.qmp, run_dir=self.a.run_dir, qmp_client=self.qmp)

    def media_catalog(self):
        return []                            # NO_CATALOG

    def media_sd_insert(self, source):
        res = media.insert_sd(source, mon_port=self.a.mon, qmp_port=self.a.qmp, run_dir=self.a.run_dir)
        self.hub.publish("media", f"SD inserted: {res.get('label')}")
        return res

    def media_sd_eject(self):
        res = media.eject_sd(mon_port=self.a.mon, qmp_port=self.a.qmp)
        self.hub.publish("media", "SD card ejected")
        return res

    def media_usb_plug(self, source, port="console"):
        res = media.plug_usb(source, port=port, mon_port=self.a.mon, qmp_port=self.a.qmp, run_dir=self.a.run_dir)
        self.hub.publish("media", f"USB plugged ({port}): {res.get('label')}")
        return res

    def media_usb_unplug(self, port="console"):
        res = media.unplug_usb(port=port, mon_port=self.a.mon, qmp_port=self.a.qmp)
        self.hub.publish("media", f"USB unplugged ({port})")
        return res

    def media_build(self, recipe_id):
        raise ValueError(NO_CATALOG)

    def media_inspect(self, target):
        """The files of a card folder (read-only)."""
        if not target or not os.path.isdir(target):
            raise ValueError(f"not a folder: {target!r} ({NO_CATALOG})")
        files = []
        for root, _dirs, fnames in os.walk(target):
            for f in sorted(fnames):
                fp = os.path.join(root, f)
                sz = 0 if os.path.islink(fp) else os.path.getsize(fp)
                files.append({"path": os.path.relpath(fp, target), "size": sz,
                              "size_str": media.format_size(sz), "is_dir": False})
        size, count = media.get_dir_size_and_count(target)
        return {"info": {"id": os.path.basename(target.rstrip("/")), "name": os.path.basename(target.rstrip("/")),
                         "target_dir": target, "is_built": True, "badge": "Custom",
                         "size_str": media.format_size(size), "file_count": count},
                "files": files, "manifest_preview": None, "upgrade_script_preview": None}

    def media_launcher_cards(self, target):
        raise ValueError(NO_CATALOG)

    # -- actions -------------------------------------------------------------
    def key(self, kid, action):
        k = KEY_BY_ID[kid]
        if action == "tap":
            self.qmp.events(self.a.kbd, [key_ev(k[4], True)])
            time.sleep(0.08)
            self.qmp.events(self.a.kbd, [key_ev(k[4], False)])
        else:
            self.qmp.events(self.a.kbd, [key_ev(k[4], action == "down")])
        if action != "up":
            self.hub.publish("panel", f"{k[1].upper()} {k[2]}  ({k[3]} -> {k[5]}) {action}")

    def usb_keyboard_status(self):
        return {
            "connected": getattr(self, "usb_keyboard_connected", True),
            "port": "console (port 1-1, ehci.0)",
        }

    def usb_keyboard_set(self, connected):
        self.usb_keyboard_connected = bool(connected)
        qc = media.QEMUClient(self.a.mon, self.a.qmp)
        mon_out = ""
        try:
            if self.usb_keyboard_connected:
                qc.mon_cmd("device_del usbkbd0\ndevice_del stickhot0")
                time.sleep(0.05)
                mon_out = qc.mon_cmd("device_add usb-kbd,bus=ehci.0,port=1,id=usbkbd0")
            else:
                mon_out = qc.mon_cmd("device_del usbkbd0")
        except Exception as e:
            mon_out = f"QEMU notice: {e}"
        state_str = "connected to" if self.usb_keyboard_connected else "disconnected from"
        self.hub.publish("panel", f"USB keyboard {state_str} console port 1-1")
        return {
            "ok": True,
            "connected": self.usb_keyboard_connected,
            "monitor_output": mon_out
        }

    def usb_key(self, qcode, action="tap", label="", bound=False, keysym=""):
        if not getattr(self, "usb_keyboard_connected", True):
            raise ValueError("USB keyboard is disconnected from console USB port 1-1")
        if action == "tap":
            self.qmp.events(self.a.kbd, [key_ev(qcode, True)])
            time.sleep(0.08)
            self.qmp.events(self.a.kbd, [key_ev(qcode, False)])
        else:
            self.qmp.events(self.a.kbd, [key_ev(qcode, action == "down")])
        if action != "up":
            tag = "BOUND" if bound else "UNBOUND"
            self.hub.publish("panel", f"USB-KBD {label or qcode} ({qcode}/{keysym}) [{tag}] {action}")

    JOG_MODIFIER = {"ccp": None, "rrc": "right", "hu": "middle"}  # see g80-jogd
    JOG_NAME = {"ccp": "CCP jog", "rrc": "RRC jog", "hu": "HU tune knob"}

    def jog(self, dial, steps):
        if dial not in self.JOG_MODIFIER:
            raise ValueError("dial must be ccp, rrc or hu")
        steps = max(-20, min(20, int(steps)))
        if not steps:
            return
        btn = "wheel-down" if steps > 0 else "wheel-up"  # down = clockwise (g80-jogd)
        mod = self.JOG_MODIFIER[dial]
        if mod:
            self.qmp.events(self.a.tablet, [btn_ev(mod, True)])
        for _ in range(abs(steps)):
            self.qmp.events(self.a.tablet, [btn_ev(btn, True)])
            self.qmp.events(self.a.tablet, [btn_ev(btn, False)])
            time.sleep(0.02)
        if mod:
            self.qmp.events(self.a.tablet, [btn_ev(mod, False)])
        self.hub.publish("panel", f"{self.JOG_NAME[dial]} {steps:+d}")

    def touch(self, x, y, action):
        x = max(0, min(SCREEN_W - 1, float(x)))
        y = max(0, min(SCREEN_H - 1, float(y)))
        ev = [abs_ev("x", int(x * 0x7FFF / (SCREEN_W - 1))),
              abs_ev("y", int(y * 0x7FFF / (SCREEN_H - 1)))]
        if action == "down":
            ev.append(btn_ev("left", True))
            self.touch_down = True
        elif action == "up":
            ev.append(btn_ev("left", False))
            self.touch_down = False
        self.qmp.events(self.a.tablet, ev)
        if self.aa_sock:
            try:
                self.aa_sock.sendto(json.dumps({"x": x, "y": y, "action": action}).encode(),
                                    ("127.0.0.1", self.a.aa_port))
            except OSError:
                pass
        if action != "move":
            self.hub.publish("panel", f"touch {action} {int(x)},{int(y)}")

    def micom(self, line):
        line = line.strip()
        if not line or "\n" in line or line.split()[0] not in ("send", "reply"):
            raise ValueError("expected: send <cmd> [bytes] | reply <cmd> [bytes]")
        with socket.create_connection(("127.0.0.1", self.a.micom_ctl), timeout=2) as s:
            s.sendall(line.encode() + b"\n")
            s.shutdown(socket.SHUT_WR)
            s.settimeout(0.5)
            try:
                answer = s.recv(4096).decode(errors="replace").strip()
            except socket.timeout:
                answer = ""
        if answer:
            raise ValueError(answer)
        self.hub.publish("panel", f"MICOM: {line}")

    def screenshot(self):
        with self.shot_lock:
            self.qmp.cmd("screendump", filename=self.shot_path, format="png")
            with open(self.shot_path, "rb") as f:
                return f.read()

    def status(self):
        micom = False
        try:
            socket.create_connection(("127.0.0.1", self.a.micom_ctl), timeout=0.3).close()
            micom = True
        except OSError:
            pass
        qmp = self.qmp.ok()
        return {"qmp": qmp, "micom": micom, "qmp_port": self.a.qmp, "micom_ctl": self.a.micom_ctl,
                "vnc": "127.0.0.1:5907", "micom_log": self.a.micom_log,
                "usb_keyboard": self.usb_keyboard_status()}


def make_handler(panel):
    page = os.path.join(HERE, "web", "carpanel.html")

    class H(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            pass

        def send(self, code, body, ctype="application/json"):
            if isinstance(body, (dict, list)):
                body = json.dumps(body).encode()
            elif isinstance(body, str):
                body = body.encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            parsed_url = urlparse(self.path)
            path = parsed_url.path
            qs = parse_qs(parsed_url.query)
            try:
                if path in ("/", "/media"):
                    with open(page, "rb") as f:
                        self.send(200, f.read(), "text/html; charset=utf-8")
                elif path == "/api/keys":
                    self.send(200, [dict(zip(("id", "group", "label", "keysym", "qcode", "event"), k))
                                    for k in KEYS])
                elif path == "/api/status":
                    self.send(200, panel.status())
                elif path == "/api/usb_keyboard/status":
                    self.send(200, panel.usb_keyboard_status())
                elif path == "/api/screen.png":
                    self.send(200, panel.screenshot(), "image/png")
                elif path == "/api/media/status":
                    self.send(200, panel.media_status())
                elif path == "/api/media/catalog":
                    self.send(200, panel.media_catalog())
                elif path == "/api/media/inspect":
                    target = qs.get("target", [""])[0] or qs.get("name", [""])[0] or qs.get("id", [""])[0]
                    self.send(200, panel.media_inspect(target))
                elif path == "/api/launcher/cards":
                    target = qs.get("target", [""])[0] or qs.get("id", [""])[0]
                    self.send(200, panel.media_launcher_cards(target))
                elif path == "/api/events":
                    self.sse()
                else:
                    self.send(404, {"error": "not found"})
            except Exception as e:  # noqa: BLE001 - report every failure to the page
                self.send(502, {"error": str(e)})

        def do_POST(self):
            path = self.path.split("?", 1)[0]
            try:
                n = int(self.headers.get("Content-Length") or 0)
                body = json.loads(self.rfile.read(n) or b"{}")
                if path == "/api/key":
                    if body.get("id") not in KEY_BY_ID:
                        return self.send(400, {"error": "unknown key"})
                    panel.key(body["id"], body.get("action", "tap"))
                elif path == "/api/usb_keyboard/key":
                    qcode = body.get("qcode")
                    if not qcode:
                        return self.send(400, {"error": "missing qcode"})
                    panel.usb_key(qcode,
                                  action=body.get("action", "tap"),
                                  label=body.get("label", ""),
                                  bound=body.get("bound", False),
                                  keysym=body.get("keysym", ""))
                elif path == "/api/usb_keyboard/toggle":
                    state = body.get("connected")
                    res = panel.usb_keyboard_set(state if state is not None else not panel.usb_keyboard_connected)
                    return self.send(200, res)
                elif path == "/api/jog":
                    panel.jog(body.get("dial", "ccp"), body.get("steps", 1))
                elif path == "/api/touch":
                    panel.touch(body["x"], body["y"], body.get("action", "move"))
                elif path == "/api/micom":
                    panel.micom(body.get("line", ""))
                elif path == "/api/media/sd/insert":
                    src = body.get("source")
                    if not src:
                        return self.send(400, {"error": "missing source parameter"})
                    res = panel.media_sd_insert(src)
                    return self.send(200, res)
                elif path == "/api/media/sd/eject":
                    res = panel.media_sd_eject()
                    return self.send(200, res)
                elif path == "/api/media/usb/plug":
                    src = body.get("source")
                    if not src:
                        return self.send(400, {"error": "missing source parameter"})
                    res = panel.media_usb_plug(src, port=body.get("port", "console"))
                    return self.send(200, res)
                elif path == "/api/media/usb/unplug":
                    res = panel.media_usb_unplug(port=body.get("port", "console"))
                    return self.send(200, res)
                elif path == "/api/media/build":
                    rid = body.get("id") or body.get("recipe")
                    if not rid:
                        return self.send(400, {"error": "missing id parameter"})
                    res = panel.media_build(rid)
                    return self.send(200, res)
                else:
                    return self.send(404, {"error": "not found"})
                self.send(200, {"ok": True})
            except ValueError as e:
                self.send(400, {"error": str(e)})
            except Exception as e:  # noqa: BLE001
                self.send(502, {"error": str(e)})

        def sse(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            q = panel.hub.subscribe()
            try:
                last = time.time()
                while True:
                    if q:
                        items, q[:] = q[:], []
                        self.wfile.write("".join(f"data: {i}\n\n" for i in items).encode())
                        self.wfile.flush()
                        last = time.time()
                    elif time.time() - last > 15:
                        self.wfile.write(b": ping\n\n")
                        self.wfile.flush()
                        last = time.time()
                    time.sleep(0.1)
            except OSError:
                pass
            finally:
                panel.hub.unsubscribe(q)

    return H


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1", help="use 0.0.0.0 to reach it from a tablet/phone")
    ap.add_argument("--qmp", type=int, default=4563)
    ap.add_argument("--mon", type=int, default=4556, help="QEMU monitor port")
    ap.add_argument("--run-dir", default=media.DEFAULT_RUN_DIR, help="QEMU run directory")
    ap.add_argument("--micom-ctl", type=int, default=4561)
    ap.add_argument("--micom-log", default="")
    ap.add_argument("--aa-port", type=int, default=5277,
                    help="UDP port the Android Auto session listens on for touches (0 = off)")
    ap.add_argument("--kbd", default="", help="QEMU device id for key events (default: active handler;"
                    " naming a device crashes QEMU 9.0)")
    ap.add_argument("--tablet", default="", help="QEMU device id for pointer events (default: active handler)")
    a = ap.parse_args()
    panel = Panel(a)
    if a.micom_log:
        threading.Thread(target=tail_file, args=(a.micom_log, panel.hub), daemon=True).start()
    srv = ThreadingHTTPServer((a.bind, a.port), make_handler(panel))
    srv.daemon_threads = True
    st = panel.status()
    print(f"G80 car panel: http://{'127.0.0.1' if a.bind == '0.0.0.0' else a.bind}:{a.port}/")
    print(f"  QMP 127.0.0.1:{a.qmp} {'ok' if st['qmp'] else 'NOT reachable (start the VM with g80emu run)'}")
    print(f"  MICOM sim ctl 127.0.0.1:{a.micom_ctl} {'ok' if st['micom'] else 'not running (g80emu micom)'}")
    print("  VNC screen: 127.0.0.1:5907")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        try:
            os.unlink(panel.shot_path)
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
