/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Previews: trying sounds out beside a song, the way tabby/sfx.h plays effects.
 *
 * A tabby_preview is a pool of voices that plays notes on samples and
 * instruments with a rule set's own code. It works with no song, with one that's
 * stopped or ended, and across songs, and it never touches one: a song renders
 * bit for bit the same with or without previews.
 *
 *   tabby_preview_create(&v, &opt);
 *   tabby_preview_follow(v, player);
 *   memset(&n, 0, sizeof(n));
 *   n.size = sizeof(n);
 *   n.channel = TABBY_LANE_AUTO;
 *   n.cell.note = TABBY_NOTE_FIRST + 60;
 *   n.cell.instrument = 3;
 *   tabby_preview_note_on(v, &n, &id);
 *   ...
 *   tabby_preview_note_off(v, id, TABBY_NOTE_RELEASE);
 *
 * The host renders the player into an int32_t buffer with
 * TABBY_PLAYER_S32_ADD, renders the pool into the same buffer for as many
 * frames, then its effects, and clips once.
 *
 * A pool that follows a player reads that player's song: its slide mode, old
 * effects and compatibility rules, macros, mixing volume and pan separation,
 * the player's mixing options and tracker_compat, and the speed and tempo of the moment. It plays at
 * the song's initial global volume, so previews are still heard after a song has
 * faded out. Every note has ticks of its own, starting with its first frame. With
 * no song the pool has an empty song's values (speed 6, tempo 125), and a sample
 * plays under the rules of the format it came from.
 *
 * Lanes are to previews what channels are to song notes: notes on one lane
 * replace each other by the instrument's new note action. There are as many as
 * there are voices. TABBY_LANE_AUTO takes the lowest one with no key held, so
 * chords ring together.
 *
 * Threads: render runs on the audio thread, under the host's lock and not while
 * the followed player renders. Every other call belongs to the control thread.
 * Those marked "lock" are made under the lock. Only create, and set_options for
 * a new rate in a pool without a max_rate, allocate. */

#ifndef TABBY_PREVIEW_H_
#define TABBY_PREVIEW_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/player.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tabby_preview tabby_preview;

struct tabby_preview_options {
	size_t size;               /* sizeof(struct tabby_preview_options) */
	int ruleset;               /* TABBY_SONG_RULES_IT, _BASS20 or _BASS18 */
	uint32_t flags;            /* BASS: behavior flags; 0 means the rule set's preset */
	unsigned rate;             /* Hz, 4000..192000 */
	int channels;              /* 2, or 1 for the rule set's mono mix */
	uint32_t voices;           /* 1..256 */
	uint32_t seed;             /* the pool's own random generator */
	int amplify;               /* BASS: 0..100 */
	int interpolation, ramping, surround;  /* IT rules, as for a player */
	const struct tabby_song_allocator *allocator;  /* NULL: malloc and free */
	tabby_event_ring *events;  /* IT rules: where MIDI messages go, or NULL */
	int midi_events;           /* IT rules: post them. Asking for them later than at
	                              create is an argument error. */
	int tracker_compat;        /* IT rules, as for a player */
	unsigned max_rate;         /* as for a player: with one, a new rate allocates nothing */
};

/* The IT rules, rate 48000, 2 channels, 32 voices, and the rest as
 * tabby_player_options_default() has it */
void tabby_preview_options_default(struct tabby_preview_options *opt);

/* Returns a TABBY_PLAYER_* code; on an error *out is NULL */
int tabby_preview_create(tabby_preview **out, const struct tabby_preview_options *opt);
/* lock, unless nothing renders the pool any more. Notes let go of their banks. */
void tabby_preview_destroy(tabby_preview *v);
/* lock. The rule set, the voice count, the allocator, max_rate and tracker_compat need
 * a new pool. A new rate or channel count stops every note. A pool with a max_rate can get
 * new options on the audio thread, but not a rate above it. While a player is followed, its
 * mixing options, behavior flags, tracker_compat and gain are used in place of these. */
int tabby_preview_set_options(tabby_preview *v, const struct tabby_preview_options *opt);

/* lock. Takes the song's values from a player from now on; notes that sound get
 * them at their next tick. The player has to have the pool's rate and channel
 * count (TABBY_PLAYER_ERR_ARGUMENT) and rule set (TABBY_PLAYER_ERR_RULESET).
 * NULL stops following: the pool keeps the last values, as it does when the
 * player is destroyed. A host that changes the player's rate changes the pool's
 * too. */
int tabby_preview_follow(tabby_preview *v, const tabby_player *p);

/* lock. Plays a note. channel is a lane below the voice count, or
 * TABBY_LANE_AUTO. instruments and bank name sounds from anywhere, for a file
 * browser: cell.instrument is an instrument of the set when one is given,
 * otherwise as in the followed song, or a sample with no song. The note holds a
 * reference on both, so the host can drop its own as soon as this returns.
 *
 * TABBY_NOTE_NEXT_TICK starts it with the followed song's next tick, if the song
 * is playing. The lane starts afresh for each note: center pan, full channel
 * volume and no effect memory. With every voice taken, a new note takes the
 * oldest released one, or else the oldest.
 *
 * *id names the note until it stops, or is 0 when there's nothing to play. */
int tabby_preview_note_on(tabby_preview *v, const struct tabby_note *n, uint32_t *id);
/* lock. As tabby_player_note_off(); id 0 ends every note. */
int tabby_preview_note_off(tabby_preview *v, uint32_t id, int how);

/* lock, on the audio thread. Writes or adds frames frames in a TABBY_PLAYER_*
 * format and returns frames, or 0 for a bad argument. With no note playing it
 * returns after one test, having written silence, or nothing for
 * TABBY_PLAYER_S32_ADD. */
size_t tabby_preview_render(tabby_preview *v, void *out, size_t frames, int format);

/* lock. The notes that sound, as tabby_player_snapshot() gives a player's voices:
 * the lane is the channel. Notes that haven't started aren't in it. */
int tabby_preview_snapshot(const tabby_preview *v, struct tabby_player_voice *voices, int max_voices);

/* Frees banks and instrument sets whose last reference a finished note held.
 * Without the lock; a host calls it now and then, say once per screen refresh.
 * The notes' references are given back by the calls that take the lock. */
void tabby_preview_collect(tabby_preview *v);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_PREVIEW_H_ */
