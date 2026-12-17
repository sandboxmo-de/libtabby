<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT license. The full text is in LICENSE. -->

# The BASS behaviour preset

Games built on the BASS library played their tracker music
through BASS's own module player, which mixes, rounds and interprets
effects differently from Impulse Tracker, Schism and libopenmpt. The BASS
preset plays a module the way BASS 2.0 does, so that a port of such a game
sounds the same, sample for sample where it can.

It's selected through the module API, never by default:

```c
struct schism_module_options opt;
schism_module_options_default(&opt);
opt.rate = 44100;
opt.behaviour = SCHISM_MODULE_BEHAVIOUR_BASS20;
mod = schism_module_create(data, size, 0, &opt, &err);
```

or with `schismplay --behaviour=bass20 -o out.wav song.mo3` (which implies
`--module-api`). Without it, nothing in the engine plays differently.

`SCHISM_MODULE_BEHAVIOUR_BASS18` (`--behaviour=bass18`) plays the way BASS
1.8 does: the same player with the 1.x rules switched on (see the flags
below).

## What it is

`player/bass.c` is a module player of its own, with a sequencer and a mixer
written from a description of BASS 2.0's behaviour. It shares the loaders
and the sample decoders with the rest of the engine, and nothing else.

- **The song.** BASS keeps a song as cells of a note, an instrument and a
  list of commands in its own numbering (both effect columns end up there),
  plus per-sample tuning values in its own units (`struct bass_song` in
  `include/player/bass.h`). The player converts a row's cells as it reads
  the row, from wherever the format keeps them. MO3 tracks store exactly
  BASS's commands, so with `LOAD_BASS` the MO3 loader keeps the tracks as
  the file has them (each stored once, however many patterns use it) and
  which track each pattern plays on each channel. IT and S3M cells come
  from `song_t`'s patterns, with the header fields `song_t` doesn't keep
  read from the file. XM and MOD files are read from the file into cells
  at load, since `song_t` drops their finetunes and effect details. Sample
  data always comes from `song_t`.
- **Samples** are read where the loader put them, 8 or 16 bits, mono or
  interleaved stereo; BASS's extra point after the loop end goes into the
  room the loader leaves after every sample. The fade BASS puts on the last
  points of a sample without a loop is done in place, except on 8-bit
  samples it would change, which get a 16-bit copy. MO3 Vorbis samples decode to 16 bits rounded half
  to even and saturated, the way BASS converts its decoder's output; the
  preset always uses the bundled decoder for them, so every platform
  decodes the same samples.
- **The mixer** works in BASS's integer units: the voice volume formula, the
  gain law (the mixing level and the channel count fixed at load give a
  shift and a multiplier), the 256-entry pan table, pitch from periods of
  1/64 semitone through a 769-entry table to a 17.15 step rounded half to
  even, linear interpolation in four-frame groups that weight the two
  points by 32767 in all with plain frames after them, volume ramps, the
  fade of a replaced note mixed ahead under the new one, a 32-bit
  accumulation buffer cut into pieces of at most `(rate >> 6) * 2 + 2`
  frames, and the conversion to 16 bits (floor, saturate) or float (a power
  of two).
- **The sequencer** runs BASS's commands under its format rules (IT, XM, S3M,
  MOD), with instrument mode, envelopes, fadeout, NNA, the IT filter, tick
  lengths that drop their fraction, pattern loops and delays, and the wrap
  at the end of the order list.

The tables (`include/player/bass_tables.h`) are made from their formulas by
`scripts/gen-bass-tables.c`; `make check-tables` checks them.

## The module API with the preset

- A render call is one `BASS_ChannelGetData` read. BASS's output depends on
  how it's read (frames at the end of each mixer call are interpolated a
  little differently), so to match a BASS recording, render with the same
  call sizes. `schismplay --chunk=FRAMES` sets them.
- `schism_module_set_position()` is `BASS_MusicPlayEx(order, row, reset)`: a
  full reset to the header's speed, tempo, volumes and pans, then playback
  from that row. It doesn't play the song through to the row the way the
  default behaviour does.
- The repeat count stands for BASS's LOOP flag: -1 wraps at the end of the
  song and keeps everything (notes, speed, volumes) as it was, 0 stops after
  the last row with no tail, n wraps n more times.
- `schism_module_get_order()` and `_get_row()` give the row of the last frame
  delivered, as `BASS_ChannelGetPosition` does on a decode channel.
- `amplify` in the options is `BASS_MusicSetAmplify` (0..100, 50).
- Float output is BASS's float output: full scale is 1.0, and when the gain
  law's shift comes out 0 (very low mixing levels) the samples come out
  inverted, as they do in BASS.
- Saved states aren't supported yet; `schism_module_save_state()` returns 0.
- The duration is the default player's estimate.

## Behaviour flags

`behaviour_flags` 0 means the preset's own set. Otherwise it's the exact set
of `SCHISM_MODULE_BASS_*` bits, each one a rule that some BASS generations
follow and others don't:

| flag | rule | 2.0 |
|---|---|---|
| `RAMP` | volume changes ramp (`BASS_MUSIC_RAMP`) | on |
| `RAMPS` | the note-on ramp's length comes from the first sample point (`BASS_MUSIC_RAMPS`) | off |
| `NONINTER` | no interpolation (`BASS_MUSIC_NONINTER`) | off |
| `MMX` | four-frame groups with their own rounding; off, every frame is a plain one | on |
| `SLIDE_TICK_RAMP` | slides and pan changes ramp over the whole tick; off, over 220 frames | on |
| `FADE_AHEAD` | a replaced or cut note fades out under the new one | on |
| `FLOAT_SIGN` | float output inverted when the gain shift is 0 | on |
| `T20_IGNORED` | T20 does nothing | on |
| `TEMPO_511` | a tempo slide past 255 leaves tempo 511 | on |
| `TAIL_FADE` | the last points of a sample without a loop are faded at load | on |
| `VORBIS_RNE` | MO3 Vorbis samples rounded half to even | on |
| `RP_REDRAW` | the random pan's clamp draws again at each comparison, and the last draw isn't clamped (2.0.0.20 and older) | off |
| `GXX_INS_NOTE` | Gxx with an instrument and no note plays the last note that started on the channel, so the slide heads back to it (2.0.0.18, 1.x) | off |
| `GAIN_1X` | the gain law over max(nch, 6) channels with -44, no plugin factor | off |
| `PIECE_1378` | mixer pieces of `(rate >> 6) * 2` frames | off |
| `PITCH_1X` | pitch tables and IT tunings in double precision, MOD at the NTSC clock | off |
| `VIBRATO_1X` | IT vibrato in steps of 16, old effects keep tick 0's offset, the position isn't reset by notes | off |
| `FILTER_1X` | 1.x filter tables and arithmetic, history kept over sample-mode notes, no high-pass | off |
| `BXX_LAST` | Bxx on the last order does nothing without LOOP | off |
| `SURROUND_1X` | a surround voice's right side is `(-L) >> 15` without a ramp too | off |
| `EFFECTS_1X` | Gxx to another sample of the instrument restarts it, panbrello only in instrument mode, no S9E/S9F, 2-frame IT samples silent | off |
| `S3M_1X` | S3M channels set to 16 or more (AdLib, muted) are dropped with their effects and don't count as used; a PCM channel holding only volumes puts them on the first used channel. Read when the player is created | off |

The first three are the flags the games passed to BASS. The others are
where other generations of the library differ. BASS18 sets every flag from
`RP_REDRAW` on, plus the 2.0 set without `RAMP` (`SCHISM_MODULE_BASS18_FLAGS`;
the 2.0 set is `SCHISM_MODULE_BASS20_FLAGS`). `schismplay --behaviour=NAME:+FLAGS`
adds flags to a preset's set.

## How close it is

Checked against recordings of BASS 2.0 itself (decode channels, 44.1 kHz,
the same read sizes):

- About 380 recordings of synthetic modules that each test one rule (gain, pan, pitch,
  interpolation, read sizes, loops, ramps, envelopes, effects, the
  resonant filter, random values, tick timing, format rules for IT, XM, S3M
  and MOD, the end of the song, the reported position): bit-exact in 16-bit
  and float.
- Against BASS 1.8, with BASS18: about 480 recordings of the same kind,
  all bit-exact; two game IT songs bit-exact from all ten start orders the
  game uses, and through BASS 2.0 too, with and without `RAMP`.
- Twenty game recordings of three MO3 songs, 30 seconds each from the
  orders the game starts them at: 99.6 to 99.9 % of frames exact in 16-bit,
  and every other frame within one step; in float, within 0.7 of a 16-bit
  step. What's left is the Vorbis decoder: BASS decodes with its own, and
  the bundled one rounds a few of its float samples to the other side of
  a half.

Not covered or not exact yet:

- DMO effects (DirectX 8 plugins) aren't played; modules that carry them
  only get the gain law's change for them (`+20` and `3/7`).
- Random numbers come from the C runtime's generator seeded 1, as on BASS's
  rendering thread, so a song matches a recording rendered on a fresh
  thread.
- XM-made MO3s beyond the checked ones: some still differ (envelope and
  effect details not tracked down yet), and samples past song_t's 236 stay
  silent.
- An IT or MO3 header separation above 128 widens the image, and the
  scaled pan can go past either end of 0..255. Below 0 the voice plays as
  surround, as in BASS. Above 255 BASS reads past the end of its pan
  table, so what it plays depends on the bytes that follow; the preset
  takes 255.
- Mono output, surround modes, `BASS_MusicSetVolume`, `BASS_MusicSetPanSep`
  other than the default, sync callbacks, 1.x builds other than 1.8, and
  the 2.4 generation.
