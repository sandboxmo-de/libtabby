/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Farandole Composer importer (SPEC-load-far). A pattern's length comes
 * from its size in bytes, and a byte in front of it says where the song
 * leaves it. That break goes into a 17th channel, since the file's 16 can
 * all have commands of their own. */

#include <string.h>

#include "song-internal.h"

#define CHANNELS 16
#define PATTERNS 240       /* later ones are skipped */
#define ROW      (CHANNELS * 4)

int tabby_probe_far(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;

	return size >= 98 && memcmp(d, "FAR\xFE", 4) == 0 && memcmp(d + 44, "\r\n\x1A", 3) == 0;
}

/* One stored cell (3). Returns 1 when there's something in it. */
static int make_cell(struct tabby_song_cell *c, const uint8_t *b)
{
	memset(c, 0, sizeof(*c));
	if (b[0] >= 1 && b[0] <= 84) {
		c->note = (uint16_t)(b[0] + 36);
		c->instrument = (uint8_t)(b[1] + 1);
	}
	if (b[2]) {
		c->type[0] = TABBY_CMD_FAR_VOLUME;
		c->param[0] = b[2];
	}
	if (b[3]) {
		c->type[1] = (uint16_t)(TABBY_CMD_FAR_FX + (b[3] >> 4));
		c->param[1] = b[3] & 15;
	}
	return c->note || b[2] || b[3];
}

/* Cell k of a pattern whose cells are the n bytes at d. What the file cuts off is 0. */
static int cell_at(const uint8_t *d, size_t n, size_t k, struct tabby_song_cell *c)
{
	uint8_t b[4] = { 0, 0, 0, 0 };

	if (4 * k < n)
		memcpy(b, d + 4 * k, n - 4 * k < 4 ? n - 4 * k : 4);
	return make_cell(c, b);
}

/* The pattern of size bytes at the reader's position (3) */
static void read_pattern(struct tabby_import *imp, uint32_t p, uint32_t size)
{
	struct tabby_rd *rd = &imp->rd;
	const uint32_t rows = (size - 2) / ROW, leave = (uint32_t)(tabby_rd_byte(rd) & 255);
	const int ends = !rd->end && leave != 0 && leave + 2 < rows;
	struct tabby_song_cell *cells, c;
	const uint8_t *d;
	uint32_t width = 0, r;
	size_t n, k;

	tabby_rd_skip(rd, 1);
	d = rd->d + rd->pos;
	n = rd->end ? 0 : (size_t)(rd->len - rd->pos);
	if (n > (size_t)rows * ROW)
		n = (size_t)rows * ROW;
	for (k = 0; 4 * k < n; k++)
		if (k % CHANNELS >= width && cell_at(d, n, k, &c))
			width = (uint32_t)(k % CHANNELS) + 1;
	if (ends)
		width = CHANNELS + 1;
	cells = tabby_import_pattern(imp, p, rows, width);
	if (cells) {
		for (k = 0; 4 * k < n; k++)
			if (k % CHANNELS < width) {
				r = (uint32_t)(k / CHANNELS);
				cell_at(d, n, k, &cells[(size_t)r * width + k % CHANNELS]);
			}
		if (ends)
			cells[(size_t)(leave + 1) * width + CHANNELS].type[1] = TABBY_CMD_IT_LETTER('C');
	}
	tabby_rd_skip(rd, size - 2);
}

/* One sample header (4). 0 when the file doesn't hold all of it. */
static int read_sample_header(struct tabby_import *imp, struct tabby_song_sample *s)
{
	uint8_t name[32], b[2];
	struct tabby_rd *rd = &imp->rd;
	uint32_t length, start, end;

	if (rd->end || !tabby_rd_avail(rd, 48))
		return 0;
	tabby_rd_read(rd, name, sizeof(name));
	length = tabby_rd_u32le(rd);
	tabby_rd_read(rd, b, 2);
	start = tabby_rd_u32le(rd);
	end = tabby_rd_u32le(rd);
	s->raw_volume = b[1];
	tabby_rd_read(rd, b, 2);

	tabby_song_to_utf8(name, 25, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(name, sizeof(name));
	/* 16 is IT's full volume here, so most files' samples are above it */
	s->volume = (uint16_t)(s->raw_volume * 16);
	s->c5speed = 16726;
	if (b[0] & 1) {
		s->flags |= TABBY_SAMPLE_16BIT;
		length /= 2;
		start /= 2;
		end /= 2;
	}
	s->length = length;
	s->loop_start = start;
	s->loop_end = end;
	if ((b[1] & 8) && end > start)
		s->flags |= TABBY_SAMPLE_LOOP;
	return 1;
}

int tabby_import_far(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	uint8_t h[98], counts[3], sizes[512], used[8];
	uint32_t message, patterns = 0, samples = 0, i;
	int64_t gap;

	if (!tabby_probe_far(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	tabby_rd_read(rd, h, sizeof(h));
	message = h[96] | (uint32_t)h[97] << 8;

	q->profile.format = TABBY_SONG_FORMAT_FAR;
	q->profile.codepage = TABBY_SONG_CP437;

	/* song values and channels (2, 5) */
	tabby_song_to_utf8(h + 4, 25, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	/* at speed 0 the song would never leave its first row */
	st->speed = h[75] ? h[75] : 1;
	st->tempo = 80;
	tabby_import_repeat_raw(q);
	st->raw_speed = h[75];
	for (i = 0; i < CHANNELS; i++) {
		struct tabby_song_channel *c = &q->channels[i];

		c->raw_pan = h[76 + i];
		c->pan = (uint16_t)(4 * ((17 * (c->raw_pan & 15) + 2) >> 2));
		c->flags = h[50 + i] ? 0 : TABBY_CHANNEL_MUTED;
	}
	for (; i < TABBY_SONG_CHANNELS; i++)
		q->channels[i].flags = TABBY_CHANNEL_MUTED;

	/* a partial import can leave out the message, each pattern and each
	 * sample's data (7) */
	if (tabby_import_reserve_omissions(imp, 1 + PATTERNS + 64) != 0
	    || tabby_import_pattern_slots(imp, PATTERNS) != 0
	    || tabby_import_message_lines(imp, message, 132) != 0)
		return TABBY_IMPORT_NOMEM;
	tabby_rd_read(rd, q->orders, 256);
	tabby_rd_read(rd, counts, sizeof(counts));
	q->order_length = counts[1];
	memset(q->orders + q->order_length, 255, sizeof(q->orders) - q->order_length);
	st->restart = counts[2];
	tabby_rd_read(rd, sizes, sizeof(sizes));

	/* the header says where the patterns start (2) */
	gap = (int64_t)(h[47] | (uint32_t)h[48] << 8) - (869 + (int64_t)message);
	tabby_rd_seek_rel(rd, gap);
	for (i = 0; i < 256; i++) {
		const uint32_t size = sizes[2 * i] | (uint32_t)sizes[2 * i + 1] << 8;

		if (i >= PATTERNS || size < ROW + 2) {
			tabby_rd_skip(rd, size);
			continue;
		}
		read_pattern(imp, i, size);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
		patterns = i + 1;
	}
	st->raw_pattern_count = (uint16_t)patterns;

	/* samples (4) */
	tabby_rd_read(rd, used, sizeof(used));
	for (i = 0; i < 64; i++)
		if (used[i / 8] >> (i % 8) & 1)
			samples = i + 1;
	if (tabby_import_samples(imp, samples) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 0; i < samples; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i];
		struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };

		if (!(used[i / 8] >> (i % 8) & 1))
			continue;
		if (!read_sample_header(imp, s))
			break;
		if (s->flags & TABBY_SAMPLE_16BIT)
			f.bits = 16;
		if (imp->structure_only)
			tabby_import_sample_pass(imp, (int64_t)s->length * (f.bits / 8));
		else if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}
	return TABBY_IMPORT_OK;
}
