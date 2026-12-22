/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits (SPEC-edit 2, 3): staging, building the changed sequence, and
 * swapping it in with every player's derived state. */

#include <string.h>

#include "edit-internal.h"

#define GRID 64

static size_t cell_bytes(uint32_t rows, uint32_t width)
{
	return sizeof(struct tabby_song_cell) * (size_t)rows * width;
}

int tabby_edit_fail(tabby_edit *e, int error)
{
	if (!e->error)
		e->error = error;
	return error;
}

/* The users of the edit's assets, each once. They're gathered anew each time, since a
 * preview can start or let go of the bank while the edit is open. */
static struct tabby_song_user *gather(const tabby_edit *e)
{
	struct tabby_song_link *lists[3], *l;
	struct tabby_song_user *first = NULL, *u;
	int i;

	lists[0] = e->q->users;
	lists[1] = e->ins->users;
	lists[2] = e->bank->users;
	for (i = 0; i < 3; i++)
		for (l = lists[i]; l; l = l->next)
			if (!l->user->listed) {
				l->user->listed = 1;
				l->user->chain = first;
				first = l->user;
			}
	for (u = first; u; u = u->chain)
		u->listed = 0;
	return first;
}

/* ------------------------------------------------------------------------ */
/* Begin and end */

int tabby_edit_begin(tabby_edit **out, tabby_song_sequence *q)
{
	struct tabby_song_mem mem;
	tabby_edit *e;

	if (out)
		*out = NULL;
	if (!out || !q || !q->ins || !q->bank)
		return TABBY_SONG_ERR_ARGUMENT;
	if (tabby_song_edit_open(q))
		return TABBY_SONG_ERR_BUSY;
	mem.a = q->mem.a;
	mem.bytes = 0;
	e = (tabby_edit *)tabby_song_mem_zalloc(&mem, sizeof(*e));
	if (!e)
		return TABBY_SONG_ERR_NOMEM;
	e->mem = mem;
	e->q = q;
	e->ins = q->ins;
	e->bank = q->bank;
	e->bank_count = q->bank->count;
	e->ins_count = q->ins->count;
	tabby_song_sequence_retain(q);
	tabby_song_instruments_retain(e->ins);
	tabby_song_bank_retain(e->bank);
	q->edit = e->ins->edit = e->bank->edit = e;
	*out = e;
	return TABBY_SONG_OK;
}

/* Frees what prepare built, or after a commit what it replaced */
static void drop_build(tabby_edit *e)
{
	tabby_song_sequence *q = e->q;
	struct tabby_song_user *u;
	struct tabby_staged_pattern *s;

	if (!e->now)
		return;
	tabby_edit_bank_drop(e);
	tabby_edit_set_drop(e);
	for (u = gather(e); u; u = u->chain)
		u->finish(u);
	for (s = e->staged; s; s = s->next) {
		if (e->state != TABBY_EDIT_COMMITTED) {
			tabby_song_mem_free(&q->mem, s->cells, cell_bytes(s->rows, s->width));
		} else if (s->pattern < e->now->pattern_slots) {
			const struct tabby_song_pattern *old = &e->now->patterns[s->pattern];

			if (old->rows > 0)
				tabby_song_mem_free(&q->mem, old->cells, cell_bytes((uint32_t)old->rows, old->width));
		}
		s->cells = NULL;
		s->width = 0;
	}
	if (e->staged)
		tabby_song_mem_free(&q->mem, e->now->patterns, sizeof(*q->patterns) * e->now->pattern_slots);
	tabby_song_mem_free(&e->mem, e->now, sizeof(*e->now));
	e->now = NULL;
}

void tabby_edit_end(tabby_edit *e)
{
	struct tabby_song_mem mem;

	if (!e)
		return;
	drop_build(e);
	tabby_edit_samples_end(e);
	tabby_edit_instruments_end(e);
	tabby_edit_song_end(e);
	while (e->staged) {
		struct tabby_staged_pattern *s = e->staged;

		e->staged = s->next;
		tabby_song_mem_free(&e->mem, s->grid, cell_bytes(s->rows, GRID));
		tabby_song_mem_free(&e->mem, s, sizeof(*s));
	}
	e->q->edit = NULL;
	e->ins->edit = NULL;
	e->bank->edit = NULL;
	tabby_song_sequence_release(e->q);
	tabby_song_instruments_release(e->ins);
	tabby_song_bank_release(e->bank);
	mem = e->mem;
	tabby_song_mem_free(&mem, e, sizeof(*e));
}

/* ------------------------------------------------------------------------ */
/* Staging */

uint32_t tabby_song_pattern_limit(const tabby_song_sequence *q)
{
	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_XM:
	case TABBY_SONG_FORMAT_MOD:
		return 256;
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_MO3:
		return q->pattern_slots > 240 ? q->pattern_slots : 240;
	}
	return 240;
}

/* The most channels and rows a pattern can have in the song's own form */
static uint32_t source_channels(int format)
{
	switch (format) {
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_OKT: return 8;
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_ULT: return 32;
	case TABBY_SONG_FORMAT_STM: return 4;
	}
	return GRID;
}

static uint32_t source_rows(int format)
{
	switch (format) {
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_STM:
	case TABBY_SONG_FORMAT_ULT: return 64;
	case TABBY_SONG_FORMAT_OKT: return 200;
	}
	return 65535;
}

static struct tabby_staged_pattern *find_staged(tabby_edit *e, uint32_t pattern)
{
	struct tabby_staged_pattern *s;

	for (s = e->staged; s; s = s->next)
		if (s->pattern == pattern)
			return s;
	return NULL;
}

static struct tabby_staged_pattern *add_staged(tabby_edit *e, uint32_t pattern)
{
	struct tabby_staged_pattern *s = (struct tabby_staged_pattern *)tabby_song_mem_zalloc(&e->mem, sizeof(*s));

	if (!s) {
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
		return NULL;
	}
	s->pattern = pattern;
	s->removed = 1;
	s->next = e->staged;
	e->staged = s;
	e->changed[pattern >> 3] |= (uint8_t)(1u << (pattern & 7));
	return s;
}

/* Copies the pattern as it is into the grid, in the grid's form */
static int copy_pattern(tabby_edit *e, struct tabby_staged_pattern *s)
{
	const tabby_song_sequence *q = e->q;
	const uint32_t have = (uint32_t)tabby_song_pattern_rows(q, s->pattern);
	const uint32_t rows = have < s->rows ? have : s->rows;
	uint32_t r, c;

	if (s->form == TABBY_FORM_IT && q->patterns[s->pattern].form == TABBY_FORM_SOURCE) {
		struct tabby_itr_pattern pat;

		if (tabby_itr_derive_pattern(q, s->pattern, &e->mem, &pat) != 0)
			return -1;
		for (r = 0; r < rows; r++)
			for (c = 0; c < pat.width; c++)
				tabby_itr_to_cell(&pat.cells[(size_t)r * pat.width + c], &s->grid[(size_t)r * GRID + c]);
		tabby_itr_free_pattern(&e->mem, &pat);
		return 0;
	}
	for (r = 0; r < rows; r++)
		for (c = 0; c < GRID; c++)
			tabby_song_cell_get(q, s->pattern, r, c, &s->grid[(size_t)r * GRID + c]);
	return 0;
}

struct tabby_song_cell *tabby_edit_pattern(tabby_edit *e, uint32_t pattern, uint32_t rows, int form)
{
	const tabby_song_sequence *q;
	struct tabby_staged_pattern *s;
	int32_t have;

	if (!e || e->state != TABBY_EDIT_OPEN)
		return NULL;
	q = e->q;
	if (pattern >= tabby_song_pattern_limit(q) || rows > 65535 || (form != TABBY_FORM_SOURCE && form != TABBY_FORM_IT)) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	if (q->profile.format == TABBY_SONG_FORMAT_IT)
		form = TABBY_FORM_SOURCE;
	if (form == TABBY_FORM_SOURCE && rows > source_rows(q->profile.format)) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	s = find_staged(e, pattern);
	if (s && !s->removed) {
		if (form != s->form || (rows && rows != s->rows)) {
			tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
			return NULL;
		}
		return s->grid;
	}
	/* a pattern removed earlier in the edit starts empty */
	have = s ? -1 : tabby_song_pattern_rows(q, pattern);
	if (have >= 0 && form == TABBY_FORM_SOURCE && q->patterns[pattern].form == TABBY_FORM_IT) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	if (!s && !(s = add_staged(e, pattern)))
		return NULL;
	tabby_song_mem_free(&e->mem, s->grid, cell_bytes(s->rows, GRID));
	s->rows = rows ? rows : have > 0 ? (uint32_t)have : 64;
	s->form = form;
	s->grid = (struct tabby_song_cell *)tabby_song_mem_zalloc(&e->mem, cell_bytes(s->rows, GRID));
	if (!s->grid || (have > 0 && copy_pattern(e, s) != 0)) {
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
		return NULL;
	}
	s->removed = 0;
	return s->grid;
}

int tabby_edit_pattern_remove(tabby_edit *e, uint32_t pattern)
{
	struct tabby_staged_pattern *s;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if (pattern >= tabby_song_pattern_limit(e->q))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	s = find_staged(e, pattern);
	if (!s && !(s = add_staged(e, pattern)))
		return TABBY_SONG_ERR_NOMEM;
	s->removed = 1;
	return TABBY_SONG_OK;
}

int tabby_edit_orders(tabby_edit *e, const uint8_t *orders, uint32_t count, int form, int position)
{
	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if ((!orders && count) || count > 256 || (form != TABBY_FORM_SOURCE && form != TABBY_FORM_IT)
	    || (position != TABBY_KEEP_ORDER_NUMBER && position != TABBY_FOLLOW_MUSIC))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	memset(e->orders, 255, sizeof(e->orders));
	if (count)
		memcpy(e->orders, orders, count);
	e->order_count = count;
	e->orders_form = e->q->profile.format == TABBY_SONG_FORMAT_IT ? TABBY_FORM_SOURCE : form;
	e->position = position;
	e->orders_staged = 1;
	return TABBY_SONG_OK;
}

int tabby_edit_restart_rewrite(tabby_edit *e)
{
	const tabby_song_sequence *q;
	struct tabby_itr_song itr;
	int error = TABBY_SONG_OK;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if (e->staged || e->orders_staged || e->song)
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	q = e->q;
	if (tabby_itr_derive(q, &e->mem, &itr) != TABBY_SONG_OK)
		return tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
	if (itr.jump_pattern >= 0) {
		const struct tabby_itr_pattern *pat = &itr.pat[itr.jump_pattern];
		struct tabby_song_cell *grid = tabby_edit_pattern(e, (uint32_t)itr.jump_pattern, (uint32_t)pat->rows,
			TABBY_FORM_IT);

		if (grid) {
			uint32_t r, c;

			for (r = 0; r < (uint32_t)pat->rows; r++)
				for (c = 0; c < pat->width; c++)
					tabby_itr_to_cell(&pat->cells[(size_t)r * pat->width + c], &grid[(size_t)r * GRID + c]);
			e->restart_staged = 1;
			if (itr.copy_of >= 0) {
				tabby_edit_orders(e, q->orders, q->order_length, q->orders_form, TABBY_KEEP_ORDER_NUMBER);
				e->orders[itr.final_order] = (uint8_t)itr.jump_pattern;
			}
		} else {
			error = e->error;
		}
	}
	tabby_itr_free(&itr);
	return error;
}

int tabby_edit_identity(tabby_edit *e, uint64_t identity)
{
	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	e->identity_staged = 1;
	e->identity = identity;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Prepare */

static int in_range(unsigned v, unsigned lo, unsigned hi)
{
	return v >= lo && v <= hi;
}


int tabby_song_cell_ok(const struct tabby_song_cell *c, int format, int form)
{
	const unsigned vol = c->type[0], fx = c->type[1];
	const int it = form == TABBY_FORM_IT || format == TABBY_SONG_FORMAT_IT;
	int i, vol_ok = vol == TABBY_CMD_NONE, fx_ok = fx == TABBY_CMD_NONE;

	if (c->instrument > 255)
		return 0;
	if (!it && format == TABBY_SONG_FORMAT_MOD) {
		if (c->note > 4095)
			return 0;
	} else if (!it && (format == TABBY_SONG_FORMAT_669 || format == TABBY_SONG_FORMAT_MTM)) {
		if (c->note > TABBY_NOTE_LAST)
			return 0;
	} else if (c->note > TABBY_NOTE_LAST && c->note < (it ? TABBY_NOTE_FADE : TABBY_NOTE_IGNORED)) {
		return 0;
	}
	if (!it && format == TABBY_SONG_FORMAT_MO3) {
		for (i = 0; i < 4; i++)
			if (c->type[i] != TABBY_CMD_NONE && !in_range(c->type[i], TABBY_CMD_MO3 + 3, TABBY_CMD_MO3 + 255))
				return 0;
		return 1;
	}
	if (c->type[2] != TABBY_CMD_NONE || c->type[3] != TABBY_CMD_NONE)
		return 0;
	if (it) {
		vol_ok |= in_range(vol, TABBY_CMD_IT_VOLUME, TABBY_CMD_IT_VIBRATO_DEPTH);
		fx_ok |= in_range(fx, TABBY_CMD_IT_A, TABBY_CMD_IT_Z);
		/* what the IT rules play and IT has no letter for */
		vol_ok |= vol == TABBY_CMD_XM_VIBRATO_SPEED || vol == TABBY_CMD_XM_PAN_SLIDE_LEFT
			|| vol == TABBY_CMD_XM_PAN_SLIDE_RIGHT;
		fx_ok |= fx == TABBY_CMD_XM_EFFECT(12) || fx == TABBY_CMD_XM_EFFECT(20) || fx == TABBY_CMD_XM_EFFECT(21);
		if (form == TABBY_FORM_IT)
			fx_ok |= fx == TABBY_CMD_IT_NOTE_SLIDE_UP || fx == TABBY_CMD_IT_NOTE_SLIDE_DOWN;
	} else if (format == TABBY_SONG_FORMAT_XM) {
		vol_ok |= in_range(vol, TABBY_CMD_XM_VOLUME, TABBY_CMD_XM_TONE_PORTAMENTO);
		fx_ok |= in_range(fx, TABBY_CMD_XM_FX, TABBY_CMD_XM_FX + 255);
	} else if (format == TABBY_SONG_FORMAT_S3M) {
		vol_ok |= vol == TABBY_CMD_IT_VOLUME || vol == TABBY_CMD_IT_PAN || vol == TABBY_CMD_S3M_VOLUME;
		fx_ok |= in_range(fx, TABBY_CMD_IT_A, TABBY_CMD_IT_Z) || in_range(fx, TABBY_CMD_S3M_C, TABBY_CMD_S3M_X);
	} else if (format == TABBY_SONG_FORMAT_669) {
		vol_ok |= vol == TABBY_CMD_IT_VOLUME;
		fx_ok |= in_range(fx, TABBY_CMD_669_FX, TABBY_CMD_669_FX + 15) && c->param[1] < 16;
	} else if (format == TABBY_SONG_FORMAT_STM) {
		vol_ok |= vol == TABBY_CMD_IT_VOLUME;
		fx_ok |= in_range(fx, TABBY_CMD_STM_FX, TABBY_CMD_STM_FX + 15);
	} else if (format == TABBY_SONG_FORMAT_ULT) {
		vol_ok |= in_range(vol, TABBY_CMD_ULT_FX, TABBY_CMD_ULT_FX + 15);
		fx_ok |= in_range(fx, TABBY_CMD_ULT_FX, TABBY_CMD_ULT_FX + 15);
	} else if (format == TABBY_SONG_FORMAT_OKT) {
		fx_ok |= in_range(fx, TABBY_CMD_OKT_FX, TABBY_CMD_OKT_FX + 255);
	} else {
		fx_ok |= in_range(fx, TABBY_CMD_MOD_FX, TABBY_CMD_MOD_FX + 15);
	}
	return vol_ok && fx_ok;
}

/* Checks one staged pattern and makes the cells the sequence gets */
static int build_pattern(tabby_edit *e, struct tabby_staged_pattern *s)
{
	const int format = e->q->profile.format;
	const uint32_t channels = s->form == TABBY_FORM_SOURCE ? source_channels(format) : GRID;
	uint32_t r, c;

	if (s->removed)
		return TABBY_SONG_OK;
	for (r = 0; r < s->rows; r++)
		for (c = 0; c < GRID; c++) {
			const struct tabby_song_cell *cell = &s->grid[(size_t)r * GRID + c];

			if (!tabby_song_cell_ok(cell, format, s->form) || (c >= channels && !tabby_song_cell_empty(cell))) {
				s->width = 0;
				return TABBY_SONG_ERR_ARGUMENT;
			}
			if (c >= s->width && !tabby_song_cell_empty(cell))
				s->width = c + 1;
		}
	if (!s->width)
		return TABBY_SONG_OK;
	s->cells = (struct tabby_song_cell *)tabby_song_mem_alloc(&e->q->mem, cell_bytes(s->rows, s->width));
	if (!s->cells) {
		s->width = 0;
		return TABBY_SONG_ERR_NOMEM;
	}
	for (r = 0; r < s->rows; r++)
		memcpy(s->cells + (size_t)r * s->width, s->grid + (size_t)r * GRID, sizeof(*s->cells) * s->width);
	return TABBY_SONG_OK;
}

/* The pattern table with the staged patterns in it */
static int build_table(tabby_edit *e)
{
	const tabby_song_sequence *q = e->q;
	tabby_song_sequence *now = e->now;
	const struct tabby_staged_pattern *s;
	uint32_t slots = q->pattern_slots, i;

	for (s = e->staged; s; s = s->next)
		if (s->pattern >= slots)
			slots = s->pattern + 1;
	now->pattern_slots = slots;
	now->patterns = (struct tabby_song_pattern *)tabby_song_mem_zalloc(&e->q->mem, sizeof(*now->patterns) * slots);
	if (!now->patterns)
		return TABBY_SONG_ERR_NOMEM;
	for (i = 0; i < slots; i++) {
		if (i < q->pattern_slots)
			now->patterns[i] = q->patterns[i];
		else
			now->patterns[i].rows = -1;
	}
	for (s = e->staged; s; s = s->next) {
		struct tabby_song_pattern *p = &now->patterns[s->pattern];

		p->rows = s->removed ? -1 : (int32_t)s->rows;
		p->width = s->width;
		p->cells = s->cells;
		p->form = (uint8_t)(s->removed ? TABBY_FORM_SOURCE : s->form);
		p->edited = 1;
	}
	return TABBY_SONG_OK;
}

/* The header counts XM and MOD files store, which their derivations read.
 * The pattern count covers what the edit added and never goes down, so the
 * parts nobody touched keep playing as they did. */
static void update_counts(tabby_edit *e)
{
	tabby_song_sequence *now = e->now;
	struct tabby_song_settings *st = &now->settings;
	uint32_t i, count = st->raw_pattern_count;

	if (now->profile.format != TABBY_SONG_FORMAT_XM && now->profile.format != TABBY_SONG_FORMAT_MOD)
		return;
	if (e->orders_staged)
		st->raw_song_length = (uint16_t)e->order_count;
	if (now->profile.format == TABBY_SONG_FORMAT_XM) {
		for (i = count; i < now->pattern_slots; i++)
			if (now->patterns[i].rows >= 0)
				count = i + 1;
	} else if (e->orders_staged) {
		/* a MOD's count is one more than its highest order entry */
		const uint32_t top = now->orders_form == TABBY_FORM_IT ? 254
			: now->profile.ruleset == TABBY_SONG_RULES_IT ? 240 : 256;

		for (i = 0; i < e->order_count; i++)
			if (now->orders[i] < top && now->orders[i] >= count)
				count = now->orders[i] + 1u;
	}
	st->raw_pattern_count = (uint16_t)count;
}

int tabby_edit_prepare(tabby_edit *e)
{
	struct tabby_song_change *change;
	struct tabby_song_user *u;
	struct tabby_staged_pattern *s;
	int error = TABBY_SONG_OK;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if (e->error)
		return e->error;
	e->now = (tabby_song_sequence *)tabby_song_mem_alloc(&e->mem, sizeof(*e->now));
	if (!e->now)
		return TABBY_SONG_ERR_NOMEM;
	*e->now = *e->q;
	/* until build_table() has made it there's no table of the edit's own, and
	 * drop_build() has nothing to free */
	if (e->staged)
		e->now->patterns = NULL;
	for (s = e->staged; s && error == TABBY_SONG_OK; s = s->next)
		error = build_pattern(e, s);
	if (error == TABBY_SONG_OK && e->staged)
		error = build_table(e);
	if (error == TABBY_SONG_OK)
		error = tabby_edit_bank_build(e);
	if (error == TABBY_SONG_OK)
		error = tabby_edit_set_build(e);
	if (error == TABBY_SONG_OK)
		error = tabby_edit_song_build(e);
	if (error == TABBY_SONG_OK) {
		if (e->orders_staged) {
			memcpy(e->now->orders, e->orders, sizeof(e->now->orders));
			e->now->order_length = e->order_count;
			e->now->orders_form = e->orders_form;
		}
		if (e->restart_staged && !e->song)
			e->now->settings.restart = 0;
		if (e->identity_staged)
			e->now->settings.identity = e->identity;
		update_counts(e);
		change = &e->change;
		change->old = e->q;
		change->now = e->now;
		change->changed = e->changed;
		change->patterns = e->staged != NULL;
		change->orders = e->orders_staged;
		change->position = e->position;
		change->bank = e->bank_build ? &e->bank_build->change : NULL;
		change->set = e->set_build ? &e->set_build->change : NULL;
		change->settings = e->song && e->song->change.changed ? &e->song->change : NULL;
		for (u = gather(e); u && error == TABBY_SONG_OK; u = u->chain)
			error = u->prepare(u, change);
	}
	if (error != TABBY_SONG_OK) {
		drop_build(e);
		return error;
	}
	e->state = TABBY_EDIT_PREPARED;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Commit */

int tabby_edit_commit(tabby_edit *e)
{
	tabby_song_sequence *q, *now;
	struct tabby_song_pattern *patterns;
	struct tabby_song_user *u;
	uint32_t slots;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_PREPARED)
		return TABBY_SONG_ERR_BUSY;
	q = e->q;
	now = e->now;
	for (u = gather(e); u; u = u->chain)
		u->leave(u, &e->change);
	tabby_edit_bank_swap(e);
	tabby_edit_set_swap(e);
	tabby_edit_song_swap(e);
	patterns = q->patterns;
	slots = q->pattern_slots;
	q->patterns = now->patterns;
	q->pattern_slots = now->pattern_slots;
	now->patterns = patterns;
	now->pattern_slots = slots;
	memcpy(q->orders, now->orders, sizeof(q->orders));
	q->order_length = now->order_length;
	q->orders_form = now->orders_form;
	q->settings = now->settings;
	for (u = gather(e); u; u = u->chain)
		u->commit(u, &e->change);
	e->state = TABBY_EDIT_COMMITTED;
	return TABBY_SONG_OK;
}

int tabby_edit_apply(tabby_edit *e, void (*lock)(void *), void (*unlock)(void *), void *user)
{
	int error = tabby_edit_prepare(e);

	if (error == TABBY_SONG_OK) {
		if (lock)
			lock(user);
		error = tabby_edit_commit(e);
		if (unlock)
			unlock(user);
	}
	tabby_edit_end(e);
	return error;
}
