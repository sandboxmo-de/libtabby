# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic FAR test files of SPEC-load-far 7 into tests/song/vectors/far/: for each
# case NAME, NAME.far and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-far-vectors.py tests/song/vectors/far
#
# Each file is a small FAR file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-far and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells.
#
# The .expect format is the one gen-it-vectors.py describes.

import struct
import sys

from song_vectors import blocks, cp437, message, played, rows16, sample_lines, stored_pattern, text_line, write

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/far'
PTS = bytes((i * 37 + 5) & 255 for i in range(200))


# ---------------------------------------------------------------------------------------------
# Building files

def pattern(rows=64, cells=None, leave=0, extra=b''):
    """cells: {(row, channel): (note, instrument, volume, effect)}, the bytes as the file has them"""
    b = bytearray(rows * 64)
    for (r, c), v in (cells or {}).items():
        b[(r * 16 + c) * 4:(r * 16 + c) * 4 + 4] = bytes(v)
    return bytes([leave, 0]) + bytes(b) + extra


def sample(name=b'', data=b'', length=None, vol=15, loop=(0, 0), looped=0, wide=0, fine=0):
    return struct.pack('<32sIBBIIBB', name, len(data) if length is None else length, fine, vol, loop[0], loop[1],
                       wide, looped) + data


def far(title=b'test', on=(1,) * 16, speed=4, pans=(0, 15) * 8, text=b'', orders=(0,), count=None, restart=0, patterns=None,
        samples=None, gap=0, npatterns=1):
    """patterns: {number: bytes}, or (size, bytes) for one whose size isn't its length. samples: {number from 0: bytes}.
    gap: how far the header's length is from the end of the size table."""
    patterns = {0: pattern()} if patterns is None else patterns
    patterns = {n: v if isinstance(v, tuple) else (len(v), v) for n, v in patterns.items()}
    f = b'FAR\xfe' + title.ljust(40, b'\0')[:40] + b'\r\n\x1a' + struct.pack('<H', (869 + len(text) + gap) & 65535) + b'\x10'
    f += bytes(on) + bytes(range(9)) + bytes([speed]) + bytes(pans) + b'\1\2\3\4' + struct.pack('<H', len(text)) + text
    f += bytes(orders).ljust(256, b'\0') + bytes([npatterns, len(orders) if count is None else count, restart])
    f += b''.join(struct.pack('<H', patterns.get(n, (0, b''))[0]) for n in range(256))
    f += b'\x55' * gap + b''.join(patterns[n][1] for n in sorted(patterns))
    bits = bytearray(8)
    for n in samples or {}:
        bits[n // 8] |= 1 << n % 8
    return f + bytes(bits) + b''.join((samples or {})[n] for n in sorted(samples or {}))


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

def convert(v, fx):
    """the volume and the effect of a cell by the tables of SPEC-load-far 5"""
    c, y = fx >> 4, fx & 15
    vol = ('v', 4 * (v & 15)) if v & 15 else ('-', 0)
    if c == 10:
        vol = 'v', 4 * y + 4
    late = 6 // (1 + y) + 1
    e = {1: ('F', y), 2: ('E', y), 3: ('G', 4 * y), 4: ('Q', late), 5: ('H', y), 6: ('H', 16 * y), 7: ('D', 16 * y), 8: ('D', y),
         9: ('H', y), 11: ('X', 16 * y), 12: ('S', late | 13), 15: ('A', y)}.get(c, ('-', 0))
    return vol, e


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if len(f) < 98 or f[:4] != b'FAR\xfe' or f[44:47] != b'\r\n\x1a':
        return 'unsupported'
    m, h = struct.unpack('<H', f[96:98])[0], struct.unpack('<H', f[47:49])[0]
    d = f + bytes(m + 1024)     # what's cut off reads as zeros
    out = {}
    out['song'] = ['flags -', 'speed %d' % max(f[75], 1), 'tempo 80', 'globalvol 128', 'mixvol 48', 'raw %d 80 128 48' % f[75], 'pansep 128',
                   'restart %d' % d[356 + m], 'created -', 'facts -']
    out['channels'] = ['%d %d 64 %s %d 64 0' % (c, 4 * ((17 * (f[76 + c] & 15) + 2) // 4), '-' if f[50 + c] else 'mute', f[76 + c])
                       for c in range(16)] + ['%d 128 64 mute 0 64 0' % c for c in range(16, 64)]
    count = d[355 + m]
    orders = list(d[98 + m:98 + m + count]) + [255] * (256 - count)
    out['orders'] = ['length %d' % count] + rows16(orders)
    text, at, stop = b'', 98, 98 + m
    while at < stop:
        w = min(132, stop - at)
        if len(text) + w + 1 >= 8000:
            break
        text += text_line(d[at:at + w])
        at += w
    out['text'] = ['title "%s"' % cp437(f[4:29]), message(text)]

    sizes = struct.unpack('<256H', d[357 + m:869 + m])
    at = min(869 + m, len(f))
    if 0 <= at + h - (869 + m) <= len(f):
        at += h - (869 + m)
    out['patterns'], pats = [], {}
    for p, z in enumerate(sizes):
        if z >= 66 and p < 240:
            rows = (z - 2) // 64
            b = f[at:at + z] if at + z <= len(f) else f[at:] + bytes(at + z - len(f))
            cells, play = {}, {}
            for r in range(rows):
                for c in range(16):
                    n, i, v, e = b[2 + (r * 16 + c) * 4:6 + (r * 16 + c) * 4]
                    note = n + 36 if 1 <= n <= 84 else 0
                    ins = (i + 1) % 256 if note else 0
                    cells[r, c] = (note, ins, ('fv', v) if v else ('-', 0), ('f%x' % (e >> 4), e & 15) if e else ('-', 0))
                    play[r, c] = (note, ins) + convert(v, e)
            if b[0] and b[0] < rows - 2:
                cells[b[0] + 1, 16] = play[b[0] + 1, 16] = (0, 0, ('-', 0), ('C', 0))
            out['patterns'] += stored_pattern(p, rows, cells)
            pats[p] = (rows, play)
        at = min(at + z, len(f))
    out['derive it'] = played(orders, pats, d[356 + m])

    bits = (f[at:at + 8] + bytes(8))[:8]
    at = min(at + 8, len(f))
    present = [n for n in range(64) if bits[n // 8] >> n % 8 & 1]
    out['samples'] = ['count %d' % (max(present) + 1 if present else 0)]
    for n in present:
        if at + 48 > len(f):
            break
        name, size, _, vol, a, b, wide, looped = struct.unpack('<32sIBBIIBB', f[at:at + 48])
        at += 48
        wide, looped, data = wide & 1, looped & 8 and b > a, None
        if wide:
            size, a, b = size // 2, a // 2, b // 2
        if looped and b <= a:
            looped = False
        if size:
            n_bytes = size << wide
            data = f[at:at + n_bytes]
            if len(data) == n_bytes:
                at += n_bytes
            else:
                data = bytes(n_bytes)
        lines = sample_lines(n + 1, 'far', size, (a, b), looped, wide=wide, c5=16726, vol=16 * vol, rawvol=vol, data=data, name=name[:25])
        out['samples'].append(lines[0])
        out['text'].append(lines[1])
    return out


cases = []


def case(name, data, rulesets=('it',)):
    cases.append((name, data, blocks(read(data), 'far', rulesets)))


# ---------------------------------------------------------------------------------------------
# The header, orders and message (1, 2)

smps = {0: sample(b'one', PTS[:40], loop=(8, 40), looped=8), 2: sample(b'three', PTS[40:60], wide=1)}
tune = {(0, 0): (25, 0, 0x0F, 0), (4, 1): (37, 2, 7, 0x47), (8, 15): (30, 0, 1, 0x61), (63, 3): (0, 0, 0, 0xA8)}
base = far(text=b'a line', patterns={0: pattern(cells=tune), 2: pattern(16, {(3, 7): (20, 2, 9, 0x15)}, leave=9)}, orders=(0, 2, 0), samples=smps)
case('f00-base', base, ('it', 'bass20', 'bass18'))
for at in (0, 3, 44, 45, 46):
    case('f00-mark-%d' % at, base[:at] + b'\1' + base[at + 1:500])
case('f01-title', far(b'a title of 40 bytes, of which 25 are kept'))
case('f01-title-nul', far(b'short\0hidden'))
case('f01-channels', far(on=[0, 1, 2, 255] * 4, pans=[0x00, 0xF5, 0x1F, 0x08] + list(range(12))))
for s in (0, 1, 255):
    case('f01-speed-%d' % s, far(speed=s))
case('f01-pattern-count', far(npatterns=0, orders=(0, 1), patterns={0: pattern(), 1: pattern()}))
for n in (131, 132, 300):
    case('f02-message-%d' % n, far(text=(b'first \t' + bytes(125) + b'x' * 132 + b'a\0hidden' + bytes(124) + b'b\rc' * 20)[:n]))
case('f02-message-long', far(text=b'y' * 64000, patterns={}))
case('f02-orders', far(orders=[0, 1, 254, 0, 200, 255, 1], patterns={0: pattern(), 1: pattern()}))
case('f02-orders-0', far(orders=(0, 0), count=0))
case('f02-orders-255', far(orders=[0] * 255))
two = {0: pattern(cells={(0, 0): (1, 0, 5, 0)}), 1: pattern(8, {(0, 0): (2, 0, 5, 0)}, leave=2)}
for r in (0, 1, 9):
    case('f02-restart-%d' % r, far(orders=(0, 1), restart=r, patterns=two))
case('f02-restart-twice', far(orders=(1, 0, 1), restart=1, patterns=two))
case('f03-header-longer', far(gap=20, patterns=two, samples=smps))
case('f03-header-shorter', far(text=b'z' * 40, gap=-600, patterns=two, samples=smps))
over = far(patterns=two, samples=smps)
case('f03-header-past-the-end', over[:47] + b'\xff\xff' + over[49:])

# ---------------------------------------------------------------------------------------------
# Patterns (3)

for z in (0, 65, 66, 129, 130, 140):
    body = (bytes(2) + bytes((1 + i % 7, i % 5, i % 16, 0)[i % 4] for i in range(z)))[:z]
    case('f04-size-%d' % z, far(patterns={0: body, 1: pattern(4, {(1, 2): (9, 1, 3, 0x11)})}, orders=(0, 1), samples=smps))
case('f04-size-65535-huge', far(patterns={0: pattern(1023, {(1022, 15): (84, 9, 15, 0xF3), (0, 0): (1, 0, 1, 0)}, extra=bytes(61))}, samples=smps))
case('f04-numbers', far(patterns={239: pattern(2, {(0, 0): (1, 0, 0, 0)}), 240: pattern(2), 255: pattern(2)}, orders=(239, 240, 239), samples=smps))
for b, rows in ((0, 16), (1, 16), (13, 16), (14, 16), (15, 16), (255, 16), (253, 256), (254, 257), (255, 258)):
    case('f04-break-%d-of-%d' % (b, rows), far(patterns={0: pattern(rows, {(0, 0): (1, 0, 5, 0)}, leave=b)}))
case('f05-notes', far(patterns={0: pattern(5, {(r, c): (n, i, 0, 0) for r, n in enumerate((0, 1, 84, 85, 255))
                                             for c, i in enumerate((0, 1, 254, 255))})}))
case('f05-volumes', far(patterns={0: pattern(5, {(r, c): (n, 0, v, 0) for r, v in enumerate((0, 1, 15, 16, 255)) for c, n in enumerate((0, 40))})}))
case('f05-commands', far(patterns={0: pattern(16, {(y, c): (0, 0, 0, c << 4 | y) for y in range(16) for c in range(16)}),
                                   1: pattern(16, {(y, c): (30, 0, 3, c << 4 | y) for y in range(16) for c in range(16)})}, orders=(0, 1)))

# ---------------------------------------------------------------------------------------------
# Samples (4)

case('f06-names', far(samples={0: sample(b'n' * 32, b'abc'), 1: sample(b'\0hidden', b'abc'), 5: sample(b'\x80', b'abc'), 63: sample(b' ', b'abc')}))
case('f06-empty', far(samples={0: sample(b'none'), 1: sample(b'loop', loop=(3, 9), looped=8), 2: sample(b'last', PTS[:9])}))
case('f06-volumes', far(samples={i: sample(b'v', b'abcd', vol=v, fine=v) for i, v in enumerate((0, 1, 15, 16, 17, 255))}))
loops = [(0, 20, 8), (4, 16, 8), (4, 40, 8), (10, 10, 8), (12, 4, 8), (4, 16, 0), (30, 40, 8), (4, 5, 8), (4, 16, 255), (4, 16, 7)]
for wide in (0, 1):
    case('f06-loops-%d' % (8 << wide), far(samples={i: sample(b'l', PTS[:40], loop=(a, b), looped=on, wide=wide) for i, (a, b, on) in enumerate(loops)}))
case('f06-odd-length', far(samples={0: sample(b'o', PTS[:9], wide=1), 1: sample(b'p', PTS[:8])}))
case('f06-short-data', far(samples={0: sample(b'long', PTS[:60], length=90), 1: sample(b'fits', PTS[:10])}))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (7)

at = 869 + 6
end = at + 4098 + 1026
for n in (97, 98, 100, 104, 105, 360, 361, 362, 363, 364, 500, at, at + 1, at + 2, at + 3, at + 5, at + 100, at + 4098, at + 4099, at + 4100,
          end, end + 1, end + 8, end + 9, end + 55, end + 56, end + 60, end + 96, end + 97, end + 143, end + 144, len(base) - 1):
    case('f07-cut-%d' % n, base[:n])

write(OUT, 'far', cases)
