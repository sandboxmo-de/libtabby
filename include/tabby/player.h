/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Players: render a song model's sequence under a player rule set.
 *
 * A player reads a sequence, the instrument set it's bound to and the bank
 * that set is bound to, and never writes to any of them, so any number of
 * players can share them. Everything a player needs is allocated in
 * tabby_player_create() (and in tabby_player_set_options() for a new rate);
 * render, seek, position, mute and solo never allocate.
 *
 * Threads: create, destroy, set_options, seek and render on players that
 * share an asset must not overlap. A host that mixes on an audio thread
 * makes these calls under the lock its callback holds. */

#ifndef TABBY_PLAYER_H_
#define TABBY_PLAYER_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/song.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes; the values match tabby/song.h's */
enum {
	TABBY_PLAYER_OK = 0,
	TABBY_PLAYER_ERR_ARGUMENT = -1,    /* NULL pointer, bad option, or a mode the rule set lacks */
	TABBY_PLAYER_ERR_NOMEM = -2,
	TABBY_PLAYER_ERR_RULESET = -5,     /* the rule set isn't in this build */
	TABBY_PLAYER_ERR_CONTENT = -6,     /* the rule set can't play this content */
	TABBY_PLAYER_ERR_POSITION = -7,    /* a seek target outside the song */
};

/* Output formats. Channels are interleaved, left first. */
enum {
	TABBY_PLAYER_S16 = 0,      /* int16_t, native byte order */
	TABBY_PLAYER_FLOAT,        /* float, full scale +-1.0 */
	TABBY_PLAYER_S32_ADD,      /* adds into the caller's int32_t at 16-bit scale, wrapping */
	TABBY_PLAYER_S32,          /* int32_t, full scale 2^31 */
};

/* Seek modes */
enum {
	TABBY_SEEK_RESET = 0,      /* the song's initial state, voices cut */
	TABBY_SEEK_KEEP,           /* song state and voices kept, the tick's remainder dropped */
	TABBY_SEEK_CUT,            /* song state kept, voices cut */
	TABBY_SEEK_PLAYTHROUGH,    /* the state playing from the start to the row gives */
};

struct tabby_player_options {
	size_t size;               /* sizeof(struct tabby_player_options) */
	int ruleset;               /* TABBY_SONG_RULES_*; DEFAULT means the sequence's import rule set */
	uint32_t flags;            /* the rule set's behavior flags; 0 means its own preset */
	unsigned rate;             /* Hz, 4000..192000 */
	int channels;              /* 1 or 2 */
	uint32_t seed;             /* the random generator's seed */
	int loops;                 /* further wraps at the end of the song: -1 for ever, 0 to stop */
	int amplify;               /* BASS: 0..100 */
	const struct tabby_song_allocator *allocator; /* NULL: malloc and free */
	int playthrough;           /* reserve the play-through seek's memory at create */
};

/* rate 48000, 2 channels, seed 1, loops 0, amplify 50, the rest 0 */
void tabby_player_options_default(struct tabby_player_options *opt);

typedef struct tabby_player tabby_player;

/* Makes a player for a sequence that's bound to its instrument set and bank.
 * The player takes a reference on the sequence. It may build the bank's edge
 * records for its rule set; that's the only change it makes to an asset. On
 * any error *out is NULL and nothing is left allocated. */
int tabby_player_create(tabby_player **out, tabby_song_sequence *sequence,
	const struct tabby_player_options *opt);
void tabby_player_destroy(tabby_player *p);

/* Changes the flags a rule set lets change while playing, the amplify level,
 * the loop count and the rate, between render calls. The rule set, the
 * channel count, the seed and the allocator need a new player. On an error
 * nothing changes. */
int tabby_player_set_options(tabby_player *p, const struct tabby_player_options *opt);

/* Writes up to frames frames and returns how many it wrote: all of them, or
 * fewer when the song ends, and 0 after that. */
size_t tabby_player_render(tabby_player *p, void *out, size_t frames, int format);

/* Moves to a row of an order. TABBY_PLAYER_ERR_POSITION for a target outside
 * the song, TABBY_PLAYER_ERR_ARGUMENT for a mode the rule set doesn't have;
 * either way nothing changes. */
int tabby_player_seek(tabby_player *p, int order, int row, int mode);

struct tabby_player_position {
	int order, row;            /* of the last frame delivered */
	uint64_t frames;           /* delivered since create or the last seek */
};
void tabby_player_position(const tabby_player *p, struct tabby_player_position *pos);

/* 1 once the song has ended and its last frame has been delivered */
int tabby_player_ended(const tabby_player *p);

/* The order list as the rule set plays it */
const uint8_t *tabby_player_orders(const tabby_player *p, int *count);

/* Bytes the player holds through its allocator */
size_t tabby_player_bytes(const tabby_player *p);

#ifdef __cplusplus
}
#endif

#endif
