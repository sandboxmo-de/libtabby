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

/* The fields of a note the caller's size covers, the rest 0. Returns 1 when
 * the start and the cell are valid. */
struct tabby_note;
int tabby_note_read(const struct tabby_note *in, struct tabby_note *n);

/* Pairs an old order list with a new one by their common start and end
 * (SPEC-player-it-seek 5.8). alike says whether an old order and a new one are
 * the same music; map gets the new number of each old order, or -1. */
void tabby_match_orders(uint32_t old_count, uint32_t new_count,
	int (*alike)(const void *ctx, uint32_t old_order, uint32_t new_order), const void *ctx, int *map);

/* The IT-rules player behind a common player, or NULL; for the test tools */
struct it_player;
struct tabby_player;
struct it_player *tabby_player_it_of(struct tabby_player *p);

#endif
