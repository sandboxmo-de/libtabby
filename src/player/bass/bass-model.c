/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS player's song, copied from the song model's BASS derivation
 * (src/song/derive-bass.c). The derivation is the one the structural dump
 * prints, so a value the dump checks is the value the player plays. */

#include "bass.h"


static void *zalloc(struct tabby_song_mem *mem, size_t n, size_t size, size_t *bytes)
{
	*bytes = (n ? n : 1) * size;
	return tabby_song_mem_zalloc(mem, *bytes);
}

void bass_song_release(struct bass_song *bs, struct tabby_song_mem *mem)
{
	if (!bs)
		return;
	if (bs->rows)
		tabby_song_mem_free(mem, bs->rows, bs->rows_bytes);
	if (bs->instruments)
		tabby_song_mem_free(mem, bs->instruments, bs->instruments_bytes);
	if (bs->samples)
		tabby_song_mem_free(mem, bs->samples, bs->samples_bytes);
	tabby_bass_free(&bs->model);
	memset(bs, 0, sizeof(*bs));
}

static void copy_envelope(const struct tabby_bass_envelope *in, struct bass_env *out)
{
	const unsigned filter = BASS_ENV_ON | BASS_ENV_FILTER;
	int i;

	out->flags = (uint8_t)(in->flags & ~(unsigned)BASS_ENV_TOP);
	if ((in->flags & filter) == filter && in->nodes < 2)
		out->flags |= BASS_ENV_TOP;
	out->nodes = (uint8_t)in->nodes;
	out->sus_start = (uint8_t)in->sustain_start;
	out->sus_end = (uint8_t)in->sustain_end;
	out->loop_start = (uint8_t)in->loop_start;
	out->loop_end = (uint8_t)in->loop_end;
	memset(out->x, 0, sizeof(out->x));
	memset(out->y, 0, sizeof(out->y));
	for (i = 0; i < (in->file_slots ? BASS_ENV_SLOTS : out->nodes); i++) {
		out->x[i] = in->ticks[i];
		out->y[i] = (int16_t)in->values[i];
	}
	out->first = 0;
	while (out->first + 1 < out->nodes && out->x[out->first + 1] == out->x[0])
		out->first++;
	out->before = out->nodes ? out->x[0] - 1 : 0;
}

void bass_copy_instrument(const struct tabby_bass_instrument *in, struct bass_instrument *out)
{
	int i;

	for (i = 0; i < 120; i++) {
		out->note[i] = in->note_map[i];
		out->sample[i] = in->sample_map[i];
	}
	for (i = 0; i < 3; i++)
		copy_envelope(&in->env[i], &out->env[i]);
	out->fadeout = in->fade;
	out->global_volume = (uint8_t)in->gvol;
	out->pan = (int16_t)in->pan;
	out->nna = (uint8_t)in->nna;
	out->dct = (uint8_t)in->dct;
	out->dca = (uint8_t)in->dca;
	out->pps = (int8_t)in->pps;
	out->ppc = (uint8_t)in->ppc;
	out->vol_swing = (uint8_t)in->vswing;
	out->pan_swing = (uint16_t)in->pswing;
	out->cutoff = (uint8_t)in->cutoff;
	out->resonance = (uint8_t)in->reso;
	out->vib_type = (uint8_t)in->vibtype;
	out->vib_sweep = (uint8_t)in->sweep;
	out->vib_depth = (uint8_t)in->depth;
	out->vib_rate = (uint8_t)in->rate;
	out->mute = (uint8_t)in->mute;
}

void bass_copy_sample(const struct tabby_bass_sample *in, struct bass_sample_info *out)
{
	out->tune = (uint32_t)in->tune;
	out->relnote = (int8_t)in->relnote;
	out->volume = (uint8_t)in->vol;
	out->pan = (int16_t)in->pan;
	out->global_volume = (uint8_t)in->gvol;
	out->vib_type = (uint8_t)in->vibtype;
	out->vib_sweep = (uint8_t)in->sweep;
	out->vib_depth = (uint8_t)in->depth;
	out->vib_rate = (uint8_t)in->rate;
}

/* The song's own values, everything but the tables */
static void copy_song(struct bass_song *bs, const struct tabby_bass_song *m)
{
	uint32_t i;

	bs->flags = m->flags & ~(uint32_t)BASS_FMT_S3M_IN_MO3;
	/* the mark means nothing in these */
	if (m->flags & (BASS_FMT_IT | BASS_FMT_S3M))
		bs->flags &= ~(uint32_t)BASS_FMT_MODPLUG;
	if (m->source == TABBY_SONG_FORMAT_MO3 && (m->flags & BASS_FMT_S3M))
		bs->flags |= BASS_FMT_S3M_IN_MO3;
	bs->level = m->level;
	bs->nch = m->nch;
	bs->channels = m->channels;
	bs->speed = m->speed;
	bs->tempo = m->tempo;
	bs->global_volume = m->globalvol;
	bs->separation = m->separation;
	bs->restart = m->restart;
	bs->norders = m->order_count;
	memcpy(bs->orders, m->orders, sizeof(bs->orders));
	for (i = 0; i < 64; i++) {
		bs->chn_pan[i] = (int16_t)m->chn_pan[i];
		bs->chn_vol[i] = (uint8_t)m->chn_vol[i];
	}
	for (i = 0; i < 16; i++)
		bs->sfx_macro[i] = m->sfx_kind[i] < 0 ? 0xFF : (uint8_t)m->sfx_kind[i];
	for (i = 0; i < 128; i++) {
		bs->zxx_macro[i][0] = m->zxx_kind[i] < 0 ? 0xFF : (uint8_t)m->zxx_kind[i];
		bs->zxx_macro[i][1] = (uint8_t)m->zxx_value[i];
	}
	bs->npatterns = m->past_rows ? 254 : (int)m->pattern_count;
}

/* The rows table: every order entry can name a pattern, so room for at least
 * 256 */
static uint16_t *make_rows(const struct tabby_bass_song *m, struct tabby_song_mem *mem, size_t *bytes)
{
	uint16_t *rows = (uint16_t *)zalloc(mem, m->pattern_count < 256 ? 256 : m->pattern_count, sizeof(*rows), bytes);
	uint32_t i;

	for (i = 0; rows && i < m->pattern_count && i < m->rows_count; i++)
		rows[i] = (uint16_t)m->rows[i];
	for (; rows && m->past_rows && i < 254; i++)
		rows[i] = (uint16_t)m->past_rows;
	return rows;
}

int bass_song_build(struct bass_song *bs, const tabby_song_sequence *q, int ruleset,
	struct tabby_song_mem *mem)
{
	const struct tabby_bass_song *m = &bs->model;
	uint32_t i;
	int err;

	memset(bs, 0, sizeof(*bs));
	err = tabby_bass_derive(q, ruleset, mem, &bs->model);
	if (err != 0)
		return err;

	copy_song(bs, m);
	bs->rows = make_rows(m, mem, &bs->rows_bytes);
	bs->ninstruments = (int)m->instrument_count;
	bs->instruments = (struct bass_instrument *)zalloc(mem, m->instrument_count + 1,
		sizeof(*bs->instruments), &bs->instruments_bytes);
	bs->nsamples = (int)m->sample_count;
	bs->samples = (struct bass_sample_info *)zalloc(mem, m->sample_count + 1, sizeof(*bs->samples),
		&bs->samples_bytes);
	if (!bs->rows || !bs->instruments || !bs->samples) {
		bass_song_release(bs, mem);
		return TABBY_SONG_ERR_NOMEM;
	}
	bs->seq = q;
	for (i = 0; i < m->instrument_count; i++)
		bass_copy_instrument(&m->instruments[i], &bs->instruments[i + 1]);
	for (i = 0; i < m->sample_count; i++)
		bass_copy_sample(&m->samples[i], &bs->samples[i + 1]);
	return 0;
}

int bass_song_update_build(struct bass_song_update *u, const struct bass_song *bs, const tabby_song_sequence *now,
	int ruleset, const uint8_t *changed, struct tabby_song_mem *mem)
{
	memset(u, 0, sizeof(*u));
	if (tabby_bass_update(&bs->model, now, ruleset, changed, mem, &u->m) != 0)
		return TABBY_SONG_ERR_NOMEM;
	u->rows = make_rows(&u->m, mem, &u->rows_bytes);
	if (!u->rows) {
		bass_song_update_free(u, mem);
		return TABBY_SONG_ERR_NOMEM;
	}
	return 0;
}

void bass_song_update_swap(struct bass_song_update *u, struct bass_song *bs)
{
	const struct tabby_bass_song old = bs->model;
	uint16_t *rows = bs->rows;
	const size_t bytes = bs->rows_bytes;

	/* the sample and instrument records stay with the song */
	u->m.samples = old.samples;
	u->m.sample_count = old.sample_count;
	u->m.instruments = old.instruments;
	u->m.instrument_count = old.instrument_count;
	bs->model = u->m;
	bs->rows = u->rows;
	bs->rows_bytes = u->rows_bytes;
	copy_song(bs, &bs->model);
	u->m = old;
	u->m.samples = NULL;
	u->m.sample_count = 0;
	u->m.instruments = NULL;
	u->m.instrument_count = 0;
	u->rows = rows;
	u->rows_bytes = bytes;
}

void bass_song_update_free(struct bass_song_update *u, struct tabby_song_mem *mem)
{
	if (u->rows)
		tabby_song_mem_free(mem, u->rows, u->rows_bytes);
	tabby_bass_free(&u->m);
	memset(u, 0, sizeof(*u));
}

void bass_copy_cell(const struct tabby_bass_cell *c, struct bass_cell *out)
{
	int k;

	memset(out, 0, sizeof(*out));
	out->note = c->note;
	out->instr = c->instrument;
	out->ncmd = c->count;
	out->past_track = c->past_track;
	for (k = 0; k < c->count && k < BASS_CELL_CMDS; k++) {
		out->cmd[k][0] = (uint8_t)c->cmd[k];
		out->cmd[k][1] = c->param[k];
	}
}

void bass_song_cell(const struct bass_song *bs, struct bass_row *last, int pattern, int row, int channel,
	struct bass_cell *out)
{
	memset(out, 0, sizeof(*out));
	if (pattern < 0 || pattern >= bs->npatterns || row < 0 || row >= bs->rows[pattern] || channel < 0
	    || channel >= bs->channels || channel >= 64)
		return;
	if (!last->valid || pattern != last->pattern || row != last->row) {
		tabby_bass_row(&bs->model, bs->seq, (uint32_t)pattern, (uint32_t)row, last->cells);
		last->valid = 1;
		last->pattern = pattern;
		last->row = row;
	}
	bass_copy_cell(&last->cells[channel], out);
}
