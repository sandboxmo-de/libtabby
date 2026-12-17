# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic XM test files of TESTPLAN-song-loaders 6.2 into tests/song/vectors/xm/:
# for each case NAME, NAME.xm and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-xm-vectors.py tests/song/vectors/xm
#
# Each file is a small XM file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-xm and SPEC-song, independently of the C
# code: the cell conversion of SPEC-load-xm 10, the envelope fix-ups, the auto-vibrato sweep,
# the C5 speeds, the BASS cells and tunes and the edge records are computed in Python.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import math
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/xm'


def u8(v):
    return struct.pack('<B', v & 0xFF)


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def f32(x):
    return struct.unpack('<f', struct.pack('<f', x))[0]


# ---------------------------------------------------------------------------------------------
# Building blocks

def pack_cells(rows, channels):
    """rows: list of rows, each a dict channel -> (note, ins, vol, eff, par); missing fields 0.
    Every cell is written in the packed form, an empty one as the single byte 0x80."""
    out = b''
    for row in rows:
        for c in range(channels):
            cell = row.get(c) if row else None
            if not cell:
                out += b'\x80'
                continue
            mask = 0x80
            body = b''
            for bit, v in enumerate(cell):
                if v:
                    mask |= 1 << bit
                    body += u8(v)
            out += u8(mask) + body
    return out


def pattern(rows=64, data=b'', hlen=9, ptype=0, version=0x0104, nrows=None, size=None):
    """A pattern header and its packed data; nrows overrides the stored row count, size the
    stored packed size"""
    n = len(data) if size is None else size
    if version == 0x0102:
        h = u32(hlen - 1) + u8(ptype) + u8((rows if nrows is None else nrows) - 1) + u16(n)
        pad = hlen - 1 - 8
    else:
        h = u32(hlen) + u8(ptype) + u16(rows if nrows is None else nrows) + u16(n)
        pad = hlen - 9
    if pad > 0:
        h += bytes(pad)
    return h + data


def delta8(points):
    out, prev = b'', 0
    for p in points:
        out += u8(p - prev)
        prev = p
    return out


def delta16(points):
    out, prev = b'', 0
    for p in points:
        out += u16(p - prev)
        prev = p
    return out


def sample_header(length=0, ls=0, ll=0, vol=64, fine=0, type=0, pan=128, rel=0, res=0, name=b''):
    return (u32(length) + u32(ls) + u32(ll) + u8(vol) + u8(fine) + u8(type) + u8(pan) + u8(rel)
            + u8(res) + name.ljust(22, b'\0')[:22])


def instrument(name=b'', type=0, samples=(), keymap=None, venv=(), penv=(), vcount=0, pcount=0,
               vsus=0, vls=0, vle=0, psus=0, pls=0, ple=0, vtype=0, ptype=0, vib=(0, 0, 0, 0),
               fade=0, midi=(0, 0, 0, 0), mute=0, size=None, written=None, shsize=40, nsamples=None):
    """samples: list of (header bytes, data bytes). venv and penv: up to 12 (tick, value)
    points. size is the stored instrument size, written how many header bytes the file holds
    (by default the size). Returns (header bytes, list of sample headers, list of sample
    data)."""
    m = len(samples) if nsamples is None else nsamples
    if size is None:
        size = 263 if m else 29
    if written is None:
        written = size
    h = u32(size) + name.ljust(22, b'\0')[:22] + u8(type) + u16(m) + u32(shsize)
    km = keymap if keymap is not None else [0] * 96
    h += bytes(km)
    for env in (venv, penv):
        pts = list(env) + [(0, 0)] * (12 - len(env))
        for t, v in pts:
            h += u16(t) + u16(v)
    h += bytes([vcount, pcount, vsus, vls, vle, psus, pls, ple, vtype, ptype])
    h += bytes(list(vib)) + u16(fade)
    h += u8(midi[0]) + u8(midi[1]) + u16(midi[2]) + u16(midi[3]) + u8(mute)
    h = h.ljust(written, b'\0')[:written]
    return (h, [s[0] for s in samples], [s[1] for s in samples])


def xm(name=b'test', tracker=b'FastTracker II', version=0x0104, hsize=276, songlen=None,
       restart=0, channels=4, patnum=None, insnum=None, flags=1, tempo=6, bpm=125, orders=(0,),
       patterns=(), instruments=(), after=b'', ident=b'Extended Module: ', b37=0x1A):
    songlen = len(orders) if songlen is None else songlen
    patnum = len(patterns) if patnum is None else patnum
    insnum = len(instruments) if insnum is None else insnum
    h = ident + name.ljust(20, b'\0')[:20] + u8(b37) + tracker.ljust(20, b'\0')[:20] + u16(version)
    h += u32(hsize) + u16(songlen) + u16(restart) + u16(channels) + u16(patnum) + u16(insnum)
    h += u16(flags) + u16(tempo) + u16(bpm)
    h += bytes(list(orders)).ljust(256, b'\0')[:max(0, hsize - 20)]
    pats = b''.join(patterns)
    inss = b''
    data = b''
    for ih, shs, sds in instruments:
        if version == 0x0104:
            inss += ih + b''.join(shs) + b''.join(sds)
        else:
            inss += ih + b''.join(shs)
            data += b''.join(sds)
    if version == 0x0104:
        return h + pats + inss + after
    return h + inss + pats + data + after


cases = []


def case(name, data, blocks):
    cases.append((name, data, blocks))


def both(lines):
    """the same lines under it and bass20"""
    return [('it', lines), ('bass20', lines)]


def it_only(lines):
    return [('it', lines)]


# ---------------------------------------------------------------------------------------------
# The spec's arithmetic in Python

def c5speed(rel, fine):
    return int(math.trunc(8363.0 * math.pow(2.0, (rel * 128 + fine) / 1536.0))) & 0xFFFFFFFF


def bass_tune(fine):
    return ((fine & 0xF8) ^ 0x80) & 0xFF


def s8(v):
    v &= 0xFF
    return v - 256 if v >= 128 else v


NOTE_NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']


def note_text(n):
    """a model note (1..120 C-0..B-9, 'off', None) as the dump prints it"""
    if n is None:
        return '...'
    if n == 'off':
        return '==='
    return '%s%d' % (NOTE_NAMES[(n - 1) % 12], (n - 1) // 12)


def stored(n, i, v, e, q):
    """SPEC-load-xm 4.2: the stored cell as (note, ins, (vt, vp), (et, ep)), vt and et mnemonics"""
    note = n + 12 if 1 <= n <= 96 else ('off' if n == 97 else None)
    vol = None
    if 0x10 <= v <= 0x50:
        vol = ('xv', v - 0x10)
    elif v >= 0x60:
        vol = (['xd', 'xu', 'xfd', 'xfu', 'xs', 'xh', 'xp', 'xl', 'xr', 'xg'][(v >> 4) - 6], v & 15)
    eff = None if (e == 0 and q == 0) else ('x%02x' % e, q)
    return note, i, vol, eff


def slot(s):
    return '..' if s is None else '%s:%02x' % s


def stored_line(row, ch, n, i, v, e, q):
    """the [patterns] line, or a pattern that no line of the row and channel matches"""
    note, ins, vol, eff = stored(n, i, v, e, q)
    if note is None and ins == 0 and vol is None and eff is None:
        return '!%d %d *' % (row, ch)
    return '%d %d %s %03d %s %s .. ..' % (row, ch, note_text(note), ins, slot(vol), slot(eff))


# IT-rules conversion, SPEC-load-xm 10.2 to 10.5. Commands are (name, param) with IT letters,
# '!' set volume, '#k' key off, '#l' envelope position and None for none.

def xm_effect(e, q):
    x, y = q >> 4, q & 15
    if e == 14 and q == 0x90:
        return (None, 0)
    m = {1: 'F', 2: 'E', 3: 'G', 4: 'H', 7: 'R', 8: 'X', 9: 'O', 11: 'B', 22: 'M', 23: 'N',
         27: 'Q', 29: 'I', 34: 'Y', 35: 'Z'}
    if e in m:
        return (m[e], q)
    if e == 0:
        return ('J', q) if q else (None, q)
    if e in (5, 6):
        return ('L' if e == 5 else 'K', q & 0xF0 if q & 0xF0 else q)
    if e == 10:
        p = q & 0xF0 if q & 0xF0 else q & 0x0F
        p = {0xF0: 0xE0, 0x0F: 0x0E}.get(p, p)
        return ('D', p)
    if e == 12:
        return ('!', q)
    if e == 13:
        return ('C', (x * 10 + y) & 0xFF)
    if e == 14:
        t = {1: ('F', 0xF0 | y), 2: ('E', 0xF0 | y), 3: ('S', 0x10 | y), 4: ('S', 0x30 | y),
             5: ('S', 0x20 | y), 6: ('S', 0xB0 | y), 7: ('S', 0x40 | y), 9: ('Q', y),
             10: ('D', (y * 16) | 15 if y else 0), 11: ('D', 0xF0 | min(y, 14) if y else 0)}
        return t.get(x, ('S', q))
    if e == 15:
        return ('A' if q < 0x20 else 'T', q)
    if e == 16:
        return ('V', min(q * 2, 0x80))
    if e == 17:
        return ('W', min((q & 0xF0) * 2, 0xF0) | min((q & 15) * 2, 15))
    if e == 20:
        return ('#k', q)
    if e == 21:
        return ('#l', q)
    if e == 25:
        return ('P', q >> 4 if q & 0xF0 else (q & 15) * 16)
    if e == 33:
        if x == 1:
            return ('F', 0xE0 | y)
        if x == 2:
            return ('E', 0xE0 | y)
        if x in (5, 6, 7, 9, 10):
            return ('S', q)
        return (None, 0)
    return (None, q)


def xm_volume(v):
    if 0x10 <= v <= 0x50:
        return ('!', v - 0x10)
    if v < 0x60:
        return (None, 0)
    k, x = v >> 4, v & 15
    if k == 6:
        return ('D', x) if x else (None, 0)
    if k == 7:
        return ('D', x * 16) if x else (None, 0)
    if k == 8:
        return ('D', 0xFE if x == 15 else 0xF0 | x) if x else (None, 0)
    if k == 9:
        return ('D', x * 16 + 15) if x else (None, 0)
    if k == 10:
        return ('H', x * 16)
    if k == 11:
        return ('H', x)
    if k == 12:
        return ('S', 0x80 | x)
    if k == 13:
        return ('P', x * 16) if x else ('S', 0x80)
    if k == 14:
        return ('P', x) if x else (None, 0)
    return ('G', x * 16)


SPEEDS = [0, 1, 4, 8, 16, 32, 64, 96, 128, 255]


def fit(col, forced):
    """returns (ok, volume command, the column afterwards)"""
    c, p = col
    if c is None:
        return True, ('-', p), col
    if c == '!':
        return True, ('v', min(p, 64)), col
    if c in ('F', 'E'):
        if not forced and (p & 3 or p > 39):
            return False, None, col
        return True, ('f' if c == 'F' else 'e', min(p // 4, 9)), col
    if c == 'G':
        if p >= 0xF0:
            return True, ('g', 9), col
        for i, s in enumerate(SPEEDS):
            if (s >= p) if forced else (s == p):
                return True, ('g', i), col
        return False, None, col
    if c == 'H':
        d, s = p & 15, p & 0xF0
        if not forced and s and d:
            return False, None, col
        if s:
            return (True, ('$', 9), col) if forced else (False, None, col)
        if d or forced:
            if not forced and d > 9:
                return False, None, col
            return True, ('h', min(d, 9)), col
        return False, None, col
    if c == 'U':
        if not forced and p:
            return False, None, col
        return True, ('h', 0), col
    if c == 'X':
        return True, ('p', min(64, p * 64 // 255)), col
    if c == 'D':
        if p == 0:
            return False, None, col
        if p & 15 == 0:
            t, v = 'c', p >> 4
        elif p & 0xF0 == 0:
            t, v = 'd', p
        elif p & 15 == 15:
            t, v = 'a', p >> 4
        elif p & 0xF0 == 0xF0:
            t, v = 'b', p & 15
        else:
            return False, None, col
        if not forced and v > 9:
            return False, None, col
        return True, (t, min(v, 9)), col
    if c == 'S':
        if p >> 4 == 8:
            x = p & 15
            return True, ('p', ((x * 16 + x) + 2) >> 2), col
        if p >> 4 in (0, 1, 2, 15):
            return (True, ('-', 0), col) if forced else (False, None, col)
        return False, None, col
    if c == 'P':
        if p & 0xF0 == 0:
            if p & 15 < 10:
                return True, ('>', p & 15), col
            return False, None, ('O', p & 15)
        if p & 15 == 0:
            if p >> 4 < 10:
                return True, ('<', p >> 4), col
            return False, None, ('X', p >> 4)
        return False, None, col
    return False, None, col


RANK = ['C', 'B', 'A', 'T', 'V', 'W', 'M', 'N', 'L', 'G', 'J', 'Q', 'I', 'O', '!', 'K', 'D', 'E',
        'F', ')', '(', 'X', 'P', 'Z', 'S', 'Y', 'H', 'U', 'R', '#k', '#l', None]


def itr_cell(n, i, v, e, q):
    """the IT-rules form: (note text, ins, vol slot text, effect slot text)"""
    note = n + 12 if 1 <= n <= 96 else ('off' if n == 97 else None)
    ins = i
    if note == 'off':
        ins = 0
    E = xm_effect(e, q) if (e or q) else (None, 0)
    if ins == 255:
        ins = 0
    V = xm_volume(v)
    if E[0] == '#k' and E[1] == 0:
        note, ins = None, 0
    elif note == 'off' and E[0] == 'S' and 0xD0 <= E[1] <= 0xDF:
        note, ins = None, 0
    if E[0] is None and V[0] is not None:
        E, V = V, E
    elif E[0] == V[0]:
        V = (None, 0)
    if E[0] == '!':
        E, V = V, E
    vol = None
    for attempt in range(4):
        ok, res, V = fit(V, attempt >= 2)
        if ok:
            vol = res
            break
        E, V = V, E
    if vol is None:
        if RANK.index(V[0]) < RANK.index(E[0]):
            E = V
        vol = ('-', 0)
    vs = '..' if vol == ('-', 0) else '%s:%02x' % vol
    es = '..' if E == (None, 0) else '%s:%02x' % ('-' if E[0] is None else E[0], E[1])
    return note_text(note), ins, vs, es


def itr_line(row, ch, n, i, v, e, q):
    """the [derive it] line, or the absence of one for an empty cell"""
    nt, ins, vs, es = itr_cell(n, i, v, e, q)
    if nt == '...' and ins == 0 and vs == '..' and es == '..':
        return '!%d %d *' % (row, ch)
    return '%d %d %s %03d %s %s' % (row, ch, nt, ins, vs, es)


# BASS cells, SPEC-load-xm 11.2

def bass_cell(n, i, v, e, q):
    note = n if 1 <= n <= 96 else (255 if n == 97 else 0)
    cmds = []
    if 0x10 <= v <= 0x50:
        cmds.append((0x0F, v - 0x10))
    elif v >= 0x60:
        k, x = v >> 4, v & 15
        cmds.append({6: (0x14, x), 7: (0x14, x * 16), 8: (0x15, x), 9: (0x15, x * 16),
                     10: (0x1F, x), 11: (0x20, x), 12: (0x0B, x * 16), 13: (0x1B, x),
                     14: (0x1B, x * 16), 15: (0x06, x * 16)}[k])
    tab = {0: 0x03, 1: 0x04, 2: 0x05, 3: 0x06, 4: 0x07, 5: 0x08, 6: 0x09, 7: 0x0A, 8: 0x0B,
           9: 0x0C, 10: 0x0D, 11: 0x0E, 12: 0x0F, 13: 0x10, 14: 0x11, 15: 0x12, 16: 0x16,
           17: 0x17, 20: 0x18, 21: 0x19, 25: 0x1A, 27: 0x1C, 29: 0x13}
    if e == 0 and q == 0:
        pass
    elif e == 33:
        if q >> 4 == 1:
            cmds.append((0x1D, q & 15))
        elif q >> 4 == 2:
            cmds.append((0x1E, q & 15))
    elif e in tab:
        cmds.append((tab[e], q))
    return note, i, cmds


def bass_line(row, ch, n, i, v, e, q):
    note, ins, cmds = bass_cell(n, i, v, e, q)
    if note == 0 and ins == 0 and not cmds:
        return '!%d %d *' % (row, ch)
    return '%d %d %d %d' % (row, ch, note, ins) + ''.join(' %d:%d' % c for c in cmds)


# Edge records, SPEC-song 9.3 with XM origin

def edge_bass(points, ch, bits, length, loop, sus, xm=True):
    def w(i, c):
        p = points[i * ch + c]
        return p if bits == 16 else p * 256

    def tdiv(a, b):
        r = abs(a) // abs(b)
        return r if (a >= 0) == (b >= 0) else -r

    ov = []
    for c in range(ch):
        if loop and (loop[1] == length or not sus):
            s, e, pp = loop
            if not pp:
                src = s
            else:
                src = ((e - 1) if xm else (e - 2)) & 0xFFFFFFFF
                if src > e:
                    src = s
            ov.append((e, c, w(src, c)))
            if e < length:
                ov.append((length, c, 0))
        elif sus and sus[1] == length:
            src = length - 1 if sus[2] else sus[0]
            ov.append((length, c, w(src, c)))
        else:
            ov.append((length, c, 0))
            if not loop:
                k = abs(tdiv(w(length - 1, c), 512))
                if 1 < k < length:
                    for j in range(1, k):
                        ov.append((length - j, c, tdiv(w(length - j, c) * j, k)))
    ov.sort(key=lambda t: (t[0], t[1]))
    if bits == 8 and not loop:
        ov = [t for t in ov if not (t[0] < length and t[2] == w(t[0], t[1]))]
    return ' '.join('%d:%d:%d' % t for t in ov)


# A minimal song around one pattern

def one_pattern(cells, channels=4, rows=64, **kw):
    """cells: dict (row, channel) -> (n, i, v, e, q)"""
    rl = [dict() for _ in range(rows)]
    for (r, c), cell in cells.items():
        rl[r][c] = cell
    return xm(channels=channels, patterns=[pattern(rows, pack_cells(rl, channels))], **kw)


def smp(points=(), bits=8, **kw):
    """an instrument sample: header and delta data"""
    data = delta16(points) if bits == 16 else delta8(points)
    kw.setdefault('length', len(data))
    if bits == 16:
        kw['type'] = kw.get('type', 0) | 0x10
    return (sample_header(**kw), data)


# ---------------------------------------------------------------------------------------------
# Header and walk (6.2 items 1..6)

base = one_pattern({})
case('x00-minimal', base, [(rs, ['[load]', 'result ok', 'format xm', '[profile]', 'source xm',
                                 'codepage cp437', 'xmwalk ' + w, '[song]',
                                 'flags instruments,linear,oldfx,compatgxx', 'speed 6', 'tempo 125',
                                 'globalvol 128', 'mixvol 48', 'raw 6 125 128 48', 'restart 0',
                                 'created 0104 ' + b'FastTracker II'.ljust(20, b'\0').hex(),
                                 'facts -', '[orders]', 'length 1',
                                 '000 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255',
                                 '[patterns]', 'pattern 0 rows 64 width 0 *', '[channels]',
                                 '0 128 64 - 0 64 0', '3 128 64 - 0 64 0', '4 128 64 mute 0 64 0',
                                 '[derive it]', 'orders 1',
                                 '000 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255',
                                 'pattern 0 rows 64 width 0 *', '[counts]', 'orders 1',
                                 'patterns 1', 'channels 0', '[info]', 'tracker -',
                                 'bassread xm'])
                            for rs, w in (('it', 'schism'), ('bass20', 'bass same'))])

# 1: not XM
case('x01-lower-m', xm(ident=b'Extended module: '), both(['[load]', 'result unsupported']))
case('x01-byte37', xm(b37=0x1B), both(['[load]', 'result unsupported']))
case('x01-65ch', xm(channels=65), both(['[load]', 'result unsupported']))
case('x01-64ch', one_pattern({}, channels=64), both(['[load]', 'result ok', '[song]', '[channels]',
                                                     '63 128 64 - 0 64 0']))
case('x01-short', base[:79], both(['[load]', 'result unsupported']))

# 2: versions; 0x0104 reads patterns first, the others instruments first
for ver in (0x0102, 0x0103, 0x0104, 0x0105):
    ins = instrument(name=b'i', samples=[smp([1, 2, 3, 4], name=b's')], keymap=[0] * 96)
    rl = [dict() for _ in range(4)]
    rl[1][0] = (49, 1, 0, 0, 0)
    pat = pattern(4, pack_cells(rl, 2), version=ver)
    f = xm(version=ver, channels=2, patterns=[pat], instruments=[ins])
    # above 0x0104 no sample data is read; the header's length stands
    data = 'data -' if ver > 0x0104 else 'data %s' % sha(bytes([1, 2, 3, 4]))
    lines = ['[song]', 'created %04x *' % ver,
             '[patterns]', 'pattern 0 rows 4 width 1 *', stored_line(1, 0, 49, 1, 0, 0, 0),
             '[samples]', 'count 1', 'smp 1 len 4 * origin xm ' + data,
             '[text]', 'smp 1 "s" ""', 'ins 1 "i" ""']
    # BASS's walk reads every version as the 0x0104 layout (C5), so only 0x0104 agrees
    case('x02-version-%04x' % ver, f, [
        ('it', lines),
        ('bass20', ['[profile]', 'xmwalk bass ' + ('same' if ver == 0x0104 else '*'), '[samples]',
                    'smp 1 len 4 * ' + data])])

# 3: header size past the end, and 0
f = bytearray(one_pattern({(0, 0): (49, 0, 0, 0, 0)}))
f[60:64] = u32(len(f))
case('x03-hsize-past-end', bytes(f), [('it', ['[load]', 'result ok', '[patterns]', '!pattern *']),
                                       ('bass20', ['[profile]', 'xmwalk bass failed',
                                                   '[derive bass]', 'unavailable'])])
f = bytearray(one_pattern({(0, 0): (49, 0, 0, 0, 0)}))
f[60:64] = u32(0)
case('x03-hsize-0', bytes(f), [('it', ['[load]', 'result ok']),
                               ('bass20', ['[load]', 'result ok', '[profile]', 'xmwalk bass *'])])

# 4: song length, orders and restart
for n in (0, 1, 256, 300):
    ords = [(i % 3) for i in range(n)]
    pats = [pattern(64, pack_cells([dict() for _ in range(64)], 4)) for _ in range(3)]
    f = xm(orders=ords, patterns=pats, hsize=20 + min(n, 256) if n else 20)
    first = ['%03d' % o for o in (ords + [255] * 256)[:16]]
    # song length 0 with patterns counts 1 for BASS; its one entry is whatever byte is at 80
    bl = min(n, 256) if n else 1
    # entries from the count on are 0
    bords = ([o if o < 3 else 3 for o in f[80:80 + bl]] + [0] * 16)[:16]
    case('x04-songlen-%d' % n, f, [
        ('it', ['[orders]', 'length %d' % min(n, 256), ' '.join(first), '[counts]',
                'orders %d' % min(n, 256)]),
        ('bass20', ['[profile]', 'xmwalk bass %s' % ('differs' if n == 0 else 'same'),
                    '[derive bass]', 'orders %d' % bl, ' '.join('%03d' % o for o in bords)])])
ords = [0, 240, 254, 255, 1]
f = xm(orders=ords, patterns=[pattern(64, b''), pattern(64, b'')], hsize=20 + 5)
case('x04-order-markers', f, [
    ('it', ['[orders]', 'length 5', '000 240 254 255 001 255 *', '[derive it]', 'orders 5',
            '000 254 254 254 001 255 *', '[counts]', 'orders 5']),
    ('bass20', ['[derive bass]', 'orders 5', '000 002 002 002 001 000 *'])])

# restart: the rewrite puts B R into the final order's pattern (SPEC-song 14.3)
for restart, name in ((0, '0'), (1, 'inside'), (5, 'past'), (300, '300')):
    rl = [dict() for _ in range(4)]
    rl[0][0] = (49, 0, 0, 0, 0)
    pats = [pattern(4, pack_cells(rl, 2)), pattern(4, pack_cells(rl, 2))]
    f = xm(orders=[0, 1], patterns=pats, channels=2, restart=restart, hsize=22)
    lines = ['[song]', 'restart %d' % restart, '[derive it]']
    if restart:
        lines += ['pattern 1 rows 4 width *', '3 0 ... 000 .. B:%02x' % (restart & 255)]
    else:
        lines += ['!3 0 *']
    case('x04-restart-' + name, f, [('it', lines),
                                     ('bass20', ['[derive bass]', 'restart %d' % (restart if restart < 2 else 0)])])
# the final order's pattern named twice: copied to a free number first
rl = [dict() for _ in range(2)]
f = xm(orders=[0, 1, 0], patterns=[pattern(2, pack_cells(rl, 1)), pattern(2, pack_cells(rl, 1))],
       channels=1, restart=1, hsize=23)
case('x04-restart-copy', f, it_only(['[derive it]', '000 001 002 255 *', 'pattern 2 rows 2 width 1 *',
                                     '1 0 ... 000 .. B:01', '!0 0 *', '[counts]', 'orders 3',
                                     'rows 2 2 2 0 *']))

# 5: tempo and BPM
for t, b in ((0, 10), (300, 300)):
    f = xm(tempo=t, bpm=b, patterns=[pattern(64, b'')])
    case('x05-tempo-%d-%d' % (t, b), f, both(['[song]', 'speed %d' % (255 if t in (0, 300) else t),
                                               'tempo %d' % max(31, min(b, 255)),
                                               'raw %d %d 128 48' % (t, b), '[derive bass]',
                                               'speed %d' % t, 'tempo %d' % b]))

# 6: the ModPlug flag
f = xm(tracker=b'FastTracker v 2.00  ', patterns=[pattern(64, b'')])
case('x06-modplug-name', f, both(['[derive bass]', 'flags 00010001']))
f = xm(channels=33, patterns=[pattern(64, b'')])
case('x06-modplug-33ch', f, both(['[derive bass]', 'flags 00010001', 'nch 33', 'channels 33']))
f = xm(flags=0, channels=32, patterns=[pattern(64, b'')])
case('x06-plain', f, both(['[song]', 'flags instruments,oldfx,compatgxx', '[derive bass]',
                           'flags 00000000', 'chn 31 128 64 0 0 0', 'chn 32 128 64 0 0 0']))

# ---------------------------------------------------------------------------------------------
# Patterns (items 7..12)

# 7: 0 rows with packed data: Schism doesn't skip it and reads the next header from it; BASS
# gives 64 empty rows
rl = [dict() for _ in range(2)]
rl[0][0] = (49, 0, 0, 0, 0)
good = pattern(2, pack_cells(rl, 1))
zero = pattern(0, good)    # the packed data of pattern 0 is a whole pattern header and data
f = xm(channels=1, orders=[0, 1], patterns=[zero, good], hsize=22)
case('x07-zero-rows', f, [
    ('it', ['[patterns]', '!pattern 0 *', 'pattern 1 rows 2 width 1 *', '0 0 C-5 000 .. .. .. ..']),
    ('bass20', ['[profile]', 'xmwalk bass differs', '[patterns]', 'pattern 0 rows 64 width *',
                'pattern 1 rows 2 width 1 *'])])

# 8: header lengths 8, 9 and 20
for hl in (8, 9, 20):
    rl = [dict() for _ in range(2)]
    rl[1][0] = (49, 0, 0, 0, 0)
    body = pack_cells(rl, 1)
    if hl < 9:
        p = u32(hl) + u8(0) + u16(2) + u16(len(body)) + body
    else:
        p = pattern(2, body, hlen=hl)
    f = xm(channels=1, patterns=[p])
    case('x08-hlen-%d' % hl, f, [('it', ['[patterns]', 'pattern 0 rows 2 width 1 *', '1 0 C-5 *']),
                                  ('bass20', ['[load]', 'result ok'])])

# 9: packed data short: ending mid-cell, and exactly at a cell boundary (the 255 cell)
rl = [dict() for _ in range(4)]
rl[0][0] = (49, 1, 0x20, 0, 0)
body = pack_cells(rl, 1)
f = xm(channels=1, patterns=[pattern(4, body[:3], size=3)])
# the volume byte is read at the wall: the end marker, stored as 255
case('x09-short-mid', f, it_only(['[patterns]', 'pattern 0 rows 4 width 1 *',
                                  stored_line(0, 0, 49, 1, 255, 0, 0), '!1 0 *']))
f = xm(channels=1, patterns=[pattern(4, body[:4], size=4)])
case('x09-short-boundary', f, it_only(['[patterns]', '0 0 C-5 001 xv:10 .. .. ..',
                                       stored_line(1, 0, 255, 255, 255, 255, 255), '!2 0 *',
                                       '[derive it]', itr_line(1, 0, 255, 255, 255, 255, 255)]))

# 10: packed data longer than the rows need: the next header is read from where unpacking
# stopped
rl = [dict() for _ in range(2)]
rl[0][0] = (49, 0, 0, 0, 0)
body = pack_cells(rl, 1)
p1 = pattern(2, pack_cells([{0: (50, 0, 0, 0, 0)}, {}], 1))
p0 = pattern(2, body + p1, size=len(body) + len(p1))
f = xm(channels=1, orders=[0, 1], patterns=[p0], patnum=2, hsize=22)
case('x10-long-data', f, [('it', ['[patterns]', 'pattern 1 rows 2 width 1 *', '0 0 C#5 *']),
                          ('bass20', ['[load]', 'result ok', '[profile]', 'xmwalk bass failed'])])

# 11: pattern numbers 239, 240 and 255 with data; 257 patterns
pats = [pattern(1, b'\x80') for _ in range(256)]
for n in (239, 240, 255):
    pats[n] = pattern(1, pack_cells([{0: (49, 0, 0, 0, 0)}], 1))
f = xm(channels=1, orders=[239, 240, 255], patterns=pats, hsize=23)
case('x11-high-patterns', f, [
    ('it', ['[patterns]', 'pattern 239 rows 1 width 1 *', 'pattern 240 rows 1 width 1 *',
            'pattern 255 rows 1 width 1 *', '[derive it]', '239 254 254 255 *',
            '!pattern 240 *', '[counts]', 'patterns 240']),
    ('bass20', ['[profile]', 'xmwalk bass same', '[derive bass]', 'patterns 257',
                'pattern 255 rows 1', 'pattern 256 rows 64', '!pattern 257 *', '239 240 255 000 *'])])
f = xm(channels=1, patterns=[pattern(1, b'\x80') for _ in range(257)])
# pattern 256 is skipped past the limit: one limit-ignored; a 0-row pattern isn't skipped, it's absent
case('x11-257-patterns', f, [('it', ['[load]', 'result ok', '[derive bass]', 'unavailable',
                                     '[info]', 'warning limit-ignored 1']),
                             ('bass20', ['[profile]', 'xmwalk bass failed', '[derive bass]',
                                         'unavailable'])])

# 12: note bytes
notes = (0, 1, 96, 97, 98, 255)
rl = [{0: (n, 0, 0, 0, 0)} if n else {0: (0, 1, 0, 0, 0)} for n in notes] + [{0: (97, 5, 0, 0, 0)}]
f = xm(channels=1, patterns=[pattern(len(rl), pack_cells(rl, 1))])
lines = ['[patterns]']
for r, cell in enumerate(rl):
    lines.append(stored_line(r, 0, *cell[0]))
lines.append('[derive it]')
for r, cell in enumerate(rl):
    lines.append(itr_line(r, 0, *cell[0]))
lines.append('[derive bass]')
for r, cell in enumerate(rl):
    lines.append(bass_line(r, 0, *cell[0]))
case('x12-notes', f, both(lines))

# ---------------------------------------------------------------------------------------------
# Cells, IT-rules derivation (items 13..20): one cell per row on channel 0

def cell_case(name, cells):
    rows = len(cells)
    rl = [{0: c} for c in cells]
    f = xm(channels=1, patterns=[pattern(rows, pack_cells(rl, 1))])
    lines = ['[patterns]'] + [stored_line(r, 0, *c) for r, c in enumerate(cells)]
    lines += ['[derive it]'] + [itr_line(r, 0, *c) for r, c in enumerate(cells)]
    lines += ['[derive bass]'] + [bass_line(r, 0, *c) for r, c in enumerate(cells)]
    case(name, f, both(lines))


vols = list(range(0x10, 0x51, 0x10)) + [0x50, 0x51, 0x5F] + [k * 16 + x for k in range(6, 16) for x in (0, 1, 9, 15)]
cell_case('x13-volume', [(0, 0, v, 0, 0) for v in vols])

fx = []
for e in range(36):
    for q in (0, 0x0F, 0xF0, 0xFF):
        fx.append((0, 0, 0, e, q))
fx += [(0, 0, 0, 36, 0x12), (0, 0, 0, 255, 0x34)]
cell_case('x14-effects', fx)

sub = [(0, 0, 0, 14, x * 16 + y) for x in range(16) for y in (0, 15)]
sub += [(0, 0, 0, 33, q) for q in (0x13, 0x2F, 0x55, 0x31)]
cell_case('x15-extended', sub)

cell_case('x16-keyoff', [(49, 1, 0, 20, 0), (49, 1, 0, 20, 5), (97, 1, 0, 14, 0xD3),
                         (97, 1, 0xC4, 14, 0xD3), (97, 2, 0, 0, 0)])

cell_case('x17-pairing', [(0, 0, 0xB3, 4, 0x05), (0, 0, 0x72, 12, 0x20), (0, 0, 0x20, 12, 0x30)])

paths = []
# each fit path is exercised through the effect column against a volume command that can't
# move (set volume), and through the volume column against an effect that can't move
for e, q in ((2, 0x04), (2, 0x05), (2, 0x28), (1, 0x04), (3, 0x20), (3, 0x21), (3, 0xF5),
             (4, 0x50), (4, 0x05), (4, 0x55), (10, 0x50), (10, 0x05), (14, 0xA3), (14, 0xB3),
             (8, 0x80), (14, 0x82), (14, 0x0A), (14, 0x33), (25, 0x0A), (25, 0xA0), (25, 0x11)):
    paths.append((0, 0, 0x30, e, q))
    paths.append((0, 0, 0, e, q))
    paths.append((0, 0, 0xB2, e, q))
cell_case('x18-fit', paths)

cell_case('x19-pan-alias', [(0, 0, 0xDA, 15, 0x06), (0, 0, 0xEC, 15, 0x80), (0, 0, 0xD3, 15, 0x06)])

cell_case('x20-drop', [(0, 0, 0xF3, 15, 0x06), (0, 0, 0xA5, 15, 0x06)])

# ---------------------------------------------------------------------------------------------
# Instruments and samples (items 21..31)

# the IT-rules envelope from the raw points, counts, points and type (SPEC-load-xm 5.1, 5.3)

def it_envelope(points, count, sus, ls, le, type, vol):
    """points: 12 (tick, value) pairs. Returns (flags set, nodes, ticks, values, ls, le, ss, se),
    flags a set of 'on', 'loop', 'sus'."""
    ticks, values = [0] * 32, [0] * 32
    prev = 0
    for j, (t, v) in enumerate(points):
        if j > 0 and t < prev and (t & 0xFF00) == 0:
            t |= prev & 0xFF00
            if t < prev:
                t += 0x100
        ticks[j] = t
        prev = t
        values[j] = min(v, 64)
    nodes = 2 if count == -1 else min(count, 12)
    cl = lambda v: 0 if v < 0 else min(v, nodes)
    ss = se = cl(sus)
    ls, le = cl(ls), cl(le)
    flags = set()
    if type != -1:
        if type & 1 and nodes > 0:
            flags.add('on')
        if type & 2:
            flags.add('sus')
        if type & 4:
            flags.add('loop')
    env = dict(nodes=nodes, ticks=ticks, values=values, ls=ls, le=le, ss=ss, se=se, flags=flags)

    def loop_fix(env, sus_on):
        e = env['le']
        if e <= 0:
            return
        t, v = env['ticks'], env['values']
        if t[e - 1] == t[e] - 1:
            env['le'] = e - 1
            return
        for i in range(env['nodes'], e - 1, -1):
            if i + 1 < 32:
                t[i + 1], v[i + 1] = t[i], v[i]
        env['nodes'] += 1
        t[e] = t[e + 1] - 1
        a = f32(f32(v[e + 1]) - f32(v[e - 1]))
        b = f32(f32(t[e]) - f32(t[e - 1]))
        c = f32(f32(t[e + 1]) - f32(t[e - 1]))
        x = f32(f32(a * b) / c)
        x = f32(x + 0.5) if x >= 0 else f32(x - 0.5)
        v[e] = (int(x) + v[e - 1]) & 0xFF
        if sus_on and env['ss'] >= e:
            env['ss'] += 1
            env['se'] += 1

    if vol:
        if 'on' in flags:
            if 'loop' not in flags or env['ls'] == env['le']:
                env['ls'] = env['le'] = env['nodes'] - 1
            else:
                loop_fix(env, 'sus' in flags)
            if 'sus' not in flags:
                env['ss'] = env['se'] = env['nodes'] - 1
            flags |= {'loop', 'sus'}
            if env['ss'] > env['ls']:
                flags.discard('sus')
        else:
            env['nodes'] = 2
            ticks[0], values[0], ticks[1], values[1] = 0, 64, 1, 0
            env['ss'] = env['se'] = 0
            flags |= {'on', 'sus'}
    else:
        if 'on' in flags and 'loop' in flags:
            if env['ls'] == env['le']:
                flags.discard('loop')
            else:
                loop_fix(env, 'sus' in flags)
    return env


def env_text(name, env):
    order = ['on', 'loop', 'sus', 'carry']
    fl = ','.join(f for f in order if f in env['flags']) or '-'
    s = '%s flags %s nodes %d loop %d %d sus %d %d' % (name, fl, env['nodes'], env['ls'], env['le'],
                                                       env['ss'], env['se'])
    for i in range(min(env['nodes'], 32)):
        s += ' %d:%d' % (env['ticks'][i], env['values'][i])
    return s


def autovib(t, sweep, depth, rate):
    vt = ['sine', 'square', 'ramp', 'ramp', 'random', 'sine', 'sine', 'sine'][t & 7]
    depth, rate = min(depth, 32), min(rate, 64)
    if rate or depth:
        if sweep == 0:
            sweep = 255
        else:
            sweep = max(0, min(255, (depth * 256 + sweep // 2) // sweep))
    return vt, sweep, depth, rate


def song_with(instruments, version=0x0104, **kw):
    return xm(version=version, channels=1, patterns=[pattern(1, b'\x80')], instruments=instruments, **kw)


# 21: instrument sizes and sample header sizes
# the header is all there; only the size field changes. Below 4 the limit lies behind the
# reader, and seeking to it goes back into the header.
for size in (0, 4, 29, 243, 263):
    ins = instrument(name=b'sized', samples=[smp([5, 6], name=b'x')], size=size, written=263)
    f = song_with([ins])
    case('x21-inssize-%d' % size, f, [('it', ['[load]', 'result ok', '[instruments]', 'count 1']),
                                      ('bass20', ['[load]', 'result ok'])])
for shs in (0, 30, 40, 64):
    ins = instrument(name=b'sh', samples=[smp([5, 6], name=b'a'), smp([7, 8, 9], name=b'b')],
                     shsize=shs)
    f = song_with([ins])
    case('x21-shsize-%d' % shs, f, [('it', ['[load]', 'result ok', '[samples]']),
                                    ('bass20', ['[load]', 'result ok'])])

# 22: a blank instrument between two full ones: sample numbers carry on past it
km = [1] * 96
i1 = instrument(name=b'one', samples=[smp([1], name=b'a'), smp([2], name=b'b')], keymap=km)
i2 = instrument(name=b'blank')
i3 = instrument(name=b'three', samples=[smp([3], name=b'c')], keymap=[0] * 96)
f = song_with([i1, i2, i3])
case('x22-blank-instrument', f, both([
    '[instruments]', 'count 3',
    'smpmap ' + ' '.join(['0000'] * 12 + ['0002'] * 96 + ['0000'] * 12),
    '[text]', 'smp 1 "a" ""', 'smp 2 "b" ""', 'smp 3 "c" ""', 'ins 2 "blank" ""',
    '[derive bass]', 'instruments 3', 'samples ' + ' '.join(['2'] * 96 + ['0'] * 24),
    'samples ' + ' '.join(['3'] * 96 + ['0'] * 24)]))

# 23 and 24: envelopes
def env_case(name, venv, penv, vcount, pcount, vsus=0, vls=0, vle=0, psus=0, pls=0, ple=0,
             vtype=0, ptype=0):
    ins = instrument(name=b'env', samples=[smp([1], name=b'a')], venv=venv, penv=penv, vcount=vcount,
                     pcount=pcount, vsus=vsus, vls=vls, vle=vle, psus=psus, pls=pls, ple=ple,
                     vtype=vtype, ptype=ptype)
    f = song_with([ins])
    vp = list(venv) + [(0, 0)] * (12 - len(venv))
    pp = list(penv) + [(0, 0)] * (12 - len(penv))
    ve = it_envelope(vp, vcount, vsus, vls, vle, vtype, True)
    pe = it_envelope(pp, pcount, psus, pls, ple, ptype, False)
    raw = lambda nm, c, t, s, a, b, pts: '%s %d %d %d %d %d ' % (nm, c, t, s, a, b) + ' '.join(
        '%d:%d' % p for p in pts)
    bnodes = lambda c: 1 if c < 2 else min(c, 12)
    benv = lambda k, c, t, s, a, b, pts: 'env %d flags %02x nodes %d sus %d %d loop %d %d' % (
        k, (1 if t & 1 else 0) | (2 if t & 2 else 0) | (4 if t & 4 else 0), bnodes(c), s, s, a, b) + ''.join(
        ' %d:%d' % (pts[i][0], s16(pts[i][1])) for i in range(bnodes(c)))
    case(name, f, both(['[instruments]', env_text('volenv', ve), env_text('panenv', pe),
                        raw('xmvol', vcount, vtype, vsus, vls, vle, vp),
                        raw('xmpan', pcount, ptype, psus, pls, ple, pp),
                        '[derive bass]', benv(0, vcount, vtype, vsus, vls, vle, vp),
                        benv(1, pcount, ptype, psus, pls, ple, pp)]))


def s16(v):
    v &= 0xFFFF
    return v - 65536 if v >= 32768 else v


env_case('x23-ticks', [(0, 10), (0x010A, 20), (0x0005, 80), (0x0004, 30)],
         [(0, 32), (0x0200, 70)], 4, 2, vtype=1, ptype=1)
for cnt in (0, 1, 12, 13, 255):
    env_case('x23-count-%d' % cnt, [(i * 10, 64 - i) for i in range(12)], [(0, 32), (10, 32)], cnt, cnt,
             vsus=20, vls=30, vle=40, vtype=7, ptype=7)
env_case('x23-type-count0', [(0, 64)], [(0, 32)], 0, 0, vtype=1, ptype=1)
env_case('x24-off', [(0, 64), (10, 40)], [], 2, 0, vtype=0)
env_case('x24-loop-off', [(0, 64), (10, 40), (20, 0)], [], 3, 0, vsus=1, vtype=1 | 2)
env_case('x24-loop-equal', [(0, 64), (10, 40), (20, 0)], [], 3, 0, vls=1, vle=1, vtype=1 | 4)
env_case('x24-sus-after-loop', [(0, 64), (10, 40), (20, 0)], [], 3, 0, vsus=2, vls=0, vle=1, vtype=7)
env_case('x24-fix-e0', [(0, 64), (10, 40), (20, 0)], [], 3, 0, vls=0, vle=0, vtype=1 | 4)
env_case('x24-fix-adjacent', [(0, 64), (9, 40), (10, 20)], [], 3, 0, vls=0, vle=2, vtype=1 | 4)
env_case('x24-fix-down', [(0, 64), (10, 40), (30, 0)], [], 3, 0, vls=0, vle=2, vsus=2, vtype=7)
env_case('x24-fix-up', [(0, 0), (7, 13), (30, 64)], [], 3, 0, vls=1, vle=2, vtype=1 | 4)
env_case('x24-fix-13th', [(i * 10, (i * 5) % 64) for i in range(12)], [], 12, 0, vls=3, vle=11,
         vsus=11, vtype=7)
env_case('x25-pan-loop-equal', [(0, 64)], [(0, 32), (10, 0), (20, 64)], 1, 3, pls=1, ple=1,
         ptype=1 | 4, vtype=1)
env_case('x25-pan-loop', [(0, 64)], [(0, 32), (10, 0), (25, 64)], 1, 3, pls=0, ple=2,
         ptype=1 | 4, vtype=1)

# 26: auto-vibrato
for vib in ((0, 0, 0, 0), (1, 0, 5, 0), (2, 3, 7, 1), (3, 9, 40, 70), (4, 1, 0, 3), (5, 2, 2, 2),
            (6, 0, 0, 0), (7, 255, 32, 64)):
    ins = instrument(name=b'v', samples=[smp([1], name=b'a')], vib=vib)
    f = song_with([ins])
    vt, sw, dp, rt = autovib(*vib)
    case('x26-vibrato-%d-%d-%d-%d' % vib, f, both([
        '[samples]', 'smp 1 * vib %s %d %d %d *' % (vt, sw, dp, rt),
        '[instruments]', 'autovib %d %d %d %d' % vib,
        '[derive bass]', 'ins 1 0 128 -1 0 0 0 0 0 0 0 0 0 %d %d %d %d 0' % vib]))

# 27: MIDI and the mute byte
ins = instrument(name=b'm', samples=[smp([1], name=b'a')], midi=(1, 20, 200, 0))
case('x27-midi', song_with([ins]), both(['[instruments]', 'ins 1 * midi 32768 prog 127 bank -1 *']))
# with size 247 the mute byte lies past the instrument's limit and reads as the end marker
for size in (248, 247):
    ins = instrument(name=b'm', samples=[smp([1], name=b'a')], mute=1, size=size)
    case('x27-mute-%d' % size, song_with([ins]), both([
        '[instruments]', 'ins 1 fade 0 gvol %d * mute %s' % ((0, '1') if size == 248 else (128, '-')),
        '[derive bass]', 'ins 1 0 128 -1 0 0 0 0 0 0 0 0 0 0 0 0 0 %d' % (1 if size == 248 else 0)]))

# 28: sample types and lengths
# The reader takes only the halved length's bytes, so an odd stored byte count leaves one byte
# that the next sample's data starts with; the stereo sample is last for that reason.
ins = instrument(name=b't', keymap=[0] * 96, samples=[
    smp(list(range(8)), type=3, ls=2, ll=4, name=b'pp'),
    smp(list(range(8)), type=1, ls=6, ll=0, name=b'noloop'),
    (sample_header(length=8, type=0, res=0xAD, name=b'adpcm'),
     bytes([0, 1, 2, 3, 4, 5, 6, 7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF]) + bytes([0x21, 0x43, 0x65, 0x87])),
    smp([1, 2], bits=16, res=0xAD, name=b'ad16'),
    smp([0, 100, -100, 200, 7], bits=16, type=1, ls=3, ll=5, length=11, name=b'odd16'),
    (sample_header(length=9, type=0x20 | 1, ls=2, ll=4, name=b'st8'), delta8([1, 2, 3, 4]) + delta8([5, 6, 7, 8]) + b'\x00')])
f = song_with([ins])


def adpcm(table, codes, length):
    out, v = [], 0
    for b in codes:
        for nib in (b & 15, b >> 4):
            v = (v + table[nib]) & 0xFF
            out.append(v)
    return bytes(out[:length])


ad = adpcm([0, 1, 2, 3, 4, 5, 6, 7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF], [0x21, 0x43, 0x65, 0x87], 8)
pts16 = b''.join(struct.pack('<h', p) for p in [0, 100, -100, 200, 7])
case('x28-sample-types', f, both([
    '[samples]', 'count 6',
    'smp 1 len 8 loop 2 6 sus 0 0 * flags loop,pingpong,pan *',
    'smp 2 len 8 loop 0 0 sus 0 0 * flags pan *',
    'smp 3 len 8 * data %s' % sha(ad),
    'smp 4 len 2 * flags 16bit,pan * data %s' % sha(struct.pack('<hh', 1, 2)),
    'smp 5 len 5 loop 1 4 sus 0 0 * flags 16bit,loop,pan * data %s' % sha(pts16),
    'smp 6 len 4 loop 1 3 sus 0 0 * flags stereo,loop,pan * data %s' % sha(bytes([1, 5, 2, 6, 3, 7, 4, 8])),
    '[edge bass]', 'smp 1 ' + edge_bass(list(range(8)), 1, 8, 8, (2, 6, True), None)]))

# 29: finetunes and relative notes
tunes = [(-128, -48), (-1, 0), (127, 71), (0, 0), (5, -12)]
ins = instrument(name=b'f', keymap=[0] * 96,
                 samples=[smp([1], fine=fi, rel=re, name=b's%d' % k) for k, (fi, re) in enumerate(tunes)])
f = song_with([ins])
lines = ['[samples]']
for k, (fi, re) in enumerate(tunes):
    lines.append('smp %d * tune xm:%d:%d:%d *' % (k + 1, re, fi, c5speed(re, fi)))
lines.append('[derive bass]')
for k, (fi, re) in enumerate(tunes):
    lines.append('smp %d %d %d 64 128 64 0 0 0 0' % (k + 1, bass_tune(fi), re))
case('x29-tunes', f, both(lines))

# 30: instrument 256 and sample 256
inss = [instrument(name=b'i%d' % k, samples=[smp([k & 127], name=b's')]) for k in range(256)]
f = song_with(inss)
case('x30-limits', f, [('it', ['[instruments]', 'count 255', '[samples]', 'count 255', '[info]',
                                'warning limit-ignored 1']),
                       ('bass20', ['[load]', 'result ok', '[profile]', 'xmwalk bass failed'])])
inss = [instrument(name=b'i', samples=[smp([1], name=b's') for _ in range(200)]),
        instrument(name=b'j', samples=[smp([2], name=b't') for _ in range(60)])]
f = song_with(inss)
case('x30-sample-limit', f, both(['[samples]', 'count 255', '[info]', 'warning limit-ignored 5']))

# 31: delta data that wraps
pts8 = [100, -100, 127, -128, 0, 50]
pts16b = [30000, -30000, 32767, -32768, 0, 1]
ins = instrument(name=b'w', keymap=[0] * 96, samples=[smp(pts8, name=b'a'), smp(pts16b, bits=16, name=b'b')])
f = song_with([ins])
case('x31-delta-wrap', f, both([
    '[samples]', 'smp 1 len 6 * data %s' % sha(bytes(p & 0xFF for p in pts8)),
    'smp 2 len 6 * data %s' % sha(b''.join(struct.pack('<h', p) for p in pts16b))]))

# ---------------------------------------------------------------------------------------------
# Chunks (item 32)

def chunk(cid, body, size=None):
    return cid + u32(len(body) if size is None else size) + body


def msg_hash(b):
    return sha(b.replace(b'\r', b'\n'))


text9000 = (b'abcdefghij' * 900)
f = song_with([], after=chunk(b'text', text9000))
case('x32-text-9000', f, both(['[text]', 'message 8000 %s' % sha(text9000[:8000])]))
f = song_with([], after=chunk(b'text', b'first') + chunk(b'text', b'second'))
case('x32-text-two', f, both(['[text]', 'message 6 %s' % sha(b'second')]))
macros = bytearray(4896)
macros[0:2] = b'XX'
f = song_with([], after=chunk(b'MIDI', bytes(macros)))
case('x32-midi', f, both(['[song]', 'flags instruments,linear,oldfx,compatgxx,embedmidi', '[midi]',
                          'start 5858' + '00' * 30]))
f = song_with([], after=chunk(b'MIDI', bytes(4000)))
case('x32-midi-short', f, both(['[song]', 'flags instruments,linear,oldfx,compatgxx,embedmidi', '[midi]',
                                'start 4646' + '00' * 30]))
f = song_with([], after=chunk(b'ABCD', b'zz') + chunk(b'text', b'after'))
case('x32-unknown', f, both(['[text]', 'message 5 %s' % sha(b'after')]))
f = song_with([], after=chunk(b'XTPM', b'') + chunk(b'text', b'late'))
case('x32-xtpm', f, both(['[text]', 'message 0 %s' % sha(b'')]))
f = song_with([], after=chunk(b'text', b'cut', size=100))
# a chunk running past the end is never seen
case('x32-past-end', f, both(['[text]', 'message 0 %s' % sha(b'')]))
f = song_with([], after=chunk(b'MIDI', bytes(10), size=4896))
case('x32-midi-past-end', f, both(['[song]', 'flags instruments,linear,oldfx,compatgxx']))

# ---------------------------------------------------------------------------------------------
# Edge records (item 33): XM-origin ping-pong loops take frame loop end - 1

for n in (1, 2, 5):
    pts = [10 * (k + 1) for k in range(n + 2)]
    ins = instrument(name=b'e', keymap=[0] * 96,
                     samples=[smp(pts, type=2, ls=1, ll=n, name=b'pp'),
                              smp([p * 100 for p in pts], bits=16, type=2, ls=2, ll=2 * n, name=b'pp16')])
    f = song_with([ins])
    case('x33-pingpong-%d' % n, f, both([
        '[edge bass]', 'smp 1 ' + edge_bass(pts, 1, 8, len(pts), (1, 1 + n, True), None),
        'smp 2 ' + edge_bass([p * 100 for p in pts], 1, 16, len(pts), (1, 1 + n, True), None)]))

# ---------------------------------------------------------------------------------------------
# What BASS's walk reaches (SPEC-load-xm 9, 11.3, 11.4)

def bass_ins_zero(k):
    """the all-zero BASS instrument record"""
    return 'ins %d' % k + ' 0' * 17


# A sample length far past the end: Schism's reader stays put when the data is short and reads
# instrument 2 straight after, while BASS's walk moves past the end and never reaches it.
i1 = instrument(name=b'long', keymap=[0] * 96, samples=[(sample_header(length=100000, name=b'a'), b'')])
i2 = instrument(name=b'two', keymap=[0] * 96, fade=300, vib=(1, 2, 3, 4),
                samples=[smp([9, 8], vol=40, pan=99, fine=-16, rel=3, name=b'b')])
f = song_with([i1, i2])
case('x34-bass-unreached', f, [
    ('it', ['[samples]', 'count 2', 'smp 2 len 2 * tune xm:3:-16:%d vol 160 rawvol 40 * rawpan 99 *' % c5speed(3, -16),
            '[instruments]', 'ins 2 fade 300 *', 'autovib 1 2 3 4',
            '[derive bass]', 'ins 2 300 128 -1 0 0 0 0 0 0 0 0 0 1 2 3 4 0',
            'smp 2 %d 3 40 99 64 0 0 0 0' % bass_tune(-16)]),
    ('bass20', ['[profile]', 'xmwalk bass differs',
                '[samples]', 'count 2',
                'smp 2 len 2 * tune xm:0:0:%d vol 160 rawvol 0 * rawpan 0 * origin xm *' % c5speed(3, -16),
                '[instruments]', 'ins 2 fade 300 *', 'xmvol 0 0 0 0 0' + ' 0:0' * 12, 'autovib 0 0 0 0',
                '[derive bass]', bass_ins_zero(2), 'smp 2 0 0 0 0 0 0 0 0 0'])])

# The file ends inside the only instrument's header. Schism's walk reads on past the end, where
# single-byte reads give the end marker (stored as 255) and wider reads give 0, so the raw
# envelope counts, types and points and the sample's byte fields are all 255. BASS's walk
# reaches the instrument without reading the header, and reaches no sample header.
f = song_with([instrument(name=b'cut', nsamples=1, size=263, written=60)])
case('x34-bass-no-header', f, [
    ('it', ['[samples]', 'count 1', '[derive bass]', 'ins 1 0 128 -1 0 0 0 0 0 0 0 0 0 0 0 0 0 0',
            'env 0 flags 07 nodes 12 sus 255 255 loop 255 255' + ' 0:0' * 12,
            'smp 1 %d -1 64 255 64 0 0 0 0 *' % bass_tune(-1)]),
    ('bass20', ['[profile]', 'xmwalk bass differs', '[samples]', 'count 1',
                '[derive bass]', 'ins 1 0 128 -1 0 0 0 0 0 0 0 0 0 0 0 0 0 0',
                'env 0 flags 00 nodes 0 sus 0 0 loop 0 0', 'env 1 flags 00 nodes 0 sus 0 0 loop 0 0',
                'smp 1 0 0 0 0 0 0 0 0 0 *'])])

# 0x0102: the row byte at the end of the file gives 0 rows, so the pattern is skipped
f = xm(version=0x0102, channels=1, patterns=[pattern(1, b'', version=0x0102)[:5]])
case('x35-0102-rows-at-end', f, [('it', ['[load]', 'result ok', '[patterns]', '!pattern 0 *']),
                                 ('bass20', ['[profile]', 'xmwalk bass failed'])])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.xm'), 'wb') as fh:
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
