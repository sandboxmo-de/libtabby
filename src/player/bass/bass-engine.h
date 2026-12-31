/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The BASS player's engine: what makes a note sound, from the row's cell to
 * the mix. It works on channels and background voices it's given, on the song
 * values below and on records the notes resolve into. A player has one and
 * gives it the song's channels and its own sequencer. bass-voice.c has the notes,
 * effects and per-tick updates, bass-mix.c the mixer. */

#ifndef TABBY_PLAYER_BASS_ENGINE_H_
#define TABBY_PLAYER_BASS_ENGINE_H_

#include "bass.h"

#define RAMP_FRAMES(rate) ((rate) / 200)

struct bass_smp {
	/* the bank's points, interleaved when stereo. NULL with a length: the host has let go
	 * of them, and a voice that comes to mix them stops. */
	const void *data;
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
	/* A loop that isn't 0 has its end after its start (bass_smp_setup), and a voice only
	 * takes the three together, so the mixer can divide by a loop's length. */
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
	int sus_off;            /* a key off has let the sample's sustain loop go */
	int32_t cur[2], inc[2]; /* side volumes, 2^15 times what the mixer multiplies by */
	int ramp_left;
	int surround;
	int filter;
	int highpass;
	float fa0, fb1, fb2;
	int unstable;           /* these make the filter grow without end */
	uint32_t fkey, frate;   /* what the coefficients were worked out for; fkey 0 for nothing */
	float fy1[2], fy2[2];
	int fy_nan;             /* fy can be infinite or NaN: the filter was unstable at some point */
};

enum { XM_ENV_NEVER = 25 };            /* past any envelope's last node, and in x[] still */
#define XM_ENV_HOLDS (-0x40000000)     /* further below 0 than any song has ticks */

struct env_state {
	int pos;                /* where it is, as the nodes' places count. XM: -1 before the first tick, and from
	                         * XM_ENV_HOLDS up while it waits at its sustain point */
	int node;               /* the last it came to. XM: one more once it's past the last one of all */
	int next;               /* XM: the node ahead, or the one it waits at, or the last one once it's past
	                         * that. XM_ENV_NEVER before the envelope's first start: its value is 0, and a
	                         * key off doesn't start it. */
	int32_t value;          /* 16.16 */
	int32_t slope;
	int ended;
	/* IT */
	int on;                 /* whether the instrument it last started with has it on */
	int loop, sus;          /* whether these are in use, which the envelope looks up at its points */
	int filter;             /* and whether it works on the filter, not the pitch */
	int loop_end, sus_end;  /* where they end, in the instrument it started with */
};

/* An IT's envelope that S77, S79 or S7B has stopped keeps its value, but one stopped in
 * the cell that starts the note isn't applied at all */
enum { ENV_STOPPED = 1, ENV_NEVER_RAN };

/* An XM's tremor: the volume is on, or it's silent. An instrument number resets it: it
 * isn't silent yet, and the next switch opens it. */
enum { TREMOR_RESET, TREMOR_OPEN, TREMOR_CLOSED };

/* A pattern loop */
struct bass_loop {
	int row, count;         /* where it starts, and the passes to go */
};

struct bass_chan {
	struct bass_voice v;
	int num;                /* the channel's number */
	int master;             /* background voices: the channel they came from, else -1 */
	int front;              /* where all voices share one array: it plays for channel num */
	uint32_t id;            /* the note call that started it, 0 for the song's notes */

	/* channel settings */
	int chvol;
	int chpan;              /* the channel's pan, 0..255, as pan effects leave it */
	int surround;

	/* the note */
	int ins;                /* instrument (sample in sample mode) number */
	int smpnum;
	int ip_was;             /* ip's number in the song's cells, while its record is from before a rebind */
	const struct bass_instrument *ip;
	const struct bass_instrument *voice_ip; /* the instrument the sounding note started with */
	int voice_ins;          /* its number, which a rebind leaves the same */
	int voice_was;          /* voice_ip's, as ip_was */
	const struct bass_sample_info *si;
	int note;               /* the note as played, after the note map */
	int last_note;          /* the note in the pattern */
	int start_note;         /* the pattern note of the last note start; Gxx notes leave it */
	int vol;                /* 0..64 */
	int pan;                /* 0..255 */
	int final_pan;          /* 0..255, as the last tick mixed it */
	int period;
	int target;             /* tone portamento */
	int keyon;
	int fading;
	int32_t fade;
	int sgv;                /* sample global volume with instrument and random variation */
	int sgv_smp;            /* and its sample, which after a Gxx needn't be the one that plays */
	struct env_state env[3];
	int env_off[3];         /* S77/S79/S7B: ENV_STOPPED or ENV_NEVER_RAN, 0 for one that runs */
	int env_starts[3];      /* IT: it starts in this cell */
	int vib_ofs, arp_ofs, trem_ofs, panbr_ofs;
	int vib_store;          /* the offset of the last vibrato tick that computed one, but not in a 2.x IT */
	int vc_vib;             /* XM: the offset of a volume column's Bx is there, until something ends it */
	int vc_ofs;             /* and what it is, on a row that plays without it too */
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
	int ppan;               /* pitch-pan offset, worked out by the note-start passes that set the pan, */
	int ppan_note;          /* and the note it's from */
	int mem_d, mem_ef, mem_g, mem_o, mem_ohigh, mem_q, mem_s, mem_j, mem_vc, mem_n, mem_t, mem_p,
		mem_i, mem_a, mem_1, mem_2, mem_e1, mem_e2, mem_ea, mem_eb, mem_x1, mem_x2, mem_r,
		mem_xp, mem_y;
	int no_note;            /* a note cut or off since the last note. In an XM a key off, or a note past the top */
	/* IT: */
	int off_smp;            /* 1.x, IT instrument mode: the sample that counts as the playing one after
	                         * that, 0 for none */
	int off_plain;          /* the last key off had no number, or a Qxy took the place of a note cut:
	                         * 1.x starts the sample of a Gxx's note again */
	int slid_smp;           /* the sample that 1.x compares the sample of a Gxx's note with: the one
	                         * that plays, or with old effects that of a key off's number. In a MOD
	                         * the one a 3xx or 5xx compares with, which an E9x changes. */
	int ignored;            /* a number that a key off or note cut kept from
	                         * doing anything. The next note without one takes it. */
	int no_sample;          /* IT: the row's cell had an instrument without a sample for its note */
	int no_dup;             /* IT: a key off without a number: the note is no duplicate of others */
	/* the formats but IT; has_sample is for XM, MOD and MTM: */
	int has_sample;         /* a note start has given it one, still sounding or not; in a MOD or MTM
	                         * also one that's empty or that a 9xx was past the end of */
	int failed;             /* the last note start found nothing to play */
	int trem_set;           /* a tremolo's volume holds until something sets the volume; in an S3M too */
	int trem_here, trem_before;     /* S3M, IT: this row and the one before have a tremolo or tremor */
	int gxx_waits;          /* S3M and IT: tick 0 of a repeat, with the cell held back by an SDx */
	unsigned wait_tick;     /* the tick that an SDx last held the cell back on, as bass_engine counts them */
	int past_top;           /* IT: the voice started with the pitch past the top */
	unsigned trem_tick;     /* the tick that a tremolo or tremor last acted on */
	int e5_on;              /* an E5x tuned the note */
	uint32_t e5_tune;       /* and its tune word */
	int slide_dir;          /* where the period of the last target set was: 1 above the channel's, -1
	                         * below, 0 at it or no target. 1 once a slide down has arrived. */
	int gliss_pos;          /* where slides with glissando have come to since the note started,
	                         * before rounding. A plain slide sets it when it arrives. */
	/* XM: */
	const struct bass_instrument *av_ip;    /* the instrument whose autovibrato runs */
	const struct bass_instrument *fade_ip;  /* The one whose fadeout runs. In an IT only when it isn't
	                         * voice_ip's, and else NULL. */
	int restart_late;       /* an E9x restarts it, and the fade level, after this tick */
	/* XM: what the channel's level was last worked out with (hear_level): the global volume,
	 * the fade, and the volume envelope's last value, 64 for none */
	int gvol;
	int32_t heard_fade;
	int env_level;
	int ins_started;        /* a number, an E9x or an EDx has started an instrument here. Until then
	                         * one that a number alone named has envelopes that give 0, and nothing
	                         * of it runs. */
	int vol_env_started;    /* the same for just the volume envelope, which an Lxx starts too */
	int vol_set;            /* something set the volume on this tick */
	int row_vol, row_pan;   /* volume and pan before this row's instrument number */
	int row_trem;           /* and what the last tick's tremolo or tremor added to the volume */
	int row_panbr;          /* IT: whether the held panbrello offset applied then */
	int retrig;
	int tremor;
	int tremor_state;       /* XM and S3M: TREMOR_*. tremor counts down to the next switch. */
	int glissando;
	int nna;                /* the sounding note's NNA: its instrument's, or S73..S76's */
	struct bass_loop loop;
	int e6x_order, e6x_row; /* MOD/XM: the last E6x that started a count */
	int sfx;                /* SFx macro */

	/* this row */
	struct bass_cell cell;
	int delay;              /* the tick a delayed cell acts on */
	int delayed;            /* the cell has a note delay (SD0 and ED0 count) */
	int again;              /* this isn't the row's first play */
	int cut_tick;           /* -1 none */
	int keyoff_tick;        /* XM Kxx, -1 none */
	int new_note;           /* the voice started this tick */
	int from_zero;          /* MOD: a slide started the voice while the channel had no period. It
	                         * sounds for a tick as if from 1, and fades out unless it has slid on. */
	int short_ramp;         /* a 220-frame ramp event this tick */
	int vv;                 /* voice volume this tick */
	int vv_zero;            /* voice volume was 0 last tick */
	int stop_next;          /* IT fade reached 0: the voice stops on the next tick, a channel's
	                         * once the row's cell has been read */
	int freq;
};

/* A cell played from outside the song (SPEC-edit 6): it runs on a channel in
 * place of the row's cell, for a row of its own */
enum { BASS_LIVE_NONE = 0, BASS_LIVE_WAITING, BASS_LIVE_RUNNING };
struct bass_live {
	int state;              /* BASS_LIVE_* */
	struct bass_cell cell;
	int tick;
	uint32_t id;
	int sample;             /* the sample it plays whatever the cell says, or 0 */
	int direct;             /* the cell's instrument is a sample number, whatever the mode */
	int sounded;            /* the note has started */
	int end;                /* 1 + TABBY_NOTE_* when it was ended before it started, or 0 */
};

/* Where a pool's record came from */
struct bass_source {
	const void *set, *bank;
	int ins, smp;
};

struct bass_engine {
	uint32_t b;             /* BASS_B_* */
	unsigned rate;

	/* what notes resolve into; all 1-based */
	const struct bass_instrument *instruments;
	const struct bass_sample_info *samples;
	const struct bass_smp *smp;
	int ninstruments, nsamples, nsmp;

	/* the song's values */
	uint32_t flags;         /* BASS_FMT_* */
	int separation;
	const uint8_t *sfx_macro;       /* 16 */
	const uint8_t (*zxx_macro)[2];  /* 128 */
	int speed, tempo, gvol;
	uint64_t gvol_acts;     /* XM: the channels whose Gxx or Hxy acts on this tick */
	int mem_w;              /* the last Wxy's parameter, or Hxy's in an XM */
	unsigned ticks;         /* counts the ticks played */
	int volumes_until;      /* IT, S3M: the last channel whose Vxx or Wxy had the volumes worked out on
	                         * this tick, -1 for none */
	int reps;               /* repetitions of the row (SEx) */
	int shift, multiplier;  /* the gain */
	uint8_t pantab[256];
	const uint32_t *lin_table, *pow_bits;   /* the pitch tables of this generation */
	double arp[16];         /* arpeggio factors, 0 until one is used */

	struct bass_chan *bg;   /* the background voices */
	int nbg;
	int bg_top;             /* one more than the last one in use */
	int sounding;           /* the voices that sound in this tick */
	struct tabby_played *played;    /* where notes are recorded as they start, or NULL */
	const struct bass_live *live;   /* the note from outside whose cell runs, or NULL */
	/* A pool of voices on several songs' samples (bass-preview.c). Every note
	 * has a voice of its own, so an old note becomes a background voice where it
	 * is. src has the source of each record, NULL for a player. */
	const struct bass_source *src;
	uint32_t rng;

	/* mixer */
	int32_t *acc;           /* (rate >> 6) * 4 + 4 values */
	int32_t *drop;          /* the same size: muted voices mix here and it's never read */
	int acc_values;         /* what the rate uses of them */
	int acc_room;           /* what they have */
	int acc_frames;         /* acc_values / chans */
	int acc_used;           /* frames of acc that may not be 0 */
	int chans;              /* 2, or 1 for BASS's mono mix (SPEC-player-bass 6.6) */
	int piece;
	/* mono: frames mixed into the accumulator and not delivered yet (see
	 * render_mono in bass.c) */
	int pending;
	int rebound;            /* channels can have an instrument from before a rebind */
	uint64_t muted;         /* channels left out of the output */
	/* 1.8's low-pass filter on the sum of the voices, which a MOD's E0x switches */
	int lowpass;
	double lowpass_y[2];    /* its last output for each side, before rounding */
};

/* BASS's 32-bit sum and difference, for what can go past the range: a damaged file's node values,
 * and the side volumes of a note louder than full */
static inline int32_t wrap_add(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a + (uint32_t)b);
}

static inline int32_t wrap_sub(int32_t a, int32_t b)
{
	return (int32_t)((uint32_t)a - (uint32_t)b);
}

/* A double that isn't NaN to int32_t, truncated, with values outside the range
 * going to the nearest end. The filter does this for every frame, where branches
 * would cost a lot. */
static inline int32_t clamp_i32(double x)
{
	x = x < 2147483647.0 ? x : 2147483647.0;
	x = x > -2147483648.0 ? x : -2147483648.0;
	return (int32_t)x;
}

/* The same for any double. NaN gives 0, as in the reference build's arm64
 * conversion. */
static inline int32_t to_i32(double x)
{
	return clamp_i32(x == x ? x : 0);
}

static inline int is_xm(const struct bass_engine *en) { return !(en->flags & BASS_FMT_NOTXM); }
static inline int is_it(const struct bass_engine *en) { return (en->flags & BASS_FMT_IT) != 0; }
static inline int is_s3m(const struct bass_engine *en) { return (en->flags & BASS_FMT_S3M) != 0; }
static inline int is_mod(const struct bass_engine *en) { return (en->flags & BASS_FMT_MOD) != 0; }
/* An MTM, or an MO3 made from one: the format word has not-XM and names no other
 * format */
static inline int is_mtm(const struct bass_engine *en)
{
	return (en->flags & (BASS_FMT_NOTXM | BASS_FMT_IT | BASS_FMT_S3M | BASS_FMT_MOD)) == BASS_FMT_NOTXM;
}
/* The formats that share FastTracker's and ProTracker's commands: XM, MOD and MTM */
static inline int is_ft(const struct bass_engine *en) { return !is_it(en) && !is_s3m(en); }
static inline int ins_mode(const struct bass_engine *en)
{
	return is_xm(en) || (en->flags & BASS_FMT_INSTRUMENTS);
}

/* point i of channel c of the data as imported, as a 16-bit value */
static inline int32_t bass_smp_raw(const struct bass_smp *s, int c, uint32_t i)
{
	const size_t at = (size_t)i * (s->stereo + 1) + c;
	return s->bits8 ? (int32_t)((const int8_t *)s->data)[at] * 256 : ((const int16_t *)s->data)[at];
}

/* bass-voice.c */

/* The gain law: x, and the shift and multiplier the mix uses */
void bass_gain_law(uint32_t b, uint32_t flags, int amp, int level, int nch, int *x, int *shift, int *multiplier);
void bass_build_pantab(uint8_t pantab[256], int sep);
/* Sets the channel's own pan, which can be BASS_PAN_SURROUND. An IT keeps that one as
 * -1: a note with a pan of its own covers it, and a later one without has it again. */
void bass_chan_pan(const struct bass_engine *en, struct bass_chan *ch, int pan);
/* A channel as it is at the start; pan as for bass_chan_pan() */
void bass_chan_init(const struct bass_engine *en, struct bass_chan *ch, int num, int vol, int pan);
/* Gives a channel a row's cell, with its note delay worked out */
void bass_set_cell(struct bass_chan *ch, const struct bass_cell *cell);
void bass_voice_stop(struct bass_engine *en, struct bass_chan *ch, int fade);
/* The per-tick volume, pan and pitch of a voice that's on */
void bass_voice_update(struct bass_engine *en, struct bass_chan *ch);
/* The same for an XM channel that's silent */
void bass_voice_silent(struct bass_engine *en, struct bass_chan *ch);

/* One tick of a channel or a background voice, in the order they come:
 * the start of the tick, the cell (channels), the pitch limits (channels) and
 * the voice. bass_channel_tick() takes the tick within the row, which an S6x
 * can have below 0, and whether it's the row's first play. */
static inline void bass_tick_begin(struct bass_chan *ch)
{
	/* ramps stop where they are; voices that were silent start from 0 */
	ch->v.ramp_left = 0;
	ch->v.inc[0] = ch->v.inc[1] = 0;
	if (ch->vv_zero) {
		ch->v.cur[0] = ch->v.cur[1] = 0;
	}
	if (ch->stop_next) {
		ch->v.cur[0] = ch->v.cur[1] = 0;
		if (ch->master >= 0)
			ch->stop_next = ch->v.on = 0;
	}
	ch->new_note = 0;
	ch->short_ramp = 0;
}

void bass_channel_tick(struct bass_engine *en, struct bass_chan *ch, int tick, int first);

static inline void bass_period_limits(struct bass_engine *en, struct bass_chan *ch)
{
	const uint32_t fl = en->flags;

	if (!ch->v.on || ch->new_note || (fl & BASS_FMT_MODPLUG))
		return;
	if (!(fl & BASS_FMT_NOTXM)) {
		ch->period = CLAMP(ch->period, (fl & BASS_FMT_LINEAR) ? 1537 : 1, 32767);
	} else if (fl & BASS_FMT_LINEAR) {
		if (fl & BASS_FMT_IT) {
			if (ch->period > 15359)
				bass_voice_stop(en, ch, 1);
		} else {
			if (ch->period < 1)
				ch->period = 1;
			if (ch->period > 9216)
				bass_voice_stop(en, ch, 1);
		}
	}
}

static inline void bass_voice_tick(struct bass_engine *en, struct bass_chan *ch)
{
	if (!ch->v.on) {
		ch->vv_zero = 0;
		if (is_xm(en))
			bass_voice_silent(en, ch);
		return;
	}
	bass_voice_update(en, ch);
	ch->vv_zero = ch->v.on && ch->vv == 0;
	en->sounding += ch->v.on;
}

/* A note from outside (SPEC-edit 6), for its channel's voice. sample says
 * whether a cell has something to play. begin gives the channel the cell, with its row starting
 * now; run runs the cell for a tick; step moves its row on a tick, and at the
 * end stops it, which leaves the channel an empty cell. */
int bass_live_sample(const struct bass_engine *en, const struct bass_live *lv);
/* The new note action of ch, when its channel's next note has a voice of its
 * own. A note that goes on is a background voice then; one that doesn't is off. */
void bass_live_replace(struct bass_engine *en, struct bass_chan *ch);
void bass_live_begin(struct bass_chan *ch, struct bass_live *lv);
void bass_live_run(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv);
void bass_live_step(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv);
void bass_live_stop(struct bass_chan *ch, struct bass_live *lv);
/* Ends a note that was let go before it started, a tick after the start so it's
 * heard at all. step does this; a channel that loses the cell needs it too. */
void bass_live_let_go(struct bass_engine *en, struct bass_chan *ch, struct bass_live *lv);
/* Whether an XM envelope waits at its sustain point */
static inline int bass_xm_env_waits(const struct env_state *e)
{
	return e->pos < -1;
}

/* Whether envelope k of a channel's instrument is on. In an IT that's as it was in the
 * instrument the envelope last started with. */
static inline int bass_env_on(const struct bass_engine *en, const struct bass_chan *ch, int k)
{
	return is_it(en) ? ch->env[k].on : (ch->ip->env[k].flags & BASS_ENV_ON) != 0;
}

/* The fade a note starts with */
static inline int bass_full_fade(const struct bass_engine *en)
{
	return is_it(en) || is_s3m(en) ? 32767 : 32500;
}

/* An edit of samples (SPEC-edit 7.2), for a sounding voice: what TABBY_EDIT_* says has
 * changed in the sample it's on, once v.smp and si have the new records. was and now are
 * the global volumes of the sample the voice has its own from, and stereo says whether its data was. */
void bass_voice_follow(struct bass_engine *en, struct bass_chan *ch, int what, int was, int now, int stereo);
/* An edit of instruments (SPEC-edit 8.1), for a voice on one whose record was was and is
 * now ch->ip */
void bass_voice_follow_instrument(struct bass_engine *en, struct bass_chan *ch, const struct bass_instrument *was);
/* The same for the instrument whose autovibrato runs, once av_ip has the new record */
void bass_voice_follow_autovibrato(struct bass_chan *ch, const struct bass_instrument *was);
/* The song has the other kind of slides now. An XM, MOD or MTM channel's pitch becomes that
 * of its last note in the new units, and it has no slide target. */
void bass_voice_new_slides(const struct bass_engine *en, struct bass_chan *ch);
/* Ends a voice's note as TABBY_NOTE_* says */
void bass_end_note(struct bass_engine *en, struct bass_chan *ch, int how);

/* bass-snapshot.c: a voice's live state (SPEC-edit 9), apart from what its records
 * are numbered from: the sample, instrument, bank, set and level */
void bass_voice_snapshot(const struct bass_engine *en, const struct bass_chan *ch, struct tabby_player_voice *out);
/* The level, once sample and the step are there */
void bass_voice_level(const struct bass_chan *ch, const struct tabby_song_sample *s, struct tabby_player_voice *out);

/* bass-mix.c */

/* Runs the next n frames of the accumulator through the low-pass filter, once every voice
 * is in them */
void bass_lowpass(struct bass_engine *en, int n);

/* A sample as the mixer reads it. setup fills everything but the window from
 * the sample, the flags and the sample's edge values, and returns 0 for one
 * that doesn't play. The caller then points win at win_bytes of memory, at most
 * BASS_WINDOW_BYTES, and has the window filled: from the first edge value in
 * the last 64 frames to the frame after the end. The one loop-end frame that can
 * lie below it is in lp_frame. An 8-bit sample is still read as 8 bits: only the
 * point read depends on the width, so the 8-bit kernel on the widened edge
 * values sums what the 16-bit kernel did on the fork's widened copy. */
#define BASS_WINDOW_BYTES (66 * 2 * 2)
int bass_smp_setup(struct bass_smp *s, const struct tabby_song_sample *ss, uint32_t b, uint32_t flags,
	const struct tabby_edge_override *ov, uint32_t count);
void bass_smp_window(struct bass_smp *s, uint32_t b, const struct tabby_edge_override *ov, uint32_t count);
/* point i of channel c as the mixer plays it, with the edge record */
int32_t bass_smp_get(const struct bass_smp *s, int c, uint32_t i);
void bass_mix_voice(struct bass_engine *en, struct bass_voice *v, int32_t *acc, int n);
/* Brings a voice that has run past an end back into its loop, as the mixer does
 * before it reads; 0 when the voice ends there instead */
int bass_voice_bound(const struct bass_engine *en, struct bass_voice *v);
/* Carries a voice over to the engine's rate from another: the pitch, what's left of a
 * volume ramp and the filter. The next tick works them out from the note again. */
void bass_voice_new_rate(const struct bass_engine *en, struct bass_voice *v, unsigned was);

/* Whether a voice is left out of the output: a channel's own voice, or a
 * background voice of a muted channel (SPEC-player 7.2) */
static inline int bass_chan_muted(const struct bass_engine *en, const struct bass_chan *ch)
{
	const int c = ch->master >= 0 ? ch->master : ch->num;
	return c >= 0 && c < 64 && ((en->muted >> c) & 1);
}

/* A voice's next n frames into the accumulator. A muted channel's voices are
 * mixed into the drop buffer, so they move on exactly as if they were heard. */
static inline void bass_mix_chan(struct bass_engine *en, struct bass_chan *ch, int n)
{
	if (!ch->v.on)
		return;
	if (bass_chan_muted(en, ch)) {
		bass_mix_voice(en, &ch->v, en->drop, n);
	} else {
		bass_mix_voice(en, &ch->v, en->acc, n);
		en->acc_used = MAX(en->acc_used, n);
	}
}

void bass_set_piece(struct bass_engine *en);
void bass_acc_shift(struct bass_engine *en, int n);
void bass_convert(struct bass_engine *en, void *out, size_t at, int n, int format);

#endif
