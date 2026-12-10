# libtabby

TABBY is a C99 audio engine for tracker modules, sound banks and sound effects. This repository
holds the library. It's licensed under the zlib licence (see `LICENSE`), and every file in it is
either zlib or a vendored third-party file that keeps its own permissive terms and needs no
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
| `include/tabby/` | public headers: `version.h`, `config.h`, `ax.h` (the Wii AX voice renderer) |
| `src/` | library sources |
| `tools/` | generators for the committed tables |
| `config/` | example per-project build configurations |
| `cleanroom/` | read-log template; read logs go in `cleanroom/logs/<area>/` |
| `tests/ax/` | the AX renderer's table check, the black-box probe and its expected facts |
| `tests/baselines/` | frozen baseline manifests (hashes only), the scripts that check them, and `DIFFERENCES.md` |

## Building

```
make            # builds libtabby.a with the default configuration
make CC=... CFLAGS=...
make TABBY_CONFIG=config/example-module-only.h
make check      # builds the tests and runs them
```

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

## Baselines

`tests/baselines/` holds the reference outputs that every change is checked against, as hash
manifests keyed by the sha256 of each input file. No audio, module or game data is committed.
A baseline changes only through an entry in `tests/baselines/DIFFERENCES.md` that the project
owner has approved.
