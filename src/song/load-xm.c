/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The XM importer (SPEC-load-xm). Field names in comments are the XM
 * format's. Most structures are read under a reader limit, and damaged files
 * load the way the baselines expect, so the order of reads matters: later
 * steps read from wherever earlier ones left the reader.
 *
 * Under a BASS rule set a second walk, the one the BASS song code uses,
 * supplies the orders, patterns and raw header facts (9). Schism's walk
 * still runs for the sample data, and both walks are fingerprinted so the
 * profile can say whether they agreed. */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

struct xm_header {
	uint8_t id[17], name[20], b37, tracker[20];
	uint32_t version, size, songlen, restart, channels, patterns, instruments, flags, tempo, bpm;
};

/* Fingerprints of what each walk read, for the agreement test (SPEC-song
 * 6.2): 0 for nothing read */
struct xm_prints {
	uint64_t pat[256];
	uint64_t ins[256];
	uint64_t smp[256];
};

/* The raw facts of one instrument both walks read, laid out for hashing */
struct ins_facts {
	uint8_t keymap[96];
	struct tabby_song_xm_envelopes env;
	uint8_t vib[4];
	uint16_t fadeout;
	int16_t mute;
	uint16_t first, count;
};

struct xm {
	struct tabby_import *imp;
	struct xm_header h;
	int store_patterns;          /* Schism's walk keeps its patterns */
	uint32_t next_sample;        /* the next instrument's first sample number */
	uint32_t last_sample;        /* the highest sample number given out */
	uint8_t adpcm[256];          /* sample n's data is ModPlug ADPCM */
	uint32_t stored_size[256];   /* sample n's data bytes as the header gives them */
	struct xm_prints schism;
};

/* ------------------------------------------------------------------------ */

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
	const uint8_t *b = (const uint8_t *)p;
	size_t i;

	for (i = 0; i < n; i++) {
		h ^= b[i];
		h *= 0x100000001B3ull;
	}
	return h;
}

#define FNV_START 0xCBF29CE484222325ull

static uint64_t facts_print(const struct ins_facts *f)
{
	return fnv(FNV_START, f, sizeof(*f));
}

static uint64_t sample_print(uint8_t vol, int8_t fine, uint8_t pan, int8_t rel)
{
	uint8_t b[4];

	b[0] = vol;
	b[1] = (uint8_t)fine;
	b[2] = pan;
	b[3] = (uint8_t)rel;
	return fnv(FNV_START, b, 4);
}

/* Adds one row of cells to a pattern's fingerprint */
static uint64_t row_print(uint64_t h, uint32_t r, const struct tabby_song_cell *row, uint32_t width)
{
	uint32_t c;

	for (c = 0; c < width; c++) {
		const struct tabby_song_cell *x = &row[c];
		uint8_t b[16];

		if (tabby_song_cell_empty(x))
			continue;
		b[0] = (uint8_t)r; b[1] = (uint8_t)(r >> 8); b[2] = (uint8_t)(r >> 16); b[3] = (uint8_t)c;
		b[4] = (uint8_t)x->note; b[5] = (uint8_t)(x->note >> 8);
		b[6] = (uint8_t)x->instrument; b[7] = (uint8_t)(x->instrument >> 8);
		b[8] = (uint8_t)x->type[0]; b[9] = (uint8_t)(x->type[0] >> 8); b[10] = x->param[0];
		b[11] = (uint8_t)x->type[1]; b[12] = (uint8_t)(x->type[1] >> 8); b[13] = x->param[1];
		b[14] = b[15] = 0;
		h = fnv(h, b, 16);
	}
	return h;
}

static uint64_t rows_print(uint32_t rows)
{
	uint8_t b[4];

	b[0] = (uint8_t)rows; b[1] = (uint8_t)(rows >> 8); b[2] = (uint8_t)(rows >> 16); b[3] = 0x5A;
	return fnv(FNV_START, b, 4);
}

/* A byte read as a value, stored in 8 bits: the end marker becomes 255 */
static uint8_t byte8(struct tabby_rd *rd)
{
	return (uint8_t)(tabby_rd_byte(rd) & 0xFF);
}

/* The five bytes of a cell as the model stores them (4.2) */
static void make_cell(struct tabby_song_cell *c, int n, int i, int v, int e, int q)
{
	memset(c, 0, sizeof(*c));
	if (n >= 1 && n <= 96)
		c->note = (uint16_t)(n + 12);
	else if (n == 97)
		c->note = TABBY_NOTE_OFF;
	c->instrument = (uint16_t)i;
	if (v >= 0x10 && v <= 0x50) {
		c->type[0] = TABBY_CMD_XM_VOLUME;
		c->param[0] = (uint8_t)(v - 0x10);
	} else if (v >= 0x60) {
		static const uint16_t t[10] = {
			TABBY_CMD_XM_VOLUME_SLIDE_DOWN, TABBY_CMD_XM_VOLUME_SLIDE_UP,
			TABBY_CMD_XM_FINE_VOLUME_DOWN, TABBY_CMD_XM_FINE_VOLUME_UP,
			TABBY_CMD_XM_VIBRATO_SPEED, TABBY_CMD_XM_VIBRATO, TABBY_CMD_XM_PAN,
			TABBY_CMD_XM_PAN_SLIDE_LEFT, TABBY_CMD_XM_PAN_SLIDE_RIGHT,
			TABBY_CMD_XM_TONE_PORTAMENTO,
		};

		c->type[0] = t[(v >> 4) - 6];
		c->param[0] = (uint8_t)(v & 15);
	}
	if (e != 0 || q != 0) {
		c->type[1] = (uint16_t)(TABBY_CMD_XM_FX + e);
		c->param[1] = (uint8_t)q;
	}
}

/* ------------------------------------------------------------------------ */
/* The header (1, 2) */

uint32_t tabby_xm_c5speed(int steps)
{
	return (uint32_t)trunc(8363.0 * sb_f64_exp2((double)steps / 1536.0));
}

static int read_header(struct tabby_rd *rd, struct xm_header *h)
{
	uint32_t *words[10];
	uint8_t b[4];
	int i;

	if (tabby_rd_read(rd, h->id, 17) != 17 || tabby_rd_read(rd, h->name, 20) != 20
	    || tabby_rd_read(rd, &h->b37, 1) != 1 || tabby_rd_read(rd, h->tracker, 20) != 20)
		return -1;
	words[0] = &h->version; words[1] = &h->size; words[2] = &h->songlen; words[3] = &h->restart;
	words[4] = &h->channels; words[5] = &h->patterns; words[6] = &h->instruments;
	words[7] = &h->flags; words[8] = &h->tempo; words[9] = &h->bpm;
	for (i = 0; i < 10; i++) {
		const size_t n = i == 1 ? 4 : 2;

		if (tabby_rd_read(rd, b, n) != n)
			return -1;
		*words[i] = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
		if (n == 4)
			*words[i] |= ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
	}
	if (memcmp(h->id, "Extended Module: ", 17) != 0 || h->b37 != 0x1A || h->channels > 64)
		return -1;
	return 0;
}

static void header_to_model(struct xm *x)
{
	tabby_song_sequence *q = x->imp->q;
	struct tabby_song_settings *st = &q->settings;
	const struct xm_header *h = &x->h;
	size_t n;
	int i;

	for (n = 0; n < 20 && h->name[n]; n++)
		;
	tabby_song_to_utf8(h->name, n, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	st->created[0] = h->version;
	st->created_count = 1;
	memcpy(st->created_bytes, h->tracker, 20);
	st->created_bytes_count = 20;
	st->flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX | TABBY_SONG_INSTRUMENTS;
	if (h->flags & 1)
		st->flags |= TABBY_SONG_LINEAR;
	st->raw_speed = (uint16_t)h->tempo;
	st->raw_tempo = (uint16_t)h->bpm;
	tabby_song_header_values(st, TABBY_SONG_FORMAT_XM, 0);
	st->global_volume = 128;
	st->mixing_volume = 48;
	st->raw_global_volume = 128;
	st->raw_mixing_volume = 48;
	st->channel_count = (uint8_t)h->channels;
	for (i = 0; i < 64; i++) {
		q->channels[i].pan = 128;
		q->channels[i].flags = (uint32_t)i < h->channels ? 0 : TABBY_CHANNEL_MUTED;
	}
	st->restart = (uint16_t)h->restart;
	st->raw_song_length = (uint16_t)h->songlen;
	st->raw_pattern_count = (uint16_t)h->patterns;
	st->raw_instrument_count = (uint16_t)h->instruments;
}

/* ------------------------------------------------------------------------ */
/* Patterns, Schism's walk (4) */

/* Unpacks up to rows rows while the end flag stays clear (4.1). cells may
 * be NULL (a fingerprint only). Returns the fingerprint. */
static uint64_t unpack(struct tabby_rd *rd, uint32_t rows, uint32_t channels,
	struct tabby_song_cell *cells)
{
	struct tabby_song_cell row[64];
	uint64_t h = rows_print(rows);
	uint32_t r, c;
	int stop = 0;

	for (r = 0; r < rows && !stop; r++) {
		memset(row, 0, sizeof(row));
		for (c = 0; c < channels; c++) {
			int b, n = 0, i = 0, v = 0, e = 0, q = 0;

			if (rd->end) {
				stop = 1;
				break;
			}
			b = tabby_rd_byte(rd);
			if (b & 0x80) {
				if (b & 1) n = byte8(rd);
				if (b & 2) i = byte8(rd);
				if (b & 4) v = byte8(rd);
				if (b & 8) e = byte8(rd);
				if (b & 16) q = byte8(rd);
			} else {
				n = b;
				i = byte8(rd);
				v = byte8(rd);
				e = byte8(rd);
				q = byte8(rd);
			}
			make_cell(&row[c], n, i, v, e, q);
		}
		if (cells)
			memcpy(cells + (size_t)r * channels, row, sizeof(*row) * channels);
		h = row_print(h, r, row, channels);
	}
	return h;
}

static int schism_patterns(struct xm *x)
{
	struct tabby_import *imp = x->imp;
	struct tabby_rd *rd = &imp->rd;
	uint32_t p;

	for (p = 0; p < x->h.patterns; p++) {
		uint32_t hl = tabby_rd_u32le(rd), rows, n;
		struct tabby_song_cell *cells = NULL;
		uint64_t start, print;
		uint8_t pack;

		tabby_rd_read(rd, &pack, 1);
		if (x->h.version == 0x0102) {
			/* past the end the byte is -1, so 0 rows */
			rows = (uint32_t)(tabby_rd_byte(rd) + 1);
			hl += 1;
		} else {
			rows = tabby_rd_u16le(rd);
		}
		n = tabby_rd_u16le(rd);
		tabby_rd_seek_rel(rd, (int64_t)(uint32_t)(hl - 9));
		if (rows == 0)
			continue;
		if (p >= 256) {
			x->imp->q->warnings[TABBY_WARN_LIMIT_IGNORED]++;
			tabby_rd_seek_rel(rd, n);
			continue;
		}
		if (x->store_patterns) {
			cells = tabby_import_pattern(imp, p, rows, x->h.channels);
			if (imp->nomem)
				return -1;
		}
		if (n == 0) {
			x->schism.pat[p] = rows_print(rows);
			continue;
		}
		start = rd->pos;
		tabby_rd_set_limit(rd, n);
		print = unpack(rd, rows, x->h.channels, cells);
		tabby_rd_clear_limit(rd);
		x->schism.pat[p] = print;
		/* 240..255: Schism skips the data; the model keeps it and leaves the
		 * reader where the skip would have */
		if (p >= 240)
			tabby_rd_seek(rd, (int64_t)(start + n <= rd->len ? start + n : start));
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Instruments and samples, Schism's walk (5, 6) */

static size_t until_nul(const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n && p[i]; i++)
		;
	return i;
}

/* A byte read as a value, 0 past the end */
static int byte0(struct tabby_rd *rd)
{
	int b = tabby_rd_byte(rd);

	return b < 0 ? 0 : b;
}

void tabby_xm_autovib(const uint8_t raw[4], int vib[4])
{
	static const int types8[8] = {
		TABBY_VIB_SINE, TABBY_VIB_SQUARE, TABBY_VIB_RAMP_DOWN, TABBY_VIB_RAMP_DOWN,
		TABBY_VIB_RANDOM, TABBY_VIB_SINE, TABBY_VIB_SINE, TABBY_VIB_SINE,
	};
	const int depth = raw[2] > 32 ? 32 : raw[2];
	const int rate = raw[3] > 64 ? 64 : raw[3];
	int64_t sweep = raw[1];

	if (rate || depth) {
		if (sweep == 0) {
			sweep = 255;
		} else {
			sweep = ((int64_t)depth * 256 + sweep / 2) / sweep;
			if (sweep > 255)
				sweep = 255;
			if (sweep < 0)
				sweep = 0;
		}
	}
	vib[0] = types8[raw[0] & 7];
	vib[1] = (int)sweep;
	vib[2] = depth;
	vib[3] = rate;
}

static uint8_t clamp_node(int v, int nodes)
{
	return (uint8_t)(v < 0 ? 0 : v > nodes ? nodes : v);
}

/* The loop fix of 5.3, on the envelope's loop end */
static void loop_fix(struct tabby_song_envelope *env, int sustain_on)
{
	const int e = env->loop_end;
	int32_t step;
	int i;
	float a, b, c, v;

	if (e <= 0)
		return;
	if (env->ticks[e - 1] == env->ticks[e] - 1) {
		env->loop_end = (uint8_t)(e - 1);
		return;
	}
	/* nodes e..count move up, the one at index count included (with 12
	 * nodes that's the default 13th) */
	for (i = env->nodes; i >= e; i--) {
		if (i + 1 < TABBY_ENV_NODES) {
			env->ticks[i + 1] = env->ticks[i];
			env->values[i + 1] = env->values[i];
		}
	}
	env->nodes++;
	env->ticks[e] = env->ticks[e + 1] - 1;
	a = (float)env->values[e + 1] - (float)env->values[e - 1];
	b = (float)env->ticks[e] - (float)env->ticks[e - 1];
	c = (float)env->ticks[e + 1] - (float)env->ticks[e - 1];
	v = a * b;
	v = v / c;
	v = v >= 0 ? v + 0.5f : v - 0.5f;
	/* Two nodes at one tick divide by 0. Infinity gives the nearest int then, and NaN 0. */
	step = v >= 2147483648.0f ? INT32_MAX : v <= -2147483648.0f ? INT32_MIN : v == v ? (int32_t)v : 0;
	env->values[e] = (uint8_t)(((uint32_t)step + env->values[e - 1]) & 0xFF);
	if (sustain_on && env->sustain_start >= e) {
		env->sustain_start++;
		env->sustain_end++;
	}
}

void tabby_xm_fix_envelopes(struct tabby_song_instrument *ins)
{
	struct tabby_song_envelope *ve = &ins->env[TABBY_ENV_VOLUME], *pe = &ins->env[TABBY_ENV_PAN];
	const unsigned P = 4 * TABBY_ENV_PAN;

	if (ins->flags & TABBY_INS_ENV_ON) {
		if (!(ins->flags & TABBY_INS_ENV_LOOP) || ve->loop_start == ve->loop_end)
			ve->loop_start = ve->loop_end = (uint8_t)(ve->nodes - 1);
		else
			loop_fix(ve, (ins->flags & TABBY_INS_ENV_SUSTAIN) != 0);
		if (!(ins->flags & TABBY_INS_ENV_SUSTAIN))
			ve->sustain_start = ve->sustain_end = (uint8_t)(ve->nodes - 1);
		ins->flags |= TABBY_INS_ENV_LOOP | TABBY_INS_ENV_SUSTAIN;
		if (ve->sustain_start > ve->loop_start)
			ins->flags &= ~TABBY_INS_ENV_SUSTAIN;
	} else {
		ve->nodes = 2;
		ve->ticks[0] = 0;
		ve->values[0] = 64;
		ve->ticks[1] = 1;
		ve->values[1] = 0;
		ve->sustain_start = ve->sustain_end = 0;
		ins->flags |= TABBY_INS_ENV_ON | TABBY_INS_ENV_SUSTAIN;
	}
	if ((ins->flags & (TABBY_INS_ENV_ON << P)) && (ins->flags & (TABBY_INS_ENV_LOOP << P))) {
		if (pe->loop_start == pe->loop_end)
			ins->flags &= ~(TABBY_INS_ENV_LOOP << P);
		else
			loop_fix(pe, (ins->flags & (TABBY_INS_ENV_SUSTAIN << P)) != 0);
	}
}

/* Reads the instrument body after the sample header size (5 steps 6..7,
 * 5.1, 5.2) into ins and its raw facts f */
static void read_instrument_body(struct tabby_rd *rd, struct tabby_song_instrument *ins,
	struct ins_facts *f, uint32_t n0, int32_t size, int *vib)
{
	int counts[2], pts[2][3], types[2], e, j, mute;
	uint32_t prog;
	uint8_t bend[2], chan;
	int enabled;

	for (j = 0; j < 96; j++) {
		const int b = byte0(rd);

		f->keymap[j] = (uint8_t)b;
		ins->sample_map[12 + j] = (uint16_t)(b + (int)n0);
	}
	for (e = 0; e < 2; e++)
		for (j = 0; j < 12; j++) {
			f->env.env[e].ticks[j] = (uint16_t)tabby_rd_u16le(rd);
			f->env.env[e].values[j] = (uint16_t)tabby_rd_u16le(rd);
		}
	counts[0] = tabby_rd_byte(rd);
	counts[1] = tabby_rd_byte(rd);
	for (e = 0; e < 2; e++)
		for (j = 0; j < 3; j++)
			pts[e][j] = tabby_rd_byte(rd);
	types[0] = tabby_rd_byte(rd);
	types[1] = tabby_rd_byte(rd);
	for (j = 0; j < 4; j++)
		f->vib[j] = (uint8_t)byte0(rd);
	f->fadeout = (uint16_t)tabby_rd_u16le(rd);

	for (e = 0; e < 2; e++) {
		struct tabby_song_xm_envelope *raw = &f->env.env[e];
		struct tabby_song_envelope *env = &ins->env[e];
		int32_t prev = 0;

		raw->count = (uint8_t)counts[e];
		raw->sustain = (uint8_t)pts[e][0];
		raw->loop_start = (uint8_t)pts[e][1];
		raw->loop_end = (uint8_t)pts[e][2];
		raw->type = (uint8_t)types[e];
		memset(env->ticks, 0, sizeof(env->ticks));
		memset(env->values, 0, sizeof(env->values));
		for (j = 0; j < 12; j++) {
			int32_t t = raw->ticks[j];

			if (j > 0 && t < prev && (t & 0xFF00) == 0) {
				t |= prev & 0xFF00;
				if (t < prev)
					t += 0x100;
			}
			env->ticks[j] = t;
			prev = t;
			env->values[j] = (uint8_t)(raw->values[j] > 64 ? 64 : raw->values[j]);
		}
		if (counts[e] != -1)
			env->nodes = (uint8_t)(counts[e] > 12 ? 12 : counts[e]);
		env->sustain_start = env->sustain_end = clamp_node(pts[e][0], env->nodes);
		env->loop_start = clamp_node(pts[e][1], env->nodes);
		env->loop_end = clamp_node(pts[e][2], env->nodes);
		if (types[e] != -1) {
			const unsigned sh = 4u * (unsigned)e;

			if ((types[e] & 1) && env->nodes > 0)
				ins->flags |= TABBY_INS_ENV_ON << sh;
			if (types[e] & 2)
				ins->flags |= TABBY_INS_ENV_SUSTAIN << sh;
			if (types[e] & 4)
				ins->flags |= TABBY_INS_ENV_LOOP << sh;
		}
	}

	/* the samples' auto-vibrato (5.2) */
	tabby_xm_autovib(f->vib, vib);
	ins->vib_type = f->vib[0];
	ins->vib_sweep = f->vib[1];
	ins->vib_depth = f->vib[2];
	ins->vib_rate = f->vib[3];
	ins->fadeout = f->fadeout;
	ins->xm_fadeout = f->fadeout;

	tabby_xm_fix_envelopes(ins);

	enabled = byte0(rd);
	tabby_rd_read(rd, &chan, 1);
	prog = tabby_rd_u16le(rd);
	tabby_rd_read(rd, bend, 2);
	ins->midi_channel_mask = enabled == 1 ? 1u << (chan > 15 ? 15 : chan) : 0;
	ins->midi_program = (int32_t)(prog > 127 ? 127 : prog);
	mute = tabby_rd_byte(rd);
	if (mute == 1)
		ins->global_volume = 0;
	f->mute = -1;
	if (size >= 248 && mute >= 0)
		f->mute = (int16_t)mute;
	ins->mute = f->mute;
}

/* The m sample headers of one instrument (6.1). Returns how many were read. */
static uint32_t read_sample_headers(struct xm *x, uint32_t n0, uint32_t m, int32_t z, const int *vib)
{
	struct tabby_import *imp = x->imp;
	struct tabby_rd *rd = &imp->rd;
	tabby_song_bank *bank = imp->bank;
	uint32_t j;

	for (j = 0; j < m; j++) {
		const uint32_t n = n0 + j;
		struct tabby_song_sample *s;
		uint32_t ls, ll, t;
		uint8_t name[22];
		int b;

		if (n > 255) {
			x->imp->q->warnings[TABBY_WARN_LIMIT_IGNORED] += m - j;
			break;
		}
		s = &bank->samples[n - 1];
		if (n > x->last_sample)
			x->last_sample = n;
		tabby_rd_set_limit(rd, z);
		s->length = tabby_rd_u32le(rd);
		ls = tabby_rd_u32le(rd);
		ll = tabby_rd_u32le(rd);
		s->loop_start = ls;
		s->loop_end = ls + ll;
		x->stored_size[n] = s->length;
		b = tabby_rd_byte(rd);
		s->raw_volume = (uint8_t)(b & 0xFF);
		s->volume = (uint16_t)((b < 0 || b > 64 ? 64 : b) * 4);
		s->global_volume = 64;
		s->flags = TABBY_SAMPLE_PAN;
		s->finetune = (int8_t)(uint8_t)(tabby_rd_byte(rd) & 0xFF);
		t = (uint32_t)tabby_rd_byte(rd);
		if (s->loop_start >= s->loop_end)
			t &= ~3u;
		if ((t & 3) == 1)
			s->flags |= TABBY_SAMPLE_LOOP;
		else if ((t & 3) >= 2)
			s->flags |= TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG;
		if (t & 0x10)
			s->flags |= TABBY_SAMPLE_16BIT;
		if (t & 0x20)
			s->flags |= TABBY_SAMPLE_STEREO;
		b = tabby_rd_byte(rd);
		s->pan = (uint32_t)(int32_t)b;
		s->raw_pan = (uint8_t)(b & 0xFF);
		s->relative_note = (int8_t)(uint8_t)(tabby_rd_byte(rd) & 0xFF);
		s->tuning = TABBY_TUNING_XM;
		s->c5speed = tabby_xm_c5speed(s->relative_note * 128 + s->finetune);
		b = tabby_rd_byte(rd);
		x->adpcm[n] = b == 0xAD && !(s->flags & (TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO));
		tabby_rd_read(rd, name, 22);
		s->name_blank = tabby_song_name_blank(name, 22);
		tabby_song_to_utf8(name, until_nul(name, 22), TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
		s->vib_type = (uint8_t)vib[0];
		s->vib_rate = (uint8_t)vib[1];
		s->vib_depth = (uint8_t)vib[2];
		s->vib_speed = (uint8_t)vib[3];
		s->xm_reached = 1;
		tabby_rd_clear_limit_seek(rd);
		x->schism.smp[n] = sample_print(s->raw_volume, s->finetune, s->raw_pan, s->relative_note);
	}
	return j;
}

/* Sample n's data (6.2). -1 when the import has to stop. */
static int read_sample_data(struct xm *x, uint32_t n)
{
	struct tabby_import *imp = x->imp;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	struct tabby_sr_format f;

	if (s->length == 0)
		return 0;
	if (s->flags & TABBY_SAMPLE_16BIT) {
		s->length >>= 1;
		s->loop_start >>= 1;
		s->loop_end >>= 1;
	}
	if (s->flags & TABBY_SAMPLE_STEREO) {
		s->length >>= 1;
		s->loop_start >>= 1;
		s->loop_end >>= 1;
	}
	tabby_import_sample_cut_off(imp, s, x->adpcm[n] ? 16 + ((uint64_t)s->length + 1) / 2
		: (uint64_t)s->length * (s->flags & TABBY_SAMPLE_STEREO ? 2 : 1) * (s->flags & TABBY_SAMPLE_16BIT ? 2 : 1));
	if (imp->structure_only) {
		tabby_import_sample_pass(imp, x->adpcm[n] ? 16 + ((int64_t)x->stored_size[n] + 1) / 2
			: (int64_t)x->stored_size[n]);
		return 0;
	}
	f.bits = (s->flags & TABBY_SAMPLE_16BIT) ? 16 : 8;
	f.layout = (s->flags & TABBY_SAMPLE_STEREO) ? TABBY_SR_STEREO_SPLIT : TABBY_SR_MONO;
	f.big_endian = 0;
	f.encoding = x->adpcm[n] ? TABBY_SR_ADPCM : TABBY_SR_DELTA;
	return tabby_import_sample_data(imp, n, &f);
}

static int schism_instruments(struct xm *x, int with_data)
{
	struct tabby_import *imp = x->imp;
	struct tabby_rd *rd = &imp->rd;
	uint32_t k;

	x->next_sample = 1;
	for (k = 1; k <= x->h.instruments; k++) {
		struct tabby_song_instrument *ins, spare;
		struct tabby_song_xm_envelopes *env = NULL;
		struct ins_facts f;
		int32_t size = (int32_t)tabby_rd_u32le(rd), z;
		uint32_t m, got;
		uint8_t name[22], type;
		int vib[4] = { 0, 0, 0, 0 };

		tabby_rd_set_limit(rd, (int64_t)size - 4);
		if (k > 255) {
			imp->q->warnings[TABBY_WARN_LIMIT_IGNORED] += x->h.instruments - 255;
			tabby_rd_clear_limit(rd);
			break;
		}
		ins = tabby_import_instrument(imp, k);
		if (!ins) {
			if (imp->nomem)
				return -1;
			/* left out by a partial import: read into a spare record so the
			 * reader ends where it would have */
			tabby_song_instrument_defaults(&spare);
			ins = &spare;
		} else {
			env = (struct tabby_song_xm_envelopes *)tabby_import_try_alloc(&imp->ins->mem,
				sizeof(*env));
			if (!env && tabby_import_omit(imp, TABBY_SONG_OMIT_ENVELOPE, k, sizeof(*env)) != 0)
				return -1;
			ins->xm_env = env;
		}
		memset(&f, 0, sizeof(f));
		f.mute = -1;
		tabby_rd_read(rd, name, 22);
		tabby_rd_read(rd, &type, 1);
		m = tabby_rd_u16le(rd);
		z = (int32_t)tabby_rd_u32le(rd);
		ins->name_blank = tabby_song_name_blank(name, 22);
		tabby_song_to_utf8(name, until_nul(name, 22), TABBY_SONG_CP437, 0, ins->name, sizeof(ins->name));
		ins->xm_reach = TABBY_SONG_XM_NO_HEADER;
		if (m == 0) {
			tabby_rd_clear_limit_seek(rd);
			x->schism.ins[k] = facts_print(&f);
			continue;
		}
		ins->xm_reach = TABBY_SONG_XM_HEADER;
		read_instrument_body(rd, ins, &f, x->next_sample, size, vib);
		f.first = (uint16_t)x->next_sample;
		f.count = (uint16_t)m;
		memcpy(ins->xm_keymap, f.keymap, 96);
		ins->first_sample = f.first;
		ins->sample_count = f.count;
		if (env)
			*env = f.env;
		x->schism.ins[k] = facts_print(&f);
		tabby_rd_clear_limit_seek(rd);

		got = read_sample_headers(x, x->next_sample, m, z, vib);
		if (with_data) {
			uint32_t j;

			for (j = 0; j < got; j++)
				if (read_sample_data(x, x->next_sample + j) != 0)
					return -1;
		}
		x->next_sample += m;
		if (got < m)
			break;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Chunks after the samples (7) */

static int read_chunks(struct xm *x)
{
	struct tabby_import *imp = x->imp;
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	uint64_t text_at = 0, midi_at = 0, at;
	uint32_t text_size = 0;
	int have_text = 0, have_midi = 0;

	for (;;) {
		uint8_t id[4], sz[4];
		uint32_t size;

		if (tabby_rd_read(rd, id, 4) != 4 || tabby_rd_read(rd, sz, 4) != 4)
			break;
		size = (uint32_t)sz[0] | ((uint32_t)sz[1] << 8) | ((uint32_t)sz[2] << 16)
			| ((uint32_t)sz[3] << 24);
		at = rd->pos;
		if (tabby_rd_seek_rel(rd, size) != 0)
			break;
		/* seen only now that the seek past it worked */
		if (memcmp(id, "text", 4) == 0) {
			have_text = 1;
			text_at = at;
			text_size = size;
		} else if (memcmp(id, "MIDI", 4) == 0) {
			have_midi = 1;
			midi_at = at;
		}
		if (memcmp(id, "XTPM", 4) == 0)
			break;
	}
	if (have_text) {
		uint8_t buf[8000];
		const uint64_t back = rd->pos;
		const size_t n = text_size > 8000 ? 8000 : text_size;

		tabby_rd_seek(rd, (int64_t)text_at);
		tabby_rd_read(rd, buf, n);
		tabby_rd_seek(rd, (int64_t)back);
		if (tabby_import_message(imp, buf, n, TABBY_SONG_CP437) != 0)
			return -1;
	}
	if (have_midi) {
		tabby_rd_seek(rd, (int64_t)midi_at);
		if (tabby_rd_avail(rd, 4896))
			tabby_rd_read(rd, q->macros, 4896);
		q->settings.flags |= TABBY_SONG_EMBED_MIDI;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* BASS's walk (9) */

static uint32_t at16(const uint8_t *d, uint64_t x)
{
	return (uint32_t)d[x] | ((uint32_t)d[x + 1] << 8);
}

static uint32_t at32(const uint8_t *d, uint64_t x)
{
	return at16(d, x) | (at16(d, x + 2) << 16);
}

/* With store clear, only tells whether the walk succeeds; with it set,
 * writes the walk's facts into the model and fingerprints them in pr.
 * 0, -1 when the walk fails, -2 when the import has to stop. */
static int bass_walk(struct xm *x, int store, struct xm_prints *pr)
{
	struct tabby_import *imp = x->imp;
	tabby_song_sequence *q = imp->q;
	const uint8_t *d = imp->rd.d;
	const uint64_t L = imp->rd.len;
	uint32_t H, songlen, channels, P, I, i, k, abs;
	uint64_t pos;

	if (L < 80)
		return -1;
	H = at32(d, 60);
	songlen = at16(d, 64);
	channels = at16(d, 68);
	P = at16(d, 70);
	I = at16(d, 72);
	if (channels < 1 || P > 256 || I > 255 || 60 + (uint64_t)H > L)
		return -1;

	/* patterns: the walk's failure test comes first */
	pos = 60 + (uint64_t)H;
	for (i = 0; i < P; i++) {
		uint32_t h;
		uint16_t n;

		if (pos + 9 > L)
			return -1;
		h = at32(d, pos);
		n = (uint16_t)at16(d, pos + 7);
		pos += (uint64_t)h + n;
	}
	if (!store)
		return 0;

	/* orders */
	if (songlen == 0 && P != 0)
		songlen = 1;
	q->order_length = songlen > 256 ? 256 : songlen;
	memset(q->orders, 255, sizeof(q->orders));
	for (i = 0; i < q->order_length; i++)
		q->orders[i] = 80 + (uint64_t)i < L ? d[80 + i] : 255;

	pos = 60 + (uint64_t)H;
	for (i = 0; i < P; i++) {
		const uint32_t h = at32(d, pos);
		uint32_t R = at16(d, pos + 5), r = 0, c = 0;
		const uint32_t n = at16(d, pos + 7);
		uint64_t qq = pos + h, e = qq + n;
		struct tabby_song_cell *cells, row[64];
		uint64_t print;

		if (R == 0)
			R = 64;
		if (e > L)
			e = L;
		cells = tabby_import_pattern(imp, i, R, channels);
		if (imp->nomem)
			return -2;
		print = rows_print(R);
		memset(row, 0, sizeof(row));
		while (qq < e && r < R) {
			int b = d[qq++], f[5] = { 0, 0, 0, 0, 0 }, bit;

			if (b & 0x80) {
				for (bit = 0; bit < 5; bit++)
					if (b & (1 << bit))
						f[bit] = qq < e ? d[qq++] : 0;
			} else {
				f[0] = b;
				if (qq + 4 <= e)
					for (bit = 1; bit < 5; bit++)
						f[bit] = d[qq + (uint64_t)bit - 1];
				qq += 4;
			}
			make_cell(&row[c], f[0], f[1], f[2], f[3], f[4]);
			if (++c == channels) {
				if (cells)
					memcpy(cells + (size_t)r * channels, row, sizeof(*row) * channels);
				print = row_print(print, r, row, channels);
				memset(row, 0, sizeof(row));
				c = 0;
				r++;
			}
		}
		if (c > 0 && r < R) {
			if (cells)
				memcpy(cells + (size_t)r * channels, row, sizeof(*row) * channels);
			print = row_print(print, r, row, channels);
		}
		pr->pat[i] = print;
		pos += (uint64_t)h + n;
	}

	/* instruments and their sample headers: the walk's raw facts replace
	 * Schism's, and whatever it doesn't reach is left empty */
	for (k = 0; k < imp->ins->count; k++) {
		struct tabby_song_instrument *ins = imp->ins->ins[k];

		if (!ins)
			continue;
		memset(ins->xm_keymap, 0, sizeof(ins->xm_keymap));
		if (ins->xm_env)
			memset((void *)ins->xm_env, 0, sizeof(*ins->xm_env));
		ins->vib_type = ins->vib_sweep = ins->vib_depth = ins->vib_rate = 0;
		ins->xm_fadeout = 0;
		ins->mute = -1;
		ins->first_sample = ins->sample_count = 0;
		ins->xm_reach = TABBY_SONG_XM_UNREACHED;
	}
	for (k = 0; k < imp->bank->count; k++) {
		struct tabby_song_sample *sm = &imp->bank->samples[k];

		sm->raw_volume = sm->raw_pan = 0;
		sm->finetune = sm->relative_note = 0;
		sm->xm_reached = 0;
	}
	abs = 1;
	for (k = 1; k <= I; k++) {
		struct tabby_song_instrument *ins = k <= imp->ins->count ? imp->ins->ins[k - 1] : NULL;
		struct ins_facts f;
		uint32_t s, m, j;
		uint64_t y, size = 0;
		int header;

		if (pos + 29 > L)
			break;
		s = at32(d, pos);
		m = at16(d, pos + 27);
		memset(&f, 0, sizeof(f));
		f.mute = -1;
		header = m > 0 && pos + 241 <= L;
		if (header) {
			const uint64_t xx = pos + 33;
			int e2;

			memcpy(f.keymap, d + xx, 96);
			for (e2 = 0; e2 < 2; e2++) {
				struct tabby_song_xm_envelope *env = &f.env.env[e2];

				for (j = 0; j < 12; j++) {
					env->ticks[j] = (uint16_t)at16(d, xx + 96 + 48 * (uint64_t)e2 + 4 * j);
					env->values[j] = (uint16_t)at16(d, xx + 98 + 48 * (uint64_t)e2 + 4 * j);
				}
				env->count = d[xx + 192 + e2];
				env->sustain = d[xx + 194 + 3 * e2];
				env->loop_start = d[xx + 195 + 3 * e2];
				env->loop_end = d[xx + 196 + 3 * e2];
				env->type = d[xx + 200 + e2];
			}
			memcpy(f.vib, d + xx + 202, 4);
			f.fadeout = (uint16_t)at16(d, xx + 206);
			if (s >= 248 && pos + 248 <= L)
				f.mute = d[pos + 247];
		}
		if (m > 0) {
			f.first = (uint16_t)abs;
			f.count = (uint16_t)m;
		}
		y = pos + s;
		for (j = 0; j < m; j++) {
			const uint64_t at = y + 40 * (uint64_t)j;
			const uint32_t n = abs + j;

			if (y + 40 * ((uint64_t)j + 1) > L)
				break;
			size += at32(d, at);
			if (n <= 255) {
				pr->smp[n] = sample_print(d[at + 12], (int8_t)d[at + 13], d[at + 15], (int8_t)d[at + 16]);
				if (n <= imp->bank->count) {
					struct tabby_song_sample *sm = &imp->bank->samples[n - 1];

					sm->raw_volume = d[at + 12];
					sm->finetune = (int8_t)d[at + 13];
					sm->raw_pan = d[at + 15];
					sm->relative_note = (int8_t)d[at + 16];
					sm->xm_reached = 1;
				}
			}
		}
		pr->ins[k] = facts_print(&f);
		if (ins) {
			memcpy(ins->xm_keymap, f.keymap, 96);
			if (ins->xm_env)
				*(struct tabby_song_xm_envelopes *)ins->xm_env = f.env;
			ins->vib_type = f.vib[0];
			ins->vib_sweep = f.vib[1];
			ins->vib_depth = f.vib[2];
			ins->vib_rate = f.vib[3];
			ins->xm_fadeout = f.fadeout;
			ins->mute = f.mute;
			ins->first_sample = f.first;
			ins->sample_count = f.count;
			ins->xm_reach = header ? TABBY_SONG_XM_HEADER : TABBY_SONG_XM_NO_HEADER;
		}
		pos = y + 40 * (uint64_t)m + size;
		abs += m;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */

int tabby_probe_xm(const void *data, size_t size)
{
	struct tabby_rd rd;
	struct xm_header h;

	tabby_rd_init(&rd, data, size);
	return read_header(&rd, &h) == 0;
}

int tabby_import_xm(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct xm xs, *x = &xs;
	struct xm_prints bass;
	uint8_t schism_orders[256];
	uint32_t i, schism_length;
	int bass_ok = 0;

	/* on the stack: the spec's essential allocations (12) don't include it */
	memset(x, 0, sizeof(*x));
	x->imp = imp;
	if (read_header(rd, &x->h) != 0)
		return TABBY_IMPORT_NOT_MINE;

	q->profile.format = TABBY_SONG_FORMAT_XM;
	q->profile.codepage = TABBY_SONG_CP437;
	q->profile.xm_walk = TABBY_SONG_WALK_SCHISM;
	header_to_model(x);

	/* a partial import can leave out each pattern, instrument, raw envelope
	 * set and sample, and the message (12) */
	if (tabby_import_reserve_omissions(imp, 1 + 256 + 3 * 255) != 0)
		return TABBY_IMPORT_NOMEM;
	if (tabby_import_pattern_slots(imp, 256) != 0 || tabby_import_samples(imp, 255) != 0
	    || tabby_import_instrument_slots(imp, x->h.instruments > 255 ? 255 : x->h.instruments) != 0)
		return TABBY_IMPORT_NOMEM;
	imp->bank->count = 0;

	if (imp->ruleset != TABBY_SONG_RULES_IT)
		bass_ok = bass_walk(x, 0, NULL) == 0;
	/* Schism's patterns are only kept when they're the model's */
	x->store_patterns = !bass_ok;
	/* data the end of the file cuts short is read as BASS reads it (9). Known
	 * difference: in a stereo sample with no data left for the right channel,
	 * BASS plays the left one's in both, and here the right one is silent. */
	imp->cut_samples = bass_ok;

	/* orders (3) */
	q->order_length = x->h.songlen > 256 ? 256 : x->h.songlen;
	for (i = 0; i < q->order_length; i++)
		q->orders[i] = byte8(rd);

	tabby_rd_seek(rd, 60 + (int64_t)x->h.size);
	imp->bank->count = 255;
	if (x->h.version == 0x0104) {
		if (schism_patterns(x) != 0 || schism_instruments(x, 1) != 0)
			return TABBY_IMPORT_NOMEM;
	} else {
		if (schism_instruments(x, 0) != 0 || schism_patterns(x) != 0)
			return TABBY_IMPORT_NOMEM;
		/* above 0x0104 no data is read, and the headers' lengths stand (6.3) */
		if (x->h.version < 0x0104)
			for (i = 1; i <= x->last_sample; i++)
				if (read_sample_data(x, i) != 0)
					return TABBY_IMPORT_NOMEM;
	}
	imp->bank->count = x->last_sample;
	for (i = 0; i < imp->bank->count; i++)
		imp->bank->samples[i].origin = TABBY_SONG_FORMAT_XM;
	if (imp->nomem)
		return TABBY_IMPORT_NOMEM;
	if (read_chunks(x) != 0)
		return TABBY_IMPORT_NOMEM;

	if (imp->ruleset != TABBY_SONG_RULES_IT) {
		if (!bass_ok) {
			q->profile.xm_walk = TABBY_SONG_WALK_BASS_FAILED;
		} else {
			int same;

			memcpy(schism_orders, q->orders, 256);
			schism_length = q->order_length;
			memset(&bass, 0, sizeof(bass));
			if (bass_walk(x, 1, &bass) != 0)
				return TABBY_IMPORT_NOMEM;
			same = !imp->samples_cut && schism_length == q->order_length
				&& memcmp(schism_orders, q->orders, 256) == 0
				&& memcmp(x->schism.pat, bass.pat, sizeof(bass.pat)) == 0
				&& memcmp(x->schism.ins + 1, bass.ins + 1, sizeof(bass.ins) - sizeof(bass.ins[0])) == 0
				&& memcmp(x->schism.smp + 1, bass.smp + 1, sizeof(bass.smp) - sizeof(bass.smp[0])) == 0;
			q->profile.xm_walk = same ? TABBY_SONG_WALK_BASS_SAME : TABBY_SONG_WALK_BASS_DIFFERS;
		}
	}
	return imp->nomem ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}
