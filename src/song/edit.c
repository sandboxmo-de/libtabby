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

uint32_t tabby_edit_source_channels(int format)
{
	switch (format) {
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_OKT: return 8;
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_MDL:
	case TABBY_SONG_FORMAT_PSM16:
	case TABBY_SONG_FORMAT_ULT: return 32;
	case TABBY_SONG_FORMAT_STM: return 4;
	case TABBY_SONG_FORMAT_FAR: return 17;
	}
	return GRID;
}

/* The same for rows */
static uint32_t source_rows(int format)
{
	switch (format) {
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_STM:
	case TABBY_SONG_FORMAT_ULT: return 64;
	case TABBY_SONG_FORMAT_OKT: return 200;
	case TABBY_SONG_FORMAT_FAR: return 1023;
	case TABBY_SONG_FORMAT_MDL: return 256;
	case TABBY_SONG_FORMAT_PSM16: return 255;
	}
	return 65535;
}

struct tabby_staged_pattern *tabby_edit_find_pattern(tabby_edit *e, uint32_t pattern)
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

/* The IT rules' cells into the grid */
static void fill_from_it(struct tabby_staged_pattern *s, const struct tabby_itr_pattern *pat)
{
	const uint32_t have = pat->rows > 0 ? (uint32_t)pat->rows : 0, rows = have < s->rows ? have : s->rows;
	uint32_t r, c;

	for (r = 0; r < rows; r++)
		for (c = 0; c < pat->width; c++)
			tabby_itr_to_cell(&pat->cells[(size_t)r * pat->width + c], &s->grid[(size_t)r * GRID + c]);
}

/* The stored cells into the grid */
static void copy_pattern(const tabby_song_sequence *q, struct tabby_staged_pattern *s)
{
	const uint32_t have = (uint32_t)tabby_song_pattern_rows(q, s->pattern), rows = have < s->rows ? have : s->rows;
	uint32_t r, c;

	for (r = 0; r < rows; r++)
		for (c = 0; c < GRID; c++)
			tabby_song_cell_get(q, s->pattern, r, c, &s->grid[(size_t)r * GRID + c]);
}

/* The IT rules' cells of a pattern staged in the source form, as it stands */
static int derive_staged(tabby_edit *e, const struct tabby_staged_pattern *s, struct tabby_itr_pattern *out)
{
	struct tabby_song_pattern stored;

	memset(&stored, 0, sizeof(stored));
	stored.rows = (int32_t)s->rows;
	stored.width = GRID;
	stored.form = TABBY_FORM_SOURCE;
	stored.edited = 1;
	stored.cells = s->grid;
	return tabby_itr_derive_stored(e->q, s->pattern, &stored, &e->mem, out);
}

/* Turns a pattern staged in the source form into the IT form, in the same grid */
static int staged_to_it(tabby_edit *e, struct tabby_staged_pattern *s)
{
	struct tabby_itr_pattern pat;

	if (derive_staged(e, s, &pat) != TABBY_SONG_OK)
		return -1;
	memset(s->grid, 0, cell_bytes(s->rows, GRID));
	fill_from_it(s, &pat);
	tabby_itr_free_pattern(&e->mem, &pat);
	s->form = TABBY_FORM_IT;
	return 0;
}

struct tabby_song_cell *tabby_edit_pattern(tabby_edit *e, uint32_t pattern, uint32_t rows, int form)
{
	const tabby_song_sequence *q;
	struct tabby_staged_pattern *s;
	struct tabby_itr_pattern pat;
	int32_t have;
	int convert;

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
	s = tabby_edit_find_pattern(e, pattern);
	if (s && !s->removed) {
		/* the program didn't choose the form of the restart rewrite's pattern */
		if (s->from_restart && form == TABBY_FORM_IT && s->form == TABBY_FORM_SOURCE && (!rows || rows == s->rows)
		    && staged_to_it(e, s) != 0) {
			tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
			return NULL;
		}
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
	/* a short 669 pattern has more rows for the IT rules than are stored */
	convert = have >= 0 && form == TABBY_FORM_IT && q->patterns[pattern].form == TABBY_FORM_SOURCE;
	if (convert) {
		if (tabby_itr_derive_pattern(q, pattern, &e->mem, &pat) != TABBY_SONG_OK) {
			tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
			return NULL;
		}
		have = pat.rows;
	}
	tabby_song_mem_free(&e->mem, s->grid, cell_bytes(s->rows, GRID));
	s->rows = rows ? rows : have > 0 ? (uint32_t)have : 64;
	s->form = form;
	s->from_restart = 0;
	s->grid = (struct tabby_song_cell *)tabby_song_mem_zalloc(&e->mem, cell_bytes(s->rows, GRID));
	if (s->grid && convert)
		fill_from_it(s, &pat);
	else if (s->grid && have > 0)
		copy_pattern(q, s);
	if (convert)
		tabby_itr_free_pattern(&e->mem, &pat);
	if (!s->grid) {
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
	s = tabby_edit_find_pattern(e, pattern);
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

/* 1 when the IT rules read a pattern staged in the source form as want, and -1 when there's no
 * memory to find out */
static int reads_as_pattern(tabby_edit *e, const struct tabby_staged_pattern *s, const struct tabby_itr_pattern *want)
{
	struct tabby_itr_pattern got;
	int same;
	uint32_t r, c;

	if (derive_staged(e, s, &got) != TABBY_SONG_OK)
		return -1;
	same = got.rows == want->rows;
	for (r = 0; same && r < s->rows; r++)
		for (c = 0; same && c < GRID; c++) {
			const struct tabby_itr_cell *a = c < got.width ? &got.cells[(size_t)r * got.width + c] : NULL;
			const struct tabby_itr_cell *b = c < want->width ? &want->cells[(size_t)r * want->width + c] : NULL;

			same = a && b ? memcmp(a, b, sizeof(*a)) == 0
				: (!a || tabby_itr_cell_empty(a)) && (!b || tabby_itr_cell_empty(b));
		}
	tabby_itr_free_pattern(&e->mem, &got);
	return same;
}

/* Stages the pattern the restart rewrite changes, or makes a copy of, in the song's own form, and
 * writes the jumps into it. Returns 1, 0 when the form can't have it, or a negative error. */
static int rewrite_in_source(tabby_edit *e, const struct tabby_itr_song *itr)
{
	const uint32_t to = (uint32_t)itr->jump_pattern, from = itr->copy_of >= 0 ? (uint32_t)itr->copy_of : to;
	const struct tabby_itr_pattern *pat = &itr->pat[to];
	struct tabby_itr_pattern before;
	struct tabby_song_cell *grid;
	uint32_t r, c;
	int done = 1;

	if ((uint32_t)pat->rows > source_rows(e->q->profile.format))
		return 0;
	grid = tabby_edit_pattern(e, to, (uint32_t)pat->rows, TABBY_FORM_SOURCE);
	if (!grid)
		return e->error;
	for (r = 0; from != to && r < (uint32_t)pat->rows; r++)
		for (c = 0; c < GRID; c++)
			tabby_song_cell_get(e->q, from, r, c, &grid[(size_t)r * GRID + c]);
	if (tabby_itr_derive_pattern(e->q, from, &e->mem, &before) != TABBY_SONG_OK)
		return TABBY_SONG_ERR_NOMEM;
	for (r = 0; done == 1 && r < (uint32_t)pat->rows; r++)
		for (c = 0; done == 1 && c < pat->width; c++) {
			const struct tabby_itr_cell *cell = &pat->cells[(size_t)r * pat->width + c];
			struct tabby_song_cell it;
			int put;

			if (c < before.width ? !memcmp(cell, &before.cells[(size_t)r * before.width + c], sizeof(*cell))
			    : tabby_itr_cell_empty(cell))
				continue;
			tabby_itr_to_cell(cell, &it);
			put = tabby_edit_it_cell(e, to, r, c, &it);
			if (put < 0)
				done = put;
			else if (put == TABBY_CELL_NO_SOURCE)
				done = 0;
		}
	tabby_itr_free_pattern(&e->mem, &before);
	if (done == 1) {
		/* an MO3's track can have more commands in a cell than a grid does */
		done = reads_as_pattern(e, tabby_edit_find_pattern(e, to), pat);
		if (done < 0)
			done = TABBY_SONG_ERR_NOMEM;
	}
	if (done == 1)
		tabby_edit_find_pattern(e, to)->from_restart = 1;
	return done;
}

/* The same in the IT form, in place of what may be staged. Returns 1 or a negative error. */
static int rewrite_in_it_form(tabby_edit *e, const struct tabby_itr_song *itr)
{
	const uint32_t to = (uint32_t)itr->jump_pattern;
	const struct tabby_itr_pattern *pat = &itr->pat[to];
	struct tabby_staged_pattern *s = tabby_edit_find_pattern(e, to);
	struct tabby_song_cell *grid;
	uint32_t r, c;

	if (s)
		s->removed = 1;
	grid = tabby_edit_pattern(e, to, (uint32_t)pat->rows, TABBY_FORM_IT);
	if (!grid)
		return e->error;
	for (r = 0; r < (uint32_t)pat->rows; r++)
		for (c = 0; c < pat->width; c++)
			tabby_itr_to_cell(&pat->cells[(size_t)r * pat->width + c], &grid[(size_t)r * GRID + c]);
	return 1;
}

int tabby_edit_restart_rewrite(tabby_edit *e)
{
	const tabby_song_sequence *q;
	struct tabby_itr_song itr;
	int done, result = TABBY_RESTART_OWN_FORM;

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
		done = rewrite_in_source(e, &itr);
		if (done == 0) {
			done = rewrite_in_it_form(e, &itr);
			result = TABBY_RESTART_IT_FORM;
		}
		if (done < 0) {
			result = tabby_edit_fail(e, done);
		} else {
			e->restart_staged = 1;
			if (itr.copy_of >= 0) {
				tabby_edit_orders(e, q->orders, q->order_length, q->orders_form, TABBY_KEEP_ORDER_NUMBER);
				e->orders[itr.final_order] = (uint8_t)itr.jump_pattern;
			}
		}
	}
	tabby_itr_free(&itr);
	return result;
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


int tabby_song_cell_ok(const struct tabby_song_cell *c, int format, int made_from, int form)
{
	const unsigned vol = c->type[0], fx = c->type[1];
	const int it = form == TABBY_FORM_IT || format == TABBY_SONG_FORMAT_IT;
	const int mo3 = !it && format == TABBY_SONG_FORMAT_MO3, count = mo3 ? tabby_mo3_note_count(made_from) : TABBY_NOTE_LAST;
	/* a track counts its notes from the shift up, and its other values are ignored notes */
	const int last = count + (mo3 ? tabby_mo3_note_shift(made_from) : 0);
	const int special = it ? TABBY_NOTE_FADE : mo3 ? 0xFF00 + count : TABBY_NOTE_IGNORED;
	int i, vol_ok = vol == TABBY_CMD_NONE, fx_ok = fx == TABBY_CMD_NONE;

	if (c->instrument > 255)
		return 0;
	if (!it && format == TABBY_SONG_FORMAT_MOD) {
		if (c->note > 4095)
			return 0;
	} else if (!it && (format == TABBY_SONG_FORMAT_669 || format == TABBY_SONG_FORMAT_MTM || format == TABBY_SONG_FORMAT_FAR)) {
		if (c->note > TABBY_NOTE_LAST)
			return 0;
	} else if (c->note > last && c->note < special) {
		return 0;
	}
	if (!it && format == TABBY_SONG_FORMAT_MO3) {
		for (i = 0; i < 4; i++)
			if (c->type[i] != TABBY_CMD_NONE && !in_range(c->type[i], TABBY_CMD_MO3 + 3, TABBY_CMD_MO3 + 255))
				return 0;
		return 1;
	}
	if (!it && format == TABBY_SONG_FORMAT_MDL)
		return (c->note <= last || c->note == TABBY_NOTE_OFF) && c->type[3] == TABBY_CMD_NONE
			&& (vol_ok || in_range(vol, TABBY_CMD_MDL_FX, TABBY_CMD_MDL_FX + 21))
			&& (fx_ok || in_range(fx, TABBY_CMD_MDL_FX, TABBY_CMD_MDL_FX + 21))
			&& (c->type[2] == TABBY_CMD_NONE || (c->type[2] == TABBY_CMD_MDL_VOLUME && c->param[2]));
	if (c->type[2] != TABBY_CMD_NONE || c->type[3] != TABBY_CMD_NONE)
		return 0;
	if (it) {
		vol_ok |= in_range(vol, TABBY_CMD_IT_VOLUME, TABBY_CMD_IT_VIBRATO_DEPTH);
		fx_ok |= in_range(fx, TABBY_CMD_IT_A, TABBY_CMD_IT_Z);
		/* what the IT rules play and IT has no letter for */
		vol_ok |= vol == TABBY_CMD_XM_VIBRATO_SPEED || vol == TABBY_CMD_XM_PAN_SLIDE_LEFT
			|| vol == TABBY_CMD_XM_PAN_SLIDE_RIGHT;
		fx_ok |= fx == TABBY_CMD_XM_EFFECT(12) || fx == TABBY_CMD_XM_EFFECT(20) || fx == TABBY_CMD_XM_EFFECT(21);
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
	} else if (format == TABBY_SONG_FORMAT_PSM || format == TABBY_SONG_FORMAT_PSM16) {
		vol_ok |= format == TABBY_SONG_FORMAT_PSM ? vol == TABBY_CMD_PSM_VOLUME : vol == TABBY_CMD_IT_VOLUME && c->param[0] <= 64;
		fx_ok |= in_range(fx, TABBY_CMD_PSM_FX, TABBY_CMD_PSM_FX + 255);
	} else if (format == TABBY_SONG_FORMAT_FAR) {
		vol_ok |= vol == TABBY_CMD_FAR_VOLUME;
		fx_ok |= (in_range(fx, TABBY_CMD_FAR_FX, TABBY_CMD_FAR_FX + 15) && c->param[1] < 16)
			|| (fx == TABBY_CMD_IT_LETTER('C') && c->param[1] == 0);
	} else if (format == TABBY_SONG_FORMAT_OKT) {
		fx_ok |= in_range(fx, TABBY_CMD_OKT_FX, TABBY_CMD_OKT_FX + 255);
	} else {
		fx_ok |= in_range(fx, TABBY_CMD_MOD_FX, TABBY_CMD_MOD_FX + 15);
	}
	return vol_ok && fx_ok;
}

/* Whether a staged pattern is the one the song has, cell by cell. An MO3's is stored in another
 * way once it's staged, so that never counts. */
static int same_pattern(const tabby_song_sequence *q, const struct tabby_staged_pattern *s)
{
	const struct tabby_song_pattern *was = s->pattern < q->pattern_slots ? &q->patterns[s->pattern] : NULL;
	uint32_t r, c;

	if (!was || s->removed || was->rows != (int32_t)s->rows || was->form != s->form || q->profile.format == TABBY_SONG_FORMAT_MO3)
		return 0;
	for (r = 0; r < s->rows; r++)
		for (c = 0; c < GRID; c++) {
			struct tabby_song_cell cell;

			tabby_song_cell_get(q, s->pattern, r, c, &cell);
			if (memcmp(&cell, &s->grid[(size_t)r * GRID + c], sizeof(cell)) != 0)
				return 0;
		}
	return 1;
}

/* An MO3's channels whose tracks end at their last filled cell: the ones that don't have the
 * cells of the file's track, compared in the staged form. A track's end counts under the BASS
 * rules. A channel with the file's cells ends where the file's track does, which can be at
 * another row, however its cells came to be the file's. A pattern of another length than the
 * file's has no channel of the file's. */
static int find_own_ends(tabby_edit *e, struct tabby_staged_pattern *s)
{
	const tabby_song_sequence *q = e->q;
	const uint32_t p = s->pattern;
	const size_t size = sizeof(*q->patterns) * q->pattern_slots;
	struct tabby_itr_pattern pat;
	tabby_song_sequence *file;
	uint32_t r, c;
	int err = TABBY_SONG_OK;

	s->own_ends = ~(uint64_t)0;
	if (p >= q->pattern_slots || q->patterns[p].file_rows != s->rows)
		return TABBY_SONG_OK;
	/* the song as if no edit had touched the pattern */
	file = (tabby_song_sequence *)tabby_song_mem_alloc(&e->mem, sizeof(*file));
	if (!file)
		return TABBY_SONG_ERR_NOMEM;
	*file = *q;
	file->patterns = (struct tabby_song_pattern *)tabby_song_mem_alloc(&e->mem, size);
	if (!file->patterns) {
		tabby_song_mem_free(&e->mem, file, sizeof(*file));
		return TABBY_SONG_ERR_NOMEM;
	}
	memcpy(file->patterns, q->patterns, size);
	memset(&file->patterns[p], 0, sizeof(file->patterns[p]));
	file->patterns[p].rows = (int32_t)s->rows;
	file->patterns[p].form = TABBY_FORM_SOURCE;

	memset(&pat, 0, sizeof(pat));
	if (s->form == TABBY_FORM_IT)
		err = tabby_itr_derive_pattern(file, p, &e->mem, &pat);
	if (err == TABBY_SONG_OK) {
		s->own_ends = 0;
		for (c = 0; c < GRID; c++)
			for (r = 0; r < s->rows && !((s->own_ends >> c) & 1); r++) {
				struct tabby_song_cell cell;

				memset(&cell, 0, sizeof(cell));
				if (s->form != TABBY_FORM_IT)
					tabby_song_cell_get(file, p, r, c, &cell);
				else if (r < (uint32_t)pat.rows && c < pat.width)
					tabby_itr_to_cell(&pat.cells[(size_t)r * pat.width + c], &cell);
				if (memcmp(&cell, &s->grid[(size_t)r * GRID + c], sizeof(cell)) != 0)
					s->own_ends |= (uint64_t)1 << c;
			}
		if (s->form == TABBY_FORM_IT)
			tabby_itr_free_pattern(&e->mem, &pat);
	}
	tabby_song_mem_free(&e->mem, file->patterns, size);
	tabby_song_mem_free(&e->mem, file, sizeof(*file));
	return err;
}

/* Checks one staged pattern and makes the cells the sequence gets */
static int build_pattern(tabby_edit *e, struct tabby_staged_pattern *s)
{
	const int format = e->q->profile.format;
	const uint32_t channels = s->form == TABBY_FORM_SOURCE ? tabby_edit_source_channels(format) : GRID;
	uint32_t r, c;

	if (s->removed)
		return TABBY_SONG_OK;
	for (r = 0; r < s->rows; r++)
		for (c = 0; c < GRID; c++) {
			const struct tabby_song_cell *cell = &s->grid[(size_t)r * GRID + c];

			if (!tabby_song_cell_ok(cell, format, e->q->profile.made_from, s->form) || (c >= channels && !tabby_song_cell_empty(cell))) {
				s->width = 0;
				return TABBY_SONG_ERR_ARGUMENT;
			}
			if (c >= s->width && !tabby_song_cell_empty(cell))
				s->width = c + 1;
		}
	/* one that stays as it is keeps its blank channels too */
	s->same = same_pattern(e->q, s);
	if (s->same)
		s->width = e->q->patterns[s->pattern].width;
	else if (format == TABBY_SONG_FORMAT_MO3 && find_own_ends(e, s) != TABBY_SONG_OK) {
		s->width = 0;
		return TABBY_SONG_ERR_NOMEM;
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
		if (!s->same) {
			p->edited = 1;
			p->own_ends = s->own_ends;
		}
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
#if TABBY_CHECK_BORROWED
	tabby_points_check(e->bank, 0);
#endif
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
