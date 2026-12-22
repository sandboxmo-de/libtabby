# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# How two commands share IT's volume and effect columns (SPEC-load-xm 10.4 and 10.5), for the
# vector generators of the formats that have two in a cell. Worked out from the spec, independently
# of the C code. A command is (letter, parameter), with None for no command, '!' for set volume, '#k'
# and '#l' for key off and envelope position, and ')' and '(' for the note slides.

SPEEDS = [0, 1, 4, 8, 16, 32, 64, 96, 128, 255]


def fit(col, forced):
    """returns (ok, volume command, the column afterwards)"""
    c, p = col
    if c is None:
        return True, ('-', p), col
    if c == '!':
        return True, ('v', min(p, 64)), col
    if c in ('F', 'E'):
        if not forced and (p & 3 or p > 39):
            return False, None, col
        return True, ('f' if c == 'F' else 'e', min(p // 4, 9)), col
    if c == 'G':
        if p >= 0xF0:
            return True, ('g', 9), col
        for i, s in enumerate(SPEEDS):
            if (s >= p) if forced else (s == p):
                return True, ('g', i), col
        return False, None, col
    if c == 'H':
        d, s = p & 15, p & 0xF0
        if not forced and s and d:
            return False, None, col
        if s:
            return (True, ('$', 9), col) if forced else (False, None, col)
        if d or forced:
            if not forced and d > 9:
                return False, None, col
            return True, ('h', min(d, 9)), col
        return False, None, col
    if c == 'U':
        if not forced and p:
            return False, None, col
        return True, ('h', 0), col
    if c == 'X':
        return True, ('p', min(64, p * 64 // 255)), col
    if c == 'D':
        if p == 0:
            return False, None, col
        if p & 15 == 0:
            t, v = 'c', p >> 4
        elif p & 0xF0 == 0:
            t, v = 'd', p
        elif p & 15 == 15:
            t, v = 'a', p >> 4
        elif p & 0xF0 == 0xF0:
            t, v = 'b', p & 15
        else:
            return False, None, col
        if not forced and v > 9:
            return False, None, col
        return True, (t, min(v, 9)), col
    if c == 'S':
        if p >> 4 == 8:
            x = p & 15
            return True, ('p', ((x * 16 + x) + 2) >> 2), col
        if p >> 4 in (0, 1, 2, 15):
            return (True, ('-', 0), col) if forced else (False, None, col)
        return False, None, col
    if c == 'P':
        if p & 0xF0 == 0:
            if p & 15 < 10:
                return True, ('>', p & 15), col
            return False, None, ('O', p & 15)
        if p & 15 == 0:
            if p >> 4 < 10:
                return True, ('<', p >> 4), col
            return False, None, ('X', p >> 4)
        return False, None, col
    return False, None, col


RANK = ['C', 'B', 'A', 'T', 'V', 'W', 'M', 'N', 'L', 'G', 'J', 'Q', 'I', 'O', '!', 'K', 'D', 'E',
        'F', ')', '(', 'X', 'P', 'Z', 'S', 'Y', 'H', 'U', 'R', '#k', '#l', None]


def place(v, e):
    """the volume command and the effect of a cell with v for the volume column and e for the effect"""
    for attempt in range(4):
        ok, res, v = fit(v, attempt >= 2)
        if ok:
            return res, e
        e, v = v, e
    return ('-', 0), v if RANK.index(v[0]) < RANK.index(e[0]) else e
