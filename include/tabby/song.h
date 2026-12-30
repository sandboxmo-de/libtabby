/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The song model: what a module import produces and what the players read.
 *
 * An import turns a whole module file held in memory into three assets:
 *
 *   a sample bank         sample records, their data and their edge records
 *   an instrument set     instrument records, which name samples in a bank
 *   a sequence            song settings, channels, orders, patterns, the MIDI
 *                         macros, compatibility flags, the profile and the text
 *
 * The sequence is bound to the instrument set and both are bound to the
 * bank. A binding holds a reference, so a bank or instrument set can be
 * shared: bind a second sequence to the same bank and drop the bank that
 * came with it. Each asset is immutable after import, apart from edits
 * (tabby/edit.h), its bindings and the edge records a bank gains when a
 * player of another rule set first uses it.
 *
 * There's no global state. Every allocation goes through the allocator in
 * the options (malloc and free if there's none), each asset keeps a copy
 * and frees through it, and two imports can run on two threads at once.
 * Reference counts aren't atomic: retain, release and bind calls on assets
 * that share anything have to come from one thread, or be serialised by
 * the host. */

#ifndef TABBY_SONG_H_
#define TABBY_SONG_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes. Every call that can fail returns TABBY_SONG_OK or one of the
 * negative values. */
enum {
	TABBY_SONG_OK = 0,
	TABBY_SONG_ERR_ARGUMENT = -1,    /* NULL pointer or bad option */
	TABBY_SONG_ERR_NOMEM = -2,       /* the allocator returned NULL; wins over any other result */
	TABBY_SONG_ERR_FORMAT = -3,      /* an importer claimed the file and refused it */
	TABBY_SONG_ERR_UNSUPPORTED = -4, /* no importer in this build claimed the file */
	TABBY_SONG_ERR_RULESET = -5,     /* the rule set asked for isn't in this build */
	TABBY_SONG_ERR_BUSY = -9,        /* an edit is open, or it's past the stage the call belongs to */
};

/* "no error", "out of memory", ..., or "unknown error" for anything else */
const char *tabby_song_error_string(int error);

/* Source formats */
enum tabby_song_format {
	TABBY_SONG_FORMAT_NONE = 0,
	TABBY_SONG_FORMAT_IT,
	TABBY_SONG_FORMAT_S3M,
	TABBY_SONG_FORMAT_XM,
	TABBY_SONG_FORMAT_MOD,
	TABBY_SONG_FORMAT_MO3,
	TABBY_SONG_FORMAT_MTM,
	TABBY_SONG_FORMAT_669,
	TABBY_SONG_FORMAT_STM,
	TABBY_SONG_FORMAT_OKT,
	TABBY_SONG_FORMAT_ULT,
	TABBY_SONG_FORMAT_FAR,
	TABBY_SONG_FORMAT_MDL,
	TABBY_SONG_FORMAT_PSM,
	TABBY_SONG_FORMAT_PSM16,
};

/* Rule sets. The import rule set decides the few places where Impulse
 * Tracker's and BASS's readings of the same bytes differ, and is recorded in
 * the profile. A song keeps that reading: a MOD, XM or MTM imported under one
 * rule set and played under another has the first one's patterns, orders and
 * samples, so import it under the rules you'll play. */
enum tabby_song_ruleset {
	TABBY_SONG_RULES_DEFAULT = 0,  /* bass20 for MO3, it for everything else */
	TABBY_SONG_RULES_IT,
	TABBY_SONG_RULES_BASS20,
	TABBY_SONG_RULES_BASS18,
};

enum tabby_song_codepage {
	TABBY_SONG_CP437 = 0,
	TABBY_SONG_WINDOWS1252 = 1,
};

/* Where memory comes from. alloc returns size bytes or NULL; free gets back
 * a pointer alloc returned with the same size. The same shape as
 * tabby_decode's and tabby_sfx's allocators. */
struct tabby_song_allocator {
	void *(*alloc)(void *user, size_t size);
	void (*free)(void *user, void *ptr, size_t size);
	void *user;
};

/* What an import asks its host about one sample (see borrow in the options below). */
struct tabby_song_points {
	uint32_t number;       /* the sample, from 1 */
	uint32_t frames;       /* its length, 1 or more */
	uint32_t flags;        /* TABBY_SAMPLE_16BIT and TABBY_SAMPLE_STEREO */
	int estimate;          /* 1: only decoding tells the real length and format (an MO3's MP3) */
	int bass_differs;      /* 1: BASS can read other points here than the IT rules do, and this is
	                          an import for BASS. It's always 1 for an MO3's Vorbis and MP3. */
	const void *points;    /* the answer: frames * channels signed points in native byte order,
	                          interleaved. 16-bit ones are aligned for int16_t. */
};

/* Fill one in with tabby_song_options_default() and change what you need.
 * Fields past a caller's size keep their defaults. */
struct tabby_song_options {
	size_t size;           /* sizeof(struct tabby_song_options) */
	int ruleset;           /* TABBY_SONG_RULES_* (DEFAULT) */
	/* Skip sample data and, for IT, the instrument records. Patterns are
	 * still read. (0) */
	int structure_only;
	/* TABBY_FMT_* bits from tabby/config.h: the importers detection may try.
	 * A format left out is skipped as if its importer didn't exist. 0 means
	 * every format the build has. (0) */
	unsigned long formats;
	/* Try the 15-sample MOD importer last, which accepts almost anything. (0) */
	int untagged_mod;
	/* NULL for malloc and free. Copied into each asset. */
	const struct tabby_song_allocator *allocator;
	/* What a failed allocation does: TABBY_SONG_OOM_FAIL fails the import;
	 * TABBY_SONG_OOM_PARTIAL leaves out what didn't fit and reports each
	 * omission in the result (SPEC-song 3.2). (FAIL) */
	int out_of_memory;
	/* For a host that has the samples decoded already: asked once for each sample with a
	 * waveform, during the import. It sets p->points and returns 1 to lend them, or returns
	 * 0 to have the import decode the sample. NULL: everything is decoded. (NULL)
	 *
	 * Lent points have to be finished by then. libtabby never writes to them and reads
	 * nothing outside the frames. They stay the host's, at the same place and unchanged,
	 * for as long as the bank has them: until it's freed, or an edit that gives the sample
	 * another waveform, or takes it out, has been committed, or tabby_song_bank_let_go().
	 * Two banks can have the same points, and each of them lets go for itself.
	 *
	 * With estimate or bass_differs set, the host puts the frames and flags its points
	 * have into p, and the song plays them as they are. Otherwise the two have to be what
	 * p says. An answer that doesn't fit counts as 0; tabby_song_bank_ownership() tells
	 * afterwards. With bass_differs set, 0 is the answer that plays as BASS does.
	 *
	 * A failed import can have asked too, and keeps nothing. */
	int (*borrow)(void *user, struct tabby_song_points *p);
	void *borrow_user;
	/* For debugging, in a build with TABBY_CHECK_BORROWED (tabby/config.h): called when
	 * lent points aren't what they were, with the number the sample has then. Each render
	 * call of a player or a preview looks through a part of the points its bank borrows,
	 * and a commit and tabby_song_bank_let_go() through all of them, or all that go. It's
	 * called from there, under the host's lock and maybe on the audio thread, and mustn't
	 * call libtabby; stopping the program is fine. It comes again for as long as the points
	 * differ. Freed memory that nothing has written to looks the same, and reading it can
	 * be what stops the program. Other builds never call it. (NULL) */
	void (*borrow_changed)(void *user, uint32_t number);
};

enum {
	TABBY_SONG_OOM_FAIL = 0,
	TABBY_SONG_OOM_PARTIAL = 1,
};

/* What a partial import left out. A sample keeps its header and has no
 * data; a pattern keeps its row count and has no cells; an instrument or a
 * separately stored envelope set is absent; the message or edit history is
 * empty. */
enum {
	TABBY_SONG_OMIT_SAMPLE = 1,
	TABBY_SONG_OMIT_PATTERN,
	TABBY_SONG_OMIT_INSTRUMENT,
	TABBY_SONG_OMIT_ENVELOPE,
	TABBY_SONG_OMIT_MESSAGE,
	TABBY_SONG_OMIT_HISTORY,
};

struct tabby_song_omission {
	int kind;              /* TABBY_SONG_OMIT_* */
	uint32_t index;        /* sample, pattern or instrument number; 0 for message and history */
	size_t bytes;          /* what the failed allocation asked for */
};

/* "sample", "pattern", "instrument", "envelope", "message", "history", or NULL */
const char *tabby_song_omission_name(int kind);

void tabby_song_options_default(struct tabby_song_options *opt);

typedef struct tabby_song_bank tabby_song_bank;
typedef struct tabby_song_instruments tabby_song_instruments;
typedef struct tabby_song_sequence tabby_song_sequence;

/* What an import gives back: one host reference to each asset. */
struct tabby_song {
	tabby_song_sequence *sequence;
	tabby_song_instruments *instruments;
	tabby_song_bank *bank;
	/* A partial import's omissions, in the order the importer met them. The
	 * list belongs to the sequence and lives as long as it does. */
	const struct tabby_song_omission *omitted;
	uint32_t omitted_count;
};

/* Imports a module. Detection tries the importers in a fixed order (669,
 * MOD with a tag, S3M, FAR, XM, IT, MTM, MO3, MDL, OKT, PSM, PSM16, ULT, STM,
 * then MOD without a tag if untagged_mod is set), and the first that claims
 * the file decides the result. On success out holds the three assets, bound
 * together, and the bank already has the edge records for the import's rule
 * set. On any error out is zeroed and nothing the call allocated is left. opt
 * may be NULL.
 *
 * In TABBY_SONG_OOM_PARTIAL mode only an allocation the import can't go on
 * without gives TABBY_SONG_ERR_NOMEM: the asset objects, the song record and
 * order list, the sample, instrument and pattern record tables, the omission
 * list itself, and the edge records. Anything else that doesn't fit is left
 * out and listed in out->omitted.
 *
 * Only the IT rules play 669, FAR, MDL, OKT, PSM, PSM16, ULT and STM, and
 * BASS 2.0 refuses an MTM whose last order is past 127. Such a file imports
 * under any rule set asked for, is read as the IT rules read it, and has
 * TABBY_SONG_RULES_IT in its profile; tabby_song_sequence_rulesets() says so
 * beforehand. */
int tabby_song_import(const void *data, size_t size, const struct tabby_song_options *opt,
	struct tabby_song *out);

/* Makes a song without a file: three empty assets bound together, format IT,
 * no patterns, samples or instruments, an empty order list, linear slides,
 * sample mode, song identity 0 and the defaults for the rest. From opt it
 * reads the rule set and the allocator. tabby/edit.h fills it. */
int tabby_song_create_empty(const struct tabby_song_options *opt, struct tabby_song *out);

/* Releases the three references in song and zeroes it. Safe on a zeroed
 * struct and on NULL. */
void tabby_song_release(struct tabby_song *song);

/* ------------------------------------------------------------------------ */
/* References, bindings and memory */

/* Each asset is freed when its last reference goes: the host's, and every
 * binding from another asset. Release is safe on NULL. */
void tabby_song_bank_retain(tabby_song_bank *b);
void tabby_song_bank_release(tabby_song_bank *b);
void tabby_song_instruments_retain(tabby_song_instruments *s);
void tabby_song_instruments_release(tabby_song_instruments *s);
void tabby_song_sequence_retain(tabby_song_sequence *q);
void tabby_song_sequence_release(tabby_song_sequence *q);

/* Rebinds. The new asset gains a reference, the old one loses one. Either
 * may be NULL to unbind. Players resolve bindings when a note starts, so a
 * rebind takes effect at the next note. */
void tabby_song_instruments_bind(tabby_song_instruments *s, tabby_song_bank *bank);
void tabby_song_sequence_bind(tabby_song_sequence *q, tabby_song_instruments *ins,
	tabby_song_bank *bank);
tabby_song_bank *tabby_song_instruments_bank(const tabby_song_instruments *s);
tabby_song_instruments *tabby_song_sequence_instruments(const tabby_song_sequence *q);
tabby_song_bank *tabby_song_sequence_bank(const tabby_song_sequence *q);

/* Bytes the asset holds through its allocator: its records, data, edge
 * records and the asset struct itself. Borrowed points don't count. */
size_t tabby_song_bank_bytes(const tabby_song_bank *b);
size_t tabby_song_instruments_bytes(const tabby_song_instruments *s);
size_t tabby_song_sequence_bytes(const tabby_song_sequence *q);

/* Makes the bank's edge records for a rule set, if it hasn't got them yet.
 * A player calls this when it first binds to the bank; it's the only call
 * that changes an installed bank. On failure (TABBY_SONG_ERR_NOMEM) the bank
 * is as it was. */
int tabby_song_bank_prepare(tabby_song_bank *b, int ruleset);

/* ------------------------------------------------------------------------ */
/* The profile */

/* Import-rule results. Each field is 0 when the rule doesn't apply to the
 * format. */
enum {
	TABBY_SONG_ITNOTE_FADE = 1,      /* IT note bytes 120..253 are note fade */
	TABBY_SONG_ITNOTE_BASS = 2,      /* 253 is note off, 120..252 no note */
	TABBY_SONG_ITMACRO_IT = 1,       /* the table read where Impulse Tracker reads it */
	TABBY_SONG_ITMACRO_BASS = 2,     /* the 4896 bytes BASS finds */
	TABBY_SONG_ITMACRO_DEFAULT = 3,  /* BASS finds none: IT's default table */
	TABBY_SONG_WALK_SCHISM = 1,      /* XM, MOD and MTM: Schism's walk for everything */
	TABBY_SONG_WALK_BASS_SAME = 2,   /* BASS's walk, and it agreed with Schism's */
	TABBY_SONG_WALK_BASS_DIFFERS = 3,
	TABBY_SONG_WALK_BASS_FAILED = 4, /* BASS's walk failed: Schism's values stay */
	TABBY_SONG_S3MRULE_20 = 1,       /* S3M used channels by BASS 2.0's rule */
	TABBY_SONG_S3MRULE_1X = 2,       /* by BASS 1.x's rule */
	TABBY_SONG_S3MNOTE_FADE = 1,     /* S3M notes past B-9 are note fade */
	TABBY_SONG_S3MNOTE_IGNORED = 2,  /* they're the ignored note */
	TABBY_SONG_MO3VORBIS_SCHISM = 1, /* MO3 Vorbis points rounded half away, in the sample's width */
	TABBY_SONG_MO3VORBIS_RNE = 2,    /* 16-bit, rounded half to even */
	TABBY_SONG_MO3MP3_SCHISM = 1,    /* MO3 MP3 info frames handled as libopenmpt does */
	TABBY_SONG_MO3MP3_BASS = 2,      /* as BASS does */
};

/* How far the walk that supplied an XM instrument's raw facts got with it */
enum {
	TABBY_SONG_XM_UNREACHED = 0,   /* never reached: no raw facts */
	TABBY_SONG_XM_NO_HEADER = 1,   /* reached, header not read (no samples, or file too short) */
	TABBY_SONG_XM_HEADER = 2,      /* header read */
};

struct tabby_song_profile {
	int format;        /* TABBY_SONG_FORMAT_* */
	int made_from;     /* MO3: the format it was made from; otherwise NONE */
	int ruleset;       /* TABBY_SONG_RULES_IT, _BASS20 or _BASS18 */
	int codepage;      /* TABBY_SONG_CP437 or _WINDOWS1252 */
	int it_note;       /* TABBY_SONG_ITNOTE_* */
	int it_macro;      /* TABBY_SONG_ITMACRO_* */
	int it_dmo;        /* 1 when BASS's chunk walk found a DMO plugin */
	int xm_walk;       /* TABBY_SONG_WALK_* */
	int mod_walk;      /* TABBY_SONG_WALK_* */
	int s3m_rule;      /* TABBY_SONG_S3MRULE_* */
	int s3m_note;      /* TABBY_SONG_S3MNOTE_* */
	int mo3_vorbis;    /* TABBY_SONG_MO3VORBIS_* */
	int mo3_mp3;       /* TABBY_SONG_MO3MP3_* */
	int mtm_walk;      /* TABBY_SONG_WALK_* */
};

const struct tabby_song_profile *tabby_song_sequence_profile(const tabby_song_sequence *q);
/* The rule sets this build can play the song with: bit r is set for the
 * TABBY_SONG_RULES_* value r. The IT rules play everything. The BASS rule sets
 * play IT, XM, S3M, MOD, MTM and MO3, apart from files BASS's own checks
 * refuse.
 * Creating a player with any other rule set fails; nothing picks another one
 * by itself, so a program that lets its user choose asks here first. */
unsigned tabby_song_sequence_rulesets(const tabby_song_sequence *q);
/* A bank and an instrument set record their source format and code page too */
int tabby_song_bank_format(const tabby_song_bank *b, int *codepage);
int tabby_song_instruments_format(const tabby_song_instruments *s, int *codepage);

/* ------------------------------------------------------------------------ */
/* Song settings */

/* Song flags */
#define TABBY_SONG_MONO          0x01u
#define TABBY_SONG_INSTRUMENTS   0x02u  /* notes go through instruments */
#define TABBY_SONG_LINEAR        0x04u  /* linear pitch slides */
#define TABBY_SONG_OLD_EFFECTS   0x08u
#define TABBY_SONG_COMPAT_GXX    0x10u
#define TABBY_SONG_EMBED_MIDI    0x20u
#define TABBY_SONG_EXT_FILTER    0x40u  /* OpenMPT's extended filter range */

/* The twenty compatibility flags, as bits of tabby_song_settings.compat,
 * in OpenMPT's names and the dump's order */
enum {
	TABBY_COMPAT_PERIODS_ARE_HERTZ = 0,
	TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG,
	TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN,
	TABBY_COMPAT_IT_PANNING_RESET,
	TABBY_COMPAT_IT_PITCH_PAN_SEPARATION,
	TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT,
	TABBY_COMPAT_IT_PORTAMENTO_SWAP_RESETS_POS,
	TABBY_COMPAT_IT_INITIAL_NOTE_MEMORY,
	TABBY_COMPAT_IT_DCT_BEHAVIOUR,
	TABBY_COMPAT_IT_SAMPLE_AND_HOLD_PANBRELLO,
	TABBY_COMPAT_IT_PORTA_NO_NOTE,
	TABBY_COMPAT_IT_FIRST_TICK_HANDLING,
	TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER,
	TABBY_COMPAT_IT_PANBRELLO_HOLD,
	TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO,
	TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL,
	TABBY_COMPAT_IT_OFFSET_WITH_INSTR_NUMBER,
	TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES,
	TABBY_COMPAT_IT_CARRY_AFTER_NOTE_OFF,
	TABBY_COMPAT_IT_COMPAT_GXX_CARRY_PORTA_WITH_INS,
	TABBY_COMPAT_COUNT
};
#define TABBY_COMPAT_ALL ((1ul << TABBY_COMPAT_COUNT) - 1)
/* OpenMPT's name of flag n ("kITShortSampleRetrig"), or NULL */
const char *tabby_song_compat_name(int n);

#define TABBY_SONG_TEXT_MAX 100  /* bytes for a UTF-8 name of up to 32 source bytes, NUL included */

struct tabby_song_settings {
	char title[TABBY_SONG_TEXT_MAX];  /* UTF-8 */
	uint32_t flags;                   /* TABBY_SONG_* flags */
	uint32_t compat;                  /* bit n: compatibility flag n */
	uint8_t speed;                    /* initial speed, after the importer's clamps */
	uint8_t tempo;
	uint16_t global_volume;           /* 0..510 */
	uint8_t mixing_volume;
	uint8_t pan_separation;
	uint16_t restart;                 /* where an XM, MOD, 669, FAR, MDL or PSM starts again, as stored */
	uint8_t channel_count;            /* XM's, MOD's and MTM's stored count; 0 for other formats */
	uint16_t raw_speed;               /* the header fields before any clamp */
	uint16_t raw_tempo;
	uint16_t raw_global_volume;
	uint8_t raw_mixing_volume;
	uint8_t raw_pan_separation;       /* MO3 only */
	uint8_t highlight_minor;
	uint8_t highlight_major;
	uint16_t raw_song_length;         /* XM's header counts as stored */
	uint16_t raw_pattern_count;       /* also the other formats' */
	uint16_t raw_instrument_count;
	/* The created-with words as the format stores them. IT: Cwt/v, Cmwt,
	 * Reserved. */
	uint32_t created[3];
	int created_count;
	/* Created-with bytes: XM's 20 tracker-name bytes, MO3's VERS chunk */
	uint8_t created_bytes[32];
	int created_bytes_count;
	/* Which song this is, from the source file's bytes: saved play states
	 * load only into a sequence with the same value. Edits keep it. 0 means
	 * not set. */
	uint64_t identity;
};

const struct tabby_song_settings *tabby_song_sequence_settings(const tabby_song_sequence *q);
/* The song identity in the settings; tabby_edit_identity() sets it */
uint64_t tabby_song_sequence_identity(const tabby_song_sequence *q);

/* The message, UTF-8 with LF line breaks, and its length in bytes (no NUL
 * counted, though there is one after it). Never NULL. */
const char *tabby_song_sequence_message(const tabby_song_sequence *q, size_t *length);

/* Format facts (raw header bytes some formats carry for the BASS player);
 * NULL with *length 0 for formats without any. */
const uint8_t *tabby_song_sequence_facts(const tabby_song_sequence *q, size_t *length);

struct tabby_song_history_entry {
	uint16_t date;      /* FAT date; 0 for none */
	uint16_t time;      /* FAT time */
	uint32_t run_time;  /* DOS timer ticks, about 18.2 a second */
};
const struct tabby_song_history_entry *tabby_song_sequence_history(const tabby_song_sequence *q,
	uint32_t *count);

/* ------------------------------------------------------------------------ */
/* Channels and orders */

#define TABBY_CHANNEL_MUTED    0x1u
#define TABBY_CHANNEL_SURROUND 0x2u

struct tabby_song_channel {
	uint16_t pan;        /* 0..256, 128 centre */
	uint8_t volume;      /* 0..64 */
	uint8_t flags;       /* TABBY_CHANNEL_* */
	uint8_t raw_pan;     /* the header's bytes; MTM's and ULT's pan is 0..15,
	                        FAR's and PSM16's are the low nibble, and MDL's bits 0 to 6 */
	uint8_t raw_volume;
	uint8_t setting;     /* S3M's channel setting; 0 for other formats */
	uint8_t mute_edited; /* 1 once an edit has changed the muted flag, as for a sample's edited */
};

#define TABBY_SONG_CHANNELS 64

/* Channel 0..63; NULL past that */
const struct tabby_song_channel *tabby_song_sequence_channel(const tabby_song_sequence *q, int channel);

/* The 256 order entries, raw, and in *length how many the file gave */
const uint8_t *tabby_song_sequence_orders(const tabby_song_sequence *q, uint32_t *length);

/* ------------------------------------------------------------------------ */
/* Patterns and cells */

/* Notes. 1..120 are C-0..B-9. A MOD cell's note field holds the raw Amiga
 * period instead (0 none).
 *
 * In an MO3 the source form also has notes above TABBY_NOTE_LAST. Its tracks count
 * their notes from C-1, or from C#1 when it was made from an MTM. There are 120, which
 * go up to 132 or 133 (B-10 or C-11), and 177 in one made from a MOD or MTM, up to 189
 * or 190. One made from an IT has none above 120. BASS plays them. The IT form doesn't
 * have them: the IT rules read the first 120 as none past TABBY_NOTE_LAST, and the rest
 * as a fade. A program that shows source cells can meet them in any MO3 that wasn't
 * made from an IT.
 *
 * The track values that aren't notes are ignored notes there. An MO3 has one for each
 * value from 120 to 252, and the source form keeps them apart, since BASS doesn't do
 * the same with all of them: 0xFF78 to 0xFFFC, which TABBY_NOTE_IS_IGNORED() is true
 * for. The IT rules play them as a fade. */
#define TABBY_NOTE_NONE    0
#define TABBY_NOTE_FIRST   1
#define TABBY_NOTE_LAST    120
#define TABBY_NOTE_IGNORED 0xFFFC  /* S3M notes past B-9 under a BASS rule set */
#define TABBY_NOTE_IS_IGNORED(n) ((n) >= 0xFF78 && (n) <= TABBY_NOTE_IGNORED)
#define TABBY_NOTE_FADE    0xFFFD
#define TABBY_NOTE_CUT     0xFFFE
#define TABBY_NOTE_OFF     0xFFFF

/* Command types. A type keeps the meaning its source format gave it. */
enum {
	TABBY_CMD_NONE = 0,
	/* IT's volume column */
	TABBY_CMD_IT_VOLUME = 0x01,         /* set volume */
	TABBY_CMD_IT_PAN,                   /* set pan */
	TABBY_CMD_IT_FINE_VOLUME_UP,
	TABBY_CMD_IT_FINE_VOLUME_DOWN,
	TABBY_CMD_IT_VOLUME_SLIDE_UP,
	TABBY_CMD_IT_VOLUME_SLIDE_DOWN,
	TABBY_CMD_IT_PITCH_DOWN,
	TABBY_CMD_IT_PITCH_UP,
	TABBY_CMD_IT_TONE_PORTAMENTO,
	TABBY_CMD_IT_VIBRATO_DEPTH,
	/* XM's volume column, parameter the low nibble except for set volume */
	TABBY_CMD_XM_VOLUME = 0x11,         /* set volume, byte - 0x10 */
	TABBY_CMD_XM_VOLUME_SLIDE_DOWN,
	TABBY_CMD_XM_VOLUME_SLIDE_UP,
	TABBY_CMD_XM_FINE_VOLUME_DOWN,
	TABBY_CMD_XM_FINE_VOLUME_UP,
	TABBY_CMD_XM_VIBRATO_SPEED,
	TABBY_CMD_XM_VIBRATO,
	TABBY_CMD_XM_PAN,
	TABBY_CMD_XM_PAN_SLIDE_LEFT,
	TABBY_CMD_XM_PAN_SLIDE_RIGHT,
	TABBY_CMD_XM_TONE_PORTAMENTO,
	/* IT effects A..Z: TABBY_CMD_IT_A + (letter - 'A') */
	TABBY_CMD_IT_A = 0x101,
	TABBY_CMD_IT_Z = 0x11A,
	/* Note slides, which the IT rules have and IT doesn't: the high nibble is
	 * ticks between steps, the low one semitones a step. Only in the IT form and
	 * in IT songs, where only an edit puts them. BASS plays nothing for them. */
	TABBY_CMD_IT_NOTE_SLIDE_UP = 0x11B,
	TABBY_CMD_IT_NOTE_SLIDE_DOWN = 0x11C,
	/* S3M commands whose parameter means something other than IT's; every
	 * other S3M command is stored as the IT letter */
	/* A volume byte that ST3 doesn't have, the byte as parameter: 65..127 or 193..254. The IT
	 * rules set volume 64, which is what the IT form has. BASS plays 65..124 and 193..212 as
	 * the commands an IT's volume column has for the same bytes: 65..74 are A0..A9, then come
	 * B, C, D, E, and F, 193..202 are G0..G9, and 203..212 are H. The others do nothing there. */
	TABBY_CMD_S3M_VOLUME = 0x120,
	TABBY_CMD_S3M_C,                    /* pattern break, row in BCD */
	TABBY_CMD_S3M_V,                    /* set global volume, 0..64 */
	TABBY_CMD_S3M_X,                    /* set pan, 0..128, 0xA4 surround */
	/* FAR's volume byte: the low nibble is the volume, and the IT rules leave out the
	 * high one, Farandole's fine volume */
	TABBY_CMD_FAR_VOLUME = 0x130,
	/* MDL's volume, 1..255, in slot 2. Slots 0 and 1 have the two commands. */
	TABBY_CMD_MDL_VOLUME = 0x131,
	/* PSM's volume, 0..255 in half steps of IT's. PSM16 has IT's set volume. */
	TABBY_CMD_PSM_VOLUME = 0x132,
	/* XM effects by number, 0..255: 0..35 are FT2's 0..9, A..Z */
	TABBY_CMD_XM_FX = 0x200,
	/* ProTracker effects 0..F, which MTM has too */
	TABBY_CMD_MOD_FX = 0x300,
	/* 669 commands by the high nibble of their byte, 0..15, the low nibble as
	 * parameter: a to h, then the unused ones. Most carry on over the rows
	 * below until a note, another command or a parameter of 0. */
	TABBY_CMD_669_FX = 0x310,
	/* STM effects by number, 0..15: 1 is A, 10 is J, and 0 and 11..15 do
	 * nothing */
	TABBY_CMD_STM_FX = 0x320,
	/* ULT commands by number, 0..15, two to a cell in slots 0 and 1 */
	TABBY_CMD_ULT_FX = 0x330,
	/* FAR commands by the high nibble of their byte, 0..15, the low nibble as
	 * parameter. A pattern can also have an IT C with 0, which is where the song
	 * leaves it; an import puts that on the 17th channel. */
	TABBY_CMD_FAR_FX = 0x340,
	/* MDL commands by number, 0..21, two to a cell in slots 0 and 1: Digitrakker's
	 * 0..15, then G..L as 16..21, which it has in the second place only */
	TABBY_CMD_MDL_FX = 0x350,
	/* MO3 track commands by number, 0..255, which already name the effect
	 * and the format it came from */
	TABBY_CMD_MO3 = 0x400,
	/* OKT effects by number, 0..255; Oktalyzer's keys 0..9 and A..Z are 0..35 */
	TABBY_CMD_OKT_FX = 0x500,
	/* PSM and PSM16 commands by number, 0..255; the two formats number them differently */
	TABBY_CMD_PSM_FX = 0x600,
};
#define TABBY_CMD_IT_LETTER(c) (TABBY_CMD_IT_A + ((c) - 'A'))
#define TABBY_CMD_XM_EFFECT(n) (TABBY_CMD_XM_FX + (n))

/* The dump's mnemonic for a command type ("v", "A", ...), or NULL for an
 * unknown type. */
const char *tabby_song_command_name(unsigned type);

struct tabby_song_cell {
	uint16_t note;         /* TABBY_NOTE_* */
	uint16_t instrument;   /* 0 none */
	uint16_t type[4];      /* TABBY_CMD_*; for IT slot 0 is the volume column, slot 1 the effect */
	uint8_t param[4];
};

/* The form of a stored pattern or the order list. Imports make the source
 * form: cells and orders mean what the song's format says. An edit can store
 * the IT form in a song of any format: IT's notes, volume commands and effect
 * letters, and 254 and 255 in the order list as the skip and end markers.
 * Commands the IT rules have and IT has no letter for are the XM types that
 * mean the same: TABBY_CMD_XM_VIBRATO_SPEED, _PAN_SLIDE_LEFT and
 * _PAN_SLIDE_RIGHT in slot 0, and XM's effects 12 (set volume), 20 (key off)
 * and 21 (envelope position) in slot 1. Slot 1 can also have
 * TABBY_CMD_IT_NOTE_SLIDE_UP and _DOWN. In an IT song the two forms are the
 * same, and it reports the source form. An edit can give it the six XM types
 * and the two note slides too. An IT file has no code for any of them, so a
 * program that saves one loses them. */
enum { TABBY_FORM_SOURCE = 0, TABBY_FORM_IT = 1 };
int tabby_song_pattern_form(const tabby_song_sequence *q, uint32_t pattern);
int tabby_song_orders_form(const tabby_song_sequence *q);

/* Pattern slots the sequence has (240 for IT). */
uint32_t tabby_song_sequence_pattern_slots(const tabby_song_sequence *q);
/* A pattern's row count, or -1 when it's absent (a player sees 64 empty
 * rows). */
int32_t tabby_song_pattern_rows(const tabby_song_sequence *q, uint32_t pattern);
/* The cell at (pattern, row, channel); the empty cell outside the pattern's
 * rows or channels and for absent patterns. */
void tabby_song_cell_get(const tabby_song_sequence *q, uint32_t pattern, uint32_t row,
	uint32_t channel, struct tabby_song_cell *out);
/* 1 for the empty cell: no note, instrument 0, every slot type none with
 * parameter 0 */
int tabby_song_cell_empty(const struct tabby_song_cell *c);

/* The 153 MIDI macros, 32 bytes each, in IT's order: start, stop, tick,
 * note on, note off, volume, pan, bank, program, SF0..SFF, Z80..ZFF. */
#define TABBY_SONG_MACROS 153
const uint8_t *tabby_song_sequence_macros(const tabby_song_sequence *q);

/* ------------------------------------------------------------------------ */
/* Samples */

#define TABBY_SAMPLE_16BIT       0x01u
#define TABBY_SAMPLE_STEREO      0x02u
#define TABBY_SAMPLE_LOOP        0x04u
#define TABBY_SAMPLE_PINGPONG    0x08u
#define TABBY_SAMPLE_SUSTAIN     0x10u
#define TABBY_SAMPLE_SUS_PINGPONG 0x20u
#define TABBY_SAMPLE_PAN         0x40u  /* the sample's pan is used */
#define TABBY_SAMPLE_ADLIB       0x80u

enum {
	TABBY_TUNING_HZ = 0,      /* c5speed alone */
	TABBY_TUNING_XM,          /* relative note and finetune, with the computed c5speed */
	TABBY_TUNING_MOD,         /* MOD finetune byte, with the computed c5speed */
	TABBY_TUNING_MO3,         /* MO3's word and transpose, with the computed c5speed */
};

/* Which rule a MOD finetune byte follows */
enum {
	TABBY_FINETUNE_MOD = 0,   /* the low nibble, by ProTracker's table */
	TABBY_FINETUNE_ALT = 1,   /* some NoiseTracker tags' */
	TABBY_FINETUNE_MTM = 2,   /* MTM: the whole signed byte, in eighths of a semitone */
};

/* Whose memory a sample's points are in */
enum {
	TABBY_POINTS_OWN = 0,       /* the bank's, or the sample has none */
	TABBY_POINTS_BORROWED = 1,  /* the host's */
	TABBY_POINTS_LET_GO = 2,    /* the host's, but it has taken them back: data is NULL until an
	                               edit gives the sample a waveform */
};

enum { TABBY_VIB_SINE = 0, TABBY_VIB_RAMP_DOWN, TABBY_VIB_SQUARE, TABBY_VIB_RANDOM };

struct tabby_song_sample {
	uint32_t length;          /* frames */
	uint32_t loop_start, loop_end;        /* end exclusive */
	uint32_t sustain_start, sustain_end;
	uint32_t flags;           /* TABBY_SAMPLE_* */
	int tuning;               /* TABBY_TUNING_* */
	uint32_t c5speed;
	int8_t relative_note;     /* XM */
	int8_t finetune;          /* XM, 1/128 semitone */
	uint8_t mod_finetune;     /* MOD, as stored */
	uint8_t mod_alt;          /* TABBY_FINETUNE_*: the rule mod_finetune follows */
	uint32_t mo3_word;        /* MO3 */
	int8_t mo3_transpose;
	uint8_t mo3_record[41];   /* MO3: the sample record as stored */
	uint8_t mo3_shared;       /* MO3: 1 when the record is followed by a shared-header index */
	int16_t mo3_shared_index;
	uint8_t mo3_xm;           /* MO3: XM origin for the edge records (the not-XM flag is clear) */
	int made_from;            /* MO3: the format the file was made from; otherwise NONE */
	/* IT's scale times 4, so 256 is IT's loudest. The importers keep a louder one the file
	 * has: up to 4080 from FAR, 1020 from IT, S3M, MTM and STM, and 512 from PSM. The players
	 * bring what they mix down to 256. */
	uint16_t volume;
	uint8_t raw_volume;
	uint8_t global_volume;
	uint32_t pan;
	uint8_t raw_pan;
	uint8_t vib_type, vib_rate, vib_depth, vib_speed;
	uint8_t adlib[12];
	int origin;               /* TABBY_SONG_FORMAT_* of the file it came from */
	uint8_t xm_reached;       /* XM: 1 when the walk supplying the raw bytes read this header */
	char name[TABBY_SONG_TEXT_MAX];      /* UTF-8 */
	char filename[TABBY_SONG_TEXT_MAX];
	/* 1 when the first 25 bytes of the file's name field are all NUL or space,
	 * bytes after an embedded NUL included; the counting rules use this, not
	 * name */
	uint8_t name_blank;
	uint8_t edited;           /* 1 once an edit has changed it: the BASS rule sets then read the
	                             fields above, where they'd read the record as stored */
	uint8_t ownership;        /* TABBY_POINTS_*: whose memory data is */
	/* length * channels points, 8-bit or 16-bit signed, interleaved; NULL
	 * when there's no data */
	const void *data;
};

/* Samples are numbered 1..count. */
uint32_t tabby_song_bank_count(const tabby_song_bank *b);
const struct tabby_song_sample *tabby_song_bank_sample(const tabby_song_bank *b, uint32_t n);
/* TABBY_POINTS_* for sample n, and TABBY_POINTS_OWN past the count */
int tabby_song_bank_ownership(const tabby_song_bank *b, uint32_t n);

/* Takes back what the host lent for sample n, or with n 0 for every sample. After it returns
 * nothing reads those points: not the bank, a player, a preview or an edit that's prepared.
 * The host can change or free them, and then gives the sample a waveform again with an edit.
 * Players have a copy of the pointer, so freeing lent points without this is only safe once
 * a commit has replaced them, or everything that used the bank has gone.
 *
 * TABBY_LET_GO_KEEP leaves the notes on the sample as they are. If the edit is committed
 * before the next render or seek, they carry on in the new waveform. Otherwise they stop
 * there. An edit that comes in between can also stop one, by taking the sample out for
 * example. Under the BASS rules neither has the short fade of a note cut, whose points are
 * gone.
 * TABBY_LET_GO_STOP stops them now, as TABBY_DATA_STOP_VOICES in tabby/edit.h does.
 *
 * To change points in place, prepare first, so running out of memory shows before they
 * change: begin an edit, stage the sample's new waveform, prepare, let go with KEEP, change
 * the points, commit. The edit keeps the waveforms it was given itself, even at the same
 * address. Other edits can come in between; the sample stays silent until one gives it a
 * waveform. A note that starts on it before then has no sound to the end, even if the
 * points come while it lasts. A sample with points of the bank's own keeps them, and only
 * STOP does anything.
 *
 * It never fails or allocates. It belongs to the control thread, and the lock that render
 * holds has to be held around it. */
enum { TABBY_LET_GO_KEEP = 0, TABBY_LET_GO_STOP = 1 };
void tabby_song_bank_let_go(tabby_song_bank *b, uint32_t n, int how);

/* ------------------------------------------------------------------------ */
/* Instruments */

#define TABBY_ENV_NODES 32

struct tabby_song_envelope {
	uint8_t nodes;            /* 0..32 */
	/* node numbers. A file can have them past the last node, or an end before its start. The
	 * IT rules then use the tick in that slot, or 0 past the last slot. Under the BASS
	 * rules a loop or sustain that ends there never runs. */
	uint8_t loop_start, loop_end;
	uint8_t sustain_start, sustain_end;
	uint8_t filled;           /* how many of the nodes the file doesn't have, the last ones. An IT
	                             envelope with fewer than two is filled up to that, and the BASS
	                             rule sets leave those out. 0 to 2 with 2 nodes, or else 0. */
	int32_t ticks[TABBY_ENV_NODES];
	uint8_t values[TABBY_ENV_NODES];
};

enum { TABBY_ENV_VOLUME = 0, TABBY_ENV_PAN, TABBY_ENV_PITCH };

/* Instrument flags: for envelope e, ON << (4 * e), LOOP << (4 * e) and so on */
#define TABBY_INS_ENV_ON      0x001u
#define TABBY_INS_ENV_LOOP    0x002u
#define TABBY_INS_ENV_SUSTAIN 0x004u
#define TABBY_INS_ENV_CARRY   0x008u
#define TABBY_INS_FILTER      0x1000u  /* the pitch envelope drives the filter */
#define TABBY_INS_SET_PAN     0x2000u

enum { TABBY_INS_LAYOUT_NEW = 0, TABBY_INS_LAYOUT_OLD = 1 };

/* XM's envelopes as the file stores them, before any fix-up: volume, then
 * pan */
struct tabby_song_xm_envelope {
	uint16_t ticks[12], values[12];
	uint8_t count, type;
	uint8_t sustain, loop_start, loop_end;
};
struct tabby_song_xm_envelopes {
	struct tabby_song_xm_envelope env[2];
};

struct tabby_song_instrument {
	uint8_t note_map[120];
	uint16_t sample_map[120];  /* 0 none; may name a sample past the bank's count */
	uint32_t fadeout;
	uint32_t flags;            /* TABBY_INS_* */
	uint16_t pan;              /* 0..256 */
	uint8_t global_volume;     /* 0..128 */
	uint8_t nna, dct, dca;     /* IT's values */
	int8_t pps;                /* pitch-pan separation, -32..32 */
	uint8_t ppc;               /* pitch-pan centre, 0..119 */
	uint8_t vol_swing, pan_swing;
	uint8_t cutoff, resonance; /* bit 7: use it */
	uint32_t midi_channel_mask;  /* 0 none, 1 << (c - 1) for 1..16, 0x10000 + c above */
	int32_t midi_program;      /* -1 or the stored value */
	int32_t midi_bank;
	struct tabby_song_envelope env[3];
	uint8_t vib_type, vib_sweep, vib_depth, vib_rate;  /* XM auto-vibrato */
	uint16_t first_sample, sample_count;               /* XM sample range */
	int16_t mute;              /* XM's mute byte, or -1 */
	uint16_t xm_fadeout;       /* XM's fadeout as stored, what BASS reads */
	uint8_t xm_reach;          /* TABBY_SONG_XM_*: how far the raw facts' walk got */
	uint8_t xm_keymap[96];     /* XM's sample keymap bytes as stored */
	const struct tabby_song_xm_envelopes *xm_env;  /* XM's raw envelopes, or NULL */
	int layout;                /* TABBY_INS_LAYOUT_* (IT) */
	char name[TABBY_SONG_TEXT_MAX];
	char filename[TABBY_SONG_TEXT_MAX];
	uint8_t name_blank;        /* as for samples */
	uint8_t edited;            /* not 0 once an edit has changed it, as for samples */
};

/* MO3 keeps each instrument's 826-byte record as stored, in sample mode
 * too, where the instrument itself is absent. NULL for other formats or past
 * the count. */
#define TABBY_SONG_MO3_INSTRUMENT_RECORD 826
const uint8_t *tabby_song_instruments_mo3_record(const tabby_song_instruments *s, uint32_t n);

/* Instruments are numbered 1..count; a number can be absent (NULL). */
uint32_t tabby_song_instruments_count(const tabby_song_instruments *s);
const struct tabby_song_instrument *tabby_song_instruments_get(const tabby_song_instruments *s,
	uint32_t n);

/* ------------------------------------------------------------------------ */
/* What the module API reads (SPEC-song section 15 and 16) */

struct tabby_song_counts {
	uint32_t orders;        /* 1 + the last order entry that isn't 255, or 0 */
	uint32_t patterns;      /* 1 + the highest pattern that isn't empty, at least 1 */
	uint32_t channels;      /* 1 + the highest channel with a note, instrument or command */
	uint32_t samples;       /* the highest sample that isn't empty */
	uint32_t instruments;   /* the highest instrument that isn't empty */
	int adlib;              /* any sample has the AdLib flag */
};

/* The counts on the IT-rules form of the sequence. */
int tabby_song_counts(const tabby_song_sequence *q, struct tabby_song_counts *out);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_SONG_H_ */
