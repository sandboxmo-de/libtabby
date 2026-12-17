/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the BASS-rules player derives when it starts (SPEC-song 14.2): from
 * an IT import by SPEC-load-it 11.1 and 11.3 to 11.6, from an XM import by
 * SPEC-load-xm 11, from an S3M import by SPEC-load-s3m 8, from a MOD import
 * by SPEC-load-mod 8. The player itself doesn't exist yet; the structural dump
 * prints this. */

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

static void macro_summary(const uint8_t *macros, struct tabby_bass_song *bs)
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
		slot_text(macros + 32 * (9 + i), t);
		if (strncmp(t, "F0F0", 4) == 0) {
			long n = tabby_bass_hex_number(t + 4);

			bs->sfx_kind[i] = n == 0 ? 0 : n == 1 ? 1 : -1;
		}
	}
	for (i = 0; i < 128; i++) {
		slot_text(macros + 32 * (25 + i), t);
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
	for (p = 0; p < TABBY_BASS_PATTERNS; p++)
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

	macro_summary(q->macros, bs);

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

/* ------------------------------------------------------------------------ */
/* XM (SPEC-load-xm 11) */

/* The BASS commands of XM effects 0..35 with parameter q; 0 adds nothing */
static void xm_effect_cmd(struct tabby_bass_cell *out, int e, int q)
{
	static const uint8_t cmd[36] = {
		0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C,   /* 0..9 */
		0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,                           /* A..F */
		0x16, 0x17, 0, 0, 0x18, 0x19, 0, 0, 0, 0x1A,                 /* G..P */
		0, 0x1C, 0, 0x13, 0, 0, 0, 0, 0, 0,                           /* Q..Z */
	};

	if (e < 0 || e > 35)
		return;
	if (e == 0 && q == 0)
		return;
	if (e == 33) {   /* X */
		if ((q >> 4) == 1)
			add_cmd(out, 0x1D, q & 15);
		else if ((q >> 4) == 2)
			add_cmd(out, 0x1E, q & 15);
		return;
	}
	if (cmd[e])
		add_cmd(out, cmd[e], q);
}

static void xm_cell(const struct tabby_song_cell *c, struct tabby_bass_cell *out)
{
	const int x = c->param[0];

	memset(out, 0, sizeof(*out));
	if (c->note >= 13 && c->note <= 108)
		out->note = (uint8_t)(c->note - 12);
	else if (c->note == TABBY_NOTE_OFF)
		out->note = TABBY_BASS_NOTE_OFF;
	out->instrument = (uint8_t)c->instrument;
	switch (c->type[0]) {
	case TABBY_CMD_XM_VOLUME: add_cmd(out, 0x0F, x); break;
	case TABBY_CMD_XM_VOLUME_SLIDE_DOWN: add_cmd(out, 0x14, x); break;
	case TABBY_CMD_XM_VOLUME_SLIDE_UP: add_cmd(out, 0x14, x * 16); break;
	case TABBY_CMD_XM_FINE_VOLUME_DOWN: add_cmd(out, 0x15, x); break;
	case TABBY_CMD_XM_FINE_VOLUME_UP: add_cmd(out, 0x15, x * 16); break;
	case TABBY_CMD_XM_VIBRATO_SPEED: add_cmd(out, 0x1F, x); break;
	case TABBY_CMD_XM_VIBRATO: add_cmd(out, 0x20, x); break;
	case TABBY_CMD_XM_PAN: add_cmd(out, 0x0B, x * 16); break;
	case TABBY_CMD_XM_PAN_SLIDE_LEFT: add_cmd(out, 0x1B, x); break;
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT: add_cmd(out, 0x1B, x * 16); break;
	case TABBY_CMD_XM_TONE_PORTAMENTO: add_cmd(out, 0x06, x * 16); break;
	default: break;
	}
	if (c->type[1] >= TABBY_CMD_XM_FX && c->type[1] <= TABBY_CMD_XM_FX + 255)
		xm_effect_cmd(out, (int)(c->type[1] - TABBY_CMD_XM_FX), c->param[1]);
}

/* ------------------------------------------------------------------------ */
/* S3M (SPEC-load-s3m 8) */

/* The IT-rules cell at (p, r, c), back in the stored cell's IT types */
static void s3m_itr_cell(const tabby_song_sequence *q, uint32_t p, uint32_t r, uint32_t c,
	unsigned gus, struct tabby_song_cell *out)
{
	struct tabby_song_cell stored;
	struct tabby_itr_cell t;

	tabby_song_cell_get(q, p, r, c, &stored);
	tabby_itr_s3m_cell(&stored, q->channels[c].setting, gus, &t);
	memset(out, 0, sizeof(*out));
	out->note = t.note;
	out->instrument = t.instrument;
	out->type[0] = t.vt;
	out->param[0] = t.vp;
	out->type[1] = t.ft >= TABBY_ITR_FX_A && t.ft <= TABBY_ITR_FX_Z
		? (uint16_t)(TABBY_CMD_IT_A + (t.ft - TABBY_ITR_FX_A)) : TABBY_CMD_NONE;
	out->param[1] = t.fp;
}

int tabby_bass_derive_s3m(const tabby_song_sequence *q, struct tabby_song_mem *mem,
	struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const unsigned gus = tabby_s3m_gus(q);
	const int rule1x = q->profile.s3m_rule == TABBY_SONG_S3MRULE_1X;
	const unsigned hflags = q->facts_len >= 2 ? (unsigned)(q->facts[0] | (q->facts[1] << 8)) : 0;
	uint32_t p, i, S, P;
	int c, last, first_used;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;

	/* song (8.1) */
	bs->flags = TABBY_BF_S3M | TABBY_BF_NOT_XM;
	if ((hflags & 0x40) || st->created[0] == 0x1300)
		bs->flags |= TABBY_BF_FAST_SLIDES;
	if (hflags & 0x10)
		bs->flags |= TABBY_BF_AMIGA;
	bs->globalvol = st->raw_global_volume;
	bs->speed = st->raw_speed;
	bs->tempo = st->raw_tempo;
	bs->level = 0;
	bs->separation = 128;
	bs->restart = 0;
	{
		uint8_t dflt[TABBY_SONG_MACROS * 32];

		tabby_song_default_macros(dflt);
		macro_summary(dflt, bs);
	}

	/* channel pans and volumes (8.2) */
	for (c = 0; c < 32; c++) {
		const struct tabby_song_channel *ch = &q->channels[c];

		if (ch->raw_pan & 0x20)
			bs->chn_pan[c] = (ch->raw_pan & 15) * 17;
		else if (!(st->raw_mixing_volume & 0x80))
			bs->chn_pan[c] = 128;
		else
			bs->chn_pan[c] = (ch->setting & 0x7F) < 8 ? 51 : 204;
		bs->chn_vol[c] = 64;
		bs->dropped[c] = ch->setting >= 16;
		bs->dropfx[c] = rule1x && ch->setting >= 16;
	}

	/* used channels (8.3) */
	P = tabby_song_pattern_count_rule(q);
	for (p = 0; p < P && p < q->pattern_slots; p++) {
		uint32_t r;

		if (q->patterns[p].rows < 0)
			continue;
		for (r = 0; r < (uint32_t)q->patterns[p].rows; r++)
			for (c = 0; c < 32; c++) {
				const int s = q->channels[c].setting;
				struct tabby_song_cell cell;

				s3m_itr_cell(q, p, r, (uint32_t)c, gus, &cell);
				if ((cell.note != TABBY_NOTE_NONE || cell.instrument != 0) && s < 16)
					bs->used[c] = 1;
				if (cell.type[1] != TABBY_CMD_NONE && (rule1x ? s < 16 : s != 255))
					bs->used[c] = 1;
			}
	}
	last = -1;
	first_used = -1;
	for (c = 0; c < 64; c++)
		if (bs->used[c]) {
			bs->nch++;
			last = c;
			if (first_used < 0)
				first_used = c;
		}
	bs->channels = last < 0 ? 1 : last + 1;

	/* orders and rows (8.4) */
	memcpy(bs->orders, q->orders, 256);
	last = -1;
	for (i = 0; i < 256; i++) {
		const uint32_t e = q->orders[i];

		if (e < P || (e < 200 && e < q->pattern_slots && q->patterns[e].rows >= 0))
			last = (int)i;
	}
	bs->order_count = last + 1;
	if (bs->order_count == 0) {
		bs->orders[0] = 0;
		bs->order_count = 1;
	}

	/* cells (8.5) */
	bs->pattern_count = P;
	for (p = 0; p < P && p < q->pattern_slots; p++) {
		uint32_t r;

		if (q->patterns[p].rows < 0)
			continue;
		bs->rows[p] = 64;
		bs->cells[p] = (struct tabby_bass_cell *)tabby_song_mem_zalloc(mem,
			sizeof(struct tabby_bass_cell) * 64 * 64);
		if (!bs->cells[p]) {
			bs->rows[p] = 0;
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		for (r = 0; r < 64; r++)
			for (c = 0; c < 32; c++) {
				struct tabby_bass_cell *out = &bs->cells[p][r * 64 + c];
				struct tabby_song_cell cell;
				int pan = -1;

				if (!bs->used[c])
					continue;
				s3m_itr_cell(q, p, r, (uint32_t)c, gus, &cell);
				if (bs->dropfx[c]) {
					cell.type[1] = TABBY_CMD_NONE;
					cell.param[1] = 0;
				}
				/* 1.x: set volumes from unused PCM channels land on the
				 * first used channel, the last one found winning */
				if (rule1x && c == first_used) {
					int k;

					for (k = 0; k < 32; k++) {
						struct tabby_song_cell other;

						if (q->channels[k].setting >= 16 || (bs->used[k] && k != first_used))
							continue;
						s3m_itr_cell(q, p, r, (uint32_t)k, gus, &other);
						if (other.type[0] == TABBY_CMD_IT_VOLUME) {
							cell.type[0] = other.type[0];
							cell.param[0] = other.param[0];
						}
					}
				}
				/* BASS reads S3M pans on 0..128 */
				if (cell.type[1] == TABBY_CMD_IT_LETTER('X')) {
					pan = imin(2 * cell.param[1], 255);
					cell.type[1] = TABBY_CMD_NONE;
				}
				derive_cell(&cell, bs->dropped[c], out);
				if (pan >= 0)
					add_cmd(out, TABBY_BASS_SET_PAN, pan);
			}
	}

	/* samples (8.6) */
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

		o->tune = s->c5speed > 0x7FFFFFFFu ? -(int32_t)(0xFFFFFFFFu - s->c5speed) - 1
			: (int32_t)s->c5speed;
		o->relnote = 0;
		o->vol = imin(s->raw_volume, 64);
		o->pan = -1;
		o->gvol = 64;
		o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
	}
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* MO3 (SPEC-load-mo3 10), from the header and the raw records */

static uint32_t mo3_le16(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t mo3_le32(const uint8_t *p)
{
	return mo3_le16(p) | (mo3_le16(p + 2) << 16);
}

static int clamp_max(int v, int hi)
{
	return v > hi ? hi : v;
}

static void bass_envelope(const uint8_t *e, struct tabby_bass_envelope *out)
{
	int i;

	out->flags = e[0];
	out->nodes = e[1] < 25 ? e[1] : 25;
	out->sustain_start = e[2];
	out->sustain_end = e[3];
	out->loop_start = e[4];
	out->loop_end = e[5];
	for (i = 0; i < 25; i++) {
		out->ticks[i] = (uint16_t)mo3_le16(e + 6 + 4 * i);
		out->values[i] = (int16_t)mo3_le16(e + 8 + 4 * i);
	}
}

/* BASS's cell for one track entry (10.3) */
static void bass_cell(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	struct tabby_bass_cell *out)
{
	const uint8_t *c;
	unsigned declared, whole, i;

	if (!tabby_mo3_entry(q, p, row, ch, &c, &declared, &whole))
		return;
	for (i = 0; i < whole; i++) {
		const unsigned k = c[2 * i], v = c[2 * i + 1];

		if (k == 0x01) {
			if (v < 120)
				out->note = (uint8_t)(v + 1);
			else if (v == 254)
				out->note = TABBY_BASS_NOTE_CUT;
			else if (v == 255 || v == 253)
				out->note = TABBY_BASS_NOTE_OFF;
		} else if (k == 0x02) {
			out->instrument = (uint8_t)((v + 1) & 255);
		} else if (k != 0 && out->count < 4) {
			out->cmd[out->count] = (uint16_t)k;
			out->param[out->count] = (uint8_t)v;
			out->count++;
		}
	}
}

int tabby_bass_derive_mo3(const tabby_song_sequence *q, struct tabby_song_mem *mem,
	struct tabby_bass_song *bs)
{
	const uint8_t *h = q->facts;
	const tabby_song_bank *bank = q->bank;
	const tabby_song_instruments *ins = q->ins;
	uint32_t flags, channels, orders, patterns, nins, nsmp, i, p;
	int c, last;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;
	if (q->facts_len < 422)
		return TABBY_SONG_ERR_UNSUPPORTED;
	flags = mo3_le32(h + 15);
	channels = h[0];
	orders = mo3_le16(h + 1);
	patterns = mo3_le16(h + 5);
	nins = mo3_le16(h + 9);
	nsmp = mo3_le16(h + 11);

	/* song (10.1) */
	bs->flags = flags;
	bs->level = (int8_t)h[21];
	bs->nch = (int)channels;
	bs->channels = (int)(channels < 64 ? channels : 64);
	bs->speed = h[13];
	bs->tempo = h[14];
	bs->globalvol = h[19];
	bs->separation = h[20];
	bs->restart = (int)mo3_le16(h + 3);
	for (c = 0; c < 64; c++) {
		bs->chn_vol[c] = (flags & 0x100) ? clamp_max(h[22 + c], 64) : 64;
		bs->chn_pan[c] = ((flags & 0x100) && h[86 + c] == 127) ? -1 : h[86 + c];
	}
	for (c = 0; c < 16; c++)
		bs->sfx_kind[c] = h[150 + c] ? h[150 + c] - 1 : -1;
	for (c = 0; c < 128; c++) {
		bs->zxx_kind[c] = h[166 + 2 * c + 1] ? h[166 + 2 * c + 1] - 1 : -1;
		bs->zxx_value[c] = bs->zxx_kind[c] < 0 ? 0 : h[166 + 2 * c];
	}

	/* orders and rows (10.2) */
	last = -1;
	for (i = 0; i < 256; i++) {
		bs->orders[i] = i < orders ? q->orders[i] : 0;
		if (i < orders && bs->orders[i] < patterns)
			last = (int)i;
	}
	bs->order_count = last + 1;
	bs->pattern_count = patterns;

	/* cells (10.3); the derivation holds the first TABBY_BASS_PATTERNS */
	for (p = 0; p < patterns && p < TABBY_BASS_PATTERNS && p < q->pattern_slots; p++) {
		const int32_t rows = q->patterns[p].rows;
		uint32_t r;

		if (rows <= 0)
			continue;
		bs->cells[p] = (struct tabby_bass_cell *)tabby_song_mem_zalloc(mem,
			sizeof(struct tabby_bass_cell) * (size_t)rows * 64);
		if (!bs->cells[p]) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->rows[p] = (uint32_t)rows;
		for (r = 0; r < (uint32_t)rows; r++)
			for (c = 0; c < bs->channels; c++)
				bass_cell(q, p, r, (uint32_t)c, &bs->cells[p][(size_t)r * 64 + c]);
	}

	/* samples (10.5) */
	if (nsmp) {
		bs->samples = (struct tabby_bass_sample *)tabby_song_mem_zalloc(mem, sizeof(*bs->samples) * nsmp);
		if (!bs->samples) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->sample_count = nsmp;
	}
	for (i = 0; i < nsmp && i < tabby_song_bank_count(bank); i++) {
		const struct tabby_song_sample *s = &bank->samples[i];
		const uint8_t *r = s->mo3_record;
		struct tabby_bass_sample *o = &bs->samples[i];
		const uint32_t pan = mo3_le16(r + 6);
		uint32_t word = mo3_le32(r);

		if (!(flags & (0x80 | 0x8)))
			word &= 0xF8u;
		o->tune = (int32_t)word;
		o->relnote = (int8_t)r[4];
		o->vol = clamp_max(r[5], 64);
		o->pan = pan <= 256 ? clamp_max((int)pan, 255) : -1;
		o->gvol = clamp_max(r[26], 64);
		o->vibtype = r[22];
		o->sweep = r[23];
		o->depth = r[24];
		o->rate = r[25];
		o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
	}

	/* instruments (10.4) */
	if (nins) {
		bs->instruments = (struct tabby_bass_instrument *)tabby_song_mem_zalloc(mem,
			sizeof(*bs->instruments) * nins);
		if (!bs->instruments) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->instrument_count = nins;
	}
	for (i = 0; i < nins; i++) {
		const uint8_t *r = tabby_song_instruments_mo3_record(ins, i + 1);
		struct tabby_bass_instrument *o = &bs->instruments[i];
		const uint8_t *v;
		uint32_t pan;
		int k;

		if (!r)
			continue;
		v = r + 4 + 480 + 318;
		o->present = 1;
		for (k = 0; k < 120; k++) {
			const uint32_t note = mo3_le16(r + 4 + 4 * k);
			const uint32_t smp = (mo3_le16(r + 4 + 4 * k + 2) + 1) & 0xFFFF;

			o->note_map[k] = (uint8_t)(note < 120 ? note : (uint32_t)k);
			o->sample_map[k] = (uint16_t)(smp <= nsmp ? smp : 0);
		}
		for (k = 0; k < 3; k++)
			bass_envelope(r + 4 + 480 + 106 * k, &o->env[k]);
		o->fade = mo3_le16(v + 4);
		o->gvol = clamp_max(v[10], 128);
		pan = mo3_le16(v + 11);
		o->pan = pan <= 256 ? clamp_max((int)pan, 255) : -1;
		o->nna = v[13] & 3;
		o->pps = (int8_t)v[14];
		o->ppc = v[15];
		o->dct = v[16] & 3;
		o->dca = v[17] % 3;
		o->vswing = clamp_max((int)mo3_le16(v + 18), 100);
		o->pswing = (int)mo3_le16(v + 20);
		o->cutoff = v[22];
		o->reso = v[23];
		o->vibtype = v[0];
		o->sweep = v[1];
		o->depth = v[2];
		o->rate = v[3];
	}
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* MOD (SPEC-load-mod 8) */

/* BASS's note for a MOD period: 0 for none */
static int mod_bass_note(uint32_t period)
{
	if (period == 0)
		return 0;
	return (int)trunc(12.0 * log2(6848.0 / (double)period) + 0.5) + 1;
}

int tabby_bass_derive_mod(const tabby_song_sequence *q, struct tabby_song_mem *mem,
	struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const uint32_t length = st->raw_song_length, width = st->channel_count;
	uint32_t p, i;
	int c;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;

	/* song (8.2) */
	bs->flags = TABBY_BF_MOD | TABBY_BF_NOT_XM;
	bs->speed = 6;
	bs->tempo = 125;
	bs->globalvol = 64;
	bs->level = 0;
	bs->separation = 128;
	bs->nch = st->channel_count;
	bs->channels = st->channel_count;
	bs->order_count = (int)length;
	for (i = 0; i < length && i < 256; i++)
		bs->orders[i] = q->orders[i];
	bs->restart = st->restart < 127 && st->restart < length ? st->restart : 0;
	for (c = 0; c < 64; c++) {
		bs->chn_pan[c] = ((c & 3) == 0 || (c & 3) == 3) ? 64 : 192;
		bs->chn_vol[c] = 64;
	}
	{
		uint8_t dflt[TABBY_SONG_MACROS * 32];

		tabby_song_default_macros(dflt);
		macro_summary(dflt, bs);
	}

	/* cells (8.3), for every present pattern */
	bs->pattern_count = st->raw_pattern_count;
	for (p = 0; p < q->pattern_slots && p < TABBY_BASS_PATTERNS; p++) {
		const struct tabby_song_pattern *pat = &q->patterns[p];
		uint32_t r;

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
		for (r = 0; r < (uint32_t)pat->rows; r++)
			for (c = 0; c < (int)width; c++) {
				struct tabby_bass_cell *out = &bs->cells[p][r * 64 + (uint32_t)c];
				struct tabby_song_cell cell;

				tabby_song_cell_get(q, p, r, (uint32_t)c, &cell);
				out->note = (uint8_t)mod_bass_note(cell.note);
				out->instrument = (uint8_t)cell.instrument;
				if (cell.type[1] >= TABBY_CMD_MOD_FX && cell.type[1] <= TABBY_CMD_MOD_FX + 15)
					xm_effect_cmd(out, (int)(cell.type[1] - TABBY_CMD_MOD_FX), cell.param[1]);
			}
	}

	/* samples (8.4): always 31 */
	bs->samples = (struct tabby_bass_sample *)tabby_song_mem_zalloc(mem, sizeof(*bs->samples) * 31);
	if (!bs->samples) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	bs->sample_count = 31;
	for (i = 0; i < 31; i++) {
		const struct tabby_song_sample *s = i < bank->count ? &bank->samples[i] : NULL;
		struct tabby_bass_sample *o = &bs->samples[i];
		int f = 0, vol = 0;

		if (q->facts_len >= 66) {
			f = q->facts[4 + 2 * i];
			vol = q->facts[5 + 2 * i];
		} else if (s) {
			f = s->mod_finetune;
			vol = s->raw_volume;
		}
		o->tune = ((f & 15) ^ 8) * 16;
		o->relnote = 0;
		o->vol = vol;
		o->pan = -1;
		o->gvol = 64;
		o->silent = !s || s->length == 0 || s->data == NULL;
	}
	return TABBY_SONG_OK;
}

int tabby_bass_available(const tabby_song_sequence *q)
{
	const struct tabby_song_settings *st = &q->settings;

	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_IT:
	case TABBY_SONG_FORMAT_S3M:
		/* SPEC-load-s3m 8.1 */
		return q->file_length >= 96;
	case TABBY_SONG_FORMAT_MOD:
		/* the same header tests as BASS's walk, under every rule set */
		return q->facts_len >= 4 && tabby_mod_bass_walk_ok(q->file_length, q->facts, q->mod_byte950);
	case TABBY_SONG_FORMAT_XM:
		/* an `it` import has no walk result; the header facts the walk
		 * fails on still decide */
		if (q->profile.xm_walk == TABBY_SONG_WALK_BASS_FAILED)
			return 0;
		return st->channel_count >= 1 && st->raw_pattern_count <= 256
			&& st->raw_instrument_count <= 255;
	case TABBY_SONG_FORMAT_MO3:
		return 1;
	}
	return 0;
}

int tabby_bass_derive_xm(const tabby_song_sequence *q, struct tabby_song_mem *mem,
	struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const tabby_song_instruments *iset = q->ins;
	const uint32_t P = st->raw_pattern_count;
	uint32_t L0 = st->raw_song_length, p, i, S, I;
	int c;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;

	/* song (11.1) */
	if (st->flags & TABBY_SONG_LINEAR)
		bs->flags |= TABBY_BF_LINEAR;
	if (memcmp(st->created_bytes, "FastTracker v 2.00  ", 20) == 0 || st->channel_count > 32)
		bs->flags |= TABBY_BF_MODPLUG;
	bs->speed = st->raw_speed;
	bs->tempo = st->raw_tempo;
	bs->globalvol = 64;
	bs->level = 0;
	bs->separation = 128;
	bs->nch = st->channel_count;
	bs->channels = st->channel_count;
	for (c = 0; c < 64; c++) {
		bs->chn_pan[c] = 128;
		bs->chn_vol[c] = 64;
	}
	/* the fork doesn't read the MIDI chunk for BASS (15, C4) */
	{
		uint8_t dflt[TABBY_SONG_MACROS * 32];

		tabby_song_default_macros(dflt);
		macro_summary(dflt, bs);
	}

	if (L0 == 0 && P != 0)
		L0 = 1;
	bs->order_count = (int)(L0 > 256 ? 256 : L0);
	for (i = 0; i < (uint32_t)bs->order_count; i++)
		bs->orders[i] = (uint8_t)(q->orders[i] < P ? q->orders[i] : P);
	bs->restart = st->restart < L0 ? st->restart : 0;

	/* cells (11.2): patterns 0..P - 1 and the extra empty pattern P */
	bs->pattern_count = P + 1;
	for (p = 0; p <= P && p < TABBY_BASS_PATTERNS; p++) {
		int32_t rows = p < P ? tabby_song_pattern_rows(q, p) : 64;
		size_t r;

		if (rows <= 0)
			rows = 64;
		bs->rows[p] = (uint32_t)rows;
		bs->cells[p] = (struct tabby_bass_cell *)tabby_song_mem_zalloc(mem,
			sizeof(struct tabby_bass_cell) * (size_t)rows * 64);
		if (!bs->cells[p]) {
			bs->rows[p] = 0;
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		if (p == P)
			continue;
		for (r = 0; r < (size_t)rows; r++)
			for (c = 0; c < st->channel_count; c++) {
				struct tabby_song_cell cell;

				tabby_song_cell_get(q, p, (uint32_t)r, (uint32_t)c, &cell);
				xm_cell(&cell, &bs->cells[p][r * 64 + c]);
			}
	}

	/* samples (11.4) */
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

		o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
		if (!s->xm_reached)
			continue;
		o->vol = imin(s->raw_volume, 64);
		o->tune = (int32_t)(uint8_t)(((uint8_t)s->finetune & 0xF8) ^ 0x80);
		o->pan = s->raw_pan;
		o->relnote = s->relative_note;
		o->gvol = 64;
	}

	/* instruments (11.3) */
	I = st->raw_instrument_count;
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
		const struct tabby_song_instrument *in = i < iset->count ? iset->ins[i] : NULL;
		struct tabby_bass_instrument *o = &bs->instruments[i];
		int n, e;

		/* never reached: the all-zero record (SPEC-song 14.2) */
		if (!in || in->xm_reach == TABBY_SONG_XM_UNREACHED)
			continue;
		o->present = 1;
		for (n = 0; n < 120; n++)
			o->note_map[n] = (uint8_t)n;
		o->gvol = 128;
		o->pan = -1;
		/* reached without its header: everything else stays 0 */
		if (in->xm_reach != TABBY_SONG_XM_HEADER)
			continue;
		for (n = 0; n < 96; n++)
			o->sample_map[n] = in->xm_keymap[n] < in->sample_count
				? (uint16_t)(in->first_sample + in->xm_keymap[n]) : 0;
		for (e = 0; e < 2; e++) {
			struct tabby_bass_envelope *be = &o->env[e];
			struct tabby_song_xm_envelope zero, *raw = &zero;
			int k;

			memset(&zero, 0, sizeof(zero));
			if (in->xm_env)
				raw = (struct tabby_song_xm_envelope *)&in->xm_env->env[e];
			be->flags = ((raw->type & 1) ? TABBY_BE_ON : 0) | ((raw->type & 2) ? TABBY_BE_SUSTAIN : 0)
				| ((raw->type & 4) ? TABBY_BE_LOOP : 0);
			be->nodes = raw->count < 2 ? 1 : imin(raw->count, 12);
			be->sustain_start = be->sustain_end = raw->sustain;
			be->loop_start = raw->loop_start;
			be->loop_end = raw->loop_end;
			for (k = 0; k < 12; k++) {
				be->ticks[k] = raw->ticks[k];
				be->values[k] = (int16_t)raw->values[k];
			}
		}
		o->vibtype = in->vib_type;
		o->sweep = in->vib_sweep;
		o->depth = in->vib_depth;
		o->rate = in->vib_rate;
		o->fade = in->xm_fadeout;
		o->mute = in->mute == 1;
	}
	return TABBY_SONG_OK;
}

int tabby_bass_derive(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	struct tabby_bass_song *out)
{
	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_IT:
		return tabby_bass_derive_it(q, ruleset, mem, out);
	case TABBY_SONG_FORMAT_XM:
		return tabby_bass_derive_xm(q, mem, out);
	case TABBY_SONG_FORMAT_S3M:
		return tabby_bass_derive_s3m(q, mem, out);
	case TABBY_SONG_FORMAT_MOD:
		return tabby_bass_derive_mod(q, mem, out);
	case TABBY_SONG_FORMAT_MO3:
		return tabby_bass_derive_mo3(q, mem, out);
	}
	memset(out, 0, sizeof(*out));
	return TABBY_SONG_ERR_UNSUPPORTED;
}
