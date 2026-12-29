# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic PSM and PSM16 test files of SPEC-load-psm 6 into tests/song/vectors/psm/:
# for each case NAME, NAME.psm and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-psm-vectors.py tests/song/vectors/psm
#
# Each file is a small one built from the format's documented layout with one change. The expected
# lines are worked out here from SPEC-load-psm and SPEC-song, independently of the C code: read()
# and read_16() below are a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells.
#
# The .expect format is the one gen-it-vectors.py describes.

import math
import struct
import sys

from song_vectors import blocks, cp437, message, played, rows16, sample_lines, stored_pattern, write

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/psm'
PTS = bytes((i * 37 + 5) & 255 for i in range(200))
PARAMS = (0, 1, 3, 4, 15, 16, 0x1E, 0x7F, 0x80, 0xFF)


# ---------------------------------------------------------------------------------------------
# Building PSM files

def chunk(tag, data, length=None):
    return tag + struct.pack('<I', len(data) if length is None else length) + data


def name(n, sinaria=0):
    s = str(n).encode() if isinstance(n, int) else n
    return b'PATT' + s.ljust(4) if sinaria else b'P' + s.ljust(3)


def entry(c, note=None, ins=None, vol=None, fx=None):
    """fx: the command, its parameter and what more it has"""
    return bytes([(note is not None) << 7 | (ins is not None) << 6 | (vol is not None) << 5 | (fx is not None) << 4, c]) + \
        bytes(x for x in (note, ins, vol) if x is not None) + bytes(fx or ())


def row(*entries, size=None):
    b = b''.join(entries)
    return struct.pack('<H', len(b) + 2 if size is None else size) + b


def pattern(n, rows, sinaria=0, count=None, length=None):
    b = name(n, sinaria) + struct.pack('<H', len(rows) if count is None else count) + b''.join(rows)
    return chunk(b'PBOD', struct.pack('<I', len(b) + 4 if length is None else length) + b)


def sample(n, data=b'', label=b'', dos=b'', sinaria=0, length=None, loop=(0, 0), flags=0, vol=100, freq=8363):
    b = bytes([flags]) + dos.ljust(8, b'\0') + b'ID' + bytes(6 if sinaria else 2) + label.ljust(33, b'\0')[:33] + b'\x11' * 6
    b += struct.pack('<HIII', n, len(data) if length is None else length, loop[0], loop[1])
    b += (b'\x22' * 3 + bytes([vol]) + b'\x33' * 4 + struct.pack('<H', freq & 65535)) if sinaria else \
        (b'\x22' * 2 + bytes([vol]) + b'\x33' * 4 + struct.pack('<I', freq))
    return chunk(b'DSMP', b.ljust(96, b'\x44') + data)


def orders(*ops):
    """each the bytes of one entry"""
    return chunk(b'OPLH', bytes(2) + b''.join(ops))


def to(*ns, sinaria=0):
    return b''.join(b'\1' + name(n, sinaria) for n in ns)


def song(*chunks, channels=4):
    return chunk(b'SONG', b'MAINSONG\0\0' + bytes([channels]) + b''.join(chunks))


def psm(*chunks):
    b = b''.join(chunks)
    return b'PSM ' + struct.pack('<I', len(b)) + b'FILE' + b


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python: PSM

def convert(c, p, sinaria):
    """one command by the table of SPEC-load-psm 2.3"""
    x, y = p >> 4, p & 15
    porta = p if sinaria else 0xF0 + p if p < 4 else p >> 2
    if sinaria and c in (1, 2, 3, 4, 0x0F):
        return {1: ('D', 16 * y + 15), 2: ('D', 16 * y), 3: ('D', 0xF0 | p), 4: ('D', y), 0x0F: ('G', p)}[c]
    return {0x01: ('D', ((p & 0x1E) << 3) + 15), 0x02: ('D', p << 3 & 0xF0), 0x03: ('D', 0xF0 | p >> 1),
            0x04: ('D', 0xF0 + p if p < 2 else p >> 1 & 15), 0x0B: ('F', 0xF0 | porta), 0x0D: ('E', 0xF0 | porta), 0x0C: ('F', porta),
            0x0E: ('E', porta), 0x0F: ('G', p >> 2), 0x10: ('L', p & 0xF0), 0x12: ('L', x), 0x11: ('S', 0x10 + p % 2), 0x13: ('S', p),
            0x15: ('H', p), 0x16: ('S', 0x30 + y), 0x17: ('K', p & 0xF0), 0x18: ('K', p), 0x1F: ('R', p), 0x20: ('S', 0x40 + y),
            0x29: ('O', p), 0x2A: ('Q', p), 0x2B: ('S', 0xC0 + y), 0x2C: ('S', 0xD0 + y), 0x33: ('B', p >> 1), 0x34: ('C', 0),
            0x35: ('S', 0xB0 + y), 0x36: ('S', 0xE0 + y), 0x3D: ('A', p), 0x3E: ('T', p), 0x47: ('J', p), 0x48: ('S', 0x20 + y),
            0x49: ('S', 0x80 + y)}.get(c, ('-', p))


def raw_note(b):
    """a byte that numbers notes as Schism does"""
    return b if b <= 120 or b in (254, 255) else 253


def zeros(b, at, n):
    return b[at:at + n].ljust(n, b'\0')


def number(s):
    """what strtol makes of the digits"""
    s = s.lstrip(b' \t\n\v\f\r')
    sign = s[:1] == b'-'
    s = s[1:] if s[:1] in (b'-', b'+') else s
    n = 0
    while s[:1].isdigit():
        n, s = 10 * n + int(s[:1]), s[1:]
    return -n if sign else n


def chunks(b, at, end=None):
    """the tag, place and length of each chunk"""
    end = len(b) if end is None else end
    while at + 8 <= end:
        n = struct.unpack('<I', b[at + 4:at + 8])[0]
        if at + 8 + n > end:
            break
        yield b[at:at + 4], at + 8, n
        at += 8 + n


def named(b, at):
    """a pattern's name: its number, where it ends, and whether it has the variant's form. None when
    the file cuts it off."""
    s = b[at:at + 4]
    if s == b'PATT':
        return (number(b[at + 4:at + 8]), at + 8, 1) if at + 8 <= len(b) else None
    return (number(s[1:]), at + 4, 0) if len(s) == 4 else None


def common(fmt, title, settings, chans, order, length, restart, facts):
    return {'format': fmt, 'song': ['flags oldfx,compatgxx'] + settings + ['pansep 128', 'restart %d' % restart, 'created -', 'facts ' + facts],
            'channels': chans, 'orders': ['length %d' % length] + rows16(order), 'text': ['title "%s"' % cp437(title), message(b'')]}


def read_cells(b, at, rows, sinaria):
    cells = {}
    for r in range(rows):
        if at + 2 > len(b):
            break
        end = at + max(struct.unpack('<H', b[at:at + 2])[0], 2)
        at += 2
        while at + 2 <= end and at + 2 <= len(b):
            flags, c = b[at:at + 2]
            cell = cells.setdefault((r, c), {}) if c < 64 else {}
            # what follows: a field and how many bytes it takes. The first one not in the file ends it all.
            fields = [('note', 1)] * (flags >> 7) + [('ins', 1)] * (flags >> 6 & 1) + [('vol', 1)] * (flags >> 5 & 1)
            at += 2
            if flags & 0x10:
                fields.append(('fx', 4 if b[at + len(fields):][:1] == b'\x29' else 2))
            for what, n in fields:
                x = b[at:at + n]
                if len(x) < n:
                    return cells
                at += n
                if what == 'note':
                    cell[what] = raw_note(x[0] + 36 if x[0] < 85 else x[0]) if sinaria else \
                        254 if x[0] == 255 else (x[0] & 15) + 12 * (x[0] >> 4) + 13 if x[0] < 129 else 0
                elif what == 'ins':
                    cell[what] = (x[0] + 1) % 256
                elif what == 'vol':
                    cell[what] = 'pv', x[0]
                else:
                    cell[what] = 'p%02x' % x[0], x[2] if n == 4 else x[1]
                    at += x[0] == 0x33
        at = end
    return cells


def patterns_of(found, convert_fx, volume):
    """found: {number: (rows, cells)}. The stored patterns' lines, and the patterns as played."""
    lines, play = [], {}
    for p in sorted(found):
        rows, cells = found[p]
        none = ('-', 0)
        full = {k: (c.get('note', 0), c.get('ins', 0), c.get('vol', none), c.get('fx', none)) for k, c in cells.items()}
        lines += stored_pattern(p, rows, full)
        play[p] = (rows, {k: (n, i, none if v == none else ('v', volume(v[1])), none if e == none else convert_fx(int(e[0][1:], 16), e[1]))
                          for k, (n, i, v, e) in full.items()})
    return lines, play


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if f[:4] == b'PSM\xfe':
        return read_16(f)
    if len(f) < 12 or f[:4] != b'PSM ' or f[8:12] != b'FILE':
        return 'unsupported'
    title, sinaria, found, seen = b'', 0, {}, 0
    for tag, at, size in chunks(f, 12):
        if tag == b'TITL':
            title = f[at:at + min(size, 32)]
        if tag == b'PBOD':
            seen += 1
            it = named(f, at + 4) if seen <= 240 and size >= 8 and struct.unpack('<I', f[at:at + 4])[0] == size else None
            if not it:
                continue
            sinaria |= it[2]
            if 0 <= it[0] < 240:
                rows = struct.unpack('<H', zeros(f, it[1], 2))[0]
                found[it[0]] = rows, read_cells(f, it[1] + 2, rows, sinaria)

    more, last = 4 * sinaria, {}
    for tag, at, _ in chunks(f, 12):
        if tag == b'DSMP':
            b = f[at:at + 96]
            if len(b) < (80 if sinaria else 77):
                break
            n = struct.unpack('<H', b[52 + more:54 + more])[0] + 1
            if n <= 255:
                last[n] = at, b
    samples, names = ['count %d' % max(last, default=0)], []
    for n in range(1, max(last, default=0) + 1):
        kw = {}
        if n in last:
            at, b = last[n]
            length, start, end = struct.unpack('<3I', b[54 + more:66 + more])
            vol = b[73 if sinaria else 68]
            data = None
            if length:
                raw = f[at + 96:at + 96 + length]
                raw = raw if len(raw) == length else bytes(length)
                acc, data = 0, bytearray()
                for x in raw:
                    acc = (acc + x) & 255
                    data.append(acc)
            kw = dict(length=length, loop=(start, end if sinaria or not end else (end + 1) % 2 ** 32), looped=bool(b[0] & 128),
                      c5=struct.unpack('<H', b[78:80])[0] if sinaria else struct.unpack('<I', b[73:77])[0], vol=2 * vol + 2, rawvol=vol, data=data,
                      name=b[13 + more:45 + more], dos=b[1:9])
        line, text = sample_lines(n, 'psm', **kw)
        samples.append(line)
        names.append(text)

    speed, tempo, restart = 6, 125, 0
    pan, volume, raw, surround = [128] * 64, [64] * 64, [[0, 64] for _ in range(64)], [0] * 64
    order, count = [], 0
    sizes = {2: 4, 3: 3, 4: 2, 5: 2, 6: 1, 7: 1, 8: 1, 12: 6, 13: 3, 14: 2}

    def kind(c, t, p):
        if c < 64 and t in (0, 2, 4):
            surround[c] = t == 2
            if t:
                pan[c] = 128
            elif p is not None:
                pan[c] = p ^ 128
            if p is not None:
                raw[c][0] = p

    for tag, start, size in chunks(f, 12):
        if tag != b'SONG' or count == 256 or len(order) >= 256:
            continue
        first, count = count == 0, count + 1
        parts = {t: (at, n) for t, at, n in chunks(f, start + 11, start + size)}
        if order:
            order.append(255)
        at, size = parts.get(b'OPLH', (0, 0))
        end, at, n, origin = at + size, at + 2, 0, None
        # an entry can start right at the end of the chunk
        while size >= 9 and at <= end and at < len(f) and f[at]:
            op, at = f[at], at + 1
            if op == 1:
                it = named(f, at)
                if not it:
                    break
                p, at, longer = it
                sinaria |= longer
                if p >= 0:
                    origin = n if origin is None else origin
                    order.append(p if p < 240 or p == 255 else 254)
            elif op in (3, 4):
                goal = struct.unpack('<H', zeros(f, at, 2))[0]
                at += sizes[op]
                if first and origin is not None and goal >= origin:
                    restart = goal - origin
            elif op in sizes:
                a = f[at:at + sizes[op]]
                if len(a) < sizes[op]:
                    break
                at += sizes[op]
                if op == 12 and a != b'\0\xff\0\0\1\0':
                    return 'unsupported'
                if first:
                    if op == 5:
                        kind(a[0], a[1], None)
                    elif op == 7:
                        speed = a[0]
                    elif op == 8:
                        tempo = a[0]
                    elif op == 13:
                        kind(a[0], a[2], a[1])
                    elif op == 14 and a[0] < 64:
                        volume[a[0]], raw[a[0]][1] = a[1] // 4 + 1, a[1]
            else:
                return 'unsupported'
            n += 1
        at, size = parts.get(b'PPAN', (0, 0))
        for c in range(min(zeros(f, start + 10, 1)[0], size // 2) if first else 0):
            kind(c, f[at + 2 * c], f[at + 2 * c + 1])
    order = order[:256]
    full = order + [255] * (256 - len(order))
    out = common('psm', title, ['speed %d' % speed, 'tempo %d' % tempo, 'globalvol 128', 'mixvol 48', 'raw %d %d 128 48' % (speed, tempo)],
                 ['%d %d %d %s %d %d 0' % (c, pan[c], volume[c], 'surround' if surround[c] else '-', raw[c][0], raw[c][1]) for c in range(64)],
                 full, len(order), restart, '%02x' % sinaria)
    out['patterns'], play = patterns_of(found, lambda c, p: convert(c, p, sinaria), lambda v: (min(v, 127) + 1) // 2)
    out['samples'] = samples
    out['text'] += names
    out['derive it'] = played(full, play, restart & 255)
    return out


# ---------------------------------------------------------------------------------------------
# PSM16

def entry_16(c, note=None, vol=None, fx=None):
    """note: with its instrument's number"""
    return bytes([(note is not None) << 7 | (vol is not None) << 6 | (fx is not None) << 5 | c]) + bytes(note or ()) + \
        (b'' if vol is None else bytes([vol])) + bytes(fx or ())


def pattern_16(rows, size=None, count=None):
    b = b''.join(b''.join(r) + b'\0' for r in rows)
    size = len(b) + 4 if size is None else size
    b = struct.pack('<HBB', size, len(rows) if count is None else count, 7) + b
    return b if size < 4 else b.ljust((max(size, len(b)) + 15) & ~15, b'\0')


def sample_16(n, data=b'', label=b'', dos=b'', length=None, loop=(0, 0), flags=0x10, vol=40, fine=0x78, freq=8363, at=None):
    return dict(n=n, data=data, label=label, dos=dos, length=len(data) if length is None else length, loop=loop, flags=flags, vol=vol, fine=fine,
                freq=freq, at=at)


def psm16(title=b'test', speed=6, tempo=125, master=48, order=(0,), pats=None, smps=(), pans=(0, 15, 8), play=4, process=2, counts=None, tags=(),
          head=()):
    """head: (offset, byte) changes. tags: the parts to leave without theirs."""
    pats = [pattern_16([[entry_16(0, (13, 1))]])] if pats is None else pats
    counts = counts or (len(order), len(order), len(pats), max(len(smps), 1))
    parts = {b'PORD': bytes(order), b'PPAN': bytes(pans), b'PPAT': b''.join(pats), b'PSAH': b''}
    at, where, b = 102, {}, b''
    size = sum(len(parts[t]) + 4 for t in parts) + 64 * len(smps)
    data = b''
    for s in smps:
        parts[b'PSAH'] += struct.pack('<13s24sIIHBIIIBBH', s['dos'], s['label'], 102 + size + len(data) if s['at'] is None else s['at'], 9, s['n'],
                                      s['flags'], s['length'], s['loop'][0], s['loop'][1], s['fine'], s['vol'], s['freq'])
        data += s['data']
    for t in (b'PORD', b'PPAN', b'PPAT', b'PSAH'):
        b += (b'XXXX' if t in tags else t) + parts[t]
        where[t] = 102 + len(b) - len(parts[t])
    h = b'PSM\xfe' + title.ljust(59, b'\0')[:59] + b'\x1a\0\x10\0' + bytes([speed, tempo, master]) + struct.pack('<6H', *counts, play, process)
    h += struct.pack('<5I', where[b'PORD'], where[b'PPAN'], where[b'PPAT'], where[b'PSAH'], 0)
    h = bytearray(h)
    for i, x in head:
        h[i] = x
    return bytes(h) + b + data


def convert_16(c, p):
    """one command by the table of SPEC-load-psm 3.3"""
    y = p & 15
    return {0x01: ('D', 16 * y + 15), 0x02: ('D', 16 * y), 0x03: ('D', 0xF0 | p), 0x04: ('D', y), 0x0A: ('F', 0xF0 | p), 0x0B: ('F', p),
            0x0C: ('E', 0xF0 | p), 0x0D: ('E', p), 0x0E: ('G', p), 0x0F: ('S', 0x10 + y), 0x10: ('L', 16 * y), 0x11: ('L', y), 0x14: ('H', p),
            0x15: ('S', 0x30 + y), 0x16: ('K', 16 * y), 0x17: ('K', y), 0x1E: ('R', p), 0x1F: ('S', 0x40 + y), 0x28: ('O', p), 0x29: ('Q', y),
            0x2A: ('S', 0xC0 + y), 0x2B: ('S', 0xD0 + y), 0x32: ('B', p), 0x33: ('C', p), 0x34: ('S', 0xB0 + y), 0x35: ('S', 0xE0 + y),
            0x3C: ('A', p), 0x3D: ('T', p), 0x46: ('J', p), 0x47: ('S', 0x20 + y), 0x48: ('S', 0x80 + y)}.get(c, ('-', p))


def read_cells_16(f, k, end, rows):
    r, cells = 0, {}
    while r < rows and k < end and k < len(f):
        e, k = f[k], k + 1
        if e == 0:
            r += 1
            continue
        cell = cells.setdefault((r, e & 31), {})
        # both bytes of a field or neither, and the first one missing ends the pattern
        for bit, n in ((0x80, 2), (0x40, 1), (0x20, 2)):
            if not e & bit:
                continue
            x = f[k:k + n]
            if len(x) < n:
                return cells
            k += n
            if bit == 0x80:
                cell.update(note=raw_note((x[0] + 36) & 255), ins=x[1])
            elif bit == 0x40:
                cell['vol'] = 'v', min(x[0], 64)
            else:
                cell['fx'] = 'p%02x' % x[0], zeros(f, k, 1)[0] if x[0] == 0x28 else x[1]
                k += 2 * (x[0] == 0x28)
    return cells


def read_16(f):
    if len(f) < 82 or f[63] != 0x1A or f[64] & 3 or f[65] not in (0x10, 1) or f[66] or f[68] < 32:
        return 'unsupported'
    counts = struct.unpack('<6H', f[70:82])
    if any(not 1 <= n <= most for n, most in zip(counts, (255,) * 4 + (32,) * 2)):
        return 'unsupported'
    where = {}
    for t, at in zip((b'PORD', b'PPAN', b'PPAT', b'PSAH'), struct.unpack('<4I', zeros(f, 82, 16))):
        if 4 <= at <= len(f) and f[at - 4:at] == t:
            where[t] = at
    channels = max(counts[4:])
    order = list(f[where[b'PORD']:where[b'PORD'] + counts[1]]) if b'PORD' in where else []
    full = order + [255] * (256 - len(order))
    pans = [(((15 - (b & 15)) * 256 + 8) // 15, b) for b in zeros(f, where[b'PPAN'], channels)] if b'PPAN' in where else [(128, 0)] * channels
    out = common('psm16', f[4:36], ['speed %d' % f[67], 'tempo %d' % f[68], 'globalvol 128', 'mixvol %d' % (48 if f[69] == 255 else f[69]),
                                    'raw %d %d 128 %d' % (f[67], f[68], f[69])],
                 ['%d %d 64 - %d 64 0' % ((c,) + pans[c]) if c < channels else '%d 128 64 mute 0 64 0' % c for c in range(64)], full, len(order), 0, '-')

    last = {}
    for i in range(counts[3] if b'PSAH' in where else 0):
        at = where[b'PSAH'] + 64 * i
        if at + 64 > len(f):
            break
        n = struct.unpack('<H', f[at + 45:at + 47])[0]
        if 1 <= n <= 255:
            last[n] = at
    top = max(last, default=0)
    out['samples'] = ['count %d' % top]
    for n in range(1, top + 1):
        kw = {}
        if n in last:
            r = f[last[n]:last[n] + 64]
            offset, flags = struct.unpack('<I', r[37:41])[0], r[47]
            length, start, end, fine, vol, freq = struct.unpack('<IIIBBH', r[48:64])
            wide = bool(flags & 4)
            length >>= wide
            data, at = None, offset if offset <= len(f) else last[n] + 64
            if length:
                data = f[at:at + (length << wide)]
                data = data if len(data) == length << wide else None
                points = list(struct.unpack('<%d%s' % (length, 'H' if wide else 'B'), data)) if data else None
                top_bit, acc = 0x8000 if wide else 0x80, 0
                for i in range(length if data else 0):
                    if flags & 8:
                        points[i] ^= top_bit
                    elif flags & 16 or not flags & 127:
                        acc = points[i] = (acc + points[i]) & (2 * top_bit - 1)
                data = struct.pack('<%d%s' % (length, 'H' if wide else 'B'), *points) if data else bytes(length << wide)
            kw = dict(length=length, loop=(start, end), looped=bool(flags & 128), pingpong=bool(flags & 32), wide=wide,
                      c5=int(freq * math.pow(2, ((fine ^ 8) - 0x78) / 192)), vol=4 * min(vol, 64), rawvol=min(vol, 64), data=data, name=r[13:37], dos=r[:13])
        line, text = sample_lines(n, 'psm16', **kw)
        out['samples'].append(line)
        out['text'].append(text)

    found, at = {}, where.get(b'PPAT', len(f))
    for p in range(counts[2]):
        if at + 4 > len(f):
            break
        z, rows, _ = struct.unpack('<HBB', f[at:at + 4])
        if z >= 4 and p < 240:
            found[p] = rows, read_cells_16(f, at + 4, at + z, rows)
        at += (z + 15) & ~15 if z >= 4 else 4
    out['patterns'], play = patterns_of(found, convert_16, lambda v: v)
    out['derive it'] = played(full, play)
    return out


cases = []


def case(label, data, rulesets=('it',)):
    want = read(data)
    cases.append((label, data, blocks(want, want if isinstance(want, str) else want['format'], rulesets)))


# ---------------------------------------------------------------------------------------------
# PSM: chunks and names (2.1)

for s in (0, 1):
    v = '-sinaria' if s else ''
    rows = [row(entry(0, 0x20, 0, 100, (0x15, 0x34)), entry(3, 0x31, 1)), row(), row(entry(1, None, 1, 0)), row(entry(0, None, None, None, (0x29, 1, 2, 3)))]
    pats = [pattern(0, rows, s), pattern(12, [row(entry(7, 20, 1))] * 8, s)]
    smps = [sample(0, PTS[:40], b'one', b'ONE', s, loop=(8, 30), flags=0x80), sample(2, PTS[40:70], b'three', b'THREE', s)]
    ops = [b'\x0c\0\xff\0\0\1\0', b'\x0d\0\xc1\0', b'\x0d\1\x3f\0', b'\7\5', b'\x08\x60', to(0, 12, 0, sinaria=s), b'\4\6\0', b'\0']
    base = psm(chunk(b'TITL', b'a title'), chunk(b'SDFT', b'MAINSONG'), *pats, song(orders(*ops), chunk(b'PPAN', b'\0\xc1\0\x3f\2\0\4\x40')), *smps)
    case('p00-base' + v, base, ('it', 'bass20', 'bass18') if not s else ('it',))
    case('p01-order-turned' + v, psm(*(smps + [song(orders(*ops))] + pats[::-1])))
    for at in sorted({12, 20, len(base) - 1, len(base) - 31, len(base) - 60, len(base) - 126} | {base.index(t) + k for t in (b'TITL', b'PBOD', b'SONG', b'OPLH', b'DSMP')
                                                                                                for k in (3, 7, 8, 12, 30)}):
        case('p02-cut-%d%s' % (at, v), base[:at])
for i in (0, 3, 8, 11):
    case('p00-mark-%d' % i, base[:i] + b'\1' + base[i + 1:500])
case('p01-no-chunks', psm())
for i, t in enumerate((b'', b't' * 32, b't' * 40, b'short\0hidden', b'\x80\x81')):
    case('p01-title-%d' % i, psm(chunk(b'TITL', b'the first'), chunk(b'TITL', t)))
one = [row(entry(0, 0x20, 0))]
labels = (b'1', b'12', b'123', b'239', b'240', b'999', b'', b'x', b'-1', b'-0', b'+7', b' 5', b'5 6', b'1x3', b'\t8', b'\x0e8')
for s in (0, 1):
    more = (b'0123', b'1234') if s else ()
    case('p03-names' + ('-sinaria' if s else ''), psm(*[pattern(n, one, s) for n in labels + more], song(orders(to(*labels + (b'254', b'255') + more, sinaria=s)))))
case('p03-variant-from-there-on', psm(pattern(1, [row(entry(0, 0x20))]), pattern(2, [row(entry(0, 0x20, fx=(1, 6)))], 1), pattern(3, [row(entry(0, 0x20, fx=(1, 6)))])))
case('p03-variant-in-the-orders', psm(pattern(1, [row(entry(0, 0x20, fx=(1, 6)))]), sample(0, PTS[:9]), song(orders(to(1, sinaria=1)))))
case('p03-number-twice', psm(pattern(1, [row(entry(5, 0x20))] * 3), pattern(1, one)))
case('p03-length-differs', psm(pattern(0, one, length=9), pattern(1, one), pattern(2, one, length=0)))
case('p03-too-short', psm(chunk(b'PBOD', b'\7\0\0\0P0 '), chunk(b'PBOD', b'\x08\0\0\0P1  '), chunk(b'PBOD', b''), chunk(b'PBOD', b'\x0a\0\0\0P3  \2\0')))
case('p03-patterns-250', psm(*[pattern(n % 7, [row(entry(n % 5, n % 100))]) for n in range(250)]))

# ---------------------------------------------------------------------------------------------
# Patterns (2.2)

for z in (0, 1, 2, 3, 4, 5, 9, 200):
    case('p04-row-size-%d' % z, psm(pattern(0, [row(entry(0, 0x20)), row(entry(1, 0x21, 3), size=z), row(entry(2, 0x22))])))
case('p04-rows', psm(pattern(0, one, count=0), pattern(1, one, count=5), pattern(2, one * 3, count=2), pattern(3, one, count=300)))
case('p04-rows-65535-huge', psm(pattern(0, one * 2, count=65535)))
case('p04-channels', psm(pattern(0, [row(*[entry(c, 0x20, c & 63, 9, (0x29, 1, 2, 3)) for c in (0, 63, 64, 200, 255, 1)])])))
case('p04-channel-twice', psm(pattern(0, [row(entry(2, 0x20, 4), entry(2, 0x31, None, 7), entry(2, None, None, None, (0x15, 9)), entry(2))])))
case('p04-entry-cut', psm(*[pattern(n, [row(entry(1, 0x20, 4, 9, (0x15, 7))), row((entry(2, 0x20, 4, 9, (0x29, 1, 2, 3)))[:n])]) for n in range(2, 10)]))
case('p04-flags', psm(pattern(0, [row(bytes([f, 0]) + bytes([0x29, 0x33, 7, 8, 9])) for f in range(256)])))
for s in (0, 1):
    v = '-sinaria' if s else ''
    case('p05-notes' + v, psm(pattern(0, [row(*[entry(c, 64 * r + c, 5) for c in range(64)]) for r in range(4)], s)))
    case('p05-instruments' + v, psm(pattern(0, [row(entry(0, 0x20, n), entry(1, None, n)) for n in (0, 1, 254, 255)], s)))
    case('p05-volumes' + v, psm(pattern(0, [row(entry(0, 0x20, 1, n), entry(1, None, None, n)) for n in (0, 1, 2, 63, 64, 126, 127, 128, 255)], s)))
    for k in range(4):
        case('p06-commands-%02x%s' % (64 * k, v), psm(pattern(0, [row(*[entry(c, None, None, None, (64 * k + c, p) + {0x29: (p, 7), 0x33: (9,)}.get(64 * k + c, ()))
                                                                     for c in range(64)]) for p in PARAMS], s)))

# the file ends inside an entry: the last chunk's length leaves that entry out
cells = row(entry(1, 0x20, 4, 9, (0x15, 7)), entry(2, 0x21, 5, 10, (0x29, 1, 2, 3)), entry(1, 0x22, 6, None, (0x33, 4, 5)))
for s in (0, 1):
    b = name(0, s) + struct.pack('<H', 3) + row(entry(0, 0x20)) + cells
    for n in range(len(cells) + 1):
        case('p04-file-ends-%d%s' % (n, '-sinaria' if s else ''), psm(chunk(b'PBOD', struct.pack('<I', 12) + b[:len(b) - len(cells) + n], 12)))
case('p04-past-the-chunk', psm(chunk(b'PBOD', struct.pack('<I', 12) + name(0) + struct.pack('<H', 3) + row(entry(0, 0x20))[:2]), chunk(b'TITL', b'read as rows')))

# ---------------------------------------------------------------------------------------------
# Samples (2.4)

for s in (0, 1):
    v = '-sinaria' if s else ''
    mark = pattern(0, one, s)
    case('p07-names' + v, psm(mark, sample(0, PTS[:3], b'n' * 33, b'd' * 8, s), sample(1, PTS[:3], b'\0hidden', b'\0x', s), sample(2, PTS[:3], b'\x80 ', b'a b', s)))
    case('p07-numbers' + v, psm(mark, *[sample(n, PTS[:n % 9 + 1], b'n%d' % n, sinaria=s) for n in (7, 3, 254, 255, 256, 65535)]))
    case('p07-number-twice' + v, psm(mark, sample(1, PTS[:9], b'one', b'ONE', s, flags=128, loop=(1, 5)), sample(1, PTS[:4], b'two', sinaria=s)))
    case('p07-volumes' + v, psm(mark, *[sample(i, PTS[:2], sinaria=s, vol=n) for i, n in enumerate((0, 1, 63, 64, 127, 128, 255))]))
    case('p07-rates' + v, psm(mark, *[sample(i, PTS[:2], sinaria=s, freq=n) for i, n in enumerate((0, 1, 44100, 65535, 65536 + 8363, 0xFFFFFFFF))]))
    case('p07-loops' + v, psm(mark, *[sample(i, PTS[:n], sinaria=s, flags=g, loop=l) for i, (n, g, l) in enumerate(
        [(20, 128, (4, e)) for e in (0, 3, 4, 5, 18, 19, 20, 21, 0xFFFFFFFE, 0xFFFFFFFF)] + [(20, 127, (4, 9)), (20, 255, (4, 9)), (1, 128, (0, 0)),
                                                                                           (1, 128, (0, 1)), (0, 128, (0, 1))])]))
    case('p07-data-short' + v, psm(mark, sample(1, PTS[:30], sinaria=s), sample(0, PTS[:30], sinaria=s, length=60)))
    short = sample(1, sinaria=s)[8:]
    for n in (76, 77, 79, 80, 95, 96):
        case('p07-header-%d%s' % (n, v), psm(mark, sample(0, PTS[:5], sinaria=s), chunk(b'DSMP', short[:n]), sample(2, PTS[:5], sinaria=s)))

# ---------------------------------------------------------------------------------------------
# Songs (2.5)

ends = sample(1, PTS[:9])
for n in (0, 60, 84, 85, 86, 103, 104, 110):
    case('p07-file-ends-%d' % n, psm(pattern(0, one), sample(0, PTS[:5]), ends[:4] + bytes(4) + ends[8:n]))
two = [pattern(n, [row(entry(n, 0x20, 0)) for _ in range(4)]) for n in range(3)]
for op in range(20):
    case('p08-opcode-%02x' % op, psm(*two, song(orders(b'\6\0', bytes([op]) + b'\0\2\0\0\1\0', to(1), b'\0'))))
case('p08-opcode-ff', psm(*two, song(orders(to(0, 1), b'\xff', b'\0\0\0'))))
case('p08-opcode-0c-differs', psm(*two, song(orders(to(0, 1), b'\x0c\0\xff\0\0\1\1', b'\0'))))
for n in (0, 4, 5, 6, 7, 8, 9):
    case('p08-speeds-%d' % n, psm(*two, song(orders(to(0), bytes([7, n]), bytes([8, 28 * n]), b'\0'))))
for n in range(9):
    for op in (3, 4):
        case('p08-restart-%d-op-%d' % (n, op), psm(*two, song(orders(b'\6\0', b'\6\0', to(0, 1, 2), bytes([op, n, 0]) + b'\1' * (op == 3), b'\0'))))
case('p08-restart-before-the-orders', psm(*two, song(orders(b'\4\3\0', to(0, 1, 2), b'\0'))))
case('p08-restart-twice', psm(*two, song(orders(b'\6\0', to(0, 1, 2), b'\4\2\0', b'\4\3\0', b'\4\0\0', b'\0'))))
case('p08-restart-300', psm(*two, song(orders(to(0, 1, 2), b'\4\x2c\1', b'\0'))))
case('p08-orders-short', psm(*two, song(chunk(b'OPLH', bytes(2) + to(1)), chunk(b'PPAN', b'\2\0'))))
case('p08-orders-twice', psm(*two, song(orders(to(0, 1)), chunk(b'PPAN', b'\2\0\4\0'), orders(to(2), b'\7\3\0'), chunk(b'PPAN', b'\0\x10'))))
for op, more in ((1, b'P1 7'), (1, b'PATT1   '), (2, b'\1' * 4), (3, b'\2\0\1'), (4, b'\2\1'), (5, b'\0\2'), (6, b'\1'), (7, b'\3'), (8, b'\x60'),
                 (12, b'\0\xff\0\0\1\0'), (12, b'\0\xff\0\0\1\1'), (13, b'\0\x10\2'), (14, b'\0\x10')):
    o = bytes(2) + to(1, 2, 0) + bytes([op]) + more
    k = 'p08-opcode-%02x-%s-' % (op, more.hex())
    for n in range(len(more) + 1):
        # the file ends in the entry, which starts inside the chunk
        size = 18
        case(k + 'cut-%d' % n, psm(*two, chunk(b'SONG', b'MAINSONG\0\0\4' + chunk(b'OPLH', o[:18 + n], size), 11 + 8 + size)))
    # a chunk without an opcode 0, with another one behind it and at the end of the file
    case(k + 'no-end', psm(*two, song(chunk(b'OPLH', o))))
    case(k + 'no-end-date', psm(*two, song(chunk(b'OPLH', o), chunk(b'DATE', b'000000'))))
case('p08-no-end-next-is-0', psm(*two, song(chunk(b'OPLH', bytes(2) + to(1, 2)), chunk(b'\0ATE', b'000000'))))
case('p08-no-end-next-is-7', psm(*two, song(chunk(b'OPLH', bytes(2) + to(1, 2)), b'\7\5\0')))
case('p08-negative-names', psm(*two, song(orders(to(b'-1'), to(0, b'-2', 2), b'\4\3\0', b'\0'))))
case('p08-negative-names-restart', psm(*two, song(orders(to(b'-1'), to(0, b'-2', 2), b'\4\0\0', b'\0'))))
for n in (1, 2, 3, 4):
    case('p08-entry-cut-%d' % n, psm(*two, song(orders(to(1, 2), (b'\1P1 ' if n < 4 else b'\7')[:n]))))
for t in range(6):
    ps = (0, 0x3F, 0x7F, 0x80, 0xC1, 0xFF)
    case('p09-types-%d' % t, psm(song(orders(b'\6\0' * 4, *[bytes([13, c, p, t]) for c, p in enumerate(ps)]), channels=0)))
    case('p09-types-pan-chunk-%d' % t, psm(song(chunk(b'PPAN', b''.join(bytes([t, p]) for p in ps)), channels=6)))
    case('p09-types-opcode-05-%d' % t, psm(song(orders(b'\6\0' * 4, b'\x0d\1\x10\2', b'\x0d\2\x10\0', *[bytes([5, c, t]) for c in range(4)]))))
for c, n in ((0, 4), (3, 4), (5, 4), (64, 70), (255, 70)):
    case('p09-channels-%d' % c, psm(song(orders(b'\6\0' * 4), chunk(b'PPAN', b'\0\x20' * n), channels=c)))
case('p09-pan-chunk-cut', psm(song(chunk(b'PPAN', b'\0\x20\2\0\2'), channels=4)))
case('p09-pan-chunk-after-the-orders', psm(song(chunk(b'PPAN', b'\0\x20\2\0'), orders(b'\6\0' * 4, b'\x0d\0\x70\0', b'\x0d\1\x70\0', b'\x0d\2\x70\0'), channels=2)))
case('p09-volumes', psm(song(orders(*[bytes([14, c, v]) for c, v in enumerate((0, 3, 4, 63, 64, 127, 128, 255))], b'\x0e\x40\0', b'\x0d\x40\0\0', b'\5\xff\2'))))
other = song(orders(to(1, 2), b'\7\x0f\x08\xc8\x0e\1\x10\x0d\2\1\2\4\0\0\0'), chunk(b'PPAN', b'\2\0\2\0'))
case('p10-two-songs', psm(*two, song(orders(to(0, 1), b'\7\4\x08\x64\4\1\0\0'), chunk(b'PPAN', b'\0\0')), other))
case('p10-three-songs', psm(*two, song(orders(to(0), b'\7\4\x08\x64\0')), other, song(orders(to(2, 0)))))
case('p10-second-with-types', psm(*two, song(orders(to(0)), chunk(b'DATE', b'000000')), song(orders(to(1), b'\5\0\2\6\0'), chunk(b'DATE', b'000000'))))
case('p10-first-without-orders', psm(*two, song(), other))
case('p10-second-not-supported', psm(*two, song(orders(to(0, 1))), song(orders(to(0, 1), b'\x20'))))
case('p10-second-without-orders', psm(*two, song(orders(to(0))), song(), other))
for n in (254, 255, 256, 257):
    case('p10-orders-%d-then-not-supported' % n, psm(*two, song(orders(to(*[n % 3 for n in range(n)]))), song(orders(b'\x20' * 9))))
case('p10-orders-300', psm(*two, song(orders(to(*[n % 3 for n in range(200)]))), song(orders(to(*[n % 3 for n in range(100)])))))
case('p10-songs-300', psm(*two, *[song(orders(b'\6\0' * 4))] * 254, *[song(orders(to(0), b'\6\0'))] * 46))

# ---------------------------------------------------------------------------------------------
# PSM16 (3)

pats = [pattern_16([[entry_16(0, (13, 1), 40, (0x14, 0x34)), entry_16(3, (25, 2))], [], [entry_16(1, None, 0)], [entry_16(0, None, None, (0x28, 1, 2, 3))]]),
        pattern_16([[entry_16(7, (20, 1))]] * 8)]
smps = [sample_16(1, PTS[:40], b'one', b'ONE.SMP', loop=(8, 30), flags=0x90), sample_16(3, PTS[40:70], b'three', b'THREE')]
base = psm16(b'a title', order=(0, 1, 0), pats=pats, smps=smps)
case('q00-base', base, ('it', 'bass20', 'bass18'))
for i, bad in ((0, (0,)), (3, (0,)), (63, (0,)), (64, (1, 2, 3, 4)), (65, (0, 1, 17)), (66, (1,)), (67, (0, 1, 255)), (68, (31, 32, 255)),
               (69, (0, 1, 254, 255))):
    for x in bad:
        case('q01-byte-%d-%d' % (i, x), (base[:i] + bytes([x]) + base[i + 1:])[:None if i in (64, 65, 67, 68, 69) and x not in (1, 2, 3, 17, 31) else 500])
for i, most in ((70, 255), (72, 255), (74, 255), (76, 255), (78, 32), (80, 32)):
    for n in (0, 1, most, most + 1):
        case('q01-count-%d-%d' % (i, n), base[:i] + struct.pack('<H', n) + base[i + 2:])
case('q01-title-long', psm16(b't' * 59))
case('q01-title-nul', psm16(b'short\0hidden'))
case('q01-channels', psm16(play=2, process=5, pans=(0, 1, 7, 0xFF, 0x18)))
for t in (b'PORD', b'PPAN', b'PPAT', b'PSAH'):
    case('q02-without-' + t.decode().lower(), psm16(order=(0, 1, 0), pats=pats, smps=smps, tags=(t,)))
    i = 82 + 4 * [b'PORD', b'PPAN', b'PPAT', b'PSAH'].index(t)
    for n, x in enumerate((0, 3, 4, len(base), 0xFFFFFFFF)):
        case('q02-offset-%s-%d' % (t.decode().lower(), n), base[:i] + struct.pack('<I', x) + base[i + 4:])
case('q02-orders-255', psm16(order=[n % 2 for n in range(255)], pats=pats))
case('q02-orders-special', psm16(order=(0, 254, 1, 255, 0, 240), pats=pats))

case('q03-names', psm16(smps=[sample_16(1, b'abc', b'n' * 24, b'd' * 13), sample_16(2, b'abc', b'\0hidden', b'\0x'), sample_16(3, b'abc', b'\x80 ')]))
case('q03-numbers', psm16(smps=[sample_16(n, PTS[:4]) for n in (3, 0, 1, 255, 256, 65535)]))
case('q03-number-twice', psm16(smps=[sample_16(1, PTS[:8], b'one', flags=0x94), sample_16(1, PTS[:5], b'two')]))
case('q03-volumes', psm16(smps=[sample_16(i + 1, PTS[:4], vol=n) for i, n in enumerate((0, 1, 63, 64, 65, 255))]))
case('q03-fine', psm16(smps=[sample_16(i + 1, PTS[:4], fine=n, freq=f) for i, (n, f) in enumerate(
    [(n, 8363) for n in (0, 1, 0x70, 0x78, 0x7F, 0x80, 0xFF)] + [(0x70, 0), (0x71, 1), (0xF7, 65535)])]))
for k in range(4):
    case('q04-flags-%02x' % (64 * k), psm16(smps=[sample_16(i + 1, PTS[i:i + 21], flags=64 * k + i, loop=(2, 9)) for i in range(64)]))
case('q04-loops', psm16(smps=[sample_16(i + 1, PTS[:40], flags=0x80 | g, loop=l) for i, (g, l) in enumerate(
    (g, l) for g in (0, 4) for l in ((0, 0), (0, 1), (5, 5), (6, 5), (2, 20), (2, 21), (2, 40), (2, 41), (30, 50)))]))
case('q04-lengths', psm16(smps=[sample_16(1), sample_16(2, b'\7'), sample_16(3, b'\7', flags=4), sample_16(4, b'\7\1\2', flags=4)]))
case('q04-data-short', psm16(smps=[sample_16(1, PTS[:20], length=60), sample_16(2, PTS[:9])]))
case('q04-offset-past-the-end', psm16(smps=[sample_16(1, PTS[:20], at=0xFFFFFFFF), sample_16(2, PTS[:9], at=90000), sample_16(3, PTS[:9])]))

for z in (0, 1, 3, 4, 5, 6, 12, 16, 17):
    rows = [[entry_16(0, (13, 1), 9)], [entry_16(1, (14, 1), 9)], [entry_16(2, (15, 1), 9)]]
    case('q05-size-%d' % z, psm16(pats=[pattern_16(rows, size=z), pattern_16(rows)], order=(0, 1)))
case('q05-size-3-and-0-rows', psm16(pats=[pattern_16([[entry_16(0, (13, 1))]], size=3), pattern_16([[entry_16(0, (13, 1))]], count=0)], order=(0, 1, 2)))
case('q05-rows', psm16(pats=[pattern_16([[entry_16(0, (13, 1))]] * 3, count=n) for n in (0, 2, 3, 4, 255)]))
case('q05-patterns-255', psm16(pats=[pattern_16([[entry_16(n % 32, (n % 60, n))]]) for n in range(255)]))
case('q05-notes', psm16(pats=[pattern_16([[entry_16(c, (32 * r + c, c)) for c in range(32)] for r in range(8)])]))
case('q05-volumes', psm16(pats=[pattern_16([[entry_16(0, None, v), entry_16(1, (13, 1), v)] for v in (0, 1, 63, 64, 65, 127, 255)])]))
case('q05-flags', psm16(pats=[pattern_16([[bytes([b]) + bytes([0x28, 0x28, 7, 8, 9, 0x11, 0x12][:2 * (b >> 7) + (b >> 6 & 1) + 2 * (b >> 5 & 1)]) + b'\1\2' * (b >> 5 == 1)]
                                         for b in range(1, 256)])]))
case('q05-channel-twice', psm16(pats=[pattern_16([[entry_16(2, (13, 4)), entry_16(2, None, 7), entry_16(2, None, None, (0x14, 9)), entry_16(2, (15, 0))]])]))
for k in range(8):
    case('q06-commands-%02x' % (32 * k), psm16(pats=[pattern_16([[entry_16(c, None, None, (32 * k + c, p) + ((p, 7) if 32 * k + c == 0x28 else ())) for c in range(32)]
                                                              for p in PARAMS])]))
for n in sorted({81, 82, 83, 85, 86, 90, 97, 98, 101, 102, 103, len(base) - 1, len(base) - 31, len(base) - 71} | {base.index(t) + k for t in (b'PORD', b'PPAN', b'PPAT', b'PSAH')
                                                                              for k in (3, 4, 5, 6, 7, 8, 9, 12, 40, 50, 60, 68)}):
    case('q07-cut-%d' % n, base[:n])

write(OUT, 'psm', cases)
