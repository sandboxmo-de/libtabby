/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS behaviour preset's player: a sequencer and mixer that play a
 * song the way BASS 2.0's module player does. docs/bass-preset.md has the
 * formulas and what is and isn't covered.
 *
 * Layout of this file: sample preparation, the gain law, pitch, envelopes,
 * the per-tick voice update, the effects, the row and order logic, and the
 * mixer. Volumes and pans follow BASS's integer formulas exactly; the few
 * floating-point steps (the step from a frequency, the logarithms of the
 * gain law, the filter) use double precision where BASS used the x87 at
 * double precision. */

#include "bass.h"
#include "bass_tables.h"
#include "player/player-internal.h"

#include <math.h>

#include "geom/f64/f64.h"

#define MAX_BG_VOICES 64
#define RAMP_FRAMES(rate) ((rate) / 200)

/* No fused multiply-adds, so the filter and step come out the same on every
 * platform. */
#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
# pragma GCC optimize("fp-contract=off")
#endif

/* ------------------------------------------------------------------------ */

struct bass_smp {
	const void *data;       /* the bank's points, interleaved when stereo */
	int bits8;              /* 8-bit points, read times 256 */
	/* The bank's BASS edge record, as the mixer reads it: frames win_from to
	 * length come from win (16-bit, interleaved), and frame lp_frame, when
	 * it lies below the window, from lp_val. A run that reads at or past
	 * edge_from goes through the edge kernel. */
	uint32_t win_from, lp_frame, edge_from;
	int16_t *win;
	size_t win_bytes;
	int16_t lp_val[2];
	int stereo;
	uint32_t length;
	uint32_t loop_start, loop_end;
	int loop;               /* 0 none, 1 forward, 2 ping-pong */
	uint32_t sus_start, sus_end;
	int sus;
};

struct bass_voice {
	int on;
	const struct bass_smp *smp;
	uint32_t pos, frac;     /* 17.15 */
	int32_t step;           /* negative while a ping-pong loop runs backwards */
	int lmode;              /* the loop in use: 0 none, 1 forward, 2 ping-pong */
	uint32_t lstart, lend;
	int32_t cur[2], inc[2]; /* side volumes, 2^15 times what the mixer multiplies by */
	int ramp_left;
	int surround;
	int filter;
	int highpass;
	float fa0, fb1, fb2;
	uint32_t fkey, frate;   /* what the coefficients were worked out for; fkey 0 for nothing */
	float fy1[2], fy2[2];
};

struct env_state {
	int pos;                /* ticks since the node */
	int node;
	int32_t value;          /* 16.16 */
	int32_t slope;
	int ended;
};

struct bass_chan {
	struct bass_voice v;
	int master;             /* background voices: the channel they came from, else -1 */

	/* channel settings */
	int chvol;
	int chpan;              /* the channel's pan, 0..255, as pan effects leave it */
	int surround;

	/* the note */
	int ins;                /* instrument (sample in sample mode) number */
	int smpnum;
	const struct bass_instrument *ip;
	const struct bass_instrument *voice_ip; /* the instrument the sounding note started with */
	const struct bass_sample_info *si;
	int note;               /* the note as played, after the note map */
	int last_note;          /* the note in the pattern */
	int start_note;         /* the pattern note of the last note start; Gxx notes leave it */
	int vol;                /* 0..64 */
	int pan;                /* 0..255 */
	int period;
	int target;             /* tone portamento */
	int keyon;
	int fading;
	int32_t fade;
	int sgv;                /* sample global volume with instrument and random variation */
	struct env_state env[3];
	int env_off[3];         /* S77/S79/S7B */
	int vib_ofs, arp_ofs, trem_ofs, panbr_ofs;
	int vib_store;          /* 1.x IT: the offset of the last vibrato tick that computed one */
	int vc_vib;             /* XM volume column vibrato offset still applied */
	int av_pos, av_acc, av_sweep; /* autovibrato */
	int av_on;              /* IT: the channel runs its sample's autovibrato */
	int av_ofs;             /* IT: the autovibrato's last period offset */
	int cutoff, resonance;
	int filter_mode;
	int penv;               /* the last pitch envelope value turned into a factor */
	double penv_factor;     /* and the factor, 0 before the first */

	/* effect state */
	int vib_pos, vib_speed, vib_depth, vib_wave;
	int trem_pos, trem_speed, trem_depth, trem_wave;
	int panbr_pos, panbr_speed, panbr_depth, panbr_wave;
	int panbr_on;           /* the held panbrello offset applies until the next note */
	int ppan;               /* pitch-pan offset, worked out by the note-start passes that set the pan */
	int mem_d, mem_ef, mem_g, mem_o, mem_ohigh, mem_q, mem_s, mem_j, mem_vc, mem_n, mem_w, mem_t, mem_p,
		mem_i, mem_a, mem_1, mem_2, mem_e1, mem_e2, mem_ea, mem_eb, mem_x1, mem_x2, mem_h, mem_r,
		mem_xp, mem_y;
	int no_note;            /* a note cut or off since the last note */
	int row_vol, row_pan;   /* volume and pan before this row's instrument number */
	int retrig;
	int tremor;
	int tremor_mute;        /* XM: tremor's off phase, kept through tick 0 */
	int glissando;
	int nna;                /* the sounding note's NNA: its instrument's, or S73..S76's */
	int loop_row, loop_count;
	int e6x_order, e6x_row; /* MOD/XM: the last E6x that started a count */
	int sfx;                /* SFx macro */

	/* this row */
	struct bass_cell cell;
	int delay;              /* the tick a delayed cell acts on */
	int delayed;            /* the cell has a note delay (SD0 and ED0 count) */
	int cut_tick;           /* -1 none */
	int keyoff_tick;        /* XM Kxx, -1 none */
	int new_note;           /* the voice started this tick */
	int short_ramp;         /* a 220-frame ramp event this tick */
	int vv;                 /* voice volume this tick */
	int vv_zero;            /* voice volume was 0 last tick */
	int stop_next;          /* IT fade reached 0: the voice stops when the next tick starts */
	int freq;
};

/* The records a rebind replaces: the instruments and sample infos derived
 * from the instrument set and bank, and the samples as the mixer reads them.
 * A generation holds a reference to its bank and instrument set. */
struct bass_records {
	tabby_song_bank *bank;
	tabby_song_instruments *ins;
	struct bass_instrument *instruments;
	struct bass_sample_info *samples;
	int ninstruments, nsamples;
	size_t instruments_bytes, samples_bytes;
	struct bass_smp *smp;   /* 1-based */
	int nsmp;
	size_t smp_bytes;
};

struct bass_player {
	struct tabby_song_mem *mem;
	const tabby_song_sequence *seq;
	const tabby_song_bank *bank;
	struct bass_song *bs;
	struct bass_song song;
	uint32_t b;             /* BASS_B_* */
	int ruleset;
	unsigned rate;

	struct bass_smp *smp;   /* 1-based */
	int nsmp;
	size_t smp_bytes;
	/* the records voices may still read after a rebind (rec_old), and the
	 * current ones' bank and instrument set */
	struct bass_records rec_old;
	struct bass_edit *edit; /* what an open edit has derived, or NULL */
	int gain_nch;           /* the channel count the gain is for */
	tabby_song_bank *rec_bank;
	tabby_song_instruments *rec_ins;

	/* the pitch tables of this generation */
	const uint32_t *lin_table, *pow_bits;

	/* gain */
	int amp;
	int shift, multiplier, gain_x;
	uint8_t pantab[256];
	double arp[16];         /* arpeggio factors, 0 until one is used */

	/* song state */
	int order, row, next_order, next_row;
	int jump_pending;
	int pattern;
	int in_pattern;         /* a row of pattern has started since the last reset */
	int tick, rep, reps;    /* tick in the row, repetition of the row (SEx), repetitions */
	int extra_ticks;
	int speed, tempo, gvol;
	int ended;
	int loops;              /* -1 for ever */
	int break_flag;
	int break_row;          /* XM: the row the next order starts at after an E6x loop */
	int end_after_row;      /* MOD/XM: an E6x ends the song after this row */
	/* nothing has played since a reset to this position, so an edit can
	 * still change where it starts */
	int fresh, start_order, start_row;
	struct bass_row last_row;
	uint32_t rng;

	struct bass_chan ch[64];
	struct bass_chan bg[MAX_BG_VOICES];
	/* voices past these have nothing to do: the most channels a tick has
	 * run, and one more than the last background voice in use */
	int chan_top, bg_top;

	/* mixer */
	int tick_left;
	int32_t *acc;           /* (rate >> 6) * 4 + 4 values */
	int32_t *drop;          /* the same size: muted voices mix here and it's never read */
	int acc_values;
	int acc_frames;         /* acc_values / chans */
	int acc_used;           /* frames of acc that may not be 0 */
	int chans;              /* 2, or 1 for BASS's mono mix (SPEC-player-bass 6.6) */
	/* mono: frames mixed into acc and not delivered yet, and what's left of
	 * the current BASS read (see render_mono) */
	int pending, span_left;
	int piece;
	unsigned acc_rate;

	/* the rows' start frames, for the reported position */
	uint64_t delivered;
	uint64_t seek_base;     /* delivered at the last seek */
	struct { uint64_t frame; int order, row; } hist[4];
	int nhist;

	/* what the last tick did, for events and the play-through seek */
	int row_started, wrapped;

	/* mute and solo: requested, and in effect since the render call began */
	uint64_t mute_req, solo_req, muted;

	/* events */
	tabby_event_ring *events;
	int row_events;
};

/* ------------------------------------------------------------------------ */
/* random numbers: the C runtime's linear congruential generator */

static int bass_rand(struct bass_player *bp)
{
	bp->rng = bp->rng * 214013u + 2531011u;
	return (bp->rng >> 16) & 0x7FFF;
}

/* ------------------------------------------------------------------------ */
/* samples */

static int is_xm(const struct bass_player *bp) { return !(bp->bs->flags & BASS_FMT_NOTXM); }
/* the voices that can sound, the pattern channels' first */
static inline int voice_count(const struct bass_player *bp)
{
	return bp->chan_top + bp->bg_top;
}

static inline struct bass_chan *voice_at(struct bass_player *bp, int i)
{
	return i < bp->chan_top ? &bp->ch[i] : &bp->bg[i - bp->chan_top];
}

static int is_it(const struct bass_player *bp) { return (bp->bs->flags & BASS_FMT_IT) != 0; }
static int is_s3m(const struct bass_player *bp) { return (bp->bs->flags & BASS_FMT_S3M) != 0; }
static int is_mod(const struct bass_player *bp) { return (bp->bs->flags & BASS_FMT_MOD) != 0; }
static int ins_mode(const struct bass_player *bp)
{
	return is_xm(bp) || (bp->bs->flags & BASS_FMT_INSTRUMENTS);
}

/* point i of channel c of the data as imported, as a 16-bit value */
static int32_t smp_raw(const struct bass_smp *s, int c, uint32_t i)
{
	const size_t at = (size_t)i * (s->stereo + 1) + c;
	return s->bits8 ? (int32_t)((const int8_t *)s->data)[at] * 256 : ((const int16_t *)s->data)[at];
}

/* point i of channel c as the mixer plays it, with the edge record */
static int32_t smp_get(const struct bass_smp *s, int c, uint32_t i)
{
	if (s->win && i >= s->win_from)
		return s->win[(size_t)(i - s->win_from) * (s->stereo + 1) + c];
	if (i == s->lp_frame)
		return s->lp_val[c];
	return smp_raw(s, c, i);
}

/* The sample's edge values in the form the mixer reads (struct bass_smp):
 * the window from the first overridden frame in the last 64 to the frame
 * after the end, and the one loop-end frame that can lie below it. Without
 * TAIL_FADE the record's fade values are left out (SPEC-player-bass 4.4).
 * An 8-bit sample is still read as 8 bits: only the point read depends on
 * the width, so the 8-bit kernel on the widened edge values sums what the
 * 16-bit kernel did on the fork's widened copy. */
static int edge_window(struct bass_player *bp, struct bass_smp *s, const struct tabby_edge_bass *edge,
	int tail_fade)
{
	const int nchan = s->stereo + 1;
	const uint32_t len = s->length, near = len > 64 ? len - 64 : 0;
	uint32_t o, from = len, f;
	int c;

	s->lp_frame = UINT32_MAX;
	for (o = 0; o < edge->count; o++) {
		const struct tabby_edge_override *v = &edge->ov[o];
		if (!tail_fade && !s->loop && v->frame < len)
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
	s->win_bytes = (size_t)(len - from + 2) * nchan * sizeof(int16_t);
	s->win = tabby_song_mem_alloc(bp->mem, s->win_bytes);
	if (!s->win)
		return -1;
	for (f = from; f <= len + 1; f++)
		for (c = 0; c < nchan; c++)
			s->win[(size_t)(f - from) * nchan + c] = (int16_t)(f < len ? smp_raw(s, c, f) : 0);
	for (o = 0; o < edge->count; o++) {
		const struct tabby_edge_override *v = &edge->ov[o];
		if (!tail_fade && !s->loop && v->frame < len)
			continue;
		if (v->frame >= from)
			s->win[(size_t)(v->frame - from) * nchan + (v->channel & 1)] = v->value;
	}
	s->edge_from = s->lp_frame < from ? s->lp_frame : from;
	return 0;
}

/* Each sample is read where the bank holds it. The bank's BASS edge record
 * supplies the points the fork wrote into the data: the point at the loop
 * end, the one after the sample, and the faded tail (edge_window). */
static void free_samples(struct bass_player *bp, struct bass_smp *smp, int nsmp, size_t bytes)
{
	int i;

	if (!smp)
		return;
	for (i = 1; i <= nsmp; i++)
		if (smp[i].win)
			tabby_song_mem_free(bp->mem, smp[i].win, smp[i].win_bytes);
	tabby_song_mem_free(bp->mem, smp, bytes);
}

static int prepare_samples(struct bass_player *bp, const tabby_song_bank *bank, struct bass_records *r)
{
	int i;

	r->nsmp = (int)tabby_song_bank_count(bank);
	r->smp_bytes = ((size_t)r->nsmp + 1) * sizeof(*r->smp);
	r->smp = tabby_song_mem_zalloc(bp->mem, r->smp_bytes);
	if (!r->smp)
		return -1;
	for (i = 1; i <= r->nsmp; i++) {
		const struct tabby_song_sample *ss = tabby_song_bank_sample(bank, (uint32_t)i);
		const struct tabby_edge_bass *edge = tabby_song_edge_bass(bank, (uint32_t)i);
		struct bass_smp *s = &r->smp[i];
		const int nchan = (ss->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
		const int tail_fade = (bp->b & BASS_B_TAIL_FADE) != 0;

		if (!ss->data || !ss->length || (ss->flags & TABBY_SAMPLE_ADLIB) || !edge)
			continue;
		/* 1.x gives an IT sample of exactly 2 frames length 0 */
		if ((bp->b & BASS_B_EFFECTS_1X) && is_it(bp) && ss->length == 2)
			continue;
		s->length = ss->length;
		s->stereo = nchan == 2;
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
		if (edge_window(bp, s, edge, tail_fade) < 0) {
			free_samples(bp, r->smp, r->nsmp, r->smp_bytes);
			r->smp = NULL;
			return -1;
		}
	}
	return 0;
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

static double arp_factor(struct bass_player *bp, int k)
{
	if (bp->arp[k] == 0)
		bp->arp[k] = m_arp(k);
	return bp->arp[k];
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
static void compute_gain_1x(struct bass_player *bp)
{
	const int n = MAX(bp->gain_nch, 6);
	int x, m;

	x = (int)(20.0 * m_ln(n) + (double)bp->amp + (double)bp->bs->level - 64.0 + 20.0);
	if (x < 0)
		x = 0;
	m = 400 + ((x % 20) + 1) * 400 / 20;
	bp->gain_x = x;
	bp->shift = x / 20;
	bp->multiplier = m / n;
}

static void compute_gain(struct bass_player *bp)
{
	const struct bass_song *bs = bp->bs;
	const int plugins = (bs->flags & BASS_FMT_PLUGINS) != 0;
	const int n3 = MAX(bp->gain_nch, 0) + 3;
	int x, m;

	if (bp->b & BASS_B_GAIN_1X) {
		compute_gain_1x(bp);
		return;
	}
	x = (int)(m_ln(n3) * 20.0 + (double)(bp->amp + bs->level - 40));
	if (plugins)
		x += 20;
	if (x < 0)
		x = 0;
	m = 400 + ((x % 20) + 1) * 400 / 20;
	if (plugins)
		m = m * 3 / 7;
	bp->gain_x = x;
	bp->shift = x / 20;
	bp->multiplier = m / n3;
}

/* Works the gain out from the song as it is now. An edit that changes the
 * channel count leaves a playing song's level alone until this runs. */
static void take_gain(struct bass_player *bp)
{
	bp->gain_nch = bp->bs->nch;
	compute_gain(bp);
}

static void build_pantab(struct bass_player *bp, int sep)
{
	int i;

	for (i = 0; i < 128; i++) {
		int t = (int)(m_sin(i) * 2.0 * (50 - sep)) + i;
		t = CLAMP(t, 0, 127);
		bp->pantab[i] = t;
		bp->pantab[255 - i] = 255 - t;
	}
}

void bass_player_gain(const struct bass_player *bp, int *x, int *shift, int *multiplier)
{
	if (x) *x = bp->gain_x;
	if (shift) *shift = bp->shift;
	if (multiplier) *multiplier = bp->multiplier;
}

/* ------------------------------------------------------------------------ */
/* pitch */

static float bits_float(uint32_t u)
{
	union { uint32_t u; float f; } c;
	c.u = u;
	return c.f;
}

static int note_period(const struct bass_player *bp, int n, const struct bass_chan *ch)
{
	const uint32_t t = ch->si ? ch->si->tune : 8363;
	const uint32_t fl = bp->bs->flags;

	if (n < 0)
		n = 0;
	if (fl & BASS_FMT_LINEAR)
		return (145 - n) * 64 - ((int32_t)t >> 1);
	if ((fl & BASS_FMT_NOTXM) && !(fl & BASS_FMT_MOD)) {
		/* IT and S3M without linear slides: from the C5speed */
		double p;
		if (!t)
			return 0;
		p = (double)bits_float(bp->pow_bits[768 - 64 * (n % 12)]) * 229079296.0 / (double)t;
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

static int period_freq(const struct bass_player *bp, int period, uint32_t tune)
{
	const uint32_t fl = bp->bs->flags;
	int freq;

	if (fl & BASS_FMT_LINEAR) {
		int x, sh;
		if (fl & BASS_FMT_NOTXM) {
			x = 15360 - period;
			if (x < 0)
				return 0;
			sh = 28 - x / 768;
			freq = (sh >= 0) ? (int)(bp->lin_table[x % 768] >> MIN(sh, 31)) : 0x7FFFFFFF;
		} else {
			x = 9216 - period;
			if (x < 0)
				return 0;
			sh = 12 - x / 768;
			freq = (sh >= 0) ? (int)((bp->lin_table[x % 768] >> 8) >> MIN(sh, 31))
				: (int)((bp->lin_table[x % 768] >> 8) << MIN(-sh, 8));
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
	return (int)((is_mod(bp) && !(bp->b & BASS_B_PITCH_1X) ? 14187578u : 14317456u) / (unsigned)period);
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
		e->value += e->slope;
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
	e->value += e->slope;
	return value;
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

static void mix_voice(struct bass_player *bp, struct bass_voice *v, int32_t *acc, int n);

/* Whether a voice is left out of the output: a channel's own voice, or a
 * background voice of a muted channel (SPEC-player 7.2) */
static int chan_muted(const struct bass_player *bp, const struct bass_chan *ch)
{
	const int c = (ch >= bp->ch && ch < bp->ch + 64) ? (int)(ch - bp->ch) : ch->master;
	return c >= 0 && c < 64 && ((bp->muted >> c) & 1);
}

/* The fade-out of a voice that's about to be replaced or stopped: 220
 * frames down from where it is, mixed now into the frames about to be
 * output. */
static void fade_ahead(struct bass_player *bp, struct bass_chan *ch)
{
	struct bass_voice t;
	const int len = RAMP_FRAMES(bp->rate);

	if (!ch->v.on || !(bp->b & (BASS_B_RAMP | BASS_B_RAMPS)) || !(bp->b & BASS_B_FADE_AHEAD))
		return;
	if (!ch->v.cur[0] && !ch->v.cur[1])
		return;
	/* the fade mixes a copy of the voice, so a muted one changes nothing
	 * by leaving it out */
	if (chan_muted(bp, ch))
		return;
	t = ch->v;
	t.inc[0] = -(t.cur[0] / len);
	t.inc[1] = -(t.cur[1] / len);
	t.ramp_left = len;
	mix_voice(bp, &t, bp->acc, MIN(len, bp->acc_frames));
	bp->acc_used = MAX(bp->acc_used, MIN(len, bp->acc_frames));
}

static void voice_stop(struct bass_player *bp, struct bass_chan *ch, int fade)
{
	if (fade)
		fade_ahead(bp, ch);
	ch->v.on = 0;
	ch->v.cur[0] = ch->v.cur[1] = 0;
	ch->v.ramp_left = 0;
}

/* ------------------------------------------------------------------------ */
/* the note */

static const struct bass_sample_info *sample_info(const struct bass_player *bp, int s)
{
	return (s > 0 && s <= bp->bs->nsamples) ? &bp->bs->samples[s] : NULL;
}

/* the sample and note an instrument plays for a pattern note */
static int map_note(const struct bass_player *bp, int ins, int n, int *note)
{
	*note = n;
	if (!ins_mode(bp))
		return ins;
	if (ins <= 0 || ins > bp->bs->ninstruments || n < 0 || n >= 120)
		return 0;
	/* XM has no note map; an XM-made MO3's record can hold anything there */
	*note = is_xm(bp) ? n : bp->bs->instruments[ins].note[n];
	if (*note >= 120)
		*note = n;
	return bp->bs->instruments[ins].sample[n];
}

static int it_ins_mode(const struct bass_player *bp)
{
	return is_it(bp) && (bp->bs->flags & BASS_FMT_INSTRUMENTS);
}

/* The random pan. 2.0.0.22 draws once and clamps the result. Older builds
 * clamp with a macro that evaluates the draw again at each comparison, so a
 * pass takes two to four draws and the last one isn't clamped: a negative
 * pan plays as surround and one past 255 as 255. */
static int random_pan(struct bass_player *bp, int base, int rp)
{
	int first;

	if (!(bp->b & BASS_B_RP_REDRAW)) {
		const int x = base + bass_rand(bp) % (2 * rp) - rp;
		return CLAMP(x, 0, 255);
	}
	first = (base + bass_rand(bp) % (2 * rp) - rp < 255) ? base + bass_rand(bp) % (2 * rp) - rp : 255;
	if (first < 1)
		return 0;
	return (base + bass_rand(bp) % (2 * rp) - rp < 255) ? base + bass_rand(bp) % (2 * rp) - rp : 255;
}

/* One note-start pass of IT instrument mode. A full pass works out the
 * sample global volume with the instrument's and its random volume (vol),
 * then the random pan (pan); the pan-only pass skips the volume. */
static void note_pass(struct bass_player *bp, struct bass_chan *ch, int vol, int pan)
{
	const struct bass_instrument *ip = ch->ip;
	const struct bass_sample_info *si = ch->si;

	if (!ip)
		return;
	if (vol) {
		ch->sgv = (si ? si->global_volume : 64) * ip->global_volume >> 7;
		if (ip->vol_swing)
			ch->sgv = (100 - bass_rand(bp) % ip->vol_swing) * ch->sgv / 100;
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
			ch->pan = ip->pan_swing ? random_pan(bp, base, ip->pan_swing) : base;
		/* the pitch-pan offset from the note the channel has now; it
		 * stays until the next pass that sets the pan (or S8x) */
		ch->ppan = ip->pps ? (ch->note - ip->ppc) * ip->pps / 2 : 0;
	}
}

static int play_note_number(const struct bass_player *bp, const struct bass_chan *ch, int n)
{
	if (is_xm(bp) && ch->si)
		n += ch->si->relnote;
	return n;
}

static void filter_update(struct bass_player *bp, struct bass_chan *ch, int env_value);
static void apply_zxx(struct bass_player *bp, struct bass_chan *ch, int p);

/* note off for a background voice: released, and fading unless a volume
 * envelope without a loop is still to run its course */
static void bg_note_off(struct bass_chan *b)
{
	b->keyon = 0;
	voice_set_loop(b);
	if (!b->ip || !(b->ip->env[0].flags & BASS_ENV_ON) || (b->ip->env[0].flags & BASS_ENV_LOOP))
		b->fading = 1;
}

static void move_to_background(struct bass_player *bp, struct bass_chan *ch, int action)
{
	int i;

	for (i = 0; i < MAX_BG_VOICES; i++) {
		struct bass_chan *b = &bp->bg[i];
		if (b->v.on)
			continue;
		*b = *ch;
		bp->bg_top = MAX(bp->bg_top, i + 1);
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
		b->master = (int)(ch - bp->ch);
		b->new_note = b->short_ramp = 0;
		if (action == 2) {
			bg_note_off(b);
		} else if (action == 3) {
			b->fading = 1;
		}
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
static void old_note_action(struct bass_player *bp, struct bass_chan *ch, int gxx_restart)
{
	int nna;

	if (!ch->v.on)
		return;
	nna = (it_ins_mode(bp) && ch->voice_ip && !gxx_restart) ? ch->nna : 0;
	if (nna == 0) {
		/* the voice itself is restarted by the new note */
		fade_ahead(bp, ch);
	} else if (CLAMP(ch->row_vol + ch->trem_ofs, 0, 64) && ch->chvol && ch->sgv && ch->v.smp) {
		move_to_background(bp, ch, nna);
	} else {
		/* a silent voice isn't copied, only replaced */
		ch->v.on = 0;
		ch->v.cur[0] = ch->v.cur[1] = 0;
	}
}

static void start_voice(struct bass_player *bp, struct bass_chan *ch, int smpnum, uint32_t offset)
{
	struct bass_voice *v = &ch->v;
	const struct bass_smp *s = (smpnum > 0 && smpnum <= bp->nsmp) ? &bp->smp[smpnum] : NULL;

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
	if (!(bp->b & BASS_B_FILTER_1X) || (bp->bs->flags & BASS_FMT_INSTRUMENTS))
		v->fy1[0] = v->fy1[1] = v->fy2[0] = v->fy2[1] = 0;
	voice_set_loop(ch);
	ch->new_note = 1;
}

/* a new note on the channel; returns 0 if it plays nothing */
static int trigger_note(struct bass_player *bp, struct bass_chan *ch, int n, int with_instr, uint32_t offset,
	int have_offset, int gxx_restart)
{
	int note, smpnum, i;
	const struct bass_sample_info *si;
	const struct bass_smp *s;

	smpnum = map_note(bp, ch->ins, n, &note);
	si = sample_info(bp, smpnum);
	if (!si || smpnum <= 0 || smpnum > bp->nsmp || !bp->smp[smpnum].data) {
		if (is_it(bp) && ins_mode(bp) && ch->v.on)
			return 0; /* an empty note map slot does nothing */
		if (!si)
			return 0;
	}

	old_note_action(bp, ch, gxx_restart);

	/* Duplicate checks: every background voice of this channel playing
	 * the new note's instrument, the one the NNA just moved included, is
	 * tested with that instrument's DCT and gets its DCA on top of
	 * whatever the NNA did. */
	if (it_ins_mode(bp) && !gxx_restart && ch->ins > 0 && ch->ins <= bp->bs->ninstruments) {
		const struct bass_instrument *nip = &bp->bs->instruments[ch->ins];
		for (i = 0; i < bp->bg_top; i++) {
			struct bass_chan *b = &bp->bg[i];
			int dup = 0;
			if (!b->v.on || b->master != (int)(ch - bp->ch) || b->ip != nip)
				continue;
			switch (nip->dct) {
			case 1: dup = b->last_note == n; break;
			case 2: dup = b->smpnum == smpnum; break;
			case 3: dup = 1; break;
			}
			if (!dup)
				continue;
			switch (nip->dca) {
			case 0: voice_stop(bp, b, 1); break;
			case 1: bg_note_off(b); break;
			case 2: b->fading = 1; break;
			}
		}
	}

	ch->smpnum = smpnum;
	ch->si = si;
	ch->last_note = n;
	ch->start_note = n;
	ch->note = note;
	s = (smpnum > 0 && smpnum <= bp->nsmp) ? &bp->smp[smpnum] : NULL;

	if (have_offset && s && offset >= s->length) {
		if (bp->bs->flags & BASS_FMT_MODPLUG)
			offset = s->loop ? s->loop_start : 0;
		else if (is_it(bp) && (bp->bs->flags & BASS_FMT_ITNEW))
			offset = 0;
		else if ((is_it(bp) || is_s3m(bp) || is_mod(bp)) && s->loop)
			offset = s->loop_start;
		else
			offset = 0xFFFFFFFF;
	}

	ch->keyon = 1;
	ch->fading = 0;
	ch->fade = is_xm(bp) || is_mod(bp) ? 32500 : 32767;
	ch->nna = ch->ip ? ch->ip->nna : 0;
	ch->period = note_period(bp, play_note_number(bp, ch, note), ch);
	ch->vib_ofs = ch->arp_ofs = 0;
	ch->vc_vib = 0;
	if (is_xm(bp) ? !(ch->vib_wave & 4) : !(bp->b & BASS_B_VIBRATO_1X))
		ch->vib_pos = 0;
	if (is_xm(bp) && !(ch->trem_wave & 4))
		ch->trem_pos = 0;
	/* autovibrato: the position starts one step into the cycle */
	ch->av_pos = 0;
	ch->av_acc = 0;
	ch->av_ofs = 0;
	if (is_it(bp)) {
		ch->av_on = si && si->vib_rate && si->vib_depth;
		if (ch->av_on)
			ch->av_pos = si->vib_rate;
	}
	if (ch->ip && is_xm(bp)) {
		ch->av_pos = ch->ip->vib_rate;
		ch->av_sweep = ch->ip->vib_sweep;
	}

	/* in IT instrument mode the sample global volume comes from the
	 * note-start passes (note_passes) */
	if (!it_ins_mode(bp) || !ch->ip)
		ch->sgv = si ? si->global_volume : 64;

	/* envelopes restart unless they carry */
	if (ch->ip) {
		for (i = 0; i < 3; i++)
			if (!(ch->ip->env[i].flags & BASS_ENV_CARRY) || !with_instr)
				env_reset(&ch->env[i], &ch->ip->env[i]);
	}
	if (is_it(bp) && ch->ip) {
		if (ch->ip->cutoff & 0x80)
			ch->cutoff = ch->ip->cutoff & 0x7F;
		if (ch->ip->resonance & 0x80)
			ch->resonance = ch->ip->resonance & 0x7F;
	}

	/* An XM instrument with "mute computer" leaves the voice's sample,
	 * position and loop alone: a sounding voice carries on at the new
	 * pitch and volume, with the note-on ramp. */
	if (is_xm(bp) && ch->ip && ch->ip->mute) {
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
	start_voice(bp, ch, smpnum, offset);
	ch->voice_ip = ch->ip;
	/* 1.x starts an IT channel's tremor count again with each note; 2.x
	 * keeps counting across notes */
	if ((bp->b & BASS_B_EFFECTS_1X) && is_it(bp))
		ch->tremor = 0;
	if (ch->v.on && is_it(bp))
		filter_update(bp, ch, -1);
	return 1;
}

/* The volume and pan an instrument number resets. In IT instrument mode
 * the pan is only reset by a note that starts (pan 0). */
static void instrument_defaults(struct bass_player *bp, struct bass_chan *ch, int n, int pan)
{
	int note, smpnum;
	const struct bass_sample_info *si;

	smpnum = map_note(bp, ch->ins, (n >= 0) ? n : ch->last_note, &note);
	si = sample_info(bp, smpnum);
	if (!si && !is_xm(bp))
		si = ch->si;
	if (si)
		ch->vol = si->volume;
	if (!pan)
		return;
	if (si && si->pan >= 0) {
		ch->pan = si->pan;
		ch->surround = 0;
	} else if (ch->ip && ch->ip->pan >= 0 && is_it(bp)) {
		ch->pan = ch->ip->pan;
		ch->surround = 0;
	}
}

static void note_off(struct bass_player *bp, struct bass_chan *ch, int with_instr)
{
	/* every format without the IT flag: without a volume envelope and an
	 * instrument number on the row the volume drops to 0 over a short ramp */
	if (!is_it(bp)) {
		ch->keyon = 0;
		if (ch->ip && (ch->ip->env[0].flags & BASS_ENV_ON)) {
			ch->fading = 1;
		} else {
			ch->fading = 1;
			if (!with_instr) {
				ch->vol = 0;
				ch->short_ramp = 1;
			}
		}
		return;
	}
	if (!(bp->bs->flags & BASS_FMT_INSTRUMENTS)) {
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

static void filter_update(struct bass_player *bp, struct bass_chan *ch, int env_value)
{
	struct bass_voice *v = &ch->v;
	const int ext = (bp->bs->flags & BASS_FMT_EXTFILTER) != 0;
	int cutoff = ch->cutoff;
	const float rk = (float)bp->rate * 0.0012169999536126852f;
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
	v->highpass = ch->filter_mode == 1 && !(bp->b & BASS_B_FILTER_1X);
	/* most ticks leave the filter where it was */
	key = 1u | (uint32_t)ext << 1 | ((bp->b & BASS_B_FILTER_1X) ? 4u : 0u) | (uint32_t)v->highpass << 3
		| (uint32_t)(ch->resonance & 0xFF) << 4 | (uint32_t)cutoff << 12;
	if (key == v->fkey && bp->rate == v->frate) {
		v->filter = 1;
		return;
	}
	v->fkey = key;
	v->frate = bp->rate;
	/* the tables: the exponent is the value times a single-precision
	 * factor, kept unrounded (exact in double), the power in double, one
	 * rounding to single at the end */
	if (bp->b & BASS_B_FILTER_1X) {
		/* 1.x: the tables in double with double constants, stored as
		 * single; the extended range's cutoff stays in double */
		const float cb = (float)(m_cut_24(cutoff) * (double)bp->rate * 0.001217);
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

static int waveform(struct bass_player *bp, int wave, int pos, int itnew, int it, int tremolo)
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
		w = bass_rand(bp) % (tremolo ? 256 : 257);
		break;
	}
	return (pos >= 128) ? -w : w;
}

/* waveform 3 picks sine, ramp or square when the command runs */
static int pick_wave(struct bass_player *bp, int x)
{
	if ((x & 3) == 3)
		return (bass_rand(bp) % 3) | (x & 4);
	return x;
}

/* IT sample autovibrato, once per tick in the channel's own pass: it runs
 * whether or not the voice still sounds, and with the random waveform it
 * draws every time */
static void it_autovibrato(struct bass_player *bp, struct bass_chan *ch)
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
	case 3: w = bass_rand(bp) % 257; break;
	}
	/* the depth from before this tick, so a note's first tick gives 0 */
	v = (ch->av_acc * w) >> 16;
	ch->av_ofs = first ? -v : v;
	ch->av_acc += si->vib_sweep;
	if (ch->av_acc > si->vib_depth * 256)
		ch->av_acc = si->vib_depth * 256;
	ch->av_pos = (ch->av_pos + si->vib_rate) & 255;
}

static void update_voice(struct bass_player *bp, struct bass_chan *ch)
{
	const struct bass_instrument *ip = ch->ip;
	const int xm = is_xm(bp), it = is_it(bp);
	int vol, vv, pan, period, e, sep_surround = 0;

	if (!ch->v.on)
		return;

	/* volume */
	if (ch->fading && ip && ins_mode(bp)) {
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
	vol = CLAMP(vol, 0, 64);
	if (it) {
		uint32_t u = (uint32_t)bp->gvol * (uint32_t)vol * (uint32_t)ch->fade;
		vv = (int)(((uint32_t)ch->chvol * (uint32_t)ch->sgv * (u >> 9)) >> 17);
	} else {
		vv = (int)(((uint32_t)bp->gvol * (uint32_t)vol * (uint32_t)ch->fade) >> 13);
	}
	if (ip && ins_mode(bp) && (ip->env[0].flags & BASS_ENV_ON) && !ch->env_off[0]) {
		e = env_tick(&ch->env[0], &ip->env[0], ch->keyon, xm);
		vv = e * vv >> 6;
		if (it && ch->env[0].ended) {
			ch->fading = 1;
			/* a last value of 0 stops the voice with the 220-frame
			 * fade from where the last tick left it */
			if (ip->env[0].y[ip->env[0].nodes - 1] == 0) {
				voice_stop(bp, ch, 1);
				return;
			}
		}
	}
	ch->vv = vv;

	/* pan */
	pan = ch->pan;
	if (ip && ins_mode(bp) && (ip->env[1].flags & BASS_ENV_ON) && !ch->env_off[1]) {
		const int pe = env_tick(&ch->env[1], &ip->env[1], ch->keyon, xm);
		pan += ((128 - abs(pan - 128)) * (pe - 32)) >> 5;
	}
	if (it) {
		if (ch->panbr_on && (!(bp->b & BASS_B_EFFECTS_1X) || (bp->bs->flags & BASS_FMT_INSTRUMENTS)))
			pan += ch->panbr_ofs;
		if (bp->bs->flags & BASS_FMT_INSTRUMENTS)
			pan += ch->ppan;
		pan = CLAMP(pan, 0, 255);
		/* separation 0..255; above 128 the result can leave 0..255. A
		 * negative one plays as surround. Past 255 BASS reads beyond its
		 * pan table, which can't be reproduced, so it's clamped. */
		pan = bp->bs->separation * (pan - 128) / 128 + 128;
		if (pan < 0)
			sep_surround = 1;
	}
	pan = CLAMP(pan, 0, 255);

	/* frequency */
	period = ch->period + ch->vib_ofs + ch->arp_ofs;
	if (ip && ins_mode(bp) && (ip->env[2].flags & BASS_ENV_ON) && !ch->env_off[2]) {
		const int pe = env_tick(&ch->env[2], &ip->env[2], ch->keyon, xm);
		if (ip->env[2].flags & BASS_ENV_FILTER) {
			filter_update(bp, ch, pe);
		} else if (bp->bs->flags & BASS_FMT_LINEAR) {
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
		if (bp->bs->flags & BASS_FMT_LINEAR) {
			period += d;
		} else {
			const double f = (double)bits_float(bp->pow_bits[MIN(abs(d), 768)]);
			period = (int)((d > 0) ? period * f : period / f);
		}
	}

	ch->freq = period_freq(bp, period, ch->si ? ch->si->tune : 0);
	if (!(bp->bs->flags & BASS_FMT_LINEAR) && (bp->bs->flags & BASS_FMT_NOTXM) && period < 1
	    && !(bp->bs->flags & BASS_FMT_MODPLUG)) {
		voice_stop(bp, ch, 0);
		return;
	}

	/* side volume targets and the step, with the ramp */
	{
		struct bass_voice *v = &ch->v;
		int32_t tgt[2], vl = bp->multiplier * vv;
		const int r = bp->pantab[pan];
		int len, k;

		/* a negative pan (the redrawn random pan, or one separation
		 * pushed below 0) plays as surround */
		v->surround = ch->surround || ch->pan < 0 || sep_surround;
		if (v->surround || bp->chans == 1) {
			/* mono output gives every voice a surround voice's left side */
			tgt[0] = vl * 128;
			tgt[1] = 0;
		} else {
			tgt[0] = vl * (255 - r);
			tgt[1] = vl * r;
		}
		k = freq_step(ch->freq, bp->rate);
		v->step = (v->step < 0) ? -k : k;

		if (!(bp->b & (BASS_B_RAMP | BASS_B_RAMPS))) {
			v->cur[0] = tgt[0];
			v->cur[1] = tgt[1];
			v->ramp_left = 0;
		} else {
			if (ch->new_note) {
				v->cur[0] = v->cur[1] = 0;
				if (bp->b & BASS_B_RAMPS) {
					const int h = smp_get(v->smp, 0, MIN(v->pos, v->smp->length)) >> 8;
					len = (int)(((uint32_t)abs(h) * bp->rate) >> 14) + 1;
				} else {
					len = RAMP_FRAMES(bp->rate);
				}
			} else if (ch->short_ramp || !(bp->b & BASS_B_SLIDE_TICK_RAMP)) {
				len = RAMP_FRAMES(bp->rate);
			} else {
				len = bp->tempo ? (int)(bp->rate * 125 / (bp->tempo * 50)) : 0;
			}
			if (len < 1)
				len = 1;
			v->inc[0] = (tgt[0] - v->cur[0]) / len;
			v->inc[1] = (tgt[1] - v->cur[1]) / len;
			v->ramp_left = (v->inc[0] || v->inc[1]) ? len : 0;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* effects */

/* Dxy, Nxy, Wxy: returns the change on this tick */
static int it_slide(struct bass_player *bp, int param, int tick)
{
	const int hi = param >> 4, lo = param & 15;
	const int fast = (bp->bs->flags & BASS_FMT_FASTSLIDES) != 0;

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
	if (is_s3m(bp))
		return (tick || fast) ? -lo : 0;
	return 0;
}

static void porta_to(struct bass_chan *ch, int speed)
{
	if (!ch->target || !speed)
		return;
	if (ch->period < ch->target) {
		ch->period += speed;
		if (ch->period > ch->target)
			ch->period = ch->target;
	} else if (ch->period > ch->target) {
		ch->period -= speed;
		if (ch->period < ch->target)
			ch->period = ch->target;
	}
}

/* BASS 1.x IT vibrato: the offset comes in steps of 16 period units
 * (before the >> 2). Every tick that computes an offset stores it in the
 * channel, and nothing else writes that value: rows without vibrato, tone
 * portamento and new notes leave it as it is. With old effects, tick 0 of
 * a row that isn't a repeat computes nothing and plays the stored offset,
 * however many rows back the last vibrato tick was. */
static void do_vibrato_1x(struct bass_player *bp, struct bass_chan *ch, int tick, int first)
{
	const int itnew = (bp->bs->flags & BASS_FMT_ITNEW) != 0;
	int u;

	if (!itnew && !tick && first) {
		ch->vib_ofs = ch->vib_store;
		return;
	}
	ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	u = ch->vib_depth * abs(waveform(bp, ch->vib_wave, ch->vib_pos, itnew, 1, 0));
	u = ((itnew ? u >> 6 : u >> 5) + 1) & ~15;
	if (itnew)
		u = (ch->vib_pos < 128) ? -u : u;
	else
		u = (ch->vib_pos >= 128) ? -u : u;
	ch->vib_ofs = ch->vib_store = u >> 2;
}

static void do_vibrato(struct bass_player *bp, struct bass_chan *ch, int tick, int first)
{
	const int it = is_it(bp);
	const int itnew = it && (bp->bs->flags & BASS_FMT_ITNEW);
	int w, v;

	if (it && (bp->b & BASS_B_VIBRATO_1X)) {
		do_vibrato_1x(bp, ch, tick, first);
		return;
	}
	if (itnew) {
		ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	} else if (it) {
		if (tick)
			ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
	} else if (!tick) {
		return; /* XM, MOD, S3M: the last offset stays */
	}
	w = waveform(bp, ch->vib_wave, ch->vib_pos, itnew, it, 0);
	if (w < 0) {
		w = -w;
		v = itnew ? -((ch->vib_depth * w) >> 6) : (ch->vib_depth * w) >> 5;
		v = -v;
	} else {
		v = itnew ? -((ch->vib_depth * w) >> 6) : (ch->vib_depth * w) >> 5;
	}
	ch->vib_ofs = v >> 2;
	if (!it)
		ch->vib_pos = (ch->vib_pos + ch->vib_speed) & 255;
}

static void do_tremolo(struct bass_player *bp, struct bass_chan *ch, int tick)
{
	const int it = is_it(bp);
	const int itnew = it && (bp->bs->flags & BASS_FMT_ITNEW);
	int w, v;

	if (!tick && !itnew)
		return;
	w = waveform(bp, ch->trem_wave, ch->trem_pos, itnew, it, 1);
	v = (ch->trem_depth * abs(w)) >> ((it || is_s3m(bp)) ? 7 : 6);
	ch->trem_ofs = (w < 0) ? -v : v;
	ch->trem_pos = (ch->trem_pos + ch->trem_speed) & 255;
}

static void set_tempo_slide(struct bass_player *bp, int p)
{
	int t = bp->tempo & 255;
	if ((p >> 4) == 0) {
		t -= p & 15;
		if (t < 32)
			t = 32;
	} else if ((p >> 4) == 1) {
		t += p & 15;
		if (t > 255)
			t = (bp->b & BASS_B_TEMPO_511) ? 511 : 255;
	} else {
		return;
	}
	bp->tempo = t;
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

static void retrigger(struct bass_player *bp, struct bass_chan *ch)
{
	if (!ch->smpnum)
		return;
	fade_ahead(bp, ch);
	start_voice(bp, ch, ch->smpnum, 0);
}

/* the effects of a cell on one tick; tick 0 is the row's first */
static void channel_effects(struct bass_player *bp, struct bass_chan *ch, const struct bass_cell *c, int tick,
	int first)
{
	const int it = is_it(bp), xm = is_xm(bp);
	const uint32_t fl = bp->bs->flags;
	int i, has_vib = 0;

	if (!c->ncmd) {
		ch->arp_ofs = 0;
		ch->trem_ofs = 0;
		if (!tick && !(xm && ch->vc_vib))
			ch->vib_ofs = 0;
		return;
	}

	/* arpeggio, tremolo and tremor act on one tick at a time */
	ch->arp_ofs = 0;
	ch->trem_ofs = 0;

	for (i = 0; i < c->ncmd; i++) {
		int cmd = c->cmd[i][0], p = c->cmd[i][1];
		switch (cmd) {
		case BC_VOLUME:
			if (!tick && first) {
				ch->vol = MIN(p, 64);
				ch->short_ramp = 1;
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
			} else {
				porta_to(ch, 4 * ((fl & BASS_FMT_GXXSHARES) ? ch->mem_ef : ch->mem_g));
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
			do_vibrato(bp, ch, tick, first);
			break;
		case BC_XMVCVIBSPEED:
			if (!tick && p)
				ch->vib_speed = 4 * p;
			has_vib = 1;
			ch->vc_vib = 1;
			do_vibrato(bp, ch, tick, first);
			break;
		case BC_XMVCVIBDEPTH:
			if (!tick && p)
				ch->vib_depth = 4 * p;
			has_vib = 1;
			ch->vc_vib = 1;
			do_vibrato(bp, ch, tick, first);
			break;
		case BC_TONEPORTAVOL:
			if (tick)
				porta_to(ch, 4 * ch->mem_g);
			goto xm_volslide;
		case BC_VIBRATOVOL:
			has_vib = 1;
			do_vibrato(bp, ch, tick, first);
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
			}
			break;
		case BC_TREMOLO:
			if (!tick) {
				if (p >> 4) ch->trem_speed = 4 * (p >> 4);
				if (p & 15) ch->trem_depth = p & 15;
			}
			do_tremolo(bp, ch, tick);
			break;
		case BC_VOLSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_d = p;
			d = it_slide(bp, ch->mem_d, tick);
			if (d) {
				ch->vol = CLAMP(ch->vol + d, 0, 64);
			}
			break;
		}
		case BC_CHANVOLSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_n = p;
			d = it_slide(bp, ch->mem_n, tick);
			ch->chvol = CLAMP(ch->chvol + d, 0, 64);
			break;
		}
		case BC_GLOBALSLIDE: {
			int d;
			if (!tick && p)
				ch->mem_w = p;
			d = it_slide(bp, ch->mem_w, tick);
			bp->gvol = CLAMP(bp->gvol + d, 0, 128);
			break;
		}
		case BC_XMGLOBALSLIDE:
			if (!tick && p)
				ch->mem_h = p;
			/* Under a pattern delay retail BASS skips tick 1 of the row's
			 * first play as well as tick 0, and slides on every tick of the
			 * repeats, tick 0 included. Seen in its renders of an EEx row
			 * with Hxy; the decomp's specs don't cover it. */
			if (bp->reps ? (!first || tick >= 2) : tick != 0) {
				const int m = ch->mem_h;
				bp->gvol += (m >> 4) ? (m >> 4) : -(m & 15);
				bp->gvol = CLAMP(bp->gvol, 0, 64);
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
			if (it || is_s3m(bp)) {
				if (!tick && p)
					ch->mem_j = p;
				p = ch->mem_j;
			}
			if (!p)
				break;
			x = p >> 4;
			y = p & 15;
			k = xm ? (bp->speed - tick) % 3 : tick % 3;
			if (k < 0)
				k += 3;
			k = (k == 0) ? 0 : (k == 1) ? x : y;
			if (fl & BASS_FMT_LINEAR) {
				ch->arp_ofs = -64 * k;
			} else {
				ch->arp_ofs = (int)((double)ch->period * arp_factor(bp, k)) - ch->period;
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
					retrigger(bp, ch);
				}
			} else if (tick && !(tick % y)) {
				retrig_volume(ch, ch->mem_q >> 4);
				retrigger(bp, ch);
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
				retrigger(bp, ch);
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
					ch->panbr_ofs = (ch->panbr_depth * (bass_rand(bp) % 513 - 256)) >> 5;
					ch->panbr_pos = 0;
				}
				ch->panbr_pos = (ch->panbr_pos + 1) & 255;
			} else {
				const int w = waveform(bp, ch->panbr_wave, ch->panbr_pos, 0, 0, 0);
				const int v = (ch->panbr_depth * abs(w)) >> 5;
				ch->panbr_ofs = (w < 0) ? -v : v;
				ch->panbr_pos = (ch->panbr_pos + ch->panbr_speed) & 255;
			}
			break;
		case BC_KEYOFF:
			if (!tick)
				ch->keyoff_tick = p;
			if (tick == ch->keyoff_tick && tick)
				note_off(bp, ch, 0);
			break;
		case BC_ENVPOS:
			if (!tick && ch->ip) {
				int k;
				for (k = 0; k < 2; k++) {
					const struct bass_env *e = &ch->ip->env[k];
					int n = 0;
					while (n + 1 < e->nodes && e->x[n + 1] <= p)
						n++;
					if (!e->nodes)
						continue;
					env_jump(&ch->env[k], e, n);
					if (p > e->x[n] && n + 1 < e->nodes) {
						ch->env[k].value += ch->env[k].slope * (p - e->x[n]);
						ch->env[k].pos = p;
					}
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
			case 4: if (!tick) ch->vib_wave = pick_wave(bp, x); break;
			case 7: if (!tick) ch->trem_wave = pick_wave(bp, x); break;
			case 9:
				if (x ? (tick && !(tick % x)) : !tick)
					retrigger(bp, ch);
				break;
			case 0xA:
				if (!tick && (first || !xm)) {
					if (x) ch->mem_ea = x;
					ch->vol = MIN(ch->vol + ch->mem_ea, 64);
				}
				break;
			case 0xB:
				if (!tick && (first || !xm)) {
					if (x) ch->mem_eb = x;
					ch->vol = MAX(ch->vol - ch->mem_eb, 0);
				}
				break;
			case 0xC:
				if (tick == x) {
					ch->vol = 0;
					ch->short_ramp = 1;
				}
				break;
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
			case 3: if (!tick) ch->vib_wave = pick_wave(bp, x); break;
			case 4: if (!tick) ch->trem_wave = pick_wave(bp, x); break;
			case 5: if (!tick) ch->panbr_wave = x; break;
			case 7:
				if (tick)
					break;
				switch (x) {
				case 0: case 1: case 2: {
					int k;
					for (k = 0; k < bp->bg_top; k++) {
						struct bass_chan *b = &bp->bg[k];
						if (!b->v.on || b->master != (int)(ch - bp->ch))
							continue;
						if (x == 0) voice_stop(bp, b, 1);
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
					if (!(bp->b & BASS_B_EFFECTS_1X))
						ch->ppan = 0;
				}
				break;
			case 9:
				if (!tick && x == 1)
					ch->surround = 1;
				if (!tick && x == 0xE && ch->v.step < 0 && !(bp->b & BASS_B_EFFECTS_1X))
					ch->v.step = -ch->v.step;
				if (!tick && x == 0xF && ch->v.step > 0 && !(bp->b & BASS_B_EFFECTS_1X))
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
				apply_zxx(bp, ch, p);
			break;
		}
	}

	/* without vibrato on the row the offset goes, except an XM volume
	 * column vibrato's, which stays until a note or a pitch effect */
	if (!has_vib && !tick && !(xm && ch->vc_vib))
		ch->vib_ofs = 0;
}

static void channel_row_cell(struct bass_player *bp, struct bass_chan *ch, const struct bass_cell *c);

/* An IT Zxx: the cutoff, resonance or filter mode its macro sets, and the
 * sounding voice's coefficients */
static void apply_zxx(struct bass_player *bp, struct bass_chan *ch, int p)
{
	int kind, val;

	if (p < 0x80) {
		kind = bp->bs->sfx_macro[ch->sfx & 15];
		val = p;
	} else {
		kind = bp->bs->zxx_macro[p - 0x80][0];
		val = bp->bs->zxx_macro[p - 0x80][1];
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
		filter_update(bp, ch, -1);
}

/* tick-0 work for a channel's cell: instrument, note, then effects */
static void channel_row(struct bass_player *bp, struct bass_chan *ch, const struct bass_cell *c)
{
	int i;

	/* 2.0.0.18 and 1.x read Gxx with an instrument and no note as if the
	 * cell held the channel's current note, the last one that started, so
	 * the slide turns back toward it */
	if ((bp->b & BASS_B_GXX_INS_NOTE) && is_it(bp) && c->instr && !c->note && !ch->no_note) {
		for (i = 0; i < c->ncmd; i++) {
			if (c->cmd[i][0] == BC_TONEPORTA) {
				struct bass_cell t = *c;
				t.note = ch->start_note + 1;
				channel_row_cell(bp, ch, &t);
				return;
			}
		}
	}
	channel_row_cell(bp, ch, c);
}

static void channel_row_cell(struct bass_player *bp, struct bass_chan *ch, const struct bass_cell *c)
{
	const int it = is_it(bp), xm = is_xm(bp);
	const uint32_t fl = bp->bs->flags;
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
				apply_zxx(bp, ch, c->cmd[i][1]);

	if (c->instr) {
		ch->ins = c->instr;
		ch->ip = (ins_mode(bp) && c->instr <= bp->bs->ninstruments) ? &bp->bs->instruments[c->instr] : NULL;
		/* XM, MOD and MTM: an instrument number asks for the short ramp,
		 * unless the row has a key off. It only shows where the voice
		 * carries on, since a note start has its own ramp. IT and S3M
		 * instrument numbers never do. */
		if (!it && !is_s3m(bp) && c->note != BASS_NOTE_OFF)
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
	if (!(bp->b & BASS_B_EFFECTS_1X)) {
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
			smpnum = map_note(bp, ch->ins, n, &note);
			/* With Gxx sharing E/F's memory, another instrument (in 1.x
			 * also another sample of the same one) starts its sample at
			 * the old pitch and the slide goes on */
			const int restart = (fl & BASS_FMT_GXXSHARES) && smpnum
				&& ((c->instr && !same_ins) || ((bp->b & BASS_B_EFFECTS_1X) && smpnum != ch->smpnum));
			if (it && restart) {
				/* the new sample starts at the old pitch and the slide goes on */
				const int period = ch->period;
				trigger_note(bp, ch, n, 1, 0, 0, 1);
				ch->period = period;
				ch->target = note_period(bp, play_note_number(bp, ch, ch->note), ch);
			} else {
				if (!xm && sample_info(bp, smpnum))
					ch->si = sample_info(bp, smpnum);
				ch->target = note_period(bp, play_note_number(bp, ch, note), ch);
				if (xm)
					ch->si = keep;
				else
					ch->smpnum = smpnum ? smpnum : ch->smpnum;
				if (!xm && smpnum)
					ch->si = sample_info(bp, smpnum);
			}
			ch->last_note = n;
			if (c->instr)
				instrument_defaults(bp, ch, n, !it_ins_mode(bp));
			/* IT with compatible Gxx: an instrument number on a Gxx
			 * row restarts the envelopes that don't carry */
			if (it_ins_mode(bp) && c->instr && ch->ip && !restart && !(fl & BASS_FMT_GXXSHARES)) {
				for (i = 0; i < 3; i++)
					if (!(ch->ip->env[i].flags & BASS_ENV_CARRY))
						env_reset(&ch->env[i], &ch->ip->env[i]);
			}
			/* Gxx on a playing channel: a new instrument gets the full pass,
			 * the same one only the volume (and the pan with compatible
			 * Gxx); a note alone draws nothing */
			if (it_ins_mode(bp) && c->instr) {
				if (!same_ins)
					note_pass(bp, ch, 1, 1);
				else
					note_pass(bp, ch, 1, !(fl & BASS_FMT_GXXSHARES));
			}
		} else {
			if (c->instr)
				instrument_defaults(bp, ch, n, 1);
			if (trigger_note(bp, ch, n, c->instr != 0, offset, has_offset, 0)) {
				ch->target = ch->period;
				/* a pan-only pass, then with an instrument a full one */
				if (it_ins_mode(bp)) {
					note_pass(bp, ch, 0, 1);
					if (c->instr)
						note_pass(bp, ch, 1, 1);
				}
			}
		}
		ch->vc_vib = 0;
		ch->vib_ofs = 0;
	} else if (c->note == BASS_NOTE_OFF) {
		note_off(bp, ch, c->instr != 0);
		if (c->instr)
			instrument_defaults(bp, ch, -1, 1);
		ch->no_note = 1;
	} else if (c->note == BASS_NOTE_CUT) {
		voice_stop(bp, ch, 1);
		ch->no_note = 1;
	} else if (c->instr && (is_s3m(bp) || (it && !(fl & BASS_FMT_INSTRUMENTS)))) {
		/* an instrument alone plays the channel's note again, unless the
		 * last thing on the channel was a note cut or off */
		if (!ch->no_note) {
			instrument_defaults(bp, ch, ch->last_note, 1);
			if (trigger_note(bp, ch, ch->last_note, 1, offset, has_offset, 0))
				ch->target = ch->period;
		}
	} else if (c->instr) {
		if (it_ins_mode(bp)) {
			/* Nothing after a note cut or off. On a playing channel a
			 * Gxx row or the channel's own instrument leaves the voice
			 * running and only resets the volume, with the row's passes.
			 * Otherwise the old voice gets the NNA and the instrument
			 * starts on the channel's current note. */
			if (ch->no_note) {
				/* nothing */
			} else if (playing && (porta || same_ins)) {
				instrument_defaults(bp, ch, -1, 0);
				/* Gxx with an instrument and no note: with shared Gxx
				 * the envelopes restart and the pan resets too, with
				 * compatible Gxx only the volume resets */
				if (porta && (fl & BASS_FMT_GXXSHARES) && ch->ip) {
					for (i = 0; i < 3; i++)
						if (!(ch->ip->env[i].flags & BASS_ENV_CARRY))
							env_reset(&ch->env[i], &ch->ip->env[i]);
				}
				if (porta)
					note_pass(bp, ch, 1, (fl & BASS_FMT_GXXSHARES) != 0);
				else
					note_pass(bp, ch, 1, !(fl & BASS_FMT_ITNEW));
			} else {
				instrument_defaults(bp, ch, ch->last_note, 1);
				if (trigger_note(bp, ch, ch->last_note, 1, offset, has_offset, 0)) {
					ch->target = ch->period;
					note_pass(bp, ch, 1, 1);
				}
			}
		} else {
			instrument_defaults(bp, ch, -1, 1);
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

/* ------------------------------------------------------------------------ */
/* rows and orders */

static int order_playable(const struct bass_player *bp, int o)
{
	const int p = bp->bs->orders[o];
	if (p >= 254 && bp->bs->model.it_orders)
		return 0; /* a marker, whatever the format */
	return p < bp->bs->npatterns && bp->bs->rows[p] != 0;
}

/* the next playable order from o, or -1 at the end of the song */
static int find_order(const struct bass_player *bp, int o)
{
	const int end_mark = is_it(bp) || is_s3m(bp) || bp->bs->model.it_orders;
	for (; o < bp->bs->norders; o++) {
		const int p = bp->bs->orders[o];
		if (p == 255 && end_mark)
			return -1;
		if (order_playable(bp, o))
			return o;
	}
	return -1;
}

static void cell_at(struct bass_player *bp, int c, struct bass_cell *out)
{
	bass_song_cell(bp->bs, &bp->last_row, bp->pattern, bp->row, c, out);
}

/* the cell's note delay, or -1 for none */
static int cell_delay(const struct bass_player *bp, const struct bass_chan *ch, const struct bass_cell *c)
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
	(void)bp;
	return -1;
}

/* speed, tempo, global volume, jumps, pattern loop and delay: everything
 * that acts on the song, before the channels */
/* E6x jumps back to the loop start; in XM the next order then starts at
 * that row too, until the order changes */
static void xm_loop_jump(struct bass_player *bp, struct bass_chan *ch)
{
	bp->next_order = bp->order;
	bp->next_row = ch->loop_row;
	bp->jump_pending = 4;
	if (!is_mod(bp))
		bp->break_row = ch->loop_row;
}

static void row_globals(struct bass_player *bp, int tick_)
{
	const int it = is_it(bp), xm = is_xm(bp);
	int c, i;

	for (c = 0; c < bp->bs->channels && c < 64; c++) {
		const struct bass_cell *cell = &bp->ch[c].cell;
		struct bass_chan *ch = &bp->ch[c];
		/* A cell with a note delay skips its row-level commands (speed,
		 * set tempo, jumps, breaks, pattern loop and delay); its global
		 * volume and tempo slides run from the delay tick on. */
		const int delayed = ch->delayed;
		int tick = tick_;
		if (delayed) {
			if (bp->rep || tick_ < ch->delay)
				continue;
			tick = tick_ - ch->delay;
		}
		for (i = 0; i < cell->ncmd; i++) {
			const int cmd = cell->cmd[i][0];
			int p = cell->cmd[i][1];
			if (delayed && cmd != BC_GLOBALVOL && cmd != BC_TEMPO)
				continue;
			switch (cmd) {
			case BC_SPEED:
				if (!tick && p)
					bp->speed = p;
				break;
			case BC_XMSPEED:
				if (tick)
					break;
				if (p < 0x20 || (bp->bs->flags & BASS_FMT_VBLANK)) {
					if (p || !is_mod(bp))
						bp->speed = p;
				} else {
					bp->tempo = p;
				}
				break;
			case BC_TEMPO:
				if (!tick && !p)
					p = ch->mem_t;
				else if (!tick)
					ch->mem_t = p;
				if (p >= 0x21) {
					if (!tick && !delayed)
						bp->tempo = p;
				} else if (tick) {
					if (p == 0x20 && !(bp->b & BASS_B_T20_IGNORED)) {
						bp->tempo = 32;
					} else {
						set_tempo_slide(bp, p);
					}
				} else if (p == 0x20 && !(bp->b & BASS_B_T20_IGNORED) && !delayed) {
					bp->tempo = 32;
				}
				break;
			case BC_GLOBALVOL:
				if (!tick)
					bp->gvol = MIN(p, it ? 128 : 64);
				break;
			case BC_JUMP:
				/* 1.x ignores a Bxx on the last order unless the song loops */
				if ((bp->b & BASS_B_BXX_LAST) && !bp->loops && bp->order >= bp->bs->norders - 1)
					break;
				if (!tick && !bp->rep) {
					bp->next_order = p;
					if (!bp->jump_pending)
						bp->next_row = 0;
					bp->jump_pending |= 1;
				}
				break;
			case BC_BREAK:
				if (!tick && !bp->rep) {
					if (!it)
						p = (p >> 4) * 10 + (p & 15);
					if (!(bp->jump_pending & 1))
						bp->next_order = bp->order + 1;
					bp->next_row = p;
					bp->jump_pending |= 2;
				}
				break;
			case BC_SPECIAL:
				if (!p)
					p = ch->mem_s;
				if (tick || bp->rep)
					break;
				if ((p >> 4) == 0xE && !bp->reps)
					bp->reps = p & 15;
				else if ((p >> 4) == 6)
					bp->extra_ticks += p & 15;
				else if ((p >> 4) == 0xB) {
					if (!(p & 15)) {
						ch->loop_row = bp->row;
					} else if (ch->loop_count) {
						if (--ch->loop_count) {
							bp->next_order = bp->order;
							bp->next_row = ch->loop_row;
							bp->jump_pending = 4;
						} else {
							ch->loop_row = bp->row + 1;
						}
					} else {
						ch->loop_count = p & 15;
						bp->next_order = bp->order;
						bp->next_row = ch->loop_row;
						bp->jump_pending = 4;
					}
				}
				break;
			case BC_XMEXTRA:
				if (tick || bp->rep)
					break;
				if ((p >> 4) == 0xE && !bp->reps)
					bp->reps = p & 15;
				else if ((p >> 4) == 6) {
					if (!(p & 15)) {
						ch->loop_row = bp->row;
						ch->e6x_order = -1;
					} else if (ch->loop_count) {
						if (--ch->loop_count)
							xm_loop_jump(bp, ch);
						ch->e6x_order = bp->order;
						ch->e6x_row = bp->row;
					} else {
						/* A new count on an E6x when the channel's last
						 * counting E6x sits on another row of this order:
						 * two loops share a start and never finish, which
						 * BASS takes as the end of the song. */
						if (ch->e6x_order == bp->order && ch->e6x_row != bp->row)
							bp->end_after_row = 1;
						ch->e6x_order = bp->order;
						ch->e6x_row = bp->row;
						ch->loop_count = p & 15;
						xm_loop_jump(bp, ch);
					}
				}
				break;
			}
		}
	}
	(void)xm;
}

static void record_row(struct bass_player *bp)
{
	int i;
	if (bp->nhist == 4) {
		for (i = 0; i < 3; i++)
			bp->hist[i] = bp->hist[i + 1];
		bp->nhist = 3;
	}
	bp->hist[bp->nhist].frame = bp->delivered;
	bp->hist[bp->nhist].order = bp->order;
	bp->hist[bp->nhist].row = bp->row;
	bp->nhist++;
	bp->row_started = 1;
}

/* Whether a pending jump to (o, r) goes back, for STOPBACK. 2.x counts a
 * Bxx or Cxx to a lower order, or to an earlier row of the same one. 1.x
 * compares orders alone, and doesn't tell a seek from a pattern jump. Pattern
 * loops and the wrap at the end never count. */
static int back_jump(const struct bass_player *bp, int o, int r)
{
	if (bp->ruleset == TABBY_SONG_RULES_BASS18)
		return (bp->jump_pending & (1 | 2 | 8)) && o < bp->order;
	return (bp->jump_pending & (1 | 2)) && (o < bp->order || (o == bp->order && r < bp->row));
}

/* Whether the next row, in order o, belongs to the pattern that's playing:
 * the row below, or a pattern loop's start. An edit can have given the order
 * another pattern, which then waits until the order is played again. */
static int stays_in_pattern(const struct bass_player *bp, int o)
{
	return bp->in_pattern && o == bp->order && !(bp->jump_pending & ~4);
}

/* moves to the next row; returns 0 at the end of the song */
static int next_row(struct bass_player *bp)
{
	int o, r, at_break_row = 0, stays;

	if (bp->end_after_row && !bp->loops) {
		bp->ended = 1;
		return 0;
	}
	bp->end_after_row = 0;
	if (bp->jump_pending) {
		o = bp->next_order;
		r = bp->next_row;
	} else {
		o = bp->order;
		r = bp->row + 1;
		if (bp->pattern < 0 || r >= bp->bs->rows[bp->pattern]) {
			o++;
			r = 0;
		}
	}
	stays = stays_in_pattern(bp, o);
	if ((bp->b & BASS_B_STOPBACK) && back_jump(bp, o, r)) {
		/* without loops left the row holding the jump was the last one;
		 * otherwise the jump is taken, using up a loop */
		if (!bp->loops) {
			bp->ended = 1;
			return 0;
		}
		if (bp->loops > 0)
			bp->loops--;
		bp->wrapped = 1;
	}
	if (o != bp->order && bp->pattern >= 0 && bp->break_row && !(bp->jump_pending & 2)) {
		r = bp->break_row;
		at_break_row = 1;
	}
	if (o != bp->order)
		bp->break_row = 0;
	bp->jump_pending = 0;
	if (o != bp->order || bp->pattern < 0) {
		int f = find_order(bp, o);
		if (f < 0) {
			if (!bp->loops) {
				bp->ended = 1;
				return 0;
			}
			if (bp->loops > 0)
				bp->loops--;
			f = find_order(bp, bp->bs->restart);
			if (f < 0)
				f = find_order(bp, 0);
			if (f < 0) {
				bp->ended = 1;
				return 0;
			}
			bp->wrapped = 1;
			if (!at_break_row)
				r = (o == bp->next_order) ? r : 0;
		}
		o = f;
	}
	bp->order = o;
	if (!stays)
		bp->pattern = bp->bs->orders[o];
	bp->in_pattern = 1;
	if (r >= bp->bs->rows[bp->pattern])
		r = 0;
	bp->row = r;
	return 1;
}

/* Whether the row after this one holds an XM F00. BASS reads the next row
 * as the last tick of the current one starts, so F00 acts a tick early. */
static int next_row_stops(struct bass_player *bp)
{
	int o = bp->order, r = bp->row + 1, p, c, i;

	if (bp->jump_pending) {
		o = bp->next_order;
		r = bp->next_row;
	} else if (bp->pattern < 0 || r >= bp->bs->rows[bp->pattern]) {
		o++;
		r = 0;
	}
	if (stays_in_pattern(bp, o)) {
		p = bp->pattern;
	} else {
		o = find_order(bp, o);
		if (o < 0)
			return 0;
		p = bp->bs->orders[o];
	}
	if (r >= bp->bs->rows[p])
		r = 0;
	for (c = 0; c < bp->bs->channels; c++) {
		struct bass_cell cell;
		bass_song_cell(bp->bs, &bp->last_row, p, r, c, &cell);
		for (i = 0; i < cell.ncmd; i++)
			if (cell.cmd[i][0] == BC_XMSPEED && cell.cmd[i][1] == 0)
				return 1;
	}
	return 0;
}

static void run_tick(struct bass_player *bp)
{
	int c, i;
	const int nchan = MIN(bp->bs->channels, 64);

	bp->fresh = 0;
	bp->chan_top = MAX(bp->chan_top, nchan);
	/* ramps stop where they are; voices that were silent start from 0 */
	for (c = 0; c < voice_count(bp); c++) {
		struct bass_chan *ch = voice_at(bp, c);
		ch->v.ramp_left = 0;
		ch->v.inc[0] = ch->v.inc[1] = 0;
		if (ch->vv_zero) {
			ch->v.cur[0] = ch->v.cur[1] = 0;
		}
		if (ch->stop_next) {
			ch->stop_next = 0;
			ch->v.on = 0;
			ch->v.cur[0] = ch->v.cur[1] = 0;
		}
		ch->new_note = 0;
		ch->short_ramp = 0;
	}

	/* the next tick, or the next row */
	bp->tick++;
	if (is_xm(bp) && !(bp->bs->flags & BASS_FMT_VBLANK) && bp->loops
	    && bp->tick == bp->speed + bp->extra_ticks - 1 && bp->rep >= bp->reps && next_row_stops(bp)) {
		/* speed 0 ends the song; with LOOP it starts again from a full
		 * reset, and this tick goes silent */
		const int tempo = bp->tempo;
		const uint64_t delivered = bp->delivered;
		const int loops = bp->loops;
		const uint64_t base = bp->seek_base;
		bass_player_play(bp, 0, 0);
		bp->loops = (loops > 0) ? loops - 1 : loops;
		bp->delivered = delivered;
		bp->seek_base = base;
		bp->wrapped = 1;
		bp->tick_left = tempo ? (int)(bp->rate * 125 / (tempo * 50)) : 0;
		return;
	}
	if (bp->tick >= bp->speed + bp->extra_ticks) {
		bp->tick = 0;
		if (bp->rep < bp->reps) {
			bp->rep++;
		} else {
			bp->rep = 0;
			bp->reps = 0;
			bp->extra_ticks = 0;
			if (!next_row(bp))
				return;
			record_row(bp);
			for (c = 0; c < nchan; c++) {
				struct bass_chan *ch = &bp->ch[c];
				cell_at(bp, c, &ch->cell);
				ch->delay = cell_delay(bp, ch, &ch->cell);
				ch->delayed = ch->delay >= 0;
				if (ch->delay < 0)
					ch->delay = 0;
				ch->keyoff_tick = -1;
			}
		}
	}

	{
		const int first = bp->rep == 0;
		const int tick = bp->tick;

		row_globals(bp, tick);
		for (c = 0; c < nchan; c++) {
			struct bass_chan *ch = &bp->ch[c];
			if (ch->delayed) {
				/* A delayed cell does its tick-0 work on tick x of every
				 * play of the row, repeats under a pattern delay
				 * included (the decomp's SPEC-formats 4.2). S6x's extra
				 * ticks are numbered speed - x up to speed - 1, so a delay
				 * landing on one acts there again. A delay of the speed or
				 * more never acts. On the first play nothing runs before
				 * tick x; on the repeats the effects run on those ticks
				 * as on any tick but 0. */
				const int t = tick >= bp->speed ? tick - bp->extra_ticks : tick;
				int et;
				if (ch->delay >= bp->speed || (first && tick < ch->delay))
					continue;
				if (t == ch->delay) {
					channel_row(bp, ch, &ch->cell);
					et = 0;
				} else if (tick > ch->delay) {
					et = tick - ch->delay;
				} else {
					et = tick + bp->speed - ch->delay;
				}
				if (is_it(bp))
					it_autovibrato(bp, ch);
				channel_effects(bp, ch, &ch->cell, et, 1);
				continue;
			}
			if (!tick && first)
				channel_row(bp, ch, &ch->cell);
			if (is_it(bp))
				it_autovibrato(bp, ch);
			channel_effects(bp, ch, &ch->cell, tick, first);
		}
	}

	/* period limits */
	for (c = 0; c < bp->chan_top; c++) {
		struct bass_chan *ch = &bp->ch[c];
		const uint32_t fl = bp->bs->flags;
		if (!ch->v.on || ch->new_note || (fl & BASS_FMT_MODPLUG))
			continue;
		if (!(fl & BASS_FMT_NOTXM)) {
			ch->period = CLAMP(ch->period, (fl & BASS_FMT_LINEAR) ? 1537 : 1, 32767);
		} else if (fl & BASS_FMT_LINEAR) {
			if (fl & BASS_FMT_IT) {
				if (ch->period > 15359)
					voice_stop(bp, ch, 1);
			} else {
				if (ch->period < 1)
					ch->period = 1;
				if (ch->period > 9216)
					voice_stop(bp, ch, 1);
			}
		}
	}

	for (c = 0; c < voice_count(bp); c++) {
		struct bass_chan *ch = voice_at(bp, c);
		if (!ch->v.on) {
			ch->vv_zero = 0;
			continue;
		}
		update_voice(bp, ch);
		ch->vv_zero = ch->v.on && ch->vv == 0;
	}
	while (bp->bg_top && !bp->bg[bp->bg_top - 1].v.on)
		bp->bg_top--;
	(void)i;

	/* a tempo of 0 gives a quotient of 0, as the reference build's integer
	 * division does on arm64 */
	bp->tick_left = bp->tempo ? (int)(bp->rate * 125 / (bp->tempo * 50)) : 0;
	if (bp->tick_left < 1)
		bp->tick_left = 1;
}

/* ------------------------------------------------------------------------ */
/* the mixer */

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
	int32_t L = v->cur[0] + k * dl, R = v->cur[1] + k * dr;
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
		if (stereo && !surround && !mono) {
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
			L += dl;
			R += dr;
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

static inline TABBY_ALWAYS_INLINE void mix_plain(const struct bass_player *bp, const struct bass_voice *v,
	int32_t *acc, int n, const int bits8, const int stereo, const int edge, const int mono)
{
	const int grouped = (bp->b & BASS_B_MMX) ? (n & ~3) : 0;
	const int inter = !(bp->b & BASS_B_NONINTER);
	const int ramp = v->inc[0] || v->inc[1];
	const int neg_first = v->ramp_left > 0 || (bp->b & BASS_B_SURROUND_1X) != 0;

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

/* A filtered voice under 1.x: the IIR summed in double (y2's term before
 * y1's), the history rounded to single but the output from the double sum,
 * and the ramp's gains in double */
static inline TABBY_ALWAYS_INLINE void mix_filter_1x(struct bass_voice *v, int32_t *restrict acc, int n,
	const int bits8, const int stereo, const int edge, const int mono)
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
		acc_add(acc, k, mono, (int32_t)nearbyint(y[0] * gl), mono ? 0 : (int32_t)nearbyint(y[stereo] * gr));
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
 * rounded to single, and the voice stores it as single when the call ends. */
static inline TABBY_ALWAYS_INLINE void filter_run(struct bass_voice *v, int32_t *restrict acc, int n,
	const int bits8, const int stereo, const int edge, const int mono, const int highpass, const int ramp)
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
		l = (int32_t)nearbyint(y[0] * gl);
		r = mono ? 0 : surround ? (int32_t)-(uint32_t)l : (int32_t)nearbyint(y[stereo] * gr);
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

static inline TABBY_ALWAYS_INLINE void mix_run_t(struct bass_player *bp, struct bass_voice *v, int32_t *acc, int n,
	const int bits8, const int stereo, const int edge, const int mono)
{
	if (!v->filter)
		mix_plain(bp, v, acc, n, bits8, stereo, edge, mono);
	else if (bp->b & BASS_B_FILTER_1X)
		mix_filter_1x(v, acc, n, bits8, stereo, edge, mono);
	else if (edge || v->highpass)
		filter_run(v, acc, n, bits8, stereo, edge, mono, v->highpass, v->ramp_left > 0);
	else if (v->ramp_left > 0)
		filter_run(v, acc, n, bits8, stereo, edge, mono, 0, 1);
	else
		filter_run(v, acc, n, bits8, stereo, edge, mono, 0, 0);
}

#undef PT

static void mix_run(struct bass_player *bp, struct bass_voice *v, int32_t *acc, int n)
{
	const struct bass_smp *s = v->smp;
	/* the highest point the run reads is the one after the furthest frame */
	const int64_t base = (int64_t)v->pos * 32768 + v->frac;
	const int64_t last = base + (int64_t)(n - 1) * v->step;
	const int64_t top = floor_div(base > last ? base : last, 32768) + 1;
	const int edge = top >= (int64_t)s->edge_from;

#define MIX_RUN(b8, st) do { \
		if (bp->chans == 1) \
			edge ? mix_run_t(bp, v, acc, n, b8, st, 1, 1) : mix_run_t(bp, v, acc, n, b8, st, 0, 1); \
		else \
			edge ? mix_run_t(bp, v, acc, n, b8, st, 1, 0) : mix_run_t(bp, v, acc, n, b8, st, 0, 0); \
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

static void mix_voice(struct bass_player *bp, struct bass_voice *v, int32_t *acc, int n)
{
	while (n > 0 && v->on) {
		const struct bass_smp *s = v->smp;
		int cnt = n;
		int64_t total;

		/* loops and the sample end */
		if (v->step >= 0) {
			if (v->lmode == 1) {
				while (v->pos >= v->lend)
					v->pos += v->lstart - v->lend;
			} else if (v->lmode == 2) {
				if (v->pos >= v->lend) {
					v->pos = 2 * v->lend - v->pos - 1;
					v->step = -v->step;
					v->frac = 32767 - v->frac;
				}
			} else if (v->pos >= s->length) {
				v->on = 0;
				break;
			}
		} else if (v->lmode == 2) {
			if ((int32_t)v->pos < (int32_t)v->lstart) {
				v->pos = 2 * v->lstart - v->pos - (is_xm(bp) ? 1 : 0);
				v->step = -v->step;
				v->frac = 32767 - v->frac;
			}
		} else if (v->lmode == 1) {
			/* playing backwards (S9F) through a forward loop */
			while ((int32_t)v->pos < (int32_t)v->lstart)
				v->pos += v->lend - v->lstart;
		} else if ((int32_t)v->pos < 0) {
			v->on = 0;
			break;
		}
		if (v->pos > s->length) {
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

		mix_run(bp, v, acc, cnt);

		total = (int64_t)v->frac + (int64_t)cnt * v->step;
		{
			const int64_t ip = floor_div(total, 32768);
			v->pos = (uint32_t)((int64_t)v->pos + ip);
			v->frac = (uint32_t)(total - ip * 32768);
		}
		if (v->ramp_left > 0) {
			v->cur[0] += cnt * v->inc[0];
			v->cur[1] += cnt * v->inc[1];
			v->ramp_left -= cnt;
			if (!v->ramp_left)
				v->inc[0] = v->inc[1] = 0;
		}
		acc += bp->chans * cnt;
		n -= cnt;
	}
}

/* The most frames mixed at a time: (rate >> 6) * 2 + 2 stereo frames, or
 * without the + 2 under PIECE_1378. BASS counts the limit in 4-byte units, a
 * stereo 16-bit frame, so in mono it covers twice as many frames
 * (SPEC-player-bass 6.6); that's the whole accumulator. */
static void set_piece(struct bass_player *bp)
{
	const int units = (int)(bp->acc_rate >> 6) * 2 + ((bp->b & BASS_B_PIECE_1378) ? 0 : 2);
	bp->piece = units * (3 - bp->chans);
}

static int acc_setup(struct bass_player *bp, unsigned rate)
{
	const int values = (int)(rate >> 6) * 4 + 4;
	int32_t *acc, *drop;
	if (bp->acc && bp->acc_rate == rate)
		return 0;
	acc = tabby_song_mem_zalloc(bp->mem, (size_t)values * sizeof(int32_t));
	if (!acc)
		return -1;
	drop = tabby_song_mem_zalloc(bp->mem, (size_t)values * sizeof(int32_t));
	if (!drop) {
		tabby_song_mem_free(bp->mem, acc, (size_t)values * sizeof(int32_t));
		return -1;
	}
	if (bp->acc) {
		tabby_song_mem_free(bp->mem, bp->acc, (size_t)bp->acc_values * sizeof(int32_t));
		tabby_song_mem_free(bp->mem, bp->drop, (size_t)bp->acc_values * sizeof(int32_t));
	}
	bp->acc = acc;
	bp->drop = drop;
	bp->acc_values = values;
	bp->acc_frames = values / bp->chans;
	bp->acc_rate = rate;
	bp->rate = rate;
	set_piece(bp);
	return 0;
}

static void mixer_reset(struct bass_player *bp)
{
	int c;
	if (bp->acc)
		memset(bp->acc, 0, (size_t)bp->acc_values * sizeof(int32_t));
	bp->acc_used = 0;
	bp->tick_left = 0;
	bp->pending = bp->span_left = 0;
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		ch->v.cur[0] = ch->v.cur[1] = 0;
		ch->v.inc[0] = ch->v.inc[1] = 0;
		ch->v.ramp_left = 0;
	}
	compute_gain(bp);
}

/* drops the first n frames of the accumulator */
static void acc_shift(struct bass_player *bp, int n)
{
	const int left = MAX(bp->acc_used - n, 0), ch = bp->chans;

	if (left)
		memmove(bp->acc, bp->acc + n * ch, (size_t)(left * ch) * sizeof(int32_t));
	if (bp->acc_used)
		memset(bp->acc + left * ch, 0, (size_t)((bp->acc_used - left) * ch) * sizeof(int32_t));
	bp->acc_used = left;
}

/* Converts n frames of the accumulator into out, as one of the
 * TABBY_PLAYER_* formats. The 32-bit forms come from the accumulator the way
 * the 16-bit form does (SPEC-player-bass 6.1): the mix-add form adds the
 * value the 16-bit form saturates, the PCM form is the accumulator at full
 * scale, wrapping. */
static void convert(struct bass_player *bp, void *out, size_t at, int n, int format)
{
	const int32_t *acc = bp->acc;
	/* past the frames something was mixed into, every value is 0 */
	const int ch = bp->chans, all = ch * n, vals = ch * MIN(n, bp->acc_used);
	int k;

	if (format == TABBY_PLAYER_S32_ADD) {
		int32_t *o = (int32_t *)out + at * ch;
		const int sh = 16 - bp->shift;
		for (k = 0; k < vals; k++) {
			const int32_t v = (sh >= 0) ? (acc[k] >> sh) : (int32_t)((uint32_t)acc[k] << -sh);
			o[k] = (int32_t)((uint32_t)o[k] + (uint32_t)v);
		}
	} else if (format == TABBY_PLAYER_S32) {
		int32_t *o = (int32_t *)out + at * ch;
		for (k = 0; k < vals; k++)
			o[k] = (bp->shift >= 0) ? (int32_t)((uint32_t)acc[k] << bp->shift) : (acc[k] >> -bp->shift);
		memset(o + vals, 0, (size_t)(all - vals) * sizeof(*o));
	} else if (format == TABBY_PLAYER_FLOAT) {
		float *o = (float *)out + at * ch;
		int32_t div = (int32_t)(1u << (31 - bp->shift));
		float scale, zero;
		if (bp->shift == 0 && !(bp->b & BASS_B_FLOAT_SIGN))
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
		const int sh = 16 - bp->shift;
		for (k = 0; k < vals; k++) {
			const int32_t v = (sh >= 0) ? (acc[k] >> sh) : (int32_t)((uint32_t)acc[k] << -sh);
			o[k] = (int16_t)clamp16(v);
		}
		memset(o + vals, 0, (size_t)(all - vals) * sizeof(*o));
	}
	acc_shift(bp, n);
}

int bass_player_set_rate(struct bass_player *bp, unsigned rate)
{
	if (rate == bp->acc_rate)
		return 0;
	if (acc_setup(bp, rate) < 0)
		return -1;
	mixer_reset(bp);
	return 0;
}

/* Mixes n frames of every voice into the accumulator. A muted channel's
 * voices are mixed into the drop buffer, so they move on exactly as if they
 * were heard. */
static void mix_piece(struct bass_player *bp, int n)
{
	int c;

	for (c = 0; c < voice_count(bp); c++) {
		struct bass_chan *ch = voice_at(bp, c);
		if (!ch->v.on)
			continue;
		if (chan_muted(bp, ch)) {
			mix_voice(bp, &ch->v, bp->drop, n);
		} else {
			mix_voice(bp, &ch->v, bp->acc, n);
			bp->acc_used = MAX(bp->acc_used, n);
		}
	}
}

/* Mixes n frames of the current tick (n at most what's left of it) in
 * pieces, into out from frame at, or nowhere when out is NULL. */
static void mix_frames(struct bass_player *bp, void *out, size_t at, int n, int format)
{
	while (n > 0) {
		const int p = MIN(n, bp->piece);
		mix_piece(bp, p);
		if (out)
			convert(bp, out, at, p, format);
		else
			acc_shift(bp, p);
		at += p;
		bp->delivered += p;
		bp->tick_left -= p;
		n -= p;
	}
}

static void voices_off(struct bass_player *bp)
{
	int c;

	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		ch->v.on = 0;
	}
}

/* One tick of the sequencer, with its events posted at frame at of the
 * render call: a wrap or the end, then the row it started. */
static void tick_with_events(struct bass_player *bp, size_t at)
{
	const uint64_t frame = bp->delivered - bp->seek_base;

	bp->row_started = bp->wrapped = 0;
	run_tick(bp);
	if (!bp->events)
		return;
	if (bp->wrapped)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_WRAP, 0, 0, (uint32_t)at, frame);
	if (bp->ended)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_END, 0, 0, (uint32_t)at, frame);
	else if (bp->row_started && bp->row_events)
		tabby_player_post(bp->events, TABBY_EVENT_SONG_ROW, bp->order, bp->row, (uint32_t)at, frame);
}

/* Mono (SPEC-player-bass 6.6). BASS cuts a mono read to whole 4-byte units,
 * so a call of n frames mixes a span of 2 * floor(n / 2) frames, and pieces
 * start again at each span as they do at each call in stereo. A piece the
 * call ends inside is mixed whole; the frames past the call's end stay in
 * the accumulator and go out first in the next call. A span that starts in
 * a call takes its length from that call. */
static size_t render_mono(struct bass_player *bp, void *out, size_t frames, int format)
{
	const int span = frames >= 4 ? (int)MIN(frames, (size_t)0x40000000) & ~1 : 2;
	size_t done = 0;

	while (done < frames) {
		int p, k;
		if (bp->pending) {
			k = (int)MIN((size_t)bp->pending, frames - done);
			convert(bp, out, done, k, format);
			bp->pending -= k;
			bp->delivered += k;
			done += k;
			continue;
		}
		if (bp->tick_left <= 0) {
			tick_with_events(bp, done);
			if (bp->ended) {
				voices_off(bp);
				break;
			}
		}
		if (bp->span_left <= 0)
			bp->span_left = span;
		p = MIN(MIN(bp->tick_left, bp->span_left), bp->piece);
		mix_piece(bp, p);
		bp->tick_left -= p;
		bp->span_left -= p;
		k = (int)MIN((size_t)p, frames - done);
		convert(bp, out, done, k, format);
		bp->delivered += k;
		bp->pending = p - k;
		done += k;
	}
	return done;
}

size_t bass_player_render(struct bass_player *bp, void *out, size_t frames, int format)
{
	size_t done = 0;

	if (!bp || !out || bp->ended)
		return 0;
	/* mute and solo take effect at the start of a call */
	bp->muted = bp->mute_req | (bp->solo_req ? ~bp->solo_req : 0);
	if (bp->chans == 1)
		return render_mono(bp, out, frames, format);

	while (done < frames) {
		int n;
		if (bp->tick_left <= 0) {
			tick_with_events(bp, done);
			if (bp->ended) {
				voices_off(bp);
				break;
			}
		}
		n = (int)MIN((size_t)bp->tick_left, frames - done);
		mix_frames(bp, out, done, n, format);
		done += n;
	}
	return done;
}

/* ------------------------------------------------------------------------ */
/* control */

static void full_reset(struct bass_player *bp)
{
	const struct bass_song *bs = bp->bs;
	int c;

	bp->speed = bs->speed ? bs->speed : 6;
	bp->tempo = bs->tempo ? bs->tempo : 125;
	bp->gvol = bs->global_volume;
	bp->tick = bp->speed;
	bp->rep = bp->reps = bp->extra_ticks = 0;
	bp->ended = 0;
	bp->jump_pending = 0;
	bp->in_pattern = 0;
	bp->break_row = 0;
	bp->end_after_row = 0;
	memset(bp->ch, 0, sizeof(bp->ch));
	memset(bp->bg, 0, sizeof(bp->bg));
	for (c = 0; c < 64; c++) {
		struct bass_chan *ch = &bp->ch[c];
		ch->master = -1;
		ch->chvol = bs->chn_vol[c];
		if (bs->chn_pan[c] == BASS_PAN_SURROUND) {
			ch->pan = 128;
			ch->surround = 1;
		} else {
			ch->pan = bs->chn_pan[c];
		}
		ch->chpan = ch->pan;
		/* BASS's note 0 on a fresh channel: C-0, which for S3M is four
		 * octaves below the C that plays at the C4speed (our note 60) */
		ch->last_note = is_s3m(bp) ? 12 : 0;
		ch->start_note = ch->last_note;
		ch->cutoff = 127;
		ch->e6x_order = -1;
		ch->delay = 0;
		ch->keyoff_tick = -1;
	}
	for (c = 0; c < MAX_BG_VOICES; c++)
		bp->bg[c].master = -1;
}

int bass_player_resolve(const struct bass_player *bp, int *order, int *row)
{
	int f = *order, r = *row;

	if (f < 0 || f >= bp->bs->norders || r < 0)
		return -1;
	if (!order_playable(bp, f)) {
		if (bp->bs->orders[f] == 255)
			return -1;
		f = find_order(bp, f);
		if (f < 0)
			return -1;
		r = 0;
	}
	if (r >= bp->bs->rows[bp->bs->orders[f]])
		return -1;
	*order = f;
	*row = r;
	return 0;
}

int bass_player_play(struct bass_player *bp, int order, int row)
{
	int f = order;

	if (bass_player_resolve(bp, &f, &row) < 0)
		return -1;
	full_reset(bp);
	bp->next_order = f;
	bp->next_row = row;
	bp->jump_pending = 8;
	bp->pattern = -1;
	bp->order = -1;
	bp->delivered = 0;
	bp->seek_base = 0;
	bp->nhist = 0;
	mixer_reset(bp);
	return 0;
}

int bass_player_start(struct bass_player *bp, int order, int row)
{
	const int e = bass_player_play(bp, order, row);

	if (e < 0)
		return e;
	bp->fresh = 1;
	bp->start_order = order;
	bp->start_row = row;
	take_gain(bp);
	return 0;
}

/* BASS_ChannelSetPosition's validation (SPEC-player-bass 6.7): the order
 * must be in the list, name a pattern (not --- or +++), and the row must be
 * in that pattern */
static int position_ok(const struct bass_player *bp, int order, int row)
{
	int pat;

	if (order < 0 || order >= bp->bs->norders || row < 0)
		return 0;
	pat = bp->bs->orders[order];
	return pat < 254 && pat < bp->bs->npatterns && row < bp->bs->rows[pat];
}

/* the reported position is the target from now on */
static void history_at(struct bass_player *bp, int order, int row)
{
	bp->nhist = 1;
	bp->hist[0].frame = bp->delivered;
	bp->hist[0].order = order;
	bp->hist[0].row = row;
}

int bass_player_seek(struct bass_player *bp, int order, int row, int cut)
{
	int c;

	if (!position_ok(bp, order, row))
		return -1;
	/* after the end, and with POSRESET to (0, 0), BASS does a full reset */
	if (bp->ended || (cut && !order && !row))
		return bass_player_start(bp, order, row);
	if (cut) {
		for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
			struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
			ch->v.on = 0;
			ch->stop_next = 0;
		}
	}
	/* the rest of the tick goes, ramps start again from 0, and the row
	 * plays from the next frame. A pattern delay is canceled and the XM
	 * loop break row dropped; every channel keeps its pattern-loop count
	 * and start row (SPEC-player-bass 6.7) */
	mixer_reset(bp);
	bp->next_order = order;
	bp->next_row = row;
	bp->jump_pending = 8;
	bp->break_row = 0;
	bp->end_after_row = 0;
	bp->tick = bp->speed;
	bp->rep = bp->reps = bp->extra_ticks = 0;
	bp->seek_base = bp->delivered;
	/* 2.x reports the target at once; 1.8 the row of the last frame
	 * delivered, until the target's frames come */
	if (bp->ruleset != TABBY_SONG_RULES_BASS18)
		history_at(bp, order, row);
	return 0;
}

void bass_player_step(struct bass_player *bp, struct tabby_seek_step *st)
{
	int c;

	bp->row_started = bp->wrapped = 0;
	run_tick(bp);
	st->ended = bp->ended;
	st->row_started = bp->row_started;
	st->order = bp->order;
	st->row = bp->row;
	st->in_loop = 0;
	for (c = 0; c < 64; c++)
		if (bp->ch[c].loop_count)
			st->in_loop = 1;
	if (bp->ended)
		voices_off(bp);
}

void bass_player_advance(struct bass_player *bp, int *call_left, int call)
{
	while (bp->tick_left > 0) {
		const int n = MIN(bp->tick_left, *call_left);
		mix_frames(bp, NULL, 0, n, TABBY_PLAYER_S16);
		*call_left -= n;
		if (*call_left <= 0)
			*call_left = call;
	}
}

void bass_player_seek_done(struct bass_player *bp)
{
	bp->seek_base = bp->delivered;
	history_at(bp, bp->order, bp->row);
}

int bass_player_loops(const struct bass_player *bp)
{
	return bp->loops;
}

int bass_player_rows(const struct bass_player *bp, int order)
{
	int pat;

	if (order < 0 || order >= bp->bs->norders)
		return 0;
	pat = bp->bs->orders[order];
	return pat < bp->bs->npatterns ? bp->bs->rows[pat] : 0;
}

void bass_player_mute(struct bass_player *bp, uint64_t mute, uint64_t solo)
{
	bp->mute_req = mute;
	bp->solo_req = solo;
}

void bass_player_set_events(struct bass_player *bp, tabby_event_ring *ring, int rows)
{
	bp->events = ring;
	bp->row_events = rows;
}

void bass_player_set_loops(struct bass_player *bp, int count)
{
	bp->loops = count;
}

void bass_player_position(const struct bass_player *bp, int *order, int *row)
{
	int i;
	*order = 0;
	*row = 0;
	for (i = bp->nhist - 1; i >= 0; i--) {
		if (bp->hist[i].frame < bp->delivered || i == 0) {
			*order = bp->hist[i].order;
			*row = bp->hist[i].row;
			return;
		}
	}
}

int bass_player_ended(const struct bass_player *bp)
{
	return bp->ended;
}

uint64_t bass_player_delivered(const struct bass_player *bp)
{
	return bp->delivered - bp->seek_base;
}

const uint8_t *bass_player_orders(const struct bass_player *bp, int *count)
{
	if (count)
		*count = bp ? bp->bs->norders : 0;
	return bp ? bp->bs->orders : NULL;
}

/* what the behaviour flags fix outside the play loop: the pitch tables,
 * the IT tunings with linear slides, the piece size and the gain */
static void apply_flags(struct bass_player *bp)
{
	const int x1 = (bp->b & BASS_B_PITCH_1X) != 0;
	int i;

	bp->lin_table = x1 ? bass_lin_table_1x : bass_lin_table;
	bp->pow_bits = x1 ? bass_pow_bits_1x : bass_pow_bits;
	if (bp->seq->profile.format == TABBY_SONG_FORMAT_IT && (bp->bs->flags & BASS_FMT_LINEAR)) {
		for (i = 1; i <= bp->bs->nsamples && (uint32_t)i <= tabby_song_bank_count(bp->bank); i++) {
			const uint32_t c5s = tabby_song_bank_sample(bp->bank, (uint32_t)i)->c5speed;
			const uint32_t c5 = c5s ? c5s : 8363;
			bp->bs->samples[i].tune = (uint32_t)tabby_bass_it_tune(c5,
				x1 ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20);
		}
	}
	if (bp->acc_rate)
		set_piece(bp);
	compute_gain(bp);
}

void bass_player_set_flags(struct bass_player *bp, uint32_t behavior)
{
	bp->b = behavior;
	apply_flags(bp);
}

void bass_player_set_amplify(struct bass_player *bp, int amp)
{
	bp->amp = CLAMP(amp, 0, 100);
	compute_gain(bp);
}

static int in_block(const void *p, const void *block, size_t bytes)
{
	return p && block && (uintptr_t)p >= (uintptr_t)block && (uintptr_t)p < (uintptr_t)block + bytes;
}

/* Frees the retired records. Voices still reading them stop first, and
 * channels let go of them, so nothing points into freed memory. */
static void free_old_records(struct bass_player *bp)
{
	struct bass_records *r = &bp->rec_old;
	int c;

	if (!r->instruments && !r->samples && !r->smp && !r->bank && !r->ins)
		return;
	for (c = 0; c < 64 + MAX_BG_VOICES; c++) {
		struct bass_chan *ch = (c < 64) ? &bp->ch[c] : &bp->bg[c - 64];
		const int old_ip = in_block(ch->ip, r->instruments, r->instruments_bytes);
		const int old_vip = in_block(ch->voice_ip, r->instruments, r->instruments_bytes);
		const int old_si = in_block(ch->si, r->samples, r->samples_bytes);
		const int old_smp = in_block(ch->v.smp, r->smp, r->smp_bytes);
		if (old_ip)
			ch->ip = NULL;
		if (old_vip)
			ch->voice_ip = NULL;
		if (old_si)
			ch->si = NULL;
		if (old_smp || old_vip || old_si) {
			ch->v.on = 0;
			ch->v.cur[0] = ch->v.cur[1] = 0;
			ch->v.ramp_left = 0;
			ch->v.smp = NULL;
		}
	}
	if (r->instruments)
		tabby_song_mem_free(bp->mem, r->instruments, r->instruments_bytes);
	if (r->samples)
		tabby_song_mem_free(bp->mem, r->samples, r->samples_bytes);
	free_samples(bp, r->smp, r->nsmp, r->smp_bytes);
	tabby_song_bank_release(r->bank);
	tabby_song_instruments_release(r->ins);
	memset(r, 0, sizeof(*r));
}

int bass_player_rebind(struct bass_player *bp, const tabby_song_sequence *q)
{
	tabby_song_bank *bank = tabby_song_sequence_bank(q);
	tabby_song_instruments *ins = tabby_song_sequence_instruments(q);
	struct bass_song t;
	struct bass_records nr;
	struct bass_song *bs = bp->bs;
	int e;

	memset(&nr, 0, sizeof(nr));
	e = bass_song_build(&t, q, bp->ruleset, bp->mem);
	if (e != 0)
		return e == TABBY_SONG_ERR_NOMEM ? TABBY_PLAYER_ERR_NOMEM : TABBY_PLAYER_ERR_CONTENT;
	if (prepare_samples(bp, bank, &nr) < 0) {
		bass_song_release(&t, bp->mem);
		return TABBY_PLAYER_ERR_NOMEM;
	}
	/* The records before the current ones go, then the current ones are
	 * kept for the voices that resolved into them. */
	free_old_records(bp);
	bp->rec_old.bank = bp->rec_bank;
	bp->rec_old.ins = bp->rec_ins;
	bp->rec_old.instruments = bs->instruments;
	bp->rec_old.instruments_bytes = bs->instruments_bytes;
	bp->rec_old.samples = bs->samples;
	bp->rec_old.samples_bytes = bs->samples_bytes;
	bp->rec_old.smp = bp->smp;
	bp->rec_old.nsmp = bp->nsmp;
	bp->rec_old.smp_bytes = bp->smp_bytes;

	bs->instruments = t.instruments;
	bs->instruments_bytes = t.instruments_bytes;
	bs->ninstruments = t.ninstruments;
	bs->samples = t.samples;
	bs->samples_bytes = t.samples_bytes;
	bs->nsamples = t.nsamples;
	t.instruments = NULL;
	t.samples = NULL;
	bass_song_release(&t, bp->mem);
	bp->smp = nr.smp;
	bp->nsmp = nr.nsmp;
	bp->smp_bytes = nr.smp_bytes;

	if (bank)
		tabby_song_bank_retain(bank);
	if (ins)
		tabby_song_instruments_retain(ins);
	bp->rec_bank = bank;
	bp->rec_ins = ins;
	bp->bank = bank;
	bp->gain_nch = bs->nch;
	apply_flags(bp);
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Edits (SPEC-edit 2.3, 2.4, 3.3) */

struct bass_edit {
	struct bass_song_update song;   /* after the commit, what was replaced */
	int orders;                     /* the order list was edited */
	int follow;                     /* the position moves with the music */
	int map[256];                   /* the new number of each old order, or -1 */
};

struct pair {
	const struct bass_song *old;
	const struct bass_song_update *now;
};

/* An XM order naming a pattern the song doesn't have plays the empty pattern
 * past the last one, whose number changes with the pattern count */
static int is_extra(const struct tabby_bass_song *m, int pattern)
{
	return m->source == TABBY_SONG_FORMAT_XM && pattern == (int)m->pattern_count - 1;
}

static int alike(const void *ctx, uint32_t old, uint32_t now)
{
	const struct pair *p = (const struct pair *)ctx;
	const int a = p->old->orders[old], b = p->now->m.orders[now];

	return (a == b || (is_extra(&p->old->model, a) && is_extra(&p->now->m, b)))
		&& (a < 256 ? p->old->rows[a] : 0) == (b < 256 ? p->now->rows[b] : 0);
}

/* The state a player has when it's made on a song with nothing to play */
static void nowhere(struct bass_player *bp)
{
	memset(bp->ch, 0, sizeof(bp->ch));
	memset(bp->bg, 0, sizeof(bp->bg));
	bp->order = bp->row = bp->next_order = bp->next_row = 0;
	bp->jump_pending = 0;
	bp->pattern = bp->in_pattern = 0;
	bp->tick = bp->speed = bp->tempo = bp->gvol = 0;
	bp->nhist = 0;
}

int bass_player_edit_prepare(struct bass_player *bp, const struct tabby_song_change *change)
{
	struct bass_edit *ed = tabby_song_mem_zalloc(bp->mem, sizeof(*ed));
	struct pair pair;

	if (!ed)
		return TABBY_SONG_ERR_NOMEM;
	if (bass_song_update_build(&ed->song, bp->bs, change->now, bp->ruleset, change->changed, bp->mem) != 0) {
		tabby_song_mem_free(bp->mem, ed, sizeof(*ed));
		return TABBY_SONG_ERR_NOMEM;
	}
	ed->orders = change->orders;
	ed->follow = change->orders && change->position == TABBY_FOLLOW_MUSIC;
	pair.old = bp->bs;
	pair.now = &ed->song;
	tabby_match_orders((uint32_t)bp->bs->norders, (uint32_t)ed->song.m.order_count, alike, &pair, ed->map);
	bp->edit = ed;
	return TABBY_SONG_OK;
}

int bass_player_edit_orders(const struct bass_player *bp)
{
	return bp->edit->song.m.order_count;
}

int bass_player_edit_rows(const struct bass_player *bp, int order)
{
	const struct bass_song_update *u = &bp->edit->song;
	const int pat = u->m.orders[order];

	return u->rows[pat];
}

static int moved(const struct bass_player *bp, int order)
{
	return order >= 0 && order < bp->bs->norders && bp->edit->map[order] >= 0 ? bp->edit->map[order] : order;
}

/* Every order number playback holds, for the orders as they were */
static void follow_music(struct bass_player *bp)
{
	const int from = bp->order;
	int i;

	bp->order = moved(bp, from);
	if (bp->jump_pending & (1 | 8))
		bp->next_order = moved(bp, bp->next_order);
	else if (bp->jump_pending)
		bp->next_order += bp->order - from;     /* a break or a pattern loop counts from the order */
	bp->start_order = moved(bp, bp->start_order);
	for (i = 0; i < 64; i++)
		bp->ch[i].e6x_order = moved(bp, bp->ch[i].e6x_order);
	for (i = 0; i < bp->nhist; i++)
		bp->hist[i].order = moved(bp, bp->hist[i].order);
}

void bass_player_edit_commit(struct bass_player *bp)
{
	struct bass_edit *ed = bp->edit;
	const int extra = is_extra(&bp->bs->model, bp->pattern);

	if (!ed)
		return;
	if (ed->follow)
		follow_music(bp);
	bass_song_update_swap(&ed->song, bp->bs);
	bp->last_row.valid = 0;
	/* the pattern the song didn't have may be there now */
	if (extra)
		bp->pattern = ed->orders ? bp->bs->npatterns - 1 : bp->bs->orders[bp->order];
	/* a player that hasn't played anything yet starts on the new song */
	if (bp->fresh) {
		if (bass_player_play(bp, bp->start_order, bp->start_row) < 0)
			nowhere(bp);
		take_gain(bp);
	}
}

void bass_player_edit_finish(struct bass_player *bp)
{
	if (!bp->edit)
		return;
	bass_song_update_free(&bp->edit->song, bp->mem);
	tabby_song_mem_free(bp->mem, bp->edit, sizeof(*bp->edit));
	bp->edit = NULL;
}

struct bass_player *bass_player_create(const tabby_song_sequence *q, int ruleset, uint32_t behavior,
	unsigned rate, struct tabby_song_mem *mem, int *err)
{
	struct bass_player *bp;
	struct bass_records r;
	int e;

	*err = 0;
	bp = tabby_song_mem_zalloc(mem, sizeof(*bp));
	if (!bp) {
		*err = TABBY_SONG_ERR_NOMEM;
		return NULL;
	}
	bp->mem = mem;
	bp->seq = q;
	bp->bank = tabby_song_sequence_bank(q);
	bp->b = behavior;
	bp->ruleset = ruleset;
	bp->amp = 50;
	bp->chans = 2;
	bp->rng = 1;
	bp->loops = 0;
	e = bass_song_build(&bp->song, q, ruleset, mem);
	if (e != 0) {
		tabby_song_mem_free(mem, bp, sizeof(*bp));
		*err = e == TABBY_SONG_ERR_NOMEM ? e : TABBY_PLAYER_ERR_CONTENT;
		return NULL;
	}
	bp->bs = &bp->song;
	build_pantab(bp, 50);
	memset(&r, 0, sizeof(r));
	if (prepare_samples(bp, bp->bank, &r) < 0 || acc_setup(bp, rate) < 0) {
		bp->smp = r.smp;
		bp->nsmp = r.nsmp;
		bp->smp_bytes = r.smp_bytes;
		bass_player_destroy(bp);
		*err = TABBY_SONG_ERR_NOMEM;
		return NULL;
	}
	bp->smp = r.smp;
	bp->nsmp = r.nsmp;
	bp->smp_bytes = r.smp_bytes;
	bp->rec_bank = tabby_song_sequence_bank(q);
	bp->rec_ins = tabby_song_sequence_instruments(q);
	if (bp->rec_bank)
		tabby_song_bank_retain(bp->rec_bank);
	if (bp->rec_ins)
		tabby_song_instruments_retain(bp->rec_ins);
	bp->gain_nch = bp->bs->nch;
	apply_flags(bp);
	bass_player_start(bp, 0, 0);
	bp->fresh = 1;
	return bp;
}

void bass_player_set_channels(struct bass_player *bp, int channels)
{
	bp->chans = channels == 1 ? 1 : 2;
	bp->acc_frames = bp->acc_values / bp->chans;
	set_piece(bp);
	mixer_reset(bp);
}

void bass_player_set_seed(struct bass_player *bp, uint32_t seed)
{
	bp->rng = seed;
}

void bass_player_destroy(struct bass_player *bp)
{
	struct tabby_song_mem *mem;

	if (!bp)
		return;
	mem = bp->mem;
	bass_player_edit_finish(bp);
	free_old_records(bp);
	free_samples(bp, bp->smp, bp->nsmp, bp->smp_bytes);
	bass_song_release(&bp->song, mem);
	if (bp->acc) {
		tabby_song_mem_free(mem, bp->acc, (size_t)bp->acc_values * sizeof(int32_t));
		tabby_song_mem_free(mem, bp->drop, (size_t)bp->acc_values * sizeof(int32_t));
	}
	tabby_song_bank_release(bp->rec_bank);
	tabby_song_instruments_release(bp->rec_ins);
	tabby_song_mem_free(mem, bp, sizeof(*bp));
}
