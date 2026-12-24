/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player's saved states (SPEC-player-it-seek 5.7, 5.8).
 *
 * A state is a 40-byte header and a payload. The payload is a stream of
 * fixed-width little-endian fields with its runs of zero bytes squeezed out.
 * The tables below list the stored fields; the header's layout identifier is
 * a hash of the tables, so it changes with them. */

#include <stddef.h>
#include <string.h>

#include "player/it/it.h"

#define HEADER 40
#define FORMAT 1
#define NO_PATTERN 0xFFFFu
#define NO_ORDER (-1)
#define LIST_MAX (1u << 20)

/* bit 1 is kept for an OPL section */
enum { FLAG_NO_DATA = 1, FLAG_TRACKER_MUTE = 4, FLAG_TRACKER_COMPAT = 8 };

static const uint8_t magic[4] = { 'T', 'b', 'I', 'S' };

/* ------------------------------------------------------------------------ */
/* The field tables */

struct field {
	const char *name;
	size_t offset;
	uint8_t size;          /* of one element in memory */
	uint8_t width;         /* of one element in the stream */
	uint8_t count;
	int64_t lo, hi;        /* the values it can hold */
};

#define S31 2147483647LL
#define U32 4294967295LL
#define S62 (1LL << 62)
/* The longest step a voice can have: 2^31 Hz, at the lowest output rate. The mixer counts
 * on it when it works out how far a run goes. */
#define STEP_MAX ((1LL << 62) / 2000)
#define NAMED(name, type, member, width, count, lo, hi) \
	{ name, offsetof(type, member), sizeof(((type *)0)->member) / (count), width, count, lo, hi }
#define FIELD(type, member, width, count, lo, hi) NAMED(#member, type, member, width, count, lo, hi)

#define P(member, width, count, lo, hi) FIELD(struct it_player, member, width, count, lo, hi)
/* a field of the player's engine, named for the layout identifier */
#define E(name, member, width, count, lo, hi) NAMED(#name, struct it_player, en.member, width, count, lo, hi)
static const struct field play_fields[] = {
	P(loops, 4, 1, -1, S31),
	P(ended, 1, 1, 0, 1),
	P(rendered_since, 1, 1, 0, 1),
	P(fade_left, 2, 1, 0, 65535),
	P(fade_len, 2, 1, 0, 65535),
	P(delivered, 8, 1, 0, INT64_MAX),
	P(section_offset, 8, 1, 0, INT64_MAX),
	P(reported_order, 2, 1, -1, 255),
	P(reported_row, 2, 1, 0, 65535),
	E(speed, t.speed, 1, 1, 0, 255),
	E(tempo, tempo, 1, 1, 0, 255),
	E(gvol, gvol, 2, 1, 0, 512),
	E(pgvol, pgvol, 2, 1, 0, 512),
	E(remain, t.remain, 4, 1, 0, U32),
	E(extra, t.extra, 4, 1, 0, 65535),
	P(repeats, 4, 1, -65535, 65535),
	P(cur_order, 2, 1, 0, 256),
	P(cur_row, 2, 1, 0, 65535),
	P(next_order, 4, 1, 0, U32),
	P(next_row, 4, 1, 0, U32),
	P(break_row, 4, 1, 0, U32),
	P(wraps, 4, 1, 0, U32),
	E(first, t.first, 1, 1, 0, 1),
	E(row_pass, t.row_pass, 1, 1, 0, 1),
	P(loop_running, 1, 1, 0, 1),
	E(last_moved, last_moved, 2, 1, -1, IT_VOICES - 1),
	E(rng, rng, 4, 1, 0, U32),
	E(tick_len, t.tick_len, 4, 1, 0, 1 << 24),
	P(frames_left, 4, 1, 0, 1 << 24),
	P(stopped, 1, 1, 0, 1),
	P(start_count, 4, 1, 0, S31),
	P(mode, 1, 1, 0, TABBY_MODE_ROW),
	P(loop_pattern, 4, 1, 0, 65535),
	P(passes, 4, 1, -1, S31),
	P(entering, 1, 1, 0, 1),
	P(queued, 2, 1, -1, 255),
	P(jumped, 1, 1, 0, 1),
	P(locked, 1, 1, 0, 1),
	P(next_speed, 1, 1, 0, 255),
	E(dry, dry, 4, 2, -S31 - 1, S31),
	P(rec.loop_rows, 4, 1, 0, U32),
	E(midi_started, midi.started, 1, 1, 0, 1),
	E(last_cells_row, midi.last_cells_row, 4, 1, -1, 65535),
	E(prog, midi.prog, 2, 16, 0, 255),
	E(bank_msb, midi.bank_msb, 1, 16, 0, 127),
	E(bank_lsb, midi.bank_lsb, 1, 16, 0, 127),
};

#define T(member, width, count, lo, hi) FIELD(struct it_midi_track, member, width, count, lo, hi)
static const struct field track_fields[] = {
	T(note, 1, 1, 0, 255),
	T(vel, 1, 1, 0, 255),
	T(ins, 2, 1, 0, 65535),
	T(have_cell, 1, 1, 0, 1),
	T(cell.note, 2, 1, 0, 65535),
	T(cell.instrument, 2, 1, 0, 65535),
	T(cell.vt, 1, 1, 0, 255),
	T(cell.vp, 1, 1, 0, 255),
	T(cell.ft, 1, 1, 0, 255),
	T(cell.fp, 1, 1, 0, 255),
};

/* Fields an idle voice leaves at a value other than 0 come together at the
 * end, so its zeros squeeze into one run */
#define V(member, width, count, lo, hi) FIELD(struct it_voice, member, width, count, lo, hi)
static const struct field voice_fields[] = {
	V(pos, 8, 1, -S62, S62),
	V(inc, 8, 1, -STEP_MAX, STEP_MAX),
	V(plen, 4, 1, 0, U32),
	V(loop_start, 4, 1, 0, U32),
	V(loop_end, 4, 1, 0, U32),
	V(c5, 4, 1, 0, U32),
	V(smp, 2, 1, 0, 65535),
	V(ins, 2, 1, 0, 65535),
	V(has_data, 1, 1, 0, 1),
	V(wrapped, 1, 1, 0, 1),
	V(freq, 4, 1, -S31 - 1, S31),
	V(ptarget, 4, 1, -S31 - 1, S31),
	V(pins, 1, 1, 0, 255),
	V(ivol, 2, 1, 0, 1024),
	V(last_ivol, 2, 1, 0, 1024),
	V(vswing, 2, 1, -512, 512),
	V(pswing, 2, 1, -512, 512),
	V(fade, 4, 1, 0, 65536),
	V(span, 2, 1, 0, 65535),
	V(env, 4, 3, 0, 1 << 24),
	V(fvol, 4, 1, -(1 << 24), 1 << 24),
	V(fpan, 4, 1, -(1 << 24), 1 << 24),
	V(calc, 4, 1, -(1 << 24), 1 << 24),
	V(tgt, 4, 2, -(1 << 17), 1 << 17),
	V(cur, 4, 2, -(1 << 19), 1 << 19),
	V(step, 4, 2, -S31 - 1, S31),
	V(acc, 4, 2, -S31 - 1, S31),
	V(rampn, 4, 1, 0, 1 << 24),
	V(fa, 4, 1, -S31 - 1, S31),
	V(fb, 4, 1, -S31 - 1, S31),
	V(fc, 4, 1, -S31 - 1, S31),
	V(hist, 4, 4, -S31 - 1, S31),
	V(tail, 4, 2, -S31 - 1, S31),
	V(nna, 1, 1, 0, 255),
	V(vib_type, 1, 1, 0, 255),
	V(vib_speed, 1, 1, 0, 255),
	V(vib_depth, 2, 1, 0, 4096),
	V(trem_type, 1, 1, 0, 255),
	V(trem_speed, 1, 1, 0, 255),
	V(trem_depth, 2, 1, 0, 4096),
	V(trem_pos, 4, 1, -S31, S31),
	V(trem_delta, 4, 1, -65536, 65536),
	V(pbr_type, 1, 1, 0, 255),
	V(pbr_speed, 1, 1, 0, 255),
	V(pbr_depth, 2, 1, 0, 4096),
	V(pbr_pos, 4, 1, -S31, S31),
	V(pbr_delta, 4, 1, -65536, 65536),
	V(pbr_held, 4, 1, -65536, 65536),
	V(avib_depth, 4, 1, 0, 1 << 24),
	V(avib_pos, 4, 1, 0, S31),
	V(delay, 4, 1, -(1 << 24), 1 << 24),
	V(cut, 4, 1, -(1 << 24), 1 << 24),
	V(retrig, 4, 1, -S31 - 1, 1 << 24),
	V(tremor, 1, 1, 0, 255),
	V(pl_count, 1, 1, 0, 255),
	V(pl_row, 2, 1, 0, 65535),
	V(ns_count, 4, 1, 0, U32),
	V(ns_speed, 1, 1, 0, 255),
	V(ns_step, 1, 1, 0, 255),
	V(m_vslide, 1, 1, 0, 255),
	V(m_d, 1, 1, 0, 255),
	V(m_ef, 2, 1, 0, 1023),
	V(m_g, 2, 1, 0, 1023),
	V(m_i, 1, 1, 0, 255),
	V(m_j, 1, 1, 0, 255),
	V(m_n, 1, 1, 0, 255),
	V(m_p, 1, 1, 0, 255),
	V(m_q, 1, 1, 0, 255),
	V(m_s, 1, 1, 0, 255),
	V(m_t, 1, 1, 0, 255),
	V(m_w, 1, 1, 0, 255),
	V(m_offset, 4, 1, 0, U32),
	V(macro, 1, 1, 0, 255),
	V(r_note, 1, 1, 0, 255),
	V(r_ins, 2, 1, 0, 65535),
	V(r_vt, 1, 1, 0, 255),
	V(r_vp, 1, 1, 0, 255),
	V(r_ft, 1, 1, 0, 255),
	V(r_fp, 1, 1, 0, 255),
	V(lastins, 4, 1, IT_NO_LAST, 65535),
	V(rowcmd, 1, 1, 0, 2),
	V(owner, 1, 1, 0, IT_CHANNELS),
	V(reso, 1, 1, 0, 255),
	V(flags, 4, 1, 0, (1 << 26) - 1),
	V(old_flags, 4, 1, 0, (1 << 26) - 1),
	V(vib_pos, 1, 1, 0, 255),
	V(cvol, 1, 1, 0, 255),
	V(pan, 2, 1, -32768, 32767),
	V(vol, 2, 1, 0, 1024),
	V(cutoff, 1, 1, 0, 255),
	V(note, 1, 1, 0, 255),
	V(pnote, 1, 1, 0, 255),
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static uint32_t fnv(uint32_t h, const void *data, size_t n)
{
	const uint8_t *d = (const uint8_t *)data;

	while (n--)
		h = (h ^ *d++) * 0x01000193u;
	return h;
}

static uint32_t layout_table(uint32_t h, const struct field *f, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		const uint8_t shape[2] = { f[i].width, f[i].count };

		h = fnv(h, f[i].name, strlen(f[i].name) + 1);
		h = fnv(h, shape, 2);
	}
	return h;
}

/* The layout identifier: the tables' names, widths and order, and the
 * limits the stream's shape depends on */
static uint32_t layout_id(void)
{
	static const uint8_t limits[] = { FORMAT, IT_CHANNELS, IT_VOICES >> 8, IT_VOICES & 255 };
	uint32_t h = fnv(0x811C9DC5u, limits, sizeof(limits));

	h = layout_table(h, play_fields, COUNT(play_fields));
	h = layout_table(h, track_fields, COUNT(track_fields));
	return layout_table(h, voice_fields, COUNT(voice_fields));
}

static int64_t load_value(const struct field *f, const void *base, int i)
{
	const uint8_t *p = (const uint8_t *)base + f->offset + (size_t)i * f->size;

	switch (f->size) {
	case 1:
		return *p;
	case 2: {
		uint16_t x;
		memcpy(&x, p, 2);
		return x;
	}
	case 4: {
		uint32_t x;
		int32_t s;
		memcpy(&x, p, 4);
		memcpy(&s, p, 4);
		/* an int whose range starts at 0 and that holds a negative value
		 * reads as one past any limit but a full 32-bit one */
		return f->lo < 0 ? (int64_t)s : (int64_t)x;
	}
	default: {
		int64_t x;
		memcpy(&x, p, 8);
		return x;
	}
	}
}

static void store_value(const struct field *f, void *base, int i, int64_t v)
{
	uint8_t *p = (uint8_t *)base + f->offset + (size_t)i * f->size;

	switch (f->size) {
	case 1:
		*p = (uint8_t)v;
		break;
	case 2: {
		const uint16_t x = (uint16_t)v;
		memcpy(p, &x, 2);
		break;
	}
	case 4: {
		const uint32_t x = (uint32_t)v;
		memcpy(p, &x, 4);
		break;
	}
	default:
		memcpy(p, &v, 8);
		break;
	}
}

/* ------------------------------------------------------------------------ */
/* The payload's encoding (seek 5.4): a varint n, even for n / 2 literal
 * bytes, odd for n / 2 zeros */

struct writer {
	uint8_t *out;          /* NULL to count only */
	size_t len;
	uint32_t raw;
	uint32_t zeros;
	uint8_t lit[128];
	uint32_t nlit;
	int bad;               /* a value outside its field's range */
};

static void out_byte(struct writer *w, unsigned b)
{
	if (w->out)
		w->out[w->len] = (uint8_t)b;
	w->len++;
}

static void out_varint(struct writer *w, uint32_t n)
{
	while (n >= 0x80) {
		out_byte(w, (n & 0x7F) | 0x80);
		n >>= 7;
	}
	out_byte(w, n);
}

static void flush_literal(struct writer *w)
{
	uint32_t i;

	if (!w->nlit)
		return;
	out_varint(w, w->nlit << 1);
	for (i = 0; i < w->nlit; i++)
		out_byte(w, w->lit[i]);
	w->nlit = 0;
}

static void literal(struct writer *w, unsigned b)
{
	w->lit[w->nlit++] = (uint8_t)b;
	if (w->nlit == sizeof(w->lit))
		flush_literal(w);
}

static void flush_zeros(struct writer *w)
{
	if (w->zeros >= 4) {
		flush_literal(w);
		out_varint(w, w->zeros << 1 | 1);
	} else {
		uint32_t i;

		for (i = 0; i < w->zeros; i++)
			literal(w, 0);
	}
	w->zeros = 0;
}

static void put(struct writer *w, uint64_t v, int width)
{
	int i;

	for (i = 0; i < width; i++, v >>= 8) {
		w->raw++;
		if (!(v & 255)) {
			w->zeros++;
			continue;
		}
		if (w->zeros)
			flush_zeros(w);
		literal(w, (unsigned)(v & 255));
	}
}

static void put_table(struct writer *w, const struct field *f, size_t n, const void *base)
{
	size_t k;
	int i;

	for (k = 0; k < n; k++)
		for (i = 0; i < f[k].count; i++) {
			const int64_t v = load_value(&f[k], base, i);

			if (v < f[k].lo || v > f[k].hi)
				w->bad = 1;
			put(w, (uint64_t)v, f[k].width);
		}
}

struct stream {
	const uint8_t *p, *end;
	uint32_t literal, zeros;
	uint32_t raw;
	int bad;
};

static unsigned get_byte(struct stream *s)
{
	if (s->bad)
		return 0;
	if (!s->literal && !s->zeros) {
		uint64_t n = 0;
		int i;

		for (i = 0;; i++) {
			unsigned b;

			if (i == 5 || s->p == s->end) {
				s->bad = 1;
				return 0;
			}
			b = *s->p++;
			n |= (uint64_t)(b & 0x7F) << (7 * i);
			if (!(b & 0x80))
				break;
		}
		if (n > 0xFFFFFFFFull || n < 2 || (!(n & 1) && (n >> 1) > (uint64_t)(s->end - s->p))) {
			s->bad = 1;
			return 0;
		}
		if (n & 1)
			s->zeros = (uint32_t)(n >> 1);
		else
			s->literal = (uint32_t)(n >> 1);
	}
	s->raw++;
	if (s->zeros) {
		s->zeros--;
		return 0;
	}
	s->literal--;
	return *s->p++;
}

static uint64_t get(struct stream *s, int width)
{
	uint64_t v = 0;
	int i;

	for (i = 0; i < width; i++)
		v |= (uint64_t)get_byte(s) << (8 * i);
	return v;
}

/* One value of a field, sign-extended when the field can be negative; an
 * out-of-range one spoils the stream */
static int64_t get_field(struct stream *s, const struct field *f)
{
	uint64_t u = get(s, f->width);
	int64_t v;

	if (f->lo < 0 && f->width < 8 && (u >> (8 * f->width - 1)) & 1)
		u |= ~(uint64_t)0 << (8 * f->width);
	memcpy(&v, &u, 8);
	if (v < f->lo || v > f->hi) {
		s->bad = 1;
		return f->lo > 0 ? f->lo : 0;
	}
	return v;
}

static void get_table(struct stream *s, const struct field *f, size_t n, void *base)
{
	size_t k;
	int i;

	for (k = 0; k < n; k++)
		for (i = 0; i < f[k].count; i++)
			store_value(&f[k], base, i, get_field(s, &f[k]));
}

/* ------------------------------------------------------------------------ */
/* Save */

static void put32(uint8_t *p, uint32_t v)
{
	int i;

	for (i = 0; i < 4; i++)
		p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t state_flags(const struct it_player *ip)
{
	return (ip->recs[0].bank && ip->recs[0].bank->structure_only ? FLAG_NO_DATA : 0)
		| (ip->tracker_mute ? FLAG_TRACKER_MUTE : 0) | (ip->en.tracker_compat ? FLAG_TRACKER_COMPAT : 0);
}

static uint32_t pattern_code(const struct it_player *ip, uint32_t pattern)
{
	const int32_t rows = pattern < 240 ? ip->itr.pat[pattern].rows : -1;

	return rows < 0 ? NO_PATTERN : (uint32_t)rows;
}

static uint32_t pattern_width(const struct it_player *ip, uint32_t pattern)
{
	return pattern < 240 ? ip->itr.pat[pattern].width : 0;
}

static uint32_t rows_of(const struct it_player *ip, uint32_t o)
{
	return ip->rec.row_at[o + 1] - ip->rec.row_at[o];
}

static void write_payload(const struct it_player *ip, uint64_t mute, uint64_t solo, struct writer *w)
{
	const struct it_record *r = &ip->rec;
	uint32_t i;
	int k;

	/* the match block (seek 5.8) */
	put(w, ip->cur_pattern, 1);
	put(w, pattern_code(ip, ip->cur_pattern), 2);
	put(w, pattern_width(ip, ip->cur_pattern), 2);
	put(w, r->orders, 2);
	for (i = 0; i < r->orders; i++) {
		put(w, ip->itr.orders[i], 1);
		put(w, rows_of(ip, i), 2);
	}

	put_table(w, play_fields, COUNT(play_fields), ip);
	for (k = 0; k < 4; k++) {
		const float f = k < 2 ? ip->last_frame[k] : ip->fade_src[k - 2];
		uint32_t bits;

		memcpy(&bits, &f, 4);
		put(w, bits, 4);
	}
	put(w, ip->tracker_mute ? ip->mutes : mute, 8);
	put(w, ip->tracker_mute ? ip->remembered : solo, 8);
	put(w, (uint64_t)ip->nmix, 2);
	for (k = 0; k < ip->nmix; k++)
		put(w, ip->mixlist[k], 1);
	for (k = 0; k < IT_CHANNELS; k++)
		put_table(w, track_fields, COUNT(track_fields), &ip->mt[k]);
	for (k = 0; k < IT_VOICES; k++)
		put_table(w, voice_fields, COUNT(voice_fields), &ip->v[k]);
	for (i = 0; i < (r->total + 7) / 8; i++)
		put(w, r->bits[i], 1);
	put(w, r->count, 4);
	for (i = 0; i < r->count; i++) {
		put(w, r->list[i].order, 2);
		put(w, r->list[i].row, 2);
		put(w, r->list[i].hash, 8);
	}
	if (w->zeros)
		flush_zeros(w);
	flush_literal(w);
}

size_t it_player_save(const struct it_player *ip, uint64_t mute, uint64_t solo, void *buf, size_t size)
{
	uint8_t *out = (uint8_t *)buf;
	struct writer w;
	uint32_t payload;

	memset(&w, 0, sizeof(w));
	write_payload(ip, mute, solo, &w);
	if (w.bad || w.len > 0x40000000u)
		return 0;
	if (!out || size < HEADER + w.len)
		return HEADER + w.len;
	payload = (uint32_t)w.len;
	memset(&w, 0, sizeof(w));
	w.out = out + HEADER;
	write_payload(ip, mute, solo, &w);
	memcpy(out, magic, 4);
	put32(out + 4, FORMAT);
	put32(out + 8, layout_id());
	put32(out + 12, state_flags(ip));
	put32(out + 16, (uint32_t)ip->q->settings.identity);
	put32(out + 20, (uint32_t)(ip->q->settings.identity >> 32));
	put32(out + 24, ip->en.rate);
	put32(out + 28, w.raw);
	put32(out + 32, payload);
	put32(out + 36, fnv(fnv(0x811C9DC5u, out, 36), out + HEADER, payload));
	return HEADER + payload;
}

/* ------------------------------------------------------------------------ */
/* Load */

/* What the check pass learns and the commit pass uses */
struct match {
	uint32_t orders;
	uint8_t entry[256];
	uint32_t row_at[257];  /* the saved record's layout */
	int map[256];          /* the loading order of each saved one, or NO_ORDER */
	uint32_t kept;         /* loop-list entries whose order is matched */
};

static uint32_t saved_rows(const struct match *m, uint32_t o)
{
	return m->row_at[o + 1] - m->row_at[o];
}

struct sides {
	const struct it_player *ip;
	const struct match *m;
};

static int alike(const void *ctx, uint32_t saved, uint32_t loading)
{
	const struct sides *s = (const struct sides *)ctx;

	return s->m->entry[saved] == s->ip->itr.orders[loading]
		&& saved_rows(s->m, saved) == rows_of(s->ip, loading);
}

/* Pairs the saved orders with the loading song's by their common prefix and
 * suffix (seek 5.8) */
static void match_orders(const struct it_player *ip, struct match *m)
{
	struct sides s;

	s.ip = ip;
	s.m = m;
	tabby_match_orders(m->orders, ip->rec.orders, alike, &s, m->map);
}

static uint32_t map_order(const struct match *m, uint32_t o)
{
	return o < m->orders && m->map[o] != NO_ORDER ? (uint32_t)m->map[o] : o;
}

static void stop(struct it_voice *v)
{
	int k;

	v->pos = 0;
	v->plen = 0;
	v->rampn = 0;
	v->has_data = 0;
	v->flags &= ~IT_F_BACKWARDS;
	for (k = 0; k < 2; k++)
		v->cur[k] = v->tgt[k] = v->step[k] = v->tail[k] = 0;
}

void it_voice_recheck(const struct it_engine *en, struct it_voice *v)
{
	const struct tabby_song_sample *S = it_voice_sample(en, v);

	if (v->ins && !it_voice_instrument(en, v)) {
		stop(v);
		return;
	}
	if (v->has_data && (!S || !S->data || S->length < v->plen
	    || ((v->flags & IT_F_LOOP) && S->length < v->loop_end)))
		stop(v);
}

/* Reads the whole payload. With commit 0 nothing in the player changes and
 * the result says whether the state fits; with commit 1 the values go in
 * place. */
static int read_payload(struct it_player *ip, struct match *m, const uint8_t *payload, uint32_t size,
	uint32_t raw, int commit, uint64_t *mute, uint64_t *solo)
{
	struct it_record *r = &ip->rec;
	struct stream s;
	uint32_t pattern, rows, width, i, count, n;
	uint32_t cur_row = 0, tick_len = 0, fade_left = 0;
	uint64_t u;
	size_t k;
	int j;

	memset(&s, 0, sizeof(s));
	s.p = payload;
	s.end = payload + size;

	pattern = (uint32_t)get(&s, 1);
	rows = (uint32_t)get(&s, 2);
	width = (uint32_t)get(&s, 2);
	n = (uint32_t)get(&s, 2);
	if (s.bad || rows != pattern_code(ip, pattern) || width != pattern_width(ip, pattern) || n > 256)
		return TABBY_PLAYER_ERR_STATE;
	m->orders = n;
	m->row_at[0] = 0;
	for (i = 0; i < n; i++) {
		m->entry[i] = (uint8_t)get(&s, 1);
		m->row_at[i + 1] = m->row_at[i] + (uint32_t)get(&s, 2);
	}
	if (!commit)
		match_orders(ip, m);
	else
		ip->cur_pattern = pattern;

	for (k = 0; k < COUNT(play_fields); k++) {
		const struct field *f = &play_fields[k];

		for (j = 0; j < f->count; j++) {
			const int64_t v = get_field(&s, f);

			if (commit) {
				store_value(f, ip, j, v);
			} else if (f->offset == offsetof(struct it_player, cur_row)) {
				cur_row = (uint32_t)v;
			} else if (f->offset == offsetof(struct it_player, en.t.tick_len)) {
				tick_len = (uint32_t)v;
			} else if (f->offset == offsetof(struct it_player, frames_left)) {
				if ((uint32_t)v > tick_len)
					return TABBY_PLAYER_ERR_STATE;
			} else if (f->offset == offsetof(struct it_player, fade_left)) {
				fade_left = (uint32_t)v;
			} else if (f->offset == offsetof(struct it_player, fade_len)) {
				if ((uint32_t)v < fade_left)
					return TABBY_PLAYER_ERR_STATE;
			}
		}
	}
	/* a missing pattern plays as empty rows, so its row counts too */
	if (!commit && cur_row && cur_row >= it_pattern_rows(ip, pattern))
		return TABBY_PLAYER_ERR_STATE;
	for (j = 0; j < 4; j++) {
		const uint32_t bits = (uint32_t)get(&s, 4);
		float f;

		memcpy(&f, &bits, 4);
		if (!(f >= -1024.0f && f <= 1024.0f))
			return TABBY_PLAYER_ERR_STATE;
		if (commit) {
			if (j < 2)
				ip->last_frame[j] = f;
			else
				ip->fade_src[j - 2] = f;
		}
	}
	u = get(&s, 8);
	if (commit)
		*(ip->tracker_mute ? &ip->mutes : mute) = u;
	u = get(&s, 8);
	if (commit)
		*(ip->tracker_mute ? &ip->remembered : solo) = u;
	count = (uint32_t)get(&s, 2);
	if (count > IT_VOICES)
		return TABBY_PLAYER_ERR_STATE;
	for (i = 0; i < count; i++) {
		const uint16_t idx = (uint16_t)get(&s, 1);

		if (commit)
			ip->mixlist[i] = idx;
	}
	if (commit)
		ip->nmix = (int)count;
	for (j = 0; j < IT_CHANNELS; j++) {
		struct it_midi_track t;

		memset(&t, 0, sizeof(t));
		get_table(&s, track_fields, COUNT(track_fields), &t);
		t.posted = ip->mt[j].posted;
		if (commit)
			ip->mt[j] = t;
	}
	for (j = 0; j < IT_VOICES; j++) {
		struct it_voice v;

		memset(&v, 0, sizeof(v));
		get_table(&s, voice_fields, COUNT(voice_fields), &v);
		/* positions are 32.32, so a playing voice's bounds stay below 2^30 */
		if (v.has_data && (v.plen | v.loop_start | v.loop_end) >= 1u << 30)
			return TABBY_PLAYER_ERR_STATE;
		if (commit) {
			it_voice_recheck(&ip->en, &v);
			ip->v[j] = v;
		}
	}

	/* the record: matched orders' rows and loop states move to the order
	 * they're matched to */
	if (commit) {
		memset(r->bits, 0, (r->total + 7) / 8);
		r->count = 0;
	}
	{
		unsigned byte = 0;
		uint32_t o = 0;

		for (i = 0; i < m->row_at[n]; i++) {
			if (!(i & 7))
				byte = get_byte(&s);
			while (i >= m->row_at[o + 1])
				o++;
			if (commit && ((byte >> (i & 7)) & 1) && m->map[o] != NO_ORDER) {
				const uint32_t bit = r->row_at[m->map[o]] + (i - m->row_at[o]);

				r->bits[bit >> 3] |= (uint8_t)(1u << (bit & 7));
			}
		}
	}
	count = (uint32_t)get(&s, 4);
	if (s.bad || count > LIST_MAX)
		return TABBY_PLAYER_ERR_STATE;
	if (!commit)
		m->kept = 0;
	for (i = 0; i < count; i++) {
		const uint32_t order = (uint32_t)get(&s, 2), row = (uint32_t)get(&s, 2);
		const uint64_t hash = get(&s, 8);

		if (s.bad || order >= n || row >= saved_rows(m, order))
			return TABBY_PLAYER_ERR_STATE;
		if (m->map[order] == NO_ORDER)
			continue;
		if (!commit) {
			m->kept++;
		} else if (m->kept <= r->phys) {
			r->list[r->count].order = (uint16_t)m->map[order];
			r->list[r->count].row = (uint16_t)row;
			r->list[r->count].hash = hash;
			r->count++;
		}
	}
	if (s.bad || s.p != s.end || s.literal || s.zeros || s.raw != raw)
		return TABBY_PLAYER_ERR_STATE;
	return TABBY_PLAYER_OK;
}

int it_player_load(struct it_player *ip, uint64_t *mute, uint64_t *solo, const void *buf, size_t size)
{
	const uint8_t *in = (const uint8_t *)buf;
	const uint64_t identity = ip->q->settings.identity;
	struct match m;
	uint32_t rate, raw, payload;
	int e;

	if (size < HEADER || memcmp(in, magic, 4) != 0 || get32(in + 4) != FORMAT || get32(in + 8) != layout_id()
	    || get32(in + 12) != state_flags(ip) || get32(in + 16) != (uint32_t)identity
	    || get32(in + 20) != (uint32_t)(identity >> 32))
		return TABBY_PLAYER_ERR_STATE;
	rate = get32(in + 24);
	raw = get32(in + 28);
	payload = get32(in + 32);
	if (rate < 4000 || rate > 192000 || payload > size - HEADER
	    || get32(in + 36) != fnv(fnv(0x811C9DC5u, in, 36), in + HEADER, payload))
		return TABBY_PLAYER_ERR_STATE;
	memset(&m, 0, sizeof(m));
	e = read_payload(ip, &m, in + HEADER, payload, raw, 0, mute, solo);
	if (e != TABBY_PLAYER_OK)
		return e;

	/* a state has none of the values that wait for a row after an edit, so they count now */
	if (ip->row_settings)
		it_row_settings(ip);
	it_seek_midi_flush(ip);
	if (rate != ip->en.rate) {
		ip->en.rate = rate;
		it_ramp_lengths(&ip->en);
	}
	/* the voices come without ids, so no note call reaches them */
	ip->live_set = 0;
	memset(ip->keys, 0, sizeof(ip->keys));
	read_payload(ip, &m, in + HEADER, payload, raw, 1, mute, solo);
	if (ip->rec.count > ip->rec.room)
		ip->rec.room = ip->rec.count;
	ip->cur_order = map_order(&m, ip->cur_order);
	ip->next_order = map_order(&m, ip->next_order);
	ip->reported_order = (int)map_order(&m, (uint32_t)ip->reported_order);
	if (ip->queued >= 0)
		ip->queued = (int)map_order(&m, (uint32_t)ip->queued);
	ip->reported_pattern = ip->reported_order < 0 ? ip->loop_pattern : (int)ip->cur_pattern;
	ip->peak = 0;
	ip->fresh = 0;
	it_update_steered(ip);
	return TABBY_PLAYER_OK;
}
