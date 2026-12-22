# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic OKT test files of SPEC-load-okt 8 into tests/song/vectors/okt/: for each
# case NAME, NAME.okt and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-okt-vectors.py tests/song/vectors/okt
#
# Each file is a small OKT file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-okt and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells, so the expectations cover
# the ones not listed too.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/okt'


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building files

def chunk(tag, data, size=None):
    return tag + struct.pack('>I', len(data) if size is None else size) + data


def words(*v):
    return struct.pack('>%dH' % len(v), *v)


def sample(name=b'', length=0, start=0, count=0, vol=64, mode=1):
    return name.ljust(20, b'\0')[:20] + struct.pack('>I4H', length, start, count, vol, mode)


def pattern(cells=None, rows=64, channels=4, count=None):
    """cells: {(row, channel): (note, instrument, effect, parameter)}"""
    b = bytearray(4 * rows * channels)
    for (r, c), v in (cells or {}).items():
        b[4 * (r * channels + c):4 * (r * channels + c) + 4] = bytes(v)
    return chunk(b'PBOD', words(rows if count is None else count) + bytes(b))


PTS = bytes((i * 37 + 5) & 255 for i in range(200))


def okt(flags=(0, 0, 0, 0), samples=(), speed=6, orders=(0,), patterns=None, bodies=(), plen=None):
    """the chunks in the order Oktalyzer writes them"""
    f = b'OKTASONG' + chunk(b'CMOD', words(*flags)) + chunk(b'SAMP', b''.join(samples)) + chunk(b'SPEE', words(speed))
    patterns = [pattern()] if patterns is None else patterns
    f += chunk(b'SLEN', words(len(patterns))) + chunk(b'PLEN', words(len(orders) if plen is None else plen))
    f += chunk(b'PATT', bytes(orders).ljust(128, b'\0'))
    return f + b''.join(patterns) + b''.join(chunk(b'SBOD', b) for b in bodies)


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']
KEYS = '0123456789abcdefghijklmnopqrstuvwxyz'


def slot(t, p):
    return '..' if t == '-' and p == 0 else '%s:%02x' % (t, p)


def note_text(n):
    if n == 0:
        return '...'
    if n > 120:
        return {254: '^^^', 255: '==='}.get(n, '~~~')
    n += 47 if n <= 36 else -1
    return '%s%d' % (NAMES[n % 12], n // 12)


def dump_cells(n, rows, cells, form):
    lines = [form % ((r, c) + v) for (r, c), v in sorted(cells.items())]
    width = max([c + 1 for _, c in cells] or [0])
    text = ''.join(line + '\n' for line in lines)
    return ['pattern %d rows %d width %d hash %s' % (n, rows, width, sha(text.encode()))] + lines


def it_effect(e, p):
    """((volume), (effect)) of an effect other than the release"""
    none = ('-', 0)
    y = p & 15
    if e == 31:
        if p <= 0x40:
            return ('v', p), none
        kind = {4: y, 5: y << 4, 6: 0xF0 + min(y, 14), 7: (min(y, 14) << 4) + 15}.get(p >> 4)
        return none, none if kind is None else ('D', kind)
    if e == 0:
        return none, ('-', p)
    if e in (1, 2, 12, 13, 30, 21, 17):
        if p == 0:
            return none, none
        few = min(p, 15)
        return none, {1: ('F', min(p, 0xDF)), 2: ('E', min(p, 0xDF)), 12: ('J', p), 13: (')', 0x10 + few),
                      30: ('(', 0x10 + few), 21: (')', 0x50 + few), 17: ('(', 0x50 + few)}[e]
    if e == 15:
        return none, ('S', 1 if p else 0)
    return none, ({25: 'B', 28: 'A'}.get(e, '?'), p)


def rows16(o):
    return [' '.join('%03d' % x for x in o[r:r + 16]) for r in range(0, 256, 16)]


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if f[:8] != b'OKTASONG':
        return 'unsupported'
    first, pbod, sbod = {}, [], []
    at = 8
    while at + 8 <= len(f):
        tag, size = f[at:at + 4], struct.unpack('>I', f[at + 4:at + 8])[0]
        at += 8
        if tag == b'PBOD':
            pbod.append((at, size))
        elif tag == b'SBOD':
            if size:
                sbod.append((at, size))
        else:
            first.setdefault(tag, (at, size))
        at += size
    if b'CMOD' not in first or b'SPEE' not in first:
        return 'format-error'
    d = f + bytes(20000)

    def word(p):
        return struct.unpack('>H', d[p:p + 2])[0]
    out = {}
    speed = min(max(word(first[b'SPEE'][0]), 1), 255)
    # the channels: a flag's first byte, and its second when that's 0
    p, pans, flags = first[b'CMOD'][0], [], []
    for side in (0, 256, 256, 0):
        on = 0
        for _ in range(2):
            p += 1
            if p > len(f) or f[p - 1]:
                on = 1
                break
        flags.append(on)
        pans += [side] * (1 + on)
    out['channels'] = ['%d %d 64 - 0 64 0' % x for x in enumerate(pans)] + \
        ['%d 128 64 mute 0 64 0' % c for c in range(len(pans), 64)]
    at, size = first.get(b'SAMP', (0, 0))
    heads = [d[at + 32 * i:at + 32 * i + 32] for i in range(min(size // 32, 255))]
    out['song'] = ['flags -', 'speed %d' % speed, 'tempo 125', 'globalvol 128', 'mixvol 48', 'raw %d 125 128 48' % speed,
                   'pansep 64', 'restart 0', 'created -',
                   'facts ' + (bytes(flags) + b''.join(h[30:32] for h in heads)).hex()]
    count = min(word(first[b'PLEN'][0]), 256) if b'PLEN' in first else 0
    at, size = first.get(b'PATT', (0, 0))
    orders = (list(f[at:at + size]) + [255] * 256)[:count]
    orders += [255] * (256 - count)
    out['orders'] = ['length %d' % count] + rows16(orders)
    out['derive it'] = ['orders %d' % max([i + 1 for i in range(256) if orders[i] != 255] or [0])] + rows16(orders)

    out['patterns'] = []
    for n, (at, size) in enumerate(pbod[:240]):
        rows = min(max(word(at), 1), 200) if size else 64
        stored, played = {}, {}
        for k in range(rows * len(pans) if size else 0):
            p = at + 2 + 4 * k
            b = list(f[p:p + 4]) + [None] * (4 - len(f[p:p + 4]))
            cut = b[2] is None
            note, ins, fx, par = [255 if x is None else x for x in b]
            key = divmod(k, len(pans))
            ins = (ins + 1) % 256 if 1 <= note <= 36 else 0
            fx = ('-', 255) if cut else ('-', 0) if fx == par == 0 else ('o' + KEYS[fx] if fx < 36 else 'o%02x' % fx, par)
            if note or fx != ('-', 0):
                stored[key] = (note_text(note), ins, slot(*fx))
                if cut:
                    played[key] = (note_text(note), ins, '..', slot(*fx))
                elif b[2] == 27:
                    played[key] = ('===', 0, '..', '..')
                else:
                    v, e = it_effect(b[2], par)
                    played[key] = (note_text(note), ins, slot(*v), slot(*e))
            if cut:
                break
        out['patterns'] += dump_cells(n, rows, stored, '%d %d %s %03d .. %s .. ..')
        out['derive it'] += dump_cells(n, rows, {k: v for k, v in played.items() if v != ('...', 0, '..', '..')},
                                       '%d %d %s %03d %s %s')

    out['samples'] = ['count %d' % len(heads)]
    out['text'] = ['title ""', 'message 0 ' + sha(b'')]
    for i, h in enumerate(heads):
        length, start, loop, vol, mode = struct.unpack('>I4H', h[20:])
        length &= ~1
        sus = loop > 2 and start + loop < length
        a, b = (2 * start, 2 * (start + loop)) if sus else (0, 0)
        data = '-'
        if length:
            if sbod:
                at, size = sbod.pop(0)
                length = min(length, size)
                pts = f[at:at + length]
                if len(pts) < length:
                    pts = bytes(length)
                if mode in (0, 2):
                    pts = bytes(min(max(2 * ((x ^ 128) - 128), -128), 127) & 255 for x in pts)
                data = sha(pts)
                b = min(b, length)
                if a >= b:
                    a = b = 0
                    sus = False
            else:
                length = 0
        out['samples'].append('smp %d len %d loop 0 0 sus %d %d tune hz:8287 vol %d rawvol %d gvol 64 pan 0 rawpan 0 '
                              'flags %s vib sine 0 0 0 adlib - origin okt data %s'
                              % (i + 1, length, a, b, min(vol, 64) * 4, vol & 255, 'sus' if sus else '-', data))
        out['text'].append('smp %d "%s" ""' % (i + 1, h[:20].split(b'\0')[0].decode('cp437')))
    return out


cases = []


def case(name, data, rulesets=('it',)):
    want = read(data)
    lines = ['[load]']
    if isinstance(want, str):
        lines += ['result ' + want]
    else:
        # only the IT rules play an OKT, so the profile says `it` whatever was asked for
        lines += ['result ok', 'format okt', 'ruleset it', '[profile]', 'source okt', 'codepage cp437']
        for section in ('song', 'channels', 'orders', 'patterns', 'samples', 'derive it', 'text'):
            lines += ['[%s]' % section] + want[section]
        lines += ['[derive bass]', 'unavailable', '[info]', 'bassread none']
    cases.append((name, data, [(rs, lines) for rs in rulesets]))


# ---------------------------------------------------------------------------------------------
# Detection and chunks (1, 2)

one = pattern({(0, 0): (1, 0, 0, 0), (3, 1): (36, 1, 31, 32), (63, 3): (13, 1, 28, 5)})
smps = [sample(b'a name of 20 bytes, o', 40, 4, 8, 64, 1), sample(b'two', 30, vol=20, mode=0)]
base = okt(samples=smps, patterns=[one], bodies=[PTS[:40], PTS[40:70]])
case('k00-minimal', base, ('it', 'bass20', 'bass18'))
case('k01-mark', b'OKTASONK' + base[8:500])
case('k01-only-mark', base[:8])
flags = chunk(b'CMOD', words(0, 0, 0, 0))
speed = chunk(b'SPEE', words(6))
case('k01-no-cmod', b'OKTASONG' + speed + one)
case('k01-no-spee', b'OKTASONG' + flags + one)
case('k01-two-chunks', b'OKTASONG' + flags + speed)
# any order; a second chunk of a kind and unknown ones don't count
mixed = b'OKTASONG' + chunk(b'SBOD', PTS[:20]) + one + chunk(b'XXXX', b'odd') + chunk(b'PATT', b'\0\0\1') + chunk(b'PLEN', words(3))
mixed += speed + chunk(b'SPEE', words(9)) + chunk(b'SAMP', sample(b'late', 20)) + flags + chunk(b'CMOD', words(1, 1, 1, 1))
mixed += chunk(b'PATT', b'\1') + chunk(b'PLEN', words(1)) + chunk(b'SAMP', sample(b'later', 10) * 2) + pattern({(1, 1): (5, 5, 5, 5)})
case('k01-mixed', mixed)
case('k01-long-chunk', b'OKTASONG' + flags + speed + one + chunk(b'PATT', b'\0\0', 0x7FFFFFFF))
for v in (0, 1, 255, 256, 65535):
    case('k02-speed-%d' % v, okt(speed=v))
case('k02-orders', okt(orders=(0, 1, 254, 0, 200, 255, 0), patterns=[one, pattern()]))
case('k02-orders-short', okt(orders=(0, 0), plen=5))
case('k02-orders-256', b'OKTASONG' + flags + speed + chunk(b'PLEN', words(300)) + chunk(b'PATT', bytes(260)) + one)
case('k02-no-plen', b'OKTASONG' + flags + speed + chunk(b'PATT', bytes(4)) + one)

# ---------------------------------------------------------------------------------------------
# Channels (3)

for i in range(16):
    f = tuple(i >> k & 1 for k in range(4))
    n = 4 + sum(f)
    if i in (1, 2, 4, 8, 9, 15):
        case('k03-flags-%d%d%d%d' % f, okt(flags=f, patterns=[pattern({(0, c): (c + 1, c, 0, 0) for c in range(n)}, 8, n)]))
case('k03-flag-high', okt(flags=(0x0100, 0, 1, 0), patterns=[pattern(rows=8)]))
case('k03-flags-cut', b'OKTASONG' + speed + chunk(b'CMOD', words(0, 0)))

# ---------------------------------------------------------------------------------------------
# Samples (4)

widths = bytes([0x3F, 0x40, 0x7F, 0x80, 0xC0, 0xBF, 0, 1, 0xFF, 0xC1])
case('k04-modes', okt(samples=[sample(b'm%d' % m, 10, mode=m) for m in (0, 1, 2, 3, 65535)], bodies=[widths] * 5))
loops = [(40, 0, 2), (40, 0, 3), (40, 10, 10), (40, 10, 29), (40, 10, 30), (40, 18, 20), (40, 30, 5), (0, 0, 9)]
case('k04-loops', okt(samples=[sample(b'l', *x) for x in loops], bodies=[PTS[:40]] * 7))
case('k04-lengths', okt(samples=[sample(b'odd', 41), sample(b'none'), sample(b'long', 20), sample(b'short', 60), sample(b'left', 8)],
                        bodies=[PTS[:41], b'', PTS[:30], PTS[:25]]))
case('k04-volumes', okt(samples=[sample(b'v', 2, vol=v) for v in (0, 64, 65, 256, 65535)], bodies=[b'ab'] * 5))
case('k04-count-256', okt(samples=[sample(b's%d' % i) for i in range(256)]))
# without sample data the lengths stay
cases[-2][2].append(('it -s', ['[samples]', 'smp 1 len 2 * data -']))

# ---------------------------------------------------------------------------------------------
# Patterns and effects (5, 6)

for n in (0, 1, 200, 201, 65535):
    case('k05-rows-%d' % n, okt(patterns=[pattern({(0, 0): (1, 1, 1, 1)}, min(max(n, 1), 201), count=n)]))
case('k05-empty', okt(patterns=[chunk(b'PBOD', b''), one], orders=(0, 1)))
case('k05-notes', okt(patterns=[pattern({(i, c): (v, 7, 0, 0) for c in range(1) for i, v in enumerate(
    (0, 1, 36, 37, 120, 121, 253, 254, 255))} | {(20, 0): (1, 255, 0, 0)}, 32)]))
case('k05-patterns-241-huge', okt(patterns=[pattern(rows=1)] * 240 + [one], orders=(0, 240)))
PARAMS = (0, 1, 0x0F, 0x10, 0x41, 0x50, 0x6F, 0x7F, 0x80, 0xFF)
for part in range(2):
    cells = {}
    for e in range(18):
        for i, p in enumerate(PARAMS):
            k = e * 10 + i
            cells[k // 4, k % 4] = (0, 0, part * 18 + e, p)
    case('k06-effects-%d' % part, okt(patterns=[pattern(cells)]))
case('k06-unknown', okt(patterns=[pattern({(r, 0): (20, 1, 36 + 20 * r, r) for r in range(11)}, 16)]))
case('k06-release', okt(patterns=[pattern({(0, 0): (20, 1, 27, 9), (1, 0): (0, 0, 27, 0)}, 4)]))
# note slides on a sounding note, which have no letter in IT
case('k06-note-slides', okt(samples=[sample(b'tone', 40, 0, 10)], bodies=[PTS[:40]], patterns=[pattern({
    (4 * i, 0): (18, 0, e, p) if i % 3 == 0 else (0, 0, e, p) for i, (e, p) in enumerate(
        ((13, 1), (30, 2), (0, 0), (21, 3), (17, 4), (17, 0), (13, 15), (30, 0), (1, 9)))})]))
case('k06-volumes', okt(patterns=[pattern({(p >> 2, p & 3): (0, 0, 31, p) for p in range(256)})]))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (8)

small = okt(samples=smps, patterns=[pattern({(r, c): (1 + r, c, 1, 2) for r in range(6) for c in range(4)}, 6)], bodies=[PTS[:40], PTS[40:70]])
start = small.index(b'PBOD')
for n in (12, 20, 30, 60, 110, start + 8, start + 9, start + 10, start + 27, start + 28, start + 29, start + 30, start + 31, len(small) - 60,
          len(small) - 10):
    case('k07-cut-%d' % n, small[:n])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.okt'), 'wb') as fh:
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
