/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

#ifndef TABBY_PLAYER_BASS_H_
#define TABBY_PLAYER_BASS_H_

/* The BASS rule sets' player: it plays a song model the way the BASS 2.0
 * (or 1.8) library's module player does, with its own sequencer and mixer.
 * docs/bass-preset.md describes what it covers.
 *
 * The song comes from the model through the BASS derivation
 * (src/song/derive-bass.c), the same one the structural dump prints, and is
 * copied into the player's own struct bass_song. */

#include "bass-port.h"
#include "player/player-internal.h"

/* ------------------------------------------------------------------------ */
/* The song as BASS holds it */

/* format flags, the word an MO3 header stores */
enum {
	BASS_FMT_LINEAR      = 0x0001,
	BASS_FMT_S3M         = 0x0002,
	BASS_FMT_FASTSLIDES  = 0x0004,
	BASS_FMT_NOTXM       = 0x0008,
	BASS_FMT_AMIGALIMITS = 0x0010,
	BASS_FMT_MOD         = 0x0080,
	BASS_FMT_IT          = 0x0100,
	BASS_FMT_INSTRUMENTS = 0x0200,
	BASS_FMT_GXXSHARES   = 0x0400, /* Gxx shares E/F's memory (IT "compatible Gxx" off) */
	BASS_FMT_ITNEW       = 0x0800, /* IT "old effects" off */
	BASS_FMT_MODPLUG     = 0x10000,
	BASS_FMT_VBLANK      = 0x80000,
	BASS_FMT_PLUGINS     = 0x100000,
	BASS_FMT_EXTFILTER   = 0x200000,
	BASS_FMT_S3M_IN_MO3  = 0x20000000, /* an MO3 made from an S3M; not from a file */
	BASS_FMT_PT          = 0x40000000, /* ProTracker mode; never in a file */
};

/* notes in a cell: 0 none, n + 1 for note n (C-0 = 0), or one of these */
#define BASS_NOTE_OFF 255
#define BASS_NOTE_CUT 254

#define BASS_CELL_CMDS 4

/* A cell holds a note, an instrument and up to four commands in BASS's own
 * command numbering, which is what MO3 tracks store. Both of a tracker's
 * effect columns end up as commands here. */
struct bass_cell {
	uint8_t note;
	uint16_t instr;
	uint8_t ncmd;
	uint8_t cmd[BASS_CELL_CMDS][2];
	uint8_t past_track;     /* an MO3 made from an S3M, IT, or XM: the channel's track has ended */
};

/* BASS's commands. The comments give the source format's effect. */
enum {
	BC_ARPEGGIO = 0x03,     /* XM 0xy, IT Jxy */
	BC_PORTAUP = 0x04,      /* XM 1xx */
	BC_PORTADOWN = 0x05,    /* XM 2xx */
	BC_TONEPORTA = 0x06,    /* XM 3xx and volume column Mx, IT Gxx and volume column g */
	BC_VIBRATO = 0x07,      /* XM 4xy, IT Hxy and volume column h */
	BC_TONEPORTAVOL = 0x08, /* XM 5xy */
	BC_VIBRATOVOL = 0x09,   /* XM 6xy */
	BC_TREMOLO = 0x0A,      /* XM 7xy, IT Rxy */
	BC_PAN = 0x0B,          /* XM 8xx, IT Xxx, both volume column pans */
	BC_OFFSET = 0x0C,       /* XM 9xx, IT Oxx */
	BC_XMVOLSLIDE = 0x0D,   /* XM Axy */
	BC_JUMP = 0x0E,         /* Bxx */
	BC_VOLUME = 0x0F,       /* XM Cxx, both volume column volumes */
	BC_BREAK = 0x10,        /* XM Dxx (BCD), IT Cxx */
	BC_XMEXTRA = 0x11,      /* XM Exy */
	BC_XMSPEED = 0x12,      /* XM Fxx */
	BC_XMTREMOR = 0x13,     /* XM Txy */
	BC_XMVCSLIDE = 0x14,    /* XM volume column slide: x0 up, 0y down */
	BC_XMVCFINE = 0x15,     /* XM volume column fine slide */
	BC_GLOBALVOL = 0x16,    /* XM Gxx, IT Vxx */
	BC_XMGLOBALSLIDE = 0x17,/* XM Hxy */
	BC_KEYOFF = 0x18,       /* XM Kxx */
	BC_ENVPOS = 0x19,       /* XM Lxx */
	BC_XMPANSLIDE = 0x1A,   /* XM Pxy */
	BC_XMVCPANSLIDE = 0x1B, /* XM volume column pan slide */
	BC_XMRETRIG = 0x1C,     /* XM Rxy */
	BC_XFINEUP = 0x1D,      /* XM X1x */
	BC_XFINEDOWN = 0x1E,    /* XM X2x */
	BC_XMVCVIBSPEED = 0x1F, /* XM volume column Sx */
	BC_XMVCVIBDEPTH = 0x20, /* XM volume column Vx */
	BC_SPEED = 0x21,        /* IT Axx */
	BC_VOLSLIDE = 0x22,     /* IT Dxy */
	BC_PORTADOWNIT = 0x23,  /* IT Exx */
	BC_PORTAUPIT = 0x24,    /* IT Fxx */
	BC_TREMOR = 0x25,       /* IT Ixy */
	BC_RETRIG = 0x26,       /* IT Qxy */
	BC_FINEVIBRATO = 0x27,  /* IT Uxy */
	BC_CHANVOL = 0x28,      /* IT Mxx */
	BC_CHANVOLSLIDE = 0x29, /* IT Nxy */
	BC_PANSLIDE = 0x2A,     /* IT Pxy */
	BC_SPECIAL = 0x2B,      /* IT Sxy */
	BC_TEMPO = 0x2C,        /* IT Txx */
	BC_GLOBALSLIDE = 0x2D,  /* IT Wxy */
	BC_PANBRELLO = 0x2E,    /* IT Yxy */
	BC_MIDI = 0x2F,         /* IT Zxx */
	BC_VCSLIDE = 0x30,      /* IT volume column a-d: 0-9 a, 10-19 b, 20-29 c, 30-39 d */
	BC_VCPORTADOWN = 0x31,  /* IT volume column e */
	BC_VCPORTAUP = 0x32,    /* IT volume column f */
	BC_SURROUND = 0xFF,     /* not BASS's number: S3M XA4 on 2.0, which S00 doesn't repeat */
};

#define BASS_ENV_SLOTS 25

struct bass_env {
	uint8_t flags;          /* BASS_ENV_* */
	uint8_t nodes;
	uint8_t sus_start, sus_end, loop_start, loop_end;
	uint8_t first;          /* XM: the node it starts at, the last of those at the first one's place */
	/* 0 past the last point, but an XM's volume envelope has what the file has there */
	uint16_t x[BASS_ENV_SLOTS + 1];
	int16_t y[BASS_ENV_SLOTS];
	int32_t before;         /* XM: the place one tick before it, 0 without nodes */
};

enum {
	BASS_ENV_ON = 0x01,
	BASS_ENV_SUSTAIN = 0x02,
	BASS_ENV_LOOP = 0x04,
	BASS_ENV_FILTER = 0x10,
	BASS_ENV_CARRY = 0x20,
	BASS_ENV_TOP = 0x40,    /* a filter envelope that is on with fewer than two nodes: it stays at 2048 */
};

struct bass_instrument {
	uint8_t note[120];      /* the note each note plays as */
	uint16_t sample[120];   /* 1-based sample number, 0 for none */
	struct bass_env env[3]; /* volume 0..64, pan 0..64, pitch 0..2048 */
	uint32_t fadeout;       /* per tick, on the 0..32768 scale */
	uint8_t global_volume;  /* 0..128 */
	int16_t pan;            /* 0..255, -1 for none */
	uint8_t nna, dct, dca;
	int8_t pps;
	uint8_t ppc;
	uint8_t vol_swing;      /* random volume, 0..100 */
	uint16_t pan_swing;     /* random pan, internal units */
	uint8_t cutoff, resonance; /* bit 7 set: use it */
	uint8_t vib_type, vib_sweep, vib_depth, vib_rate; /* XM autovibrato */
	uint8_t mute;           /* XM "mute computer": notes don't start the sample */
};

struct bass_sample_info {
	uint32_t tune;          /* see docs/bass-preset.md: log finetune, Hz or XM finetune */
	int8_t relnote;
	uint8_t volume;         /* 0..64 */
	int16_t pan;            /* 0..255, -1 for none */
	uint8_t global_volume;  /* 0..64 */
	uint8_t vib_type, vib_sweep, vib_depth, vib_rate; /* IT autovibrato */
};

struct bass_song {
	uint32_t flags;         /* BASS_FMT_* */
	int level;              /* mixing level of the gain law */
	int nch;                /* channel count of the gain law */
	int channels;           /* channels the patterns hold */
	int speed, tempo, global_volume;
	int separation;         /* IT stereo separation, 0..255 as stored (128 = pans as they are) */
	int restart;
	int norders;
	uint8_t orders[256];
	int16_t chn_pan[64];    /* internal pan 0..255, or BASS_PAN_SURROUND */
	uint8_t chn_vol[64];
	uint8_t sfx_macro[16];  /* 0 cutoff, 1 resonance, 2 filter mode, 0xFF none */
	uint8_t zxx_macro[128][2]; /* kind (as above), value */
	int npatterns;
	uint16_t *rows;         /* 0 where the pattern doesn't exist */
	int ninstruments;
	struct bass_instrument *instruments; /* 1-based, [0] unused */
	int nsamples;
	struct bass_sample_info *samples;    /* 1-based, [0] unused */
	/* the derivation the fields above were copied from, and the sequence the
	 * row conversion reads */
	struct tabby_bass_song model;
	const tabby_song_sequence *seq;
	size_t rows_bytes, instruments_bytes, samples_bytes;
};

#define BASS_PAN_SURROUND (-1)

/* Fills bs from the sequence through the BASS derivation, allocating
 * through mem. 0, or TABBY_SONG_ERR_NOMEM with nothing left allocated. */
int bass_song_build(struct bass_song *bs, const tabby_song_sequence *q, int ruleset,
	struct tabby_song_mem *mem);
void bass_song_release(struct bass_song *bs, struct tabby_song_mem *mem);

/* The last row converted. It belongs to playback, which is what lets an
 * edit read the song while a player renders it. */
struct bass_row {
	int valid;
	int pattern, row;
	struct tabby_bass_cell cells[64];
};

/* a cell, sample or instrument as the derivation gives it, as the player keeps it */
void bass_copy_sample(const struct tabby_bass_sample *in, struct bass_sample_info *out);
void bass_copy_instrument(const struct tabby_bass_instrument *in, struct bass_instrument *out);
void bass_copy_cell(const struct tabby_bass_cell *c, struct bass_cell *out);
/* the cell at a row and channel of a pattern, empty outside the pattern */
void bass_song_cell(const struct bass_song *bs, struct bass_row *last, int pattern, int row, int channel,
	struct bass_cell *out);

/* An edit's song part (SPEC-edit 2.3): built beside bs from the changed
 * sequence, then swapped with it. m has no sample or instrument records. */
struct bass_song_update {
	struct tabby_bass_song m;
	uint16_t *rows;
	size_t rows_bytes;
};
int bass_song_update_build(struct bass_song_update *u, const struct bass_song *bs, const tabby_song_sequence *now,
	int ruleset, const uint8_t *changed, struct tabby_song_mem *mem);
void bass_song_update_swap(struct bass_song_update *u, struct bass_song *bs);
void bass_song_update_free(struct bass_song_update *u, struct tabby_song_mem *mem);


/* ------------------------------------------------------------------------ */
/* Behaviour flags. BASS20 is the set that BASS 2.0.0.20 to 2.3.0.1 play
 * with, BASS18 the one of BASS 1.8; other generations differ in some of
 * them. */

enum {
	/* playback flags, BASS's own load flags */
	BASS_B_RAMP = 0x0001,           /* BASS_MUSIC_RAMP */
	BASS_B_RAMPS = 0x0002,          /* BASS_MUSIC_RAMPS */
	BASS_B_NONINTER = 0x0004,       /* BASS_MUSIC_NONINTER */
	BASS_B_STOPBACK = 0x0008,       /* BASS_MUSIC_STOPBACK: a Bxx or Cxx back to an earlier
	                                   position counts as the song's end (1.x: an earlier order,
	                                   and a keep or cut seek back counts too) */
	/* mixer */
	BASS_B_MMX = 0x0100,            /* four-frame groups with their own rounding, plus tail frames */
	BASS_B_SLIDE_TICK_RAMP = 0x0200,/* slides and pan changes ramp over the whole tick */
	BASS_B_FADE_AHEAD = 0x0400,     /* a replaced note's fade-out is mixed ahead, overlapping */
	BASS_B_FLOAT_SIGN = 0x0800,     /* float output inverted when the gain shift is 0 */
	/* sequencer */
	BASS_B_T20_IGNORED = 0x1000,    /* T20 does nothing */
	BASS_B_TEMPO_511 = 0x2000,      /* a tempo slide past 255 leaves 511 */
	BASS_B_RP_REDRAW = 0x4000,      /* the random pan's clamp draws again (2.0.0.20 and older) */
	BASS_B_GXX_INS_NOTE = 0x8000,   /* Gxx with an instrument and no note plays the channel's note (2.0.0.18) */
	/* loading */
	BASS_B_TAIL_FADE = 0x10000,     /* unlooped samples get their end faded at load */
	BASS_B_VORBIS_RNE = 0x20000,    /* MO3 Vorbis to 16-bit by round-half-even, saturating */
	/* BASS 1.x */
	BASS_B_GAIN_1X = 0x40000,       /* gain law over max(nch, 6) channels, constant -44, no 3/7 */
	BASS_B_PIECE_1378 = 0x80000,    /* mixer pieces of (rate >> 6) * 2 frames */
	BASS_B_PITCH_1X = 0x100000,     /* pitch tables and C5speed tuning in double, MOD at the NTSC clock */
	BASS_B_VIBRATO_1X = 0x200000,   /* IT vibrato in steps of 16, old effects keep tick 0's offset,
	                                   the position carries over new notes */
	BASS_B_FILTER_1X = 0x400000,    /* filter tables and voice in double, history kept over sample-mode
	                                   notes, no high-pass */
	BASS_B_BXX_LAST = 0x800000,     /* Bxx on the last order does nothing without LOOP */
	BASS_B_SURROUND_1X = 0x1000000, /* a surround voice's right side is (-L) >> 15 without a ramp too */
	BASS_B_EFFECTS_1X = 0x2000000,  /* Gxx to another sample of the instrument restarts it, panbrello
	                                   only in instrument mode and never switched off, no S9E/S9F,
	                                   2-frame IT samples silent, IT tremor counted from each note */
	BASS_B_S3M_1X = 0x4000000,      /* S3M channels set to 16 or more dropped whole, volume-only
	                                   channels' volumes on the first used channel (read when the
	                                   player is created) */
};

#define BASS_B_PRESET_20 (BASS_B_RAMP | BASS_B_MMX | BASS_B_SLIDE_TICK_RAMP | BASS_B_FADE_AHEAD \
	| BASS_B_FLOAT_SIGN | BASS_B_T20_IGNORED | BASS_B_TEMPO_511 | BASS_B_TAIL_FADE | BASS_B_VORBIS_RNE)

/* BASS 1.8: the 2.0 mixer and sequencer with the 1.x rules, the random pan
 * and Gxx rules 2.0.0.18 still has, and no ramping (the games load their
 * music with LOOP only) */
#define BASS_B_PRESET_18 (BASS_B_MMX | BASS_B_SLIDE_TICK_RAMP | BASS_B_FADE_AHEAD | BASS_B_FLOAT_SIGN \
	| BASS_B_T20_IGNORED | BASS_B_TEMPO_511 | BASS_B_TAIL_FADE | BASS_B_VORBIS_RNE | BASS_B_RP_REDRAW \
	| BASS_B_GXX_INS_NOTE | BASS_B_GAIN_1X | BASS_B_PIECE_1378 | BASS_B_PITCH_1X | BASS_B_VIBRATO_1X \
	| BASS_B_FILTER_1X | BASS_B_BXX_LAST | BASS_B_SURROUND_1X | BASS_B_EFFECTS_1X | BASS_B_S3M_1X)

/* ------------------------------------------------------------------------ */
/* The player */

struct bass_player;

/* Builds a player for a sequence bound to its instrument set and bank,
 * allocating through mem, which the player keeps. ruleset is
 * TABBY_SONG_RULES_BASS20 or _BASS18. Returns NULL with *err set to
 * TABBY_SONG_ERR_NOMEM, or TABBY_PLAYER_ERR_CONTENT when the rule set can't
 * play the content. The player starts at order 0, row 0. */
struct bass_player *bass_player_create(const tabby_song_sequence *q, int ruleset, uint32_t behavior,
	unsigned rate, unsigned max_rate, struct tabby_song_mem *mem, int *err);
void bass_player_destroy(struct bass_player *bp);
/* 2 (the default) or 1 for BASS's mono mix; set before the first render */
void bass_player_set_channels(struct bass_player *bp, int channels);
/* the random generator's state; the player starts at 1 */
void bass_player_set_seed(struct bass_player *bp, uint32_t seed);

/* Changes the playback flags (the BASS_B_* bits that BASS_MusicPlayEx can
 * change). */
void bass_player_set_flags(struct bass_player *bp, uint32_t behavior);
/* BASS_MusicSetAmplify: 0..100, larger values count as 100 */
void bass_player_set_amplify(struct bass_player *bp, int amp);

/* BASS_MusicPlayEx(order, row, reset TRUE): a full reset, then playback
 * from the start of the row. Returns 0, or -1 for a position outside the
 * song. */
int bass_player_play(struct bass_player *bp, int order, int row);
/* The reset seek: bass_player_play, with the gain worked out again from the
 * song's channel count, which an edit may have changed (SPEC-edit 8.2) */
int bass_player_start(struct bass_player *bp, int order, int row);
/* Where bass_player_play would start for (order, row): 0 with them updated,
 * or -1 when it refuses the position */
int bass_player_resolve(const struct bass_player *bp, int *order, int *row);

/* How many more times the song wraps at its end: -1 for ever (LOOP), 0 to
 * stop there. */
void bass_player_set_loops(struct bass_player *bp, int count);

/* A new output rate, from the next frame on: the rest of the tick keeps its length in time.
 * It allocates the accumulator for the rate, or nothing for a player created with a
 * max_rate, which the rate has to be within. 0, or -1 when out of memory, with the player
 * as it was. */
int bass_player_set_rate(struct bass_player *bp, unsigned rate);

/* One BASS_ChannelGetData call of frames frames, stereo, in a
 * TABBY_PLAYER_* format. Returns the frames written, fewer at the end of the
 * song. */
size_t bass_player_render(struct bass_player *bp, void *out, size_t frames, int format);

/* The other seeks of SPEC-player-bass 6.7, BASS_ChannelSetPosition's:
 * keep (cut 0) leaves the song state and the voices, cut (cut 1) stops the
 * voices. Both drop the rest of the tick and restart the ramps. 0, or -1 for
 * a position BASS refuses. */
int bass_player_seek(struct bass_player *bp, int order, int row, int cut);

/* The play-through seek's hooks (SPEC-player 4.2). bass_player_play is the
 * restart. step runs one tick of the sequencer and says what it did;
 * advance mixes the tick's frames and drops them, cutting the work into
 * calls of call frames as a render would, with *call_left frames left in
 * the current call. seek_done makes the row just started the reported
 * position, with no frames delivered. */
void bass_player_step(struct bass_player *bp, struct tabby_seek_step *st);
int bass_player_circles(struct bass_player *bp);
void bass_player_advance(struct bass_player *bp, int *call_left, int call);
void bass_player_seek_done(struct bass_player *bp);
int bass_player_loops(const struct bass_player *bp);
int bass_player_locked(const struct bass_player *bp);
/* the rows of the pattern an order names, 0 for none */
int bass_player_rows(const struct bass_player *bp, int order);

/* Transport (SPEC-edit 5). 0, or -1 for a position outside the song. */
void bass_player_stop(struct bass_player *bp);
int bass_player_play_row(struct bass_player *bp, int pattern, int row);
int bass_player_loop_pattern(struct bass_player *bp, int pattern, int row, int mode, int loops);
int bass_player_next_order(struct bass_player *bp, int order);
void bass_player_lock_order(struct bass_player *bp, int on);
void bass_player_set_live(struct bass_player *bp, int what, int value);

/* A note onto a channel (SPEC-edit 6.8), from a checked note. TABBY_PLAYER_OK or
 * the argument error; *id is 0 when it has nothing to play. */
int bass_player_note_on(struct bass_player *bp, const struct tabby_note *n, uint32_t *id);
void bass_player_note_off(struct bass_player *bp, uint32_t id, int how);

/* How it reads the song */
void bass_player_kind(const struct bass_player *bp, struct tabby_bass_kind *kind);
/* What a preview pool takes from the player it follows (SPEC-edit 6.3): the
 * engine's song values and gain, with the song's initial global volume, and how
 * the song reads a cell */
struct bass_engine;
void bass_player_lend(const struct bass_player *bp, struct bass_engine *en, struct tabby_bass_kind *kind);
int bass_player_insmode(const struct bass_player *bp);
uint32_t bass_player_next_tick(const struct bass_player *bp);
/* The pitch tables the behavior flags ask for */
void bass_pitch_tables(struct bass_engine *en);

/* Live state (SPEC-edit 9) */
int bass_player_snapshot(const struct bass_player *bp, struct tabby_player_snapshot *s, struct tabby_player_voice *voices,
	int max);
void bass_player_set_played(struct bass_player *bp, struct tabby_played *played);
void bass_player_mark_sounding(struct bass_player *bp);

/* Channel bit masks; they take effect at the next render call */
void bass_player_mute(struct bass_player *bp, uint64_t mute, uint64_t solo);
/* Where events go (NULL for nowhere), and whether row events are posted */
void bass_player_set_events(struct bass_player *bp, tabby_event_ring *ring, int rows);

/* SPEC-edit 2.3 and 2.4: derives what an edit changes, swaps it in, and
 * frees what's left over. 0 or TABBY_SONG_ERR_NOMEM. */
struct tabby_song_change;
/* own: the song's patterns or orders changed; the bank's changes are for everyone on it */
int bass_player_edit_prepare(struct bass_player *bp, const struct tabby_song_change *change, int own);
void bass_player_leave(struct bass_player *bp, const struct tabby_song_change *change);
void bass_player_let_go(struct bass_player *bp, const struct tabby_let_go *g);
void bass_player_edit_commit(struct bass_player *bp, const struct tabby_song_change *change);
void bass_player_edit_finish(struct bass_player *bp);
/* The order count and rows of the song the prepared edit makes */
int bass_player_edit_orders(const struct bass_player *bp);
int bass_player_edit_rows(const struct bass_player *bp, int order);

/* Derives the instrument and sample records again from the sequence's
 * bindings, for the next note-on. Voices playing keep the records they
 * have; the records from before the previous rebind are freed, and voices
 * still on them stop. A TABBY_PLAYER_* code. */
int bass_player_rebind(struct bass_player *bp, const tabby_song_sequence *q);
void bass_player_assets(const struct bass_player *bp, struct tabby_player_assets *a);

/* the row of the last frame delivered */
void bass_player_position(const struct bass_player *bp, int *order, int *row, uint32_t *restarts);
int bass_player_ended(const struct bass_player *bp);
/* frames delivered since create or the last seek */
uint64_t bass_player_delivered(const struct bass_player *bp);
/* the order list as the player plays it */
const uint8_t *bass_player_orders(const struct bass_player *bp, int *count);

/* the gain law's numbers, for tests and the docs */
void bass_player_gain(const struct bass_player *bp, int *x, int *shift, int *multiplier);

#endif /* TABBY_PLAYER_BASS_H_ */
