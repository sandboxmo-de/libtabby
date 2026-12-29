/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The preview pool (SPEC-edit 6). preview.c has what every rule set shares:
 * voices, lanes, ids, the clocks of the notes, and the references they hold.
 * it/it-preview.c and bass/bass-preview.c join that to each rule set's engine
 * through struct preview_rules. */

#ifndef TABBY_PREVIEW_INTERNAL_H_
#define TABBY_PREVIEW_INTERNAL_H_

#include "player/player-internal.h"
#include "song/song-internal.h"
#include "tabby/preview.h"

enum { PREVIEW_FREE = 0, PREVIEW_WAITING, PREVIEW_PLAYING };

/* One voice. The engine's voice of the same number plays it. */
struct preview_slot {
	uint8_t state;             /* PREVIEW_* */
	uint8_t released;          /* its key is up */
	uint8_t row_over;          /* the cell's own row has ended */
	uint8_t insmode;           /* its cell names instruments */
	int lane;                  /* the lane it's the latest note of; -1 once it's in the background */
	int rec;                   /* the record it plays from */
	uint32_t id;
	int note;                  /* as the cell has it */
	uint32_t wait;             /* frames until it starts */
	uint32_t left;             /* frames left in its tick */
	uint32_t flags;            /* the format flags it has with no song */
};

/* A sample a note plays, with the assets it's in. A record in use holds a
 * reference on both. */
struct preview_record {
	tabby_song_instruments *insset;
	tabby_song_bank *bank;
	uint32_t ins, smp;
	struct tabby_song_link on_bank, on_insset;
};

/* A note while note_on works on it */
struct preview_note {
	const struct tabby_note *n;
	tabby_song_instruments *insset;
	tabby_song_bank *bank;
	int insmode;               /* cell.instrument is an instrument */
	uint32_t ins, smp;         /* what it plays, ins 0 for a sample alone */
};

struct preview_rules {
	/* TABBY_PLAYER_OK or an error; destroy frees whatever create made */
	int (*create)(tabby_preview *v);
	void (*destroy)(tabby_preview *v);
	/* takes over v->opt; the voices are off when the rate or channels changed.
	 * Only a new rate can fail, with nothing changed. */
	int (*options)(tabby_preview *v, const struct tabby_preview_options *o);
	/* reads the followed player's values, and makes them the pool's own */
	void (*lend)(tabby_preview *v);
	void (*keep)(tabby_preview *v);
	/* the sample instrument n->ins plays for the note, or 0 */
	uint32_t (*mapped)(const tabby_preview *v, const struct preview_note *n);
	/* fills record r, and slot s with the note's cell, off and in front */
	void (*load)(tabby_preview *v, int s, int r, const struct preview_note *n);
	/* the first tick, after the new note action of slot old (-1: none), whose
	 * lane is -1 afterwards when it goes on */
	void (*start)(tabby_preview *v, int s, int old);
	void (*tick)(tabby_preview *v, int s);
	/* frames a tick lasts now */
	uint32_t (*tick_frames)(const tabby_preview *v);
	/* 1 while the voice has something to mix; off drops it at once */
	int (*sounds)(const tabby_preview *v, int s);
	void (*off)(tabby_preview *v, int s);
	/* 0 when the cell can still start a note that hasn't started; then the end
	 * is remembered */
	int (*end)(tabby_preview *v, int s, int how);
	/* the voice an old note moves into when none is free, or -1 */
	int (*steal)(tabby_preview *v, int old);
	/* a slot that waits, when frames past the last delivered one are mixed */
	void (*join)(tabby_preview *v, int s);
	/* an edit of samples: the voices that can't go on, while the bank is as it was, and
	 * then what the others and the records take over (SPEC-edit 7.2) */
	void (*leave)(tabby_preview *v, const struct tabby_song_change *change);
	void (*follow)(tabby_preview *v, const struct tabby_song_change *change);
	/* as struct tabby_song_user has it */
	void (*let_go)(tabby_preview *v, const struct tabby_let_go *g);
	size_t (*render)(tabby_preview *v, void *out, size_t frames, int format);
	void (*snapshot)(const tabby_preview *v, int s, struct tabby_player_voice *out);
};
extern const struct preview_rules tabby_preview_it, tabby_preview_bass;

struct tabby_preview {
	struct tabby_song_mem mem;
	struct tabby_preview_options opt;
	const struct preview_rules *rules;
	void *rule;                /* the rule set's part */
	int busy;                  /* there's something to render */
	int count;                 /* voices */
	struct preview_slot *slots;
	struct preview_record *recs;   /* count of them */
	struct tabby_song_user user;   /* for edits */
	uint32_t last_id;
	uint64_t frames;           /* rendered since create */
	const tabby_player *player;    /* the one it follows, or NULL */
	struct tabby_player_follower follower;
	int lent;                  /* it has a song's values, a followed one's or one that has gone */
	/* assets only the pool still has, for collect */
	tabby_song_bank *dead_banks;
	tabby_song_instruments *dead_sets;
#if TABBY_CHECK_BORROWED
	struct tabby_points_check check;
#endif
};

/* For the rule sets' render: starts and ticks everything that's due, and
 * returns how many frames until something is again, at most max. Then moves
 * every clock on by n frames. */
uint32_t tabby_preview_due(tabby_preview *v, uint32_t max);
void tabby_preview_advance(tabby_preview *v, uint32_t n);
/* A voice was copied into another by a retrigger: the note is in both */
void tabby_preview_moved(tabby_preview *v, int from, int to);
/* Starts a slot that waits, and its later ticks once left is 0 */
void tabby_preview_start(tabby_preview *v, int s);
void tabby_preview_tick(tabby_preview *v, int s);

#endif
