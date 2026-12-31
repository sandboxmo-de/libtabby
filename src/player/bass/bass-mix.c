/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS engine's mixer: a voice's frames into the accumulator, and the
 * accumulator into the output formats. */

#include "bass-engine.h"

#include <math.h>
#include <string.h>

/* No fused multiply-adds, so the filter and step come out the same on every
 * platform. */
#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
# pragma GCC optimize("fp-contract=off")
#endif

/* An edge value that isn't used: without TAIL_FADE the record's fade values
 * are left out (SPEC-player-bass 4.4) */
static int left_out(const struct bass_smp *s, uint32_t b, const struct tabby_edge_override *v)
{
	return !(b & BASS_B_TAIL_FADE) && !s->loop && v->frame < s->length;
}

int bass_smp_setup(struct bass_smp *s, const struct tabby_song_sample *ss, uint32_t b, uint32_t flags,
	const struct tabby_edge_override *ov, uint32_t count)
{
	uint32_t o, from, near;

	memset(s, 0, sizeof(*s));
	if ((!ss->data && ss->ownership != TABBY_POINTS_LET_GO) || !ss->length || (ss->flags & TABBY_SAMPLE_ADLIB))
		return 0;
	/* 1.x gives an IT sample of exactly 2 frames length 0 */
	if ((b & BASS_B_EFFECTS_1X) && (flags & BASS_FMT_IT) && ss->length == 2)
		return 0;
	/* and both builds one an MTM file has, but not an MO3 made from it */
	if (ss->origin == TABBY_SONG_FORMAT_MTM && ss->length == 2)
		return 0;
	s->length = ss->length;
	s->stereo = (ss->flags & TABBY_SAMPLE_STEREO) != 0;
	s->data = ss->data;
	s->bits8 = !(ss->flags & TABBY_SAMPLE_16BIT);
	if ((ss->flags & TABBY_SAMPLE_LOOP) && ss->loop_end > ss->loop_start) {
		s->loop_start = ss->loop_start;
		s->loop_end = MIN(ss->loop_end, ss->length);
		if (s->loop_end > s->loop_start)
			s->loop = (ss->flags & TABBY_SAMPLE_PINGPONG) ? 2 : 1;
	}
	if ((ss->flags & TABBY_SAMPLE_SUSTAIN) && ss->sustain_end > ss->sustain_start) {
		s->sus_start = ss->sustain_start;
		s->sus_end = MIN(ss->sustain_end, ss->length);
		if (s->sus_end > s->sus_start)
			s->sus = (ss->flags & TABBY_SAMPLE_SUS_PINGPONG) ? 2 : 1;
	}

	from = s->length;
	near = s->length > 64 ? s->length - 64 : 0;
	s->lp_frame = UINT32_MAX;
	for (o = 0; o < count; o++) {
		const struct tabby_edge_override *v = &ov[o];
		if (left_out(s, b, v))
			continue;
		if (v->frame >= near) {
			if (v->frame < from)
				from = v->frame;
		} else {
			s->lp_frame = v->frame;
			s->lp_val[v->channel & 1] = v->value;
		}
	}
	s->win_from = from;
	/* a voice turned backwards at the sample's very end reads one frame past
	 * the one after the sample, which is silent */
	s->win_bytes = (size_t)(s->length - from + 2) * (s->stereo + 1) * sizeof(int16_t);
	s->edge_from = s->lp_frame < from ? s->lp_frame : from;
	return 1;
}

void bass_smp_window(struct bass_smp *s, uint32_t b, const struct tabby_edge_override *ov, uint32_t count)
{
	const int nchan = s->stereo + 1;
	const uint32_t from = s->win_from, len = s->length;
	uint32_t f, o;
	int c;

	for (f = from; f <= len + 1; f++)
		for (c = 0; c < nchan; c++)
			s->win[(size_t)(f - from) * nchan + c] = (int16_t)(f < len ? bass_smp_raw(s, c, f) : 0);
	for (o = 0; o < count; o++) {
		const struct tabby_edge_override *v = &ov[o];
		if (!left_out(s, b, v) && v->frame >= from)
			s->win[(size_t)(v->frame - from) * nchan + (v->channel & 1)] = v->value;
	}
}

int32_t bass_smp_get(const struct bass_smp *s, int c, uint32_t i)
{
	if (s->win && i >= s->win_from)
		return s->win[(size_t)(i - s->win_from) * (s->stereo + 1) + c];
	if (i == s->lp_frame)
		return s->lp_val[c];
	return s->data ? bass_smp_raw(s, c, i) : 0;
}

static inline int32_t clamp16(int32_t v)
{
	return (v < -32768) ? -32768 : (v > 32767) ? 32767 : v;
}

static inline int64_t floor_div(int64_t a, int64_t b)
{
	int64_t q = a / b;
	if ((a % b) && ((a < 0) != (b < 0)))
		q--;
	return q;
}

/* A surround voice's right multiplier: the left one mirrored. During a ramp
 * the mixer shifts the negated left volume, which rounds the other way, so
 * the right side is one step larger for most frames of the ramp; 1.x does
 * that without a ramp too. */
static inline int32_t surround_right(int32_t L, int neg_first)
{
	return neg_first ? (int32_t)(-(int64_t)L >> 15) : -(L >> 15);
}

/* The points a run reads are at whole frames from the voice's position. i is
 * that distance, c the channel (0 for mono samples). A run that reaches the
 * edge record looks each point up. */
#define PT(c, i) (edge ? pt_edge(v->smp, bits8, stereo, (c) & stereo, (int64_t)v->pos + (i)) \
	: bits8 ? (int32_t)p8[(i) * (stereo + 1) + ((c) & stereo)] * 256 \
	: (int32_t)p16[(i) * (stereo + 1) + ((c) & stereo)])

/* a point read by a run that reaches the edge record */
static inline TABBY_ALWAYS_INLINE int32_t pt_edge(const struct bass_smp *s, const int bits8, const int stereo,
	int c, int64_t i)
{
	if (i >= (int64_t)s->win_from)
		return s->win[(size_t)(i - s->win_from) * (stereo + 1) + c];
	if (i == (int64_t)s->lp_frame)
		return s->lp_val[c];
	return bits8 ? (int32_t)((const int8_t *)s->data)[i * (stereo + 1) + c] * 256
		: (int32_t)((const int16_t *)s->data)[i * (stereo + 1) + c];
}

/* One frame into the accumulator, which wraps */
static inline void acc_add(int32_t *acc, int k, const int mono, int32_t l, int32_t r)
{
	if (mono) {
		acc[k] = (int32_t)((uint32_t)acc[k] + (uint32_t)l);
	} else {
		acc[2 * k] = (int32_t)((uint32_t)acc[2 * k] + (uint32_t)l);
		acc[2 * k + 1] = (int32_t)((uint32_t)acc[2 * k + 1] + (uint32_t)r);
	}
}

/* The kernels mix one run of frames with no loop end, sample end or ramp end
 * inside. What stays the same over a run comes in as constants, so each
 * combination gets its own loop: the sample layout (8 or 16 bits, mono or
 * interleaved stereo), whether the run reaches the edge record, and mono for
 * BASS's mono mix. There each frame gets the left side's value alone: the
 * voice plays as surround, so that's the surround left gain, and the
 * sample's first channel.
 *
 * at is the position relative to v->pos in 17.15. A run covers less than
 * 65536 frames of the sample, so it stays in 32 bits. */

/* n frames from frame k without the filter. group is set for the frames BASS
 * mixes four at a time, which round and saturate in their own way. */
static inline TABBY_ALWAYS_INLINE void plain_run(const struct bass_voice *v, int32_t *restrict acc, int k, int n,
	const int bits8, const int stereo, const int edge, const int mono, const int group, const int inter,
	const int ramp, const int surround, const int neg_first)
{
	const int8_t *const p8 = bits8 ? (const int8_t *)v->smp->data + (size_t)v->pos * (stereo + 1) : NULL;
	const int16_t *const p16 = bits8 ? NULL : (const int16_t *)v->smp->data + (size_t)v->pos * (stereo + 1);
	const uint32_t step = (uint32_t)v->step;
	const int32_t dl = v->inc[0], dr = v->inc[1];
	uint32_t at = v->frac + (uint32_t)k * step;
	/* a ramp of a note louder than full can go over the end of 32 bits */
	int32_t L = wrap_add(v->cur[0], k * dl), R = wrap_add(v->cur[1], k * dr);
	int32_t vl = L >> 15, vr = surround ? surround_right(L, neg_first) : R >> 15;

	if (group) {
		vl = clamp16(vl);
		vr = clamp16(vr);
	}
	for (; k < n; k++) {
		const ptrdiff_t i = (int32_t)at >> 15;
		const int32_t f = (int32_t)(at & 32767);
		const int32_t a = PT(0, i);
		int32_t sl = a, sr;

		if (inter) {
			const int32_t b = PT(0, i + 1);
			/* the sum stays between the two points, so there's nothing to saturate */
			sl = group ? (a * (32767 - f) + b * f) >> 15 : a + (((b - a) * f) >> 15);
		}
		sr = sl;
		if (stereo && !mono) {
			const int32_t c = PT(1, i);
			sr = c;
			if (inter) {
				const int32_t d = PT(1, i + 1);
				sr = group ? (c * (32767 - f) + d * f) >> 15 : c + (((d - c) * f) >> 15);
			}
		}
		if (ramp) {
			vl = L >> 15;
			vr = surround ? surround_right(L, neg_first) : R >> 15;
			if (group) {
				vl = clamp16(vl);
				vr = clamp16(vr);
			}
			L = wrap_add(L, dl);
			R = wrap_add(R, dr);
		}
		acc_add(acc, k, mono, sl * vl, sr * vr);
		at += step;
	}
}

static inline TABBY_ALWAYS_INLINE void plain_pair(const struct bass_voice *v, int32_t *restrict acc, int grouped,
	int n, const int bits8, const int stereo, const int edge, const int mono, const int inter, const int ramp,
	const int surround, const int neg_first)
{
	plain_run(v, acc, 0, grouped, bits8, stereo, edge, mono, 1, inter, ramp, surround, neg_first);
	plain_run(v, acc, grouped, n, bits8, stereo, edge, mono, 0, inter, ramp, surround, neg_first);
}

static inline TABBY_ALWAYS_INLINE void mix_plain(const struct bass_engine *en, const struct bass_voice *v,
	int32_t *acc, int n, const int bits8, const int stereo, const int edge, const int mono)
{
	const int grouped = (en->b & BASS_B_MMX) ? (n & ~3) : 0;
	const int inter = !(en->b & BASS_B_NONINTER);
	const int ramp = v->inc[0] || v->inc[1];
	const int neg_first = v->ramp_left > 0 || (en->b & BASS_B_SURROUND_1X) != 0;

	if (!ramp && !(v->cur[0] >> 15)
	    && !(v->surround ? surround_right(v->cur[0], neg_first) : v->cur[1] >> 15))
		return;
	/* the common cases get loops of their own; a run at the edge is short */
	if (!edge && inter && !v->surround) {
		if (ramp)
			plain_pair(v, acc, grouped, n, bits8, stereo, edge, mono, 1, 1, 0, 0);
		else
			plain_pair(v, acc, grouped, n, bits8, stereo, edge, mono, 1, 0, 0, 0);
	} else {
		plain_pair(v, acc, grouped, n, bits8, stereo, edge, mono, inter, ramp, v->surround, neg_first);
	}
}

/* A filtered voice's part of the mix wraps at 32 bits as any other's does. What doesn't fit
 * in 64 is 0, which only a filter that grows without end gets to (nan). */
static inline TABBY_ALWAYS_INLINE int32_t low_i32(double x, const int nan)
{
#if UINTPTR_MAX <= 0xFFFFFFFF
	/* a 32-bit processor may have no conversion to 64 bits. Adding 1.5 * 2^52 rounds the
	 * same and leaves the number in the low bits of the double. */
	if (fabs(x) < 2251799813685248.0) {
		uint64_t bits;

		x += 6755399441055744.0;
		memcpy(&bits, &x, sizeof(bits));
		return (int32_t)(uint32_t)bits;
	}
#endif
	x = nearbyint(x);
	/* chosen without a branch, since this is for every frame */
	if (nan)
		x = fabs(x) < 9223372036854775808.0 ? x : 0;
	return (int32_t)(uint32_t)(int64_t)x;
}

/* 2.x: the low bits of the double that x and 1.5 * 2^52 add up to. That's x rounded to an integer while
 * it's below 2^51, and what BASS makes of a larger one (SPEC-player-bass 6.13, D8). Infinity and NaN give
 * 0. A filter only gets there when it grows without end (nan). */
static inline TABBY_ALWAYS_INLINE int32_t low_bits(double x, const int nan)
{
	uint64_t bits;

	if (!nan)
		return low_i32(x, 0);
	x += 6755399441055744.0;
	memcpy(&bits, &x, sizeof(bits));
	/* chosen without a branch, since this is for every frame */
	return (int32_t)((uint32_t)bits & -(uint32_t)(x == x));
}

/* A filtered voice under 1.x: the IIR summed in double (y2's term before
 * y1's), the history rounded to single but the output from the double sum,
 * and the ramp's gains in double. nan is set when a value can be NaN. */
static inline TABBY_ALWAYS_INLINE void mix_filter_1x(struct bass_voice *v, int32_t *restrict acc, int n,
	const int bits8, const int stereo, const int edge, const int mono, const int nan)
{
	const int8_t *const p8 = bits8 ? (const int8_t *)v->smp->data + (size_t)v->pos * (stereo + 1) : NULL;
	const int16_t *const p16 = bits8 ? NULL : (const int16_t *)v->smp->data + (size_t)v->pos * (stereo + 1);
	const uint32_t step = (uint32_t)v->step;
	const int ramp = v->ramp_left > 0;
	const double a0 = v->fa0, b1 = v->fb1, b2 = v->fb2;
	double h1[2], h2[2], y[2], gl, gr, dl = 0, dr = 0;
	uint32_t at = v->frac;
	int c, k;

	if (ramp) {
		gl = (double)v->cur[0] / 32768.0;
		gr = v->surround ? -gl : (double)v->cur[1] / 32768.0;
		dl = (double)(float)((double)v->inc[0] / 32768.0);
		dr = v->surround ? -dl : (double)(float)((double)v->inc[1] / 32768.0);
	} else {
		if (!v->cur[0] && !v->cur[1])
			return;
		gl = (double)(v->cur[0] >> 15);
		gr = v->surround ? (double)surround_right(v->cur[0], 1) : (double)(v->cur[1] >> 15);
	}
	for (c = 0; c <= stereo; c++) {
		h1[c] = v->fy1[c];
		h2[c] = v->fy2[c];
	}
	for (k = 0; k < n; k++) {
		const ptrdiff_t i = (int32_t)at >> 15;
		const int32_t f = (int32_t)(at & 32767);

		for (c = 0; c <= stereo; c++) {
			const int32_t x0 = PT(c, i), x = x0 + (((PT(c, i + 1) - x0) * f) >> 15);
			y[c] = ((double)x * a0 + h2[c] * b2) + h1[c] * b1;
			h2[c] = h1[c];
			h1[c] = (float)y[c];
		}
		acc_add(acc, k, mono, low_i32(y[0] * gl, nan), mono ? 0 : low_i32(y[stereo] * gr, nan));
		if (ramp) {
			gl += dl;
			gr += dr;
		}
		at += step;
	}
	for (c = 0; c <= stereo; c++) {
		v->fy1[c] = (float)h1[c];
		v->fy2[c] = (float)h2[c];
	}
}

/* A filtered voice under 2.x: every frame interpolated as a tail frame, the
 * IIR summed in double and kept in single, the gain a float. The high-pass
 * keeps y - x as its history, in double for the whole call; only y2 gets it
 * rounded to single, and the voice stores it as single when the call ends.
 * nan is set when a value can be NaN, and turned for a stereo sample in
 * surround, whose right channel plays upside down at the left side's level. */
static inline TABBY_ALWAYS_INLINE void filter_run(struct bass_voice *v, int32_t *restrict acc, int n,
	const int bits8, const int stereo, const int edge, const int mono, const int highpass, const int ramp, const int nan,
	const int turned)
{
	const int8_t *const p8 = bits8 ? (const int8_t *)v->smp->data + (size_t)v->pos * (stereo + 1) : NULL;
	const int16_t *const p16 = bits8 ? NULL : (const int16_t *)v->smp->data + (size_t)v->pos * (stereo + 1);
	const uint32_t step = (uint32_t)v->step;
	const double a0 = v->fa0, b1 = v->fb1, b2 = v->fb2;
	const int surround = v->surround;
	double h1[2], h2[2], y[2], gl, gr;
	float dl = 0, dr = 0;
	uint32_t at = v->frac;
	int c, k;

	if (ramp) {
		gl = (float)((float)v->cur[0] * (1.0f / 32768.0f));
		gr = (float)((float)v->cur[1] * (1.0f / 32768.0f));
		dl = (float)((float)v->inc[0] * (1.0f / 32768.0f));
		dr = (float)((float)v->inc[1] * (1.0f / 32768.0f));
	} else {
		if (!(v->cur[0] >> 15) && !(v->cur[1] >> 15))
			return;
		gl = (float)(v->cur[0] >> 15);
		gr = (float)(v->cur[1] >> 15);
	}
	if (turned) {
		gr = gl;
		dr = dl;
	}
	for (c = 0; c <= stereo; c++) {
		h1[c] = v->fy1[c];
		h2[c] = v->fy2[c];
	}
	for (k = 0; k < n; k++) {
		const ptrdiff_t i = (int32_t)at >> 15;
		const int32_t f = (int32_t)(at & 32767);
		int32_t l, r;

		for (c = 0; c <= stereo; c++) {
			const int32_t x0 = PT(c, i), x = x0 + (((PT(c, i + 1) - x0) * f) >> 15);
			/* mono output without a ramp adds y2's term before y1's (the
			 * decomp's SPEC-mixer 6.5) */
			const double t = mono && !ramp ? ((double)x * a0 + h2[c] * b2) + h1[c] * b1
				: ((double)x * a0 + h1[c] * b1) + h2[c] * b2;
			y[c] = (float)t;
			h2[c] = highpass ? (float)h1[c] : h1[c];
			h1[c] = highpass ? y[c] - x : y[c];
		}
		l = low_bits(y[0] * gl, nan);
		r = mono ? 0 : surround && !turned ? (int32_t)-(uint32_t)l : low_bits(y[stereo] * gr, nan);
		if (turned)
			r = (int32_t)-(uint32_t)r;
		acc_add(acc, k, mono, l, r);
		if (ramp) {
			gl = (float)((float)gl + dl);
			gr = (float)((float)gr + dr);
		}
		at += step;
	}
	for (c = 0; c <= stereo; c++) {
		v->fy1[c] = (float)h1[c];
		v->fy2[c] = (float)h2[c];
	}
}

static inline TABBY_ALWAYS_INLINE void mix_run_t(struct bass_engine *en, struct bass_voice *v, int32_t *acc, int n,
	const int bits8, const int stereo, const int edge, const int mono)
{
	if (!v->filter)
		mix_plain(en, v, acc, n, bits8, stereo, edge, mono);
	else if ((en->b & BASS_B_FILTER_1X) && stereo && !v->fy_nan)
		/* compilers make a slower loop of the check with two sides */
		mix_filter_1x(v, acc, n, bits8, stereo, edge, mono, 0);
	else if (en->b & BASS_B_FILTER_1X)
		mix_filter_1x(v, acc, n, bits8, stereo, edge, mono, 1);
	else if (edge || v->highpass || v->fy_nan || (stereo && v->surround))
		filter_run(v, acc, n, bits8, stereo, edge, mono, v->highpass, v->ramp_left > 0, v->fy_nan,
			stereo && v->surround);
	else if (v->ramp_left > 0)
		filter_run(v, acc, n, bits8, stereo, edge, mono, 0, 1, 0, 0);
	else
		filter_run(v, acc, n, bits8, stereo, edge, mono, 0, 0, 0, 0);
}

#undef PT

static void mix_run(struct bass_engine *en, struct bass_voice *v, int32_t *acc, int n)
{
	const struct bass_smp *s = v->smp;
	/* the highest point the run reads is the one after the furthest frame */
	const int64_t base = (int64_t)v->pos * 32768 + v->frac;
	const int64_t last = base + (int64_t)(n - 1) * v->step;
	const int64_t top = floor_div(base > last ? base : last, 32768) + 1;
	const int edge = top >= (int64_t)s->edge_from;

#define MIX_RUN(b8, st) do { \
		if (en->chans == 1) \
			edge ? mix_run_t(en, v, acc, n, b8, st, 1, 1) : mix_run_t(en, v, acc, n, b8, st, 0, 1); \
		else \
			edge ? mix_run_t(en, v, acc, n, b8, st, 1, 0) : mix_run_t(en, v, acc, n, b8, st, 0, 0); \
	} while (0)
	if (s->bits8) {
		if (s->stereo)
			MIX_RUN(1, 1);
		else
			MIX_RUN(1, 0);
	} else {
		if (s->stereo)
			MIX_RUN(0, 1);
		else
			MIX_RUN(0, 0);
	}
#undef MIX_RUN
}

/* Brings a voice's position back into its loop; 0 when it's past where it ends */
static inline TABBY_ALWAYS_INLINE int voice_bound(const struct bass_engine *en, struct bass_voice *v)
{
	const struct bass_smp *s = v->smp;

	if (v->step >= 0) {
		if (v->lmode == 1) {
			if (v->pos >= v->lend) {
				v->pos -= v->lend - v->lstart;
				/* a step can be many times a short loop */
				if (v->pos >= v->lend)
					v->pos = v->lstart + (v->pos - v->lstart) % (v->lend - v->lstart);
			}
		} else if (v->lmode == 2) {
			if (v->pos >= v->lend) {
				v->pos = 2 * v->lend - v->pos - 1;
				v->step = -v->step;
				v->frac = 32767 - v->frac;
			}
		} else if (v->pos >= s->length) {
			return 0;
		}
	} else if (v->lmode == 2) {
		if ((int32_t)v->pos < (int32_t)v->lstart) {
			v->pos = 2 * v->lstart - v->pos - (is_xm(en) ? 1 : 0);
			v->step = -v->step;
			v->frac = 32767 - v->frac;
		}
	} else if (v->lmode == 1) {
		/* playing backward (S9F) through a forward loop: it turns around at
		 * the start and goes on forward */
		if ((int32_t)v->pos < (int32_t)v->lstart) {
			v->pos = 2 * v->lstart - v->pos;
			v->step = -v->step;
			v->frac = 32767 - v->frac;
			if (v->pos >= v->lend)
				v->pos = v->lstart + (v->pos - v->lstart) % (v->lend - v->lstart);
		}
	} else if ((int32_t)v->pos < 0) {
		return 0;
	}
	if (v->pos > s->length) {
		return 0;
	}
	return 1;
}

int bass_voice_bound(const struct bass_engine *en, struct bass_voice *v)
{
	return voice_bound(en, v);
}

void bass_mix_voice(struct bass_engine *en, struct bass_voice *v, int32_t *acc, int n)
{
	while (n > 0 && v->on) {
		const struct bass_smp *s = v->smp;
		int cnt = n;
		int64_t total;

		if (!s->data || !voice_bound(en, v)) {
			v->on = 0;
			break;
		}

		if (v->ramp_left > 0 && v->ramp_left < cnt)
			cnt = v->ramp_left;
		if (v->step > 0) {
			const uint32_t end = v->lmode ? v->lend : s->length;
			const int64_t d = MIN((int64_t)end - v->pos, 65535);
			const int64_t fe = (d * 32768 - v->frac - 1) / v->step + 1;
			if (fe < cnt)
				cnt = (int)fe;
		} else if (v->step < 0) {
			const int64_t d = MIN((int64_t)v->pos - (v->lmode ? v->lstart : 0), 65535);
			const int64_t fe = (d * 32768 + v->frac - 1) / -(int64_t)v->step + 1;
			if (fe < cnt)
				cnt = (int)fe;
		}
		if (cnt < 1)
			cnt = 1;

		mix_run(en, v, acc, cnt);

		total = (int64_t)v->frac + (int64_t)cnt * v->step;
		{
			const int64_t ip = floor_div(total, 32768);
			v->pos = (uint32_t)((int64_t)v->pos + ip);
			v->frac = (uint32_t)(total - ip * 32768);
		}
		if (v->ramp_left > 0) {
			v->cur[0] = wrap_add(v->cur[0], cnt * v->inc[0]);
			v->cur[1] = wrap_add(v->cur[1], cnt * v->inc[1]);
			v->ramp_left -= cnt;
			if (!v->ramp_left)
				v->inc[0] = v->inc[1] = 0;
		}
		acc += en->chans * cnt;
		n -= cnt;
	}
}

/* The most frames mixed at a time: (rate >> 6) * 2 + 2 stereo frames, or
 * without the + 2 under PIECE_1378. BASS counts the limit in 4-byte units, a
 * stereo 16-bit frame, so in mono it covers twice as many frames
 * (SPEC-player-bass 6.6); that's the whole accumulator. */
void bass_set_piece(struct bass_engine *en)
{
	const int units = (int)(en->rate >> 6) * 2 + ((en->b & BASS_B_PIECE_1378) ? 0 : 2);
	en->piece = units * (3 - en->chans);
}

void bass_lowpass(struct bass_engine *en, int n)
{
	static const struct { unsigned rate; float a, d; } law[] = {
		{ 48000, 0.864301f, 5.0f }, { 44100, 0.853226f, 3.7f }, { 22050, 0.727955f, 1.973f }, { 0, 0.529977f, 1.121f },
	};
	int i = 0, c, k;

	while (en->rate < law[i].rate)
		i++;
	for (c = 0; c < en->chans; c++) {
		const double a = law[i].a, d = law[i].d;
		int32_t *acc = en->acc + c;
		double y = en->lowpass_y[c];

		/* too small to count beside any value that isn't 0, and slow to go on with */
		if (fabs(y) < 1e-30)
			y = 0;
		for (k = 0; k < n; k++, acc += en->chans) {
			y = a * y + *acc / d;
			*acc = clamp_i32(y);
		}
		en->lowpass_y[c] = y;
	}
	en->acc_used = MAX(en->acc_used, n);
}

/* drops the first n frames of the accumulator */
void bass_acc_shift(struct bass_engine *en, int n)
{
	const int left = MAX(en->acc_used - n, 0), ch = en->chans;

	if (left)
		memmove(en->acc, en->acc + n * ch, (size_t)(left * ch) * sizeof(int32_t));
	if (en->acc_used)
		memset(en->acc + left * ch, 0, (size_t)((en->acc_used - left) * ch) * sizeof(int32_t));
	en->acc_used = left;
}

/* Converts n frames of the accumulator into out, as one of the
 * TABBY_PLAYER_* formats. The 32-bit forms come from the accumulator the way
 * the 16-bit form does (SPEC-player-bass 6.1): the mix-add form adds the
 * value the 16-bit form saturates, the PCM form is the accumulator at full
 * scale, wrapping. */
void bass_convert(struct bass_engine *en, void *out, size_t at, int n, int format)
{
	const int32_t *acc = en->acc;
	/* past the frames something was mixed into, every value is 0 */
	const int ch = en->chans, all = ch * n, vals = ch * MIN(n, en->acc_used);
	int k;

	if (format == TABBY_PLAYER_S32_ADD) {
		int32_t *o = (int32_t *)out + at * ch;
		const int sh = 16 - en->shift;
		for (k = 0; k < vals; k++) {
			const int32_t v = (sh >= 0) ? (acc[k] >> sh) : (int32_t)((uint32_t)acc[k] << -sh);
			o[k] = (int32_t)((uint32_t)o[k] + (uint32_t)v);
		}
	} else if (format == TABBY_PLAYER_S32) {
		int32_t *o = (int32_t *)out + at * ch;
		for (k = 0; k < vals; k++)
			o[k] = (en->shift >= 0) ? (int32_t)((uint32_t)acc[k] << en->shift) : (acc[k] >> -en->shift);
		memset(o + vals, 0, (size_t)(all - vals) * sizeof(*o));
	} else if (format == TABBY_PLAYER_FLOAT) {
		float *o = (float *)out + at * ch;
		int32_t div = (int32_t)(1u << (31 - en->shift));
		float scale, zero;
		if (en->shift == 0 && !(en->b & BASS_B_FLOAT_SIGN))
			scale = 1.0f / 2147483648.0f;
		else
			scale = 1.0f / (float)div;
		for (k = 0; k < vals; k++)
			o[k] = (float)acc[k] * scale;
		/* a negative scale gives -0 */
		zero = 0.0f * scale;
		for (k = vals; k < all; k++)
			o[k] = zero;
	} else {
		int16_t *o = (int16_t *)out + at * ch;
		const int sh = 16 - en->shift;
		for (k = 0; k < vals; k++) {
			const int32_t v = (sh >= 0) ? (acc[k] >> sh) : (int32_t)((uint32_t)acc[k] << -sh);
			o[k] = (int16_t)clamp16(v);
		}
		memset(o + vals, 0, (size_t)(all - vals) * sizeof(*o));
	}
	bass_acc_shift(en, n);
}
