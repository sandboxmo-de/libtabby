/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Digitrakker importer (SPEC-load-mdl). The file is a list of blocks
 * in any order. A cell names an instrument, which picks a sample by the
 * note, and the envelopes belong to that sample. The model gets one
 * instrument for each sample instead, so the numbers in the cells are
 * replaced on the way in. */

#include <string.h>

#include "song-internal.h"

#define CHANNELS 32
#define PATTERNS 240
#define ROWS     256
#define MESSAGE  8000

enum { BLOCK_IN, BLOCK_ME, BLOCK_PA, BLOCK_TR, BLOCK_II, BLOCK_VE, BLOCK_PE, BLOCK_FE, BLOCK_IS, BLOCK_SA, BLOCKS };

struct block {
	uint64_t at, bytes;    /* at 0: the file has none */
};

/* A cell of a track as the file has it */
struct track_cell {
	uint8_t note, number, volume, commands, param[2];
};

struct mdl {
	struct tabby_import *imp;
	int version;               /* the high nibble: 0 or something else */
	struct block block[BLOCKS];
	uint32_t patterns, samples, tracks;
	uint64_t *track;           /* where each track's length word is */
	/* the sample each instrument plays for a note, the place of its name, and
	 * the last record of each sample; 0 for none */
	uint8_t map[256][120];
	uint64_t name[256], record[256];
};

int tabby_probe_mdl(const void *data, size_t size)
{
	return size >= 4 && memcmp(data, "DMDL", 4) == 0;
}

/* A reader at the start of a block. A block's length only says where the next one starts, so
 * this one goes on to the end of the file (2). In a block the file doesn't have it reads zeros. */
static void open_block(const struct mdl *m, int which, struct tabby_rd *rd)
{
	const struct block *b = &m->block[which];

	tabby_rd_init(rd, m->imp->rd.d, b->at ? (size_t)m->imp->rd.len : 0);
	tabby_rd_seek(rd, (int64_t)b->at);
}

/* Finds the first block of each kind (2) */
static void find_blocks(struct mdl *m)
{
	static const char tags[2 * BLOCKS + 1] = "INMEPATRIIVEPEFEISSA";
	struct tabby_rd *rd = &m->imp->rd;

	tabby_rd_seek(rd, 5);
	while (tabby_rd_avail(rd, 6)) {
		uint8_t tag[2];
		uint32_t n;
		int i;

		tabby_rd_read(rd, tag, 2);
		n = tabby_rd_u32le(rd);
		for (i = 0; i < BLOCKS; i++)
			if (memcmp(tag, tags + 2 * i, 2) == 0 && !m->block[i].at) {
				m->block[i].at = rd->pos;
				m->block[i].bytes = n < rd->len - rd->pos ? n : rd->len - rd->pos;
			}
		if (tabby_rd_seek_rel(rd, n) != 0)
			break;
	}
}

/* ------------------------------------------------------------------------ */
/* The song (3) */

static int blank(uint8_t c)
{
	return c == ' ' || (c >= 9 && c <= 13);
}

static void read_song(struct mdl *m)
{
	tabby_song_sequence *q = m->imp->q;
	struct tabby_song_settings *st = &q->settings;
	struct tabby_rd rd;
	uint8_t h[91];
	uint32_t i, orders, there, first = 0, last = 0;

	st->flags = TABBY_SONG_LINEAR | TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX | TABBY_SONG_INSTRUMENTS;
	tabby_import_repeat_raw(q);
	open_block(m, BLOCK_IN, &rd);
	if (!tabby_rd_avail(&rd, sizeof(h)))
		return;
	tabby_rd_read(&rd, h, sizeof(h));

	while (last < 31 && h[last])
		last++;
	while (last > first && blank(h[last - 1]))
		last--;
	while (first < last && blank(h[first]))
		first++;
	tabby_song_to_utf8(h + first, last - first < 25 ? last - first : 25, TABBY_SONG_CP437, 0, st->title, sizeof(st->title));

	st->restart = (uint16_t)(h[54] | h[55] << 8);
	st->global_volume = (uint16_t)((h[56] + 1) / 2);
	st->speed = h[57] ? h[57] : 1;
	st->tempo = h[58] > 31 ? h[58] : 31;
	st->raw_global_volume = h[56];
	st->raw_speed = h[57];
	st->raw_tempo = h[58];
	for (i = 0; i < CHANNELS; i++) {
		q->channels[i].raw_pan = h[59 + i];
		q->channels[i].pan = (uint16_t)(2 * (h[59 + i] & 127));
		q->channels[i].flags = h[59 + i] & 128 ? TABBY_CHANNEL_MUTED : 0;
	}
	for (; i < TABBY_SONG_CHANNELS; i++)
		q->channels[i].flags = TABBY_CHANNEL_MUTED;

	orders = h[52] | (uint32_t)h[53] << 8;
	st->raw_song_length = (uint16_t)orders;
	if (orders > 255)
		orders = 255;
	there = (uint32_t)tabby_rd_read(&rd, q->orders, orders);
	for (i = 0; i < orders; i++)
		if (i >= there || q->orders[i] >= 240)
			q->orders[i] = 254;
	q->order_length = orders;
}

/* ------------------------------------------------------------------------ */
/* Instruments (5) */

/* Reads which instrument plays which sample for which note, and where each
 * sample's record is */
static void read_instrument_map(struct mdl *m)
{
	struct tabby_rd rd;
	int count, n;

	open_block(m, BLOCK_II, &rd);
	for (n = tabby_rd_byte(&rd); n > 0 && tabby_rd_avail(&rd, 1); n--) {
		const int k = tabby_rd_byte(&rd);
		int first = 0;
		uint64_t name;

		count = tabby_rd_byte(&rd);
		name = rd.pos;
		tabby_rd_skip(&rd, 32);
		if (k)
			m->name[k] = name;
		for (; count > 0 && !rd.end; count--) {
			const uint64_t at = rd.pos;
			uint8_t r[14];
			int last;

			if (tabby_rd_read(&rd, r, sizeof(r)) == 0)
				break;
			last = r[1] < 119 ? r[1] : 119;
			if (!k || !r[0])
				continue;
			m->record[r[0]] = at;
			for (; first <= last; first++)
				m->map[k][first] = r[0];
			/* also when this one's last note is below the start */
			first = last + 1;
		}
	}
}

/* The envelope with a number from a block: 1 when there is one */
static int read_envelope(const struct mdl *m, int which, int number, struct tabby_song_envelope *e, uint32_t *flags)
{
	struct tabby_rd rd;
	int n, i, found = 0;

	open_block(m, which, &rd);
	for (n = tabby_rd_byte(&rd); n > 0 && tabby_rd_avail(&rd, 1); n--) {
		uint8_t b[33];

		tabby_rd_read(&rd, b, sizeof(b));
		if (b[0] != number)
			continue;
		found = 1;
		memset(e, 0, sizeof(*e));
		for (i = 0; i < 15 && b[1 + 2 * i]; i++) {
			e->ticks[i] = i ? e->ticks[i - 1] + b[1 + 2 * i] : 0;
			e->values[i] = b[2 + 2 * i] < 64 ? b[2 + 2 * i] : 64;
		}
		e->nodes = (uint8_t)(i < 2 ? 2 : i);
		e->sustain_start = e->sustain_end = b[31] & 15;
		e->loop_start = b[32] & 15;
		e->loop_end = b[32] >> 4;
		*flags = (b[31] & 16 ? TABBY_INS_ENV_SUSTAIN : 0) | (b[31] & 32 ? TABBY_INS_ENV_LOOP : 0);
	}
	return found;
}

/* What makes IT's player end a note as Digitrakker does (5, "Key offs"):
 * the volume envelope holds its last point, and a fadeout from 0x2000 on
 * becomes a point of 0 right after the sustain. Returns the fadeout. */
static uint32_t end_of_notes(struct tabby_song_instrument *ins, uint32_t fadeout)
{
	struct tabby_song_envelope *e = &ins->env[TABBY_ENV_VOLUME];
	const uint8_t last = (uint8_t)(e->nodes - 1);
	int p;

	if (ins->flags & TABBY_INS_ENV_ON) {
		if (!(ins->flags & TABBY_INS_ENV_LOOP))
			e->loop_start = e->loop_end = last;
		if (!(ins->flags & TABBY_INS_ENV_SUSTAIN))
			e->sustain_start = e->sustain_end = last;
		ins->flags |= TABBY_INS_ENV_LOOP | TABBY_INS_ENV_SUSTAIN;
	}
	if (fadeout < 0x2000)
		return (fadeout + 1) / 2;
	if (!(ins->flags & TABBY_INS_ENV_ON)) {
		memset(e, 0, sizeof(*e));
		e->values[0] = 64;
		ins->flags &= ~TABBY_INS_ENV_LOOP;
		ins->flags |= TABBY_INS_ENV_ON | TABBY_INS_ENV_SUSTAIN;
	}
	p = e->sustain_start;
	e->ticks[p + 1] = e->ticks[p] + 1;
	e->values[p + 1] = 0;
	e->nodes = (uint8_t)(p + 2);
	return 0;
}

/* The instrument for sample n */
static void make_instrument(struct mdl *m, uint32_t n)
{
	static const int blocks[3] = { BLOCK_VE, BLOCK_PE, BLOCK_FE }, field[3] = { 3, 5, 13 };
	const struct tabby_song_sample *s = n <= m->imp->bank->count ? &m->imp->bank->samples[n - 1] : NULL;
	struct tabby_song_instrument *ins = tabby_import_instrument(m->imp, n);
	int i;

	if (!ins)
		return;
	for (i = 0; s && s->length && i < 120; i++)
		ins->sample_map[i] = (uint16_t)n;
	if (!m->block[BLOCK_II].at) {
		memcpy(ins->name, s->name, sizeof(ins->name));
		ins->name_blank = s->name_blank;
		return;
	}
	if (m->name[n]) {
		struct tabby_rd rd;
		uint8_t name[32];

		open_block(m, BLOCK_II, &rd);
		tabby_rd_seek(&rd, (int64_t)m->name[n]);
		tabby_rd_read(&rd, name, sizeof(name));
		tabby_song_to_utf8(name, 25, TABBY_SONG_CP437, 0, ins->name, sizeof(ins->name));
		ins->name_blank = tabby_song_name_blank(name, sizeof(name));
	}
	if (m->record[n]) {
		struct tabby_rd rd;
		uint8_t r[14];

		open_block(m, BLOCK_II, &rd);
		tabby_rd_seek(&rd, (int64_t)m->record[n]);
		tabby_rd_read(&rd, r, sizeof(r));
		for (i = 0; i < 3; i++) {
			uint32_t flags = 0;

			if (read_envelope(m, blocks[i], r[field[i]] & 63, &ins->env[i], &flags) && (r[field[i]] & 128))
				flags |= TABBY_INS_ENV_ON;
			ins->flags |= flags << (4 * i);
		}
		ins->fadeout = end_of_notes(ins, r[6] | (uint32_t)r[7] << 8);
	}
}

/* ------------------------------------------------------------------------ */
/* Samples (6) */

/* The highest sample number that has a header */
static uint32_t count_samples(const struct mdl *m)
{
	const uint32_t bytes = m->version ? 59 : 57;
	struct tabby_rd rd;
	uint32_t top = 0;
	int n;

	open_block(m, BLOCK_IS, &rd);
	for (n = tabby_rd_byte(&rd); n > 0 && tabby_rd_avail(&rd, 1); n--) {
		const uint32_t number = (uint32_t)tabby_rd_byte(&rd);

		if (number > top)
			top = number;
		tabby_rd_skip(&rd, bytes - 1);
	}
	return top;
}

/* What a sample's header says about its data; 0 without a header */
enum { FORM_PLAIN = 1, FORM_PACKED };

static void read_sample_headers(struct mdl *m, uint8_t form[256])
{
	struct tabby_rd rd;
	int n;

	open_block(m, BLOCK_IS, &rd);
	for (n = tabby_rd_byte(&rd); n > 0 && tabby_rd_avail(&rd, 1); n--) {
		const int number = tabby_rd_byte(&rd);
		uint8_t name[32], file[8], b[2];
		uint32_t rate, length, start, loop;
		struct tabby_song_sample *s;

		tabby_rd_read(&rd, name, sizeof(name));
		tabby_rd_read(&rd, file, sizeof(file));
		rate = m->version ? tabby_rd_u32le(&rd) : tabby_rd_u16le(&rd);
		length = tabby_rd_u32le(&rd);
		start = tabby_rd_u32le(&rd);
		loop = tabby_rd_u32le(&rd);
		tabby_rd_read(&rd, b, 2);
		if (!number)
			continue;
		s = &m->imp->bank->samples[number - 1];
		tabby_song_sample_defaults(s);
		tabby_song_to_utf8(name, 25, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
		tabby_song_to_utf8(file, sizeof(file), TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
		s->name_blank = tabby_song_name_blank(name, sizeof(name));
		s->c5speed = 2 * rate;
		s->length = m->block[BLOCK_SA].at ? length : 0;
		s->loop_start = start;
		s->loop_end = start + loop;
		if (loop)
			s->flags |= TABBY_SAMPLE_LOOP;
		if (b[1] & 2)
			s->flags |= TABBY_SAMPLE_PINGPONG;
		if (b[1] & 1) {
			s->flags |= TABBY_SAMPLE_16BIT;
			s->length /= 2;
			s->loop_start /= 2;
			s->loop_end /= 2;
		}
		if (!m->version)
			s->volume = s->raw_volume = b[0];
		form[number] = (b[1] >> 2 & 3) == 1 || (b[1] >> 2 & 3) == 2 ? FORM_PACKED : FORM_PLAIN;
	}
}

/* What the instruments' records say about the samples with a header */
static void read_sample_records(struct mdl *m, const uint8_t form[256])
{
	static const uint8_t forms[4] = { TABBY_VIB_SINE, TABBY_VIB_RAMP_DOWN, TABBY_VIB_SQUARE, TABBY_VIB_SINE };
	uint32_t n;

	for (n = 1; n <= m->imp->bank->count; n++) {
		struct tabby_song_sample *s = &m->imp->bank->samples[n - 1];
		struct tabby_rd rd;
		uint8_t r[14];

		if (!m->record[n] || !form[n])
			continue;
		open_block(m, BLOCK_II, &rd);
		tabby_rd_seek(&rd, (int64_t)m->record[n]);
		tabby_rd_read(&rd, r, sizeof(r));
		/* Digitrakker's volumes go to 255, where the model's 256 is IT's 64 */
		if (m->version)
			s->volume = s->raw_volume = r[2];
		s->pan = (uint16_t)(4 * (((r[4] < 127 ? r[4] : 127) + 1) / 2));
		if (r[5] & 64)
			s->flags |= TABBY_SAMPLE_PAN;
		s->vib_speed = r[8];
		s->vib_depth = r[9];
		s->vib_rate = r[10];
		s->vib_type = forms[r[11] & 3];
	}
}

/* The data block has the samples in the order of their numbers */
static int read_sample_data(struct mdl *m, const uint8_t form[256])
{
	struct tabby_import *imp = m->imp;
	uint32_t i;

	if (!m->block[BLOCK_SA].at || imp->structure_only)
		return 0;
	tabby_rd_seek(&imp->rd, (int64_t)m->block[BLOCK_SA].at);
	for (i = 1; i <= imp->bank->count; i++) {
		struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };

		if (imp->bank->samples[i - 1].flags & TABBY_SAMPLE_16BIT)
			f.bits = 16;
		if (form[i] == FORM_PACKED)
			f.encoding = TABBY_SR_MDL;
		if (tabby_import_sample_data(imp, i, &f) != 0)
			return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Patterns and tracks (4) */

/* Finds the tracks. The one the file cuts off is the last. */
static int find_tracks(struct mdl *m)
{
	struct tabby_rd rd;
	uint32_t count, i;

	open_block(m, BLOCK_TR, &rd);
	count = tabby_rd_u16le(&rd);
	if (count > (rd.len - rd.pos) / 2)
		count = (uint32_t)((rd.len - rd.pos) / 2);
	if (!count)
		return 0;
	m->track = (uint64_t *)tabby_import_alloc(m->imp, &m->imp->scratch, count * sizeof(*m->track));
	if (!m->track)
		return -1;
	m->tracks = count;
	for (i = 0; i < count && tabby_rd_avail(&rd, 2); i++) {
		m->track[i] = rd.pos;
		tabby_rd_skip(&rd, tabby_rd_u16le(&rd));
	}
	return 0;
}

/* Unpacks track n into the 256 cells of t, with the numbers replaced by the
 * samples they mean */
static void unpack_track(const struct mdl *m, uint32_t n, struct track_cell *t)
{
	struct tabby_rd rd;
	uint32_t r = 0, i;
	uint64_t bytes;
	int note = 1;

	memset(t, 0, ROWS * sizeof(*t));
	if (n < 1 || n > m->tracks || !m->track[n - 1])
		return;
	open_block(m, BLOCK_TR, &rd);
	tabby_rd_seek(&rd, (int64_t)m->track[n - 1]);
	bytes = tabby_rd_u16le(&rd);
	if (rd.end)
		return;
	if (bytes < rd.len - rd.pos)
		rd.len = rd.pos + bytes;
	while (r < ROWS && rd.pos < rd.len) {
		const uint32_t b = (uint32_t)tabby_rd_byte(&rd), x = b >> 2;

		switch (b & 3) {
		case 0:
			r += x + 1;
			break;
		case 1:
			for (i = 0; r > 0 && r < ROWS && i <= x; i++, r++)
				t[r] = t[r - 1];
			break;
		case 2:
			if (x < r)
				t[r] = t[x];
			r++;
			break;
		case 3: {
			uint8_t c[6];

			for (i = 0; i < 6; i++) {
				c[i] = 0;
				if (x >> i & 1)
					tabby_rd_read(&rd, &c[i], 1);
			}
			t[r].note = c[0];
			t[r].number = c[1];
			t[r].volume = c[2];
			t[r].commands = c[3];
			t[r].param[0] = c[4];
			t[r].param[1] = c[5];
			r++;
			break;
		}
		}
	}
	if (!m->version || !m->block[BLOCK_II].at)
		return;    /* the numbers are samples already */
	for (r = 0; r < ROWS; r++) {
		if (t[r].note >= 1 && t[r].note <= 120)
			note = t[r].note;
		t[r].number = t[r].number ? m->map[t[r].number][note - 1] : 0;
	}
}

static void make_cell(struct tabby_song_cell *c, const struct track_cell *t)
{
	int i;

	c->note = t->note <= 120 ? t->note : TABBY_NOTE_OFF;
	c->instrument = t->number;
	for (i = 0; i < 2; i++) {
		int e = i ? t->commands >> 4 : t->commands & 15;

		if (!e && !t->param[i])
			continue;
		/* the second place has commands G to L where the first has 1 to 6 */
		if (i && e >= 1 && e <= 6)
			e += 15;
		c->type[i] = (uint16_t)(TABBY_CMD_MDL_FX + e);
		c->param[i] = t->param[i];
	}
	if (t->volume) {
		c->type[2] = TABBY_CMD_MDL_VOLUME;
		c->param[2] = t->volume;
	}
}

static uint32_t count_patterns(const struct mdl *m)
{
	struct tabby_rd rd;
	int n;

	open_block(m, BLOCK_PA, &rd);
	n = tabby_rd_byte(&rd);
	return n < 0 ? 0 : n > PATTERNS ? PATTERNS : (uint32_t)n;
}

static void read_patterns(struct mdl *m)
{
	struct tabby_rd rd;
	uint32_t p, c, r;

	open_block(m, BLOCK_PA, &rd);
	tabby_rd_skip(&rd, 1);
	/* one that the file ends before reads as zeros, so it has a row in version 1 */
	for (p = 0; p < m->patterns && !m->imp->nomem; p++) {
		uint32_t channels = CHANNELS, rows = 64, list[CHANNELS] = { 0 }, width = 0;
		struct tabby_song_cell *cells;
		struct track_cell t[ROWS];

		if (m->version) {
			uint8_t h[18];    /* the channels, the rows less 1 and a name */

			tabby_rd_read(&rd, h, sizeof(h));
			channels = h[0];
			rows = h[1] + 1u;
		}
		for (c = 0; c < channels; c++) {
			const uint32_t n = tabby_rd_u16le(&rd);

			if (c < CHANNELS)
				list[c] = n;
		}
		/* channels without a cell in these rows aren't stored */
		for (c = CHANNELS; c > 0 && !width; c--) {
			unpack_track(m, list[c - 1], t);
			for (r = 0; r < rows; r++)
				if (t[r].note || t[r].number || t[r].volume || t[r].commands || t[r].param[0] || t[r].param[1])
					width = c;
		}
		cells = tabby_import_pattern(m->imp, p, rows, width);
		for (c = 0; cells && c < width; c++) {
			unpack_track(m, list[c], t);
			for (r = 0; r < rows; r++)
				make_cell(&cells[(size_t)r * width + c], &t[r]);
		}
	}
}

/* ------------------------------------------------------------------------ */

static int import_blocks(struct mdl *m)
{
	struct tabby_import *imp = m->imp;
	uint8_t form[256] = { 0 };
	uint32_t instruments = 0, i;

	find_blocks(m);
	read_instrument_map(m);
	m->patterns = count_patterns(m);
	m->samples = count_samples(m);
	/* a partial import can leave out the message, and each pattern, instrument
	 * and sample's data (9) */
	if (tabby_import_reserve_omissions(imp, 1 + m->patterns + 255 + m->samples) != 0
	    || tabby_import_samples(imp, m->samples) != 0 || tabby_import_pattern_slots(imp, PATTERNS) != 0
	    || find_tracks(m) != 0)
		return -1;
	read_song(m);
	imp->q->settings.raw_pattern_count = (uint16_t)m->patterns;
	if (m->block[BLOCK_ME].bytes) {
		const struct block *b = &m->block[BLOCK_ME];

		if (tabby_import_message(imp, imp->rd.d + b->at, (size_t)(b->bytes < MESSAGE ? b->bytes : MESSAGE), TABBY_SONG_CP437) != 0)
			return -1;
	}
	read_sample_headers(m, form);
	read_sample_records(m, form);

	for (i = 1; i < 256; i++)
		if (m->block[BLOCK_II].at ? m->name[i] || m->record[i] : i <= m->samples && imp->bank->samples[i - 1].length)
			instruments = i;
	imp->q->settings.raw_instrument_count = (uint16_t)instruments;
	if (tabby_import_instrument_slots(imp, instruments) != 0)
		return -1;
	for (i = 1; i <= instruments && !imp->nomem; i++)
		if (m->block[BLOCK_II].at ? m->name[i] || m->record[i] : imp->bank->samples[i - 1].length)
			make_instrument(m, i);
	if (imp->nomem)
		return -1;
	read_patterns(m);
	return imp->nomem ? -1 : read_sample_data(m, form);
}

int tabby_import_mdl(struct tabby_import *imp)
{
	struct mdl *m;
	int r;

	if (!tabby_probe_mdl(imp->rd.d, (size_t)imp->rd.len))
		return TABBY_IMPORT_NOT_MINE;
	m = (struct mdl *)tabby_import_alloc(imp, &imp->scratch, sizeof(*m));
	if (!m)
		return TABBY_IMPORT_NOMEM;
	memset(m, 0, sizeof(*m));
	m->imp = imp;
	imp->q->profile.format = TABBY_SONG_FORMAT_MDL;
	imp->q->profile.codepage = TABBY_SONG_CP437;
	imp->q->facts[0] = imp->rd.len > 4 ? imp->rd.d[4] : 0;
	imp->q->facts_len = 1;
	m->version = imp->q->facts[0] >> 4;
	r = import_blocks(m);
	if (m->track)
		tabby_song_mem_free(&imp->scratch, m->track, m->tracks * sizeof(*m->track));
	tabby_song_mem_free(&imp->scratch, m, sizeof(*m));
	return r != 0 ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}
