/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Composer 669 and UNIS 669 importer (SPEC-load-669). The model keeps
 * the commands as the file has them, one per cell. That they carry on over
 * the rows below, and each pattern's speed and break row, belong to the
 * IT-rules derivation in derive-it.c. */

#include <string.h>

#include "song-internal.h"

#define LISTS_AT     241   /* the tempo list, then the break list, 128 bytes each */
#define ROW_BYTES    (8 * 3)

/* The marks and the three counts (1), then the break row of every pattern
 * the file says it has: 255 makes an empty pattern, any other value above 63
 * isn't 669. A list cut short reads as zeros. */
int tabby_probe_669(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;
	uint32_t p;

	if (size < 113 || (memcmp(d, "if", 2) != 0 && memcmp(d, "JN", 2) != 0))
		return 0;
	if (d[110] > 64 || d[111] > 128 || d[112] > 127)
		return 0;
	for (p = 0; p < d[111]; p++) {
		const size_t at = LISTS_AT + 128 + p;

		if (at < size && d[at] > 63 && d[at] != 255)
			return 0;
	}
	return 1;
}

static int is_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* The message, three lines of 36 bytes, and the title, which is its first
 * line (2) */
static int read_text(struct tabby_import *imp)
{
	uint8_t field[108], text[3 * 37];
	size_t n = 0, from = 0, to = 0;
	int i;

	tabby_rd_read(&imp->rd, field, sizeof(field));
	for (i = 0; i < 3; i++)
		n += tabby_song_message_line(field + 36 * i, 36, text + n);
	while (to < 36 && to < n && text[to] != '\n' && text[to] != '\r')
		to++;
	while (from < to && is_space(text[from]))
		from++;
	while (to > from && is_space(text[to - 1]))
		to--;
	tabby_song_to_utf8(text + from, to - from < 25 ? to - from : 25, TABBY_SONG_CP437, 0,
		imp->q->settings.title, sizeof(imp->q->settings.title));
	return tabby_import_message(imp, text, n, TABBY_SONG_CP437);
}

/* One sample header (4). The format has no volume or tuning; every sample
 * plays at 60 of 64. */
static void read_sample_header(struct tabby_import *imp, struct tabby_song_sample *s)
{
	uint8_t name[13];

	tabby_rd_read(&imp->rd, name, sizeof(name));
	tabby_song_to_utf8(name, 13, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	tabby_song_to_utf8(name, 12, TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
	s->name_blank = tabby_song_name_blank(name, sizeof(name));
	s->length = tabby_rd_u32le(&imp->rd);
	s->loop_start = tabby_rd_u32le(&imp->rd);
	s->loop_end = tabby_rd_u32le(&imp->rd);
	if (s->loop_end > s->length)
		s->loop_end = 0;
	else
		s->flags = TABBY_SAMPLE_LOOP;
	s->volume = 240;
	s->raw_volume = 60;
}

/* One stored cell (5) */
static void make_cell(struct tabby_song_cell *c, const uint8_t *b)
{
	if (b[0] < 254) {
		c->note = (uint16_t)((b[0] >> 2) + 37);
		c->instrument = (uint16_t)((b[0] & 3) * 16 + (b[1] >> 4) + 1);
	}
	if (b[0] != 255) {
		c->type[0] = TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)((b[1] & 15) * 4);
	}
	if (b[2] != 255) {
		c->type[1] = (uint16_t)(TABBY_CMD_669_FX + (b[2] >> 4));
		c->param[1] = b[2] & 15;
	}
}

/* Pattern p. The file has 64 rows for each, whatever its break row is. In a
 * file cut short the seek past the ones that don't play can fail, and the
 * next pattern is then read from where this one's rows ended. */
static void read_pattern(struct tabby_import *imp, uint32_t p, uint32_t rows)
{
	uint8_t b[64 * ROW_BYTES];
	struct tabby_song_cell *cells = tabby_import_pattern(imp, p, rows, 8);
	uint32_t i;

	tabby_rd_read(&imp->rd, b, rows * ROW_BYTES);
	tabby_rd_seek_rel(&imp->rd, (64 - (int64_t)rows) * ROW_BYTES);
	for (i = 0; cells && i < rows * 8; i++)
		make_cell(&cells[i], b + 3 * i);
}

int tabby_import_669(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	const uint8_t *breaks = q->facts + 128;
	uint32_t samples, patterns, i;

	if (!tabby_probe_669(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	samples = rd->d[110];
	patterns = rd->d[111];

	q->profile.format = TABBY_SONG_FORMAT_669;
	q->profile.codepage = TABBY_SONG_CP437;

	/* a partial import can leave out the message, each pattern and each
	 * sample's data (8) */
	if (tabby_import_reserve_omissions(imp, 1 + patterns + samples) != 0
	    || tabby_import_samples(imp, samples) != 0 || tabby_import_pattern_slots(imp, 240) != 0)
		return TABBY_IMPORT_NOMEM;

	/* song values (2, 6) */
	tabby_rd_seek(rd, 2);
	if (read_text(imp) != 0)
		return TABBY_IMPORT_NOMEM;
	st->restart = rd->d[112];
	st->speed = 4;
	st->tempo = 78;
	st->flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_LINEAR;
	st->pan_separation = 64;
	st->raw_pattern_count = (uint16_t)patterns;
	tabby_import_repeat_raw(q);
	tabby_import_alternate_pans(q, 8);

	/* orders (3), then the tempo and break lists, which are the facts */
	tabby_rd_seek(rd, 113);
	tabby_rd_read(rd, q->orders, 128);
	q->order_length = 128;
	tabby_rd_read(rd, q->facts, 256);
	q->facts_len = 256;

	for (i = 0; i < samples; i++)
		read_sample_header(imp, &imp->bank->samples[i]);
	for (i = 0; i < patterns; i++) {
		read_pattern(imp, i, breaks[i] == 255 ? 0 : breaks[i] + 1u);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}
	for (i = 0; i < samples && !imp->structure_only; i++) {
		static const struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_UNSIGNED };

		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}
	return TABBY_IMPORT_OK;
}
