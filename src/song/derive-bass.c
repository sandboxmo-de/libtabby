/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* What the BASS-rules player derives from an IT import when it starts
 * (SPEC-load-it 11.1 and 11.3 to 11.6, SPEC-song 14.2). The player itself
 * doesn't exist yet; the structural dump prints this. */

#include <math.h>
#include <string.h>

#include "song-internal.h"

int tabby_bass_level(int m)
{
	if (m < 52)
		return m - 52;
	return (int)trunc(log((double)(m - 51)) * (double)6.4516129f);
}

int32_t tabby_bass_it_tune(uint32_t c5speed, int ruleset)
{
	double a, b, y;

	if (c5speed == 0)
		c5speed = 8363;
	if (ruleset == TABBY_SONG_RULES_BASS18) {
		a = 1536.0 / log(2.0);
		b = 1.0 / 8363.0;
	} else {
		a = (double)(float)(1536.0 / log(2.0));
		b = (double)(float)(1.0 / 8363.0);
	}
	y = a * log((double)c5speed * b) - 1408.0;
	y = y >= 0 ? y + 0.55 : y - 0.55;
	return (int32_t)trunc(y);
}

static int hexval(int ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F')
		return ch - 'A' + 10;
	return -1;
}

/* strtol in base 16. Values too large for any long saturate; nothing that
 * reads the result tells saturated values apart, so the width doesn't
 * matter. */
long tabby_bass_hex_number(const char *s)
{
	const long big = 0x7FFFFFFFL;
	long v = 0;
	int neg = 0;

	while (*s == ' ' || (*s >= 9 && *s <= 13))
		s++;
	if (*s == '+' || *s == '-') {
		neg = *s == '-';
		s++;
	}
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && hexval((unsigned char)s[2]) >= 0)
		s += 2;
	for (; hexval((unsigned char)*s) >= 0; s++) {
		if (v < big)
			v = v * 16 + hexval((unsigned char)*s);
		if (v > big)
			v = big;
	}
	return neg ? -v : v;
}

/* A macro slot's text: the bytes up to the first NUL, at most 32 */
static void slot_text(const uint8_t *slot, char *out)
{
	int i;

	for (i = 0; i < 32 && slot[i]; i++)
		out[i] = (char)slot[i];
	out[i] = 0;
}

static void macro_summary(const tabby_song_sequence *q, struct tabby_bass_song *bs)
{
	char t[33];
	int i;

	for (i = 0; i < 16; i++)
		bs->sfx_kind[i] = i == 0 ? 0 : -1;
	for (i = 0; i < 128; i++) {
		bs->zxx_kind[i] = i < 16 ? 1 : -1;
		bs->zxx_value[i] = i < 16 ? i * 8 : 0;
	}
	for (i = 0; i < 16; i++) {
		slot_text(q->macros + 32 * (9 + i), t);
		if (strncmp(t, "F0F0", 4) == 0) {
			long n = tabby_bass_hex_number(t + 4);

			bs->sfx_kind[i] = n == 0 ? 0 : n == 1 ? 1 : -1;
		}
	}
	for (i = 0; i < 128; i++) {
		slot_text(q->macros + 32 * (25 + i), t);
		if (strlen(t) > 6 && strncmp(t, "F0F00", 5) == 0 && t[5] >= '0' && t[5] <= '2') {
			long n = tabby_bass_hex_number(t + 6);

			if (n >= 0 && n <= 0x7F) {
				bs->zxx_kind[i] = t[5] - '0';
				bs->zxx_value[i] = t[5] == '2' ? ((n >> 4) == 1 ? 1 : 0) : (int)n;
			}
		}
	}
}

/* The BASS command of each IT letter A..Z, with the same meaning; K and L
 * split into two commands below */
static const uint8_t it_letter[26] = {
	TABBY_BASS_IT_SPEED, TABBY_BASS_JUMP, TABBY_BASS_BREAK, TABBY_BASS_IT_VOLUME_SLIDE,
	TABBY_BASS_IT_PORTA_DOWN, TABBY_BASS_IT_PORTA_UP, TABBY_BASS_TONE_PORTA, TABBY_BASS_VIBRATO,
	TABBY_BASS_IT_TREMOR, TABBY_BASS_ARPEGGIO, 0, 0, TABBY_BASS_IT_CHANNEL_VOLUME,
	TABBY_BASS_IT_CHANNEL_VOLUME_SLIDE, TABBY_BASS_OFFSET, TABBY_BASS_IT_PAN_SLIDE,
	TABBY_BASS_IT_RETRIG, TABBY_BASS_TREMOLO, TABBY_BASS_IT_SPECIAL, TABBY_BASS_IT_TEMPO,
	TABBY_BASS_IT_FINE_VIBRATO, TABBY_BASS_GLOBAL_VOLUME, TABBY_BASS_IT_GLOBAL_VOLUME_SLIDE,
	TABBY_BASS_SET_PAN, TABBY_BASS_PANBRELLO, TABBY_BASS_MIDI_MACRO,
};

static void add_cmd(struct tabby_bass_cell *c, uint16_t cmd, int param)
{
	if (c->count < 4) {
		c->cmd[c->count] = cmd;
		c->param[c->count] = (uint8_t)param;
		c->count++;
	}
}

static int imin(int a, int b)
{
	return a < b ? a : b;
}

static void derive_cell(const struct tabby_song_cell *in, int dropped, struct tabby_bass_cell *out)
{
	static const uint8_t porta[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };
	struct tabby_song_cell c = *in;
	int p;

	memset(out, 0, sizeof(*out));
	if (dropped) {
		c.note = TABBY_NOTE_NONE;
		c.instrument = 0;
		c.type[0] = TABBY_CMD_NONE;
		c.param[0] = 0;
	}
	if (c.note >= TABBY_NOTE_FIRST && c.note <= TABBY_NOTE_LAST)
		out->note = (uint8_t)c.note;
	else if (c.note == TABBY_NOTE_CUT)
		out->note = TABBY_BASS_NOTE_CUT;
	else if (c.note == TABBY_NOTE_OFF || c.note == TABBY_NOTE_FADE)
		out->note = TABBY_BASS_NOTE_OFF;
	out->instrument = (uint8_t)c.instrument;

	p = c.param[0];
	switch (c.type[0]) {
	case TABBY_CMD_IT_VOLUME: add_cmd(out, TABBY_BASS_SET_VOLUME, imin(p, 64)); break;
	case TABBY_CMD_IT_PAN: add_cmd(out, TABBY_BASS_SET_PAN, imin(p * 4, 255)); break;
	case TABBY_CMD_IT_FINE_VOLUME_UP: add_cmd(out, TABBY_BASS_IT_VOLCOL_SLIDE, imin(p, 9)); break;
	case TABBY_CMD_IT_FINE_VOLUME_DOWN: add_cmd(out, TABBY_BASS_IT_VOLCOL_SLIDE, imin(p, 9) + 10); break;
	case TABBY_CMD_IT_VOLUME_SLIDE_UP: add_cmd(out, TABBY_BASS_IT_VOLCOL_SLIDE, imin(p, 9) + 20); break;
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN: add_cmd(out, TABBY_BASS_IT_VOLCOL_SLIDE, imin(p, 9) + 30); break;
	case TABBY_CMD_IT_PITCH_DOWN: add_cmd(out, TABBY_BASS_IT_VOLCOL_PITCH_DOWN, p); break;
	case TABBY_CMD_IT_PITCH_UP: add_cmd(out, TABBY_BASS_IT_VOLCOL_PITCH_UP, p); break;
	case TABBY_CMD_IT_TONE_PORTAMENTO: add_cmd(out, TABBY_BASS_TONE_PORTA, porta[imin(p, 9)]); break;
	case TABBY_CMD_IT_VIBRATO_DEPTH: add_cmd(out, TABBY_BASS_VIBRATO, imin(p, 9)); break;
	default: break;
	}

	p = c.param[1];
	if (c.type[1] == TABBY_CMD_IT_LETTER('K')) {
		add_cmd(out, TABBY_BASS_VIBRATO, 0);
		add_cmd(out, TABBY_BASS_IT_VOLUME_SLIDE, p);
	} else if (c.type[1] == TABBY_CMD_IT_LETTER('L')) {
		add_cmd(out, TABBY_BASS_TONE_PORTA, 0);
		add_cmd(out, TABBY_BASS_IT_VOLUME_SLIDE, p);
	} else if (c.type[1] == TABBY_CMD_IT_LETTER('M') && p > 64) {
		/* dropped */
	} else if (c.type[1] >= TABBY_CMD_IT_A && c.type[1] <= TABBY_CMD_IT_Z) {
		add_cmd(out, it_letter[c.type[1] - TABBY_CMD_IT_A], p);
	}
}

void tabby_bass_free(struct tabby_bass_song *bs)
{
	uint32_t p;

	if (!bs->mem)
		return;
	for (p = 0; p < 240; p++)
		tabby_song_mem_free(bs->mem, bs->cells[p], sizeof(*bs->cells[p]) * (size_t)bs->rows[p] * 64);
	tabby_song_mem_free(bs->mem, bs->samples, sizeof(*bs->samples) * bs->sample_count);
	tabby_song_mem_free(bs->mem, bs->instruments, sizeof(*bs->instruments) * bs->instrument_count);
	memset(bs, 0, sizeof(*bs));
}

int tabby_bass_derive_it(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const tabby_song_instruments *iset = q->ins;
	uint32_t p, i, S, I;
	int c, last;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;

	/* song (11.1) */
	bs->flags = TABBY_BF_IT | TABBY_BF_NOT_XM;
	if (st->flags & TABBY_SONG_LINEAR)
		bs->flags |= TABBY_BF_LINEAR;
	if (st->flags & TABBY_SONG_INSTRUMENTS)
		bs->flags |= TABBY_BF_INSTRUMENTS;
	if (!(st->flags & TABBY_SONG_COMPAT_GXX))
		bs->flags |= TABBY_BF_GXX_SHARED;
	if (!(st->flags & TABBY_SONG_OLD_EFFECTS))
		bs->flags |= TABBY_BF_IT_NEW_FX;
	if (st->flags & TABBY_SONG_EXT_FILTER)
		bs->flags |= TABBY_BF_EXT_FILTER;
	if (q->profile.it_dmo)
		bs->flags |= TABBY_BF_PLUGINS | TABBY_BF_MODPLUG;
	bs->globalvol = st->raw_global_volume;
	bs->speed = st->raw_speed;
	bs->tempo = st->raw_tempo;
	bs->separation = st->pan_separation;
	bs->level = tabby_bass_level(st->mixing_volume);
	bs->restart = 0;
	for (c = 0; c < 64; c++) {
		const struct tabby_song_channel *ch = &q->channels[c];

		bs->chn_pan[c] = (ch->flags & TABBY_CHANNEL_SURROUND) ? -1 : imin((ch->raw_pan & 127) * 4, 255);
		bs->chn_vol[c] = imin(ch->raw_volume, 64);
		bs->dropped[c] = (ch->raw_pan & 128) != 0;
	}

	macro_summary(q, bs);

	/* channels, orders and rows (11.4) */
	bs->pattern_count = tabby_song_pattern_count_rule(q);
	for (p = 0; p < bs->pattern_count && p < q->pattern_slots; p++) {
		const struct tabby_song_pattern *pat = &q->patterns[p];
		size_t r;

		if (pat->rows <= 0 || !pat->cells)
			continue;
		for (r = 0; r < (size_t)pat->rows; r++)
			for (c = 0; c < (int)pat->width; c++) {
				const struct tabby_song_cell *cell = &pat->cells[r * pat->width + c];

				if (cell->instrument != 0 || cell->type[1] != TABBY_CMD_NONE)
					bs->used[c] = 1;
			}
	}
	last = -1;
	for (c = 0; c < 64; c++)
		if (bs->used[c]) {
			bs->nch++;
			last = c;
		}
	bs->channels = last < 0 ? 1 : last + 1;

	memcpy(bs->orders, q->orders, 256);
	last = -1;
	for (i = 0; i < 256; i++) {
		uint32_t e = q->orders[i];

		if (e < bs->pattern_count || (e < 200 && e < q->pattern_slots && q->patterns[e].rows >= 0))
			last = (int)i;
	}
	bs->order_count = last + 1;

	for (p = 0; p < bs->pattern_count && p < q->pattern_slots; p++) {
		const struct tabby_song_pattern *pat = &q->patterns[p];
		size_t r;

		if (pat->rows <= 0)
			continue;
		bs->rows[p] = (uint32_t)pat->rows;
		bs->cells[p] = (struct tabby_bass_cell *)tabby_song_mem_zalloc(mem,
			sizeof(struct tabby_bass_cell) * (size_t)pat->rows * 64);
		if (!bs->cells[p]) {
			bs->rows[p] = 0;
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		for (r = 0; r < (size_t)pat->rows; r++)
			for (c = 0; c < 64; c++) {
				struct tabby_song_cell cell;

				if (!bs->used[c])
					continue;
				tabby_song_cell_get(q, p, (uint32_t)r, (uint32_t)c, &cell);
				derive_cell(&cell, bs->dropped[c], &bs->cells[p][r * 64 + c]);
			}
	}

	/* samples (11.5) */
	S = tabby_song_sample_count_rule(bank);
	if (S) {
		bs->samples = (struct tabby_bass_sample *)tabby_song_mem_zalloc(mem, sizeof(*bs->samples) * S);
		if (!bs->samples) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->sample_count = S;
	}
	for (i = 0; i < S; i++) {
		const struct tabby_song_sample *s = &bank->samples[i];
		struct tabby_bass_sample *o = &bs->samples[i];

		o->tune = (st->flags & TABBY_SONG_LINEAR) ? tabby_bass_it_tune(s->c5speed, ruleset)
			: (s->c5speed > 0x7FFFFFFFu ? -(int32_t)(0xFFFFFFFFu - s->c5speed) - 1
			   : (int32_t)s->c5speed);
		o->relnote = 0;
		o->vol = imin(s->volume / 4, 64);
		o->pan = (s->flags & TABBY_SAMPLE_PAN) ? (int)(s->pan > 255 ? 255 : s->pan) : -1;
		o->gvol = imin(s->global_volume, 64);
		o->vibtype = s->vib_type;
		o->sweep = s->vib_rate;
		o->depth = s->vib_depth;
		o->rate = s->vib_speed;
		/* SPEC-song 14.2: length 0 or no data, AdLib, and under bass18 an IT
		 * sample of exactly 2 frames */
		o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB)
			|| (ruleset == TABBY_SONG_RULES_BASS18 && s->length == 2);
	}

	/* instruments (11.6) */
	I = tabby_song_instrument_count_rule(iset);
	if (I) {
		bs->instruments = (struct tabby_bass_instrument *)tabby_song_mem_zalloc(mem,
			sizeof(*bs->instruments) * I);
		if (!bs->instruments) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->instrument_count = I;
	}
	for (i = 0; i < I; i++) {
		const struct tabby_song_instrument *in = iset->ins[i];
		struct tabby_bass_instrument *o = &bs->instruments[i];
		int n, e;

		if (!in)
			continue;
		o->present = 1;
		for (n = 0; n < 120; n++) {
			o->note_map[n] = in->note_map[n];
			o->sample_map[n] = in->sample_map[n] <= S ? in->sample_map[n] : 0;
		}
		for (e = 0; e < 3; e++) {
			const struct tabby_song_envelope *ev = &in->env[e];
			struct tabby_bass_envelope *be = &o->env[e];
			int k;

			const uint32_t f = in->flags >> (4 * e);

			be->flags = ((f & TABBY_INS_ENV_ON) ? TABBY_BE_ON : 0)
				| ((f & TABBY_INS_ENV_SUSTAIN) ? TABBY_BE_SUSTAIN : 0)
				| ((f & TABBY_INS_ENV_LOOP) ? TABBY_BE_LOOP : 0)
				| ((f & TABBY_INS_ENV_CARRY) ? TABBY_BE_CARRY : 0);
			if (e == TABBY_ENV_PITCH && (in->flags & TABBY_INS_FILTER))
				be->flags |= TABBY_BE_FILTER;
			be->nodes = ev->nodes < 1 ? 1 : ev->nodes > 25 ? 25 : ev->nodes;
			be->loop_start = ev->loop_start;
			be->loop_end = ev->loop_end;
			be->sustain_start = ev->sustain_start;
			be->sustain_end = ev->sustain_end;
			for (k = 0; k < be->nodes; k++) {
				be->ticks[k] = (uint16_t)ev->ticks[k];
				be->values[k] = (int32_t)ev->values[k] * (e == TABBY_ENV_PITCH ? 32 : 1);
			}
		}
		o->fade = in->layout == TABBY_INS_LAYOUT_OLD ? in->fadeout / 2 : in->fadeout;
		o->gvol = imin(in->global_volume, 128);
		o->pan = (in->flags & TABBY_INS_SET_PAN) ? imin(in->pan, 255) : -1;
		o->nna = in->nna;
		o->dct = in->dct;
		o->dca = in->dca;
		o->pps = in->pps;
		o->ppc = in->ppc;
		o->vswing = imin(in->vol_swing, 100);
		o->pswing = in->pan_swing * 4;
		o->cutoff = in->cutoff;
		o->reso = in->resonance;
	}
	return TABBY_SONG_OK;
}
