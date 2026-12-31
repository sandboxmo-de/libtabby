/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS behaviour preset's player: a sequencer and mixer that play a
 * song the way BASS 2.0's module player does. docs/bass-preset.md has the
 * formulas and what is and isn't covered.
 *
 * This file has the song, the rows and orders, rendering, seeking and edits;
 * the notes and the mixer are in bass-voice.c and bass-mix.c, on
 * struct bass_engine. */

#include "bass-engine.h"
#include "bass_tables.h"
#include "player/player-internal.h"

#define MAX_BG_VOICES 64

/* ------------------------------------------------------------------------ */

/* The records a rebind replaces: the instruments and sample infos derived
 * from the instrument set and bank, and the samples as the mixer reads them.
 * A generation holds a reference to its bank and instrument set. */
struct bass_records {
	tabby_song_bank *bank;
	tabby_song_instruments *ins;
	struct bass_instrument *instruments;
	struct bass_sample_info *samples;
	int ninstruments, nsamples;
	size_t instruments_bytes, samples_bytes;
	struct bass_smp *smp;   /* 1-based */
	int nsmp;
	size_t smp_bytes;
};

struct bass_player {
	struct bass_engine en;
	struct tabby_song_mem *mem;
	const tabby_song_sequence *seq;
	const tabby_song_bank *bank;
	struct bass_song *bs;
	struct bass_song song;
	int ruleset;

	/* the samples as the mixer reads them, 1-based */
	struct bass_smp *smp;
	int nsmp;
	size_t smp_bytes;
	/* the records voices may still read after a rebind (rec_old), and the
	 * current ones' bank and instrument set */
	struct bass_records rec_old;
	struct bass_edit *edit; /* what an open edit has derived, or NULL */
	int gain_nch;           /* the channel count the gain is for */
	/* after an edit, the effect flags and macros that count until the next row, and
	 * whether the gain is to be worked out again at the next tick */
	int held, new_level;
	uint32_t held_flags;
	uint8_t held_sfx[16], held_zxx[128][2];
	tabby_song_bank *rec_bank;
	tabby_song_instruments *rec_ins;

	/* gain */
	int amp;
	int gain_x;

	/* song state */
	int order, row, next_order, next_row;
	int jump_pending;
	int pattern;
	int in_pattern;         /* a row of pattern has started since the last reset */
	int tick, rep;          /* tick in the row, which an S6x can take below 0; repetition of the row (SEx) */
	int extra_ticks;
	int s60;                /* extra_ticks is an S60's, whose tick has the number after the row's last */
	int ended;
	int loops;              /* -1 for ever */
	int break_flag;
	int break_row;          /* XM: the row the next order starts at after an E6x loop */
	struct bass_loop loop;  /* an S3M's pattern loop on 2.0 */
	/* for a seek (bass_player_circles): whether a pattern loop's command has acted, how many
	 * rows the seek has asked about, and what one of them started with */
	int looped, asked;
	uint64_t asked_state;
	int end_after_row;      /* MOD/XM: an E6x ends the song after this row */
	/* transport (SPEC-edit 5): with a mode other than the song's, a queued
	 * order or the order lock, steered is set and the walk to the next row asks
	 * steer() first */
	int mode;               /* TABBY_MODE_* */
	int steered;
	int passes;             /* pattern mode: how many more times it repeats, -1 for ever */
	int queued;             /* the next order, or -1 */
	int locked;
	int entering;           /* play row: the row hasn't started */

	/* recorded notes (SPEC-edit 6.8), with a bit in live_set for each channel
	 * that has one, and one more than the highest channel that had any: BASS
	 * leaves out the channels its songs don't use */
	uint64_t live_set;
	int live_channels;
	struct bass_live live[64];
	uint32_t last_id;
	/* nothing has played since a reset to this position, so an edit can
	 * still change where it starts */
	int fresh, start_order, start_row;
	struct bass_row last_row;

	struct bass_chan ch[64];
	struct bass_chan bg[MAX_BG_VOICES];
	int chan_top;           /* the most channels a tick has run; the ones past it have nothing to do */

	/* mixer */
	int tick_left;
	int reserved;           /* the accumulator has room for every rate the player can get */
	int span_left;          /* mono: what's left of the current BASS read (see render_mono) */

	/* the rows' start frames, for the reported position */
	uint64_t delivered;
	uint64_t seek_base;     /* delivered at the last seek */
	struct { uint64_t frame; int order, row, pattern; uint32_t restarts; } hist[4];
	int nhist;
	int peak;               /* the most voices at a tick since a seek or stop */

	/* what the last tick did, for events and the play-through seek */
	int row_started, wrapped;
	uint32_t restarts;      /* struct tabby_player_position's, as of the last row started */

	/* mute and solo as requested; a render call takes them over */
	uint64_t mute_req, solo_req;

	/* events */
	tabby_event_ring *events;
	int row_events;
};

/* ------------------------------------------------------------------------ */
/* voices */

/* the voices that can sound, the pattern channels' first */
static inline int voice_count(const struct bass_player *bp)
{
	return bp->chan_top + bp->en.bg_top;
}

static inline struct bass_chan *voice_at(struct bass_player *bp, int i)
{
	return i < bp->chan_top ? &bp->ch[i] : &bp->bg[i - bp->chan_top];
}

/* Each sample is read where the bank holds it. The bank's BASS edge record
 * supplies the points the fork wrote into the data: the point at the loop
 * end, the one after the sample, and the faded tail (bass_smp_window). */
static void free_samples(struct bass_player *bp, struct bass_smp *smp, int nsmp, size_t bytes)
{
	int i;

	if (!smp)
		return;
	for (i = 1; i <= nsmp; i++)
		if (smp[i].win)
			tabby_song_mem_free(bp->mem, smp[i].win, smp[i].win_bytes);
	tabby_song_mem_free(bp->mem, smp, bytes);
}

static int prepare_samples(struct bass_player *bp, const tabby_song_bank *bank, struct bass_records *r)
{
	int i;

	r->nsmp = (int)tabby_song_bank_count(bank);
	r->smp_bytes = ((size_t)r->nsmp + 1) * sizeof(*r->smp);
	r->smp = tabby_song_mem_zalloc(bp->mem, r->smp_bytes);
	if (!r->smp)
		return -1;
	for (i = 1; i <= r->nsmp; i++) {
		const struct tabby_song_sample *ss = tabby_song_bank_sample(bank, (uint32_t)i);
		const struct tabby_edge_bass *edge = tabby_song_edge_bass(bank, (uint32_t)i);
		struct bass_smp *s = &r->smp[i];

		if (!edge || !bass_smp_setup(s, ss, bp->en.b, bp->en.flags, edge->ov, edge->count))
			continue;
		s->win = tabby_song_mem_alloc(bp->mem, s->win_bytes);
		if (!s->win) {
			free_samples(bp, r->smp, r->nsmp, r->smp_bytes);
			r->smp = NULL;
			return -1;
		}
		bass_smp_window(s, bp->en.b, edge->ov, edge->count);
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* gain */

static void compute_gain(struct bass_player *bp)
{
	bass_gain_law(bp->en.b, bp->bs->flags, bp->amp, bp->bs->level, bp->gain_nch, &bp->gain_x, &bp->en.shift,
		&bp->en.multiplier);
}

/* Works the gain out from the song as it is now. An edit that changes the
 * channel count leaves a playing song's level alone until this runs. */
static void take_gain(struct bass_player *bp)
{
	bp->gain_nch = bp->bs->nch;
	compute_gain(bp);
}

void bass_player_gain(const struct bass_player *bp, int *x, int *shift, int *multiplier)
{
	if (x) *x = bp->gain_x;
	if (shift) *shift = bp->en.shift;
	if (multiplier) *multiplier = bp->en.multiplier;
}

/* ------------------------------------------------------------------------ */
/* rows and orders */

/* Whether an order names a pattern to play. -1 is no order. */
static int order_playable(const struct bass_player *bp, int o)
{
	int p;

	if (o < 0)
		return 0;
	p = bp->bs->orders[o];
	if (p >= 254 && bp->bs->model.it_orders)
		return 0; /* a marker, whatever the format */
	return p < bp->bs->npatterns && bp->bs->rows[p] != 0;
}

/* the next playable order from o, or -1 at the end of the song */
static int find_order(const struct bass_player *bp, int o)
{
	const int end_mark = is_it(&bp->en) || is_s3m(&bp->en) || bp->bs->model.it_orders || bp->bs->model.end_marker;
	for (; o < bp->bs->norders; o++) {
		const int p = bp->bs->orders[o];
		if (p == 255 && end_mark)
			return -1;
		if (order_playable(bp, o))
			return o;
	}
	return -1;
}

/* Whether an order is a 255 that an XM on 1.8 plays when the song starts again there */
static int plays_marker(const struct tabby_bass_song *m, int o)
{
	return m->source == TABBY_SONG_FORMAT_XM && m->end_marker && !m->it_orders && m->orders[o] == 255;
}

/* The pattern an order plays, which for such a 255 is the empty one past the last */
static int order_pattern(const struct tabby_bass_song *m, int o)
{
	return plays_marker(m, o) ? (int)m->pattern_count - 1 : m->orders[o];
}

/* The order a song goes on at after its end, or -1 */
static int restart_order(const struct bass_player *bp)
{
	int o = bp->bs->restart;

	if (o < bp->bs->norders && plays_marker(&bp->bs->model, o))
		return o;
	o = find_order(bp, o);
	return o < 0 ? find_order(bp, 0) : o;
}

/* Whether going on at restart_order() starts the whole song over: not with a restart
 * position inside the song */
static int restarts_whole(const struct bass_player *bp)
{
	const int o = bp->bs->restart;

	return !o || (find_order(bp, o) < 0 && restart_order(bp) != o);
}

/* Whether a song with nothing to play from its start still looks for an order at the
 * first tick, which ends it or goes on at the restart order: an MTM, and one with a 255
 * first that ends it */
static int looks_for_order(const struct bass_player *bp)
{
	const struct tabby_bass_song *m = &bp->bs->model;

	return is_mtm(&bp->en) || (m->end_marker && m->order_count && m->orders[0] == 255);
}

static void set_tempo_slide(struct bass_player *bp, int p)
{
	int t = bp->en.tempo & 255;
	if ((p >> 4) == 0) {
		t -= p & 15;
		if (t < 32)
			t = 32;
	} else if ((p >> 4) == 1) {
		t += p & 15;
		if (t > 255)
			t = (bp->en.b & BASS_B_TEMPO_511) ? 511 : 255;
	} else {
		return;
	}
	bp->en.tempo = t;
}

/* The pattern loop that a command in a channel works on: its own, or in an S3M on 2.0
 * the song's only one */
static struct bass_loop *loop_of(struct bass_player *bp, struct bass_chan *ch)
{
	return is_s3m(&bp->en) && !(bp->en.b & BASS_B_EFFECTS_1X) ? &bp->loop : &ch->loop;
}

/* A pattern loop's command starts another pass. */
static void loop_jump(struct bass_player *bp, const struct bass_loop *l)
{
	bp->next_order = bp->order;
	bp->next_row = l->row;
	bp->jump_pending = 4;
}

/* An SBx or E6x with x above 0. Returns 0 where the loop is over. */
static int count_loop(struct bass_loop *l, int passes)
{
	if (l->count)
		return --l->count;
	l->count = passes;
	return 1;
}

/* An S3M's loops start at row 0 again when an order starts, though their counts go on. */
static void reset_loop_starts(struct bass_player *bp)
{
	int c;

	bp->loop.row = 0;
	for (c = 0; c < 64; c++)
		bp->ch[c].loop.row = 0;
}

/* An E6x in an XM, MOD or MTM. Its jump is lost beside a Bxx or Dxx, on either side,
 * but it counts all the same. */
static void ft_loop(struct bass_player *bp, struct bass_chan *ch, int passes)
{
	struct bass_loop *l = &ch->loop;
	const int left = bp->jump_pending & (1 | 2); /* there's a Bxx or Dxx to its left */
	int ends;

	bp->looped = 1;
	if (!passes) {
		l->row = bp->row;
		ch->e6x_order = -1;
		return;
	}
	/* A new count when the channel's last counting E6x sits on another row of this
	 * order: two loops share a start and never finish, which BASS takes as the end
	 * of the song. 1.8 takes any E61 that starts a count for it when the channel
	 * has had one in this order. */
	ends = !l->count && ch->e6x_order == bp->order
	    && (bp->ruleset == TABBY_SONG_RULES_BASS18 ? passes == 1 : ch->e6x_row != bp->row);
	ch->e6x_order = bp->order;
	ch->e6x_row = bp->row;
	if (!count_loop(l, passes))
		return;
	if (left) {
		if (is_xm(&bp->en))
			bp->next_row = l->row;
		return;
	}
	loop_jump(bp, l);
	/* the last one in the row that jumps decides */
	bp->end_after_row = ends;
	/* in XM and MTM the next order then starts at the loop's row too */
	if (!is_mod(&bp->en))
		bp->break_row = l->row;
}

/* A Bxx or Dxx takes the place of a pattern loop's jump to its left. */
static void drop_loop_jump(struct bass_player *bp)
{
	bp->jump_pending &= ~4;
	bp->end_after_row = 0;
}

static int is_live(const struct bass_player *bp, int c)
{
	return (bp->live_set >> c) & 1;
}

/* speed, tempo, global volume, jumps, pattern loop and delay: everything
 * that acts on the song, before the channels */
static void row_globals(struct bass_player *bp, int tick_)
{
	const int it = is_it(&bp->en), xm = is_xm(&bp->en);
	/* a row played alone goes nowhere and doesn't repeat */
	const int alone = bp->mode == TABBY_MODE_ROW;
	const int s3m = is_s3m(&bp->en);
	int c, i;

	for (c = 0; c < bp->bs->channels && c < 64; c++) {
		const struct bass_cell *cell = &bp->ch[c].cell;
		struct bass_chan *ch = &bp->ch[c];
		/* A cell with a note delay skips its row-level commands (speed,
		 * set tempo, jumps, breaks, pattern loop and delay); its global
		 * volume and tempo slides run from the delay tick on. */
		const int delayed = ch->delayed;
		int tick = tick_;
		if (is_live(bp, c))
			continue;
		if (delayed) {
			if (bp->rep || tick_ < ch->delay)
				continue;
			tick = tick_ - ch->delay;
		}
		for (i = 0; i < cell->ncmd; i++) {
			const int cmd = cell->cmd[i][0];
			int p = cell->cmd[i][1];
			if (delayed && cmd != BC_TEMPO)
				continue;
			switch (cmd) {
			case BC_SPEED:
				if (!tick && p)
					bp->en.speed = p;
				break;
			case BC_XMSPEED:
				/* in an IT or S3M it acts once in the row, as Txx does */
				if (tick || (bp->rep && (s3m || it)))
					break;
				if (p < 0x20 || (bp->bs->flags & BASS_FMT_VBLANK)) {
					if (p || !is_mod(&bp->en))
						bp->en.speed = p;
				} else {
					bp->en.tempo = p;
					/* in an MO3 made from an S3M or IT, for T00 */
					if (s3m || it)
						ch->mem_t = p;
				}
				break;
			case BC_TEMPO:
				/* T00 repeats the last one on every tick */
				if (!p)
					p = ch->mem_t;
				else if (!tick)
					ch->mem_t = p;
				if (p >= 0x21) {
					if (!tick && !delayed && !bp->rep)
						bp->en.tempo = p;
				} else if (tick) {
					if (p == 0x20 && !(bp->en.b & BASS_B_T20_IGNORED)) {
						bp->en.tempo = 32;
					} else {
						set_tempo_slide(bp, p);
					}
				} else if (p == 0x20 && !(bp->en.b & BASS_B_T20_IGNORED) && !delayed && !bp->rep) {
					bp->en.tempo = 32;
				}
				break;
			case BC_JUMP:
				/* 1.x ignores a Bxx on the last order unless the song loops */
				if ((bp->en.b & BASS_B_BXX_LAST) && !bp->loops && bp->order >= bp->bs->norders - 1
				    && bp->mode == TABBY_MODE_SONG && !bp->locked)
					break;
				if (!tick && !bp->rep && !alone) {
					drop_loop_jump(bp);
					bp->next_order = p;
					if (!bp->jump_pending || xm)
						bp->next_row = 0;
					/* it takes away the row that an E6x left for the next order */
					bp->break_row = 0;
					bp->jump_pending |= 1;
				}
				break;
			case BC_BREAK:
				/* an IT's does nothing to the right of a loop that jumps */
				if (!tick && !bp->rep && !alone && !(it && (bp->jump_pending & 4))) {
					if (!it)
						p = (p >> 4) * 10 + (p & 15);
					if (!it)
						drop_loop_jump(bp);
					if (!(bp->jump_pending & 1))
						bp->next_order = bp->order + 1;
					bp->next_row = p;
					bp->jump_pending |= 2;
				}
				break;
			case BC_SPECIAL:
				if (!p)
					p = ch->mem_s;
				if (tick || bp->rep)
					break;
				if ((p >> 4) == 6 || (p >> 4) == 0xE) {
					/* a row has one delay, the last one in it, and S60
					 * is a tick */
					const int extra = (p >> 4) == 6;

					bp->extra_ticks = extra ? MAX(p & 15, 1) : 0;
					bp->s60 = extra && !(p & 15);
					bp->en.reps = extra || alone ? 0 : p & 15;
				} else if ((p >> 4) == 0xB && !alone) {
					struct bass_loop *l = loop_of(bp, ch);

					bp->looped = 1;
					if (!(p & 15))
						l->row = bp->row;
					else if (count_loop(l, p & 15))
						loop_jump(bp, l);
					else
						l->row = bp->row + 1;
				}
				break;
			case BC_XMEXTRA:
				if (tick || bp->rep || alone)
					break;
				if ((p >> 4) == 0xE) {
					/* the last one in the row counts */
					bp->en.reps = p & 15;
				} else if ((p >> 4) == 6) {
					ft_loop(bp, ch, p & 15);
				}
				break;
			}
		}
	}
	/* a jump out of a row that EEx or SEx repeats, or S6x holds, lands one row further */
	if (!tick_ && !bp->rep && (bp->en.reps || bp->extra_ticks) && bp->jump_pending)
		bp->next_row++;
}

static void record_row(struct bass_player *bp)
{
	int i;
	if (bp->nhist == 4) {
		for (i = 0; i < 3; i++)
			bp->hist[i] = bp->hist[i + 1];
		bp->nhist = 3;
	}
	bp->hist[bp->nhist].frame = bp->delivered;
	bp->hist[bp->nhist].order = bp->mode == TABBY_MODE_SONG ? bp->order : -1;
	bp->hist[bp->nhist].row = bp->row;
	bp->hist[bp->nhist].pattern = bp->pattern;
	bp->hist[bp->nhist].restarts = bp->restarts;
	bp->nhist++;
	bp->row_started = 1;
}

/* Whether a pending jump to (o, r) goes back, for STOPBACK. 2.x counts a
 * Bxx or Cxx to a lower order, or to an earlier row of the same one. 1.x
 * compares orders alone, and doesn't tell a seek from a pattern jump. Pattern
 * loops and the wrap at the end never count. */
static int back_jump(const struct bass_player *bp, int o, int r)
{
	if (bp->jump_pending & 16)
		return 0;       /* an order the host queued */
	if (bp->ruleset == TABBY_SONG_RULES_BASS18)
		return (bp->jump_pending & (1 | 2 | 8)) && o < bp->order;
	return (bp->jump_pending & (1 | 2)) && (o < bp->order || (o == bp->order && r < bp->row));
}

/* Whether the next row, in order o, belongs to the pattern that's playing:
 * the row below, or a pattern loop's start. An edit can have given the order
 * another pattern, which then waits until the order is played again. */
static int stays_in_pattern(const struct bass_player *bp, int o)
{
	return bp->in_pattern && o == bp->order && !(bp->jump_pending & ~4);
}

static void update_steered(struct bass_player *bp)
{
	bp->steered = bp->mode != TABBY_MODE_SONG || bp->queued >= 0 || bp->locked;
}

/* The rows a pattern plays. One the song doesn't have, or that BASS counts as
 * empty and drops, only plays in pattern mode or as a row alone. */
static int pattern_rows(const struct bass_player *bp, int p)
{
	int32_t rows;

	if (p >= 0 && p < bp->bs->npatterns && bp->bs->rows[p])
		return bp->bs->rows[p];
	rows = p < 0 ? -1 : tabby_song_pattern_rows(bp->seq, (uint32_t)p);
	return rows > 0 ? (int)rows : 64;
}

/* Whether the row that comes next is one the playing pattern leads to by
 * itself: the row below, or a pattern loop's start */
static int stays(const struct bass_player *bp)
{
	if (bp->jump_pending)
		return !(bp->jump_pending & ~4);
	return bp->row + 1 < pattern_rows(bp, bp->pattern);
}

/* The row a pattern that starts again starts at: a break's, or the row XM's
 * E6x leaves for the next order */
static int first_row(const struct bass_player *bp)
{
	const int r = (bp->jump_pending & 2) ? bp->next_row : bp->break_row;

	return r < pattern_rows(bp, bp->pattern) ? r : 0;
}

/* What pattern mode, a queued order and the order lock make of the step to the
 * next row (SPEC-player-bass 6.9): the row to play, or one of these */
enum { STEER_ENDS = -1, STEER_ON = -2 };
static int steer(struct bass_player *bp)
{
	/* a seek in the song picks its order itself */
	if (bp->mode == TABBY_MODE_SONG && (stays(bp) || (bp->jump_pending & 8))) {
		if (bp->locked)
			bp->end_after_row = 0;
		return STEER_ON;
	}
	if (bp->jump_pending & 8)
		return first_row(bp);
	if (stays(bp))
		return bp->jump_pending ? bp->next_row : bp->row + 1;
	if (bp->mode == TABBY_MODE_SONG && bp->queued >= 0 && (bp->jump_pending & 1) && !bp->locked)
		bp->queued = -1;        /* the Bxx came first */
	if (bp->queued >= 0) {
		if (!(bp->jump_pending & 2))
			bp->next_row = bp->break_row;
		bp->break_row = 0;
		bp->next_order = bp->queued;
		bp->jump_pending = (bp->jump_pending & 2) | 16;
		bp->queued = -1;
		bp->end_after_row = 0;
		bp->mode = TABBY_MODE_SONG;
		update_steered(bp);
		return STEER_ON;
	}
	if (bp->mode == TABBY_MODE_PATTERN) {
		if (!bp->passes)
			return STEER_ENDS;
		if (bp->passes > 0)
			bp->passes--;
		bp->wrapped = 1;
		bp->restarts++;
	} else if (bp->locked) {
		if (order_playable(bp, bp->order))
			bp->pattern = bp->bs->orders[bp->order];
	} else {
		return STEER_ON;
	}
	return first_row(bp);
}

/* moves to the next row; returns 0 at the end of the song, and in an MTM
 * that has nothing to play and loops for ever */
static int next_row(struct bass_player *bp)
{
	int o, r, at_break_row = 0, same;

	if (bp->steered) {
		r = steer(bp);
		if (r == STEER_ENDS) {
			bp->ended = 1;
			return 0;
		}
		if (r != STEER_ON) {
			if (!stays(bp)) {
				bp->break_row = 0;
				if (is_s3m(&bp->en))
					reset_loop_starts(bp);
			}
			bp->row = r;
			bp->jump_pending = 0;
			bp->end_after_row = 0;
			bp->in_pattern = 1;
			return 1;
		}
	}
	if (bp->end_after_row && !bp->loops) {
		bp->ended = 1;
		return 0;
	}
	bp->end_after_row = 0;
	if (bp->jump_pending) {
		o = bp->next_order;
		r = bp->next_row;
	} else {
		o = bp->order;
		r = bp->row + 1;
		if (bp->pattern < 0 || r >= bp->bs->rows[bp->pattern]) {
			o++;
			r = 0;
		}
	}
	same = stays_in_pattern(bp, o);
	if ((bp->en.b & BASS_B_STOPBACK) && back_jump(bp, o, r)) {
		/* without loops left the row holding the jump was the last one;
		 * otherwise the jump is taken, using up a loop */
		if (!bp->loops) {
			bp->ended = 1;
			return 0;
		}
		if (bp->loops > 0)
			bp->loops--;
		bp->wrapped = 1;
	}
	if (o != bp->order && bp->pattern >= 0 && bp->break_row && !(bp->jump_pending & 2)) {
		r = bp->break_row;
		at_break_row = 1;
	}
	if (o != bp->order)
		bp->break_row = 0;
	bp->jump_pending = 0;
	if (o != bp->order || bp->pattern < 0) {
		int f = find_order(bp, o);
		if (f < 0) {
			/* only a seek comes here with the order locked, which keeps the song from ending */
			if (!bp->loops && !bp->locked) {
				bp->ended = 1;
				return 0;
			}
			if (bp->loops > 0 && !bp->locked)
				bp->loops--;
			f = restart_order(bp);
			if (f < 0) {
				bp->ended = !is_mtm(&bp->en) || bp->loops >= 0;
				return 0;
			}
			bp->wrapped = 1;
			bp->restarts += (uint32_t)restarts_whole(bp);
			if (!at_break_row)
				r = (o == bp->next_order) ? r : 0;
		}
		o = f;
	}
	bp->order = o;
	if (!same)
		bp->pattern = order_pattern(&bp->bs->model, o);
	if (!same && is_s3m(&bp->en))
		reset_loop_starts(bp);
	bp->in_pattern = 1;
	if (r >= bp->bs->rows[bp->pattern])
		r = 0;
	bp->row = r;
	return 1;
}

/* Whether an F00 ends the song or starts it again: in XM and MTM. In a MOD it does
 * nothing, and with vblank timing it's a speed. */
static int f00_stops(const struct bass_player *bp)
{
	return (is_xm(&bp->en) || is_mtm(&bp->en)) && !(bp->bs->flags & BASS_FMT_VBLANK);
}

/* Whether a row's speed is an F00. The last speed in the row counts. */
static int row_stops(struct bass_player *bp, int p, int r)
{
	int c, i, stops = 0;

	for (c = 0; c < bp->bs->channels; c++) {
		struct bass_cell cell;
		bass_song_cell(bp->bs, &bp->last_row, p, r, c, &cell);
		for (i = 0; i < cell.ncmd; i++)
			if (cell.cmd[i][0] == BC_XMSPEED && cell.cmd[i][1] < 0x20)
				stops = !cell.cmd[i][1];
	}
	return stops;
}

/* The pattern and row that play after this row, or 0 at the end of the song. BASS
 * reads them as the last tick of the current row starts, so what a row does to the
 * whole song can act a tick early. */
static int row_ahead(struct bass_player *bp, int *pattern, int *row)
{
	/* a seek that hasn't come to its row yet goes before the lock and the queue, as in steer() */
	const int seek = bp->jump_pending & 8, steered = bp->steered && !(seek && bp->mode == TABBY_MODE_SONG);
	int o = bp->order, r = bp->row + 1, p;

	*pattern = bp->pattern;
	if (steered && stays(bp)) {
		*row = bp->jump_pending ? bp->next_row : r;
		return 1;
	}
	if (steered && (seek || bp->queued < 0)) {
		if (bp->mode == TABBY_MODE_SONG && order_playable(bp, o))
			*pattern = bp->bs->orders[o];
		*row = first_row(bp);
		return 1;
	}
	if (steered) {
		o = bp->queued;
		r = (bp->jump_pending & 2) ? bp->next_row : bp->break_row;
	} else if (bp->jump_pending) {
		o = bp->next_order;
		r = bp->next_row;
	} else if (bp->pattern < 0 || r >= bp->bs->rows[bp->pattern]) {
		o++;
		r = 0;
	}
	if (stays_in_pattern(bp, o)) {
		p = bp->pattern;
	} else {
		o = find_order(bp, o);
		if (o < 0)
			return 0;
		p = bp->bs->orders[o];
	}
	*pattern = p;
	*row = r < bp->bs->rows[p] ? r : 0;
	return 1;
}

/* The same where the song goes on from its restart position after the end */
static int row_ahead_or_first(struct bass_player *bp, int *pattern, int *row)
{
	int o;

	if (row_ahead(bp, pattern, row))
		return 1;
	o = restart_order(bp);
	if (o < 0)
		return 0;
	*pattern = order_pattern(&bp->bs->model, o);
	*row = bp->jump_pending && bp->next_row < bp->bs->rows[*pattern] ? bp->next_row : 0;
	return 1;
}

/* An E0x in a MOD on 1.8 switches a low-pass filter on (x even) or off for the whole
 * song. It acts on the last tick before its row, and the last one in the row counts. */
static void switch_lowpass(struct bass_player *bp)
{
	int c, i, p, r;

	if (!row_ahead_or_first(bp, &p, &r))
		return;
	for (c = 0; c < bp->bs->channels; c++) {
		struct bass_cell cell;

		bass_song_cell(bp->bs, &bp->last_row, p, r, c, &cell);
		for (i = 0; i < cell.ncmd; i++) {
			if (cell.cmd[i][0] != BC_XMEXTRA || cell.cmd[i][1] >> 4)
				continue;
			bp->en.lowpass = !(cell.cmd[i][1] & 1);
			bp->en.lowpass_y[0] = bp->en.lowpass_y[1] = 0;
		}
	}
}

/* The song's flags that an edit changes from the next row on */
#define ROW_FLAGS ((uint32_t)BASS_FMT_GXXSHARES | BASS_FMT_ITNEW | BASS_FMT_EXTFILTER)

/* Gives the engine the song's values and records as they are now */
static void take_song(struct bass_player *bp)
{
	struct bass_engine *en = &bp->en;
	const struct bass_song *bs = bp->bs;

	en->flags = bs->flags;
	en->separation = bs->separation;
	en->sfx_macro = bs->sfx_macro;
	en->zxx_macro = (const uint8_t (*)[2])bs->zxx_macro;
	if (bp->held) {
		en->flags = (bs->flags & ~ROW_FLAGS) | (bp->held_flags & ROW_FLAGS);
		en->sfx_macro = bp->held_sfx;
		en->zxx_macro = (const uint8_t (*)[2])bp->held_zxx;
	}
	en->instruments = bs->instruments;
	en->ninstruments = bs->ninstruments;
	en->samples = bs->samples;
	en->nsamples = bs->nsamples;
	en->smp = bp->smp;
	en->nsmp = bp->nsmp;
}

static void take_row_settings(struct bass_player *bp)
{
	bp->held = 0;
	take_song(bp);
}

static int empty_cell(const struct bass_cell *c)
{
	return !c->note && !c->instr && !c->ncmd;
}

/* Reads the row's cells into the channels; no pattern leaves them empty. A
 * recorded note's cell stays over an empty one, and one that starts now over any. */
static void load_cells(struct bass_player *bp, int channels, int pattern)
{
	int c;

	for (c = 0; c < channels; c++) {
		struct bass_chan *ch = &bp->ch[c];
		struct bass_cell cell;

		bass_song_cell(bp->bs, &bp->last_row, pattern, bp->row, c, &cell);
		if (is_live(bp, c)) {
			if (bp->live[c].state == BASS_LIVE_WAITING || empty_cell(&cell))
				continue;
			bass_live_let_go(&bp->en, ch, &bp->live[c]);
			bp->live_set &= ~((uint64_t)1 << c);
		}
		bass_set_cell(ch, &cell);
	}
}

/* The tick's start for the channels with a recorded note */
static void live_tick(struct bass_player *bp)
{
	int c;

	for (c = 0; c < 64; c++) {
		struct bass_live *lv = &bp->live[c];

		if (!is_live(bp, c))
			continue;
		if (lv->state == BASS_LIVE_WAITING)
			bass_live_begin(&bp->ch[c], lv);
		else
			bass_live_step(&bp->en, &bp->ch[c], lv);
		if (lv->state == BASS_LIVE_NONE)
			bp->live_set &= ~((uint64_t)1 << c);
	}
}

static void start_pattern(struct bass_player *bp, int row);
static void nowhere(struct bass_player *bp);

static int tick_frames(const struct bass_player *bp, int tempo)
{
	return tempo ? (int)(bp->en.rate * 125 / (tempo * 50)) : 0;
}

/* A tick of an MTM with no row to play */
static void silent_tick(struct bass_player *bp)
{
	int c;

	for (c = 0; c < voice_count(bp); c++)
		voice_at(bp, c)->v.on = 0;
	bp->tick = bp->en.speed;
	bp->tick_left = MAX(tick_frames(bp, bp->en.tempo), 1);
}

/* XM's F00 with a repeat left: the song, or the pattern that loops, starts
 * again from a full reset, and this tick goes silent. Without one the looped
 * pattern ends. */
static void speed_zero(struct bass_player *bp)
{
	/* the F00 can be on the row that a seek goes to, a tick before it */
	const int order = bp->jump_pending & 8 ? bp->next_order : bp->order;
	const int tempo = bp->en.tempo, loops = bp->loops, passes = bp->passes, queued = bp->queued;
	const uint64_t delivered = bp->delivered, base = bp->seek_base;

	if (bp->mode == TABBY_MODE_PATTERN) {
		if (!passes) {
			bp->ended = 1;
			return;
		}
		start_pattern(bp, 0);
		bp->passes = passes > 0 ? passes - 1 : passes;
		bp->wrapped = 1;
		bp->restarts++;
	} else if (queued >= 0 || bp->locked) {
		bass_player_play(bp, queued >= 0 ? queued : order, 0);
	} else {
		if (bass_player_play(bp, 0, 0) < 0 && looks_for_order(bp))
			nowhere(bp);
		bp->loops = (loops > 0) ? loops - 1 : loops;
		bp->wrapped = 1;
		bp->restarts++;
	}
	bp->delivered = delivered;
	bp->seek_base = base;
	bp->tick_left = tick_frames(bp, tempo);
}

/* XM: the channels whose Gxx or Hxy acts on this tick, a bit for each. A Gxx does on tick 0
 * of the row's first play, and a Hxy on the others and all of a repeat's. */
static uint64_t global_volume_acts(const struct bass_player *bp)
{
	uint64_t acts = 0;
	int c, i;

	for (c = 0; c < bp->bs->channels && c < 64; c++) {
		const struct bass_chan *ch = &bp->ch[c];

		if (is_live(bp, c) || ch->delayed)
			continue;
		for (i = 0; i < ch->cell.ncmd; i++) {
			const int cmd = ch->cell.cmd[i][0];

			if ((cmd == BC_GLOBALVOL && !bp->tick && !bp->rep) || (cmd == BC_XMGLOBALSLIDE && (bp->tick || bp->rep)))
				acts |= (uint64_t)1 << c;
		}
	}
	return acts;
}

/* IT and S3M: a Vxx or Wxy has the volume of every channel worked out again in its channel's
 * turn. That ends a tremolo's held one and opens a closed tremor. A tremolo or tremor that
 * acts on this tick keeps its volume, and to the right of that channel so does one of the
 * tick before. 1.x keeps it past the end of an MO3's track too (see end_tick_offsets). */
static void volumes_worked_out(struct bass_player *bp)
{
	const int x1 = (bp->en.b & BASS_B_EFFECTS_1X) != 0;
	int c;

	for (c = 0; c < 64; c++) {
		struct bass_chan *ch = &bp->ch[c];

		if (x1 && ch->cell.past_track)
			continue;
		if (ch->trem_tick != bp->en.ticks && (c <= bp->en.volumes_until || ch->trem_tick + 1 != bp->en.ticks))
			ch->trem_ofs = ch->trem_set = 0;
	}
}

static void run_tick(struct bass_player *bp)
{
	int c, p, r, on = 0;
	const int nchan = MAX(MIN(bp->bs->channels, 64), bp->live_channels), fresh = bp->fresh;

	bp->fresh = 0;
	if (bp->new_level) {
		bp->new_level = 0;
		compute_gain(bp);
	}
	bp->chan_top = MAX(bp->chan_top, nchan);
	for (c = 0; c < bp->chan_top; c++)
		bass_tick_begin(&bp->ch[c]);
	for (c = 0; c < bp->en.bg_top; c++)
		bass_tick_begin(&bp->bg[c]);

	/* the next tick, or the next row */
	bp->tick++;
	if (f00_stops(bp) && (bp->loops || bp->mode == TABBY_MODE_PATTERN)
	    && bp->mode <= TABBY_MODE_PATTERN
	    && bp->tick == bp->en.speed + bp->extra_ticks - 1 && bp->rep >= bp->en.reps && row_ahead(bp, &p, &r)
	    && row_stops(bp, p, r)) {
		speed_zero(bp);
		return;
	}
	if (bp->extra_ticks && bp->tick >= bp->en.speed) {
		/* S6x: the count goes back by x, below 0 when that's more than the
		 * speed, and runs up again as in a repeat of the row. It runs on for S60. */
		on = bp->s60;
		if (!on)
			bp->tick -= bp->extra_ticks;
		bp->extra_ticks = 0;
		bp->rep = 1;
	}
	if (bp->tick >= bp->en.speed && !on) {
		bp->tick = 0;
		if (bp->rep < bp->en.reps) {
			bp->rep++;
		} else {
			bp->rep = 0;
			bp->en.reps = 0;
			bp->extra_ticks = 0;
			if (bp->held)
				take_row_settings(bp);
			if (bp->mode <= TABBY_MODE_PATTERN) {
				const uint32_t restarts = bp->restarts;

				if (!next_row(bp)) {
					if (!bp->ended)
						silent_tick(bp);
					return;
				}
				/* a row with an F00 never plays. This is the first row
				 * of the song, or one with no repeat left. The song ends
				 * with the row before, or after a silent tick when there's
				 * none. */
				if (f00_stops(bp) && row_stops(bp, bp->pattern, bp->row)) {
					/* the pass that begins on this row isn't one: speed_zero() counts its own */
					if (!bp->locked || bp->mode == TABBY_MODE_PATTERN)
						bp->restarts = restarts;
					if (bp->loops || bp->locked || bp->mode == TABBY_MODE_PATTERN) {
						speed_zero(bp);
					} else if (fresh) {
						silent_tick(bp);
						bp->end_after_row = 1;
					} else {
						bp->ended = 1;
					}
					return;
				}
			} else if (!bp->entering) {
				bp->mode = TABBY_MODE_IDLE;
			}
			bp->entering = 0;
			if (bp->mode != TABBY_MODE_IDLE)
				record_row(bp);
			load_cells(bp, nchan, bp->mode == TABBY_MODE_IDLE ? -1 : bp->pattern);
		}
	}

	if (bp->live_set)
		live_tick(bp);
	row_globals(bp, bp->tick);
	if (bp->ruleset == TABBY_SONG_RULES_BASS18 && is_mod(&bp->en) && bp->mode <= TABBY_MODE_PATTERN
	    && bp->tick == bp->en.speed + bp->extra_ticks - 1 && bp->rep >= bp->en.reps)
		switch_lowpass(bp);
	bp->en.gvol_acts = is_xm(&bp->en) ? global_volume_acts(bp) : 0;
	bp->en.volumes_until = -1;
	bp->en.ticks++;
	for (c = 0; c < nchan; c++) {
		/* the channels to the left take the global volume from just before it changes */
		if (bp->en.gvol_acts >> c & 1)
			for (r = 0; r < c; r++)
				bp->ch[r].gvol = bp->en.gvol;
		if (is_live(bp, c))
			bass_live_run(&bp->en, &bp->ch[c], &bp->live[c]);
		else
			bass_channel_tick(&bp->en, &bp->ch[c], bp->tick, bp->rep == 0);
	}
	if (bp->en.volumes_until >= 0)
		volumes_worked_out(bp);
	for (c = 0; c < bp->chan_top; c++)
		bass_period_limits(&bp->en, &bp->ch[c]);
	bp->en.sounding = 0;
	for (c = 0; c < bp->chan_top; c++)
		bass_voice_tick(&bp->en, &bp->ch[c]);
	for (c = 0; c < bp->en.bg_top; c++)
		bass_voice_tick(&bp->en, &bp->bg[c]);
	bp->peak = MAX(bp->peak, bp->en.sounding);
	while (bp->en.bg_top && !bp->bg[bp->en.bg_top - 1].v.on)
		bp->en.bg_top--;

	/* a tempo of 0 gives a quotient of 0, as the reference build's integer
	 * division does on arm64 */
	bp->tick_left = tick_frames(bp, bp->en.tempo);
	if (bp->tick_left < 1)
		bp->tick_left = 1;
}

/* ------------------------------------------------------------------------ */
/* the mix */

static int acc_values(unsigned rate)
{
	return (int)(rate >> 6) * 4 + 4;
}

static int acc_make(const struct bass_player *bp, int values, int32_t **acc, int32_t **drop)
{
	const size_t bytes = (size_t)values * sizeof(int32_t);

	*acc = tabby_song_mem_zalloc(bp->mem, bytes);
	if (!*acc)
		return -1;
	*drop = tabby_song_mem_zalloc(bp->mem, bytes);
	if (!*drop) {
		tabby_song_mem_free(bp->mem, *acc, bytes);
		return -1;
	}
	return 0;
}

static void acc_free(struct bass_player *bp)
{
	const size_t bytes = (size_t)bp->en.acc_room * sizeof(int32_t);

	if (!bp->en.acc)
		return;
	tabby_song_mem_free(bp->mem, bp->en.acc, bytes);
	tabby_song_mem_free(bp->mem, bp->en.drop, bytes);
}

static void acc_take(struct bass_engine *en, unsigned rate)
{
	en->rate = rate;
	en->acc_values = acc_values(rate);
	en->acc_frames = en->acc_values / en->chans;
	bass_set_piece(en);
}

/* The accumulator for a rate, with room for the rates up to max_rate, or only for this
 * one with a max_rate of 0 */
static int acc_setup(struct bass_player *bp, unsigned rate, unsigned max_rate)
{
	const int room = acc_values(MAX(rate, max_rate));

	if (acc_make(bp, room, &bp->en.acc, &bp->en.drop) < 0) {
		bp->en.acc = NULL;
		return -1;
	}
	bp->en.acc_room = room;
	bp->reserved = max_rate != 0;
	acc_take(&bp->en, rate);
	return 0;
}

static void mixer_reset(struct bass_player *bp)
{
	int c;
	if (bp->en.acc)
		memset(bp->en.acc, 0, (size_t)bp->en.acc_values * sizeof(int32_t));
	bp->en.acc_used = 0;
	bp->tick_left = 0;
	bp->en.pending = bp->span_left = 0;
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		ch->v.cur[0] = ch->v.cur[1] = 0;
		ch->v.inc[0] = ch->v.inc[1] = 0;
		ch->v.ramp_left = 0;
	}
	compute_gain(bp);
}

/* Brings n frames that are mixed already to another rate, each from the nearest one. to
 * is another buffer, or the same one. Returns how many there are now, room at the most. */
static int resample(const int32_t *from, int32_t *to, int n, int chans, unsigned was, unsigned rate, int room)
{
	const int got = (int)MIN(((int64_t)n * rate + was / 2) / was, room);
	int i, k, c;

	for (i = 0; i < got; i++) {
		/* in one buffer, no frame may be written before it's read */
		k = rate > was ? got - 1 - i : i;
		for (c = 0; c < chans; c++)
			to[k * chans + c] = from[MIN((int)((int64_t)k * was / rate), n - 1) * chans + c];
	}
	return got;
}

int bass_player_set_rate(struct bass_player *bp, unsigned rate)
{
	struct bass_engine *en = &bp->en;
	const unsigned was = en->rate;
	const int used = en->acc_used, pending = en->pending, room = acc_values(rate);
	int32_t *acc = en->acc, *drop = en->drop;
	int i;

	if (rate == was)
		return 0;
	if (!bp->reserved && acc_make(bp, room, &acc, &drop) < 0)
		return -1;
	/* the ends of faded voices, and in mono the frames mixed ahead of the last call */
	en->acc_used = resample(en->acc, acc, used, en->chans, was, rate, room / en->chans);
	if (bp->reserved) {
		if (en->acc_used < used)
			memset(acc + en->acc_used * en->chans, 0, (size_t)((used - en->acc_used) * en->chans) * sizeof(*acc));
	} else {
		acc_free(bp);
		en->acc = acc;
		en->drop = drop;
		en->acc_room = room;
	}
	acc_take(en, rate);
	en->pending = (int)MIN(((int64_t)pending * rate + was / 2) / was, en->acc_frames);
	bp->span_left = 0;
	/* the rest of the tick lasts as long as before */
	if (bp->tick_left > 0)
		bp->tick_left = (int)MAX(((int64_t)bp->tick_left * rate + was / 2) / was, 1);
	for (i = 0; i < voice_count(bp); i++)
		bass_voice_new_rate(en, &voice_at(bp, i)->v, was);
	return 0;
}

/* Mixes n frames of every voice into the accumulator */
static void mix_piece(struct bass_player *bp, int n)
{
	int c;

	for (c = 0; c < voice_count(bp); c++)
		bass_mix_chan(&bp->en, voice_at(bp, c), n);
	if (bp->en.lowpass)
		bass_lowpass(&bp->en, n);
}

/* Mixes n frames of the current tick (n at most what's left of it) in
 * pieces, into out from frame at, or nowhere when out is NULL. */
static void mix_frames(struct bass_player *bp, void *out, size_t at, int n, int format)
{
	while (n > 0) {
		const int p = MIN(n, bp->en.piece);
		mix_piece(bp, p);
		if (out)
			bass_convert(&bp->en, out, at, p, format);
		else
			bass_acc_shift(&bp->en, p);
		at += p;
		bp->delivered += p;
		bp->tick_left -= p;
		n -= p;
	}
}

static void voices_off(struct bass_player *bp)
{
	int c;

	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		ch->v.on = 0;
	}
}

/* One tick of the sequencer, with its events posted at frame at of the
 * render call: a wrap or the end, then the row it started. */
static void tick_with_events(struct bass_player *bp, size_t at)
{
	const uint64_t frame = bp->delivered - bp->seek_base;

	bp->row_started = bp->wrapped = 0;
	run_tick(bp);
	if (!bp->events)
		return;
	if (bp->wrapped)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_WRAP, 0, 0, (uint32_t)at, frame);
	if (bp->ended)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_END, 0, 0, (uint32_t)at, frame);
	else if (bp->row_started && bp->row_events)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_ROW, bp->mode == TABBY_MODE_SONG ? bp->order : -1, bp->row, (uint32_t)at, frame);
}

/* Mono (SPEC-player-bass 6.6). BASS cuts a mono read to whole 4-byte units,
 * so a call of n frames mixes a span of 2 * floor(n / 2) frames, and pieces
 * start again at each span as they do at each call in stereo. A piece the
 * call ends inside is mixed whole; the frames past the call's end stay in
 * the accumulator and go out first in the next call. A span that starts in
 * a call takes its length from that call. */
static size_t render_mono(struct bass_player *bp, void *out, size_t frames, int format)
{
	const int span = frames >= 4 ? (int)MIN(frames, (size_t)0x40000000) & ~1 : 2;
	size_t done = 0;

	while (done < frames) {
		int p, k;
		if (bp->en.pending) {
			k = (int)MIN((size_t)bp->en.pending, frames - done);
			bass_convert(&bp->en, out, done, k, format);
			bp->en.pending -= k;
			bp->delivered += k;
			done += k;
			continue;
		}
		if (bp->tick_left <= 0) {
			tick_with_events(bp, done);
			if (bp->ended) {
				voices_off(bp);
				break;
			}
		}
		if (bp->span_left <= 0)
			bp->span_left = span;
		p = MIN(MIN(bp->tick_left, bp->span_left), bp->en.piece);
		mix_piece(bp, p);
		bp->tick_left -= p;
		bp->span_left -= p;
		k = (int)MIN((size_t)p, frames - done);
		bass_convert(&bp->en, out, done, k, format);
		bp->delivered += k;
		bp->en.pending = p - k;
		done += k;
	}
	return done;
}

size_t bass_player_render(struct bass_player *bp, void *out, size_t frames, int format)
{
	size_t done = 0;

	if (!bp || !out || bp->ended)
		return 0;
	/* mute and solo take effect at the start of a call */
	bp->en.muted = bp->mute_req | (bp->solo_req ? ~bp->solo_req : 0);
	if (bp->en.chans == 1)
		return render_mono(bp, out, frames, format);

	while (done < frames) {
		int n;
		if (bp->tick_left <= 0) {
			tick_with_events(bp, done);
			if (bp->ended) {
				voices_off(bp);
				break;
			}
		}
		n = (int)MIN((size_t)bp->tick_left, frames - done);
		mix_frames(bp, out, done, n, format);
		done += n;
	}
	return done;
}

/* ------------------------------------------------------------------------ */
/* control */

static void full_reset(struct bass_player *bp)
{
	const struct bass_song *bs = bp->bs;
	int c;

	if (bp->held)
		take_row_settings(bp);
	bp->en.speed = bs->speed ? bs->speed : 6;
	bp->en.tempo = bs->tempo ? bs->tempo : 125;
	bp->en.gvol = bs->global_volume;
	bp->en.mem_w = 0;
	bp->tick = bp->en.speed;
	bp->rep = bp->en.reps = bp->extra_ticks = 0;
	bp->ended = 0;
	bp->jump_pending = 0;
	bp->in_pattern = 0;
	bp->break_row = 0;
	bp->end_after_row = 0;
	memset(&bp->loop, 0, sizeof(bp->loop));
	bp->looped = bp->asked = 0;
	bp->live_set = 0;
	bp->live_channels = 0;
	bp->peak = 0;
	bp->en.lowpass = 0;
	memset(bp->bg, 0, sizeof(bp->bg));
	for (c = 0; c < 64; c++)
		bass_chan_init(&bp->en, &bp->ch[c], c, bs->chn_vol[c], bs->chn_pan[c]);
	for (c = 0; c < MAX_BG_VOICES; c++)
		bp->bg[c].master = -1;
}

int bass_player_resolve(const struct bass_player *bp, int *order, int *row)
{
	int f = *order, r = *row;

	if (f < 0 || f >= bp->bs->norders || r < 0)
		return -1;
	if (!order_playable(bp, f)) {
		/* 2.0 skips an MTM's 255 like any order that names no pattern */
		if (bp->bs->orders[f] == 255 && !is_mtm(&bp->en))
			return -1;
		f = find_order(bp, f);
		if (f < 0)
			return -1;
		r = 0;
	}
	if (r >= bp->bs->rows[bp->bs->orders[f]])
		return -1;
	*order = f;
	*row = r;
	return 0;
}

/* The next row comes from a mode, with nothing queued */
static void set_mode(struct bass_player *bp, int mode)
{
	bp->mode = mode;
	bp->queued = -1;
	bp->entering = mode == TABBY_MODE_ROW;
	update_steered(bp);
}

int bass_player_play(struct bass_player *bp, int order, int row)
{
	int f = order;

	if (bass_player_resolve(bp, &f, &row) < 0)
		return -1;
	full_reset(bp);
	set_mode(bp, TABBY_MODE_SONG);
	bp->next_order = f;
	bp->next_row = row;
	bp->jump_pending = 8;
	bp->pattern = -1;
	bp->order = -1;
	bp->delivered = 0;
	bp->seek_base = 0;
	bp->nhist = 0;
	mixer_reset(bp);
	return 0;
}

/* The same for the pattern that loops */
static void start_pattern(struct bass_player *bp, int row)
{
	full_reset(bp);
	bp->next_row = row;
	bp->jump_pending = 8 | 2;
	bp->order = -1;
	bp->delivered = 0;
	bp->seek_base = 0;
	bp->nhist = 0;
	mixer_reset(bp);
}

int bass_player_start(struct bass_player *bp, int order, int row)
{
	const int e = bass_player_play(bp, order, row);

	if (e < 0)
		return e;
	bp->fresh = 1;
	bp->restarts = 0;
	bp->start_order = order;
	bp->start_row = row;
	take_gain(bp);
	return 0;
}

/* BASS_ChannelSetPosition's validation (SPEC-player-bass 6.7): the order
 * must be in the list, name a pattern (not --- or +++), and the row must be
 * in that pattern */
static int position_ok(const struct bass_player *bp, int order, int row)
{
	int pat;

	if (order < 0 || order >= bp->bs->norders || row < 0)
		return 0;
	pat = bp->bs->orders[order];
	return pat < 254 && pat < bp->bs->npatterns && row < bp->bs->rows[pat];
}

/* the reported position is the target from now on */
static void history_at(struct bass_player *bp, int order, int row, int pattern)
{
	bp->nhist = 1;
	bp->hist[0].frame = bp->delivered;
	bp->hist[0].order = order;
	bp->hist[0].row = row;
	bp->hist[0].pattern = pattern;
	bp->hist[0].restarts = bp->restarts;
}

static void restarts_from_0(struct bass_player *bp)
{
	int i;

	bp->restarts = 0;
	for (i = 0; i < bp->nhist; i++)
		bp->hist[i].restarts = 0;
}

/* What keep and cut do, apart from where to */
static void leave_tick(struct bass_player *bp, int cut)
{
	int c;

	if (cut) {
		bp->live_set = 0;
		for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
			struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
			ch->v.on = 0;
			ch->stop_next = 0;
		}
	}
	/* the rest of the tick goes, ramps start again from 0, and the row
	 * plays from the next frame. A pattern delay is canceled and the XM
	 * loop break row dropped; every channel keeps its pattern-loop count
	 * and start row (SPEC-player-bass 6.7) */
	mixer_reset(bp);
	bp->break_row = 0;
	bp->end_after_row = 0;
	bp->tick = bp->en.speed;
	bp->rep = bp->en.reps = bp->extra_ticks = 0;
	bp->seek_base = bp->delivered;
	bp->peak = 0;
	bp->en.lowpass = 0;
}

/* A cut seek to the end of the order list. The next row is looked for past the list, as
 * where the song comes to its end by itself. */
static int seek_end(struct bass_player *bp)
{
	if (restart_order(bp) < 0)
		return -1;
	leave_tick(bp, 1);
	bp->ended = 0;
	set_mode(bp, TABBY_MODE_SONG);
	bp->next_order = 256;
	bp->next_row = 0;
	bp->jump_pending = 8;
	return 0;
}

int bass_player_seek(struct bass_player *bp, int order, int row, int cut)
{
	if (cut && order >= 0 && row >= 0 && (order >= bp->bs->norders || bp->bs->orders[order] >= 254)) {
		order = find_order(bp, order);
		row = 0;
		if (order < 0)
			return seek_end(bp);
	}
	if (!position_ok(bp, order, row))
		return -1;
	/* after the end, and with POSRESET to (0, 0), BASS does a full reset */
	if (bp->ended || (cut && !order && !row)) {
		const uint32_t restarts = bp->restarts;
		const int e = bass_player_start(bp, order, row);

		bp->restarts = restarts;
		return e;
	}
	leave_tick(bp, cut);
	set_mode(bp, TABBY_MODE_SONG);
	bp->next_order = order;
	bp->next_row = row;
	bp->jump_pending = 8;
	/* 2.x reports the target at once; 1.8 the row of the last frame
	 * delivered, until the target's frames come */
	if (bp->ruleset != TABBY_SONG_RULES_BASS18)
		history_at(bp, order, row, bp->bs->orders[order]);
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Transport (SPEC-edit 5, SPEC-player-bass 6.9) */

void bass_player_stop(struct bass_player *bp)
{
	full_reset(bp);
	mixer_reset(bp);
	take_gain(bp);
	bp->fresh = 0;
	bp->locked = 0;
	restarts_from_0(bp);
	set_mode(bp, TABBY_MODE_IDLE);
}

/* A player made on a song with nothing to play has no speed or channels yet */
static void wake(struct bass_player *bp)
{
	if (bp->en.tempo)
		return;
	full_reset(bp);
	mixer_reset(bp);
	take_gain(bp);
}

static int pattern_ok(const struct bass_player *bp, int pattern, int row)
{
	return pattern >= 0 && (uint32_t)pattern < tabby_song_pattern_limit(bp->seq) && row >= 0
		&& row < pattern_rows(bp, pattern);
}

int bass_player_play_row(struct bass_player *bp, int pattern, int row)
{
	if (!pattern_ok(bp, pattern, row))
		return -1;
	wake(bp);
	/* a song that ended has the voices off already; the row's tick comes next */
	bp->ended = 0;
	bp->fresh = 0;
	bp->pattern = pattern;
	bp->row = row;
	bp->order = -1;
	bp->tick = bp->en.speed;
	bp->rep = bp->en.reps = bp->extra_ticks = 0;
	bp->jump_pending = 0;
	bp->end_after_row = 0;
	bp->tick_left = 0;
	set_mode(bp, TABBY_MODE_ROW);
	return 0;
}

int bass_player_loop_pattern(struct bass_player *bp, int pattern, int row, int mode, int loops)
{
	if (!pattern_ok(bp, pattern, row))
		return -1;
	wake(bp);
	restarts_from_0(bp);
	set_mode(bp, TABBY_MODE_PATTERN);
	bp->passes = loops;
	bp->pattern = pattern;
	if (mode == TABBY_SEEK_RESET || bp->ended) {
		start_pattern(bp, row);
		take_gain(bp);
	} else {
		leave_tick(bp, mode == TABBY_SEEK_CUT);
		bp->next_row = row;
		bp->jump_pending = 8 | 2;
		bp->order = -1;
		if (bp->ruleset != TABBY_SONG_RULES_BASS18)
			history_at(bp, -1, row, pattern);
	}
	bp->fresh = 0;
	return 0;
}

int bass_player_next_order(struct bass_player *bp, int order)
{
	int row = 0;

	if (order >= 0 && bass_player_resolve(bp, &order, &row) < 0)
		return -1;
	bp->queued = order < 0 ? -1 : order;
	update_steered(bp);
	return 0;
}

void bass_player_lock_order(struct bass_player *bp, int on)
{
	bp->locked = on != 0;
	update_steered(bp);
}

void bass_player_set_live(struct bass_player *bp, int what, int value)
{
	int c;

	if (what == TABBY_LIVE_SPEED)
		bp->en.speed = value;
	else if (what == TABBY_LIVE_TEMPO)
		bp->en.tempo = value;
	else
		bp->en.gvol = is_it(&bp->en) ? value : value / 2;
	/* the host's volume is for every channel, whatever its cells do */
	for (c = 0; what == TABBY_LIVE_GLOBAL_VOLUME && c < 64; c++)
		bp->ch[c].gvol = bp->en.gvol;
}

/* ------------------------------------------------------------------------ */
/* Recorded notes (SPEC-edit 6.8) */

static int sounding(const struct bass_player *bp)
{
	int c;

	for (c = 0; c < 64 + MAX_BG_VOICES; c++)
		if (c < 64 ? bp->ch[c].v.on : bp->bg[c - 64].v.on)
			return 1;
	return 0;
}

/* Whether the song has a sample or instrument. The player's own records can be
 * fewer: the derivation leaves out empty ones at the end. */
static int known(const struct bass_player *bp, int n, int sample)
{
	if (!n)
		return 1;
	if (sample)
		return n > 0 && (uint32_t)n <= tabby_song_bank_count(bp->rec_bank);
	return tabby_song_instruments_get(bp->rec_ins, (uint32_t)n) != NULL
		|| tabby_song_instruments_mo3_record(bp->rec_ins, (uint32_t)n) != NULL;
}

int bass_player_note_on(struct bass_player *bp, const struct tabby_note *n, uint32_t *id)
{
	struct tabby_bass_kind kind;
	struct tabby_bass_cell cell;
	struct bass_live lv;
	struct bass_chan *ch = &bp->ch[n->channel];
	/* or there's nothing to play: see nowhere() */
	const int over = bp->ended || !bp->en.tempo
		|| (bp->mode == TABBY_MODE_SONG && bp->order < 0 && !bp->jump_pending);
	int plays;

	memset(&lv, 0, sizeof(lv));
	bass_player_kind(bp, &kind);
	tabby_bass_note_cell(&kind, &n->cell, &cell);
	bass_copy_cell(&cell, &lv.cell);
	lv.sample = n->sample > 0xFFFF ? 0x10000 : (int)n->sample;
	lv.direct = n->sample && (!n->cell.instrument || !ins_mode(&bp->en));
	if (lv.direct)
		lv.cell.instr = (uint16_t)n->sample;
	if (!known(bp, lv.cell.instr, lv.direct || !ins_mode(&bp->en)) || !known(bp, (int)n->sample, 1))
		return TABBY_PLAYER_ERR_ARGUMENT;
	/* a channel the file has switched off plays no notes, as its cells don't */
	plays = !bp->bs->model.dropped[n->channel] && bass_live_sample(&bp->en, &lv);
	if (plays <= 0 && n->cell.note)
		return TABBY_PLAYER_OK;
	if (plays > 0) {
		if (++bp->last_id == 0)
			bp->last_id = 1;
		lv.id = *id = bp->last_id;
	}
	wake(bp);
	if (over) {
		bp->ended = 0;
		bp->fresh = 0;
		bp->tick_left = 0;
		bp->tick = bp->en.speed;
		bp->rep = bp->en.reps = bp->extra_ticks = 0;
		bp->jump_pending = 0;
		bp->end_after_row = 0;
		set_mode(bp, TABBY_MODE_IDLE);
	}
	lv.state = BASS_LIVE_WAITING;
	bp->live[n->channel] = lv;
	bp->live_set |= (uint64_t)1 << n->channel;
	bp->live_channels = MAX(bp->live_channels, n->channel + 1);
	if (bp->mode == TABBY_MODE_IDLE && !sounding(bp)) {
		/* nothing to stay in step with: a new tick starts with the note */
		bp->tick_left = 0;
		return TABBY_PLAYER_OK;
	}
	if (n->start == TABBY_NOTE_NEXT_TICK || bp->tick_left <= 0)
		return TABBY_PLAYER_OK;

	/* now, in the middle of the song's tick: this channel alone */
	bass_tick_begin(ch);
	bass_live_begin(ch, &bp->live[n->channel]);
	bass_live_run(&bp->en, ch, &bp->live[n->channel]);
	bass_period_limits(&bp->en, ch);
	bass_voice_tick(&bp->en, ch);
	/* mono: into the frames that are mixed already */
	if (bp->en.pending)
		bass_mix_chan(&bp->en, ch, bp->en.pending);
	return TABBY_PLAYER_OK;
}

void bass_player_note_off(struct bass_player *bp, uint32_t id, int how)
{
	int c;

	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = c < 64 ? &bp->ch[c] : &bp->bg[c - 64];

		if (c < 64 && is_live(bp, c) && (id ? bp->live[c].id == id : bp->live[c].id != 0)) {
			struct bass_live *lv = &bp->live[c];

			if (!lv->sounded && how != TABBY_NOTE_STOP) {
				lv->end = how + 1;
				continue;
			}
			/* nothing in the cell may start it again */
			if (how == TABBY_NOTE_STOP) {
				if (lv->state == BASS_LIVE_RUNNING)
					bass_live_stop(ch, lv);
				bp->live_set &= ~((uint64_t)1 << c);
			}
		}
		if (ch->v.on && (id ? ch->id == id : ch->id != 0))
			bass_end_note(&bp->en, ch, how);
	}
}

/* ------------------------------------------------------------------------ */
/* For a preview pool */

void bass_player_kind(const struct bass_player *bp, struct tabby_bass_kind *kind)
{
	kind->flags = bp->bs->flags;
	kind->source = bp->bs->model.source;
	kind->made_from = bp->seq->profile.made_from;
	kind->turned = bp->seq->mo3_slides_turned;
	kind->rule1x = bp->bs->model.rule1x;
}

void bass_player_lend(const struct bass_player *bp, struct bass_engine *en, struct tabby_bass_kind *kind)
{
	en->b = bp->en.b;
	en->flags = bp->en.flags;
	en->separation = bp->en.separation;
	en->sfx_macro = bp->en.sfx_macro;
	en->zxx_macro = bp->en.zxx_macro;
	en->speed = bp->en.speed ? bp->en.speed : 6;
	en->tempo = bp->en.tempo ? bp->en.tempo : 125;
	en->gvol = bp->bs->global_volume;
	en->shift = bp->en.shift;
	en->multiplier = bp->en.multiplier;
	en->lin_table = bp->en.lin_table;
	en->pow_bits = bp->en.pow_bits;
	bass_player_kind(bp, kind);
}

int bass_player_insmode(const struct bass_player *bp)
{
	return ins_mode(&bp->en);
}

uint32_t bass_player_next_tick(const struct bass_player *bp)
{
	return bp->ended || bp->mode == TABBY_MODE_IDLE || bp->tick_left <= 0 ? 0
		: (uint32_t)(bp->tick_left + bp->en.pending);
}

void bass_player_step(struct bass_player *bp, struct tabby_seek_step *st)
{
	bp->row_started = bp->wrapped = 0;
	run_tick(bp);
	st->ended = bp->ended;
	st->row_started = bp->row_started;
	st->order = bp->order;
	st->row = bp->row;
	if (bp->ended)
		voices_off(bp);
}

/* What the order of the rows from this one on depends on, as an FNV-1a hash */
static uint64_t row_state(const struct bass_player *bp)
{
	const int song[] = { bp->order, bp->row, bp->break_row, bp->loop.row, bp->loop.count };
	uint64_t h = 0xCBF29CE484222325u;
	int c, i;

	for (i = 0; i < 5; i++)
		h = (h ^ (uint32_t)song[i]) * 0x100000001B3u;
	for (c = 0; c < 64; c++) {
		const struct bass_chan *ch = &bp->ch[c];
		const int own[] = { ch->loop.row, ch->loop.count, ch->e6x_order, ch->e6x_row, ch->mem_s };

		for (i = 0; i < 5; i++)
			h = (h ^ (uint32_t)own[i]) * 0x100000001B3u;
	}
	return h;
}

/* Whether the song goes in circles. A seek asks it at each row that starts and has
 * played before. Without pattern loops that's enough. A loop, or a count that a jump has
 * left behind, can take the song somewhere else the next time, so then a row has to start
 * with the state that an earlier one had. Comparing with the rows 1, 2, 4 and so on that
 * were asked about finds that. */
int bass_player_circles(struct bass_player *bp)
{
	uint64_t state;

	if (!bp->looped)
		return 1;
	state = row_state(bp);
	if (bp->asked++ && state == bp->asked_state)
		return 1;
	if (!(bp->asked & (bp->asked - 1)))
		bp->asked_state = state;
	return 0;
}

void bass_player_advance(struct bass_player *bp, int *call_left, int call)
{
	while (bp->tick_left > 0) {
		const int n = MIN(bp->tick_left, *call_left);
		mix_frames(bp, NULL, 0, n, TABBY_PLAYER_S16);
		*call_left -= n;
		if (*call_left <= 0)
			*call_left = call;
	}
}

void bass_player_seek_done(struct bass_player *bp)
{
	bp->seek_base = bp->delivered;
	history_at(bp, bp->order, bp->row, bp->pattern);
	bp->peak = 0;
}

int bass_player_loops(const struct bass_player *bp)
{
	return bp->loops;
}

int bass_player_locked(const struct bass_player *bp)
{
	return bp->locked;
}

int bass_player_rows(const struct bass_player *bp, int order)
{
	int pat;

	if (order < 0 || order >= bp->bs->norders)
		return 0;
	pat = order_pattern(&bp->bs->model, order);
	return pat < bp->bs->npatterns ? bp->bs->rows[pat] : 0;
}

void bass_player_mute(struct bass_player *bp, uint64_t mute, uint64_t solo)
{
	bp->mute_req = mute;
	bp->solo_req = solo;
}

void bass_player_set_events(struct bass_player *bp, tabby_event_ring *ring, int rows)
{
	bp->events = ring;
	bp->row_events = rows;
}

void bass_player_set_loops(struct bass_player *bp, int count)
{
	bp->loops = count;
}

/* Whether p points into a block of records */
static int in_block(const void *p, const void *block, size_t bytes)
{
	return p && block && (uintptr_t)p >= (uintptr_t)block && (uintptr_t)p < (uintptr_t)block + bytes;
}

/* The history entry the last frame delivered is in, or -1 */
static int heard(const struct bass_player *bp)
{
	int i;

	for (i = bp->nhist - 1; i > 0 && bp->hist[i].frame >= bp->delivered; i--)
		;
	return i;
}

void bass_player_position(const struct bass_player *bp, int *order, int *row, uint32_t *restarts)
{
	const int i = heard(bp);

	*restarts = i < 0 ? bp->restarts : bp->hist[i].restarts;
	*order = i < 0 ? 0 : bp->hist[i].order;
	*row = i < 0 ? 0 : bp->hist[i].row;
}

/* ------------------------------------------------------------------------ */
/* Live state (SPEC-edit 9) */

/* A voice's sample and instrument numbers, in the records from the current
 * bindings or, after a rebind, the ones before them */
static void voice_records(const struct bass_player *bp, const struct bass_chan *ch, struct tabby_player_voice *out)
{
	const struct bass_records *old = &bp->rec_old;

	if (in_block(ch->v.smp, bp->smp, bp->smp_bytes)) {
		out->sample = (uint32_t)(ch->v.smp - bp->smp);
		out->bank = bp->rec_bank;
	} else if (in_block(ch->v.smp, old->smp, old->smp_bytes)) {
		out->sample = (uint32_t)(ch->v.smp - old->smp);
		out->bank = old->bank;
	}
	if (in_block(ch->voice_ip, bp->bs->instruments, bp->bs->instruments_bytes)) {
		out->instrument = (uint32_t)(ch->voice_ip - bp->bs->instruments);
		out->instruments = bp->rec_ins;
	} else if (in_block(ch->voice_ip, old->instruments, old->instruments_bytes)) {
		out->instrument = (uint32_t)(ch->voice_ip - old->instruments);
		out->instruments = old->ins;
	}
}

int bass_player_snapshot(const struct bass_player *bp, struct tabby_player_snapshot *s, struct tabby_player_voice *voices,
	int max)
{
	static const int modes[] = { TABBY_PLAYER_SONG, TABBY_PLAYER_PATTERN, TABBY_PLAYER_IDLE, TABBY_PLAYER_IDLE };
	const int i = heard(bp), first = bp->bs->norders ? bp->bs->orders[0] : 0;
	struct tabby_bass_kind kind;
	int c, n = 0;

	bass_player_kind(bp, &kind);
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		const struct bass_chan *ch = c < 64 ? &bp->ch[c] : &bp->bg[c - 64];

		if (!ch->v.on)
			continue;
		if (n < max) {
			struct tabby_player_voice *out = &voices[n];

			bass_voice_snapshot(&bp->en, ch, out);
			out->note = CLAMP(ch->last_note + 1 + tabby_bass_note_shift(&kind), 1, 120);
			voice_records(bp, ch, out);
			bass_voice_level(ch, tabby_song_bank_sample(out->bank, out->sample), out);
		}
		n++;
	}
	s->mode = bp->ended ? TABBY_PLAYER_ENDED : modes[bp->mode];
	s->pattern = i >= 0 ? bp->hist[i].pattern : first < bp->bs->npatterns ? first : 0;
	s->tick = bp->mode == TABBY_MODE_IDLE || bp->tick < bp->en.speed + bp->extra_ticks
		|| (bp->rep && bp->tick == bp->en.speed) ? MAX(bp->tick, 0) : 0;
	s->speed = bp->en.speed;
	s->tempo = bp->en.tempo;
	s->global_volume = CLAMP(is_it(&bp->en) ? bp->en.gvol : 2 * bp->en.gvol, 0, 128);
	s->peak_voices = bp->peak;
	s->next_order = bp->queued;
	s->order_locked = bp->locked;
	return n;
}

void bass_player_set_played(struct bass_player *bp, struct tabby_played *played)
{
	bp->en.played = played;
}

void bass_player_mark_sounding(struct bass_player *bp)
{
	int c;

	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		const struct bass_chan *ch = c < 64 ? &bp->ch[c] : &bp->bg[c - 64];
		struct tabby_player_voice v = { 0 };

		if (!ch->v.on)
			continue;
		voice_records(bp, ch, &v);
		tabby_played_mark(bp->en.played, TABBY_PLAYED_SAMPLES, v.sample);
		tabby_played_mark(bp->en.played, TABBY_PLAYED_INSTRUMENTS, v.instrument);
	}
}

int bass_player_ended(const struct bass_player *bp)
{
	return bp->ended;
}

uint64_t bass_player_delivered(const struct bass_player *bp)
{
	return bp->delivered - bp->seek_base;
}

const uint8_t *bass_player_orders(const struct bass_player *bp, int *count)
{
	if (count)
		*count = bp ? bp->bs->norders : 0;
	return bp ? bp->bs->orders : NULL;
}

void bass_pitch_tables(struct bass_engine *en)
{
	const int x1 = (en->b & BASS_B_PITCH_1X) != 0;

	en->lin_table = x1 ? bass_lin_table_1x : bass_lin_table;
	en->pow_bits = x1 ? bass_pow_bits_1x : bass_pow_bits;
}

/* what the behavior flags fix outside the play loop: the pitch tables,
 * the IT tunings with linear slides, the piece size and the gain */
static void apply_flags(struct bass_player *bp)
{
	const int ruleset = bp->en.b & BASS_B_PITCH_1X ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20;
	int i;

	take_song(bp);
	bass_pitch_tables(&bp->en);
	if (bp->seq->profile.format == TABBY_SONG_FORMAT_IT && (bp->bs->flags & BASS_FMT_LINEAR)) {
		for (i = 1; i <= bp->bs->nsamples && (uint32_t)i <= tabby_song_bank_count(bp->bank); i++) {
			bp->bs->samples[i].tune = (uint32_t)tabby_bass_it_tune(tabby_song_bank_sample(bp->bank, (uint32_t)i)->c5speed,
				ruleset);
		}
	} else if (bp->seq->profile.format == TABBY_SONG_FORMAT_MO3 && (bp->bs->flags & BASS_FMT_NOTXM)
		&& (bp->bs->flags & BASS_FMT_LINEAR)) {
		struct tabby_bass_kind kind;
		struct tabby_bass_sample info;

		/* a version 5 file has C5 speeds here too, and so has one that an edit gave linear slides */
		bass_player_kind(bp, &kind);
		for (i = 1; i <= bp->bs->nsamples && (uint32_t)i <= tabby_song_bank_count(bp->bank); i++) {
			tabby_bass_sample_record(&kind, ruleset, tabby_song_bank_sample(bp->bank, (uint32_t)i), &info);
			bp->bs->samples[i].tune = (uint32_t)info.tune;
		}
	}
	if (bp->en.rate)
		bass_set_piece(&bp->en);
	compute_gain(bp);
}

void bass_player_set_flags(struct bass_player *bp, uint32_t behavior)
{
	bp->en.b = behavior;
	apply_flags(bp);
}

void bass_player_set_amplify(struct bass_player *bp, int amp)
{
	bp->amp = CLAMP(amp, 0, 100);
	compute_gain(bp);
}

/* The current record of instrument n, or NULL */
static const struct bass_instrument *current_instrument(const struct bass_song *bs, ptrdiff_t n)
{
	return n > 0 && n <= bs->ninstruments ? &bs->instruments[n] : NULL;
}

/* Frees the retired records. Voices still reading them stop first, and the
 * channels go on with the current ones of the same numbers. */
static void free_old_records(struct bass_player *bp)
{
	struct bass_records *r = &bp->rec_old;
	int c;

	if (!r->instruments && !r->samples && !r->smp && !r->bank && !r->ins)
		return;
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		const int old_ip = in_block(ch->ip, r->instruments, r->instruments_bytes);
		const int old_vip = in_block(ch->voice_ip, r->instruments, r->instruments_bytes);
		const int old_si = in_block(ch->si, r->samples, r->samples_bytes);
		const int old_smp = in_block(ch->v.smp, r->smp, r->smp_bytes);
		if (old_ip)
			ch->ip = current_instrument(bp->bs, ch->ip_was);
		if (in_block(ch->av_ip, r->instruments, r->instruments_bytes))
			ch->av_ip = current_instrument(bp->bs, ch->av_ip - r->instruments);
		if (in_block(ch->fade_ip, r->instruments, r->instruments_bytes))
			ch->fade_ip = current_instrument(bp->bs, ch->fade_ip - r->instruments);
		if (old_vip)
			ch->voice_ip = current_instrument(bp->bs, ch->voice_was);
		if (old_si) {
			const ptrdiff_t n = ch->si - r->samples;

			ch->si = n <= bp->bs->nsamples ? &bp->bs->samples[n] : NULL;
			ch->has_sample = ch->has_sample && ch->si;
		}
		if (old_smp || old_vip || old_si) {
			ch->v.on = 0;
			ch->v.cur[0] = ch->v.cur[1] = 0;
			ch->v.ramp_left = 0;
			ch->v.smp = NULL;
		}
	}
	if (r->instruments)
		tabby_song_mem_free(bp->mem, r->instruments, r->instruments_bytes);
	if (r->samples)
		tabby_song_mem_free(bp->mem, r->samples, r->samples_bytes);
	free_samples(bp, r->smp, r->nsmp, r->smp_bytes);
	tabby_song_bank_release(r->bank);
	tabby_song_instruments_release(r->ins);
	memset(r, 0, sizeof(*r));
}

/* The channels keep their instruments through a rebind, with the numbers they have in the cells.
 * In an IT that number waits for the next note, which takes the new record by it. */
static void keep_instruments(struct bass_player *bp)
{
	const struct bass_song *bs = bp->bs;
	int c;

	bp->en.rebound = 1;
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];

		if (in_block(ch->voice_ip, bs->instruments, bs->instruments_bytes))
			ch->voice_was = (int)(ch->voice_ip - bs->instruments);
		if (!in_block(ch->ip, bs->instruments, bs->instruments_bytes))
			continue;
		ch->ip_was = (int)(ch->ip - bs->instruments);
		if (is_it(&bp->en) && !ch->ignored && ch->ins == ch->ip_was)
			ch->ignored = ch->ins;
	}
}

int bass_player_rebind(struct bass_player *bp, const tabby_song_sequence *q)
{
	tabby_song_bank *bank = tabby_song_sequence_bank(q);
	tabby_song_instruments *ins = tabby_song_sequence_instruments(q);
	struct bass_song t;
	struct bass_records nr;
	struct bass_song *bs = bp->bs;
	int e;

	memset(&nr, 0, sizeof(nr));
	e = bass_song_build(&t, q, bp->ruleset, bp->mem);
	if (e != 0)
		return e == TABBY_SONG_ERR_NOMEM ? TABBY_PLAYER_ERR_NOMEM : TABBY_PLAYER_ERR_CONTENT;
	if (prepare_samples(bp, bank, &nr) < 0) {
		bass_song_release(&t, bp->mem);
		return TABBY_PLAYER_ERR_NOMEM;
	}
	/* The records before the current ones go, then the current ones are
	 * kept for the voices that resolved into them. */
	free_old_records(bp);
	keep_instruments(bp);
	bp->rec_old.bank = bp->rec_bank;
	bp->rec_old.ins = bp->rec_ins;
	bp->rec_old.instruments = bs->instruments;
	bp->rec_old.ninstruments = bs->ninstruments;
	bp->rec_old.instruments_bytes = bs->instruments_bytes;
	bp->rec_old.samples = bs->samples;
	bp->rec_old.nsamples = bs->nsamples;
	bp->rec_old.samples_bytes = bs->samples_bytes;
	bp->rec_old.smp = bp->smp;
	bp->rec_old.nsmp = bp->nsmp;
	bp->rec_old.smp_bytes = bp->smp_bytes;

	bs->instruments = t.instruments;
	bs->instruments_bytes = t.instruments_bytes;
	bs->ninstruments = t.ninstruments;
	bs->samples = t.samples;
	bs->samples_bytes = t.samples_bytes;
	bs->nsamples = t.nsamples;
	t.instruments = NULL;
	t.samples = NULL;
	bass_song_release(&t, bp->mem);
	bp->smp = nr.smp;
	bp->nsmp = nr.nsmp;
	bp->smp_bytes = nr.smp_bytes;

	if (bank)
		tabby_song_bank_retain(bank);
	if (ins)
		tabby_song_instruments_retain(ins);
	bp->rec_bank = bank;
	bp->rec_ins = ins;
	bp->bank = bank;
	bp->gain_nch = bs->nch;
	apply_flags(bp);
	return 0;
}

void bass_player_assets(const struct bass_player *bp, struct tabby_player_assets *a)
{
	a->bank[0] = bp->rec_bank;
	a->insset[0] = bp->rec_ins;
	a->bank[1] = bp->rec_old.bank;
	a->insset[1] = bp->rec_old.ins;
}

/* ------------------------------------------------------------------------ */
/* Edits (SPEC-edit 2.3, 2.4, 3.3, 7.2) */

/* One set of records for an edited bank: the player's own, or those from before its
 * last rebind. After the commit they're the ones that were replaced. */
struct bass_edit_records {
	int samples, instruments;       /* which of them are new; the others stay */
	struct bass_records r;          /* bank and ins aren't used */
	/* 1 for each of the new samples whose window is its own, and for each of the old ones
	 * whose window a new one has */
	uint8_t *made, *taken;
	size_t made_bytes, taken_bytes;
};

struct bass_edit {
	int own;                        /* the song's patterns, orders or settings changed */
	struct bass_song_update song;   /* after the commit, what was replaced */
	struct bass_edit_records records[2];
	int done;                       /* committed */
	int orders;                     /* the order list was edited */
	int follow;                     /* the position moves with the music */
	int map[256];                   /* the new number of each old order, or -1 */
};

struct pair {
	const struct bass_song *old;
	const struct bass_song_update *now;
};

/* An XM order naming a pattern the song doesn't have plays the empty pattern
 * past the last one, whose number changes with the pattern count */
static int is_extra(const struct tabby_bass_song *m, int pattern)
{
	return m->source == TABBY_SONG_FORMAT_XM && pattern == (int)m->pattern_count - 1;
}

static int alike(const void *ctx, uint32_t old, uint32_t now)
{
	const struct pair *p = (const struct pair *)ctx;
	const int a = p->old->orders[old], b = p->now->m.orders[now];

	return (a == b || (is_extra(&p->old->model, a) && is_extra(&p->now->m, b)))
		&& (a < 256 ? p->old->rows[a] : 0) == (b < 256 ? p->now->rows[b] : 0);
}

/* The state a player has when it's made on a song with nothing to play */
static void nowhere(struct bass_player *bp)
{
	set_mode(bp, TABBY_MODE_SONG);
	if (looks_for_order(bp)) {
		/* the first tick looks for an order, and ends the song or, when it
		 * loops for ever, plays silence */
		full_reset(bp);
		mixer_reset(bp);
		bp->pattern = bp->order = -1;
		bp->nhist = 0;
		return;
	}
	memset(bp->ch, 0, sizeof(bp->ch));
	memset(bp->bg, 0, sizeof(bp->bg));
	bp->order = bp->row = bp->next_order = bp->next_row = 0;
	bp->jump_pending = 0;
	bp->pattern = bp->in_pattern = 0;
	bp->tick = bp->en.speed = bp->en.tempo = bp->en.gvol = 0;
	bp->nhist = 0;
}

/* The records of set i as they are */
static void get_records(const struct bass_player *bp, int i, struct bass_records *r)
{
	if (i) {
		*r = bp->rec_old;
		return;
	}
	memset(r, 0, sizeof(*r));
	r->bank = bp->rec_bank;
	r->ins = bp->rec_ins;
	r->instruments = bp->bs->instruments;
	r->ninstruments = bp->bs->ninstruments;
	r->instruments_bytes = bp->bs->instruments_bytes;
	r->samples = bp->bs->samples;
	r->nsamples = bp->bs->nsamples;
	r->samples_bytes = bp->bs->samples_bytes;
	r->smp = bp->smp;
	r->nsmp = bp->nsmp;
	r->smp_bytes = bp->smp_bytes;
}

static void put_records(struct bass_player *bp, int i, const struct bass_records *r)
{
	if (i) {
		tabby_song_bank *bank = bp->rec_old.bank;
		tabby_song_instruments *ins = bp->rec_old.ins;

		bp->rec_old = *r;
		bp->rec_old.bank = bank;
		bp->rec_old.ins = ins;
		return;
	}
	bp->bs->instruments = r->instruments;
	bp->bs->ninstruments = r->ninstruments;
	bp->bs->instruments_bytes = r->instruments_bytes;
	bp->bs->samples = r->samples;
	bp->bs->nsamples = r->nsamples;
	bp->bs->samples_bytes = r->samples_bytes;
	bp->smp = r->smp;
	bp->nsmp = r->nsmp;
	bp->smp_bytes = r->smp_bytes;
}

/* Derives set i again for the edited bank. What the edit doesn't touch is copied, and
 * the samples' windows with it. */
static int samples_prepare(struct bass_player *bp, struct bass_edit_records *er, const struct bass_records *old,
	const struct tabby_bass_kind *kind, const struct tabby_bank_change *c)
{
	const int ruleset = bp->en.b & BASS_B_PITCH_1X ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20;
	struct bass_records *r = &er->r;
	int n;

	er->samples = 1;
	r->nsmp = (int)c->now.count;
	r->smp_bytes = ((size_t)r->nsmp + 1) * sizeof(*r->smp);
	r->smp = tabby_song_mem_zalloc(bp->mem, r->smp_bytes);
	er->made_bytes = (size_t)r->nsmp + 1;
	er->made = tabby_song_mem_zalloc(bp->mem, er->made_bytes);
	er->taken_bytes = (size_t)old->nsmp + 1;
	er->taken = tabby_song_mem_zalloc(bp->mem, er->taken_bytes);
	r->nsamples = (int)tabby_bass_sample_count(kind, &c->now, (uint32_t)old->nsamples);
	r->samples_bytes = ((size_t)r->nsamples + 1) * sizeof(*r->samples);
	r->samples = tabby_song_mem_zalloc(bp->mem, r->samples_bytes);
	if (!r->smp || !er->made || !er->taken || !r->samples)
		return -1;
	for (n = 1; n <= r->nsmp; n++) {
		const struct tabby_edge_bass *edge;
		struct bass_smp *s = &r->smp[n];
		const int from = (int)tabby_old_number(c, (uint32_t)n);

		if (from && from <= old->nsmp && !(c->what[n - 1] & (TABBY_EDIT_DATA | TABBY_EDIT_LOOPS))) {
			*s = old->smp[from];
			er->taken[from] = 1;
			continue;
		}
		er->made[n] = 1;
		if (c->what[n - 1] & TABBY_EDIT_LENT) {
			/* the commit fills it in (lent_samples) */
			if (!bass_smp_setup(s, &c->now.samples[n - 1], bp->en.b, bp->bs->flags, NULL, 0))
				continue;
			s->win_bytes = BASS_WINDOW_BYTES;
			s->win = tabby_song_mem_alloc(bp->mem, s->win_bytes);
			if (!s->win)
				return -1;
			continue;
		}
		edge = tabby_song_edge_bass(&c->now, (uint32_t)n);
		if (!bass_smp_setup(s, &c->now.samples[n - 1], bp->en.b, bp->bs->flags, edge ? edge->ov : NULL,
		    edge ? edge->count : 0))
			continue;
		s->win = tabby_song_mem_alloc(bp->mem, s->win_bytes);
		if (!s->win)
			return -1;
		bass_smp_window(s, bp->en.b, edge ? edge->ov : NULL, edge ? edge->count : 0);
	}
	for (n = 1; n <= r->nsamples; n++) {
		const int from = n > r->nsmp ? c->moved ? 0 : n : (int)tabby_old_number(c, (uint32_t)n);
		struct tabby_bass_sample info;
		const int same = n > r->nsmp || !(c->what[n - 1] & TABBY_EDIT_CHANGED)
			|| (from && !c->now.samples[n - 1].edited);

		/* the record a file's own sample has can come from more than its fields */
		if (from && from <= old->nsamples && same) {
			r->samples[n] = old->samples[from];
		} else if (n <= r->nsmp) {
			tabby_bass_sample_record(kind, ruleset, &c->now.samples[n - 1], &info);
			bass_copy_sample(&info, &r->samples[n]);
		}
	}
	return 0;
}

static int records_prepare(struct bass_player *bp, int i, const struct tabby_song_change *change)
{
	const struct tabby_bank_change *c = change->bank;
	struct bass_edit_records *er = &bp->edit->records[i];
	const tabby_song_instruments *insset;
	struct bass_records old, *r = &er->r;
	struct tabby_bass_kind kind;
	int n, set;

	get_records(bp, i, &old);
	set = change->set && change->set->insset == old.ins;
	r->nsamples = old.nsamples;
	bass_player_kind(bp, &kind);
	if (c && old.bank == c->bank && old.smp && samples_prepare(bp, er, &old, &kind, c) < 0)
		return -1;
	/* an instrument's map leaves out the samples past the count */
	if (!old.instruments || (!set && r->nsamples == old.nsamples))
		return 0;
	insset = set ? &change->set->now : old.ins;
	er->instruments = 1;
	r->ninstruments = set ? (int)tabby_bass_instrument_count(&kind, insset, (uint32_t)old.ninstruments)
		: old.ninstruments;
	r->instruments_bytes = ((size_t)r->ninstruments + 1) * sizeof(*r->instruments);
	r->instruments = tabby_song_mem_zalloc(bp->mem, r->instruments_bytes);
	if (!r->instruments)
		return -1;
	for (n = 1; n <= r->ninstruments; n++) {
		struct tabby_bass_instrument ins;

		if (tabby_bass_instrument_record(&kind, insset, (uint32_t)n, (uint32_t)r->nsamples, &ins))
			bass_copy_instrument(&ins, &r->instruments[n]);
	}
	return 0;
}

/* Frees the new records, or after the commit the old ones, but for the windows the
 * others have */
static void records_free(struct bass_player *bp, struct bass_edit_records *er, int done)
{
	struct bass_records *r = &er->r;
	int n;

	for (n = 1; r->smp && er->made && er->taken && n <= r->nsmp; n++)
		if (r->smp[n].win && (done ? !er->taken[n] : er->made[n]))
			tabby_song_mem_free(bp->mem, r->smp[n].win, r->smp[n].win_bytes);
	if (r->smp)
		tabby_song_mem_free(bp->mem, r->smp, r->smp_bytes);
	if (r->samples)
		tabby_song_mem_free(bp->mem, r->samples, r->samples_bytes);
	if (r->instruments)
		tabby_song_mem_free(bp->mem, r->instruments, r->instruments_bytes);
	if (er->made)
		tabby_song_mem_free(bp->mem, er->made, er->made_bytes);
	if (er->taken)
		tabby_song_mem_free(bp->mem, er->taken, er->taken_bytes);
	memset(er, 0, sizeof(*er));
}

static struct bass_chan *any_voice(struct bass_player *bp, int c)
{
	return c < 64 ? &bp->ch[c] : &bp->bg[c - 64];
}

void bass_player_leave(struct bass_player *bp, const struct tabby_song_change *edit)
{
	const struct tabby_bank_change *change = edit->bank;
	struct bass_records old;
	int i, c;

	for (i = 0; i < 2; i++) {
		const struct bass_edit_records *er = &bp->edit->records[i];

		if (!er->samples && !er->instruments)
			continue;
		get_records(bp, i, &old);
		for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
			struct bass_chan *ch = any_voice(bp, c);
			int n, to;

			if (edit->set && edit->set->insset == old.ins && ch->v.on
			    && in_block(ch->voice_ip, old.instruments, old.instruments_bytes)
			    && tabby_instrument_gone(edit->set, (uint32_t)(ch->voice_ip - old.instruments)))
				bass_voice_stop(&bp->en, ch, 1);
			if (!er->samples || !in_block(ch->v.smp, old.smp, old.smp_bytes))
				continue;
			n = (int)(ch->v.smp - old.smp);
			to = (int)tabby_new_number(change, (uint32_t)n);
			if (to && to <= er->r.nsmp && er->r.smp[to].length
			    && (!ch->v.on || tabby_voice_goes_on(change, (uint32_t)n, (int32_t)ch->v.pos, !ch->keyon)))
				continue;
			if (ch->v.on)
				bass_voice_stop(&bp->en, ch, 1);
			ch->v.smp = NULL;
		}
	}
}

void bass_player_let_go(struct bass_player *bp, const struct tabby_let_go *g)
{
	int i, c, n;

	for (i = 0; i < 2; i++) {
		struct bass_records r;

		get_records(bp, i, &r);
		if (r.bank != g->bank || !r.smp)
			continue;
		for (c = 0; g->stop && c < 64 + MAX_BG_VOICES; c++) {
			struct bass_chan *ch = any_voice(bp, c);

			if (ch->v.on && in_block(ch->v.smp, r.smp, r.smp_bytes) && (!g->n || ch->v.smp == &r.smp[g->n]))
				bass_voice_stop(&bp->en, ch, 1);
		}
		for (n = 1; n <= r.nsmp; n++)
			if (tabby_lets_go(g, (uint32_t)n))
				r.smp[n].data = NULL;
		if (!bp->edit || !g->edit || !bp->edit->records[i].samples)
			continue;
		r = bp->edit->records[i].r;
		for (n = 1; n <= r.nsmp; n++)
			if (tabby_edit_lets_go(g, (uint32_t)n))
				r.smp[n].data = NULL;
	}
}

/* The number of what was instrument n of a set. One of none, 0, stays in place. */
static uint32_t new_instrument(const struct tabby_set_change *c, const tabby_song_instruments *set, ptrdiff_t n)
{
	return c && c->insset == set ? tabby_new_instrument(c, (uint32_t)n) : (uint32_t)n;
}

/* Finishes the new records of samples whose points the host lent */
static void lent_samples(struct bass_player *bp, struct bass_records *r, const struct tabby_bank_change *c)
{
	int n;

	for (n = 1; n <= r->nsmp; n++) {
		struct bass_smp *s = &r->smp[n];
		int16_t *const win = s->win;
		const struct tabby_edge_bass *edge;

		if (!(c->what[n - 1] & TABBY_EDIT_LENT) || !win)
			continue;
		edge = tabby_song_edge_bass(&c->now, (uint32_t)n);
		bass_smp_setup(s, &c->now.samples[n - 1], bp->en.b, bp->bs->flags, edge->ov, edge->count);
		/* it has room for the longest window */
		s->win = win;
		s->win_bytes = BASS_WINDOW_BYTES;
		bass_smp_window(s, bp->en.b, edge->ov, edge->count);
	}
}

/* Puts the new records in, and moves every voice and channel over to them */
static void records_commit(struct bass_player *bp, int i, const struct tabby_song_change *edit)
{
	const struct tabby_bank_change *change = edit->bank;
	struct bass_edit_records *er = &bp->edit->records[i];
	struct bass_records old, *r = &er->r;
	int c;

	get_records(bp, i, &old);
	if (er->samples) {
		lent_samples(bp, r, change);
	} else {
		r->samples = old.samples;
		r->nsamples = old.nsamples;
		r->samples_bytes = old.samples_bytes;
		r->smp = old.smp;
		r->nsmp = old.nsmp;
		r->smp_bytes = old.smp_bytes;
	}
	if (!er->instruments) {
		r->instruments = old.instruments;
		r->ninstruments = old.ninstruments;
		r->instruments_bytes = old.instruments_bytes;
	}
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = any_voice(bp, c);
		int what = 0, stereo = 0, was = 64, now = 64, on = 0, from, n;

		if (er->samples && in_block(ch->v.smp, old.smp, old.smp_bytes)) {
			on = 1;
			n = (int)tabby_new_number(change, (uint32_t)(ch->v.smp - old.smp));
			if (n)
				what = change->what[n - 1] & ~TABBY_EDIT_GLOBAL_VOLUME;
			stereo = ch->v.smp->stereo;
			ch->v.smp = &r->smp[n];
		}
		if (er->samples) {
			ch->slid_smp = (int)tabby_new_number(change, (uint32_t)ch->slid_smp);
			ch->off_smp = (int)tabby_new_number(change, (uint32_t)ch->off_smp);
			from = ch->sgv_smp;
			ch->sgv_smp = (int)tabby_new_number(change, (uint32_t)from);
			/* an MO3 has records for samples past its bank's end, and those don't change */
			if (ch->sgv_smp && from <= old.nsamples && ch->sgv_smp <= r->nsamples
			    && (uint32_t)ch->sgv_smp <= change->now.count) {
				what |= change->what[ch->sgv_smp - 1] & TABBY_EDIT_GLOBAL_VOLUME;
				was = old.samples[from].global_volume;
				now = r->samples[ch->sgv_smp].global_volume;
			}
		}
		if (er->samples && in_block(ch->si, old.samples, old.samples_bytes)) {
			on = 1;
			n = (int)tabby_new_number(change, (uint32_t)(ch->si - old.samples));
			ch->si = n && n <= r->nsamples ? &r->samples[n] : NULL;
			/* an XM, MOD or MTM's cells take the last note's sample from there */
			if (!ch->si)
				ch->has_sample = 0;
		}
		if (on)
			ch->smpnum = (int)tabby_new_number(change, (uint32_t)ch->smpnum);
		if (ch->v.on && what)
			bass_voice_follow(&bp->en, ch, what, was, now, stereo);
		if (!er->instruments)
			continue;
		if (in_block(ch->ip, old.instruments, old.instruments_bytes)) {
			const struct bass_instrument *from = ch->ip;

			n = (int)new_instrument(edit->set, old.ins, from - old.instruments);
			ch->ip = n && n <= r->ninstruments ? &r->instruments[n] : NULL;
			if (edit->set && edit->set->moved)
				ch->ip_was = n;
			/* an XM's envelopes go on in the next note, so they follow in silence too */
			if ((ch->v.on || is_xm(&bp->en)) && ch->ip)
				bass_voice_follow_instrument(&bp->en, ch, from);
		}
		if (in_block(ch->av_ip, old.instruments, old.instruments_bytes)) {
			const struct bass_instrument *from = ch->av_ip;

			n = (int)new_instrument(edit->set, old.ins, from - old.instruments);
			ch->av_ip = n && n <= r->ninstruments ? &r->instruments[n] : NULL;
			if (ch->av_ip)
				bass_voice_follow_autovibrato(ch, from);
		}
		if (in_block(ch->fade_ip, old.instruments, old.instruments_bytes)) {
			n = (int)new_instrument(edit->set, old.ins, ch->fade_ip - old.instruments);
			ch->fade_ip = n && n <= r->ninstruments ? &r->instruments[n] : NULL;
		}
		if (in_block(ch->voice_ip, old.instruments, old.instruments_bytes)) {
			n = (int)new_instrument(edit->set, old.ins, ch->voice_ip - old.instruments);
			if (edit->set && edit->set->moved)
				ch->voice_ins = ch->voice_was = n;
			ch->voice_ip = n && n <= r->ninstruments ? &r->instruments[n] : NULL;
		}
	}
	put_records(bp, i, r);
	/* what was replaced, for the end of the edit */
	if (!er->instruments)
		old.instruments = NULL;
	if (!er->samples) {
		old.samples = NULL;
		old.smp = NULL;
	}
	*r = old;
}

/* In a sample-mode song the channels' instrument numbers are samples, and so are those
 * of a note from outside that names one */
static void follow_samples(struct bass_player *bp, const struct tabby_bank_change *change)
{
	const int numbers = change->renumbered && !ins_mode(&bp->en);
	int c;

	for (c = 0; c < 64; c++) {
		struct bass_chan *ch = &bp->ch[c];
		struct bass_live *lv = &bp->live[c];

		if (numbers) {
			ch->ins = (int)tabby_new_number(change, (uint32_t)ch->ins);
			ch->ignored = (int)tabby_new_number(change, (uint32_t)ch->ignored);
			ch->cell.instr = (uint16_t)tabby_new_number(change, ch->cell.instr);
		}
		if (numbers || lv->direct)
			lv->cell.instr = (uint16_t)tabby_new_number(change, lv->cell.instr);
		lv->sample = (int)tabby_new_number(change, (uint32_t)lv->sample);
	}
	bp->last_row.valid = 0;
}

static void follow_instruments(struct bass_player *bp, const struct tabby_set_change *change)
{
	const struct bass_records *before = &bp->rec_old;
	int c;

	/* what still has its instrument in another set, from before a rebind, goes by the cells too */
	for (c = 0; before->ins != change->insset && c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = any_voice(bp, c);

		if (in_block(ch->ip, before->instruments, before->instruments_bytes))
			ch->ip_was = (int)tabby_new_instrument(change, (uint32_t)ch->ip_was);
		if (in_block(ch->voice_ip, before->instruments, before->instruments_bytes)) {
			ch->voice_was = (int)tabby_new_instrument(change, (uint32_t)ch->voice_was);
			ch->voice_ins = (int)tabby_new_instrument(change, (uint32_t)ch->voice_ins);
		}
	}
	for (c = 0; c < 64; c++) {
		struct bass_chan *ch = &bp->ch[c];
		struct bass_live *lv = &bp->live[c];

		ch->ins = (int)tabby_new_instrument(change, (uint32_t)ch->ins);
		ch->ignored = (int)tabby_new_instrument(change, (uint32_t)ch->ignored);
		ch->cell.instr = (uint16_t)tabby_new_instrument(change, ch->cell.instr);
		if (!lv->direct)
			lv->cell.instr = (uint16_t)tabby_new_instrument(change, lv->cell.instr);
	}
	bp->last_row.valid = 0;
}

int bass_player_edit_prepare(struct bass_player *bp, const struct tabby_song_change *change, int own)
{
	struct bass_edit *ed = tabby_song_mem_zalloc(bp->mem, sizeof(*ed));
	const uint8_t *changed = change->changed;
	uint8_t all[TABBY_CHANGED_BYTES];
	struct pair pair;

	if (!ed)
		return TABBY_SONG_ERR_NOMEM;
	bp->edit = ed;
	if (records_prepare(bp, 0, change) < 0 || records_prepare(bp, 1, change) < 0) {
		bass_player_edit_finish(bp);
		return TABBY_SONG_ERR_NOMEM;
	}
	if (!own)
		return TABBY_SONG_OK;
	/* an S3M's channel settings decide which cells make a channel used */
	if (change->settings && change->now->profile.format == TABBY_SONG_FORMAT_S3M) {
		memset(all, 0xFF, sizeof(all));
		changed = all;
	}
	if (bass_song_update_build(&ed->song, bp->bs, change->now, bp->ruleset, changed, bp->mem) != 0) {
		bass_player_edit_finish(bp);
		return TABBY_SONG_ERR_NOMEM;
	}
	ed->own = 1;
	ed->orders = change->orders;
	ed->follow = change->orders && change->position == TABBY_FOLLOW_MUSIC;
	pair.old = bp->bs;
	pair.now = &ed->song;
	tabby_match_orders((uint32_t)bp->bs->norders, (uint32_t)ed->song.m.order_count, alike, &pair, ed->map);
	return TABBY_SONG_OK;
}

int bass_player_edit_orders(const struct bass_player *bp)
{
	return bp->edit->song.m.order_count;
}

int bass_player_edit_rows(const struct bass_player *bp, int order)
{
	const struct bass_song_update *u = &bp->edit->song;
	return u->rows[order_pattern(&u->m, order)];
}

static int moved(const struct bass_player *bp, int order)
{
	return order >= 0 && order < bp->bs->norders && bp->edit->map[order] >= 0 ? bp->edit->map[order] : order;
}

/* Every order number playback holds, for the orders as they were */
static void follow_music(struct bass_player *bp)
{
	const int from = bp->order;
	int i;

	bp->order = moved(bp, from);
	if (bp->jump_pending & (1 | 8))
		bp->next_order = moved(bp, bp->next_order);
	else if (bp->jump_pending)
		bp->next_order += bp->order - from;     /* a break or a pattern loop counts from the order */
	bp->start_order = moved(bp, bp->start_order);
	bp->queued = moved(bp, bp->queued);
	for (i = 0; i < 64; i++)
		bp->ch[i].e6x_order = moved(bp, bp->ch[i].e6x_order);
	for (i = 0; i < bp->nhist; i++)
		bp->hist[i].order = moved(bp, bp->hist[i].order);
}

/* Works out the samples' tuning again, for a song that has the other kind of slides now */
static void retune(struct bass_player *bp)
{
	const int ruleset = bp->en.b & BASS_B_PITCH_1X ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20;
	struct tabby_bass_kind kind;
	int i, n;

	bass_player_kind(bp, &kind);
	for (i = 0; i < 2; i++) {
		struct bass_records r;

		get_records(bp, i, &r);
		for (n = 1; r.samples && n <= r.nsamples && n <= (int)tabby_song_bank_count(r.bank); n++) {
			struct tabby_bass_sample info;

			tabby_bass_sample_record(&kind, ruleset, tabby_song_bank_sample(r.bank, (uint32_t)n), &info);
			r.samples[n].tune = (uint32_t)info.tune;
		}
	}
}

/* Before an edit's song part goes in: what stops with it, and what stays until a row */
static void leave_settings(struct bass_player *bp, const struct tabby_bass_song *now, const struct tabby_settings_change *c)
{
	const uint32_t units = BASS_FMT_LINEAR | BASS_FMT_INSTRUMENTS;
	int i;

	for (i = 0; i < 64 + MAX_BG_VOICES; i++) {
		struct bass_chan *ch = any_voice(bp, i);
		const int channel = ch->master >= 0 ? ch->master : i;
		const int muted = channel < 64 && now->dropped[channel] && !bp->bs->model.dropped[channel];

		if (ch->v.on && (muted || ((bp->bs->flags ^ now->flags) & units)))
			bass_voice_stop(&bp->en, ch, 1);
		/* an envelope command goes by the channel's instrument */
		if (bp->bs->flags & ~now->flags & BASS_FMT_INSTRUMENTS)
			ch->ip = ch->av_ip = ch->fade_ip = NULL;
		/* a note that waits for its delay */
		if (muted && i < 64)
			ch->cell.note = ch->cell.instr = 0;
	}
	if (!bp->held && (c->macros || ((bp->bs->flags ^ now->flags) & ROW_FLAGS))) {
		bp->held = 1;
		bp->held_flags = bp->bs->flags;
		memcpy(bp->held_sfx, bp->bs->sfx_macro, sizeof(bp->held_sfx));
		memcpy(bp->held_zxx, bp->bs->zxx_macro, sizeof(bp->held_zxx));
	}
	bp->new_level |= bp->bs->level != now->level;
}

/* After it: a playing channel takes its edited volume and pan */
static void follow_channels(struct bass_player *bp, const struct tabby_settings_change *c)
{
	int i;

	for (i = 0; i < 64; i++) {
		const struct tabby_song_channel *was = &c->channels_were[i], *now = &c->channels[i];
		struct bass_chan *ch = &bp->ch[i];

		if (was->volume != now->volume)
			ch->chvol = bp->bs->chn_vol[i];
		if (was->pan == now->pan && !((was->flags ^ now->flags) & TABBY_CHANNEL_SURROUND))
			continue;
		bass_chan_pan(&bp->en, ch, bp->bs->chn_pan[i]);
	}
}

void bass_player_edit_commit(struct bass_player *bp, const struct tabby_song_change *change)
{
	struct bass_edit *ed = bp->edit;
	const int extra = is_extra(&bp->bs->model, bp->pattern);
	uint32_t flags;
	int i;

	if (!ed)
		return;
	for (i = 0; i < 2; i++)
		if (ed->records[i].samples || ed->records[i].instruments)
			records_commit(bp, i, change);
	if (change->bank && change->bank->moved && change->old == bp->seq)
		follow_samples(bp, change->bank);
	if (change->set && change->set->moved && change->set->renumbered && change->old == bp->seq && ins_mode(&bp->en))
		follow_instruments(bp, change->set);
	ed->done = 1;
	take_song(bp);
	if (!ed->own)
		return;
	if (ed->follow)
		follow_music(bp);
	flags = bp->bs->flags;
	if (change->settings)
		leave_settings(bp, &ed->song.m, change->settings);
	bass_song_update_swap(&ed->song, bp->bs);
	take_song(bp);
	if ((flags ^ bp->bs->flags) & BASS_FMT_LINEAR) {
		retune(bp);
		for (i = 0; i < 64; i++)
			bass_voice_new_slides(&bp->en, &bp->ch[i]);
	}
	if (change->settings)
		follow_channels(bp, change->settings);
	bp->last_row.valid = 0;
	/* the pattern the song didn't have may be there now */
	if (extra && bp->mode == TABBY_MODE_SONG)
		bp->pattern = ed->orders || bp->order < 0 ? bp->bs->npatterns - 1 : order_pattern(&bp->bs->model, bp->order);
	/* a player that hasn't played anything yet starts on the new song */
	if (bp->fresh) {
		const int queued = bp->queued;

		if (bass_player_play(bp, bp->start_order, bp->start_row) < 0)
			nowhere(bp);
		take_gain(bp);
		bp->queued = queued;
		update_steered(bp);
	}
}

void bass_player_edit_finish(struct bass_player *bp)
{
	int i;

	if (!bp->edit)
		return;
	for (i = 0; i < 2; i++)
		records_free(bp, &bp->edit->records[i], bp->edit->done);
	bass_song_update_free(&bp->edit->song, bp->mem);
	tabby_song_mem_free(bp->mem, bp->edit, sizeof(*bp->edit));
	bp->edit = NULL;
}

struct bass_player *bass_player_create(const tabby_song_sequence *q, int ruleset, uint32_t behavior,
	unsigned rate, unsigned max_rate, struct tabby_song_mem *mem, int *err)
{
	struct bass_player *bp;
	struct bass_records r;
	int e;

	*err = 0;
	bp = tabby_song_mem_zalloc(mem, sizeof(*bp));
	if (!bp) {
		*err = TABBY_SONG_ERR_NOMEM;
		return NULL;
	}
	bp->mem = mem;
	bp->seq = q;
	bp->bank = tabby_song_sequence_bank(q);
	bp->en.b = behavior;
	bp->ruleset = ruleset;
	bp->amp = 50;
	bp->en.chans = 2;
	bp->en.rng = 1;
	bp->loops = 0;
	bp->queued = -1;
	e = bass_song_build(&bp->song, q, ruleset, mem);
	if (e != 0) {
		tabby_song_mem_free(mem, bp, sizeof(*bp));
		*err = e == TABBY_SONG_ERR_NOMEM ? e : TABBY_PLAYER_ERR_CONTENT;
		return NULL;
	}
	bp->bs = &bp->song;
	take_song(bp);
	bass_build_pantab(bp->en.pantab, 50);
	bp->en.bg = bp->bg;
	bp->en.nbg = MAX_BG_VOICES;
	memset(&r, 0, sizeof(r));
	if (prepare_samples(bp, bp->bank, &r) < 0 || acc_setup(bp, rate, max_rate) < 0) {
		bp->smp = r.smp;
		bp->nsmp = r.nsmp;
		bp->smp_bytes = r.smp_bytes;
		bass_player_destroy(bp);
		*err = TABBY_SONG_ERR_NOMEM;
		return NULL;
	}
	bp->smp = r.smp;
	bp->nsmp = r.nsmp;
	bp->smp_bytes = r.smp_bytes;
	bp->rec_bank = tabby_song_sequence_bank(q);
	bp->rec_ins = tabby_song_sequence_instruments(q);
	if (bp->rec_bank)
		tabby_song_bank_retain(bp->rec_bank);
	if (bp->rec_ins)
		tabby_song_instruments_retain(bp->rec_ins);
	bp->gain_nch = bp->bs->nch;
	apply_flags(bp);
	if (bass_player_start(bp, 0, 0) < 0 && looks_for_order(bp))
		nowhere(bp);
	bp->fresh = 1;
	return bp;
}

void bass_player_set_channels(struct bass_player *bp, int channels)
{
	bp->en.chans = channels == 1 ? 1 : 2;
	bp->en.acc_frames = bp->en.acc_values / bp->en.chans;
	bass_set_piece(&bp->en);
	mixer_reset(bp);
}

void bass_player_set_seed(struct bass_player *bp, uint32_t seed)
{
	bp->en.rng = seed;
}

void bass_player_destroy(struct bass_player *bp)
{
	struct tabby_song_mem *mem;

	if (!bp)
		return;
	mem = bp->mem;
	bass_player_edit_finish(bp);
	free_old_records(bp);
	free_samples(bp, bp->smp, bp->nsmp, bp->smp_bytes);
	bass_song_release(&bp->song, mem);
	acc_free(bp);
	tabby_song_bank_release(bp->rec_bank);
	tabby_song_instruments_release(bp->rec_ins);
	tabby_song_mem_free(mem, bp, sizeof(*bp));
}
