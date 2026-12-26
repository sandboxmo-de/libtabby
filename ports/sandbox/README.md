# The Sandbox sound back end

This is a sound back end for the Sandbox app framework: an `SbxAudio` as its `sbx/audio.h` describes,
on libtabby's effects pool (`tabby/sfx.h`) and module players (`tabby/player.h`). It plays the "pcm" and
"mod" bank kinds, and it can make such banks out of sound files and modules. It's a library of its own, `libtabby-sbx.a`, and libtabby builds without it unless
you ask for it. It needs the framework's headers and links none of its code.

## Building

With make, `SANDBOX_DIR` is the folder that holds the framework's `include/sbx`:

```
make sbx SANDBOX_DIR=../sandbox         # libtabby-sbx.a
make check-sbx SANDBOX_DIR=../sandbox   # its tests; also check-sbx-asan and check-sbx-tsan
cc app.c -Ilibtabby/include -Ilibtabby/ports/sandbox -Isandbox/include libtabby-sbx.a libtabby.a -lm
```

With CMake, set it before adding libtabby and link `tabby::sbx`, which brings `tabby::tabby` along:

```cmake
set(SANDBOX_DIR ${CMAKE_SOURCE_DIR}/third_party/sandbox)
set(TABBY_SONG OFF)          # only if there's no music: sounds need just TABBY_SFX and TABBY_DECODE
add_subdirectory(third_party/libtabby)
target_link_libraries(app PRIVATE tabby::sbx)
```

or install libtabby configured with `-DSANDBOX_DIR=...` and find it. The framework's headers aren't
installed with it, so the app has to have them on its own include path:

```cmake
find_package(tabby 0.0 REQUIRED COMPONENTS sbx)
target_link_libraries(app PRIVATE tabby::sbx)
```

Without `TABBY_SONG` there's no player and no `tabby_sbx_songs_*`, and samebits isn't needed (CMake only;
the makefile always builds all of libtabby). With it, an app that never calls `tabby_sbx_songs_add()` still
links no player.

The framework's headers have to be new enough for `sbx/audio.h` to have `fade` in `SbxAudioVt`. An app
that was compiled with older ones still works, since the structs say how big they are.

The framework's `SBX_PROFILE` changes its structs, so the back end has to be built with the app's: in
`CFLAGS`, or in CMake with `target_compile_definitions(tabby-sbx PUBLIC SBX_PROFILE=...)`. Nothing in
the back end uses floating point.

## Using it

```c
#include "tabby-sbx.h"

struct tabby_sbx_options opt;
SbxAudio *audio;
tabby_sbx_files *files;
SbxAudioPart part;
SbxBank bank;
SbxVoice voice;
SbxVoiceParams p = { .struct_size = sizeof(p), .volume = 1024 };

tabby_sbx_options_default(&opt);
opt.host_event = host_event;   /* the SbxHostEventFn and user the app has, for voices that end and idle banks */
opt.host_user = host_user;
tabby_sbx_create(&audio, &opt);

tabby_sbx_files_create(&files, NULL);
tabby_sbx_files_add(files, sbx_id("jump"), bytes, size, TABBY_SBX_LOOP_NONE);
tabby_sbx_files_part(files, &part);
audio->vt->bank_load(audio, sbx_id("pcm"), &part, 1, &bank);

audio->vt->play(audio, bank, sbx_id("jump"), &p, &voice);
```

The platform's audio thread calls `audio->vt->render`, and the app calls `audio->vt->frame` once a
frame. Stop the audio thread's calls before `tabby_sbx_destroy()`. Keep `files` until the bank's idle event
or until after `tabby_sbx_destroy()`.

A bank from another decoder works too: anything that's a valid `SbxPcmBank`. A sound's rate has to be
100 to 200000 Hz, or `bank_load` returns `SBX_ERR_UNSUPPORTED`.

### Banks from files

`tabby_sbx_files_add()` decodes one file and adds it under an id: any 32-bit number, or `sbx_id()` of a
name. The bytes say what the format is: WAV, `.au` (mu-law and A-law included), Ogg Vorbis, MP3 or FLAC.
An error, a duplicate id among them, leaves the bank as it was. All the decoding and allocating is done
there and in `tabby_sbx_files_part()`. For a moment that call needs up to twice the bank's memory.

### Songs

A "mod" bank holds modules: IT, XM, S3M, MOD, MO3 and the others `tabby/song.h` reads. It's prepared like a
bank of files, under ids of the same sort:

```c
tabby_sbx_songs *songs;

tabby_sbx_songs_create(&songs, 0, NULL);
tabby_sbx_songs_add(songs, sbx_id("level1"), bytes, size, TABBY_SBX_STYLE_DEFAULT, 0);
tabby_sbx_songs_part(songs, &part);
audio->vt->bank_load(audio, sbx_id("mod"), &part, 1, &bank);

p.start = 12;   /* an order; 0 is the beginning */
audio->vt->play(audio, bank, sbx_id("level1"), &p, &voice);
```

`tabby_sbx_songs_add()` decodes the whole song, which can take a second for a big MO3. It can run on
another thread. The style is whose rules the song plays by, and `TABBY_SBX_STYLE_DEFAULT` is BASS 2.0's for
an MO3 and Schism Tracker's for anything else. Keep `songs` until the bank's idle event.

- `max_songs` songs (4 by default) play at once, apart from the `max_voices` sounds. Songs and sounds
  never take each other's places; among songs the rules are the ones below.
- A song goes round until it's stopped. With `loop` 1 it ends where the module does, as
  `SBX_VOICE_FINISHED`.
- `start` is the order it begins at, with the song's own opening tempo and volume. One past the last order, or
  one that can't be played, is `SBX_ERR_INVALID_ARG`.
- Volume, pan, bus and `fade` work as for a stereo sound. The pitch is ignored.
- `SBX_BANK_LET_FINISH` fades a song out over 2 seconds, since a song has no end to play to. That goes for
  one with `loop` 1 too.
- At full volume, a song's samples are exactly what `tabby_player_render()` gives in calls of 256 frames,
  whatever sizes `render` is called with, up to the clipping of the sum and to the highest rate below.

`play` makes the song's player, so it allocates and takes longer than for a sound: see the table. `frame`
frees it after the song has ended. `render` never does either.

| Rules | `play`, average | `play`, slowest | Memory for each song playing, at most |
|---|---|---|---|
| Schism Tracker's | 0.9 ms | 7.3 ms | 5.4 MB |
| BASS's | 0.05 ms | 0.4 ms | 0.5 MB |

Measured with about 130 modules on a desktop Mac at 48000 Hz; a console takes several times as long. Under
the IT rules most of it is the player reading the patterns and running through the song once to find where it
loops.

**Players made ahead** move that into `tabby_sbx_songs_add()`. Its last argument is how many to make for the
song. Each one serves one `play`, which then only sets the output rate if it isn't 48000 Hz and goes to `start`, under 0.05 ms
on that Mac. When they're used up `play` makes its own. A player isn't used twice: `frame` frees it when its
song has ended. Each takes the memory a playing song does, from the prepare call on: on average 0.7 MB under the
IT rules and 0.2 MB under BASS's, and up to the 5.4 and 0.5 MB in the table.

**When the output's rate changes**, a song goes on at the new one, at the same pitch and speed. The second
argument of `tabby_sbx_songs_create()` is the highest rate its songs are made for, 48000 Hz by default. It matters
only under a BASS style, where a player has buffers that go with the rate, about half a byte for each Hz: 24 KB
for each player at 48000 Hz, 48 KB at 96000 and 96 KB at 192000. When the output is faster than that, such a song is
rendered at a half of its rate (or a third, and so on) and filled in between in straight lines. That's
cheaper too, but a little duller at the top. A small device whose output never changes can pass the rate it has,
from 8000 up. The IT rules have no such buffers, and their songs follow any rate up to 192000 Hz.

## What the settings do

- **Volume** is linear: 1024 is the sound as it is, 512 half its amplitude, 0 silence. A bus's volume
  multiplies it and works the same way. Every bus starts at 1024.
- **Pan** leaves the near side alone and lowers the far side in a line, to nothing at 1024 or -1024. At 0
  both sides are at full volume. For a stereo sound it does the same to its two channels.
- **Pitch** is in cents, and 0 is the sound's own. The result is rounded to a whole number of Hz and kept
  within 100 to 200000 Hz.
- **Loop** 0 is the sound's own setting, 1 plays it once to the end of its data, and 2 repeats it until
  it's stopped: its loop if it has one, or else all of it. `set` changes it too. Any other value is
  `SBX_ERR_INVALID_ARG`.
- **Priority**: a higher number matters more. 0 is the lowest and a fine default.
- **Bus** is any of 256; 0 is one like the others.

So a caller that zeroes the struct and sets `struct_size`, `volume` and `pan` hears the sound at its own
pitch, on bus 0. Volumes and pans out of range count as the nearest end of it. `set` sets everything in the struct,
the priority and bus too.

A new sound starts at its volume at once. A volume, pan or bus that changes while the sound plays goes to
its new value in a straight line over 5 ms from the next `render`, so it doesn't click. A stopped or stolen
voice fades out over the same 5 ms, or less if many end at once. Its `SBX_EV_VOICE_ENDED` comes after that,
but it doesn't count as one of the `max_voices` meanwhile. A new pitch acts at once.

`fade` moves a voice's volume in a straight line, on top of its pan and bus and of a bank's fade. A fade over
0 ms takes the usual 5. With `then_stop` the voice ends when it gets there, after another 5 ms down to
silence if the volume it goes to isn't 0. `set` ends a fade and drops its `then_stop`, and a new fade
replaces the one before.

### Events

`frame` sends `SBX_EV_VOICE_ENDED` once for every voice, and `SBX_EV_BANK_IDLE` once for every freed bank, after
its voices' events. They go to `host_event` in the options and nowhere else, and never from `render`. The host
can call the back end from there. `SBX_EV_BANK_IDLE` has the bank's handle in `data.i[0]`, which is where an
`SbxBankIdle` in the event's data has it. Without a `host_event`, keep bank memory until after
`tabby_sbx_destroy()`.

### When every voice is busy

`max_voices` sounds (64 by default) play at once. One more takes the place of the voice with the lowest
priority, the oldest one if several have it, and that voice ends as `SBX_VOICE_STOLEN`. If every voice has a
higher priority than the new sound, `play` returns `SBX_ERR_FULL` and nothing changes.

`play` also returns `SBX_ERR_FULL` when the commands since the last `render` fill their queue (1024 by default),
or when four times `max_voices` and `max_songs` together handles wait for `frame` to report them. It never waits. `stop`, `set`,
`bank_free` and `set_bus_volume` aren't lost when the queue is full: the next call that finds room sends
them, `frame` included.

### Banks

- `bank` 0 looks in the loaded banks in the order they were loaded. A name that isn't found is
  `SBX_ERR_NOT_FOUND`, and nothing changes. If a bank has a name twice, the first one plays.
- `SBX_BANK_LET_FINISH` turns off a sound's loop, and it plays on to the end of its data. A song fades out over
  2 seconds.
- `SBX_BANK_FADE` lowers the voices in a line over `fade_frames` output frames.
- `SBX_BANK_STOP`, a fade over 0 frames and any other policy stop them at the next `render`, with no
  fade, so they can click.
- A bank with voices is idle once `render` has ended them and `frame` has taken that in. If the device is
  gone and `render` isn't called, that waits until it is again, or until `tabby_sbx_destroy()`.

### Output

`render` takes any rate and channel count, and both can change with every call. Voices keep their place
and pitch. Mono gets the mean of the two sides, and channels after the second are silent. Between 4000
and 192000 Hz the sounds are mixed at the device's rate. Above that each frame is repeated, and below it
one in several is used. With a rate of 0 it writes silence, and the voices wait. The sum of the voices is
clipped to 16 bits. Sounds started while there's no device all begin when it arrives.

## Threads

The app's thread calls everything but `render`, and `tabby_sbx_songs_*` and `tabby_sbx_files_*` can be called
on any thread. The two sides share two queues, each with one writer and
one reader, and no locks. `host_event` is called on the app's thread. `render` doesn't allocate, free,
lock, log or call back. `play` looks the name up in an index made by `bank_load` and queues one command;
it doesn't decode, and it allocates only for a song. A song's player is handed to `render` complete, and comes
back through the queue when the song has ended.

No call on either side ever waits for the other. On a console with one core the sound thread interrupts
the app's thread anywhere and runs until it's done, so a loop that waited for the app's side would never
end. When a queue is full, `play` returns `SBX_ERR_FULL`, and what the other calls ask for is kept and
sent by a later one. The queue back to the app has room for every voice there can be, so `render` always has room for an ended one. Code added to the
back end has to keep to this. `make check-sbx-hook` calls `render` at every point of the app's calls where
the two sides share something, and `make check-sbx-tsan` runs them on two threads at once.

## What isn't there yet

- Sounds placed in 3D. `play` with `positional` set returns `SBX_ERR_UNSUPPORTED`, `set` with it does
  nothing, and so does `set_listener`. A caller can work out a volume and pan itself.

## License

libtabby and this back end are under the MIT license (`LICENSE` in libtabby's folder); an app that ships
them includes that text. An app that uses `tabby_sbx_files_add()` also links the decoders libtabby was built
with: minimp3 (CC0), stb_vorbis (public domain) and dr_flac (public domain or MIT-0), none of which needs
a notice. `TABBY_DECODE_MP3`, `TABBY_DECODE_VORBIS` and `TABBY_DECODE_FLAC` leave them out. An app that doesn't call it
links no decoder.
