/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Assets: memory the host lends to TABBY, with a reference count and a
 * release that waits for the voices reading it, and the event ring that
 * says when that memory is free again.
 *
 * The rule: the host's memory is read until the idle event, never after.
 *
 * The one kind of asset so far is an effects bank, a set of the effects
 * pool's sounds under one handle. docs/assets.md has the details. */

#ifndef TABBY_ASSET_H_
#define TABBY_ASSET_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/sfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An asset's handle. Like sound and voice IDs it names a slot and a
 * generation; 0 is never a handle. */
typedef uint32_t tabby_asset_id;
#define TABBY_ASSET_NONE 0

/* ------------------------------------------------------------------------ */
/* Events */

enum {
	TABBY_EVENT_VOICE_ENDED = 1, /* id: the voice; asset: its bank, or 0; detail: TABBY_VOICE_END_* */
	TABBY_EVENT_BANK_IDLE = 2,   /* asset: the bank; bytes: the memory nothing reads any more */
	TABBY_EVENT_UNDERRUN = 3,    /* id: the music (tabby/stream.h) that ran out of data */
	/* From a player (tabby/player.h), posted by its render call. detail is
	 * the frame within that call where the change is heard, and bytes the
	 * frame counted from the player's create or last seek. */
	TABBY_EVENT_SONG_ROW = 4,    /* id: the order, 0xFFFFFFFF for a row no order
	                                plays; asset: the row that starts there */
	TABBY_EVENT_SONG_WRAP = 5,   /* the song wrapped at its end */
	TABBY_EVENT_SONG_END = 6,    /* the song ended: no frames follow */
	/* IT rules with the midi_events option: one piece of a MIDI message. id:
	 * bytes 0..3 (byte k in bits 8k..8k + 7); asset: bytes 4..6 in bits 0..23,
	 * the piece's byte count in bits 24..27, bit 31 when more pieces follow */
	TABBY_EVENT_SONG_MIDI = 7,
};

/* Why a voice ended */
enum {
	TABBY_VOICE_END_FINISHED = 0, /* it played to the end of its sound */
	TABBY_VOICE_END_RELEASED = 1, /* its bank's release stopped it, at once or after a fade */
};

struct tabby_event {
	uint32_t type;      /* TABBY_EVENT_* */
	uint32_t id;
	tabby_asset_id asset;
	uint32_t detail;
	uint64_t bytes;
};

/* A ring of events with one producer, the mix side (the pool and music
 * player calls it's attached to, which the host already serialises), and
 * one consumer, whoever calls tabby_event_ring_pop(), which needn't take
 * the audio lock. Nothing is allocated after creation. When the ring is
 * full, new events are dropped and counted. */
typedef struct tabby_event_ring tabby_event_ring;

/* capacity is rounded up to a power of two, 2 to 65536. allocator NULL
 * means malloc and free. */
int tabby_event_ring_create(tabby_event_ring **out, uint32_t capacity,
	const struct tabby_sfx_allocator *allocator);
/* Safe on NULL. Detach it from the pool and players first. */
void tabby_event_ring_destroy(tabby_event_ring *r);
/* Takes the oldest event: 1 if there was one, 0 if the ring is empty */
int tabby_event_ring_pop(tabby_event_ring *r, struct tabby_event *ev);
/* Events dropped because the ring was full, since it was made */
uint32_t tabby_event_ring_dropped(tabby_event_ring *r);

/* Where the pool posts its events, or NULL for nowhere (the default).
 * Voice-ended events are posted for voices that reach the end of a sound
 * that doesn't loop and for voices a bank's release stops; not for the
 * host's own stop and free calls. */
int tabby_sfx_set_event_ring(tabby_sfx *s, tabby_event_ring *ring);

/* ------------------------------------------------------------------------ */
/* Effects banks */

/* What happens to voices still playing a bank when its last reference
 * goes */
enum {
	TABBY_RELEASE_LET_FINISH = 0, /* they play to the end of their sound; looping is turned off */
	TABBY_RELEASE_FADE = 1,       /* they fade out over fade_frames of output, then stop */
	TABBY_RELEASE_STOP = 2,       /* they stop now, with no fade, so they can click */
};

/* Makes an empty bank, with one reference. The pool needs max_banks in its
 * options. */
int tabby_sfx_bank_create(tabby_sfx *s, tabby_asset_id *out);

/* Adds a sound to the bank: tabby_sfx_sound_from_pcm() with copy 0, so the
 * pool reads pcm in place, and with the bank's lifetime. The sound plays
 * like any other until the bank is released. Bounded time, no allocation. */
int tabby_sfx_bank_add_sound(tabby_sfx *s, tabby_asset_id bank, const void *pcm, uint32_t frames,
	int bits, int channels, uint32_t rate, tabby_sfx_sound_id *out);

/* Another holder: one more release needed */
int tabby_asset_retain(tabby_sfx *s, tabby_asset_id bank);

/* Drops a reference. When the last one goes, the bank's sound IDs stop
 * working, no voice can start from it again (tabby_sfx_voice_play() on a
 * voice of the bank returns TABBY_SFX_ERR_ID), and the voices still
 * playing it end by the policy. Once none is left, the bank is idle: the
 * pool posts TABBY_EVENT_BANK_IDLE and tabby_asset_idle() says 1, and from
 * then on nothing reads the bank's memory. That can happen inside this
 * call, when no voice was playing. */
int tabby_asset_release(tabby_sfx *s, tabby_asset_id bank, int policy, uint32_t fade_frames);

/* 1 once a released bank is idle, 0 while it's held or voices still read
 * it, or a negative error */
int tabby_asset_idle(const tabby_sfx *s, tabby_asset_id bank);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_ASSET_H_ */
