/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

#ifndef SCHISM_PLAYER_BASS_H_
#define SCHISM_PLAYER_BASS_H_

/* The BASS behaviour preset: a player that plays a loaded song the way the
 * BASS 2.0 library's module player does, with its own sequencer and mixer.
 * docs/bass-preset.md describes what it covers.
 *
 * The song comes from Schism's loaders. MO3 files loaded with LOAD_BASS
 * also keep what BASS reads from them that song_t has no room for (the
 * stored finetunes, the tracks' command lists, the header's flags and
 * mixing level) in a struct bass_song hung off song_t; for IT and S3M files
 * the player builds that from song_t itself. Pattern cells are converted
 * when the player reads a row, from wherever the format keeps them. */

#include "headers.h"

struct song;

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
	uint8_t instr;
	uint8_t ncmd;
	uint8_t cmd[BASS_CELL_CMDS][2];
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
};

struct bass_env {
	uint8_t flags;          /* BASS_ENV_* */
	uint8_t nodes;
	uint8_t sus_start, sus_end, loop_start, loop_end;
	uint16_t x[25];
	int16_t y[25];
};

enum {
	BASS_ENV_ON = 0x01,
	BASS_ENV_SUSTAIN = 0x02,
	BASS_ENV_LOOP = 0x04,
	BASS_ENV_FILTER = 0x10,
	BASS_ENV_CARRY = 0x20,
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

/* where a bass_song's pattern cells come from */
enum {
	BASS_PAT_CELLS,         /* patterns: cells stored as they play (XM, MOD) */
	BASS_PAT_MO3,           /* tracks: an MO3's tracks as the file stores them */
	BASS_PAT_CSF,           /* csf: song_t's patterns, converted a cell at a time (IT, S3M) */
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
	int source;             /* BASS_PAT_* */
	struct bass_cell **patterns; /* BASS_PAT_CELLS: rows * channels cells each, or NULL */
	/* BASS_PAT_MO3: track t is tracks[track_start[t]] up to track_start[t + 1];
	 * track_of[pattern * channels + channel] is the track a pattern plays
	 * on a channel, 0xFFFF for none */
	uint8_t *tracks;
	uint32_t *track_start;
	int ntracks;
	uint16_t *track_of;
	/* BASS_PAT_CSF */
	const struct song *csf;
	uint8_t chn_used[64];   /* channels the gain law counts; the others play nothing */
	uint8_t chn_drop[64];   /* notes, instruments and volumes dropped (IT muted, S3M AdLib or muted) */
	uint8_t chn_drop_fx[64];/* effects dropped too (1.x S3M) */
	int s3m, s3m_1x_first;  /* S3M; 1.x S3M: the first used channel, -1 for none */
	uint8_t s3m_chnset[32];
	int ninstruments;
	struct bass_instrument *instruments; /* 1-based, [0] unused */
	int nsamples;
	struct bass_sample_info *samples;    /* 1-based, [0] unused */
};

#define BASS_PAN_SURROUND (-1)

struct bass_song *bass_song_alloc(int npatterns, int ninstruments, int nsamples);
void bass_song_free(struct bass_song *bs);
int bass_song_alloc_pattern(struct bass_song *bs, int pattern, int rows, int channels);
/* room for an MO3's tracks (bytes in all) and its pattern-to-track table;
 * the loader fills them in */
int bass_song_alloc_tracks(struct bass_song *bs, size_t bytes, int ntracks);
/* adds one MO3 track command (note, instrument or effect) to a cell */
void bass_cell_add_mo3(struct bass_cell *c, const uint8_t cmd[2]);
/* the cell at a row and channel of a pattern, empty outside the pattern */
void bass_song_cell(const struct bass_song *bs, int pattern, int row, int channel, struct bass_cell *out);

/* IT and S3M songs: the bass_song built from song_t, plus the header fields
 * song_t doesn't keep, read from the file's own bytes. behaviour is the
 * player's BASS_B_* set; only BASS_B_S3M_1X matters here. NULL for other
 * formats or when out of memory. */
struct bass_song *bass_song_from_csf(struct song *csf, const void *data, size_t size, uint32_t behaviour);

/* the IT mixing volume (0..128) as a level of the gain law */
int bass_mixing_level(int mv);
/* an IT C5speed as the log finetune BASS keeps with linear slides */
int32_t bass_it_finetune(uint32_t c5speed);
/* the same as BASS 1.x works it out, with double constants */
int32_t bass_it_finetune_1x(uint32_t c5speed);

/* ------------------------------------------------------------------------ */
/* Behaviour flags. BASS20 is the set that BASS 2.0.0.20 to 2.3.0.1 play
 * with, BASS18 the one of BASS 1.8; other generations differ in some of
 * them. */

enum {
	/* playback flags, BASS's own load flags */
	BASS_B_RAMP = 0x0001,           /* BASS_MUSIC_RAMP */
	BASS_B_RAMPS = 0x0002,          /* BASS_MUSIC_RAMPS */
	BASS_B_NONINTER = 0x0004,       /* BASS_MUSIC_NONINTER */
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
	                                   2-frame IT samples silent */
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

/* Builds a player for a loaded song. Takes song->bass if the loader made
 * one (and leaves it there), or makes its own from song_t and the file's
 * bytes (data, size). Returns NULL when out of memory (*err -2) or when the
 * song's format isn't one the preset plays (*err -3). The player starts at
 * order 0, row 0. */
struct bass_player *bass_player_create(struct song *csf, uint32_t behaviour, unsigned rate, int *err,
	const void *data, size_t size);
void bass_player_destroy(struct bass_player *bp);

/* Changes the playback flags (the BASS_B_* bits that BASS_MusicPlayEx can
 * change). */
void bass_player_set_flags(struct bass_player *bp, uint32_t behaviour);
/* BASS_MusicSetAmplify: 0..100, larger values count as 100 */
void bass_player_set_amplify(struct bass_player *bp, int amp);

/* BASS_MusicPlayEx(order, row, reset TRUE): a full reset, then playback
 * from the start of the row. Returns 0, or -1 for a position outside the
 * song. */
int bass_player_play(struct bass_player *bp, int order, int row);

/* How many more times the song wraps at its end: -1 for ever (LOOP), 0 to
 * stop there. */
void bass_player_set_loops(struct bass_player *bp, int count);

/* One BASS_ChannelGetData call of frames frames at rate Hz: 16-bit or float
 * stereo. Returns the frames written, fewer at the end of the song. */
size_t bass_player_render(struct bass_player *bp, unsigned rate, void *out, size_t frames, int is_float);

/* the row of the last frame delivered */
void bass_player_position(const struct bass_player *bp, int *order, int *row);
int bass_player_ended(const struct bass_player *bp);

/* the gain law's numbers, for tests and the docs */
void bass_player_gain(const struct bass_player *bp, int *x, int *shift, int *multiplier);

#endif /* SCHISM_PLAYER_BASS_H_ */
