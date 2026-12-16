# Bundled decoders

These are the MP3 and Vorbis decoders behind the decode call
(docs/decode-api.md). See the comments at the top of
src/decode/decode-mp3.c and src/decode/decode-vorbis.c for how they're
built. They're the only third-party files in libtabby: minimp3 is CC0 and
stb_vorbis is used under its public-domain option, so neither needs a
notice in a program that links them. Each folder keeps its licence text.

They're the same upstream versions, with the same changes, that libopenmpt
0.8.9 bundles in its `include/minimp3` and `include/stb_vorbis` folders, so a
sample decoded here comes out the same as it does in libopenmpt. The files
are byte-for-byte copies of libopenmpt 0.8.9's copies. Neither file is
compiled on its own: src/decode/decode-mp3.c and src/decode/decode-vorbis.c
include them.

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
- sha256 of the copy here:
  c09188ae9cde711950ab24031074cbf5ded592a3561d4792436a7d5566b6f305

To check the files against upstream, fetch the two upstream files at the
commits above and diff them; the minimp3 files should be identical and the
stb_vorbis diff should show only the four `// OpenMPT` changes.
