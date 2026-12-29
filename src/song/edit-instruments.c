/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits of an instrument set (SPEC-edit 7.3, 8). What the edit doesn't touch stays the
 * same record in the new table. */

#include <string.h>

#include "edit-internal.h"

#define MAX_INSTRUMENTS 65535u
/* the highest fadeout an import gives, 64 times the word in an IT of the old layout */
#define FADEOUT_MAX (64u * 65535u)

/* What a host can change in flags */
#define EDIT_FLAGS (0xFFFu | TABBY_INS_FILTER | TABBY_INS_SET_PAN)

/* ------------------------------------------------------------------------ */
/* Staging */

/* Gives a sample map the numbers its samples have after a move; whether any changed */
static int renumber(const tabby_edit *e, uint16_t map[120])
{
	int k, changed = 0;

	if (!e->moved || !e->fix_references)
		return 0;
	for (k = 0; k < 120; k++) {
		const uint32_t to = tabby_moved(e->moved, e->bank_count, map[k]);

		if (to != map[k]) {
			map[k] = (uint16_t)to;
			changed = 1;
		}
	}
	return changed;
}

/* The old number of what's in slot n, after the move if there is one, or 0 */
static uint32_t source(const tabby_edit *e, uint32_t n)
{
	if (e->ins_move_staged)
		return n <= e->ins_from_count && e->ins_from ? e->ins_from[n - 1] : 0;
	return n <= e->ins_count ? n : 0;
}

/* The record that slot n starts from, or NULL. It's valid until the commit. */
static const struct tabby_song_instrument *current(const tabby_edit *e, uint32_t n)
{
	const uint32_t from = source(e, n);

	return from ? e->ins->ins[from - 1] : NULL;
}

static struct tabby_staged_instrument *stage(tabby_edit *e, uint32_t n)
{
	struct tabby_staged_instrument *s;

	for (s = e->instruments; s; s = s->next)
		if (s->n == n)
			return s;
	s = (struct tabby_staged_instrument *)tabby_song_mem_zalloc(&e->mem, sizeof(*s));
	if (!s) {
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
		return NULL;
	}
	s->n = n;
	if (current(e, n))
		s->was = *current(e, n);
	else
		tabby_song_instrument_defaults(&s->was);
	renumber(e, s->was.sample_map);
	s->rec = s->was;
	s->next = e->instruments;
	e->instruments = s;
	return s;
}

struct tabby_song_instrument *tabby_edit_instrument(tabby_edit *e, uint32_t n)
{
	struct tabby_staged_instrument *s;

	if (!e || e->state != TABBY_EDIT_OPEN)
		return NULL;
	if (n < 1 || n > MAX_INSTRUMENTS) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	s = stage(e, n);
	if (!s)
		return NULL;
	if (s->removed) {
		s->removed = 0;
		tabby_song_instrument_defaults(&s->rec);
	}
	return &s->rec;
}

int tabby_edit_instrument_origin(tabby_edit *e, uint32_t n, int origin)
{
	struct tabby_staged_instrument *s;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	for (s = e->instruments; s && s->n != n; s = s->next)
		;
	if (origin < TABBY_INSTRUMENT_CHANGED || origin > TABBY_INSTRUMENT_FROM_ELSEWHERE || (s ? s->removed : !current(e, n)))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	s = stage(e, n);
	if (!s)
		return e->error;
	s->origin = origin;
	return TABBY_SONG_OK;
}

int tabby_edit_instrument_remove(tabby_edit *e, uint32_t n)
{
	struct tabby_staged_instrument *s;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if (n < 1 || n > (e->ins_move_staged ? e->ins_from_count : e->ins_count))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	s = stage(e, n);
	if (!s)
		return e->error;
	s->removed = 1;
	return TABBY_SONG_OK;
}

int tabby_edit_map_instruments(tabby_edit *e, const uint32_t *from, uint32_t count, int fix_references)
{
	int error;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if ((!from && count) || count > MAX_INSTRUMENTS || e->ins_move_staged || e->instruments || (fix_references && e->staged))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	e->ins_from_count = count;
	e->ins_move_staged = 1;
	e->ins_fix_references = fix_references != 0;
	error = tabby_edit_take_move(e, from, count, e->ins_count, &e->ins_from, &e->ins_moved);
	if (error != TABBY_SONG_OK)
		return tabby_edit_fail(e, error);
	if (fix_references && (e->q->settings.flags & TABBY_SONG_INSTRUMENTS))
		return tabby_edit_renumber_cells(e, e->ins_moved, e->ins_count);
	return TABBY_SONG_OK;
}

void tabby_edit_instruments_end(tabby_edit *e)
{
	if (e->ins_from)
		tabby_song_mem_free(&e->mem, e->ins_from, sizeof(*e->ins_from) * (e->ins_from_count + 1u));
	if (e->ins_moved)
		tabby_song_mem_free(&e->mem, e->ins_moved, sizeof(*e->ins_moved) * (e->ins_count + 1u));
	while (e->instruments) {
		struct tabby_staged_instrument *s = e->instruments;

		e->instruments = s->next;
		tabby_song_mem_free(&e->mem, s, sizeof(*s));
	}
}

/* ------------------------------------------------------------------------ */
/* Prepare: the records */

static int same_envelope(const struct tabby_song_envelope *a, const struct tabby_song_envelope *b)
{
	int k;

	if (a->nodes != b->nodes || a->loop_start != b->loop_start || a->loop_end != b->loop_end
	    || a->sustain_start != b->sustain_start || a->sustain_end != b->sustain_end)
		return 0;
	for (k = 0; k < a->nodes && k < TABBY_ENV_NODES; k++)
		if (a->ticks[k] != b->ticks[k] || a->values[k] != b->values[k])
			return 0;
	return 1;
}

static uint8_t node_in(uint8_t n, uint8_t nodes)
{
	return !nodes ? 0 : n < nodes ? n : (uint8_t)(nodes - 1);
}

/* Fits a loop's or sustain's two node numbers. */
static void fit_pair(uint8_t *start, uint8_t *end, uint8_t nodes)
{
	*start = node_in(*start, nodes);
	*end = node_in(*end, nodes);
	if (*end < *start)
		*end = *start;
}

/* Checks a changed envelope. The ticks can come in any order, as they do in files, and an
 * old IT instrument has values above 64.
 * Files can also have a loop or sustain past the last node, which stays until one of its
 * numbers or the node count changes. */
static int tidy_envelope(struct tabby_song_envelope *env, const struct tabby_song_envelope *was)
{
	int k;

	if (env->nodes > TABBY_ENV_NODES)
		return -1;
	for (k = 0; k < env->nodes; k++)
		if (env->ticks[k] < 0 || env->ticks[k] > 65535)
			return -1;
	if (env->nodes != was->nodes || env->loop_start != was->loop_start || env->loop_end != was->loop_end)
		fit_pair(&env->loop_start, &env->loop_end, env->nodes);
	if (env->nodes != was->nodes || env->sustain_start != was->sustain_start || env->sustain_end != was->sustain_end)
		fit_pair(&env->sustain_start, &env->sustain_end, env->nodes);
	return 0;
}

/* The slots past the last node, which the IT rules read for a loop that's there: as they were
 * while the count is the same, and 0 with another */
static void set_unused_slots(struct tabby_song_envelope *env, const struct tabby_song_envelope *was)
{
	int k;

	for (k = env->nodes; k < TABBY_ENV_NODES; k++) {
		env->ticks[k] = env->nodes == was->nodes ? was->ticks[k] : 0;
		env->values[k] = env->nodes == was->nodes ? was->values[k] : 0;
	}
}

/* Everything that's heard but the maps, the envelopes and the fadeout */
static int same_values(const struct tabby_song_instrument *a, const struct tabby_song_instrument *b)
{
	return a->flags == b->flags && a->pan == b->pan && a->global_volume == b->global_volume && a->nna == b->nna
		&& a->dct == b->dct && a->dca == b->dca && a->pps == b->pps && a->ppc == b->ppc
		&& a->vol_swing == b->vol_swing && a->pan_swing == b->pan_swing && a->cutoff == b->cutoff
		&& a->resonance == b->resonance && a->midi_channel_mask == b->midi_channel_mask
		&& a->midi_program == b->midi_program && a->midi_bank == b->midi_bank && a->vib_type == b->vib_type
		&& a->vib_sweep == b->vib_sweep && a->vib_depth == b->vib_depth && a->vib_rate == b->vib_rate
		&& a->mute == b->mute;
}

/* The record a staged one becomes, with what an edit can change, checked where it was
 * changed. fresh is for one the set doesn't have. */
static int tidy(const struct tabby_staged_instrument *st, int fresh, int xm, struct tabby_song_instrument *out)
{
	const struct tabby_song_instrument *was = &st->was;
	struct tabby_song_instrument s = st->rec;
	int k, edited = 0;

	s.flags = (was->flags & ~EDIT_FLAGS) | (s.flags & EDIT_FLAGS);
	s.first_sample = was->first_sample;
	s.sample_count = was->sample_count;
	s.xm_fadeout = was->xm_fadeout;
	s.xm_reach = was->xm_reach;
	memcpy(s.xm_keymap, was->xm_keymap, sizeof(s.xm_keymap));
	s.xm_env = NULL;
	s.layout = was->layout;
	s.name_blank = was->name_blank;

	if (!tabby_edit_text_ok(s.name) || !tabby_edit_text_ok(s.filename)
	    || (s.pan != was->pan && s.pan > 256) || (s.global_volume != was->global_volume && s.global_volume > 128)
	    || (s.nna != was->nna && s.nna > 3) || (s.dct != was->dct && s.dct > 3) || (s.dca != was->dca && s.dca > 2)
	    || (s.pps != was->pps && (s.pps < -32 || s.pps > 32)) || (s.ppc != was->ppc && s.ppc > 119)
	    || (s.vol_swing != was->vol_swing && s.vol_swing > 100) || (s.pan_swing != was->pan_swing && s.pan_swing > 64)
	    || (s.fadeout != was->fadeout && s.fadeout > FADEOUT_MAX))
		return TABBY_SONG_ERR_ARGUMENT;
	for (k = 0; k < 120; k++)
		if (s.note_map[k] != was->note_map[k] && s.note_map[k] > 119)
			return TABBY_SONG_ERR_ARGUMENT;
	if (memcmp(s.note_map, was->note_map, sizeof(s.note_map)) != 0)
		edited |= TABBY_EDITED_FIELDS;
	if (memcmp(s.sample_map, was->sample_map, sizeof(s.sample_map)) != 0)
		edited |= TABBY_EDITED_FIELDS | TABBY_EDITED_MAP;
	for (k = 0; k < 3; k++) {
		s.env[k].filled = was->env[k].filled;
		if (!same_envelope(&s.env[k], &was->env[k])) {
			if (tidy_envelope(&s.env[k], &was->env[k]) != 0)
				return TABBY_SONG_ERR_ARGUMENT;
			s.env[k].filled = 0;
			edited |= TABBY_EDITED_FIELDS | TABBY_EDITED_ENVELOPE << k;
		}
		set_unused_slots(&s.env[k], &was->env[k]);
		if ((s.flags ^ was->flags) & (0xFu << (4 * k)))
			edited |= TABBY_EDITED_ENVELOPE << k;
	}
	if (s.fadeout != was->fadeout)
		edited |= TABBY_EDITED_FIELDS | TABBY_EDITED_FADEOUT;
	if (!same_values(&s, was))
		edited |= TABBY_EDITED_FIELDS;
	/* one that BASS's walk of an XM file never got to has nothing stored, and it plays once
	 * it's edited */
	if (fresh || (xm && edited && s.xm_reach != TABBY_SONG_XM_HEADER))
		edited = TABBY_EDITED_FIELDS | TABBY_EDITED_MAP | TABBY_EDITED_FADEOUT | 7 * TABBY_EDITED_ENVELOPE;
	if (edited && xm)
		s.xm_reach = TABBY_SONG_XM_HEADER;
	if (strcmp(s.name, was->name) != 0)
		s.name_blank = tabby_edit_blank(s.name);
	s.edited = (uint8_t)(was->edited | edited);
	*out = s;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Prepare: the table */

/* An MO3 file's stored records and names, which the BASS rules read, for the new table */
static int build_mo3(tabby_edit *e, struct tabby_set_build *sb)
{
	const struct tabby_song_instruments *was = &sb->change.was;
	struct tabby_song_instruments *now = &sb->change.now;
	const size_t record = TABBY_SONG_MO3_INSTRUMENT_RECORD, names = (size_t)2 * TABBY_SONG_TEXT_MAX;
	const struct tabby_staged_instrument *st;
	uint32_t i;
	int k;

	now->mo3_records = (uint8_t *)tabby_song_mem_zalloc(&e->ins->mem, (size_t)TABBY_MO3_INS_BYTES * now->count);
	if (!now->mo3_records)
		return TABBY_SONG_ERR_NOMEM;
	for (i = 0; i < now->count; i++) {
		uint8_t *r = now->mo3_records + record * i;
		const uint32_t from = source(e, i + 1);

		if (from && (now->ins[i] || !was->ins[from - 1])) {
			memcpy(r, was->mo3_records + record * (from - 1), record);
			memcpy(now->mo3_records + record * now->count + names * i,
				was->mo3_records + record * was->count + names * (from - 1), names);
		} else {
			/* one that maps every note to no sample */
			for (k = 0; k < 120; k++)
				r[4 + 4 * k + 2] = r[4 + 4 * k + 3] = 255;
		}
		for (k = 0; k < 120 && e->moved && e->fix_references; k++) {
			/* the sample, counted from 0 */
			uint8_t *at = r + 4 + 4 * k + 2;
			const uint32_t n = ((at[0] | (uint32_t)at[1] << 8) + 1) & 0xFFFF;
			const uint32_t to = (tabby_moved(e->moved, e->bank_count, n) + 0xFFFF) & 0xFFFF;

			at[0] = (uint8_t)to;
			at[1] = (uint8_t)(to >> 8);
		}
	}
	for (st = e->instruments; st; st = st->next)
		if (!st->removed) {
			char *name = (char *)now->mo3_records + record * now->count + names * (st->n - 1);

			memcpy(name, st->rec.name, TABBY_SONG_TEXT_MAX);
			memcpy(name + TABBY_SONG_TEXT_MAX, st->rec.filename, TABBY_SONG_TEXT_MAX);
		}
	return TABBY_SONG_OK;
}

/* Puts a record of its own in slot i of the new table */
static int put(tabby_edit *e, struct tabby_set_build *sb, uint32_t i, const struct tabby_song_instrument *rec,
	const struct tabby_song_xm_envelopes *xm_env)
{
	struct tabby_song_mem *m = &e->ins->mem;
	struct tabby_song_instrument *in = (struct tabby_song_instrument *)tabby_song_mem_alloc(m, sizeof(*in));

	if (!in)
		return TABBY_SONG_ERR_NOMEM;
	*in = *rec;
	in->xm_env = NULL;
	sb->change.now.ins[i] = in;
	sb->mine[i] = 1;
	if (xm_env) {
		struct tabby_song_xm_envelopes *env = (struct tabby_song_xm_envelopes *)tabby_song_mem_alloc(m, sizeof(*env));

		if (!env)
			return TABBY_SONG_ERR_NOMEM;
		*env = *xm_env;
		in->xm_env = env;
	}
	return TABBY_SONG_OK;
}

int tabby_edit_set_build(tabby_edit *e)
{
	tabby_song_instruments *s = e->ins;
	const struct tabby_staged_instrument *st;
	struct tabby_set_build *sb;
	uint32_t i, count = e->ins_move_staged ? e->ins_from_count : e->ins_count;
	int error;

	if (!e->instruments && !e->ins_move_staged && (!e->moved || !e->fix_references))
		return TABBY_SONG_OK;
	/* others' references would go wrong unseen */
	if (e->ins_move_staged && s->bound != (uint32_t)(e->q->ins == s))
		return TABBY_SONG_ERR_ARGUMENT;
	for (st = e->instruments; st; st = st->next)
		if (st->n > count)
			count = st->n;
	sb = (struct tabby_set_build *)tabby_song_mem_zalloc(&e->mem, sizeof(*sb));
	if (!sb)
		return TABBY_SONG_ERR_NOMEM;
	e->set_build = sb;
	sb->change.insset = s;
	sb->change.was = sb->change.now = *s;
	sb->change.now.ins = NULL;
	sb->change.now.mo3_records = NULL;
	sb->change.now.count = count;
	sb->kept = (uint8_t *)tabby_song_mem_zalloc(&e->mem, s->count + 1u);
	if (!sb->kept)
		return TABBY_SONG_ERR_NOMEM;
	if (count > s->count)
		sb->change.now.grown = count;
	sb->change.moved = e->ins_moved;
	sb->change.renumbered = e->ins_fix_references;
	if (count) {
		sb->change.now.ins = (struct tabby_song_instrument **)tabby_song_mem_zalloc(&s->mem, sizeof(*s->ins) * count);
		sb->mine = (uint8_t *)tabby_song_mem_zalloc(&e->mem, count);
		sb->change.origin = sb->origin = (uint8_t *)tabby_song_mem_zalloc(&e->mem, count);
		if (!sb->change.now.ins || !sb->mine || !sb->origin)
			return TABBY_SONG_ERR_NOMEM;
	}
	for (i = 0; i < count; i++) {
		const struct tabby_song_instrument *in = current(e, i + 1);
		struct tabby_song_instrument rec;
		int renumbered;

		for (st = e->instruments; st && st->n != i + 1; st = st->next)
			;
		if (st ? st->removed : !in)
			continue;
		rec = st ? st->was : *in;
		/* a staged one has its map renumbered already */
		renumbered = st && in ? memcmp(st->was.sample_map, in->sample_map, sizeof(rec.sample_map)) != 0
			: renumber(e, rec.sample_map);
		if (st) {
			error = tidy(st, !in, s->format == TABBY_SONG_FORMAT_XM, &rec);
			if (error != TABBY_SONG_OK)
				return error;
			sb->origin[i] = (uint8_t)st->origin;
		}
		if (renumbered)
			rec.edited |= TABBY_EDITED_MAP;
		if (!st && !renumbered && !sb->kept[source(e, i + 1) - 1]) {
			sb->change.now.ins[i] = s->ins[source(e, i + 1) - 1];
			sb->kept[source(e, i + 1) - 1] = 1;
			continue;
		}
		error = put(e, sb, i, &rec, in ? in->xm_env : NULL);
		if (error != TABBY_SONG_OK)
			return error;
	}
	return s->mo3_records && count ? build_mo3(e, sb) : TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Commit and after */

void tabby_edit_set_swap(tabby_edit *e)
{
	struct tabby_set_build *sb = e->set_build;

	if (!sb)
		return;
	e->ins->ins = sb->change.now.ins;
	e->ins->mo3_records = sb->change.now.mo3_records;
	e->ins->count = sb->change.now.count;
	e->ins->grown = sb->change.now.grown;
}

void tabby_edit_set_drop(tabby_edit *e)
{
	struct tabby_set_build *sb = e->set_build;
	struct tabby_song_mem *m = &e->ins->mem;
	struct tabby_song_instruments *t;
	uint32_t i;
	int done;

	if (!sb)
		return;
	/* the table that isn't the set's, with the records only it has */
	done = e->state == TABBY_EDIT_COMMITTED;
	t = done ? &sb->change.was : &sb->change.now;
	if (t->ins) {
		for (i = 0; i < t->count; i++) {
			if (!t->ins[i] || (done ? sb->kept[i] : !sb->mine || !sb->mine[i]))
				continue;
			tabby_song_mem_free(m, (void *)t->ins[i]->xm_env, sizeof(*t->ins[i]->xm_env));
			tabby_song_mem_free(m, t->ins[i], sizeof(*t->ins[i]));
		}
		tabby_song_mem_free(m, t->ins, sizeof(*t->ins) * t->count);
	}
	if (t->mo3_records)
		tabby_song_mem_free(m, t->mo3_records, (size_t)TABBY_MO3_INS_BYTES * t->count);
	if (sb->mine)
		tabby_song_mem_free(&e->mem, sb->mine, sb->change.now.count);
	if (sb->origin)
		tabby_song_mem_free(&e->mem, sb->origin, sb->change.now.count);
	if (sb->kept)
		tabby_song_mem_free(&e->mem, sb->kept, sb->change.was.count + 1u);
	tabby_song_mem_free(&e->mem, sb, sizeof(*sb));
	e->set_build = NULL;
}
