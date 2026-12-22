# Bundled decoders

These are the MP3, Vorbis and FLAC decoders behind the decode call
(docs/decode-api.md). See the comments at the top of
src/decode/decode-mp3.c, src/decode/decode-vorbis.c and
src/decode/decode-flac.c for how they're built. They're the only
third-party files in libtabby: minimp3 is CC0, stb_vorbis is used under its
public-domain option and dr_flac under its public-domain option too (it
also offers MIT-0), so none of them needs a notice in a program that links
it. Each folder keeps its license text.

minimp3 and stb_vorbis are the same upstream versions, with the same changes,
that libopenmpt 0.8.9 bundles in its `include/minimp3` and
`include/stb_vorbis` folders, so a sample decoded here comes out the same as
it does in libopenmpt, apart from the Vorbis files PATCHES.md describes. They started as byte-for-byte copies of libopenmpt
0.8.9's copies; stb_vorbis has since been patched (PATCHES.md). Neither file is
compiled on its own: src/decode/decode-mp3.c and src/decode/decode-vorbis.c
include them. dr_flac comes from upstream directly (below).

## minimp3

- `minimp3/minimp3.h`, `minimp3/LICENSE` (CC0 1.0)
- Upstream: https://github.com/lieff/minimp3, commit
  2116754771b79347ad2f39127abace2a093c383e (2024-08-15)
- The files come from the fork libopenmpt uses,
  https://github.com/manxorist/minimp3, tag `openmpt-2025-11-07-v5`
  (commit ec51f21ef59ecf6d87bdcb028fe8f76fe761e0fe). That tag is lieff's
  commit above with pull requests 96, 97, 125, 126, 127 and 132 merged.
  Both files are identical to the ones at that tag and to libopenmpt's.
- sha256:
  - `minimp3.h` b8d4ec8185938792b217bcca5cbc5c59032cab76c2ed04bde14113112c91d8db
  - `LICENSE` 6a1ee543e5282cd9061881edf462e6fdab181f328da71fc2c9a6950a80e94d01
- For comparison, lieff's `minimp3.h` at 2116754 has sha256
  b43889539b9fac7401e5cd0e9a1d5b33f19547b37ffa8ec53a7b1e30c0ae50b5.

## stb_vorbis

- `stb_vorbis/stb_vorbis.c` (MIT or public domain, your choice; the text is
  at the end of the file and copied into `stb_vorbis/LICENSE`)
- Upstream: https://github.com/nothings/stb, `stb_vorbis.c` v1.22, commit
  5a0bb8b1c1b1ca3f4e2485f4114c1c8ea021b781 (2021-07-12). That file has
  sha256 4c7cb2ff1f7011e9d67950446b7eb9ca044f2e464d76bfbb0b84dd2e23e65636.
- The copy here is libopenmpt 0.8.9's, which differs from upstream by
  exactly the changes its OpenMPT.txt lists, each marked `// OpenMPT`:
  - https://github.com/nothings/stb/pull/1746 (a bounds check in the
    memory-backed seek, which the push API used here never calls);
  - `temp_alloc` falls back to `malloc` instead of `alloca` when there's no
    caller-supplied buffer;
  - the `alloca` macro is no longer redefined for MinGW;
  - `STB_VORBIS_NO_STDIO` is no longer redefined.
- Changes of our own, each marked `// libtabby`: floor type 0, fixes for
  undefined behavior on damaged files, and for valid files that decoded wrongly. PATCHES.md lists
  them with the reasons.
- sha256 of libopenmpt's copy, which the file was before our changes:
  c09188ae9cde711950ab24031074cbf5ded592a3561d4792436a7d5566b6f305
- sha256 of the copy here:
  a83b9b2a8b7ef1691f019426cbb3e2c1122d4c5a0dab0a5530315c25e329f370

To check the files against upstream, fetch the upstream files at the commits
above and diff them; the minimp3 and dr_flac files should be identical and
the stb_vorbis diff should show only the four `// OpenMPT` changes and the
`// libtabby` ones.

## dr_flac

- `dr_flac/dr_flac.h`, `dr_flac/LICENSE` (public domain, or MIT-0, your
  choice; the license file has both)
- Upstream: https://github.com/mackron/dr_libs, tag `flac-0.13.4`
  (commit 806ee9ada8ca9827b22f76827f739c290f37ba48), `dr_flac.h` v0.13.4,
  dated 2026-10-31, and `LICENSE` at the same tag. Both files are byte for
  byte what the tag holds.
- sha256:
  - `dr_flac.h` b8078eeb5d523502eb7964508cd7ec8450bc79d383bec90aa17fd9e2fefd9c24
  - `LICENSE` dd1c647e6f767f8ff4b2dfae0fed314726600a01e0cf1ef556afddd5fa96ff15
- It's a single header with its implementation behind
  `DR_FLAC_IMPLEMENTATION`. src/decode/decode-flac.c defines that and the
  options it needs before including it: no stdio, no Ogg, no SIMD, no
  assertions, every function static, and `DRFLAC_MALLOC`, `_REALLOC` and
  `_FREE` set to stubs that fail, so the file has no reference to the libc
  heap. All of dr_flac's allocation goes through the caller's allocator.
