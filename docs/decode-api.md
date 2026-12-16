<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT licence. The full text is in LICENSE. -->

# The file decoder API

`include/tabby/decode.h` turns a whole WAV, AU, MP3 or Ogg Vorbis file held
in memory into interleaved PCM. It's meant for loading sound effects: the
16-bit result is in the form the effects pool's
`tabby_sfx_sound_from_pcm()` takes.

```c
struct tabby_pcm pcm;
if (tabby_decode(data, size, NULL, &pcm) == TABBY_DECODE_OK) {
	tabby_sfx_sound_from_pcm(s, pcm.s16, pcm.frames, 16, pcm.channels,
		pcm.rate, 1, &id);
	tabby_decode_free(&pcm);
}
```

The code is in `src/decode/`, with the vendored minimp3 and stb_vorbis in
`src/bundled/`. It was written in the Schism Tracker fork as a file of its
own (fork commit 3977be19), from the public format descriptions named at
the top of each file and without reference to the tracker's WAV and AU
loaders, and moved here after a similarity scan against the fork's GPL
player sources found nothing.

`TABBY_DECODERS` in `tabby/config.h` (or the CMake `TABBY_DECODE_*`
options) picks the readers a build has. A file whose reader was left out
comes back as `TABBY_DECODE_ERR_UNSUPPORTED`, except bare MP3 frames
without an ID3v2 tag, which can't be told apart from other data without
the MP3 reader and come back as `TABBY_DECODE_ERR_FORMAT`.

The readers are shared with the streams in `tabby/stream.h`: each one
decodes a block at a time from a byte source that is either memory or a
window over a program's read and seek functions, and `tabby_decode()` runs
a reader on memory until it ends. docs/stream-api.md describes that
structure.

## What it reads

The format comes from the first bytes of the data, never from a file name.

| format | detected by | encodings |
|---|---|---|
| WAV | `RIFF` ... `WAVE` | PCM 1-32 bit in 1-4 byte containers, IEEE float 32/64, A-law, mu-law, each plain or as `WAVE_FORMAT_EXTENSIBLE` |
| AU | `.snd` | 1 (mu-law), 2-5 (8/16/24/32-bit linear), 6-7 (float 32/64), 27 (A-law) |
| MP3 | an ID3v2 tag, or two MPEG audio frame headers in a row at the start | MPEG-1/2/2.5 layers I-III, through minimp3 |
| Vorbis | `OggS` with a Vorbis identification header | everything stb_vorbis decodes, up to 16 channels |

`RIFX`, `RF64`, other WAV format tags, other AU encodings and other codecs
in Ogg (Opus, FLAC, Speex) come back as `TABBY_DECODE_ERR_UNSUPPORTED`.
Anything else is `TABBY_DECODE_ERR_FORMAT`.

## Calls

- `tabby_decode_options_default(&opt)` fills in the defaults.
- `tabby_decode_probe(data, size, opt, &info)` finds the format, codec,
  channels, rate and length without decoding audio. For MP3 it counts the
  frame headers; `info.frames_exact` is 0 if the walk hit something it
  couldn't follow. For Vorbis the length is the granule position of the
  stream's last page.
- `tabby_decode(data, size, opt, &pcm)` decodes everything.
- `tabby_decode_free(&pcm)` frees the result and zeroes the struct. It's
  safe to call twice.

Every call returns `TABBY_DECODE_OK` (0) or a negative error:
`_ERR_ARGUMENT`, `_ERR_NOMEM`, `_ERR_FORMAT`, `_ERR_UNSUPPORTED`,
`_ERR_CORRUPT` (a header that's cut short or makes no sense), `_ERR_TOO_LONG`
(more than `max_frames`) and `_ERR_EMPTY` (a valid file with no complete
frame of audio). On an error the output struct is zeroed and nothing is
left allocated.

## Options

| field | meaning | default |
|---|---|---|
| `size` | `sizeof(struct tabby_decode_options)`; fields past it keep their defaults | set by `_default` |
| `outputs` | `TABBY_DECODE_OUTPUT_S16` and/or `_F32` | S16 |
| `rounding` | float to 16-bit rule: `TABBY_DECODE_ROUND_HALF_AWAY` or `_HALF_EVEN` | `_HALF_AWAY` |
| `mp3_trim` | drop the Xing/Info frame, the encoder delay and the padding | 1 |
| `max_frames` | the longest result accepted | 2^31 - 1, tabby_sfx's limit |
| `allocator` | `alloc(user, size)` and `free(user, ptr, size)` | malloc and free |

NULL options mean all defaults.

## The result

`struct tabby_pcm` has `channels` (1 to 64, interleaved), `rate`, `frames`
(at least 1), `s16` and `f32` (NULL unless asked for), the loop from a WAV
`smpl` chunk (`has_loop`, `loop_start`, `loop_end` one past the last
frame, `loop_type` 0 forward, 1 alternating, 2 backward), the `format` and
`codec`, and `truncated`. `truncated` is set when the data ended before the
file said it would: a WAV data chunk or AU data size larger than what's
there, an MP3 frame cut off at the end, a Vorbis stream that stopped with an
error. The samples are what came before that point.

tabby_sfx takes 1 or 2 channels; a program loading WAV files with more has
to mix them down itself.

## Conversions

Integers keep their top 16 bits (24- and 32-bit samples are shifted right,
not rounded); 8-bit WAV is offset binary, 8-bit AU signed. The float output
of an integer sample is the sample divided by 2^(bits-1) of its container.
A-law and mu-law expand to the 16-bit values of ITU-T G.711's tables (end
points +-32256 and +-32124).

Float sources (WAV and AU float, Vorbis) become 16-bit by the `rounding`
option:

- `TABBY_DECODE_ROUND_HALF_AWAY`: clamp to [-1, 1], multiply by 32768,
  round half away from zero, clamp to 32767. This is libopenmpt's rule, the
  one its MO3 loader applies to Vorbis samples.
- `TABBY_DECODE_ROUND_HALF_EVEN`: multiply by 32768, saturate at -32768 and
  32767, round half to even. This is BASS's rule.

Both turn NaN into 0 and neither depends on the FPU's rounding mode. 64-bit
floats are clamped to +-3e38 before they become 32-bit floats.

MP3 always uses minimp3's own conversion (`mp3dec_f32_to_s16()`, round half
away from zero), on its float output. minimp3 is built for its scalar code
with fused multiply-adds off, so the 16-bit result is the same on every
platform. With `mp3_trim` 0 it's every sample minimp3 makes, which is what
an MO3 loader needs for its MP3 samples.

## MP3 trimming

With `mp3_trim` set, the Xing or Info frame at the start (a silent frame
that only carries the tag) is dropped. If the tag has a LAME extension, its
encoder delay and padding are used too: decoding starts delay + 529 samples
in (528 + 1 is the decoder's own delay), and the length is the tag's frame
count times the samples per frame, minus the delay and the padding. A file
encoded by LAME then decodes to exactly the input's length, lined up with
it. Without a LAME extension only the tag frame goes. With `mp3_trim` 0
every frame minimp3 decodes is kept.

## Memory

All memory comes from the allocator: the output buffers (allocated once
when the length is known, otherwise doubled as they grow and trimmed at the
end), the MP3 decoder state with one frame of samples (about 21 KB), and
stb_vorbis's working buffer (128 KB or more, doubled until the stream
opens, at most 64 MB). Only `src/decode/decode-libc.c` calls malloc and
free, and only when no allocator is given. mp3dec_decode_frame() also uses
about 16 KB of stack.

Sizes are checked before they're used: chunk and header lengths against
the data that's there, frame counts against `max_frames`, and buffer sizes
against `SIZE_MAX` before multiplying.

## Threads and state

There's no global state of its own; separate calls can run on separate
threads. stb_vorbis keeps one global, its CRC table, which every stream
open fills with the same 256 values; a thread sanitizer reports two opens
at once, but neither can read a wrong value.

## Known problems in the vendored stb_vorbis

stb_vorbis copies the Vorbis comment header using the lengths stored in it
without checking them against the packet, so a damaged comment header makes
it write past its buffer, and if it runs out of memory partway through the
comment list it frees the list through a NULL pointer. The Vorbis reader
walks the comment header first and refuses lengths that don't fit, and
starts stb_vorbis's buffer at four times the comment packet's size so it
can't run out there. The raw entry point a module loader would use for
MO3's Vorbis samples goes through the same checks.

On some damaged pages stb_vorbis's push decoder returns without using any
data, making any samples or setting an error, so a loop that waits for an
error never ends. The reader stops as soon as a call makes no progress.

Under UBSan, damaged setup headers also show a float-to-int conversion out
of range in `lookup1_values()`; it's inside stb_vorbis and doesn't affect
memory safety.

## Checks

- `tests/decode/decode-test.c` holds the cases: every WAV and AU encoding
  built in the test with the expected samples worked out independently,
  both rounding rules at the halfway points, loops, truncation, refusals,
  option checks, a failing allocator at every allocation, and the MP3 and
  Vorbis vectors checked against the sine they were made from. `make
  check-decode` and the CTest `decode-*` tests run them.
- The `malformed` case is the fuzz-lite check (`make check-decode-fuzz`,
  CTest `decode-fuzz-lite`): the test files cut at every length up to 600
  bytes and at steps after that, and 3600 random mutations of them.
- The `hashes` case prints an FNV-1a hash of every sample the three vectors
  decode to, for each rounding and trim setting, and
  `tests/decode/check-hashes.sh` compares the lines with
  `tests/decode/decode-hashes.txt`. That file is what the same case prints
  when built against the fork's decoder at 3977be19 on macOS arm64. On the
  Wii (devkitPPC, run in Dolphin) the MP3 lines match it and the Vorbis
  lines don't, for the fork's decoder and this one alike: stb_vorbis decodes
  in float through the platform's libm, so its output follows the libm.
- `tools/check-reach.sh` (`make check-reach`, CTest `reach`) links
  `tests/reach/reach.c`, a program that uses only the public calls, against
  the static library and checks that the link took nothing but libtabby
  objects and the C library, that no decode object but `decode-libc` calls
  the libc heap, and that the program runs.
- `tests/stream/stream-test.c` checks that streamed decoding gives what
  `tabby_decode()` gives, for every file, both rounding rules and both trim
  settings.
- `tools/gen-decode-vectors.py` remakes the MP3 and Vorbis vectors with
  LAME and FFmpeg (and with `--stream`, the longer ones in
  `tests/stream/stream-vectors.h`).
