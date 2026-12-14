# -*- coding: utf-8 -*-
"""Excursion 18: the instruction band (head unit, Python 2.6 + PyGTK). docs/44 section 1.

    x18_strip.py <message-file> [live-file] [stop-file] [done-file]

Every screen of this card except the closing touch questions is this band: 1280 x 88 px at the very
top of the front display, over dhavn_wm's 93 px status bar and nothing else. AppNavi's own controls
(compass / volume / zoom column on the left, Menu / search / street bar at the bottom, the map in the
middle; excursion 13 car screenshot) stay uncovered and touchable while the owner enters a
destination. The window never grabs: a tap outside it goes to AppNavi.

    line 1 of <message-file>   the instruction (Sans Bold 22: about 29 px)
    lines 2+                   step / countdown / result, joined on one line (Sans Bold 16)
    <live-file>                appended to line 2 in green ("Arrows seen: 3")
Line 2 starting with "OK" turns the band green, with "No response" amber. HIDE hides the band (while a
screenshot is taken); QUIT or a missing file ends it. [stop-file]: a STOP button on the right edge
that writes the file. [done-file] (Excursion 22): a green DONE button, shown only while the message
file has a line '[DONE]' (that line is not shown); a touch writes the done file. Text too long for
the band is cut with an ellipsis, never wraps or widens it.
"""
import sys

W, H = 1280, 88          # H < 93: dhavn_wm's top bar (docs/32, docs/30), never AppNavi's area
STOP_W = 110
DONE_W = 130
DONE_MARK = '[DONE]'
TONES = {'ok': (0x1a00, 0x7300, 0x2e00), 'warn': (0x9e00, 0x7300, 0x0d00), 'dark': (0x1010, 0x1818, 0x2020)}


def parse(text):
    """-> ('quit'|'hide'|'show', line1, line2, tone)"""
    lines = [l.strip() for l in (text or '').replace('\r', '').split('\n') if l.strip() != DONE_MARK]
    while lines and not lines[-1]:
        lines.pop()
    if not lines or lines[0] == 'QUIT':
        return 'quit', '', '', 'dark'
    if lines[0] == 'HIDE':
        return 'hide', '', '', 'dark'
    sub = '   '.join([l for l in lines[1:] if l])
    tone = 'dark'
    if sub.startswith('OK'):
        tone = 'ok'
    elif sub.startswith('No response'):
        tone = 'warn'
    return 'show', lines[0], sub, tone


def wants_done(text):
    """True when the message asks for the DONE button (a line '[DONE]')."""
    return DONE_MARK in [l.strip() for l in (text or '').replace('\r', '').split('\n')]


def read(path):
    if not path:
        return ''
    try:
        f = open(path)
        t = f.read()
        f.close()
        return t
    except IOError:
        return None


def main(msg_path, live_path, stop_path, done_path=''):
    import gtk
    import gobject
    import glib
    import pango

    win = gtk.Window(gtk.WINDOW_POPUP)
    win.set_size_request(W, H)
    win.set_default_size(W, H)
    win.move(0, 0)               # front display = top-left 1280x720 of the 1280x1440 X screen
    row = gtk.HBox(False, 8)
    row.set_border_width(5)
    win.add(row)
    box = gtk.VBox(False, 0)
    row.pack_start(box, True, True, 0)
    text_w = W - 20 - (STOP_W + 8 if stop_path else 0) - (DONE_W + 8 if done_path else 0)
    labels = [gtk.Label(), gtk.Label()]
    for lab in labels:
        lab.set_alignment(0.0, 0.5)
        lab.set_size_request(text_w, -1)
        lab.set_ellipsize(pango.ELLIPSIZE_END)
        box.pack_start(lab, True, True, 0)
    if stop_path:
        btn = gtk.Button()
        bl = gtk.Label()
        bl.set_markup('<span font_desc="Sans Bold 18" color="#FFFFFF">STOP</span>')
        btn.add(bl)
        btn.modify_bg(gtk.STATE_NORMAL, gtk.gdk.Color(0x9900, 0x1f00, 0x1f00))
        btn.set_size_request(STOP_W, H - 12)

        def on_stop(_w):
            try:
                f = open(stop_path, 'w')
                f.write('strip_stop\n')
                f.close()
            except IOError:
                pass
        btn.connect('clicked', on_stop)
        row.pack_end(btn, False, False, 0)
    done_btn = None
    if done_path:
        done_btn = gtk.Button()
        dl = gtk.Label()
        dl.set_markup('<span font_desc="Sans Bold 18" color="#FFFFFF">DONE</span>')
        done_btn.add(dl)
        done_btn.modify_bg(gtk.STATE_NORMAL, gtk.gdk.Color(0x1a00, 0x7300, 0x2e00))
        done_btn.set_size_request(DONE_W, H - 12)

        def on_done(_w):
            try:
                f = open(done_path, 'w')
                f.write('strip_done\n')
                f.close()
            except IOError:
                pass
        done_btn.connect('clicked', on_done)
        row.pack_end(done_btn, False, False, 0)
    last = [None]
    esc = glib.markup_escape_text

    def tick():
        text = read(msg_path)
        if text is None:
            gtk.main_quit()
            return False
        what, l1, l2, tone = parse(text)
        if what == 'quit':
            gtk.main_quit()
            return False
        if what == 'hide':
            if last[0] != 'hide':
                last[0] = 'hide'
                win.hide()
            return True
        live = (read(live_path) or '').strip()
        show_done = done_btn is not None and wants_done(text)
        key = (l1, l2, tone, live, show_done)
        if key != last[0]:
            last[0] = key
            win.modify_bg(gtk.STATE_NORMAL, gtk.gdk.Color(*TONES[tone]))
            labels[0].set_markup('<span font_desc="Sans Bold 22" color="#00E5FF">%s</span>' % esc(l1))
            m = '<span font_desc="Sans Bold 16" color="#FFFFFF">%s</span>' % esc(l2)
            if live:
                m += '<span font_desc="Sans 15" color="#C5E1A5">%s%s</span>' % ('      ' if l2 else '', esc(live))
            labels[1].set_markup(m)
            win.show_all()
            if done_btn is not None and not show_done:
                done_btn.hide()
            win.resize(W, H)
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
    sys.exit(main(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else '',
                  sys.argv[3] if len(sys.argv) > 3 else '', sys.argv[4] if len(sys.argv) > 4 else ''))
