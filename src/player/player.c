/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The common player interface (tabby/player.h): options, the rule-set
 * check, the dispatch to each rule set's player, mute and solo, events, and
 * the play-through seek's driver. */

#include <stddef.h>
#include <string.h>

#include "tabby/config.h"
#include "tabby/player.h"
#include "song/song-internal.h"
#include "player/player-internal.h"
#include "player/bass/bass.h"
#include "player/it/it.h"
#ifndef TABBY_PLAYER_NO_EVENTS
# include "sfx/sfx-internal.h"
#endif

/* The play-through seek mixes in calls of this many frames
 * (SPEC-player-bass 6.7), and gives up after this many ticks. */
#define SEEK_CALL 512
#define SEEK_TICKS (1L << 18)

/* The play-through seek's row-visit record: a bit per order and row, order
 * o's rows starting at bit at[o] */
struct visits {
	uint32_t *at;
	uint8_t *bits;
	size_t at_bytes, bits_bytes;
	int orders;
};

struct tabby_player {
	struct tabby_song_user user;   /* for edits */
	struct tabby_song_link on_seq, on_bank[2], on_insset[2];
	struct tabby_song_mem mem;
	tabby_song_sequence *seq;
	int ruleset;
	struct tabby_player_options opt;
	struct bass_player *bass;
	struct it_player *it;
	struct tabby_player_follower *followers;   /* preview pools */
	struct tabby_played played, edited_played;
	uint64_t mute, solo;
	struct visits visits;
	struct visits edited;      /* an open edit's, or after its commit the one it replaced */
#if TABBY_CHECK_BORROWED
	struct tabby_points_check check;
#endif
};

void tabby_player_post(tabby_event_ring *ring, uint32_t type, int order, int row, uint32_t frame, uint64_t at)
{
#ifndef TABBY_PLAYER_NO_EVENTS
	if (ring)
		tabby_event_post(ring, type, (uint32_t)order, (uint32_t)row, frame, at);
#else
	(void)ring; (void)type; (void)order; (void)row; (void)frame; (void)at;
#endif
}

void tabby_player_options_default(struct tabby_player_options *opt)
{
	if (!opt)
		return;
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->ruleset = TABBY_SONG_RULES_DEFAULT;
	opt->rate = 48000;
	opt->channels = 2;
	opt->seed = 1;
	opt->amplify = 50;
	opt->playthrough = TABBY_PLAYTHROUGH_DEFAULT;
	opt->interpolation = TABBY_INTERP_LINEAR;
	opt->ramping = 1;
	opt->surround = 1;
	opt->seek_declick = 1;
	opt->seek_mix_ms = 1000;
}

/* the caller's options over the defaults, for the fields its size covers */
static void read_options(const struct tabby_player_options *in, struct tabby_player_options *out)
{
	tabby_player_options_default(out);
	if (in) {
		const size_t n = in->size < sizeof(*out) ? in->size : sizeof(*out);
		memcpy(out, in, n);
		out->size = sizeof(*out);
	}
}

static int is_bass(int ruleset)
{
	return ruleset == TABBY_SONG_RULES_BASS20 || ruleset == TABBY_SONG_RULES_BASS18;
}

static int in_build(int ruleset)
{
	switch (ruleset) {
	case TABBY_SONG_RULES_IT:
		return TABBY_HAS_RULESET(TABBY_RS_IT);
	case TABBY_SONG_RULES_BASS20:
		return TABBY_HAS_RULESET(TABBY_RS_BASS20);
	case TABBY_SONG_RULES_BASS18:
		return TABBY_HAS_RULESET(TABBY_RS_BASS18);
	default:
		return 0;
	}
}

static uint32_t bass_flags(int ruleset, uint32_t flags)
{
	if (flags)
		return flags;
	return ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20;
}

/* The import decided the S3M channel rule and MO3's Vorbis rounding. A flag
 * set other than the rule set's preset may not ask for the other value. */
static int bass_flags_ok(const tabby_song_sequence *q, int ruleset, uint32_t flags)
{
	const struct tabby_song_profile *pr = &q->profile;

	if (flags == bass_flags(ruleset, 0))
		return 1;
	if (pr->s3m_rule && !(flags & BASS_B_S3M_1X) != (pr->s3m_rule != TABBY_SONG_S3MRULE_1X))
		return 0;
	if (pr->mo3_vorbis && !(flags & BASS_B_VORBIS_RNE) != (pr->mo3_vorbis != TABBY_SONG_MO3VORBIS_RNE))
		return 0;
	return 1;
}

static int options_ok(const struct tabby_player_options *o)
{
#ifdef TABBY_PLAYER_NO_EVENTS
	if (o->events)
		return 0;
#endif
	return o->rate >= 4000 && o->rate <= 192000 && (!o->max_rate || (o->rate <= o->max_rate && o->max_rate <= 192000))
		&& (o->channels == 1 || o->channels == 2) && o->loops >= -1
		&& o->interpolation >= TABBY_INTERP_NEAREST && o->interpolation <= TABBY_INTERP_GAUSSIAN;
}

static void played_free(tabby_player *p, struct tabby_played *r)
{
	int k;

	for (k = 0; k < 2; k++)
		if (r->bits[k])
			tabby_song_mem_free(&p->mem, r->bits[k], r->bytes[k]);
	memset(r, 0, sizeof(*r));
}

/* Gets what p's record needs for so many samples and instruments: the counts, and new
 * arrays only where p's have no room, or for a kind whose bit moved has */
static int played_make(tabby_player *p, struct tabby_played *r, uint32_t samples, uint32_t instruments, int moved)
{
	int k;

	memset(r, 0, sizeof(*r));
	r->count[TABBY_PLAYED_SAMPLES] = samples;
	r->count[TABBY_PLAYED_INSTRUMENTS] = instruments;
	for (k = 0; k < 2; k++) {
		const size_t bytes = ((size_t)r->count[k] + 7) / 8 + !r->count[k];

		if (p->played.bits[k] && bytes <= p->played.bytes[k] && !(moved & 1 << k))
			continue;
		r->bits[k] = tabby_song_mem_zalloc(&p->mem, bytes);
		r->bytes[k] = bytes;
		if (!r->bits[k]) {
			played_free(p, r);
			return -1;
		}
	}
	return 0;
}

/* For the bank and instrument set bound now */
static int played_prepare(tabby_player *p, struct tabby_played *r)
{
	return played_make(p, r, tabby_song_bank_count(tabby_song_sequence_bank(p->seq)),
		tabby_song_instruments_count(tabby_song_sequence_instruments(p->seq)), 0);
}

/* Puts that in place, keeping the bits of numbers that are still there, or giving them to
 * the numbers an edit moved them to. r has the arrays it replaced afterwards, to free. */
static void played_swap(tabby_player *p, struct tabby_played *r, const struct tabby_song_change *change)
{
	struct tabby_played *d = &p->played;
	uint32_t n;
	int k;

	for (k = 0; k < 2; k++) {
		const uint32_t *moved = !change ? NULL : k == TABBY_PLAYED_SAMPLES ? change->bank ? change->bank->moved : NULL
			: change->set ? change->set->moved : NULL;
		uint8_t *const old = d->bits[k];
		const size_t bytes = d->bytes[k];
		const uint32_t had = d->count[k];

		if (r->bits[k]) {
			if (old && !moved)
				memcpy(r->bits[k], old, bytes);
			d->bits[k] = r->bits[k];
			d->bytes[k] = r->bytes[k];
			r->bits[k] = old;
			r->bytes[k] = bytes;
		}
		d->count[k] = r->count[k];
		/* the new array of a move is empty, and it always has one */
		for (n = 1; moved && n <= had; n++)
			if ((old[(n - 1) >> 3] >> ((n - 1) & 7)) & 1)
				tabby_played_mark(d, k, moved[n - 1]);
		for (n = r->count[k]; !moved && n < had; n++)
			d->bits[k][n >> 3] &= (uint8_t)~(1u << (n & 7));
	}
}

static void played_commit(tabby_player *p, struct tabby_played *r)
{
	played_swap(p, r, NULL);
	played_free(p, r);
}

/* Has the engine record the notes it starts, or stops it with on 0 */
static void record_played(tabby_player *p, int on)
{
	struct tabby_played *r = on ? &p->played : NULL;

	if (p->it)
		p->it->en.played = r;
	else
		bass_player_set_played(p->bass, r);
}

static void mark_sounding(tabby_player *p)
{
	if (p->it)
		it_player_mark_sounding(p->it);
	else
		bass_player_mark_sounding(p->bass);
}

static void visits_free(struct tabby_player *p, struct visits *v)
{
	if (v->at)
		tabby_song_mem_free(&p->mem, v->at, v->at_bytes);
	if (v->bits)
		tabby_song_mem_free(&p->mem, v->bits, v->bits_bytes);
	memset(v, 0, sizeof(*v));
}

/* A row-visit record for count orders of rows(order) rows each */
static int visits_alloc(struct tabby_player *p, struct visits *v, int count,
	int (*rows)(const struct bass_player *bp, int order))
{
	uint32_t bits = 0;
	int o;

	v->orders = count;
	v->at_bytes = ((size_t)count + 1) * sizeof(uint32_t);
	v->at = tabby_song_mem_alloc(&p->mem, v->at_bytes);
	if (!v->at)
		return -1;
	for (o = 0; o < count; o++) {
		v->at[o] = bits;
		bits += (uint32_t)rows(p->bass, o);
	}
	v->at[count] = bits;
	v->bits_bytes = bits / 8 + 1;
	v->bits = tabby_song_mem_alloc(&p->mem, v->bits_bytes);
	if (!v->bits) {
		visits_free(p, v);
		return -1;
	}
	return 0;
}

/* Marks a row as played; 1 if it already was. Rows past what the record
 * was sized for count as never played. */
static int visit_mark(tabby_player *p, int order, int row)
{
	const struct visits *v = &p->visits;
	uint32_t bit;
	int was;

	if (order < 0 || order >= v->orders || row < 0 || (uint32_t)row >= v->at[order + 1] - v->at[order])
		return 0;
	bit = v->at[order] + (uint32_t)row;
	was = (v->bits[bit >> 3] >> (bit & 7)) & 1;
	v->bits[bit >> 3] |= (uint8_t)(1u << (bit & 7));
	return was;
}

/* The play-through seek (SPEC-player 4.2): restart at (0, 0), then run the
 * sequencer a tick at a time, mixing each tick into nothing in 512-frame
 * calls, until the target row starts. It stops when the song goes in
 * circles, which it can only do at a row that the row-visit record says has
 * played; so does the song's end and the tick limit. If no pass reaches the
 * target, the seek starts there as the reset mode does. The loop count is
 * what it was before the seek. */
static int playthrough(tabby_player *p, int order, int row)
{
	struct bass_player *bp = p->bass;
	const int loops = bass_player_loops(bp), locked = bass_player_locked(bp);
	struct tabby_seek_step st;
	int call_left = SEEK_CALL;
	long ticks;

	if (bass_player_resolve(bp, &order, &row) < 0)
		return TABBY_PLAYER_ERR_POSITION;
	bass_player_lock_order(bp, 0);
	memset(p->visits.bits, 0, p->visits.bits_bytes);
	if (bass_player_start(bp, 0, 0) == 0) {
		for (ticks = 0; ticks < SEEK_TICKS; ticks++) {
			bass_player_step(bp, &st);
			if (st.ended)
				break;
			if (st.row_started) {
				if (st.order == order && st.row == row) {
					bass_player_set_loops(bp, loops);
					bass_player_lock_order(bp, locked);
					bass_player_seek_done(bp);
					return TABBY_PLAYER_OK;
				}
				if (visit_mark(p, st.order, st.row) && bass_player_circles(bp))
					break;
			}
			bass_player_advance(bp, &call_left, SEEK_CALL);
		}
	}
	bass_player_set_loops(bp, loops);
	bass_player_lock_order(bp, locked);
	return bass_player_start(bp, order, row) < 0 ? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_SEEK_UNREACHED;
}

/* ------------------------------------------------------------------------ */
/* Edits (SPEC-edit 2.3, 2.4) */

void tabby_match_orders(uint32_t old_count, uint32_t new_count,
	int (*alike)(const void *ctx, uint32_t old_order, uint32_t new_order), const void *ctx, int *map)
{
	const uint32_t least = old_count < new_count ? old_count : new_count;
	uint32_t a = 0, b = 0, o;

	while (a < least && alike(ctx, a, a))
		a++;
	while (b < least - a && alike(ctx, old_count - 1 - b, new_count - 1 - b))
		b++;
	for (o = 0; o < old_count; o++)
		map[o] = o < a ? (int)o : o >= old_count - b ? (int)(o + new_count - old_count) : -1;
}

static tabby_player *player_of(struct tabby_song_user *u)
{
	return (tabby_player *)(void *)((char *)u - offsetof(struct tabby_player, user));
}

static void edit_finish(struct tabby_song_user *u)
{
	tabby_player *p = player_of(u);

	played_free(p, &p->edited_played);
	if (p->it) {
		it_player_edit_finish(p->it);
		return;
	}
	bass_player_edit_finish(p->bass);
	visits_free(p, &p->edited);
}

static int edit_prepare(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	tabby_player *p = player_of(u);
	/* a player can be on the edit's bank or instrument set with another sequence, and a
	 * new identity alone changes nothing a player derives */
	const int path = change->old == p->seq && (change->patterns || change->orders
		|| (change->settings && change->settings->was.restart != change->settings->now.restart));

	/* the BASS player's song has the settings and channels in it too */
	const int own = path || (change->old == p->seq && change->settings);
	const int bank = change->bank && change->bank->bank == tabby_song_sequence_bank(p->seq);
	const int set = change->set && change->set->insset == tabby_song_sequence_instruments(p->seq);

	if ((bank || set) && played_make(p, &p->edited_played,
	    bank ? change->bank->now.count : tabby_song_bank_count(tabby_song_sequence_bank(p->seq)),
	    set ? change->set->now.count : tabby_song_instruments_count(tabby_song_sequence_instruments(p->seq)),
	    (bank && change->bank->moved) << TABBY_PLAYED_SAMPLES | (set && change->set->moved) << TABBY_PLAYED_INSTRUMENTS) < 0)
		return TABBY_SONG_ERR_NOMEM;
	if (p->it)
		return path ? it_player_edit_prepare(p->it, change) : TABBY_SONG_OK;
	if (!own && !change->bank && !change->set)
		return TABBY_SONG_OK;
	if (bass_player_edit_prepare(p->bass, change, own) != 0)
		return TABBY_SONG_ERR_NOMEM;
	if (path && p->visits.bits && visits_alloc(p, &p->edited, bass_player_edit_orders(p->bass), bass_player_edit_rows) < 0) {
		bass_player_edit_finish(p->bass);
		return TABBY_SONG_ERR_NOMEM;
	}
	return TABBY_SONG_OK;
}

static void edit_leave(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	tabby_player *p = player_of(u);

	if (!change->bank && !change->set)
		return;
	if (p->it)
		it_player_leave(p->it, change);
	else
		bass_player_leave(p->bass, change);
}

static void edit_commit(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	tabby_player *p = player_of(u);

	const int bank = change->bank && change->bank->bank == tabby_song_sequence_bank(p->seq);
	const int set = change->set && change->set->insset == tabby_song_sequence_instruments(p->seq);

	if (bank || set)
		played_swap(p, &p->edited_played, change);
	if (p->it) {
		if (change->bank)
			it_player_follow(p->it, change->bank, change->old == p->seq);
		if (change->set)
			it_player_follow_instruments(p->it, change->set, change->old == p->seq);
		it_player_edit_commit(p->it);
		if (change->settings && change->old == p->seq)
			it_player_follow_settings(p->it, change->settings);
		return;
	}
	bass_player_edit_commit(p->bass, change);
	if (p->visits.bits && p->edited.bits) {
		const struct visits old = p->visits;

		p->visits = p->edited;
		p->edited = old;
	}
}

static void points_go(struct tabby_song_user *u, const struct tabby_let_go *g)
{
	tabby_player *p = player_of(u);

	if (!p->it)
		bass_player_let_go(p->bass, g);
	else if (g->stop)
		it_player_let_go(p->it, g);
}

/* Frees a player that isn't on its sequence's list */
static void drop(tabby_player *p)
{
	struct tabby_song_mem mem;

	visits_free(p, &p->visits);
	visits_free(p, &p->edited);
	played_free(p, &p->played);
	if (p->it)
		it_player_destroy(p->it);
	else
		bass_player_destroy(p->bass);
	mem = p->mem;
	tabby_song_mem_free(&mem, p, sizeof(*p));
}

static void link_assets(tabby_player *p)
{
	struct tabby_player_assets a;
	int i;

	memset(&a, 0, sizeof(a));
	if (p->it)
		it_player_assets(p->it, &a);
	else
		bass_player_assets(p->bass, &a);
	for (i = 0; i < 2; i++) {
		if (a.bank[i])
			tabby_song_link_add(&a.bank[i]->users, &p->on_bank[i], &p->user);
		if (a.insset[i])
			tabby_song_link_add(&a.insset[i]->users, &p->on_insset[i], &p->user);
	}
#if TABBY_CHECK_BORROWED
	memset(&p->check, 0, sizeof(p->check));
#endif
}

static void unlink_assets(tabby_player *p)
{
	int i;

	for (i = 0; i < 2; i++) {
		tabby_song_link_remove(&p->on_bank[i]);
		tabby_song_link_remove(&p->on_insset[i]);
	}
}

/* Whether an edit is open on anything the player has */
static int being_edited(const tabby_player *p)
{
	struct tabby_player_assets a;
	int i, open = tabby_song_edit_open(p->seq);

	memset(&a, 0, sizeof(a));
	if (p->it)
		it_player_assets(p->it, &a);
	else
		bass_player_assets(p->bass, &a);
	for (i = 0; i < 2; i++)
		open |= (a.bank[i] && a.bank[i]->edit) || (a.insset[i] && a.insset[i]->edit);
	return open;
}

/* Puts a finished player on the sequence it plays */
static void join(tabby_player *p, tabby_song_sequence *sequence)
{
	p->user.prepare = edit_prepare;
	p->user.leave = edit_leave;
	p->user.commit = edit_commit;
	p->user.finish = edit_finish;
	p->user.let_go = points_go;
	tabby_song_link_add(&sequence->users, &p->on_seq, &p->user);
	link_assets(p);
	tabby_song_sequence_retain(sequence);
}

static int create_it(tabby_player **out, tabby_song_sequence *sequence, const struct tabby_player_options *o)
{
	struct tabby_song_mem mem;
	struct tabby_played played;
	tabby_player *p;
	tabby_song_bank *bank = tabby_song_sequence_bank(sequence);
	int err;

	if (!bank)
		return TABBY_PLAYER_ERR_ARGUMENT;
	mem.a = o->allocator ? *o->allocator : *tabby_song_libc_allocator();
	mem.bytes = 0;
	p = tabby_song_mem_zalloc(&mem, sizeof(*p));
	if (!p)
		return TABBY_PLAYER_ERR_NOMEM;
	p->mem = mem;
	p->seq = sequence;
	p->ruleset = TABBY_SONG_RULES_IT;
	p->opt = *o;
	err = tabby_song_bank_prepare(bank, TABBY_SONG_RULES_IT);
	if (err == 0)
		p->it = it_player_create(sequence, o, &p->mem, &err);
	else
		err = TABBY_PLAYER_ERR_NOMEM;
	if (!p->it) {
		mem = p->mem;
		tabby_song_mem_free(&mem, p, sizeof(*p));
		return err ? err : TABBY_PLAYER_ERR_NOMEM;
	}
	if (played_prepare(p, &played) < 0) {
		drop(p);
		return TABBY_PLAYER_ERR_NOMEM;
	}
	played_commit(p, &played);
	record_played(p, 1);
	join(p, sequence);
	*out = p;
	return TABBY_PLAYER_OK;
}

int tabby_player_create(tabby_player **out, tabby_song_sequence *sequence,
	const struct tabby_player_options *opt)
{
	struct tabby_player_options o;
	struct tabby_song_mem mem;
	struct tabby_played played;
	tabby_player *p;
	tabby_song_bank *bank;
	int ruleset, err;
	uint32_t flags;

	if (out)
		*out = NULL;
	if (!out || !sequence)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (tabby_song_edit_open(sequence))
		return TABBY_PLAYER_ERR_BUSY;
	read_options(opt, &o);
	if (!options_ok(&o))
		return TABBY_PLAYER_ERR_ARGUMENT;
	ruleset = o.ruleset == TABBY_SONG_RULES_DEFAULT ? sequence->profile.ruleset : o.ruleset;
	if (ruleset < TABBY_SONG_RULES_IT || ruleset > TABBY_SONG_RULES_BASS18)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (!in_build(ruleset))
		return TABBY_PLAYER_ERR_RULESET;
	if (o.playthrough == TABBY_PLAYTHROUGH_DEFAULT)
		o.playthrough = !is_bass(ruleset);
	if (!is_bass(ruleset))
		return create_it(out, sequence, &o);
	if (!tabby_bass_available(sequence, ruleset))
		return TABBY_PLAYER_ERR_CONTENT;
	flags = bass_flags(ruleset, o.flags);
	if (!bass_flags_ok(sequence, ruleset, flags))
		return TABBY_PLAYER_ERR_ARGUMENT;
	bank = tabby_song_sequence_bank(sequence);
	if (!bank)
		return TABBY_PLAYER_ERR_ARGUMENT;

	mem.a = o.allocator ? *o.allocator : *tabby_song_libc_allocator();
	mem.bytes = 0;
	p = tabby_song_mem_zalloc(&mem, sizeof(*p));
	if (!p)
		return TABBY_PLAYER_ERR_NOMEM;
	p->mem = mem;
	p->seq = sequence;
	p->ruleset = ruleset;
	p->opt = o;
	p->opt.flags = flags;

	err = tabby_song_bank_prepare(bank, ruleset);
	if (err == 0) {
		p->bass = bass_player_create(sequence, ruleset, flags, o.rate, o.max_rate, &p->mem, &err);
		if (p->bass) {
			int count;

			bass_player_set_seed(p->bass, o.seed);
			bass_player_set_channels(p->bass, o.channels);
			bass_player_set_loops(p->bass, o.loops);
			bass_player_set_amplify(p->bass, o.amplify);
			bass_player_set_events(p->bass, o.events, o.row_events);
			bass_player_orders(p->bass, &count);
			if (o.playthrough && visits_alloc(p, &p->visits, count, bass_player_rows) < 0) {
				bass_player_destroy(p->bass);
				p->bass = NULL;
				err = TABBY_PLAYER_ERR_NOMEM;
			}
		}
	}
	if (!p->bass) {
		mem = p->mem;
		tabby_song_mem_free(&mem, p, sizeof(*p));
		return err ? err : TABBY_PLAYER_ERR_NOMEM;
	}
	if (played_prepare(p, &played) < 0) {
		drop(p);
		return TABBY_PLAYER_ERR_NOMEM;
	}
	played_commit(p, &played);
	record_played(p, 1);
	join(p, sequence);
	*out = p;
	return TABBY_PLAYER_OK;
}

void tabby_player_destroy(tabby_player *p)
{
	tabby_song_sequence *q;

	if (!p)
		return;
	/* each takes itself off the list */
	while (p->followers)
		p->followers->gone(p->followers);
	q = p->seq;
	tabby_song_link_remove(&p->on_seq);
	unlink_assets(p);
	drop(p);
	tabby_song_sequence_release(q);
}

int tabby_player_set_options(tabby_player *p, const struct tabby_player_options *opt)
{
	struct tabby_player_options o;
	uint32_t flags;

	if (!p || !opt)
		return TABBY_PLAYER_ERR_ARGUMENT;
	/* With a max_rate the call can come from the render thread, which can't look at the
	 * edit that the control thread may have open. An edit depends on the flags alone. */
	if (!p->opt.max_rate && being_edited(p))
		return TABBY_PLAYER_ERR_BUSY;
	read_options(opt, &o);
	if (!options_ok(&o))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (o.playthrough == TABBY_PLAYTHROUGH_DEFAULT)
		o.playthrough = p->opt.playthrough;
	if ((o.ruleset != TABBY_SONG_RULES_DEFAULT && o.ruleset != p->ruleset) || o.seed != p->opt.seed
	    || o.channels != p->opt.channels || o.allocator != p->opt.allocator || o.max_rate != p->opt.max_rate
	    || (o.playthrough && !p->opt.playthrough))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it) {
		int err;

		if (!o.tracker_mute != !p->opt.tracker_mute || !o.tracker_compat != !p->opt.tracker_compat)
			return TABBY_PLAYER_ERR_ARGUMENT;
		err = it_player_set_options(p->it, &o);
		if (err == 0) {
			o.playthrough = p->opt.playthrough;
			p->opt = o;
		}
		return err;
	}
	flags = bass_flags(p->ruleset, o.flags);
	if (flags != p->opt.flags && being_edited(p))
		return TABBY_PLAYER_ERR_BUSY;
	/* the tail fade is read once, at create */
	if ((flags ^ p->opt.flags) & BASS_B_TAIL_FADE)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (!bass_flags_ok(p->seq, p->ruleset, flags))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (o.rate != p->opt.rate && bass_player_set_rate(p->bass, o.rate) < 0)
		return TABBY_PLAYER_ERR_NOMEM;
	if (flags != p->opt.flags)
		bass_player_set_flags(p->bass, flags);
	bass_player_set_loops(p->bass, o.loops);
	bass_player_set_amplify(p->bass, o.amplify);
	bass_player_set_events(p->bass, o.events, o.row_events);
	p->opt.events = o.events;
	p->opt.row_events = o.row_events;
	p->opt.rate = o.rate;
	p->opt.flags = flags;
	p->opt.loops = o.loops;
	p->opt.amplify = o.amplify;
	return TABBY_PLAYER_OK;
}

#if TABBY_CHECK_BORROWED
/* The next part of the points the player's banks borrow */
static void check_points(tabby_player *p)
{
	size_t left = TABBY_CHECK_SLICE;
	struct tabby_player_assets a;
	uint32_t samples;

	memset(&a, 0, sizeof(a));
	if (p->it)
		it_player_assets(p->it, &a);
	else
		bass_player_assets(p->bass, &a);
	/* once around both banks at most */
	for (samples = tabby_song_bank_count(a.bank[0]) + tabby_song_bank_count(a.bank[1]); samples && left; samples--) {
		uint32_t n = (uint32_t)p->check.turn;
		int i = 0;

		if (n >= tabby_song_bank_count(a.bank[0])) {
			n -= tabby_song_bank_count(a.bank[0]);
			i = 1;
		}
		if (n >= tabby_song_bank_count(a.bank[i]))
			p->check.turn = 0;
		else
			p->check.turn += tabby_points_step(&p->check, a.bank[i], n + 1, &left);
	}
}
#endif

size_t tabby_player_render(tabby_player *p, void *out, size_t frames, int format)
{
	if (!p || !out)
		return 0;
	if (format < TABBY_PLAYER_S16 || format > TABBY_PLAYER_S32)
		return 0;
#if TABBY_CHECK_BORROWED
	check_points(p);
#endif
	if (p->it)
		return it_player_render(p->it, out, frames, format);
	return bass_player_render(p->bass, out, frames, format);
}

int tabby_player_seek(tabby_player *p, int order, int row, int mode)
{
	int e;

	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it) {
		switch (mode) {
		case TABBY_SEEK_RESET:
			return it_player_seek_reset(p->it, order, row);
		case TABBY_SEEK_KEEP:
		case TABBY_SEEK_CUT:
			return it_player_seek_jump(p->it, order, row, mode == TABBY_SEEK_CUT);
		case TABBY_SEEK_PLAYTHROUGH:
			if (!p->opt.playthrough)
				return TABBY_PLAYER_ERR_ARGUMENT;
			record_played(p, 0);
			e = it_player_seek_playthrough(p->it, order, row);
			record_played(p, 1);
			if (e >= 0)
				mark_sounding(p);
			return e;
		default:
			return TABBY_PLAYER_ERR_ARGUMENT;
		}
	}
	switch (mode) {
	case TABBY_SEEK_RESET:
		return bass_player_start(p->bass, order, row) < 0 ? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
	case TABBY_SEEK_KEEP:
	case TABBY_SEEK_CUT:
		return bass_player_seek(p->bass, order, row, mode == TABBY_SEEK_CUT) < 0
			? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
	case TABBY_SEEK_PLAYTHROUGH:
		if (!p->visits.bits)
			return TABBY_PLAYER_ERR_ARGUMENT;
		record_played(p, 0);
		e = playthrough(p, order, row);
		record_played(p, 1);
		if (e >= 0)
			mark_sounding(p);
		return e;
	default:
		return TABBY_PLAYER_ERR_ARGUMENT;
	}
}

/* ------------------------------------------------------------------------ */
/* Transport (SPEC-edit 5) */

int tabby_player_stop(tabby_player *p)
{
	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		it_player_stop(p->it);
	else
		bass_player_stop(p->bass);
	return TABBY_PLAYER_OK;
}

int tabby_player_play_row(tabby_player *p, int pattern, int row)
{
	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		return it_player_play_row(p->it, pattern, row);
	return bass_player_play_row(p->bass, pattern, row) < 0 ? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
}

int tabby_player_loop_pattern(tabby_player *p, int pattern, int row, int mode, int loops)
{
	if (!p || loops < -1 || (mode != TABBY_SEEK_RESET && mode != TABBY_SEEK_KEEP && mode != TABBY_SEEK_CUT))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		return it_player_loop_pattern(p->it, pattern, row, mode, loops);
	return bass_player_loop_pattern(p->bass, pattern, row, mode, loops) < 0
		? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
}

int tabby_player_set_next_order(tabby_player *p, int order)
{
	if (!p || order < -1)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		return it_player_next_order(p->it, order);
	return bass_player_next_order(p->bass, order) < 0 ? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
}

int tabby_player_lock_order(tabby_player *p, int on)
{
	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		it_player_lock_order(p->it, on);
	else
		bass_player_lock_order(p->bass, on);
	return TABBY_PLAYER_OK;
}

int tabby_player_set_live(tabby_player *p, int what, int value)
{
	static const struct { int lo, hi; } range[] = { { 1, 255 }, { 31, 255 }, { 0, 128 } };

	if (!p || what < TABBY_LIVE_SPEED || what > TABBY_LIVE_GLOBAL_VOLUME || value < range[what].lo
	    || value > range[what].hi)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		it_player_set_live(p->it, what, value);
	else
		bass_player_set_live(p->bass, what, value);
	return TABBY_PLAYER_OK;
}

/* ------------------------------------------------------------------------ */
/* Recorded notes (SPEC-edit 6.8) */

int tabby_note_read(const struct tabby_note *in, struct tabby_note *n, int key)
{
	const struct tabby_song_cell *c = &n->cell;

	memset(n, 0, sizeof(*n));
	if (!in)
		return 0;
	memcpy(n, in, in->size < sizeof(*n) ? in->size : sizeof(*n));
	key = key && (n->flags & TABBY_NOTE_TRACKER_KEY);
	return (key || ((n->start == TABBY_NOTE_NEXT_FRAME || n->start == TABBY_NOTE_NEXT_TICK)
		&& c->note <= TABBY_NOTE_LAST)) && tabby_song_cell_ok(c, TABBY_SONG_FORMAT_IT, 0, TABBY_FORM_IT);
}

int tabby_player_note_on(tabby_player *p, const struct tabby_note *in, uint32_t *id)
{
	struct tabby_note n;
	uint32_t got = 0;
	int e = TABBY_PLAYER_ERR_ARGUMENT;

	if (p && tabby_note_read(in, &n, p->it != NULL) && n.channel >= 0 && n.channel < 64 && !n.instruments && !n.bank)
		e = p->it ? it_player_note_on(p->it, &n, &got) : bass_player_note_on(p->bass, &n, &got);
	if (id)
		*id = got;
	return e;
}

int tabby_player_note_off(tabby_player *p, uint32_t id, int how)
{
	if (!p || how < TABBY_NOTE_RELEASE || how > TABBY_NOTE_FADE_OUT)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p->it)
		it_player_note_off(p->it, id, how);
	else
		bass_player_note_off(p->bass, id, how);
	return TABBY_PLAYER_OK;
}

static int set_channel(tabby_player *p, uint64_t *mask, int channel, int on)
{
	if (!p || channel < 0 || channel >= 64)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (on)
		*mask |= (uint64_t)1 << channel;
	else
		*mask &= ~((uint64_t)1 << channel);
	if (p->it)
		p->it->en.muted = p->mute | (p->solo ? ~p->solo : 0);
	else
		bass_player_mute(p->bass, p->mute, p->solo);
	return TABBY_PLAYER_OK;
}

int tabby_player_mute(tabby_player *p, int channel, int on)
{
	if (p && p->it && p->it->tracker_mute && channel >= 0 && channel < 64) {
		it_player_mute(p->it, channel, on);
		return TABBY_PLAYER_OK;
	}
	return set_channel(p, p ? &p->mute : NULL, channel, on);
}

int tabby_player_solo(tabby_player *p, int channel, int on)
{
	if (p && p->it && p->it->tracker_mute && channel >= 0 && channel < 64) {
		it_player_solo(p->it, channel, on);
		return TABBY_PLAYER_OK;
	}
	return set_channel(p, p ? &p->solo : NULL, channel, on);
}

static int rebind(tabby_player *p, tabby_song_bank *bank)
{
	if (tabby_song_bank_prepare(bank, p->ruleset) != 0)
		return TABBY_PLAYER_ERR_NOMEM;
	return p->it ? it_player_rebind(p->it) : bass_player_rebind(p->bass, p->seq);
}

int tabby_player_rebind(tabby_player *p)
{
	struct tabby_played played;
	tabby_song_bank *bank;
	int err;

	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (being_edited(p))
		return TABBY_PLAYER_ERR_BUSY;
	bank = tabby_song_sequence_bank(p->seq);
	if (!bank || !tabby_song_sequence_instruments(p->seq))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (!p->it && !tabby_bass_available(p->seq, p->ruleset))
		return TABBY_PLAYER_ERR_CONTENT;
	if (played_prepare(p, &played) < 0)
		return TABBY_PLAYER_ERR_NOMEM;
	unlink_assets(p);
	err = rebind(p, bank);
	link_assets(p);
	if (err == TABBY_PLAYER_OK)
		played_commit(p, &played);
	else
		played_free(p, &played);
	return err;
}

void tabby_player_position(const tabby_player *p, struct tabby_player_position *pos)
{
	if (!pos)
		return;
	memset(pos, 0, sizeof(*pos));
	if (!p)
		return;
	if (p->it) {
		pos->order = p->it->reported_order;
		pos->row = p->it->reported_row;
		pos->frames = p->it->delivered;
		pos->tick = p->it->start_count > 0 ? p->it->start_count - 1 : 0;
		pos->section_offset = p->it->section_offset;
		pos->restarts = p->it->wraps;
		return;
	}
	bass_player_position(p->bass, &pos->order, &pos->row, &pos->restarts);
	pos->frames = bass_player_delivered(p->bass);
}

int tabby_player_ruleset(const tabby_player *p)
{
	return p ? p->ruleset : 0;
}

/* ------------------------------------------------------------------------ */
/* Live state (SPEC-edit 9) */

/* The largest magnitude among n points of a sample, step points apart, on the
 * 16-bit scale */
static int32_t loudest(const struct tabby_song_sample *s, size_t at, ptrdiff_t step, int64_t n)
{
	int32_t peak = 0;

	if (s->flags & TABBY_SAMPLE_16BIT) {
		const int16_t *d = (const int16_t *)s->data + at;

		for (;; d += step) {
			const int32_t a = *d < 0 ? -*d : *d;

			peak = a > peak ? a : peak;
			if (--n <= 0)
				return peak;
		}
	} else {
		const int8_t *d = (const int8_t *)s->data + at;

		for (;; d += step) {
			const int32_t a = *d < 0 ? -*d : *d;

			peak = a > peak ? a : peak;
			if (--n <= 0)
				return peak * 256;
		}
	}
}

void tabby_voice_level(struct tabby_player_voice *v, const struct tabby_song_sample *s, uint32_t start, uint32_t end,
	int loops)
{
	const int back = v->step < 0;
	const int64_t mag = back ? -(int64_t)v->step : v->step;
	int64_t span = (mag * 256 + 65535) >> 16, x = v->position, stride, left;
	int32_t peak = 0;
	int chans, c;

	v->level = 0;
	if (!s || !s->data || (v->flags & TABBY_VOICE_MUTED))
		return;
	if (end > s->length)
		end = s->length;
	if (start >= end)
		return;
	chans = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	if (span < 1)
		span = 1;
	if (span > end)
		span = end;
	/* all of a loop that's shorter, once */
	if (loops && x >= start && span >= end - start) {
		x = back ? (int64_t)end - 1 : start;
		span = end - start;
	}
	stride = (span * chans + 1023) / 1024;
	/* straight runs, each up to an end of the loop */
	for (left = (span + stride - 1) / stride; left > 0;) {
		int64_t run;

		if (x >= end || (back && x < start)) {
			if (!loops)
				break;
			x = back ? (int64_t)end - 1 : start;
		}
		run = (back ? x - start : (int64_t)end - 1 - x) / stride + 1;
		if (run > left)
			run = left;
		for (c = 0; c < chans; c++) {
			const int32_t a = loudest(s, (size_t)(x * chans + c), (ptrdiff_t)(back ? -stride : stride) * chans, run);

			peak = a > peak ? a : peak;
		}
		x += (back ? -stride : stride) * run;
		left -= run;
	}
	v->level = (int)(((int64_t)peak * v->final_volume) >> 15);
}

int tabby_player_snapshot(const tabby_player *p, struct tabby_player_snapshot *out,
	struct tabby_player_voice *voices, int max_voices)
{
	struct tabby_player_snapshot s;
	struct tabby_player_position pos;
	size_t size;

	if (!p || !out || max_voices < 0 || (max_voices && !voices))
		return TABBY_PLAYER_ERR_ARGUMENT;
	size = out->size;
	memset(&s, 0, sizeof(s));
	tabby_player_position(p, &pos);
	s.order = pos.order;
	s.row = pos.row;
	s.tick = pos.tick;
	s.frames = pos.frames;
	s.section_offset = pos.section_offset;
	s.voices = p->it ? it_player_snapshot(p->it, &s, voices, max_voices)
		: bass_player_snapshot(p->bass, &s, voices, max_voices);
	if (s.peak_voices < s.voices)
		s.peak_voices = s.voices;
	s.size = size;
	memcpy(out, &s, size < sizeof(s) ? size : sizeof(s));
	return s.voices;
}

int tabby_player_played(tabby_player *p, int what, uint8_t *bits, size_t bytes, int clear)
{
	size_t have;

	if (!p || (what != TABBY_PLAYED_SAMPLES && what != TABBY_PLAYED_INSTRUMENTS) || (bytes && !bits))
		return TABBY_PLAYER_ERR_ARGUMENT;
	have = ((size_t)p->played.count[what] + 7) / 8;
	if (bytes) {
		memset(bits, 0, bytes);
		memcpy(bits, p->played.bits[what], bytes < have ? bytes : have);
	}
	if (clear)
		memset(p->played.bits[what], 0, have);
	return TABBY_PLAYER_OK;
}

int tabby_player_ended(const tabby_player *p)
{
	if (p && p->it)
		return p->it->ended;
	return p ? bass_player_ended(p->bass) : 1;
}

uint64_t tabby_player_duration(const tabby_player *p)
{
	return p && p->it ? it_duration(p->it) : 0;
}

size_t tabby_player_save_state(const tabby_player *p, void *buf, size_t size)
{
	if (!p || !p->it)
		return 0;
	return it_player_save(p->it, p->mute, p->solo, buf, size);
}

int tabby_player_load_state(tabby_player *p, const void *buf, size_t size)
{
	int e;

	if (!p || !buf || !p->it)
		return TABBY_PLAYER_ERR_ARGUMENT;
	e = it_player_load(p->it, &p->mute, &p->solo, buf, size);
	if (e == TABBY_PLAYER_OK) {
		p->opt.rate = p->it->en.rate;
		p->it->en.muted = p->mute | (p->solo ? ~p->solo : 0);
	}
	return e;
}

const uint8_t *tabby_player_orders(const tabby_player *p, int *count)
{
	if (p && p->it) {
		if (count)
			*count = (int)p->it->order_count;
		return p->it->itr.orders;
	}
	return bass_player_orders(p ? p->bass : NULL, count);
}

size_t tabby_player_bytes(const tabby_player *p)
{
	return p ? p->mem.bytes : 0;
}

void tabby_player_view(const tabby_player *p, struct tabby_player_view *view)
{
	view->sequence = p->seq;
	view->it = p->it;
	view->bass = p->bass;
	view->ruleset = p->ruleset;
	view->channels = p->opt.channels;
	view->rate = p->opt.rate;
	view->insmode = p->it ? (p->it->en.song_flags & TABBY_SONG_INSTRUMENTS) != 0 : bass_player_insmode(p->bass);
}

uint32_t tabby_player_next_tick(const tabby_player *p)
{
	return p->it ? it_player_next_tick(p->it) : bass_player_next_tick(p->bass);
}

void tabby_player_follow(const tabby_player *cp, struct tabby_player_follower *f)
{
	tabby_player *p = (tabby_player *)cp;

	f->next = p->followers;
	p->followers = f;
}

void tabby_player_unfollow(const tabby_player *cp, struct tabby_player_follower *f)
{
	struct tabby_player_follower **at = &((tabby_player *)cp)->followers;

	while (*at && *at != f)
		at = &(*at)->next;
	if (*at)
		*at = f->next;
	f->next = NULL;
}

struct it_player *tabby_player_it_of(tabby_player *p)
{
	return p ? p->it : NULL;
}
