/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The MO3 importer (SPEC-load-mo3): the container and its unpacker, the
 * music data, the tracks form, the instrument and sample records, and the
 * sample data with the two lossless codecs and the Vorbis and MP3 streams
 * through libtabby's decoders. */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"
#include "../decode/decode-internal.h"

#define MO3_HEADER 422
#define MO3_INS_RECORD TABBY_SONG_MO3_INSTRUMENT_RECORD
#define MO3_SMP_RECORD 41
#define MAX_FRAMES 0x10000000u

/* Sample compression values (7.1) */
enum {
	CMP_NONE = 0x0000, CMP_MP3 = 0x1000, CMP_DELTA = 0x2000, CMP_VORBIS = 0x3000,
	CMP_PREDICT = 0x4000, CMP_SHARED = 0x7000, CMP_OPL = 0x8000,
};

static uint32_t le16(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ------------------------------------------------------------------------ */
/* The unpacker (1.3) */

struct bits {
	const uint8_t *in;
	size_t len, pos;
	unsigned reg;
	int out;     /* the input ran out while a bit was wanted */
};

/* One control bit, or -1 when there's no byte to refill from */
static int take(struct bits *b)
{
	b->reg <<= 1;
	if ((b->reg & 0xFF) == 0) {
		if (b->pos >= b->len) {
			b->out = 1;
			return -1;
		}
		b->reg = (unsigned)b->in[b->pos++] * 2 + 1;
	}
	{
		const int bit = (int)((b->reg >> 8) & 1);

		b->reg &= 0xFF;
		return bit;
	}
}

/* A gamma length starting from v; running out of input ends it with the
 * bits read so far */
static uint32_t gamma_length(struct bits *b, uint32_t v)
{
	int bit, more;

	v++;
	for (;;) {
		bit = take(b);
		if (bit < 0)
			return v;
		v = v * 2 + (uint32_t)bit;
		more = take(b);
		if (more <= 0)
			return v;
	}
}

/* Unpacks up to size bytes; returns the bytes written and sets *used to the
 * input bytes read */
static size_t unpack(const uint8_t *in, size_t len, uint8_t *out, size_t size, size_t *used)
{
	struct bits b;
	size_t o = 0;
	int64_t prev = 0;

	memset(&b, 0, sizeof(b));
	b.in = in;
	b.len = len;
	if (size == 0 || len == 0) {
		*used = 0;
		return 0;
	}
	out[o++] = in[b.pos++];
	while (o < size) {
		const int bit = take(&b);

		if (bit < 0)
			break;
		if (bit == 0) {
			if (b.pos >= b.len)
				break;
			out[o++] = in[b.pos++];
		} else {
			uint32_t g = gamma_length(&b, 0);
			int64_t off, n;
			int bonus = 0, hi, lo;

			if (g == 2) {
				off = prev;
			} else {
				if (b.pos >= b.len)
					break;
				off = -((int64_t)(g - 3) * 256 + b.in[b.pos++] + 1);
				bonus = 1 + (off < -1280) + (off < -32000);
				prev = off;
			}
			if (off >= 0 || (int64_t)o + off < 0)
				break;
			hi = take(&b);
			if (hi < 0)
				break;
			lo = take(&b);
			if (lo < 0)
				break;
			n = hi * 2 + lo;
			if (n == 0)
				n = (int64_t)gamma_length(&b, 0) + 2;
			n += bonus;
			if (n <= 0 || n > (int64_t)(size - o))
				break;
			while (n-- > 0) {
				out[o] = out[(size_t)((int64_t)o + off)];
				o++;
			}
		}
	}
	*used = b.pos;
	return o;
}

/* ------------------------------------------------------------------------ */
/* The music data reader (2): reads past the end give 0 */

struct mr {
	const uint8_t *d;
	size_t len, pos;
};

static unsigned m8(struct mr *m)
{
	return m->pos < m->len ? m->d[m->pos++] : 0;
}

static uint32_t m16(struct mr *m)
{
	const uint32_t a = m8(m);

	return a | (m8(m) << 8);
}

static uint32_t m32(struct mr *m)
{
	const uint32_t a = m16(m);

	return a | (m16(m) << 16);
}

/* A NUL-terminated string; the first keep bytes go to buf (which holds keep
 * bytes), the length kept is returned */
static size_t mstring(struct mr *m, uint8_t *buf, size_t keep)
{
	size_t n = 0;

	while (m->pos < m->len) {
		const uint8_t c = m->d[m->pos++];

		if (c == 0)
			break;
		if (n < keep)
			buf[n++] = c;
	}
	return n;
}

static void mskip(struct mr *m, uint64_t n)
{
	m->pos = n > m->len - m->pos ? m->len : m->pos + (size_t)n;
}

/* ------------------------------------------------------------------------ */

struct mo3 {
	struct tabby_import *imp;
	int version;
	uint32_t size;               /* S */
	uint8_t *music;              /* S bytes of scratch */
	size_t music_len;            /* G */
	uint64_t sample_at;          /* file offset of the sample data */
	const uint8_t *h;            /* the 422-byte header, inside music */
	uint32_t channels, orders, restart, patterns, tracks, ninst, nsmp;
	uint32_t flags;
	int type;                    /* TABBY_SONG_FORMAT_* made from */
	const uint8_t *table;        /* the track table, inside music */
	size_t table_len;            /* bytes of it there are */
	const uint8_t *rows;         /* row counts */
	size_t rows_len;
};

static int sub_format(uint32_t flags)
{
	if (flags & 0x100)
		return TABBY_SONG_FORMAT_IT;
	if (flags & 0x2)
		return TABBY_SONG_FORMAT_S3M;
	if (flags & 0x80)
		return TABBY_SONG_FORMAT_MOD;
	if (flags & 0x8)
		return TABBY_SONG_FORMAT_MTM;
	return TABBY_SONG_FORMAT_XM;
}

/* The note shift of 8.1 */
int tabby_mo3_note_shift(int type)
{
	return type == TABBY_SONG_FORMAT_IT ? 0 : type == TABBY_SONG_FORMAT_MTM ? 13 : 12;
}

int tabby_mo3_note_count(int type)
{
	return type == TABBY_SONG_FORMAT_MOD || type == TABBY_SONG_FORMAT_MTM ? 177 : 120;
}

unsigned tabby_mo3_commands(const struct tabby_song_cell *c, int made_from, uint8_t cmds[12])
{
	const int first = TABBY_NOTE_FIRST + tabby_mo3_note_shift(made_from);
	unsigned n = 0, i;
	int v = -1;

	if (c->note >= first && c->note < first + tabby_mo3_note_count(made_from))
		v = c->note - first;
	else if (c->note == TABBY_NOTE_OFF)
		v = 255;
	else if (c->note == TABBY_NOTE_CUT)
		v = 254;
	else if (c->note == TABBY_NOTE_FADE)
		v = 253;
	else if (TABBY_NOTE_IS_IGNORED(c->note))
		v = c->note & 255;
	if (v >= 0) {
		cmds[2 * n] = 0x01;
		cmds[2 * n++ + 1] = (uint8_t)v;
	}
	if (c->instrument) {
		cmds[2 * n] = 0x02;
		cmds[2 * n++ + 1] = (uint8_t)(c->instrument - 1);
	}
	for (i = 0; i < 4; i++)
		if (c->type[i] > TABBY_CMD_MO3 + 2 && c->type[i] <= TABBY_CMD_MO3 + 255) {
			cmds[2 * n] = (uint8_t)(c->type[i] - TABBY_CMD_MO3);
			cmds[2 * n++ + 1] = c->param[i];
		}
	return n;
}

/* ------------------------------------------------------------------------ */
/* Tracks (5) */

/* The number of the file's track for a channel of a pattern, or -1 */
static int32_t track_of(const struct tabby_mo3_tracks *t, uint32_t p, uint32_t ch)
{
	uint32_t tn;

	if (!t->block || p >= t->slots || ch >= t->width)
		return -1;
	tn = t->map[(size_t)p * t->width + ch];
	return tn < t->count ? (int32_t)tn : -1;
}

/* tabby_mo3_entry() for a track */
static int track_entry(const struct tabby_mo3_tracks *t, int32_t tn, uint32_t row, const uint8_t **cmds,
	unsigned *declared, unsigned *whole)
{
	const uint8_t *d;
	uint32_t len, pos = 0, r = 0;

	d = t->data + t->start[tn];
	len = t->start[tn + 1] - t->start[tn];
	while (pos < len) {
		const unsigned e = d[pos];
		const unsigned n = e >> 4, k = e & 15;

		if (e == 0)
			break;
		if (n > 0 && row < r + n) {
			const uint32_t left = len - pos - 1;

			*cmds = d + pos + 1;
			*declared = k;
			*whole = left / 2 < k ? left / 2 : k;
			return 1;
		}
		r += n;
		pos += 1 + 2 * k;
	}
	return 0;
}

int tabby_mo3_entry(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	const uint8_t **cmds, unsigned *declared, unsigned *whole)
{
	const int32_t tn = track_of(&q->tracks, p, ch);

	if (tn < 0 || p >= q->pattern_slots || q->patterns[p].edited || q->patterns[p].rows < 0
	    || row >= (uint32_t)q->patterns[p].rows)
		return 0;
	return track_entry(&q->tracks, tn, row, cmds, declared, whole);
}

int tabby_mo3_track_ended(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch)
{
	const int32_t tn = track_of(&q->tracks, p, ch);
	const uint8_t *cmds;
	unsigned declared, whole;

	if (p < q->pattern_slots && ((q->patterns[p].own_ends >> ch) & 1)) {
		const struct tabby_song_pattern *pat = &q->patterns[p];

		for (; ch < pat->width && row < (uint32_t)pat->rows; row++)
			if (!tabby_song_cell_empty(&pat->cells[(size_t)row * pat->width + ch]))
				return 0;
		return 1;
	}
	if (tn < 0)
		return 1;
	return !track_entry(&q->tracks, tn, row, &cmds, &declared, &whole);
}

void tabby_mo3_cell(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	struct tabby_song_cell *out)
{
	const uint8_t *c;
	unsigned declared, whole, i, slot = 0;

	memset(out, 0, sizeof(*out));
	if (!tabby_mo3_entry(q, p, row, ch, &c, &declared, &whole))
		return;
	for (i = 0; i < whole; i++) {
		const unsigned k = c[2 * i], v = c[2 * i + 1];

		if (k == 0x01) {
			const int shift = tabby_mo3_note_shift(q->profile.made_from);

			if ((int)v < tabby_mo3_note_count(q->profile.made_from))
				out->note = (uint16_t)(TABBY_NOTE_FIRST + v + (unsigned)shift);
			else if (v == 255)
				out->note = TABBY_NOTE_OFF;
			else if (v == 254)
				out->note = TABBY_NOTE_CUT;
			else
				/* 253 does the same as 252, under every rule set */
				out->note = (uint16_t)(0xFF00 + (v < 253 ? v : 252));
		} else if (k == 0x02) {
			out->instrument = (uint16_t)((v + 1) & 255);
		} else if (k != 0 && slot < 4) {
			out->type[slot] = (uint16_t)(TABBY_CMD_MO3 + k);
			out->param[slot] = (uint8_t)v;
			slot++;
		}
	}
}

/* The commands of a track past its entries' fourth slots (5.3), each counted
 * once for the entry it's in */
static unsigned long overflow(const uint8_t *d, size_t len)
{
	unsigned long count = 0;
	size_t pos = 0;

	while (pos < len && d[pos] != 0) {
		const unsigned k = d[pos] & 15;
		const size_t left = (len - pos - 1) / 2;
		unsigned j, slots = 0;

		for (j = 0; j < k && j < left; j++) {
			const unsigned cmd = d[pos + 1 + 2 * j];

			if (cmd != 0 && cmd != 1 && cmd != 2 && ++slots > 4)
				count++;
		}
		pos += 1 + 2 * (size_t)k;
	}
	return count;
}

/* Reads the track table, the row counts and the tracks (2 items 5..7) and
 * builds the tracks form (5.1). FORMAT for a track too long. */
static int read_tracks(struct mo3 *m, struct mr *r)
{
	struct tabby_import *imp = m->imp;
	tabby_song_sequence *q = imp->q;
	struct tabby_mo3_tracks *t = &q->tracks;
	const uint32_t width = m->channels < 64 ? m->channels : 64;
	size_t at, total = 0, map_at, data_at, bytes;
	uint32_t i, p, cursor = 0;
	size_t tracks_at;
	void *block;

	/* the track table and row counts, kept where they are in the music data */
	at = r->pos;
	mskip(r, (uint64_t)m->patterns * m->channels * 2);
	m->table = r->d + at;
	m->table_len = r->pos - at;
	at = r->pos;
	mskip(r, (uint64_t)m->patterns * 2);
	m->rows = r->d + at;
	m->rows_len = r->pos - at;

	/* the tracks: a first walk for their total size and the commands past
	 * an entry's fourth slot (5.3) */
	tracks_at = r->pos;
	for (i = 0; i < m->tracks; i++) {
		const uint32_t len = m32(r);
		const size_t before = r->pos;

		if (len >= 0x200000)
			return TABBY_IMPORT_FORMAT;
		mskip(r, len);
		total += r->pos - before;
		q->warnings[TABBY_WARN_MO3_CELL_OVERFLOW] += overflow(r->d + before, r->pos - before);
	}

	/* pattern rows: present with 1..1024 */
	for (p = 0; p < m->patterns; p++) {
		const size_t o = (size_t)p * 2;
		const uint32_t rows = o + 2 <= m->rows_len ? le16(m->rows + o) : 0;

		q->patterns[p].rows = (rows >= 1 && rows <= 1024) ? (int32_t)rows : -1;
		q->patterns[p].file_rows = (uint16_t)(q->patterns[p].rows > 0 ? q->patterns[p].rows : 0);
		q->patterns[p].width = q->patterns[p].rows >= 0 ? width : 0;
	}

	/* one block: starts, the map, then the track bytes */
	map_at = sizeof(uint32_t) * ((size_t)m->tracks + 1);
	data_at = map_at + sizeof(uint16_t) * (size_t)q->pattern_slots * width;
	bytes = data_at + total;
	block = tabby_import_try_alloc(&q->mem, bytes);
	if (!block) {
		/* every pattern stays present with its row count and no cells */
		for (p = 0; p < m->patterns; p++) {
			if (q->patterns[p].rows < 0)
				continue;
			if (tabby_import_omit(imp, TABBY_SONG_OMIT_PATTERN, p, bytes) != 0)
				return TABBY_IMPORT_NOMEM;
			q->patterns[p].width = 0;
		}
		return TABBY_IMPORT_OK;
	}
	t->block = block;
	t->block_bytes = bytes;
	t->count = m->tracks;
	t->start = (uint32_t *)block;
	t->map = (uint16_t *)((uint8_t *)block + map_at);
	t->data = (uint8_t *)block + data_at;
	t->width = width;
	t->slots = q->pattern_slots;

	/* the track bytes */
	r->pos = tracks_at;
	at = 0;
	for (i = 0; i < m->tracks; i++) {
		const uint32_t len = m32(r);
		const size_t before = r->pos;

		mskip(r, len);
		t->start[i] = (uint32_t)at;
		memcpy(t->data + at, r->d + before, r->pos - before);
		at += r->pos - before;
	}
	t->start[m->tracks] = (uint32_t)at;

	/* the track numbers: present patterns take the next entries in turn */
	memset(t->map, 0xFF, sizeof(uint16_t) * (size_t)q->pattern_slots * width);
	for (p = 0; p < m->patterns; p++) {
		uint32_t c;

		if (q->patterns[p].rows < 0)
			continue;
		for (c = 0; c < m->channels; c++, cursor++) {
			const size_t o = (size_t)cursor * 2;
			const uint32_t tn = o + 2 <= m->table_len ? le16(m->table + o) : 0xFFFF;

			if (c < width)
				t->map[(size_t)p * width + c] = (uint16_t)tn;
		}
	}
	return TABBY_IMPORT_OK;
}

/* ------------------------------------------------------------------------ */
/* Song values (3) */

static void put_hex(char *p, unsigned v)
{
	static const char hex[] = "0123456789ABCDEF";

	p[0] = hex[(v >> 4) & 15];
	p[1] = hex[v & 15];
}

void tabby_song_header_values(struct tabby_song_settings *st, int format, int made_from)
{
	const unsigned speed = st->raw_speed, tempo = st->raw_tempo, gv = st->raw_global_volume;
	const int level = st->raw_mixing_volume < 128 ? st->raw_mixing_volume : st->raw_mixing_volume - 256;
	double mv;

	switch (format) {
	case TABBY_SONG_FORMAT_IT:
		st->speed = (uint8_t)(speed ? speed : 6);
		st->tempo = (uint8_t)(tempo < 31 ? 31 : tempo);
		st->global_volume = (uint16_t)(gv > 128 ? 128 : gv);
		st->mixing_volume = st->raw_mixing_volume > 128 ? 128 : st->raw_mixing_volume;
		break;
	case TABBY_SONG_FORMAT_S3M:
		st->speed = (uint8_t)(speed ? speed : 6);
		st->tempo = (uint8_t)(tempo <= 32 ? 125 : tempo);
		st->global_volume = (uint16_t)(2 * gv);
		break;
	case TABBY_SONG_FORMAT_XM:
		st->speed = (uint8_t)(speed == 0 || speed > 255 ? 255 : speed);
		st->tempo = (uint8_t)(tempo < 31 ? 31 : tempo > 255 ? 255 : tempo);
		break;
	case TABBY_SONG_FORMAT_MO3:
		st->speed = (uint8_t)(speed ? speed : 6);
		st->tempo = (uint8_t)(tempo == 0 ? 125 : tempo < 31 ? 31 : tempo);
		st->global_volume = (uint16_t)(made_from == TABBY_SONG_FORMAT_IT ? (gv > 128 ? 128 : gv)
			: made_from == TABBY_SONG_FORMAT_S3M ? (gv > 64 ? 64 : gv) * 2 : 128);
		mv = level < 0 ? level + 52.0 : trunc(sb_f64_exp(level * 3.1 / 20.0)) + 51.0;
		st->mixing_volume = (uint8_t)(mv < 0 ? 0 : mv > 128 ? 128 : mv);
		st->pan_separation = made_from == TABBY_SONG_FORMAT_IT ? st->raw_pan_separation
			: made_from == TABBY_SONG_FORMAT_MOD ? 64 : 128;
		break;
	default:
		break;
	}
}

static void song_values(struct mo3 *m)
{
	tabby_song_sequence *q = m->imp->q;
	struct tabby_song_settings *st = &q->settings;
	const uint8_t *h = m->h;
	const int type = m->type;
	int n, any = 0;

	st->raw_speed = h[13];
	st->raw_tempo = h[14];
	st->raw_global_volume = h[19];
	st->raw_pan_separation = h[20];
	st->raw_mixing_volume = (uint8_t)h[21];
	tabby_song_header_values(st, TABBY_SONG_FORMAT_MO3, type);

	st->flags = 0;
	if (type == TABBY_SONG_FORMAT_IT) {
		if (!(m->flags & 0x800))
			st->flags |= TABBY_SONG_OLD_EFFECTS;
		if (!(m->flags & 0x400))
			st->flags |= TABBY_SONG_COMPAT_GXX;
	} else if (type == TABBY_SONG_FORMAT_S3M) {
		st->flags |= TABBY_SONG_OLD_EFFECTS;
	} else if (type == TABBY_SONG_FORMAT_XM) {
		st->flags |= TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX | TABBY_SONG_INSTRUMENTS;
	} else {
		st->flags |= TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	}
	if (m->flags & 0x1)
		st->flags |= TABBY_SONG_LINEAR;
	if (type != TABBY_SONG_FORMAT_XM && (m->flags & 0x200))
		st->flags |= TABBY_SONG_INSTRUMENTS;

	st->restart = (uint8_t)m->restart;
	st->compat = TABBY_COMPAT_ALL;
	st->channel_count = (uint8_t)(m->channels > 255 ? 255 : m->channels);

	for (n = 0; n < TABBY_SONG_CHANNELS; n++) {
		struct tabby_song_channel *c = &q->channels[n];
		const uint8_t vol = h[22 + n], pan = h[86 + n];

		/* the raw bytes keep their defaults; the header holds the file's own */
		c->volume = 64;
		c->pan = 128;
		c->flags = 0;
		if ((uint32_t)n >= m->channels) {
			/* past the header's count the header bytes don't apply */
			c->flags |= TABBY_CHANNEL_MUTED;
			continue;
		}
		if (type == TABBY_SONG_FORMAT_IT)
			c->volume = (uint8_t)(vol > 64 ? 64 : vol);
		if (type != TABBY_SONG_FORMAT_XM) {
			if (pan == 127)
				c->flags |= TABBY_CHANNEL_SURROUND;
			else
				c->pan = pan == 255 ? 256 : pan;
		}
	}

	/* the macro table */
	tabby_song_default_macros(q->macros);
	for (n = 0; n < 16; n++)
		any |= h[150 + n];
	for (n = 0; n < 128; n++)
		any |= h[166 + 2 * n + 1];
	if (any) {
		for (n = 0; n < 16; n++) {
			char *e = (char *)q->macros + 32 * (9 + n);

			/* a write sets the text and its NUL, an empty slot only its first
			 * byte; the rest of the slot keeps the default's bytes */
			if (h[150 + n]) {
				memcpy(e, "F0F0", 4);
				put_hex(e + 4, h[150 + n] - 1u);
				e[6] = 'z';
				e[7] = 0;
			} else {
				e[0] = 0;
			}
		}
		for (n = 0; n < 128; n++) {
			char *e = (char *)q->macros + 32 * (25 + n);

			if (h[166 + 2 * n + 1]) {
				memcpy(e, "F0F0", 4);
				put_hex(e + 4, h[166 + 2 * n + 1] - 1u);
				put_hex(e + 6, h[166 + 2 * n]);
				e[8] = 0;
			} else {
				e[0] = 0;
			}
		}
	}
}

/* Old trackers ignored Zxx (3): applied after the chunks */
static void old_zxx(struct mo3 *m)
{
	tabby_song_sequence *q = m->imp->q;
	const struct tabby_song_settings *st = &q->settings;
	const uint32_t cwtv = st->created_count ? st->created[0] : 0;

	if ((m->type == TABBY_SONG_FORMAT_IT && cwtv >= 0x0100 && cwtv <= 0x0213)
	    || (m->type == TABBY_SONG_FORMAT_S3M
	        && ((cwtv >= 0x3100 && cwtv <= 0x3213) || (cwtv >= 0x1300 && cwtv <= 0x131F)))) {
		int n;

		for (n = 0; n < 128; n++)
			q->macros[32 * (25 + n)] = 0;
	}
}

/* ------------------------------------------------------------------------ */
/* Instruments (6) */

static void envelope(const uint8_t *e, int shift, int xm, struct tabby_song_instrument *ins, int which)
{
	struct tabby_song_envelope *env = &ins->env[which];
	const unsigned sh = 4u * (unsigned)which;
	const unsigned count = e[1];
	unsigned i, n;
	int prev = 0;

	if (e[0] & 0x01)
		ins->flags |= TABBY_INS_ENV_ON << sh;
	if (e[0] & 0x02)
		ins->flags |= TABBY_INS_ENV_SUSTAIN << sh;
	if (e[0] & 0x04)
		ins->flags |= TABBY_INS_ENV_LOOP << sh;
	if (e[0] & 0x20)
		ins->flags |= TABBY_INS_ENV_CARRY << sh;
	if (which == TABBY_ENV_PITCH && (e[0] & 0x10))
		ins->flags |= TABBY_INS_FILTER;
	/* nodes past the stored count keep the instrument's defaults */
	n = count < 25 ? count : 25;
	for (i = 0; i < n; i++) {
		int tick = (int)le16(e + 6 + 4 * i);
		int v = (int16_t)le16(e + 8 + 4 * i);

		if (i > 0 && tick < prev)
			tick = (prev + 1) & 0xFFFF;
		prev = tick;
		v >>= shift;
		env->ticks[i] = tick;
		env->values[i] = (uint8_t)(v < 0 ? 0 : v > 64 ? 64 : v);
	}
	if (xm) {
		env->nodes = (uint8_t)n;
		env->sustain_start = env->sustain_end = (uint8_t)(e[2] < n ? e[2] : n);
		env->loop_start = (uint8_t)(e[4] < n ? e[4] : n);
		env->loop_end = (uint8_t)(e[5] < n ? e[5] : n);
		if (n == 0)
			ins->flags &= ~(TABBY_INS_ENV_ON << sh);
	} else {
		n = count < 2 ? 2 : count > 25 ? 25 : count;
		env->nodes = (uint8_t)n;
		env->filled = (uint8_t)(count < 2 ? 2 - count : 0);
		env->loop_start = (uint8_t)(e[4] < n ? e[4] : n);
		env->loop_end = (uint8_t)(e[5] < env->loop_start ? env->loop_start : e[5] > n ? n : e[5]);
		env->sustain_start = (uint8_t)(e[2] < n ? e[2] : n);
		env->sustain_end = (uint8_t)(e[3] < env->sustain_start ? env->sustain_start
			: e[3] > n ? n : e[3]);
	}
}

/* The IT-rules form of instrument record r (6.2) */
static void instrument_form(struct mo3 *m, const uint8_t *r, struct tabby_song_instrument *ins)
{
	const int xm = m->type == TABBY_SONG_FORMAT_XM;
	const uint8_t *v = r + 4 + 480 + 3 * 106;   /* vibrato, then the rest */
	const uint32_t flags = le32(r);
	const uint32_t fade = le16(v + 4);
	const unsigned mch = v[6], bank = v[7], patch = v[8];
	const unsigned gvol = v[10];
	const uint32_t pan = le16(v + 11);
	const unsigned nna = v[13], pps = v[14], ppc = v[15], dct = v[16], dca = v[17];
	const uint32_t vsw = le16(v + 18), psw = le16(v + 20);
	const unsigned cutoff = v[22], reso = v[23];
	unsigned i;

	ins->flags = 0;
	envelope(r + 4 + 480, 0, xm, ins, TABBY_ENV_VOLUME);
	envelope(r + 4 + 480 + 106, 0, xm, ins, TABBY_ENV_PAN);
	envelope(r + 4 + 480 + 212, 5, xm, ins, TABBY_ENV_PITCH);
	ins->fadeout = fade;
	if (xm) {
		for (i = 0; i < 120; i++) {
			ins->sample_map[i] = 0;
		}
		for (i = 12; i < 108; i++)
			ins->sample_map[i] = (uint16_t)((le16(r + 4 + 4 * (i - 12) + 2) + 1) & 0xFFFF);
		ins->global_volume = 128;
		ins->pan = 128;
		ins->ppc = 60;
		ins->midi_channel_mask = ((flags & 1) && mch < 17) ? 1u << (mch < 15 ? mch : 15) : 0;
		ins->midi_program = patch > 127 ? 127 : (int32_t)patch;
		ins->vib_type = v[0];
		ins->vib_sweep = v[1];
		ins->vib_depth = v[2];
		ins->vib_rate = v[3];
		tabby_xm_fix_envelopes(ins);
		return;
	}
	for (i = 0; i < 120; i++) {
		/* 0-based, from the stored note's low byte */
		const uint32_t note = r[4 + 4 * i];

		ins->note_map[i] = (uint8_t)(note < 120 ? note : i);
		ins->sample_map[i] = (uint16_t)((le16(r + 4 + 4 * i + 2) + 1) & 0xFFFF);
	}
	ins->global_volume = (uint8_t)(m->type == TABBY_SONG_FORMAT_IT ? (gvol > 128 ? 128 : gvol) : 128);
	if (pan <= 256) {
		ins->pan = (uint16_t)pan;
		ins->flags |= TABBY_INS_SET_PAN;
	}
	ins->nna = (uint8_t)(nna % 4);
	ins->dct = (uint8_t)(dct % 4);
	ins->dca = (uint8_t)(dca % 3);
	if (m->imp->ruleset != TABBY_SONG_RULES_IT)
		tabby_bass_note_actions(nna, dct, dca, &ins->nna, &ins->dct, &ins->dca);
	ins->vol_swing = (uint8_t)(vsw > 100 ? 100 : vsw);
	ins->pan_swing = (uint8_t)((psw > 256 ? 256 : psw) / 4);
	{
		const int s = (int8_t)pps;

		ins->pps = (int8_t)(s < -32 ? -32 : s > 32 ? 32 : s);
	}
	ins->ppc = (uint8_t)(ppc > 119 ? 119 : ppc);
	ins->cutoff = (uint8_t)cutoff;
	ins->resonance = (uint8_t)reso;
	if ((flags & 1) || mch > 0) {
		const uint32_t c = mch + 1;

		ins->midi_channel_mask = c <= 16 ? 1u << mch : 0x10000u + c;
	} else {
		ins->midi_channel_mask = 0;
	}
	ins->midi_program = patch;
	ins->midi_bank = bank;
}

/* ------------------------------------------------------------------------ */
/* Sample headers (7.2) */

static uint32_t c5_linear(uint32_t word)
{
	const int32_t s = (int32_t)(uint32_t)(word + 1408u);
	const double x = 8363.0 * sb_f64_exp2((double)s / 1536.0) + 0.5;

	if (!(x < 4294967296.0))
		return 4294967295u;
	return (uint32_t)x;
}

uint32_t tabby_mo3_c5speed(int made_from, int words_hz, uint32_t word, int8_t transpose)
{
	int f = (int8_t)(uint8_t)(word & 0xFF);

	if (made_from == TABBY_SONG_FORMAT_IT || made_from == TABBY_SONG_FORMAT_S3M)
		return words_hz ? word : c5_linear(word);
	if (made_from != TABBY_SONG_FORMAT_MTM)
		f = (int8_t)(uint8_t)((f - 128) & 0xFF);
	return (uint32_t)(8363.0 * sb_f64_exp2(((double)transpose * 128 + f) / 1536.0));
}

static void sample_header(struct mo3 *m, struct tabby_song_sample *s, const uint8_t *r)
{
	const uint32_t word = le32(r);
	const int8_t transpose = (int8_t)r[4];
	const unsigned vol = r[5];
	const uint32_t pan = le16(r + 6);
	const uint32_t flags = le16(r + 20);

	memcpy(s->mo3_record, r, MO3_SMP_RECORD);
	s->tuning = TABBY_TUNING_MO3;
	s->mo3_word = word;
	s->mo3_transpose = transpose;
	s->c5speed = tabby_mo3_c5speed(m->type, m->imp->q->mo3_words_hz, word, transpose);
	s->volume = (uint16_t)((vol > 64 ? 64 : vol) * 4);
	s->raw_volume = (uint8_t)vol;
	if (pan <= 256) {
		s->pan = pan;
		s->flags |= TABBY_SAMPLE_PAN;
	} else {
		s->pan = 0;
	}
	s->length = le32(r + 8);
	s->loop_start = le32(r + 12);
	s->loop_end = le32(r + 16);
	s->sustain_start = le32(r + 27);
	s->sustain_end = le32(r + 31);
	if (flags & 0x10)
		s->flags |= TABBY_SAMPLE_LOOP;
	if (flags & 0x20)
		s->flags |= TABBY_SAMPLE_PINGPONG;
	if (flags & 0x100)
		s->flags |= TABBY_SAMPLE_SUSTAIN;
	if (flags & 0x200)
		s->flags |= TABBY_SAMPLE_SUS_PINGPONG;
	s->vib_type = (uint8_t)(r[22] & 3);
	s->vib_rate = r[23];
	s->vib_depth = r[24];
	s->vib_speed = r[25];
	s->global_volume = (uint8_t)(m->type == TABBY_SONG_FORMAT_IT ? (r[26] > 64 ? 64 : r[26]) : 64);
	s->origin = TABBY_SONG_FORMAT_MO3;
	s->made_from = m->type;
	s->mo3_xm = !(m->flags & 0x8);
}

/* ------------------------------------------------------------------------ */
/* Sample data (7.3 to 7.6) */

struct sdata {
	struct mo3 *m;
	uint32_t n;                  /* sample number */
	struct tabby_song_sample *s;
};

/* Sample n's data, length * channels points of width bytes, zero-filled;
 * NULL when it doesn't fit (the omission is recorded; check imp->nomem) */
static void *data_alloc(struct tabby_import *imp, uint32_t n, size_t bytes)
{
	tabby_song_bank *b = imp->bank;
	void *p = tabby_import_try_alloc(&b->mem, bytes ? bytes : 1);

	if (!p) {
		tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, bytes);
		return NULL;
	}
	b->data_size[n - 1] = bytes ? bytes : 1;
	b->samples[n - 1].data = p;
	return p;
}

/* The lossless codecs (7.4). A stream's bits go from each byte's top bit
 * down. */
struct lbits {
	const uint8_t *d;
	size_t len;
	size_t pos;        /* the next bit */
};

/* One bit, or -1 once the stream is exhausted */
static int lbit(struct lbits *b)
{
	int bit;

	if ((b->pos >> 3) >= b->len)
		return -1;
	bit = (b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
	b->pos++;
	return bit;
}

/* One value: groups of n bits, each followed by a bit that says whether
 * another group comes, then h more bits (1 to 16). Past the end of the
 * stream a read gives nothing and leaves the part it's in. */
static uint32_t lvalue(struct lbits *b, unsigned n, unsigned h)
{
	uint32_t v = 0;
	unsigned k;
	int more;

	/* nearly every value fits in the 25 bits or more that four bytes have
	 * from the current bit on */
	if ((b->pos >> 3) + 4 <= b->len) {
		const uint8_t *p = b->d + (b->pos >> 3);
		uint32_t w = (((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]) << (b->pos & 7);
		unsigned left = 25;

		do {
			v = (v << n) | (w >> (32 - n));
			w <<= n;
			more = (w >> 31) != 0;
			w <<= 1;
			left -= n + 1;
		} while (more && left > n);
		if (!more && left >= h) {
			b->pos += 25 - left + h;
			return (v << h) | (w >> (32 - h));
		}
		v = 0;
	}

	/* a long value or the end of the stream, bit by bit */
	do {
		int bit = 0;

		for (k = 0; k < n; k++) {
			bit = lbit(b);
			if (bit < 0)
				break;
			v = (v << 1) | (uint32_t)bit;
		}
		more = bit < 0 ? 0 : lbit(b);
	} while (more > 0);
	for (k = 0; k < h; k++) {
		const int bit = lbit(b);

		if (bit < 0)
			break;
		v = (v << 1) | (uint32_t)bit;
	}
	return v;
}

/* The place of v's top set bit, or 1 when v is below 4 */
static unsigned top_bit(uint32_t v)
{
#ifdef __GNUC__
	return v < 4 ? 1 : 31 - (unsigned)__builtin_clz(v);
#else
	unsigned c = 1;

	while (v >> (c + 1))
		c++;
	return c;
#endif
}

/* The low B bits of x as a signed number */
static int32_t extend(uint32_t x, unsigned B)
{
	const uint32_t sign = (uint32_t)1 << (B - 1);

	return (int32_t)((x & (2 * sign - 1)) ^ sign) - (int32_t)sign;
}

static void lossless(const uint8_t *d, size_t len, struct tabby_song_sample *s, void *out, int predict)
{
	const int sixteen = (s->flags & TABBY_SAMPLE_16BIT) != 0;
	const unsigned channels = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	const uint32_t length = s->length;
	const unsigned B = sixteen ? 16 : 8;
	const uint32_t mask = sixteen ? 0xFFFFu : 0xFFu;
	const int32_t lo = sixteen ? INT16_MIN : INT8_MIN, hi = sixteen ? INT16_MAX : INT8_MAX;
	struct lbits b;
	unsigned h = sixteen ? 8 : 4, ch;
	int32_t prev = 0, next = 0;

	memset(&b, 0, sizeof(b));
	b.d = d;
	b.len = len;
	for (ch = 0; ch < channels; ch++) {
		uint32_t i;

		for (i = 0; i < length; i++) {
			uint32_t v = lvalue(&b, sixteen && h < 5 ? 2 : 1, h) & mask;
			int sign;
			int32_t point;

			h = (h + top_bit(v)) >> 1;
			sign = (int)(v & 1);
			v >>= 1;
			if (!sign)
				v = ~v & mask;
			/* next is what the next point is a difference from: this one, or a
			 * prediction from it */
			point = extend(v + (uint32_t)next, B);
			next = point;
			if (predict) {
				next = 2 * point + (extend(v, B) >> 1) - prev;
				next = next < lo ? lo : next > hi ? hi : next;
				prev = point;
			}
			if (sixteen)
				((int16_t *)out)[(size_t)i * channels + ch] = (int16_t)point;
			else
				((int8_t *)out)[(size_t)i * channels + ch] = (int8_t)point;
		}
	}
}

#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS) || TABBY_HAS_DECODER(TABBY_DEC_MP3)
/* The decoder context over the import's scratch memory. The decoders get by
 * without some allocations (a buffer they'd only shrink), but for the import
 * any failed one counts, so the result doesn't depend on which it was. */
struct dec_mem {
	struct tabby_song_mem *m;
	int failed;
};

static void *scratch_alloc(void *user, size_t size)
{
	struct dec_mem *d = (struct dec_mem *)user;
	void *p = tabby_song_mem_alloc(d->m, size);

	if (!p)
		d->failed = 1;
	return p;
}

static void scratch_free(void *user, void *p, size_t size)
{
	tabby_song_mem_free(((struct dec_mem *)user)->m, p, size);
}

static void dec_ctx(struct tabby_import *imp, struct dec_mem *dm, struct tabby_dec_ctx *c, int rounding,
	uint32_t cap)
{
	dm->m = &imp->scratch;
	dm->failed = 0;
	memset(c, 0, sizeof(*c));
	c->a.alloc = scratch_alloc;
	c->a.free = scratch_free;
	c->a.user = dm;
	c->outputs = TABBY_DECODE_OUTPUT_S16;
	c->rounding = rounding;
	c->mp3_trim = 0;
	c->max_frames = cap;
}

#endif

#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
struct vput {
	struct tabby_import *imp;
	uint32_t n;
	struct tabby_song_sample *s;
	void *out;
	unsigned channels;
	int sixteen, rule;
	int called;     /* the stream opened: a block came out */
	int failed;     /* the destination didn't fit */
	uint32_t done;
};

/* The destination is allocated when the first block comes out, so a stream
 * that doesn't open costs nothing and an omitted sample was still tried */
static int vorbis_put(void *user, float **pcm, int channels, int frames)
{
	struct vput *v = (struct vput *)user;
	const uint32_t left = v->s->length - v->done;
	const uint32_t n = (uint32_t)frames < left ? (uint32_t)frames : left;
	uint32_t i;
	unsigned c;

	if (!v->called) {
		v->called = 1;
		v->out = data_alloc(v->imp, v->n, (size_t)v->s->length * tabby_song_frame_bytes(v->s));
		if (!v->out) {
			v->failed = 1;
			return 1;
		}
	}
	if ((unsigned)channels == v->channels) {
		for (i = 0; i < n; i++)
			for (c = 0; c < v->channels; c++) {
				const size_t at = (size_t)(v->done + i) * v->channels + c;
				const float x = pcm[c][i];

				if (v->rule == TABBY_SONG_MO3VORBIS_RNE)
					((int16_t *)v->out)[at] = tabby_dec_float_to_s16(x, TABBY_DECODE_ROUND_HALF_EVEN);
				else if (v->sixteen)
					((int16_t *)v->out)[at] = tabby_dec_float_to_s16(x, TABBY_DECODE_ROUND_HALF_AWAY);
				else
					((int8_t *)v->out)[at] = tabby_dec_float_to_s8(x);
			}
	}
	v->done += n;
	return v->done >= v->s->length ? 1 : TABBY_DECODE_OK;
}

#endif

/* 0 done, 1 the stream didn't open (the caller makes it silent), -1 out of
 * memory (the omission recorded, or imp->nomem) */
static int decode_vorbis(struct mo3 *m, uint32_t n, const uint8_t *head, size_t head_len,
	const uint8_t *d, size_t len)
{
#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
	struct tabby_import *imp = m->imp;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	struct tabby_dec_ctx c;
	struct dec_mem dm;
	struct vput v;
	int r;

	if (imp->q->profile.mo3_vorbis == TABBY_SONG_MO3VORBIS_RNE)
		s->flags |= TABBY_SAMPLE_16BIT;
	memset(&v, 0, sizeof(v));
	v.imp = imp;
	v.n = n;
	v.s = s;
	v.channels = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	v.sixteen = (s->flags & TABBY_SAMPLE_16BIT) != 0;
	v.rule = imp->q->profile.mo3_vorbis;
	dec_ctx(imp, &dm, &c, TABBY_DECODE_ROUND_HALF_AWAY, TABBY_DECODE_MAX_FRAMES);
	r = tabby_dec_vorbis_decode_raw(head, head_len, d, len, &c, vorbis_put, &v);
	if (v.failed)
		return -1;
	if (r == TABBY_DECODE_ERR_NOMEM || dm.failed) {
		if (s->data) {
			tabby_song_mem_free(&imp->bank->mem, (void *)s->data, imp->bank->data_size[n - 1]);
			s->data = NULL;
			imp->bank->data_size[n - 1] = 0;
		}
		tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, 0);
		return -1;
	}
	if (r != TABBY_DECODE_OK && !v.called) {
		/* silent, in the record's own width */
		if (!(le16(s->mo3_record + 20) & 0x01))
			s->flags &= ~TABBY_SAMPLE_16BIT;
		return 1;
	}
	if (!v.called && !data_alloc(imp, n, (size_t)s->length * tabby_song_frame_bytes(s)))
		return -1;
	return 0;
#else
	(void)m; (void)n; (void)head; (void)head_len; (void)d; (void)len;
	return 1;
#endif
}

#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
/* MPEG audio frame headers (7.6) */
struct mpeg {
	int version;      /* 1, 2 or 25 */
	int layer;        /* 1..3 */
	uint32_t bitrate, rate;
	int padding, stereo;
};

static int mpeg_header(const uint8_t *p, struct mpeg *h)
{
	static const uint16_t br[2][3][16] = {
		{ /* MPEG-1 */
			{ 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0 },
			{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0 },
			{ 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 },
		},
		{ /* MPEG-2 and 2.5 */
			{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0 },
			{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 },
			{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 },
		},
	};
	static const uint32_t rates[3] = { 44100, 48000, 32000 };
	unsigned v, l, b, r;

	if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0)
		return 0;
	v = (p[1] >> 3) & 3;
	l = (p[1] >> 1) & 3;
	b = p[2] >> 4;
	r = (p[2] >> 2) & 3;
	if (v == 1 || l == 0 || b == 0 || b == 15 || r == 3)
		return 0;
	h->version = v == 3 ? 1 : v == 2 ? 2 : 25;
	h->layer = 4 - (int)l;
	h->bitrate = br[h->version == 1 ? 0 : 1][h->layer - 1][b];
	h->rate = rates[r] / (h->version == 1 ? 1u : h->version == 2 ? 2u : 4u);
	h->padding = (p[2] >> 1) & 1;
	h->stereo = (p[3] >> 6) != 3;
	return 1;
}

static int looks_like_mp3(const uint8_t *d, size_t n)
{
	size_t i = 0;
	struct mpeg h;

	while (i < n) {
		if (n - i >= 10 && memcmp(d + i, "ID3", 3) == 0) {
			uint32_t size = 0;
			int k;

			for (k = 6; k < 10; k++) {
				if (d[i + k] & 0x80)
					return 0;
				size = (size << 7) | d[i + k];
			}
			i += 10 + (size_t)size;
		} else if (n - i >= 16 && memcmp(d + i, "APETAGEX", 8) == 0) {
			i += (size_t)le32(d + i + 12) + 16;
		} else if (n - i >= 3 && (d[i] == 0 || d[i] == 0xFF) && d[i + 1] == 0 && d[i + 2] == 0) {
			i += 3;
		} else if (d[i] == 0) {
			i++;
		} else {
			return n - i >= 4 && mpeg_header(d + i, &h);
		}
	}
	return 1;
}

/* The info frame's size and point count, or 0 when there's none */
static size_t info_frame(const uint8_t *d, size_t n, uint32_t *points)
{
	struct mpeg h;
	size_t size, side, i;

	if (n < 4 || !mpeg_header(d, &h))
		return 0;
	if (h.layer == 1)
		size = ((size_t)12 * h.bitrate * 1000 / h.rate + (size_t)h.padding) * 4;
	else
		size = (size_t)((h.layer == 3 && h.version != 1) ? 72 : 144) * h.bitrate * 1000 / h.rate
			+ (size_t)h.padding;
	side = h.version == 1 ? (h.stereo ? 32 : 17) : (h.stereo ? 17 : 9);
	if (size < side + 8 || n < 4 + side + 4)
		return 0;
	for (i = 2; i < side; i++)
		if (d[4 + i] != 0)
			return 0;
	if (memcmp(d + 4 + side, "Info", 4) != 0 && memcmp(d + 4 + side, "Xing", 4) != 0)
		return 0;
	*points = (uint32_t)(h.layer == 1 ? 384 : (h.layer == 2 || h.version == 1) ? 1152 : 576)
		* (h.stereo ? 2u : 1u);
	return size;
}

#endif

static int decode_mp3(struct mo3 *m, uint32_t n, const uint8_t *d, size_t len)
{
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	struct tabby_import *imp = m->imp;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	const uint32_t delay = le16(s->mo3_record + 39);
	const int bass = imp->q->profile.mo3_mp3 == TABBY_SONG_MO3MP3_BASS;
	struct tabby_dec_ctx c;
	struct dec_mem dm;
	struct tabby_pcm pcm;
	uint32_t points = 0, pad = 0, F, C, length, drop = 0, i;
	uint64_t D = delay;
	size_t skip = 0, frame;
	int16_t *out;
	int r;

	if (!looks_like_mp3(d, len))
		return 1;
	frame = info_frame(d, len, &points);
	if (bass) {
		skip = frame;
	} else if (frame && D >= 2u * (uint64_t)points) {
		D -= 2u * (uint64_t)points;
		skip = frame;
	}
	if (skip > len)
		skip = len;
	dec_ctx(imp, &dm, &c, TABBY_DECODE_ROUND_HALF_AWAY,
		MAX_FRAMES < TABBY_DECODE_MAX_FRAMES ? MAX_FRAMES : TABBY_DECODE_MAX_FRAMES);
	memset(&pcm, 0, sizeof(pcm));
	r = tabby_dec_mp3_decode_raw(d + skip, len - skip, &c, &pcm);
	if (dm.failed && r == TABBY_DECODE_OK)
		tabby_decode_free(&pcm);
	if (r == TABBY_DECODE_ERR_NOMEM || dm.failed) {
		tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, 0);
		return -1;
	}
	if (r != TABBY_DECODE_OK)
		return 1;
	F = pcm.frames;
	C = (uint32_t)pcm.channels;
	s->flags |= TABBY_SAMPLE_16BIT;
	if (C == 2)
		s->flags |= TABBY_SAMPLE_STEREO;
	else
		s->flags &= ~TABBY_SAMPLE_STEREO;
	if (bass) {
		const uint64_t T = (uint64_t)(frame ? points / C : 0) + F;

		pad = frame ? points / C : 0;
		drop = (uint32_t)(D / (2 * C) < T ? D / (2 * C) : T);
		length = s->length < MAX_FRAMES ? s->length : MAX_FRAMES;
	} else {
		if (D > 0 && D < (uint64_t)F * C * 2)
			drop = (uint32_t)(D / (2 * C));
		length = F - drop < s->length ? F - drop : s->length;
	}
	s->length = length;
	out = (int16_t *)data_alloc(imp, n, (size_t)length * C * 2);
	if (!out) {
		tabby_decode_free(&pcm);
		return -1;
	}
	for (i = 0; i < length; i++) {
		/* frame i of the output after the drop: pad zero frames, then the decoded ones */
		const uint64_t at = (uint64_t)i + drop;

		if (at >= pad && at - pad < F)
			memcpy(out + (size_t)i * C, pcm.s16 + (size_t)(at - pad) * C, 2 * C);
	}
	tabby_decode_free(&pcm);
	return 0;
#else
	(void)m; (void)n; (void)d; (void)len;
	return 1;
#endif
}

/* 1 when a partial import left sample n out */
static int omitted(const struct tabby_import *imp, uint32_t n)
{
	const tabby_song_sequence *q = imp->q;
	uint32_t i;

	for (i = 0; i < q->omitted_count; i++)
		if (q->omitted[i].kind == TABBY_SONG_OMIT_SAMPLE && q->omitted[i].index == n)
			return 1;
	return 0;
}

/* Makes sample n silent: its header length of zero points (7.3 step 8) */
static void silent(struct mo3 *m, uint32_t n)
{
	struct tabby_import *imp = m->imp;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];

	if (s->length > MAX_FRAMES)
		s->length = MAX_FRAMES;
	data_alloc(imp, n, (size_t)s->length * tabby_song_frame_bytes(s));
	imp->q->warnings[TABBY_WARN_MO3_SILENCED]++;
}

/* The first pass's walk over the sample data (7.3) for sample n's record r,
 * from file offset *pos: moves *pos past what sample n takes and gives its
 * stream, NULL for none */
static const uint8_t *walk(const struct tabby_rd *rd, const uint8_t *r, uint64_t *pos, uint32_t *len)
{
	const uint32_t flags = le16(r + 20);
	const int32_t csize = (int32_t)le32(r + 35);
	const uint64_t left = rd->len - *pos;

	*len = 0;
	if ((flags & 0xF000) == CMP_NONE && csize == 0) {
		uint64_t frames = le32(r + 8), bytes;

		if (frames > MAX_FRAMES)
			frames = MAX_FRAMES;
		bytes = frames * ((flags & 0x01) ? 2 : 1) * ((flags & 0x400) ? 2 : 1);
		*pos += bytes < left ? bytes : left;
		return NULL;
	}
	if (csize > 0) {
		const uint32_t k = (uint64_t)(uint32_t)csize < left ? (uint32_t)csize : (uint32_t)left;
		const uint8_t *d = rd->d + *pos;

		*pos += k;
		*len = k;
		return d;
	}
	return NULL;
}

/* Sample k's stream, by a walk from the start of the sample data */
static const uint8_t *stream_of(struct mo3 *m, uint32_t k, uint32_t *len)
{
	const struct tabby_rd *rd = &m->imp->rd;
	uint64_t pos = m->sample_at < rd->len ? m->sample_at : rd->len;
	const uint8_t *d = NULL;
	uint32_t i;

	for (i = 1; i <= k; i++)
		d = walk(rd, m->imp->bank->samples[i - 1].mo3_record, &pos, len);
	return d;
}

/* An uncompressed sample cut short by the end of the file: the reader of
 * SPEC-song 8.5 leaves it all zero, but MO3 pads the missing bytes with zeros
 * and keeps the ones that are there */
static void short_pcm(struct tabby_song_sample *s, const uint8_t *d, size_t avail)
{
	const unsigned width = (s->flags & TABBY_SAMPLE_16BIT) ? 2 : 1;
	const unsigned ch = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	const size_t points = (avail + width - 1) / width;
	size_t k;

	for (k = 0; k < points; k++) {
		/* stereo is stored split: every left point, then every right one */
		const size_t at = (k % s->length) * ch + k / s->length;
		const uint8_t lo = d[k * width];
		const uint8_t hi = width == 2 && k * 2 + 1 < avail ? d[k * 2 + 1] : 0;

		if (width == 2)
			((int16_t *)s->data)[at] = (int16_t)(uint16_t)(lo | (hi << 8));
		else
			((int8_t *)s->data)[at] = (int8_t)lo;
	}
}

/* Whether sample n's data, or that of the one it copies, is Vorbis or MP3, which BASS
 * decodes in its own way */
static int bass_decodes(const struct mo3 *m, uint32_t n)
{
	const struct tabby_song_sample *s = m->imp->bank->samples;
	int32_t csize;
	uint32_t cmp;

	if (m->imp->ruleset == TABBY_SONG_RULES_IT)
		return 0;
	while ((csize = (int32_t)le32(s[n - 1].mo3_record + 35)) < 0 && (int64_t)n + csize >= 1)
		n = (uint32_t)((int64_t)n + csize);
	cmp = le16(s[n - 1].mo3_record + 20) & 0xF000;
	return cmp == CMP_VORBIS || cmp == CMP_SHARED || cmp == CMP_MP3;
}

/* Asks the host for sample n's points. The length and format it's asked with are what
 * decoding would give, as far as the record tells. When the answer is no, the record has
 * its own again. */
static int lent(struct mo3 *m, uint32_t n, uint32_t cmp)
{
	struct tabby_song_sample *s = &m->imp->bank->samples[n - 1];
	const uint32_t flags = s->flags, length = s->length;
	const int differs = bass_decodes(m, n);

	if (cmp == CMP_MP3 || differs)
		s->flags |= TABBY_SAMPLE_16BIT;
	if (s->length > MAX_FRAMES)
		s->length = MAX_FRAMES;
	if (tabby_import_borrow(m->imp, n, cmp == CMP_MP3, differs))
		return 1;
	s->flags = flags;
	s->length = length;
	return 0;
}

static int sample_data(struct mo3 *m)
{
	struct tabby_import *imp = m->imp;
	tabby_song_bank *b = imp->bank;
	struct tabby_rd *rd = &imp->rd;
	const uint64_t start = m->sample_at < rd->len ? m->sample_at : rd->len;
	uint64_t pos = start;
	uint32_t n;

	/* first pass: uncompressed samples are read now */
	for (n = 1; n <= m->nsmp; n++) {
		struct tabby_song_sample *s = &b->samples[n - 1];
		const uint32_t flags = le16(s->mo3_record + 20);
		const int32_t csize = (int32_t)le32(s->mo3_record + 35);
		uint64_t next = pos;
		uint32_t len;

		walk(rd, s->mo3_record, &next, &len);
		if ((flags & 0xF000) == CMP_NONE && csize == 0) {
			struct tabby_sr_format f;

			if (s->length == 0)
				continue;
			f.bits = (flags & 0x01) ? 16 : 8;
			f.layout = (flags & 0x400) ? TABBY_SR_STEREO_SPLIT : TABBY_SR_MONO;
			f.big_endian = 0;
			f.encoding = TABBY_SR_SIGNED;
			tabby_rd_seek(rd, (int64_t)pos);
			if (tabby_import_sample_data(imp, n, &f) != 0)
				return -1;
			if (s->data && s->ownership == TABBY_POINTS_OWN && next - pos < b->data_size[n - 1])
				short_pcm(s, rd->d + pos, (size_t)(next - pos));
		}
		pos = next;
	}

	/* second pass */
	pos = start;
	for (n = 1; n <= m->nsmp; n++) {
		struct tabby_song_sample *s = &b->samples[n - 1];
		const uint32_t flags = le16(s->mo3_record + 20);
		const uint32_t cmp = flags & 0xF000;
		const int32_t csize = (int32_t)le32(s->mo3_record + 35);
		uint32_t len;
		const uint8_t *d = walk(rd, s->mo3_record, &pos, &len);

		if (cmp == CMP_NONE && csize == 0)
			continue;
		/* 1: copies of an earlier sample as it now stands */
		if (csize < 0 && (int64_t)n + csize >= 1) {
			const uint32_t from = (uint32_t)((int64_t)n + csize);
			const struct tabby_song_sample *f = &b->samples[from - 1];
			const uint32_t keep = TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO | TABBY_SAMPLE_ADLIB;

			s->length = f->length;
			s->flags = (s->flags & ~keep) | (f->flags & keep);
			memcpy(s->adlib, f->adlib, sizeof(s->adlib));
			if (!(s->flags & TABBY_SAMPLE_ADLIB) && tabby_import_borrow(imp, n, 0, bass_decodes(m, n)))
				continue;
			if (f->data) {
				const size_t bytes = (size_t)f->length * tabby_song_frame_bytes(f);
				void *p = data_alloc(imp, n, bytes);

				if (p)
					memcpy(p, f->data, bytes);
				else if (imp->nomem)
					return -1;
			} else if (omitted(imp, from)) {
				/* a copy of a sample a partial import left without data */
				tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, 0);
			}
			continue;
		}
		/* 2: nothing to decode */
		if (s->length == 0 || !d)
			continue;
		/* 3 */
		s->flags &= ~(TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO);
		if (flags & 0x01)
			s->flags |= TABBY_SAMPLE_16BIT;
		if (flags & 0x400)
			s->flags |= TABBY_SAMPLE_STEREO;
		if (cmp == CMP_DELTA || cmp == CMP_PREDICT) {
			const uint64_t cap = (uint64_t)len * ((s->flags & TABBY_SAMPLE_STEREO) ? 2 : 4);

			if (s->length > cap)
				s->length = (uint32_t)cap;
			if (s->length > MAX_FRAMES)
				s->length = MAX_FRAMES;
		}
		if (cmp != CMP_OPL && lent(m, n, cmp))
			continue;
		if (cmp == CMP_DELTA || cmp == CMP_PREDICT) {
			void *out = data_alloc(imp, n, (size_t)s->length * tabby_song_frame_bytes(s));

			if (!out) {
				if (imp->nomem)
					return -1;
				continue;
			}
			lossless(d, len, s, out, cmp == CMP_PREDICT);
		} else if (cmp == CMP_VORBIS || cmp == CMP_SHARED) {
			const uint8_t *head = NULL;
			size_t head_len = 0;
			int r;

			if (s->length > MAX_FRAMES)
				s->length = MAX_FRAMES;
			if (cmp == CMP_SHARED && s->mo3_shared) {
				const int64_t k = (int64_t)n + s->mo3_shared_index;
				const uint32_t H = le16(s->mo3_record + 39);

				if (H != 0 && k >= 1 && k <= (int64_t)m->nsmp && k != (int64_t)n) {
					uint32_t hl;

					head = stream_of(m, (uint32_t)k, &hl);
					head_len = H;
					if (!head || hl < H) {
						silent(m, n);
						if (imp->nomem)
							return -1;
						continue;
					}
				}
			}
			r = decode_vorbis(m, n, head, head_len, d, len);
			if (r < 0 && imp->nomem)
				return -1;
			if (r > 0)
				silent(m, n);
		} else if (cmp == CMP_MP3) {
			const int r = decode_mp3(m, n, d, len);

			if (r < 0 && imp->nomem)
				return -1;
			if (r > 0)
				silent(m, n);
		} else if (cmp == CMP_OPL) {
			if (len >= 12) {
				memcpy(s->adlib, d, 12);
				s->flags &= ~(TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO);
				if (tabby_import_adlib_placeholder(imp, n) != 0 && imp->nomem)
					return -1;
			}
		} else {
			silent(m, n);
		}
		if (imp->nomem)
			return -1;
	}

	/* the loop fix-up for every sample with data that isn't AdLib */
	for (n = 1; n <= m->nsmp; n++) {
		struct tabby_song_sample *s = &b->samples[n - 1];

		if (s->data && !(s->flags & TABBY_SAMPLE_ADLIB) && s->length > 0)
			tabby_song_loop_fixup(s);
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Detection and the import */

static int header_ok(const uint8_t *d, size_t size)
{
	uint32_t S;

	if (size < 8 || memcmp(d, "MO3", 3) != 0 || d[3] > 5)
		return 0;
	S = le32(d + 4);
	return S > MO3_HEADER && S < 0x20000000u;
}

int tabby_probe_mo3(const void *data, size_t size)
{
	return header_ok((const uint8_t *)data, size);
}

static int chunks(struct mo3 *m, struct mr *r)
{
	tabby_song_sequence *q = m->imp->q;
	struct tabby_song_settings *st = &q->settings;

	while (r->len - r->pos >= 8) {
		const uint8_t *id = r->d + r->pos;
		uint32_t len;
		size_t at, n;

		r->pos += 4;
		len = m32(r);
		if (len >= m->size || m->size - len < r->pos)
			return TABBY_IMPORT_FORMAT;
		at = r->pos;
		mskip(r, len);
		n = r->pos - at;
		if (memcmp(id, "VERS", 4) == 0) {
			const uint8_t *c = r->d + at;

			if (m->type == TABBY_SONG_FORMAT_IT) {
				st->created[0] = n >= 2 ? le16(c) : 0;
				st->created[1] = n >= 4 ? le16(c + 2) : 0;
				st->created_count = 2;
			} else if (m->type == TABBY_SONG_FORMAT_S3M) {
				st->created[0] = n >= 2 ? le16(c) : 0;
				st->created_count = 1;
			} else if (m->type == TABBY_SONG_FORMAT_XM) {
				st->created_count = 1;   /* the chunk is there; its bytes follow */
				st->created_bytes_count = (int)(n < 32 ? n : 32);
				memcpy(st->created_bytes, c, (size_t)st->created_bytes_count);
			} else if (m->type == TABBY_SONG_FORMAT_MTM) {
				st->created[0] = n >= 1 ? c[0] : 0;
				st->created_count = 1;
			}
		} else if (memcmp(id, "PRHI", 4) == 0) {
			if (n >= 1)
				st->highlight_minor = r->d[at];
			if (n >= 2)
				st->highlight_major = r->d[at + 1];
		} else if (memcmp(id, "MIDI", 4) == 0) {
			if (n >= 4896) {
				memcpy(q->macros, r->d + at, 4896);
				st->flags |= TABBY_SONG_EMBED_MIDI;
			}
		}
	}
	return TABBY_IMPORT_OK;
}

static int music(struct mo3 *m)
{
	struct tabby_import *imp = m->imp;
	tabby_song_sequence *q = imp->q;
	struct mr r;
	uint8_t text[8000];
	size_t n, msg;
	uint32_t i;
	int res;

	r.d = m->music;
	r.len = m->music_len;
	r.pos = 0;

	/* 1, 2: title and message */
	n = mstring(&r, text, 31);
	tabby_song_to_utf8(text, n, TABBY_SONG_CP437, 0, q->settings.title, sizeof(q->settings.title));
	msg = mstring(&r, text, sizeof(text));

	/* 3: the header */
	if (r.len - r.pos < MO3_HEADER)
		return TABBY_IMPORT_FORMAT;
	m->h = r.d + r.pos;
	r.pos += MO3_HEADER;
	m->channels = m->h[0];
	m->orders = le16(m->h + 1);
	m->restart = le16(m->h + 3);
	m->patterns = le16(m->h + 5);
	m->tracks = le16(m->h + 7);
	m->ninst = le16(m->h + 9);
	m->nsmp = le16(m->h + 11);
	m->flags = le32(m->h + 15);
	if (m->channels < 1 || m->channels > 127 || m->restart > m->orders || m->ninst >= 256
	    || m->nsmp >= 4000)
		return TABBY_IMPORT_FORMAT;
	m->type = sub_format(m->flags);
	q->profile.made_from = m->type;
	/* a partial import can leave out each pattern, instrument and sample, and the message */
	if (tabby_import_reserve_omissions(imp, m->patterns + m->ninst + m->nsmp + 1) != 0)
		return TABBY_IMPORT_NOMEM;
	if (msg && tabby_import_message(imp, text, msg, TABBY_SONG_CP437) != 0)
		return TABBY_IMPORT_NOMEM;
	memcpy(q->facts, m->h, MO3_HEADER);
	q->facts_len = MO3_HEADER;
	q->mo3_words_hz = m->version == 5 || !(m->flags & 1);
	song_values(m);

	/* 4: orders */
	q->order_length = m->orders < 256 ? m->orders : 256;
	memset(q->orders, 255, sizeof(q->orders));
	for (i = 0; i < m->orders; i++) {
		const unsigned o = m8(&r);

		if (i < 256)
			q->orders[i] = (uint8_t)o;
	}
	if (m->orders > 256)
		q->warnings[TABBY_WARN_MO3_ORDERS]++;

	/* 5..7: the patterns and tracks */
	if (tabby_import_pattern_slots(imp, m->patterns ? m->patterns : 1) != 0)
		return TABBY_IMPORT_NOMEM;
	res = read_tracks(m, &r);
	if (res != TABBY_IMPORT_OK)
		return res;

	/* 8: instruments */
	if (tabby_import_instrument_slots(imp, m->ninst) != 0)
		return TABBY_IMPORT_NOMEM;
	if (m->ninst) {
		imp->ins->mo3_records = (uint8_t *)tabby_import_alloc(imp, &imp->ins->mem,
			(size_t)TABBY_MO3_INS_BYTES * m->ninst);
		if (!imp->ins->mo3_records)
			return TABBY_IMPORT_NOMEM;
	}
	for (i = 1; i <= m->ninst; i++) {
		uint8_t name[31], file[15];
		size_t nn, fn = 0;
		const int mode = m->type == TABBY_SONG_FORMAT_XM || (m->flags & 0x200);
		struct tabby_song_instrument *ins;

		nn = mstring(&r, name, sizeof(name));
		if (m->version == 5)
			fn = mstring(&r, file, sizeof(file));
		if (r.len - r.pos < MO3_INS_RECORD)
			return TABBY_IMPORT_FORMAT;
		memcpy(imp->ins->mo3_records + (size_t)MO3_INS_RECORD * (i - 1), r.d + r.pos, MO3_INS_RECORD);
		r.pos += MO3_INS_RECORD;
		{
			/* the names, kept in both modes */
			char *names = (char *)imp->ins->mo3_records + (size_t)MO3_INS_RECORD * m->ninst
				+ (size_t)2 * TABBY_SONG_TEXT_MAX * (i - 1);

			tabby_song_to_utf8(name, nn, TABBY_SONG_CP437, 0, names, TABBY_SONG_TEXT_MAX);
			tabby_song_to_utf8(file, fn, TABBY_SONG_CP437, 0, names + TABBY_SONG_TEXT_MAX,
				TABBY_SONG_TEXT_MAX);
		}
		if (!mode)
			continue;
		ins = tabby_import_instrument(imp, i);
		if (!ins) {
			if (imp->nomem)
				return TABBY_IMPORT_NOMEM;
			continue;
		}
		tabby_song_to_utf8(name, nn, TABBY_SONG_CP437, 0, ins->name, sizeof(ins->name));
		tabby_song_to_utf8(file, fn, TABBY_SONG_CP437, 0, ins->filename, sizeof(ins->filename));
		ins->name_blank = nn == 0;
		instrument_form(m, imp->ins->mo3_records + (size_t)MO3_INS_RECORD * (i - 1), ins);
	}

	/* 9: samples */
	if (tabby_import_samples(imp, m->nsmp) != 0)
		return TABBY_IMPORT_NOMEM;
	for (i = 1; i <= m->nsmp; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i - 1];
		uint8_t name[31], file[21];
		size_t nn, fn = 0;

		nn = mstring(&r, name, sizeof(name));
		if (m->version == 5)
			fn = mstring(&r, file, sizeof(file));
		if (r.len - r.pos < MO3_SMP_RECORD)
			return TABBY_IMPORT_FORMAT;
		tabby_song_to_utf8(name, nn, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
		tabby_song_to_utf8(file, fn, TABBY_SONG_CP437, 0, s->filename, sizeof(s->filename));
		s->name_blank = nn == 0;
		sample_header(m, s, r.d + r.pos);
		r.pos += MO3_SMP_RECORD;
		if (m->version == 5 && (le16(s->mo3_record + 20) & 0xF000) == CMP_SHARED) {
			s->mo3_shared = 1;
			s->mo3_shared_index = (int16_t)m16(&r);
		}
	}

	/* XM auto-vibrato: each instrument's to the samples its map names */
	if (m->type == TABBY_SONG_FORMAT_XM) {
		for (i = 1; i <= m->ninst; i++) {
			const uint8_t *rec = imp->ins->mo3_records + (size_t)MO3_INS_RECORD * (i - 1);
			uint8_t raw[4];
			int vib[4], k;

			memcpy(raw, rec + 4 + 480 + 318, 4);
			tabby_xm_autovib(raw, vib);
			/* the notes the XM form maps, 12..107, from the record so an
			 * instrument a partial import left out still counts */
			for (k = 12; k < 108; k++) {
				const uint32_t sn = (le16(rec + 4 + 4 * (k - 12) + 2) + 1) & 0xFFFF;

				if (sn >= 1 && sn <= m->nsmp) {
					struct tabby_song_sample *s = &imp->bank->samples[sn - 1];

					s->vib_type = (uint8_t)vib[0];
					s->vib_rate = (uint8_t)vib[1];
					s->vib_depth = (uint8_t)vib[2];
					s->vib_speed = (uint8_t)vib[3];
				}
			}
		}
	}

	/* 10: plugin data */
	if ((m->flags & 0x100000) && r.pos < r.len) {
		const unsigned pf = m8(&r);

		if (pf & 1)
			mskip(&r, 4 * (uint64_t)m->channels);
		while (r.pos < r.len) {
			uint32_t len;

			if (m8(&r) == 0)
				break;
			len = m32(&r);
			if (len >= m->size || m->size - len < r.pos)
				return TABBY_IMPORT_FORMAT;
			mskip(&r, len);
		}
	}

	/* 11: chunks */
	res = chunks(m, &r);
	if (res != TABBY_IMPORT_OK)
		return res;
	old_zxx(m);
	return TABBY_IMPORT_OK;
}

int tabby_import_mo3(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct mo3 ms, *m = &ms;
	const uint8_t *in;
	size_t in_len, used = 0;
	int res;

	memset(m, 0, sizeof(*m));
	m->imp = imp;
	if (!header_ok(rd->d, rd->len))
		return TABBY_IMPORT_NOT_MINE;
	m->version = rd->d[3];
	m->size = le32(rd->d + 4);
	if (m->version == 5) {
		const uint32_t P = rd->len >= 12 ? le32(rd->d + 8) : 0;

		if (rd->len < 12 || rd->len - 12 < P)
			return TABBY_IMPORT_FORMAT;
		in = rd->d + 12;
		in_len = P;
		m->sample_at = 12 + (uint64_t)P;
	} else {
		in = rd->d + 8;
		in_len = rd->len - 8;
	}

	q->profile.format = TABBY_SONG_FORMAT_MO3;
	q->profile.codepage = TABBY_SONG_CP437;
	q->profile.mo3_vorbis = imp->ruleset == TABBY_SONG_RULES_IT ? TABBY_SONG_MO3VORBIS_SCHISM
		: TABBY_SONG_MO3VORBIS_RNE;
	q->profile.mo3_mp3 = imp->ruleset == TABBY_SONG_RULES_IT ? TABBY_SONG_MO3MP3_SCHISM
		: TABBY_SONG_MO3MP3_BASS;

	/* the unpacked music data: essential, in scratch memory */
	m->music = (uint8_t *)tabby_import_alloc(imp, &imp->scratch, m->size);
	if (!m->music)
		return TABBY_IMPORT_NOMEM;
	m->music_len = unpack(in, in_len, m->music, m->size, &used);
	if (m->version < 5) {
		m->sample_at = 8 + (uint64_t)used;
		if (m->music_len != m->size) {
			tabby_song_mem_free(&imp->scratch, m->music, m->size);
			return TABBY_IMPORT_FORMAT;
		}
	}

	res = music(m);
	if (res == TABBY_IMPORT_OK && !imp->structure_only && sample_data(m) != 0)
		res = TABBY_IMPORT_NOMEM;
	tabby_song_mem_free(&imp->scratch, m->music, m->size);
	if (res == TABBY_IMPORT_OK && imp->nomem)
		res = TABBY_IMPORT_NOMEM;
	return res;
}
