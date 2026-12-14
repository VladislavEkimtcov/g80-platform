# -*- coding: utf-8 -*-
"""Excursion 15: the card commands the owner (docs/31 section 5.9). Pure: no I/O, no GTK.
Head unit Python 2.6, host tests Python 3.

One instruction at a time, each with a time allowance (4 s reading + the action), a live
countdown and an automatic check. Detected -> "OK" for 1.5 s, then the next step. Not detected ->
"No response - moving on" for 2 s, then the next step. Nothing waits forever, so a run with
nobody at the wheel still ends by itself (R5).

  Step, Guide           the engine (feed events, tick, view, results)
  session_script(...)   the in-session steps shown on the strip
  pre_script(...)       the pre-session steps (phone + key learning), shown by x15_osd.py
  TEXTS                 every instruction (R1: <= 8 words, <= 60 characters)
"""
import time

TEXTS = {
    'intro': 'G80 CarPlay test',
    'phone': 'Plug in your iPhone and unlock it',
    'phone_found': 'iPhone found',
    'phone_none': 'No iPhone found. The card ends.',
    'k_back': 'Press BACK',
    'k_home': 'Press HOME',
    'k_next': 'Press SEEK NEXT',
    'k_prev': 'Press SEEK PREV',
    'k_push': 'Press the JOG knob straight in',
    'k_confirm': 'Press BACK once more to test the exit',
    'no_reader': 'No key reader found - safe mode',
    'safe': 'Safe mode: short session',
    'prewarm': 'Starting CarPlay - wait',
    'mode_q': 'Test the card or use CarPlay?',
    'mode_test': 'Run the test',
    'mode_use': 'Use CarPlay',
    'use_title': 'Apple CarPlay',
    'tap_any': 'Tap anywhere on the picture',
    'tap_tl': "Tap the picture's TOP-LEFT corner",
    'tap_br': "Tap the picture's BOTTOM-RIGHT corner",
    'jog_push': 'Press the JOG knob straight in',
    'seek': 'Press SEEK NEXT',
    'jog_turn': 'Turn the JOG knob to the right',
    'tilt_up': 'Tilt the JOG knob UP',
    'tilt_down': 'Tilt the JOG knob DOWN',
    'tilt_left': 'Tilt the JOG knob LEFT',
    'tilt_right': 'Tilt the JOG knob RIGHT',
    'free': 'Use CarPlay freely',
    'exit_back': 'Press BACK to leave CarPlay',
    'exit_button': 'Tap EXIT to leave CarPlay',
    'exit_timeout': 'Wait - CarPlay ends by itself',
    'ok': 'OK',
    'skip': 'No response - moving on',
    'leaving': 'Leaving by itself',
    'ask_title': 'Questions - tap an answer',
    'finished': 'Finished. Remove the card.',
    'finished_sub': 'Keep it. Nothing to write down.',
}
# the small lines under the intro title (not an instruction, so not bound by R1)
INTRO_BODY = 'About 6 minutes. I will tell you what to do. Keep your iPhone unlocked.'

OK_SECS = 1.5
SKIP_SECS = 2.0
DETECTS = ('none', 'touch', 'touch_top_left', 'touch_bottom_right', 'key_exit', 'key_media_next',
           'key_swallow', 'rotation', 'exit_done', 'key_any')


class Step(object):
    """secs None = no time limit (the 'wait for the timeout' exit test; the receiver ends it)."""

    def __init__(self, id, text, secs, detect, ok_text='OK', skip_text=TEXTS['skip']):
        if detect not in DETECTS:
            raise ValueError('detect %r' % (detect,))
        self.id, self.text, self.secs, self.detect = id, text, secs, detect
        self.ok_text, self.skip_text = ok_text, skip_text


def matches(detect, ev):
    k = ev.get('kind')
    if detect == 'touch':
        return k == 'touch'
    if detect == 'touch_top_left':
        return k == 'touch' and ev.get('px', 9999) < 320 and ev.get('py', 9999) < 200
    if detect == 'touch_bottom_right':
        return k == 'touch' and ev.get('px', -1) > 960 and ev.get('py', -1) > 520
    if detect == 'key_exit':          # the E line, or the exit request it caused (whichever is first)
        return ((k == 'key' and ev.get('class') == 'exit') or
                (k == 'exit' and str(ev.get('reason', '')).startswith('key:')))
    if detect == 'key_media_next':
        return k == 'key' and ev.get('class') in ('media', 'media:next') and ev.get('media', 'next') == 'next'
    if detect == 'key_swallow':
        return k == 'key' and ev.get('class') == 'swallow'
    if detect == 'key_any':
        return k == 'key'
    if detect == 'rotation':
        return k == 'rel'
    if detect == 'exit_done':
        return k == 'exit'
    return False


class Guide(object):
    def __init__(self, steps, clock=time.time, log=None, time_scale=1.0):
        self.clock, self.log = clock, log
        self.scale = float(time_scale)
        self.steps = list(steps)
        for s in self.steps:
            if s.secs is not None:
                s.secs = s.secs * self.scale
        self.ok_secs = OK_SECS * self.scale
        self.skip_secs = SKIP_SECS * self.scale
        self.i = -1
        self.phase = 'idle'                 # idle, prompt, ok, timeout, done
        self.t_phase = 0.0
        self.res = []
        for s in self.steps:
            self.res.append({'id': s.id, 'text': s.text, 'outcome': 'skipped', 'shown_at': None, 'secs': None})
        self.t0 = None

    @property
    def done(self):
        return self.phase == 'done'

    @property
    def started(self):
        return self.phase != 'idle'

    def _log(self, msg):
        if self.log:
            try:
                self.log(msg)
            except Exception:
                pass

    def start(self, now=None):
        if self.phase != 'idle':
            return
        now = self.clock() if now is None else now
        self.t0 = now
        self._enter(0, now)

    def _enter(self, i, now):
        self.i = i
        if i >= len(self.steps):
            self.phase = 'done'
            self.t_phase = now
            self._log('guide: done')
            return
        self.phase = 'prompt'
        self.t_phase = now
        self.res[i]['shown_at'] = round(now - self.t0, 2)
        self._log('guide: step %d/%d %s: %s' % (i + 1, len(self.steps), self.steps[i].id, self.steps[i].text))

    def feed(self, ev, now=None):
        now = self.clock() if now is None else now
        if self.phase != 'prompt':
            return False
        s = self.steps[self.i]
        if s.detect == 'none' or not matches(s.detect, ev):
            return False
        r = self.res[self.i]
        r['outcome'] = 'detected'
        r['secs'] = round(now - self.t_phase, 2)
        self.phase = 'ok'
        self.t_phase = now
        self._log('guide: %s detected after %.1f s (%r)' % (s.id, r['secs'], ev))
        return True

    def tick(self, now=None):
        now = self.clock() if now is None else now
        if self.phase in ('idle', 'done'):
            return
        s = self.steps[self.i]
        if self.phase == 'prompt':
            if s.secs is not None and now - self.t_phase >= s.secs:
                at = self._edge(self.t_phase + s.secs, now)
                r = self.res[self.i]
                r['outcome'] = 'timeout'
                r['secs'] = round(at - self.t_phase, 2)
                if s.detect == 'none':
                    self._enter(self.i + 1, at)           # an information step just ends
                else:
                    self._log('guide: %s not detected' % s.id)
                    self.phase = 'timeout'
                    self.t_phase = at
        elif self.phase == 'ok' and now - self.t_phase >= self.ok_secs:
            self._enter(self.i + 1, self._edge(self.t_phase + self.ok_secs, now))
        elif self.phase == 'timeout' and now - self.t_phase >= self.skip_secs:
            self._enter(self.i + 1, self._edge(self.t_phase + self.skip_secs, now))

    def _edge(self, boundary, now):
        """The next phase starts at the exact boundary when the tick is only a little late (no
        drift), but never in the past by more than 0.3 s (a stalled tick must not eat owner time)."""
        return boundary if now - boundary <= 0.3 else now

    def view(self, now=None):
        now = self.clock() if now is None else now
        n = len(self.steps)
        if self.phase == 'idle':
            return {'state': 'none', 'step': '', 'id': '', 'text': '', 'left': 0}
        if self.phase == 'done':
            return {'state': 'done', 'step': '%d/%d' % (n, n), 'id': '', 'text': '', 'left': 0}
        s = self.steps[self.i]
        step = '%d/%d' % (self.i + 1, n)
        if self.phase == 'prompt':
            left = 0
            if s.secs is not None:
                left = int(max(0.0, s.secs - (now - self.t_phase)) + 0.999)
            return {'state': 'prompt', 'step': step, 'id': s.id, 'text': s.text, 'left': left}
        if self.phase == 'ok':
            t = s.ok_text if s.ok_text.startswith('OK') else 'OK ' + s.ok_text
            return {'state': 'ok', 'step': step, 'id': s.id, 'text': t, 'left': 0}
        return {'state': 'timeout', 'step': step, 'id': s.id, 'text': s.skip_text, 'left': 0}

    def results(self):
        return [dict(r) for r in self.res]

    def total_unattended(self):
        """Seconds an unattended run takes (every detect step times out); None if unbounded."""
        t = 0.0
        for s in self.steps:
            if s.secs is None:
                return None
            t += s.secs
            if s.detect != 'none':
                t += self.skip_secs
        return t


def format_results(results):
    lines = []
    for r in results:
        lines.append('%s %s shown_at=%s secs=%s text=%s' % (
            r['id'], r['outcome'], '-' if r['shown_at'] is None else '%.2f' % r['shown_at'],
            '-' if r['secs'] is None else '%.2f' % r['secs'], r['text']))
    return '\n'.join(lines) + ('\n' if lines else '')


def session_script(strict, caps, exit_test, free_use, time_scale=1.0):
    """The strip's steps (docs/31 section 5.9). Steps whose precondition is false are left out and
    not counted. time_scale is applied by Guide; it is accepted here for symmetry with the spec."""
    caps = caps or ()
    out = [Step('tap_any', TEXTS['tap_any'], 16, 'touch'),
           Step('tap_tl', TEXTS['tap_tl'], 16, 'touch_top_left'),
           Step('tap_br', TEXTS['tap_br'], 16, 'touch_bottom_right')]
    if strict and 'jogpush' in caps:
        out.append(Step('jog_push', TEXTS['jog_push'], 16, 'key_swallow'))
    if strict and 'tilts' in caps:               # measures each tilt code (docs/13 section 20.4)
        for d in ('up', 'down', 'left', 'right'):
            out.append(Step('tilt_' + d, TEXTS['tilt_' + d], 14, 'key_swallow'))
    if 'seeknext' in caps:
        out.append(Step('seek', TEXTS['seek'], 16, 'key_media_next'))
    if 'rotation' in caps:
        out.append(Step('jog_turn', TEXTS['jog_turn'], 14, 'rotation'))
    if free_use and free_use > 0:
        out.append(Step('free', TEXTS['free'], float(free_use), 'none'))
    if exit_test == 'button':
        out.append(Step('exit_button', TEXTS['exit_button'], 29, 'exit_done'))
    elif exit_test == 'timeout':
        out.append(Step('exit_timeout', TEXTS['exit_timeout'], None, 'none'))
    else:
        out.append(Step('exit_back', TEXTS['exit_back'], 29, 'key_exit'))
    return out


def pre_script():
    """(id, text, secs, detect) of the pre-session steps; N = 7 counts the phone + 6 key steps."""
    return [Step('intro', TEXTS['intro'], 8, 'none'),
            Step('phone', TEXTS['phone'], 45, 'none'),
            Step('k_back', TEXTS['k_back'], 18, 'key_any'),
            Step('k_home', TEXTS['k_home'], 16, 'key_any'),
            Step('k_next', TEXTS['k_next'], 16, 'key_any'),
            Step('k_prev', TEXTS['k_prev'], 16, 'key_any'),
            Step('k_push', TEXTS['k_push'], 16, 'key_any'),
            Step('k_confirm', TEXTS['k_confirm'], 16, 'key_any')]


PRE_N = 7


def parse_caps(s):
    return tuple([c.strip() for c in (s or '').split(',') if c.strip()])
