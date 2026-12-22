/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The MultiTracker importer (SPEC-load-mtm). A pattern is a list of tracks,
 * each of 64 rows for one channel, that other patterns can use too. The model
 * gets the patterns written out.
 *
 * The BASS rule sets read some of it another way (8.1): a pattern always has
 * 64 rows, a track that isn't in the file is empty where the IT rules refuse
 * the file, and 1.8 takes a last order past the list's end at its word. */

#include <math.h>
#include <string.h>

#include "song-internal.h"

#define TRACK_BYTES (64 * 3)
#define TEXT_LIMIT  8000
#define PATTERNS    240    /* the IT rules skip the track lists of later ones */

int tabby_probe_mtm(const void *data, size_t size)
{
	return size >= 3 && memcmp(data, "MTM", 3) == 0;
}

/* Moves past n bytes as reading them would: at the end of the file the end
 * flag goes up and stays up */
static void skip(struct tabby_rd *rd, uint64_t n)
{
	if (rd->end)
		return;
	if (tabby_rd_avail(rd, n)) {
		tabby_rd_seek_rel(rd, (int64_t)n);
	} else {
		tabby_rd_seek_end(rd, 0);
		tabby_rd_byte(rd);
	}
}

/* One sample header (3). Returns 1 when BASS and the IT rules disagree on its
 * loop. */
static int read_sample_header(struct tabby_import *imp, struct tabby_song_sample *s)
{
	uint8_t name[22], b[3];
	uint32_t start, end, cut;
	int ours, theirs;

	tabby_rd_read(&imp->rd, name, sizeof(name));
	tabby_song_to_utf8(name, sizeof(name), TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(name, sizeof(name));
	s->length = tabby_rd_u32le(&imp->rd);
	start = tabby_rd_u32le(&imp->rd);
	end = tabby_rd_u32le(&imp->rd);
	tabby_rd_read(&imp->rd, b, sizeof(b));
	ours = (uint32_t)(end - start) > 2;
	if (b[2] & 1) {
		s->flags |= TABBY_SAMPLE_16BIT;
		s->length /= 2;
		start /= 2;
		end /= 2;
	}
	/* BASS cuts the loop to the sample first. Then any loop with a point in it
	 * counts, except one of only the sample's first two. */
	cut = end < s->length ? end : s->length;
	theirs = cut > start && !(start == 0 && cut < 3);
	if (imp->ruleset != TABBY_SONG_RULES_IT)
		end = cut;
	if (imp->ruleset != TABBY_SONG_RULES_IT ? theirs : ours) {
		s->flags |= TABBY_SAMPLE_LOOP;
		s->loop_start = start;
		s->loop_end = end;
	}
	s->tuning = TABBY_TUNING_MOD;
	s->mod_alt = TABBY_FINETUNE_MTM;
	s->mod_finetune = b[0];
	s->c5speed = (uint32_t)(8363.0 * pow(2.0, 16.0 * (double)(int8_t)b[0] / 1536.0));
	s->volume = (uint16_t)(b[1] * 4);
	s->raw_volume = b[1];
	return theirs != (ours && cut > start);
}

/* One stored cell (5) */
static void make_cell(struct tabby_song_cell *c, const uint8_t *b)
{
	if (b[0] >> 2)
		c->note = (uint16_t)((b[0] >> 2) + 37);
	c->instrument = (uint16_t)((b[0] & 3) * 16 + (b[1] >> 4));
	if ((b[1] & 15) || b[2]) {
		c->type[1] = (uint16_t)(TABBY_CMD_MOD_FX + (b[1] & 15));
		c->param[1] = b[2];
	}
}

/* Pattern p from the track number of each of its 32 channels, 0 for none.
 * The tracks start at offset tracks; what the file cuts off reads as zeros.
 * Rows past used stay empty. */
static void make_pattern(struct tabby_import *imp, uint32_t p, const uint32_t list[32], uint64_t tracks,
	uint32_t rows, uint32_t used)
{
	const struct tabby_rd *rd = &imp->rd;
	struct tabby_song_cell *cells;
	uint32_t width = 32, c, r;

	while (width > 0 && list[width - 1] == 0)
		width--;
	cells = tabby_import_pattern(imp, p, rows, width);
	if (!cells)
		return;
	for (c = 0; c < width; c++) {
		const uint64_t at = tracks + (uint64_t)(list[c] - 1) * TRACK_BYTES;

		for (r = 0; list[c] && r < used && at + 3 * r < rd->len; r++) {
			const uint64_t left = rd->len - (at + 3 * r);
			uint8_t b[3] = { 0, 0, 0 };

			memcpy(b, rd->d + at + 3 * r, left < 3 ? (size_t)left : 3);
			make_cell(&cells[r * width + c], b);
		}
	}
}

/* The comment, n bytes in lines of 40 (6). It stops before a line that could
 * make it 8000 bytes, by the line's width before anything is cut from it. */
static int read_comment(struct tabby_import *imp, uint32_t n)
{
	uint8_t text[TEXT_LIMIT];
	size_t len = 0;

	while (n > 0) {
		uint8_t field[40];
		const uint32_t part = n < 40 ? n : 40;

		if (len + part + 1 >= TEXT_LIMIT)
			break;
		tabby_rd_read(&imp->rd, field, part);
		n -= part;
		len += tabby_song_message_line(field, part, text + len);
	}
	skip(&imp->rd, n);
	return len ? tabby_import_message(imp, text, len, TABBY_SONG_CP437) : 0;
}

int tabby_import_mtm(struct tabby_import *imp)
{
	int bass, differs = 0;
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	uint8_t h[34];
	uint32_t tracks, patterns, slots, orders, comment, samples, beats, i, k;
	uint64_t tracks_at;

	if (!tabby_probe_mtm(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	if (tabby_rd_read(rd, h, sizeof(h)) != sizeof(h))
		return TABBY_IMPORT_FORMAT;
	tracks = h[24] | (uint32_t)h[25] << 8;
	patterns = h[26] + 1u;
	orders = h[27] + 1u;
	comment = h[28] | (uint32_t)h[29] << 8;
	samples = h[30];
	beats = h[32] < 64 ? h[32] : 64;
	/* 2.0 doesn't load a file with a last order past the 128 there are */
	if (imp->ruleset == TABBY_SONG_RULES_BASS20 && orders > 128)
		imp->ruleset = TABBY_SONG_RULES_IT;
	bass = imp->ruleset != TABBY_SONG_RULES_IT;
	slots = bass ? 256 : PATTERNS;

	q->profile.format = TABBY_SONG_FORMAT_MTM;
	q->profile.codepage = TABBY_SONG_CP437;

	/* song values (2, 7) */
	tabby_song_to_utf8(h + 4, 20, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	st->created[0] = h[3];
	st->created_count = 1;
	st->channel_count = h[33];
	st->raw_song_length = (uint16_t)orders;
	st->raw_pattern_count = (uint16_t)patterns;
	st->flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	tabby_import_repeat_raw(q);
	q->mtm_rows = (uint8_t)beats;
	for (i = 0; i < TABBY_SONG_CHANNELS; i++) {
		struct tabby_song_channel *c = &q->channels[i];

		if (i < 32) {
			/* a pan the file cuts off reads as 15 */
			c->raw_pan = (uint8_t)(tabby_rd_byte(rd) & 15);
			c->pan = (uint16_t)(4 * ((17 * c->raw_pan + 2) >> 2));
		}
		c->flags = i >= h[33] ? TABBY_CHANNEL_MUTED : 0;
	}

	/* a partial import can leave out the comment, each pattern and each
	 * sample's data (11) */
	if (tabby_import_reserve_omissions(imp, 1 + patterns + samples) != 0
	    || tabby_import_samples(imp, samples) != 0 || tabby_import_pattern_slots(imp, slots) != 0)
		return TABBY_IMPORT_NOMEM;

	for (i = 0; i < samples; i++)
		differs |= read_sample_header(imp, &imp->bank->samples[i]);

	/* orders (4): 128 bytes, of which the first ones count. The IT rules count
	 * modulo 256 and stop at 128. To 1.8 the ones past 128 are 0. */
	memset(q->orders, 0, sizeof(q->orders));
	tabby_rd_read(rd, q->orders, 128);
	q->order_length = bass ? orders : (orders & 255) < 128 ? orders & 255 : 128;
	memset(q->orders + q->order_length, 255, sizeof(q->orders) - q->order_length);

	/* tracks and patterns (5) */
	tracks_at = rd->pos;
	skip(rd, (uint64_t)tracks * TRACK_BYTES);
	for (i = 0; i < patterns; i++) {
		uint32_t list[32];

		for (k = 0; k < 32; k++)
			list[k] = tabby_rd_u16le(rd);
		if (i >= slots)
			continue;
		for (k = 0; k < 32; k++)
			if (list[k] > tracks) {
				if (!bass)
					return TABBY_IMPORT_FORMAT;
				differs = 1;
				list[k] = 0;
			}
		if (bass)
			make_pattern(imp, i, list, tracks_at, 64, 64);
		else
			make_pattern(imp, i, list, tracks_at, beats < 32 ? 32 : beats, beats);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}

	differs |= beats < 64 || patterns > PATTERNS || orders > 128;
	q->profile.mtm_walk = !bass ? TABBY_SONG_WALK_SCHISM
		: differs ? TABBY_SONG_WALK_BASS_DIFFERS : TABBY_SONG_WALK_BASS_SAME;

	if (read_comment(imp, comment) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 0; i < samples && !imp->structure_only; i++) {
		struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_UNSIGNED };

		if (imp->bank->samples[i].flags & TABBY_SAMPLE_16BIT)
			f.bits = 16;
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}
	return TABBY_IMPORT_OK;
}
