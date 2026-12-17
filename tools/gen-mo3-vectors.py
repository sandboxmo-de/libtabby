# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic MO3 test files of TESTPLAN-song-loaders 9.2 into tests/song/vectors/mo3/:
# for each case NAME, NAME.mo3 and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-mo3-vectors.py tests/song/vectors/mo3
#
# The music data is packed with a minimal encoder for MO3's LZ scheme: literals, plus back
# references built by hand for the unpacker cases. The expected lines are worked out here from
# SPEC-load-mo3 and SPEC-song, independently of the C code. The Vorbis and MP3 streams are the
# decoder test vectors already in tests/decode/decode-vectors.h; their decoded points aren't
# recomputed here, so those cases check lengths, flags and whether there's data.
#
# The .expect format is the one gen-it-vectors.py describes.

import hashlib
import math
import os
import re
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/mo3'
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def u8(v):
    return bytes([v & 0xFF])


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def sha(b):
    return hashlib.sha256(b).hexdigest()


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


cases = []


def case(name, data, blocks):
    cases.append((name, data, blocks))


ALL = ('it', 'bass20', 'bass18')


def all3(lines):
    return [(rs, lines) for rs in ALL]


def simple(flags=F_IT | F_NOTXM, channels=4, track=b'', hdr_kw=None, **kw):
    """one pattern of 64 rows, every channel on track 0"""
    hk = dict(channels=channels, flags=flags)
    hk.update(hdr_kw or {})
    hdr = header(**hk)
    return music(hdr=hdr, table=[0] * channels, tracks=(track,), **kw)


TYPE_NAME = {F_IT | F_NOTXM: 'it', F_S3M | F_NOTXM: 's3m', F_MOD | F_NOTXM: 'mod', F_NOTXM: 'mtm', 0: 'xm'}

# ---------------------------------------------------------------------------------------------
# Container and unpacker (items 1..3)

base = simple()
for v in (0, 4, 5):
    case('o01-version-%d' % v, container(base, version=v), all3(['[load]', 'result ok', 'format mo3']))
case('o01-version-6', container(base, version=6), all3(['[load]', 'result unsupported']))
for size, res in ((422, 'unsupported'), (423, 'format-error'), (0x1FFFFFFF, 'format-error'),
                  (0x20000000, 'unsupported')):
    # a music size the data doesn't fill: version 4 needs every byte
    case('o01-size-%x' % size, container(base, size=size), all3(['[load]', 'result ' + res]))

# back references: build music data with a copy inside the title
title = b'abcdefgh'
target = title + b'abcdefgh' + b'\0\0' + header(channels=1) + bytes([0]) + u16(0) + u16(64) + u32(0)
p = Packer()
p.out.append(target[0])
for b in target[1:8]:
    p.literal(b)
p.ref(8, 8)
for b in target[16:]:
    p.literal(b)
case('o02-ref-8', container(target, packed=bytes(p.out)), all3(['[load]', 'result ok', '[text]',
                                                                  'title "abcdefghabcdefgh"']))
# offset reuse before any offset: offset 0 stops the unpacker, so version 4 is a format error
p = Packer()
p.out.append(target[0])
p.ref(0, 4, reuse=True)
case('o02-reuse-first', container(target, packed=bytes(p.out)), all3(['[load]', 'result format-error']))
# version 5 keeps what unpacked before the stop: the header's missing, so it's a format error too
case('o02-reuse-first-v5', container(target, packed=bytes(p.out), version=5),
     all3(['[load]', 'result format-error']))


def long_ref_case(name, distance):
    """distance bytes of filler, then a copy from distance back"""
    filler = bytes((i * 7 + 3) & 0xFF or 1 for i in range(distance))
    t = b'x' + filler
    body = t + t[1:9] + b'\0\0' + header(channels=1) + bytes([0]) + u16(0) + u16(64) + u32(0)
    p = Packer()
    p.out.append(body[0])
    for b in body[1:len(t)]:
        p.literal(b)
    p.ref(distance, 8)
    for b in body[len(t) + 8:]:
        p.literal(b)
    # the title is the bytes up to the first NUL: x, the filler and the copy, cut at 31
    case(name, container(body, packed=bytes(p.out)), all3(['[load]', 'result ok']))


for d in (1280, 1281, 32000, 32001):
    long_ref_case('o02-ref-%d' % d, d)

# reaching before the start; a length past the output
p = Packer()
p.out.append(target[0])
p.literal(target[1])
p.ref(5, 3)
case('o02-before-start', container(target, packed=bytes(p.out)), all3(['[load]', 'result format-error']))
p = Packer()
p.out.append(target[0])
for b in target[1:8]:
    p.literal(b)
p.ref(8, len(target))
case('o02-length-past', container(target, packed=bytes(p.out)), all3(['[load]', 'result format-error']))
# input ending inside a gamma length, a literal and an offset byte
full = pack(target)
for cut, name in ((len(full) - 1, 'literal'), (3, 'early')):
    case('o02-cut-%s' % name, container(target, packed=full[:cut]), all3(['[load]', 'result format-error']))
p = Packer()
p.out.append(target[0])
for b in target[1:8]:
    p.literal(b)
p.bit(1)
p.gamma(3)
case('o02-cut-offset', container(target, packed=bytes(p.out)), all3(['[load]', 'result format-error']))
p = Packer()
p.out.append(target[0])
p.bit(1)
p.bit(1)
case('o02-cut-gamma', container(target, packed=bytes(p.out)), all3(['[load]', 'result format-error']))

# 3: version 4 with G < S, version 5 with G < S and with the packed size past the end
case('o03-v4-short', container(base, size=len(base) + 10), all3(['[load]', 'result format-error']))
case('o03-v5-short', container(base, size=len(base) + 10, version=5), all3(['[load]', 'result ok']))
case('o03-v5-past-end', container(base, version=5, v5_packed_size=len(pack(base)) + 1),
     all3(['[load]', 'result format-error']))

# ---------------------------------------------------------------------------------------------
# Music data (items 4..11)

for ch, res in ((0, 'format-error'), (1, 'ok'), (64, 'ok'), (65, 'ok'), (127, 'ok'), (128, 'format-error')):
    m = music(hdr=header(channels=ch), table=[0] * ch, tracks=(b'',))
    lines = ['[load]', 'result ' + res]
    if res == 'ok':
        lines += ['[song]', 'facts ' + header(channels=ch).hex()]
    case('o04-channels-%d' % ch, container(m), all3(lines))
for restart, res in ((1, 'ok'), (2, 'format-error')):
    m = music(hdr=header(restart=restart), table=[0] * 4)
    case('o04-restart-%d' % restart, container(m), all3(['[load]', 'result ' + res]))
for ni, res in ((255, 'ok'), (256, 'format-error')):
    m = music(hdr=header(ninst=ni), table=[0] * 4, instruments=[(b'', b'', ins_record())] * ni)
    case('o04-instruments-%d' % ni, container(m), all3(['[load]', 'result ' + res] +
                                                       (['[instruments]', 'count %d' % ni] if res == 'ok' else [])))
for ns, res in ((3999, 'ok'), (4000, 'format-error')):
    m = music(hdr=header(nsmp=ns), table=[0] * 4, samples=[(b'', b'', smp_record(), None)] * ns)
    case('o04-samples-%d' % ns, container(m), all3(['[load]', 'result ' + res] +
                                                   (['[samples]', 'count %d' % ns] if res == 'ok' else [])))

# 5: sub-formats and flags
for fl, name in ((F_IT | F_NOTXM, 'it'), (F_S3M | F_NOTXM, 's3m'), (F_MOD | F_NOTXM, 'mod'),
                 (F_NOTXM, 'mtm'), (0, 'xm'), (F_IT | F_S3M | F_MOD, 'it-s3m-mod'), (F_S3M | F_MOD, 's3m-mod')):
    sub = 'it' if fl & F_IT else 's3m' if fl & F_S3M else 'mod' if fl & F_MOD else 'mtm' if fl & F_NOTXM else 'xm'
    for extra, ename in ((0, ''), (F_INSMODE, '-insmode'), (F_NEWFX | F_GXX, '-newfx-gxx')):
        f = fl | extra
        m = simple(flags=f)
        flags = []
        if sub == 'it':
            flags = ([] if f & F_INSMODE == 0 else ['instruments']) + \
                ([] if f & F_NEWFX else ['oldfx']) + ([] if f & F_GXX else ['compatgxx'])
            order = ['instruments', 'oldfx', 'compatgxx']
        elif sub == 's3m':
            flags = (['instruments'] if f & F_INSMODE else []) + ['oldfx']
        elif sub == 'xm':
            flags = ['instruments', 'oldfx', 'compatgxx']
        else:
            flags = (['instruments'] if f & F_INSMODE else []) + ['oldfx', 'compatgxx']
        names = ['mono', 'instruments', 'linear', 'oldfx', 'compatgxx', 'embedmidi', 'extfilter']
        fl_text = ','.join(n for n in names if n in flags) or '-'
        case('o05-type-%s%s' % (name, ename), container(m),
             all3(['[profile]', 'source mo3 ' + sub, '[song]', 'flags ' + fl_text]))
for f, name in ((F_IT, 'it-xm-bit'), (F_IT | F_NOTXM, 'it-notxm')):
    rec = smp_record(length=8, loop=(2, 6), flags=0x10 | 0x20)
    m = music(hdr=header(flags=f, nsmp=1), table=[0] * 4, samples=[(b's', b'', rec, None)])
    data = bytes([0, 10, 20, 30, 40, 50, 60, 70])
    # the ping-pong point past the loop end mirrors from loop end - 1 (frame 5) for XM origin, by
    # the not-XM bit alone, and from frame 4 otherwise
    edge = 'smp 1 6:0:%d 8:0:0' % ((50 if name == 'it-xm-bit' else 40) * 256)
    case('o05-%s' % name, container(m, samples=data),
         [('it', ['[samples]', 'smp 1 len 8 loop 2 6 * origin mo3-it data ' + sha(data), '[edge bass]', edge])])

# 6: mixing volume from the sample volume
for sv in (-128, -53, -1, 0, 20, 127):
    mv = sv + 52 if sv < 0 else math.trunc(math.exp(sv * 3.1 / 20)) + 51
    mv = max(0, min(128, mv))
    m = simple(hdr_kw=dict(svol=sv))
    case('o06-svol-%d' % sv, container(m), all3(['[song]', 'mixvol %d' % mv, 'raw 6 125 128 %d' % (sv & 0xFF)]))

# 7: channel pans and volumes
for fl in (F_IT | F_NOTXM, F_S3M | F_NOTXM, 0):
    pans = [0, 126, 127, 128, 255] + [128] * 59
    vols = [64, 65] + [64] * 62
    m = simple(flags=fl, channels=5, hdr_kw=dict(chpan=pans, chvol=vols))
    lines = ['[channels]']
    for n, p in enumerate(pans[:6]):
        it = fl & F_IT
        xm = fl == 0
        pan = 128 if xm or p == 127 else 256 if p == 255 else p
        fl_txt = 'surround' if (not xm and p == 127) else '-'
        if n >= 5:
            fl_txt = 'mute'
        vol = min(vols[n], 64) if it else 64
        # the raw pan, raw volume and setting bytes keep their defaults
        lines.append('%d %d %d %s 0 64 0' % (n, pan, vol, fl_txt))
    case('o07-channels-%s' % TYPE_NAME[fl], container(m), all3(lines))
# channels past the header's count are muted and keep volume 64 and pan 128, whatever the header
# bytes say
for fl in (F_IT | F_NOTXM, F_S3M | F_NOTXM):
    pans = [32] * 2 + [0, 127, 255] + [64] * 59
    vols = [20] * 2 + [10, 0, 64] + [30] * 59
    m = simple(flags=fl, channels=2, hdr_kw=dict(chpan=pans, chvol=vols))
    lines = ['[channels]']
    for n in range(6):
        if n < 2:
            lines.append('%d 32 %d - 0 64 0' % (n, 20 if fl & F_IT else 64))
        else:
            lines.append('%d 128 64 mute 0 64 0' % n)
    case('o07-past-count-%s' % TYPE_NAME[fl], container(m), all3(lines))

# 8: macros, printed as their 32 bytes in hex
def mac(text):
    return (text.encode() + bytes(32 - len(text))).hex()


def emptied(default):
    """a slot emptied over IT's default text: only its first byte changes"""
    return ('\0' + default[1:]).encode().ljust(32, b'\0').hex()


DEFAULT_ZXX0 = 'F0F00100'
m = simple(hdr_kw=dict(sfx=[0] * 16, zxx=[0] * 256))
case('o08-macros-zero', container(m), all3(['[midi]', 'sf0 ' + mac('F0F000z'), 'z80 ' + mac('F0F00100')]))
sfx = [0] * 16
sfx[0] = 0x21
m = simple(hdr_kw=dict(sfx=sfx))
case('o08-macros-sfx', container(m), all3(['[midi]', 'sf0 ' + mac('F0F020z'), 'sf1 ' + mac(''), 'z80 ' + emptied('F0F00100')]))
zxx = [0] * 256
zxx[0], zxx[1] = 0x7F, 0x02
m = simple(hdr_kw=dict(zxx=zxx))
case('o08-macros-zxx', container(m), all3(['[midi]', 'sf0 ' + emptied('F0F000z'), 'z80 ' + mac('F0F0017F'), 'z81 ' + emptied('F0F00108')]))
table = bytearray(4896)
table[0:2] = b'XY'
m = simple(tail=chunk(b'MIDI', bytes(table)))
case('o08-midi-4896', container(m), all3(['[song]', 'flags oldfx,compatgxx,embedmidi', '[midi]', 'start ' + table[:32].hex()]))
m = simple(tail=chunk(b'MIDI', bytes(table[:4895])))
case('o08-midi-4895', container(m), all3(['[song]', 'flags oldfx,compatgxx', '[midi]', '!start ' + table[:32].hex()]))
for fl, vers, created, empty in ((F_IT | F_NOTXM, u16(0x0213) + u16(0x0200), '0213 0200', True),
                                   (F_IT | F_NOTXM, u16(0x0214) + u16(0x0200), '0214 0200', False),
                                   (F_S3M | F_NOTXM, u16(0x3213), '3213', True),
                                   (F_S3M | F_NOTXM, u16(0x1320), '1320', False),
                                   (F_S3M | F_NOTXM, u16(0x1310), '1310', True)):
    m = simple(flags=fl, tail=chunk(b'VERS', vers))
    case('o08-vers-%s-%s' % (TYPE_NAME[fl], created.replace(' ', '-')), container(m),
         all3(['[song]', 'created ' + created, '[midi]', 'z80 ' + (emptied(DEFAULT_ZXX0) if empty else mac(DEFAULT_ZXX0))]))
m = simple(flags=0, tail=chunk(b'VERS', b'tracker name'))
case('o08-vers-xm', container(m), all3(['[song]', 'created ' + b'tracker name'.hex()]))
m = simple(flags=F_NOTXM, tail=chunk(b'VERS', b'\x12'))
case('o08-vers-mtm', container(m), all3(['[song]', 'created 12']))
m = simple(flags=F_MOD | F_NOTXM, tail=chunk(b'VERS', b'\x12\x34'))
case('o08-vers-mod', container(m), all3(['[song]', 'created 0']))
m = simple(tail=chunk(b'PRHI', b'\x03\x0c'))
case('o08-prhi', container(m), all3(['[song]', 'highlight 3 12']))
m = simple(tail=chunk(b'OMPT', b'abcd') + chunk(b'XXXX', b'', length=0x7FFFFFFF))
case('o08-chunk-bound', container(m), all3(['[load]', 'result format-error']))

# 9: orders
for fl in (F_IT | F_NOTXM, 0):
    orders = [0, 240, 254, 255, 1]
    m = music(hdr=header(flags=fl, orders=5, patterns=2), orders=orders, table=[0] * 8, rows=(64, 64))
    case('o09-orders-%s' % TYPE_NAME[fl], container(m),
         all3(['[orders]', 'length 5', '000 240 254 255 001 255 *']))
m = music(hdr=header(orders=300), orders=[1] * 300, table=[0] * 4)
case('o09-orders-300', container(m), all3(['[orders]', 'length 256', '001 001 *']))

# 10: absent patterns shift the track table
hdr = header(channels=2, patterns=3, tracks=3)
tracks = (entry(1, [(1, 48)]), entry(1, [(1, 50)]), entry(1, [(1, 52)]))
# the table has an entry for every pattern; the present one takes the first two
m = music(hdr=hdr, table=[0, 1, 2, 2, 2, 2], rows=(0, 1025, 4), tracks=tracks, orders=(2,))
case('o10-absent-shift', container(m), all3([
    '[patterns]', '!pattern 0 *', '!pattern 1 *', 'pattern 2 rows 4 width 2 * tracks 0 1',
    '0 0 01:30', '0 1 01:32']))
m = music(hdr=header(channels=2, tracks=1), table=[0, 7], tracks=(entry(2, [(1, 48)]),))
case('o10-track-past-count', container(m), all3(['[patterns]', 'pattern 0 rows 64 width 1 * tracks 0 -',
                                                 '0 0 01:30', '1 0 01:30', '!0 1 *']))
m = music(hdr=header(channels=1, tracks=1), table=[0], tracks=(b'',), track_lengths=[0x200000])
case('o10-track-0x200000', container(m), all3(['[load]', 'result format-error']))
m = music(hdr=header(channels=1, tracks=1), table=[0], tracks=(b'',), track_lengths=[0x1FFFFF])
case('o10-track-0x1fffff', container(m), all3(['[load]', 'result ok', '[patterns]', 'pattern 0 rows 64 width 0 *']))
m = music(hdr=header(channels=1, tracks=1), table=[0], tracks=(bytes([0x13, 1, 48, 3, 4, 7]),))
case('o10-track-cut', container(m), all3(['[patterns]', '0 0 01:30 03:04', '!1 0 *']))

# 11: entries with 0 rows, more than four commands, two notes
t = entry(0, [(3, 1)]) + entry(2, [(1, 48), (2, 0), (3, 1), (4, 2), (5, 3), (7, 4), (10, 5), (1, 50)])
m = music(hdr=header(channels=1, tracks=1), table=[0], tracks=(t,))
case('o11-entries', container(m), all3([
    '[patterns]', '0 0 01:30 02:00 03:01 04:02 05:03 07:04 0a:05 01:32',
    '1 0 01:30 02:00 03:01 04:02 05:03 07:04 0a:05 01:32', '!2 0 *', '[info]', 'warning mo3-cell-overflow 1']))

# 12, 13: every command number, and note parameters (raw in [patterns])
for fl in (F_IT | F_NOTXM, F_S3M | F_NOTXM, F_MOD | F_NOTXM, F_NOTXM, 0):
    rows = []
    for k in range(64):
        for q in (0, 0x0F, 0xF0, 0xFF):
            rows.append(entry(1, [(k, q)]))
    t = b''.join(rows)
    m = music(hdr=header(channels=1, tracks=1, flags=fl, patterns=1), table=[0], rows=(256,), tracks=(t,))
    lines = ['[patterns]', 'pattern 0 rows 256 width 1 *']
    for i in range(256):
        lines.append('%d 0 %02x:%02x' % (i, i // 4, (0, 0x0F, 0xF0, 0xFF)[i % 4]))
    case('o12-commands-%s' % TYPE_NAME[fl], container(m), all3(lines))
for fl in (F_IT | F_NOTXM, 0, F_NOTXM):
    notes = (0, 107, 108, 119, 120, 253, 254, 255)
    t = b''.join(entry(1, [(1, n)]) for n in notes)
    m = music(hdr=header(channels=1, tracks=1, flags=fl), table=[0], tracks=(t,))
    case('o13-notes-%s' % TYPE_NAME[fl], container(m),
         all3(['[patterns]'] + ['%d 0 01:%02x' % (i, n) for i, n in enumerate(notes)]))

# ---------------------------------------------------------------------------------------------
# Instruments and samples (items 14..21)

# 14: sample-mode IT keeps only the records; XM auto-vibrato shared by two instruments
rec = ins_record(fade=100)
m = music(hdr=header(ninst=1), table=[0] * 4, instruments=[(b'one', b'', rec)])
case('o14-sample-mode', container(m), all3(['[instruments]', 'count 1', 'ins 1 absent', '[raw]', 'ins 1 ' + rec.hex(),
                                            '[text]', 'ins 1 "one" ""']))
m = music(hdr=header(ninst=1, flags=F_IT | F_NOTXM | F_INSMODE), table=[0] * 4, instruments=[(b'one', b'', rec)])
case('o14-instrument-mode', container(m), all3(['[instruments]', 'ins 1 fade 100 *', '[text]', 'ins 1 "one" ""']))
pairs = [(n, 0) for n in range(120)]
recs = [ins_record(pairs=pairs, vib=(1, 0, 8, 10)), ins_record(pairs=pairs, vib=(2, 4, 40, 70))]
srec = smp_record(length=0)
m = music(hdr=header(flags=0, ninst=2, nsmp=1), table=[0] * 4,
          instruments=[(b'a', b'', recs[0]), (b'b', b'', recs[1])], samples=[(b's', b'', srec, None)])
# the second instrument wins: type 2 is ramp down, depth min(40, 32) = 32, rate 64, and the
# sweep's rate min(255, (32 * 256 + 2) / 4)
case('o14-xm-autovib', container(m), all3(['[samples]', 'smp 1 * vib ramp %d 32 64 *' % min(255, (32 * 256 + 2) // 4)]))
env = envelope(flags=1, nodes=4, points=[(0, 64), (10, 32), (5, 16), (20, 0)])
penv = envelope(flags=1, nodes=2, points=[(0, -32768), (4, 32767)])
for nodes in (0, 1, 25, 26):
    e = envelope(flags=1, nodes=nodes, points=[(i * 2, 32) for i in range(min(nodes, 25))])
    r = ins_record(envs=[e, envelope(), envelope()])
    m = music(hdr=header(ninst=1, flags=F_IT | F_NOTXM | F_INSMODE), table=[0] * 4, instruments=[(b'', b'', r)])
    n = max(2, min(nodes, 25))
    case('o14-nodes-%d' % nodes, container(m), all3(['[instruments]', 'volenv flags on nodes %d *' % n]))
r = ins_record(envs=[env, envelope(), penv])
m = music(hdr=header(ninst=1, flags=F_IT | F_NOTXM | F_INSMODE), table=[0] * 4, instruments=[(b'', b'', r)])
case('o14-envelopes', container(m), all3(['[instruments]', 'volenv flags on nodes 4 * 0:64 10:32 11:16 20:0',
                                         'pitchenv flags on nodes 2 * 0:0 4:64']))

# the IT-rules note map is 0-based, from the low byte of the stored note when that's below 120
pairs = [(0x0105 if n == 3 else 0x00FF if n == 4 else n, 0) for n in range(120)]
m = music(hdr=header(ninst=1, flags=F_IT | F_NOTXM | F_INSMODE), table=[0] * 4,
          instruments=[(b'', b'', ins_record(pairs=pairs))])
want = ['%02x' % (5 if n == 3 else n) for n in range(120)]
case('o14-note-map', container(m), all3(['[instruments]', 'notemap ' + ' '.join(want)]))

# 15: tuning
for word in (0, 1, -1408, 27730, 27731, 0x7FFFFA7F, 0x7FFFFA80, -22957, -22958):
    s = (word + 1408) & 0xFFFFFFFF
    s = s - 0x100000000 if s >= 0x80000000 else s
    try:
        x = 8363.0 * math.pow(2.0, s / 1536.0) + 0.5
    except OverflowError:
        x = math.inf
    c5 = 4294967295 if x >= 4294967296.0 else int(x)
    rec = smp_record(word=word)
    m = music(hdr=header(nsmp=1, flags=F_IT | F_NOTXM | F_LINEAR), table=[0] * 4, samples=[(b'', b'', rec, None)])
    case('o15-linear-%x' % (word & 0xFFFFFFFF), container(m),
         all3(['[samples]', 'smp 1 * tune mo3:%08x:0:%d *' % (word & 0xFFFFFFFF, c5)]))
for v in (4, 5):
    rec = smp_record(word=22050)
    m = music(hdr=header(nsmp=1, flags=F_IT | F_NOTXM | F_LINEAR), table=[0] * 4,
              samples=[(b'', b'', rec, None)], version=v)
    c5 = 22050 if v == 5 else int(8363.0 * math.pow(2.0, (22050 + 1408) / 1536.0) + 0.5)
    c5 = min(c5, 4294967295)
    case('o15-version-%d' % v, container(m, version=v), all3(['[samples]', 'smp 1 * tune mo3:%08x:0:%d *' % (22050, c5)]))
for fl in (0, F_NOTXM):
    for fine in (0, 101, 255):
        for tr in (-128, 127):
            rec = smp_record(word=fine, transpose=tr)
            m = music(hdr=header(nsmp=1, flags=fl), table=[0] * 4, samples=[(b'', b'', rec, None)])
            f = fine - 256 if fine >= 128 else fine
            if fl == 0:
                f = ((f - 128) & 0xFF)
                f = f - 256 if f >= 128 else f
            c5 = int(8363.0 * math.pow(2.0, (tr * 128 + f) / 1536.0))
            case('o15-%s-%d-%d' % (TYPE_NAME[fl], fine, tr), container(m),
                 all3(['[samples]', 'smp 1 * tune mo3:%08x:%d:%d *' % (fine, tr, c5)]))

# 16: pan and global volume
# the raw pan byte stays 0: the stored pan is in the raw record
for pan, text in ((256, 'pan 256 rawpan 0 flags pan'), (257, 'pan 0 rawpan 0 flags -'),
                  (0xFFFF, 'pan 0 rawpan 0 flags -')):
    rec = smp_record(pan=pan, gvol=65)
    m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
    case('o16-pan-%x' % pan, container(m), all3(['[samples]', 'smp 1 * gvol 64 %s *' % text]))

# 17: uncompressed, copies
pts8 = bytes([1, 2, 3, 4, 0x80, 0xFF])
pts16 = struct.pack('<4h', 100, -100, 32767, -32768)
recs = [smp_record(length=6), smp_record(length=2, flags=0x01), smp_record(length=2, flags=0x400),
        smp_record(length=1, flags=0x401)]
data = pts8 + pts16[:4] + pts8[:4] + pts16[4:]
m = music(hdr=header(nsmp=4), table=[0] * 4, samples=[(b'', b'', r, None) for r in recs])


def stereo_split(raw, width):
    n = len(raw) // (2 * width)
    left, right = raw[:n * width], raw[n * width:]
    return b''.join(left[i * width:(i + 1) * width] + right[i * width:(i + 1) * width] for i in range(n))


case('o17-uncompressed', container(m, samples=data), all3([
    '[samples]', 'smp 1 len 6 * flags - * data ' + sha(pts8), 'smp 2 len 2 * flags 16bit * data ' + sha(pts16[:4]),
    'smp 3 len 2 * flags stereo * data ' + sha(stereo_split(pts8[:4], 1)),
    'smp 4 len 1 * flags 16bit,stereo * data ' + sha(stereo_split(pts16[4:], 2))]))
case('o17-cut-short', container(m, samples=data[:8]), all3([
    '[samples]', 'smp 1 len 6 * data ' + sha(pts8), 'smp 2 len 2 * data ' + sha(data[6:8] + bytes(2)),
    'smp 3 len 2 * data ' + sha(bytes(4)), 'smp 4 len 1 * data ' + sha(bytes(4))]))
recs = [smp_record(length=4), smp_record(length=9, csize=-1, loop=(1, 3), flags=0x10),
        smp_record(length=5, csize=0, flags=0x2000), smp_record(length=5, csize=-4)]
m = music(hdr=header(nsmp=4), table=[0] * 4, samples=[(b'', b'', r, None) for r in recs])
case('o17-copies', container(m, samples=pts8[:4]), all3([
    '[samples]', 'smp 1 len 4 * data ' + sha(pts8[:4]), 'smp 2 len 4 loop 1 3 * flags loop * data ' + sha(pts8[:4]),
    'smp 3 len 5 * data -', 'smp 4 len 5 * data -']))


# 18: the lossless codecs, encoded here by the inverse of SPEC-load-mo3 7.4
class BitWriter(Packer):
    pass


def encode_lossless(points, sixteen, predict, channels=1):
    """points: list per channel of signed values; returns the stream"""
    B = 16 if sixteen else 8
    mask = (1 << B) - 1
    w = BitWriter()
    h = 8 if sixteen else 4
    prev = 0
    nxt = 0
    for ch in range(channels):
        for x in points[ch]:
            base = nxt if predict else prev
            v = (x - base) & mask
            # v is the value after step 4; find the coded value before it
            if v & (1 << (B - 1)):
                coded = ((~v & mask) << 1) & mask           # sign bit 0: v = NOT (coded >> 1)
                if (~(coded >> 1)) & mask != v:
                    coded = None
            else:
                coded = (v << 1) | 1
            assert coded is not None and coded <= mask
            # split into the prefix bits and h low bits
            low = coded & ((1 << h) - 1)
            high = coded >> h
            if sixteen and h < 5:
                pairs = []
                while True:
                    pairs.append(high & 3)
                    high >>= 2
                    if high == 0:
                        break
                pairs.reverse()
                for i, pr in enumerate(pairs):
                    w.bit(pr >> 1)
                    w.bit(pr & 1)
                    w.bit(1 if i + 1 < len(pairs) else 0)
            else:
                hb = bin(high)[2:]
                for i, c in enumerate(hb):
                    w.bit(int(c))
                    w.bit(1 if i + 1 < len(hb) else 0)
            for i in range(h - 1, -1, -1):
                w.bit((low >> i) & 1)
            c = 1 if coded < 4 else coded.bit_length() - 1
            h = (h + c) >> 1
            sign = coded & 1
            val = coded >> 1
            if not sign:
                val = ~val & mask
            if predict:
                d = val - (1 << B) if val & (1 << (B - 1)) else val
                point = (val + nxt) & mask
                point = point - (1 << B) if point & (1 << (B - 1)) else point
                assert point == x
                n2 = 2 * point + (d >> 1) - prev
                lo, hi = -(1 << (B - 1)), (1 << (B - 1)) - 1
                nxt = max(lo, min(hi, n2))
                prev = point
            else:
                point = (val + prev) & mask
                point = point - (1 << B) if point & (1 << (B - 1)) else point
                assert point == x
                prev = point
    return bytes(w.out)


def decode_lossless(stream, length, sixteen, predict, channels):
    """the decoder of 7.4, for the expected points of a cut-short stream"""
    B = 16 if sixteen else 8
    mask = (1 << B) - 1
    pos = [0]
    reg = [0]

    def bit():
        """a control bit, or None once the stream is exhausted"""
        reg[0] = (reg[0] << 1)
        if reg[0] & 0xFF == 0:
            if pos[0] >= len(stream):
                reg[0] = 0
                return None
            reg[0] = stream[pos[0]] * 2 + 1
            pos[0] += 1
        b = (reg[0] >> 8) & 1
        reg[0] &= 0xFF
        return b

    out = [[0] * length for _ in range(channels)]
    h = 8 if sixteen else 4
    prev = nxt = 0
    for ch in range(channels):
        for i in range(length):
            # past the end a read gives 0 and leaves the loop it's in
            v = 0
            while True:
                x = bit()
                if x is None:
                    break
                v = (v << 1) | x
                if sixteen and h < 5:
                    x = bit()
                    if x is None:
                        break
                    v = (v << 1) | x
                if not bit():
                    break
            for _ in range(h):
                x = bit()
                if x is None:
                    break
                v = (v << 1) | x
            v &= mask
            c = 1 if v < 4 else min(v.bit_length() - 1, B - 1)
            h = (h + c) >> 1
            sign = v & 1
            v >>= 1
            if not sign:
                v = ~v & mask
            if predict:
                d = v - (1 << B) if v & (1 << (B - 1)) else v
                point = (v + nxt) & mask
                point = point - (1 << B) if point & (1 << (B - 1)) else point
                nxt = max(-(1 << (B - 1)), min((1 << (B - 1)) - 1, 2 * point + (d >> 1) - prev))
                prev = point
            else:
                point = (v + prev) & mask
                point = point - (1 << B) if point & (1 << (B - 1)) else point
                prev = point
            out[ch][i] = point
    return out


def interleave(chs, sixteen):
    fmt = '<h' if sixteen else '<b'
    return b''.join(struct.pack(fmt, chs[c][i]) for i in range(len(chs[0])) for c in range(len(chs)))


for sixteen in (False, True):
    for stereo in (False, True):
        for predict in (False, True):
            chn = 2 if stereo else 1
            lim = 30000 if sixteen else 100
            pts = [[int(lim * math.sin(i * 0.3 + c)) for i in range(40)] for c in range(chn)]
            stream = encode_lossless(pts, sixteen, predict, chn)
            assert decode_lossless(stream, 40, sixteen, predict, chn) == pts
            flags = (0x01 if sixteen else 0) | (0x400 if stereo else 0) | (0x4000 if predict else 0x2000)
            name = '%s-%s-%s' % ('16' if sixteen else '8', 'stereo' if stereo else 'mono',
                                 'predict' if predict else 'delta')
            rec = smp_record(length=40, flags=flags, csize=len(stream))
            m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
            case('o18-%s' % name, container(m, samples=stream),
                 all3(['[samples]', 'smp 1 len 40 * data ' + sha(interleave(pts, sixteen))]))
            # cut short: the rest decodes as the descending ramp
            cut = stream[:len(stream) // 2]
            length = min(40, len(cut) * (2 if stereo else 4))
            rec = smp_record(length=40, flags=flags, csize=len(cut))
            m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
            exp = decode_lossless(cut, length, sixteen, predict, chn)
            case('o18-%s-cut' % name, container(m, samples=cut),
                 all3(['[samples]', 'smp 1 len %d * data %s' % (length, sha(interleave(exp, sixteen)))]))
# a length above the stream's byte count times 4
stream = encode_lossless([[1, 2, 3]], False, False)
rec = smp_record(length=1000, flags=0x2000, csize=len(stream))
m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
case('o18-length-cap', container(m, samples=stream), all3(['[samples]', 'smp 1 len %d *' % (len(stream) * 4)]))


# 19, 20: Vorbis and MP3 streams from the decoder test vectors
def c_array(name):
    text = open(os.path.join(ROOT, 'tests', 'decode', 'decode-vectors.h')).read()
    m = re.search(r'static const unsigned char %s\[\d+\] = \{([^}]*)\}' % name, text)
    return bytes(int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', m.group(1)))


vorbis = c_array('tdv_vorbis_stereo')
mp3_mono = c_array('tdv_cbr_mono')
mp3_stereo = c_array('tdv_vbr_stereo')


def frame_count(stream):
    """the MPEG-2 layer III frames of a stream, each 576 points per channel"""
    rates = (22050, 24000, 16000)
    kbps = (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160)
    pos = n = 0
    while pos + 4 <= len(stream) and stream[pos] == 0xFF:
        h = stream[pos:pos + 4]
        pos += 72 * kbps[h[2] >> 4] * 1000 // rates[(h[2] >> 2) & 3] + ((h[2] >> 1) & 1)
        n += 1
    return n


def it_mp3_length(stream, info, chans, delay, length):
    """the `it` rule of 7.6: the info frame is skipped only when the delay covers it, and
    decodes as one frame of silence otherwise"""
    frames = frame_count(stream)
    points = 576 * chans
    if info and delay >= 2 * points:
        delay -= 2 * points
        frames -= 1
    F = frames * 576
    drop = delay // (2 * chans) if 0 < delay < F * chans * 2 else 0
    return min(F - drop, length)


def without_info_frame(stream):
    """the stream from its second frame: both test streams are MPEG-2 layer III, whose frames are
    72 * bitrate / rate bytes plus padding"""
    rates = (22050, 24000, 16000)
    kbps = (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160)
    h = stream[:4]
    size = 72 * kbps[h[2] >> 4] * 1000 // rates[(h[2] >> 2) & 3] + ((h[2] >> 1) & 1)
    return stream[size:]


# stereo Vorbis; the same stream given as mono (its blocks have the other channel count)
for flags, name, txt in ((0x3000 | 0x400, 'stereo', 'stereo'), (0x3000, 'as-mono', '-')):
    rec = smp_record(length=1000, flags=flags, csize=len(vorbis))
    m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
    case('o19-vorbis-%s' % name, container(m, samples=vorbis), [
        ('it', ['[samples]', 'smp 1 len 1000 * flags %s * data *' % txt]),
        ('bass20', ['[samples]', 'smp 1 len 1000 * flags %s * data *' % ('16bit,stereo' if txt == 'stereo' else '16bit')])])
rec = smp_record(length=1000, flags=0x3000 | 0x400, csize=40)
m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
case('o19-vorbis-unopenable', container(m, samples=vorbis[100:140]),
     all3(['[samples]', 'smp 1 len 1000 * data ' + sha(bytes(2000)), '[info]', 'warning mo3-silenced-samples 1']))
# version 5 shared headers: valid, itself, out of range, longer than the named stream
for idx, H, name in ((1, 16, 'valid'), (0, 16, 'self'), (5, 16, 'range'), (1, 10000, 'long')):
    r1 = smp_record(length=100, flags=0x7000 | 0x400, csize=40, delay=H)
    r2 = smp_record(length=100, flags=0x3000 | 0x400, csize=len(vorbis))
    m = music(hdr=header(nsmp=2), table=[0] * 4, samples=[(b'', b'', r1, idx), (b'', b'', r2, None)], version=5)
    lines = ['[raw]', 'sharedhdr 1 %d' % idx]
    if name == 'long':
        lines += ['[samples]', 'smp 1 len 100 * data ' + sha(bytes(200))]
    case('o19-shared-%s' % name, container(m, version=5, samples=vorbis[:40] + vorbis), all3(lines))

for stream, name, chans in ((mp3_mono, 'mono', 1), (mp3_stereo, 'stereo', 2)):
    for delay in (0, 2210, 60000):
        rec = smp_record(length=100000, flags=0x1000, csize=len(stream), delay=delay)
        m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
        flags = '16bit,stereo' if chans == 2 else '16bit'
        case('o20-mp3-%s-%d' % (name, delay), container(m, samples=stream),
             [('it', ['[samples]', 'smp 1 len %d * flags %s * data *'
                      % (it_mp3_length(stream, True, chans, delay, 100000), flags)]),
              ('bass20', ['[samples]', 'smp 1 len 100000 * flags %s * data *' % flags])])


for stream, name, chans in ((mp3_mono, 'mono', 1), (mp3_stereo, 'stereo', 2)):
    stream = without_info_frame(stream)
    for delay in (0, 2210):
        rec = smp_record(length=100000, flags=0x1000, csize=len(stream), delay=delay)
        m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
        flags = '16bit,stereo' if chans == 2 else '16bit'
        case('o20-mp3-%s-noinfo-%d' % (name, delay), container(m, samples=stream),
             [('it', ['[samples]', 'smp 1 len %d * flags %s * data *'
                      % (it_mp3_length(stream, False, chans, delay, 100000), flags)]),
              ('bass20', ['[samples]', 'smp 1 len 100000 * flags %s * data *' % flags])])
rec = smp_record(length=100, flags=0x1000, csize=len(mp3_mono) + 20)
id3 = b'ID3\x03\x00\x00\x00\x00\x00\x0a' + bytes(10)
m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
case('o20-mp3-id3', container(m, samples=id3 + mp3_mono), all3(['[samples]', 'smp 1 * flags 16bit * data *',
                                                                '[info]', 'warning mo3-silenced-samples 0']))
rec = smp_record(length=100, flags=0x1000, csize=64)
m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
case('o20-not-mp3', container(m, samples=b'hello' + bytes(59)),
     all3(['[samples]', 'smp 1 len 100 * data ' + sha(bytes(100)), '[info]', 'warning mo3-silenced-samples 1']))

# 21: OPL and unsupported compression
regs = bytes(range(1, 13))
for n, txt in ((12, 'adlib ' + regs.hex()), (11, 'adlib -')):
    rec = smp_record(length=4, flags=0x8000, csize=n)
    m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
    case('o21-opl-%d' % n, container(m, samples=regs[:n]), all3(['[samples]', 'smp 1 * %s *' % txt]))
# compression 0 with a stream isn't one of the decoded kinds either
for cmp_ in (0x0000, 0x5000, 0x9000):
    rec = smp_record(length=4, flags=cmp_, csize=4)
    m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
    case('o21-compression-%x' % cmp_, container(m, samples=bytes(4)),
         all3(['[samples]', 'smp 1 len 4 * data ' + sha(bytes(4)), '[info]', 'warning mo3-silenced-samples 1']))

# structure-only: no sample data
rec = smp_record(length=4)
m = music(hdr=header(nsmp=1), table=[0] * 4, samples=[(b'', b'', rec, None)])
case('o22-structure-only', container(m, samples=bytes([1, 2, 3, 4])),
     [('it', ['[samples]', 'smp 1 len 4 * data ' + sha(bytes([1, 2, 3, 4]))]),
      ('it -s', ['[samples]', 'smp 1 len 4 * data -'])])

# ---------------------------------------------------------------------------------------------
# The BASS derivation (SPEC-load-mo3 10), from the raw records

chvol = [65, 10] + [64] * 62
chpan = [127, 200] + [128] * 62
sfx = [3] + [0] * 15
zxx = [0] * 256
zxx[4], zxx[5] = 0x40, 2
for fl, name in ((F_IT | F_NOTXM, 'it'), (0, 'xm')):
    hdr = header(channels=3, orders=2, restart=1, patterns=2, tracks=1, speed=7, tempo=140, flags=fl,
                 gvol=100, pansep=90, svol=-5 & 0xFF, chvol=chvol, chpan=chpan, sfx=sfx, zxx=zxx)
    t = entry(1, [(0, 5), (1, 10), (3, 1), (4, 2), (5, 3), (6, 4), (7, 5)]) + entry(1, [(1, 253)]) + \
        entry(1, [(1, 119)]) + entry(1, [(1, 120)]) + entry(1, [(1, 254), (2, 255)])
    m = music(hdr=hdr, orders=(0, 3), table=[0] * 6, rows=(5, 0), tracks=(t,))
    it = fl & F_IT
    lines = ['[derive bass]', 'flags %08x' % fl, 'level -5', 'nch 3', 'channels 3', 'speed 7', 'tempo 140',
             'globalvol 100', 'separation 90', 'restart 1', 'orders 1', '000 000 000 *',
             'chn 0 %s %d 0 0 0' % ('s' if it else '127', 64), 'chn 1 200 %d 0 0 0' % (10 if it else 64),
             'sfx 0 2', 'sfx 1 -', 'zxx 1 -', 'zxx 2 1 64', 'patterns 2', 'pattern 0 rows 5', '!pattern 1 *',
             '0 0 11 0 3:1 4:2 5:3 6:4', '0 2 11 0 3:1 4:2 5:3 6:4', '1 1 255 0', '2 0 120 0', '!3 0 *',
             '4 0 254 0']
    case('d01-bass-song-%s' % name, container(m), all3(lines))

e0 = envelope(flags=0x25, nodes=30, sus=(1, 2), loop=(3, 4), points=[(i * 3, i - 12) for i in range(25)])
pairs = [(130 if n == 5 else n, {0: 0xFFFF, 1: 0, 2: 5}.get(n, 0)) for n in range(120)]
rec = ins_record(pairs=pairs, envs=[e0, envelope(), envelope(flags=0x10, nodes=2, points=[(0, -32768), (9, 32767)])],
                 vib=(1, 2, 3, 4), fade=1000, gvol=200, pan=300, nna=7, pps=-5, ppc=70, dct=6, dca=5,
                 vswing=150, pswing=300, cutoff=0x85, reso=0x22)
smps = [smp_record(word=0x1234567F, transpose=-3, vol=70, pan=256, gvol=70, vib=(1, 2, 3, 4)),
        smp_record(pan=300)]
for fl, name in ((0, 'xm'), (F_MOD | F_NOTXM, 'mod')):
    m = music(hdr=header(flags=fl, ninst=1, nsmp=2), table=[0] * 4, instruments=[(b'', b'', rec)],
              samples=[(b'', b'', r, None) for r in smps])
    notes = ' '.join(str(5 if n == 5 else n) for n in range(120))
    smpmap = ' '.join(str({0: 0, 1: 1, 2: 0}.get(n, 1)) for n in range(120))
    env0 = 'env 0 flags 25 nodes 25 sus 1 2 loop 3 4 ' + ' '.join('%d:%d' % (i * 3, i - 12) for i in range(25))
    # XM-made files keep only bits 3..7 of the word
    tune = 0x1234567F & 0xF8 if fl == 0 else 0x1234567F
    case('d02-bass-records-%s' % name, container(m), all3([
        '[derive bass]', 'samples 2', 'smp 1 %d -3 64 255 64 1 2 3 4 silent' % tune,
        'smp 2 %d 0 64 -1 64 0 0 0 0 silent' % (8363 & 0xF8 if fl == 0 else 8363), 'instruments 1',
        'ins 1 1000 128 -1 3 2 2 -5 70 100 300 133 34 1 2 3 4 0', 'notes ' + notes, 'samples ' + smpmap,
        env0, 'env 1 flags 00 nodes 0 sus 0 0 loop 0 0', 'env 2 flags 10 nodes 2 sus 0 0 loop 0 0 0:-32768 9:32767']))

# ---------------------------------------------------------------------------------------------
# The IT-rules derivation (SPEC-load-mo3 8): one entry per row on channel 0, each with the
# [derive it] line worked out by hand from 8.1 to 8.3 ("-" for an entry that leaves the cell empty)

def derive_case(name, flags, rows, warnings, orders=(0,)):
    t = b''.join(entry(1, cmds) for cmds, _ in rows)
    m = music(hdr=header(channels=1, tracks=1, flags=flags, orders=len(orders), patterns=2),
              orders=orders, table=[0, 0], rows=(len(rows), 0), tracks=(t,))
    lines = ['[derive it]', 'pattern 0 rows %d *' % len(rows)]
    for i, (cmds, want) in enumerate(rows):
        lines.append(('%d 0 %s' % (i, want)) if want != '-' else ('!%d 0 *' % i))
    lines.append('[info]')
    for key, n in warnings.items():
        lines.append('warning mo3-dropped-%s %d' % (key, n))
    case(name, container(m), all3(lines))
    return lines


derive_case('d03-derive-it', F_IT | F_NOTXM, [
    ([(6, 0x20)], '... 000 g:05 ..'),
    ([(6, 0x21)], '... 000 .. G:21'),
    ([(0x0F, 40), (6, 0x20)], '... 000 v:28 G:20'),
    ([(7, 5)], '... 000 h:05 ..'),
    ([(7, 0x15)], '... 000 .. H:15'),
    ([(6, 0x21), (0x22, 3)], '... 000 .. L:03'),
    ([(7, 0x15), (0x22, 4)], '... 000 .. K:04'),
    ([(0x22, 5)], '... 000 .. D:05'),
    ([(0x0B, 255)], '... 000 p:40 ..'),
    ([(0x0B, 0x80)], '... 000 p:20 ..'),
    ([(0x0B, 0x81)], '... 000 .. X:81'),
    ([(0x10, 0x12)], '... 000 .. C:12'),
    ([(0x12, 0x1F)], '... 000 .. A:1f'),
    ([(0x12, 0x20)], '... 000 .. T:20'),
    ([(0x30, 25)], '... 000 c:05 ..'),
    ([(0x30, 45)], '-'),
    ([(0x31, 3)], '... 000 e:03 ..'),
    ([(0x32, 4)], '... 000 f:04 ..'),
    ([(0x34, 225)], '-'),
    ([(0x1D, 5)], '... 000 .. F:e5'),
    ([(0x11, 0x12)], '... 000 .. F:f2'),
    ([(0x0F, 70)], '... 000 .. !:46'),
    ([(0x18, 3)], '... 000 .. #k:03'),
    ([(0x37, 1)], '-'),
    ([(0x14, 0x30)], '... 000 c:03 ..'),
    ([(0x1F, 4)], '... 000 $:04 ..'),
    ([(0x1B, 0x20)], '... 000 >:02 ..'),
    ([(1, 16), (2, 4)], 'E-1 005 .. ..'),
    ([(0x2B, 0xD0)], '... 000 .. S:d0'),
    ([(3, 7), (0, 0)], '-'),
    ([(3, 7)], '... 000 .. J:07'),
], {'effects': 1, 'volfx': 1, 'notes': 0, 'patterns': 0})

derive_case('d04-derive-s3m', F_S3M | F_NOTXM, [
    ([(0x16, 0x20)], '... 000 .. V:40'),
    ([(0x0B, 0x40)], '... 000 .. X:80'),
    ([(0x0B, 0xA4)], '... 000 .. S:91'),
    ([(0x0B, 0x90)], '... 000 .. X:ff'),
    ([(0x10, 0x12)], '... 000 .. C:0c'),
    ([(1, 48), (0x2B, 0xD0)], '-'),
    ([(2, 1), (0x2B, 0xC0)], '... 002 .. ..'),
    ([(0x0F, 30)], '... 000 v:1e ..'),
    ([(6, 0x20)], '... 000 .. G:20'),
    ([(1, 0)], 'C-1 000 .. ..'),
], {'effects': 0, 'volfx': 0})

derive_case('d05-derive-xm', 0, [
    ([(0x0F, 32)], '... 000 v:20 ..'),
    ([(1, 255), (2, 3)], '=== 000 .. ..'),
    ([(0x10, 0x12)], '... 000 .. C:0c'),
    ([(0x2B, 0x10)], '-'),
    ([(0x34, 225)], '-'),
    ([(0x12, 0x40)], '... 000 .. T:40'),
    ([(1, 110)], '-'),
], {'effects': 1, 'volfx': 1, 'notes': 1})

derive_case('d06-derive-mod', F_MOD | F_NOTXM, [
    ([(0x0F, 32)], '... 000 v:20 ..'),
    ([(0x0C, 0x10)], '... 000 .. O:10'),
    ([(4, 0)], '-'),
    ([(0x12, 0x20)], '... 000 .. A:20'),
    ([(0x14, 0x20)], '-'),
    ([(0x10, 0x12)], '... 000 .. C:0c'),
    ([(0x16, 0x20)], '... 000 .. V:40'),
    ([(1, 0)], 'C-1 000 .. ..'),
], {'effects': 0, 'volfx': 1})

derive_case('d07-derive-mtm', F_NOTXM, [
    ([(0x0D, 0x23)], '... 000 .. D:20'),
    ([(0x0B, 0x40)], '-'),
    ([(0x11, 0x31)], '-'),
    ([(0x11, 0x91)], '... 000 .. Q:01'),
    ([(1, 0)], 'C#1 000 .. ..'),
], {'effects': 0, 'volfx': 0})

# a track cut short inside its last entry: the missing command reads as (0, 0) and clears the J
m = music(hdr=header(channels=1, tracks=1), table=[0], tracks=(entry(1, [(3, 7)]) + bytes([0x12, 3, 7]),))
case('d03-derive-cut', container(m), all3(['[derive it]', '0 0 ... 000 .. J:07', '!1 0 *', '[patterns]',
                                           '0 0 03:07', '1 0 03:07']))

# orders: markers kept for IT, S3M and MTM, every value from 240 a skip for XM and MOD
for fl, line in ((F_IT | F_NOTXM, '000 254 254 255 001 255 *'), (F_NOTXM, '000 254 254 255 001 255 *'),
                 (0, '000 254 254 254 001 255 *'), (F_MOD | F_NOTXM, '000 254 254 254 001 255 *')):
    m = music(hdr=header(flags=fl, orders=5, patterns=2), orders=(0, 240, 254, 255, 1), table=[0] * 8,
              rows=(64, 64))
    case('d08-derive-orders-%s' % TYPE_NAME[fl], container(m), all3(['[derive it]', line]))

# the restart rewrite: XM, MOD and MTM types only, with no further condition
for fl in (0, F_MOD | F_NOTXM, F_NOTXM, F_IT | F_NOTXM, F_S3M | F_NOTXM):
    m = music(hdr=header(channels=1, tracks=1, flags=fl, orders=2, restart=1, patterns=2), orders=(0, 1),
              table=[0, 0], rows=(4, 4), tracks=(b'',))
    want = '3 0 ... 000 .. B:01' if fl in (0, F_MOD | F_NOTXM, F_NOTXM) else '!3 0 *'
    case('d10-derive-restart-%s' % TYPE_NAME[fl], container(m), all3(['[derive it]', 'pattern 1 rows 4 *', want]))

# patterns from 240 on aren't derived
m = music(hdr=header(channels=1, tracks=1, patterns=242), table=[0] * 242, rows=[1] * 242,
          tracks=(entry(1, [(1, 0)]),))
case('d09-derive-240', container(m), all3(['[derive it]', 'pattern 239 rows 1 *', '!pattern 240 *',
                                           '[info]', 'warning mo3-dropped-patterns 2']))

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.mo3'), 'wb') as fh:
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
