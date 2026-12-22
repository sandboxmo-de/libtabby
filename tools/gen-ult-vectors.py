# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic ULT test files of SPEC-load-ult 7 into tests/song/vectors/ult/: for each
# case NAME, NAME.ult and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-ult-vectors.py tests/song/vectors/ult
#
# Each file is a small ULT file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-ult and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells, so the expectations cover
# the ones not listed too.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

from it_columns import place

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/ult'


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building files

def event(note=0, ins=0, first=(0, 0), second=(0, 0), repeat=None):
    b = b'' if repeat is None else bytes([0xFC, repeat])
    return b + bytes([note, ins, first[0] | second[0] << 4, first[1], second[1]])


BLANK = event(repeat=64)
PTS = bytes((i * 37 + 5) & 255 for i in range(200))


def sample(name=b'', dos=b'', data=b'', loop=(0, 0), size=None, vol=200, flags=0, freq=8363, fine=0):
    """size: the start and end in points, for one that isn't as long as its data"""
    a, b = size or (0, len(data) // (2 if flags & 4 else 1))
    return dict(head=(name.ljust(32, b'\0')[:32] + dos.ljust(12, b'\0')[:12]
                      + struct.pack('<4I2B', loop[0], loop[1], a, b, vol, flags), freq, fine), data=data)


def ult(version=4, title=b'test', message=(), samples=(), orders=(0, 255), channels=2, patterns=1, pans=None, events=None):
    """events: a list with the events of each channel in each pattern, channel by channel"""
    f = b'MAS_UTrack_V00' + b'%d' % version + title.ljust(32, b'\0')[:32]
    f += bytes([len(message)]) + b''.join(m.ljust(32, b'\0')[:32] for m in message) + bytes([len(samples)])
    for s in samples:
        head, freq, fine = s['head']
        f += head + (struct.pack('<H', freq) if version == 4 else b'') + struct.pack('<h', fine)
    f += bytes(orders).ljust(256, b'\xff') + bytes([channels - 1, patterns - 1])
    if version >= 3:
        f += bytes(range(channels)) if pans is None else bytes(pans)
    f += b''.join(events or []) + BLANK * (channels * patterns - len(events or []))
    return f + b''.join(s['data'] for s in samples)


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']


def note_text(n):
    return '...' if n == 0 else '%s%d' % (NAMES[(n - 1) % 12], (n - 1) // 12)


def slot(t, p):
    return '..' if t == '-' and p == 0 else '%s:%02x' % (t, p)


def dump_cells(n, rows, cells, form):
    lines = [form % ((r, c) + v) for (r, c), v in sorted(cells.items())]
    width = max([c + 1 for _, c in cells] or [0])
    text = ''.join(line + '\n' for line in lines)
    return ['pattern %d rows %d width %d hash %s' % (n, rows, width, sha(text.encode()))] + lines


def convert(c, p):
    """one command by the table of SPEC-load-ult 5"""
    x, y = p >> 4, p & 15
    if c == 14:
        return {1: ('F', 0xF0 + y), 2: ('E', 0xF0 + y), 8: ('S', 0x60 + y), 9: ('Q', y), 10: ('D', y * 16 + 15),
                11: ('D', 0xF0 + y), 12: ('S', p), 13: ('S', p)}.get(x, (None, 0))
    if c in (5, 6, 8) or (c == 0 and p == 0):
        return None, 0
    return {0: ('J', p), 1: ('F', p), 2: ('E', p), 3: ('G', max(p, 1)), 4: ('H', p), 7: ('R', p), 9: ('O', p),
            10: ('D', x * 16 if x else p), 11: ('X', 17 * y), 12: ('!', p // 4), 13: ('C', 10 * x + y),
            15: ('T' if p >= 0x30 else 'A', p)}[c]


def merge(one, two):
    """the volume command and the effect of a cell with two commands"""
    v, e = convert(*one), convert(*two)
    if v[0] == 'O' and e[0] == 'O':
        v, e = (None, 0), ('O', min((v[1] * 256 + e[1]) >> 6, 255))
    elif v[0] == 'O':
        v = 'O', min(4 * v[1], 255)
    elif e[0] == 'O':
        e = 'O', min(4 * e[1], 255)
    elif v[0] == e[0]:
        e = None, 0
    if e[0] == '!' or (e[0] is None and v[0] != '!'):
        v, e = e, v
    v, e = [(None, 0) if k[0] is None else k for k in (v, e)]
    vol, fx = place(v, e)
    return vol, ('-' if fx[0] is None else fx[0], fx[1])


def text_line(b):
    return b.split(b'\0')[0].rstrip(b' \t\r\n') + b'\n'


def rows16(o):
    return [' '.join('%03d' % x for x in o[r:r + 16]) for r in range(0, 256, 16)]


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if f[:14] != b'MAS_UTrack_V00':
        return 'unsupported'
    if f[14:15] not in (b'1', b'2', b'3', b'4'):
        return 'format-error'
    v = f[14] - 48
    if len(f) < 48:
        return 'format-error'
    lines = f[47]
    at = 48 + 32 * lines
    if len(f) <= at:
        return 'format-error'
    s, step = f[at], 66 if v == 4 else 64
    heads = [f[at + 1 + step * i:at + 1 + step * (i + 1)] for i in range(s)]
    at += 1 + step * s
    orders, counts = list(f[at:at + 256]), f[at + 256:at + 258]
    if len(counts) < 2 or counts[0] > 31 or counts[1] > 239:
        return 'format-error'
    channels, patterns = counts[0] + 1, counts[1] + 1
    at += 258
    out = {}
    out['song'] = ['flags oldfx,compatgxx', 'speed 6', 'tempo 125', 'globalvol 128', 'mixvol 48', 'raw 6 125 128 48',
                   'pansep 128', 'restart 0', 'created -', 'facts %02x' % v]
    pans = [(64, 0), (192, 0)] * 16
    if v >= 3:
        nibbles = [b & 15 for b in f[at:at + channels]] + [15] * channels
        pans = [(16 * b + 8, b) for b in nibbles]
        at += channels
    out['channels'] = ['%d %d 64 - %d 64 0' % (c, pans[c][0], pans[c][1]) for c in range(channels)] + \
        ['%d 128 64 mute 0 64 0' % c for c in range(channels, 64)]
    out['orders'] = ['length 256'] + rows16(orders)
    out['derive it'] = ['orders %d' % max([i + 1 for i in range(256) if orders[i] != 255] or [0])] + rows16(orders)

    msg = b''
    for i in range(lines):
        if len(msg) + 33 >= 8000:
            break
        msg += text_line(f[48 + 32 * i:80 + 32 * i])
    msg = msg.replace(b'\r', b'\n').decode('cp437').encode()
    out['text'] = ['title "%s"' % f[15:40].split(b'\0')[0].decode('cp437'), 'message %d %s' % (len(msg), sha(msg))]

    # events, until the first one that's cut
    cells = [{} for _ in range(patterns)]
    at = min(at, len(f))
    cut = False
    for c in range(channels):
        for p in range(patterns):
            r = 0
            while r < 64 and not cut:
                n, head = 1, f[at:at + 2]
                k = at
                if head[:1] == b'\xfc':
                    n, k = (head[1] if len(head) > 1 else 0), at + 2
                e = f[k:k + 5]
                if len(e) < 5:
                    cut, at = True, len(f)
                    break
                at = k + 5
                for _ in range(n):
                    if r < 64:
                        cells[p][r, c] = (e[0] + 24 if 1 <= e[0] <= 96 else 0, e[1], (e[2] & 15, e[3]), (e[2] >> 4, e[4]))
                    r += 1
    out['patterns'] = []
    for p in range(patterns):
        stored, played = {}, {}
        for key, (note, ins, one, two) in cells[p].items():
            a, b = ['..' if k == (0, 0) else 'u%x:%02x' % k for k in (one, two)]
            if note or ins or a != '..' or b != '..':
                stored[key] = (note_text(note), ins, a, b)
            vol, fx = merge(one, two)
            if note or ins or vol != ('-', 0) or fx != ('-', 0):
                played[key] = (note_text(note), ins, slot(*vol), slot(*fx))
        out['patterns'] += dump_cells(p, 64, stored, '%d %d %s %03d %s %s .. ..')
        out['derive it'] += dump_cells(p, 64, played, '%d %d %s %03d %s %s')

    out['samples'] = ['count %d' % s]
    for i, h in enumerate(heads):
        ls, le, a, b, vol, flags = struct.unpack('<4I2B', h[44:62])
        freq = struct.unpack('<H', h[62:64])[0] * 2 % 65536 if v == 4 else 16726
        fine = struct.unpack('<h', h[-2:])[0]
        c5 = int(freq * 2 ** (fine / 393216)) if fine else freq
        size, data = max(b - a, 0), '-'
        if size:
            wide = flags >> 2 & 1
            if wide:
                ls, le = ls // 2, le // 2
            loop, pp = flags >> 3 & 1, flags >> 4 & 1
            raw = f[at:at + size * (1 + wide)]
            if len(raw) == size * (1 + wide):
                at += len(raw)
            else:
                raw = bytes(size * (1 + wide))
            data = sha(raw)
            le = min(le, size)
            if ls >= le:
                ls = le = loop = pp = 0
            rawvol = vol
        else:
            ls = le = wide = loop = pp = 0
            vol, rawvol, c5 = 256, 64, 8363
        out['samples'].append('smp %d len %d loop %d %d sus 0 0 tune hz:%d vol %d rawvol %d gvol 64 pan 0 rawpan 0 '
                              'flags %s vib sine 0 0 0 adlib - origin ult data %s'
                              % (i + 1, size, ls, le, c5, vol, rawvol,
                                 ','.join(x for x, on in (('16bit', wide), ('loop', loop), ('pingpong', pp)) if on) or '-', data))
        out['text'].append('smp %d "%s" "%s"' % ((i + 1,) + tuple(b.split(b'\0')[0].decode('cp437') for b in (h[:31], h[32:44]))))
    return out


cases = []


def case(name, data, rulesets=('it',)):
    want = read(data)
    lines = ['[load]']
    if isinstance(want, str):
        lines += ['result ' + want]
    else:
        # only the IT rules play a ULT, so the profile says `it` whatever was asked for
        lines += ['result ok', 'format ult', 'ruleset it', '[profile]', 'source ult', 'codepage cp437']
        for section in ('song', 'channels', 'orders', 'patterns', 'samples', 'derive it', 'text'):
            lines += ['[%s]' % section] + want[section]
        lines += ['[derive bass]', 'unavailable', '[info]', 'bassread none']
    cases.append((name, data, [(rs, lines) for rs in rulesets]))


# ---------------------------------------------------------------------------------------------
# Versions and the header (1, 2)

smps = [sample(b'one', b'ONE.SAM', PTS[:40], (8, 40), flags=8), sample(b'two', b'TWO.SAM', PTS[40:60], flags=4)]
play = [event(25, 1, (12, 160)) + event(37, 2, (0, 0x37), (10, 3), 10) + event(repeat=53), event(96, 1, (15, 4)) + event(repeat=63)]
for v in (1, 2, 3, 4):
    case('u00-version-%d' % v, ult(v, samples=smps, events=play, message=[b'a line']), ('it', 'bass20', 'bass18') if v == 4 else ('it',))
base = ult(samples=smps, events=play, message=[b'a line'])
for d in (b'0', b'5', b'A'):
    case('u01-digit-%s' % d.decode(), base[:14] + d + base[15:])
case('u01-mark', b'MAS_UTrack_V01' + base[14:500])
case('u02-title', ult(title=b'a title that is 32 bytes long, no'))
case('u02-title-nul', ult(title=b'short\0hidden'))
case('u02-message', ult(message=[b'first \t', b'', b'x' * 32, b'a\0hidden', b'b\rc']))
case('u02-message-255', ult(message=[b'line %d' % i + b'.' * 25 for i in range(255)]))
case('u03-orders', ult(orders=[0, 1, 254, 0, 200, 255, 1], patterns=2))
for c in (1, 31, 32, 33):
    case('u03-channels-%d' % c, ult(channels=c, events=[event(1 + i, i + 1, repeat=64) for i in range(c)]))
case('u03-pans', ult(3, channels=4, pans=[0x00, 0xF5, 0x1F, 0x08]))
case('u03-patterns-240-huge', ult(channels=1, patterns=240, orders=(0, 239)))
case('u03-patterns-241', ult(channels=1, patterns=241)[:2000])

# ---------------------------------------------------------------------------------------------
# Samples (3)

case('u04-names', ult(samples=[sample(b'n' * 32, b'd' * 12, b'abc'), sample(b'\0hidden', b'\0x', b'abc'), sample(b'empty', b'E.SAM'),
                               sample(b'\x80', b'\x81', b'abc')]))
case('u04-sizes', ult(samples=[sample(b's', data=PTS[:20], size=x) for x in ((5, 25), (0, 20))] + [
    sample(b'none', size=x) for x in ((0, 0), (7, 7), (9, 3), (0xFFFFFFFF, 1))] + [sample(b'last', data=PTS[:8])]))
case('u04-volumes', ult(samples=[sample(b'v', data=b'abcd', vol=v) for v in (0, 64, 128, 255)]))
loops = [(0, 20, 8), (4, 16, 24), (4, 40, 8), (10, 10, 8), (12, 4, 24), (4, 16, 0), (4, 16, 16), (30, 40, 8)]
case('u04-loops', ult(samples=[sample(b'l', data=PTS[:20], loop=(a, b), flags=f) for a, b, f in loops]))
case('u04-loops-16', ult(samples=[sample(b'l', data=PTS[:40], loop=(a, b), flags=f | 4) for a, b, f in loops]))
rates = [(q, t) for q in (0, 8363, 32767, 32768, 65535) for t in (-32768, -1, 0, 1, 32767)]
for v in (3, 4):
    case('u04-rates-%d' % v, ult(v, samples=[sample(b'r', data=b'ab', freq=q, fine=t) for q, t in rates]))
case('u04-short-data', ult(samples=[sample(b'long', data=PTS[:60]), sample(b'fits', data=PTS[:10])])[:-20])

# ---------------------------------------------------------------------------------------------
# Events (4)

case('u05-notes', ult(channels=1, events=[b''.join(event(b, 3) for b in (0, 1, 96, 97, 250, 251, 253, 255)) + event(repeat=56)]))
# a count of 0 fills nothing, and 0xFC after a count is a note byte like any other
case('u05-repeats', ult(channels=3, patterns=2, events=[
    event(1, 1, repeat=0) + event(2, 2, repeat=1) + event(3, 3, repeat=65), event(4, 4, repeat=255), event(5, 5, repeat=64),
    event(6, 6, repeat=63) + event(7, 7, repeat=2), event(0xFC, 8, repeat=64), event(9, 9) + event(repeat=63)]))

# ---------------------------------------------------------------------------------------------
# Commands (5)

PARAMS = (0, 1, 0x0F, 0x10, 0x2F, 0x30, 0x40, 0x8F, 0xFF)
every = [(c, p) for c in range(16) for p in PARAMS] + [(14, x * 16 + y) for x in range(16) for y in (0, 5, 15)]
for name, cells in (('first', [(k, (0, 0)) for k in every]), ('second', [((0, 0), k) for k in every]), ('both', [(k, k) for k in every])):
    cols = [cells[i:i + 64] for i in range(0, len(cells), 64)]
    case('u06-%s' % name, ult(channels=len(cols), events=[b''.join(event(0, 0, a, b) for a, b in col) + (event(repeat=64 - len(col)) if len(col) < 64 else b'')
                                                         for col in cols]))
pairs = [((a, 0x23), (b, 0x41)) for a in range(16) for b in range(16)] + [((a, 0x90), (b, 0x05)) for a in range(16) for b in range(16)]
pairs += [((9, p), (9, q)) for p in (0, 1, 3, 4, 255) for q in (0, 63, 64, 255)]
cols = [pairs[i:i + 64] for i in range(0, len(pairs), 64)]
case('u06-pairs', ult(channels=len(cols), events=[b''.join(event(0, 0, a, b) for a, b in col) + (event(repeat=64 - len(col)) if len(col) < 64 else b'')
                                                 for col in cols]))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (7)

at = base.index(b'\0\xff' + b'\xff' * 250) + 258    # the pans
for n in (14, 15, 40, 47, 48, 80, 81, 150, at - 257, at - 1, at, at + 1, at + 2, at + 3, at + 7, at + 8, at + 10, at + 14, at + 20, at + 25,
          len(base) - 30, len(base) - 5):
    case('u07-cut-%d' % n, base[:n])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.ult'), 'wb') as fh:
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
