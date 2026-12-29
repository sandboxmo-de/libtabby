/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The two importers for Epic MegaGames' PSM (SPEC-load-psm). A PSM is a
 * list of chunks and can hold several songs; one game has a variant with
 * longer names and other scales. PSM16 is the older format, with a fixed
 * header and offsets. */

#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

#define CHANNELS 64
#define PATTERNS 240
#define SONGS    256
#define SAMPLES  255

/* Where a sample's header is, for the last one with each number */
struct places {
	uint64_t at[SAMPLES + 1];
	uint32_t top;
};

/* A reader of the file from one place on. A chunk's length only says where the next one
 * starts, so what's in it is read as far as the file goes (2.1). */
static void open_at(const struct tabby_rd *file, struct tabby_rd *rd, uint64_t at)
{
	tabby_rd_init(rd, file->d, (size_t)file->len);
	tabby_rd_seek(rd, (int64_t)at);
}

/* ------------------------------------------------------------------------ */
/* PSM (2) */

struct chunk {
	uint8_t tag[4];
	uint64_t at, bytes;
};

/* The next chunk before the end of rd, 0 when there's none in full */
static int next_chunk(struct tabby_rd *rd, struct chunk *c)
{
	if (!tabby_rd_avail(rd, 8))
		return 0;
	tabby_rd_read(rd, c->tag, 4);
	c->bytes = tabby_rd_u32le(rd);
	c->at = rd->pos;
	if (!tabby_rd_avail(rd, c->bytes))
		return 0;
	tabby_rd_seek(rd, (int64_t)(c->at + c->bytes));
	return 1;
}

static int is(const struct chunk *c, const char *tag)
{
	return memcmp(c->tag, tag, 4) == 0;
}

struct psm {
	struct tabby_import *imp;
	int sinaria;              /* that game's variant, known from the first name that has its form */
	uint32_t order_count;
	struct places smp;
	/* the last chunk with each pattern number, and the variant as known by then */
	uint64_t pattern[PATTERNS];
	uint8_t pattern_sinaria[PATTERNS];
};

int tabby_probe_psm(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;

	return size >= 12 && memcmp(d, "PSM ", 4) == 0 && memcmp(d + 8, "FILE", 4) == 0;
}

/* The number in n digits, as strtol reads it */
static int32_t number_of(const uint8_t *s, int n)
{
	int i = 0, minus = 0;
	int32_t v = 0;

	while (i < n && (s[i] == ' ' || (s[i] >= 9 && s[i] <= 13)))
		i++;
	if (i < n && (s[i] == '-' || s[i] == '+'))
		minus = s[i++] == '-';
	for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
		v = 10 * v + s[i] - '0';
	return minus ? -v : v;
}

/* A pattern's name (2.1), as its number. 0 when the file cuts it off. */
static int read_name(struct psm *m, struct tabby_rd *rd, int32_t *number)
{
	uint8_t s[4];

	if (tabby_rd_read(rd, s, 4) < 4)
		return 0;
	if (memcmp(s, "PATT", 4) != 0) {
		*number = number_of(s + 1, 3);
		return 1;
	}
	if (tabby_rd_read(rd, s, 4) < 4)
		return 0;
	m->sinaria = 1;
	*number = number_of(s, 4);
	return 1;
}

static uint16_t psm_note(int b, int sinaria)
{
	if (sinaria)
		return tabby_import_raw_note(b < 85 ? b + 36 : b);
	return b == 255 ? TABBY_NOTE_CUT : b < 129 ? (uint16_t)((b & 15) + 12 * (b >> 4) + 13) : TABBY_NOTE_NONE;
}

/* One pattern's rows, into cells of width channels or, without them, to
 * count the channels. Returns how many there are. The pattern ends where the
 * file does, with the fields that are there in full. */
static uint32_t read_rows(struct tabby_rd rd, int sinaria, uint32_t rows, struct tabby_song_cell *cells, uint32_t width)
{
	uint32_t r, top = 0;

	for (r = 0; r < rows && tabby_rd_avail(&rd, 2); r++) {
		const uint64_t start = rd.pos;
		const uint32_t size = tabby_rd_u16le(&rd);
		const uint64_t end = start + (size < 2 ? 2 : size);

		while (rd.pos + 2 <= end) {
			struct tabby_song_cell none, *c = &none;
			uint8_t b[2], v;

			if (tabby_rd_read(&rd, b, 2) < 2)
				return top;
			if (b[1] < CHANNELS && (b[0] & 0xF0)) {
				if (b[1] >= top)
					top = b[1] + 1u;
				if (cells)
					c = &cells[(size_t)r * width + b[1]];
			}
			if (b[0] & 0x80) {
				if (tabby_rd_read(&rd, &v, 1) < 1)
					return top;
				c->note = psm_note(v, sinaria);
			}
			if (b[0] & 0x40) {
				if (tabby_rd_read(&rd, &v, 1) < 1)
					return top;
				c->instrument = (uint16_t)((v + 1) & 255);
			}
			if (b[0] & 0x20) {
				if (tabby_rd_read(&rd, &v, 1) < 1)
					return top;
				c->type[0] = TABBY_CMD_PSM_VOLUME;
				c->param[0] = v;
			}
			if (b[0] & 0x10) {
				uint8_t p[2], more[2] = { 0, 0 };

				if (tabby_rd_read(&rd, p, 2) < 2 || (p[0] == 0x29 && tabby_rd_read(&rd, more, 2) < 2))
					return top;
				c->type[1] = (uint16_t)(TABBY_CMD_PSM_FX + p[0]);
				/* a 3-byte offset, whose middle byte is the one in IT's steps */
				c->param[1] = p[0] == 0x29 ? more[0] : p[1];
				if (p[0] == 0x33)
					tabby_rd_skip(&rd, 1);
			}
		}
		if (tabby_rd_seek(&rd, (int64_t)end) != 0)
			break;
	}
	return top;
}

static void find_pattern(struct psm *m, const struct chunk *c)
{
	struct tabby_rd rd;
	int32_t p;

	open_at(&m->imp->rd, &rd, c->at);
	if (tabby_rd_u32le(&rd) == c->bytes && c->bytes >= 8 && read_name(m, &rd, &p) && p >= 0 && p < PATTERNS) {
		m->pattern[p] = c->at;
		m->pattern_sinaria[p] = (uint8_t)m->sinaria;
	}
}

static void read_pattern(struct psm *m, uint32_t p)
{
	struct tabby_rd rd;
	struct tabby_song_cell *cells;
	uint32_t rows, width;
	int32_t n;

	/* a length, then the name that find_pattern() has read */
	open_at(&m->imp->rd, &rd, m->pattern[p] + 4);
	read_name(m, &rd, &n);
	rows = tabby_rd_u16le(&rd);
	width = read_rows(rd, m->pattern_sinaria[p], rows, NULL, 0);
	cells = tabby_import_pattern(m->imp, p, rows, width);
	if (cells)
		read_rows(rd, m->pattern_sinaria[p], rows, cells, width);
}

/* Samples (2.4). The second header form is the variant's. */
static uint32_t header_bytes(const struct psm *m)
{
	return m->sinaria ? 80 : 77;
}

static int sample_number(const struct psm *m, const struct chunk *c)
{
	struct tabby_rd rd;

	open_at(&m->imp->rd, &rd, c->at + (m->sinaria ? 56 : 52));
	return (int)tabby_rd_u16le(&rd) + 1;
}

static int read_sample(struct psm *m, uint32_t n)
{
	static const struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_DELTA };
	struct tabby_import *imp = m->imp;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	const int more = m->sinaria ? 4 : 0;
	const uint64_t at = m->smp.at[n];
	struct tabby_rd rd;
	uint8_t h[80];
	uint32_t end;

	open_at(&imp->rd, &rd, at);
	tabby_rd_read(&rd, h, header_bytes(m));
	tabby_song_sample_defaults(s);
	tabby_song_to_utf8(h + 1, 8, TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
	tabby_song_to_utf8(h + 13 + more, 32, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(h + 13 + more, 32);
	tabby_rd_seek(&rd, (int64_t)at + 54 + more);
	s->length = tabby_rd_u32le(&rd);
	s->loop_start = tabby_rd_u32le(&rd);
	end = tabby_rd_u32le(&rd);
	/* the last frame of the loop, but in the variant the one after it */
	s->loop_end = m->sinaria || !end ? end : end + 1;
	if (h[0] & 0x80)
		s->flags |= TABBY_SAMPLE_LOOP;
	s->raw_volume = h[m->sinaria ? 73 : 68];
	s->volume = (uint16_t)(2 * (s->raw_volume + 1));
	tabby_rd_seek(&rd, (int64_t)at + (m->sinaria ? 78 : 73));
	s->c5speed = m->sinaria ? tabby_rd_u16le(&rd) : tabby_rd_u32le(&rd);
	if (imp->structure_only)
		return 0;
	tabby_rd_seek(&imp->rd, (int64_t)(at + 96 < imp->rd.len ? at + 96 : imp->rd.len));
	return tabby_import_sample_data(imp, n, &f);
}

/* Songs (2.5) */

/* A negative number gives no order */
static void add_order(struct psm *m, int32_t n)
{
	if (n >= 0 && m->order_count < 256)
		m->imp->q->orders[m->order_count++] = (uint8_t)(n == 255 ? 255 : n > 239 ? 254 : n);
}

/* pan is -1 for an opcode without one */
static void set_channel(struct psm *m, int c, int type, int pan)
{
	struct tabby_song_channel *ch = &m->imp->q->channels[c];

	if (type != 0 && type != 2 && type != 4)
		return;
	ch->flags &= (uint8_t)~TABBY_CHANNEL_SURROUND;
	if (type)
		ch->pan = 128;
	else if (pan >= 0)
		ch->pan = (uint16_t)(pan ^ 128);
	if (type == 2)
		ch->flags |= TABBY_CHANNEL_SURROUND;
	if (pan >= 0)
		ch->raw_pan = (uint8_t)pan;
}

/* The order list of a song. 0 when it has something no player is known to
 * understand. Only the first song sets anything but orders. An entry that the
 * file cuts off does nothing, except for a jump, and is the last. */
static int read_orders(struct psm *m, const struct chunk *c, int first_song)
{
	struct tabby_song_settings *st = &m->imp->q->settings;
	struct tabby_rd rd;
	int32_t entry, first_order = -1;

	open_at(&m->imp->rd, &rd, c->at + 2);
	/* one that starts right at the chunk's end is read as well (2.5) */
	for (entry = 0; rd.pos <= c->at + c->bytes && tabby_rd_avail(&rd, 1); entry++) {
		static const uint8_t fixed[6] = { 0, 255, 0, 0, 1, 0 };
		uint8_t b[6];
		int32_t n;

		switch (tabby_rd_byte(&rd)) {
		case 0:
			return 1;
		case 1:
			if (!read_name(m, &rd, &n))
				return 1;
			if (first_order < 0 && n >= 0)
				first_order = entry;
			add_order(m, n);
			break;
		case 2:
			tabby_rd_skip(&rd, 4);
			break;
		case 3:
		case 4: {
			const int three = rd.d[rd.pos - 1] == 3;
			const int32_t to = tabby_rd_u16le(&rd);

			if (three)
				tabby_rd_skip(&rd, 1);
			if (first_song && first_order >= 0 && to >= first_order)
				st->restart = (uint16_t)(to - first_order);
			break;
		}
		case 5:
			if (tabby_rd_read(&rd, b, 2) == 2 && first_song && b[0] < CHANNELS)
				set_channel(m, b[0], b[1], -1);
			break;
		case 6:
			tabby_rd_skip(&rd, 1);
			break;
		case 7:
			if (tabby_rd_read(&rd, b, 1) == 1 && first_song)
				st->raw_speed = st->speed = b[0];
			break;
		case 8:
			if (tabby_rd_read(&rd, b, 1) == 1 && first_song)
				st->raw_tempo = st->tempo = b[0];
			break;
		case 12:
			if (tabby_rd_read(&rd, b, 6) == 6 && memcmp(b, fixed, 6) != 0)
				return 0;
			break;
		case 13:
			if (tabby_rd_read(&rd, b, 3) == 3 && first_song && b[0] < CHANNELS)
				set_channel(m, b[0], b[2], b[1]);
			break;
		case 14:
			if (tabby_rd_read(&rd, b, 2) == 2 && first_song && b[0] < CHANNELS) {
				m->imp->q->channels[b[0]].raw_volume = b[1];
				m->imp->q->channels[b[0]].volume = (uint8_t)(b[1] / 4 + 1);
			}
			break;
		default:
			return 0;
		}
	}
	return 1;
}

static int read_song(struct psm *m, const struct chunk *song, int first)
{
	struct tabby_rd rd;
	struct chunk c, orders = { { 0 }, 0, 0 }, pans = { { 0 }, 0, 0 };
	uint8_t head[11];
	int i;

	open_at(&m->imp->rd, &rd, song->at);
	tabby_rd_read(&rd, head, sizeof(head));
	/* the chunks in it go up to the song's end */
	rd.len = song->at + song->bytes;
	while (rd.pos <= rd.len && next_chunk(&rd, &c)) {
		if (is(&c, "OPLH"))
			orders = c;
		else if (is(&c, "PPAN"))
			pans = c;
	}
	if (m->order_count)
		add_order(m, 255);
	if (orders.bytes >= 9 && !read_orders(m, &orders, first))
		return 0;
	open_at(&m->imp->rd, &rd, pans.at);
	rd.len = pans.at + pans.bytes;
	for (i = 0; first && i < head[10] && i < CHANNELS && tabby_rd_avail(&rd, 2); i++) {
		uint8_t b[2];

		tabby_rd_read(&rd, b, 2);
		set_channel(m, i, b[0], b[1]);
	}
	return 1;
}

static void psm_defaults(struct tabby_import *imp, int format)
{
	imp->q->profile.format = format;
	imp->q->profile.codepage = TABBY_SONG_CP437;
	imp->q->settings.flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	tabby_import_repeat_raw(imp->q);
}

static int import_chunks(struct psm *m)
{
	struct tabby_import *imp = m->imp;
	struct tabby_song_settings *st = &imp->q->settings;
	struct tabby_rd rd;
	struct chunk c;
	uint32_t patterns = 0, songs = 0, i;
	int more = 1;

	/* Patterns are read first, since their names tell the variant. A partial import
	 * can leave out each of them, and each sample's data. */
	if (tabby_import_reserve_omissions(imp, PATTERNS + SAMPLES) != 0 || tabby_import_pattern_slots(imp, PATTERNS) != 0)
		return TABBY_IMPORT_NOMEM;
	open_at(&imp->rd, &rd, 12);
	while (next_chunk(&rd, &c)) {
		if (is(&c, "TITL")) {
			tabby_song_to_utf8(imp->rd.d + c.at, (size_t)(c.bytes < 32 ? c.bytes : 32), TABBY_SONG_CP437, 0, st->title, sizeof(st->title));
		} else if (is(&c, "PBOD") && patterns < PATTERNS) {
			patterns++;
			find_pattern(m, &c);
		}
	}
	for (i = 0; i < PATTERNS; i++)
		if (m->pattern[i])
			read_pattern(m, i);
	st->raw_pattern_count = (uint16_t)patterns;

	open_at(&imp->rd, &rd, 12);
	while (more && next_chunk(&rd, &c)) {
		if (!is(&c, "DSMP"))
			continue;
		more = c.at + header_bytes(m) <= imp->rd.len;
		i = more ? (uint32_t)sample_number(m, &c) : 0;
		if (i >= 1 && i <= SAMPLES) {
			m->smp.at[i] = c.at;
			if (i > m->smp.top)
				m->smp.top = i;
		}
	}
	if (tabby_import_samples(imp, m->smp.top) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 1; i <= m->smp.top; i++)
		if (m->smp.at[i] && read_sample(m, i) != 0)
			return TABBY_IMPORT_NOMEM;

	open_at(&imp->rd, &rd, 12);
	while (songs < SONGS && m->order_count < 256 && next_chunk(&rd, &c))
		if (is(&c, "SONG") && !read_song(m, &c, songs++ == 0))
			return TABBY_IMPORT_NOT_MINE;
	imp->q->order_length = m->order_count;
	imp->q->facts[0] = (uint8_t)m->sinaria;
	imp->q->facts_len = 1;
	return imp->nomem ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}

int tabby_import_psm(struct tabby_import *imp)
{
	struct psm m;

	if (!tabby_probe_psm(imp->rd.d, (size_t)imp->rd.len))
		return TABBY_IMPORT_NOT_MINE;
	memset(&m, 0, sizeof(m));
	m.imp = imp;
	psm_defaults(imp, TABBY_SONG_FORMAT_PSM);
	return import_chunks(&m);
}

/* ------------------------------------------------------------------------ */
/* PSM16 (3) */

static uint32_t word_in(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8;
}

static uint32_t long_in(const uint8_t *p)
{
	return word_in(p) | word_in(p + 2) << 16;
}

int tabby_probe_psm16(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;
	int i;

	if (size < 82 || memcmp(d, "PSM\xFE", 4) != 0 || d[63] != 0x1A || (d[64] & 3) || (d[65] != 0x10 && d[65] != 0x01) || d[66]
	    || d[68] < 32)
		return 0;
	/* the song's length, orders, patterns and samples, then two channel counts */
	for (i = 70; i < 82; i += 2)
		if (word_in(d + i) < 1 || word_in(d + i) > (i < 78 ? 255 : 32))
			return 0;
	return 1;
}

/* Where part i of the file is, 0 when its tag isn't in front of it. An offset
 * that the file is too short for is 0 as well. */
static uint64_t part_at(const struct tabby_rd *file, int i, const char *tag)
{
	uint8_t b[16] = { 0 };
	struct tabby_rd rd;
	uint64_t at;

	open_at(file, &rd, 82);
	tabby_rd_read(&rd, b, sizeof(b));
	at = long_in(b + 4 * i);
	return at >= 4 && at <= file->len && memcmp(file->d + at - 4, tag, 4) == 0 ? at : 0;
}

/* One pattern's entries, as read_rows() does it. An entry that starts before
 * end is read whole. */
static uint32_t read_rows_16(struct tabby_rd rd, uint64_t end, uint32_t rows, struct tabby_song_cell *cells, uint32_t width)
{
	uint32_t r = 0, top = 0;

	while (r < rows && rd.pos < end && tabby_rd_avail(&rd, 1)) {
		const int b = tabby_rd_byte(&rd), ch = b & 31;
		struct tabby_song_cell none, *c = &none;

		if (!b) {
			r++;
			continue;
		}
		if (b & 0xE0) {
			if ((uint32_t)ch >= top)
				top = (uint32_t)ch + 1;
			if (cells)
				c = &cells[(size_t)r * width + (uint32_t)ch];
		}
		if (b & 0x80) {
			uint8_t n[2];

			if (tabby_rd_read(&rd, n, 2) < 2)
				break;
			c->note = tabby_import_raw_note((n[0] + 36) & 255);
			c->instrument = n[1];
		}
		if (b & 0x40) {
			uint8_t v;

			if (tabby_rd_read(&rd, &v, 1) < 1)
				break;
			c->type[0] = TABBY_CMD_IT_VOLUME;
			c->param[0] = v < 64 ? v : 64;
		}
		if (b & 0x20) {
			uint8_t p[2];

			if (tabby_rd_read(&rd, p, 2) < 2)
				break;
			c->type[1] = (uint16_t)(TABBY_CMD_PSM_FX + p[0]);
			c->param[1] = p[1];
			if (p[0] == 0x28) {
				tabby_rd_read(&rd, &c->param[1], 1);
				tabby_rd_skip(&rd, 1);
			}
		}
	}
	return top;
}

static void read_patterns_16(struct tabby_import *imp, uint64_t at, uint32_t count)
{
	uint32_t p;

	for (p = 0; p < count && at < imp->rd.len; p++) {
		struct tabby_rd rd;
		uint32_t size, width;
		uint8_t h[4];
		uint64_t end;
		struct tabby_song_cell *cells;

		open_at(&imp->rd, &rd, at);
		if (tabby_rd_read(&rd, h, 4) < 4)
			return;
		size = word_in(h);
		end = at + size;
		at += size < 4 ? 4 : (size + 15) & ~15u;
		/* one with a size below 4 doesn't exist */
		if (p >= PATTERNS || size < 4)
			continue;
		width = read_rows_16(rd, end, h[2], NULL, 0);
		cells = tabby_import_pattern(imp, p, h[2], width);
		if (cells)
			read_rows_16(rd, end, h[2], cells, width);
	}
}

static int read_sample_16(struct tabby_import *imp, uint32_t n, uint64_t at)
{
	struct tabby_sr_format f = { 8, TABBY_SR_MONO, 0, TABBY_SR_SIGNED };
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	uint8_t h[64];
	int flags;

	tabby_rd_seek(&imp->rd, (int64_t)at);
	tabby_rd_read(&imp->rd, h, sizeof(h));
	flags = h[47];
	tabby_song_sample_defaults(s);
	tabby_song_to_utf8(h, 13, TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
	tabby_song_to_utf8(h + 13, 24, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(h + 13, 24);
	s->length = long_in(h + 48);
	s->loop_start = long_in(h + 52);
	s->loop_end = long_in(h + 56);
	if (flags & 0x04) {
		s->flags |= TABBY_SAMPLE_16BIT;
		s->length /= 2;
		f.bits = 16;
	}
	if (flags & 0x20)
		s->flags |= TABBY_SAMPLE_PINGPONG;
	if (flags & 0x80)
		s->flags |= TABBY_SAMPLE_LOOP;
	s->raw_volume = h[61] < 64 ? h[61] : 64;
	s->volume = (uint16_t)(4 * s->raw_volume);
	s->c5speed = (uint32_t)(word_in(h + 62) * sb_f64_exp2(((h[60] ^ 8) - 0x78) / 192.0));
	if (flags & 0x08)
		f.encoding = TABBY_SR_UNSIGNED;
	else if ((flags & 0x10) || !(flags & 0x7F))
		f.encoding = TABBY_SR_DELTA;
	if (imp->structure_only)
		return 0;
	/* an offset past the end of the file leaves the reader where it is */
	tabby_rd_seek(&imp->rd, (int64_t)long_in(h + 37));
	return tabby_import_sample_data(imp, n, &f);
}

int tabby_import_psm16(struct tabby_import *imp)
{
	tabby_song_sequence *q = imp->q;
	const uint8_t *h = imp->rd.d;
	const struct tabby_rd *file = &imp->rd;
	uint32_t channels, count, i;
	struct places smp;
	struct tabby_rd rd;
	uint64_t at;

	if (!tabby_probe_psm16(h, (size_t)imp->rd.len))
		return TABBY_IMPORT_NOT_MINE;
	psm_defaults(imp, TABBY_SONG_FORMAT_PSM16);
	tabby_song_to_utf8(h + 4, 32, TABBY_SONG_CP437, 0, q->settings.title, sizeof(q->settings.title));
	q->settings.raw_speed = q->settings.speed = h[67];
	q->settings.raw_tempo = q->settings.tempo = h[68];
	q->settings.raw_mixing_volume = h[69];
	q->settings.mixing_volume = h[69] == 255 ? 48 : h[69];
	q->settings.raw_song_length = (uint16_t)word_in(h + 70);
	q->settings.raw_pattern_count = (uint16_t)word_in(h + 74);
	channels = word_in(h + 78) > word_in(h + 80) ? word_in(h + 78) : word_in(h + 80);
	for (i = channels; i < TABBY_SONG_CHANNELS; i++)
		q->channels[i].flags = TABBY_CHANNEL_MUTED;

	if ((at = part_at(file, 0, "PORD")) != 0) {
		open_at(file, &rd, at);
		q->order_length = (uint32_t)tabby_rd_read(&rd, q->orders, word_in(h + 72) < rd.len - rd.pos ? word_in(h + 72)
			: (size_t)(rd.len - rd.pos));
	}
	if ((at = part_at(file, 1, "PPAN")) != 0) {
		open_at(file, &rd, at);
		for (i = 0; i < channels; i++) {
			uint8_t b;

			tabby_rd_read(&rd, &b, 1);
			q->channels[i].raw_pan = b;
			q->channels[i].pan = (uint16_t)(((15 - (b & 15)) * 256 + 8) / 15);
		}
	}

	/* a partial import can leave out each pattern and each sample's data */
	if (tabby_import_reserve_omissions(imp, PATTERNS + SAMPLES) != 0 || tabby_import_pattern_slots(imp, PATTERNS) != 0)
		return TABBY_IMPORT_NOMEM;
	memset(&smp, 0, sizeof(smp));
	at = part_at(file, 3, "PSAH");
	count = at ? word_in(h + 76) : 0;
	/* the first record that isn't there in full ends them */
	for (i = 0; i < count && at + 64 * i + 64 <= file->len; i++) {
		uint32_t n;

		open_at(file, &rd, at + 64 * i + 45);
		n = tabby_rd_u16le(&rd);
		if (n < 1 || n > SAMPLES)
			continue;
		smp.at[n] = at + 64 * i;
		if (n > smp.top)
			smp.top = n;
	}
	if (tabby_import_samples(imp, smp.top) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 1; i <= smp.top; i++)
		if (smp.at[i] && read_sample_16(imp, i, smp.at[i]) != 0)
			return TABBY_IMPORT_NOMEM;
	if ((at = part_at(file, 2, "PPAT")) != 0)
		read_patterns_16(imp, at, word_in(h + 74));
	return imp->nomem ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}
