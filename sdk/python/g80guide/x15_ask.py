# -*- coding: utf-8 -*-
"""Excursion 15: the touch questionnaire after the session (head unit, Python 2.6 + PyGTK).
Spec: docs/31 section 5.9. Only what the card cannot measure, only when it applies, at most 6
questions, 12 s each, one big button per answer; no tap -> "no-answer".

    x15_ask.py <answers-file> <facts-file>
    x15_ask.py mode <answers-file>        the start screen: "Run the test" or "Use CarPlay" (16 s)

facts-file: key=value lines written by the launcher (video_shown, touch_detected, swallow_step,
seek_step, exit_reason). answers-file: id=answer lines, rewritten atomically after every question.
Environment: X15_TIME_SCALE (test only).
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import x15_common as common  # noqa: E402
import x15_guide as G  # noqa: E402

Q_SECS = 12.0
OK_SECS = 1.0
MAX_Q = 6


def _yes(facts, k):
    return str(facts.get(k, '0')).strip() in ('1', 'yes', 'true')


def build_questions(facts):
    q = []
    if _yes(facts, 'video_shown'):
        q.append({'id': 'strip', 'text': 'Did you see the red EXIT bar at the bottom?', 'options': ['Yes', 'No']})
        q.append({'id': 'picture', 'text': 'Did the CarPlay picture look right?',
                  'options': ['Yes', 'Squeezed or cut off', 'Black or frozen']})
    if _yes(facts, 'touch_detected'):
        q.append({'id': 'touch', 'text': 'Did CarPlay react where you tapped?',
                  'options': ['Yes', 'Wrong place', 'No reaction']})
    if _yes(facts, 'swallow_step'):
        q.append({'id': 'swallow', 'text': "When you pushed JOG, did the car's own screen change?",
                  'options': ['No', 'Yes']})
    if _yes(facts, 'seek_step'):
        q.append({'id': 'seek', 'text': 'Did SEEK NEXT change the song?', 'options': ['Yes', 'No', 'No music playing']})
    if _yes(facts, 'jog_turn_step'):
        q.append({'id': 'volume', 'text': 'When you turned JOG, did the volume bar show?',
                  'options': ['Yes', 'No', 'Did not turn it']})
    q.append({'id': 'exit', 'text': 'After leaving, was the normal car screen back at once?',
              'options': ['Yes', 'After a few seconds', 'Black or stuck']})
    # AGENTS.md: at most 6 buttons. When the jog-leak probe's volume question pushes the
    # list over, the seek confirmation is dropped: the seek press itself is measured
    # (guide.txt); the song change is the least critical answer.
    if len(q) > MAX_Q:
        q = [x for x in q if x['id'] != 'seek']
    return q[:MAX_Q]


MODE_SECS = 16.0                      # 4 s reading + 12 s touch (AGENTS.md time allowances)
MODE_QUESTION = {'id': 'mode', 'text': G.TEXTS['mode_q'], 'options': [G.TEXTS['mode_test'], G.TEXTS['mode_use']]}


def mode_of(answer, default='normal'):
    """answers-file value -> 'trial' | 'normal' (no answer = the configured default)."""
    return {'run-the-test': 'trial', 'use-carplay': 'normal'}.get(answer, default)


def answer_value(option):
    return option.lower().replace(' ', '-')


class Quiz(object):
    """One question at a time; answer(index) or the 12 s timeout moves on. tick() returns False
    when everything is asked. The answers file is rewritten after every question."""

    def __init__(self, questions, path, clock=time.time, time_scale=1.0, q_secs=Q_SECS):
        self.q, self.path, self.clock = questions, path, clock
        self.q_secs = q_secs * time_scale
        self.ok_secs = OK_SECS * time_scale
        self.i = 0
        self.phase = 'ask'                   # ask, ok, done
        self.t = clock()
        self.answers = []
        if not self.q:
            self.phase = 'done'
        self.write()

    def current(self):
        return self.q[self.i] if self.phase != 'done' else None

    def left(self, now=None):
        now = self.clock() if now is None else now
        if self.phase != 'ask':
            return 0
        return int(max(0.0, self.q_secs - (now - self.t)) + 0.999)

    def answer(self, idx, now=None):
        now = self.clock() if now is None else now
        if self.phase != 'ask':
            return False
        q = self.q[self.i]
        if not (0 <= idx < len(q['options'])):
            return False
        self.answers.append((q['id'], answer_value(q['options'][idx]), round(now - self.t, 1)))
        self.write()
        self.phase = 'ok'
        self.t = now
        return True

    def _next(self, now):
        self.i += 1
        self.t = now
        self.phase = 'ask' if self.i < len(self.q) else 'done'

    def tick(self, now=None):
        now = self.clock() if now is None else now
        if self.phase == 'ask' and now - self.t >= self.q_secs:
            self.answers.append((self.q[self.i]['id'], 'no-answer', round(now - self.t, 1)))
            self.write()
            self._next(now)
        elif self.phase == 'ok' and now - self.t >= self.ok_secs:
            self._next(now)
        return self.phase != 'done'

    def write(self):
        lines = ['%s=%s' % (a[0], a[1]) for a in self.answers]
        common.write_atomic(self.path, '\n'.join(lines) + ('\n' if lines else ''))


def main(answers_path, facts_path, build_fn=None, q_secs=Q_SECS, header=None, status_fn=None):
    """status_fn (optional, the Apps install card): called on every tick, returns the lines shown
    below the buttons and above the countdown. None (the CarPlay card) = no such block."""
    import gtk
    import gobject
    import glib

    facts = common.read_kv(facts_path) if facts_path else {}
    qs = (build_fn or build_questions)(facts)
    scale = common.env_float('TIME_SCALE', 1.0, 0.01, 1.0)
    if 'G80GPS_TIME_SCALE' in os.environ:
        try:
            v = float(os.environ['G80GPS_TIME_SCALE'])
            if 0.01 <= v <= 1.0:
                scale = v
        except (TypeError, ValueError):
            pass
    quiz = Quiz(qs, answers_path, time_scale=scale, q_secs=q_secs)
    win = gtk.Window(gtk.WINDOW_POPUP)
    win.set_default_size(1280, 720)
    win.move(0, 0)
    win.modify_bg(gtk.STATE_NORMAL, gtk.gdk.Color(0x1000, 0x1400, 0x1a00))
    box = gtk.VBox(False, 20)
    box.set_border_width(40)
    win.add(box)
    head = gtk.Label()
    text = gtk.Label()
    text.set_line_wrap(True)
    text.set_size_request(1200, -1)
    count = gtk.Label()
    row = gtk.HBox(True, 30)
    box.pack_start(head, False, False, 0)
    box.pack_start(text, False, False, 0)
    box.pack_start(row, False, False, 20)
    status = None
    if status_fn is not None:
        status = gtk.Label()
        status.set_justify(gtk.JUSTIFY_LEFT)
        box.pack_start(status, False, False, 0)
    box.pack_start(count, False, False, 0)
    st = {'shown': -1, 'grab': False, 'buttons': [], 'status': None}
    mask = gtk.gdk.BUTTON_PRESS_MASK | gtk.gdk.BUTTON_RELEASE_MASK

    def esc(s):
        return glib.markup_escape_text(s)

    def on_click(widget, idx):
        quiz.answer(idx)
        show()

    def show():
        q = quiz.current()
        if q is None:
            return
        if quiz.phase == 'ok':
            count.set_markup('<span font_desc="Sans Bold 36" color="#4CAF50">OK</span>')
            for b in st['buttons']:
                b.set_sensitive(False)
            return
        if st['shown'] != quiz.i:
            st['shown'] = quiz.i
            for b in st['buttons']:
                row.remove(b)
            st['buttons'] = []
            head.set_markup('<span size="x-large" color="#B0BEC5">%s</span>' % esc(
                header or 'Question %d of %d - tap an answer' % (quiz.i + 1, len(qs))))
            text.set_markup('<span font_desc="Sans Bold 30" color="#FFFFFF">%s</span>' % esc(q['text']))
            for i in range(len(q['options'])):
                b = gtk.Button()
                lab = gtk.Label()
                lab.set_markup('<span font_desc="Sans Bold 26">%s</span>' % esc(q['options'][i]))
                lab.set_line_wrap(True)
                b.add(lab)
                b.set_size_request(320, 140)
                b.connect('clicked', on_click, i)
                row.pack_start(b, True, True, 0)
                st['buttons'].append(b)
            win.show_all()
        count.set_markup('<span font_desc="Sans 28" color="#FFFFFF">%d s</span>' % quiz.left())
        show_status()

    def show_status():
        if status is None:
            return
        try:
            lines = status_fn() or []
        except Exception as e:      # a status problem must never stop the question
            lines = []
            sys.stderr.write('status error %r\n' % (e,))
        if lines != st['status']:
            st['status'] = lines
            status.set_markup('<span font_desc="Monospace Bold 24" color="#E0E0E0">%s</span>' % esc('\n'.join(lines)))

    def log_buttons():
        # where each button landed on the screen (the emulator test taps the real centre)
        for i, b in enumerate(st['buttons']):
            a = b.get_allocation()
            ox, oy = win.window.get_origin() if win.window is not None else (0, 0)
            sys.stdout.write('button %d %s %d %d %d %d\n' % (i, answer_value(quiz.current()['options'][i]) if quiz.current()
                                                           else '-', ox + a.x, oy + a.y, a.width, a.height))
        sys.stdout.flush()
        return False

    def tick():
        if st.get('logged') != st['shown'] and st['buttons'] and st['buttons'][0].get_allocation().width > 1:
            st['logged'] = st['shown']
            log_buttons()
        if not quiz.tick():
            if st['grab']:
                gtk.gdk.pointer_ungrab(gtk.get_current_event_time())
            win.hide()
            gtk.main_quit()
            return False
        if not st['grab'] and win.window is not None:
            # owner_events True: the buttons get their clicks, nothing reaches the car's HMI
            st['grab'] = gtk.gdk.pointer_grab(win.window, True, mask) == gtk.gdk.GRAB_SUCCESS
        if win.window is not None:
            win.window.raise_()
        show()
        return True

    if not qs:
        return 0
    show()
    win.show_all()
    win.set_keep_above(True)
    gobject.timeout_add(100, tick)
    gtk.main()
    return 0


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        sys.exit(2)
    if sys.argv[1] == 'mode':
        sys.exit(main(sys.argv[2], None, build_fn=lambda facts: [MODE_QUESTION], q_secs=MODE_SECS,
                      header='G80 CarPlay - tap a button'))
    sys.exit(main(sys.argv[1], sys.argv[2]))
