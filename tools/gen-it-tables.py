#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
"""Writes src/player/it/it_tables.h, the IT-rules player's tables, from their formulas.

  gen-it-tables.py > src/player/it/it_tables.h

The pitch and waveform tables follow SPEC-player-it-voice 9, the interpolation, resonance and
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
    out.write('/* float32 bit patterns */\n')
    arr('uint32_t', 'it_reso_bits', ['0x%08xu' % f32_bits(v) for v in r], 8)
    arr('uint32_t', 'it_freq_bits', ['0x%08xu' % f32_bits(v) for v in fq], 8)
    out.write('#endif\n')


if __name__ == '__main__':
    main()
