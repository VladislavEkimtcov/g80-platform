# -*- coding: utf-8 -*-
"""Excursion 15: the big-text instruction window for the phases before and after the session
(head unit, Python 2.6 + PyGTK). Spec: docs/31 section 5.9. Not the shared tools/excursion2/osd.py.

    x15_osd.py <message-file>

The message file is re-read every 250 ms:
    line 1  small header          ("Step 3 of 7")
    line 2  the instruction       (44 pt bold)
    line 3  countdown or result   (32 pt; "OK ..." = green, "No response ..." = amber)
    line 4+ small text
The window is 1100x320, centred on the front display (the top 1280x720 of the X screen), raised
every tick. It exits when the file is gone or line 1 is QUIT.
"""
import sys

W, H = 1100, 320
X, Y = (1280 - W) // 2, (720 - H) // 2
TONES = {'ok': (0x1a00, 0x7300, 0x2e00), 'warn': (0x9e00, 0x7300, 0x0d00), 'dark': (0x1800, 0x1e00, 0x2400)}


def parse_message(text):
    lines = (text or '').replace('\r', '').split('\n')
    while lines and not lines[-1].strip():
        lines.pop()
    get = lambda i: lines[i].strip() if len(lines) > i else ''
    sub = get(2)
    tone = 'dark'
    if sub.startswith('OK'):
        tone = 'ok'
    elif sub.startswith('No response'):
        tone = 'warn'
    return {'header': get(0), 'big': get(1), 'sub': sub, 'extra': [l.strip() for l in lines[3:]],
            'tone': tone, 'quit': get(0) == 'QUIT' or not lines}


def main(path):
    import gtk
    import gobject
    import glib

    win = gtk.Window(gtk.WINDOW_POPUP)
    win.set_default_size(W, H)
    win.move(X, Y)
    box = gtk.VBox(False, 6)
    box.set_border_width(18)
    win.add(box)
    labels = [gtk.Label() for _ in range(4)]
    for lab in labels:
        lab.set_line_wrap(True)
        lab.set_size_request(W - 40, -1)
        box.pack_start(lab, False, False, 0)
    last = [None]

    def esc(s):
        return glib.markup_escape_text(s)

    def tick():
        try:
            f = open(path)
            text = f.read()
            f.close()
        except IOError:
            gtk.main_quit()
            return False
        m = parse_message(text)
        if m['quit']:
            gtk.main_quit()
            return False
        if text != last[0]:
            last[0] = text
            r, g, b = TONES[m['tone']]
            win.modify_bg(gtk.STATE_NORMAL, gtk.gdk.Color(r, g, b))
            labels[0].set_markup('<span size="large" color="#B0BEC5">%s</span>' % esc(m['header']))
            labels[1].set_markup('<span font_desc="Sans Bold 44" color="#FFFFFF">%s</span>' % esc(m['big']))
            labels[2].set_markup('<span font_desc="Sans 32" color="#FFFFFF">%s</span>' % esc(m['sub']))
            labels[3].set_markup('<span size="large" color="#E0E0E0">%s</span>' % esc('\n'.join(m['extra'])))
            win.show_all()
        if win.window:
            win.window.raise_()
        return True

    tick()
    gobject.timeout_add(250, tick)
    gtk.main()
    return 0


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.stderr.write(__doc__)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
