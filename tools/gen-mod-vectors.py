# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic MOD test files of TESTPLAN-song-loaders 8.2 into tests/song/vectors/mod/:
# for each case NAME, NAME.mod and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-mod-vectors.py tests/song/vectors/mod
#
# Each file is a small ProTracker-layout MOD file with one change. The expected lines are worked
# out here from SPEC-load-mod and SPEC-song, independently of the C code: which reading a file
# gets (tagged, untagged, format error or none), the IT-rules and BASS notes, the effect
# conversions, the finetune C5 speeds and the BASS records are computed in Python.
#
# The .expect format is the one gen-it-vectors.py describes. The dump tries the 15-sample
# reading last, as Schism does.

import hashlib
import math
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/mod'


def be16(v):
    return struct.pack('>H', v & 0xFFFF)


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building blocks

def smp(name=b'', words=0, fine=0, vol=64, rs=0, rl=1):
    return name.ljust(22, b'\0')[:22] + be16(words) + bytes([fine & 0xFF, vol & 0xFF]) + be16(rs) + be16(rl)


def cell(period=0, ins=0, eff=0, par=0):
    return bytes([(ins & 0xF0) | ((period >> 8) & 15), period & 0xFF, ((ins & 15) << 4) | (eff & 15), par & 0xFF])


def pattern(channels, cells=None):
    """cells: dict (row, channel) -> 4 bytes"""
    out = bytearray(64 * channels * 4)
    for (r, c), b in (cells or {}).items():
        at = (r * channels + c) * 4
        out[at:at + 4] = b
    return bytes(out)


def mod(tag=b'M.K.', title=b'test', samples=None, nsmp=31, songlen=1, restart=0, table=None,
        patterns=(), data=b'', tail=b''):
    samples = list(samples or [])
    samples += [smp()] * (nsmp - len(samples))
    table = list(table or [0])
    table += [0] * (128 - len(table))
    out = title.ljust(20, b'\0')[:20] + b''.join(samples) + bytes([songlen, restart]) + bytes(table)
    if nsmp == 31:
        out += tag
    return out + b''.join(patterns) + data + tail


cases = []


def case(name, data, blocks):
    cases.append((name, data, blocks))


def both(lines):
    return [('it', lines), ('bass20', lines)]


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

def schism_tag(t):
    """(kind, channels, alt, flt8): kind 1 known, 0 unknown, -1 format error"""
    if t in (b'M.K.', b'M!K!', b'N.T.', b'FLT4', b'EXO4'):
        return 1, 4, 0, 0
    if t in (b'M&K!', b'FEST'):
        return 1, 4, 1, 0
    if t in (b'FLT8', b'EXO8'):
        return 1, 8, 0, 1
    if t in (b'OCTA', b'OKTA', b'CD61', b'CD81'):
        return 1, 8, 0, 0
    d = t[0:1].isdigit() and t[0] != ord('0')
    if d and t[1:] == b'CHN':
        return 1, t[0] - 48, 0, 0
    if d and t[1:2].isdigit() and t[2:] in (b'CH', b'CN'):
        n = 10 * (t[0] - 48) + t[1] - 48
        return (-1 if n > 64 else 1), n, 0, 0
    if t[:3] == b'TDZ' and t[3:4].isdigit() and t[3] != ord('0'):
        return 1, t[3] - 48, 0, 0
    return 0, 4, 0, 0


def bass_tag(t):
    if t in (b'M.K.', b'M!K!', b'M&K!', b'FLT4', b'NSMS', b'N.T.'):
        return 4
    if t[0:1] == b'M' and t[2:3] == b'K' and 0x20 <= t[1] <= 0x2F and 0x20 <= t[3] <= 0x2F:
        return 4
    if t == b'CD81':
        return 8
    if t == b'CD61':
        return 6
    if t[:3] == b'TDZ' and t[3:4].isdigit() and t[3] != ord('0'):
        return t[3] - 48
    if t[0:1].isdigit() and t[0] != ord('0') and t[1:] == b'CHN':
        return t[0] - 48
    if t[0:1] in (b'0', b'1', b'2', b'3') and t[1:2].isdigit() and t[2:] == b'CH':
        return 10 * (t[0] - 48) + t[1] - 48
    return 0


def tag_of(f):
    if len(f) < 1080:
        return (f[:4] + bytes(4))[:4]
    return (f[1080:1084] + bytes(4))[:4]


def reading(f):
    """Schism's walk as detection sees it: ('format-error',), ('unsupported',) or
    ('ok', samples, channels, startrekker, H)"""
    t = tag_of(f)
    kind, ch, alt, flt8 = schism_tag(t)
    if kind < 0:
        return ('format-error',)
    for untagged in (0, 1):
        if kind == 0 and not untagged:
            continue
        n = 31 if kind else 15
        c = ch if kind else 4
        tstart = 20 + 30 * n + 2
        if len(f) < tstart + 128:
            continue
        table = list(f[tstart:tstart + 128])
        st = 0
        if flt8:
            if any(b & 1 for b in table):
                c = 4
            else:
                st = 1
                table = [b >> 1 for b in table]
        h = max([b for b in table if b < 240] or [0])
        words = sum(struct.unpack('>H', f[20 + 30 * i + 22:20 + 30 * i + 24])[0] for i in range(n))
        if t == b'M.K.' and kind and len(f) == 2048 * h + 2 * words + 3132:
            c = 8
        start = 1084 if n == 31 else 600
        if len(f) < start + (h + 1) * 256 * c:
            continue
        return ('ok', n, c, st, h)
    return ('unsupported',)


def bass_ok(f):
    return len(f) >= 1084 and bass_tag(f[1080:1084]) != 0 and 1 <= f[950] <= 128


NOTE_NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']


def it_note(period):
    """SPEC-load-mod 6.3, 0-based or None"""
    if period < 14:
        return None
    x = 12 * math.log2(13696 / period)
    return int(math.floor(x + 0.5)) if x >= 0 else int(math.ceil(x - 0.5))


def note_text(n):
    return '...' if n is None else '%s%d' % (NOTE_NAMES[n % 12], n // 12)


def bass_note(period):
    """SPEC-load-mod 8.3: 97 is a key off (255), and there's no note above it"""
    if period == 0:
        return 0
    n = int(math.trunc(12 * math.log2(6848 / period) + 0.5)) + 1
    return n if n < 97 else 255 if n == 97 else 0


def it_effect(e, q):
    """SPEC-load-xm 10.3 with the MOD variants: (volume slot, effect slot), each a
    (mnemonic, param) or None"""
    x, y = q >> 4, q & 15
    if (q == 0 and e in (1, 2, 10)) or (e == 14 and y == 0 and x in (1, 2, 10, 11)):
        return None, None
    if e == 14 and q == 0x90:
        return None, None
    if e == 12:
        return ('v', min(q, 64)), None
    if e == 0:
        return None, (('J', q) if q else None)
    simple = {1: 'F', 2: 'E', 3: 'G', 4: 'H', 7: 'R', 8: 'X', 9: 'O', 11: 'B'}
    if e in simple:
        return None, (simple[e], q)
    if e in (5, 6):
        return None, ('L' if e == 5 else 'K', q & 0xF0 if q & 0xF0 else q)
    if e == 10:
        p = q & 0xF0 if q & 0xF0 else q & 0x0F
        return None, ('D', {0xF0: 0xE0, 0x0F: 0x0E}.get(p, p))
    if e == 13:
        return None, ('C', (x * 10 + y) & 0xFF)
    if e == 14:
        t = {1: ('F', 0xF0 | y), 2: ('E', 0xF0 | y), 3: ('S', 0x10 | y), 4: ('S', 0x30 | y),
             5: ('S', 0x20 | y), 6: ('S', 0xB0 | y), 7: ('S', 0x40 | y), 9: ('Q', y),
             10: ('D', (y * 16) | 15 if y else 0), 11: ('D', 0xF0 | min(y, 14) if y else 0)}
        return None, t.get(x, ('S', q))
    return None, ('A' if q < 0x21 else 'T', q)


def slot(s):
    return '..' if s is None else '%s:%02x' % s


BASS_FX = {0: 0x03, 1: 0x04, 2: 0x05, 3: 0x06, 4: 0x07, 5: 0x08, 6: 0x09, 7: 0x0A, 8: 0x0B,
           9: 0x0C, 10: 0x0D, 11: 0x0E, 12: 0x0F, 13: 0x10, 14: 0x11, 15: 0x12}


def cell_lines(r, c, period, ins, e, q):
    """([patterns] line, [derive it] line, [derive bass] line)"""
    has_fx = e != 0 or q != 0
    if period == 0 and ins == 0 and not has_fx:
        empty = '!%d %d *' % (r, c)
        return empty, empty, empty
    p = '%d %d %s %03d .. %s .. ..' % (r, c, 'p%03x' % period if period else '...', ins,
                                        'm%x:%02x' % (e, q) if has_fx else '..')
    v, fx = it_effect(e, q) if has_fx else (None, None)
    n = it_note(period)
    if n is None and ins == 0 and v is None and fx is None:
        d = '!%d %d *' % (r, c)
    else:
        d = '%d %d %s %03d %s %s' % (r, c, note_text(n), ins, slot(v), slot(fx))
    # SPEC-load-mod 8.3: arpeggio only with a non-zero parameter, the rest by number
    cmds = [(BASS_FX[e], q)] if has_fx and not (e == 0 and q == 0) else []
    bn = bass_note(period)
    if bn == 0 and ins == 0 and not cmds:
        b = '!%d %d *' % (r, c)
    else:
        b = '%d %d %d %d' % (r, c, bn, ins) + ''.join(' %d:%d' % x for x in cmds)
    return p, d, b


ST3_HZ = [8363, 8413, 8463, 8529, 8581, 8651, 8723, 8757, 7895, 7941, 7985, 8046, 8107, 8169, 8232, 8280]


def c5(fine, alt):
    if alt:
        s = ((fine * 8) & 0xFF)
        s = s - 256 if s >= 128 else s
        return int(8363.0 * math.pow(2.0, -s / 1536.0))
    return ST3_HZ[fine & 15]


# ---------------------------------------------------------------------------------------------
# Tags and layout (items 1..6)

def pad_untagged(f):
    """Pads a 31-sample file so the 15-sample reading's patterns, counted from the table at
    472..599, fit"""
    h = max([b for b in f[472:600] if b < 240] or [0])
    return f + bytes(max(0, 600 + (h + 1) * 1024 - len(f)))


def walk_line(f, rs):
    if rs == 'it':
        return 'modwalk schism'
    if not bass_ok(f):
        return 'modwalk bass failed'
    return 'modwalk bass *'


def reading_lines(f):
    r = reading(f)
    if r[0] != 'ok':
        return ['[load]', 'result ' + r[0]]
    _, n, c, st, h = r
    lines = ['[load]', 'result ok', 'format mod', '[samples]', 'count %d' % n,
             '[channels]', '%d * 64 - 0 64 0' % (c - 1)]
    if c < 64:
        lines.append('%d 128 64 mute 0 64 0' % c)
    return lines


TAGS = [b'M.K.', b'M!K!', b'M&K!', b'FEST', b'N.T.', b'FLT4', b'EXO4', b'FLT8', b'EXO8', b'OCTA',
        b'OKTA', b'CD61', b'CD81', b'1CHN', b'2CHN', b'9CHN', b'10CH', b'32CN', b'64CH', b'TDZ1',
        b'TDZ9', b'NSMS', b'M K.', b'M+K+', b'08CH', b'40CH', b'65CH', b'99CH', b'0CHN', b'TDZ0',
        bytes(4)]


def tagname(t):
    if all(chr(b).isalnum() for b in t):
        return t.decode('ascii')
    return 'x' + t.hex()


for t in TAGS:
    kind, ch, alt, flt8 = schism_tag(t)
    c = ch if kind == 1 else 4
    # -t: 31-sample layout with the tag at 1080, sized for that reading (or, for a tag Schism
    # refuses, for the 15-sample reading too, which it is since 1084 + 1024 > 600 + 1024)
    f = mod(tag=t, patterns=[pattern(c, {(0, 0): cell(428, 1)})])
    if kind == 0:
        f = pad_untagged(f)
    blocks = []
    for rs in ('it', 'bass20'):
        lines = reading_lines(f)
        if reading(f)[0] == 'ok':
            lines += ['[profile]', walk_line(f, rs)]
            if rs == 'bass20' and bass_ok(f):
                # the model's channel settings follow BASS's channel count
                cb = min(bass_tag(t), 64)
                lines[lines.index('[channels]') + 1:] = ['%d * 64 - 0 64 0' % (cb - 1),
                                                          '%d 128 64 mute 0 64 0' % cb]
                lines += ['[derive bass]', 'samples 31']
            elif rs == 'bass20':
                lines += ['[derive bass]', 'unavailable']
        blocks.append((rs, lines))
    case('m01-t-%s' % tagname(t), f, blocks)
    # -u: 15-sample layout, the tag inside pattern 0 at 1080
    pat = bytearray(pattern(4, {(0, 0): cell(428, 1)}))
    pat[1080 - 600:1080 - 600 + 4] = t
    f = mod(nsmp=15, patterns=[bytes(pat)])
    case('m01-u-%s' % tagname(t), f, [('it', reading_lines(f))])

# 2: a 15-sample file of exactly 600 + 1024 bytes, and one byte short
f = mod(tag=b'', nsmp=15, patterns=[pattern(4)])
assert len(f) == 1624
case('m02-15-exact', f, both(['[load]', 'result ok', 'format mod', '[samples]', 'count 15']))
case('m02-15-short', f[:-1], both(['[load]', 'result unsupported']))

# 3: FLT8
f = mod(tag=b'FLT8', songlen=2, table=[0, 2], patterns=[pattern(4, {(0, 0): cell(428, 1)}),
                                                        pattern(4, {(0, 3): cell(856, 2)}),
                                                        pattern(4), pattern(4)])
case('m03-flt8-even', f, [('it', ['[orders]', 'length 2', '000 001 255 *', '[patterns]',
                                  'pattern 0 rows 64 width 8 *', '0 0 p1ac 001 .. .. .. ..',
                                  '0 7 p358 002 .. .. .. ..', 'pattern 1 rows 64 width 0 *',
                                  '[channels]', '7 * 64 - 0 64 0', '8 128 64 mute 0 64 0'])])
f = mod(tag=b'FLT8', songlen=1, table=[0, 0, 3], patterns=[pattern(4)] * 4)
# the odd entry sits past the song length: the model drops it but it still counts for H and the
# Startrekker check
case('m03-flt8-odd', f, [('it', ['[orders]', '000 255 255 *', '[patterns]', 'pattern 3 rows 64 *',
                                 '[channels]', '3 * 64 - 0 64 0',
                                 '4 128 64 mute 0 64 0'])])

# 4: WOW
f = mod(tag=b'M.K.', samples=[smp(words=8)], table=[0, 1], songlen=2,
        patterns=[pattern(8), pattern(8)], data=bytes(16))
assert len(f) == 2048 * 1 + 16 + 3132
case('m04-wow', f, [('it', ['[channels]', '7 * 64 - 0 64 0', '8 128 64 mute 0 64 0']),
                    ('bass20', ['[profile]', 'modwalk bass differs', '[channels]', '3 * 64 - 0 64 0',
                                '4 128 64 mute 0 64 0'])])
f = f + b'\0'
case('m04-wow-plus-1', f, [('it', ['[channels]', '3 * 64 - 0 64 0', '4 128 64 mute 0 64 0'])])

# 5: song length and restart
H = 3
for sl in (0, 1, 128, 129, 255):
    f = mod(songlen=sl, table=[0, 1, 2, 3, 0], patterns=[pattern(4)] * 4)
    lines = ['[orders]', 'length %d' % sl, '[song]', 'restart 0']
    ok = 1 <= sl <= 128
    case('m05-songlen-%d' % sl, f, [
        # under it the BASS player applies the same header tests (SPEC-load-mod 7)
        ('it', lines + ['[derive it]', 'orders %d' % min(sl, 128) if sl else 'orders 0',
                        '[derive bass]', 'orders %d' % sl if ok else 'unavailable']),
        ('bass20', ['[profile]', 'modwalk bass %s' % ('same' if ok else 'failed')]
         + (['[derive bass]', 'orders %d' % sl] if ok else ['[derive bass]', 'unavailable']))])
for rst in (0, 1, H - 1, H, 127, 128):
    f = mod(songlen=4, restart=rst, table=[0, 1, 2, 3], patterns=[pattern(4)] * 4)
    lines = ['[song]', 'restart %d' % rst, '[derive it]']
    if rst and rst < H:
        lines += ['pattern 3 rows 64 width *', '63 0 ... 000 .. B:%02x' % rst]
    else:
        lines += ['!63 0 * B:*']
    case('m05-restart-%d' % rst, f, [('it', lines), ('bass20', [
        '[derive bass]', 'restart %d' % (rst if rst < 127 and rst < 4 else 0)])])

# 6: order bytes
f = mod(songlen=3, table=[240, 254, 255, 240, 254, 255, 1], patterns=[pattern(4)] * 2)
# the model keeps only the entries below the song length (SPEC-load-mod 3.1)
case('m06-markers', f, [('it', ['[orders]', 'length 3', '240 254 255 255 255 *',
                                '[derive it]', 'orders 3', '254 254 254 255 255 *']),
                        ('bass20', ['[derive bass]', 'orders 3', '240 254 255 000 000 *'])])
f = mod(songlen=1, table=[255] * 128, patterns=[pattern(4)])
# BASS's walk counts 256 patterns where Schism counts 1, so the walks differ even though only
# pattern 0 fits (SPEC-load-mod 7)
case('m06-all-255', f, [('it', ['[orders]', '255 255 255 *', '[patterns]', 'pattern 0 rows 64 *',
                                '!pattern 1 *']),
                        ('bass20', ['[profile]', 'modwalk bass differs'])])

# ---------------------------------------------------------------------------------------------
# Samples (items 7..10)

hdrs = [smp(b'w0', 0, rl=1), smp(b'w1', 1, rl=1), smp(b'wffff', 0xFFFF, rl=1),
        smp(b'v64', 2, vol=64), smp(b'v65', 2, vol=65), smp(b'v255', 2, vol=255)]
for rl in (0, 1, 2, 0x7FFF, 0x8000, 0xFFFF):
    hdrs.append(smp(b'rl', 4, rs=0, rl=rl))
hdrs.append(smp(b'past', 4, rs=2, rl=8))
hdrs.append(smp(b'zero', 0, rs=1, rl=4))
datas = [b'', b'\x01\x02', bytes(0x1FFFE), b'\x05\x06\x07\x08', b'\x05\x06\x07\x08', b'\x05\x06\x07\x08']
datas += [bytes(8)] * 6 + [bytes(8)] + [b'']
f = mod(samples=hdrs, patterns=[pattern(4)], data=b''.join(datas))
lines = ['[song]', 'raw 6 125 128 48', '[samples]', 'count 31',
         'smp 1 len 0 *', 'smp 2 len 2 *', 'smp 3 len 131070 *',
         'smp 4 * vol 256 rawvol 64 *', 'smp 5 * vol 256 rawvol 65 *', 'smp 6 * vol 256 rawvol 255 *']
for i, rl in enumerate((0, 1, 2, 0x7FFF, 0x8000, 0xFFFF)):
    r = (rl * 2) & 0xFFFF
    end = min(r, 8)
    loop = r > 2 and end > 0
    lines.append('smp %d len 8 loop %d %d * flags %s *' % (7 + i, 0 if not loop and end == 0 else 0,
                                                       end if (loop or end) else 0,
                                                       'loop' if loop else '-'))
lines += ['smp 13 len 8 loop 4 8 * flags loop *', 'smp 14 len 0 loop 2 10 * flags loop *',
          '[derive bass]', 'samples 31', 'smp 5 * 65 -1 64 *', 'smp 6 * 255 -1 64 *']
# BASS counts a one-word sample as empty (7.1)
case('m07-headers', f, [('it', lines), ('bass20', ['smp 2 len 0 *' if n == 'smp 2 len 2 *' else n for n in lines])])

for tag in (b'M.K.', b'M&K!', b'FEST'):
    alt = tag != b'M.K.'
    hdrs = [smp(b'f', 1, fine=k) for k in range(31)]
    f = mod(tag=tag, samples=hdrs, patterns=[pattern(4)], data=b'\0\0' * 31)
    lines = ['[samples]']
    for k in range(31):
        lines.append('smp %d * tune %s:%02x:%d *' % (k + 1, 'modalt' if alt else 'mod', k, c5(k, alt)))
    lines.append('[derive bass]')
    if bass_tag(tag):
        for k in range(31):
            lines.append('smp %d %d 0 64 -1 64 0 0 0 0' % (k + 1, ((k & 15) ^ 8) * 16))
    else:
        lines.append('unavailable')
    case('m08-finetune-%s' % tagname(tag), f, [('it', lines)])


def adpcm_bytes(table, codes):
    return b'ADPCM' + bytes(t & 0xFF for t in table) + bytes(codes)


def adpcm_points(table, codes, length, clamp=False):
    out, v = [], 0
    for b in codes:
        for nib in (b & 15, b >> 4):
            v += table[nib]
            v = max(-128, min(127, v)) if clamp else (v + 128) % 256 - 128
            out.append(v & 0xFF)
    return bytes(out[:length])


TABLE = [0, 1, 2, 3, 4, 5, 6, 7, -8, -7, -6, -5, -4, -3, -2, -1]
CODES = [0x21, 0x43, 0x65, 0x87]
# a MOD length is always even, so 'odd' here is an odd word count: 3 words, 3 code bytes
hdrs = [smp(b'even', 4), smp(b'odd', 3), smp(b'adpc', 2)]
f = mod(samples=hdrs, patterns=[pattern(4)],
        data=adpcm_bytes(TABLE, CODES) + adpcm_bytes(TABLE, CODES[:3]) + b'ADPC')
case('m09-adpcm', f, both([
    '[samples]', 'smp 1 len 8 * data %s' % sha(adpcm_points(TABLE, CODES, 8)),
    'smp 2 len 6 * data %s' % sha(adpcm_points(TABLE, CODES[:3], 6)),
    'smp 3 len 4 * data %s' % sha(b'ADPC')]))
f = mod(samples=[smp(b'short', 4)], patterns=[pattern(4)], data=adpcm_bytes(TABLE, CODES)[:-1])
case('m09-adpcm-short', f, [('it', ['[samples]', 'smp 1 len 8 * data %s' % sha(bytes(8))]),
                            ('bass20', ['[samples]', 'smp 1 len 8 * data %s' % sha(adpcm_points(TABLE, CODES[:3] + [0], 8))])])
# cut inside the table, and right after the tag: under BASS's rules the missing bytes are zeros
f = mod(samples=[smp(b'table', 4)], patterns=[pattern(4)], data=b'ADPCM' + bytes([5, 1, 2]))
case('m09-adpcm-table', f, [('it', ['[samples]', 'smp 1 len 8 * data %s' % sha(bytes(8))]),
                            ('bass20', ['[samples]', 'smp 1 len 8 * data %s' % sha(adpcm_points([5, 1, 2] + [0] * 13, [0] * 4, 8))])])
f = mod(samples=[smp(b'tag', 4), smp(b'none', 4)], patterns=[pattern(4)], data=b'ADPCM')
case('m09-adpcm-tag', f, [('it', ['[samples]', 'smp 1 len 8 * data %s' % sha(bytes(8)), 'smp 2 len 8 * data %s' % sha(bytes(8))]),
                          ('bass20', ['[samples]', 'smp 1 len 8 * data %s' % sha(bytes(8)), 'smp 2 len 0 *'])])

# 10: the second of three samples short; the third reads from the same place, or under BASS's rules has no
# data left
f = mod(samples=[smp(b'a', 2), smp(b'b', 100), smp(b'c', 2)], patterns=[pattern(4)],
        data=b'\x01\x02\x03\x04' + b'\x05\x06\x07\x08')
case('m10-short-data', f, [
    ('it', ['[samples]', 'smp 1 len 4 * data %s' % sha(b'\x01\x02\x03\x04'), 'smp 2 len 200 * data %s' % sha(bytes(200)),
            'smp 3 len 4 * data %s' % sha(b'\x05\x06\x07\x08')]),
    ('bass20', ['[profile]', 'modwalk bass differs', '[samples]', 'smp 1 len 4 * data %s' % sha(b'\x01\x02\x03\x04'),
                'smp 2 len 200 * data %s' % sha(b'\x05\x06\x07\x08' + bytes(196)), 'smp 3 len 0 *']),
    ('it -s', ['[samples]', 'smp 1 len 4 * data -', 'smp 2 len 200 * data -', 'smp 3 len 4 * data -']),
    ('bass20 -s', ['[profile]', 'modwalk bass differs', '[samples]', 'smp 1 len 4 * data -', 'smp 2 len 200 * data -',
                   'smp 3 len 0 *'])])

# BASS's rules for samples (7.1), one to a file: a one-word sample, whose bytes belong to the next one, and
# 2-byte loops, which only 1.8 plays, and not at the start of the sample or past its end
f = mod(samples=[smp(b'a', 1), smp(b'b', 2)], patterns=[pattern(4)], data=bytes(range(1, 7)))
case('m16-one-word', f, [('it', ['[samples]', 'smp 1 len 2 * data %s' % sha(b'\1\2'), 'smp 2 len 4 * data %s' % sha(b'\3\4\5\6')])]
     + [(rs, ['[profile]', 'modwalk bass differs', '[samples]', 'smp 1 len 0 *', 'smp 2 len 4 * data %s' % sha(b'\1\2\3\4')])
        for rs in ('bass20', 'bass18')])
for at, loops in ((0, False), (1, True), (3, True), (4, False), (5, False)):
    f = mod(samples=[smp(b'loop', 4, rs=at, rl=1)], patterns=[pattern(4)], data=bytes(8))
    points = '%d %d' % (2 * at, 2 * at + 2) if at < 4 else '0 0'
    case('m16-loop-%d' % (2 * at), f, [
        (rs, ['[profile]', 'modwalk ' + ('schism' if rs == 'it' else 'bass differs' if on else 'bass same'),
              '[samples]', 'smp 1 len 8 loop %s * flags %s *' % (points, 'loop' if on else '-')])
        for rs, on in (('it', False), ('bass20', False), ('bass18', loops))])
# ModPlug ADPCM whose sums leave the 8-bit range: BASS's rules clamp them, the IT rules wrap. The
# second file's stay inside, the last ones at both ends of the range.
steps = [100, 28, 27, 1, -100, -128, -127, -1] + [0] * 8
for name, codes, on in (('over', [0x00, 0x03, 0x54, 0x45], True), ('edge', [0x20, 0x56, 0x40, 0x21], False)):
    f = mod(samples=[smp(b'adpcm', 4), smp(b'after', 2)], patterns=[pattern(4)], data=adpcm_bytes(steps, codes) + b'\1\2\3\4')
    case('m16-adpcm-' + name, f, [
        (rs, ['[profile]', 'modwalk ' + ('schism' if rs == 'it' else 'bass differs' if on else 'bass same'),
              '[samples]', 'smp 1 len 8 * data %s' % sha(adpcm_points(steps, codes, 8, rs != 'it')), 'smp 2 len 4 * data %s' % sha(b'\1\2\3\4')])
        for rs in ('it', 'bass20', 'bass18')]
        + [('bass20 -s', ['[profile]', 'modwalk bass ' + ('differs' if on else 'same')])])

# ---------------------------------------------------------------------------------------------
# Cells (items 11..15)

def cells_case(name, entries, **kw):
    """entries: list of (period, ins, effect, param), one per row on channel 0"""
    cells = {(r, 0): cell(*e) for r, e in enumerate(entries)}
    f = mod(patterns=[pattern(4, cells)], **kw)
    pl, dl, bl = ['[patterns]'], ['[derive it]'], ['[derive bass]']
    for r, e in enumerate(entries):
        p, d, b = cell_lines(r, 0, *e)
        pl.append(p)
        dl.append(d)
        bl.append(b)
    case(name, f, both(pl + dl + bl))


cells_case('m11-periods', [(p, 1, 0, 0) for p in (0, 1, 6, 7, 13, 14, 25, 26, 27, 28, 113, 428, 856, 907, 1712, 4095)])
fx = [(0, 0x1F, 0, 0), (0, 0xF0, 0, 0)]
for e in range(16):
    for q in (0, 0x0F, 0xF0, 0xFF):
        fx.append((0, 0, e, q))
cells_case('m12-effects-0', fx[:64])
sub = [(0, 0, 14, x * 16 + y) for x in range(16) for y in (0, 15)]
sub += [(0, 0, 15, 0x20), (0, 0, 15, 0x21), (0, 0, 12, 0x41)]
cells_case('m12-effects-e', sub)

# 13: pattern data cut short
f = mod(patterns=[pattern(4)])[:-1]
case('m13-truncated', f, both(['[load]', 'result unsupported']))

# 14: short files
f = b'80CH' + bytes(1075)
case('m14-1079-80ch', f, both(['[load]', 'result format-error']))
case('m14-1079-mk', b'M.K.' + bytes(1075), both(['[load]', 'result unsupported']))
case('m14-1079-abcd', b'ABCD' + bytes(1075), both(['[load]', 'result unsupported']))
f = mod(tag=b'1CH', patterns=[])
f = f[:1083]
case('m14-1083', f, both(['[load]', 'result unsupported']))
s3m = bytearray(b'80CH'.ljust(28, b'\0') + b'\x1a\x10\0\0' + bytes(12) + b'SCRM' + bytes(48))
s3m[32] = 1
case('m14-s3m-80ch', bytes(s3m), both(['[load]', 'result format-error']))

# 15: tags only BASS accepts, with distinct finetune and volume bytes in all 31 headers
for t in (b'NSMS', b'M+K+', b'05CH'):
    cb = bass_tag(t)
    hdrs = [smp(b's%d' % k, 0, fine=k, vol=k + 3) for k in range(31)]
    f = pad_untagged(mod(tag=t, samples=hdrs, patterns=[pattern(cb, {(0, 0): cell(428, 1)})]))
    lines = ['[load]', 'result ok', '[profile]', 'modwalk bass differs', '[song]',
             'facts ' + t.hex() + ''.join('%02x%02x' % (k, k + 3) for k in range(31)),
             '[samples]', 'count 15', '[derive bass]', 'samples 31']
    for k in range(31):
        lines.append('smp %d %d 0 %d -1 64 0 0 0 0 silent' % (k + 1, ((k & 15) ^ 8) * 16, k + 3))
    case('m15-bass-only-%s' % tagname(t), f, [
        ('it', ['[load]', 'result ok', '[profile]', 'modwalk schism', '[song]', 'facts ' + t.hex(),
                '[samples]', 'count 15']),
        ('bass20', lines)])
f = pad_untagged(mod(tag=b'00CH', patterns=[pattern(4)]))
case('m15-00ch', f, [('bass20', ['[load]', 'result ok', '[profile]', 'modwalk bass failed',
                                 '[derive bass]', 'unavailable'])])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.mod'), 'wb') as fh:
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
