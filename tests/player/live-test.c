/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests of transport, recorded notes and the preview pool (SPEC-edit 5, 6 and
 * 11), under every rule set.
 *
 *   live-test transport           rows, wraps and ends of each mode, and the errors
 *   live-test loop FILE...        a pattern looped n times against n + 1 orders of it
 *   live-test rows FILE...        a pattern stepped a row at a time against the song
 *   live-test states FILE...      IT saved states in every mode
 *   live-test restarts FILE...    how often songs and patterns have started over
 *   live-test broken-filters FILE...
 *                                 a filter that isn't stable any more beside another voice
 *   live-test record FILE...      a note recorded on a stopped player against a song that
 *                                 holds only that cell
 *   live-test notes FILE...       ids, new note actions and the ways to end a recorded note
 *   live-test note-fuzz FILE...   random notes and transport calls while playing
 *   live-test preview FILE...     a preview against a song that holds only that cell
 *   live-test beside FILE...      a song with previews playing against the song alone
 *   live-test pool FILE...        lanes, ids, new note actions, full pools, sounds from
 *                                 elsewhere, options and errors
 *   live-test snapshot FILE...    what a snapshot says while songs, notes and previews play,
 *                                 and that asking changes nothing
 *   live-test formats FILE...     an edit, a preview, a snapshot, a rebind, a sample past the
 *                                 count, a tracker key and mutes in a song in each of the
 *                                 formats 669, MTM, STM, OKT, ULT, FAR, MDL and PSM
 *   live-test played FILE...      the record of the samples and instruments played
 *   live-test oom FILE...         every allocation of a pool failed in turn
 *   live-test pool-fuzz FILE...   random previews, banks dropped at once, players that go
 *   live-test threads FILE...     renders on one thread, notes, transport and edits on another
 *                                 (RT_THREADS)
 *   live-test turns FILE...       the same calls with the two threads taking turns at the lock,
 *                                 so a call waits for one render at most
 *   live-test bench FILE          what a pool costs, and its memory */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef RT_THREADS
# include <pthread.h>
#endif

#include "song/song-internal.h"
#include "player/player-internal.h"
#include "tabby/edit.h"
#include "tabby/player.h"
#include "tabby/preview.h"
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

static const size_t calls[] = { 1, 7, 512, 997, 4096 };
#define CALLS 5
#define RATE 44100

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

static struct counting counted;
static const struct tabby_song_allocator counting_allocator = { c_alloc, c_free, &counted };

static int import(const char *path, int ruleset, struct tabby_song *song)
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
		e = tabby_song_import(d, (size_t)n, &so, song);
	}
	free(d);
	fclose(f);
	return e;
}

static void options(struct tabby_player_options *po, int ruleset)
{
	tabby_player_options_default(po);
	po->ruleset = ruleset;
	po->rate = RATE;
	po->allocator = &counting_allocator;
}

static tabby_player *player_on(const struct tabby_song *song, const struct tabby_player_options *po)
{
	tabby_player *p = NULL;

	return tabby_player_create(&p, song->sequence, po) == TABBY_PLAYER_OK ? p : NULL;
}

/* Renders the same call on two players and compares */
static int same_call(tabby_player *a, tabby_player *b, size_t n)
{
	static float x[2 * 4096], y[2 * 4096];
	const size_t got = tabby_player_render(a, x, n, TABBY_PLAYER_FLOAT);

	return tabby_player_render(b, y, n, TABBY_PLAYER_FLOAT) == got && !memcmp(x, y, got * 8);
}

/* 0 at tempo 0, where a song ends */
static uint32_t tick_frames(int ruleset, unsigned tempo)
{
	if (!tempo)
		return 0;
	return ruleset == TABBY_SONG_RULES_IT ? RATE * 5u * 128u / (tempo * 256u) : RATE * 125u / (tempo * 50u);
}

/* What the IT-rules cells of a pattern hold among the effect letters in list */
static int has_effect(const struct tabby_itr_pattern *pat, const char *list)
{
	const size_t n = pat->rows > 0 ? (size_t)pat->rows * pat->width : 0;
	size_t i;

	for (i = 0; i < n; i++) {
		const int ft = pat->cells[i].ft;

		if (ft >= TABBY_ITR_FX_A && ft <= TABBY_ITR_FX_Z && strchr(list, 'A' + ft - TABBY_ITR_FX_A)
		    && !(ft == TABBY_ITR_FX_A + 'S' - 'A' && (pat->cells[i].fp >> 4) != 0 && (pat->cells[i].fp >> 4) != 6
			&& (pat->cells[i].fp >> 4) != 0xB && (pat->cells[i].fp >> 4) != 0xE))
			return 1;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* The rows a player goes through, on a song of 4-row patterns. Row 0 of each
 * sets speed 1; the song's own is 6. The IT rules' reset seek plays the
 * target's first tick itself, so that row has no event. */

struct script {
	struct tabby_song song;
	tabby_player *p;
	tabby_event_ring *ring;
	char rows[1024];
};

/* cell r.c of pattern p gets an effect */
static void script_effect(tabby_edit *e, int p, int r, int letter, int param)
{
	struct tabby_song_cell *c = tabby_edit_pattern(e, (uint32_t)p, 4, TABBY_FORM_IT);

	c[r * 64 + 1].type[1] = (uint16_t)TABBY_CMD_IT_LETTER(letter);
	c[r * 64 + 1].param[1] = (uint8_t)param;
}

static void script_open(struct script *s, int ruleset, int count, int loops, const char *effects)
{
	struct tabby_player_options po;
	tabby_edit *e;
	uint8_t orders[16];
	int i;

	memset(s, 0, sizeof(*s));
	tabby_song_create_empty(NULL, &s->song);
	tabby_edit_begin(&e, s->song.sequence);
	for (i = 0; i < count; i++) {
		script_effect(e, i, 0, 'A', 1);
		orders[i] = (uint8_t)i;
	}
	/* "1.3B00 2.0C02": pattern, row, letter, parameter */
	while (effects && *effects) {
		int p, r;
		unsigned x;
		char l;

		if (sscanf(effects, "%d.%d%c%2x", &p, &r, &l, &x) != 4)
			break;
		script_effect(e, p, r, l, (int)x);
		effects += strcspn(effects, " ");
		effects += strspn(effects, " ");
	}
	tabby_edit_orders(e, orders, (uint32_t)count, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "script song");
	tabby_event_ring_create(&s->ring, 1024, NULL);
	options(&po, ruleset);
	po.rate = 8000;
	po.loops = loops;
	po.events = s->ring;
	po.row_events = 1;
	s->p = player_on(&s->song, &po);
	CHECK(s->p != NULL, "script player");
}

static void put_text(struct script *s, const char *t)
{
	if (strlen(s->rows) + strlen(t) < sizeof(s->rows))
		strcat(s->rows, t);
}

/* Plays n ticks of 160 frames and appends "order.row", "-.row" with no order */
static void ticks(struct script *s, int n)
{
	static float buf[2 * 160];
	struct tabby_event ev;

	while (n--) {
		const size_t got = tabby_player_render(s->p, buf, 160, TABBY_PLAYER_FLOAT);

		while (tabby_event_ring_pop(s->ring, &ev)) {
			char t[32];

			if (ev.type == TABBY_EVENT_SONG_ROW && ev.id == 0xFFFFFFFFu)
				snprintf(t, sizeof(t), "-.%u ", ev.asset);
			else if (ev.type == TABBY_EVENT_SONG_ROW)
				snprintf(t, sizeof(t), "%u.%u ", ev.id, ev.asset);
			else
				snprintf(t, sizeof(t), ev.type == TABBY_EVENT_SONG_END ? "end " : "wrap ");
			put_text(s, t);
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

#define OK(call) CHECK((call) == TABBY_PLAYER_OK, "%s: %s", name, #call)

static void transport(int n, char **files)
{
	struct script s;
	int k;

	(void)n;
	(void)files;
	for (k = 0; k < RULES; k++) {
		const int r = rules[k].ruleset;
		const char *const name = rules[k].name;
		struct tabby_player_position pos;
		unsigned long before;

		/* a pattern no order uses, three times in all */
		script_open(&s, r, 2, 0, "7.0A01");
		before = counted.calls;
		ticks(&s, 3);
		OK(tabby_player_loop_pattern(s.p, 7, 2, TABBY_SEEK_RESET, 2));
		ticks(&s, 6);
		tabby_player_position(s.p, &pos);
		CHECK(pos.order == -1 && pos.row == 2, "%s: position %d.%d", name, pos.order, pos.row);
		ticks(&s, 20);
		CHECK(tabby_player_ended(s.p), "%s: a looped pattern's end", name);
		/* and a seek goes back to the song */
		OK(tabby_player_seek(s.p, 1, 0, TABBY_SEEK_KEEP));
		ticks(&s, 9);
		CHECK(counted.calls == before, "%s: transport allocates", name);
		script_close(&s, "loop", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 -.3 wrap -.0 -.1 -.2 -.3 wrap -.0 -.1 -.2 -.3 end 1.0 1.1 1.2 1.3 0.0 0.1 0.2 0.3 end "
			: "0.0 0.1 0.2 -.2 -.3 wrap -.0 -.1 -.2 -.3 wrap -.0 -.1 -.2 -.3 end 1.0 1.1 1.2 1.3 end ");

		/* Bxx and Cxx start it again; a pattern loop works */
		script_open(&s, r, 3, 0, "1.2B02");
		OK(tabby_player_loop_pattern(s.p, 1, 0, TABBY_SEEK_KEEP, -1));
		ticks(&s, 8);
		script_close(&s, "loop with Bxx", name, "-.0 -.1 -.2 wrap -.0 -.1 -.2 wrap -.0 -.1 ");
		script_open(&s, r, 3, 0, "1.2C01");
		OK(tabby_player_loop_pattern(s.p, 1, 0, TABBY_SEEK_CUT, -1));
		ticks(&s, 7);
		script_close(&s, "loop with Cxx", name, "-.0 -.1 -.2 wrap -.1 -.2 wrap -.1 -.2 ");
		script_open(&s, r, 3, 0, "1.2C09");
		OK(tabby_player_loop_pattern(s.p, 1, 0, TABBY_SEEK_CUT, -1));
		ticks(&s, 4);
		script_close(&s, "loop with a Cxx past the end", name, "-.0 -.1 -.2 wrap -.0 ");
		script_open(&s, r, 3, 0, "1.1SB0 1.2SB1");
		OK(tabby_player_loop_pattern(s.p, 1, 0, TABBY_SEEK_CUT, 0));
		ticks(&s, 9);
		script_close(&s, "loop with SBx", name, "-.0 -.1 -.2 -.1 -.2 -.3 end ");

		/* a pattern that isn't there is 64 empty rows, and one an edit adds is
		 * heard the next time round */
		script_open(&s, r, 1, 0, NULL);
		OK(tabby_player_loop_pattern(s.p, 100, 63, TABBY_SEEK_KEEP, -1));
		OK(tabby_player_set_live(s.p, TABBY_LIVE_SPEED, 1));
		ticks(&s, 2);
		{
			tabby_edit *e;

			tabby_edit_begin(&e, s.song.sequence);
			script_effect(e, 100, 0, 'A', 1);
			tabby_edit_apply(e, NULL, NULL, NULL);
		}
		ticks(&s, 5);
		script_close(&s, "absent pattern", name, "-.63 wrap -.0 -.1 -.2 -.3 wrap -.0 -.1 ");

		/* the next order, from the song and out of a pattern */
		script_open(&s, r, 4, 0, "3.1B00");
		OK(tabby_player_set_next_order(s.p, 2));
		ticks(&s, 5);
		OK(tabby_player_set_next_order(s.p, 1));
		OK(tabby_player_set_next_order(s.p, -1));
		ticks(&s, 4);
		OK(tabby_player_loop_pattern(s.p, 3, 0, TABBY_SEEK_KEEP, 5));
		ticks(&s, 3);
		OK(tabby_player_set_next_order(s.p, 1));
		ticks(&s, 4);
		script_close(&s, "next order", name,
			"0.0 0.1 0.2 0.3 2.0 2.1 2.2 2.3 3.0 -.0 -.1 wrap -.0 -.1 1.0 1.1 1.2 ");
		/* a Bxx wins and drops it; a Cxx keeps its row */
		script_open(&s, r, 4, 0, "0.1B02 2.0C02");
		OK(tabby_player_set_next_order(s.p, 3));
		ticks(&s, 3);
		OK(tabby_player_set_next_order(s.p, 0));
		ticks(&s, 1);
		script_close(&s, "next order and Bxx", name, "0.0 0.1 2.0 0.2 ");

		/* the order lock */
		script_open(&s, r, 3, 0, "1.1B02 0.2C03");
		OK(tabby_player_lock_order(s.p, 1));
		ticks(&s, 5);
		OK(tabby_player_set_next_order(s.p, 1));
		ticks(&s, 5);
		OK(tabby_player_seek(s.p, 2, 3, TABBY_SEEK_KEEP));
		ticks(&s, 3);
		OK(tabby_player_seek(s.p, 2, 0, TABBY_SEEK_RESET));
		ticks(&s, 5);
		OK(tabby_player_lock_order(s.p, 0));
		ticks(&s, 9);
		script_close(&s, "order lock", name, r == TABBY_SONG_RULES_IT
			? "0.0 0.1 0.2 0.3 0.0 0.1 0.2 1.3 1.0 1.1 2.3 2.0 2.1 2.1 2.2 2.3 2.0 2.1 2.2 2.3 "
			  "0.0 0.1 0.2 1.3 2.0 end "
			: "0.0 0.1 0.2 0.3 0.0 0.1 0.2 1.3 1.0 1.1 2.3 2.0 2.1 2.0 2.1 2.2 2.3 2.0 2.1 2.2 2.3 end ");

		/* stop and single rows */
		script_open(&s, r, 2, 0, "1.1B00 1.2C01 1.3SE3");
		ticks(&s, 2);
		OK(tabby_player_lock_order(s.p, 1));
		OK(tabby_player_stop(s.p));
		ticks(&s, 20);
		tabby_player_position(s.p, &pos);
		CHECK(pos.order == 0 && pos.row == 1 && !tabby_player_ended(s.p), "%s: position after stop", name);
		OK(tabby_player_play_row(s.p, 1, 1));
		OK(tabby_player_set_live(s.p, TABBY_LIVE_SPEED, 1));
		ticks(&s, 9);
		OK(tabby_player_play_row(s.p, 1, 2));
		ticks(&s, 1);
		OK(tabby_player_play_row(s.p, 1, 3));
		ticks(&s, 9);
		OK(tabby_player_play_row(s.p, 200, 63));
		ticks(&s, 9);
		OK(tabby_player_seek(s.p, 1, 3, TABBY_SEEK_KEEP));
		ticks(&s, 1);
		script_close(&s, "stop and rows", name, "0.0 0.1 -.1 -.2 -.3 -.63 1.3 ");

		/* idle after the song has ended, and on a song with nothing in it */
		script_open(&s, r, 1, 0, NULL);
		ticks(&s, 9);
		OK(tabby_player_play_row(s.p, 0, 2));
		ticks(&s, 9);
		CHECK(!tabby_player_ended(s.p), "%s: a row after the end", name);
		script_close(&s, "row after the end", name, "0.0 0.1 0.2 0.3 end -.2 ");
		script_open(&s, r, 0, 0, NULL);
		OK(tabby_player_stop(s.p));
		ticks(&s, 9);
		OK(tabby_player_loop_pattern(s.p, 0, 62, TABBY_SEEK_KEEP, 0));
		ticks(&s, 13);
		script_close(&s, "empty song", name, "-.62 -.63 end ");
		script_open(&s, r, 0, 0, NULL);
		OK(tabby_player_play_row(s.p, 0, 5));
		ticks(&s, 9);
		CHECK(!tabby_player_ended(s.p), "%s: a row on an empty song", name);
		script_close(&s, "row on an empty song", name, "-.5 ");

		/* a queued order goes with the music through an edit, from before the
		 * first render too */
		script_open(&s, r, 3, 0, NULL);
		OK(tabby_player_set_next_order(s.p, 2));
		{
			static const uint8_t orders[4] = { 1, 0, 1, 2 };
			tabby_edit *e;

			tabby_edit_begin(&e, s.song.sequence);
			tabby_edit_orders(e, orders, 4, TABBY_FORM_IT, TABBY_FOLLOW_MUSIC);
			tabby_edit_apply(e, NULL, NULL, NULL);
			ticks(&s, 6);
			OK(tabby_player_set_next_order(s.p, 2));
			tabby_edit_begin(&e, s.song.sequence);
			tabby_edit_orders(e, orders + 1, 3, TABBY_FORM_IT, TABBY_FOLLOW_MUSIC);
			tabby_edit_apply(e, NULL, NULL, NULL);
		}
		ticks(&s, 4);
		script_close(&s, "queue through an edit", name, "1.0 1.1 1.2 1.3 3.0 3.1 2.2 2.3 1.0 1.1 ");

		/* errors change nothing */
		script_open(&s, r, 2, 0, NULL);
		CHECK(tabby_player_stop(NULL) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_play_row(NULL, 0, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_loop_pattern(NULL, 0, 0, 0, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_next_order(NULL, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_lock_order(NULL, 1) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_live(NULL, 0, 6) == TABBY_PLAYER_ERR_ARGUMENT, "%s: no player", name);
		CHECK(tabby_player_loop_pattern(s.p, 0, 0, TABBY_SEEK_PLAYTHROUGH, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_loop_pattern(s.p, 0, 0, TABBY_SEEK_RESET, -2) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_loop_pattern(s.p, 240, 0, TABBY_SEEK_RESET, 0) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_loop_pattern(s.p, -1, 0, TABBY_SEEK_RESET, 0) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_loop_pattern(s.p, 0, 4, TABBY_SEEK_RESET, 0) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_play_row(s.p, 0, -1) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_play_row(s.p, 9, 64) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_set_next_order(s.p, 2) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_set_next_order(s.p, -2) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_live(s.p, 3, 6) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_live(s.p, TABBY_LIVE_SPEED, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_live(s.p, TABBY_LIVE_TEMPO, 30) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_set_live(s.p, TABBY_LIVE_GLOBAL_VOLUME, 129) == TABBY_PLAYER_ERR_ARGUMENT,
			"%s: errors", name);
		ticks(&s, 9);
		script_close(&s, "errors", name, "0.0 0.1 0.2 0.3 1.0 1.1 1.2 1.3 end ");
	}

	/* the running speed and tempo, on rows of the default speed 6: IT's changes
	 * at the next row, BASS's at the next tick */
	for (k = 0; k < RULES; k++) {
		const int it = rules[k].ruleset == TABBY_SONG_RULES_IT;

		script_open(&s, rules[k].ruleset, 0, 0, NULL);
		tabby_player_loop_pattern(s.p, 0, 0, TABBY_SEEK_RESET, -1);
		ticks(&s, 4);
		tabby_player_set_live(s.p, TABBY_LIVE_SPEED, 3);
		ticks(&s, 2);
		put_text(&s, "| ");
		ticks(&s, 3);
		put_text(&s, "| ");
		ticks(&s, 1);
		tabby_player_set_live(s.p, TABBY_LIVE_TEMPO, 250);
		ticks(&s, 4);
		script_close(&s, "speed and tempo", rules[k].name, it ? "| -.1 | -.2 -.3 -.4 " : "-.0 -.1 | -.2 | -.3 -.4 -.5 ");
	}
}

/* ------------------------------------------------------------------------ */
/* A looped pattern against orders of it (SPEC-edit 11, check 5) */

/* Whether an XM, MOD or MTM pattern has effect fx with these bits of its parameter */
static int has_ft_effect(const tabby_song_sequence *q, uint32_t pattern, unsigned fx, int mask, int bits)
{
	const int32_t rows = tabby_song_pattern_rows(q, pattern);
	int32_t i;

	for (i = 0; i < 64 * rows; i++) {
		struct tabby_song_cell c;

		tabby_song_cell_get(q, pattern, (uint32_t)i / 64, (uint32_t)i % 64, &c);
		if ((c.type[1] == TABBY_CMD_MOD_FX + fx || c.type[1] == TABBY_CMD_XM_FX + fx) && (c.param[1] & mask) == bits)
			return 1;
	}
	return 0;
}

static void loop(int n, char **files)
{
	unsigned long compared = 0;
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a, b;
			struct tabby_player_options po;
			struct tabby_song_mem mem;
			struct tabby_itr_song itr;
			tabby_player *pa, *pb;
			const int r = rules[k].ruleset;
			uint32_t p;

			if (import(files[i], r, &a) != TABBY_SONG_OK)
				continue;
			if (import(files[i], r, &b) != TABBY_SONG_OK) {
				tabby_song_release(&a);
				continue;
			}
			memset(&mem, 0, sizeof(mem));
			mem.a = *tabby_song_libc_allocator();
			CHECK(tabby_itr_derive(a.sequence, &mem, &itr) == 0, "derive");
			options(&po, r);
			po.channels = 1 + (i & 1);
			po.playthrough = 0;
			/* patterns whose Bxx or end marker the song would follow elsewhere
			 * are left out, and an XM's or MTM's with an F00, which ends a song and
			 * starts a looped pattern again */
			for (p = 0; p < 240 && tabby_song_pattern_rows(a.sequence, p) <= 0; p++)
				;
			if (p < 240 && !has_effect(&itr.pat[p], "BT")
			    && !(a.sequence->profile.format != TABBY_SONG_FORMAT_MOD && has_ft_effect(a.sequence, p, 15, 0xFF, 0))
			    && (pa = player_on(&a, &po)) != NULL) {
				uint8_t orders[3];
				tabby_edit *e;
				size_t done = 0, c = calls[(i + k) % CALLS], got = c;

				memset(orders, (int)p, sizeof(orders));
				tabby_edit_begin(&e, b.sequence);
				tabby_edit_orders(e, orders, 3, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
				CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: orders", files[i]);
				pb = player_on(&b, &po);
				CHECK(tabby_player_loop_pattern(pa, (int)p, 0, TABBY_SEEK_RESET, 2) == TABBY_PLAYER_OK
					&& tabby_player_seek(pb, 0, 0, TABBY_SEEK_RESET) == TABBY_PLAYER_OK, "%s: start", files[i]);
				while (got == c && done < (c == 1 ? RATE / 2 : 60 * RATE)) {
					static float x[2 * 4096], y[2 * 4096];
					size_t other;

					got = tabby_player_render(pa, x, c, TABBY_PLAYER_FLOAT);
					other = tabby_player_render(pb, y, c, TABBY_PLAYER_FLOAT);
					/* the IT rules' song goes on when its last break lands on a
					 * row that hasn't played */
					if (got < other && r == TABBY_SONG_RULES_IT && has_effect(&itr.pat[p], "C"))
						other = got;
					/* BASS ends a song on pattern loops that never finish,
					 * where a looped pattern goes on */
					if (other < got && tabby_player_ended(pb) && has_ft_effect(a.sequence, p, 14, 0xF0, 0x60))
						got = other;
					if (got != other || memcmp(x, y, got * 4 * (size_t)po.channels)) {
						CHECK(0, "%s, %s: pattern %u differs at %lu (%lu and %lu frames)", rules[k].name, files[i],
							p, (unsigned long)done, (unsigned long)got, (unsigned long)other);
						break;
					}
					done += got;
				}
				compared += done;
				tabby_player_destroy(pb);
				tabby_player_destroy(pa);
			}
			tabby_itr_free(&itr);
			tabby_song_release(&a);
			tabby_song_release(&b);
		}
	CHECK(compared > 0, "nothing compared");
	printf("     %lu frames of looped patterns\n", compared);
}

/* ------------------------------------------------------------------------ */
/* The first pattern a row at a time, each for its own length */

/* A seek out of a pattern that loops, with the speed raised so that the old row goes on.
 * What the target row does a tick early is the same with the order locked or another one
 * queued: the seek goes first. Returns the seeks compared. */
static int steered_seek(const char *file, int ruleset)
{
	static float x[2 * 6000], y[2 * 6000];
	struct tabby_player_options po;
	struct tabby_song song;
	int row, how, m, seeks = 0;

	if (import(file, ruleset, &song) != TABBY_SONG_OK)
		return 0;
	options(&po, ruleset);
	po.playthrough = 0;
	po.loops = -1;
	for (row = 0; row < 48; row++)
		for (how = 0; how < 2; how++) {
			tabby_player *p[2];

			for (m = 0; m < 2; m++) {
				p[m] = player_on(&song, &po);
				tabby_player_loop_pattern(p[m], 0, 0, TABBY_SEEK_RESET, -1);
				tabby_player_render(p[m], x, 3000, TABBY_PLAYER_FLOAT);
				tabby_player_seek(p[m], 0, row, TABBY_SEEK_KEEP);
				tabby_player_set_live(p[m], TABBY_LIVE_SPEED, 12);
			}
			if (how)
				tabby_player_set_next_order(p[1], 0);
			else
				tabby_player_lock_order(p[1], 1);
			/* the rest of the old row and the start of the target */
			tabby_player_render(p[0], x, 6000, TABBY_PLAYER_FLOAT);
			tabby_player_render(p[1], y, 6000, TABBY_PLAYER_FLOAT);
			CHECK(!memcmp(x, y, sizeof(x)), "%s: a seek to row %d with %s", file, row, how ? "an order queued" : "the order locked");
			seeks++;
			tabby_player_destroy(p[0]);
			tabby_player_destroy(p[1]);
		}
	tabby_song_release(&song);
	return seeks;
}

/* An edit between a seek and its first row, with the empty pattern past an XM's last one
 * playing: there's no order yet */
static int edit_before_order(const char *file, int ruleset)
{
	static float x[2 * 6000];
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p;
	tabby_edit *e;
	int sought;

	if (import(file, ruleset, &song) != TABBY_SONG_OK)
		return 0;
	options(&po, ruleset);
	po.playthrough = 0;
	p = player_on(&song, &po);
	CHECK(tabby_player_loop_pattern(p, tabby_song_sequence_settings(song.sequence)->raw_pattern_count, 0,
		TABBY_SEEK_RESET, -1) == TABBY_PLAYER_OK, "%s: the pattern past the last one", file);
	tabby_player_render(p, x, 3000, TABBY_PLAYER_FLOAT);
	sought = tabby_player_seek(p, 0, 0, TABBY_SEEK_KEEP) == TABBY_PLAYER_OK;
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: an edit before the order", file);
	tabby_player_render(p, x, 6000, TABBY_PLAYER_FLOAT);
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return sought;
}

static void rows(int n, char **files)
{
	unsigned long compared = 0;
	int i, k, seeks = 0, edits = 0;

	for (i = 0; i < n; i++) {
		if (strstr(files[i], "p-mod-e00-"))
			seeks += steered_seek(files[i], TABBY_SONG_RULES_BASS18);
		if (strstr(files[i], "p-xm-j-"))
			edits += edit_before_order(files[i], TABBY_SONG_RULES_BASS20);
	}
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song a;
			struct tabby_player_options po;
			struct tabby_song_mem mem;
			struct tabby_itr_song itr;
			tabby_player *pa, *pb;
			const int r = rules[k].ruleset;
			const struct tabby_song_settings *st;
			uint32_t p;

			if (import(files[i], r, &a) != TABBY_SONG_OK)
				continue;
			memset(&mem, 0, sizeof(mem));
			mem.a = *tabby_song_libc_allocator();
			CHECK(tabby_itr_derive(a.sequence, &mem, &itr) == 0, "derive");
			options(&po, r);
			po.playthrough = 0;
			st = tabby_song_sequence_settings(a.sequence);
			for (p = 0; p < 240 && tabby_song_pattern_rows(a.sequence, p) <= 0; p++)
				;
			if (p < 240 && !has_effect(&itr.pat[p], "ABCST") && st->speed == st->raw_speed && st->tempo == st->raw_tempo
			    && (pa = player_on(&a, &po)) != NULL) {
				const int32_t stored = tabby_song_pattern_rows(a.sequence, p);
				/* BASS 2.x plays a longer IT pattern as 64 blank rows */
				const int32_t count = stored > 256 && r == TABBY_SONG_RULES_BASS20
					&& tabby_song_bank_format(a.bank, NULL) == TABBY_SONG_FORMAT_IT ? 64 : stored;
				const size_t len = (size_t)st->speed * tick_frames(r, st->tempo);
				int row;

				pb = player_on(&a, &po);
				tabby_player_loop_pattern(pa, (int)p, 0, TABBY_SEEK_RESET, 0);
				tabby_player_stop(pb);
				for (row = 0; row < count && len; row++) {
					size_t left = len;

					CHECK(tabby_player_play_row(pb, (int)p, row) == TABBY_PLAYER_OK, "%s: play row %d", files[i], row);
					while (left) {
						const size_t c = left < 4096 ? left : 4096;

						if (!same_call(pa, pb, c)) {
							CHECK(0, "%s, %s: row %d differs", rules[k].name, files[i], row);
							row = count;
							break;
						}
						left -= c;
						compared += c;
					}
				}
				tabby_player_destroy(pb);
				tabby_player_destroy(pa);
			}
			tabby_itr_free(&itr);
			tabby_song_release(&a);
		}
	CHECK(compared > 0, "nothing compared");
	CHECK(seeks && edits, "%d steered seeks, %d edits", seeks, edits);
	printf("     %lu frames of stepped rows, %d steered seeks, %d edits before an order\n", compared, seeks, edits);
}

/* ------------------------------------------------------------------------ */
/* IT saved states: another player goes on exactly the same */

static void states(int n, char **files)
{
	static uint8_t state[1 << 20];
	unsigned long loads = 0;
	int i, k;

	for (i = 0; i < n; i++) {
		struct tabby_song a;
		struct tabby_player_options po;
		tabby_player *pa, *pb;

		if (import(files[i], TABBY_SONG_RULES_IT, &a) != TABBY_SONG_OK)
			continue;
		options(&po, TABBY_SONG_RULES_IT);
		po.loops = 3;
		pa = player_on(&a, &po);
		pb = player_on(&a, &po);
		for (k = 0; k < 7 && pa && pb; k++) {
			static float buf[2 * 4096];
			size_t size;
			int c;

			tabby_player_seek(pa, 0, 0, TABBY_SEEK_RESET);
			tabby_player_lock_order(pa, 0);
			tabby_player_render(pa, buf, 3000, TABBY_PLAYER_FLOAT);
			if (k == 1)
				tabby_player_loop_pattern(pa, 0, 0, TABBY_SEEK_KEEP, 2);
			else if (k == 2)
				tabby_player_loop_pattern(pa, 239, 60, TABBY_SEEK_KEEP, -1);
			else if (k == 3)
				tabby_player_lock_order(pa, 1);
			else if (k == 4)
				tabby_player_set_next_order(pa, 0);
			else if (k == 5)
				tabby_player_play_row(pa, 0, 0);
			else if (k == 6)
				tabby_player_stop(pa);
			tabby_player_set_live(pa, TABBY_LIVE_SPEED, 3);
			tabby_player_render(pa, buf, k & 1 ? 700 : 4000, TABBY_PLAYER_FLOAT);
			size = tabby_player_save_state(pa, state, sizeof(state));
			if (!size || size > sizeof(state))
				continue;
			CHECK(tabby_player_load_state(pb, state, size) == TABBY_PLAYER_OK, "%s: load, mode %d", files[i], k);
			for (c = 0; c < 60; c++)
				if (!same_call(pa, pb, 4096)) {
					CHECK(0, "%s: state in mode %d goes on differently", files[i], k);
					break;
				}
			loads++;
		}
		tabby_player_destroy(pa);
		tabby_player_destroy(pb);
		tabby_song_release(&a);
	}
	CHECK(loads > 0, "no states");
	printf("     %lu states\n", loads);
}

/* ------------------------------------------------------------------------ */
/* Notes */

static uint32_t rnd = 4711;    /* or LIVE_SEED from the environment */

static uint32_t draw(void)
{
	rnd = rnd * 1103515245u + 12345u;
	return rnd >> 5;
}

/* A cell for one of the song's sounds, with IT's commands. global lets in the
 * commands that act on the song. */
static void random_cell(struct tabby_song_cell *c, const struct tabby_song *song, int global)
{
	static const char effects[] = "DEFGHIJKLMNOPQRSSSSUXYZ", song_effects[] = "ABCTVWSS";
	const uint32_t ins = tabby_song_instruments_count(song->instruments), smp = tabby_song_bank_count(song->bank);
	const int insmode = (tabby_song_sequence_settings(song->sequence)->flags & TABBY_SONG_INSTRUMENTS) != 0;
	const uint32_t n = insmode ? ins : smp;

	memset(c, 0, sizeof(*c));
	c->note = (uint16_t)(37 + draw() % 48);
	c->instrument = (uint16_t)(n ? 1 + draw() % (n < 255 ? n : 255) : 0);
	if (draw() % 2) {
		c->type[0] = (uint16_t)(TABBY_CMD_IT_VOLUME + draw() % 10);
		c->param[0] = (uint8_t)(c->type[0] <= TABBY_CMD_IT_PAN ? draw() % 65 : draw() % 10);
	}
	if (draw() % 2) {
		const char l = global && draw() % 2 ? song_effects[draw() % 8] : effects[draw() % (sizeof(effects) - 1)];

		c->type[1] = (uint16_t)TABBY_CMD_IT_LETTER(l);
		c->param[1] = (uint8_t)draw();
		/* the S commands on the song's rows */
		if (l == 'S' && !global && ((c->param[1] >> 4) == 6 || (c->param[1] >> 4) == 0xB || (c->param[1] >> 4) == 0xE))
			c->param[1] &= 0x3F;
	}
}

/* A song whose order list is one pattern with a cell in its first row, and maybe
 * another further down */
static int only_cells(struct tabby_song *song, const struct tabby_song_cell *cell, int channel,
	const struct tabby_song_cell *second, int row)
{
	static const uint8_t orders[1] = { 0 };
	const uint32_t slots = tabby_song_sequence_pattern_slots(song->sequence);
	tabby_edit *e;
	struct tabby_song_cell *grid;
	uint32_t p;

	if (tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
		return -1;
	for (p = 1; p < slots; p++)
		if (tabby_song_pattern_rows(song->sequence, p) >= 0)
			tabby_edit_pattern_remove(e, p);
	tabby_edit_pattern_remove(e, 0);
	grid = tabby_edit_pattern(e, 0, 64, TABBY_FORM_IT);
	if (grid)
		grid[channel] = *cell;
	if (grid && second)
		grid[row * 64 + channel] = *second;
	tabby_edit_orders(e, orders, 1, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static int only_cell(struct tabby_song *song, const struct tabby_song_cell *cell, int channel)
{
	return only_cells(song, cell, channel, NULL, 0);
}

static void note_of(struct tabby_note *n, const struct tabby_song_cell *c, int channel)
{
	memset(n, 0, sizeof(*n));
	n->size = sizeof(*n);
	n->channel = channel;
	n->cell = *c;
}

static float loudest(const float *x, size_t n)
{
	float m = 0;

	while (n--) {
		const float a = *x < 0 ? -*x : *x;

		if (a > m)
			m = a;
		x++;
	}
	return m;
}

/* The next MIDI piece of a ring, or 0 */
static int next_midi(tabby_event_ring *ring, struct tabby_event *ev)
{
	while (tabby_event_ring_pop(ring, ev))
		if (ev->type == TABBY_EVENT_SONG_MIDI)
			return 1;
	return 0;
}

/* Whether two rings hold the same MIDI messages; empties both and adds to count */
static int same_midi(tabby_event_ring *a, tabby_event_ring *b, unsigned long *count)
{
	struct tabby_event x, y;
	int same = 1;

	for (;;) {
		const int in_a = next_midi(a, &x), in_b = next_midi(b, &y);

		if (in_a != in_b || (in_a && (x.id != y.id || x.asset != y.asset)))
			same = 0;
		if (!in_a && !in_b)
			return same;
		++*count;
	}
}

static tabby_event_ring *rings[2];

static void open_rings(void)
{
	tabby_event_ring_create(&rings[0], 4096, NULL);
	tabby_event_ring_create(&rings[1], 4096, NULL);
}

static void close_rings(void)
{
	tabby_event_ring_destroy(rings[0]);
	tabby_event_ring_destroy(rings[1]);
}

/* Whether 1.8 plays an MO3 with this cell alone differently from the next row on, where the
 * cell's track has ended: one made from an S3M without the Amiga limits, and one made from an
 * IT with the volume that a tremolo or tremor left. A note with the song stopped is on no row,
 * so no track ends there. */
static int track_end_plays(const struct tabby_song *song, const struct tabby_song_cell *cell, int ruleset)
{
	const struct tabby_song_profile *p = tabby_song_sequence_profile(song->sequence);

	if (ruleset != TABBY_SONG_RULES_BASS18 || p->format != TABBY_SONG_FORMAT_MO3)
		return 0;
	return (p->made_from == TABBY_SONG_FORMAT_S3M && (song->sequence->facts[15] & 0x10))
		|| (p->made_from == TABBY_SONG_FORMAT_IT && (cell->type[1] == TABBY_CMD_IT_LETTER('R')
			|| cell->type[1] == TABBY_CMD_IT_LETTER('I')));
}

/* SPEC-edit 11, check 3 */
static void record(int n, char **files)
{
	unsigned long notes = 0, heard = 0, midi = 0;
	int i, k;

	open_rings();
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_note note;
			struct tabby_song_cell cell;
			tabby_player *a, *b;
			const int channel = (int)(draw() % 4), r = rules[k].ruleset;
			size_t done = 0;
			const size_t c = calls[(i + k) % CALLS];
			uint32_t id = 0;

			if (import(files[i], r, &song) != TABBY_SONG_OK)
				continue;
			random_cell(&cell, &song, 0);
			options(&po, r);
			po.playthrough = 0;
			po.channels = 1 + (i & 1);
			po.midi_events = 1;
			po.events = rings[0];
			if (!track_end_plays(&song, &cell, r) && only_cell(&song, &cell, channel) == TABBY_SONG_OK && (a = player_on(&song, &po)) != NULL) {
				unsigned long before;
				float peak = 0;

				po.events = rings[1];
				b = player_on(&song, &po);
				note_of(&note, &cell, channel);
				note.start = i & 2 ? TABBY_NOTE_NEXT_TICK : TABBY_NOTE_NEXT_FRAME;
				before = counted.calls;
				tabby_player_stop(b);
				{
					/* an argument error is only for a number the song doesn't have */
					const int absent = cell.instrument && !tabby_song_instruments_get(song.instruments, cell.instrument)
						&& !tabby_song_instruments_mo3_record(song.instruments, cell.instrument);
					const int insmode = (tabby_song_sequence_settings(song.sequence)->flags & TABBY_SONG_INSTRUMENTS) != 0;
					const int e = tabby_player_note_on(b, &note, &id);

					CHECK(e == TABBY_PLAYER_OK ? !absent || !insmode : absent && e == TABBY_PLAYER_ERR_ARGUMENT,
						"%s, %s: note gives %d", rules[k].name, files[i], e);
				}
				tabby_player_seek(a, 0, 0, TABBY_SEEK_RESET);
				while (id && done < (c < 8 ? RATE / 2 : 3 * RATE)) {
					static float x[2 * 4096], y[2 * 4096];
					const size_t got = tabby_player_render(a, x, c, TABBY_PLAYER_FLOAT);
					const float m = loudest(x, got * (size_t)po.channels);

					if (tabby_player_render(b, y, c, TABBY_PLAYER_FLOAT) != c
					    || memcmp(x, y, got * 4 * (size_t)po.channels)) {
						CHECK(0, "%s, %s: note %d ins %d vol %x.%d fx %x.%02x on %d differs at %lu, calls of %lu",
							rules[k].name, files[i], cell.note, cell.instrument, cell.type[0], cell.param[0],
							cell.type[1], cell.param[1], channel, (unsigned long)done, (unsigned long)c);
						break;
					}
					peak = m > peak ? m : peak;
					done += got;
					if (got < c)
						break;
				}
				CHECK(counted.calls == before, "%s: a note allocates", files[i]);
				/* the seek plays the song's first tick, which posts nothing */
				if (id && r == TABBY_SONG_RULES_IT) {
					static float x[2 * 512];

					tabby_player_destroy(a);
					po.events = rings[0];
					a = player_on(&song, &po);
					tabby_player_render(a, x, 512, TABBY_PLAYER_FLOAT);
					tabby_player_render(a, x, 512, TABBY_PLAYER_FLOAT);
					CHECK(same_midi(rings[0], rings[1], &midi), "%s: another MIDI log", files[i]);
				}
				same_midi(rings[0], rings[1], &(unsigned long){ 0 });
				notes += id != 0;
				heard += peak > 0;
				tabby_player_destroy(a);
				tabby_player_destroy(b);
			}
			tabby_song_release(&song);
		}
	CHECK(heard > 0, "nothing heard");
	close_rings();
	CHECK(midi > 0, "no MIDI");
	printf("     %lu notes, %lu heard, %lu MIDI events\n", notes, heard, midi);
}

/* The loudest point of the next frames */
static float hear(tabby_player *p, size_t frames)
{
	static float x[2 * 1024];
	float m = 0;

	while (frames) {
		const size_t c = frames < 1024 ? frames : 1024;
		const size_t got = tabby_player_render(p, x, c, TABBY_PLAYER_FLOAT);
		const float now = loudest(x, got * 2);

		m = now > m ? now : m;
		frames -= c;
		CHECK(got == c, "a call came back short");
	}
	return m;
}

/* Long enough for what a stopped voice leaves to have died away */
#define GONE 12000

static void notes(int n, char **files)
{
	unsigned long tried = 0;
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_note note;
			struct tabby_song_cell cell;
			const char *const name = rules[k].name;
			tabby_player *p;
			uint32_t id = 0, id2 = 0, id3 = 0, s, count;
			int how, c, on = 0, ch[3] = { 0, 0, 0 };

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			p = player_on(&song, &po);
			/* imports mute the channels a file doesn't have, and a recorded note
			 * goes by the channel's own setting */
			for (c = 63; c >= 0 && on < 3; c--)
				if (!(tabby_song_sequence_channel(song.sequence, c)->flags & TABBY_CHANNEL_MUTED))
					ch[on++] = c;
			/* a sample that still sounds a while after it starts */
			count = tabby_song_bank_count(song.bank);
			memset(&cell, 0, sizeof(cell));
			cell.note = 61;
			for (s = 1; p && s <= count && !id2; s++) {
				note_of(&note, &cell, ch[0]);
				note.sample = s;
				tabby_player_stop(p);
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK, "%s, %s: sample %u", name, files[i], s);
				if (id && hear(p, 1000) > 0.001f && hear(p, 12000) > 0.001f && hear(p, 5000) > 0.001f)
					id2 = s;
			}
			if (id2 && on == 3) {
				note.sample = id2;
				tried++;
				for (how = TABBY_NOTE_RELEASE; how <= TABBY_NOTE_FADE_OUT; how++) {
					/* a sample of its own has no fadeout, so that's a stop */
					tabby_player_stop(p);
					hear(p, GONE);
					tabby_player_note_on(p, &note, &id);
					CHECK(hear(p, 3000) > 0, "%s, %s: a note", name, files[i]);
					CHECK(tabby_player_note_off(p, id, how) == TABBY_PLAYER_OK, "%s: note off", name);
					if (how == TABBY_NOTE_RELEASE)
						continue;
					hear(p, GONE);
					CHECK(hear(p, 3000) == 0, "%s, %s: ended by %d, still there", name, files[i], how);
					CHECK(tabby_player_note_off(p, id, how) == TABBY_PLAYER_OK, "%s: again", name);
				}
				/* three channels, one ended by its id and the rest together */
				tabby_player_stop(p);
				hear(p, GONE);
				tabby_player_note_on(p, &note, &id);
				hear(p, 1234);
				note.channel = ch[1];
				tabby_player_note_on(p, &note, &id2);
				hear(p, 777);
				note.channel = ch[2];
				tabby_player_note_on(p, &note, &id3);
				CHECK(id && id2 && id3 && id != id2 && id2 != id3 && id != id3, "%s: ids", name);
				tabby_player_note_off(p, id, TABBY_NOTE_STOP);
				hear(p, GONE);
				CHECK(hear(p, 3000) > 0, "%s, %s: two notes left", name, files[i]);
				tabby_player_note_off(p, 0, TABBY_NOTE_STOP);
				hear(p, GONE);
				CHECK(hear(p, 3000) == 0, "%s, %s: none left", name, files[i]);

				/* a note that waits for a tick: released early it still sounds, stopped
				 * early it doesn't */
				note.channel = ch[0];
				tabby_player_note_on(p, &note, &id);
				hear(p, 100);
				note.channel = ch[1];
				note.start = TABBY_NOTE_NEXT_TICK;
				tabby_player_note_on(p, &note, &id2);
				tabby_player_note_off(p, id2, TABBY_NOTE_STOP);
				tabby_player_note_off(p, id, TABBY_NOTE_STOP);
				hear(p, GONE);
				CHECK(hear(p, 3000) == 0, "%s, %s: stopped before it started", name, files[i]);
				tabby_player_note_on(p, &note, &id2);
				tabby_player_note_off(p, id2, TABBY_NOTE_RELEASE);
				CHECK(hear(p, 3000) > 0, "%s, %s: a quick tap", name, files[i]);
				tabby_player_note_off(p, id2, TABBY_NOTE_STOP);

				/* a muted channel's note is silent */
				hear(p, GONE);
				tabby_player_mute(p, ch[1], 1);
				tabby_player_note_on(p, &note, &id2);
				CHECK(hear(p, 3000) == 0, "%s, %s: a muted note", name, files[i]);

				/* errors */
				note.channel = 64;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT && !id, "%s: channel", name);
				note.channel = 0;
				/* the IT rules have empty slots up to 235 */
				note.sample = 1 + (rules[k].ruleset == TABBY_SONG_RULES_IT && count < 235 ? 235 : count);
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: sample", name);
				note.sample = 1;
				note.bank = song.bank;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: bank", name);
				note.bank = NULL;
				note.start = 2;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: start", name);
				note.start = 0;
				note.cell.note = TABBY_NOTE_OFF;
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: control note", name);
				note.cell.note = 61;
				note.cell.type[1] = TABBY_CMD_XM_EFFECT(3);
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: XM's command", name);
				CHECK(tabby_player_note_on(NULL, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT
					&& tabby_player_note_on(p, NULL, NULL) == TABBY_PLAYER_ERR_ARGUMENT
					&& tabby_player_note_off(NULL, 0, 0) == TABBY_PLAYER_ERR_ARGUMENT
					&& tabby_player_note_off(p, 0, 3) == TABBY_PLAYER_ERR_ARGUMENT, "%s: arguments", name);
			}
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	CHECK(tried > 0, "nothing tried");
	printf("     %lu songs\n", tried);
}

/* One random transport or note call */
static void random_call(tabby_player *p, const struct tabby_song *song, uint32_t *ids)
{
	const int orders = 1 + (int)(draw() % 8);
	struct tabby_note note;
	struct tabby_song_cell cell;

	switch (draw() % 16) {
	case 0: tabby_player_stop(p); break;
	case 1: tabby_player_play_row(p, (int)(draw() % 12), (int)(draw() % 64)); break;
	case 2: tabby_player_loop_pattern(p, (int)(draw() % 12), (int)(draw() % 64), (int)(draw() % 3), (int)(draw() % 4) - 1); break;
	case 3: tabby_player_set_next_order(p, (int)(draw() % (uint32_t)orders) - 1); break;
	case 4: tabby_player_lock_order(p, draw() & 1); break;
	case 5:
		if (draw() & 1)
			tabby_player_set_live(p, TABBY_LIVE_SPEED, 1 + (int)(draw() % 12));
		else
			tabby_player_set_live(p, TABBY_LIVE_TEMPO, 60 + (int)(draw() % 190));
		break;
	case 6: tabby_player_set_live(p, TABBY_LIVE_GLOBAL_VOLUME, (int)(draw() % 129)); break;
	case 7: tabby_player_seek(p, (int)(draw() % (uint32_t)orders), (int)(draw() % 64), (int)(draw() % 3)); break;
	case 8:
	case 9: tabby_player_note_off(p, ids[draw() % 8], (int)(draw() % 3)); break;
	default:
		random_cell(&cell, song, 1);
		note_of(&note, &cell, (int)(draw() % 6));
		if (draw() % 16 == 0)
			note.channel = (int)(draw() % 64);
		if (draw() % 4 == 0)
			note.sample = 1 + draw() % 8;
		if (draw() % 8 == 0)
			note.cell.instrument = 0;
		if (draw() % 8 == 0)
			note.cell.note = 0;
		note.start = (int)(draw() & 1);
		note.flags = draw() % 3 ? 0 : TABBY_NOTE_TRACKER_KEY | (draw() & 1 ? TABBY_NOTE_LAST_NUMBER : 0);
		tabby_player_note_on(p, &note, &ids[draw() % 8]);
		break;
	}
}

static void note_fuzz(int n, char **files)
{
	unsigned long made = 0, before;
	int i, k, j;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			static int32_t buf[2 * 4096];
			struct tabby_song song;
			struct tabby_player_options po;
			tabby_player *p;
			uint32_t ids[8] = { 0 };

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			po.channels = 1 + (i & 1);
			po.tracker_mute = (i >> 1) & 1;
			po.tracker_compat = (i >> 3) & 1;
			po.voice_limit = i & 4 ? 4 : 0;
			p = player_on(&song, &po);
			before = counted.calls;
			for (j = 0; p && j < 300; j++, made++) {
				random_call(p, &song, ids);
				if (draw() % 3)
					tabby_player_render(p, buf, 1 + draw() % (draw() % 4 ? 700 : 4096), (int)(draw() % 4));
			}
			CHECK(counted.calls == before, "%s, %s: a call allocates", rules[k].name, files[i]);
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	printf("     %lu calls\n", made);
}

/* ------------------------------------------------------------------------ */
/* The preview pool */

static void pool_options(struct tabby_preview_options *o, int ruleset)
{
	tabby_preview_options_default(o);
	o->ruleset = ruleset;
	o->rate = RATE;
	o->allocator = &counting_allocator;
	o->voices = 8;
}

/* SPEC-edit 11, check 3. The follow is of a player in one of its modes, with
 * its global volume turned down. */
static void preview(int n, char **files)
{
	unsigned long notes = 0, heard = 0, midi = 0;
	int i, k;

	open_rings();
	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_preview_options vo;
			struct tabby_note note;
			struct tabby_song_cell cell;
			const struct tabby_song_channel *ch;
			tabby_player *a = NULL, *b = NULL;
			tabby_preview *v = NULL;
			const int channel = (int)(draw() % 4), r = rules[k].ruleset, how = (int)(draw() % 5);
			const size_t c = calls[(i + k) % CALLS];
			size_t done = 0;
			uint32_t id = 0;
			float peak = 0;

			if (import(files[i], r, &song) != TABBY_SONG_OK)
				continue;
			random_cell(&cell, &song, 0);
			ch = tabby_song_sequence_channel(song.sequence, channel);
			/* a lane has center pan and full volume, a song's channel its own */
			cell.type[1] = TABBY_CMD_IT_LETTER('X');
			cell.param[1] = 0x80;
			if (ch->pan == 128 && !(ch->flags & TABBY_CHANNEL_SURROUND) && draw() % 4 && (k == 0
				|| tabby_song_bank_format(song.bank, NULL) <= TABBY_SONG_FORMAT_XM))
				random_cell(&cell, &song, 0);
			options(&po, r);
			po.playthrough = 0;
			po.channels = 1 + (i & 1);
			pool_options(&vo, r);
			vo.channels = po.channels;
			vo.midi_events = 1;
			vo.events = rings[1];
			/* the pool takes the player's mixing options, not these */
			vo.interpolation = TABBY_INTERP_NEAREST;
			if (!(ch->flags & TABBY_CHANNEL_MUTED) && ch->volume == 64
			    && only_cell(&song, &cell, channel) == TABBY_SONG_OK
			    && (a = player_on(&song, &po)) != NULL && (b = player_on(&song, &po)) != NULL
			    && tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK) {
				static float x[2 * 4096], y[2 * 4096];
				unsigned long before = counted.calls;

				if (how == 1)
					tabby_player_stop(b);
				else if (how == 2)
					tabby_player_render(b, x, 4096, TABBY_PLAYER_FLOAT);
				/* a song at speed 0 has no end to wait for */
				else if (how == 3 && song.sequence->settings.speed)
					while (tabby_player_render(b, x, 4096, TABBY_PLAYER_FLOAT) == 4096)
						;
				tabby_player_set_live(b, TABBY_LIVE_GLOBAL_VOLUME, 3);
				CHECK(tabby_preview_follow(v, b) == TABBY_PLAYER_OK, "%s: follow", files[i]);
				note_of(&note, &cell, i & 4 ? TABBY_LANE_AUTO : channel);
				tabby_preview_note_on(v, &note, &id);
				if (how == 4)
					tabby_player_destroy(b), b = NULL;
				tabby_player_seek(a, 0, 0, TABBY_SEEK_RESET);
				while (id && done < (c < 8 ? RATE / 2 : 3 * RATE)) {
					const size_t got = tabby_player_render(a, x, c, TABBY_PLAYER_FLOAT);
					const float m = loudest(x, got * (size_t)po.channels);

					if (tabby_preview_render(v, y, c, TABBY_PLAYER_FLOAT) != c
					    || memcmp(x, y, got * 4 * (size_t)po.channels)) {
						CHECK(0, "%s, %s: note %d ins %d vol %x.%d fx %x.%02x on %d differs at %lu, calls of %lu, "
							"followed in mode %d", rules[k].name, files[i], cell.note, cell.instrument, cell.type[0],
							cell.param[0], cell.type[1], cell.param[1], channel, (unsigned long)done,
							(unsigned long)c, how);
						break;
					}
					peak = m > peak ? m : peak;
					done += got;
					if (got < c)
						break;
				}
				CHECK(counted.calls == before, "%s: a preview allocates", files[i]);
				if (id && r == TABBY_SONG_RULES_IT && !(i & 4)) {
					tabby_player_destroy(a);
					po.midi_events = 1;
					po.events = rings[0];
					a = player_on(&song, &po);
					tabby_player_render(a, x, 512, TABBY_PLAYER_FLOAT);
					tabby_player_render(a, x, 512, TABBY_PLAYER_FLOAT);
					CHECK(same_midi(rings[0], rings[1], &midi), "%s: another MIDI log", files[i]);
				}
				same_midi(rings[0], rings[1], &(unsigned long){ 0 });
				notes += id != 0;
				heard += peak > 0;
			}
			tabby_preview_destroy(v);
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_song_release(&song);
		}
	CHECK(heard > 0, "nothing heard");
	close_rings();
	CHECK(midi > 0, "no MIDI");
	printf("     %lu previews, %lu heard, %lu MIDI events\n", notes, heard, midi);
}

/* One random preview call */
static void random_preview(tabby_preview *v, const struct tabby_song *song, uint32_t *ids, int voices)
{
	struct tabby_note note;
	struct tabby_song_cell cell;

	if (draw() % 3 == 0) {
		tabby_preview_note_off(v, draw() % 16 ? ids[draw() % 8] : 0, (int)(draw() % 3));
		return;
	}
	random_cell(&cell, song, 1);
	note_of(&note, &cell, draw() % 2 ? TABBY_LANE_AUTO : (int)(draw() % (uint32_t)voices));
	note.start = (int)(draw() & 1);
	if (draw() % 4 == 0)
		note.sample = 1 + draw() % 8;
	if (draw() % 4 == 0)
		note.bank = song->bank;
	if (draw() % 4 == 0)
		note.instruments = song->instruments;
	if (draw() % 8 == 0)
		note.cell.instrument = 0;
	tabby_preview_note_on(v, &note, &ids[draw() % 8]);
}

/* SPEC-edit 11, check 4 */
static void beside(int n, char **files)
{
	unsigned long compared = 0;
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_preview_options vo;
			tabby_player *a, *b = NULL;
			tabby_preview *v = NULL;
			uint32_t ids[8] = { 0 };
			const size_t c = calls[(i + k) % CALLS];
			size_t done = 0;

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			po.channels = 1 + (i & 1);
			po.loops = 1;
			pool_options(&vo, rules[k].ruleset);
			vo.channels = po.channels;
			a = player_on(&song, &po);
			if (a && (b = player_on(&song, &po)) != NULL && tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK) {
				unsigned long before = counted.calls;

				tabby_preview_follow(v, b);
				while (done < (c < 8 ? RATE / 4 : 6 * RATE)) {
					static int32_t x[2 * 4096], y[2 * 4096], z[2 * 4096];
					size_t got;

					if (draw() % (c < 8 ? 200 : 3) == 0)
						random_preview(v, &song, ids, (int)vo.voices);
					memset(x, 0, sizeof(x));
					memset(y, 0, sizeof(y));
					memset(z, 0, sizeof(z));
					got = tabby_player_render(a, x, c, TABBY_PLAYER_S32_ADD);
					if (tabby_player_render(b, y, c, TABBY_PLAYER_S32_ADD) != got || memcmp(x, y, sizeof(x))) {
						CHECK(0, "%s, %s: the song differs at %lu", rules[k].name, files[i], (unsigned long)done);
						break;
					}
					CHECK(tabby_preview_render(v, z, c, TABBY_PLAYER_S32_ADD) == c, "short");
					done += c;
				}
				CHECK(counted.calls == before, "%s: a preview allocates", files[i]);
				compared += done;
				if (k == 0) {
					static uint8_t sa[1 << 20], sb[1 << 20];
					const size_t size = tabby_player_save_state(a, sa, sizeof(sa));

					CHECK(tabby_player_save_state(b, sb, sizeof(sb)) == size && (size > sizeof(sa) || !memcmp(sa, sb, size)),
						"%s: the states differ", files[i]);
				}
			}
			tabby_preview_destroy(v);
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_song_release(&song);
		}
	printf("     %lu frames with previews beside them\n", compared);
}

/* The loudest point of a pool's next frames */
static float pool_hear(tabby_preview *v, size_t frames)
{
	static float x[2 * 1024];
	float m = 0;

	while (frames) {
		const size_t c = frames < 1024 ? frames : 1024;

		CHECK(tabby_preview_render(v, x, c, TABBY_PLAYER_FLOAT) == c, "a pool's call came back short");
		m = loudest(x, c * 2) > m ? loudest(x, c * 2) : m;
		frames -= c;
	}
	return m;
}

/* Whether a sample of an MO3 made from a MOD or MTM has a tuning word that's no finetune.
 * BASS plays nothing with it. */
static int no_pitch(const struct tabby_song_sample *s, int ruleset)
{
	return ruleset != TABBY_SONG_RULES_IT && s->tuning == TABBY_TUNING_MO3 && s->mo3_word > 0x1000 && s->mo3_word < 0xFFFFF000
		&& (s->made_from == TABBY_SONG_FORMAT_MOD || s->made_from == TABBY_SONG_FORMAT_MTM);
}

/* Whether C-5 is a note below 1 in an XM with Amiga slides. BASS finds its period in front of
 * the table, so the C5 speed doesn't say how it sounds. */
static int below_table(const struct tabby_song *song, const struct tabby_song_sample *s, int ruleset)
{
	return ruleset != TABBY_SONG_RULES_IT && song->bank->format == TABBY_SONG_FORMAT_XM
		&& !(tabby_song_sequence_settings(song->sequence)->flags & TABBY_SONG_LINEAR) && 49 + s->relative_note < 1;
}

/* A song whose memory is counted */
static int counted_song(const char *path, int ruleset, struct tabby_song *song)
{
	struct tabby_song plain;
	struct tabby_song_options so;
	FILE *f;
	unsigned char *d;
	long n;
	int e = -1;

	if (import(path, ruleset, &plain) != TABBY_SONG_OK)
		return -1;
	tabby_song_release(&plain);
	f = fopen(path, "rb");
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	d = malloc((size_t)n + 1);
	if (fread(d, 1, (size_t)n, f) == (size_t)n) {
		tabby_song_options_default(&so);
		so.ruleset = ruleset;
		so.allocator = &counting_allocator;
		e = tabby_song_import(d, (size_t)n, &so, song);
	}
	free(d);
	fclose(f);
	return e;
}

static void pool(int n, char **files)
{
	unsigned long tried = 0;
	int i, k;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			const char *const name = rules[k].name;
			struct tabby_song song;
			struct tabby_preview_options vo;
			struct tabby_player_options po;
			struct tabby_note note;
			struct tabby_song_cell cell;
			tabby_preview *v, *w;
			tabby_player *p;
			static float x[2 * 4096], y[2 * 4096];
			uint32_t id = 0, ids[16], s, count, found = 0;
			size_t with, before;
			int j;

			before = counted.live;
			if (counted_song(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			pool_options(&vo, rules[k].ruleset);
			CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK, "%s: create", name);
			/* nothing playing: silence, or nothing added */
			memset(x, 1, sizeof(x));
			memset(y, 1, sizeof(y));
			tabby_preview_render(v, x, 100, TABBY_PLAYER_S32_ADD);
			CHECK(!memcmp(x, y, sizeof(x)), "%s: an idle pool adds", name);
			tabby_preview_render(v, x, 100, TABBY_PLAYER_S32);
			CHECK(loudest(x, 200) == 0 && !memcmp(x + 200, y, 64), "%s: an idle pool's silence", name);

			/* a sample from elsewhere, with no song */
			memset(&cell, 0, sizeof(cell));
			cell.note = 61;
			note_of(&note, &cell, TABBY_LANE_AUTO);
			CHECK(tabby_preview_note_on(v, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "%s: no bank", name);
			note.bank = song.bank;
			count = tabby_song_bank_count(song.bank);
			for (s = 1; s <= count && !found; s++) {
				const struct tabby_song_sample *const smp = tabby_song_bank_sample(song.bank, s);

				/* at a few Hz the chord's lowest note has no rate left */
				if (smp && smp->c5speed && smp->c5speed < 1000)
					continue;
				note.cell.instrument = s <= 255 ? (uint16_t)s : 0;
				note.sample = s > 255 ? s : 0;
				CHECK(tabby_preview_note_on(v, &note, &id) == TABBY_PLAYER_OK, "%s, %s: sample %u", name, files[i], s);
				/* heard early enough for a tap an octave down, which 1.8 ends after a tick */
				if (id && pool_hear(v, 400) > 0.001f && pool_hear(v, 12000) > 0.001f && pool_hear(v, 9000) > 0.001f)
					found = s;
				tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
				CHECK(pool_hear(v, GONE) >= 0 && pool_hear(v, 100) == 0, "%s, %s: stopped", name, files[i]);
			}
			if (!found) {
				tabby_preview_destroy(v);
				tabby_song_release(&song);
				continue;
			}
			tried++;

			/* a chord: each key a lane, each id a note */
			for (j = 0; j < 3; j++) {
				note.cell.note = (uint16_t)(49 + 5 * j);
				tabby_preview_note_on(v, &note, &ids[j]);
				pool_hear(v, 321);
			}
			CHECK(ids[0] && ids[1] && ids[2] && ids[0] != ids[1] && ids[1] != ids[2], "%s: ids", name);
			tabby_preview_note_off(v, ids[1], TABBY_NOTE_STOP);
			tabby_preview_note_off(v, ids[2], TABBY_NOTE_STOP);
			pool_hear(v, GONE);
			CHECK(pool_hear(v, 1000) > 0, "%s, %s: one of a chord left", name, files[i]);
			tabby_preview_note_off(v, ids[0], TABBY_NOTE_FADE_OUT);
			pool_hear(v, GONE);
			CHECK(pool_hear(v, 1000) == 0, "%s, %s: a chord gone", name, files[i]);

			/* one lane: the old note ends */
			note.channel = 2;
			for (j = 0; j < 5; j++) {
				tabby_preview_note_on(v, &note, &ids[j]);
				pool_hear(v, j & 1 ? 0 : 700);
			}
			for (j = 0; j < 4; j++)
				tabby_preview_note_off(v, ids[j], TABBY_NOTE_STOP);
			CHECK(pool_hear(v, 1000) > 0, "%s, %s: the last of a lane", name, files[i]);
			tabby_preview_note_off(v, ids[4], TABBY_NOTE_STOP);
			pool_hear(v, GONE);
			CHECK(pool_hear(v, 1000) == 0, "%s, %s: a lane gone", name, files[i]);

			/* more keys than voices: all play, and all end */
			note.channel = TABBY_LANE_AUTO;
			for (j = 0; j < 40; j++) {
				note.cell.note = (uint16_t)(40 + j % 30);
				tabby_preview_note_on(v, &note, &ids[j % 16]);
				CHECK(ids[j % 16] != 0, "%s: key %d", name, j);
				if (j % 5 == 4)
					tabby_preview_note_off(v, ids[(j - 2) % 16], TABBY_NOTE_RELEASE);
				pool_hear(v, (size_t)(j % 4) * 77);
			}
			CHECK(pool_hear(v, 1000) > 0, "%s, %s: a full pool", name, files[i]);
			tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
			pool_hear(v, GONE);
			CHECK(pool_hear(v, 1000) == 0, "%s, %s: a full pool gone", name, files[i]);
			/* a key let go before the first frame is still heard */
			tabby_preview_note_on(v, &note, &id);
			tabby_preview_note_off(v, id, TABBY_NOTE_RELEASE);
			CHECK(pool_hear(v, 2000) > 0, "%s, %s: a quick tap", name, files[i]);
			tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
			pool_hear(v, GONE);

			/* with the song's next tick: the note as it plays now, that much later */
			options(&po, rules[k].ruleset);
			p = player_on(&song, &po);
			if (p) {
				const struct tabby_preview_options was = vo;
				size_t wait;

				vo.voices = 2;
				CHECK(tabby_preview_create(&w, &vo) == TABBY_PLAYER_OK, "%s: create", name);
				note.sample = found;
				note.cell.instrument = 0;
				note.cell.note = 61;
				note.bank = NULL;
				tabby_player_render(p, x, 1000, TABBY_PLAYER_FLOAT);
				tabby_preview_follow(w, p);
				wait = tabby_player_next_tick(p);
				tabby_preview_note_on(w, &note, &id);
				tabby_preview_render(w, x, 4096, TABBY_PLAYER_FLOAT);
				tabby_preview_destroy(w);
				CHECK(tabby_preview_create(&w, &vo) == TABBY_PLAYER_OK, "%s: create", name);
				tabby_preview_follow(w, p);
				note.start = TABBY_NOTE_NEXT_TICK;
				tabby_preview_note_on(w, &note, &id);
				if (wait)
					tabby_preview_render(w, y, wait, TABBY_PLAYER_FLOAT);
				CHECK(loudest(y, wait * 2) == 0, "%s, %s: early", name, files[i]);
				tabby_preview_render(w, y, 4096, TABBY_PLAYER_FLOAT);
				CHECK(!memcmp(x, y, sizeof(x)), "%s, %s: with the next tick, %lu frames on", name, files[i],
					(unsigned long)wait);
				note.start = TABBY_NOTE_NEXT_FRAME;

				/* what a pool can follow, and options */
				vo.channels = 1;
				CHECK(tabby_preview_set_options(w, &vo) == TABBY_PLAYER_OK, "%s: mono", name);
				CHECK(tabby_preview_follow(w, NULL) == TABBY_PLAYER_OK
					&& tabby_preview_follow(w, p) == TABBY_PLAYER_ERR_ARGUMENT, "%s: another channel count", name);
				vo.channels = 2;
				vo.rate = 32000;
				CHECK(tabby_preview_set_options(w, &vo) == TABBY_PLAYER_OK, "%s: rate", name);
				CHECK(tabby_preview_follow(w, p) == TABBY_PLAYER_ERR_ARGUMENT, "%s: another rate", name);
				pool_hear(w, 0);
				tabby_preview_render(w, x, 4096, TABBY_PLAYER_FLOAT);
				CHECK(loudest(x, 8192) == 0, "%s: a new rate stops the notes", name);
				vo.voices = 3;
				CHECK(tabby_preview_set_options(w, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "%s: voices", name);
				tabby_preview_destroy(w);
				vo = was;
				vo.ruleset = rules[(k + 1) % RULES].ruleset;
				CHECK(tabby_preview_create(&w, &vo) == TABBY_PLAYER_OK, "%s: create", name);
				CHECK(tabby_preview_follow(w, p) == TABBY_PLAYER_ERR_RULESET, "%s: another rule set", name);
				tabby_preview_destroy(w);
				tabby_player_destroy(p);
			}

			/* the host lets the assets go while they sound; the pool keeps them until
			 * the note is over and collect runs */
			note.bank = song.bank;
			note.instruments = NULL;
			with = counted.live;
			tabby_preview_note_on(v, &note, &id);
			note.sample = 0;
			note.cell.instrument = 1;
			note.bank = NULL;
			note.instruments = song.instruments;
			tabby_preview_note_on(v, &note, NULL);
			tabby_song_release(&song);
			CHECK(pool_hear(v, 3000) > 0, "%s, %s: a bank only the pool has", name, files[i]);
			tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
			pool_hear(v, GONE);
			tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
			tabby_preview_collect(v);
			CHECK(counted.live < with - 100, "%s, %s: collect freed nothing", name, files[i]);
			tabby_preview_destroy(v);
			CHECK(counted.live == before, "%s, %s: %lu bytes left", name, files[i], (unsigned long)(counted.live - before));
		}
	CHECK(tried > 0, "nothing tried");
	{
		struct tabby_preview_options vo;
		struct tabby_note note;
		tabby_preview *v = NULL;
		static float x[64];

		memset(&note, 0, sizeof(note));
		note.size = sizeof(note);
		note.cell.note = 61;
		pool_options(&vo, TABBY_SONG_RULES_IT);
		CHECK(tabby_preview_create(NULL, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "no out");
		vo.voices = 0;
		CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_ERR_ARGUMENT && !v, "no voices");
		vo.voices = 257;
		CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "too many voices");
		vo.voices = 1;
		vo.ruleset = 0;
		CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "no rule set");
		vo.ruleset = TABBY_SONG_RULES_IT;
		CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK, "one voice");
		CHECK(tabby_preview_note_on(NULL, &note, NULL) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_preview_note_on(v, NULL, NULL) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_preview_note_off(NULL, 0, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_preview_note_off(v, 0, 3) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_preview_note_off(v, 77, 0) == TABBY_PLAYER_OK
			&& tabby_preview_follow(NULL, NULL) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_preview_set_options(v, NULL) == TABBY_PLAYER_ERR_ARGUMENT
			&& !tabby_preview_render(v, NULL, 1, 0) && !tabby_preview_render(NULL, x, 1, 0)
			&& !tabby_preview_render(v, x, 1, 4), "a pool's arguments");
		note.channel = 1;
		CHECK(tabby_preview_note_on(v, &note, NULL) == TABBY_PLAYER_ERR_ARGUMENT, "a lane past the voices");
		vo.midi_events = 1;
		CHECK(tabby_preview_set_options(v, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "MIDI after create");
		tabby_preview_collect(NULL);
		tabby_preview_destroy(NULL);
		tabby_preview_destroy(v);
	}
	printf("     %lu songs\n", tried);
}

/* ------------------------------------------------------------------------ */
/* Live state (SPEC-edit 9) */

#define VOICES 320

static unsigned long levels;

/* A level against every frame it covers, where the voice runs straight to the
 * sample's end */
static void check_level(const struct tabby_player_voice *v, const struct tabby_song_sample *s, const char *what)
{
	const int chans = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	const int64_t frames = (llabs((long long)v->step) * 256 + 65535) >> 16;
	int64_t i, at;
	int c, peak = 0;

	if ((s->flags & (TABBY_SAMPLE_LOOP | TABBY_SAMPLE_SUSTAIN)) || frames * chans > 1024 || (v->flags & TABBY_VOICE_MUTED))
		return;
	for (i = 0; i < (frames ? frames : 1); i++) {
		at = (int64_t)v->position + (v->step < 0 ? -i : i);
		for (c = 0; c < chans && at >= 0 && at < s->length; c++) {
			const int64_t k = at * chans + c;
			const int a = abs((s->flags & TABBY_SAMPLE_16BIT) ? ((const int16_t *)s->data)[k]
				: ((const int8_t *)s->data)[k] * 256);

			peak = a > peak ? a : peak;
		}
	}
	CHECK(v->level == (int)((int64_t)peak * v->final_volume >> 15), "%s: level %d for a peak of %d at volume %d", what,
		v->level, peak, v->final_volume);
	levels++;
}

static void check_voices(const struct tabby_player_voice *v, int n, int lanes, const char *what)
{
	int i, k, back = 0;

	for (i = 0; i < n; i++, v++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(v->bank, v->sample);

		/* channels, in order, then background voices */
		CHECK(v->background >= back && (v->background || !i || v->channel > v[-1].channel), "%s: voice order", what);
		back = v->background;
		CHECK(v->channel >= 0 && v->channel < lanes && s && s->data, "%s: channel %d, sample %u", what, v->channel,
			(unsigned)v->sample);
		CHECK(!v->instrument == !v->instruments && (!v->instrument
			|| v->instrument <= tabby_song_instruments_count(v->instruments)), "%s: instrument %u", what,
			(unsigned)v->instrument);
		CHECK(v->note >= 1 && v->note <= 120 && v->volume >= 0 && v->volume <= 64 && v->final_volume >= 0
			&& v->final_volume <= 65535 && v->pan >= 0 && v->pan <= 256 && v->final_pan >= 0 && v->final_pan <= 256
			&& v->cutoff >= 0 && v->cutoff <= 127 && v->resonance >= 0 && v->resonance <= 127
			&& v->channel_volume >= 0 && v->channel_volume <= 64 && v->fade >= 0 && v->fade <= 65535,
			"%s: note %d vol %d final %d pan %d %d", what, v->note, v->volume, v->final_volume, v->pan, v->final_pan);
		CHECK(v->level >= 0 && v->level <= v->final_volume + 1, "%s: level %d over %d", what, v->level, v->final_volume);
		CHECK(!s || v->position <= s->length + 1, "%s: position %u of %u", what, (unsigned)v->position,
			(unsigned)(s ? s->length : 0));
		for (k = 0; k < 3; k++)
			CHECK(v->envelope[k] >= -1, "%s: envelope", what);
		if (s && s->data)
			check_level(v, s, what);
	}
}

static int look_at(const tabby_player *p, struct tabby_player_snapshot *s, struct tabby_player_voice *v, const char *what)
{
	struct tabby_player_position pos;
	int n;

	memset(s, 0x55, sizeof(*s));
	s->size = sizeof(*s);
	n = tabby_player_snapshot(p, s, v, VOICES);
	tabby_player_position(p, &pos);
	CHECK(n >= 0 && n == s->voices && s->peak_voices >= n && s->order == pos.order && s->row == pos.row
		&& s->frames == pos.frames && s->section_offset == pos.section_offset && s->global_volume >= 0
		&& s->global_volume <= 128 && s->pattern >= 0 && s->tick >= 0
		&& (s->mode == TABBY_PLAYER_ENDED) == tabby_player_ended(p), "%s: %d voices, peak %d, order %d row %d", what, n,
		s->peak_voices, s->order, s->row);
	check_voices(v, n, 64, what);
	return n;
}

static int near(int a, int b, int by)
{
	return a - b <= by && b - a <= by;
}

static void snapshot(int n, char **files)
{
	static struct tabby_player_voice v[VOICES];
	unsigned long shots = 0, voices = 0;
	struct tabby_player_snapshot s;
	struct script sc;
	int i, k;

	/* the modes, on the script songs: order, pattern and row, and what's queued */
#define SHOWS(m, o, pt, r, q, l) do { \
		look_at(sc.p, &s, v, name); \
		CHECK(s.mode == (m) && s.order == (o) && s.pattern == (pt) && s.row == (r) && s.next_order == (q) \
			&& s.order_locked == (l), "%s: mode %d order %d pattern %d row %d next %d locked %d", name, s.mode, s.order, \
			s.pattern, s.row, s.next_order, s.order_locked); \
	} while (0)
	for (k = 0; k < RULES; k++) {
		const char *const name = rules[k].name;

		script_open(&sc, rules[k].ruleset, 3, 0, NULL);
		SHOWS(TABBY_PLAYER_SONG, 0, 0, 0, -1, 0);
		ticks(&sc, 6);
		OK(tabby_player_set_next_order(sc.p, 2));
		SHOWS(TABBY_PLAYER_SONG, 1, 1, 1, 2, 0);
		CHECK(s.speed == 1 && s.tempo == 125 && s.global_volume == 128, "%s: speed %d tempo %d volume %d", name, s.speed,
			s.tempo, s.global_volume);
		OK(tabby_player_lock_order(sc.p, 1));
		OK(tabby_player_set_live(sc.p, TABBY_LIVE_SPEED, 1));
		OK(tabby_player_set_live(sc.p, TABBY_LIVE_TEMPO, 125));
		OK(tabby_player_set_live(sc.p, TABBY_LIVE_GLOBAL_VOLUME, 64));
		SHOWS(TABBY_PLAYER_SONG, 1, 1, 1, 2, 1);
		CHECK(s.global_volume == 64, "%s: volume %d", name, s.global_volume);
		OK(tabby_player_loop_pattern(sc.p, 9, 60, TABBY_SEEK_KEEP, 0));
		ticks(&sc, 2);
		SHOWS(TABBY_PLAYER_PATTERN, -1, 9, 61, -1, 1);
		ticks(&sc, 9);
		SHOWS(TABBY_PLAYER_ENDED, -1, 9, 63, -1, 1);
		OK(tabby_player_play_row(sc.p, 200, 7));
		ticks(&sc, 1);
		SHOWS(TABBY_PLAYER_IDLE, -1, 200, 7, -1, 1);
		OK(tabby_player_seek(sc.p, 2, 1, TABBY_SEEK_KEEP));
		ticks(&sc, 2);
		SHOWS(TABBY_PLAYER_SONG, 2, 2, 2, -1, 1);
		OK(tabby_player_stop(sc.p));
		SHOWS(TABBY_PLAYER_IDLE, 2, 2, 2, -1, 0);
		sc.rows[0] = 0;
		script_close(&sc, "snapshots", name, "");
	}
	/* the tick, and a struct from before its last fields */
	for (k = 0; k < RULES; k++) {
		script_open(&sc, rules[k].ruleset, 0, 0, NULL);
		tabby_player_loop_pattern(sc.p, 0, 0, TABBY_SEEK_RESET, -1);
		for (i = 0; i < 9; i++) {
			ticks(&sc, 1);
			look_at(sc.p, &s, v, rules[k].name);
			CHECK(s.row == i / 6 && s.tick == i % 6, "%s: tick %d gives %d.%d", rules[k].name, i, s.row, s.tick);
		}
		memset(&s, 0x55, sizeof(s));
		s.size = offsetof(struct tabby_player_snapshot, voices);
		CHECK(!tabby_player_snapshot(sc.p, &s, NULL, 0) && s.voices == 0x55555555 && s.row == 1, "%s: a shorter struct",
			rules[k].name);
		CHECK(tabby_player_snapshot(sc.p, NULL, NULL, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_snapshot(NULL, &s, NULL, 0) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_snapshot(sc.p, &s, NULL, 1) == TABBY_PLAYER_ERR_ARGUMENT
			&& tabby_player_snapshot(sc.p, &s, v, -1) == TABBY_PLAYER_ERR_ARGUMENT, "%s: arguments", rules[k].name);
		sc.rows[0] = 0;
		script_close(&sc, "ticks", rules[k].name, "");
	}
#undef SHOWS

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			const char *const name = rules[k].name;
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_preview_options vo;
			struct tabby_note note;
			struct tabby_song_cell cell;
			struct tabby_song_sample *smp;
			tabby_player *a, *b;
			tabby_preview *pool = NULL;
			uint32_t id = 0, j;
			unsigned long before;
			int count, channel;

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			po.loops = 1;
			a = player_on(&song, &po);
			b = player_on(&song, &po);
			pool_options(&vo, rules[k].ruleset);
			tabby_preview_create(&pool, &vo);
			before = counted.calls;
			/* asking changes nothing */
			for (j = 0; a && b && j < 120; j++) {
				if (!same_call(a, b, calls[1 + j % 4])) {
					CHECK(0, "%s, %s: a snapshot changes the song", name, files[i]);
					break;
				}
				voices += (unsigned long)look_at(b, &s, v, files[i]);
				CHECK(tabby_player_snapshot(b, &s, v, 1) == s.voices, "%s: one of the voices", name);
				shots++;
			}
			/* a note of known pitch and level, recorded and previewed: a sample with
			 * nothing but a value of 8192 */
			for (j = 1; j <= tabby_song_bank_count(song.bank) && !(tabby_song_bank_sample(song.bank, j)->length > 64
			    && tabby_song_bank_sample(song.bank, j)->data); j++)
				;
			for (channel = 0; channel < 63 && (tabby_song_sequence_channel(song.sequence, channel)->flags
			    & TABBY_CHANNEL_MUTED || tabby_song_sequence_channel(song.sequence, channel)->volume != 64); channel++)
				;
			if (a && b && j <= tabby_song_bank_count(song.bank) && channel < 63
			    && !no_pitch(tabby_song_bank_sample(song.bank, j), rules[k].ruleset)
			    && !below_table(&song, tabby_song_bank_sample(song.bank, j), rules[k].ruleset)) {
				const double hz = song.bank->samples[j - 1].c5speed;
				uint32_t f, points;
				int w;

				smp = &song.bank->samples[j - 1];
				points = smp->length * ((smp->flags & TABBY_SAMPLE_STEREO) ? 2 : 1);
				for (f = 0; f < points; f++)
					if (smp->flags & TABBY_SAMPLE_16BIT)
						((int16_t *)(uintptr_t)smp->data)[f] = 8192;
					else
						((int8_t *)(uintptr_t)smp->data)[f] = 32;
				smp->flags &= ~(TABBY_SAMPLE_PINGPONG | TABBY_SAMPLE_SUSTAIN | TABBY_SAMPLE_PAN);
				smp->vib_depth = 0;
				memset(&cell, 0, sizeof(cell));
				cell.note = 61;
				cell.type[0] = TABBY_CMD_IT_VOLUME;
				cell.param[0] = 64;
				note_of(&note, &cell, channel);
				note.sample = j;
				/* channel volumes as the song starts with them */
				tabby_player_seek(b, 0, 0, TABBY_SEEK_RESET);
				tabby_player_stop(b);
				tabby_player_set_live(b, TABBY_LIVE_GLOBAL_VOLUME, 128);
				CHECK(tabby_player_note_on(b, &note, &id) == TABBY_PLAYER_OK, "%s, %s: note", name, files[i]);
				CHECK(look_at(b, &s, v, files[i]) == 0, "%s, %s: a note before it starts", name, files[i]);
				tabby_preview_follow(pool, b);
				note.channel = 5;
				tabby_preview_note_on(pool, &note, NULL);
				tabby_player_render(b, (float[64]){ 0 }, 32, TABBY_PLAYER_FLOAT);
				tabby_preview_render(pool, (float[64]){ 0 }, 32, TABBY_PLAYER_FLOAT);
				count = look_at(b, &s, v, files[i]);
				CHECK(count == 1 && v[0].id == id && v[0].channel == channel, "%s, %s: %d voices", name, files[i], count);
				w = tabby_preview_snapshot(pool, v + 1, VOICES - 1);
				CHECK(w == 1 && v[1].channel == 5, "%s, %s: %d in the pool", name, files[i], w);
				check_voices(v + 1, w, (int)vo.voices, "pool");
				for (w = 0; w < 2; w++) {
					/* XM and MOD tunings are coarser than the C5 speed */
					const double step = hz * 65536.0 / RATE;
					const int xm = song.bank->format != TABBY_SONG_FORMAT_IT && song.bank->format != TABBY_SONG_FORMAT_S3M;
					const int quiet = smp->global_volume < 64;

					CHECK(v[w].sample == j && v[w].bank == song.bank && !v[w].instrument && v[w].note == 61
						&& v[w].volume == 64 && !(v[w].flags & (TABBY_VOICE_RELEASED | TABBY_VOICE_MUTED))
						&& v[w].envelope[0] == -1 && !v[w].background && v[w].channel_volume == 64
						&& v[w].fade == 65535, "%s, %s: sample %u note %d volume %d flags %x", name,
						files[i], (unsigned)v[w].sample, v[w].note, v[w].volume, (unsigned)v[w].flags);
					/* a step is a whole number, so a very slow sample's is one off at most */
					CHECK(near(v[w].step, (int)step, 1) || (xm || k == 0 ? v[w].step > step * 0.96 && v[w].step < step * 1.04
						: v[w].step > step * 0.99 && v[w].step < step * 1.01), "%s, %s: step %d for %.0f", name, files[i],
						(int)v[w].step, step);
					/* a preview has the volume the song starts with */
					const int gvol = tabby_song_sequence_settings(song.sequence)->global_volume;
					const int full = w ? 65535 * (gvol < 128 ? gvol : 128) / 128 : 65535;

					CHECK(quiet || near(v[w].final_volume, full, 800), "%s, %s: final volume %d", name, files[i],
						v[w].final_volume);
					CHECK(near(v[w].level, v[w].final_volume / 4, 2), "%s, %s: level %d of %d", name, files[i],
						v[w].level, v[w].final_volume);
				}
				tabby_player_mute(b, channel, 1);
				tabby_player_render(b, (float[64]){ 0 }, 1, TABBY_PLAYER_FLOAT);
				look_at(b, &s, v, files[i]);
				CHECK((v[0].flags & TABBY_VOICE_MUTED) && !v[0].level, "%s, %s: a muted voice", name, files[i]);
			}
			CHECK(counted.calls == before, "%s, %s: a snapshot allocates", name, files[i]);
			tabby_preview_destroy(pool);
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_song_release(&song);
		}
	CHECK(voices > 0 && levels > 0, "no voices");
	printf("     %lu snapshots, %lu voices, %lu levels\n", shots, voices, levels);
}

/* The first sample that starts with a sound and plays for a while, or 0. A loop of a few
 * frames ends at higher notes, and a sample with a very low rate at once. */
static uint32_t audible(const tabby_song_bank *bank)
{
	uint32_t i, k;

	for (i = 1; i <= tabby_song_bank_count(bank); i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(bank, i);

		if (!s || !s->data || !s->volume || s->c5speed < 1000 || s->c5speed > 1000000
		    || (s->flags & TABBY_SAMPLE_LOOP && s->loop_end - s->loop_start < 4)
		    || (s->length <= 256 && !(s->flags & (TABBY_SAMPLE_LOOP | TABBY_SAMPLE_SUSTAIN))))
			continue;
		for (k = 0; k < s->length && k < 64; k++)
			if (s->flags & TABBY_SAMPLE_16BIT ? ((const int16_t *)s->data)[k] : ((const int8_t *)s->data)[k])
				return i;
	}
	return 0;
}

/* The song goes on after a rebind to an equal bank, a number without a note
 * included */
static void format_rebind(const char *file, int k, const struct tabby_song_cell *cell)
{
	static float x[2 * 4096], y[2 * 4096];
	const int r = rules[k].ruleset;
	struct tabby_song song, still, other;
	struct tabby_player_options po;
	struct tabby_song_cell number = *cell;
	tabby_player *p = NULL, *q = NULL;
	int i, same = 1;

	number.note = 0;
	options(&po, r);
	if (import(file, r, &song) != TABBY_SONG_OK || import(file, r, &still) != TABBY_SONG_OK
	    || import(file, r, &other) != TABBY_SONG_OK || only_cells(&song, cell, 0, &number, 3) != TABBY_SONG_OK
	    || only_cells(&still, cell, 0, &number, 3) != TABBY_SONG_OK || (p = player_on(&song, &po)) == NULL
	    || (q = player_on(&still, &po)) == NULL) {
		CHECK(0, "%s, %s: rebind", rules[k].name, file);
	} else {
		for (i = 0; i < 20; i++) {
			const size_t got = tabby_player_render(p, x, 4096, TABBY_PLAYER_FLOAT);

			if (tabby_player_render(q, y, 4096, TABBY_PLAYER_FLOAT) != got || memcmp(x, y, got * 8))
				same = 0;
			if (i == 0) {
				tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
				CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "%s: rebind", file);
			}
		}
		CHECK(same, "%s, %s: a rebind to an equal bank changes the song", rules[k].name, file);
	}
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
	tabby_song_release(&still);
	tabby_song_release(&other);
}

/* A sample number the song doesn't have silences the channel. A note played by
 * hand can name one under the IT rules only, and plays nothing. */
static void format_past_count(const char *file, int k, const struct tabby_song_cell *cell)
{
	static struct tabby_player_voice v[VOICES];
	static float x[2 * 512];
	const int r = rules[k].ruleset;
	struct tabby_song song;
	struct tabby_player_options po;
	struct tabby_player_position pos;
	struct tabby_player_snapshot s;
	struct tabby_song_cell past = *cell;
	struct tabby_note note;
	tabby_player *p = NULL;
	uint32_t id = 7;
	int e;

	options(&po, r);
	if (import(file, r, &song) != TABBY_SONG_OK)
		return;
	past.instrument = (uint16_t)(tabby_song_bank_count(song.bank) + 1);
	/* a song at speed 0 never gets to row 2 */
	if (past.instrument <= 235 && song.sequence->settings.speed
	    && !(tabby_song_sequence_settings(song.sequence)->flags & TABBY_SONG_INSTRUMENTS)
	    && only_cells(&song, cell, 0, &past, 2) == TABBY_SONG_OK
	    && (p = player_on(&song, &po)) != NULL) {
		do {
			tabby_player_render(p, x, 512, TABBY_PLAYER_FLOAT);
			tabby_player_position(p, &pos);
		} while (!tabby_player_ended(p) && (pos.row < 2 || (pos.row == 2 && !pos.tick)));
		e = look_at(p, &s, v, file);
		CHECK(e == 0, "%s, %s: sample %d of %u leaves %d voices", rules[k].name, file, past.instrument,
			(unsigned)tabby_song_bank_count(song.bank), e);
		note_of(&note, cell, 0);
		note.cell.instrument = 0;
		note.sample = past.instrument;
		e = tabby_player_note_on(p, &note, &id);
		CHECK(e == (r == TABBY_SONG_RULES_IT ? TABBY_PLAYER_OK : TABBY_PLAYER_ERR_ARGUMENT) && id == 0,
			"%s, %s: a note on sample %d gives %d, id %u", rules[k].name, file, past.instrument, e, (unsigned)id);
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* A tracker key sounds at full channel volume, at center or the sample's pan. The
 * BASS rules ignore the flag. */
static void format_key(const char *file, int k, const struct tabby_song_cell *cell)
{
	static struct tabby_player_voice v[VOICES];
	static float x[2 * 1024], y[2 * 1024];
	const int r = rules[k].ruleset;
	struct tabby_song song;
	struct tabby_player_options po;
	struct tabby_player_snapshot s;
	struct tabby_note note;
	tabby_player *p = NULL, *q = NULL;
	uint32_t id = 0, other = 0;
	int n;

	options(&po, r);
	if (import(file, r, &song) != TABBY_SONG_OK)
		return;
	if (only_cell(&song, cell, 0) == TABBY_SONG_OK && (p = player_on(&song, &po)) != NULL
	    && (q = player_on(&song, &po)) != NULL) {
		const struct tabby_song_sample *smp = tabby_song_bank_sample(song.bank, cell->instrument);
		const int pan = smp->flags & TABBY_SAMPLE_PAN ? (int)smp->pan : 128;

		tabby_player_render(p, x, 1000, TABBY_PLAYER_FLOAT);
		tabby_player_render(q, y, 1000, TABBY_PLAYER_FLOAT);
		note_of(&note, cell, 0);
		CHECK(tabby_player_note_on(q, &note, &other) == TABBY_PLAYER_OK, "%s: note", file);
		note.flags = TABBY_NOTE_TRACKER_KEY;
		CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id, "%s, %s: a key", rules[k].name, file);
		tabby_player_render(p, x, 1024, TABBY_PLAYER_FLOAT);
		tabby_player_render(q, y, 1024, TABBY_PLAYER_FLOAT);
		if (r == TABBY_SONG_RULES_IT) {
			n = look_at(p, &s, v, file);
			CHECK(loudest(x, 2048) > 0 && n == 1 && v[0].id == id && v[0].sample == cell->instrument
				&& v[0].channel_volume == 64 && v[0].pan == pan, "%s: a key gives %d voices, volume %d pan %d for %d", file,
				n, v[0].channel_volume, v[0].pan, pan);
		} else {
			CHECK(id == other && !memcmp(x, y, sizeof(x)), "%s, %s: the key isn't the note", rules[k].name, file);
		}
	}
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
}

/* A muted channel stays silent over a seek, and is heard again without the mute,
 * with both kinds of mute */
static void format_mute(const char *file, int k, const struct tabby_song_cell *cell)
{
	const char *const name = rules[k].name;
	int kind;

	for (kind = 0; kind < 2; kind++) {
		struct tabby_song song;
		struct tabby_player_options po;
		tabby_player *p = NULL;
		int on;

		options(&po, rules[k].ruleset);
		po.tracker_mute = kind;
		if (import(file, rules[k].ruleset, &song) != TABBY_SONG_OK)
			return;
		if (only_cell(&song, cell, 0) == TABBY_SONG_OK && (p = player_on(&song, &po)) != NULL)
			for (on = 1; on >= 0; on--) {
				OK(tabby_player_mute(p, 0, on));
				OK(tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET));
				CHECK((hear(p, 2048) > 0) == !on, "%s, %s: mute %d of kind %d", name, file, on, kind);
			}
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* One note, put into a song that's playing with an edit and into a preview.
 * Both are heard, and both snapshots name the sample. */
static void formats(int n, char **files)
{
	enum { FORMATS = 9 };
	static const int want[] = { TABBY_SONG_FORMAT_669, TABBY_SONG_FORMAT_MTM, TABBY_SONG_FORMAT_STM,
		TABBY_SONG_FORMAT_OKT, TABBY_SONG_FORMAT_ULT, TABBY_SONG_FORMAT_FAR, TABBY_SONG_FORMAT_MDL,
		TABBY_SONG_FORMAT_PSM, TABBY_SONG_FORMAT_PSM16 };
	static struct tabby_player_voice v[VOICES];
	int songs[FORMATS][RULES] = { { 0 } }, i, k, f;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			const int r = rules[k].ruleset;
			const char *const name = rules[k].name;
			struct tabby_song song;
			struct tabby_song_cell cell;
			struct tabby_player_options po;
			struct tabby_preview_options vo;
			struct tabby_player_snapshot s;
			struct tabby_note note;
			tabby_player *p = NULL;
			tabby_preview *pool = NULL;
			uint32_t id = 0;
			int got;

			if (import(files[i], r, &song) != TABBY_SONG_OK)
				continue;
			for (f = 0; f < FORMATS && song.sequence->profile.format != want[f]; f++)
				;
			memset(&cell, 0, sizeof(cell));
			cell.note = 61;
			cell.instrument = (uint16_t)audible(song.bank);
			/* a song at no volume, or with a first tick longer than format_key()'s blocks */
			if (!tabby_song_sequence_settings(song.sequence)->mixing_volume || tabby_song_sequence_settings(song.sequence)->tempo < 64)
				cell.instrument = 0;
			if (tabby_song_sequence_settings(song.sequence)->flags & TABBY_SONG_INSTRUMENTS) {
				/* an instrument that plays the sample with its own number */
				const struct tabby_song_instrument *in = tabby_song_instruments_get(song.instruments, cell.instrument);

				if (!in || in->sample_map[60] != cell.instrument)
					cell.instrument = 0;
			}
			options(&po, r);
			po.loops = -1;
			pool_options(&vo, r);
			if (f < FORMATS && cell.instrument && !(tabby_song_sequence_channel(song.sequence, 0)->flags & TABBY_CHANNEL_MUTED)
			    && (p = player_on(&song, &po)) != NULL) {
				static float x[2 * 4096];

				/* an empty song ends here, and the seek starts it again */
				tabby_player_render(p, x, 4096, TABBY_PLAYER_FLOAT);
				CHECK(only_cell(&song, &cell, 0) == TABBY_SONG_OK, "%s: edit", files[i]);
				OK(tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET));
				CHECK(hear(p, 128) > 0, "%s, %s: the edited song is silent", name, files[i]);
				got = look_at(p, &s, v, files[i]);
				CHECK(got == 1 && v[0].channel == 0 && v[0].sample == cell.instrument && v[0].bank == song.bank
					&& v[0].note == 61, "%s, %s: %d voices, sample %u note %d", name, files[i], got,
					(unsigned)v[0].sample, v[0].note);
				tabby_player_stop(p);
				hear(p, 4096);
				OK(tabby_preview_create(&pool, &vo));
				OK(tabby_preview_follow(pool, p));
				note_of(&note, &cell, TABBY_LANE_AUTO);
				OK(tabby_preview_note_on(pool, &note, &id));
				CHECK(id && pool_hear(pool, 128) > 0, "%s, %s: the preview is silent", name, files[i]);
				got = tabby_preview_snapshot(pool, v, VOICES);
				CHECK(got == 1 && v[0].id == id && v[0].sample == cell.instrument, "%s, %s: %d previews", name,
					files[i], got);
				format_rebind(files[i], k, &cell);
				format_past_count(files[i], k, &cell);
				format_key(files[i], k, &cell);
				format_mute(files[i], k, &cell);
				songs[f][k]++;
			}
			tabby_preview_destroy(pool);
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	for (f = 0; f < FORMATS; f++)
		for (k = 0; k < (want[f] == TABBY_SONG_FORMAT_MTM ? RULES : 1); k++)
			CHECK(songs[f][k] > 0, "%s: no song in format %d", rules[k].name, want[f]);
	printf("    ");
	for (f = 0; f < FORMATS; f++)
		printf(" %d", songs[f][0]);
	printf(" songs under the IT rules, %d and %d MTM under BASS's\n", songs[1][1], songs[1][2]);
}

static void played(int n, char **files)
{
	static struct tabby_player_voice v[VOICES];
	unsigned long marks = 0;
	int i, k, what;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			const char *const name = rules[k].name;
			struct tabby_song song, other;
			struct tabby_player_options po;
			struct tabby_note note;
			struct tabby_song_cell cell;
			tabby_player *p;
			uint8_t seen[2][40], bits[2][40], none[40] = { 0 };
			uint32_t id = 0, count;
			int j, m, c;

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			options(&po, rules[k].ruleset);
			po.loops = 1;
			po.playthrough = 1;
			p = player_on(&song, &po);
			count = tabby_song_bank_count(song.bank);
			if (!p || count > 300 || tabby_song_instruments_count(song.instruments) > 300) {
				tabby_player_destroy(p);
				tabby_song_release(&song);
				continue;
			}
			memset(seen, 0, sizeof(seen));
			for (what = 0; what < 2; what++) {
				CHECK(tabby_player_played(p, what, bits[what], 40, 0) == TABBY_PLAYER_OK && !memcmp(bits[what], none, 40),
					"%s, %s: played before the start", name, files[i]);
			}
			/* everything a snapshot shows has been played */
			for (j = 0; j < 400; j++) {
				struct tabby_player_snapshot s;

				if (tabby_player_render(p, (float[2 * 512]){ 0 }, 512, TABBY_PLAYER_FLOAT) < 512)
					break;
				s.size = sizeof(s);
				m = tabby_player_snapshot(p, &s, v, VOICES);
				for (c = 0; c < m; c++) {
					seen[0][(v[c].sample - 1) >> 3] |= (uint8_t)(1u << ((v[c].sample - 1) & 7));
					if (v[c].instrument)
						seen[1][(v[c].instrument - 1) >> 3] |= (uint8_t)(1u << ((v[c].instrument - 1) & 7));
				}
			}
			for (what = 0; what < 2; what++) {
				tabby_player_played(p, what, bits[what], 40, 1);
				for (j = 0; j < 40; j++) {
					CHECK(!(seen[what][j] & ~bits[what][j]), "%s, %s: %s %d sounded and wasn't played", name, files[i],
						what ? "instrument" : "sample", j * 8 + 1);
					marks += bits[what][j] != 0;
				}
				tabby_player_played(p, what, bits[what], 40, 0);
				CHECK(!memcmp(bits[what], none, 40), "%s, %s: cleared", name, files[i]);
			}
			/* a play-through seek counts what sounds where it lands, and no more */
			if (tabby_player_seek(p, 0, 9, TABBY_SEEK_PLAYTHROUGH) >= 0) {
				struct tabby_player_snapshot s;

				s.size = sizeof(s);
				m = tabby_player_snapshot(p, &s, v, VOICES);
				memset(seen[0], 0, 40);
				for (c = 0; c < m; c++)
					seen[0][(v[c].sample - 1) >> 3] |= (uint8_t)(1u << ((v[c].sample - 1) & 7));
				tabby_player_played(p, TABBY_PLAYED_SAMPLES, bits[0], 40, 1);
				CHECK(!memcmp(bits[0], seen[0], 40), "%s, %s: after a play-through seek", name, files[i]);
			}
			/* a recorded note counts */
			tabby_player_stop(p);
			tabby_player_played(p, TABBY_PLAYED_SAMPLES, NULL, 0, 1);
			memset(&cell, 0, sizeof(cell));
			cell.note = 61;
			note_of(&note, &cell, 0);
			note.sample = count;
			/* a sample with no frames, or one with an empty loop, starts nothing */
			if (count && tabby_song_bank_sample(song.bank, count)->data
			    && tabby_song_bank_sample(song.bank, count)->length > 1 && tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id) {
				tabby_player_render(p, (float[64]){ 0 }, 32, TABBY_PLAYER_FLOAT);
				tabby_player_played(p, TABBY_PLAYED_SAMPLES, bits[0], 40, 0);
				memset(seen[0], 0, 40);
				seen[0][(count - 1) >> 3] = (uint8_t)(1u << ((count - 1) & 7));
				CHECK(!memcmp(bits[0], seen[0], 40), "%s, %s: a recorded note", name, files[i]);
				CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "rebind");
				tabby_player_played(p, TABBY_PLAYED_SAMPLES, bits[1], 40, 0);
				CHECK(!memcmp(bits[0], bits[1], 40), "%s, %s: after a rebind", name, files[i]);
				/* the number stays while another song's bank has it */
				if (import(files[(i + 1) % n], rules[k].ruleset, &other) == TABBY_SONG_OK) {
					const uint32_t now = tabby_song_bank_count(other.bank);

					tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
					if (other.instruments && other.bank && tabby_player_rebind(p) == TABBY_PLAYER_OK) {
						tabby_player_played(p, TABBY_PLAYED_SAMPLES, bits[1], 40, 0);
						CHECK(!memcmp(now >= count ? bits[0] : none, bits[1], 40), "%s, %s: another bank", name, files[i]);
						tabby_song_sequence_bind(song.sequence, song.instruments, song.bank);
						CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "rebind");
						tabby_player_played(p, TABBY_PLAYED_SAMPLES, bits[1], 40, 0);
						CHECK(!memcmp(now >= count ? bits[0] : none, bits[1], 40), "%s, %s: and back", name, files[i]);
					}
					tabby_song_release(&other);
				}
			}
			CHECK(tabby_player_played(NULL, 0, bits[0], 40, 0) == TABBY_PLAYER_ERR_ARGUMENT
				&& tabby_player_played(p, 2, bits[0], 40, 0) == TABBY_PLAYER_ERR_ARGUMENT
				&& tabby_player_played(p, 0, NULL, 1, 0) == TABBY_PLAYER_ERR_ARGUMENT, "%s: arguments", name);
			tabby_player_destroy(p);
			tabby_song_release(&song);
		}
	CHECK(marks > 0, "nothing played");
	printf("     %lu bytes of marks\n", marks);
}

static void oom(int n, char **files)
{
	unsigned long failed = 0;
	int k;

	(void)n;
	(void)files;
	for (k = 0; k < 2 * RULES; k++) {
		struct tabby_preview_options vo;
		tabby_preview *v = NULL;
		unsigned long at;

		pool_options(&vo, rules[k % RULES].ruleset);
		vo.midi_events = k >= RULES;
		for (at = 1; at < 100; at++) {
			int e;

			counted.calls = 0;
			counted.fail_at = at;
			e = tabby_preview_create(&v, &vo);
			counted.fail_at = 0;
			if (e == TABBY_PLAYER_OK)
				break;
			failed++;
			CHECK(e == TABBY_PLAYER_ERR_NOMEM && !v && !counted.live, "%s: allocation %lu", rules[k % RULES].name, at);
		}
		/* a new rate that doesn't fit changes nothing */
		vo.rate = 96000;
		counted.calls = 0;
		counted.fail_at = 1;
		if (tabby_preview_set_options(v, &vo) != TABBY_PLAYER_OK) {
			static float x[2 * 512];

			CHECK(tabby_preview_render(v, x, 512, TABBY_PLAYER_FLOAT) == 512, "%s: after a failed rate", rules[k % RULES].name);
			failed++;
		}
		counted.fail_at = 0;
		CHECK(tabby_preview_set_options(v, &vo) == TABBY_PLAYER_OK, "%s: the rate again", rules[k % RULES].name);
		tabby_preview_destroy(v);
	}
	printf("     %lu allocations failed in turn\n", failed);
}

/* Random notes from two songs at once, through one pool that follows one of
 * them, the other, or none, with players and songs that go away */
static void pool_fuzz(int n, char **files)
{
	unsigned long made = 0;
	int i, k, j;

	for (k = 0; k < RULES; k++) {
		struct tabby_preview_options vo;
		tabby_event_ring *ring = NULL;
		tabby_preview *v;

		tabby_event_ring_create(&ring, 64, NULL);
		pool_options(&vo, rules[k].ruleset);
		vo.events = ring;
		vo.midi_events = 1;
		CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK, "%s: create", rules[k].name);
		for (i = 0; i < n; i++) {
			static int32_t buf[2 * 4096];
			struct tabby_song song[2];
			struct tabby_player_options po;
			tabby_player *p[2] = { NULL, NULL };
			uint32_t ids[8] = { 0 };
			int m;

			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			for (m = 0; m < 2; m++) {
				po.tracker_compat = ((i >> 1) ^ m) & 1;
				if (counted_song(files[(i + m * 37) % n], rules[k].ruleset, &song[m]) == TABBY_SONG_OK)
					p[m] = player_on(&song[m], &po);
				else
					memset(&song[m], 0, sizeof(song[m]));
			}
			for (j = 0; j < 200; j++, made++) {
				m = (int)(draw() & 1);
				switch (draw() % 24) {
				case 0: tabby_preview_follow(v, p[m]); break;
				case 1: tabby_preview_follow(v, NULL); break;
				case 2: tabby_preview_collect(v); break;
				case 3:
					vo.channels = 1 + (int)(draw() & 1);
					vo.rate = draw() & 1 ? RATE : 22050;
					vo.interpolation = (int)(draw() % 5);
					vo.ramping = draw() & 1;
					tabby_preview_set_options(v, &vo);
					break;
				case 4:
					if (p[m] && draw() % 4 == 0) {
						tabby_player_destroy(p[m]);
						p[m] = NULL;
					}
					break;
				case 5: if (p[m]) random_call(p[m], &song[m], ids); break;
				default:
					if (song[m].bank)
						random_preview(v, &song[m], ids, (int)vo.voices);
					break;
				}
				if (draw() % 3) {
					const size_t c = 1 + draw() % (draw() % 4 ? 700 : 4096);

					tabby_preview_render(v, buf, c, (int)(draw() % 4));
				}
			}
			for (m = 0; m < 2; m++) {
				tabby_player_destroy(p[m]);
				tabby_song_release(&song[m]);
			}
		}
		tabby_preview_destroy(v);
		tabby_event_ring_destroy(ring);
	}
	printf("     %lu calls\n", made);
}

#ifdef RT_THREADS
struct shared {
	pthread_mutex_t lock;
	pthread_mutex_t next;      /* held by the thread that gets the lock next */
	int turns;
	tabby_player *p;
	tabby_preview *v;
	struct tabby_player_options po;
	struct tabby_preview_options vo;
	int stop;
	unsigned long frames;
};

/* A thread that gives the lock back can have it again before one that waits for it wakes up.
 * With turns, the one that waits goes first. */
static void take(void *user)
{
	struct shared *s = user;

	if (s->turns)
		pthread_mutex_lock(&s->next);
	pthread_mutex_lock(&s->lock);
	if (s->turns)
		pthread_mutex_unlock(&s->next);
}

static void give(void *user)
{
	pthread_mutex_unlock(&((struct shared *)user)->lock);
}

/* What a host's screen refresh reads */
static void look(struct shared *s)
{
	struct tabby_player_snapshot shot;
	struct tabby_player_voice voices[16];
	uint8_t bits[8];

	shot.size = sizeof(shot);
	if (s->p) {
		CHECK(tabby_player_snapshot(s->p, &shot, voices, 16) >= 0, "a snapshot");
		tabby_player_played(s->p, TABBY_PLAYED_SAMPLES, bits, sizeof(bits), 1);
	}
	CHECK(tabby_preview_snapshot(s->v, voices, 16) >= 0, "a pool's snapshot");
}

/* What a host's audio callback does, on a device whose rate changes now and then */
static void *callback(void *arg)
{
	static const unsigned device[] = { 48000, 8000, 96000, 44100 };
	struct shared *s = arg;
	int32_t mix[2 * 512];
	int stop = 0;

	while (!stop) {
		memset(mix, 0, sizeof(mix));
		take(s);
		if (s->frames % (512 * 7) == 0) {
			s->po.rate = s->vo.rate = device[s->frames / (512 * 7) % 4];
			CHECK(!s->p || tabby_player_set_options(s->p, &s->po) == TABBY_PLAYER_OK, "the device's rate");
			CHECK(tabby_preview_set_options(s->v, &s->vo) == TABBY_PLAYER_OK, "a pool at the device's rate");
		}
		if (s->p)
			tabby_player_render(s->p, mix, 512, TABBY_PLAYER_S32_ADD);
		tabby_preview_render(s->v, mix, 512, TABBY_PLAYER_S32_ADD);
		s->frames += 512;
		stop = s->stop;
		give(s);
	}
	return NULL;
}

/* The player's calls that random_call() doesn't make */
static void other_call(tabby_player *p)
{
	static uint8_t state[1 << 18];
	static size_t size;
	static const tabby_player *whose;
	struct tabby_player_position pos;
	int count;

	switch (draw() % 9) {
	case 0: tabby_player_mute(p, (int)(draw() % 64), draw() & 1); break;
	case 1: tabby_player_solo(p, (int)(draw() % 64), draw() & 1); break;
	case 2: tabby_player_position(p, &pos); break;
	case 3: tabby_player_ended(p); break;
	case 4: tabby_player_duration(p); break;
	case 5: tabby_player_orders(p, &count); break;
	case 6: tabby_player_bytes(p); break;
	case 7: CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "a rebind"); break;
	default:
		if (whose == p && size && size <= sizeof(state) && draw() % 2) {
			tabby_player_load_state(p, state, size);
		} else {
			size = tabby_player_save_state(p, state, sizeof(state));
			whose = p;
		}
		break;
	}
}

static void beside_renders(int n, char **files, int turns)
{
	unsigned long made = 0, frames = 0;
	int i, k, j;

	for (i = 0; i < n; i++)
		for (k = 0; k < RULES; k++) {
			struct tabby_song song;
			struct tabby_player_options po;
			struct tabby_preview_options vo;
			struct shared s;
			pthread_t t;
			uint32_t ids[8] = { 0 }, played[8] = { 0 };

			if (import(files[i], rules[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			memset(&s, 0, sizeof(s));
			options(&po, rules[k].ruleset);
			po.playthrough = 0;
			po.loops = -1;
			pool_options(&vo, rules[k].ruleset);
			po.max_rate = vo.max_rate = 96000;
			s.po = po;
			s.vo = vo;
			s.p = player_on(&song, &po);
			if (!s.p || tabby_preview_create(&s.v, &vo) != TABBY_PLAYER_OK) {
				tabby_player_destroy(s.p);
				tabby_song_release(&song);
				continue;
			}
			s.turns = turns;
			pthread_mutex_init(&s.lock, NULL);
			pthread_mutex_init(&s.next, NULL);
			pthread_create(&t, NULL, callback, &s);
			for (j = 0; j < 400; j++, made++) {
				tabby_edit *e;

				take(&s);
				if (j == 20)
					tabby_preview_follow(s.v, s.p);
				if (j > 20 && j < 350 && draw() % 8 == 0)
					tabby_preview_follow(s.v, draw() % 2 ? s.p : NULL);
				if (j == 350) {
					tabby_player_destroy(s.p);
					s.p = NULL;
				}
				if (s.p && draw() % 2) {
					if (draw() % 4)
						random_call(s.p, &song, played);
					else
						other_call(s.p);
				} else
					random_preview(s.v, &song, ids, (int)vo.voices);
				look(&s);
				give(&s);
				tabby_preview_collect(s.v);
				/* another player of the song comes and goes without the lock */
				if (j == 200)
					tabby_player_destroy(player_on(&song, &po));
				if (draw() % 8 == 0 && tabby_edit_begin(&e, song.sequence) == TABBY_SONG_OK) {
					struct tabby_song_cell *c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_IT);

					if (c)
						random_cell(&c[draw() % 4], &song, 1);
					tabby_edit_apply(e, take, give, &s);
				}
			}
			take(&s);
			s.stop = 1;
			give(&s);
			pthread_join(t, NULL);
			frames += s.frames;
			tabby_preview_destroy(s.v);
			tabby_player_destroy(s.p);
			pthread_mutex_destroy(&s.lock);
			pthread_mutex_destroy(&s.next);
			tabby_song_release(&song);
		}
	printf("     %lu calls beside %lu frames\n", made, frames);
}

static void threads(int n, char **files)
{
	beside_renders(n, files, 0);
}

static void turns(int n, char **files)
{
	beside_renders(n, files, 1);
}
#endif

/* ------------------------------------------------------------------------ */

static double cpu(void)
{
	return (double)clock() / CLOCKS_PER_SEC;
}

/* Memory at 32000 Hz, and the time of a pool's render calls beside a player's */
static void bench(int n, char **files)
{
	static const uint32_t sizes[] = { 8, 16, 32 };
	static int32_t buf[2 * 1024];
	static struct tabby_player_voice shown[32];
	int k, i, j;

	for (k = 0; k < RULES; k++)
		for (i = 0; i < 4; i++) {
			struct tabby_preview_options vo;
			tabby_preview *v;
			const size_t before = counted.live;

			pool_options(&vo, rules[k].ruleset);
			vo.rate = 32000;
			vo.voices = sizes[i % 3];
			vo.midi_events = i == 3;
			tabby_preview_create(&v, &vo);
			printf("     %-6s %2u voices%s: %lu bytes\n", rules[k].name, (unsigned)vo.voices, i == 3 ? " and MIDI" : "",
				(unsigned long)(counted.live - before));
			tabby_preview_destroy(v);
		}
	for (k = 0; n && k < RULES; k++) {
		struct tabby_song song;
		struct tabby_player_options po;
		struct tabby_preview_options vo;
		struct tabby_note note;
		struct tabby_song_cell cell;
		tabby_player *p;
		tabby_preview *v;
		double t, song_time, idle;

		if (import(files[0], rules[k].ruleset, &song) != TABBY_SONG_OK)
			continue;
		/* a sample that never ends */
		song.bank->samples[0].flags |= TABBY_SAMPLE_LOOP;
		song.bank->samples[0].loop_start = 0;
		song.bank->samples[0].loop_end = song.bank->samples[0].length;
		options(&po, rules[k].ruleset);
		po.loops = -1;
		pool_options(&vo, rules[k].ruleset);
		vo.voices = 32;
		p = player_on(&song, &po);
		tabby_preview_create(&v, &vo);
		tabby_preview_follow(v, p);
		t = cpu();
		for (j = 0; j < 20000; j++)
			tabby_player_render(p, buf, 512, TABBY_PLAYER_S32_ADD);
		song_time = (cpu() - t) / 20000;
		t = cpu();
		for (j = 0; j < 50000000; j++)
			tabby_preview_render(v, buf, 512, TABBY_PLAYER_S32_ADD);
		idle = (cpu() - t) / 50000000;
		printf("     %-6s a 512-frame call: song %.0f ns, unused pool %.2f ns", rules[k].name, song_time * 1e9, idle * 1e9);
		memset(&cell, 0, sizeof(cell));
		cell.note = 61;
		note_of(&note, &cell, TABBY_LANE_AUTO);
		note.sample = 1;
		for (i = 1; i <= 16; i *= 4) {
			tabby_preview_note_off(v, 0, TABBY_NOTE_STOP);
			for (j = 0; j < 40; j++)
				tabby_preview_render(v, buf, 512, TABBY_PLAYER_S32_ADD);
			for (j = 0; j < i; j++) {
				note.cell.note = (uint16_t)(49 + j);
				tabby_preview_note_on(v, &note, NULL);
				tabby_preview_render(v, buf, 97, TABBY_PLAYER_S32_ADD);
			}
			t = cpu();
			for (j = 0; j < 5000; j++)
				tabby_preview_render(v, buf, 512, TABBY_PLAYER_S32_ADD);
			printf(", %d notes %.0f ns", i, (cpu() - t) / 5000 * 1e9);
		}
		t = cpu();
		for (j = 0; j < 20000; j++)
			tabby_preview_snapshot(v, shown, 32);
		printf(", their snapshot %.0f ns\n", (cpu() - t) / 20000 * 1e9);
		tabby_preview_destroy(v);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* ------------------------------------------------------------------------ */
/* How often playback has started over */

/* A song of tests/player/restarts, played from an order or with a pattern that loops, and an
 * order it goes to later. The seconds at which the count goes up were measured on the original
 * engine, up to at most 1.5 ms. */
#define RESTARTS_RATE 48000
#define RESTARTS_STEP 48

struct restarts {
	const char *song;
	int pattern, start;        /* pattern -1 plays the song from order start */
	double at;                 /* 0 for no other order */
	int order;
	double up[12];
	int past;                  /* order is the end marker, which only a cut seek takes. 2: under the IT rules only */
};

static const struct restarts restart_rows[] = {
	{ "top.it", -1, 0, 0, 0, { 2.40, 4.80 }, 0 },
	{ "one.it", -1, 0, 0, 0, { 0.80, 1.60, 2.40, 3.20, 4.00 }, 0 },
	{ "skips.it", -1, 0, 0, 0, { 1.60, 3.20, 4.80 }, 0 },
	{ "middle.it", -1, 0, 0, 0, { 1.60, 3.20, 4.80 }, 0 },
	{ "break.it", -1, 0, 0, 0, { 1.32, 2.45, 3.57, 4.70, 5.82 }, 0 },
	{ "forward.it", -1, 0, 0, 0, { 1.07, 2.15, 3.22, 4.30, 5.37 }, 0 },
	{ "pastend.it", -1, 0, 0, 0, { 1.32, 2.65, 3.97, 5.30 }, 0 },
	{ "toend.it", -1, 0, 0, 0, { 1.32, 2.65, 3.97, 5.30 }, 0 },
	{ "loops.it", -1, 0, 0, 0, { 2.40, 4.80 }, 0 },
	{ "loopmid.it", -1, 0, 0, 0, { 2.27, 4.55 }, 0 },
	{ "jump0.it", -1, 0, 0, 0, { 0 }, 0 },
	{ "jump1.it", -1, 0, 0, 0, { 0 }, 0 },
	{ "self.it", -1, 0, 0, 0, { 0 }, 0 },
	{ "both.it", -1, 0, 0, 0, { 0 }, 0 },
	{ "restart0.mod", -1, 0, 0, 0, { 7.68 }, 0 },
	{ "restart127.mod", -1, 0, 0, 0, { 7.68 }, 0 },
	{ "restart1.mod", -1, 0, 0, 0, { 0 }, 0 },
	{ "restart1.xm", -1, 0, 0, 0, { 0 }, 0 },
	{ "restart2.xm", -1, 0, 0, 0, { 0 }, 0 },
	{ "restart9.xm", -1, 0, 0, 0, { 3.84, 7.68, 11.52 }, 0 },
	{ "top.it", -1, 1, 0, 0, { 1.60, 4.00 }, 0 },
	{ "top.it", -1, 2, 0, 0, { 0.80, 3.20, 5.60, 8.00, 10.40 }, 0 },
	{ "middle.it", -1, 1, 0, 0, { 0.80, 2.40, 4.00, 5.60 }, 0 },
	{ "jump0.it", -1, 1, 0, 0, { 0 }, 0 },
	{ "jump1.it", -1, 1, 0, 0, { 0 }, 0 },
	{ "jump1.it", -1, 2, 0, 0, { 0 }, 0 },
	{ "restart1.mod", -1, 2, 0, 0, { 0 }, 0 },
	{ "restart1.xm", -1, 2, 0, 0, { 0 }, 0 },
	{ "top.it", -1, 0, 1.00, 2, { 1.80, 4.20, 6.60, 9.00, 11.40 }, 0 },
	{ "top.it", -1, 0, 3.00, 0, { 2.40, 5.40, 7.80, 10.20 }, 0 },
	{ "jump1.it", -1, 0, 1.00, 2, { 0 }, 0 },
	{ "middle.it", -1, 0, 1.00, 2, { 1.00, 2.60, 4.20, 5.80 }, 1 },
	{ "restart1.xm", -1, 0, 1.00, 3, { 1.00 }, 2 },
	{ "restart1.mod", -1, 0, 1.00, 3, { 1.00 }, 2 },
	{ "top.it", 0, 0, 0, 0, { 0.80, 1.60, 2.40, 3.20, 4.00 }, 0 },
	{ "jump1.it", 0, 0, 0, 0, { 0.80, 1.60, 2.40, 3.20, 4.00 }, 0 },
	{ "loopmid.it", 0, 0, 0, 0, { 1.47, 2.95, 4.42, 5.90 }, 0 },
	{ "forward.it", 0, 0, 0, 0, { 0.27, 0.55, 0.82, 1.10, 1.37 }, 0 },
	{ "top.it", 1, 0, 1.00, 2, { 0.80, 1.80, 4.20, 6.60, 9.00 }, 0 },
};

static const char *restarts_file(const char *name, int n, char **files)
{
	int i;

	for (i = 0; i < n; i++) {
		const size_t a = strlen(files[i]), b = strlen(name);

		if (a > b && files[i][a - b - 1] == '/' && !strcmp(files[i] + a - b, name))
			return files[i];
	}
	CHECK(0, "%s isn't among the files", name);
	return NULL;
}

static uint32_t restarts_of(const tabby_player *p)
{
	struct tabby_player_position pos;

	tabby_player_position(p, &pos);
	return pos.restarts;
}

static void play_on(tabby_player *p, double seconds)
{
	static float x[2 * RESTARTS_STEP];
	int i;

	for (i = 0; i < (int)(seconds * 1000 + 0.5); i++)
		tabby_player_render(p, x, RESTARTS_STEP, TABBY_PLAYER_FLOAT);
}

static void restarts_row(const struct restarts *t, const char *file, int ruleset, int mode)
{
	static float x[2 * RESTARTS_STEP];
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p, *q;
	int ms, end = 12000, seen = 0;
	uint32_t was = 0;

	if (import(file, ruleset, &song) != TABBY_SONG_OK) {
		CHECK(0, "%s: no import", file);
		return;
	}
	options(&po, ruleset);
	po.rate = RESTARTS_RATE;
	po.loops = -1;
	p = player_on(&song, &po);
	q = player_on(&song, &po);
	CHECK(p && q, "%s: no player", file);
	if (t->pattern >= 0)
		CHECK(tabby_player_loop_pattern(p, t->pattern, 0, TABBY_SEEK_RESET, -1) == TABBY_PLAYER_OK, "%s: the loop", file);
	else
		CHECK(tabby_player_seek(p, t->start, 0, TABBY_SEEK_RESET) == TABBY_PLAYER_OK, "%s: the start", file);
	if (t->up[0] > 0) {
		int i;

		for (i = 0; i < 12 && t->up[i] > 0; i++)
			end = (int)(t->up[i] * 1000) + 100;
	}
	for (ms = 0; ms < end; ms++) {
		struct tabby_player_position pos;
		uint8_t *state;
		size_t size;

		if (t->at > 0 && ms == (int)(t->at * 1000 + 0.5))
			CHECK(tabby_player_seek(p, t->order, 0, mode) == TABBY_PLAYER_OK && restarts_of(p) == was,
				"%s: going to order %d", file, t->order);
		if (!(ms % 997) && (size = tabby_player_save_state(p, NULL, 0)) > 0) {
			state = malloc(size);
			tabby_player_save_state(p, state, size);
			CHECK(tabby_player_load_state(q, state, size) == TABBY_PLAYER_OK && restarts_of(q) == was, "%s: its state", file);
			free(state);
			{ tabby_player *const swap = p; p = q; q = swap; }
		}
		tabby_player_render(p, x, RESTARTS_STEP, TABBY_PLAYER_FLOAT);
		tabby_player_position(p, &pos);
		if (pos.restarts == was)
			continue;
		CHECK(pos.restarts == was + 1 && seen < 12 && t->up[seen] > 0 && ms + 1 >= t->up[seen] * 1000 - 1
			&& ms + 1 <= t->up[seen] * 1000 + 10, "%s, rules %d, order %d, pattern %d: %u at %d ms", file, ruleset, t->start,
			t->pattern, (unsigned)pos.restarts, ms + 1);
		CHECK(pos.row == (strstr(file, "break.it") ? 8 : 0) && pos.order == (pos.order < 0 ? -1 : strstr(file, "skips.it") ? 1 : 0),
			"%s, rules %d: goes up at order %d, row %d", file, ruleset, pos.order, pos.row);
		was = pos.restarts;
		seen++;
	}
	CHECK(seen == 12 || !(t->up[seen] > 0), "%s, rules %d, order %d, pattern %d: went up %d times", file, ruleset, t->start,
		t->pattern, seen);
	tabby_player_destroy(p);
	tabby_player_destroy(q);
	tabby_song_release(&song);
}

/* An F00 on the first row, which BASS never plays. A song or a pattern that comes back to it counts once each time it
 * starts again, and not where it ends for want of a repeat. The second row sets the speed. */
static void restarts_at_f00(const char *file, int ruleset, int speed, int pattern)
{
	struct tabby_player_options po;
	struct tabby_song song;
	struct tabby_song_cell *cells;
	tabby_edit *e = NULL;
	tabby_player *p;
	float x[2];
	uint32_t was = 0;
	int i;

	if (import(file, ruleset, &song) != TABBY_SONG_OK || tabby_edit_begin(&e, song.sequence) != TABBY_SONG_OK) {
		CHECK(0, "%s: no import or no edit", file);
		return;
	}
	cells = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	cells[0].type[1] = cells[64].type[1] = TABBY_CMD_XM_FX + 15;
	cells[0].param[1] = 0;
	cells[64].param[1] = (uint8_t)speed;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "%s: the edit", file);
	options(&po, ruleset);
	po.rate = 8000;
	po.loops = 1;
	p = player_on(&song, &po);
	/* at the higher speeds the row ahead starts the pattern again before it ends, so there it has no repeat */
	if (pattern)
		tabby_player_loop_pattern(p, 0, 1, TABBY_SEEK_RESET, speed == 1);
	else
		tabby_player_seek(p, 0, 1, TABBY_SEEK_RESET);
	play_on(p, 10.0);
	CHECK(tabby_player_ended(p) && restarts_of(p) == 0, "%s, rules %d, speed %d: ended with %u", file, ruleset, speed,
		(unsigned)restarts_of(p));
	tabby_player_seek(p, 0, 1, TABBY_SEEK_KEEP);
	play_on(p, 0.05);
	CHECK(restarts_of(p) == 0, "%s, rules %d, speed %d: %u after the end", file, ruleset, speed, (unsigned)restarts_of(p));

	po.loops = -1;
	tabby_player_set_options(p, &po);
	if (pattern)
		tabby_player_loop_pattern(p, 0, 1, TABBY_SEEK_RESET, -1);
	else
		tabby_player_seek(p, 0, 1, TABBY_SEEK_RESET);
	for (i = 0; i < 80000 && was < 20; i++) {
		tabby_player_render(p, x, 1, TABBY_PLAYER_FLOAT);
		CHECK(restarts_of(p) <= was + 1, "%s, rules %d, speed %d: from %u to %u", file, ruleset, speed, (unsigned)was,
			(unsigned)restarts_of(p));
		was = restarts_of(p);
	}
	CHECK(was == 20, "%s, rules %d, speed %d: starts again %u times", file, ruleset, speed, (unsigned)was);
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* What sets the count back, what keeps it, and what doesn't count */
static void restarts_calls(const char *file, int ruleset)
{
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p;

	if (import(file, ruleset, &song) != TABBY_SONG_OK) {
		CHECK(0, "%s: no import", file);
		return;
	}
	options(&po, ruleset);
	po.rate = RESTARTS_RATE;
	po.loops = -1;
	p = player_on(&song, &po);
	CHECK(restarts_of(p) == 0, "a new player: %u", (unsigned)restarts_of(p));
	play_on(p, 5.0);
	CHECK(restarts_of(p) == 2, "after 5 s: %u", (unsigned)restarts_of(p));
	tabby_player_set_next_order(p, 1);
	play_on(p, 1.0);
	CHECK(restarts_of(p) == 2, "with an order queued: %u", (unsigned)restarts_of(p));
	tabby_player_seek(p, 0, 0, TABBY_SEEK_CUT);
	CHECK(restarts_of(p) == 2, "a cut seek to the start: %u", (unsigned)restarts_of(p));
	play_on(p, 0.5);
	CHECK(restarts_of(p) == 2, "playing on from there: %u", (unsigned)restarts_of(p));
	tabby_player_seek(p, 2, 0, TABBY_SEEK_KEEP);
	tabby_player_lock_order(p, 1);
	play_on(p, 3.0);
	CHECK(restarts_of(p) == 2, "with the order locked: %u", (unsigned)restarts_of(p));
	tabby_player_lock_order(p, 0);
	play_on(p, 1.0);
	CHECK(restarts_of(p) == 3, "unlocked again: %u", (unsigned)restarts_of(p));
	tabby_player_play_row(p, 0, 0);
	play_on(p, 0.5);
	CHECK(restarts_of(p) == 3, "a row alone: %u", (unsigned)restarts_of(p));
	tabby_player_loop_pattern(p, 1, 0, TABBY_SEEK_KEEP, -1);
	CHECK(restarts_of(p) == 0, "a pattern that loops: %u", (unsigned)restarts_of(p));
	play_on(p, 1.0);
	CHECK(restarts_of(p) == 1, "the pattern's second pass: %u", (unsigned)restarts_of(p));
	tabby_player_set_next_order(p, 2);
	play_on(p, 1.0);
	CHECK(restarts_of(p) == 1, "an order queued behind the pattern: %u", (unsigned)restarts_of(p));
	tabby_player_stop(p);
	CHECK(restarts_of(p) == 0, "stopped: %u", (unsigned)restarts_of(p));
	tabby_player_seek(p, 2, 0, TABBY_SEEK_RESET);
	play_on(p, 1.0);
	CHECK(restarts_of(p) == 1, "started at order 2: %u", (unsigned)restarts_of(p));
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	CHECK(restarts_of(p) == 0, "a reset: %u", (unsigned)restarts_of(p));
	tabby_player_destroy(p);

	/* the end of a song that doesn't loop any more isn't a new pass, and going on from there keeps the count */
	po.loops = 1;
	p = player_on(&song, &po);
	play_on(p, 6.0);
	CHECK(tabby_player_ended(p) && restarts_of(p) == 1, "ended: %u", (unsigned)restarts_of(p));
	tabby_player_seek(p, 1, 0, TABBY_SEEK_KEEP);
	play_on(p, 0.5);
	CHECK(restarts_of(p) == 1, "after the end: %u", (unsigned)restarts_of(p));
	/* past the end from there: the song has ended, and does so again. With the order locked it
	 * goes on, and stays at its first order. */
	tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET);
	po.loops = 0;
	tabby_player_set_options(p, &po);
	play_on(p, 3.0);
	CHECK(tabby_player_ended(p) && tabby_player_seek(p, 3, 0, TABBY_SEEK_CUT) == TABBY_PLAYER_OK, "rules %d: over", ruleset);
	play_on(p, 0.1);
	CHECK(tabby_player_ended(p) && restarts_of(p) == 0, "rules %d: no second end, or %u", ruleset, (unsigned)restarts_of(p));
	tabby_player_seek(p, 1, 0, TABBY_SEEK_CUT);
	tabby_player_lock_order(p, 1);
	play_on(p, 0.1);
	tabby_player_seek(p, 3, 0, TABBY_SEEK_CUT);
	play_on(p, 1.0);
	{
		struct tabby_player_position pos;

		tabby_player_position(p, &pos);
		CHECK(!tabby_player_ended(p) && pos.order == 0 && pos.restarts == 1, "rules %d: locked, order %d, %u", ruleset, pos.order,
			(unsigned)pos.restarts);
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* An XM whose F00 starts it again: each time counts, and nothing else does */
static void restarts_f00(const char *file, int ruleset)
{
	struct tabby_player_options po;
	struct tabby_song song;
	struct tabby_event ev;
	tabby_event_ring *ring = NULL;
	tabby_player *p;
	uint32_t wraps = 0;
	int i;

	if (import(file, ruleset, &song) != TABBY_SONG_OK || tabby_event_ring_create(&ring, 256, NULL) != 0) {
		CHECK(0, "%s: no import", file);
		return;
	}
	options(&po, ruleset);
	po.rate = RESTARTS_RATE;
	po.loops = -1;
	po.events = ring;
	p = player_on(&song, &po);
	for (i = 0; i < 200; i++) {
		play_on(p, 0.05);
		while (tabby_event_ring_pop(ring, &ev))
			wraps += ev.type == TABBY_EVENT_SONG_WRAP;
	}
	CHECK(wraps > 1 && restarts_of(p) == wraps, "%s: %u, and %u wraps", file, (unsigned)restarts_of(p), (unsigned)wraps);
	tabby_player_destroy(p);
	tabby_event_ring_destroy(ring);
	tabby_song_release(&song);
}

/* A copy of a song with only channel 0's cells, with a held note on channel 5 instead, or with both. A song's
 * level goes by the channels with notes, so the one that's left out has a note at volume 0. */
static int with_channels(const char *file, int ruleset, int first, int second, struct tabby_song *song)
{
	tabby_edit *e = NULL;
	struct tabby_song_cell *c;
	int32_t rows, i;
	int k;

	if (import(file, ruleset, song) != TABBY_SONG_OK || tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
		return 0;
	rows = tabby_song_pattern_rows(song->sequence, 0);
	c = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	for (i = 0; i < rows; i++)
		for (k = 0; k < 64; k++)
			if (k && c[64 * i + k].note)
				return 0;
			else if (!k && !first)
				c[64 * i] = c[64 * i + 60];
	c[5].note = 48;
	c[5].instrument = 1;
	if (!first)
		c[0] = c[5];
	if (!first || !second) {
		c[first ? 5 : 0].type[0] = TABBY_CMD_IT_VOLUME;
		c[first ? 5 : 0].param[0] = 0;
	}
	return tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK;
}

/* A filter that grows without end, or whose state isn't a number, beside another voice in the same mix: the
 * sum is that of the two alone, so the other one is as it would be without it. */
static void broken_filters(int n, char **files)
{
	enum { FRAMES = 1021 };
	static int32_t x[3][2 * FRAMES];
	int i, k, w, step;

	for (i = 0; i < n; i++)
		for (k = 0; k < 4; k++) {
			struct tabby_player_options po;
			struct tabby_song song[3];
			tabby_player *p[3];
			int quiet = 0, loud = 0, wrong = 0;

			options(&po, TABBY_SONG_RULES_BASS20);
			po.channels = k & 1 ? 1 : 2;
			po.ramping = k >> 1;
			for (w = 0; w < 3; w++) {
				CHECK(with_channels(files[i], TABBY_SONG_RULES_BASS20, w != 1, w != 0, &song[w]), "%s: the songs", files[i]);
				p[w] = player_on(&song[w], &po);
			}
			for (step = 0; step < 60; step++) {
				int j;

				for (w = 0; w < 3; w++) {
					memset(x[w], 0, sizeof(x[w]));
					tabby_player_render(p[w], x[w], FRAMES, TABBY_PLAYER_S32);
				}
				for (j = 0; j < FRAMES * po.channels; j++) {
					quiet += !x[0][j] && x[1][j];
					loud += x[0][j] != 0;
					/* this format wraps */
					wrong += (uint32_t)x[2][j] != (uint32_t)x[0][j] + (uint32_t)x[1][j];
				}
			}
			CHECK(!wrong && quiet > 5000 && loud > 100, "%s, %d channels, ramping %d: %d samples differ, %d beside silence, %d beside sound",
				files[i], po.channels, po.ramping, wrong, quiet, loud);
			for (w = 0; w < 3; w++) {
				tabby_player_destroy(p[w]);
				tabby_song_release(&song[w]);
			}
		}
}

/* What the cells of a song's last pattern can set for its next pass: silence, the tempo, the
 * speed, the global volume, and a channel's volume */
static void end_with(struct tabby_song *song, uint32_t pattern)
{
	const int format = tabby_song_sequence_profile(song->sequence)->format;
	const int32_t rows = tabby_song_pattern_rows(song->sequence, pattern);
	const int it = format == TABBY_SONG_FORMAT_IT, xm = format == TABBY_SONG_FORMAT_XM;
	const int first = it ? TABBY_CMD_IT_A : xm ? TABBY_CMD_XM_FX : TABBY_CMD_MOD_FX;
	struct tabby_song_cell *c;
	tabby_edit *e;
	int k;

	tabby_edit_begin(&e, song->sequence);
	c = tabby_edit_pattern(e, pattern, 0, TABBY_FORM_SOURCE);
	for (k = 0; c && k < 4; k++) {
		struct tabby_song_cell *const at = &c[(size_t)(rows - 6 + k) * 64];

		/* IT: M20, T90, A03, V50. XM and MOD: C00, F90, F03, and G20 in an XM. */
		static const uint8_t its[4][2] = { { 'M' - 'A', 0x20 }, { 'T' - 'A', 0x90 }, { 0, 3 }, { 'V' - 'A', 0x50 } };
		static const uint8_t others[4][2] = { { 12, 0 }, { 15, 0x90 }, { 15, 3 }, { 16, 0x20 } };

		if (!it && !xm && k == 3)
			break;
		at->type[1] = (uint16_t)(first + (it ? its : others)[k][0]);
		at->param[1] = (it ? its : others)[k][1];
		if (it && !k)
			at->note = TABBY_NOTE_CUT;
	}
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "the cells before the end");
}

/* A cut seek to the end of the order list, from the last frame of the song's last row, against
 * the song that goes on by itself. Under the IT rules the seek doesn't go to a restart
 * position, so it's against the song without one. */
static void restarts_end(const char *file, int ruleset, int order, int last, int from)
{
	static float x[2 * 960], y[2 * 960];
	struct tabby_player_options po;
	struct tabby_player_position a, b;
	struct tabby_song song, plain;
	struct tabby_event ev;
	tabby_event_ring *ring = NULL;
	tabby_player *p, *q;
	uint64_t end = 0, left;
	int i, loops, row, calls = 400;

	if (!file || import(file, ruleset, &song) != TABBY_SONG_OK || import(file, ruleset, &plain) != TABBY_SONG_OK
	    || tabby_event_ring_create(&ring, 1024, NULL) != 0) {
		CHECK(0, "no import");
		return;
	}
	end_with(&song, song.sequence->orders[last]);
	end_with(&plain, plain.sequence->orders[last]);
	if (ruleset == TABBY_SONG_RULES_IT)
		plain.sequence->settings.restart = 0;
	/* the next time the song's own end comes, it does go to the restart position */
	if (ruleset == TABBY_SONG_RULES_IT && song.sequence->settings.restart)
		calls = 240;
	/* 2 is without a limit, and with backward jumps off */
	for (loops = -1; loops < 3; loops++) {
		options(&po, ruleset);
		po.rate = RESTARTS_RATE;
		po.loops = loops < 2 ? loops : -1;
		po.ignore_backward_jumps = loops == 2;
		po.events = ring;
		po.row_events = 1;
		p = player_on(&plain, &po);
		tabby_player_seek(p, from, 0, TABBY_SEEK_RESET);
		/* the frame at which the song starts over, or ends */
		for (i = 0, end = 0, row = -1; i < 2000 && !end; i++) {
			const size_t got = tabby_player_render(p, x, 960, TABBY_PLAYER_FLOAT);

			while (tabby_event_ring_pop(ring, &ev) == 1) {
				if (!end && (ev.type == TABBY_EVENT_SONG_END || (ev.type == TABBY_EVENT_SONG_ROW && row >= 0
				    && ((int)ev.id != last || (int)ev.asset <= row))))
					end = ev.bytes;
				if (ev.type == TABBY_EVENT_SONG_ROW && (int)ev.id == last)
					row = (int)ev.asset;
			}
			if (!got)
				break;
		}
		CHECK(end > 0, "%s, rules %d: no end", file, ruleset);
		tabby_player_destroy(p);
		po.events = NULL;
		po.row_events = 0;
		p = player_on(&plain, &po);
		q = player_on(&song, &po);
		tabby_player_seek(p, from, 0, TABBY_SEEK_RESET);
		tabby_player_seek(q, from, 0, TABBY_SEEK_RESET);
		for (left = end; left > 0; left -= (uint64_t)i) {
			i = (int)(left < 960 ? left : 960);
			tabby_player_render(p, x, (size_t)i, TABBY_PLAYER_FLOAT);
			tabby_player_render(q, y, (size_t)i, TABBY_PLAYER_FLOAT);
		}
		for (i = 0; i < 4; i++)
			if (i != TABBY_SEEK_CUT)
				CHECK(tabby_player_seek(q, order, 0, i) < 0, "%s, rules %d: seek mode %d goes to order %d", file, ruleset, i, order);
		tabby_player_position(q, &a);
		CHECK(tabby_player_seek(q, order, 0, TABBY_SEEK_CUT) == TABBY_PLAYER_OK, "%s, rules %d: no seek to order %d", file,
			ruleset, order);
		tabby_player_position(q, &b);
		CHECK(a.order == b.order && a.row == b.row && a.restarts == b.restarts, "%s, rules %d: the position goes ahead", file, ruleset);
		for (i = 0; i < calls; i++) {
			const size_t got = tabby_player_render(p, x, 960, TABBY_PLAYER_FLOAT);

			if (tabby_player_render(q, y, 960, TABBY_PLAYER_FLOAT) != got || memcmp(x, y, got * 8) != 0)
				break;
			tabby_player_position(p, &a);
			tabby_player_position(q, &b);
			if (a.order != b.order || a.row != b.row || a.restarts != b.restarts || a.tick != b.tick)
				break;
		}
		CHECK(i == calls && tabby_player_ended(p) == tabby_player_ended(q), "%s, rules %d, from order %d to %d, %d loops: differs at %d, "
			"order %d and %d, row %d and %d, restarts %u and %u", file, ruleset, from, order, loops, i, a.order, b.order, a.row, b.row,
			(unsigned)a.restarts, (unsigned)b.restarts);
		if (!loops && !from)
			CHECK(tabby_player_ended(q), "%s, rules %d: doesn't end", file, ruleset);
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
	tabby_event_ring_destroy(ring);
	tabby_song_release(&song);
	tabby_song_release(&plain);
}

/* A cut seek to a +++ plays the order after it */
static void restarts_skip(const char *file, int ruleset)
{
	struct tabby_player_options po;
	struct tabby_player_position pos;
	struct tabby_song song;
	tabby_player *p;

	if (!file || import(file, ruleset, &song) != TABBY_SONG_OK)
		return;
	options(&po, ruleset);
	po.rate = RESTARTS_RATE;
	p = player_on(&song, &po);
	play_on(p, 0.3);
	CHECK(tabby_player_seek(p, 2, 9, TABBY_SEEK_CUT) == TABBY_PLAYER_OK, "%s, rules %d: no seek to +++", file, ruleset);
	play_on(p, 0.001);
	tabby_player_position(p, &pos);
	CHECK(pos.order == 3 && pos.row == 0 && pos.restarts == 0, "%s, rules %d: +++ goes to order %d, row %d", file, ruleset,
		pos.order, pos.row);
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

static void restarts(int n, char **files)
{
	static const int rules[] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	size_t i;
	int k;

	for (k = 0; k < 3; k++) {
		for (i = 0; i < sizeof(restart_rows) / sizeof(restart_rows[0]); i++) {
			const char *const file = restarts_file(restart_rows[i].song, n, files);

			if (!file)
				return;
			if (!restart_rows[i].past)
				restarts_row(&restart_rows[i], file, rules[k], TABBY_SEEK_KEEP);
			if (restart_rows[i].at > 0 && (restart_rows[i].past < 2 || rules[k] == TABBY_SONG_RULES_IT))
				restarts_row(&restart_rows[i], file, rules[k], TABBY_SEEK_CUT);
		}
		restarts_calls(restarts_file("top.it", n, files), rules[k]);
		restarts_end(restarts_file("top.it", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("top.it", n, files), rules[k], 1000, 2, 0);
		restarts_end(restarts_file("top.it", n, files), rules[k], 3, 2, 1);
		restarts_end(restarts_file("middle.it", n, files), rules[k], 2, 1, 0);
		restarts_end(restarts_file("skips.it", n, files), rules[k], 5, 3, 1);
		restarts_end(restarts_file("restart0.mod", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("restart127.mod", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("restart1.mod", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("restart1.xm", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("restart2.xm", n, files), rules[k], 3, 2, 0);
		restarts_end(restarts_file("restart9.xm", n, files), rules[k], 3, 2, 0);
		restarts_skip(restarts_file("skips.it", n, files), rules[k]);
		if (rules[k] != TABBY_SONG_RULES_IT) {
			int i;

			restarts_f00(restarts_file("p-xm-f00.xm", n, files), rules[k]);
			for (i = 0; i < 4; i++)
				restarts_at_f00(restarts_file("p-xm-f00-first.xm", n, files), rules[k], i & 1 ? 3 : 1, i >> 1);
		}
	}
}

int main(int argc, char **argv)
{
	static const struct {
		const char *name;
		void (*run)(int, char **);
	} cases[] = {
		{ "transport", transport }, { "loop", loop }, { "rows", rows }, { "broken-filters", broken_filters }, { "restarts", restarts }, { "states", states },
		{ "record", record }, { "notes", notes }, { "note-fuzz", note_fuzz },
		{ "preview", preview }, { "beside", beside }, { "pool", pool }, { "oom", oom },
		{ "pool-fuzz", pool_fuzz }, { "snapshot", snapshot }, { "played", played },
		{ "formats", formats }, { "bench", bench },
#ifdef RT_THREADS
		{ "threads", threads }, { "turns", turns },
#endif
	};
	const char *const seed = getenv("LIVE_SEED");
	size_t i;

	if (seed)
		rnd = (uint32_t)strtoul(seed, NULL, 0);
	for (i = 0; argc > 1 && i < sizeof(cases) / sizeof(cases[0]); i++)
		if (!strcmp(argv[1], cases[i].name)) {
			cases[i].run(argc - 2, argv + 2);
			CHECK(counted.live == 0, "%lu bytes left", (unsigned long)counted.live);
			printf("%s live %s\n", bad ? "FAIL" : "ok  ", argv[1]);
			return bad != 0;
		}
	fprintf(stderr, "live-test CASE FILE...\n");
	return 2;
}
