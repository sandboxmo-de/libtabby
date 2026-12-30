/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player as the module API drives it
 * (SPEC-player-it-seek): create, render with its end detection, the
 * row-visit record, the play-through seek and the other seek modes, the
 * duration, and the seek declick. */

#include <string.h>

#include "player/it/it.h"
#ifndef TABBY_PLAYER_NO_EVENTS
# include "sfx/sfx-internal.h"
#endif

#define EMPTY_HASH 0xCBF29CE484222325ull
#define ROW_BUDGET (1L << 22)
#define LOOP_ROWS_MAX 32768

/* ------------------------------------------------------------------------ */
/* Orders as the record counts them (seek 1) */

uint32_t it_order_count(const uint8_t orders[256])
{
	uint32_t o, count = 0;

	for (o = 0; o < 256; o++)
		if (orders[o] != 255)
			count = o + 1;
	return count;
}

static unsigned order_entry(const struct it_player *ip, uint32_t o)
{
	return o < 256 ? ip->itr.orders[o] : 255;
}

static uint32_t order_rows(const struct it_player *ip, uint32_t o)
{
	const unsigned e = order_entry(ip, o);

	return e < 240 ? it_pattern_rows(ip, e) : 0;
}

/* ------------------------------------------------------------------------ */
/* The row-visit record (seek 3) */

void it_record_clear(struct it_record *r)
{
	if (r->bits)
		memset(r->bits, 0, (r->total + 7) / 8);
	r->count = 0;
	r->loop_rows = 0;
}

static int rec_add(struct it_player *ip, uint16_t order, uint16_t row, uint64_t h, int grow)
{
	struct it_record *r = &ip->rec;

	if (r->count >= r->room) {
		if (!grow)
			return 0;
		r->room *= 2;
	}
	if (r->count >= r->phys) {
		/* only the create-time search may get here: it grows the physical
		 * list as it goes */
		struct it_loop_entry *n;
		const uint32_t phys = r->phys ? r->phys * 2 : 256;

		if (!ip->rec_alloc_ok)
			return 0;
		n = tabby_song_mem_alloc(ip->mem, sizeof(*n) * phys);
		if (!n) {
			ip->rec_nomem = 1;
			return 0;
		}
		if (r->count)
			memcpy(n, r->list, sizeof(*n) * r->count);
		if (r->list)
			tabby_song_mem_free(ip->mem, r->list, sizeof(*n) * r->phys);
		r->list = n;
		r->phys = phys;
	}
	r->list[r->count].order = order;
	r->list[r->count].row = row;
	r->list[r->count].hash = h;
	r->count++;
	return 1;
}

enum { VISIT_LOOP = 1, VISIT_NEW = 2 };

static int rec_visit(struct it_player *ip, int order, int row, uint64_t h, int grow)
{
	struct it_record *r = &ip->rec;
	uint32_t bit, i;
	int seen, listed = 0, matched = 0;

	if (order < 0 || (uint32_t)order >= r->orders || row < 0
	    || (uint32_t)row >= r->row_at[order + 1] - r->row_at[order])
		return 0;
	bit = r->row_at[order] + (uint32_t)row;
	seen = (r->bits[bit >> 3] >> (bit & 7)) & 1;
	for (i = 0; i < r->count; i++) {
		if (r->list[i].order == order && r->list[i].row == row) {
			listed = 1;
			if (r->list[i].hash == h)
				matched = 1;
		}
	}
	if (!listed && h == EMPTY_HASH && seen)
		return VISIT_LOOP;
	if (listed && matched)
		return VISIT_LOOP;
	if (h != EMPTY_HASH)
		r->loop_rows++;
	if (listed || h != EMPTY_HASH) {
		if (!listed && seen)
			rec_add(ip, (uint16_t)order, (uint16_t)row, EMPTY_HASH, grow);
		rec_add(ip, (uint16_t)order, (uint16_t)row, h, grow);
	}
	r->bits[bit >> 3] |= (uint8_t)(1u << (bit & 7));
	return seen ? 0 : VISIT_NEW;
}

static int rec_order_played(const struct it_player *ip, uint32_t o)
{
	const struct it_record *r = &ip->rec;
	uint32_t b;

	for (b = r->row_at[o]; b < r->row_at[o + 1]; b++)
		if ((r->bits[b >> 3] >> (b & 7)) & 1)
			return 1;
	return 0;
}

/* The first unplayed order (seek 4.4), or -1 */
static int first_unplayed(const struct it_player *ip)
{
	uint32_t o;

	for (o = 0; o < ip->order_count; o++) {
		const unsigned e = order_entry(ip, o);

		if (e < 240 && ip->itr.pat[e].rows >= 0 && !rec_order_played(ip, o))
			return (int)o;
	}
	return -1;
}

/* ------------------------------------------------------------------------ */
/* The section search (seek 4.4) */

struct search {
	int order, row;      /* the target; order -1 for none */
	int skip;            /* the target order holds +++ */
	int first;           /* the section's first row start is still to come */
	int reached, looped;
};

static int search_row(struct it_player *ip, struct it_step *st)
{
	struct search *s = (struct search *)ip->on_row_user;
	int v;

	if (!s->first && st->from < ip->order_count && order_entry(ip, st->from) == 254) {
		if (s->skip && (int)st->from == s->order)
			s->reached = 1;
	}
	if (!s->skip && st->order == s->order && st->row == s->row)
		s->reached = 1;
	s->first = 0;
	if (s->reached)
		return IT_ROW_STOP;
	v = rec_visit(ip, st->order, st->row, st->hash, 1);
	if ((v & VISIT_LOOP) || ip->rec.loop_rows > LOOP_ROWS_MAX) {
		s->looped = 1;
		return IT_ROW_STOP;
	}
	return IT_ROW_GO;
}

/* How many more ticks of this row go like the one just played, playing only for the flow. A tick
 * after the first can only change the tempo, by a slide that stops at a limit, so once a tick
 * leaves the tempo alone the others do as well. A note delay is over by tick 16. At speed 0 a
 * row has 2^32 ticks (control 5.4). */
static uint32_t alike(const struct it_player *ip, uint32_t tempo)
{
	return ip->start_count > 16 && ip->en.tempo == tempo ? ip->en.t.remain - 1 : 0;
}

/* More of these than a song's rows have at any speed but 0 */
#define ENDLESS_TICKS 0x10000u

/* Runs sections from order 0 until the target comes up. A seek would have to play all the
 * ticks before it, so a target past an endless row counts as one without a path. 1 with the
 * section's order, its tick count and frames when it's found; 0 for no path.
 * ticks, when not NULL, gets the ticks per tempo of the first section, which
 * is the song from its start to its end or first loop. */
static int search(struct it_player *ip, int order, int row, int skip, uint32_t *sec, uint32_t *n_out,
	uint64_t *t_out, uint64_t *ticks)
{
	struct search s;
	long budget = ROW_BUDGET;
	int start = 0, found = 0;

	if (ticks)
		memset(ticks, 0, sizeof(*ticks) * 256);
	it_record_clear(&ip->rec);
	ip->on_row = search_row;
	ip->on_row_user = &s;
	ip->en.flow_only = 1;
	for (;;) {
		struct it_step st;
		uint32_t n = 0;
		uint64_t t = 0;
		int endless = 0;

		memset(&s, 0, sizeof(s));
		s.order = order;
		s.row = row;
		s.skip = skip;
		s.first = 1;
		ip->rec.loop_rows = 0;
		it_restart(ip, (uint32_t)start, 0);
		for (;;) {
			const uint32_t o = ip->cur_order, r = ip->cur_row, tempo = ip->en.tempo;
			uint32_t k;

			if (it_tick(ip, &st))
				break;
			k = alike(ip, tempo);
			ip->en.t.remain -= k;
			endless |= k > ENDLESS_TICKS;
			n += 1 + k;
			t += (uint64_t)ip->en.t.tick_len * ((uint64_t)k + 1);
			if (ticks)
				ticks[ip->en.tempo & 255] += (uint64_t)k + 1;
			if (ip->cur_order != o || ip->cur_row != r) {
				if (--budget == 0)
					break;
			}
		}
		if (s.reached && endless)
			break;
		if (s.reached) {
			*sec = (uint32_t)start;
			*n_out = n;
			*t_out = t;
			found = 1;
			break;
		}
		if (budget == 0)
			break;
		ticks = NULL;
		start = first_unplayed(ip);
		if (start < 0)
			break;
	}
	ip->en.flow_only = 0;
	ip->on_row = NULL;
	ip->on_row_user = NULL;
	return found;
}

/* ------------------------------------------------------------------------ */
/* Duration (seek 2.7), from the ticks per tempo the create-time search counts
 * for each setting of ignore_backward_jumps */

uint64_t it_duration(const struct it_player *ip)
{
	const uint64_t *ticks = ip->dur_ticks[ip->ignore_back ? 1 : 0];
	uint64_t sum = 0;
	int t;

	if (ip->dur_unknown)
		return 0;

	for (t = 0; t < 256; t++)
		if (ticks[t]) {
			const uint32_t len = it_tick_length(ip->en.rate, (uint32_t)t);

			/* rows at speed 0 can add up to more than there's room for */
			if (len && ticks[t] > (UINT64_MAX - sum) / len)
				return UINT64_MAX;
			sum += ticks[t] * len;
		}
	return sum;
}

/* ------------------------------------------------------------------------ */
/* Create and destroy */

static int read_options(struct it_player *ip, const struct tabby_player_options *o)
{
	if (o->interpolation < TABBY_INTERP_NEAREST || o->interpolation > TABBY_INTERP_GAUSSIAN
	    || (o->voice_limit && (o->voice_limit < 4 || o->voice_limit > IT_VOICES)))
		return -1;
	ip->en.voice_limit = o->voice_limit;
	ip->en.interp = o->interpolation;
	ip->en.ramping = o->ramping != 0;
	ip->en.surround = o->surround != 0;
	ip->seek_declick = o->seek_declick != 0;
	ip->seek_mix_ms = o->seek_mix_ms;
	ip->en.midi.events_on = o->midi_events != 0;
	ip->en.midi.ring = o->events;
	ip->row_events = o->row_events;
	ip->loops = o->loops;
	return 0;
}

/* Takes the sequence's current bindings, with a reference on each */
static void bind_records(struct it_player *ip)
{
	struct it_records *r = &ip->recs[0];

	r->insset = tabby_song_sequence_instruments(ip->q);
	r->bank = tabby_song_sequence_bank(ip->q);
	tabby_song_instruments_retain(r->insset);
	tabby_song_bank_retain(r->bank);
	ip->en.ninstruments = r->insset ? tabby_song_instruments_count(r->insset) : 0;
	ip->en.nsamples = r->bank ? tabby_song_bank_count(r->bank) : 0;
}

void it_player_destroy(struct it_player *ip)
{
	struct tabby_song_mem *mem;
	int i;

	if (!ip)
		return;
	mem = ip->mem;
	it_player_edit_finish(ip);
	if (ip->rec.bits)
		tabby_song_mem_free(mem, ip->rec.bits, (ip->rec.total + 7) / 8 + 1);
	if (ip->rec.row_at)
		tabby_song_mem_free(mem, ip->rec.row_at, sizeof(uint32_t) * (ip->rec.orders + 1));
	if (ip->rec.list)
		tabby_song_mem_free(mem, ip->rec.list, sizeof(struct it_loop_entry) * ip->rec.phys);
	if (ip->itr_made)
		tabby_itr_free(&ip->itr);
	for (i = 0; i < 2; i++) {
		tabby_song_instruments_release(ip->recs[i].insset);
		tabby_song_bank_release(ip->recs[i].bank);
	}
	tabby_song_mem_free(mem, ip, sizeof(*ip));
}

struct it_player *it_player_create(const tabby_song_sequence *q, const struct tabby_player_options *o,
	struct tabby_song_mem *mem, int *err)
{
	struct it_player *ip;
	uint32_t o2, total = 0, e_max = 0, need;
	int pass, i;

	*err = TABBY_PLAYER_ERR_NOMEM;
	ip = tabby_song_mem_zalloc(mem, sizeof(*ip));
	if (!ip)
		return NULL;
	ip->mem = mem;
	ip->q = q;
	ip->en.v = ip->v;
	ip->en.voices = IT_VOICES;
	ip->en.bg = IT_CHANNELS;
	ip->en.recs = ip->recs;
	ip->en.song = ip;
	ip->en.settings = &q->settings;
	ip->en.macros = ip->macros;
	ip->en.mutework = ip->mutework;
	ip->en.midi.mt = ip->mt;
	ip->en.midi.pending = ip->midi_pending;
	ip->en.midi.pending_size = sizeof(ip->midi_pending);
	ip->en.song_flags = q->settings.flags;
	ip->en.tracker_compat = o->tracker_compat != 0;
	ip->en.compat = it_compat(&ip->en, q->settings.compat);
	memcpy(ip->macros, tabby_song_sequence_macros(q), sizeof(ip->macros));
	ip->en.rate = o->rate;
	ip->en.channels = o->channels;
	ip->seed = o->seed;
	ip->ignore_back = o->ignore_backward_jumps != 0;
	ip->tracker_mute = o->tracker_mute != 0;
	for (i = 0; i < IT_CHANNELS; i++)
		if (q->channels[i].flags & TABBY_CHANNEL_MUTED)
			ip->mutes |= (uint64_t)1 << i;
	ip->remembered = ip->mutes;
	if (read_options(ip, o) < 0) {
		*err = TABBY_PLAYER_ERR_ARGUMENT;
		tabby_song_mem_free(mem, ip, sizeof(*ip));
		return NULL;
	}
	bind_records(ip);
	it_ramp_lengths(&ip->en);
	ip->en.midi.last_cells_row = -1;
	ip->reported_order = ip->reported_row = 0;
	if (tabby_itr_derive(q, mem, &ip->itr) != 0)
		goto fail;
	ip->itr_made = 1;

	/* the order count and the record's bits (seek 1, 3.5) */
	ip->order_count = it_order_count(ip->itr.orders);
	ip->rec.orders = ip->order_count;
	ip->rec.row_at = tabby_song_mem_alloc(mem, sizeof(uint32_t) * (ip->order_count + 1));
	if (!ip->rec.row_at)
		goto fail;
	for (o2 = 0; o2 < ip->order_count; o2++) {
		ip->rec.row_at[o2] = total;
		total += order_rows(ip, o2);
	}
	ip->rec.row_at[ip->order_count] = total;
	ip->rec.total = total;
	ip->rec.bits = tabby_song_mem_zalloc(mem, (total + 7) / 8 + 1);
	if (!ip->rec.bits)
		goto fail;

	/* the loop list's physical room, and the duration's ticks, from a search
	 * that reaches no target, once per setting of ignore_backward_jumps. The
	 * second goes like the first unless the first met a jump backward. */
	ip->rec_alloc_ok = 1;
	ip->jumped_back = 0;
	for (pass = 0; pass < 2; pass++) {
		uint32_t sec, n;
		uint64_t t;

		if (pass == 1 && !ip->jumped_back) {
			memcpy(ip->dur_ticks[1], ip->dur_ticks[0], sizeof(ip->dur_ticks[1]));
			break;
		}
		ip->ignore_back = pass;
		ip->rec.room = 0xFFFFFFFFu;
		search(ip, -1, 0, 0, &sec, &n, &t, ip->dur_ticks[pass]);
		if (ip->rec_nomem)
			goto fail;
		if (ip->rec.count > e_max)
			e_max = ip->rec.count;
	}
	ip->rec_alloc_ok = 0;
	need = 2 * (e_max + 2);
	if (need < 256)
		need = 256;
	if (need > ip->rec.phys) {
		struct it_loop_entry *n = tabby_song_mem_alloc(mem, sizeof(*n) * need);

		if (!n)
			goto fail;
		if (ip->rec.list)
			tabby_song_mem_free(mem, ip->rec.list, sizeof(*n) * ip->rec.phys);
		ip->rec.list = n;
		ip->rec.phys = need;
	}
	ip->rec.room = 256;
	ip->ignore_back = o->ignore_backward_jumps != 0;

	it_record_clear(&ip->rec);
	it_restart(ip, 0, 0);
	ip->cur_order = 0;
	ip->cur_row = 0;
	ip->reported_order = ip->reported_row = 0;
	ip->reported_pattern = order_entry(ip, 0) < 240 ? (int)order_entry(ip, 0) : 0;
	ip->peak = 0;
	ip->on_row = NULL;
	*err = 0;
	return ip;

fail:
	it_player_destroy(ip);
	return NULL;
}

int it_player_set_options(struct it_player *ip, const struct tabby_player_options *o)
{
	if (read_options(ip, o) < 0)
		return TABBY_PLAYER_ERR_ARGUMENT;
	ip->ignore_back = o->ignore_backward_jumps != 0;
	if (o->rate != ip->en.rate) {
		ip->en.rate = o->rate;
		ip->en.dry[0] = ip->en.dry[1] = 0;
	}
	it_ramp_lengths(&ip->en);
	return TABBY_PLAYER_OK;
}

/* ------------------------------------------------------------------------ */
/* Render (seek 2.5) */

static void post(struct it_player *ip, uint32_t type, int order, int row, uint32_t frame)
{
	if (ip->en.midi.ring)
		tabby_player_post(ip->en.midi.ring, type, order, row, frame, ip->delivered + frame);
}

static int render_row(struct it_player *ip, struct it_step *st)
{
	/* the order lock keeps the record out of it, and so does having no order */
	const int v = ip->locked ? 0 : rec_visit(ip, st->order, st->row, st->hash, 0);

	if (st->wrapped)
		post(ip, TABBY_EVENT_SONG_WRAP, st->order, st->row, ip->en.midi.frame);
	if (v & VISIT_LOOP) {
		if (ip->loops == 0)
			return IT_ROW_STOP;
		if (ip->loops > 0)
			ip->loops--;
		it_record_clear(&ip->rec);
		rec_visit(ip, st->order, st->row, st->hash, 0);
		post(ip, TABBY_EVENT_SONG_WRAP, st->order, st->row, ip->en.midi.frame);
	}
	if (ip->row_events)
		post(ip, TABBY_EVENT_SONG_ROW, st->order, st->row, ip->en.midi.frame);
	return IT_ROW_GO;
}

static float mono_of(const float *pair)
{
	return (pair[0] + pair[1]) / 2.0f;
}

/* The seek declick (seek 4.8) over frames [0, n) of a call's output, and
 * the last frame kept for the next seek */
static void declick(struct it_player *ip, void *out, uint32_t n, int format)
{
	const int ch = ip->en.channels;
	uint32_t f;
	int c;

	for (f = 0; f < n; f++) {
		int32_t add[2] = { 0, 0 };
		float fadd[2] = { 0, 0 };
		const int fading = ip->fade_left > 0;

		if (fading) {
			const float g = (float)ip->fade_left / (float)ip->fade_len;

			for (c = 0; c < ch; c++) {
				const float src = ch == 1 ? mono_of(ip->fade_src) : ip->fade_src[c];
				const float v = src * g;

				fadd[c] = v;
				add[c] = (int32_t)(v * 32768.0f);
			}
			ip->fade_left--;
		}
		/* with no fade left only the last frame matters */
		if (!fading && f + 1 < n) {
			f = n - 2;
			continue;
		}
		for (c = 0; c < ch; c++) {
			const size_t i = (size_t)f * (size_t)ch + (size_t)c;
			float last;

			switch (format) {
			case TABBY_PLAYER_S16: {
				int16_t *p = (int16_t *)out;
				int32_t x = p[i] + add[c];

				if (x < -32768)
					x = -32768;
				if (x > 32767)
					x = 32767;
				p[i] = (int16_t)x;
				last = (float)p[i] * (1.0f / 32768.0f);
				break;
			}
			case TABBY_PLAYER_FLOAT: {
				float *p = (float *)out;

				if (fading)
					p[i] = p[i] + fadd[c];
				last = p[i];
				break;
			}
			case TABBY_PLAYER_S32_ADD: {
				int32_t *p = (int32_t *)out;
				const int32_t own = (int32_t)((uint32_t)ip->last_raw[c] + (uint32_t)add[c]);

				p[i] = (int32_t)((uint32_t)p[i] + (uint32_t)add[c]);
				last = (float)own * (1.0f / 32768.0f);
				break;
			}
			default: {
				int32_t *p = (int32_t *)out;
				int64_t x = (int64_t)p[i] + (int64_t)add[c] * 65536;

				if (x < INT32_MIN)
					x = INT32_MIN;
				if (x > INT32_MAX)
					x = INT32_MAX;
				p[i] = (int32_t)x;
				last = (float)p[i] * (1.0f / 2147483648.0f);
				break;
			}
			}
			if (f + 1 == n) {
				ip->last_frame[c] = last;
				if (ch == 1)
					ip->last_frame[1] = last;
			}
		}
	}
}

size_t it_player_render(struct it_player *ip, void *out, size_t frames, int format)
{
	const size_t bytes = format == TABBY_PLAYER_S16 ? 2 : 4;
	size_t done = 0;
	int ended = 0;

	if (ip->ended || frames == 0)
		return 0;
	ip->en.midi.posting = IT_POST_RING;
	ip->en.midi.frame = 0;
	ip->en.midi.at = 0;
	it_midi_post_pending(&ip->en);
	ip->on_row = render_row;
	while (done < frames && !ended) {
		const size_t sub = frames - done < IT_SUBCALL ? frames - done : IT_SUBCALL;
		size_t s = 0;

		while (s < sub) {
			uint32_t n;
			struct it_step st;

			if (ip->frames_left == 0) {
				ip->en.midi.frame = (uint32_t)(done + s);
				ip->en.midi.at = ip->delivered + done + s;
				if (it_tick(ip, &st)) {
					ended = 1;
					if (ip->hook)
						ip->hook(ip->hook_user, ip, 1);
					break;
				}
				ip->frames_left = ip->en.t.tick_len;
				if (ip->hook)
					ip->hook(ip->hook_user, ip, 0);
			}
			n = ip->frames_left;
			if (n > IT_PIECE)
				n = IT_PIECE;
			if (n > sub - s)
				n = (uint32_t)(sub - s);
			it_mix_piece(&ip->en, ip->mixlist, ip->nmix, ip->work, n);
			it_convert(&ip->en, ip->work, (uint8_t *)out + (done + s) * bytes * (size_t)ip->en.channels, n, format);
			ip->last_raw[0] = ip->work[(n - 1) * (uint32_t)ip->en.channels] >> 11;
			ip->last_raw[1] = ip->work[(n - 1) * (uint32_t)ip->en.channels + (uint32_t)(ip->en.channels - 1)] >> 11;
			ip->frames_left -= n;
			s += n;
		}
		done += s;
	}
	ip->on_row = NULL;
	if (done)
		declick(ip, out, (uint32_t)done, format);
	if (ended) {
		ip->ended = 1;
		post(ip, TABBY_EVENT_SONG_END, ip->reported_order, ip->reported_row, (uint32_t)done);
	}
	ip->delivered += done;
	if (done)
		ip->rendered_since = 1;
	ip->en.midi.posting = IT_POST_NONE;
	return done;
}

/* ------------------------------------------------------------------------ */
/* Seeks (seek 4) */

/* Seek 4.1: 0, 1 for a +++ target (row taken as 0), or the position error */
static int validate(const struct it_player *ip, int order, int *row)
{
	unsigned e;

	if (order < 0 || (uint32_t)order >= ip->order_count || *row < 0)
		return TABBY_PLAYER_ERR_POSITION;
	e = order_entry(ip, (uint32_t)order);
	if (e == 254) {
		*row = 0;
		return 1;
	}
	if (e >= 240 || ip->itr.pat[e].rows < 0 || *row >= ip->itr.pat[e].rows)
		return TABBY_PLAYER_ERR_POSITION;
	return 0;
}

static void setup_declick(struct it_player *ip, int was_ended)
{
	if (ip->seek_declick && ip->rendered_since && !was_ended) {
		uint32_t L = ip->en.rate * 5u / 1000u;

		if (L < 1)
			L = 1;
		ip->fade_src[0] = ip->last_frame[0];
		ip->fade_src[1] = ip->last_frame[1];
		ip->fade_len = L;
		ip->fade_left = L;
	} else {
		ip->fade_left = 0;
	}
	ip->rendered_since = 0;
}

/* Moves the mix list's voices over one tick of len frames without mixing
 * (seek 4.6) */
static void advance_tick(struct it_player *ip, uint32_t len)
{
	while (len > 0) {
		const uint32_t n = len < IT_PIECE ? len : IT_PIECE;

		it_advance_piece(&ip->en, ip->mixlist, ip->nmix, n);
		len -= n;
	}
}

static void mix_tick(struct it_player *ip, uint32_t len)
{
	while (len > 0) {
		const uint32_t n = len < IT_PIECE ? len : IT_PIECE;

		it_mix_piece(&ip->en, ip->mixlist, ip->nmix, ip->work, n);
		len -= n;
	}
}

/* Runs the target's first tick and finishes the seek (seek 4.7) */
static void finish(struct it_player *ip, uint64_t D, int was_ended)
{
	struct it_step st;

	if (it_tick(ip, &st)) {
		ip->frames_left = 0;
		ip->ended = 1;
	} else {
		ip->frames_left = ip->en.t.tick_len;
		ip->ended = 0;
		if (st.row_started && !ip->locked)
			rec_visit(ip, st.order, st.row, st.hash, 1);
	}
	setup_declick(ip, was_ended);
	ip->peak = ip->nmix;
	ip->section_offset = D;
	ip->delivered = 0;
}

/* A seek works on the plain order list; the lock is back on once it has
 * landed */
static int unlock(struct it_player *ip)
{
	const int locked = ip->locked;

	ip->locked = 0;
	return locked;
}

static void relock(struct it_player *ip, int locked)
{
	ip->locked = locked;
	it_update_steered(ip);
}

int it_player_seek_playthrough(struct it_player *ip, int order, int row)
{
	const int was_ended = ip->ended;
	int locked;
	uint32_t sec = 0, n = 0, i;
	uint64_t T = 0, D = 0, W;
	int skip, found;

	skip = validate(ip, order, &row);
	if (skip < 0)
		return skip;
	it_seek_midi_flush(ip);
	locked = unlock(ip);
	found = search(ip, order, row, skip, &sec, &n, &T, NULL);
	if (!found) {
		it_restart(ip, (uint32_t)order, (uint32_t)row);
		finish(ip, 0, was_ended);
		relock(ip, locked);
		return TABBY_PLAYER_SEEK_UNREACHED;
	}
	it_restart(ip, sec, 0);
	W = (uint64_t)ip->seek_mix_ms * ip->en.rate / 1000u;
	for (i = 0; i < n; i++) {
		struct it_step st;
		uint32_t L;

		if (it_tick(ip, &st))
			break;
		L = ip->en.t.tick_len;
		if (T - D <= W)
			mix_tick(ip, L);
		else
			advance_tick(ip, L);
		D += L;
	}
	finish(ip, D, was_ended);
	relock(ip, locked);
	return TABBY_PLAYER_OK;
}

int it_player_seek_reset(struct it_player *ip, int order, int row)
{
	const int was_ended = ip->ended;
	const int skip = validate(ip, order, &row);
	int locked;

	if (skip < 0)
		return skip;
	it_seek_midi_flush(ip);
	locked = unlock(ip);
	it_record_clear(&ip->rec);
	it_restart(ip, (uint32_t)order, (uint32_t)row);
	finish(ip, 0, was_ended);
	relock(ip, locked);
	return TABBY_PLAYER_OK;
}

/* What cut does to the voices */
static void cut_voices(struct it_player *ip)
{
	const int old = (ip->en.song_flags & TABBY_SONG_OLD_EFFECTS) != 0;
	int i;

	ip->live_set = 0;
	memset(ip->keys, 0, sizeof(ip->keys));
	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		v->freq = 0;
		v->note = v->pnote = 1;
		v->pins = 0;
		v->ptarget = 0;
		v->r_ft = 0;
		v->pl_count = v->pl_row = 0;
		v->tremor = 0;
		v->vib_pos = old ? 0 : 16;
		v->trem_pos = 0;
	}
}

static void song_values(struct it_player *ip)
{
	ip->en.gvol = ip->q->settings.global_volume;
	ip->en.t.speed = ip->q->settings.speed;
	ip->en.tempo = ip->q->settings.tempo;
	ip->next_speed = 0;
}

/* The next tick starts a new row in a mode, at row where the walk picks it. The record keeps
 * the rows played so far. */
static void go_to(struct it_player *ip, int mode, uint32_t next_order, int row)
{
	ip->frames_left = 0;
	ip->en.t.remain = 1;
	ip->repeats = 0;
	ip->next_order = next_order;
	ip->next_row = 0xFFFEu;
	ip->break_row = (uint32_t)row;
	ip->mode = mode;
	ip->entering = 1;
	ip->queued = -1;
	ip->jumped = 0;
	it_update_steered(ip);
	ip->peak = 0;
	ip->ended = 0;
	ip->stopped = 0;
}

/* The same, and from here on rows that have played may play again */
static void enter(struct it_player *ip, int mode, uint32_t next_order, int row)
{
	go_to(ip, mode, next_order, row);
	it_record_clear(&ip->rec);
}

/* Whether the order list ends at an order, or after the +++ that come from there on */
static int list_ends_at(const struct it_player *ip, int order)
{
	uint32_t o = (uint32_t)order;

	if (order < 0)
		return 0;
	while (order_entry(ip, o) == 254)
		o++;
	return order_entry(ip, o) == 255;
}

/* A cut seek to the end of the order list. The rows played so far still count, as they do
 * where the song comes to its end by itself, so a song without repeats ends here. */
static int seek_end(struct it_player *ip)
{
	const struct tabby_itr_song *s = &ip->itr;
	const int restart = (int)tabby_itr_restart_order(ip->q);
	uint32_t o = 0;

	while (order_entry(ip, o) == 254)
		o++;
	if (order_entry(ip, o) >= 240)
		return TABBY_PLAYER_ERR_POSITION;
	it_seek_midi_flush(ip);
	cut_voices(ip);
	ip->cur_row = 0;
	ip->en.last_moved = -1;
	/* the song's last row has a jump to the restart position, unless backward jumps are off */
	if (s->jump_pattern >= 0 && !(ip->ignore_back && s->final_order >= restart))
		go_to(ip, TABBY_MODE_SONG, (uint32_t)restart - 1, 0);
	else
		go_to(ip, TABBY_MODE_SONG, 255, 0);
	ip->delivered = 0;
	ip->section_offset = 0;
	ip->fade_left = 0;
	return TABBY_PLAYER_OK;
}

/* keep and cut (seek 4.11) */
int it_player_seek_jump(struct it_player *ip, int order, int row, int cut)
{
	int skip;

	if (cut && row >= 0 && list_ends_at(ip, order))
		return seek_end(ip);
	skip = validate(ip, order, &row);
	if (skip < 0)
		return skip;
	if (cut) {
		it_seek_midi_flush(ip);
		cut_voices(ip);
		if (order == 0) {
			it_reset_voices(ip);
			song_values(ip);
		}
		ip->cur_row = 0;
		ip->en.last_moved = -1;
	}
	enter(ip, TABBY_MODE_SONG, (uint32_t)order - 1, row);
	ip->delivered = 0;
	ip->section_offset = 0;
	ip->fade_left = 0;
	return TABBY_PLAYER_OK;
}

/* ------------------------------------------------------------------------ */
/* Transport (SPEC-edit 5, control 6.5) */

void it_player_stop(struct it_player *ip)
{
	int i, k;

	it_seek_midi_flush(ip);
	/* what the voices leave behind decays, as it does after a cut */
	for (i = 0; i < ip->nmix; i++) {
		const struct it_voice *v = &ip->v[ip->mixlist[i]];
		const int ch = ip->mixlist[i] < IT_CHANNELS ? ip->mixlist[i] : v->owner - 1;

		if (ch >= 0 && ((ip->en.muted >> ch) & 1))
			continue;
		for (k = 0; k < 2; k++)
			ip->en.dry[k] = (int32_t)((uint32_t)ip->en.dry[k] + (uint32_t)v->tail[k]);
	}
	ip->nmix = 0;
	it_reset_voices(ip);
	song_values(ip);
	ip->fresh = 1;
	ip->en.last_moved = -1;
	ip->en.t.extra = 0;
	ip->locked = 0;
	ip->cur_row = 0;
	ip->wraps = 0;
	enter(ip, TABBY_MODE_IDLE, ip->cur_order, 0);
}

/* The rows a pattern the host names plays, or the position error */
static int pattern_ok(const struct it_player *ip, int pattern, int row)
{
	return pattern >= 0 && (uint32_t)pattern < tabby_song_pattern_limit(ip->q) && row >= 0
		&& (uint32_t)row < it_pattern_rows(ip, it_own_pattern(ip, pattern));
}

/* The voices of a song that ended have been silent since, and stay so when
 * the player goes on without it */
static void silence(struct it_player *ip)
{
	int i;

	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		v->plen = 0;
		v->has_data = 0;
		v->rampn = 0;
		v->cur[0] = v->cur[1] = v->tail[0] = v->tail[1] = 0;
	}
	ip->nmix = 0;
	ip->live_set = 0;
	memset(ip->keys, 0, sizeof(ip->keys));
	ip->en.dry[0] = ip->en.dry[1] = 0;
}

int it_player_play_row(struct it_player *ip, int pattern, int row)
{
	if (!pattern_ok(ip, pattern, row))
		return TABBY_PLAYER_ERR_POSITION;
	if (ip->ended)
		silence(ip);
	enter(ip, TABBY_MODE_ROW, ip->cur_order, 0);
	ip->loop_pattern = pattern;
	ip->cur_pattern = it_own_pattern(ip, pattern);
	ip->cur_row = (uint32_t)row;
	return TABBY_PLAYER_OK;
}

int it_player_loop_pattern(struct it_player *ip, int pattern, int row, int mode, int loops)
{
	const int was_ended = ip->ended;

	if (!pattern_ok(ip, pattern, row))
		return TABBY_PLAYER_ERR_POSITION;
	if (mode != TABBY_SEEK_KEEP)
		it_seek_midi_flush(ip);
	if (mode == TABBY_SEEK_RESET) {
		it_restart(ip, 0, 0);
	} else if (mode == TABBY_SEEK_CUT) {
		cut_voices(ip);
		ip->en.last_moved = -1;
	}
	ip->wraps = 0;
	enter(ip, TABBY_MODE_PATTERN, ip->cur_order, row);
	ip->loop_pattern = pattern;
	ip->passes = loops;
	if (mode == TABBY_SEEK_RESET) {
		finish(ip, 0, was_ended);
	} else {
		ip->delivered = 0;
		ip->section_offset = 0;
		ip->fade_left = 0;
	}
	return TABBY_PLAYER_OK;
}

int it_player_next_order(struct it_player *ip, int order)
{
	int row = 0;

	if (order >= 0 && validate(ip, order, &row) < 0)
		return TABBY_PLAYER_ERR_POSITION;
	ip->queued = order < 0 ? -1 : order;
	it_update_steered(ip);
	return TABBY_PLAYER_OK;
}

void it_player_lock_order(struct it_player *ip, int on)
{
	if (ip->locked && !on)
		it_record_clear(&ip->rec);
	ip->locked = on != 0;
	it_update_steered(ip);
}

void it_player_set_live(struct it_player *ip, int what, int value)
{
	if (what == TABBY_LIVE_SPEED)
		ip->next_speed = (uint32_t)value;
	else if (what == TABBY_LIVE_TEMPO)
		ip->en.tempo = (uint32_t)value;
	else
		ip->en.gvol = value;
}

/* ------------------------------------------------------------------------ */
/* Tracker mute (control 9.7) */

/* Sets the muted flag of a channel's voices, the ended ones too: a muted one isn't free */
void it_mute_voices(struct it_player *ip, int channel, int on)
{
	int i;

	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		if (i == channel || (i >= IT_CHANNELS && v->owner == channel + 1))
			v->flags = on ? v->flags | IT_F_MUTED : v->flags & ~IT_F_MUTED;
	}
}

void it_player_mute(struct it_player *ip, int channel, int on)
{
	const uint64_t bit = (uint64_t)1 << channel;

	if (on) {
		ip->mutes |= bit;
	} else {
		ip->mutes &= ~bit;
		ip->remembered &= ~bit;
	}
	it_mute_voices(ip, channel, on);
}

void it_player_solo(struct it_player *ip, int channel, int on)
{
	const uint64_t others = ~((uint64_t)1 << channel);
	const uint64_t to = on ? others : ip->remembered;
	int c;

	if ((ip->mutes == others) == (on != 0))
		return;
	for (c = 0; c < IT_CHANNELS; c++)
		it_player_mute(ip, c, (int)((to >> c) & 1));
}

/* ------------------------------------------------------------------------ */
/* Recorded notes (SPEC-edit 6.8) */

static int sounding(const struct it_player *ip)
{
	int i;

	for (i = 0; i < ip->nmix; i++) {
		const struct it_voice *v = &ip->v[ip->mixlist[i]];

		if (v->has_data || v->tail[0] || v->tail[1])
			return 1;
	}
	return 0;
}

/* Puts a voice in the mix list: in voice order, or once a voice limit orders the
 * list, before the first voice that's quieter */
static void add_to_mix(struct it_player *ip, int idx)
{
	const int32_t rank = it_voice_rank(&ip->v[idx]);
	int i, k;

	for (i = 0; i < ip->nmix && ip->mixlist[i] != idx; i++)
		;
	if (i < ip->nmix) {
		for (ip->nmix--; i < ip->nmix; i++)
			ip->mixlist[i] = ip->mixlist[i + 1];
	} else if (ip->nmix == IT_VOICES) {
		/* a damaged state can list a voice twice */
		ip->nmix--;
	}
	if (ip->en.voice_limit && ip->nmix + 1 >= ip->en.voice_limit)
		for (i = 0; i < ip->nmix && it_voice_rank(&ip->v[ip->mixlist[i]]) >= rank; i++)
			;
	else
		for (i = 0; i < ip->nmix && ip->mixlist[i] < idx; i++)
			;
	for (k = ip->nmix++; k > i; k--)
		ip->mixlist[k] = ip->mixlist[k - 1];
	ip->mixlist[i] = (uint16_t)idx;
	if (ip->nmix > ip->peak)
		ip->peak = ip->nmix;
}

/* An id for a note, with the bit that tells the two kinds apart */
static uint32_t new_id(struct it_player *ip, uint32_t kind)
{
	ip->last_id = (ip->last_id + 1) & ~IT_KEY_ID;
	if (!ip->last_id)
		ip->last_id = 1;
	return ip->last_id | kind;
}

static int key_on(struct it_player *ip, const struct tabby_note *n, uint32_t *id)
{
	struct it_engine *en = &ip->en;
	const int c = n->channel;
	const uint32_t next = new_id(ip, IT_KEY_ID);

	if (ip->ended || !ip->order_count) {
		/* the voices the end left go on, and so does the count of ticks */
		const uint32_t remain = ip->en.t.remain;

		enter(ip, TABBY_MODE_IDLE, ip->cur_order, 0);
		ip->entering = 0;
		ip->en.t.remain = remain ? remain : 1;
	}
	ip->live_set &= ~((uint64_t)1 << c);
	en->midi.posting = IT_POST_KEEP;
	if (it_key_on(en, &ip->v[c], c, n, (int32_t)ip->cur_row, next))
		*id = next;
	en->midi.posting = IT_POST_NONE;
	ip->keys[c] = *id;
	return TABBY_PLAYER_OK;
}

int it_player_note_on(struct it_player *ip, const struct tabby_note *n, uint32_t *id)
{
	struct it_engine *en = &ip->en;
	struct it_live lv;
	struct it_voice *v = &ip->v[n->channel];
	int32_t cur[2];
	int plays, i;

	memset(&lv, 0, sizeof(lv));
	tabby_itr_it_cell(&n->cell, &lv.cell);
	lv.sample = n->sample;
	lv.direct = n->sample && (!n->cell.instrument || !(en->song_flags & TABBY_SONG_INSTRUMENTS));
	if (lv.direct)
		lv.cell.instrument = (uint16_t)n->sample;
	plays = it_live_sample(en, &lv);
	if (plays < 0)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (n->flags & TABBY_NOTE_TRACKER_KEY)
		return key_on(ip, n, id);
	if (!plays && n->cell.note)
		return TABBY_PLAYER_OK;
	if (plays == 1)
		lv.id = *id = new_id(ip, 0);
	ip->keys[n->channel] = 0;
	if (ip->ended || !ip->order_count) {
		silence(ip);
		enter(ip, TABBY_MODE_IDLE, ip->cur_order, 0);
	}
	ip->live_set |= (uint64_t)1 << n->channel;
	ip->live[n->channel] = lv;
	ip->live[n->channel].state = IT_LIVE_WAITING;
	if (ip->mode == TABBY_MODE_IDLE && !sounding(ip)) {
		/* nothing to stay in step with: a new tick starts with the note */
		ip->frames_left = 0;
		en->t.remain = 1;
		return TABBY_PLAYER_OK;
	}
	if (n->start == TABBY_NOTE_NEXT_TICK || ip->frames_left == 0)
		return TABBY_PLAYER_OK;

	/* now, in the middle of the song's tick: this channel's voice alone */
	en->midi.posting = IT_POST_KEEP;
	cur[0] = v->cur[0];
	cur[1] = v->cur[1];
	it_live_begin(en, v, &ip->live[n->channel], ip->next_speed ? ip->next_speed : en->t.speed);
	/* the old note's ramp may not be over */
	v->cur[0] = cur[0];
	v->cur[1] = cur[1];
	it_live_run(en, v, n->channel, &ip->live[n->channel], (int32_t)ip->cur_row);
	i = (int)en->t.tick_len;
	en->t.tick_len = ip->frames_left;
	if (it_live_update(en, v, n->channel, &ip->live[n->channel]) != IT_VOICE_IDLE)
		add_to_mix(ip, n->channel);
	it_voice_updated(v);
	en->t.tick_len = (uint32_t)i;
	en->midi.posting = IT_POST_NONE;
	/* the old note goes on in the voice it moved to */
	for (i = IT_CHANNELS; i < IT_VOICES; i++)
		if (ip->v[i].owner == n->channel + 1 && ip->v[i].plen)
			add_to_mix(ip, i);
	return TABBY_PLAYER_OK;
}

void it_player_note_off(struct it_player *ip, uint32_t id, int how)
{
	int i;

	ip->en.midi.posting = IT_POST_KEEP;
	for (i = 0; i < IT_CHANNELS; i++) {
		if (!ip->keys[i] || (id && ip->keys[i] != id))
			continue;
		/* whatever the channel plays by now */
		if (how == TABBY_NOTE_RELEASE)
			it_key_off(&ip->en, &ip->v[i]);
		ip->keys[i] = 0;
	}
	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		if (i < IT_CHANNELS && ((ip->live_set >> i) & 1) && (id ? ip->live[i].id == id : ip->live[i].id != 0)) {
			struct it_live *lv = &ip->live[i];

			if (!lv->sounded && how != TABBY_NOTE_STOP) {
				lv->end = how + 1;
				continue;
			}
			/* nothing in the cell may start it again */
			if (how == TABBY_NOTE_STOP) {
				if (lv->state == IT_LIVE_RUNNING)
					it_live_stop(&ip->en, v, i, lv);
				ip->live_set &= ~((uint64_t)1 << i);
			}
		}
		if (how == TABBY_NOTE_RELEASE && (v->id & IT_KEY_ID))
			continue;
		if (v->plen && (id ? v->id == id : v->id != 0))
			it_end_note(&ip->en, v, i < IT_CHANNELS ? i : -1, how);
	}
	ip->en.midi.posting = IT_POST_NONE;
}

uint32_t it_player_next_tick(const struct it_player *ip)
{
	return ip->ended || ip->mode == TABBY_MODE_IDLE ? 0 : ip->frames_left;
}

/* ------------------------------------------------------------------------ */
/* Rebind */

int it_player_rebind(struct it_player *ip)
{
	struct it_records gone = ip->recs[1];
	int i;

	ip->recs[1] = ip->recs[0];
	bind_records(ip);
	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		/* a voice still on the records that go now takes the new ones */
		v->ins_rec = v->ins && !v->ins_rec;
		v->smp_rec = v->smp && !v->smp_rec;
		it_voice_recheck(&ip->en, v);
	}
	tabby_song_instruments_release(gone.insset);
	tabby_song_bank_release(gone.bank);
	return TABBY_PLAYER_OK;
}

void it_player_assets(const struct it_player *ip, struct tabby_player_assets *a)
{
	int i;

	for (i = 0; i < 2; i++) {
		a->bank[i] = ip->recs[i].bank;
		a->insset[i] = ip->recs[i].insset;
	}
}
