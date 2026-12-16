/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The song model's private side: the asset structs, the byte reader, the
 * import context and what the importers share. Not installed. The dump tool
 * and the tests include it too. */

#ifndef TABBY_SONG_INTERNAL_H
#define TABBY_SONG_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "tabby/config.h"
#include "tabby/song.h"

/* ------------------------------------------------------------------------ */
/* Memory */

/* An allocator and the bytes charged to it so far */
struct tabby_song_mem {
	struct tabby_song_allocator a;
	size_t bytes;
};

void *tabby_song_mem_alloc(struct tabby_song_mem *m, size_t size);
/* alloc plus zero fill */
void *tabby_song_mem_zalloc(struct tabby_song_mem *m, size_t size);
void tabby_song_mem_free(struct tabby_song_mem *m, void *p, size_t size);

const struct tabby_song_allocator *tabby_song_libc_allocator(void);

/* ------------------------------------------------------------------------ */
/* The byte reader (SPEC-song section 4) */

struct tabby_rd {
	const uint8_t *d;
	uint64_t len;    /* L */
	uint64_t pos;    /* P */
	int end;         /* E, sticky */
	uint64_t wall;   /* W; 0 is no wall */
};

void tabby_rd_init(struct tabby_rd *r, const void *data, size_t len);
/* 0 on success, -1 (and nothing changes) when t < 0 or t > L */
int tabby_rd_seek(struct tabby_rd *r, int64_t t);
int tabby_rd_seek_rel(struct tabby_rd *r, int64_t offset);
int tabby_rd_seek_end(struct tabby_rd *r, int64_t offset);
/* Copies up to n bytes, zero-fills the rest of buf, and returns the count */
size_t tabby_rd_read(struct tabby_rd *r, void *buf, size_t n);
/* One byte, 0..255, or -1 when nothing was copied */
int tabby_rd_byte(struct tabby_rd *r);
/* Like read without moving; clears E */
size_t tabby_rd_peek(struct tabby_rd *r, void *buf, size_t n);
/* P + n <= L */
int tabby_rd_avail(const struct tabby_rd *r, uint64_t n);
void tabby_rd_set_limit(struct tabby_rd *r, int64_t n);
void tabby_rd_clear_limit(struct tabby_rd *r);
void tabby_rd_clear_limit_seek(struct tabby_rd *r);

/* Little-endian fields; short reads give the zero-filled value */
uint32_t tabby_rd_u16le(struct tabby_rd *r);
uint32_t tabby_rd_u32le(struct tabby_rd *r);

/* ------------------------------------------------------------------------ */
/* Assets */

struct tabby_edge_it {
	size_t bytes;    /* of the one block the four parts sit in */
	void *before;    /* one frame: frame 0, which the 16 frames before the data repeat */
	void *after;     /* one frame: frame length - 1, repeated by the 16 after */
	void *loop;      /* 64 frames, or NULL */
	void *sus;       /* 64 frames, or NULL */
};

struct tabby_edge_override {
	uint32_t frame;
	uint16_t channel;
	int16_t value;
};

struct tabby_edge_bass {
	struct tabby_edge_override *ov;
	uint32_t count;
};

/* Which edge records a bank has */
#define TABBY_EDGES_IT   0x1u
#define TABBY_EDGES_BASS 0x2u

struct tabby_song_bank {
	uint32_t refs;
	struct tabby_song_mem mem;
	int format, codepage;
	uint32_t count;
	struct tabby_song_sample *samples;   /* count records; sample n is samples[n - 1] */
	size_t *data_size;                    /* bytes of each sample's data */
	unsigned edges;                       /* TABBY_EDGES_* */
	struct tabby_edge_it *edge_it;        /* count records, or NULL */
	struct tabby_edge_bass *edge_bass;
};

struct tabby_song_instruments {
	uint32_t refs;
	struct tabby_song_mem mem;
	int format, codepage;
	uint32_t count;
	struct tabby_song_instrument **ins;   /* count pointers; NULL for absent */
	tabby_song_bank *bank;
};

struct tabby_song_pattern {
	int32_t rows;        /* -1 absent */
	uint32_t width;      /* channels stored per row, 0..64 */
	struct tabby_song_cell *cells;  /* rows * width, or NULL */
};

/* Importer warning counters, for the dump's [info] section */
enum {
	TABBY_WARN_IT_COPY_UNSET = 0,
	TABBY_WARN_LIMIT_IGNORED,
	TABBY_WARN_COUNT
};

struct tabby_song_sequence {
	uint32_t refs;
	struct tabby_song_mem mem;
	struct tabby_song_profile profile;
	struct tabby_song_settings settings;
	struct tabby_song_channel channels[TABBY_SONG_CHANNELS];
	uint8_t orders[256];
	uint32_t order_length;
	char *message;
	size_t message_len, message_size;
	uint8_t *facts;
	size_t facts_len;
	struct tabby_song_history_entry *history;
	uint32_t history_count;
	uint32_t pattern_slots;
	struct tabby_song_pattern *patterns;
	uint8_t macros[TABBY_SONG_MACROS * 32];
	uint32_t warnings[TABBY_WARN_COUNT];
	tabby_song_instruments *ins;
	tabby_song_bank *bank;
};

/* Defaults of SPEC-song 8.1 and 10.1 */
void tabby_song_sample_defaults(struct tabby_song_sample *s);
void tabby_song_instrument_defaults(struct tabby_song_instrument *ins);
void tabby_song_envelope_default(struct tabby_song_envelope *e, int which);
/* IT's default macro table (SPEC-song 11) */
void tabby_song_default_macros(uint8_t *macros);

/* Builds the edge records for the given TABBY_EDGES_* bit. 0 or NOMEM. */
int tabby_song_edges_make(tabby_song_bank *b, unsigned which);
const struct tabby_edge_it *tabby_song_edge_it(const tabby_song_bank *b, uint32_t n);
const struct tabby_edge_bass *tabby_song_edge_bass(const tabby_song_bank *b, uint32_t n);
int tabby_song_sample_has_edges(const struct tabby_song_sample *s);

/* Counting rules (SPEC-song 16) */
int tabby_song_sample_is_empty(const struct tabby_song_sample *s);
int tabby_song_instrument_is_empty(const struct tabby_song_instrument *ins);
/* Pattern p empty in its IT-rules form; for IT that's the stored cells */
int tabby_song_pattern_is_empty(const tabby_song_sequence *q, uint32_t p);
uint32_t tabby_song_pattern_count_rule(const tabby_song_sequence *q);
uint32_t tabby_song_sample_count_rule(const tabby_song_bank *b);
uint32_t tabby_song_instrument_count_rule(const tabby_song_instruments *s);

/* ------------------------------------------------------------------------ */
/* Text (SPEC-song 13) */

/* Converts up to n source bytes, stopping at a NUL, into UTF-8 in out (size
 * outsize, always NUL-terminated). Returns the UTF-8 length. With
 * message set, 0x0D and 0x0A become LF. */
size_t tabby_song_to_utf8(const uint8_t *src, size_t n, int codepage, int message, char *out,
	size_t outsize);
/* The code point a byte maps to */
uint32_t tabby_song_codepoint(uint8_t b, int codepage);

/* ------------------------------------------------------------------------ */
/* Imports */

struct tabby_import {
	struct tabby_rd rd;
	int ruleset;          /* TABBY_SONG_RULES_IT, _BASS20 or _BASS18 */
	int structure_only;
	int nomem;            /* sticky: an allocation failed */
	tabby_song_sequence *q;
	tabby_song_instruments *ins;
	tabby_song_bank *bank;
	struct tabby_song_mem scratch;
};

/* Importer results */
enum {
	TABBY_IMPORT_OK = 0,
	TABBY_IMPORT_NOT_MINE = 1,
	TABBY_IMPORT_FORMAT = 2,
	TABBY_IMPORT_NOMEM = 3,
};

/* Allocation helpers that set imp->nomem on failure */
void *tabby_import_alloc(struct tabby_import *imp, struct tabby_song_mem *m, size_t size);
/* Sets the bank's sample count, every record at its defaults */
int tabby_import_samples(struct tabby_import *imp, uint32_t count);
int tabby_import_instrument_slots(struct tabby_import *imp, uint32_t count);
struct tabby_song_instrument *tabby_import_instrument(struct tabby_import *imp, uint32_t n);
int tabby_import_pattern_slots(struct tabby_import *imp, uint32_t slots);
/* Allocates pattern p with rows rows and width channels per row, all empty */
struct tabby_song_cell *tabby_import_pattern(struct tabby_import *imp, uint32_t p, uint32_t rows,
	uint32_t width);
int tabby_import_message(struct tabby_import *imp, const uint8_t *src, size_t n, int codepage);

/* The shared sample reader (SPEC-song 8.5) */
enum { TABBY_SR_MONO = 0, TABBY_SR_STEREO_INTERLEAVED, TABBY_SR_STEREO_SPLIT };
enum {
	TABBY_SR_SIGNED = 0, TABBY_SR_UNSIGNED, TABBY_SR_DELTA, TABBY_SR_IT214, TABBY_SR_IT215,
};
struct tabby_sr_format {
	int bits;       /* 8 or 16 */
	int layout;     /* TABBY_SR_MONO, ... */
	int big_endian;
	int encoding;   /* TABBY_SR_SIGNED, ... */
};
/* Reads sample n's data at the reader's position. 0, or -1 when an
 * allocation failed. */
int tabby_import_sample_data(struct tabby_import *imp, uint32_t n, const struct tabby_sr_format *f);
/* The loop fix-up of SPEC-song 8.8 */
void tabby_song_loop_fixup(struct tabby_song_sample *s);
/* Gives sample n the one-point AdLib placeholder */
int tabby_import_adlib_placeholder(struct tabby_import *imp, uint32_t n);

int tabby_import_it(struct tabby_import *imp);

/* ------------------------------------------------------------------------ */
/* What the BASS player derives from an IT import (SPEC-load-it 11) */

/* BASS command kinds for the dump. These are libtabby's names: the BASS
 * player's own numbering comes with that player. */
enum {
	TABBY_BC_NONE = 0,
	TABBY_BC_VOLUME,          /* set volume */
	TABBY_BC_PAN,             /* set pan */
	TABBY_BC_VOLCOL_SLIDE,    /* volume-column slide, parameter 0..39 */
	TABBY_BC_PITCH_DOWN,
	TABBY_BC_PITCH_UP,
	TABBY_BC_TONE_PORTA,
	TABBY_BC_VIBRATO_DEPTH,
	TABBY_BC_VIBRATO,
	TABBY_BC_VOLUME_SLIDE,
	TABBY_BC_IT_LETTER,       /* an IT letter with its own meaning: + letter index */
};

#define TABBY_BASS_NOTE_OFF 0xFF
#define TABBY_BASS_NOTE_CUT 0xFE

struct tabby_bass_cell {
	uint8_t note;           /* 0 none, 1..120, TABBY_BASS_NOTE_* */
	uint8_t instrument;
	uint8_t count;
	uint16_t cmd[4];
	uint8_t param[4];
};

struct tabby_bass_sample {
	int64_t tune;           /* a finetune, or a C5 speed in Hz up to 2^32 - 1 */
	int relnote;
	int vol, pan, gvol;     /* pan -1 for none */
	int vibtype, sweep, depth, rate;
	int silent;
};

struct tabby_bass_envelope {
	unsigned flags;         /* TABBY_INS_ENV_* bits, and TABBY_INS_FILTER on the pitch envelope */
	int nodes;
	int loop_start, loop_end, sustain_start, sustain_end;
	uint16_t ticks[25];
	int32_t values[25];
};

struct tabby_bass_instrument {
	int present;
	uint8_t note_map[120];
	uint16_t sample_map[120];
	struct tabby_bass_envelope env[3];
	uint32_t fade;
	int gvol, pan, nna, dct, dca, pps, ppc, vswing, pswing, cutoff, reso;
};

/* Format flag bits. The BASS player's own bit values come with that player;
 * the dump prints these by name. */
#define TABBY_BF_IT          0x001u
#define TABBY_BF_NOT_XM      0x002u
#define TABBY_BF_LINEAR      0x004u
#define TABBY_BF_INSTRUMENTS 0x008u
#define TABBY_BF_GXX_SHARED  0x010u
#define TABBY_BF_IT_NEW_FX   0x020u
#define TABBY_BF_EXT_FILTER  0x040u
#define TABBY_BF_PLUGINS     0x080u
#define TABBY_BF_MODPLUG     0x100u

struct tabby_bass_song {
	struct tabby_song_mem *mem;
	unsigned flags;
	int level;
	int nch;                 /* gain channel count */
	int channels;            /* pattern channels */
	int speed, tempo, globalvol, separation, restart;
	int order_count;
	uint8_t orders[256];
	int chn_pan[64];         /* -1 surround */
	int chn_vol[64];
	uint8_t used[64], dropped[64], dropfx[64];
	int sfx_kind[16];        /* -1 none */
	int zxx_kind[128];       /* -1 none */
	int zxx_value[128];
	uint32_t pattern_count;
	uint32_t rows[240];
	struct tabby_bass_cell *cells[240];   /* rows * 64, or NULL */
	uint32_t sample_count;
	struct tabby_bass_sample *samples;
	uint32_t instrument_count;
	struct tabby_bass_instrument *instruments;
};

/* Derives into out (which keeps a pointer to mem for the free). 0 or
 * TABBY_SONG_ERR_NOMEM, with nothing left allocated on failure. */
int tabby_bass_derive_it(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	struct tabby_bass_song *out);
void tabby_bass_free(struct tabby_bass_song *bs);
/* The BASS IT finetune of a C5 speed (SPEC-load-it 11.5) */
int32_t tabby_bass_it_tune(uint32_t c5speed, int ruleset);
/* The BASS mixing level of a mixing volume (SPEC-load-it 11.1) */
int tabby_bass_level(int mixing_volume);
/* strtol(text, NULL, 16) on a macro slot's text, by the rule of SPEC-load-it 11.3 */
long tabby_bass_hex_number(const char *text);

#endif
