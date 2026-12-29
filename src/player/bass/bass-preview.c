/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The preview pool under the BASS rules (SPEC-edit 6): an engine whose voices
 * each play a note on ticks of its own. BASS reads its own forms of samples and
 * instruments, which a player derives for the whole song. Here each record in
 * use has one of each, under the number of the record plus one. */

#include "bass-engine.h"
#include "player/preview-internal.h"

struct bass_pool {
	struct bass_engine en;
	struct bass_chan *ch;
	struct bass_live *live;
	/* 1-based, one per record */
	struct bass_instrument *instruments;
	struct bass_sample_info *samples;
	struct bass_smp *smp;
	struct bass_source *src;
	uint8_t *windows;          /* BASS_WINDOW_BYTES for each */
	struct tabby_bass_kind *kinds;  /* the song each was derived for, from 0 */
	struct tabby_bass_kind kind;   /* a followed song's */
	int gvol;                  /* and its global volume */
	int span_left;             /* mono: what's left of the current BASS read */
	/* the macros when no player lends its own */
	uint8_t sfx_macro[16];
	uint8_t zxx_macro[128][2];
};

static struct bass_pool *pool_of(const tabby_preview *v)
{
	return (struct bass_pool *)v->rule;
}

/* How BASS reads a sample's note with no song around it: as in a song of the
 * sample's format, with the defaults its files have */
static void format_kind(const struct tabby_song_sample *s, uint32_t b, struct tabby_bass_kind *k)
{
	const int format = s->origin == TABBY_SONG_FORMAT_MO3 ? s->made_from : s->origin;

	k->source = s->origin == TABBY_SONG_FORMAT_NONE ? TABBY_SONG_FORMAT_IT : s->origin;
	k->made_from = s->made_from;
	k->turned = 0;
	k->rule1x = (b & BASS_B_S3M_1X) != 0;
	switch (format) {
	case TABBY_SONG_FORMAT_XM:
		k->flags = BASS_FMT_LINEAR;
		break;
	case TABBY_SONG_FORMAT_S3M:
		k->flags = BASS_FMT_S3M | BASS_FMT_NOTXM;
		if (s->origin == TABBY_SONG_FORMAT_MO3)
			k->flags |= BASS_FMT_S3M_IN_MO3;
		break;
	case TABBY_SONG_FORMAT_MOD:
		k->flags = BASS_FMT_MOD | BASS_FMT_NOTXM;
		break;
	case TABBY_SONG_FORMAT_MTM:
		k->flags = BASS_FMT_NOTXM;
		break;
	default:
		k->flags = BASS_FMT_IT | BASS_FMT_NOTXM | BASS_FMT_GXXSHARES | BASS_FMT_ITNEW;
		/* an MO3 sample's tuning word is the C5 speed itself without linear slides */
		if (s->origin != TABBY_SONG_FORMAT_MO3 || s->mo3_word != s->c5speed)
			k->flags |= BASS_FMT_LINEAR;
		break;
	}
}

/* The rules a slot plays by */
static void enter(tabby_preview *v, int s)
{
	struct bass_pool *po = pool_of(v);
	const struct preview_slot *p = &v->slots[s];
	uint32_t flags = v->lent ? po->kind.flags : p->flags;

	/* XM's rules always have instruments; a sample alone is played as one that
	 * has none (struct bass_live) */
	if (flags & BASS_FMT_NOTXM)
		flags = p->insmode ? flags | BASS_FMT_INSTRUMENTS : flags & ~(uint32_t)BASS_FMT_INSTRUMENTS;
	po->en.flags = flags;
	po->en.gvol = v->lent ? po->gvol : flags & BASS_FMT_IT ? 128 : 64;
	/* no command changes it here, so a voice always has the pool's */
	po->ch[s].gvol = po->en.gvol;
}

static void fill(tabby_preview *v, int r, const struct tabby_song_sample *ss, struct tabby_bass_sample *info);

/* The song's pitch slides are of the other kind now, so the sounding voices, which hold their
 * pitch in the old one's units, stop. The notes that wait get their sample's new tuning. */
static void other_slides(tabby_preview *v, const struct tabby_bass_kind *kind)
{
	struct bass_pool *po = pool_of(v);
	int s;

	for (s = 0; s < v->count; s++) {
		const struct preview_slot *p = &v->slots[s];
		const struct preview_record *rec = &v->recs[p->rec];
		struct tabby_bass_sample info;

		if (p->state == PREVIEW_PLAYING && po->ch[s].v.on) {
			enter(v, s);
			bass_voice_stop(&po->en, &po->ch[s], 1);
		} else if (p->state == PREVIEW_WAITING && rec->smp >= 1 && rec->smp <= tabby_song_bank_count(rec->bank)) {
			po->kinds[p->rec].flags = kind->flags;
			po->kinds[p->rec].turned = kind->turned;
			fill(v, p->rec, &rec->bank->samples[rec->smp - 1], &info);
		}
	}
}

static void lend(tabby_preview *v)
{
	struct bass_pool *po = pool_of(v);
	struct tabby_player_view view;
	struct tabby_bass_kind kind;

	tabby_player_view(v->player, &view);
	bass_player_kind(view.bass, &kind);
	if (kind.source == po->kind.source && kind.made_from == po->kind.made_from
	    && ((kind.flags ^ po->kind.flags) & BASS_FMT_LINEAR))
		other_slides(v, &kind);
	bass_player_lend(view.bass, &po->en, &po->kind);
	po->gvol = po->en.gvol;
	bass_set_piece(&po->en);
}

static void keep(tabby_preview *v)
{
	struct bass_pool *po = pool_of(v);

	memmove(po->sfx_macro, po->en.sfx_macro, sizeof(po->sfx_macro));
	memmove(po->zxx_macro, po->en.zxx_macro, sizeof(po->zxx_macro));
	po->en.sfx_macro = po->sfx_macro;
	po->en.zxx_macro = (const uint8_t (*)[2])po->zxx_macro;
}

/* With no song: an empty one's mixing volume, 48, and four channels */
static void own_gain(tabby_preview *v, const struct tabby_preview_options *o)
{
	struct bass_engine *en = &pool_of(v)->en;
	int x;

	en->b = o->flags;
	bass_pitch_tables(en);
	bass_gain_law(en->b, BASS_FMT_IT | BASS_FMT_NOTXM, CLAMP(o->amplify, 0, 100), tabby_bass_level(48), 4, &x,
		&en->shift, &en->multiplier);
}

static int acc_values(unsigned rate)
{
	return (int)(rate >> 6) * 4 + 4;
}

static void set_channels(struct bass_engine *en, int channels)
{
	en->chans = channels;
	en->acc_frames = en->acc_values / channels;
	bass_set_piece(en);
}

static void destroy(tabby_preview *v)
{
	struct bass_pool *po = pool_of(v);
	const size_t n = (size_t)v->count;
	struct tabby_song_mem *m = &v->mem;

	if (!po)
		return;
	tabby_song_mem_free(m, po->ch, sizeof(*po->ch) * n);
	tabby_song_mem_free(m, po->live, sizeof(*po->live) * n);
	tabby_song_mem_free(m, po->instruments, sizeof(*po->instruments) * (n + 1));
	tabby_song_mem_free(m, po->samples, sizeof(*po->samples) * (n + 1));
	tabby_song_mem_free(m, po->smp, sizeof(*po->smp) * (n + 1));
	tabby_song_mem_free(m, po->src, sizeof(*po->src) * (n + 1));
	tabby_song_mem_free(m, po->windows, (size_t)BASS_WINDOW_BYTES * n);
	tabby_song_mem_free(m, po->kinds, sizeof(*po->kinds) * n);
	tabby_song_mem_free(m, po->en.acc, sizeof(int32_t) * (size_t)po->en.acc_room);
	tabby_song_mem_free(m, po, sizeof(*po));
	v->rule = NULL;
}

static int create(tabby_preview *v)
{
	const size_t n = (size_t)v->count;
	struct tabby_song_mem *m = &v->mem;
	struct bass_pool *po = (struct bass_pool *)tabby_song_mem_zalloc(m, sizeof(*po));
	struct bass_engine *en;
	int i;

	v->rule = po;
	if (!po)
		return TABBY_PLAYER_ERR_NOMEM;
	en = &po->en;
	po->ch = (struct bass_chan *)tabby_song_mem_zalloc(m, sizeof(*po->ch) * n);
	po->live = (struct bass_live *)tabby_song_mem_zalloc(m, sizeof(*po->live) * n);
	po->instruments = (struct bass_instrument *)tabby_song_mem_zalloc(m, sizeof(*po->instruments) * (n + 1));
	po->samples = (struct bass_sample_info *)tabby_song_mem_zalloc(m, sizeof(*po->samples) * (n + 1));
	po->smp = (struct bass_smp *)tabby_song_mem_zalloc(m, sizeof(*po->smp) * (n + 1));
	po->src = (struct bass_source *)tabby_song_mem_zalloc(m, sizeof(*po->src) * (n + 1));
	po->windows = (uint8_t *)tabby_song_mem_zalloc(m, (size_t)BASS_WINDOW_BYTES * n);
	po->kinds = (struct tabby_bass_kind *)tabby_song_mem_zalloc(m, sizeof(*po->kinds) * n);
	en->acc_values = acc_values(v->opt.rate);
	en->acc_room = acc_values(MAX(v->opt.rate, v->opt.max_rate));
	en->acc = (int32_t *)tabby_song_mem_zalloc(m, sizeof(int32_t) * (size_t)en->acc_room);
	if (!po->ch || !po->live || !po->instruments || !po->samples || !po->smp || !po->src || !po->windows || !po->kinds
	    || !en->acc)
		return TABBY_PLAYER_ERR_NOMEM;
	en->rate = v->opt.rate;
	en->instruments = po->instruments;
	en->samples = po->samples;
	en->smp = po->smp;
	en->src = po->src;
	en->ninstruments = en->nsamples = en->nsmp = v->count;
	en->bg = po->ch;
	en->nbg = en->bg_top = v->count;
	en->rng = v->opt.seed;
	bass_build_pantab(en->pantab, 50);
	/* an empty song's values */
	en->separation = 128;
	en->speed = 6;
	en->tempo = 125;
	/* IT's macros as BASS has them: SF0 is the cutoff, Z80 to Z8F the resonance */
	memset(po->sfx_macro, 0xFF, sizeof(po->sfx_macro));
	po->sfx_macro[0] = 0;
	for (i = 0; i < 128; i++) {
		po->zxx_macro[i][0] = i < 16 ? 1 : 0xFF;
		po->zxx_macro[i][1] = (uint8_t)(i < 16 ? i * 8 : 0);
	}
	en->sfx_macro = po->sfx_macro;
	en->zxx_macro = (const uint8_t (*)[2])po->zxx_macro;
	own_gain(v, &v->opt);
	set_channels(en, v->opt.channels);
	return TABBY_PLAYER_OK;
}

static int options(tabby_preview *v, const struct tabby_preview_options *o)
{
	struct bass_pool *po = pool_of(v);
	struct bass_engine *en = &po->en;
	int s;

	if (o->rate != en->rate && v->opt.max_rate) {
		memset(en->acc, 0, sizeof(int32_t) * (size_t)en->acc_values);
		en->acc_values = acc_values(o->rate);
		en->rate = o->rate;
	} else if (o->rate != en->rate) {
		const int values = acc_values(o->rate);
		int32_t *acc = (int32_t *)tabby_song_mem_zalloc(&v->mem, sizeof(int32_t) * (size_t)values);

		if (!acc)
			return TABBY_PLAYER_ERR_NOMEM;
		tabby_song_mem_free(&v->mem, en->acc, sizeof(int32_t) * (size_t)en->acc_room);
		en->acc = acc;
		en->acc_values = en->acc_room = values;
		en->rate = o->rate;
	} else if (o->channels != en->chans) {
		memset(en->acc, 0, sizeof(int32_t) * (size_t)en->acc_values);
	}
	if (o->rate != v->opt.rate || o->channels != en->chans) {
		/* the voices go without leaving anything */
		for (s = 0; s < v->count; s++)
			po->ch[s].v.on = 0;
		en->pending = po->span_left = en->acc_used = 0;
	}
	if (o->seed != v->opt.seed)
		en->rng = o->seed;
	/* a song's gain and flags stay while the pool has them */
	if (!v->lent)
		own_gain(v, o);
	set_channels(en, o->channels);
	return TABBY_PLAYER_OK;
}

/* BASS reads the stored records, which can name another sample than the
 * instrument the importers made */
static uint32_t mapped(const tabby_preview *v, const struct preview_note *n)
{
	const uint32_t count = tabby_song_bank_count(n->bank);
	const struct tabby_song_instrument *I = tabby_song_instruments_get(n->insset, n->ins);
	const uint32_t s = I ? I->sample_map[n->n->cell.note - 1] : 0;
	struct tabby_bass_kind kind = pool_of(v)->kind;
	struct tabby_bass_instrument ins;
	struct tabby_bass_cell cell;

	if (!count)
		return 0;
	if (!v->lent)
		format_kind(&n->bank->samples[s >= 1 && s <= count ? s - 1 : 0], pool_of(v)->en.b, &kind);
	tabby_bass_note_cell(&kind, &n->n->cell, &cell);
	if (cell.note < 1 || cell.note > 120 || !tabby_bass_instrument_record(&kind, n->insset, n->ins, count, &ins))
		return 0;
	return ins.sample_map[cell.note - 1];
}

/* Fills record r for a sample. The kind is the one it was loaded with. */
static void fill(tabby_preview *v, int r, const struct tabby_song_sample *ss, struct tabby_bass_sample *info)
{
	struct bass_pool *po = pool_of(v);
	struct bass_engine *en = &po->en;
	const struct tabby_bass_kind *kind = &po->kinds[r];
	struct tabby_edge_override ov[TABBY_EDGE_BASS_MAX];
	struct bass_smp *smp = &po->smp[r + 1];
	uint32_t count;

	tabby_bass_sample_record(kind, en->b & BASS_B_PITCH_1X ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20, ss, info);
	bass_copy_sample(info, &po->samples[r + 1]);
	/* an AdLib sample has none and doesn't play, whatever the record held before */
	memset(smp, 0, sizeof(*smp));
	count = tabby_song_sample_has_edges(ss) ? tabby_song_edge_bass_list(ss, ov) : 0;
	if ((count || ss->ownership == TABBY_POINTS_LET_GO) && bass_smp_setup(smp, ss, en->b, kind->flags, ov, count)) {
		smp->win = (int16_t *)(void *)(po->windows + (size_t)r * BASS_WINDOW_BYTES);
		bass_smp_window(smp, en->b, ov, count);
	}
}

static void load(tabby_preview *v, int s, int r, const struct preview_note *n)
{
	struct bass_pool *po = pool_of(v);
	struct bass_engine *en = &po->en;
	struct preview_slot *p = &v->slots[s];
	const struct tabby_song_sample *ss = &n->bank->samples[n->smp - 1];
	const int num = r + 1;
	struct bass_live *lv = &po->live[s];
	struct tabby_bass_kind kind = po->kind;
	struct tabby_bass_sample info;
	struct tabby_bass_instrument ins;
	struct tabby_bass_cell cell;
	struct tabby_song_cell in = n->n->cell;

	if (!v->lent)
		format_kind(ss, po->en.b, &kind);
	p->flags = kind.flags;
	p->insmode = n->ins != 0;
	enter(v, s);

	po->src[num].set = n->insset;
	po->src[num].bank = n->bank;
	po->src[num].ins = (int)n->ins;
	po->src[num].smp = (int)n->smp;
	po->kinds[r] = kind;
	fill(v, r, ss, &info);

	tabby_bass_note_cell(&kind, &in, &cell);
	memset(lv, 0, sizeof(*lv));
	bass_copy_cell(&cell, &lv->cell);
	lv->cell.instr = (uint16_t)num;
	lv->id = p->id;
	lv->direct = !n->ins;
	if (n->ins) {
		tabby_bass_instrument_record(&kind, n->insset, n->ins, tabby_song_bank_count(n->bank), &ins);
		bass_copy_instrument(&ins, &po->instruments[num]);
		lv->sample = num;
	}
	bass_chan_init(en, &po->ch[s], p->lane, 64, 128);
	po->ch[s].front = 1;
}

static void run(tabby_preview *v, int s)
{
	struct bass_pool *po = pool_of(v);
	struct bass_chan *ch = &po->ch[s];

	if (v->slots[s].lane >= 0) {
		bass_live_run(&po->en, ch, &po->live[s]);
		bass_period_limits(&po->en, ch);
	}
	bass_voice_tick(&po->en, ch);
}

static void start(tabby_preview *v, int s, int old)
{
	struct bass_pool *po = pool_of(v);

	if (old >= 0) {
		enter(v, old);
		bass_live_replace(&po->en, &po->ch[old]);
		if (!po->ch[old].front)
			v->slots[old].lane = -1;
	}
	enter(v, s);
	bass_live_begin(&po->ch[s], &po->live[s]);
	run(v, s);
}

static void tick(tabby_preview *v, int s)
{
	struct bass_pool *po = pool_of(v);
	struct bass_chan *ch = &po->ch[s];
	struct bass_live *lv = &po->live[s];
	struct preview_slot *p = &v->slots[s];
	const int silent = ch->vv_zero;

	enter(v, s);
	bass_tick_begin(ch);
	if (p->lane >= 0) {
		bass_live_step(&po->en, ch, lv);
		if (lv->state == BASS_LIVE_NONE) {
			/* empty rows follow, as they would in a song */
			memset(&lv->cell, 0, sizeof(lv->cell));
			p->row_over = 1;
			bass_live_begin(ch, lv);
		}
	}
	run(v, s);
	/* A released voice at volume 0 has nothing left to bring it back. BASS lets
	 * it run on in a song. */
	if (silent && ch->vv_zero && p->released && (p->lane < 0 || p->row_over) && (!ch->vol || (ch->fading && !ch->fade)))
		ch->v.on = 0;
}

static uint32_t tick_frames(const tabby_preview *v)
{
	const struct bass_engine *en = &pool_of(v)->en;
	const int n = (int)(en->rate * 125 / ((unsigned)en->tempo * 50));

	return n > 0 ? (uint32_t)n : 1;
}

static int sounds(const tabby_preview *v, int s)
{
	return pool_of(v)->ch[s].v.on;
}

static void off(tabby_preview *v, int s)
{
	struct bass_pool *po = pool_of(v);

	bass_voice_stop(&po->en, &po->ch[s], 1);
	po->ch[s].front = 0;
}

static int end(tabby_preview *v, int s, int how)
{
	struct bass_pool *po = pool_of(v);
	struct bass_chan *ch = &po->ch[s];
	struct bass_live *lv = &po->live[s];
	const struct preview_slot *p = &v->slots[s];

	if (p->state == PREVIEW_WAITING || (p->lane >= 0 && !p->row_over && !lv->sounded)) {
		lv->end = how + 1;
		return 0;
	}
	enter(v, s);
	if (ch->v.on)
		bass_end_note(&po->en, ch, how);
	if (how == TABBY_NOTE_STOP && p->lane >= 0) {
		/* nothing in the cell may start it again */
		memset(&lv->cell, 0, sizeof(lv->cell));
		bass_live_begin(ch, lv);
	}
	return 1;
}

/* BASS drops an old note that finds no voice */
static int steal(tabby_preview *v, int old)
{
	(void)v;
	return old;
}

/* Mono: frames past the ones delivered are mixed already. A note that starts
 * among them is mixed into them here; its clocks count from their end. */
static void join(tabby_preview *v, int s)
{
	struct bass_pool *po = pool_of(v);
	struct preview_slot *p = &v->slots[s];
	int at = (int)p->wait;

	if (at >= po->en.pending) {
		p->wait -= (uint32_t)po->en.pending;
		return;
	}
	tabby_preview_start(v, s);
	while (at < po->en.pending && p->state == PREVIEW_PLAYING) {
		const int n = MIN((int)p->left, po->en.pending - at);

		if (po->ch[s].v.on) {
			bass_mix_voice(&po->en, &po->ch[s].v, po->en.acc + at * po->en.chans, n);
			po->en.acc_used = MAX(po->en.acc_used, at + n);
		}
		at += n;
		p->left -= (uint32_t)n;
		if (!p->left)
			tabby_preview_tick(v, s);
	}
}

static void mix(tabby_preview *v, int n)
{
	struct bass_pool *po = pool_of(v);
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING)
			bass_mix_chan(&po->en, &po->ch[s], n);
	tabby_preview_advance(v, (uint32_t)n);
}

/* As the player's render_mono (SPEC-player-bass 6.6) */
static void render_mono(tabby_preview *v, void *out, size_t frames, int format)
{
	struct bass_pool *po = pool_of(v);
	struct bass_engine *en = &po->en;
	const int span = frames >= 4 ? (int)MIN(frames, (size_t)0x40000000) & ~1 : 2;
	size_t done = 0;

	while (done < frames) {
		int p, k;

		if (en->pending) {
			k = (int)MIN((size_t)en->pending, frames - done);
			bass_convert(en, out, done, k, format);
			en->pending -= k;
			done += (size_t)k;
			continue;
		}
		if (po->span_left <= 0)
			po->span_left = span;
		p = (int)tabby_preview_due(v, (uint32_t)MIN(po->span_left, en->piece));
		mix(v, p);
		po->span_left -= p;
		k = (int)MIN((size_t)p, frames - done);
		bass_convert(en, out, done, k, format);
		en->pending = p - k;
		done += (size_t)k;
	}
}

static void leave(tabby_preview *v, const struct tabby_song_change *change)
{
	const struct tabby_bank_change *c = change->bank;
	struct bass_pool *po = pool_of(v);
	int s;

	for (s = 0; s < v->count; s++) {
		struct bass_chan *ch = &po->ch[s];
		const struct preview_record *rec = &v->recs[v->slots[s].rec];
		uint32_t n;

		if (v->slots[s].state != PREVIEW_PLAYING || !ch->v.on)
			continue;
		enter(v, s);
		if (change->set && rec->insset == change->set->insset && tabby_instrument_gone(change->set, rec->ins)) {
			bass_voice_stop(&po->en, ch, 1);
			continue;
		}
		if (!c || rec->bank != c->bank)
			continue;
		n = tabby_new_number(c, rec->smp);
		if ((n >= 1 && n <= c->now.count && (c->now.samples[n - 1].flags & TABBY_SAMPLE_ADLIB))
		    || !tabby_voice_goes_on(c, rec->smp, (int32_t)ch->v.pos, !ch->keyon))
			bass_voice_stop(&po->en, ch, 1);
	}
}

/* Without a player to follow, a sample's units come from its own fields, so an edit can
 * change them. The notes that wait take the new ones, unless a playing note is on the same
 * record. */
static void new_units(tabby_preview *v, int r, const struct tabby_song_sample *ss)
{
	struct bass_pool *po = pool_of(v);
	int s;

	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_PLAYING && v->slots[s].rec == r)
			return;
	format_kind(ss, po->en.b, &po->kinds[r]);
	for (s = 0; s < v->count; s++)
		if (v->slots[s].state == PREVIEW_WAITING && v->slots[s].rec == r)
			v->slots[s].flags = po->kinds[r].flags;
}

static void follow_samples(tabby_preview *v, const struct tabby_bank_change *c)
{
	struct bass_pool *po = pool_of(v);
	int s, r;

	for (r = 0; r < v->count; r++) {
		struct preview_record *rec = &v->recs[r];
		const int gvol = po->samples[r + 1].global_volume, stereo = po->smp[r + 1].stereo;
		struct tabby_bass_sample info;

		if (rec->bank != c->bank)
			continue;
		rec->smp = tabby_new_number(c, rec->smp);
		po->src[r + 1].smp = (int)rec->smp;
		/* a note that waits plays nothing when its sample has gone */
		if (rec->smp < 1)
			memset(&po->smp[r + 1], 0, sizeof(po->smp[r + 1]));
		if (rec->smp < 1 || rec->smp > c->now.count || !c->what[rec->smp - 1])
			continue;
		if (!v->lent)
			new_units(v, r, &c->now.samples[rec->smp - 1]);
		fill(v, r, &c->now.samples[rec->smp - 1], &info);
		for (s = 0; s < v->count; s++)
			if (v->slots[s].state == PREVIEW_PLAYING && v->slots[s].rec == r && po->ch[s].v.on) {
				enter(v, s);
				bass_voice_follow(&po->en, &po->ch[s], c->what[rec->smp - 1], gvol, po->samples[r + 1].global_volume,
					stereo);
			}
	}
}

static void follow(tabby_preview *v, const struct tabby_song_change *change)
{
	struct bass_pool *po = pool_of(v);
	int s, r;

	if (change->bank)
		follow_samples(v, change->bank);
	for (r = 0; r < v->count && change->set; r++) {
		struct preview_record *rec = &v->recs[r];
		const struct bass_instrument was = po->instruments[r + 1];
		struct tabby_bass_instrument ins;

		if (rec->insset != change->set->insset || !rec->ins)
			continue;
		rec->ins = tabby_new_instrument(change->set, rec->ins);
		po->src[r + 1].ins = (int)rec->ins;
		if (!tabby_bass_instrument_record(&po->kinds[r], rec->insset, rec->ins, tabby_song_bank_count(rec->bank), &ins))
			memset(&ins, 0, sizeof(ins));
		bass_copy_instrument(&ins, &po->instruments[r + 1]);
		for (s = 0; s < v->count; s++)
			if (v->slots[s].state == PREVIEW_PLAYING && v->slots[s].rec == r && po->ch[s].v.on && po->ch[s].ip) {
				enter(v, s);
				bass_voice_follow_instrument(&po->en, &po->ch[s], &was);
				if (po->ch[s].av_ip)
					bass_voice_follow_autovibrato(&po->ch[s], &was);
			}
	}
}

static void let_go(tabby_preview *v, const struct tabby_let_go *g)
{
	struct bass_pool *po = pool_of(v);
	int s, r;

	for (r = 0; r < v->count; r++) {
		const struct preview_record *rec = &v->recs[r];

		if (rec->bank != g->bank || (g->n && rec->smp != g->n))
			continue;
		for (s = 0; g->stop && s < v->count; s++)
			if (v->slots[s].state == PREVIEW_PLAYING && v->slots[s].rec == r && po->ch[s].v.on) {
				enter(v, s);
				bass_voice_stop(&po->en, &po->ch[s], 1);
			}
		if (tabby_lets_go(g, rec->smp))
			po->smp[r + 1].data = NULL;
	}
}

static size_t render(tabby_preview *v, void *out, size_t frames, int format)
{
	struct bass_pool *po = pool_of(v);
	struct bass_engine *en = &po->en;
	size_t done = 0;
	int s;

	if (en->chans == 1)
		render_mono(v, out, frames, format);
	else
		while (done < frames) {
			int n = (int)tabby_preview_due(v, (uint32_t)MIN(frames - done, (size_t)0x40000000));

			/* pieces start again at each tick, as a player's do */
			while (n > 0) {
				const int p = MIN(n, en->piece);

				mix(v, p);
				bass_convert(en, out, done, p, format);
				done += (size_t)p;
				n -= p;
			}
		}
	/* fades can be mixed ahead of the last frame delivered */
	v->busy = en->acc_used > 0;
	for (s = 0; s < v->count; s++)
		v->busy |= v->slots[s].state != PREVIEW_FREE;
	return frames;
}

static void snapshot(const tabby_preview *v, int s, struct tabby_player_voice *out)
{
	const struct bass_pool *po = pool_of(v);
	const struct preview_record *r = &v->recs[v->slots[s].rec];

	bass_voice_snapshot(&po->en, &po->ch[s], out);
	out->sample = r->smp;
	out->bank = r->bank;
	out->instrument = r->ins;
	out->instruments = r->insset;
	bass_voice_level(&po->ch[s], tabby_song_bank_sample(r->bank, r->smp), out);
}

const struct preview_rules tabby_preview_bass = {
	create, destroy, options, lend, keep, mapped, load, start, tick, tick_frames, sounds, off, end, steal, join, leave, follow, let_go, render, snapshot,
};
