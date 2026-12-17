# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""The WAV half of the pattern-loop seek gate (TESTPLAN-players 6, SPEC-player-bass 6.7).

    python3 -I tools/check-bass-posloop.py [--player-test PATH] [--call FRAMES] [--work DIR]
                                           MODULES RENDERS

MODULES is the folder with the traced posloop.it and posloop.xm. RENDERS holds the reference
WAVs as <build>/<fmt>_<scenario>.wav, with build 2.0.0.22 (checked as bass20) or 1.8 (bass18).
Each scenario is rendered by player-test posloop-wav, in calls of up to FRAMES frames (default
4096, the probe's 16384-byte reads) that also stop at every multiple of 1323 frames, where the
probe logs the position, and the sha256 of its data chunk is compared with the reference's.
The row sequences are checked by player-test posloop, which make check runs.

One line per run: match, differ (with the first differing frame), or missing, then a total. The
exit status is 0 when every run matched.
"""

import hashlib
import os
import struct
import subprocess
import sys
import tempfile

BUILDS = {'2.0.0.22': 'bass20', '1.8': 'bass18'}
SCENARIOS = ('nat', 'early', 'k01', 'c01', 'k03', 'c03', 'k10', 'c10', 'k20', 'c20')


def wav_data(path):
    d = open(path, 'rb').read()
    i = 12
    while i + 8 <= len(d):
        cid, n = d[i:i + 4], struct.unpack('<I', d[i + 4:i + 8])[0]
        if cid == b'data':
            return d[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    raise ValueError('no data chunk in ' + path)


def main():
    args = sys.argv[1:]
    test, call, work = 'build/test/player-test', '4096', None
    while args and args[0].startswith('--'):
        if args[0] == '--player-test':
            test = args[1]
        elif args[0] == '--call':
            call = args[1]
        elif args[0] == '--work':
            work = args[1]
        else:
            sys.exit('unknown option ' + args[0])
        args = args[2:]
    if len(args) != 2:
        sys.exit(__doc__)
    modules, renders = args
    work = work or tempfile.mkdtemp(prefix='tabby-posloop-')
    os.makedirs(work, exist_ok=True)
    counts = {}
    for build, ruleset in BUILDS.items():
        for fmt in ('it', 'xm'):
            for name in SCENARIOS:
                ref = os.path.join(renders, build, '%s_%s.wav' % (fmt, name))
                mod = os.path.join(modules, 'posloop.' + fmt)
                out = os.path.join(work, '%s_%s_%s.wav' % (build, fmt, name))
                if not os.path.isfile(ref) or not os.path.isfile(mod):
                    result = 'missing'
                else:
                    r = subprocess.run([test, 'posloop-wav', mod, ruleset, name, call, out],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
                    if r.returncode:
                        result = 'error ' + r.stderr.strip()
                    else:
                        a, b = wav_data(out), wav_data(ref)
                        if hashlib.sha256(a).digest() == hashlib.sha256(b).digest():
                            result = 'match'
                        else:
                            n = min(len(a), len(b)) // 4
                            first = next((i for i in range(n) if a[4 * i:4 * i + 4] != b[4 * i:4 * i + 4]), n)
                            result = 'differ (frames %d and %d, first at %d)' % (len(a) // 4, len(b) // 4, first)
                print('%s %s_%s\t%s' % (build, fmt, name, result), flush=True)
                key = result.split()[0]
                counts[key] = counts.get(key, 0) + 1
    print('total: ' + ', '.join('%d %s' % (v, k) for k, v in sorted(counts.items())))
    sys.exit(0 if set(counts) == {'match'} else 1)


main()
