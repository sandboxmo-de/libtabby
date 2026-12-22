/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the common player layer gives each rule set's player. */

#ifndef TABBY_PLAYER_INTERNAL_H_
#define TABBY_PLAYER_INTERNAL_H_

#include <stdint.h>

#include "tabby/asset.h"
#include "tabby/edit.h"
#include "tabby/player.h"

/* Posts a player event (TABBY_EVENT_SONG_*) to the ring: order and row in
 * its id and asset, frame the frame within the render call, at the frame
 * since create or the last seek. A full ring drops it and counts it. */
void tabby_player_post(tabby_event_ring *ring, uint32_t type, int order, int row, uint32_t frame, uint64_t at);

/* What one tick of a player's sequencer did, for the play-through seek's
 * driver (SPEC-player 4.2) */
struct tabby_seek_step {
	int ended;              /* the song ended on this tick */
	int row_started;        /* a row started, at order and row */
	int order, row;
	int in_loop;            /* a pattern loop is counting on some channel */
};

/* What a player's rows come from (SPEC-edit 5.1). A song that has ended is
 * marked apart from this. */
enum {
	TABBY_MODE_SONG = 0,    /* the order list */
	TABBY_MODE_PATTERN,     /* one pattern, over and over */
	TABBY_MODE_IDLE,        /* nothing; the voices go on */
	TABBY_MODE_ROW,         /* one row, and then idle */
};

/* Under the IT rules every sample number up to here exists, whatever the song
 * holds: the ones past its count are empty slots (SPEC-player-it-control 1.3) */
#define TABBY_IT_SLOTS 235u

/* The fields of a note the caller's size covers, the rest 0. Returns 1 when
 * the start and the cell are valid. key is set where TABBY_NOTE_TRACKER_KEY counts:
 * a note with that flag has no start, and can be a control note. */
int tabby_note_read(const struct tabby_note *in, struct tabby_note *n, int key);

/* The numbers of the samples and instruments whose notes have started */
struct tabby_played {
	uint8_t *bits[2];       /* by TABBY_PLAYED_* */
	uint32_t count[2];
	size_t bytes[2];        /* what bits has room for */
};
static inline void tabby_played_mark(struct tabby_played *p, int what, uint32_t n)
{
	if (n >= 1 && n <= p->count[what])
		p->bits[what][(n - 1) >> 3] |= (uint8_t)(1u << ((n - 1) & 7));
}

/* The banks and instrument sets a player's voices can be on: the ones it's bound to,
 * and those before the last rebind, or NULL */
struct tabby_player_assets {
	tabby_song_bank *bank[2];
	tabby_song_instruments *insset[2];
};

/* Fills in a voice's level from its position, step and final volume, over the
 * part of the sample it plays: start..end, which it comes back to when loops is
 * set. */
struct tabby_player_voice;
void tabby_voice_level(struct tabby_player_voice *v, const struct tabby_song_sample *s, uint32_t start, uint32_t end,
	int loops);

/* Pairs an old order list with a new one by their common start and end
 * (SPEC-player-it-seek 5.8). alike says whether an old order and a new one are
 * the same music; map gets the new number of each old order, or -1. */
void tabby_match_orders(uint32_t old_count, uint32_t new_count,
	int (*alike)(const void *ctx, uint32_t old_order, uint32_t new_order), const void *ctx, int *map);

struct it_player;
struct bass_player;
struct tabby_player;

/* What a preview pool reads of the player it follows */
struct tabby_player_view {
	const tabby_song_sequence *sequence;
	const struct it_player *it;       /* one of the two is NULL */
	const struct bass_player *bass;
	int ruleset, channels;
	unsigned rate;
	int insmode;                      /* the song's cells name instruments */
};
void tabby_player_view(const struct tabby_player *p, struct tabby_player_view *view);
/* Frames until the player's next tick starts, or 0 when no song plays */
uint32_t tabby_player_next_tick(const struct tabby_player *p);

/* Something that has to know when a player goes. The control thread keeps the
 * list; nothing else in the player reads it. */
struct tabby_player_follower {
	struct tabby_player_follower *next;
	void (*gone)(struct tabby_player_follower *f);
};
void tabby_player_follow(const struct tabby_player *p, struct tabby_player_follower *f);
void tabby_player_unfollow(const struct tabby_player *p, struct tabby_player_follower *f);

/* The IT-rules player behind a common player, or NULL; for the test tools */
struct it_player *tabby_player_it_of(struct tabby_player *p);

#endif
