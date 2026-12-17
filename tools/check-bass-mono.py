# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.

"""Checks tabby-play's mono renders against the traced BASS mono hashes (SPEC-player-bass 6.6).

    python3 -I tools/check-bass-mono.py [--tabby-play PATH] [--work DIR] [--known PATH]... TSV ROOT...

TSV is one of libtabby-specs' traces/bass-mono-*.tsv: the module's path, its sha256, the sha256
of BASS's mono render, and a comparison column this script doesn't read. The rule set comes from
the file name (2.0.0.22 is bass20, 1.8 is bass18). Each ROOT is either a folder the TSV's paths
are relative to, or PREFIX=FOLDER, which stands for the paths that start with PREFIX/.

Each module is rendered as the trace was: 44100 Hz, 16-bit, mono, with LOOP and the rule set's
preset (which has RAMP for bass20 and not for bass18), 4096 frames a read, 88200 frames (the
reference wrote them under a one-second stereo header). The hash is compared two ways, over the
data alone and over the whole WAV with that stereo header, and the line says which one matched.

One line per module: match, differ, missing (no file at any root), changed (the file's sha256
isn't the traced one) or error, then a total. --known names a TSV path whose difference is
expected: it's reported as "known" when it differs and doesn't fail the run, and as "match
(known)" if it matches after all. The gate passes --known bass-tools/synth/silence.it, whose
2.0.0.22 trace has no reference hash. The exit status is 0 when every module matched or is known.
"""

import hashlib
import os
import struct
import subprocess
import sys
import tempfile

FRAMES = 88200


def stereo_header(data_bytes):
    # what the reference wrote: a 44100 Hz 16-bit stereo header over the mono values
    return (b'RIFF' + struct.pack('<I', 36 + data_bytes) + b'WAVEfmt ' +
            struct.pack('<IHHIIHH', 16, 1, 2, 44100, 44100 * 4, 4, 16) +
            b'data' + struct.pack('<I', data_bytes))


def wav_data(path):
    d = open(path, 'rb').read()
    i = 12
    while i + 8 <= len(d):
        cid, n = d[i:i + 4], struct.unpack('<I', d[i + 4:i + 8])[0]
        if cid == b'data':
            return d[i + 8:i + 8 + n]
        i += 8 + n + (n & 1)
    raise ValueError('no data chunk')


def find(rel, roots):
    for root in roots:
        if '=' in root:
            prefix, folder = root.split('=', 1)
            prefix = prefix.rstrip('/') + '/'
            if rel.startswith(prefix):
                p = os.path.join(folder, rel[len(prefix):])
                if os.path.isfile(p):
                    return p
        else:
            p = os.path.join(root, rel)
            if os.path.isfile(p):
                return p
    return None


def main():
    args = sys.argv[1:]
    play, work, known = 'build/tabby-play', None, set()
    while args and args[0].startswith('--'):
        if args[0] == '--tabby-play':
            play = args[1]
        elif args[0] == '--work':
            work = args[1]
        elif args[0] == '--known':
            known.add(args[1])
        else:
            sys.exit('unknown option ' + args[0])
        args = args[2:]
    if len(args) < 2:
        sys.exit(__doc__)
    tsv, roots = args[0], args[1:]
    ruleset = 'bass18' if '1.8' in os.path.basename(tsv) else 'bass20'
    work = work or tempfile.mkdtemp(prefix='tabby-mono-')
    os.makedirs(work, exist_ok=True)
    out = os.path.join(work, 'mono.wav')

    counts = {}
    for line in open(tsv):
        if line.startswith('#') or not line.strip():
            continue
        f = line.rstrip('\n').split('\t')
        rel, mod_sha, want = f[0], f[1], f[2]
        path = find(rel, roots)
        if not path:
            result = 'missing'
        elif hashlib.sha256(open(path, 'rb').read()).hexdigest() != mod_sha:
            result = 'changed'
        else:
            r = subprocess.run([play, '-q', '-o', out, '-r', '44100', '-c', '1', '-b', '16', '--loop',
                                '-l', '2', '--chunk', '4096', '--behaviour', ruleset, path],
                               stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
            if r.returncode:
                result = 'error ' + r.stderr.strip().replace('\n', ' ')
            else:
                data = wav_data(out)
                if hashlib.sha256(data).hexdigest() == want:
                    result = 'match data'
                elif hashlib.sha256(stereo_header(len(data)) + data).hexdigest() == want:
                    result = 'match file'
                else:
                    result = 'differ (%d frames)' % (len(data) // 2)
        if rel in known:
            result = 'match (known)' if result.startswith('match') else 'known ' + result
        print('%s\t%s' % (rel, result), flush=True)
        key = result.split()[0]
        counts[key] = counts.get(key, 0) + 1
    print('total %s: %s' % (ruleset, ', '.join('%d %s' % (v, k) for k, v in sorted(counts.items()))))
    sys.exit(0 if set(counts) <= {'match', 'known'} else 1)


main()
