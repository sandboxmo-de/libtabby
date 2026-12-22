# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic MTM test files of SPEC-load-mtm 11 into tests/song/vectors/mtm/: for each
# case NAME, NAME.mtm and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-mtm-vectors.py tests/song/vectors/mtm
#
# Each file is a small MTM file built from the format's documented layout with one change. The
# expected lines are worked out here from SPEC-load-mtm and SPEC-song, independently of the C
# code: read() below is a second reading of the spec under each rule set, with the stored cells,
# their IT-rules form and what the BASS player derives. Each pattern's line in the dump has a hash
# over all its cells, so the expectations cover the ones not listed too.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/mtm'
ALL = ('it', 'bass20', 'bass18')


def sha(b):
    return hashlib.sha256(b).hexdigest()


# ---------------------------------------------------------------------------------------------
# Building files

def cell(pitch=0, ins=0, fx=0, param=0):
    """pitch 0 (none)..63, instrument 0..63, effect 0..15"""
    return bytes([(pitch << 2) | (ins >> 4), ((ins & 15) << 4) | fx, param])


def track(cells=None):
    b = bytearray(192)
    for r, v in (cells or {}).items():
        b[r * 3:r * 3 + 3] = v
    return bytes(b)


def sample(name=b'', length=0, start=0, end=0, fine=0, vol=64, attr=0, data=None):
    """length and the loop in bytes"""
    return dict(head=name.ljust(22, b'\0')[:22] + struct.pack('<IIIbBB', length, start, end, fine, vol, attr),
                data=bytes(128 + (i * 37) % 100 for i in range(length)) if data is None else data)


def mtm(name=b'test', version=0x10, tracks=(), patterns=((),), orders=(0,), last_order=None, comment=b'', samples=(),
        attr=0, beats=64, channels=4, pans=(0, 15, 15, 0), last_pattern=None, ntracks=None):
    """patterns: lists of track numbers, 0 for none"""
    h = b'MTM' + bytes([version]) + name.ljust(20, b'\0')[:20]
    h += struct.pack('<HBBHBBBB', len(tracks) if ntracks is None else ntracks,
                     len(patterns) - 1 if last_pattern is None else last_pattern,
                     len(orders) - 1 if last_order is None else last_order,
                     len(comment), len(samples), attr, beats, channels)
    h += bytes(pans).ljust(32, b'\x08')
    assert len(h) == 66
    h += b''.join(s['head'] for s in samples) + bytes(orders).ljust(128, b'\0') + b''.join(tracks)
    for p in patterns:
        h += struct.pack('<32H', *(list(p) + [0] * (32 - len(p))))
    return h + comment + b''.join(s['data'] for s in samples)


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


def it_effect(e, q):
    """SPEC-load-mtm 7 and SPEC-load-mod 6.3: ((volume), (effect))"""
    none = ('-', 0)
    if e == 10 and q >= 16:
        q &= 0xF0
    if e == 8 or (e == 14 and q >> 4 in (0, 3, 4, 6, 7, 15)):
        return none, none
    x, y = q >> 4, q & 15
    if q == 0 and e in (0, 1, 2, 10):
        return none, none
    if e == 14 and (q == 0x90 or (y == 0 and x in (1, 2, 10, 11))):
        return none, none
    if e == 12:
        return ('v', min(q, 64)), none
    if e in (5, 6):
        return none, ('LK'[e - 5], q & 0xF0 or q)
    if e == 10:
        return none, ('D', 0xE0 if q == 0xF0 else 0x0E if q == 0x0F else q)
    if e == 13:
        return none, ('C', (x * 10 + y) % 256)
    if e == 15:
        return none, ('A' if q <= 0x20 else 'T', q)
    if e == 14:
        table = {1: ('F', 0xF0 + y), 2: ('E', 0xF0 + y), 5: ('S', 0x20 + y), 9: ('Q', y), 10: ('D', y * 16 + 15),
                 11: ('D', 0xF0 + min(y, 14))}
        return none, table.get(x, ('S', q))
    return none, ({0: 'J', 1: 'F', 2: 'E', 3: 'G', 4: 'H', 7: 'R', 9: 'O', 11: 'B'}[e], q)


BASS_CMD = [0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12]


def text_line(b):
    return b.split(b'\0')[0].rstrip(b' \t\r\n') + b'\n'


def read(f, rs):
    """the dump's sections for file f under rule set rs, or a result other than ok"""
    if f[:3] != b'MTM':
        return 'unsupported'
    if len(f) < 34:
        return 'format-error'
    k, last_p, last_o, ncomment, s, _, beats, ch = struct.unpack('<HBBHBBBB', f[24:34])
    p, length = last_p + 1, last_o + 1
    if rs == 'bass20' and length > 128:
        rs = 'it'    # 2.0 refuses the file
    bass = rs != 'it'
    d = f + bytes(66 + 37 * s + 128 + 192 * k + 64 * p + ncomment + 64)
    r_max = min(beats, 64)
    out = {'load': ['result ok', 'format mtm', 'ruleset ' + rs]}
    pans = [(f[34 + i] & 15) if 34 + i < len(f) else 15 for i in range(32)]
    out['channels'] = ['%d %d 64 %s %d 64 0' % (c, 4 * ((17 * pans[c] + 2) // 4), 'mute' if c >= ch else '-', pans[c])
                       for c in range(32)]
    out['channels'] += ['%d 128 64 %s 0 64 0' % (c, 'mute' if c >= ch else '-') for c in range(32, 64)]
    out['song'] = ['flags oldfx,compatgxx', 'speed 6', 'tempo 125', 'globalvol 128', 'mixvol 48', 'raw 6 125 128 48',
                   'pansep 128', 'restart 0', 'created %02x' % f[3], 'facts -']
    at = 66 + 37 * s
    orders = (list(d[at:at + 128]) + [0] * 128)[:length] if bass else list(d[at:at + 128])[:length % 256]
    kept = len(orders)
    orders += [255] * (256 - kept)
    rows16 = [' '.join('%03d' % o for o in orders[r:r + 16]) for r in range(0, 256, 16)]
    out['orders'] = ['length %d' % kept] + rows16
    out['derive it'] = ['orders %d' % max([i + 1 for i in range(256) if orders[i] != 255] or [0])] + rows16

    # patterns
    tracks_at = at + 128
    words_at = tracks_at + 192 * k
    patterns, differs = [], beats < 64 or p > 240 or length > 128
    out['patterns'] = []
    rows = 64 if bass else max(r_max, 32)
    for n in range(p if bass else min(p, 240)):
        used = struct.unpack('<32H', d[words_at + 64 * n:words_at + 64 * n + 64])
        cells = {}
        for c, t in enumerate(used):
            if t > k:
                if not bass:
                    return 'format-error'
                differs = True
                continue
            if t == 0:
                continue
            for r in range(64 if bass else r_max):
                b0, b1, b2 = d[tracks_at + 192 * (t - 1) + 3 * r:][:3]
                v = (b0 >> 2, (b0 & 3) * 16 + (b1 >> 4), b1 & 15, b2)
                if v != (0, 0, 0, 0):
                    cells[r, c] = v
        patterns.append(cells)
        out['patterns'] += dump_cells(n, rows, {
            at_: (note_text(v[0] + 37 if v[0] else 0), v[1], slot('m%x' % v[2], v[3]) if v[2] or v[3] else '..')
            for at_, v in cells.items()}, '%d %d %s %03d .. %s .. ..')
    for n, cells in enumerate(patterns[:240]):
        played = {}
        for at_, v in cells.items():
            vol, fx = it_effect(v[2], v[3])
            played[at_] = [note_text(v[0] + 37 if v[0] else 0), v[1], slot(*vol), fx]
        if not bass and 1 <= r_max < 32:
            c = 0
            while played.get((r_max - 1, c), [0, 0, 0, ('-', 0)])[3] != ('-', 0):
                c += 1
            played.setdefault((r_max - 1, c), ['...', 0, '..', None])[3] = ('C', 0)
        out['derive it'] += dump_cells(n, rows, {
            at_: (v[0], v[1], v[2], slot(*v[3])) for at_, v in played.items()
            if v[0] != '...' or v[1] or v[2] != '..' or v[3] != ('-', 0)}, '%d %d %s %03d %s %s')

    # the comment
    at = words_at + 64 * p
    msg = b''
    for i in range(0, ncomment, 40):
        width = min(40, ncomment - i)
        if len(msg) + width + 1 >= 8000:
            break
        msg += text_line(d[at + i:at + i + width])
    text = msg.replace(b'\r', b'\n').decode('cp437').encode()
    out['text'] = ['title "%s"' % f[4:24].split(b'\0')[0].decode('cp437'), 'message %d %s' % (len(text), sha(text))]

    # samples
    at += ncomment
    out['samples'] = ['count %d' % s]
    smp = []
    for i in range(s):
        h = d[66 + 37 * i:103 + 37 * i]
        size, start, end, fine, vol, attr = struct.unpack('<IIIbBB', h[22:])
        wide = attr & 1
        loop = (end - start) % 2**32 > 2
        frames, start, end = (size // 2, start // 2, end // 2) if wide else (size, start, end)
        cut = min(end, frames)
        theirs = cut > start and not (start == 0 and cut < 3)
        differs = differs or theirs != (loop and cut > start)
        if bass:
            loop, end = theirs, cut
        if not loop:
            start = end = 0
        data, cut_off = '-', False
        if frames:
            want = frames * (1 + wide)
            pts = f[at:at + want]
            if bass and len(pts) < want:
                # the bytes that are there, then zeros; none at all is an empty sample
                differs, cut_off = True, not pts
                pts, at = bytes(b ^ 0x80 if not wide or j & 1 else b for j, b in enumerate(pts.ljust(want, b'\0'))), len(f)
            elif len(pts) == want:
                at += len(pts)
                pts = bytes(b ^ 0x80 if not wide or j & 1 else b for j, b in enumerate(pts))
            else:
                pts = bytes(want)
            data = sha(pts)
            end = min(end, frames)
            if cut_off:
                frames, data = 0, '-'
            elif start >= end:
                start = end = 0
                loop = False
        flags = ','.join(x for x, on in (('16bit', wide), ('loop', loop)) if on) or '-'
        out['samples'].append('smp %d len %d loop %d %d sus 0 0 tune mtm:%02x:%d vol %d rawvol %d gvol 64 pan 0 rawpan 0 '
                              'flags %s vib sine 0 0 0 adlib - origin mtm data %s'
                              % (i + 1, frames, start, end, fine & 255, int(8363 * 2 ** (16 * fine / 1536)), vol * 4, vol,
                                 flags, data))
        out['text'].append('smp %d "%s" ""' % (i + 1, h[:22].split(b'\0')[0].decode('cp437')))
        silent = data == '-' or frames == 2
        smp.append('smp %d %d 0 %d -1 64 0 0 0 0%s' % (i + 1, (((fine ^ 8) & 15) + 8) * 16, vol, ' silent' if silent else ''))

    out['profile'] = ['source mtm', 'codepage cp437',
                      'mtmwalk ' + ('schism' if not bass else 'bass differs' if differs else 'bass same')]
    out['info'] = ['bassread mtm']

    # what BASS derives (8)
    b = ['flags 00000008', 'level 0', 'nch %d' % ch, 'channels %d' % min(ch, 64), 'speed 6', 'tempo 125', 'globalvol 64',
         'restart 0', 'orders %d' % kept]
    o = orders[:kept] + [0] * (256 - kept)
    b += [' '.join('%03d' % x for x in o[r:r + 16]) for r in range(0, 256, 16)]
    b += ['chn %d %d 64 *' % (c, pans[c] * 17) for c in range(32)]
    b += ['patterns %d' % p]
    for n, cells in enumerate(patterns):
        b.append('pattern %d rows %d' % (n, rows))
        for (r, c), v in sorted(cells.items()):
            if c >= ch:
                b.append('!%d %d *' % (r, c))
                continue
            fx = ' %d:%d' % (BASS_CMD[v[2]], v[3]) if v[2] or v[3] else ''
            b.append('%d %d %d %d%s' % (r, c, v[0] + 24 if v[0] else 0, v[1], fx))
    if len(patterns) > 1:
        b = [x for x in b if x[:1] != '!']    # another pattern may have a cell there
    out['derive bass'] = b + ['samples %d' % s] + smp + ['instruments 0']
    if length > 128 and not bass:
        out['derive bass'] = ['unavailable']
    return out


cases = []


# What the rule sets have in common is listed once: the cells only for `it`, where a hash stands for
# them under the BASS rule sets, and BASS's own cells only for bass20
SECTIONS = {'it': ('load', 'profile', 'song', 'channels', 'orders', 'patterns', 'samples', 'derive it', 'info', 'text'),
            'bass20': ('load', 'profile', 'orders', 'patterns', 'samples', 'derive it', 'derive bass'),
            'bass18': ('load', 'profile', 'orders', 'patterns', 'samples', 'derive it', 'derive bass')}


def brief(rs, section, lines):
    if (rs == 'it' or section not in ('patterns', 'derive it', 'derive bass')) or (rs == 'bass20' and section == 'derive bass'):
        return lines
    return [x for x in lines if not x.lstrip('!').split(' ')[0].isdigit() or len(x) == 63]    # 63: a line of orders


def case(name, data, rulesets=ALL):
    blocks = []
    for rs in rulesets:
        want = read(data, rs)
        lines = []
        if isinstance(want, str):
            lines = ['[load]', 'result ' + want]
        else:
            for section in SECTIONS[rs]:
                lines += ['[%s]' % section] + brief(rs, section, want[section])
        blocks.append((rs, lines))
    cases.append((name, data, blocks))


# ---------------------------------------------------------------------------------------------
# Header (1, 2)

lead = track({0: cell(24, 1), 7: cell(30, 2, 12, 40), 16: cell(12, 1, 10, 3), 63: cell(1, 63, 15, 255)})
second = track({r: cell(r, r & 15, 0, 0x37 if r % 3 == 0 else 0) for r in range(1, 64)})
two = [lead, second]
smps = [sample(b'one', 40, 8, 40), sample(b'two', 9)]
base = mtm(name=b'a title of 20 bytes!', tracks=two, patterns=[(1, 2)], samples=smps)
case('t00-minimal', base)
case('t01-mark', b'MTN' + base[3:])
for n in (3, 33, 34, 35, 65):
    case('t01-%d-bytes' % n, base[:n])
case('t02-version-title', mtm(version=0xAB, name=b'nul\0hidden', tracks=two, patterns=[(2,)]))
case('t02-pans', mtm(pans=[i | 0x30 for i in range(16)] * 2, channels=32, tracks=[lead], patterns=[(0,) * 31 + (1,)]))
for c in (0, 1, 32, 33, 255):
    case('t02-channels-%d' % c, mtm(channels=c, tracks=two, patterns=[(1, 2) + (0,) * 29 + (1,)]))

# ---------------------------------------------------------------------------------------------
# Orders (4) and the counts at their limits

case('t03-orders', mtm(orders=[1, 254, 0, 200, 255, 1], tracks=two, patterns=[(1,), (2,)]))
case('t03-last-order-255', mtm(orders=[0, 0, 0], last_order=255, tracks=two, patterns=[(1,)]))
case('t03-last-order-127', mtm(orders=[0, 1] * 64, tracks=two, patterns=[(1,), (2,)]))
case('t03-last-order-200', mtm(orders=[0, 1] * 64, last_order=200, tracks=two, patterns=[(1,), (2,)]))
case('t03-patterns-240', mtm(orders=[0, 239], tracks=two, patterns=[()] * 239 + [(1,)]))
case('t03-patterns-241-huge', mtm(orders=[0, 240], tracks=two, patterns=[()] * 240 + [(1,)]))
case('t03-bad-track-241-huge', mtm(tracks=two, patterns=[()] * 240 + [(3,)]))
case('t04-no-tracks', mtm(tracks=[], patterns=[()]))
case('t04-track-over', mtm(tracks=two, patterns=[(2, 3, 65535), (1,)], orders=[0, 1]))

# ---------------------------------------------------------------------------------------------
# Beats per track (5, 7): a track takes 192 bytes whatever they are

for b in (0, 1, 31, 32, 63, 65, 255):
    case('t05-beats-%d' % b, mtm(beats=b, tracks=[lead, second, lead], patterns=[(1, 2), (3, 0, 2)], orders=[0, 1],
                                samples=[sample(b'after', 6)], comment=b'here'))
busy = track({15: cell(0, 0, 4, 0x11)})
param = track({15: cell(0, 0, 8, 0x80)})    # no effect under the IT rules, so its channel is free
case('t05-break-busy', mtm(beats=16, tracks=[busy, param], patterns=[(1, 1, 2, 1), (1,) * 32, (1, 0, 1), ()],
                          orders=[0, 1, 2, 3]))

# ---------------------------------------------------------------------------------------------
# Cells and effects (5, 7, 8)

PARAMS = (0x00, 0x01, 0x10, 0x20, 0x21, 0x37, 0x41, 0x0F, 0xF0, 0xFF)
grid = []
for i in range(3):
    cells = {}
    for j in range(64):
        n = i * 64 + j
        if n < 160:
            cells[j] = cell(0, 0, n // 10, PARAMS[n % 10])
    grid.append(track(cells))
case('t06-effects', mtm(tracks=grid, patterns=[(1, 2, 3)]))
ext = [track({r: cell(0, 0, 14, i * 64 + r) for r in range(64)}) for i in range(4)]
case('t06-extended', mtm(tracks=ext, patterns=[(1, 2, 3, 4)]))
case('t06-notes', mtm(tracks=[track({r: cell(r, 63 - r) for r in range(64)})], patterns=[(1, 0, 1)]))

# ---------------------------------------------------------------------------------------------
# Samples (3)

case('t07-finetune', mtm(samples=[sample(b'f%d' % x, 4, fine=x) for x in (-128, -16, -8, -1, 0, 1, 7, 8, 16, 127)]))
case('t07-volume', mtm(samples=[sample(b'v', 4, vol=x) for x in (0, 64, 65, 255)]))
loops = [(20, 0, 2), (20, 0, 3), (20, 4, 6), (20, 4, 7), (20, 9, 4), (20, 4, 40), (20, 25, 40), (0, 0, 9), (2, 0, 0), (1, 0, 0)]
case('t07-loops', mtm(samples=[sample(b'l', *x) for x in loops]))
case('t07-16bit', mtm(samples=[sample(b'w', n, a, b, attr=1) for n, a, b in
                               ((8, 0, 8), (9, 1, 8), (2, 0, 0), (12, 4, 7), (1, 0, 0), (6, 2, 4))]))
case('t07-names', mtm(samples=[sample(b'a name of 22 bytes, ok'), sample(b'\0hidden'), sample(b'\x80')]))
case('t07-count-255', mtm(samples=[sample(b's%d' % i, i & 1) for i in range(255)]))
case('t07-short-data', mtm(samples=[sample(b'long', 30, 2, 20), sample(b'fits', 10)])[:-20])
case('t07-short-16bit', mtm(samples=[sample(b'long', 30, 2, 20, attr=1), sample(b'none', 10)])[:-23])

# ---------------------------------------------------------------------------------------------
# The comment (6)

data = [sample(b'after', 5)]
case('t08-comment-40', mtm(comment=b'x' * 40, samples=data))
case('t08-comment-41', mtm(comment=b'first \t'.ljust(40) + b'y', samples=data))
case('t08-comment-nuls', mtm(comment=b'one\0hidden'.ljust(40, b'z') + bytes(40) + b'th\rree\r\n'.ljust(40), samples=data))
case('t08-comment-9000', mtm(comment=b'q' * 9000, samples=data))
# 195 lines of 40 make 7995 bytes of text, so a last line of 3 fits below 8000 and one of 4
# doesn't. The width counts before trimming: a full line of blanks doesn't fit either.
for n in (3, 4):
    case('t08-comment-edge-%d' % n, mtm(comment=b'q' * 7800 + b'r' * n, samples=data))
case('t08-comment-edge-blank', mtm(comment=b'q' * 7800 + b'r'.ljust(40) + b't', samples=data))

# ---------------------------------------------------------------------------------------------
# Files cut in each part (11)

big = mtm(tracks=two, patterns=[(1, 2), (2, 1)], orders=[0, 1, 0], samples=smps, comment=b'a comment'.ljust(50, b'.'))
for n in (90, 110, 145, 200, 268, 269, 300, 500, 655, 700, 790, 800, 850):
    case('t09-cut-%d' % n, big[:n])

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.mtm'), 'wb') as fh:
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
