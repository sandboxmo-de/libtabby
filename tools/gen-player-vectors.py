# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""Writes small IT modules that make the BASS player read every kind of sample edge: no loop
(with a faded tail), forward and ping-pong loops ending at or before the sample's end, sustain
loops, 8 and 16 bits, mono and stereo. They're for regression checks of the player against its
own earlier renders, not against a reference. Two more have a jump back for the STOPBACK
checks: p-back-order.it jumps from order 1 to order 0, p-back-row.it to the start of order 1.
posloop.it and posloop.xm are the pattern-loop seek scenario of SPEC-player-bass 6.7: one
channel, four orders of 16 rows at speed 6, a looped DC note, and patterns 0 and 1 looping rows
2 to 5 four times (SB0 and SB3, or E60 and E63). p-delay-repeat.it has a delayed note
under a pattern delay, p-filter-note.it a filtered note replaced by one with a Zxx,
p-tremor-note.it tremor across two notes. p-s3m-cut-SPEED.s3m has SC0 with and without a
note, and an S00 after an SA1; p-cut-SPEED.it has the SC0s alone. p-blank.it and p-blank.s3m
play every kind of blank pattern. The other p-s3m-*.s3m have S3M's C, V, X and S effects on a
DC sample, laid out as in libtabby-specs' tools/bass-s3m-cv.py. The p-mtm-*.mtm have the rules
BASS plays MTM files by, one or two in each (SPEC-load-mtm 8.2). The p-mod-*.mod,
p-xm-*.xm (linear slides) and p-xma-*.xm (Amiga slides) are the same songs in those formats, which
share most of the rules, and the p-xm-ins-*.xm and p-xm-gvol.xm have the ones about XM instruments
and XM's global volume (SPEC-player-bass 6.11). The p-mod-a-*.mod, p-mod-d-*.mod and p-*-g-*
files have the samples BASS's loader reads its own way: very short ones, 2-byte loops, data
the end of the file cuts short, and ModPlug ADPCM (SPEC-load-mod 7.1). The p-s3m-add-*.s3m and
p-mtm-add-*.mtm are for edits that add a channel (SPEC-edit 8.2): in -file the channel is off, in
-declared the file has it with the cells that are typed, and in -kept the file has the cells and the
channel off.

    python3 tools/gen-player-vectors.py OUTDIR
"""

import math
import os
import struct
import sys

import mo3_file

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
    """more: further patterns, each (rows, nrows), or None for one with file offset 0"""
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
    for p in pats:
        poff.append(pos + len(body) if p else 0)
        if p:
            body += pack_rows(*p)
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


def xm_pattern(rows, nchan):
    """one packed XM pattern from a list of {channel: (note, ins, vol, fx, param)}"""
    data = b''
    for row in rows:
        for c in range(nchan):
            cell = row.get(c)
            if not cell:
                data += b'\x80'
                continue
            mask, body = 0x80, b''
            for bit, v in enumerate(cell):
                if v:
                    mask |= 1 << bit
                    body += u8(v)
            data += u8(mask) + body
    return u32(9) + u8(0) + u16(len(rows)) + u16(len(data)) + data


def xm_song(pats, orders, nchan, points):
    """an XM with one instrument holding the looped 16-bit sample points, speed 6"""
    prev, sd = 0, b''
    for v in points:
        sd += struct.pack('<h', v - prev)
        prev = v
    n = len(points)
    sh = u32(2 * n) + u32(0) + u32(2 * n) + u8(64) + u8(0) + u8(1 | 16) + u8(128) + u8(0) + u8(0)
    sh += b'\0' * 22
    ih = u32(263) + b'\0' * 22 + u8(0) + u16(1) + u32(40) + bytes(96) + bytes(96)
    ih += bytes(10) + bytes(4) + u16(0) + bytes(6) + bytes(2)
    ih = ih.ljust(263, b'\0')
    h = b'Extended Module: ' + b'player'.ljust(20, b'\0') + u8(0x1A) + b'player'.ljust(20, b'\0')
    h += u16(0x0104) + u32(276) + u16(len(orders)) + u16(0) + u16(nchan) + u16(len(pats))
    h += u16(1) + u16(1) + u16(6) + u16(125)
    h += bytes(orders).ljust(256, b'\0')
    return h + b''.join(pats) + ih + sh + sd


def posloop_xm(points):
    """posloop.xm: two channels, four orders playing patterns 0 to 3"""
    def pat(note, loop):
        rows = [{} for _ in range(16)]
        if note:
            rows[0][0] = (49, 1, 0x50, 0, 0)
        if loop:
            rows[2][0] = (0, 0, 0, 0x0E, 0x60)
            rows[5][0] = (0, 0, 0, 0x0E, 0x63)
        return xm_pattern(rows, 2)
    pats = [pat(True, True), pat(False, True), pat(False, False), pat(False, False)]
    return xm_song(pats, [0, 1, 2, 3], 2, points)


def gslide_xm(points):
    """p-gslide-delay.xm: a held note, then a row with EE2 and H02, then a row with H02"""
    rows = [{0: (49, 1, 0x30, 0, 0)},
            {1: (0, 0, 0, 0x0E, 0xE2), 2: (0, 0, 0, 0x11, 0x02)},
            {2: (0, 0, 0, 0x11, 0x02)},
            {}]
    return xm_song([xm_pattern(rows, 3)], [0], 3, points)


def s3m_song(patterns, points, nchan, speed=6, orders=None):
    """an S3M with one looped 16-bit sample at 44100 Hz; patterns are lists of
    {row: [(channel, note or None, volume or None, effect letter or None, param)]}, or None for
    one with parapointer 0"""
    n, npat = len(points), len(patterns)
    orders = bytes(orders if orders is not None else range(npat))
    orders += b'\xff' * (len(orders) % 2)
    body = bytearray(b'player'.ljust(28, b'\0') + b'\x1a\x10\0\0')
    body += u16(len(orders)) + u16(1) + u16(npat) + u16(0) + u16(0x1320) + u16(2) + b'SCRM'
    body += bytes([64, speed, 125, 0xB0, 0, 0]) + bytes(10)
    body += bytes([0, 9][:nchan]).ljust(32, b'\xff')
    body += orders
    table = len(body)
    body += bytes(2 + 2 * npat)

    def place(blob):
        body.extend(bytes(-len(body) % 16))
        at = len(body) // 16
        body.extend(blob)
        return at

    data = place(b''.join(u16(v + 32768) for v in points))
    h = u8(1) + bytes(12) + u8(data >> 16) + u16(data) + u32(n) + u32(0) + u32(n) + u8(64)
    h += u8(0) + u8(0) + u8(1 | 4) + u32(44100) + bytes(12) + bytes(28) + b'SCRS'
    paras = [place(h)]
    for rows in patterns:
        if rows is None:
            paras.append(0)
            continue
        d = b''
        for r in range(64):
            for c, note, vol, fx, param in rows.get(r, ()):
                d += u8(c | (0x20 if note is not None else 0) | (0x40 if vol is not None else 0)
                        | (0x80 if fx else 0))
                d += u8(note) + u8(1) if note is not None else b''
                d += u8(vol) if vol is not None else b''
                d += u8(ord(fx) - 64) + u8(param) if fx else b''
            d += b'\0'
        paras.append(place(u16(len(d) + 2) + d))
    body[table:table + 2 * len(paras)] = b''.join(u16(x) for x in paras)
    return bytes(body)


def s3m_effects():
    """(name, module) of the S3M effect modules"""
    dc = [8192] * 1000
    note = (0, 0x40, None, None, 0)
    # order k has Cxx on every row, so order k + 1 starts where the Cxx says
    brk = [{r: [(1, None, None, 'C', p)] for r in range(64)}
           for p in (0x00, 0x09, 0x10, 0x15, 0x30, 0x63, 0x1A, 0x40, 0x64, 0x99)] + [{63: [(0, None, 64, None, 0)]}]
    brk[0][0] = brk[0][0] + [note]
    vol = {2 * k: [(1, None, None, 'V', p)] for k, p in enumerate(
        (0x40, 0x00, 0x08, 0x10, 0x18, 0x20, 0x21, 0x28, 0x30, 0x38, 0x3F, 0x40, 0x41, 0x50, 0x7F, 0x20))}
    vol[0] = [note] + vol[0]
    pan = {2 * k: [(0, None, None, 'X', p)] for k, p in enumerate(
        (0x00, 0x10, 0x20, 0x40, 0x60, 0x7F, 0x80, 0x81, 0xA4, 0xFF))}
    pan[0] = [(0, 0x40, None, 'X', 0)]
    special = {2 * k: [(0, 0x40 if v is not None else None, v, 'S' if p else None, p)] for k, (v, p) in enumerate(
        ((64, 0), (32, 0xD0), (64, 0xC0), (64, 0), (None, 0xA0), (None, 0xA1), (None, 0xA5), (None, 0xAC),
         (None, 0x80), (None, 0x8F), (32, 0), (70, 0), (64, 0xC1), (64, 0)))}
    # SC0 on a row of its own, a note with SC0, and what S00 repeats after S8F, X00 and SA1
    cut = {0: [note], 2: [(0, None, None, 'S', 0xC0)], 4: [(0, 0x40, None, 'S', 0xC0)],
           8: [(0, 0x40, None, 'S', 0x8F)], 9: [(0, None, None, 'X', 0)], 10: [(0, None, None, 'S', 0xA1)],
           11: [(0, None, None, 'S', 0)]}
    return [('p-s3m-cut-%d.s3m' % sp, s3m_song([cut], dc, 1, sp)) for sp in (1, 3)] + [
            ('p-s3m-break.s3m', s3m_song(brk, dc, 2)), ('p-s3m-volume.s3m', s3m_song([vol], dc, 2)),
            ('p-s3m-pan.s3m', s3m_song([pan], dc, 1)), ('p-s3m-special.s3m', s3m_song([special], dc, 1))]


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


def mtm_samples():
    """(points, looped, finetune byte, volume), as mtm_song() describes them"""
    shot = [128 + int(100 * (1 - i / 3000) * (1 if (i // 16) & 1 else -1)) for i in range(3000)]
    loop = [128 + (i * 5) % 160 - 80 for i in range(64)]
    smps = [(shot, 0, 0, 64), (loop, 1, 0, 64), ([], 0, 0, 50), (loop, 1, 0, 80), (shot, 0, 7, 64), (loop, 1, 8, 20)]
    smps += [(loop, 1, f, 48) for f in range(16)]
    return smps


def mtm_song(channels, orders=(0,), last_order=None, tracks=None, smps=None, pans=(4, 11, 8, 0)):
    """channels: a list of {row: (pitch, instrument, effect, parameter)} for pattern 0, or tracks: a
    list of such lists, one for each pattern. The samples, unless smps has others: 1 a short one-shot, 2 looped, 3 empty, 4 looped
    at volume 80, 5 the one-shot at finetune 7, 6 looped at finetune -8 and volume 20, and 7 to
    22 looped with each finetune nibble"""
    pats = tracks or [channels]
    nchan = max(len(p) for p in pats)
    smps = smps or mtm_samples()
    data = b''
    for p in pats:
        for c in range(nchan):
            t = bytearray(192)
            for row, (pitch, ins, fx, param) in (p[c] if c < len(p) else {}).items():
                t[3 * row:3 * row + 3] = bytes([(pitch << 2) | (ins >> 4), ((ins & 15) << 4) | fx, param])
            data += bytes(t)
    for k in range(len(pats)):
        data += b''.join(u16(k * nchan + c + 1 if c < nchan else 0) for c in range(32))
    h = b'MTM\x10' + b'player'.ljust(20, b'\0') + u16(len(pats) * nchan) + u8(len(pats) - 1)
    h += u8(len(orders) - 1 if last_order is None else last_order) + u16(0) + u8(len(smps)) + u8(0) + u8(64) + u8(nchan)
    h += bytes(pans) * 8
    for pts, looped, fine, vol in smps:
        h += b'smp'.ljust(22, b'\0') + u32(len(pts)) + u32(8 if looped else 0) + u32(len(pts) if looped else 0)
        h += u8(fine) + u8(vol) + u8(0)
    return h + bytes(orders).ljust(128, b'\0') + data + b''.join(bytes(s[0]) for s in smps)


def mtm_in_mo3(channels):
    """The song of mtm_song(channels) as an MO3 made from it, with what BASS takes from the MTM
    (SPEC-load-mtm 8.1). An instrument has the sample of its number. BASS 1.8 loads versions up to 3,
    and flag 0x20000 is in every real MO3."""
    tracks = []
    for cells in channels:
        t = b''
        for row in range(64):
            pitch, ins, fx, param = cells.get(row, (0, 0, 0, 0))
            cmds = [(1, pitch + 23)] if pitch else []
            cmds += [(2, ins - 1)] if ins else []
            cmds += [(fx + 3, param)] if fx or param else []
            t += mo3_file.entry(1, cmds)
        tracks.append(t)
    smps = mtm_samples()
    pans = [17 * p for p in (4, 11, 8, 0)] * 16
    hdr = mo3_file.header(channels=len(channels), tracks=len(tracks), ninst=len(smps), nsmp=len(smps), flags=mo3_file.F_NOTXM | 0x20000,
                          gvol=64, chpan=pans)
    ins = [(b'', b'', mo3_file.ins_record(pairs=[(n, i) for n in range(120)])) for i in range(len(smps))]
    recs = [(b'', b'', mo3_file.smp_record(word=(((f ^ 8) & 15) + 8) * 16, vol=min(vol, 64), length=len(pts),
                                         loop=(8, len(pts)) if looped else (0, 0), flags=0x10 if looped else 0), None)
            for pts, looped, f, vol in smps]
    m = mo3_file.music(hdr=hdr, table=list(range(len(tracks))), tracks=tracks, instruments=ins, samples=recs)
    return mo3_file.container(m, version=3, samples=b''.join(bytes(p ^ 128 for p in s[0]) for s in smps))


def mod_file(channels, samples, body):
    """An M.K. MOD of one pattern on four channels, from samples as (length, loop start, loop length, finetune,
    volume), the first three in words, and the bytes of all their data"""
    data = bytearray(1024)
    for c, cells in enumerate(channels):
        for row, (pitch, ins, fx, param) in cells.items():
            period = round(1712 / 2 ** ((pitch - 1) / 12)) if pitch else 0
            at = 4 * (4 * row + c)
            data[at:at + 4] = bytes([(ins & 0xF0) | period >> 8, period & 0xFF, ((ins & 15) << 4) | fx, param])
    h = b'player'.ljust(20, b'\0')
    for length, start, loop, fine, vol in samples + [(0, 0, 1, 0, 0)] * (31 - len(samples)):
        h += b'\0' * 22 + struct.pack('>H', length) + u8(fine) + u8(vol) + struct.pack('>HH', start, loop)
    return h + u8(1) + u8(127) + bytes(128) + b'M.K.' + bytes(data) + body


def mod_song(channels):
    """The song of mtm_song(channels) as a MOD"""
    smps = [(len(pts) // 2, 4 if looped else 0, (len(pts) - 8) // 2 if looped else 1, fine, min(vol, 64))
            for pts, looped, fine, vol in mtm_samples()]
    return mod_file(channels, smps, b''.join(bytes(p ^ 128 for p in s[0]) for s in mtm_samples()))


def xm_instrument(pts, loop=None, fine=0, vol=64, pan=128, volenv=None, panenv=None, vib=(0, 0, 0, 0), fade=0, bits=8, right=()):
    """One XM instrument with one sample, in stereo if it has points for the right channel. An envelope is (points, sustain or None, loop or None)."""
    def env(e):
        return b''.join(u16(x) + u16(y) for x, y in e[0]).ljust(48, b'\0') if e else bytes(48)

    def nums(e):
        return bytes([e[1] or 0]) + bytes(e[2] or (0, 0)) if e else bytes(3)

    def kind(e):
        return u8(1 | (2 if e[1] is not None else 0) | (4 if e[2] else 0)) if e else u8(0)
    ih = u32(263) + b'\0' * 22 + u8(0) + u16(1) + u32(40) + bytes(96) + env(volenv) + env(panenv)
    ih += u8(len(volenv[0]) if volenv else 0) + u8(len(panenv[0]) if panenv else 0) + nums(volenv) + nums(panenv)
    ih += kind(volenv) + kind(panenv) + bytes(vib) + u16(fade)
    sh = u32((len(pts) + len(right)) * bits // 8) + (u32(loop[0]) + u32(loop[1] - loop[0]) if loop else u32(0) + u32(0))
    sh += u8(vol) + struct.pack('<b', fine) + u8((1 if loop else 0) | (bits & 16) | (32 if right else 0)) + u8(pan) + u8(0) + u8(0) + b'\0' * 22
    sd = b''
    for channel in (pts, right):
        prev = 0
        for v in channel:
            sd += u16(v - prev) if bits == 16 else u8(v - prev)
            prev = v
    return ih.ljust(263, b'\0') + sh + sd


def xm_module(channels, instruments, linear=True, nrows=32):
    """channels: a list of {row: (note, instrument, volume column, effect, parameter)}, notes from 1"""
    rows = [{c: ch[k] for c, ch in enumerate(channels) if k in ch} for k in range(nrows)]
    nchan = (len(channels) + 1) & ~1
    h = b'Extended Module: ' + b'player'.ljust(20, b'\0') + u8(0x1A) + b'player'.ljust(20, b'\0')
    h += u16(0x0104) + u32(276) + u16(1) + u16(0) + u16(nchan) + u16(1)
    h += u16(len(instruments)) + u16(1 if linear else 0) + u16(6) + u16(125)
    return h + bytes(256) + xm_pattern(rows, nchan) + b''.join(instruments)


def xm_of_mtm(channels, linear):
    """The song of mtm_song(channels) as an XM, each sample with a pan of its own"""
    ins = [xm_instrument([p - 128 for p in pts], (8, len(pts)) if looped else None, ((f ^ 8) - 8) * 16, min(vol, 64),
                         (32 + 40 * i) & 255) for i, (pts, looped, f, vol) in enumerate(mtm_samples())]
    return xm_module([{row: (pitch + 24 if pitch else 0, i, 0, fx, p) for row, (pitch, i, fx, p) in ch.items()}
                      for ch in channels], ins, linear)


def xm_only():
    """(name, file) for the rules of XM's instruments and its global volume"""
    end = {31: (0, 0, 0, 13, 0)}
    flat = [100] * 64
    saw = [(i * 5) % 160 - 80 for i in range(64)]
    ramp = [(0, 64), (6, 40), (14, 60), (24, 8), (60, 50), (90, 4)]
    pans = [(0, 32), (4, 60), (12, 10), (26, 50), (70, 0)]
    OFF = 97
    # numbers and notes on their own, before and after a key off, slides, E9x and EDx. Instrument 1 is
    # the one a case is about, and 2 has other envelopes, 3 none.
    notes = {0: (49, 1, 0, 0, 0), 3: (52, 0, 0, 0, 0), 5: (OFF, 0, 0, 0, 0), 7: (49, 0, 0, 0, 0), 9: (0, 1, 0, 0, 0),
             11: (0, 2, 0, 0, 0), 13: (54, 0, 0, 0, 0), 15: (0, 3, 0, 0, 0), 17: (56, 0, 0, 0, 0), 19: (47, 1, 0, 3, 9),
             21: (49, 1, 0, 0, 0), 23: (0, 0, 0, 14, 0x93), 25: (OFF, 1, 0, 0, 0), 27: (0, 0, 0, 14, 0xD2), 29: (0, 0, 0, 14, 0x90)}
    early = {0: (49, 1, 0, 0, 0), 1: (OFF, 0, 0, 0, 0), 3: (49, 1, 0, 0, 0), 9: (OFF, 0, 0, 0, 0), 14: (0, 1, 0, 0, 0),
             20: (OFF, 0, 0, 0, 0), 22: (51, 1, 0, 0, 0), **end}
    out = []
    for name, vol, pan, vib, pts in (
            ('sustain', (ramp, 2, None), (pans, 2, None), (0, 0, 0, 0), flat),
            ('loop', (ramp, 2, (1, 3)), (pans, 1, (1, 3)), (0, 0, 0, 0), flat),
            ('loop-at-sustain', (ramp, 3, (1, 3)), (pans, 2, (0, 2)), (0, 0, 0, 0), flat),
            ('autovibrato', None, None, (0, 40, 12, 9), saw)):
        ins = [xm_instrument(pts, (0, 64), 0, 64, 128, vol, pan, vib, 300),
               xm_instrument(pts, (0, 64), 0, 44, 60, (pans, 3, None), (ramp, None, (0, 2)), (2, 10, 15, 17) if vib[2] else vib, 900),
               xm_instrument(pts, (0, 64), 0, 30, 200)]
        out.append(('p-xm-ins-%s.xm' % name, xm_module([{**notes, **end}, early], ins)))
    # a fadeout: a key off, then an EDx or E9x that plays the note again, with the fade far along and
    # run out, without a volume envelope and with one; and key offs with a number
    ins = [xm_instrument(flat, (0, 64), 0, 64, 0, None, None, (0, 0, 0, 0), 1500),
           xm_instrument(flat, (0, 64), 0, 64, 255, ([(0, 64), (20, 40), (90, 40)], 1, None), None, (0, 0, 0, 0), 1500)]
    again = [(0, 0, 0, 14, 0xD2), (0, 0, 0, 14, 0x92), (OFF, 9, 0, 0, 0), (49, 0, 0, 0, 0), (0, 0, 0, 14, 0x90), (OFF, 9, 0, 0, 0),
             (OFF, 9, 0, 0, 0), (0, 0, 0, 14, 0xD0), (0, 9, 0, 0, 0)]
    chans = [{0: (49, k, 0, 0, 0), 2: (OFF, k, 0, 0, 0), **{4 + 3 * i: (n, k if j else 0, v, e, p) for i, (n, j, v, e, p) in enumerate(again)}}
             for k in (1, 2)]
    out.append(('p-xm-ins-fade.xm', xm_module([chans[0], {**chans[1], **end}], ins)))
    # a delayed note without a number, and a delayed key off, after a key off: with a volume envelope,
    # without one, and with an instrument without one named before
    ins = [xm_instrument(flat, (0, 64), 0, 64, 128, ([(0, 64), (8, 30), (90, 10)], 1, None), (pans, 2, None), (0, 0, 0, 0), 900),
           xm_instrument(flat, (0, 64), 0, 64, 200, None, (ramp, 2, None), (0, 0, 0, 0), 900)]
    late = [{0: (49, k, 0, 0, 0), 3: (OFF, k, 0, 0, 0), 5: (51, 0, 0, 14, 0xD2), 8: (OFF, 0, 0, 14, 0xD3), 11: (49, k, 0, 0, 0), 12: (0, 0, 0, 7, 0x4C),
             13: (OFF, 0, 0, 14, 0xD1), 14: (0, 0, 0, 7, 0x4C), 16: (OFF, k, 0, 14, 0xD2), 19: (0, 3 - k, 0, 0, 0), 20: (52, 0, 0, 14, 0xD1), 23: (55, 0, 0xF1, 14, 0xD2),
             26: (OFF, 0, 0, 14, 0xD0), 28: (49, 0, 0, 14, 0xD1)} for k in (1, 2)]
    out.append(('p-xm-ins-delay.xm', xm_module([late[0], {**late[1], **end}], ins)))
    # key offs under a held tremolo or tremor volume, with a number and without
    held = [{} for _ in range(2)]
    for k in (1, 2):
        for i, (fx, p, num) in enumerate([(7, 0x3C, 0), (7, 0x3C, k), (29, 0x02, 0), (29, 0x02, k), (29, 0x31, k)]):
            held[k - 1].update({6 * i: (49, k, 0x30, 0, 0), 6 * i + 1: (0, 0, 0, fx, p), 6 * i + 2: (OFF, num, 0, 0, 0), 6 * i + 4: (0, 0, 0, fx, p)})
    out.append(('p-xm-keyoff-held.xm', xm_module([held[0], {**held[1], **end}], ins)))
    # tremor: a parameter that changes between two switches, the silence over empty rows and a note
    # without a number, what ends it, a number that starts the count again, and a held tremolo
    ins = [xm_instrument(flat, (0, 64), 0, 48, 128)]
    trem = {0: (49, 1, 0, 0, 0), 1: (0, 0, 0, 29, 0x90), 2: (0, 0, 0, 29, 0x11), 3: (0, 0, 0, 29, 0), 4: (0, 0, 0, 29, 0x14), 5: (0, 0, 0, 0, 0),
            6: (52, 0, 0, 0, 0), 7: (0, 0, 0x30, 0, 0), 8: (0, 0, 0, 29, 0x05), 9: (0, 0, 0, 10, 2), 10: (0, 0, 0, 29, 0x23), 11: (0, 1, 0, 29, 0x32),
            12: (0, 0, 0, 7, 0x4C), 13: (0, 0, 0, 0, 0), 14: (0, 0, 0, 29, 0x23), 15: (0, 0, 0, 7, 0x4C), 16: (0, 0, 0, 29, 0x20)}
    out.append(('p-xm-tremor.xm', xm_module([{**trem, **end}], ins)))
    # held notes beside a Gxx and Hxy on channel 2: left alone, with what makes a channel take the
    # new volume, and with what doesn't
    ins = [xm_instrument(flat, (0, 64), 0, 48, 0), xm_instrument(flat, (0, 64), 0, 48, 255, ([(0, 64), (900, 10)], None, None))]
    held = {0: (49, 1, 0, 0, 0)}
    act = [(0, 0, 0, 0, 0), (0, 1, 0, 0, 0), (0, 0, 0x30, 0, 0), (0, 0, 0, 10, 1), (0, 0, 0, 7, 0x24), (0, 0, 0x61, 0, 0), (49, 0, 0, 0, 0),
           (0, 0, 0, 8, 0x40), (0, 0, 0, 1, 2), (0, 0, 0, 14, 0x92), (0, 0, 0, 14, 0xC3), (0, 1, 0, 29, 0x11)]
    glob = {2 * i: (0, 0, 0, 16, 64 - 5 * i) for i in range(1, 12)}
    glob.update({24: (0, 0, 0, 17, 2), 25: (0, 0, 0, 17, 0), 27: (0, 0, 0, 17, 0x30)})
    chans = [{**held, **{2 * i + 3: a for i, a in enumerate(act)}}, {0: (49, 2, 0, 0, 0)}, {**held, **glob}, held,
             {**held, 5: (0, 0, 0, 16, 40), 24: (0, 0, 0, 14, 0xE2), **end}]
    out.append(('p-xm-gvol.xm', xm_module(chans, ins)))
    return out


def cells_at(*cells):
    return dict(cells)


def mtm_rules():
    """(name, file) for each MTM rule, and the same song as an XM and a MOD. Every pattern ends with a
    D00 to keep it short."""
    end = {31: (0, 0, 13, 0)}
    out = []

    def add(name, *channels):
        song = [c if i else {**end, **c} for i, c in enumerate(channels)]
        out.append(('p-mtm-%s.mtm' % name, mtm_song(song)))
        # an MO3 made from an MTM plays the same
        if name in ('tune', 'instrument-alone', 'slide', 'offset', 'tremolo', 'delay'):
            out.append(('p-mtm-%s.mo3' % name, mtm_in_mo3(song)))
        # no file of these has a volume over 64, or a tuning at the table's end
        if name != 'volume':
            out.append(('p-mod-%s.mod' % name, mod_song(song)))
            out.append(('p-xm-%s.xm' % name, xm_of_mtm(song, True)))
        if name in ('tune', 'slide', 'arpeggio', 'finetune', 'glissando', 'glissando-back', 'glissando-arrive', 'slide-direction'):
            out.append(('p-xma-%s.xm' % name, xm_of_mtm(song, False)))
    # 1: every finetune, at pitches in each octave
    add('tune', cells_at(*[(i, (1 + 4 * i, 7 + i, 0, 0)) for i in range(16)]), cells_at(*[(i, (63 - 4 * i, 22 - i, 0, 0)) for i in range(16)]))
    # 2: an F00 in the middle, and on the first row
    add('f00', cells_at((0, (24, 2, 0, 0)), (6, (0, 0, 15, 0)), (7, (30, 2, 0, 0))))
    add('f00-first', cells_at((0, (24, 2, 15, 0)), (4, (30, 2, 0, 0))))
    # 3 and 4: notes and instrument numbers on their own, before and after a note start that finds nothing
    add('no-instrument', cells_at((0, (24, 0, 12, 40)), (2, (0, 2, 0, 0)), (4, (24, 0, 0, 0)), (6, (24, 2, 0, 0)), (8, (28, 0, 0, 0)),
                               (10, (24, 3, 0, 0)), (12, (26, 0, 0, 0)), (14, (26, 2, 0, 0)), (16, (26, 40, 0, 0)), (18, (0, 2, 0, 0)),
                               (20, (31, 0, 0, 0)), (22, (31, 2, 0, 0))))
    add('instrument-alone', cells_at((0, (24, 2, 12, 20)), (3, (0, 6, 0, 0)), (6, (29, 0, 0, 0)), (9, (0, 2, 12, 10)), (12, (0, 1, 0, 0)),
                                  (15, (24, 0, 0, 0)), (18, (0, 3, 0, 0)), (21, (24, 0, 0, 0))))
    # 5: slides to a note, on a sample that ended, with another instrument, and on a fresh channel
    add('slide', cells_at((0, (24, 1, 0, 0)), (12, (36, 1, 3, 8)), (15, (36, 1, 0, 0)), (17, (24, 5, 3, 16)), (22, (30, 0, 5, 2))),
        cells_at((0, (24, 2, 3, 8)), (4, (31, 6, 3, 8)), (10, (0, 0, 3, 0)), (14, (20, 0, 0, 0)), (18, (26, 0, 3, 4))))
    # 6: sample offsets with a note, past the end, and alone
    add('offset', cells_at((0, (24, 1, 9, 4)), (4, (24, 1, 9, 12)), (6, (26, 0, 0, 0)), (8, (24, 1, 0, 0)), (9, (0, 0, 9, 8)), (11, (0, 1, 9, 2)),
                        (14, (24, 1, 0, 0)), (15, (0, 0, 9, 40))),
        cells_at((0, (24, 2, 9, 1)), (3, (24, 2, 0, 0)), (5, (0, 0, 9, 3)), (8, (24, 0, 9, 1)), (10, (30, 0, 0, 0)), (12, (30, 2, 0, 0))))
    # 7: vibrato's offset kept over rows without it, and dropped by an instrument number
    add('vibrato', cells_at((0, (24, 2, 4, 0x48)), (1, (0, 0, 4, 0)), (2, (0, 0, 0, 0)), (4, (0, 0, 4, 0)), (6, (28, 0, 4, 0)), (8, (28, 2, 4, 0)),
                         (10, (0, 2, 4, 0)), (12, (0, 0, 6, 1)), (16, (20, 0, 0, 0)), (18, (0, 0, 6, 0x10))))
    # 8: tremolo's volume kept until something sets one
    cells = [(0, (24, 2, 12, 32))]
    for i, c in enumerate([(0, 0, 0, 0), (24, 0, 0, 0), (0, 0, 1, 2), (0, 0, 8, 0x80), (0, 0, 10, 1), (0, 0, 14, 0xA1), (0, 0, 14, 0xB1),
                           (0, 0, 14, 0xC2), (0, 2, 0, 0)]):
        cells += [(1 + 3 * i, (0, 0, 7, 0x6C)), (2 + 3 * i, c)]
    add('tremolo', cells_at(*cells))
    # 9: arpeggio by an octave, and by less
    add('arpeggio', cells_at(*[(i, (12 + 3 * i, 2, 0, (0xC0, 0x0C, 0xCC, 0x37)[i % 4])) for i in range(16)]))
    # 10: a sample volume of 80, and what brings it to 64
    add('volume', cells_at(*[(2 * i + k, ((24, 4, 0, 0), (0, 0, fx, p))[k]) for i, (fx, p) in enumerate(
        [(0, 0), (12, 64), (10, 0x10), (10, 1), (14, 0xB1), (14, 0xA1), (7, 0x22)]) for k in (0, 1)]))
    # 11: E8x
    add('pan', cells_at((0, (24, 2, 14, 0x80)), (4, (0, 0, 14, 0x8F)), (8, (0, 0, 8, 0x40)), (12, (0, 0, 14, 0x83))))
    # 5: no target left by a note start, before and after a 3xx with a note
    add('no-target', cells_at((0, (24, 2, 0, 0)), (1, (0, 0, 1, 8)), (3, (0, 0, 3, 4)), (5, (28, 0, 3, 4)), (8, (0, 0, 2, 9)), (10, (0, 0, 3, 6)),
                           (13, (30, 2, 0, 0)), (14, (0, 0, 2, 8)), (15, (0, 0, 3, 8)), (17, (0, 0, 5, 1))))
    # 6: a note past the end with no instrument, on a looped sample and on a short one, and the next note
    add('offset-past', cells_at((0, (24, 1, 0, 0)), (2, (28, 0, 9, 12)), (4, (26, 0, 0, 0)), (6, (0, 2, 0, 0)), (8, (26, 0, 9, 1)), (10, (30, 0, 0, 0))),
        cells_at((0, (24, 2, 8, 0x30)), (2, (28, 0, 9, 1)), (4, (26, 0, 0, 0)), (6, (26, 2, 9, 1)), (8, (26, 0, 0, 0)), (10, (26, 2, 0, 0))))
    # 7 and 8: a waveform with bit 2 set keeps the positions and the offset over an instrument number
    add('wave', cells_at((0, (24, 2, 14, 0x44)), *[(i, (24 + i // 3 if i % 3 == 0 else 0, 2 if i % 3 == 0 or i == 7 else 0, 4, 0x35)) for i in range(1, 12)],
                      (12, (0, 0, 14, 0x41)), (13, (0, 0, 4, 0)), (14, (28, 2, 4, 0)), (15, (0, 0, 4, 0))),
        cells_at((0, (24, 2, 14, 0x75)), *[(i, (24 if i % 3 == 0 else 0, 2 if i % 3 == 0 or i == 7 else 0, 7, 0x3A)) for i in range(1, 12)],
                 (12, (0, 0, 14, 0x72)), (13, (0, 0, 7, 0)), (14, (28, 2, 7, 0)), (15, (0, 0, 7, 0))))
    # 13: every E5x with a note, one without, slides after one, and one with nothing left of it
    add('finetune', cells_at(*[(i, (24 + i, 2, 14, 0x50 | i)) for i in range(16)], (17, (0, 0, 14, 0x57)), (18, (30, 0, 3, 12)), (22, (24, 0, 0, 0)),
                          (24, (24, 0, 14, 0x58)), (26, (28, 6, 3, 9))))
    # 14: EDx without a note: before any, after one, after a slide's, with an instrument number, and on tick 0
    add('delay', cells_at((0, (0, 0, 14, 0xD2)), (1, (0, 2, 14, 0xD1)), (3, (24, 2, 0, 0)), (5, (0, 0, 14, 0xD3)), (6, (31, 0, 3, 2)), (8, (0, 0, 14, 0xD0)),
                       (10, (0, 6, 14, 0xD4)), (12, (0, 3, 14, 0xD1)), (14, (0, 0, 14, 0xD1)), (16, (0, 2, 14, 0xD0)), (18, (0, 0, 14, 0xD6)),
                       (20, (28, 5, 14, 0xD5)), (22, (0, 0, 14, 0xDF))))
    # 15: cuts, which take the whole tick when the player ramps
    add('cut', cells_at(*[(2 * i + k, ((24, 2, 0, 0), (0, 0, 14, 0xC0 | x))[k]) for i, x in enumerate((0, 1, 3, 5, 6)) for k in (0, 1)], (12, (24, 2, 14, 0xC2)),
                     (14, (0, 2, 0, 0)), (15, (0, 2, 14, 0xC0))))
    # 16: glissando, what moves the pitch between its slides, and an E30
    add('glissando', cells_at((0, (24, 2, 0, 0)), (1, (0, 0, 14, 0x31)), (2, (36, 0, 3, 7)), *[(i, (0, 0, 3, 0)) for i in range(3, 6)], (6, (0, 0, 1, 3)), (7, (0, 0, 3, 0)),
                           (8, (0, 0, 0, 0x37)), (9, (0, 0, 5, 1)), (10, (0, 0, 14, 0x30)), (11, (20, 0, 3, 5)), (12, (0, 0, 14, 0x3F)), (13, (0, 0, 3, 0)),
                           (14, (0, 0, 4, 0x44)), (15, (0, 0, 3, 0)), (16, (25, 6, 0, 0)), (17, (30, 0, 3, 2)), (18, (0, 0, 3, 0))))
    # 16: a plain slide between the note start and a slide with glissando, which goes back to where the
    # note started; and a glissando that starts at the target
    add('glissando-back', cells_at((0, (24, 2, 0, 0)), (1, (0, 0, 14, 0x30)), (2, (36, 0, 3, 5)), (3, (0, 0, 3, 0)), (4, (0, 0, 14, 0x31)), (5, (0, 0, 3, 3)),
                                (6, (0, 0, 3, 0)), (8, (0, 0, 1, 4)), (9, (0, 0, 3, 0)), (11, (24, 2, 0, 0)), (12, (24, 0, 3, 2)), (13, (0, 0, 2, 4)), (14, (0, 0, 3, 1))))
    # 16: a plain slide that arrives, which the next slide with glissando starts from
    add('glissando-arrive', cells_at((0, (24, 2, 14, 0x31)), (1, (31, 0, 3, 6)), (2, (0, 0, 14, 0x30)), (3, (36, 0, 3, 0xF0)), (4, (0, 0, 14, 0x31)),
                                  (5, (27, 0, 3, 4)), (6, (0, 0, 3, 0)), (7, (0, 0, 3, 0))))
    # SPEC-player-bass 6.11, v: a slide row after a 1xx or 2xx went past the target, from both sides, after a slide down
    # that arrived, and with a target at the pitch the channel has
    add('slide-direction', cells_at((0, (24, 2, 0, 0)), (1, (28, 0, 3, 1)), (2, (0, 0, 1, 0x20)), (3, (0, 0, 3, 1)), (4, (0, 0, 2, 8)), (5, (0, 0, 3, 1)), (7, (0, 0, 1, 8)),
                                 (8, (0, 0, 3, 1)), (10, (24, 2, 0, 0)), (11, (20, 0, 3, 1)), (12, (0, 0, 2, 0x30)), (13, (0, 0, 3, 1)), (14, (0, 0, 1, 8)), (15, (0, 0, 3, 1)),
                                 (17, (24, 2, 0, 0)), (18, (24, 0, 3, 2)), (19, (0, 0, 2, 4)), (20, (0, 0, 3, 0)), (22, (28, 0, 3, 4)), (23, (26, 2, 0, 0)), (24, (0, 0, 3, 0))))
    # SPEC-player-bass 6.11, w: delayed cells that start the tremolo again, with a note, without one, and with E7x's bit 2 set
    wob = (0, 0, 7, 0x3C)
    add('delay-tremolo', cells_at((0, (24, 2, 12, 40)), (1, wob), (2, (26, 0, 14, 0xD2)), (3, wob), (4, (0, 0, 14, 0xD3)), (5, wob), (6, (27, 0, 14, 0xD0)), (7, wob),
                               (8, (0, 2, 14, 0xD1)), (9, wob), (10, (0, 0, 14, 0x74)), (11, wob), (12, (24, 0, 14, 0xD1)), (13, wob)))
    # 18: rows an EEx on the last channel repeats
    fx = [(3, 6), (4, 0x48), (5, 0x02), (6, 0x01), (7, 0x4A), (1, 2), (14, 0x92), (14, 0xD2), (14, 0xD0), (14, 0x90)]
    add('repeat', cells_at(*[(2 * i + k, ((24, 2, 12, 40), (31 if e == 3 else 0, 0, e, p))[k]) for i, (e, p) in enumerate(fx) for k in (0, 1)]),
        cells_at((0, (28, 2, 0, 0)), (3, (0, 6, 14, 0xD3)), (7, (33, 1, 14, 0xD1)), (13, (0, 2, 14, 0xD0))),
        cells_at(*[(2 * i + 1, (0, 0, 14, 0xE2)) for i in range(len(fx))]))
    # 12, and the orders of 8.1: nothing to play, 255 in the list, a jump back
    note = [{0: (24, 2, 0, 0), 15: (0, 0, 13, 0)}]
    high = [{0: (36, 2, 0, 0), 15: (0, 0, 13, 0)}]
    out.append(('p-mtm-no-order.mtm', mtm_song(note, orders=(9, 255))))
    out.append(('p-mtm-order-255.mtm', mtm_song(None, orders=(0, 255, 1, 7, 0), tracks=[note, high])))
    out.append(('p-mtm-last-order-255.mtm', mtm_song(None, orders=(1,), last_order=255, tracks=[note, high])))
    back = [{0: (36, 2, 0, 0), 7: (0, 0, 11, 0)}]
    out.append(('p-mtm-back.mtm', mtm_song(None, orders=(0, 1), tracks=[note, back])))
    return out


def mod_loader_rules():
    """(name, file) for each of BASS's rules for a MOD's samples (SPEC-load-mod 7.1). Every pattern ends with a D00."""
    def ramp(n, num=1, den=1):
        return bytes((-60 + i * num // den % 120) & 255 for i in range(n))

    sine = bytes(int(90 * math.sin(math.pi * (i % 32) / 16)) & 255 for i in range(4000))
    out = []

    def add(name, samples, body, plays, end):
        """samples: (length, loop start, loop length) in words; plays: {row: (pitch, sample)}"""
        out.append(('p-mod-%s.mod' % name, mod_file([{row: (n, s, 0, 0) for row, (n, s) in plays.items()}, {end: (0, 0, 13, 0)}], [s + (0, 64) for s in samples], body)))
    # A: one-word samples, whose bytes belong to the next sample
    c5 = 25
    add('a-len-2-play', [(1, 0, 1), (1000, 0, 1)], b'\x40\x40' + ramp(2000), {0: (c5, 2), 4: (c5, 1), 8: (c5, 2)}, 14)
    for n in (2, 4):
        add('a-len-%d' % n, [(n // 2, 0, 1)] * 3 + [(2000, 0, 1)], ramp(n) * 3 + sine, {0: (c5, 4), 6: (c5, 4), 12: (c5, 1)}, 18)
    # D: loops of 2 bytes, and longer ones the sample's end leaves 2 bytes of
    for start, size, n in ((0, 2, 12), (2, 2, 12), (1000, 2, 12), (1998, 2, 12), (2000, 2, 12), (1998, 4, 6), (1998, 2000, 6)):
        body = ramp(2000, 1, 16) if start in (0, 1000) else ramp(2000)
        add('d-loop-%d-%d' % (start, size), [(1000, start // 2, size // 2)], body, {r: (c5, 1) for r in range(0, n, 6)}, n)
    # G: a second sample of which 100 bytes are there, or none
    first = ramp(6000, 3, 16)
    plays = {0: (c5, 1), 8: (c5, 2), 16: (c5, 2)}
    add('g-cut-0', [(3000, 0, 1), (2000, 0, 1)], first, plays, 22)
    add('g-cut-100', [(3000, 0, 1), (2000, 0, 1)], first + sine[:100], plays, 22)
    add('g-cut-two', [(3000, 0, 1), (2000, 0, 1), (1500, 0, 1)], first + sine[:100], {**plays, 16: (c5, 3)}, 22)
    # no data, and then its number alone and a note alone
    add('g-cut-0-number', [(2000, 0, 2000), (2000, 0, 1)], sine, {0: (c5, 1), 2: (c5, 2), 4: (0, 1), 5: (30, 0)}, 11)
    add('g-cut-loop', [(3000, 0, 1), (2000, 0, 2000)], first + sine[:100], {0: (c5, 1), 8: (c5, 2)}, 14)
    # ModPlug ADPCM, beside a plain sample: steps that leave the 8-bit range at the top, the bottom or
    # both, steps that don't, and every code in turn, whole or cut in the codes, the table or after the tag
    steps = [0, 1, 2, 4, 8, 16, 32, 64, -1, -2, -4, -8, -16, -32, -64, -128]
    every = bytes((3 + 7 * i) & 255 for i in range(2000))

    def adpcm(name, codes, first_step=0, left=None, loop=(0, 1), after=True):
        data = b'ADPCM' + b''.join(map(u8, [first_step] + steps[1:])) + codes
        smps = [(2000, 0, 1), (2000,) + loop]
        add('adpcm-' + name, smps, sine + data[:left] if after else data + sine, {0: (c5, 1), 6: (c5, 2)}, 12)
    for name, codes in (('top', '7757cdee'), ('bottom', 'eede4566'), ('both', '7747ff7c'), ('step-128', 'ff670f56'), ('quiet', '5644cdbb')):
        adpcm(name, bytes.fromhex(codes) * 500)
    adpcm('top-loop', bytes.fromhex('7757cdee') * 500, loop=(500, 1000))
    adpcm('quiet-loop', bytes.fromhex('5644cdbb') * 500, loop=(500, 1000))
    adpcm('whole', every, 3)
    adpcm('then', every, after=False)
    for name, left in (('codes', 5 + 16 + 500), ('table', 5 + 8), ('table-1', 5 + 1), ('tag', 5)):
        adpcm('cut-' + name, every, 3, left)
    return out


def cut_samples():
    """(name, file) for XMs and MTMs whose second sample the end of the file cuts short (SPEC-load-xm 9, SPEC-load-mtm 8.1)"""
    sine = [int(90 * math.sin(math.pi * (i % 32) / 16)) for i in range(3000)]
    out = []
    # keep: the bytes that are there. The stereo ones end 1001 points into the right channel. A cut inside
    # the left channel (p-xm-g-stereo-cut-1001 in libtabby-specs' traces) is a known difference from BASS.
    saw = [i % 120 - 77 for i in range(2000)]
    for name, bits, loop, right, keep in (
            ('cut-0', 8, None, [], 0), ('cut-101', 8, None, [], 101), ('16-cut-101', 16, None, [], 101), ('cut-loop', 8, (0, 2000), [], 301),
            ('stereo-cut-3001', 8, None, saw, 3001), ('16-stereo-cut-3001', 16, None, saw, 6002)):
        pts, right = ([p << (bits - 8) for p in c] for c in (sine[:2000], right))
        song = xm_module([{0: (49, 1, 0, 0, 0), 8: (49, 2, 0, 0, 0)}, {14: (0, 0, 0, 13, 0)}, {}, {}],
                         [xm_instrument(sine), xm_instrument(pts, loop, bits=bits, right=right)])
        out.append(('p-xm-g-%s.xm' % name, song[:len(song) - len(pts + right) * bits // 8 + keep]))
    shots = [([128 + p for p in sine[:n]], 0, 0, 64) for n in (3000, 2000)]
    song = mtm_song([{0: (24, 1, 0, 0), 8: (24, 2, 0, 0)}, {14: (0, 0, 13, 0)}, {}, {}], smps=shots, pans=(3, 3, 3, 3))
    for keep in (0, 101):
        out.append(('p-mtm-g-cut-%d.mtm' % keep, song[:len(song) - 2000 + keep]))
    # in 16 bits: 4000 bytes of data, and the second sample's attribute byte
    wide = b''.join(u16((128 + p) << 8 | 77) for p in sine[:2000])
    song = bytearray(mtm_song([{0: (24, 1, 0, 0), 8: (24, 2, 0, 0)}, {14: (0, 0, 13, 0)}, {}, {}], smps=[shots[0], (wide, 0, 0, 64)], pans=(3, 3, 3, 3)))
    song[66 + 2 * 37 - 1] = 1
    out.append(('p-mtm-g-16-cut-201.mtm', bytes(song[:len(song) - 4000 + 201])))
    return out


def add_channel():
    """(name, module) of the songs whose third channel an edit adds"""
    tone = bytes(128 + math.floor(35.2 * math.sin(2 * math.pi * (i % 50) / 50)) for i in range(1000))
    typed = {2: (0x47, 1, None, 0, 0), 6: (None, 0, 20, 0, 0), 8: (0x50, 1, 40, 4, 4), 11: (None, 0, None, 5, 0x20)}
    out = []

    def s3m(name, settings, cells=None, at=2, mono=False, pans=None, base=0):
        body = bytearray(b'test'.ljust(28, b'\0') + b'\x1a\x10\0\0' + u16(2) + u16(1) + u16(1) + u16(0) + u16(0x1320) + u16(2) + b'SCRM')
        body += bytes([64, 6, 125, 0x30 if mono else 0xB0, 0, 0xFC if pans else 0]) + bytes(10)
        body += bytes(settings.get(c, 255) for c in range(32)) + b'\x00\xff'
        rows = {0: {base: (0x40, 1, None, 0, 0)}, 4: {base + 1: (0x44, 1, None, 0, 0)}, 15: {base: (None, 0, None, 3, 0)}}
        for row, cell in (cells or {}).items():
            rows.setdefault(row, {})[at] = cell
        d = b''
        for row in range(64):
            for c, (note, ins, vol, fx, param) in sorted(rows.get(row, {}).items()):
                d += u8(c | (0x20 if note is not None else 0) | (0x40 if vol is not None else 0) | (0x80 if fx else 0))
                d += u8(note) + u8(ins) if note is not None else b''
                d += u8(vol) if vol is not None else b''
                d += u8(fx) + u8(param) if fx else b''
            d += b'\0'
        pat = u16(len(d) + 2) + d
        first = (len(body) + 4 + (32 if pans else 0) + 15) // 16
        second = first + 5
        data = second + (len(pat) + 15) // 16
        body += u16(first) + u16(second) + (bytes(pans.get(c, 0) for c in range(32)) if pans else b'')
        head = u8(1) + b's'.ljust(12, b'\0') + u8(0) + u16(data) + u32(1000) + u32(0) + u32(1000) + bytes([64, 0, 0, 1]) + u32(8363)
        head += bytes(12) + b's'.ljust(28, b'\0') + b'SCRS'
        for blob in (head, pat, tone):
            body += bytes(-len(body) % 16) + blob
        out.append(('p-s3m-add-%s.s3m' % name, bytes(body)))

    def pair(name, at, was, now, **kw):
        s3m(name + '-file', {0: 0, 1: 8, at: was}, **kw)
        s3m(name + '-declared', {0: 0, 1: 8, at: now}, kw.pop('cells', typed), at, **kw)

    for at, now in ((2, 2), (9, 9), (17, 1), (31, 15)):
        pair('off-%d' % at, at, 255, now)
    pair('muted-left', 2, 0x81, 1)
    pair('muted-right', 2, 0x89, 9)
    pair('adlib', 2, 16, 2)
    pair('adlib-muted', 9, 0x90, 9)
    pair('mono', 9, 255, 9, mono=True)
    pair('pan-own', 2, 255, 2, pans={0: 0x20, 1: 0x2F, 2: 0x2A})
    pair('pan-none', 9, 255, 9, pans={0: 0x20, 1: 0x2F, 9: 0x0C})
    s3m('effect-only-file', {0: 0, 1: 8})
    s3m('effect-only-declared', {0: 0, 1: 8, 2: 2}, {3: (None, 0, None, 20, 0x60)})
    for name, setting in (('off', 255), ('muted', 0x81), ('adlib', 16)):
        s3m(name + '-kept', {0: 0, 1: 8, 2: setting}, typed)
    # volumes alone on a declared channel, below the ones with notes and above one that's off
    s3m('volumes', {1: 0, 2: 1, 3: 8}, {2: (None, 0, 40, 0, 0), 6: (None, 0, 9, 0, 0)}, 1, base=2)

    def mtm(name, count, at=None):
        cells = [{0: (24, 1, 0, 0), 15: (0, 0, 13, 0)}, {4: (28, 1, 0, 0)},
                 {2: (31, 1, 0, 0), 6: (0, 0, 12, 20), 8: (40, 1, 10, 4), 11: (0, 0, 1, 8)}]
        body = b''
        for t in cells:
            rows = b''
            for row in range(64):
                pitch, ins, fx, param = t.get(row, (0, 0, 0, 0))
                rows += bytes([pitch << 2 | ins >> 4, (ins & 15) << 4 | fx, param])
            body += rows
        body += b''.join(u16(3 if c == at else c + 1 if c < 2 else 0) for c in range(32))
        h = b'MTM\x10' + b'test'.ljust(20, b'\0') + u16(3) + bytes([0, 0]) + u16(0) + bytes([1, 0, 64, count])
        h += bytes([3, 12, 1, 5]) + b'\x08' * 27 + b'\x0e'
        h += b's'.ljust(22, b'\0') + u32(1000) + u32(0) + u32(1000) + bytes([0, 64, 0])
        out.append(('p-mtm-add-%s.mtm' % name, h + bytes(128) + body + tone))

    for name, at in (('next', 2), ('gap', 3), ('last', 31)):
        mtm(name + '-file', 2)
        mtm(name + '-declared', at + 1, at)
    mtm('off-kept', 2, 2)
    return out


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
    # the pattern-loop seek scenario
    dc = [4096] * 1000
    smp = [sample([dc], 16, False, LOOP, (0, 1000), c5=44100)]
    loop = {2: [(0, {'fx': 19, 'param': 0xB0})], 5: [(0, {'fx': 19, 'param': 0xB3})]}
    first = dict(loop)
    first[0] = [(0, {'note': 60, 'ins': 1})]
    with open(os.path.join(OUT, 'posloop.it'), 'wb') as f:
        f.write(build(smp, first, nrows=16, speed=6, orders=bytes([0, 1, 2, 3, 255]),
                      more=[(loop, 16), ({}, 16), ({}, 16)]))
    with open(os.path.join(OUT, 'posloop.xm'), 'wb') as f:
        f.write(posloop_xm(dc))
    names += ['posloop.it', 'posloop.xm']
    # a global volume slide on a row with a pattern delay
    with open(os.path.join(OUT, 'p-gslide-delay.xm'), 'wb') as f:
        f.write(gslide_xm(dc))
    names.append('p-gslide-delay.xm')
    # a delayed note under a pattern delay: row 1 holds a note with SD2 on channel 0 and SE2
    # on channel 1, so the note starts on ticks 2, 8 and 14 of the row's three plays
    rows = {0: [(0, {'note': 60, 'ins': 1})],
            1: [(0, {'note': 60, 'ins': 1, 'fx': 19, 'param': 0xD2}), (1, {'fx': 19, 'param': 0xE2})]}
    saw = [sample([wave(600, 8000, 3)], 16, False, LOOP, (100, 600))]
    with open(os.path.join(OUT, 'p-delay-repeat.it'), 'wb') as f:
        f.write(build(saw, rows, nrows=4, speed=6))
    names.append('p-delay-repeat.it')
    # a filtered note replaced by a note with a Zxx on the same row: the fade-out mixed ahead
    # for the old voice runs through the new coefficients
    rows = {0: [(0, {'note': 60, 'ins': 1, 'fx': 26, 'param': 0x8F})],
            2: [(0, {'fx': 26, 'param': 0x50})],
            4: [(0, {'note': 60, 'ins': 1, 'fx': 26, 'param': 0x13})]}
    with open(os.path.join(OUT, 'p-filter-note.it'), 'wb') as f:
        f.write(build(saw, rows, nrows=8, speed=6))
    names.append('p-filter-note.it')
    # I32 on every row, with a note on rows 0 and 2: 1.x counts the tremor again from the
    # second note, 2.x carries on counting
    trem = {'fx': 9, 'param': 0x32}
    rows = {0: [(0, dict(trem, note=60, ins=1))], 1: [(0, trem)],
            2: [(0, dict(trem, note=60, ins=1))], 3: [(0, trem)]}
    with open(os.path.join(OUT, 'p-tremor-note.it'), 'wb') as f:
        f.write(build(smp, rows, nrows=8, speed=6))
    names.append('p-tremor-note.it')
    # SC0 on a row of its own and with a note, laid out as in the p-s3m-cut files
    cut = {'fx': 19, 'param': 0xC0}
    rows = {0: [(0, {'note': 60, 'ins': 1})], 2: [(0, cut)], 4: [(0, dict(cut, note=60, ins=1))],
            8: [(0, {'note': 60, 'ins': 1, 'fx': 24, 'param': 0})]}
    for sp in (1, 3):
        with open(os.path.join(OUT, 'p-cut-%d.it' % sp), 'wb') as f:
            f.write(build(smp, rows, nrows=16, speed=sp))
        names.append('p-cut-%d.it' % sp)
    # patterns that play blank: pattern 0 plays two rows between them (see player-test
    # blank-patterns)
    rows = {0: [(0, {'note': 60, 'ins': 1})], 1: [(0, {'fx': 3, 'param': 0})]}
    visits = [x for k in (1, 2, 3, 4, 5, 6, 150) for x in (0, k)]
    with open(os.path.join(OUT, 'p-blank.it'), 'wb') as f:
        f.write(build(smp, rows, nrows=64, speed=1, orders=bytes(visits + [0, 1, 255]),
                      more=[({}, 64), ({}, 32), ({}, 100), None, ({}, 300)]))
    note = {0: [(0, 0x40, None, None, 0)], 1: [(0, None, None, 'C', 0)]}
    with open(os.path.join(OUT, 'p-blank.s3m'), 'wb') as f:
        f.write(s3m_song([note, {}, None], dc, 1, 1, [0, 1, 0, 2, 0, 3, 0, 150, 0, 1]))
    names += ['p-blank.it', 'p-blank.s3m']
    for name, data in s3m_effects():
        with open(os.path.join(OUT, name), 'wb') as f:
            f.write(data)
        names.append(name)
    for name, data in mtm_rules() + xm_only() + mod_loader_rules() + cut_samples() + add_channel():
        with open(os.path.join(OUT, name), 'wb') as f:
            f.write(data)
        names.append(name)
    print('%d files' % len(names))


main()
