# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""Checks the left side of surround stereo renders against the traced BASS mono hashes.

    python3 -I tools/check-bass-surround.py [--tabby-play PATH] [--work DIR] [--known PATH]... [--only REGEX] TSV ROOT...

BASS's mono mix gives every voice a surround voice's left gain (SPEC-player-bass 6.6), so the
left channel of a stereo render where every channel is surround should equal the mono render.
This checks the stereo path against the same traces as tools/check-bass-mono.py, and takes the
same TSV, ROOT and --known arguments.

For each IT module the script writes a copy into the work folder with the 64 channel pan bytes
(header offsets 0x40 to 0x7F) set to 100, surround, keeping each byte's mute bit. It renders the
copy in stereo with the trace's settings (44100 Hz, 16-bit, LOOP, the rule set's preset, 4096
frames a read, 88200 frames) and hashes the left channel's values, over the data alone and
under the stereo header the mono reference was written with, as tools/check-bass-mono.py does. A module whose patterns or
instruments set a pan of their own takes the voice out of surround, so a difference here isn't
necessarily a fault; tools/check-bass-mono.py is the gate for the mono mix itself.

--only keeps the trace entries whose path matches REGEX (Python re.search). The gate runs the
filter, MIDI-config, set-volume-with-delay and tremor modules:
--only 'filter_zmid|filter_c|midicfg|setvol_delay|tremor_it'. Over the whole trace, modules that
set pans of their own (pan, random pan, NNA and loader tests) differ, as they should.

One line per module: match, differ, missing, changed, skipped (not IT) or error, then a total.
The exit status is 0 when every module matched, is known, or was skipped.
"""

import hashlib
import os
import re
import subprocess
import sys
import tempfile


def mono_helpers():
    # check-bass-mono.py calls main() at the end, so run its source up to that call
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'check-bass-mono.py')
    src = open(path).read()
    src = src[:src.rindex('\nmain()')]
    parts = {}
    exec(compile(src, path, 'exec'), parts)
    return parts['find'], parts['wav_data'], parts['stereo_header']


def main():
    find, wav_data, stereo_header = mono_helpers()
    args = sys.argv[1:]
    play, work, known, only = 'build/tabby-play', None, set(), None
    while args and args[0].startswith('--'):
        if args[0] == '--tabby-play':
            play = args[1]
        elif args[0] == '--work':
            work = args[1]
        elif args[0] == '--known':
            known.add(args[1])
        elif args[0] == '--only':
            only = re.compile(args[1])
        else:
            sys.exit('unknown option ' + args[0])
        args = args[2:]
    if len(args) < 2:
        sys.exit(__doc__)
    tsv, roots = args[0], args[1:]
    ruleset = 'bass18' if '1.8' in os.path.basename(tsv) else 'bass20'
    work = work or tempfile.mkdtemp(prefix='tabby-surround-')
    os.makedirs(work, exist_ok=True)
    copy, out = os.path.join(work, 'surround.it'), os.path.join(work, 'stereo.wav')

    counts = {}
    for line in open(tsv):
        if line.startswith('#') or not line.strip():
            continue
        f = line.rstrip('\n').split('\t')
        rel, mod_sha, want = f[0], f[1], f[2]
        if only and not only.search(rel):
            continue
        path = find(rel, roots)
        if not path:
            result = 'missing'
        else:
            b = bytearray(open(path, 'rb').read())
            if hashlib.sha256(b).hexdigest() != mod_sha:
                result = 'changed'
            elif b[:4] != b'IMPM' or len(b) < 0x80:
                result = 'skipped'
            else:
                for k in range(64):
                    b[0x40 + k] = 100 | (b[0x40 + k] & 0x80)
                open(copy, 'wb').write(b)
                r = subprocess.run([play, '-q', '-o', out, '-r', '44100', '-c', '2', '-b', '16', '--loop',
                                    '-l', '2', '--chunk', '4096', '--behaviour', ruleset, copy],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
                if r.returncode:
                    result = 'error ' + r.stderr.strip().replace('\n', ' ')
                else:
                    data = wav_data(out)
                    left = b''.join(data[i:i + 2] for i in range(0, len(data), 4))
                    if hashlib.sha256(left).hexdigest() == want:
                        result = 'match data'
                    elif hashlib.sha256(stereo_header(len(left)) + left).hexdigest() == want:
                        result = 'match file'
                    else:
                        result = 'differ'
        if rel in known:
            result = 'match (known)' if result.startswith('match') else 'known ' + result
        print('%s\t%s' % (rel, result), flush=True)
        key = result.split()[0]
        counts[key] = counts.get(key, 0) + 1
    print('total %s surround: %s' % (ruleset, ', '.join('%d %s' % (v, k) for k, v in sorted(counts.items()))))
    sys.exit(0 if set(counts) <= {'match', 'known', 'skipped'} else 1)


main()
