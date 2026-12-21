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

enum { WIN_DATA = 0, WIN_LOOP_END, WIN_POST_WRAP };

/* Where a run reads its points */
struct reader {
	const void *data;
	const void *before, *after, *block;
	int64_t length;
	int64_t base;      /* block frame = x - base */
	int win;
	int bits16, chans;
};

static int32_t raw(const void *p, int bits16, size_t i)
{
	return bits16 ? ((const int16_t *)p)[i] : ((const int8_t *)p)[i];
}

static int32_t point(const struct reader *rd, int64_t x, int ch)
{
	if (rd->win != WIN_DATA && rd->block) {
		int64_t k = x - rd->base;

		if (k < 0)
			k = 0;
		if (k > 63)
			k = 63;
		return raw(rd->block, rd->bits16, (size_t)k * rd->chans + ch);
	}
	if (x < 0)
		return raw(rd->before, rd->bits16, (size_t)ch);
	if (x >= rd->length)
		return raw(rd->after, rd->bits16, (size_t)ch);
	return raw(rd->data, rd->bits16, (size_t)x * rd->chans + ch);
}

static int32_t kernel(const struct it_player *ip, const struct it_voice *v, const struct reader *rd, int64_t pos,
	int ch)
{
	const int64_t w = pos >> 32;
	const uint32_t f = (uint32_t)pos;
	const int b16 = rd->bits16;
	int mode = ip->interp;
	int k;

	if (v->flags & IT_F_NOINTERP)
		mode = TABBY_INTERP_NEAREST;
	switch (mode) {
	case TABBY_INTERP_LINEAR: {
		const int32_t t = (int32_t)(f >> 24), x0 = point(rd, w, ch), x1 = point(rd, w + 1, ch);

		if (b16)
			return x0 + ((t * (x1 - x0)) >> 8);
		return x0 * 256 + t * (x1 - x0);
	}
	case TABBY_INTERP_CUBIC: {
		const int16_t *S = &it_cubic[(f >> 22) * 4];
		int32_t sum = 0;

		for (k = 0; k < 4; k++)
			sum += S[k] * point(rd, w + k - 1, ch);
		return b16 ? sum >> 14 : sum >> 6;
	}
	case TABBY_INTERP_POLYPHASE: {
		const int16_t *W = &it_sinc[(((f >> 16) + 16) >> 5) * 8];
		int32_t h1 = 0, h2 = 0;

		for (k = 0; k < 4; k++)
			h1 += W[k] * point(rd, w + k - 3, ch);
		for (k = 4; k < 8; k++)
			h2 += W[k] * point(rd, w + k - 3, ch);
		return b16 ? ((h1 >> 1) + (h2 >> 1)) >> 14 : ((h1 >> 1) + (h2 >> 1)) >> 6;
	}
	case TABBY_INTERP_GAUSSIAN: {
		const int16_t *G = it_gauss;
		const uint32_t i = f >> 24;
		const int32_t sum = G[255 - i] * point(rd, w - 1, ch) + G[511 - i] * point(rd, w, ch)
			+ G[256 + i] * point(rd, w + 1, ch) + G[i] * point(rd, w + 2, ch);

		return b16 ? sum >> 15 : sum >> 7;
	}
	default: {
		const int32_t x0 = point(rd, w, ch);
		return b16 ? x0 : x0 * 256;
	}
	}
}

static int32_t clip_hist(int32_t h)
{
	return h < -65536 ? -65536 : h > 65534 ? 65534 : h;
}

static int32_t filter(struct it_voice *v, int pair, int32_t V)
{
	const int64_t t = ((int64_t)V * v->fa + (int64_t)clip_hist(v->hist[pair][0]) * v->fb
		+ (int64_t)clip_hist(v->hist[pair][1]) * v->fc + ((int64_t)1 << 23)) >> 24;

	v->hist[pair][1] = v->hist[pair][0];
	v->hist[pair][0] = (int32_t)t;
	return (int32_t)t;
}

static int32_t decay_step(int32_t t)
{
	return t > 0 ? (int32_t)(((int64_t)t + 255) >> 8) : t >> 8;
}

static int32_t wadd(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a + (uint32_t)b);
}

/* Frames from a whose position stays at or below b - 1.0 (mixer 4.4) */
static int64_t distance(int64_t a, int64_t b, int64_t inc)
{
	const int64_t m = inc < 0 ? -inc : inc;

	if (a >= b)
		return 1;
	return (int64_t)(int32_t)(uint32_t)((b - a - ONE) / m) + 1;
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

static void stop_voice(struct it_player *ip, struct it_voice *v, int32_t *buf, uint32_t from, uint32_t n, int muted)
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
		ip->dry[0] = wadd(ip->dry[0], v->tail[0]);
		ip->dry[1] = wadd(ip->dry[1], v->tail[1]);
	}
	v->tail[0] = v->tail[1] = 0;
}

/* buf NULL: the seek's advance, which moves the voice without mixing it
 * (SPEC-player-it-seek 4.6) */
static void mix_voice(struct it_player *ip, struct it_voice *v, int32_t *buf, uint32_t n, int muted, int mixing)
{
	const struct tabby_song_sample *S = it_voice_sample(ip, v);
	const struct tabby_edge_it *E = tabby_song_edge_it(v->smp_old ? ip->old.bank : ip->bank, v->smp);
	uint32_t done = 0;

	while (done < n) {
		uint32_t R = n - done, count, i;
		const int ramp_start = v->rampn != 0;
		struct reader rd;
		int64_t q, e, A = 0;
		int64_t cap, mag;
		int end_check = 1;
		int32_t lastl = 0, lastr = 0;
		int64_t last_pos;

		if (v->rampn && (uint32_t)v->rampn < R)
			R = (uint32_t)v->rampn;
		if (!buf)
			v->tail[0] = v->tail[1] = 0;
		if (!mixing || !v->has_data || !S || !S->data || !E || !E->before || !bound_check(v)) {
			stop_voice(ip, v, buf, done, n, muted);
			return;
		}
		rd.data = S->data;
		rd.before = E->before;
		rd.after = E->after;
		rd.block = (v->flags & IT_F_SUSTAIN) ? E->sus : E->loop;
		rd.length = S->length;
		rd.win = WIN_DATA;
		rd.base = 0;
		rd.bits16 = (S->flags & TABBY_SAMPLE_16BIT) != 0;
		rd.chans = (S->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;

		q = v->pos;
		mag = v->inc < 0 ? -v->inc : v->inc;
		cap = 16384 / ((mag >> 32) + 1);
		if (cap < 2)
			cap = 2;
		count = (uint32_t)(R < cap ? R : cap);
		e = (q + (int64_t)(count - 1) * v->inc) >> 32;
		if (v->flags & IT_F_LOOP) {
			const int64_t ls = v->loop_start, le = v->loop_end;

			A = le < 16 ? ls : (ls > le - 16 ? ls : le - 16);
			if (q >= A * ONE) {
				int64_t c;

				rd.win = WIN_LOOP_END;
				rd.base = le - 32;
				if (v->inc < 0) {
					c = distance(A * ONE, q, v->inc);
				} else if (q <= le * ONE) {
					c = distance(q, le * ONE, v->inc);
				} else {
					c = distance(q, (int64_t)v->plen * ONE, v->inc);
					rd.win = WIN_DATA;
				}
				count = (uint32_t)(c < 1 ? 1 : c > R ? R : c);
				end_check = 0;
			} else if (v->wrapped && v->inc > 0 && q >= ls * ONE && q < (ls + 16) * ONE) {
				const int64_t lim = (ls + 16) < A ? (ls + 16) : A;
				const int64_t c = distance(q, lim * ONE, v->inc);

				rd.win = WIN_POST_WRAP;
				rd.base = ls - 32;
				count = (uint32_t)(c < 1 ? 1 : c > R ? R : c);
				end_check = 0;
			} else if (v->inc > 0 && e >= A && count > 1) {
				const int64_t c = distance(q, A * ONE, v->inc);

				count = (uint32_t)(c < 1 ? 1 : c > R ? R : c);
				end_check = 0;
			}
		}
		if (end_check) {
			const int64_t L = (v->flags & IT_F_LOOP) ? (int64_t)v->loop_start : 0;
			int64_t c = count;

			if (v->inc < 0) {
				if (e < L)
					c = distance(L * ONE, q, v->inc);
			} else if (e >= (int64_t)v->plen) {
				c = distance(q, (int64_t)v->plen * ONE, v->inc);
			}
			count = (uint32_t)(c < 1 ? 1 : c > R ? R : c);
		}
		if (!rd.block)
			rd.win = WIN_DATA;

		last_pos = v->pos + (int64_t)(count - 1) * v->inc;
		if (!buf) {
			v->pos += (int64_t)count * v->inc;
		} else if (!ramp_start && v->cur[0] == 0 && v->cur[1] == 0) {
			v->pos += (int64_t)count * v->inc;
			v->tail[0] = v->tail[1] = 0;
		} else {
			int32_t *o = buf + 2 * done;
			const int stereo = rd.chans == 2;
			const int filt = (v->flags & IT_F_FILTER) != 0;

			for (i = 0; i < count; i++) {
				int32_t a = kernel(ip, v, &rd, v->pos, 0), b, lf, rf;

				if (filt)
					a = filter(v, 0, a);
				if (stereo) {
					b = kernel(ip, v, &rd, v->pos, 1);
					if (filt)
						b = filter(v, 1, b);
				} else {
					b = a;
				}
				if (ramp_start) {
					v->acc[0] = wadd(v->acc[0], v->step[0]);
					v->acc[1] = wadd(v->acc[1], v->step[1]);
					lf = v->acc[0] >> 12;
					rf = v->acc[1] >> 12;
				} else {
					lf = v->cur[0];
					rf = v->cur[1];
				}
				lastl = (int32_t)((uint32_t)a * (uint32_t)lf);
				lastr = (int32_t)((uint32_t)b * (uint32_t)rf);
				o[2 * i] = wadd(o[2 * i], lastl);
				o[2 * i + 1] = wadd(o[2 * i + 1], lastr);
				v->pos += v->inc;
			}
			v->tail[0] = lastl;
			v->tail[1] = lastr;
			if (ramp_start) {
				v->cur[0] = v->acc[0] >> 12;
				v->cur[1] = v->acc[1] >> 12;
			}
		}
		if (ramp_start) {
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

static int voice_muted(const struct it_player *ip, int idx)
{
	const int ch = idx < IT_CHANNELS ? idx : ip->v[idx].owner - 1;

	return ch >= 0 && ch < IT_CHANNELS && ((ip->muted >> ch) & 1);
}

void it_mix_piece(struct it_player *ip, int32_t *work, uint32_t n)
{
	uint32_t i;
	int k;

	if (ip->dry[0] || ip->dry[1]) {
		for (i = 0; i < n; i++) {
			for (k = 0; k < 2; k++) {
				const int32_t s = decay_step(ip->dry[k]);

				ip->dry[k] = wadd(ip->dry[k], -s);
				work[2 * i + k] = s;
			}
		}
	} else {
		memset(work, 0, (size_t)n * 2 * sizeof(*work));
	}
	for (k = 0; k < ip->nmix; k++) {
		const int idx = ip->mixlist[k];
		struct it_voice *v = &ip->v[idx];
		const int mixing = v->has_data;

		if (!mixing && !v->tail[0] && !v->tail[1])
			continue;
		if (voice_muted(ip, idx)) {
			memset(ip->mutework, 0, (size_t)n * 2 * sizeof(int32_t));
			mix_voice(ip, v, ip->mutework, n, 1, mixing);
		} else {
			mix_voice(ip, v, work, n, 0, mixing);
		}
	}
	if (ip->channels == 1) {
		for (i = 0; i < n; i++)
			work[i] = (int32_t)(((int64_t)wadd(work[2 * i], work[2 * i + 1])) >> 1);
	}
}

void it_advance_piece(struct it_player *ip, uint32_t n)
{
	uint32_t i;
	int k;

	for (i = 0; i < n && (ip->dry[0] || ip->dry[1]); i++) {
		for (k = 0; k < 2; k++)
			ip->dry[k] = wadd(ip->dry[k], -decay_step(ip->dry[k]));
	}
	for (k = 0; k < ip->nmix; k++) {
		struct it_voice *v = &ip->v[ip->mixlist[k]];
		const int mixing = v->has_data;

		if (!mixing && !v->tail[0] && !v->tail[1])
			continue;
		mix_voice(ip, v, NULL, n, 0, mixing);
	}
}

void it_convert(const struct it_player *ip, const int32_t *work, void *out, uint32_t n, int format)
{
	const uint32_t count = n * (uint32_t)ip->channels;
	uint32_t i;

	for (i = 0; i < count; i++) {
		int32_t a = work[i];

		switch (format) {
		case TABBY_PLAYER_S16:
			if (a < -(1 << 26))
				a = -(1 << 26);
			if (a > (1 << 26) - 1)
				a = (1 << 26) - 1;
			((int16_t *)out)[i] = (int16_t)(a >> 11);
			break;
		case TABBY_PLAYER_FLOAT:
			((float *)out)[i] = (float)a * (1.0f / 67108864.0f);
			break;
		case TABBY_PLAYER_S32_ADD:
			((int32_t *)out)[i] = wadd(((int32_t *)out)[i], a >> 11);
			break;
		default:
			if (a < -(1 << 26))
				a = -(1 << 26);
			if (a > (1 << 26) - 1)
				a = (1 << 26) - 1;
			((int32_t *)out)[i] = (int32_t)((uint32_t)a << 5);
			break;
		}
	}
}
