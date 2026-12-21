<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT license. The full text is in LICENSE. -->

# The stream and music API

`include/tabby/stream.h` has two parts. A `tabby_stream` decodes a WAV,
AU, MP3, Ogg Vorbis or FLAC file a block at a time, reading through the
program's own read and seek functions or from memory, so a long piece of
music never has to be decoded whole. A `tabby_music` player takes streams
and mixes them into the program's accumulator with per-music and global
volume, fades, pause and looping. It's what a game framework's music
interface needs: play from an offset with or without looping, stop, pause,
resume, set the volume, fade.

```c
static size_t file_read(void *user, void *buf, size_t size)
{
	return fread(buf, 1, size, user);
}

static int file_seek(void *user, uint64_t offset)
{
	return fseek(user, (long)offset, SEEK_SET);
}

struct tabby_stream_io io = { file_read, file_seek, fp };
tabby_stream *st;
if (tabby_stream_open_io(&st, &io, file_size, NULL) != TABBY_DECODE_OK)
	return;

struct tabby_music_options mo;
tabby_music_options_default(&mo);
mo.rate = 44100;
tabby_music *m;
tabby_music_create(&m, &mo);

tabby_music_id id;
tabby_music_add(m, st, &id);              /* the player owns st now */
tabby_music_set_volume(m, id, 0);
tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_FILE);
tabby_music_fade(m, id, TABBY_MUSIC_VOLUME_MAX, 44100, TABBY_MUSIC_FADE_KEEP);

/* in the audio callback, under the program's own lock */
memset(acc, 0, frames * 2 * sizeof(int32_t));
tabby_sfx_mix_s32(effects, acc, frames);
tabby_music_mix_s32(m, acc, frames);
/* apply the master volume, clip to 16 bits */

tabby_music_destroy(m);                   /* closes st */
```

The code is in `src/stream/`. The stream layer is a thin loop over the
same readers `tabby_decode()` uses (below), and the player is a user of
the effects pool.

## One reader per format

Every reader in `src/decode/` reads through a byte source
(`decode-src.c`): either memory, or a window over the program's io that
moves forward as the reader asks for later bytes and grows when one
request needs more than it holds. Each reader opens into a
`struct tabby_dec_reader` with three operations: decode the next block,
seek, close. `tabby_decode()` opens a reader on a memory source and
decodes blocks until the end; a stream opens the same reader on either
kind of source and decodes one block whenever its reads run out. So a
stream gives what `tabby_decode()` gives, bit for bit, and the hashes in
`tests/decode/decode-hashes.txt` still pass unchanged.

- WAV and AU: the chunk and header parsers find the data, and the PCM
  conversion turns 1024 frames at a time into s16 and f32. Seeking is
  direct.
- MP3: minimp3's frame decoder, fed one frame at a time. Over an io window
  the reader reproduces exactly the input minimp3 would have seen with the
  whole file in memory: for a frame that follows the last one it gives the
  frame and the next header, as minimp3's own fast path checks; otherwise
  it gives 64 KB and, if minimp3's search could have looked past that
  (it reads up to ten frames ahead to confirm a sync), it resets the
  decoder and gives the search the window again from where it was cut
  short.
- Vorbis: stb_vorbis's push API, given pages from the source and more
  data whenever it asks for more.
- FLAC: dr_flac, reading through callbacks that hand out the source's
  bytes by offset, 4096 frames per block. Opening reads the metadata, which
  gives the length (0 means unknown, and then `frames_exact` is 0).

## Streams

`tabby_stream_open_io(&s, io, size, opt)` and
`tabby_stream_open_memory(&s, data, size, opt)` take `tabby_decode()`'s
options; `rounding`, `mp3_trim` and `allocator` apply, `outputs` and
`max_frames` don't (a stream gives both kinds of sample, and its length
has no limit). Opening reads the headers. For MP3 it walks every frame
header to count the frames and keep the offset of every 16th frame; for
Vorbis it lists every Ogg page and decodes the first page or two to see
how the page positions line up with the samples. Opening a 5-minute MP3
over an io reads the whole file once, but only the headers are parsed.

The io's `read()` may return fewer bytes than asked for; 0 is the end or
an error. `seek()` is always to an absolute offset. If the data ends
before `size`, the stream ends there and `tabby_stream_truncated()` says
so.

`tabby_stream_get_info()` gives the format, codec, channels, rate, the
length as `tabby_decode_probe()` gives it (`frames_exact` 0 when it's an
estimate) and a WAV file's smpl loop.

`tabby_stream_read_s16()` and `tabby_stream_read_f32()` read up to N
frames and say how many they read. A read comes up short only at the end
of a stream that isn't looping. The two can be mixed freely; each frame
is what `pcm.s16` or `pcm.f32` would hold.

### Seeking

`tabby_stream_seek(s, frame)` goes to any frame from 0 to the length.
The next read starts exactly there, and gives the same samples a read
from the start would have. A seek inside the block already decoded just
moves within it.

- WAV and AU go straight to the frame.
- MP3 starts the decoder a few frames before the target and decodes them
  without output, then decodes on to the target. The frames it needs are
  worked out from the file: a layer III frame can take its main data from
  up to 511 bytes back (the bit reservoir), so the frame before the
  target needs as many earlier frames as 511 bytes can span at the file's
  smallest frame, plus one for that frame's MDCT overlap, which also
  rebuilds the synthesis filter's history. That's 4 frames at 128 kbps
  and 44.1 kHz, 11 at 8 kbps and 8 kHz, and 49 for 8 kbps mono at 24
  kHz. Layers I and II need one. The target's position counts every frame
  as a whole frame of samples, which holds for a well-formed file;
  free-format files, a frame whose header doesn't follow the last, or a
  target within the priming frames of the start make the seek decode from
  the start instead, which is always exact, only slower.
- MP3 trimming works with seeking the same way it works for
  `tabby_decode()`: with `mp3_trim` set, frame 0 is the first sample after
  the LAME tag's encoder delay plus the decoder's 529, the Info frame
  isn't counted, and the length is the tag's. The seek adds the delay to
  the target before picking the frame, and drops the delay's samples from
  the first frame it decodes if the target falls there. Without
  `mp3_trim`, frame 0 is the first sample minimp3 gives.
- Vorbis uses the page list. It finds the last page whose granule
  position, less the offset measured at open, is at or before the target,
  and restarts stb_vorbis on the page before it (which stb_vorbis checks
  and steps over). It decodes without output to the end of that page's
  last packet, where the position is known again; the first packet there
  only fills the decoder's overlap, as Vorbis decoding always starts. The
  stream layer then decodes on to the target. Because a Vorbis decoder's
  only state between packets is that overlap, the result is the same as
  decoding from the start. If a page gives no position (its one finished
  packet started on the page before), an earlier page is tried, up to
  four, then the start. If a page's granule position ever disagrees with
  the samples decoded, every later seek decodes from the start. The
  stream's last page is never used to restart, since stb_vorbis trims
  that page by a count that is only right after it has seen an earlier
  page end.

- FLAC asks dr_flac to seek to the frame: it goes to the nearest seek table
  entry if the file has a table, otherwise it searches by frame headers,
  and decodes the rest of the FLAC frame it lands in. The result is exact.
  If dr_flac can't seek (a damaged file), the stream goes back to the start
  and decodes on.

Seeking past the end of a stream whose length is exact is
`TABBY_DECODE_ERR_ARGUMENT`. A stream whose length is an estimate stops
at its real end.

### Loops

`tabby_stream_set_loop()` picks a mode:

| mode | loops over |
|---|---|
| `TABBY_STREAM_LOOP_OFF` | nothing; reads stop at the end |
| `TABBY_STREAM_LOOP_WHOLE` | the whole stream |
| `TABBY_STREAM_LOOP_FILE` | the WAV smpl loop if the file has one, otherwise the whole stream |
| `TABBY_STREAM_LOOP_POINTS` | `[start, end)` from `tabby_stream_set_loop_points()` |

With a loop, the frame read after `end - 1` is `start`, with nothing
dropped or repeated, and reads never come up short. A loop to the start
of a compressed stream (or to any point) is a seek, so it has the same
guarantee as a seek. smpl loops are played forward whatever their stored
type; the type is in the info for a program that wants to do otherwise.
A stream already past `end` when points are set plays to its own end and
then goes to `start`.

## The music player

`tabby_music_create(&m, &opt)` takes the output rate (4000-192000 Hz),
the number of stream slots (1-256, default 8), the interpolation used
when a stream's rate differs from the output's
(`TABBY_SFX_INTERP_LINEAR` by default, or `_NEAREST`) and an allocator.
`tabby_music_add(m, stream, &id)` hands a mono or stereo stream over;
the player closes it when it's removed or the player is destroyed.

| call | does |
|---|---|
| `tabby_music_play(m, id, start, loop)` | seeks to `start`, sets the loop mode and plays |
| `tabby_music_stop(m, id)` | stops; play starts it again |
| `tabby_music_pause(m, id)`, `_resume` | pauses and carries on from the same sample |
| `tabby_music_set_volume(m, id, v)` | the music's own volume, 0 to 10000 |
| `tabby_music_set_global_volume(m, v)` | the volume of all music, 0 to 10000 |
| `tabby_music_fade(m, id, v, frames, then)` | moves the volume to `v` over `frames` output frames, then keeps playing, stops or pauses |
| `tabby_music_status(m, id, &st)` | state, whether it ended by itself, the volume now, and the stream frame heard next |
| `tabby_music_mix_s32(m, acc, frames)` | adds every playing music to `acc` |

### Mixing through the effects pool

The player keeps one mixer in the library by mixing through the effects
pool. Each music has a pool of its own with one voice, which plays a
looping 16-bit sound that is a ring buffer of 8192 frames, read in place
(the pool's `copy = 0`). This is the way a DirectSound program streams
into a looping secondary buffer. Before each piece of mix, the player
decodes into the ring the frames the voice is about to reach, and never
overwrites a frame the voice hasn't passed. The voice's frequency is the
stream's rate, so when that differs from the output rate the pool's own
resampler does the conversion, with its 32.32 position and its
interpolation. The volume is the pool's gain table. Nothing in the player
touches a sample except to copy it.

The two other ways were worse:

- `tabby_sfx_mix_stream_s16()` takes a stream already at the output rate.
  Music at another rate would need a resampler outside the pool, a
  second implementation of the same thing.
- Voices in the program's own effects pool would put the music's buffers
  and voices in a pool the program manages, where its voice limit and
  its "stop all" calls would reach them. A private pool runs the same
  code and adds exactly what a voice in the program's pool would, since
  the pool's mix is integer, rounded per voice and independent of order
  (docs/sfx-api.md).

The test `music_voice` checks this directly: the player's output equals,
sample for sample, a pool voice playing the whole decoded file, for every
test file at four output rates, looping and not, mixed in random block
sizes.

When a stream ends, the player writes a copy of its last frame after it
in the ring, which is what the pool interpolates towards at the end of a
sound that doesn't loop, mixes exactly the frames such a voice would
play, and stops. `status.ended` is then 1 and `status.position` the
stream's length.

### Volume and fades

Volumes are linear, 0 to `TABBY_MUSIC_VOLUME_MAX` (10000). The level
heard is `G * c / 10000` (integer multiply and divide) for global volume
G and music volume c, turned into the voice's DirectSound volume by
`tabby_sfx_bass_attenuation(v, 10000, TABBY_SFX_BASS20)`: BASS 2.0's
curve, 6.02 dB per halving, so half volume is -601. A program porting
from BASS with another curve can set c to match.

A fade moves c in a straight line from where it is to the new volume
over the given number of output frames. The voice's volume is set every
64 frames of the fade, counted from its start, from the level at the
start of those 64 frames, and the last step lands on the exact target.
Since the steps are fixed to the fade's own timeline, the result doesn't
depend on how the program splits its mix calls. Only frames the music
plays count, so a paused fade waits. Set the volume to 0 and fade to the
level wanted for a fade in. `set_volume` during a fade ends it at once;
`stop` keeps the level it had reached.

### Pause

Pause stops the voice where it is, with its fractional position, and
resume plays it on, so the samples after a pause are exactly those that
would have followed without one (the `music_pause` test checks this with
resampling and a fade running).

## Rings

A stream can also read from a ring that a thread of the host's fills,
so the audio side never calls an io and never waits for a disc. There
are two kinds.

A **PCM ring** carries samples the host has already decoded (with the
budgeted decoder in `docs/decode-api.md`, say), as 16-bit integers or
floats at a rate and channel count fixed when the ring is made:

```c
tabby_pcm_ring *ring;
tabby_pcm_ring_create(&ring, TABBY_PCM_S16, 2, 32000, 16384, NULL);
tabby_stream_open_pcm_ring(&st, ring, NULL);
tabby_music_add(m, st, &id);
tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_OFF);

/* on the host's worker */
written = tabby_pcm_ring_write(ring, pcm + done * 2, frames - done);
...
tabby_pcm_ring_finish(ring);             /* after the last frame */
```

The player resamples and mixes it like any stream. The stream reads the
ring once, in order: it can seek only to the frame it's at and plays
with `TABBY_STREAM_LOOP_OFF`, so a host that wants a loop writes the
loop again. Reads in the other sample type convert as `tabby_decode()`
does (`x / 32768` one way, the options' rounding rule the other).
`tabby_pcm_ring_frames_until_underrun()` is the frames written and not
yet read, at the ring's rate, and either side can call it.

A **byte ring** carries the file's own bytes, and the stream decodes
them inside the mix:

```c
tabby_stream_open_io(&st, &io, size, NULL);     /* headers read here */
tabby_byte_ring *ring;
tabby_byte_ring_create(&ring, 0, NULL);         /* TABBY_BYTE_RING_MIN, 256 KB */
tabby_stream_attach_byte_ring(st, ring);        /* the io isn't used again */
tabby_music_add(m, st, &id);

/* on the host's worker */
uint64_t off;
uint32_t want = tabby_byte_ring_wanted(ring, &off);
if (want) {
	n = read_file(off, buf, want);              /* the file's bytes at off */
	tabby_byte_ring_write(ring, off, buf, n);
}
```

The stream is opened through an io first, on the host's thread, since
opening reads the headers and, for MP3 and Vorbis, walks the whole file
for its length and index. Attaching moves the reader's source onto the
ring. The ring asks for bytes by offset: `tabby_byte_ring_wanted()`
gives the offset the next write has to start at and how many bytes it
takes now (the bytes-wanted hint), and `tabby_byte_ring_write()` takes
bytes at that offset and refuses any other, so a producer that read the
wrong bytes because the stream asked for something else in the meantime
just asks again. The offset jumps when the stream seeks. While the
stream loops, the producer is sent back to the file's start at the end,
so the loop plays without a gap as long as the producer keeps up.

Before each decode call the stream checks that the ring holds the
reader's lookahead past what it has read (64 KB, more for a Vorbis page
that needs it). If not, the read stops there as an underrun; the reader
never runs short part way through a frame or packet, so it never has to
be rolled back. A reader that asks for more than its lookahead anyway (a
ring too small for a damaged file's Vorbis page, say) fails the stream
with `TABBY_DECODE_ERR_NOMEM`, as an io window that can't grow does. A
seek, or a loop going round, starts the reader over at the start of the
audio once the ring has the bytes there, and decodes forward to the
frame, at most 65536 frames per read, so a loop that starts far into a
file costs time in the mix; the PCM ring suits that better.
`tabby_byte_ring_frames_until_underrun()` is an estimate: the frames
the stream has decoded and not handed out, plus the ring's bytes at the
file's average bytes per frame (from the probe's exact length, when
there is one).

### Underruns

When a ring hasn't got what a read needs, the read comes up short and
`tabby_stream_underrun()` says 1, which is how it differs from the end of
the stream. A music player mixes the output frames whose source frames
are all there, leaves the rest of that mix silent without moving the
voice or a fade, and posts one `TABBY_EVENT_UNDERRUN` with the music's
ID to the event ring set with `tabby_music_set_event_ring()`
(`docs/assets.md`). On a later mix with the data there it carries on
from the frame it stopped at; another run dry is another event. Nothing
ever waits.

### The threading contract

Each ring has one producer, the thread that calls the `_write`,
`_wanted`, `_space` and `_finish` calls, and one consumer, the stream
reading it, whose calls follow the stream's rule above (under the audio
lock, for a player). The two sides share two 32-bit counters, each
stored by only one side: the producer stores the count it has written
after copying the bytes in, with release ordering, and the consumer
loads it with acquire ordering before reading them, and the same the
other way for the space freed. A byte ring's offset requests use a
second pair the same way. That's all the ordering the rings need. The
counters wrap, and 32 bits keeps them lock-free on 32-bit targets like
the Wii's, which have no 64-bit atomics.

`src/tabby-atomic.h` picks the implementation: C11 `<stdatomic.h>`
when the compiler is in C11 mode, otherwise the `__atomic` builtins of
GCC (4.7 and later, devkitPPC's included) and Clang, which compile to
the same thing. A compiler with neither can build the library with
`TABBY_HOST_FENCES` defined and two macros, `TABBY_HOST_FENCE_ACQUIRE()`
(a fence after a load) and `TABBY_HOST_FENCE_RELEASE()` (a fence before
a store); the counters are then aligned volatile words, which the
platform must load and store whole. On PowerPC `lwsync` serves for both;
`__sync_synchronize()` will do anywhere, at more cost. Nothing is
allocated after a ring is made, and a ring serves one stream for its
life; close the stream before destroying the ring.

## Memory

All memory comes from the allocator in the options; only the `-libc`
files call malloc and free, and only when no allocator is given.

A stream holds its reader's state (about 21 KB for MP3, stb_vorbis's
working buffer for Vorbis, as with `tabby_decode()`), one block of
decoded samples in both forms, the MP3 frame index (8 bytes per 16
frames) or the Vorbis page list (24 bytes per page), and for an io
source a 64 KB window. Reading, seeking and looping allocate nothing
except when one MP3 or Vorbis request needs more than the io window
holds, which only a damaged file or a Vorbis packet over 64 KB causes;
the window then doubles, to at most 16 MB.

Each music in a player holds a pool with one sound and one voice and a
ring of 8192 frames (32 KB for stereo). Mixing doesn't allocate.

A PCM ring is its frames, rounded up to a power of two, and a byte ring
its bytes, at least 256 KB, both from the allocator given when it's
made. A stream on a PCM ring has no reader and holds nothing else.
A stream on a byte ring keeps what it had from opening.

## Threads

Nothing here has global state or starts a thread. The rule is the
pool's: calls on one stream, or on one player and the streams it holds,
must not overlap. A program that mixes on its audio thread makes every
player call, the mix included, under the same lock its audio callback
holds, as it does for the effects pool. Different streams and different
players are independent.

The mix call decodes, and decoding calls the io. So with an io source,
the program's `read()` and `seek()` run on the audio thread, inside its
lock. A program that can't block there opens the stream from memory, or
puts it on a ring (above) that a thread of its own fills.

The CRC table stb_vorbis fills when a Vorbis stream opens is its one
global, as noted in docs/decode-api.md.

## Tests

`tests/stream/stream-test.c` (`make check-stream`, CTest `stream-*`)
uses the MP3 and Vorbis vectors from `tests/decode`, the longer ones in
`tests/stream/stream-vectors.h` (made by `tools/gen-decode-vectors.py
--stream` from sines and seeded noise) and WAV and AU files it builds
from a seeded generator. The longer vectors include an 8 kHz MP3 whose
bit reservoir reaches back several frames, a 24 kHz one whose reservoir
reaches back 13 frames, an MP3 without a LAME tag, Vorbis with a page
every 200 ms, and Vorbis whose pages were split so that most start
inside a packet. The FLAC vectors from `tests/decode/flac-vectors.h` and
the Vorbis floor 0 ones from `tests/decode/floor0-vectors.h` are in the
list too, which brings them into every case below.

| case | checks |
|---|---|
| `arguments` | refusals and edge values |
| `equal` | every file streamed, from memory and through an io that returns random short reads, in random read sizes with s16 and f32 mixed, against `tabby_decode()` bit for bit, under both rounding rules and both `mp3_trim` settings; info against the probe |
| `seek` | seeks to every 97th or 487th frame, the ends and 40 random frames, each followed by a read checked against `tabby_decode()`; seeks late in a compressed file don't go back to the start |
| `window` | the same through io windows of 1 byte to 20 KB, and over two repeated MP3 streams and a WAV bigger than the normal window |
| `loop` | the whole stream, the file's loop, random loop points including one frame: every frame after `end - 1` is `start`'s, over several turns |
| `music_voice` | the player against a pool voice playing the decoded file, as above, and the reported position (not compared for a looping stream of unknown length, which can't say where its loop ends after the first turn) |
| `music_fade` | fades in, out and between levels are monotonic and end on the exact steady level, the global volume multiplies, stop and pause at the end of a fade |
| `music_pause` | a pause in the middle of a fade, at two output rates, gives the same samples as no pause |
| `music_api` | IDs, slots, refusals, a start offset near the end and the end of the stream |
| `allocator` | every allocation failing in turn while opening, nothing leaked, nothing allocated while reading, seeking, looping or mixing |
| `fuzz` | the fuzz-lite check (`make check-stream-fuzz`, CTest `stream-fuzz-lite`): every file cut at every length up to 600 bytes and in steps after, opened from memory (and compared with `tabby_decode()` of the same bytes), through an io, and through an io that claims the full size; 150 random mutations of each; all read, seeked and looped |

`tests/stream/ring-test.c` (`make check-ring`, CTest `ring-*`) covers
the rings, with the same files plus a 1.6 MB WAV written with
`tabby_decode_write_wav_header()` and an MP3 of 120 copies of one
vector, both several times the size of a byte ring:

| case | checks |
|---|---|
| `arguments` | refusals, one stream per ring, nothing wanted before a stream is attached, writes at the wrong offset refused |
| `pcm_stream` | every file through s16 and f32 PCM rings of 2048 frames written in random pieces between reads of random size and type: the samples written, converted as `tabby_decode()` converts, the underrun flag exactly when the ring ran dry before the end, and the frame count |
| `byte_stream` | every file through a byte ring fed random amounts in random pieces between reads: `tabby_decode()`'s samples bit for bit from the start, after three random seeks, and two and a half times round a loop |
| `music_equal` | players on a PCM ring and a byte ring topped up before each mix against a player on an io stream, at 44100, 22050 and 48000 Hz, the byte ring looping at 22050: the same output bit for bit and no underrun event |
| `underrun` | a PCM ring at the output rate run dry part way through a mix: the reference's frames to the last one there, silence to the end of that mix and the next, one event, and the reference again from the frame it stopped at once the rest is written; the same with a byte ring, at 44100 Hz from a 22050 Hz file, where the gap starts wherever the reader ran out |
| `stress` | a producer on a thread of its own (pthreads, when the build has them) against the mix, for an MP3, a WAV, a Vorbis and a FLAC file: with the mix waiting until the producer is idle before each block, byte and PCM rings give the io player's output with no underrun; with no waiting, the music still plays to its end; and 3000 mixes with random seeks on a looping byte ring keep playing |

`make check-ring-tsan` builds the library and `ring-test` with
`-fsanitize=thread` and runs `stress` and `arguments`. It's clean with
Apple clang 21 on arm64 macOS. Built with `TABBY_HOST_FENCES` and empty
fence macros instead, the same run reports a data race at once, which
shows the test reaches the orderings that matter.

Under AddressSanitizer and UndefinedBehaviorSanitizer (built with
`-fsanitize=address,undefined,float-cast-overflow`) the decode and stream
tests, fuzz-lite included, are clean. The vendored stb_vorbis has fixes
for what they report on damaged files (`src/bundled/PATCHES.md`).

`tools/check-reach.sh` covers the stream and music objects too: the
reach program plays a Vorbis stream through the player, and no stream or
music object calls the libc heap.
