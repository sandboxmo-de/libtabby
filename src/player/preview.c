/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The preview pool (tabby/preview.h, SPEC-edit 6): what the rule sets share. */

#include <string.h>

#include "tabby/config.h"
#include "player/preview-internal.h"
#include "player/bass/bass.h"

/* ------------------------------------------------------------------------ */
/* Assets */

/* Gives a reference back. The last one isn't dropped here, since freeing a bank
 * takes a while and this runs under the lock: the asset waits for collect. */
static void let_go(tabby_preview *v, struct preview_record *r)
{
	tabby_song_link_remove(&r->on_bank);
	tabby_song_link_remove(&r->on_insset);
	if (r->insset && r->insset->refs == 1) {
		r->insset->next_dead = v->dead_sets;
		v->dead_sets = r->insset;
	} else {
		tabby_song_instruments_release(r->insset);
	}
	if (r->bank && r->bank->refs == 1) {
		r->bank->next_dead = v->dead_banks;
		v->dead_banks = r->bank;
	} else {
		tabby_song_bank_release(r->bank);
	}
	memset(r, 0, sizeof(*r));
}

static int in_use(const tabby_preview *v, int r)
{
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state != PREVIEW_FREE && v->slots[s].rec == r)
			return 1;
	return 0;
}

/* The records whose notes have finished. Render never touches a reference, so
 * every other call that has the lock does this. */
static void sweep(tabby_preview *v)
{
	int r;

	for (r = 0; r < v->count; r++)
		if (v->recs[r].bank && !in_use(v, r))
			let_go(v, &v->recs[r]);
}

/* The record a note plays from: one that has the same sound, or a free one.
 * There's one per voice, and the note's own voice isn't using any. */
static int take_record(tabby_preview *v, const struct preview_note *n)
{
	int r, unused = -1;

	for (r = 0; r < v->count; r++) {
		struct preview_record *rec = &v->recs[r];

		if (!rec->bank) {
			if (unused < 0)
				unused = r;
		} else if (rec->bank == n->bank && rec->insset == n->insset && rec->ins == n->ins && rec->smp == n->smp) {
			return r;
		}
	}
#if TABBY_CHECK_BORROWED
	v->check.bank = NULL;
#endif
	v->recs[unused].insset = n->insset;
	v->recs[unused].bank = n->bank;
	v->recs[unused].ins = n->ins;
	v->recs[unused].smp = n->smp;
	tabby_song_instruments_retain(n->insset);
	tabby_song_bank_retain(n->bank);
	tabby_song_link_add(&n->bank->users, &v->recs[unused].on_bank, &v->user);
	if (n->insset)
		tabby_song_link_add(&n->insset->users, &v->recs[unused].on_insset, &v->user);
	return unused;
}

void tabby_preview_collect(tabby_preview *v)
{
	if (!v)
		return;
	while (v->dead_sets) {
		tabby_song_instruments *set = v->dead_sets;

		v->dead_sets = set->next_dead;
		tabby_song_instruments_release(set);
	}
	while (v->dead_banks) {
		tabby_song_bank *bank = v->dead_banks;

		v->dead_banks = bank->next_dead;
		tabby_song_bank_release(bank);
	}
}

/* ------------------------------------------------------------------------ */
/* Create, options and the player it follows */

void tabby_preview_options_default(struct tabby_preview_options *opt)
{
	if (!opt)
		return;
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->ruleset = TABBY_SONG_RULES_IT;
	opt->rate = 48000;
	opt->channels = 2;
	opt->voices = 32;
	opt->seed = 1;
	opt->amplify = 50;
	opt->interpolation = TABBY_INTERP_LINEAR;
	opt->ramping = 1;
	opt->surround = 1;
}

/* The caller's options over the defaults; 0 when one is out of range */
static int read_options(const struct tabby_preview_options *in, struct tabby_preview_options *o)
{
	tabby_preview_options_default(o);
	if (in) {
		memcpy(o, in, in->size < sizeof(*o) ? in->size : sizeof(*o));
		o->size = sizeof(*o);
	}
#ifdef TABBY_PLAYER_NO_EVENTS
	if (o->events)
		return 0;
#endif
	if (o->ruleset == TABBY_SONG_RULES_BASS20 || o->ruleset == TABBY_SONG_RULES_BASS18)
		o->flags = o->flags ? o->flags : o->ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20;
	return o->rate >= 4000 && o->rate <= 192000 && (!o->max_rate || (o->rate <= o->max_rate && o->max_rate <= 192000))
		&& (o->channels == 1 || o->channels == 2) && o->voices >= 1
		&& o->voices <= 256 && o->interpolation >= TABBY_INTERP_NEAREST && o->interpolation <= TABBY_INTERP_GAUSSIAN;
}

static tabby_preview *pool_with(struct tabby_song_user *u)
{
	return (tabby_preview *)(void *)((char *)u - offsetof(struct tabby_preview, user));
}

/* A pool has room for everything its records take over, so it derives them in the commit:
 * that's a few hundred points for each record on the bank */
static int edit_prepare(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	(void)u;
	(void)change;
	return TABBY_SONG_OK;
}

static void edit_leave(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	tabby_preview *v = pool_with(u);

	if (change->bank || change->set)
		v->rules->leave(v, change);
}

static void edit_commit(struct tabby_song_user *u, const struct tabby_song_change *change)
{
	tabby_preview *v = pool_with(u);

	if (change->bank || change->set)
		v->rules->follow(v, change);
}

static void points_go(struct tabby_song_user *u, const struct tabby_let_go *g)
{
	tabby_preview *v = pool_with(u);

	v->rules->let_go(v, g);
}

static void edit_finish(struct tabby_song_user *u)
{
	(void)u;
}

static void stop_following(tabby_preview *v)
{
	if (!v->player)
		return;
	v->rules->lend(v);
	v->rules->keep(v);
	tabby_player_unfollow(v->player, &v->follower);
	v->player = NULL;
}

static void player_gone(struct tabby_player_follower *f)
{
	stop_following((tabby_preview *)(void *)((char *)f - offsetof(struct tabby_preview, follower)));
}

int tabby_preview_create(tabby_preview **out, const struct tabby_preview_options *opt)
{
	struct tabby_preview_options o;
	struct tabby_song_mem mem;
	const struct preview_rules *rules = &tabby_preview_bass;
	tabby_preview *v;
	int e = TABBY_PLAYER_ERR_NOMEM;

	if (out)
		*out = NULL;
	if (!out || !read_options(opt, &o))
		return TABBY_PLAYER_ERR_ARGUMENT;
	switch (o.ruleset) {
	case TABBY_SONG_RULES_IT:
		if (!TABBY_HAS_RULESET(TABBY_RS_IT))
			return TABBY_PLAYER_ERR_RULESET;
		rules = &tabby_preview_it;
		break;
	case TABBY_SONG_RULES_BASS20:
		if (!TABBY_HAS_RULESET(TABBY_RS_BASS20))
			return TABBY_PLAYER_ERR_RULESET;
		break;
	case TABBY_SONG_RULES_BASS18:
		if (!TABBY_HAS_RULESET(TABBY_RS_BASS18))
			return TABBY_PLAYER_ERR_RULESET;
		break;
	default:
		return TABBY_PLAYER_ERR_ARGUMENT;
	}
	mem.a = o.allocator ? *o.allocator : *tabby_song_libc_allocator();
	mem.bytes = 0;
	v = (tabby_preview *)tabby_song_mem_zalloc(&mem, sizeof(*v));
	if (!v)
		return TABBY_PLAYER_ERR_NOMEM;
	v->mem = mem;
	v->opt = o;
	v->rules = rules;
	v->count = (int)o.voices;
	v->follower.gone = player_gone;
	v->user.prepare = edit_prepare;
	v->user.leave = edit_leave;
	v->user.commit = edit_commit;
	v->user.finish = edit_finish;
	v->user.let_go = points_go;
	v->slots = (struct preview_slot *)tabby_song_mem_zalloc(&v->mem, sizeof(*v->slots) * o.voices);
	v->recs = (struct preview_record *)tabby_song_mem_zalloc(&v->mem, sizeof(*v->recs) * o.voices);
	if (v->slots && v->recs)
		e = rules->create(v);
	if (e != TABBY_PLAYER_OK) {
		tabby_preview_destroy(v);
		return e;
	}
	*out = v;
	return TABBY_PLAYER_OK;
}

/* Every voice off, with nothing left to render */
static void silence(tabby_preview *v)
{
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state != PREVIEW_FREE) {
			v->rules->off(v, s);
			v->slots[s].state = PREVIEW_FREE;
		}
	v->busy = 0;
}

void tabby_preview_destroy(tabby_preview *v)
{
	struct tabby_song_mem mem;

	if (!v)
		return;
	if (v->player)
		tabby_player_unfollow(v->player, &v->follower);
	if (v->slots && v->recs && v->rule) {
		silence(v);
		sweep(v);
	}
	tabby_preview_collect(v);
	v->rules->destroy(v);
	if (v->slots)
		tabby_song_mem_free(&v->mem, v->slots, sizeof(*v->slots) * (size_t)v->count);
	if (v->recs)
		tabby_song_mem_free(&v->mem, v->recs, sizeof(*v->recs) * (size_t)v->count);
	mem = v->mem;
	tabby_song_mem_free(&mem, v, sizeof(*v));
}

int tabby_preview_set_options(tabby_preview *v, const struct tabby_preview_options *opt)
{
	struct tabby_preview_options o;
	int e;

	if (!v || !opt || !read_options(opt, &o) || o.ruleset != v->opt.ruleset || o.voices != v->opt.voices
	    || o.allocator != v->opt.allocator || o.max_rate != v->opt.max_rate || (v->rules == &tabby_preview_it
	    && ((o.midi_events && !v->opt.midi_events) || !o.tracker_compat != !v->opt.tracker_compat)))
		return TABBY_PLAYER_ERR_ARGUMENT;
	e = v->rules->options(v, &o);
	if (e != TABBY_PLAYER_OK)
		return e;
	if (o.rate != v->opt.rate || o.channels != v->opt.channels)
		silence(v);
	/* what was there at create decides whether MIDI can be asked for again */
	o.midi_events = v->opt.midi_events;
	v->opt = o;
	/* with a max_rate this can be the render thread */
	if (!o.max_rate)
		sweep(v);
	return TABBY_PLAYER_OK;
}

int tabby_preview_follow(tabby_preview *v, const tabby_player *p)
{
	struct tabby_player_view view;

	if (!v)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (p) {
		tabby_player_view(p, &view);
		if (view.rate != v->opt.rate || view.channels != v->opt.channels)
			return TABBY_PLAYER_ERR_ARGUMENT;
		if (view.ruleset != v->opt.ruleset)
			return TABBY_PLAYER_ERR_RULESET;
	}
	if (p != v->player) {
		stop_following(v);
		v->player = p;
		if (p) {
			tabby_player_follow(p, &v->follower);
			v->lent = 1;
			v->rules->lend(v);
		}
	}
	sweep(v);
	return TABBY_PLAYER_OK;
}

/* ------------------------------------------------------------------------ */
/* The clocks */

/* A voice that has nothing left is free again. One whose cell can still start
 * it, after a note delay, isn't over until its row is. */
static void check_over(tabby_preview *v, int s)
{
	struct preview_slot *p = &v->slots[s];

	if (p->state == PREVIEW_PLAYING && !v->rules->sounds(v, s) && (p->lane < 0 || p->row_over)) {
		v->rules->off(v, s);
		p->state = PREVIEW_FREE;
	}
}

void tabby_preview_start(tabby_preview *v, int s)
{
	struct preview_slot *p = &v->slots[s];
	int old;

	for (old = 0; old < v->count; old++)
		if (v->slots[old].state == PREVIEW_PLAYING && v->slots[old].lane == p->lane)
			break;
	if (old == v->count)
		old = -1;
	p->state = PREVIEW_PLAYING;
	p->wait = 0;
	v->rules->start(v, s, old);
	p->left = v->rules->tick_frames(v);
	if (old >= 0 && v->slots[old].lane >= 0) {
		/* it doesn't go on */
		v->rules->off(v, old);
		v->slots[old].state = PREVIEW_FREE;
	}
	check_over(v, s);
}

void tabby_preview_tick(tabby_preview *v, int s)
{
	v->rules->tick(v, s);
	v->slots[s].left = v->rules->tick_frames(v);
	check_over(v, s);
}

uint32_t tabby_preview_due(tabby_preview *v, uint32_t max)
{
	int s;

	/* the ticks that are due come first: a new note may move an old one */
	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING && !v->slots[s].left)
			tabby_preview_tick(v, s);
	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_WAITING && !v->slots[s].wait)
			tabby_preview_start(v, s);
	for (s = 0; s < v->count; s++) {
		const struct preview_slot *p = &v->slots[s];
		const uint32_t n = p->state == PREVIEW_WAITING ? p->wait : p->left;

		/* a new note action can leave a voice due again: see to it now */
		if (p->state == PREVIEW_PLAYING && !n)
			return tabby_preview_due(v, max);
		if (p->state != PREVIEW_FREE && n < max)
			max = n;
	}
	return max;
}

void tabby_preview_advance(tabby_preview *v, uint32_t n)
{
	int s;

	for (s = 0; s < v->count; s++) {
		struct preview_slot *p = &v->slots[s];

		if (p->state == PREVIEW_WAITING)
			p->wait -= n;
		else if (p->state == PREVIEW_PLAYING)
			p->left -= n;
	}
}

void tabby_preview_moved(tabby_preview *v, int from, int to)
{
	v->slots[to] = v->slots[from];
	v->slots[to].state = PREVIEW_PLAYING;
	v->slots[to].lane = -1;
}

/* ------------------------------------------------------------------------ */
/* Notes */

/* Whether a number past the bank's count is an empty slot of the IT rules, which
 * plays silence in place of the lane's old note */
static int empty_slot(const tabby_preview *v, const tabby_song_bank *bank, uint32_t n)
{
	return v->opt.ruleset == TABBY_SONG_RULES_IT && n > tabby_song_bank_count(bank) && n <= TABBY_IT_SLOTS;
}

static int sample_exists(const tabby_preview *v, const tabby_song_bank *bank, uint32_t n)
{
	return n <= tabby_song_bank_count(bank) || empty_slot(v, bank, n);
}

/* Which sound a note means. 0, or -1 for one that doesn't exist. */
static int find_sound(const tabby_preview *v, struct preview_note *p)
{
	const struct tabby_note *n = p->n;
	const uint32_t number = n->cell.instrument;
	struct tabby_player_view view;

	memset(&view, 0, sizeof(view));
	if (v->player)
		tabby_player_view(v->player, &view);
	p->insset = n->instruments;
	p->insmode = n->instruments || view.insmode;
	if (!p->insset && p->insmode)
		p->insset = tabby_song_sequence_instruments(view.sequence);
	p->bank = n->bank ? n->bank : n->instruments ? tabby_song_instruments_bank(n->instruments)
		: view.sequence ? tabby_song_sequence_bank(view.sequence) : NULL;
	if (!p->bank || !sample_exists(v, p->bank, n->sample))
		return -1;
	p->smp = n->sample;
	if (p->insmode && number) {
		if (!tabby_song_instruments_get(p->insset, number) && !tabby_song_instruments_mo3_record(p->insset, number))
			return -1;
		p->ins = number;
		if (!p->smp && n->cell.note)
			p->smp = v->rules->mapped(v, p);
	} else {
		if (!sample_exists(v, p->bank, number))
			return -1;
		if (!p->smp)
			p->smp = number;
		p->insset = NULL;
	}
	if (!sample_exists(v, p->bank, p->smp) || !n->cell.note)
		p->smp = 0;
	return 0;
}

/* The voice of a lane in a state, or -1 */
static int on_lane(const tabby_preview *v, int lane, int state)
{
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == state && v->slots[s].lane == lane)
			return s;
	return -1;
}

/* The oldest note, a released one if there is any. Ids go up with age, and
 * around. */
static int oldest(const tabby_preview *v)
{
	int s, best = 0;

	for (s = 1; s < v->count; s++) {
		const struct preview_slot *a = &v->slots[s], *b = &v->slots[best];

		if (a->released != b->released ? a->released : v->last_id - a->id > v->last_id - b->id)
			best = s;
	}
	return best;
}

static int free_lane(const tabby_preview *v)
{
	int lane, s;

	for (lane = 0; lane < v->count; lane++) {
		for (s = 0; s < v->count; s++)
			if (v->slots[s].state != PREVIEW_FREE && v->slots[s].lane == lane && !v->slots[s].released)
				break;
		if (s == v->count)
			return lane;
	}
	return v->slots[oldest(v)].lane;
}

int tabby_preview_note_on(tabby_preview *v, const struct tabby_note *in, uint32_t *id)
{
	struct tabby_note n;
	struct preview_note p;
	struct preview_slot *slot;
	int lane, s, old, waiting, r, silent;

	if (id)
		*id = 0;
	if (!v || !tabby_note_read(in, &n, 0) || n.channel < TABBY_LANE_AUTO || n.channel >= v->count)
		return TABBY_PLAYER_ERR_ARGUMENT;
	memset(&p, 0, sizeof(p));
	p.n = &n;
	if (find_sound(v, &p) < 0)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (v->player)
		v->rules->lend(v);
	sweep(v);
	silent = empty_slot(v, p.bank, p.smp);
	if (!p.smp || (!silent && (!p.bank->samples[p.smp - 1].data || !p.bank->samples[p.smp - 1].length)))
		return TABBY_PLAYER_OK;

	lane = n.channel >= 0 ? n.channel : free_lane(v);
	waiting = on_lane(v, lane, PREVIEW_WAITING);
	if (waiting >= 0) {
		/* two notes on a lane between two render calls: the first one starts, so
		 * that its new note action counts. One that waits for a tick is replaced. */
		if (v->slots[waiting].wait) {
			v->rules->off(v, waiting);
			v->slots[waiting].state = PREVIEW_FREE;
		} else {
			tabby_preview_start(v, waiting);
		}
	}
	old = on_lane(v, lane, PREVIEW_PLAYING);
	for (s = 0; s < v->count && v->slots[s].state != PREVIEW_FREE; s++)
		;
	if (s == v->count) {
		s = old >= 0 ? v->rules->steal(v, old) : oldest(v);
		if (s < 0)
			s = old;
		v->rules->off(v, s);
	}

	slot = &v->slots[s];
	memset(slot, 0, sizeof(*slot));
	sweep(v);
	r = take_record(v, &p);
	if (++v->last_id == 0)
		v->last_id = 1;
	slot->state = PREVIEW_WAITING;
	slot->lane = lane;
	slot->rec = r;
	slot->id = v->last_id;
	slot->note = n.cell.note;
	slot->insmode = p.insmode && p.ins;
	if (n.start == TABBY_NOTE_NEXT_TICK && v->player)
		slot->wait = tabby_player_next_tick(v->player);
	v->rules->load(v, s, r, &p);
	v->rules->join(v, s);
	v->busy = 1;
	if (id && !silent)
		*id = slot->id;
	return TABBY_PLAYER_OK;
}

int tabby_preview_note_off(tabby_preview *v, uint32_t id, int how)
{
	int s;

	if (!v || how < TABBY_NOTE_RELEASE || how > TABBY_NOTE_FADE_OUT)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (v->player)
		v->rules->lend(v);
	for (s = 0; s < v->count; s++) {
		struct preview_slot *p = &v->slots[s];

		if (p->state == PREVIEW_FREE || (id && p->id != id))
			continue;
		p->released = 1;
		if (v->rules->end(v, s, how))
			p->row_over |= how == TABBY_NOTE_STOP;
		else if (how == TABBY_NOTE_STOP) {
			v->rules->off(v, s);
			p->state = PREVIEW_FREE;
		}
	}
	sweep(v);
	return TABBY_PLAYER_OK;
}

int tabby_preview_snapshot(const tabby_preview *v, struct tabby_player_voice *voices, int max_voices)
{
	int s, back, n = 0;

	if (!v || max_voices < 0 || (max_voices && !voices))
		return TABBY_PLAYER_ERR_ARGUMENT;
	/* the lanes' latest notes, then the ones behind them */
	for (back = 0; back < 2; back++)
		for (s = 0; s < v->count; s++) {
			const struct preview_slot *p = &v->slots[s];

			if (p->state != PREVIEW_PLAYING || (p->lane < 0) != back || !v->rules->sounds(v, s))
				continue;
			if (n < max_voices) {
				v->rules->snapshot(v, s, &voices[n]);
				voices[n].note = p->note;
				voices[n].id = p->id;
			}
			n++;
		}
	return n;
}

/* ------------------------------------------------------------------------ */
/* Render */

#if TABBY_CHECK_BORROWED
/* The next part of the points the pool's notes borrow */
static void check_points(tabby_preview *v)
{
	size_t left = TABBY_CHECK_SLICE;
	int r;

	for (r = 0; r < v->count && left; r++) {
		const struct preview_record *rec = &v->recs[v->check.turn % v->count];

		if (!rec->bank || tabby_points_step(&v->check, rec->bank, rec->smp, &left))
			v->check.turn = (v->check.turn + 1) % v->count;
	}
}
#endif

size_t tabby_preview_render(tabby_preview *v, void *out, size_t frames, int format)
{
	if (!v || !out || format < TABBY_PLAYER_S16 || format > TABBY_PLAYER_S32)
		return 0;
	if (!v->busy) {
		if (format != TABBY_PLAYER_S32_ADD)
			memset(out, 0, frames * (size_t)v->opt.channels * (format == TABBY_PLAYER_S16 ? 2 : 4));
		return frames;
	}
#if TABBY_CHECK_BORROWED
	check_points(v);
#endif
	if (v->player)
		v->rules->lend(v);
	v->rules->render(v, out, frames, format);
	v->frames += frames;
	return frames;
}
