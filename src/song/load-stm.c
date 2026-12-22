/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Scream Tracker 2 importer (SPEC-load-stm). The model keeps the effects
 * by their number in the file. What they mean, a speed effect's tempo
 * included, belongs to the IT-rules derivation in derive-it.c. */

#include <string.h>

#include "song-internal.h"

#define SAMPLES 31

/* The ID byte, the file type and the major version (1). A song without its
 * samples is type 1, and isn't read. */
int tabby_probe_stm(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;

	return size >= 31 && (d[28] == 0x1A || d[28] == 0x02) && d[29] == 2 && d[30] == 2;
}

/* A tick gets longer with the tempo byte's low nibble, by an amount that
 * depends on its high one (2.1). Scream Tracker 2's own values, for high
 * nibbles 1 to 15. */
int tabby_stm_tempo(unsigned t)
{
	static const uint8_t slowdown[16] = { 0, 50, 25, 15, 10, 7, 6, 4, 3, 3, 2, 2, 2, 2, 1, 1 };
	const unsigned h = t >> 4;

	return 5 * (50 - slowdown[h < 1 ? 1 : h > 15 ? 15 : h] * (int)(t & 15) / 16) / 2;
}

/* One instrument record (4); its data's offset in 16-byte units goes to
 * *para. -1 when the file ends inside its first 26 bytes. The 6 after them
 * are skipped in two seeks, each of which fails when it would pass the end,
 * so a file that ends there still loads. */
static int read_sample_header(struct tabby_import *imp, struct tabby_song_sample *s, uint32_t *para)
{
	struct tabby_rd *rd = &imp->rd;
	uint8_t name[12], b[2];
	int i;

	tabby_rd_read(rd, name, sizeof(name));
	for (i = 0; i < 12; i++)
		if (name[i] == 0xFF)
			name[i] = ' ';
	tabby_song_to_utf8(name, sizeof(name), TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	tabby_song_to_utf8(name, sizeof(name), TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
	s->name_blank = tabby_song_name_blank(name, sizeof(name));
	tabby_rd_read(rd, b, 2);
	*para = tabby_rd_u16le(rd);
	s->length = tabby_rd_u16le(rd);
	s->loop_start = tabby_rd_u16le(rd);
	s->loop_end = tabby_rd_u16le(rd);
	tabby_rd_read(rd, b, 2);
	s->volume = (uint16_t)(b[0] * 4);
	s->raw_volume = b[0];
	s->c5speed = tabby_rd_u16le(rd);
	if (rd->end)
		return -1;
	tabby_rd_seek_rel(rd, 4);
	tabby_rd_seek_rel(rd, 2);
	if (s->loop_start < s->length && s->loop_end != 0xFFFF && s->loop_start < s->loop_end) {
		s->flags = TABBY_SAMPLE_LOOP;
		if (s->loop_end > s->length)
			s->loop_end = s->length;
	}
	return 0;
}

/* The next cell (5): one byte for three values of its first byte, otherwise
 * four */
static void read_cell(struct tabby_rd *rd, struct tabby_song_cell *c)
{
	uint8_t b[4] = { 0, 0, 0, 0 };
	int n, v;

	memset(c, 0, sizeof(*c));
	tabby_rd_read(rd, b, 1);
	if (b[0] == 252)
		return;
	if (b[0] == 253) {
		c->note = TABBY_NOTE_CUT;
		return;
	}
	if (b[0] == 251)
		b[0] = 0;    /* and three more zeros the file leaves out */
	else
		tabby_rd_read(rd, b + 1, 3);
	n = (b[0] >> 4) * 12 + (b[0] & 15) + 37;
	if (b[0] < 254)
		c->note = (uint16_t)(n <= TABBY_NOTE_LAST ? n : TABBY_NOTE_FADE);
	c->instrument = b[1] >> 3;
	v = (b[1] & 7) + ((b[2] & 0xF0) >> 1);
	if (v <= 64) {
		c->type[0] = TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)v;
	}
	c->type[1] = (uint16_t)(TABBY_CMD_STM_FX + (b[2] & 15));
	c->param[1] = b[3];
}

int tabby_import_stm(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	uint8_t h[48];
	uint32_t para[SAMPLES], patterns, t, i, k;

	if (!tabby_probe_stm(rd->d, (size_t)rd->len))
		return TABBY_IMPORT_NOT_MINE;
	tabby_rd_read(rd, h, sizeof(h));
	for (i = 20; i < 28; i++)
		if (h[i] < 0x20 || h[i] > 0x7E)
			return TABBY_IMPORT_FORMAT;
	patterns = h[33];
	if (patterns > 64)
		return TABBY_IMPORT_FORMAT;

	q->profile.format = TABBY_SONG_FORMAT_STM;
	q->profile.codepage = TABBY_SONG_CP437;

	/* song values (2, 6); before version 2.21 the tempo byte is decimal */
	tabby_song_to_utf8(h, 20, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
	t = h[31] < 21 ? h[32] / 10u * 16 + h[32] % 10u : h[32];
	st->speed = (uint8_t)(t >> 4 ? t >> 4 : 1);
	st->tempo = (uint8_t)tabby_stm_tempo(t);
	st->global_volume = (uint16_t)(2 * h[34]);
	st->flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX | TABBY_SONG_MONO;
	st->pan_separation = 64;
	st->raw_pattern_count = (uint16_t)patterns;
	tabby_import_repeat_raw(q);
	st->raw_global_volume = h[34];
	tabby_import_alternate_pans(q, 4);

	/* a partial import can leave out each pattern and each sample's data (8) */
	if (tabby_import_reserve_omissions(imp, patterns + SAMPLES) != 0
	    || tabby_import_samples(imp, SAMPLES) != 0 || tabby_import_pattern_slots(imp, 240) != 0)
		return TABBY_IMPORT_NOMEM;

	for (i = 0; i < SAMPLES; i++)
		if (read_sample_header(imp, &imp->bank->samples[i], &para[i]) != 0)
			return TABBY_IMPORT_FORMAT;

	/* orders (3) */
	q->order_length = h[31] == 0 ? 64 : 128;
	tabby_rd_read(rd, q->orders, q->order_length);

	/* patterns (5). Their size varies, so one that didn't fit is still read. */
	for (i = 0; i < patterns; i++) {
		struct tabby_song_cell *cells = tabby_import_pattern(imp, i, 64, 4), spare;

		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
		for (k = 0; k < 64 * 4; k++)
			read_cell(rd, cells ? &cells[k] : &spare);
	}

	/* sample data (4); a seek past the end leaves the reader where it is */
	for (i = 0; i < SAMPLES && !imp->structure_only; i++) {
		static const struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };
		struct tabby_song_sample *s = &imp->bank->samples[i];

		if (s->length < 3) {
			s->length = 0;
			continue;
		}
		tabby_rd_seek(rd, (int64_t)para[i] * 16);
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return TABBY_IMPORT_NOMEM;
	}
	return TABBY_IMPORT_OK;
}
