# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic MDL test files of SPEC-load-mdl 9 into tests/song/vectors/mdl/: for each
# case NAME, NAME.mdl and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-mdl-vectors.py tests/song/vectors/mdl
#
# Each file is a small MDL file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-mdl and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells and their IT-rules
# form. Each pattern's line in the dump has a hash over all its cells.
#
# The .expect format is the one gen-it-vectors.py describes.

import struct
import sys

from it_columns import RANK, place
from song_vectors import blocks, cp437, message, played, rows16, sample_lines, stored_pattern, write

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/mdl'
PTS = bytes((i * 37 + 5) & 255 for i in range(200))


# ---------------------------------------------------------------------------------------------
# Building files

def block(tag, data, length=None):
    return tag + struct.pack('<I', len(data) if length is None else length) + data


def info(title=b'test', count=None, restart=0, gvol=255, speed=6, tempo=125, chans=(64,) * 32, orders=(0,)):
    return title.ljust(32, b'\0')[:32] + bytes(20) + struct.pack('<HHBBB', len(orders) if count is None else count, restart, gvol,
                                                                 speed, tempo) + bytes(chans) + bytes(orders)


def track(cells):
    """the packed bytes for {row: (note, number, volume, commands, parameter 1, parameter 2)}"""
    b, r = b'', 0
    for row in sorted(cells):
        while r < row:
            n = min(row - r, 64)
            b += bytes([(n - 1) << 2])
            r += n
        v = tuple(cells[row]) + (0,) * (6 - len(cells[row]))
        b += bytes([sum(4 << i for i in range(6) if v[i]) | 3]) + bytes(x for x in v if x)
        r += 1
    return b


def tracks(*ts):
    """each a dictionary of cells, or the packed bytes"""
    ts = [t if isinstance(t, bytes) else track(t) for t in ts]
    return struct.pack('<H', len(ts)) + b''.join(struct.pack('<H', len(t)) + t for t in ts)


def patterns(*ps):
    """each (rows, [track numbers])"""
    return bytes([len(ps)]) + b''.join(bytes([len(t), rows - 1]) + bytes(16) + struct.pack('<%dH' % len(t), *t) for rows, t in ps)


def record(s, last=119, vol=200, venv=0, pan=64, penv=0, fade=0, vib=(0, 0, 0, 0), fenv=0):
    return struct.pack('<BBBBBBH4BBB', s, last, vol, venv, pan, penv, fade, *vib, 0, fenv)


def instruments(*ins):
    """each (number, name, records)"""
    return bytes([len(ins)]) + b''.join(bytes([n, len(r)]) + name.ljust(32, b'\0')[:32] + b''.join(r) for n, name, r in ins)


def envelope(n, points, flags=0, loop=0):
    b = b''.join(bytes(p) for p in points)
    return bytes([n]) + b.ljust(30, b'\0') + bytes([flags, loop])


def envelopes(*es):
    return bytes([len(es)]) + b''.join(es)


def header(n, name=b'', dos=b'', freq=8363, length=0, loop=(0, 0), vol=99, flags=0, version=0x11):
    return bytes([n]) + name.ljust(32, b'\0')[:32] + dos.ljust(8, b'\0')[:8] + \
        struct.pack('<IIIIBB' if version >> 4 else '<HIIIBB', freq, length, loop[0], loop[1], vol, flags)


def headers(*hs):
    return bytes([len(hs)]) + b''.join(hs)


def pack(points, low=None):
    """the packed form of the points, with the low bytes of 16-bit ones in low"""
    bits, last = [], 0
    for i, p in enumerate(points):
        if low is not None:
            bits += [low[i] >> k & 1 for k in range(8)]
        d = (p - last) & 255
        last = p
        sign = d >> 7
        h = d ^ 255 if sign else d
        bits.append(sign)
        if h < 8:
            bits += [1] + [h >> k & 1 for k in range(3)]
        else:
            bits += [0] + [0] * ((h - 8) >> 4) + [1] + [(h - 8) >> k & 1 for k in range(4)]
    bits += [0] * (-len(bits) % 8)
    b = bytes(sum(bits[i + k] << k for k in range(8)) for i in range(0, len(bits), 8))
    return struct.pack('<I', len(b)) + b


def mdl(*parts, version=0x11):
    return b'DMDL' + bytes([version]) + b''.join(parts)


TAGS = (('song', b'IN'), ('text', b'ME'), ('pats', b'PA'), ('trks', b'TR'), ('ins', b'II'), ('ve', b'VE'), ('pe', b'PE'), ('fe', b'FE'),
        ('smps', b'IS'), ('data', b'SA'))


def song(version=0x11, order=None, **kw):
    """a file with one pattern of one track unless kw has others; a part given as None is left out"""
    part = {'song': info(), 'pats': patterns((64, [1])), 'trks': tracks({0: (49, 1, 200)})}
    part.update(kw)
    return mdl(*[block(tag, part[k]) for k, tag in TAGS if part.get(k) is not None], version=version)


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

def convert(c, p):
    """one command by the tables of SPEC-load-mdl 7, None for one that does nothing"""
    x, y = p >> 4, p & 15
    if c == 14:
        return {1: ('P', 16 * min(y, 14) + 15) if y else (None, 0), 2: ('P', 0xF0 + min(y, 14)) if y else (None, 0),
                4: ('S', 0x30 + y), 6: ('S', 0xB0 + y), 7: ('S', 0x40 + y), 9: ('Q', y), 10: ('W', (y + 1) * 8 & 0xF0),
                11: ('W', (y + 1) // 2), 12: ('S', p), 13: ('S', p), 14: ('S', p), 15: ('O', p)}.get(x, (None, p))
    if c == 16:
        return 'D', 16 * min(p >> 2, 15) if p < 0xE0 else (4 * y & 0xF0) | 15 if p < 0xF0 else 16 * y + 15
    if c == 17:
        return 'D', min(p >> 2, 15) if p < 0xE0 else 0xF0 + (y >> 2) if p < 0xF0 else p
    return {1: ('F', p), 2: ('E', p), 3: ('G', p), 4: ('H', p), 5: ('J', p), 7: ('T', max(p, 0x20)), 8: ('X', min(2 * p, 255)),
            9: ('#l', p), 11: ('B', p), 12: ('V', (p + 1) // 2), 13: ('C', (10 * x + y) % 256), 15: ('A', p), 18: ('Q', p),
            19: ('R', p), 20: ('I', p)}.get(c, (None, p))


def merge(v, one, two):
    """the volume command and the effect of a cell"""
    a, b = convert(*one), convert(*two)
    if a[0] == 'O':
        a = 'O', 255 if a[1] & 15 else b[1]
        if b[0] == 'O':
            b = None, b[1]
    elif b[0] == 'O':
        b = 'O', 255 if b[1] & 15 else 0
    vol = ('v', (v + 2) >> 2) if v else ('-', 0)
    if b[0] == 'D' and a[1] == 0 and a[0] in ('G', 'H'):
        a, b = (None, 0), ({'G': 'L', 'H': 'K'}[a[0]], b[1])
    if a[0] is None or (a[0] == b[0] and a[0] != 'S'):
        fx = b
    elif b[0] is None:
        fx = a
    elif not v:
        vol, fx = place(a, b)
    else:
        fx = a if RANK.index(a[0]) < RANK.index(b[0]) else b
    return vol, ('-' if fx[0] is None else fx[0], fx[1])


def unpack_track(b):
    t, r, at = [(0,) * 6] * 256, 0, 0
    while at < len(b) and r < 256:
        x, y = b[at] >> 2, b[at] & 3
        at += 1
        if y == 0:
            r += x + 1
        elif y == 1:
            for _ in range(x + 1):
                if 0 < r < 256:
                    t[r] = t[r - 1]
                    r += 1
        elif y == 2:
            if x < r:
                t[r] = t[x]
            r += 1
        else:
            c = [0] * 6
            for i in range(6):
                if x >> i & 1:
                    c[i] = b[at] if at < len(b) else 0
                    at += 1
            t[r] = tuple(c)
            r += 1
    return t


def unpack_sample(f, at, n, wide):
    """the points and where the next sample starts. f is the whole file; what's past its end reads as ones."""
    if at + 8 > len(f):
        return bytes(n << wide), at
    v = struct.unpack('<I', f[at:at + 4])[0]
    pos = [(at + 4) * 8]

    def bits(k):
        r = 0
        for i in range(k):
            byte = pos[0] >> 3
            r |= (f[byte] >> (pos[0] & 7) & 1 if byte < len(f) else 1) << i
            pos[0] += 1
        return r

    out, last = bytearray(), 0
    for _ in range(n):
        if wide:
            out.append(bits(8))
        sign = bits(1)
        if bits(1):
            h = bits(3)
        else:
            h = 8
            while not bits(1):
                h += 16
            h += bits(4)
        last = (last + (h ^ 255 if sign else h)) & 255
        out.append(last)
    return bytes(out), min(at + 4 + v, len(f))


def zeros(b, at, n):
    """n bytes of b from at on, with zeros for the ones it doesn't have"""
    return b[at:at + n].ljust(n, b'\0')


def records(b, size):
    """the records of a block with a count and records of one size, up to one that has no byte"""
    at = 1
    for _ in range(b[0] if b else 0):
        if at >= len(b):
            break
        yield zeros(b, at, size)
        at += size


def read(f):
    """the dump's sections for file f, or a result other than ok"""
    if f[:4] != b'DMDL':
        return 'unsupported'
    version = f[4] if len(f) > 4 else 0
    new = version >> 4 != 0
    have, sa, at = {}, None, 5
    while at + 6 <= len(f):
        tag, n = f[at:at + 2], struct.unpack('<I', f[at + 2:at + 6])[0]
        at += 6
        if tag not in have:
            # a block is read as far as the file goes, apart from the message
            have[tag] = f[at:at + n] if tag == b'ME' else f[at:]
            if tag == b'SA':
                sa = at
        if at + n > len(f):
            break
        at += n
    get = lambda tag: have.get(tag, b'')
    out = {}

    # 3
    h = get(b'IN')
    orders, title, restart = [], b'', 0
    top = ['speed 6', 'tempo 125', 'globalvol 128', 'mixvol 48', 'raw 6 125 128 48']
    chans = ['%d 128 64 - 0 64 0' % c for c in range(64)]
    if len(h) >= 91:
        count, restart, g, speed, tempo = struct.unpack('<HHBBB', h[52:59])
        title = h[:31].split(b'\0')[0].strip(b' \t\n\v\f\r')
        top = ['speed %d' % max(speed, 1), 'tempo %d' % max(tempo, 31), 'globalvol %d' % ((g + 1) // 2), 'mixvol 48',
               'raw %d %d %d 48' % (speed, tempo, g)]
        chans = ['%d %d 64 %s %d 64 0' % (c, 2 * (h[59 + c] & 127), 'mute' if h[59 + c] & 128 else '-', h[59 + c]) for c in range(32)] + \
            ['%d 128 64 mute 0 64 0' % c for c in range(32, 64)]
        orders = [254 if o >= 240 else o for o in h[91:91 + min(count, 255)].ljust(min(count, 255), b'\xfe')]
    out['song'] = ['flags instruments,linear,oldfx,compatgxx'] + top + ['pansep 128', 'restart %d' % restart, 'created -', 'facts %s' % (
        '%02x' % version if len(f) > 4 else '00')]
    out['channels'] = chans
    out['orders'] = ['length %d' % len(orders)] + rows16(orders + [255] * (256 - len(orders)))
    out['text'] = ['title "%s"' % cp437(title[:25]), message(get(b'ME')[:8000].split(b'\0')[0])]

    # 5: which sample each instrument plays, and the records
    b, at = get(b'II'), 1
    names, last_record, keys = {}, {}, {}
    for _ in range(b[0] if b else 0):
        if at >= len(b):
            break
        k, count, name = b[at], zeros(b, at + 1, 1)[0], zeros(b, at + 2, 32)
        at += 34
        if k:
            names[k] = name
            keys.setdefault(k, {})
        first = 0
        for _ in range(count):
            if at >= len(b):
                break
            r = zeros(b, at, 14)
            at += 14
            if k and r[0]:
                for note in range(first, min(r[1], 119) + 1):
                    keys[k][note] = r[0]
                first = min(r[1], 119) + 1
                last_record[r[0]] = r

    # 6
    size = 59 if new else 57
    heads = {}
    for r in records(get(b'IS'), size):
        heads[r[0]] = r
    count = max([0] + list(heads) + list(last_record))
    heads.pop(0, None)
    lines, lengths, names_of = [], {}, {}
    at = sa
    for n in range(1, count + 1):
        r = heads.get(n)
        k = dict(length=0, loop=(0, 0), c5=8363, vol=256, rawvol=64)
        if r:
            freq, length, a, l = struct.unpack('<IIII' if new else '<HIII', r[41:-2])
            vol, flags = r[-2:]
            wide = flags & 1
            end = (a + l) & 0xFFFFFFFF
            if sa is None:
                length = 0
            if wide:
                length, a, end = length // 2, a // 2, end // 2
            data = None
            if length:
                if flags >> 2 & 3 in (1, 2):
                    data, at = unpack_sample(f, at, length, wide)
                else:
                    data = f[at:at + (length << wide)]
                    if len(data) == length << wide:
                        at += len(data)
                    else:
                        data = bytes(length << wide)
            k.update(length=length, loop=(a, end), looped=l != 0, pingpong=bool(flags & 2), wide=bool(wide), c5=2 * freq % 2 ** 32, data=data,
                     name=r[1:26], dos=r[33:41])
            if not new:
                k.update(vol=vol, rawvol=vol)
        q = last_record.get(n)
        if q:
            k.update(vib='%s %d %d %d' % (('sine', 'ramp', 'square', 'sine')[q[11] & 3], q[10], q[9], q[8]))
            if new:
                k.update(vol=q[2], rawvol=q[2])
        lengths[n], names_of[n] = k['length'], k.get('name', b'')
        pan = 4 * ((min(q[4], 127) + 1) // 2) if q else 0
        line, text = sample_lines(n, 'mdl', pan=pan if q and q[5] & 64 else None, **k)
        lines.append(line.replace(' pan 0 rawpan', ' pan %d rawpan' % pan))
        out['text'].append(text)
    out['samples'] = ['count %d' % count] + lines

    # 5: the envelopes and the model's instruments
    def envs(tag):
        found = {}
        for r in records(get(tag), 33):
            ticks, values = [], []
            for i in range(15):
                if not r[1 + 2 * i]:
                    break
                ticks.append(ticks[-1] + r[1 + 2 * i] if i else 0)
                values.append(min(r[2 + 2 * i], 64))
            while len(ticks) < 2:
                ticks.append(0)
                values.append(0)
            found[r[0]] = dict(ticks=ticks, values=values, sus=[r[31] & 15] * 2, loop=[r[32] & 15, r[32] >> 4], on=set(
                (['sus'] if r[31] & 16 else []) + (['loop'] if r[31] & 32 else [])))
        return found

    all_envs = [envs(t) for t in (b'VE', b'PE', b'FE')]
    ins_of = {}
    if b'II' in have:
        for n in set(names) | set(last_record):
            ins_of[n] = names.get(n, b'')[:25]
    else:
        ins_of = {n: names_of[n] for n in lengths if lengths[n]}
    top = max(ins_of) if ins_of else 0
    out['instruments'] = ['count %d' % top]
    for n in range(1, top + 1):
        if n not in ins_of:
            out['instruments'].append('ins %d absent' % n)
            continue
        fade, es = 0, [dict(ticks=[0, 100], values=[v, v], sus=[0, 0], loop=[0, 0], on=set()) for v in (64, 32, 32)]
        q = last_record.get(n)
        if q:
            for i, field in enumerate((3, 5, 13)):
                e = all_envs[i].get(q[field] & 63)
                if e:
                    es[i] = {k: v.copy() for k, v in e.items()}
                    if q[field] & 128:
                        es[i]['on'].add('on')
            e, f16 = es[0], q[6] | q[7] << 8
            if 'on' in e['on']:
                last = len(e['ticks']) - 1
                if 'loop' not in e['on']:
                    e['loop'] = [last, last]
                if 'sus' not in e['on']:
                    e['sus'] = [last, last]
                e['on'] |= {'loop', 'sus'}
            fade = (f16 + 1) // 2
            if f16 >= 0x2000:
                fade = 0
                if 'on' not in e['on']:
                    e = es[0] = dict(ticks=[0], values=[64], sus=[0, 0], loop=[0, 0], on={'on', 'sus'})
                p = e['sus'][0]
                pad = max(p + 1 - len(e['ticks']), 0)
                e['ticks'] = (e['ticks'] + [0] * pad)[:p + 1]
                e['values'] = (e['values'] + [0] * pad)[:p + 1] + [0]
                e['ticks'].append(e['ticks'][p] + 1)
        out['instruments'] += [
            'ins %d fade %d gvol 128 pan 128 setpan n nna 0 dct 0 dca 0 pps 0 ppc 60 vswing 0 pswing 0 ifc 0 ifr 0 midi 0 prog -1 bank -1 '
            'layout - mute -' % (n, fade), 'notemap ' + ' '.join('%02x' % i for i in range(120)),
            'smpmap ' + ' '.join(['%04x' % (n if lengths.get(n) else 0)] * 120)]
        for what, e in zip(('volenv', 'panenv', 'pitchenv'), es):
            flags = [x for x in ('on', 'loop', 'sus') if x in e['on']]
            out['instruments'].append('%s flags %s nodes %d loop %d %d sus %d %d' % (
                (what, ','.join(flags) or '-', len(e['ticks'])) + tuple(e['loop'] + e['sus'])) + ''.join(
                    ' %d:%d' % x for x in zip(e['ticks'], e['values'])))
        out['text'].append('ins %d "%s" ""' % (n, cp437(ins_of[n])))

    # 4
    b = get(b'TR')
    ts, at = {}, 2
    for n in range(1, struct.unpack('<H', zeros(b, 0, 2))[0] + 1):
        if at + 2 > len(b):
            break
        m = struct.unpack('<H', b[at:at + 2])[0]
        t = unpack_track(b[at + 2:at + 2 + m])
        if new and b'II' in have:
            note = 1
            for r in range(256):
                if 1 <= t[r][0] <= 120:
                    note = t[r][0]
                t[r] = (t[r][0], keys.get(t[r][1], {}).get(note - 1, 0)) + t[r][2:]
        ts[n] = t
        at += 2 + m
    b = get(b'PA')
    out['patterns'], pats, at = [], {}, 1
    for p in range(min(b[0], 240) if b else 0):
        if at >= len(b):
            break
        channels, rows = 32, 64
        if new:
            channels, rows = b[at], zeros(b, at + 1, 1)[0] + 1
            at += 18
        words = struct.unpack('<%dH' % channels, zeros(b, at, 2 * channels))
        at += 2 * channels
        cells, play = {}, {}
        for c, n in enumerate(words[:32]):
            for r in range(rows if n in ts else 0):
                note, ins, v, fx, one, two = ts[n][r]
                note = note if note <= 120 else 255
                one, two = (fx & 15, one), (fx >> 4, two)
                if 1 <= two[0] <= 6:
                    two = two[0] + 15, two[1]
                cells[r, c] = (note, ins) + tuple(('k%02x' % k if k or q else '-', q) for k, q in (one, two)) + (('kv', v) if v else ('-', 0),)
                play[r, c] = (note, ins) + merge(v, one, two)
        out['patterns'] += stored_pattern(p, rows, cells)
        pats[p] = (rows, play)
    out['derive it'] = played(orders + [255] * (256 - len(orders)), pats, restart & 255)
    return out


cases = []


def case(name, data, rulesets=('it',)):
    cases.append((name, data, blocks(read(data), 'mdl', rulesets)))


# ---------------------------------------------------------------------------------------------
# The blocks and the song (1 to 3)

INS = instruments((1, b'first', [record(1, 60), record(2)]), (3, b'third', [record(1, vol=255, venv=0x81, fade=65535)]))
ENV = envelopes(envelope(1, [(1, 64), (10, 30), (20, 0)], 0x11, 0x20))
SMP = headers(header(1, b'one', b'ONE', length=40, loop=(8, 32)), header(2, b'two', b'TWO', length=20, flags=1))
CELLS = {0: (49, 1, 200, 0x01, 4), 4: (70, 1), 9: (0, 1, 3, 0x30, 0, 9), 12: (121,), 63: (50, 3, 0, 0x1F, 3, 20)}
full = dict(song=info(b'song', orders=(0, 1, 0)), text=b'a line\rand another', pats=patterns((64, [1, 0, 2]), (16, [2])),
            trks=tracks(CELLS, {0: (1, 3)}), ins=INS, ve=ENV, smps=SMP, data=PTS[:60])
base = song(**full)
case('m00-base', base, ('it', 'bass20', 'bass18'))
for i in range(4):
    case('m00-mark-%d' % i, base[:i] + b'\1' + base[i + 1:500])
for v in (0x00, 0x0F, 0x10, 0x20, 0xFF):
    s = headers(*[header(n, b'old', b'OLD', length=20, vol=60 * n, version=v) for n in (1, 2, 4)])
    old = b'\1' + struct.pack('<32H', *([1, 0, 2] + [0] * 29))
    case('m01-version-%02x' % v, song(v, **dict(full, smps=s, **({} if v >> 4 else {'pats': old}))))
case('m02-only-the-mark', b'DMDL')
case('m02-no-blocks', b'DMDL\x11')
back = [block(tag, full[k]) for k, tag in reversed(TAGS) if k in full]
case('m02-order-turned', mdl(*back))
case('m02-twice', mdl(*(back + [block(tag, b'\1' * 200) for _, tag in TAGS])))
case('m02-other-blocks', mdl(block(b'PN', bytes(9)), block(b'in', b''), *(back + [block(b'ZZ', b'xyz')])))
case('m02-past-the-end', mdl(*(back[2:] + [block(b'IS', SMP), block(b'SA', PTS[:60], 1 << 31)])))
for k in ('song', 'pats', 'trks', 'ins', 've', 'smps', 'data'):
    # without instruments the cells' numbers are samples, of which there are two
    two = {'trks': tracks({r: v for r, v in CELLS.items() if r < 63}, {0: (1, 2)})} if k == 'ins' else {}
    case('m02-without-' + k, song(**dict(full, **{**two, k: None})))
    # a block is read past its length, so an empty one is the last here
    others = [block(tag, full[j]) for j, tag in TAGS if j in full and j != k]
    case('m02-empty-' + k, mdl(*others, block(dict(TAGS)[k], b'')))
    case('m02-length-short-' + k, mdl(*others, block(dict(TAGS)[k], full[k], 1)))
    if k != 'smps':
        case('m02-into-the-next-' + k, mdl(block(dict(TAGS)[k], full[k][:1]), *others))
case('m02-message-short', mdl(*[block(tag, full[j]) for j, tag in TAGS if j in full and j != 'text'], block(b'ME', b'shown and hidden', 5)))
for i, t in enumerate((b' \t two blanks  ', b'31 bytes, and the last one goes', b'      a title after some blanks', b'short\0hidden', b'   ', b'\x80\x01')):
    case('m03-title-%d' % i, song(song=info(t)))
for g, s, t in ((0, 0, 0), (1, 1, 30), (127, 31, 31), (128, 255, 32), (254, 6, 255)):
    case('m03-header-%d-%d-%d' % (g, s, t), song(song=info(gvol=g, speed=s, tempo=t)))
case('m03-channels', song(song=info(chans=[0, 1, 63, 64, 127, 128, 192, 255] * 4)))
for n in (0, 1, 254, 255, 256, 600):
    case('m03-orders-%d' % n, song(song=info(orders=[(0, 239, 240, 254, 255)[i % 5] for i in range(n)])))
case('m03-orders-missing', song(song=info(orders=(1, 1), count=5)))
case('m03-header-90-and-more', mdl(block(b'IN', info(orders=())[:90]), block(b'PN', bytes(9))))
case('m03-orders-at-the-end', mdl(block(b'PN', bytes(9)), block(b'IN', info(orders=(1, 0), count=300))))
case('m03-header-90', song(song=info(orders=())[:90]))
two = dict(pats=patterns((64, [1]), (8, [2])), trks=tracks({0: (49, 1), 63: (0, 0, 0, 0x0D, 0)}, {3: (60, 1, 9)}))
for r in (0, 1, 9, 300):
    case('m03-restart-%d' % r, song(song=info(orders=(0, 1), restart=r), **two))
case('m03-restart-twice', song(song=info(orders=(1, 0, 1), restart=1), **two))
for n in (0, 1, 8000, 8001):
    case('m03-message-%d' % n, song(text=(b'line\r\nab\tc' * 900)[:n]))
case('m03-message-nul', song(text=b'shown\0hidden'))

# ---------------------------------------------------------------------------------------------
# Patterns and tracks (4)

case('m04-rows', song(pats=patterns(*[(n, [1, 2]) for n in (1, 2, 63, 65, 255, 256)]), trks=tracks({0: (1,), 255: (2, 0, 7)}, {1: (3,), 64: (4,)})))
case('m04-channels', song(pats=patterns((4, []), (4, [0] * 31 + [1]), (4, [1] * 40), (4, [1] * 255), (2, [0, 1, 0]))))
case('m04-numbers', song(pats=patterns((4, [2, 3, 65535, 0, 1])), trks=tracks({0: (1,)}, {1: (2,)})))
case('m04-patterns-255', song(pats=patterns(*[(1 + n % 3, [1 + n % 2]) for n in range(255)]), trks=tracks({0: (1, 1)}, {1: (2, 2)})))
full_cell = bytes([0xFF, 50, 1, 99, 0x21, 3, 4])
for x in (0, 1, 63):
    b = x << 2
    case('m04-skip-%d' % x, song(trks=tracks(bytes([b]) + full_cell, full_cell + bytes([b]) + full_cell, full_cell * 63 + bytes([b]) + full_cell),
                                 pats=patterns((256, [1, 2, 3]))))
    case('m04-copy-%d' % x, song(trks=tracks(bytes([b | 1]) + full_cell, full_cell + bytes([b | 1]) + full_cell,
                                             b'\xfc\xfc\xfc\xf8' + full_cell + bytes([b | 1]) + full_cell), pats=patterns((256, [1, 2, 3]))))
    case('m04-row-%d' % x, song(trks=tracks(bytes([b | 2]) + full_cell, full_cell + b'\x07\x33' + bytes([b | 2]) + full_cell,
                                            full_cell + b'\xfc\xfc\xfc\xf8' + bytes([b | 2]) + full_cell), pats=patterns((256, [1, 2, 3]))))
case('m04-cell-bytes', song(trks=tracks(*[b''.join(bytes([(x + i) << 2 | 3]) + bytes((9 + k for k in range(bin(x + i).count('1')))) for i in range(16))
                                          for x in (0, 16, 32, 48)]), pats=patterns((16, [1, 2, 3, 4]))))
case('m04-track-ends', song(trks=tracks(full_cell[:1], full_cell[:4], b'', full_cell), pats=patterns((4, [1, 2, 3, 4]))))
case('m04-notes', song(trks=tracks({r: (n, 1) for r, n in enumerate((1, 2, 119, 120, 121, 122, 254, 255))})))
case('m04-volumes', song(trks=tracks({r: (0, 0, v) for r, v in enumerate((0, 1, 2, 5, 6, 254, 255))})))

keys = instruments((1, b'split', [record(2, 20), record(1, 60), record(0, 80), record(3, 200)]), (2, b'down', [record(1, 60), record(2, 30), record(0, 5), record(3, 90)]),
                   (0, b'none', [record(4)]), (5, b'high', [record(5, 10)]), (200, b'', []))
three = headers(*[header(n, b's', length=8) for n in (1, 2, 3)])
walk = {r: (n, 1 + r % 2) for r, n in enumerate((1, 21, 22, 61, 62, 81, 82, 91, 92, 120))}
case('m05-numbers', song(ins=keys, smps=three, data=PTS[:24], trks=tracks(walk, {r: v[:1] + (5,) for r, v in walk.items()}), pats=patterns((12, [1, 2]))))
case('m05-note-above', song(ins=keys, smps=three, data=PTS[:24], trks=tracks(
    {0: (0, 1), 2: (62,), 3: (0, 1), 4: (255,), 5: (0, 1), 6: (22,), 90: (0, 1)}, b'', {0: (0, 200), 1: (0, 7), 2: (0, 1)}), pats=patterns((100, [1, 3]))))
case('m05-no-instruments', song(smps=three, data=PTS[:24], trks=tracks({0: (1, 1), 1: (0, 200), 2: (0, 3)})))

# ---------------------------------------------------------------------------------------------
# Instruments and envelopes (5)

case('m06-names', song(ins=instruments((1, b'n' * 32, [record(2)]), (2, b'\0hidden', []), (3, b'\x80 name', [record(6)]), (4, b' ', [])), smps=three,
                       data=PTS[:24]))
case('m06-no-instruments', song(smps=headers(header(1, b'one', length=4), header(3, b'no length'), header(4, b'four', length=9), header(6)), data=PTS[:13]))
case('m06-twice', song(ins=instruments((1, b'one', [record(1, vol=10, pan=1), record(2, vol=20)]), (2, b'two', [record(1, vol=30, pan=99, penv=64)]),
                                       (1, b'again', [record(2, 5, vol=40)])), smps=three, data=PTS[:24], trks=tracks(walk)))
case('m06-records', song(ins=instruments(*[(n + 1, b'i', [record(n + 1, vol=v, pan=p, penv=e, vib=(n, 2 * n, 3 * n, n))]) for n, (v, p, e) in enumerate(
    ((0, 0, 64), (1, 1, 0), (255, 126, 64), (7, 127, 64), (8, 200, 64)))]), smps=three, data=PTS[:24]))
line = [(1, 10), (5, 20), (6, 30), (7, 70), (255, 255)]
points = {1: [], 2: [(9, 40)], 3: line[:2], 4: line, 5: line * 3, 6: line[:3] + [(0, 9)] + line}
for on in (0, 128):
    es = envelopes(*[envelope(n, p, 0x32, 0x31) for n, p in points.items()])
    case('m07-points-%d' % on, song(ins=instruments(*[(n, b'e', [record(n, venv=on + n, penv=on + n, fenv=on + n)]) for n in range(1, 8)]), ve=es, pe=es, fe=es))
kinds = envelopes(*[envelope(4 * b + a, line, b << 4 | a, c) for b in range(4) for a, c in ((0, 0x20), (2, 0x31), (3, 0x44))], envelope(63, line, 0x3F, 0xFF),
                  envelope(64, line, 0x3F, 0xFF))
nums = [4 * b + a for b in range(4) for a in (0, 2, 3)] + [62, 63]
for fade in (0, 1, 0x1FFF, 0x2000, 65535):
    for on in (0, 128):
        case('m07-fade-%d-%d' % (fade, on), song(ins=instruments(*[(i + 1, b'f', [record(i + 1, venv=on + n, penv=n, fade=fade)]) for i, n in enumerate(nums)]),
                                                 ve=kinds, pe=kinds, smps=three, data=PTS[:24]))
case('m07-number-twice', song(ins=instruments((1, b'i', [record(1, venv=130)])), ve=envelopes(envelope(2, line), envelope(2, [(1, 5)], 0x10))))

# ---------------------------------------------------------------------------------------------
# Samples (6)

case('m08-names', song(smps=headers(header(1, b'n' * 32, b'd' * 8, length=3), header(2, b'\0hidden', b'\0x', length=3), header(3, b'\x80', b'a b', length=3),
                                    header(0, b'none', length=3), header(9)), data=PTS[:9]))
case('m08-numbers', song(smps=headers(header(5, b'five', length=4), header(2, b'two', length=6), header(255, b'last', length=5)), data=PTS[:15]))
case('m08-same-number', song(smps=headers(header(1, b'one', length=4, flags=1, loop=(0, 2)), header(1, b'two', length=6)), data=PTS[:15]))
case('m08-rates', song(smps=headers(*[header(i + 1, freq=f, length=2) for i, f in enumerate((0, 1, 8363, 65536, 1 << 31, 0xFFFFFFFF))]), data=PTS[:12]))
loops = [(0, 20), (4, 12), (4, 36), (4, 60), (10, 0), (39, 1), (40, 1), (60, 4), (5, 1), (0xFFFFFFF0, 0x20)]
for flags in (0, 1, 2, 3):
    case('m08-loops-%d' % flags, song(smps=headers(*[header(i + 1, length=40, loop=l, flags=flags) for i, l in enumerate(loops)]), data=PTS * 2))
wave = bytes((i * i * 7 >> 3) & 255 if i % 9 else 128 for i in range(1001))
for m in (1, 2, 3):
    for wide in (0, 1):
        hs, d = [], b''
        for i, n in enumerate((0, 1, 1001, 5)):
            low = bytes(k * 13 & 255 for k in range(n)) if wide else None
            hs.append(header(i + 1, length=n << wide, flags=m << 2 | wide))
            if n:
                d += pack(wave[:n], low) if m < 3 else wave[:n] + (low or b'')
        case('m09-packing-%d-%d' % (m, 8 << wide), song(smps=headers(*hs), data=d))
        # the reader goes on after the packed length, whatever the points took
        if m == 1:
            one = pack(wave[:60], wave[60:120] if wide else None)
            h2 = headers(header(1, length=60 << wide, flags=4 | wide), header(2, length=30))
            for name, n in (('shorter', len(one) - 4 - 9), ('longer', len(one) - 4 + 9), ('past-the-end', 5000)):
                case('m09-length-%s-%d' % (name, 8 << wide), song(smps=h2, data=struct.pack('<I', n) + one[4:] + PTS[:50]))
            for cut in (3, 7, 8, 9, 20):
                case('m09-packed-cut-%d-%d' % (cut, 8 << wide), song(smps=h2, data=one[:cut]))
case('m09-data-short', song(smps=headers(header(1, length=50), header(2, length=10)), data=PTS[:30]))
case('m09-data-past-the-block', mdl(block(b'IS', headers(header(1, length=30))), block(b'SA', PTS[:10]), block(b'ZZ', PTS[10:40])))

# ---------------------------------------------------------------------------------------------
# Commands (7)

PARAMS = (0, 1, 3, 4, 0x0F, 0x10, 0x3F, 0x40, 0x7F, 0x80, 0xDF, 0xE0, 0xE5, 0xEF, 0xF0, 0xFF)
for vol in (0, 77):
    for second in (0, 1):
        ts = [{r: (0, 0, vol, c << (4 * second)) + ((0, p) if second else (p, 0)) for r, p in enumerate(PARAMS)} for c in range(16)]
        case('m10-place-%d-volume-%d' % (second + 1, vol), song(trks=tracks(*ts), pats=patterns((16, range(1, 17)))))
        ts = [{r: (0, 0, vol, 14 << (4 * second)) + ((0, x << 4 | r) if second else (x << 4 | r, 0)) for r in range(16)} for x in range(16)]
        case('m10-special-%d-volume-%d' % (second + 1, vol), song(trks=tracks(*ts), pats=patterns((16, range(1, 17)))))
    for n, (p, q) in enumerate(((3, 5), (0, 0x24), (0xF0, 0xF3), (0xC4, 0xD1), (0x20, 0x08), (0xF2, 0), (0xF0, 0x10), (0xF0, 0x20),
                                 (0xF0, 0x35), (0x10, 0xF0), (0x20, 0x20))):
        ts = [{r: (0, 0, vol, r << 4 | c, p, q) for r in range(16)} for c in range(16)]
        case('m11-pairs-%d-volume-%d' % (n, vol), song(trks=tracks(*ts), pats=patterns((16, range(1, 17)))))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (9)

for k, tag in TAGS:
    if k not in full:
        continue
    at = base.index(tag + struct.pack('<I', len(full[k]))) + 6
    for n in sorted({-5, -1, 0, 1, 2, 3, 7, 20, 35, 36, 40, 60, 91, 92, len(full[k]) - 1}):
        if n < len(full[k]):
            case('m12-cut-%s-%d' % (tag.decode().lower(), n), base[:at + n])

write(OUT, 'mdl', cases)
