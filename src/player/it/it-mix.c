/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules mixer (SPEC-player-it-mixer): the position walk with its
 * runs and windows, the kernels, the resonant filter, ramps, tails and the
 * output conversions. */

#include <string.h>

#include "player/it/it.h"
#include "player/it/it_tables.h"

#define ONE ((int64_t)1 << 32)

/* Where a run reads its points: frames 0..length - 1 of data, with one frame
 * to repeat on each side. A loop block (mixer 3.3) is read the same way. */
struct reader {
	const void *data;
	const void *before, *after;
	int64_t length;
	int64_t base;      /* frame of data = position's whole part - base */
	int bits16, chans, mode;
};

#define POINT int8_t
#define CHANS 1
#define NAME(k) k##_8_mono
#include "player/it/it-interp.h"
#define POINT int8_t
#define CHANS 2
#define NAME(k) k##_8_stereo
#include "player/it/it-interp.h"
#define POINT int16_t
#define CHANS 1
#define NAME(k) k##_16_mono
#include "player/it/it-interp.h"
#define POINT int16_t
#define CHANS 2
#define NAME(k) k##_16_stereo
#include "player/it/it-interp.h"

static void interpolate(const struct reader *rd, const void *data, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
	if (rd->bits16) {
		if (rd->chans == 2)
			interpolate_16_stereo(data, pos, inc, n, o, rd->mode);
		else
			interpolate_16_mono(data, pos, inc, n, o, rd->mode);
	} else {
		if (rd->chans == 2)
			interpolate_8_stereo(data, pos, inc, n, o, rd->mode);
		else
			interpolate_8_mono(data, pos, inc, n, o, rd->mode);
	}
}

/* How many of the next most frames keep the position within room of where it
 * is, for a step of mag; at least 1. The division is only for a run that
 * gets cut short. */
static uint32_t frames_within(int64_t room, int64_t mag, uint32_t most)
{
	if ((int64_t)(most - 1) * mag <= room)
		return most;
	return room < 0 ? 1 : (uint32_t)(room / mag) + 1;
}

/* Whole frames an edge copy covers, besides the points around them */
#define EDGE 8

/* Interpolates n frames from pos on. Away from the ends of the data the
 * kernels read it directly; near them they read a copy of the frames there
 * with the edge frames repeated, so no kernel has to check its reads. */
static void read_frames(const struct reader *rd, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
	/* the points before and after the current one that each kernel reads,
	 * indexed by mode */
	static const uint8_t before[] = { 0, 0, 1, 3, 1 }, after[] = { 0, 1, 2, 4, 2 };
	const int lo = before[rd->mode], hi = after[rd->mode];
	const int64_t mag = inc < 0 ? -inc : inc;

	pos -= rd->base * ONE;
	while (n > 0) {
		const int64_t w = pos >> 32;
		uint32_t count;

		if (w >= lo && w < rd->length - hi) {
			count = frames_within(inc < 0 ? pos - lo * ONE : (rd->length - hi) * ONE - 1 - pos, mag, n);
			interpolate(rd, rd->data, pos, inc, count, o);
		} else {
			int16_t copy[(EDGE + 8) * 2];
			const size_t frame = (size_t)rd->chans << rd->bits16;
			const int64_t first = inc < 0 ? w - (EDGE - 1) : w;
			int k;

			for (k = 0; k < EDGE + lo + hi; k++) {
				const int64_t x = first - lo + k;
				const void *from = x < 0 ? rd->before : x >= rd->length ? rd->after
					: (const uint8_t *)rd->data + (size_t)x * frame;

				memcpy((uint8_t *)copy + (size_t)k * frame, from, frame);
			}
			count = frames_within(inc < 0 ? pos - first * ONE : (first + EDGE) * ONE - 1 - pos, mag, n);
			interpolate(rd, copy, pos - (first - lo) * ONE, inc, count, o);
		}
		pos += (int64_t)count * inc;
		o += count * (uint32_t)rd->chans;
		n -= count;
	}
}

static int32_t clip_hist(int32_t h)
{
	return h < -65536 ? -65536 : h > 65534 ? 65534 : h;
}

/* The resonant filter over n values, stride apart, of one sample channel
 * (mixer 5.2) */
static void filter(struct it_voice *v, int pair, int32_t *o, uint32_t n, int stride)
{
	const int32_t A = v->fa, B = v->fb, C = v->fc;
	int32_t h1 = v->hist[pair][0], h2 = v->hist[pair][1];
	int32_t c1 = clip_hist(h1), c2 = clip_hist(h2);

	for (; n > 0; n--, o += stride) {
		const int32_t t = (int32_t)(((int64_t)*o * A + (int64_t)c1 * B + (int64_t)c2 * C + ((int64_t)1 << 23)) >> 24);

		h2 = h1;
		c2 = c1;
		h1 = t;
		c1 = clip_hist(t);
		*o = t;
	}
	v->hist[pair][0] = h1;
	v->hist[pair][1] = h2;
}

static int32_t decay_step(int32_t t)
{
	return t > 0 ? (int32_t)(((int64_t)t + 255) >> 8) : t >> 8;
}

static int32_t wadd(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a + (uint32_t)b);
}

/* Adds n frames at the voice's current volumes. in holds a value per frame,
 * or a pair for a stereo sample. */
static void add_flat(const struct it_voice *v, int32_t *out, const int32_t *in, uint32_t n, int stereo)
{
	const uint32_t l = (uint32_t)v->cur[0], r = (uint32_t)v->cur[1];
	uint32_t i;

	if (stereo) {
		for (i = 0; i < n; i++) {
			out[2 * i] = (int32_t)((uint32_t)out[2 * i] + (uint32_t)in[2 * i] * l);
			out[2 * i + 1] = (int32_t)((uint32_t)out[2 * i + 1] + (uint32_t)in[2 * i + 1] * r);
		}
	} else {
		for (i = 0; i < n; i++) {
			out[2 * i] = (int32_t)((uint32_t)out[2 * i] + (uint32_t)in[i] * l);
			out[2 * i + 1] = (int32_t)((uint32_t)out[2 * i + 1] + (uint32_t)in[i] * r);
		}
	}
}

/* The same with the volumes ramping (mixer 6.1) */
static void add_ramped(struct it_voice *v, int32_t *out, const int32_t *in, uint32_t n, int stereo)
{
	const int32_t sl = v->step[0], sr = v->step[1];
	int32_t l = v->acc[0], r = v->acc[1];
	uint32_t i;

	for (i = 0; i < n; i++) {
		l = wadd(l, sl);
		r = wadd(r, sr);
		out[2 * i] = (int32_t)((uint32_t)out[2 * i] + (uint32_t)in[0] * (uint32_t)(l >> 12));
		out[2 * i + 1] = (int32_t)((uint32_t)out[2 * i + 1] + (uint32_t)in[stereo] * (uint32_t)(r >> 12));
		in += 1 + stereo;
	}
	v->acc[0] = l;
	v->acc[1] = r;
	v->cur[0] = l >> 12;
	v->cur[1] = r >> 12;
}

/* Frames mixed at a time, which sizes the buffer between the steps */
#define CHUNK 128

/* Mixes n frames of a run into out: interpolation, filter, volumes, and the
 * tail offsets from the last frame (mixer 4.1) */
static void mix_run(struct it_voice *v, const struct reader *rd, int32_t *out, uint32_t n, int ramp)
{
	const int stereo = rd->chans == 2;
	int32_t tmp[CHUNK * 2];
	int64_t pos = v->pos;

	while (n > 0) {
		const uint32_t count = n < CHUNK ? n : CHUNK;
		const int32_t *last = tmp + (count - 1) * (uint32_t)rd->chans;

		read_frames(rd, pos, v->inc, count, tmp);
		if (v->flags & IT_F_FILTER) {
			filter(v, 0, tmp, count, rd->chans);
			if (stereo)
				filter(v, 1, tmp + 1, count, 2);
		}
		if (ramp)
			add_ramped(v, out, tmp, count, stereo);
		else
			add_flat(v, out, tmp, count, stereo);
		if (count == n) {
			v->tail[0] = (int32_t)((uint32_t)last[0] * (uint32_t)v->cur[0]);
			v->tail[1] = (int32_t)((uint32_t)last[stereo] * (uint32_t)v->cur[1]);
		}
		pos += (int64_t)count * v->inc;
		out += 2 * count;
		n -= count;
	}
}

/* The bound check (mixer 4.2); 0 when the voice stops */
static int bound_check(struct it_voice *v)
{
	const int loops = (v->flags & IT_F_LOOP) != 0;
	const int64_t L = loops ? (int64_t)v->loop_start : 0, P = v->plen;
	const int64_t ls = v->loop_start;
	int64_t w;

	if (v->inc == 0 || P == 0)
		return 0;
	if (v->pos < L * ONE) {
		if (v->inc < 0) {
			v->pos = L * ONE + (L * ONE - v->pos);
			if (v->pos < L * ONE || v->pos >= (int64_t)((uint32_t)(v->loop_start + v->plen) / 2) * ONE)
				v->pos = L * ONE;
			v->inc = -v->inc;
			v->flags &= ~IT_F_BACKWARDS;
			if (!loops || v->pos >= P * ONE) {
				v->pos = P * ONE;
				return 0;
			}
		} else if (v->pos < 0) {
			v->pos = 0;
		}
	} else if (v->pos >= P * ONE) {
		if (!loops)
			return 0;
		if (v->flags & IT_F_PINGPONG) {
			const int64_t over = v->pos - P * ONE;

			if (v->inc > 0) {
				v->inc = -v->inc;
				v->flags |= IT_F_BACKWARDS;
			}
			if (over < ((int64_t)v->loop_end - (int64_t)v->loop_start - 1) * ONE)
				v->pos = (P - 1) * ONE - over;
			else
				v->pos = ls * ONE;
		} else {
			if (v->inc < 0)
				v->inc = -v->inc;
			v->pos += (L - P) * ONE;
			if (v->pos < L * ONE)
				v->pos = ls * ONE;
			v->wrapped = 1;
		}
	}
	w = v->pos >> 32;
	if (w < L && (w < 0 || v->inc < 0))
		return 0;
	if (w < 0 || w >= P)
		return 0;
	if (v->pos < ls * ONE || v->pos >= (ls + 16) * ONE)
		v->wrapped = 0;
	return 1;
}

static void stop_voice(struct it_engine *en, struct it_voice *v, int32_t *buf, uint32_t from, uint32_t n, int muted)
{
	uint32_t i;
	int ch;

	v->pos = 0;
	v->plen = 0;
	v->rampn = 0;
	v->flags &= ~IT_F_BACKWARDS;
	for (i = from; buf && i < n; i++) {
		for (ch = 0; ch < 2; ch++) {
			const int32_t s = decay_step(v->tail[ch]);

			v->tail[ch] = wadd(v->tail[ch], -s);
			buf[2 * i + ch] = wadd(buf[2 * i + ch], s);
		}
	}
	if (!muted) {
		en->dry[0] = wadd(en->dry[0], v->tail[0]);
		en->dry[1] = wadd(en->dry[1], v->tail[1]);
	}
	v->tail[0] = v->tail[1] = 0;
}

/* Picks what a run at the voice's position reads and how many of the next
 * most frames it covers (mixer 4.3, 4.4): up to a bound or to where another
 * window takes over, never past either */
static uint32_t plan_run(const struct it_voice *v, const struct tabby_edge_it *E, struct reader *rd, uint32_t most)
{
	const int64_t q = v->pos, mag = v->inc < 0 ? -v->inc : v->inc;
	const int64_t ls = v->loop_start, le = v->loop_end;
	int64_t lo = 0, hi = v->plen;      /* the frames the run may play */

	if (v->flags & IT_F_LOOP) {
		const void *block = (v->flags & IT_F_SUSTAIN) ? E->sus : E->loop;
		const int64_t A = le - 16 > ls ? le - 16 : ls;      /* the loop-end window's start */

		lo = ls;
		if (q >= A * ONE) {
			lo = A;
			if (v->inc < 0 || q < le * ONE) {
				rd->base = le - 32;
				hi = le;
			} else {
				block = NULL;
			}
		} else if (v->wrapped && v->inc > 0 && q >= ls * ONE && q < (ls + 16) * ONE) {
			rd->base = ls - 32;
			hi = ls + 16 < A ? ls + 16 : A;
		} else {
			block = NULL;
			hi = A < hi ? A : hi;
		}
		if (block) {
			rd->data = block;
			rd->before = block;
			rd->after = (const uint8_t *)block + ((size_t)(63 * rd->chans) << rd->bits16);
			rd->length = 64;
		} else {
			rd->base = 0;
		}
	}
	return frames_within(v->inc < 0 ? q - lo * ONE : hi * ONE - 1 - q, mag, most);
}

/* buf NULL: the seek's advance, which moves the voice without mixing it
 * (SPEC-player-it-seek 4.6) */
static void mix_voice(struct it_engine *en, struct it_voice *v, int32_t *buf, uint32_t n, int muted, int mixing)
{
	const struct tabby_song_sample *S = it_voice_sample(en, v);
	const struct tabby_edge_it *E = en->pool ? &en->edges[v->smp_rec]
		: tabby_song_edge_it(en->recs[v->smp_rec].bank, v->smp);
	uint32_t done = 0;

	while (done < n) {
		const int ramping = v->rampn != 0;
		uint32_t count = n - done;
		struct reader rd;
		int64_t last_pos;

		if (ramping && (uint32_t)v->rampn < count)
			count = (uint32_t)v->rampn;
		if (!buf)
			v->tail[0] = v->tail[1] = 0;
		if (!mixing || !v->has_data || !S || !S->data || !E || !E->before || !bound_check(v)) {
			stop_voice(en, v, buf, done, n, muted);
			return;
		}
		rd.data = S->data;
		rd.before = E->before;
		rd.after = E->after;
		rd.length = S->length;
		rd.base = 0;
		rd.bits16 = (S->flags & TABBY_SAMPLE_16BIT) != 0;
		rd.chans = (S->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
		rd.mode = (v->flags & IT_F_NOINTERP) ? TABBY_INTERP_NEAREST : en->interp;
		count = plan_run(v, E, &rd, count);

		if (buf) {
			if (!ramping && v->cur[0] == 0 && v->cur[1] == 0)
				v->tail[0] = v->tail[1] = 0;
			else
				mix_run(v, &rd, buf + 2 * done, count, ramping);
		}
		last_pos = v->pos + (int64_t)(count - 1) * v->inc;
		v->pos = last_pos + v->inc;
		if (ramping) {
			if ((uint32_t)v->rampn <= count) {
				v->cur[0] = v->tgt[0];
				v->cur[1] = v->tgt[1];
				v->step[0] = v->step[1] = 0;
				v->rampn = 0;
				if ((v->flags & IT_F_NOTEFADE) && v->fade == 0)
					v->plen = 0;
			} else {
				v->rampn -= (int32_t)count;
			}
		}
		if (last_pos < (int64_t)v->loop_start * ONE || last_pos >= ((int64_t)v->loop_start + 16) * ONE)
			v->wrapped = 0;
		done += count;
	}
}

static int voice_muted(const struct it_engine *en, int idx)
{
	const int ch = idx < en->bg ? idx : en->v[idx].owner - 1;

	return ch >= 0 && ch < IT_CHANNELS && ((en->muted >> ch) & 1);
}

void it_mix_piece(struct it_engine *en, const uint16_t *list, int count, int32_t *work, uint32_t n)
{
	uint32_t i;
	int k;

	if (en->dry[0] || en->dry[1]) {
		for (i = 0; i < n; i++) {
			for (k = 0; k < 2; k++) {
				const int32_t s = decay_step(en->dry[k]);

				en->dry[k] = wadd(en->dry[k], -s);
				work[2 * i + k] = s;
			}
		}
	} else {
		memset(work, 0, (size_t)n * 2 * sizeof(*work));
	}
	for (k = 0; k < count; k++) {
		const int idx = list[k];
		struct it_voice *v = &en->v[idx];
		const int mixing = v->has_data;

		if (!mixing && !v->tail[0] && !v->tail[1])
			continue;
		if (voice_muted(en, idx)) {
			memset(en->mutework, 0, (size_t)n * 2 * sizeof(int32_t));
			mix_voice(en, v, en->mutework, n, 1, mixing);
		} else {
			mix_voice(en, v, work, n, 0, mixing);
		}
	}
	if (en->channels == 1) {
		for (i = 0; i < n; i++)
			work[i] = (int32_t)(((int64_t)wadd(work[2 * i], work[2 * i + 1])) >> 1);
	}
}

void it_advance_piece(struct it_engine *en, const uint16_t *list, int count, uint32_t n)
{
	uint32_t i;
	int k;

	for (i = 0; i < n && (en->dry[0] || en->dry[1]); i++) {
		for (k = 0; k < 2; k++)
			en->dry[k] = wadd(en->dry[k], -decay_step(en->dry[k]));
	}
	for (k = 0; k < count; k++) {
		struct it_voice *v = &en->v[list[k]];
		const int mixing = v->has_data;

		if (!mixing && !v->tail[0] && !v->tail[1])
			continue;
		mix_voice(en, v, NULL, n, 0, mixing);
	}
}

void it_convert(const struct it_engine *en, const int32_t *work, void *out, uint32_t n, int format)
{
	const int32_t top = (1 << 26) - 1, bottom = -(1 << 26);
	const uint32_t count = n * (uint32_t)en->channels;
	uint32_t i;

	switch (format) {
	case TABBY_PLAYER_S16: {
		int16_t *o = (int16_t *)out;

		for (i = 0; i < count; i++) {
			const int32_t a = work[i] < bottom ? bottom : work[i] > top ? top : work[i];

			o[i] = (int16_t)(a >> 11);
		}
		break;
	}
	case TABBY_PLAYER_FLOAT: {
		float *o = (float *)out;

		for (i = 0; i < count; i++)
			o[i] = (float)work[i] * (1.0f / 67108864.0f);
		break;
	}
	case TABBY_PLAYER_S32_ADD: {
		int32_t *o = (int32_t *)out;

		for (i = 0; i < count; i++)
			o[i] = wadd(o[i], work[i] >> 11);
		break;
	}
	default: {
		int32_t *o = (int32_t *)out;

		for (i = 0; i < count; i++) {
			const int32_t a = work[i] < bottom ? bottom : work[i] > top ? top : work[i];

			o[i] = (int32_t)((uint32_t)a << 5);
		}
		break;
	}
	}
}
