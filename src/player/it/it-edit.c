/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player's side of an edit (SPEC-edit 2.3, 2.4, 3.3 and
 * SPEC-player-it-seek 3.6): the changed patterns' cells, the order list with
 * the restart rewrite, and a row-visit record of the new size are derived
 * beside the ones that are playing, and the commit swaps them. */

#include <string.h>

#include "player/it/it.h"

struct it_edit {
	/* after the commit these hold what was replaced */
	struct tabby_itr_song itr;
	uint32_t *row_at;
	uint8_t *bits;
	uint32_t orders, total;
	uint8_t made[30];        /* the patterns itr doesn't share with the other form */
	int layout;              /* the orders or their row counts changed, so the record does */
	int flow;                /* the song can take another path or time */
	int keep, follow;        /* the order list was edited, and what the position does */
	int map[256];            /* the new number of each old order, or -1 */
};

/* A pattern the restart rewrite copied is the pattern it's a copy of */
static unsigned entry_of(const struct tabby_itr_song *s, uint32_t order)
{
	const unsigned e = s->orders[order];

	return s->copy_of >= 0 && (int)e == s->jump_pattern ? (unsigned)s->copy_of : e;
}

static uint32_t rows_of(const struct tabby_itr_song *s, uint32_t order)
{
	const unsigned e = s->orders[order];

	return e < 240 ? it_song_rows(s, e) : 0;
}

struct pair {
	const struct tabby_itr_song *old, *now;
};

static int alike(const void *ctx, uint32_t old, uint32_t now)
{
	const struct pair *p = (const struct pair *)ctx;

	return entry_of(p->old, old) == entry_of(p->now, now) && rows_of(p->old, old) == rows_of(p->now, now);
}

/* A, B, C, S and T: what decides the rows a song plays and how long they
 * take, apart from the row counts */
static int flow_effect(const struct tabby_itr_cell *c)
{
	return c->ft == TABBY_ITR_FX_A || c->ft == TABBY_ITR_FX_A + ('B' - 'A') || c->ft == TABBY_ITR_FX_A + ('C' - 'A')
		|| c->ft == TABBY_ITR_FX_A + ('S' - 'A') || c->ft == TABBY_ITR_FX_A + ('T' - 'A');
}

static int flow_differs(const struct tabby_itr_pattern *a, const struct tabby_itr_pattern *b)
{
	static const struct tabby_itr_cell none;
	const uint32_t width = a->width > b->width ? a->width : b->width;
	int32_t r;
	uint32_t c;

	if (a->rows != b->rows)
		return 1;
	for (r = 0; r < a->rows; r++)
		for (c = 0; c < width; c++) {
			const struct tabby_itr_cell *x = c < a->width ? &a->cells[(size_t)r * a->width + c] : &none;
			const struct tabby_itr_cell *y = c < b->width ? &b->cells[(size_t)r * b->width + c] : &none;

			if ((flow_effect(x) || flow_effect(y)) && (x->ft != y->ft || x->fp != y->fp))
				return 1;
		}
	return 0;
}

static size_t bits_bytes(uint32_t total)
{
	return (total + 7) / 8 + 1;
}

void it_player_edit_finish(struct it_player *ip)
{
	struct it_edit *ed = ip->edit;

	if (!ed)
		return;
	if (ed->itr.mem)
		tabby_itr_free_patterns(&ed->itr, ed->made);
	if (ed->row_at)
		tabby_song_mem_free(ip->mem, ed->row_at, sizeof(uint32_t) * (ed->orders + 1));
	if (ed->bits)
		tabby_song_mem_free(ip->mem, ed->bits, bits_bytes(ed->total));
	tabby_song_mem_free(ip->mem, ed, sizeof(*ed));
	ip->edit = NULL;
}

int it_player_edit_prepare(struct it_player *ip, const struct tabby_song_change *ch)
{
	struct it_edit *ed = tabby_song_mem_zalloc(ip->mem, sizeof(*ed));
	struct pair pair;
	uint32_t o, p;

	if (!ed)
		return TABBY_SONG_ERR_NOMEM;
	ip->edit = ed;
	if (tabby_itr_update(&ip->itr, ch->now, ch->changed, ip->mem, &ed->itr, ed->made) != TABBY_SONG_OK) {
		ed->itr.mem = NULL;
		it_player_edit_finish(ip);
		return TABBY_SONG_ERR_NOMEM;
	}
	ed->keep = ch->orders && ch->position == TABBY_KEEP_ORDER_NUMBER;
	ed->follow = ch->orders && ch->position == TABBY_FOLLOW_MUSIC;
	ed->orders = it_order_count(ed->itr.orders);
	pair.old = &ip->itr;
	pair.now = &ed->itr;
	tabby_match_orders(ip->order_count, ed->orders, alike, &pair, ed->map);

	ed->flow = memcmp(ip->itr.orders, ed->itr.orders, sizeof(ed->itr.orders)) != 0;
	for (p = 0; p < 240 && !ed->flow; p++)
		if ((ed->made[p >> 3] >> (p & 7)) & 1)
			ed->flow = flow_differs(&ip->itr.pat[p], &ed->itr.pat[p]);

	ed->layout = ed->orders != ip->order_count;
	for (o = 0; o < ed->orders && !ed->layout; o++)
		ed->layout = !alike(&pair, o, o);
	if (!ed->layout)
		return TABBY_SONG_OK;
	ed->row_at = tabby_song_mem_alloc(ip->mem, sizeof(uint32_t) * (ed->orders + 1));
	if (ed->row_at) {
		ed->row_at[0] = 0;
		for (o = 0; o < ed->orders; o++)
			ed->row_at[o + 1] = ed->row_at[o] + rows_of(&ed->itr, o);
		ed->total = ed->row_at[ed->orders];
		ed->bits = tabby_song_mem_zalloc(ip->mem, bits_bytes(ed->total));
	}
	if (!ed->row_at || !ed->bits) {
		it_player_edit_finish(ip);
		return TABBY_SONG_ERR_NOMEM;
	}
	return TABBY_SONG_OK;
}

/* Moves the marks and loop entries of the matched orders into the new record */
static void move_record(struct it_player *ip, struct it_edit *ed)
{
	struct it_record *r = &ip->rec, old = *r;
	uint32_t o, i, kept = 0;

	for (o = 0; o < old.orders; o++) {
		const uint32_t n = old.row_at[o + 1] - old.row_at[o];

		if (ed->map[o] < 0)
			continue;
		for (i = 0; i < n; i++) {
			const uint32_t from = old.row_at[o] + i, to = ed->row_at[ed->map[o]] + i;

			if ((old.bits[from >> 3] >> (from & 7)) & 1)
				ed->bits[to >> 3] |= (uint8_t)(1u << (to & 7));
		}
	}
	for (i = 0; i < r->count; i++) {
		const int to = r->list[i].order < old.orders ? ed->map[r->list[i].order] : -1;

		if (to < 0)
			continue;
		r->list[kept] = r->list[i];
		r->list[kept++].order = (uint16_t)to;
	}
	r->count = kept;
	/* the list keeps the room it has */
	if (r->room > r->phys)
		r->room = r->phys;
	r->bits = ed->bits;
	r->row_at = ed->row_at;
	r->orders = ed->orders;
	r->total = ed->total;
	ed->bits = old.bits;
	ed->row_at = old.row_at;
	ed->orders = old.orders;
	ed->total = old.total;
}

static uint32_t moved(const struct it_player *ip, const struct it_edit *ed, uint32_t order)
{
	return order < ip->order_count && ed->map[order] >= 0 ? (uint32_t)ed->map[order] : order;
}

void it_player_edit_commit(struct it_player *ip)
{
	struct it_edit *ed = ip->edit;
	struct tabby_itr_song itr;
	uint32_t orders;
	int replaced;

	if (!ed)
		return;
	orders = ed->orders;
	/* the music under the playing order number isn't what it was */
	replaced = ip->cur_order < ip->order_count && ed->map[ip->cur_order] != (int)ip->cur_order;
	if (ed->follow) {
		const uint32_t to = moved(ip, ed, ip->cur_order);

		/* a jump that's waiting has its target in next_order + 1 */
		ip->next_order = ip->next_order == ip->cur_order ? to : moved(ip, ed, ip->next_order + 1) - 1;
		ip->cur_order = to;
		ip->reported_order = (int)moved(ip, ed, (uint32_t)ip->reported_order);
		if (ip->queued >= 0)
			ip->queued = (int)moved(ip, ed, (uint32_t)ip->queued);
	}
	/* the pattern that's playing may be the rewrite's copy, whose number is
	 * the rewrite's to choose */
	if (ip->itr.copy_of >= 0 && (int)ip->cur_pattern == ip->itr.jump_pattern)
		ip->cur_pattern = (uint32_t)(ed->itr.copy_of == ip->itr.copy_of ? ed->itr.jump_pattern : ip->itr.copy_of);
	if (ed->layout)
		move_record(ip, ed);
	if (ed->keep && replaced)
		it_record_clear(&ip->rec);
	itr = ip->itr;
	ip->itr = ed->itr;
	ed->itr = itr;
	ip->order_count = orders;
	if (ed->flow)
		ip->dur_unknown = 1;
}

/* ------------------------------------------------------------------------ */
/* Edited samples and instruments (SPEC-edit 7.2, 8.1) */

static int voice_muted(const struct it_player *ip, int i)
{
	const int ch = i < IT_CHANNELS ? i : ip->v[i].owner - 1;

	return ch >= 0 && ((ip->en.muted >> ch) & 1);
}

void it_player_leave(struct it_player *ip, const struct tabby_song_change *change)
{
	int i;

	for (i = 0; i < IT_VOICES; i++)
		it_voice_leave(&ip->en, &ip->v[i], change, voice_muted(ip, i));
}

void it_player_let_go(struct it_player *ip, const struct tabby_let_go *g)
{
	int i;

	for (i = 0; i < IT_VOICES; i++)
		it_voice_let_go(&ip->en, &ip->v[i], g, voice_muted(ip, i));
}

void it_player_follow(struct it_player *ip, const struct tabby_bank_change *c, int own)
{
	/* in sample mode the channels' instrument numbers are samples */
	const int numbers = own && c->moved && c->renumbered && !(ip->en.song_flags & TABBY_SONG_INSTRUMENTS);
	int i;

	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		it_voice_follow(&ip->en, v, c);
		if (i >= IT_CHANNELS || !own || !c->moved)
			continue;
		if (numbers) {
			if (v->lastins > 0)
				v->lastins = (int)tabby_new_number(c, (uint32_t)v->lastins);
			v->pins = (int)tabby_new_number(c, (uint32_t)v->pins);
			v->r_ins = (int)tabby_new_number(c, (uint32_t)v->r_ins);
		}
		if (numbers || ip->live[i].direct)
			ip->live[i].cell.instrument = (uint16_t)tabby_new_number(c, ip->live[i].cell.instrument);
		ip->live[i].sample = tabby_new_number(c, ip->live[i].sample);
	}
	ip->en.nsamples = tabby_song_bank_count(ip->recs[0].bank);
}

void it_player_follow_instruments(struct it_player *ip, const struct tabby_set_change *c, int own)
{
	const int numbers = own && c->moved && c->renumbered && (ip->en.song_flags & TABBY_SONG_INSTRUMENTS);
	int i;

	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		it_voice_follow_instrument(&ip->en, v, c);
		if (i >= IT_CHANNELS || !numbers)
			continue;
		if (v->lastins > 0)
			v->lastins = (int)tabby_new_instrument(c, (uint32_t)v->lastins);
		v->pins = (int)tabby_new_instrument(c, (uint32_t)v->pins);
		v->r_ins = (int)tabby_new_instrument(c, (uint32_t)v->r_ins);
		if (!ip->live[i].direct)
			ip->live[i].cell.instrument = (uint16_t)tabby_new_instrument(c, ip->live[i].cell.instrument);
	}
	ip->en.ninstruments = ip->recs[0].insset ? tabby_song_instruments_count(ip->recs[0].insset) : 0;
}

/* ------------------------------------------------------------------------ */
/* Edited settings and channels (SPEC-edit 8.2) */

/* Nothing has played since the start state was set, so the start values count */
static void follow_fresh(struct it_player *ip, const struct tabby_settings_change *c)
{
	if (c->was.compat != c->now.compat && !ip->live_set)
		it_reset_voices(ip);
	if (c->was.global_volume != c->now.global_volume)
		ip->en.gvol = c->now.global_volume;
	if (c->was.speed != c->now.speed)
		ip->en.t.speed = c->now.speed;
	if (c->was.tempo != c->now.tempo)
		ip->en.tempo = c->now.tempo;
}

void it_player_follow_settings(struct it_player *ip, const struct tabby_settings_change *c)
{
	const uint32_t changed = c->was.flags ^ c->now.flags, at_once = TABBY_SONG_INSTRUMENTS | TABBY_SONG_LINEAR;
	int i;

	for (i = 0; i < IT_VOICES && (changed & TABBY_SONG_INSTRUMENTS); i++) {
		const int ch = i < IT_CHANNELS ? i : ip->v[i].owner - 1;

		it_voice_silence(&ip->en, &ip->v[i], ch >= 0 && ((ip->en.muted >> ch) & 1));
	}
	ip->en.song_flags = (ip->en.song_flags & ~at_once) | (c->now.flags & at_once);
	ip->row_settings = 1;
	if (ip->fresh) {
		it_row_settings(ip);
		follow_fresh(ip, c);
	}
	for (i = 0; i < IT_CHANNELS; i++) {
		const struct tabby_song_channel *was = &c->channels_were[i], *now = &c->channels[i];
		struct it_voice *v = &ip->v[i];

		if (was->pan != now->pan || ((was->flags ^ now->flags) & TABBY_CHANNEL_SURROUND)) {
			v->pan = now->pan;
			v->flags = now->flags & TABBY_CHANNEL_SURROUND ? v->flags | IT_F_SURROUND : v->flags & ~IT_F_SURROUND;
			v->span = 0;
		}
		if (was->volume != now->volume)
			v->cvol = now->volume;
		if (!((was->flags ^ now->flags) & TABBY_CHANNEL_MUTED))
			continue;
		if (ip->tracker_mute)
			it_player_mute(ip, i, (now->flags & TABBY_CHANNEL_MUTED) != 0);
		else
			it_mute_voices(ip, i, (now->flags & TABBY_CHANNEL_MUTED) != 0);
	}
	if (c->was.speed != c->now.speed || c->was.tempo != c->now.tempo)
		ip->dur_unknown = 1;
}
