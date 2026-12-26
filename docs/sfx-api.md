<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT license. The full text is in LICENSE. -->

# The effects pool API

`include/tabby/sfx.h` is a pool of sound-effect voices for a program that
mixes its own audio. The program makes a pool, hands it PCM sounds, makes
voices that play them, and pulls the mix into its own accumulator whenever
its audio device wants more. The pool has no global state, starts no
thread, opens no device and doesn't allocate while mixing. The code is in
`src/sfx/`. It was written in the Schism Tracker fork as files of its own
(fork commit 3977be19) and moved here after a similarity scan against the
fork's GPL player sources found nothing.

The voices follow DirectSound's documented rules for secondary buffers, so
a program written against DirectSound maps onto it one call for one call:
a voice for each buffer (the original and each duplicate), volume and pan
in hundredths of a dB, frequency in Hz. The mixing arithmetic is integer
and written down below, so the same calls give the same samples on every
platform, in any voice order and at any block size.

```c
struct tabby_sfx_options opt;
tabby_sfx_options_default(&opt);
opt.rate = 44100;

tabby_sfx *s;
if (tabby_sfx_create(&s, &opt) != TABBY_SFX_OK)
	return;

tabby_sfx_sound_id boom;
tabby_sfx_sound_from_pcm(s, pcm, frames, 16, 1, 22050, 1, &boom);

tabby_sfx_voice_id v;
tabby_sfx_voice_create(s, boom, &v);
tabby_sfx_voice_set_volume(s, v, -600);   /* -6 dB */
tabby_sfx_voice_set_pan(s, v, 2000);      /* left side 20 dB down */
tabby_sfx_voice_play(s, v, 0);

/* in the audio callback, under the program's own lock */
memset(acc, 0, frames * 2 * sizeof(int32_t));
tabby_sfx_mix_s32(s, acc, frames);
/* add music, apply the master volume, clip to 16 bits */

tabby_sfx_destroy(s);
```

## The pool

`tabby_sfx_create()` takes a `struct tabby_sfx_options`, filled in with
`tabby_sfx_options_default()`:

| field | range | default |
|---|---|---|
| `rate` | output rate, 4000-192000 Hz | 44100 |
| `max_sounds` | sound slots, 1-65535 | 256 |
| `max_voices` | voice slots, 1-65535 | 64 |
| `behaviour` | `TABBY_SFX_DSOUND`, the only one so far | `TABBY_SFX_DSOUND` |
| `interpolation` | `TABBY_SFX_INTERP_NEAREST` or `_LINEAR` | `_LINEAR` |
| `max_banks` | effects bank slots (`docs/assets.md`), 0-65535 | 0 |

`tabby_sfx_set_rate(s, rate)` changes the rate between mix calls, for a
program whose audio device can change. Voices keep their position and pitch
and carry on at the new rate; nothing is allocated. The struct
starts with its `size`, so later versions can add fields at the end;
fields past a caller's `size` keep their defaults. NULL options mean all
defaults.

Every slot, sound and voice, is allocated in `tabby_sfx_create()` from the
allocator in the options: about 40 bytes a sound,
60 a voice and 8 more per slot for the free lists and the list of playing
voices, so the default pool takes under 16 KB. Bank slots, when
`max_banks` asks for them, take 36 bytes each. The only other allocation is
the copy `tabby_sfx_sound_from_pcm()` makes when asked to.

`allocator` in the options points to a `struct tabby_sfx_allocator`,
`alloc(user, size)` and `free(user, ptr, size)` plus a `user` pointer, the
same shape as tabby_decode's. NULL means malloc and free, which only
`src/sfx/sfx-libc.c` calls. The pool copies the struct in
`tabby_sfx_create()`, and every block goes back to `free` with the size it
was allocated with. The field is new in libtabby and sits at the end of the
options, so a program built against the fork's header, whose `size` stops
before it, gets malloc and free.

Calls on one pool must not overlap. The pool takes no locks; a program that
mixes on an audio thread calls everything, mixing included, under the lock
its callback already holds. Separate pools are independent and can be used
from different threads.

Every call returns `TABBY_SFX_OK` (0) or a negative error:

- `TABBY_SFX_ERR_ARGUMENT`: a NULL pool or pointer, a value out of range,
  an unsupported format, or an option the pool doesn't know;
- `TABBY_SFX_ERR_NOMEM`: the allocator ran out;
- `TABBY_SFX_ERR_ID`: a sound or voice ID that has been freed or was never
  made;
- `TABBY_SFX_ERR_FULL`: every sound or voice slot is taken.

A failed call changes nothing. Calls with a freed or unknown ID return
`TABBY_SFX_ERR_ID` and do nothing else; none of them can crash on a bad
ID. `tabby_sfx_error_string()` describes a code.

## Sounds

`tabby_sfx_sound_from_pcm(s, pcm, frames, bits, channels, rate, copy, &id)`
makes a sound from 8-bit unsigned (128 is silence) or 16-bit signed PCM in
the machine's byte order, mono or interleaved stereo (left first), from 1
to `TABBY_SFX_MAX_FRAMES` (2^31 - 1) frames. `rate` is the sound's own
rate in Hz, 100 to 200000, which a voice plays it at until told otherwise.

With `copy` set the pool copies the data and the program can free its
buffer straight away. With `copy` 0 the pool keeps the pointer instead.
The pool reads that buffer only inside `tabby_sfx_mix_s32()`, never in
this call or any other, so the program:

- keeps it valid for as long as the sound exists (see below);
- doesn't write to it while a mix call is running;
- may change it between mix calls, and voices play what it holds when they
  get to it. This is how a program emulating DirectSound's `Lock` and
  `Unlock` on a static buffer can write the data in place.

A 16-bit buffer passed without copying has to be 2-byte aligned.

`tabby_sfx_sound_set_loop(s, sound, start, end)` sets the frames a looping
voice repeats, from `start` up to but not including `end`, for every voice on
the sound. Until it's called that's the whole sound. A looping voice plays
from its position to `end` and goes on from `start`, so what comes before
`start` is heard once. A voice at or past `end` when it plays on goes straight
back into the loop. Turn a voice's loop off with `tabby_sfx_voice_play(s, v, 0)`
and it plays on through `end` to the end of the sound.

A sound's length, format and rate never change. `tabby_sfx_sound_free()` gives up the program's hold on one.
Its ID stops working at once, so no new voices can be made from it, but
voices already playing it carry on, the way duplicates of a released
DirectSound buffer keep the shared memory alive. The slot, and the copy if
there is one, are released when the last of those voices is freed. Until
then the slot counts against `max_sounds`, and a buffer passed without
copying must stay valid. `tabby_sfx_destroy()` frees everything.

## Voices

`tabby_sfx_voice_create(s, sound, &id)` makes a voice on a sound: stopped,
at frame 0, at volume 0 (no attenuation), centred, at the sound's own
frequency and not looping. Any number of voices can share a sound, each
with its own position and settings. `tabby_sfx_voice_free()` stops the
voice and frees its slot.

| call | DirectSound | what it does |
|---|---|---|
| `tabby_sfx_voice_set_volume(s, v, cb)` | `SetVolume` | -10000 (silence) to 0, in hundredths of a dB |
| `tabby_sfx_voice_set_pan(s, v, cb)` | `SetPan` | -10000 (right silent) to 10000 (left silent) |
| `tabby_sfx_voice_set_frequency(s, v, hz)` | `SetFrequency` | 100 to 200000 Hz, or 0 for the sound's own rate |
| `tabby_sfx_voice_set_position(s, v, frame)` | `SetCurrentPosition` | the next frame to play, below the sound's length |
| `tabby_sfx_voice_play(s, v, loop)` | `Play` | start from the current position, looping the sound if `loop` |
| `tabby_sfx_voice_stop(s, v)` | `Stop` | stop where it is |
| `tabby_sfx_voice_status(s, v, &frame)` | `GetStatus`, `GetCurrentPosition` | status bits and the frame |

The setters work on playing and stopped voices alike, and what they set
applies from the next frame the voice plays, without a ramp. A value out of
range returns `TABBY_SFX_ERR_ARGUMENT` and leaves the voice as it was.
Positions are in frames rather than DirectSound's bytes.

`tabby_sfx_voice_play()` on a playing voice only changes whether it loops.
On a voice that ran out at the end of its sound it starts again from
frame 0.

`tabby_sfx_voice_status()` returns 0 for a stopped voice,
`TABBY_SFX_STATUS_PLAYING`, or that and `TABBY_SFX_STATUS_LOOPING` (the
same values as `DSBSTATUS_PLAYING` and `DSBSTATUS_LOOPING`), and stores the
frame the voice plays next. It's exact to the last frame mixed: a voice
that doesn't loop stops inside the mix call that plays its last frame,
even when that's the last frame of the block, and from then on it reports
stopped at the sound's length (one past the last frame) until it's moved,
played again or freed.

`tabby_sfx_voices_playing()` counts the voices playing now.

## Banks and events

`tabby/asset.h` groups sounds the pool reads in place into banks, with a
reference count and a release that lets their voices finish, fades them or
stops them, and gives the pool an event ring that says when a voice ended
and when a bank's memory is no longer read. `docs/assets.md` describes it.
Sounds made with `tabby_sfx_sound_from_pcm()` and voices the program stops
itself behave exactly as before, and a pool with no banks and no event ring
gives the same output; the sfx-check hashes are unchanged. A bank's sound
can't be freed on its own (`TABBY_SFX_ERR_ARGUMENT`); it goes with the bank.

## Mixing

`tabby_sfx_mix_s32(s, acc, frames)` adds `frames` frames of every playing
voice to `acc`, interleaved stereo `int32_t`. The scale is 16-bit: a 16-bit
sound at volume 0, centred, at the output rate adds its own sample values.
The program applies its own master volume and clipping, so effects and
music can be summed first. The sum wraps modulo 2^32 rather than
saturating; it would take about 65536 voices at full scale to get there.

Each voice's contribution to each output sample is rounded to an integer
on its own (the rule is below), and integer addition doesn't care about
order, so:

- the mix doesn't depend on the order voices were made, played or stored;
- it doesn't depend on how the program splits its output into mix calls,
  as long as the other calls happen at the same frames;
- it's the exact sum of what each voice gives when mixed alone.

A voice whose gain is zero on both sides (volume -10000, or a pan and
volume that add up to 100 dB on both sides) skips the arithmetic and only
moves its position, which ends up where mixing frame by frame would have
put it.

## Streams

`tabby_sfx_mix_stream_s16(s, acc, src, frames, channels, volume, pan)`
adds a 16-bit stream the program renders itself, mono or interleaved
stereo at the pool's rate, to the same accumulator, with a DirectSound
volume and pan. It goes through exactly the arithmetic of a voice at step
1: `x = sample * 65536`, the same two gains, the same rounding. So it adds
what a voice playing the same data at the output rate would, sample for
sample. It keeps nothing between calls, and since DirectSound applies
SetVolume and SetPan at once, a change of volume or pan between two calls
is a step, not a ramp. Like the voices, it doesn't care about order or
block size.

This is for music played the way BASS played it: each music through a
DirectSound secondary buffer of its own, fed with BASS's 16-bit output,
with the music's volume and pan set on that buffer. Two calls give the
values BASS sends there, for BASS 2.0 (2.0.0.22) and 1.8. They come from
captures of what BASS sends to DirectSound, written up separately; the
tests hold every captured value.

`tabby_sfx_bass_attenuation(v, maxvol, flags)` is the SetVolume value.
`v` is what BASS passes, `G * c / MAXVOL` with integer multiply and
divide, where G is the global music volume and c the channel volume, so
G 50 and c 50 give v = 25, not two halvings. 0 gives -10000. Anything
else gives `trunc(ln(v / maxvol) * C)`, the way BASS's x87 code works it
out, with C the double 868.5024122286543. That's 602 / ln 2 with ln 2
rounded to single precision, so it's 6.02 dB per halving and not
2000 / ln 10: v = 50 of 100 gives -601, a gain of 0.50064. The flags:

- `TABBY_SFX_BASS20` (0) or `TABBY_SFX_BASS18`. 1.8 has its own constant,
  868.5024146150873, which gives the same values at its two maxvols, 100
  and 1000; but v = 1 is a fixed -7000 there, where 2.0 gives -3999.
- `TABBY_SFX_BASS_CURVE_VOL`: `BASS_CONFIG_CURVE_VOL` set (in 1.8,
  `BASS_SetLogCurves` with volume TRUE), `v * 10000 / maxvol - 10000`.
- `TABBY_SFX_BASS_X87_24BIT`: BASS works the volume out at the precision
  the calling thread's x87 is set to, and Direct3D sets it to 24 bits
  unless told not to. Then v = 25 and v = 50 of 100 give -1204 and -602;
  every other value at maxvol 100 is the same as at 53 bits. Which one a
  port wants depends on what the game did with Direct3D, so it's an
  option.

`maxvol` is 1 to 10000 for 2.0 and 100 or 1000 for 1.8. Anything else
gives -10000, and a `v` above `maxvol` counts as `maxvol`.

`tabby_sfx_bass_pan(pan, flags)` is the SetPan value for BASS's pan, -100
to 100: BASS's table, or `100 * pan` with `TABBY_SFX_BASS_CURVE_PAN`
(`BASS_CONFIG_CURVE_PAN`, or `BASS_SetLogCurves` with pan TRUE in 1.8).
BASS builds the table as `trunc(ln(i * 0.01) * C)` for i = 1 to 99, with
-10000, 0 and 10000 at the ends and the middle and the right half the
negative of the left. 2.0 takes 0.01 in single precision and 1.8 in
double, which only matters at +-50 and +-75: 2.0 gives -+602 and -+1204,
1.8 -+601 and -+1203. The table is always built at 53 bits, so the 24-bit
flag doesn't apply. A pan outside -100..100 is clamped; BASS reads past
its table there, so it's out of contract anyway.

Neither call uses logarithms at run time. The pan tables are generated.
For the volume, `trunc(ln(r) * C)` is -k for the largest k with r below
`exp(-k / C)`, so the generated header has `floor(2^64 * exp(-k / C))`
for k = 0 to 7999 and the code binary-searches it with v / maxvol, in
integers. That's BASS's x87 result as long as no ratio comes close enough
to a threshold for the x87's roundings to matter, and the generator
checks that none with maxvol up to 10000 comes within 10^-13 (the closest
is 3 * 10^-11). For 24 bits the code rounds v / maxvol to 24 bits the way
the x87 does, searches the same thresholds, and checks a second table for
the cases where rounding the product to 24 bits carries it up to the next
whole number. The generator also compares this against a direct
emulation of the x87 arithmetic for every v at four maxvols and 1000
random pairs, at both precisions. The tables are 128 KB, in
`src/sfx/sfx-bass.c` on its own, so a program that doesn't call these
two doesn't link them.

## The DirectSound preset

`TABBY_SFX_DSOUND` follows what Microsoft documents for secondary buffers:

- **Volume** ([`IDirectSoundBuffer::SetVolume`][setvolume]): "The volume
  is specified in hundredths of decibels (dB). Allowable values are
  between DSBVOLUME_MAX (no attenuation) and DSBVOLUME_MIN (silence)",
  0 and -10000. "Currently DirectSound does not support amplification."
- **Pan** ([`IDirectSoundBuffer8::SetPan`][setpan]): in hundredths of a dB,
  -10000 to 10000. "DSBPAN_LEFT means the right channel is attenuated by
  100 dB and is effectively silent", and "When one channel is attenuated,
  the other remains at full volume." "The pan control acts cumulatively
  with the volume control."
- **Frequency** ([`SetFrequency`][setfrequency]): "Frequency, in hertz
  (Hz), at which to play the audio samples. A value of
  DSBFREQUENCY_ORIGINAL resets the frequency to the default value of the
  buffer format." The limits are `DSBFREQUENCY_MIN` and `_MAX` from
  DirectX 8's `dsound.h`, 100 and 200000; the page notes that some systems
  stop at 100000.
- **Looping** ([`Play`][play]): with `DSBPLAY_LOOPING`, "After the end of
  the audio buffer is reached, play restarts at the beginning of the
  buffer." Play on a playing buffer "succeeds and the buffer continues to
  play. However, the flags defined in the most recent call supersede flags
  defined in previous calls."
- **Stop** ([`Stop`][stop]): "sets the play cursor to the sample that
  follows the last sample played", so the next Play "will continue playing
  where it left off."
- **Position** ([`SetCurrentPosition`][setposition]): "If the buffer is
  playing, the cursor immediately moves to the new position and play
  continues from that point. If it is not playing, playback will begin
  from the new position the next time the Play method is called."
- **Status** ([`GetStatus`][getstatus]): `DSBSTATUS_PLAYING` and
  `DSBSTATUS_LOOPING`, the latter "returned only in combination with
  DSBSTATUS_PLAYING". Without it "the buffer will stop when it reaches the
  end of the sound data."
- **Duplicates** ([`DuplicateSoundBuffer`][duplicate],
  [Duplicating Buffers][duplicating]): a duplicate "shares the original
  buffer's memory", "changes to the data of one buffer will be reflected
  in duplicate buffers", each "can be played or stopped without affecting
  the other", and "The buffer memory is released when the last object
  referencing it is released."

[setvolume]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/mt708939(v=vs.85)
[setpan]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418148(v=vs.85)
[setfrequency]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418143(v=vs.85)
[play]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418074(v=vs.85)
[stop]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418151(v=vs.85)
[setposition]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418076(v=vs.85)
[getstatus]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418070(v=vs.85)
[duplicate]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee418041(v=vs.85)
[duplicating]: https://learn.microsoft.com/en-us/previous-versions/windows/desktop/ee416841(v=vs.85)

### Where the documentation leaves a choice

The pages say what the controls mean, not how a mixer turns them into
samples, and a few behaviours aren't covered at all. What the pool does in
each case:

- **How silent is -10000?** The SetVolume page calls 100 dB down "for all
  practical purposes, silence". The pool makes it exactly zero, and treats
  any total attenuation of 100 dB or more the same way, so a voice at
  -6000 panned 4000 away is silent on the far side.
- **Combining volume and pan.** "Cumulatively" is read as adding the two
  attenuations in dB, which is the same as multiplying the gains. The pool
  adds them first and looks the sum up once, so the combined gain is
  rounded once rather than twice.
- **Resampling.** Nothing says how a buffer played at another frequency is
  interpolated. The pool uses linear interpolation by default (what the
  ports' current float mixer does) or nearest-frame, both specified below.
- **The loop seam.** With looping on, the frame after the loop's last one is
  its first (frame 0 unless the sound was given a loop of its own), so
  interpolation reads that there, at any frequency. Without
  looping the last frame is held for the interpolation, as the float mixer
  does.
- **Where a voice stops.** The pages say a buffer that doesn't loop stops
  at the end of its data, but not what the play cursor reads afterwards.
  The pool keeps it at the sound's length, which is the same point as
  frame 0 in DirectSound's circular buffer, so Play from there starts at
  frame 0.
- **The fraction across Stop.** The pages talk about whole samples. The
  pool keeps the full position, fraction included, across stop and play,
  so a voice stopped and restarted between two mix calls continues exactly
  as if it had never stopped. `set_position` clears the fraction.
- **Status latency.** "Because of latency, a call to Play or Stop might not
  immediately change the status." The pool has no latency to model: status
  is what the last mix call left.
- **Ramps.** Nothing in the documentation mentions smoothing volume, pan or
  frequency changes, and the pool doesn't.
- **Settings of a new voice.** A duplicate starts with "the same
  parameters as the original buffer". A new voice starts from the defaults
  instead, and a program that duplicates copies the settings it keeps for
  the original. The DuplicateSoundBuffer page also lists a known issue (a
  duplicate playing at full volume until its volume is changed), which the
  pool doesn't reproduce.
- **Capabilities and the primary buffer.** The `DSBCAPS_CTRL*` flags,
  cooperative levels, the primary buffer's format and 3D are the program's
  business; every voice here accepts every control.

A check of these choices against real Windows output is still to do.

## The arithmetic

Per voice and output frame, with all values integers:

1. **Position.** `p` is a 32.32 fixed-point frame position, `i = p >> 32`
   the frame, and `f = (p >> 16) & 0xffff` the top 16 bits of its
   fraction.
2. **Samples.** `a` is frame `i` and `b` is frame `i + 1`; past the last
   frame `b` is the loop's first frame for a looping voice (frame 0 without
   a loop of its own) and frame `i` again for one that isn't. Both are 16-bit values: an 8-bit sample `u` counts as
   `(u - 128) * 256`. Stereo sounds do this for each channel; a mono
   sound's value goes to both sides.
3. **Interpolation.** Linear: `x = a * 65536 + (b - a) * f`. Nearest:
   `x = a * 65536`.
4. **Gain.** Each side has a gain `g` in 2.30 fixed point (below). The
   contribution is `floor((x * g + 2^45) / 2^46)`, which is `x * g / 2^46`
   rounded to the nearest integer with halves rounded up. `x * g` fits in
   62 bits.
5. **Step.** `p += step`, with `step = floor((frequency * 2^32 + rate / 2)
   / rate)`, the frequency over the output rate rounded to 32 fractional
   bits. When `p` reaches the end of the loop (times 2^32), a looping voice
   subtracts the loop's length until it's back inside, and one that isn't
   looping stops at the end of the sound with `p` there.

With a step of exactly 1 (frequency equal to the output rate), volume 0
and pan 0, the contribution is the sample itself.

The step is rounded once, when the frequency or sound is set, so the
position drifts from the exact ratio by less than 2^-33 of a frame per
frame: under 0.004 frames over ten minutes at 48 kHz.

### Gains

The gain for an attenuation `a` in hundredths of a dB is
`round(2^30 * 10^(-a / 2000))`, from a table of the 10000 values for
0 to 9999 in `src/sfx/sfx-tables.h` (40 KB). The left side's
attenuation is `-volume + max(pan, 0)` and the right side's
`-volume + max(-pan, 0)`; 10000 or more gives 0.

`tools/gen-sfx-tables.py` makes the table with Python's decimal
module at 80 significant digits and refuses to write it if any value comes
within 10^-40 of a half, so every entry is the correctly rounded value.
Nothing at run time touches libm or floating point. `make check-sfx-tables`
runs the generator (with `python3`, or `$PYTHON`) for both tables and
compares its output with the committed headers.

## Compared with the ports' float mixer

The ports that will use this pool mix their DirectSound buffers today with
a float mixer: a double position stepped by `frequency / rate`, linear
interpolation in float, gains from `pow(10, cb / 2000)`, and the same
rules at the seam and at the end. A comparison of single voices (mono and
stereo, output at 22050, 44100 and 48000 Hz, frequencies from 8000 to
96000, five volumes, four pans, looping and not, 20000 frames each, 33.6
million samples) gives:

- no sample more than 1 LSB from the float mixer's rounded output, and
  2.7% of samples 1 LSB away, from float rounding;
- 40 of the 480 cases that don't loop end on a different frame: the float
  mixer's position is a running sum of doubles, which can fall just short
  of the end (18000 steps of 1/6, say) and play the last frame once more.
  A sound of 30000 frames played at 30000 Hz at 44.1 kHz is one: it takes
  exactly 44100 output frames, and output frame 44100 is at position
  30000, past the data, where the pool has stopped. The float mixer is
  then just under 30000 and adds the held last frame once more. A test
  plays that case with a second voice on the same sound.

The float mixer rounds the whole sum once, so with several voices it can
differ from the pool by up to half an LSB per voice.

## Speed

Mixing 64 looping voices at 48 kHz in 1024-frame blocks on one M1 Pro
core takes about 75 µs of CPU per voice per second of output for 16-bit
mono with linear interpolation, 103 µs for 16-bit stereo, 110 µs for 8-bit
stereo, and about 50 µs with nearest-frame. 64 voices cost under 1% of
the core. These were measured while the machine was busy with other work,
so treat them as rough.

## Where this fits

TABBY keeps one implementation of each feature, with each engine's
differences as options of it. The pool is meant to become one more
behaviour of the shared voice core once that core exists here. It's
separate for now because DirectSound's rules differ from a tracker voice's
in ways that would each be an option of the core: a 16-bit interpolation
fraction, the loop seam reading frame 0 of the sound in place, the
program's buffer read in place, a correctly rounded dB gain table at 16-bit
scale, rounding per voice, immediate changes and no tick timing. The tests
here are written against the arithmetic above, so they can check the core
once it carries these voices.

## Linking

A program that only uses this API links the pool's objects from
libtabby and the C library: `tools/check-reach.sh` (`make check-reach`,
CTest `reach`) links such a program and checks that.

On 32-bit targets the pool calls the compiler's 64-bit division helpers
(`__udivdi3`, `__umoddi3`) when a frequency is set, once per mix call for
each silent voice, and in `tabby_sfx_bass_attenuation()` at 24 bits. The loops
that mix voices and streams have no division.

## On the Wii

The library builds with devkitPPC (`cmake -B build-wii
-DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake`). `sfx-check` built for the Wii and run in Dolphin prints the same 42
lines as on macOS arm64, hashes and status lines included. In Dolphin the
whole check (18 seconds of audio over six mixes, about six voices at a
time) takes about 0.25 s.
The unit cases in `tests/sfx/sfx-test.c` pass there too (libtabby at its
first sfx commit, devkitPPC with GCC 16).

## Tests

`tests/sfx/sfx-test.c` (`make check-sfx`, CTest `sfx-*`):

- every call and every error it can return: options out of range and an
  older, shorter options struct; formats, rates and alignment; full sound
  and voice pools; double frees, freed and made-up IDs on every voice call,
  values out of range leaving the voice unchanged; reused slots getting new
  IDs;
- the gain table against `2^30 * 10^(-a / 2000)` computed in double
  precision, entry by entry, and falling strictly;
- volume and pan against the rule above and against the dB formula itself
  (within half an LSB plus rounding), including the cases that add up to
  silence;
- 8 and 16 bits, mono and stereo, at half speed so every other frame is
  interpolated, and nearest-frame;
- status exact to the frame: a voice running out at the end of a block and
  part way through one, staying stopped at the end, play from the end, stop
  and play between two parts of a block, set_position on a playing voice,
  looping and turning the loop off, and the frame at a fractional step;
- the loop seam at 22050, 44100 and 48000 Hz with frequencies from 22050 to
  199999 against the arithmetic written out in the test, halfway across the
  seam at half speed, the held last frame, and a one-frame sound;
- loops inside a sound: 7 loops at 5 frequencies, audible and silent and with
  both interpolations, against the arithmetic written out in the test, the
  loop turned off part way, and a voice that begins past its loop;
- changing the output rate in the middle of a voice, there and back;
- a 24-voice scene (random formats, rates, frequencies, volumes, pans,
  starts, and a stop, move or change part way through) that has to give
  the same mix with the voices made in three orders, in one block or
  random blocks, and as the sum of each voice mixed alone, with both
  interpolations;
- a silent voice stopping on the same frame as an audible one, frame by
  frame over the end of the sound;
- voices sharing a sound, freeing a sound while its voices play, a
  referenced buffer changed between mix calls, and a copy that doesn't
  follow its source;
- the last frame of a voice that doesn't loop, when its end falls exactly
  on an output frame part way through a block, with another voice on the
  same sound still playing;
- streams: the errors, mono and stereo at seven volume and pan settings
  against a voice playing the same data at the output rate, in random
  pieces, and with voices playing, in either order and two block splits;
- BASS's values: every SetVolume and SetPan value captured from BASS
  2.0.0.22 and 1.8 at maxvol 100 (201 pans and 101 volumes each, with the
  default curves and with the curve options), the 24-bit volumes (only 25
  and 50 differ), and for every v at twelve other maxvols from 1 to 10000
  the formula in double precision where that can tell, with 24 bits never
  more than one away;
- the caller's allocator: every block comes from it and goes back with its
  size, a failure at each allocation in turn leaves nothing behind, and an
  allocator missing a function is refused.

`tests/sfx/asset-test.c` (`make check-sfx`, CTest `asset-*`) has the bank
and event cases listed in `docs/assets.md`.

### sfx-check

`make check` builds `sfx-check` (`tests/sfx/sfx-check.c`), which a
program embedding the pool can run, or build into its own target, to see
that it gets the same output. It plays a fixed three-second scene at
22050, 44100 and 48000 Hz: four sounds, one in each format, six voices
(two of them looping) of which three share one sound, with volume, pan and frequency
changes, a stop and restart, a move, a sound freed while it plays and a
voice freed part way. It prints the voices' status at a few points and a
hash of each mix, and mixes each scene again in random block sizes, which
has to give the same mix. Its sounds are made with integer arithmetic, so
nothing depends on the platform's libm. `-o FILE.wav` writes the
44100 Hz mix, clipped to 16 bits.

The hash lines on every platform should be:

    rate 22050
      frames 66150, peak 56847, hash 1abd3e449e2e5144
    rate 44100
      frames 132300, peak 58496, hash 0dc188c1201c45aa
    rate 48000
      frames 144000, peak 55398, hash 97d1568b9de95719

It ends with `DONE` and exits 0 when every block-size check passed.
`tests/sfx/check-sfx.sh` compares the whole output, status lines included,
with `tests/sfx/sfx-check-expected.txt`.
