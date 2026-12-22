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

#include "geom/f64/f64.h"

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
 * ln, sin and the powers of two come from geom's f64 module, which gives
 * the same bits on every platform. The arguments are formed in double the
 * way BASS forms them. */

static double m_ln(int n) { return geom_f64_log((double)n); }
static double m_sin(int i) { return geom_f64_sin(i * 0.024736950028266088); }

/* 2^(-k / 12) */
static double m_arp(int k) { return geom_f64_exp2(-k / 12.0); }

/* 2^(-(pe - 1024) / 768) */
static double m_penv(int pe) { return geom_f64_exp2(-(double)(pe - 1024) / 768.0); }

/* 2^(r * C1), C1 a float; 2.x resonance */
static double m_res_c1(int r) { return geom_f64_exp2((double)r * (double)-0.031143074855208397f); }

/* 2^(-r * C); 1.x resonance */
static double m_res_c(int r) { return geom_f64_exp2(-(double)r * 0.031143076087580063); }

/* 2^(x * C2) and 2^(x * C3), C2 and C3 floats; 2.x cutoff */
static double m_cut_c2(int x) { return geom_f64_exp2((double)x * (double)-0.0416666679084301f); }
static double m_cut_c3(int x) { return geom_f64_exp2((double)x * (double)-0.05000000074505806f); }

/* 2^(-x / 24) and 2^(-x / 120); 1.x cutoff */
static double m_cut_24(int x) { return geom_f64_exp2(-(double)x / 24.0); }
static double m_cut_120(int x) { return geom_f64_exp2(-(double)x / 120.0); }

/* The two that a note asks for every tick, kept for the next one: a pitch
 * envelope is often on a level stretch, and an arpeggio has 16 offsets */
static double penv_factor(struct bass_chan *ch, int pe)
{
	if (pe != ch->penv || ch->penv_factor == 0) {
		ch->penv = pe;
		ch->penv_factor = m_penv(pe);
	}
	return ch->penv_factor;
}

static double arp_factor(struct bass_engine *en, int k)
{
	if (en->arp[k] == 0)
		en->arp[k] = m_arp(k);
	return en->arp[k];
}

/* A double to int32_t, truncated, with values outside the range going to the
 * nearest end as the reference build's arm64 conversion does */
static int32_t to_i32(double x)
{
	if (x >= 2147483647.0)
		return INT32_MAX;
	if (x <= -2147483648.0)
		return INT32_MIN;
	if (x != x)
		return 0;
	return (int32_t)x;
}

/* ------------------------------------------------------------------------ */
/* gain and pan */

/* BASS 1.x: n = max(nch, 6) in the logarithm and the divisor, a constant
 * of -44, and no plugin factor */
static int gain_1x(int amp, int level, int nch, int *n)
{
	*n = MAX(nch, 6);
	return (int)(20.0 * m_ln(*n) + (double)amp + (double)level - 64.0 + 20.0);
}

void bass_gain_law(uint32_t b, uint32_t flags, int amp, int level, int nch, int *x_out, int *shift, int *multiplier)
{
	const int first = (b & BASS_B_GAIN_1X) != 0;
	const int plugins = !first && (flags & BASS_FMT_PLUGINS) != 0;
	int n = MAX(nch, 0) + 3, x, m;

	if (first)
		x = gain_1x(amp, level, nch, &n);
	else
		x = (int)(m_ln(n) * 20.0 + (double)(amp + level - 40));
	if (plugins)
		x += 20;
	if (x < 0)
		x = 0;
	m = 400 + ((x % 20) + 1) * 400 / 20;
	if (plugins)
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

static int note_period(const struct bass_engine *en, int n, const struct bass_chan *ch)
{
	const uint32_t t = ch->e5_tune ? ch->e5_tune : ch->si ? ch->si->tune : 8363;
	const uint32_t fl = en->flags;

	if (n < 0)
		n = 0;
	if (fl & BASS_FMT_LINEAR)
		return (145 - n) * 64 - ((int32_t)t >> 1);
	if (is_mtm(en)) {
		/* FT2's Amiga table. The finetune has no finer steps than the
		 * table's, so the last entry needs no next one. */
		const uint32_t j = (t >> 4) + 8 * (uint32_t)(n % 12);
		return j < 112 ? bass_amiga_table[j] >> (n / 12) : 0;
	}
	if ((fl & BASS_FMT_NOTXM) && !(fl & BASS_FMT_MOD)) {
		/* IT and S3M without linear slides: from the C5speed */
		double p;
		if (!t)
			return 0;
		p = (double)bits_float(en->pow_bits[768 - 64 * (n % 12)]) * 229079296.0 / (double)t;
		return (int)p >> (n / 12);
	} else {
		/* XM without linear slides and MOD: FT2's Amiga table */
		const int j = (int)(t >> 4) + 8 * (n % 12);
		const int f = t & 15;
		int a, b;
		if (j < 0 || j + 1 >= 112)
			return 0;
		a = bass_amiga_table[j];
		b = bass_amiga_table[j + 1];
		return (a + (b - a) * f / 16) >> (n / 12);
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
			sh = 28 - x / 768;
			freq = (sh >= 0) ? (int)(en->lin_table[x % 768] >> MIN(sh, 31)) : 0x7FFFFFFF;
		} else {
			x = 9216 - period;
			if (x < 0)
				return 0;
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
	double s = (double)(float)freq * 32768.0 / (double)(float)rate;
	s = nearbyint(s);
	if (s < 0 || s > 2147483647.0)
		return 0x7FFFFFFF;
	return (int32_t)s;
}

/* ------------------------------------------------------------------------ */
/* envelopes */

/* BASS's 32-bit sum: a damaged file's node values go past the range */
static int32_t wrap_add(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a + (uint32_t)b);
}

static void env_slope(struct env_state *e, const struct bass_env *env)
{
	const int n = e->node;
	if (n + 1 < env->nodes && env->x[n + 1] > env->x[n])
		/* BASS's 32-bit product, which wraps for a step of 32768 or more */
		e->slope = (int32_t)((uint32_t)((int32_t)env->y[n + 1] - env->y[n]) << 16)
			/ ((int32_t)env->x[n + 1] - env->x[n]);
	else
		e->slope = 0;
}

static void env_jump(struct env_state *e, const struct bass_env *env, int node)
{
	e->node = node;
	e->pos = env->x[node];
	e->value = (int32_t)env->y[node] * 65536;
	env_slope(e, env);
}

static void env_reset(struct env_state *e, const struct bass_env *env)
{
	e->ended = 0;
	if (env->nodes)
		env_jump(e, env, 0);
	else
		e->pos = e->node = e->value = e->slope = 0;
}

/* The value to use this tick, then one tick on.
 *
 * XM: pos moves on a tick, the node's slope is added to the 16.16 value,
 * and on reaching the next node the value becomes that node's. At the end
 * of the loop in use (the sustain point while the key is down, else the
 * loop) pos goes straight back to the loop's start and its value.
 *
 * The other formats (IT): see env_tick_it. */
static int env_tick_xm(struct env_state *e, const struct bass_env *env, int keyon)
{
	const int value = e->value >> 16;
	int ls = -1, le = -1;

	if (keyon && (env->flags & BASS_ENV_SUSTAIN)) {
		ls = env->sus_start;
		le = env->sus_start;
	} else if (env->flags & BASS_ENV_LOOP) {
		ls = env->loop_start;
		le = env->loop_end;
	}
	if (le >= env->nodes || ls > le)
		ls = le = -1;
	if (e->node + 1 >= env->nodes && le < 0) {
		e->ended = 1;
		return value;
	}
	e->pos++;
	if (le >= 0 && e->pos >= env->x[le])
		env_jump(e, env, ls);
	else if (e->node + 1 < env->nodes && e->pos >= env->x[e->node + 1])
		env_jump(e, env, e->node + 1);
	else
		e->value = wrap_add(e->value, e->slope);
	if (e->node + 1 >= env->nodes && le < 0)
		e->ended = 1;
	return value;
}

/* IT envelopes: the value used is the 16.16 value as it stands, then
 *  1. with the sustain loop on and the key down, pos at the sustain end's x
 *     jumps to the sustain start;
 *  2. otherwise, short of the next node, pos at or past the loop end's x
 *     jumps to the loop start;
 *  3. otherwise (at the next node) the sustain loop, then (unless the
 *     sustain loop holds) the loop, may jump as above; failing both the
 *     envelope moves to the next node, taking its value exactly;
 *  4. without a jump, pos and the value step on.
 * So a node's own value only shows one tick after its x, and a loop from
 * node a to node b runs x_b - x_a + 1 ticks per cycle. */
static int env_tick_it(struct env_state *e, const struct bass_env *env, int keyon)
{
	const int value = e->value >> 16;
	const int n = e->node;
	const int sus = keyon && (env->flags & BASS_ENV_SUSTAIN) && env->sus_end < env->nodes
		&& env->sus_start <= env->sus_end;
	const int loop = (env->flags & BASS_ENV_LOOP) && env->loop_end < env->nodes
		&& env->loop_start <= env->loop_end;

	if (sus && e->pos == env->x[env->sus_end]) {
		env_jump(e, env, env->sus_start);
		return value;
	}
	if (n + 1 < env->nodes && e->pos < env->x[n + 1]) {
		if (loop && e->pos >= env->x[env->loop_end]) {
			env_jump(e, env, env->loop_start);
			return value;
		}
	} else {
		if (sus && e->pos >= env->x[env->sus_end]) {
			env_jump(e, env, env->sus_start);
			return value;
		}
		if (!sus && loop && e->pos >= env->x[env->loop_end]) {
			env_jump(e, env, env->loop_start);
			return value;
		}
		if (n + 1 < env->nodes) {
			e->node = n + 1;
			e->value = (int32_t)env->y[n + 1] * 65536;
			env_slope(e, env);
		}
		if (e->node + 1 >= env->nodes)
			e->ended = 1;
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

static int env_tick(struct env_state *e, const struct bass_env *env, int keyon, int xm)
{
	if (env->nodes < 2)
		return e->value >> 16;
	return xm ? env_tick_xm(e, env, keyon) : env_tick_it(e, env, keyon);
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
	if (s->sus && ch->keyon) {
		v->lmode = s->sus;
		v->lstart = s->sus_start;
		v->lend = s->sus_end;
	} else if (s->loop) {
		v->lmode = s->loop;
		v->lstart = s->loop_start;
		v->lend = s->loop_end;
	}
}

/* The fade-out of a voice that's about to be replaced or stopped: 220
 * frames down from where it is, mixed now into the frames about to be
 * output. */
static void fade_ahead(struct bass_engine *en, struct bass_chan *ch)
{
	struct bass_voice t;
	const int len = RAMP_FRAMES(en->rate);
	int n;

	if (!ch->v.on || !(en->b & (BASS_B_RAMP | BASS_B_RAMPS)) || !(en->b & BASS_B_FADE_AHEAD))
		return;
	if (!ch->v.cur[0] && !ch->v.cur[1])
		return;
	/* the fade mixes a copy of the voice, so a muted one changes nothing
	 * by leaving it out */
	if (bass_chan_muted(en, ch))
		return;
	t = ch->v;
	t.inc[0] = -(t.cur[0] / len);
	t.inc[1] = -(t.cur[1] / len);
	t.ramp_left = len;
	/* past the frames that wait to be delivered */
	n = MIN(len, en->acc_frames - en->pending);
	bass_mix_voice(en, &t, en->acc + en->pending * en->chans, n);
	en->acc_used = MAX(en->acc_used, en->pending + n);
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

/* Whether the cell that runs names a sample where the song's cells name an
 * instrument, which a note from outside can */
static int direct(const struct bass_engine *en)
{
	return en->live && en->live->direct;
}

/* the sample and note an instrument plays for a pattern note */
static int map_note(const struct bass_engine *en, int ins, int n, int *note)
{
	*note = n;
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
 * then the random pan (pan); the pan-only pass skips the volume. */
static void note_pass(struct bass_engine *en, struct bass_chan *ch, int vol, int pan)
{
	const struct bass_instrument *ip = ch->ip;
	const struct bass_sample_info *si = ch->si;

	if (!ip)
		return;
	if (vol) {
		ch->sgv = (si ? si->global_volume : 64) * ip->global_volume >> 7;
		if (ip->vol_swing)
			ch->sgv = (100 - bass_rand(en) % ip->vol_swing) * ch->sgv / 100;
	}
	/* the pan starts from the sample's default pan, else the instrument's,
	 * else the channel's own (the one pan effects set) */
	if (pan) {
		int base = ch->chpan, surround = ch->surround;
		if (si && si->pan >= 0)
			base = si->pan, surround = 0;
		else if (ip->pan >= 0)
			base = ip->pan, surround = 0;
		if (!surround)
			ch->pan = ip->pan_swing ? random_pan(en, base, ip->pan_swing) : base;
		/* the pitch-pan offset from the note the channel has now; it
		 * stays until the next pass that sets the pan (or S8x) */
		ch->ppan = ip->pps ? (ch->note - ip->ppc) * ip->pps / 2 : 0;
	}
}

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

void bass_voice_follow_instrument(struct bass_engine *en, struct bass_chan *ch, const struct bass_instrument *was)
{
	const struct bass_instrument *ip = ch->ip;
	int k;

	for (k = 0; k < 3; k++) {
		struct env_state *e = &ch->env[k];

		/* one that S7x switched stays so */
		if ((was->env[k].flags ^ ip->env[k].flags) & BASS_ENV_ON)
			ch->env_off[k] = 0;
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
		const int full = ch->si ? ch->si->global_volume : 64, had = full * was->global_volume >> 7;

		/* a random volume keeps its share, as for a sample's */
		if (!had || ch->sgv == had)
			ch->sgv = full * ip->global_volume >> 7;
		else if (ch->sgv < had)
			ch->sgv = ch->sgv * ip->global_volume / was->global_volume;
	}
	if (was->pps != ip->pps || was->ppc != ip->ppc)
		ch->ppan = ip->pps ? (ch->note - ip->ppc) * ip->pps / 2 : 0;
	if (was->pan != ip->pan && ip->pan >= 0) {
		ch->pan = ip->pan;
		ch->surround = 0;
	}
	if (was->cutoff != ip->cutoff && (ip->cutoff & 0x80))
		ch->cutoff = ip->cutoff & 0x7F;
	if (was->resonance != ip->resonance && (ip->resonance & 0x80))
		ch->resonance = ip->resonance & 0x7F;
	if (was->cutoff != ip->cutoff || was->resonance != ip->resonance)
		filter_update(en, ch, -1);
}

static int play_note_number(const struct bass_engine *en, const struct bass_chan *ch, int n)
{
	/* a MOD's or MTM's own samples have none */
	if ((is_xm(en) || is_mod(en) || is_mtm(en)) && ch->si)
		n += ch->si->relnote;
	return n;
}

static void apply_zxx(struct bass_engine *en, struct bass_chan *ch, int p);

/* note off for a background voice: released, and fading unless a volume
 * envelope without a loop is still to run its course */
static void bg_note_off(struct bass_chan *b)
{
	b->keyon = 0;
	voice_set_loop(b);
	if (!b->ip || !(b->ip->env[0].flags & BASS_ENV_ON) || (b->ip->env[0].flags & BASS_ENV_LOOP))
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
		b->vol = CLAMP(ch->row_vol + ch->trem_ofs, 0, 64);
		b->trem_ofs = 0;
		b->pan = ch->row_pan;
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
	nna = (it_ins_mode(en) && ch->voice_ip && !gxx_restart) ? ch->nna : 0;
	if (nna == 0) {
		/* the voice itself is restarted by the new note */
		fade_ahead(en, ch);
	} else if (CLAMP(ch->row_vol + ch->trem_ofs, 0, 64) && ch->chvol && ch->sgv && ch->v.smp) {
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
	/* 1.x keeps the history over new notes in sample mode */
	if (!(en->b & BASS_B_FILTER_1X) || (en->flags & BASS_FMT_INSTRUMENTS))
		v->fy1[0] = v->fy1[1] = v->fy2[0] = v->fy2[1] = 0;
	voice_set_loop(ch);
	ch->new_note = 1;
}

/* a new note on the channel; returns 0 if it plays nothing */
static int trigger_note(struct bass_engine *en, struct bass_chan *ch, int n, int with_instr, uint32_t offset,
	int have_offset, int gxx_restart)
{
	int note, smpnum, i;
	const struct bass_sample_info *si;
	const struct bass_smp *s;

	smpnum = map_note(en, ch->ins, n, &note);
	si = sample_info(en, smpnum);
	if (!si || smpnum <= 0 || smpnum > en->nsmp || !en->smp[smpnum].data) {
		if (is_it(en) && ins_mode(en) && ch->v.on)
			return 0; /* an empty note map slot does nothing */
		if (!si)
			return 0;
	}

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
			case 1: dup = b->last_note == n; break;
			case 2: dup = same_smp(en, b, smpnum); break;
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

	ch->id = en->live ? en->live->id : 0;
	ch->smpnum = smpnum;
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
		else if ((is_it(en) || is_s3m(en) || is_mod(en)) && s->loop)
			offset = s->loop_start;
		else
			offset = 0xFFFFFFFF;
	}

	ch->keyon = 1;
	ch->fading = 0;
	ch->fade = bass_full_fade(en);
	ch->nna = ch->ip ? ch->ip->nna : 0;
	ch->period = note_period(en, play_note_number(en, ch, note), ch);
	ch->vib_ofs = ch->arp_ofs = 0;
	ch->vc_vib = 0;
	if (is_xm(en) ? !(ch->vib_wave & 4) : !(en->b & BASS_B_VIBRATO_1X) && !is_mtm(en))
		ch->vib_pos = 0;
	if (is_xm(en) && !(ch->trem_wave & 4))
		ch->trem_pos = 0;
	/* autovibrato: the position starts one step into the cycle */
	ch->av_pos = 0;
	ch->av_acc = 0;
	ch->av_ofs = 0;
	if (is_it(en)) {
		ch->av_on = si && si->vib_rate && si->vib_depth;
		if (ch->av_on)
			ch->av_pos = si->vib_rate;
	}
	if (ch->ip && is_xm(en)) {
		ch->av_pos = ch->ip->vib_rate;
		ch->av_sweep = ch->ip->vib_sweep;
	}

	/* in IT instrument mode the sample global volume comes from the
	 * note-start passes (note_passes) */
	if (!it_ins_mode(en) || !ch->ip)
		ch->sgv = si ? si->global_volume : 64;

	/* envelopes restart unless they carry */
	if (ch->ip) {
		for (i = 0; i < 3; i++)
			if (!(ch->ip->env[i].flags & BASS_ENV_CARRY) || !with_instr)
				env_reset(&ch->env[i], &ch->ip->env[i]);
	}
	if (is_it(en) && ch->ip) {
		if (ch->ip->cutoff & 0x80)
			ch->cutoff = ch->ip->cutoff & 0x7F;
		if (ch->ip->resonance & 0x80)
			ch->resonance = ch->ip->resonance & 0x7F;
	}

	/* An XM instrument with "mute computer" leaves the voice's sample,
	 * position and loop alone: a sounding voice carries on at the new
	 * pitch and volume, with the note-on ramp. */
	if (is_xm(en) && ch->ip && ch->ip->mute) {
		if (ch->v.on) {
			ch->v.cur[0] = ch->v.cur[1] = 0;
			ch->v.inc[0] = ch->v.inc[1] = 0;
			ch->v.ramp_left = 0;
			ch->new_note = 1;
		}
		return 1;
	}
	if (offset == 0xFFFFFFFF) {
		ch->v.on = 0;
		return 1;
	}
	start_voice(en, ch, smpnum, offset);
	ch->voice_ip = ch->ip;
	ch->voice_ins = ch->ins;
	if (en->played && ch->v.on) {
		tabby_played_mark(en->played, TABBY_PLAYED_SAMPLES, (uint32_t)smpnum);
		tabby_played_mark(en->played, TABBY_PLAYED_INSTRUMENTS, ch->ip ? (uint32_t)ch->ins : 0);
	}
	/* 1.x starts an IT channel's tremor count again with each note; 2.x
	 * keeps counting across notes */
	if ((en->b & BASS_B_EFFECTS_1X) && is_it(en))
		ch->tremor = 0;
	if (ch->v.on && is_it(en))
		filter_update(en, ch, -1);
	return 1;
}

/* The volume and pan an instrument number resets. In IT instrument mode
 * the pan is only reset by a note that starts (pan 0). */
static void instrument_defaults(struct bass_engine *en, struct bass_chan *ch, int n, int pan)
{
	int note, smpnum;
	const struct bass_sample_info *si;

	smpnum = map_note(en, ch->ins, (n >= 0) ? n : ch->last_note, &note);
	si = sample_info(en, smpnum);
	if (!si && !is_xm(en))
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

/* An MTM's tremolo volume goes when something else sets the volume. Everywhere
 * else it lasts one tick. */
static void drop_tremolo(const struct bass_engine *en, struct bass_chan *ch)
{
	if (is_mtm(en))
		ch->trem_ofs = ch->trem_set = 0;
}

static void note_off(struct bass_engine *en, struct bass_chan *ch, int with_instr)
{
	/* every format without the IT flag: without a volume envelope and an
	 * instrument number on the row the volume drops to 0 over a short ramp */
	if (!is_it(en)) {
		ch->keyon = 0;
		if (ch->ip && (ch->ip->env[0].flags & BASS_ENV_ON)) {
			ch->fading = 1;
		} else {
			ch->fading = 1;
			if (!with_instr) {
				ch->vol = 0;
				ch->short_ramp = 1;
				drop_tremolo(en, ch);
			}
		}
		return;
	}
	if (!(en->flags & BASS_FMT_INSTRUMENTS)) {
		ch->keyon = 0;
		return;
	}
	ch->keyon = 0;
	if (ch->v.on && ch->v.smp && ch->v.smp->sus && ch->v.lmode) {
		const struct bass_smp *s = ch->v.smp;
		/* the sustain loop lets go: on into the normal loop */
		if (s->loop) {
			ch->v.lmode = s->loop;
			ch->v.lstart = s->loop_start;
			ch->v.lend = s->loop_end;
			if (ch->v.pos >= s->loop_end)
				ch->v.pos = s->loop_start;
		} else {
			ch->v.lmode = 0;
		}
		if (ch->v.step < 0)
			ch->v.step = -ch->v.step;
	}
	if (!ch->ip || !(ch->ip->env[0].flags & BASS_ENV_ON) || (ch->ip->env[0].flags & BASS_ENV_LOOP))
		ch->fading = 1;
}

/* ------------------------------------------------------------------------ */
/* the IT filter */

static void filter_update(struct bass_engine *en, struct bass_chan *ch, int env_value)
{
	struct bass_voice *v = &ch->v;
	const int ext = (en->flags & BASS_FMT_EXTFILTER) != 0;
	int cutoff = ch->cutoff;
	const float rk = (float)en->rate * 0.0012169999536126852f;
	float d, E;
	double c, cd, g, B;
	uint32_t key;

	if (env_value >= 0) {
		cutoff = cutoff * env_value / 2049;
		if (cutoff == 127 && env_value >= 2048)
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
	v->frate = en->rate;
	/* the tables: the exponent is the value times a single-precision
	 * factor, kept unrounded (exact in double), the power in double, one
	 * rounding to single at the end */
	if (en->b & BASS_B_FILTER_1X) {
		/* 1.x: the tables in double with double constants, stored as
		 * single; the extended range's cutoff stays in double */
		const float cb = (float)(m_cut_24(cutoff) * (double)en->rate * 0.001217);
		d = (float)m_res_c(ch->resonance);
		if (ext) {
			c = (double)cb * m_cut_120(cutoff);
			if (c < 0.5)
				c = 0.5;
		} else {
			c = cb;
		}
	} else {
		d = (float)m_res_c1(ch->resonance);
		if (ext) {
			double cc = (double)rk * m_cut_c3(cutoff);
			c = (float)((cc < 0.5) ? 0.5 : cc);
		} else {
			c = (float)((double)rk * m_cut_c2(cutoff));
		}
	}
	E = (float)(c * c);
	cd = c * d;
	if (ext) {
		const float D = (float)((2.0 * d - (1.0 - 2.0 * d) / c) * c);
		g = 1.0 / (((double)E + D) + 1.0);
		B = ((double)E + E) + D;
	} else {
		g = 1.0 / ((cd + E) + d);
		B = (((double)E + E) + (double)(float)cd) + d - 1.0;
	}
	v->fa0 = (float)(v->highpass ? 1.0 - g : g);
	v->fb1 = (float)(B * g);
	v->fb2 = (float)((1.0 - g) - B * g);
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

	if (!ch->av_on || !si)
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

void bass_voice_update(struct bass_engine *en, struct bass_chan *ch)
{
	const struct bass_instrument *ip = ch->ip;
	const int xm = is_xm(en), it = is_it(en);
	int vol, vv, pan, period, e, sep_surround = 0;

	if (!ch->v.on)
		return;

	/* volume */
	if (ch->fading && ip && ins_mode(en)) {
		ch->fade -= (int32_t)ip->fadeout;
		if (ch->fade <= 0) {
			/* IT: this tick ramps down to 0 like any other volume
			 * change, and the voice stops silently when the next tick
			 * starts */
			ch->fade = 0;
			if (it)
				ch->stop_next = 1;
		}
	}
	vol = ch->vol + ch->trem_ofs;
	/* an MTM's sample volume can be above 64, until something works one out */
	if (!is_mtm(en) || ch->trem_set)
		vol = CLAMP(vol, 0, 64);
	if (it) {
		uint32_t u = (uint32_t)en->gvol * (uint32_t)vol * (uint32_t)ch->fade;
		vv = (int)(((uint32_t)ch->chvol * (uint32_t)ch->sgv * (u >> 9)) >> 17);
	} else {
		vv = (int)(((uint32_t)en->gvol * (uint32_t)vol * (uint32_t)ch->fade) >> 13);
	}
	if (ip && ins_mode(en) && (ip->env[0].flags & BASS_ENV_ON) && !ch->env_off[0]) {
		e = env_tick(&ch->env[0], &ip->env[0], ch->keyon, xm);
		vv = e * vv >> 6;
		if (it && ch->env[0].ended) {
			ch->fading = 1;
			/* a last value of 0 stops the voice with the 220-frame
			 * fade from where the last tick left it */
			if (ip->env[0].y[ip->env[0].nodes - 1] == 0) {
				bass_voice_stop(en, ch, 1);
				return;
			}
		}
	}
	ch->vv = vv;

	/* pan */
	pan = ch->pan;
	if (ip && ins_mode(en) && (ip->env[1].flags & BASS_ENV_ON) && !ch->env_off[1]) {
		const int pe = env_tick(&ch->env[1], &ip->env[1], ch->keyon, xm);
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
	if (ip && ins_mode(en) && (ip->env[2].flags & BASS_ENV_ON) && !ch->env_off[2]) {
		const int pe = env_tick(&ch->env[2], &ip->env[2], ch->keyon, xm);
		if (ip->env[2].flags & BASS_ENV_FILTER) {
			filter_update(en, ch, pe);
		} else if (en->flags & BASS_FMT_LINEAR) {
			period -= pe - 1024;
		} else {
			period = to_i32((double)period * penv_factor(ch, pe));
		}
	}

	/* autovibrato: XM's runs here, IT's in the channel's pass of the tick
	 * (it_autovibrato), which background voices keep the last offset of */
	if (xm && ip && ip->vib_depth && ip->vib_rate) {
		const int u = ch->av_pos & 127, first = ch->av_pos < 128;
		int w, d;
		switch (ip->vib_type & 3) {
		default: case 0: w = bass_sine_table[u]; break;
		case 1: w = 256; break;
		case 2: w = first ? -2 * u : -(256 - 2 * u); break;
		case 3: w = first ? 2 * u : 256 - 2 * u; break;
		}
		d = ip->vib_depth * w >> 8;
		if (ch->av_sweep > 0) {
			ch->av_sweep--;
			d = (ip->vib_sweep - ch->av_sweep) * d / ip->vib_sweep;
		}
		if (first)
			d = -d;
		period += d;
		ch->av_pos = (ch->av_pos + ip->vib_rate) & 255;
	} else if (it && ch->av_ofs) {
		const int d = ch->av_ofs;
		if (en->flags & BASS_FMT_LINEAR) {
			period += d;
		} else {
			const double f = (double)bits_float(en->pow_bits[MIN(abs(d), 768)]);
			period = (int)((d > 0) ? period * f : period / f);
		}
	}

	ch->freq = period_freq(en, period, ch->si ? ch->si->tune : 0);
	if (!(en->flags & BASS_FMT_LINEAR) && (en->flags & BASS_FMT_NOTXM) && period < 1
	    && !(en->flags & BASS_FMT_MODPLUG)) {
		bass_voice_stop(en, ch, 0);
		return;
	}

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
			v->inc[0] = (int32_t)((uint32_t)tgt[0] - (uint32_t)v->cur[0]) / len;
			v->inc[1] = (int32_t)((uint32_t)tgt[1] - (uint32_t)v->cur[1]) / len;
			v->ramp_left = (v->inc[0] || v->inc[1]) ? len : 0;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* effects */

/* Dxy, Nxy, Wxy: returns the change on this tick */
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
	if (is_s3m(en))
		return (tick || fast) ? -lo : 0;
	return 0;
}

/* The period nearest to this one that a note has. Of two as near it's the
 * lower note's. */
static int nearest_note(const struct bass_engine *en, const struct bass_chan *ch, int period)
{
	int n, best = note_period(en, 0, ch);

	for (n = 1; n < 120; n++) {
		const int p = note_period(en, n, ch);

		if (abs(p - period) < abs(best - period))
			best = p;
	}
	return best;
}

static void porta_to(const struct bass_engine *en, struct bass_chan *ch, int speed)
{
	/* only an MTM's slides have glissando */
	const int gliss = is_mtm(en) && ch->glissando;

	if (!ch->target || !speed)
		return;
	if (gliss && ch->gliss_exact)
		ch->period = ch->gliss_exact;
	if (ch->period < ch->target) {
		ch->period += speed;
		if (ch->period > ch->target)
			ch->period = ch->target;
	} else if (ch->period > ch->target) {
		ch->period -= speed;
		if (ch->period < ch->target)
			ch->period = ch->target;
	}
	if (gliss) {
		ch->gliss_exact = ch->period;
		ch->period = nearest_note(en, ch, ch->period);
	}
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
		/* XM, MOD, S3M: the last offset stays. In an MTM it's the last one a
		 * vibrato worked out, however many rows back. */
		if (is_mtm(en))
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
	if (is_mtm(en))
		ch->vib_store = ch->vib_ofs;
	if (!it)
		ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
}

static void do_tremolo(struct bass_engine *en, struct bass_chan *ch, int tick)
{
	const int it = is_it(en);
	const int itnew = it && (en->flags & BASS_FMT_ITNEW);
	int w, v;

	if (!tick && !itnew)
		return;
	w = waveform(en, ch->trem_wave, ch->trem_pos, itnew, it, 1);
	v = (ch->trem_depth * abs(w)) >> ((it || is_s3m(en)) ? 7 : 6);
	ch->trem_ofs = (w < 0) ? -v : v;
	ch->trem_set = 1;
	ch->trem_pos = (ch->trem_pos + ch->trem_speed) & 255;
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

static void retrigger(struct bass_engine *en, struct bass_chan *ch)
{
	if (!ch->smpnum)
		return;
	fade_ahead(en, ch);
	start_voice(en, ch, ch->smpnum, 0);
}

/* the effects of a cell on one tick; tick 0 is the row's first */
static void channel_effects(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int tick,
	int first)
{
	const int it = is_it(en), xm = is_xm(en), mtm = is_mtm(en);
	const uint32_t fl = en->flags;
	/* the tick for slides: when an MTM's row repeats, its tick 0 is one of them */
	const int moving = tick ? tick : mtm && !first;
	int i, has_vib = 0;

	if (!c->ncmd) {
		ch->arp_ofs = 0;
		if (!mtm)
			ch->trem_ofs = 0;
		if (!tick && !(xm && ch->vc_vib))
			ch->vib_ofs = 0;
		return;
	}

	/* arpeggio, tremolo and tremor act on one tick at a time */
	ch->arp_ofs = 0;
	if (!mtm)
		ch->trem_ofs = 0;

	for (i = 0; i < c->ncmd; i++) {
		int cmd = c->cmd[i][0], p = c->cmd[i][1];
		switch (cmd) {
		case BC_VOLUME:
			if (!tick && first) {
				ch->vol = MIN(p, 64);
				ch->short_ramp = 1;
				drop_tremolo(en, ch);
			}
			break;
		case BC_PAN:
			if (!tick && first && !(fl & BASS_FMT_PT)) {
				ch->pan = ch->chpan = p;
				ch->surround = 0;
			}
			break;
		case BC_VCSLIDE: {
			const int kind = p / 10;
			int amt = p % 10;
			if (amt)
				ch->mem_vc = amt;
			else
				amt = ch->mem_vc;
			if (!first)
				break;
			if (kind == 0 && !tick) ch->vol += amt;
			else if (kind == 1 && !tick) ch->vol -= amt;
			else if (kind == 2 && tick) ch->vol += amt;
			else if (kind == 3 && tick) ch->vol -= amt;
			ch->vol = CLAMP(ch->vol, 0, 64);
			break;
		}
		case BC_VCPORTADOWN:
		case BC_VCPORTAUP:
			if (!tick && p)
				ch->mem_ef = 4 * p;
			if (tick)
				ch->period += (cmd == BC_VCPORTADOWN ? 4 : -4) * ch->mem_ef;
			break;
		case BC_TONEPORTA:
			if (!tick) {
				if (p) {
					if (fl & BASS_FMT_GXXSHARES)
						ch->mem_ef = p;
					else
						ch->mem_g = p;
				}
			}
			if (moving) {
				porta_to(en, ch, 4 * ((fl & BASS_FMT_GXXSHARES) ? ch->mem_ef : ch->mem_g));
			}
			break;
		case BC_VIBRATO:
		case BC_FINEVIBRATO:
			if (!tick) {
				if (p >> 4)
					ch->vib_speed = 4 * (p >> 4);
				if (p & 15)
					ch->vib_depth = (cmd == BC_FINEVIBRATO) ? (p & 15) : 4 * (p & 15);
			}
			has_vib = 1;
			do_vibrato(en, ch, moving, first);
			break;
		case BC_XMVCVIBSPEED:
			if (!tick && p)
				ch->vib_speed = 4 * p;
			has_vib = 1;
			ch->vc_vib = 1;
			do_vibrato(en, ch, moving, first);
			break;
		case BC_XMVCVIBDEPTH:
			if (!tick && p)
				ch->vib_depth = 4 * p;
			has_vib = 1;
			ch->vc_vib = 1;
			do_vibrato(en, ch, moving, first);
			break;
		case BC_TONEPORTAVOL:
			if (moving)
				porta_to(en, ch, 4 * ch->mem_g);
			goto xm_volslide;
		case BC_VIBRATOVOL:
			has_vib = 1;
			do_vibrato(en, ch, moving, first);
			goto xm_volslide;
		case BC_XMVOLSLIDE:
		xm_volslide:
			if (!tick && p)
				ch->mem_a = p;
			if (tick || !first) {
				const int m = ch->mem_a;
				if (m >> 4)
					ch->vol += m >> 4;
				else
					ch->vol -= m & 15;
				ch->vol = CLAMP(ch->vol, 0, 64);
				drop_tremolo(en, ch);
			}
			break;
		case BC_TREMOLO:
			if (!tick) {
				if (p >> 4) ch->trem_speed = 4 * (p >> 4);
				if (p & 15) ch->trem_depth = p & 15;
			}
			do_tremolo(en, ch, moving);
			break;
		case BC_VOLSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_d = p;
			d = it_slide(en, ch->mem_d, tick);
			if (d) {
				ch->vol = CLAMP(ch->vol + d, 0, 64);
			}
			break;
		}
		case BC_CHANVOLSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_n = p;
			d = it_slide(en, ch->mem_n, tick);
			ch->chvol = CLAMP(ch->chvol + d, 0, 64);
			break;
		}
		case BC_GLOBALSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_w = p;
			d = it_slide(en, ch->mem_w, tick);
			if (!en->live)
				en->gvol = CLAMP(en->gvol + d, 0, 128);
			break;
		}
		case BC_XMGLOBALSLIDE:
			if (!tick && p)
				ch->mem_h = p;
			/* Under a pattern delay retail BASS skips tick 1 of the row's
			 * first play as well as tick 0, and slides on every tick of the
			 * repeats, tick 0 included. Seen in its renders of an EEx row
			 * with Hxy; the decomp's specs don't cover it. */
			if (!en->live && (en->reps ? (!first || tick >= 2) : tick != 0)) {
				const int m = ch->mem_h;
				en->gvol += (m >> 4) ? (m >> 4) : -(m & 15);
				en->gvol = CLAMP(en->gvol, 0, 64);
			}
			break;
		case BC_PORTADOWNIT:
		case BC_PORTAUPIT: {
			const int dir = (cmd == BC_PORTADOWNIT) ? 1 : -1;
			int m;
			if (!tick && p)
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
			if (!tick && p)
				*mem = p;
			if (tick || !first)
				ch->period += ((cmd == BC_PORTAUP) ? -4 : 4) * *mem;
			break;
		}
		case BC_XFINEUP:
		case BC_XFINEDOWN: {
			int *mem = (cmd == BC_XFINEUP) ? &ch->mem_x1 : &ch->mem_x2;
			if (!tick) {
				if (p & 15)
					*mem = p & 15;
				ch->period += ((cmd == BC_XFINEUP) ? -1 : 1) * *mem;
			}
			break;
		}
		case BC_ARPEGGIO: {
			int k, x, y;
			/* every tick of the row but tick 0 ramps short, J00 too */
			if (tick)
				ch->short_ramp = 1;
			if (it || is_s3m(en)) {
				if (!tick && p)
					ch->mem_j = p;
				p = ch->mem_j;
			}
			if (!p)
				break;
			x = p >> 4;
			y = p & 15;
			k = xm ? (en->speed - tick) % 3 : tick % 3;
			if (k < 0)
				k += 3;
			k = (k == 0) ? 0 : (k == 1) ? x : y;
			if (fl & BASS_FMT_LINEAR) {
				ch->arp_ofs = -64 * k;
			} else {
				ch->arp_ofs = (int)((double)ch->period * arp_factor(en, k)) - ch->period;
				/* 2.0's factor for an octave is a little under a half */
				if (mtm && k == 12 && !(en->b & BASS_B_PITCH_1X))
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
		case BC_GLOBALVOL:
			break; /* global, see row_globals() */
		case BC_RETRIG: {
			int y;
			if (!tick && p)
				ch->mem_q = p;
			y = ch->mem_q & 15;
			if (!y)
				y = 1;
			if (it) {
				/* The count only moves on Qxy rows: a note starting on
				 * one sets it to y, and every other tick of a Qxy row
				 * counts down while the voice sounds. */
				if (ch->new_note) {
					ch->retrig = y;
				} else if (ch->v.on && --ch->retrig <= 0) {
					ch->retrig = y;
					retrig_volume(ch, ch->mem_q >> 4);
					retrigger(en, ch);
				}
			} else if (tick && !(tick % y)) {
				retrig_volume(ch, ch->mem_q >> 4);
				retrigger(en, ch);
			}
			break;
		}
		case BC_XMRETRIG: {
			int y, k, others = 0;
			if (!tick && p) {
				if (p & 15) ch->mem_r = (ch->mem_r & 0xF0) | (p & 15);
				if (p >> 4) ch->mem_r = (ch->mem_r & 15) | (p & 0xF0);
			}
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
				retrig_volume(ch, ch->mem_r >> 4);
				retrigger(en, ch);
				for (k = 0; k < c->ncmd; k++)
					if (c->cmd[k][0] == BC_VOLUME)
						ch->vol = MIN(c->cmd[k][1], 64);
			}
			ch->retrig++;
			break;
		}
		case BC_TREMOR:
		case BC_XMTREMOR: {
			int on, off;
			if (!tick && p)
				ch->mem_i = p;
			on = ch->mem_i >> 4;
			off = ch->mem_i & 15;
			if (cmd == BC_XMTREMOR || !(fl & BASS_FMT_ITNEW)) {
				on++;
				off++;
			}
			if (!on) on = 1;
			if (!off) off = 1;
			/* XM tremor only counts on ticks other than 0; tick 0 keeps
			 * the state of the tick before */
			if (cmd != BC_XMTREMOR || tick) {
				ch->tremor_mute = ch->tremor % (on + off) >= on;
				ch->tremor++;
			}
			ch->trem_ofs = ch->tremor_mute ? -64 : 0;
			ch->short_ramp = 1;
			break;
		}
		case BC_CHANVOL:
			if (!tick)
				ch->chvol = MIN(p, 64);
			break;
		case BC_PANSLIDE: {
			int hi, lo;
			if (!tick && p)
				ch->mem_p = p;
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
			break;
		}
		case BC_XMPANSLIDE:
		case BC_XMVCPANSLIDE:
			if (cmd == BC_XMPANSLIDE && !tick && p)
				ch->mem_xp = p;
			if (cmd == BC_XMPANSLIDE)
				p = ch->mem_xp;
			if (tick) {
				ch->pan += (p >> 4) ? (p >> 4) : -(p & 15);
				ch->pan = CLAMP(ch->pan, 0, 255);
			}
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
			if (tick == ch->keyoff_tick && tick)
				note_off(en, ch, 0);
			break;
		case BC_ENVPOS:
			if (!tick && ch->ip) {
				int k;
				for (k = 0; k < 2; k++) {
					if (ch->ip->env[k].nodes)
						env_seek(&ch->env[k], &ch->ip->env[k], p);
				}
			}
			break;
		case BC_XMVCSLIDE:
			if (tick) {
				ch->vol += (p >> 4) ? (p >> 4) : -(p & 15);
				ch->vol = CLAMP(ch->vol, 0, 64);
			}
			break;
		case BC_XMVCFINE:
			if (!tick && first) {
				ch->vol += (p >> 4) ? (p >> 4) : -(p & 15);
				ch->vol = CLAMP(ch->vol, 0, 64);
			}
			break;
		case BC_XMEXTRA: {
			const int x = p & 15;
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
			case 4: if (!tick) ch->vib_wave = pick_wave(en, x); break;
			case 7: if (!tick) ch->trem_wave = pick_wave(en, x); break;
			case 8:
				if (!tick && mtm) {
					ch->pan = ch->chpan = 16 * x;
					ch->surround = 0;
				}
				break;
			case 9:
				if (x ? (moving && !(tick % x)) : !tick)
					retrigger(en, ch);
				break;
			case 0xA:
				if (!tick && (first || !xm)) {
					if (x) ch->mem_ea = x;
					ch->vol = MIN(ch->vol + ch->mem_ea, 64);
					drop_tremolo(en, ch);
				}
				break;
			case 0xB:
				if (!tick && (first || !xm)) {
					if (x) ch->mem_eb = x;
					ch->vol = MAX(ch->vol - ch->mem_eb, 0);
					if (mtm)
						ch->vol = MIN(ch->vol, 64);
					drop_tremolo(en, ch);
				}
				break;
			case 0xC:
				if (tick == x) {
					ch->vol = 0;
					/* an MTM's cut is a slide over the whole tick */
					if (!mtm)
						ch->short_ramp = 1;
					drop_tremolo(en, ch);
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
			if (!tick) {
				if (p)
					ch->mem_s = p;
				else
					p = ch->mem_s;
			} else if (!p) {
				p = ch->mem_s;
			}
			x = p & 15;
			switch (p >> 4) {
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
						else if (x == 1) { b->keyon = 0; voice_set_loop(b); }
						else b->fading = 1;
					}
					break;
				}
				case 3: case 4: case 5: case 6: ch->nna = x - 3; break;
				case 7: ch->env_off[0] = 1; break;
				case 8: ch->env_off[0] = 0; break;
				case 9: ch->env_off[1] = 1; break;
				case 10: ch->env_off[1] = 0; break;
				case 11: ch->env_off[2] = 1; break;
				case 12: ch->env_off[2] = 0; break;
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
				if (!tick && x == 1)
					ch->surround = 1;
				if (!tick && x == 0xE && ch->v.step < 0 && !(en->b & BASS_B_EFFECTS_1X))
					ch->v.step = -ch->v.step;
				if (!tick && x == 0xF && ch->v.step > 0 && !(en->b & BASS_B_EFFECTS_1X))
					ch->v.step = -ch->v.step;
				break;
			/* only IT offsets read it; in an S3M SAx is just the S command
			 * a later S00 repeats */
			case 0xA: if (!tick) ch->mem_ohigh = x; break;
			case 0xC:
				/* SCx cuts on every tick from x on. SC0's cut on tick 0
				 * comes before the cell's own note starts, so that note
				 * sounds for one tick (SPEC-player-bass 6.10). */
				if (tick >= x && !(ch->new_note && !tick)) {
					ch->vol = 0;
					ch->short_ramp = 1;
				}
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

	/* without vibrato on the row the offset goes, except an XM volume
	 * column vibrato's, which stays until a note or a pitch effect */
	if (!has_vib && !tick && !(xm && ch->vc_vib))
		ch->vib_ofs = 0;
}

static void channel_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c);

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
		filter_update(en, ch, -1);
}

/* An MTM channel whose note start finds nothing to play goes silent, and
 * until the next one that does, only a note with an instrument number starts
 * anything */
static void mtm_no_sample(struct bass_engine *en, struct bass_chan *ch, int with_instr)
{
	bass_voice_stop(en, ch, 1);
	ch->has_sample = 0;
	ch->smpnum = 0;
	if (with_instr)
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

/* The note and instrument of an MTM cell (SPEC-load-mtm 8.2, rules 3 to 8, 13
 * and 14).
 * What decides is whether the channel's last note start found a sample, not
 * whether it still sounds. */
static void mtm_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int first)
{
	const struct bass_sample_info *si;
	int porta = 0, has_offset = 0, n = c->note - 1, note, smpnum, i;
	uint32_t offset, tune = 0;

	for (i = 0; i < c->ncmd; i++) {
		const int extra = c->cmd[i][0] == BC_XMEXTRA ? c->cmd[i][1] : 0;

		if (extra >> 4 == 5)
			tune = (uint32_t)(((extra & 15) ^ 8) + 8) * 16;
		/* a delay with no note in the cell plays the last one again, one of 0
		 * ticks only when the row repeats */
		if (extra >> 4 == 13 && !c->note && ((extra & 15) || !first))
			n = ch->start_note;
		if (c->cmd[i][0] == BC_TONEPORTA || c->cmd[i][0] == BC_TONEPORTAVOL)
			porta = 1;
		if (c->cmd[i][0] == BC_OFFSET) {
			if (c->cmd[i][1])
				ch->mem_o = c->cmd[i][1];
			has_offset = 1;
		}
	}
	offset = (uint32_t)ch->mem_o * 256;

	if (c->instr) {
		ch->ins = c->instr;
		ch->ip = (ins_mode(en) && !direct(en) && c->instr <= en->ninstruments) ? &en->instruments[c->instr] : NULL;
		if (c->note != BASS_NOTE_OFF)
			ch->short_ramp = 1;
		if (!(ch->vib_wave & 4))
			ch->vib_store = ch->vib_pos = 0;
		if (!(ch->trem_wave & 4))
			ch->trem_pos = 0;
		drop_tremolo(en, ch);
	}

	if (n >= 0 && n < 120) {
		smpnum = map_note(en, ch->ins, n, &note);
		if (ch->has_sample ? porta : !c->instr) {
			/* a slide's target, or a note with nothing to play */
			if (ch->has_sample) {
				ch->target = note_period(en, note, ch);
				ch->last_note = n;
				if (en->live)
					ch->id = en->live->id;
				if (c->instr)
					ch->vol = ch->si->volume;
			}
			return;
		}
		si = sample_info(en, smpnum);
		if (c->instr && si)
			ch->vol = si->volume;
		if (!si || smpnum > en->nsmp || !en->smp[smpnum].data
		    || (has_offset && offset >= en->smp[smpnum].length && c->instr)) {
			mtm_no_sample(en, ch, c->instr != 0);
			return;
		}
		if (has_offset && offset >= en->smp[smpnum].length) {
			/* the old sound goes to the offset and fades from there */
			if (ch->v.on)
				mtm_move(ch, offset);
			bass_voice_stop(en, ch, 1);
			return;
		}
		ch->e5_tune = porta ? 0 : tune;
		ch->gliss_exact = 0;
		trigger_note(en, ch, n, c->instr != 0, has_offset ? offset : 0, has_offset, 0);
		/* a slide does nothing until it has had a note */
		ch->target = 0;
		ch->has_sample = 1;
	} else if (c->note == BASS_NOTE_OFF) {
		note_off(en, ch, c->instr != 0);
	} else if (c->note == BASS_NOTE_CUT) {
		bass_voice_stop(en, ch, 1);
	} else if (c->instr) {
		if (ch->has_sample)
			ch->vol = ch->si->volume;
		else
			ch->pan = ch->chpan = 128;
	} else if (has_offset && ch->v.on) {
		mtm_move(ch, offset);
	}
}

/* tick-0 work for a channel's cell: instrument, note, then effects */
static void channel_row(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c, int first)
{
	int i;

	if (is_mtm(en)) {
		mtm_row_cell(en, ch, c, first);
		return;
	}
	/* 2.0.0.18 and 1.x read Gxx with an instrument and no note as if the
	 * cell held the channel's current note, the last one that started, so
	 * the slide turns back toward it */
	if ((en->b & BASS_B_GXX_INS_NOTE) && is_it(en) && c->instr && !c->note && !ch->no_note) {
		for (i = 0; i < c->ncmd; i++) {
			if (c->cmd[i][0] == BC_TONEPORTA) {
				struct bass_cell t = *c;
				t.note = ch->start_note + 1;
				channel_row_cell(en, ch, &t);
				return;
			}
		}
	}
	channel_row_cell(en, ch, c);
}

static void channel_row_cell(struct bass_engine *en, struct bass_chan *ch, const struct bass_cell *c)
{
	const int it = is_it(en), xm = is_xm(en);
	const uint32_t fl = en->flags;
	const int playing = ch->v.on;
	const int same_ins = c->instr && c->instr == ch->ins;
	int porta = 0, i, has_offset = 0, pitch_fx = 0;
	uint32_t offset = 0;

	ch->row_vol = ch->vol;
	ch->row_pan = ch->pan;

	for (i = 0; i < c->ncmd; i++) {
		const int cmd = c->cmd[i][0], p = c->cmd[i][1];
		if (cmd == BC_TONEPORTA || cmd == BC_TONEPORTAVOL)
			porta = 1;
		if (cmd == BC_OFFSET) {
			if (p)
				ch->mem_o = p;
			has_offset = 1;
		}
		if (cmd == BC_RETRIG && p)
			ch->mem_q = p;
		if (cmd == BC_PORTAUP || cmd == BC_PORTADOWN || cmd == BC_PORTAUPIT || cmd == BC_PORTADOWNIT
		    || cmd == BC_VIBRATO || cmd == BC_ARPEGGIO)
			pitch_fx = 1;
	}
	if (has_offset)
		offset = (uint32_t)ch->mem_o * 256 + (it ? (uint32_t)ch->mem_ohigh * 65536 : 0);
	/* A Zxx takes effect before the cell's note does, so the fade-out the
	 * note mixes ahead for the voice it replaces already runs through the
	 * new coefficients. Running it again with the effects changes nothing. */
	if (it && playing)
		for (i = 0; i < c->ncmd; i++)
			if (c->cmd[i][0] == BC_MIDI)
				apply_zxx(en, ch, c->cmd[i][1]);

	if (c->instr) {
		ch->ins = c->instr;
		ch->ip = (ins_mode(en) && !direct(en) && c->instr <= en->ninstruments) ? &en->instruments[c->instr] : NULL;
		/* XM, MOD and MTM: an instrument number asks for the short ramp,
		 * unless the row has a key off. It only shows where the voice
		 * carries on, since a note start has its own ramp. IT and S3M
		 * instrument numbers never do. */
		if (!it && !is_s3m(en) && c->note != BASS_NOTE_OFF)
			ch->short_ramp = 1;
		/* XM tremor and Rxy count again from an instrument number, on
		 * a tone-porta row too; a note alone leaves both counts alone */
		if (xm) {
			ch->tremor = 0;
			ch->tremor_mute = 0;
			ch->retrig = 1;
		}
	}

	/* The held panbrello offset stops applying at a note-start pass that
	 * has a note in it, or an instrument number other than the one the
	 * playing channel has. A Gxx row with a note keeps it unless it names
	 * another instrument. 1.x never switches it off. */
	if (!(en->b & BASS_B_EFFECTS_1X)) {
		if (c->note && c->note <= 120) {
			if (!(porta && playing) || (c->instr && !same_ins))
				ch->panbr_on = 0;
		} else if (c->instr && !c->note && !ch->no_note && !(same_ins && playing)) {
			ch->panbr_on = 0;
		}
	}

	if (c->note && c->note <= 120) {
		const int n = c->note - 1;
		ch->no_note = 0;
		if (porta && playing) {
			int note, smpnum;
			const struct bass_sample_info *keep = ch->si;
			smpnum = map_note(en, ch->ins, n, &note);
			/* With Gxx sharing E/F's memory, another instrument (in 1.x
			 * also another sample of the same one) starts its sample at
			 * the old pitch and the slide goes on */
			const int restart = (fl & BASS_FMT_GXXSHARES) && smpnum
				&& ((c->instr && !same_ins) || ((en->b & BASS_B_EFFECTS_1X) && smpnum != ch->smpnum));
			if (it && restart) {
				/* the new sample starts at the old pitch and the slide goes on */
				const int period = ch->period;
				trigger_note(en, ch, n, 1, 0, 0, 1);
				ch->period = period;
				ch->target = note_period(en, play_note_number(en, ch, ch->note), ch);
			} else {
				if (!xm && sample_info(en, smpnum))
					ch->si = sample_info(en, smpnum);
				ch->target = note_period(en, play_note_number(en, ch, note), ch);
				if (xm)
					ch->si = keep;
				else
					ch->smpnum = smpnum ? smpnum : ch->smpnum;
				if (!xm && smpnum)
					ch->si = sample_info(en, smpnum);
			}
			ch->last_note = n;
			if (en->live)
				ch->id = en->live->id;
			if (c->instr)
				instrument_defaults(en, ch, n, !it_ins_mode(en));
			/* IT with compatible Gxx: an instrument number on a Gxx
			 * row restarts the envelopes that don't carry */
			if (it_ins_mode(en) && c->instr && ch->ip && !restart && !(fl & BASS_FMT_GXXSHARES)) {
				for (i = 0; i < 3; i++)
					if (!(ch->ip->env[i].flags & BASS_ENV_CARRY))
						env_reset(&ch->env[i], &ch->ip->env[i]);
			}
			/* Gxx on a playing channel: a new instrument gets the full pass,
			 * the same one only the volume (and the pan with compatible
			 * Gxx); a note alone draws nothing */
			if (it_ins_mode(en) && c->instr) {
				if (!same_ins)
					note_pass(en, ch, 1, 1);
				else
					note_pass(en, ch, 1, !(fl & BASS_FMT_GXXSHARES));
			}
		} else {
			if (c->instr)
				instrument_defaults(en, ch, n, 1);
			if (trigger_note(en, ch, n, c->instr != 0, offset, has_offset, 0)) {
				ch->target = ch->period;
				/* a pan-only pass, then with an instrument a full one */
				if (it_ins_mode(en)) {
					note_pass(en, ch, 0, 1);
					if (c->instr)
						note_pass(en, ch, 1, 1);
				}
			}
		}
		ch->vc_vib = 0;
		ch->vib_ofs = 0;
	} else if (c->note == BASS_NOTE_OFF) {
		note_off(en, ch, c->instr != 0);
		if (c->instr)
			instrument_defaults(en, ch, -1, 1);
		ch->no_note = 1;
	} else if (c->note == BASS_NOTE_CUT) {
		bass_voice_stop(en, ch, 1);
		ch->no_note = 1;
	} else if (c->instr && (is_s3m(en) || (it && !(fl & BASS_FMT_INSTRUMENTS)))) {
		/* an instrument alone plays the channel's note again, unless the
		 * last thing on the channel was a note cut or off */
		if (!ch->no_note) {
			instrument_defaults(en, ch, ch->last_note, 1);
			if (trigger_note(en, ch, ch->last_note, 1, offset, has_offset, 0))
				ch->target = ch->period;
		}
	} else if (c->instr) {
		if (it_ins_mode(en)) {
			/* Nothing after a note cut or off. On a playing channel a
			 * Gxx row or the channel's own instrument leaves the voice
			 * running and only resets the volume, with the row's passes.
			 * Otherwise the old voice gets the NNA and the instrument
			 * starts on the channel's current note. */
			if (ch->no_note) {
				/* nothing */
			} else if (playing && (porta || same_ins)) {
				instrument_defaults(en, ch, -1, 0);
				/* Gxx with an instrument and no note: with shared Gxx
				 * the envelopes restart and the pan resets too, with
				 * compatible Gxx only the volume resets */
				if (porta && (fl & BASS_FMT_GXXSHARES) && ch->ip) {
					for (i = 0; i < 3; i++)
						if (!(ch->ip->env[i].flags & BASS_ENV_CARRY))
							env_reset(&ch->env[i], &ch->ip->env[i]);
				}
				if (porta)
					note_pass(en, ch, 1, (fl & BASS_FMT_GXXSHARES) != 0);
				else
					note_pass(en, ch, 1, !(fl & BASS_FMT_ITNEW));
			} else {
				instrument_defaults(en, ch, ch->last_note, 1);
				if (trigger_note(en, ch, ch->last_note, 1, offset, has_offset, 0)) {
					ch->target = ch->period;
					note_pass(en, ch, 1, 1);
				}
			}
		} else {
			instrument_defaults(en, ch, -1, 1);
			if (xm && ch->ip) {
				int k;
				ch->fade = 32500;
				ch->fading = 0;
				ch->keyon = 1;
				for (k = 0; k < 2; k++)
					env_reset(&ch->env[k], &ch->ip->env[k]);
			}
		}
	}
	if (pitch_fx && !c->note)
		ch->vc_vib = 0;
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

void bass_channel_tick(struct bass_engine *en, struct bass_chan *ch, int tick, int first, int extra_ticks)
{
	int et = tick;

	if (ch->delayed) {
		/* A delayed cell does its tick-0 work on tick x of every
		 * play of the row, repeats under a pattern delay
		 * included (the decomp's SPEC-formats 4.2). S6x's extra
		 * ticks are numbered speed - x up to speed - 1, so a delay
		 * landing on one acts there again. A delay of the speed or
		 * more never acts. On the first play nothing runs before
		 * tick x; on the repeats the effects run on those ticks
		 * as on any tick but 0. */
		const int t = tick >= en->speed ? tick - extra_ticks : tick;

		if (ch->delay >= en->speed || (first && tick < ch->delay))
			return;
		if (t == ch->delay) {
			channel_row(en, ch, &ch->cell, first);
			et = 0;
		} else if (tick > ch->delay) {
			et = tick - ch->delay;
		} else {
			et = tick + en->speed - ch->delay;
		}
		first = 1;
	} else if (!tick && first) {
		channel_row(en, ch, &ch->cell, first);
	}
	if (is_it(en))
		it_autovibrato(en, ch);
	channel_effects(en, ch, &ch->cell, et, first);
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
	if (pan == BASS_PAN_SURROUND) {
		ch->pan = 128;
		ch->surround = 1;
	} else {
		ch->pan = pan;
	}
	ch->chpan = ch->pan;
	/* BASS's note 0 on a fresh channel: C-0, which for S3M is four
	 * octaves below the C that plays at the C4speed (our note 60) */
	ch->last_note = is_s3m(en) ? 12 : 0;
	ch->start_note = ch->last_note;
	ch->cutoff = 127;
	ch->e6x_order = -1;
	ch->keyoff_tick = -1;
}

void bass_set_cell(struct bass_chan *ch, const struct bass_cell *cell)
{
	ch->cell = *cell;
	ch->delay = cell_delay(ch, cell);
	ch->delayed = ch->delay >= 0;
	if (ch->delay < 0)
		ch->delay = 0;
	ch->keyoff_tick = -1;
}

void bass_live_replace(struct bass_engine *en, struct bass_chan *ch)
{
	ch->row_vol = ch->vol;
	ch->row_pan = ch->pan;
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
	bass_channel_tick(en, ch, lv->tick, 1, 0);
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
	const struct bass_instrument *ip = ins_mode(en) ? ch->ip : NULL;

	if (how == TABBY_NOTE_RELEASE) {
		if (ch->master >= 0)
			bg_note_off(ch);
		else
			note_off(en, ch, 0);
	} else if (how == TABBY_NOTE_FADE_OUT && ip && ip->fadeout) {
		ch->fading = 1;
	} else {
		bass_voice_stop(en, ch, 1);
	}
}
