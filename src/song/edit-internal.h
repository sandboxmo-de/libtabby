/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What an open edit holds. edit.c has the transaction, patterns and orders;
 * edit-samples.c the bank's part, edit-instruments.c the instrument set's and
 * edit-settings.c the song's own values. */

#ifndef TABBY_EDIT_INTERNAL_H_
#define TABBY_EDIT_INTERNAL_H_

#include "song-internal.h"
#include "tabby/edit.h"

enum { TABBY_EDIT_OPEN = 0, TABBY_EDIT_PREPARED, TABBY_EDIT_COMMITTED };

struct tabby_staged_pattern {
	struct tabby_staged_pattern *next;
	uint32_t pattern;
	uint32_t rows;
	int form;
	int same;                       /* what's staged is what the song has */
	int removed;
	int from_restart;               /* the restart rewrite staged it in the source form */
	struct tabby_song_cell *grid;   /* rows * 64 cells, or NULL */
	/* built by prepare: the cells the sequence gets, no wider than needed */
	uint32_t width;
	struct tabby_song_cell *cells;
	uint64_t own_ends;              /* struct tabby_song_pattern's */
};

struct tabby_staged_sample {
	struct tabby_staged_sample *next;
	uint32_t n;
	struct tabby_song_sample was;   /* the record it started from */
	struct tabby_song_sample rec;   /* what the host writes */
	/* the waveform, in the bank's memory. A commit gives it to the bank. */
	int data_staged;
	uint32_t frames, data_flags;    /* TABBY_DATA_* */
	void *data;
	size_t data_bytes;
	const void *lent;               /* or the host's points */
};

/* The bank as prepare builds it: a new table of records beside the one that plays.
 * What didn't change shares its data and edge records with the old table. */
struct tabby_bank_build {
	struct tabby_bank_change change;
	uint8_t *what;                  /* change.what */
	uint8_t *mine;                  /* per new record: KEEP_* bits of what the edit made */
	uint8_t *kept;                  /* per old record: KEEP_* bits of what the new table has */
	uint32_t old_count, count;
};

struct tabby_staged_instrument {
	struct tabby_staged_instrument *next;
	uint32_t n;
	int removed;
	int origin;                     /* TABBY_INSTRUMENT_* */
	int remade;                     /* rec started from the defaults, since the old one was taken out */
	struct tabby_song_instrument was, rec;  /* as for samples */
};

struct tabby_set_build {
	struct tabby_set_change change;
	uint8_t *mine;                  /* per new record: 1 when the edit made it */
	uint8_t *kept;                  /* per old record: 1 when the new table has it too */
	uint8_t *origin;                /* change.origin */
};

/* The settings, the channels, the macros and the message, which are staged together */
struct tabby_staged_song {
	struct tabby_song_settings settings;
	struct tabby_song_channel channels[TABBY_SONG_CHANNELS];
	uint8_t macros[TABBY_SONG_MACROS * 32];
	int message_staged;
	/* in the sequence's memory; after a commit it's the one that was replaced */
	char *message;
	size_t message_length, message_size;
	struct tabby_settings_change change;
};

struct tabby_edit {
	struct tabby_song_mem mem;      /* the edit's own memory */
	tabby_song_sequence *q;
	tabby_song_instruments *ins;
	tabby_song_bank *bank;
	int state;                      /* TABBY_EDIT_* */
	int error;                      /* the first staging error */
	struct tabby_staged_pattern *staged;
	uint8_t changed[TABBY_CHANGED_BYTES];
	int orders_staged, orders_form, position;
	uint8_t orders[256];
	uint32_t order_count;
	int restart_staged;             /* the restart order becomes 0 */
	int identity_staged;
	uint64_t identity;
	struct tabby_staged_sample *samples;
	/* a move of samples: from, as the call gave it, and what it makes of each old number */
	int move_staged, fix_references;
	uint32_t *from, from_count;
	uint32_t *moved;                /* bank_count + 1 entries */
	uint32_t bank_count;            /* the samples there were when the edit began */
	/* prepare: the sequence as it will be. The patterns nothing touched share
	 * their cells with the one that's playing. After a commit it holds the
	 * pattern table that was replaced. */
	tabby_song_sequence *now;
	struct tabby_bank_build *bank_build;    /* NULL when no sample changes */
	struct tabby_staged_instrument *instruments;
	/* the same for a move of instruments */
	int ins_move_staged, ins_fix_references;
	uint32_t *ins_from, ins_from_count;
	uint32_t *ins_moved;            /* ins_count + 1 entries */
	uint32_t ins_count;
	struct tabby_set_build *set_build;      /* NULL when no instrument does */
	struct tabby_staged_song *song; /* NULL when none of its parts is staged */
	struct tabby_song_change change;
};

/* Keeps the first staging error, and returns this one */
int tabby_edit_fail(tabby_edit *e, int error);
/* What's staged for a pattern, or NULL */
struct tabby_staged_pattern *tabby_edit_find_pattern(tabby_edit *e, uint32_t pattern);
/* The most channels a pattern can have in the own form of a song of the format */
uint32_t tabby_edit_source_channels(int format);
/* What an edit that writes in makes of channel n, its header bytes with it. out starts as the
 * channel is now. Returns 1 when an S3M's header gets a pan byte. */
int tabby_edit_new_channel(const tabby_song_sequence *q, int n, const struct tabby_song_channel *in,
	struct tabby_song_channel *out);

/* edit-samples.c. build makes bank_build from what's staged; swap puts it in the
 * bank, in the commit; drop frees it, or after a commit what it replaced; end frees
 * what's staged. */
int tabby_edit_bank_build(tabby_edit *e);
/* Gives the cells the numbers moved says for the first count of theirs */
int tabby_edit_renumber_cells(tabby_edit *e, const uint32_t *moved, uint32_t count);
/* A move's from, copied, and what it makes of each of the had old numbers. Returns an
 * error code. */
int tabby_edit_take_move(tabby_edit *e, const uint32_t *from, uint32_t count, uint32_t had, uint32_t **out_from,
	uint32_t **out_moved);
void tabby_edit_bank_swap(tabby_edit *e);
void tabby_edit_bank_drop(tabby_edit *e);
void tabby_edit_samples_end(tabby_edit *e);
/* Whether a name ends inside its array, and whether it's an empty or blank one */
int tabby_edit_text_ok(const char *t);
uint8_t tabby_edit_blank(const char *name);

/* edit-instruments.c, the same for the instrument set */
int tabby_edit_set_build(tabby_edit *e);
void tabby_edit_set_swap(tabby_edit *e);
void tabby_edit_set_drop(tabby_edit *e);
void tabby_edit_instruments_end(tabby_edit *e);

/* edit-settings.c: build puts what's staged in now, swap in the sequence */
int tabby_edit_song_build(tabby_edit *e);
void tabby_edit_song_swap(tabby_edit *e);
void tabby_edit_song_end(tabby_edit *e);

#endif
