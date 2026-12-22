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
 *   live-test record FILE...      a note recorded on a stopped player against a song that
 *                                 holds only that cell
 *   live-test notes FILE...       ids, new note actions and the ways to end a recorded note
 *   live-test note-fuzz FILE...   random notes and transport calls while playing */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "song/song-internal.h"
#include "player/player-internal.h"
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

static uint32_t tick_frames(int ruleset, unsigned tempo)
{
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
			 * are left out */
			for (p = 0; p < 240 && tabby_song_pattern_rows(a.sequence, p) <= 0; p++)
				;
			if (p < 240 && !has_effect(&itr.pat[p], "BT") && (pa = player_on(&a, &po)) != NULL) {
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

static void rows(int n, char **files)
{
	unsigned long compared = 0;
	int i, k;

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
	printf("     %lu frames of stepped rows\n", compared);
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

static uint32_t rnd = 4711;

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

/* A song whose order list is one pattern with one cell in it. Which pattern
 * that is depends on the format's counts. */
static int only_cell(struct tabby_song *song, const struct tabby_song_cell *cell, int channel)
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
	tabby_edit_orders(e, orders, 1, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
	return tabby_edit_apply(e, NULL, NULL, NULL);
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

/* SPEC-edit 11, check 3 */
static void record(int n, char **files)
{
	unsigned long notes = 0, heard = 0;
	int i, k;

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
			if (only_cell(&song, &cell, channel) == TABBY_SONG_OK && (a = player_on(&song, &po)) != NULL) {
				unsigned long before;
				float peak = 0;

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
				notes += id != 0;
				heard += peak > 0;
				tabby_player_destroy(a);
				tabby_player_destroy(b);
			}
			tabby_song_release(&song);
		}
	CHECK(heard > 0, "nothing heard");
	printf("     %lu notes, %lu heard\n", notes, heard);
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
				note.sample = count + 1;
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

int main(int argc, char **argv)
{
	static const struct {
		const char *name;
		void (*run)(int, char **);
	} cases[] = {
		{ "transport", transport }, { "loop", loop }, { "rows", rows }, { "states", states },
		{ "record", record }, { "notes", notes }, { "note-fuzz", note_fuzz },
	};
	size_t i;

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
