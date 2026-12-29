/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The UltraTracker importer (SPEC-load-ult). A cell has two commands, which
 * the model keeps as the file has them. How they share IT's volume and
 * effect columns belongs to the IT-rules derivation in derive-it.c. */

#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

#define MARK "MAS_UTrack_V00"

int tabby_probe_ult(const void *data, size_t size)
{
	return size >= 14 && memcmp(data, MARK, 14) == 0;
}

/* One sample record (3), of 64 bytes or 66 */
static void read_sample_header(struct tabby_import *imp, struct tabby_song_sample *s, int version)
{
	struct tabby_rd *rd = &imp->rd;
	uint8_t name[32], file[12], b[2];
	uint32_t loop_start, loop_end, start, end, rate = 16726;
	int finetune;

	tabby_rd_read(rd, name, sizeof(name));
	tabby_rd_read(rd, file, sizeof(file));
	loop_start = tabby_rd_u32le(rd);
	loop_end = tabby_rd_u32le(rd);
	start = tabby_rd_u32le(rd);
	end = tabby_rd_u32le(rd);
	tabby_rd_read(rd, b, 2);
	if (version >= 4)
		rate = (2 * tabby_rd_u16le(rd)) & 0xFFFF;
	finetune = (int16_t)(uint16_t)tabby_rd_u16le(rd);

	tabby_song_to_utf8(name, 31, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	tabby_song_to_utf8(file, sizeof(file), TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
	s->name_blank = tabby_song_name_blank(name, sizeof(name));
	if (end <= start)
		return;    /* an empty one keeps its names and nothing else */
	s->length = end - start;
	s->loop_start = loop_start;
	s->loop_end = loop_end;
	if (b[1] & 4) {
		s->flags |= TABBY_SAMPLE_16BIT;
		s->loop_start /= 2;
		s->loop_end /= 2;
	}
	if (b[1] & 8)
		s->flags |= TABBY_SAMPLE_LOOP;
	if (b[1] & 16)
		s->flags |= TABBY_SAMPLE_PINGPONG;
	/* UltraTracker's volumes go to 255, where the model's 256 is IT's 64 */
	s->volume = s->raw_volume = b[0];
	s->c5speed = finetune ? (uint32_t)((double)rate * sb_f64_exp2((double)finetune / 393216.0)) : rate;
}

/* One stored cell (4) from an event's five bytes */
static void make_cell(struct tabby_song_cell *c, const uint8_t *b)
{
	int i;

	memset(c, 0, sizeof(*c));
	if (b[0] >= 1 && b[0] <= 96)
		c->note = (uint16_t)(b[0] + 24);
	c->instrument = b[1];
	for (i = 0; i < 2; i++) {
		const int e = i ? b[2] >> 4 : b[2] & 15;

		if (e || b[3 + i]) {
			c->type[i] = (uint16_t)(TABBY_CMD_ULT_FX + e);
			c->param[i] = b[3 + i];
		}
	}
}

/* The events (4), channel by channel. The first one that the file doesn't
 * hold in full ends them all, and the rest of the song stays empty. */
static void read_events(struct tabby_import *imp, uint32_t channels, uint32_t patterns)
{
	struct tabby_rd *rd = &imp->rd;
	uint32_t c, p, r;

	for (c = 0; c < channels; c++)
		for (p = 0; p < patterns; p++) {
			struct tabby_song_pattern *pat = &imp->q->patterns[p];

			for (r = 0; r < 64;) {
				struct tabby_song_cell cell;
				uint8_t b[5];
				uint32_t n = 1;

				tabby_rd_read(rd, b, 1);
				if (b[0] == 0xFC) {
					n = (uint32_t)(tabby_rd_byte(rd) & 255);
					tabby_rd_read(rd, b, 1);
				}
				if (tabby_rd_read(rd, b + 1, 4) != 4)
					return;
				make_cell(&cell, b);
				for (; n > 0 && r < 64; n--, r++)
					if (pat->cells)
						pat->cells[r * channels + c] = cell;
			}
		}
}

int tabby_import_ult(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	uint8_t title[32], counts[2];
	uint32_t lines, samples, channels, patterns, i;
	int version;

	if (!tabby_probe_ult(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	tabby_rd_seek(rd, 14);
	version = tabby_rd_byte(rd) - '0';
	if (version < 1 || version > 4)
		return TABBY_IMPORT_FORMAT;

	/* the counts come after the parts whose size they follow, so find them
	 * before anything is allocated */
	tabby_rd_skip(rd, 32);
	lines = (uint32_t)(tabby_rd_byte(rd) & 255);
	tabby_rd_skip(rd, 32 * lines);
	samples = (uint32_t)(tabby_rd_byte(rd) & 255);
	tabby_rd_skip(rd, (version >= 4 ? 66 : 64) * samples + 256);
	if (tabby_rd_read(rd, counts, 2) != 2)
		return TABBY_IMPORT_FORMAT;
	channels = counts[0] + 1u;
	patterns = counts[1] + 1u;
	if (channels > 32 || patterns > 240)
		return TABBY_IMPORT_FORMAT;

	q->profile.format = TABBY_SONG_FORMAT_ULT;
	q->profile.codepage = TABBY_SONG_CP437;

	/* a partial import can leave out the message, each pattern and each
	 * sample's data (7) */
	if (tabby_import_reserve_omissions(imp, 1 + patterns + samples) != 0
	    || tabby_import_samples(imp, samples) != 0 || tabby_import_pattern_slots(imp, 240) != 0)
		return TABBY_IMPORT_NOMEM;

	/* song values (2, 5) */
	tabby_rd_seek(rd, 15);
	tabby_rd_read(rd, title, sizeof(title));
	tabby_song_to_utf8(title, 25, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	st->flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	st->raw_pattern_count = (uint16_t)patterns;
	tabby_import_repeat_raw(q);
	q->facts[0] = (uint8_t)version;
	q->facts_len = 1;
	tabby_rd_skip(rd, 1);
	if (tabby_import_message_lines(imp, 32 * lines, 32) != 0)
		return TABBY_IMPORT_NOMEM;

	tabby_rd_skip(rd, 1);
	for (i = 0; i < samples; i++)
		read_sample_header(imp, &imp->bank->samples[i], version);
	tabby_rd_read(rd, q->orders, 256);
	q->order_length = 256;
	tabby_rd_skip(rd, 2);

	for (i = 0; i < channels; i++) {
		struct tabby_song_channel *c = &q->channels[i];

		c->pan = i & 1 ? 192 : 64;
		if (version >= 3) {
			/* a pan the file cuts off reads as 15 */
			c->raw_pan = (uint8_t)(tabby_rd_byte(rd) & 15);
			c->pan = (uint16_t)(16 * c->raw_pan + 8);
		}
	}
	for (i = channels; i < TABBY_SONG_CHANNELS; i++)
		q->channels[i].flags = TABBY_CHANNEL_MUTED;

	/* every channel's events cover every pattern, so the patterns come first */
	for (i = 0; i < patterns; i++) {
		tabby_import_pattern(imp, i, 64, channels);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}
	read_events(imp, channels, patterns);

	for (i = 0; i < samples && !imp->structure_only; i++) {
		struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };

		if (imp->bank->samples[i].flags & TABBY_SAMPLE_16BIT)
			f.bits = 16;
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}
	return TABBY_IMPORT_OK;
}
