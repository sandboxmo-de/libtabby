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
 *   edit-test it-form-list FILE...   those cells, by kind
 *   edit-test oom FILE...            every allocation of an edit failed in turn, two players on
 *                                    the song; a commit that allocates nothing
 *   edit-test fuzz FILE...           random edits while playing
 *   edit-test threads FILE...        edits on one thread, renders on two others (RT_THREADS) */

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
#include "tabby/song.h"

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
	unsigned long calls, fail_at;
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
		e = tabby_song_import(d, (size_t)n, &so, song);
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
		case TABBY_SONG_FORMAT_ULT: return 32;
		case TABBY_SONG_FORMAT_STM: return 4;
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

/* An MTM and an STM song without samples or patterns of their own */
static void edit_mtm_stm(void)
{
	uint8_t f[1040 + 128];
	struct tabby_song song;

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
			if ((format == TABBY_SONG_FORMAT_IT || format == TABBY_SONG_FORMAT_S3M) && length < 200) {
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

static void it_form(int n, char **files)
{
	unsigned long it = 0, bass_same = 0, bass_other = 0;
	int i, k, m, loops;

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
/* Out of memory */

/* An edit that makes every player derive something of each kind */
static int busy_edit(tabby_edit **e, tabby_song_sequence *q)
{
	uint32_t length, p;
	const uint8_t *orders = tabby_song_sequence_orders(q, &length);
	uint8_t list[256];
	int err = tabby_edit_begin(e, q);

	if (err != TABBY_SONG_OK)
		return err;
	for (p = 0; p < 2; p++) {
		struct tabby_song_cell *c = tabby_edit_pattern(*e, p, 33 + p, TABBY_FORM_IT);

		if (c) {
			c[64 + 17].note = 60;
			c[64 + 17].instrument = 1;
		}
	}
	tabby_edit_pattern_remove(*e, 2);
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
			c.calls = 0;
			CHECK(tabby_edit_commit(e) == TABBY_SONG_OK && !c.calls, "%s: commit allocated", files[i]);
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
	} else if (format == TABBY_SONG_FORMAT_OKT) {
		c->type[1] = (uint16_t)(TABBY_CMD_OKT_FX + draw() % 40);
	} else {
		c->type[0] = (uint16_t)(TABBY_CMD_MO3 + 3 + draw() % 60);
		c->param[0] = (uint8_t)draw();
	}
}

static int random_edit(tabby_edit **out, tabby_song_sequence *q)
{
	const int format = tabby_song_sequence_profile(q)->format;
	tabby_edit *e;
	int k;

	if (tabby_edit_begin(&e, q) != TABBY_SONG_OK)
		return -1;
	if (draw() % 16 == 0)
		tabby_edit_restart_rewrite(e);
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
	unsigned long edits = 0;
	int i, m, k;

	for (i = 0; i < n && !bad; i++) {
		struct tabby_song song;
		tabby_player *p[2], *extra;
		pthread_t t[2];

		if (import(files[i], TABBY_SONG_RULES_BASS20, NULL, &song) != TABBY_SONG_OK)
			continue;
		/* the bank has BASS's edge records; the IT ones are made while the BASS
		 * player may be rendering, by the players below */
		p[0] = player_on(&song, TABBY_SONG_RULES_BASS20, -1, NULL);
		p[1] = player_on(&song, i & 1 ? TABBY_SONG_RULES_BASS20 : TABBY_SONG_RULES_IT, -1, NULL);
		if (!p[0] || !p[1]) {
			tabby_player_destroy(p[0]);
			tabby_player_destroy(p[1]);
			tabby_song_release(&song);
			continue;
		}
		quit = 0;
		for (k = 0; k < 2; k++)
			pthread_create(&t[k], NULL, render_thread, p[k]);
		for (m = 0; m < 30; m++) {
			tabby_edit *e = NULL;

			if (m % 10 == 3) {
				extra = player_on(&song, TABBY_SONG_RULES_IT, 0, NULL);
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
	printf("     %lu edits beside two renders\n", edits);
}
#endif

int main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(int, char **); } cases[] = {
		{ "api", api }, { "position", position }, { "same", same }, { "fresh", fresh }, { "it-form", it_form },
		{ "it-form-list", it_form_list }, { "oom", oom }, { "fuzz", fuzz },
#ifdef RT_THREADS
		{ "threads", threads },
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
