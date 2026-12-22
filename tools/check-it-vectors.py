#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks the IT-rules player against the tick-dump, render, jump, MIDI and Gaussian vectors
(TESTPLAN-players 8).

    check-it-vectors.py TOOL VECTORS_DIR MODULES_DIR [--only CASE,...] [--kinds start,middle,...]
                        [-j N] [-v] [--tracker-compat] [--cases TSV,DIR]

TOOL is build/it-tick-dump. VECTORS_DIR holds VECTORS.tsv, JUMP-VECTORS.tsv and
MIDI-VECTORS.tsv; MODULES_DIR the synthetic modules' files/ folder. DUMP-IGNORE.tsv in
the folder above that names dump fields to leave out. Kinds: start, middle, render (512 and
16384 frames per call, plus the other sizes listed), jump, midi, gaussian (the renders again
with Gaussian interpolation, from GAUSSIAN-VECTORS.tsv), events (mutes, solo and voice limits
and notes played by hand between render calls, from EVENT-VECTORS.tsv, with their MIDI logs).
Prints one line per check and a count per kind.

--tracker-compat turns that option on and expects the reference build's own results, which are in
the fork columns where the two differ. It does start, middle and render, without the cases that
differ because the reference depends on the call size (entry 8 of DIFFERENCES.md). --cases adds
the files of it-tracker-compat-cases.py, written to DIR, with their results in TSV. Without
--tracker-compat it's for those of it-edit-cases.py, whose slide-* files are edited first."""

import argparse
import concurrent.futures
import gzip
import hashlib
import os
import re
import subprocess
import sys
import tempfile


def read_tsv(path):
    rows = []
    head = None
    with open(path) as f:
        for line in f:
            if line.startswith('#') or not line.strip():
                continue
            parts = line.rstrip('\n').split('\t')
            if head is None:
                head = parts
                continue
            rows.append(dict(zip(head, parts)))
    return rows


def module(mdir, case):
    for ext in ('.it', '.xm', '.s3m', '.mod', '.mo3'):
        p = os.path.join(mdir, case + ext)
        if os.path.exists(p):
            return p
    return module(mdir, case)


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=3600)


def first_diff(got, want):
    """The first tick that differs: the tick line and the differing fields."""
    g = got.splitlines()
    w = want.splitlines()
    tick = None
    for i in range(max(len(g), len(w))):
        a = g[i] if i < len(g) else '<missing>'
        b = w[i] if i < len(w) else '<missing>'
        if b.startswith('tick '):
            tick = b.split()[1]
        if a == b:
            continue
        fa, fb = a.split(), b.split()
        if len(fa) == len(fb) and fa[:2] == fb[:2]:
            names = []
            last = None
            for x, y in zip(fa, fb):
                if not x.lstrip('-').isdigit() and not all(c in '0123456789abcdef' for c in x) \
                        and x == y:
                    last = x
                    continue
                if x != y:
                    names.append('%s:%s!=%s' % (last, x, y))
            return 'tick %s line %d (%s): %s' % (tick, i + 1, ' '.join(fb[:2]), ' '.join(names[:8]))
        return 'tick %s line %d: got [%s] want [%s]' % (tick, i + 1, a[:160], b[:160])
    return None


def without_untouched(got, want, start):
    """got without the channel lines the reference leaves out: a channel that isn't in the mix
    list and is as it was right after create (TESTPLAN 8.2)."""
    def ticks(text):
        out = [[]]
        for line in text.splitlines(True):
            if line.startswith('tick '):
                out.append([])
            out[-1].append(line)
        return out
    g, w = ticks(got), ticks(want)
    if got == want or len(g) != len(w):
        return got
    out = []
    for a, b in zip(g, w):
        there = {line.split()[1] for line in b if line.startswith('v ')}
        mixed = next((line.split()[2:] for line in a if line.startswith('mix ')), [])
        for line in a:
            v = line.split()[1] if line.startswith('v ') else None
            if v is None or v in there or v in mixed or line != start.get(v):
                out.append(line)
    return ''.join(out)


def dump(tool, work, args):
    """Runs the tool: its result, the dump and the channels' lines right after create."""
    out, first = os.path.join(work, 'd.txt'), os.path.join(work, 's.txt')
    r = run([tool, '--dump', out, '--start-lines', first] + args)
    if r.returncode != 0:
        return r, '', {}
    with open(out) as f:
        got = f.read()
    with open(first) as f:
        return r, got, {line.split()[1]: line for line in f}


def ignored_fields(mdir):
    """The dump fields DUMP-IGNORE.tsv, next to the modules' folder, leaves out per case. The
    reference reads memory it doesn't own there."""
    path = os.path.join(mdir, '..', 'DUMP-IGNORE.tsv')
    out = {}
    if os.path.exists(path):
        for row in read_tsv(path):
            if row['field'] != 'env.vol':
                sys.exit('DUMP-IGNORE.tsv names a field this script does not know: ' + row['field'])
            out.setdefault(row['case_id'], set()).add(row['field'])
    return out


def without_envelope_position(text):
    """The dump with the first of each voice's three env values blanked"""
    return re.sub(r'(?m)^(v .*? env )-?\d+ ', r'\1* ', text)


def dump_check(tool, vdir, mdir, case, kind, expected, ticks, ignore=(), extra=()):
    with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
        r, got, start = dump(tool, work, ['--ticks', str(ticks)] + (['--middle'] if kind == 'middle' else [])
                             + list(extra) + [module(mdir, case)])
        if r.returncode != 0:
            return False, 'tool failed: ' + r.stderr.decode()[:200]
    name = '%s.%s%s.txt.gz' % (case, kind, '.expected' if expected else '')
    with gzip.open(os.path.join(vdir, 'dumps', name), 'rt') as f:
        want = f.read()
    got = without_untouched(got, want, start)
    if 'env.vol' in ignore:
        got, want = without_envelope_position(got), without_envelope_position(want)
    if got == want:
        return True, ''
    return False, first_diff(got, want) or 'differs'


def render_check(tool, mdir, case, chunk, want, extra=()):
    r = run([tool, '--hash', '--chunk', str(chunk)] + list(extra) + [module(mdir, case)])
    got = r.stdout.decode().strip()
    return got == want, '' if got == want else 'got %s want %s' % (got, want)


def hash_check(tool, path, options, want_dump, want_render):
    """A run that has only the hash of its dump"""
    with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
        out = os.path.join(work, 'd.txt')
        r = run([tool, '--dump', out, '--ticks', '3000', '--chunk', '512'] + options + [path])
        if r.returncode != 0:
            return [('case-dump', False, 'tool failed: ' + r.stderr.decode()[:200])]
        with open(out, 'rb') as f:
            dumped = hashlib.sha256(f.read()).hexdigest() == want_dump
    got = run([tool, '--hash', '--chunk', '512'] + options + [path]).stdout.decode().strip()
    return [('case-dump', dumped, ''), ('case-render512', got == want_render, 'got ' + got)]


def jump_checks(tool, vdir, mdir, row, kinds):
    res = []
    jarg = ['--jump', '%s:%s:%s:%s' % (row['frame'], row['mode'], row['order'], row['row'])]
    path = module(mdir, row['case_id'])
    with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
        out = os.path.join(work, 'd.txt')
        log = os.path.join(work, 'm.txt')
        cmd = [tool, '--dump', out, '--chunk', '512'] + jarg
        if row['midi_sha256'] != '-':
            cmd += ['--midi-log', log]
        r = run(cmd + [path])
        with open(out) as f:
            got = f.read()
        with gzip.open(os.path.join(vdir, 'jumps', row['jump_id'] + '.txt.gz'), 'rt') as f:
            want = f.read()
        res.append(('jump-dump', got == want, '' if got == want else first_diff(got, want)))
        if row['midi_sha256'] != '-':
            with open(log, 'rb') as f:
                h = hashlib.sha256(f.read()).hexdigest()
            res.append(('jump-midi', h == row['midi_sha256'], ''))
    for n in (1, 7, 512):
        ok, why = render_check(tool, mdir, row['case_id'], n, row['render%d' % n], jarg)
        res.append(('jump-render%d' % n, ok, why))
    return res


def event_checks(tool, vdir, mdir, row, noted):
    """Dumps at 512 frames per call, and renders at every size. A noted run is one where the
    player lets the voices' last values decay at a stop on purpose: it's compared with them
    dropped, and counted apart."""
    res = []
    extra = row['options'].split() + (['--stop-drops-tails'] if noted else [])
    prefix = 'noted-' if noted else 'event-'
    path = module(mdir, row['case_id'])
    with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
        r, got, start = dump(tool, work, ['--chunk', '512'] + extra + [path])
        name = row['run_id'] + ('.txt.gz' if row['status'] == 'fork' else '.expected.txt.gz')
        with gzip.open(os.path.join(vdir, 'events', name), 'rt') as f:
            want = f.read()
        got = without_untouched(got, want, start)
        res.append((prefix + 'dump', got == want, '' if got == want else first_diff(got, want)))
    for n in (1, 7, 512, 997, 16384):
        if row['render%d' % n] != '-':
            ok, why = render_check(tool, mdir, row['case_id'], n, row['render%d' % n], extra)
            res.append((prefix + 'render%d' % n, ok, why))
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('tool')
    ap.add_argument('vectors')
    ap.add_argument('modules')
    ap.add_argument('--only')
    ap.add_argument('--kinds', default='start,middle,render,jump,midi,gaussian,events')
    ap.add_argument('-j', type=int, default=2)
    ap.add_argument('-v', action='store_true')
    ap.add_argument('--tracker-compat', action='store_true')
    ap.add_argument('--cases')
    a = ap.parse_args()
    kinds = set(a.kinds.split(','))
    compat = ['--tracker-compat'] if a.tracker_compat else []
    if compat:
        kinds &= {'start', 'middle', 'render'}
    only = set(a.only.split(',')) if a.only else None

    jobs = []
    ignore = ignored_fields(a.modules)
    for row in read_tsv(os.path.join(a.vectors, 'VECTORS.tsv')):
        case = row['case_id']
        if only and case not in only:
            continue
        expected = row['status'] != 'fork'
        if compat and expected:
            if 'entry 8' in row['status']:
                continue
            expected = False
            for col in ('render512', 'render16384', 'render_other'):
                if row['fork_' + col] != '-':
                    row[col] = row['fork_' + col]
        if 'start' in kinds:
            jobs.append(('start', case, lambda c=case, e=expected, t=row['start_ticks']:
                         dump_check(a.tool, a.vectors, a.modules, c, 'start', e and os.path.exists(
                             os.path.join(a.vectors, 'dumps', c + '.start.expected.txt.gz')), 3000, ignore.get(c, ()), compat)))
        if 'middle' in kinds and row['middle_sha256'] != '-':
            jobs.append(('middle', case, lambda c=case, e=expected:
                         dump_check(a.tool, a.vectors, a.modules, c, 'middle', e and os.path.exists(
                             os.path.join(a.vectors, 'dumps', c + '.middle.expected.txt.gz')), 500, ignore.get(c, ()), compat)))
        if 'render' in kinds:
            for n, col in ((512, 'render512'), (16384, 'render16384')):
                if row[col] != '-':
                    jobs.append(('render%d' % n, case, lambda c=case, n=n, w=row[col]:
                                 render_check(a.tool, a.modules, c, n, w, compat)))
            if row['render_other'] != '-':
                for item in row['render_other'].split(','):
                    n, w = item.split('=', 1)
                    jobs.append(('render' + n, case, lambda c=case, n=n, w=w:
                                 render_check(a.tool, a.modules, c, int(n), w, compat)))
    if a.cases:
        tsv, folder = a.cases.split(',')
        for row in read_tsv(tsv):
            slides = ['--note-slides'] if row['case'].startswith('slide-') else []
            options = compat + slides + ([] if row['options'] == '-' else row['options'].split())
            jobs.append(('case', row['case'] + ' ' + row['options'], lambda r=row, o=options: hash_check(
                a.tool, module(folder, r['case']), o, r['dump_sha256'], r['render512'])))
    if 'jump' in kinds and os.path.exists(os.path.join(a.vectors, 'JUMP-VECTORS.tsv')):
        for row in read_tsv(os.path.join(a.vectors, 'JUMP-VECTORS.tsv')):
            if only and row['case_id'] not in only and row['jump_id'] not in only:
                continue
            jobs.append(('jump', row['jump_id'], lambda r=row: jump_checks(a.tool, a.vectors, a.modules, r,
                                                                           kinds)))
    if 'midi' in kinds and os.path.exists(os.path.join(a.vectors, 'EVENT-MIDI.tsv')):
        runs = {r['run_id']: r for r in read_tsv(os.path.join(a.vectors, 'EVENT-VECTORS.tsv'))}
        for row in read_tsv(os.path.join(a.vectors, 'EVENT-MIDI.tsv')):
            ev = runs[row['run_id']]
            if only and ev['case_id'] not in only and row['run_id'] not in only:
                continue

            def event_midi(ev=ev, w=row['midi_sha256']):
                with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
                    log = os.path.join(work, 'm.txt')
                    run([a.tool, '--midi-log', log, '--chunk', '512'] + ev['options'].split()
                        + [module(a.modules, ev['case_id'])])
                    with open(log, 'rb') as f:
                        h = hashlib.sha256(f.read()).hexdigest()
                return h == w, ''
            jobs.append(('event-midi', row['run_id'], event_midi))
    if 'events' in kinds and os.path.exists(os.path.join(a.vectors, 'EVENT-VECTORS.tsv')):
        path = os.path.join(a.modules, '..', 'EVENT-NOTES.tsv')
        notes = {r['run_id'] for r in read_tsv(path)} if os.path.exists(path) else set()
        for row in read_tsv(os.path.join(a.vectors, 'EVENT-VECTORS.tsv')):
            if only and row['case_id'] not in only and row['run_id'] not in only:
                continue
            jobs.append(('events', row['run_id'], lambda r=row: event_checks(
                a.tool, a.vectors, a.modules, r, r['run_id'] in notes)))
    if 'midi' in kinds and os.path.exists(os.path.join(a.vectors, 'MIDI-VECTORS.tsv')):
        for row in read_tsv(os.path.join(a.vectors, 'MIDI-VECTORS.tsv')):
            case = row['case_id']
            if only and case not in only:
                continue

            def midi(c=case, w=row['midi_sha256']):
                with tempfile.TemporaryDirectory(prefix='it-vec-') as work:
                    log = os.path.join(work, 'm.txt')
                    run([a.tool, '--midi-log', log, '--chunk', '512', module(a.modules, c)])
                    with open(log, 'rb') as f:
                        h = hashlib.sha256(f.read()).hexdigest()
                return h == w, ''
            jobs.append(('midi', case, midi))

    if 'gaussian' in kinds and os.path.exists(os.path.join(a.vectors, 'GAUSSIAN-VECTORS.tsv')):
        for row in read_tsv(os.path.join(a.vectors, 'GAUSSIAN-VECTORS.tsv')):
            case = row['case_id']
            if only and case not in only:
                continue
            sizes = [(512, row['render512']), (16384, row['render16384'])]
            if row['render_other'] != '-':
                sizes += [(int(n), w) for n, w in (i.split('=', 1) for i in row['render_other'].split(','))]
            for n, w in sizes:
                jobs.append(('gaussian%d' % n, case, lambda c=case, n=n, w=w:
                             render_check(a.tool, a.modules, c, n, w, ['--interp', '4'])))

    counts = {}
    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        futs = [(k, c, ex.submit(f)) for k, c, f in jobs]
        for kind, case, fut in futs:
            r = fut.result()
            items = r if isinstance(r, list) else [(kind, r[0], r[1])]
            for k, ok, why in items:
                c = counts.setdefault(k, [0, 0])
                c[0 if ok else 1] += 1
                if not ok or a.v:
                    print('%s %s %s %s' % ('ok  ' if ok else 'FAIL', k, case, why or ''))
                    sys.stdout.flush()
    for k in sorted(counts):
        print('%-14s pass %d fail %d' % (k, counts[k][0], counts[k][1]))


if __name__ == '__main__':
    main()
