/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits: changing a song while it plays.
 *
 * An edit is a transaction on a sequence and what it's bound to:
 *
 *   tabby_edit *e;
 *   tabby_edit_begin(&e, song.sequence);
 *   cells = tabby_edit_pattern(e, 3, 0, TABBY_FORM_SOURCE);
 *   if (cells)
 *           cells[row * 64 + channel].note = TABBY_NOTE_FIRST + 60;
 *   err = tabby_edit_apply(e, lock, unlock, mixer);
 *
 * Staging and prepare do all the work, outside the lock and while players
 * render. Commit swaps the result in, for the song and for every player on
 * it, and never allocates or fails. Until then every read through
 * tabby/song.h, and every player, has the song as it was. The song identity
 * stays, so saved states still load.
 *
 * Threads: render may run on an audio thread. Every other call belongs to
 * one control thread. The host's lock is held around render, and around
 * tabby_edit_commit(); staging, prepare and end don't need it. Players on
 * different threads may render at the same time even on the same song, and
 * a commit has to exclude them all.
 *
 * While an edit is open, creating a player on its assets,
 * tabby_player_rebind() and tabby_player_set_options() give the busy error.
 * Binding the assets, and destroying a player on them, have to wait until
 * the edit has ended. */

#ifndef TABBY_EDIT_H_
#define TABBY_EDIT_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/song.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tabby_edit tabby_edit;

/* Opens an edit. TABBY_SONG_ERR_ARGUMENT for a sequence that isn't bound to
 * an instrument set and a bank, TABBY_SONG_ERR_BUSY when an edit is already
 * open on one of the three, TABBY_SONG_ERR_NOMEM. */
int tabby_edit_begin(tabby_edit **out, tabby_song_sequence *q);

/* Checks what's staged and builds everything the commit needs, for the song
 * and its players. Returns the first staging error, TABBY_SONG_ERR_ARGUMENT
 * for a staged value out of range, or TABBY_SONG_ERR_NOMEM; the song and the
 * players are as they were, and after the last one prepare can be called
 * again. After it succeeds nothing more can be staged. */
int tabby_edit_prepare(tabby_edit *e);

/* Makes the edit heard, under the lock that render holds. Only
 * TABBY_SONG_ERR_BUSY, when the edit isn't prepared or was committed. */
int tabby_edit_commit(tabby_edit *e);

/* Closes the edit, committed or not, and frees what's no longer used */
void tabby_edit_end(tabby_edit *e);

/* prepare, lock, commit, unlock, end. The edit is gone whatever it returns;
 * after an error the song is unchanged. lock and unlock may be NULL when
 * nothing renders on another thread. */
int tabby_edit_apply(tabby_edit *e, void (*lock)(void *), void (*unlock)(void *), void *user);

/* Staging. A staging error sticks: prepare returns the first one, so a whole
 * operation can be staged and checked once. After prepare, staging gives
 * NULL or TABBY_SONG_ERR_BUSY and changes nothing. */

/* A pattern to write: a grid of rows x 64 cells, row by row, valid until
 * prepare. It holds the cells the pattern has now, with new rows empty;
 * staging the same pattern again returns the same grid. rows is 1..65535,
 * or 0 for the count it has (64 for a new pattern). Pattern numbers go to
 * 239, or 255 in XM and MOD songs and in MTM songs imported under a BASS rule
 * set, or to the last one an MO3 file had.
 *
 * With TABBY_FORM_IT a source-form pattern is converted as the IT rules read
 * it. The other direction, and staging a pattern twice with a different form
 * or row count, are the argument error.
 *
 * A source-form pattern holds what the format can: at most 64 rows of 8
 * channels in a 669 song, of 32 in an MTM or ULT and of 4 in an STM, and 200 rows
 * of 8 channels in an OKT. More is the argument error. A 669 pattern's speed
 * isn't in a cell: a pattern the file had keeps the one it had, and a new one
 * starts at the song's initial speed. In the IT form the speed is an A.
 *
 * Players read the new cells the next time they read a row. A row that's
 * playing keeps what it read; a pattern delay's repeat reads the new cells
 * under the IT rules and keeps the row under BASS. When the playing pattern
 * gets shorter than the row it's on, play goes on to the next order.
 *
 * XM and MOD songs store their song length and pattern count
 * (raw_song_length and raw_pattern_count in the settings). An edit of the
 * order list sets the first. The second grows to cover the patterns an edit
 * adds and never goes down, so removing a pattern leaves it as it is. IT and
 * S3M songs store a pattern count too, which an edit leaves alone: under the
 * BASS rules it's the larger of that and the highest pattern there is, and
 * an order that names an absent pattern below it plays 64 blank rows. */
struct tabby_song_cell *tabby_edit_pattern(tabby_edit *e, uint32_t pattern, uint32_t rows, int form);
/* Makes a pattern absent */
int tabby_edit_pattern_remove(tabby_edit *e, uint32_t pattern);

/* What an order list change does to the playing position */
enum {
	TABBY_KEEP_ORDER_NUMBER = 0,  /* players stay on their order number */
	TABBY_FOLLOW_MUSIC = 1        /* they move with the music: the lists are matched by their
	                                 common start and end */
};

/* Replaces the order list with 0..256 entries, copied by the call */
int tabby_edit_orders(tabby_edit *e, const uint8_t *orders, uint32_t count, int form, int position);

/* XM, MOD, 669 and some MO3 songs have a restart order, which the IT rules play
 * as a jump they add to the last pattern. This stages that jump into the song
 * itself, with a copy of the pattern and its order when the pattern is used
 * more than once, and sets the restart order to 0. Nothing is staged when the
 * IT rules add no jump. It has to come before anything else in the edit. */
int tabby_edit_restart_rewrite(tabby_edit *e);

/* Sets the song identity saved states are matched on, for a new song or a
 * copy that goes its own way */
int tabby_edit_identity(tabby_edit *e, uint64_t identity);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_EDIT_H_ */
