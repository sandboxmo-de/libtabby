/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits of an instrument set (SPEC-edit 7.3, 8). What the edit doesn't touch stays the
 * same record in the new table. */

#include <string.h>

#include "edit-internal.h"

/* ------------------------------------------------------------------------ */
/* Prepare */

/* Gives a sample map the numbers its samples have after a move; whether any changed */
static int renumber(const tabby_edit *e, uint16_t map[120])
{
	int k, changed = 0;

	for (k = 0; k < 120; k++) {
		const uint32_t to = tabby_moved(e->moved, e->bank->count, map[k]);

		if (to != map[k]) {
			map[k] = (uint16_t)to;
			changed = 1;
		}
	}
	return changed;
}

/* An MO3 file's stored records, which the BASS rules read, with the same done to them */
static int build_mo3(tabby_edit *e, struct tabby_set_build *sb)
{
	const struct tabby_song_instruments *was = &sb->change.was;
	uint32_t i;
	int k;

	sb->change.now.mo3_records = (uint8_t *)tabby_song_mem_alloc(&e->ins->mem, (size_t)TABBY_MO3_INS_BYTES * was->count);
	if (!sb->change.now.mo3_records)
		return TABBY_SONG_ERR_NOMEM;
	memcpy(sb->change.now.mo3_records, was->mo3_records, (size_t)TABBY_MO3_INS_BYTES * was->count);
	for (i = 0; i < was->count; i++)
		for (k = 0; k < 120; k++) {
			/* the sample, counted from 0 */
			uint8_t *at = sb->change.now.mo3_records + (size_t)TABBY_SONG_MO3_INSTRUMENT_RECORD * i + 4 + 4 * k + 2;
			const uint32_t n = ((at[0] | (uint32_t)at[1] << 8) + 1) & 0xFFFF;
			const uint32_t to = (tabby_moved(e->moved, e->bank->count, n) + 0xFFFF) & 0xFFFF;

			at[0] = (uint8_t)to;
			at[1] = (uint8_t)(to >> 8);
		}
	return TABBY_SONG_OK;
}

int tabby_edit_set_build(tabby_edit *e)
{
	tabby_song_instruments *s = e->ins;
	struct tabby_set_build *sb;
	uint32_t i;

	if (!e->moved || !e->fix_references)
		return TABBY_SONG_OK;
	sb = (struct tabby_set_build *)tabby_song_mem_zalloc(&e->mem, sizeof(*sb));
	if (!sb)
		return TABBY_SONG_ERR_NOMEM;
	e->set_build = sb;
	sb->change.insset = s;
	sb->change.was = sb->change.now = *s;
	sb->change.now.ins = NULL;
	sb->change.now.mo3_records = NULL;
	if (s->count) {
		sb->change.now.ins = (struct tabby_song_instrument **)tabby_song_mem_zalloc(&s->mem, sizeof(*s->ins) * s->count);
		sb->mine = (uint8_t *)tabby_song_mem_zalloc(&e->mem, s->count);
		if (!sb->change.now.ins || !sb->mine)
			return TABBY_SONG_ERR_NOMEM;
	}
	for (i = 0; i < s->count; i++) {
		uint16_t map[120];
		struct tabby_song_instrument *in;

		sb->change.now.ins[i] = s->ins[i];
		if (!s->ins[i])
			continue;
		memcpy(map, s->ins[i]->sample_map, sizeof(map));
		if (!renumber(e, map))
			continue;
		in = (struct tabby_song_instrument *)tabby_song_mem_alloc(&s->mem, sizeof(*in));
		if (!in)
			return TABBY_SONG_ERR_NOMEM;
		*in = *s->ins[i];
		in->xm_env = NULL;
		sb->change.now.ins[i] = in;
		sb->mine[i] = 1;
		if (s->ins[i]->xm_env) {
			struct tabby_song_xm_envelopes *env = (struct tabby_song_xm_envelopes *)tabby_song_mem_alloc(&s->mem, sizeof(*env));

			if (!env)
				return TABBY_SONG_ERR_NOMEM;
			*env = *s->ins[i]->xm_env;
			in->xm_env = env;
		}
		memcpy(in->sample_map, map, sizeof(map));
		in->edited |= TABBY_EDITED_MAP;
	}
	return s->mo3_records ? build_mo3(e, sb) : TABBY_SONG_OK;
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
}

void tabby_edit_set_drop(tabby_edit *e)
{
	struct tabby_set_build *sb = e->set_build;
	struct tabby_song_instruments *t;
	struct tabby_song_mem *m = &e->ins->mem;
	uint32_t i;

	if (!sb)
		return;
	/* the table that isn't the set's, with the records only it has */
	t = e->state == TABBY_EDIT_COMMITTED ? &sb->change.was : &sb->change.now;
	if (t->ins) {
		for (i = 0; i < t->count; i++)
			if (sb->mine && sb->mine[i] && t->ins[i]) {
				tabby_song_mem_free(m, (void *)t->ins[i]->xm_env, sizeof(*t->ins[i]->xm_env));
				tabby_song_mem_free(m, t->ins[i], sizeof(*t->ins[i]));
			}
		tabby_song_mem_free(m, t->ins, sizeof(*t->ins) * t->count);
	}
	if (t->mo3_records)
		tabby_song_mem_free(m, t->mo3_records, (size_t)TABBY_MO3_INS_BYTES * t->count);
	if (sb->mine)
		tabby_song_mem_free(&e->mem, sb->mine, sb->change.was.count);
	tabby_song_mem_free(&e->mem, sb, sizeof(*sb));
	e->set_build = NULL;
}
