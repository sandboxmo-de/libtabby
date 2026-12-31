/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS engine's notes: the gain law, pitch, envelopes, the per-tick voice
 * update and the effects. Volumes and pans follow BASS's integer formulas
 * exactly; the few floating-point steps (the step from a frequency, the
 * logarithms of the gain law, the filter) use double precision where BASS used
 * the x87 at double precision. */

#include "bass-engine.h"
#include "bass_tables.h"

#include <math.h>

#include "samebits/f64.h"

/* No fused multiply-adds, so the filter and step come out the same on every
 * platform. */
#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
# pragma GCC optimize("fp-contract=off")
#endif

/* ------------------------------------------------------------------------ */
/* random numbers: the C runtime's linear congruential generator */

static int bass_rand(struct bass_engine *en)
{
	en->rng = en->rng * 214013u + 2531011u;
	return (en->rng >> 16) & 0x7FFF;
}

/* ------------------------------------------------------------------------ */
/* the math library (SPEC-player-bass 10)
 *
 * ln, sin and the powers of two come from samebits' f64 module, which gives
 * the same bits on every platform. The arguments are formed in double the
 * way BASS forms them. */

static double m_ln(int n) { return sb_f64_log((double)n); }
static double m_sin(int i) { return sb_f64_sin(i * 0.024736950028266088); }

/* 2^(-k / 12) */
static double m_arp(int k) { return sb_f64_exp2(-k / 12.0); }

/* 2^(-(pe - 1024) / 768) */
static double m_penv(int pe) { return sb_f64_exp2(-(double)(pe - 1024) / 768.0); }

/* 2^(r * C1), C1 a float; 2.x resonance */
static double m_res_c1(int r) { return sb_f64_exp2((double)r * (double)-0.031143074855208397f); }

/* 2^(-r * C); 1.x resonance */
static double m_res_c(int r) { return sb_f64_exp2(-(double)r * 0.031143076087580063); }

/* 2^(x * C2) and 2^(x * C3), C2 and C3 floats; 2.x cutoff */
static double m_cut_c2(int x) { return sb_f64_exp2((double)x * (double)-0.0416666679084301f); }
static double m_cut_c3(int x) { return sb_f64_exp2((double)x * (double)-0.05000000074505806f); }

/* 2^(-x / 24) and 2^(-x / 120); 1.x cutoff */
static double m_cut_24(int x) { return sb_f64_exp2(-(double)x / 24.0); }
static double m_cut_120(int x) { return sb_f64_exp2(-(double)x / 120.0); }

/* The two that a note asks for every tick, kept for the next one: a pitch
 * envelope is often on a level stretch, and an arpeggio has 16 offsets */
static double penv_factor(const struct bass_engine *en, struct bass_chan *ch, int pe)
{
	if (pe != ch->penv || ch->penv_factor == 0) {
		ch->penv = pe;
		/* 2.x has an octave up in an IT as it has an arpeggio's */
		ch->penv_factor = pe == 1792 && is_it(en) && !(en->b & BASS_B_EFFECTS_1X) ? 0.4999999 : m_penv(pe);
	}
	return ch->penv_factor;
}

static double arp_factor(struct bass_engine *en, int k)
{
	if (en->arp[k] == 0)
		en->arp[k] = m_arp(k);
	return en->arp[k];
}

/* ------------------------------------------------------------------------ */
/* gain and pan */

/* BASS 1.x: n = max(nch, 6) in the logarithm and the divisor, a constant
 * of -44, and with plugins 10 less but no factor */
static int gain_1x(int amp, int level, int nch, int *n)
{
	*n = MAX(nch, 6);
	return (int)(20.0 * m_ln(*n) + (double)amp + (double)level - 64.0 + 20.0);
}

void bass_gain_law(uint32_t b, uint32_t flags, int amp, int level, int nch, int *x_out, int *shift, int *multiplier)
{
	const int first = (b & BASS_B_GAIN_1X) != 0;
	const int plugins = (flags & BASS_FMT_PLUGINS) != 0;
	int n = MAX(nch, 0) + 3, x, m;

	if (first)
		x = gain_1x(amp, level, nch, &n);
	else
		x = (int)(m_ln(n) * 20.0 + (double)(amp + level - 40));
	if (plugins)
		x += first ? -10 : 20;
	if (x < 0)
		x = 0;
	m = 400 + ((x % 20) + 1) * 400 / 20;
	if (plugins && !first)
		m = m * 3 / 7;
	*x_out = x;
	*shift = x / 20;
	*multiplier = m / n;
}

void bass_build_pantab(uint8_t pantab[256], int sep)
{
	int i;

	for (i = 0; i < 128; i++) {
		int t = (int)(m_sin(i) * 2.0 * (50 - sep)) + i;
		t = CLAMP(t, 0, 127);
		pantab[i] = t;
		pantab[255 - i] = 255 - t;
	}
}

/* ------------------------------------------------------------------------ */
/* pitch */

static float bits_float(uint32_t u)
{
	union { uint32_t u; float f; } c;
	c.u = u;
	return c.f;
}

/* The tuning the channel's note has: an E5x's, else its sample's */
static uint32_t tune_word(const struct bass_engine *en, const struct bass_chan *ch)
{
	/* a MOD's channel has finetune 0 until a sample with data has played */
	return ch->e5_on ? ch->e5_tune : ch->si ? ch->si->tune : is_mod(en) ? 8 * 16 : 8363;
}

/* The period of an XM's note with Amiga slides that BASS looks for in front of its table, h half
 * entries before the start (h is below 0), to shift it down by shift. The values it finds there
 * never change. They're large ones: shifted down they give a very low period, and not shifted one
 * past the limit. Most places give 0. */
static int period_below_table(const struct bass_engine *en, int h, int shift)
{
	static const uint16_t found[64] = {
		374, 365, 357, 346, 336, 329, 323, 318, 314, 305, 297, 290, 284, 277, 271, 254,
		494, 501, 509, 482, 456, 465, 475, 446, 418, 425, 433, 410, 388, 397, 407, 430,
		70, 77, 85, 90, 96, 105, 115, 126, 10, 17, 25, 34, 44, 53, 63, 78,
		222, 213, 205, 226, 248, 241, 235, 254, 146, 137, 129, 154, 180, 173, 167, 158,
	};
	const int x1 = (en->b & BASS_B_EFFECTS_1X) != 0;
	const int k = h + (x1 ? 132 : 128);
	int v = 0;

	if (x1 && !shift && (h == -4 || h == -1))
		return h == -4 ? 2 : bass_amiga_table[0] / 2;
	if (k >= 0 && k < 64)
		v = found[k];
	else if (k == 95)
		v = 15;
	else if (k == 103)
		v = 511;
	return !v ? 0 : shift ? v >> (shift - 22) : 32767;
}

static int note_period(const struct bass_engine *en, int n, const struct bass_chan *ch)
{
	/* an XM channel that has started nothing has tune word 0 */
	const uint32_t t = is_xm(en) && !ch->si ? 0 : tune_word(en, ch);
	const uint32_t fl = en->flags;

	/* an XM goes on below its lowest note */
	if (n < 0 && !is_xm(en))
		n = 0;
	if (fl & BASS_FMT_LINEAR)
		return (145 - n) * 64 - ((int32_t)t >> 1);
	if ((fl & BASS_FMT_NOTXM) && !is_mod(en) && !is_mtm(en)) {
		/* IT and S3M without linear slides: from the C5speed */
		double p;
		int whole;
		if (!t)
			return 0;
		/* the C5speed is a signed number, and so is the period */
		p = (double)bits_float(en->pow_bits[768 - 64 * (n % 12)]) * 229079296.0
			/ (t > 0x7FFFFFFFu ? (double)t - 4294967296.0 : (double)t);
		whole = (int)p;
		return whole < 0 ? ~(~whole >> (n / 12)) : whole >> (n / 12);
	} else {
		/* XM without linear slides, MOD and MTM: FT2's Amiga table. The last
		 * entry has no next one, which only a finer tuning needs. */
		const int j = (int)(t >> 4) + 8 * (n % 12);
		const int f = t & 15;
		int a, b;
		if (j < 0 && is_xm(en))
			return period_below_table(en, 2 * j + (f >> 3), (n / 12) & 31);
		if (j < 0 || j + (f != 0) >= 112)
			return 0;
		a = bass_amiga_table[j];
		b = bass_amiga_table[j + (f != 0)];
		return (a + (b - a) * f / 16) >> ((n / 12) & 31);
	}
}

static int period_freq(const struct bass_engine *en, int period, uint32_t tune)
{
	const uint32_t fl = en->flags;
	int freq;

	if (fl & BASS_FMT_LINEAR) {
		int x, sh;
		if (fl & BASS_FMT_NOTXM) {
			x = 15360 - period;
			if (x < 0)
				return 0;
			/* far past the top the count goes below 0 and wraps */
			sh = 28 - x / 768;
			freq = (int)(en->lin_table[x % 768] >> (sh & 31));
		} else {
			x = 9216 - period;
			/* Past the lowest pitch the count is an unsigned one below 0. The note
			 * stands still there, and further down it's back at the top. */
			if (x < 0)
				return (int)((en->lin_table[(uint32_t)x % 768] >> 8) >> ((12 - (uint32_t)x / 768) & 31));
			sh = 12 - x / 768;
			freq = (sh >= 0) ? (int)((en->lin_table[x % 768] >> 8) >> MIN(sh, 31))
				: (int)((en->lin_table[x % 768] >> 8) << MIN(-sh, 8));
		}
		/* saturating: the odd tune can push a top-octave value past the int
		 * range, and freq_step treats either end as the top step */
		if (tune & 1)
			freq = to_i32((double)freq * (double)bits_float(BASS_ODD_BITS));
		return freq;
	}
	if (period < 1)
		period = 1;
	/* 2.0 plays MOD at the PAL clock, 1.x at the NTSC one like the rest */
	return (int)((is_mod(en) && !(en->b & BASS_B_PITCH_1X) ? 14187578u : 14317456u) / (unsigned)period);
}

static int32_t freq_step(int freq, unsigned rate)
{
	double s = (double)freq * 32768.0 / (double)(float)rate;
	s = nearbyint(s);
	if (s < 0 || s > 2147483647.0)
		return 0x7FFFFFFF;
	return (int32_t)s;
}

/* ------------------------------------------------------------------------ */
/* envelopes */

/* From point n to a later one after it, with BASS's 32-bit product, which wraps for a step of 32768 or more */
static int32_t slope_between(const struct bass_env *env, int n)
{
	return (int32_t)((uint32_t)((int32_t)env->y[n + 1] - env->y[n]) << 16)
		/ ((int32_t)env->x[n + 1] - env->x[n]);
}

static void env_slope(struct env_state *e, const struct bass_env *env)
{
	const int n = e->node;

	e->slope = n + 1 < env->nodes && env->x[n + 1] > env->x[n] ? slope_between(env, n) : 0;
}

static void env_jump(struct env_state *e, const struct bass_env *env, int node)
{
	e->node = node;
	e->pos = env->x[node];
	e->value = (int32_t)env->y[node] * 65536;
	env_slope(e, env);
}

/* An envelope with fewer than two points is off for a note that starts with it, apart from a filter
 * envelope, which stays at the highest value */
static int env_is_on(const struct bass_env *env)
{
	return (env->flags & BASS_ENV_ON) && (env->nodes >= 2 || (env->flags & BASS_ENV_TOP));
}

static void env_switches(struct env_state *e, const struct bass_env *env)
{
	e->sus = (env->flags & BASS_ENV_SUSTAIN) && env->sus_end < env->nodes && env->sus_start <= env->sus_end;
	e->loop = (env->flags & BASS_ENV_LOOP) && env->loop_end < env->nodes && env->loop_start <= env->loop_end;
	e->filter = (env->flags & BASS_ENV_FILTER) != 0;
}

/* The instrument that an IT's envelope starts with, or that an edit gives it */
static void env_take(struct env_state *e, const struct bass_env *env)
{
	e->on = env_is_on(env);
	env_switches(e, env);
	e->sus_end = env->sus_end < env->nodes ? env->x[env->sus_end] : 0;
	e->loop_end = env->loop_end < env->nodes ? env->x[env->loop_end] : 0;
}

static void env_reset(struct env_state *e, const struct bass_env *env)
{
	e->ended = 0;
	env_take(e, env);
	if (env->nodes)
		env_jump(e, env, 0);
	else
		e->pos = e->node = e->value = e->slope = 0;
}

/* XM envelopes (SPEC-player-bass 6.11). pos goes up by one on every tick, and
 * when it equals the place of the node ahead the envelope lands on that node.
 * Otherwise the slope is added to the 16.16 value. */

/* The node after n is the one ahead. Past the last one that stays the one ahead, for an instrument with
 * more nodes that a note without a number can bring in. */
static void xm_env_next(struct env_state *e, const struct bass_env *env, int n)
{
	e->next = n + 1;
	if (n + 1 >= env->nodes) {
		e->next = n;
		e->node = n + 1;
	}
}

/* Waiting at node n, where only a restart, an Lxx, and for the volume envelope the key off end it. No node
 * has a place that pos gets to. */
static void xm_env_hold(struct env_state *e, int n)
{
	e->slope = 0;
	e->next = e->node = n;
	e->pos = XM_ENV_HOLDS;
}

static void xm_env_land(struct env_state *e, const struct bass_env *env, int keyon)
{
	const int sustain = (env->flags & BASS_ENV_SUSTAIN) != 0;
	int n = e->next;

	/* a loop that ends on the sustain point runs only while the key is down */
	if ((env->flags & BASS_ENV_LOOP) && n == env->loop_end && env->loop_start < env->nodes
	    && !(sustain && !keyon && n == env->sus_start))
		n = env->loop_start;
	env_jump(e, env, n);
	xm_env_next(e, env, n);
	if (sustain && keyon && n == env->sus_start && n + 1 < env->nodes)
		xm_env_hold(e, n);
}

/* A restart lands on the first node at once, in place of the envelope's next step: that one only brings
 * pos and the value back to the node's */
static void xm_env_restart(struct env_state *e, const struct bass_env *env, int keyon)
{
	e->next = env->first;
	xm_env_land(e, env, keyon);
	e->pos--;
	e->value = wrap_sub(e->value, e->slope);
}

/* The end of a hold. It lands on the point it held at, or on the one after it when that has the same place.
 * The instrument can be another one now, without a point of that number. What the file has in that slot
 * counts then, and the slope runs to the slot after it. */
static void xm_env_let_go(struct env_state *e, const struct bass_env *env)
{
	int n = e->next;

	if (n + 1 < env->nodes && env->x[n + 1] == env->x[n])
		e->next = ++n;
	if (n < env->nodes) {
		xm_env_land(e, env, 0);
	} else {
		env_jump(e, env, n);
		xm_env_next(e, env, n);
	}
	if (e->next == n && n + 1 >= env->nodes && n + 1 < BASS_ENV_SLOTS && env->x[n + 1] > env->x[n])
		e->slope = slope_between(env, n);
}

static void xm_env_step(struct env_state *e, const struct bass_env *env, int keyon)
{
	e->pos++;
	/* a step that a restart has taken stays at place 0, and lands on no other instrument's node there */
	if (e->pos == env->x[e->next] && e->next < env->nodes && (e->pos || e->node == e->next))
		xm_env_land(e, env, keyon);
	else
		e->value = wrap_add(e->value, e->slope);
}

/* The value as a level. The slope of another instrument's nodes can lead out of the range, and back. */
static int xm_env_level(const struct env_state *e)
{
	const int level = e->value >> 16;

	return (unsigned)level > 64 ? (level < 0 ? 0 : 64) : level;
}

/* A tick of the pan envelope, which no key off gets out of a hold, and of the volume envelope */
static int xm_env_pan(struct env_state *e, const struct bass_env *env, int keyon)
{
	xm_env_step(e, env, keyon);
	return xm_env_level(e);
}

static int xm_env_volume(struct env_state *e, const struct bass_env *env, int keyon)
{
	/* below XM_ENV_HOLDS a restart has only just made it wait, and took this step */
	if (e->pos < -1 && e->pos >= XM_ENV_HOLDS && !keyon)
		xm_env_let_go(e, env);
	else
		xm_env_step(e, env, keyon);
	return xm_env_level(e);
}

static int xm_env_pitch(struct env_state *e, const struct bass_env *env, int keyon)
{
	xm_env_step(e, env, keyon);
	return e->value >> 16;
}

/* A note 97 for a volume envelope that has passed the node ahead: this tick lands on it */
static void xm_env_move_back(struct env_state *e, const struct bass_env *env)
{
	const int n = e->next;

	if (n > 0 && n < env->nodes && e->pos > env->x[n]) {
		e->pos = env->x[n] - 1;
		e->node = n;
	}
}

/* The next tick arrives at place p: for an Lxx, which moves the volume envelope only,
 * and for an edit */
static void xm_env_seek(struct env_state *e, const struct bass_env *env, int p)
{
	int n = 0;

	if (!env->nodes)
		return;
	while (n + 1 < env->nodes && env->x[n + 1] <= p)
		n++;
	env_jump(e, env, n);
	e->pos = p - 1;
	if (p <= env->x[n]) {
		e->next = n;
		return;
	}
	xm_env_next(e, env, n);
	e->value = wrap_add(e->value, (int32_t)((uint32_t)e->slope * (uint32_t)(p - 1 - env->x[n])));
}

/* The loop's or the sustain's jump. A volume envelope that it takes to the last point keeps
 * its place. */
static void env_go_back(struct env_state *e, const struct bass_env *env, int node, int volume)
{
	const int pos = e->pos;

	node = MIN(node, env->nodes - 1);
	env_jump(e, env, node);
	env_switches(e, env);
	if (volume && node == env->nodes - 1)
		e->pos = pos;
}

/* One tick of an IT's envelope (SPEC-player-bass 6.13, C1 and C9): gives the value, and then
 * moves on. A number beside a Gxx can put another instrument's points under one that runs. */
static int env_tick_it(struct env_state *e, const struct bass_env *env, int keyon, int volume)
{
	const int value = e->value >> 16, last = env->nodes - 1;
	const int sus = e->sus && keyon, ahead = e->node < last;

	/* the key coming on again doesn't bring one back to its sustain loop */
	if (e->ended)
		return value;
	if (last < 0) {
		/* without points it works on the pitch, and reads as 0 from the next tick on */
		e->value = 0;
		e->filter = 0;
		e->ended = !volume;
		return value;
	}
	if (sus && e->pos == e->sus_end) {
		env_go_back(e, env, env->sus_start, volume);
		e->ended = !volume && e->node == last;
		return value;
	}
	if (ahead && e->pos < env->x[e->node + 1]) {
		if (e->loop && e->pos >= e->loop_end) {
			env_go_back(e, env, env->loop_start, volume);
			e->ended = !volume && e->node == last;
			return value;
		}
	} else {
		if (sus && e->pos >= e->sus_end) {
			env_go_back(e, env, env->sus_start, volume);
			return value;
		}
		if (!sus && e->loop && e->pos >= e->loop_end) {
			env_go_back(e, env, env->loop_start, volume);
			e->ended = !volume && e->node == last;
			return value;
		}
		if (ahead) {
			/* back to the point's tick when it's the same as the last one's */
			env_jump(e, env, e->node + 1);
		} else {
			e->value = (int32_t)env->y[last] * 65536;
			e->slope = 0;
		}
		env_switches(e, env);
		if (e->node >= last) {
			e->ended = !volume || !((e->loop && e->pos >= e->loop_end)
				|| (e->sus && keyon && e->pos >= e->sus_end));
			if (e->ended)
				return value;
			if (!ahead)
				e->node++;
		}
	}
	e->pos++;
	e->value = wrap_add(e->value, e->slope);
	return value;
}

/* Puts an envelope at a tick, or at its last point for one past that */
static void env_seek(struct env_state *e, const struct bass_env *env, int pos)
{
	int n = 0;

	while (n + 1 < env->nodes && env->x[n + 1] <= pos)
		n++;
	env_jump(e, env, n);
	if (pos > env->x[n] && n + 1 < env->nodes) {
		e->value = wrap_add(e->value, (int32_t)((uint32_t)e->slope * (uint32_t)(pos - env->x[n])));
		e->pos = pos;
	}
}

/* ------------------------------------------------------------------------ */
/* voices */

static void voice_set_loop(struct bass_chan *ch)
{
	struct bass_voice *v = &ch->v;
	const struct bass_smp *s = v->smp;

	v->lmode = 0;
	if (!s)
		return;
	if (s->sus && !v->sus_off) {
		v->lmode = s->sus;
		v->lstart = s->sus_start;
		v->lend = s->sus_end;
	} else if (s->loop) {
		v->lmode = s->loop;
		v->lstart = s->loop_start;
		v->lend = s->loop_end;
	}
}

/* A key off in an IT's instrument mode: the sample goes on in its normal loop, or to its end. It
 * stays out of the sustain loop until it starts again, even when the key comes on. */
static void sustain_loop_off(struct bass_chan *ch)
{
	struct bass_voice *v = &ch->v;

	if (!v->on || !v->smp || v->sus_off)
		return;
	/* also for a loop that an edit adds later */
	v->sus_off = 1;
	if (!v->smp->sus)
		return;
	voice_set_loop(ch);
	if (v->lmode && v->pos >= v->lend)
		v->pos = v->lstart;
	/* on its way back it plays forward from here, but for another ping-pong loop, which
	 * turns it at its start, or at once when it's below that */
	if (v->step < 0 && v->lmode != 2)
		v->step = -v->step;
}

/* The fade-out of a voice that's about to be replaced or stopped: 220
 * frames down from where it is, mixed now into the frames about to be
 * output. With goes_on the voice itself plays on from where the fade ends. */
static void fade_out(struct bass_engine *en, struct bass_chan *ch, int goes_on)
{
	const int muted = bass_chan_muted(en, ch);
	struct bass_voice t;
	const int len = RAMP_FRAMES(en->rate);
	int n;

	if (!ch->v.on || !(en->b & (BASS_B_RAMP | BASS_B_RAMPS)) || !(en->b & BASS_B_FADE_AHEAD))
		return;
	if (!ch->v.cur[0] && !ch->v.cur[1])
		return;
	/* the fade mixes a copy of the voice, so a muted one changes nothing
	 * by leaving it out */
	if (muted && !goes_on)
		return;
	t = ch->v;
	t.inc[0] = -(t.cur[0] / len);
	t.inc[1] = -(t.cur[1] / len);
	t.ramp_left = len;
	/* past the frames that wait to be delivered */
	n = MIN(len, en->acc_frames - en->pending);
	bass_mix_voice(en, &t, (muted ? en->drop : en->acc) + en->pending * en->chans, n);
	if (!muted)
		en->acc_used = MAX(en->acc_used, en->pending + n);
	if (goes_on)
		ch->v = t;
}

static void fade_ahead(struct bass_engine *en, struct bass_chan *ch)
{
	fade_out(en, ch, 0);
}

/* A note of an XM instrument with "mute computer" leaves the voice's sample, position
 * and loop alone: a sounding voice carries on at the new pitch and volume, with the
 * note-on ramp. A silent one stays silent. */
static void carry_on(struct bass_chan *ch)
{
	if (!ch->v.on)
		return;
	ch->v.cur[0] = ch->v.cur[1] = 0;
	ch->v.inc[0] = ch->v.inc[1] = 0;
	ch->v.ramp_left = 0;
	ch->new_note = 1;
}

void bass_voice_stop(struct bass_engine *en, struct bass_chan *ch, int fade)
{
	if (fade)
		fade_ahead(en, ch);
	ch->v.on = 0;
	ch->v.cur[0] = ch->v.cur[1] = 0;
	ch->v.ramp_left = 0;
}

/* ------------------------------------------------------------------------ */
/* the note */

static const struct bass_sample_info *sample_info(const struct bass_engine *en, int s)
{
	return (s > 0 && s <= en->nsamples) ? &en->samples[s] : NULL;
}

/* Whether a sample is there and has data */
static int sample_plays(const struct bass_engine *en, int smpnum)
{
	return sample_info(en, smpnum) && smpnum <= en->nsmp && en->smp[smpnum].data;
}

/* Whether the cell that runs names a sample where the song's cells name an
 * instrument, which a note from outside can */
static int direct(const struct bass_engine *en)
{
	return en->live && en->live->direct;
}

/* The first note that finds no sample. An MO3's cells can hold notes up to 252, and a
 * MOD's or MTM's go on up the scale for as long as they have a period. */
static int notes_end(const struct bass_engine *en)
{
	return is_mod(en) || is_mtm(en) ? 177 : 120;
}

/* the sample and note an instrument plays for a pattern note */
static int map_note(const struct bass_engine *en, int ins, int n, int *note)
{
	*note = n;
	if (n >= notes_end(en))
		return 0;
	if (!ins_mode(en) || direct(en))
		return ins;
	if (ins <= 0 || ins > en->ninstruments || n < 0 || n >= 120)
		return 0;
	/* XM has no note map; an XM-made MO3's record can hold anything there */
	*note = is_xm(en) ? n : en->instruments[ins].note[n];
	if (*note >= 120)
		*note = n;
	return en->live && en->live->sample ? en->live->sample : en->instruments[ins].sample[n];
}

static int it_ins_mode(const struct bass_engine *en)
{
	return is_it(en) && (en->flags & BASS_FMT_INSTRUMENTS);
}

/* The random pan. 2.0.0.22 draws once and clamps the result. Older builds
 * clamp with a macro that evaluates the draw again at each comparison, so a
 * pass takes two to four draws and the last one isn't clamped: a negative
 * pan plays as surround and one past 255 as 255. */
static int random_pan(struct bass_engine *en, int base, int rp)
{
	int first;

	if (!(en->b & BASS_B_RP_REDRAW)) {
		const int x = base + bass_rand(en) % (2 * rp) - rp;
		return CLAMP(x, 0, 255);
	}
	first = (base + bass_rand(en) % (2 * rp) - rp < 255) ? base + bass_rand(en) % (2 * rp) - rp : 255;
	if (first < 1)
		return 0;
	return (base + bass_rand(en) % (2 * rp) - rp < 255) ? base + bass_rand(en) % (2 * rp) - rp : 255;
}

/* One note-start pass of IT instrument mode. A full pass works out the
 * sample global volume with the instrument's and its random volume (vol),
 * then the random pan (pan); the pan-only pass skips the volume. si is the
 * sample the instrument has for the note, which beside a Gxx needn't be the one
 * that plays, and note the one the pitch-pan is from, as a cell has it. */
static void note_pass(struct bass_engine *en, struct bass_chan *ch, const struct bass_sample_info *si, int vol, int pan,
	int note)
{
	const struct bass_instrument *ip = ch->ip;

	if (!ip)
		return;
	if (vol) {
		ch->sgv = (si ? si->global_volume : 64) * ip->global_volume >> 7;
		ch->sgv_smp = si ? (int)(si - en->samples) : 0;
		if (ip->vol_swing)
			ch->sgv = (100 - bass_rand(en) % ip->vol_swing) * ch->sgv / 100;
	}
	/* the pan starts from the sample's default pan, else the instrument's,
	 * else the channel's own (the one pan effects set) */
	if (pan) {
		int base = ch->chpan;
		if (si && si->pan >= 0)
			base = si->pan;
		else if (ip->pan >= 0)
			base = ip->pan;
		ch->pan = ip->pan_swing && base >= 0 ? random_pan(en, base, ip->pan_swing) : base;
		/* the pitch-pan offset stays until the next pass that sets the pan (or S8x) */
		ch->ppan = ip->pps ? (note - ip->ppc) * ip->pps / 2 : 0;
		ch->ppan_note = note;
	}
}

enum { NO_FILTER_ENV = -0x10000 };     /* below any envelope's value */
static void filter_update(struct bass_engine *en, struct bass_chan *ch, int env_value);

void bass_voice_follow(struct bass_engine *en, struct bass_chan *ch, int what, int was, int now, int stereo)
{
	struct bass_voice *v = &ch->v;
	const int turning = v->lmode == 2;

	if ((what & TABBY_EDIT_DATA) && v->smp->stereo && !stereo) {
		/* only the left side has a filter history yet */
		v->fy1[1] = v->fy1[0];
		v->fy2[1] = v->fy2[0];
	}
	if (what & TABBY_EDIT_LOOPS) {
		voice_set_loop(ch);
		if (v->step < 0 && turning && v->lmode != 2) {
			v->step = -v->step;
			v->frac = 32767 - v->frac;
		}
		/* the mixer goes back by a loop at a time, and turns around once */
		if (v->lmode && v->pos >= v->lend && v->pos - v->lend >= v->lend - v->lstart)
			v->pos = v->lstart + (v->pos - v->lstart) % (v->lend - v->lstart);
	}
	if (what & TABBY_EDIT_GLOBAL_VOLUME) {
		const int by = it_ins_mode(en) && ch->ip ? ch->ip->global_volume : 128;

		/* A random volume keeps its share. One that's more than the sample's own came
		 * from another sample, whose instrument a tone slide went to. */
		if (!was || ch->sgv == was * by >> 7)
			ch->sgv = now * by >> 7;
		else if (ch->sgv <= was)
			ch->sgv = ch->sgv * now / was;
	}
}

static int same_points(const struct bass_env *a, const struct bass_env *b)
{
	return a->nodes == b->nodes && !memcmp(a->x, b->x, sizeof(a->x[0]) * a->nodes)
		&& !memcmp(a->y, b->y, sizeof(a->y[0]) * a->nodes);
}

static int same_env(const struct bass_env *a, const struct bass_env *b)
{
	return a->flags == b->flags && a->sus_start == b->sus_start && a->sus_end == b->sus_end
		&& a->loop_start == b->loop_start && a->loop_end == b->loop_end && same_points(a, b);
}

static int play_note_number(const struct bass_engine *en, const struct bass_chan *ch, int n)
{
	/* a MOD's or MTM's own samples have none */
	if ((is_xm(en) || is_mod(en) || is_mtm(en)) && ch->si)
		n += ch->si->relnote;
	/* an MO3's notes are an octave below the S3M's they were made from */
	if (en->flags & BASS_FMT_S3M_IN_MO3)
		n += 12;
	return n;
}

/* Whether an XM's note n with the relative note of sample si is no note: above 119, and below 1
 * beside a slide to note */
static int out_of_range(const struct bass_engine *en, const struct bass_sample_info *si, int n, int porta)
{
	const int sum = is_xm(en) && si && n >= 0 ? n + 1 + si->relnote : 1;

	return sum > 119 || (porta && sum < 1);
}

/* An XM envelope after an edit. It goes on from the tick it had come to. One that
 * waits at its sustain point is at that node, however far pos has moved on. */
static void xm_env_follow(struct env_state *e, const struct bass_env *was, const struct bass_env *env, int keyon)
{
	const int waits = bass_xm_env_waits(e);
	const int sustain = (env->flags & BASS_ENV_SUSTAIN) && env->sus_start + 1 < env->nodes;
	const int at = waits ? was->x[e->node] : e->pos + 1;

	/* it can have come from another instrument, and runs on as it is */
	if (same_env(was, env))
		return;
	/* one that was off hasn't run in this note */
	if (!env->nodes || (env->flags & ~was->flags & BASS_ENV_ON)) {
		xm_env_restart(e, env, keyon);
		return;
	}
	/* one that waits at a node of another instrument's that this one doesn't have waits on */
	if (e->next == XM_ENV_NEVER || (waits && e->node >= was->nodes))
		return;
	if (same_points(was, env) && !waits)
		return;
	/* It waits on at a point that hasn't moved, or has moved back. A pan envelope that the
	 * key off left waiting stays with its point wherever that goes. With the key down, a loop
	 * that ends there now runs instead. */
	if (waits && sustain && (!keyon || (env->x[env->sus_start] <= at
	    && !((env->flags & BASS_ENV_LOOP) && env->loop_end == env->sus_start)))) {
		env_jump(e, env, env->sus_start);
		xm_env_hold(e, env->sus_start);
		return;
	}
	xm_env_seek(e, env, at);
}

void bass_voice_follow_autovibrato(struct bass_chan *ch, const struct bass_instrument *was)
{
	/* A running sweep keeps the ticks it has had. Below 0 it's over, and another edit can
	 * still tell how many those were. */
	if (ch->av_sweep)
		ch->av_sweep += ch->av_ip->vib_sweep - was->vib_sweep;
}

void bass_voice_new_slides(const struct bass_engine *en, struct bass_chan *ch)
{
	if (!is_ft(en))
		return;
	/* one that has started nothing has no pitch */
	ch->period = ch->si ? note_period(en, play_note_number(en, ch, ch->start_note), ch) : 0;
	ch->gliss_pos = ch->period;
	ch->target = ch->slide_dir = 0;
}

void bass_voice_follow_instrument(struct bass_engine *en, struct bass_chan *ch, const struct bass_instrument *was)
{
	const struct bass_instrument *ip = ch->ip;
	int k;

	if (is_xm(en)) {
		for (k = 0; k < 3; k++)
			xm_env_follow(&ch->env[k], &was->env[k], &ip->env[k], ch->keyon);
		/* without a volume envelope the level is full */
		if (was->env[0].flags & ~ip->env[0].flags & BASS_ENV_ON)
			ch->env_level = 64;
		return;
	}

	for (k = 0; k < 3; k++) {
		struct env_state *e = &ch->env[k];

		/* a note that a number gave another instrument can run one that this instrument has off */
		if (same_env(&was->env[k], &ip->env[k]))
			continue;
		/* one that S7x switched stays so */
		if ((was->env[k].flags ^ ip->env[k].flags) & BASS_ENV_ON)
			ch->env_off[k] = 0;
		if ((was->env[k].flags ^ ip->env[k].flags) & BASS_ENV_TOP)
			ch->env_off[k] = (ip->env[k].flags & BASS_ENV_TOP) ? ENV_NEVER_RAN : 0;
		env_take(e, &ip->env[k]);
		if (same_points(&was->env[k], &ip->env[k]))
			continue;
		e->ended = 0;
		if (ip->env[k].nodes)
			env_seek(e, &ip->env[k], MAX(e->pos, 0));
		else
			env_reset(e, &ip->env[k]);
	}
	if (!is_it(en))
		return;
	if (it_ins_mode(en) && was->global_volume != ip->global_volume) {
		const struct bass_sample_info *si = sample_info(en, ch->sgv_smp);
		const int full = si ? si->global_volume : 64, had = full * was->global_volume >> 7;

		/* a random volume keeps its share, as for a sample's */
		if (!had || ch->sgv == had)
			ch->sgv = full * ip->global_volume >> 7;
		else if (ch->sgv < had)
			ch->sgv = ch->sgv * ip->global_volume / was->global_volume;
	}
	if (was->pps != ip->pps || was->ppc != ip->ppc)
		ch->ppan = ip->pps ? (ch->ppan_note - ip->ppc) * ip->pps / 2 : 0;
	if (was->pan != ip->pan && ip->pan >= 0) {
		ch->pan = ip->pan;
		ch->surround = 0;
	}
	if (was->cutoff != ip->cutoff && (ip->cutoff & 0x80))
		ch->cutoff = ip->cutoff & 0x7F;
	if (was->resonance != ip->resonance && (ip->resonance & 0x80))
		ch->resonance = ip->resonance & 0x7F;
	if (was->cutoff != ip->cutoff || was->resonance != ip->resonance)
		filter_update(en, ch, NO_FILTER_ENV);
}

static void apply_zxx(struct bass_engine *en, struct bass_chan *ch, int p);

/* Whether an IT's instrument has a volume envelope that runs, and so decides when a
 * released note fades */
static int vol_env_runs(const struct bass_chan *ch)
{
	return ch->ip && ch->env[0].on && !ch->env_off[0];
}

/* note off for a background voice: released, and fading unless a volume
 * envelope without a loop is still to run its course */
static void bg_note_off(struct bass_chan *b)
{
	b->keyon = 0;
	sustain_loop_off(b);
	if (!vol_env_runs(b) || b->env[0].loop || b->env[0].ended)
		b->fading = 1;
}

static void move_to_background(struct bass_engine *en, struct bass_chan *ch, int action)
{
	int i;

	for (i = 0; i < en->nbg; i++) {
		struct bass_chan *b = en->src ? ch : &en->bg[i];
		if (b != ch && b->v.on)
			continue;
		if (b != ch)
			*b = *ch;
		b->front = 0;
		en->bg_top = MAX(en->bg_top, i + 1);
		b->ip = ch->voice_ip;
		/* the volume and pan the note had before this row's instrument
		 * reset them; the last tick's tremolo or tremor stays in that
		 * volume for good */
		b->vol = CLAMP(ch->row_vol + ch->row_trem, 0, 64);
		b->trem_ofs = 0;
		b->pan = ch->row_pan;
		b->panbr_on = ch->row_panbr;
		/* it keeps the base period, without the last tick's vibrato and
		 * arpeggio offsets */
		b->vib_ofs = 0;
		b->arp_ofs = 0;
		b->master = ch->num;
		b->new_note = b->short_ramp = 0;
		if (action == 2) {
			bg_note_off(b);
		} else if (action == 3) {
			b->fading = 1;
		}
		if (b == ch)
			return;
		ch->v.on = 0;
		ch->v.cur[0] = ch->v.cur[1] = 0;
		return;
	}
	/* all busy: the old note is dropped */
	ch->v.on = 0;
	ch->v.cur[0] = ch->v.cur[1] = 0;
}

/* The old note when a new one starts. In IT instrument mode the channel's
 * NNA (the old note's instrument's, or what S73..S76 made it) decides; a
 * note that restarts the sample under shared Gxx cuts it instead. Elsewhere
 * the old note fades out. */
static void old_note_action(struct bass_engine *en, struct bass_chan *ch, int gxx_restart)
{
	int nna;

	if (!ch->v.on)
		return;
	if (ch->stop_next) {
		ch->stop_next = ch->v.on = 0;
		return;
	}
	nna = (it_ins_mode(en) && ch->voice_ip && !gxx_restart) ? ch->nna : 0;
	if (nna == 0) {
		/* the voice itself is restarted by the new note */
		fade_out(en, ch, is_xm(en) && ch->ip && ch->ip->mute);
	} else if (CLAMP(ch->row_vol + ch->row_trem, 0, 64) && ch->chvol && ch->sgv && ch->v.smp) {
		move_to_background(en, ch, nna);
	} else {
		/* a silent voice isn't copied, only replaced */
		ch->v.on = 0;
		ch->v.cur[0] = ch->v.cur[1] = 0;
	}
}

/* Whether a background voice plays the instrument, or the sample, that note
 * ch->ins, or record smpnum, names. A pool can have a record twice. */
static int same_ins(const struct bass_engine *en, const struct bass_chan *b, const struct bass_chan *ch)
{
	if (!en->src)
		return b->ip && b->voice_ins == ch->ins;
	return b->ip && en->src[b->ins].set == en->src[ch->ins].set && en->src[b->ins].ins == en->src[ch->ins].ins;
}

static int same_smp(const struct bass_engine *en, const struct bass_chan *b, int smpnum)
{
	if (!en->src)
		return b->smpnum == smpnum;
	return en->src[b->smpnum].bank == en->src[smpnum].bank && en->src[b->smpnum].smp == en->src[smpnum].smp;
}

static void start_voice(struct bass_engine *en, struct bass_chan *ch, int smpnum, uint32_t offset)
{
	struct bass_voice *v = &ch->v;
	const struct bass_smp *s = (smpnum > 0 && smpnum <= en->nsmp) ? &en->smp[smpnum] : NULL;

	if (!s || !s->data) {
		v->on = 0;
		return;
	}
	v->smp = s;
	v->on = 1;
	v->pos = offset;
	v->frac = 0;
	if (v->step < 0)
		v->step = -v->step;
	v->cur[0] = v->cur[1] = 0;
	v->inc[0] = v->inc[1] = 0;
	v->ramp_left = 0;
	v->sus_off = 0;
	/* 1.x keeps the history over new notes in sample mode */
	if (!(en->b & BASS_B_FILTER_1X) || (en->flags & BASS_FMT_INSTRUMENTS)) {
		v->fy1[0] = v->fy1[1] = v->fy2[0] = v->fy2[1] = 0;
		v->fy_nan = v->unstable;
	}
	voice_set_loop(ch);
	ch->new_note = 1;
	ch->from_zero = 0;
}

static void restart_tremor(struct bass_chan *ch);

/* The channel's note becomes one of its instrument: one that starts, or in IT instrument mode one
 * that a number leaves sounding */
static void take_over_note(const struct bass_engine *en, struct bass_chan *ch)
{
	ch->voice_ip = ch->ip;
	ch->voice_ins = ch->ins;
	if (!is_xm(en))
		ch->fade_ip = NULL;
}

/* Records that the channel's sample and instrument have sounded */
static void mark_played(struct bass_engine *en, const struct bass_chan *ch)
{
	if (!en->played || !ch->v.on)
		return;
	tabby_played_mark(en->played, TABBY_PLAYED_SAMPLES, (uint32_t)ch->smpnum);
	tabby_played_mark(en->played, TABBY_PLAYED_INSTRUMENTS, ch->ip ? (uint32_t)ch->ins : 0);
}

/* What starts a note: a note, an instrument number alone, or a Gxx that brings in
 * another sample */
enum { START_BY_NOTE, START_BY_NUMBER, START_BY_GXX };

/* The number of an instrument in the song's cells: its place in the set, or was for one from
 * before a rebind */
static ptrdiff_t instrument_number(const struct bass_engine *en, const struct bass_instrument *ip, int was)
{
	const size_t at = (uintptr_t)ip - (uintptr_t)en->instruments, size = sizeof(*ip);

	return at <= en->ninstruments * size ? (ptrdiff_t)(at / size) : was;
}

/* Whether the envelopes with carry go on: in a voice of the same instrument that plays */
static int envelopes_carry(const struct bass_engine *en, const struct bass_chan *ch)
{
	return ch->v.on && ch->ip && (ch->voice_ip == ch->ip || (en->rebound && ch->voice_ip
		&& instrument_number(en, ch->voice_ip, ch->voice_was) == instrument_number(en, ch->ip, ch->ip_was)));
}

/* In an IT or S3M, starts the envelopes of a channel with an instrument. Those with carry can go on, and end once more. */
static void restart_it_envelopes(struct bass_chan *ch, int carries)
{
	const struct bass_instrument *const ip = ch->ip;
	int i;

	for (i = 0; i < 3; i++) {
		ch->env_starts[i] = !carries || !(ip->env[i].flags & BASS_ENV_CARRY);
		if (ch->env_starts[i]) {
			env_reset(&ch->env[i], &ip->env[i]);
			ch->env_off[i] = 0;
		} else {
			ch->env[i].ended = 0;
		}
	}
	if ((ip->env[TABBY_ENV_PITCH].flags & BASS_ENV_TOP) && ch->env_starts[TABBY_ENV_PITCH])
		ch->env_off[TABBY_ENV_PITCH] = ENV_NEVER_RAN;
}

/* a new note on the channel; returns 0 if it plays nothing */
static int trigger_note(struct bass_engine *en, struct bass_chan *ch, int n, uint32_t offset, int have_offset,
	int how)
{
	const int gxx_restart = how == START_BY_GXX;
	const int carries = !is_xm(en) && envelopes_carry(en, ch);
	int note, smpnum, past, i;
	const struct bass_sample_info *si;
	const struct bass_smp *s;

	smpnum = map_note(en, ch->ins, n, &note);
	si = sample_info(en, smpnum);
	if (!si)
		return 0; /* an empty note map slot does nothing */
	if (it_ins_mode(en) && !sample_plays(en, smpnum)) {
		if (gxx_restart)
			bass_voice_stop(en, ch, 1);
		else
			old_note_action(en, ch, 0);
		ch->v.on = 0;
		/* a number alone can play it later */
		ch->last_note = ch->start_note = n;
		ch->note = note;
		return 0;
	}

	/* With old effects an Oxx past the end of a sample that doesn't loop starts nothing.
	 * It has no duplicate by its sample then. */
	past = is_it(en) && have_offset && !(en->flags & BASS_FMT_ITNEW) && sample_plays(en, smpnum)
		&& offset >= en->smp[smpnum].length && !en->smp[smpnum].loop;
	old_note_action(en, ch, gxx_restart);

	/* Duplicate checks: every background voice of this channel playing
	 * the new note's instrument, the one the NNA just moved included, is
	 * tested with that instrument's DCT and gets its DCA on top of
	 * whatever the NNA did. */
	if (it_ins_mode(en) && !direct(en) && !gxx_restart && ch->ins > 0 && ch->ins <= en->ninstruments) {
		const struct bass_instrument *nip = &en->instruments[ch->ins];
		for (i = 0; i < en->bg_top; i++) {
			struct bass_chan *b = &en->bg[i];
			int dup = 0;
			if (!b->v.on || b->master != ch->num || !same_ins(en, b, ch))
				continue;
			switch (nip->dct) {
			case 1: dup = b->start_note == n && !b->no_dup; break;
			case 2: dup = !past && same_smp(en, b, smpnum); break;
			case 3: dup = 1; break;
			}
			if (!dup)
				continue;
			switch (nip->dca) {
			case 0: bass_voice_stop(en, b, 1); break;
			case 1: bg_note_off(b); break;
			case 2: b->fading = 1; break;
			}
		}
	}

	ch->no_dup = 0;
	ch->id = en->live ? en->live->id : 0;
	ch->smpnum = ch->slid_smp = smpnum;
	ch->off_plain = 0;
	ch->si = si;
	ch->last_note = n;
	ch->start_note = n;
	ch->note = note;
	s = (smpnum > 0 && smpnum <= en->nsmp) ? &en->smp[smpnum] : NULL;

	if (have_offset && s && offset >= s->length) {
		if (en->flags & BASS_FMT_MODPLUG)
			offset = s->loop ? s->loop_start : 0;
		else if (is_it(en) && (en->flags & BASS_FMT_ITNEW))
			offset = 0;
		else if (!is_xm(en) && !is_mtm(en) && s->loop)
			offset = s->loop_start;
		else
			offset = 0xFFFFFFFF;
	}

	/* in an XM the instrument number restarts these (restart_instrument) */
	if (!is_xm(en)) {
		ch->keyon = 1;
		ch->fading = 0;
		ch->fade = bass_full_fade(en);
		ch->av_pos = 0;
	}
	ch->nna = ch->ip ? ch->ip->nna : 0;
	ch->period = note_period(en, play_note_number(en, ch, note), ch);
	ch->vib_ofs = ch->arp_ofs = 0;
	ch->vc_vib = 0;
	/* on 2.x only a note starts the vibrato again, and not one that a Gxx slides to */
	if (!is_ft(en) && !(en->b & BASS_B_VIBRATO_1X) && how == START_BY_NOTE)
		ch->vib_pos = 0;
	/* autovibrato: the position starts one step into the cycle */
	ch->av_acc = 0;
	ch->av_ofs = 0;
	if (is_it(en)) {
		ch->av_on = si && si->vib_rate && si->vib_depth;
		if (ch->av_on)
			ch->av_pos = si->vib_rate;
	}

	/* in IT instrument mode the sample global volume comes from the
	 * note-start passes (note_passes), in sample mode from the number */
	if (!is_it(en) || (it_ins_mode(en) && !ch->ip)) {
		ch->sgv = si ? si->global_volume : 64;
		ch->sgv_smp = smpnum;
	}

	if (is_xm(en)) {
		if (ch->ip && ch->ip->mute) {
			carry_on(ch);
			return 1;
		}
	} else if (ch->ip) {
		/* envelopes restart unless they carry */
		restart_it_envelopes(ch, carries);
		/* a Gxx that brings in another sample leaves the filter as the last tick had it */
		if (is_it(en) && !gxx_restart) {
			if (ch->ip->cutoff & 0x80)
				ch->cutoff = ch->ip->cutoff & 0x7F;
			if (ch->ip->resonance & 0x80)
				ch->resonance = ch->ip->resonance & 0x7F;
		}
	}
	if (offset == 0xFFFFFFFF) {
		ch->v.on = 0;
		return 1;
	}
	start_voice(en, ch, smpnum, offset);
	take_over_note(en, ch);
	mark_played(en, ch);
	/* 1.x starts an IT's or S3M's tremor again with each note; 2.x keeps
	 * counting across notes */
	if ((en->b & BASS_B_EFFECTS_1X) && (is_it(en) || is_s3m(en)))
		restart_tremor(ch);
	if (ch->v.on && is_it(en) && !gxx_restart)
		filter_update(en, ch, NO_FILTER_ENV);
	return 1;
}

/* The volume and pan an instrument number resets. In IT instrument mode
 * the pan is only reset by a note that starts (pan 0). */
static void instrument_defaults(struct bass_engine *en, struct bass_chan *ch, int n, int pan)
{
	int note, smpnum;
	const struct bass_sample_info *si;

	smpnum = map_note(en, ch->ins, (n >= 0) ? n : ch->last_note, &note);
	/* in an S3M, and in an IT's sample mode, a number past the last sample changes neither */
	if (!is_ft(en) && !it_ins_mode(en) && smpnum > en->nsamples)
		return;
	si = sample_info(en, smpnum);
	if (!si)
		si = ch->si;
	if (si)
		ch->vol = si->volume;
	if (!pan)
		return;
	if (si && si->pan >= 0) {
		ch->pan = si->pan;
		ch->surround = 0;
	} else if (ch->ip && ch->ip->pan >= 0 && is_it(en)) {
		ch->pan = ch->ip->pan;
		ch->surround = 0;
	}
}

/* Something worked out the channel's volume. That ends a tremolo's, which holds
 * until then. An XM channel also takes the global volume then (hear_level). */
static void volume_set(struct bass_chan *ch)
{
	ch->trem_ofs = ch->trem_set = 0;
	ch->vol_set = 1;
}

/* Whether a channel's volume envelope is on */
static int has_vol_env(const struct bass_chan *ch)
{
	return ch->ip && (ch->ip->env[0].flags & BASS_ENV_ON);
}

/* XM: the envelopes that are on and the key, as at the start of a note */
static void restart_envelopes(struct bass_chan *ch)
{
	const struct bass_instrument *const ip = ch->ip;
	int i;

	ch->keyon = 1;
	ch->fading = 0;
	if (!ip)
		return;
	ch->ins_started = ch->vol_env_started = 1;
	ch->fade_ip = ip;
	for (i = 0; i < 3; i++)
		if (ip->env[i].flags & BASS_ENV_ON)
			xm_env_restart(&ch->env[i], &ip->env[i], 1);
}

/* XM: the autovibrato of the instrument in use, from its first step */
static void restart_autovibrato(struct bass_chan *ch)
{
	const struct bass_instrument *const ip = ch->ip;

	ch->av_ip = ip;
	ch->av_pos = ip ? ip->vib_rate : 0;
	ch->av_sweep = ip ? ip->vib_sweep : 0;
}

/* XM: what an instrument number does, or an EDx that plays the last note again
 * without one. The fade level counts once the channel works out its level. */
static void restart_instrument(const struct bass_engine *en, struct bass_chan *ch)
{
	restart_envelopes(ch);
	restart_autovibrato(ch);
	ch->restart_late = 0;
	ch->fade = bass_full_fade(en);
}

/* The instrument a cell's number names, NULL for none */
static const struct bass_instrument *instrument_of(const struct bass_engine *en, int n)
{
	return ins_mode(en) && !direct(en) && n > 0 && n <= en->ninstruments ? &en->instruments[n] : NULL;
}

/* XM: what a number that starts no note does. Before the first note there's no
 * instrument in use to start. After a note that found nothing to play the
 * envelopes stay where they are. */
static void restart_by_number(const struct bass_engine *en, struct bass_chan *ch)
{
	if (ch->failed) {
		ch->keyon = 1;
		ch->fading = 0;
		ch->fade = bass_full_fade(en);
		ch->env_level = 64;
		if (ch->av_ip)
			restart_autovibrato(ch);
		return;
	}
	restart_instrument(en, ch);
}

/* A key off, by a note or by a Kxx */
static void note_off(struct bass_engine *en, struct bass_chan *ch, int with_instr, int by_note)
{
	/* every format without the IT flag: without a volume envelope and an
	 * instrument number on the row the volume drops to 0 over a short ramp */
	if (!is_it(en)) {
		const struct bass_instrument *const ip = ch->ip;
		const int vol_env = has_vol_env(ch);

		if (is_xm(en)) {
			if (vol_env && by_note)
				xm_env_move_back(&ch->env[0], &ip->env[0]);
			if (with_instr && ch->keyon)
				ch->fade = bass_full_fade(en);
		}
		ch->keyon = 0;
		ch->fading = 1;
		/* before an XM channel's first note it leaves the volume alone */
		if (!vol_env && !with_instr && !(is_xm(en) && !ch->has_sample && !ch->failed)) {
			ch->vol = 0;
			ch->short_ramp = 1;
			volume_set(ch);
		}
		return;
	}
	if (!(en->flags & BASS_FMT_INSTRUMENTS)) {
		ch->keyon = 0;
		return;
	}
	ch->keyon = 0;
	sustain_loop_off(ch);
	if (!vol_env_runs(ch) || ch->env[0].loop || ch->env[0].ended)
		ch->fading = 1;
}

/* ------------------------------------------------------------------------ */
/* the IT filter */

/* 2.x: the cutoff's table at a place that isn't 0 to 127, where BASS reads on into what lies there. That's
 * the resonance's table first, and then 0 (SPEC-player-bass 6.13, C13). */
static float cutoff_outside(int place)
{
	return place >= 128 && place <= 255 ? (float)m_res_c1(place - 128) : 0.0f;
}

/* Whether the extended range has a number too small to hear there, and not 0 */
static int nearly_0(int place)
{
	static const int16_t past[] = { 285, 288, 289, 290, 293, 311, 313, 316, 317, 335, 336, 343, 359, 370 };
	int i;

	if (place < 0)
		return place >= -15 && place != -10 && place != -12;
	for (i = 0; i < (int)(sizeof(past) / sizeof(past[0])); i++)
		if (place == past[i])
			return 1;
	return place >= 257 && place <= 270;
}

/* The coefficients that v->fkey stands for, at the engine's rate */
static void filter_coefficients(const struct bass_engine *en, struct bass_voice *v)
{
	const int ext = (v->fkey >> 1) & 1, resonance = (v->fkey >> 4) & 0xFF, cutoff = (int32_t)v->fkey >> 12;
	const float rk = (float)en->rate * 0.0012169999536126852f;
	float d, E;
	double c, cd, g, B;

	v->frate = en->rate;
	/* the tables: the exponent is the value times a single-precision
	 * factor, kept unrounded (exact in double), the power in double, one
	 * rounding to single at the end */
	if (v->fkey & 4) {
		/* 1.x: the tables in double with double constants, stored as
		 * single; the extended range's cutoff stays in double */
		const float cb = (float)(m_cut_24(cutoff) * (double)en->rate * 0.001217);
		d = (float)m_res_c(resonance);
		if (ext) {
			c = (double)cb * m_cut_120(cutoff);
			if (c < 0.5)
				c = 0.5;
		} else {
			c = cb;
		}
	} else {
		d = (float)m_res_c1(resonance);
		if (cutoff < 0 || cutoff > 127) {
			c = cutoff_outside(cutoff);
		} else if (ext) {
			double cc = (double)rk * m_cut_c3(cutoff);
			c = (float)((cc < 0.5) ? 0.5 : cc);
		} else {
			c = (float)((double)rk * m_cut_c2(cutoff));
		}
	}
	E = (float)(c * c);
	cd = c * d;
	if (ext) {
		/* 0 makes this infinity times 0 */
		const float D = c > 0 ? (float)((2.0 * d - (1.0 - 2.0 * d) / c) * c)
			: nearly_0(cutoff) ? (float)(2.0 * d - 1.0) : (float)NAN;
		g = 1.0 / (((double)E + D) + 1.0);
		B = ((double)E + E) + D;
	} else {
		g = 1.0 / ((cd + E) + d);
		B = (((double)E + E) + (double)(float)cd) + d - 1.0;
	}
	v->fa0 = (float)(v->highpass ? 1.0 - g : g);
	v->fb1 = (float)(B * g);
	v->fb2 = (float)((1.0 - g) - B * g);
	/* a high cutoff at a low rate can put the poles outside the unit circle */
	v->unstable = !(fabs(v->fb2) < 1.0 && fabs(v->fb1) < 1.0 - v->fb2);
	v->fy_nan |= v->unstable;
}

/* Frames or a step at another rate, to the nearest */
static int64_t at_rate(int64_t x, unsigned from, unsigned to)
{
	return (x * to + from / 2) / from;
}

void bass_voice_new_rate(const struct bass_engine *en, struct bass_voice *v, unsigned was)
{
	int64_t step;
	int k;

	if (!v->on)
		return;
	/* a higher rate takes smaller steps */
	step = MIN(at_rate(v->step < 0 ? -(int64_t)v->step : v->step, en->rate, was), 0x7FFFFFFF);
	v->step = (int32_t)(v->step < 0 ? -step : step);
	if (v->ramp_left > 0) {
		const int len = MAX((int)at_rate(v->ramp_left, was, en->rate), 1);

		for (k = 0; k < 2; k++)
			v->inc[k] = (int32_t)((uint32_t)v->inc[k] * (uint32_t)v->ramp_left) / len;
		v->ramp_left = v->inc[0] || v->inc[1] ? len : 0;
	}
	if (v->filter)
		filter_coefficients(en, v);
}

static void filter_update(struct bass_engine *en, struct bass_chan *ch, int env_value)
{
	struct bass_voice *v = &ch->v;
	const int ext = (en->flags & BASS_FMT_EXTFILTER) != 0;
	int cutoff = ch->cutoff;
	uint32_t key;

	if (env_value != NO_FILTER_ENV) {
		/* An envelope under 1.x doesn't run on in another instrument's points, so this takes an MO3 whose
		 * file has a point below 0 */
		if (en->b & BASS_B_FILTER_1X && env_value < 0)
			return;
		cutoff = cutoff * env_value / 2049;
		if (en->b & BASS_B_FILTER_1X && cutoff == 127)
			cutoff = 126;
	}
	if (cutoff >= 127 && ch->resonance == 0) {
		v->filter = 0;
		return;
	}
	v->highpass = ch->filter_mode == 1 && !(en->b & BASS_B_FILTER_1X);
	/* most ticks leave the filter where it was */
	key = 1u | (uint32_t)ext << 1 | ((en->b & BASS_B_FILTER_1X) ? 4u : 0u) | (uint32_t)v->highpass << 3
		| (uint32_t)(ch->resonance & 0xFF) << 4 | (uint32_t)cutoff << 12;
	if (key == v->fkey && en->rate == v->frate) {
		v->filter = 1;
		return;
	}
	v->fkey = key;
	filter_coefficients(en, v);
	v->filter = 1;
}

/* ------------------------------------------------------------------------ */
/* per tick: volume, pan, frequency */

static int waveform(struct bass_engine *en, int wave, int pos, int itnew, int it, int tremolo)
{
	const int u = pos & 127;
	int w;

	switch (wave & 3) {
	default:
	case 0:
		w = bass_sine_table[u];
		break;
	case 1:
		w = itnew ? 256 - 2 * u : 2 * u;
		if (pos >= 128)
			w = 256 - w;
		break;
	case 2:
		w = (it && pos >= 128) ? 0 : 256;
		break;
	case 3:
		w = bass_rand(en) % (tremolo ? 256 : 257);
		break;
	}
	return (pos >= 128) ? -w : w;
}

/* waveform 3 picks sine, ramp or square when the command runs */
static int pick_wave(struct bass_engine *en, int x)
{
	if ((x & 3) == 3)
		return (bass_rand(en) % 3) | (x & 4);
	return x;
}

/* IT sample autovibrato, once per tick in the channel's own pass: it runs
 * whether or not the voice still sounds, and with the random waveform it
 * draws every time */
static void it_autovibrato(struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_sample_info *si = ch->si;
	const int u = ch->av_pos & 127, first = ch->av_pos < 128;
	int w, v;

	if (!si)
		return;
	switch (si->vib_type & 3) {
	default: case 0: w = bass_sine_table[u]; break;
	case 1: w = first ? -2 * u : -(256 - 2 * u); break;
	case 2: w = first ? 256 : 0; break;
	case 3: w = bass_rand(en) % 257; break;
	}
	/* the depth from before this tick, so a note's first tick gives 0 */
	v = (ch->av_acc * w) >> 16;
	ch->av_ofs = first ? -v : v;
	ch->av_acc += si->vib_sweep;
	if (ch->av_acc > si->vib_depth * 256)
		ch->av_acc = si->vib_depth * 256;
	ch->av_pos = (ch->av_pos + si->vib_rate) & 255;
}

/* The global volume an XM's channel plays at (hear_level). One that's let
 * go and still sounds has the one that all of the tick's cells have left. */
static int heard_global_volume(const struct bass_engine *en, struct bass_chan *ch)
{
	if (!ch->keyon)
		ch->gvol = en->gvol;
	return ch->gvol;
}

/* A tick of an XM's autovibrato: its period offset, before the step */
static int xm_autovibrato(struct bass_chan *ch)
{
	const struct bass_instrument *av = ch->av_ip;
	const int u = ch->av_pos & 127, first = ch->av_pos < 128;
	int w, d;

	if (!av || !av->vib_depth || !av->vib_rate)
		return 0;
	switch (av->vib_type & 3) {
	default: case 0: w = bass_sine_table[u]; break;
	case 1: w = 256; break;
	case 2: w = first ? -2 * u : -(256 - 2 * u); break;
	case 3: w = first ? 2 * u : 256 - 2 * u; break;
	}
	d = av->vib_depth * w >> 8;
	if (ch->av_sweep > 0) {
		ch->av_sweep--;
		d = (av->vib_sweep - ch->av_sweep) * d / av->vib_sweep;
	}
	ch->av_pos = (ch->av_pos + av->vib_rate) & 255;
	return first ? -d : d;
}

/* What a tick of the fade takes. An XM channel keeps the rate of the instrument
 * that started last when a note without a number brings in another one. */
static int32_t fade_rate(const struct bass_engine *en, const struct bass_chan *ch)
{
	const struct bass_instrument *ip = is_xm(en) || ch->fade_ip ? ch->fade_ip : ch->voice_ip;

	return ip ? (int32_t)ip->fadeout : 0;
}

/* The parts of an E9x's restart that count from the next tick on */
static void restart_late(const struct bass_engine *en, struct bass_chan *ch)
{
	ch->restart_late = 0;
	restart_autovibrato(ch);
	ch->fade = bass_full_fade(en);
}

/* A tick of an XM channel whose sample is over: the envelopes, the fade and the
 * autovibrato go on for the next note without a number. After a note that found
 * nothing to play only the autovibrato does. */
void bass_voice_silent(struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_instrument *ip = ch->ip;

	if (ip && !ch->failed) {
		if (ch->fading && ch->ins_started)
			ch->heard_fade = ch->fade = MAX(ch->fade - fade_rate(en, ch), 0);
		if ((ip->env[0].flags & BASS_ENV_ON) && ch->vol_env_started)
			ch->env_level = xm_env_volume(&ch->env[0], &ip->env[0], ch->keyon);
		if ((ip->env[1].flags & BASS_ENV_ON) && ch->ins_started)
			xm_env_pan(&ch->env[1], &ip->env[1], ch->keyon);
	}
	xm_autovibrato(ch);
	if (ch->restart_late)
		restart_late(en, ch);
}

/* Whether a note goes on with its pitch past the top. It does on its first tick, and when a Qxy or
 * E9x starts the sample again. In an IT 2.x then leaves it alone until a cell with something in it.
 * In a MOD or MTM a note that has no period of its own stays silent, unless a slide started it. */
static int goes_on_past_top(const struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_cell *c = &ch->cell;

	if (!is_it(en))
		return ch->new_note && (is_s3m(en) || ch->from_zero
			|| note_period(en, play_note_number(en, ch, ch->note), ch) >= 1);
	if (ch->new_note)
		ch->past_top = 1;
	else if ((en->b & BASS_B_EFFECTS_1X) || ((c->note || c->instr || c->ncmd) && ch->wait_tick != en->ticks))
		ch->past_top = 0;
	return ch->past_top;
}

void bass_voice_update(struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_instrument *ip = ch->ip;
	const int xm = is_xm(en), it = is_it(en), waits = xm && !ch->ins_started;
	uint32_t gvol = (uint32_t)en->gvol;
	int vol, vv, pan, period, e, sep_surround = 0, filter_env = NO_FILTER_ENV;

	if (!ch->v.on)
		return;

	/* volume */
	if (xm)
		gvol = (uint32_t)heard_global_volume(en, ch);
	if (ch->fading && ip && ins_mode(en) && !waits) {
		ch->fade -= fade_rate(en, ch);
		if (ch->fade <= 0) {
			/* IT: this tick ramps down to 0 like any other volume
			 * change, and the voice stops silently when the next tick
			 * starts */
			ch->fade = 0;
			if (it)
				ch->stop_next = 1;
		}
	}
	if (ch->fading)
		ch->heard_fade = ch->fade;
	vol = ch->vol + ch->trem_ofs;
	/* an MTM's sample volume can be above 64, until something works one out */
	if (!is_mtm(en) || ch->trem_set)
		vol = CLAMP(vol, 0, 64);
	if (it) {
		uint32_t u = gvol * (uint32_t)vol * (uint32_t)ch->fade;
		u = (uint32_t)ch->chvol * (uint32_t)ch->sgv * (u >> 9);
		/* one that doesn't fit in 31 bits is negative in 1.x, and plays upside down */
		if ((en->b & BASS_B_EFFECTS_1X) && u > 0x7FFFFFFFu)
			vv = -(int)((0u - u + 131071u) >> 17);
		else
			vv = (int)(u >> 17);
	} else {
		vv = (int)((gvol * (uint32_t)vol * (uint32_t)(xm ? ch->heard_fade : ch->fade)) >> 13);
	}
	if (ip && ins_mode(en) && bass_env_on(en, ch, 0) && ch->env_off[0]) {
		if (ch->env_off[0] == ENV_STOPPED)
			vv = (ch->env[0].value >> 16) * vv >> 6;
	} else if (ip && ins_mode(en) && bass_env_on(en, ch, 0)) {
		const int runs = !waits || ch->vol_env_started, ended = ch->env[0].ended;

		e = runs ? (xm ? xm_env_volume(&ch->env[0], &ip->env[0], ch->keyon)
			: env_tick_it(&ch->env[0], &ip->env[0], ch->keyon, 1)) : 0;
		vv = e * vv >> 6;
		if (runs)
			ch->env_level = e;
		if (it && ch->env[0].ended && !ended) {
			ch->fading = 1;
			/* a last value of 0 stops the voice with the 220-frame
			 * fade from where the last tick left it */
			if (ip->env[0].y[ip->env[0].nodes - 1] == 0) {
				bass_voice_stop(en, ch, 1);
				return;
			}
		}
	} else if (xm) {
		/* a note without a number can bring in an instrument with no volume
		 * envelope: the level the last one had stays for now */
		vv = ch->env_level * vv >> 6;
	}
	ch->vv = vv;

	/* pan */
	pan = ch->pan;
	if (ip && ins_mode(en) && bass_env_on(en, ch, 1) && ch->env_off[1] != ENV_NEVER_RAN) {
		const int pe = waits ? 0 : ch->env_off[1] ? ch->env[1].value >> 16
			: xm ? xm_env_pan(&ch->env[1], &ip->env[1], ch->keyon)
			: env_tick_it(&ch->env[1], &ip->env[1], ch->keyon, 0);
		pan += ((128 - abs(pan - 128)) * (pe - 32)) >> 5;
	}
	if (it) {
		if (ch->panbr_on && (!(en->b & BASS_B_EFFECTS_1X) || (en->flags & BASS_FMT_INSTRUMENTS)))
			pan += ch->panbr_ofs;
		if (en->flags & BASS_FMT_INSTRUMENTS)
			pan += ch->ppan;
		pan = CLAMP(pan, 0, 255);
		/* separation 0..255; above 128 the result can leave 0..255. A
		 * negative one plays as surround. Past 255 BASS reads beyond its
		 * pan table, which can't be reproduced, so it's clamped. */
		pan = en->separation * (pan - 128) / 128 + 128;
		if (pan < 0)
			sep_surround = 1;
	}
	pan = CLAMP(pan, 0, 255);
	ch->final_pan = pan;

	/* frequency */
	period = ch->period + ch->vib_ofs + ch->arp_ofs;
	if (ip && ins_mode(en) && bass_env_on(en, ch, 2) && ch->env_off[2] == ENV_NEVER_RAN) {
		if (ch->env[2].filter)
			filter_env = 2048;
	} else if (ip && ins_mode(en) && bass_env_on(en, ch, 2)) {
		const int pe = ch->env_off[2] ? ch->env[2].value >> 16 : xm ? xm_env_pitch(&ch->env[2], &ip->env[2], ch->keyon)
			: env_tick_it(&ch->env[2], &ip->env[2], ch->keyon, 0);
		if (ch->env[2].filter) {
			filter_env = pe;
		} else if (en->flags & BASS_FMT_LINEAR) {
			period -= pe - 1024;
		} else {
			period = to_i32((double)period * penv_factor(en, ch, pe));
		}
	}

	/* autovibrato: XM's runs here, IT's in the channel's pass of the tick
	 * (it_autovibrato), which background voices keep the last offset of */
	if (xm) {
		period += xm_autovibrato(ch);
	} else if (it && ch->av_ofs) {
		const int d = ch->av_ofs;
		if (en->flags & BASS_FMT_LINEAR) {
			period += d;
		} else {
			const double f = (double)bits_float(en->pow_bits[MIN(abs(d), 768)]);
			period = to_i32((d > 0) ? period * f : period / f);
		}
	}

	if (ch->restart_late)
		restart_late(en, ch);

	if (is_s3m(en) && (en->flags & BASS_FMT_AMIGALIMITS)) {
		/* Only what sounds is limited. 2.x leaves it alone on an empty cell, and 1.x
		 * past the end of an MO3's track. */
		if (((en->b & BASS_B_EFFECTS_1X) && !ch->cell.past_track) || ch->cell.note || ch->cell.instr || ch->cell.ncmd)
			period = CLAMP(period, 453, 3424);
		else
			period = MAX(period, 1);
	}
	if (period >= 1)
		ch->from_zero = 0;
	else if (!xm && !(en->flags & BASS_FMT_LINEAR) && goes_on_past_top(en, ch))
		period = 1;
	ch->freq = period_freq(en, period, ch->si ? tune_word(en, ch) : 0);
	if (!(en->flags & BASS_FMT_LINEAR) && (en->flags & BASS_FMT_NOTXM) && period < 1
	    && !(en->flags & BASS_FMT_MODPLUG)) {
		bass_voice_stop(en, ch, 1);
		return;
	}
	/* a note that has just ended fades out with the filter it had */
	if (filter_env != NO_FILTER_ENV)
		filter_update(en, ch, filter_env);

	/* side volume targets and the step, with the ramp */
	{
		struct bass_voice *v = &ch->v;
		/* an S3M's global volume can be up to 255, and then these wrap at 32 bits */
		const uint32_t vl = (uint32_t)en->multiplier * (uint32_t)vv;
		int32_t tgt[2];
		const int r = en->pantab[pan];
		int len, k;

		/* a negative pan (the redrawn random pan, or one separation
		 * pushed below 0) plays as surround */
		v->surround = ch->surround || ch->pan < 0 || sep_surround;
		if (v->surround || en->chans == 1) {
			/* mono output gives every voice a surround voice's left side */
			tgt[0] = (int32_t)(vl * 128u);
			tgt[1] = 0;
		} else {
			tgt[0] = (int32_t)(vl * (uint32_t)(255 - r));
			tgt[1] = (int32_t)(vl * (uint32_t)r);
		}
		k = freq_step(ch->freq, en->rate);
		v->step = (v->step < 0) ? -k : k;

		if (!(en->b & (BASS_B_RAMP | BASS_B_RAMPS))) {
			v->cur[0] = tgt[0];
			v->cur[1] = tgt[1];
			v->ramp_left = 0;
		} else {
			if (ch->new_note) {
				v->cur[0] = v->cur[1] = 0;
				if (en->b & BASS_B_RAMPS) {
					const int h = bass_smp_get(v->smp, 0, MIN(v->pos, v->smp->length)) >> 8;
					len = (int)(((uint32_t)abs(h) * en->rate) >> 14) + 1;
				} else {
					len = RAMP_FRAMES(en->rate);
				}
			} else if (ch->short_ramp || !(en->b & BASS_B_SLIDE_TICK_RAMP)) {
				len = RAMP_FRAMES(en->rate);
			} else {
				len = en->tempo ? (int)(en->rate * 125 / (en->tempo * 50)) : 0;
			}
			if (len < 1)
				len = 1;
			v->inc[0] = wrap_sub(tgt[0], v->cur[0]) / len;
			v->inc[1] = wrap_sub(tgt[1], v->cur[1]) / len;
			v->ramp_left = (v->inc[0] || v->inc[1]) ? len : 0;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* effects */

/* Dxy: returns the change on this tick */
static int it_slide(struct bass_engine *en, int param, int tick)
{
	const int hi = param >> 4, lo = param & 15;
	const int fast = (en->flags & BASS_FMT_FASTSLIDES) != 0;

	if (lo == 15 && hi)
		return tick ? 0 : hi;
	if (hi == 15 && lo)
		return tick ? 0 : -lo;
	if (param == 0x0F)
		return -15;
	if (param == 0xF0)
		return 15;
	if (!hi)
		return (tick || fast) ? -lo : 0;
	if (!lo)
		return (tick || fast) ? hi : 0;
	/* 2.x takes an S3M's two digits as a slide down */
	if (is_s3m(en) && !(en->b & BASS_B_EFFECTS_1X))
		return (tick || fast) ? -lo : 0;
	return 0;
}

/* Wxy and an IT's Nxy. Unlike Dxy's, their 0F and F0 are ordinary slides, and two
 * other digits do nothing. WFF goes down, and NFF up. */
static int global_slide(const struct bass_engine *en, int param, int tick, int ff)
{
	const int hi = param >> 4, lo = param & 15;

	if (param == 0xFF)
		return tick ? 0 : ff;
	if (hi && lo)
		return tick ? 0 : hi == 15 ? -lo : lo == 15 ? hi : 0;
	return tick || (en->flags & BASS_FMT_FASTSLIDES) ? hi - lo : 0;
}

/* The period nearest to this one that a note has. Of two as near it's the
 * lower note's. BASS looks from note 0 up until a note is no nearer than the one
 * before. In a MOD that's as far as two neighbors with the same period, near the top. */
static int nearest_note(const struct bass_engine *en, const struct bass_chan *ch, int period)
{
	int n, best = note_period(en, 0, ch);

	for (n = 1; n < 120 || is_mod(en); n++) {
		const int p = note_period(en, n, ch);

		if (abs(p - period) < abs(best - period))
			best = p;
		else if (is_mod(en))
			break;
	}
	return best;
}

/* A slide's target. The slide keeps the direction it has now,
 * wherever the pitch goes before it gets there. */
static void set_target(struct bass_chan *ch, int period)
{
	ch->target = period;
	ch->slide_dir = (period > ch->period) - (period < ch->period);
}

/* The same in an S3M or IT, where a slide to a note without a period leaves the pitch */
static void set_note_target(struct bass_chan *ch, int period)
{
	set_target(ch, period ? period : ch->period);
}

/* One step of a slide to the target, in the direction it has. A pitch that's past
 * the target jumps onto it, and one that comes down to it turns the slide up. */
static int slide_step(struct bass_chan *ch, int from, int speed)
{
	const int to = from + ch->slide_dir * speed;

	if (ch->slide_dir < 0 ? to > ch->target : to <= ch->target)
		return to;
	ch->slide_dir = 1;
	return ch->target;
}

static void porta_to(const struct bass_engine *en, struct bass_chan *ch, int speed)
{
	if (!ch->slide_dir)
		return;
	if (ch->glissando) {
		/* glissando slides a position of its own */
		if (ch->period != ch->target) {
			ch->gliss_pos = slide_step(ch, ch->gliss_pos, speed);
			/* an XM's ends on the target itself, which another sample's tuning can
			 * have put between two notes */
			ch->period = is_xm(en) && ch->gliss_pos == ch->target ? ch->target
				: nearest_note(en, ch, ch->gliss_pos);
		}
		return;
	}
	ch->period = slide_step(ch, ch->period, speed);
	/* a plain slide moves glissando's position only when it arrives */
	if (ch->period == ch->target)
		ch->gliss_pos = ch->period;
}

/* BASS 1.x IT vibrato: the offset comes in steps of 16 period units
 * (before the >> 2). Every tick that computes an offset stores it in the
 * channel, and nothing else writes that value: rows without vibrato, tone
 * portamento and new notes leave it as it is. With old effects, tick 0 of
 * a row that isn't a repeat computes nothing and plays the stored offset,
 * however many rows back the last vibrato tick was. */
static void do_vibrato_1x(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	const int itnew = (en->flags & BASS_FMT_ITNEW) != 0;
	int u;

	if (!itnew && !tick && first) {
		ch->vib_ofs = ch->vib_store;
		return;
	}
	ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	u = ch->vib_depth * abs(waveform(en, ch->vib_wave, ch->vib_pos, itnew, 1, 0));
	u = ((itnew ? u >> 6 : u >> 5) + 1) & ~15;
	if (itnew)
		u = (ch->vib_pos < 128) ? -u : u;
	else
		u = (ch->vib_pos >= 128) ? -u : u;
	ch->vib_ofs = ch->vib_store = u >> 2;
}

static void do_vibrato(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	const int it = is_it(en);
	const int itnew = it && (en->flags & BASS_FMT_ITNEW);
	int w, v;

	if (it && (en->b & BASS_B_VIBRATO_1X)) {
		do_vibrato_1x(en, ch, tick, first);
		return;
	}
	if (itnew) {
		ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	} else if (it) {
		if (tick)
			ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	} else if (!tick) {
		/* the last offset a vibrato worked out, however many rows back */
		ch->vib_ofs = ch->vib_store;
		return;
	}
	w = waveform(en, ch->vib_wave, ch->vib_pos, itnew, it, 0);
	if (w < 0) {
		w = -w;
		v = itnew ? -((ch->vib_depth * w) >> 6) : (ch->vib_depth * w) >> 5;
		v = -v;
	} else {
		v = itnew ? -((ch->vib_depth * w) >> 6) : (ch->vib_depth * w) >> 5;
	}
	ch->vib_ofs = v >> 2;
	if (!it) {
		ch->vib_store = ch->vib_ofs;
		ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	}
}

/* What takes away the offset that a Bx left on an XM's channel */
static void end_vc_vibrato(struct bass_chan *ch)
{
	if (ch->vc_vib)
		ch->vc_vib = ch->vib_ofs = 0;
}

/* An XM volume column's Bx. moving is the tick for slides, as in channel_effects. */
static void vc_vibrato(struct bass_engine *en, struct bass_chan *ch, int p, int tick, int moving)
{
	if (!tick && p)
		ch->vib_depth = 4 * p;
	ch->vc_vib = is_xm(en);
	do_vibrato(en, ch, moving, 1);
}

/* A tick of an XM volume column's volume or pan slide: up or right by the high
 * digit, or down or left by the low one */
static void vc_slide(struct bass_chan *ch, int p)
{
	if (!p)
		return;
	ch->vol = CLAMP(ch->vol + ((p >> 4) ? (p >> 4) : -(p & 15)), 0, 64);
	volume_set(ch);
}

static void xm_pan_slide(struct bass_chan *ch, int p)
{
	ch->pan = CLAMP(ch->pan + ((p >> 4) ? (p >> 4) : -(p & 15)), 0, 255);
}

static void do_tremolo(struct bass_engine *en, struct bass_chan *ch, int tick)
{
	const int it = is_it(en);
	const int itnew = it && (en->flags & BASS_FMT_ITNEW);
	int w, v;

	if (!tick && !itnew)
		return;
	w = waveform(en, ch->trem_wave, ch->trem_pos, 0, 0, 1);
	v = (ch->trem_depth * abs(w)) >> ((it || is_s3m(en)) ? 7 : 6);
	ch->trem_ofs = (w < 0) ? -v : v;
	ch->trem_set = ch->vol_set = 1;
	ch->trem_tick = en->ticks;
	ch->trem_pos = (ch->trem_pos + ch->trem_speed) & 255;
}

/* A parameter whose digits are remembered on their own: a 0 leaves the old one */
static int keep_digits(int was, int p)
{
	return (p >> 4 ? p & 0xF0 : was & 0xF0) | (p & 15 ? p & 15 : was & 15);
}

static void retrig_volume(struct bass_chan *ch, int x)
{
	int v = ch->vol;
	switch (x) {
	case 1: v -= 1; break; case 2: v -= 2; break; case 3: v -= 4; break; case 4: v -= 8; break;
	case 5: v -= 16; break; case 6: v = v * 2 / 3; break; case 7: v = v / 2; break;
	case 9: v += 1; break; case 10: v += 2; break; case 11: v += 4; break; case 12: v += 8; break;
	case 13: v += 16; break; case 14: v = v * 3 / 2; break; case 15: v = v * 2; break;
	}
	ch->vol = CLAMP(v, 0, 64);
}

static void no_sample(struct bass_engine *en, struct bass_chan *ch, int with_instr, int smpnum);
static void restart_vibrato(struct bass_chan *ch);
static void restart_tremolo(struct bass_chan *ch);

/* An XM's E9x or Rxy plays the note that started last again, with the instrument
 * the channel named last and at the note's own pitch. Before the first note that's
 * C-0. The instrument comes into use, but starts nothing here. Returns 0 when it
 * has nothing to play: then a sounding channel is silent as after a note that found
 * nothing. Returns -1 for a note past the top, which leaves the channel as it is. */
static int xm_retrigger(struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_instrument *ip = instrument_of(en, ch->ins);
	const int before = !ch->si && !ch->failed;
	int note, s = map_note(en, ch->ins, ch->start_note, &note);

	end_vc_vibrato(ch);
	if (out_of_range(en, sample_info(en, s), note, 0)) {
		/* the next one plays C-0, unless the cell has the note or the channel has one it didn't play */
		if (!ch->cell.note && !ch->no_note)
			ch->start_note = 0;
		return -1;
	}
	/* A note from outside the song that named a sample leaves the channel without an
	 * instrument, and so does an edit that removes it. The sample plays again then. */
	if (!ch->ins) {
		ip = ch->ip;
		s = ch->smpnum;
		note = ch->note;
	}
	if (!sample_info(en, s) || s > en->nsmp || !en->smp[s].data) {
		if (before)
			return 0;
		no_sample(en, ch, 0, s);
		if (ip)
			ch->ip = ip;
		else
			ch->av_ip = NULL;
		return 0;
	}
	fade_out(en, ch, ip && ip->mute);
	if (before)
		ch->id = en->live ? en->live->id : 0;
	/* an E5x tuned only the note */
	ch->e5_on = 0;
	/* another instrument doesn't play at the last envelope's level */
	if (ip != ch->ip && !(en->rebound && ip && ch->ip && instrument_number(en, ch->ip, ch->ip_was) == ch->ins))
		ch->env_level = 64;
	ch->ip = ip;
	ch->smpnum = s;
	ch->si = sample_info(en, s);
	ch->sgv = ch->si->global_volume;
	ch->last_note = ch->start_note;
	ch->note = note;
	ch->period = note_period(en, play_note_number(en, ch, note), ch);
	if (ip && ip->mute) {
		carry_on(ch);
	} else {
		start_voice(en, ch, s, 0);
		ch->voice_ip = ch->ip;
		ch->voice_ins = ch->ins;
		mark_played(en, ch);
	}
	ch->has_sample = 1;
	ch->failed = 0;
	ch->gliss_pos = ch->period;
	return 1;
}

static int retrigger(struct bass_engine *en, struct bass_chan *ch)
{
	if (is_xm(en))
		return xm_retrigger(en, ch);
	if (!ch->smpnum || ch->failed)
		return 0;
	fade_ahead(en, ch);
	start_voice(en, ch, ch->smpnum, 0);
	return 1;
}

/* In a MOD or MTM, an E9x makes the number that the channel named last its sample, and one that
 * starts the sounding sample again does so too. A MOD's next slide to a note of another number
 * then starts that one. Before the first note the channel gets the sample in silence, at period 0. */
static void take_named_sample(const struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_sample_info *si = sample_info(en, ch->ins);

	if (!si || is_xm(en) || !is_ft(en))
		return;
	if (ch->has_sample) {
		if (is_mod(en))
			ch->slid_smp = ch->ins;
		return;
	}
	if (!ch->failed)
		ch->period = ch->gliss_pos = 0;
	ch->has_sample = ch->failed = 1;
	ch->smpnum = ch->slid_smp = ch->ins;
	if (is_mtm(en) || sample_plays(en, ch->ins))
		ch->si = si;
}

/* S9F turns a voice that plays forward. One at the very start of its sample, which is where a note beside
 * it is, goes to just before the loop, or without one to the sample's end. */
static void play_backward(struct bass_voice *v)
{
	if (v->step < 0)
		return;
	if (!v->pos && !v->frac) {
		v->pos = (v->lmode ? v->lstart : v->smp->length) - 1;
		v->frac = 32767;
	}
	/* only the sign counts, and a note's step isn't worked out yet */
	v->step = v->step ? -v->step : -1;
}

/* One command of a cell, on one tick; tick 0 is the row's first */
static void run_command(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int cmd, int p,
	int tick, int first)
{
	const int it = is_it(en), xm = is_xm(en), ft = is_ft(en);
	const uint32_t fl = en->flags;
	/* the tick for the vibrato and tremolo, and for slides: when a row repeats, its
	 * tick 0 is one of them, but for the slides of an IT */
	const int swinging = tick ? tick : !first, moving = it ? tick : swinging;
	/* An S3M's or IT's parameters are remembered on every tick. Beside a volume column that
	 * shares a memory with the effect, each has its own back. */
	const int reads = !tick || !ft;
	/* and in an XM, MOD or MTM the commands that slide, and the tremolo, only store theirs
	 * when they act, which at speed 1 is never unless the row repeats */
	const int stores = ft ? swinging : reads;

	switch (cmd) {
	case BC_VOLUME:
		if (!tick && first) {
			ch->vol = MIN(p, 64);
			ch->short_ramp = 1;
			volume_set(ch);
		}
		break;
	case BC_PAN:
		if (!tick && first && !(fl & BASS_FMT_PT)) {
			ch->pan = ch->chpan = p;
			ch->surround = 0;
		}
		break;
	case BC_SURROUND:
		if (!tick && first)
			ch->surround = 1;
		break;
	case BC_VCSLIDE: {
		const int kind = p / 10;
		int amt = p % 10;
		if (amt)
			ch->mem_vc = amt;
		else
			amt = ch->mem_vc;
		/* when a row repeats, or at an S6x's second tick 0, the fine ones do nothing
		 * and the others slide on tick 0 too */
		if (kind < 2 ? tick || ch->again : !tick && !ch->again) {
			/* but the others end a held volume there */
			if (kind >= 2)
				volume_set(ch);
			break;
		}
		if (kind == 0 || kind == 2)
			ch->vol += amt;
		else if (kind == 1 || kind == 3)
			ch->vol -= amt;
		ch->vol = CLAMP(ch->vol, 0, 64);
		volume_set(ch);
		break;
	}
	case BC_VCPORTADOWN:
	case BC_VCPORTAUP:
		if (reads && p)
			ch->mem_ef = 4 * p;
		if (tick)
			ch->period += (cmd == BC_VCPORTADOWN ? 4 : -4) * ch->mem_ef;
		break;
	case BC_TONEPORTA:
		if (reads && p) {
			if (fl & BASS_FMT_GXXSHARES)
				ch->mem_ef = p;
			else
				ch->mem_g = p;
		}
		end_vc_vibrato(ch);
		/* an S3M's or IT's waits on tick 0 while an SDx holds the note back */
		if (moving && (ft || !ch->gxx_waits)) {
			porta_to(en, ch, 4 * ((fl & BASS_FMT_GXXSHARES) ? ch->mem_ef : ch->mem_g));
		}
		break;
	case BC_VIBRATO:
	case BC_FINEVIBRATO:
		if (reads) {
			if (p >> 4)
				ch->vib_speed = 4 * (p >> 4);
			if (p & 15)
				ch->vib_depth = (cmd == BC_FINEVIBRATO) ? (p & 15) : 4 * (p & 15);
		}
		ch->vc_vib = 0;
		do_vibrato(en, ch, swinging, first);
		break;
	case BC_XMVCVIBSPEED:
		if (!tick && p)
			ch->vib_speed = 4 * p;
		break;
	case BC_XMVCVIBDEPTH:
		vc_vibrato(en, ch, p, tick, moving);
		break;
	case BC_TONEPORTAVOL:
		end_vc_vibrato(ch);
		if (moving)
			porta_to(en, ch, 4 * ch->mem_g);
		goto xm_volslide;
	case BC_VIBRATOVOL:
		ch->vc_vib = 0;
		do_vibrato(en, ch, swinging, first);
		if (reads && p)
			ch->mem_a = p;
		goto xm_volslide;
	case BC_XMVOLSLIDE:
	xm_volslide:
		if (stores && p)
			ch->mem_a = p;
		if (tick || !first) {
			const int m = ch->mem_a;
			if (m >> 4)
				ch->vol += m >> 4;
			else
				ch->vol -= m & 15;
			ch->vol = CLAMP(ch->vol, 0, 64);
			volume_set(ch);
		}
		break;
	case BC_TREMOLO:
		if (stores) {
			if (p >> 4) ch->trem_speed = 4 * (p >> 4);
			if (p & 15) ch->trem_depth = p & 15;
		}
		ch->trem_here = 1;
		do_tremolo(en, ch, swinging);
		break;
	case BC_VOLSLIDE: {
		int d;
		if (reads && p)
			ch->mem_d = p;
		d = it_slide(en, ch->mem_d, tick);
		if (d)
			ch->vol = CLAMP(ch->vol + d, 0, 64);
		/* an S3M's works the volume out on every tick */
		volume_set(ch);
		break;
	}
	case BC_CHANVOLSLIDE: {
		int d;
		if (reads && p)
			ch->mem_n = p;
		volume_set(ch);
		d = global_slide(en, ch->mem_n, tick, 15);
		ch->chvol = CLAMP(ch->chvol + d, 0, 64);
		break;
	}
	case BC_GLOBALSLIDE: {
		int d;
		/* one for all channels, and each with a value has its own back on every tick */
		if (p)
			en->mem_w = p;
		d = global_slide(en, en->mem_w, tick, -15);
		en->volumes_until = ch->num;
		if (!en->live)
			en->gvol = CLAMP(en->gvol + d, 0, 128);
		break;
	}
	case BC_XMGLOBALSLIDE:
		if (moving && !en->live) {
			const int m = p ? p : en->mem_w;

			en->mem_w = m;
			en->gvol += (m >> 4) ? (m >> 4) : -(m & 15);
			en->gvol = CLAMP(en->gvol, 0, 64);
		}
		break;
	case BC_PORTADOWNIT:
	case BC_PORTAUPIT: {
		const int dir = (cmd == BC_PORTADOWNIT) ? 1 : -1;
		int m;
		if (reads && p)
			ch->mem_ef = p;
		m = ch->mem_ef;
		if (m >= 0xF0) {
			if (!tick)
				ch->period += dir * 4 * (m & 15);
		} else if (m >= 0xE0) {
			if (!tick)
				ch->period += dir * (m & 15);
		} else if (tick) {
			ch->period += dir * 4 * m;
		}
		break;
	}
	case BC_PORTAUP:
	case BC_PORTADOWN: {
		int *mem = (cmd == BC_PORTAUP) ? &ch->mem_1 : &ch->mem_2;
		end_vc_vibrato(ch);
		if (stores && p)
			*mem = p;
		if (tick || !first)
			ch->period += ((cmd == BC_PORTAUP) ? -4 : 4) * *mem;
		break;
	}
	case BC_XFINEUP:
	case BC_XFINEDOWN: {
		int *mem = (cmd == BC_XFINEUP) ? &ch->mem_x1 : &ch->mem_x2;
		if (!tick) {
			end_vc_vibrato(ch);
			if (p & 15)
				*mem = p & 15;
			ch->period += ((cmd == BC_XFINEUP) ? -1 : 1) * *mem;
		}
		break;
	}
	case BC_ARPEGGIO: {
		int k, x, y, plays_step;
		/* every tick of the row but tick 0 ramps short, J00 too. In an IT the
		 * tick 0 of a repeat does as well. */
		if ((tick || (it && !first)) && !ch->no_sample)
			ch->short_ramp = 1;
		if (it || is_s3m(en)) {
			if (reads && p)
				ch->mem_j = p;
			p = ch->mem_j;
		}
		if (!p || ch->no_sample)
			break;
		if (tick)
			end_vc_vibrato(ch);
		x = p >> 4;
		y = p & 15;
		/* an XM's steps count down to the row's end, but its first tick
		 * plays the note */
		k = xm && tick ? (en->speed - tick) % 3 : tick % 3;
		if (k < 0)
			k += 3;
		/* the ticks below 0 of an S6x play the first step */
		if (tick < 0)
			k = 0;
		plays_step = k != 0;
		k = (k == 0) ? 0 : (k == 1) ? x : y;
		if (fl & BASS_FMT_LINEAR) {
			ch->arp_ofs = -64 * k;
			/* An XM's x and y go no higher than about C-8, so from a note above that
			 * they go down. */
			if (xm && plays_step)
				ch->arp_ofs = MAX(ch->arp_ofs, (k ? 3076 : 3120) - ch->period);
		} else {
			ch->arp_ofs = (int)((double)ch->period * arp_factor(en, k)) - ch->period;
			/* 2.0's factor for an octave is a little under a half */
			if (k == 12 && !(en->b & BASS_B_PITCH_1X))
				ch->arp_ofs = (ch->period - 1) / 2 - ch->period;
		}
		break;
	}
	case BC_OFFSET:
		break; /* with the note */
	case BC_SPEED:
	case BC_TEMPO:
	case BC_XMSPEED:
	case BC_JUMP:
	case BC_BREAK:
		break; /* global, see row_globals() */
	case BC_GLOBALVOL:
		if (xm && !tick && first && !en->live)
			en->gvol = MIN(p, 64);
		/* once in the row, not again when it repeats */
		if (!ft && !tick && !ch->again) {
			en->volumes_until = ch->num;
			if (!en->live)
				en->gvol = MIN(p, it ? 128 : 64);
		}
		break;
	case BC_RETRIG: {
		int y;
		if (it && p)
			ch->mem_q = p;
		else if (!tick)
			ch->mem_q = keep_digits(ch->mem_q, p);
		y = ch->mem_q & 15;
		if (it) {
			if (!y)
				y = 1;
			/* The count only moves on Qxy rows, while the voice
			 * plays: a note starting on one sets it to y, and every
			 * other tick of a Qxy row counts down */
			if (ch->new_note) {
				ch->retrig = y;
			} else if (ch->v.on && --ch->retrig <= 0) {
				ch->retrig = y;
				retrig_volume(ch, ch->mem_q >> 4);
				volume_set(ch);
				retrigger(en, ch);
			}
		} else if (!tick ? !first : y && !(tick % y) && ch->v.on) {
			/* S3M: when a row repeats, tick 0 plays the sample again whatever y is, and
			 * also when the voice has stopped */
			retrig_volume(ch, ch->mem_q >> 4);
			volume_set(ch);
			retrigger(en, ch);
		}
		break;
	}
	case BC_XMRETRIG: {
		int y, k, others = 0;
		if (!tick)
			ch->mem_r = keep_digits(ch->mem_r, p);
		/* tick 0 counts only when the row has nothing else */
		for (k = 0; k < c->ncmd; k++)
			if (c->cmd[k][0] != BC_XMRETRIG)
				others = 1;
		if (!tick && others)
			break;
		/* compare, then count */
		y = ch->mem_r & 15;
		if (ch->retrig >= y) {
			ch->retrig = 0;
			/* it sets the volume with an x of 0 or 8 too */
			retrig_volume(ch, ch->mem_r >> 4);
			volume_set(ch);
			retrigger(en, ch);
			for (k = 0; k < c->ncmd; k++)
				if (c->cmd[k][0] == BC_VOLUME) {
					ch->vol = MIN(c->cmd[k][1], 64);
					volume_set(ch);
				}
		}
		ch->retrig++;
		break;
	}
	case BC_XMTREMOR:
	case BC_TREMOR:
		if (reads && p)
			ch->mem_i = p;
		/* The volume switches on and off, each for one tick more than its
		 * digit. A new parameter counts from the next switch. Tick 0 leaves
		 * the state alone and goes by it, except in an S3M or IT. */
		if (moving || !ft) {
			if (ch->tremor) {
				ch->tremor--;
			} else {
				ch->tremor_state = ch->tremor_state == TREMOR_OPEN ? TREMOR_CLOSED : TREMOR_OPEN;
				ch->tremor = ch->tremor_state == TREMOR_OPEN ? ch->mem_i >> 4 : ch->mem_i & 15;
				/* and in an IT with new effects just for its digit, but for a 0 */
				if (it && (fl & BASS_FMT_ITNEW) && ch->tremor)
					ch->tremor--;
			}
		}
		/* the silence holds as a tremolo's volume does, and takes its place */
		ch->trem_set = ch->tremor_state == TREMOR_CLOSED;
		ch->trem_ofs = ch->trem_set ? -64 : 0;
		ch->vol_set = 1;
		ch->short_ramp = 1;
		ch->trem_here = 1;
		ch->trem_tick = en->ticks;
		break;
	case BC_CHANVOL:
		/* an IT's acts once in the row, not again when SEx repeats it */
		if (!tick && !(it && ch->again)) {
			/* an IT's cells have none above 64, but an MO3's track can */
			ch->chvol = it ? p : MIN(p, 64);
			volume_set(ch);
		}
		break;
	case BC_PANSLIDE: {
		int hi, lo;
		if (reads && p)
			ch->mem_p = p;
		/* after surround it slides from one below far left, which an IT's pan already is */
		if (ch->surround)
			ch->pan = -1;
		hi = ch->mem_p >> 4;
		lo = ch->mem_p & 15;
		if (lo == 15 && hi) {
			if (!tick) ch->pan -= 4 * hi;
		} else if (hi == 15 && lo) {
			if (!tick) ch->pan += 4 * lo;
		} else if (!hi) {
			if (tick) ch->pan += 4 * lo;
		} else if (!lo) {
			if (tick) ch->pan -= 4 * hi;
		}
		ch->pan = ch->chpan = CLAMP(ch->pan, 0, 255);
		ch->surround = 0;
		break;
	}
	case BC_XMPANSLIDE:
	case BC_XMVCPANSLIDE:
		if (cmd == BC_XMPANSLIDE && stores && p)
			ch->mem_xp = p;
		if (cmd == BC_XMPANSLIDE)
			p = ch->mem_xp;
		if (moving)
			xm_pan_slide(ch, p);
		break;
	case BC_PANBRELLO:
		ch->panbr_on = 1;
		if (p >> 4) ch->panbr_speed = p >> 4;
		if (p & 15) ch->panbr_depth = p & 15;
		if ((ch->panbr_wave & 3) == 3) {
			/* the position byte counts ticks between draws, and the
			 * offset holds from one draw to the next */
			if (ch->panbr_pos >= ch->panbr_speed) {
				ch->panbr_ofs = (ch->panbr_depth * (bass_rand(en) % 513 - 256)) >> 5;
				ch->panbr_pos = 0;
			}
			ch->panbr_pos = (ch->panbr_pos + 1) & 255;
		} else {
			const int w = waveform(en, ch->panbr_wave, ch->panbr_pos, 0, 0, 0);
			const int v = (ch->panbr_depth * abs(w)) >> 5;
			ch->panbr_ofs = (w < 0) ? -v : v;
			ch->panbr_pos = (ch->panbr_pos + ch->panbr_speed) & 255;
		}
		break;
	case BC_KEYOFF:
		if (!tick)
			ch->keyoff_tick = p;
		/* An XM's K00 comes after the cell's note, number and volume column,
		 * and does nothing before the first note. No Kxx acts when the row
		 * repeats. */
		if (tick == ch->keyoff_tick && (!xm || first) && (tick || (xm && ch->si)))
			note_off(en, ch, 0, 0);
		break;
	case BC_ENVPOS:
		/* it leaves alone what an earlier instrument's envelope has come to */
		if (!tick && has_vol_env(ch)) {
			xm_env_seek(&ch->env[0], &ch->ip->env[0], p);
			ch->vol_env_started = 1;
		}
		break;
	case BC_XMVCSLIDE:
		if (moving)
			vc_slide(ch, p);
		break;
	case BC_XMVCFINE:
		/* beside EDx too, only on the row's first play */
		if (!tick && !ch->again && p) {
			ch->vol += (p >> 4) ? (p >> 4) : -(p & 15);
			ch->vol = CLAMP(ch->vol, 0, 64);
			volume_set(ch);
		}
		break;
	case BC_XMEXTRA: {
		const int x = p & 15;
		if (!tick && (p >> 4 == 1 || p >> 4 == 2))
			end_vc_vibrato(ch);
		switch (p >> 4) {
		case 1:
			if (!tick && (first || !xm)) {
				if (x) ch->mem_e1 = x;
				if (x || !(fl & BASS_FMT_PT)) ch->period -= 4 * ch->mem_e1;
			}
			break;
		case 2:
			if (!tick && (first || !xm)) {
				if (x) ch->mem_e2 = x;
				if (x || !(fl & BASS_FMT_PT)) ch->period += 4 * ch->mem_e2;
			}
			break;
		case 3: if (!tick) ch->glissando = x; break;
		case 4: if (!tick || (x & 3) == 3) ch->vib_wave = pick_wave(en, x); break;
		case 7: if (!tick || (x & 3) == 3) ch->trem_wave = pick_wave(en, x); break;
		case 8:
			if (!tick && ft) {
				ch->pan = ch->chpan = 16 * x;
				ch->surround = 0;
			}
			break;
		case 9:
			/* an E90 acts once, however often the row repeats */
			if (x ? (moving && !(tick % x)) : (!tick && first)) {
				/* past the top it plays nothing, but starts the rest again */
				const int again = retrigger(en, ch);

				take_named_sample(en, ch);
				if (!again)
					break;
				if (ft) {
					restart_vibrato(ch);
					restart_tremolo(ch);
				}
				if (xm) {
					restart_envelopes(ch);
					/* the autovibrato of an instrument that has none counts at once */
					if (!ch->ip || !ch->ip->vib_depth || !ch->ip->vib_rate)
						ch->av_ip = ch->ip;
					ch->restart_late = 1;
				}
			}
			break;
		case 0xA:
			if (!tick && (first || !xm)) {
				if (x) ch->mem_ea = x;
				ch->vol = MIN(ch->vol + ch->mem_ea, 64);
				volume_set(ch);
			}
			break;
		case 0xB:
			if (!tick && (first || !xm)) {
				if (x) ch->mem_eb = x;
				ch->vol = CLAMP(ch->vol - ch->mem_eb, 0, 64);
				volume_set(ch);
			}
			break;
		case 0xC:
			if (tick == x) {
				ch->vol = 0;
				/* a slide over the whole tick */
				if (!ft)
					ch->short_ramp = 1;
				volume_set(ch);
			}
			break;
		/* EFx does nothing. 1.8 plays it in a MOD or MTM as ProTracker's
		 * invert loop, which rewrites the sample; that isn't done here,
		 * since the player never writes to samples. */
		}
		break;
	}
	case BC_SPECIAL: {
		int x;
		if (p) {
			if (!tick || it)
				ch->mem_s = p;
		} else {
			p = ch->mem_s;
		}
		x = p & 15;
		switch (p >> 4) {
		case 1: if (!tick) ch->glissando = x; break;
		case 3: if (!tick) ch->vib_wave = pick_wave(en, x); break;
		case 4: if (!tick) ch->trem_wave = pick_wave(en, x); break;
		case 5: if (!tick) ch->panbr_wave = x; break;
		case 7:
			if (tick)
				break;
			switch (x) {
			case 0: case 1: case 2: {
				int k;
				for (k = 0; k < en->bg_top; k++) {
					struct bass_chan *b = &en->bg[k];
					if (!b->v.on || b->master != ch->num)
						continue;
					if (x == 0) bass_voice_stop(en, b, 1);
					else if (x == 1) bg_note_off(b);
					else b->fading = 1;
				}
				break;
			}
			case 3: case 4: case 5: case 6: ch->nna = x - 3; break;
			case 7: case 9: case 11:
				if (ch->env_off[(x - 7) / 2] != ENV_NEVER_RAN)
					ch->env_off[(x - 7) / 2] = ch->env_starts[(x - 7) / 2] ? ENV_NEVER_RAN : ENV_STOPPED;
				break;
			case 8: case 10: case 12:
				/* there's nothing to run in one without points */
				if (!ch->ip || !(ch->ip->env[(x - 8) / 2].flags & BASS_ENV_TOP))
					ch->env_off[(x - 8) / 2] = 0;
				break;
			}
			break;
		case 8:
			if (!tick) {
				ch->pan = ch->chpan = 16 * x;
				ch->surround = 0;
				/* 1.x keeps the pitch-pan offset */
				if (!(en->b & BASS_B_EFFECTS_1X))
					ch->ppan = 0;
			}
			break;
		case 9:
			if (!tick && x == 1 && it)
				bass_chan_pan(en, ch, BASS_PAN_SURROUND);
			else if (!tick && x == 1)
				ch->surround = 1;
			if (!tick && x == 0xE && ch->v.step < 0 && !(en->b & BASS_B_EFFECTS_1X))
				ch->v.step = -ch->v.step;
			if (!tick && x == 0xF && !(en->b & BASS_B_EFFECTS_1X) && ch->v.on)
				play_backward(&ch->v);
			break;
		/* only IT offsets read it; in an S3M SAx is just the S command
		 * a later S00 repeats */
		case 0xA: if (!tick) ch->mem_ohigh = x; break;
		case 0xC:
			/* SCx cuts on every tick from x on. SC0's cut on tick 0
			 * comes before the cell's own note starts, so that note
			 * sounds for one tick (SPEC-player-bass 6.10). */
			if (tick >= x && !(ch->new_note && !tick))
				/* a later note has the volume back */
				bass_voice_stop(en, ch, 1);
			break;
		case 0xF: if (!tick) ch->sfx = x; break;
		}
		break;
	}
	case BC_MIDI:
		if (!tick && it)
			apply_zxx(en, ch, p);
		break;
	}
}

/* Arpeggio acts on one tick at a time. So do tremolo and tremor in IT instrument mode, and
 * in sample mode while the key is off, but 1.x leaves their volume where it is once an MO3's
 * track has ended. */
static void end_tick_offsets(const struct bass_engine *en, struct bass_chan *ch)
{
	ch->arp_ofs = 0;
	if (!ch->trem_set || ((it_ins_mode(en) || (is_it(en) && !ch->keyon))
	    && !(ch->cell.past_track && (en->b & BASS_B_EFFECTS_1X))))
		ch->trem_ofs = ch->trem_set = 0;
}

/* the effects of a cell on one tick */
static void channel_effects(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int tick,
	int first)
{
	int i, has_vib = 0, slides = 0;

	end_tick_offsets(en, ch);
	for (i = 0; i < c->ncmd; i++) {
		const int cmd = c->cmd[i][0];
		int p = c->cmd[i][1];

		/* beside a slide to note in an XM's volume column a 3xx is a 300 */
		if (cmd == BC_TONEPORTA && is_xm(en) && slides++)
			p = 0;
		has_vib |= cmd == BC_VIBRATO || cmd == BC_FINEVIBRATO || cmd == BC_VIBRATOVOL || cmd == BC_XMVCVIBDEPTH;
		run_command(en, ch, c, cmd, p, tick, first);
	}

	/* without vibrato on the row the offset goes, except an XM volume
	 * column's */
	if (!has_vib && !tick && !ch->vc_vib)
		ch->vib_ofs = 0;
}

void bass_chan_pan(const struct bass_engine *en, struct bass_chan *ch, int pan)
{
	const int surround = pan == BASS_PAN_SURROUND;

	ch->pan = ch->chpan = !surround ? pan : is_it(en) ? -1 : 128;
	ch->surround = surround && !is_it(en);
}

/* An IT Zxx: the cutoff, resonance or filter mode its macro sets, and the
 * sounding voice's coefficients */
static void apply_zxx(struct bass_engine *en, struct bass_chan *ch, int p)
{
	int kind, val;

	if (p < 0x80) {
		kind = en->sfx_macro[ch->sfx & 15];
		val = p;
	} else {
		kind = en->zxx_macro[p - 0x80][0];
		val = en->zxx_macro[p - 0x80][1];
	}
	if (kind == 0)
		ch->cutoff = val;
	else if (kind == 1)
		ch->resonance = val;
	else if (kind == 2)
		ch->filter_mode = val;
	else
		return;
	if (ch->v.on)
		filter_update(en, ch, NO_FILTER_ENV);
}

/* An XM, MOD or MTM channel whose note start finds nothing to play goes silent.
 * In a MOD or MTM it has the sample all the same when there is one, empty or
 * not, and the slides after it take that into account. A MOD's empty one leaves
 * the tuning as it was. */
static void no_sample(struct bass_engine *en, struct bass_chan *ch, int with_instr, int smpnum)
{
	const struct bass_sample_info *si = is_xm(en) ? NULL : sample_info(en, smpnum);

	bass_voice_stop(en, ch, 1);
	ch->has_sample = si != NULL;
	ch->failed = 1;
	ch->smpnum = ch->slid_smp = si ? smpnum : 0;
	if (si && !(is_mod(en) && !sample_plays(en, smpnum))) {
		ch->si = si;
		ch->e5_on = 0;
	}
	if (with_instr && is_mtm(en))
		ch->pan = ch->chpan = 128;
}

/* A 9xx that starts no note moves the playing sample and keeps the fraction of
 * its position. Past the end a loop goes on as if it had played that far, and
 * any other sample is over. */
static void mtm_move(struct bass_chan *ch, uint32_t offset)
{
	struct bass_voice *v = &ch->v;

	if (v->lmode) {
		if (offset >= v->lend)
			offset = v->lstart + (offset - v->lstart) % (v->lend - v->lstart);
	} else if (offset >= v->smp->length) {
		v->on = 0;
		return;
	}
	v->pos = offset;
}

/* An instrument number that starts no note resets the volume, and the pan where
 * the format has one. A MOD takes the sample the number names, unless the cell has a
 * key off (off), and an XM or MTM the one that the channel's last note started. After a
 * note that found nothing, and before the first note, the volume goes to 0. */
static void number_defaults(struct bass_engine *en, struct bass_chan *ch, int n, int off)
{
	const int started = ch->has_sample && !ch->failed;

	volume_set(ch);
	if (!started)
		ch->vol = 0;
	if (is_mod(en) && !off) {
		if (started)
			instrument_defaults(en, ch, n, 1);
	} else if (started) {
		ch->vol = ch->si->volume;
		if (is_xm(en) && ch->si->pan >= 0) {
			ch->pan = ch->si->pan;
			ch->surround = 0;
		}
	} else if (is_mtm(en) || is_xm(en)) {
		ch->pan = ch->chpan = 128;
	}
}

static void restart_tremolo(struct bass_chan *ch)
{
	if (!(ch->trem_wave & 4))
		ch->trem_pos = 0;
}

static void restart_tremor(struct bass_chan *ch)
{
	ch->tremor = 0;
	ch->tremor_state = TREMOR_RESET;
}

static void restart_vibrato(struct bass_chan *ch)
{
	if (!(ch->vib_wave & 4))
		ch->vib_store = ch->vib_ofs = ch->vib_pos = 0;
}

/* The note and instrument of an XM, MOD or MTM cell (SPEC-player-bass 6.11 and
 * SPEC-load-mtm 8.2).
 * A note without a number plays the number the channel named last. What a slide
 * does depends on whether the channel has a sample, not on whether it still
 * sounds. */
static void ft_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int first)
{
	const int xm = is_xm(en), mod = is_mod(en), mtm = is_mtm(en);
	const struct bass_sample_info *si;
	const int off = c->note == BASS_NOTE_OFF;
	int porta = 0, has_offset = 0, tuned = 0, late = 0, given = c->note, unplayed = 0, n, note, smpnum = -1, i;
	uint32_t offset, tune = 0;

	/* most cells are blank */
	if (!c->note && !c->instr && !c->ncmd)
		return;
	for (i = 0; i < c->ncmd; i++) {
		const int cmd = c->cmd[i][0], x = c->cmd[i][1];

		if (cmd == BC_XMEXTRA) {
			if (x >> 4 == 5) {
				tuned = 1;
				tune = (uint32_t)(xm ? x & 15 : ((x & 15) ^ 8) + (mtm ? 8 : 0)) * 16;
			}
			/* a delay of 0 ticks counts as one only when the row repeats */
			if (x >> 4 == 13 && ((x & 15) || !first))
				late = 1;
		} else if (cmd == BC_TONEPORTA || cmd == BC_TONEPORTAVOL) {
			porta = 1;
		} else if (cmd == BC_OFFSET) {
			if (x)
				ch->mem_o = x;
			has_offset = 1;
		}
	}
	/* without a note, a number, or a delay only an MTM's 9xx does something here */
	if (!given && !c->instr && !late && !mtm)
		return;
	offset = (uint32_t)ch->mem_o * 256;
	/* The effect column has the delay, so the slide is an XM's volume column's. It
	 * doesn't hold a delayed note back. */
	if (xm && late)
		porta = 0;
	if (given > notes_end(en)) {
		if (given < BASS_NOTE_CUT) {
			if (!xm)
				porta = 0; /* it stops the voice beside a slide too */
			else if (porta)
				given = 121; /* an XM slides to this one for all of them */
			else if (!c->instr || instrument_of(en, c->instr))
				unplayed = 1; /* and else has no note there, unless the number doesn't exist */
		}
	} else if (xm && given) {
		/* nor has it one that the sample's relative note takes out of the range. A slide
		 * goes by the sample that the channel has. */
		if (porta && ch->has_sample) {
			si = ch->si;
		} else {
			smpnum = map_note(en, c->instr ? c->instr : ch->ins, given - 1, &note);
			si = sample_info(en, smpnum);
		}
		unplayed = out_of_range(en, si, given - 1, porta);
	}
	if (unplayed)
		given = 0;
	/* a note ends the one before that wasn't played, but not beside a slide */
	if (xm && (off || !given || !porta))
		ch->no_note = off || unplayed || (!given && ch->no_note);
	n = given < BASS_NOTE_CUT ? given - 1 : -1;
	/* a delay with no note in the cell plays the last one again, if an XM's sample has room for it */
	if (late && !given && !unplayed) {
		n = ch->start_note;
		if (xm && out_of_range(en, sample_info(en, map_note(en, c->instr ? c->instr : ch->ins, n, &note)), n, 0)) {
			n = -1;
			unplayed = 1;
			if (!ch->no_note)
				ch->start_note = 0;
		}
	}

	if (c->instr) {
		ch->ins = c->instr;
		if (!xm)
			ch->ip = instrument_of(en, ch->ins);
		volume_set(ch);
	}
	/* A key off leaves the rest as it is, with a number or a delay too */
	if (!off && (late || c->instr)) {
		if (c->instr) {
			/* The number asks for the short ramp. It only shows where the voice carries on, since
			 * a note start has its own ramp. IT and S3M numbers never do. */
			ch->short_ramp = 1;
			restart_tremor(ch);
			/* a note alone leaves an XM's Rxy count as it is */
			if (xm)
				ch->retrig = 1;
		}
		restart_vibrato(ch);
		restart_tremolo(ch);
	}
	if (n >= 0)
		ch->vc_vib = ch->vib_ofs = 0;
	else if (late || (c->instr && !off))
		end_vc_vibrato(ch);

	if (n >= 0) {
		int past, other, period = 0, last = 0;

		if (smpnum < 0)
			smpnum = map_note(en, ch->ins, n, &note);
		/* a MOD's slide to a note of another sample starts that sample */
		other = mod && porta && ch->has_sample && ch->ins && smpnum != ch->slid_smp;
		if (porta && !other && (ch->has_sample || xm)) {
			/* a slide's target. In an XM a slide never starts a note. */
			if (ch->has_sample) {
				set_target(ch, note_period(en, play_note_number(en, ch, note), ch));
				ch->last_note = n;
				if (en->live)
					ch->id = en->live->id;
				if (c->instr)
					number_defaults(en, ch, n, 0);
				if (xm && c->instr)
					restart_instrument(en, ch);
			} else if (xm) {
				/* with nothing to play the slide waits for the next note */
				set_target(ch, note_period(en, play_note_number(en, ch, note), ch));
				if (c->instr) {
					number_defaults(en, ch, n, 0);
					restart_by_number(en, ch);
				}
			}
			return;
		}
		/* a sample that a note from outside the song named isn't the channel's
		 * instrument, so there's none to play this with */
		if (!ch->ins && ch->id)
			return;
		si = sample_info(en, smpnum);
		if (c->instr || other)
			instrument_defaults(en, ch, n, !mtm);
		past = has_offset && si && smpnum <= en->nsmp && en->smp[smpnum].data && offset >= en->smp[smpnum].length;
		/* a MOD's loop plays from its start then */
		if (past && ((mod && en->smp[smpnum].loop) || (en->flags & BASS_FMT_MODPLUG)))
			past = 0;
		if (!si || smpnum > en->nsmp || !en->smp[smpnum].data || (past && c->instr)) {
			const struct bass_instrument *named = instrument_of(en, ch->ins);

			/* beside a missing sample the old sound goes to a 9xx's offset and fades from
			 * there */
			if (mtm && has_offset && !past && ch->v.on)
				mtm_move(ch, offset);
			no_sample(en, ch, c->instr != 0, smpnum);
			/* in a MOD only a slide of its own goes on */
			if (mod && !porta)
				ch->slide_dir = 0;
			/* an XM's Rxy, E9x or delay plays it once there's a sample */
			if (xm || n >= notes_end(en))
				ch->last_note = ch->start_note = n;
			if (past) {
				/* the next note without a number starts at this volume,
				 * and a slide from this pitch */
				ch->vol = 0;
				if (!xm) {
					ch->period = ch->gliss_pos = note_period(en, play_note_number(en, ch, note), ch);
					ch->slide_dir = 0;
				}
			} else if (other && ch->has_sample) {
				/* the slide to an empty sample moves the pitch in silence */
				set_target(ch, note_period(en, play_note_number(en, ch, note), ch));
			}
			if (xm && !named) {
				ch->av_ip = NULL;
				if (c->instr)
					restart_by_number(en, ch);
			} else if (xm) {
				ch->ip = named;
				if (c->instr)
					restart_instrument(en, ch);
			}
			return;
		}
		if (past && mtm) {
			/* the old sound goes to the offset and fades from there */
			if (ch->v.on)
				mtm_move(ch, offset);
			bass_voice_stop(en, ch, 1);
			return;
		}
		if (xm) {
			/* the instrument comes into use, and starts again unless this is
			 * a note without a number or a delay */
			ch->ip = instrument_of(en, ch->ins);
			if (c->instr || late || !given)
				restart_instrument(en, ch);
		}
		if (other) {
			period = ch->period;
			last = ch->start_note;
		}
		ch->e5_on = tuned && !porta;
		ch->e5_tune = tune;
		trigger_note(en, ch, n, has_offset ? offset : 0, has_offset, START_BY_NOTE);
		ch->has_sample = 1;
		ch->failed = 0;
		if (other) {
			const int target = ch->period;

			ch->period = period;
			ch->from_zero = period < 1;
			set_target(ch, target);
			ch->start_note = last;
		} else if (!xm) {
			/* a slide does nothing until it has had a note */
			ch->slide_dir = 0;
		}
		ch->gliss_pos = ch->period;
	} else if (off) {
		note_off(en, ch, c->instr != 0, 1);
		if (c->instr)
			number_defaults(en, ch, -1, 1);
		/* a delayed key off starts an XM instrument again when it has a volume
		 * envelope, so the key is down after all, and puts the volume and pan back
		 * as a number does. Before the channel's first note it starts nothing. */
		if (xm && late && has_vol_env(ch) && (ch->ins_started || ch->has_sample)) {
			restart_instrument(en, ch);
			if (!c->instr)
				number_defaults(en, ch, -1, 1);
			ch->short_ramp = 1;
			restart_vibrato(ch);
			restart_tremolo(ch);
			restart_tremor(ch);
			volume_set(ch);
		}
	} else if (c->note == BASS_NOTE_CUT) {
		bass_voice_stop(en, ch, 1);
	} else if (c->instr) {
		number_defaults(en, ch, -1, 0);
		if (xm)
			restart_by_number(en, ch);
	} else if (late && unplayed && has_vol_env(ch) && ch->has_sample) {
		/* the delay starts the envelopes, key and fade again without a note too */
		restart_instrument(en, ch);
	} else if (mtm && has_offset && ch->v.on) {
		mtm_move(ch, offset);
	}
}

/* Whether an S3M's or IT's channel has had no note with a sample yet, and the last one it
 * had was too high to have one. Notes without a number stay silent then. */
static int high_note_first(const struct bass_engine *en, const struct bass_chan *ch)
{
	return !ch->si && ch->start_note >= notes_end(en);
}

/* The held panbrello offset stops applying at a note-start pass that
 * has a note in it, or an instrument number other than the one the
 * playing channel has. A Gxx row with a note keeps it unless it starts or
 * names another instrument (other). 1.x never switches it off. */
static void drop_panbrello(const struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int porta,
	int other)
{
	const int playing = ch->v.on;

	ch->row_panbr = ch->panbr_on;
	if (en->b & BASS_B_EFFECTS_1X)
		return;
	if (c->note && c->note < BASS_NOTE_CUT) {
		if (!(porta && playing) || other)
			ch->panbr_on = 0;
	} else if (c->instr && !c->note && !ch->no_note && (other || !playing)) {
		ch->panbr_on = 0;
	}
}

/* A note in an IT's cell that's too high to have a sample. It ends the one before as a new
 * note does, and starts nothing. Beside a Gxx the pitch stays. With an instrument number
 * that doesn't exist it does nothing in instrument mode. */
static void it_high_note(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int porta)
{
	const int slides = porta && ch->v.on;

	if (it_ins_mode(en) && (!ch->ip || (c->instr && !instrument_of(en, c->instr))))
		return;
	ch->no_note = 0;
	if (c->instr)
		instrument_defaults(en, ch, -1, !slides || !it_ins_mode(en));
	ch->vib_ofs = 0;
	if (slides) {
		ch->target = 0;
	} else {
		old_note_action(en, ch, 0);
		bass_voice_stop(en, ch, 0);
		ch->start_note = c->note - 1;
	}
	ch->last_note = c->note - 1;
}

/* What an S3M's or IT's cell has beside its note */
struct cell_effects {
	int porta;
	int has_offset;
	uint32_t offset;
	int qxy;
	int retrigs;            /* the Qxy retriggers on this tick, which keeps the voice from a note cut */
};

static void look_at_effects(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	struct cell_effects *e)
{
	const int it = is_it(en);
	int i;

	memset(e, 0, sizeof(*e));
	for (i = 0; i < c->ncmd; i++) {
		const int cmd = c->cmd[i][0], p = c->cmd[i][1];

		/* the volume column's in an S3M's cell that an SDx held back leaves the note to start */
		if ((cmd == BC_TONEPORTA || cmd == BC_TONEPORTAVOL) && !(is_s3m(en) && ch->delay))
			e->porta = 1;
		if (cmd == BC_OFFSET) {
			if (p)
				ch->mem_o = p;
			e->has_offset = 1;
		}
		if (it && cmd == BC_RETRIG) {
			if (p)
				ch->mem_q = p;
			e->qxy = 1;
			e->retrigs = ch->v.on && ch->retrig <= 1;
		}
	}
	if (e->has_offset)
		e->offset = (uint32_t)ch->mem_o * 256 + (it ? (uint32_t)ch->mem_ohigh * 65536 : 0);
	/* A Zxx takes effect before a key off or note cut, before a note in sample mode, and
	 * before the note of a Gxx with its own memory. The fade-out that's mixed ahead for the
	 * voice that ends then already runs through the new coefficients. Running it again with
	 * the effects changes nothing. */
	if (it && ch->v.on && (c->note >= BASS_NOTE_CUT
	    || (e->porta ? !(en->flags & BASS_FMT_GXXSHARES) : !it_ins_mode(en))))
		for (i = 0; i < c->ncmd; i++)
			if (c->cmd[i][0] == BC_MIDI)
				apply_zxx(en, ch, c->cmd[i][1]);
}

/* In an IT's sample mode, the pan that a note starts with and some numbers set: the
 * sample's own, else the channel's */
static void sample_pan(const struct bass_engine *en, struct bass_chan *ch, int smpnum)
{
	if (is_it(en) && sample_info(en, smpnum))
		ch->pan = en->samples[smpnum].pan >= 0 ? en->samples[smpnum].pan : ch->chpan;
}

/* In sample mode, note n of an S3M or IT, from its start or, for a slide to a note of
 * another sample, at the pitch the channel has. One with nothing to play stops the voice. */
static void sample_note(struct bass_engine *en, struct bass_chan *ch, int n, const struct cell_effects *e, int how)
{
	const int period = ch->period, last = ch->start_note;
	int note, smpnum = map_note(en, ch->ins, n, &note);

	if (!sample_plays(en, smpnum)) {
		no_sample(en, ch, 0, smpnum);
		if (!is_it(en) && how == START_BY_NOTE && !(en->b & BASS_B_VIBRATO_1X))
			ch->vib_pos = 0;
		/* a number alone can play it later */
		if (is_it(en) || how != START_BY_GXX)
			ch->start_note = n;
		return;
	}
	sample_pan(en, ch, smpnum);
	trigger_note(en, ch, n, e->offset, e->has_offset, how);
	ch->failed = 0;
	ch->slide_dir = 0;
	if (how == START_BY_GXX) {
		const int target = ch->period;

		ch->period = period;
		set_note_target(ch, target);
		if (!is_it(en))
			ch->start_note = last;
	}
	ch->gliss_pos = ch->period;
}

/* In sample mode, the volumes that a number sets, for sample smpnum, and an S3M's pan. An
 * MO3 has a pan of 0 for the samples its encoder left out, which isn't taken over. */
static void sample_defaults(struct bass_engine *en, struct bass_chan *ch, int n, int smpnum)
{
	const int plays = sample_plays(en, smpnum);

	instrument_defaults(en, ch, n, plays && !is_it(en));
	if (plays || (is_it(en) && sample_info(en, smpnum))) {
		ch->sgv = en->samples[smpnum].global_volume;
		ch->sgv_smp = smpnum;
	}
}

static void key_on(struct bass_chan *ch)
{
	ch->keyon = 1;
	ch->off_plain = 0;
}

/* A key off without a number, or a note cut that a Qxy takes the place of. In instrument mode
 * 1.x finds the sample it then takes for the playing one in the next instrument's note n, or,
 * after the last instrument, takes sample 1 in a song with more than two. */
static void plain_off(const struct bass_engine *en, struct bass_chan *ch, int n)
{
	ptrdiff_t next;

	ch->off_plain = 1;
	ch->off_smp = 0;
	if (!(en->b & BASS_B_EFFECTS_1X) || !it_ins_mode(en) || !ch->voice_ip)
		return;
	next = instrument_number(en, ch->voice_ip, ch->voice_was) + 1;
	if (next <= en->ninstruments)
		ch->off_smp = en->instruments[next].sample[n];
	else if (next == en->ninstruments + 1 && en->nsamples > 2)
		ch->off_smp = 1;
}

/* Stops the note on a tick 0 where no Qxy starts it again. One that's there counts this tick too. */
static void stop_beside_retrig(struct bass_engine *en, struct bass_chan *ch, const struct cell_effects *e)
{
	if (e->qxy && ch->v.on)
		ch->retrig--;
	bass_voice_stop(en, ch, 1);
}

/* A note cut in an S3M's or IT's cell. In an IT, one that a Qxy takes the place of counts as a
 * key off for 1.x, and a number beside either waits for a note without one. In an S3M the
 * number becomes the channel's right away. */
static void note_cut(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	const struct cell_effects *e)
{
	const int slides = e->porta && ch->v.on;

	if (e->retrigs) {
		plain_off(en, ch, 36);
		ch->no_dup = 1;
	} else {
		stop_beside_retrig(en, ch, e);
	}
	if (c->instr && is_it(en))
		ch->ignored = c->instr;
	else if (c->instr)
		ch->ins = c->instr;
	/* one beside a slide leaves a silent S3M channel as it was */
	if (is_it(en) ? !slides : !e->porta)
		ch->no_note = 1;
	else if (!is_it(en) && slides)
		ch->no_note = 0;
}

/* An S3M's or IT's Gxx slides to note n of the cell, which is note mapped of its sample */
static void slide_to_note(struct bass_engine *en, struct bass_chan *ch, int n, int mapped)
{
	set_note_target(ch, note_period(en, play_note_number(en, ch, mapped), ch));
	ch->last_note = n;
	if (en->live)
		ch->id = en->live->id;
}

/* After a key off, another number beside a Gxx with its own memory stops the note. When a Qxy
 * plays it again, it slides on instead, and the number waits for a note without one. Returns
 * whether it does. */
static int retrig_saves_slide(struct bass_engine *en, struct bass_chan *ch, int num, const struct cell_effects *e)
{
	if (!e->retrigs) {
		stop_beside_retrig(en, ch, e);
		return 0;
	}
	ch->ignored = num;
	ch->no_note = 1;
	return 1;
}

/* In sample mode, a key off in an IT */
static void it_sample_off(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	const struct cell_effects *e)
{
	volume_set(ch);
	if (!c->instr || (en->flags & BASS_FMT_ITNEW)) {
		/* one beside a Gxx leaves what an earlier one did */
		if (c->instr)
			ch->ignored = c->instr;
		else if (!(e->porta && ch->v.on))
			ch->off_plain = ch->no_note = 1;
		note_off(en, ch, 0, 1);
		return;
	}
	/* With old effects one with a number is a number alone, but while numbers do nothing it
	 * stops the note. When a Qxy plays that again, the key only goes off. */
	if (!sample_info(en, c->instr)) {
		ch->ins = c->instr;
		ch->ignored = 0;
		no_sample(en, ch, 0, c->instr);
	} else if (ch->no_note) {
		ch->ignored = c->instr;
		if (!e->retrigs)
			stop_beside_retrig(en, ch, e);
		else if (ch->keyon)
			note_off(en, ch, 0, 1);
	} else {
		if (c->instr != ch->ins && !(en->b & BASS_B_EFFECTS_1X))
			ch->panbr_on = 0;
		ch->ins = ch->slid_smp = c->instr;
		ch->ignored = 0;
		key_on(ch);
		sample_defaults(en, ch, -1, c->instr);
		sample_pan(en, ch, c->instr);
	}
}

/* In sample mode, a key off or note cut */
static void sample_off_or_cut(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	const struct cell_effects *e)
{
	const int slides = e->porta && ch->v.on;

	if (c->note == BASS_NOTE_CUT) {
		note_cut(en, ch, c, e);
		return;
	}
	if (is_it(en)) {
		it_sample_off(en, ch, c, e);
		return;
	}
	if (c->instr)
		ch->ins = c->instr;
	if (!c->instr) {
		/* in an MO3 made from an S3M the note goes on without sound */
		ch->vol = 0;
		ch->short_ramp = 1;
		volume_set(ch);
		if (!slides) {
			ch->keyon = 0;
			ch->no_note = 1;
		}
		return;
	}
	if (slides && ch->keyon) {
		sample_defaults(en, ch, -1, c->instr);
		ch->slid_smp = c->instr;
		return;
	}
	/* after a note cut the channel only takes the number over */
	if (ch->no_note && ch->keyon)
		return;
	volume_set(ch);
	/* One with a number is a number alone, but after another key off it stops the note. */
	if (!sample_info(en, c->instr)) {
		no_sample(en, ch, 0, c->instr);
	} else if (ch->keyon) {
		ch->slid_smp = c->instr;
		sample_defaults(en, ch, -1, c->instr);
	} else {
		bass_voice_stop(en, ch, 1);
	}
}

/* 1.x starts the tremor again with a number. In an IT one that does nothing after a key off or
 * cut doesn't, nor does one past the last instrument, or a key off's with new effects. */
static void number_and_tremor(const struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	const struct cell_effects *e)
{
	if (!c->instr || !(en->b & BASS_B_EFFECTS_1X) || (c->note == BASS_NOTE_CUT && e->retrigs))
		return;
	if (is_it(en) && ((c->note == BASS_NOTE_OFF && (en->flags & BASS_FMT_ITNEW))
	    || ((!c->note || c->note == BASS_NOTE_OFF) && ch->no_note)
	    || (it_ins_mode(en) && !direct(en) && c->instr > en->ninstruments)))
		return;
	restart_tremor(ch);
}

/* The note and instrument of a cell in an S3M (SPEC-player-bass 6.12), and in an IT in
 * sample mode (6.13) */
static void sample_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c)
{
	const int it = is_it(en), shared = !it || (en->flags & BASS_FMT_GXXSHARES);
	const int playing = ch->v.on, note = c->note && c->note < BASS_NOTE_CUT;
	const int n = note ? c->note - 1 : ch->start_note;
	struct cell_effects e;
	int num, same, smpnum, slides, other, mapped;

	ch->row_vol = ch->vol;
	ch->row_trem = ch->trem_ofs;
	ch->row_pan = ch->pan;
	look_at_effects(en, ch, c, &e);
	slides = e.porta && playing;

	/* A note without a number ends a held volume too, but not on the row right after
	 * the tremolo or tremor, unless a delay holds it back in an S3M. One that a Gxx slides
	 * to never does. */
	if (c->instr || (note && !slides && (!ch->trem_before || (!it && ch->delay))))
		volume_set(ch);
	number_and_tremor(en, ch, c, &e);
	if (c->note == BASS_NOTE_OFF || c->note == BASS_NOTE_CUT) {
		sample_off_or_cut(en, ch, c, &e);
		return;
	}
	if (!note && ch->no_note) {
		/* after a key off or note cut a number alone does nothing, but later notes
		 * without one play with it */
		if (c->instr && it)
			ch->ignored = c->instr;
		else if (c->instr)
			ch->ins = c->instr;
		return;
	}
	if (!note && !c->instr)
		return;

	/* a slide that can't start another sample leaves the number waiting */
	num = c->instr ? c->instr : it && (shared || !slides) ? ch->ignored : 0;
	same = !num || num == ch->ins;
	if (it)
		drop_panbrello(en, ch, c, e.porta, !same);
	if (num) {
		ch->ins = num;
		ch->ignored = 0;
	}
	if (it && note && n >= notes_end(en)) {
		it_high_note(en, ch, c, e.porta);
		return;
	}
	smpnum = map_note(en, ch->ins, n, &mapped);
	if (!it) {
		/* 2.x goes by the number named last, 1.x by the sample that plays, or that of a
		 * key off's number in an MO3 */
		other = c->instr && (en->b & BASS_B_EFFECTS_1X ? smpnum != ch->slid_smp : !same);
	} else if (note && slides) {
		if (!shared && c->instr && !same && ch->off_plain) {
			if (retrig_saves_slide(en, ch, num, &e))
				slide_to_note(en, ch, n, n);
			return;
		}
		other = shared && (!same || ((en->b & BASS_B_EFFECTS_1X)
			&& (smpnum != ch->slid_smp || ch->off_plain)));
	} else {
		other = !same;
	}
	/* in an IT, numbers go on doing nothing after a slide that starts nothing */
	if (note && (!it || !slides || (other && shared)))
		ch->no_note = 0;
	/* a sample that a Gxx starts brings its volume without a number too */
	if (c->instr || (note && slides && other && shared))
		sample_defaults(en, ch, n, smpnum);
	if (note) {
		if (slides && (!other || !shared)) {
			slide_to_note(en, ch, n, n);
			if (it && c->instr) {
				/* whether a key off without a number was the last one stays */
				ch->keyon = 1;
				if (!shared)
					sample_pan(en, ch, smpnum);
			}
			return;
		}
		if (!c->instr && high_note_first(en, ch))
			return;
		sample_note(en, ch, n, &e, slides ? START_BY_GXX : START_BY_NOTE);
		return;
	}
	/* A number alone plays the last note again when it names another sample or nothing
	 * sounds. Beside a Gxx it leaves a sounding voice alone, but 1.8 has another
	 * sample slide to the note. */
	if (playing && (!other || (e.porta && !(en->b & BASS_B_EFFECTS_1X)))) {
		if (it) {
			key_on(ch);
			if (e.porta ? shared : !(en->flags & BASS_FMT_ITNEW))
				sample_pan(en, ch, smpnum);
		} else if (e.porta && num > en->nsamples) {
			/* 2.x; an empty sample leaves the voice alone */
			no_sample(en, ch, 0, smpnum);
			return;
		}
		if (!e.porta)
			ch->slide_dir = 0;
		return;
	}
	sample_note(en, ch, n, &e, slides ? START_BY_GXX : START_BY_NUMBER);
}

/* In IT instrument mode, a number that leaves the note sounding holds its key again */
static void hold_again(struct bass_chan *ch)
{
	key_on(ch);
	ch->fading = 0;
	ch->fade = 32767;
	ch->stop_next = 0;
}

/* The number that the cells name from here on. One past the last instrument leaves the
 * channel the instrument it has. */
static void name_instrument(const struct bass_engine *en, struct bass_chan *ch, int ins)
{
	ch->ins = ins;
	ch->ignored = 0;
	if (direct(en))
		ch->ip = NULL;
	else if (ins <= en->ninstruments)
		ch->ip = &en->instruments[ins];
}

/* In IT instrument mode, the end of a note with a volume envelope that has become one of an
 * instrument without: no points, no note */
static void end_without_env(struct bass_engine *en, struct bass_chan *ch)
{
	if (ch->ip && ch->env[0].on && !ch->ip->env[0].nodes)
		bass_voice_stop(en, ch, 1);
}

/* In IT instrument mode, a second key off, with number ins, whose note a Qxy starts again. The note
 * is that instrument's then, but for its fade rate, and its envelopes go on in the new points. */
static void save_for_instrument(const struct bass_engine *en, struct bass_chan *ch, int ins)
{
	const struct bass_instrument *fades = ch->fade_ip ? ch->fade_ip : ch->voice_ip;

	name_instrument(en, ch, ins);
	ch->ignored = ins;
	take_over_note(en, ch);
	if (fades != ch->voice_ip)
		ch->fade_ip = fades;
}

/* In IT instrument mode, a key off or note cut */
static void ins_off_or_cut(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c,
	const struct cell_effects *e)
{
	const int slides = e->porta && ch->v.on;
	int smpnum, mapped;

	if (c->note == BASS_NOTE_CUT) {
		note_cut(en, ch, c, e);
		return;
	}
	if (!c->instr || (en->flags & BASS_FMT_ITNEW)) {
		/* one beside a Gxx leaves what an earlier one did */
		if (c->instr)
			ch->ignored = c->instr;
		else if (!slides) {
			ch->no_note = ch->no_dup = 1;
			plain_off(en, ch, 37);
		}
		note_off(en, ch, 0, 1);
		return;
	}
	/* With old effects one with a number is a number alone, but while numbers do nothing it
	 * stops the note. When a Qxy plays that again, the key only goes off. */
	if (!direct(en) && c->instr > en->ninstruments) {
		bass_voice_stop(en, ch, 1);
		ch->ins = c->instr;
		return;
	}
	if (ch->no_note) {
		if (!e->retrigs) {
			ch->ignored = c->instr;
			stop_beside_retrig(en, ch, e);
		} else if (ch->keyon) {
			ch->ignored = c->instr;
			note_off(en, ch, 0, 1);
		} else {
			save_for_instrument(en, ch, c->instr);
			end_without_env(en, ch);
		}
		return;
	}
	if (c->instr != ch->ins && !(en->b & BASS_B_EFFECTS_1X))
		ch->panbr_on = 0;
	name_instrument(en, ch, c->instr);
	smpnum = map_note(en, ch->ins, ch->start_note, &mapped);
	if (sample_info(en, smpnum))
		sustain_loop_off(ch);
	else
		bass_voice_stop(en, ch, 1);
	instrument_defaults(en, ch, ch->start_note, 1);
	hold_again(ch);
	if (ch->ip)
		restart_it_envelopes(ch, envelopes_carry(en, ch));
	take_over_note(en, ch);
	ch->slid_smp = smpnum;
	note_pass(en, ch, sample_info(en, ch->slid_smp), 1, 1, ch->start_note);
}

/* whether the cell has a Gxx or Lxx */
static int has_porta(const struct bass_cell *c)
{
	int i;

	for (i = 0; i < c->ncmd; i++)
		if (c->cmd[i][0] == BC_TONEPORTA || c->cmd[i][0] == BC_TONEPORTAVOL)
			return 1;
	return 0;
}

/* In IT instrument mode, whether the cell plays an instrument whose map names no sample for the
 * note, or one past the last. Then the number is what later notes without one take, and all else
 * of the channel's tick 0 is left out. */
static int names_no_sample(const struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c)
{
	const int note = c->note && c->note < BASS_NOTE_CUT, n = note ? c->note - 1 : ch->start_note;
	int num = c->instr, mapped;

	if (c->note >= BASS_NOTE_CUT || (!note && (!num || ch->no_note)) || direct(en) || n >= notes_end(en)
	    || (!num && high_note_first(en, ch)))
		return 0;
	if (!num && ((en->flags & BASS_FMT_GXXSHARES) || !ch->v.on || !has_porta(c)))
		num = ch->ignored;
	if (!num)
		num = ch->ins;
	if (num < 1 || (num <= en->ninstruments && map_note(en, num, n, &mapped)))
		return 0;
	ch->ins = num;
	ch->ignored = 0;
	return 1;
}

/* The note and instrument of an IT's cell in instrument mode (SPEC-player-bass 6.13) */
static void ins_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c)
{
	const int shared = (en->flags & BASS_FMT_GXXSHARES) != 0, old = !(en->flags & BASS_FMT_ITNEW);
	const int playing = ch->v.on, note = c->note && c->note < BASS_NOTE_CUT;
	const int n = note ? c->note - 1 : ch->start_note;
	struct cell_effects e;
	const struct bass_sample_info *si;
	int num, same, slides, smpnum, mapped, restart, from_cell;

	if ((c->note || c->instr) && names_no_sample(en, ch, c)) {
		ch->no_sample = 1;
		return;
	}
	ch->row_vol = ch->vol;
	ch->row_trem = ch->trem_ofs;
	ch->row_pan = ch->pan;
	look_at_effects(en, ch, c, &e);
	slides = e.porta && playing;
	memset(ch->env_starts, 0, sizeof(ch->env_starts));
	if (c->instr)
		volume_set(ch);
	number_and_tremor(en, ch, c, &e);
	if (c->note == BASS_NOTE_OFF || c->note == BASS_NOTE_CUT) {
		ins_off_or_cut(en, ch, c, &e);
		return;
	}
	if (!note && ch->no_note) {
		/* after a key off or note cut a number alone does nothing, but later notes
		 * without one play with it */
		if (c->instr)
			ch->ignored = c->instr;
		return;
	}
	if (!note && !c->instr)
		return;

	num = c->instr ? c->instr : (shared || !slides) ? ch->ignored : 0;
	/* by the instrument the channel has, which isn't the one of a number without a sample */
	same = !num || (ch->ip && num <= en->ninstruments ? &en->instruments[num] == ch->ip
		|| (en->rebound && instrument_number(en, ch->ip, ch->ip_was) == num)
		: num == ch->ins && (direct(en) || num > en->ninstruments));
	drop_panbrello(en, ch, c, e.porta, !same);
	if (num)
		name_instrument(en, ch, num);
	if (note && n >= notes_end(en)) {
		it_high_note(en, ch, c, e.porta);
		return;
	}
	if (note && !c->instr && high_note_first(en, ch))
		return;
	smpnum = map_note(en, ch->ins, n, &mapped);
	/* nor does a note start anything while the only numbers so far had no sample */
	if (!smpnum || (!ch->ip && !direct(en)))
		return;
	/* numbers go on doing nothing after a slide that starts nothing */
	if (note && !slides)
		ch->no_note = 0;
	si = sample_info(en, smpnum);

	if (note && slides && !shared && !same && c->instr && ch->off_plain) {
		if (retrig_saves_slide(en, ch, num, &e)) {
			/* the envelopes go on in this instrument's points, and it stays the channel's */
			slide_to_note(en, ch, n, mapped);
			return;
		}
		if (ch->ip)
			restart_it_envelopes(ch, 1);
		ch->no_note = 1;
		return;
	}
	if (note && slides && si) {
		/* With Gxx sharing E/F's memory, another instrument (in 1.x also another
		 * sample of the same one, see plain_off for a key off) starts its sample at
		 * the old pitch and the slide goes on */
		/* The pitch-pan comes from this note when numbers do nothing after a key off or
		 * cut, and with the playing instrument's number, and else from the one that
		 * started last */
		from_cell = ch->no_note || same;
		restart = shared && smpnum && (!same || ((en->b & BASS_B_EFFECTS_1X)
			&& smpnum != (ch->off_plain ? ch->off_smp : ch->slid_smp)));
		if (restart) {
			const int period = ch->period;

			ch->no_note = 0;
			if (!trigger_note(en, ch, n, e.offset, e.has_offset, START_BY_GXX)) {
				instrument_defaults(en, ch, n, 0);
				return;
			}
			ch->period = ch->gliss_pos = period;
			set_note_target(ch, note_period(en, play_note_number(en, ch, ch->note), ch));
		} else {
			set_note_target(ch, note_period(en, play_note_number(en, ch, mapped), ch));
		}
		ch->last_note = n;
		if (en->live)
			ch->id = en->live->id;
		if (!c->instr) {
			/* a sample that starts brings its volume and pan */
			if (restart) {
				instrument_defaults(en, ch, n, 0);
				note_pass(en, ch, si, 1, 1, ch->start_note);
			}
			return;
		}
		instrument_defaults(en, ch, n, 0);
		if (!restart) {
			/* The sounding note goes on with this one's envelopes. Whether a key off
			 * without a number was the last one stays. */
			const int plain = ch->off_plain;

			hold_again(ch);
			ch->off_plain = plain;
			if (!shared && ch->ip)
				restart_it_envelopes(ch, envelopes_carry(en, ch));
			take_over_note(en, ch);
		}
		/* a sample that starts gets the full pass, one that plays on only the volume,
		 * and the pan when Gxx has its own memory */
		note_pass(en, ch, si, 1, restart || !shared, restart || !from_cell ? ch->start_note : n);
		return;
	}
	if (!note && playing && (slides || same)) {
		/* a number alone leaves the voice running, beside a Gxx or when it's the
		 * channel's own */
		instrument_defaults(en, ch, n, 0);
		hold_again(ch);
		if ((slides ? shared : old) && ch->ip)
			restart_it_envelopes(ch, envelopes_carry(en, ch));
		take_over_note(en, ch);
		note_pass(en, ch, si, 1, slides ? shared : old, ch->start_note);
		/* another instrument's envelopes go on from where the last one's are, but an
		 * empty volume envelope ends the note */
		if (!same)
			end_without_env(en, ch);
		if (!slides)
			ch->slide_dir = 0;
		return;
	}
	if (c->instr)
		instrument_defaults(en, ch, n, 1);
	if (!trigger_note(en, ch, n, e.offset, e.has_offset, note ? START_BY_NOTE : START_BY_NUMBER))
		return;
	ch->slide_dir = 0;
	ch->gliss_pos = ch->period;
	/* a pan-only pass, then with an instrument a full one */
	if (note)
		note_pass(en, ch, si, 0, 1, ch->start_note);
	if (c->instr)
		note_pass(en, ch, si, 1, 1, ch->start_note);
}

static void ins_or_sample_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c)
{
	if (it_ins_mode(en))
		ins_row_cell(en, ch, c);
	else
		sample_row_cell(en, ch, c);
}

/* tick-0 work for a channel's cell: instrument, note, then effects */
static void channel_row(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int first)
{
	int i;

	if (is_ft(en)) {
		ft_row_cell(en, ch, c, first);
		return;
	}
	/* 2.0.0.18 and 1.x read Gxx with an instrument and no note as if the
	 * cell held the channel's current note, the last one that started, so
	 * the slide turns back toward it. In an IT that takes a note that sounds. */
	if ((en->b & BASS_B_GXX_INS_NOTE) && ((is_it(en) && ch->v.on) || (is_s3m(en) && !ch->delay)) && c->instr
	    && !c->note && !ch->no_note) {
		for (i = 0; i < c->ncmd; i++) {
			if (c->cmd[i][0] == BC_TONEPORTA) {
				struct bass_cell t = *c;
				t.note = ch->start_note + 1;
				ins_or_sample_cell(en, ch, &t);
				return;
			}
		}
	}
	ins_or_sample_cell(en, ch, c);
}

/* the cell's note delay, or -1 for none */
static int cell_delay(const struct bass_chan *ch, const struct bass_cell *c)
{
	int i;
	for (i = 0; i < c->ncmd; i++) {
		const int cmd = c->cmd[i][0];
		int p = c->cmd[i][1];
		if (cmd == BC_SPECIAL && !p)
			p = ch->mem_s; /* S00 repeats the last S command */
		if (cmd == BC_SPECIAL && (p >> 4) == 0xD)
			return p & 15;
		if (cmd == BC_XMEXTRA && (p >> 4) == 0xD)
			return p & 15;
	}
	return -1;
}

/* The slides and vibrato of an XM volume column on a tick where its cell doesn't play.
 * moves is 0 where a slide to note only takes its speed. */
static void slide_vc(struct bass_engine *en, struct bass_chan *ch, int tick, int moves)
{
	int i;

	for (i = 0; i < ch->cell.ncmd; i++) {
		const int p = ch->cell.cmd[i][1];

		switch (ch->cell.cmd[i][0]) {
		case BC_XMVCSLIDE:
			vc_slide(ch, p);
			break;
		case BC_XMVCPANSLIDE:
			xm_pan_slide(ch, p);
			break;
		case BC_XMVCVIBSPEED:
			if (!tick && p)
				ch->vib_speed = 4 * p;
			break;
		case BC_XMVCVIBDEPTH:
			vc_vibrato(en, ch, p, tick, 1);
			break;
		case BC_TONEPORTA:
			end_vc_vibrato(ch);
			if (!tick && p)
				ch->mem_g = p;
			if (moves)
				porta_to(en, ch, 4 * ch->mem_g);
			break;
		}
	}
}

/* The volume column of an S3M's cell on a tick that its SDx holds it back. Its slides and
 * vibrato act already, but for a slide to note on tick 0. */
static void s3m_waiting_vc(struct bass_engine *en, struct bass_chan *ch, int tick)
{
	int i;

	ch->gxx_waits = !tick;
	for (i = 0; i < ch->cell.ncmd; i++)
		switch (ch->cell.cmd[i][0]) {
		case BC_VCSLIDE: case BC_VCPORTADOWN: case BC_VCPORTAUP: case BC_TONEPORTA: case BC_VIBRATO:
			run_command(en, ch, &ch->cell, ch->cell.cmd[i][0], ch->cell.cmd[i][1], tick < 0 ? tick : tick + 1, 1);
			break;
		}
}

/* A tick of a row before its delayed cell plays, or of one whose cell never
 * does. The channel is at its plain pitch: only what's heard
 * of the last row's vibrato and arpeggio goes, not the vibrato's place. An
 * offset from an XM volume column's Bx stays. The column of the waiting cell
 * slides and vibrates already, volume and pan slides from tick 0 on. */
static void before_delayed_cell(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	int i;

	ch->arp_ofs = 0;
	ch->wait_tick = en->ticks;
	/* its tremolo or tremor of the row before still counts as this tick's */
	if (ch->trem_before)
		ch->trem_tick = en->ticks;
	if (!ch->vc_vib)
		ch->vib_ofs = 0;
	if (is_xm(en))
		slide_vc(en, ch, tick, tick || !first);
	/* a later S00 repeats an S3M's SDx even if its cell never plays */
	for (i = 0; is_s3m(en) && i < ch->cell.ncmd; i++)
		if (ch->cell.cmd[i][0] == BC_SPECIAL && ch->cell.cmd[i][1])
			ch->mem_s = ch->cell.cmd[i][1];
}

/* An IT's voice that has faded out is gone, unless a Qxy plays the sample again on this very
 * tick. The Qxy counts either way. */
static void faded_out(struct bass_chan *ch)
{
	int i, stays = 0;

	for (i = 0; i < ch->cell.ncmd; i++)
		if (ch->cell.cmd[i][0] == BC_RETRIG && ch->v.on && !ch->new_note) {
			stays = ch->retrig <= 1;
			if (!stays)
				ch->retrig--;
			break;
		}
	ch->stop_next = 0;
	ch->v.on = stays;
}

static void channel_cell_tick(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	int et = tick, late = 0;

	ch->again = !first;
	ch->gxx_waits = 0;
	if (ch->delayed) {
		/* A delayed cell does its tick-0 work on tick x of every
		 * play of the row, repeats under a pattern delay
		 * included (the decomp's SPEC-formats 4.2), and again when an
		 * S6x takes the count back past x. A delay of the speed or
		 * more never acts, but for one of the speed on S60's tick. On the first play the cell's effects
		 * don't run before tick x (but see before_delayed_cell); on
		 * the repeats the effects run on those ticks as
		 * on any tick but 0. */
		if ((ch->delay >= en->speed && tick != ch->delay) || (first && tick < ch->delay)) {
			before_delayed_cell(en, ch, tick, first);
			if (is_s3m(en))
				s3m_waiting_vc(en, ch, tick);
			if (!is_it(en) || first)
				return;
			/* the volume column of an IT's repeated row acts all the same */
			et = tick < 0 ? tick : tick + 1;
			ch->gxx_waits = !tick;
		} else if (tick == ch->delay) {
			channel_row(en, ch, &ch->cell, first);
			et = 0;
			late = !first;
		} else if (tick > ch->delay) {
			et = tick - ch->delay;
		} else if (tick < 0) {
			et = tick;
		} else {
			et = tick + en->speed - ch->delay;
			ch->gxx_waits = !tick;
		}
		first = 1;
	} else if (!tick && first) {
		channel_row(en, ch, &ch->cell, first);
	}
	if (is_it(en)) {
		/* a voice that has faded out was still there for the row to find */
		if (ch->stop_next)
			faded_out(ch);
		if (ch->av_on)
			it_autovibrato(en, ch);
		/* In instrument mode nothing acts beside a note that comes before any number,
		 * but the ticks after it still learn the parameters. */
		if (!et && !ch->ins && ch->cell.note && ch->cell.note < BASS_NOTE_CUT && ins_mode(en))
			return;
		/* a cell without a sample to play does nothing on its tick 0 */
		if (ch->no_sample && !et && first) {
			before_delayed_cell(en, ch, tick, 1);
			return;
		}
	}
	channel_effects(en, ch, &ch->cell, et, first);
	/* when the row repeats, the volume column slides on the tick the cell plays too */
	if (late && is_xm(en))
		slide_vc(en, ch, tick, 1);
}

/* When an XM's channel works out its level again, with the global volume as it
 * stands at its turn: when any channel's Gxx or Hxy acts on this tick, on an
 * instrument number, at an Rxy and a Txy, and whenever its own volume, fade or
 * volume envelope moves. In between it keeps the old one, with the fade level and
 * the level of another instrument's envelope that were in it. A channel that's let
 * go takes the global volume after every cell of the tick (heard_global_volume). */
static void hear_level(struct bass_engine *en, struct bass_chan *ch)
{
	const int env = has_vol_env(ch);

	if (ch->vol_set || en->gvol_acts || env || (ch->ip && ch->fading)) {
		ch->gvol = en->gvol;
		ch->heard_fade = ch->fade;
		if (!env)
			ch->env_level = 64;
	}
	ch->vol_set = 0;
}

/* Whether an XM's cell does nothing at all */
static int blank_cell(const struct bass_cell *c)
{
	int i;

	for (i = 0; i < c->ncmd; i++)
		switch (c->cmd[i][0]) {
		case BC_ARPEGGIO: case BC_XMVCSLIDE: case BC_XMVCFINE: case BC_XMVCPANSLIDE: case BC_XMVCVIBSPEED:
			if (!c->cmd[i][1])
				break;
			/* fall through */
		default:
			return 0;
		}
	return !c->note && !c->instr;
}

/* After tick 0 a blank cell has nothing to do, which is most channels' lot on most ticks */
static void cell_or_blank_tick(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	if (tick > 0 && !ch->cell.ncmd && !ch->delayed && !ch->av_on && !ch->stop_next) {
		ch->again = !first;
		end_tick_offsets(en, ch);
	} else {
		channel_cell_tick(en, ch, tick, first);
	}
}

void bass_channel_tick(struct bass_engine *en, struct bass_chan *ch, int tick, int first)
{
	if (!is_xm(en)) {
		cell_or_blank_tick(en, ch, tick, first);
		return;
	}
	if (ch->vc_vib)
		ch->vib_ofs = ch->vc_ofs;
	cell_or_blank_tick(en, ch, tick, first);
	if (ch->vc_vib) {
		ch->vc_ofs = ch->vib_ofs;
		/* 2.0 plays a blank cell at the plain pitch, and 1.x does past the end of an MO3's
		 * track. The next cell that isn't blank has the offset back. */
		if (en->b & BASS_B_EFFECTS_1X ? ch->cell.past_track : blank_cell(&ch->cell))
			ch->vib_ofs = 0;
	}
	hear_level(en, ch);
}

/* ------------------------------------------------------------------------ */
/* Cells from outside the song (SPEC-edit 6) */

int bass_live_sample(const struct bass_engine *en, const struct bass_live *lv)
{
	const int n = lv->cell.note - 1, ins = lv->cell.instr;
	int s = lv->sample;

	if (n < 0 || n >= 120)
		return 0;
	if (lv->direct || !ins_mode(en))
		s = s ? s : ins;
	else if (ins && !s)
		s = ins <= en->ninstruments ? en->instruments[ins].sample[n] : 0;
	/* without an instrument the channel's last one plays */
	if (!ins && !lv->sample)
		return 1;
	return s > 0 && s <= en->nsmp && s <= en->nsamples && en->smp[s].data;
}

void bass_chan_init(const struct bass_engine *en, struct bass_chan *ch, int num, int vol, int pan)
{
	memset(ch, 0, sizeof(*ch));
	ch->num = num;
	ch->master = -1;
	ch->chvol = vol;
	bass_chan_pan(en, ch, pan);
	/* BASS's note 0 on a fresh channel: C-0, which for S3M is four
	 * octaves below the C that plays at the C4speed (our note 60) */
	ch->last_note = is_s3m(en) && !(en->flags & BASS_FMT_S3M_IN_MO3) ? 12 : 0;
	ch->start_note = ch->last_note;
	ch->gvol = en->gvol;
	ch->env_level = 64;
	ch->env[0].next = ch->env[1].next = XM_ENV_NEVER;
	ch->cutoff = 127;
	ch->e6x_order = -1;
	ch->keyoff_tick = -1;
}

void bass_set_cell(struct bass_chan *ch, const struct bass_cell *cell)
{
	ch->cell = *cell;
	ch->trem_before = ch->trem_here;
	ch->trem_here = 0;
	ch->no_sample = 0;
	ch->delay = cell_delay(ch, cell);
	ch->delayed = ch->delay >= 0;
	if (ch->delay < 0)
		ch->delay = 0;
	ch->keyoff_tick = -1;
}

void bass_live_replace(struct bass_engine *en, struct bass_chan *ch)
{
	ch->row_vol = ch->vol;
	ch->row_trem = ch->trem_ofs;
	ch->row_pan = ch->pan;
	ch->row_panbr = ch->panbr_on;
	old_note_action(en, ch, 0);
	if (ch->front)
		ch->v.on = 0;
}

void bass_live_begin(struct bass_chan *ch, struct bass_live *lv)
{
	lv->state = BASS_LIVE_RUNNING;
	lv->tick = 0;
	bass_set_cell(ch, &lv->cell);
}

void bass_live_run(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv)
{
	const int reps = en->reps;

	en->live = lv;
	en->reps = 0;
	bass_channel_tick(en, ch, lv->tick, 1);
	en->live = NULL;
	en->reps = reps;
	/* the number was a sample's, so the channel has no instrument to go on with */
	if (lv->direct && ins_mode(en))
		ch->ins = 0;
	if (ch->id == lv->id && ch->v.on)
		lv->sounded = 1;
}

void bass_live_let_go(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv)
{
	if (lv->sounded && lv->end)
		bass_end_note(en, ch, lv->end - 1);
	if (lv->sounded)
		lv->end = 0;
}

void bass_live_stop(struct bass_chan *ch, struct bass_live *lv)
{
	static const struct bass_cell none;

	lv->state = BASS_LIVE_NONE;
	bass_set_cell(ch, &none);
}

void bass_live_step(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv)
{
	bass_live_let_go(en, ch, lv);
	if (++lv->tick >= en->speed)
		bass_live_stop(ch, lv);
}

void bass_end_note(struct bass_engine *en, struct bass_chan *ch, int how)
{
	if (how == TABBY_NOTE_RELEASE) {
		if (ch->master >= 0)
			bg_note_off(ch);
		else
			note_off(en, ch, 0, 1);
	} else if (how == TABBY_NOTE_FADE_OUT && ins_mode(en) && fade_rate(en, ch)) {
		ch->fading = 1;
	} else {
		bass_voice_stop(en, ch, 1);
	}
}
