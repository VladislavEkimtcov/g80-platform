# -*- coding: utf-8 -*-
"""Excursion 15: the car's hard keys and jog during a CarPlay session (exit, takeover, media).
Head unit, Python 2.6 (also Python 3 for the host tests). Independent of X and of the receiver.
Spec: docs/31 section 5.2.

    x15_keys.py probe <out-file>                                  list the input devices
    x15_keys.py wait  <seconds> <result-file> [buttons|encoders|any]   first key / rotation / touch
    x15_keys.py run   <tmpdir> <seconds> [--no-grab]              the session watcher

Devices (rootfs/lib/udev/rules.d/10-micom.rules): /dev/input/micom/buttons (016e:0002, EV_KEY),
/dev/input/micom/rotary_encoders (016e:0003, EV_REL; code 0 HU tune, 1 CCP jog, 2 RRC),
/dev/input/micom/touchscreen (016e:0001). Without the links the 016e ids are looked up in sysfs.

The watcher ("run") holds EVIOCGRAB on buttons and encoders while the session runs (takeover:
the keys no longer reach Xorg and so UISM), with key-up discipline (never grab or release while a
key is down, so neither side sees half a key press). Exit-class keys write <tmpdir>/exit_request
(key:<name>); media keys go to the receiver as "K <next|prev|playpause> <1|0>" on UDP
127.0.0.1:$X15_KEYS_PORT; jog rotation as "J <detents>". THE KEY CODES ARE NOT MEASURED (docs/31
section 2.2): until a learned keymap says otherwise (strict 1), every unknown key exits.
Environment: X15_KEYS_GRAB (0 = listen only), X15_JOG (none|swipe), X15_KEYS_PORT, X15_OUT
(report folder for key_events.txt and keys_log.txt; default <tmpdir>). The event log is
key_events.txt, not keys.txt as docs/31 says: keys.txt in the report is the receiver's session-key log.

Jog-spin fallback (owner request 2026-11-26, from games/durak/durak.py DialReader, which is the only
car-proven hard input: CCP jog rotation = EV_REL code 1 on rotary_encoders): (1) find_device() also
finds a device by its evdev NAME (Durak's EVIOCGNAME scan) when the udev link and the sysfs ids
fail; (2) X15_JOG_EXIT_ON=1 arms "spin the jog fast to leave": X15_JOG_EXIT_DETENTS (default 10) detents
the same way within X15_JOG_EXIT_SECS (default 3) request the exit (key:jog-spin). The launcher arms it
whenever the key learning was not confirmed (safe mode), so the exit never depends on the guessed key codes.

Persistence (normal use, X15_PERSIST=1, docs/33): keys only MINIMIZE (BACK/HOME/MENU, app keys, unknown
codes, jog spin) - never an exit; the red EXIT button on the strip is the only real exit. X15_KEYS_PASS
listen (default) = the buttons device is never grabbed (steering wheel, app keys, volume/mode reach the
car as without CarPlay); only the encoders are grabbed, and only while the picture shows (status
state=video) and the session is not minimized (<tmpdir>/ui_mode). grab = the old full takeover.
"""
import errno
import fcntl
import os
import select
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
for _p in (HERE, os.path.join(HERE, '..', 'excursion2')):
    if os.path.isdir(_p) and _p not in sys.path:
        sys.path.insert(0, _p)
import x15_common as common  # noqa: E402
import iap2auth as A  # noqa: E402

EVFMT = 'llHHi'
EVSZ = struct.calcsize(EVFMT)          # 16 on the 32-bit head unit, 24 on a 64-bit host
EV_SYN, EV_KEY, EV_REL, EV_ABS = 0, 1, 2, 3
EVIOCGRAB = 0x40044590
KEY_BYTES = 96                         # (KEY_MAX 0x2ff + 1) / 8


def EVIOCGNAME(n):
    return 0x80004506 | (n << 16)


def EVIOCGKEY(n):
    return 0x80004518 | (n << 16)


ROLES = {'buttons': ('micom/buttons', '0002'), 'encoders': ('micom/rotary_encoders', '0003'),
         'touch': ('micom/touchscreen', '0001')}
VENDOR = '016e'

# The INFERRED evdev codes [I] (docs/31 section 2.2): the X keysyms of emulator/carpanel.py KEYS
# read back through the stock evdev table; checked against the firmware's own
# rootfs/usr/include/linux/input.h (KEY_J 36, KEY_K 37, KEY_L 38, KEY_BACKSPACE 14, KEY_COMMA 51,
# KEY_DOT 52, KEY_SLASH 53, KEY_Q 16, KEY_W 17, KEY_F6 64, KEY_F7 65, KEY_C 46, KEY_V 47,
# KEY_KP0 82, KEY_KP1..9 = 79 80 81 75 76 77 71 72 73).
DEFAULT_KEYMAP = {
    'ccp_back': 36, 'ccp_home': 37, 'ccp_menu': 38, 'hu_back': 14,
    'rrc_back': 51, 'rrc_home': 52, 'rrc_menu': 53,
    'hu_seek_next': 16, 'hu_seek_prev': 17, 'swrc_seek_next': 64, 'swrc_seek_prev': 65,
    'rrc_seek_next': 46, 'rrc_seek_prev': 47,
    'ccp_push': 82,
    'ccp_dl': 79, 'ccp_down': 80, 'ccp_dr': 81, 'ccp_left': 75, 'ccp_kp5': 76, 'ccp_right': 77,
    'ccp_ul': 71, 'ccp_up': 72, 'ccp_ur': 73,
}
EXIT_NAMES = ('ccp_back', 'ccp_home', 'ccp_menu', 'hu_back', 'rrc_back', 'rrc_home', 'rrc_menu')
MEDIA_NAMES = {'hu_seek_next': 'next', 'hu_seek_prev': 'prev', 'swrc_seek_next': 'next',
               'swrc_seek_prev': 'prev', 'rrc_seek_next': 'next', 'rrc_seek_prev': 'prev'}
SWALLOW_NAMES = ('ccp_push', 'ccp_dl', 'ccp_down', 'ccp_dr', 'ccp_left', 'ccp_kp5', 'ccp_right',
                 'ccp_ul', 'ccp_up', 'ccp_ur')
_REVERSE = dict([(v, k) for k, v in DEFAULT_KEYMAP.items()])

# Persistence classes (docs/33_carplay_key_handling.md). Same INFERRED evdev codes [I] as above:
# the X keysyms of emulator/carpanel.py KEYS read back through the stock evdev table (only 36, 37, 16,
# 17 and 82 are measured on the car, 2026-11-26; the keysym->code rule held for all five).
# APP keys open a car app (MAP, MEDIA, PHONE, SETUP, Blue Link, ...): they MINIMIZE CarPlay so the
# app they start is visible. SYSTEM keys adjust the car (steering wheel mode/mute/call/PTT, tune push,
# eject, rear-seat power): they never minimize. An unknown code counts as an app key (a key whose
# code we do not know most likely opens something: better to show it than to hide it behind the picture).
APP_KEYMAP = {
    'ccp_map': 33, 'ccp_dest': 34, 'ccp_phone': 35, 'ccp_media': 32, 'ccp_radio': 31, 'ccp_fm': 55,
    'ccp_radio_dmb': 23, 'ccp_settings': 104, 'ccp_bluelink': 30, 'ccp_qibla': 109, 'ccp_sensor': 15,
    'hu_navi': 18, 'hu_radio': 20, 'hu_media': 27, 'hu_phone': 87, 'hu_settings': 43, 'hu_display': 19,
    'hu_am_fm': 26, 'hu_fm': 119, 'hu_am': 110, 'hu_xm': 88, 'hu_dmb': 21, 'hu_dab': 22, 'hu_qibla': 12,
    'rrc_navi': 49, 'rrc_media': 107, 'rrc_radio': 108, 'rrc_radio_dmb': 105,
}
SYSTEM_KEYMAP = {
    'swrc_ptt': 59, 'swrc_mode': 60, 'swrc_call': 61, 'swrc_end': 62, 'swrc_mute': 63,
    'hu_tune': 24, 'hu_eject': 25, 'rrc_power': 13, 'rrc_power_l': 45, 'rrc_mode': 44, 'rrc_mute': 50,
    'rrc_ch_bk': 97, 'rrc_ch_fw': 111,
}
for _k, _v in list(APP_KEYMAP.items()) + list(SYSTEM_KEYMAP.items()):
    _REVERSE.setdefault(_v, _k)


def code_name(code):
    return _REVERSE.get(code, 'code%d' % code)


def _read(p):
    try:
        f = open(p)
        try:
            return f.read().strip()
        finally:
            f.close()
    except (IOError, OSError):
        return ''


# evdev name keywords per role, the Durak DialReader way (it matched "rotary" in EVIOCGNAME). The
# touchscreen's name is known (docs/30 section 1.1: "LGE IVI MICOM Touchscreen"); the others are guesses.
NAME_WORDS = {'encoders': ('rotary', 'encoder', 'dial', 'jog'), 'touch': ('touchscreen',),
              'buttons': ('button', 'hard key', 'keys')}


def ioctl_name(path):
    """The evdev name of a device node (EVIOCGNAME), '' when it cannot be read."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
    except OSError:
        return ''
    try:
        raw = fcntl.ioctl(fd, EVIOCGNAME(256), b'\x00' * 256)
        if not isinstance(raw, str):
            raw = raw.decode('latin-1')
        return raw.split('\x00', 1)[0]
    except Exception:
        return ''
    finally:
        try:
            os.close(fd)
        except OSError:
            pass


def name_matches(role, name):
    n = (name or '').lower()
    if role == 'buttons' and ('rotary' in n or 'encoder' in n or 'touch' in n):
        return False
    return any([w in n for w in NAME_WORDS.get(role, ())])


def find_device(role, dev_root='/dev/input', sys_root='/sys/class/input', name_of=None):
    """Tier 1: the udev link; tier 2: the 016e ids in sysfs; tier 3 (Durak's fallback): every
    /dev/input/event* whose evdev name looks like the role. name_of(path) -> name is injectable for tests."""
    link, product = ROLES[role]
    p = os.path.join(dev_root, link)
    if os.path.exists(p):
        return p
    try:
        names = sorted(os.listdir(sys_root))
    except OSError:
        names = []
    for n in names:
        if not n.startswith('event'):
            continue
        idd = os.path.join(sys_root, n, 'device', 'id')
        if _read(os.path.join(idd, 'vendor')).lower() == VENDOR and _read(os.path.join(idd, 'product')).lower() == product:
            dev = os.path.join(dev_root, n)
            if os.path.exists(dev):
                return dev
    try:
        nodes = sorted([n for n in os.listdir(dev_root) if n.startswith('event')], key=lambda n: (len(n), n))
    except OSError:
        return None
    for n in nodes:
        dev = os.path.join(dev_root, n)
        if name_matches(role, (name_of or ioctl_name)(dev)):
            return dev
    return None


# ------------------------------------------------------------------ one input device
class InputDev(object):
    def __init__(self, path=None, fd=None, role=''):
        self.path, self.fd, self.role = path, fd, role
        self.name = ''
        self.buf = b''
        self.tracked = set()               # keys down, from the events we read (fallback for pressed())
        self.grabbed = False

    def open(self):
        self.fd = os.open(self.path, os.O_RDONLY | os.O_NONBLOCK)
        try:
            raw = fcntl.ioctl(self.fd, EVIOCGNAME(256), b'\x00' * 256)
            if not isinstance(raw, str):
                raw = raw.decode('latin-1')
            self.name = raw.split('\x00', 1)[0]
        except Exception:
            self.name = ''
        return self

    def fileno(self):
        return self.fd

    def read_events(self):
        try:
            d = os.read(self.fd, EVSZ * 64)
        except OSError as e:
            if e.errno in (errno.EAGAIN, errno.EWOULDBLOCK, errno.EINTR):
                return []
            if e.errno == errno.ENODEV:
                raise IOError(errno.ENODEV, 'device gone')
            raise IOError(e.errno, str(e))
        if not d:
            raise IOError(errno.ENODEV, 'end of file')
        self.buf += d
        out = []
        n = len(self.buf) // EVSZ
        for i in range(n):
            _s, _u, ty, code, value = struct.unpack(EVFMT, self.buf[i * EVSZ:(i + 1) * EVSZ])
            if ty == EV_KEY:
                if value == 1:
                    self.tracked.add(code)
                elif value == 0:
                    self.tracked.discard(code)
            out.append((ty, code, value))
        self.buf = self.buf[n * EVSZ:]
        return out

    def pressed(self):
        try:
            raw = fcntl.ioctl(self.fd, EVIOCGKEY(KEY_BYTES), b'\x00' * KEY_BYTES)
        except (IOError, OSError, TypeError, ValueError):
            return None
        b = bytearray(raw)
        out = set()
        for i in range(len(b)):
            if b[i]:
                for j in range(8):
                    if b[i] & (1 << j):
                        out.add(i * 8 + j)
        return out

    def held(self):
        """Keys down now: the kernel's bitmap, or what our own events say when it is not available."""
        p = self.pressed()
        return set(self.tracked) if p is None else p

    def _grab(self, on):
        try:
            fcntl.ioctl(self.fd, EVIOCGRAB, on)
            return 'ok'
        except (IOError, OSError) as e:
            if e.errno == errno.EBUSY:
                return 'busy'
            if e.errno in (errno.ENOTTY, errno.EINVAL, errno.ENOSYS, errno.ENODEV, errno.EOPNOTSUPP):
                return 'unsupported'
            return 'error:%s' % e.errno

    def grab(self):
        r = self._grab(1)
        self.grabbed = (r == 'ok')
        return r

    def ungrab(self):
        r = self._grab(0)
        if r == 'ok':
            self.grabbed = False
        return r

    def close(self):
        if self.fd is None:
            return
        if self.grabbed:
            self.ungrab()
        try:
            os.close(self.fd)
        except OSError:
            pass
        self.fd = None


# ------------------------------------------------------------------ policy
class KeyPolicy(object):
    def __init__(self, exit_codes, media, swallow, strict, app=(), system=(), persist=False):
        self.exit_codes = set(exit_codes)
        self.media = dict(media)
        self.swallow = set(swallow)
        self.strict = bool(strict)
        self.app_codes = set(app)
        self.system_codes = set(system)
        self.persist = bool(persist)

    def classify(self, code):
        if self.persist:
            return self.classify_persist(code)
        if code in self.media:
            return 'media:' + self.media[code]
        if code in self.exit_codes:
            return 'exit'
        if code in self.swallow:
            return 'swallow'
        return 'swallow' if self.strict else 'exit'

    def classify_persist(self, code):
        """Normal use: media (seek, also forwarded to the phone), minimize (BACK/HOME/MENU and the app
        keys, and any unknown code), jog (push/tilt), system (everything that adjusts the car)."""
        if code in self.media:
            return 'media:' + self.media[code]
        if code in self.exit_codes or code in self.app_codes:
            return 'minimize'
        if code in self.swallow:
            return 'jog'
        if code in self.system_codes:
            return 'system'
        return 'minimize'

    def describe(self):
        return 'exit=%s media=%s swallow=%s app=%d system=%d strict=%d persist=%d' % (
            ','.join([str(c) for c in sorted(self.exit_codes)]),
            ','.join(['%d:%s' % kv for kv in sorted(self.media.items())]),
            ','.join([str(c) for c in sorted(self.swallow)]), len(self.app_codes), len(self.system_codes),
            int(self.strict), int(self.persist))


def default_policy():
    return KeyPolicy([DEFAULT_KEYMAP[n] for n in EXIT_NAMES],
                     dict([(DEFAULT_KEYMAP[n], m) for n, m in MEDIA_NAMES.items()]),
                     [DEFAULT_KEYMAP[n] for n in SWALLOW_NAMES], False,
                     app=APP_KEYMAP.values(), system=SYSTEM_KEYMAP.values())


def load_keymap(path):
    """Learned lines on top of the defaults. A learned code takes its learned class (it is removed
    from the other default sets, so a learned exit can never be read as media); the default exit
    codes are always kept."""
    pol = default_policy()
    try:
        f = open(path)
        lines = f.read().splitlines()
        f.close()
    except Exception:
        return pol
    for line in lines:
        p = line.split('#', 1)[0].split()
        try:
            if len(p) == 2 and p[0] == 'exit':
                c = int(p[1])
                pol.media.pop(c, None)
                pol.swallow.discard(c)
                pol.exit_codes.add(c)
            elif len(p) == 3 and p[0] == 'media' and p[1] in common.MEDIA_INDEX:
                c = int(p[2])
                if c in [DEFAULT_KEYMAP[n] for n in EXIT_NAMES]:
                    continue                      # never turn a default exit key into media
                pol.exit_codes.discard(c)
                pol.swallow.discard(c)
                pol.media[c] = p[1]
            elif len(p) == 2 and p[0] == 'swallow':
                c = int(p[1])
                if c in pol.exit_codes or c in pol.media:
                    continue                      # exit and media win over swallow
                pol.swallow.add(c)
            elif len(p) == 2 and p[0] == 'strict':
                pol.strict = p[1] == '1'
            elif len(p) == 2 and p[0] in ('app', 'system'):        # normal-use classes (persistence)
                c = int(p[1])
                if c in pol.exit_codes or c in pol.media or c in pol.swallow:
                    continue
                pol.app_codes.discard(c)
                pol.system_codes.discard(c)
                (pol.app_codes if p[0] == 'app' else pol.system_codes).add(c)
        except ValueError:
            continue
    return pol


# ------------------------------------------------------------------ jog-spin exit (Durak fallback)
class JogExit(object):
    """Pure detector: `detents` detents the same way within `secs` seconds. A reversal or a pause
    longer than `secs` starts over, so a few clicks of the knob never leave the session."""

    def __init__(self, detents=10, secs=3.0):
        self.detents, self.secs = int(detents), float(secs)
        self.events = []                      # (time, signed value) since the last reset

    def feed(self, value, now):
        if not value:
            return False
        sign = 1 if value > 0 else -1
        self.events = [e for e in self.events if now - e[0] <= self.secs and (e[1] > 0) == (sign > 0)]
        self.events.append((now, value))
        if sum([abs(e[1]) for e in self.events]) >= self.detents:
            self.events = []
            return True
        return False


# ------------------------------------------------------------------ the session watcher
class Watcher(object):
    def __init__(self, tmpdir, policy, grab=True, send=None, jog='none', log=None, clock=time.time,
                 devices=None, keys_path=None, sleep=time.sleep, jog_exit=False, jog_exit_detents=10,
                 jog_exit_secs=3.0, persist=False, pass_mode='listen', status_path=None):
        self.tmpdir, self.policy, self.do_grab, self.send_fn, self.jog = tmpdir, policy, grab, send, jog
        # persistence (normal use): keys only minimize, the grab follows the picture (see sync_ui)
        self.persist = bool(persist)
        self.policy.persist = self.persist
        self.pass_mode = pass_mode
        self.grab_roles = ('encoders',) if (self.persist and pass_mode != 'grab') else ('buttons', 'encoders')
        self.status_path = status_path or os.path.join(tmpdir, 'status')
        self.ui = common.get_ui_mode(tmpdir) if self.persist else common.UI_ACTIVE
        self.held = False                    # persistence: are the grabs on now
        self.next_ui = 0.0
        self.streaming_cache = (0.0, False)
        self.jog_exit_on = bool(jog_exit) and jog != 'swipe'      # the knob cannot be both a swipe and an exit
        self.jogx = JogExit(jog_exit_detents, jog_exit_secs)
        self.log = log or A.log
        self.clock, self.sleep = clock, sleep
        self.keys_path = keys_path or os.path.join(tmpdir, 'key_events.txt')
        self.devs = {}
        self.paths = {}
        if devices is None:
            for role in ('buttons', 'encoders'):
                p = find_device(role)
                self.paths[role] = p
                if p:
                    try:
                        self.devs[role] = InputDev(p, role=role).open()
                        self.log('keys: %s = %s (%r)' % (role, p, self.devs[role].name))
                    except OSError as e:
                        self.log('keys: cannot open %s %s: %r' % (role, p, e))
        else:
            for role, d in devices.items():
                d.role = d.role or role
                self.devs[role] = d
                self.paths[role] = d.path or 'fd%d' % d.fd
        self.state = {'buttons': 'none', 'encoders': 'none'}
        self.deferred = {}                   # role -> give-up time
        self.next_retry = 0.0
        self.last_key = ''
        self.my_exit = False
        self.released = False
        self.finished = False
        self.result = None
        self.last_status = 0.0
        self.counts = {'exit': 0, 'media': 0, 'swallow': 0, 'rel': 0}

    # -- output
    def send(self, line):
        if self.send_fn is not None:
            try:
                self.send_fn(line)
            except Exception as e:
                self.log('keys: send %r: %r' % (line, e))

    def write_status(self):
        pressed = []
        for d in self.devs.values():
            pressed.extend(sorted(d.tracked))
        st = {'buttons': self.paths.get('buttons') or 'none', 'encoders': self.paths.get('encoders') or 'none',
              'grab_buttons': self.state.get('buttons', 'none'), 'grab_enc': self.state.get('encoders', 'none'),
              'strict': int(self.policy.strict), 'jog_exit': int(self.jog_exit_on), 'last_key': self.last_key,
              'pressed': ','.join([str(c) for c in pressed])}
        common.write_atomic(os.path.join(self.tmpdir, 'keys_status'),
                            common.format_kv(st, ['buttons', 'encoders', 'grab_buttons', 'grab_enc',
                                                  'strict', 'jog_exit', 'last_key', 'pressed']))

    # -- events
    def dispatch(self, dev, evs):
        for ty, code, value in evs:
            if ty == EV_KEY:
                self.handle_key(dev, code, value)
            elif ty == EV_REL:
                self.handle_rel(dev, code, value)

    def pump(self, timeout):
        """One select over the open devices and dispatch what came. Device loss drops the device."""
        devs = [d for d in self.devs.values() if d.fd is not None]
        if not devs:
            self.sleep(timeout)
            return
        try:
            ready = select.select(devs, [], [], timeout)[0]
        except (select.error, OSError, ValueError):
            ready = []
        for d in ready:
            try:
                evs = d.read_events()
            except IOError as e:
                self.log('keys: %s lost (%r); dropping it' % (d.role, e))
                common.append_log(self.keys_path, '%.3f %.2f %s DEVICE-LOST %r\n' % (
                    time.time(), common.kuptime(), d.role, e))
                d.grabbed = False
                d.close()
                self.state[d.role] = 'lost'
                del self.devs[d.role]
                continue
            self.dispatch(d, evs)

    def handle_key(self, dev, code, value):
        if value == 2:
            return
        if self.persist and self.ui == common.UI_SUSPENDED:
            return                                   # minimized: the car owns the keys again
        cls = self.policy.classify(code)
        name = code_name(code)
        common.append_log(self.keys_path, '%.3f %.2f %s code=%d name=%s value=%d class=%s\n' % (
            time.time(), common.kuptime(), dev.role, code, name, value, cls))
        if value == 1:
            self.last_key = '%d:%s' % (code, cls)
            self.counts[cls.split(':')[0]] = self.counts.get(cls.split(':')[0], 0) + 1
            self.log('keys: %s press code %d (%s) -> %s' % (dev.role, code, name, cls))
            if cls == 'exit':
                if common.request_exit(self.tmpdir, 'key:' + name, 'keys'):
                    self.my_exit = True
            elif cls == 'minimize':
                self.minimize('key:' + name)
            elif cls.startswith('media:'):
                self.send('K %s 1' % cls[6:])
            self.send('E %s %d %s' % (cls.split(':')[0], code, name))     # for the receiver's guide
        elif value == 0 and cls.startswith('media:'):
            self.send('K %s 0' % cls[6:])

    def handle_rel(self, dev, code, value):
        if self.persist and self.ui == common.UI_SUSPENDED:
            return
        self.counts['rel'] += 1
        common.append_log(self.keys_path, '%.3f %.2f %s rel=%d value=%d\n' % (
            time.time(), common.kuptime(), dev.role, code, value))
        if self.jog == 'swipe' and code == 1 and value:
            self.send('J %d' % value)
        self.send('R %d %d' % (code, value))
        # persistence: the jog is ours only while the picture shows (2026-11-28: "intercepted fully
        # when the video is streaming, given up on minimization") - a spin before the first frame,
        # or after the link died under us, is the car's and never a minimize
        if self.jog_exit_on and code == 1 and (not self.persist or self.streaming()) \
                and self.jogx.feed(value, self.clock()):
            self.log('keys: jog spin (%d detents within %.1f s) -> %s' % (
                self.jogx.detents, self.jogx.secs, 'minimize' if self.persist else 'exit'))
            common.append_log(self.keys_path, '%.3f %.2f %s JOG-SPIN-EXIT\n' % (time.time(), common.kuptime(), dev.role))
            if self.persist:
                self.minimize('key:jog-spin')
            elif common.request_exit(self.tmpdir, 'key:jog-spin', 'keys'):
                self.my_exit = True

    # -- persistence: minimize / resume
    def minimize(self, why):
        """BACK, HOME, an app key, a jog spin: ask for the minimized state. The viewer hides the
        picture and stops the decoder, this watcher lets go of the grabs (sync_ui), the receiver
        keeps the phone connection. Never an exit: only the EXIT button writes exit_request."""
        if common.set_ui_mode(self.tmpdir, common.UI_SUSPENDED, why):
            self.log('keys: minimize requested by %s' % why)

    def streaming(self):
        """The receiver shows the picture (state=video in the status file), read once a second."""
        now = self.clock()
        if now - self.streaming_cache[0] >= 1.0:
            self.streaming_cache = (now, common.read_kv(self.status_path).get('state') == 'video')
        return self.streaming_cache[1]

    def sync_ui(self):
        """Persistence: the grabs are on only while the picture shows AND the session is not
        minimized. Everything else (waiting for the phone, minimized) leaves the keys to the car."""
        if not self.persist:
            return
        mode = common.get_ui_mode(self.tmpdir)
        if mode != self.ui:
            self.ui = mode
            self.log('keys: %s' % ('minimized: keys given back' if mode == common.UI_SUSPENDED else 'resumed'))
            self.jogx.events = []
        want = self.ui == common.UI_ACTIVE and self.streaming()
        if want and not self.held:
            self.held = True
            self.engage()
        elif not want and self.held:
            self.held = False
            self.ungrab_roles()

    def ungrab_roles(self):
        """Let go of every grab but keep the devices open (listening continues, events are ignored
        while minimized). Key-up discipline as in release()."""
        self.deferred = {}
        for role in self.grab_roles:
            d = self.devs.get(role)
            if d is None or d.fd is None or not d.grabbed:
                continue
            if not self._wait_up(d, 1.5):
                self.log('keys: RELEASE-WITH-KEY-HELD %s %r' % (role, sorted(d.held())))
            if d.fd is not None:
                self.state[role] = 'released' if d.ungrab() == 'ok' else 'ungrab-failed'
                self.log('keys: %s given back: %s' % (role, self.state[role]))
        self.write_status()

    # -- grab with key-up discipline
    def _wait_up(self, dev, secs):
        end = self.clock() + secs
        while True:
            if not dev.held():
                return True
            if self.clock() >= end:
                return False
            self.pump(0.05)
            if dev.fd is None:
                return True

    def engage(self):
        for role in ('buttons', 'encoders'):
            d = self.devs.get(role)
            if d is None:
                self.state[role] = 'none'
            elif not self.do_grab or role not in self.grab_roles:
                self.state[role] = 'off'
            elif self._wait_up(d, 2.0):
                self.state[role] = d.grab() if d.fd is not None else 'lost'
            else:
                self.state[role] = 'deferred'
                self.deferred[role] = self.clock() + 10.0
            self.log('keys: %s grab: %s' % (role, self.state[role]))
        self.write_status()
        return dict(self.state)

    def retry_deferred(self):
        now = self.clock()
        if not self.deferred or now < self.next_retry:
            return
        self.next_retry = now + 0.5
        for role in list(self.deferred.keys()):
            d = self.devs.get(role)
            if d is None:
                del self.deferred[role]
                continue
            if not d.held():
                self.state[role] = d.grab()
                del self.deferred[role]
                self.log('keys: deferred grab of %s: %s' % (role, self.state[role]))
            elif now >= self.deferred[role]:
                del self.deferred[role]
                self.log('keys: %s: a key stayed down for 10 s; listen-only' % role)

    def release(self):
        if self.released:
            return
        self.released = True
        try:
            for role in ('buttons', 'encoders'):
                d = self.devs.get(role)
                if d is None or d.fd is None:
                    continue
                if d.grabbed:
                    if not self._wait_up(d, 1.5):
                        self.log('keys: RELEASE-WITH-KEY-HELD %s %r' % (role, sorted(d.held())))
                        common.append_log(self.keys_path, '%.3f %.2f %s RELEASE-WITH-KEY-HELD\n' % (
                            time.time(), common.kuptime(), role))
                    if d.fd is not None:
                        r = d.ungrab()
                        self.log('keys: %s ungrab: %s' % (role, r))
                d.close()
        finally:
            for d in self.devs.values():
                try:
                    d.close()
                except Exception:
                    pass
            self.write_status()

    # -- loop
    def step(self, timeout=0.2):
        if self.finished:
            return False
        self.pump(timeout)
        self.sync_ui()
        self.retry_deferred()
        now = self.clock()
        if now - self.last_status >= 1.0:
            self.last_status = now
            self.write_status()
        r = common.exit_reason(self.tmpdir)
        if r:
            A.LOG_FORCE = True                    # the exit is always logged, window or not
            self.result = 'exit-key' if self.my_exit else 'external'
            self.log('keys: exit request %r seen (%s); releasing' % (r, self.result))
            self.release()
            self.finished = True
            return False
        return True

    def run(self, seconds):
        try:
            try:
                if self.persist:
                    self.write_status()      # no grab until the picture shows (sync_ui)
                else:
                    self.engage()
                if not self.devs:
                    self.result = 'no-devices'
                    self.log('keys: no input device; nothing to watch')
                    return self.result
                end = self.clock() + seconds
                while self.clock() < end:
                    if not self.step(0.2):
                        break
                if self.result is None:
                    self.result = 'timeout'
            except Exception:
                import traceback
                self.log('keys: watcher crashed: %s' % traceback.format_exc())
                self.result = 'error'
        finally:
            self.release()
        self.log('keys: RESULT keys=%s counts=%r grabs=%r' % (self.result, self.counts, self.state))
        return self.result


# ------------------------------------------------------------------ CLI
def _udp_sender(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def send(line):
        s.sendto(line.encode('ascii'), ('127.0.0.1', port))
    return send


def cmd_probe(out_file):
    lines = []
    try:
        names = sorted(os.listdir('/dev/input'), key=lambda n: (len(n), n))
    except OSError:
        names = []
    for n in names:
        if not n.startswith('event'):
            continue
        p = os.path.join('/dev/input', n)
        sysd = os.path.join('/sys/class/input', n, 'device')
        ids = ':'.join([_read(os.path.join(sysd, 'id', k)) for k in ('bustype', 'vendor', 'product')])
        evbits = _read(os.path.join(sysd, 'capabilities', 'ev'))
        keybits = _read(os.path.join(sysd, 'capabilities', 'key'))
        name = _read(os.path.join(sysd, 'name'))
        if not name:
            try:
                name = InputDev(p).open().name
            except Exception:
                name = '?'
        mark = ' MICOM' if ':%s:' % VENDOR in ':' + ids + ':' else ''
        lines.append('%s id=%s ev=%s name=%r%s' % (p, ids, evbits, name, mark))
        if mark:
            lines.append('    key bits: %s' % keybits)
    for role in ('buttons', 'encoders', 'touch'):
        lines.append('find_device(%s) = %s' % (role, find_device(role)))
    try:
        lines.append('micom links: %r' % sorted(os.listdir('/dev/input/micom')))
    except OSError:
        lines.append('micom links: none')
    common.write_atomic(out_file, '\n'.join(lines) + '\n')
    return 0


def cmd_wait(seconds, result_file, which='buttons'):
    roles = {'buttons': ('buttons', 'touch'), 'encoders': ('encoders',),
             'any': ('buttons', 'encoders', 'touch')}.get(which, ('buttons', 'touch'))
    devs = []
    for role in roles:
        p = find_device(role)
        if p:
            try:
                devs.append(InputDev(p, role=role).open())
            except OSError:
                pass
    t0 = time.time()
    res = {'result': 'nodev', 'dev': '', 'role': '', 'code': '', 'value': '', 't': '0'}
    if [d for d in devs if d.role != 'touch']:
        for d in devs:                       # stale events from before the prompt
            try:
                d.read_events()
            except IOError:
                pass
        res['result'] = 'timeout'
        end = t0 + seconds
        done = False
        while not done and time.time() < end:
            try:
                ready = select.select(devs, [], [], max(0.0, min(0.25, end - time.time())))[0]
            except (select.error, OSError, ValueError):
                ready = []
            for d in ready:
                try:
                    evs = d.read_events()
                except IOError:
                    devs.remove(d)
                    continue
                for ty, code, value in evs:
                    hit = None
                    if d.role == 'touch' and ty in (EV_KEY, EV_ABS):
                        hit = 'touch'
                    elif ty == EV_KEY and value == 1:
                        hit = 'key'
                    elif ty == EV_REL and value != 0:
                        hit = 'rel'
                    if hit:
                        res.update({'result': hit, 'dev': d.path, 'role': d.role, 'code': code,
                                    'value': value, 't': '%.2f' % (time.time() - t0)})
                        done = True
                        break
                if done:
                    break
    if res['result'] == 'timeout':
        res['t'] = '%.2f' % (time.time() - t0)
    for d in devs:
        d.close()
    common.write_atomic(result_file, common.format_kv(res, ['result', 'dev', 'role', 'code', 'value', 't']))
    return 0


def cmd_run(tmpdir, seconds, no_grab=False):
    out = os.environ.get('X15_OUT') or tmpdir
    try:
        A.LOGF = open(os.path.join(out, 'keys_log.txt'), 'a')
    except Exception:
        A.LOGF = None
    A.LOG_UNTIL = common.log_until()               # normal use: only the first LOG_SECS are logged
    pol = load_keymap(os.path.join(tmpdir, 'keymap.txt'))
    grab = (not no_grab) and common.env_int('KEYS_GRAB', 1, 0, 1) == 1
    jog_exit = common.env_int('JOG_EXIT_ON', 0, 0, 1) == 1
    persist = common.env_int('PERSIST', 0, 0, 1) == 1
    pol.persist = persist
    A.log('keys run: %ds grab=%s jog_exit=%s persist=%s pass=%s policy %s' % (
        seconds, grab, jog_exit, persist, common.env_str('KEYS_PASS', 'listen'), pol.describe()))
    w = Watcher(tmpdir, pol, grab=grab, send=_udp_sender(common.env_int('KEYS_PORT', common.PORT_KEYS)),
                jog=common.env_str('JOG', 'none'), keys_path=os.path.join(out, 'key_events.txt'),
                jog_exit=jog_exit, jog_exit_detents=common.env_int('JOG_EXIT_DETENTS', 10, 4, 40),
                jog_exit_secs=common.env_float('JOG_EXIT_SECS', 3.0, 1.0, 10.0),
                persist=persist, pass_mode=common.env_str('KEYS_PASS', 'listen'),
                status_path=common.env_str('STATUS', os.path.join(tmpdir, 'status')))
    w.run(seconds)
    return 0


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) >= 2 and a[0] == 'probe':
        sys.exit(cmd_probe(a[1]))
    if len(a) >= 3 and a[0] == 'wait':
        sys.exit(cmd_wait(float(a[1]), a[2], a[3] if len(a) > 3 else 'buttons'))
    if len(a) >= 3 and a[0] == 'run':
        sys.exit(cmd_run(a[1], float(a[2]), '--no-grab' in a[3:]))
    sys.stderr.write(__doc__)
    sys.exit(2)
