<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT license. The full text is in LICENSE. -->

# The file decoder API

`include/tabby/decode.h` turns a whole WAV, AU, MP3, Ogg Vorbis or FLAC file held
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

The code is in `src/decode/`, with the vendored minimp3, stb_vorbis and
dr_flac in `src/bundled/`. It was written in the Schism Tracker fork as a file of its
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
| Vorbis | `OggS` with a Vorbis identification header | floor types 0 and 1, up to 16 channels, through stb_vorbis |
| FLAC | `fLaC` at the start of the data | native FLAC of 4 to 32 bits and 1 to 8 channels, through dr_flac |

`RIFX`, `RF64`, other WAV format tags, other AU encodings and other codecs
in Ogg (Opus, Speex, FLAC in Ogg) come back as `TABBY_DECODE_ERR_UNSUPPORTED`,
and so does a Vorbis stream with more than 16 channels.
Anything else is `TABBY_DECODE_ERR_FORMAT`.

An ID3v2 tag at the start is skipped before the format is detected: its
10-byte header, the size in the header's four synchsafe bytes, and a 10-byte
footer when flag bit 4 is set (the ID3v2.4.0 structure document). If a WAV,
AU, Ogg or FLAC header follows, that format's reader sees the data from the
end of the tag, so a FLAC file with a tag in front decodes as FLAC through
every call here and through streams. Anything else behind a tag goes to the
MP3 reader, which skips its own tags (several in a row, and the zero padding
some writers leave), so MP3 decoding is the same as before.

## Calls

- `tabby_decode_options_default(&opt)` fills in the defaults.
- `tabby_decode_probe(data, size, opt, &info)` finds the format, codec,
  channels, rate and length without decoding audio. `info.frames_exact` says
  whether `info.frames` is the length `tabby_decode()` gives (below). For
  MP3 the probe walks the frames (the scan below). For Vorbis the length is
  the granule position of the stream's last page.
- `tabby_decode_probe_source(&src, opt, &info)` is the same on a source
  that can be an io (below).
- `tabby_decode(data, size, opt, &pcm)` decodes everything.
- `tabby_decode_free(&pcm)` frees the result and zeroes the struct. It's
  safe to call twice.

`tabby_decode_error_string(code)` gives a fixed description of any code
("no error", "out of memory", ...), or "unknown error" for a value it
doesn't know. The strings are static. The stream calls return the same
codes; the music player returns the effects pool's, which
`tabby_sfx_error_string()` describes.

Every call returns `TABBY_DECODE_OK` (0) or a negative error:
`_ERR_ARGUMENT`, `_ERR_NOMEM`, `_ERR_FORMAT`, `_ERR_UNSUPPORTED`,
`_ERR_CORRUPT` (a header that's cut short or makes no sense), `_ERR_TOO_LONG`
(more than `max_frames`) and `_ERR_EMPTY` (a valid file with no complete
frame of audio). On an error the output struct is zeroed and nothing is
left allocated.

## The length and `frames_exact`

`info.frames_exact` is 1 when `info.frames` is exactly what `tabby_decode()`
writes with the same options:

- WAV and AU: always; the length comes from the data size.
- FLAC: when STREAMINFO gives the length (0 there means unknown, and then
  `frames_exact` is 0 and `frames` 0).
- Vorbis: when the stream has a last page with a granule position.
- MP3: when every frame header follows the one before it to the end of the
  data. A free-format file, junk between frames or a frame cut off at the
  end make it 0, and `frames` is then the walk's count up to that point.

`tabby_decode_scan_mp3_length(&src, opt, &frames, &exact)` is the MP3 part
on its own: it walks the frame headers and reads each layer III frame's
side information, and decodes nothing. It counts what the decoder will make
of each frame. A layer III frame gives no samples when the bit reservoir
left by the frames before it holds fewer than `main_data_begin` bytes (the
first frames of a file cut out of a longer one, say), or when its side
information is out of range, and the scan follows the reservoir from frame
to frame the way the decoder does, so those frames aren't counted. Then it
applies the same trim rules as the decode (`mp3_trim`, the Xing/Info frame,
the LAME tag's delay and padding). The probe runs this walk for MP3 files,
so the two agree; the scan exists for a host that has its size from
elsewhere, wants it for a file behind an io, or wants only the MP3 count.
Anything that isn't MP3 is `TABBY_DECODE_ERR_FORMAT`.

## Sources

`struct tabby_decode_source` is either `data` (the whole file in memory,
`size` bytes) or `io` (a `struct tabby_decode_io` with `read`, `seek` and
`user`, the same shape as `tabby_stream_io`) with `data` NULL. An io source
reads through a 64 KB window from the allocator in the options, which is
freed when the call or the decode ends. `tabby_decode_probe_source()`,
`tabby_decode_scan_mp3_length()` and `tabby_decode_begin()` take one.

## Budgeted decoding

`tabby_decode_begin()`, `tabby_decode_step()` and `tabby_decode_end()` make
the same samples as `tabby_decode()`, byte for byte, into a buffer the caller
owns, a piece at a time. They're for a host that decodes on a worker thread
within a time budget per frame and wants to size and own the memory itself.

```c
struct tabby_decode_info info;
tabby_decode_probe(data, size, NULL, &info);       /* frames_exact: see above */

struct tabby_decode_source src = { data, NULL, size };
struct tabby_decode_dest dest = { buf, NULL, info.frames, info.channels };
struct tabby_decode_ctx ctx;
int done = 0;

if (tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_OK)
	while (!done && tabby_decode_step(&ctx, 4096, &done) == TABBY_DECODE_OK)
		;                                          /* or one step per frame */
struct tabby_decode_result res;
tabby_decode_end(&ctx, &res);                      /* res.frames were written */
```

- `tabby_decode_begin(&ctx, &src, opt, &dest)` opens the file and reads its
  headers, as the probe does. `dest` gives `s16` and/or `f32` (the options'
  `outputs` is ignored; the pointers say what's wanted), `frames`, the room
  in frames, and `channels`, which has to be the file's. `rounding`,
  `mp3_trim`, `max_frames` and `allocator` apply as for `tabby_decode()`.
- `tabby_decode_step(&ctx, max_frames, &done)` decodes at least one codec
  unit, an MP3 frame (1152 frames, or 576 for MPEG-2 and 2.5 layer III), a
  Vorbis packet (up to about 1024 frames, more for long blocks at high
  rates), a FLAC block of up to 4096 frames or 1024 frames of WAV or AU,
  and goes on until it has made `max_frames` or more, or the file ends. The
  budget is in output frames because the cost follows the output; a host
  turns its time budget into frames from the rate it measures per format.
  0 means one unit. `*done` is 1 at the end and after an error; later
  calls return the same code.
- `tabby_decode_frames_written(&ctx)` is the frames in `dest` so far.
- `tabby_decode_end(&ctx, &res)` frees the reader's state and fills `res`:
  the format, codec, channels, rate, a WAV file's loop, `truncated`, and
  `frames`, the count written. It's safe at any point after begin, after a
  failed begin, and twice. A host can stop a decode early this way.

The steps run the same reader as `tabby_decode()` and the streams. The
trims `tabby_decode()` makes after decoding everything are made as the
output reaches them: the Vorbis stream's last granule position and an MP3
file's length from its LAME tag while decoding, and the MP3 end trim from
the samples decoded once the reader stops. The `step_equal` test compares
every test file, under both rounding rules and both trim settings, from
memory and through an io with random short reads, into each combination of
outputs, in random step sizes from 0 to 5000, with `tabby_decode()`.

When the result is longer than `dest`, `dest` fills up, the rest is counted
without being written, and the step that reaches the end returns
`TABBY_DECODE_ERR_TOO_LONG` with `res.frames` equal to `dest.frames`. Since
the MP3 end trim can only be known at the end, the decode runs to the end
before deciding. With an exact probe the room is always enough. An MP3 file
whose first frame has a different channel count from its first header (a
damaged start) ends there, marked truncated, where `tabby_decode()` would
change its channel count; it can't change the layout of a buffer the caller
sized.

### The context

`struct tabby_decode_ctx` is `TABBY_DECODE_CTX_SIZE` (1024) bytes, aligned
for a pointer, a `uint64_t` and a `double`; a static assertion in
`src/decode/decode-step.c` keeps the private state inside it (about 450
bytes on 64-bit targets). It lives wherever the caller puts it and must not
be moved or copied between begin and end, since the reader points into it.
Nothing else is allocated for the decode itself. What the reader needs
comes from the allocator in the options, as it does for `tabby_decode()`:
the MP3 decoder state (about 21 KB), stb_vorbis's working buffer (128 KB or
more), dr_flac's state and one 4096-frame block of 32-bit samples, and for
an io source the 64 KB window. The MP3 and Vorbis readers skip what only
seeking needs (the MP3 frame index, the Vorbis page list).

## The WAV cache

A host that decodes a file once and keeps the result (the "decode once"
residency) writes it as a 16-bit PCM WAV:
`tabby_decode_write_wav_header(buf44, frames, channels, rate)` writes the
44-byte header (RIFF, a 16-byte `fmt ` chunk with format tag 1, and the
`data` chunk's header), and the samples follow as little-endian 16-bit
values, which on a big-endian machine like the Wii means swapping the bytes
of `pcm.s16`. The WAV reader takes such a file on its direct path: probing
says `frames_exact` with the header's length, decoding is a byte-order copy,
a stream reads 1024 frames at a time and seeks straight to the frame, which
the `wav_cache` test checks through an io by counting the bytes each seek
reads. It refuses channel counts outside 1 to 64, a rate of 0 and data that
doesn't fit the header's 32-bit size.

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
not rounded; FLAC follows the same rule at every bit depth, so a 12-bit
sample is shifted left and a 32-bit one right); 8-bit WAV is offset binary, 8-bit AU signed. The float output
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

## FLAC

FLAC is lossless, so the samples are exactly what the encoder was given: the
16-bit output is the top 16 bits of the sample left-justified in 32 bits, and
the float output is the sample over 2^31 of that, exact for up to 24 bits and
rounded to the nearest float at 32. `rounding` doesn't apply; nothing in a
FLAC file is a float.

The length comes from STREAMINFO. A file that leaves it at 0, as an encoder
writing to a pipe does, has an unknown length: `info.frames_exact` is 0 and
`info.frames` is 0, and `tabby_decode()` decodes until the data ends. A file
that has fewer frames than STREAMINFO says comes back with `truncated` set.
dr_flac checks the CRC of every frame header and frame, and a frame that fails
ends the decode there. Seeks use the file's seek table if it has one and
otherwise search by frame headers; both land on the exact frame.

dr_flac is configured without its own heap, file functions, Ogg support,
SIMD paths and assertions (see the comment at the top of
`src/decode/decode-flac.c`); every block it asks for comes from the allocator
in the options, in front of which the reader keeps the block's size so that
`free()` gets it back. The reader also allocates one block of decoded samples
(4096 frames of 32-bit values per channel).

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

The undefined behavior UBSan reported on damaged files, and some valid files
that stb_vorbis decodes to the wrong samples, are fixed in the vendored copy;
see `src/bundled/PATCHES.md`.

## Checks

- `tests/decode/decode-test.c` holds the cases: every WAV and AU encoding
  built in the test with the expected samples worked out independently,
  both rounding rules at the halfway points, loops, truncation, refusals,
  option checks, a failing allocator at every allocation, and the MP3 and
  Vorbis vectors checked against the sine they were made from. The `flac`
  case decodes the FLAC vectors (8 to 32 bits, 1 to 3 channels, with and
  without a seek table, wasted bits, one with an unknown length) and checks
  them against hashes of the source samples, and the noise ones against
  the generator rewritten in C. `error_string` checks every code has a
  string of its own. `vorbis_floor0` compares the floor 0 vectors with
  the samples their generator worked out from the specification's formulas,
  and checks that setup headers that are cut short or hold a bad value are
  refused. `make
  check-decode` and the CTest `decode-*` tests run them.
- The `malformed` case is the fuzz-lite check (`make check-decode-fuzz`,
  CTest `decode-fuzz-lite`): the test files cut at every length up to 600
  bytes and at steps after that, and 4800 random mutations of them.
- The `hashes` case prints an FNV-1a hash of every sample the three vectors
  decode to, for each rounding and trim setting, and
  `tests/decode/check-hashes.sh` compares the lines with
  `tests/decode/decode-hashes.txt`. That file is what the same case prints
  when built against the fork's decoder at 3977be19 on macOS arm64. On the
  Wii (devkitPPC, run in Dolphin) the MP3 lines match it and the Vorbis
  lines didn't, for the fork's decoder and this one alike. The cause found
  since is pi: with `-std=c99`, newlib, mingw and glibc don't define `M_PI`,
  and stb_vorbis's own value was a float, which changed its tables. The value
  is a double now, and Windows and glibc builds give macOS's samples on the
  test vectors and on 60 real files. The Wii hasn't been run again since.
- `tests/decode/vorbis-tables-test.c` (run by `make check-decode`, CTest
  `decode-vorbis-tables`) checks stb_vorbis's setup tables for all eight
  block sizes against fixed hashes, using its own pi on every platform.
- `tools/check-reach.sh` (`make check-reach`, CTest `reach`) links
  `tests/reach/reach.c`, a program that uses only the public calls, against
  the static library and checks that the link took nothing but libtabby
  objects and the C library, that no decode object but `decode-libc` calls
  the libc heap, and that the program runs.
- `tests/stream/stream-test.c` checks that streamed decoding gives what
  `tabby_decode()` gives, for every file, both rounding rules and both trim
  settings.
- `tests/decode/step-test.c` (`make check-step`, CTest `step-*`) has the
  budgeted decoding cases above (`step_equal`, `step_budget`, which checks
  each step's size against its budget, `step_dest`, `step_arguments`), the
  MP3 scan against full decodes of every MP3 vector with and without the
  trim and of every clean cut of the 8 kHz vector (some of which start on
  frames the reservoir starves, so the scan has to leave them out),
  `wav_cache`, and `id3_flac`: every FLAC vector behind a synthetic ID3v2
  tag of 0 to 70000 bytes, with and without the footer flag, through
  `tabby_decode()`, streams from memory and through an io, and the step
  decoder, plus an MP3 file behind a tag still decoding as the plain file.
- `tools/gen-decode-vectors.py` remakes the MP3 and Vorbis vectors with
  LAME and FFmpeg (with `--stream`, the longer ones in
  `tests/stream/stream-vectors.h`, and with `--flac`, the FLAC ones in
  `tests/decode/flac-vectors.h`, with the `flac` encoder and a small
  encoder of its own for 12-bit audio).
- `tools/gen-vorbis-floor0-vectors.py` writes the Vorbis floor 0 streams in
  `tests/decode/floor0-vectors.h` bit by bit, since current encoders only
  write floor 1, along with the samples they decode to. `make
  check-floor0-generated` runs it and compares the result.
