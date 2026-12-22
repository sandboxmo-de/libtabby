/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules voice update (SPEC-player-it-voice): pitch, volume, pan,
 * envelopes, the per-tick mixer setup and the resonant filter setup. */

#include <math.h>
#include <string.h>

#include "tabby-internal.h"
#include "player/it/it.h"
#include "player/it/it_tables.h"

/* The filter setup's float arithmetic is pinned operation by operation; the
 * one fused multiply-add it has is written out with fmaf. */
#pragma STDC FP_CONTRACT OFF

#define INT32_TOP 2147483647

static int compat(const struct it_engine *en, int flag)
{
	return (en->compat >> flag) & 1;
}

static int hertz(const struct it_engine *en)
{
	return compat(en, TABBY_COMPAT_PERIODS_ARE_HERTZ);
}

static int linear(const struct it_engine *en)
{
	return (en->song_flags & TABBY_SONG_LINEAR) != 0;
}

static int64_t cap31(int64_t x)
{
	return x > INT32_TOP ? INT32_TOP : x;
}

/* ------------------------------------------------------------------------ */
/* Notes and frequencies (voice 3.1; periods, control 3.1.1) */

int32_t it_note_freq(int note, uint32_t c5)
{
	int k;
	int32_t factor;

	if (note <= 0 || note > 240)
		return 0;
	k = note - 1;
	factor = (int32_t)(it_coarse_up[16 * (k % 12)] << (k / 12));
	return (int32_t)(((int64_t)(int32_t)c5 * factor) / ((int64_t)1 << 21));
}

int it_freq_note(int32_t freq, uint32_t c5)
{
	int n;

	if (freq == 0)
		return 0;
	for (n = 1; n <= 121; n++)
		if (it_note_freq(n, c5) >= freq)
			return n;
	return 120;
}

static const uint32_t period_table[12] = {
	1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076, 1016, 960, 907
};

static int32_t note_period(const struct it_engine *en, int note, uint32_t c5)
{
	int k;

	if (note <= 0 || note > 240)
		return 0;
	k = note - 1;
	if (linear(en))
		return (int32_t)((32u * period_table[k % 12]) >> (k / 12));
	{
		uint64_t c = c5 ? c5 : 8363;
		const uint64_t top = 0xFFFFFFFFull >> (k / 12);

		if (c > top)
			c = top;
		return (int32_t)((8363ull * 32u * period_table[k % 12]) / (c << (k / 12)));
	}
}

/* The pitch of a note in the player's units: Hz, or a period */
static int32_t note_pitch(const struct it_engine *en, int note, uint32_t c5)
{
	return hertz(en) ? it_note_freq(note, c5) : note_period(en, note, c5);
}

static int pitch_note(const struct it_engine *en, int32_t f, uint32_t c5)
{
	int n;

	if (hertz(en))
		return it_freq_note(f, c5);
	if (f == 0)
		return 0;
	for (n = 1; n <= 120; n++) {
		const int32_t p = note_period(en, n, c5);

		if (p && p <= f)
			return n;
	}
	return 121;
}

int32_t it_pitch_of_note(const struct it_engine *en, int note, uint32_t c5)
{
	return note_pitch(en, note, c5);
}

int it_note_of_pitch(const struct it_engine *en, int32_t f, uint32_t c5)
{
	return pitch_note(en, f, c5);
}

/* ------------------------------------------------------------------------ */
/* The slide law (voice 3.2; periods, control 3.1.1) */

static int64_t linear_steps(int64_t f, int k, int periods)
{
	const int up = periods ? k < 0 : k > 0;
	const int a = k < 0 ? -k : k;

	if (a < 16)
		return cap31((f * (int64_t)(up ? it_fine_up[a] : it_fine_down[a]) + 32768) / 65536);
	{
		int m = a / 4;

		while (m > 0) {
			const int s = m < 255 ? m : 255;

			f = cap31((f * (int64_t)(up ? it_coarse_up[s] : it_coarse_down[s]) + 32768) / 65536);
			m -= s;
		}
	}
	return f;
}

static int32_t low32(int64_t x)
{
	const uint32_t u = (uint32_t)x;

	return u > INT32_TOP ? -(int32_t)(UINT32_MAX - u) - 1 : (int32_t)u;
}

/* The law with tracker_compat (control 3.3.2 rule 1): one linear step, and results that
 * can wrap, reach 0 or go below it */
static int32_t tracker_slide(const struct it_engine *en, int32_t f, int k, int tone)
{
	const int64_t K = 14317456;
	int64_t d, r;

	if (linear(en)) {
		int a = k < 0 ? -k : k;
		uint32_t t;
		int32_t to;

		if (a > 1020)
			a = 1020;
		if (a < 16)
			t = k > 0 ? it_fine_up[a] : it_fine_down[a];
		else
			t = k > 0 ? it_coarse_up[a / 4] : it_coarse_down[a / 4];
		to = low32((f * (int64_t)t + 32768) / 65536);
		return to != f ? to : low32((int64_t)f + (k > 0 ? 1 : -1));
	}
	if (k < 0) {
		d = (int64_t)f * -k + K;
		return d ? low32((K * f) / d) : 0;
	}
	d = low32(K - (int64_t)f * k);
	if (d <= 0) {
		if (!tone)
			return 0;
		d = 1;
	}
	r = (K * f) / d;
	return low32(cap31(r));
}

int32_t it_slide(struct it_engine *en, struct it_voice *v, int32_t f, int k, int tone)
{
	int64_t r;

	if (f == 0 || k == 0)
		return f;
	if (en->tracker_compat)
		return tracker_slide(en, f, k, tone);
	if (!hertz(en)) {
		if (linear(en)) {
			r = linear_steps(f, k, 1);
			if (r == f) {
				if (k > 0 && f > 1)
					r = f - 1;
				else if (k < 0 && f < INT32_TOP)
					r = f + 1;
			}
		} else {
			r = (int64_t)f - k;
		}
		return (int32_t)(r < 1 ? 1 : r);
	}
	if (linear(en)) {
		r = linear_steps(f, k, 0);
		if (r == f) {
			if (k > 0 && f < INT32_TOP)
				r = f + 1;
			else if (k < 0 && f > 1)
				r = f - 1;
		}
	} else {
		const int64_t K = 14317456;

		if (k < 0) {
			r = cap31((K * f) / ((int64_t)f * -k + K));
		} else {
			const int64_t d = K - (int64_t)f * k;

			if (d <= 0) {
				if (tone)
					return INT32_TOP;
				v->fade = 0;
				v->flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
				return 0;
			}
			r = cap31((K * f) / d);
		}
	}
	return (int32_t)(r < 1 ? 1 : r);
}

/* ------------------------------------------------------------------------ */
/* Waveforms (voice 2, 8.2) */

int it_wave(struct it_engine *en, int type, int pos)
{
	pos &= 255;
	switch (type) {
	case 1:
		return 64 - (pos + 1) / 2;
	case 2:
		return pos < 128 ? 64 : 0;
	case 3: {
		const double q = (double)it_draw(en) / 2147483647.0;
		return (int)(128.0 * q - 64.0);
	}
	default:
		return it_sine[pos];
	}
}

/* ------------------------------------------------------------------------ */
/* The filter setup (mixer 5.1) */

static float f32(uint32_t bits)
{
	float f;

	memcpy(&f, &bits, sizeof(f));
	return f;
}

void it_filter_setup(struct it_engine *en, struct it_voice *v, int mod, int reset)
{
	int c = (v->cutoff * (mod + 256)) / 256;
	const int res = v->reso > 127 ? 127 : v->reso < 0 ? 0 : v->reso;
	float F, r, d, e, den, num, half;

	if (c > 255)
		c = 255;
	if (c < 0)
		c = 0;
	if (res == 0 && c >= 254) {
		if (v->flags & IT_F_NEWNOTE)
			v->flags &= ~IT_F_FILTER;
		return;
	}
	v->flags |= IT_F_FILTER;
	F = f32(it_freq_bits[c]);
	half = (float)en->rate / 2.0f;
	if (half < F)
		F = half;
	r = (float)((double)en->rate / ((double)F * 6.283185307179586));
	d = fmaf(f32(it_reso_bits[res]), r, f32(it_reso_bits[res])) - 1.0f;
	e = r * r;
	den = (d + 1.0f) + e;
	num = (e + d) + e;
	v->fa = (int32_t)((float)(1.0f / den) * 16777216.0f);
	v->fb = (int32_t)((float)(num / den) * 16777216.0f);
	v->fc = (int32_t)(-(float)(e / den) * 16777216.0f);
	if (reset)
		memset(v->hist, 0, sizeof(v->hist));
}

/* ------------------------------------------------------------------------ */
/* Ramps (voice 6.1) */

void it_ramp_lengths(struct it_engine *en)
{
	if (en->ramping) {
		const uint32_t up = (uint32_t)(((uint64_t)en->rate * 363u) / 1000000u);
		const uint32_t down = (uint32_t)(((uint64_t)en->rate * 952u) / 1000000u);

		en->ramp_up = up < 8 ? 8 : (int)up;
		en->ramp_down = down < 8 ? 8 : (int)down;
	} else {
		en->ramp_up = en->ramp_down = 2;
	}
}

/* ------------------------------------------------------------------------ */
/* Envelopes (voice 7) */

/* A loop or sustain can name a slot past the last node, and its tick is what the record has
 * there */
static int32_t node_tick(const struct tabby_song_envelope *E, int i)
{
	return i >= 0 && i < TABBY_ENV_NODES ? E->ticks[i] : 0;
}

static inline TABBY_ALWAYS_INLINE void step_envelope(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I, int k)
{
	const struct tabby_song_envelope *E = &I->env[k];
	const uint32_t fl = I->flags >> (4 * k);
	int32_t start, end;
	int fade = 0;

	(void)en;
	if ((fl & TABBY_INS_ENV_SUSTAIN) && !(v->old_flags & IT_F_KEYOFF)) {
		start = node_tick(E, E->sustain_start);
		end = node_tick(E, E->sustain_end) + 1;
	} else if (fl & TABBY_INS_ENV_LOOP) {
		start = node_tick(E, E->loop_start);
		end = node_tick(E, E->loop_end) + 1;
	} else {
		start = end = node_tick(E, E->nodes - 1);
		fade = k == TABBY_ENV_VOLUME;
	}
	if (v->env[k] >= end) {
		/* a node that doesn't exist, the last one of an empty envelope
		 * included, counts as value 0 */
		if (fade && (!E->nodes || E->values[E->nodes - 1] == 0))
			v->fade = 0;
		v->env[k] = start;
		if (fade)
			v->flags |= IT_F_NOTEFADE;
	}
	v->env[k]++;
}

/* The selection of voice 7.2 to 7.4: scale maps a node value, first is the
 * value before the first node, clamp_q says whether q stops at x2 */
static int32_t envelope_value(const struct tabby_song_envelope *E, int32_t pos, int kind)
{
	int32_t q = pos - 1, x1, x2, e, target;
	int pt = E->nodes - 1, i;

	for (i = 0; i <= E->nodes - 2; i++) {
		if (q <= E->ticks[i]) {
			pt = i;
			break;
		}
	}
#define SCALE(val) (kind == 0 ? 4 * (int32_t)(val) : kind == 1 ? (int32_t)(val) : ((int32_t)(val) - 32) * 8)
	x2 = E->ticks[pt];
	target = SCALE(E->values[pt]);
	if (q >= x2) {
		e = target;
		x1 = x2;
	} else if (pt > 0) {
		e = SCALE(E->values[pt - 1]);
		x1 = E->ticks[pt - 1];
	} else {
		e = kind == 1 ? 128 : 0;
		x1 = 0;
	}
#undef SCALE
	if (kind != 1 && q > x2)
		q = x2;
	if (x2 > x1 && q > x1)
		e += ((q - x1) * (target - e)) / (x2 - x1);
	return e;
}

/* ------------------------------------------------------------------------ */
/* The volume chain (voice 4) */

static int clampi(int x, int lo, int hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

static inline TABBY_ALWAYS_INLINE void volume_chain(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I)
{
	int32_t vol = v->vol;

	if (v->flags & IT_F_TREMOLO)
		vol += v->trem_delta;
	vol = clampi(vol, 0, 256);
	if (v->rowcmd == IT_CMD_TREMOR) {
		if (v->tremor & 128) {
			if (v->tremor == 128)
				v->tremor = (v->m_i >> 4) | 192;
			else if (v->tremor == 192)
				v->tremor = (v->m_i & 15) | 128;
			else
				v->tremor = (v->tremor - 1) & 0xFF;
		}
		if ((v->tremor & 128) && !(v->tremor & 64))
			vol = 0;
		v->flags |= IT_F_FASTRAMP;
	}
	vol = clampi(vol, 0, 256) * 64;
	if (I) {
		if (v->flags & IT_F_VOLENV)
			step_envelope(en, v, I, TABBY_ENV_VOLUME);
		if (v->flags & IT_F_PANENV)
			step_envelope(en, v, I, TABBY_ENV_PAN);
		if (v->flags & IT_F_PITCHENV)
			step_envelope(en, v, I, TABBY_ENV_PITCH);
		if (((v->flags & IT_F_VOLENV) || (I->flags & TABBY_INS_ENV_ON)) && I->env[0].nodes && v->env[0]) {
			const int32_t e = clampi(envelope_value(&I->env[0], v->env[0], 0), 0, 256);
			vol = (vol * e) >> 8;
		}
		if (((v->flags & IT_F_PANENV) || (I->flags & (TABBY_INS_ENV_ON << 4))) && I->env[1].nodes && v->env[1]) {
			const int32_t e = clampi(envelope_value(&I->env[1], v->env[1], 1), 0, 64);
			const int32_t P = v->fpan;

			if (P >= 128)
				v->fpan = P + ((e - 32) * (256 - P)) / 32;
			else
				v->fpan = P + ((e - 32) * P) / 32;
		}
		if (v->flags & IT_F_NOTEFADE) {
			if (I->fadeout) {
				int32_t f = (int32_t)((uint32_t)v->fade - 2u * I->fadeout);

				v->fade = f <= 0 ? 0 : f;
				vol = (int32_t)(((int64_t)vol * v->fade) >> 16);
			} else if (v->fade == 0) {
				vol = 0;
			}
		}
		if (!compat(en, TABBY_COMPAT_IT_PITCH_PAN_SEPARATION) && I->pps && v->note) {
			const int32_t p = v->fpan + ((v->note - (int)I->ppc - 1) * I->pps) / 2;

			if (!en->tracker_compat)
				v->fpan = clampi(p, 0, 256);
			else if (v->fpan)
				v->fpan = p;
		}
	} else if (v->flags & IT_F_NOTEFADE) {
		v->fade = 0;
		vol = 0;
	}
	if (vol) {
		const int64_t a = (int64_t)vol * en->gvol;
		const int64_t b = (int64_t)v->cvol * clampi(v->ivol + v->vswing, 0, 64);
		v->fvol = (int32_t)((a * b) / ((int64_t)1 << 19));
	}
	v->calc = vol;
}

/* ------------------------------------------------------------------------ */
/* The pitch chain (voice 3.3) */

static int64_t ratio_step(int64_t f, uint32_t t)
{
	return (f * (int64_t)t) / 65536;
}

/* A step's result, before the next one takes it: a frequency keeps its low 32 bits, which
 * can make it negative, and a period stops at 2^31 - 1 (control 3.1.1 item 9) */
static int64_t in_range(int64_t f, int hz)
{
	return hz ? low32(f) : cap31(f);
}

static inline TABBY_ALWAYS_INLINE void pitch_chain(struct it_engine *en, int c, struct it_voice *v, const struct tabby_song_instrument *I)
{
	const int hz = hertz(en);
	int64_t f = v->freq;
	int32_t e = 0;
	int n, i;

	if ((v->flags & IT_F_GLISSANDO) && (v->flags & IT_F_PORTA))
		f = note_pitch(en, pitch_note(en, (int32_t)f, v->c5), v->c5);
	if (v->rowcmd == IT_CMD_ARPEGGIO) {
		const uint32_t s = en->t.speed + en->t.extra;
		const uint32_t t = s ? (s - en->t.remain) % s : 0;
		const int a = t % 3 == 0 ? 0 : t % 3 == 1 ? v->m_j >> 4 : v->m_j & 15;

		if (a) {
			if (hz) {
				f = (f * (int64_t)it_coarse_up[16 * a]) / 65536;
			} else {
				const int64_t R = it_coarse_up[16 * a];
				f = (f * 65536 + R / 2) / R;
			}
			f = in_range(f, hz);
		}
	}
	if (c >= 0 && en->t.first && v->r_ft == TABBY_ITR_FX_Z)
		it_zxx_again(en, v, c);
	if (I) {
		const struct tabby_song_envelope *E = &I->env[TABBY_ENV_PITCH];

		if (((v->flags & IT_F_PITCHENV) || (I->flags & ((TABBY_INS_ENV_ON << 8) | TABBY_INS_FILTER)))
		    && E->nodes && v->env[2])
			e = clampi(envelope_value(E, v->env[2], 2), -256, 256);
		if (!(I->flags & TABBY_INS_FILTER)) {
			const int a = e < 0 ? (-e < 255 ? -e : 255) : (e < 255 ? e : 255);
			const int down = hz ? e < 0 : e >= 0;

			f = in_range(ratio_step(f, down ? it_coarse_down[a] : it_coarse_up[a]), hz);
		}
	}
	if (v->flags & IT_F_VIBRATO) {
		const int twice = v->r_vt == TABBY_ITR_VOL_VIBRATO_DEPTH
			&& (v->r_ft == TABBY_ITR_FX_A + 7 || v->r_ft == TABBY_ITR_FX_A + 10 || v->r_ft == TABBY_ITR_FX_A + 20);
		const int old = (en->song_flags & TABBY_SONG_OLD_EFFECTS) != 0;

		for (n = twice ? 2 : 1, i = 0; i < n; i++) {
			const int p = v->vib_pos & 255;
			int w = it_wave(en, v->vib_type, p);

			if (old)
				w = -w;
			f = it_slide(en, v, (int32_t)f, (w * v->vib_depth) >> (old ? 5 : 6), 0);
			if (!(en->t.first && old))
				v->vib_pos = (p + 4 * v->vib_speed) & 255;
		}
	}
	if (v->smp) {
		const struct tabby_song_sample *S = it_voice_sample(en, v);

		if (S && S->vib_depth) {
			const int p = v->avib_pos & 255;
			int a, w, d, L, dn;
			uint32_t ratio;

			if (S->vib_speed) {
				a = v->avib_depth + (S->vib_rate & 255);
				if (a > 256 * S->vib_depth)
					a = 256 * S->vib_depth;
				v->avib_depth = a;
				a >>= 8;
				v->avib_pos += S->vib_speed;
			} else {
				a = 1;
			}
			w = it_wave(en, S->vib_type, p);
			d = (w * a) >> 6;
			L = d < 0 ? -d : d;
			dn = hz ? d >= 0 : d < 0;
			if (L < 16)
				ratio = dn ? it_fine_down[L] : it_fine_up[L];
			else
				ratio = dn ? it_coarse_down[L / 4 < 255 ? L / 4 : 255] : it_coarse_up[L / 4 < 255 ? L / 4 : 255];
			f = in_range(f - (ratio_step(f, ratio) - f), hz);
		}
	}
	if (v->flags & IT_F_NEWNOTE)
		it_filter_setup(en, v, 256, 1);
	if (I && (I->flags & TABBY_INS_FILTER))
		it_filter_setup(en, v, e, !(v->flags & IT_F_FILTER));
	if (hz) {
		v->inc = (int64_t)(((int64_t)f * ((int64_t)1 << 32)) / (int64_t)en->rate);
	} else {
		const uint64_t P = (uint64_t)(f > 0xFFFFFF ? 0xFFFFFF : f);
		uint64_t F = 0;

		if (P) {
			const uint64_t c = linear(en) ? (v->c5 ? v->c5 : 8363) : 8363;
			F = (c * 1712u * 16u) / P;
			if (F > INT32_TOP)
				F = INT32_TOP;
		}
		v->inc = (int64_t)((F << 28) / en->rate);
	}
	if (v->inc == 0)
		v->inc = 1;
}

/* ------------------------------------------------------------------------ */
/* Left and right (voice 5.3) and the mixer setup (6.2) */

static inline TABBY_ALWAYS_INLINE void mixer_setup(struct it_engine *en, int c, struct it_voice *v)
{
	const int32_t V = v->fvol, m4 = 4 * (int32_t)en->settings->mixing_volume;
	int32_t l, r;
	int i;

	if (en->channels == 1 || (en->song_flags & TABBY_SONG_MONO)) {
		l = r = (V * m4) >> 8;
	} else if ((v->flags & IT_F_SURROUND) && en->surround) {
		l = (V * m4) >> 8;
		r = -l;
	} else {
		const int32_t W = (V * m4) >> 7;
		int32_t q = ((v->fpan - 128) * (int32_t)en->settings->pan_separation) / 128 + 128;

		q = clampi(q, 0, 256);
		r = (W * q) >> 8;
		l = (W * (256 - q)) >> 8;
	}
	if (l > 0xFFFF)
		l = 0xFFFF;
	if (r > 0xFFFF)
		r = 0xFFFF;
	v->tgt[0] = l >> 5;
	v->tgt[1] = r >> 5;

	{
		const int64_t a = v->inc;

		switch (en->interp) {
		case TABBY_INTERP_NEAREST:
			v->flags |= IT_F_NOINTERP;
			break;
		case TABBY_INTERP_LINEAR:
			if (a >= 0xFF000000ll)
				v->flags |= IT_F_NOINTERP;
			else
				v->flags &= ~IT_F_NOINTERP;
			break;
		case TABBY_INTERP_CUBIC:
		case TABBY_INTERP_POLYPHASE:
			if (a == ((int64_t)1 << 32))
				v->flags |= IT_F_NOINTERP;
			else
				v->flags &= ~IT_F_NOINTERP;
			break;
		default:
			v->flags &= ~IT_F_NOINTERP;
			break;
		}
	}
	v->step[0] = v->step[1] = 0;
	if (v->flags & IT_F_BACKWARDS)
		v->inc = -v->inc;
	if (v->flags & IT_F_MUTED) {
		v->cur[0] = v->cur[1] = 0;
	} else if (en->ramping && (v->flags & IT_F_RAMP) && (v->cur[0] != v->tgt[0] || v->cur[1] != v->tgt[1])) {
		int32_t L = (v->tgt[0] > v->cur[0] || v->tgt[1] > v->cur[0]) ? en->ramp_up : en->ramp_down;

		if ((v->cur[0] || v->cur[1]) && (v->tgt[0] || v->tgt[1]) && !(v->flags & IT_F_FASTRAMP)) {
			int64_t t = en->t.tick_len;

			if (t < L)
				t = L;
			if (t > 2048)
				t = 2048;
			L = (int32_t)t;
		}
		for (i = 0; i < 2; i++) {
			v->step[i] = ((v->tgt[i] - v->cur[i]) * 4096) / L;
			v->cur[i] = v->tgt[i] - ((v->step[i] * L) >> 12);
		}
		if (v->step[0] || v->step[1]) {
			v->rampn = L;
		} else {
			v->flags &= ~IT_F_RAMP;
			v->cur[0] = v->tgt[0];
			v->cur[1] = v->tgt[1];
		}
	} else {
		v->flags &= ~IT_F_RAMP;
		v->cur[0] = v->tgt[0];
		v->cur[1] = v->tgt[1];
	}
	v->acc[0] = v->cur[0] * 4096;
	v->acc[1] = v->cur[1] * 4096;
	if (c < 0 && (v->vol == 0 || v->cvol == 0 || v->ivol == 0))
		v->plen = 0;
}

/* ------------------------------------------------------------------------ */
/* The voice pass (voice 1) */

/* This and its parts are inlined into the song's pass, which runs them for
 * every channel on every tick. A note from outside gets a copy of its own,
 * it_voice_update(). */
static inline TABBY_ALWAYS_INLINE int voice_update(struct it_engine *en, struct it_voice *v, int c)
{
	const struct tabby_song_instrument *I = NULL;
	int mixing = 0;

	if ((en->song_flags & TABBY_SONG_INSTRUMENTS) && v->ins)
		I = it_voice_instrument(en, v);
	v->inc = 0;
	v->fvol = 0;
	v->fpan = v->pan + v->pswing;
	if (v->pbr_delta)
		v->fpan += (v->pbr_delta * v->pbr_depth + 2) >> 3;
	v->rampn = 0;
	if (v->freq && v->plen) {
		volume_chain(en, v, I);
		pitch_chain(en, c, v, I);
	}
	if ((v->flags & IT_F_NOTEFADE) && !v->fade && !v->cur[0] && !v->cur[1]) {
		v->plen = 0;
		v->tail[0] = v->tail[1] = 0;
	}
	v->fpan = clampi(v->fpan, 0, 256);
	v->flags &= ~IT_F_RAMP;
	if (v->fvol || v->cur[0] || v->cur[1])
		v->flags |= IT_F_RAMP;
	if ((v->inc >> 32) + 1 >= (int64_t)(int32_t)(v->loop_end - v->loop_start))
		v->flags &= ~IT_F_LOOP;
	v->tgt[0] = v->tgt[1] = 0;
	if (!v->plen || !v->inc)
		v->has_data = 0;
	if (v->has_data) {
		mixer_setup(en, c, v);
		mixing = 1;
	} else {
		v->cur[0] = v->cur[1] = 0;
		v->plen = 0;
	}
	return mixing ? IT_VOICE_MIXING : v->tail[0] || v->tail[1] ? IT_VOICE_TAIL : IT_VOICE_IDLE;
}

int it_voice_update(struct it_engine *en, struct it_voice *v, int c)
{
	return voice_update(en, v, c);
}

/* The voice limit's order (voice 1.3): one pass, which isn't a full sort. An entry
 * that moves back leaves another at its place, and that one isn't looked at again. */
static void reorder(struct it_player *ip)
{
	uint16_t *const list = ip->mixlist;
	int i, k;

	for (i = 0; i + 1 < ip->nmix; i++) {
		const uint16_t idx = list[i];
		const int32_t rank = it_voice_rank(&ip->v[idx]);

		for (k = i; k + 1 < ip->nmix && it_voice_rank(&ip->v[list[k + 1]]) > rank; k++)
			list[k] = list[k + 1];
		list[k] = idx;
	}
}

void it_voice_pass(struct it_player *ip)
{
	const uint64_t live = ip->live_set;
	int idx;

	ip->nmix = 0;
	for (idx = 0; idx < IT_VOICES; idx++) {
		struct it_voice *v = &ip->v[idx];
		int is;

		if (idx >= IT_CHANNELS && !v->plen && !(v->flags & IT_F_ADLIB))
			continue;
		if (live && idx < IT_CHANNELS && ((live >> idx) & 1))
			is = it_live_update(&ip->en, v, idx, &ip->live[idx]);
		else
			is = voice_update(&ip->en, v, idx < IT_CHANNELS ? idx : -1);
		if (is != IT_VOICE_IDLE)
			ip->mixlist[ip->nmix++] = (uint16_t)idx;
		if (is == IT_VOICE_MIXING && ip->nmix == IT_VOICES)
			break;
		it_voice_updated(v);
	}
	if (ip->nmix > ip->peak)
		ip->peak = ip->nmix;
	if (ip->en.voice_limit && ip->nmix >= ip->en.voice_limit)
		reorder(ip);
}
