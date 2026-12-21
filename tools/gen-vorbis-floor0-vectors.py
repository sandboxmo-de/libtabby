#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Makes the Vorbis floor 0 test vectors in tests/decode/floor0-vectors.h.
#
# usage: gen-vorbis-floor0-vectors.py tests/decode/floor0-vectors.h
#        gen-vorbis-floor0-vectors.py --ogg <folder>   (the streams as files)
#
# Current encoders only write floor 1, so this writes the streams itself, bit by
# bit, from the Vorbis I specification: the setup header's books, floors,
# residues, mappings and modes, then packets whose contents a seeded generator
# picks. While it writes a packet it also works out what the packet decodes to,
# with the specification's formulas in double precision and a direct inverse
# MDCT, and the header holds that as 16-bit samples for the test to compare.
#
# f0v_mono    one channel, blocks of 64 and 256. Floor 0 of odd order for short
#             blocks and even order for long ones, two books each, one of them
#             with 1 value per vector. Residue type 0.
# f0v_stereo  two coupled channels, blocks of 128 and 256. Long blocks have a
#             floor 0 whose book is sparse with lookup type 2, has 4 values per
#             vector for an order of 10, and a 27-bit amplitude; short blocks
#             have a floor 1. Residue types 1 and 2.
# f0v_pole    a few blocks whose first coefficient is 0, where the curve's
#             formula divides by 0.
#
# The first two have packets with unused floors (amplitude 0), and packets that
# end inside the floor, which count as unused too.

import math
import os
import struct
import sys


def ilog(v):
    return v.bit_length()


class Bits:
    """The specification's bit packing: low bits first."""

    def __init__(self):
        self.value = 0
        self.n = 0

    def put(self, v, bits):
        assert 0 <= v < (1 << bits)
        self.value |= v << self.n
        self.n += bits

    def data(self):
        return self.value.to_bytes((self.n + 7) // 8, "little")


class Lcg:
    def __init__(self, seed):
        self.x = seed

    def below(self, n):
        self.x = (self.x * 1103515245 + 12345) & 0x7FFFFFFF
        return (self.x >> 8) % n


def float32(v):
    """Section 9.2.2's packed float, for a value of at most 21 bits times a power of 2"""
    sign = 0x80000000 if v < 0 else 0
    mant, exp = abs(v), 788
    if mant == 0:
        return 0
    while mant != int(mant):
        mant *= 2
        exp -= 1
    assert mant < (1 << 21)
    return sign | (exp << 21) | int(mant)


class Book:
    """lengths[i] is entry i's codeword length, or 0 if it's unused (which makes
    the book sparse). lookup 1: every combination of `mults`. lookup 2: `mults`
    has the vectors one after another."""

    def __init__(self, dim, lengths, lookup=0, minimum=0.0, delta=0.0, seq=0, mults=()):
        self.dim, self.lengths, self.lookup = dim, lengths, lookup
        self.minimum, self.delta, self.seq, self.mults = minimum, delta, seq, mults
        self.used = [i for i, n in enumerate(lengths) if n]
        # section 3.2.1: each entry takes the first free leaf at its depth
        free = {0: [0]}
        self.codes = {}
        for i in self.used:
            n = lengths[i]
            d = max(k for k in free if k <= n and free[k])
            code = free[d].pop(0)
            while d < n:
                d += 1
                code <<= 1
                free.setdefault(d, []).insert(0, code | 1)
            self.codes[i] = code
        assert not any(free.values())

    def header(self, b):
        b.put(0x564342, 24)
        b.put(self.dim, 16)
        b.put(len(self.lengths), 24)
        b.put(0, 1)
        sparse = len(self.used) < len(self.lengths)
        b.put(sparse, 1)
        for n in self.lengths:
            if sparse:
                b.put(n > 0, 1)
            if n:
                b.put(n - 1, 5)
        b.put(self.lookup, 4)
        if self.lookup:
            bits = max(1, ilog(max(self.mults)))
            b.put(float32(self.minimum), 32)
            b.put(float32(self.delta), 32)
            b.put(bits - 1, 4)
            b.put(self.seq, 1)
            for m in self.mults:
                b.put(m, bits)

    def put(self, b, entry):
        code, n = self.codes[entry], self.lengths[entry]
        for k in range(n - 1, -1, -1):
            b.put((code >> k) & 1, 1)

    def vector(self, entry):
        out, last = [], 0.0
        for k in range(self.dim):
            if self.lookup == 1:
                m = self.mults[entry // len(self.mults) ** k % len(self.mults)]
            else:
                m = self.mults[entry * self.dim + k]
            v = m * self.delta + self.minimum + last
            if self.seq:
                last = v
            out.append(v)
        return out


class Floor0:
    def __init__(self, order, rate, map_size, amp_bits, amp_offset, books, peak):
        self.order, self.rate, self.map_size = order, rate, map_size
        self.amp_bits, self.amp_offset, self.books = amp_bits, amp_offset, books
        self.peak = peak      # the highest point of every curve, in dB

    def header(self, b):
        b.put(0, 16)
        self.header_bit = b.n
        b.put(self.order, 8)
        b.put(self.rate, 16)
        b.put(self.map_size, 16)
        b.put(self.amp_bits, 6)
        b.put(self.amp_offset, 8)
        b.put(len(self.books) - 1, 4)
        for i in self.books:
            b.put(i, 8)

    def packet(self, b, rng, books, n, used, cut):
        """Writes a channel's floor and returns its curve, or None if unused.
        With `cut`, the packet ends after the book number."""
        if not used:
            b.put(0, self.amp_bits)
            return None
        which = rng.below(len(self.books))
        book = books[self.books[which]]
        entries, coef, last = [], [], 0.0
        while len(coef) < self.order:
            e = book.used[rng.below(len(book.used))]
            entries.append(e)
            v = [x + last for x in book.vector(e)]
            last = v[-1]
            coef += v
        amp, curve = self.curve(coef[:self.order], n)
        b.put(amp, self.amp_bits)
        b.put(which, ilog(len(self.books)))
        if cut:
            return None
        for e in entries:
            book.put(b, e)
        return curve

    def curve(self, coef, n):
        """Section 6.2.3, with the amplitude that puts the highest point at the
        peak. Returns the amplitude and the curve."""
        def bark(x):
            return 13.1 * math.atan(.00074 * x) + 2.24 * math.atan(.0000000185 * x * x) + .0001 * x

        size = []
        for i in range(n):
            m = math.floor(bark(self.rate * i / (2 * n)) * self.map_size / bark(.5 * self.rate))
            cw = math.cos(math.pi * min(self.map_size - 1, m) / self.map_size)
            p = q = 1.0
            for c in coef[1::2]:
                p *= 4 * (math.cos(c) - cw) ** 2
            for c in coef[0::2]:
                q *= 4 * (math.cos(c) - cw) ** 2
            if self.order & 1:
                p *= 1 - cw * cw
                q /= 4
            else:
                p *= (1 - cw) / 2
                q *= (1 + cw) / 2
            size.append(math.sqrt(p + q))
        most = 2 ** self.amp_bits - 1
        amp = max(1, int((self.amp_offset + self.peak) * min(size) / self.amp_offset * most))
        return amp, [math.exp(.11512925 * (amp * self.amp_offset / (most * z) - self.amp_offset)) if z else 0.0
                     for z in size]


class FlatFloor1:
    """A floor 1 without partitions, whose two end points are both at entry
    200 of the specification's table (section 10.1)"""
    VALUE = 0.031339626

    def header(self, b):
        b.put(1, 16)
        b.put(0, 5)          # partitions
        b.put(0, 2)          # multiplier 1
        b.put(5, 4)          # range bits

    def packet(self, b, rng, books, n, used, cut):
        b.put(1 if used else 0, 1)
        if not used:
            return None
        b.put(200, 8)
        b.put(200, 8)
        return [self.VALUE] * n


class Residue:
    """Two classes: 0 has no book, 1 has `book` in the first pass"""

    def __init__(self, kind, end, part, classbook, book):
        self.kind, self.end, self.part, self.classbook, self.book = kind, end, part, classbook, book

    def header(self, b):
        b.put(self.kind, 16)
        b.put(0, 24)
        b.put(self.end, 24)
        b.put(self.part - 1, 24)
        b.put(1, 6)
        b.put(self.classbook, 8)
        for c in (0, 1):
            b.put(c, 3)
            b.put(0, 1)
        b.put(self.book, 8)

    def packet(self, b, rng, books, n, decode):
        """decode[i] says if channel i is coded. Returns every channel's vector."""
        if self.kind == 2:
            if not any(decode):
                return [[0.0] * n for _ in decode]
            flat = self.vectors(b, rng, books, n * len(decode), [True])[0]
            return [flat[c::len(decode)] for c in range(len(decode))]
        return self.vectors(b, rng, books, n, decode)

    def vectors(self, b, rng, books, n, decode):
        out = [[0.0] * n for _ in decode]
        cb, book = books[self.classbook], books[self.book]
        parts = min(self.end, n) // self.part
        if not any(decode):
            return out
        for p in range(0, parts, cb.dim):
            classes = []
            for c, on in enumerate(decode):
                e = rng.below(len(cb.lengths)) if on else 0
                if on:
                    cb.put(b, e)
                classes.append([e >> (cb.dim - 1 - k) & 1 for k in range(cb.dim)])
            for k in range(min(cb.dim, parts - p)):
                for c, on in enumerate(decode):
                    if not on or not classes[c][k]:
                        continue
                    at, count = (p + k) * self.part, self.part // book.dim
                    for v in range(count):
                        e = book.used[rng.below(len(book.used))]
                        book.put(b, e)
                        for j, x in enumerate(book.vector(e)):
                            out[c][at + (v + j * count if self.kind == 0 else v * book.dim + j)] += x
        return out


def imdct(x):
    n = 2 * len(x)
    return [sum(v * math.cos(math.pi / 2 / n * (2 * i + 1 + n / 2) * (2 * j + 1)) for j, v in enumerate(x) if v)
            for i in range(n)]


def slope(i, n):
    return math.sin(math.pi / 2 * math.sin((i + .5) / n * math.pi / 2) ** 2)


def ogg_crc(data):
    crc = 0
    for x in data:
        crc ^= x << 24
        for _ in range(8):
            crc = ((crc << 1) ^ (0x04C11DB7 if crc & 0x80000000 else 0)) & 0xFFFFFFFF
    return crc


def ogg_page(flags, granule, seq, packets):
    segs, body = [], b""
    for p in packets:
        segs += [255] * (len(p) // 255) + [len(p) % 255]
        body += p
    assert len(segs) <= 255
    page = bytearray(b"OggS" + bytes([0, flags]) + struct.pack("<qIII", granule, 0x7AB, seq, 0)
                     + bytes([len(segs)] + segs) + body)
    struct.pack_into("<I", page, 22, ogg_crc(page))
    return bytes(page)


class Stream:
    """floors and residues have the one for short blocks, then the one for long ones"""

    def __init__(self, blocks, channels, rate, books, floors, residues, coupled):
        self.blocks = blocks
        self.channels, self.rate, self.books = channels, rate, books
        self.floors, self.residues, self.coupled = floors, residues, coupled

    def headers(self):
        ident = b"\x01vorbis" + struct.pack("<IBIiiiBB", 0, self.channels, self.rate, 0, 0, 0,
                                            ilog(self.blocks[0] - 1) | ilog(self.blocks[1] - 1) << 4, 1)
        vendor = b"libtabby floor 0 test"
        comment = b"\x03vorbis" + struct.pack("<I", len(vendor)) + vendor + struct.pack("<IB", 0, 1)
        b = Bits()
        b.put(len(self.books) - 1, 8)
        for k in self.books:
            k.header(b)
        b.put(0, 6)
        b.put(0, 16)
        for group in (self.floors, self.residues):
            b.put(len(group) - 1, 6)
            for g in group:
                g.header(b)
        b.put(1, 6)                  # two mappings
        for k in (0, 1):
            b.put(0, 16)
            b.put(0, 1)              # one submap
            b.put(self.coupled, 1)
            if self.coupled:
                b.put(0, 8)
                b.put(0, ilog(self.channels - 1))
                b.put(1, ilog(self.channels - 1))
            b.put(0, 2)
            b.put(0, 8)
            b.put(k, 8)
            b.put(k, 8)
        b.put(1, 6)                  # two modes: short and long
        for k in (0, 1):
            b.put(k, 1)
            b.put(0, 32)
            b.put(k, 8)
        b.put(1, 1)
        return ident, comment, b"\x05vorbis" + b.data()

    def packet(self, rng, longs, k, used, cut):
        """Packet k as bytes, and its windowed output per channel"""
        b = Bits()
        b.put(0, 1)
        this = longs[k]
        prev = longs[k - 1] if k else this
        after = longs[k + 1] if k + 1 < len(longs) else this
        b.put(this, 1)
        if this:
            b.put(prev, 1)
            b.put(after, 1)
        size = self.blocks[this]
        n = size // 2
        curves = []
        for c in range(self.channels):
            if cut and c:
                curves.append(None)
            else:
                curves.append(self.floors[this].packet(b, rng, self.books, n, used[c], cut))
        coded = [c is not None for c in curves]
        if self.coupled and any(coded):
            coded = [True] * len(coded)
        if cut:
            res = [[0.0] * n for _ in curves]
        else:
            res = self.residues[this].packet(b, rng, self.books, n, coded)
        if self.coupled:
            for i in range(n):
                m, a = res[0][i], res[1][i]
                if m > 0:
                    res[0][i], res[1][i] = (m, m - a) if a > 0 else (m + a, m)
                else:
                    res[0][i], res[1][i] = (m, m + a) if a > 0 else (m - a, m)
        out = []
        for c in range(self.channels):
            if curves[c] is None:
                out.append([0.0] * size)
                continue
            y = imdct([x * f for x, f in zip(res[c], curves[c])])
            for half, other in ((0, prev), (1, after)):
                w = self.blocks[this and other] // 2
                pad = (n - w) // 2
                for i in range(n):
                    at = i if half == 0 else size - 1 - i
                    y[at] *= 0 if i < pad else 1 if i >= pad + w else slope(i - pad, w)
            out.append(y)
        return b.data(), out

    def make(self, seed, longs, unused, cuts, per_page, short_by):
        """unused: {packet: channels without a floor}. The stream ends short_by
        frames before its last block does."""
        rng = Lcg(seed)
        ident, comment, setup = self.headers()
        pages = [(2, 0, [ident]), (0, 0, [comment]), (0, 0, [setup])]
        pcm = [[] for _ in range(self.channels)]
        tail = None
        group, granule = [], 0
        for k, this in enumerate(longs):
            used = [c not in unused.get(k, ()) for c in range(self.channels)]
            data, out = self.packet(rng, longs, k, used, k in cuts)
            size = self.blocks[this]
            if tail is not None:
                # section 4.3.8: the middle of the last block to the middle of this one
                step = len(tail[0]) // 2 + size // 4
                for c in range(self.channels):
                    left = [0.0] * step
                    for i, v in enumerate(tail[c]):
                        if i < step:
                            left[i] += v
                        else:
                            assert v == 0
                    for i in range(size // 2):
                        at = step - size // 2 + i
                        if at >= 0:
                            left[at] += out[c][i]
                        else:
                            assert out[c][i] == 0
                    pcm[c] += left
                granule += step
            tail = [o[size // 2:] for o in out]
            group.append(data)
            if len(group) == per_page and k + 1 < len(longs):
                pages.append((0, granule, group))
                group = []
        granule -= short_by
        pages.append((4, granule, group))
        ogg, setup_at = b"", 0
        for seq, (flags, g, packets) in enumerate(pages):
            ogg += ogg_page(flags, g, seq, packets)
            if seq == 1:
                setup_at = len(ogg)
        return ogg, [ch[:granule] for ch in pcm], setup_at, len(setup)


def lengths(*runs):
    return [n for n, count in runs for _ in range(count)]


def vectors():
    # The floor books hold the steps between coefficients. Coefficients evenly
    # spaced over 0 to pi make a flat curve, so the steps vary a little around
    # pi / (order + 1).
    classes = Book(2, [2] * 4)
    values = Book(2, lengths((4, 7), (5, 18)), 1, -2.0, 1.0, 0, [0, 1, 2, 3, 4])
    one9 = Book(1, [3] * 8, 1, 0.30078125, 0.00390625, 1, list(range(8)))
    three9 = Book(3, lengths((4, 5), (5, 22)), 1, 0.296875, 0.015625, 1, [2, 0, 1])
    one12 = Book(1, [3] * 8, 1, 0.2265625, 0.00390625, 1, list(range(8)))
    three12 = Book(3, lengths((4, 5), (5, 22)), 1, 0.2265625, 0.015625, 1, [2, 0, 1])
    rng = Lcg(77)
    sparse_len = [0] * 64
    for i, n in enumerate([4, 3, 4, 4, 3, 4, 4, 3, 4, 4, 3, 4]):
        sparse_len[i * 5 + 3] = n
    four = Book(4, sparse_len, 2, 0.2734375, 0.00390625, 1, [rng.below(8) for _ in range(64 * 4)])
    zero = Book(1, [1, 1], 1, 0.0, 0.25, 1, [0, 0])

    longs = [0, 0, 1, 1, 0, 1, 0, 0, 0, 1, 1, 1, 1, 0, 0, 1] * 3

    mono = Stream((64, 256), 1, 22050, [classes, values, one9, three9, one12, three12],
                  [Floor0(9, 22050, 32, 10, 60, [2, 3], -24),
                   Floor0(12, 22050, 128, 12, 70, [4, 5], -30)],
                  [Residue(0, 32, 8, 0, 1), Residue(0, 120, 8, 0, 1)], 0)
    stereo = Stream((128, 256), 2, 44100, [classes, values, four],
                    [FlatFloor1(), Floor0(10, 44100, 200, 27, 70, [2], -30)],
                    [Residue(1, 32, 8, 0, 1), Residue(2, 240, 16, 0, 1)], 1)
    pole = Stream((64, 256), 1, 8000, [classes, values, zero],
                  [Floor0(3, 8000, 16, 8, 100, [2], -30), Floor0(4, 8000, 16, 8, 100, [2], -30)],
                  [Residue(1, 32, 8, 0, 1), Residue(1, 128, 8, 0, 1)], 0)
    return [
        ("mono", mono, mono.make(1, longs, {7: [0], 11: [0], 12: [0]}, [16, 19], 5, 10), 0),
        ("stereo", stereo, stereo.make(2, longs, {3: [0], 6: [1], 10: [1], 14: [0, 1], 18: [0, 1]}, [27], 4, 37), 1),
        ("pole", pole, pole.make(3, [0, 0, 1, 1, 0, 1], {}, [], 3, 0), None),
    ]


def c_array(kind, name, data, fmt, per_line):
    lines = ["static const %s %s[%d] = {" % (kind, name, len(data))]
    for i in range(0, len(data), per_line):
        lines.append("\t" + ", ".join(fmt % v for v in data[i:i + per_line]) + ",")
    return "\n".join(lines + ["};\n"])


def main():
    made = vectors()
    if sys.argv[1] == "--ogg":
        for name, _, (ogg, pcm, _, _), _ in made:
            with open(os.path.join(sys.argv[2], name + ".ogg"), "wb") as f:
                f.write(ogg)
        return
    parts, table = [], []
    for name, s, (ogg, pcm, setup_at, setup_len), floor in made:
        parts.append(c_array("unsigned char", "f0v_" + name, ogg, "0x%02x", 16))
        if floor is None:
            continue
        flat = [v * 32768 for frame in zip(*pcm) for v in frame]
        assert 2000 < max(abs(v) for v in flat) < 32000
        parts.append(c_array("short", "f0v_%s_pcm" % name, [int(math.floor(v + .5)) for v in flat], "%d", 16))
        table.append('\t{ "%s", f0v_%s, sizeof(f0v_%s), f0v_%s_pcm, %d, %d, %d, %d, %d, %d, %d },'
                     % (name, name, name, name, len(pcm[0]), s.channels, s.rate, setup_at, setup_len,
                        56 + s.floors[floor].header_bit, len(s.books)))
    with open(sys.argv[1], "w") as f:
        f.write("/* SPDX-License-Identifier: MIT\n"
                " * Copyright (c) 2026 Sandbox Mode\n"
                " *\n"
                " * Part of libtabby, under the MIT license. The full text is in LICENSE.\n"
                " */\n\n"
                "/* Vorbis streams with floor 0, and what they decode to, made by\n"
                " * tools/gen-vorbis-floor0-vectors.py. The script says what's in each. */\n\n")
        f.write("\n".join(parts))
        f.write("\nstatic const struct f0v_vector {\n"
                "\tconst char *name;\n"
                "\tconst unsigned char *data;\n"
                "\tsize_t size;\n"
                "\tconst short *pcm;   /* interleaved */\n"
                "\tint frames, channels, rate;\n"
                "\tint setup_page;     /* offset of the page with the setup header, alone on it */\n"
                "\tint setup_len;      /* length of that packet */\n"
                "\tint floor_bit;      /* where a floor 0's order field is, in bits from the packet's start */\n"
                "\tint books;\n"
                "} f0v_vectors[] = {\n" + "\n".join(table) + "\n};\n")


main()
