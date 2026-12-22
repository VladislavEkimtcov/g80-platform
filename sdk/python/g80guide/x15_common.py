# -*- coding: utf-8 -*-
"""Excursion 15 (CarPlay card v2): helpers shared by the receiver, the viewer and the key watcher.

Head unit: Python 2.6.4; host tests: Python 3. No I/O at import time. Spec: docs/31 section 5.1.

  env_str / env_int / env_float   X15_<NAME> from the environment, bad or out of range -> default
  parse_kv / format_kv / read_kv  the key=value files in /tmp/g80x15 (status, view_status, ...)
  write_atomic                    write <path>.new, then rename
  kuptime                         kernel uptime (aligns our logs with dmesg)
  run_cmd                         shell command with a deadline (2.6 has no Popen timeout)
  request_exit / exit_reason      the one exit file: first writer wins, every attempt is logged
  Layout                          video area + exit strip, window -> phone coordinates
  describe_status                 the strip's text and colour from the receiver's status
  swipe_points                    a jog detent count -> one synthetic touch swipe
"""
import errno
import os
import subprocess
import sys
import threading
import time

VERSION = 1
PHONE_W, PHONE_H = 1280, 720
SCREEN_W, SCREEN_H = 1280, 720
PORT_TOUCH = 47014
PORT_KEYS = 47015
MEDIA_INDEX = {'playpause': 3, 'next': 4, 'prev': 5}
EXIT_REASONS = ('key', 'button', 'timeout', 'link-lost', 'phone-silent', 'phone-teardown',
                'no-decoder', 'receiver-died', 'viewer-died', 'supervisor-deadline')
EXIT_BUTTON_W = 220


def exit_hint(jog_exit_on, persist=False):
    """The small hint at the right end of the strip."""
    if persist:
        return 'BACK/HOME = minimize'
    return 'BACK or spin JOG = exit' if jog_exit_on else 'BACK = exit'


# ------------------------------------------------------------------ minimize / resume (persistence)
# Normal use (X15_PERSIST=1): BACK, HOME, the app keys and the jog spin only MINIMIZE - the viewer
# hides the window and stops the decoder, the key watcher lets go of the grabs, the receiver keeps
# the phone connection. The one shared word lives in <tmp>/ui_mode: "active" or "suspended".
# Writers: the key watcher (-> suspended), the launcher on a second Update (-> active). The red
# EXIT button is not a mode: it writes the exit request and everything ends.
UI_ACTIVE = 'active'
UI_SUSPENDED = 'suspended'


def get_ui_mode(tmpdir):
    try:
        f = open(os.path.join(tmpdir, 'ui_mode'))
        try:
            v = f.read().strip()
        finally:
            f.close()
    except Exception:
        return UI_ACTIVE
    return UI_SUSPENDED if v == UI_SUSPENDED else UI_ACTIVE


def set_ui_mode(tmpdir, mode, who=''):
    """Write the mode (atomic). Returns True when it changed. Never raises."""
    mode = UI_SUSPENDED if mode == UI_SUSPENDED else UI_ACTIVE
    if get_ui_mode(tmpdir) == mode:
        return False
    ok = write_atomic(os.path.join(tmpdir, 'ui_mode'), mode + '\n')
    append_log(os.path.join(tmpdir, 'ui_events.txt'), '%.3f %s %s\n' % (time.time(), mode, who))
    return ok


_tmp_lock = threading.Lock()
_tmp_n = [0]


# ------------------------------------------------------------------ environment
def env_str(name, default):
    v = os.environ.get('X15_' + name)
    if v is None or v == '':
        return default
    return v


def _env_num(name, default, lo, hi, conv):
    v = os.environ.get('X15_' + name)
    if v is None:
        return default
    try:
        x = conv(v.strip())
    except (ValueError, TypeError):
        return default
    if lo is not None and x < lo:
        return default
    if hi is not None and x > hi:
        return default
    return x


def env_int(name, default, lo=None, hi=None):
    return _env_num(name, default, lo, hi, int)


def env_float(name, default, lo=None, hi=None):
    return _env_num(name, default, lo, hi, float)


# ------------------------------------------------------------------ key=value files
def parse_kv(text):
    out = {}
    for line in (text or '').splitlines():
        line = line.strip()
        if not line or line.startswith('#') or '=' not in line:
            continue
        k, v = line.split('=', 1)
        k = k.strip()
        if k:
            out[k] = v.strip()
    return out


def format_kv(d, order=None):
    keys = []
    for k in (order or []):
        if k in d and k not in keys:
            keys.append(k)
    rest = sorted([k for k in d.keys() if k not in keys])
    return ''.join(['%s=%s\n' % (k, str(d[k])) for k in keys + rest])


def read_kv(path):
    try:
        f = open(path)
        try:
            return parse_kv(f.read())
        finally:
            f.close()
    except Exception:
        return {}


def write_atomic(path, text):
    tmp = path + '.new'
    try:
        f = open(tmp, 'w')
        try:
            f.write(text)
        finally:
            f.close()
        os.rename(tmp, path)
        return True
    except Exception:
        return False


def log_until():
    """End of the logging window (epoch s) from X15_LOG_UNTIL, or None = log forever. Normal use
    runs without end; the launcher sets the window to the first LOG_SECS (default 600 s)."""
    v = env_float('LOG_UNTIL', 0.0)
    return v if v > 0 else None


def log_open(now=None):
    u = log_until()
    return u is None or (time.time() if now is None else now) < u


def append_log(path, line):
    """append_line for report logs: dropped once the logging window is over."""
    return append_line(path, line) if log_open() else False


def append_line(path, line):
    """Append one line; never raises (logs of logs must not break the caller)."""
    try:
        f = open(path, 'a')
        try:
            f.write(line)
        finally:
            f.close()
        return True
    except Exception:
        return False


def kuptime():
    try:
        f = open('/proc/uptime')
        try:
            return float(f.read().split()[0])
        finally:
            f.close()
    except Exception:
        return 0.0


def steady_time():
    """From here on time.time() in this process counts the kernel's uptime (from a large base, so 0 still
    means long ago). The unit sets its wall clock from MICOM while we run: 16 years forward in one step 64 s
    after a boot (car log of 2026-12-09), and back when the owner sets the clock. A deadline kept in wall time
    then ends at once, or not for an hour. Call it before importing a module with a default of
    clock=time.time. Python 2.6's threading and Queue timeouts use time.time() too. Dates stay right:
    time.strftime() and time.localtime() without a time. No effect without /proc/uptime (a Mac), or when
    CarPlay's cp_clock did it already."""
    if getattr(time, '_g80_wall', None) is not None or kuptime() <= 0:
        return False
    wall = time.time
    time._g80_wall = wall
    time.time = lambda: 1000000000.0 + kuptime()
    for name in ('threading', 'Queue'):
        m = sys.modules.get(name)
        if m is not None and getattr(m, '_time', None) is wall:
            m._time = time.time
    return True


def run_cmd(cmd, timeout=3.0):
    """Output of a shell command (stdout + stderr), killed at <timeout>. Never raises. The output
    goes through a temporary file, so a chatty command cannot block on a full pipe."""
    import tempfile
    try:
        tf = tempfile.TemporaryFile()
    except Exception:
        return '(no temp file)'
    try:
        try:
            p = subprocess.Popen(cmd, shell=True, stdout=tf, stderr=subprocess.STDOUT)
        except Exception as e:
            return '(could not start: %r)' % (e,)
        end = time.time() + timeout
        while p.poll() is None and time.time() < end:
            time.sleep(0.05)
        note = ''
        if p.poll() is None:
            try:
                p.kill()
            except Exception:
                pass
            note = '\n(killed after %.1f s)' % timeout
        try:
            tf.seek(0)
            data = tf.read()
        except Exception:
            data = b''
        if not isinstance(data, str):
            data = data.decode('utf-8', 'replace')
        return data + note
    finally:
        try:
            tf.close()
        except Exception:
            pass


# ------------------------------------------------------------------ the exit file
def request_exit(tmpdir, reason, who):
    """First writer wins: the reason is written to a private file and hard-linked to
    exit_request (link() fails with EEXIST when someone was first). Every attempt is appended to
    exit_reasons.txt. Returns True for the winner. Never raises."""
    ok = False
    try:
        _tmp_lock.acquire()
        try:
            _tmp_n[0] += 1
            n = _tmp_n[0]
        finally:
            _tmp_lock.release()
        mine = os.path.join(tmpdir, 'exit_request.%d.%d' % (os.getpid(), n))
        try:
            f = open(mine, 'w')
            f.write(str(reason) + '\n')
            f.close()
            try:
                os.link(mine, os.path.join(tmpdir, 'exit_request'))
                ok = True
            except OSError as e:
                if e.errno != errno.EEXIST:
                    # no hard links (should not happen on tmpfs): fall back to create-exclusive
                    try:
                        fd = os.open(os.path.join(tmpdir, 'exit_request'),
                                     os.O_WRONLY | os.O_CREAT | os.O_EXCL, 420)
                        os.write(fd, (str(reason) + '\n').encode('ascii', 'replace'))
                        os.close(fd)
                        ok = True
                    except OSError:
                        ok = False
        finally:
            try:
                os.remove(mine)
            except OSError:
                pass
    except Exception:
        ok = False
    if not ok:
        # a full tmpfs (/tmp is 20 MB) fails the write but still lets an empty file be created: the
        # exit must not depend on free space (e2e E10, 2026-11-29: BACK was seen and lost)
        try:
            os.close(os.open(os.path.join(tmpdir, 'exit_request'), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 420))
            ok = True
        except OSError:
            pass
    append_line(os.path.join(tmpdir, 'exit_reasons.txt'), '%.3f %s %s\n' % (time.time(), reason, who))
    return ok


def exit_reason(tmpdir):
    try:
        f = open(os.path.join(tmpdir, 'exit_request'))
        try:
            r = f.read().strip()
        finally:
            f.close()
        return r or None
    except Exception:
        return None


# ------------------------------------------------------------------ layout
class Layout(object):
    """The 1280x720 popup: video area on top (the MIX sink's WID), exit strip below it. The two
    never overlap, so the strip's visibility does not depend on the overlay colour key."""

    def __init__(self, screen_w=SCREEN_W, screen_h=SCREEN_H, strip_h=48, phone_w=PHONE_W,
                 phone_h=PHONE_H, map_mode='scale'):
        self.screen_w, self.screen_h, self.strip_h = int(screen_w), int(screen_h), int(strip_h)
        self.phone_w, self.phone_h = int(phone_w), int(phone_h)
        self.map_mode = map_mode if map_mode in ('scale', 'crop') else 'scale'
        self.video_h = self.screen_h - self.strip_h

    def video_rect(self):
        return (0, 0, self.screen_w, self.video_h)

    def strip_rect(self):
        return (0, self.video_h, self.screen_w, self.strip_h)

    def to_phone(self, x, y):
        px = int(round(x * self.phone_w / float(self.screen_w)))
        if self.map_mode == 'crop':
            py = int(round(y))
        else:
            py = int(round(y * self.phone_h / float(self.video_h)))
        return max(0, min(self.phone_w, px)), max(0, min(self.phone_h, py))

    def hit(self, x, y):
        if 0 <= x < self.screen_w and 0 <= y < self.video_h:
            px, py = self.to_phone(x, y)
            return ('video', px, py)
        if 0 <= x < self.screen_w and self.video_h <= y < self.screen_h:
            return ('strip', int(x), int(y) - self.video_h)
        return (None, 0, 0)

    def is_exit_button(self, sx, sy):
        return 0 <= sx < EXIT_BUTTON_W

    def clamp_video(self, x, y):
        """Window coordinates clamped into the video area (a drag that leaves it)."""
        return (max(0, min(self.screen_w - 1, int(x))), max(0, min(self.video_h - 1, int(y))))


# ------------------------------------------------------------------ the strip's text
def _num(st, key, default, conv):
    try:
        return conv(st.get(key, default))
    except (ValueError, TypeError):
        return default


def describe_status(st):
    st = st or {}
    state = st.get('state', '') or ''
    reason = st.get('exit', '') or ''
    t_left = _num(st, 't_left', -1, int)
    countdown = ''
    if t_left >= 0 and str(st.get('t_left', '')).strip() != '':
        countdown = '%d:%02d' % (t_left // 60, t_left % 60)
    if state == 'link-down':                     # RIDE_OUT: the engine waits for the iPhone to come back
        return {'level': 'warn', 'text': 'Cable connection lost - reconnecting...', 'countdown': countdown}
    if reason or state in ('ending', 'ended'):
        if reason:
            return {'level': 'warn', 'text': 'Leaving CarPlay (%s)' % reason, 'countdown': countdown}
        return {'level': 'warn', 'text': 'Session over', 'countdown': countdown}
    if st.get('link') == 'down':
        return {'level': 'bad', 'countdown': countdown,
                'text': 'USB link to the phone is DOWN (%ds) - press BACK or tap EXIT'
                        % _num(st, 'link_down_s', 0, int)}
    if st.get('phone') == 'silent':
        return {'level': 'bad', 'countdown': countdown,
                'text': 'Phone is not answering (%ds)' % int(_num(st, 'feedback_age', 0.0, float))}
    gs = st.get('guide_state', '')
    if gs in ('prompt', 'ok', 'timeout'):
        text = 'Step %s  %s' % (st.get('guide_step', ''), st.get('guide_text', ''))
        if gs == 'prompt' and str(st.get('guide_left', '')).strip() != '':
            text += '  %d s' % _num(st, 'guide_left', 0, int)
        return {'level': 'ok' if gs == 'ok' else 'warn', 'text': text, 'countdown': countdown}
    if state == 'waiting':
        return {'level': 'warn', 'text': 'Waiting for the iPhone - keep it unlocked', 'countdown': countdown}
    if state == 'session':
        return {'level': 'warn', 'text': 'Connected - waiting for the picture', 'countdown': countdown}
    if state == 'video':
        # no "last picture n s ago" any more (owner, 2026-11-29): the text changed twice a second and
        # redrew the strip over the video for nothing
        return {'level': 'ok', 'text': 'CarPlay  link OK', 'countdown': countdown}
    return {'level': 'warn', 'text': state or 'starting', 'countdown': countdown}


# ------------------------------------------------------------------ jog -> swipe
def swipe_points(detents, cx=640, cy=360, axis='v', step=40, n=3):
    """[(down, x, y)] for one synthetic swipe: press at the centre, n moves, release. Positive
    detents move the finger up (axis v) or left (axis h), so the content scrolls forward."""
    detents = int(detents)
    if detents == 0:
        return []
    k = min(abs(detents), 3)
    sign = -1 if detents > 0 else 1
    travel = step * k
    n = max(1, int(n))

    def clamp(x, y):
        return max(0, min(PHONE_W, int(round(x)))), max(0, min(PHONE_H, int(round(y))))
    x0, y0 = clamp(cx, cy)
    out = [(1, x0, y0)]
    x, y = x0, y0
    for i in range(1, n + 1):
        d = sign * travel * i / float(n)
        if axis == 'h':
            x, y = clamp(cx + d, cy)
        else:
            x, y = clamp(cx, cy + d)
        out.append((1, x, y))
    out.append((0, x, y))
    return out
