/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The preview pool under the IT rules (SPEC-edit 6): an engine whose voices
 * each play a note on ticks of its own. What a voice reads besides itself is set
 * up in enter() before its tick runs. */

#include <string.h>

#include "player/it/it.h"
#include "player/preview-internal.h"

struct it_pool {
	struct it_engine en;
	struct it_voice *v;
	struct it_live *live;
	struct it_records *recs;
	struct tabby_edge_it *edges;
	uint8_t *blocks;           /* TABBY_EDGE_IT_BYTES for each record */
	struct it_midi_track *mt;
	uint16_t *mixlist;
	uint8_t *pending;          /* with MIDI: messages for the next render call */
	uint32_t speed;
	uint32_t song_flags;       /* a followed song's */
	/* what the pool reads when no player lends it these */
	struct tabby_song_settings settings;
	uint8_t macros[TABBY_SONG_MACROS * 32];
	int32_t work[IT_PIECE * 2];
};

static struct it_pool *pool_of(const tabby_preview *v)
{
	return (struct it_pool *)v->rule;
}

/* The song flags a note has with no song around it: what the importers give the
 * sample's format */
static uint32_t format_flags(const struct tabby_song_sample *s)
{
	int format = s->origin;

	if (format == TABBY_SONG_FORMAT_MO3)
		format = s->made_from;
	switch (format) {
	case TABBY_SONG_FORMAT_XM:
		return TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX | TABBY_SONG_LINEAR;
	case TABBY_SONG_FORMAT_S3M:
		return TABBY_SONG_OLD_EFFECTS;
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM:
		return TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	default:
		return TABBY_SONG_LINEAR;
	}
}

/* Points the engine at a slot's record, with the rules it plays by */
static void enter(tabby_preview *v, int s)
{
	struct it_pool *po = pool_of(v);
	const struct preview_slot *p = &v->slots[s];
	const struct it_records *r = &po->recs[p->rec];
	uint32_t flags = v->lent ? po->song_flags : p->flags;

	flags = p->insmode ? flags | TABBY_SONG_INSTRUMENTS : flags & ~TABBY_SONG_INSTRUMENTS;
	po->en.song_flags = flags;
	po->en.rec = p->rec;
	po->en.ninstruments = r->insset ? tabby_song_instruments_count(r->insset) : 0;
	po->en.nsamples = tabby_song_bank_count(r->bank);
}

static void read_mixing(struct it_pool *po, const struct tabby_preview_options *o)
{
	po->en.rate = o->rate;
	po->en.channels = o->channels;
	po->en.interp = o->interpolation;
	po->en.ramping = o->ramping != 0;
	po->en.surround = o->surround != 0;
	po->en.midi.ring = o->events;
	po->en.midi.events_on = o->midi_events != 0;
	it_ramp_lengths(&po->en);
}

static void lend(tabby_preview *v)
{
	struct it_pool *po = pool_of(v);
	struct it_engine *en = &po->en;
	struct tabby_player_view view;
	const struct it_engine *from;

	tabby_player_view(v->player, &view);
	from = &view.it->en;
	en->settings = from->settings;
	en->macros = from->macros;
	en->compat = from->compat;
	en->tracker_compat = from->tracker_compat;
	po->song_flags = from->song_flags;
	/* not the running volume: a preview is still heard after a fade */
	en->gvol = en->pgvol = from->settings->global_volume;
	en->tempo = from->tempo ? from->tempo : 125;
	po->speed = view.it->next_speed ? view.it->next_speed : from->t.speed ? from->t.speed : 6;
	en->interp = from->interp;
	en->surround = from->surround;
	if (en->ramping != from->ramping) {
		en->ramping = from->ramping;
		it_ramp_lengths(en);
	}
}

static void keep(tabby_preview *v)
{
	struct it_pool *po = pool_of(v);

	po->settings = *po->en.settings;
	memcpy(po->macros, po->en.macros, sizeof(po->macros));
	po->en.settings = &po->settings;
	po->en.macros = po->macros;
}

static void moved(struct it_engine *en, const struct it_voice *from, struct it_voice *to)
{
	tabby_preview_moved((tabby_preview *)en->user, (int)(from - en->v), (int)(to - en->v));
}

static void destroy(tabby_preview *v)
{
	struct it_pool *po = pool_of(v);
	const size_t n = (size_t)v->count;
	struct tabby_song_mem *m = &v->mem;

	if (!po)
		return;
	tabby_song_mem_free(m, po->v, sizeof(*po->v) * n);
	tabby_song_mem_free(m, po->live, sizeof(*po->live) * n);
	tabby_song_mem_free(m, po->recs, sizeof(*po->recs) * n);
	tabby_song_mem_free(m, po->edges, sizeof(*po->edges) * n);
	tabby_song_mem_free(m, po->blocks, (size_t)TABBY_EDGE_IT_BYTES * n);
	tabby_song_mem_free(m, po->mt, sizeof(*po->mt) * n);
	tabby_song_mem_free(m, po->mixlist, sizeof(*po->mixlist) * n);
	tabby_song_mem_free(m, po->pending, IT_MIDI_PENDING);
	tabby_song_mem_free(m, po, sizeof(*po));
	v->rule = NULL;
}

static int create(tabby_preview *v)
{
	const size_t n = (size_t)v->count;
	struct tabby_song_mem *m = &v->mem;
	struct it_pool *po = (struct it_pool *)tabby_song_mem_zalloc(m, sizeof(*po));
	int s;

	v->rule = po;
	if (!po)
		return TABBY_PLAYER_ERR_NOMEM;
	po->v = (struct it_voice *)tabby_song_mem_zalloc(m, sizeof(*po->v) * n);
	po->live = (struct it_live *)tabby_song_mem_zalloc(m, sizeof(*po->live) * n);
	po->recs = (struct it_records *)tabby_song_mem_zalloc(m, sizeof(*po->recs) * n);
	po->edges = (struct tabby_edge_it *)tabby_song_mem_zalloc(m, sizeof(*po->edges) * n);
	po->blocks = (uint8_t *)tabby_song_mem_zalloc(m, (size_t)TABBY_EDGE_IT_BYTES * n);
	po->mt = (struct it_midi_track *)tabby_song_mem_zalloc(m, sizeof(*po->mt) * n);
	po->mixlist = (uint16_t *)tabby_song_mem_zalloc(m, sizeof(*po->mixlist) * n);
	if (v->opt.midi_events)
		po->pending = (uint8_t *)tabby_song_mem_zalloc(m, IT_MIDI_PENDING);
	if (!po->v || !po->live || !po->recs || !po->edges || !po->blocks || !po->mt || !po->mixlist
	    || (v->opt.midi_events && !po->pending))
		return TABBY_PLAYER_ERR_NOMEM;
	po->en.v = po->v;
	po->en.voices = v->count;
	po->en.recs = po->recs;
	po->en.edges = po->edges;
	po->en.pool = 1;
	po->en.user = v;
	po->en.moved = moved;
	po->en.midi.mt = po->mt;
	po->en.midi.pending = po->pending;
	po->en.midi.pending_size = po->pending ? IT_MIDI_PENDING : 0;
	po->en.rng = v->opt.seed ? v->opt.seed : 0x9E3779B9u;
	po->en.last_moved = -1;
	/* an empty song's values */
	po->settings.mixing_volume = 48;
	po->settings.pan_separation = 128;
	po->settings.global_volume = 128;
	po->en.settings = &po->settings;
	tabby_song_default_macros(po->macros);
	po->en.macros = po->macros;
	po->en.compat = TABBY_COMPAT_ALL;
	po->en.tracker_compat = v->opt.tracker_compat != 0;
	po->en.gvol = po->en.pgvol = 128;
	po->en.tempo = 125;
	po->speed = 6;
	read_mixing(po, &v->opt);
	for (s = 0; s < v->count; s++)
		it_voice_init(&po->en, &po->v[s]);
	return TABBY_PLAYER_OK;
}

static int options(tabby_preview *v, const struct tabby_preview_options *o)
{
	struct it_pool *po = pool_of(v);
	int s;

	if (o->seed != v->opt.seed)
		po->en.rng = o->seed ? o->seed : 0x9E3779B9u;
	if (o->rate != v->opt.rate || o->channels != v->opt.channels) {
		/* the voices go without leaving anything */
		for (s = 0; s < v->count; s++)
			it_voice_init(&po->en, &po->v[s]);
		po->en.dry[0] = po->en.dry[1] = 0;
	}
	read_mixing(po, o);
	return TABBY_PLAYER_OK;
}

static uint32_t mapped(const tabby_preview *v, const struct preview_note *n)
{
	const struct tabby_song_instrument *I = tabby_song_instruments_get(n->insset, n->ins);

	(void)v;
	return I ? I->sample_map[n->n->cell.note - 1] : 0;
}

static void load(tabby_preview *v, int s, int r, const struct preview_note *n)
{
	struct it_pool *po = pool_of(v);
	const struct tabby_song_sample *smp = it_bank_sample(n->bank, n->smp);
	struct it_live *lv = &po->live[s];

	po->recs[r].insset = n->insset;
	po->recs[r].bank = n->bank;
	tabby_song_edge_it_fill(smp, &po->edges[r], po->blocks + (size_t)r * TABBY_EDGE_IT_BYTES);
	v->slots[s].flags = format_flags(smp);
	memset(lv, 0, sizeof(*lv));
	tabby_itr_it_cell(&n->n->cell, &lv->cell);
	lv->id = v->slots[s].id;
	lv->sample = n->n->sample;
	lv->direct = !n->ins;
	if (lv->direct)
		lv->cell.instrument = (uint16_t)n->smp;
	/* reserved, so that no old note moves here */
	it_voice_init(&po->en, &po->v[s]);
	po->v[s].front = v->slots[s].lane + 1;
}

/* The voice update after a tick's cell. first is the voice's own row tick. */
static void update(tabby_preview *v, int s)
{
	struct it_pool *po = pool_of(v);
	struct it_voice *w = &po->v[s];
	const int lane = v->slots[s].lane;

	po->en.t.tick_len = it_tick_length(po->en.rate, po->en.tempo);
	if (lane >= 0)
		it_live_update(&po->en, w, lane, &po->live[s]);
	else
		it_voice_update(&po->en, w, -1);
	it_voice_updated(w);
}

static void start(tabby_preview *v, int s, int old)
{
	struct it_pool *po = pool_of(v);
	struct it_voice *w = &po->v[s];
	struct it_live *lv = &po->live[s];
	const int lane = v->slots[s].lane;
	const int posting = po->en.midi.posting;

	/* from a note call, messages wait for the next render call */
	if (posting == IT_POST_NONE)
		po->en.midi.posting = IT_POST_KEEP;
	if (old >= 0) {
		struct it_voice *o = &po->v[old];

		/* the old note's action, for the new note's instrument */
		enter(v, old);
		po->en.rec = v->slots[s].rec;
		po->en.ninstruments = po->recs[v->slots[s].rec].insset
			? tabby_song_instruments_count(po->recs[v->slots[s].rec].insset) : 0;
		po->en.nsamples = tabby_song_bank_count(po->recs[v->slots[s].rec].bank);
		it_live_replace(&po->en, o, lane, lv);
		if (!o->front) {
			v->slots[old].lane = -1;
			/* a cut is heard now, not at the old note's next tick */
			if (!o->fade)
				v->slots[old].left = 0;
		}
	}
	enter(v, s);
	it_live_begin(&po->en, w, lv, po->speed);
	it_live_run(&po->en, w, lane, lv, 0);
	update(v, s);
	po->en.midi.posting = posting;
}

static void tick(tabby_preview *v, int s)
{
	struct it_pool *po = pool_of(v);
	struct it_voice *w = &po->v[s];
	struct it_live *lv = &po->live[s];
	struct preview_slot *p = &v->slots[s];

	enter(v, s);
	po->en.t.speed = po->speed;
	po->en.t.first = po->en.t.row_pass = 0;
	if (p->lane >= 0) {
		it_live_step(&po->en, w, p->lane, lv);
		if (lv->state == IT_LIVE_NONE) {
			/* empty rows follow, as they would in a song */
			memset(&lv->cell, 0, sizeof(lv->cell));
			p->row_over = 1;
			it_live_begin(&po->en, w, lv, po->speed);
		}
		it_live_run(&po->en, w, p->lane, lv, 0);
	}
	update(v, s);
	/* a released voice at volume 0 has nothing left to bring it back */
	if (p->released && p->row_over && !w->vol && !w->cur[0] && !w->cur[1])
		w->has_data = 0;
}

static uint32_t tick_frames(const tabby_preview *v)
{
	const uint32_t n = it_tick_length(pool_of(v)->en.rate, pool_of(v)->en.tempo);

	return n ? n : 1;
}

static int sounds(const tabby_preview *v, int s)
{
	const struct it_voice *w = &pool_of(v)->v[s];

	return w->has_data || w->tail[0] || w->tail[1];
}

static void off(tabby_preview *v, int s)
{
	struct it_pool *po = pool_of(v);
	struct it_voice *w = &po->v[s];
	int k;

	/* what it leaves decays, as after a note cut */
	for (k = 0; k < 2; k++)
		po->en.dry[k] = (int32_t)((uint32_t)po->en.dry[k] + (uint32_t)w->tail[k]);
	it_voice_init(&po->en, w);
}

static int end(tabby_preview *v, int s, int how)
{
	struct it_pool *po = pool_of(v);
	struct it_voice *w = &po->v[s];
	struct it_live *lv = &po->live[s];
	const struct preview_slot *p = &v->slots[s];

	if (p->state == PREVIEW_WAITING || (p->lane >= 0 && !p->row_over && !lv->sounded)) {
		lv->end = how + 1;
		return 0;
	}
	enter(v, s);
	po->en.midi.posting = IT_POST_KEEP;
	if (w->plen)
		it_end_note(&po->en, w, p->lane, how);
	po->en.midi.posting = IT_POST_NONE;
	if (how == TABBY_NOTE_STOP && p->lane >= 0) {
		/* nothing in the cell may start it again */
		memset(&lv->cell, 0, sizeof(lv->cell));
		it_live_begin(&po->en, w, lv, po->speed);
	}
	return 1;
}

static int steal(tabby_preview *v, int old)
{
	struct it_pool *po = pool_of(v);

	return it_free_voice(&po->en, &po->v[old]);
}

static void join(tabby_preview *v, int s)
{
	(void)v;
	(void)s;
}

static void leave(tabby_preview *v, const struct tabby_song_change *change)
{
	struct it_pool *po = pool_of(v);
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING)
			it_voice_leave(&po->en, &po->v[s], change, 0);
}

static void follow_samples(tabby_preview *v, const struct tabby_bank_change *c)
{
	struct it_pool *po = pool_of(v);
	int s, r;

	for (s = 0; s < v->count; s++) {
		struct it_live *lv = &po->live[s];

		if (v->slots[s].state == PREVIEW_FREE || v->recs[v->slots[s].rec].bank != c->bank)
			continue;
		lv->sample = tabby_new_number(c, lv->sample);
		if (lv->direct)
			lv->cell.instrument = (uint16_t)tabby_new_number(c, lv->cell.instrument);
	}
	for (r = 0; r < v->count; r++) {
		struct preview_record *rec = &v->recs[r];

		if (rec->bank != c->bank)
			continue;
		rec->smp = tabby_new_number(c, rec->smp);
		if (rec->smp >= 1 && rec->smp <= c->now.count && c->what[rec->smp - 1])
			tabby_song_edge_it_fill(&c->now.samples[rec->smp - 1], &po->edges[r],
				po->blocks + (size_t)r * TABBY_EDGE_IT_BYTES);
	}
	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING) {
			/* the mode the voice's instrument volume is worked out in */
			enter(v, s);
			it_voice_follow(&po->en, &po->v[s], c);
		}
}

static void follow(tabby_preview *v, const struct tabby_song_change *change)
{
	struct it_pool *po = pool_of(v);
	int s;

	if (change->bank)
		follow_samples(v, change->bank);
	for (s = 0; s < v->count && change->set; s++) {
		struct it_live *lv = &po->live[s];
		struct preview_record *rec = &v->recs[s];

		if (rec->insset == change->set->insset)
			rec->ins = tabby_new_instrument(change->set, rec->ins);
		if (v->slots[s].state != PREVIEW_FREE && v->recs[v->slots[s].rec].insset == change->set->insset && !lv->direct)
			lv->cell.instrument = (uint16_t)tabby_new_instrument(change->set, lv->cell.instrument);
	}
	for (s = 0; s < v->count && change->set; s++)
		if (v->slots[s].state == PREVIEW_PLAYING) {
			enter(v, s);
			it_voice_follow_instrument(&po->en, &po->v[s], change->set);
		}
}

static void let_go(tabby_preview *v, const struct tabby_let_go *g)
{
	struct it_pool *po = pool_of(v);
	int s;

	for (s = 0; g->stop && s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING)
			it_voice_let_go(&po->en, &po->v[s], g, 0);
}

static size_t render(tabby_preview *v, void *out, size_t frames, int format)
{
	struct it_pool *po = pool_of(v);
	struct it_engine *en = &po->en;
	const size_t bytes = (format == TABBY_PLAYER_S16 ? 2 : 4) * (size_t)en->channels;
	size_t done = 0;
	int s, count = 0;

	en->midi.posting = IT_POST_RING;
	en->midi.frame = 0;
	en->midi.at = v->frames;
	it_midi_post_pending(en);
	while (done < frames) {
		size_t most = frames - done;
		uint32_t n;

		if (most > IT_PIECE)
			most = IT_PIECE;
		if (most > IT_SUBCALL - done % IT_SUBCALL)
			most = IT_SUBCALL - done % IT_SUBCALL;
		en->midi.frame = (uint32_t)done;
		en->midi.at = v->frames + done;
		n = tabby_preview_due(v, (uint32_t)most);
		count = 0;
		for (s = 0; s < v->count; s++)
			if (v->slots[s].state == PREVIEW_PLAYING && sounds(v, s))
				po->mixlist[count++] = (uint16_t)s;
		it_mix_piece(en, po->mixlist, count, po->work, n);
		it_convert(en, po->work, (uint8_t *)out + done * bytes, n, format);
		tabby_preview_advance(v, n);
		done += n;
	}
	en->midi.posting = IT_POST_NONE;
	v->busy = en->dry[0] || en->dry[1];
	for (s = 0; s < v->count; s++)
		v->busy |= v->slots[s].state != PREVIEW_FREE;
	return done;
}

static void snapshot(const tabby_preview *v, int s, struct tabby_player_voice *out)
{
	const struct it_pool *po = pool_of(v);
	const struct it_voice *w = &po->v[s];
	const int lane = v->slots[s].lane;

	it_voice_snapshot(&po->en, w, lane >= 0 ? lane : w->owner - 1, lane < 0, out);
}

const struct preview_rules tabby_preview_it = {
	create, destroy, options, lend, keep, mapped, load, start, tick, tick_frames, sounds, off, end, steal, join, leave, follow, let_go, render, snapshot,
};
