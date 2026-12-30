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
 * SPEC-player-it-control (control), -voice, -mixer and -seek.
 *
 * Everything that makes a note sound works on struct it_engine: a set of
 * voices, the song values they read and the tick they're in. A player has one,
 * and gives it the song's 64 channels and its own sequencer. */

#ifndef TABBY_PLAYER_IT_H_
#define TABBY_PLAYER_IT_H_

#include <stddef.h>
#include <stdint.h>

#include "tabby-internal.h"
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
	IT_F_NNAMUTE = 1u << 25,   /* the NNA-mute mark (control 9.7); not in the dump */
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
	/* which of the engine's records the numbers above are in */
	int smp_rec, ins_rec;
	int wrapped;               /* the mixer's wrapped mark */
	int unheard;               /* the voice limit left it out of the last piece; for snapshots only */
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
	int lastins;               /* IT_NO_LAST after a tracker key that named no instrument */
	int rowcmd;
	int32_t tail[2];
	int owner;                 /* 1 + the channel a background voice came from, 0 none */
	uint32_t id;               /* the note call that started it, 0 for the song's notes */
	int front;                 /* where all voices share one array: 1 + the channel it plays for */
};

#define IT_NO_LAST (-1)
/* The ids of notes played with TABBY_NOTE_TRACKER_KEY have this bit */
#define IT_KEY_ID 0x80000000u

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
	int wrapped;               /* a looped pattern started again */
	uint32_t length;           /* the tick's length in frames */
};

/* The row-start report's answers */
enum { IT_ROW_GO = 0, IT_ROW_STOP };

struct it_midi_track {
	int note, vel, ins;
	int have_cell;
	struct tabby_itr_cell cell;
	int posted;                /* the note-on has been posted and no note-off since */
};

/* Room for the messages kept after a seek: 64 note-off macros of 33 bytes
 * and 16 three-byte messages, each with a length byte */
#define IT_MIDI_PENDING (64 * 34 + 16 * 4)

struct it_player;
typedef void (*it_tick_hook)(void *user, const struct it_player *ip, int ended);
/* The row-start report (control 6.4): IT_ROW_GO or IT_ROW_STOP */
typedef int (*it_row_fn)(struct it_player *ip, struct it_step *st);

/* An instrument set and bank, with a reference held on each */
struct it_records {
	tabby_song_instruments *insset;
	tabby_song_bank *bank;
};

/* Where a tick is in its row */
struct it_clock {
	uint32_t speed;            /* the row's ticks, without the extra ones */
	uint32_t remain, extra;
	int first;                 /* the first tick of a new row */
	int row_pass;              /* the first tick of a row or of its repeat */
	uint32_t tick_len;
};

/* A cell played from outside the song (SPEC-edit 6): it runs on a channel in
 * place of the row's cell, for a row of its own */
enum { IT_LIVE_NONE = 0, IT_LIVE_WAITING, IT_LIVE_RUNNING };
struct it_live {
	int state;                 /* IT_LIVE_* */
	struct tabby_itr_cell cell;
	struct it_clock t;
	uint32_t id;
	uint32_t sample;           /* the sample it plays whatever the cell says, or 0 */
	int direct;                /* the cell's instrument is a sample number, whatever the mode */
	int sounded;               /* the note has started */
	int end;                   /* 1 + TABBY_NOTE_* when it was ended before it started, or 0 */
};

/* What the engine does with the MIDI messages it posts: nothing, into the
 * ring, or kept for the next render call */
enum { IT_POST_NONE = 0, IT_POST_RING, IT_POST_KEEP };

/* MIDI tracking (control 11.4, 11.5) */
struct it_midi {
	struct it_midi_track *mt;  /* one per channel */
	int32_t last_cells_row;
	int prog[16], bank_msb[16], bank_lsb[16];
	int started;
	uint16_t used;             /* the MIDI channels messages went to */
	int events_on;
	int posting;               /* IT_POST_* */
	int keep;                  /* evaluating the note-offs a seek keeps */
	uint32_t posted;           /* messages posted so far */
	tabby_event_ring *ring;
	uint32_t frame;            /* the frame in the call where the current tick starts */
	uint64_t at;               /* frames delivered since create or the last seek, at that frame */
	uint8_t *pending;          /* messages for the next render call */
	size_t pending_len, pending_size;
};

struct it_engine {
	/* channel voices first, then the background ones from bg on */
	struct it_voice *v;
	int voices, bg;
	const struct it_records *recs;
	int rec;                   /* the one new notes take their numbers from */
	uint32_t ninstruments, nsamples;   /* in that one */

	/* the song's values */
	uint32_t song_flags;
	uint32_t compat;           /* its compatibility flags, as it_compat() reads them */
	const struct tabby_song_settings *settings;  /* mixing volume and pan separation */
	const uint8_t *macros;     /* TABBY_SONG_MACROS of 32 bytes */
	uint32_t tempo;
	int gvol, pgvol;
	/* the player whose rows and orders B, C, SBx and SEx move, and whose
	 * speed, tempo and global volume the cells set; NULL when a cell has no
	 * song to act on */
	struct it_player *song;
	struct tabby_played *played;   /* where notes are recorded as they start, or NULL */
	const struct it_live *live;    /* the note from outside whose cell runs, or NULL */
	/* A pool of voices on several songs' samples (it-preview.c). Every note has
	 * a voice of its own, so an old note becomes a background voice where it is.
	 * edges are the values around each record's sample, one per entry of recs.
	 * moved is told when a voice is copied. */
	int pool;
	const struct tabby_edge_it *edges;
	void *user;
	void (*moved)(struct it_engine *en, const struct it_voice *from, struct it_voice *to);

	/* options */
	unsigned rate;
	int channels;
	int interp, ramping, surround;
	int ramp_up, ramp_down;
	int tracker_compat;        /* the tracker's rules for old songs (control 3.3) */
	int voice_limit;           /* voices heard in a piece (mixer 2.6), or 0 for all */

	struct it_clock t;
	int flow_only;             /* playing only for the order of the rows and their timing: no notes and
	                              no volume column */
	int last_moved;            /* the voice the last NNA filled, or -1 */
	uint32_t rng;
	int32_t dry[2];
	uint64_t muted;            /* channels left out of the mix */
	int32_t *mutework;         /* where they're mixed instead: 512 stereo frames */
	struct it_midi midi;
};

struct it_player {
	struct it_engine en;
	struct tabby_song_mem *mem;
	const tabby_song_sequence *q;
	struct it_records recs[2]; /* the current bindings, and those before the last rebind */
	struct tabby_itr_song itr;
	int itr_made;
	uint32_t order_count;
	uint8_t macros[TABBY_SONG_MACROS * 32];
	int row_settings;          /* an edit's effect flags, compatibility flags and macros wait for
	                              the next row */
	int fresh;                 /* no tick has run since the song's start state was set */

	/* options */
	int ignore_back;
	int tracker_mute;
	uint64_t mutes, remembered;   /* with it: the mute settings, and what undoing a solo restores */
	int jumped_back;           /* a Bxx went to its own order or one before it since this was cleared */
	uint32_t seed;
	int loops;

	/* song play state (control 1.2) */
	int32_t repeats;
	uint32_t cur_order, cur_row, cur_pattern;
	uint32_t next_order, next_row, break_row;
	uint32_t wraps;            /* struct tabby_player_position's restarts */
	int loop_running;
	uint32_t step_from;        /* UINT32_MAX none */
	/* playing only for the flow: the channels the current row's ticks look at,
	 * ascending */
	uint8_t flow_list[IT_CHANNELS];
	int flow_count;
	uint32_t frames_left;
	int stopped;               /* the sequencer stopped */
	int start_count;           /* ticks of the current row processed so far */

	/* transport (SPEC-edit 5) */
	int mode;                  /* TABBY_MODE_* */
	int steered;               /* the walk to the next order asks steer() first */
	int loop_pattern;          /* the host's number for the pattern that loops or plays one row */
	int passes;                /* and how many more times it repeats, -1 for ever */
	int entering;              /* the next order step is a seek's or play row's own */
	int queued;                /* the next order, or -1 */
	int jumped;                /* a Bxx on this row set the next order */
	int locked;                /* the order lock */
	uint32_t next_speed;       /* set from outside, for the next row; 0 none */

	/* recorded notes (SPEC-edit 6.8), with a bit in live_set for each channel
	 * that has one */
	uint64_t live_set;
	struct it_live live[IT_CHANNELS];
	uint32_t last_id;
	/* per channel, the id of its last note played like a tracker key, until it's
	 * released or another note is recorded there */
	uint32_t keys[IT_CHANNELS];

	struct it_voice v[IT_VOICES];
	uint16_t mixlist[IT_VOICES];
	int nmix;

	struct it_midi_track mt[IT_CHANNELS];
	uint8_t midi_pending[IT_MIDI_PENDING];
	int row_events;

	/* module API */
	struct it_record rec;
	int ended;
	int in_render;             /* the row-start hook checks the record */
	int reported_order, reported_row, reported_pattern;
	int peak;                  /* the most voices in the mix list since a seek or stop */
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
/* Stops a voice, with the click its removal makes smoothed out unless it's muted */
void it_voice_silence(struct it_engine *en, struct it_voice *v, int muted);
/* Reads the settings that wait for a row */
void it_row_settings(struct it_player *ip);
void it_restart(struct it_player *ip, uint32_t order, uint32_t row);
/* One tick (control 5.1) up to and including the voice update. Returns 1
 * when the song ended or the sequencer stopped at this tick. */
int it_tick(struct it_player *ip, struct it_step *st);
uint32_t it_tick_length(unsigned rate, uint32_t tempo);
uint32_t it_draw(struct it_engine *en);
/* The rows a pattern plays: 64 when it's missing */
uint32_t it_song_rows(const struct tabby_itr_song *s, uint32_t pattern);
uint32_t it_pattern_rows(const struct it_player *ip, uint32_t pattern);
void it_seek_midi_flush(struct it_player *ip);
/* A note from outside (SPEC-edit 6), for channel c and its voice v.
 * it_live_sample() says whether a cell has something to play: 1, 0, IT_LIVE_EMPTY for
 * an empty slot, which silences the channel as a song's cell does, or -1 for an
 * instrument or sample that doesn't exist. it_live_begin() gives the channel
 * the cell, with its row starting now; it_live_run() runs the cell for a tick;
 * it_live_step() moves its row on a tick, and at the end stops it, which leaves
 * the channel an empty cell. it_live_update() is the voice update on the row's own clock. */
#define IT_LIVE_EMPTY 2
int it_live_sample(const struct it_engine *en, const struct it_live *lv);
/* The new note action of v, whose channel's next note is lv's: for a pool,
 * where the two have voices of their own. v is no longer in front when it goes on. */
void it_live_replace(struct it_engine *en, struct it_voice *v, int c, const struct it_live *lv);
void it_live_begin(struct it_engine *en, struct it_voice *v, struct it_live *lv, uint32_t speed);
void it_live_run(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv, int32_t row);
void it_live_step(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv);
void it_live_stop(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv);
int it_live_update(struct it_engine *en, struct it_voice *v, int c, const struct it_live *lv);
/* A note written into channel c's voice v as Schism does for a key press (SPEC-edit
 * 6.8), in row row. Whether it sounds; the voice gets id then. */
int it_key_on(struct it_engine *en, struct it_voice *v, int c, const struct tabby_note *n, int32_t row, uint32_t id);
void it_key_off(struct it_engine *en, struct it_voice *v);
/* A background voice for ch to move to, or -1: a free one, or the quietest */
int it_free_voice(struct it_engine *en, const struct it_voice *ch);
/* An edit of samples (SPEC-edit 7.2), for one voice: before the bank changes, stops one
 * that can't go on, with its last value left to decay unless the host mutes it; after,
 * takes over what changed */
void it_voice_leave(const struct it_engine *en, struct it_voice *v, const struct tabby_song_change *change);
/* Stops a voice on one of the samples let go of */
void it_voice_let_go(const struct it_engine *en, struct it_voice *v, const struct tabby_let_go *g);
void it_voice_follow(const struct it_engine *en, struct it_voice *v, const struct tabby_bank_change *c);
void it_voice_follow_instrument(struct it_engine *en, struct it_voice *v, const struct tabby_set_change *c);
/* Ends a voice's note as TABBY_NOTE_* says; c is its channel, or -1 for a
 * background voice */
void it_end_note(struct it_engine *en, struct it_voice *v, int c, int how);
/* A song's compatibility flags as the player reads them: with tracker_compat, eleven
 * count as set (control 3.3.1) */
uint32_t it_compat(const struct it_engine *en, uint32_t song);
/* A voice as it is at the start, before its channel's settings (control 4) */
void it_voice_init(const struct it_engine *en, struct it_voice *v);
/* Zxx again inside the voice update (voice 3.3 step 3) */
void it_zxx_again(struct it_engine *en, struct it_voice *v, int c);
void it_midi_post_pending(struct it_engine *en);

/* it-voice.c */
/* One voice's update (voice 1.2); c is its channel, or -1 for a background
 * voice. A voice that isn't idle belongs in the mix list. */
enum { IT_VOICE_IDLE = 0, IT_VOICE_TAIL, IT_VOICE_MIXING };
int it_voice_update(struct it_engine *en, struct it_voice *v, int c);
/* What follows it */
static inline void it_voice_updated(struct it_voice *v)
{
	v->old_flags = v->flags;
	v->flags &= ~IT_F_NEWNOTE;
}
/* The final volume the voice limit orders voices by (voice 1.3) */
static inline int32_t it_voice_rank(const struct it_voice *v)
{
	return v->has_data ? v->fvol : 0;
}
/* All of a player's voices */
void it_voice_pass(struct it_player *ip);
void it_ramp_lengths(struct it_engine *en);
void it_filter_setup(struct it_engine *en, struct it_voice *v, int mod, int reset);
int32_t it_note_freq(int note, uint32_t c5);
/* A note's pitch and back in the player's units: Hz, or a period with
 * kPeriodsAreHertz clear */
int32_t it_pitch_of_note(const struct it_engine *en, int note, uint32_t c5);
int it_note_of_pitch(const struct it_engine *en, int32_t f, uint32_t c5);
int it_freq_note(int32_t freq, uint32_t c5);
int32_t it_slide(struct it_engine *en, struct it_voice *v, int32_t f, int k, int tone);
int it_wave(struct it_engine *en, int type, int pos);
const struct tabby_song_instrument *it_instrument(const struct it_engine *en, uint32_t n);
/* A bank's record for a number, a default one for an empty slot past its count, or
 * NULL for a number that doesn't exist (control 1.3) */
const struct tabby_song_sample *it_bank_sample(const tabby_song_bank *bank, uint32_t n);
const struct tabby_song_sample *it_sample(const struct it_engine *en, uint32_t n);
/* What a voice's own numbers name: the records it resolved, which a rebind
 * leaves it until the next one */
const struct tabby_song_instrument *it_voice_instrument(const struct it_engine *en, const struct it_voice *v);
const struct tabby_song_sample *it_voice_sample(const struct it_engine *en, const struct it_voice *v);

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
void it_player_assets(const struct it_player *ip, struct tabby_player_assets *a);
/* Transport (SPEC-edit 5): TABBY_PLAYER_OK or an error */
void it_player_stop(struct it_player *ip);
int it_player_play_row(struct it_player *ip, int pattern, int row);
int it_player_loop_pattern(struct it_player *ip, int pattern, int row, int mode, int loops);
int it_player_next_order(struct it_player *ip, int order);
void it_player_lock_order(struct it_player *ip, int on);
void it_player_set_live(struct it_player *ip, int what, int value);
/* The host's pattern number as the player's cells have it */
uint32_t it_own_pattern(const struct it_player *ip, int pattern);
/* A note onto a channel, from a checked note and its cell. *id is 0 when it
 * has nothing to play. */
int it_player_note_on(struct it_player *ip, const struct tabby_note *n, uint32_t *id);
void it_player_note_off(struct it_player *ip, uint32_t id, int how);
/* it-snapshot.c: live state (SPEC-edit 9). channel is the voice's own, or for a
 * background voice the one it came from. */
void it_voice_snapshot(const struct it_engine *en, const struct it_voice *v, int channel, int background,
	struct tabby_player_voice *out);
int it_player_snapshot(const struct it_player *ip, struct tabby_player_snapshot *s, struct tabby_player_voice *voices,
	int max);
/* Records the notes that sound now as played */
void it_player_mark_sounding(struct it_player *ip);
/* Tracker mute (control 9.7) */
void it_mute_voices(struct it_player *ip, int channel, int on);
void it_player_mute(struct it_player *ip, int channel, int on);
void it_player_solo(struct it_player *ip, int channel, int on);
/* Frames until the next tick starts, or 0 when no song plays */
uint32_t it_player_next_tick(const struct it_player *ip);
/* Whether anything steers the order walk */
void it_update_steered(struct it_player *ip);

/* The frames render mixes at a time, and where it starts counting them again */
#define IT_PIECE 512
#define IT_SUBCALL 16384

/* 1 + the last order entry that isn't 255 */
uint32_t it_order_count(const uint8_t orders[256]);
void it_record_clear(struct it_record *r);

/* it-edit.c: SPEC-edit 2.3 and 2.4 */
int it_player_edit_prepare(struct it_player *ip, const struct tabby_song_change *change);
void it_player_edit_commit(struct it_player *ip);
void it_player_edit_finish(struct it_player *ip);
void it_player_leave(struct it_player *ip, const struct tabby_song_change *change);
/* The mixer reads the points through the bank, so only the voices that stop count here */
void it_player_let_go(struct it_player *ip, const struct tabby_let_go *g);
/* own: the edit is of the player's sequence, whose cells may have new numbers too */
void it_player_follow(struct it_player *ip, const struct tabby_bank_change *c, int own);
void it_player_follow_instruments(struct it_player *ip, const struct tabby_set_change *c, int own);
/* An edit of the settings and channels (SPEC-edit 8.2) */
void it_player_follow_settings(struct it_player *ip, const struct tabby_settings_change *c);

/* it-state.c */
size_t it_player_save(const struct it_player *ip, uint64_t mute, uint64_t solo, void *buf, size_t size);
/* Sets the mute and solo masks and the rate too, all as saved. With tracker_mute the
 * player's own settings are saved and loaded instead of the masks. */
int it_player_load(struct it_player *ip, uint64_t *mute, uint64_t *solo, const void *buf, size_t size);
/* Stops a voice whose instrument or sample is gone, or whose sample's data
 * is now shorter than what the voice plays */
void it_voice_recheck(const struct it_engine *en, struct it_voice *v);

/* it-mix.c */
#define IT_POS_ONE ((int64_t)1 << 32)  /* a frame, in a voice's position */
/* The bound check (mixer 4.2): brings a voice that has run past an end back into
 * its loop before it is read; 0 when the voice stops there instead. The mixer asks
 * before every run, and some songs' runs are a frame or two, so it's always inlined. */
static inline TABBY_ALWAYS_INLINE int it_voice_bound(struct it_voice *v)
{
	const int loops = (v->flags & IT_F_LOOP) != 0;
	const int64_t L = loops ? (int64_t)v->loop_start : 0, P = v->plen;
	const int64_t ls = v->loop_start;
	int64_t w;

	if (v->inc == 0 || P == 0)
		return 0;
	if (v->pos < L * IT_POS_ONE) {
		if (v->inc < 0) {
			v->pos = L * IT_POS_ONE + (L * IT_POS_ONE - v->pos);
			if (v->pos < L * IT_POS_ONE || v->pos >= (int64_t)((uint32_t)(v->loop_start + v->plen) / 2) * IT_POS_ONE)
				v->pos = L * IT_POS_ONE;
			v->inc = -v->inc;
			v->flags &= ~IT_F_BACKWARDS;
			if (!loops || v->pos >= P * IT_POS_ONE) {
				v->pos = P * IT_POS_ONE;
				return 0;
			}
		} else if (v->pos < 0) {
			v->pos = 0;
		}
	} else if (v->pos >= P * IT_POS_ONE) {
		if (!loops)
			return 0;
		if (v->flags & IT_F_PINGPONG) {
			const int64_t over = v->pos - P * IT_POS_ONE;

			if (v->inc > 0) {
				v->inc = -v->inc;
				v->flags |= IT_F_BACKWARDS;
			}
			if (over < ((int64_t)v->loop_end - (int64_t)v->loop_start - 1) * IT_POS_ONE)
				v->pos = (P - 1) * IT_POS_ONE - over;
			else
				v->pos = ls * IT_POS_ONE;
		} else {
			if (v->inc < 0)
				v->inc = -v->inc;
			v->pos += (L - P) * IT_POS_ONE;
			if (v->pos < L * IT_POS_ONE)
				v->pos = ls * IT_POS_ONE;
			v->wrapped = 1;
		}
	}
	w = v->pos >> 32;
	if (w < L && (w < 0 || v->inc < 0))
		return 0;
	if (w < 0 || w >= P)
		return 0;
	if (v->pos < ls * IT_POS_ONE || v->pos >= (ls + 16) * IT_POS_ONE)
		v->wrapped = 0;
	return 1;
}
/* Mixes n frames, at most 512, of the listed voices into work */
void it_mix_piece(struct it_engine *en, const uint16_t *list, int count, int32_t *work, uint32_t n);
/* Moves the listed voices n frames without mixing (seek 4.6) */
void it_advance_piece(struct it_engine *en, const uint16_t *list, int count, uint32_t n);
void it_convert(const struct it_engine *en, const int32_t *work, void *out, uint32_t n, int format);

#endif
