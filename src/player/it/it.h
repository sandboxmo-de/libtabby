/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player: Schism Tracker's playback as the module API drives
 * it. The sequencer (rows, ticks, effects, notes, NNA, macros) is in
 * it-control.c, the per-tick voice update in it-voice.c, the mixer in
 * it-mix.c, position, seeking and the row-visit record in it-player.c, and
 * saved states in it-state.c, and edits in it-edit.c. Section numbers in comments are the specs':
 * SPEC-player-it-control (control), -voice, -mixer and -seek. */

#ifndef TABBY_PLAYER_IT_H_
#define TABBY_PLAYER_IT_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby/asset.h"
#include "tabby/player.h"
#include "song/song-internal.h"
#include "player/player-internal.h"

#define IT_VOICES 256
#define IT_CHANNELS 64

/* Voice flags, in the tick dump's letter order (TESTPLAN-players 8.2) */
enum {
	IT_F_16BIT = 1u << 0,      /* w */
	IT_F_STEREO = 1u << 1,     /* s */
	IT_F_LOOP = 1u << 2,       /* l */
	IT_F_PINGPONG = 1u << 3,   /* p */
	IT_F_SUSTAIN = 1u << 4,    /* u */
	IT_F_SUS_PINGPONG = 1u << 5, /* q */
	IT_F_PAN = 1u << 6,        /* a: sample pan */
	IT_F_BACKWARDS = 1u << 7,  /* b */
	IT_F_MUTED = 1u << 8,      /* m */
	IT_F_KEYOFF = 1u << 9,     /* k */
	IT_F_NOTEFADE = 1u << 10,  /* f */
	IT_F_SURROUND = 1u << 11,  /* r */
	IT_F_FILTER = 1u << 12,    /* F */
	IT_F_FASTRAMP = 1u << 13,  /* R */
	IT_F_VIBRATO = 1u << 14,   /* V */
	IT_F_TREMOLO = 1u << 15,   /* T */
	IT_F_PORTA = 1u << 16,     /* P */
	IT_F_GLISSANDO = 1u << 17, /* g */
	IT_F_VOLENV = 1u << 18,    /* E */
	IT_F_PANENV = 1u << 19,    /* N */
	IT_F_PITCHENV = 1u << 20,  /* H */
	IT_F_NEWNOTE = 1u << 21,   /* n */
	IT_F_ADLIB = 1u << 22,     /* A */
	IT_F_RAMP = 1u << 23,      /* Z */
	IT_F_NOINTERP = 1u << 24,  /* I */
};
#define IT_FLAG_LETTERS "wslpuqabmkfrFRVTPgENHnAZI"
#define IT_SAMPLE_FLAGS (IT_F_16BIT | IT_F_STEREO | IT_F_LOOP | IT_F_PINGPONG | IT_F_SUSTAIN \
	| IT_F_SUS_PINGPONG | IT_F_PAN | IT_F_BACKWARDS | IT_F_ADLIB)

/* Notes as the fork holds them: 1..120 real notes, the control notes above */
#define IT_NOTE_FADE 253
#define IT_NOTE_CUT 254
#define IT_NOTE_OFF 255

/* Row commands */
enum { IT_CMD_NONE = 0, IT_CMD_ARPEGGIO, IT_CMD_TREMOR };

/* MIDI macro slots (SPEC-song 11) */
enum {
	IT_MACRO_START = 0, IT_MACRO_STOP, IT_MACRO_TICK, IT_MACRO_NOTE_ON, IT_MACRO_NOTE_OFF,
	IT_MACRO_VOLUME, IT_MACRO_PAN, IT_MACRO_BANK, IT_MACRO_PROGRAM, IT_MACRO_SFX = 9,
	IT_MACRO_ZXX = 25,
};

struct it_voice {
	/* sample */
	int64_t pos, inc;          /* 32.32 */
	uint32_t plen, loop_start, loop_end;
	uint32_t flags, old_flags;
	uint32_t smp;              /* current sample number, 0 none */
	uint32_t ins;              /* current instrument number, 0 none */
	int has_data;              /* the voice has sample data to read */
	/* the numbers above name records from before the last rebind */
	int smp_old, ins_old;
	int wrapped;               /* the mixer's wrapped mark */
	int32_t freq, ptarget;
	uint32_t c5;
	int note, pnote, pins;
	int32_t vol, cvol, ivol, last_ivol, pan, vswing, pswing, fade;
	uint16_t span;             /* saved pan */
	int32_t env[3];
	int32_t fvol, fpan, calc;
	int32_t tgt[2], cur[2], step[2], acc[2];
	int32_t rampn;
	int cutoff, reso;
	int32_t fa, fb, fc;
	int32_t hist[2][2];
	int nna;
	int vib_type, vib_speed, vib_depth, vib_pos;
	int trem_type, trem_speed, trem_depth, trem_pos, trem_delta;
	int pbr_type, pbr_speed, pbr_depth, pbr_pos, pbr_delta, pbr_held;
	int avib_depth, avib_pos;
	/* counters */
	int delay, cut, retrig, tremor, pl_count, pl_row;
	uint32_t ns_count;
	int ns_speed, ns_step;
	/* memories */
	int m_vslide, m_d, m_ef, m_g, m_i, m_j, m_n, m_p, m_q, m_s, m_t, m_w;
	uint32_t m_offset;
	int macro;                 /* active macro, SFx */
	/* row slots */
	int r_note, r_ins, r_vt, r_vp, r_ft, r_fp;
	int lastins;
	int rowcmd;
	int32_t tail[2];
	int owner;                 /* 1..64, 0 none */
};

/* What the module API wraps around the player (SPEC-player-it-seek 2, 3, 4) */
struct it_loop_entry {
	uint16_t order, row;
	uint64_t hash;
};

struct it_record {
	uint8_t *bits;
	uint32_t *row_at;          /* order o's rows start at bit row_at[o]; orders + 1 entries */
	uint32_t orders, total;
	struct it_loop_entry *list;
	uint32_t count, room, phys;
	uint32_t loop_rows;
};

/* What a step of the sequencer did, for the seek and duration drivers */
struct it_step {
	int row_started;
	int order, row;
	uint32_t from;             /* the step-from order, or UINT32_MAX */
	uint64_t hash;
	int stopped;               /* the sequencer stopped (an entry 240..253, or tempo 0) */
	uint32_t length;           /* the tick's length in frames */
};

/* The row-start report's answers */
enum { IT_ROW_GO = 0, IT_ROW_STOP };

struct it_midi_track {
	int note, vel, ins;
	int have_cell;
	struct tabby_itr_cell cell;
};

/* Room for the messages kept after a seek: 64 note-off macros of 33 bytes
 * and 16 three-byte messages, each with a length byte */
#define IT_MIDI_PENDING (64 * 34 + 16 * 4)

struct it_player;
typedef void (*it_tick_hook)(void *user, const struct it_player *ip, int ended);
/* The row-start report (control 6.4): IT_ROW_GO or IT_ROW_STOP */
typedef int (*it_row_fn)(struct it_player *ip, struct it_step *st);

/* An instrument set and bank the player holds references on */
struct it_records {
	tabby_song_instruments *insset;
	tabby_song_bank *bank;
};

struct it_player {
	struct tabby_song_mem *mem;
	const tabby_song_sequence *q;
	tabby_song_instruments *insset;
	tabby_song_bank *bank;
	struct it_records old;     /* what was bound before the last rebind */
	struct tabby_itr_song itr;
	int itr_made;
	uint32_t ninstruments, nsamples;
	uint32_t song_flags, compat;
	uint32_t order_count;
	uint8_t macros[TABBY_SONG_MACROS * 32];

	/* options */
	unsigned rate;
	int channels;
	int interp, ramping, surround;
	int ignore_back;
	int jumped_back;           /* a Bxx went to its own order or one before it since this was cleared */
	uint32_t seed;
	int loops;
	int ramp_up, ramp_down;

	/* song play state (control 1.2) */
	uint32_t speed, tempo;
	int gvol, pgvol;
	uint32_t remain, extra;
	int32_t repeats;
	uint32_t cur_order, cur_row, cur_pattern;
	uint32_t next_order, next_row, break_row;
	uint32_t wraps;
	int first;
	int row_pass;
	int loop_running;
	int last_moved;            /* -1 none */
	uint32_t step_from;        /* UINT32_MAX none */
	int flow_only;             /* playing only for the order of the rows and their timing */
	uint8_t flow_list[IT_CHANNELS]; /* then, the channels the current row's ticks look at, ascending */
	int flow_count;
	int midi_started;
	uint32_t rng;
	uint32_t tick_len, frames_left;
	int stopped;               /* the sequencer stopped */
	int start_count;           /* ticks of the current row processed so far */

	struct it_voice v[IT_VOICES];
	uint16_t mixlist[IT_VOICES];
	int nmix;
	int32_t dry[2];

	/* mute and solo, as a channel mask the mixer reads at each call */
	uint64_t muted;

	/* MIDI tracking (control 11.4, 11.5) */
	struct it_midi_track mt[IT_CHANNELS];
	int32_t last_cells_row;
	int prog[16], bank_msb[16], bank_lsb[16];
	uint64_t note_on_posted;
	uint16_t midi_used;
	uint8_t midi_pending[IT_MIDI_PENDING];
	size_t midi_pending_len;
	int midi_events;
	int midi_keep;              /* evaluating the note-offs a seek keeps */
	uint32_t midi_posted;      /* messages posted so far */
	/* events */
	tabby_event_ring *events;
	int row_events;
	uint32_t ev_frame;         /* the frame in the call where the current tick starts */
	uint64_t ev_at;            /* frames delivered since create or the last seek, at that frame */
	int posting;               /* events go out (render only) */

	/* module API */
	struct it_record rec;
	int ended;
	int in_render;             /* the row-start hook checks the record */
	int reported_order, reported_row;
	uint64_t delivered;
	uint64_t section_offset;
	int rendered_since;
	float last_frame[2], fade_src[2];
	uint32_t fade_left, fade_len;
	int seek_declick;
	unsigned seek_mix_ms;

	/* scratch for the mixer: a stereo work buffer of 512 frames and one for
	 * muted voices */
	int32_t work[512 * 2], mutework[512 * 2];

	it_row_fn on_row;
	void *on_row_user;
	int rec_alloc_ok, rec_nomem;  /* the create-time search may grow the loop list */
	struct it_edit *edit;         /* what an open edit has derived, or NULL */
	int dur_unknown;              /* an edit changed the flow since create */
	uint64_t dur_ticks[2][256];   /* the duration's ticks per tempo, per ignore_back */
	int32_t last_raw[2];          /* the mixer's last frame, a >> 11 */

	/* test hook, called at the end of each tick's voice pass */
	it_tick_hook hook;
	void *hook_user;
};

/* it-control.c */
void it_reset_voices(struct it_player *ip);
void it_restart(struct it_player *ip, uint32_t order, uint32_t row);
/* One tick (control 5.1) up to and including the voice update. Returns 1
 * when the song ended or the sequencer stopped at this tick. */
int it_tick(struct it_player *ip, struct it_step *st);
uint32_t it_tick_length(unsigned rate, uint32_t tempo);
uint32_t it_draw(struct it_player *ip);
/* The rows a pattern plays: 64 when it's missing */
uint32_t it_song_rows(const struct tabby_itr_song *s, uint32_t pattern);
uint32_t it_pattern_rows(const struct it_player *ip, uint32_t pattern);
void it_seek_midi_flush(struct it_player *ip);
/* Zxx again inside the voice update (voice 3.3 step 3) */
void it_zxx_again(struct it_player *ip, int c);
void it_midi_post_pending(struct it_player *ip);

/* it-voice.c */
void it_voice_pass(struct it_player *ip);
void it_ramp_lengths(struct it_player *ip);
void it_filter_setup(struct it_player *ip, struct it_voice *v, int mod, int reset);
int32_t it_note_freq(int note, uint32_t c5);
/* A note's pitch and back in the player's units: Hz, or a period with
 * kPeriodsAreHertz clear */
int32_t it_pitch_of_note(const struct it_player *ip, int note, uint32_t c5);
int it_note_of_pitch(const struct it_player *ip, int32_t f, uint32_t c5);
int it_freq_note(int32_t freq, uint32_t c5);
int32_t it_slide(struct it_player *ip, struct it_voice *v, int32_t f, int k, int tone);
int it_wave(struct it_player *ip, int type, int pos);
const struct tabby_song_instrument *it_instrument(const struct it_player *ip, uint32_t n);
const struct tabby_song_sample *it_sample(const struct it_player *ip, uint32_t n);
/* What a voice's own numbers name: the records it resolved, which a rebind
 * leaves it until the next one */
const struct tabby_song_instrument *it_voice_instrument(const struct it_player *ip, const struct it_voice *v);
const struct tabby_song_sample *it_voice_sample(const struct it_player *ip, const struct it_voice *v);

/* it-player.c */
struct it_player *it_player_create(const tabby_song_sequence *q, const struct tabby_player_options *o,
	struct tabby_song_mem *mem, int *err);
void it_player_destroy(struct it_player *ip);
int it_player_set_options(struct it_player *ip, const struct tabby_player_options *o);
size_t it_player_render(struct it_player *ip, void *out, size_t frames, int format);
int it_player_seek_playthrough(struct it_player *ip, int order, int row);
int it_player_seek_reset(struct it_player *ip, int order, int row);
int it_player_seek_jump(struct it_player *ip, int order, int row, int cut);
uint64_t it_duration(const struct it_player *ip);
int it_player_rebind(struct it_player *ip);

/* 1 + the last order entry that isn't 255 */
uint32_t it_order_count(const uint8_t orders[256]);
void it_record_clear(struct it_record *r);

/* it-edit.c: SPEC-edit 2.3 and 2.4 */
int it_player_edit_prepare(struct it_player *ip, const struct tabby_song_change *change);
void it_player_edit_commit(struct it_player *ip);
void it_player_edit_finish(struct it_player *ip);

/* it-state.c */
size_t it_player_save(const struct it_player *ip, uint64_t mute, uint64_t solo, void *buf, size_t size);
/* Sets the mute and solo masks and the rate too, all as saved */
int it_player_load(struct it_player *ip, uint64_t *mute, uint64_t *solo, const void *buf, size_t size);
/* Stops a voice whose instrument or sample is gone, or whose sample's data
 * is now shorter than what the voice plays */
void it_voice_recheck(const struct it_player *ip, struct it_voice *v);

/* it-mix.c */
void it_mix_piece(struct it_player *ip, int32_t *work, uint32_t n);
/* Moves the mix list's voices n frames without mixing (seek 4.6) */
void it_advance_piece(struct it_player *ip, uint32_t n);
void it_convert(const struct it_player *ip, const int32_t *work, void *out, uint32_t n, int format);

#endif
