# Clean-room process

libtabby replaces GPL code (Schism Tracker's loaders, song model, player and mixer, and a port
of Dolphin's AX voice) with MIT code that produces the same output. These rules are how we keep
the GPL text out while matching its behaviour bit for bit. They apply to every session, human or
model, that writes code, specs or tests for this repository.

The reasoning behind them is in the project's clean-room plan. This file is the working version.

## Roles

There are three kinds of work:

- **Spec writing.** Reading the reference sources (GPL code, decompiled code, driver
  disassembly) and writing prose behaviour specs from them.
- **Implementing.** Writing libtabby code from the released specs and the readable material
  listed below.
- **Verifying.** Running the harnesses, including the GPL reference builds as black boxes, and
  reporting facts.

Roles are per area, not per person or session. A session may write specs in one area and
implement a different one. It doesn't implement an area it wrote the spec for, and while
implementing it doesn't open the forbidden sources for that area.

A session that implements starts fresh. It isn't a fork or a resumed copy of a session that read
the forbidden sources for the same area.

Isolation rests on these rules and on read logs. There's no separate account or container, so
the read log is the record that the rules were kept.

## What implementers may read

- The released specs, at a pinned version. Record the version (commit or date) in the read log.
- This repository.
- The project's own docs (the fork's `docs/*.md`). Some of them describe ported code closely;
  they're accepted as readable anyway.
- From the BASS decomp project: `specs/` and the crafted test modules in `tests/`. Pin the spec
  commit in the read log.
- Permissively licensed sources, to understand behaviour: libopenmpt (BSD-3), OpenGOAL (ISC),
  minimp3 (CC0), stb_vorbis (MIT or public domain), dr_flac (public domain or MIT-0), CORE-MATH (MIT), ymfm (BSD-3, as a test
  reference only), and the tracker references that the reference list marks as readable
  (Impulse Tracker's released source and documentation, ft2-clone, pt2-clone, OpenMPT's test
  cases where their licence allows).
- Public documentation: format descriptions such as ITTECH.TXT and the XM, S3M and MOD format
  texts, psx-spx, Microsoft's DirectSound documentation, RFCs and similar.

Reading a permissive source doesn't mean copying from it. libtabby is MIT only: code ported from
a BSD or ISC source would bring a notice that games have to reproduce, so code isn't ported from
those either. Write it fresh from the spec. The vendored decoders (minimp3 under CC0, stb_vorbis
and dr_flac under their public-domain options) are the only third-party files in the tree, and
they stay as released, apart from the fixes listed in `src/bundled/PATCHES.md`.

## What implementers never open

- Schism Tracker's source, the fork's GPL tree, or any worktree of it.
- Dolphin's source, MAME's OPL source.
- From the BASS decomp project: the `decomp/` folder (address notes and decompiled output), its
  Ghidra projects, and the unpacked BASS images.
- The 989snd and DSE driver decomps: the decompiled output under the 989snd project's `work/`
  folder and the IRX disassembly behind the DSE specs.
- Reference material that the reference list marks "spec writers only" (GPL, or licence
  unclear).

If one of these gets opened by accident, stop, say so in the read log, and hand the area to
another session. That session redoes the work from the start.

## Specs

Spec writers may read anything, and write only prose:

- **No code.** No pseudo-code that follows a source function by function. Organise the spec by
  behaviour ("what happens on tick 0 of a row with a note and Gxx"), not by the source's
  functions. Write formulas as maths, with every width, rounding step and saturation point
  stated. Don't use identifiers from GPL source, except names that belong to a format or a
  documented interface: IT effect letters, header field names from ITTECH.TXT, OpenMPT's
  compatibility-flag names, AX parameter-block field names.
- **No copied tables.** Give a table as the formula that makes it, with its rounding rule. If no
  formula is known, give the procedure that measures it from the reference build as a black box.
  Either way, add the expected table's hash so the implementer can check their result.
- **Test vectors.** List inputs and expected outputs (hashes, or short dumps) taken by running
  the reference builds as black boxes. Outputs are facts and can be passed to implementers.
- **Sources read.** Start each spec with the list of sources its writer read.
- **Second review.** Another spec writer reads every spec before release and checks it for
  code-shaped text and copied tables.

Every spec has a checklist section covering what bit-exact output depends on: integer widths and
signedness, shifts, wrap and saturation points, order of operations; float precision, libm calls
and their rounding, float-to-integer conversion; tables; timing and how render calls are split;
event order within a tick; random number generation and draw order; initial state and end of
song; seeking and saved state; loader field mapping, clamping and sample conversion; and the
output stage (add rule, clipping, conversion, DC removal and declick).

## Verifying

Verifiers run the harnesses and may run the GPL reference builds as black boxes. What goes back
to an implementer is facts only: which test failed, the first differing frame, channel and
values, and which state-dump fields differ. When a fact points at an unclear spec, the report
goes to the spec writer, who fixes the spec, and the implementer works from the new version.

## Read logs

Every implementing session has a read log, `<area>/<session>.tsv` with a short header file next
to it, following `cleanroom/read-log-template.md`. The logs are kept in the private companion
repo next to the baselines, since they name local paths. It lists every path the
session read, searched or ran a command on, with the sha256 of each file read. The log is built
from the session transcript by a script, and a second script checks it against the allow-list
above. A session with a violation is thrown away and its area is redone by a new session. The
logs and the spec versions stay with the merge that used them.

## Similarity scans

Every merge into libtabby, and every project-owned file before it's relicensed into libtabby, is
scanned against the GPL sources (Schism at the fork's tip, Dolphin's AX files, MAME's OPL
files):

- token clone detection with identifiers normalised: a shared run of **60 or more normalised
  tokens**, outside licence headers and trivial code, is a hit;
- identifier overlap with Schism's symbol table;
- 8-word comment shingles against Schism's comments;
- numeric tables: any array of 16 or more entries identical to one in a GPL file must be made by
  a generator in this repository.

Every hit is reviewed by hand. It's either explained (both sides follow the same public format
document) or the code is rewritten by a different session. The 60-token threshold gets
calibrated once the first scans have run.

## Project-owned files

Files the project wrote itself in the GPL fork can be relicensed rather than rewritten. Each one
passes the similarity scan first, and a file with hits is rewritten instead. The relicensing is
its own commit here, recording the fork commit the file came from and the scan result. Copyright
lines of people who never touched a file are dropped from it.

## Names and rule sets

- New code uses `tabby_*` names only.
- A rule set, format or feature the build didn't compile in fails with an error that names it.
  Nothing falls back to a different rule set.

## Baselines and differences

The gates compare against frozen manifests kept in the private companion repo. A baseline
changes only through an entry in that repo's `DIFFERENCES.md`, and only the project owner
approves entries. Anyone, including an agent, can propose one.

## File headers

Every source file starts like this:

```c
/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */
```

## What stays out of the repository

No copyrighted audio, modules, sound banks or game data, and no names of games or corpus files
in committed text. Inputs are referred to by their sha256. The map from hashes to file names is
kept privately, outside the repository.

## OpenMPT test material (user decision, 2026-12-09)

Implementers may read OpenMPT's wiki test-case pages and run the OpenMPT test modules from the
references folder. Neither the modules nor any wiki text are copied into this repo; tests refer
to the modules by hash.
