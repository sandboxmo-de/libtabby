#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
"""Writes src/player/it/it_tables.h, the IT-rules player's tables.

  gen-it-tables.py > src/player/it/it_tables.h

The Gaussian table is data, listed here; the others are formulas. The pitch and waveform
tables follow SPEC-player-it-voice 9, the interpolation, resonance and
corner-frequency tables SPEC-player-it-mixer 3.2 and 5.1. Each table is checked against the
sha256 the specs pin before anything is written; a mismatch stops the script with exit 1.
The corner frequencies need mpmath for a correctly rounded exp2.
"""

import hashlib
import math
import struct
import sys
from decimal import Decimal, getcontext, ROUND_FLOOR, ROUND_HALF_EVEN

getcontext().prec = 60


def pow2(num, den):
    q, r = divmod(num, den)
    whole = Decimal(2) ** q
    if r == 0:
        return whole
    return whole * (Decimal(2).ln() * Decimal(r) / Decimal(den)).exp()


def floor_dec(x):
    return int(x.to_integral_value(rounding=ROUND_FLOOR))


def round_dec(x):
    return int(x.to_integral_value(rounding=ROUND_HALF_EVEN))


def coarse_up():
    return [floor_dec(65536 * pow2(n, 192)) for n in range(256)]


def coarse_down():
    return [floor_dec(65536 * pow2(-n, 192)) for n in range(256)]


def fine_up():
    return [round_dec(65536 * pow2(n, 768)) for n in range(16)]


def fine_down():
    t = [round_dec(65536 * pow2(-n, 768)) for n in range(16)]
    t[0], t[11], t[15] = 65535, 64888, 64645
    return t


def sine():
    return [int(round(64 * math.sin(2 * math.pi * i / 256))) for i in range(256)]


def f32(x):
    return struct.unpack('<f', struct.pack('<f', x))[0]


def f32_bits(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


def cubic():
    out = []
    for i in range(1024):
        x = i / 1024.0
        polys = (
            (-0.5 * x * x * x) + (1.0 * x * x) - (0.5 * x),
            (1.5 * x * x * x) - (2.5 * x * x) + 1.0,
            (-1.5 * x * x * x) + (2.0 * x * x) + (0.5 * x),
            (0.5 * x * x * x) - (0.5 * x * x),
        )
        c = [max(-16384, min(16384, int(math.floor(0.5 + 16384.0 * p)))) for p in polys]
        s = sum(c)
        if s != 16384:
            k = 0
            for j in (1, 2, 3):
                if c[j] > c[k]:
                    k = j
            c[k] += 16384 - s
        out.extend(c)
    return out


def sinc():
    out = []
    cut = f32(0.9)
    two_pi_7 = 2.0 * math.pi / 7.0
    for row in range(2049):
        ofs = f32((row - 1024) / 2048.0)
        taps = []
        for k in range(8):
            u = float(k) - ofs
            d = u - 3.5
            if abs(d) < 1e-8:
                w = cut
            else:
                win = 0.42 - 0.50 * math.cos(two_pi_7 * u) + 0.08 * math.cos(2.0 * two_pi_7 * u)
                dp = d * math.pi
                w = win * (math.sin(cut * dp) / dp)
            taps.append(f32(w))
        gain = 0.0
        for t in taps:
            gain = f32(gain + t)
        inv = f32(1.0 / gain)
        for t in taps:
            v = f32(f32(32768.0 * t) * inv)
            out.append(int(max(-32768, min(32768, math.floor(0.5 + v)))))
    return out


def reso():
    return [f32(10.0 ** (-3.0 * i / 320.0)) for i in range(128)]


def freq():
    import mpmath
    mpmath.mp.prec = 200
    k48 = 1.0 / 48.0
    return [f32(110.0 * float(mpmath.power(2, mpmath.mpf(math.fma(float(c), k48, 0.25)))))
            for c in range(256)]


# The PlayStation SPU's 512-entry Gaussian table, which has no known closed formula, as
# psx-spx documents it (https://psx-spx.consoledev.net/soundprocessingunitspu/, "Gauss table")
GAUSS = [
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 1,
    1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 5,
    5, 6, 7, 7, 8, 9, 9, 10, 11, 12, 13, 14,
    15, 16, 17, 18, 19, 21, 22, 24, 25, 27, 28, 30,
    32, 33, 35, 37, 39, 41, 44, 46, 48, 51, 53, 56,
    58, 61, 64, 67, 70, 73, 77, 80, 84, 87, 91, 95,
    99, 103, 107, 111, 116, 120, 125, 130, 135, 140, 145, 150,
    156, 161, 167, 173, 179, 186, 192, 199, 205, 212, 219, 227,
    234, 242, 250, 257, 266, 274, 283, 291, 300, 309, 319, 328,
    338, 348, 358, 369, 379, 390, 401, 412, 424, 436, 448, 460,
    473, 485, 498, 512, 525, 539, 553, 567, 582, 597, 612, 627,
    643, 659, 675, 692, 708, 726, 743, 761, 779, 797, 816, 835,
    854, 874, 894, 914, 935, 956, 977, 999, 1020, 1043, 1066, 1089,
    1112, 1136, 1160, 1184, 1209, 1234, 1260, 1286, 1312, 1339, 1366, 1394,
    1422, 1450, 1479, 1508, 1537, 1567, 1598, 1628, 1660, 1691, 1723, 1756,
    1789, 1822, 1856, 1890, 1924, 1959, 1995, 2031, 2067, 2104, 2141, 2179,
    2217, 2256, 2295, 2334, 2374, 2415, 2456, 2497, 2539, 2582, 2624, 2668,
    2712, 2756, 2801, 2846, 2892, 2938, 2985, 3032, 3079, 3128, 3176, 3225,
    3275, 3325, 3376, 3427, 3479, 3531, 3584, 3637, 3691, 3745, 3799, 3855,
    3910, 3967, 4023, 4081, 4138, 4197, 4255, 4315, 4374, 4435, 4495, 4557,
    4619, 4681, 4744, 4807, 4871, 4935, 5000, 5065, 5131, 5197, 5264, 5332,
    5399, 5468, 5536, 5606, 5676, 5746, 5817, 5888, 5959, 6032, 6104, 6177,
    6251, 6325, 6400, 6475, 6550, 6626, 6702, 6779, 6856, 6934, 7012, 7091,
    7170, 7249, 7329, 7409, 7490, 7571, 7653, 7735, 7817, 7900, 7983, 8066,
    8150, 8234, 8319, 8404, 8489, 8575, 8661, 8748, 8834, 8922, 9009, 9097,
    9185, 9273, 9362, 9451, 9541, 9630, 9720, 9811, 9901, 9992, 10083, 10174,
    10266, 10358, 10450, 10542, 10635, 10727, 10820, 10913, 11007, 11100, 11194, 11288,
    11382, 11476, 11571, 11665, 11760, 11855, 11950, 12045, 12140, 12236, 12331, 12427,
    12522, 12618, 12714, 12809, 12905, 13001, 13097, 13193, 13289, 13385, 13481, 13577,
    13673, 13769, 13865, 13961, 14056, 14152, 14248, 14343, 14439, 14534, 14630, 14725,
    14820, 14915, 15010, 15104, 15199, 15293, 15387, 15481, 15575, 15669, 15762, 15855,
    15948, 16041, 16133, 16226, 16317, 16409, 16500, 16592, 16682, 16773, 16863, 16953,
    17042, 17131, 17220, 17308, 17396, 17484, 17571, 17658, 17744, 17830, 17916, 18001,
    18086, 18170, 18254, 18337, 18420, 18502, 18584, 18665, 18746, 18826, 18905, 18985,
    19063, 19141, 19219, 19295, 19372, 19447, 19522, 19597, 19671, 19744, 19816, 19888,
    19959, 20030, 20100, 20169, 20238, 20306, 20373, 20439, 20505, 20570, 20634, 20698,
    20760, 20822, 20884, 20944, 21004, 21063, 21121, 21178, 21235, 21290, 21345, 21399,
    21452, 21505, 21556, 21607, 21657, 21706, 21754, 21801, 21848, 21893, 21938, 21982,
    22025, 22066, 22107, 22148, 22187, 22225, 22262, 22299, 22334, 22369, 22402, 22435,
    22467, 22498, 22527, 22556, 22584, 22611, 22637, 22662, 22686, 22709, 22731, 22752,
    22772, 22791, 22809, 22826, 22842, 22857, 22872, 22885, 22897, 22908, 22918, 22927,
    22935, 22942, 22948, 22953, 22957, 22960, 22962, 22963,
]


def gauss_taps():
    """The table as the mixer reads it: 256 phases of 4 taps (SPEC-player-it-mixer 3.2.3)"""
    out = []
    for i in range(256):
        out += [GAUSS[255 - i], GAUSS[511 - i], GAUSS[256 + i], GAUSS[i]]
    return out


def line_hash(name, values):
    return hashlib.sha256((name + ': ' + ' '.join(str(v) for v in values) + '\n').encode()).hexdigest()


def text_hash(text):
    return hashlib.sha256(text.encode()).hexdigest()


def main():
    t = {
        'coarse_up': coarse_up(), 'coarse_down': coarse_down(), 'fine_up': fine_up(),
        'fine_down': fine_down(), 'sine': sine(), 'cubic': cubic(), 'sinc': sinc(),
    }
    r, fq = reso(), freq()
    checks = [
        (line_hash('slide-coarse-up', t['coarse_up']), 'ab0fcdaf6ab75c22afb996ad7a2368cbe514d56fb75e146a33ad7e574b3aa1bc'),
        (line_hash('slide-coarse-down', t['coarse_down']), '74de78a9d2ee95b7009bcef1229f39db2e22e22cbeb98f8c49309d56d03b93af'),
        (line_hash('slide-fine-up', t['fine_up']), '6dd7d603cb3126703629ab30c1ca1a88031777cd1ec06905facdcf2774727e23'),
        (line_hash('slide-fine-down', t['fine_down']), '132e844929ddda9db21e5505cd7188944938ec8db22828f9beaa8a4967836134'),
        (line_hash('wave-sine', t['sine']), '9d3b2b34c9834416f625048d8a82d066d904045dcd8c81aa1a60e05f71549e2d'),
        (text_hash(''.join('%d\n' % v for v in t['cubic'])), '75062235f73550b4ab1f5e2c34f9a1ec611cfbba0b01f2d077697d3f10a51276'),
        (text_hash(''.join('%d\n' % v for v in t['sinc'])), 'b6231d87d3a0ebba575dd323412b6fe1c53d730484f09470e92a439efd212d0c'),
        (text_hash(''.join('%d\n' % v for v in gauss_taps())), '112798508a764d008191b08d59cf6cfc16f5f7730599de8c05b6c8d9fae2df6b'),
        (text_hash(''.join('%08x\n' % f32_bits(v) for v in r)), 'd8c64d447c638bfdf95f6689fe27a0939cb37f909a5d9920112de206949b478c'),
        (text_hash(''.join('%08x\n' % f32_bits(v) for v in fq)), '62b6dc89eee690b6939c4f9dd99dc6839bb6b2d0d2f96bff6468135745333f85'),
    ]
    for i, (got, want) in enumerate(checks):
        if got != want:
            sys.stderr.write('gen-it-tables: table %d hashes to %s, not %s\n' % (i, got, want))
            sys.exit(1)

    out = sys.stdout
    out.write('/* SPDX-License-Identifier: MIT\n * Copyright (c) 2026 Sandbox Mode\n *\n'
              ' * Part of libtabby, under the MIT license. The full text is in LICENSE.\n */\n\n'
              '/* Generated by tools/gen-it-tables.py; don\'t edit. The IT-rules player\'s pitch,\n'
              ' * waveform, interpolation and filter tables (SPEC-player-it-voice 9,\n'
              ' * SPEC-player-it-mixer 3.2, 5.1), each checked against the sha256 the specs pin. */\n\n'
              '#ifndef TABBY_IT_TABLES_H_\n#define TABBY_IT_TABLES_H_\n\n#include <stdint.h>\n\n')

    def arr(ctype, name, values, per=8):
        out.write('static const %s %s[%d] = {\n' % (ctype, name, len(values)))
        for i in range(0, len(values), per):
            out.write('\t' + ', '.join(str(v) for v in values[i:i + per]) + ',\n')
        out.write('};\n\n')

    arr('uint32_t', 'it_coarse_up', t['coarse_up'])
    arr('uint32_t', 'it_coarse_down', t['coarse_down'])
    arr('uint32_t', 'it_fine_up', t['fine_up'])
    arr('uint32_t', 'it_fine_down', t['fine_down'])
    arr('int8_t', 'it_sine', t['sine'], 16)
    arr('int16_t', 'it_cubic', t['cubic'], 8)
    out.write('/* 2049 phases of 8 taps */\n')
    arr('int16_t', 'it_sinc', [max(-32768, min(32767, v)) for v in t['sinc']], 8)
    out.write('/* The PlayStation SPU\'s table; phase i reads 255 - i, 511 - i, 256 + i and i */\n')
    arr('int16_t', 'it_gauss', GAUSS)
    out.write('/* float32 bit patterns */\n')
    arr('uint32_t', 'it_reso_bits', ['0x%08xu' % f32_bits(v) for v in r], 8)
    arr('uint32_t', 'it_freq_bits', ['0x%08xu' % f32_bits(v) for v in fq], 8)
    out.write('#endif\n')


if __name__ == '__main__':
    main()
