# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Writes the synthetic IT test files of TESTPLAN-song-loaders 5.3 into tests/song/vectors/it/:
# for each case NAME, NAME.it and NAME.expect, plus MANIFEST with every file's SHA-256.
#
#   python3 tools/gen-it-vectors.py tests/song/vectors/it
#
# Each file is a minimal IT file built from the layout in ITTECH.TXT with one change. The
# expected lines are worked out here from SPEC-load-it and SPEC-song, independently of the C
# code: the edge records, BASS tunes and levels, compressed sample data (through an encoder
# written from SPEC-load-it 7) and the compatibility flags are computed in Python.
#
# An .expect file is a list of blocks. "@ RULESET" (it, bass20 or bass18, with "-s" for a
# structure-only import) starts a block; "[section]" picks a dump section; every other line is
# a pattern, with "*" matching any run of characters, that has to match a line of that
# section. A pattern starting with "!" must match no line of it.

import hashlib
import math
import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else 'tests/song/vectors/it'

EMPTY_SHA = hashlib.sha256(b'').hexdigest()


def u8(v):
    return struct.pack('<B', v & 0xFF)


def u16(v):
    return struct.pack('<H', v & 0xFFFF)


def u32(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def sha(b):
    return hashlib.sha256(b).hexdigest()


def f32(x):
    return struct.unpack('<f', struct.pack('<f', x))[0]


# ---------------------------------------------------------------------------------------------
# Building blocks

def sample_header(name=b'', filename=b'', gvl=64, flg=0, vol=64, cvt=1, dfp=32, length=0,
                  loopbeg=0, loopend=0, c5=8363, susbeg=0, susend=0, ptr=0, vis=0, vid=0, vir=0,
                  vit=0, ident=b'IMPS'):
    h = ident + filename.ljust(12, b'\0')[:12] + b'\0' + u8(gvl) + u8(flg) + u8(vol)
    h += name.ljust(26, b'\0')[:26] + u8(cvt) + u8(dfp)
    h += u32(length) + u32(loopbeg) + u32(loopend) + u32(c5) + u32(susbeg) + u32(susend)
    h += u32(ptr) + u8(vis) + u8(vid) + u8(vir) + u8(vit)
    assert len(h) == 80
    return h


def envelope(flg=0, num=2, lpb=0, lpe=0, slb=0, sle=0, nodes=((64, 0), (64, 100))):
    e = u8(flg) + u8(num) + u8(lpb) + u8(lpe) + u8(slb) + u8(sle)
    for i in range(25):
        v, t = nodes[i] if i < len(nodes) else (0, 0)
        e += struct.pack('<b', v) + u16(t)
    e += b'\0'
    assert len(e) == 82
    return e


def instrument_new(name=b'', filename=b'', nna=0, dct=0, dca=0, fadeout=0, pps=0, ppc=60,
                   gbv=128, dfp=32 | 128, rv=0, rp=0, nos=0, ifc=0, ifr=0, mch=0, mpr=0, bank=0,
                   notemap=None, envs=None, ident=b'IMPI'):
    h = ident + filename.ljust(12, b'\0')[:12] + b'\0' + u8(nna) + u8(dct) + u8(dca)
    h += u16(fadeout) + struct.pack('<b', pps) + u8(ppc) + u8(gbv) + u8(dfp) + u8(rv) + u8(rp)
    h += u16(0x0214) + u8(nos) + b'\0' + name.ljust(26, b'\0')[:26]
    h += u8(ifc) + u8(ifr) + u8(mch) + u8(mpr) + u16(bank)
    assert len(h) == 64
    if notemap is None:
        notemap = [(n, 1) for n in range(120)]
    for n, s in notemap:
        h += u8(n) + u8(s)
    if envs is None:
        envs = [envelope(), envelope(nodes=((0, 0), (0, 100))), envelope(nodes=((0, 0), (0, 100)))]
    for e in envs:
        h += e
    h += b'\0' * 4
    assert len(h) == 554
    return h


def instrument_old(name=b'', filename=b'', flg=0, vls=0, vle=0, sls=0, sle=0, fadeout=0, nna=0,
                   dnc=0, notemap=None, nodes=b''):
    h = b'IMPI' + filename.ljust(12, b'\0')[:12] + b'\0' + u8(flg) + u8(vls) + u8(vle)
    h += u8(sls) + u8(sle) + b'\0\0' + u16(fadeout) + u8(nna) + u8(dnc) + u16(0x0100) + u8(0)
    h += b'\0' + name.ljust(26, b'\0')[:26] + b'\0' * 6
    assert len(h) == 64
    if notemap is None:
        notemap = [(n, 1) for n in range(120)]
    for n, s in notemap:
        h += u8(n) + u8(s)
    h += b'\0' * 200
    h += nodes.ljust(50, b'\xff')[:50]
    h += b'\0' * (554 - len(h))
    return h


def pack_rows(rows):
    """rows: list of lists of entries (ch, dict with note, ins, vol, fx, param). Every entry is
    written with a fresh mask and no copy bits."""
    out = b''
    for row in rows:
        for ch, e in row:
            mask = 0
            body = b''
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
    return out


def pattern(rows, packed=None, nrows=None):
    if packed is None:
        packed = pack_rows(rows)
    if nrows is None:
        nrows = len(rows)
    return u16(len(packed)) + u16(nrows) + b'\0' * 4 + packed


def build(name=b'test', hilight=(4, 16), orders=(0,), ordnum=None, ins=(), smp=(), pat=(),
          insnum=None, smpnum=None, patnum=None, cwtv=0x0214, cmwt=0x0214, flags=0x09, special=0,
          gv=128, mv=48, is_=6, it=125, sep=128, pwd=0, message=None, msglen=None, msgoff=None,
          reserved=0, chnpan=None, chnvol=None, after_tables=b'', modu=True, ins_off=None,
          smp_off=None, pat_off=None, tail=b''):
    """smp: list of (header_kwargs, data bytes). Returns the file bytes."""
    orders = bytes(orders)
    ordnum = len(orders) if ordnum is None else ordnum
    insnum = len(ins) if insnum is None else insnum
    smpnum = len(smp) if smpnum is None else smpnum
    patnum = len(pat) if patnum is None else patnum
    chnpan = chnpan or [32] * 64
    chnvol = chnvol or [64] * 64
    pos = 192 + len(orders) + 4 * (insnum + smpnum + patnum)
    if not after_tables and modu and not (special & 2):
        after_tables = b'\0\0\0\0'   # what the BeroTracker check reads
    pos += len(after_tables)
    body = b''
    if message is not None:
        msgoff = pos if msgoff is None else msgoff
        msglen = len(message) if msglen is None else msglen
        special |= 1
        body += message
    ioff = []
    for i in ins:
        ioff.append(pos + len(body))
        body += i
    shdr = []
    for s in smp:
        shdr.append(pos + len(body))
        body += b'\0' * 80
    sptr = []
    for s in smp:
        sptr.append(pos + len(body))
        body += s[1]
    for k, s in enumerate(smp):
        kw = dict(s[0])
        kw.setdefault('ptr', sptr[k])
        h = sample_header(**kw)
        o = shdr[k] - pos
        body = body[:o] + h + body[o + 80:]
    poff = []
    for p in pat:
        poff.append(pos + len(body) if p is not None else 0)
        if p is not None:
            body += p
    ioff = list(ins_off) if ins_off is not None else ioff
    soff = list(smp_off) if smp_off is not None else shdr
    poff = list(pat_off) if pat_off is not None else poff
    ioff += [0] * (insnum - len(ioff))
    soff += [0] * (smpnum - len(soff))
    poff += [0] * (patnum - len(poff))
    h = b'IMPM' + name.ljust(26, b'\0')[:26] + bytes(hilight)
    h += u16(ordnum) + u16(insnum) + u16(smpnum) + u16(patnum) + u16(cwtv) + u16(cmwt)
    h += u16(flags) + u16(special)
    h += bytes([gv, mv, is_, it, sep, pwd]) + u16(msglen or 0) + u32(msgoff or 0) + u32(reserved)
    h += bytes(chnpan) + bytes(chnvol)
    assert len(h) == 192
    h += orders
    for o in ioff[:insnum] + soff[:smpnum] + poff[:patnum]:
        h += u32(o)
    return h + after_tables + body + tail


# ---------------------------------------------------------------------------------------------
# Expected values

def it_points_hash(points, bits):
    if bits == 16:
        return sha(b''.join(struct.pack('<h', p) for p in points))
    return sha(bytes(p & 0xFF for p in points))


def data_line(n, length, flags, data_hash, extra='*'):
    return 'smp %d len %d * flags %s * data %s' % (n, length, flags, data_hash)


def edge_it(points, ch, bits, length, loop, sus):
    """loop and sus: None or (start, end, pingpong). Returns the [edge it] line."""
    def frame(i):
        return points[i * ch:(i + 1) * ch]

    def enc(frames):
        b = b''
        for fr in frames:
            for p in fr:
                b += struct.pack('<h', p) if bits == 16 else struct.pack('<b', p)
        return sha(b)

    def block(start, end, pp):
        n = end - start
        out = []
        for k in range(64):
            off = k - 31
            if not pp:
                j = (n - 1 + off) % n
            else:
                m = abs(off) % (2 * n - 1)
                j = n - 1 - m if m < n else m - n
            out.append(frame(start + j))
        return enc(out)

    before = enc([frame(0)] * 16)
    after = enc([frame(length - 1)] * 16)
    lh = block(*loop) if loop else '-'
    sh = block(*sus) if sus else '-'
    return 'before %s after %s loop %s sus %s' % (before, after, lh, sh)


def edge_bass(points, ch, bits, length, loop, sus, xm=False):
    def w(i, c):
        p = points[i * ch + c]
        return p if bits == 16 else p * 256

    def tdiv(a, b):
        q = abs(a) // abs(b)
        return q if (a >= 0) == (b >= 0) else -q

    ov = []
    for c in range(ch):
        if loop and (loop[1] == length or not sus):
            s, e, pp = loop
            if not pp:
                src = s
            else:
                src = ((e - 1) if xm else (e - 2)) & 0xFFFFFFFF
                if src > e:
                    src = s
            ov.append((e, c, w(src, c)))
            if e < length:
                ov.append((length, c, 0))
        elif sus and sus[1] == length:
            src = length - 1 if sus[2] else sus[0]
            ov.append((length, c, w(src, c)))
        else:
            ov.append((length, c, 0))
            if not loop:
                k = abs(tdiv(w(length - 1, c), 512))
                if 1 < k < length:
                    for j in range(1, k):
                        ov.append((length - j, c, tdiv(w(length - j, c) * j, k)))
    ov.sort(key=lambda t: (t[0], t[1]))
    # TESTPLAN 3.11: for an 8-bit sample without a loop L, an override below the length that
    # equals the widened data point isn't printed
    if bits == 8 and not loop:
        ov = [t for t in ov if not (t[0] < length and t[2] == w(t[0], t[1]))]
    return ' '.join('%d:%d:%d' % t for t in ov)


def bass_tune(c, rs):
    # 2.x has no tune for one with the top bit set (SPEC-load-it 11.5)
    if c == 0 or (rs != 'bass18' and c >= 1 << 31):
        return 0
    if rs == 'bass18':
        a, b = 1536.0 / math.log(2.0), 1.0 / 8363.0
    else:
        a, b = f32(1536.0 / math.log(2.0)), f32(1.0 / 8363.0)
    y = a * math.log(c * b) - 1408.0
    y = y + 0.55 if y >= 0 else y - 0.55
    return int(y)


def bass_level(m):
    if m < 52:
        return m - 52
    return int(math.log(m - 51) * f32(6.4516129))


COMPAT = [(0x079A, 'kPeriodsAreHertz'), (0x0970, 'kITShortSampleRetrig'),
          (0x1087, 'kITDoNotOverrideChannelPan'), (0x1087, 'kITPanningReset'),
          (0x113E, 'kITPitchPanSeparation'), (0x11F2, 'kITEmptyNoteMapSlot'),
          (0x11F2, 'kITPortamentoSwapResetsPos'), (0x11F2, 'kITMultiSampleInstrumentNumber'),
          (0x132B, 'kITInitialNoteMemory'), (0x1409, 'kITDCTBehaviour'),
          (0x140B, 'kITSampleAndHoldPanbrello'), (0x140B, 'kITPortaNoNote'),
          (0x140E, 'kITFirstTickHandling'), (0x140E, 'kITMultiSampleInstrumentNumber'),
          (0x1499, 'kITPanbrelloHold'), (0x14D9, 'kITNoSustainOnPortamento'),
          (0x14D9, 'kITEmptyNoteMapSlotIgnoreCell'), (0x14E8, 'kITOffsetWithInstrNumber'),
          (0x1573, 'kITDoublePortamentoSlides'), (0x15CA, 'kITCarryAfterNoteOff'),
          (0x17CA, 'kITCompatGxxCarryPortaWithIns')]
COMPAT_ORDER = ['kPeriodsAreHertz', 'kITShortSampleRetrig', 'kITDoNotOverrideChannelPan',
                'kITPanningReset', 'kITPitchPanSeparation', 'kITEmptyNoteMapSlot',
                'kITPortamentoSwapResetsPos', 'kITInitialNoteMemory', 'kITDCTBehaviour',
                'kITSampleAndHoldPanbrello', 'kITPortaNoNote', 'kITFirstTickHandling',
                'kITMultiSampleInstrumentNumber', 'kITPanbrelloHold',
                'kITNoSustainOnPortamento', 'kITEmptyNoteMapSlotIgnoreCell',
                'kITOffsetWithInstrNumber', 'kITDoublePortamentoSlides', 'kITCarryAfterNoteOff',
                'kITCompatGxxCarryPortaWithIns']


def bass_flags(hflags, dmo=False):
    """The BASS format flag word of SPEC-load-it 11.1, in SPEC-song appendix A's bits"""
    f = 0x0100 | 0x0008                    # IT, not XM
    if hflags & 8:
        f |= 0x0001                        # linear slides
    if hflags & 4:
        f |= 0x0200                        # instruments
    if not hflags & 0x20:
        f |= 0x0400                        # Gxx shares E/F memory
    if not hflags & 0x10:
        f |= 0x0800                        # IT new effects
    if hflags & 0x1000:
        f |= 0x200000                      # extended filter range
    if dmo:
        f |= 0x100000 | 0x10000            # plugins, ModPlug
    return f


def compat_lines(v):
    cleared = {name for t, name in COMPAT if t >= v}
    return ['%s %d' % (n, 0 if n in cleared else 1) for n in COMPAT_ORDER]


# ---------------------------------------------------------------------------------------------
# IT 2.14 / 2.15 encoder, from SPEC-load-it 7. It moves to the narrowest width a delta fits
# when the current width doesn't fit or is 2 or more wider, and writes the width changes the
# decoder's rules define.

class Bits:
    def __init__(self):
        self.bytes = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, v, w):
        for i in range(w):
            self.acc |= ((v >> i) & 1) << self.n
            self.n += 1
            if self.n == 8:
                self.bytes.append(self.acc)
                self.acc = 0
                self.n = 0

    def flush(self):
        if self.n:
            self.bytes.append(self.acc)
            self.acc = 0
            self.n = 0
        return bytes(self.bytes)


def fits(d, w, sixteen):
    """Can delta d (signed) be written at width w as a delta, not a width change?"""
    maxw = 17 if sixteen else 9
    full = 16 if sixteen else 8
    if w == maxw:
        return -(1 << (full - 1)) <= d < (1 << (full - 1))
    if w < full:
        lo, hi = -(1 << (w - 1)), (1 << (w - 1)) - 1
        if not lo <= d <= hi:
            return False
        v = d & ((1 << w) - 1)
    else:
        if not -(1 << (full - 1)) <= d < (1 << (full - 1)):
            return False
        v = d & ((1 << w) - 1)
    if w <= 6:
        return v != 1 << (w - 1)
    b = ((0xFFFF >> (17 - w)) - 8) if sixteen else ((0xFF >> (9 - w)) - 4)
    span = 16 if sixteen else 8
    return not (b < v <= b + span)


def change(bits, w, t, sixteen):
    """Writes a change from width w to t"""
    maxw = 17 if sixteen else 9
    x = t if t < w else t - 1
    if w <= 6:
        bits.put(1 << (w - 1), w)
        bits.put(x - 1, 4 if sixteen else 3)
    elif w < maxw:
        b = ((0xFFFF >> (17 - w)) - 8) if sixteen else ((0xFF >> (9 - w)) - 4)
        bits.put(b + x, w)
    else:
        bits.put((1 << (maxw - 1)) | (t - 1), maxw)


def encode_channel(points, sixteen, it215):
    maxw = 17 if sixteen else 9
    mask = 0xFFFF if sixteen else 0xFF
    blk = 0x4000 if sixteen else 0x8000
    out = b''
    for start in range(0, len(points), blk):
        chunk = points[start:start + blk]
        bits = Bits()
        w = maxw
        d1 = d2 = 0
        for p in chunk:
            target = p & mask
            if it215:
                nd1 = (target - d2) & mask
                delta = (nd1 - d1) & mask
            else:
                delta = (target - d1) & mask
            sd = delta - (mask + 1) if delta > mask >> 1 else delta
            t = next(t for t in range(1, maxw + 1) if fits(sd, t, sixteen))
            if not fits(sd, w, sixteen) or t < w - 1:
                change(bits, w, t, sixteen)
                w = t
            # at the widest width the top bit marks a width change, so the delta is only its
            # low 8 or 16 bits
            bits.put(sd & (mask if w == maxw else (1 << w) - 1), w)
            d1 = (d1 + delta) & mask
            d2 = (d2 + d1) & mask
        data = bits.flush()
        out += u16(len(data)) + data
    return out


# ---------------------------------------------------------------------------------------------
# Cases

cases = []


def case(name, data, blocks):
    cases.append((name, data, blocks))


def it_only(lines):
    return [('it', lines)]


# an untouched record: SPEC-song 8.1's defaults, with the importing format as its origin
SMP_DEFAULT = 'smp %d len 0 loop 0 0 sus 0 0 tune hz:8363 vol 256 rawvol 64 gvol 64 pan 0 rawpan 0 flags - vib sine 0 0 0 adlib - origin it data -'

# 1
case('h01-short', b'IMPM' + b'\0' * 187, it_only(['[load]', 'result unsupported']))
case('h01-badid', b'IMPX' + b'\0' * 188, it_only(['[load]', 'result unsupported']))

# 2
case('h02-patnum241', build(pat=(), patnum=241), it_only(['[load]', 'result format-error']))
case('h02-237', build(insnum=237, smpnum=237, flags=0x0D),
     it_only(['[samples]', 'count 237', SMP_DEFAULT % 237, '[instruments]', 'count 237',
              'ins 237 absent', '[info]', 'warning limit-ignored 0']))
case('h02-300', build(insnum=300, smpnum=300, flags=0x0D),
     it_only(['[samples]', 'count 255', '!smp 256 *', '[instruments]', 'count 255',
              '[info]', 'warning it-copy-unset 0', 'warning limit-ignored 90']))

# 3
case('h03-name-nul', build(name=b'ab\0cd'), it_only(['[text]', 'title "ab cd"']))

# 4
case('h04-clamps', build(gv=200, mv=200, is_=0, it=10, sep=255),
     [('it', ['[song]', 'speed 6', 'tempo 31', 'globalvol 128', 'mixvol 128', 'raw 0 10 200 200',
              'pansep 255', '[derive bass]', 'level %d' % bass_level(128), 'speed 0', 'tempo 10',
              'globalvol 200', 'separation 255'])])

# 5
pans = [0x80 + 32, 100, 0x80 + 100, 70] + [32] * 60
vols = [80] + [64] * 63
case('h05-channels', build(chnpan=pans, chnvol=vols),
     [('it', ['[channels]', '0 128 64 mute 160 80 0', '1 128 64 surround 100 64 0',
              '2 128 64 mute,surround 228 64 0', '3 256 64 - 70 64 0',
              '[derive bass]', 'chn 0 128 64 0 1 0', 'chn 1 s 64 0 0 0', 'chn 2 s 64 0 1 0',
              'chn 3 255 64 0 0 0'])])

# 6: the file ends inside the order list
f = build(orders=list(range(1, 11)), insnum=1, smpnum=1, patnum=1)[:192 + 5]
case('h06-short-orders', f,
     it_only(['[orders]', 'length 10', '001 002 003 004 005 000 000 000 000 000 255 255 255 255 255 255',
              '[samples]', 'count 1', SMP_DEFAULT % 1, '[instruments]', 'ins 1 absent',
              '[patterns]', '!pattern *']))

# 7: OrdNum 257, 258 and 300
pa = pattern([[]] * 32)
pb = pattern([[]] * 48)
f = build(orders=[0] * 256 + [255], pat=[pb])
case('h07-ordnum257', f, it_only(['[orders]', 'length 256', '[patterns]', 'pattern 0 rows 48 *']))
# 258: the tables are read 2 bytes early, so the pattern offset comes out past the end and the
# pattern is read from where the reader stands after the BeroTracker read
orders = [0] * 258
real = 192 + 258 + 4
head = build(orders=orders, pat=[None], pat_off=[0])
f = bytearray(head[:192 + 258])
p_b_off = real + 2 + len(pa)
f += u32(p_b_off)                  # real table: pattern 0 at B
f += b'\0\0'                       # A starts where the reader stands after the misread table and MODU read
f += pa + pb
case('h07-ordnum258', bytes(f), it_only(['[orders]', 'length 256', '[patterns]', 'pattern 0 rows 32 *']))
# 300: the reader moves to offset 1, the tables come from the header's own bytes, and the
# pattern header is read at offset 9 (name bytes 5..)
name = b'ABCDE' + b'\x00\x00' + b'\x10\x00' + b'\x00' * 17
f = build(name=name, orders=[0] * 300, pat=[pb])
case('h07-ordnum300', f, it_only(['[orders]', 'length 256', '[patterns]', 'pattern 0 rows 16 width 0 *']))

# 8: history
smp1 = ({'name': b'one'}, b'')
f = build(special=2, after_tables=u16(100), smp=[smp1])
case('h08-history-overlap', f, it_only(['[info]', '!history *', '[samples]', 'count 1',
                                        'smp 1 * origin it data -']))
hist = u16(2) + u16(0x4A21) + u16(0x6000) + u32(1234) + u16(0) + u16(0) + u32(99)
f = build(special=2, after_tables=hist, smp=[smp1])
case('h08-history', f, it_only(['[info]', 'history 0 4a21 6000 000004d2', 'history 1 0000 0000 00000063',
                                '!history 2 *']))

# 9: zero offsets and offsets past the end
f = build(ins=[instrument_new(name=b'first')], smp=[smp1], pat=[pattern([[(0, {'note': 60})]] + [[]] * 63)],
          insnum=2, smpnum=2, patnum=2, ins_off=[0, 0], smp_off=[0, 0], pat_off=[0, 0], flags=0x0D)
case('h09-zero-offsets', f, it_only(['[instruments]', 'ins 1 absent', 'ins 2 absent',
                                     '[samples]', SMP_DEFAULT % 1, SMP_DEFAULT % 2,
                                     '[patterns]', '!pattern *']))
i1 = instrument_new(name=b'first')
i2 = instrument_new(name=b'second')
s1h = sample_header(name=b'smp one')
s2h = sample_header(name=b'smp two')
p0 = pattern([[(0, {'note': 60})]] + [[]] * 3)
p1 = pattern([[(1, {'note': 62})]] + [[]] * 5)
base = 192 + 1 + 4 * 6 + 4
blob = i1 + i2 + s1h + s2h + p0 + p1
offs = [base, 0x7FFFFFF0, base + 1108, 0x7FFFFFF0, base + 1108 + 160, 0x7FFFFFF0]
h = build(insnum=2, smpnum=2, patnum=2, ins_off=offs[0:2], smp_off=offs[2:4], pat_off=offs[4:6],
          flags=0x0D)
case('h09-past-end', h + blob,
     it_only(['[instruments]', 'ins 2 fade *', '[text]', 'ins 1 "first" ""', 'ins 2 "second" ""',
              'smp 1 "smp one" ""', 'smp 2 "smp two" ""', '[patterns]', 'pattern 0 rows 4 *',
              'pattern 1 rows 6 *', '0 1 D-5 000 .. .. .. ..']))

# 10..13: the MIDI table
def macro_table(edits=None):
    t = bytearray(4896)

    def put(slot, text):
        t[slot * 32:slot * 32 + 32] = text.ljust(32, b'\0')[:32]
    put(0, b'FF')
    put(1, b'FC')
    put(3, b'9c n v')
    put(4, b'9c n 0')
    put(8, b'Cc p')
    put(9, b'F0F000z')
    for i in range(16):
        put(25 + i, b'F0F001%02x' % (i * 8))
    for slot, text in (edits or {}).items():
        put(slot, text)
    return bytes(t)


DEFAULT_START = 'start ' + '4646' + '00' * 30
custom = macro_table({0: b'FA'})
CUSTOM_START = 'start ' + '4641' + '00' * 30
f = build(special=8, after_tables=custom[:4895], modu=False)
case('h10-midi-short', f, it_only(['[midi]', DEFAULT_START, '[profile]', 'itmacro it']))
f = build(special=8, cwtv=0x213, cmwt=0x213, after_tables=custom + b'MODU')
case('h11-old-midi', f, [('it', ['[midi]', 'start ' + '00' * 32, 'z80 ' + '00' * 32,
                                 '[song]', 'flags linear']),
                         ('bass20', ['[midi]', DEFAULT_START, '[profile]', 'itmacro default'])])
f = build(flags=0x89, special=0)
case('h12-flag7-only', f, it_only(['[song]', 'flags linear,embedmidi', '[midi]', DEFAULT_START]))
f = build(flags=0x09, special=8, after_tables=custom + b'\0\0\0\0')
case('h12-special3-only', f, [('it', ['[song]', 'flags linear', '[midi]', CUSTOM_START,
                                      '[profile]', 'itmacro it']),
                              ('bass20', ['[midi]', DEFAULT_START, '[profile]', 'itmacro default'])])

# 14: the BASS macro parse
t = macro_table({9: b'F0F001z', 10: b'F0F0', 11: b'F0F0 0x1', 25: b'F0F00205', 26: b'F0F001',
                 27: b'F0F00080'})
f = build(special=10, after_tables=u16(0) + t)
case('h14-macro-parse', f, [('bass20', ['[profile]', 'itmacro bass', '[derive bass]', 'sfx 0 1',
                                        'sfx 1 0', 'sfx 2 1', 'sfx 3 -', 'zxx 0 2 0', 'zxx 1 1 8',
                                        'zxx 2 1 16', 'zxx 3 1 24', 'zxx 16 -']),
                            ('it', ['[profile]', 'itmacro it'])])

# 15: DMO chunks. Only the numbers of the nine DirectX effects count (SPEC-load-it 11.3).
DMO_IDS = (0xEFE6629C, 0xEF011F79, 0xEF114C90, 0xEF3E932C, 0xEFCA3D92, 0xDAFD8210, 0xEF985E71, 0x120CED89, 0x87FC0268)
for i, n in enumerate(DMO_IDS):
    f = build(after_tables=u16(0) + b'FX00' + u32(8) + b'OMXD' + u32(n))
    case('h15-dmo-id-%d' % i, f, [('bass20', ['[profile]', 'itdmo 1', '[derive bass]',
                                              'flags %08x' % bass_flags(0x09, dmo=True)]),
                                  ('it', ['[profile]', 'itdmo 0'])])
chunks = b'FX00' + u32(8) + b'OMXD\0\0\0\0'
f = build(after_tables=u16(0) + chunks)
case('h15-dmo', f, [('bass20', ['[profile]', 'itdmo 0', '[derive bass]',
                               'flags %08x' % bass_flags(0x09)]),
                    ('it', ['[profile]', 'itdmo 0'])])
chunks = b'CNAM' + u32(4) + b'abcd' + b'XXXX' + u32(0) + b'FX01' + u32(8) + b'OMXD' + u32(DMO_IDS[0])
f = build(after_tables=u16(0) + chunks)
case('h15-dmo-unreached', f, [('bass20', ['[profile]', 'itdmo 0'])])

# 16: the message
f = build(message=b'hello', msglen=6)
case('h16-message-past-end', f, it_only(['[text]', 'message 0 %s' % EMPTY_SHA]))
msg = (b'line one\rline two\n' * 600)[:9000]
f = build(message=msg)
conv = msg[:8000].replace(b'\r', b'\n')
case('h16-message-9000', f, it_only(['[text]', 'message 8000 %s' % sha(conv)]))

# 17: BeroTracker
f = build(cwtv=0x1050, after_tables=b'MODU')
case('h17-modu', f, it_only(['[compat]'] + compat_lines(0x10000)))
f = build(cwtv=0x1050)
case('h17-no-modu', f, it_only(['[compat]'] + compat_lines(0x050)))

# 18..22: instruments, new layout
ins = [instrument_new(name=b'i%d' % k, nna=7, dct=5, dca=4, pps=-40, ppc=130, gbv=200, dfp=0x80 + 70,
                      rv=120, rp=80, mch=m, mpr=33, bank=0x1234) for k, m in enumerate([0, 5, 16, 17])]
f = build(ins=ins, flags=0x0D, cmwt=0x214)
lines = ['[instruments]', 'count 4']
for k, mask in enumerate([0, 16, 32768, 65553]):
    lines.append('ins %d fade 0 gvol 128 pan 256 setpan n nna 3 dct 1 dca 1 pps -32 ppc 119 vswing 100 '
                 'pswing 64 ifc 0 ifr 0 midi %d prog 33 bank 4660 layout new mute -' % (k + 1, mask))
case('h18-instrument-fields', f, it_only(lines))

vol = envelope(flg=1, num=30, lpb=40, lpe=39, slb=3, sle=1,
               nodes=[(10 + i, 5 + 10 * i) for i in range(25)])
pan = envelope(flg=3, num=0, nodes=((-40, 5), (40, 20)))
pit = envelope(flg=0x81, num=2, nodes=((0, 0), (0, 10)))
f = build(ins=[instrument_new(envs=[vol, pan, pit])], flags=0x0D)
vnodes = ' '.join('%d:%d' % (0 if i == 0 else 5 + 10 * i, 10 + i) for i in range(25))
case('h19-envelopes', f, it_only(['[instruments]',
                                  'volenv flags on nodes 25 loop 25 25 sus 3 3 ' + vnodes,
                                  'panenv flags on,loop nodes 2 loop 0 0 sus 0 0 0:0 20:64',
                                  'pitchenv flags on,filter nodes 2 loop 0 0 sus 0 0 0:32 10:32']))
nm = [(n, 1) for n in range(120)]
nm[3] = (120, 200)
nm[4] = (255, 1)
f = build(ins=[instrument_new(notemap=nm)], flags=0x0D)
case('h21-notemap', f, it_only(['[instruments]', 'notemap 00 01 02 03 04 05 *', 'smpmap 0001 0001 0001 00c8 0001 *']))

f = build(ins=[instrument_new(name=b'x')], flags=0x0D)
f = f[:len(f) - 554 + 40]
case('h22-header-short', f, it_only(['[instruments]', 'ins 1 fade 0 gvol 128 pan 128 setpan n nna 0 dct 0 dca 0 pps 0 ppc 60 *',
                                     '[text]', 'ins 1 "" ""']))
f = build(ins=[instrument_new(name=b'x', ident=b'IMPX')], flags=0x0D)
case('h22-wrong-id', f, it_only(['[instruments]', 'ins 1 fade 0 gvol 128 pan 128 setpan n *']))
nm = [(119 - n, 2) for n in range(120)]
f = build(ins=[instrument_new(name=b'x', notemap=nm, envs=[envelope(flg=1), envelope(), envelope()])],
          flags=0x0D)
f = f[:len(f) - 554 + 64 + 100 + 1]
expmap = ' '.join('%02x' % (119 - n if n < 50 else n) for n in range(120))
case('h22-notemap-short', f, it_only(['[instruments]', 'ins 1 * setpan n *', 'notemap ' + expmap,
                                      'volenv flags - nodes 2 loop 0 0 sus 0 0 0:64 100:64']))

# 23: old layout
nodes0 = b'\xff\x00'
nodes7 = b''.join(bytes([i * 3, 70 + i]) for i in range(7)) + b'\xff\x00'
nodes25 = b''.join(bytes([i, i * 10]) for i in range(25))
olds = [instrument_old(name=b'o0', flg=7, vls=30, vle=40, sls=1, sle=2, fadeout=10, nna=5, dnc=1, nodes=nodes0),
        instrument_old(name=b'o7', flg=1, fadeout=10, nodes=nodes7),
        instrument_old(name=b'o25', flg=0, nodes=nodes25)]
f = build(ins=olds, cmwt=0x100, cwtv=0x100, flags=0x0D)
n7 = ' '.join('%d:%d' % (i * 3, 70 + i) for i in range(7))
n25 = ' '.join('%d:%d' % (i, (i * 10) & 0xFF) for i in range(25))
case('h23-old-layout', f, [('it', ['[instruments]',
                                   'ins 1 fade 640 gvol 128 pan 128 setpan n nna 1 dct 1 dca 0 pps 0 ppc 61 * layout old mute -',
                                   'volenv flags on,loop,sus nodes 0 loop 30 40 sus 1 2',
                                   'ins 2 fade 640 * nna 0 dct 0 dca 0 *',
                                   'volenv flags on nodes 7 loop 0 0 sus 0 0 ' + n7,
                                   'volenv flags - nodes 25 loop 0 0 sus 0 0 ' + n25]),
                           # an NNA above 3 is a cut there (SPEC-load-it 11.6)
                           ('bass20', ['[derive bass]', 'ins 1 320 128 -1 0 1 0 0 61 0 0 0 0 0 0 0 0 0'])])
# DNC is the duplicate check, and one above 3 is none. The IT rules have "note" for all but 0.
f = build(ins=[instrument_old(nna=n, dnc=n, nodes=nodes0) for n in range(6)], cmwt=0x100, cwtv=0x100, flags=0x0D)
case('h23-old-layout-checks', f, [
    ('it', ['[instruments]'] + ['ins %d * nna %d dct %d dca 0 *' % (n + 1, n & 3, n > 0) for n in range(6)]),
    ('bass20', ['[derive bass]'] + ['ins %d 0 128 -1 %d %d 0 0 61 0 0 0 0 0 0 0 0 0'
                                    % (n + 1, n if n < 4 else 0, n if n < 4 else 0) for n in range(6)])])

# 24..33: samples
def s8(points):
    return bytes(p & 0xFF for p in points)


def s16(points):
    return b''.join(struct.pack('<h', p) for p in points)


pts = [0, 10, -20, 30, 127, -128, 5, 6]
f = build(cwtv=0x213, cmwt=0x214, smp=[({'flg': 1 | 4, 'length': 8, 'cvt': 1}, s8(pts) + s8(pts))])
case('h24-stereo-old', f, it_only(['[samples]', data_line(1, 8, '-', it_points_hash(pts, 8))]))
inter = [p for pair in zip(pts, pts[::-1]) for p in pair]
f = build(cwtv=0x214, smp=[({'flg': 1 | 4, 'length': 8, 'cvt': 1}, s8(pts) + s8(pts[::-1]))])
case('h24-stereo', f, it_only(['[samples]', data_line(1, 8, 'stereo', it_points_hash(inter, 8))]))

f = build(smp=[({'vol': 255, 'gvl': 255, 'dfp': 0xFF, 'vit': 7, 'vir': 9, 'vid': 8, 'vis': 7}, b'')])
case('h25-sample-fields', f, it_only(['[samples]',
                                      'smp 1 len 0 loop 0 0 sus 0 0 tune hz:8363 vol 1020 rawvol 255 gvol 255 pan 508 rawpan 255 flags pan vib random 9 8 7 adlib - origin it data -']))
f = build(smp=[({'flg': 0x10 | 0x40, 'length': 100, 'loopbeg': 10, 'loopend': 90}, b'')])
case('h26-no-data', f, it_only(['[samples]', 'smp 1 len 0 loop 10 90 sus 0 0 * flags loop,pingpong * data -',
                                '[edge it]', '!smp 1 *']))
z = [0] * 50
f = build(smp=[({'flg': 1 | 0x10 | 0x20, 'length': 50, 'loopbeg': 10, 'loopend': 80, 'susbeg': 20,
                 'susend': 20}, s8(z)),
               ({'flg': 1 | 0x10 | 0x20, 'length': 50, 'loopbeg': 30, 'loopend': 30, 'susbeg': 5,
                 'susend': 70}, s8(z))])
case('h27-loop-fixup', f, it_only(['[samples]', 'smp 1 len 50 loop 10 50 sus 0 0 * flags loop *',
                                   'smp 2 len 50 loop 0 0 sus 5 50 * flags sus *']))

raw8 = [0, 1, 2, 3, 0x80, 0xFF, 0x7F, 0x10]
s_signed = [v - 256 if v > 127 else v for v in raw8]
s_unsigned = [(v ^ 0x80) - 256 if (v ^ 0x80) > 127 else (v ^ 0x80) for v in raw8]
acc, s_delta = 0, []
for v in raw8:
    acc = (acc + v) & 0xFF
    s_delta.append(acc - 256 if acc > 127 else acc)
raw16 = [0, 1, 0x7FFF, 0x8000, 0xFFFF, 0x1234, 0xF000, 0x0F00]
w_signed = [v - 65536 if v > 32767 else v for v in raw16]
w_unsigned = [((v + 0x8000) & 0xFFFF) for v in raw16]
w_unsigned = [v - 65536 if v > 32767 else v for v in w_unsigned]
acc, w_delta = 0, []
for v in raw16:
    acc = (acc + v) & 0xFFFF
    w_delta.append(acc - 65536 if acc > 32767 else acc)
smps = [({'flg': 1, 'length': 8, 'cvt': 1}, bytes(raw8)),
        ({'flg': 1, 'length': 8, 'cvt': 0}, bytes(raw8)),
        ({'flg': 1, 'length': 8, 'cvt': 4}, bytes(raw8)),
        ({'flg': 3, 'length': 8, 'cvt': 1}, b''.join(u16(v) for v in raw16)),
        ({'flg': 3, 'length': 8, 'cvt': 0}, b''.join(u16(v) for v in raw16)),
        ({'flg': 3, 'length': 8, 'cvt': 4}, b''.join(u16(v) for v in raw16)),
        ({'flg': 5, 'length': 4, 'cvt': 4}, bytes(raw8)),
        ({'flg': 7, 'length': 4, 'cvt': 4}, b''.join(u16(v) for v in raw16))]
st8 = []
for c, half in enumerate([raw8[:4], raw8[4:]]):
    a = 0
    col = []
    for v in half:
        a = (a + v) & 0xFF
        col.append(a - 256 if a > 127 else a)
    st8.append(col)
st8i = [p for pair in zip(*st8) for p in pair]
st16 = []
for half in [raw16[:4], raw16[4:]]:
    a = 0
    col = []
    for v in half:
        a = (a + v) & 0xFFFF
        col.append(a - 65536 if a > 32767 else a)
    st16.append(col)
st16i = [p for pair in zip(*st16) for p in pair]
f = build(smp=smps)
case('h28-encodings', f, it_only(['[samples]',
                                  data_line(1, 8, '-', it_points_hash(s_signed, 8)),
                                  data_line(2, 8, '-', it_points_hash(s_unsigned, 8)),
                                  data_line(3, 8, '-', it_points_hash(s_delta, 8)),
                                  data_line(4, 8, '16bit', it_points_hash(w_signed, 16)),
                                  data_line(5, 8, '16bit', it_points_hash(w_unsigned, 16)),
                                  data_line(6, 8, '16bit', it_points_hash(w_delta, 16)),
                                  data_line(7, 4, 'stereo', it_points_hash(st8i, 8)),
                                  data_line(8, 4, '16bit,stereo', it_points_hash(st16i, 16))]))

# sample 2's data comes last, 1 byte short of what it needs
f = build(smp=[({'name': b'next'}, b''), ({'flg': 1, 'length': 100}, b'\x05' * 99)])
case('h29-short-8bit', f, it_only(['[samples]', data_line(2, 100, '-', it_points_hash([0] * 100, 8)),
                                   'smp 1 * origin it data -', '[text]', 'smp 1 "next" ""']))
left = [100 * i for i in range(16)]
f = build(smp=[({'flg': 1 | 2 | 4, 'length': 16, 'cvt': 1}, s16(left))])
half = [p for pair in zip(left, [0] * 16) for p in pair]
case('h30-short-16bit-stereo', f, it_only(['[samples]', data_line(1, 16, '16bit,stereo', it_points_hash(half, 16))]))
regs = bytes(range(0x21, 0x2D))
f = build(smp=[({'flg': 1 | 0x10, 'cvt': 64, 'length': 12, 'loopbeg': 2, 'loopend': 9}, regs)])
case('h31-opl', f, it_only(['[samples]', 'smp 1 len 1 loop 2 9 sus 0 0 * flags loop,adlib * adlib %s origin it data %s'
                            % (regs.hex(), sha(b'\0')), '[edge it]', '!smp 1 *', '[counts]', 'adlib 1']))
f = build(smp=[({'flg': 1, 'length': 8, 'cvt': 0xFF}, bytes(raw8))])
case('h32-cvt-ff', f, it_only(['[samples]', data_line(1, 8, '-', it_points_hash(s_delta, 8))]))
f = build(smp=[({'flg': 1, 'length': 0x10000005}, b'\1' * 16)])
case('h33-huge', f, it_only(['[samples]', data_line(1, 0x10000000, '-', sha(b'\0' * 0x10000000))]))

# 34..39: compression
def wave(n, sixteen, seed):
    out = []
    v = 0
    x = seed
    for i in range(n):
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        step = (x >> 16) % 3 - 1
        if i % 997 == 0:
            step = ((x >> 8) & 0xFFFF) - 0x8000 if sixteen else ((x >> 8) & 0xFF) - 0x80
        if i % 400 == 25:
            step = ((x >> 4) % 400 - 200) if sixteen else ((x >> 4) % 60 - 30)
        v += step
        if sixteen:
            v = (v + 0x8000) % 0x10000 - 0x8000
        else:
            v = (v + 0x80) % 0x100 - 0x80
        out.append(v)
    return out


comp_smps = []
comp_lines = ['[samples]']
k = 1
for sixteen in (False, True):
    for stereo in (False, True):
        for it215 in (False, True):
            n = (0x4000 if sixteen else 0x8000) + 100
            chans = [wave(n, sixteen, 7 * k + c) for c in range(2 if stereo else 1)]
            data = b''.join(encode_channel(ch, sixteen, it215) for ch in chans)
            flg = 1 | 8 | (2 if sixteen else 0) | (4 if stereo else 0)
            comp_smps.append(({'flg': flg, 'length': n, 'cvt': 5 if it215 else 1}, data))
            pts_i = [p for fr in zip(*chans) for p in fr]
            flags = ','.join(x for x, on in (('16bit', sixteen), ('stereo', stereo)) if on) or '-'
            comp_lines.append(data_line(k, n, flags, it_points_hash(pts_i, 16 if sixteen else 8)))
            k += 1
f = build(smp=comp_smps)
case('h34-compressed', f, it_only(comp_lines))

def block_of(bits_fn, frames_hint=None):
    b = Bits()
    bits_fn(b)
    d = b.flush()
    return u16(len(d)) + d


# width changes on every path, 8-bit and 16-bit: the encoder's own choices on a ramp that
# needs widths 1..9 (or 1..17) in turn
ramp8 = []
v = 0
for w in [1, 2, 3, 4, 5, 6, 7, 8, 9, 3, 8, 1, 9, 2]:
    for i in range(6):
        d = (1 << (w - 2)) if w >= 2 else 0
        if w == 9:
            d = 125
        v = (v + d + 0x80) % 0x100 - 0x80
        ramp8.append(v)
ramp16 = []
v = 0
for w in [1, 2, 3, 6, 7, 10, 15, 16, 17, 4, 16, 1, 17, 7]:
    for i in range(6):
        d = (1 << (w - 2)) if w >= 2 else 0
        if w == 17:
            d = 32760
        v = (v + d + 0x8000) % 0x10000 - 0x8000
        ramp16.append(v)
f = build(smp=[({'flg': 9, 'length': len(ramp8), 'cvt': 1}, encode_channel(ramp8, False, False)),
               ({'flg': 11, 'length': len(ramp16), 'cvt': 1}, encode_channel(ramp16, True, False))])
case('h35-width-paths', f, it_only(['[samples]', data_line(1, len(ramp8), '-', it_points_hash(ramp8, 8)),
                                    data_line(2, len(ramp16), '16bit', it_points_hash(ramp16, 16))]))


def above(b):
    b.put(5, 9)            # delta 5
    b.put(0x100 | 11, 9)   # width (11 + 1) & 0xFF = 12: above 9, the run stops
    b.put(0, 9)


f = build(smp=[({'flg': 9, 'length': 10, 'cvt': 1}, block_of(above))])
case('h36-width-above', f, it_only(['[samples]', data_line(1, 10, '-', it_points_hash([5] + [0] * 9, 8))]))


def width0(b):
    b.put(7, 9)            # delta 7
    b.put(0x1FF, 9)        # width 0: every frame left in the block repeats 7
    b.put(0xFF, 8)


f = build(smp=[({'flg': 9, 'length': 10, 'cvt': 1}, block_of(width0))])
case('h37-width-zero', f, it_only(['[samples]', data_line(1, 10, '-', it_points_hash([7] * 10, 8))]))
f = build(smp=[({'flg': 9, 'length': 10, 'cvt': 5}, block_of(width0))])
case('h37-width-zero-215', f, it_only(['[samples]', data_line(1, 10, '-', it_points_hash([(7 * (i + 1) + 128) % 256 - 128 for i in range(10)], 8))]))

# a stated byte count 3 larger than the bits use: the next block header is read where the bits
# ended. Two blocks of a 16-bit sample of 0x4000 + 4 frames.
n = 0x4000 + 4
pts16 = [(i * 3) % 200 - 100 for i in range(n)]
enc = encode_channel(pts16, True, False)
first_len = struct.unpack('<H', enc[:2])[0]
bad = u16(first_len + 3) + enc[2:] + b'\0' * 8
f = build(smp=[({'flg': 11, 'length': n, 'cvt': 1}, bad)])
case('h38-block-count', f, it_only(['[samples]', data_line(1, n, '16bit', it_points_hash(pts16, 16))]))

# the file ends inside a block, and inside a block header
pts8 = [(i % 50) - 25 for i in range(200)]
enc = encode_channel(pts8, False, False)
f = build(smp=[({'flg': 9, 'length': 200, 'cvt': 1}, enc)])
f_cut = f[:-10]
case('h39-cut-block', f_cut, it_only(['[samples]', data_line(1, 200, '-', it_points_hash([0] * 200, 8))]))
f = build(smp=[({'flg': 9, 'length': 200, 'cvt': 1}, b'')])
f_hdr = f + b'\x05'
case('h39-cut-header', f_hdr, it_only(['[samples]', data_line(1, 200, '-', it_points_hash([0] * 200, 8))]))

# 40..48: patterns
f = build(orders=[0, 1], pat=[pattern([], nrows=0), pattern([[(0, {'note': 60})]], nrows=1000)])
case('h40-rows', f, it_only(['[patterns]', 'pattern 0 rows 0 width 0 hash ' + EMPTY_SHA,
                             'pattern 1 rows 1000 width 1 *', '[counts]', 'patterns 2',
                             'rows 0 1000' + ' 0' * 14, 'rows' + ' 0' * 16]))
f = build(pat=[pattern(None, packed=b'\x81\xff', nrows=64)])
case('h41-cut-cell', f, it_only(['[patterns]', '0 0 === 255 .. -:ff .. ..']))
packed = b'\xc1\x01' + u8(60) + b'\0' + b'\x41' + u8(62) + b'\0'
f = build(pat=[pattern(None, packed=packed, nrows=2)])
case('h42-channel-fold', f, it_only(['[patterns]', '0 0 C-5 000 .. .. .. ..', '1 0 D-5 000 .. .. .. ..']))
packed = b'\x81\x10' + b'\x82\x01' + u8(60) + b'\x00' + b'\x82\x10' + b'\x00'
f = build(pat=[pattern(None, packed=packed, nrows=2)])
case('h43-copy-unset', f, it_only(['[patterns]', '!0 0 *', '0 1 C-5 000 .. .. .. ..', '1 1 C-5 000 .. .. .. ..',
                                   '[info]', 'warning it-copy-unset 1']))
# each "same as before" bit alone on a channel that never had a value, next to a value read in
# the same cell, then all four at once; a channel that has had values copies them within the
# pattern, and in the next pattern it starts with none again
packed = b'\x81\x12\x01' + b'\x82\x21' + u8(60) + b'\x83\x41' + u8(61) + b'\x84\x81' + u8(62) + b'\x85\xf0' + b'\0' \
    + b'\x86\x0f' + u8(64) + b'\x02' + b'\x0a' + b'\x04\x13' + b'\0' + b'\x86\xf0' + b'\0'
f = build(orders=[0, 1], pat=[pattern(None, packed=packed, nrows=3), pattern(None, packed=b'\x86\xf0\0', nrows=1)])
case('h43-copy-unset-each', f, it_only(['[patterns]',
                                        '0 0 ... 001 .. .. .. ..', '0 1 C-5 000 .. .. .. ..',
                                        '0 2 C#5 000 .. .. .. ..', '0 3 D-5 000 .. .. .. ..', '!0 4 *',
                                        '1 5 E-5 002 v:0a D:13 .. ..', '2 5 E-5 002 v:0a D:13 .. ..',
                                        '[info]', 'warning it-copy-unset 6']))
rows = [[(0, {'note': 60, 'vol': 125})], [(0, {'note': 60, 'vol': 213})], [(0, {'note': 60, 'vol': 64})],
        [(0, {'note': 60, 'vol': 203})]]
f = build(pat=[pattern(rows)])
case('h44-volume-bytes', f, it_only(['[patterns]', '0 0 C-5 000 .. .. .. ..', '1 0 C-5 000 .. .. .. ..',
                                     '2 0 C-5 000 v:40 .. .. ..', '3 0 C-5 000 h:00 .. .. ..']))
rows = [[(0, {'fx': 0, 'param': 0x30})], [(0, {'fx': 27, 'param': 0x31})], [(0, {'fx': 28, 'param': 0x32})],
        [(0, {'fx': 31, 'param': 0x33})], [(0, {'fx': 0x41, 'param': 0x34})]]
f = build(pat=[pattern(rows)])
case('h45-effect-bytes', f, it_only(['[patterns]', '0 0 ... 000 .. -:30 .. ..', '1 0 ... 000 .. -:31 .. ..',
                                     '2 0 ... 000 .. Z:32 .. ..', '3 0 ... 000 .. -:33 .. ..',
                                     '4 0 ... 000 .. A:34 .. ..']))
rows = [[(0, {'fx': 19, 'param': 0xA5})], [(0, {'fx': 22, 'param': 0x90})]]
for cw, sa, vv in ((0x1FF, '-:a5', 'V:90'), (0x200, 'S:a5', 'V:90'), (0x1020, 'S:a5', 'V:80'),
                   (0x1051, 'S:a5', 'V:90')):
    f = build(cwtv=cw, pat=[pattern(rows)])
    case('h46-fixups-%04x' % cw, f, it_only(['[patterns]', '0 0 ... 000 .. %s .. ..' % sa,
                                             '1 0 ... 000 .. %s .. ..' % vv]))
rows = [[(0, {'note': n, 'ins': 1})] for n in (120, 200, 252, 253, 254, 255, 119, 0)]
f = build(pat=[pattern(rows)])
case('h47-note-bytes', f, [('it', ['[patterns]', '0 0 ~~~ 001 *', '1 0 ~~~ 001 *', '2 0 ~~~ 001 *',
                                   '3 0 ~~~ 001 *', '4 0 ^^^ 001 *', '5 0 === 001 *', '6 0 B-9 001 *',
                                   '7 0 C-0 001 *', '[profile]', 'itnote fade']),
                           ('bass20', ['[patterns]', '0 0 ... 001 *', '1 0 ... 001 *', '2 0 ... 001 *',
                                       '3 0 === 001 *', '4 0 ^^^ 001 *', '5 0 === 001 *',
                                       '[profile]', 'itnote bass'])])
packed = b'\x81\x05' + u8(60) + u8(32) + b'\x81\x09' + u8(62) + u8(1) + u8(6) + b'\0'
f = build(pat=[pattern(None, packed=packed, nrows=1)])
case('h48-double-entry', f, it_only(['[patterns]', '0 0 D-5 000 v:20 A:06 .. ..']))

# 49, 50: compatibility flags
# Cwt/v & 0xFFF holds versions below 0x1000; later ones need Cwt/v 0x1FFF with Reserved
for t in sorted({t for t, n in COMPAT}):
    for v in (t, t + 1):
        f = build(cwtv=0x1000 + v) if v < 0x1000 else build(cwtv=0x1FFF, reserved=v)
        case('h49-compat-%04x' % v, f, it_only(['[compat]'] + compat_lines(v)))
f = build(cwtv=0x1FFF, reserved=0x140B)
case('h49-compat-1fff', f, it_only(['[compat]'] + compat_lines(0x140B)))
f = build(cwtv=0x5123, name=b'\x80\x07x')
case('h50-openmpt', f, it_only(['[compat]'] + compat_lines(0x10000) +
                               ['[profile]', 'codepage windows-1252', '[text]', 'title "\u20ac\\x07x"']))
f = build(cwtv=0x0214, name=b'\x80\x07x')
case('h50-cp437', f, it_only(['[profile]', 'codepage cp437', '[text]', 'title "Ç•x"']))

# 51..55: the BASS view
rows = [[(0, {'note': 60}), (1, {'fx': 1, 'param': 6}), (2, {'note': 60, 'ins': 1, 'vol': 30, 'fx': 4, 'param': 1})]]
pans = [32, 0x80 + 32, 32] + [32] * 61
f = build(chnpan=pans, pat=[pattern(rows + [[]] * 63)])
case('h51-used-channels', f, [('bass20', ['[derive bass]', 'nch 2', 'channels 3', 'chn 0 * 64 0 0 0',
                                          'chn 1 * 64 1 1 0', 'chn 2 * 64 1 0 0',
                                          '0 1 0 0 33:6', '0 2 61 1 15:30 34:1', '!0 0 *'])])
f = build(orders=[0, 1, 254, 5, 255], pat=[pattern([[(0, {'note': 60})]] + [[]] * 63),
                                              pattern([[(0, {'note': 60})]] + [[]] * 63)])
case('h53-bass-orders', f, [('bass20', ['[derive bass]', 'orders 2', 'patterns 2']),
                            ('bass18', ['[derive bass]', 'orders 4', 'patterns 2'])])
# the file's pattern count decides (SPEC-player-bass 6.10): blank patterns after the last one
# with cells, one with offset 0, and one over 256 rows, whose cells 2.x drops
f = build(orders=[0, 1, 2, 3, 4], pat=[pattern([[(0, {'note': 60, 'ins': 1})]] + [[]] * 63), pattern([[]] * 32), None,
                                       pattern([[(5, {'note': 60, 'ins': 1})]] + [[]] * 299)])
case('h53-bass-blank', f, [
    ('bass20', ['[derive bass]', 'nch 1', 'orders 4', 'patterns 4', 'pattern 0 rows 64', 'pattern 1 rows 32',
                'pattern 2 rows 64', 'pattern 3 rows 64', '!pattern 4 *', '!0 5 *']),
    ('bass18', ['[derive bass]', 'nch 2', 'orders 5', 'patterns 4', 'pattern 1 rows 32', 'pattern 2 rows 64',
                'pattern 3 rows 300', '!pattern 4 *', '0 5 61 1'])])
speeds = [0, 1, 8363, 44100, 1 << 31]
smps = [({'c5': c, 'name': b'x'}, b'') for c in speeds]
f = build(flags=0x09, smp=smps)
blocks = []
for rs in ('bass20', 'bass18'):
    blocks.append((rs, ['[derive bass]', 'samples 5'] +
                   ['smp %d %d 0 64 -1 64 0 0 0 0 silent' % (i + 1, bass_tune(c, rs))
                    for i, c in enumerate(speeds)]))
case('h54-tunes', f, blocks)
f = build(flags=0x01, smp=smps)
# without linear slides the tune is the C5 speed's 32 bits read as signed
case('h54-tunes-hz', f, [('bass20', ['[derive bass]'] + ['smp %d %d 0 64 -1 64 0 0 0 0 silent'
                                                          % (i + 1, c - (1 << 32) if c >= 1 << 31 else c)
                                                          for i, c in enumerate(speeds)])])

# 56..60: edge records
def edge_case(name, specs):
    smps = []
    it_lines = ['[edge it]']
    bass_lines = ['[edge bass]']
    for k, (bits, ch, pts, loop, sus) in enumerate(specs):
        length = len(pts) // ch
        flg = 1 | (2 if bits == 16 else 0) | (4 if ch == 2 else 0)
        kw = {'length': length, 'cvt': 1}
        if loop:
            flg |= 0x10 | (0x40 if loop[2] else 0)
            kw['loopbeg'], kw['loopend'] = loop[0], loop[1]
        if sus:
            flg |= 0x20 | (0x80 if sus[2] else 0)
            kw['susbeg'], kw['susend'] = sus[0], sus[1]
        kw['flg'] = flg
        if ch == 2:
            raw = [pts[i] for i in range(0, len(pts), 2)] + [pts[i] for i in range(1, len(pts), 2)]
        else:
            raw = pts
        smps.append((kw, s16(raw) if bits == 16 else s8(raw)))
        fixed_loop = loop if loop and loop[0] < min(loop[1], length) else None
        if fixed_loop:
            fixed_loop = (loop[0], min(loop[1], length), loop[2])
        fixed_sus = sus if sus and sus[0] < min(sus[1], length) else None
        it_lines.append('smp %d ' % (k + 1) + edge_it(pts, ch, bits, length, fixed_loop, fixed_sus))
        bass_lines.append(('smp %d ' % (k + 1) + edge_bass(pts, ch, bits, length, fixed_loop, fixed_sus)).rstrip())
    f = build(smp=smps, cwtv=0x0214)
    case(name, f, [('it', it_lines + bass_lines)])


def ramp(n, bits, scale=1):
    lim = 32767 if bits == 16 else 127
    return [((i * 37 * scale) % (2 * lim)) - lim for i in range(n)]


specs = []
for n in (1, 2, 31, 32, 33):
    for pp in (False, True):
        specs.append((8, 1, ramp(40, 8), (40 - n, 40, pp), None))
        specs.append((16, 1, ramp(50, 16), (10, 10 + n, pp), None))
edge_case('h56-loops', specs)
edge_case('h57-pingpong-1', [(8, 1, ramp(10, 8), (0, 1, True), None), (16, 2, ramp(20, 16), (0, 1, True), None),
                             (8, 1, ramp(10, 8), (0, 2, True), None)])
edge_case('h58-sustain', [(8, 1, ramp(30, 8), None, (5, 30, False)), (16, 1, ramp(30, 16), None, (5, 30, True)),
                          (8, 1, ramp(30, 8), (2, 10, False), (12, 20, True)),
                          (16, 2, ramp(60, 16), (2, 10, True), (12, 20, False))])
specs = []
for last in (0, 511, 1023, 32767, -32768):
    specs.append((16, 1, ramp(99, 16) + [last], None, None))
for last in (0, 3, 5, 127, -128):
    specs.append((8, 1, ramp(99, 8) + [last], None, None))
specs.append((8, 2, ramp(120, 8) + [0, 100], None, None))
specs.append((16, 1, [5000, 20000, -32768], None, None))
specs.append((8, 1, [127, -128], None, None))
edge_case('h59-tail-fade', specs)
edge_case('h60-empty-loop', [(8, 1, ramp(20, 8), (7, 7, False), None)])

# ---------------------------------------------------------------------------------------------
# Beyond the plan's list: the rules draft 5 settled

# 61: a ping-pong bit counts only with its loop bit (SPEC-load-it 6.1)
z = [0] * 50
f = build(smp=[({'flg': 1 | 0x40 | 0x80, 'length': 50, 'loopbeg': 10, 'loopend': 40, 'susbeg': 5,
                 'susend': 20}, s8(z)),
               ({'flg': 1 | 0x10 | 0x80, 'length': 50, 'loopbeg': 10, 'loopend': 40}, s8(z)),
               ({'flg': 1 | 0x20 | 0x40, 'length': 50, 'susbeg': 10, 'susend': 40}, s8(z))])
case('h61-pingpong-without-loop', f, it_only(['[samples]', 'smp 1 * flags - *', 'smp 2 * flags loop *',
                                             'smp 3 * flags sus *']))

# 62: the blank-name bit reads 25 source bytes, past an embedded NUL (SPEC-song 16)
blank = {'dfp': 0}
f = build(smp=[(dict(blank, name=b'\0x'), b''), (dict(blank), b''),
               (dict(blank, name=b' ' * 25 + b'x'), b'')])
case('h62-blank-name', f, it_only(['[samples]', 'count 3', 'nonempty 1', '[text]', 'smp 1 "" ""',
                                   'smp 3 "                         x" ""']))
f = build(smp=[(dict(blank, name=b'\0\0\0 '), b''), (dict(blank), b'')])
case('h62-blank-name-none', f, it_only(['[samples]', 'nonempty 0']))
# An IT instrument that loads always has a MIDI program (0..255) and an old-layout one a
# pitch-pan centre of 61, so neither is ever empty: the instrument side of the blank-name bit
# and of the instrument-empty flags rule is checked in song-test's unit cases instead.

# 64: rule 4's fingerprints and the code page each gives (SPEC-load-it 10.2, 10.4). The title's
# 0x80 is a C cedilla in CP437 and a euro sign in Windows-1252.
CP437, W1252 = 'title "Ç"', 'title "€"'
openspc = dict(name=b'\x80', cwtv=0x0214, cmwt=0x0200, flags=9, special=0, hilight=(0, 0), gv=128,
               mv=100, is_=1, sep=128, pwd=0, reserved=0)
fingerprints = [
    ('openspc', openspc, CP437),
    ('modplug-100a5', dict(openspc, mv=48), W1252),
    ('openmpt', dict(name=b'\x80', cwtv=0x5000), W1252),
    ('openmpt-117', dict(name=b'\x80', cwtv=0x0888, cmwt=0x0888), W1252),
    ('openmpt-11702', dict(name=b'\x80', cwtv=0x0300, cmwt=0x0300, orders=[0] + [255] * 255), W1252),
    ('openmpt-11702-orders', dict(name=b'\x80', cwtv=0x0300, cmwt=0x0300), CP437),
    ('modplug-compat', dict(name=b'\x80', cwtv=0x0217, cmwt=0x0200), W1252),
    ('modplug-b33', dict(name=b'\x80', cwtv=0x0214, cmwt=0x0202), W1252),
    ('chibi', dict(name=b'\x80', cwtv=0x0214, cmwt=0x0214, reserved=0x49424843), CP437),
    ('cheese', dict(name=b'\x80', cwtv=0x0214, cmwt=0x0214, flags=4, special=1), CP437),
    ('unknown', dict(name=b'\x80', cwtv=0x3000), CP437),
]
for tag, kw, title in fingerprints:
    cp = 'windows-1252' if title == W1252 else 'cp437'
    case('h64-fp-' + tag, build(**kw), it_only(['[profile]', 'codepage ' + cp, '[text]', title]))

# 65: width 0 in a 16-bit block
def width0_16(b):
    b.put(7, 17)           # delta 7
    b.put(0x100FF, 17)     # bit 16 set, low byte 0xFF: width 0
    b.put(0xFF, 8)


f = build(smp=[({'flg': 1 | 2 | 8, 'length': 10, 'cvt': 1}, block_of(width0_16))])
case('h65-width-zero-16', f, it_only(['[samples]', data_line(1, 10, '16bit', it_points_hash([7] * 10, 16))]))
f = build(smp=[({'flg': 1 | 2 | 8, 'length': 10, 'cvt': 5}, block_of(width0_16))])
case('h65-width-zero-16-215', f, it_only(['[samples]', data_line(1, 10, '16bit', it_points_hash(
    [(7 * (i + 1) + 32768) % 65536 - 32768 for i in range(10)], 16))]))

# 66: an instrument in [derive bass], every line (SPEC-song appendix A's envelope bits)
ins = instrument_new(dfp=32, notemap=[(n, 1) for n in range(120)],
                     envs=[envelope(flg=7), envelope(flg=1, nodes=((-8, 0), (8, 50))),
                           envelope(flg=0x81, nodes=((0, 0), (2, 100)))])
f = build(ins=[ins], smp=[({'name': b's'}, b'')], flags=0x0D)
case('h66-bass-instrument', f, [('bass20', [
    '[derive bass]', 'flags %08x' % bass_flags(0x0D), 'instruments 1',
    'ins 1 0 128 128 0 0 0 0 60 0 0 0 0 0 0 0 0 0',
    'notes ' + ' '.join(str(n) for n in range(120)),
    'samples ' + ' '.join('1' for n in range(120)),
    'env 0 flags 07 nodes 2 sus 0 0 loop 0 0 0:64 100:64',
    'env 1 flags 01 nodes 2 sus 0 0 loop 0 0 0:24 50:40',
    'env 2 flags 11 nodes 2 sus 0 0 loop 0 0 0:1024 100:1088'])])

# 67: an order list of nothing but 255 counts 0 orders (SPEC-song 7.4)
f = build(orders=[255])
case('h67-orders-empty', f, it_only(['[orders]', 'length 1', '[counts]', 'orders 0']))
f = build(orders=[], ordnum=0)
case('h67-orders-none', f, it_only(['[orders]', 'length 0', '[counts]', 'orders 0']))
f = build(orders=[255] * 256)
case('h67-orders-256', f, it_only(['[orders]', 'length 256', '[counts]', 'orders 0']))

# 69: silent samples in [derive bass] (SPEC-song 14.2): length 0 or no data, AdLib, and under
# bass18 an IT sample of exactly 2 frames; under it as under bass20
f = build(smp=[({'flg': 1, 'length': 2}, s8([10, 20])), ({'flg': 1, 'length': 3}, s8([10, 20, 30])),
               ({'name': b'empty'}, b''), ({'flg': 1 | 0x10, 'cvt': 64, 'length': 12}, bytes(12))])
silent = {
    'bass18': ['smp 1 * silent', '!smp 2 * silent', 'smp 3 * silent', 'smp 4 * silent'],
    'bass20': ['!smp 1 * silent', '!smp 2 * silent', 'smp 3 * silent', 'smp 4 * silent'],
    'it': ['!smp 1 * silent', '!smp 2 * silent', 'smp 3 * silent', 'smp 4 * silent'],
}
case('h69-silent', f, [(rs, ['[derive bass]'] + lines) for rs, lines in silent.items()])

# 70: [edge bass] leaves out an 8-bit sample's overrides that equal its widened data point
# below the length when it has no loop L (TESTPLAN 3.11): here the tail fade's 0 points. With a
# loop, or 16-bit, every override prints.
tail = [0] * 70 + [0, 0, 64, 0, 0, 0, 127]     # k = 63 < 77, so the fade runs
f = build(smp=[({'flg': 1, 'length': len(tail)}, s8(tail)),
               ({'flg': 1 | 2, 'length': len(tail)}, s16([p * 256 for p in tail])),
               ({'flg': 1 | 0x10, 'length': 6, 'loopbeg': 0, 'loopend': 4}, s8([0, 0, 0, 0, 0, 0]))])
e8 = edge_bass(tail, 1, 8, len(tail), None, None)
e16 = edge_bass([p * 256 for p in tail], 1, 16, len(tail), None, None)
assert len(e8.split()) < len(e16.split())    # the 8-bit line really leaves some out
case('h70-edge-bass-print', f, it_only(['[edge bass]', 'smp 1 ' + e8, 'smp 2 ' + e16, 'smp 3 4:0:0 6:0:0',
                                        '!smp 1 *75:0:0*', 'smp 2 *75:0:0*']))

# 71: an absent instrument still has a BASS record, all zero, and [derive bass] prints it like
# any other (SPEC-song 14.2, TESTPLAN 3.13): instrument 1's offset is set to 0 after building
f = bytearray(build(ins=[instrument_new(name=b'gone'), instrument_new(name=b'kept')],
                    smp=[({'name': b's'}, b'')], flags=0x0D))
ioff = 0xC0 + f[0x20] + 256 * f[0x21]
f[ioff:ioff + 4] = bytes(4)
zero_ins = ['ins 1 ' + ' '.join('0' for _ in range(17)), 'notes ' + ' '.join('0' for _ in range(120)),
            'samples ' + ' '.join('0' for _ in range(120))]
zero_env = ['env %d flags 00 nodes 0 sus 0 0 loop 0 0' % k for k in range(3)]
case('h71-absent-bass', bytes(f), [(rs, ['[instruments]', 'ins 1 absent', '[derive bass]', 'instruments 2']
                                    + zero_ins + zero_env + ['!ins * absent', 'ins 2 *'])
                                   for rs in ('it', 'bass20', 'bass18')])

# 68: the dump's quoting: a quote and a backslash print as \x22 and \x5c (TESTPLAN 3)
f = build(name=b'a"b\\c', smp=[({'name': b'q"'}, b'')])
case('h68-quoting', f, it_only(['[text]', 'title "a\\x22b\\x5cc"', 'smp 1 "q\\x22" ""']))

# ---------------------------------------------------------------------------------------------

os.makedirs(OUT, exist_ok=True)
manifest = []
for name, data, blocks in cases:
    with open(os.path.join(OUT, name + '.it'), 'wb') as fh:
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
