#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""Qt 4 .qm reader/writer: replace one translation without lconvert/lrelease (spec 60 section 5).

    qm_patch.py <in.qm> <out.qm> <source-or-context-id> <new text>
    qm_patch.py --dump <in.qm>
Runs on Python 3 (the Mac) and on the head unit's Python 2.6, which the Apps installer will use to
patch the unit's own files (SPLIT_PLAN.md B1; checked on the car by Excursion 24).

Example (the "Apps" tile label, docs/29 section 4):
    qm_patch.py DHAVN_AppHomeScreen_en.qm out.qm STR_HOME_XMDATA Apps

File format (measured on the four shipped DHAVN_AppHomeScreen_*.qm, matches Qt 4 qtranslator.cpp):
  * 16-byte magic 3CB86418CAEF9C95CD211CBF60A1BDDD
  * sections: tag byte, u32 BE length, data. 0x42 hashes (pairs u32 hash, u32 offset into the
    message block, sorted by hash), 0x69 messages, 0x2f contexts, 0x88 numerus rules (others kept
    as raw bytes, in order)
  * message record = tagged fields until 0x01 (end): 0x03 translation (u32 byte length + UTF-16BE;
    0xffffffff = null), 0x06 source text (u32 + bytes), 0x07 context (u32 + bytes), 0x08 comment
    (u32 + bytes), 0x05 obsolete hash (u32), 0x02/0x04 obsolete 16-bit source/context (u32 + bytes),
    0x09 obsolete2 (no data). NOTE: spec 60 lists 0x08 = source and 0x06 = comment; the files and
    Qt's enum say 0x06 = source, 0x08 = comment (the shipped record reads 03 .. 08 len 0, 06
    "STR_HOME_XMDATA", 07 "main", 01).
The hash is computed from source text + comment, not from the translation, so changing a
translation only changes the message offsets: the hash table is rewritten with the new offsets.
A message matches <id> when its source text or its context equals <id> (the label ids in these
files are source texts in context "main"). Exactly one message must match, otherwise nothing is
written (exit 1).
"""
import binascii
import os
import struct
import sys

MAGIC = binascii.unhexlify(b'3CB86418CAEF9C95CD211CBF60A1BDDD')
SEC_HASHES, SEC_MESSAGES, SEC_CONTEXTS, SEC_NUMERUS = 0x42, 0x69, 0x2f, 0x88
T_END, T_SRC16, T_TRANS, T_CTX16, T_OBS1, T_SRC, T_CTX, T_COMMENT, T_OBS2 = 1, 2, 3, 4, 5, 6, 7, 8, 9


class QmError(Exception):
    pass


class Message(object):
    """One message record: fields = [(tag, raw payload bytes)] in file order (end tag not stored).
    Raw payloads are kept so an unchanged message serialises byte for byte."""

    def __init__(self, offset, fields):
        self.offset = offset
        self.fields = fields

    def get(self, tag):
        for t, raw in self.fields:
            if t == tag:
                return raw
        return None

    def text(self, tag):
        raw = self.get(tag)
        if raw is None:
            return None
        if tag == T_TRANS:
            return None if raw == b'\xff\xff\xff\xff' else raw[4:].decode('utf-16-be')
        return raw[4:].decode('utf-8', 'replace')

    def serialize(self):
        out = bytearray()
        for t, raw in self.fields:
            out.append(t)
            out += raw
        out.append(T_END)
        return bytes(out)


def _u32(d, p):
    if p + 4 > len(d):
        raise QmError('truncated u32 at %d' % p)
    return struct.unpack('>I', bytes(d[p:p + 4]))[0]


def parse_messages(block):
    """bytes -> [Message]. Validates every length against the block."""
    block = bytearray(block)               # indexing gives ints on Python 2.6 and 3 alike
    msgs = []
    p = 0
    while p < len(block):
        start = p
        fields = []
        while True:
            if p >= len(block):
                raise QmError('message at %d has no end tag' % start)
            t = block[p]
            p += 1
            if t == T_END:
                break
            if t in (T_TRANS, T_SRC, T_CTX, T_COMMENT, T_SRC16, T_CTX16):
                n = _u32(block, p)
                ln = 0 if (t == T_TRANS and n == 0xffffffff) else n
                if p + 4 + ln > len(block):
                    raise QmError('field 0x%02x at %d overruns the block' % (t, p - 1))
                if t == T_TRANS and ln % 2:
                    raise QmError('odd UTF-16 length at %d' % (p - 1))
                fields.append((t, bytes(block[p:p + 4 + ln])))
                p += 4 + ln
            elif t == T_OBS1:
                fields.append((t, bytes(block[p:p + 4])))
                p += 4
            elif t == T_OBS2:
                fields.append((t, b''))
            else:
                raise QmError('unknown message tag 0x%02x at %d' % (t, p - 1))
        msgs.append(Message(start, fields))
    return msgs


class QmFile(object):
    def __init__(self, data):
        data = bytearray(data)
        if bytes(data[:16]) != MAGIC:
            raise QmError('bad magic')
        self.sections = []           # [(tag, bytes)] in file order
        p = 16
        while p < len(data):
            if p + 5 > len(data):
                raise QmError('truncated section header at %d' % p)
            t = data[p]
            n = _u32(data, p + 1)
            if p + 5 + n > len(data):
                raise QmError('section 0x%02x overruns the file' % t)
            self.sections.append((t, bytes(data[p + 5:p + 5 + n])))
            p += 5 + n
        tags = [t for t, _ in self.sections]
        if SEC_MESSAGES not in tags or SEC_HASHES not in tags:
            raise QmError('hash or message section missing')
        self.messages = parse_messages(self._sec(SEC_MESSAGES))
        hb = self._sec(SEC_HASHES)
        if len(hb) % 8:
            raise QmError('hash section length %d not a multiple of 8' % len(hb))
        self.hashes = [struct.unpack('>II', bytes(hb[i:i + 8])) for i in range(0, len(hb), 8)]
        offs = set(m.offset for m in self.messages)
        for h, o in self.hashes:
            if o not in offs:
                raise QmError('hash 0x%08x points to %d, not a message start' % (h, o))

    def _sec(self, tag):
        for t, d in self.sections:
            if t == tag:
                return d
        return None

    def find(self, ident):
        return [m for m in self.messages if ident in (m.text(T_SRC), m.text(T_CTX))]

    def set_translation(self, msg, text):
        raw = _unicode(text).encode('utf-16-be')
        new = struct.pack('>I', len(raw)) + raw
        for i, (t, _) in enumerate(msg.fields):
            if t == T_TRANS:
                msg.fields[i] = (T_TRANS, new)
                return
        msg.fields.insert(0, (T_TRANS, new))

    def serialize(self):
        block = bytearray()
        remap = {}
        for m in self.messages:
            remap[m.offset] = len(block)
            block += m.serialize()
        hb = b''.join([struct.pack('>II', h, remap[o]) for h, o in self.hashes])
        out = bytearray(MAGIC)
        for t, d in self.sections:
            if t == SEC_MESSAGES:
                d = bytes(block)
            elif t == SEC_HASHES:
                d = hb
            out.append(t)
            out += struct.pack('>I', len(d)) + d
        return bytes(out)


def _unicode(s):
    """argv text is bytes on Python 2: read it as UTF-8."""
    if isinstance(s, bytes) and not isinstance(s, str):      # Python 3 bytes
        return s.decode('utf-8')
    if not isinstance(s, type(u'')):                        # Python 2 str
        return s.decode('utf-8')
    return s


def patch(data, ident, text):
    """bytes -> bytes with the translation of the one message matching ident replaced."""
    q = QmFile(data)
    hits = q.find(ident)
    if len(hits) != 1:
        raise QmError('%d messages match %r (need exactly 1)' % (len(hits), ident))
    q.set_translation(hits[0], text)
    out = q.serialize()
    q2 = QmFile(out)                          # re-parse what we wrote: it must be valid and say text
    got = [m.text(T_TRANS) for m in q2.find(ident)]
    if got != [_unicode(text)]:
        raise QmError('re-read gave %r' % (got,))
    return out


def dump(data):
    q = QmFile(data)
    for t, d in q.sections:
        print('section 0x%02x %d bytes' % (t, len(d)))
    for m in q.messages:
        print('%6d ctx=%r src=%r tr=%r' % (m.offset, m.text(T_CTX), m.text(T_SRC), m.text(T_TRANS)))


def main(argv):
    if len(argv) == 2 and argv[0] == '--dump':
        dump(open(argv[1], 'rb').read())
        return 0
    if len(argv) != 4:
        sys.stderr.write(__doc__)
        return 2
    src, dst, ident, text = argv
    try:
        out = patch(open(src, 'rb').read(), ident, text)
    except QmError as e:
        sys.stderr.write('qm_patch: %s: %s\n' % (src, e))
        return 1
    tmp = dst + '.tmp'
    f = open(tmp, 'wb')
    try:
        f.write(out)
        f.flush()
        os.fsync(f.fileno())
    finally:
        f.close()
    os.rename(tmp, dst)                     # atomic over an existing dst on POSIX (no os.replace on 2.6)
    print('qm_patch: %s -> %s (%s = %r, %d bytes)' % (src, dst, ident, text, len(out)))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
