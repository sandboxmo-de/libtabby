# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# What the vector generators of several song formats share: the structural dump's lines, the
# restart rewrite of SPEC-song 14.3, and writing the files. Worked out from the specs,
# independently of the C code.

import hashlib
import os

NAMES = ['C-', 'C#', 'D-', 'D#', 'E-', 'F-', 'F#', 'G-', 'G#', 'A-', 'A#', 'B-']
SPECIAL = {255: '===', 254: '^^^', 253: '~~~'}
GLYPHS = dict(zip(list(range(1, 32)) + [127], '☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼⌂'))


def sha(b):
    return hashlib.sha256(b).hexdigest()


def note_text(n):
    return '...' if n == 0 else SPECIAL[n] if n in SPECIAL else '%s%d' % (NAMES[(n - 1) % 12], (n - 1) // 12)


def slot(t, p):
    return '..' if t == '-' and p == 0 else '%s:%02x' % (t, p)


def dump_cells(n, rows, cells, form):
    """a pattern's lines as the dump prints them; cells {(row, channel): fields}"""
    lines = [form % ((r, c) + tuple(v)) for (r, c), v in sorted(cells.items())]
    width = max([c + 1 for _, c in cells] or [0])
    text = ''.join(line + '\n' for line in lines)
    return ['pattern %d rows %d width %d hash %s' % (n, rows, width, sha(text.encode()))] + lines


def stored_pattern(n, rows, cells):
    """cells {(row, channel): (note, instrument, slot 1, slot 2[, slot 3])}, each slot (type, parameter)"""
    out = {}
    for key, v in cells.items():
        slots = [slot(*s) for s in v[2:]]
        slots += ['..'] * (4 - len(slots))
        if v[0] or v[1] or slots != ['..'] * 4:
            out[key] = [note_text(v[0]), v[1]] + slots
    return dump_cells(n, rows, out, '%d %d %s %03d %s %s %s %s')


def played(orders, pats, target=0):
    """the lines of [derive it]: orders is a list of 256, pats {number: (rows, {(row, channel):
    (note, instrument, volume, effect)})}"""
    orders = list(orders)
    pats = {n: (rows, {k: [note_text(v[0]), v[1], slot(*v[2]), v[3]] for k, v in cells.items()})
            for n, (rows, cells) in pats.items()}
    if target:
        restart(orders, pats, target)
    out = ['orders %d' % max([i + 1 for i in range(256) if orders[i] != 255] or [0])] + rows16(orders)
    for n in sorted(pats):
        cells = {k: (v[0], v[1], v[2], slot(*v[3])) for k, v in pats[n][1].items()
                 if v[0] != '...' or v[1] or v[2] != '..' or v[3] != ('-', 0)}
        out += dump_cells(n, pats[n][0], cells, '%d %d %s %03d %s %s')
    return out


def restart(orders, pats, target_order):
    """SPEC-song 14.3; cells are [note, instrument, volume, (effect, parameter)]"""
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


def rows16(o):
    return [' '.join('%03d' % x for x in o[r:r + 16]) for r in range(0, 256, 16)]


def text_line(b):
    """a line of a message kept in fields of a fixed width"""
    return b.split(b'\0')[0].rstrip(b' \t\r\n') + b'\n'


def message(b):
    text = b.replace(b'\r', b'\n').decode('cp437').translate({k: v for k, v in GLYPHS.items() if k != 10}).encode()
    return 'message %d %s' % (len(text), sha(text))


def cp437(b):
    return b.split(b'\0')[0].decode('cp437').translate(GLYPHS)


def sample_lines(n, origin, length=0, loop=(0, 0), looped=False, pingpong=False, wide=False, c5=8363, vol=256, rawvol=64,
                 data=None, name=b'', dos=b'', vib='sine 0 0 0', pan=None):
    """the line of a sample in [samples] and the one in [text]; data is None when there's none"""
    a, b = loop
    if data is not None:
        # the loop fix-up of SPEC-song 8.8
        b = min(b, length)
        if a >= b:
            a = b = 0
            looped = pingpong = False
    flags = [x for x, on in (('16bit', wide), ('loop', looped), ('pingpong', pingpong), ('pan', pan is not None)) if on]
    return ('smp %d len %d loop %d %d sus 0 0 tune hz:%d vol %d rawvol %d gvol 64 pan %d rawpan 0 flags %s vib %s adlib - '
            'origin %s data %s' % (n, length, a, b, c5, vol, rawvol, pan or 0, ','.join(flags) or '-', vib, origin,
                                   '-' if data is None else sha(data)),
            'smp %d "%s" "%s"' % (n, cp437(name), cp437(dos)))


def write(out, ext, cases):
    """cases: (name, file, [(rule set, lines)]). Writes NAME.ext, NAME.expect and MANIFEST."""
    os.makedirs(out, exist_ok=True)
    manifest = []
    for name, data, blocks in cases:
        with open(os.path.join(out, '%s.%s' % (name, ext)), 'wb') as fh:
            fh.write(data)
        with open(os.path.join(out, name + '.expect'), 'w', encoding='utf-8', newline='\n') as fh:
            for rs, lines in blocks:
                fh.write('@ %s\n' % rs)
                for line in lines:
                    fh.write(line + '\n')
        manifest.append('%s %s' % (name, sha(data)))
    with open(os.path.join(out, 'MANIFEST'), 'w', newline='\n') as fh:
        fh.write('\n'.join(manifest) + '\n')
    print('%d cases' % len(cases))


def blocks(want, fmt, rulesets, codepage='cp437'):
    """what a file of a format that only the IT rules play says under each rule set asked for. want: the
    dump's sections, or a result other than ok."""
    lines = ['[load]']
    if isinstance(want, str):
        lines += ['result ' + want]
    else:
        lines += ['result ok', 'format ' + fmt, 'ruleset it', '[profile]', 'source ' + fmt, 'codepage ' + codepage]
        for section in ('song', 'channels', 'orders', 'patterns', 'instruments', 'samples', 'derive it', 'text'):
            if section in want:
                lines += ['[%s]' % section] + want[section]
        lines += ['[derive bass]', 'unavailable', '[info]', 'bassread none']
    return [(rs, lines) for rs in rulesets]
