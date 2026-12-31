/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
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

/* Reads n bytes and drops them, leaving the reader as one read of n bytes
 * would */
void tabby_rd_skip(struct tabby_rd *rd, uint64_t n);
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
	uint32_t count, room;     /* there's memory for room of them */
};

/* Which edge records a bank has */
#define TABBY_EDGES_IT   0x1u
#define TABBY_EDGES_BASS 0x2u

struct tabby_song_link;

struct tabby_song_bank {
	uint32_t refs;
	struct tabby_song_mem mem;
	struct tabby_song_link *users;        /* the players and pools with voices on it */
	uint32_t bound;                       /* the sequences and instrument sets bound to it */
	int format, codepage;
	int structure_only;                   /* imported without sample data on purpose */
	struct tabby_edit *edit;              /* the edit open on it, or NULL */
	uint32_t count;
	uint32_t cap;                         /* records allocated; at least count */
	struct tabby_song_sample *samples;   /* count records; sample n is samples[n - 1] */
	/* bytes of each sample's own data. Borrowed points have 0, or with TABBY_CHECK_BORROWED
	 * their checksum. */
	size_t *data_size;
	void (*borrow_changed)(void *user, uint32_t number);   /* the host's, or NULL */
	void *borrow_user;
	uint32_t changes;                     /* counts what can change the checksums */
	unsigned edges;                       /* TABBY_EDGES_* */
	struct tabby_edge_it *edge_it;        /* count records, or NULL */
	struct tabby_edge_bass *edge_bass;
	tabby_song_bank *next_dead;           /* on a preview pool's list of what it frees next */
};

struct tabby_song_instruments {
	uint32_t refs;
	struct tabby_song_mem mem;
	struct tabby_song_link *users;        /* as in the bank */
	uint32_t bound;                       /* the sequences bound to it */
	uint32_t grown;                       /* the count once edits raised it, or 0 */
	int format, codepage;
	struct tabby_edit *edit;              /* the edit open on it, or NULL */
	uint32_t count;
	/* MO3: count 826-byte records, then each instrument's UTF-8 name and
	 * file name (TABBY_SONG_TEXT_MAX bytes each), or NULL */
	uint8_t *mo3_records;
	struct tabby_song_instrument **ins;   /* count pointers; NULL for absent */
	tabby_song_bank *bank;
	tabby_song_instruments *next_dead;    /* as in the bank */
};

struct tabby_song_pattern {
	int32_t rows;        /* -1 absent */
	uint32_t width;      /* channels stored per row, 0..64 */
	struct tabby_song_cell *cells;  /* rows * width, or NULL */
	uint8_t form;        /* TABBY_FORM_* */
	uint8_t edited;      /* made by an edit: always a grid, even in an MO3 song */
	uint64_t written;    /* IT: the channels with an instrument or effect byte in the file, even a 0 */
	uint16_t file_rows;  /* MO3: the rows the file gives it, 0 for a pattern it doesn't have */
	uint64_t own_ends;   /* MO3: the channels that end at their last filled cell, and not where the
	                        file's track does, since they have other cells */
};

/* MO3's tracks form (SPEC-song 7.5, SPEC-load-mo3 5.1), in one block:
 * the track starts, the track number of each (pattern, channel), then the
 * track bytes as the file has them */
struct tabby_mo3_tracks {
	void *block;
	size_t block_bytes;
	uint32_t count;       /* tracks */
	uint32_t *start;      /* count + 1 offsets into data */
	uint16_t *map;        /* slots * width track numbers */
	uint32_t slots;       /* the patterns the file has room for; edits can add more */
	uint32_t width;       /* channels kept per pattern, min(channels, 64) */
	uint8_t *data;
};

/* Bytes per instrument in mo3_records */
#define TABBY_MO3_INS_BYTES (TABBY_SONG_MO3_INSTRUMENT_RECORD + 2 * TABBY_SONG_TEXT_MAX)
/* Instrument n's stored name and file name from an MO3 file, or NULL */
const char *tabby_mo3_instrument_name(const tabby_song_instruments *s, uint32_t n, int file);

/* The longest format facts: OKT's four channel flags and 255 mode words */
#define TABBY_FACTS_MAX 514

/* Importer warning counters, for the dump's [info] section */
enum {
	TABBY_WARN_IT_COPY_UNSET = 0,
	TABBY_WARN_LIMIT_IGNORED,
	TABBY_WARN_S3M_DOUBLE_ENTRY,
	TABBY_WARN_S3M_TRUNCATED,   /* patterns cut short by the end of the file */
	TABBY_WARN_MO3_CELL_OVERFLOW,  /* track commands past an entry's fourth slot */
	TABBY_WARN_MO3_SILENCED,       /* samples left silent */
	TABBY_WARN_MO3_ORDERS,         /* order entries past 256 */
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
	int orders_form;                         /* TABBY_FORM_* */
	char *message;
	size_t message_len, message_size;
	uint8_t facts[TABBY_FACTS_MAX];
	size_t facts_len;
	struct tabby_song_history_entry *history;
	uint32_t history_count;
	/* Format facts the BASS player tests that aren't part of the facts run
	 * the dump prints: the file's length, and for MOD the song length byte
	 * at 950 (0 when the file is shorter) */
	uint64_t file_length;
	uint8_t mod_byte950;
	/* MTM: how many rows of its patterns play under the IT rules, 0..64. The
	 * patterns themselves have at least 32. */
	uint8_t mtm_rows;
	/* MO3: 1 when an edit gave the song the other kind of pitch slides than the file's, which
	 * its samples' tuning words are for */
	uint8_t mo3_slides_turned;
	/* MO3 made from an IT or S3M: 1 when its samples' tuning words are in Hz, and 0 when they're steps */
	uint8_t mo3_words_hz;
	/* S3M and MTM: the channels without a cell in the file, which an edit can add under the
	 * BASS rules (SPEC-edit 8.2) */
	uint64_t empty_channels;
	uint32_t pattern_slots;
	struct tabby_song_pattern *patterns;
	struct tabby_mo3_tracks tracks;   /* MO3; block NULL otherwise */
	uint8_t macros[TABBY_SONG_MACROS * 32];
	uint32_t warnings[TABBY_WARN_COUNT];
	struct tabby_song_omission *omitted;     /* room for omitted_cap */
	uint32_t omitted_count, omitted_cap;
	tabby_song_instruments *ins;
	tabby_song_bank *bank;
	struct tabby_edit *edit;                 /* the edit open on it, or NULL */
	struct tabby_song_link *users;           /* the players on it */
};

/* What an edit does to one sample of a bank */
enum {
	TABBY_EDIT_CHANGED = 0x01,        /* anything a player reads; the rest says what */
	TABBY_EDIT_DATA = 0x02,           /* the waveform */
	TABBY_EDIT_LOOPS = 0x04,
	TABBY_EDIT_GLOBAL_VOLUME = 0x08,
	TABBY_EDIT_STOP = 0x10,           /* voices on it stop */
	TABBY_EDIT_LENT = 0x20,           /* the host lent the waveform. It can still change it after
	                                     prepare, so only the commit reads it. */
};

/* What an edit does to a bank. was and now have the bank's records before and after,
 * from prepare to the end of the edit; nothing else in them counts. */
struct tabby_bank_change {
	tabby_song_bank *bank;
	struct tabby_song_bank was, now;
	const uint8_t *what;      /* TABBY_EDIT_* for each record of now */
	/* the number each old sample has now, 0 for one that has gone; NULL when none moved */
	const uint32_t *moved;
	const uint32_t *from;     /* the other way, for from_count new ones */
	uint32_t from_count;
	int renumbered;           /* the sequence's cells and the instruments' maps were given the new
	                             numbers too */
};
/* The number old sample n has now. Numbers past the old count stay what they are. */
static inline uint32_t tabby_moved(const uint32_t *moved, uint32_t count, uint32_t n)
{
	return moved && n >= 1 && n <= count ? moved[n - 1] : n;
}
static inline uint32_t tabby_new_number(const struct tabby_bank_change *c, uint32_t n)
{
	return tabby_moved(c->moved, c->was.count, n);
}
/* The number new sample n had, or 0 for a new one */
static inline uint32_t tabby_old_number(const struct tabby_bank_change *c, uint32_t n)
{
	if (c->moved)
		return n <= c->from_count ? c->from[n - 1] : 0;
	return n <= c->was.count ? n : 0;
}

/* What tabby_song_bank_let_go() tells the bank's users, while the points are still there */
struct tabby_let_go {
	const tabby_song_bank *bank;
	uint32_t n;               /* the sample, or 0 for all of them */
	int stop;                 /* the voices on it stop now */
	/* an edit of the bank that's prepared and not committed, or NULL */
	const struct tabby_bank_change *edit;
};
/* Whether old sample n's borrowed points go */
static inline int tabby_lets_go(const struct tabby_let_go *g, uint32_t n)
{
	return n >= 1 && (!g->n || g->n == n) && tabby_song_bank_ownership(g->bank, n) == TABBY_POINTS_BORROWED;
}
/* The same for sample n of the edit's new table. One the edit gives a waveform has nothing to lose. */
static inline int tabby_edit_lets_go(const struct tabby_let_go *g, uint32_t n)
{
	return !(g->edit->what[n - 1] & TABBY_EDIT_DATA) && tabby_lets_go(g, tabby_old_number(g->edit, n));
}

/* The same for an instrument set */
struct tabby_set_change {
	tabby_song_instruments *insset;
	struct tabby_song_instruments was, now;
	const uint32_t *moved;    /* as in tabby_bank_change */
	int renumbered;
	const uint8_t *origin;    /* TABBY_INSTRUMENT_* of each new record, or NULL with none */
};
static inline uint32_t tabby_new_instrument(const struct tabby_set_change *c, uint32_t n)
{
	return tabby_moved(c->moved, c->was.count, n);
}
/* Whether voices on what was instrument n have none now */
static inline int tabby_instrument_gone(const struct tabby_set_change *c, uint32_t n)
{
	const uint32_t to = tabby_new_instrument(c, n);

	if (n < 1 || n > c->was.count)
		return 0;
	return !to || (c->was.ins[n - 1] && (to > c->now.count || !c->now.ins[to - 1]));
}
/* What in an instrument isn't what the file had, so that the stored form of it doesn't
 * count: the sample map, the fadeout, and envelope e with TABBY_EDITED_ENVELOPE << e.
 * FIELDS is for anything a host changed, where a renumbered map alone leaves an MO3's
 * record good. */
enum { TABBY_EDITED_MAP = 1, TABBY_EDITED_FADEOUT = 2, TABBY_EDITED_FIELDS = 4, TABBY_EDITED_ENVELOPE = 8 };

/* Whether the edit stops the notes on what was sample n: it had a waveform, and that has gone
 * or is to stop them. */
int tabby_sample_stops(const struct tabby_bank_change *c, uint32_t n);

/* What becomes of a voice that played frame of what was sample n: 1 when it goes on. It stops when
 * the sample or its waveform has gone, or is replaced by one that's shorter and has no
 * loop for it, or when the host asked for that. released: past its sustain loop. */
int tabby_voice_goes_on(const struct tabby_bank_change *c, uint32_t n, int64_t frame, int released);

/* What an edit replaces, for the players that have to follow it. old is the
 * sequence as it still is, now what the commit makes of it. */
/* What an edit does to a song's settings, channels and macros */
struct tabby_settings_change {
	struct tabby_song_settings was, now;
	struct tabby_song_channel channels_were[TABBY_SONG_CHANNELS], channels[TABBY_SONG_CHANNELS];
	int macros;               /* they changed */
	int changed;              /* anything a player reads did */
};

struct tabby_song_change {
	const tabby_song_sequence *old, *now;
	const uint8_t *changed;   /* bit n: pattern n is new; for the patterns players can reach */
	int patterns;             /* any pattern was staged */
	int orders;               /* the order list was staged */
	int position;             /* TABBY_KEEP_ORDER_NUMBER or TABBY_FOLLOW_MUSIC */
	const struct tabby_bank_change *bank;   /* or NULL when no sample changes */
	const struct tabby_set_change *set;     /* or NULL when no instrument does */
	const struct tabby_settings_change *settings;   /* or NULL when nothing players read does */
};

/* A player or a preview pool, for the edits of what it plays */
struct tabby_song_user {
	/* Derives everything the change touches, without the lock and without
	 * touching playback. 0 or TABBY_SONG_ERR_NOMEM with nothing left. */
	int (*prepare)(struct tabby_song_user *u, const struct tabby_song_change *change);
	/* Under the lock, in the commit, while the assets are still as they were: stops the
	 * voices that can't go on */
	void (*leave)(struct tabby_song_user *u, const struct tabby_song_change *change);
	/* Swaps it in, under the lock; can't fail and doesn't allocate */
	void (*commit)(struct tabby_song_user *u, const struct tabby_song_change *change);
	/* Under the lock: forgets the points that go, in what prepare made too, and stops voices
	 * if asked. Can come more than once for one call. */
	void (*let_go)(struct tabby_song_user *u, const struct tabby_let_go *g);
	/* Frees what prepare made, or after a commit what it replaced */
	void (*finish)(struct tabby_song_user *u);
	/* while an edit goes over the users of its three assets, which can be there more
	 * than once: the next one, and whether this one is on the list already */
	struct tabby_song_user *chain;
	int listed;
};
/* An asset a user has voices on, or for a sequence plays. The control thread keeps the
 * lists; render never looks at them. */
struct tabby_song_link {
	struct tabby_song_link *next;
	struct tabby_song_link **list;    /* the list it's on, or NULL */
	struct tabby_song_user *user;
};
void tabby_song_link_add(struct tabby_song_link **list, struct tabby_song_link *l, struct tabby_song_user *u);
void tabby_song_link_remove(struct tabby_song_link *l);
/* 1 when an edit is open on the sequence or anything it's bound to */
int tabby_song_edit_open(const tabby_song_sequence *q);

/* The pattern numbers a song's format allows: below this */
uint32_t tabby_song_pattern_limit(const tabby_song_sequence *q);
/* Whether a cell holds only what its form, in a song of the format, can say.
 * made_from counts for an MO3 only: its highest note depends on it. */
int tabby_song_cell_ok(const struct tabby_song_cell *c, int format, int made_from, int form);

/* Patterns an edit can reach, for the changed sets: bit n is pattern n */
#define TABBY_CHANGED_BYTES (65536 / 8)
static inline int tabby_changed(const uint8_t *set, uint32_t p)
{
	return p < 65536 && ((set[p >> 3] >> (p & 7)) & 1);
}

/* 1 for a TABBY_SONG_RULES_* value this build has */
int tabby_song_ruleset_built(int ruleset);

/* Bytes in a frame of a sample's points */
static inline size_t tabby_song_frame_bytes(const struct tabby_song_sample *s)
{
	return (size_t)1 << (((s->flags & TABBY_SAMPLE_16BIT) != 0) + ((s->flags & TABBY_SAMPLE_STEREO) != 0));
}

#if TABBY_CHECK_BORROWED
/* Where a player or a pool is in checking borrowed points. It reads a part per render call and
 * writes nothing to the bank, which other threads' players can be reading too. */
struct tabby_points_check {
	const tabby_song_bank *bank;
	uint32_t n, changes;
	size_t at;                /* bytes of the sample's points */
	uint64_t sum;
	int turn;                 /* the owner's: which bank or record is next */
};
#define TABBY_CHECK_SLICE 65536   /* bytes per render call */
size_t tabby_points_sum(const struct tabby_song_sample *s);
/* Goes on with sample n for at most *left bytes and takes what it read off that. Returns 1
 * when the sample is done, which one that borrows nothing is at once. */
int tabby_points_step(struct tabby_points_check *k, const tabby_song_bank *b, uint32_t n, size_t *left);
/* Checks sample n's points, or everyone's with n 0 */
void tabby_points_check(const tabby_song_bank *b, uint32_t n);
#endif

/* Defaults of SPEC-song 8.1 and 10.1 */
void tabby_song_sample_defaults(struct tabby_song_sample *s);
void tabby_song_instrument_defaults(struct tabby_song_instrument *ins);
void tabby_song_envelope_default(struct tabby_song_envelope *e, int which);
/* IT's default macro table (SPEC-song 11) */
void tabby_song_default_macros(uint8_t *macros);

/* Builds the edge records for the given TABBY_EDGES_* bit. 0 or NOMEM. */
int tabby_song_edges_make(tabby_song_bank *b, unsigned which);
/* The same values for one sample, into memory the caller has: a block of at
 * most TABBY_EDGE_IT_BYTES, and a list of at most TABBY_EDGE_BASS_MAX. A
 * sample without edges (tabby_song_sample_has_edges) gives none. */
#define TABBY_EDGE_IT_BYTES (130 * 4)
#define TABBY_EDGE_BASS_MAX 128
size_t tabby_song_edge_it_size(const struct tabby_song_sample *s);
void tabby_song_edge_it_fill(const struct tabby_song_sample *s, struct tabby_edge_it *e, void *block);
uint32_t tabby_song_edge_bass_list(const struct tabby_song_sample *s, struct tabby_edge_override *ov);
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
/* A line of a message stored in fields of n bytes: the bytes up to the first
 * NUL without the spaces, tabs and line breaks at their end, then a line
 * feed. out has room for n + 1 bytes. Returns how many it wrote. */
size_t tabby_song_message_line(const uint8_t *src, size_t n, uint8_t *out);
/* The blank-name test of SPEC-song 16 on a name field of n bytes: 1 when
 * its first 25 (or all, if it's shorter) are NULs and spaces */
uint8_t tabby_song_name_blank(const uint8_t *name, size_t n);
/* The code point a byte maps to */
uint32_t tabby_song_codepoint(uint8_t b, int codepage);

/* ------------------------------------------------------------------------ */
/* Imports */

struct tabby_import {
	struct tabby_rd rd;
	int ruleset;          /* TABBY_SONG_RULES_IT, _BASS20 or _BASS18 */
	int structure_only;
	int cut_samples;      /* keep what's there of sample data the file cuts short */
	int samples_cut;      /* and there was such a sample */
	int clamp_adpcm;      /* ModPlug ADPCM stays in the 8-bit range instead of wrapping */
	int adpcm_clamped;    /* and there was a sample that left it */
	int nomem;            /* sticky: an allocation failed that ends the import */
	int partial;          /* TABBY_SONG_OOM_PARTIAL */
	int (*borrow)(void *user, struct tabby_song_points *p);   /* the host's, or NULL */
	void *borrow_user;
	int other_points;     /* IT: BASS reads the current sample's record as other points than the IT rules do */
	uint32_t moved_from;  /* MOD: the first sample whose data BASS looks for somewhere else, or 0 */
	tabby_song_sequence *q;
	tabby_song_instruments *ins;
	tabby_song_bank *bank;
	struct tabby_song_mem scratch;
};

/* An IT instrument's NNA, DCT and DCA as BASS has them: an NNA past the last one cuts, and a DCT
 * or DCA past the last one leaves no duplicate check (SPEC-load-it 11.6, SPEC-load-mo3 10.4) */
void tabby_bass_note_actions(unsigned stored_nna, unsigned stored_dct, unsigned stored_dca, uint8_t *nna,
	uint8_t *dct, uint8_t *dca);

/* Importer results */
enum {
	TABBY_IMPORT_OK = 0,
	TABBY_IMPORT_NOT_MINE = 1,
	TABBY_IMPORT_FORMAT = 2,
	TABBY_IMPORT_NOMEM = 3,
};

/* Frees every edge record of the bank (for tests that change sample data) */
void tabby_song_bank_drop_edges(tabby_song_bank *b);

/* Allocation helpers that set imp->nomem on failure */
void *tabby_import_alloc(struct tabby_import *imp, struct tabby_song_mem *m, size_t size);
/* For something a partial import can leave out: zero-filled memory, or NULL
 * without touching imp->nomem. The caller then calls tabby_import_omit. */
void *tabby_import_try_alloc(struct tabby_song_mem *m, size_t size);
/* Records that kind/index didn't fit. In fail mode this sets imp->nomem and
 * returns -1; in partial mode it lists the omission and returns 0. */
int tabby_import_omit(struct tabby_import *imp, int kind, uint32_t index, size_t bytes);
/* Room in the omission list for n entries, allocated only in partial mode.
 * Essential: -1 and imp->nomem when it fails. */
int tabby_import_reserve_omissions(struct tabby_import *imp, uint32_t n);
/* Sets the bank's sample count, every record at its defaults */
int tabby_import_samples(struct tabby_import *imp, uint32_t count);
int tabby_import_instrument_slots(struct tabby_import *imp, uint32_t count);
struct tabby_song_instrument *tabby_import_instrument(struct tabby_import *imp, uint32_t n);
/* The note for a byte that a format uses as Schism numbers notes: 1 to 120, 254 a cut,
 * 255 a key off, and a fade for the others */
uint16_t tabby_import_raw_note(int b);
int tabby_import_pattern_slots(struct tabby_import *imp, uint32_t slots);
/* Allocates pattern p with rows rows and width channels per row, all empty.
 * NULL with no cells when rows or width is 0, or when the cells didn't fit
 * (then the pattern keeps its row count and the omission is recorded; check
 * imp->nomem). */
struct tabby_song_cell *tabby_import_pattern(struct tabby_import *imp, uint32_t p, uint32_t rows,
	uint32_t width);
/* -1 only when the import has to stop (imp->nomem) */
int tabby_import_message(struct tabby_import *imp, const uint8_t *src, size_t n, int codepage);
/* A CP437 message at the reader's position, n bytes in lines of width bytes,
 * at most 132. It ends before a line that could make it 8000 bytes, by the
 * line's width before anything is cut from it, and the reader moves past the
 * rest. Returns as tabby_import_message does. */
int tabby_import_message_lines(struct tabby_import *imp, uint32_t n, uint32_t width);

/* Channels 0..count - 1 on the left and right in turn, the rest muted */
void tabby_import_alternate_pans(tabby_song_sequence *q, int count);

/* For a format without header fields of its own for them: the raw speed,
 * tempo, global volume and mixing volume repeat the stored ones
 * (SPEC-song 7.1) */
void tabby_import_repeat_raw(tabby_song_sequence *q);

/* The settings that an IT, S3M, XM, or MO3 header's raw fields stand for: speed, tempo, global
 * volume, and the rest that has a raw field, as far as the format stores it. made_from is an MO3's. */
void tabby_song_header_values(struct tabby_song_settings *st, int format, int made_from);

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
 * allocation failed. When the file ends inside the data, the sample is all
 * zeros and the reader stays, or with imp->cut_samples the bytes that are
 * there are read and zeros follow them. */
int tabby_import_sample_data(struct tabby_import *imp, uint32_t n, const struct tabby_sr_format *f);
/* Asks the host for sample n's points, with the length and format the record has.
 * 1 when the record has them now. With estimate or differs the record's length and
 * format become what the host said. */
int tabby_import_borrow(struct tabby_import *imp, uint32_t n, int estimate, int differs);
/* For BASS's rule about data the end of the file cuts short (SPEC-load-mod
 * 7.1), called at the start of a sample's bytes of data. With
 * imp->cut_samples it notes a sample that isn't all there in
 * imp->samples_cut, and one with no data at all gets length 0. */
void tabby_import_sample_cut_off(struct tabby_import *imp, struct tabby_song_sample *s, uint64_t bytes);
/* Moves past a sample's data in a structure-only import. When the data isn't
 * all there the reader stays, or goes to the end with imp->cut_samples. */
void tabby_import_sample_pass(struct tabby_import *imp, int64_t bytes);
/* The same for ModPlug ADPCM after its tag, which also sets
 * imp->adpcm_clamped as reading the data would */
void tabby_import_adpcm_pass(struct tabby_import *imp, uint32_t frames);
/* The loop fix-up of SPEC-song 8.8 */
void tabby_song_loop_fixup(struct tabby_song_sample *s);
/* Gives sample n the one-point AdLib placeholder */
int tabby_import_adlib_placeholder(struct tabby_import *imp, uint32_t n);

int tabby_import_669(struct tabby_import *imp);
int tabby_import_it(struct tabby_import *imp);
int tabby_import_xm(struct tabby_import *imp);
int tabby_import_s3m(struct tabby_import *imp);
int tabby_import_mod(struct tabby_import *imp);     /* tagged */
int tabby_import_mod15(struct tabby_import *imp);   /* untagged allowed */
/* 1 when the importer would claim the file: its header reads in full and
 * passes the format's tests. Detection asks before allocating anything. */
int tabby_probe_669(const void *data, size_t size);
int tabby_probe_it(const void *data, size_t size);
int tabby_probe_xm(const void *data, size_t size);
int tabby_probe_s3m(const void *data, size_t size);
int tabby_probe_mod(const void *data, size_t size);
int tabby_probe_mod15(const void *data, size_t size);
int tabby_import_far(struct tabby_import *imp);
int tabby_probe_far(const void *data, size_t size);
int tabby_import_mdl(struct tabby_import *imp);
int tabby_probe_mdl(const void *data, size_t size);
int tabby_import_psm(struct tabby_import *imp);
int tabby_probe_psm(const void *data, size_t size);
int tabby_import_psm16(struct tabby_import *imp);
int tabby_probe_psm16(const void *data, size_t size);
int tabby_import_okt(struct tabby_import *imp);
int tabby_probe_okt(const void *data, size_t size);
int tabby_import_ult(struct tabby_import *imp);
int tabby_probe_ult(const void *data, size_t size);
int tabby_import_stm(struct tabby_import *imp);
int tabby_probe_stm(const void *data, size_t size);
/* The tempo in BPM of a Scream Tracker 2 tempo byte (SPEC-load-stm 2.1) */
int tabby_stm_tempo(unsigned t);
int tabby_import_mtm(struct tabby_import *imp);
int tabby_probe_mtm(const void *data, size_t size);
int tabby_import_mo3(struct tabby_import *imp);
int tabby_probe_mo3(const void *data, size_t size);
/* How far a MOD, XM or S3M pattern's notes sit above the MO3 track's */
int tabby_mo3_note_shift(int made_from);
/* How many of the track's note values are notes in a cell: 120, or 177 in an MO3 made from a MOD
 * or MTM. The rest up to 253 are ignored notes. */
int tabby_mo3_note_count(int made_from);
/* A stored MO3 cell back as track commands, (number, value) pairs: at most
 * 6. Returns how many. */
unsigned tabby_mo3_commands(const struct tabby_song_cell *c, int made_from, uint8_t cmds[12]);
/* The cell accessor's view of an MO3 entry (SPEC-load-mo3 5.3) */
void tabby_mo3_cell(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	struct tabby_song_cell *out);
/* The track entry covering (p, row, ch): 1 with its commands, or 0 when no
 * entry covers the row. *declared is the entry's command count, *whole the
 * commands the track holds in full (fewer when it's cut short). */
int tabby_mo3_entry(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch,
	const uint8_t **cmds, unsigned *declared, unsigned *whole);
/* Whether the file's track for a channel of a pattern has ended before a row, in an
 * edited pattern too */
int tabby_mo3_track_ended(const tabby_song_sequence *q, uint32_t p, uint32_t row, uint32_t ch);
/* XM's envelope fix-ups (SPEC-load-xm 5.3) and auto-vibrato conversion
 * (5.2), shared with MO3 files made from XM */
void tabby_xm_fix_envelopes(struct tabby_song_instrument *ins);
void tabby_xm_autovib(const uint8_t raw[4], int vib[4]);
/* BASS's channel count for a MOD tag, 0 for one it doesn't accept */
uint32_t tabby_mod_bass_tag(const uint8_t *tag);
/* The C5 speed of a MOD sample's finetune byte, by the usual rule or the alternative one */
uint32_t tabby_mod_c5speed(uint8_t fine, int alt);
/* The C5 speed of an MO3 sample's tuning word and transpose. words_hz is the sequence's
 * mo3_words_hz. */
uint32_t tabby_mo3_c5speed(int made_from, int words_hz, uint32_t word, int8_t transpose);

/* And of an XM sample's relative note and finetune, in 128ths of a semitone together */
uint32_t tabby_xm_c5speed(int steps);
/* SPEC-load-mod 7: 1 when BASS's walk succeeds, from the file length, the
 * tag at 1080 and the song length byte at 950 */
int tabby_mod_bass_walk_ok(uint64_t file_length, const uint8_t *tag, unsigned byte950);

/* ModPlug ADPCM (SPEC-load-mod 5.4) is a sample reader encoding too */
#define TABBY_SR_ADPCM 5
/* Digitrakker's packed points, one method for each width */
#define TABBY_SR_MDL 7
/* OKT's 7-bit points, a byte each, are doubled and clamped */
#define TABBY_SR_7BIT 6

/* ------------------------------------------------------------------------ */
/* The IT-rules form (SPEC-song 14.1) */

/* Volume-column types: IT's, numbered as TABBY_CMD_IT_VOLUME..VIBRATO_DEPTH,
 * and three from XM IT has no letter for */
enum {
	TABBY_ITR_VOL_NONE = 0,
	TABBY_ITR_VOL_VOLUME = TABBY_CMD_IT_VOLUME,
	TABBY_ITR_VOL_PAN = TABBY_CMD_IT_PAN,
	TABBY_ITR_VOL_FINE_UP = TABBY_CMD_IT_FINE_VOLUME_UP,
	TABBY_ITR_VOL_FINE_DOWN = TABBY_CMD_IT_FINE_VOLUME_DOWN,
	TABBY_ITR_VOL_SLIDE_UP = TABBY_CMD_IT_VOLUME_SLIDE_UP,
	TABBY_ITR_VOL_SLIDE_DOWN = TABBY_CMD_IT_VOLUME_SLIDE_DOWN,
	TABBY_ITR_VOL_PITCH_DOWN = TABBY_CMD_IT_PITCH_DOWN,
	TABBY_ITR_VOL_PITCH_UP = TABBY_CMD_IT_PITCH_UP,
	TABBY_ITR_VOL_TONE_PORTAMENTO = TABBY_CMD_IT_TONE_PORTAMENTO,
	TABBY_ITR_VOL_VIBRATO_DEPTH = TABBY_CMD_IT_VIBRATO_DEPTH,
	TABBY_ITR_VOL_VIBRATO_SPEED,
	TABBY_ITR_VOL_PAN_SLIDE_LEFT,
	TABBY_ITR_VOL_PAN_SLIDE_RIGHT,
};

/* Effect types: the IT letters and the IT-rules types IT has no letter for */
enum {
	TABBY_ITR_FX_NONE = 0,
	TABBY_ITR_FX_A = 1,
	TABBY_ITR_FX_Z = 26,
	TABBY_ITR_FX_SET_VOLUME,
	TABBY_ITR_FX_KEY_OFF,
	TABBY_ITR_FX_ENV_POS,
	TABBY_ITR_FX_NOTE_SLIDE_UP,
	TABBY_ITR_FX_NOTE_SLIDE_DOWN,
	TABBY_ITR_FX_NOOP,
};

struct tabby_itr_cell {
	uint16_t note, instrument;
	uint8_t vt, vp, ft, fp;
};

struct tabby_itr_pattern {
	int32_t rows;          /* -1 absent */
	uint32_t width;
	struct tabby_itr_cell *cells;
};

struct tabby_itr_song {
	struct tabby_song_mem *mem;
	uint8_t orders[256];
	struct tabby_itr_pattern pat[240];
	int dropped;           /* XM commands the conversion dropped */
	/* MO3 (SPEC-load-mo3 8): effects and volume commands with no form in the
	 * sub-format, notes past B-9, patterns past 239 */
	unsigned long mo3_effects, mo3_volfx, mo3_notes, mo3_patterns;
	/* the restart rewrite (SPEC-song 14.3): the pattern it put the jump in,
	 * or -1, and when that's a copy the pattern it copied, or -1; the order
	 * that plays it */
	int jump_pattern, copy_of, final_order;
};

/* Derives the IT-rules form, restart rewrite included. 0 or
 * TABBY_SONG_ERR_NOMEM, with nothing left allocated on failure. */
int tabby_itr_derive(const tabby_song_sequence *q, struct tabby_song_mem *mem, struct tabby_itr_song *s);
void tabby_itr_free(struct tabby_itr_song *s);
/* The form of the changed sequence now, from the one derived before the
 * change. Patterns the change doesn't touch are shared: made has bit n set
 * where s owns pattern n's cells. 0 or TABBY_SONG_ERR_NOMEM. */
int tabby_itr_update(const struct tabby_itr_song *old, const tabby_song_sequence *now, const uint8_t *changed,
	struct tabby_song_mem *mem, struct tabby_itr_song *s, uint8_t made[30]);
/* Frees the patterns of s that own has a bit for */
void tabby_itr_free_patterns(struct tabby_itr_song *s, const uint8_t own[30]);
/* One pattern alone, without the restart rewrite */
int tabby_itr_derive_pattern(const tabby_song_sequence *q, uint32_t p, struct tabby_song_mem *mem,
	struct tabby_itr_pattern *out);
void tabby_itr_free_pattern(struct tabby_song_mem *mem, struct tabby_itr_pattern *pat);
/* The same for stored, as if it were pattern p of the sequence */
int tabby_itr_derive_stored(const tabby_song_sequence *q, uint32_t p, const struct tabby_song_pattern *stored,
	struct tabby_song_mem *mem, struct tabby_itr_pattern *out);
/* One source-form cell on its own, in any format but 669 and STM */
void tabby_itr_source_cell(const tabby_song_sequence *q, const struct tabby_song_cell *in, uint32_t channel,
	struct tabby_itr_cell *out);
/* The row of an MTM's pattern p, with so many rows, that gets a break for being
 * the last one that counts; -1 for none */
int tabby_itr_mtm_break_row(const tabby_song_sequence *q, uint32_t p, uint32_t rows);
/* An IT-rules cell as a stored one in the IT form. Commands IT has no
 * letter for take the types of tabby/song.h that mean the same. */
void tabby_itr_to_cell(const struct tabby_itr_cell *in, struct tabby_song_cell *out);
int tabby_itr_cell_empty(const struct tabby_itr_cell *c);
/* A cell in the IT form as the IT rules read it */
void tabby_itr_it_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out);
/* The counts of SPEC-song 15 and 16 that read the cells and orders */
void tabby_itr_counts(const struct tabby_itr_song *s, struct tabby_song_counts *out);
/* One stored XM cell in IT-rules form (SPEC-load-xm 10.2); *dropped counts
 * a command that didn't fit */
void tabby_itr_xm_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out, int *dropped);
/* An S3M cell's IT-rules form (SPEC-load-s3m 6.1); setting is the channel's
 * setting byte, gus the sample headers' GUS address word */
void tabby_itr_s3m_cell(const struct tabby_song_cell *in, int setting, unsigned gus,
	struct tabby_itr_cell *out);
/* A MOD period's IT-rules note (SPEC-load-mod 6.3) */
uint16_t tabby_mod_it_note(uint32_t period);
void tabby_itr_mod_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out);
/* The S3M GUS address word from the format facts */
unsigned tabby_s3m_gus(const tabby_song_sequence *q);
/* The dump's mnemonics for the IT-rules types, or NULL */
const char *tabby_itr_volume_name(int vt);
const char *tabby_itr_effect_name(int ft);

/* ------------------------------------------------------------------------ */
/* What the BASS player derives from an IT import (SPEC-load-it 11) */

/* BASS command numbers (SPEC-song appendix A), the ones the IT derivation
 * produces */
enum {
	TABBY_BASS_ARPEGGIO = 0x03,
	TABBY_BASS_TONE_PORTA = 0x06,
	TABBY_BASS_VIBRATO = 0x07,
	TABBY_BASS_TREMOLO = 0x0A,
	TABBY_BASS_SET_PAN = 0x0B,
	TABBY_BASS_OFFSET = 0x0C,
	TABBY_BASS_JUMP = 0x0E,
	TABBY_BASS_SET_VOLUME = 0x0F,
	TABBY_BASS_BREAK = 0x10,
	TABBY_BASS_GLOBAL_VOLUME = 0x16,
	TABBY_BASS_IT_SPEED = 0x21,
	TABBY_BASS_IT_VOLUME_SLIDE = 0x22,
	TABBY_BASS_IT_PORTA_DOWN = 0x23,
	TABBY_BASS_IT_PORTA_UP = 0x24,
	TABBY_BASS_IT_TREMOR = 0x25,
	TABBY_BASS_IT_RETRIG = 0x26,
	TABBY_BASS_IT_FINE_VIBRATO = 0x27,
	TABBY_BASS_IT_CHANNEL_VOLUME = 0x28,
	TABBY_BASS_IT_CHANNEL_VOLUME_SLIDE = 0x29,
	TABBY_BASS_IT_PAN_SLIDE = 0x2A,
	TABBY_BASS_IT_SPECIAL = 0x2B,
	TABBY_BASS_IT_TEMPO = 0x2C,
	TABBY_BASS_IT_GLOBAL_VOLUME_SLIDE = 0x2D,
	TABBY_BASS_PANBRELLO = 0x2E,
	TABBY_BASS_MIDI_MACRO = 0x2F,
	TABBY_BASS_IT_VOLCOL_SLIDE = 0x30,   /* parameter 0..39 */
	TABBY_BASS_IT_VOLCOL_PITCH_DOWN = 0x31,
	TABBY_BASS_IT_VOLCOL_PITCH_UP = 0x32,
	/* libtabby's own: the pan of an S3M's Xxx that's surround on 2.0 (SPEC-load-s3m 8.8). Unlike
	 * S91, a later S00 doesn't repeat it. */
	TABBY_BASS_SURROUND = 0xFF,
};

#define TABBY_BASS_NOTE_OFF 0xFF
#define TABBY_BASS_NOTE_CUT 0xFE

struct tabby_bass_cell {
	uint8_t note;           /* 0 none, 1..120, TABBY_BASS_NOTE_*. 121..253 are an MO3 track's values 120
	                         * to 252 (SPEC-load-mo3 10.3). */
	uint8_t instrument;
	uint8_t count;
	uint16_t cmd[4];
	uint8_t param[4];
	uint8_t past_track;     /* an MO3 made from an S3M, IT, or XM: the channel's track has ended */
};

struct tabby_bass_sample {
	int32_t tune;           /* a finetune, or the C5 speed's 32 bits read as signed */
	int relnote;
	int vol, pan, gvol;     /* pan -1 for none */
	int vibtype, sweep, depth, rate;
	int silent;
};

struct tabby_bass_envelope {
	unsigned flags;         /* TABBY_BE_* */
	int nodes;
	int loop_start, loop_end, sustain_start, sustain_end;
	int file_slots;         /* what the file has past the nodes counts too: an XM's volume envelope */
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
	int vibtype, sweep, depth, rate, mute;
};

/* BASS format flag word (SPEC-song appendix A) */
#define TABBY_BF_LINEAR      0x00000001u
#define TABBY_BF_S3M         0x00000002u
#define TABBY_BF_FAST_SLIDES 0x00000004u
#define TABBY_BF_NOT_XM      0x00000008u
#define TABBY_BF_AMIGA       0x00000010u
#define TABBY_BF_MOD         0x00000080u
#define TABBY_BF_IT          0x00000100u
#define TABBY_BF_INSTRUMENTS 0x00000200u
#define TABBY_BF_GXX_SHARED  0x00000400u
#define TABBY_BF_IT_NEW_FX   0x00000800u
#define TABBY_BF_MODPLUG     0x00010000u
#define TABBY_BF_VBLANK      0x00080000u
#define TABBY_BF_PLUGINS     0x00100000u
#define TABBY_BF_EXT_FILTER  0x00200000u

/* BASS envelope flags (SPEC-song appendix A) */
#define TABBY_BE_ON      0x01u
#define TABBY_BE_SUSTAIN 0x02u
#define TABBY_BE_LOOP    0x04u
#define TABBY_BE_FILTER  0x10u
#define TABBY_BE_CARRY   0x20u

/* The structural dump prints the cells of patterns below this: 256 XM
 * patterns and the extra empty one */
#define TABBY_BASS_PATTERNS 257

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
	/* the rows an order at or past pattern_count plays, or 0 when it's
	 * skipped: 1.x plays IT patterns the file doesn't have as 64 blank rows */
	uint32_t past_rows;
	uint32_t *rows;          /* rows_count entries, 0 where an order's pattern is skipped */
	uint32_t rows_count;     /* at least pattern_count and 256 */
	int end_marker;          /* XM, MTM and MO3 on 1.x: an order entry of 255 ends the song */
	int it_orders;           /* the order list is in the IT form: 254 and 255 are markers */
	/* IT, S3M and MTM: per pattern slot, the channels the used-channel scan finds, and in an
	 * S3M or MTM those an edited pattern has cells on that can add a channel */
	struct tabby_bass_scan {
		uint64_t used, typed;
	} *scan;
	uint32_t scan_count;
	/* what tabby_bass_row() needs: the format and the channels it reads */
	int source;              /* TABBY_SONG_FORMAT_* */
	uint32_t width;
	int rule1x;              /* BASS 1.x's rules: S3M's channels, IT's patterns */
	int first_used;          /* S3M: the first used channel, not counting those an edit added */
	uint32_t sample_count;
	struct tabby_bass_sample *samples;
	uint32_t instrument_count;
	struct tabby_bass_instrument *instruments;
};

/* 1 when the BASS player can start on the content under a BASS rule set
 * (TESTPLAN 3.1, "unavailable") */
int tabby_bass_available(const tabby_song_sequence *q, int ruleset);
/* 1 for a channel of an S3M or MTM that's silent under the BASS rules whatever is typed on it.
 * ch is the channel, or what an edit makes of it. */
int tabby_bass_stays_off(const tabby_song_sequence *q, const struct tabby_song_channel *ch, uint32_t n);
/* The pan of an S3M's channel by its header (SPEC-load-s3m 8.2), with the setting byte setting */
int tabby_bass_s3m_pan(const tabby_song_sequence *q, int channel, int setting);
/* Derives into out (which keeps a pointer to mem for the free), by the
 * sequence's source format. 0, TABBY_SONG_ERR_NOMEM, or
 * TABBY_SONG_ERR_UNSUPPORTED for a format without a derivation, with nothing
 * left allocated on failure. MO3 patterns past TABBY_BASS_PATTERNS are counted
 * but hold no cells. */
int tabby_bass_derive(const tabby_song_sequence *q, int ruleset, struct tabby_song_mem *mem,
	struct tabby_bass_song *out);
void tabby_bass_free(struct tabby_bass_song *bs);
/* The song part (orders, channels, rows) for the changed sequence now. The
 * scans of patterns the change doesn't touch come from old. No sample or
 * instrument records: out has none. 0 or TABBY_SONG_ERR_NOMEM. */
int tabby_bass_update(const struct tabby_bass_song *old, const tabby_song_sequence *now, int ruleset,
	const uint8_t *changed, struct tabby_song_mem *mem, struct tabby_bass_song *out);
/* The cells of one row as BASS holds them, from the stored cells or MO3's
 * tracks (SPEC-player-bass 3): out[c] for every channel c below 64, empty
 * where nothing plays. The structural dump and the BASS player both read
 * their cells through this. */
void tabby_bass_row(const struct tabby_bass_song *bs, const tabby_song_sequence *q, uint32_t pattern,
	uint32_t row, struct tabby_bass_cell out[64]);
/* What decides how the BASS player reads a cell, a sample or an instrument */
struct tabby_bass_kind {
	unsigned flags;          /* TABBY_BF_* */
	int source;              /* TABBY_SONG_FORMAT_* */
	int made_from;           /* MO3: what the file was made from */
	int turned;              /* MO3: the sequence's mo3_slides_turned */
	int rule1x;              /* S3M: BASS 1.x's rules, where a pan of 0xA4 isn't surround */
};
/* How many sample records a player on such a song has for a bank, when it had had */
/* The same for instruments */
uint32_t tabby_bass_instrument_count(const struct tabby_bass_kind *k, const tabby_song_instruments *set, uint32_t had);
uint32_t tabby_bass_sample_count(const struct tabby_bass_kind *k, const tabby_song_bank *bank, uint32_t had);
/* How far the IT rules' notes are above BASS's in it */
int tabby_bass_note_shift(const struct tabby_bass_kind *k);
/* An IT-form cell as the player reads it in such a song */
void tabby_bass_note_cell(const struct tabby_bass_kind *k, const struct tabby_song_cell *in,
	struct tabby_bass_cell *out);
/* And one in the song's own form, in a format BASS loads */
void tabby_bass_source_cell(const struct tabby_bass_kind *k, const struct tabby_song_cell *in,
	struct tabby_bass_cell *out);
/* The kind of a sequence whose BASS form hasn't been derived; flags only has
 * TABBY_BF_IT, or for an MO3 its header's word */
void tabby_bass_kind_of(const tabby_song_sequence *q, struct tabby_bass_kind *k);
/* The records of a sample or an instrument from anywhere, for a note in such
 * a song. One of the song's own format gives what the derivation gives; any
 * other is converted from its C5 speed and IT-rules values. In a MOD song the
 * note has to go up by relnote, which BASS doesn't read there. Instrument n of
 * the set, with a bank of so many samples: 0 when it's absent. */
void tabby_bass_sample_record(const struct tabby_bass_kind *k, int ruleset, const struct tabby_song_sample *s,
	struct tabby_bass_sample *o);
int tabby_bass_instrument_record(const struct tabby_bass_kind *k, const tabby_song_instruments *set, uint32_t n,
	uint32_t samples, struct tabby_bass_instrument *o);
/* The BASS IT finetune of a C5 speed (SPEC-load-it 11.5) */
int32_t tabby_bass_it_tune(uint32_t c5speed, int ruleset);
/* The BASS mixing level of a mixing volume (SPEC-load-it 11.1) */
int tabby_bass_level(int mixing_volume);
/* What an MO3's header has for the macros: the SFx bytes and the Zxx pairs, 0 for a macro
 * BASS has no use for */
void tabby_bass_macro_bytes(const uint8_t *macros, uint8_t sfx[16], uint8_t zxx[256]);
/* strtol(text, NULL, 16) on a macro slot's text, by the rule of SPEC-load-it 11.3 */
long tabby_bass_hex_number(const char *text);

#endif
