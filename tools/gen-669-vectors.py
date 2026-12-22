# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic 669 test files of SPEC-load-669 8 into tests/song/vectors/669/: for each
# case NAME, NAME.669 and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-669-vectors.py tests/song/vectors/669
#
# Each file is a small 669 file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-669 and SPEC-song, independently of the C
# code: read() below is a second reading of the spec, with the stored cells, the commands written
# out for the IT rules, the speeds, breaks and the restart rewrite. Each pattern's line in the
# dump has a hash over all its cells, so the expectations cover the ones not listed too.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/669'


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building files

EMPTY = b'\xff\xff\xff'


def note(pitch, ins, vol, cmd=0xFF):
    """a cell with a note: pitch 0..62, instrument 0..63, volume 0..15"""
    return bytes([(pitch << 2) | (ins >> 4), ((ins & 15) << 4) | vol, cmd])


def effect(cmd, b0=0xFF, vol=0):
    return bytes([b0, vol, cmd])


def pattern(cells=None):
    """cells: {(row, channel): 3 bytes}; the rest is empty"""
    b = bytearray(EMPTY * 512)
    for (r, c), v in (cells or {}).items():
        b[(r * 8 + c) * 3:(r * 8 + c) * 3 + 3] = v
    return bytes(b)


def sample(name=b'', length=0, start=0, end=0, data=None):
    return dict(head=name.ljust(13, b'\0')[:13] + struct.pack('<III', length, start, end),
                data=bytes(128 + (i * 37) % 100 for i in range(length)) if data is None else data)


def f669(mark=b'if', message=b'title line'.ljust(36) + bytes(72), samples=(), patterns=None, loop=0,
         orders=(0,), tempos=None, breaks=None, nsamples=None, npatterns=None):
    patterns = [pattern()] if patterns is None else patterns
    n = len(patterns) if npatterns is None else npatterns
    tempos = [6] * n if tempos is None else tempos
    breaks = [63] * n if breaks is None else breaks
    h = mark + message.ljust(108, b'\0')[:108]
    h += bytes([len(samples) if nsamples is None else nsamples, n, loop])
    h += bytes(orders).ljust(128, b'\xff') + bytes(tempos).ljust(128, b'\0') + bytes(breaks).ljust(128, b'\0')
    assert len(h) == 497
    return h + b''.join(s['head'] for s in samples) + b''.join(patterns) + b''.join(s['data'] for s in samples)


# ---------------------------------------------------------------------------------------------
# The spec's rules in Python

NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']


def note_text(n):
    return '...' if n == 0 else '%s%d' % (NAMES[(n - 1) % 12], (n - 1) // 12)


def slot(t, p):
    return '..' if t == '-' and p == 0 else '%s:%02x' % (t, p)


def dump_cells(n, rows, cells, form):
    """a pattern's lines as the dump prints them; cells {(row, channel): fields}"""
    lines = [form % ((r, c) + v) for (r, c), v in sorted(cells.items())]
    width = max([c + 1 for _, c in cells] or [0])
    text = ''.join(line + '\n' for line in lines)
    return ['pattern %d rows %d width %d hash %s' % (n, rows, width, sha(text.encode()))] + lines


def running_effect(c, p):
    """the table of SPEC-load-669 6: the effect, its parameter and whether it carries on"""
    if c == 0:
        return 'F', p, True
    if c == 1:
        return 'E', p, True
    if c == 2:
        return 'G', p, True
    if c == 3:
        return 'F', 0xF0 + p, False
    if c == 4:
        return 'J', p * 16 + p, True
    if c == 5:
        return 'A', p, False
    if c == 6:
        return ('P', 0xF4, True) if p == 1 else ('-', p, True)
    if c == 7:
        return 'Q', p, True
    return '-', p, True


def cp437(b):
    # the vectors use only ASCII and 0x80 (C with cedilla) in their texts
    return b.split(b'\0')[0].decode('cp437')


def read(f):
    """everything the dump should say about file f, or None when it isn't 669"""
    if len(f) < 113 or f[:2] not in (b'if', b'JN') or f[110] > 64 or f[111] > 128 or f[112] > 127:
        return None
    s, p, loop = f[110], f[111], f[112]
    d = f + bytes(497 + s * 25 + p * 1536 + 16)    # what's cut off reads as zeros
    if any(63 < b < 255 for b in d[369:369 + p]):
        return None
    text = b''
    for i in range(3):
        text += d[2 + 36 * i:38 + 36 * i].split(b'\0')[0].rstrip(b' \t\r\n') + b'\n'
    title = text[:36].replace(b'\r', b'\n').split(b'\n')[0].strip(b' \t')[:25]
    orders = list(d[113:241]) + [255] * 128
    out = {}
    out['song'] = ['flags linear,oldfx', 'speed 4', 'tempo 78', 'globalvol 128', 'mixvol 48', 'raw 4 78 128 48',
                   'pansep 64', 'restart %d' % loop, 'created -', 'facts ' + d[241:497].hex()]
    out['channels'] = ['%d %d 64 - 0 64 0' % (c, 256 * (c & 1)) for c in range(8)] + \
        ['8 128 64 mute 0 64 0', '63 128 64 mute 0 64 0']
    out['orders'] = ['length 128'] + [' '.join('%03d' % o for o in orders[r:r + 16]) for r in range(0, 256, 16)]
    msg = text.replace(b'\r', b'\n').decode('cp437').encode()
    out['text'] = ['title "%s"' % cp437(title), 'message %d %s' % (len(msg), sha(msg))]
    out['samples'] = ['count %d' % s]
    starts, at = [], min(497 + 25 * s, len(f))
    for i in range(p):
        starts.append(at)
        rows = (d[369 + i] + 1) & 255
        at = min(at + 24 * rows, len(f))
        if at + 24 * (64 - rows) <= len(f):
            at += 24 * (64 - rows)
    for i in range(s):
        h = d[497 + 25 * i:522 + 25 * i]
        length, start, end = struct.unpack('<III', h[13:25])
        flag = end <= length
        if not flag:
            end = 0
        data = '-'
        if length:
            pts = f[at:at + length]
            if len(pts) == length:
                at += length
                pts = bytes(b ^ 0x80 for b in pts)
            else:
                pts = bytes(length)
            data = sha(pts)
            if start >= end:
                start = end = 0
                flag = False
        out['samples'].append('smp %d len %d loop %d %d sus 0 0 tune hz:8363 vol 240 rawvol 60 gvol 64 pan 0 rawpan 0 '
                              'flags %s vib sine 0 0 0 adlib - origin 669 data %s'
                              % (i + 1, length, start, end, 'loop' if flag else '-', data))
        out['text'].append('smp %d "%s" "%s"' % (i + 1, cp437(h[:13]), cp437(h[:12])))

    stored, derived = {}, {}
    for n in range(p):
        rows = (d[369 + n] + 1) & 255
        b = d[starts[n]:]
        cells, played = {}, {}
        for c in range(8):
            run = None
            for r in range(rows):
                b0, b1, b2 = b[(r * 8 + c) * 3:(r * 8 + c) * 3 + 3]
                pitch = (b0 >> 2) + 37 if b0 < 254 else 0
                ins = (b0 & 3) * 16 + (b1 >> 4) + 1 if b0 < 254 else 0
                vol = ('v', (b1 & 15) * 4) if b0 != 255 else ('-', 0)
                cmd = ('6%x' % (b2 >> 4), b2 & 15) if b2 != 255 else ('-', 0)
                if pitch or ins or vol[0] == 'v' or cmd[0] != '-':
                    cells[r, c] = (note_text(pitch), ins, slot(*vol), slot(*cmd))
                if pitch:
                    run = None
                if b2 != 255:
                    run = b2
                    if b2 & 15 == 0 and b2 != 0x30:
                        run = None
                fx = ('-', 0)
                if run is not None:
                    e, q, on = running_effect(run >> 4, run & 15)
                    fx = (e, q)
                    if not on:
                        run = None
                played[r, c] = [note_text(pitch), ins, slot(*vol), fx]
        stored[n] = (rows, cells)

        def put(r, stop, fx):
            for c in range(9):
                cell = played.setdefault((r, c), ['...', 0, '..', ('-', 0)])
                if cell[3][0] == stop:
                    return
                if cell[3][0] == '-':
                    cell[3] = fx
                    return
        put(0, 'A', ('A', d[241 + n]))
        if 1 <= rows < 32:
            put(rows - 1, None, ('C', 0))
        derived[n] = (max(rows, 32), played)

    play = list(orders)
    if loop:
        restart(play, derived, loop)
    out['patterns'] = []
    for n in sorted(stored):
        out['patterns'] += dump_cells(n, stored[n][0], stored[n][1], '%d %d %s %03d %s %s .. ..')
    out['derive it'] = ['orders %d' % max([i + 1 for i in range(256) if play[i] != 255] or [0])]
    out['derive it'] += [' '.join('%03d' % o for o in play[r:r + 16]) for r in range(0, 256, 16)]
    for n in sorted(derived):
        cells = {k: (v[0], v[1], v[2], slot(*v[3])) for k, v in derived[n][1].items()
                 if v[0] != '...' or v[1] or v[2] != '..' or v[3] != ('-', 0)}
        out['derive it'] += dump_cells(n, derived[n][0], cells, '%d %d %s %03d %s %s')
    return out


def restart(orders, pats, target_order):
    """SPEC-song 14.3"""
    n = 0
    while n < 256 and orders[n] < 240:
        n += 1
    last = max(n - 1, 0)
    p = orders[last]
    if p >= 240 or p not in pats:
        return
    if orders[:n].count(p) > 1:
        new = max(orders[:n]) + 1
        while new in pats:
            new += 1
        if new >= 240:
            return
        rows, cells = pats[p]
        pats[new] = (rows, {k: list(v) for k, v in cells.items()})
        orders[last] = p = new
    rows, cells = pats[p]
    for r in range(rows):
        fx = [cells[r, c][3] if (r, c) in cells else ('-', 0) for c in range(64)]
        target = None
        for c in range(64):
            if fx[c] == ('C', 0) or (fx[c][0] == '-' and target is None):
                target = c
        kinds = [x[0] for x in fx]
        if 'B' not in kinds and target is not None and ('C' in kinds or r == rows - 1):
            cells.setdefault((r, target), ['...', 0, '..', ('-', 0)])[3] = ('B', target_order)


cases = []


def case(name, data, extra=(), rulesets=('it',)):
    """the whole dump read() predicts, under each rule set, with the lines of extra after it"""
    want = read(data)
    blocks = []
    for rs in rulesets:
        lines = ['[load]']
        if want is None:
            lines += ['result unsupported']
        else:
            # BASS doesn't load 669, so the profile says `it` whatever was asked for
            lines += ['result ok', 'format 669', 'ruleset it', '[profile]', 'source 669', 'codepage cp437']
            for section in ('song', 'channels', 'orders', 'patterns', 'samples', 'derive it', 'text'):
                lines += ['[%s]' % section] + want[section]
            lines += ['[derive bass]', 'unavailable', '[info]', 'bassread none']
        blocks.append((rs, lines + list(extra)))
    cases.append((name, data, blocks))


# ---------------------------------------------------------------------------------------------
# Detection and the counts (1)

ALL = ('it', 'bass20', 'bass18')
one = pattern({(0, 0): note(24, 0, 15), (4, 1): note(30, 1, 8, 0x05)})
base = f669(samples=[sample(b'one', 40, 8, 40), sample(b'two', 9)], patterns=[one])
case('n00-if', base, rulesets=ALL)
case('n00-jn', b'JN' + base[2:], rulesets=ALL)
case('n01-mark', b'iF' + base[2:300])
case('n01-112-bytes', base[:112])
case('n01-113-bytes', base[:113])
case('n02-samples-64', f669(samples=[sample(b's%d' % i) for i in range(64)]))
case('n02-samples-65', f669(samples=[sample()], nsamples=65)[:500])
case('n02-patterns-0', f669(patterns=[], orders=()))
case('n02-patterns-128', f669(patterns=[], npatterns=128, breaks=[255] * 128, orders=(0, 127)))
case('n02-patterns-129', f669(patterns=[])[:111] + b'\x81' + bytes(200))
case('n02-loop-127', f669(loop=127))
case('n02-loop-128', f669(loop=128)[:600])

# ordinary text: letters at 110 fail the count tests; a text with digits and spaces there fails
# on a break row, unless it's too short to have any
words = b'if a file is plain text, most bytes in it are letters, and letters are above the largest count here. '
case('n03-text', words * 6)
text = bytearray(words * 6)
text[110:113] = b'1 2'
case('n03-text-digits', bytes(text))
case('n03-text-short', bytes(text[:240]))

# ---------------------------------------------------------------------------------------------
# Message and title (2)

case('n04-message-nuls', f669(message=b'first\0hidden'.ljust(36, b'x') + b'\0' + b'y' * 35 + b' third \t '.ljust(36)))
case('n04-title-long', f669(message=b'  a title of thirty-six characters..' + b'b' * 36 + b'c' * 36))
case('n04-title-breaks', f669(message=(b' one\rtwo\n' + b'\x80').ljust(36) + b'\r\n'.ljust(36) + b'z'.rjust(36)))
case('n04-title-blank', f669(message=b' ' * 36 + b'second'.ljust(36)))

# ---------------------------------------------------------------------------------------------
# Orders (3) and the restart rewrite

two = [pattern({(63, c): effect(0x01) for c in range(2)}), pattern({(20, 0): note(1, 2, 3)})]
case('n05-orders', f669(patterns=two, orders=[1, 254, 0, 200, 0]))
case('n05-orders-full', f669(patterns=two, orders=[0, 1] * 64))
case('n05-restart', f669(patterns=two, orders=[1, 0], loop=1))
case('n05-restart-twice', f669(patterns=two, orders=[0, 1, 0], loop=1))
case('n05-restart-short', f669(patterns=two, orders=[0, 1], loop=1, breaks=[63, 9]))
case('n05-restart-none', f669(patterns=two, orders=[0, 1], loop=0, breaks=[63, 9]))

# ---------------------------------------------------------------------------------------------
# Samples (4)

case('n06-names', f669(samples=[sample(b'thirteenchars'), sample(b'a\0b'), sample(b'\0hidden'), sample(b'\x80')]))
loops = [(16, 0, 0), (16, 4, 16), (16, 4, 17), (16, 9, 9), (16, 10, 4), (16, 0, 1), (0, 0, 0), (0, 3, 9),
         (16, 0xFFFFFFFF, 0xFFFFFFFF), (1, 0, 1)]
data = f669(samples=[sample(b'loop', *x) for x in loops])
case('n06-loops', data)
# without sample data the fix-up doesn't run, so the flag set for an end of 0 stays
cases[-1][2].append(('it -s', ['[samples]', 'smp 1 len 16 loop 0 0 * flags loop * data -',
                               'smp 3 len 16 loop 4 0 * flags - * data -', 'smp 4 len 16 loop 9 9 * flags loop *']))
case('n06-short-data', f669(samples=[sample(b'long', 30, 2, 20), sample(b'fits', 10)])[:-20])

# ---------------------------------------------------------------------------------------------
# Patterns (5): break rows

cells = {(r, c): note((r + c) % 63, (r * 5 + c) % 64, r % 16) for r in (0, 1, 9, 30, 31, 32, 62, 63) for c in (0, 7)}
BREAKS = [0, 1, 30, 31, 62, 63, 255]
case('n07-breaks', f669(patterns=[pattern(cells)] * len(BREAKS), breaks=BREAKS, orders=range(len(BREAKS)),
                        tempos=[5, 3, 4, 5, 6, 7, 8]))
for k in (64, 254):
    case('n07-break-%d' % k, f669(breaks=[k])[:600])
# a break row above 63 past the pattern count isn't read
case('n07-break-unused', f669(breaks=[63, 64]))
case('n07-notes', f669(patterns=[pattern({(r, c): bytes([r * 8 + c, 0x5A, 0xFF])
                                         for r in range(32) for c in range(8)})]))

# ---------------------------------------------------------------------------------------------
# Commands (6)

for half in range(2):
    # each command byte, a row it can carry on over, then a note that ends it
    p = {}
    for i in range(128):
        r, c = (i % 16) * 4, i // 16
        p[r, c] = effect(half * 128 + i)
        p[r + 2, c] = note(12, 1, 15)
    case('n08-commands-%d' % half, f669(patterns=[pattern(p)]))
case('n08-carry', f669(patterns=[pattern({
    (0, 0): note(10, 0, 15, 0x03), (5, 0): effect(0x12), (9, 0): effect(0x10), (12, 0): effect(0x30),
    (14, 0): effect(0x71), (20, 0): note(11, 0, 15), (22, 0): note(11, 0, 15, 0x25), (30, 0): effect(0x40),
    (3, 1): effect(0x61), (6, 1): effect(0x62), (8, 1): effect(0x60),
    (2, 2): effect(0x55), (4, 2): effect(0x81), (7, 2): effect(0xFE, 0xFE, 9), (9, 2): effect(0xFF, 0xFE, 4),
    (60, 7): effect(0x4A)}), pattern({(0, 5): note(1, 1, 1)})], orders=[0, 1]))
# where the pattern's speed goes
rows = [{0: 0x57}, {0: 0x01, 1: 0x02, 3: 0x57}, {c: 0x01 for c in range(8)},
        {c: 0x57 if c == 7 else 0x01 for c in range(8)}, {0: 0x85}, {}, {c: 0x01 for c in range(7)},
        {c: 0x01 for c in range(8)}]
case('n09-speeds', f669(patterns=[pattern({(0, c): effect(v) for c, v in row.items()}) for row in rows],
                        tempos=[6, 5, 4, 3, 2, 0, 1, 7], breaks=[63] * 6 + [0, 0], orders=range(8)))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (8)

big = f669(samples=[sample(b'one', 40, 8, 40), sample(b'two', 9)], patterns=[one, one], orders=[0, 1, 0],
           message=b'cut'.ljust(36, b'.') * 3)
for n in (300, 420, 510, 1000, 2090, 3650):
    case('n10-cut-%d' % n, big[:n])
# the seek past the rows after the break fails, so the next pattern starts there
case('n10-cut-after-break', f669(patterns=[pattern(cells), one], breaks=[9, 63], orders=[0, 1])[:497 + 24 * 30])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.669'), 'wb') as fh:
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
