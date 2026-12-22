# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes MO3 files, for the generators of the MO3 loader's vectors and the player's: a minimal
# encoder for the LZ scheme, and the records of SPEC-load-mo3 2.

import struct


def u8(v):
    return bytes([v & 0xFF])


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


# ---------------------------------------------------------------------------------------------
# The LZ scheme (SPEC-load-mo3 1.3)

class Packer:
    """Writes control bits MSB first into control bytes placed where the unpacker reads them"""

    def __init__(self):
        self.out = bytearray()
        self.ctl = None      # index of the control byte being filled
        self.nbits = 8

    def bit(self, b):
        if self.nbits == 8:
            self.ctl = len(self.out)
            self.out.append(0)
            self.nbits = 0
        if b:
            self.out[self.ctl] |= 0x80 >> self.nbits
        self.nbits += 1

    def gamma(self, v):
        """v >= 2"""
        bits = bin(v)[3:]
        for i, c in enumerate(bits):
            self.bit(int(c))
            self.bit(1 if i + 1 < len(bits) else 0)

    def literal(self, byte):
        self.bit(0)
        self.out.append(byte)

    def ref(self, distance, length, reuse=False):
        """a back reference distance bytes back, copying length bytes"""
        self.bit(1)
        if reuse:
            self.gamma(2)
            bonus = 0
        else:
            g = 3 + (distance - 1) // 256
            self.gamma(g)
            self.out.append((distance - 1) % 256)
            bonus = 1 + (distance > 1280) + (distance > 32000)
        n = length - bonus
        if 1 <= n <= 3:
            self.bit(n >> 1)
            self.bit(n & 1)
        else:
            self.bit(0)
            self.bit(0)
            self.gamma(n - 2)


def pack(data):
    """literals only"""
    if not data:
        return b''
    p = Packer()
    p.out.append(data[0])
    for b in data[1:]:
        p.literal(b)
    return bytes(p.out)


def container(music, version=4, size=None, packed=None, samples=b'', v5_packed_size=None):
    packed = pack(music) if packed is None else packed
    size = len(music) if size is None else size
    head = b'MO3' + u8(version) + u32(size)
    if version == 5:
        head += u32(len(packed) if v5_packed_size is None else v5_packed_size)
    return head + packed + samples


# ---------------------------------------------------------------------------------------------
# Music data (SPEC-load-mo3 2)

F_LINEAR, F_S3M, F_NOTXM, F_MOD, F_IT, F_INSMODE, F_GXX, F_NEWFX, F_PLUGINS = \
    0x1, 0x2, 0x8, 0x80, 0x100, 0x200, 0x400, 0x800, 0x100000


def header(channels=4, orders=1, restart=0, patterns=1, tracks=1, ninst=0, nsmp=0, speed=6,
           tempo=125, flags=F_IT | F_NOTXM, gvol=128, pansep=128, svol=0, chvol=None, chpan=None,
           sfx=None, zxx=None):
    h = u8(channels) + u16(orders) + u16(restart) + u16(patterns) + u16(tracks) + u16(ninst)
    h += u16(nsmp) + u8(speed) + u8(tempo) + u32(flags) + u8(gvol) + u8(pansep) + u8(svol)
    h += bytes(chvol or [64] * 64) + bytes(chpan or [128] * 64)
    h += bytes(sfx or [0] * 16) + bytes(zxx or [0] * 256)
    assert len(h) == 422
    return h


def envelope(flags=0, nodes=0, sus=(0, 0), loop=(0, 0), points=()):
    e = u8(flags) + u8(nodes) + u8(sus[0]) + u8(sus[1]) + u8(loop[0]) + u8(loop[1])
    pts = list(points) + [(0, 0)] * (25 - len(points))
    for t, v in pts[:25]:
        e += u16(t) + struct.pack('<h', v)
    assert len(e) == 106
    return e


def ins_record(flags=0, pairs=None, envs=None, vib=(0, 0, 0, 0), fade=0, midi=(0, 0, 0, 0), gvol=128,
               pan=128, nna=0, pps=0, ppc=60, dct=0, dca=0, vswing=0, pswing=0, cutoff=0, reso=0):
    r = u32(flags)
    pairs = pairs or [(n, 0) for n in range(120)]
    for note, smp in pairs:
        r += u16(note) + u16(smp)
    for e in (envs or [envelope()] * 3):
        r += e
    r += bytes(vib) + u16(fade) + bytes(midi) + u8(gvol) + u16(pan) + bytes([nna, pps & 0xFF, ppc, dct, dca])
    r += u16(vswing) + u16(pswing) + u8(cutoff) + u8(reso)
    assert len(r) == 826
    return r


def smp_record(word=8363, transpose=0, vol=64, pan=0xFFFF, length=0, loop=(0, 0), flags=0,
               vib=(0, 0, 0, 0), gvol=64, sus=(0, 0), csize=0, delay=0):
    r = u32(word) + struct.pack('<b', transpose) + u8(vol) + u16(pan) + u32(length) + u32(loop[0])
    r += u32(loop[1]) + u16(flags) + bytes(vib) + u8(gvol) + u32(sus[0]) + u32(sus[1])
    r += struct.pack('<i', csize) + u16(delay)
    assert len(r) == 41
    return r


def entry(rows, cmds):
    return bytes([(rows << 4) | len(cmds)]) + b''.join(bytes([k, q]) for k, q in cmds)


def music(title=b'mo3', message=b'', hdr=None, orders=(0,), table=None, rows=(64,), tracks=(b'',),
          instruments=(), samples=(), version=4, tail=b'', track_lengths=None):
    """instruments: (name, file, record); samples: (name, file, record, shared index or None)"""
    m = title + b'\0' + message + b'\0' + hdr
    m += bytes(orders)
    m += b''.join(u16(t) for t in (table if table is not None else [0]))
    m += b''.join(u16(r) for r in rows)
    for i, t in enumerate(tracks):
        m += u32(len(t) if track_lengths is None else track_lengths[i]) + t
    for name, fname, rec in instruments:
        m += name + b'\0' + ((fname + b'\0') if version == 5 else b'') + rec
    for name, fname, rec, shared in samples:
        m += name + b'\0' + ((fname + b'\0') if version == 5 else b'') + rec
        if shared is not None:
            m += struct.pack('<h', shared)
    return m + tail


def chunk(cid, data, length=None):
    return cid + u32(len(data) if length is None else length) + data
