# libtabby

TABBY is a C99 audio engine for tracker modules, sound banks and sound effects. This repository
holds the library. It's licensed under the MIT license (see `LICENSE`), and every file in it is
either MIT or a vendored third-party file that keeps its own permissive terms and needs no
notice in a binary.

## The clean-room rule

TABBY's behaviour is reconstructed from prose specifications, not from the GPL code it replaces.
Nobody who writes code for this repository reads GPL source, decompiled code or disassembly for
the area they're implementing. They work from the released specs, public format documents and
permissively licensed sources, and the tests check the result against frozen baselines from the
reference build. Every implementing session keeps a read log.

The full rules, including what may and may not be read, are in `CONTRIBUTING-CLEANROOM.md`.
Read them before opening anything outside this repository.

## Layout

| Path | What's there |
|---|---|
| `include/tabby/` | public headers: `version.h`, `config.h`, `ax.h` (the Wii AX voice renderer), `decode.h` (WAV, AU, MP3, Vorbis and FLAC to PCM, whole or a budgeted step at a time), `sfx.h` (the sound-effects voice pool), `asset.h` (effects banks with retain and release, and the event ring), `stream.h` (streamed decoding, PCM and byte rings, and the music player), `song.h` (the song model: sample banks, instrument sets and sequences, and the module importers), `edit.h` (changing a song while it plays), `player.h` (the IT-rules and BASS-rules players, with transport and recorded notes for a tracker), `preview.h` (trying samples and instruments out beside a song) |
| `ports/` | code tied to one platform, a folder each; `ports/wii/` is the software AX voice renderer and its generated polyphase table, built on every platform as part of the library; `ports/sandbox/` is an optional sound back end for the Sandbox app framework, a library of its own (see its README) |
| `src/` | library sources; `src/decode/` is the decode calls and the format readers, `src/sfx/` the effects pool with its generated tables, banks and event ring, `src/stream/` streams, rings and the music player, `src/song/` the song model, its byte and sample readers, the module importers (IT, XM, S3M, MOD, MO3, 669, MTM, STM, OKT, ULT, FAR, MDL and PSM) and what the IT-rules and BASS players derive; `src/tabby-atomic.h` has the atomics the rings use |
| `src/bundled/` | the vendored minimp3 (CC0), stb_vorbis (public domain) and dr_flac (public domain or MIT-0), as released apart from the changes to stb_vorbis in `PATCHES.md`, which include floor type 0 for files from early encoders |
| `tools/` | generators for the committed tables and test vectors, the reach check, and `tabby-dump` (the song model's structural dump; `make tabby-dump` builds it as `build/tabby-dump`) |
| `config/` | example per-project build configurations |
| `cmake/` | templates for the CMake build's config header and package config |
| `docs/` | API documents (`decode-api.md`, `sfx-api.md`, `stream-api.md`, `assets.md`) |
| `cleanroom/` | the read-log template; the logs themselves are kept in a private companion repo |
| `tests/ax/` | the AX renderer's table check, the black-box probe and its expected facts |
| `tests/decode/` | the decode calls' tests, vectors and expected hashes |
| `tests/sfx/` | the effects pool's unit cases, the bank and event cases, `sfx-check` and its expected output |
| `tests/sbx/` | the Sandbox back end's cases, with random calls beside a rendering thread |
| `tests/stream/` | the stream, ring and music player tests and their longer MP3 and Vorbis vectors |
| `tests/song/` | the song model's unit cases, the synthetic module files of every format and their expected dump lines (written by the `tools/gen-*-vectors.py` scripts), the allocation-failure sweep and fuzz-lite |
| `tests/reach/` | the program the reach check links |

## Building

The song code and the players need samebits 1.0.0 or later (MIT, github.com/sandboxmo-de/samebits; 1.0.2
is the newest one tested) for their logarithms, powers and sines, which come out the same on every platform.
A CMake build with `TABBY_SONG` on and `TABBY_PLAYER` off needs it too.
Put it in a `samebits` folder next to
libtabby, or point `SAMEBITS_DIR` at it (`make SAMEBITS_DIR=...`, `cmake -DSAMEBITS_DIR=...`). Two of its
source files are compiled into the library.

```
make            # builds libtabby.a with the default configuration
make CC=... CFLAGS=...
make TABBY_CONFIG=config/example-module-only.h
make check      # builds the tests and runs them
make check-ring-tsan   # the rings' producer-thread case under ThreadSanitizer
make check-song-generated   # regenerates the song tables and vectors and compares (Python 3)
make check-floor0-generated   # the same for the Vorbis floor 0 vectors
make check-song-fuzz-long   # every cut length of the 669, MTM, STM, OKT, ULT, FAR, MDL and PSM vectors, a few minutes
make check-song-asan   # the song tests under AddressSanitizer and UndefinedBehaviorSanitizer
make check-player-asan # the player tests under AddressSanitizer and UndefinedBehaviorSanitizer
make check-it-player-asan # the same for the IT-rules player's tests
make check-edit-asan   # the same for the edit tests
make check-live-asan   # the same for transport, recorded notes and previews
make check-live-tsan   # notes, transport and edits beside a rendering thread, under ThreadSanitizer, half an hour
make check-live-tsan-long # the same with ten times the rendering, most of a day
make bench-live        # a preview pool's memory and what its render calls cost
make check-edit-tsan   # edits beside rendering threads, under ThreadSanitizer
make sbx SANDBOX_DIR=...   # the Sandbox back end, libtabby-sbx.a (check-sbx, check-sbx-asan and check-sbx-tsan test it)
```

or with CMake (3.16 or later):

```
cmake -B build-cmake && cmake --build build-cmake -j2 && ctest --test-dir build-cmake
cmake -B build-wii -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake   # Wii, library only
```

The CMake build makes one static library, `tabby` (alias `tabby::tabby`). Its options are
`TABBY_AX`, `TABBY_SFX`, `TABBY_DECODE`, `TABBY_DECODE_WAV`, `TABBY_DECODE_AU`,
`TABBY_DECODE_MP3`, `TABBY_DECODE_VORBIS`, `TABBY_DECODE_FLAC`, `TABBY_STREAM`, `TABBY_SONG`, `TABBY_PLAYER` (all on; `TABBY_STREAM` needs
`TABBY_DECODE` and `TABBY_SFX`), `SAMEBITS_DIR` (above), `SANDBOX_DIR` (`ports/sandbox/README.md`), `TABBY_CONFIG` (a project header, as with
make), `TABBY_BUILD_TESTS`, `TABBY_BUILD_TOOLS` (`tabby-dump`) and `TABBY_INSTALL` (on when libtabby is the top-level project).

A project can use it from a subdirectory:

```cmake
set(TABBY_DECODE_AU OFF)          # optional: leave out what the project doesn't need
add_subdirectory(third_party/libtabby)
target_link_libraries(game PRIVATE tabby::tabby)
```

or install it and find it:

```cmake
find_package(tabby 0.0 REQUIRED COMPONENTS decode)
target_link_libraries(game PRIVATE tabby::tabby)
```

The components are `ax`, `sfx`, `decode`, `stream`, `sbx`, `decode_wav`, `decode_au`, `decode_mp3`,
`decode_vorbis` and `decode_flac`.

The library is C99 and builds with `-ffp-contract=off`, so floating-point results don't depend
on whether the compiler fuses multiply-adds.

## Build configuration

What a project compiles in is chosen at compile time. `include/tabby/config.h` defines four
masks: the module formats (`TABBY_FORMATS`), the decode call's formats (`TABBY_DECODERS`), the
rule sets that presets select (`TABBY_RULESETS`), and other features (`TABBY_FEATURES`). A
project overrides any of them in its own header and passes that header's name as
`TABBY_USER_CONFIG`; the `TABBY_CONFIG=` make variable does this. A file or a preset that needs
something the build left out fails with an error that names what's missing. There's no fallback
to another rule set.

A debug build with `TABBY_CHECK_BORROWED` set to 1, in that header or as the CMake option,
notices when a host changes or reuses sample points it lent (`borrow_changed` in `song.h`).

## Baselines

Every change is checked against frozen reference outputs: hash manifests of renders, keyed by
the sha256 of each input file. Those manifests, the scripts that produce them and the list of
approved differences live in a private companion repo, because they refer to test material that
can't be published. A baseline changes only through an approved entry in that list.
