/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The S3M importer (SPEC-load-s3m). Field names in comments are the ones
 * Scream Tracker 3's documentation uses. Every seek goes to a parapointer
 * times 16, and a seek past the end leaves the reader where it was, so a
 * damaged file reads on from wherever the previous read stopped. */

#include <string.h>

#include "song-internal.h"

struct s3m_header {
	uint8_t name[28];
	uint32_t ordnum, insnum, patnum, flags, cwtv, ffi;
	int gv, is, it, mv;          /* -1 past the end of the file */
	uint8_t uc, dp, reserved[8], special[2], settings[32];
};

static uint32_t le16(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return le16(p) | (le16(p + 2) << 16);
}

static int is_scrm(const void *data, size_t size)
{
	return size >= 48 && memcmp((const uint8_t *)data + 44, "SCRM", 4) == 0;
}

int tabby_probe_s3m(const void *data, size_t size)
{
	return is_scrm(data, size);
}

/* The header (2.1); the reader ends at the order list */
static void read_header(struct tabby_rd *rd, struct s3m_header *h)
{
	uint8_t b[16];

	tabby_rd_read(rd, h->name, 28);
	tabby_rd_read(rd, b, 4);
	tabby_rd_read(rd, b, 12);
	h->ordnum = le16(b);
	h->insnum = le16(b + 2);
	h->patnum = le16(b + 4);
	h->flags = le16(b + 6);
	h->cwtv = le16(b + 8);
	h->ffi = le16(b + 10);
	tabby_rd_read(rd, b, 4);
	/* GV, IS, IT and MV read one at a time: past the end each gives the
	 * end marker, taken as 255 (9, C1) */
	h->gv = tabby_rd_byte(rd);
	h->is = tabby_rd_byte(rd);
	h->it = tabby_rd_byte(rd);
	h->mv = tabby_rd_byte(rd);
	tabby_rd_read(rd, &h->uc, 1);
	tabby_rd_read(rd, &h->dp, 1);
	tabby_rd_read(rd, h->reserved, 8);
	tabby_rd_read(rd, h->special, 2);
	tabby_rd_read(rd, h->settings, 32);
}

static int adlib_setting(uint8_t s)
{
	const int t = s & 0x7F;

	return t >= 16 && t <= 24;
}

/* Song values and channel settings (2.2, 2.2.1); the pans are on 0..64
 * until the pan table has been read */
static int header_to_model(tabby_song_sequence *q, const struct s3m_header *h)
{
	struct tabby_song_settings *st = &q->settings;
	const int gv = h->gv < 0 ? 255 : h->gv, is = h->is < 0 ? 255 : h->is;
	const int it = h->it < 0 ? 255 : h->it, mv = h->mv < 0 ? 255 : h->mv;
	int i, adlib = 0, mix;
	size_t n;

	for (n = 0; n < 25 && h->name[n]; n++)
		;
	tabby_song_to_utf8(h->name, n, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	st->global_volume = (uint16_t)(gv * 2);
	st->speed = (uint8_t)(is == 0 ? 6 : is);
	st->tempo = (uint8_t)(it <= 32 ? 125 : it);
	st->raw_global_volume = (uint16_t)gv;
	st->raw_speed = (uint16_t)is;
	st->raw_tempo = (uint16_t)it;
	st->raw_mixing_volume = (uint8_t)mv;
	st->flags = TABBY_SONG_OLD_EFFECTS;
	if (!(mv & 0x80))
		st->flags |= TABBY_SONG_MONO;
	st->created[0] = h->cwtv;
	st->created_count = 1;
	st->pan_separation = 128;
	st->restart = 0;
	st->compat = TABBY_COMPAT_ALL;

	for (i = 0; i < 64; i++) {
		struct tabby_song_channel *c = &q->channels[i];

		c->volume = 64;
		c->raw_volume = 64;
		c->raw_pan = 0;
		if (i >= 32) {
			c->pan = 32;
			c->flags = TABBY_CHANNEL_MUTED;
			c->setting = 0;
			continue;
		}
		{
			const uint8_t s = h->settings[i];
			const int t = s & 0x7F;

			c->setting = s;
			c->flags = (s & 0x80) ? TABBY_CHANNEL_MUTED : 0;
			if (t < 8) {
				c->pan = 14;
			} else if (t < 16) {
				c->pan = 50;
			} else if (t <= 24) {
				c->pan = 32;
				adlib = 1;
			} else {
				c->pan = 32;
				c->flags |= TABBY_CHANNEL_MUTED;
			}
		}
	}

	mix = mv & 0x7F;
	if (adlib && h->cwtv >= 0x4000 && h->cwtv <= 0x4D32)
		mix = (int)((long)mix * 2274 / 4096);
	st->mixing_volume = (uint8_t)mix;

	/* the facts; the GUS word at 16 comes after the sample headers */
	q->facts[0] = (uint8_t)h->flags;
	q->facts[1] = (uint8_t)(h->flags >> 8);
	q->facts[2] = (uint8_t)h->ffi;
	q->facts[3] = (uint8_t)(h->ffi >> 8);
	q->facts[4] = h->uc;
	q->facts[5] = h->dp;
	q->facts[6] = h->special[0];
	q->facts[7] = h->special[1];
	memcpy(q->facts + 8, h->reserved, 8);
	q->facts[16] = q->facts[17] = 0;
	q->facts_len = 18;
	return 0;
}

unsigned tabby_s3m_gus(const tabby_song_sequence *q)
{
	if (q->profile.format != TABBY_SONG_FORMAT_S3M || q->facts_len < 18)
		return 0;
	return (unsigned)le16(q->facts + 16);
}

/* The default pan table (2.3), read where the reader stands */
static void pan_table(struct tabby_rd *rd, tabby_song_sequence *q, const struct s3m_header *h)
{
	int i;

	if (h->dp == 0xFC) {
		for (i = 0; i < 32; i++) {
			struct tabby_song_channel *c = &q->channels[i];
			const int r = tabby_rd_byte(rd);
			const int b = r < 0 ? 255 : r;

			if ((b & 0x20) && (!adlib_setting(c->setting) || h->cwtv > 0x1320))
				c->pan = (uint16_t)((b & 15) * 4 + 2);
			c->raw_pan = r < 0 ? 0 : (uint8_t)r;
		}
	}
	for (i = 0; i < 64; i++)
		q->channels[i].pan = (uint16_t)(q->channels[i].pan * 4);
}

/* ------------------------------------------------------------------------ */
/* Samples (5) */

static int blank25(const uint8_t *name)
{
	int i;

	for (i = 0; i < 25; i++)
		if (name[i] != 0 && name[i] != ' ')
			return 0;
	return 1;
}

static size_t until_nul(const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n && p[i]; i++)
		;
	return i;
}

/* Sample n's header (5.1). Only its first 73 bytes are read, through the
 * end of the 25 name bytes, so the reader ends at the header's start + 73.
 * Returns the data parapointer. */
static uint32_t read_sample_header(struct tabby_import *imp, uint32_t n, unsigned *gus)
{
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	uint8_t b[73];
	uint32_t memseg;

	tabby_rd_read(&imp->rd, b, sizeof(b));
	tabby_song_to_utf8(b + 1, until_nul(b + 1, 12), TABBY_SONG_CP437, 0, s->filename,
		sizeof(s->filename));
	tabby_song_to_utf8(b + 48, until_nul(b + 48, 25), TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = (uint8_t)blank25(b + 48);
	memseg = ((uint32_t)b[13] << 16) | b[14] | ((uint32_t)b[15] << 8);
	s->volume = (uint16_t)(b[28] * 4);
	s->raw_volume = b[28];
	s->tuning = TABBY_TUNING_HZ;
	s->c5speed = le32(b + 32);
	s->global_volume = 64;
	s->vib_type = TABBY_VIB_SINE;
	s->vib_rate = s->vib_depth = s->vib_speed = 0;
	s->flags = 0;
	s->origin = TABBY_SONG_FORMAT_S3M;
	*gus |= le16(b + 40);

	if (b[0] == 1) {
		s->length = le32(b + 16);
		s->loop_start = le32(b + 20);
		s->loop_end = le32(b + 24);
		if (b[31] & 1)
			s->flags |= TABBY_SAMPLE_LOOP;
		if (b[31] & 2)
			s->flags |= TABBY_SAMPLE_STEREO;
		if (b[31] & 4)
			s->flags |= TABBY_SAMPLE_16BIT;
	} else if (b[0] == 2) {
		memcpy(s->adlib, b + 16, 12);
		if (s->c5speed < 1000 || s->c5speed > 65535)
			s->c5speed = 8363;
		s->length = 0;
		s->loop_start = s->loop_end = 0;
		if (imp->structure_only) {
			s->flags |= TABBY_SAMPLE_ADLIB;
			s->length = 1;
		} else if (tabby_import_adlib_placeholder(imp, n) != 0) {
			return 0;
		}
	} else {
		s->length = 0;
		s->loop_start = s->loop_end = 0;
	}
	return memseg;
}

/* ------------------------------------------------------------------------ */
/* Patterns (4) */

static uint16_t stored_note(int b, int adlib, int ruleset)
{
	int v;

	if (b == 255)
		return TABBY_NOTE_NONE;
	if (b == 254)
		return adlib ? TABBY_NOTE_OFF : TABBY_NOTE_CUT;
	v = (b >> 4) * 12 + (b & 15) + 12;
	if (v >= 120)
		return ruleset == TABBY_SONG_RULES_IT ? TABBY_NOTE_FADE : TABBY_NOTE_IGNORED;
	return (uint16_t)(v + 1);
}

static void stored_volume(struct tabby_song_cell *c, int v)
{
	if (v == 255) {
		c->type[0] = TABBY_CMD_NONE;
		c->param[0] = 0;
	} else if (v <= 64) {
		c->type[0] = TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)v;
	} else if (v >= 128 && v <= 192) {
		c->type[0] = TABBY_CMD_IT_PAN;
		c->param[0] = (uint8_t)(v - 128);
	} else {
		c->type[0] = TABBY_CMD_S3M_VOLUME;
		c->param[0] = (uint8_t)v;
	}
}

static void stored_command(struct tabby_song_cell *c, int e, int p)
{
	c->param[1] = (uint8_t)p;
	if (e == 3)
		c->type[1] = TABBY_CMD_S3M_C;
	else if (e == 22)
		c->type[1] = TABBY_CMD_S3M_V;
	else if (e == 24)
		c->type[1] = TABBY_CMD_S3M_X;
	else if (e >= 1 && e <= 26)
		c->type[1] = (uint16_t)TABBY_CMD_IT_LETTER('A' + e - 1);
	else if (e == 28)
		c->type[1] = TABBY_CMD_IT_LETTER('Z');
	else
		c->type[1] = TABBY_CMD_NONE;
}

static int byte255(struct tabby_rd *rd)
{
	const int b = tabby_rd_byte(rd);

	return b < 0 ? 255 : b;
}

/* Pattern n at parapointer para (4.1) */
static void read_pattern(struct tabby_import *imp, uint32_t n, uint32_t para)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_cell *cells;
	uint64_t end;
	uint32_t row = 0, seen = 0;
	int doubled = 0;

	tabby_rd_seek(rd, (int64_t)para * 16);
	end = (uint64_t)para * 16 + tabby_rd_u16le(rd) + 2;
	/* an omitted pattern is still read, for the double-entry count */
	cells = tabby_import_pattern(imp, n, 64, 32);
	if (imp->nomem)
		return;
	while (row < 64 && rd->pos < end) {
		const int mask = tabby_rd_byte(rd);
		struct tabby_song_cell spare, *c;
		uint32_t ch;

		if (mask < 0) {
			q->warnings[TABBY_WARN_S3M_TRUNCATED]++;
			break;
		}
		if (mask == 0) {
			if (doubled)
				q->warnings[TABBY_WARN_S3M_DOUBLE_ENTRY]++;
			row++;
			seen = 0;
			doubled = 0;
			continue;
		}
		ch = (uint32_t)mask & 31;
		if (seen & (1u << ch))
			doubled = 1;
		seen |= 1u << ch;
		c = cells ? &cells[row * 32 + ch] : &spare;
		if (mask & 0x20) {
			const int note = byte255(rd);

			c->note = stored_note(note, adlib_setting(q->channels[ch].setting), imp->ruleset);
			c->instrument = (uint16_t)byte255(rd);
		}
		if (mask & 0x40)
			stored_volume(c, byte255(rd));
		if (mask & 0x80) {
			const int e = byte255(rd);

			stored_command(c, e, byte255(rd));
		}
	}
	if (doubled)
		q->warnings[TABBY_WARN_S3M_DOUBLE_ENTRY]++;
}

/* ------------------------------------------------------------------------ */
/* Edit history (7) */

static int history(struct tabby_import *imp, const struct s3m_header *h)
{
	tabby_song_sequence *q = imp->q;
	const uint32_t low = le16(h->reserved), timer = le32(h->reserved + 2);
	const uint32_t high = le16(h->reserved + 6);
	int add = 0;

	if (h->cwtv >= 0x3207 && h->cwtv <= 0x3217)
		add = timer != 0;
	else if (h->cwtv == 0x4FFF)
		/* Schism Tracker's date-based version: days from 2009-10-31, so
		 * 2024-11-24 is 5503 */
		add = ((high << 16) | low) >= 5503;
	else if (h->cwtv >= 0x5129)
		add = low != 0 && (((h->cwtv & 0xFFF) << 16) | low) >= 0x01320031u;
	if (!add)
		return 0;
	q->history = (struct tabby_song_history_entry *)tabby_import_try_alloc(&q->mem, sizeof(*q->history));
	if (!q->history)
		return tabby_import_omit(imp, TABBY_SONG_OMIT_HISTORY, 0, sizeof(*q->history));
	q->history_count = 1;
	q->history[0].date = 0;
	q->history[0].time = 0;
	q->history[0].run_time = timer;
	return 0;
}

/* ------------------------------------------------------------------------ */

int tabby_import_s3m(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct s3m_header h;
	uint16_t smppara[255], patpara[240];
	uint32_t memseg[255];
	uint32_t i, nsmp;
	unsigned gus = 0;

	if (!is_scrm(rd->d, rd->len))
		return TABBY_IMPORT_NOT_MINE;
	read_header(rd, &h);
	if (h.ordnum > 256 || h.patnum > 240)
		return TABBY_IMPORT_FORMAT;

	q->profile.format = TABBY_SONG_FORMAT_S3M;
	q->profile.codepage = TABBY_SONG_CP437;
	q->profile.s3m_rule = imp->ruleset == TABBY_SONG_RULES_BASS18 ? TABBY_SONG_S3MRULE_1X
		: TABBY_SONG_S3MRULE_20;
	q->profile.s3m_note = imp->ruleset == TABBY_SONG_RULES_IT ? TABBY_SONG_S3MNOTE_FADE
		: TABBY_SONG_S3MNOTE_IGNORED;
	header_to_model(q, &h);

	/* orders (3): missing bytes read as 0, entries past the length 255 */
	q->order_length = h.ordnum;
	tabby_rd_read(rd, q->orders, h.ordnum);

	/* parapointers; the sample table is read at its full length (1) */
	nsmp = h.insnum > 255 ? 255 : h.insnum;
	if (h.insnum > 255)
		q->warnings[TABBY_WARN_LIMIT_IGNORED] += h.insnum - 255;
	for (i = 0; i < h.insnum; i++) {
		const uint16_t v = (uint16_t)tabby_rd_u16le(rd);

		if (i < 255)
			smppara[i] = v;
	}
	for (i = 0; i < h.patnum; i++)
		patpara[i] = (uint16_t)tabby_rd_u16le(rd);
	pan_table(rd, q, &h);

	/* a partial import can leave out each pattern and sample's data, and the
	 * edit history (9) */
	if (tabby_import_reserve_omissions(imp, 1 + nsmp + h.patnum) != 0)
		return TABBY_IMPORT_NOMEM;
	if (tabby_import_samples(imp, nsmp) != 0 || tabby_import_instrument_slots(imp, 0) != 0
	    || tabby_import_pattern_slots(imp, 240) != 0)
		return TABBY_IMPORT_NOMEM;

	/* sample headers (5.1) */
	for (i = 0; i < nsmp; i++) {
		tabby_rd_seek(rd, (int64_t)smppara[i] * 16);
		memseg[i] = read_sample_header(imp, i + 1, &gus);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}
	q->facts[16] = (uint8_t)gus;
	q->facts[17] = (uint8_t)(gus >> 8);
	if (gus > 1)
		q->settings.mixing_volume = 48;

	/* sample data (5.3) */
	for (i = 0; i < nsmp; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i];
		struct tabby_sr_format f;

		if ((s->flags & TABBY_SAMPLE_ADLIB) || s->length == 0)
			continue;
		if (imp->structure_only)
			continue;
		tabby_rd_seek(rd, (int64_t)memseg[i] * 16);
		f.bits = (s->flags & TABBY_SAMPLE_16BIT) ? 16 : 8;
		f.layout = (s->flags & TABBY_SAMPLE_STEREO) ? TABBY_SR_STEREO_SPLIT : TABBY_SR_MONO;
		f.big_endian = 0;
		f.encoding = h.ffi == 1 ? TABBY_SR_SIGNED : TABBY_SR_UNSIGNED;
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}

	/* patterns (4) */
	q->settings.raw_pattern_count = (uint16_t)h.patnum;
	for (i = 0; i < h.patnum; i++) {
		if (patpara[i] == 0)
			continue;
		read_pattern(imp, i, patpara[i]);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}

	if (history(imp, &h) != 0)
		return TABBY_IMPORT_NOMEM;
	return imp->nomem ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}
