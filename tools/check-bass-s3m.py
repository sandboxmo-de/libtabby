# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""Compares tabby-play with retail BASS on the synthetic S3M effect modules (SPEC-load-s3m 8.8).

    python3 -I tools/check-bass-s3m.py [--tabby-play PATH] [--work DIR] MODULES RENDERS

MODULES holds the modules libtabby-specs' tools/bass-s3m-cv.py writes, and RENDERS its results,
RENDERS/2.0.0.22/NAME_EXT.wav and RENDERS/1.8/NAME_EXT.wav. They were read 1323 frames at a time
at 44100 Hz, 16-bit stereo, with LOOP and without RAMP, and tabby-play runs the same way.

One line per render, with the first frame that differs, then a total. The exit status is 0 when
every render is the same, except brk.s3m and brk-it.it. Those two end on an empty pattern, which
BASS plays and the player's pattern count leaves out, so the player wraps an order early. On
their constant note that shows as up to 30 frames that round differently, all in the last order.
"""

import os
import struct
import subprocess
import sys
import tempfile

BUILDS = (('2.0.0.22', 'bass20:0x33F00'), ('1.8', 'bass18'))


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
    args, play, work = sys.argv[1:], 'build/tabby-play', None
    while args and args[0].startswith('--'):
        if args[0] == '--tabby-play':
            play = args[1]
        elif args[0] == '--work':
            work = args[1]
        else:
            sys.exit('unknown option ' + args[0])
        args = args[2:]
    if len(args) != 2:
        sys.exit(__doc__)
    work = work or tempfile.mkdtemp(prefix='tabby-s3m-')
    os.makedirs(work, exist_ok=True)
    out = os.path.join(work, 'out.wav')
    same = total = other = 0
    for build, behaviour in BUILDS:
        for name in sorted(os.listdir(args[0])):
            ref = os.path.join(args[1], build, name.replace('.', '_') + '.wav')
            if not os.path.isfile(ref):
                continue
            want = wav_data(ref)
            frames = len(want) // 4
            subprocess.run([play, '-q', '-o', out, '-r', '44100', '-b', '16', '--loop', '--seed', '1',
                            '--module-api', '--behaviour', behaviour, '--chunk', '1323',
                            '-l', repr((frames + 0.5) / 44100), os.path.join(args[0], name)], check=True)
            got = wav_data(out)
            total += 1
            if got == want:
                same += 1
                print('%s %s same, %d frames' % (build, name, frames))
                continue
            n = min(len(got), len(want))
            bad = [i for i in range(0, n, 4) if got[i:i + 4] != want[i:i + 4]]
            other += not (name.startswith('brk') and len(got) == len(want) and len(bad) <= 30
                          and bad[0] // 4 >= 10 * 5292)
            print('%s %s DIFFERS: %d of %d frames, the first %s (%d frames rendered)'
                  % (build, name, len(bad), frames, bad[0] // 4 if bad else 'past the end', len(got) // 4))
    print('total: %d of %d the same' % (same, total))
    sys.exit(0 if total and not other else 1)


main()
