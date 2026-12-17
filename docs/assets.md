<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Sandbox Mode

     Part of libtabby, under the MIT license. The full text is in LICENSE. -->

# Assets: lending memory to the mixer

`include/tabby/asset.h` covers memory the host owns and TABBY reads while
it plays: when the host may let go of it, and how it finds out. The kind of
asset it has so far is the effects bank. The rule for all of it:

**The host's memory is read until the idle event, never after.**

Until the bank's `TABBY_EVENT_BANK_IDLE` event (or `tabby_asset_idle()`
saying 1), the pool may read any byte of any sound in the bank, from inside
`tabby_sfx_mix_s32()`. From that point on it reads none of them, whatever
the host calls, so the host can free or reuse the memory.

## Why a header of its own

The bank calls are pool calls, and they could have gone in `sfx.h`. They're
in `asset.h` because the lifetime rule and the event ring aren't about the
pool alone: the music player posts its underrun events to the same ring
type (`tabby_music_set_event_ring()` in `stream.h`), and a host's asset
loader deals with banks, events and rings together on its control thread. A
program that only plays sounds never includes it, and `sfx.h` stays the
DirectSound-shaped API it was.

## Banks

```c
struct tabby_sfx_options opt;
tabby_sfx_options_default(&opt);
opt.max_banks = 16;                     /* 0, the default, means no banks */
tabby_sfx_create(&pool, &opt);

tabby_asset_id bank;
tabby_sfx_bank_create(pool, &bank);     /* one reference */
tabby_sfx_bank_add_sound(pool, bank, pcm, frames, 16, 2, 22050, &sound);
/* ... voices made from `sound` play like any other ... */
tabby_asset_release(pool, bank, TABBY_RELEASE_LET_FINISH, 0);
```

- `tabby_sfx_bank_create(pool, &bank)` takes a free bank slot. Its handle
  is a slot and a generation, like sound and voice IDs, so a handle stays
  dead once its bank is gone even when the slot comes back.
- `tabby_sfx_bank_add_sound()` is `tabby_sfx_sound_from_pcm()` with copy 0:
  the pool reads the host's buffer in place. It takes bounded time and
  allocates nothing, so an asset loader can add a bank's sounds one per install
  step. The bank adds up the sounds' bytes for the idle event.
- `tabby_asset_retain()` adds a holder, `tabby_asset_release()` takes one
  away. Two parts of a host that both use a bank each hold it, and nothing
  happens until both have let go.
- When the last reference goes, the bank is released: its sound IDs stop
  working (`tabby_sfx_voice_create()` returns `TABBY_SFX_ERR_ID`),
  `tabby_sfx_voice_play()` on any of its voices returns `TABBY_SFX_ERR_ID`,
  even one that's playing now, so no voice starts from it again, and the
  voices playing it end by the policy. Volume, pan, frequency, position
  and status calls on those voices still work, and the host frees them as
  usual.

The policies:

| policy | what the voices still playing do |
|---|---|
| `TABBY_RELEASE_LET_FINISH` (0, the default) | play to the end of their sound; a looping voice plays to the end of the loop it's in |
| `TABBY_RELEASE_FADE` | fade to silence over `fade_frames` output frames, then stop |
| `TABBY_RELEASE_STOP` | stop inside the release call, with no fade |

A fade of 0 frames is a stop. The fade goes through the pool's own gain
path: every 64 output frames from the release, each voice of the bank gets
an extra attenuation from the pool's dB table, the one whose gain is the
largest at or below a level falling in a straight line from 1 to 0 over
`fade_frames`, found by a binary search of the table. It's added to the
voice's volume, so a voice fades from wherever its volume and pan are, and
the result is the same as if the program had set the voice's volume down
every 64 frames (the `fade` test checks exactly that). The steps are
counted from the release, so how the host splits its mix calls doesn't
change the output. Only a pool with a fading bank mixes in pieces; any
other pool mixes as it always has.

Once the bank is released and no voice of it plays, it's idle. With no
voice playing that happens inside the release call. Otherwise it happens
when the last voice ends, in the mix or in a call that stops it (`stop`,
`free`, or a STOP release). An idle bank's slot goes back to the free list,
its sound slots go when their last voice is freed, and
`tabby_asset_idle(pool, bank)` returns 1 from then on (0 while it's held or
playing, a negative error for a handle that was never valid).

## Events

`tabby_event_ring_create(&ring, capacity, allocator)` makes a ring of
`struct tabby_event`; `tabby_sfx_set_event_ring(pool, ring)` attaches it to
a pool, `tabby_music_set_event_ring(music, ring)` to a music player, and one
ring can serve several of them as long as their calls are serialised (they
usually are, under the host's audio lock). The events:

| type | `id` | `asset` | `detail` | `bytes` |
|---|---|---|---|---|
| `TABBY_EVENT_VOICE_ENDED` | the voice | its bank, or 0 | `TABBY_VOICE_END_FINISHED` or `_RELEASED` | 0 |
| `TABBY_EVENT_BANK_IDLE` | the bank | the bank | 0 | the bank's sounds' bytes, now unused |
| `TABBY_EVENT_UNDERRUN` | the music player's number (`stream-api.md`) | 0 | 0 | 0 |

A voice-ended event is posted when a voice runs out of a sound that
doesn't loop in the mix, or a bank's release stops it (at once or at the
end of its fade). The host's own `tabby_sfx_voice_stop()` and
`_voice_free()` post nothing, since the host knows about those already.
A bank's idle event always comes after the voice-ended event of its last
voice, in the same call.

The ring has one producer and one consumer. The producer is whoever makes
the pool and player calls (the mix, and the control calls that can stop
voices), which the host already keeps from running at once. The consumer
is the one thread that calls `tabby_event_ring_pop()`, typically the
host's control or main thread, and it needn't take the audio lock: the two
sides share only two 32-bit counters, each written by one side, with a
release store after writing and an acquire load before reading
(`src/tabby-atomic.h`; `docs/stream-api.md` has the details and what a
compiler without atomics needs). Nothing is allocated after creation.
When the ring is full, a new event is dropped and
`tabby_event_ring_dropped()` counts it; `tabby_asset_idle()` is there for a
host that can't size its ring for the worst case.

## Tests

`tests/sfx/asset-test.c` (`make check-sfx`, CTest `asset-*`):

- `same_output`: a bank's sound plays bit for bit like the same buffer
  made with copy 0;
- `let_finish`: a looping voice and a one-shot voice of a bank playing at
  the release play on exactly as if the program had turned the loop off,
  nothing new starts from the bank, the events come in the order the
  voices end and then the bank's with its bytes; afterwards the buffers
  are overwritten and a stopped voice moved and mixed, and nothing of
  them reaches the output;
- `fade`: fades of 1, 63, 64, 65, 1000 and 4410 frames against a second
  pool that sets the voice's volume by hand every 64 frames, mixed in
  random block sizes; and a long fade that falls by steps 64 frames apart
  on one side while a plain voice on the other side plays through;
- `stop`: two voices stopped inside the release call, their events and the
  bank's, silence afterwards, and a fade of 0 frames acting as a stop;
- `no_voices`: each policy with no voice playing goes idle in the call,
  with the bytes of a 16-bit stereo and an 8-bit mono sound;
- `refcount`: two holders, the first release (with STOP) changing nothing,
  output equal to a plain pool's, then retain and release down to idle;
- `event_order`: plain voices' and a bank's voices' events in the order
  they end in the mix, the host's own stop posting nothing, the bank going
  idle after its last voice, and a full ring dropping and counting;
- `arguments`: every error, a pool without banks, slots reused with new
  handles.
