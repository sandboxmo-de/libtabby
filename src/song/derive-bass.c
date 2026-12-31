/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the BASS-rules player derives when it starts (SPEC-song 14.2): from
 * an IT import by SPEC-load-it 11.1 and 11.3 to 11.6, from an XM import by
 * SPEC-load-xm 11, from an S3M import by SPEC-load-s3m 8, from a MOD import
 * by SPEC-load-mod 8. The BASS player and the structural dump read this. An
 * edit derives the song part again and leaves the sample and instrument records
 * (SPEC-edit 2.3). */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

int tabby_bass_level(int m)
{
	if (m < 52)
		return m - 52;
	return (int)trunc(sb_f64_log((double)(m - 51)) * (double)6.4516129f);
}

int32_t tabby_bass_it_tune(uint32_t c5speed, int ruleset)
{
	double a, b, y;

	/* 2.x takes the C5 speed for a signed number, and gives no tuning for one that isn't above 0 */
	if (c5speed == 0 || (ruleset != TABBY_SONG_RULES_BASS18 && c5speed > 0x7FFFFFFFu))
		return 0;
	if (ruleset == TABBY_SONG_RULES_BASS18) {
		/* BASS 1.8's own constants, just below 1536 / ln 2 and 1 / 8363 */
		a = 2215.979582805273;
		b = 0.00011957431543704412;
	} else {
		a = (double)(float)(1536.0 / sb_f64_log(2.0));
		b = (double)(float)(1.0 / 8363.0);
	}
	y = a * sb_f64_log((double)c5speed * b) - 1408.0;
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

void tabby_bass_macro_bytes(const uint8_t *macros, uint8_t sfx[16], uint8_t zxx[256])
{
	struct tabby_bass_song bs;
	int i;

	macro_summary(macros, &bs);
	for (i = 0; i < 16; i++)
		sfx[i] = (uint8_t)(bs.sfx_kind[i] + 1);
	for (i = 0; i < 128; i++) {
		zxx[2 * i] = (uint8_t)bs.zxx_value[i];
		zxx[2 * i + 1] = (uint8_t)(bs.zxx_kind[i] + 1);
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

static int imax(int a, int b)
{
	return a > b ? a : b;
}

/* An IT volume command */
static void add_it_volume(struct tabby_bass_cell *out, unsigned type, int p)
{
	static const uint8_t porta[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };

	switch (type) {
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
}

/* An IT effect */
static void add_it_effect(struct tabby_bass_cell *out, unsigned type, int p)
{
	if (type == TABBY_CMD_IT_LETTER('K')) {
		add_cmd(out, TABBY_BASS_VIBRATO, 0);
		add_cmd(out, TABBY_BASS_IT_VOLUME_SLIDE, p);
	} else if (type == TABBY_CMD_IT_LETTER('L')) {
		add_cmd(out, TABBY_BASS_TONE_PORTA, 0);
		add_cmd(out, TABBY_BASS_IT_VOLUME_SLIDE, p);
	} else if (type == TABBY_CMD_IT_LETTER('M') && p > 64) {
		/* dropped */
	} else if (type >= TABBY_CMD_IT_A && type <= TABBY_CMD_IT_Z) {
		add_cmd(out, it_letter[type - TABBY_CMD_IT_A], p);
	}
}

/* The commands that keep their XM type in an IT song and in the IT form (SPEC-edit 3.2). 1
 * for one of them. */
static int add_xm_type(struct tabby_bass_cell *out, unsigned type, int p)
{
	switch (type) {
	case TABBY_CMD_XM_VIBRATO_SPEED: add_cmd(out, 0x1F, p); return 1;
	case TABBY_CMD_XM_PAN_SLIDE_LEFT: add_cmd(out, 0x1B, p); return 1;
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT: add_cmd(out, 0x1B, p * 16); return 1;
	case TABBY_CMD_XM_EFFECT(12): add_cmd(out, TABBY_BASS_SET_VOLUME, p); return 1;
	case TABBY_CMD_XM_EFFECT(20): add_cmd(out, 0x18, p); return 1;
	case TABBY_CMD_XM_EFFECT(21): add_cmd(out, 0x19, p); return 1;
	}
	return 0;
}

static void derive_cell(const struct tabby_song_cell *in, int dropped, struct tabby_bass_cell *out)
{
	struct tabby_song_cell c = *in;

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

	if (!add_xm_type(out, c.type[0], c.param[0]))
		add_it_volume(out, c.type[0], c.param[0]);
	if (!add_xm_type(out, c.type[1], c.param[1]))
		add_it_effect(out, c.type[1], c.param[1]);
}

/* The rows table, with room for every order entry */
static int alloc_rows(struct tabby_bass_song *bs, uint32_t patterns)
{
	bs->rows_count = patterns < 256 ? 256 : patterns;
	bs->rows = (uint32_t *)tabby_song_mem_zalloc(bs->mem, sizeof(*bs->rows) * bs->rows_count);
	if (!bs->rows) {
		bs->rows_count = 0;
		return -1;
	}
	return 0;
}

void tabby_bass_free(struct tabby_bass_song *bs)
{
	if (!bs->mem)
		return;
	tabby_song_mem_free(bs->mem, bs->scan, sizeof(*bs->scan) * bs->scan_count);
	if (bs->rows)
		tabby_song_mem_free(bs->mem, bs->rows, sizeof(*bs->rows) * bs->rows_count);
	tabby_song_mem_free(bs->mem, bs->samples, sizeof(*bs->samples) * bs->sample_count);
	tabby_song_mem_free(bs->mem, bs->instruments, sizeof(*bs->instruments) * bs->instrument_count);
	memset(bs, 0, sizeof(*bs));
}

/* What a derivation after an edit takes over: the song derived before it, and
 * the patterns that changed. NULL for a derivation from scratch; with one, only
 * the song part is derived. */
struct from {
	const struct tabby_bass_song *old;
	const uint8_t *changed;
};

/* Fills bs->scan, a pattern at a time through fn, taking what it can from
 * before the edit */
static int make_scan(const tabby_song_sequence *q, const struct from *from, struct tabby_bass_song *bs,
	void (*fn)(const tabby_song_sequence *q, const struct tabby_bass_song *bs, uint32_t p,
		struct tabby_bass_scan *out))
{
	uint32_t p;

	bs->scan = (struct tabby_bass_scan *)tabby_song_mem_zalloc(bs->mem, sizeof(*bs->scan) * q->pattern_slots);
	if (!bs->scan)
		return -1;
	bs->scan_count = q->pattern_slots;
	for (p = 0; p < bs->scan_count; p++) {
		if (from && p < from->old->scan_count && !tabby_changed(from->changed, p)) {
			bs->scan[p] = from->old->scan[p];
			continue;
		}
		if (q->patterns[p].rows > 0 && q->patterns[p].cells)
			fn(q, bs, p, &bs->scan[p]);
	}
	return 0;
}

/* An IT pattern of more than 256 rows is a blank one of 64 in 2.x */
static int too_long(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t p)
{
	return bs->source == TABBY_SONG_FORMAT_IT && !bs->rule1x && q->patterns[p].rows > 256;
}

/* The pattern count, orders and rows of an IT or S3M song
 * (SPEC-player-bass 6.10). The count is the file's own, or more when an edit
 * added patterns past it. A pattern below it that isn't there plays as 64
 * blank rows. Returns -1 when memory runs out. */
static int count_patterns(const tabby_song_sequence *q, struct tabby_bass_song *bs)
{
	uint32_t p, count = q->settings.raw_pattern_count;
	int i;

	for (p = count; p < q->pattern_slots; p++)
		if (q->patterns[p].rows >= 0)
			count = p + 1;
	bs->pattern_count = count ? count : 1;

	/* the order list ends at its last entry that isn't a marker; 2.x leaves
	 * out trailing ones past the count as well */
	memcpy(bs->orders, q->orders, 256);
	bs->order_count = 0;
	for (i = 0; i < 256; i++)
		if (bs->orders[i] < 254 && (bs->rule1x || bs->orders[i] < bs->pattern_count))
			bs->order_count = i + 1;

	if (alloc_rows(bs, bs->pattern_count) < 0)
		return -1;
	/* a song without patterns plays nothing; how 1.x takes one wasn't traced */
	if (!count)
		bs->past_rows = 0;
	for (p = 0; p < count; p++) {
		const int32_t rows = p < q->pattern_slots ? q->patterns[p].rows : -1;

		bs->rows[p] = rows < 0 || too_long(bs, q, p) ? 64 : (uint32_t)rows;
	}
	return 0;
}

/* The used channels, from the scan. Returns the last one, or -1. */
static int use_scan(struct tabby_bass_song *bs)
{
	uint64_t used = 0;
	uint32_t p;
	int c, last = -1;

	for (p = 0; p < bs->pattern_count && p < bs->scan_count; p++)
		used |= bs->scan[p].used;
	for (c = 0; c < 64; c++)
		if ((used >> c) & 1) {
			bs->used[c] = 1;
			bs->nch++;
			last = c;
		}
	bs->channels = last < 0 ? 1 : last + 1;
	return last;
}

int tabby_bass_stays_off(const tabby_song_sequence *q, const struct tabby_song_channel *ch, uint32_t n)
{
	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_S3M:
		if (n >= 32)
			return 1;
		if (ch->setting < 16)
			return 0;
		break;
	case TABBY_SONG_FORMAT_MTM:
		if (n < q->settings.channel_count)
			return 0;
		break;
	default:
		return 0;
	}
	/* the muted flag of the import only says that the file has the channel off */
	return !((q->empty_channels >> n) & 1) || (ch->mute_edited && (ch->flags & TABBY_CHANNEL_MUTED));
}

/* The channels an S3M or MTM has only because of what edits typed on them (SPEC-edit 8.2) */
static uint64_t added_channels(const tabby_song_sequence *q, const struct tabby_bass_song *bs)
{
	uint64_t typed = 0, added = 0;
	uint32_t p, c;

	for (p = 0; p < bs->pattern_count && p < bs->scan_count; p++)
		typed |= bs->scan[p].typed;
	for (c = 0; c < 64; c++) {
		const int off = q->profile.format == TABBY_SONG_FORMAT_S3M ? c < 32 && q->channels[c].setting >= 16
			: c >= q->settings.channel_count;

		if (((typed >> c) & 1) && off && !tabby_bass_stays_off(q, &q->channels[c], c))
			added |= (uint64_t)1 << c;
	}
	return added;
}

/* The channels patterns made by edits need, which can be more than the
 * stored channel count of a format that has one */
static int edited_channels(const tabby_song_sequence *q)
{
	uint32_t p, n = 0;

	for (p = 0; p < q->pattern_slots; p++)
		if (q->patterns[p].edited && q->patterns[p].width > n)
			n = q->patterns[p].width;
	return (int)n;
}

/* 1 for an order entry of the IT form that isn't a marker */
static int names_pattern(unsigned entry)
{
	return entry < 254;
}

static void scan_it(const tabby_song_sequence *q, const struct tabby_bass_song *bs, uint32_t p,
	struct tabby_bass_scan *out)
{
	const struct tabby_song_pattern *pat = &q->patterns[p];
	size_t r;
	uint32_t c;

	if (too_long(bs, q, p))
		return;
	/* a byte in the file counts even when it's 0 and its cell shows nothing */
	if (!pat->edited) {
		out->used = pat->written;
		return;
	}
	for (r = 0; r < (size_t)pat->rows; r++)
		for (c = 0; c < pat->width; c++) {
			const struct tabby_song_cell *cell = &pat->cells[r * pat->width + c];

			if (cell->instrument != 0 || cell->type[1] != TABBY_CMD_NONE)
				out->used |= (uint64_t)1 << c;
		}
}

/* The channels the song mutes, in a format that has no such flag: an import gives it only to
 * the channels past the song's own, whose cells play */
static void mute_channels(const tabby_song_sequence *q, int channels, struct tabby_bass_song *bs)
{
	int c;

	for (c = 0; c < channels && c < 64; c++)
		bs->dropped[c] = (q->channels[c].flags & TABBY_CHANNEL_MUTED) != 0;
}

/* The records of an edited sample come from its fields, whatever the format */
static void record_of(const struct tabby_bass_song *bs, const tabby_song_sequence *q, int ruleset,
	const struct tabby_song_sample *s, struct tabby_bass_sample *o)
{
	struct tabby_bass_kind k;

	k.flags = bs->flags;
	k.source = q->profile.format;
	k.made_from = q->profile.made_from;
	k.turned = q->mo3_slides_turned;
	tabby_bass_sample_record(&k, ruleset, s, o);
}

/* A sample's record in an IT song (11.5) */
static void it_sample(const struct tabby_song_sample *s, int linear, int ruleset, struct tabby_bass_sample *o)
{
	o->tune = linear ? tabby_bass_it_tune(s->c5speed, ruleset)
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

/* An instrument's (11.6), with a bank of S samples */
/* A file's instrument count with what edits have added past it */
static uint32_t grown(const tabby_song_instruments *set, uint32_t count)
{
	uint32_t n;

	if (set && set->grown > count)
		count = set->grown;
	for (n = set ? set->count : 0; n > count; n--)
		if (set->ins[n - 1] && (set->ins[n - 1]->edited & TABBY_EDITED_FIELDS))
			return n;
	return count;
}

/* A model envelope as BASS has them, cut to its 25 points */
static void model_envelope(const struct tabby_song_instrument *in, int e, struct tabby_bass_envelope *be)
{
	const struct tabby_song_envelope *ev = &in->env[e];
	const uint32_t f = in->flags >> (4 * e);
	int k;

	be->flags = ((f & TABBY_INS_ENV_ON) ? TABBY_BE_ON : 0)
		| ((f & TABBY_INS_ENV_SUSTAIN) ? TABBY_BE_SUSTAIN : 0)
		| ((f & TABBY_INS_ENV_LOOP) ? TABBY_BE_LOOP : 0)
		| ((f & TABBY_INS_ENV_CARRY) ? TABBY_BE_CARRY : 0);
	if (e == TABBY_ENV_PITCH && (in->flags & TABBY_INS_FILTER))
		be->flags |= TABBY_BE_FILTER;
	be->nodes = imin(ev->nodes - ev->filled, 25);
	be->loop_start = ev->loop_start;
	be->loop_end = ev->loop_end;
	be->sustain_start = ev->sustain_start;
	be->sustain_end = ev->sustain_end;
	for (k = 0; k < imin(ev->nodes, 25); k++) {
		be->ticks[k] = (uint16_t)ev->ticks[k];
		be->values[k] = (int32_t)ev->values[k] * (e == TABBY_ENV_PITCH ? 32 : 1);
	}
}

static void it_instrument(const struct tabby_song_instrument *in, uint32_t S, struct tabby_bass_instrument *o)
{
	int n, e;

	o->present = 1;
	for (n = 0; n < 120; n++) {
		o->note_map[n] = in->note_map[n];
		o->sample_map[n] = in->sample_map[n] <= S ? in->sample_map[n] : 0;
	}
	for (e = 0; e < 3; e++)
		model_envelope(in, e, &o->env[e]);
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

static int derive_it(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	const struct from *from, struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const tabby_song_instruments *iset = q->ins;
	uint32_t i, S, I;
	int c;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;
	bs->source = TABBY_SONG_FORMAT_IT;
	bs->width = 64;
	bs->rule1x = ruleset == TABBY_SONG_RULES_BASS18;
	bs->past_rows = bs->rule1x ? 64 : 0;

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
	if (count_patterns(q, bs) < 0 || make_scan(q, from, bs, scan_it) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	use_scan(bs);
	if (from)
		return TABBY_SONG_OK;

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
	for (i = 0; i < S; i++)
		it_sample(&bank->samples[i], (st->flags & TABBY_SONG_LINEAR) != 0, ruleset, &bs->samples[i]);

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
	for (i = 0; i < I; i++)
		if (iset->ins[i])
			it_instrument(iset->ins[i], S, &bs->instruments[i]);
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

/* A volume byte from 65 on that isn't a pan is the command that an IT's volume column has for
 * it, or none. The rest can only come from an edit, and sets volume 64 as under the IT rules. */
static void s3m_volume_byte(struct tabby_song_cell *out)
{
	static const uint16_t types[8] = { TABBY_CMD_IT_FINE_VOLUME_UP, TABBY_CMD_IT_FINE_VOLUME_DOWN,
		TABBY_CMD_IT_VOLUME_SLIDE_UP, TABBY_CMD_IT_VOLUME_SLIDE_DOWN, TABBY_CMD_IT_PITCH_DOWN,
		TABBY_CMD_IT_PITCH_UP, TABBY_CMD_IT_TONE_PORTAMENTO, TABBY_CMD_IT_VIBRATO_DEPTH };
	const int v = out->param[0];
	/* the eight commands' values in a row, ten each */
	const int n = v >= 65 && v <= 124 ? v - 65 : v >= 193 && v <= 212 ? v - 193 + 60 : -1;

	if (n >= 0) {
		out->type[0] = types[n / 10];
		out->param[0] = (uint8_t)(n % 10);
	} else if ((v >= 125 && v <= 127) || (v >= 213 && v <= 254)) {
		out->type[0] = TABBY_CMD_NONE;
		out->param[0] = 0;
	} else {
		out->type[0] = TABBY_CMD_IT_VOLUME;
		out->param[0] = 64;
	}
}

/* A stored cell as BASS reads it, in IT's types (8.8). BASS
 * takes the file's own parameters: C stays in BCD and V on 0..64, which the
 * player decodes. X keeps its S3M type, since its scale isn't IT's. */
static void s3m_types(struct tabby_song_cell *out)
{
	if (out->type[0] == TABBY_CMD_S3M_VOLUME)
		s3m_volume_byte(out);
	if (out->type[1] == TABBY_CMD_S3M_C) {
		out->type[1] = TABBY_CMD_IT_LETTER('C');
	} else if (out->type[1] == TABBY_CMD_S3M_V) {
		out->type[1] = TABBY_CMD_IT_LETTER('V');
	}
}

/* The cell of an S3M that channel c plays at (p, r), in the types it's stored in. 1.x plays the
 * volume column of the PCM channels that the song doesn't use on the first one that it does. Of
 * those and that channel's own the last one with anything in it counts, even when it does nothing
 * (8.8, 7). */
static void s3m_cell(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t p, uint32_t r,
	uint32_t c, struct tabby_song_cell *out)
{
	struct tabby_song_cell other;
	uint32_t k;

	tabby_song_cell_get(q, p, r, c, out);
	if (bs->dropfx[c]) {
		out->type[1] = TABBY_CMD_NONE;
		out->param[1] = 0;
	}
	if (!bs->rule1x || (int)c != bs->first_used)
		return;
	for (k = 0; k < 32; k++) {
		if (q->channels[k].setting >= 16 || (bs->used[k] && k != c))
			continue;
		tabby_song_cell_get(q, p, r, k, &other);
		if (other.type[0] != TABBY_CMD_NONE) {
			out->type[0] = other.type[0];
			out->param[0] = other.param[0];
		}
	}
}

/* An S3M X: pan on 0..128, and ModPlug's surround value, which 1.x doesn't
 * know and reads as hard right */
static void s3m_pan(struct tabby_bass_cell *out, int p, int rule1x)
{
	if (p == 0xA4 && !rule1x)
		add_cmd(out, TABBY_BASS_SURROUND, 0);
	else
		add_cmd(out, TABBY_BASS_SET_PAN, imin(2 * p, 255));
}

/* The player's cell for one of those. A pan v in the volume column is an X with 4 * v, before
 * the effect. */
static void s3m_bass_cell(struct tabby_song_cell *cell, int dropped, int rule1x, struct tabby_bass_cell *out)
{
	const unsigned fx = cell->type[1];
	const int vol_pan = cell->type[0] == TABBY_CMD_IT_PAN;

	if (vol_pan)
		cell->type[0] = TABBY_CMD_NONE;
	if (vol_pan || fx == TABBY_CMD_S3M_X)
		cell->type[1] = TABBY_CMD_NONE;
	derive_cell(cell, dropped, out);
	if (vol_pan && !dropped)
		s3m_pan(out, 4 * cell->param[0], rule1x);
	if (fx == TABBY_CMD_S3M_X)
		s3m_pan(out, cell->param[1], rule1x);
	else if (vol_pan && !add_xm_type(out, fx, cell->param[1]))
		add_it_effect(out, fx, cell->param[1]);
}

/* The stored cells count, so an SAx or an SC0 alone makes a channel used */
static void scan_s3m(const tabby_song_sequence *q, const struct tabby_bass_song *bs, uint32_t p,
	struct tabby_bass_scan *out)
{
	uint32_t r, c;

	for (r = 0; r < (uint32_t)q->patterns[p].rows; r++)
		for (c = 0; c < 32; c++) {
			const int s = q->channels[c].setting;
			struct tabby_song_cell cell;

			tabby_song_cell_get(q, p, r, c, &cell);
			if (q->patterns[p].edited && (cell.note != TABBY_NOTE_NONE || cell.instrument != 0
			    || cell.type[1] != TABBY_CMD_NONE))
				out->typed |= (uint64_t)1 << c;
			if (((cell.note != TABBY_NOTE_NONE || cell.instrument != 0) && s < 16)
			    || (cell.type[1] != TABBY_CMD_NONE && (bs->rule1x ? s < 16 : s != 255)))
				out->used |= (uint64_t)1 << c;
		}
}

int tabby_bass_s3m_pan(const tabby_song_sequence *q, int channel, int setting)
{
	const int b = q->channels[channel].raw_pan;

	if (b & 0x20)
		return (b & 15) * 17;
	if (!(q->settings.raw_mixing_volume & 0x80))
		return 128;
	return (setting & 0x7F) < 8 ? 51 : 204;
}

/* A sample's record in an S3M song (8.6) */
static void s3m_sample(const struct tabby_song_sample *s, struct tabby_bass_sample *o)
{
	o->tune = s->c5speed > 0x7FFFFFFFu ? -(int32_t)(0xFFFFFFFFu - s->c5speed) - 1
		: (int32_t)s->c5speed;
	o->relnote = 0;
	o->vol = imin(s->raw_volume, 64);
	o->pan = -1;
	o->gvol = 64;
	o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
}

static int derive_s3m(const tabby_song_sequence *q, struct tabby_song_mem *mem, const struct from *from,
	struct tabby_bass_song *bs)
{
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const int rule1x = q->profile.s3m_rule == TABBY_SONG_S3MRULE_1X;
	const unsigned hflags = q->facts_len >= 2 ? (unsigned)(q->facts[0] | (q->facts[1] << 8)) : 0;
	uint64_t added;
	uint32_t i, S;
	int c, first_used;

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
		const int side = ch->setting & 0x7F;

		/* An edit can add an empty channel that the header turned off. It plays on the side its
		 * number gives, and has that pan before it's added, since a player sets the pans when
		 * it starts. */
		bs->chn_pan[c] = tabby_bass_s3m_pan(q, c, side >= 16 && ((q->empty_channels >> c) & 1) ? c & 15 : side);
		bs->chn_vol[c] = 64;
		bs->dropped[c] = ch->setting >= 16;
		bs->dropfx[c] = rule1x && ch->setting >= 16;
	}

	/* used channels (8.3) */
	bs->rule1x = rule1x;
	if (count_patterns(q, bs) < 0 || make_scan(q, from, bs, scan_s3m) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	use_scan(bs);
	first_used = -1;
	for (c = 63; c >= 0; c--)
		if (bs->used[c])
			first_used = c;
	added = added_channels(q, bs);
	for (c = 0; c < 32; c++) {
		if (!((added >> c) & 1))
			continue;
		bs->nch += !bs->used[c];
		bs->used[c] = 1;
		bs->dropped[c] = bs->dropfx[c] = 0;
		bs->channels = imax(bs->channels, c + 1);
	}

	/* an order list that names none of the song's patterns plays pattern 0
	 * (8.4) */
	for (i = 0; i < 256 && bs->orders[i] >= bs->pattern_count; i++)
		;
	if (i == 256) {
		bs->orders[0] = 0;
		bs->order_count = 1;
	}

	/* cells (8.5): tabby_bass_row() */
	bs->source = TABBY_SONG_FORMAT_S3M;
	bs->width = 32;
	bs->first_used = first_used;
	if (from)
		return TABBY_SONG_OK;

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
	for (i = 0; i < S; i++)
		if (bank->samples[i].edited)
			record_of(bs, q, TABBY_SONG_RULES_BASS20, &bank->samples[i], &bs->samples[i]);
		else
			s3m_sample(&bank->samples[i], &bs->samples[i]);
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

/* What an XM's player makes of envelope e: it doesn't read the first point's place, and its values are 16
 * bits without a sign, where those above 64 count as 64 (SPEC-player-bass 6.11) */
static void xm_envelope(struct tabby_bass_envelope *be, int e)
{
	int k;

	be->file_slots = e == TABBY_ENV_VOLUME;
	be->ticks[0] = 0;
	for (k = 0; k < 25; k++)
		be->values[k] = imin((uint16_t)be->values[k], 64);
}

/* BASS's cell for one track entry (10.3), from its commands */
static void mo3_bass_cell(const uint8_t *c, unsigned count, struct tabby_bass_cell *out)
{
	unsigned i;

	for (i = 0; i < count; i++) {
		const unsigned k = c[2 * i], v = c[2 * i + 1];

		if (k == 0x01) {
			/* The last one counts. What 120 to 253 do depends on the type, and is the
			 * player's to know. 253 does the same as 252 in all of them. */
			if (v == 255)
				out->note = TABBY_BASS_NOTE_OFF;
			else if (v == 254)
				out->note = TABBY_BASS_NOTE_CUT;
			else
				out->note = (uint8_t)(v < 253 ? v + 1 : 253);
		} else if (k == 0x02) {
			out->instrument = (uint8_t)((v + 1) & 255);
		} else if (k != 0) {
			/* BASS has nothing for 254 or 255 in a track, and 255 is TABBY_BASS_SURROUND here */
			add_cmd(out, (uint16_t)(k == 255 ? 254 : k), (int)v);
		}
	}
}

static void bass_cell(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	struct tabby_bass_cell *out)
{
	uint8_t cmds[12];
	const uint8_t *c = cmds;
	unsigned declared, whole;

	if (q->patterns[p].edited) {
		struct tabby_song_cell cell;

		tabby_song_cell_get(q, p, row, ch, &cell);
		whole = tabby_mo3_commands(&cell, q->profile.made_from, cmds);
	} else if (!tabby_mo3_entry(q, p, row, ch, &c, &declared, &whole)) {
		return;
	}
	mo3_bass_cell(c, whole, out);
}

/* An MO3 made from an S3M has the S3M's own pan in its cells (10.6) */
static void s3m_mo3_pan(struct tabby_bass_cell *out, int rule1x)
{
	unsigned i;

	for (i = 0; i < out->count; i++) {
		if (out->cmd[i] != TABBY_BASS_SET_PAN)
			continue;
		if (out->param[i] == 0xA4 && !rule1x) {
			out->cmd[i] = TABBY_BASS_SURROUND;
			out->param[i] = 0;
		} else {
			out->param[i] = (uint8_t)imin(2 * out->param[i], 255);
		}
	}
}

/* The empty cells past the ends of an MO3's tracks. 1.x plays them without the Amiga limits in
 * an S3M, leaves a tremolo's or tremor's volume alone on them in an IT, and plays them without
 * the offset of a volume column's vibrato in an XM. */
static void mo3_track_ends(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t p, uint32_t r,
	struct tabby_bass_cell *out)
{
	uint32_t c;

	for (c = 0; c < bs->width; c++)
		if (!out[c].note && !out[c].instrument && !out[c].count)
			out[c].past_track = (uint8_t)tabby_mo3_track_ended(q, p, r, c);
}

/* What the player's pitch reads for a sample's tuning word in an MO3 song with the format word
 * flags (10.5). Version 5 has the C5 speed itself in an IT with linear slides, where the older
 * ones have a finetune, which is never the same number. */
static int32_t mo3_tune(const struct tabby_song_sample *s, uint32_t flags, int ruleset)
{
	if (!(flags & (TABBY_BF_MOD | TABBY_BF_NOT_XM)))
		return (int32_t)(s->mo3_word & 0xF8u);
	if ((flags & TABBY_BF_IT) && (flags & TABBY_BF_LINEAR) && s->made_from == TABBY_SONG_FORMAT_IT
		&& s->mo3_word == s->c5speed)
		return tabby_bass_it_tune(s->mo3_word, ruleset);
	return (int32_t)s->mo3_word;
}

/* The encoder leaves out the samples that no note plays, and their records are all 0. Only an
 * IT takes the pan from one. */
static void mo3_no_data(const struct tabby_song_sample *s, uint32_t flags, struct tabby_bass_sample *o)
{
	if (!(flags & TABBY_BF_IT) && (s->length == 0 || s->data == NULL))
		o->pan = -1;
}

/* A sample's record in such a song */
static void mo3_sample(const struct tabby_song_sample *s, uint32_t flags, int ruleset, struct tabby_bass_sample *o)
{
	const uint8_t *r = s->mo3_record;
	const uint32_t pan = mo3_le16(r + 6);

	o->tune = mo3_tune(s, flags, ruleset);
	o->relnote = (int8_t)r[4];
	o->vol = clamp_max(r[5], 64);
	o->pan = pan <= 256 ? clamp_max((int)pan, 255) : -1;
	mo3_no_data(s, flags, o);
	o->gvol = clamp_max(r[26], 64);
	o->vibtype = r[22];
	o->sweep = r[23];
	o->depth = r[24];
	o->rate = r[25];
	o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
}

void tabby_bass_note_actions(unsigned stored_nna, unsigned stored_dct, unsigned stored_dca, uint8_t *nna,
	uint8_t *dct, uint8_t *dca)
{
	const int checks = stored_dct <= 3 && stored_dca <= 2;

	*nna = (uint8_t)(stored_nna <= 3 ? stored_nna : 0);
	*dct = (uint8_t)(checks ? stored_dct : 0);
	*dca = (uint8_t)(checks ? stored_dca : 0);
}

/* An instrument's, from its stored record, in a file of nsmp samples (10.4) */
static void mo3_instrument(const uint8_t *r, uint32_t nsmp, int xm, struct tabby_bass_instrument *o)
{
	const uint8_t *v = r + 4 + 480 + 318;
	uint8_t nna, dct, dca;
	uint32_t pan;
	int k;

	o->present = 1;
	for (k = 0; k < 120; k++) {
		const uint32_t note = mo3_le16(r + 4 + 4 * k);
		const uint32_t smp = (mo3_le16(r + 4 + 4 * k + 2) + 1) & 0xFFFF;

		o->note_map[k] = (uint8_t)(note < 120 ? note : (uint32_t)k);
		o->sample_map[k] = (uint16_t)(smp <= nsmp ? smp : 0);
	}
	for (k = 0; k < 3; k++)
		bass_envelope(r + 4 + 480 + 106 * k, &o->env[k]);
	for (k = 0; xm && k < TABBY_ENV_PITCH; k++)
		xm_envelope(&o->env[k], k);
	o->fade = mo3_le16(v + 4);
	o->gvol = clamp_max(v[10], 128);
	pan = mo3_le16(v + 11);
	o->pan = pan <= 256 ? clamp_max((int)pan, 255) : -1;
	tabby_bass_note_actions(v[13], v[16], v[17], &nna, &dct, &dca);
	o->nna = nna;
	o->dct = dct;
	o->dca = dca;
	o->pps = (int8_t)v[14];
	o->ppc = v[15];
	o->vswing = clamp_max((int)mo3_le16(v + 18), 100);
	o->pswing = (int)mo3_le16(v + 20);
	o->cutoff = v[22];
	o->reso = v[23];
	o->vibtype = v[0];
	o->sweep = v[1];
	o->depth = v[2];
	o->rate = v[3];
	o->mute = xm && (mo3_le32(r) & 2);
}

/* Instrument n of a set in an MO3 song: from the file's record, or from its fields once
 * they're edited. 0 when the set has neither. */
static int mo3_set_instrument(const tabby_song_instruments *set, uint32_t n, uint32_t nsmp, int xm,
	struct tabby_bass_instrument *o)
{
	const struct tabby_song_instrument *in = tabby_song_instruments_get(set, n);
	const uint8_t *r = tabby_song_instruments_mo3_record(set, n);
	int k;

	if (!in || !(in->edited & TABBY_EDITED_FIELDS)) {
		if (r)
			mo3_instrument(r, nsmp, xm, o);
		return r != NULL;
	}
	it_instrument(in, nsmp, o);
	if (!xm)
		return 1;
	/* the model's maps are for the IT rules' notes, an octave up */
	for (k = 0; k < 120; k++) {
		o->note_map[k] = (uint8_t)k;
		o->sample_map[k] = k < 96 && in->sample_map[k + 12] <= nsmp ? in->sample_map[k + 12] : 0;
	}
	/* and its envelopes have been fitted to them, so one that isn't edited is the record's:
	 * with its volume envelope off, a note stops at the key off and not a tick later */
	for (k = 0; k < 3; k++) {
		if (r && !(in->edited & TABBY_EDITED_ENVELOPE << k))
			bass_envelope(r + 4 + 480 + 106 * k, &o->env[k]);
		if (k < TABBY_ENV_PITCH)
			xm_envelope(&o->env[k], k);
		else
			o->env[k].ticks[0] = 0;
	}
	o->vibtype = in->vib_type;
	o->sweep = in->vib_sweep;
	o->depth = in->vib_depth;
	o->rate = in->vib_rate;
	/* -1 when nobody has set it */
	o->mute = in->mute < 0 ? r && (mo3_le32(r) & 2) : in->mute == 1;
	return 1;
}

static int derive_mo3(const tabby_song_sequence *q, struct tabby_song_mem *mem, const struct from *from,
	struct tabby_bass_song *bs)
{
	const uint8_t *h = q->facts;
	const tabby_song_bank *bank = q->bank;
	const tabby_song_instruments *ins = q->ins;
	uint32_t flags, channels, orders, patterns, nins, nsmp, i, p;
	int c, last;
	const int extra = edited_channels(q);

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;
	if (q->facts_len < 422)
		return TABBY_SONG_ERR_UNSUPPORTED;
	flags = mo3_le32(h + 15);
	channels = h[0];
	orders = mo3_le16(h + 1);
	patterns = mo3_le16(h + 5);
	/* an edit can add patterns past the ones the file had, and shorten or
	 * lengthen the order list */
	for (p = patterns; p < q->pattern_slots; p++)
		if (q->patterns[p].rows >= 0)
			patterns = p + 1;
	if (orders < 256 || q->order_length < 256)
		orders = q->order_length;
	nins = grown(ins, mo3_le16(h + 9));
	nsmp = mo3_le16(h + 11);
	/* an edit can have added some */
	if (nsmp < tabby_song_bank_count(bank))
		nsmp = tabby_song_bank_count(bank);

	/* song (10.1) */
	bs->flags = flags;
	bs->level = (int8_t)h[21];
	bs->nch = (int)channels;
	bs->channels = (int)(channels < 64 ? channels : 64);
	if (extra > bs->channels)
		bs->nch = bs->channels = extra;
	bs->speed = h[13];
	bs->tempo = h[14];
	bs->globalvol = h[19];
	bs->separation = h[20];
	bs->restart = (int)mo3_le16(h + 3);
	if (q->settings.restart != (bs->restart & 255))
		bs->restart = q->settings.restart;
	for (c = 0; c < 64; c++) {
		bs->chn_vol[c] = (flags & 0x100) ? clamp_max(h[22 + c], 64) : 64;
		bs->chn_pan[c] = ((flags & 0x100) && h[86 + c] == 127) ? -1 : h[86 + c];
		/* an XM has none */
		if (!(flags & (TABBY_BF_MOD | TABBY_BF_NOT_XM)))
			bs->chn_pan[c] = 128;
	}
	for (c = 0; c < 16; c++)
		bs->sfx_kind[c] = h[150 + c] ? h[150 + c] - 1 : -1;
	for (c = 0; c < 128; c++) {
		bs->zxx_kind[c] = h[166 + 2 * c + 1] ? h[166 + 2 * c + 1] - 1 : -1;
		bs->zxx_value[c] = bs->zxx_kind[c] < 0 ? 0 : h[166 + 2 * c];
	}

	/* orders and rows (10.2) */
	last = -1;
	bs->it_orders = q->orders_form == TABBY_FORM_IT;
	for (i = 0; i < 256; i++) {
		bs->orders[i] = i < orders ? q->orders[i] : 0;
		if (i < orders && bs->orders[i] < patterns && (!bs->it_orders || names_pattern(bs->orders[i])))
			last = (int)i;
	}
	bs->order_count = last + 1;
	bs->pattern_count = patterns;

	/* cells (10.3): tabby_bass_row() walks the tracks */
	if (alloc_rows(bs, patterns) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	for (p = 0; p < patterns && p < q->pattern_slots; p++)
		if (q->patterns[p].rows > 0)
			bs->rows[p] = (uint32_t)q->patterns[p].rows;
	mute_channels(q, (int)channels, bs);
	bs->source = TABBY_SONG_FORMAT_MO3;
	bs->width = (uint32_t)bs->channels;
	if (from)
		return TABBY_SONG_OK;

	/* samples (10.5) */
	if (nsmp) {
		bs->samples = (struct tabby_bass_sample *)tabby_song_mem_zalloc(mem, sizeof(*bs->samples) * nsmp);
		if (!bs->samples) {
			tabby_bass_free(bs);
			return TABBY_SONG_ERR_NOMEM;
		}
		bs->sample_count = nsmp;
	}
	for (i = 0; i < nsmp && i < tabby_song_bank_count(bank); i++)
		if (bank->samples[i].edited || q->mo3_slides_turned)
			record_of(bs, q, TABBY_SONG_RULES_BASS20, &bank->samples[i], &bs->samples[i]);
		else
			mo3_sample(&bank->samples[i], flags, TABBY_SONG_RULES_BASS20, &bs->samples[i]);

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
		mo3_set_instrument(ins, i + 1, nsmp, !(flags & TABBY_BF_NOT_XM), &bs->instruments[i]);
	}
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* MOD (SPEC-load-mod 8) */

/* What BASS plays for note n of a MOD: 97 is a key off, and there's none above it */
static int mod_note_or_off(int n)
{
	return n < 97 ? n : n == 97 ? TABBY_BASS_NOTE_OFF : 0;
}

/* BASS's note for a MOD period: 0 for none */
static int mod_bass_note(uint32_t period)
{
	if (period == 0)
		return 0;
	return mod_note_or_off((int)trunc(12.0 * sb_f64_log2(6848.0 / (double)period) + 0.5) + 1);
}

/* A MOD or MTM cell as the player reads it */
static void mod_bass_cell(int mtm, const struct tabby_song_cell *in, struct tabby_bass_cell *out)
{
	const int shift = tabby_mo3_note_shift(TABBY_SONG_FORMAT_MTM);

	if (!mtm)
		out->note = (uint8_t)mod_bass_note(in->note);
	else if (in->note > shift)
		out->note = (uint8_t)(in->note - shift);
	out->instrument = (uint8_t)in->instrument;
	if (in->type[1] >= TABBY_CMD_MOD_FX && in->type[1] <= TABBY_CMD_MOD_FX + 15)
		xm_effect_cmd(out, (int)(in->type[1] - TABBY_CMD_MOD_FX), in->param[1]);
}

/* A sample's record in a MOD song (8.4) or an MTM (SPEC-load-mtm 8.1), from its
 * finetune and volume bytes; s is NULL for one the song doesn't have */
static void mod_sample(const struct tabby_song_sample *s, int mtm, int f, int vol, struct tabby_bass_sample *o)
{
	o->tune = (((f & 15) ^ 8) + (mtm ? 8 : 0)) * 16;
	o->relnote = 0;
	o->vol = vol;
	o->pan = -1;
	o->gvol = 64;
	o->silent = !s || s->length == 0 || s->data == NULL
		|| (mtm && s->length == 2);    /* BASS drops one of 2 points */
}

/* The channels past an MTM's count that an edited pattern has cells on */
static void scan_mtm(const tabby_song_sequence *q, const struct tabby_bass_song *bs, uint32_t p,
	struct tabby_bass_scan *out)
{
	const struct tabby_song_pattern *pat = &q->patterns[p];
	uint32_t r, c;

	(void)bs;
	for (r = 0; pat->edited && r < (uint32_t)pat->rows; r++)
		for (c = q->settings.channel_count; c < pat->width; c++)
			if (!tabby_song_cell_empty(&pat->cells[(size_t)r * pat->width + c]))
				out->typed |= (uint64_t)1 << c;
}

/* MOD, and MTM (SPEC-load-mtm 8), which BASS plays with the same commands
 * but at the clock and pans of its own */
static int derive_mod(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	const struct from *from, struct tabby_bass_song *bs)
{
	const int mtm = q->profile.format == TABBY_SONG_FORMAT_MTM;
	const struct tabby_song_settings *st = &q->settings;
	const tabby_song_bank *bank = q->bank;
	const int extra = mtm ? 0 : edited_channels(q);
	const uint32_t length = mtm ? q->order_length : st->raw_song_length, banked = tabby_song_bank_count(bank);
	const uint32_t count = mtm || banked > 31 ? banked : 31;
	uint32_t width = extra > st->channel_count ? (uint32_t)extra : st->channel_count;
	uint64_t added = 0;
	uint32_t p, i;
	int c;

	memset(bs, 0, sizeof(*bs));
	bs->mem = mem;

	/* song (8.2) */
	bs->flags = mtm ? TABBY_BF_NOT_XM : TABBY_BF_MOD | TABBY_BF_NOT_XM;
	bs->speed = 6;
	bs->tempo = 125;
	bs->globalvol = 64;
	bs->level = 0;
	bs->separation = 128;
	bs->order_count = (int)length;
	bs->end_marker = mtm && ruleset == TABBY_SONG_RULES_BASS18;
	for (i = 0; i < length && i < 256; i++)
		bs->orders[i] = q->orders[i];
	bs->it_orders = q->orders_form == TABBY_FORM_IT;
	bs->restart = st->restart < 127 && st->restart < length ? st->restart : 0;
	for (c = 0; c < 64; c++) {
		bs->chn_pan[c] = !mtm ? ((c & 3) == 0 || (c & 3) == 3) ? 64 : 192
			: c < 32 ? q->channels[c].raw_pan * 17 : 128;
		bs->chn_vol[c] = 64;
	}
	{
		uint8_t dflt[TABBY_SONG_MACROS * 32];

		tabby_song_default_macros(dflt);
		macro_summary(dflt, bs);
	}

	/* cells (8.3), for every present pattern: tabby_bass_row() */
	bs->pattern_count = st->raw_pattern_count;
	for (p = bs->pattern_count; mtm && p < q->pattern_slots; p++)
		if (q->patterns[p].rows >= 0)
			bs->pattern_count = p + 1;    /* one an edit added */
	if (alloc_rows(bs, bs->pattern_count > q->pattern_slots ? bs->pattern_count : q->pattern_slots) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	for (p = 0; p < q->pattern_slots; p++)
		if (q->patterns[p].rows > 0)
			bs->rows[p] = (uint32_t)q->patterns[p].rows;
	if (mtm && make_scan(q, from, bs, scan_mtm) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	if (mtm)
		added = added_channels(q, bs);
	for (c = 0; c < 64; c++)
		if ((added >> c) & 1)
			width = (uint32_t)imax((int)width, c + 1);
	bs->nch = (int)width;
	bs->channels = (int)(width < 64 ? width : 64);
	/* past an MTM's count only the added channels play. The others that the width takes in lose
	 * their effects too. */
	for (c = st->channel_count; mtm && c < 64; c++) {
		bs->dropped[c] = !((added >> c) & 1);
		bs->dropfx[c] = bs->dropped[c] && c < bs->channels;
	}
	mute_channels(q, st->channel_count, bs);
	bs->source = q->profile.format;
	bs->width = width < 64 ? width : 64;
	if (from)
		return TABBY_SONG_OK;

	/* samples (8.4): always 31 in a MOD, and what an edit added */
	if (count == 0)
		return TABBY_SONG_OK;
	bs->samples = (struct tabby_bass_sample *)tabby_song_mem_zalloc(mem, sizeof(*bs->samples) * count);
	if (!bs->samples) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	bs->sample_count = count;
	for (i = 0; i < count; i++) {
		const struct tabby_song_sample *s = i < bank->count ? &bank->samples[i] : NULL;
		int f = 0, vol = 0;

		if (s && s->edited) {
			record_of(bs, q, TABBY_SONG_RULES_BASS20, s, &bs->samples[i]);
			continue;
		}
		if (q->facts_len >= 66 && i < 31) {
			f = q->facts[4 + 2 * i];
			vol = q->facts[5 + 2 * i];
		} else if (s) {
			f = s->mod_finetune;
			vol = s->raw_volume;
		}
		mod_sample(s, mtm, f, vol, &bs->samples[i]);
	}
	return TABBY_SONG_OK;
}

int tabby_bass_available(const tabby_song_sequence *q, int ruleset)
{
	const struct tabby_song_settings *st = &q->settings;

	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_IT:
	case TABBY_SONG_FORMAT_S3M:
		/* SPEC-load-s3m 8.1; a song made without a file has no length to test */
		return q->file_length >= 96 || q->file_length == 0;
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
	case TABBY_SONG_FORMAT_MTM:
		/* 2.0 refuses one with more orders than the list has room for */
		return ruleset != TABBY_SONG_RULES_BASS20 || st->raw_song_length <= 128;
	case TABBY_SONG_FORMAT_MO3:
		return 1;
	}
	return 0;
}

/* Here and not in song.c, so a program that only imports doesn't link the BASS
 * derivation */
unsigned tabby_song_sequence_rulesets(const tabby_song_sequence *q)
{
	unsigned mask = 0;
	int r;

	if (!q)
		return 0;
	for (r = TABBY_SONG_RULES_IT; r <= TABBY_SONG_RULES_BASS18; r++)
		if (tabby_song_ruleset_built(r) && (r == TABBY_SONG_RULES_IT || tabby_bass_available(q, r)))
			mask |= 1u << r;
	return mask;
}

/* A sample's record in an XM song (11.4) */
static void xm_sample(const struct tabby_song_sample *s, struct tabby_bass_sample *o)
{
	o->silent = s->length == 0 || s->data == NULL || (s->flags & TABBY_SAMPLE_ADLIB);
	if (!s->xm_reached)
		return;
	o->vol = imin(s->raw_volume, 64);
	o->tune = (int32_t)(uint8_t)(((uint8_t)s->finetune & 0xF8) ^ 0x80);
	o->pan = s->raw_pan;
	o->relnote = s->relative_note;
	o->gvol = 64;
}

/* An instrument's (11.3) */
static void xm_instrument(const struct tabby_song_instrument *in, struct tabby_bass_instrument *o)
{
	int n, e;

	/* never reached: the all-zero record (SPEC-song 14.2) */
	if (in->xm_reach == TABBY_SONG_XM_UNREACHED)
		return;
	o->present = 1;
	for (n = 0; n < 120; n++)
		o->note_map[n] = (uint8_t)n;
	o->gvol = 128;
	o->pan = -1;
	/* reached without its header: everything else stays 0 */
	if (in->xm_reach != TABBY_SONG_XM_HEADER)
		return;
	/* the model's map is for the IT rules' notes, an octave up */
	for (n = 0; n < 96 && (in->edited & TABBY_EDITED_MAP); n++)
		o->sample_map[n] = in->sample_map[n + 12];
	for (n = 0; n < 96 && !(in->edited & TABBY_EDITED_MAP); n++)
		o->sample_map[n] = in->xm_keymap[n] < in->sample_count
			? (uint16_t)(in->first_sample + in->xm_keymap[n]) : 0;
	for (e = 0; e < 2; e++) {
		struct tabby_bass_envelope *be = &o->env[e];
		struct tabby_song_xm_envelope zero, *raw = &zero;
		int k;

		if (in->edited & (TABBY_EDITED_ENVELOPE << e)) {
			model_envelope(in, e, be);
			if (!be->nodes)
				be->nodes = 1;
			/* XM has nothing to carry them with */
			be->flags &= ~(unsigned)TABBY_BE_CARRY;
			xm_envelope(be, e);
			continue;
		}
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
			be->values[k] = raw->values[k];
		}
		xm_envelope(be, e);
	}
	o->vibtype = in->vib_type;
	o->sweep = in->vib_sweep;
	o->depth = in->vib_depth;
	o->rate = in->vib_rate;
	o->fade = in->edited & TABBY_EDITED_FADEOUT ? in->fadeout : in->xm_fadeout;
	o->mute = in->mute == 1;
}

static int derive_xm(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem, const struct from *from,
	struct tabby_bass_song *bs)
{
	const int extra = edited_channels(q);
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
	bs->nch = extra > st->channel_count ? extra : st->channel_count;
	bs->channels = bs->nch;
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
	bs->it_orders = q->orders_form == TABBY_FORM_IT;
	bs->end_marker = ruleset == TABBY_SONG_RULES_BASS18;
	for (i = 0; i < (uint32_t)bs->order_count; i++)
		if (q->orders[i] < P || (bs->it_orders && !names_pattern(q->orders[i])) || (bs->end_marker && q->orders[i] == 255))
			bs->orders[i] = q->orders[i];
		else
			bs->orders[i] = (uint8_t)P;
	bs->restart = st->restart < L0 ? st->restart : 0;

	/* cells (11.2): patterns 0..P - 1 and the extra empty pattern P, read
	 * through tabby_bass_row() */
	bs->pattern_count = P + 1;
	if (alloc_rows(bs, P + 1) < 0) {
		tabby_bass_free(bs);
		return TABBY_SONG_ERR_NOMEM;
	}
	for (p = 0; p <= P; p++) {
		int32_t rows = p < P ? tabby_song_pattern_rows(q, p) : 64;

		bs->rows[p] = (uint32_t)(rows <= 0 ? 64 : rows);
	}
	mute_channels(q, st->channel_count, bs);
	bs->source = TABBY_SONG_FORMAT_XM;
	bs->width = bs->channels < 64 ? (uint32_t)bs->channels : 64;
	if (from)
		return TABBY_SONG_OK;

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
	for (i = 0; i < S; i++)
		if (bank->samples[i].edited)
			record_of(bs, q, TABBY_SONG_RULES_BASS20, &bank->samples[i], &bs->samples[i]);
		else
			xm_sample(&bank->samples[i], &bs->samples[i]);

	/* instruments (11.3) */
	I = grown(iset, st->raw_instrument_count);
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

		if (in)
			xm_instrument(in, &bs->instruments[i]);
	}
	return TABBY_SONG_OK;
}

static int derive(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem, const struct from *from,
	struct tabby_bass_song *out)
{
	int err;

	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_IT:
		return derive_it(q, ruleset, mem, from, out);
	case TABBY_SONG_FORMAT_XM:
		return derive_xm(q, ruleset, mem, from, out);
	case TABBY_SONG_FORMAT_S3M:
		return derive_s3m(q, mem, from, out);
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM:
		return derive_mod(q, ruleset, mem, from, out);
	case TABBY_SONG_FORMAT_MO3:
		err = derive_mo3(q, mem, from, out);
		out->rule1x = out->end_marker = ruleset == TABBY_SONG_RULES_BASS18;
		return err;
	}
	memset(out, 0, sizeof(*out));
	return TABBY_SONG_ERR_UNSUPPORTED;
}

int tabby_bass_derive(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	struct tabby_bass_song *out)
{
	return derive(q, ruleset, mem, NULL, out);
}

int tabby_bass_update(const struct tabby_bass_song *old, const tabby_song_sequence *now, int ruleset,
	const uint8_t *changed, struct tabby_song_mem *mem, struct tabby_bass_song *out)
{
	struct from from;

	from.old = old;
	from.changed = changed;
	return derive(now, ruleset, mem, &from, out);
}

/* How far the IT rules' notes are above BASS's in the song's own format, so
 * a note in the IT form keeps its pitch */
uint32_t tabby_bass_sample_count(const struct tabby_bass_kind *k, const tabby_song_bank *bank, uint32_t had)
{
	const uint32_t count = bank->count;

	switch (k->source) {
	case TABBY_SONG_FORMAT_MOD: return count > 31 ? count : 31;
	case TABBY_SONG_FORMAT_MO3: return count > had ? count : had;
	default: return tabby_song_sample_count_rule(bank);
	}
}

uint32_t tabby_bass_instrument_count(const struct tabby_bass_kind *k, const tabby_song_instruments *set, uint32_t had)
{
	switch (k->source) {
	case TABBY_SONG_FORMAT_XM:
	case TABBY_SONG_FORMAT_MO3: return grown(set, had);
	case TABBY_SONG_FORMAT_IT: return tabby_song_instrument_count_rule(set);
	default: return had;
	}
}

int tabby_bass_note_shift(const struct tabby_bass_kind *k)
{
	switch (k->source) {
	case TABBY_SONG_FORMAT_XM:
	case TABBY_SONG_FORMAT_MOD: return 12;
	case TABBY_SONG_FORMAT_MTM: return tabby_mo3_note_shift(k->source);
	case TABBY_SONG_FORMAT_MO3: return tabby_mo3_note_shift(k->made_from);
	}
	return 0;
}

/* 1 for a song whose commands are XM's or MOD's */
static int xm_commands(const struct tabby_bass_kind *k)
{
	const int from = k->source == TABBY_SONG_FORMAT_MO3 ? k->made_from : k->source;

	return from == TABBY_SONG_FORMAT_XM || from == TABBY_SONG_FORMAT_MOD || from == TABBY_SONG_FORMAT_MTM;
}

/* An IT volume command as the one BASS has for XM's volume column. 0 when XM
 * has none that means the same. */
static int xm_volume_cmd(struct tabby_bass_cell *out, unsigned type, int p)
{
	int x;

	switch (type) {
	case TABBY_CMD_IT_PAN:
		/* XM has 16 pans */
		for (x = 0; x < 16; x++)
			if (p == (17 * x + 2) >> 2) {
				add_cmd(out, 0x0B, x * 16);
				return 1;
			}
		return 0;
	/* without a parameter IT repeats the last slide, which XM can't */
	case TABBY_CMD_IT_VOLUME_SLIDE_UP: return p ? add_cmd(out, 0x14, p * 16), 1 : 0;
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN: return p ? add_cmd(out, 0x14, p), 1 : 0;
	case TABBY_CMD_IT_FINE_VOLUME_UP: return p ? add_cmd(out, 0x15, p * 16), 1 : 0;
	case TABBY_CMD_IT_FINE_VOLUME_DOWN: return p ? add_cmd(out, 0x15, p), 1 : 0;
	case TABBY_CMD_IT_PITCH_UP: return p ? add_cmd(out, 0x04, p * 4), 1 : 0;
	case TABBY_CMD_IT_PITCH_DOWN: return p ? add_cmd(out, 0x05, p * 4), 1 : 0;
	case TABBY_CMD_IT_VIBRATO_DEPTH: add_cmd(out, 0x20, p); return 1;
	}
	return 0;
}

/* An IT effect as the XM effect it's the IT-rules reading of
 * (SPEC-load-xm 10.3, the other way round). 0 when no XM effect means the
 * same. */
static int xm_letter_cmd(struct tabby_bass_cell *out, int letter, int p)
{
	const int x = p >> 4, y = p & 15;

	switch (letter) {
	case 'A':
		if (p >= 0x20)
			return 0;
		xm_effect_cmd(out, 15, p);
		return 1;
	case 'T':
		if (p < 0x20)
			return 0;
		xm_effect_cmd(out, 15, p);
		return 1;
	case 'B': xm_effect_cmd(out, 11, p); return 1;
	case 'D':
		if (x && y == 15)
			xm_effect_cmd(out, 14, 0xA0 | x);
		else if (x == 15 && y)
			xm_effect_cmd(out, 14, 0xB0 | y);
		else
			xm_effect_cmd(out, 10, p);
		return 1;
	case 'E':
	case 'F':
		if (x == 15)
			xm_effect_cmd(out, 14, (letter == 'F' ? 0x10 : 0x20) | y);
		else if (x == 14)
			xm_effect_cmd(out, 33, (letter == 'F' ? 0x10 : 0x20) | y);
		else
			xm_effect_cmd(out, letter == 'F' ? 1 : 2, p);
		return 1;
	case 'G': xm_effect_cmd(out, 3, p); return 1;
	case 'H': xm_effect_cmd(out, 4, p); return 1;
	case 'I': xm_effect_cmd(out, 29, p); return 1;
	case 'K': xm_effect_cmd(out, 6, p); return 1;
	case 'L': xm_effect_cmd(out, 5, p); return 1;
	case 'O': xm_effect_cmd(out, 9, p); return 1;
	case 'P':
		/* the other way round in XM, which has no fine pan slides */
		if (x && y)
			return 0;
		xm_effect_cmd(out, 25, x | y << 4);
		return 1;
	case 'Q':
		if (p && !x)
			xm_effect_cmd(out, 14, 0x90 | y);
		else
			xm_effect_cmd(out, 27, p);
		return 1;
	case 'R': xm_effect_cmd(out, 7, p); return 1;
	case 'S': {
		static const uint8_t extended[16] = {
			0xE0, 0xE3, 0xE5, 0xE4, 0xE7, 0, 0, 0, 0xE8, 0, 0, 0xE6, 0xEC, 0xED, 0xEE, 0xEF,
		};

		if (!extended[x])
			return 0;
		xm_effect_cmd(out, 14, (extended[x] & 15) << 4 | y);
		return 1;
	}
	case 'V': xm_effect_cmd(out, 16, p / 2); return 1;
	case 'W':
		/* slides of half the size, on a scale of half the size; 15 stands for
		 * all that don't fit */
		if ((x & 1 && x != 15) || (y & 1 && y != 15))
			return 0;
		xm_effect_cmd(out, 17, (x + 1) / 2 << 4 | (y + 1) / 2);
		return 1;
	case 'X': xm_effect_cmd(out, 8, p); return 1;
	}
	return 0;
}

/* A cell of a pattern in the IT form (SPEC-edit 3.2). Each command becomes
 * the one the song's own format has for the same thing, or BASS's IT command
 * when it has none, with the parameter on the scale BASS reads in the song. */
static void it_form_cell(const struct tabby_bass_kind *k, const struct tabby_song_cell *in, int dropped,
	struct tabby_bass_cell *out)
{
	const int it = (k->flags & TABBY_BF_IT) != 0, xm = xm_commands(k), shift = tabby_bass_note_shift(k);
	struct tabby_song_cell c = *in;
	const unsigned vol = c.type[0], fx = c.type[1];
	int p = c.param[1];

	if (c.note >= TABBY_NOTE_FIRST && c.note <= TABBY_NOTE_LAST) {
		const int n = c.note - shift;

		c.note = (uint16_t)(n < 1 || (k->source == TABBY_SONG_FORMAT_XM && n > 96) ? TABBY_NOTE_NONE : n);
	}
	c.type[0] = c.type[1] = TABBY_CMD_NONE;
	derive_cell(&c, dropped, out);
	/* a MOD's as the period that's stored for it plays */
	if (!dropped && k->source == TABBY_SONG_FORMAT_MOD && c.note >= TABBY_NOTE_FIRST && c.note <= TABBY_NOTE_LAST)
		out->note = (uint8_t)mod_note_or_off(c.note);
	if (!dropped) {
		if (add_xm_type(out, vol, c.param[0]))
			;
		else if (k->source == TABBY_SONG_FORMAT_S3M && vol == TABBY_CMD_IT_PAN)
			/* as the stored cell plays (SPEC-edit 3.4) */
			s3m_pan(out, 4 * c.param[0], k->rule1x);
		else if (!xm || !xm_volume_cmd(out, vol, imin(c.param[0], vol == TABBY_CMD_IT_PAN ? 64 : 9)))
			add_it_volume(out, vol, c.param[0]);
	}
	if (fx >= TABBY_CMD_XM_FX && fx <= TABBY_CMD_XM_FX + 255) {
		xm_effect_cmd(out, (int)(fx - TABBY_CMD_XM_FX), p);
		return;
	}
	/* only IT songs have hexadecimal breaks and global volumes up to 128 */
	if (!it && fx == TABBY_CMD_IT_LETTER('C'))
		p = p < 160 ? (p / 10) * 16 + p % 10 : 0;
	if (xm && fx >= TABBY_CMD_IT_A && fx <= TABBY_CMD_IT_Z
	    && xm_letter_cmd(out, 'A' + (int)(fx - TABBY_CMD_IT_A), p))
		return;
	if (!it && fx == TABBY_CMD_IT_LETTER('V'))
		p /= 2;
	add_it_effect(out, fx, p);
}

/* One row of a pattern in the IT form, in a song of another format */
static void it_form_row(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t p, uint32_t r,
	struct tabby_bass_cell out[64])
{
	const int s3m = bs->source == TABBY_SONG_FORMAT_S3M;
	struct tabby_song_cell cell;
	struct tabby_bass_kind kind;
	uint32_t c;

	kind.flags = bs->flags;
	kind.source = bs->source;
	kind.made_from = q->profile.made_from;
	kind.turned = q->mo3_slides_turned;
	kind.rule1x = bs->rule1x;
	for (c = 0; c < bs->width; c++) {
		if (s3m && !bs->used[c])
			continue;
		if (s3m) {
			s3m_cell(bs, q, p, r, c, &cell);
		} else {
			tabby_song_cell_get(q, p, r, c, &cell);
			if (bs->dropfx[c]) {
				cell.type[1] = TABBY_CMD_NONE;
				cell.param[1] = 0;
			}
		}
		it_form_cell(&kind, &cell, bs->dropped[c], &out[c]);
	}
}

/* ------------------------------------------------------------------------ */
/* One cell, sample or instrument on its own */

void tabby_bass_note_cell(const struct tabby_bass_kind *k, const struct tabby_song_cell *in, struct tabby_bass_cell *out)
{
	if (k->source == TABBY_SONG_FORMAT_IT)
		derive_cell(in, 0, out);
	else
		it_form_cell(k, in, 0, out);
}

void tabby_bass_source_cell(const struct tabby_bass_kind *k, const struct tabby_song_cell *in,
	struct tabby_bass_cell *out)
{
	struct tabby_song_cell c = *in;
	uint8_t cmds[12];

	memset(out, 0, sizeof(*out));
	switch (k->source) {
	case TABBY_SONG_FORMAT_XM:
		xm_cell(in, out);
		break;
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM:
		mod_bass_cell(k->source == TABBY_SONG_FORMAT_MTM, in, out);
		break;
	case TABBY_SONG_FORMAT_S3M:
		s3m_types(&c);
		s3m_bass_cell(&c, 0, k->rule1x, out);
		break;
	case TABBY_SONG_FORMAT_MO3:
		mo3_bass_cell(cmds, tabby_mo3_commands(in, k->made_from, cmds), out);
		if (k->flags & TABBY_BF_S3M)
			s3m_mo3_pan(out, 0);
		break;
	default:
		derive_cell(in, 0, out);
		break;
	}
}

void tabby_bass_kind_of(const tabby_song_sequence *q, struct tabby_bass_kind *k)
{
	k->source = q->profile.format;
	k->made_from = q->profile.made_from;
	k->turned = q->mo3_slides_turned;
	k->rule1x = q->profile.s3m_rule == TABBY_SONG_S3MRULE_1X;
	k->flags = k->source == TABBY_SONG_FORMAT_IT ? TABBY_BF_IT : 0;
	if (k->source == TABBY_SONG_FORMAT_MO3 && q->facts_len >= 19)
		k->flags = mo3_le32(q->facts + 15);
}

/* Whether the song plays by the rules BASS has for an MTM, which are for a format word that
 * names no other format */
static int plays_mtm(const struct tabby_bass_kind *k)
{
	return (k->flags & (TABBY_BF_NOT_XM | TABBY_BF_IT | TABBY_BF_S3M | TABBY_BF_MOD)) == TABBY_BF_NOT_XM;
}

/* A MOD finetune, which an MTM's table has without the turned half */
static int32_t mod_tune(int finetune, int mtm)
{
	return (((finetune & 15) ^ 8) + (mtm ? 8 : 0)) * 16;
}

/* A tuning as a relative note and finetune, from the C5 speed */
static void nearest_tuning(const struct tabby_song_sample *s, int to, struct tabby_bass_sample *o)
{
	/* in 1/128 semitones above 8363 Hz */
	const int mtm = to == TABBY_SONG_FORMAT_MTM;
	const double steps = 1536.0 * sb_f64_log2((double)(s->c5speed ? s->c5speed : 8363) / 8363.0);
	int f, n = (int)floor(steps + 0.5);
	/* the first one whose C5 speed isn't below, which an XM's drops the fraction of */
	const int first = (int)ceil(steps) + 7;

	/* The C5 speeds of a MOD's or MTM's 16 finetunes aren't always the nearest ones to what BASS
	 * plays for them. */
	if (to != TABBY_SONG_FORMAT_XM)
		for (f = 0; f < 16; f++)
			if (tabby_mod_c5speed((uint8_t)f, mtm ? TABBY_FINETUNE_MTM : s->mod_alt) == s->c5speed) {
				o->relnote = 0;
				o->tune = mod_tune(f, mtm);
				return;
			}
	/* above the highest relative note there's none to find, and the speed might not fit */
	if (to == TABBY_SONG_FORMAT_XM && first < 128 * 128 && tabby_xm_c5speed(first - (first & 7)) == s->c5speed)
		n = first - (first & 7);
	/* the relative note and finetune are signed bytes */
	n = n < -129 * 128 ? -129 * 128 : n > 128 * 128 - 1 ? 128 * 128 - 1 : n;
	o->relnote = imin((n + 64 + 128 * 128) / 128 - 128, 127);
	n -= o->relnote * 128;
	o->tune = to == TABBY_SONG_FORMAT_XM ? (int32_t)((uint8_t)(n & 0xF8) ^ 0x80u)
		: mod_tune((n + 72) / 16 - 4, mtm);
}

/* The format a sample or song has once MO3's packing is taken off */
static int unpacked(int format, int made_from)
{
	if (format == TABBY_SONG_FORMAT_MO3)
		format = made_from;
	return format == TABBY_SONG_FORMAT_MTM ? TABBY_SONG_FORMAT_MOD : format;
}

static int bass_loads(int format)
{
	return format != TABBY_SONG_FORMAT_669 && format != TABBY_SONG_FORMAT_STM && format != TABBY_SONG_FORMAT_OKT
		&& format != TABBY_SONG_FORMAT_ULT && format != TABBY_SONG_FORMAT_FAR && format != TABBY_SONG_FORMAT_MDL
		&& format != TABBY_SONG_FORMAT_PSM && format != TABBY_SONG_FORMAT_PSM16;
}

/* Whether an MO3's tuning words go by its slides: a finetune's steps with linear ones, and Hz
 * without. In an XM, MOD or MTM they're a finetune either way. */
static int word_is_pitch(const struct tabby_bass_kind *k)
{
	return (k->flags & TABBY_BF_NOT_XM) && !(k->flags & TABBY_BF_MOD) && !plays_mtm(k);
}

static int32_t word_from_c5(const struct tabby_bass_kind *k, int ruleset, const struct tabby_song_sample *s)
{
	struct tabby_bass_sample o;

	it_sample(s, (k->flags & TABBY_BF_LINEAR) != 0, ruleset, &o);
	return o.tune;
}

/* An edited sample's, from its fields. What the player's pitch reads goes by the song's
 * flags. A tuning in that form is exact, and any other is the nearest BASS can play. */
static void edited_sample(const struct tabby_bass_kind *k, int ruleset, const struct tabby_song_sample *s,
	struct tabby_bass_sample *o)
{
	const int linear = (k->flags & TABBY_BF_LINEAR) != 0, xm = !(k->flags & TABBY_BF_NOT_XM);
	const int mtm = !linear && plays_mtm(k), mod = mtm || (!xm && !linear && (k->flags & TABBY_BF_MOD));

	it_sample(s, linear, ruleset, o);
	/* A MOD's or MTM's own volume byte can be past 64. One from a format BASS doesn't load
	 * isn't in its units. */
	if (bass_loads(s->origin))
		o->vol = mod ? s->raw_volume : imin(s->raw_volume, 64);
	if (s->tuning == TABBY_TUNING_MO3 && k->source == TABBY_SONG_FORMAT_MO3 && !(k->turned && word_is_pitch(k))) {
		o->tune = mo3_tune(s, k->flags, ruleset);
		o->relnote = s->mo3_transpose;
	} else if (xm && s->tuning == TABBY_TUNING_XM) {
		o->tune = (int32_t)(uint8_t)(((uint8_t)s->finetune & 0xF8) ^ 0x80);
		o->relnote = s->relative_note;
	} else if (mod && s->tuning == TABBY_TUNING_MOD) {
		o->tune = mod_tune(s->mod_finetune, mtm);
	} else if (xm || mod) {
		nearest_tuning(s, xm ? TABBY_SONG_FORMAT_XM : mtm ? TABBY_SONG_FORMAT_MTM : TABBY_SONG_FORMAT_MOD, o);
	}
	if (k->source == TABBY_SONG_FORMAT_MO3)
		mo3_no_data(s, k->flags, o);
	/* BASS drops one of 2 points from an MTM */
	o->silent |= s->origin == TABBY_SONG_FORMAT_MTM && s->length == 2;
	/* a global volume only plays under IT's formula */
	if (!(k->flags & TABBY_BF_IT)) {
		o->vol = o->vol * o->gvol / 64;
		o->gvol = 64;
	}
}

void tabby_bass_sample_record(const struct tabby_bass_kind *k, int ruleset, const struct tabby_song_sample *s,
	struct tabby_bass_sample *o)
{
	const int from = unpacked(s->origin, s->made_from), to = unpacked(k->source, k->made_from);

	memset(o, 0, sizeof(*o));
	if (s->edited) {
		edited_sample(k, ruleset, s, o);
		return;
	}
	if (s->origin == TABBY_SONG_FORMAT_MO3 && k->source == TABBY_SONG_FORMAT_MO3 && from == to) {
		mo3_sample(s, k->flags, ruleset, o);
		if (k->turned && word_is_pitch(k))
			o->tune = word_from_c5(k, ruleset, s);
		return;
	}
	if (s->origin == to && to == TABBY_SONG_FORMAT_XM) {
		xm_sample(s, o);
		return;
	}
	if (s->origin == to && to == TABBY_SONG_FORMAT_MOD) {
		mod_sample(s, 0, s->mod_finetune, s->raw_volume, o);
		return;
	}
	if (s->origin == TABBY_SONG_FORMAT_MTM && k->source == TABBY_SONG_FORMAT_MTM) {
		mod_sample(s, 1, s->mod_finetune, s->raw_volume, o);
		return;
	}
	if (s->origin == to && to == TABBY_SONG_FORMAT_S3M) {
		s3m_sample(s, o);
		return;
	}
	it_sample(s, (k->flags & TABBY_BF_LINEAR) != 0, ruleset, o);
	if (to == TABBY_SONG_FORMAT_XM || to == TABBY_SONG_FORMAT_MOD)
		nearest_tuning(s, plays_mtm(k) ? TABBY_SONG_FORMAT_MTM : to, o);
	/* a global volume only plays under IT's formula */
	if (to != TABBY_SONG_FORMAT_IT) {
		o->vol = o->vol * o->gvol / 64;
		o->gvol = 64;
	}
}

int tabby_bass_instrument_record(const struct tabby_bass_kind *k, const tabby_song_instruments *set, uint32_t n,
	uint32_t samples, struct tabby_bass_instrument *o)
{
	const struct tabby_song_instrument *in = tabby_song_instruments_get(set, n);

	memset(o, 0, sizeof(*o));
	if (k->source == TABBY_SONG_FORMAT_MO3 && mo3_set_instrument(set, n, samples, !(k->flags & TABBY_BF_NOT_XM), o))
		return 1;
	if (!in)
		return 0;
	if (k->source == TABBY_SONG_FORMAT_XM && set->format == TABBY_SONG_FORMAT_XM)
		xm_instrument(in, o);
	else
		it_instrument(in, samples, o);
	return o->present;
}

void tabby_bass_row(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t p,
	uint32_t r, struct tabby_bass_cell out[64])
{
	const int s3m_mo3 = bs->source == TABBY_SONG_FORMAT_MO3 && (bs->flags & TABBY_BF_S3M);
	const int ends = bs->source == TABBY_SONG_FORMAT_MO3
		&& ((bs->flags & (TABBY_BF_S3M | TABBY_BF_IT)) || !(bs->flags & TABBY_BF_NOT_XM));
	struct tabby_song_cell cell;
	uint32_t c;

	memset(out, 0, sizeof(*out) * 64);
	if (p >= bs->rows_count || r >= bs->rows[p])
		return;
	if (bs->source != TABBY_SONG_FORMAT_IT && p < q->pattern_slots && q->patterns[p].form == TABBY_FORM_IT) {
		it_form_row(bs, q, p, r, out);
		if (ends)
			mo3_track_ends(bs, q, p, r, out);
		return;
	}
	switch (bs->source) {
	case TABBY_SONG_FORMAT_IT:
		if (p < q->pattern_slots && too_long(bs, q, p))
			break;
		for (c = 0; c < 64; c++) {
			if (!bs->used[c])
				continue;
			tabby_song_cell_get(q, p, r, c, &cell);
			derive_cell(&cell, bs->dropped[c], &out[c]);
		}
		break;
	case TABBY_SONG_FORMAT_S3M:
		for (c = 0; c < 32; c++) {
			if (!bs->used[c])
				continue;
			s3m_cell(bs, q, p, r, c, &cell);
			s3m_types(&cell);
			s3m_bass_cell(&cell, bs->dropped[c], bs->rule1x, &out[c]);
		}
		break;
	case TABBY_SONG_FORMAT_MO3:
		for (c = 0; c < bs->width; c++) {
			bass_cell(q, p, r, c, &out[c]);
			if (s3m_mo3)
				s3m_mo3_pan(&out[c], bs->rule1x);
			if (bs->dropped[c])
				out[c].note = out[c].instrument = 0;
		}
		if (ends)
			mo3_track_ends(bs, q, p, r, out);
		break;
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM:
		for (c = 0; c < bs->width; c++) {
			tabby_song_cell_get(q, p, r, c, &cell);
			if (bs->dropped[c])
				cell.note = cell.instrument = 0;
			if (bs->dropfx[c])
				continue;
			mod_bass_cell(bs->source == TABBY_SONG_FORMAT_MTM, &cell, &out[c]);
		}
		break;
	case TABBY_SONG_FORMAT_XM:
		/* the last pattern is the extra empty one */
		if (p + 1 >= bs->pattern_count)
			break;
		for (c = 0; c < bs->width; c++) {
			tabby_song_cell_get(q, p, r, c, &cell);
			if (bs->dropped[c]) {
				cell.note = TABBY_NOTE_NONE;
				cell.instrument = 0;
				cell.type[0] = TABBY_CMD_NONE;
			}
			xm_cell(&cell, &out[c]);
		}
		break;
	}
}
