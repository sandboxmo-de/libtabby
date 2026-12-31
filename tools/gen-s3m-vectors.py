# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic S3M test files of TESTPLAN-song-loaders 7.2 into tests/song/vectors/s3m/:
# for each case NAME, NAME.s3m and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-s3m-vectors.py tests/song/vectors/s3m
#
# Each file is a small S3M file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-s3m and SPEC-song, independently of the C
# code: the stored cells, their IT-rules form, the BASS cells, used channels and pans are
# computed in Python.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/s3m'


def u8(v):
    return struct.pack('<B', v & 0xFF)


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def sha(b):
    return hashlib.sha256(b).hexdigest()


EMPTY = sha(b'')

# ---------------------------------------------------------------------------------------------
# Building blocks

DEFAULT_SETTINGS = [0, 8, 1, 9] + [0xFF] * 28


def sample(type=1, filename=b'', length=0, loopbeg=0, loopend=0, vol=64, pack=0, flags=0,
           c2spd=8363, gp=0, name=b'', data=b'', adlib=bytes(12), para=None, memseg=None,
           ident=b'SCRS'):
    """a sample: its header fields, its data and optional parapointer overrides"""
    return dict(type=type, filename=filename, length=length, loopbeg=loopbeg, loopend=loopend,
                vol=vol, pack=pack, flags=flags, c2spd=c2spd, gp=gp, name=name, data=data,
                adlib=adlib, para=para, memseg=memseg, ident=ident)


def sample_header(s, memseg):
    h = u8(s['type']) + s['filename'].ljust(12, b'\0')[:12]
    h += u8(memseg >> 16) + u16(memseg & 0xFFFF)
    if s['type'] == 2:
        h += s['adlib']
    else:
        h += u32(s['length']) + u32(s['loopbeg']) + u32(s['loopend'])
    h += u8(s['vol']) + b'\0' + u8(s['pack']) + u8(s['flags']) + u32(s['c2spd']) + bytes(4)
    h += u16(s['gp']) + bytes(6) + s['name'].ljust(28, b'\0')[:28] + s['ident']
    assert len(h) == 80
    return h


def pack_rows(rows):
    """rows: up to 64 lists of entries (ch, note, ins, vol, cmd, par), None for a part that
    isn't there (note and instrument go together). Returns the packed data, without the
    2-byte length."""
    out = b''
    for r in range(64):
        for e in (rows[r] if r < len(rows) else []):
            ch, note, ins, vol, cmd, par = e
            mask = ch
            body = b''
            if note is not None:
                mask |= 0x20
                body += u8(note) + u8(ins or 0)
            if vol is not None:
                mask |= 0x40
                body += u8(vol)
            if cmd is not None:
                mask |= 0x80
                body += u8(cmd) + u8(par or 0)
            out += u8(mask) + body
        out += b'\0'
    return out


def pattern(rows=(), data=None, length=None, para=None):
    data = pack_rows(list(rows)) if data is None else data
    return dict(data=data, length=len(data) if length is None else length, para=para)


def s3m(name=b'test', orders=(0,), ordnum=None, insnum=None, patnum=None, flags=0, cwtv=0x1320,
        ffi=2, gv=64, is_=6, it=125, mv=0xB0, uc=0, dp=0, reserved=bytes(8), special=0,
        settings=None, pantable=None, samples=(), patterns=(), tail=b'', cut=None):
    """a whole file; patterns are dicts from pattern(), or None for parapointer 0"""
    settings = DEFAULT_SETTINGS if settings is None else list(settings) + [0xFF] * (32 - len(settings))
    ordnum = len(orders) if ordnum is None else ordnum
    insnum = len(samples) if insnum is None else insnum
    patnum = len(patterns) if patnum is None else patnum
    h = name.ljust(28, b'\0')[:28] + b'\x1a\x10\0\0'
    h += u16(ordnum) + u16(insnum) + u16(patnum) + u16(flags) + u16(cwtv) + u16(ffi) + b'SCRM'
    h += bytes([gv, is_, it, mv, uc, dp]) + reserved + u16(special) + bytes(settings)
    assert len(h) == 96
    h += bytes(list(orders))
    table_at = len(h)
    h += bytes(2 * insnum + 2 * patnum)
    if pantable is not None:
        h += bytes(pantable)
    body = bytearray(h)

    def place(blob):
        while len(body) % 16:
            body.append(0)
        at = len(body) // 16
        body.extend(blob)
        return at

    hdr_at = [None] * len(samples)
    for i, s in enumerate(samples):
        hdr_at[i] = place(bytes(80))
    data_at = [None] * len(samples)
    for i, s in enumerate(samples):
        data_at[i] = place(s['data']) if s['data'] else 0
    for i, s in enumerate(samples):
        memseg = data_at[i] if s['memseg'] is None else s['memseg']
        at = hdr_at[i] * 16
        body[at:at + 80] = sample_header(s, memseg)
    pat_at = []
    for p in patterns:
        if p is None:
            pat_at.append(0)
        else:
            pat_at.append(place(u16(p['length']) + p['data']))
    for i in range(insnum):
        para = hdr_at[i] if i < len(samples) else 0
        if i < len(samples) and samples[i]['para'] is not None:
            para = samples[i]['para']
        body[table_at + 2 * i:table_at + 2 * i + 2] = u16(para)
    for i in range(patnum):
        para = pat_at[i] if i < len(patterns) else 0
        if i < len(patterns) and patterns[i] is not None and patterns[i]['para'] is not None:
            para = patterns[i]['para']
        body[table_at + 2 * insnum + 2 * i:table_at + 2 * insnum + 2 * i + 2] = u16(para)
    body.extend(tail)
    out = bytes(body)
    return out if cut is None else out[:cut]


cases = []


def case(name, data, blocks):
    cases.append((name, data, blocks))


def all3(lines):
    return [('it', lines), ('bass20', lines), ('bass18', lines)]


def both(lines):
    return [('it', lines), ('bass20', lines)]


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

NOTE_NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']


def model_note(b, adlib, ruleset):
    """SPEC-load-s3m 4.2: 'none', 'off', 'cut', 'fade', 'ignored' or a 0-based note"""
    if b == 255:
        return 'none'
    if b == 254:
        return 'off' if adlib else 'cut'
    v = (b >> 4) * 12 + (b & 15) + 12
    if v >= 120:
        return 'fade' if ruleset == 'it' else 'ignored'
    return v


def note_text(n):
    return {'none': '...', 'off': '===', 'cut': '^^^', 'fade': '~~~', 'ignored': '***'}.get(n) or \
        '%s%d' % (NOTE_NAMES[n % 12], n // 12)


def stored_volume(v):
    if v is None or v == 255:
        return None
    if v <= 64:
        return ('v', v)
    if 128 <= v <= 192:
        return ('p', v - 128)
    return ('sv', v)


def stored_command(e, p):
    if e is None:
        return None
    if e == 3:
        return ('sC', p)
    if e == 22:
        return ('sV', p)
    if e == 24:
        return ('sX', p)
    if 1 <= e <= 26:
        return (chr(64 + e), p)
    if e == 28:
        return ('Z', p)
    return ('-', p)


def merge(entries, adlib_ch, ruleset):
    """the stored cells of one row: channel -> [note, ins, vol, fx]"""
    cells = {}
    for ch, note, ins, vol, cmd, par in entries:
        c = cells.setdefault(ch, ['none', 0, None, None])
        if note is not None:
            c[0] = model_note(note, ch in adlib_ch, ruleset)
            c[1] = ins or 0
        if vol is not None:
            c[2] = stored_volume(vol)
        if cmd is not None:
            c[3] = stored_command(cmd, par or 0)
    return cells


def slot(s):
    if s is None or s == ('-', 0):
        return '..'
    return '%s:%02x' % s


def stored_line(r, ch, c):
    if c[0] == 'none' and c[1] == 0 and slot(c[2]) == '..' and slot(c[3]) == '..':
        return '!%d %d *' % (r, ch)
    return '%d %d %s %03d %s %s .. ..' % (r, ch, note_text(c[0]), c[1], slot(c[2]), slot(c[3]))


def itr(c, setting, gus):
    """SPEC-load-s3m 6.1: (note, ins, vol, fx), vol and fx as (mnemonic, param) or None"""
    note, ins, vol, fx = c
    if vol and vol[0] == 'sv':
        vol = ('v', 64)
    if fx:
        t, p = fx
        if t == 'sC':
            fx = ('C', (p >> 4) * 10 + (p & 15))
        elif t == 'sV':
            fx = ('V', (2 * p) & 0xFF)
        elif t == 'sX':
            fx = ('S', 0x91) if p == 0xA4 else ('X', 0xFF) if p > 0x7F else ('X', 2 * p)
    if fx and fx[0] == 'S':
        r, t = fx[1], setting & 0x7F
        if r == 0xD0:
            return ('none', 0, None, None)
        if r == 0xC0:
            fx = None
        elif 0xA0 <= r <= 0xAF:
            if gus > 1 or t >= 16 or r >= 0xA8:
                fx = ('-', r)
            elif r >= 0xA4:
                fx = ('S', 0x88)
            elif r in (0xA0, 0xA2):
                fx = ('S', 0x8C if t & 8 else 0x83)
            else:
                fx = ('S', 0x83 if t & 8 else 0x8C)
    return (note, ins, vol, fx)


def itr_line(r, ch, c):
    note, ins, vol, fx = c
    if note == 'none' and ins == 0 and slot(vol) == '..' and slot(fx) == '..':
        return '!%d %d *' % (r, ch)
    return '%d %d %s %03d %s %s' % (r, ch, note_text(note), ins, slot(vol), slot(fx))


# BASS commands of IT letters (SPEC-song appendix A)
LETTER = {'A': 0x21, 'B': 0x0E, 'C': 0x10, 'D': 0x22, 'E': 0x23, 'F': 0x24, 'G': 0x06, 'H': 0x07,
          'I': 0x25, 'J': 0x03, 'M': 0x28, 'N': 0x29, 'O': 0x0C, 'P': 0x2A, 'Q': 0x26, 'R': 0x0A,
          'S': 0x2B, 'T': 0x2C, 'U': 0x27, 'V': 0x16, 'W': 0x2D, 'X': 0x0B, 'Y': 0x2E, 'Z': 0x2F}


# The volume bytes that are commands of an IT's volume column (SPEC-load-s3m 8.8, 1): first and last byte, the
# BASS command, and its parameter for each. The others above 64 do nothing, but for the pans.
GSPEEDS = (0, 1, 4, 8, 16, 32, 64, 96, 128, 255)
VOLUME_COMMANDS = ((65, 104, 0x30, range(40)), (105, 114, 0x31, range(10)), (115, 124, 0x32, range(10)),
                   (193, 202, 0x06, GSPEEDS), (203, 212, 0x07, range(10)))


def bass(c, dropped, dropfx, rule1x):
    """SPEC-load-s3m 8.5 and 8.8 on a stored cell: (note, ins, [(cmd, param)])"""
    note, ins, vol, fx = c
    if dropped:
        note, ins, vol = 'none', 0, None
    if dropfx:
        fx = None
    bn = {'none': 0, 'ignored': 0, 'cut': 254, 'off': 255, 'fade': 255}.get(note)
    if bn is None:
        bn = note + 1
    cmds = []
    if vol:
        # a pan is an X with 4 times as much; 0xFF is libtabby's own, for the surround of XA4
        if vol[0] == 'sv':
            cmds += [(cmd, params[vol[1] - lo]) for lo, hi, cmd, params in VOLUME_COMMANDS if lo <= vol[1] <= hi]
        elif vol[0] != 'p':
            cmds.append((0x0F, vol[1]))
        else:
            cmds.append((0xFF, 0) if vol[1] == 41 and not rule1x else (0x0B, min(vol[1] * 8, 255)))
    if fx and fx[0] != '-':
        t, p = fx
        if t == 'K':
            cmds += [(0x07, 0), (0x22, p)]
        elif t == 'L':
            cmds += [(0x06, 0), (0x22, p)]
        elif t == 'M' and p > 64:
            pass
        elif t == 'sC' or t == 'sV':
            cmds.append((LETTER[t[1]], p))
        elif t == 'sX':
            cmds.append((0xFF, 0) if p == 0xA4 and not rule1x else (0x0B, min(2 * p, 255)))
        else:
            cmds.append((LETTER[t], p))
    return bn, ins, cmds


def bass_line(r, ch, b):
    n, i, cmds = b
    if n == 0 and i == 0 and not cmds:
        return '!%d %d *' % (r, ch)
    return '%d %d %d %d' % (r, ch, n, i) + ''.join(' %d:%d' % x for x in cmds)


def one_pattern_case(name, rows, settings=None, gus_samples=(), extra=(), rulesets=('it', 'bass20'),
                     bass_lines=True, **kw):
    """a song with one pattern holding rows; the expectations cover [patterns], [derive it]
    and, for used channels, [derive bass]"""
    settings_full = (DEFAULT_SETTINGS if settings is None else
                     list(settings) + [0xFF] * (32 - len(settings)))
    adlib_ch = {c for c, s in enumerate(settings_full) if 16 <= (s & 0x7F) <= 24}
    gus = 0
    for g in gus_samples:
        gus |= g
    smp = [sample(type=0, gp=g) for g in gus_samples]
    f = s3m(settings=settings, patterns=[pattern(rows)], samples=smp, **kw)
    blocks = []
    for rs in rulesets:
        lines = ['[patterns]']
        stored = [merge(rows[r] if r < len(rows) else [], adlib_ch, rs) for r in range(64)]
        for r, cells in enumerate(stored):
            for ch in sorted(cells):
                lines.append(stored_line(r, ch, cells[ch]))
        lines.append('[derive it]')
        forms = [{ch: itr(c, settings_full[ch], gus) for ch, c in cells.items()} for cells in stored]
        for r, cells in enumerate(forms):
            for ch in sorted(cells):
                lines.append(itr_line(r, ch, cells[ch]))
        if bass_lines:
            rule1x = rs == 'bass18'
            used = set()
            for cells in stored:
                for ch, c in cells.items():
                    s = settings_full[ch]
                    if (c[0] != 'none' or c[1]) and s < 16:
                        used.add(ch)
                    if c[3] and c[3][0] != '-' and (s < 16 if rule1x else s != 255):
                        used.add(ch)
            lines.append('[derive bass]')
            for r, cells in enumerate(stored):
                for ch in sorted(cells):
                    if ch in used:
                        s = settings_full[ch]
                        lines.append(bass_line(r, ch, bass(cells[ch], s >= 16, rule1x and s >= 16, rule1x)))
                    else:
                        lines.append('!%d %d *' % (r, ch))
        blocks.append((rs, lines + list(extra)))
    case(name, f, blocks)


# ---------------------------------------------------------------------------------------------
# Header (7.2 items 1..7)

base = s3m(patterns=[pattern([])])
case('s00-minimal', base, [(rs, [
    '[load]', 'result ok', 'format s3m', '[profile]', 'source s3m', 'codepage cp437',
    's3mrule ' + ('1x' if rs == 'bass18' else '20'), 's3mnote ' + ('fade' if rs == 'it' else 'ignored'),
    '[song]', 'flags oldfx', 'speed 6', 'tempo 125', 'globalvol 128', 'mixvol 48',
    'raw 6 125 64 176', 'pansep 128', 'restart 0', 'created 1320',
    'facts 0000020000000000000000000000000000' + '00',
    '[orders]', 'length 1', '000 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255',
    '[patterns]', 'pattern 0 rows 64 width 0 *',
    '[channels]', '0 56 64 - 0 64 0', '1 200 64 - 0 64 8', '4 128 64 mute 0 64 255',
    '32 128 64 mute 0 64 0',
    '[derive it]', 'orders 1', 'pattern 0 rows 64 width 0 *',
    '[derive bass]', 'flags 0000000a', 'level 0', 'nch 0', 'channels 1',
    'speed 6', 'tempo 125', 'globalvol 64', 'separation 128', 'restart 0', 'orders 1',
    'chn 0 51 64 0 0 0', 'chn 1 204 64 0 0 0', 'chn 4 204 64 0 1 %d' % (1 if rs == 'bass18' else 0),
    'chn 32 0 0 0 0 0', 'samples 0', 'instruments 0',
    '[info]', 'warning s3m-double-entry 0', 'bassread s3m']) for rs in ('it', 'bass20', 'bass18')])

# 1: not S3M; 47, 50 and 52 bytes
case('s01-no-scrm', bytes(base[:44]) + b'SCRX' + base[48:], all3(['[load]', 'result unsupported']))
case('s01-47-bytes', base[:47], all3(['[load]', 'result unsupported']))
f = s3m(ordnum=1, gv=64, is_=6, it=40, mv=0x30, cut=50)
case('s01-50-bytes', f, all3(['[load]', 'result ok', '[song]', 'flags oldfx', 'speed 6', 'tempo 255',
                              'globalvol 128', 'mixvol 127', 'raw 6 255 64 255',
                              '[orders]', 'length 1', '000 255 *',
                              '[channels]', '0 56 64 - 0 64 0', '31 56 64 - 0 64 0']))
f = s3m(ordnum=1, gv=64, is_=6, it=40, mv=0x30, cut=52)
case('s01-52-bytes', f, all3(['[load]', 'result ok', '[song]', 'flags mono,oldfx', 'tempo 40',
                              'mixvol 48', 'raw 6 40 64 48']))

# 2: limits
f = s3m(orders=[0] * 256, patterns=[pattern([])])
case('s02-ordnum-256', f, all3(['[load]', 'result ok', '[orders]', 'length 256']))
f = s3m(orders=[0] * 257, patterns=[pattern([])])
case('s02-ordnum-257', f, all3(['[load]', 'result format-error']))
f = s3m(patterns=[None] * 239 + [pattern([[(0, 0x40, 1, None, None, None)]])])
case('s02-patnum-240', f, all3(['[load]', 'result ok', '[patterns]', 'pattern 239 rows 64 width 1 *']))
f = s3m(patterns=[None] * 241)
case('s02-patnum-241', f, all3(['[load]', 'result format-error']))
f = s3m(samples=[sample(type=0, name=b'n%d' % i) for i in range(255)], patterns=[pattern([])])
case('s02-insnum-255', f, all3(['[samples]', 'count 255', '[info]', 'warning limit-ignored 0']))
f = s3m(samples=[sample(type=0, name=b'n%d' % i) for i in range(256)], patterns=[pattern([])])
case('s02-insnum-256', f, all3(['[samples]', 'count 255', '[text]', 'smp 255 "n254" ""',
                                '[info]', 'warning limit-ignored 1']))

# 3: global volume, speed, tempo
for gv, is_, it in ((0, 0, 0), (64, 255, 32), (255, 1, 33)):
    f = s3m(gv=gv, is_=is_, it=it, patterns=[pattern([])])
    case('s03-gv%d-is%d-it%d' % (gv, is_, it), f, all3([
        '[song]', 'speed %d' % (6 if is_ == 0 else is_), 'tempo %d' % (125 if it <= 32 else it),
        'globalvol %d' % (gv * 2), 'raw %d %d %d 176' % (is_, it, gv),
        '[derive bass]', 'speed %d' % is_, 'tempo %d' % it, 'globalvol %d' % gv]))

# 4: mixing volume
f = s3m(mv=0x30, patterns=[pattern([])])
case('s04-mono', f, all3(['[song]', 'flags mono,oldfx', 'mixvol 48', '[derive bass]',
                          'chn 0 128 64 *', 'chn 1 128 64 *']))
for cwtv, mix in ((0x4000, 32 * 2274 // 4096), (0x4D32, 32 * 2274 // 4096), (0x4D33, 32)):
    f = s3m(mv=0xA0, cwtv=cwtv, settings=[0, 0x10], patterns=[pattern([])])
    case('s04-adlib-%04x' % cwtv, f, all3(['[song]', 'mixvol %d' % mix, 'created %04x' % cwtv]))
f = s3m(mv=0xA0, samples=[sample(type=0, gp=1), sample(type=1, gp=2, length=2, data=b'\x80\x80')],
        patterns=[pattern([])])
case('s04-gus', f, all3(['[song]', 'mixvol 48', 'facts 000002000000000000000000000000000300']))
f = s3m(mv=0xA0, samples=[sample(type=0, gp=1)], patterns=[pattern([])])
case('s04-gus-1', f, all3(['[song]', 'mixvol 32', 'facts 000002000000000000000000000000000100']))

# 5: channel settings
SETS = [0x00, 0x07, 0x08, 0x0F, 0x10, 0x18, 0x19, 0x7F, 0x80, 0x88, 0x90, 0xFF]


def setting_pan(s):
    t = s & 0x7F
    return 14 * 4 if t < 8 else 50 * 4 if t < 16 else 32 * 4


def setting_flags(s):
    t = s & 0x7F
    return 'mute' if (s & 0x80) or t > 24 else '-'


f = s3m(settings=SETS, patterns=[pattern([])])
lines = ['[channels]'] + ['%d %d 64 %s 0 64 %d' % (c, setting_pan(s), setting_flags(s), s)
                          for c, s in enumerate(SETS)]
blk = []
for rs in ('it', 'bass20', 'bass18'):
    bl = ['[derive bass]'] + ['chn %d %d 64 0 %d %d' % (c, 51 if (s & 0x7F) < 8 else 204, s >= 16,
                                                         1 if rs == 'bass18' and s >= 16 else 0)
                              for c, s in enumerate(SETS)]
    blk.append((rs, lines + bl))
case('s05-settings', f, blk)

# 6: the pan table
PAN = [0x00, 0x20, 0x2F, 0x3F, 0x10]
f = s3m(dp=0xFC, settings=[0] * 5, pantable=PAN + [0] * 27, patterns=[pattern([])])
lines = ['[channels]']
for c, b in enumerate(PAN):
    lines.append('%d %d 64 - %d 64 0' % (c, ((b & 15) * 4 + 2) * 4 if b & 0x20 else 56, b))
lines.append('[derive bass]')
for c, b in enumerate(PAN):
    lines.append('chn %d %d 64 *' % (c, (b & 15) * 17 if b & 0x20 else 51))
case('s06-pantable', f, all3(lines))
for cwtv in (0x1320, 0x1321):
    f = s3m(dp=0xFC, cwtv=cwtv, settings=[0x10], pantable=[0x2F] + [0] * 31, patterns=[pattern([])])
    case('s06-adlib-%04x' % cwtv, f, all3(['[channels]', '0 %d 64 - 47 64 16' % (248 if cwtv > 0x1320 else 128)]))
f = s3m(dp=0xFC, settings=[0] * 32, pantable=[0x21] * 10)
case('s06-table-cut', f, all3(['[channels]', '9 %d 64 - 33 64 0' % ((1 * 4 + 2) * 4),
                               '10 248 64 - 0 64 0', '31 248 64 - 0 64 0',
                               '[derive bass]', 'chn 9 17 *', 'chn 10 51 *']))

# 7: Ffi and sample encodings
pts8 = [0, 1, -1, 127, -128, 50]
pts16 = [0, 1000, -1000, 32767, -32768, 7]
for ffi in (1, 2):
    if ffi == 1:
        d8 = bytes(p & 0xFF for p in pts8)
        d16 = b''.join(struct.pack('<h', p) for p in pts16)
    else:
        d8 = bytes((p + 128) & 0xFF for p in pts8)
        d16 = b''.join(struct.pack('<H', (p + 32768) & 0xFFFF) for p in pts16)
    f = s3m(ffi=ffi, samples=[sample(length=6, data=d8), sample(length=6, flags=4, data=d16)],
            patterns=[pattern([])])
    case('s07-ffi-%d' % ffi, f, all3([
        '[samples]', 'smp 1 len 6 * data %s' % sha(bytes(p & 0xFF for p in pts8)),
        'smp 2 len 6 * flags 16bit * data %s' % sha(b''.join(struct.pack('<h', p) for p in pts16))]))

# ---------------------------------------------------------------------------------------------
# Samples (items 8..10)

f = s3m(samples=[sample(type=0, c2spd=1234, length=5), sample(type=1, length=2, data=b'\x81\x82', c2spd=0),
                 sample(type=2, c2spd=999, adlib=bytes(range(1, 13))), sample(type=2, c2spd=1000),
                 sample(type=2, c2spd=65535), sample(type=2, c2spd=65536),
                 sample(type=3, length=4, data=b'abcd'), sample(type=255, length=4, data=b'abcd'),
                 sample(type=1, length=2, data=b'\x80\x80', c2spd=0xFFFFFFFF)],
        patterns=[pattern([])])
lines = ['[samples]', 'count 9',
         'smp 1 len 0 loop 0 0 sus 0 0 tune hz:1234 vol 256 rawvol 64 gvol 64 * flags - vib sine 0 0 0 adlib - origin s3m data -',
         'smp 2 len 2 * tune hz:0 * data %s' % sha(b'\x01\x02'),
         'smp 3 len 1 * tune hz:8363 * flags adlib * adlib 0102030405060708090a0b0c origin s3m data %s' % sha(b'\0'),
         'smp 4 len 1 * tune hz:1000 *', 'smp 5 len 1 * tune hz:65535 *', 'smp 6 len 1 * tune hz:8363 *',
         'smp 7 len 0 * data -', 'smp 8 len 0 * data -',
         'smp 9 len 2 * tune hz:4294967295 *']
case('s08-types', f, [(rs, lines + ['[derive bass]', 'samples 9', 'smp 2 0 0 64 -1 64 0 0 0 0',
                                    'smp 3 8363 0 64 -1 64 0 0 0 0 silent', 'smp 9 -1 0 64 -1 64 0 0 0 0'])
                      for rs in ('it', 'bass20', 'bass18')])

f = s3m(samples=[sample(type=1, vol=v, length=1, data=b'\x80') for v in (0, 64, 65, 255)]
        + [sample(type=1, length=8, loopbeg=5, loopend=5, flags=1, data=bytes(8)),
           sample(type=1, length=8, loopbeg=2, loopend=20, flags=1, data=bytes(8)),
           sample(type=1, length=8, loopbeg=2, loopend=6, flags=0, data=bytes(8))],
        patterns=[pattern([])])
lines = ['[samples]']
for i, v in enumerate((0, 64, 65, 255)):
    lines.append('smp %d * vol %d rawvol %d *' % (i + 1, v * 4, v))
lines += ['smp 5 len 8 loop 0 0 sus 0 0 * flags - *', 'smp 6 len 8 loop 2 8 sus 0 0 * flags loop *',
          'smp 7 len 8 loop 2 6 sus 0 0 * flags - *', '[derive bass]']
for i, v in enumerate((0, 64, 65, 255)):
    lines.append('smp %d 8363 0 %d -1 64 0 0 0 0' % (i + 1, min(v, 64)))
# structure-only reads no data, so the loop fix-up doesn't run (SPEC-song 8.8)
case('s09-volume-loops', f, all3(lines) + [('it -s', [
    '[samples]', 'smp 1 len 1 * data -', 'smp 5 len 8 loop 5 5 sus 0 0 * flags loop *',
    'smp 6 len 8 loop 2 20 sus 0 0 * flags loop *'])])

# a data pointer past the end: the data is read from where the last header read stopped, which
# is byte 73 of the only header (SPEC-load-s3m 5.1), the last thing in the file before these bytes
data_after = bytes([0x80 + k for k in range(6)])
f = bytearray(s3m(samples=[sample(type=1, length=6, memseg=0x10000, data=b'')], patterns=[]))
hstart = len(f) - 80
f += data_after
case('s10-memseg-past-end', bytes(f), all3(['[samples]', 'smp 1 len 6 * data %s'
                                            % sha(bytes(b ^ 0x80 for b in f[hstart + 73:hstart + 79]))]))
# a header parapointer past the end: the header is read straight after the parapointer table
hdr = sample_header(sample(type=1, length=2, name=b'here'), 0)
f = s3m(samples=[sample(type=1, para=0xFFF0)], tail=b'', patterns=[])
f = f[:96 + 1 + 2] + hdr
case('s10-header-past-end', f, all3(['[samples]', 'count 1', 'smp 1 len 2 * data *', '[text]', 'smp 1 "here" ""']))
st8 = bytes([0x80 + k for k in (1, 2, 3, 4)]) + bytes([0x80 - k for k in (1, 2, 3, 4)])
st16 = b''.join(struct.pack('<H', 0x8000 + k * 256) for k in (1, 2, 3)) + \
    b''.join(struct.pack('<H', 0x8000 - k * 256) for k in (1, 2, 3))
f = s3m(samples=[sample(length=4, flags=2, data=st8), sample(length=3, flags=6, data=st16),
                 sample(length=2, pack=1, data=b'\x90\x70'), sample(length=2, pack=4, data=b'\x90\x70')],
        patterns=[pattern([])])
inter8 = bytes([(k) & 0xFF for p in zip((1, 2, 3, 4), (-1, -2, -3, -4)) for k in p])
inter16 = b''.join(struct.pack('<h', k * 256) for p in zip((1, 2, 3), (-1, -2, -3)) for k in p)
case('s10-stereo-pack', f, all3(['[samples]', 'smp 1 len 4 * flags stereo * data %s' % sha(inter8),
                                 'smp 2 len 3 * flags 16bit,stereo * data %s' % sha(inter16),
                                 'smp 3 len 2 * data %s' % sha(b'\x10\xf0'),
                                 'smp 4 len 2 * data %s' % sha(b'\x10\xf0')]))

# ---------------------------------------------------------------------------------------------
# Patterns (items 11..16)

# The end test runs only before each mask, so with a packed length of 3 the first cell is read
# whole and the row after it isn't.
rows = [[(0, 0x40, 1, 32, 1, 5)], [(1, 0x41, 2, None, None, None)]]
f = s3m(orders=[0, 1, 2, 3], patterns=[None, pattern(rows, length=0), pattern(rows, length=3),
                                       pattern(rows, length=200)])
case('s11-lengths', f, all3(['[patterns]', '!pattern 0 *', 'pattern 1 rows 64 width 0 *',
                             'pattern 2 rows 64 width 1 *', '0 0 C-5 001 v:20 A:05 .. ..',
                             'pattern 3 rows 64 width 2 *', '1 1 C#5 002 .. .. .. ..']))
# a mask byte at the very end of the file (every part it announces reads as 255), and a cell
# cut after its note byte
f = s3m(patterns=[pattern(data=b'\x00' + b'\xa1', length=400)])
case('s11-mask-at-end', f, [('it', ['[patterns]', '1 1 ... 255 .. -:ff .. ..', '[derive it]', '1 1 ... 255 .. -:ff']),
                            ('bass20', ['[patterns]', '1 1 ... 255 .. -:ff .. ..'])])
f = s3m(patterns=[pattern(data=b'\x00' + b'\xe1\x40', length=400)])
case('s11-cut-after-note', f, [('it', ['[patterns]', '1 1 C-5 255 .. -:ff .. ..', '[derive it]',
                                       '1 1 C-5 255 .. -:ff', '[info]', 'warning s3m-double-entry 0'])])

# 12: notes
NOTES = [0x00, 0x0B, 0x0C, 0x9B, 0x9C, 0xA0, 0xFE, 0xFF]
rows = [[(0, n, 1, None, None, None), (2, n, 1, None, None, None)] for n in NOTES]
one_pattern_case('s12-notes', rows, settings=[0, 8, 0x10], rulesets=('it', 'bass20', 'bass18'))
# a channel holding only out-of-range notes: used under the BASS rule sets, and under 1.x the
# first used channel
rows = [[(1, 0x9C, 0, None, None, None)], [(1, 0xA0, 0, None, None, None), (3, None, None, 40, None, None)]]
f = s3m(settings=[0, 0, 0, 0], patterns=[pattern(rows)])
case('s12-ignored-used', f, [
    ('it', ['[patterns]', '0 1 ~~~ 000 .. .. .. ..', '[derive bass]', 'nch 1', 'channels 2', 'chn 1 51 64 1 0 0']),
    ('bass20', ['[patterns]', '0 1 *** 000 .. .. .. ..', '[derive bass]', 'nch 1', 'channels 2',
                'chn 1 51 64 1 0 0', '!0 1 *']),
    ('bass18', ['[derive bass]', 'nch 1', 'channels 2', 'chn 1 51 64 1 0 0', '1 1 0 0 15:40'])])

# 13: volume bytes
VOLS = [0, 64, 65, 127, 128, 192, 193, 254, 255]
one_pattern_case('s13-volumes', [[(0, 0x40, 1, v, None, None)] for v in VOLS])
one_pattern_case('s13-volume-commands', [[(0, 0x40, 1, v, None, None)] for v in
                                         (74, 75, 84, 85, 94, 95, 104, 105, 114, 115, 124, 125, 194, 195, 202, 203,
                                          212, 213)], rulesets=('it', 'bass20', 'bass18'))

# 14: commands
rows = []
for e in [0] + list(range(1, 27)) + [27, 28, 29, 255]:
    for p in (0, 0x30, 0xFF):
        rows.append([(0, None, None, None, e, p)])
for start in range(0, len(rows), 64):
    one_pattern_case('s14-commands-%d' % (start // 64), rows[start:start + 64],
                     rulesets=('it', 'bass20', 'bass18'))
special = [(3, 0x0A), (3, 0x19), (3, 0xFF), (22, 0x40), (22, 0x80), (22, 0xFF),
           (24, 0x00), (24, 0x10), (24, 0x40), (24, 0x7F), (24, 0x80), (24, 0xA4)]
one_pattern_case('s14-cvx', [[(0, None, None, None, e, p)] for e, p in special],
                 rulesets=('it', 'bass20', 'bass18'))

# 15: SD0, SC0, SAx
rows = [[(0, 0x40, 1, 30, 19, 0xD0)], [(0, 0x40, 1, 30, 19, 0xC0)]]
one_pattern_case('s15-sd0-sc0', rows, rulesets=('it', 'bass20', 'bass18'))
sax = [[(c, None, None, None, 19, 0xA0 + x) for c in (0, 1, 2)] for x in range(16)]
one_pattern_case('s15-sax', sax, settings=[0x00, 0x08, 0x10], rulesets=('it', 'bass20', 'bass18'))
one_pattern_case('s15-sax-gus', sax, settings=[0x00, 0x08, 0x10], gus_samples=(2,))

# 16: two entries for one channel on a row
rows = [[(0, 0x40, 1, None, None, None), (0, None, None, None, 19, 0xD0)],
        [(0, None, None, None, 19, 0xD0), (0, 0x41, 2, None, None, None)]]
one_pattern_case('s16-double', rows, extra=['[info]', 'warning s3m-double-entry 2'])

# ---------------------------------------------------------------------------------------------
# BASS derivation (items 17, 18)

# notes only on an AdLib channel; effects only on a disabled channel; a PCM channel with
# volumes only before and after the first used channel
settings = [0, 0x10, 0x7F, 0, 0, 0]
rows = [[(1, 0x40, 1, None, None, None), (2, None, None, None, 1, 6),
         (0, None, None, 10, None, None), (4, 0x40, 1, None, None, None),
         (3, None, None, 20, None, None), (5, None, None, 30, None, None)]]
f = s3m(settings=settings, patterns=[pattern(rows)])
case('s17-used', f, [
    ('bass20', ['[derive bass]', 'nch 2', 'channels 5', 'chn 0 51 64 0 0 0', 'chn 1 204 64 0 1 0',
                'chn 2 204 64 1 1 0', 'chn 4 51 64 1 0 0', '0 2 0 0 33:6', '0 4 61 1', '!0 1 *', '!0 0 *']),
    ('bass18', ['[derive bass]', 'nch 1', 'channels 5', 'chn 2 204 64 0 1 1', 'chn 4 51 64 1 0 0',
                '0 4 61 1 15:30', '!0 2 *'])])
# channels that hold only an SC0, only an SA0 and only a note with SD0 count as used (8.8)
one_pattern_case('s17-used-special', [[(0, 0x40, 1, None, None, None), (1, None, None, None, 19, 0xC0),
                                       (2, None, None, None, 19, 0xA0), (3, 0x40, 1, None, 19, 0xD0)]],
                 settings=[0, 1, 2, 3, 4], rulesets=('it', 'bass20', 'bass18'), extra=['nch 4', 'channels 4'])
f = s3m(orders=[5, 200, 255], patterns=[pattern([])])
case('s17-orders-fallback', f, all3(['[orders]', 'length 3', '005 200 255 *', '[derive bass]', 'orders 1',
                                     '000 200 255 *']))

# blank patterns after the last one with cells, stored and with parapointer 0, count under both
# rules (SPEC-player-bass 6.10); 1.x also counts orders past the pattern count
f = s3m(orders=[0, 1, 2, 3], patterns=[pattern([[(0, 0x40, 1, None, None, None)]]), pattern([]), None],
        patnum=3)
case('s17-blank', f, [(rs, ['[derive bass]', 'orders %d' % n, 'patterns 3', 'pattern 1 rows 64', 'pattern 2 rows 64',
                            '!pattern 3 *']) for rs, n in (('it', 3), ('bass20', 3), ('bass18', 4))])

for flags, cwtv, bits in ((0x10, 0x1320, 0x1a), (0x40, 0x1320, 0x0e), (0, 0x1300, 0x0e)):
    f = s3m(flags=flags, cwtv=cwtv, patterns=[pattern([])])
    case('s18-flags-%02x-%04x' % (flags, cwtv), f, all3(['[derive bass]', 'flags %08x' % bits]))

# files shorter than 96 bytes still load, but the BASS player refuses them under every rule set
# (SPEC-load-s3m 8.1); 96 bytes is enough
f = s3m(patterns=[])
for n in (80, 95, 96):
    case('s19-length-%d' % n, f[:n], all3(['[load]', 'result ok', '[derive bass]',
                                           'unavailable' if n < 96 else 'flags *']))

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.s3m'), 'wb') as fh:
        fh.write(data)
    with open(os.path.join(OUT, name + '.expect'), 'w', encoding='utf-8', newline='\n') as fh:
        for rs, lines in blocks:
            fh.write('@ %s\n' % rs)
            for line in lines:
                fh.write(line + '\n')
    manifest.append('%s %s' % (name, sha(data)))
with open(os.path.join(OUT, 'MANIFEST'), 'w', newline='\n') as fh:
    fh.write('\n'.join(manifest) + '\n')
print('%d cases' % len(cases))
