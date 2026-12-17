# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""Writes small IT modules that make the BASS player read every kind of sample edge: no loop
(with a faded tail), forward and ping-pong loops ending at or before the sample's end, sustain
loops, 8 and 16 bits, mono and stereo. They're for regression checks of the player against its
own earlier renders, not against a reference. Two more have a jump back for the STOPBACK
checks: p-back-order.it jumps from order 1 to order 0, p-back-row.it to the start of order 1.

    python3 -I tools/gen-player-vectors.py OUTDIR
"""

import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/player/vectors'


def u8(v):
    return struct.pack('<B', v & 0xFF)


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def wave(n, peak, seed):
    """a deterministic wave that ends on a loud point, so the tail fade has work to do"""
    out = []
    x = seed
    for i in range(n):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out.append(int((((i * 37) % 64) - 32) * peak / 32) + ((x >> 16) % 7) - 3)
    out[-1] = peak if seed & 1 else -peak
    return out


def sample(points, bits, stereo, flags, loop=(0, 0), sus=(0, 0), c5=8363):
    """points: per channel lists; flags: IT sample flag bits besides 16-bit and stereo"""
    n = len(points[0])
    flg = 1 | flags | (2 if bits == 16 else 0) | (4 if stereo else 0)
    if bits == 16:
        data = b''.join(struct.pack('<h', max(-32768, min(32767, v))) for ch in points for v in ch)
    else:
        data = b''.join(struct.pack('<b', max(-128, min(127, v))) for ch in points for v in ch)
    hdr = dict(flg=flg, length=n, loopbeg=loop[0], loopend=loop[1], susbeg=sus[0], susend=sus[1],
               c5=c5)
    return hdr, data


def sample_header(flg, length, loopbeg, loopend, c5, susbeg, susend, ptr):
    h = b'IMPS' + b'\0' * 12 + b'\0' + u8(64) + u8(flg) + u8(64) + b'\0' * 26 + u8(1) + u8(32)
    h += u32(length) + u32(loopbeg) + u32(loopend) + u32(c5) + u32(susbeg) + u32(susend)
    h += u32(ptr) + b'\0' * 4
    assert len(h) == 80
    return h


def pack_rows(rows, nrows):
    out = b''
    for r in range(nrows):
        for ch, e in rows.get(r, []):
            mask, body = 0, b''
            if 'note' in e:
                mask |= 1
                body += u8(e['note'])
            if 'ins' in e:
                mask |= 2
                body += u8(e['ins'])
            if 'vol' in e:
                mask |= 4
                body += u8(e['vol'])
            if 'fx' in e:
                mask |= 8
                body += u8(e['fx']) + u8(e['param'])
            out += u8((ch + 1) | 0x80) + u8(mask) + body
        out += b'\0'
    return u16(len(out)) + u16(nrows) + b'\0' * 4 + out


def build(smp, rows, nrows=32, flags=0x09, speed=3, tempo=125, orders=bytes([0, 255]), more=()):
    """more: further patterns, each (rows, nrows)"""
    pats = [(rows, nrows)] + list(more)
    pos = 192 + len(orders) + 4 * (len(smp) + len(pats)) + 4
    body = b''
    shdr = []
    for s in smp:
        shdr.append(pos + len(body))
        body += b'\0' * 80
    sptr = []
    for s in smp:
        sptr.append(pos + len(body))
        body += s[1]
    for k, s in enumerate(smp):
        o = shdr[k] - pos
        body = body[:o] + sample_header(ptr=sptr[k], **s[0]) + body[o + 80:]
    poff = []
    for prows, pn in pats:
        poff.append(pos + len(body))
        body += pack_rows(prows, pn)
    h = b'IMPM' + b'player'.ljust(26, b'\0') + bytes([4, 16])
    h += u16(len(orders)) + u16(0) + u16(len(smp)) + u16(len(pats)) + u16(0x0214) + u16(0x0214)
    h += u16(flags) + u16(0)
    h += bytes([128, 48, speed, tempo, 128, 0]) + u16(0) + u32(0) + u32(0)
    h += bytes([32] * 64) + bytes([24] * 64)
    h += orders
    for o in shdr:
        h += u32(o)
    for o in poff:
        h += u32(o)
    return h + b'\0\0\0\0' + body


LOOP, SUS, PP, SPP = 0x10, 0x20, 0x40, 0x80


def kinds(bits, stereo):
    """(name, flags, loop, sus) with a sample length of 600"""
    return [
        ('none', 0, (0, 0), (0, 0)),
        ('fwd-end', LOOP, (100, 600), (0, 0)),
        ('fwd-early', LOOP, (100, 400), (0, 0)),
        ('pp-end', LOOP | PP, (100, 600), (0, 0)),
        ('pp-early', LOOP | PP, (50, 300), (0, 0)),
        ('sus-end', SUS, (0, 0), (200, 600)),
        ('sus-pp-end', SUS | SPP, (0, 0), (200, 600)),
        ('sus-early-loop', LOOP | SUS, (100, 500), (200, 400)),
    ]


def main():
    os.makedirs(OUT, exist_ok=True)
    names = []
    for bits in (8, 16):
        for stereo in (False, True):
            peak = 40 if bits == 8 else 8000
            smp = []
            for k, (name, fl, loop, sus) in enumerate(kinds(bits, stereo)):
                chans = [wave(600, peak, 2 * k + 1)] + ([wave(600, peak // 2, 2 * k + 2)] if stereo else [])
                smp.append(sample(chans, bits, stereo, fl, loop, sus, c5=8363 + 1000 * k))
            # every sample on its own channel, at three pitches, with a note off for the
            # sustain loops and an offset on the second note
            rows = {}
            for k in range(len(smp)):
                rows.setdefault(0, []).append((k, {'note': 60, 'ins': k + 1}))
                rows.setdefault(8, []).append((k, {'note': 72, 'ins': k + 1, 'fx': 15, 'param': 1}))
                rows.setdefault(16, []).append((k, {'note': 55, 'ins': k + 1}))
                rows.setdefault(22, []).append((k, {'note': 255}))
                rows.setdefault(24, []).append((k, {'note': 84, 'ins': k + 1, 'fx': 8, 'param': 0x48}))
            name = 'p%d-%s.it' % (bits, 'stereo' if stereo else 'mono')
            with open(os.path.join(OUT, name), 'wb') as f:
                f.write(build(smp, rows))
            names.append(name)
    # a looped note on order 0; order 1 jumps back on its row 8: Bxx to order 0, or
    # B01 to its own row 0, which only 2.x counts as going back. Order 1 isn't the last
    # one, since 1.x ignores a Bxx there without LOOP.
    smp = [sample([wave(600, 8000, 1)], 16, False, LOOP, (100, 600))]
    start = {0: [(0, {'note': 60, 'ins': 1})]}
    for name, param in (('p-back-order.it', 0), ('p-back-row.it', 1)):
        jump = {8: [(0, {'fx': 2, 'param': param})]}
        with open(os.path.join(OUT, name), 'wb') as f:
            f.write(build(smp, start, nrows=16, orders=bytes([0, 1, 0, 255]), more=[(jump, 16)]))
        names.append(name)
    print('%d files' % len(names))


main()
