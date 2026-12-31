/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests of tabby/edit.h (SPEC-edit 2, 3, 11), under every rule set.
 *
 *   edit-test api                    the empty song, stages, errors and busy
 *   edit-test position               where play goes after pattern and order edits
 *   edit-test same FILE...           edits that change nothing, while playing
 *   edit-test fresh FILE...          an edited song against an import of the same song
 *   edit-test it-form FILE...        patterns converted to the IT form: the same under the
 *                                    IT rules, and under BASS but for the cells it-form can't say
 *   edit-test slides FILE...         note slides in IT songs
 *   edit-test it-cell FILE...        single IT cells in the source form of each format: every
 *                                    command there and back, and random cells among others
 *   edit-test it-cell-all FILE...    the same with all pairs of commands, which takes minutes
 *   edit-test it-cell-sound FILE... renders of songs edited that way, under the BASS rules
 *   edit-test add-channel FILE...   cells on channels an S3M or MTM doesn't have, under the BASS rules
 *   edit-test restart FILE...       the restart rewrite in XM, MOD and MO3 songs: the same for the IT
 *                                    rules, and the same sound under BASS up to the song's end
 *   edit-test form-back FILE...     patterns converted to the IT form and brought back, as an undo does;
 *                                    without songs that use random numbers, which go on after a reset
 *   edit-test high-notes FILE...    an MO3's notes above the IT form's highest one, kept through edits
 *   edit-test ignored-notes FILE... an MO3's note values past the ordinary notes, kept through edits
 *   edit-test unused-channels FILE...  notes typed into S3M channels that have only volume bytes
 *   edit-test next-instruments FILE...  instruments and mixing volumes from a song with the same cells
 *   edit-test s3m-pans FILE...       the pans of an S3M's volume column, typed and in the IT form
 *   edit-test mod-periods FILE...    a MOD's periods above BASS's highest note, in the IT form
 *   edit-test missing-e9 FILE...     an MTM's E9x after a number without a sample, under the BASS rules
 *   edit-test track-ends FILE...     MO3s that get each other's cells
 *   edit-test running-envelopes FILE...  notes that run an envelope with other switches than their
 *                                    instrument's, while instruments are added and taken out
 *   edit-test envelope-slots FILE...  what a file has after the last point of an XM's volume envelope
 *   edit-test mo3-tunings FILE...    C5 speeds in MO3s with the other kind of slides, for a new player too
 *   edit-test it-form-list FILE...   those cells, by kind
 *   edit-test samples FILE...        samples staged as they are, while playing, and changed ones
 *                                    against a player made after the edit
 *   edit-test voices                 what a sounding note does when its sample is edited
 *   edit-test moves FILE...          samples moved, with every reference renumbered: the same song
 *   edit-test instruments FILE...    instrument fields and envelopes, on held notes and against new players
 *   edit-test envelopes FILE...      nodes out of order and other envelopes only files have
 *   edit-test tuning FILE...         changed and new samples at their C5 speed, in every format
 *   edit-test previews FILE...       a pool's notes while their bank is edited
 *   edit-test let-go FILE...         borrowed points that the host takes back
 *   edit-test held FILE...           notes held through a rebind to other instruments, fewer ones too,
 *                                    and then key offs, cuts, and notes without a number
 *   edit-test rebind-others          a rebind to one instrument fewer, one more, two swapped, or the same
 *                                    ones, while a note sounds
 *   edit-test oom FILE...            every allocation of an edit failed in turn, two players on
 *                                    the song; a commit that allocates nothing
 *   edit-test resend FILE...         the whole song sent back in edits, and its samples in other slots
 *   edit-test past-bank FILE...      an MO3's samples past the end of its bank
 *   edit-test fuzz FILE...           random edits while playing
 *   edit-test threads FILE...        edits on one thread, renders on two others (RT_THREADS)
 *   edit-test let-go-threads FILE... points taken back and lent again beside two renders (RT_THREADS) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef RT_THREADS
# include <pthread.h>
#endif

#include "song/song-internal.h"
#include "player/it/it.h"
#include "tabby/edit.h"
#include "tabby/player.h"
#include "tabby/preview.h"
#include "tabby/song.h"
#include "player/bass/bass-engine.h"
#define LEND_IMPORT
#include "../lend.h"

static int bad;

#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL line %d: ", __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fprintf(stderr, "\n"); \
		bad++; \
	} \
} while (0)

static const struct { const char *name; int ruleset; } rules[] = {
	{ "it", TABBY_SONG_RULES_IT }, { "bass20", TABBY_SONG_RULES_BASS20 }, { "bass18", TABBY_SONG_RULES_BASS18 },
};
#define RULES 3

/* ------------------------------------------------------------------------ */
/* Helpers */

struct counting {
	unsigned long calls, fail_at, frees;
	size_t live;
};

static void *c_alloc(void *user, size_t size)
{
	struct counting *c = user;

	c->calls++;
	if (c->fail_at && c->calls == c->fail_at)
		return NULL;
	c->live += size;
	return malloc(size ? size : 1);
}

static void c_free(void *user, void *ptr, size_t size)
{
	struct counting *c = user;

	if (!ptr)
		return;
	c->frees++;
	c->live -= size;
	free(ptr);
}

static int import(const char *path, int ruleset, const struct tabby_song_allocator *a, struct tabby_song *song)
{
	struct tabby_song_options so;
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	long n;
	int e = -1;

	memset(song, 0, sizeof(*song));
	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	d = malloc(n > 0 ? (size_t)n : 1);
	if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
		tabby_song_options_default(&so);
		so.ruleset = ruleset;
		so.allocator = a;
		e = lend_import(d, (size_t)n, &so, song);
	}
	free(d);
	fclose(f);
	return e;
}

static tabby_player *player_on(const struct tabby_song *song, int ruleset, int loops,
	const struct tabby_song_allocator *a)
{
	struct tabby_player_options po;
	tabby_player *p = NULL;

	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.loops = loops;
	po.allocator = a;
	po.playthrough = 1;
	return tabby_player_create(&p, song->sequence, &po) == TABBY_PLAYER_OK ? p : NULL;
}

/* Files the importer refuses, or the rule set can't play, are skipped */
static tabby_player *open_song(const char *path, int ruleset, int loops, struct tabby_song *song)
{
	tabby_player *p;

	if (import(path, ruleset, NULL, song) != TABBY_SONG_OK)
		return NULL;
	p = player_on(song, ruleset, loops, NULL);
	if (!p)
		tabby_song_release(song);
	return p;
}

static uint32_t rnd = 4711;

static uint32_t draw(void)
{
	rnd = rnd * 1103515245u + 12345u;
	return rnd >> 5;
}

/* Renders the same call on two players and compares */
static int same_call(tabby_player *a, tabby_player *b, size_t n)
{
	static float x[2 * 4096], y[2 * 4096];
	const size_t got = tabby_player_render(a, x, n, TABBY_PLAYER_FLOAT);

	return tabby_player_render(b, y, n, TABBY_PLAYER_FLOAT) == got && !memcmp(x, y, got * 8);
}

/* The most rows and channels a pattern can have in a form */
static uint32_t row_limit(const tabby_song_sequence *q, int form)
{
	const int format = tabby_song_sequence_profile(q)->format;

	if (form == TABBY_FORM_SOURCE)
		switch (format) {
		case TABBY_SONG_FORMAT_669:
		case TABBY_SONG_FORMAT_MTM:
		case TABBY_SONG_FORMAT_STM:
		case TABBY_SONG_FORMAT_ULT: return 64;
		case TABBY_SONG_FORMAT_OKT: return 200;
		case TABBY_SONG_FORMAT_FAR: return 1023;
		case TABBY_SONG_FORMAT_MDL: return 256;
		case TABBY_SONG_FORMAT_PSM16: return 255;
		}
	return 65535;
}

static uint32_t channel_limit(const tabby_song_sequence *q, int form)
{
	const int format = tabby_song_sequence_profile(q)->format;

	if (form == TABBY_FORM_SOURCE)
		switch (format) {
		case TABBY_SONG_FORMAT_669:
		case TABBY_SONG_FORMAT_OKT: return 8;
		case TABBY_SONG_FORMAT_MTM:
		case TABBY_SONG_FORMAT_MDL:
		case TABBY_SONG_FORMAT_PSM16:
		case TABBY_SONG_FORMAT_ULT: return 32;
		case TABBY_SONG_FORMAT_STM: return 4;
		case TABBY_SONG_FORMAT_FAR: return 17;
		}
	return 64;
}

/* Stages every pattern the song has, as it is, in a form */
static void stage_all(tabby_edit *e, const tabby_song_sequence *q, int form)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	uint32_t p;

	for (p = 0; p < slots; p++)
		if (tabby_song_pattern_rows(q, p) > 0)
			tabby_edit_pattern(e, p, 0, form);
}

static void stage_orders(tabby_edit *e, const tabby_song_sequence *q, int position)
{
	uint32_t length;
	const uint8_t *orders = tabby_song_sequence_orders(q, &length);

	tabby_edit_orders(e, orders, length, tabby_song_orders_form(q), position);
}

/* ------------------------------------------------------------------------ */
/* What the own forms of 669, MTM and STM songs can hold, and where a 669
 * pattern's speed goes */

/* Stages rows rows of a pattern with one effect on a channel, and applies it */

static int edit_cell(tabby_song_sequence *q, uint32_t pattern, uint32_t rows, uint32_t channel, unsigned type)
{
	struct tabby_song_cell *c;
	tabby_edit *e;

	tabby_edit_begin(&e, q);
	c = tabby_edit_pattern(e, pattern, rows, TABBY_FORM_SOURCE);
	if (c) {
		c[channel].type[1] = (uint16_t)type;
		c[channel].param[1] = 1;
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static void edit_669(void)
{
	/* one pattern of 11 rows, every cell a C-3 at volume 0, at speed 9 */
	uint8_t f[380];
	struct tabby_song song;
	struct tabby_song_cell *c;
	struct tabby_player_options po;
	tabby_player *p;
	tabby_edit *e;

	memset(f, 0, sizeof(f));
	memcpy(f, "if", 2);
	f[111] = 1;
	f[241] = 9;
	f[369] = 10;
	CHECK(tabby_song_import(f, sizeof(f), NULL, &song) == TABBY_SONG_OK, "669 import");
	CHECK(edit_cell(song.sequence, 1, 64, 7, TABBY_CMD_669_FX + 15) == TABBY_SONG_OK, "669: a full pattern");
	CHECK(edit_cell(song.sequence, 2, 65, 0, TABBY_CMD_669_FX) == TABBY_SONG_ERR_ARGUMENT, "669: 65 rows");
	CHECK(edit_cell(song.sequence, 2, 64, 8, TABBY_CMD_669_FX) == TABBY_SONG_ERR_ARGUMENT, "669: channel 8");
	CHECK(edit_cell(song.sequence, 2, 64, 0, TABBY_CMD_IT_A) == TABBY_SONG_ERR_ARGUMENT, "669: an IT effect");
	/* the file's pattern keeps its speed and break, the new one gets the song's */
	tabby_edit_begin(&e, song.sequence);
	c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_IT);
	CHECK(c && c[0].type[1] == TABBY_CMD_IT_A && c[0].param[1] == 9 && c[10 * 64].type[1] == TABBY_CMD_IT_LETTER('C'),
		"669: the IT form of a short pattern");
	c = tabby_edit_pattern(e, 1, 0, TABBY_FORM_IT);
	CHECK(c && c[0].type[1] == TABBY_CMD_IT_A && c[0].param[1] == 4, "669: a new pattern's speed");
	tabby_edit_end(e);
	/* only the IT rules play it */
	tabby_player_options_default(&po);
	CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK
		&& tabby_player_ruleset(p) == TABBY_SONG_RULES_IT, "669: create");
	tabby_player_destroy(p);
	po.ruleset = TABBY_SONG_RULES_BASS20;
	CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_ERR_CONTENT && !p, "669: create under BASS");
	tabby_song_release(&song);
}

/* An MTM, an STM, a FAR, an MDL and two kinds of PSM song without samples or patterns of their own */
static void edit_mtm_stm(void)
{
	uint8_t f[1040 + 128];
	struct tabby_song song;
	int i;

	memset(f, 0, sizeof(f));
	memcpy(f, "MTM", 3);
	f[32] = 64;
	CHECK(tabby_song_import(f, 66 + 128 + 64, NULL, &song) == TABBY_SONG_OK, "MTM import");
	CHECK(edit_cell(song.sequence, 1, 64, 31, TABBY_CMD_MOD_FX + 1) == TABBY_SONG_OK, "MTM: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 65, 0, TABBY_CMD_MOD_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "MTM: 65 rows");
	CHECK(edit_cell(song.sequence, 1, 64, 32, TABBY_CMD_MOD_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "MTM: channel 32");
	tabby_song_release(&song);

	memset(f, 0, sizeof(f));
	memset(f + 20, '!', 8);
	f[28] = 0x1A;
	f[29] = f[30] = 2;
	f[31] = 21;
	CHECK(tabby_song_import(f, sizeof(f), NULL, &song) == TABBY_SONG_OK, "STM import");
	CHECK(edit_cell(song.sequence, 1, 64, 3, TABBY_CMD_STM_FX + 1) == TABBY_SONG_OK, "STM: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 65, 0, TABBY_CMD_STM_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "STM: 65 rows");
	CHECK(edit_cell(song.sequence, 1, 64, 4, TABBY_CMD_STM_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "STM: channel 4");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_MOD_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "STM: a MOD effect");
	tabby_song_release(&song);

	memset(f, 0, sizeof(f));
	memcpy(f, "FAR\xFE", 4);
	memcpy(f + 44, "\r\n\x1A", 3);
	f[47] = 869 & 255;
	f[48] = 869 >> 8;
	CHECK(tabby_song_import(f, 869 + 8, NULL, &song) == TABBY_SONG_OK, "FAR import");
	CHECK(edit_cell(song.sequence, 1, 1023, 16, TABBY_CMD_FAR_FX + 1) == TABBY_SONG_OK, "FAR: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 1024, 0, TABBY_CMD_FAR_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "FAR: 1024 rows");
	CHECK(edit_cell(song.sequence, 1, 64, 17, TABBY_CMD_FAR_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "FAR: channel 17");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_IT_LETTER('B')) == TABBY_SONG_ERR_ARGUMENT, "FAR: an IT effect");
	tabby_song_release(&song);

	CHECK(tabby_song_import("DMDL\x11", 5, NULL, &song) == TABBY_SONG_OK, "MDL import");
	CHECK(edit_cell(song.sequence, 1, 256, 31, TABBY_CMD_MDL_FX + 21) == TABBY_SONG_OK, "MDL: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 257, 0, TABBY_CMD_MDL_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "MDL: 257 rows");
	CHECK(edit_cell(song.sequence, 1, 64, 32, TABBY_CMD_MDL_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "MDL: channel 32");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_IT_LETTER('B')) == TABBY_SONG_ERR_ARGUMENT, "MDL: an IT effect");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_MDL_VOLUME) == TABBY_SONG_ERR_ARGUMENT, "MDL: a volume as an effect");
	tabby_song_release(&song);

	CHECK(tabby_song_import("PSM \0\0\0\0FILE", 12, NULL, &song) == TABBY_SONG_OK, "PSM import");
	CHECK(edit_cell(song.sequence, 1, 1000, 63, TABBY_CMD_PSM_FX + 255) == TABBY_SONG_OK, "PSM: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_PSM_FX + 256) == TABBY_SONG_ERR_ARGUMENT, "PSM: command 256");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_IT_LETTER('B')) == TABBY_SONG_ERR_ARGUMENT, "PSM: an IT effect");
	tabby_song_release(&song);

	memset(f, 0, sizeof(f));
	memcpy(f, "PSM\xFE", 4);
	f[63] = 0x1A;
	f[65] = 0x10;
	f[67] = 6;
	f[68] = 125;
	for (i = 70; i < 82; i += 2)
		f[i] = 1;
	CHECK(tabby_song_import(f, 102, NULL, &song) == TABBY_SONG_OK, "PSM16 import");
	CHECK(edit_cell(song.sequence, 1, 255, 31, TABBY_CMD_PSM_FX + 255) == TABBY_SONG_OK, "PSM16: a full pattern");
	CHECK(edit_cell(song.sequence, 1, 256, 0, TABBY_CMD_PSM_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "PSM16: 256 rows");
	CHECK(edit_cell(song.sequence, 1, 64, 32, TABBY_CMD_PSM_FX + 1) == TABBY_SONG_ERR_ARGUMENT, "PSM16: channel 32");
	CHECK(edit_cell(song.sequence, 1, 64, 0, TABBY_CMD_PSM_VOLUME) == TABBY_SONG_ERR_ARGUMENT, "PSM16: a volume as an effect");
	tabby_song_release(&song);
}

/* ------------------------------------------------------------------------ */
/* The calls themselves */

static void api(int n, char **files)
{
	struct counting cnt;
	struct tabby_song_allocator al;
	struct tabby_song_options so;
	struct tabby_song song, other;
	struct tabby_player_options po;
	struct tabby_song_cell *cells;
	tabby_edit *e, *e2;
	tabby_player *p, *q;
	uint8_t orders[2] = { 0, 1 };
	static float buf[2 * 512];
	int k;

	(void)n;
	(void)files;
	edit_669();
	edit_mtm_stm();
	memset(&cnt, 0, sizeof(cnt));
	al.alloc = c_alloc;
	al.free = c_free;
	al.user = &cnt;
	tabby_song_options_default(&so);
	so.allocator = &al;
	CHECK(tabby_song_create_empty(NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "no out");
	so.ruleset = 9;
	CHECK(tabby_song_create_empty(&so, &song) == TABBY_SONG_ERR_ARGUMENT && !song.sequence, "bad rule set");
	so.ruleset = TABBY_SONG_RULES_DEFAULT;
	for (k = 1; k < 20; k++) {
		cnt.calls = 0;
		cnt.fail_at = (unsigned long)k;
		if (tabby_song_create_empty(&so, &song) == TABBY_SONG_OK)
			break;
		CHECK(!song.sequence && !cnt.live, "empty song, allocation %d", k);
	}
	cnt.fail_at = 0;
	CHECK(k > 3 && k < 20, "%d allocations", k);
	{
		const struct tabby_song_settings *st = tabby_song_sequence_settings(song.sequence);
		uint32_t length;

		tabby_song_sequence_orders(song.sequence, &length);
		CHECK(tabby_song_sequence_profile(song.sequence)->format == TABBY_SONG_FORMAT_IT
			&& st->flags == TABBY_SONG_LINEAR && st->speed == 6 && st->tempo == 125 && st->global_volume == 128
			&& st->mixing_volume == 48 && st->pan_separation == 128 && !length
			&& !tabby_song_sequence_pattern_slots(song.sequence) && !tabby_song_bank_count(song.bank)
			&& !tabby_song_instruments_count(song.instruments) && !tabby_song_sequence_identity(song.sequence)
			&& tabby_song_sequence_bank(song.sequence) == song.bank, "empty song's values");
	}
	/* nothing to play ends at once, under every rule set */
	for (k = 0; k < RULES; k++) {
		p = player_on(&song, rules[k].ruleset, 0, &al);
		CHECK(p && tabby_player_render(p, buf, 512, TABBY_PLAYER_FLOAT) == 0 && tabby_player_ended(p),
			"%s: an empty song plays", rules[k].name);
		tabby_player_destroy(p);
	}

	CHECK(tabby_edit_begin(NULL, song.sequence) == TABBY_SONG_ERR_ARGUMENT
		&& tabby_edit_begin(&e, NULL) == TABBY_SONG_ERR_ARGUMENT && !e, "begin's arguments");
	p = player_on(&song, TABBY_SONG_RULES_IT, 0, &al);
	CHECK(tabby_edit_begin(&e, song.sequence) == TABBY_SONG_OK, "begin");
	/* one edit at a time, on anything the sequence shares */
	CHECK(tabby_edit_begin(&e2, song.sequence) == TABBY_SONG_ERR_BUSY && !e2, "a second edit");
	CHECK(tabby_song_create_empty(&so, &other) == TABBY_SONG_OK, "another song");
	tabby_song_sequence_bind(other.sequence, other.instruments, song.bank);
	CHECK(tabby_edit_begin(&e2, other.sequence) == TABBY_SONG_ERR_BUSY, "an edit through a shared bank");
	tabby_player_options_default(&po);
	po.ruleset = TABBY_SONG_RULES_IT;
	po.allocator = &al;
	CHECK(tabby_player_create(&q, song.sequence, &po) == TABBY_PLAYER_ERR_BUSY && !q, "create during an edit");
	CHECK(tabby_player_create(&q, other.sequence, &po) == TABBY_PLAYER_ERR_BUSY, "create on the shared bank");
	CHECK(tabby_player_rebind(p) == TABBY_PLAYER_ERR_BUSY && tabby_player_set_options(p, &po) == TABBY_PLAYER_ERR_BUSY,
		"rebind and options during an edit");
	tabby_song_release(&other);

	/* the same grid for the same pattern, and reads see the old song */
	CHECK(tabby_edit_commit(e) == TABBY_SONG_ERR_BUSY, "commit before prepare");
	cells = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	CHECK(cells && tabby_edit_pattern(e, 0, 64, TABBY_FORM_IT) == cells, "the same grid");
	if (!cells)
		return;
	cells[5 * 64 + 9].note = 61;
	cells[5 * 64 + 9].instrument = 3;
	CHECK(tabby_song_pattern_rows(song.sequence, 0) == -1, "a staged pattern is visible");
	CHECK(tabby_edit_orders(e, orders, 2, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER) == TABBY_SONG_OK
		&& tabby_edit_identity(e, 77) == TABBY_SONG_OK, "staging");
	CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK && tabby_edit_prepare(e) == TABBY_SONG_ERR_BUSY, "prepare");
	CHECK(!tabby_edit_pattern(e, 0, 0, 0) && tabby_edit_pattern_remove(e, 0) == TABBY_SONG_ERR_BUSY
		&& tabby_edit_orders(e, orders, 1, 0, 0) == TABBY_SONG_ERR_BUSY
		&& tabby_edit_restart_rewrite(e) == TABBY_SONG_ERR_BUSY && tabby_edit_identity(e, 1) == TABBY_SONG_ERR_BUSY,
		"staging after prepare");
	CHECK(tabby_song_pattern_rows(song.sequence, 0) == -1, "a prepared pattern is visible");
	cnt.calls = 0;
	CHECK(tabby_edit_commit(e) == TABBY_SONG_OK && tabby_edit_commit(e) == TABBY_SONG_ERR_BUSY && !cnt.calls, "commit");
	tabby_edit_end(e);
	{
		struct tabby_song_cell c;

		tabby_song_cell_get(song.sequence, 0, 5, 9, &c);
		CHECK(tabby_song_pattern_rows(song.sequence, 0) == 64 && c.note == 61 && c.instrument == 3
			&& tabby_song_sequence_identity(song.sequence) == 77, "the committed song");
	}
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	CHECK(tabby_player_render(p, buf, 512, TABBY_PLAYER_FLOAT) == 512, "the committed song plays");

	/* errors stick, and leave the song alone */
#define REFUSED(call, err) do { \
		CHECK(tabby_edit_begin(&e, song.sequence) == TABBY_SONG_OK, "begin"); \
		cells = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE); \
		call; \
		CHECK(tabby_edit_prepare(e) == (err), #call); \
		CHECK(tabby_edit_commit(e) == TABBY_SONG_ERR_BUSY, #call ": commit"); \
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == (err), #call ": apply"); \
	} while (0)
	REFUSED(tabby_edit_pattern(e, 240, 0, 0), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_pattern(e, 1, 65536, 0), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_pattern(e, 1, 1, 2), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_pattern(e, 0, 32, 0), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_orders(e, orders, 257, 0, 0), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_orders(e, orders, 1, 0, 2), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(tabby_edit_restart_rewrite(e), TABBY_SONG_ERR_ARGUMENT);
	REFUSED(cells[0].note = 121, TABBY_SONG_ERR_ARGUMENT);
	REFUSED(cells[0].instrument = 256, TABBY_SONG_ERR_ARGUMENT);
	REFUSED(cells[0].type[0] = TABBY_CMD_IT_A, TABBY_SONG_ERR_ARGUMENT);
	REFUSED(cells[0].type[1] = TABBY_CMD_XM_FX, TABBY_SONG_ERR_ARGUMENT);
	REFUSED(cells[0].type[2] = TABBY_CMD_IT_A, TABBY_SONG_ERR_ARGUMENT);
#undef REFUSED
	CHECK(tabby_song_pattern_rows(song.sequence, 0) == 64, "a refused edit changed the song");
	/* an edit given up after prepare changes nothing */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_pattern_remove(e, 0);
	CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "prepare a removal");
	tabby_edit_end(e);
	CHECK(tabby_song_pattern_rows(song.sequence, 0) == 64, "an abandoned edit changed the song");
	tabby_player_destroy(p);
	tabby_song_release(&song);
	CHECK(cnt.live == 0, "%lu bytes left", (unsigned long)cnt.live);
}

/* ------------------------------------------------------------------------ */
/* Positions, on songs of short patterns: the rows a player goes through */

struct script {
	struct tabby_song song;
	tabby_player *p;
	tabby_event_ring *ring;
	char rows[512];
};

/* count patterns of 4 rows at speed 1, played in order, each naming itself by
 * a note */
static void script_open(struct script *s, int ruleset, int count, int loops)
{
	struct tabby_song_options so;
	struct tabby_player_options po;
	tabby_edit *e;
	uint8_t orders[16];
	int i;

	memset(s, 0, sizeof(*s));
	tabby_song_options_default(&so);
	tabby_song_create_empty(&so, &s->song);
	tabby_edit_begin(&e, s->song.sequence);
	for (i = 0; i < count; i++) {
		struct tabby_song_cell *c = tabby_edit_pattern(e, (uint32_t)i, 4, TABBY_FORM_IT);

		c[0].note = (uint16_t)(30 + i);
		c[0].instrument = 1;
		c[0].type[1] = TABBY_CMD_IT_LETTER('A');
		c[0].param[1] = 1;
		orders[i] = (uint8_t)i;
	}
	tabby_edit_orders(e, orders, (uint32_t)count, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script song");
	tabby_event_ring_create(&s->ring, 1024, NULL);
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 8000;
	po.loops = loops;
	po.events = s->ring;
	po.row_events = 1;
	CHECK(tabby_player_create(&s->p, s->song.sequence, &po) == TABBY_PLAYER_OK, "script player");
}

/* Plays n rows, a tick of 160 frames each, and appends "order.row" */
static void script_rows(struct script *s, int n)
{
	static float buf[2 * 160];
	struct tabby_event ev;

	while (n--) {
		const size_t got = tabby_player_render(s->p, buf, 160, TABBY_PLAYER_FLOAT);

		while (tabby_event_ring_pop(s->ring, &ev)) {
			char t[32];

			if (ev.type == TABBY_EVENT_SONG_ROW)
				snprintf(t, sizeof(t), "%u.%u ", ev.id, ev.asset);
			else if (ev.type == TABBY_EVENT_SONG_END)
				snprintf(t, sizeof(t), "end ");
			else
				snprintf(t, sizeof(t), "wrap ");
			if (strlen(s->rows) + strlen(t) < sizeof(s->rows))
				strcat(s->rows, t);
		}
		if (got < 160)
			break;
	}
}

static void script_close(struct script *s, const char *what, const char *rule, const char *want)
{
	CHECK(!strcmp(s->rows, want), "%s, %s:\n  got  %s\n  want %s", rule, what, s->rows, want);
	tabby_player_destroy(s->p);
	tabby_event_ring_destroy(s->ring);
	tabby_song_release(&s->song);
}

static void script_orders(struct script *s, const char *orders, int position)
{
	uint8_t o[16];
	uint32_t n = 0;
	tabby_edit *e;

	for (; *orders; orders++)
		o[n++] = (uint8_t)(*orders == '+' ? 254 : *orders == '-' ? 255 : *orders - '0');
	tabby_edit_begin(&e, s->song.sequence);
	tabby_edit_orders(e, o, n, TABBY_FORM_IT, position);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script orders");
}

static void script_resize(struct script *s, uint32_t pattern, uint32_t rows)
{
	tabby_edit *e;

	tabby_edit_begin(&e, s->song.sequence);
	if (rows)
		tabby_edit_pattern(e, pattern, rows, TABBY_FORM_IT);
	else
		tabby_edit_pattern_remove(e, pattern);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script resize");
}

static void position(int n, char **files)
{
	struct script s;
	int k;

	(void)n;
	(void)files;
	for (k = 0; k < RULES; k++) {
		const int r = rules[k].ruleset;
		const char *const name = rules[k].name;

		script_open(&s, r, 3, 0);
		script_rows(&s, 20);
		script_close(&s, "unedited", name, "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 end ");

		/* The IT rules end a song when it comes back to a row it has played, so
		 * once it wraps they still play an order that wasn't there before, and
		 * the whole song again where the marks were cleared.
		 *
		 * An order inserted above: the number stays, so the pattern plays again */
		script_open(&s, r, 3, 0);
		script_rows(&s, 6);
		script_orders(&s, "2012", TABBY_KEEP_ORDER_NUMBER);
		script_rows(&s, 20);
		script_close(&s, "insert, keep", name,
			r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 3.0 3.1 3.2 3.3 0.0 0.1 0.2 0.3 1.0 1.1 end "
			: "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 3.0 3.1 3.2 3.3 end ");

		/* or play moves with the music */
		script_open(&s, r, 3, 0);
		script_rows(&s, 6);
		script_orders(&s, "2012", TABBY_FOLLOW_MUSIC);
		script_rows(&s, 20);
		script_close(&s, "insert, follow", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 1.0 1.1 2.2 2.3 3.0 3.1 3.2 3.3 0.0 0.1 0.2 0.3 end "
			: "0.0 0.1 0.2 0.3 1.0 1.1 2.2 2.3 3.0 3.1 3.2 3.3 end ");

		/* an order taken out above */
		script_open(&s, r, 3, 0);
		script_rows(&s, 6);
		script_orders(&s, "12", TABBY_FOLLOW_MUSIC);
		script_rows(&s, 20);
		script_close(&s, "delete, follow", name, "0.0 0.1 0.2 0.3 1.0 1.1 0.2 0.3 1.0 1.1 1.2 1.3 end ");

		/* the playing order's entry changes: the pattern plays to its end */
		script_open(&s, r, 3, 0);
		script_resize(&s, 0, 6);
		script_rows(&s, 8);
		script_orders(&s, "002", TABBY_KEEP_ORDER_NUMBER);
		script_rows(&s, 30);
		script_close(&s, "replaced entry", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 0.4 0.5 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 0.0 0.1 0.2 0.3 0.4 0.5 1.0 1.1 end "
			: "0.0 0.1 0.2 0.3 0.4 0.5 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 end ");

		/* the list ends before the playing order */
		script_open(&s, r, 3, 0);
		script_rows(&s, 10);
		script_orders(&s, "0", TABBY_KEEP_ORDER_NUMBER);
		script_rows(&s, 6);
		script_close(&s, "shorter list", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 0.0 0.1 0.2 0.3 "
			: "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 end ");

		/* the playing pattern gets shorter than its row, longer, and goes away */
		script_open(&s, r, 3, 0);
		script_rows(&s, 7);
		script_resize(&s, 1, 2);
		script_rows(&s, 20);
		script_close(&s, "shorter pattern", name, "0.0 0.1 0.2 0.3 1.0 1.1 1.2 2.0 2.1 2.2 2.3 end ");
		script_open(&s, r, 3, 0);
		script_rows(&s, 7);
		script_resize(&s, 1, 6);
		script_rows(&s, 20);
		script_close(&s, "longer pattern", name, "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 1.4 1.5 2.0 2.1 2.2 2.3 end ");
		script_open(&s, r, 3, 0);
		script_rows(&s, 10);
		script_resize(&s, 0, 0);
		script_rows(&s, 3);
		script_close(&s, "a played pattern removed", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 0.0 "
			: "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 2.0 2.1 2.2 2.3 end ");

		/* skip and end markers */
		script_open(&s, r, 3, 0);
		script_rows(&s, 2);
		script_orders(&s, "0+1-2", TABBY_KEEP_ORDER_NUMBER);
		script_rows(&s, 20);
		script_close(&s, "markers", name, "0.0 0.1 0.2 0.3 2.0 2.1 2.2 2.3 end ");

		/* before anything has played, the player starts on the new song */
		script_open(&s, r, 3, 0);
		script_orders(&s, "21", TABBY_KEEP_ORDER_NUMBER);
		script_rows(&s, 20);
		script_close(&s, "before playing", name, "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 end ");
	}
}

/* ------------------------------------------------------------------------ */
/* Edits that change nothing */

static const size_t call_sizes[] = { 1, 7, 512, 997, 4096 };
#define CALL_SIZES 5

/* A song with a Bxx in it. Those go to an order by its number, so another order in the
 * list changes where they go. */
static int has_jump(const tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	struct tabby_song_cell cell;
	uint32_t p, c;
	int32_t row;

	for (p = 0; p < slots; p++)
		for (row = 0; row < tabby_song_pattern_rows(q, p); row++)
			for (c = 0; c < 64; c++) {
				tabby_song_cell_get(q, p, (uint32_t)row, c, &cell);
				if (cell.type[1] == TABBY_CMD_IT_A + 1)
					return 1;
			}
	return 0;
}

static void same(int n, char **files)
{
	unsigned long songs = 0, commits = 0;
	int i, k, form, m;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++)
			for (form = 0; form < 2; form++) {
				struct tabby_song a, b;
				tabby_player *pa = open_song(files[i], rules[k].ruleset, form ? -1 : 0, &a), *pb;
				const size_t call = call_sizes[songs % CALL_SIZES];
				const int calls = call < 512 ? 3000 : 120;

				if (!pa)
					continue;
				pb = open_song(files[i], rules[k].ruleset, form ? -1 : 0, &b);
				songs++;
				for (m = 0; m < calls; m++) {
					if (m % (calls / 6) == (int)(songs % 7)) {
						tabby_edit *e;
						int err;

						CHECK(tabby_edit_begin(&e, b.sequence) == TABBY_SONG_OK, "begin");
						/* even: the whole song staged as it is. odd: its order list */
						if ((m / (calls / 6)) & 1) {
							stage_orders(e, b.sequence, (int)(commits & 1));
						} else {
							stage_all(e, b.sequence, TABBY_FORM_SOURCE);
							if (form)
								stage_orders(e, b.sequence, TABBY_KEEP_ORDER_NUMBER);
						}
						err = tabby_edit_apply(e, NULL, NULL, NULL);
						CHECK(err == TABBY_SONG_OK, "%s: staging a copy gave %d", files[i], err);
						commits++;
					}
					if (!same_call(pa, pb, call)) {
						CHECK(0, "%s %s: a copy changed call %d of %lu frames", files[i], rules[k].name, m,
							(unsigned long)call);
						break;
					}
				}
				/* and the seeks read the same song */
				CHECK(tabby_player_seek(pa, 0, 3, TABBY_SEEK_PLAYTHROUGH) == tabby_player_seek(pb, 0, 3,
					TABBY_SEEK_PLAYTHROUGH) && same_call(pa, pb, 4096), "%s %s: a seek after", files[i], rules[k].name);
				tabby_player_destroy(pa);
				tabby_player_destroy(pb);
				tabby_song_release(&a);
				tabby_song_release(&b);
				if (bad > 20)
					return;
			}
	/* an order put in above the playing one and taken out again later */
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, 0, &a), *pb;
			struct tabby_player_position pos;
			uint8_t list[257];
			uint32_t length;
			const uint8_t *orders;
			int format;

			if (!pa)
				continue;
			pb = open_song(files[i], rules[k].ruleset, 0, &b);
			format = tabby_song_sequence_profile(b.sequence)->format;
			orders = tabby_song_sequence_orders(b.sequence, &length);
			if ((format == TABBY_SONG_FORMAT_IT || format == TABBY_SONG_FORMAT_S3M) && length < 200
			    && !has_jump(b.sequence)) {
				list[0] = 254;
				memcpy(list + 1, orders, length);
				for (m = 0; m < 60; m++) {
					const int step = m == 7 ? 1 : m == 31 ? 2 : 0;

					if (step) {
						tabby_edit *e;

						tabby_edit_begin(&e, b.sequence);
						tabby_edit_orders(e, step == 1 ? list : list + 1, step == 1 ? length + 1 : length,
							TABBY_FORM_SOURCE, TABBY_FOLLOW_MUSIC);
						CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "insert");
						tabby_player_position(pa, &pos);
					}
					if (!same_call(pa, pb, 1024)) {
						CHECK(0, "%s %s: an inserted order changed call %d", files[i], rules[k].name, m);
						break;
					}
				}
			}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	if (!bad)
		printf("     %lu songs, %lu commits\n", songs, commits);
}

/* ------------------------------------------------------------------------ */
/* Edited into a song, against importing that song */

/* Makes the song another one: patterns emptied, resized or gone, a new list */
static void wreck(tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	uint8_t list[3] = { 0, 0, 0 };
	tabby_edit *e;
	uint32_t p;

	tabby_edit_begin(&e, q);
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);

		if (rows <= 0)
			continue;
		if (p % 3 == 2) {
			tabby_edit_pattern_remove(e, p);
		} else {
			const uint32_t longer = (uint32_t)rows + 9;
			const int fits = longer <= row_limit(q, TABBY_FORM_SOURCE);
			struct tabby_song_cell *c = tabby_edit_pattern(e, p, p % 3 && fits ? longer : 0, TABBY_FORM_SOURCE);

			memset(c, 0, sizeof(*c) * 64 * (size_t)rows);
		}
	}
	tabby_edit_orders(e, list, 3, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "wreck");
}

/* Edits q until it has the patterns and orders of the song like */
static int restore(tabby_song_sequence *q, const tabby_song_sequence *like)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(like);
	tabby_edit *e;
	uint32_t p, r, c;

	tabby_edit_begin(&e, q);
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(like, p);
		struct tabby_song_cell *grid;

		if (rows <= 0) {
			if (tabby_song_pattern_rows(q, p) > 0)
				tabby_edit_pattern_remove(e, p);
			continue;
		}
		grid = tabby_edit_pattern(e, p, (uint32_t)rows, TABBY_FORM_SOURCE);
		for (r = 0; grid && r < (uint32_t)rows; r++)
			for (c = 0; c < 64; c++)
				tabby_song_cell_get(like, p, r, c, &grid[(size_t)r * 64 + c]);
	}
	stage_orders(e, like, TABBY_KEEP_ORDER_NUMBER);
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static void fresh(int n, char **files)
{
	unsigned long songs = 0;
	int i, k, m;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, 0, &a), *pb, *late;
			uint32_t length, zero_rows = 0, p;

			if (!pa)
				continue;
			/* a pattern stored with 0 rows is something no edit makes */
			for (p = 0; p < tabby_song_sequence_pattern_slots(a.sequence); p++)
				zero_rows += tabby_song_pattern_rows(a.sequence, p) == 0;
			tabby_song_sequence_orders(a.sequence, &length);
			if (zero_rows || import(files[i], rules[k].ruleset, NULL, &b) != TABBY_SONG_OK) {
				tabby_player_destroy(pa);
				tabby_song_release(&a);
				continue;
			}
			songs++;
			/* a player made on the wreck, and one that's there for both edits */
			late = player_on(&b, rules[k].ruleset, 0, NULL);
			wreck(b.sequence);
			pb = player_on(&b, rules[k].ruleset, 0, NULL);
			CHECK(pb && late && restore(b.sequence, a.sequence) == TABBY_SONG_OK, "%s: restore", files[i]);
			for (m = 0; m < 100 && pb && late; m++) {
				static float x[2 * 1500], y[2 * 1500], z[2 * 1500];
				const size_t got = tabby_player_render(pa, x, 1500, TABBY_PLAYER_FLOAT);

				if (tabby_player_render(pb, y, 1500, TABBY_PLAYER_FLOAT) != got || memcmp(x, y, got * 8)
				    || tabby_player_render(late, z, 1500, TABBY_PLAYER_FLOAT) != got || memcmp(x, z, got * 8)) {
					CHECK(0, "%s %s: the edited song differs in call %d", files[i], rules[k].name, m);
					break;
				}
			}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_player_destroy(late);
			tabby_song_release(&a);
			tabby_song_release(&b);
			if (bad > 20)
				return;
		}
	/* the rest of the song, edited while its first pattern plays */
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, 0, &a), *pb;
			struct tabby_player_position pos;
			const uint8_t *orders;
			tabby_edit *e;
			uint32_t length, p, r, c;
			int32_t rows;
			int first, count;

			if (!pa)
				continue;
			pb = open_song(files[i], rules[k].ruleset, 0, &b);
			/* the first call finds the first pattern */
			CHECK(same_call(pa, pb, 100), "%s: the first call", files[i]);
			tabby_player_position(pa, &pos);
			orders = tabby_player_orders(pa, &count);
			first = count && pos.order < count ? orders[pos.order] : -1;
			tabby_song_sequence_orders(b.sequence, &length);
			/* every note after the first pattern goes up and comes back */
			for (m = 0; m < 2 && first >= 0; m++) {
				tabby_edit_begin(&e, b.sequence);
				for (p = 0; p < tabby_song_sequence_pattern_slots(b.sequence); p++) {
					struct tabby_song_cell *g;

					rows = tabby_song_pattern_rows(b.sequence, p);
					if (rows <= 0 || (int)p == first)
						continue;
					g = tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE);
					for (r = 0; r < (uint32_t)rows; r++)
						for (c = 0; c < 64; c++) {
							struct tabby_song_cell *x = &g[(size_t)r * 64 + c];

							if (x->note >= 40 && x->note < 80)
								x->note = (uint16_t)(119 - x->note);
						}
				}
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: turn", files[i]);
				if (!m) {
					/* plays a while in between */
					for (r = 0; r < 5; r++)
						CHECK(same_call(pa, pb, 700), "%s %s: rows before the edit", files[i], rules[k].name);
					tabby_player_position(pa, &pos);
				}
			}
			for (m = 0; m < 80 && pos.order < count && orders[pos.order] == first; m++)
				if (!same_call(pa, pb, 1500)) {
					CHECK(0, "%s %s: the edited rest differs in call %d", files[i], rules[k].name, m);
					break;
				}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_song_release(&a);
			tabby_song_release(&b);
			if (bad > 20)
				return;
		}
	if (!bad)
		printf("     %lu songs\n", songs);
}

/* ------------------------------------------------------------------------ */
/* The IT form */

/* Converts the whole song: the restart jump first, then every pattern */
static int convert(tabby_song_sequence *q, int with_restart)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	tabby_edit *e;
	uint32_t p;

	tabby_edit_begin(&e, q);
	if (with_restart)
		tabby_edit_restart_rewrite(e);
	for (p = 0; p < slots; p++)
		if (tabby_song_pattern_rows(q, p) > 0)
			tabby_edit_pattern(e, p, 0, TABBY_FORM_IT);
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

/* What BASS makes of a source cell and of the cell it converts to */
struct both {
	struct tabby_song_cell source, it_form;
	struct tabby_bass_cell from_source, from_it;
};

static int bass_cells_equal(const struct tabby_bass_cell *a, const struct tabby_bass_cell *b)
{
	int i;

	if (a->note != b->note || a->instrument != b->instrument || a->count != b->count)
		return 0;
	for (i = 0; i < a->count; i++)
		if (a->cmd[i] != b->cmd[i] || a->param[i] != b->param[i])
			return 0;
	return 1;
}

/* Calls fn for every cell of the song that BASS plays differently once it's
 * in the IT form; returns how many there are */
static unsigned long differing(const struct tabby_song *a, const struct tabby_song *b, int ruleset,
	void (*fn)(const struct both *c, int format))
{
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	unsigned long count = 0;
	uint32_t p, r, c;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_bass_derive(a->sequence, ruleset, &mem, &x) != 0)
		return 0;
	if (tabby_bass_derive(b->sequence, ruleset, &mem, &y) != 0) {
		tabby_bass_free(&x);
		return 0;
	}
	for (p = 0; p < x.rows_count && p < y.rows_count; p++)
		for (r = 0; r < x.rows[p]; r++) {
			struct tabby_bass_cell cx[64], cy[64];

			tabby_bass_row(&x, a->sequence, p, r, cx);
			tabby_bass_row(&y, b->sequence, p, r, cy);
			for (c = 0; c < 64; c++) {
				struct both t;

				if (bass_cells_equal(&cx[c], &cy[c]))
					continue;
				count++;
				if (!fn)
					continue;
				tabby_song_cell_get(a->sequence, p, r, c, &t.source);
				tabby_song_cell_get(b->sequence, p, r, c, &t.it_form);
				t.from_source = cx[c];
				t.from_it = cy[c];
				fn(&t, tabby_song_sequence_profile(a->sequence)->format);
			}
		}
	tabby_bass_free(&x);
	tabby_bass_free(&y);
	return count;
}

/* Defined with the tests that made them */
static void instrument_song(struct tabby_song *song, int ruleset);
static int voice_after(tabby_player *p, size_t frames, struct tabby_player_voice *v);

/* The six commands an IT song's cells can have with XM's types (SPEC-edit 3.2) */
static void xm_commands(int ruleset, const char *r)
{
	static const struct { int slot; unsigned type; int param; int ok; } tries[] = {
		{ 0, TABBY_CMD_XM_VIBRATO_SPEED, 9, 1 }, { 0, TABBY_CMD_XM_PAN_SLIDE_LEFT, 3, 1 },
		{ 0, TABBY_CMD_XM_PAN_SLIDE_RIGHT, 3, 1 }, { 1, TABBY_CMD_XM_EFFECT(12), 200, 1 },
		{ 1, TABBY_CMD_XM_EFFECT(20), 3, 1 }, { 1, TABBY_CMD_XM_EFFECT(21), 50, 1 },
		{ 1, TABBY_CMD_XM_VIBRATO_SPEED, 1, 0 }, { 0, TABBY_CMD_XM_EFFECT(12), 1, 0 },
		{ 0, TABBY_CMD_XM_VOLUME, 1, 0 }, { 0, TABBY_CMD_XM_VIBRATO, 1, 0 }, { 0, TABBY_CMD_XM_TONE_PORTAMENTO, 1, 0 },
		{ 1, TABBY_CMD_XM_EFFECT(10), 1, 0 }, { 0, TABBY_CMD_IT_NOTE_SLIDE_UP, 0x11, 0 },
	};
	const size_t tick = 882, row = 6 * tick;
	struct tabby_player_voice v, was;
	size_t i;
	int form, bass = ruleset != TABBY_SONG_RULES_IT;

	for (i = 0; i < sizeof(tries) / sizeof(tries[0]); i++)
		for (form = 0; form < 2; form++) {
			struct tabby_song song;
			tabby_player *p;
			tabby_edit *e;
			struct tabby_song_cell *c;
			int err, on;

			instrument_song(&song, ruleset);
			tabby_edit_begin(&e, song.sequence);
			/* volume 64 down to 0 over 100 ticks, for the envelope position */
			tabby_edit_instrument(e, 1)->env[0].values[1] = 0;
			c = tabby_edit_pattern(e, 0, 0, form ? TABBY_FORM_IT : TABBY_FORM_SOURCE);
			c[64 * 2].type[tries[i].slot] = (uint16_t)tries[i].type;
			c[64 * 2].param[tries[i].slot] = (uint8_t)tries[i].param;
			err = tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(err == (tries[i].ok ? TABBY_SONG_OK : TABBY_SONG_ERR_ARGUMENT), "%s: XM command %u gave %d", r,
				(unsigned)i, err);
			p = player_on(&song, ruleset, 0, NULL);
			voice_after(p, 2 * row - 10, &was);
			on = voice_after(p, row, &v);
			if (tries[i].type == TABBY_CMD_XM_PAN_SLIDE_LEFT)
				CHECK(on == 1 && v.pan < was.pan, "%s: a pan slide left goes from %d to %d", r, was.pan, v.pan);
			else if (tries[i].type == TABBY_CMD_XM_PAN_SLIDE_RIGHT)
				CHECK(on == 1 && v.pan > was.pan, "%s: a pan slide right goes from %d to %d", r, was.pan, v.pan);
			else if (tries[i].type == TABBY_CMD_XM_EFFECT(12) && tries[i].slot)
				CHECK(on == 1 && v.volume == 64, "%s: volume 200 is %d", r, v.volume);
			else if (tries[i].type == TABBY_CMD_XM_EFFECT(20))
				CHECK(!on || v.flags & TABBY_VOICE_RELEASED, "%s: key off", r);
			else if (tries[i].type == TABBY_CMD_XM_EFFECT(21))
				CHECK(on == 1 && v.envelope[0] >= 50, "%s: the envelope goes to %d", r, v.envelope[0]);
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	/* BASS's numbers for them */
	{
		static const uint8_t want[6][2] = { { 0x1F, 9 }, { 0x1B, 0x03 }, { 0x1B, 0x30 }, { 0x0F, 200 }, { 0x18, 3 }, { 0x19, 50 } };
		struct tabby_bass_kind k;
		struct tabby_bass_cell out;
		struct tabby_song_cell in;

		memset(&k, 0, sizeof(k));
		k.source = TABBY_SONG_FORMAT_IT;
		k.flags = TABBY_BF_IT | TABBY_BF_NOT_XM;
		for (i = 0; i < 6; i++) {
			memset(&in, 0, sizeof(in));
			in.type[tries[i].slot] = (uint16_t)tries[i].type;
			in.param[tries[i].slot] = (uint8_t)tries[i].param;
			tabby_bass_note_cell(&k, &in, &out);
			CHECK(out.count == 1 && out.cmd[0] == want[i][0] && out.param[0] == want[i][1],
				"XM command %u is BASS's %02X with %d", (unsigned)i, out.cmd[0], out.param[0]);
		}
	}
	/* in an IT song key off at tick 0 only counts under the IT rules */
	{
		struct tabby_song song;
		tabby_player *p;
		tabby_edit *e;

		instrument_song(&song, ruleset);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE)[64 * 2].type[1] = TABBY_CMD_XM_EFFECT(20);
		tabby_edit_apply(e, NULL, NULL, NULL);
		p = player_on(&song, ruleset, 0, NULL);
		form = voice_after(p, 4 * row, &v) == 1 && !(v.flags & TABBY_VOICE_RELEASED);
		CHECK(form == bass, "%s: key off at tick 0", r);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* The edit the slide-* files need: a file has no code for note slides, so it has Y and Z where
 * they go. Or clears those effects. */
static int note_slides(tabby_song_sequence *q, int form, int clear)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	tabby_edit *e;
	uint32_t p;
	int32_t k;

	if (tabby_edit_begin(&e, q) != TABBY_SONG_OK)
		return -1;
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);
		struct tabby_song_cell *c = rows > 0 ? tabby_edit_pattern(e, p, 0, form) : NULL;

		for (k = 0; c && k < 64 * rows; k++) {
			const unsigned type = c[k].type[1];

			if (type != TABBY_CMD_IT_Z && type != TABBY_CMD_IT_Z - 1)
				continue;
			c[k].type[1] = clear ? TABBY_CMD_NONE : type == TABBY_CMD_IT_Z ? TABBY_CMD_IT_NOTE_SLIDE_DOWN
				: TABBY_CMD_IT_NOTE_SLIDE_UP;
			if (clear)
				c[k].param[1] = 0;
		}
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

/* Whether two songs play the same from their starts to their ends, or for a minute */
static int plays_alike(const struct tabby_song *a, const struct tabby_song *b, int ruleset)
{
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);
	int m, same = p && q;

	for (m = 0; same && m < 1300 && !(tabby_player_ended(p) && tabby_player_ended(q)); m++)
		same = same_call(p, q, 2048);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	return same;
}

/* Puts what an OKT song plays into a new IT song: samples, settings, orders and patterns */
static int into_it_song(tabby_song_sequence *from, struct tabby_song *to, int ruleset, unsigned long *slides)
{
	const tabby_song_bank *bank = tabby_song_sequence_bank(from);
	const uint32_t slots = tabby_song_sequence_pattern_slots(from);
	struct tabby_song_options so;
	tabby_edit *e, *read;
	uint32_t n, length;
	const uint8_t *orders = tabby_song_sequence_orders(from, &length);
	int error;

	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	if (tabby_song_create_empty(&so, to) != TABBY_SONG_OK)
		return -1;
	tabby_edit_begin(&read, from);
	tabby_edit_begin(&e, to->sequence);
	*tabby_edit_settings(e) = *tabby_edit_settings(read);
	for (n = 0; n < 64; n++)
		*tabby_edit_channel(e, (int)n) = *tabby_edit_channel(read, (int)n);
	memcpy(tabby_edit_macros(e), tabby_edit_macros(read), TABBY_SONG_MACROS * 32);
	for (n = 1; n <= tabby_song_bank_count(bank); n++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(bank, n);

		if (!s)
			continue;
		if (s->data)
			memcpy(tabby_edit_sample_data(e, n, s->length, s->flags & TABBY_SAMPLE_16BIT ? TABBY_DATA_16BIT : 0), s->data,
				(size_t)s->length << ((s->flags & TABBY_SAMPLE_16BIT) != 0));
		{
			struct tabby_song_sample *t = tabby_edit_sample(e, n);
			const struct tabby_song_sample was = *t;

			*t = *s;
			t->data = was.data;
			t->length = was.length;
		}
	}
	tabby_edit_orders(e, orders, length, TABBY_FORM_IT, 0);
	for (n = 0; n < slots; n++) {
		const int32_t rows = tabby_song_pattern_rows(from, n);
		const struct tabby_song_cell *in;
		int32_t k;

		if (rows <= 0)
			continue;
		in = tabby_edit_pattern(read, n, 0, TABBY_FORM_IT);
		memcpy(tabby_edit_pattern(e, n, (uint32_t)rows, n & 1 ? TABBY_FORM_IT : TABBY_FORM_SOURCE), in,
			sizeof(*in) * 64 * (size_t)rows);
		for (k = 0; k < 64 * rows; k++)
			*slides += in[k].type[1] == TABBY_CMD_IT_NOTE_SLIDE_UP || in[k].type[1] == TABBY_CMD_IT_NOTE_SLIDE_DOWN;
	}
	tabby_edit_end(read);
	error = tabby_edit_apply(e, NULL, NULL, NULL);
	return error;
}

/* Note slides in IT songs. The slide-* files have them once note_slides() has been over them,
 * and the renders of that are in it-player-test's reference list. */
static void slides(int n, char **files)
{
	static const int formats[] = { TABBY_SONG_FORMAT_IT, TABBY_SONG_FORMAT_S3M, TABBY_SONG_FORMAT_XM, TABBY_SONG_FORMAT_MOD,
		TABBY_SONG_FORMAT_MTM, TABBY_SONG_FORMAT_669, TABBY_SONG_FORMAT_STM, TABBY_SONG_FORMAT_ULT, TABBY_SONG_FORMAT_OKT,
		TABBY_SONG_FORMAT_FAR, TABBY_SONG_FORMAT_MDL, TABBY_SONG_FORMAT_PSM, TABBY_SONG_FORMAT_PSM16,
		TABBY_SONG_FORMAT_MO3 };
	unsigned long cells = 0;
	int i, k, form, slot, up, songs = 0, okt = 0;

	for (i = 0; i < (int)(sizeof(formats) / sizeof(formats[0])); i++)
		for (k = 0; k < 8; k++) {
			struct tabby_song_cell c;

			form = k & 1 ? TABBY_FORM_IT : TABBY_FORM_SOURCE;
			slot = k >> 1 & 1;
			up = k >> 2;
			memset(&c, 0, sizeof(c));
			c.type[slot] = up ? TABBY_CMD_IT_NOTE_SLIDE_UP : TABBY_CMD_IT_NOTE_SLIDE_DOWN;
			c.param[slot] = 0x11;
			CHECK(tabby_song_cell_ok(&c, formats[i], 0, form) == (slot && (form || formats[i] == TABBY_SONG_FORMAT_IT)),
				"a note slide in slot %d, form %d, format %d", slot, form, formats[i]);
		}
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			const int ruleset = rules[k].ruleset;
			struct tabby_song a, b;

			if (strstr(files[i], "/slide-") && !import(files[i], ruleset, NULL, &a)) {
				import(files[i], ruleset, NULL, &b);
				CHECK(note_slides(a.sequence, TABBY_FORM_SOURCE, 0) == TABBY_SONG_OK, "%s: the source form", files[i]);
				CHECK(note_slides(b.sequence, TABBY_FORM_IT, 0) == TABBY_SONG_OK, "%s: the IT form", files[i]);
				CHECK(plays_alike(&a, &b, ruleset), "%s %s: the forms differ", files[i], rules[k].name);
				tabby_song_release(&b);
				import(files[i], ruleset, NULL, &b);
				CHECK(note_slides(b.sequence, TABBY_FORM_SOURCE, 1) == TABBY_SONG_OK, "%s: no effects", files[i]);
				CHECK(plays_alike(&a, &b, ruleset) == (k != 0), "%s %s: note slides %s", files[i], rules[k].name,
					k ? "are heard" : "do nothing");
				songs++;
				tabby_song_release(&a);
				tabby_song_release(&b);
			} else if (strstr(files[i], ".okt") && !k && !import(files[i], ruleset, NULL, &a)) {
				unsigned long here = 0;

				CHECK(into_it_song(a.sequence, &b, ruleset, &here) == TABBY_SONG_OK, "%s: into an IT song", files[i]);
				CHECK(plays_alike(&a, &b, ruleset), "%s: plays differently in an IT song", files[i]);
				okt += here != 0;
				cells += here;
				tabby_song_release(&a);
				tabby_song_release(&b);
			}
		}
	/* down past the lowest note there's no pitch */
	{
		struct tabby_song song;
		struct tabby_song_cell *c;
		tabby_player *p;
		tabby_edit *e;
		static float x[2 * 8192];
		int m, sound = 0;

		instrument_song(&song, TABBY_SONG_RULES_IT);
		tabby_edit_begin(&e, song.sequence);
		c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		c[0].note = 40;
		c[64].type[1] = TABBY_CMD_IT_NOTE_SLIDE_DOWN;
		c[64].param[1] = 0x1F;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "a slide past the lowest note");
		p = player_on(&song, TABBY_SONG_RULES_IT, 0, NULL);
		tabby_player_render(p, x, 6 * 882, TABBY_PLAYER_FLOAT);
		for (m = 0; m < 2 * 882; m++)
			sound |= x[m] != 0;
		CHECK(sound, "the note before the slide is silent");
		tabby_player_render(p, x, 6 * 882 + 1000, TABBY_PLAYER_FLOAT);
		tabby_player_render(p, x, 2000, TABBY_PLAYER_FLOAT);
		for (m = 0; m < 4000 && x[m] == 0; m++)
			;
		CHECK(m == 4000, "past the lowest note it sounds");
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
	CHECK(songs && okt, "%d songs with note slides, %d OKTs", songs, okt);
	if (!bad)
		printf("     %d runs with note slides, and %lu in %d OKT songs\n", songs, cells, okt);
}

static void it_form(int n, char **files)
{
	unsigned long it = 0, bass_same = 0, bass_other = 0;
	int i, k, m, loops;

	for (k = 0; k < RULES; k++)
		xm_commands(rules[k].ruleset, rules[k].name);
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++)
			for (loops = -1; loops < 1; loops++) {
				struct tabby_song a, b;
				tabby_player *pa = open_song(files[i], rules[k].ruleset, loops, &a), *pb;
				unsigned long cells = 0;
				int err;

				if (!pa)
					continue;
				if (tabby_song_sequence_profile(a.sequence)->format == TABBY_SONG_FORMAT_IT) {
					tabby_player_destroy(pa);
					tabby_song_release(&a);
					continue;
				}
				pb = open_song(files[i], rules[k].ruleset, loops, &b);
				/* BASS plays the restart order itself */
				err = convert(b.sequence, k == 0);
				CHECK(err == TABBY_SONG_OK, "%s: conversion gave %d", files[i], err);
				if (k)
					cells = differing(&a, &b, rules[k].ruleset, NULL);
				if (cells) {
					bass_other++;
				} else {
					for (m = 0; m < 150; m++)
						if (!same_call(pa, pb, 1500)) {
							CHECK(0, "%s %s: the IT form differs in call %d", files[i], rules[k].name, m);
							break;
						}
					if (k)
						bass_same++;
					else
						it++;
				}
				tabby_player_destroy(pa);
				tabby_player_destroy(pb);
				tabby_song_release(&a);
				tabby_song_release(&b);
				if (bad > 20)
					return;
			}
	CHECK(it && bass_same, "nothing converted");
	if (!bad)
		printf("     %lu runs the same under the IT rules; under BASS %lu the same, %lu with cells the form can't say\n",
			it, bass_same, bass_other);
}

/* A line per kind of cell, with the count and one example */
static struct kind {
	char key[96], example[160];
	unsigned long count;
} kinds[512];
static int nkinds;

static void bass_text(const struct tabby_bass_cell *c, char *out, size_t size)
{
	size_t n = (size_t)snprintf(out, size, "n%d i%d", c->note, c->instrument);
	int i;

	for (i = 0; i < c->count && n < size; i++)
		n += (size_t)snprintf(out + n, size - n, " %02x:%02x", c->cmd[i], c->param[i]);
}

static const char *cmd_name(unsigned type)
{
	static char t[4][16];
	static int at;
	const char *s = tabby_song_command_name(type);

	if (s)
		return s;
	at = (at + 1) & 3;
	snprintf(t[at], sizeof(t[at]), "%03x", type);
	return t[at];
}

static void note_kind(const struct both *c, int format)
{
	char key[96], x[64], y[64];
	int i;

	snprintf(key, sizeof(key), "f%d %s|%s|%s%s -> %s|%s", format, cmd_name(c->source.type[0]),
		cmd_name(c->source.type[1]), cmd_name(c->source.type[2]),
		c->from_source.note != c->from_it.note ? " note" : c->from_source.instrument != c->from_it.instrument
			? " ins" : "", cmd_name(c->it_form.type[0]), cmd_name(c->it_form.type[1]));
	for (i = 0; i < nkinds && strcmp(kinds[i].key, key); i++)
		;
	if (i == nkinds) {
		if (nkinds == 512)
			return;
		strcpy(kinds[nkinds++].key, key);
		bass_text(&c->from_source, x, sizeof(x));
		bass_text(&c->from_it, y, sizeof(y));
		snprintf(kinds[i].example, sizeof(kinds[i].example), "%02x %02x: [%s] / [%s]", c->source.param[0],
			c->source.param[1], x, y);
	}
	kinds[i].count++;
}

static void it_form_list(int n, char **files)
{
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_song a, b;

		if (import(files[i], TABBY_SONG_RULES_BASS20, NULL, &a) != TABBY_SONG_OK)
			continue;
		if (tabby_song_sequence_profile(a.sequence)->format != TABBY_SONG_FORMAT_IT
		    && tabby_bass_available(a.sequence, TABBY_SONG_RULES_BASS20) && import(files[i], TABBY_SONG_RULES_BASS20, NULL, &b) == TABBY_SONG_OK) {
			convert(b.sequence, 0);
			differing(&a, &b, TABBY_SONG_RULES_BASS20, note_kind);
			tabby_song_release(&b);
		}
		tabby_song_release(&a);
	}
	for (i = 0; i < nkinds; i++)
		printf("%7lu %-44s %s\n", kinds[i].count, kinds[i].key, kinds[i].example);
}

/* ------------------------------------------------------------------------ */
/* Samples (SPEC-edit 7) */

/* Stages sample n's waveform as it is. NULL for one without any. */
static void *stage_data(tabby_edit *e, const tabby_song_bank *bank, uint32_t n, uint32_t flags)
{
	const struct tabby_song_sample *s = tabby_song_bank_sample(bank, n);
	void *d;

	if (!s || !s->data || (s->flags & TABBY_SAMPLE_ADLIB))
		return NULL;
	flags |= (s->flags & TABBY_SAMPLE_16BIT ? TABBY_DATA_16BIT : 0) | (s->flags & TABBY_SAMPLE_STEREO ? TABBY_DATA_STEREO : 0);
	d = tabby_edit_sample_data(e, n, s->length, flags);
	if (d)
		memcpy(d, s->data, ((size_t)s->length << ((s->flags & TABBY_SAMPLE_16BIT) != 0)) * (s->flags & TABBY_SAMPLE_STEREO
			? 2 : 1));
	return d;
}

/* Voices that sound, from the snapshot */
static int look(tabby_player *p, struct tabby_player_voice *v, int max)
{
	struct tabby_player_snapshot s;

	s.size = sizeof(s);
	return tabby_player_snapshot(p, &s, v, max);
}

/* Changes to every sample that a new player hears too */
static void change_all(tabby_edit *e, const tabby_song_bank *bank, int round)
{
	const uint32_t count = tabby_song_bank_count(bank);
	uint32_t n;

	for (n = 1; n <= count + 2; n++) {
		struct tabby_song_sample *s = tabby_edit_sample(e, n);

		if (!s)
			return;
		switch ((n + (uint32_t)round) % 6) {
		case 0:
			s->volume = (uint16_t)((n % 4 ? 4 : 60) * (n * 7 % 65));
			break;
		case 1:
			s->global_volume = (uint8_t)(n * 11 % 65);
			break;
		case 2:
			s->c5speed = 6000 + n * 997 % 20000;
			break;
		case 3:
			s->flags ^= TABBY_SAMPLE_LOOP;
			s->loop_start = s->length / 4;
			s->loop_end = s->length / 2 + 2;
			break;
		case 4: {
			const uint32_t frames = 900 + n * 311 % 3000;
			int16_t *d = (int16_t *)tabby_edit_sample_data(e, n, frames, TABBY_DATA_16BIT);
			uint32_t f;

			for (f = 0; d && f < frames; f++)
				d[f] = (int16_t)(12000 * ((int)(f / 20) % 2) - 6000);
			break;
		}
		default:
			s->vib_depth = 40;
			s->vib_speed = 20;
			s->vib_rate = 30;
			s->pan = 64;
			s->flags |= TABBY_SAMPLE_PAN;
			strcpy(s->name, "edited");
			break;
		}
	}
}

/* Whether the bank's edge records are the ones its samples have */
static int edges_right(const tabby_song_bank *b)
{
	static uint8_t block[TABBY_EDGE_IT_BYTES];
	static struct tabby_edge_override ov[TABBY_EDGE_BASS_MAX];
	uint32_t i;

	for (i = 0; i < b->count; i++) {
		const struct tabby_song_sample *s = &b->samples[i];

		if (b->edge_it) {
			struct tabby_edge_it e;

			tabby_song_edge_it_fill(s, &e, block);
			if (e.bytes != b->edge_it[i].bytes || !e.loop != !b->edge_it[i].loop || !e.sus != !b->edge_it[i].sus
			    || (e.bytes && memcmp(block, b->edge_it[i].before, e.bytes) != 0))
				return 0;
		}
		if (b->edge_bass) {
			const uint32_t count = tabby_song_sample_has_edges(s) ? tabby_song_edge_bass_list(s, ov) : 0;
			uint32_t k;

			if (count != b->edge_bass[i].count)
				return 0;
			for (k = 0; k < count; k++)
				if (ov[k].frame != b->edge_bass[i].ov[k].frame || ov[k].channel != b->edge_bass[i].ov[k].channel
				    || ov[k].value != b->edge_bass[i].ov[k].value)
					return 0;
		}
	}
	return 1;
}

static void samples(int n, char **files)
{
	static float scrap[2 * 1024];
	unsigned long songs = 0;
	int i, k, m, round;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, -1, &a), *pb, *pc;
			const size_t call = call_sizes[songs % CALL_SIZES];
			const uint32_t count = pa ? tabby_song_bank_count(a.bank) : 0;
			tabby_edit *e;
			uint32_t s;

			if (!pa)
				continue;
			songs++;
			pb = open_song(files[i], rules[k].ruleset, -1, &b);
			/* the same records and the same waveforms, in memory of their own, while playing */
			for (m = 0; m < 200; m++) {
				if (m % 25 == 7) {
					tabby_edit_begin(&e, b.sequence);
					for (s = 1; s <= count; s++) {
						if (m & 1)
							stage_data(e, b.bank, s, 0);
						else
							tabby_edit_sample(e, s);
					}
					CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: staging the same samples", files[i]);
				}
				if (!same_call(pa, pb, call)) {
					CHECK(0, "%s %s: the same samples change call %d", files[i], rules[k].name, m);
					break;
				}
			}
			/* changed samples: a player that follows the edit plays as one made after it */
			for (round = 0; round < 3 && !bad; round++) {
				tabby_player *before = player_on(&b, rules[k].ruleset, -1, NULL);

				tabby_edit_begin(&e, b.sequence);
				change_all(e, b.bank, round);
				m = tabby_edit_apply(e, NULL, NULL, NULL);
				CHECK(m == TABBY_SONG_OK, "%s: changing the samples gave %d", files[i], m);
				CHECK(edges_right(b.bank), "%s %s: edge records after edit %d", files[i], rules[k].name, round);
				pc = player_on(&b, rules[k].ruleset, -1, NULL);
				for (m = 0; before && pc && m < 80; m++) {
					if (!same_call(before, pc, 1024)) {
						CHECK(0, "%s %s: after edit %d a new player differs in call %d", files[i], rules[k].name, round, m);
						break;
					}
					/* and one in the middle of the song keeps going */
					if (m < 8)
						tabby_player_render(pb, scrap, 777, TABBY_PLAYER_FLOAT);
				}
				tabby_player_destroy(before);
				tabby_player_destroy(pc);
			}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	if (!bad)
		printf("     %lu songs\n", songs);
}

/* A song of one held note on a sample made here: a ramp of 20000 points, looped from 1000
 * to 3000 */
#define RAMP 20000u
static void ramp_song(struct tabby_song *song, int ruleset)
{
	struct tabby_song_options so;
	struct tabby_song_sample *s;
	struct tabby_song_cell *c;
	const uint8_t order = 0;
	int16_t *d;
	tabby_edit *e = NULL;
	uint32_t f;

	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	CHECK(tabby_song_create_empty(&so, song) == TABBY_SONG_OK && tabby_edit_begin(&e, song->sequence) == TABBY_SONG_OK, "ramp");
	s = tabby_edit_sample(e, 1);
	s->flags = TABBY_SAMPLE_LOOP;
	s->loop_start = 1000;
	s->loop_end = 3000;
	strcpy(s->name, "ramp");
	d = (int16_t *)tabby_edit_sample_data(e, 1, RAMP, TABBY_DATA_16BIT);
	for (f = 0; f < RAMP; f++)
		d[f] = (int16_t)(1000 + f % 20000);
	c = tabby_edit_pattern(e, 0, 200, TABBY_FORM_SOURCE);
	c[0].note = 61;
	c[0].instrument = 1;
	tabby_edit_orders(e, &order, 1, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "ramp song");
}

static void loops_to(tabby_song_sequence *q, uint32_t start, uint32_t end, uint32_t flags)
{
	tabby_edit *e;
	struct tabby_song_sample *s;

	tabby_edit_begin(&e, q);
	s = tabby_edit_sample(e, 1);
	s->flags = (s->flags & ~(uint32_t)(TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG)) | flags;
	s->loop_start = start;
	s->loop_end = end;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "loop %u to %u", (unsigned)start, (unsigned)end);
}

/* Renders and gives the one voice there is; 0 when nothing sounds */
static int voice_after(tabby_player *p, size_t frames, struct tabby_player_voice *v)
{
	static float x[2 * 4096];

	while (frames) {
		const size_t n = frames < 4096 ? frames : 4096;

		tabby_player_render(p, x, n, TABBY_PLAYER_FLOAT);
		frames -= n;
	}
	return look(p, v, 1);
}

static int silent_after(tabby_player *p, size_t frames)
{
	static float x[2 * 1024];
	struct tabby_player_voice v;
	int k, loud = 0;

	voice_after(p, frames, &v);
	tabby_player_render(p, x, 1024, TABBY_PLAYER_FLOAT);
	for (k = 0; k < 2048; k++)
		loud += x[k] != 0;
	return !loud;
}

/* Loops an edit can leave without a point in them, under a playing voice: they don't count,
 * and one that starts inside the data ends with it */
static void empty_loops(int ruleset, const char *r)
{
	static const uint32_t loops[][2] = { { 0, 0 }, { 500, 500 }, { 600, 500 }, { RAMP, RAMP }, { RAMP + 5, RAMP + 9 },
		{ RAMP - 1, RAMP + 50 }, { 40, 41 }, { 0, 1 } };
	static const uint32_t kinds[] = { TABBY_SAMPLE_LOOP, TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG, TABBY_SAMPLE_SUSTAIN,
		TABBY_SAMPLE_SUSTAIN | TABBY_SAMPLE_SUS_PINGPONG };
	struct tabby_player_voice v;
	size_t i, k;

	for (i = 0; i < sizeof(loops) / sizeof(loops[0]); i++)
		for (k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			struct tabby_song song;
			struct tabby_song_sample *s;
			tabby_player *p;
			tabby_edit *e;
			int shorter;

			/* the BASS player's own check, on a record nothing has tidied */
			{
				static const int16_t data[64];
				struct tabby_song_sample raw;
				struct bass_smp smp;

				memset(&raw, 0, sizeof(raw));
				raw.data = (void *)(uintptr_t)data;
				raw.length = 64;
				raw.flags = TABBY_SAMPLE_16BIT | kinds[k];
				raw.loop_start = raw.sustain_start = loops[i][0];
				raw.loop_end = raw.sustain_end = loops[i][1];
				bass_smp_setup(&smp, &raw, 0, 0, NULL, 0);
				CHECK((!smp.loop || smp.loop_start < smp.loop_end) && (!smp.sus || smp.sus_start < smp.sus_end),
					"loop %u has no point in it", (unsigned)i);
			}
			ramp_song(&song, ruleset);
			p = player_on(&song, ruleset, 0, NULL);
			voice_after(p, 3000, &v);
			for (shorter = 0; shorter < 2; shorter++) {
				tabby_edit_begin(&e, song.sequence);
				s = tabby_edit_sample(e, 1);
				s->flags = (s->flags & ~(uint32_t)(TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG | TABBY_SAMPLE_SUSTAIN
					| TABBY_SAMPLE_SUS_PINGPONG)) | kinds[k];
				s->loop_start = s->sustain_start = loops[i][0];
				s->loop_end = s->sustain_end = loops[i][1];
				/* then only new data, which the loop can be past */
				if (shorter)
					memset(tabby_edit_sample_data(e, 1, 40, TABBY_DATA_16BIT), 1, 80);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: loop %u", r, (unsigned)i);
				if (voice_after(p, 3000, &v))
					CHECK(v.position < tabby_song_bank_sample(song.bank, 1)->length, "%s: loop %u leaves the voice at %u", r,
						(unsigned)i, (unsigned)v.position);
			}
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
}

static float peak(tabby_player *p)
{
	static float x[2 * 4096];
	float top = 0;
	int k;

	tabby_player_render(p, x, 4096, TABBY_PLAYER_FLOAT);
	for (k = 0; k < 2 * 4096; k++)
		if (x[k] > top || -x[k] > top)
			top = x[k] < 0 ? -x[k] : x[k];
	return top;
}

/* After a tone slide to another sample the voice still plays the first one, but at the
 * global volume of the second, so an edit of the second one's is heard and one of the
 * first one's isn't */
static void slid_volume(int ruleset, const char *r)
{
	struct tabby_song song[2];
	tabby_player *p[2];
	tabby_edit *e;
	float level = 0;
	int j, m;

	for (j = 0; j < 2; j++) {
		struct tabby_song_cell *c;
		int8_t *d;
		int f;

		ramp_song(&song[j], ruleset);
		tabby_edit_begin(&e, song[j].sequence);
		tabby_edit_sample(e, 1)->global_volume = 1;
		d = (int8_t *)tabby_edit_sample_data(e, 2, 1000, 0);
		for (f = 0; f < 1000; f++)
			d[f] = (int8_t)(f % 50);
		c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		c[4 * 64].note = 65;
		c[4 * 64].instrument = 2;
		c[4 * 64].type[1] = TABBY_CMD_IT_LETTER('G');
		c[4 * 64].param[1] = 8;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "slide song");
		/* otherwise the slide starts the second sample */
		song[j].sequence->settings.flags |= TABBY_SONG_COMPAT_GXX;
		p[j] = player_on(&song[j], ruleset, 0, NULL);
	}
	for (m = 0; m < 80; m++) {
		/* the second one's in both songs, and the first one's too in one of them */
		for (j = 0; j < 2 && (m == 40 || m == 60); j++) {
			tabby_edit_begin(&e, song[j].sequence);
			tabby_edit_sample(e, 2)->global_volume = m == 40 ? 32 : 60;
			if (j)
				tabby_edit_sample(e, 1)->global_volume = m == 40 ? 64 : 30;
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "global volume");
		}
		if (!same_call(p[0], p[1], 1024)) {
			CHECK(0, "%s: the global volume of a sample slid to changes call %d", r, m);
			break;
		}
		if (m == 39 || m == 59) {
			level = peak(p[0]);
			peak(p[1]);
		} else if (m == 41) {
			const float now = peak(p[0]);

			peak(p[1]);
			CHECK(now > level * 0.4f && now < level * 0.6f, "%s: half the global volume gives %f of %f", r, now, level);
		}
	}
	for (j = 0; j < 2; j++) {
		tabby_player_destroy(p[j]);
		tabby_song_release(&song[j]);
	}
}

/* What a sounding voice does (SPEC-edit 7.2) */
static void voices(int n, char **files)
{
	int k, how;

	(void)n;
	(void)files;
	for (k = 0; k < RULES; k++) {
		struct tabby_player_voice v, w;
		struct tabby_song song, other;
		const char *const r = rules[k].name;
		tabby_player *p, *q;
		tabby_preview *pool = NULL;
		struct tabby_preview_options vo;
		struct tabby_note note;
		uint32_t id;
		tabby_edit *e;
		int m, ok;

		if (k)
			slid_volume(rules[k].ruleset, r);
		empty_loops(rules[k].ruleset, r);
		/* loops */
		ramp_song(&song, rules[k].ruleset);
		p = player_on(&song, rules[k].ruleset, 0, NULL);
		CHECK(p && voice_after(p, 3000, &v) == 1 && v.position < 3000 && v.sample == 1, "%s: the note", r);
		loops_to(song.sequence, 5000, 6000, TABBY_SAMPLE_LOOP);
		for (m = 0, ok = 1; m < 40; m++)
			ok &= voice_after(p, 2000, &v) == 1 && v.position < 6000 && (m < 20 || v.position >= 5000);
		CHECK(ok, "%s: a later loop, at %u", r, (unsigned)v.position);
		loops_to(song.sequence, 100, 200, TABBY_SAMPLE_LOOP);
		CHECK(voice_after(p, 1, &v) == 1 && v.position < 200, "%s: an earlier loop, at %u", r, (unsigned)v.position);
		loops_to(song.sequence, 2000, 4000, TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG);
		for (m = 0; m < 600 && voice_after(p, 50, &v) == 1 && v.step > 0; m++)
			;
		CHECK(v.step < 0 && v.position >= 2000, "%s: never turns around, at %u", r, (unsigned)v.position);
		loops_to(song.sequence, 2000, 4000, TABBY_SAMPLE_LOOP);
		CHECK(look(p, &v, 1) == 1 && v.step > 0, "%s: still backward in a forward loop", r);
		loops_to(song.sequence, 0, 0, 0);
		CHECK(voice_after(p, 120000, &v) == 0, "%s: no loop, but the note goes on at %u", r, (unsigned)v.position);
		tabby_player_destroy(p);

		/* the global volume is heard within a tick, the default volume isn't */
		p = player_on(&song, rules[k].ruleset, 0, NULL);
		loops_to(song.sequence, 1000, 3000, TABBY_SAMPLE_LOOP);
		voice_after(p, 3000, &v);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_sample(e, 1)->volume = 40;
		tabby_edit_sample(e, 1)->c5speed = 20000;
		tabby_edit_apply(e, NULL, NULL, NULL);
		CHECK(voice_after(p, 2000, &w) == 1 && w.final_volume == v.final_volume && w.step == v.step && w.volume == v.volume,
			"%s: defaults change the note", r);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_sample(e, 1)->global_volume = 32;
		tabby_edit_apply(e, NULL, NULL, NULL);
		voice_after(p, 900, &w);
		CHECK(abs(2 * w.final_volume - v.final_volume) < 1200, "%s: half the global volume is %d of %d", r, w.final_volume,
			v.final_volume);
		tabby_player_destroy(p);
		tabby_song_release(&song);

		/* how a voice stops: asked for, without a waveform, past a shorter one's end */
		for (how = 0; how < 4; how++) {
			ramp_song(&song, rules[k].ruleset);
			if (how >= 2)
				loops_to(song.sequence, 0, 0, 0);
			p = player_on(&song, rules[k].ruleset, 0, NULL);
			voice_after(p, 9000, &v);
			tabby_edit_begin(&e, song.sequence);
			if (how == 0)
				stage_data(e, song.bank, 1, TABBY_DATA_STOP_VOICES);
			else
				CHECK(tabby_edit_sample_data(e, 1, how == 1 ? 0 : 1500, 0) != NULL, "%s: data", r);
			if (how == 3) {
				/* with a loop it goes on in there */
				tabby_edit_sample(e, 1)->flags |= TABBY_SAMPLE_LOOP;
				tabby_edit_sample(e, 1)->loop_end = 1500;
			}
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: stop %d", r, how);
			CHECK(look(p, &v, 1) == (how == 3), "%s: stop %d: %d voices", r, how, look(p, &v, 1));
			CHECK(how == 3 ? voice_after(p, 500, &v) == 1 && v.position < 1500 : silent_after(p, 4000), "%s: stop %d is heard", r,
				how);
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}

		/* a player on another sequence that shares the bank, one that was rebound to another
		 * bank with the note still playing, and a pool with a note on it */
		ramp_song(&song, rules[k].ruleset);
		ramp_song(&other, rules[k].ruleset);
		p = player_on(&other, rules[k].ruleset, 0, NULL);
		voice_after(p, 3000, &v);
		{
			struct tabby_song third;

			ramp_song(&third, rules[k].ruleset);
			tabby_song_sequence_bind(third.sequence, third.instruments, other.bank);
			q = player_on(&third, rules[k].ruleset, 0, NULL);
			voice_after(q, 3000, &v);
			tabby_song_sequence_bind(other.sequence, other.instruments, song.bank);
			CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK && look(p, &v, 1) == 1 && v.bank == other.bank, "%s: rebound", r);

			tabby_preview_options_default(&vo);
			vo.ruleset = rules[k].ruleset;
			vo.rate = 44100;
			CHECK(tabby_preview_create(&pool, &vo) == TABBY_PLAYER_OK, "%s: pool", r);
			memset(&note, 0, sizeof(note));
			note.size = sizeof(note);
			note.channel = TABBY_LANE_AUTO;
			note.cell.note = 61;
			note.sample = 1;
			note.bank = other.bank;
			CHECK(tabby_preview_note_on(pool, &note, &id) == TABBY_PLAYER_OK && id, "%s: preview", r);
			tabby_preview_render(pool, (float[2 * 2000]){ 0 }, 2000, TABBY_PLAYER_FLOAT);

			tabby_edit_begin(&e, third.sequence);
			CHECK(tabby_player_rebind(p) == TABBY_PLAYER_ERR_BUSY, "%s: a rebind while its old bank is edited", r);
			tabby_edit_end(e);
			loops_to(third.sequence, 100, 200, TABBY_SAMPLE_LOOP);
			CHECK(voice_after(p, 5, &v) == 1 && v.position < 200 && voice_after(q, 5, &v) == 1 && v.position < 200,
				"%s: the bank's other players", r);
			tabby_preview_render(pool, (float[2 * 5]){ 0 }, 5, TABBY_PLAYER_FLOAT);
			CHECK(tabby_preview_snapshot(pool, &v, 1) == 1 && v.position < 200, "%s: the pool, at %u", r, (unsigned)v.position);
			tabby_edit_begin(&e, third.sequence);
			tabby_edit_sample_data(e, 1, 0, 0);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: no waveform", r);
			CHECK(silent_after(p, 4000) && silent_after(q, 4000), "%s: a player still reads the old waveform", r);
			{
				static float x[2 * 6000];

				tabby_preview_render(pool, x, 6000, TABBY_PLAYER_FLOAT);
				CHECK(x[2 * 5999] == 0 && tabby_preview_snapshot(pool, &v, 1) == 0, "%s: the pool still reads it", r);
			}
			tabby_player_destroy(q);
			tabby_song_release(&third);
		}
		tabby_preview_destroy(pool);
		tabby_player_destroy(p);
		tabby_song_release(&other);
		tabby_song_release(&song);
	}
}

/* The song of one note with instrument 1 on it, whose volume envelope holds 64 */
static void instrument_song(struct tabby_song *song, int ruleset)
{
	struct tabby_song_instrument *in;
	tabby_edit *e;
	int k;

	ramp_song(song, ruleset);
	song->sequence->settings.flags |= TABBY_SONG_INSTRUMENTS;
	tabby_edit_begin(&e, song->sequence);
	in = tabby_edit_instrument(e, 1);
	for (k = 0; k < 120; k++)
		in->sample_map[k] = 1;
	in->flags = TABBY_INS_ENV_ON;
	in->env[0].nodes = 2;
	in->env[0].ticks[1] = 100;
	in->env[0].values[0] = in->env[0].values[1] = 64;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "instrument song");
}

#define EDIT_SONG(q, what) \
	do { \
		tabby_edit *e_; \
		struct tabby_song_settings *st; \
		struct tabby_song_channel *ch; \
		tabby_edit_begin(&e_, q); \
		st = tabby_edit_settings(e_); \
		ch = tabby_edit_channel(e_, 0); \
		what; \
		(void)st; \
		(void)ch; \
		CHECK(tabby_edit_apply(e_, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: editing the settings", r); \
	} while (0)

#define EDIT_INSTRUMENT(song, n, what) \
	do { \
		tabby_edit *e_; \
		struct tabby_song_instrument *in; \
		tabby_edit_begin(&e_, (song).sequence); \
		in = tabby_edit_instrument(e_, n); \
		what; \
		CHECK(tabby_edit_apply(e_, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: editing an instrument", r); \
	} while (0)

/* What a sounding voice does when its instrument changes (SPEC-edit 8.1) */
static void instrument_voices(int ruleset, const char *r)
{
	const size_t tick = 882;
	struct tabby_player_voice v, w;
	struct tabby_song song, other;
	tabby_player *p, *q;
	tabby_edit *e;
	int m;

	instrument_song(&song, ruleset);
	instrument_song(&other, ruleset);
	p = player_on(&song, ruleset, 0, NULL);
	q = player_on(&other, ruleset, 0, NULL);
	CHECK(voice_after(p, 30 * tick, &v) == 1 && v.instrument == 1, "%s: the note", r);
	voice_after(q, 30 * tick, &w);
	/* what counts from the next note, or never, isn't heard */
	EDIT_INSTRUMENT(song, 1, (in->nna = 2, in->sample_map[60] = 0, in->note_map[60] = 3, strcpy(in->name, "x")));
	for (m = 0; m < 5; m++)
		CHECK(same_call(p, q, 1000), "%s: the maps and the new note action change a held note", r);
	voice_after(p, 1, &v);
	/* a point dragged under the note is there a tick later, and the place stays */
	EDIT_INSTRUMENT(song, 1, (in->env[0].values[0] = 16, in->env[0].values[1] = 16));
	voice_after(p, 2 * tick, &w);
	CHECK(w.final_volume > v.final_volume / 5 && w.final_volume < v.final_volume / 3, "%s: final volume %d of %d", r,
		w.final_volume, v.final_volume);
	CHECK(w.envelope[0] == v.envelope[0] + 2, "%s: the envelope went from %d to %d", r, v.envelope[0], w.envelope[0]);
	/* halfway up a new slope at tick 50 */
	EDIT_INSTRUMENT(song, 1, (in->env[0].nodes = 3, in->env[0].ticks[1] = v.envelope[0] - 10, in->env[0].values[1] = 0,
		in->env[0].ticks[2] = v.envelope[0] + 20, in->env[0].values[2] = 64));
	voice_after(p, 3 * tick, &w);
	CHECK(w.final_volume > v.final_volume * 4 / 10 && w.final_volume < v.final_volume * 6 / 10, "%s: on the slope: %d of %d",
		r, w.final_volume, v.final_volume);
	/* shorter than the place it's at: the last point */
	EDIT_INSTRUMENT(song, 1, (in->env[0].nodes = 2, in->env[0].ticks[1] = 5, in->env[0].values[1] = 32));
	CHECK(voice_after(p, 2 * tick, &w) == 1 && w.final_volume > v.final_volume * 4 / 10
		&& w.final_volume < v.final_volume * 6 / 10, "%s: past the end: %d of %d", r, w.final_volume, v.final_volume);
	EDIT_INSTRUMENT(song, 1, in->flags &= ~TABBY_INS_ENV_ON);
	CHECK(voice_after(p, 2 * tick, &w) == 1 && w.final_volume >= v.final_volume * 9 / 10, "%s: envelope off: %d of %d", r,
		w.final_volume, v.final_volume);
	voice_after(p, tick, &v);
	EDIT_INSTRUMENT(song, 1, in->global_volume = 64);
	voice_after(p, 2 * tick, &w);
	CHECK(w.final_volume * 2 > v.final_volume * 9 / 10 && w.final_volume * 2 < v.final_volume * 11 / 10,
		"%s: half the global volume: %d of %d", r, w.final_volume, v.final_volume);
	EDIT_INSTRUMENT(song, 1, (in->flags |= TABBY_INS_SET_PAN, in->pan = 0, in->cutoff = 128 | 40, in->resonance = 128 | 5));
	voice_after(p, 2 * tick, &w);
	CHECK(w.pan == 0 && w.cutoff == 40 && w.resonance == 5, "%s: pan %d, filter %d %d", r, w.pan, w.cutoff, w.resonance);
	/* and a change of something else leaves those alone, whatever effects made of them */
	EDIT_INSTRUMENT(song, 1, (in->global_volume = 100, in->pps = 8, in->ppc = 48));
	voice_after(p, 2 * tick, &w);
	/* with IT's own pitch-pan separation the note has it from its start */
	m = ruleset == TABBY_SONG_RULES_IT && (song.sequence->settings.compat & (1u << TABBY_COMPAT_IT_PITCH_PAN_SEPARATION));
	CHECK(w.cutoff == 40 && (m ? w.final_pan == 0 : w.final_pan > 0), "%s: filter %d, final pan %d", r, w.cutoff,
		w.final_pan);
	if (m) {
		/* the player's leaves a pan of 0 alone */
		EDIT_INSTRUMENT(song, 1, in->pan = 100);
		voice_after(p, 2 * tick, &w);
		CHECK(w.final_pan == 100, "%s: final pan %d of 100", r, w.final_pan);
		EDIT_SONG(song.sequence, st->compat &= ~(1u << TABBY_COMPAT_IT_PITCH_PAN_SEPARATION));
		voice_after(p, 2 * tick, &w);
		CHECK(w.final_pan > 100, "%s: final pan %d with the player's pitch-pan separation", r, w.final_pan);
		EDIT_INSTRUMENT(song, 1, in->pan = 0);
		EDIT_SONG(song.sequence, st->compat |= 1u << TABBY_COMPAT_IT_PITCH_PAN_SEPARATION);
	}
	/* a number that had no instrument */
	EDIT_INSTRUMENT(song, 7, (in->sample_map[60] = 1, in->global_volume = 128));
	{
		struct tabby_note note;
		uint32_t id = 0;

		memset(&note, 0, sizeof(note));
		note.size = sizeof(note);
		note.channel = 3;
		note.cell.note = 61;
		note.cell.instrument = 7;
		CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id, "%s: a note on a new instrument", r);
		voice_after(p, tick, &w);
		{
			struct tabby_player_voice both[4];

			CHECK(look(p, both, 4) == 2, "%s: the new instrument is silent", r);
		}
	}
	/* refused, with nothing changed */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_instrument(e, 1)->env[1].nodes = 2;
	tabby_edit_instrument(e, 1)->env[1].ticks[0] = 9;
	tabby_edit_instrument(e, 1)->env[1].ticks[1] = -3;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "%s: a point before tick 0", r);
	tabby_edit_begin(&e, song.sequence);
	CHECK(tabby_edit_instrument_remove(e, 8) == TABBY_SONG_ERR_ARGUMENT, "%s: removing what isn't there", r);
	tabby_edit_end(e);
	/* gone */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_instrument_remove(e, 1);
	tabby_edit_instrument_remove(e, 7);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && !tabby_song_instruments_get(song.instruments, 1),
		"%s: removal", r);
	CHECK(look(p, &w, 1) == 0 && silent_after(p, 4000), "%s: a removed instrument sounds", r);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
	tabby_song_release(&other);
}

/* What tabby_edit_instrument_origin() makes of a sounding note. The renders of it-player-test
 * have the details for the IT rules. */
static void instrument_origins(int ruleset, const char *r)
{
	const size_t tick = 882;
	const int it = ruleset == TABBY_SONG_RULES_IT;
	struct tabby_player_voice v, w;
	struct tabby_song song, other;
	tabby_player *p, *q;
	tabby_edit *e;
	int k;

	instrument_song(&song, ruleset);
	instrument_song(&other, ruleset);
	p = player_on(&song, ruleset, 0, NULL);
	q = player_on(&other, ruleset, 0, NULL);
	voice_after(p, 30 * tick, &v);
	voice_after(q, 30 * tick, &w);
	/* another instrument's record: the note keeps its pan and filter */
	EDIT_INSTRUMENT(song, 1, (in->flags |= TABBY_INS_SET_PAN, in->pan = 0, in->cutoff = 128 | 40, in->resonance = 128 | 5,
		tabby_edit_instrument_origin(e_, 1, TABBY_INSTRUMENT_FROM_ELSEWHERE)));
	EDIT_INSTRUMENT(other, 1, (in->flags |= TABBY_INS_SET_PAN, in->pan = 0, in->cutoff = 128 | 40, in->resonance = 128 | 5));
	for (k = 0; k < 5 && !it; k++)
		CHECK(same_call(p, q, 1000), "%s: a record from elsewhere makes a difference", r);
	if (it) {
		voice_after(p, 2 * tick, &w);
		CHECK(w.pan == v.pan && w.cutoff == v.cutoff && w.resonance == v.resonance, "%s: from elsewhere: pan %d, filter %d %d",
			r, w.pan, w.cutoff, w.resonance);
	}
	/* the same record marked as edited: the note takes them now */
	tabby_edit_begin(&e, song.sequence);
	CHECK(tabby_edit_instrument_origin(e, 1, TABBY_INSTRUMENT_IN_PLACE) == TABBY_SONG_OK
		&& tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a mark alone", r);
	for (k = 0; k < 5 && !it; k++)
		CHECK(same_call(p, q, 1000), "%s: an edit in place that changes nothing makes a difference", r);
	if (it) {
		voice_after(p, 2 * tick, &w);
		CHECK(w.pan == 0 && w.cutoff == 40 && w.resonance == 5, "%s: in place: pan %d, filter %d %d", r, w.pan, w.cutoff,
			w.resonance);
	}
	CHECK(tabby_edit_instrument_origin(NULL, 1, 0) == TABBY_SONG_ERR_ARGUMENT, "%s: no edit", r);
	for (k = 0; k < 6; k++) {
		static const struct {
			uint32_t n;
			int origin;
		} wrong[] = { { 1, -1 }, { 1, 3 }, { 0, 1 }, { 8, 1 }, { UINT32_MAX, 1 }, { 1, 1 } };

		tabby_edit_begin(&e, song.sequence);
		if (k == 5)
			tabby_edit_instrument_remove(e, 1);
		CHECK(tabby_edit_instrument_origin(e, wrong[k].n, wrong[k].origin) == TABBY_SONG_ERR_ARGUMENT, "%s: wrong mark %d", r, k);
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_ERR_ARGUMENT, "%s: an edit with wrong mark %d", r, k);
		tabby_edit_end(e);
	}
	tabby_edit_begin(&e, song.sequence);
	CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK && tabby_edit_instrument_origin(e, 1, 1) == TABBY_SONG_ERR_BUSY,
		"%s: a mark after prepare", r);
	tabby_edit_end(e);
	/* an instrument that's new in the edit */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_instrument(e, 8);
	CHECK(tabby_edit_instrument_origin(e, 8, TABBY_INSTRUMENT_IN_PLACE) == TABBY_SONG_OK
		&& tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a new instrument's mark", r);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
	tabby_song_release(&other);
}

/* A pool's held note follows its instrument as a player's does */
static void instrument_pool(int ruleset, const char *r)
{
	static float x[2][2 * 4096];
	struct tabby_preview_options vo;
	struct tabby_song song;
	struct tabby_note note;
	tabby_preview *pool = NULL;
	tabby_edit *e;
	float top[2] = { 0, 0 };
	int j, k;

	instrument_song(&song, ruleset);
	tabby_preview_options_default(&vo);
	vo.ruleset = ruleset;
	vo.rate = 44100;
	tabby_preview_create(&pool, &vo);
	memset(&note, 0, sizeof(note));
	note.size = sizeof(note);
	note.cell.note = 61;
	note.cell.instrument = 1;
	note.bank = song.bank;
	note.instruments = song.instruments;
	CHECK(tabby_preview_note_on(pool, &note, NULL) == TABBY_PLAYER_OK, "%s: a pool's note", r);
	tabby_preview_render(pool, x[0], 4096, TABBY_PLAYER_FLOAT);
	for (j = 0; j < 2; j++) {
		tabby_preview_render(pool, x[j], 4096, TABBY_PLAYER_FLOAT);
		tabby_preview_render(pool, x[j], 4096, TABBY_PLAYER_FLOAT);
		for (k = 0; k < 2 * 4096; k++)
			if (x[j][k] > top[j])
				top[j] = x[j][k];
		if (!j)
			EDIT_INSTRUMENT(song, 1, (in->env[0].values[0] = 16, in->env[0].values[1] = 16));
	}
	CHECK(top[1] > top[0] * 0.15f && top[1] < top[0] * 0.35f, "%s: a pool's envelope: %f of %f", r, top[1], top[0]);
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_instrument_remove(e, 1);
	tabby_edit_apply(e, NULL, NULL, NULL);
	tabby_preview_render(pool, x[0], 4096, TABBY_PLAYER_FLOAT);
	tabby_preview_render(pool, x[0], 4096, TABBY_PLAYER_FLOAT);
	for (k = 0; k < 2 * 4096 && x[0][k] == 0; k++)
		;
	CHECK(k == 2 * 4096, "%s: a pool plays a removed instrument", r);
	tabby_preview_destroy(pool);
	tabby_song_release(&song);
}

static void random_instruments(tabby_edit *e, const tabby_song_instruments *set)
{
	const uint32_t count = tabby_song_instruments_count(set);
	int k, j;

	for (k = (int)(draw() % 4); k > 0; k--) {
		const uint32_t n = 1 + draw() % (count + (count < 40));
		struct tabby_song_instrument *in = tabby_edit_instrument(e, n);
		struct tabby_song_envelope *env;

		if (!in)
			return;
		if (draw() % 2)
			tabby_edit_instrument_origin(e, n, (int)(draw() % 3));
		if (n <= count && draw() % 9 == 0) {
			tabby_edit_instrument_remove(e, n);
			continue;
		}
		if (draw() % 2) {
			const int wild = (int)(draw() % 4);

			env = &in->env[draw() % 3];
			env->nodes = (uint8_t)(draw() % 4 ? draw() % 33 : 2);
			env->filled = (uint8_t)(env->nodes == 2 ? draw() % 3 : 0);
			for (j = 0; j < env->nodes; j++) {
				env->ticks[j] = wild ? (int32_t)(draw() % (wild == 1 ? 65536 : 60)) : (j ? env->ticks[j - 1] : 0)
					+ (int32_t)(draw() % 9);
				env->values[j] = (uint8_t)(draw() % (draw() % 8 ? 65 : 256));
			}
			env->loop_start = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env->loop_end = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env->sustain_start = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env->sustain_end = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			in->flags = draw() & 0x3FFF;
		}
		if (draw() % 2) {
			in->global_volume = (uint8_t)(draw() % 129);
			in->pan = (uint16_t)(draw() % 257);
			in->fadeout = draw() % (draw() % 8 ? 1000 : 64 * 65535 + 1);
			in->pps = (int8_t)((int)(draw() % 65) - 32);
			in->cutoff = (uint8_t)draw();
			in->resonance = (uint8_t)draw();
			in->nna = (uint8_t)(draw() % 4);
			in->dct = (uint8_t)(draw() % 4);
			in->dca = (uint8_t)(draw() % 3);
			in->vol_swing = (uint8_t)(draw() % 101);
			in->pan_swing = (uint8_t)(draw() % 65);
		}
		if (draw() % 3 == 0)
			for (j = 0; j < 120; j++) {
				in->note_map[j] = (uint8_t)(draw() % 120);
				in->sample_map[j] = (uint16_t)(draw() % 12);
			}
	}
}

/* Makes every stored form of the instruments stop counting, or puts the fields back */
static void nudge(tabby_song_sequence *q, int back)
{
	const tabby_song_instruments *set = tabby_song_sequence_instruments(q);
	uint32_t n, count = tabby_song_instruments_count(set);
	const int by = back ? -1 : 1;
	tabby_edit *e;

	tabby_edit_begin(&e, q);
	for (n = 1; n <= count; n++) {
		struct tabby_song_instrument *in;
		int k;

		if (!tabby_song_instruments_get(set, n))
			continue;
		in = tabby_edit_instrument(e, n);
		in->flags ^= TABBY_INS_ENV_CARRY | TABBY_INS_ENV_CARRY << 4;
		in->fadeout = (uint32_t)((int32_t)in->fadeout + by);
		for (k = 0; k < 120; k++)
			in->sample_map[k] = (uint16_t)(in->sample_map[k] + by);
	}
	n = (uint32_t)tabby_edit_apply(e, NULL, NULL, NULL);
	CHECK(n == TABBY_SONG_OK, "nudging the instruments gave %d", (int)n);
}

/* The first instrument BASS has differently in two songs, or 0; what gets the field */
static uint32_t instrument_differs(const tabby_song_sequence *a, const tabby_song_sequence *b, int ruleset, const char **what)
{
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	uint32_t i, found = 0;
	int k, j;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_bass_derive(a, ruleset, &mem, &x) != 0)
		return 0;
	if (tabby_bass_derive(b, ruleset, &mem, &y) != 0) {
		tabby_bass_free(&x);
		return 1;
	}
	*what = "count";
	if (x.instrument_count != y.instrument_count)
		found = 1;
	for (i = 0; i < x.instrument_count && !found; i++) {
		const struct tabby_bass_instrument *s = &x.instruments[i], *o = &y.instruments[i];

		if (!tabby_song_instruments_get(tabby_song_sequence_instruments(a), i + 1))
			continue;
		*what = NULL;
		if (memcmp(s->sample_map, o->sample_map, sizeof(s->sample_map)) != 0)
			*what = "sample map";
		if (memcmp(s->note_map, o->note_map, sizeof(s->note_map)) != 0)
			*what = "note map";
		if (s->fade != o->fade)
			*what = "fadeout";
		if (s->pan != o->pan || s->gvol != o->gvol || s->nna != o->nna || s->dct != o->dct || s->dca != o->dca
		    || s->pps != o->pps || s->ppc != o->ppc || s->vswing != o->vswing || s->pswing != o->pswing
		    || s->cutoff != o->cutoff || s->reso != o->reso || s->vibtype != o->vibtype || s->sweep != o->sweep
		    || s->depth != o->depth || s->rate != o->rate || s->mute != o->mute)
			*what = "a value";
		for (k = 0; k < 3; k++) {
			const struct tabby_bass_envelope *c = &s->env[k], *d = &o->env[k];

			/* one that's off can say anything */
			if (!(c->flags & TABBY_BE_ON) && !(d->flags & TABBY_BE_ON))
				continue;
			if (c->flags != d->flags || c->nodes != d->nodes)
				*what = "envelope flags or count";
			else if ((c->flags & TABBY_BE_LOOP && (c->loop_start != d->loop_start || c->loop_end != d->loop_end))
			    || (c->flags & TABBY_BE_SUSTAIN && (c->sustain_start != d->sustain_start || c->sustain_end != d->sustain_end)))
				*what = "envelope loops";
			else
				for (j = 0; j < c->nodes; j++)
					if (c->ticks[j] != d->ticks[j] || c->values[j] != d->values[j])
						*what = "envelope points";
		}
		if (*what)
			found = i + 1;
	}
	tabby_bass_free(&x);
	tabby_bass_free(&y);
	return found;
}

/* An edit of an XM's pan envelope leaves BASS the volume envelope the file has */
static void one_envelope(const char *path, int ruleset)
{
	struct tabby_song song;
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	tabby_edit *e;

	if (import(path, ruleset, NULL, &song) != TABBY_SONG_OK)
		return;
	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (song.instruments->ins[0]->xm_reach == TABBY_SONG_XM_HEADER
	    && tabby_bass_derive(song.sequence, TABBY_SONG_RULES_BASS20, &mem, &x) == 0) {
		const uint32_t have = tabby_song_instruments_count(song.instruments);
		const uint32_t add = 3 + (have > x.instrument_count ? have : x.instrument_count);

		tabby_edit_begin(&e, song.sequence);
		tabby_edit_instrument(e, 1)->env[1].nodes = 1;
		tabby_edit_instrument(e, 1)->env[1].values[0] = 7;
		tabby_edit_instrument(e, 1)->env[1].ticks[0] = 0;
		/* and one past the file's count */
		tabby_edit_instrument(e, add)->sample_map[60] = 1;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the pan envelope", path);
		if (tabby_bass_derive(song.sequence, TABBY_SONG_RULES_BASS20, &mem, &y) == 0) {
			CHECK(y.instrument_count == add, "%s: %u instruments with one added, not %u", path, (unsigned)y.instrument_count,
				(unsigned)add);
			CHECK(!x.instrument_count || (!memcmp(&x.instruments[0].env[0], &y.instruments[0].env[0], sizeof(x.instruments[0].env[0]))
				&& x.instruments[0].fade == y.instruments[0].fade && y.instruments[0].env[1].values[0] == 7),
				"%s: the pan envelope's edit changes something else", path);
			tabby_bass_free(&y);
		}
		tabby_bass_free(&x);
	}
	tabby_song_release(&song);
}

/* Whether the file's first instrument has its volume envelope off */
static int instrument_has_no_envelope(const struct tabby_song *s)
{
	const uint8_t *rec = tabby_song_instruments_mo3_record(s->instruments, 1);
	const struct tabby_song_xm_envelopes *xm = s->instruments->ins[0]->xm_env;

	return rec ? s->sequence->profile.made_from == TABBY_SONG_FORMAT_XM && !(rec[4 + 480] & 1) : xm && !(xm->env[0].type & 1);
}

/* A key off with no volume envelope cuts the note, at the same frame after an edit of
 * something else in the instrument. The IT-rules form of an XM's instrument has an envelope
 * there that cuts a tick later. Returns whether the file has such an instrument. */
static int late_cut(const char *path, int ruleset, const char *r)
{
	struct tabby_song song[2];
	tabby_player *p[2];
	const uint8_t order = 0;
	int j, m, ran = 0, sounded = 0;

	if (import(path, ruleset, NULL, &song[0]) != TABBY_SONG_OK)
		return 0;
	if (import(path, ruleset, NULL, &song[1]) == TABBY_SONG_OK && song[0].bank->count && song[0].instruments->count
	    && song[0].instruments->ins[0] && tabby_song_sequence_channel(song[0].sequence, 0)
	    && instrument_has_no_envelope(&song[0])) {
		for (j = 0; j < 2; j++) {
			struct tabby_song_sample *s;
			struct tabby_song_cell *c;
			tabby_edit *e;
			int8_t *d;
			int f;

			tabby_edit_begin(&e, song[j].sequence);
			s = tabby_edit_sample(e, 1);
			s->flags = TABBY_SAMPLE_LOOP;
			s->loop_start = 0;
			s->loop_end = 1000;
			s->volume = 256;
			d = (int8_t *)tabby_edit_sample_data(e, 1, 1000, 0);
			for (f = 0; f < 1000; f++)
				d[f] = (int8_t)(f % 100 + 1);
			c = tabby_edit_pattern(e, 0, 32, TABBY_FORM_IT);
			memset(c, 0, sizeof(*c) * 64 * 32);
			c[0].note = 61;
			c[0].instrument = 1;
			c[4 * 64].note = TABBY_NOTE_OFF;
			tabby_edit_orders(e, &order, 1, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
			f = tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(f == TABBY_SONG_OK, "%s: the key-off song gave %d", path, f);
			p[j] = player_on(&song[j], ruleset, 0, NULL);
		}
		if (p[0] && p[1])
			EDIT_INSTRUMENT(song[1], 1, in->nna = (uint8_t)(in->nna ^ 1));
		for (m = 0; m < 400 && p[0] && p[1]; m++) {
			struct tabby_player_voice v;

			if (look(p[0], &v, 1) == 1 && v.level > 0)
				sounded = 1;
			else if (sounded)
				ran = 1;
			if (!same_call(p[0], p[1], 256)) {
				CHECK(0, "%s %s: a key off without an envelope is heard differently in call %d", path, r, m);
				break;
			}
		}
		tabby_player_destroy(p[0]);
		tabby_player_destroy(p[1]);
	}
	tabby_song_release(&song[0]);
	tabby_song_release(&song[1]);
	return ran;
}

/* An instrument taken out of an MO3 leaves BASS no sample to play for it */
static void mo3_removed(const char *path)
{
	struct tabby_song song;
	struct tabby_song_mem mem;
	struct tabby_bass_song x;
	tabby_edit *e;
	int k;

	if (import(path, TABBY_SONG_RULES_BASS20, NULL, &song) != TABBY_SONG_OK)
		return;
	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (song.instruments->mo3_records && song.instruments->ins[0]) {
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_instrument_remove(e, 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: removal", path);
		if (tabby_bass_derive(song.sequence, TABBY_SONG_RULES_BASS20, &mem, &x) == 0) {
			for (k = 0; k < 120 && x.instrument_count; k++)
				CHECK(!x.instruments[0].sample_map[k], "%s: a removed instrument has sample %u", path,
					x.instruments[0].sample_map[k]);
			tabby_bass_free(&x);
		}
	}
	tabby_song_release(&song);
}

/* Edits each envelope of an XM-type MO3's first instrument in turn: BASS gets that one from
 * the model, and the other two as the record has them. Returns whether the file has one. */
static int mo3_envelopes(const char *path, int ruleset, const char *r)
{
	struct tabby_song song;
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	int e, k, ran = 0;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	for (e = 0; e < 3; e++) {
		struct tabby_song_envelope want;

		if (import(path, ruleset, NULL, &song) != TABBY_SONG_OK)
			return 0;
		if (song.sequence->profile.made_from != TABBY_SONG_FORMAT_XM || !song.instruments->mo3_records
		    || !song.instruments->count || !song.instruments->ins[0]
		    || tabby_bass_derive(song.sequence, ruleset, &mem, &x) != 0) {
			tabby_song_release(&song);
			return 0;
		}
		EDIT_INSTRUMENT(song, 1, (in->flags = (in->flags & ~(0xFu << (4 * e) | TABBY_INS_FILTER)) | TABBY_INS_ENV_ON << (4 * e),
			in->env[e].nodes = 3, in->env[e].ticks[0] = 0, in->env[e].ticks[1] = 5, in->env[e].ticks[2] = 9,
			in->env[e].values[0] = 11, in->env[e].values[1] = 13, in->env[e].values[2] = 30, want = in->env[e]));
		if (tabby_bass_derive(song.sequence, ruleset, &mem, &y) == 0) {
			for (k = 0; k < 3; k++) {
				const struct tabby_bass_envelope *a = &x.instruments[0].env[k], *b = &y.instruments[0].env[k];
				int n, same = b->flags == TABBY_BE_ON && b->nodes == 3;

				if (k != e) {
					CHECK(!memcmp(a, b, sizeof(*a)), "%s %s: editing envelope %d changes %d for BASS", path, r, e, k);
					continue;
				}
				for (n = 0; n < 3; n++)
					same &= b->ticks[n] == want.ticks[n] && b->values[n] == want.values[n] * (k == 2 ? 32 : 1);
				CHECK(same, "%s %s: BASS doesn't get the edited envelope %d", path, r, k);
			}
			tabby_bass_free(&y);
			ran = 1;
		}
		tabby_bass_free(&x);
		tabby_song_release(&song);
	}
	return ran;
}

/* A note that sounds on through a rebind follows edits of the assets it's still on */
static void rebound(int ruleset, const char *r)
{
	struct tabby_song song, next;
	struct tabby_player_voice v, w;
	tabby_song_sequence *q;
	tabby_player *p;

	instrument_song(&song, ruleset);
	p = player_on(&song, ruleset, 0, NULL);
	voice_after(p, 9000, &v);
	/* the edit goes through a song that's still on the old assets */
	CHECK(tabby_song_create_empty(NULL, &next) == TABBY_SONG_OK, "empty");
	q = next.sequence;
	tabby_song_sequence_bind(q, song.instruments, song.bank);
	tabby_song_instruments_release(next.instruments);
	tabby_song_bank_release(next.bank);
	instrument_song(&next, ruleset);
	tabby_song_sequence_bind(song.sequence, next.instruments, next.bank);
	CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "%s: rebind", r);
	voice_after(p, 2000, &v);
	/* a new sample has the instruments made again */
	{
		tabby_edit *e;
		int8_t *d;

		tabby_edit_begin(&e, q);
		d = (int8_t *)tabby_edit_sample_data(e, 3, 100, 0);
		memset(d, 50, 100);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a sample after a rebind", r);
	}
	CHECK(voice_after(p, 2000, &w) == 1 && w.envelope[0] > v.envelope[0], "%s: a new sample on the old bank: envelope at %d", r,
		w.envelope[0]);
	{
		struct tabby_song old;

		old.sequence = q;
		EDIT_INSTRUMENT(old, 1, (in->env[0].values[0] = 16, in->env[0].values[1] = 16));
	}
	CHECK(voice_after(p, 3000, &w) == 1 && w.final_volume < v.final_volume / 3 && w.final_volume > v.final_volume / 5,
		"%s: after a rebind: %d of %d", r, w.final_volume, v.final_volume);
	tabby_player_destroy(p);
	tabby_song_sequence_release(q);
	tabby_song_release(&song);
	tabby_song_release(&next);
}

/* Takes the points from an MO3's volume and pan envelopes, as its records in memory have them, but not
 * from the first instrument's. Returns how many of them are on. */
static int without_points(const struct tabby_song *s)
{
	const uint32_t count = tabby_song_instruments_count(s->instruments);
	uint32_t n;
	int k, on = 0;

	for (n = 2; n <= count; n++) {
		uint8_t *rec = (uint8_t *)tabby_song_instruments_mo3_record(s->instruments, n);

		/* the switches, the number of points, and the rest, 106 bytes for each envelope */
		for (k = 0; rec && k < 2; k++) {
			on += rec[4 + 480 + 106 * k] & 1;
			rec[4 + 480 + 106 * k + 1] = 0;
		}
	}
	return on;
}

/* Instruments that come and go at the end of the list, on every call, change nothing. Returns the
 * number of edits. */
static unsigned long end_of_list(const char *file, int ruleset, const char *r, int points)
{
	struct tabby_song a, b;
	tabby_player *pa, *pb;
	unsigned long edits = 0;
	uint32_t count, s;
	int m;

	if (import(file, ruleset, NULL, &a) != TABBY_SONG_OK)
		return 0;
	if (import(file, ruleset, NULL, &b) != TABBY_SONG_OK || (!points && (!without_points(&a) || !without_points(&b)))) {
		tabby_song_release(&a);
		tabby_song_release(&b);
		return 0;
	}
	pa = player_on(&a, ruleset, 0, NULL);
	pb = player_on(&b, ruleset, 0, NULL);
	count = tabby_song_instruments_count(b.instruments);
	for (m = 0; m < 300 && count && count < 200; m++) {
		uint32_t from[256];
		tabby_edit *e;

		if (!same_call(pa, pb, 700)) {
			CHECK(0, "%s %s%s: an instrument at the end of the list changes call %d", file, r,
				points ? "" : ", envelopes without points", m);
			break;
		}
		for (s = 0; s < count; s++)
			from[s] = s + 1;
		from[count] = 1;
		tabby_edit_begin(&e, b.sequence);
		tabby_edit_map_instruments(e, from, count + !(m & 1), 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: edit %d", file, m);
		edits++;
	}
	tabby_player_destroy(pa);
	tabby_player_destroy(pb);
	tabby_song_release(&a);
	tabby_song_release(&b);
	return edits;
}

/* A note can run an envelope with the switches of another instrument than its channel's: beside a
 * Gxx a number changes the instrument and leaves the envelopes running. In an XM or an MO3 made from
 * one, a note without a number does, also when the other instrument's envelope has no points. Edits
 * that leave the instruments as they are change nothing about it. */
static void running_envelopes(int n, char **files)
{
	unsigned long edits = 0, bare = 0;
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES && bad < 20; k++) {
			edits += end_of_list(files[i], rules[k].ruleset, rules[k].name, 1);
			if (strstr(files[i], ".mo3"))
				bare += end_of_list(files[i], rules[k].ruleset, rules[k].name, 0);
		}
	CHECK(bad || (edits && bare), "no instruments");
	if (!bad)
		printf("     %lu edits, and %lu with envelopes without points\n", edits, bare);
}

/* MO3s with the other kind of slides, and then with C5 speeds that 1.8 and 2.x round differently with
 * linear ones: a player that was there for the edits and a new one tune the samples alike */
static void mo3_tunings(int n, char **files)
{
	static const uint32_t speeds[] = { 8363, 235, 470, 940, 18293, 36586, 52493, 68075 };
	unsigned long songs = 0;
	int i, k, j, m;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES && bad < 20; k++) {
			const char *r = files[i];
			struct tabby_song a;
			int kind;

			if (import(r, rules[k].ruleset, NULL, &a) != TABBY_SONG_OK)
				continue;
			if (tabby_song_sequence_profile(a.sequence)->format != TABBY_SONG_FORMAT_MO3) {
				tabby_song_release(&a);
				continue;
			}
			EDIT_SONG(a.sequence, st->flags ^= TABBY_SONG_LINEAR);
			for (j = -1; j < (int)(sizeof(speeds) / sizeof(speeds[0])); j++) {
				tabby_player *p = player_on(&a, rules[k].ruleset, 0, NULL), *q;
				uint32_t s;
				tabby_edit *e;

				tabby_edit_begin(&e, a.sequence);
				if (j < 0)
					tabby_edit_settings(e)->global_volume ^= 1;
				for (s = 1; j >= 0 && s <= tabby_song_bank_count(a.bank); s++) {
					struct tabby_song_sample *smp = tabby_song_bank_sample(a.bank, s) ? tabby_edit_sample(e, s) : NULL;

					if (smp)
						smp->c5speed = speeds[j];
				}
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: C5 speeds", r);
				q = player_on(&a, rules[k].ruleset, 0, NULL);
				for (m = 0; m < 40 && p && q; m++)
					if (!same_call(p, q, 2000)) {
						CHECK(0, "%s %s: a new player differs in call %d, C5 speed %u", r, rules[k].name, m,
							j < 0 ? 0u : (unsigned)speeds[j]);
						break;
					}
				tabby_player_destroy(p);
				tabby_player_destroy(q);
			}
			kind = a.sequence->profile.made_from;
			songs += kind == TABBY_SONG_FORMAT_S3M;
			tabby_song_release(&a);
		}
	CHECK(bad || songs, "no MO3 made from an S3M");
	if (!bad)
		printf("     %lu songs made from S3Ms\n", songs);
}

/* The instruments in another order, with the cells renumbered: the same song, from a player
 * that's in the middle of it, a new one, and a pool */
static unsigned long instrument_moves(int n, char **files)
{
	unsigned long songs = 0;
	int i, k, m, j, round;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, -1, &a), *pb;
			tabby_preview *v[2] = { NULL, NULL };
			struct tabby_preview_options vo;
			uint32_t count, s, where = 1;

			if (!pa)
				continue;
			pb = open_song(files[i], rules[k].ruleset, -1, &b);
			count = tabby_song_instruments_count(b.instruments);
			tabby_preview_options_default(&vo);
			vo.ruleset = rules[k].ruleset;
			vo.rate = 44100;
			for (j = 0; j < 2; j++)
				tabby_preview_create(&v[j], &vo);
			for (m = 0, round = 0; m < 160 && count && count <= 200; m++) {
				static float x[2][2 * 400];

				if (m % 10 == 9 && tabby_song_instruments_get(a.instruments, 1))
					for (j = 0; j < 2; j++) {
						struct tabby_note note;

						memset(&note, 0, sizeof(note));
						note.size = sizeof(note);
						note.channel = m / 10 % 3;
						note.cell.note = (uint16_t)(50 + m % 30);
						note.cell.instrument = (uint16_t)(j ? where : 1);
						note.instruments = j ? b.instruments : a.instruments;
						note.bank = j ? b.bank : a.bank;
						tabby_preview_note_on(v[j], &note, NULL);
					}
				if (m % 20 == 9) {
					uint32_t from[256], c = tabby_song_instruments_count(b.instruments);
					tabby_edit *e;
					int err;

					switch (round++ % 4) {
					case 0:
						for (s = 0; s < c; s++)
							from[s] = s ? s : c;
						break;
					/* Under the IT rules an empty slot in front would silence notes without a number: the
					 * last number in the channel's cells names it then (SPEC-edit 7.4). It goes to the
					 * end there. */
					case 1:
						for (s = 0; s <= c; s++)
							from[s] = k ? s : s < c ? s + 1 : 0;
						c++;
						break;
					case 2:
						c--;
						for (s = 0; s < c; s++)
							from[s] = s + (k ? 2 : 1);
						break;
					default:
						for (s = 0; s < c; s++)
							from[s] = s + 1;
						from[c++] = 1;
						break;
					}
					tabby_edit_begin(&e, b.sequence);
					tabby_edit_map_instruments(e, from, c, 1);
					err = tabby_edit_apply(e, NULL, NULL, NULL);
					CHECK(err == TABBY_SONG_OK, "%s: instrument move %d gave %d", files[i], round, err);
					for (s = 0; s < c && from[s] != where; s++)
						;
					where = s + 1;
				}
				for (j = 0; j < 2; j++)
					tabby_preview_render(v[j], x[j], 400, TABBY_PLAYER_FLOAT);
				if (memcmp(x[0], x[1], sizeof(x[0])) != 0) {
					CHECK(0, "%s %s: instrument move %d changes a pool in call %d", files[i], rules[k].name, round, m);
					break;
				}
				if (!same_call(pa, pb, call_sizes[songs % CALL_SIZES])) {
					CHECK(0, "%s %s: instrument move %d changes call %d", files[i], rules[k].name, round, m);
					break;
				}
			}
			songs += round > 0;
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			pa = player_on(&a, rules[k].ruleset, -1, NULL);
			pb = player_on(&b, rules[k].ruleset, -1, NULL);
			for (m = 0; round && pa && pb && m < 60 && !bad; m++)
				if (!same_call(pa, pb, 1024)) {
					CHECK(0, "%s %s: a new player on the moved instruments differs in call %d", files[i], rules[k].name, m);
					break;
				}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_preview_destroy(v[0]);
			tabby_preview_destroy(v[1]);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	return songs;
}

/* Notes that name no instrument after a move, and what a deleted one leaves */
static void instrument_numbers(int ruleset, const char *r)
{
	static const uint32_t from[] = { 0, 0, 1 }, none[] = { 0 };
	struct tabby_song song[2], other;
	struct tabby_player_voice v;
	struct tabby_song_cell c;
	tabby_player *p[2];
	tabby_edit *e;
	uint8_t bits = 0;
	int j, m;

	for (j = 0; j < 2; j++) {
		struct tabby_song_cell *grid;

		instrument_song(&song[j], ruleset);
		tabby_edit_begin(&e, song[j].sequence);
		/* the old note goes on, until the duplicate check finds it's the same instrument */
		tabby_edit_instrument(e, 1)->nna = 1;
		tabby_edit_instrument(e, 1)->dct = 3;
		grid = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		grid[8 * 64].note = 65;
		grid[16 * 64].note = 70;
		grid[24 * 64].instrument = 1;
		grid[32 * 64].note = 68;
		/* under the IT rules a note without a number needs an instrument at the channel's last number,
		 * which the move leaves empty */
		if (ruleset == TABBY_SONG_RULES_IT)
			grid[8 * 64].instrument = grid[16 * 64].instrument = grid[32 * 64].instrument = 1;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script");
		p[j] = player_on(&song[j], ruleset, 0, NULL);
	}
	for (m = 0; m < 230; m++) {
		if (m == 9) {
			tabby_edit_begin(&e, song[1].sequence);
			CHECK(tabby_edit_map_instruments(e, from, 3, 1) == TABBY_SONG_OK
				&& tabby_edit_instrument(e, 3)->sample_map[60] == 1 && !tabby_edit_instrument(e, 1)->sample_map[60]
				&& tabby_edit_map_instruments(e, from, 3, 1) == TABBY_SONG_ERR_ARGUMENT, "%s: staging after a move", r);
			tabby_edit_end(e);
			tabby_edit_begin(&e, song[1].sequence);
			tabby_edit_map_instruments(e, from, 3, 1);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: move", r);
			tabby_song_cell_get(song[1].sequence, 0, 0, 0, &c);
			tabby_player_played(p[1], TABBY_PLAYED_INSTRUMENTS, &bits, 1, 0);
			CHECK(look(p[1], &v, 1) >= 1 && v.instrument == 3 && c.instrument == 3 && bits == 4,
				"%s: voice on %u, cell %u, played %X", r, (unsigned)v.instrument, c.instrument, bits);
		}
		if (!same_call(p[0], p[1], 1024)) {
			CHECK(0, "%s: an instrument move changes the script's call %d", r, m);
			break;
		}
	}
	/* another song on the set would keep its old numbers */
	CHECK(tabby_song_create_empty(NULL, &other) == TABBY_SONG_OK, "other");
	tabby_song_sequence_bind(other.sequence, song[1].instruments, other.bank);
	tabby_edit_begin(&e, song[1].sequence);
	tabby_edit_map_instruments(e, none, 1, 1);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "%s: a move with another song on the set", r);
	tabby_song_release(&other);
	tabby_edit_begin(&e, song[1].sequence);
	tabby_edit_map_instruments(e, none, 1, 1);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: delete", r);
	tabby_song_cell_get(song[1].sequence, 0, 0, 0, &c);
	CHECK(!look(p[1], &v, 1) && !c.instrument && silent_after(p[1], 4000), "%s: a deleted instrument", r);
	/* and with none left at all */
	voice_after(p[0], 1, &v);
	tabby_edit_begin(&e, song[0].sequence);
	tabby_edit_map_instruments(e, NULL, 0, 1);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && !tabby_song_instruments_count(song[0].instruments)
		&& !look(p[0], &v, 1) && silent_after(p[0], 4000), "%s: no instruments left", r);
	for (j = 0; j < 2; j++) {
		tabby_player_destroy(p[j]);
		tabby_song_release(&song[j]);
	}
}

/* An XM of one instrument on two channels (SPEC-player-bass 6.11): a volume and a pan envelope
 * that wait at tick 20, a fadeout, and an autovibrato with a sweep. Channel 1 has a note with a
 * key off on row 10, a note without a number on row 20 and one with it on row 30. slide 1 has
 * a 3xx with a note on row 2 and one without on rows 4 and 32, and slide 2 has a sample without
 * a loop, which is over in 12 ticks. slide 3 has a 3xx with a note on rows 0 and 1, before the
 * first note on row 2, and one without on row 4. */
#define XM_KEY_OFF (10 * 6)
static void put(uint8_t **d, unsigned v, int bytes)
{
	for (; bytes; bytes--, v >>= 8)
		*(*d)++ = (uint8_t)v;
}

static void put_xm_envelope(uint8_t *d)
{
	static const uint8_t points[4][2] = { { 0, 8 }, { 10, 64 }, { 20, 40 }, { 60, 4 } };
	int k;

	for (k = 0; k < 4; k++) {
		d[4 * k] = points[k][0];
		d[4 * k + 2] = points[k][1];
	}
}

static void xm_song(struct tabby_song *song, int ruleset, int slide, int linear)
{
	static uint8_t file[8192];
	struct tabby_song_options so;
	uint8_t *d = file, *size;
	int k;

	memset(file, 0, sizeof(file));
	memcpy(d, "Extended Module: edit", 21);
	file[37] = 0x1A;
	memcpy(file + 38, "FastTracker v2.00", 17);
	d = file + 58;
	put(&d, 0x104, 2);
	put(&d, 276, 4);
	put(&d, 1, 2);
	put(&d, 0, 2);
	put(&d, 2, 2);
	put(&d, 1, 2);
	put(&d, 1, 2);
	put(&d, (unsigned)linear, 2);
	put(&d, 6, 2);
	put(&d, 125, 2);
	d = file + 60 + 276;
	put(&d, 9, 4);
	put(&d, 0, 1);
	put(&d, 64, 2);
	size = d;
	d += 2;
	for (k = 0; k < 64; k++) {
		static const uint8_t cells[][6] = {
			{ 0, 49, 1, 0, 0, 0 }, { 10, 97, 0, 0, 0, 0 }, { 20, 53, 0, 0, 0, 0 }, { 30, 49, 1, 0, 0, 0 },
			{ 2, 56, 0, 0, 3, 4 }, { 4, 0, 0, 0, 3, 4 }, { 32, 0, 0, 0, 3, 4 },
		};
		static const uint8_t first[][6] = {
			{ 0, 60, 0, 0, 3, 4 }, { 1, 56, 0, 0, 3, 4 }, { 2, 49, 1, 0, 0, 0 }, { 4, 0, 0, 0, 3, 4 },
		};
		const uint8_t (*row)[6] = slide == 3 ? first : cells;
		const int count = slide == 1 ? 7 : 4;
		int j;

		for (j = 0; j < count && row[j][0] != k; j++)
			;
		if (j < count) {
			memcpy(d, row[j] + 1, 5);
			d += 5;
		} else {
			put(&d, 0x80, 1);
		}
		put(&d, 0x80, 1);
	}
	k = (int)(d - size) - 2;
	put(&size, (unsigned)k, 2);
	size = d;
	put(&d, 263, 4);
	d = size + 27;
	put(&d, 1, 2);
	put(&d, 40, 4);
	put_xm_envelope(size + 129);
	put_xm_envelope(size + 177);
	size[225] = size[226] = 4;
	size[227] = size[230] = 2;      /* the sustain points */
	size[233] = size[234] = 3;      /* on, with sustain */
	size[235] = 0;
	size[236] = 60;                 /* sweep, depth and rate */
	size[237] = 12;
	size[238] = 20;
	size[239] = 0;
	size[240] = 1;                  /* fadeout 256 */
	d = size + 263;
	put(&d, 2000, 4);
	put(&d, 0, 4);
	put(&d, 2000, 4);
	put(&d, 64, 1);
	put(&d, 0, 1);
	put(&d, slide != 2, 1);
	put(&d, 128, 1);
	d = size + 263 + 40;
	/* deltas of a triangle */
	for (k = 0; k < 2000; k++)
		*d++ = k % 40 < 20 ? 5 : (uint8_t)-5;
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	CHECK(tabby_song_import(file, (size_t)(d - file), &so, song) == TABBY_SONG_OK, "the XM song");
}

/* The BASS engine takes an XM's edited envelope from the fields, so both songs of a comparison
 * have all of theirs from there */
static void xm_from_fields(struct tabby_song *song, const char *r)
{
	EDIT_INSTRUMENT(*song, 1, (in->env[0].values[1] = 63, in->env[1].values[1] = 60));
}

static void xm_ticks(tabby_player *p, int ticks, struct tabby_player_voice *v)
{
	memset(v, 0, sizeof(*v));
	voice_after(p, (size_t)ticks * 882, v);
}

/* An XM instrument edited, moved and removed under its note: in the attack, held at the sustain
 * point, after the key off, and in the note after it, which goes on with the same envelopes. With
 * once the sample has no loop, so most of that falls in the silence after it. */
static void xm_instruments(int ruleset, const char *r, int once)
{
	static const int at[] = { 1, 5, 11, 20, 21, 22, 40, XM_KEY_OFF - 1, XM_KEY_OFF, XM_KEY_OFF + 1, XM_KEY_OFF + 9,
		XM_KEY_OFF + 45, 20 * 6 + 3, 30 * 6 + 4 };
	static const uint32_t from[] = { 0, 0, 1 }, none[] = { 0 };
	struct tabby_player_voice v, w;
	struct tabby_song a, b;
	tabby_player *p, *q;
	tabby_edit *e;
	size_t i;
	int k, m;

	for (i = 0; i < sizeof(at) / sizeof(at[0]); i++)
		for (k = 0; k < 8; k++) {
			const int removed = k == 6 || k == 7;

			xm_song(&a, ruleset, once ? 2 : 0, 1);
			xm_song(&b, ruleset, once ? 2 : 0, 1);
			xm_from_fields(&a, r);
			xm_from_fields(&b, r);
			p = player_on(&a, ruleset, 0, NULL);
			q = player_on(&b, ruleset, 0, NULL);
			xm_ticks(p, at[i], &v);
			xm_ticks(q, at[i], &w);
			switch (k) {
			case 0:
				EDIT_INSTRUMENT(b, 1, strcpy(in->name, "renamed"));
				break;
			case 1:
				/* the same points staged again */
				EDIT_INSTRUMENT(b, 1, (in->env[0].values[1] = 63, in->fadeout = in->fadeout));
				break;
			case 2:
				/* there and back between two calls */
				EDIT_INSTRUMENT(b, 1, (in->env[0].values[1] = 20, in->env[1].values[2] = 9, in->env[1].ticks[3] = 90));
				EDIT_INSTRUMENT(b, 1, (in->env[0].values[1] = 63, in->env[1].values[2] = a.instruments->ins[0]->env[1].values[2],
					in->env[1].ticks[3] = a.instruments->ins[0]->env[1].ticks[3]));
				break;
			case 3:
				/* a point more, on the last slope's end */
				EDIT_INSTRUMENT(b, 1, (in->env[0].nodes = 5, in->env[0].ticks[4] = in->env[0].ticks[3] + 40,
					in->env[0].values[4] = in->env[0].values[3]));
				break;
			case 4:
				EDIT_INSTRUMENT(b, 5, in->global_volume = 9);
				break;
			case 5:
				tabby_edit_begin(&e, b.sequence);
				tabby_edit_map_instruments(e, from, 3, 1);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: moving an XM's instrument", r);
				break;
			case 6:
				tabby_edit_begin(&e, b.sequence);
				tabby_edit_instrument_remove(e, 1);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: removing an XM's instrument", r);
				break;
			case 7:
				tabby_edit_begin(&e, b.sequence);
				tabby_edit_map_instruments(e, none, 1, 1);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: deleting an XM's instrument", r);
				break;
			}
			for (m = 0; m < 260 && !removed; m++)
				if (!same_call(p, q, 1024)) {
					CHECK(0, "%s: XM edit %d at tick %d%s changes call %d", r, k, at[i], once ? ", played once," : "", m);
					break;
				}
			if (removed)
				CHECK(!look(q, &w, 1) && silent_after(q, 230000), "%s: an XM instrument removed at tick %d sounds", r, at[i]);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
}

/* An envelope edited in the silence after a sample that plays once, between two of its nodes: the
 * next note, which has no number, is as if the song had been like that from the start */
static void xm_silent_edit(int ruleset, const char *r)
{
	struct tabby_player_voice v;
	struct tabby_song song[2];
	tabby_player *p[2];
	int j, m, same = 1;

	for (j = 0; j < 2; j++) {
		xm_song(&song[j], ruleset, 2, 1);
		xm_from_fields(&song[j], r);
	}
#define MOVE_NODE(s) EDIT_INSTRUMENT(s, 1, (in->env[0].ticks[3] = 200, in->env[0].values[3] = 60, in->env[1].ticks[3] = 200, \
	in->env[1].values[3] = 60))
	MOVE_NODE(song[0]);
	for (j = 0; j < 2; j++) {
		p[j] = player_on(&song[j], ruleset, 0, NULL);
		xm_ticks(p[j], XM_KEY_OFF + 20, &v);
		CHECK(!look(p[j], &v, 1), "%s: the sample hasn't ended", r);
	}
	MOVE_NODE(song[1]);
#undef MOVE_NODE
	for (j = 0; j < 2; j++)
		xm_ticks(p[j], 20 * 6 + 2 - (XM_KEY_OFF + 20), &v);
	CHECK(v.final_volume > 0, "%s: no note after the silence", r);
	for (m = 0; same && m < 100; m++)
		same = same_call(p[0], p[1], 1024);
	CHECK(same, "%s: an envelope edited in the silence differs in call %d", r, m);
	for (j = 0; j < 2; j++) {
		tabby_player_destroy(p[j]);
		tabby_song_release(&song[j]);
	}
}

/* A channel whose first note has no number and plays the instrument named alone before it, which
 * hasn't started: it's silent until the number on row 10. An edit of the envelopes in between is
 * as if the song had been like that from the start, and one that moves the instrument isn't heard. */
static void xm_waiting(int ruleset, const char *r, int move)
{
	struct tabby_player_voice v;
	struct tabby_song song[2];
	tabby_player *p[2];
	tabby_edit *e;
	int j, m, same = 1;

	for (j = 0; j < 2; j++) {
		struct tabby_song_cell *c;

		xm_song(&song[j], ruleset, 0, 1);
		xm_from_fields(&song[j], r);
		tabby_edit_begin(&e, song[j].sequence);
		c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		for (m = 0; m < 64; m++)
			memset(&c[64 * m], 0, sizeof(*c));
		c[0].instrument = c[64 * 10].instrument = 1;
		c[64 * 2].note = 61;
		c[64 * 2].type[1] = TABBY_CMD_XM_EFFECT(12);
		c[64 * 2].param[1] = 64;
		c[64 * 12] = c[64 * 2];
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: waiting cells", r);
	}
#define NEW_ENVELOPE(s) EDIT_INSTRUMENT(s, 1, (in->env[0].values[0] = 40, in->env[0].ticks[1] = 7, in->env[1].values[0] = 9))
	if (!move)
		NEW_ENVELOPE(song[0]);
	for (j = 0; j < 2; j++) {
		p[j] = player_on(&song[j], ruleset, 0, NULL);
		xm_ticks(p[j], 4 * 6, &v);
		CHECK(look(p[j], &v, 1) && !v.final_volume, "%s: an instrument that hasn't started is heard", r);
	}
	if (move) {
		static const uint32_t from[3] = { 0, 0, 1 };

		tabby_edit_begin(&e, song[1].sequence);
		tabby_edit_map_instruments(e, from, 3, 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: move", r);
	} else {
		NEW_ENVELOPE(song[1]);
	}
#undef NEW_ENVELOPE
	for (m = 0; same && m < 60; m++)
		same = same_call(p[0], p[1], 1024);
	CHECK(same, "%s: an edit %d before the instrument starts differs in call %d", r, move, m);
	CHECK(look(p[1], &v, 1) && v.final_volume > 0, "%s: the number doesn't start the instrument", r);
	/* A seek keeps the instrument named and not started, whether or not it cuts the voice: the note
	 * on row 2 is silent after a seek to row 1. After one to row 9 the number on row 10 starts it
	 * for the note on row 12, and so does the number on row 0 after one to row 0 that keeps the
	 * voice. One that cuts it there is a full reset, and the song begins as it did at first. */
	for (m = 0; m < 6; m++) {
		static const int rows[3] = { 1, 9, 0 };
		tabby_player *q = p[m & 1];
		const int cut = m & 1, to = rows[m / 2];

		tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
		xm_ticks(q, 4 * 6, &v);
		tabby_player_seek(q, 0, to, cut ? TABBY_SEEK_CUT : TABBY_SEEK_KEEP);
		xm_ticks(q, 4 * 6, &v);
		CHECK(look(q, &v, 1) && !v.final_volume == (to == 1 || (cut && !to)), "%s: a seek to row %d that %s", r,
			to, cut ? "cuts" : "keeps");
	}
	for (j = 0; j < 2; j++) {
		tabby_player_destroy(p[j]);
		tabby_song_release(&song[j]);
	}
}

/* What an edit of an XM instrument does to its envelopes and its autovibrato */
static void xm_envelopes(int ruleset, const char *r)
{
	struct tabby_player_voice v, w;
	struct tabby_song song, other;
	tabby_player *p, *q;
	int k, sweep;

	/* held at the sustain point: its level, its place both ways, and the end of the wait */
	xm_song(&song, ruleset, 0, 1);
	p = player_on(&song, ruleset, 0, NULL);
	xm_ticks(p, 40, &v);
	CHECK(v.envelope[0] == 20 && v.envelope[1] == 20, "%s: a held envelope is at %d and %d", r, v.envelope[0], v.envelope[1]);
	EDIT_INSTRUMENT(song, 1, in->env[0].values[2] = 20);
	xm_ticks(p, 2, &w);
	CHECK(w.envelope[0] == 20 && abs(2 * w.final_volume - v.final_volume) < 40, "%s: a held point at half: %d of %d", r,
		w.final_volume, v.final_volume);
	EDIT_INSTRUMENT(song, 1, in->env[0].ticks[2] = 15);
	xm_ticks(p, 3, &v);
	CHECK(v.envelope[0] == 15 && v.final_volume == w.final_volume, "%s: a held point moved back: at %d, %d of %d", r,
		v.envelope[0], v.final_volume, w.final_volume);
	EDIT_INSTRUMENT(song, 1, in->env[0].ticks[2] = 18);
	xm_ticks(p, 6, &v);
	CHECK(v.envelope[0] == 18 && v.final_volume == w.final_volume, "%s: a held point moved on: at %d, %d of %d", r,
		v.envelope[0], v.final_volume, w.final_volume);
	EDIT_INSTRUMENT(song, 1, in->flags &= ~TABBY_INS_ENV_SUSTAIN);
	xm_ticks(p, 5, &v);
	CHECK(v.envelope[0] > 18 && v.final_volume < w.final_volume, "%s: no sustain: at %d, %d of %d", r, v.envelope[0],
		v.final_volume, w.final_volume);
	/* off is the full level, and on again starts it */
	EDIT_INSTRUMENT(song, 1, in->flags &= ~TABBY_INS_ENV_ON);
	xm_ticks(p, 1, &v);
	CHECK(v.envelope[0] == -1 && v.final_volume > 3 * w.final_volume, "%s: no envelope: %d of %d", r, v.final_volume,
		w.final_volume);
	EDIT_INSTRUMENT(song, 1, in->flags |= TABBY_INS_ENV_ON);
	xm_ticks(p, 1, &w);
	CHECK(w.envelope[0] == 0 && w.final_volume < v.final_volume / 4, "%s: an envelope switched on: at %d, %d of %d", r,
		w.envelope[0], w.final_volume, v.final_volume);
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* a pan envelope still waits after the key off, and follows its point */
	xm_song(&song, ruleset, 0, 1);
	p = player_on(&song, ruleset, 0, NULL);
	xm_ticks(p, XM_KEY_OFF + 5, &v);
	EDIT_INSTRUMENT(song, 1, (in->env[1].values[2] = 32, in->env[1].ticks[2] = 25));
	xm_ticks(p, 9, &w);
	CHECK(v.envelope[1] == 20 && w.envelope[1] == 25 && v.final_pan > 128 && abs(w.final_pan - 128) < 2,
		"%s: a released pan envelope goes from %d to %d, pan %d to %d", r, v.envelope[1], w.envelope[1], v.final_pan,
		w.final_pan);
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* an edit after the sample has ended: the next note goes on with the same envelopes */
	xm_song(&song, ruleset, 2, 1);
	p = player_on(&song, ruleset, 0, NULL);
	xm_ticks(p, 40, &v);
	CHECK(!look(p, &v, 1), "%s: a sample that's over sounds", r);
	EDIT_INSTRUMENT(song, 1, (in->env[0].nodes = 2, in->env[0].ticks[1] = 5, in->env[0].values[1] = 32, in->fadeout = 0,
		in->flags &= ~TABBY_INS_ENV_SUSTAIN));
	xm_ticks(p, 20 * 6 + 2 - 40, &v);
	xm_ticks(p, 5, &w);
	CHECK(v.final_volume && v.final_volume == w.final_volume, "%s: past the end of an envelope edited in silence: %d, then %d",
		r, v.final_volume, w.final_volume);
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* the autovibrato's sweep keeps the ticks it has run, through an edit and back */
	for (sweep = 0; sweep < 256; sweep += 51)
		for (k = 0; k < 2; k++) {
			int m, alike = 1;

			xm_song(&song, ruleset, 0, 1);
			xm_song(&other, ruleset, 0, 1);
			p = player_on(&song, ruleset, 0, NULL);
			q = player_on(&other, ruleset, 0, NULL);
			xm_ticks(p, 30, &v);
			xm_ticks(q, 30, &v);
			EDIT_INSTRUMENT(song, 1, in->vib_sweep = (uint8_t)sweep);
			if (k)
				EDIT_INSTRUMENT(song, 1, in->vib_sweep = 60);
			for (m = 0; m < 20; m++)
				alike &= same_call(p, q, 1024);
			CHECK(alike == k, "%s: a sweep of %d%s", r, sweep, k ? " and back" : "");
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&song);
			tabby_song_release(&other);
		}
}

/* The other kind of slides while a slide is going on: silence, and the next note with a number
 * is that of a new player on the edited song. The slide's
 * target is gone, but a later 3xx with a note sets one. */
static void xm_slides(int ruleset, const char *r)
{
	static const int at[] = { 8, 15, 27, 100 };
	struct tabby_player_voice v, w;
	struct tabby_song song;
	tabby_player *p, *q;
	size_t i;
	int linear, m;

	for (linear = 0; linear < 2; linear++)
		for (i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
			xm_song(&song, ruleset, 1, linear);
			EDIT_INSTRUMENT(song, 1, in->vib_depth = 0);
			p = player_on(&song, ruleset, 0, NULL);
			xm_ticks(p, at[i], &v);
			EDIT_SONG(song.sequence, st->flags ^= TABBY_SONG_LINEAR);
			CHECK(!look(p, &v, 1), "%s: a note sounds after the slides changed at tick %d", r, at[i]);
			q = player_on(&song, ruleset, 0, NULL);
			xm_ticks(p, 185 - at[i], &v);
			xm_ticks(q, 185, &w);
			CHECK(v.step == w.step && v.step && v.final_volume == w.final_volume, "%s: slides changed at tick %d: step %d, not %d",
				r, at[i], (int)v.step, (int)w.step);
			for (m = 0; m < 5; m++)
				if (!same_call(p, q, 1024)) {
					CHECK(0, "%s: slides changed at tick %d: call %d", r, at[i], m);
					break;
				}
			/* the 3xx with a note is on tick 12 */
			if (at[i] < 12)
				xm_ticks(q, 12, &v);
			xm_ticks(p, 12, &w);
			CHECK(v.step == w.step, "%s: slides changed at tick %d: a slide goes from step %d to %d", r, at[i], (int)v.step,
				(int)w.step);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&song);
		}
}

/* The same while the channel has a slide target and hasn't started a note. Until row 1 there's a
 * 3xx to come that sets one in the new units, so a new player does the same. After it there's none. */
static void xm_slides_first(int ruleset, const char *r)
{
	struct tabby_player_voice v, w;
	struct tabby_song song;
	tabby_player *p, *q;
	int linear, late, m;

	for (linear = 0; linear < 2; linear++)
		for (late = 0; late < 2; late++) {
			xm_song(&song, ruleset, 3, linear);
			EDIT_INSTRUMENT(song, 1, in->vib_depth = 0);
			p = player_on(&song, ruleset, 0, NULL);
			xm_ticks(p, late ? 9 : 3, &v);
			CHECK(!look(p, &v, 1), "%s: a slide starts an XM's first note", r);
			EDIT_SONG(song.sequence, st->flags ^= TABBY_SONG_LINEAR);
			q = player_on(&song, ruleset, 0, NULL);
			xm_ticks(q, late ? 9 : 3, &v);
			xm_ticks(p, late ? 11 : 17, &v);
			xm_ticks(q, late ? 11 : 17, &w);
			CHECK(v.step && v.step == w.step, "%s: a first note after the slides changed: step %d, not %d", r, (int)v.step,
				(int)w.step);
			for (m = 0; m < 20 && !late; m++)
				if (!same_call(p, q, 1024)) {
					CHECK(0, "%s: a first slide after the slides changed: call %d", r, m);
					break;
				}
			if (late) {
				xm_ticks(p, 20, &w);
				CHECK(v.step == w.step, "%s: a target from before the slides changed: step %d to %d", r, (int)v.step, (int)w.step);
				v = w;
				xm_ticks(q, 20, &w);
				CHECK(v.step != w.step, "%s: a target from before the first note does nothing", r);
			}
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&song);
		}
}

/* The same edits under a pool's notes */
static void xm_pool(int ruleset, const char *r)
{
	static const int at[] = { 3, 12, 25, 60 };
	static const uint32_t from[] = { 0, 0, 1 };
	static float x[2][2 * 882];
	struct tabby_preview_options vo;
	struct tabby_song song[2];
	struct tabby_note note;
	tabby_edit *e;
	size_t i;
	int j, k, m, off;

	tabby_preview_options_default(&vo);
	vo.ruleset = ruleset;
	vo.rate = 44100;
	for (i = 0; i < sizeof(at) / sizeof(at[0]); i++)
		for (off = 0; off < 2; off++)
			for (k = 0; k < 4; k++) {
				tabby_preview *pool[2];
				uint32_t id[2];
				int loud = 0;

				for (j = 0; j < 2; j++) {
					xm_song(&song[j], ruleset, 0, 1);
					xm_from_fields(&song[j], r);
					tabby_preview_create(&pool[j], &vo);
					memset(&note, 0, sizeof(note));
					note.size = sizeof(note);
					note.cell.note = 61;
					note.cell.instrument = 1;
					note.bank = song[j].bank;
					note.instruments = song[j].instruments;
					CHECK(tabby_preview_note_on(pool[j], &note, &id[j]) == TABBY_PLAYER_OK, "%s: a pool's XM note", r);
				}
				for (m = 0; m < 160; m++) {
					if (off && m == at[i] - 1)
						for (j = 0; j < 2; j++)
							tabby_preview_note_off(pool[j], id[j], TABBY_NOTE_RELEASE);
					if (m == at[i] && k == 0) {
						EDIT_INSTRUMENT(song[1], 1, (in->env[0].values[2] = 3, in->env[0].nodes = 3, in->vib_sweep = 0));
						EDIT_INSTRUMENT(song[1], 1, (in->env[0] = song[0].instruments->ins[0]->env[0],
							in->vib_sweep = song[0].instruments->ins[0]->vib_sweep));
					} else if (m == at[i] && k == 1) {
						tabby_edit_begin(&e, song[1].sequence);
						tabby_edit_map_instruments(e, from, 3, 1);
						CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: moving a pool's XM instrument", r);
					} else if (m == at[i] && k == 2) {
						tabby_edit_begin(&e, song[1].sequence);
						tabby_edit_instrument_remove(e, 1);
						CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: removing a pool's XM instrument", r);
					} else if (m == at[i] && k == 3) {
						EDIT_INSTRUMENT(song[1], 1, (in->env[0].nodes = 2, in->env[1].nodes = 1, in->vib_sweep = 1));
					}
					for (j = 0; j < 2; j++)
						tabby_preview_render(pool[j], x[j], 882, TABBY_PLAYER_FLOAT);
					if ((k == 1 || (k == 0 && at[i] < 60)) && memcmp(x[0], x[1], sizeof(x[0]))) {
						CHECK(0, "%s: a pool's XM edit %d at tick %d%s changes tick %d", r, k, at[i], off ? ", released" : "", m);
						break;
					}
					for (j = 0; j < 2 * 882 && m > at[i] + 2; j++)
						loud += x[1][j] != 0;
				}
				CHECK((k == 2) == !loud, "%s: a pool's XM edit %d at tick %d: %d samples", r, k, at[i], loud);
				for (j = 0; j < 2; j++) {
					tabby_preview_destroy(pool[j]);
					tabby_song_release(&song[j]);
				}
			}
}

/* Applies one edit of instrument n, as an edit test's own check of the result */
#define TRY_INSTRUMENT(error, q, n, what) \
	do { \
		tabby_edit *e_; \
		struct tabby_song_instrument *in; \
		tabby_edit_begin(&e_, q); \
		in = tabby_edit_instrument(e_, n); \
		what; \
		(error) = tabby_edit_apply(e_, NULL, NULL, NULL); \
	} while (0)

static int same_envelopes(const struct tabby_song_instrument *a, const struct tabby_song_instrument *b)
{
	int e, k, same = 1;

	for (e = 0; e < 3; e++) {
		const struct tabby_song_envelope *x = &a->env[e], *y = &b->env[e];

		same &= x->nodes == y->nodes && x->loop_start == y->loop_start && x->loop_end == y->loop_end
			&& x->sustain_start == y->sustain_start && x->sustain_end == y->sustain_end;
		for (k = 0; k < TABBY_ENV_NODES; k++)
			same &= x->ticks[k] == y->ticks[k] && x->values[k] == y->values[k];
	}
	return same;
}

/* An IT song whose envelopes have nodes out of order: taken out and put back, and edited
 * around the odd nodes */
static void turned_nodes(const char *path, int ruleset, const char *r)
{
	struct tabby_song a, b;
	struct tabby_song_instrument was[2];
	const uint32_t count = 2;
	uint32_t n;
	int error, e, k;

	if (import(path, ruleset, NULL, &a) != TABBY_SONG_OK || import(path, ruleset, NULL, &b) != TABBY_SONG_OK) {
		CHECK(0, "%s: no import", path);
		return;
	}
	for (n = 0; n < count; n++) {
		was[n] = *b.instruments->ins[n];
		TRY_INSTRUMENT(error, b.sequence, n + 1, for (e = 0; e < 3; e++) tabby_song_envelope_default(&in->env[e], e));
		CHECK(error == TABBY_SONG_OK, "%s %s: plain envelopes gave %d", path, r, error);
	}
	for (n = 0; n < count; n++) {
		TRY_INSTRUMENT(error, b.sequence, n + 1, memcpy(in->env, was[n].env, sizeof(in->env)));
		CHECK(error == TABBY_SONG_OK, "%s %s: the file's envelopes gave %d", path, r, error);
		CHECK(same_envelopes(b.instruments->ins[n], &was[n]), "%s %s: instrument %u reads back differently", path, r,
			(unsigned)n + 1);
	}
	CHECK(plays_alike(&a, &b, ruleset), "%s %s: the envelopes put back play differently", path, r);
	/* every field but the nodes, then one value of each envelope */
	for (n = 0; n < count; n++) {
		TRY_INSTRUMENT(error, b.sequence, n + 1, (in->fadeout++, in->global_volume--, in->nna ^= 1, in->pan = 9));
		CHECK(error == TABBY_SONG_OK && same_envelopes(b.instruments->ins[n], &was[n]), "%s %s: other fields gave %d", path, r,
			error);
		for (e = 0; e < 3; e++)
			for (k = 0; k < was[n].env[e].nodes; k++) {
				const uint8_t value = (uint8_t)(was[n].env[e].values[k] ? was[n].env[e].values[k] - 1 : 1);

				TRY_INSTRUMENT(error, b.sequence, n + 1, in->env[e].values[k] = value);
				CHECK(error == TABBY_SONG_OK, "%s %s: a value gave %d", path, r, error);
				was[n].env[e].values[k] = value;
				CHECK(same_envelopes(b.instruments->ins[n], &was[n]), "%s %s: a value changed another node", path, r);
			}
	}
	tabby_song_release(&a);
	tabby_song_release(&b);
}

/* What an edited envelope can't have, and the values above 64 that it can */
static void envelope_limits(int ruleset, const char *r)
{
	struct tabby_song song;
	struct tabby_song_instrument was;
	int error;

	instrument_song(&song, ruleset);
	was = *song.instruments->ins[0];
#define REFUSED(what, text) \
	do { \
		TRY_INSTRUMENT(error, song.sequence, 1, what); \
		CHECK(error == TABBY_SONG_ERR_ARGUMENT && same_envelopes(song.instruments->ins[0], &was), "%s: %s gave %d", r, text, \
			error); \
	} while (0)
#define TAKEN(what, text) \
	do { \
		TRY_INSTRUMENT(error, song.sequence, 1, what); \
		CHECK(error == TABBY_SONG_OK, "%s: %s gave %d", r, text, error); \
		was = *song.instruments->ins[0]; \
	} while (0)
	REFUSED(in->env[0].ticks[1] = -1, "tick -1");
	REFUSED(in->env[0].ticks[1] = 65536, "tick 65536");
	REFUSED(in->env[0].nodes = 33, "33 nodes");
	TAKEN((in->env[0].ticks[0] = 65535, in->env[0].ticks[1] = 0), "ticks 65535 and 0");
	TAKEN((in->env[0].ticks[0] = 0, in->env[0].ticks[1] = 50), "ticks 0 and 50");
	/* an old IT instrument can have them from its file */
	TAKEN(in->env[0].values[1] = 65, "value 65");
	TAKEN((in->env[1].ticks[0] = 0, in->env[1].values[0] = 255), "value 255 in the pan envelope");
	CHECK(was.env[0].values[1] == 65 && was.env[1].values[0] == 255, "%s: values %d and %d", r, was.env[0].values[1],
		was.env[1].values[0]);
	TAKEN(in->env[0].values[1] = 200, "value 200");
	TAKEN(in->env[0].ticks[1] = 60, "another tick beside value 200");
	TAKEN(in->env[0].values[1] = 201, "value 201");
	TAKEN(in->fadeout = 64 * 65535, "the longest fadeout");
	/* filled: with 2 nodes, up to 2 of them */
	TAKEN(in->env[0].filled = 1, "1 node filled");
	CHECK(was.env[0].filled == 1 && was.edited & TABBY_EDITED_ENVELOPE, "%s: filled %d", r, was.env[0].filled);
	TAKEN(in->fadeout = 9, "another part");
	CHECK(was.env[0].filled == 1, "%s: filled %d after an edit of another part", r, was.env[0].filled);
	TAKEN(in->env[0].values[1] = 3, "a value beside it");
	CHECK(was.env[0].filled == 0, "%s: filled %d in an envelope that changed", r, was.env[0].filled);
	TAKEN((in->env[0].values[1] = 4, in->env[0].filled = 2), "a value and filled");
	CHECK(was.env[0].filled == 2, "%s: filled %d, given with a value", r, was.env[0].filled);
	REFUSED(in->env[0].filled = 3, "3 nodes filled");
	REFUSED((in->env[0].nodes = 3, in->env[0].ticks[2] = 90, in->env[0].filled = 1), "1 of 3 nodes filled");
	/* the old record taken out first, so the same filled is the host's */
	{
		tabby_edit *e;

		tabby_edit_begin(&e, song.sequence);
		tabby_edit_instrument_remove(e, 1);
		*tabby_edit_instrument(e, 1) = was;
		tabby_edit_instrument(e, 1)->env[0].values[1] = 5;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && song.instruments->ins[0]->env[0].filled == 2
			&& song.instruments->ins[0]->env[0].values[1] == 5, "%s: a record in place of another", r);
		was = *song.instruments->ins[0];
	}
	REFUSED(in->fadeout = 64 * 65535 + 1, "a longer fadeout");
#undef REFUSED
#undef TAKEN
	tabby_song_release(&song);
}

/* An IT file with bytes of its first instrument changed, or none with count 0 */
struct byte_at { int at, value; };

static int import_changed(const char *path, int ruleset, const struct byte_at *b, int count, struct tabby_song *song)
{
	static unsigned char d[1 << 18];
	struct tabby_song_options so;
	FILE *f = fopen(path, "rb");
	const size_t n = f ? fread(d, 1, sizeof(d), f) : 0;
	size_t at;
	int k;

	if (f)
		fclose(f);
	memset(song, 0, sizeof(*song));
	if (n < 0xC4)
		return -1;
	at = 0xC0 + (d[32] | (size_t)d[33] << 8);
	at = d[at] | (size_t)d[at + 1] << 8 | (size_t)d[at + 2] << 16;
	for (k = 0; k < count; k++)
		d[at + (size_t)b[k].at] = (unsigned char)b[k].value;
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	return tabby_song_import(d, n, &so, song);
}

/* An IT song's envelope edited to what another file has, against an import of that file: the
 * nodes the file lacks, and loops and sustains past the last node */
static void envelopes_of_files(const char *path, int ruleset, const char *r, int *heard)
{
	static const int pairs[][4] = { { 0, 0, 0, 0 }, { 0, 1, 0, 1 }, { 1, 1, 0, 0 }, { 1, 1, 1, 1 }, { 0, 0, 1, 1 }, { 0, 1, 1, 1 } };
	int e, i, k, from, to, error;

	for (e = 0; e < 3; e++) {
		const int at = 0x130 + 82 * e;
		const uint32_t on = TABBY_INS_ENV_ON << (4 * e), other = (uint32_t)(TABBY_INS_ENV_LOOP | TABBY_INS_ENV_SUSTAIN) << (4 * e);

		/* 0, 1, and 2 nodes in the file, the envelope off, into each of them with it on */
		for (from = 0; from < 3; from++)
			for (to = 0; to < 3; to++) {
				const struct byte_at off[2] = { { at, 0 }, { at + 1, from } }, want[2] = { { at, 1 }, { at + 1, to } };
				const struct byte_at two[2] = { { at, 1 }, { at + 1, 2 } };
				struct tabby_song a, b, c;

				if (import_changed(path, ruleset, off, 2, &a) != TABBY_SONG_OK
				    || import_changed(path, ruleset, want, 2, &b) != TABBY_SONG_OK
				    || import_changed(path, ruleset, two, 2, &c) != TABBY_SONG_OK) {
					CHECK(0, "%s %s: no import", path, r);
					return;
				}
				*heard += !plays_alike(&b, &c, ruleset);
				TRY_INSTRUMENT(error, a.sequence, 1, (in->flags = (in->flags & ~other) | on, in->env[e].filled = (uint8_t)(2 - to)));
				CHECK(error == TABBY_SONG_OK && a.instruments->ins[0]->env[e].filled == 2 - to && plays_alike(&a, &b, ruleset),
					"%s %s: envelope %d with %d nodes, edited to %d", path, r, e, from, to);
				tabby_song_release(&a);
				tabby_song_release(&b);
				tabby_song_release(&c);
			}
		/* loops and sustains at the last node and the slot past it */
		for (i = 0; i < 6; i++)
			for (k = 1; k < 8; k += 2) {
				struct tabby_song a, b;
				struct byte_at want[5];
				struct tabby_song_instrument was;
				int nodes, j;

				if (import(path, ruleset, NULL, &a) != TABBY_SONG_OK)
					return;
				nodes = a.instruments->ins[0]->env[e].nodes;
				want[0].at = at;
				want[0].value = k;
				for (j = 0; j < 4; j++) {
					want[1 + j].at = at + 2 + j;
					want[1 + j].value = nodes - 1 + pairs[i][j];
				}
				if (import_changed(path, ruleset, want, 5, &b) != TABBY_SONG_OK) {
					tabby_song_release(&a);
					return;
				}
				*heard += !plays_alike(&a, &b, ruleset);
				was = *b.instruments->ins[0];
				TRY_INSTRUMENT(error, a.sequence, 1, (in->env[e] = was.env[e], in->flags = was.flags));
				CHECK(error == TABBY_SONG_OK && same_envelopes(a.instruments->ins[0], &was) && plays_alike(&a, &b, ruleset),
					"%s %s: envelope %d, flags %d, loops %d", path, r, e, k, i);
				/* and with another count on the way */
				TRY_INSTRUMENT(error, a.sequence, 1, tabby_song_envelope_default(&in->env[e], e));
				TRY_INSTRUMENT(error, a.sequence, 1, in->env[e] = was.env[e]);
				CHECK(error == TABBY_SONG_OK && same_envelopes(a.instruments->ins[0], &was) && plays_alike(&a, &b, ruleset),
					"%s %s: envelope %d, flags %d, loops %d, put back", path, r, e, k, i);
				tabby_song_release(&a);
				tabby_song_release(&b);
			}
	}
}

/* A held note with the first instrument on a sample of its own, in a song without notes */
static void add_note(struct tabby_song *song)
{
	struct tabby_song_sample *in;
	struct tabby_song_cell *c;
	int16_t *wave;
	tabby_edit *e;
	int k;

	tabby_edit_begin(&e, song->sequence);
	wave = tabby_edit_sample_data(e, 1, 2000, TABBY_DATA_16BIT);
	for (k = 0; wave && k < 2000; k++)
		wave[k] = (int16_t)(k * 13);
	in = tabby_edit_sample(e, 1);
	in->loop_start = 0;
	in->loop_end = 2000;
	in->c5speed = 22050;
	in->volume = 256;
	in->global_volume = 64;
	in->flags = TABBY_SAMPLE_16BIT | TABBY_SAMPLE_LOOP;
	for (k = 0; k < 120; k++)
		tabby_edit_instrument(e, 1)->sample_map[k] = 1;
	c = tabby_edit_pattern(e, song->sequence->orders[0], 64, TABBY_FORM_SOURCE);
	c[0].note = TABBY_NOTE_FIRST + 60;
	c[0].instrument = 1;
	c[64 * 20].note = TABBY_NOTE_OFF;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "a note in an old song");
}

/* The same for an old instrument, whose file can name any node */
static void old_envelope(const char *path, int ruleset, const char *r, int *heard)
{
	static const int numbers[][4] = { { 0, 1, 1, 200 }, { 200, 255, 1, 1 }, { 2, 1, 2, 0 }, { 0, 31, 31, 32 }, { 25, 26, 0, 24 } };
	int i, k, error;

	for (i = 0; i < 5; i++)
		for (k = 1; k < 8; k += 2) {
			/* with nodes at ticks 0, 10, 25, and 40 */
			const struct byte_at want[13] = { { 17, k }, { 18, numbers[i][0] }, { 19, numbers[i][1] }, { 20, numbers[i][2] },
				{ 21, numbers[i][3] }, { 504, 0 }, { 505, 64 }, { 506, 10 }, { 507, 20 }, { 508, 25 }, { 509, 60 },
				{ 510, 40 }, { 511, 8 } };
			const struct byte_at plain[9] = { { 17, 1 }, want[5], want[6], want[7], want[8], want[9], want[10], want[11], want[12] };
			struct tabby_song a, b;
			struct tabby_song_instrument was;

			if (import_changed(path, ruleset, plain, 9, &a) != TABBY_SONG_OK
				|| import_changed(path, ruleset, want, 13, &b) != TABBY_SONG_OK) {
				CHECK(0, "%s %s: no import", path, r);
				return;
			}
			add_note(&a);
			add_note(&b);
			*heard += !plays_alike(&a, &b, ruleset);
			was = *b.instruments->ins[0];
			TRY_INSTRUMENT(error, a.sequence, 1, (in->env[0] = was.env[0], in->flags = was.flags));
			CHECK(error == TABBY_SONG_OK && same_envelopes(a.instruments->ins[0], &was) && plays_alike(&a, &b, ruleset),
				"%s %s: old envelope, flags %d, loops %d", path, r, k, i);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
}

/* A song with a loop or sustain past the last node: kept by edits of other parts and of the
 * node count, taken as given otherwise, and never run by BASS */
static void loops_past_nodes(const char *path, int ruleset, const char *r)
{
	const int it_file = strstr(path, ".it") != NULL, bass = ruleset != TABBY_SONG_RULES_IT;
	struct tabby_song a, b;
	struct tabby_song_instrument was;
	int error, e, past = 0;

	if (import(path, ruleset, NULL, &a) != TABBY_SONG_OK || import(path, ruleset, NULL, &b) != TABBY_SONG_OK) {
		CHECK(0, "%s: no import", path);
		return;
	}
	was = *a.instruments->ins[0];
	for (e = 0; e < 3; e++) {
		const struct tabby_song_envelope *env = &was.env[e];
		const uint32_t loop = TABBY_INS_ENV_LOOP << (4 * e), sustain = TABBY_INS_ENV_SUSTAIN << (4 * e);
		const int loop_past = env->loop_end >= env->nodes, sustain_past = env->sustain_end >= env->nodes;
		struct tabby_song_instrument want;
		int k;

		if (!(((was.flags & loop) && loop_past) || ((was.flags & sustain) && sustain_past)))
			continue;
		past++;
		/* A value there and back, with a slot past the nodes that isn't the host's to set. Those that no
		 * loop or sustain names are 0 once the envelope has changed. */
		TRY_INSTRUMENT(error, b.sequence, 1, (in->env[e].values[0] = 5, in->env[e].ticks[31] = 77, in->env[e].values[31] = 7));
		want = was;
		for (k = env->nodes; k < TABBY_ENV_NODES; k++)
			if (k != env->loop_start && k != env->loop_end && k != env->sustain_start && k != env->sustain_end)
				want.env[e].ticks[k] = want.env[e].values[k] = 0;
		want.env[e].values[0] = 5;
		CHECK(error == TABBY_SONG_OK && same_envelopes(b.instruments->ins[0], &want), "%s %s: a value gave %d", path, r, error);
		TRY_INSTRUMENT(error, b.sequence, 1, in->env[e].values[0] = was.env[e].values[0]);
		want.env[e].values[0] = was.env[e].values[0];
		CHECK(error == TABBY_SONG_OK && same_envelopes(b.instruments->ins[0], &want), "%s %s: a value put back gave %d", path, r,
			error);
		/* BASS takes an XM's or MO3's envelope from the fields once it's edited */
		if (!bass || it_file)
			CHECK(plays_alike(&a, &b, ruleset), "%s %s: a value there and back plays differently", path, r);
		if (bass) {
			struct tabby_song c;

			import(path, ruleset, NULL, &c);
			TRY_INSTRUMENT(error, c.sequence, 1, in->env[e].values[0] = 5);
			TRY_INSTRUMENT(error, c.sequence, 1, (in->env[e].values[0] = was.env[e].values[0],
				in->flags &= ~((loop_past ? loop : 0) | (sustain_past ? sustain : 0))));
			CHECK(error == TABBY_SONG_OK && plays_alike(&b, &c, ruleset), "%s %s: a loop past the nodes is heard", path, r);
			tabby_song_release(&c);
		}
		/* a node more: the numbers stay, with the slots they name, and the other slots past the new
		 * count are 0 */
		TRY_INSTRUMENT(error, b.sequence, 1, (k = in->env[e].nodes++, in->env[e].ticks[k] = 200, in->env[e].values[k] = 9));
		{
			const struct tabby_song_envelope *now = &b.instruments->ins[0]->env[e];
			int right = 1;

			for (k = now->nodes; k < TABBY_ENV_NODES; k++)
				right &= now->ticks[k] == (k == env->loop_start || k == env->loop_end || k == env->sustain_start
					|| k == env->sustain_end ? env->ticks[k] : 0);
			CHECK(error == TABBY_SONG_OK && right && now->nodes == env->nodes + 1 && now->ticks[env->nodes] == 200
				&& now->loop_end == env->loop_end && now->loop_start == env->loop_start
				&& now->sustain_end == env->sustain_end && now->sustain_start == env->sustain_start,
				"%s %s: a node more leaves loop %d to %d and sustain %d to %d", path, r, now->loop_start, now->loop_end,
				now->sustain_start, now->sustain_end);
		}
		tabby_song_release(&b);
		/* the numbers as they're given, and the tick of a slot that one of them names */
		import(path, ruleset, NULL, &b);
		TRY_INSTRUMENT(error, b.sequence, 1, (in->env[e].loop_end = 31, in->env[e].ticks[31] = 500, in->env[e].ticks[30] = 400));
		CHECK(error == TABBY_SONG_OK && b.instruments->ins[0]->env[e].loop_end == 31
			&& b.instruments->ins[0]->env[e].ticks[31] == 500 && b.instruments->ins[0]->env[e].ticks[30] == 0
			&& b.instruments->ins[0]->env[e].sustain_start == env->sustain_start
			&& b.instruments->ins[0]->env[e].sustain_end == env->sustain_end, "%s %s: the loop's end alone", path, r);
		TRY_INSTRUMENT(error, b.sequence, 1, in->env[e].ticks[31] = 65536);
		CHECK(error == TABBY_SONG_ERR_ARGUMENT, "%s %s: tick 65536 past the nodes gave %d", path, r, error);
		TRY_INSTRUMENT(error, b.sequence, 1, (in->env[e].sustain_start = 1, in->env[e].sustain_end = 0));
		CHECK(error == TABBY_SONG_OK && b.instruments->ins[0]->env[e].sustain_start == 1
			&& b.instruments->ins[0]->env[e].sustain_end == 0, "%s %s: a sustain that ends before it starts", path, r);
		tabby_song_release(&b);
		import(path, ruleset, NULL, &b);
	}
	CHECK(past, "%s %s: no loop past the nodes", path, r);
	tabby_song_release(&a);
	tabby_song_release(&b);
}

/* An MO3 with envelopes that have fewer than two nodes in the file: BASS has as many of them
 * after an edit of something else. Returns how many there are. */
static int short_envelopes(const char *path, int ruleset, const char *r)
{
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	struct tabby_song a, b;
	uint32_t n;
	int e, error, found = 0;

	if (import(path, ruleset, NULL, &a) != TABBY_SONG_OK)
		return 0;
	import(path, ruleset, NULL, &b);
	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	for (n = 1; n <= tabby_song_instruments_count(b.instruments); n++)
		if (tabby_song_instruments_get(b.instruments, n)) {
			TRY_INSTRUMENT(error, b.sequence, n, in->nna ^= 1);
			CHECK(error == TABBY_SONG_OK, "%s %s: another note action gave %d", path, r, error);
		}
	if (tabby_bass_derive(a.sequence, ruleset, &mem, &x) == 0) {
		if (tabby_bass_derive(b.sequence, ruleset, &mem, &y) == 0) {
			for (n = 0; n < (uint32_t)x.instrument_count && n < tabby_song_instruments_count(a.instruments); n++)
				for (e = 0; e < 3 && a.instruments->ins[n]; e++)
					if (a.sequence->profile.made_from == TABBY_SONG_FORMAT_IT && x.instruments[n].env[e].nodes < 2) {
						found++;
						CHECK(x.instruments[n].env[e].nodes == y.instruments[n].env[e].nodes, "%s %s: envelope %d has %d nodes, not %d",
							path, r, e, y.instruments[n].env[e].nodes, x.instruments[n].env[e].nodes);
					}
			tabby_bass_free(&y);
		}
		tabby_bass_free(&x);
	}
	tabby_song_release(&a);
	tabby_song_release(&b);
	return found;
}

/* Random envelopes while the song plays */
static void envelope_storm(const char *path, int ruleset)
{
	struct tabby_song song;
	tabby_player *p = open_song(path, ruleset, -1, &song);
	static float x[2 * 1024];
	int m, j, error;

	if (!p)
		return;
	for (m = 0; m < 300; m++) {
		const uint32_t count = tabby_song_instruments_count(song.instruments);

		if (count) {
			struct tabby_song_envelope env;
			const int which = (int)(draw() % 3);

			memset(&env, 0, sizeof(env));
			env.nodes = (uint8_t)(draw() % 4 ? draw() % 33 : 2);
			env.filled = (uint8_t)(env.nodes == 2 ? draw() % 3 : 0);
			for (j = 0; j < TABBY_ENV_NODES; j++) {
				env.ticks[j] = (int32_t)(draw() % (m & 1 ? 65536 : 40));
				env.values[j] = (uint8_t)(draw() % 65);
			}
			env.loop_start = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env.loop_end = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env.sustain_start = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			env.sustain_end = (uint8_t)(draw() % (draw() % 4 ? 34 : 256));
			TRY_INSTRUMENT(error, song.sequence, 1 + draw() % count, (in->env[which] = env, in->flags = draw() & 0x3FFF));
			CHECK(error == TABBY_SONG_OK, "%s: random envelopes gave %d", path, error);
		}
		tabby_player_render(p, x, 1 + draw() % 1024, TABBY_PLAYER_FLOAT);
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* Envelopes that files have and a host wouldn't draw (SPEC-edit 8.1) */
static void envelopes(int n, char **files)
{
	int i, k, turned = 0, past = 0, heard[RULES] = { 0 }, old[RULES] = { 0 }, few = 0;

	for (k = 0; k < RULES; k++) {
		envelope_limits(rules[k].ruleset, rules[k].name);
		for (i = 0; i < n && bad < 20; i++) {
			if (strstr(files[i], "/order-")) {
				turned_nodes(files[i], rules[k].ruleset, rules[k].name);
				turned++;
			} else if (strstr(files[i], "/h23-old-layout.it")) {
				old_envelope(files[i], rules[k].ruleset, rules[k].name, &old[k]);
			} else if (strstr(files[i], "/loop-")) {
				loops_past_nodes(files[i], rules[k].ruleset, rules[k].name);
				if (strstr(files[i], ".it"))
					envelopes_of_files(files[i], rules[k].ruleset, rules[k].name, &heard[k]);
				past++;
			}
			if (k && strstr(files[i], ".mo3"))
				few += short_envelopes(files[i], rules[k].ruleset, rules[k].name);
			if (strstr(files[i], ".it") || strstr(files[i], ".xm") || strstr(files[i], ".mo3"))
				envelope_storm(files[i], rules[k].ruleset);
		}
	}
	CHECK(turned && past, "no songs with such envelopes");
	for (k = 0; k < RULES; k++)
		CHECK(heard[k] > 0 && old[k] > 0, "%s: the files' envelopes all play the same", rules[k].name);
	if (!bad)
		printf("     %d MO3 envelopes with fewer than two nodes in the file\n", few);
	if (!bad)
		printf("     old instruments' envelopes heard in %d, %d, and %d runs\n", old[0], old[1], old[2]);
	if (!bad)
		printf("     files' envelopes heard in %d, %d, and %d runs\n", heard[0], heard[1], heard[2]);
	if (!bad)
		printf("     %d runs with nodes out of order, %d with loops past the last node\n", turned, past);
}

static void instruments(int n, char **files)
{
	unsigned long songs = 0, nudged = 0, differ = 0;
	const char *what = "";
	int i, k, m, round, cut[2] = { 0, 0 }, turns = 0;

	for (k = 0; k < RULES; k++) {
		instrument_voices(rules[k].ruleset, rules[k].name);
		instrument_origins(rules[k].ruleset, rules[k].name);
		instrument_pool(rules[k].ruleset, rules[k].name);
		rebound(rules[k].ruleset, rules[k].name);
		instrument_numbers(rules[k].ruleset, rules[k].name);
		if (rules[k].ruleset == TABBY_SONG_RULES_IT)
			continue;
		xm_instruments(rules[k].ruleset, rules[k].name, 0);
		xm_instruments(rules[k].ruleset, rules[k].name, 1);
		xm_silent_edit(rules[k].ruleset, rules[k].name);
		xm_waiting(rules[k].ruleset, rules[k].name, 0);
		xm_waiting(rules[k].ruleset, rules[k].name, 1);
		xm_envelopes(rules[k].ruleset, rules[k].name);
		xm_slides(rules[k].ruleset, rules[k].name);
		xm_slides_first(rules[k].ruleset, rules[k].name);
		xm_pool(rules[k].ruleset, rules[k].name);
	}
	for (i = 0; i < n; i++)
		mo3_removed(files[i]);
	for (i = 0; i < n; i++)
		for (k = 1; k < RULES; k++)
			cut[strstr(files[i], ".mo3") != NULL] += late_cut(files[i], rules[k].ruleset, rules[k].name);
	for (i = 0; i < n; i++)
		for (k = 1; k < RULES; k++)
			turns += mo3_envelopes(files[i], rules[k].ruleset, rules[k].name);
	if (n && !bad)
		printf("     each envelope edited in %d MO3 runs\n", turns);
	if (n && !bad)
		printf("     key off with no envelope in %d XM and %d MO3 runs\n", cut[0], cut[1]);
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, -1, &a), *pb, *pc;

			if (!pa)
				continue;
			pb = open_song(files[i], rules[k].ruleset, -1, &b);
			if (!tabby_song_instruments_count(b.instruments)) {
				tabby_player_destroy(pa);
				tabby_player_destroy(pb);
				tabby_song_release(&a);
				tabby_song_release(&b);
				continue;
			}
			songs++;
			/* the fields say what the stored forms did */
			if (a.instruments->ins[0] && a.instruments->ins[0]->xm_env)
				one_envelope(files[i], rules[k].ruleset);
			nudge(b.sequence, 0);
			nudge(b.sequence, 1);
			if (k && instrument_differs(a.sequence, b.sequence, rules[k].ruleset, &what))
				differ++;
			for (m = 0; m < 60; m++)
				if (!same_call(pa, pb, 1024)) {
					printf("     %s %s: the stored form plays differently, call %d\n", files[i], rules[k].name, m);
					nudged++;
					break;
				}
			/* a player that has been there all along plays what a new one does */
			tabby_player_destroy(pa);
			for (round = 0; round < 3; round++) {
				tabby_edit *e;

				pa = player_on(&b, rules[k].ruleset, -1, NULL);
				tabby_edit_begin(&e, b.sequence);
				random_instruments(e, b.instruments);
				m = tabby_edit_apply(e, NULL, NULL, NULL);
				CHECK(m == TABBY_SONG_OK, "%s: random instruments gave %d", files[i], m);
				pc = player_on(&b, rules[k].ruleset, -1, NULL);
				for (m = 0; pa && pc && m < 30; m++) {
					tabby_player_render(pb, (float[2 * 512]){ 0 }, 512, TABBY_PLAYER_FLOAT);
					if (!same_call(pa, pc, 1024)) {
						CHECK(0, "%s %s: a new player on the edited instruments differs in call %d", files[i],
							rules[k].name, m);
						break;
					}
				}
				tabby_player_destroy(pa);
				tabby_player_destroy(pc);
			}
			tabby_player_destroy(pb);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	m = (int)instrument_moves(n, files);
	if (!bad)
		printf("     %d songs with their instruments moved\n", m);
	if (!bad)
		/* the importer's fix-ups of FT2 envelopes are in the fields and not in the stored form */
		printf("     %lu songs; from its fields BASS has other records in %lu, and plays %lu differently\n", songs, differ,
			nudged);
}

/* Whether BASS has the same sample in two songs */
static int same_bass_sample(const struct tabby_bass_sample *s, const struct tabby_bass_sample *t)
{
	return s->tune + 128 * s->relnote == t->tune + 128 * t->relnote && s->vol == t->vol && s->pan == t->pan && s->gvol == t->gvol
		&& s->depth == t->depth && s->rate == t->rate && s->silent == t->silent;
}

/* Whether the BASS rules derive the same from two songs, but for the samples' order: those
 * of the first at the numbers map gives them */
static int same_records(const tabby_song_sequence *a, const tabby_song_sequence *b, int ruleset, const uint32_t *map,
	uint32_t count)
{
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	uint32_t i;
	int k, same = 1;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_bass_derive(a, ruleset, &mem, &x) != 0)
		return 1;
	if (tabby_bass_derive(b, ruleset, &mem, &y) != 0) {
		tabby_bass_free(&x);
		return 0;
	}
	for (i = 0; i < count && i < x.sample_count; i++) {
		const struct tabby_bass_sample *s = &x.samples[i], *t = map[i] && map[i] <= y.sample_count ? &y.samples[map[i] - 1]
			: NULL;

		/* one the derivation leaves out plays nothing in either */
		if (!t ? !s->silent : !same_bass_sample(s, t))
			same = 0;
	}
	for (i = 0; i < x.instrument_count && i < y.instrument_count; i++)
		for (k = 0; k < 120; k++) {
			const uint32_t n = x.instruments[i].sample_map[k];

			if (n && n <= count && n <= x.sample_count && !x.samples[n - 1].silent && y.instruments[i].sample_map[k] != map[n - 1])
				same = 0;
		}
	tabby_bass_free(&x);
	tabby_bass_free(&y);
	return same;
}

/* Whether b's stored MO3 instrument records name a's samples by the numbers in map */
static int mo3_maps_right(const tabby_song_instruments *a, const tabby_song_instruments *b, const uint32_t *map,
	uint32_t count)
{
	uint32_t i;
	int k;

	if (!a->mo3_records || !b->mo3_records)
		return a->mo3_records == b->mo3_records;
	for (i = 1; i <= a->count; i++)
		for (k = 0; k < 120; k++) {
			const uint8_t *x = tabby_song_instruments_mo3_record(a, i) + 4 + 4 * k + 2;
			const uint8_t *y = tabby_song_instruments_mo3_record(b, i) + 4 + 4 * k + 2;
			const uint32_t n = ((x[0] | (uint32_t)x[1] << 8) + 1) & 0xFFFF;
			const uint32_t m = ((y[0] | (uint32_t)y[1] << 8) + 1) & 0xFFFF;

			if (n >= 1 && n <= count && m != map[n - 1])
				return 0;
		}
	return 1;
}

/* A MOD that only BASS's importer takes keeps its header's finetunes and volumes by slot.
 * They have to go along with the samples. */
static void move_mod_header(const char *path)
{
	static uint32_t from[256], at[256];
	struct tabby_song song[2];
	tabby_edit *e;
	uint32_t count, s;
	int j;

	if (import(path, TABBY_SONG_RULES_BASS20, NULL, &song[0]) != 0)
		return;
	if (song[0].bank->format != TABBY_SONG_FORMAT_MOD || song[0].bank->count < 2 || song[0].bank->count > 31
	    || import(path, TABBY_SONG_RULES_BASS20, NULL, &song[1]) != 0) {
		tabby_song_release(&song[0]);
		return;
	}
	count = song[0].bank->count;
	for (j = 0; j < 2; j++) {
		for (s = 0; s < count; s++) {
			song[j].bank->samples[s].mod_finetune = (uint8_t)(s & 15);
			song[j].bank->samples[s].raw_volume = (uint8_t)(64 - s);
			song[j].sequence->facts[4 + 2 * s] = (uint8_t)(s & 15);
			song[j].sequence->facts[5 + 2 * s] = (uint8_t)(64 - s);
		}
		song[j].sequence->facts_len = 66;
	}
	for (s = 0; s < count; s++) {
		from[s] = s ? s : count;
		at[s] = s + 1 < count ? s + 2 : 1;
	}
	tabby_edit_begin(&e, song[1].sequence);
	tabby_edit_map_samples(e, from, count, 1);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a move", path);
	CHECK(same_records(song[0].sequence, song[1].sequence, TABBY_SONG_RULES_BASS20, at, count),
		"%s: header values after a move", path);
	tabby_song_release(&song[0]);
	tabby_song_release(&song[1]);
}

/* Whether a cell names a sample past the bank's count. Those numbers stay in a move, so a
 * slot in front gives them a sample. */
static int names_missing(const struct tabby_song *s)
{
	const uint32_t count = tabby_song_bank_count(s->bank);
	struct tabby_song_cell c;
	uint32_t p;
	int32_t r;
	int ch;

	if (s->sequence->settings.flags & TABBY_SONG_INSTRUMENTS)
		return 0;
	for (p = 0; p < tabby_song_sequence_pattern_slots(s->sequence); p++)
		for (r = 0; r < tabby_song_pattern_rows(s->sequence, p); r++)
			for (ch = 0; ch < 64; ch++) {
				tabby_song_cell_get(s->sequence, p, (uint32_t)r, (uint32_t)ch, &c);
				if (c.instrument > count)
					return 1;
			}
	return 0;
}

/* Moves that a song can't be heard to have had: its samples in another order, with the
 * references renumbered, and back (SPEC-edit 7.3) */
static void moves(int n, char **files)
{
	unsigned long songs = 0;
	int i, k, m, round;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *pa = open_song(files[i], rules[k].ruleset, -1, &a), *pb, *pc;
			const size_t call = call_sizes[songs % CALL_SIZES];
			static uint32_t from[4096], at[4096];
			uint32_t count, s, where;
			tabby_preview *v[2] = { NULL, NULL };
			struct tabby_preview_options vo;
			int err = 0, j;

			if (!pa)
				continue;
			pb = open_song(files[i], rules[k].ruleset, -1, &b);
			count = tabby_song_bank_count(b.bank);
			if (count > 200 || !count || names_missing(&a)) {
				tabby_player_destroy(pa);
				tabby_player_destroy(pb);
				tabby_song_release(&a);
				tabby_song_release(&b);
				continue;
			}
			songs++;
			/* two pools with notes on one sample, which moves in the second */
			tabby_preview_options_default(&vo);
			vo.ruleset = rules[k].ruleset;
			vo.rate = 44100;
			tabby_preview_create(&v[0], &vo);
			tabby_preview_create(&v[1], &vo);
			for (where = 1; where < count && !tabby_song_bank_sample(b.bank, where)->data; where++)
				;
			for (s = 0; s < count; s++)
				at[s] = s + 1;
			for (m = 0, round = 0, s = where; m < 160; m++) {
				static float x[2][2 * 400];

				/* some still wait for the first render when the sample moves */
				if (m % 10 == 9)
					for (j = 0; j < 2; j++) {
						struct tabby_note note;

						memset(&note, 0, sizeof(note));
						note.size = sizeof(note);
						note.channel = m / 10 % 3;
						note.sample = j ? where : s;
						note.bank = j ? b.bank : a.bank;
						note.cell.note = (uint16_t)(50 + m % 30);
						tabby_preview_note_on(v[j], &note, NULL);
					}
				if (m % 20 == 9) {
					const uint32_t kept = s;
					tabby_edit *e;
					uint32_t c = tabby_song_bank_count(b.bank);

					/* the last one first, an empty slot in front, that one out again, swap two, and a copy
					 * at the end */
					switch (round++ % 5) {
					case 0:
						from[0] = c;
						for (s = 1; s < c; s++)
							from[s] = s;
						break;
					case 1:
						from[0] = 0;
						for (s = 1; s <= c; s++)
							from[s] = s;
						c++;
						break;
					case 2:
						for (s = 0; s + 1 < c; s++)
							from[s] = s + 2;
						c--;
						break;
					case 3:
						for (s = 0; s < c; s++)
							from[s] = s + 1;
						from[0] = c;
						from[c - 1] = 1;
						break;
					default:
						for (s = 0; s < c; s++)
							from[s] = s + 1;
						from[c++] = 1;
						break;
					}
					tabby_edit_begin(&e, b.sequence);
					tabby_edit_map_samples(e, from, c, 1);
					err = tabby_edit_apply(e, NULL, NULL, NULL);
					CHECK(err == TABBY_SONG_OK, "%s: move %d gave %d", files[i], round, err);
					CHECK(edges_right(b.bank), "%s: edge records after move %d", files[i], round);
					for (j = 0; j < (int)count; j++) {
						for (s = 0; s < c && from[s] != at[j]; s++)
							;
						at[j] = s < c ? s + 1 : 0;
					}
					where = at[kept - 1];
					s = kept;
					if (k)
						CHECK(same_records(a.sequence, b.sequence, rules[k].ruleset, at, count), "%s %s: BASS's records after "
							"move %d", files[i], rules[k].name, round);
					CHECK(mo3_maps_right(a.instruments, b.instruments, at, count), "%s: MO3 records after move %d",
						files[i], round);
				}
				for (j = 0; j < 2; j++)
					tabby_preview_render(v[j], x[j], 400, TABBY_PLAYER_FLOAT);
				if (memcmp(x[0], x[1], sizeof(x[0])) != 0) {
					CHECK(0, "%s %s: move %d changes a pool in call %d", files[i], rules[k].name, round, m);
					break;
				}
				if (!same_call(pa, pb, call)) {
					CHECK(0, "%s %s: move %d changes call %d", files[i], rules[k].name, round, m);
					break;
				}
			}
			tabby_preview_destroy(v[0]);
			tabby_preview_destroy(v[1]);
			/* a player made now reads the same song */
			tabby_player_destroy(pa);
			pa = player_on(&a, rules[k].ruleset, -1, NULL);
			pc = player_on(&b, rules[k].ruleset, -1, NULL);
			for (m = 0; pa && pc && m < 60 && !bad; m++)
				if (!same_call(pa, pc, 1024)) {
					CHECK(0, "%s %s: a new player on the moved samples differs in call %d", files[i], rules[k].name, m);
					break;
				}
			tabby_player_destroy(pa);
			tabby_player_destroy(pb);
			tabby_player_destroy(pc);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	for (i = 0; i < n && bad < 20; i++)
		move_mod_header(files[i]);
	/* notes, slides and numbers by themselves after the move, and the channel's last number */
	for (k = 0; k < RULES; k++) {
		static const uint32_t from[] = { 0, 0, 1, 1 };
		struct tabby_song song[2];
		tabby_player *p[2];
		tabby_edit *e;
		int j;

		for (j = 0; j < 2; j++) {
			struct tabby_song_cell *c;

			ramp_song(&song[j], rules[k].ruleset);
			tabby_edit_begin(&e, song[j].sequence);
			c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
			c[8 * 64].note = 65;
			c[16 * 64].note = 70;
			c[16 * 64].type[1] = TABBY_CMD_IT_LETTER('G');
			c[16 * 64].param[1] = 8;
			c[24 * 64].instrument = 1;
			c[32 * 64].note = 68;
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script");
			p[j] = player_on(&song[j], rules[k].ruleset, 0, NULL);
		}
		for (m = 0; m < 230; m++) {
			if (m == 9 || m == 60 || m == 100 || m == 150 || m == 190) {
				tabby_edit_begin(&e, song[1].sequence);
				/* first two slots in front and a copy, later the first one out again */
				if (m == 9) {
					tabby_edit_map_samples(e, from, 4, 1);
				} else {
					static const uint32_t shift[] = { 2, 3, 4, 1 };

					tabby_edit_map_samples(e, shift, 4, 1);
				}
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: move", rules[k].name);
			}
			if (!same_call(p[0], p[1], 1024)) {
				CHECK(0, "%s: a move changes the script's call %d", rules[k].name, m);
				break;
			}
		}
		if (!k)
			for (j = 0; j < 2; j++) {
				struct tabby_player_voice v;
				struct tabby_note note;
				uint32_t id = 0;

				memset(&note, 0, sizeof(note));
				note.size = sizeof(note);
				note.flags = TABBY_NOTE_TRACKER_KEY | TABBY_NOTE_LAST_NUMBER;
				note.cell.note = 61;
				tabby_player_note_on(p[j], &note, &id);
				CHECK(id && voice_after(p[j], 2000, &v) == 1 && !strcmp(tabby_song_bank_sample(song[j].bank, v.sample)->name,
					"ramp"), "the channel's last number after a move");
			}
		for (j = 0; j < 2; j++) {
			tabby_player_destroy(p[j]);
			tabby_song_release(&song[j]);
		}
	}
	/* a sample that's gone takes its notes and references with it, and staging after the
	 * move has the new numbers */
	for (k = 0; k < RULES; k++) {
		static const uint32_t two[] = { 0, 1 }, none[] = { 0 };
		struct tabby_song song, other;
		struct tabby_song_cell c;
		struct tabby_player_voice v;
		tabby_player *p;
		tabby_edit *e;
		uint8_t bits = 0;

		ramp_song(&song, rules[k].ruleset);
		p = player_on(&song, rules[k].ruleset, 0, NULL);
		voice_after(p, 3000, &v);
		tabby_edit_begin(&e, song.sequence);
		CHECK(tabby_edit_map_samples(e, two, 2, 1) == TABBY_SONG_OK && !strcmp(tabby_edit_sample(e, 2)->name, "ramp")
			&& !tabby_edit_sample(e, 1)->name[0], "staging after a move");
		CHECK(tabby_edit_map_samples(e, two, 2, 1) == TABBY_SONG_ERR_ARGUMENT, "a second move");
		tabby_edit_end(e);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_map_samples(e, two, 2, 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "insert");
		CHECK(look(p, &v, 1) == 1 && v.sample == 2, "%s: the voice is on sample %u", rules[k].name, (unsigned)v.sample);
		tabby_song_cell_get(song.sequence, 0, 0, 0, &c);
		CHECK(c.instrument == 2, "%s: the cell has %u", rules[k].name, c.instrument);
		tabby_player_played(p, TABBY_PLAYED_SAMPLES, &bits, 1, 0);
		CHECK(bits == 2, "%s: played %X", rules[k].name, bits);
		/* while another song is on the bank its references would be left behind */
		CHECK(tabby_song_create_empty(NULL, &other) == TABBY_SONG_OK, "other");
		tabby_song_sequence_bind(other.sequence, other.instruments, song.bank);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_map_samples(e, none, 1, 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "a move with another song on the bank");
		tabby_song_release(&other);
		tabby_edit_begin(&e, song.sequence);
		tabby_edit_map_samples(e, none, 1, 1);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "delete");
		tabby_song_cell_get(song.sequence, 0, 0, 0, &c);
		CHECK(look(p, &v, 1) == 0 && c.instrument == 0 && silent_after(p, 4000), "%s: a deleted sample", rules[k].name);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
	if (!bad)
		printf("     %lu songs\n", songs);
}

/* A new sample, and one of the song's with a new C5 speed, play at that speed in a song of
 * any format, though BASS keeps tunings in the format's own way */
static void tuning(int n, char **files)
{
	static const uint32_t speeds[] = { 4181, 8363, 11025, 22050, 44100 };
	unsigned long notes = 0;
	int i, k;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			tabby_player *p = open_song(files[i], rules[k].ruleset, -1, &song);
			const uint32_t speed = speeds[(i + k) % 5];
			double want = speed;
			int from, octaves = 0;
			uint32_t numbers[2];
			tabby_edit *e;
			int j, channel;

			if (!p)
				continue;
			for (channel = 0; channel < 63 && (tabby_song_sequence_channel(song.sequence, channel)->flags
			    & TABBY_CHANNEL_MUTED); channel++)
				;
			/* BASS 2 plays MODs on the PAL clock. It has MO3s made from MTMs at
			 * another octave than the IT rules, with their own samples too. */
			from = tabby_song_sequence_profile(song.sequence)->format;
			if (from == TABBY_SONG_FORMAT_MO3) {
				from = tabby_song_sequence_profile(song.sequence)->made_from;
				/* nor is there a right one for a file marked as an IT and as a MOD or XM at once,
				 * or as an S3M and as a MOD */
				octaves = k && (from == TABBY_SONG_FORMAT_MTM
					|| (from == TABBY_SONG_FORMAT_S3M && (song.sequence->facts[15] & 0x80))
					|| (song.sequence->facts[16] & 1 && (song.sequence->facts[15] & 0x88) != 8));
			}
			/* BASS switches an S3M's AdLib channels off */
			if (octaves || channel == 63 || (k && strstr(files[i], "adlib"))) {
				tabby_player_destroy(p);
				tabby_song_release(&song);
				continue;
			}
			if (k == 1 && from == TABBY_SONG_FORMAT_MOD)
				want *= 8287.14 / 8363.42;
			/* with Amiga limits BASS plays no period of an S3M below 453 */
			if (k && from == TABBY_SONG_FORMAT_S3M && (song.sequence->facts[tabby_song_sequence_profile(song.sequence)->format
			    == TABBY_SONG_FORMAT_MO3 ? 15 : 0] & 0x10) && want > 14317056.0 / 453)
				want = 14317056.0 / 453;
			numbers[0] = 1;
			numbers[1] = tabby_song_bank_count(song.bank) + 1;
			tabby_edit_begin(&e, song.sequence);
			for (j = 0; j < 2; j++) {
				struct tabby_song_sample *s = tabby_edit_sample(e, numbers[j]);
				int8_t *d = (int8_t *)tabby_edit_sample_data(e, numbers[j], 1000, 0);
				int f;

				if (!s || !d)
					break;
				for (f = 0; f < 1000; f++)
					d[f] = (int8_t)(f % 100);
				/* the same number twice wouldn't be a change */
				s->c5speed = s->c5speed == speed ? speed + 1 : speed;
				s->flags = TABBY_SAMPLE_LOOP;
				s->loop_start = 0;
				s->loop_end = 1000;
			}
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: tuning", files[i]);
			tabby_player_stop(p);
			for (j = 0; j < 2; j++) {
				struct tabby_note note;
				struct tabby_player_voice v[8];
				uint32_t id = 0;
				int c, count;

				memset(&note, 0, sizeof(note));
				note.size = sizeof(note);
				note.channel = channel;
				note.sample = numbers[j];
				note.cell.note = 61;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id, "%s %s: note", files[i], rules[k].name);
				tabby_player_render(p, (float[2 * 100]){ 0 }, 100, TABBY_PLAYER_FLOAT);
				count = look(p, v, 8);
				for (c = 0; c < count && c < 8 && v[c].id != id; c++)
					;
				if (c < count && c < 8) {
					const double hz = v[c].step * 44100.0 / 65536.0;

					CHECK(hz > want * 0.992 && hz < want * 1.008, "%s %s: sample %u of %u Hz plays at %.0f", files[i], rules[k].name,
						(unsigned)numbers[j], (unsigned)speed, hz);
					notes++;
				} else {
					CHECK(0, "%s %s: sample %u is silent", files[i], rules[k].name, (unsigned)numbers[j]);
				}
			}
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	if (!bad)
		printf("     %lu notes\n", notes);
}

/* A pool's notes and an edit that stages the same waveforms */
static void previews(int n, char **files)
{
	unsigned long notes = 0;
	int i, k;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song[2];     /* the second is edited */
			struct tabby_preview_options vo;
			tabby_preview *v[2] = { NULL, NULL };
			tabby_edit *e;
			uint32_t s, count;
			int m, j;

			if (import(files[i], rules[k].ruleset, NULL, &song[0]) != TABBY_SONG_OK)
				continue;
			import(files[i], rules[k].ruleset, NULL, &song[1]);
			count = tabby_song_bank_count(song[1].bank);
			tabby_preview_options_default(&vo);
			vo.ruleset = rules[k].ruleset;
			vo.rate = 44100;
			for (j = 0; j < 2; j++)
				if (tabby_preview_create(&v[j], &vo) != TABBY_PLAYER_OK)
					bad++;
			for (m = 0; m < 60 && !bad; m++) {
				static float x[2][2 * 600];

				if (m % 7 == 0) {
					struct tabby_note note;

					memset(&note, 0, sizeof(note));
					note.size = sizeof(note);
					note.channel = m % 3;
					note.sample = count ? 1 + (uint32_t)m % count : 1;
					note.cell.note = (uint16_t)(50 + m % 20);
					for (j = 0; j < 2; j++) {
						note.bank = song[j].bank;
						tabby_preview_note_on(v[j], &note, NULL);
					}
					notes++;
				}
				if (m % 5 == 2 && tabby_edit_begin(&e, song[1].sequence) == TABBY_SONG_OK) {
					for (s = 1; s <= count; s++)
						stage_data(e, song[1].bank, s, 0);
					CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", files[i]);
					CHECK(tabby_edit_commit(e) == TABBY_SONG_OK, "%s: commit", files[i]);
					tabby_edit_end(e);
				}
				for (j = 0; j < 2; j++)
					tabby_preview_render(v[j], x[j], 600, TABBY_PLAYER_FLOAT);
				CHECK(!memcmp(x[0], x[1], sizeof(x[0])), "%s %s: the same waveforms change a pool", files[i], rules[k].name);
			}
			/* changed samples: a note asked for before the edit starts on the new ones, like
			 * one asked for after it */
			for (m = 0; m < 6 && count && !bad; m++) {
				static float x[2][2 * 4000];
				const int had = song[1].bank->samples[(uint32_t)m % count].data != NULL;

				tabby_edit_begin(&e, song[1].sequence);
				change_all(e, song[1].bank, 5 * m + 1);
				tabby_edit_prepare(e);
				for (j = 0; j < 2; j++) {
					struct tabby_note note;

					tabby_preview_destroy(v[j]);
					tabby_preview_create(&v[j], &vo);
					memset(&note, 0, sizeof(note));
					note.size = sizeof(note);
					note.channel = 1;
					note.sample = 1 + (uint32_t)m % count;
					note.cell.note = 61;
					note.cell.type[0] = TABBY_CMD_IT_VOLUME;
					note.cell.param[0] = 60;
					note.bank = song[1].bank;
					if (j)
						tabby_edit_commit(e);
					tabby_preview_note_on(v[j], &note, NULL);
				}
				tabby_edit_end(e);
				if (!had || !song[1].bank->samples[(uint32_t)m % count].data)
					continue;
				for (j = 0; j < 2; j++)
					tabby_preview_render(v[j], x[j], 4000, TABBY_PLAYER_FLOAT);
				CHECK(!memcmp(x[0], x[1], sizeof(x[0])), "%s %s: a note from before edit %d", files[i], rules[k].name, m);
			}
			tabby_preview_destroy(v[0]);
			tabby_preview_destroy(v[1]);
			tabby_song_release(&song[0]);
			tabby_song_release(&song[1]);
		}
	if (!bad)
		printf("     %lu notes\n", notes);
}

/* ------------------------------------------------------------------------ */
/* Borrowed points the host takes back */

/* What happens to the points, between two render calls. What's lent goes in all of them. */
enum {
	GO_KEEP,           /* let go, then an edit with the same waveforms */
	GO_KEEP_PREPARED,  /* the edit is prepared first */
	GO_STOP,
	GO_STOP_PREPARED,
	GO_IN_PLACE,       /* let go, the points change where they are, and they're lent again */
	GO_IN_PLACE_PREPARED, /* the edit that lends them again, with other loops, is prepared first */
	GO_TRADE,          /* two and two samples trade points */
	GO_TRADE_STOP,
	GO_FAILED,         /* an edit that lends other points fails in every way it can */
	GO_ONE_BY_ONE,     /* sample by sample, and an edit of other values comes in between */
	GO_LOOPS_PREPARED, /* an edit that leaves most waveforms alone is prepared */
	GO_MOVE,           /* the samples move after it */
	GO_MOVE_PREPARED,
	GO_REBOUND,        /* the player has gone on to another bank, with notes on this one */
	GO_TWICE,          /* another bank has the same points and plays on */
	GO_NOTHING,        /* nothing takes their place */
	GO_NOTHING_PREPARED, /* only an edit that was prepared before, on a tick */
	GO_FREED,          /* and everything goes, the bank first */
	GOES
};

struct go_side {
	struct tabby_song song, other;
	tabby_player *p;
	tabby_preview *pool;
	int lent;
};

static void go_note(struct go_side *s, uint32_t n, int note)
{
	struct tabby_note on;

	memset(&on, 0, sizeof(on));
	on.size = sizeof(on);
	on.channel = TABBY_LANE_AUTO;
	on.cell.note = (uint16_t)note;
	on.sample = n;
	on.bank = s->song.bank;
	tabby_preview_note_on(s->pool, &on, NULL);
}

static int go_open(struct go_side *s, const char *path, int ruleset, struct lender *l, const struct tabby_song_allocator *mem)
{
	struct tabby_preview_options vo;
	struct tabby_song_options so;
	size_t size;
	uint8_t *d;
	FILE *f = fopen(path, "rb");
	int e;

	memset(s, 0, sizeof(*s));
	if (!f)
		return -1;
	d = malloc(1 << 22);
	size = d ? fread(d, 1, 1 << 22, f) : 0;
	fclose(f);
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	so.allocator = mem;
	if (l) {
		so.borrow = lender_borrow;
		so.borrow_user = l;
		so.borrow_changed = lender_changed;
	}
	e = tabby_song_import(d, size, &so, &s->song);
	free(d);
	if (e != TABBY_SONG_OK)
		return -1;
	s->lent = l != NULL;
	s->p = player_on(&s->song, ruleset, 0, NULL);
	tabby_preview_options_default(&vo);
	vo.ruleset = ruleset;
	vo.rate = 44100;
	if (!s->p || tabby_preview_create(&s->pool, &vo) != TABBY_PLAYER_OK) {
		tabby_player_destroy(s->p);
		tabby_song_release(&s->song);
		return -1;
	}
	return 0;
}

static void go_close(struct go_side *s)
{
	tabby_preview_destroy(s->pool);
	tabby_player_destroy(s->p);
	if (s->other.sequence)
		tabby_song_release(&s->other);
	tabby_song_release(&s->song);
}

/* A few calls on both sides, with the players and the pools compared */
static int go_render(struct go_side *a, struct go_side *b, int calls)
{
	static float x[2][2 * 1024];
	int ok = 1;

	while (calls-- && ok) {
		const size_t n = 1 + draw() % 1024;

		ok = same_call(a->p, b->p, n);
		tabby_preview_render(a->pool, x[0], n, TABBY_PLAYER_FLOAT);
		tabby_preview_render(b->pool, x[1], n, TABBY_PLAYER_FLOAT);
		ok &= !memcmp(x[0], x[1], n * 8);
	}
	return ok;
}

static void go_all(tabby_edit *e, const tabby_song_bank *from, uint32_t flags)
{
	uint32_t n;

	for (n = 1; n <= tabby_song_bank_count(from); n++)
		stage_data(e, from, n, flags);
}

/* On the lent side: takes back sample n's points, or all of them, and checks what's said about it */
static void go_take(struct go_side *s, struct lender *l, uint32_t n, int how, const char *what)
{
	uint32_t i;

	if (!s->lent)
		return;
	for (i = n ? n : 1; i <= (n ? n : l->count); i++) {
		const int was = tabby_song_bank_ownership(s->song.bank, i);

		tabby_song_bank_let_go(s->song.bank, n, how);
		CHECK((tabby_song_bank_ownership(s->song.bank, i) == TABBY_POINTS_OWN) == (was == TABBY_POINTS_OWN)
			&& tabby_song_bank_ownership(s->song.bank, i) != TABBY_POINTS_BORROWED, "%s: sample %u's owner", what, (unsigned)i);
		if (was != TABBY_POINTS_OWN)
			CHECK(!tabby_song_bank_sample(s->song.bank, i)->data, "%s: sample %u's points", what, (unsigned)i);
		CHECK(lender_take(l, i) == 0, "%s: pages", what);
	}
}

/* The same for all of them, when they stay readable */
static void go_take_back(struct go_side *s, int how, const char *what)
{
	uint32_t n;

	if (s->lent)
		tabby_song_bank_let_go(s->song.bank, 0, how);
	for (n = 1; n <= tabby_song_bank_count(s->song.bank); n++)
		CHECK(tabby_song_bank_ownership(s->song.bank, n) != TABBY_POINTS_BORROWED, "%s: sample %u's owner", what, (unsigned)n);
}

/* Gives sample n the points the lender has for sample from: lent, or on the other side a copy */
static void go_points(tabby_edit *e, const struct go_side *s, const struct lender *l, uint32_t n, uint32_t from, uint32_t flags)
{
	const struct lent_sample *p = &l->s[from - 1];
	void *d;

	flags |= (p->flags & TABBY_SAMPLE_16BIT ? TABBY_DATA_16BIT : 0) | (p->flags & TABBY_SAMPLE_STEREO ? TABBY_DATA_STEREO : 0);
	if (!p->points)
		return;
	if (s->lent) {
		tabby_edit_sample_borrow(e, n, p->points, p->frames, flags);
	} else if ((d = tabby_edit_sample_data(e, n, p->frames, flags)) != NULL) {
		memcpy(d, p->points, lend_bytes(p->frames, p->flags));
	}
}

static void go_change(const struct go_side *s, struct lender *l)
{
	uint32_t n;

	for (n = 1; s->lent && n <= l->count; n++)
		CHECK(lender_change(l, n) == 0, "changing points");
}

/* Edits that lend every sample other points and can't be prepared: one allocation after
 * another fails, then a value is wrong. The last one can, and ends without a commit. */
static void go_fail(struct go_side *s, const struct lender *l, struct counting *c, const char *what)
{
	static const int16_t other[64];
	unsigned long k = 1;
	int error = TABBY_SONG_ERR_NOMEM, wrong;

	for (wrong = 0; wrong < 2; k = wrong ? 0 : k + 1) {
		const size_t live = c->live;
		tabby_edit *e = NULL;
		uint32_t n;

		c->fail_at = k ? c->calls + k : 0;
		error = tabby_edit_begin(&e, s->song.sequence);
		for (n = 1; e && n <= l->count && n <= 40; n++)
			tabby_edit_sample_borrow(e, n, other, 64, n & 1 ? TABBY_DATA_16BIT : TABBY_DATA_STEREO);
		if (e && wrong)
			tabby_edit_sample(e, 1)->volume = 5000;
		if (e)
			error = tabby_edit_prepare(e);
		tabby_edit_end(e);
		c->fail_at = 0;
		CHECK(c->live == live, "%s: %ld bytes left", what, (long)(c->live - live));
		CHECK(error == (wrong ? TABBY_SONG_ERR_ARGUMENT : error == TABBY_SONG_OK ? TABBY_SONG_OK : TABBY_SONG_ERR_NOMEM),
			"%s: the failed edit gave %d", what, error);
		wrong = wrong ? 2 : error == TABBY_SONG_OK;
	}
}

/* One side's part of an operation. from has the waveforms, and isn't edited yet. */
static void go_edits(struct go_side *s, struct lender *l, const tabby_song_bank *from, int op, const char *what)
{
	const uint32_t count = tabby_song_bank_count(from);
	const int stops = op == GO_STOP || op == GO_STOP_PREPARED;
	const uint32_t trades = op == GO_TRADE_STOP ? TABBY_DATA_STOP_VOICES : 0;
	const int how = stops ? TABBY_LET_GO_STOP : TABBY_LET_GO_KEEP;
	/* where nothing is lent, the edit itself stops the notes */
	const uint32_t flags = stops && !s->lent ? TABBY_DATA_STOP_VOICES : 0;
	tabby_edit *e = NULL;
	uint32_t n, *map;
	int j;

	CHECK(tabby_edit_begin(&e, s->song.sequence) == TABBY_SONG_OK, "%s: begin", what);
	if (!e)
		return;
	switch (op) {
	case GO_KEEP:
	case GO_STOP:
		go_take(s, l, 0, how, what);
		go_all(e, from, flags);
		break;
	case GO_KEEP_PREPARED:
	case GO_STOP_PREPARED:
		go_all(e, from, flags);
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", what);
		go_take(s, l, 0, how, what);
		break;
	case GO_IN_PLACE:
		go_take_back(s, how, what);
		go_change(s, l);
		for (n = 1; n <= l->count; n++)
			go_points(e, s, l, n, n, 0);
		break;
	case GO_IN_PLACE_PREPARED:
		for (n = 1; n <= l->count; n++) {
			go_points(e, s, l, n, n, 0);
			if (n % 3 == 1 && l->s[n - 1].points) {
				tabby_edit_sample(e, n)->flags ^= TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG;
				tabby_edit_sample(e, n)->loop_end = l->s[n - 1].frames / 2 + 1;
			}
		}
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", what);
		go_take_back(s, how, what);
		go_change(s, l);
		break;
	case GO_TRADE:
	case GO_TRADE_STOP:
		for (n = 2; n <= l->count; n += 2) {
			go_points(e, s, l, n - 1, n, trades);
			go_points(e, s, l, n, n - 1, trades);
		}
		break;
	case GO_ONE_BY_ONE:
		for (n = 1; n <= count; n++)
			go_take(s, l, n, how, what);
		change_all(e, s->song.bank, 2);
		break;
	case GO_LOOPS_PREPARED:
		change_all(e, s->song.bank, 1);
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", what);
		go_take(s, l, 0, how, what);
		break;
	case GO_NOTHING_PREPARED:
		tabby_edit_sample(e, 1)->global_volume = 50;
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", what);
		go_take(s, l, 0, how, what);
		break;
	default:
		map = calloc(count + 1u, sizeof(*map));
		for (n = 0; map && n < count; n++)
			map[n] = count - n;
		if (op == GO_MOVE)
			go_take(s, l, 0, how, what);
		tabby_edit_map_samples(e, map, count, 1);
		if (op == GO_MOVE_PREPARED) {
			CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", what);
			go_take(s, l, 0, how, what);
		}
		free(map);
		break;
	}
	j = tabby_edit_prepare(e);
	CHECK((j == TABBY_SONG_OK || j == TABBY_SONG_ERR_BUSY) && tabby_edit_commit(e) == TABBY_SONG_OK, "%s: the edit", what);
	tabby_edit_end(e);
}

/* The waveforms, for a bank that was changed without them */
static void go_again(struct go_side *s, const tabby_song_bank *from, const char *what)
{
	tabby_edit *e = NULL;

	CHECK(tabby_edit_begin(&e, s->song.sequence) == TABBY_SONG_OK, "%s: begin again", what);
	if (!e)
		return;
	go_all(e, from, 0);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: again", what);
}

/* Voices still on the bank */
static int go_voices(const struct go_side *s)
{
	static struct tabby_player_voice v[320];
	const int n = look(s->p, v, 320);
	int i, on = 0;

	for (i = 0; i < n && i < 320; i++)
		on += v[i].bank == s->song.bank && tabby_song_bank_ownership(s->song.bank, v[i].sample) != TABBY_POINTS_OWN;
	return on;
}

/* All the voices, the pool's too */
static int go_sounding(const struct go_side *s)
{
	struct tabby_player_voice v;

	return look(s->p, &v, 1) + tabby_preview_snapshot(s->pool, &v, 1);
}

/* A note of a "mute computer" instrument goes on in the voice that plays, and the ramps by
 * loudness start from the point it's at. Here that's the first thing after the points went; the
 * note's own sample is in the bank the player has gone on to. */
static void go_carried(int ruleset, const char *r)
{
	int ticks;

	for (ticks = 118; ticks <= 122; ticks++) {
		struct tabby_player_options po;
		struct tabby_player_voice v;
		struct tabby_song song, other;
		tabby_player *p = NULL;
		void *points;

		xm_song(&song, ruleset, 0, 1);
		xm_song(&other, ruleset, 0, 1);
		tabby_player_options_default(&po);
		po.ruleset = ruleset;
		po.rate = 44100;
		/* the fade before a new note would stop the voice first */
		po.flags = BASS_B_RAMPS | ((ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20)
			& ~BASS_B_FADE_AHEAD);
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "%s: ramps", r);
		xm_ticks(p, ticks, &v);
		EDIT_INSTRUMENT(song, 1, in->mute = 1);
		/* the points are the host's from here on */
		points = (void *)(uintptr_t)song.bank->samples[0].data;
		song.bank->samples[0].ownership = TABBY_POINTS_BORROWED;
		song.bank->data_size[0] = 0;
		tabby_song_sequence_bind(song.sequence, song.instruments, other.bank);
		CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "%s: rebind", r);
		tabby_song_bank_let_go(song.bank, 1, TABBY_LET_GO_KEEP);
		free(points);
		xm_ticks(p, 1, &v);
		CHECK(look(p, &v, 1) == 0 || v.bank != song.bank, "%s: a note goes on without points", r);
		tabby_player_destroy(p);
		tabby_song_release(&other);
		tabby_song_release(&song);
	}
}

/* What tabby_edit_sample_borrow() refuses, and which of two calls for a sample counts */
static void go_arguments(int ruleset, const char *r)
{
	static const int16_t points[100] = { 1, 2, 3 };
	static const struct { int at; uint32_t n, frames, flags; } wrong[] = {
		{ -1, 1, 50, 0 }, { 0, 1, 0, 0 }, { 1, 1, 50, TABBY_DATA_16BIT }, { 0, 0, 50, 0 }, { 0, 65536, 50, 0 },
		{ 0, 1, 0x10000001, 0 }, { 0, 1, 50, 8 },
	};
	struct tabby_song song;
	tabby_edit *e;
	size_t i;
	void *d;

	ramp_song(&song, ruleset);
	for (i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		tabby_edit_begin(&e, song.sequence);
		CHECK(tabby_edit_sample_borrow(e, wrong[i].n, wrong[i].at < 0 ? NULL : (const char *)points + wrong[i].at,
			wrong[i].frames, wrong[i].flags) == TABBY_SONG_ERR_ARGUMENT, "%s: wrong points %d are taken", r, (int)i);
		CHECK(tabby_edit_prepare(e) == TABBY_SONG_ERR_ARGUMENT, "%s: and prepared", r);
		tabby_edit_end(e);
	}
	CHECK(tabby_edit_sample_borrow(NULL, 1, points, 50, 0) == TABBY_SONG_ERR_ARGUMENT, "%s: no edit", r);
	/* 8-bit points can be anywhere */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_sample_data(e, 1, 70, TABBY_DATA_16BIT);
	CHECK(tabby_edit_sample_borrow(e, 1, (const char *)points + 1, 50, 0) == TABBY_SONG_OK
		&& tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: lent after a copy", r);
	CHECK(tabby_edit_sample_borrow(e, 1, points, 50, 0) == TABBY_SONG_ERR_BUSY && tabby_edit_commit(e) == TABBY_SONG_OK,
		"%s: after prepare", r);
	tabby_edit_end(e);
	CHECK(tabby_song_bank_ownership(song.bank, 1) == TABBY_POINTS_BORROWED && song.bank->samples[0].length == 50
		&& song.bank->samples[0].data == (const char *)points + 1, "%s: the later call counts", r);
	/* a loop is fitted to the sample while its points are away too */
	tabby_song_bank_let_go(song.bank, 1, TABBY_LET_GO_KEEP);
	loops_to(song.sequence, 10, 90, TABBY_SAMPLE_LOOP);
	CHECK(song.bank->samples[0].loop_start == 10 && song.bank->samples[0].loop_end == 50
		&& tabby_song_bank_ownership(song.bank, 1) == TABBY_POINTS_LET_GO, "%s: a loop without points", r);
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_sample_borrow(e, 1, points, 50, TABBY_DATA_16BIT);
	d = tabby_edit_sample_data(e, 1, 70, 0);
	CHECK(d && tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK
		&& tabby_song_bank_ownership(song.bank, 1) == TABBY_POINTS_OWN && song.bank->samples[0].length == 70, "%s: a copy after it", r);
	/* the FM synthesizer's voices have a point of their own */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_sample_borrow(e, 1, points, 50, 0);
	tabby_edit_sample(e, 1)->flags |= TABBY_SAMPLE_ADLIB;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && tabby_song_bank_ownership(song.bank, 1) == TABBY_POINTS_OWN,
		"%s: an AdLib sample with points", r);
	tabby_song_release(&song);
}

#if TABBY_CHECK_BORROWED
static unsigned long told[4];     /* samples 1 to 3, and any other number */

static void changed(void *user, uint32_t number)
{
	(void)user;
	told[number >= 1 && number <= 3 ? number - 1 : 3]++;
}

/* Whether only sample n was reported since the last call, or with n 0 nothing was */
static int only(uint32_t n)
{
	int i, ok = 1;

	for (i = 0; i < 4; i++)
		ok &= !told[i] == (i + 1 != (int)n);
	memset(told, 0, sizeof(told));
	return ok;
}

/* Three samples are lent, and single bytes of them change: the first, the last, and others. Each
 * change is noticed by a player, a preview, a commit and a let-go, for its own sample. */
static void go_noticed(int ruleset, const char *r)
{
	enum { FRAMES = 100003 };
	static int16_t points[3][2 * FRAMES];
	static const uint32_t flags[3] = { 0, TABBY_DATA_16BIT, TABBY_DATA_16BIT | TABBY_DATA_STEREO };
	static const uint32_t bytes[3] = { FRAMES, 2 * FRAMES, 4 * FRAMES };
	static float x[2 * 64];
	struct tabby_song_options so;
	struct tabby_preview_options vo;
	struct tabby_note on;
	struct tabby_song song, other;
	tabby_preview *pool = NULL;
	tabby_player *p;
	tabby_edit *e;
	int i, k, m;

	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	so.borrow_changed = changed;
	CHECK(tabby_song_create_empty(&so, &song) == TABBY_SONG_OK && tabby_edit_begin(&e, song.sequence) == TABBY_SONG_OK, "%s: song", r);
	for (i = 0; i < 3; i++) {
		tabby_edit_sample_borrow(e, 1 + (uint32_t)i, points[i], FRAMES, flags[i]);
		tabby_edit_sample(e, 1 + (uint32_t)i)->flags |= TABBY_SAMPLE_LOOP;
		tabby_edit_sample(e, 1 + (uint32_t)i)->loop_end = FRAMES;
	}
	tabby_edit_pattern(e, 0, 64, TABBY_FORM_SOURCE);
	tabby_edit_orders(e, (const uint8_t[]){ 0 }, 1, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	/* until the commit they can change */
	CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare", r);
	points[1][500] ^= 7;
	CHECK(tabby_edit_commit(e) == TABBY_SONG_OK, "%s: commit", r);
	tabby_edit_end(e);
	p = player_on(&song, ruleset, 0, NULL);
	tabby_preview_options_default(&vo);
	vo.ruleset = ruleset;
	CHECK(p && tabby_preview_create(&pool, &vo) == TABBY_PLAYER_OK, "%s: players", r);
	if (bad)
		return;
	memset(&on, 0, sizeof(on));
	on.size = sizeof(on);
	on.channel = TABBY_LANE_AUTO;
	on.cell.note = 61;
	on.bank = song.bank;
	for (on.sample = 1; on.sample <= 3; on.sample++)
		tabby_preview_note_on(pool, &on, NULL);
	for (i = 0; i < 3; i++)
		for (k = 0; k < 5; k++) {
			uint8_t *const at = (uint8_t *)points[i] + (k == 0 ? 0 : k == 1 ? bytes[i] - 1 : k == 2 ? 65536 : draw() % bytes[i]);

			for (m = 0; m < 40; m++) {
				tabby_player_render(p, x, 64, TABBY_PLAYER_FLOAT);
				tabby_preview_render(pool, x, 64, TABBY_PLAYER_FLOAT);
			}
			CHECK(only(0), "%s: nothing changed", r);
			*at ^= 0x10;
			/* there are 700,021 bytes, looked through at 64 KB a call, so twice around is enough */
			for (m = 0; m < 24; m++)
				tabby_player_render(p, x, 64, TABBY_PLAYER_FLOAT);
			CHECK(only(1 + (uint32_t)i), "%s: a player, sample %d, change %d", r, i + 1, k);
			for (m = 0; m < 24; m++)
				tabby_preview_render(pool, x, 64, TABBY_PLAYER_FLOAT);
			CHECK(only(1 + (uint32_t)i), "%s: a preview, sample %d, change %d", r, i + 1, k);
			tabby_edit_begin(&e, song.sequence);
			tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(only(1 + (uint32_t)i), "%s: a commit, sample %d, change %d", r, i + 1, k);
			*at ^= 0x10;
			for (m = 0; m < 12; m++) {
				tabby_player_render(p, x, 64, TABBY_PLAYER_FLOAT);
				tabby_preview_render(pool, x, 64, TABBY_PLAYER_FLOAT);
			}
			memset(told, 0, sizeof(told));
		}
	/* changed too early: the let-go of that sample says so, and then it can */
	points[0][9] ^= 1;
	points[2][9] ^= 1;
	tabby_song_bank_let_go(song.bank, 3, TABBY_LET_GO_KEEP);
	CHECK(only(3), "%s: a let-go", r);
	points[2][9] ^= 1;
	points[0][9] ^= 1;
	/* the numbers follow a move */
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_map_samples(e, (const uint32_t[]){ 3, 1, 2 }, 3, 1);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && only(0), "%s: moved", r);
	points[1][70000] ^= 1;
	for (m = 0; m < 24; m++)
		tabby_player_render(p, x, 64, TABBY_PLAYER_FLOAT);
	CHECK(only(3), "%s: after a move", r);
	/* the bank a player's notes stay on after a rebind counts too */
	points[1][70000] ^= 1;
	ramp_song(&other, ruleset);
	tabby_song_sequence_bind(song.sequence, song.instruments, other.bank);
	CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "%s: rebind", r);
	points[0][70] ^= 1;
	for (m = 0; m < 24; m++)
		tabby_player_render(p, x, 64, TABBY_PLAYER_FLOAT);
	CHECK(only(2), "%s: the bank before a rebind", r);
	tabby_song_release(&other);
	tabby_preview_destroy(pool);
	tabby_player_destroy(p);
	tabby_song_release(&song);
	memset(points, 0, sizeof(points));
}
#endif

static void let_go(int n, char **files)
{
	unsigned long kept = 0, went = 0, silent = 0, unfaded = 0;
	int i, k, op;

	for (k = 0; k < RULES; k++)
		go_arguments(rules[k].ruleset, rules[k].name);
#if TABBY_CHECK_BORROWED
	for (k = 0; k < RULES; k++)
		go_noticed(rules[k].ruleset, rules[k].name);
#endif
	for (k = 1; k < RULES; k++)
		go_carried(rules[k].ruleset, rules[k].name);
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++)
			for (op = 0; op < GOES && bad < 20; op++) {
				struct go_side a, b, c;
				struct lender l;
				struct counting mc = { 0 };
				const struct tabby_song_allocator mem = { c_alloc, c_free, &mc };
				struct tabby_song plain;
				char what[300];
				uint32_t count, s;
				int j, on, bare = 0, start = 2 + (i + op) % 40;

				if (import(files[i], rules[k].ruleset, NULL, &plain) != TABBY_SONG_OK)
					break;
				j = lender_make(&l, plain.bank);
				tabby_song_release(&plain);
				l.only = -2;
				if (j || go_open(&a, files[i], rules[k].ruleset, NULL, NULL) != 0) {
					lender_free(&l);
					break;
				}
				CHECK(go_open(&b, files[i], rules[k].ruleset, &l, &mem) == 0, "%s: lent", files[i]);
				if (bad)
					return;
				snprintf(what, sizeof(what), "%s %s, %d", files[i], rules[k].name, op);
				count = tabby_song_bank_count(a.song.bank);
				for (j = 0; j < 3 && count; j++) {
					go_note(&a, 1 + (uint32_t)(i + j) % count, 45 + 8 * j);
					go_note(&b, 1 + (uint32_t)(i + j) % count, 45 + 8 * j);
				}
				if (op != GO_NOTHING_PREPARED)
					CHECK(go_render(&a, &b, start), "%s: before", what);
				else
					for (j = 0; j < start; j++)
						CHECK(same_call(a.p, b.p, 882), "%s: before", what);
				on = go_voices(&b);
				switch (op) {
				case GO_FAILED:
					go_fail(&b, &l, &mc, what);
					break;
				case GO_REBOUND:
					/* one that has gone on to other samples lets go of the old ones too */
					for (j = 0; j < 2; j++) {
						struct go_side *t = j ? &b : &a;

						import(files[i], rules[k].ruleset, NULL, &t->other);
						tabby_song_sequence_bind(t->song.sequence, t->song.instruments, t->other.bank);
						CHECK(tabby_player_rebind(t->p) == TABBY_PLAYER_OK, "%s: rebind", what);
						tabby_song_bank_let_go(t->song.bank, 0, TABBY_LET_GO_STOP);
					}
					for (s = 1; s <= l.count; s++)
						lender_take(&l, s);
					break;
				case GO_TWICE:
					CHECK(go_open(&c, files[i], rules[k].ruleset, &l, NULL) == 0, "%s: lent twice", what);
					tabby_song_bank_let_go(c.song.bank, 0, TABBY_LET_GO_STOP);
					go_close(&c);
					break;
				case GO_NOTHING:
				case GO_NOTHING_PREPARED:
				case GO_FREED:
					if (op == GO_NOTHING_PREPARED)
						go_edits(&b, &l, a.song.bank, op, what);
					else
						go_take(&b, &l, 0, op == GO_FREED ? TABBY_LET_GO_STOP : TABBY_LET_GO_KEEP, what);
					if (op == GO_FREED) {
						CHECK(!go_voices(&b), "%s: stopped, but %d play", what, go_voices(&b));
						break;
					}
					/* new notes on it too, and a seek */
					go_note(&b, 1, 60);
					for (j = 0; j < 30; j++) {
						static float x[2 * 512];

						const size_t got = tabby_player_render(b.p, x, 1 + draw() % 512, TABBY_PLAYER_FLOAT);

						tabby_preview_render(b.pool, x, 1 + draw() % 512, TABBY_PLAYER_FLOAT);
						/* an ended song keeps the notes it ended with */
						if (!j && got)
							CHECK(!go_voices(&b), "%s: %d play on", what, go_voices(&b));
						if (j == 20)
							tabby_player_seek(b.p, 0, 0, TABBY_SEEK_RESET);
					}
					break;
				default: {
					struct go_side *const side[2] = { &b, &a };

					s = (uint32_t)go_sounding(&a);
					for (j = 0; j < 2; j++)
						go_edits(side[j], &l, a.song.bank, op, what);
					CHECK(go_sounding(&a) == go_sounding(&b), "%s: %d notes, %d with lent points", what,
						go_sounding(&a), go_sounding(&b));
					/* a note this edit stops has no points left for BASS's fade */
					bare = k && (op == GO_IN_PLACE_PREPARED || op >= GO_ONE_BY_ONE) && go_sounding(&a) < (int)s;
					if (op >= GO_IN_PLACE && op <= GO_TRADE_STOP)
						for (s = 1; s <= l.count - (op >= GO_TRADE && l.count & 1); s++)
							CHECK(!l.s[op >= GO_TRADE ? (s - 1) ^ 1 : s - 1].points || tabby_song_bank_ownership(b.song.bank, s) == TABBY_POINTS_BORROWED,
								"%s: sample %u isn't lent", what, (unsigned)s);
					if (op >= GO_ONE_BY_ONE)
						for (j = 0; j < 2; j++)
							go_again(side[j], a.song.bank, what);
					CHECK(edges_right(b.song.bank), "%s: the edge records", what);
					break;
				}
				}
				unfaded += (unsigned long)bare;
				if (op < GO_NOTHING && !bare)
					CHECK(go_render(&a, &b, 25), "%s: after", what);
				*(op >= GO_NOTHING ? &silent : op == GO_STOP || op == GO_STOP_PREPARED || op == GO_TRADE_STOP ? &went : &kept)
					+= (unsigned long)on;
				go_close(&a);
				go_close(&b);
				CHECK(!mc.live, "%s: %ld bytes left", what, (long)mc.live);
				lender_free(&l);
			}
	if (!bad)
		printf("     %lu notes went on, %lu were stopped, %lu had nothing left; %lu edits without a fade\n", kept, went, silent,
			unfaded);
}

/* ------------------------------------------------------------------------ */
/* Notes held through a rebind */

/* Memory that a player's blocks come from in order, upward or downward. A later block is
 * then always on the same side of an earlier one. */
#define ROOM ((size_t)48 << 20)

struct room {
	char *at;
	size_t used;
	int down;
};

static void *room_alloc(void *user, size_t size)
{
	struct room *r = user;

	size = (size + 63) & ~(size_t)63;
	if (size > ROOM - r->used)
		return NULL;
	r->used += size;
	return r->down ? r->at + ROOM - r->used : r->at + r->used - size;
}

static void room_free(void *user, void *ptr, size_t size)
{
	(void)user;
	(void)ptr;
	(void)size;
}

/* count looped samples and as many instruments, which go by sample numbers of their own */
static void held_assets(tabby_song_sequence *q, uint32_t count)
{
	tabby_edit *e;
	uint32_t n, f;

	tabby_edit_begin(&e, q);
	for (n = 1; n <= count; n++) {
		struct tabby_song_sample *s = tabby_edit_sample(e, n);
		struct tabby_song_instrument *in = tabby_edit_instrument(e, n);
		int8_t *d = (int8_t *)tabby_edit_sample_data(e, n, 600 + 100 * n, 0);
		const uint32_t to = draw() % 3 ? n : 1 + draw() % count;

		s->flags = TABBY_SAMPLE_LOOP;
		s->loop_start = 40 * n;
		s->loop_end = 600 + 100 * n;
		s->volume = 256;
		s->global_volume = (uint8_t)(20 + 7 * n);
		for (f = 0; f < 600 + 100 * n; f++)
			d[f] = (int8_t)(f * (n + 1) % 120 - 60);
		for (f = 0; f < 120; f++)
			in->sample_map[f] = draw() % 8 ? to : 1 + draw() % count;
		in->nna = (uint8_t)(draw() % 4);
		in->fadeout = (uint16_t)(draw() % 3 * 40);
		if (draw() % 2) {
			in->flags = TABBY_INS_ENV_ON;
			in->env[0].nodes = 2;
			in->env[0].ticks[1] = 60;
			in->env[0].values[0] = 64;
			in->env[0].values[1] = 30;
		}
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "held notes: %u instruments", (unsigned)count);
}

#define HELD_ROWS 40
#define HELD_CHANNELS 12

/* Notes in the first two rows, and then mostly what goes by the note that sounds: key offs,
 * cuts, some with a Qxy, and notes without a number */
static int held_cells(tabby_song_sequence *q, uint32_t numbers, int settings)
{
	const uint8_t order = 0;
	struct tabby_song_cell *c;
	tabby_edit *e;
	uint32_t row, ch;

	tabby_edit_begin(&e, q);
	c = tabby_edit_pattern(e, 0, HELD_ROWS, TABBY_FORM_IT);
	if (!c)
		return tabby_edit_apply(e, NULL, NULL, NULL);
	memset(c, 0, HELD_ROWS * 64 * sizeof(*c));
	for (row = 0; row < HELD_ROWS; row++)
		for (ch = 0; ch < HELD_CHANNELS; ch++) {
			struct tabby_song_cell *at = &c[row * 64 + ch];
			const uint16_t note = (uint16_t)(TABBY_NOTE_FIRST + 40 + draw() % 30);

			if (row < 2) {
				at->note = row == ch % 2 ? note : TABBY_NOTE_NONE;
				at->instrument = (uint16_t)(at->note ? 1 + draw() % numbers : 0);
				continue;
			}
			if (row < 5 || draw() % 3 == 0)
				continue;
			at->param[1] = (uint8_t)draw();
			switch (draw() % 9) {
			case 0: at->note = TABBY_NOTE_OFF; break;
			case 1: at->note = TABBY_NOTE_CUT; break;
			case 2: case 3:
				at->note = TABBY_NOTE_CUT;
				at->type[1] = TABBY_CMD_IT_LETTER('Q');
				at->param[1] = (uint8_t)(1 + draw() % 3);
				break;
			case 4: at->note = note; break;
			case 5: case 6:
				at->note = note;
				at->type[1] = TABBY_CMD_IT_LETTER(draw() % 4 ? 'G' : 'L');
				break;
			case 7: at->instrument = (uint16_t)(1 + draw() % numbers); break;
			case 8: at->type[1] = TABBY_CMD_IT_LETTER("EFQSX"[draw() % 5]); break;
			}
			if (draw() % 6 == 0)
				at->instrument = (uint16_t)(1 + draw() % numbers);
		}
	tabby_edit_orders(e, &order, 1, TABBY_FORM_IT, 0);
	if (settings) {
		struct tabby_song_settings *st = tabby_edit_settings(e);

		st->speed = 3;
		st->flags = (st->flags & ~(uint32_t)(TABBY_SONG_COMPAT_GXX | TABBY_SONG_OLD_EFFECTS)) | TABBY_SONG_INSTRUMENTS
			| (draw() % 3 ? 0 : TABBY_SONG_COMPAT_GXX) | (draw() % 3 ? 0 : TABBY_SONG_OLD_EFFECTS);
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

/* Whether a voice still has an instrument or a sample of these */
static int held_on(const tabby_player *p, const struct tabby_song *song)
{
	struct tabby_player_snapshot s;
	struct tabby_player_voice v[128];
	int i, n = tabby_player_snapshot(p, &s, v, 128);

	for (i = 0; i < n; i++)
		if ((v[i].instrument && v[i].instruments == song->instruments) || (v[i].sample && v[i].bank == song->bank))
			return 1;
	return 0;
}

/* Plays the song on three players, one with malloc's memory for ASan and one with each kind of
 * room, which go on to other's assets and maybe back again */
static int held_song(struct tabby_song *song, struct tabby_song *other, int ruleset, char *rooms, const char *what)
{
	struct room room[2] = { { rooms, 0, 0 }, { rooms + ROOM, 0, 1 } };
	const struct tabby_song_allocator mem[2] = { { room_alloc, room_free, &room[0] }, { room_alloc, room_free, &room[1] } };
	tabby_song_sequence *q = song->sequence;
	const int back = draw() % 2 ? 60 + (int)(draw() % 60) : -1;
	tabby_player *p[3];
	int k, m, held = 0;

	for (k = 0; k < 3; k++)
		p[k] = player_on(song, ruleset, -1, k ? &mem[k - 1] : NULL);
	if (p[0])
		CHECK(p[1] && p[2], "%s: players", what);
	for (m = 0; p[0] && p[1] && p[2] && m < 150; m++) {
		static float x[3][2 * 1024];
		size_t got[3];

		if (m == 12 || m == back) {
			struct tabby_song *const to = m == 12 ? other : song;

			tabby_song_sequence_bind(q, to->instruments, to->bank);
			for (k = 0; k < 3; k++)
				CHECK(tabby_player_rebind(p[k]) == TABBY_PLAYER_OK, "%s: rebind", what);
		}
		for (k = 0; k < 3; k++)
			got[k] = tabby_player_render(p[k], x[k], 882, TABBY_PLAYER_FLOAT);
		if (m > 24 && (back < 0 || m < back))
			held |= held_on(p[0], song);
		if (got[0] != got[1] || got[0] != got[2] || memcmp(x[0], x[1], got[0] * 8) || memcmp(x[0], x[2], got[0] * 8)) {
			CHECK(0, "%s: call %d depends on where the records are", what, m);
			break;
		}
	}
	for (k = 0; k < 3; k++)
		tabby_player_destroy(p[k]);
	return held;
}

static void held(int n, char **files)
{
	char *rooms = malloc(2 * ROOM);
	unsigned long songs = 0, on = 0;
	int i, k;

	if (!rooms) {
		CHECK(0, "no memory");
		return;
	}
	for (i = 0; i < 80 && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			/* the same number of instruments, fewer, or more */
			static const uint32_t counts[] = { 4, 1, 2, 7 };
			struct tabby_song song, other;
			struct tabby_song_options so;
			char what[80];

			tabby_song_options_default(&so);
			so.ruleset = rules[k].ruleset;
			CHECK(tabby_song_create_empty(&so, &song) == TABBY_SONG_OK && tabby_song_create_empty(&so, &other) == TABBY_SONG_OK, "empty");
			held_assets(song.sequence, 4);
			held_assets(other.sequence, counts[i % 4]);
			snprintf(what, sizeof(what), "held notes, %s, song %d", rules[k].name, i);
			CHECK(held_cells(song.sequence, 4, 1) == TABBY_SONG_OK, "%s: cells", what);
			on += (unsigned long)held_song(&song, &other, rules[k].ruleset, rooms, what);
			songs++;
			tabby_song_release(&other);
			tabby_song_release(&song);
		}
	/* the files' own instruments, and the first half of them, up to 256 */
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song, other;
			uint32_t from[256], s, have;
			tabby_edit *e;
			char what[300];

			if (import(files[i], rules[k].ruleset, NULL, &song) != TABBY_SONG_OK)
				continue;
			import(files[i], rules[k].ruleset, NULL, &other);
			for (s = 0; s < 256; s++)
				from[s] = s + 1;
			tabby_edit_begin(&e, other.sequence);
			have = tabby_song_instruments_count(other.instruments);
			if (have > 1)
				tabby_edit_map_instruments(e, from, MIN(have / 2, 256), 0);
			have = tabby_song_bank_count(other.bank);
			if (have > 1)
				tabby_edit_map_samples(e, from, MIN(have / 2, 256), 0);
			snprintf(what, sizeof(what), "%s %s", files[i], rules[k].name);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: fewer", what);
			have = MAX(tabby_song_instruments_count(song.instruments), have);
			if (held_cells(song.sequence, have ? MIN(have, 200) : 1, 0) == TABBY_SONG_OK) {
				on += (unsigned long)held_song(&song, &other, rules[k].ruleset, rooms, what);
				songs++;
			}
			tabby_song_release(&other);
			tabby_song_release(&song);
		}
	free(rooms);
	CHECK(on > 100, "only %lu songs held notes", on);
	if (!bad)
		printf("     %lu songs, %lu with notes held for a second or more\n", songs, on);
}

/* ------------------------------------------------------------------------ */
/* Out of memory */

/* An edit that makes every player derive something of each kind */
static int with_moves;       /* what busy_edit() has: a move of samples, or patterns in another form */

static int busy_edit(tabby_edit **e, tabby_song_sequence *q)
{
	uint32_t length, p;
	const uint8_t *orders = tabby_song_sequence_orders(q, &length);
	uint8_t list[256];
	int err = tabby_edit_begin(e, q);

	if (err != TABBY_SONG_OK)
		return err;
	/* a new slot in front, a copy at the end, and the references with them */
	if (with_moves) {
		static uint32_t from[70000];
		const uint32_t count = tabby_song_bank_count(tabby_song_sequence_bank(q));
		uint32_t s;

		from[0] = 0;
		for (s = 1; s <= count; s++)
			from[s] = s;
		from[count + 1] = count ? 1 : 0;
		tabby_edit_map_samples(*e, from, count + 2, 1);
		if (tabby_song_sequence_settings(q)->flags & TABBY_SONG_INSTRUMENTS) {
			const uint32_t have = tabby_song_instruments_count(tabby_song_sequence_instruments(q));

			for (s = 0; s <= have; s++)
				from[s] = s;
			from[have + 1] = have ? 1 : 0;
			tabby_edit_map_instruments(*e, from, have + 2, 1);
		}
	}
	for (p = 0; p < 2; p++) {
		struct tabby_song_cell *c = with_moves ? tabby_edit_pattern(*e, p, 0, tabby_song_pattern_form(q, p))
			: tabby_edit_pattern(*e, p, 33 + p, TABBY_FORM_IT);

		if (c) {
			c[17].note = 60;
			c[17].instrument = 1;
		}
	}
	tabby_edit_pattern_remove(*e, 2);
	/* a record, a waveform, and new samples past the end */
	{
		struct tabby_song_sample *s = tabby_edit_sample(*e, 1);

		if (s)
			s->global_volume = 50;
		tabby_edit_sample_data(*e, 2, 5000, TABBY_DATA_16BIT);
		tabby_edit_sample(*e, tabby_song_bank_count(tabby_song_sequence_bank(q)) + 3);
	}
	/* the settings and a longer message */
	{
		struct tabby_song_settings *s = tabby_edit_settings(*e);

		if (s)
			s->mixing_volume = s->mixing_volume == 48 ? 50 : 48;
		tabby_edit_message(*e, "one\r\ntwo", 8);
	}
	/* an instrument, a new one and one less */
	{
		struct tabby_song_instrument *in = tabby_edit_instrument(*e, 1);
		const uint32_t count = tabby_song_instruments_count(tabby_song_sequence_instruments(q));

		if (in)
			in->global_volume = 100;
		tabby_edit_instrument(*e, count + 2);
		tabby_edit_instrument_origin(*e, count + 2, TABBY_INSTRUMENT_IN_PLACE);
		if (count > 1)
			tabby_edit_instrument_remove(*e, 2);
	}
	memset(list, 0, sizeof(list));
	memcpy(list + 1, orders, length < 200 ? length : 200);
	tabby_edit_orders(*e, list, (length < 200 ? length : 200) + 1, tabby_song_orders_form(q), TABBY_FOLLOW_MUSIC);
	return TABBY_SONG_OK;
}

static void oom(int n, char **files)
{
	unsigned long sweeps = 0;
	int i;

	for (i = 0; i < n; i++) {
		struct counting c;
		struct tabby_song_allocator a;
		struct tabby_song song, whole;
		tabby_player *p[2], *q[2];
		tabby_edit *e;
		unsigned long total;
		int j, err;

		with_moves = i & 1;
		memset(&c, 0, sizeof(c));
		a.alloc = c_alloc;
		a.free = c_free;
		a.user = &c;
		if (import(files[i], TABBY_SONG_RULES_BASS20, &a, &song) != TABBY_SONG_OK)
			continue;
		import(files[i], TABBY_SONG_RULES_BASS20, NULL, &whole);
		/* one song, an IT-rules player and a BASS one, and the same two on a
		 * song nothing touches */
		p[0] = player_on(&song, TABBY_SONG_RULES_IT, -1, &a);
		p[1] = player_on(&song, TABBY_SONG_RULES_BASS20, -1, &a);
		q[0] = player_on(&whole, TABBY_SONG_RULES_IT, -1, NULL);
		q[1] = player_on(&whole, TABBY_SONG_RULES_BASS20, -1, NULL);
		if (p[0] && p[1]) {
			/* how many allocations a whole edit takes */
			c.calls = 0;
			busy_edit(&e, song.sequence);
			err = tabby_edit_prepare(e);
			CHECK(err == TABBY_SONG_OK, "%s: prepare gave %d", files[i], err);
			tabby_edit_end(e);
			total = c.calls;
			for (c.fail_at = 1; c.fail_at <= total && bad < 20; c.fail_at++) {
				const size_t before = c.live;

				c.calls = 0;
				err = busy_edit(&e, song.sequence);
				if (err == TABBY_SONG_OK)
					err = tabby_edit_prepare(e);
				CHECK(err == TABBY_SONG_ERR_NOMEM, "%s: allocation %lu gave %d", files[i], c.fail_at, err);
				if (e && !c.fail_at)
					break;
				tabby_edit_end(e);
				CHECK(c.live == before, "%s: allocation %lu left %ld bytes", files[i], c.fail_at,
					(long)(c.live - before));
				/* the song plays on as if nothing had happened */
				if (c.fail_at % 7 == 0)
					for (j = 0; j < 2; j++)
						CHECK(same_call(p[j], q[j], 600), "%s: a failed edit changed the output", files[i]);
				sweeps++;
			}
			/* memory comes back after prepare fails: the same edit goes through */
			c.fail_at = 0;
			busy_edit(&e, song.sequence);
			c.calls = 0;
			c.fail_at = 2;
			CHECK(tabby_edit_prepare(e) == TABBY_SONG_ERR_NOMEM, "%s: prepare with no memory", files[i]);
			c.fail_at = 0;
			CHECK(tabby_edit_prepare(e) == TABBY_SONG_OK, "%s: prepare again", files[i]);
			c.calls = c.frees = 0;
			CHECK(tabby_edit_commit(e) == TABBY_SONG_OK && !c.calls && !c.frees, "%s: commit allocated or freed", files[i]);
			for (j = 0; j < 2; j++) {
				static float buf[2 * 4096];

				tabby_player_render(p[j], buf, 4096, TABBY_PLAYER_FLOAT);
			}
			tabby_edit_end(e);
			CHECK(!c.calls, "%s: end allocated", files[i]);
		}
		for (j = 0; j < 2; j++) {
			tabby_player_destroy(p[j]);
			tabby_player_destroy(q[j]);
		}
		tabby_song_release(&song);
		tabby_song_release(&whole);
		CHECK(c.live == 0, "%s: %lu bytes left", files[i], (unsigned long)c.live);
	}
	if (!bad)
		printf("     %lu edits failed in turn\n", sweeps);
}

/* ------------------------------------------------------------------------ */
/* Random edits */

static void random_cell(struct tabby_song_cell *c, int format, int form)
{
	const int it = form == TABBY_FORM_IT || format == TABBY_SONG_FORMAT_IT;

	memset(c, 0, sizeof(*c));
	if (draw() & 1)
		c->note = (uint16_t)(!it && format == TABBY_SONG_FORMAT_MOD ? draw() % 1800
			: draw() % 8 || (!it && (format == TABBY_SONG_FORMAT_669 || format == TABBY_SONG_FORMAT_MTM)) ? 1 + draw() % 120 : 0xFFFD + draw() % 3);
	if (draw() & 1)
		c->instrument = (uint16_t)(draw() % 12);
	c->param[1] = (uint8_t)draw();
	if (it) {
		if (draw() & 1) {
			c->type[0] = (uint16_t)(TABBY_CMD_IT_VOLUME + draw() % 10);
			c->param[0] = (uint8_t)(draw() % 65);
		}
		c->type[1] = (uint16_t)(TABBY_CMD_IT_A + draw() % 26);
		if (draw() % 8 == 0) {
			static const uint16_t vol[] = { TABBY_CMD_XM_VIBRATO_SPEED, TABBY_CMD_XM_PAN_SLIDE_LEFT, TABBY_CMD_XM_PAN_SLIDE_RIGHT };
			static const uint16_t fx[] = { TABBY_CMD_XM_EFFECT(12), TABBY_CMD_XM_EFFECT(20), TABBY_CMD_XM_EFFECT(21),
				TABBY_CMD_IT_NOTE_SLIDE_UP, TABBY_CMD_IT_NOTE_SLIDE_DOWN };

			c->type[0] = vol[draw() % 3];
			c->param[0] = (uint8_t)(draw() % 10);
			c->type[1] = fx[draw() % 5];
		}
	} else if (format == TABBY_SONG_FORMAT_XM) {
		c->type[0] = (uint16_t)(TABBY_CMD_XM_VOLUME + draw() % 11);
		c->param[0] = (uint8_t)(draw() % 16);
		c->type[1] = (uint16_t)(TABBY_CMD_XM_FX + draw() % 36);
	} else if (format == TABBY_SONG_FORMAT_S3M) {
		c->type[1] = (uint16_t)(draw() & 1 ? TABBY_CMD_IT_A + draw() % 26 : TABBY_CMD_S3M_C + draw() % 3);
	} else if (format == TABBY_SONG_FORMAT_MOD || format == TABBY_SONG_FORMAT_MTM) {
		c->type[1] = (uint16_t)(TABBY_CMD_MOD_FX + draw() % 16);
	} else if (format == TABBY_SONG_FORMAT_669) {
		c->type[0] = TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)(draw() % 61);
		c->type[1] = (uint16_t)(TABBY_CMD_669_FX + draw() % 16);
		c->param[1] &= 15;
	} else if (format == TABBY_SONG_FORMAT_STM) {
		c->type[0] = TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)(draw() % 65);
		c->type[1] = (uint16_t)(TABBY_CMD_STM_FX + draw() % 16);
	} else if (format == TABBY_SONG_FORMAT_ULT) {
		c->type[0] = (uint16_t)(TABBY_CMD_ULT_FX + draw() % 16);
		c->param[0] = (uint8_t)draw();
		c->type[1] = (uint16_t)(TABBY_CMD_ULT_FX + draw() % 16);
	} else if (format == TABBY_SONG_FORMAT_FAR) {
		c->type[0] = TABBY_CMD_FAR_VOLUME;
		c->param[0] = (uint8_t)draw();
		c->type[1] = (uint16_t)(TABBY_CMD_FAR_FX + draw() % 16);
		c->param[1] &= 15;
	} else if (format == TABBY_SONG_FORMAT_MDL) {
		c->type[0] = (uint16_t)(TABBY_CMD_MDL_FX + draw() % 16);
		c->param[0] = (uint8_t)draw();
		c->type[1] = (uint16_t)(TABBY_CMD_MDL_FX + draw() % 22);
		c->type[2] = (uint16_t)(draw() % 2 ? TABBY_CMD_MDL_VOLUME : 0);
		c->param[2] = (uint8_t)(c->type[2] ? 1 + draw() % 255 : 0);
	} else if (format == TABBY_SONG_FORMAT_PSM || format == TABBY_SONG_FORMAT_PSM16) {
		c->type[0] = format == TABBY_SONG_FORMAT_PSM ? TABBY_CMD_PSM_VOLUME : TABBY_CMD_IT_VOLUME;
		c->param[0] = (uint8_t)(format == TABBY_SONG_FORMAT_PSM ? draw() : draw() % 65);
		c->type[1] = (uint16_t)(TABBY_CMD_PSM_FX + draw() % 80);
	} else if (format == TABBY_SONG_FORMAT_OKT) {
		c->type[1] = (uint16_t)(TABBY_CMD_OKT_FX + draw() % 40);
	} else {
		c->type[0] = (uint16_t)(TABBY_CMD_MO3 + 3 + draw() % 60);
		c->param[0] = (uint8_t)draw();
	}
}

static void random_samples(tabby_edit *e, const tabby_song_bank *bank)
{
	const uint32_t count = tabby_song_bank_count(bank);
	int k;

	for (k = (int)(draw() % 4); k > 0; k--) {
		const uint32_t n = 1 + draw() % (count + (count < 40));
		struct tabby_song_sample *s = tabby_edit_sample(e, n);

		if (!s)
			return;
		if (draw() % 3) {
			s->loop_start = draw() % (s->length + 10);
			s->loop_end = draw() % (s->length + 10);
			s->sustain_start = draw() % (s->length + 10);
			s->sustain_end = draw() % (s->length + 10);
			s->flags = draw() & 0x7F;
			s->global_volume = (uint8_t)(draw() % 66);
			s->pan = draw() % 4 ? draw() % 510 : draw() % 2 ? UINT32_MAX : draw();
			s->volume = (uint16_t)(draw() % 2 ? draw() % 260 : draw() % 20 ? draw() % 4081 : 4081);
			s->c5speed = draw() % 60000;
			s->tuning = draw() % 40 ? (int)(draw() % 3) : TABBY_TUNING_MO3;
			s->mo3_word = draw() % 2 ? s->c5speed : draw();
			s->mo3_transpose = (int8_t)draw();
			s->mod_finetune = (uint8_t)draw();
			s->mod_alt = (uint8_t)(draw() % 3);
			if (draw() % 20 == 0)
				s->flags |= TABBY_SAMPLE_ADLIB;
		}
		if (draw() % 2) {
			const uint32_t frames = draw() % 5 ? 1 + draw() % 6000 : 0, flags = draw() % 8;
			static int16_t lent[4 * 6000 / 2];
			uint8_t *d = NULL;
			size_t bytes = (size_t)frames << ((flags & 1) + (flags >> 1 & 1)), b;

			for (b = 0; !lent[0] && b < sizeof(lent) / sizeof(lent[0]); b++)
				lent[b] = (int16_t)(draw() | 1);
			if (frames && draw() % 3 == 0)
				tabby_edit_sample_borrow(e, n, (const int8_t *)lent + 2 * (draw() % 2 * (sizeof(lent) - bytes) / 2), frames, flags);
			else
				d = (uint8_t *)tabby_edit_sample_data(e, n, frames, flags);
			for (b = 0; d && b < bytes; b++)
				d[b] = (uint8_t)draw();
		}
	}
}

static void random_settings(tabby_edit *e)
{
	struct tabby_song_settings *s;
	struct tabby_song_channel *c;
	uint8_t *m;

	if (draw() % 3)
		return;
	s = tabby_edit_settings(e);
	c = tabby_edit_channel(e, (int)(draw() % 6));
	m = tabby_edit_macros(e);
	if (!s || !c || !m)
		return;
	if (draw() % 2)
		s->flags ^= draw() & 0x5F;
	if (draw() % 4 == 0)
		s->compat ^= draw() & TABBY_COMPAT_ALL;
	if (draw() % 3 == 0) {
		s->speed = (uint8_t)(draw() % 20 ? 1 + draw() % 9 : 0);
		s->tempo = (uint8_t)(draw() % 20 ? 31 + draw() % 225 : draw() % 31);
		s->global_volume = (uint16_t)(draw() % (draw() % 8 ? 129 : 511));
	}
	if (draw() % 3 == 0) {
		s->mixing_volume = (uint8_t)(draw() % 256);
		s->pan_separation = (uint8_t)(draw() % 256);
	}
	if (draw() % 3 == 0)
		s->restart = (uint16_t)(draw() % 4);
	c->pan = (uint16_t)(draw() % 257);
	c->volume = (uint8_t)(draw() % 65);
	c->flags = (uint8_t)(draw() % 4);
	if (draw() % 3 == 0) {
		memcpy(m + 32 * (9 + draw() % 16), "F0F001z", 8);
		memcpy(m + 32 * (25 + draw() % 128), "F0F0007F", 9);
	}
}

/* What a settings edit does while the song plays (SPEC-edit 8.2) */
static float loudest(tabby_player *p, size_t frames)
{
	static float x[2 * 4096];
	float top = 0;
	size_t i;

	frames = tabby_player_render(p, x, frames, TABBY_PLAYER_FLOAT);
	for (i = 0; i < 2 * frames; i++)
		top = x[i] > top ? x[i] : -x[i] > top ? -x[i] : top;
	return top;
}

/* The first call after a reset seek has the smoothed click of the voices it cut, under the IT
 * rules */
static int past_cut(int ruleset, int call)
{
	return ruleset == TABBY_SONG_RULES_IT && call == 0;
}

static void settings_voices(int ruleset, const char *r)
{
	const size_t tick = 882;
	struct tabby_player_voice v, w;
	struct tabby_player_options po;
	struct tabby_song song, other;
	tabby_player *p, *q, *fresh;
	tabby_edit *e;
	struct tabby_song_cell *c;
	float had, got;
	int m, k;

	instrument_song(&song, ruleset);
	instrument_song(&other, ruleset);
	p = player_on(&song, ruleset, 0, NULL);
	q = player_on(&other, ruleset, 0, NULL);
	voice_after(p, 3 * tick + 100, &v);
	voice_after(q, 3 * tick + 100, &w);
	/* the start values, the title and the message aren't heard */
	EDIT_SONG(song.sequence, (st->speed = 3, st->tempo = 200, st->global_volume = 64, st->flags |= TABBY_SONG_MONO,
		strcpy(st->title, "new"), tabby_edit_message(e_, "a\r\nb\rc", 6)));
	for (m = 0; m < 20; m++)
		CHECK(same_call(p, q, 1000), "%s: start values are heard before a reset, in call %d", r, m);
	{
		size_t n;
		const char *t = tabby_song_sequence_message(song.sequence, &n);

		CHECK(n == 5 && !strcmp(t, "a\nb\nc"), "%s: the message", r);
		CHECK(!strcmp(tabby_song_sequence_settings(song.sequence)->title, "new"), "%s: the title", r);
	}
	/* and are after one */
	EDIT_SONG(song.sequence, st->flags &= ~(uint32_t)TABBY_SONG_MONO);
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	fresh = player_on(&song, ruleset, 0, NULL);
	for (m = 0; m < 20; m++)
		CHECK(same_call(p, fresh, 1000) || past_cut(ruleset, m), "%s: a reset doesn't take the start values, in call %d", r, m);
	tabby_player_destroy(fresh);
	/* the mixing volume, at the next tick, against a song that keeps it */
	EDIT_SONG(other.sequence, (st->speed = 3, st->tempo = 200, st->global_volume = 64));
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
	voice_after(p, 3000, &v);
	voice_after(q, 3000, &v);
	EDIT_SONG(song.sequence, st->mixing_volume = 24);
	voice_after(p, 2000, &v);
	voice_after(q, 2000, &v);
	got = loudest(p, 3000);
	had = loudest(q, 3000);
	CHECK(got < had * 0.6f && got > had * 0.3f, "%s: half the mixing volume goes from %g to %g", r, (double)had, (double)got);
	/* a channel's volume, pan and muted flag */
	EDIT_SONG(song.sequence, (ch->volume = 32, ch->pan = 32));
	CHECK(voice_after(p, 1000, &w) == 1 && w.channel_volume == 32 && w.final_volume < v.final_volume * 6 / 10
		&& w.pan < 40, "%s: the channel's volume and pan are %d and %d", r, w.channel_volume, w.pan);
	EDIT_SONG(song.sequence, ch->flags |= TABBY_CHANNEL_SURROUND);
	CHECK(voice_after(p, 1000, &w) == 1 && (w.flags & TABBY_VOICE_SURROUND), "%s: surround", r);
	EDIT_SONG(song.sequence, ch->flags = TABBY_CHANNEL_MUTED);
	CHECK(silent_after(p, 3000), "%s: a muted channel is heard", r);
	EDIT_SONG(song.sequence, ch->flags = 0);
	if (ruleset == TABBY_SONG_RULES_IT) {
		CHECK(!silent_after(p, 3000), "%s: an unmuted channel isn't heard", r);
	} else {
		tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		CHECK(!silent_after(p, 3000), "%s: an unmuted channel isn't heard", r);
	}
	/* the other mode ends the note, and the next one plays in it */
	EDIT_SONG(song.sequence, st->flags &= ~(uint32_t)TABBY_SONG_INSTRUMENTS);
	CHECK(silent_after(p, 3000), "%s: a note goes on in sample mode", r);
	tabby_player_seek(p, 0, 0, TABBY_SEEK_KEEP);
	CHECK(voice_after(p, 3000, &w) == 1 && w.sample == 1 && !w.instrument, "%s: a note in sample mode", r);
	EDIT_SONG(song.sequence, st->flags |= TABBY_SONG_INSTRUMENTS);
	CHECK(silent_after(p, 3000), "%s: a note goes on in instrument mode", r);
	tabby_player_seek(p, 0, 0, TABBY_SEEK_KEEP);
	CHECK(voice_after(p, 3000, &w) == 1 && w.sample == 1 && w.instrument == 1, "%s: a note in instrument mode", r);
	/* the other slides */
	EDIT_SONG(song.sequence, st->flags ^= TABBY_SONG_LINEAR);
	CHECK(silent_after(p, 3000) == (ruleset != TABBY_SONG_RULES_IT), "%s: the note after the slides changed", r);
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	fresh = player_on(&song, ruleset, 0, NULL);
	for (m = 0; m < 20; m++)
		CHECK(same_call(p, fresh, 1000) || past_cut(ruleset, m), "%s: the other slides differ from a new player's, in call %d", r, m);
	tabby_player_destroy(fresh);
	tabby_player_destroy(p);
	tabby_player_destroy(q);

	/* what waits for a row: a vibrato with old effects from the middle of row 2 */
	for (k = 0; k < 2; k++) {
		struct tabby_song *s = k ? &other : &song;

		if (!k) {
			tabby_song_release(&song);
			tabby_song_release(&other);
		}
		instrument_song(s, ruleset);
		tabby_edit_begin(&e, s->sequence);
		c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		for (m = 0; m < 20; m++) {
			c[64 * m].type[1] = TABBY_CMD_IT_LETTER('H');
			c[64 * m].param[1] = 0x4F;
		}
		tabby_edit_apply(e, NULL, NULL, NULL);
	}
	p = player_on(&song, ruleset, 0, NULL);
	q = player_on(&other, ruleset, 0, NULL);
	for (m = 0; m < 16; m++)
		CHECK(same_call(p, q, tick), "%s: the same songs", r);
	EDIT_SONG(song.sequence, st->flags |= TABBY_SONG_OLD_EFFECTS);
	for (m = 0; m < 2; m++)
		CHECK(same_call(p, q, tick), "%s: old effects start inside a row", r);
	for (m = k = 0; m < 6; m++)
		k += same_call(p, q, tick);
	CHECK(k < 6, "%s: old effects don't start with the row", r);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
	tabby_song_release(&other);

	/* with tracker_mute the flag is a mute call */
	if (ruleset != TABBY_SONG_RULES_IT)
		return;
	instrument_song(&song, ruleset);
	instrument_song(&other, ruleset);
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.tracker_mute = 1;
	CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK
		&& tabby_player_create(&q, other.sequence, &po) == TABBY_PLAYER_OK, "tracker mute players");
	for (m = 0; m < 8; m++) {
		static const uint8_t to[8] = { 0, 1, 1, 0, 1, 1, 0, 0 };

		EDIT_SONG(song.sequence, ch->flags = to[m]);
		if (!m || to[m] != to[m - 1])
			tabby_player_mute(q, 0, to[m]);
		if (m == 5) {
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
		}
		CHECK(same_call(p, q, 3000), "the muted flag isn't a mute call, in step %d", m);
	}
	/* one the host has set stays through other edits */
	tabby_player_mute(p, 0, 1);
	EDIT_SONG(song.sequence, ch->volume = 20);
	CHECK(silent_after(p, 3000), "an edit of the volume unmutes");
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
	tabby_song_release(&other);
}

/* Settings that wait for a row count from a state's load, whichever player loads it and
 * whether the state is from before the edit or after it. The BASS rules have no states. */
static void settings_states(int ruleset, const char *r)
{
	static uint8_t states[2][1 << 20];
	const size_t tick = 882;
	struct tabby_player_voice v;
	struct tabby_song song;
	struct tabby_song_cell *c;
	tabby_player *p, *old, *fresh;
	tabby_edit *e;
	int m, k, same;

	instrument_song(&song, ruleset);
	tabby_edit_begin(&e, song.sequence);
	c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	for (m = 0; m < 20; m++) {
		c[64 * m].type[1] = TABBY_CMD_IT_LETTER('H');
		c[64 * m].param[1] = 0x4F;
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: vibrato", r);
	p = player_on(&song, ruleset, 0, NULL);
	if (ruleset != TABBY_SONG_RULES_IT) {
		CHECK(!tabby_player_save_state(p, states[0], sizeof(states[0])), "%s: a saved state", r);
		tabby_player_destroy(p);
		tabby_song_release(&song);
		return;
	}
	for (k = 0; k < 2; k++) {
		EDIT_SONG(song.sequence, st->flags &= ~(uint32_t)TABBY_SONG_OLD_EFFECTS);
		tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		/* the start of row 2's second tick, before the edit and after it */
		voice_after(p, 13 * tick, &v);
		tabby_player_save_state(p, states[0], sizeof(states[0]));
		old = player_on(&song, ruleset, 0, NULL);
		CHECK(tabby_player_load_state(old, states[0], sizeof(states[0])) == TABBY_PLAYER_OK, "%s: a state", r);
		EDIT_SONG(song.sequence, st->flags |= TABBY_SONG_OLD_EFFECTS);
		tabby_player_save_state(p, states[1], sizeof(states[1]));
		fresh = player_on(&song, ruleset, 0, NULL);
		CHECK(tabby_player_load_state(p, states[k], sizeof(states[k])) == TABBY_PLAYER_OK
			&& tabby_player_load_state(fresh, states[k], sizeof(states[k])) == TABBY_PLAYER_OK, "%s: loading state %d", r, k);
		/* old still waits for row 3, at the 18th tick */
		same = 1;
		for (m = 0; m < 4; m++) {
			static float x[3][2 * 882];

			tabby_player_render(p, x[0], tick, TABBY_PLAYER_FLOAT);
			tabby_player_render(fresh, x[1], tick, TABBY_PLAYER_FLOAT);
			tabby_player_render(old, x[2], tick, TABBY_PLAYER_FLOAT);
			CHECK(!memcmp(x[0], x[1], sizeof(x[0])), "%s: state %d gives another sound in a new player, in tick %d", r, k, m);
			same &= !memcmp(x[0], x[2], sizeof(x[0]));
		}
		CHECK(!same, "%s: the edited settings don't count from the load of state %d", r, k);
		for (m = 0; m < 10; m++)
			CHECK(same_call(p, fresh, 1000), "%s: state %d gives another sound in a new player later on", r, k);
		tabby_player_destroy(old);
		tabby_player_destroy(fresh);
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* A preview's sounding note stops under BASS when the song's slides change, and one that
 * waits plays as one asked for later */
static void settings_previews(int ruleset, const char *r)
{
	static float x[2 * 1000], y[2 * 1000];
	struct tabby_song song;
	struct tabby_preview_options vo;
	tabby_preview *v[2];
	struct tabby_note note;
	tabby_player *p;
	int j, k;

	instrument_song(&song, ruleset);
	p = player_on(&song, ruleset, 0, NULL);
	tabby_preview_options_default(&vo);
	vo.ruleset = ruleset;
	vo.rate = 44100;
	memset(&note, 0, sizeof(note));
	note.size = sizeof(note);
	note.cell.note = 60;
	note.sample = 1;
	note.bank = song.bank;
	for (j = 0; j < 2; j++) {
		tabby_preview_create(&v[j], &vo);
		tabby_preview_follow(v[j], p);
	}
	tabby_preview_note_on(v[0], &note, NULL);
	tabby_preview_render(v[0], x, 1000, TABBY_PLAYER_FLOAT);
	CHECK(x[900] != 0, "%s: a preview", r);
	EDIT_SONG(song.sequence, st->flags ^= TABBY_SONG_LINEAR);
	for (k = 0; k < 4; k++)
		tabby_preview_render(v[0], x, 1000, TABBY_PLAYER_FLOAT);
	CHECK((x[900] == 0) == (ruleset != TABBY_SONG_RULES_IT), "%s: a preview after the slides changed", r);
	for (j = 0; j < 2; j++) {
		tabby_preview_destroy(v[j]);
		tabby_preview_create(&v[j], &vo);
		tabby_preview_follow(v[j], p);
	}
	tabby_preview_note_on(v[0], &note, NULL);
	EDIT_SONG(song.sequence, st->flags ^= TABBY_SONG_LINEAR);
	tabby_preview_note_on(v[1], &note, NULL);
	tabby_preview_render(v[0], x, 1000, TABBY_PLAYER_FLOAT);
	tabby_preview_render(v[1], y, 1000, TABBY_PLAYER_FLOAT);
	CHECK(!memcmp(x, y, sizeof(x)) && x[900] != 0, "%s: a preview that waits for the edit", r);
	tabby_preview_destroy(v[0]);
	tabby_preview_destroy(v[1]);
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* 510, an S3M's 255 times 2, is the loudest global volume an edit takes. A refused edit leaves the
 * one before. */
static void loudest_global(const char *path)
{
	static const uint16_t tried[] = { 510, 511, 512, 65535 };
	struct tabby_song song;
	tabby_edit *e;
	size_t i;

	if (import(path, TABBY_SONG_RULES_IT, NULL, &song) != TABBY_SONG_OK)
		return;
	for (i = 0; i < sizeof(tried) / sizeof(tried[0]); i++) {
		int error;

		tabby_edit_begin(&e, song.sequence);
		tabby_edit_settings(e)->global_volume = tried[i];
		error = tabby_edit_apply(e, NULL, NULL, NULL);
		CHECK(error == (i ? TABBY_SONG_ERR_ARGUMENT : TABBY_SONG_OK), "%s: global volume %d gave %d", path, tried[i], error);
		CHECK(tabby_song_sequence_settings(song.sequence)->global_volume == 510, "%s: global volume %d after %d", path,
			tabby_song_sequence_settings(song.sequence)->global_volume, tried[i]);
	}
	tabby_song_release(&song);
}

/* The header's fields, only for what changed */
static void raw_header(const char *path)
{
	const char *r = path;
	struct tabby_song song;
	struct tabby_song_channel was;
	const struct tabby_song_channel *c;
	const struct tabby_song_settings *s;
	const uint8_t *h;
	size_t n;
	int format, surround;

	if (import(path, TABBY_SONG_RULES_IT, NULL, &song) != TABBY_SONG_OK)
		return;
	format = song.sequence->profile.format;
	was = *tabby_song_sequence_channel(song.sequence, 0);
	EDIT_SONG(song.sequence, (st->speed = (uint8_t)(st->speed == 7 ? 8 : 7), ch->pan = ch->pan == 200 ? 40 : 200));
	s = tabby_song_sequence_settings(song.sequence);
	c = tabby_song_sequence_channel(song.sequence, 0);
	h = tabby_song_sequence_facts(song.sequence, &n);
	surround = c->flags & TABBY_CHANNEL_SURROUND;
	CHECK(s->raw_speed == s->speed && c->raw_volume == was.raw_volume && c->setting == was.setting, "%s: raw fields", path);
	if (format == TABBY_SONG_FORMAT_IT)
		CHECK(c->raw_pan == ((surround ? 100 : c->pan / 4) | (was.raw_pan & 128)), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_S3M)
		CHECK(c->raw_pan == (c->pan == 200 ? 0x2C : 0x22), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_MTM)
		CHECK(c->raw_pan == (c->pan == 200 ? 12 : 2), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_FAR)
		CHECK(c->raw_pan == ((was.raw_pan & 0xF0) | (c->pan == 200 ? 12 : 2)), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_MDL)
		CHECK(c->raw_pan == ((was.raw_pan & 128) | (c->pan == 200 ? 100 : 20)), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_PSM)
		CHECK(c->raw_pan == (c->pan == 200 ? 72 : 168), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_PSM16)
		CHECK(c->raw_pan == ((was.raw_pan & 0xF0) | (c->pan == 200 ? 3 : 13)), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_ULT)
		CHECK(c->raw_pan == (h[0] < 3 ? was.raw_pan : c->pan == 200 ? 12 : 2), "%s: raw pan %d", path, c->raw_pan);
	else if (format == TABBY_SONG_FORMAT_MO3 && n >= 422)
		CHECK(h[13] == s->speed && h[86] == (surround ? 127 : c->pan), "%s: the MO3's header", path);
	EDIT_SONG(song.sequence, ch->flags ^= TABBY_CHANNEL_MUTED);
	if (format == TABBY_SONG_FORMAT_IT || format == TABBY_SONG_FORMAT_MDL)
		CHECK((c->raw_pan >> 7) == (c->flags & TABBY_CHANNEL_MUTED), "%s: the muted flag's bit", path);
	tabby_song_release(&song);
}

/* Whether two songs play the same with new players */
static int play_alike(const struct tabby_song *a, const struct tabby_song *b, int ruleset)
{
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);
	int m, same = p && q;

	for (m = 0; m < 40 && same; m++)
		same = same_call(p, q, 2000);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	return same;
}

/* An S3M's muted channels aren't in use when they only have notes, and BASS's gain goes by
 * the channels in use: a player that follows the flag finds that out as a new one does */
static void s3m_channels_in_use(const char *path, int ruleset, const char *r)
{
	struct tabby_song song;
	struct tabby_song_cell *cells;
	const uint8_t order = 0;
	tabby_player *p, *fresh;
	tabby_edit *e;
	int c, m;

	if (import(path, ruleset, NULL, &song) != TABBY_SONG_OK)
		return;
	tabby_edit_begin(&e, song.sequence);
	cells = tabby_edit_pattern(e, 0, 64, TABBY_FORM_SOURCE);
	memset(cells, 0, 64 * 64 * sizeof(*cells));
	for (c = 0; c < 6; c++) {
		tabby_edit_channel(e, c)->flags = (uint8_t)(c ? TABBY_CHANNEL_MUTED : 0);
		cells[c].note = 61;
		cells[c].instrument = 1;
	}
	tabby_edit_orders(e, &order, 1, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: notes in six channels", path);
	p = player_on(&song, ruleset, 0, NULL);
	for (m = 0; m < 6 && p; m++) {
		EDIT_SONG(song.sequence, tabby_edit_channel(e_, m)->flags = 0);
		tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		fresh = player_on(&song, ruleset, 0, NULL);
		CHECK(same_call(p, fresh, 3000), "%s %s: %d channels in use, and a new player differs", path, r, m + 1);
		tabby_player_destroy(fresh);
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* The BASS rules play a channel by the song's muted flag in every format: with all of them
 * muted nothing sounds, and unmuted again the song is what it was. The stored tuning of an
 * MO3's samples is for the file's slides, so with the other kind it comes from the C-5
 * speed, and is the file's again when they're turned back. */
static void bass_settings(int n, char **files)
{
	unsigned long muted = 0, turned = 0;
	int i, k, c, m;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 1; k < RULES; k++) {
			const char *r = files[i];
			const int ruleset = rules[k].ruleset;
			struct tabby_song a, b;
			struct tabby_bass_song bs;
			struct tabby_song_mem mem;
			tabby_player *p, *q;
			tabby_edit *e;
			uint32_t s;

			if (import(files[i], ruleset, NULL, &a) != TABBY_SONG_OK)
				continue;
			if (a.sequence->profile.format == TABBY_SONG_FORMAT_S3M)
				s3m_channels_in_use(files[i], ruleset, rules[k].name);
			import(files[i], ruleset, NULL, &b);
			p = player_on(&a, ruleset, 0, NULL);
			q = player_on(&b, ruleset, 0, NULL);
			if (!p || !q) {
				/* nothing to play */
				tabby_player_destroy(p);
				tabby_player_destroy(q);
				tabby_song_release(&a);
				tabby_song_release(&b);
				continue;
			}
			for (m = 0; m < 2; m++) {
				tabby_edit_begin(&e, b.sequence);
				for (c = 0; c < TABBY_SONG_CHANNELS; c++) {
					const int was = tabby_song_sequence_channel(a.sequence, c)->flags;

					tabby_edit_channel(e, c)->flags = (uint8_t)(m ? was : was | TABBY_CHANNEL_MUTED);
				}
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: muting", r);
				if (!m) {
					float top = 0;

					for (c = 0; c < 20; c++) {
						const float l = loudest(q, 2000);

						top = l > top ? l : top;
					}
					CHECK(top == 0, "%s %s: every channel is muted, and it plays at %g", r, rules[k].name, (double)top);
				}
			}
			/* the player that was there for both edits, gain and all */
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
			for (m = 0; m < 20; m++) {
				static float x[2 * 2000], y[2 * 2000];
				const size_t x_got = tabby_player_render(p, x, 2000, TABBY_PLAYER_FLOAT);
				const size_t y_got = tabby_player_render(q, y, 2000, TABBY_PLAYER_FLOAT);

				if (memcmp(x, y, (x_got < y_got ? x_got : y_got) * 8)) {
					CHECK(0, "%s %s: a player that followed differs in call %d", r, rules[k].name, m);
					break;
				}
				/* its silent pass counted */
				if (x_got != y_got)
					break;
			}
			CHECK(play_alike(&a, &b, ruleset), "%s %s: unmuting doesn't bring the song back", r, rules[k].name);
			/* with one muted, the player that followed has a new one's gain, which goes by
			 * the channels in use */
			for (c = 0; c < 4; c++) {
				tabby_player *one;

				EDIT_SONG(b.sequence, (tabby_edit_channel(e_, c)->flags |= TABBY_CHANNEL_MUTED));
				one = player_on(&b, ruleset, 0, NULL);
				/* a song without a playable order has nowhere to seek to */
				CHECK(!one || tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET) != TABBY_PLAYER_OK || same_call(one, q, 4000),
					"%s %s: channel %d muted, and a new player differs", r, rules[k].name, c);
				tabby_player_destroy(one);
				EDIT_SONG(b.sequence, tabby_edit_channel(e_, c)->flags = a.sequence->channels[c].flags);
			}
			muted++;
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			mem.a = *tabby_song_libc_allocator();
			mem.bytes = 0;
			for (m = 0; m < 2 && a.sequence->profile.format == TABBY_SONG_FORMAT_MO3; m++) {
				tabby_player *before = player_on(&b, ruleset, 0, NULL), *after;
				int j;

				EDIT_SONG(b.sequence, st->flags ^= TABBY_SONG_LINEAR);
				after = player_on(&b, ruleset, 0, NULL);
				for (j = 0; j < 8 && before && after && same_call(before, after, 4000); j++)
					;
				CHECK(j == 8 || !before || !after, "%s %s: with the other slides, a new player differs", r, rules[k].name);
				tabby_player_destroy(before);
				tabby_player_destroy(after);
				if (tabby_bass_derive(b.sequence, ruleset, &mem, &bs) != 0)
					break;
				for (s = 1; s <= bs.sample_count && s <= b.bank->count && !m; s++) {
					const struct tabby_song_sample *ss = &b.bank->samples[s - 1];

					if (!(bs.flags & TABBY_BF_NOT_XM) || (bs.flags & (TABBY_BF_MOD | TABBY_BF_LINEAR)) || !ss->c5speed)
						continue;
					CHECK(bs.samples[s - 1].tune == (int32_t)ss->c5speed, "%s: sample %u is tuned to %d, not %u", r,
						(unsigned)s, (int)bs.samples[s - 1].tune, (unsigned)ss->c5speed);
					turned++;
				}
				tabby_bass_free(&bs);
			}
			CHECK(play_alike(&a, &b, ruleset), "%s %s: turning the slides back doesn't bring the song back", r, rules[k].name);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	if (n && !bad)
		printf("     %lu songs muted and unmuted, %lu tunings in Hz\n", muted, turned);
}

/* Takes a song to random settings, on a player that hasn't played yet and on one that has:
 * they play what a new one does, the second after a reset */
static void settings(int n, char **files)
{
	unsigned long songs = 0;
	tabby_edit *e;
	int i, k, m, j;

	for (k = 0; k < RULES; k++) {
		settings_voices(rules[k].ruleset, rules[k].name);
		settings_states(rules[k].ruleset, rules[k].name);
		settings_previews(rules[k].ruleset, rules[k].name);
	}
	for (i = 0; i < n; i++)
		raw_header(files[i]), loudest_global(files[i]);
	bass_settings(n, files);
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			static float buf[2 * 4096];
			struct tabby_song a;
			tabby_player *late = open_song(files[i], rules[k].ruleset, 0, &a), *played, *fresh;

			if (!late)
				continue;
			played = player_on(&a, rules[k].ruleset, 0, NULL);
			tabby_player_render(played, buf, 4000, TABBY_PLAYER_FLOAT);
			for (j = 0; j < 4; j++) {
				struct tabby_song_settings *s;
				int err;

				tabby_edit_begin(&e, a.sequence);
				random_settings(e);
				s = tabby_edit_settings(e);
				/* the players keep the mono flag they were made with */
				s->flags = (s->flags & ~TABBY_SONG_MONO) | (a.sequence->settings.flags & TABBY_SONG_MONO);
				err = tabby_edit_apply(e, NULL, NULL, NULL);
				CHECK(err == TABBY_SONG_OK, "%s: random settings gave %d", files[i], err);
				tabby_player_render(played, buf, 3000, TABBY_PLAYER_FLOAT);
			}
			songs++;
			fresh = player_on(&a, rules[k].ruleset, 0, NULL);
			tabby_player_seek(played, 0, 0, TABBY_SEEK_RESET);
			for (m = 0; m < 60 && fresh; m++) {
				static float y[2 * 1500], z[2 * 1500];
				const size_t got = tabby_player_render(fresh, buf, 1500, TABBY_PLAYER_FLOAT);
				const int one = tabby_player_render(late, y, 1500, TABBY_PLAYER_FLOAT) == got && !memcmp(buf, y, got * 8);
				/* a seek doesn't give the passes back, so this one can end first */
				const size_t z_got = tabby_player_render(played, z, 1500, TABBY_PLAYER_FLOAT);
				const int two = !memcmp(buf, z, (z_got < got ? z_got : got) * 8) || past_cut(rules[k].ruleset, m);

				if (!one || !two) {
					CHECK(0, "%s %s: edited settings differ in call %d%s%s", files[i], rules[k].name, m,
						one ? "" : ", before playing", two ? "" : ", after a reset");
					break;
				}
				if (z_got != got)
					break;
			}
			tabby_player_destroy(late);
			tabby_player_destroy(played);
			tabby_player_destroy(fresh);
			tabby_song_release(&a);
		}
	if (n && !bad)
		printf("     %lu songs took other settings\n", songs);
}

/* An MO3 keeps the number of samples its file had, also when an edit leaves fewer in the bank.
 * The channel's last number can be one past the bank when the next edit of a sample comes. Only
 * the sanitizer build sees a player that reads past the change's records then. */
static void past_bank(int n, char **files)
{
	static float buf[2 * 4096];
	const uint32_t first = 1;
	int i, k, last, m, tried = 0;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++)
			for (last = 3; last <= 40; last++) {
				const char *r = files[i];
				struct tabby_song song;
				struct tabby_song_cell *cells;
				tabby_player *p = open_song(files[i], rules[k].ruleset, -1, &song);
				tabby_edit *e;
				uint32_t have = p ? tabby_song_bank_count(song.bank) : 0;
				const uint8_t order = 0;

				if (!p)
					break;
				if ((uint32_t)last > have) {
					tabby_player_destroy(p);
					tabby_song_release(&song);
					break;
				}
				/* the first note is the first instrument's, and what names the last sample is a
				 * note, a number alone and a key off's number */
				tabby_edit_begin(&e, song.sequence);
				tabby_edit_map_samples(e, &first, 1, 0);
				cells = tabby_edit_pattern(e, 0, 64, TABBY_FORM_IT);
				memset(cells, 0, 64 * 64 * sizeof(*cells));
				cells[0].note = cells[1].note = cells[2].note = 61;
				cells[0].instrument = cells[1].instrument = cells[2].instrument = 1;
				cells[64].note = 61;
				cells[66].note = TABBY_NOTE_OFF;
				cells[64].instrument = cells[65].instrument = cells[66].instrument = (uint16_t)last;
				tabby_edit_orders(e, &order, 1, TABBY_FORM_IT, 0);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: leaving one sample", r);
				tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
				for (m = 0; m < 8; m++) {
					tabby_player_render(p, buf, 2000, TABBY_PLAYER_FLOAT);
					tabby_edit_begin(&e, song.sequence);
					tabby_edit_sample(e, 1)->global_volume = (uint8_t)(m & 1 ? 64 : 32);
					CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a global volume", r);
				}
				tried++;
				tabby_player_destroy(p);
				tabby_song_release(&song);
			}
	CHECK(tried, "no MO3 with three samples");
}

static int random_edit(tabby_edit **out, tabby_song_sequence *q)
{
	const int format = tabby_song_sequence_profile(q)->format;
	tabby_edit *e;
	int k;

	if (tabby_edit_begin(&e, q) != TABBY_SONG_OK)
		return -1;
	if (draw() % 5 == 0) {
		uint32_t from[64];
		const uint32_t have = tabby_song_instruments_count(tabby_song_sequence_instruments(q)), count = draw() % 64;
		uint32_t s;

		for (s = 0; s < count; s++)
			from[s] = draw() % 4 ? s < have ? s + 1 : 0 : have ? draw() % (have + 1) : 0;
		tabby_edit_map_instruments(e, from, count, (int)(draw() & 1));
	} else if (draw() % 5 == 0) {
		uint32_t from[64];
		const uint32_t have = tabby_song_bank_count(tabby_song_sequence_bank(q)), count = draw() % 64;
		uint32_t s;

		for (s = 0; s < count; s++)
			from[s] = draw() % 4 ? s < have ? s + 1 : 0 : have ? draw() % (have + 1) : 0;
		tabby_edit_map_samples(e, from, count, (int)(draw() & 1));
	} else if (draw() % 16 == 0) {
		tabby_edit_restart_rewrite(e);
	}
	for (k = (int)(draw() % 4); k >= 0; k--) {
		const uint32_t p = 4 * (draw() % 3) + (uint32_t)k;   /* never the same one twice */
		const int form = tabby_song_pattern_form(q, p) == TABBY_FORM_IT || draw() % 3 == 0;
		const uint32_t limit = row_limit(q, form), any = draw() % 3 ? 0 : 1 + draw() % 90;
		const uint32_t rows = any > limit ? limit : any, channels = channel_limit(q, form);
		struct tabby_song_cell *c;
		int32_t have = tabby_song_pattern_rows(q, p);
		int j;

		if (draw() % 12 == 0) {
			tabby_edit_pattern_remove(e, p);
			continue;
		}
		c = tabby_edit_pattern(e, p, rows, form);
		if (!c)
			break;            /* staged before, another way: the error sticks */
		if (rows)
			have = (int32_t)rows;
		else if (have <= 0)
			have = 1;
		for (j = (int)(draw() % 40); j >= 0; j--)
			random_cell(&c[(draw() % (uint32_t)have) * 64 + draw() % channels], format, form);
	}
	if (draw() % 3 == 0) {
		uint8_t list[40];
		const uint32_t count = draw() % 40;
		uint32_t i;

		for (i = 0; i < count; i++)
			list[i] = (uint8_t)(draw() % 14 ? draw() % 11 : draw());
		tabby_edit_orders(e, list, count, (int)(draw() & 1), (int)(draw() & 1));
	}
	random_instruments(e, tabby_song_sequence_instruments(q));
	random_samples(e, tabby_song_sequence_bank(q));
	random_settings(e);
	*out = e;
	return 0;
}

static void fuzz(int n, char **files)
{
	static float buf[2 * 4096];
	unsigned long edits = 0, refused = 0;
	int i, m, k;

	for (i = 0; i < n && !bad; i++) {
		struct tabby_song song;
		tabby_player *p[RULES];

		if (import(files[i], rules[i % RULES].ruleset, NULL, &song) != TABBY_SONG_OK)
			continue;
		for (k = 0; k < RULES; k++)
			p[k] = player_on(&song, rules[k].ruleset, (i & 1) - 1, NULL);
		for (m = 0; m < 40; m++) {
			tabby_edit *e = NULL;
			int err;

			if (random_edit(&e, song.sequence) == 0) {
				err = m % 5 ? tabby_edit_apply(e, NULL, NULL, NULL) : tabby_edit_prepare(e);
				if (m % 5 == 0)
					tabby_edit_end(e);
				CHECK(err == TABBY_SONG_OK || err == TABBY_SONG_ERR_ARGUMENT, "%s: an edit gave %d", files[i], err);
				edits++;
				refused += err != TABBY_SONG_OK;
			}
			for (k = 0; k < RULES; k++) {
				if (!p[k])
					continue;
				if (draw() % 6 == 0 || tabby_player_ended(p[k]))
					tabby_player_seek(p[k], (int)(draw() % 6), (int)(draw() % 40), (int)(draw() % 4));
				tabby_player_render(p[k], buf, 1 + draw() % 4096, (int)(draw() % 4));
				if (k == 0 && draw() % 4 == 0) {
					static uint8_t state[1 << 20];
					const size_t size = tabby_player_save_state(p[k], state, sizeof(state));

					CHECK(size, "%s: a state after an edit", files[i]);
				}
			}
		}
		for (k = 0; k < RULES; k++)
			tabby_player_destroy(p[k]);
		tabby_song_release(&song);
	}
	if (!bad)
		printf("     %lu edits, %lu refused\n", edits, refused);
}

/* ------------------------------------------------------------------------ */
/* Sample volumes past IT's 256, which FAR and PSM songs have */

static const uint16_t loud[] = { 256, 257, 512, 1020, 3840, 4080 };
#define LOUD (sizeof(loud) / sizeof(loud[0]))

/* Two songs from the start of a new player each, for as long as the notes of a short song */
static int starts_alike(const struct tabby_song *a, const struct tabby_song *b, int ruleset)
{
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);
	int m, same = p && q;

	for (m = 0; same && m < 30; m++)
		same = same_call(p, q, 2048);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	return same;
}

/* How a host sends a sample's record: the whole of it, or the values it has names for, with the C5
 * speed for the pitch */
enum { SEND_WHOLE, SEND_PLAIN, SEND_WAYS };

/* Puts sample n of from into slot at. Lent points are lent again. */
static void send_sample(tabby_edit *e, const tabby_song_bank *from, uint32_t n, uint32_t at, int way)
{
	const struct tabby_song_sample *s = tabby_song_bank_sample(from, n);
	struct tabby_song_sample *t = tabby_edit_sample(e, at);
	const uint32_t form = (s->flags & TABBY_SAMPLE_16BIT ? TABBY_DATA_16BIT : 0) | (s->flags & TABBY_SAMPLE_STEREO
		? TABBY_DATA_STEREO : 0);

	if (way == SEND_WHOLE) {
		*t = *s;
	} else {
		t->flags = s->flags;
		t->loop_start = s->loop_start;
		t->loop_end = s->loop_end;
		t->sustain_start = s->sustain_start;
		t->sustain_end = s->sustain_end;
		t->c5speed = s->c5speed;
		t->volume = s->volume;
		t->global_volume = s->global_volume;
		t->pan = s->pan;
		t->vib_type = s->vib_type;
		t->vib_rate = s->vib_rate;
		t->vib_depth = s->vib_depth;
		t->vib_speed = s->vib_speed;
		memcpy(t->adlib, s->adlib, sizeof(t->adlib));
		strcpy(t->name, s->name);
		strcpy(t->filename, s->filename);
	}
	if (s->flags & TABBY_SAMPLE_ADLIB)
		return;
	if (!s->data)
		tabby_edit_sample_data(e, at, 0, 0);
	else if (s->ownership == TABBY_POINTS_BORROWED)
		tabby_edit_sample_borrow(e, at, s->data, s->length, form);
	else
		memcpy(tabby_edit_sample_data(e, at, s->length, form), s->data, (size_t)s->length * tabby_song_frame_bytes(s));
}

/* The first sample of a that isn't sample map[n - 1] of b, in what an import sets and an edit can, or
 * 0. One without a waveform only keeps its length, flags and loops as long as no edit sends it. */
static uint32_t other_sample(const struct tabby_song *a, const struct tabby_song *b, const uint32_t *map)
{
	uint32_t n;

	for (n = 1; n <= tabby_song_bank_count(a->bank); n++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(a->bank, n), *t = tabby_song_bank_sample(b->bank, map[n - 1]);

		if (!t || s->volume != t->volume || s->global_volume != t->global_volume
		    || (s->data && s->c5speed != t->c5speed) || s->pan != t->pan || s->origin != t->origin || !s->data != !t->data
		    || (s->data && !(s->flags & TABBY_SAMPLE_ADLIB) && (s->flags != t->flags || s->length != t->length || s->loop_start != t->loop_start
				|| s->loop_end != t->loop_end || s->sustain_start != t->sustain_start || s->sustain_end != t->sustain_end))
		    || strcmp(s->name, t->name) != 0)
			return n;
	}
	return 0;
}

/* The same in what BASS plays. *retuned gets whether it plays a sample at another pitch because an
 * MO3's form of its tuning wasn't sent along. */
static uint32_t other_record(const struct tabby_song *a, const struct tabby_song *b, int ruleset, const uint32_t *map,
	int *retuned)
{
	struct tabby_song_mem mem;
	struct tabby_bass_song x, y;
	uint32_t i, n = other_sample(a, b, map);

	*retuned = 0;
	if (n || ruleset == TABBY_SONG_RULES_IT)
		return n;
	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_bass_derive(a->sequence, ruleset, &mem, &x) != 0)
		return 0;
	if (tabby_bass_derive(b->sequence, ruleset, &mem, &y) != 0) {
		tabby_bass_free(&x);
		return 0;
	}
	for (i = 0; !n && i < tabby_song_bank_count(a->bank) && i < x.sample_count; i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(a->bank, i + 1);
		const struct tabby_song_sample *t = tabby_song_bank_sample(b->bank, map[i]);
		struct tabby_bass_sample u = x.samples[i];

		/* BASS doesn't get to every sample of a damaged XM, and an edited one is always there */
		if (!s->data || (s->flags & TABBY_SAMPLE_ADLIB) || (s->origin == TABBY_SONG_FORMAT_XM && !s->xm_reached))
			continue;
		/* only an IT plays a global volume, and an XM's vibrato is its instrument's */
		if (!(x.flags & TABBY_BF_IT))
			u.gvol = y.samples[map[i] - 1].gvol;
		if (!(x.flags & TABBY_BF_NOT_XM)) {
			u.depth = y.samples[map[i] - 1].depth;
			u.rate = y.samples[map[i] - 1].rate;
		}
		/* an MO3's form of the tuning and a MOD's volume byte past 64 only go with the whole record */
		if (s->tuning == TABBY_TUNING_MO3 && t->tuning != TABBY_TUNING_MO3) {
			*retuned |= u.tune != y.samples[map[i] - 1].tune || u.relnote != y.samples[map[i] - 1].relnote;
			u.tune = y.samples[map[i] - 1].tune;
			u.relnote = y.samples[map[i] - 1].relnote;
		}
		/* Several of an XM's low tunings have the same C5 speed in whole Hz. A slot that has it
		 * already keeps its own. */
		if (!(x.flags & TABBY_BF_NOT_XM) && s->tuning == TABBY_TUNING_XM) {
			const struct tabby_bass_sample *const v = &y.samples[map[i] - 1];
			const int at = 128 * v->relnote + v->tune - 128;

			if (at != 128 * u.relnote + u.tune - 128 && tabby_xm_c5speed(at) == s->c5speed) {
				*retuned = 1;
				u.tune = v->tune;
				u.relnote = v->relnote;
			}
		}
		/* BASS leaves out the high half of an MTM's finetune byte, which its C5 speed doesn't show */
		if (s->tuning == TABBY_TUNING_MOD && s->mod_finetune > 15 && t->tuning == TABBY_TUNING_HZ) {
			u.tune = y.samples[map[i] - 1].tune;
			u.relnote = y.samples[map[i] - 1].relnote;
		}
		if (s->raw_volume > 64 && t->raw_volume != s->raw_volume && s->volume == t->volume)
			u.vol = y.samples[map[i] - 1].vol;
		if (!same_bass_sample(&u, &y.samples[map[i] - 1]))
			n = i + 1;
	}
	tabby_bass_free(&y);
	tabby_bass_free(&x);
	return n;
}

#define SLOTS 1024

static uint32_t neighbor(uint32_t n, uint32_t count)
{
	const uint32_t to = ((n - 1) ^ 1) + 1;

	return to <= count ? to : n;
}

/* The song's samples in other slots, sent there by the host: a slot in front, which goes again,
 * neighbors that trade places and trade back, and a copy of each one after the last. Each keeps
 * its pitch and the rest, and in the end the song is the import. */
static void move_slots(const char *path, const struct tabby_song *a, struct tabby_song *b, int ruleset, const char *r, int way)
{
	static const char *const what[] = { "a slot in front", "without it", "a trade", "a trade back", "copies" };
	static uint32_t from[SLOTS], map[SLOTS];
	const uint32_t count = tabby_song_bank_count(a->bank);
	const char *how = way == SEND_WHOLE ? "whole" : "plain";
	tabby_edit *e;
	uint32_t n;
	int step, error, retuned;

	/* a number past the bank would name one of the new slots */
	for (step = names_missing(a) ? 2 : 0; step < (names_missing(a) ? 4 : 5); step++) {
		CHECK(tabby_edit_begin(&e, b->sequence) == TABBY_SONG_OK, "%s", path);
		if (step < 2) {
			for (n = 0; n < count + !step; n++)
				from[n] = step ? n + 2 : n;
			tabby_edit_map_samples(e, from, n, 1);
		}
		for (n = 1; n <= count; n++) {
			map[n - 1] = step == 0 ? n + 1 : step == 2 ? neighbor(n, count) : step == 4 ? count + n : n;
			if (step == 0 || step == 4)
				send_sample(e, a->bank, n, map[n - 1], way);
			else if (step == 2 || step == 3)
				send_sample(e, b->bank, n, neighbor(n, count), way);
		}
		error = tabby_edit_apply(e, NULL, NULL, NULL);
		CHECK(error == TABBY_SONG_OK, "%s %s: %s gave %d", path, r, what[step], error);
		if (error != TABBY_SONG_OK)
			return;
		n = other_record(a, b, ruleset, map, &retuned);
		CHECK(!retuned || way != SEND_WHOLE, "%s %s: another pitch after %s", path, r, what[step]);
		CHECK(!n, "%s %s: sample %u after %s, sent %s", path, r, (unsigned)n, what[step], how);
		CHECK(step == 2 || retuned || starts_alike(a, b, ruleset), "%s %s: the song after %s, sent %s", path, r, what[step], how);
	}
}

/* The settings, channels, macros and message of one song into another */
static void send_settings(tabby_edit *e, const struct tabby_song *a)
{
	const tabby_song_sequence *q = a->sequence;
	size_t length;
	const char *message = tabby_song_sequence_message(q, &length);
	int n;

	*tabby_edit_settings(e) = q->settings;
	for (n = 0; n < TABBY_SONG_CHANNELS; n++)
		*tabby_edit_channel(e, n) = q->channels[n];
	memcpy(tabby_edit_macros(e), q->macros, sizeof(q->macros));
	tabby_edit_message(e, message, length);
}

/* Whether a pattern of an IT file has a byte on a channel whose cells show nothing. BASS counts
 * the channel, as long as the pattern stays as it is. */
static int hides_channels(const tabby_song_sequence *q)
{
	uint32_t p, c;
	int32_t r;

	for (p = 0; q->profile.format == TABBY_SONG_FORMAT_IT && p < tabby_song_sequence_pattern_slots(q); p++) {
		uint64_t shown = 0;
		struct tabby_song_cell cell;

		for (r = 0; r < tabby_song_pattern_rows(q, p); r++)
			for (c = 0; c < 64; c++) {
				tabby_song_cell_get(q, p, (uint32_t)r, c, &cell);
				if (cell.instrument || cell.type[1] != TABBY_CMD_NONE)
					shown |= (uint64_t)1 << c;
			}
		if (q->patterns[p].written & ~shown)
			return 1;
	}
	return 0;
}

/* The whole song sent again: over itself, or with wipe over one that has no samples and whose
 * patterns, orders and settings are others */
static void resend_song(const char *path, const struct tabby_song *a, struct tabby_song *b, int ruleset, const char *r, int way,
	int wipe)
{
	static uint32_t map[SLOTS];
	const uint32_t count = tabby_song_bank_count(a->bank);
	const char *what = wipe ? "rebuilt" : "sent again", *how = way == SEND_WHOLE ? "whole" : "plain";
	tabby_edit *e;
	uint32_t n, p;
	int error, retuned;

	/* a pattern stored with 0 rows is something no edit makes */
	for (p = 0; p < tabby_song_sequence_pattern_slots(a->sequence); p++)
		if (tabby_song_pattern_rows(a->sequence, p) == 0)
			return;
	if (wipe && hides_channels(a->sequence))
		return;
	if (wipe) {
		struct tabby_song_settings *st;

		wreck(b->sequence);
		tabby_edit_begin(&e, b->sequence);
		tabby_edit_map_samples(e, NULL, 0, 0);
		st = tabby_edit_settings(e);
		st->speed = st->speed == 9 ? 8 : 9;
		st->tempo = st->tempo == 99 ? 98 : 99;
		st->global_volume = st->global_volume == 70 ? 72 : 70;
		st->mixing_volume = st->mixing_volume == 71 ? 73 : 71;
		st->pan_separation = st->pan_separation == 72 ? 74 : 72;
		st->restart = 0;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && !tabby_song_bank_count(b->bank), "%s: wiping", path);
	}
	tabby_edit_begin(&e, b->sequence);
	for (n = 1; n <= count; n++) {
		send_sample(e, a->bank, n, n, way);
		map[n - 1] = n;
	}
	for (n = 1; a->instruments && n <= tabby_song_instruments_count(a->instruments); n++)
		if (tabby_song_instruments_get(a->instruments, n))
			*tabby_edit_instrument(e, n) = *tabby_song_instruments_get(a->instruments, n);
	send_settings(e, a);
	error = tabby_edit_apply(e, NULL, NULL, NULL);
	CHECK(error == TABBY_SONG_OK, "%s %s: the song %s, %s, gave %d", path, r, what, how, error);
	if (error != TABBY_SONG_OK)
		return;
	CHECK(restore(b->sequence, a->sequence) == TABBY_SONG_OK, "%s: restore", path);
	n = other_record(a, b, ruleset, map, &retuned);
	CHECK(!retuned || way != SEND_WHOLE, "%s %s: another pitch in the song %s", path, r, what);
	CHECK(!n, "%s %s: sample %u of the song %s, %s", path, r, (unsigned)n, what, how);
	CHECK(retuned || starts_alike(a, b, ruleset), "%s %s: the song %s, %s", path, r, what, how);
}

/* An MO3 sample's record in a new slot, and what becomes of the form of its tuning */
static void copy_own_tuning(const char *path, struct tabby_song *b, const char *r)
{
	const struct tabby_song_sample was = tabby_song_bank_count(b->bank) ? *tabby_song_bank_sample(b->bank, 1)
		: (struct tabby_song_sample){ 0 };
	const uint32_t to = tabby_song_bank_count(b->bank) + 1;
	const struct tabby_song_sample *now;
	struct tabby_song_sample *t;
	tabby_edit *e;
	int k;

	if (was.tuning != TABBY_TUNING_MO3)
		return;
	/* as it is, with a C5 speed that the word doesn't give, and from an MO3 of another kind */
	for (k = 0; k < 3; k++) {
		tabby_edit_begin(&e, b->sequence);
		t = tabby_edit_sample(e, to + (uint32_t)k);
		*t = was;
		if (k == 1)
			t->c5speed = was.c5speed / 2 + 1000;
		if (k == 2)
			t->made_from = was.made_from == TABBY_SONG_FORMAT_XM ? TABBY_SONG_FORMAT_IT : TABBY_SONG_FORMAT_XM;
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s %s: an MO3's record %d in a new slot", path, r, k);
		now = tabby_song_bank_sample(b->bank, to + (uint32_t)k);
		CHECK(now->c5speed == (k == 1 ? was.c5speed / 2 + 1000 : was.c5speed) && now->tuning == (k ? TABBY_TUNING_HZ : TABBY_TUNING_MO3)
			&& (k || (now->mo3_word == was.mo3_word && now->mo3_transpose == was.mo3_transpose)),
			"%s %s: record %d: form %d, %u Hz", path, r, k, now->tuning, (unsigned)now->c5speed);
	}
	/* and the slots go again */
	tabby_edit_begin(&e, b->sequence);
	{
		static uint32_t from[SLOTS];
		uint32_t n;

		for (n = 0; n < to - 1; n++)
			from[n] = n + 1;
		tabby_edit_map_samples(e, from, to - 1, 0);
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s %s: without the copies", path, r);
}

/* What an import gives can be sent back in an edit, anywhere in the song. Three things can't be
 * the same by rule:
 * - The form that an MO3 stores its tunings in goes with the whole record. A sample sent to another
 *   slot with only the C5 speed can have another pitch under the BASS rules, and there the sound
 *   isn't compared.
 * - An IT's pattern can have bytes on a channel whose cells show nothing, which BASS counts and a
 *   cell can't say. Such a song is only sent over itself, not rebuilt.
 * - After a key off in instrument mode, BASS 1.8 can take sample 1, or one of the next instrument's, for
 *   the playing one, so a slot in front of the samples changes what it plays. The files given here
 *   don't have that. */
static void resend(int n, char **files)
{
	unsigned long songs = 0;
	int i, k, m, way;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *p = open_song(files[i], rules[k].ruleset, 0, &a);

			if (!p)
				continue;
			tabby_player_destroy(p);
			if (tabby_song_bank_count(a.bank) > SLOTS / 2 - 2) {
				tabby_song_release(&a);
				continue;
			}
			songs++;
			for (way = 0; way < SEND_WAYS; way++)
				for (m = 0; m < 3; m++) {
					if (import(files[i], rules[k].ruleset, NULL, &b) != TABBY_SONG_OK)
						continue;
					if (m == 0)
						copy_own_tuning(files[i], &b, rules[k].name);
					if (m == 2)
						move_slots(files[i], &a, &b, rules[k].ruleset, rules[k].name, way);
					else
						resend_song(files[i], &a, &b, rules[k].ruleset, rules[k].name, way, m);
					tabby_song_release(&b);
				}
			tabby_song_release(&a);
		}
	if (!bad)
		printf("     %lu songs\n", songs);
}

/* The byte the sample's format stores for a volume */
static int stored_volume(int origin, int volume)
{
	const int v = origin == TABBY_SONG_FORMAT_FAR ? volume / 16 : origin == TABBY_SONG_FORMAT_PSM ? (volume - 1) / 2
		: origin == TABBY_SONG_FORMAT_ULT || origin == TABBY_SONG_FORMAT_MDL ? volume : volume / 4;
	const int most = origin == TABBY_SONG_FORMAT_MOD || origin == TABBY_SONG_FORMAT_XM || origin == TABBY_SONG_FORMAT_MO3
		|| origin == TABBY_SONG_FORMAT_PSM16 || origin == TABBY_SONG_FORMAT_669 || origin == TABBY_SONG_FORMAT_OKT ? 64 : 255;

	return v < most ? v : most;
}

/* A song of one note on a full-scale square wave, with nothing turned down */
static void loud_song(struct tabby_song *song, int ruleset, const char *r)
{
	int16_t *d;
	tabby_edit *e;
	uint32_t f;

	instrument_song(song, ruleset);
	EDIT_SONG(song->sequence, (st->global_volume = 128, st->mixing_volume = 128, ch->volume = 64));
	EDIT_INSTRUMENT(*song, 1, in->global_volume = 128);
	tabby_edit_begin(&e, song->sequence);
	d = (int16_t *)tabby_edit_sample_data(e, 1, RAMP, TABBY_DATA_16BIT);
	for (f = 0; f < RAMP; f++)
		d[f] = f / 50 % 2 ? 32767 : -32768;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the square wave", r);
}

static void set_volume(struct tabby_song *song, uint16_t volume, int want, const char *what)
{
	tabby_edit *e;
	int err;

	tabby_edit_begin(&e, song->sequence);
	tabby_edit_sample(e, 1)->volume = volume;
	err = tabby_edit_apply(e, NULL, NULL, NULL);
	CHECK(err == want, "%s: volume %d gave %d", what, volume, err);
}

static void volumes(int n, char **files)
{
	static uint8_t state[1 << 20];
	static uint32_t map[200];
	unsigned long songs = 0, past = 0;
	size_t j;
	int i, k, m;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b, it[2];
			tabby_player *p = open_song(files[i], rules[k].ruleset, 0, &a);
			uint32_t count, s, top = 0;

			if (!p)
				continue;
			tabby_player_destroy(p);
			count = tabby_song_bank_count(a.bank);
			if (!count || count > 200) {
				tabby_song_release(&a);
				continue;
			}
			songs++;
			for (s = 1; s <= count; s++) {
				const struct tabby_song_sample *t = tabby_song_bank_sample(a.bank, s);

				past += t->volume > 256;
				map[s - 1] = s;
				if (t->data && (!top || t->volume > tabby_song_bank_sample(a.bank, top)->volume))
					top = s;
			}
			/* the loudest with a waveform, copied into an IT: a held note there is as loud as IT's loudest */
			for (m = 0; m < 2 && top; m++) {
				tabby_edit *e;

				ramp_song(&it[m], rules[k].ruleset);
				tabby_edit_begin(&e, it[m].sequence);
				send_sample(e, a.bank, top, 1, SEND_WHOLE);
				if (m && tabby_edit_sample(e, 1)->volume > 256)
					tabby_edit_sample(e, 1)->volume = 256;
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: copying sample %u", files[i], (unsigned)top);
			}
			if (top) {
				CHECK(tabby_song_bank_sample(it[0].bank, 1)->volume == tabby_song_bank_sample(a.bank, top)->volume
					&& starts_alike(&it[0], &it[1], rules[k].ruleset), "%s %s: the copy in an IT", files[i], rules[k].name);
				tabby_song_release(&it[0]);
				tabby_song_release(&it[1]);
			}
			/* each volume edited into the song, against the same record without an edit */
			for (j = 0; j < LOUD && top && !bad; j++) {
				tabby_edit *e;
				struct tabby_song_sample *t;

				import(files[i], rules[k].ruleset, NULL, &b);
				tabby_edit_begin(&e, b.sequence);
				tabby_edit_sample(e, top)->volume = loud[j];
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: volume %d", files[i], loud[j]);
				t = &a.bank->samples[top - 1];
				if (t->volume != loud[j])
					t->raw_volume = (uint8_t)stored_volume(t->origin, loud[j]);
				t->volume = loud[j];
				CHECK(!other_sample(&a, &b, map) && t->raw_volume == b.bank->samples[top - 1].raw_volume && starts_alike(&a, &b, rules[k].ruleset), "%s %s: volume %d in the song", files[i],
					rules[k].name, loud[j]);
				tabby_song_release(&b);
			}
			tabby_song_release(&a);
		}
	/* a held note with everything at its loudest */
	for (k = 0; k < RULES && !bad; k++)
		for (j = 0; j < LOUD; j++) {
			struct tabby_song song[2];
			tabby_player *p[2], *late;
			struct tabby_player_voice v[2];
			size_t size;

			for (m = 0; m < 2; m++) {
				loud_song(&song[m], rules[k].ruleset, rules[k].name);
				set_volume(&song[m], m ? 256 : loud[j], TABBY_SONG_OK, rules[k].name);
				p[m] = player_on(&song[m], rules[k].ruleset, 0, NULL);
			}
			for (m = 0; m < 20; m++)
				CHECK(same_call(p[0], p[1], 1024), "%s: volume %d isn't 256 in call %d", rules[k].name, loud[j], m);
			for (m = 0; m < 2; m++)
				CHECK(look(p[m], &v[m], 1) == 1, "%s: the held note", rules[k].name);
			CHECK(v[0].volume == 64 && v[0].final_volume == v[1].final_volume && v[0].final_volume > 0 && v[0].final_volume <= 65535,
				"%s: volume %d: %d, final %d", rules[k].name, loud[j], v[0].volume, v[0].final_volume);
			/* a state holds the voice's volume */
			if (!k) {
				size = tabby_player_save_state(p[0], state, sizeof(state));
				late = player_on(&song[0], rules[k].ruleset, 0, NULL);
				CHECK(size && tabby_player_load_state(late, state, size) == TABBY_PLAYER_OK, "a state at volume %d", loud[j]);
				for (m = 0; m < 20; m++)
					CHECK(same_call(p[0], late, 1024), "after the state at volume %d", loud[j]);
				tabby_player_destroy(late);
			}
			for (m = 0; m < 2; m++) {
				tabby_player_destroy(p[m]);
				tabby_song_release(&song[m]);
			}
		}
	/* past what any import gives */
	{
		struct tabby_song song;

		loud_song(&song, TABBY_SONG_RULES_IT, "it");
		set_volume(&song, 4081, TABBY_SONG_ERR_ARGUMENT, "it");
		set_volume(&song, 65535, TABBY_SONG_ERR_ARGUMENT, "it");
		tabby_song_release(&song);
	}
	if (!bad)
		printf("     %lu songs, %lu samples past 256\n", songs, past);
}

/* ------------------------------------------------------------------------ */
/* Threads: two players on one song, each rendered by a thread of its own at
 * the same time, while this thread stages and prepares, commits under the
 * lock, and makes and destroys more players */

#ifdef RT_THREADS
static pthread_rwlock_t lock = PTHREAD_RWLOCK_INITIALIZER;
static int quit;

static void write_lock(void *user)
{
	(void)user;
	pthread_rwlock_wrlock(&lock);
}

static void unlock(void *user)
{
	(void)user;
	pthread_rwlock_unlock(&lock);
}

static void *render_thread(void *arg)
{
	tabby_player *p = arg;
	float buf[2 * 256];
	int stop = 0;

	while (!stop) {
		pthread_rwlock_rdlock(&lock);
		stop = quit;
		if (tabby_player_render(p, buf, 256, TABBY_PLAYER_FLOAT) < 256)
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		pthread_rwlock_unlock(&lock);
	}
	return NULL;
}

static void threads(int n, char **files)
{
	static const int sets[] = { TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18, TABBY_SONG_RULES_IT };
	unsigned long edits = 0, pairs[3][3] = { { 0 } };
	int i, m, k;

	for (i = 0; i < n && !bad; i++) {
		/* every pair of rule sets, in either order, comes once in nine files */
		const int a = i % 3, b = i / 3 % 3;
		struct tabby_song song;
		tabby_player *p[2], *extra;
		pthread_t t[2];

		if (import(files[i], sets[a], NULL, &song) != TABBY_SONG_OK)
			continue;
		/* the bank has the edge records of these two; any others are made while they
		 * may be rendering, by the players below */
		p[0] = player_on(&song, sets[a], -1, NULL);
		p[1] = player_on(&song, sets[b], -1, NULL);
		if (!p[0] || !p[1]) {
			tabby_player_destroy(p[0]);
			tabby_player_destroy(p[1]);
			tabby_song_release(&song);
			continue;
		}
		pairs[a][b]++;
		quit = 0;
		for (k = 0; k < 2; k++)
			pthread_create(&t[k], NULL, render_thread, p[k]);
		for (m = 0; m < 30; m++) {
			tabby_edit *e = NULL;

			if (m % 10 == 3) {
				extra = player_on(&song, sets[(a + 1 + m / 10) % 3], 0, NULL);
				tabby_player_destroy(extra);
			}
			if (random_edit(&e, song.sequence) == 0) {
				tabby_edit_apply(e, write_lock, unlock, NULL);
				edits++;
			}
			/* the thing a tracker does all the time */
			{
				struct tabby_song_cell c;

				tabby_song_cell_get(song.sequence, 0, 0, 0, &c);
			}
		}
		pthread_rwlock_wrlock(&lock);
		quit = 1;
		pthread_rwlock_unlock(&lock);
		for (k = 0; k < 2; k++)
			pthread_join(t[k], NULL);
		tabby_player_destroy(p[0]);
		tabby_player_destroy(p[1]);
		tabby_song_release(&song);
	}
	for (m = 0; m < 9 && n >= 9 && !bad; m++)
		CHECK(pairs[m / 3][m % 3] > 0, "rule sets %d and %d didn't play together", sets[m / 3], sets[m % 3]);
	printf("     %lu edits beside two renders; files per pair of rule sets:", edits);
	for (m = 0; m < 9; m++)
		printf(" %lu", pairs[m / 3][m % 3]);
	printf("\n");
}

static void *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	static unsigned char at[1 << 24];
	void *d;

	if (!f)
		return NULL;
	*size = fread(at, 1, sizeof(at), f);
	fclose(f);
	d = malloc(*size + 1);
	return d ? memcpy(d, at, *size) : NULL;
}

/* A player, and maybe a pool that follows it, for one thread */
struct lt_side { tabby_player *p; tabby_preview *pool; };

static void *lt_render(void *arg)
{
	struct lt_side *s = arg;
	float buf[2 * 256];
	int stop = 0;

	while (!stop) {
		pthread_rwlock_rdlock(&lock);
		stop = quit;
		if (tabby_player_render(s->p, buf, 256, TABBY_PLAYER_FLOAT) < 256)
			tabby_player_seek(s->p, 0, 0, TABBY_SEEK_RESET);
		if (s->pool)
			tabby_preview_render(s->pool, buf, 256, TABBY_PLAYER_FLOAT);
		pthread_rwlock_unlock(&lock);
	}
	return NULL;
}

static unsigned long lt_kept, lt_stopped, lt_lent, lt_edits, lt_changed;

/* Lets go of these points wherever the bank has them; 1 if it had */
static int lt_go(const tabby_song_sequence *q, const void *points, int how)
{
	tabby_song_bank *b = tabby_song_sequence_bank(q);
	uint32_t i;
	int had = 0;

	pthread_rwlock_wrlock(&lock);
	for (i = 1; i <= tabby_song_bank_count(b); i++)
		if (tabby_song_bank_ownership(b, i) == TABBY_POINTS_BORROWED && tabby_song_bank_sample(b, i)->data == points) {
			tabby_song_bank_let_go(b, i, how);
			had = 1;
		}
	pthread_rwlock_unlock(&lock);
	return had;
}

static void lt_note(struct lt_side *s, const tabby_song_sequence *q)
{
	struct tabby_note n;
	uint32_t id, count = tabby_song_bank_count(tabby_song_sequence_bank(q));

	memset(&n, 0, sizeof(n));
	n.size = sizeof(n);
	n.channel = TABBY_LANE_AUTO;
	n.cell.note = (uint16_t)(TABBY_NOTE_FIRST + 40 + draw() % 40);
	n.cell.instrument = (uint16_t)(1 + draw() % (count ? count : 1));
	pthread_rwlock_wrlock(&lock);
	tabby_preview_note_on(s->pool, &n, &id);
	pthread_rwlock_unlock(&lock);
}

/* Lent sample points taken back, changed, and lent again on this thread, with random edits in
 * between, while two others render: a player with a preview pool that follows it, and a second
 * player on the same song */
static void let_go_threads(int n, char **files)
{
	static const int sets[] = { TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18, TABBY_SONG_RULES_IT };
	int i, m, k, songs = 0;

	for (i = 0; i < n && !bad; i++) {
		const int a = i % 3, b = i / 3 % 3;
		struct tabby_song plain, song;
		struct tabby_preview_options vo;
		struct tabby_song_options so;
		struct lender l;
		struct lt_side s[2];
		pthread_t t[2];
		size_t size = 0;
		void *d = read_file(files[i], &size);

		tabby_song_options_default(&so);
		so.ruleset = sets[a];
		if (!d || tabby_song_import(d, size, &so, &plain) != TABBY_SONG_OK) {
			free(d);
			continue;
		}
		if (lender_make(&l, plain.bank) != 0)
			abort();
		tabby_song_release(&plain);
		so.borrow = lender_borrow;
		so.borrow_user = &l;
		CHECK(tabby_song_import(d, size, &so, &song) == TABBY_SONG_OK, "%s: lent", files[i]);
		free(d);
		memset(s, 0, sizeof(s));
		s[0].p = player_on(&song, sets[a], -1, NULL);
		s[1].p = player_on(&song, sets[b], -1, NULL);
		tabby_preview_options_default(&vo);
		vo.ruleset = sets[a];
		vo.voices = 8;
		if (!s[0].p || !s[1].p || tabby_preview_create(&s[0].pool, &vo) != TABBY_PLAYER_OK || !l.count)
			goto next;
		tabby_preview_follow(s[0].pool, s[0].p);
		songs++;
		quit = 0;
		for (k = 0; k < 2; k++)
			pthread_create(&t[k], NULL, lt_render, &s[k]);
		for (m = 0; m < 40; m++) {
			struct lent_sample *p = &l.s[draw() % l.count];
			const uint32_t have = tabby_song_bank_count(tabby_song_sequence_bank(song.sequence));
			const uint32_t flags = (p->flags & TABBY_SAMPLE_16BIT ? TABBY_DATA_16BIT : 0)
				| (p->flags & TABBY_SAMPLE_STEREO ? TABBY_DATA_STEREO : 0);
			const int how = draw() % 2 ? TABBY_LET_GO_STOP : TABBY_LET_GO_KEEP;
			tabby_edit *e;

			lt_note(&s[0], song.sequence);
			if (draw() % 4 == 0) {
				if (random_edit(&e, song.sequence) == 0 && tabby_edit_apply(e, write_lock, unlock, NULL) == TABBY_SONG_OK)
					lt_edits++;
				tabby_preview_collect(s[0].pool);
				continue;
			}
			if (!p->points)
				continue;
			if (draw() % 3 == 0) {
				/* taken back and changed, and the sample stays silent */
				if (lt_go(song.sequence, p->points, how))
					how == TABBY_LET_GO_STOP ? lt_stopped++ : lt_kept++;
				lender_change(&l, (uint32_t)(p - l.s) + 1), lt_changed++;
				continue;
			}
			/* changed in place: prepare, let go, change, commit */
			if (tabby_edit_begin(&e, song.sequence) != TABBY_SONG_OK)
				abort();
			tabby_edit_sample_borrow(e, 1 + draw() % (have ? have : 1), p->points, p->frames, flags);
			if (tabby_edit_prepare(e) == TABBY_SONG_OK) {
				if (lt_go(song.sequence, p->points, how))
					how == TABBY_LET_GO_STOP ? lt_stopped++ : lt_kept++;
				lender_change(&l, (uint32_t)(p - l.s) + 1), lt_changed++;
				pthread_rwlock_wrlock(&lock);
				tabby_edit_commit(e);
				pthread_rwlock_unlock(&lock);
				lt_lent++;
			}
			tabby_edit_end(e);
		}
		pthread_rwlock_wrlock(&lock);
		quit = 1;
		pthread_rwlock_unlock(&lock);
		for (k = 0; k < 2; k++)
			pthread_join(t[k], NULL);
next:
		tabby_preview_destroy(s[0].pool);
		for (k = 0; k < 2; k++)
			tabby_player_destroy(s[k].p);
		tabby_song_release(&song);
		lender_free(&l);
	}
	CHECK(songs && lt_kept && lt_stopped && lt_lent, "%d songs, %lu and %lu let go, %lu lent again", songs, lt_kept, lt_stopped,
		lt_lent);
	printf("     %d songs: %lu let go and kept, %lu stopped, %lu changed, %lu lent again, %lu random edits\n", songs, lt_kept,
		lt_stopped, lt_changed, lt_lent, lt_edits);
}
#endif

/* ------------------------------------------------------------------------ */
/* One IT cell in the source form (SPEC-edit 3.4) */

static const char *const format_names[] = {
	"none", "it", "s3m", "xm", "mod", "mo3", "mtm", "669", "stm", "okt", "ult", "far", "mdl", "psm", "psm16",
};

/* A pattern staged in the source form, and what the cells read as */
struct cell_song {
	struct tabby_song song;
	tabby_song_sequence *q;
	int format, from;           /* from: the format whose commands it has */
	const char *name;
	tabby_edit *e;
	struct tabby_song_cell *grid;
	uint32_t pattern, rows;
	struct tabby_song_mem mem;
	unsigned long same, differs, none;
};

static int whole_pattern(const struct cell_song *s)
{
	return s->format == TABBY_SONG_FORMAT_669 || s->format == TABBY_SONG_FORMAT_STM
		|| (s->format == TABBY_SONG_FORMAT_MTM && tabby_itr_mtm_break_row(s->q, s->pattern, s->rows) >= 0);
}

/* The grid's IT form, by the conversion the player uses */
static int read_grid(struct cell_song *s, struct tabby_itr_pattern *out)
{
	struct tabby_song_pattern stored;

	memset(&stored, 0, sizeof(stored));
	stored.rows = (int32_t)s->rows;
	stored.width = 64;
	stored.cells = s->grid;
	stored.edited = 1;
	return tabby_itr_derive_stored(s->q, s->pattern, &stored, &s->mem, out);
}

static struct tabby_song_cell read_cell(struct cell_song *s, const struct tabby_song_cell *c, uint32_t row, uint32_t channel)
{
	struct tabby_song_cell out;
	struct tabby_itr_cell cell;

	if (whole_pattern(s)) {
		struct tabby_song_cell *at = &s->grid[(size_t)row * 64 + channel], was = *at;
		struct tabby_itr_pattern pat;

		*at = *c;
		read_grid(s, &pat);
		*at = was;
		tabby_itr_to_cell(&pat.cells[(size_t)row * pat.width + channel], &out);
		tabby_itr_free_pattern(&s->mem, &pat);
	} else {
		tabby_itr_source_cell(s->q, c, channel, &cell);
		tabby_itr_to_cell(&cell, &out);
	}
	return out;
}

/* BASS's cells without the commands it has nothing for. In the source form when source is set. */
static struct tabby_bass_cell bass_reads(const struct cell_song *s, const struct tabby_song_cell *c, int source)
{
	struct tabby_bass_kind kind;
	struct tabby_bass_cell b;
	int i, n = 0;

	tabby_bass_kind_of(s->q, &kind);
	if (source)
		tabby_bass_source_cell(&kind, c, &b);
	else
		tabby_bass_note_cell(&kind, c, &b);
	for (i = 0; i < b.count; i++)
		if (b.cmd[i] <= 50) {
			b.cmd[n] = b.cmd[i];
			b.param[n++] = b.param[i];
		}
	b.count = (uint8_t)n;
	return b;
}

static int bass_agrees(const struct cell_song *s, const struct tabby_song_cell *source, const struct tabby_song_cell *it)
{
	const struct tabby_bass_cell a = bass_reads(s, source, 1), b = bass_reads(s, it, 0);

	return bass_cells_equal(&a, &b);
}

static int reads_equal(const struct tabby_song_cell *a, const struct tabby_song_cell *b, int effect_param)
{
	return a->note == b->note && a->instrument == b->instrument && a->type[0] == b->type[0] && a->type[1] == b->type[1]
		&& (!a->type[0] || a->param[0] == b->param[0]) && (!effect_param || a->param[1] == b->param[1]);
}

static void print_cell(const char *what, const struct tabby_song_cell *c)
{
	int i;

	fprintf(stderr, "   %s note %d ins %d", what, c->note, c->instrument);
	for (i = 0; i < 4; i++)
		if (c->type[i] || c->param[i])
			fprintf(stderr, "  %x:%02x", c->type[i], c->param[i]);
	fprintf(stderr, "\n");
}

static void complain(const struct cell_song *s, const char *what, const struct tabby_song_cell *it, const struct tabby_song_cell *got,
	const struct tabby_song_cell *from, int r)
{
	static int said;

	bad++;
	if (said++ > 40)
		return;
	fprintf(stderr, "FAIL %s: %s, result %d\n", s->name, what, r);
	print_cell("asked for", it);
	print_cell("written  ", got);
	if (from)
		print_cell("source   ", from);
}

/* Whether BASS plays something of its own for the source form of this cell: SPEC-edit 3.4's
 * table of result 1, XM's fastest tone portamento in the volume column, 240 where IT's is 255, and an
 * e or f without a parameter, which an MO3 made from XM can have beside a G */
static int may_differ(const struct cell_song *s, const struct tabby_song_cell *it)
{
	const unsigned fx = it->type[1];
	const int p = it->param[1], x = p >> 4;

	if (s->from == TABBY_SONG_FORMAT_XM && it->type[0] == TABBY_CMD_IT_TONE_PORTAMENTO && it->param[0] == 9)
		return 1;
	if (s->from == TABBY_SONG_FORMAT_XM && s->format == TABBY_SONG_FORMAT_MO3 && fx == TABBY_CMD_IT_LETTER('G') && !it->param[0]
	    && (it->type[0] == TABBY_CMD_IT_PITCH_DOWN || it->type[0] == TABBY_CMD_IT_PITCH_UP))
		return 1;
	if (s->format == TABBY_SONG_FORMAT_XM)
		return it->note == TABBY_NOTE_CUT || it->note == TABBY_NOTE_FADE || fx == TABBY_CMD_IT_LETTER('N') || fx == TABBY_CMD_IT_LETTER('Y')
			|| fx == TABBY_CMD_IT_LETTER('Z') || (fx == TABBY_CMD_IT_LETTER('M') && p <= 64)
			|| (fx == TABBY_CMD_IT_LETTER('S') && (x == 5 || x == 6 || x == 7 || x == 9 || x == 10));
	if (s->format == TABBY_SONG_FORMAT_MOD || s->format == TABBY_SONG_FORMAT_MTM)
		return fx == TABBY_CMD_IT_LETTER('A') && p == 0x20;
	if (s->format == TABBY_SONG_FORMAT_MO3)
		/* a fade is a track value that BASS doesn't take for a note off */
		return it->note == TABBY_NOTE_FADE || (fx == TABBY_CMD_IT_LETTER('M') && p > 64);
	return 0;
}

/* Writes it at a place that holds before, and checks what comes of it. from is the source cell it was read
 * from, or NULL for one made up. */
static int put_cell(struct cell_song *s, uint32_t row, uint32_t channel, const struct tabby_song_cell *before,
	const struct tabby_song_cell *it, const struct tabby_song_cell *from)
{
	struct tabby_song_cell *at = &s->grid[(size_t)row * 64 + channel], got, read;
	int r;

	*at = *before;
	r = tabby_edit_it_cell(s->e, s->pattern, row, channel, it);
	got = *at;
	*at = *before;
	if (r == TABBY_CELL_NO_SOURCE) {
		s->none++;
		if (memcmp(&got, before, sizeof(got)))
			complain(s, "the grid changed", it, &got, from, r);
		/* an A in a row without one puts a T beside it */
		if (from && !(s->format == TABBY_SONG_FORMAT_STM && it->type[1] == TABBY_CMD_IT_LETTER('A'))
		    && (!(tabby_song_sequence_rulesets(s->q) & (1u << TABBY_SONG_RULES_BASS20)) || bass_agrees(s, from, it)))
			complain(s, "a source cell BASS plays the same", it, &got, from, r);
		return r;
	}
	if (r != TABBY_CELL_SAME && r != TABBY_CELL_DIFFERS) {
		complain(s, "an error", it, &got, from, r);
		return r;
	}
	if (r == TABBY_CELL_SAME)
		s->same++;
	else
		s->differs++;
	read = read_cell(s, &got, row, channel);
	if (!reads_equal(&read, it, it->type[1] || (from && s->format != TABBY_SONG_FORMAT_MO3 && s->format != TABBY_SONG_FORMAT_ULT && s->format != TABBY_SONG_FORMAT_MDL
	    && s->format != TABBY_SONG_FORMAT_XM && s->format != TABBY_SONG_FORMAT_669)))
		complain(s, "it reads as another cell", it, &got, from, r);
	if (!tabby_song_cell_ok(&got, s->format, s->from, TABBY_FORM_SOURCE))
		complain(s, "not a cell of the format", it, &got, from, r);
	if (r == TABBY_CELL_DIFFERS && !may_differ(s, it))
		complain(s, "BASS should play it the same", it, &got, from, r);
	if (r == TABBY_CELL_SAME && tabby_song_cell_empty(before) && s->format != TABBY_SONG_FORMAT_669
	    && (tabby_song_sequence_rulesets(s->q) & (1u << TABBY_SONG_RULES_BASS20)) && !bass_agrees(s, &got, it))
		complain(s, "BASS plays it differently", it, &got, from, r);
	return r;
}

/* A note that only an MO3's own form has. BASS plays it, whatever the IT form shows. */
static int has_high_note(const struct cell_song *s, const struct tabby_song_cell *c)
{
	return s->format == TABBY_SONG_FORMAT_MO3 && c->note > TABBY_NOTE_LAST && c->note < 0xFF00
		&& (tabby_song_sequence_rulesets(s->q) & (1u << TABBY_SONG_RULES_BASS20)) != 0;
}

/* A source cell: its IT form written into an empty cell, and back over itself */
static void there_and_back(struct cell_song *s, const struct tabby_song_cell *c)
{
	const uint32_t row = s->rows - 1, channel = 1;
	struct tabby_song_cell *at = &s->grid[(size_t)row * 64 + channel], empty, it;
	int r, part;

	if (!tabby_song_cell_ok(c, s->format, s->from, TABBY_FORM_SOURCE))
		return;
	memset(&empty, 0, sizeof(empty));
	it = read_cell(s, c, row, channel);
	put_cell(s, row, channel, &empty, &it, c);
	*at = *c;
	r = tabby_edit_it_cell(s->e, s->pattern, row, channel, &it);
	if (r != (has_high_note(s, c) ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME) || memcmp(at, c, sizeof(*c)))
		complain(s, "its own IT form changed it", &it, at, c, r);
	/* another note, then another instrument: the commands stay as they're stored */
	for (part = 0; part < 2; part++) {
		struct tabby_song_cell want = *c, typed;

		if (part)
			want.instrument = 7;
		else
			want.note = s->format == TABBY_SONG_FORMAT_MOD ? 428 : 61;
		typed = read_cell(s, &want, row, channel);
		if (typed.note == it.note && typed.instrument == it.instrument)
			continue;
		*at = *c;
		r = tabby_edit_it_cell(s->e, s->pattern, row, channel, &typed);
		if (r != (has_high_note(s, &want) ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME) || memcmp(at, &want, sizeof(want)))
			complain(s, part ? "a new instrument changed more" : "a new note changed more", &typed, at, c, r);
	}
	memset(at, 0, sizeof(*at));
}

static struct tabby_song_cell make_cell(int note, int ins, unsigned t0, int p0, unsigned t1, int p1)
{
	struct tabby_song_cell c;

	memset(&c, 0, sizeof(c));
	c.note = (uint16_t)note;
	c.instrument = (uint16_t)ins;
	c.type[0] = (uint16_t)t0;
	c.param[0] = (uint8_t)p0;
	c.type[1] = (uint16_t)t1;
	c.param[1] = (uint8_t)p1;
	return c;
}

/* What a rebind gives a song of three instruments, or of three samples in sample mode */
enum { OTHERS_SAME, OTHERS_FEWER, OTHERS_MORE, OTHERS_SWAPPED, OTHERS_KINDS };

/* The cell on row 8 of the channel whose note sounds */
enum { THEN_NOTHING, THEN_NOTE, THEN_NOTE_NUMBER, THEN_NUMBER, THEN_KINDS };

/* Number n of the set has the sound and settings of number which */
static void others_assets(tabby_song_sequence *q, int kind, int carry)
{
	const uint32_t count = kind == OTHERS_FEWER ? 2 : kind == OTHERS_MORE ? 4 : 3;
	tabby_edit *e;
	uint32_t n, f;

	tabby_edit_begin(&e, q);
	for (n = 1; n <= count; n++) {
		const uint32_t which = kind == OTHERS_SWAPPED && n > 1 ? 5 - n : n;
		struct tabby_song_sample *s = tabby_edit_sample(e, n);
		struct tabby_song_instrument *in = tabby_edit_instrument(e, n);
		int8_t *d = (int8_t *)tabby_edit_sample_data(e, n, 500 + 100 * which, 0);

		s->flags = TABBY_SAMPLE_LOOP;
		s->loop_end = 500 + 100 * which;
		s->volume = (uint16_t)(256 - 40 * which);
		s->global_volume = 64;
		for (f = 0; f < 500 + 100 * which; f++)
			d[f] = (int8_t)(f * (which + 1) % 120 - 60);
		for (f = 0; f < 120; f++)
			in->sample_map[f] = n;
		in->nna = 0;
		in->flags = TABBY_INS_ENV_ON | (carry ? TABBY_INS_ENV_CARRY : 0);
		in->env[0].nodes = 2;
		in->env[0].ticks[1] = (uint16_t)(200 + 10 * which);
		in->env[0].values[0] = 64;
		in->env[0].values[1] = (int8_t)(4 * which);
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "others: %u instruments", (unsigned)count);
}

/* A note on channel 1 in row 0 unless it's 0, cut in row 2 or not, then's cell in row 8, and a note on
 * channel 2 in row 16 */
static void others_cells(tabby_song_sequence *q, int number, int cut, int then, int late, int modes)
{
	const uint8_t order = 0;
	struct tabby_song_settings *st;
	struct tabby_song_cell *c;
	tabby_edit *e;
	int row;

	tabby_edit_begin(&e, q);
	c = tabby_edit_pattern(e, 0, 32, TABBY_FORM_IT);
	memset(c, 0, 32 * 64 * sizeof(*c));
	if (number)
		c[0] = make_cell(TABBY_NOTE_FIRST + 60, number, 0, 0, 0, 0);
	if (cut)
		c[2 * 64] = make_cell(TABBY_NOTE_CUT, 0, 0, 0, 0, 0);
	if (then == THEN_NOTE || then == THEN_NOTE_NUMBER)
		c[8 * 64] = make_cell(TABBY_NOTE_FIRST + 64, then == THEN_NOTE ? 0 : number, 0, 0, 0, 0);
	else if (then == THEN_NUMBER)
		c[8 * 64] = make_cell(TABBY_NOTE_NONE, number, 0, 0, 0, 0);
	if (late)
		c[16 * 64 + 1] = make_cell(TABBY_NOTE_FIRST + 55, late, 0, 0, 0, 0);
	/* both notes at one volume, whatever their samples have */
	for (row = 0; (modes & 8) && row < 16; row += 8) {
		c[row * 64].type[0] = TABBY_CMD_IT_VOLUME;
		c[row * 64].param[0] = 40;
	}
	tabby_edit_orders(e, &order, 1, TABBY_FORM_IT, 0);
	st = tabby_edit_settings(e);
	st->speed = 3;
	st->flags &= ~(uint32_t)(TABBY_SONG_COMPAT_GXX | TABBY_SONG_OLD_EFFECTS | TABBY_SONG_INSTRUMENTS);
	st->flags |= (modes & 1 ? TABBY_SONG_INSTRUMENTS : 0) | (modes & 2 ? TABBY_SONG_COMPAT_GXX : 0)
		| (modes & 4 ? TABBY_SONG_OLD_EFFECTS : 0);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "others: cells");
}

#define OTHERS_ROW 2646 /* 3 ticks at tempo 125 */

/* Plays rows 0 to 24, with rebinds to other's assets, if any, in the middle of rows 4 to 4 + times - 1.
 * With moves the instruments change places after that, and other is released first. */
static void others_play(struct tabby_song *song, struct tabby_song *other, int ruleset, int times, int moves, float *out,
	struct tabby_player_voice *v)
{
	struct tabby_player_snapshot s;
	tabby_player *p = player_on(song, ruleset, 0, NULL);
	int row;

	memset(v, 0, 128 * sizeof(*v));
	for (row = 0; p && row < 24; row++) {
		tabby_player_render(p, out + 2 * OTHERS_ROW * row, OTHERS_ROW / 2, TABBY_PLAYER_FLOAT);
		if (other && row >= 4 && row < 4 + times) {
			tabby_song_sequence_bind(song->sequence, other->instruments, other->bank);
			CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "others: rebind");
		}
		if (moves && row == 6) {
			static const uint32_t from[3] = { 3, 1, 2 };
			tabby_edit *e;

			if (other)
				tabby_song_release(other);
			tabby_edit_begin(&e, song->sequence);
			CHECK(tabby_edit_map_instruments(e, from, 3, 1) == TABBY_SONG_OK
				&& tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "others: the move");
		}
		tabby_player_render(p, out + 2 * (OTHERS_ROW * row + OTHERS_ROW / 2), OTHERS_ROW - OTHERS_ROW / 2, TABBY_PLAYER_FLOAT);
		if (row == 12)
			tabby_player_snapshot(p, &s, v, 128);
	}
	CHECK(p != NULL, "others: no player");
	tabby_player_destroy(p);
}

static void rebind_others(int n, char **files)
{
	enum { VALUES = 2 * 24 * OTHERS_ROW };
	static float want[VALUES], have[VALUES];
	static struct tabby_player_voice v[128], w[128];
	const size_t row = 2 * OTHERS_ROW * sizeof(float);
	int k, modes, carry, kind, then, times, number, ran = 0;

	(void)n;
	(void)files;
	for (k = 0; k < RULES; k++)
		for (modes = 0; modes < 8; modes++)
			for (carry = 0; carry < 2; carry++)
				for (kind = 0; kind < OTHERS_KINDS; kind++)
					for (number = 2; number < 4; number++)
						for (then = 0; then < THEN_KINDS && bad < 20; then++, ran++) {
							const int gone = kind == OTHERS_FEWER && number == 3;
							const int changes = gone || kind == OTHERS_SWAPPED;
							struct tabby_song song, other;
							struct tabby_song_options so;
							char what[120];

							snprintf(what, sizeof(what), "others: %s, modes %d, carry %d, kind %d, number %d, then %d",
								rules[k].name, modes, carry, kind, number, then);
							tabby_song_options_default(&so);
							so.ruleset = rules[k].ruleset;
							tabby_song_create_empty(&so, &song);
							tabby_song_create_empty(&so, &other);
							others_assets(song.sequence, OTHERS_SAME, carry);
							others_assets(other.sequence, kind, carry);
							others_cells(song.sequence, number, 0, then, 0, modes);
							others_play(&song, NULL, so.ruleset, 0, 0, want, w);
							others_play(&song, &other, so.ruleset, 1, 0, have, v);
							/* the note goes on as it was, up to the next cell */
							CHECK(!memcmp(want, have, 8 * row), "%s: the note changes", what);
							if (then == THEN_NOTHING || !changes)
								CHECK(!memcmp(want, have, sizeof(want)), "%s: the song changes", what);
							/* a note that starts later is one of the new instrument, or none */
							for (times = 1; times < 3; times++) {
								tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
								others_cells(song.sequence, 0, 0, THEN_NOTHING, number, modes);
								others_play(&song, NULL, so.ruleset, 0, 0, want, w);
								others_play(&song, &other, so.ruleset, times, 0, have, v);
								CHECK(!memcmp(want, have, sizeof(want)), "%s: a later note differs", what);
							}
							/* a note without a number is all of the new instrument, as when the song had it
							 * from the start; what's left of the old one fades out in row 8 */
							if (then == THEN_NOTE && !gone && !carry) {
								tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
								others_cells(song.sequence, number, 0, then, 0, modes | 8);
								others_play(&song, NULL, so.ruleset, 0, 0, want, w);
								tabby_song_release(&song);
								tabby_song_create_empty(&so, &song);
								others_assets(song.sequence, OTHERS_SAME, carry);
								others_cells(song.sequence, number, 0, then, 0, modes | 8);
								others_play(&song, &other, so.ruleset, 1, 0, have, v);
								CHECK(!memcmp(want + 9 * row / sizeof(float), have + 9 * row / sizeof(float), 15 * row),
									"%s: the note isn't all of the new instrument", what);
							}
							/* a channel whose note has ended keeps its instrument through both */
							if (!changes) {
								tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
								others_cells(song.sequence, number, 1, then, 0, modes);
								others_play(&song, NULL, so.ruleset, 0, 0, want, w);
								others_play(&song, &other, so.ruleset, 2, 0, have, v);
								CHECK(!memcmp(want, have, sizeof(want)), "%s: silent through two rebinds", what);
							}
							tabby_song_release(&other);
							tabby_song_release(&song);
							if (kind != OTHERS_SAME || rules[k].ruleset == TABBY_SONG_RULES_IT)
								continue;
							/* Instruments that move after a rebind, with their numbers in the cells. Under the
							 * IT rules a note from before the rebind keeps its old number then. */
							for (times = 0; times < 2; times++) {
								tabby_song_create_empty(&so, &song);
								tabby_song_create_empty(&so, &other);
								others_assets(song.sequence, OTHERS_SAME, carry);
								others_assets(other.sequence, OTHERS_SAME, carry);
								others_cells(song.sequence, number, 0, then, 0, modes);
								if (!times)
									tabby_song_release(&other);
								others_play(&song, times ? &other : NULL, so.ruleset, times, 1, times ? have : want, v);
								tabby_song_release(&song);
							}
							CHECK(!memcmp(want, have, sizeof(want)), "%s: a move after the rebind", what);
						}
	printf("     %d songs\n", ran);
}

/* Every source cell with one command, and pairs of them: all, or a few of each kind */
static void source_cells(struct cell_song *s, int all)
{
	const int f = s->format;
	unsigned base = 0, n = 0, v, k;
	int p, q, i;
	struct tabby_song_cell c;

	switch (f) {
	case TABBY_SONG_FORMAT_XM: base = TABBY_CMD_XM_FX; n = 37; break;
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM: base = TABBY_CMD_MOD_FX; n = 16; break;
	case TABBY_SONG_FORMAT_669: base = TABBY_CMD_669_FX; n = 16; break;
	case TABBY_SONG_FORMAT_STM: base = TABBY_CMD_STM_FX; n = 16; break;
	case TABBY_SONG_FORMAT_OKT: base = TABBY_CMD_OKT_FX; n = 36; break;
	case TABBY_SONG_FORMAT_ULT: base = TABBY_CMD_ULT_FX; n = 16; break;
	case TABBY_SONG_FORMAT_FAR: base = TABBY_CMD_FAR_FX; n = 16; break;
	case TABBY_SONG_FORMAT_MDL: base = TABBY_CMD_MDL_FX; n = 22; break;
	case TABBY_SONG_FORMAT_PSM:
	case TABBY_SONG_FORMAT_PSM16: base = TABBY_CMD_PSM_FX; n = 0x4C; break;
	case TABBY_SONG_FORMAT_MO3: base = TABBY_CMD_MO3 + 3; n = 51; break;
	}
	if (f == TABBY_SONG_FORMAT_S3M) {
		for (k = TABBY_CMD_IT_A; k <= TABBY_CMD_S3M_X; k++)
			for (p = 0; p < 256; p++) {
				if (k == TABBY_CMD_IT_LETTER('C') || k == TABBY_CMD_IT_LETTER('V') || k == TABBY_CMD_IT_LETTER('X') || k == TABBY_CMD_S3M_VOLUME)
					continue;
				for (i = 0; i < (all ? 131 : 3); i++) {
					const unsigned t = i == 0 ? 0 : i <= 65 ? TABBY_CMD_IT_VOLUME : TABBY_CMD_IT_PAN;

					c = make_cell(0, 0, all || !i ? t : i == 1 ? TABBY_CMD_IT_VOLUME : TABBY_CMD_IT_PAN,
						i ? (all ? (i - 1) % 65 : p % 65) : 0, k, p);
					there_and_back(s, &c);
				}
			}
		return;
	}
	for (k = 0; k < n; k++)
		for (p = 0; p < 256; p++) {
			c = make_cell(0, 0, 0, 0, base + k, p);
			if (f == TABBY_SONG_FORMAT_MO3) {
				static const unsigned before[6] = { 0, 52, 6, 7, 11, 15 };

				c = make_cell(0, 0, base + k, p, 0, 0);
				there_and_back(s, &c);
				for (v = 0; v < n; v++)
					for (i = all ? 0 : (int)(draw() % 6); i < 6; i += all ? 1 : 6)
						for (q = (int)(draw() % (all ? 17 : 211)); q < 256; q += all ? 17 : 211) {
							/* pairs, alone and after each of these */
							c = make_cell(0, 0, 0, 0, 0, 0);
							c.type[0] = (uint16_t)(before[i] ? TABBY_CMD_MO3 + before[i] : base + v);
							c.param[0] = (uint8_t)(before[i] == 52 ? 223 : before[i] ? p & 0x3F : q);
							c.type[1] = (uint16_t)(before[i] ? base + v : base + k);
							c.param[1] = (uint8_t)(before[i] ? q : p);
							if (before[i]) {
								c.type[2] = (uint16_t)(base + k);
								c.param[2] = (uint8_t)p;
							}
							there_and_back(s, &c);
						}
				continue;
			}
			there_and_back(s, &c);
			if (f == TABBY_SONG_FORMAT_XM) {
				for (v = TABBY_CMD_XM_VOLUME; v <= TABBY_CMD_XM_TONE_PORTAMENTO; v++)
					for (q = all ? 0 : (int)(draw() % 11); q < (v == TABBY_CMD_XM_VOLUME ? 65 : 16); q += all ? 1 : 11) {
						c = make_cell(0, 0, v, q, base + k, p);
						there_and_back(s, &c);
					}
			} else if (f == TABBY_SONG_FORMAT_ULT) {
				for (v = 0; v < 16; v++)
					for (q = all ? 0 : (int)(draw() % 61); q < 256; q += all ? 1 : 61) {
						c = make_cell(0, 0, base + v, q, base + k, p);
						there_and_back(s, &c);
					}
			} else if (f == TABBY_SONG_FORMAT_MDL) {
				for (v = 0; v < 22; v++)
					for (q = all ? 0 : (int)(draw() % 211); q < 256; q += all ? 1 : 211) {
						c = make_cell(0, 0, base + v, q, base + k, p);
						if ((p + q) % 3 == 0) {
							c.type[2] = TABBY_CMD_MDL_VOLUME;
							c.param[2] = (uint8_t)(1 + (p + q) % 255);
						}
						there_and_back(s, &c);
					}
			} else if (f == TABBY_SONG_FORMAT_PSM) {
				c = make_cell(0, 0, TABBY_CMD_PSM_VOLUME, p, base + k, p);
				there_and_back(s, &c);
			} else if (f == TABBY_SONG_FORMAT_PSM16 || f == TABBY_SONG_FORMAT_669 || f == TABBY_SONG_FORMAT_STM) {
				c = make_cell(0, 0, TABBY_CMD_IT_VOLUME, p % 65, base + k, p);
				there_and_back(s, &c);
			} else if (f == TABBY_SONG_FORMAT_FAR) {
				/* the break as well, once */
				c = make_cell(0, 0, TABBY_CMD_FAR_VOLUME, p, k ? base + k : TABBY_CMD_IT_LETTER('C'), 0);
				there_and_back(s, &c);
				for (q = 0; q < 256; q += 7) {
					c = make_cell(0, 0, TABBY_CMD_FAR_VOLUME, q, base + k, p);
					there_and_back(s, &c);
				}
			}
		}
	if (f == TABBY_SONG_FORMAT_XM)
		for (v = TABBY_CMD_XM_VOLUME; v <= TABBY_CMD_XM_TONE_PORTAMENTO; v++)
			for (q = 0; q < (v == TABBY_CMD_XM_VOLUME ? 65 : 16); q++) {
				c = make_cell(0, 0, v, q, 0, 0);
				there_and_back(s, &c);
			}
}

static const uint16_t it_volumes[13] = {
	TABBY_CMD_IT_VOLUME, TABBY_CMD_IT_PAN, TABBY_CMD_IT_FINE_VOLUME_UP, TABBY_CMD_IT_FINE_VOLUME_DOWN,
	TABBY_CMD_IT_VOLUME_SLIDE_UP, TABBY_CMD_IT_VOLUME_SLIDE_DOWN, TABBY_CMD_IT_PITCH_DOWN, TABBY_CMD_IT_PITCH_UP,
	TABBY_CMD_IT_TONE_PORTAMENTO, TABBY_CMD_IT_VIBRATO_DEPTH, TABBY_CMD_XM_VIBRATO_SPEED, TABBY_CMD_XM_PAN_SLIDE_LEFT,
	TABBY_CMD_XM_PAN_SLIDE_RIGHT,
};

static unsigned it_effect(unsigned k)
{
	return k == 0 ? 0 : k <= 26 ? TABBY_CMD_IT_A + k - 1 : k == 27 ? TABBY_CMD_XM_EFFECT(12) : k == 28 ? TABBY_CMD_XM_EFFECT(20)
		: k == 29 ? TABBY_CMD_XM_EFFECT(21) : k == 30 ? TABBY_CMD_IT_NOTE_SLIDE_UP : TABBY_CMD_IT_NOTE_SLIDE_DOWN;
}

/* Every IT command, alone and beside another */
static void it_cells(struct cell_song *s, int all)
{
	struct tabby_song_cell empty, c;
	const uint32_t row = s->rows - 1;
	unsigned k, v;
	int p, q;

	memset(&empty, 0, sizeof(empty));
	for (v = 0; v < 13; v++)
		for (q = 0; q <= 64; q++) {
			c = make_cell(0, 0, it_volumes[v], q, 0, 0);
			put_cell(s, row, 2, &empty, &c, NULL);
		}
	for (k = 0; k < 32; k++)
		for (p = 0; p < 256; p++) {
			c = make_cell(0, 0, 0, 0, it_effect(k), p);
			put_cell(s, row, 2, &empty, &c, NULL);
			for (v = 0; v < 13; v++)
				for (q = all ? 0 : (int)(draw() % 41); q <= (v < 2 ? 64 : 9); q += all ? 1 : 41) {
					c = make_cell(0, 0, it_volumes[v], q, it_effect(k), p);
					put_cell(s, row, 2, &empty, &c, NULL);
				}
		}
}

/* Notes and instruments, alone and with the commands that take them away */
static void notes(struct cell_song *s)
{
	static const int others[4] = { 0, TABBY_NOTE_OFF, TABBY_NOTE_CUT, TABBY_NOTE_FADE };
	static const uint16_t instruments[4] = { 0, 1, 31, 255 };
	const int mod = s->format == TABBY_SONG_FORMAT_MOD;
	const uint32_t row = s->rows - 1;
	struct tabby_song_cell empty, c;
	int n, i, k;

	memset(&empty, 0, sizeof(empty));
	for (n = 1; n <= TABBY_NOTE_LAST; n++) {
		const int low = mod ? 22 : s->format != TABBY_SONG_FORMAT_MO3 ? 1 : 1 + tabby_mo3_note_shift(s->from);
		int r;

		c = make_cell(n, 1, 0, 0, 0, 0);
		r = put_cell(s, row, 2, &empty, &c, NULL);
		CHECK(r == (n < low ? TABBY_CELL_NO_SOURCE : TABBY_CELL_SAME), "%s: note %d gives %d", s->name, n, r);
	}
	for (i = 0; i < 4; i++)
		for (k = 0; k < 4; k++) {
			c = make_cell(others[i], instruments[k], 0, 0, 0, 0);
			put_cell(s, row, 2, &empty, &c, NULL);
			c = make_cell(others[i], instruments[k], 0, 0, TABBY_CMD_IT_LETTER('S'), 0xD3);
			put_cell(s, row, 2, &empty, &c, NULL);
			c = make_cell(others[i], instruments[k], 0, 0, TABBY_CMD_XM_EFFECT(20), 0);
			put_cell(s, row, 2, &empty, &c, NULL);
		}
	for (n = 0; n < (mod ? 4096 : s->format == TABBY_SONG_FORMAT_MO3 ? 1 + tabby_mo3_note_count(s->from) + tabby_mo3_note_shift(s->from) : 121); n++)
		for (k = 0; k < 4; k++) {
			c = make_cell(n, instruments[k], 0, 0, 0, 0);
			there_and_back(s, &c);
		}
	if (s->format == TABBY_SONG_FORMAT_MO3)
		for (n = 0xFF00 + tabby_mo3_note_count(s->from); n <= TABBY_NOTE_IGNORED; n++)
			for (k = 0; k < 4; k++) {
				c = make_cell(n, instruments[k], 0, 0, 0, 0);
				there_and_back(s, &c);
			}
	if (s->format == TABBY_SONG_FORMAT_XM)
		for (i = 0; i < 4; i++)
			for (k = 0; k < 4; k++)
				for (n = 0; n < 3; n++) {
					c = make_cell(n ? others[i] : 49, instruments[k], n == 2 ? TABBY_CMD_XM_VOLUME_SLIDE_UP : 0, n == 2 ? 3 : 0,
						n == 1 ? TABBY_CMD_XM_EFFECT(20) : TABBY_CMD_XM_EFFECT(14), n == 1 ? 0 : 0xD3);
					there_and_back(s, &c);
				}
}

static void random_source_cell(struct cell_song *s, struct tabby_song_cell *c)
{
	const int note = draw() % 3 ? 0 : s->format == TABBY_SONG_FORMAT_MOD ? 856 : 40 + (int)(draw() % 50);
	const int ins = draw() % 3 ? 0 : (int)(draw() % 32), p = draw() % 2 ? (int)(draw() % 256) : (int)(draw() % 16);
	const unsigned n = draw();
	int i;

	*c = make_cell(note, ins, 0, 0, 0, 0);
	if (draw() % 2)
		return;
	switch (s->format) {
	case TABBY_SONG_FORMAT_XM: *c = make_cell(note, ins, draw() % 2 ? TABBY_CMD_XM_VOLUME + n % 11 : 0, p % 16, TABBY_CMD_XM_FX + (n >> 8) % 36, p); break;
	case TABBY_SONG_FORMAT_MOD:
	case TABBY_SONG_FORMAT_MTM: *c = make_cell(note, ins, 0, 0, TABBY_CMD_MOD_FX + n % 16, p); break;
	case TABBY_SONG_FORMAT_669: *c = make_cell(note, ins, 0, 0, TABBY_CMD_669_FX + n % 9, p % 16); break;
	case TABBY_SONG_FORMAT_STM: *c = make_cell(note, ins, 0, 0, TABBY_CMD_STM_FX + n % 11, p); break;
	case TABBY_SONG_FORMAT_OKT: *c = make_cell(note, ins, 0, 0, TABBY_CMD_OKT_FX + n % 32, p); break;
	case TABBY_SONG_FORMAT_FAR: *c = make_cell(note, ins, TABBY_CMD_FAR_VOLUME, p, TABBY_CMD_FAR_FX + n % 16, (n >> 8) % 16); break;
	case TABBY_SONG_FORMAT_MDL: *c = make_cell(note, ins, TABBY_CMD_MDL_FX + n % 16, p, TABBY_CMD_MDL_FX + (n >> 8) % 22, p); break;
	case TABBY_SONG_FORMAT_PSM:
	case TABBY_SONG_FORMAT_PSM16:
		*c = make_cell(note, ins, s->format == TABBY_SONG_FORMAT_PSM ? TABBY_CMD_PSM_VOLUME : TABBY_CMD_IT_VOLUME, p % 65,
			TABBY_CMD_PSM_FX + n % 0x4A, p);
		break;
	case TABBY_SONG_FORMAT_ULT: *c = make_cell(note, ins, TABBY_CMD_ULT_FX + n % 16, p, TABBY_CMD_ULT_FX + (n >> 8) % 16, p); break;
	case TABBY_SONG_FORMAT_S3M: *c = make_cell(note, ins, draw() % 2 ? TABBY_CMD_IT_VOLUME : 0, p % 65, TABBY_CMD_IT_A + n % 23, p); break;
	default: *c = make_cell(note, ins, TABBY_CMD_MO3 + 3 + n % 50, p, draw() % 2 ? TABBY_CMD_MO3 + 3 + (n >> 8) % 50 : 0, p); break;
	}
	for (i = 0; i < 2; i++)
		if (!c->type[i])
			c->param[i] = 0;
}

/* Random cells written into a pattern of random cells: only the one place reads as another */
static void neighbors(struct cell_song *s, unsigned rounds)
{
	const uint32_t channels = channel_limit(s->q, TABBY_FORM_SOURCE) < 6 ? 4 : 6;
	const int stm = s->format == TABBY_SONG_FORMAT_STM;
	unsigned long wrote = 0, refused = 0;
	uint32_t r, c;
	unsigned n;

	for (n = 0; n < rounds; n++) {
		struct tabby_itr_pattern before, after;
		struct tabby_song_cell *copy = malloc(sizeof(*copy) * s->rows * 64), it, seen;
		const uint32_t row = n % 3 ? draw() % s->rows : draw() % 2 ? 0 : tabby_itr_mtm_break_row(s->q, s->pattern, s->rows) >= 0
			? (uint32_t)tabby_itr_mtm_break_row(s->q, s->pattern, s->rows) : s->rows - 1;
		const uint32_t channel = draw() % channels;
		int e, q = draw() % 2 ? (int)(draw() % 16) : (int)(draw() % 256);

		if (n % 16 == 0)
			for (r = 0; r < s->rows; r++)
				for (c = 0; c < channels; c++)
					random_source_cell(s, &s->grid[(size_t)r * 64 + c]);
		read_grid(s, &before);
		tabby_itr_to_cell(&before.cells[(size_t)row * before.width + channel], &it);
		/* one or more of its parts changed */
		if (draw() % 3 == 0)
			it.note = (uint16_t)(draw() % 2 ? 0 : 40 + draw() % 50);
		if (draw() % 3 == 0)
			it.instrument = (uint16_t)(draw() % 32);
		if (draw() % 3 == 0) {
			it.type[0] = (uint16_t)(draw() % 2 ? 0 : it_volumes[draw() % 10]);
			it.param[0] = (uint8_t)(q % 10);
		}
		if (draw() % 2) {
			it.type[1] = (uint16_t)it_effect(draw() % (stm ? 11 : 24));
			it.param[1] = (uint8_t)q;
		}
		memcpy(copy, s->grid, sizeof(*copy) * s->rows * 64);
		e = tabby_edit_it_cell(s->e, s->pattern, row, channel, &it);
		read_grid(s, &after);
		CHECK(e >= 0, "%s: an error, %d", s->name, e);
		if (e == TABBY_CELL_NO_SOURCE) {
			refused++;
			CHECK(!memcmp(copy, s->grid, sizeof(*copy) * s->rows * 64), "%s: the grid changed", s->name);
		} else {
			wrote++;
			copy[(size_t)row * 64 + channel] = s->grid[(size_t)row * 64 + channel];
			CHECK(!memcmp(copy, s->grid, sizeof(*copy) * s->rows * 64), "%s: another cell changed", s->name);
			tabby_itr_to_cell(&after.cells[(size_t)row * after.width + channel], &seen);
			if (!reads_equal(&seen, &it, it.type[1] != 0))
				complain(s, "it reads as another cell", &it, &s->grid[(size_t)row * 64 + channel], &copy[(size_t)row * 64 + channel], e);
			after.cells[(size_t)row * after.width + channel] = before.cells[(size_t)row * before.width + channel];
			CHECK(after.rows == before.rows && after.width == before.width
				&& !memcmp(after.cells, before.cells, sizeof(*after.cells) * (size_t)after.rows * after.width),
				"%s: row %u channel %u changed another cell", s->name, (unsigned)row, (unsigned)channel);
		}
		tabby_itr_free_pattern(&s->mem, &before);
		tabby_itr_free_pattern(&s->mem, &after);
		free(copy);
	}
	CHECK(wrote > rounds / 20 && refused > 0, "%s: %lu written, %lu refused", s->name, wrote, refused);
}

/* Stages a new pattern of a format, and runs the tests on it */
static void cells_of(const char *path, int from, int all)
{
	struct cell_song s;
	struct tabby_song_cell c;
	int error;
	char name[32];

	memset(&s, 0, sizeof(s));
	if (import(path, TABBY_SONG_RULES_BASS20, NULL, &s.song) != TABBY_SONG_OK)
		return;
	s.q = s.song.sequence;
	s.mem.a = *tabby_song_libc_allocator();
	s.format = s.q->profile.format;
	s.from = s.format == TABBY_SONG_FORMAT_MO3 ? from : s.format;
	if (s.format == TABBY_SONG_FORMAT_MO3) {
		/* any MO3 will do for the cells of all */
		s.q->profile.made_from = from;
		s.q->facts[16] = (uint8_t)((s.q->facts[16] & ~1) | (from == TABBY_SONG_FORMAT_IT));
		s.q->facts[15] = (uint8_t)((s.q->facts[15] & ~2) | (from == TABBY_SONG_FORMAT_S3M ? 2 : 0));
	}
	snprintf(name, sizeof(name), "%s%s%s", format_names[s.format], s.format == TABBY_SONG_FORMAT_MO3 ? " from " : "",
		s.format == TABBY_SONG_FORMAT_MO3 ? format_names[from] : "");
	s.name = name;
	s.pattern = s.format == TABBY_SONG_FORMAT_XM || s.format == TABBY_SONG_FORMAT_MOD ? 255 : 239;
	CHECK(tabby_edit_begin(&s.e, s.q) == TABBY_SONG_OK, "%s", path);
	s.grid = tabby_edit_pattern(s.e, s.pattern, 32, TABBY_FORM_SOURCE);
	s.rows = 32;
	CHECK(s.grid != NULL, "%s: no grid", path);
	if (s.grid) {
		notes(&s);
		source_cells(&s, all);
		it_cells(&s, all);
		neighbors(&s, 3000);
		memset(s.grid, 0, sizeof(*s.grid) * 32 * 64);
		/* places the format doesn't have, and ones outside the pattern */
		c = make_cell(60, 1, 0, 0, 0, 0);
		if (channel_limit(s.q, TABBY_FORM_SOURCE) < 64) {
			const uint32_t past = channel_limit(s.q, TABBY_FORM_SOURCE);

			CHECK(tabby_edit_it_cell(s.e, s.pattern, 0, past, &c) == TABBY_CELL_NO_SOURCE, "%s: a channel too many", name);
			c = make_cell(0, 0, 0, 0, 0, 0);
			CHECK(tabby_edit_it_cell(s.e, s.pattern, 0, past, &c) == TABBY_CELL_SAME, "%s: an empty cell there", name);
		}
		CHECK(tabby_edit_it_cell(s.e, s.pattern, 32, 0, &c) == TABBY_SONG_ERR_ARGUMENT
			&& tabby_edit_it_cell(s.e, s.pattern, 0, 64, &c) == TABBY_SONG_ERR_ARGUMENT
			&& tabby_edit_it_cell(s.e, s.pattern - 1, 0, 0, &c) == TABBY_SONG_ERR_ARGUMENT, "%s: outside the grid", name);
		c.type[1] = TABBY_CMD_MOD_FX;
		CHECK(tabby_edit_it_cell(s.e, s.pattern, 0, 0, &c) == TABBY_SONG_ERR_ARGUMENT, "%s: not an IT cell", name);
		error = tabby_edit_prepare(s.e);
		CHECK(error == TABBY_SONG_OK, "%s: prepare gives %d", name, error);
		c.type[1] = TABBY_CMD_NONE;
		CHECK(tabby_edit_it_cell(s.e, s.pattern, 0, 0, &c) == TABBY_SONG_ERR_BUSY, "%s: after prepare", name);
		CHECK(tabby_edit_commit(s.e) == TABBY_SONG_OK && tabby_song_pattern_form(s.q, s.pattern) == TABBY_FORM_SOURCE,
			"%s: the pattern is in the source form after the commit", name);
	}
	tabby_edit_end(s.e);
	printf("     %-13s same %lu, differs %lu, no source %lu\n", name, s.same, s.differs, s.none);
	tabby_song_release(&s.song);
}

/* Every allocation of the call failed in turn: the grid stays as it was, and nothing leaks */
static void cell_oom(const char *path)
{
	struct counting count;
	struct tabby_song_allocator a;
	struct tabby_song song;
	struct tabby_song_cell *grid, *copy, c = make_cell(50, 1, 0, 0, TABBY_CMD_IT_LETTER('B'), 3);
	tabby_edit *e;
	unsigned long at, failed = 0;

	memset(&count, 0, sizeof(count));
	a.alloc = c_alloc;
	a.free = c_free;
	a.user = &count;
	if (import(path, TABBY_SONG_RULES_IT, &a, &song) != TABBY_SONG_OK)
		return;
	tabby_edit_begin(&e, song.sequence);
	grid = tabby_edit_pattern(e, 200, 20, TABBY_FORM_SOURCE);
	copy = malloc(sizeof(*copy) * 20 * 64);
	memcpy(copy, grid, sizeof(*copy) * 20 * 64);
	for (at = 1; ; at++) {
		const size_t live = count.live;
		int r;

		count.calls = 0;
		count.fail_at = at;
		r = tabby_edit_it_cell(e, 200, 3, 1, &c);
		CHECK(count.live == live, "%s: allocation %lu leaks", path, at);
		if (r != TABBY_SONG_ERR_NOMEM)
			break;
		failed++;
		CHECK(!memcmp(grid, copy, sizeof(*copy) * 20 * 64), "%s: allocation %lu changed the grid", path, at);
	}
	count.fail_at = 0;
	CHECK(failed > 2, "%s: %lu allocations", path, failed);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit goes on after that", path);
	free(copy);
	tabby_song_release(&song);
	CHECK(count.live == 0, "%s: %lu bytes left", path, (unsigned long)count.live);
}

/* Short patterns of the MTM and 669 vectors: a break, a speed and commands that run on */
static void cells_in_place(const char *path, int *short_mtm)
{
	struct cell_song s;
	uint32_t p;

	memset(&s, 0, sizeof(s));
	if (import(path, TABBY_SONG_RULES_IT, NULL, &s.song) != TABBY_SONG_OK)
		return;
	s.q = s.song.sequence;
	s.mem.a = *tabby_song_libc_allocator();
	s.format = s.from = s.q->profile.format;
	s.name = path;
	for (p = 0; p < 2 && (s.format == TABBY_SONG_FORMAT_669 || s.format == TABBY_SONG_FORMAT_STM
	                      || tabby_itr_mtm_break_row(s.q, p, 32) >= 0); p++) {
		if (tabby_song_pattern_rows(s.q, p) <= 0)
			continue;
		tabby_edit_begin(&s.e, s.q);
		s.grid = tabby_edit_pattern(s.e, p, 0, TABBY_FORM_SOURCE);
		s.pattern = p;
		s.rows = (uint32_t)tabby_song_pattern_rows(s.q, p);
		if (s.grid && s.rows > 4) {
			neighbors(&s, 2000);
			*short_mtm += s.format == TABBY_SONG_FORMAT_MTM;
		}
		tabby_edit_end(s.e);
	}
	tabby_song_release(&s.song);
}

static void it_cell_tests(int n, char **files, int all)
{
	static const int from[5] = { TABBY_SONG_FORMAT_IT, TABBY_SONG_FORMAT_XM, TABBY_SONG_FORMAT_S3M, TABBY_SONG_FORMAT_MOD, TABBY_SONG_FORMAT_MTM };
	int seen[16] = { 0 }, tried[16] = { 0 }, short_mtm = 0, i, k;

	for (i = 0; i < n; i++) {
		struct tabby_song song;
		unsigned plays;
		int format;

		if (import(files[i], TABBY_SONG_RULES_BASS20, NULL, &song) != TABBY_SONG_OK)
			continue;
		format = song.sequence->profile.format;
		plays = tabby_song_sequence_rulesets(song.sequence);
		tabby_song_release(&song);
		if (format == TABBY_SONG_FORMAT_IT)
			continue;
		if (format == TABBY_SONG_FORMAT_669 || format == TABBY_SONG_FORMAT_STM || format == TABBY_SONG_FORMAT_MTM)
			if (format == TABBY_SONG_FORMAT_MTM ? short_mtm < 8 : tried[format]++ < 40)
				cells_in_place(files[i], &short_mtm);
		/* one song of each format, which BASS plays if it can */
		if (seen[format] || (!(plays & (1u << TABBY_SONG_RULES_BASS20))
		    && format != TABBY_SONG_FORMAT_669 && format != TABBY_SONG_FORMAT_STM && format != TABBY_SONG_FORMAT_OKT && format != TABBY_SONG_FORMAT_ULT
		    && format != TABBY_SONG_FORMAT_FAR && format != TABBY_SONG_FORMAT_MDL
		    && format != TABBY_SONG_FORMAT_PSM && format != TABBY_SONG_FORMAT_PSM16))
			continue;
		seen[format] = 1;
		if (format == TABBY_SONG_FORMAT_669 || format == TABBY_SONG_FORMAT_STM)
			cell_oom(files[i]);
		if (format != TABBY_SONG_FORMAT_MO3)
			cells_of(files[i], format, all);
		for (k = 0; format == TABBY_SONG_FORMAT_MO3 && k < 5; k++)
			cells_of(files[i], from[k], all);
	}
	for (i = TABBY_SONG_FORMAT_S3M, k = 0; i <= TABBY_SONG_FORMAT_PSM16; i++)
		k += seen[i];
	CHECK(k == 13, "%d of the 13 formats have a song", k);
	CHECK(short_mtm > 0, "no MTM with a break for its short patterns");
}

static void it_cell(int n, char **files)
{
	it_cell_tests(n, files, 0);
}

/* Every pair of commands, or for an MO3 every pair with some of the parameters. It takes minutes. */
static void it_cell_all(int n, char **files)
{
	it_cell_tests(n, files, 1);
}

/* ------------------------------------------------------------------------ */
/* What an edit with tabby_edit_it_cell sounds like under the BASS rules
 *
 * These renders are compared with other renders of libtabby, so they show that the call's cell plays as
 * the source cell it stands for. They don't show what retail BASS plays for either. */

#define SOUND_ROWS 32       /* an MTM with fewer gets a break in its IT form */
#define SOUND_ROW 4         /* where the typed cell goes, in channel 0 */
#define SOUND_FRAMES 520000

/* A cell typed over a held note, or a note with one, and the source cell for it by SPEC-edit 3.4's tables,
 * written out here so that a mistake in the call's own tables shows */
struct sound_cell {
	int note;                   /* the typed note, as the IT form numbers it; with instrument 1 when it's a real note */
	struct { int type, param; } it[2], source[3];
	int result;
	int quiet;                  /* BASS does nothing with it, so the song sounds as it did before */
	int alike;                  /* with result 1: BASS has another command in the IT form, but not for this kind of song.
	                             * It plays channel volumes, their slides and panbrello only in IT songs. */
};

#define L(letter) TABBY_CMD_IT_LETTER(letter)
#define V(name) TABBY_CMD_IT_##name
#define NONE { 0, 0 }

static const struct sound_cell s3m_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { { V(VOLUME), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { NONE, { L('D'), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { NONE, { L('H'), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ TABBY_NOTE_CUT, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 64, { { V(VOLUME), 30 }, { L('G'), 0x20 } }, { { V(VOLUME), 30 }, { L('G'), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { NONE, { L('A'), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { NONE, { L('T'), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { L('B'), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { TABBY_CMD_S3M_C, 0x16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('E'), 0x10 } }, { NONE, { L('E'), 0x10 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { NONE, { L('J'), 0x37 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { NONE, { L('O'), 0x10 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { L('S'), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('V'), 0x40 } }, { NONE, { TABBY_CMD_S3M_V, 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0x40 } }, { NONE, { TABBY_CMD_S3M_X, 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0xFF } }, { NONE, { TABBY_CMD_S3M_X, 0x80 } }, 0, 0, 0 },
	{ 0, { NONE, { L('S'), 0x91 } }, { NONE, { L('S'), 0x91 } }, 0, 0, 0 },
};

#define X(n) TABBY_CMD_XM_EFFECT(n)
#define XV(name) TABBY_CMD_XM_##name
/* The conversion moves a volume-column command of an XM into an empty effect column, so all but the volume
 * have an effect beside them */
static const struct sound_cell xm_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { { XV(VOLUME), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { NONE, { X(10), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { NONE, { X(4), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ TABBY_NOTE_OFF, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 0, { { V(PAN), 60 }, { L('E'), 0x10 } }, { { XV(PAN), 14 }, { X(2), 0x10 } }, 0, 0, 0 },
	{ 0, { { V(FINE_VOLUME_DOWN), 3 }, { L('E'), 0x10 } }, { { XV(FINE_VOLUME_DOWN), 3 }, { X(2), 0x10 } }, 0, 0, 0 },
	{ 0, { { V(VOLUME_SLIDE_DOWN), 3 }, { L('E'), 0x10 } }, { { XV(VOLUME_SLIDE_DOWN), 3 }, { X(2), 0x10 } }, 0, 0, 0 },
	{ 64, { { V(TONE_PORTAMENTO), 4 }, { L('D'), 0x04 } }, { { XV(TONE_PORTAMENTO), 1 }, { X(10), 0x04 } }, 0, 0, 0 },
	{ 64, { { V(VOLUME), 30 }, { L('G'), 0x20 } }, { { XV(VOLUME), 30 }, { X(3), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { NONE, { X(15), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { NONE, { X(15), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { X(11), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { X(13), 0x16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0xF3 } }, { NONE, { X(14), 0xB3 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x4F } }, { NONE, { X(14), 0xA4 } }, 0, 0, 0 },
	{ 0, { NONE, { L('F'), 0xE4 } }, { NONE, { X(33), 0x14 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { NONE, { X(0), 0x37 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { NONE, { X(9), 0x10 } }, 0, 0, 0 },
	{ 0, { NONE, { L('P'), 0x04 } }, { NONE, { X(25), 0x40 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { X(14), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('V'), 0x40 } }, { NONE, { X(16), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0x40 } }, { NONE, { X(8), 0x40 } }, 0, 0, 0 },
	{ 0, { NONE, { L('M'), 0x20 } }, { NONE, { X(22), 0x20 } }, 1, 1, 1 },
	{ 0, { NONE, { L('N'), 0x04 } }, { NONE, { X(23), 0x04 } }, 1, 1, 1 },
	{ 0, { NONE, { L('Y'), 0x48 } }, { NONE, { X(34), 0x48 } }, 1, 1, 1 },
	{ 0, { NONE, { L('S'), 0x91 } }, { NONE, { X(33), 0x91 } }, 1, 1, 0 },
	{ TABBY_NOTE_CUT, { NONE, NONE }, { NONE }, 1, 1, 0 },
	{ 97, { { V(TONE_PORTAMENTO), 9 }, { L('D'), 0x04 } }, { { XV(TONE_PORTAMENTO), 15 }, { X(10), 0x04 } }, 1, 0, 0 },
};

/* MOD and MTM. The last one is a pan, which has no MTM cell, and which BASS leaves out in a MOD. */
#define F(n) (TABBY_CMD_MOD_FX + (n))
static const struct sound_cell mod_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { NONE, { F(12), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { NONE, { F(10), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { NONE, { F(4), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 64, { NONE, { L('G'), 0x20 } }, { NONE, { F(3), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { NONE, { F(15), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { NONE, { F(15), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { F(11), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { F(13), 0x16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0xF3 } }, { NONE, { F(14), 0xB3 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x4F } }, { NONE, { F(14), 0xA4 } }, 0, 0, 0 },
	{ 0, { NONE, { L('E'), 0x10 } }, { NONE, { F(2), 0x10 } }, 0, 0, 0 },
	{ 0, { NONE, { L('F'), 0xF4 } }, { NONE, { F(14), 0x14 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { NONE, { F(0), 0x37 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { NONE, { F(9), 0x10 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { F(14), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('S'), 0xC2 } }, { NONE, { F(14), 0xC2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 0x20 } }, { NONE, { F(15), 0x20 } }, 1, 0, 0 },
	{ 0, { NONE, { L('X'), 0x40 } }, { NONE, { F(8), 0x40 } }, 0, 1, 0 },
};

/* The track commands of MO3s. 52 with 223 keeps the volume column's place. */
#define M(n) (TABBY_CMD_MO3 + (n))
#define PLACE { M(52), 223 }
static const struct sound_cell mo3_it_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { { M(15), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { { M(34), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { PLACE, { M(7), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ TABBY_NOTE_CUT, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 0, { { V(PAN), 16 }, NONE }, { { M(11), 64 } }, 0, 0, 0 },
	{ 0, { { V(VOLUME_SLIDE_DOWN), 3 }, { L('E'), 0x10 } }, { { M(48), 33 }, { M(35), 0x10 } }, 0, 0, 0 },
	{ 64, { { V(TONE_PORTAMENTO), 4 }, NONE }, { { M(6), 16 } }, 0, 0, 0 },
	{ 64, { { V(VOLUME), 30 }, { L('G'), 0x20 } }, { { M(15), 30 }, { M(6), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { { M(33), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { { M(44), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { { M(14), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { { M(16), 16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { { M(3), 0x37 } }, 0, 0, 0 },
	{ 0, { NONE, { L('K'), 0x04 } }, { PLACE, { M(7), 0 }, { M(34), 0x04 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { { M(12), 0x10 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { { M(43), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('V'), 0x40 } }, { { M(22), 0x40 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0x40 } }, { PLACE, { M(11), 0x40 } }, 0, 0, 0 },
	{ 0, { NONE, { L('M'), 0x20 } }, { { M(40), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('M'), 0x50 } }, { { M(40), 0x50 } }, 1, 0, 0 },
};

static const struct sound_cell mo3_s3m_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { { M(15), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { { M(34), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { { M(7), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ TABBY_NOTE_CUT, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 64, { { V(VOLUME), 30 }, { L('G'), 0x20 } }, { { M(15), 30 }, { M(6), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { { M(33), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { { M(44), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { { M(14), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { { M(16), 0x16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('E'), 0x10 } }, { { M(35), 0x10 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { { M(3), 0x37 } }, 0, 0, 0 },
	{ 0, { NONE, { L('K'), 0x04 } }, { { M(7), 0 }, { M(34), 0x04 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { { M(12), 0x10 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { { M(43), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('V'), 0x40 } }, { { M(22), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0xFF } }, { { M(11), 255 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0x40 } }, { { M(11), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('X'), 0xA4 } }, { { M(11), 0x52 } }, 0, 0, 0 },
	{ 0, { NONE, { L('S'), 0x91 } }, { { M(43), 0x91 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0 } }, { { M(44), 0 } }, 0, 1, 0 },
	{ 0, { NONE, { L('M'), 0x50 } }, { { M(40), 0x50 } }, 1, 1, 1 },
};

static const struct sound_cell mo3_xm_sounds[] = {
	{ 0, { { V(VOLUME), 20 }, NONE }, { { M(15), 20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('D'), 0x04 } }, { { M(13), 0x04 } }, 0, 0, 0 },
	{ 0, { NONE, { L('H'), 0x46 } }, { PLACE, { M(7), 0x46 } }, 0, 0, 0 },
	{ 64, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ TABBY_NOTE_OFF, { NONE, NONE }, { NONE }, 0, 0, 0 },
	{ 0, { { V(PAN), 60 }, { L('E'), 0x10 } }, { { M(11), 14 * 16 }, { M(5), 0x10 } }, 0, 0, 0 },
	{ 0, { { V(FINE_VOLUME_DOWN), 3 }, { L('E'), 0x10 } }, { { M(21), 3 }, { M(5), 0x10 } }, 0, 0, 0 },
	{ 0, { { V(VOLUME_SLIDE_DOWN), 3 }, { L('E'), 0x10 } }, { { M(20), 3 }, { M(5), 0x10 } }, 0, 0, 0 },
	{ 64, { { V(TONE_PORTAMENTO), 4 }, { L('D'), 0x04 } }, { { M(6), 16 }, { M(13), 0x04 } }, 0, 0, 0 },
	{ 64, { { V(VOLUME), 30 }, { L('G'), 0x21 } }, { { M(15), 30 }, { M(6), 0x21 } }, 0, 0, 0 },
	{ 0, { NONE, { L('A'), 5 } }, { { M(18), 5 } }, 0, 0, 0 },
	{ 0, { NONE, { L('T'), 0x60 } }, { { M(18), 0x60 } }, 0, 0, 0 },
	{ 0, { NONE, { L('B'), 1 } }, { { M(14), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { { M(16), 0x16 } }, 0, 0, 0 },
	{ 0, { NONE, { L('J'), 0x37 } }, { { M(3), 0x37 } }, 0, 0, 0 },
	{ 64, { NONE, { L('O'), 0x10 } }, { { M(12), 0x10 } }, 0, 0, 0 },
	{ 0, { NONE, { L('P'), 0x04 } }, { { M(26), 0x40 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { { M(17), 0xD2 } }, 0, 0, 0 },
	{ 0, { NONE, { L('V'), 0x40 } }, { { M(22), 0x20 } }, 0, 0, 0 },
	{ 0, { NONE, { L('M'), 0x20 } }, { { M(40), 0x20 } }, 0, 1, 0 },
	{ 0, { NONE, { L('M'), 0x50 } }, { { M(40), 0x50 } }, 1, 1, 1 },
	{ 64, { { V(PITCH_DOWN), 0 }, { L('G'), 0x30 } }, { { M(5), 0 }, { M(6), 0x30 } }, 1, 0, 0 },
};

/* Cells whose commands act together with one that channel 1 has in the same row: an SD0 beside an SE2,
 * whose repeats play it again, an SB1 beside a jump or a break, which win over it here,
 * and those two beside an SB1. The IT rules leave out an S3M's SD0, and they read no SB in an MTM. */
static const struct sound_cell xm_beside_repeat[] = {
	{ 64, { NONE, { L('S'), 0xD0 } }, { NONE, { X(14), 0xD0 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { X(14), 0xD2 } }, 0, 0, 0 },
};
static const struct sound_cell xm_beside_jump[] = {
	{ 0, { NONE, { L('S'), 0xB1 } }, { NONE, { X(14), 0x61 } }, 0, 1, 0 },
};
static const struct sound_cell xm_beside_loop[] = {
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { X(11), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { X(13), 0x16 } }, 0, 0, 0 },
};
static const struct sound_cell mod_beside_repeat[] = {
	{ 64, { NONE, { L('S'), 0xD0 } }, { NONE, { F(14), 0xD0 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { F(14), 0xD2 } }, 0, 0, 0 },
};
static const struct sound_cell mod_beside_jump[] = {
	{ 0, { NONE, { L('S'), 0xB1 } }, { NONE, { F(14), 0x61 } }, 0, 1, 0 },
};
static const struct sound_cell mod_beside_loop[] = {
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { F(11), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { F(13), 0x16 } }, 0, 0, 0 },
};
static const struct sound_cell s3m_beside_repeat[] = {
	{ 64, { NONE, { L('S'), 0xD2 } }, { NONE, { L('S'), 0xD2 } }, 0, 0, 0 },
};
static const struct sound_cell s3m_beside_jump[] = {
	{ 0, { NONE, { L('S'), 0xB1 } }, { NONE, { L('S'), 0xB1 } }, 0, 1, 0 },
};
static const struct sound_cell s3m_beside_loop[] = {
	{ 0, { NONE, { L('B'), 1 } }, { NONE, { L('B'), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { NONE, { TABBY_CMD_S3M_C, 0x16 } }, 0, 0, 0 },
};
static const struct sound_cell mo3_xm_beside_repeat[] = {
	{ 64, { NONE, { L('S'), 0xD0 } }, { { M(17), 0xD0 } }, 0, 0, 0 },
	{ 64, { NONE, { L('S'), 0xD2 } }, { { M(17), 0xD2 } }, 0, 0, 0 },
};
static const struct sound_cell mo3_xm_beside_jump[] = {
	{ 0, { NONE, { L('S'), 0xB1 } }, { { M(17), 0x61 } }, 0, 1, 0 },
};
static const struct sound_cell mo3_xm_beside_loop[] = {
	{ 0, { NONE, { L('B'), 1 } }, { { M(14), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { { M(16), 0x16 } }, 0, 0, 0 },
};
static const struct sound_cell mo3_s3m_beside_repeat[] = {
	{ 64, { NONE, { L('S'), 0xD2 } }, { { M(43), 0xD2 } }, 0, 0, 0 },
};
static const struct sound_cell mo3_s3m_beside_jump[] = {
	{ 0, { NONE, { L('S'), 0xB1 } }, { { M(43), 0xB1 } }, 0, 1, 0 },
};
static const struct sound_cell mo3_s3m_beside_loop[] = {
	{ 0, { NONE, { L('B'), 1 } }, { { M(14), 1 } }, 0, 0, 0 },
	{ 0, { NONE, { L('C'), 16 } }, { { M(16), 0x16 } }, 0, 0, 0 },
};
#undef PLACE
#undef M
#undef F
#undef X
#undef XV
#undef NONE
#undef V
#undef L

/* The small modules the songs are made on, for their format and what an MO3 was made from */
static const struct sound_song {
	const char *file, *name;
	int format, from;
	const struct sound_cell *cells;
	size_t count;
	int type, param;            /* what channel 1 has beside the cell, in the source form's effect column */
} sound_songs[] = {
#define SOUNDS(t) t, sizeof(t) / sizeof(t[0]), 0, 0
#define BESIDE(t, type, param) t, sizeof(t) / sizeof(t[0]), type, param
	{ "x00-minimal.xm", "xm", TABBY_SONG_FORMAT_XM, 0, SOUNDS(xm_sounds) },
	{ "m01-t-9CHN.mod", "mod", TABBY_SONG_FORMAT_MOD, 0, SOUNDS(mod_sounds) },
	{ "t00-minimal.mtm", "mtm", TABBY_SONG_FORMAT_MTM, 0, mod_sounds, sizeof(mod_sounds) / sizeof(mod_sounds[0]) - 1, 0, 0 },
	{ "s00-minimal.s3m", "s3m", TABBY_SONG_FORMAT_S3M, 0, SOUNDS(s3m_sounds) },
	{ "o05-type-xm.mo3", "mo3 from xm", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_XM, SOUNDS(mo3_xm_sounds) },
	{ "o05-type-it.mo3", "mo3 from it", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_IT, SOUNDS(mo3_it_sounds) },
	{ "o05-type-s3m.mo3", "mo3 from s3m", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_S3M, SOUNDS(mo3_s3m_sounds) },
	{ "x00-minimal.xm", "xm, beside a repeat", TABBY_SONG_FORMAT_XM, 0, BESIDE(xm_beside_repeat, TABBY_CMD_XM_EFFECT(14), 0xE2) },
	{ "x00-minimal.xm", "xm, beside a jump", TABBY_SONG_FORMAT_XM, 0, BESIDE(xm_beside_jump, TABBY_CMD_XM_EFFECT(11), 1) },
	{ "x00-minimal.xm", "xm, beside a break", TABBY_SONG_FORMAT_XM, 0, BESIDE(xm_beside_jump, TABBY_CMD_XM_EFFECT(13), 0x16) },
	{ "x00-minimal.xm", "xm, beside a loop", TABBY_SONG_FORMAT_XM, 0, BESIDE(xm_beside_loop, TABBY_CMD_XM_EFFECT(14), 0x61) },
	{ "m01-t-9CHN.mod", "mod, beside a repeat", TABBY_SONG_FORMAT_MOD, 0, BESIDE(mod_beside_repeat, TABBY_CMD_MOD_FX + 14, 0xE2) },
	{ "m01-t-9CHN.mod", "mod, beside a jump", TABBY_SONG_FORMAT_MOD, 0, BESIDE(mod_beside_jump, TABBY_CMD_MOD_FX + 11, 1) },
	{ "m01-t-9CHN.mod", "mod, beside a break", TABBY_SONG_FORMAT_MOD, 0, BESIDE(mod_beside_jump, TABBY_CMD_MOD_FX + 13, 0x16) },
	{ "m01-t-9CHN.mod", "mod, beside a loop", TABBY_SONG_FORMAT_MOD, 0, BESIDE(mod_beside_loop, TABBY_CMD_MOD_FX + 14, 0x61) },
	{ "t00-minimal.mtm", "mtm, beside a repeat", TABBY_SONG_FORMAT_MTM, 0, BESIDE(mod_beside_repeat, TABBY_CMD_MOD_FX + 14, 0xE2) },
	{ "t00-minimal.mtm", "mtm, beside a loop", TABBY_SONG_FORMAT_MTM, 0, BESIDE(mod_beside_loop, TABBY_CMD_MOD_FX + 14, 0x61) },
	{ "s00-minimal.s3m", "s3m, beside a repeat", TABBY_SONG_FORMAT_S3M, 0, BESIDE(s3m_beside_repeat, TABBY_CMD_IT_LETTER('S'), 0xE2) },
	{ "s00-minimal.s3m", "s3m, beside a jump", TABBY_SONG_FORMAT_S3M, 0, BESIDE(s3m_beside_jump, TABBY_CMD_IT_LETTER('B'), 1) },
	{ "s00-minimal.s3m", "s3m, beside a break", TABBY_SONG_FORMAT_S3M, 0, BESIDE(s3m_beside_jump, TABBY_CMD_S3M_C, 0x16) },
	{ "s00-minimal.s3m", "s3m, beside a loop", TABBY_SONG_FORMAT_S3M, 0, BESIDE(s3m_beside_loop, TABBY_CMD_IT_LETTER('S'), 0xB1) },
	{ "o05-type-xm.mo3", "mo3 from xm, beside a repeat", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_XM, BESIDE(mo3_xm_beside_repeat, TABBY_CMD_MO3 + 17, 0xE2) },
	{ "o05-type-xm.mo3", "mo3 from xm, beside a jump", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_XM, BESIDE(mo3_xm_beside_jump, TABBY_CMD_MO3 + 14, 1) },
	{ "o05-type-xm.mo3", "mo3 from xm, beside a break", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_XM, BESIDE(mo3_xm_beside_jump, TABBY_CMD_MO3 + 16, 0x16) },
	{ "o05-type-xm.mo3", "mo3 from xm, beside a loop", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_XM, BESIDE(mo3_xm_beside_loop, TABBY_CMD_MO3 + 17, 0x61) },
	{ "o05-type-s3m.mo3", "mo3 from s3m, beside a repeat", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_S3M, BESIDE(mo3_s3m_beside_repeat, TABBY_CMD_MO3 + 43, 0xE2) },
	{ "o05-type-s3m.mo3", "mo3 from s3m, beside a jump", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_S3M, BESIDE(mo3_s3m_beside_jump, TABBY_CMD_MO3 + 14, 1) },
	{ "o05-type-s3m.mo3", "mo3 from s3m, beside a break", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_S3M, BESIDE(mo3_s3m_beside_jump, TABBY_CMD_MO3 + 16, 0x16) },
	{ "o05-type-s3m.mo3", "mo3 from s3m, beside a loop", TABBY_SONG_FORMAT_MO3, TABBY_SONG_FORMAT_S3M, BESIDE(mo3_s3m_beside_loop, TABBY_CMD_MO3 + 43, 0xB1) },
#undef BESIDE
#undef SOUNDS
};

static struct tabby_song_cell sound_note(int format, int note)
{
	/* a MOD cell has a period */
	if (format == TABBY_SONG_FORMAT_MOD)
		note = note == 64 ? 360 : note == 61 ? 428 : 0;
	return make_cell(note, note && note < TABBY_NOTE_IGNORED, 0, 0, 0, 0);
}

static struct tabby_song_cell sound_source(int format, const struct sound_cell *c)
{
	struct tabby_song_cell out = sound_note(format, c->note);
	int i;

	for (i = 0; i < 3; i++) {
		out.type[i] = (uint16_t)c->source[i].type;
		out.param[i] = (uint8_t)c->source[i].param;
	}
	return out;
}

static struct tabby_song_cell sound_typed(const struct sound_cell *c)
{
	return make_cell(c->note, c->note && c->note <= TABBY_NOTE_LAST, (unsigned)c->it[0].type, c->it[0].param, (unsigned)c->it[1].type, c->it[1].param);
}

enum { SOUND_BEFORE, SOUND_CALL, SOUND_SOURCE, SOUND_IT_FORM };

/* Puts the cell into a pattern in one of those ways. Returns the call's result, or 0. */
static int sound_put(const struct sound_song *s, tabby_edit *e, uint32_t pattern, int how, const struct sound_cell *c)
{
	struct tabby_song_cell *grid = tabby_edit_pattern(e, pattern, 0, how == SOUND_IT_FORM ? TABBY_FORM_IT : TABBY_FORM_SOURCE);
	const struct tabby_song_cell typed = sound_typed(c);

	if (!grid)
		return -1;
	if (how == SOUND_CALL)
		return tabby_edit_it_cell(e, pattern, SOUND_ROW, 0, &typed);
	if (how != SOUND_BEFORE)
		grid[SOUND_ROW * 64] = how == SOUND_SOURCE ? sound_source(s->format, c) : typed;
	return 0;
}

/* Patterns 0 and 2 are the same: a held note in channel 0, which the cell goes over, and in channel 1 a volume,
 * a volume slide and a vibrato that the IT form keeps as they are. Pattern 1 only has notes. */
static int sound_song(const struct sound_song *s, const char *path, int ruleset, const uint8_t *orders, uint32_t count,
	struct tabby_song *song)
{
	struct tabby_song_sample *smp;
	struct tabby_song_cell *grid;
	tabby_edit *e;
	int8_t *data;
	uint32_t p, k;

	if (import(path, ruleset, NULL, song) != TABBY_SONG_OK)
		return -1;
	CHECK(song->sequence->profile.format == s->format && (!s->from || song->sequence->profile.made_from == s->from),
		"%s isn't what the test takes it for", path);
	tabby_edit_begin(&e, song->sequence);
	tabby_edit_settings(e)->speed = 3;
	for (k = 0; k < 2; k++) {
		tabby_edit_channel(e, (int)k)->flags = 0;
		tabby_edit_channel(e, (int)k)->pan = 128;
		tabby_edit_channel(e, (int)k)->volume = 48;
	}
	data = tabby_edit_sample_data(e, 1, 20000, 0);
	for (k = 0; data && k < 20000; k++)
		/* a tone whose shape changes along the sample, so that a place in it can be heard */
		data[k] = (int8_t)((int)(k % 50) * 4 - 100 + (int)(k * (k / 50) % 23));
	smp = tabby_edit_sample(e, 1);
	smp->c5speed = 8363;
	smp->volume = 192;   /* 48, which leaves room for a slide up */
	smp->global_volume = 64;
	smp->loop_start = 0;
	smp->loop_end = 20000;
	smp->flags = TABBY_SAMPLE_LOOP;
	if (tabby_edit_settings(e)->flags & TABBY_SONG_INSTRUMENTS) {
		struct tabby_song_instrument *in = tabby_edit_instrument(e, 1);

		for (k = 0; k < 120; k++)
			in->sample_map[k] = 1;
	}
	for (p = 0; p < 3; p++) {
		grid = tabby_edit_pattern(e, p, SOUND_ROWS, TABBY_FORM_SOURCE);
		if (!grid)
			break;
		memset(grid, 0, sizeof(*grid) * SOUND_ROWS * 64);
		grid[0] = grid[1] = grid[20 * 64] = sound_note(s->format, 61);
		for (k = 0; k < 3 && k < s->count && !s->type && p != 1; k++)
			grid[(8 + 5 * k) * 64 + 1] = sound_source(s->format, &s->cells[k]);
		if (s->type && p != 1) {
			grid[SOUND_ROW * 64 + 1].type[s->format == TABBY_SONG_FORMAT_MO3 ? 0 : 1] = (uint16_t)s->type;
			grid[SOUND_ROW * 64 + 1].param[s->format == TABBY_SONG_FORMAT_MO3 ? 0 : 1] = (uint8_t)s->param;
		}
		if (s->from == TABBY_SONG_FORMAT_XM && p != 1) {
			/* a slide down before the typed cell, for one without a parameter to repeat */
			grid[2 * 64].type[0] = TABBY_CMD_MO3 + 5;
			grid[2 * 64].param[0] = 8;
		}
	}
	tabby_edit_orders(e, orders, count, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	k = (uint32_t)tabby_edit_apply(e, NULL, NULL, NULL);
	CHECK(k == TABBY_SONG_OK, "%s: staging gives %d", path, (int)k);
	return (int)k;
}

static size_t sound_render(tabby_player *p, float *out, size_t from, size_t to)
{
	while (from < to) {
		const size_t want = to - from < 1000 ? to - from : 1000, got = tabby_player_render(p, out + 2 * from, want, TABBY_PLAYER_FLOAT);

		from += got;
		if (got < want)
			break;
	}
	return from;
}

/* A song of patterns 0 and 1 with the cell put in one way, rendered to its end */
static size_t sound_of(const struct sound_song *s, const char *path, int ruleset, int how, const struct sound_cell *c, float *out)
{
	static const uint8_t orders[2] = { 0, 1 };
	struct tabby_song song;
	tabby_player *p;
	tabby_edit *e;
	size_t got = 0;
	int r;

	if (sound_song(s, path, ruleset, orders, 2, &song) != TABBY_SONG_OK)
		return 0;
	tabby_edit_begin(&e, song.sequence);
	r = sound_put(s, e, 0, how, c);
	CHECK(r == (how == SOUND_CALL ? c->result : 0), "%s: cell %d gives %d", s->name, (int)(c - s->cells), r);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit", s->name);
	p = player_on(&song, ruleset, 0, NULL);
	CHECK(p != NULL, "%s: no player", s->name);
	if (p)
		got = sound_render(p, out, 0, SOUND_FRAMES);
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return got;
}

/* The call used while the song plays. Pattern 0 comes twice, and the edit comes between the two: after the
 * cell's row the first time, or in the pattern after it. The other song has the cell from the start, but in
 * a pattern of its own that comes third. Both have played the same up to there, so all of it has to be equal. */
static void sound_while_playing(const struct sound_song *s, const char *path, int ruleset, const char *r, const struct sound_cell *c,
	int later, float *x, float *y)
{
	static const uint8_t again[4] = { 0, 1, 0, 1 }, own[4] = { 0, 1, 2, 1 };
	struct tabby_player_position pos;
	struct tabby_song a, b;
	tabby_player *p, *q;
	tabby_edit *e;
	size_t got = 0, other;

	if (sound_song(s, path, ruleset, again, 4, &a) != TABBY_SONG_OK || sound_song(s, path, ruleset, own, 4, &b) != TABBY_SONG_OK)
		return;
	tabby_edit_begin(&e, b.sequence);
	sound_put(s, e, 2, SOUND_SOURCE, c);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the third pattern", s->name);
	p = player_on(&a, ruleset, 0, NULL);
	q = player_on(&b, ruleset, 0, NULL);
	/* a MOD starts at speed 6 under BASS, whatever the settings say */
	do {
		got = sound_render(p, x, got, got + 1000);
		tabby_player_position(p, &pos);
	} while (got < SOUND_FRAMES - 1000 && (pos.order < later || pos.row < 18));
	CHECK(pos.order == later && pos.row >= 18 && pos.row < 22, "%s: the edit is at order %d row %d", s->name, pos.order, pos.row);
	tabby_edit_begin(&e, a.sequence);
	sound_put(s, e, 0, SOUND_CALL, c);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit while it plays", s->name);
	got = sound_render(p, x, got, SOUND_FRAMES);
	other = sound_render(q, y, 0, SOUND_FRAMES);
	CHECK(got == other && !memcmp(x, y, got * 8), "%s %s: cell %d typed while it plays", s->name, r, (int)(c - s->cells));
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&a);
	tabby_song_release(&b);
}

/* Compares, for every cell above: the song edited with the call, the one with the source cell stored directly,
 * and the one in the IT form with the cell typed in. The first two are always equal. The third is equal
 * when the call returns 0, and has to differ when it returns 1, but for the cells marked alike. */
static void it_cell_sound(int n, char **files)
{
	float *x[4];
	size_t got[4], s, c;
	int i, k, how;

	for (how = 0; how < 4; how++)
		x[how] = malloc(sizeof(float) * 2 * SOUND_FRAMES);
	for (s = 0; s < sizeof(sound_songs) / sizeof(sound_songs[0]); s++) {
		const struct sound_song *song = &sound_songs[s];
		const char *path = NULL;

		for (i = 0; i < n && !path; i++) {
			const char *slash = strrchr(files[i], '/');

			if (!strcmp(slash ? slash + 1 : files[i], song->file))
				path = files[i];
		}
		CHECK(path != NULL, "no %s for the %s songs", song->file, song->name);
		for (k = 1; path && k < RULES && bad < 20; k++) {
			int same = 0, apart = 0;

			for (c = 0; c < song->count; c++) {
				const struct sound_cell *cell = &song->cells[c];
				int equal;

				for (how = 0; how < 4; how++)
					got[how] = sound_of(song, path, rules[k].ruleset, how, cell, x[how]);
				CHECK(got[SOUND_CALL] == got[SOUND_SOURCE] && got[SOUND_CALL] > 50000
					&& !memcmp(x[SOUND_CALL], x[SOUND_SOURCE], got[SOUND_CALL] * 8),
					"%s %s: cell %d plays other than its source cell", song->name, rules[k].name, (int)c);
				equal = got[SOUND_CALL] == got[SOUND_BEFORE] && !memcmp(x[SOUND_CALL], x[SOUND_BEFORE], got[SOUND_CALL] * 8);
				CHECK(equal == cell->quiet, "%s %s: cell %d %s", song->name, rules[k].name, (int)c,
					equal ? "changes nothing" : "is heard");
				equal = got[SOUND_CALL] == got[SOUND_IT_FORM] && !memcmp(x[SOUND_CALL], x[SOUND_IT_FORM], got[SOUND_CALL] * 8);
				CHECK(equal == (!cell->result || cell->alike), "%s %s: cell %d plays %s in the IT form", song->name, rules[k].name,
					(int)c, equal ? "the same" : "differently");
				same += equal;
				apart += !equal;
				/* a jump can leave the pattern before the row where the edit would come */
				if (!song->type)
					sound_while_playing(song, path, rules[k].ruleset, rules[k].name, cell, (int)(c & 1), x[0], x[1]);
			}
			printf("     %-28s %s: %d cells, %d of them different in the IT form\n", song->name, rules[k].name, same + apart, apart);
		}
	}
	for (how = 0; how < 4; how++)
		free(x[how]);
}

/* ------------------------------------------------------------------------ */
/* Channels that edits add to an S3M or MTM under the BASS rules (SPEC-edit 8.2)
 *
 * The modules come in pairs: in -file a channel is off and empty, and -declared is the same song with the
 * channel declared and some cells on it. s3m-renders.txt and mtm-renders.txt have what retail BASS plays
 * for both, so here an edited -file only has to play as the other module does. */

struct cell_at {
	uint32_t row, channel;
	struct tabby_song_cell source, it;
};

/* The cells b's pattern 0 has and a's hasn't, or all on a channel when a is NULL, in both forms */
static int cells_to_type(const tabby_song_sequence *a, const tabby_song_sequence *b, uint32_t only, struct cell_at *out, int most)
{
	struct tabby_song_cell was;
	tabby_edit *e;
	struct tabby_song_cell *it;
	uint32_t r, c;
	int n = 0;

	tabby_edit_begin(&e, (tabby_song_sequence *)b);
	it = tabby_edit_pattern(e, 0, 0, TABBY_FORM_IT);
	for (r = 0; it && r < 64; r++)
		for (c = 0; c < 64 && n < most; c++) {
			tabby_song_cell_get(b, 0, r, c, &out[n].source);
			if (a)
				tabby_song_cell_get(a, 0, r, c, &was);
			if (tabby_song_cell_empty(&out[n].source) || (a ? !tabby_song_cell_empty(&was) : c != only))
				continue;
			out[n].row = r;
			out[n].channel = c;
			out[n++].it = it[(size_t)r * 64 + c];
		}
	tabby_edit_end(e);
	return n;
}

/* Types the cells into pattern 0, or takes them out again. Every call has to give want. */
static void type_cells(const char *name, tabby_song_sequence *q, const struct cell_at *cells, int n, int form, int in, int want)
{
	const struct tabby_song_cell none = make_cell(0, 0, 0, 0, 0, 0);
	tabby_edit *e;
	int i, r;

	tabby_edit_begin(&e, q);
	CHECK(tabby_edit_pattern(e, 0, 0, form) != NULL, "%s: staging", name);
	for (i = 0; i < n; i++) {
		r = tabby_edit_it_cell(e, 0, cells[i].row, cells[i].channel, in ? &cells[i].it : &none);
		CHECK(r == (in ? want : TABBY_CELL_SAME), "%s: cell %d gives %d", name, i, r);
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit", name);
}

/* Whether two players give the same from here to the end of the song, or for 10 seconds */
static int same_rest(tabby_player *a, tabby_player *b)
{
	int k;

	for (k = 0; k < 150; k++)
		if (!same_call(a, b, 3000))
			return 0;
	return 1;
}

/* Whether a new player on a song and one on another play the same */
static int same_songs(const struct tabby_song *a, const struct tabby_song *b, int ruleset)
{
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);
	const int same = p && q && same_rest(p, q);

	tabby_player_destroy(p);
	tabby_player_destroy(q);
	return same;
}

static void set_channel(const char *r, tabby_song_sequence *q, uint32_t channel, const struct tabby_song_channel *to, int muted)
{
	tabby_edit *e;
	struct tabby_song_channel *c;

	tabby_edit_begin(&e, q);
	c = tabby_edit_channel(e, (int)channel);
	if (to)
		*c = *to;
	else
		c->flags = (uint8_t)((c->flags & ~TABBY_CHANNEL_MUTED) | (muted ? TABBY_CHANNEL_MUTED : 0));
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the channel", r);
}

/* Lets a player play for a while */
static void play_on(tabby_player *p, size_t frames)
{
	static float x[2 * 1000];

	for (; frames >= 1000; frames -= 1000)
		tabby_player_render(p, x, 1000, TABBY_PLAYER_FLOAT);
	tabby_player_render(p, x, frames, TABBY_PLAYER_FLOAT);
}

/* The three songs of a test: one to edit, one it's compared with once the cells are typed, and one as
 * it was. n is the number of cells to type. */
struct add_songs {
	const char *name;
	int ruleset, n;
	struct tabby_song a, typed, clean;
	struct cell_at cells[8];
};

static void add_while_playing(struct add_songs *s)
{
	static const int modes[] = { TABBY_SEEK_RESET, TABBY_SEEK_PLAYTHROUGH, TABBY_SEEK_CUT, TABBY_SEEK_KEEP };
	tabby_song_sequence *q = s->a.sequence;
	const int row = (int)s->cells[0].row;
	tabby_player *p = player_on(&s->a, s->ruleset, 0, NULL), *other = player_on(&s->clean, s->ruleset, 0, NULL);
	int k;

	/* typed and undone before their rows come: the song goes on as if nothing had been */
	CHECK(same_call(p, other, 3000), "%s: the first row", s->name);
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
	CHECK(!tabby_player_save_state(p, NULL, 0), "%s: a saved state under the BASS rules", s->name);
	CHECK(same_call(p, other, 1000), "%s: typed while it plays", s->name);
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 0, 0);
	CHECK(same_rest(p, other), "%s: undone while it plays", s->name);
	tabby_player_destroy(other);

	for (k = 0; k < 4; k++) {
		/* a seek after the edit, on a player from before it */
		tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		play_on(p, 3000);
		type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
		other = player_on(&s->typed, s->ruleset, 0, NULL);
		play_on(other, 3000);
		if (modes[k] == TABBY_SEEK_CUT || modes[k] == TABBY_SEEK_KEEP) {
			/* these keep the gain, which goes by the number of channels */
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			play_on(p, 3000);
		}
		CHECK(tabby_player_seek(p, 0, row, modes[k]) == TABBY_PLAYER_OK && tabby_player_seek(other, 0, row, modes[k]) == TABBY_PLAYER_OK
			&& same_rest(p, other), "%s: seek mode %d after the edit", s->name, modes[k]);
		tabby_player_destroy(other);
		/* undone while the channel sounds, and a seek back */
		tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		play_on(p, 20000);
		type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 0, 0);
		play_on(p, 3000);
		other = player_on(&s->clean, s->ruleset, 0, NULL);
		play_on(other, 23000);
		if (modes[k] == TABBY_SEEK_CUT || modes[k] == TABBY_SEEK_KEEP)
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
		else
			CHECK(tabby_player_seek(p, 0, row, modes[k]) == TABBY_PLAYER_OK && tabby_player_seek(other, 0, row, modes[k]) == TABBY_PLAYER_OK
				&& same_rest(p, other), "%s: seek mode %d after the undo", s->name, modes[k]);
		tabby_player_destroy(other);
	}
	tabby_player_destroy(p);
}

/* The muted flag counts once an edit has changed it, and an undo takes that back */
static void add_and_mute(struct add_songs *s)
{
	tabby_song_sequence *q = s->a.sequence;
	const uint32_t channel = s->cells[0].channel;
	const struct tabby_song_channel was = *tabby_song_sequence_channel(q, (int)channel);
	/* an S3M's channel that's off still plays its effects under the 2.0 rules */
	const int silent = s->a.sequence->profile.format == TABBY_SONG_FORMAT_MTM || s->ruleset == TABBY_SONG_RULES_BASS18;
	struct tabby_song_channel *c;
	tabby_edit *e;
	int k;

	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
	CHECK(tabby_song_sequence_channel(q, (int)channel)->flags == was.flags && !was.mute_edited, "%s: the muted flag changed", s->name);
	for (k = 0; k < 2; k++) {
		set_channel(s->name, q, channel, NULL, 0);
		type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
		CHECK(!same_songs(&s->a, &s->clean, s->ruleset), "%s: unmuted, and silent", s->name);
		/* the call goes by the flag this edit gives the channel */
		tabby_edit_begin(&e, q);
		tabby_edit_channel(e, (int)channel)->flags |= TABBY_CHANNEL_MUTED;
		tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		CHECK(tabby_edit_it_cell(e, 0, s->cells[0].row, channel, &s->cells[0].it) == TABBY_CELL_DIFFERS, "%s: muted in the same edit", s->name);
		tabby_edit_end(e);
		set_channel(s->name, q, channel, NULL, 1);
		type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_DIFFERS);
		CHECK(silent ? same_songs(&s->a, &s->clean, s->ruleset) : s->n == 1 || !same_songs(&s->a, &s->typed, s->ruleset),
			"%s: muted, and heard", s->name);
	}
	set_channel(s->name, q, channel, &was, 0);
	c = (struct tabby_song_channel *)tabby_song_sequence_channel(q, (int)channel);
	CHECK(!memcmp(c, &was, sizeof(was)), "%s: the undo left the channel different", s->name);
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
	CHECK(same_songs(&s->a, &s->typed, s->ruleset), "%s: after the undo", s->name);
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 0, 0);
}

static void add_pair(struct add_songs *s)
{
	tabby_song_sequence *q = s->a.sequence;
	const struct cell_at far[1] = { { 3, 40, { 0 }, make_cell(61, 1, 0, 0, 0, 0) } };
	int k;

	s->n = cells_to_type(q, s->typed.sequence, 0, s->cells, 8);
	CHECK(s->n > 0 && !same_songs(&s->a, &s->typed, s->ruleset), "%s: %d cells, or the same song", s->name, s->n);
	if (s->n <= 0)
		return;
	for (k = 0; k < 2; k++) {
		const int form = k ? TABBY_FORM_IT : TABBY_FORM_SOURCE;

		type_cells(s->name, q, s->cells, s->n, form, 1, TABBY_CELL_SAME);
		CHECK(same_songs(&s->a, &s->typed, s->ruleset), "%s: typed in form %d", s->name, k);
		type_cells(s->name, q, s->cells, s->n, form, 0, 0);
		CHECK(same_songs(&s->a, &s->clean, s->ruleset), "%s: taken out in form %d", s->name, k);
		if (!k) {
			/* the pattern is in the source form up to here */
			add_while_playing(s);
			add_and_mute(s);
			if (q->profile.format == TABBY_SONG_FORMAT_S3M) {
				/* a header has 32 channels */
				type_cells(s->name, q, far, 1, form, 1, TABBY_CELL_DIFFERS);
				CHECK(same_songs(&s->a, &s->clean, s->ruleset), "%s: channel 40", s->name);
				type_cells(s->name, q, far, 1, form, 0, 0);
			}
		}
	}
	if (q->profile.format == TABBY_SONG_FORMAT_MTM) {
		/* in the IT form an MTM has 64 */
		type_cells(s->name, q, far, 1, TABBY_FORM_IT, 1, TABBY_CELL_SAME);
		CHECK(!same_songs(&s->a, &s->clean, s->ruleset), "%s: channel 40", s->name);
	}
}

/* The file has cells on the channel, so it stays off, whatever is typed or taken out */
static void add_kept(struct add_songs *s)
{
	tabby_song_sequence *q = s->a.sequence;
	const int mtm = q->profile.format == TABBY_SONG_FORMAT_MTM;
	int k, off;

	s->n = cells_to_type(NULL, q, 2, s->cells, 8);
	CHECK(s->n == 4, "%s: %d cells", s->name, s->n);
	if (mtm) {
		/* another channel past it takes it in, but not its effects */
		const struct cell_at tempo[1] = { { 1, 2, { 0 }, make_cell(0, 0, 0, 0, TABBY_CMD_IT_LETTER('T'), 0x60) } };
		const struct cell_at past[1] = { { 1, 3, { 0 }, make_cell(61, 1, 0, 0, 0, 0) } };

		type_cells(s->name, q, past, 1, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
		type_cells(s->name, s->clean.sequence, past, 1, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
		type_cells(s->name, q, tempo, 1, TABBY_FORM_SOURCE, 1, TABBY_CELL_DIFFERS);
		CHECK(same_songs(&s->a, &s->clean, s->ruleset) && !same_songs(&s->a, &s->typed, s->ruleset), "%s: a channel past it", s->name);
		type_cells(s->name, q, past, 1, TABBY_FORM_SOURCE, 0, 0);
		type_cells(s->name, s->clean.sequence, past, 1, TABBY_FORM_SOURCE, 0, 0);
		type_cells(s->name, q, tempo, 1, TABBY_FORM_SOURCE, 0, 0);
	}
	for (k = 0; k < 4; k++) {
		const int form = k < 2 ? TABBY_FORM_SOURCE : TABBY_FORM_IT;

		type_cells(s->name, q, s->cells, k ? s->n : 1, form, 1, TABBY_CELL_DIFFERS);
		CHECK(same_songs(&s->a, &s->clean, s->ruleset), "%s: stored again, round %d", s->name, k);
		if (k & 1)
			type_cells(s->name, q, s->cells, s->n, form, 0, 0);
	}
	/* an S3M's flag is in its header, unless it's an AdLib channel's, and an MTM's isn't */
	set_channel(s->name, q, 2, NULL, 1);
	set_channel(s->name, q, 2, NULL, 0);
	off = mtm || tabby_song_sequence_channel(q, 2)->setting == 16;
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_IT, 1, off ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME);
	CHECK(same_songs(&s->a, &s->clean, s->ruleset) == off, "%s: unmuted", s->name);
}

/* BASS 1.8 plays the volumes of channel 1, which has nothing else, on the first channel that's used. An
 * added channel below it doesn't take them. */
static void add_below(struct add_songs *s)
{
	tabby_song_sequence *q = s->a.sequence;
	/* no such instrument, so it isn't heard itself */
	const struct cell_at cell[1] = { { 1, 0, { 0 }, make_cell(61, 99, 0, 0, 0, 0) } };

	type_cells(s->name, q, cell, 1, TABBY_FORM_SOURCE, 1, TABBY_CELL_SAME);
	CHECK(same_songs(&s->a, &s->clean, s->ruleset), "%s: the volumes moved", s->name);
	s->n = cells_to_type(NULL, q, 1, s->cells, 8);
	type_cells(s->name, q, s->cells, s->n, TABBY_FORM_SOURCE, 0, 0);
	CHECK(s->n > 0 && !same_songs(&s->a, &s->clean, s->ruleset), "%s: the volumes do nothing", s->name);
}

static void add_channel(int n, char **files)
{
	int pairs = 0, kept = 0, below = 0, i, k;

	for (i = 0; i < n; i++)
		for (k = 1; k < RULES && bad < 20; k++) {
			struct add_songs s;
			char other[1024];
			char *dash;
			const int is_kept = strstr(files[i], "-kept.") != NULL, volumes = strstr(files[i], "-volumes.") != NULL;

			if (!strstr(files[i], "-file.") && !is_kept && !(volumes && rules[k].ruleset == TABBY_SONG_RULES_BASS18))
				continue;
			memset(&s, 0, sizeof(s));
			s.name = files[i];
			s.ruleset = rules[k].ruleset;
			snprintf(other, sizeof(other), "%s", files[i]);
			if (!is_kept && !volumes) {
				dash = strrchr(other, '-');
				snprintf(dash, sizeof(other) - (size_t)(dash - other), "-declared%s", strrchr(files[i], '.'));
			}
			if (import(files[i], s.ruleset, NULL, &s.a) != TABBY_SONG_OK || import(other, s.ruleset, NULL, &s.typed) != TABBY_SONG_OK
			    || import(files[i], s.ruleset, NULL, &s.clean) != TABBY_SONG_OK) {
				CHECK(0, "%s: no songs", files[i]);
			} else if (is_kept) {
				add_kept(&s);
				kept++;
			} else if (volumes) {
				add_below(&s);
				below++;
			} else {
				add_pair(&s);
				pairs++;
			}
			tabby_song_release(&s.a);
			tabby_song_release(&s.typed);
			tabby_song_release(&s.clean);
		}
	CHECK(bad || (pairs && kept && below), "%d pairs, %d kept, %d below", pairs, kept, below);
	printf("     %d pairs, %d with a channel that stays off\n", pairs, kept);
}

/* ------------------------------------------------------------------------ */
/* The restart rewrite (SPEC-edit 3.2) */

/* Whether the IT rules' cells and orders are the same for two songs */
static int same_it_cells(const struct tabby_song *a, const struct tabby_song *b)
{
	struct tabby_song_mem mem;
	struct tabby_itr_song x, y;
	int same;
	uint32_t p, k, c;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_itr_derive(a->sequence, &mem, &x) != TABBY_SONG_OK || tabby_itr_derive(b->sequence, &mem, &y) != TABBY_SONG_OK)
		return 0;
	same = !memcmp(x.orders, y.orders, sizeof(x.orders));
	for (p = 0; p < 240 && same; p++) {
		same = x.pat[p].rows == y.pat[p].rows;
		for (k = 0; same && x.pat[p].rows > 0 && k < (uint32_t)x.pat[p].rows; k++)
			for (c = 0; same && c < 64; c++) {
				struct tabby_song_cell m = make_cell(TABBY_NOTE_NONE, 0, 0, 0, 0, 0), n = m;

				if (c < x.pat[p].width)
					tabby_itr_to_cell(&x.pat[p].cells[(size_t)k * x.pat[p].width + c], &m);
				if (c < y.pat[p].width)
					tabby_itr_to_cell(&y.pat[p].cells[(size_t)k * y.pat[p].width + c], &n);
				same = !memcmp(&m, &n, sizeof(m));
			}
	}
	tabby_itr_free(&x);
	tabby_itr_free(&y);
	return same;
}

/* The same after a rewrite: b has the jump that the conversion adds to a, which still has its restart
 * order, and the conversion adds none to b */
static int same_for_it(const struct tabby_song *a, const struct tabby_song *b)
{
	struct tabby_song_mem mem;
	struct tabby_itr_song y;
	int jump;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_itr_derive(b->sequence, &mem, &y) != TABBY_SONG_OK)
		return 0;
	jump = y.jump_pattern;
	tabby_itr_free(&y);
	return jump < 0 && same_it_cells(a, b);
}

/* The frame where two songs' output differs, up to the end of a (or for ten minutes), or -1. last gets
 * whether a ended in its last order. */
static long first_difference(const struct tabby_song *a, const struct tabby_song *b, int ruleset, long *length, int *order)
{
	struct tabby_player_position pos;
	static float x[2 * 1024], y[2 * 1024];
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);
	long at = 0, found = -1;
	size_t n, k;

	while (p && q && found < 0 && at < 600L * 44100 && (n = tabby_player_render(p, x, 1024, TABBY_PLAYER_FLOAT)) > 0) {
		if (tabby_player_render(q, y, n, TABBY_PLAYER_FLOAT) != n || memcmp(x, y, n * 8)) {
			for (k = 0; k < n && !memcmp(&x[2 * k], &y[2 * k], 8); k++)
				;
			found = at + (long)k;
		}
		at += (long)n;
		if (n < 1024)
			break;
	}
	if (p) {
		tabby_player_position(p, &pos);
		*order = pos.order;
	}
	CHECK(p && q && at > 0, "a player to compare");
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	*length = at;
	return found;
}

/* What a rewrite did: its result, or -1 when the song has none */
static int rewrite(struct tabby_song *song, const struct tabby_song *was, const char *name)
{
	struct tabby_song_mem mem;
	struct tabby_itr_song itr;
	tabby_edit *e;
	int r, jump, source;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_itr_derive(was->sequence, &mem, &itr) != TABBY_SONG_OK)
		return -1;
	jump = itr.jump_pattern;
	source = jump >= 0 && was->sequence->patterns[itr.copy_of >= 0 ? itr.copy_of : jump].form == TABBY_FORM_SOURCE;
	tabby_itr_free(&itr);
	tabby_edit_begin(&e, song->sequence);
	r = tabby_edit_restart_rewrite(e);
	CHECK(r == TABBY_RESTART_OWN_FORM || (r == TABBY_RESTART_IT_FORM && jump >= 0), "%s: the rewrite gives %d", name, r);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the rewrite", name);
	if (jump < 0) {
		CHECK(song->sequence->settings.restart == was->sequence->settings.restart, "%s: a restart order gone without a jump", name);
		return -1;
	}
	CHECK(source && song->sequence->settings.restart == 0, "%s: the restart order", name);
	CHECK(song->sequence->patterns[jump].form == (r ? TABBY_FORM_IT : TABBY_FORM_SOURCE), "%s: %d, and the other form", name, r);
	CHECK(same_for_it(was, song), "%s: the IT rules read another song", name);
	return r;
}

/* A rewrite whose pattern the program then stages in the IT form, in the same edit: the grid has what the
 * IT rules play. After that, every allocation of the two failed in turn. */
static void rewrite_to_it_form(struct tabby_song *song, struct counting *c, const char *name)
{
	struct tabby_song_mem mem;
	struct tabby_itr_song itr;
	const struct tabby_itr_pattern *pat;
	struct tabby_song_cell *grid;
	tabby_edit *e;
	unsigned long total;
	uint32_t p, k;
	int r, same = 1;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_itr_derive(song->sequence, &mem, &itr) != TABBY_SONG_OK)
		return;
	if (itr.jump_pattern < 0) {
		tabby_itr_free(&itr);
		return;
	}
	p = (uint32_t)itr.jump_pattern;
	pat = &itr.pat[p];
	c->calls = c->fail_at = 0;
	tabby_edit_begin(&e, song->sequence);
	tabby_edit_restart_rewrite(e);
	grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_IT);
	for (k = 0; grid && k < (uint32_t)pat->rows * 64; k++) {
		struct tabby_song_cell want = make_cell(TABBY_NOTE_NONE, 0, 0, 0, 0, 0);

		if (k % 64 < pat->width)
			tabby_itr_to_cell(&pat->cells[k / 64 * pat->width + k % 64], &want);
		same &= !memcmp(&want, &grid[k], sizeof(want));
	}
	CHECK(grid && same && !tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE), "%s: the IT form after the rewrite", name);
	tabby_itr_free(&itr);
	tabby_edit_end(e);
	total = c->calls;
	for (c->fail_at = 2; c->fail_at <= total && bad < 20; c->fail_at++) {
		const size_t before = c->live;

		c->calls = 0;
		if (tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
			continue;
		r = tabby_edit_restart_rewrite(e);
		if (r >= 0)
			r = tabby_edit_pattern(e, p, 0, TABBY_FORM_IT) ? 0 : TABBY_SONG_ERR_NOMEM;
		CHECK(r == TABBY_SONG_ERR_NOMEM && tabby_edit_prepare(e) == TABBY_SONG_ERR_NOMEM, "%s: allocation %lu gives %d", name, c->fail_at, r);
		tabby_edit_end(e);
		CHECK(c->live == before, "%s: allocation %lu leaves memory", name, c->fail_at);
	}
	c->fail_at = 0;
}

/* Gives a song a restart order and an order list that ends with its pattern 0, which is as the file
 * has it unless full is set */
enum { END_ONCE, END_TWICE, END_FULL, ENDS };

static int restart_song(tabby_song_sequence *q, int end)
{
	static const uint8_t lists[ENDS][4] = { { 1, 2, 0 }, { 0, 1, 2, 0 }, { 1, 2, 0 } };
	const int xm = q->profile.format == TABBY_SONG_FORMAT_XM, mo3 = q->profile.format == TABBY_SONG_FORMAT_MO3, rows = tabby_song_pattern_rows(q, 0);
	struct tabby_song_cell *c;
	tabby_edit *e;
	int p, r, n;

	tabby_edit_begin(&e, q);
	for (p = 1; p < 3; p++) {
		/* the notes of pattern 0's first rows */
		c = tabby_edit_pattern(e, (uint32_t)p, 64, TABBY_FORM_SOURCE);
		for (r = 0; c && r < 4 && r < rows; r++)
			for (n = 0; n < 4; n++) {
				struct tabby_song_cell *to = &c[64 * r * p + n];

				tabby_song_cell_get(q, 0, (uint32_t)r, (uint32_t)n, to);
				memset(to->type, 0, sizeof(to->type));
				memset(to->param, 0, sizeof(to->param));
			}
	}
	if (end == END_FULL) {
		c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
		if (c) {
			/* The effect is a volume, which the IT rules read as one in the volume column. So they
			 * put the jump beside it, and the format's effect column has no room. */
			c += 64 * (rows - 1);
			memset(c, 0, sizeof(*c));
			if (xm) {
				c->type[0] = TABBY_CMD_XM_PAN;
				c->param[0] = 5;
			}
			c->type[mo3 ? 0 : 1] = (uint16_t)(mo3 ? TABBY_CMD_MO3 + 15 : xm ? TABBY_CMD_XM_EFFECT(12) : TABBY_CMD_MOD_FX + 12);
			c->param[mo3 ? 0 : 1] = 20;
		}
	}
	tabby_edit_orders(e, lists[end], end == END_TWICE ? 4 : 3, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	tabby_edit_settings(e)->restart = 1;
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

/* Whether pattern 0 can't have the jump in the source form. An MO3's can have cells with more commands
 * than that form's four. A cell of a MOD, and of an MO3 made from one, has a volume or an effect, so a
 * volume where the jump goes is in its way. An XM's cells have room for both. */
static int no_room(const tabby_song_sequence *q)
{
	struct tabby_song_mem mem;
	struct tabby_itr_pattern pat;
	struct tabby_itr_cell one;
	struct tabby_song_cell c;
	const int from = q->profile.format == TABBY_SONG_FORMAT_MO3 ? q->profile.made_from : q->profile.format;
	int cut = 0;
	uint32_t k, last;

	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	if (tabby_itr_derive_pattern(q, 0, &mem, &pat) != TABBY_SONG_OK)
		return 0;
	for (k = 0; pat.rows > 0 && k < (uint32_t)pat.rows * pat.width; k++) {
		tabby_song_cell_get(q, 0, k / pat.width, k % pat.width, &c);
		tabby_itr_source_cell(q, &c, k % pat.width, &one);
		cut |= memcmp(&one, &pat.cells[k], sizeof(one)) != 0;
	}
	last = pat.rows > 0 ? ((uint32_t)pat.rows - 1) * pat.width : 0;
	for (k = 0; k < pat.width && pat.cells[last + k].ft != TABBY_ITR_FX_NONE; k++)
		;
	if (k < pat.width && from == TABBY_SONG_FORMAT_MOD)
		cut |= pat.cells[last + k].vt != 0;
	tabby_itr_free_pattern(&mem, &pat);
	return cut;
}

/* The first order of 255, or the length of the list */
static int end_order(const tabby_song_sequence *q)
{
	int i;

	for (i = 0; i < (int)q->order_length && q->orders[i] != 255; i++)
		;
	return i;
}

static void restart(int n, char **files)
{
	static const char *const kinds[] = { "XM", "MOD", "MO3 from XM", "MO3 from MOD" };
	unsigned long songs[4][ENDS][2], own[2] = { 0, 0 }, ends[4] = { 0, 0, 0, 0 };
	int i, k, end, kind, r, cut, order;

	memset(songs, 0, sizeof(songs));
	for (i = 0; i < n && bad < 20; i++)
		for (end = -1; end < ENDS; end++)
			for (k = 1; k < RULES; k++) {
				struct tabby_song a, b;
				struct counting c;
				struct tabby_song_allocator alloc;
				const struct tabby_song_profile *pr;
				tabby_player *p;
				uint32_t slot;
				char name[1100];
				long at, length;

				memset(&c, 0, sizeof(c));
				alloc.alloc = c_alloc;
				alloc.free = c_free;
				alloc.user = &c;
				if (import(files[i], rules[k].ruleset, NULL, &a) != TABBY_SONG_OK)
					continue;
				if (import(files[i], rules[k].ruleset, &alloc, &b) != TABBY_SONG_OK) {
					tabby_song_release(&a);
					continue;
				}
				pr = &a.sequence->profile;
				kind = pr->format == TABBY_SONG_FORMAT_XM ? 0 : pr->format == TABBY_SONG_FORMAT_MOD ? 1
					: pr->format != TABBY_SONG_FORMAT_MO3 ? -1 : pr->made_from == TABBY_SONG_FORMAT_XM ? 2
					: pr->made_from == TABBY_SONG_FORMAT_MOD ? 3 : -1;
				snprintf(name, sizeof(name), "%s %s end %d", files[i], rules[k].name, end);
				/* the file as it is, and then the songs made from it, for a few of each kind */
				if (kind < 0 || (end >= 0 && (songs[kind][end][0] + songs[kind][end][1] >= 12
				    || tabby_song_pattern_rows(a.sequence, 0) < 1)))
					goto next;
				/* BASS doesn't load every MOD */
				p = player_on(&a, rules[k].ruleset, 0, NULL);
				if (!p)
					goto next;
				tabby_player_destroy(p);
				if (end >= 0)
					CHECK(restart_song(a.sequence, end) == TABBY_SONG_OK && restart_song(b.sequence, end) == TABBY_SONG_OK, "%s: the song", name);
				cut = no_room(a.sequence);
				rewrite_to_it_form(&b, &c, name);
				r = rewrite(&b, &a, name);
				/* without a free number for the copy there's no jump */
				for (slot = 3; slot < 240 && tabby_song_pattern_rows(a.sequence, slot) >= 0; slot++)
					;
				if (end == END_TWICE && slot == 240)
					cut = -1;
				CHECK(end < 0 || r == cut, "%s: %d", name, r);
				if (r < 0)
					goto next;
				if (end < 0)
					own[r]++;
				else
					songs[kind][end][r]++;
				at = first_difference(&a, &b, rules[k].ruleset, &length, &order);
				ends[kind] += order + 1 == (int)a.sequence->order_length;
				/* In the IT form BASS can play the other cells differently. The jump comes before
				 * an order of 255, which 2.0 plays in an XM. */
				CHECK(at < 0 || r == TABBY_RESTART_IT_FORM || order >= end_order(a.sequence), "%s: result %d, other sound at frame %ld of %ld", name, r, at, length);
			next:
				tabby_song_release(&a);
				tabby_song_release(&b);
			}
	for (kind = 0; kind < 4; kind++)
		printf("     %s: %lu songs that end in a pattern used once, %lu more than once, %lu with a volume there; %lu in the IT form, and %lu played to the last order\n",
			kinds[kind], songs[kind][END_ONCE][0] + songs[kind][END_ONCE][1], songs[kind][END_TWICE][0] + songs[kind][END_TWICE][1],
			songs[kind][END_FULL][0] + songs[kind][END_FULL][1], songs[kind][END_ONCE][1] + songs[kind][END_TWICE][1] + songs[kind][END_FULL][1], ends[kind]);
	CHECK(bad || songs[1][END_FULL][1], "no jump without room");
	printf("     %lu files with a restart of their own, and %lu in the IT form\n", own[0], own[1]);
}

/* ------------------------------------------------------------------------ */
/* A pattern converted to the IT form in one edit and brought back in the next, as an undo does it */

/* What an undo keeps of a pattern, or of all when only is -1 */
struct kept_pattern {
	int32_t rows;
	struct tabby_song_cell *cells;
};

static void to_it_form(const char *name, tabby_song_sequence *q, int only, struct kept_pattern kept[256])
{
	const int is_669 = q->profile.format == TABBY_SONG_FORMAT_669;
	tabby_edit *e;
	uint32_t p, r, c;

	memset(kept, 0, 256 * sizeof(*kept));
	tabby_edit_begin(&e, q);
	for (p = 0; p < 256 && p < tabby_song_sequence_pattern_slots(q); p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);

		if ((only >= 0 && p != (uint32_t)only) || rows < 0 || (rows == 0 && !is_669))
			continue;
		/* a 669 pattern without rows plays as one with 32 empty ones */
		kept[p].rows = rows ? rows : 32;
		kept[p].cells = calloc((size_t)kept[p].rows * 64, sizeof(*kept[p].cells));
		for (r = 0; r < (uint32_t)rows; r++)
			for (c = 0; c < 64; c++)
				tabby_song_cell_get(q, p, r, c, &kept[p].cells[64 * r + c]);
		CHECK(tabby_edit_pattern(e, p, 0, TABBY_FORM_IT) != NULL, "%s: pattern %u in the IT form", name, p);
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the conversion", name);
	/* the rows the IT rules play */
	for (p = 0; p < 256; p++)
		if (kept[p].cells)
			CHECK(tabby_song_pattern_rows(q, p) == (is_669 && kept[p].rows < 32 ? 32 : kept[p].rows),
				"%s: pattern %u has %d rows in the IT form", name, p, (int)tabby_song_pattern_rows(q, p));
}

static void to_own_form(const char *name, tabby_song_sequence *q, struct kept_pattern kept[256])
{
	struct tabby_song_cell *grid;
	tabby_edit *e;
	uint32_t p;

	tabby_edit_begin(&e, q);
	for (p = 0; p < 256; p++) {
		if (!kept[p].cells)
			continue;
		CHECK(tabby_song_pattern_form(q, p) == TABBY_FORM_IT, "%s: pattern %u wasn't converted", name, p);
		tabby_edit_pattern_remove(e, p);
		grid = tabby_edit_pattern(e, p, (uint32_t)kept[p].rows, TABBY_FORM_SOURCE);
		CHECK(grid && tabby_song_cell_empty(&grid[0]), "%s: pattern %u staged again", name, p);
		if (grid)
			memcpy(grid, kept[p].cells, (size_t)kept[p].rows * 64 * sizeof(*grid));
		free(kept[p].cells);
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the way back", name);
}

/* The stored cells, rows and forms of all patterns */
static int same_stored(const tabby_song_sequence *a, const tabby_song_sequence *b)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(a);
	struct tabby_song_cell x, y;
	uint32_t p, r, c;

	if (slots != tabby_song_sequence_pattern_slots(b))
		return 0;
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(a, p);

		if ((rows != tabby_song_pattern_rows(b, p) && !(rows == 0 && tabby_song_pattern_rows(b, p) == 32)) || tabby_song_pattern_form(a, p) != tabby_song_pattern_form(b, p))
			return 0;
		for (r = 0; rows > 0 && r < (uint32_t)rows; r++)
			for (c = 0; c < 64; c++) {
				tabby_song_cell_get(a, p, r, c, &x);
				tabby_song_cell_get(b, p, r, c, &y);
				if (memcmp(&x, &y, sizeof(x)))
					return 0;
			}
	}
	return 1;
}

/* The pattern of the order list that's named most often. When that's once, the list gets it again at
 * the end, in both songs. */
static int repeated_pattern(tabby_song_sequence *a, tabby_song_sequence *b)
{
	uint8_t list[256];
	uint32_t length, i, named[256];
	const uint8_t *orders = tabby_song_sequence_orders(a, &length);
	tabby_song_sequence *const both[2] = { a, b };
	tabby_edit *e;
	int best = -1, k;

	memset(named, 0, sizeof(named));
	for (i = 0; i < length; i++)
		if (tabby_song_pattern_rows(a, orders[i]) > 0 && ++named[orders[i]] > (best < 0 ? 0 : named[best]))
			best = orders[i];
	if (best < 0 || named[best] > 1)
		return best;
	/* right after the first one, so that it plays soon */
	for (i = 0; orders[i] != best; i++)
		;
	if (length > 255)
		length = 255;
	memcpy(list, orders, i + 1);
	list[i + 1] = (uint8_t)best;
	memcpy(list + i + 2, orders + i + 1, length > i + 1 ? length - i - 1 : 0);
	for (k = 0; k < 2; k++) {
		tabby_edit_begin(&e, both[k]);
		tabby_edit_orders(e, list, length + 1, tabby_song_orders_form(both[k]), TABBY_KEEP_ORDER_NUMBER);
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "the orders");
	}
	return best;
}

static void form_back(int n, char **files)
{
	static const int formats[] = { TABBY_SONG_FORMAT_XM, TABBY_SONG_FORMAT_MOD, TABBY_SONG_FORMAT_MTM, TABBY_SONG_FORMAT_S3M,
		TABBY_SONG_FORMAT_MO3 };
	struct kept_pattern kept[256];
	unsigned long seen[16][RULES], heard[16][RULES], cut = 0;
	int i, k, all;

	memset(seen, 0, sizeof(seen));
	memset(heard, 0, sizeof(heard));
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			tabby_player *p, *q;
			char name[1100];
			int format, pattern, sound;

			if (import(files[i], rules[k].ruleset, NULL, &a) != TABBY_SONG_OK)
				continue;
			import(files[i], rules[k].ruleset, NULL, &b);
			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			format = a.sequence->profile.format;
			p = q = NULL;
			pattern = format == TABBY_SONG_FORMAT_IT ? -1 : repeated_pattern(a.sequence, b.sequence);
			if (pattern < 0)
				goto next;
			if (n > 100 && seen[format][k]++ % 8)
				sound = 0;    /* one in eight of a long list */
			else
				sound = 1;
			for (all = 0; all < 2; all++) {
				to_it_form(name, b.sequence, all ? -1 : pattern, kept);
				to_own_form(name, b.sequence, kept);
				CHECK(same_stored(a.sequence, b.sequence), "%s: other cells", name);
				if (!same_it_cells(&a, &b)) {
					/* more commands than a grid keeps */
					CHECK(format == TABBY_SONG_FORMAT_MO3, "%s: the IT rules read other cells", name);
					cut++;
					goto next;
				}
			}
			if (!sound)
				goto next;
			/* from the top, on new players */
			p = player_on(&a, rules[k].ruleset, 0, NULL);
			q = player_on(&b, rules[k].ruleset, 0, NULL);
			if (!p || !q) {
				CHECK(!p && !q, "%s: only one of them plays", name);
				goto next;
			}
			CHECK(same_rest(p, q), "%s: from the top", name);
			/* there and back while it plays, between two calls */
			for (all = 0; all < 2; all++) {
				tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
				tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
				CHECK(same_call(p, q, 4000), "%s: the start", name);
				to_it_form(name, b.sequence, all ? -1 : pattern, kept);
				to_own_form(name, b.sequence, kept);
				CHECK(same_rest(p, q), "%s: there and back while it plays", name);
			}
			/* With some of it played in the IT form. The other player gets as far, since the voices
			 * a seek cuts fade out under the IT rules. */
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
			play_on(p, 37000);
			play_on(q, 4000);
			to_it_form(name, b.sequence, pattern, kept);
			play_on(q, 30000);
			to_own_form(name, b.sequence, kept);
			play_on(q, 3000);
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
			CHECK(same_rest(p, q), "%s: a reset after it played in the IT form", name);
			heard[format][k]++;
		next:
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	for (i = 0; i < 5; i++)
		for (k = 0; k < RULES; k++)
			CHECK(bad || n < 100 || heard[formats[i]][k], "no song of format %d under %s", formats[i], rules[k].name);
	for (i = 0; i < 16; i++)
		if (heard[i][0])
			printf("     format %d: %lu, %lu and %lu songs heard\n", i, heard[i][0], heard[i][1], heard[i][2]);
	printf("     %lu MO3 songs with cells a grid cuts\n", cut);
}

/* Which notes a cell can have: up to 120 everywhere but in an MO3's own form, which has as
 * many more as its tracks are shifted by, and 57 on top when it was made from a MOD or MTM */
static void note_range(void)
{
	static const int formats[] = { TABBY_SONG_FORMAT_IT, TABBY_SONG_FORMAT_S3M, TABBY_SONG_FORMAT_XM, TABBY_SONG_FORMAT_MOD,
		TABBY_SONG_FORMAT_MTM, TABBY_SONG_FORMAT_669, TABBY_SONG_FORMAT_STM, TABBY_SONG_FORMAT_ULT, TABBY_SONG_FORMAT_OKT,
		TABBY_SONG_FORMAT_FAR, TABBY_SONG_FORMAT_MDL, TABBY_SONG_FORMAT_PSM, TABBY_SONG_FORMAT_PSM16,
		TABBY_SONG_FORMAT_MO3 };
	static const struct { int from, last; } made[] = { { TABBY_SONG_FORMAT_IT, 120 }, { TABBY_SONG_FORMAT_XM, 132 },
		{ TABBY_SONG_FORMAT_MOD, 189 }, { TABBY_SONG_FORMAT_S3M, 132 }, { TABBY_SONG_FORMAT_MTM, 190 } };
	struct tabby_song_cell c;
	int i, k, form, n;

	memset(&c, 0, sizeof(c));
	for (i = 0; i < (int)(sizeof(formats) / sizeof(formats[0])); i++)
		for (k = 0; k < 5; k++)
			for (form = 0; form < 2; form++)
				for (n = 0; n < 0x10000; n++) {
					const int last = form ? 120 : formats[i] == TABBY_SONG_FORMAT_MOD ? 4095
						: formats[i] == TABBY_SONG_FORMAT_MO3 ? made[k].last : 120;

					/* the special notes: an ignored one for every value of an MO3's track that isn't
					 * a note, only the S3M's in the rest, an MDL's key off, and none of either in the IT form */
					const int special = formats[i] == TABBY_SONG_FORMAT_MOD && !form ? 0x10000
						: form || formats[i] == TABBY_SONG_FORMAT_IT ? 0xFFFD
						: formats[i] == TABBY_SONG_FORMAT_669 || formats[i] == TABBY_SONG_FORMAT_MTM
							|| formats[i] == TABBY_SONG_FORMAT_FAR ? 0x10000
						: formats[i] == TABBY_SONG_FORMAT_MDL ? TABBY_NOTE_OFF
						: formats[i] != TABBY_SONG_FORMAT_MO3 ? 0xFFFC : made[k].last > 133 ? 0xFFB1 : 0xFF78;

					c.note = (uint16_t)n;
					if (tabby_song_cell_ok(&c, formats[i], made[k].from, form) != (n <= last || n >= special)) {
						CHECK(0, "note %d, form %d, format %d made from %d", n, form, formats[i], made[k].from);
						break;
					}
				}
}

/* The first source cell with a note above 120 */
static int find_high(const tabby_song_sequence *q, uint32_t *pattern, uint32_t *row, uint32_t *channel)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	struct tabby_song_cell c;
	uint32_t p, r, ch;

	for (p = 0; p < slots; p++)
		for (r = 0; (int32_t)r < tabby_song_pattern_rows(q, p); r++)
			for (ch = 0; ch < 64; ch++) {
				tabby_song_cell_get(q, p, r, ch, &c);
				if (c.note > TABBY_NOTE_LAST && c.note < 0xFF00) {
					*pattern = p;
					*row = r;
					*channel = ch;
					return 1;
				}
			}
	return 0;
}

/* From the top on new players */
static void same_from_top(const char *name, const char *what, struct tabby_song *a, struct tabby_song *b, int ruleset)
{
	tabby_player *p = player_on(a, ruleset, 0, NULL), *q = player_on(b, ruleset, 0, NULL);

	CHECK(!p == !q, "%s: only one of them plays, %s", name, what);
	if (p && q)
		CHECK(same_rest(p, q), "%s: it sounds different, %s", name, what);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
}

static void high_notes(int n, char **files)
{
	unsigned long songs[16][RULES];
	int i, k;

	memset(songs, 0, sizeof(songs));
	note_range();
	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			struct tabby_song_cell was, shown, it, now, *grid;
			struct kept_pattern kept[256];
			uint32_t p, r, c;
			tabby_edit *e;
			char name[1100];
			int from, kept_note;

			if (import(files[i], rules[k].ruleset, NULL, &a) != TABBY_SONG_OK)
				continue;
			if (a.sequence->profile.format != TABBY_SONG_FORMAT_MO3 || !find_high(a.sequence, &p, &r, &c)) {
				tabby_song_release(&a);
				continue;
			}
			import(files[i], rules[k].ruleset, NULL, &b);
			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			from = a.sequence->profile.made_from;
			tabby_song_cell_get(a.sequence, p, r, c, &was);

			/* staged as it is */
			tabby_edit_begin(&e, b.sequence);
			stage_all(e, b.sequence, TABBY_FORM_SOURCE);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a copy", name);
			CHECK(same_stored(a.sequence, b.sequence), "%s: a copy has other cells", name);
			same_from_top(name, "a copy", &a, &b, rules[k].ruleset);

			/* another instrument typed in the cell, as a tracker that shows IT cells does */
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE);
			{
				struct tabby_itr_cell read;

				tabby_itr_source_cell(b.sequence, &was, c, &read);
				tabby_itr_to_cell(&read, &shown);
			}
			CHECK(shown.note == TABBY_NOTE_NONE, "%s: the IT rules read note %d", name, shown.note);
			/* deleted there: the note stays, and the result says that BASS still plays it */
			memset(&it, 0, sizeof(it));
			kept_note = tabby_song_sequence_rulesets(b.sequence) & (1u << TABBY_SONG_RULES_BASS20 | 1u << TABBY_SONG_RULES_BASS18)
				? TABBY_CELL_DIFFERS : TABBY_CELL_SAME;
			CHECK(tabby_edit_it_cell(e, p, r, c, &it) == kept_note, "%s: an empty cell over the note", name);
			CHECK(grid[r * 64 + c].note == was.note && !grid[r * 64 + c].instrument, "%s: an empty cell gave note %d", name,
				grid[r * 64 + c].note);
			memset(&grid[r * 64 + c], 0, sizeof(*grid));
			CHECK(tabby_edit_it_cell(e, p, r, c, &it) == TABBY_CELL_SAME && tabby_song_cell_empty(&grid[r * 64 + c]),
				"%s: an empty cell over an empty one", name);
			grid[r * 64 + c] = was;
			it = shown;
			it.instrument = shown.instrument == 1 ? 2 : 1;
			CHECK(tabby_edit_it_cell(e, p, r, c, &it) == kept_note,
				"%s: an instrument beside the note", name);
			now = grid[r * 64 + c];
			CHECK(now.note == was.note && now.instrument == it.instrument && !memcmp(now.type, was.type, sizeof(now.type))
				&& !memcmp(now.param, was.param, sizeof(now.param)), "%s: the instrument changed more", name);
			/* and a volume */
			it.type[0] = TABBY_CMD_IT_VOLUME;
			it.param[0] = 33;
			it.type[1] = TABBY_CMD_NONE;
			it.param[1] = 0;
			CHECK(tabby_edit_it_cell(e, p, r, c, &it) >= 0 && grid[r * 64 + c].note == was.note
				&& grid[r * 64 + c].type[0] != TABBY_CMD_NONE, "%s: a volume beside the note", name);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the typed cell", name);
			tabby_song_cell_get(b.sequence, p, r, c, &now);
			CHECK(now.note == was.note, "%s: the commit gave note %d", name, now.note);

			/* undone: the old cell put back */
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE);
			grid[r * 64 + c] = was;
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the undo", name);
			CHECK(same_stored(a.sequence, b.sequence), "%s: the undo has other cells", name);
			same_from_top(name, "undone", &a, &b, rules[k].ruleset);

			/* a note typed over it takes its place */
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE);
			it = shown;
			it.note = 61;
			CHECK(tabby_edit_it_cell(e, p, r, c, &it) >= 0 && grid[r * 64 + c].note == 61, "%s: a note over it", name);
			tabby_edit_end(e);

			/* the IT form can't have it, and the way back brings it back */
			to_it_form(name, b.sequence, -1, kept);
			tabby_song_cell_get(b.sequence, p, r, c, &now);
			CHECK(now.note == TABBY_NOTE_NONE, "%s: note %d in the IT form", name, now.note);
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_IT);
			grid[r * 64 + c].note = was.note;
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "%s: the IT form takes it", name);
			to_own_form(name, b.sequence, kept);
			CHECK(same_stored(a.sequence, b.sequence), "%s: back from the IT form", name);
			same_from_top(name, "back from the IT form", &a, &b, rules[k].ruleset);

			/* and one past the track's highest isn't valid in any form */
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE);
			grid[r * 64 + c].note = (uint16_t)(1 + tabby_mo3_note_count(from) + tabby_mo3_note_shift(from));
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_ERR_ARGUMENT, "%s: a note past the track's", name);
			songs[from][k]++;
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	for (k = 0; k < RULES; k++) {
		CHECK(bad || (songs[TABBY_SONG_FORMAT_S3M][k] && songs[TABBY_SONG_FORMAT_MTM][k] && songs[TABBY_SONG_FORMAT_XM][k]),
			"no MO3 from an S3M, an MTM or an XM with high notes under %s", rules[k].name);
		for (i = 0; i < 16; i++)
			if (songs[i][k])
				printf("     %s: %lu MO3s made from format %d\n", rules[k].name, songs[i][k], i);
	}
}

/* The o13-held files: a held note in every second row, and after each one of the values
 * 120 to 253, which are high notes or ignored ones. The other files have such values in more
 * places: beside numbers, slides and second notes. */
static void ignored_notes(int n, char **files)
{
	int i, k, held = 0;

	for (i = 0; i < n && bad < 20; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			struct tabby_song_cell c, it, *grid;
			tabby_edit *e;
			char name[1100];
			uint32_t p, r;
			int from, first, value = 120;

			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			if (import(files[i], rules[k].ruleset, NULL, &a) != TABBY_SONG_OK) {
				CHECK(0, "%s: no import", name);
				continue;
			}
			import(files[i], rules[k].ruleset, NULL, &b);
			from = a.sequence->profile.made_from;
			first = 1 + tabby_mo3_note_shift(from);

			/* staged as it is */
			tabby_edit_begin(&e, b.sequence);
			stage_all(e, b.sequence, TABBY_FORM_SOURCE);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: a copy", name);
			CHECK(same_stored(a.sequence, b.sequence), "%s: a copy has other cells", name);
			CHECK(same_it_cells(&a, &b), "%s: the IT rules read a copy as other cells", name);
			same_from_top(name, "a copy", &a, &b, rules[k].ruleset);
			if (!strstr(files[i], "/o13-held-"))
				goto next;
			held++;

			for (p = 0; p < 2; p++)
				for (r = 1; (int32_t)r < tabby_song_pattern_rows(a.sequence, p); r += 2, value++) {
					const int want = value < tabby_mo3_note_count(from) ? first + value : 0xFF00 + (value < 253 ? value : 252);

					tabby_song_cell_get(b.sequence, p, r, 0, &c);
					CHECK(c.note == want, "%s: value %d is note %x", name, value, c.note);
				}
			CHECK(value == 254, "%s: up to %d", name, value);

			/* A volume typed beside one leaves it there. The IT rules show a fade, and BASS plays a note
			 * where the cell has one. */
			tabby_edit_begin(&e, b.sequence);
			grid = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
			c = grid[64];
			it = make_cell(TABBY_NOTE_FADE, 0, TABBY_CMD_IT_VOLUME, 20, 0, 0);
			CHECK(tabby_edit_it_cell(e, 0, 1, 0, &it) == (c.note < 0xFF00 ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME)
				&& grid[64].note == c.note && grid[64].type[0] != TABBY_CMD_NONE, "%s: a volume beside it", name);
			/* a fade typed on its own is one for the IT rules and a note off only in BASS's IT form */
			memset(&grid[64], 0, sizeof(*grid));
			it = make_cell(TABBY_NOTE_FADE, 0, 0, 0, 0, 0);
			CHECK(tabby_edit_it_cell(e, 0, 1, 0, &it) == TABBY_CELL_DIFFERS && grid[64].note == TABBY_NOTE_FADE,
				"%s: a fade typed", name);
			tabby_edit_end(e);
		next:
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	CHECK(bad || held == 5 * RULES, "%d of the o13-held files", held);
}

/* ------------------------------------------------------------------------ */
/* The pans in an S3M's volume column (SPEC-edit 3.4) */

/* Clears the pans of the volume column and types them again, each into the pattern's own form.
 * Returns how many there are. */
static int type_pans(const char *name, tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	struct tabby_song_cell *grid, it;
	tabby_edit *e;
	uint32_t p, r, c;
	int count = 0, got;

	tabby_edit_begin(&e, q);
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);

		grid = rows > 0 ? tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE) : NULL;
		for (r = 0; grid && r < (uint32_t)rows; r++)
			for (c = 0; c < 32; c++) {
				struct tabby_song_cell *at = &grid[64 * r + c];
				const struct tabby_song_cell was = *at;

				/* an effect can read as another in the IT form */
				if (was.type[0] != TABBY_CMD_IT_PAN || was.type[1] != TABBY_CMD_NONE)
					continue;
				at->type[0] = TABBY_CMD_NONE;
				at->param[0] = 0;
				it = was;
				got = tabby_edit_it_cell(e, p, r, c, &it);
				CHECK(got == TABBY_CELL_SAME, "%s: typing p%02d gives %d", name, was.param[0], got);
				CHECK(!memcmp(at, &was, sizeof(was)), "%s: p%02d is stored as another cell", name, was.param[0]);
				count++;
			}
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the typed pans", name);
	return count;
}

/* What BASS reads for pan n in a song of this kind, stored and in the IT form */
static void read_pans(const char *name, const struct tabby_bass_kind *kind, int rule1x)
{
	const int s3m = kind->source == TABBY_SONG_FORMAT_S3M;
	struct tabby_bass_cell stored, typed;
	struct tabby_song_cell in;
	int n, pan;

	for (n = 0; n <= 64; n++) {
		memset(&in, 0, sizeof(in));
		in.type[0] = TABBY_CMD_IT_PAN;
		in.param[0] = (uint8_t)n;
		in.type[1] = TABBY_CMD_IT_LETTER('P');
		in.param[1] = 4;
		pan = (s3m ? 8 : 4) * n > 255 ? 255 : (s3m ? 8 : 4) * n;
		tabby_bass_note_cell(kind, &in, &typed);
		if (s3m && n == 41 && !rule1x)
			CHECK(typed.count == 2 && typed.cmd[0] == TABBY_BASS_SURROUND, "%s: p41 isn't surround", name);
		else
			CHECK(typed.count == 2 && typed.cmd[0] == TABBY_BASS_SET_PAN && typed.param[0] == pan, "%s: p%02d is pan %d", name, n, typed.param[0]);
		if (!s3m)
			continue;
		tabby_bass_source_cell(kind, &in, &stored);
		CHECK(bass_cells_equal(&stored, &typed), "%s: p%02d reads as another command in the IT form", name, n);
	}
}

/* Each file has one value of the volume column from 128 to 192, in cells with and without a note */
static void s3m_pans(int n, char **files)
{
	struct kept_pattern kept[256];
	struct tabby_bass_kind kind;
	int i, k, typed = 0;

	for (k = 0; k < RULES; k++)
		for (i = 0; i < n && bad < 20; i++) {
			struct tabby_song a, b;
			tabby_player *p, *q;
			char name[1100];

			if (import(files[i], rules[k].ruleset, NULL, &a) || import(files[i], rules[k].ruleset, NULL, &b)) {
				CHECK(0, "%s doesn't load", files[i]);
				continue;
			}
			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			if (!i && k) {
				tabby_bass_kind_of(a.sequence, &kind);
				read_pans(name, &kind, rules[k].ruleset == TABBY_SONG_RULES_BASS18);
			}
			typed += type_pans(name, b.sequence);
			CHECK(same_songs(&a, &b, rules[k].ruleset), "%s: typed pans play differently", name);
			/* to the IT form while it plays, and back as an undo does it */
			p = player_on(&a, rules[k].ruleset, 0, NULL);
			q = player_on(&b, rules[k].ruleset, 0, NULL);
			CHECK(p && q && same_call(p, q, 4000), "%s: the start", name);
			to_it_form(name, b.sequence, -1, kept);
			CHECK(!k || !differing(&a, &b, rules[k].ruleset, NULL), "%s: BASS reads other cells in the IT form", name);
			CHECK(p && q && same_rest(p, q), "%s: converted while it plays", name);
			CHECK(same_songs(&a, &b, rules[k].ruleset), "%s: the IT form plays differently", name);
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
			CHECK(p && q && same_call(p, q, 4000), "%s: the start again", name);
			to_own_form(name, b.sequence, kept);
			CHECK(p && q && same_rest(p, q), "%s: brought back while it plays", name);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	/* no encoder writes such a pan into an MO3 made from an S3M, so there it has IT's scale */
	memset(&kind, 0, sizeof(kind));
	kind.source = TABBY_SONG_FORMAT_MO3;
	kind.made_from = TABBY_SONG_FORMAT_S3M;
	kind.flags = TABBY_BF_S3M | TABBY_BF_NOT_XM;
	read_pans("an MO3 made from an S3M", &kind, 0);
	CHECK(typed, "nothing typed");
	if (!bad)
		printf("     %d pans typed in %d songs\n", typed, n * RULES);
}

/* What BASS reads for each volume byte of an S3M: up to 64 and from 128 to 192 the volumes and
 * pans, and else what the IT form's volume column plays for the same byte of an IT */
static void read_volume_bytes(const char *name, const struct tabby_bass_kind *kind)
{
	static const struct { int first, last; unsigned type; } bytes[] = { { 65, 74, TABBY_CMD_IT_FINE_VOLUME_UP },
		{ 75, 84, TABBY_CMD_IT_FINE_VOLUME_DOWN }, { 85, 94, TABBY_CMD_IT_VOLUME_SLIDE_UP },
		{ 95, 104, TABBY_CMD_IT_VOLUME_SLIDE_DOWN }, { 105, 114, TABBY_CMD_IT_PITCH_DOWN },
		{ 115, 124, TABBY_CMD_IT_PITCH_UP }, { 125, 127, TABBY_CMD_NONE }, { 193, 202, TABBY_CMD_IT_TONE_PORTAMENTO },
		{ 203, 212, TABBY_CMD_IT_VIBRATO_DEPTH }, { 213, 254, TABBY_CMD_NONE } };
	int i, v;

	for (i = 0; i < (int)(sizeof(bytes) / sizeof(bytes[0])); i++)
		for (v = bytes[i].first; v <= bytes[i].last; v++) {
			struct tabby_song_cell in = make_cell(61, 1, TABBY_CMD_S3M_VOLUME, v, TABBY_CMD_IT_LETTER('P'), 4);
			struct tabby_bass_cell stored, typed;

			tabby_bass_source_cell(kind, &in, &stored);
			in.type[0] = (uint16_t)bytes[i].type;
			in.param[0] = (uint8_t)(bytes[i].type ? v - bytes[i].first : 0);
			tabby_bass_note_cell(kind, &in, &typed);
			CHECK(bass_cells_equal(&stored, &typed) && stored.count == (bytes[i].type ? 2 : 1), "%s: volume byte %d", name, v);
		}
}

/* Types every cell with a volume byte out of range again as a program that shows IT cells does, with
 * its own instrument or another, and with volume 64. The byte stays, and BASS plays it. Another volume
 * takes its place. The edit isn't applied. Returns how many there are. */
static int type_over_bytes(const char *name, tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	const int bass = (tabby_song_sequence_rulesets(q) & (1u << TABBY_SONG_RULES_BASS20 | 1u << TABBY_SONG_RULES_BASS18)) != 0;
	const int stays = bass ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME;
	struct tabby_song_cell *grid;
	tabby_edit *e;
	uint32_t p, i;
	int count = 0;

	tabby_edit_begin(&e, q);
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);

		grid = rows > 0 ? tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE) : NULL;
		for (i = 0; grid && i < 64 * (uint32_t)rows; i++) {
			const struct tabby_song_cell was = grid[i];
			struct tabby_song_cell it;
			struct tabby_itr_cell read;

			if (was.type[0] != TABBY_CMD_S3M_VOLUME)
				continue;
			count++;
			tabby_itr_source_cell(q, &was, i % 64, &read);
			tabby_itr_to_cell(&read, &it);
			CHECK(it.type[0] == TABBY_CMD_IT_VOLUME && it.param[0] == 64, "%s: byte %d doesn't read as v64", name, was.param[0]);
			CHECK(tabby_edit_it_cell(e, p, i / 64, i % 64, &it) == stays && !memcmp(&grid[i], &was, sizeof(was)),
				"%s: the cell of byte %d typed again", name, was.param[0]);
			it.instrument ^= 3;
			CHECK(tabby_edit_it_cell(e, p, i / 64, i % 64, &it) == stays && grid[i].instrument == it.instrument
				&& grid[i].type[0] == was.type[0] && grid[i].param[0] == was.param[0], "%s: a number beside byte %d", name, was.param[0]);
			it.param[0] = 40;
			CHECK(tabby_edit_it_cell(e, p, i / 64, i % 64, &it) >= 0 && grid[i].type[0] == TABBY_CMD_IT_VOLUME && grid[i].param[0] == 40,
				"%s: v40 over byte %d", name, was.param[0]);
		}
	}
	tabby_edit_end(e);
	return count;
}

/* S3Ms with volume bytes that ST3 doesn't have: resent as they are, and taken to the IT form
 * and back, they stay as they are and play the same */
static void s3m_volume_bytes(int n, char **files)
{
	struct kept_pattern kept[256];
	struct tabby_bass_kind kind;
	int i, k, found = 0;

	for (k = 0; k < RULES; k++)
		for (i = 0; i < n && bad < 20; i++) {
			struct tabby_song a, b;
			tabby_player *p, *q;
			tabby_edit *e;
			char name[1100];

			if (import(files[i], rules[k].ruleset, NULL, &a) || import(files[i], rules[k].ruleset, NULL, &b)) {
				CHECK(0, "%s doesn't load", files[i]);
				continue;
			}
			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			if (!i && k) {
				tabby_bass_kind_of(a.sequence, &kind);
				read_volume_bytes(name, &kind);
			}
			found += type_over_bytes(name, b.sequence);
			p = player_on(&a, rules[k].ruleset, 0, NULL);
			q = player_on(&b, rules[k].ruleset, 0, NULL);
			CHECK(p && q && same_call(p, q, 4000), "%s: the start", name);
			tabby_edit_begin(&e, b.sequence);
			stage_all(e, b.sequence, TABBY_FORM_SOURCE);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && same_stored(a.sequence, b.sequence), "%s: resent", name);
			CHECK(p && q && same_rest(p, q), "%s: resent while it plays", name);
			to_it_form(name, b.sequence, -1, kept);
			CHECK(k || same_songs(&a, &b, rules[k].ruleset), "%s: the IT form plays differently", name);
			to_own_form(name, b.sequence, kept);
			CHECK(same_stored(a.sequence, b.sequence), "%s: other cells after the IT form", name);
			CHECK(same_songs(&a, &b, rules[k].ruleset), "%s: brought back, it plays differently", name);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	CHECK(found >= n, "%d volume bytes", found);
	if (!bad)
		printf("     %d volume bytes in %d songs\n", found, n * RULES);
}

/* An S3M's file with a note in one more cell of pattern 0, whose stored cells are written again at
 * the end. Returns the new file's bytes. */
static unsigned char *s3m_with_note(const char *path, uint32_t row, uint32_t channel, size_t *size)
{
	unsigned char cells[64][32][6], *d = NULL;
	FILE *f = fopen(path, "rb");
	size_t n, at, ptr, out;
	uint32_t r = 0, c;

	if (f) {
		d = calloc(1, 65536 + 16384);
		n = fread(d, 1, 65536, f);
		fclose(f);
	}
	if (!d)
		return NULL;
	/* what byte, note, number, volume, command, and parameter */
	memset(cells, 0, sizeof(cells));
	ptr = 96 + (size_t)(d[32] | d[33] << 8) + 2 * (size_t)(d[34] | d[35] << 8);
	for (at = 16 * (size_t)(d[ptr] | d[ptr + 1] << 8) + 2; r < 64; ) {
		const unsigned what = d[at++];
		unsigned char *cell = cells[r][what & 31];

		if (!what) {
			r++;
			continue;
		}
		cell[0] |= what & 0xE0;
		if (what & 0x20) {
			cell[1] = d[at++];
			cell[2] = d[at++];
		}
		if (what & 0x40)
			cell[3] = d[at++];
		if (what & 0x80) {
			cell[4] = d[at++];
			cell[5] = d[at++];
		}
	}
	cells[row][channel][0] |= 0x20;
	cells[row][channel][1] = 0x30;
	cells[row][channel][2] = 1;
	out = (n + 15) & ~(size_t)15;
	d[ptr] = (unsigned char)(out >> 4);
	d[ptr + 1] = (unsigned char)(out >> 12);
	for (at = out + 2, r = 0; r < 64; r++) {
		for (c = 0; c < 32; c++) {
			const unsigned char *cell = cells[r][c];

			if (!cell[0])
				continue;
			d[at++] = (unsigned char)(cell[0] | c);
			if (cell[0] & 0x20) {
				d[at++] = cell[1];
				d[at++] = cell[2];
			}
			if (cell[0] & 0x40)
				d[at++] = cell[3];
			if (cell[0] & 0x80) {
				d[at++] = cell[4];
				d[at++] = cell[5];
			}
		}
		d[at++] = 0;
	}
	d[out] = (unsigned char)(at - out);
	d[out + 1] = (unsigned char)((at - out) >> 8);
	*size = at;
	return d;
}

/* Puts the note of s3m_with_note() into a cell, or takes it out */
static void put_note(const char *name, tabby_song_sequence *q, uint32_t row, uint32_t channel, int in)
{
	struct tabby_song_cell *grid;
	tabby_edit *e;

	tabby_edit_begin(&e, q);
	grid = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	if (grid) {
		grid[row * 64 + channel].note = (uint16_t)(in ? 49 : TABBY_NOTE_NONE);
		grid[row * 64 + channel].instrument = (uint8_t)in;
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK && grid, "%s: the note", name);
}

/* BASS 1.8 plays the volume bytes of an S3M's channels that have nothing else in the whole song on the
 * first channel that has. A note typed into such a channel gives it its own bytes back, and can make it
 * that first channel. Taking the note out turns this back. Either way the song plays as the file with
 * those cells does, and so does a player that was running before the first of the bytes. */
static void unused_channels(int n, char **files)
{
	int i, k, moved = 0, edits = 0;

	for (k = 1; k < RULES; k++)
		for (i = 0; i < n && bad < 20; i++) {
			const int ruleset = rules[k].ruleset;
			struct tabby_song a, clean;
			uint32_t c, r, first;

			if (import(files[i], ruleset, NULL, &a) || import(files[i], ruleset, NULL, &clean)) {
				CHECK(0, "%s doesn't load", files[i]);
				continue;
			}
			for (c = 0; c < 32; c++) {
				struct tabby_song_cell cell;
				int volumes = 0, others = 0;

				first = 0;
				for (r = 64; r-- > 0; ) {
					tabby_song_cell_get(clean.sequence, 0, r, c, &cell);
					others |= cell.note != TABBY_NOTE_NONE || cell.instrument || cell.type[1] != TABBY_CMD_NONE;
					if (cell.type[0] != TABBY_CMD_NONE) {
						volumes = 1;
						first = r;
					}
				}
				if (!volumes || others || tabby_song_sequence_channel(clean.sequence, c)->setting >= 16)
					continue;
				/* beside the first byte, and in a row that has none */
				for (r = first; r <= first + 1; r++) {
					struct tabby_song typed;
					struct tabby_song_options so;
					tabby_player *p, *q, *w;
					char name[1100];
					size_t size = 0;
					unsigned char *d = s3m_with_note(files[i], r, c, &size);

					snprintf(name, sizeof(name), "%s %s, channel %u, row %u", files[i], rules[k].name, (unsigned)c + 1,
						(unsigned)r);
					tabby_song_options_default(&so);
					so.ruleset = ruleset;
					memset(&typed, 0, sizeof(typed));
					if (!d || lend_import(d, size, &so, &typed) != TABBY_SONG_OK) {
						CHECK(0, "%s: no file with the note", name);
						free(d);
						continue;
					}
					p = player_on(&a, ruleset, 0, NULL);
					q = player_on(&typed, ruleset, 0, NULL);
					w = player_on(&clean, ruleset, 0, NULL);
					/* 2.x's level goes by the number of channels, so only 1.8's players are alike before the edit */
					CHECK(p && q && w && (ruleset != TABBY_SONG_RULES_BASS18 || same_call(p, q, 4000)), "%s: the start", name);
					put_note(name, a.sequence, r, c, 1);
					CHECK(ruleset != TABBY_SONG_RULES_BASS18 || (p && q && same_rest(p, q)), "%s: typed while it plays", name);
					CHECK(same_songs(&a, &typed, ruleset), "%s: typed, it isn't the file with the note", name);
					moved += !same_songs(&a, &clean, ruleset);
					tabby_player_destroy(p);
					p = player_on(&a, ruleset, 0, NULL);
					CHECK(p && w && (ruleset != TABBY_SONG_RULES_BASS18 || same_call(p, w, 4000)), "%s: the start with the note", name);
					put_note(name, a.sequence, r, c, 0);
					CHECK(ruleset != TABBY_SONG_RULES_BASS18 || (p && w && same_rest(p, w)), "%s: taken out while it plays", name);
					CHECK(same_songs(&a, &clean, ruleset), "%s: taken out, it isn't the file", name);
					/* the same from a file that has the note */
					put_note(name, typed.sequence, r, c, 0);
					CHECK(same_songs(&typed, &clean, ruleset), "%s: taken out of the file with the note", name);
					edits++;
					tabby_player_destroy(p);
					tabby_player_destroy(q);
					tabby_player_destroy(w);
					tabby_song_release(&typed);
					free(d);
				}
			}
			tabby_song_release(&a);
			tabby_song_release(&clean);
		}
	CHECK(bad || (edits >= 2 * n && moved == edits), "%d edits, %d heard", edits, moved);
	if (!bad)
		printf("     %d notes typed and taken out\n", edits);
}

/* The envelope of an XM as the file has it, in the form that edits take */
static void raw_envelope(struct tabby_song_instrument *to, const struct tabby_song_instrument *from, int e)
{
	const struct tabby_song_xm_envelope *raw = &from->xm_env->env[e];
	const uint32_t on = TABBY_INS_ENV_ON << (4 * e), sustain = TABBY_INS_ENV_SUSTAIN << (4 * e),
		loop = TABBY_INS_ENV_LOOP << (4 * e);
	struct tabby_song_envelope *env = &to->env[e];
	int k;

	to->flags = (to->flags & ~(on | sustain | loop)) | (raw->type & 1 ? on : 0) | (raw->type & 2 ? sustain : 0)
		| (raw->type & 4 ? loop : 0);
	memset(env, 0, sizeof(*env));
	env->nodes = raw->count;
	for (k = 0; k < 12; k++) {
		env->ticks[k] = raw->ticks[k];
		env->values[k] = (uint8_t)(raw->values[k] < 255 ? raw->values[k] : 255);
	}
	env->sustain_start = env->sustain_end = raw->sustain;
	env->loop_start = raw->loop_start;
	env->loop_end = raw->loop_end;
}

/* Gives a song the instruments and the mixing volume of another */
static void take_instruments(const char *name, struct tabby_song *a, const struct tabby_song *b)
{
	const uint32_t count = tabby_song_instruments_count(b->instruments);
	tabby_edit *e;
	uint32_t n;
	int k;

	tabby_edit_begin(&e, a->sequence);
	tabby_edit_settings(e)->mixing_volume = tabby_song_sequence_settings(b->sequence)->mixing_volume;
	for (n = 1; n <= count; n++) {
		const struct tabby_song_instrument *from = tabby_song_instruments_get(b->instruments, n);
		struct tabby_song_instrument *in = from ? tabby_edit_instrument(e, n) : NULL;

		if (!in)
			continue;
		if (from->xm_env) {
			for (k = 0; k < 2; k++)
				raw_envelope(in, from, k);
			in->vib_type = from->vib_type;
			in->vib_sweep = from->vib_sweep;
			in->vib_depth = from->vib_depth;
			in->vib_rate = from->vib_rate;
			continue;
		}
		in->flags = from->flags;
		memcpy(in->env, from->env, sizeof(in->env));
		in->nna = from->nna;
		in->dct = from->dct;
		in->dca = from->dca;
		in->cutoff = from->cutoff;
		in->resonance = from->resonance;
		in->fadeout = from->fadeout;
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit", name);
}

/* Whether two songs have the same orders and cells */
static int same_cells(const struct tabby_song *a, const struct tabby_song *b)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(a->sequence);
	uint32_t p, r, c;
	int32_t rows;

	if (slots != tabby_song_sequence_pattern_slots(b->sequence))
		return 0;
	for (p = 0; p < slots; p++) {
		rows = tabby_song_pattern_rows(a->sequence, p);
		if (rows != tabby_song_pattern_rows(b->sequence, p))
			return 0;
		for (r = 0; (int32_t)r < rows; r++)
			for (c = 0; c < 64; c++) {
				struct tabby_song_cell x, y;

				memset(&x, 0, sizeof(x));
				memset(&y, 0, sizeof(y));
				tabby_song_cell_get(a->sequence, p, r, c, &x);
				tabby_song_cell_get(b->sequence, p, r, c, &y);
				if (memcmp(&x, &y, sizeof(x)) != 0)
					return 0;
			}
	}
	return 1;
}

/* Songs that have the same cells and differ in their instruments or their mixing volume, one after the
 * other: each has to play as the next once it has what that one has, and as itself again after that */
static void next_instruments(int n, char **files)
{
	int i, k, pairs = 0, heard = 0;

	for (k = 1; k < RULES; k++)
		for (i = 0; i + 1 < n && bad < 20; i++) {
			const char *b_name = strrchr(files[i + 1], '/') + 1;
			const int ruleset = rules[k].ruleset;
			struct tabby_song a, b, was;
			char name[1100];
			snprintf(name, sizeof(name), "%s and %s, %s", files[i], b_name, rules[k].name);
			if (import(files[i], ruleset, NULL, &a) || import(files[i], ruleset, NULL, &was)
			    || import(files[i + 1], ruleset, NULL, &b)) {
				CHECK(0, "%s: no song", name);
				continue;
			}
			if (!same_cells(&a, &b)) {
				tabby_song_release(&a);
				tabby_song_release(&b);
				tabby_song_release(&was);
				continue;
			}
			heard += !same_songs(&a, &b, ruleset);
			take_instruments(name, &a, &b);
			CHECK(same_songs(&a, &b, ruleset), "%s: with the next one's instruments it isn't the next", name);
			take_instruments(name, &a, &was);
			CHECK(same_songs(&a, &was, ruleset), "%s: with its own instruments again it isn't the same", name);
			pairs++;
			tabby_song_release(&a);
			tabby_song_release(&b);
			tabby_song_release(&was);
		}
	CHECK(bad || (pairs && heard * 3 > pairs), "%d pairs, %d that sound different", pairs, heard);
	if (!bad)
		printf("     %d pairs of songs, %d that sound different\n", pairs, heard);
}

/* Changes something in every instrument that BASS's rules don't play, or the volume envelopes' first value.
 * Their nodes are those of like, whose files have other slots after them. */
static void touch_instruments(const char *name, struct tabby_song *a, const struct tabby_song *like)
{
	const uint32_t count = tabby_song_instruments_count(a->instruments);
	tabby_edit *e;
	uint32_t n;
	int k;

	tabby_edit_begin(&e, a->sequence);
	for (n = 1; n <= count; n++) {
		const struct tabby_song_instrument *from = like ? tabby_song_instruments_get(like->instruments, n) : NULL;
		struct tabby_song_instrument *in = tabby_edit_instrument(e, n);

		if (!like) {
			in->midi_program = in->midi_program == 5 ? 6 : 5;
			continue;
		}
		in->env[0].nodes = from->env[0].nodes;
		for (k = 0; k < from->env[0].nodes; k++) {
			in->env[0].ticks[k] = from->env[0].ticks[k];
			in->env[0].values[k] = from->env[0].values[k];
		}
		in->env[0].values[0] ^= 1;
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit", name);
}

/* Whether an XM or MO3 with one envelope node at place 32767, once that's changed to where another file has it, is
 * that file: BASS reads the places without a sign, up to 65535 */
static void far_node(const char *path, int ruleset, const char *r)
{
	const char *const digits = strrchr(path, '-') + 1;
	const int place = atoi(digits);
	struct tabby_song a, b;
	char from[1000];
	int e, k, error, found = 0;

	snprintf(from, sizeof(from), "%.*s32767%s", (int)(digits - path), path, strrchr(path, '.'));
	if (import(path, ruleset, NULL, &b) || import(from, ruleset, NULL, &a)) {
		CHECK(0, "%s: no song, or no %s", path, from);
		return;
	}
	for (e = 0; e < 2; e++)
		for (k = 0; k < a.instruments->ins[0]->env[e].nodes; k++) {
			if (a.instruments->ins[0]->env[e].ticks[k] != 32767)
				continue;
			TRY_INSTRUMENT(error, a.sequence, 1, in->env[e].ticks[k] = place);
			CHECK(error == TABBY_SONG_OK && a.instruments->ins[0]->env[e].ticks[k] == place, "%s, %s: the place gives %d", path, r,
				error);
			found++;
		}
	CHECK(found == 1 && same_songs(&a, &b, ruleset), "%s, %s: %d places changed, or it plays differently", path, r, found);
	tabby_song_release(&a);
	tabby_song_release(&b);
}

/* XMs, and MO3s made from them, whose volume envelopes have something in the slots after their last point.
 * BASS plays it when a hold ends on an instrument without a point of that number. An edit that leaves the
 * envelope alone keeps it. One that writes the envelope makes it zeros, so the song is then the same as one
 * with zeros in the file. Those have "zero" in their names where these have something else. */
static void envelope_slots(int n, char **files)
{
	int i, k, heard = 0, slots = 0;

	for (i = 0; i < n; i++)
		for (k = 1; k < RULES && bad < 20; k++) {
			if (strstr(files[i], "-eneg-")) {
				far_node(files[i], rules[k].ruleset, rules[k].name);
				continue;
			}
			slots++;
			const int ruleset = rules[k].ruleset;
			const char *const word = strstr(files[i], "-j");
			struct tabby_song a, b, zero;
			tabby_player *p, *q;
			char name[1100], other[1000];
			int step, same = 1;

			snprintf(name, sizeof(name), "%s, %s", files[i], rules[k].name);
			snprintf(other, sizeof(other), "%.*szero%s", (int)(word + 3 - files[i]), files[i], strchr(word + 1, '-'));
			if (import(files[i], ruleset, NULL, &a) || import(files[i], ruleset, NULL, &b)
			    || import(other, ruleset, NULL, &zero)) {
				CHECK(0, "%s: no song, or no %s", name, other);
				continue;
			}
			heard += !same_songs(&a, &zero, ruleset);
			p = player_on(&a, ruleset, 0, NULL);
			q = player_on(&b, ruleset, 0, NULL);
			for (step = 0; p && q && step < 120; step++) {
				static float x[2 * 997], y[2 * 997];
				const size_t got = tabby_player_render(p, x, 997, TABBY_PLAYER_FLOAT);

				same &= got == tabby_player_render(q, y, 997, TABBY_PLAYER_FLOAT) && !memcmp(x, y, 8 * got);
				touch_instruments(name, &a, NULL);
			}
			CHECK(p && q && same, "%s: edits that leave the envelopes alone are heard", name);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			CHECK(same_songs(&a, &b, ruleset), "%s: it isn't the same after them", name);
			touch_instruments(name, &a, &zero);
			touch_instruments(name, &zero, &zero);
			CHECK(same_songs(&a, &zero, ruleset), "%s: an envelope that's written isn't the one with zeros after it", name);
			tabby_song_release(&a);
			tabby_song_release(&b);
			tabby_song_release(&zero);
		}
	CHECK(bad || heard == slots, "%d of %d songs with something to hear in the slots", heard, slots);
}

/* Takes away a MOD's notes with periods from 14 to 27 and returns the last such period, or 0 */
static int blank_high_periods(const char *name, tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	tabby_edit *e;
	uint32_t p, i;
	int found = 0;

	tabby_edit_begin(&e, q);
	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);
		struct tabby_song_cell *grid = rows > 0 ? tabby_edit_pattern(e, p, 0, TABBY_FORM_SOURCE) : NULL;

		for (i = 0; grid && i < 64 * (uint32_t)rows; i++)
			if (grid[i].note >= 14 && grid[i].note <= 27) {
				found = grid[i].note;
				grid[i].note = TABBY_NOTE_NONE;
			}
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the notes taken away", name);
	return found;
}

/* MODs with a period from 14 to 27 each. The IT rules play a very high note there, and BASS none, or
 * a key off for 26 and 27. The IT form plays the same under every rule set. */
static void mod_periods(int n, char **files)
{
	struct kept_pattern kept[256];
	int i, k, period, high = 0;

	for (k = 0; k < RULES; k++)
		for (i = 0; i < n && bad < 20; i++) {
			struct tabby_song a, b, c;
			tabby_player *p, *q;
			char name[1100];

			if (import(files[i], rules[k].ruleset, NULL, &a) || import(files[i], rules[k].ruleset, NULL, &b)
			    || import(files[i], rules[k].ruleset, NULL, &c)) {
				CHECK(0, "%s doesn't load", files[i]);
				continue;
			}
			snprintf(name, sizeof(name), "%s %s", files[i], rules[k].name);
			period = blank_high_periods(name, c.sequence);
			high += period > 0;
			if (period && (!k || period < 26))
				CHECK(same_songs(&a, &c, rules[k].ruleset) == (k > 0), "%s: period %d %s", name, period,
					k ? "plays a note" : "plays nothing");
			p = player_on(&a, rules[k].ruleset, 0, NULL);
			q = player_on(&b, rules[k].ruleset, 0, NULL);
			CHECK(p && q && same_call(p, q, 4000), "%s: the start", name);
			to_it_form(name, b.sequence, -1, kept);
			CHECK(!k || !differing(&a, &b, rules[k].ruleset, NULL), "%s: BASS reads other cells in the IT form", name);
			CHECK(p && q && same_rest(p, q), "%s: converted while it plays", name);
			CHECK(same_songs(&a, &b, rules[k].ruleset), "%s: the IT form plays differently", name);
			to_own_form(name, b.sequence, kept);
			CHECK(same_songs(&a, &b, rules[k].ruleset), "%s: brought back, it plays differently", name);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_song_release(&a);
			tabby_song_release(&b);
			tabby_song_release(&c);
		}
	CHECK(high, "no high periods");
	if (!bad)
		printf("     %d songs with a high period, of %d\n", high, n * RULES);
}

/* An MO3 can store any 16-bit value in a pitch envelope. A low one takes the period to the
 * largest int without linear slides, and the auto-vibrato multiplies that once more. The files
 * are MO3s made from ITs with instruments and without linear slides. */
static void long_periods(int n, char **files)
{
	int i, k, m;

	for (i = 0; i < n; i++)
		for (k = 1; k < RULES; k++) {
			static float x[2 * 512];
			struct tabby_song song;
			struct tabby_song_sample *s;
			struct tabby_note note;
			struct tabby_player_voice v[8];
			tabby_player *p = NULL;
			tabby_edit *e;
			uint8_t *env;
			uint32_t id = 0, j;
			int far = 0;

			if (import(files[i], rules[k].ruleset, NULL, &song) != TABBY_SONG_OK || !song.instruments->mo3_records) {
				CHECK(0, "%s: no MO3 instruments", files[i]);
				tabby_song_release(&song);
				continue;
			}
			CHECK(!(tabby_song_sequence_settings(song.sequence)->flags & TABBY_SONG_LINEAR), "%s: linear slides", files[i]);
			/* on, with two nodes of the lowest value */
			env = song.instruments->mo3_records + 4 + 480 + 2 * 106;
			env[0] = 1;
			env[1] = 2;
			for (m = 0; m < 2; m++) {
				env[6 + 4 * m] = (uint8_t)(100 * m);
				env[7 + 4 * m] = 0;
				env[8 + 4 * m] = 0;
				env[9 + 4 * m] = 0x80;
			}
			tabby_edit_begin(&e, song.sequence);
			for (j = 1; j <= tabby_song_bank_count(song.bank); j++)
				if ((s = tabby_edit_sample(e, j)) != NULL) {
					s->vib_type = TABBY_VIB_SINE;
					s->vib_depth = 64;
					s->vib_rate = 255;
					s->vib_speed = 64;
				}
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: edit", files[i]);
			p = player_on(&song, rules[k].ruleset, -1, NULL);
			CHECK(p != NULL, "%s: no player", files[i]);
			if (p) {
				tabby_player_stop(p);
				memset(&note, 0, sizeof(note));
				note.size = sizeof(note);
				note.cell.note = 61;
				note.cell.instrument = 1;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id, "%s %s: note", files[i], rules[k].name);
				for (m = 0; m < 100; m++) {
					tabby_player_render(p, x, 512, TABBY_PLAYER_FLOAT);
					/* a period that long is less than 1 Hz */
					far |= look(p, v, 8) == 1 && v[0].id == id && v[0].step == 0;
				}
				CHECK(far, "%s %s: no period that long", files[i], rules[k].name);
			}
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
}

/* An E9x on an MTM's channel whose number names no sample of the file, in its cell or before it.
 * BASS never comes back from that. Here the sample that sounds starts again. */
static void missing_e9(int n, char **files)
{
	static float x[2 * 1024];
	int i, k, before, tested = 0;

	for (i = 0; i < n; i++)
		for (k = 1; k < RULES; k++)
			for (before = 0; before < 2; before++) {
				struct tabby_song song;
				struct tabby_player_voice v;
				struct tabby_song_cell *c;
				tabby_player *p = open_song(files[i], rules[k].ruleset, 0, &song);
				tabby_edit *e;
				int m, on, back = 0;
				uint32_t last = 0;

				if (!p)
					continue;
				tabby_edit_begin(&e, song.sequence);
				c = tabby_edit_pattern(e, 0, 64, TABBY_FORM_SOURCE);
				memset(c, 0, 64 * 64 * sizeof(*c));
				c[0].note = TABBY_NOTE_FIRST + 48;
				c[0].instrument = 1;
				c[(before ? 1 : 2) * 64].instrument = 60;
				c[2 * 64].type[1] = TABBY_CMD_MOD_FX + 14;
				c[2 * 64].param[1] = 0x90;
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the cells", files[i]);
				for (m = 0; m < 18; m++) {
					tabby_player_render(p, x, 882, TABBY_PLAYER_FLOAT);
					on = look(p, &v, 1) == 1;
					back += on && v.position < last;
					last = on ? v.position : 0;
				}
				CHECK(back == 1, "%s %s, %d: started again %d times", files[i], rules[k].name, before, back);
				tested++;
				tabby_player_destroy(p);
				tabby_song_release(&song);
			}
	CHECK(tested == n * 4, "%d of %d songs", tested, n * 4);
}

/* Whether two songs differ in nothing but their patterns' cells */
static int same_but_cells(const struct tabby_song *a, const struct tabby_song *b)
{
	const tabby_song_sequence *qa = a->sequence, *qb = b->sequence;
	struct tabby_song_settings sa = qa->settings, sb = qb->settings;
	uint32_t i;

	memset(sa.title, 0, sizeof(sa.title));
	memset(sb.title, 0, sizeof(sb.title));
	sa.identity = sb.identity = 0;
	if (qa->pattern_slots != qb->pattern_slots || qa->order_length != qb->order_length
	    || memcmp(qa->orders, qb->orders, sizeof(qa->orders)) != 0 || memcmp(&sa, &sb, sizeof(sa)) != 0
	    || memcmp(qa->facts, qb->facts, sizeof(qa->facts)) != 0 || memcmp(qa->channels, qb->channels, sizeof(qa->channels)) != 0
	    || tabby_song_bank_count(a->bank) != tabby_song_bank_count(b->bank) || qa->mo3_slides_turned != qb->mo3_slides_turned)
		return 0;
	for (i = 0; i < qa->pattern_slots; i++)
		if (qa->patterns[i].rows != qb->patterns[i].rows)
			return 0;
	for (i = 1; i <= tabby_song_bank_count(a->bank); i++) {
		const struct tabby_song_sample *x = tabby_song_bank_sample(a->bank, i), *y = tabby_song_bank_sample(b->bank, i);

		if (!x != !y || (x && (x->length != y->length || x->c5speed != y->c5speed || x->volume != y->volume || x->pan != y->pan
		    || x->mo3_word != y->mo3_word || x->global_volume != y->global_volume || x->vib_depth != y->vib_depth)))
			return 0;
	}
	return a->instruments == b->instruments || (a->instruments && b->instruments && a->instruments->count == b->instruments->count
		&& (!a->instruments->mo3_records || !memcmp(a->instruments->mo3_records, b->instruments->mo3_records,
			(size_t)TABBY_SONG_MO3_INSTRUMENT_RECORD * a->instruments->count)));
}

/* Gives every pattern of a the cells that b's has */
static int take_cells(struct tabby_song *a, const struct tabby_song *b, int form)
{
	tabby_edit *e;
	uint32_t p, r, c;

	if (tabby_edit_begin(&e, a->sequence) != TABBY_SONG_OK)
		return -1;
	for (p = 0; p < b->sequence->pattern_slots; p++) {
		const int32_t rows = b->sequence->patterns[p].rows;
		struct tabby_itr_pattern pat;
		struct tabby_song_cell *grid;

		if (rows <= 0)
			continue;
		grid = tabby_edit_pattern(e, p, (uint32_t)rows, form);
		if (!grid || (form == TABBY_FORM_IT && tabby_itr_derive_pattern(b->sequence, p, &b->sequence->mem, &pat) != TABBY_SONG_OK))
			break;
		for (r = 0; r < (uint32_t)rows; r++)
			for (c = 0; c < 64; c++) {
				struct tabby_song_cell *const to = &grid[(size_t)r * 64 + c];

				if (form == TABBY_FORM_SOURCE)
					tabby_song_cell_get(b->sequence, p, r, c, to);
				else if (c < pat.width)
					tabby_itr_to_cell(&pat.cells[(size_t)r * pat.width + c], to);
				else
					memset(to, 0, sizeof(*to));
			}
		if (form == TABBY_FORM_IT)
			tabby_itr_free_pattern(&b->sequence->mem, &pat);
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static uint64_t hash_with(const char *file, const struct tabby_song *cells, int ruleset, int form)
{
	static float x[2 * 4410];
	struct tabby_song song;
	tabby_player *p = open_song(file, ruleset, 0, &song);
	uint64_t h = 0;
	int i;

	if (!p)
		return 0;
	if (!cells || take_cells(&song, cells, form) == TABBY_SONG_OK) {
		h = 0xCBF29CE484222325u;
		for (i = 0; i < 80; i++) {
			size_t n = tabby_player_render(p, x, 4410, TABBY_PLAYER_FLOAT) * 2 * sizeof(float), k;

			for (k = 0; k < n; k++)
				h = (h ^ ((const uint8_t *)x)[k]) * 0x100000001B3u;
		}
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return h;
}

/* How many channels of pattern p in a end at another row than those of b, or without b, at
 * another row than their last filled cell. The channel to skip isn't counted. */
static int ends_moved(const struct tabby_song *a, uint32_t p, const struct tabby_song *b, uint32_t skip)
{
	const int32_t rows = tabby_song_pattern_rows(a->sequence, p);
	struct tabby_song_cell cell;
	int32_t r, last;
	uint32_t ch;
	int n = 0;

	for (ch = 0; ch < 64; ch++) {
		for (r = 0, last = -1; r < rows; r++) {
			tabby_song_cell_get(a->sequence, p, (uint32_t)r, ch, &cell);
			if (!tabby_song_cell_empty(&cell))
				last = r;
		}
		for (r = 0; r < rows && ch != skip; r++)
			if (tabby_mo3_track_ended(a->sequence, p, (uint32_t)r, ch)
			    != (b ? tabby_mo3_track_ended(b->sequence, p, (uint32_t)r, ch) : r > last)) {
				n++;
				break;
			}
	}
	return n;
}

/* Stages pattern p of a with the rows and cells that pattern 0 of b has, in a form, or with
 * more or fewer rows than that */
static void stage_from(tabby_edit *e, uint32_t p, const struct tabby_song *b, int form, int more)
{
	const uint32_t rows = (uint32_t)tabby_song_pattern_rows(b->sequence, 0), now = (uint32_t)((int)rows + more);
	struct tabby_song_cell *const grid = tabby_edit_pattern(e, p, now, form);
	struct tabby_itr_pattern pat;
	uint32_t r, ch;

	if (!grid || (form == TABBY_FORM_IT && tabby_itr_derive_pattern(b->sequence, 0, &b->sequence->mem, &pat) != TABBY_SONG_OK))
		return;
	for (r = 0; r < now; r++)
		for (ch = 0; ch < 64; ch++) {
			struct tabby_song_cell *const to = &grid[(size_t)r * 64 + ch];

			memset(to, 0, sizeof(*to));
			if (r < rows && form == TABBY_FORM_SOURCE)
				tabby_song_cell_get(b->sequence, 0, r, ch, to);
			else if (r < rows && ch < pat.width)
				tabby_itr_to_cell(&pat.cells[(size_t)r * pat.width + ch], to);
		}
	if (form == TABBY_FORM_IT)
		tabby_itr_free_pattern(&b->sequence->mem, &pat);
}

/* Swaps the instrument of a cell of pattern 0, which is another one after one call and the
 * file's after two */
static void turn_cell(struct tabby_song *a, int form, uint32_t row, uint32_t ch)
{
	tabby_edit *e;
	struct tabby_song_cell *grid;

	tabby_edit_begin(&e, a->sequence);
	grid = tabby_edit_pattern(e, 0, 0, form);
	if (grid)
		grid[(size_t)row * 64 + ch].instrument ^= 3;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "a cell's instrument");
}

/* The ways back to the cells of the file: each gives its ends back too, in the song and in a
 * player that has played on through the edits */
static void ends_back(const char *file, int *moved)
{
	static const char *const ways[] = { "an undo", "an undo in the IT form", "undone, the last row first", "undone, the last row last",
		"typed again", "typed again in the IT form", "to the IT form and back", "changed and undone in the IT form",
		"longer", "shorter", "removed", "a copy" };
	struct tabby_song a, b;
	tabby_player *p, *q;
	tabby_edit *e;
	int way;

	for (way = 0; way < (int)(sizeof(ways) / sizeof(ways[0])); way++) {
		const int it = way == 1 || way == 5 || way == 7 ? TABBY_FORM_IT : TABBY_FORM_SOURCE;
		int32_t rows, r;
		uint32_t last = 0, slots, copy = 0;
		struct tabby_song_cell c;

		p = open_song(file, TABBY_SONG_RULES_BASS18, 0, &a);
		if (!p)
			return;
		q = open_song(file, TABBY_SONG_RULES_BASS18, 0, &b);
		rows = tabby_song_pattern_rows(a.sequence, 0);
		for (r = 0; r < rows; r++) {
			tabby_song_cell_get(a.sequence, 0, (uint32_t)r, 0, &c);
			if (!tabby_song_cell_empty(&c))
				last = (uint32_t)r;
		}
		if (rows < 4)
			goto next;
		switch (way) {
		case 0: case 1: case 4: case 5:
			turn_cell(&a, it, (uint32_t)rows - 1, 0);
			CHECK(ends_moved(&a, 0, &b, 0) == 0, "%s, %s: the edit moves other channels' ends", file, ways[way]);
			CHECK(!tabby_mo3_track_ended(a.sequence, 0, (uint32_t)rows - 1, 0), "%s, %s: the edited cell is past the end", file, ways[way]);
			*moved += ends_moved(&a, 0, &b, 64) != 0;
			if (way < 2)
				turn_cell(&a, it, (uint32_t)rows - 1, 0);
			break;
		case 2: case 3:
			turn_cell(&a, it, last, 0);
			turn_cell(&a, it, last ? 0 : 1, 0);
			turn_cell(&a, it, way == 2 ? last : last ? 0 : 1, 0);
			CHECK(ends_moved(&a, 0, &b, 0) == 0, "%s, %s: other channels' ends", file, ways[way]);
			turn_cell(&a, it, way == 3 ? last : last ? 0 : 1, 0);
			break;
		case 6: case 7:
			tabby_edit_begin(&e, a.sequence);
			stage_from(e, 0, &b, TABBY_FORM_IT, 0);
			tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(ends_moved(&a, 0, &b, 64) == 0, "%s, %s: other ends in the IT form", file, ways[way]);
			if (way == 7) {
				turn_cell(&a, it, last, 0);
				turn_cell(&a, it, last, 0);
				CHECK(ends_moved(&a, 0, &b, 64) == 0, "%s, %s: other ends", file, ways[way]);
			}
			break;
		case 8: case 9:
			tabby_edit_begin(&e, a.sequence);
			stage_from(e, 0, &b, TABBY_FORM_SOURCE, way == 8 ? 3 : -2);
			tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(ends_moved(&a, 0, NULL, 64) == 0, "%s, %s: ends that aren't at the last filled cells", file, ways[way]);
			break;
		case 10:
			tabby_edit_begin(&e, a.sequence);
			tabby_edit_pattern_remove(e, 0);
			tabby_edit_apply(e, NULL, NULL, NULL);
			break;
		default:
			slots = tabby_song_sequence_pattern_slots(a.sequence);
			copy = slots;
			tabby_edit_begin(&e, a.sequence);
			stage_from(e, copy, &b, TABBY_FORM_SOURCE, 0);
			tabby_edit_apply(e, NULL, NULL, NULL);
			CHECK(tabby_song_pattern_rows(a.sequence, copy) == rows && ends_moved(&a, copy, NULL, 64) == 0,
				"%s, %s: ends that aren't at the last filled cells", file, ways[way]);
			break;
		}
		if (way > 3) {
			tabby_edit_begin(&e, a.sequence);
			if (way == 6)
				tabby_edit_pattern_remove(e, 0);
			stage_from(e, 0, &b, it, 0);
			CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s, %s: the cells", file, ways[way]);
		}
		CHECK(ends_moved(&a, 0, &b, 64) == 0, "%s, %s: %d ends stay moved", file, ways[way], ends_moved(&a, 0, &b, 64));
		if (it == TABBY_FORM_SOURCE) {
			tabby_player *const other = player_on(&a, TABBY_SONG_RULES_BASS18, 0, NULL);

			CHECK(other && same_rest(other, q), "%s, %s: a new player sounds different", file, ways[way]);
			tabby_player_destroy(other);
			tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
			tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
			CHECK(same_rest(p, q), "%s, %s: the player that was there sounds different", file, ways[way]);
		}
next:
		tabby_player_destroy(p);
		tabby_player_destroy(q);
		tabby_song_release(&a);
		tabby_song_release(&b);
	}
}

/* MO3s of one kind that differ in their cells alone: one that an edit gives the other's cells
 * plays like the other, wherever the tracks end in the two files. */
static void track_ends(int n, char **files)
{
	int i, j, k, form, pairs = 0, moved = 0;

	for (i = 0; i < n; i++)
		ends_back(files[i], &moved);
	for (i = 0; i < n; i++)
		for (j = i - 2; j <= i + 2; j++)
			for (k = 1; k < RULES; k++) {
				struct tabby_song a, b;
				uint64_t want;
				int same;

				if (j < 0 || j >= n || j == i || import(files[i], rules[k].ruleset, NULL, &a) != TABBY_SONG_OK)
					continue;
				if (import(files[j], rules[k].ruleset, NULL, &b) != TABBY_SONG_OK) {
					tabby_song_release(&a);
					continue;
				}
				same = same_but_cells(&a, &b);
				want = same ? hash_with(files[j], NULL, rules[k].ruleset, 0) : 0;
				for (form = 0; same && form < 2; form++) {
					/* some cells of the source form have no IT form */
					if (form && hash_with(files[j], &b, rules[k].ruleset, TABBY_FORM_IT) != want)
						break;
					CHECK(hash_with(files[i], &b, rules[k].ruleset, form ? TABBY_FORM_IT : TABBY_FORM_SOURCE) == want,
						"%s with the cells of %s, %s, form %d", files[i], files[j], rules[k].name, form);
					pairs++;
				}
				tabby_song_release(&a);
				tabby_song_release(&b);
			}
	for (i = 0; i < n; i++)
		for (form = 0; form < 2; form++) {
			struct tabby_song a, b;
			tabby_edit *e;
			struct tabby_song_cell *c;
			uint32_t rows, r, ch;
			int wrong = 0;

			if (import(files[i], TABBY_SONG_RULES_BASS18, NULL, &a) != TABBY_SONG_OK)
				continue;
			import(files[i], TABBY_SONG_RULES_BASS18, NULL, &b);
			rows = (uint32_t)MAX(a.sequence->patterns[0].rows, 0);
			tabby_edit_begin(&e, a.sequence);
			c = rows ? tabby_edit_pattern(e, 0, rows, form ? TABBY_FORM_IT : TABBY_FORM_SOURCE) : NULL;
			if (c)
				c[(size_t)(rows / 2) * 64 + 1].instrument ^= 3;
			tabby_edit_apply(e, NULL, NULL, NULL);
			for (r = 0; c && r < rows; r++)
				for (ch = 0; ch < 64; ch++)
					wrong += ch != 1 && tabby_mo3_track_ended(a.sequence, 0, r, ch) != tabby_mo3_track_ended(b.sequence, 0, r, ch);
			CHECK(!wrong, "%s, form %d: an edit of channel 1 moves %d ends in others", files[i], form, wrong);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	printf("     %d pairs, %d edits that move an end\n", pairs, moved);
	CHECK(moved > 0, "no edit moves an end");
	CHECK(pairs > 0, "no pairs");
}

int main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(int, char **); } cases[] = {
		{ "api", api }, { "position", position }, { "same", same }, { "fresh", fresh }, { "it-form", it_form },
		{ "it-form-list", it_form_list }, { "slides", slides }, { "it-cell", it_cell }, { "it-cell-all", it_cell_all }, { "it-cell-sound", it_cell_sound }, { "add-channel", add_channel }, { "restart", restart }, { "form-back", form_back }, { "high-notes", high_notes }, { "ignored-notes", ignored_notes }, { "s3m-pans", s3m_pans }, { "s3m-volumes", s3m_volume_bytes }, { "unused-channels", unused_channels }, { "next-instruments", next_instruments }, { "mod-periods", mod_periods }, { "missing-e9", missing_e9 }, { "track-ends", track_ends }, { "running-envelopes", running_envelopes }, { "envelope-slots", envelope_slots }, { "mo3-tunings", mo3_tunings }, { "long-periods", long_periods }, { "oom", oom }, { "samples", samples },
		{ "voices", voices }, { "moves", moves }, { "instruments", instruments }, { "envelopes", envelopes }, { "settings", settings }, { "tuning", tuning }, { "previews", previews }, { "let-go", let_go }, { "held", held }, { "rebind-others", rebind_others }, { "past-bank", past_bank }, { "volumes", volumes }, { "resend", resend }, { "fuzz", fuzz },
#ifdef RT_THREADS
		{ "threads", threads }, { "let-go-threads", let_go_threads },
#endif
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		if (argc >= 2 && !strcmp(argv[1], cases[i].name)) {
			cases[i].run(argc - 2, argv + 2);
			if (bad) {
				fprintf(stderr, "FAIL edit %s: %d\n", argv[1], bad);
				return 1;
			}
			printf("ok   edit %s\n", argv[1]);
			return 0;
		}
	fprintf(stderr, "usage: edit-test CASE FILE...\n");
	return 2;
}
