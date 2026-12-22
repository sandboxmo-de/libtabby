/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Oktalyzer importer (SPEC-load-okt). An OKT file is a run of chunks in
 * any order, with big-endian words. The patterns and the sample data need
 * the other chunks, so the importer walks the file once to find those, and
 * again for each of the two. */

#include <string.h>

#include "song-internal.h"

#define PATTERNS 240

static const uint8_t mark[8] = { 'O', 'K', 'T', 'A', 'S', 'O', 'N', 'G' };

int tabby_probe_okt(const void *data, size_t size)
{
	return size >= 8 && memcmp(data, mark, 8) == 0;
}

/* ------------------------------------------------------------------------ */
/* Chunks (2) */

struct chunk {
	uint8_t tag[4];
	uint64_t at;      /* of its content; 0 for a chunk the file doesn't have */
	uint32_t size;    /* as its header says, which can be more than there is */
};

static uint32_t be16(const uint8_t *p)
{
	return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
	return be16(p) << 16 | be16(p + 2);
}

/* The chunk after c, or the first one when c is zeroed. 0 at the end of the
 * file, and after a chunk that goes past it. */
static int next_chunk(const struct tabby_rd *rd, struct chunk *c)
{
	const uint64_t at = c->at ? c->at + c->size : 8;

	if (at > rd->len || rd->len - at < 8)
		return 0;
	memcpy(c->tag, rd->d + at, 4);
	c->size = be32(rd->d + at + 4);
	c->at = at + 8;
	return 1;
}

static int is_tag(const struct chunk *c, const char *tag)
{
	return memcmp(c->tag, tag, 4) == 0;
}

/* n bytes at offset at, zeros where the file has none */
static void bytes_at(const struct tabby_rd *rd, uint64_t at, uint8_t *out, size_t n)
{
	const uint64_t left = at < rd->len ? rd->len - at : 0;

	memset(out, 0, n);
	if (left)
		memcpy(out, rd->d + at, left < n ? (size_t)left : n);
}

static uint32_t word_at(const struct tabby_rd *rd, uint64_t at)
{
	uint8_t b[2];

	bytes_at(rd, at, b, 2);
	return be16(b);
}

/* One byte, or -1 past the end of the file */
static int byte_at(const struct tabby_rd *rd, uint64_t at)
{
	return at < rd->len ? rd->d[at] : -1;
}

/* ------------------------------------------------------------------------ */

/* The channels (3): one or two for each of the Amiga's four, which sit left,
 * right, right, left. The four flags, as 0 or 1, are the first facts. A
 * flag's second byte is only read after a first byte of 0. */
static uint32_t read_channels(const struct tabby_rd *rd, const struct chunk *c, tabby_song_sequence *q)
{
	uint64_t at = c->at;
	uint32_t n = 0, i;

	for (i = 0; i < 4; i++) {
		int pair = byte_at(rd, at++) != 0, k;

		if (!pair)
			pair = byte_at(rd, at++) != 0;
		q->facts[i] = (uint8_t)pair;
		for (k = 0; k <= pair; k++)
			q->channels[n++].pan = i == 1 || i == 2 ? 256 : 0;
	}
	for (i = n; i < TABBY_SONG_CHANNELS; i++)
		q->channels[i].flags = TABBY_CHANNEL_MUTED;
	return n;
}

/* One sample record (4); its mode word goes into the facts too */
static void read_sample_header(const struct tabby_rd *rd, uint64_t at, struct tabby_song_sample *s, uint8_t *mode)
{
	uint8_t b[32];
	uint32_t start, count;

	bytes_at(rd, at, b, sizeof(b));
	tabby_song_to_utf8(b, 20, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(b, 20);
	s->length = be32(b + 20) & ~1u;
	/* Oktalyzer's loop ends with a release command, which makes it a sustain
	 * loop. The test compares words with bytes, as the reference does. */
	start = be16(b + 24);
	count = be16(b + 26);
	if (count > 2 && start + count < s->length) {
		s->flags = TABBY_SAMPLE_SUSTAIN;
		s->sustain_start = 2 * start;
		s->sustain_end = 2 * (start + count);
	}
	s->raw_volume = b[29];
	s->volume = (uint16_t)((be16(b + 28) < 64 ? be16(b + 28) : 64) * 4);
	s->c5speed = 8287;
	mode[0] = b[30];
	mode[1] = b[31];
}

/* One stored cell (5) from its bytes, -1 past the end of the file. Returns 0
 * for one cut off before its effect, which is the last. */
static int make_cell(struct tabby_song_cell *c, const int b[4])
{
	const int note = b[0] < 0 ? 255 : b[0];

	if (note >= 1 && note <= 36) {
		c->note = (uint16_t)(note + 48);
		c->instrument = (uint16_t)((b[1] + 1) & 255);
	} else if (note) {
		c->note = note <= 120 ? (uint16_t)note : note == 254 ? TABBY_NOTE_CUT : note == 255 ? TABBY_NOTE_OFF
			: TABBY_NOTE_FADE;
	}
	if (b[2] < 0) {
		c->param[1] = 255;
		return 0;
	}
	if (b[2] || b[3]) {
		c->type[1] = (uint16_t)(TABBY_CMD_OKT_FX + b[2]);
		c->param[1] = (uint8_t)b[3];
	}
	return 1;
}

/* Pattern p. A chunk without content is an empty pattern. */
static void read_pattern(struct tabby_import *imp, uint32_t p, const struct chunk *c, uint32_t channels)
{
	const struct tabby_rd *rd = &imp->rd;
	uint32_t rows = c->size ? word_at(rd, c->at) : 64, i;
	struct tabby_song_cell *cells;
	int whole = 1;

	rows = rows < 1 ? 1 : rows > 200 ? 200 : rows;
	cells = tabby_import_pattern(imp, p, rows, channels);
	for (i = 0; cells && c->size && whole && i < rows * channels; i++) {
		int b[4], k;

		for (k = 0; k < 4; k++)
			b[k] = byte_at(rd, c->at + 2 + 4 * (uint64_t)i + k);
		whole = make_cell(&cells[i], b);
	}
}

/* The SBOD chunks with content belong, in order, to the samples that have a
 * length. A sample without a chunk loses it. */
static int read_sample_data(struct tabby_import *imp)
{
	struct chunk c;
	uint32_t i;

	memset(&c, 0, sizeof(c));
	for (i = 0; i < imp->bank->count; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i];
		const uint8_t *mode = imp->q->facts + 4 + 2 * i;
		struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };
		int found = 0;

		if (s->length == 0)
			continue;
		while (!found && next_chunk(&imp->rd, &c))
			found = is_tag(&c, "SBOD") && c.size != 0;
		if (!found) {
			s->length = 0;
			continue;
		}
		if (s->length > c.size)
			s->length = c.size;
		if (be16(mode) == 0 || be16(mode) == 2)
			f.encoding = TABBY_SR_7BIT;
		tabby_rd_seek(&imp->rd, (int64_t)c.at);
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return -1;
	}
	return 0;
}

int tabby_import_okt(struct tabby_import *imp)
{
	static const char tags[5][5] = { "CMOD", "SAMP", "SPEE", "PLEN", "PATT" };
	enum { CMOD, SAMP, SPEE, PLEN, PATT };
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	struct chunk c, one[5];    /* the first chunk of each kind counts */
	uint32_t samples, patterns = 0, channels, orders, speed, i;

	if (!tabby_probe_okt(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	memset(&c, 0, sizeof(c));
	memset(one, 0, sizeof(one));
	while (next_chunk(rd, &c)) {
		patterns += is_tag(&c, "PBOD");
		for (i = 0; i < 5; i++)
			if (is_tag(&c, tags[i]) && !one[i].at)
				one[i] = c;
	}
	if (!one[CMOD].at || !one[SPEE].at)
		return TABBY_IMPORT_FORMAT;
	samples = one[SAMP].size / 32;
	if (samples > 255) {
		q->warnings[TABBY_WARN_LIMIT_IGNORED] += samples - 255;
		samples = 255;
	}
	if (patterns > PATTERNS) {
		q->warnings[TABBY_WARN_LIMIT_IGNORED] += patterns - PATTERNS;
		patterns = PATTERNS;
	}

	q->profile.format = TABBY_SONG_FORMAT_OKT;
	q->profile.codepage = TABBY_SONG_CP437;

	/* song values (2, 6) */
	speed = word_at(rd, one[SPEE].at);
	st->speed = (uint8_t)(speed < 1 ? 1 : speed > 255 ? 255 : speed);
	st->pan_separation = 64;
	st->raw_pattern_count = (uint16_t)patterns;
	tabby_import_repeat_raw(q);
	channels = read_channels(rd, &one[CMOD], q);
	q->facts_len = 4 + 2 * samples;

	/* the orders PATT has, as many as PLEN says */
	orders = one[PLEN].at ? word_at(rd, one[PLEN].at) : 0;
	q->order_length = orders < 256 ? orders : 256;
	for (i = 0; i < q->order_length && i < one[PATT].size && byte_at(rd, one[PATT].at + i) >= 0; i++)
		q->orders[i] = rd->d[one[PATT].at + i];

	/* a partial import can leave out each pattern and each sample's data (8) */
	if (tabby_import_reserve_omissions(imp, patterns + samples) != 0
	    || tabby_import_samples(imp, samples) != 0 || tabby_import_pattern_slots(imp, PATTERNS) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 0; i < samples; i++)
		read_sample_header(rd, one[SAMP].at + 32 * (uint64_t)i, &imp->bank->samples[i], q->facts + 4 + 2 * i);
	memset(&c, 0, sizeof(c));
	for (i = 0; i < patterns && next_chunk(rd, &c);) {
		if (!is_tag(&c, "PBOD"))
			continue;
		read_pattern(imp, i++, &c, channels);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}
	if (!imp->structure_only && read_sample_data(imp) != 0)
		return TABBY_IMPORT_NOMEM;
	return TABBY_IMPORT_OK;
}
