# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic STM test files of SPEC-load-stm 8 into tests/song/vectors/stm/: for each
# case NAME, NAME.stm and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-stm-vectors.py tests/song/vectors/stm
#
# Each file is a small STM file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-stm and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells, so the expectations cover
# the ones not listed too. The tempo rule is checked against the hash the spec gives for its 240
# results before anything is written.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/stm'


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building files

EMPTY = b'\xfc'


def cell(note=0x40, ins=0, vol=65, fx=0, param=0):
    """a four-byte cell: the note byte, instrument 0..31, volume 0..127, effect 0..15"""
    return bytes([note, (ins << 3) | (vol & 7), ((vol & 0x78) << 1) | fx, param])


def pattern(cells=None, fill=EMPTY):
    """cells: {(row, channel): bytes}"""
    return b''.join((cells or {}).get((r, c), fill) for r in range(64) for c in range(4))


def sample(name=b'', data=b'', length=None, start=0, end=0xFFFF, vol=64, freq=8363, para=None):
    return dict(name=name, data=data, length=len(data) if length is None else length, start=start, end=end, vol=vol,
                freq=freq, para=para)


def stm(name=b'test', tracker=b'!Scream!', ident=0x1A, kind=2, major=2, minor=21, tempo=0x60, npatterns=None, gv=64,
        samples=(), orders=(0, 99), patterns=None):
    patterns = [pattern()] if patterns is None else patterns
    h = name.ljust(20, b'\0')[:20] + tracker + bytes([ident, kind, major, minor, tempo,
                                                      len(patterns) if npatterns is None else npatterns, gv]) + bytes(13)
    size = 64 if minor == 0 else 128
    body = bytes(orders).ljust(size, b'\x63') + b''.join(patterns)
    at = 1040 + len(body)
    blob = b''
    for i in range(31):
        s = samples[i] if i < len(samples) else sample()
        para = s['para']
        if para is None:
            para = 0
            if s['data']:
                blob += bytes(-(at + len(blob)) % 16)
                para = (at + len(blob)) // 16
                blob += s['data']
        h += s['name'].ljust(12, b'\0')[:12] + b'\0\0'
        h += struct.pack('<HHHHBBH', para, s['length'], s['start'], s['end'], s['vol'], 0, s['freq']) + bytes(6)
    assert len(h) == 1040
    return h + body + blob


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']
SLOWDOWN = (50, 25, 15, 10, 7, 6, 4, 3, 3, 2, 2, 2, 2, 1, 1)


def bpm(h, low):
    return 5 * (50 - SLOWDOWN[min(max(h, 1), 15) - 1] * low // 16) // 2


assert sha(''.join('%d %d %d\n' % (h, low, bpm(h, low)) for h in range(1, 16) for low in range(16)).encode()) == \
    'f4ad2f285e93f63b623735ca3d4104d1658554f2cd2ca14498dc570b20ed157a'


def slot(t, p):
    return '..' if t == '-' and p == 0 else '%s:%02x' % (t, p)


def dump_cells(n, rows, cells, form):
    lines = [form % ((r, c) + v) for (r, c), v in sorted(cells.items())]
    width = max([c + 1 for _, c in cells] or [0])
    text = ''.join(line + '\n' for line in lines)
    return ['pattern %d rows %d width %d hash %s' % (n, rows, width, sha(text.encode()))] + lines


def it_effect(e, p):
    if e in (0, 11, 12, 13, 14, 15):
        return ('-', p)
    if e == 1:
        return ('A', p >> 4)
    if e == 2:
        return ('B', p)
    if e == 3:
        return ('C', ((p & 0xF0) * 10 + (p & 15)) % 256)
    if e == 9:
        return ('I', p)
    if p == 0:
        return ('-', 0)
    if e == 4:
        return ('D', p & 15 if p & 15 and p >> 4 else p)
    return ({5: 'E', 6: 'F', 7: 'G', 8: 'H', 10: 'J'}[e], p)


def rows16(o):
    return [' '.join('%03d' % x for x in o[r:r + 16]) for r in range(0, 256, 16)]


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if len(f) < 31 or f[28] not in (0x1A, 2) or f[29] != 2 or f[30] != 2:
        return 'unsupported'
    if any(not 0x20 <= b <= 0x7E for b in f[20:28]):
        return 'format-error'
    d = f + bytes(300000)
    v, t, n, gv = d[31:35]
    if n > 64 or len(f) < 1034:
        return 'format-error'
    if v < 21:
        t = t // 10 * 16 + t % 10
    out = {}
    speed, tempo = max(t >> 4, 1), bpm(t >> 4, t & 15)
    out['song'] = ['flags mono,oldfx,compatgxx', 'speed %d' % speed, 'tempo %d' % tempo, 'globalvol %d' % (gv * 2),
                   'mixvol 48', 'raw %d %d %d 48' % (speed, tempo, gv), 'pansep 64', 'restart 0', 'created -', 'facts -']
    out['channels'] = ['%d %d 64 - 0 64 0' % (c, 256 * (c & 1)) for c in range(4)] + \
        ['%d 128 64 mute 0 64 0' % c for c in range(4, 64)]
    size = 64 if v == 0 else 128
    # the last record's 6 spare bytes are skipped by 4 and then 2, where that many are there
    at = 1034
    for step in (4, 2):
        if at + step <= len(f):
            at += step
    orders = list(d[at:at + size]) + [255] * (256 - size)
    play = [255 if o >= 64 else o for o in orders]
    out['orders'] = ['length %d' % size] + rows16(orders)
    out['derive it'] = ['orders %d' % max([i + 1 for i in range(256) if play[i] != 255] or [0])] + rows16(play)
    out['patterns'] = []
    at += size
    for i in range(n):
        stored, played = {}, {}
        for k in range(256):
            r, c = divmod(k, 4)
            b = d[at:at + 4]
            at += 1 if b[0] in (251, 252, 253) else 4
            if b[0] == 252:
                continue
            if b[0] == 253:
                stored[r, c] = ('^^^', 0, '..', '..')
                played[r, c] = ['^^^', 0, '..', ('-', 0)]
                continue
            if b[0] == 251:
                b = bytes(4)
            m = (b[0] >> 4) * 12 + (b[0] & 15) + 36
            note = '...' if b[0] >= 254 else '~~~' if m >= 120 else '%s%d' % (NAMES[m % 12], m // 12)
            vol = (b[1] & 7) + (b[2] >> 4) * 8
            vol = '..' if vol > 64 else 'v:%02x' % vol
            stored[r, c] = (note, b[1] >> 3, vol, 't%x:%02x' % (b[2] & 15, b[3]))
            played[r, c] = [note, b[1] >> 3, vol, it_effect(b[2] & 15, b[3])]
            if b[2] & 15 == 1:
                played[r, c].append(bpm(b[3] >> 4, b[3] & 15))
        for r in range(64):
            for c in range(4):
                if len(played.get((r, c), ())) == 5:
                    free = 0
                    while played.get((r, free), [0, 0, 0, ('-', 0)])[3][0] != '-':
                        free += 1
                    played.setdefault((r, free), ['...', 0, '..', None])[3] = ('T', played[r, c][4])
        out['patterns'] += dump_cells(i, 64, stored, '%d %d %s %03d %s %s .. ..')
        out['derive it'] += dump_cells(i, 64, {
            k: (x[0], x[1], x[2], slot(*x[3])) for k, x in played.items()
            if x[0] != '...' or x[1] or x[2] != '..' or x[3] != ('-', 0)}, '%d %d %s %03d %s %s')
    out['samples'] = ['count 31']
    out['text'] = ['title "%s"' % f[:20].split(b'\0')[0].decode('cp437'), 'message 0 ' + sha(b'')]
    at = min(at, len(f))
    for i in range(31):
        h = d[48 + 32 * i:80 + 32 * i]
        name = h[:12].replace(b'\xff', b' ').split(b'\0')[0].decode('cp437')
        para, length, start, end, vol, _, freq = struct.unpack('<HHHHBBH', h[14:26])
        loop = start < length and end != 0xFFFF and start < end
        if loop:
            end = min(end, length)
        data = '-'
        if length < 3:
            length = 0
        else:
            if para * 16 <= len(f):
                at = para * 16
            pts = f[at:at + length]
            if len(pts) == length:
                at += length
            else:
                pts = bytes(length)
            data = sha(pts)
            end = min(end, length)
            if start >= end:
                start = end = 0
        out['samples'].append('smp %d len %d loop %d %d sus 0 0 tune hz:%d vol %d rawvol %d gvol 64 pan 0 rawpan 0 '
                              'flags %s vib sine 0 0 0 adlib - origin stm data %s'
                              % (i + 1, length, start, end, freq, vol * 4, vol, 'loop' if loop else '-', data))
        out['text'].append('smp %d "%s" "%s"' % (i + 1, name, name))
    return out


cases = []


def case(name, data, rulesets=('it',)):
    want = read(data)
    lines = ['[load]']
    if isinstance(want, str):
        lines += ['result ' + want]
    else:
        # only the IT rules play an STM, so the profile says `it` whatever was asked for
        lines += ['result ok', 'format stm', 'ruleset it', '[profile]', 'source stm', 'codepage cp437']
        for section in ('song', 'channels', 'orders', 'patterns', 'samples', 'derive it', 'text'):
            lines += ['[%s]' % section] + want[section]
        lines += ['[derive bass]', 'unavailable', '[info]', 'bassread none']
    cases.append((name, data, [(rs, lines) for rs in rulesets]))


# ---------------------------------------------------------------------------------------------
# Detection (1)

pts = bytes((i * 29 + 3) & 255 for i in range(90))
base = stm(name=b'a title of 20 bytes!', samples=[sample(b'one', pts[:40], start=8, end=40), sample(b'two', pts[40:49])],
           patterns=[pattern({(0, 0): cell(0x40, 1, 64), (5, 3): cell(0x3B, 2, 20, 4, 0x02)})])
case('r00-minimal', base, ('it', 'bass20', 'bass18'))
case('r01-id-2', base[:28] + b'\x02' + base[29:])
for at, v, name in ((28, 3, 'id-3'), (29, 1, 'song-only'), (30, 1, 'version-1')):
    # cut short of what an untagged MOD needs, which such a file is tried as next
    case('r01-' + name, (base[:at] + bytes([v]) + base[at + 1:])[:590])
for at, v, name in ((20, 0x1F, 'low'), (27, 0x7F, 'high'), (24, 0, 'nul')):
    case('r01-tracker-' + name, base[:at] + bytes([v]) + base[at + 1:])
case('r01-tracker-edges', base[:20] + b' ~BMOD2S' + base[28:])
spare = base[:1034] + bytes(range(1, 7)) + base[1040:]
for n in (30, 31, 48, 1033, 1034, 1035, 1036, 1037, 1039, 1040):
    case('r01-%d-bytes' % n, spare[:n])

# ---------------------------------------------------------------------------------------------
# Header (2) and orders (3)

for minor in (0, 20, 21):
    for t in (0, 0x60, 96, 159, 255):
        if (minor, t) not in ((0, 96), (20, 96), (21, 96)):
            case('r02-v%d-tempo-%d' % (minor, t), stm(minor=minor, tempo=t))
case('r02-volume-255', stm(gv=255))
case('r02-patterns-0', stm(patterns=[]))
case('r02-patterns-64-huge', stm(patterns=[pattern()] * 64, orders=(0, 63, 64)))
case('r02-patterns-65', stm(npatterns=65))
case('r03-orders', stm(orders=(0, 1, 63, 64, 0, 254, 255, 0), patterns=[pattern()] * 2))
case('r03-orders-64', stm(minor=0, orders=(0,) * 64))

# ---------------------------------------------------------------------------------------------
# Samples (4)

case('r04-names', stm(samples=[sample(b'twelve chars'), sample(b'a\xffb\xff\0c'), sample(b'\0hidden'), sample(b'\xff\xff')]))
loops = [(20, 0, 0xFFFF), (20, 4, 0xFFFE), (20, 4, 20), (20, 4, 21), (20, 20, 30), (20, 9, 9), (20, 10, 4), (0, 0, 5)]
case('r04-loops', stm(samples=[sample(b'l', pts[:n], start=a, end=b) for n, a, b in loops]))
case('r04-volume-freq', stm(samples=[sample(b'v', pts[:4], vol=v, freq=q) for v, q in ((0, 0), (65, 8448), (255, 65535))]))
case('r04-lengths', stm(samples=[sample(b's%d' % n, pts[:n]) for n in (1, 2, 3, 4)]))
# without sample data the lengths stay
cases[-1][2].append(('it -s', ['[samples]', 'smp 1 len 1 * data -', 'smp 2 len 2 * data -', 'smp 3 len 3 * data -']))
case('r04-past-end', stm(samples=[sample(b'far', length=6, para=0xFFF0), sample(b'also', length=4, para=0xFFFF)]) + pts)
case('r04-short-data', stm(samples=[sample(b'fits', pts[:16]), sample(b'long', pts[:40])])[:-5])

# ---------------------------------------------------------------------------------------------
# Cells (5)

case('r05-notes', stm(patterns=[pattern({(i, c): cell(v, i & 31, 64) for c, vs in enumerate(
    ((0, 0x0B, 0x0C, 0x7B, 0x6F, 0x70), (0x80, 0x8F, 0x90, 0xFA), (0xFE, 0xFF))) for i, v in enumerate(vs)})]))
case('r05-volumes', stm(patterns=[pattern({(v // 2, v % 2): cell(0xFF, 0, v) for v in range(128)})]))
ends = {(0, 0): b'\xfb', (0, 3): b'\xfd', (1, 0): b'\xfd', (1, 3): b'\xfb', (2, 0): b'\xfc', (63, 0): b'\xfd', (63, 3): b'\xfb'}
full = cell(0x45, 3, 33, 5, 0x12)
case('r05-one-byte', stm(patterns=[pattern(ends, full), pattern({(63, 3): full}, b'\xfd'), pattern({}, full)],
                         orders=(0, 1, 2)))
case('r05-one-byte-cut', stm(patterns=[pattern(ends, full), pattern({}, full)], orders=(0, 1))[:1040 + 128 + 700])

# ---------------------------------------------------------------------------------------------
# Effects (6)

PARAMS = (0, 1, 0x10, 0x3F, 0xFF, 0x05, 0x50, 0x66)
grid = {}
for e in range(16):
    for i, p in enumerate(PARAMS):
        grid[(e * 8 + i) // 2, (i & 1) * 2] = cell(0xFF, 0, 65, e, p)
case('r06-effects', stm(patterns=[pattern(grid)]))
A, D = cell(0xFF, 0, 65, 1, 0x64), cell(0xFF, 0, 65, 4, 1)
A2, D0 = cell(0xFF, 0, 65, 1, 0x3F), cell(0xFF, 0, 65, 4, 0)
rows = [(A,), (A, A2), (A, A2, A, A2), (A, D, D, D), (D, D, D, A), (D, A2, D, A), (D0, A), (EMPTY, D, A), (D, D, A2, D0),
        (cell(0xFF, 0, 65, 1, 0),), (cell(0xFF, 0, 65, 15, 9), A), (b'\xfd', A)]
case('r06-tempo', stm(patterns=[pattern({(r, c): v for r, row in enumerate(rows) for c, v in enumerate(row)})]))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (8)

for n in (1041, 1100, 1168, 1200, 1430, len(base) - 20):
    case('r07-cut-%d' % n, base[:n])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.stm'), 'wb') as fh:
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
