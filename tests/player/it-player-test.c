/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests of tabby/player.h with the IT rules.
 *
 *   it-player-test renders LIST FILE...  renders the files and compares with LIST
 *   it-player-test write LIST FILE...    writes LIST from the current renders
 *   it-player-test reference LIST FILE...  the reference player's renders of files with unusual
 *                                        envelopes and commands
 *   it-player-test forms FILE...         the output forms and mono against each other
 *   it-player-test seeks FILE...         where each seek mode lands, and refusals
 *   it-player-test events FILE...        row, wrap, end and MIDI events
 *   it-player-test mute FILE...          a muted channel keeps running
 *   it-player-test rebind FILE...        a rebind to equal assets, the old ones released
 *   it-player-test empty-envelope        a volume envelope with no nodes
 *   it-player-test gaussian              the Gaussian kernel's worked values
 *   it-player-test options FILE...       option errors and changes between renders
 *   it-player-test states FILE...        saved states: exactness and refusals
 *   it-player-test edits FILE...         states loaded into edited songs
 *   it-player-test oom FILE...           each allocation of create failed in turn
 *   it-player-test fuzz FILE...          cut and damaged modules through the player
 *   it-player-test fuzz-states FILE...   damaged states with their check made good
 *
 * The render list holds the player's own earlier renders, a regression check
 * of the player against itself; the reference renders and tick dumps are
 * checked outside this repository, with tools/check-it-vectors.py. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player/it/it.h"
#include "tabby/asset.h"
#include "tabby/edit.h"
#include "tabby/player.h"
#include "tabby/preview.h"
#include "tabby/song.h"
#include "player/player-internal.h"
#include "player/it/it.h"
#include "sha256.h"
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

/* ------------------------------------------------------------------------ */
/* Helpers */

struct counting {
	unsigned long calls, fail_at;
	size_t live;
	size_t ceiling;         /* refuse anything larger, when it isn't 0 */
};

static void *c_alloc(void *user, size_t size)
{
	struct counting *c = user;

	c->calls++;
	if ((c->fail_at && c->calls == c->fail_at) || (c->ceiling && size > c->ceiling))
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

static void *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	unsigned char *d = NULL;
	long n;

	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0) {
		d = malloc(n ? (size_t)n : 1);
		if (d && fread(d, 1, (size_t)n, f) != (size_t)n) {
			free(d);
			d = NULL;
		}
		*size = (size_t)n;
	}
	fclose(f);
	return d;
}

static int import(const char *path, struct tabby_song *song, int structure_only)
{
	struct tabby_song_options so;
	size_t size = 0;
	void *d = read_file(path, &size);
	int e;

	if (!d)
		return -1;
	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	so.structure_only = structure_only;
	e = lend_import(d, size, &so, song);
	free(d);
	return e;
}

static void defaults(struct tabby_player_options *po)
{
	tabby_player_options_default(po);
	po->ruleset = TABBY_SONG_RULES_IT;
	po->rate = 44100;
}

/* A player for a file, or NULL when it doesn't import */
static tabby_player *player_for(const char *path, const struct tabby_player_options *po)
{
	struct tabby_song song;
	tabby_player *p = NULL;

	if (import(path, &song, 0) != TABBY_SONG_OK)
		return NULL;
	if (tabby_player_create(&p, song.sequence, po) != TABBY_PLAYER_OK) {
		CHECK(0, "%s: create", path);
		p = NULL;
	}
	tabby_song_release(&song);
	return p;
}

/* Renders up to calls calls of n frames as float into buf; returns the
 * frames */
static size_t render_float(tabby_player *p, float *buf, size_t calls, size_t n)
{
	size_t done = 0, i;

	for (i = 0; i < calls; i++) {
		const size_t got = tabby_player_render(p, buf + 2 * done, n, TABBY_PLAYER_FLOAT);

		done += got;
		if (got < n)
			break;
	}
	return done;
}

/* ------------------------------------------------------------------------ */
/* Renders against the list */

static const char *base_name(const char *path)
{
	const char *s = strrchr(path, '/');

	return s ? s + 1 : path;
}

static void render_lines(int n, char **files, FILE *out)
{
	static const struct { int interp, channels; size_t call; const char *name; } runs[] = {
		{ TABBY_INTERP_LINEAR, 2, 512, "linear" },
		{ TABBY_INTERP_LINEAR, 1, 1000, "mono" },
		{ TABBY_INTERP_NEAREST, 2, 997, "nearest" },
		{ TABBY_INTERP_CUBIC, 2, 512, "cubic" },
		{ TABBY_INTERP_POLYPHASE, 2, 512, "polyphase" },
		{ TABBY_INTERP_GAUSSIAN, 2, 512, "gaussian" },
	};
	int i;
	size_t k;

	for (i = 0; i < n; i++)
		for (k = 0; k < sizeof(runs) / sizeof(runs[0]); k++) {
			struct tabby_player_options po;
			tabby_player *p;
			struct sha256 h;
			int16_t buf[1000 * 2];
			size_t done = 0;
			char hex[65];

			defaults(&po);
			po.interpolation = runs[k].interp;
			po.channels = runs[k].channels;
			p = player_for(files[i], &po);
			if (!p)
				continue;
			sha256_init(&h);
			while (done < 5 * 44100) {
				const size_t got = tabby_player_render(p, buf, runs[k].call, TABBY_PLAYER_S16);

				sha256_update(&h, buf, got * 2 * (size_t)po.channels);
				done += got;
				if (got < runs[k].call)
					break;
			}
			sha256_hex(&h, hex);
			fprintf(out, "%s %s %lu %s\n", base_name(files[i]), runs[k].name, (unsigned long)done, hex);
			tabby_player_destroy(p);
		}
}

static void renders(const char *list, int n, char **files)
{
	FILE *t = tmpfile();
	char *want, *got;
	size_t wn = 0, gn;

	if (!t) {
		bad++;
		return;
	}
	render_lines(n, files, t);
	gn = (size_t)ftell(t);
	rewind(t);
	got = malloc(gn + 1);
	want = read_file(list, &wn);
	CHECK(got && fread(got, 1, gn, t) == gn && want && wn == gn && memcmp(want, got, gn) == 0,
		"renders differ from %s", list);
	fclose(t);
	free(want);
	free(got);
}

/* An IT file has no code for note slides, so the slide-* files have Y and Z where the reference
 * player had them */
static int note_slides(tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	tabby_edit *e;
	uint32_t n;
	int32_t k;

	if (tabby_edit_begin(&e, q) != TABBY_SONG_OK)
		return -1;
	for (n = 0; n < slots; n++) {
		const int32_t rows = tabby_song_pattern_rows(q, n);
		struct tabby_song_cell *c = rows > 0 ? tabby_edit_pattern(e, n, 0, TABBY_FORM_SOURCE) : NULL;

		for (k = 0; c && k < 64 * rows; k++) {
			if (c[k].type[1] == TABBY_CMD_IT_Z - 1)
				c[k].type[1] = TABBY_CMD_IT_NOTE_SLIDE_UP;
			else if (c[k].type[1] == TABBY_CMD_IT_Z)
				c[k].type[1] = TABBY_CMD_IT_NOTE_SLIDE_DOWN;
		}
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

/* The whole of each file, 512 frames per call. LIST has the hashes and lengths the reference
 * player gave. */
static void reference(const char *list, int n, char **files)
{
	size_t size = 0;
	char *text = read_file(list, &size), *line, *next;
	int i, lines = 0;

	for (line = text; line && line < text + size; line = next) {
		char name[80], want[128], got[128], hex[65];
		struct tabby_player_options po;
		struct tabby_song song;
		struct sha256 h;
		int16_t buf[512 * 2];
		tabby_player *p = NULL;
		size_t done = 0, k;

		next = memchr(line, '\n', size - (size_t)(line - text));
		if (!next)
			break;
		*next++ = 0;
		if (*line == '#')
			continue;
		lines++;
		if (sscanf(line, "%79s %127s", name, want) != 2) {
			CHECK(0, "%s: line %d", list, lines);
			continue;
		}
		for (i = 0; i < n && strcmp(base_name(files[i]), name) != 0; i++)
			;
		CHECK(i < n, "no file for %s", name);
		if (i == n)
			continue;
		defaults(&po);
		po.seed = 1;
		po.loops = 0;
		po.ignore_backward_jumps = 1;
		if (import(files[i], &song, 0) != TABBY_SONG_OK) {
			CHECK(0, "%s: no import", name);
			continue;
		}
		CHECK(strncmp(name, "slide-", 6) || note_slides(song.sequence) == TABBY_SONG_OK, "%s: note slides refused", name);
		tabby_player_create(&p, song.sequence, &po);
		tabby_song_release(&song);
		CHECK(p != NULL, "%s: no player", name);
		if (!p)
			continue;
		sha256_init(&h);
		do {
			k = tabby_player_render(p, buf, 512, TABBY_PLAYER_S16);
			sha256_update(&h, buf, k * 4);
			done += k;
		} while (k == 512);
		sha256_hex(&h, hex);
		snprintf(got, sizeof(got), "%s:%lu", hex, (unsigned long)done);
		CHECK(!strcmp(got, want), "%s: %s, the reference gives %s", name, got, want);
		tabby_player_destroy(p);
	}
	CHECK(lines == n, "%d files, and %d lines in %s", n, lines, list);
	free(text);
}

/* ------------------------------------------------------------------------ */
/* Edits that stop notes (SPEC-edit 7.4) */

/* What slot n of the bank has now goes into slot at, with a stop for the notes there. sixteen makes
 * 8-bit points 16-bit ones, and frames cuts them. */
static void stage_sample(tabby_edit *e, const tabby_song_bank *bank, uint32_t n, uint32_t at, uint32_t frames, int sixteen)
{
	const struct tabby_song_sample *s = tabby_song_bank_sample(bank, n);
	const int was16 = s && (s->flags & TABBY_SAMPLE_16BIT), stereo = s && (s->flags & TABBY_SAMPLE_STEREO);
	struct tabby_song_sample *t = tabby_edit_sample(e, at);
	uint32_t k;
	void *d;

	if (!s || !s->data) {
		tabby_edit_sample_data(e, at, 0, TABBY_DATA_STOP_VOICES);
		return;
	}
	if (n != at)
		*t = *s;
	if (frames > s->length)
		frames = s->length;
	d = tabby_edit_sample_data(e, at, frames, (was16 || sixteen ? TABBY_DATA_16BIT : 0) | (stereo ? TABBY_DATA_STEREO : 0)
		| TABBY_DATA_STOP_VOICES);
	if (!sixteen || was16)
		memcpy(d, s->data, (size_t)frames << (!!was16 + !!stereo));
	else
		for (k = 0; k < frames << !!stereo; k++)
			((int16_t *)d)[k] = (int16_t)(((const int8_t *)s->data)[k] * 256);
}

/* Empties a slot */
static void clear_sample(tabby_edit *e, uint32_t n)
{
	struct tabby_song_sample *s = tabby_edit_sample(e, n);

	s->volume = 256;
	s->global_volume = 64;
	s->flags = 0;
	tabby_edit_sample_data(e, n, 0, 0);
}

static uint8_t other(uint32_t n)
{
	return (uint8_t)(n == 1 ? 2 : n == 2 ? 1 : n);
}

/* Swaps the samples' numbers 1 and 2: in the note maps, or without instruments in the cells */
static void swap_numbers(tabby_edit *e, const struct tabby_song *song)
{
	uint32_t n, k;

	if (tabby_edit_settings(e)->flags & TABBY_SONG_INSTRUMENTS) {
		for (n = 1; n <= tabby_song_instruments_count(song->instruments); n++) {
			struct tabby_song_instrument *I = tabby_edit_instrument(e, n);

			for (k = 0; k < 120; k++)
				I->sample_map[k] = other(I->sample_map[k]);
		}
		return;
	}
	for (n = 0; n < tabby_song_sequence_pattern_slots(song->sequence); n++) {
		const int32_t rows = tabby_song_pattern_rows(song->sequence, n);
		struct tabby_song_cell *c = rows > 0 ? tabby_edit_pattern(e, n, 0, TABBY_FORM_SOURCE) : NULL;

		for (k = 0; c && k < 64 * (uint32_t)rows; k++)
			c[k].instrument = other(c[k].instrument);
	}
}

/* Clears the samples instrument 1 has in its map, and with keep only the ones no other one has */
static void clear_map(tabby_edit *e, const struct tabby_song *song, int keep)
{
	const uint32_t samples = tabby_song_bank_count(song->bank), count = tabby_song_instruments_count(song->instruments);
	uint32_t s, n, k;

	for (s = 1; s <= samples; s++) {
		int used = 0, elsewhere = 0;

		for (n = 1; n <= count; n++) {
			const struct tabby_song_instrument *I = tabby_song_instruments_get(song->instruments, n);

			for (k = 0; I && k < 120; k++)
				if (I->sample_map[k] == s)
					*(n == 1 ? &used : &elsewhere) = 1;
		}
		if (used && !(keep && elsewhere))
			clear_sample(e, s);
	}
}

/* An edit in place of an instrument that only turns a switch over or sets a value: "env-..." and
 * "set-..." in SPEC-edit 7.4's list */
static void change_instrument(struct tabby_song_instrument *in, const char *what)
{
	static const struct {
		const char *name;
		uint32_t flags;
	} switches[] = {
		{ "env-vol", TABBY_INS_ENV_ON << 4 * TABBY_ENV_VOLUME },
		{ "env-pan", TABBY_INS_ENV_ON << 4 * TABBY_ENV_PAN },
		{ "env-pitch", TABBY_INS_ENV_ON << 4 * TABBY_ENV_PITCH },
		{ "env-filter", TABBY_INS_FILTER },
		{ "env-all", TABBY_INS_ENV_ON * 0x111u },
		{ "env-loops", TABBY_INS_ENV_LOOP * 0x111u },
		{ "env-sustains", TABBY_INS_ENV_SUSTAIN * 0x111u },
		{ "env-carry", TABBY_INS_ENV_CARRY * 0x111u },
	};
	size_t i;

	if (!in)
		return;
	for (i = 0; i < sizeof(switches) / sizeof(switches[0]); i++)
		if (!strcmp(what, switches[i].name)) {
			in->flags ^= switches[i].flags;
			return;
		}
	if (!strcmp(what, "set-volume")) {
		in->global_volume = 48;
	} else if (!strcmp(what, "set-fadeout")) {
		in->fadeout = 1024;
	} else if (!strcmp(what, "set-pan")) {
		in->pan = 40;
		in->flags |= TABBY_INS_SET_PAN;
	} else if (!strcmp(what, "set-no-pan")) {
		in->flags &= ~TABBY_INS_SET_PAN;
	} else if (!strcmp(what, "set-cutoff")) {
		in->cutoff = 0x80 | 45;
		in->resonance = 0;
	} else if (!strcmp(what, "set-resonance")) {
		in->cutoff = 0;
		in->resonance = 0x80 | 100;
	} else if (!strcmp(what, "set-filter")) {
		in->cutoff = 0x80 | 60;
		in->resonance = 0x80 | 90;
	} else if (!strcmp(what, "set-open-filter")) {
		in->cutoff = 0x80 | 127;
		in->resonance = 0x80;
	} else if (!strcmp(what, "set-no-filter")) {
		in->cutoff = 0;
		in->resonance = 0;
	} else {
		CHECK(!strcmp(what, "set-nothing"), "unknown edit %s", what);
	}
}

static int stop_edit(const struct tabby_song *song, const char *what)
{
	const uint32_t samples = tabby_song_bank_count(song->bank);
	const uint32_t count = song->instruments ? tabby_song_instruments_count(song->instruments) : 0;
	uint32_t from[100], n;
	tabby_edit *e = NULL;

	if (!strcmp(what, "none"))
		return TABBY_SONG_OK;
	if (samples > 98 || count > 98 || tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
		return -1;
	if (!strncmp(what, "rewrite-", 8)) {
		stage_sample(e, song->bank, (uint32_t)(what[8] - '0'), (uint32_t)(what[8] - '0'), UINT32_MAX, 0);
	} else if (!strcmp(what, "cut-1")) {
		struct tabby_song_sample *s = tabby_edit_sample(e, 1);

		stage_sample(e, song->bank, 1, 1, 512, 0);
		if (s->loop_end > 512)
			s->loop_end = 512;
	} else if (!strcmp(what, "convert-1")) {
		stage_sample(e, song->bank, 1, 1, UINT32_MAX, 1);
	} else if (!strcmp(what, "clear-1")) {
		clear_sample(e, 1);
	} else if (!strcmp(what, "exchange-1-2") || !strcmp(what, "swap-1-2")) {
		stage_sample(e, song->bank, 2, 1, UINT32_MAX, 0);
		stage_sample(e, song->bank, 1, 2, UINT32_MAX, 0);
		if (what[0] == 's')
			swap_numbers(e, song);
	} else if (!strcmp(what, "insert-1")) {
		for (n = 0; n <= samples; n++)
			from[n] = n;
		tabby_edit_map_samples(e, from, samples + 1, 1);
	} else if (!strcmp(what, "wipe-ins-1")) {
		tabby_edit_instrument_remove(e, 1);
	} else if (!strcmp(what, "delete-ins-1") || !strcmp(what, "delete-ins-1-keep")) {
		clear_map(e, song, what[12] != 0);
		tabby_edit_instrument_remove(e, 1);
	} else if (!strcmp(what, "exchange-ins-1-2") || !strcmp(what, "swap-ins-1-2")) {
		for (n = 0; n < count || n < 2; n++)
			from[n] = n == 0 ? (count > 1 ? 2 : 0) : n == 1 ? 1 : n + 1;
		tabby_edit_map_instruments(e, from, n, what[0] == 's');
	} else if (!strcmp(what, "copy-ins-2-1")) {
		*tabby_edit_instrument(e, 1) = *tabby_song_instruments_get(song->instruments, 2);
		tabby_edit_instrument_origin(e, 1, TABBY_INSTRUMENT_FROM_ELSEWHERE);
	} else if (!strncmp(what, "env-", 4) || !strncmp(what, "set-", 4)) {
		change_instrument(tabby_edit_instrument(e, 1), what);
		tabby_edit_instrument_origin(e, 1, TABBY_INSTRUMENT_IN_PLACE);
	} else if (!strcmp(what, "insert-ins-1")) {
		for (n = 0; n <= count; n++)
			from[n] = n;
		tabby_edit_map_instruments(e, from, count + 1, 1);
	} else {
		tabby_edit_end(e);
		return -1;
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static void stops(const char *list, int n, char **files)
{
	size_t size = 0;
	char *text = read_file(list, &size), *line, *next;
	int i, lines = 0;

	for (line = text; line && line < text + size; line = next) {
		char name[80], what[40], want[128], got[128], hex[65];
		struct tabby_player_options po;
		struct tabby_song song;
		struct sha256 h;
		int16_t buf[512 * 2];
		tabby_player *p = NULL;
		size_t done = 0, k;

		next = memchr(line, '\n', size - (size_t)(line - text));
		if (!next)
			break;
		*next++ = 0;
		if (*line == '#')
			continue;
		lines++;
		if (sscanf(line, "%79s %39s %127s", name, what, want) != 3) {
			CHECK(0, "%s: line %d", list, lines);
			continue;
		}
		for (i = 0; i < n && strcmp(base_name(files[i]), name) != 0; i++)
			;
		CHECK(i < n, "no file for %s", name);
		if (i == n || import(files[i], &song, 0) != TABBY_SONG_OK)
			continue;
		defaults(&po);
		po.seed = 1;
		po.loops = 0;
		po.ignore_backward_jumps = 1;
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "%s: no player", name);
		sha256_init(&h);
		do {
			if (done == 51200)
				CHECK(stop_edit(&song, what) == TABBY_SONG_OK, "%s: %s", name, what);
			k = p ? tabby_player_render(p, buf, 512, TABBY_PLAYER_S16) : 0;
			sha256_update(&h, buf, k * 4);
			done += k;
		} while (k == 512);
		sha256_hex(&h, hex);
		snprintf(got, sizeof(got), "%s:%lu", hex, (unsigned long)done);
		CHECK(!strcmp(got, want), "%s, %s: %s, the reference gives %s", name, what, got, want);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
	CHECK(lines >= n && lines, "%d files, and %d lines in %s", n, lines, list);
	free(text);
}

/* ------------------------------------------------------------------------ */
/* Output forms */

/* The same song in all four forms, stereo and mono */
static void forms(int n, char **files)
{
	int i, run;

	for (run = 0; run < 2 * n; run++) {
		struct tabby_player_options po;
		tabby_player *p[4];
		size_t done = 0, k;
		int j;

		i = run / 2;
		defaults(&po);
		po.channels = 1 + run % 2;
		for (j = 0; j < 4; j++)
			p[j] = player_for(files[i], &po);
		while (p[0] && done < 10 * 44100) {
			static int16_t s[2 * 1000];
			static float f[2 * 1000];
			static int32_t a[2 * 1000], q[2 * 1000];
			const size_t got = tabby_player_render(p[0], s, 1000, TABBY_PLAYER_S16);
			int wrong = 0;

			for (k = 0; k < 2000; k++)
				a[k] = (int32_t)k * 100000;
			CHECK(tabby_player_render(p[1], f, 1000, TABBY_PLAYER_FLOAT) == got
				&& tabby_player_render(p[2], a, 1000, TABBY_PLAYER_S32_ADD) == got
				&& tabby_player_render(p[3], q, 1000, TABBY_PLAYER_S32) == got, "%s: lengths", files[i]);
			for (k = 0; k < (size_t)po.channels * got; k++) {
				const int32_t add = (int32_t)((uint32_t)a[k] - (uint32_t)((int32_t)k * 100000));
				const int32_t clipped = add < -32768 ? -32768 : add > 32767 ? 32767 : add;

				wrong += clipped != s[k] || (q[k] >> 16) != s[k];
				if (clipped == add)
					wrong += (float)q[k] / 2147483648.0f != f[k];
			}
			CHECK(!wrong, "%s: %d samples differ between forms near frame %lu", files[i], wrong, (unsigned long)done);
			done += got;
			if (got < 1000 || bad)
				break;
		}
		for (j = 0; j < 4; j++)
			tabby_player_destroy(p[j]);
	}
}

/* ------------------------------------------------------------------------ */
/* Seeks */

static void seeks(int n, char **files)
{
	static const int modes[] = { TABBY_SEEK_RESET, TABBY_SEEK_KEEP, TABBY_SEEK_CUT, TABBY_SEEK_PLAYTHROUGH };
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		tabby_player *p, *q;
		static float buf[2 * 512];
		int count, m, o, tries = 0;

		defaults(&po);
		p = player_for(files[i], &po);
		q = player_for(files[i], &po);
		if (!p || !q) {
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			continue;
		}
		tabby_player_orders(p, &count);
		CHECK(tabby_player_seek(p, -1, 0, TABBY_SEEK_RESET) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_seek(p, count, 0, TABBY_SEEK_KEEP) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_seek(p, 0, -1, TABBY_SEEK_CUT) == TABBY_PLAYER_ERR_POSITION
			&& tabby_player_seek(p, 0, 0, 4) == TABBY_PLAYER_ERR_ARGUMENT, "%s: bad targets", files[i]);
		for (o = 0; o < count && tries < 6; o++)
			for (m = 0; m < 4; m++) {
				struct tabby_player_position pos;
				const uint8_t *orders = tabby_player_orders(p, &count);
				const int row = o == 0 ? 5 : 3;
				int e;

				tabby_player_render(p, buf, 311, TABBY_PLAYER_FLOAT);
				e = tabby_player_seek(p, o, row, modes[m]);
				if (e < 0) {
					CHECK(e == TABBY_PLAYER_ERR_POSITION, "%s: seek gave %d", files[i], e);
					continue;
				}
				tries++;
				tabby_player_position(p, &pos);
				CHECK(pos.frames == 0, "%s: %lu frames after a seek", files[i], (unsigned long)pos.frames);
				if (orders[o] >= 240)
					continue;
				if (tabby_player_render(p, buf, 1, TABBY_PLAYER_FLOAT) == 1) {
					tabby_player_position(p, &pos);
					CHECK(pos.order == o && pos.row == row, "%s: mode %d to %d/%d landed at %d/%d", files[i], m, o,
						row, pos.order, pos.row);
				}
				if (modes[m] == TABBY_SEEK_PLAYTHROUGH && e == TABBY_PLAYER_OK && o == 0) {
					/* the section offset is the frame where the row first plays */
					uint64_t at = 0;
					struct tabby_player_position r;

					tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
					while (at <= pos.section_offset && tabby_player_render(q, buf, 1, TABBY_PLAYER_FLOAT) == 1) {
						tabby_player_position(q, &r);
						if (r.order == o && r.row == row)
							break;
						at++;
					}
					CHECK(at == pos.section_offset, "%s: section offset %lu, first played at %lu", files[i],
						(unsigned long)pos.section_offset, (unsigned long)at);
				}
			}
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
}

/* ------------------------------------------------------------------------ */
/* Durations: what create works out against the frames a render gives, with
 * and without backward jumps. Create plays the song once when it meets no
 * backward jump and twice otherwise, so both kinds of song have to come up. */

#define DURATION_MAX (4000 * 120)

static void durations(int n, char **files)
{
	int i, ignore, back = 0, straight = 0, differ = 0;

	for (i = 0; i < n; i++) {
		uint64_t want[2] = { 0, 0 };

		for (ignore = 0; ignore < 2; ignore++) {
			static float buf[2 * 4096];
			struct tabby_player_options po;
			tabby_player *p;
			uint64_t got = 0;
			size_t k;

			defaults(&po);
			po.rate = 4000;
			po.loops = 0;
			po.ignore_backward_jumps = ignore;
			p = player_for(files[i], &po);
			if (!p)
				break;
			want[ignore] = tabby_player_duration(p);
			if (ignore == 0) {
				if (tabby_player_it_of(p)->jumped_back)
					back++;
				else
					straight++;
			}
			if (want[ignore] <= DURATION_MAX) {
				do {
					k = tabby_player_render(p, buf, 4096, TABBY_PLAYER_FLOAT);
					got += k;
				} while (k == 4096 && got <= want[ignore]);
				CHECK(got == want[ignore], "%s: %lu frames play, the duration is %lu (ignore %d)", files[i],
					(unsigned long)got, (unsigned long)want[ignore], ignore);
			}
			tabby_player_destroy(p);
		}
		differ += want[0] != want[1];
	}
	printf("     %d songs jump back, %d don't, %d durations change without the jumps\n", back, straight, differ);
	CHECK(back && straight && differ, "durations: one kind of song never came up");
}

/* ------------------------------------------------------------------------ */
/* Speed 0 (SPEC-player-it-control 5.4): a row lasts 2^32 ticks. Creating a player, its duration and
 * a seek don't play them. */

#define ENDLESS ((uint64_t)1 << 32)

/* A song of two orders with four rows each, at the speed given. Each order's first row has the
 * effects in one string, such as "A06 T11", from channel 1 on. */
static tabby_player *song_at_speed(struct tabby_song *song, int speed, const char *fx0, const char *fx1)
{
	const char *const fx[2] = { fx0, fx1 };
	static const uint8_t orders[2] = { 0, 1 };
	struct tabby_song_options so;
	struct tabby_player_options po;
	tabby_player *p = NULL;
	tabby_edit *e;
	size_t k;
	int i;

	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	if (tabby_song_create_empty(&so, song) != TABBY_SONG_OK || tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
		return NULL;
	tabby_edit_settings(e)->tempo = 125;
	for (i = 0; i < 2; i++) {
		struct tabby_song_cell *c = tabby_edit_pattern(e, (uint32_t)i, 4, TABBY_FORM_SOURCE);

		for (k = 0; c && k < strlen(fx[i]); k += 4) {
			c[k / 4].type[1] = TABBY_CMD_IT_LETTER(fx[i][k]);
			c[k / 4].param[1] = (uint8_t)strtoul(fx[i] + k + 1, NULL, 16);
		}
	}
	if (tabby_edit_orders(e, orders, 2, TABBY_FORM_SOURCE, 0) != TABBY_SONG_OK
		|| tabby_edit_apply(e, NULL, NULL, NULL) != TABBY_SONG_OK)
		return NULL;
	/* no edit makes it 0, but a file can */
	((tabby_song_sequence *)(uintptr_t)song->sequence)->settings.speed = (uint8_t)speed;
	defaults(&po);
	po.loops = 0;
	CHECK(tabby_player_create(&p, song->sequence, &po) == TABBY_PLAYER_OK, "speed 0: create");
	return p;
}

static void speed_0(int n, char **files)
{
	static float buf[2 * 4096];
	struct tabby_song song;
	struct tabby_player_position pos;
	tabby_player *p;
	uint64_t want;
	uint32_t rate;
	int i, t, k;

	(void)n;
	(void)files;
	/* nothing sets a speed: eight endless rows */
	p = song_at_speed(&song, 0, "", "");
	CHECK(p != NULL, "speed 0: no song");
	if (!p)
		return;
	rate = tabby_player_it_of(p)->en.rate;
	CHECK(tabby_player_duration(p) == 8 * ENDLESS * it_tick_length(rate, 125), "speed 0: duration %llu",
		(unsigned long long)tabby_player_duration(p));
	for (i = 0; i < 200; i++)
		CHECK(tabby_player_render(p, buf, 4096, TABBY_PLAYER_FLOAT) == 4096, "speed 0: the song ends");
	tabby_player_position(p, &pos);
	CHECK(pos.order == 0 && pos.row == 0, "speed 0: at %d/%d", pos.order, pos.row);
	for (i = 0; i < 2; i++)
		for (k = i ? 0 : 1; k < 4; k++) {
			CHECK(tabby_player_seek(p, i, k, TABBY_SEEK_PLAYTHROUGH) == TABBY_PLAYER_SEEK_UNREACHED, "speed 0: a seek past an endless row");
			tabby_player_render(p, buf, 4096, TABBY_PLAYER_FLOAT);
			tabby_player_position(p, &pos);
			CHECK(pos.order == i && pos.row == k, "speed 0: a seek to %d/%d is at %d/%d", i, k, pos.order, pos.row);
		}
	CHECK(tabby_player_seek(p, 0, 0, TABBY_SEEK_PLAYTHROUGH) == TABBY_PLAYER_OK, "speed 0: a seek to the start");
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* the song sets one itself, so nothing is endless */
	p = song_at_speed(&song, 0, "A06", "");
	CHECK(p && tabby_player_duration(p) == 8 * 6 * it_tick_length(rate, 125), "speed 0 and A06: duration");
	CHECK(p && tabby_player_seek(p, 1, 2, TABBY_SEEK_PLAYTHROUGH) == TABBY_PLAYER_OK, "speed 0 and A06: a seek");
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* only from the second order on: that seek still has the first one's rows before it */
	p = song_at_speed(&song, 0, "", "A06");
	CHECK(p && tabby_player_duration(p) == (4 * ENDLESS + 4 * 6) * it_tick_length(rate, 125), "speed 0, then A06: duration");
	CHECK(p && tabby_player_seek(p, 1, 2, TABBY_SEEK_PLAYTHROUGH) == TABBY_PLAYER_SEEK_UNREACHED, "speed 0, then A06: a seek");
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* a tempo slide in an endless row: a step each tick up to 255, and then the same for good */
	p = song_at_speed(&song, 0, "T11", "");
	want = it_tick_length(rate, 125);
	for (t = 126; t < 255; t++)
		want += it_tick_length(rate, (uint32_t)t);
	want += (8 * ENDLESS - 130) * it_tick_length(rate, 255);
	CHECK(p && tabby_player_duration(p) == want, "speed 0 and T11: duration %llu, not %llu",
		p ? (unsigned long long)tabby_player_duration(p) : 0, (unsigned long long)want);
	tabby_player_destroy(p);
	tabby_song_release(&song);

	/* rows long enough to be skipped through, whose repeats slide the tempo again */
	for (i = 0; i < 4; i++) {
		static const char *const fx[4] = { "SE2 T01", "SE1 T11 S63", "T12 T01", "SD5 T01 T11" };
		uint64_t got = 0;
		size_t m;

		p = song_at_speed(&song, 40, fx[i], "T1F T02");
		if (!p)
			break;
		do {
			m = tabby_player_render(p, buf, 4096, TABBY_PLAYER_FLOAT);
			got += m;
		} while (m == 4096);
		CHECK(got == tabby_player_duration(p), "speed 40 and %s: %llu frames play, the duration is %llu", fx[i],
			(unsigned long long)got, (unsigned long long)tabby_player_duration(p));
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* ------------------------------------------------------------------------ */
/* Events */

static void events(int n, char **files)
{
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		tabby_event_ring *ring, *tiny;
		tabby_player *p, *plain, *full;
		uint64_t done = 0, last = 0;
		int wraps = 0, ends = 0, rows = 0;

		if (tabby_event_ring_create(&ring, 65536, NULL) != 0 || tabby_event_ring_create(&tiny, 2, NULL) != 0) {
			bad++;
			return;
		}
		defaults(&po);
		po.loops = 1;
		plain = player_for(files[i], &po);
		po.events = tiny;
		po.row_events = po.midi_events = 1;
		full = player_for(files[i], &po);
		po.events = ring;
		p = player_for(files[i], &po);
		while (p && done < 300 * 44100) {
			static int16_t a[2000], b[2000], c[2000];
			const size_t got = tabby_player_render(p, a, 1000, TABBY_PLAYER_S16);
			struct tabby_event ev;

			/* events and MIDI messages never change the output, read or not */
			CHECK(tabby_player_render(plain, b, 1000, TABBY_PLAYER_S16) == got && !memcmp(a, b, got * 4)
				&& tabby_player_render(full, c, 1000, TABBY_PLAYER_S16) == got && !memcmp(a, c, got * 4),
				"%s: events changed the output", files[i]);
			while (tabby_event_ring_pop(ring, &ev)) {
				CHECK(ev.detail <= got && ev.bytes == done + ev.detail && ev.bytes >= last,
					"%s: type %u at %lu", files[i], ev.type, (unsigned long)ev.bytes);
				last = ev.bytes;
				rows += ev.type == TABBY_EVENT_SONG_ROW;
				wraps += ev.type == TABBY_EVENT_SONG_WRAP;
				if (ev.type == TABBY_EVENT_SONG_END) {
					ends++;
					CHECK(ev.bytes == done + got, "%s: end event frame", files[i]);
				}
				if (ev.type == TABBY_EVENT_SONG_MIDI) {
					const unsigned bytes = (ev.asset >> 24) & 15;

					CHECK(bytes >= 1 && bytes <= 7 && !(ev.asset & 0x70000000u), "%s: MIDI event form", files[i]);
				}
			}
			done += got;
			if (got < 1000 || bad)
				break;
		}
		if (p && tabby_player_ended(p))
			CHECK(ends == 1 && wraps <= 1 && (rows >= 1 || !done), "%s: %d wraps, %d ends, %d rows", files[i],
				wraps, ends, rows);
		CHECK(tabby_event_ring_dropped(ring) == 0, "%s: dropped events", files[i]);
		tabby_player_destroy(p);
		tabby_player_destroy(plain);
		tabby_player_destroy(full);
		tabby_event_ring_destroy(ring);
		tabby_event_ring_destroy(tiny);
	}
}

/* ------------------------------------------------------------------------ */
/* Mute and solo */

/* With every channel muted the output is silent; after an unmute it's what
 * the song would have played, once the tails that were ringing when the
 * mute changed have died away. */
static void mute(int n, char **files)
{
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		tabby_player *p, *q;
		int calls, c, wrong = 0, loud = 0;

		defaults(&po);
		po.loops = -1;
		p = player_for(files[i], &po);
		q = player_for(files[i], &po);
		if (p && q) {
			CHECK(tabby_player_mute(p, 64, 1) == TABBY_PLAYER_ERR_ARGUMENT
				&& tabby_player_solo(p, -1, 1) == TABBY_PLAYER_ERR_ARGUMENT, "channel range");
			for (c = 0; c < 64; c++)
				tabby_player_mute(p, c, 1);
			for (calls = 0; calls < 200; calls++) {
				static int32_t a[2000], b[2000];
				const size_t got = tabby_player_render(p, a, 1000, TABBY_PLAYER_S32);
				size_t k;

				if (tabby_player_render(q, b, 1000, TABBY_PLAYER_S32) != got) {
					CHECK(0, "%s: a mute changed the length", files[i]);
					break;
				}
				for (k = 0; k < 2 * got; k++) {
					if (calls < 60)
						loud += a[k] != 0;
					if (calls >= 80)
						wrong += a[k] != b[k];
				}
				if (calls == 60) {
					for (c = 0; c < 64; c++)
						tabby_player_mute(p, c, 0);
					/* soloing everything mutes nothing */
					for (c = 0; c < 64; c++)
						tabby_player_solo(p, c, 1);
				}
				if (got < 1000)
					break;
			}
			CHECK(!loud && !wrong, "%s: %d samples while muted, %d wrong after", files[i], loud, wrong);
		}
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
}

/* ------------------------------------------------------------------------ */
/* Rebind */

static void rebind(int n, char **files)
{
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_song song, other;
		struct tabby_player_options po;
		struct counting cnt;
		struct tabby_song_allocator al;
		tabby_player *p = NULL, *q = NULL;
		int k, wrong = 0;

		if (import(files[i], &song, 0) != TABBY_SONG_OK)
			continue;
		memset(&cnt, 0, sizeof(cnt));
		al.alloc = c_alloc;
		al.free = c_free;
		al.user = &cnt;
		defaults(&po);
		po.loops = -1;
		po.allocator = &al;
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "%s: create", files[i]);
		po.allocator = NULL;
		q = player_for(files[i], &po);
		for (k = 0; k < 120 && p && q; k++) {
			static int16_t a[2 * 1500], b[2 * 1500];
			const size_t got = tabby_player_render(p, a, 1500, TABBY_PLAYER_S16);

			wrong += tabby_player_render(q, b, 1500, TABBY_PLAYER_S16) != got || memcmp(a, b, got * 4);
			/* new records every few calls; the ones before are released, and
			 * the voices playing keep reading them */
			if (k % 7 == 3 && import(files[i], &other, 0) == TABBY_SONG_OK) {
				tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
				tabby_song_release(&other);
				cnt.calls = 0;
				CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK && cnt.calls == 0, "%s: rebind", files[i]);
			}
		}
		CHECK(!wrong, "%s: a rebind changed %d calls", files[i], wrong);
		tabby_song_sequence_bind(song.sequence, NULL, NULL);
		CHECK(tabby_player_rebind(p) == TABBY_PLAYER_ERR_ARGUMENT, "%s: rebind to nothing", files[i]);
		tabby_player_destroy(p);
		tabby_player_destroy(q);
		tabby_song_release(&song);
		CHECK(cnt.live == 0, "%s: %lu bytes left", files[i], (unsigned long)cnt.live);
	}
}

/* ------------------------------------------------------------------------ */
/* Options */

static void w16(uint8_t *p, unsigned v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* An IT file in the old instrument layout: one looped 8-bit sample at a
 * constant level, and one instrument with these envelope flags (1 on,
 * 2 loop, 4 sustain) and no envelope nodes. A note plays on row 0 and is
 * released on row 8 of 16. */
static size_t empty_envelope_module(uint8_t *m, int flags)
{
	enum { TABLES = 192 + 2, INS = TABLES + 12 + 4, SMP = INS + 554, DATA = SMP + 80, PAT = DATA + 64 };
	uint8_t *p;
	int i;

	memset(m, 0, PAT + 64);
	memcpy(m, "IMPM", 4);
	w16(m + 0x20, 2);             /* orders, instruments, samples, patterns */
	w16(m + 0x22, 1);
	w16(m + 0x24, 1);
	w16(m + 0x26, 1);
	w16(m + 0x28, 0x100);         /* versions below 2.00: the old layout */
	w16(m + 0x2A, 0x100);
	w16(m + 0x2C, 0x0D);          /* stereo, instruments, linear slides */
	m[0x30] = 128;                /* global and mixing volume, speed, tempo, separation */
	m[0x31] = 48;
	m[0x32] = 6;
	m[0x33] = 125;
	m[0x34] = 128;
	memset(m + 0x40, 32, 64);     /* channel pans, volumes */
	memset(m + 0x80, 64, 64);
	m[193] = 255;                 /* order 0, then the end */
	w16(m + TABLES, INS);
	w16(m + TABLES + 4, SMP);
	w16(m + TABLES + 8, PAT);

	p = m + INS;
	memcpy(p, "IMPI", 4);
	p[17] = (uint8_t)flags;
	w16(p + 24, 2);               /* a slow fadeout: with 0 a fading note stops at once */
	for (i = 0; i < 120; i++) {
		p[64 + 2 * i] = (uint8_t)i;
		p[65 + 2 * i] = 1;
	}
	memset(p + 0x1F8, 0xFF, 50);  /* the node list ends at once */

	p = m + SMP;
	memcpy(p, "IMPS", 4);
	p[17] = 64;                   /* global volume, flags (data, loop), volume */
	p[18] = 0x11;
	p[19] = 64;
	p[46] = 1;                    /* signed */
	w16(p + 48, 64);              /* length, loop, C5 speed, data */
	w16(p + 56, 64);
	w16(p + 60, 8363);
	w16(p + 72, DATA);
	memset(m + DATA, 100, 64);

	p = m + PAT;
	w16(p, 23);
	w16(p + 2, 16);
	p += 8;
	*p++ = 0x81;                  /* row 0: C-5, instrument 1 */
	*p++ = 3;
	*p++ = 60;
	*p++ = 1;
	p += 8;                       /* rows 0..7 end */
	*p++ = 0x81;                  /* row 8: note off */
	*p++ = 1;
	*p++ = 255;
	return PAT + 8 + 23;
}

/* SPEC-player-it-voice 7.1: with the envelope on and no sustain or loop in
 * effect the note is silent from its first tick; otherwise only the
 * position moves and the volume isn't scaled */
static void empty_envelope(int n, char **files)
{
	static const int off = 960 * 6 * 8;   /* the note-off row's first frame at 48000 Hz */
	static int32_t plain[2 * 100000], buf[2 * 100000];
	int flags;

	(void)n;
	(void)files;
	for (flags = 0; flags < 8; flags++) {
		uint8_t m[1024];
		const size_t size = empty_envelope_module(m, flags);
		struct tabby_song_options so;
		struct tabby_player_options po;
		struct tabby_song song;
		tabby_player *p = NULL;
		size_t frames, k, held = 0, after = 0;

		tabby_song_options_default(&so);
		so.ruleset = TABBY_SONG_RULES_IT;
		CHECK(tabby_song_import(m, size, &so, &song) == TABBY_SONG_OK, "empty envelope: import");
		if (bad)
			return;
		CHECK(song.instruments->ins[0] && song.instruments->ins[0]->env[0].nodes == 0, "empty envelope: nodes");
		defaults(&po);
		po.rate = 48000;
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "empty envelope: create");
		tabby_song_release(&song);
		frames = tabby_player_render(p, flags ? buf : plain, 100000, TABBY_PLAYER_S32);
		tabby_player_destroy(p);
		CHECK(frames == 960 * 6 * 16, "empty envelope: %lu frames", (unsigned long)frames);
		for (k = 0; k < frames; k++) {
			const int32_t x = (flags ? buf : plain)[2 * k];

			if (k < (size_t)off)
				held += x != 0;
			else if (k >= (size_t)off + 4800)
				after += x != 0;
		}
		if ((flags & 7) == 1) {
			CHECK(!held && !after, "empty envelope, on: %lu frames sound", (unsigned long)held);
		} else {
			/* off, looped, or held in the sustain: as without an envelope */
			CHECK(held > (size_t)off - 100, "empty envelope, flags %d: %lu frames sound", flags, (unsigned long)held);
			CHECK(!flags || !memcmp(plain, buf, (size_t)off * 8), "empty envelope, flags %d: level", flags);
		}
		/* the release ends a sustain with no loop behind it */
		if (flags == 5)
			CHECK(!after, "empty envelope, sustain: %lu frames after the release", (unsigned long)after);
	}
}

/* The worked values of SPEC-player-it-mixer 3.2.3, through the mixer: one
 * frame of one voice at volume 1, placed so that it reads the four points */
static void gaussian(int n, char **files)
{
	static const struct {
		uint32_t f;
		int bits16;
		int16_t x[4];
		int32_t v;
	} worked[] = {
		{ 0x00000000u, 1, { 1000, -2000, 3000, -4000 }, -809 },
		{ 0x80000000u, 1, { 1000, -2000, 3000, -4000 }, 453 },
		{ 0xFFFFFFFFu, 1, { 1000, -2000, 3000, -4000 }, 1218 },
		{ 0x40000000u, 1, { 32767, 32767, 32767, 32767 }, 32639 },
		{ 0x40000000u, 1, { -32768, -32768, -32768, -32768 }, -32640 },
		{ 0x80000000u, 0, { 10, -20, 30, -40 }, 1160 },
	};
	struct tabby_player_options po;
	size_t i, k;

	(void)n;
	(void)files;
	for (i = 0; i < sizeof(worked) / sizeof(worked[0]); i++) {
		uint8_t m[1024];
		const size_t size = empty_envelope_module(m, 0);
		struct tabby_song_options so;
		struct tabby_song song;
		struct tabby_song_sample *S;
		tabby_player *p = NULL;
		struct it_player *ip;
		struct it_voice *v;
		int32_t work[2];

		/* any module with a sample will do; its points are replaced */
		tabby_song_options_default(&so);
		so.ruleset = TABBY_SONG_RULES_IT;
		CHECK(tabby_song_import(m, size, &so, &song) == TABBY_SONG_OK, "gaussian: import");
		if (bad)
			return;
		defaults(&po);
		po.interpolation = TABBY_INTERP_GAUSSIAN;
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "gaussian: create");
		S = &song.bank->samples[0];
		S->flags = worked[i].bits16 ? TABBY_SAMPLE_16BIT : 0;
		S->length = 16;               /* within the 64 bytes there are */
		for (k = 0; k < 4; k++) {
			if (worked[i].bits16)
				((int16_t *)S->data)[k + 4] = worked[i].x[k];
			else
				((int8_t *)S->data)[k + 4] = (int8_t)worked[i].x[k];
		}
		ip = tabby_player_it_of(p);
		v = &ip->v[0];
		v->smp = 1;
		v->has_data = 1;
		v->plen = 16;
		v->pos = ((int64_t)5 << 32) | worked[i].f;
		v->inc = (int64_t)1 << 32;
		v->cur[0] = v->cur[1] = 1;
		ip->mixlist[0] = 0;
		ip->nmix = 1;
		it_mix_piece(&ip->en, ip->mixlist, ip->nmix, work, 1);
		CHECK(work[0] == worked[i].v && work[1] == worked[i].v, "gaussian: value %lu is %d, not %d", (unsigned long)i,
			(int)work[0], (int)worked[i].v);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

static void options(int n, char **files)
{
	struct tabby_player_options po, base;
	struct tabby_song song;
	tabby_player *p = NULL;
	static int16_t buf[2 * 4096];
	int i;

	for (i = 0; i < n && import(files[i], &song, 0) != TABBY_SONG_OK; i++)
		;
	if (i == n) {
		bad++;
		return;
	}
	defaults(&base);
#define REFUSED(change) do { \
		po = base; \
		change; \
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_ERR_ARGUMENT && !p, #change); \
	} while (0)
	REFUSED(po.rate = 3999);
	REFUSED(po.rate = 192001);
	REFUSED(po.channels = 3);
	REFUSED(po.loops = -2);
	REFUSED(po.interpolation = 5);
	REFUSED(po.interpolation = -1);
	REFUSED(po.voice_limit = 3);
	REFUSED(po.voice_limit = 257);
	REFUSED(po.voice_limit = -1);
#undef REFUSED
	CHECK(tabby_player_create(&p, song.sequence, &base) == TABBY_PLAYER_OK, "create");
	for (i = 0; i < 200 && p; i++) {
		po = base;
		po.rate = 8000 + 611 * (unsigned)i;
		po.interpolation = i % 5;
		po.ramping = i & 1;
		po.surround = (i >> 1) & 1;
		po.ignore_backward_jumps = (i >> 2) & 1;
		po.loops = -1;
		po.voice_limit = i % 3 ? 4 + i : 0;
		CHECK(tabby_player_set_options(p, &po) == TABBY_PLAYER_OK, "set_options");
		tabby_player_render(p, buf, 1 + (size_t)(i * 37) % 4096, TABBY_PLAYER_S16);
	}
	po.channels = 1;
	CHECK(tabby_player_set_options(p, &po) == TABBY_PLAYER_ERR_ARGUMENT, "channel change");
	po = base;
	po.tracker_mute = 1;
	CHECK(tabby_player_set_options(p, &po) == TABBY_PLAYER_ERR_ARGUMENT, "tracker_mute change");
	po = base;
	po.tracker_compat = 1;
	CHECK(tabby_player_set_options(p, &po) == TABBY_PLAYER_ERR_ARGUMENT, "tracker_compat change");
	tabby_player_destroy(p);
	base.playthrough = 0;
	CHECK(tabby_player_create(&p, song.sequence, &base) == TABBY_PLAYER_OK
		&& tabby_player_seek(p, 0, 0, TABBY_SEEK_PLAYTHROUGH) == TABBY_PLAYER_ERR_ARGUMENT, "no play-through");
	CHECK(tabby_player_duration(p) > 0, "duration");
	tabby_player_destroy(p);
	tabby_song_release(&song);
}

/* ------------------------------------------------------------------------ */
/* Saved states */

#define ST_CALL 300
#define ST_CMP 200           /* calls compared after a save point */

static uint32_t fnv(uint32_t h, const uint8_t *d, size_t n)
{
	while (n--)
		h = (h ^ *d++) * 0x01000193u;
	return h;
}

/* Makes a changed state's check good again */
static void reseal(uint8_t *s, size_t size)
{
	const uint32_t h = fnv(fnv(0x811C9DC5u, s, 36), s + 40, size - 40);
	int i;

	for (i = 0; i < 4; i++)
		s[36 + i] = (uint8_t)(h >> (8 * i));
}

static uint8_t *save(const tabby_player *p, size_t *size)
{
	uint8_t *s;

	*size = tabby_player_save_state(p, NULL, 0);
	s = malloc(*size ? *size : 1);
	if (!s || !*size || tabby_player_save_state(p, s, *size) != *size) {
		free(s);
		return NULL;
	}
	return s;
}

static size_t largest;

static void state_point(const char *name, const struct tabby_player_options *po, const float *whole, int k,
	const char *other)
{
	static float buf[2 * ST_CALL * ST_CMP];
	const float *want = whole + 2 * (size_t)ST_CALL * (size_t)k;
	const size_t frames = (size_t)ST_CALL * ST_CMP, bytes = frames * 8;
	struct tabby_player_options po2 = *po;
	tabby_player *b = player_for(name, po), *f, *o;
	struct tabby_player_position pb, pf;
	size_t size, size2, j;
	uint8_t *s, *before;
	uint64_t mb = 0;

	for (j = 0; j < (size_t)k; j++)
		tabby_player_render(b, buf, ST_CALL, TABBY_PLAYER_FLOAT);
	s = save(b, &size);
	CHECK(s, "%s: save at %d", name, k);
	if (!s) {
		tabby_player_destroy(b);
		return;
	}
	if (size > largest)
		largest = size;
	CHECK(tabby_player_save_state(b, s, size - 1) == size, "%s: a small buffer's size", name);

	/* a fresh player at another rate takes the state and its rate */
	po2.rate = 22050;
	f = player_for(name, &po2);
	CHECK(tabby_player_load_state(f, s, size) == TABBY_PLAYER_OK, "%s: load at %d", name, k);
	tabby_player_position(b, &pb);
	tabby_player_position(f, &pf);
	CHECK(!memcmp(&pb, &pf, sizeof(pb)) && tabby_player_duration(b) == tabby_player_duration(f)
		&& tabby_player_ended(b) == tabby_player_ended(f), "%s: position after a load", name);
	CHECK(render_float(f, buf, ST_CMP, ST_CALL) == frames && !memcmp(buf, want, bytes), "%s: exact at %d", name, k);
	CHECK(render_float(b, buf, ST_CMP, ST_CALL) == frames && !memcmp(buf, want, bytes), "%s: undisturbed at %d",
		name, k);
	CHECK(tabby_player_load_state(b, s, size) == TABBY_PLAYER_OK && render_float(b, buf, ST_CMP, ST_CALL) == frames
		&& !memcmp(buf, want, bytes), "%s: reload at %d", name, k);

	/* refusals change nothing */
	before = save(b, &size2);
#define REFUSE(player, st, n, what) \
	CHECK(tabby_player_load_state(player, st, n) == TABBY_PLAYER_ERR_STATE, "%s: %s accepted", name, what)
	for (j = 0; j < size; j += size > 800 ? size / 400 : 1) {
		s[j] ^= (uint8_t)(1u << (j & 7));
		REFUSE(b, s, size, "a flipped bit");
		s[j] ^= (uint8_t)(1u << (j & 7));
	}
	for (j = 0; j < size; j += 1 + size / 50)
		REFUSE(b, s, j, "a short state");
	REFUSE(b, s, size - 1, "a state one byte short");
	CHECK(tabby_player_load_state(b, NULL, size) == TABBY_PLAYER_ERR_ARGUMENT, "NULL state");
	o = player_for(other, po);
	if (o)
		REFUSE(o, s, size, "another song's state");
	tabby_player_destroy(o);
	{
		struct tabby_song song;
		int data = 0;
		uint32_t i;

		if (import(name, &song, 1) == TABBY_SONG_OK) {
			const struct tabby_song_bank *full = tabby_player_it_of(b)->recs[0].bank;

			for (i = 0; i < full->count; i++)
				data |= full->samples[i].data != NULL;
			o = NULL;
			CHECK(tabby_player_create(&o, song.sequence, po) == TABBY_PLAYER_OK, "structure-only create");
			if (data)
				REFUSE(o, s, size, "a full song's state in a structure-only player");
			tabby_player_destroy(o);
			tabby_song_release(&song);
		}
	}
	{
		size_t size3;
		uint8_t *after = save(b, &size3);

		CHECK(before && after && size2 == size3 && !memcmp(before, after, size2), "%s: a refusal changed the player",
			name);
		free(after);
	}
	free(before);

	/* mute and solo travel with the state */
	tabby_player_mute(b, 3, 1);
	tabby_player_solo(b, 9, 1);
	free(s);
	s = save(b, &size);
	CHECK(s && tabby_player_load_state(f, s, size) == TABBY_PLAYER_OK, "load with a mute");
	mb = tabby_player_it_of(b)->en.muted;
	CHECK(mb == ~((uint64_t)1 << 9) && tabby_player_it_of(f)->en.muted == mb, "mute and solo");
	free(s);
	tabby_player_destroy(b);
	tabby_player_destroy(f);
}

/* The next file after i that isn't the same song under another name */
static const char *another_song(int n, char **files, int i)
{
	size_t size = 0, size2 = 0;
	void *a = read_file(files[i], &size), *b = NULL;
	int j, same = 1;

	for (j = 1; same && j < n; j++) {
		free(b);
		b = read_file(files[(i + j) % n], &size2);
		same = a && b && size == size2 && !memcmp(a, b, size);
	}
	free(a);
	free(b);
	CHECK(!same, "%s: no other song to load its state", files[i]);
	return files[(i + j - 1) % n];
}

static void states(int n, char **files)
{
	static const int points[] = { 0, 1, 40, 321, 700 };
	const size_t calls = 700 + ST_CMP;
	float *whole = malloc(calls * ST_CALL * 8);
	int i, tested = 0;
	size_t k;

	for (i = 0; whole && i < n; i++) {
		struct tabby_player_options po;
		tabby_player *p;
		const char *other;
		size_t got;

		defaults(&po);
		po.rate = 48000;
		po.loops = -1;
		p = player_for(files[i], &po);
		if (!p)
			continue;
		got = render_float(p, whole, calls, ST_CALL);
		tabby_player_destroy(p);
		if (got < calls * ST_CALL)
			continue;
		tested++;
		other = another_song(n, files, i);
		for (k = 0; k < sizeof(points) / sizeof(points[0]); k++)
			state_point(files[i], &po, whole, points[k], other);

		/* saved during a seek's declick, and with the MIDI log on */
		{
			tabby_player *a = player_for(files[i], &po), *b;
			static float x[2 * 5000], y[2 * 5000];
			size_t size;
			uint8_t *s;

			render_float(a, x, 1, 4999);
			tabby_player_seek(a, 0, 7, TABBY_SEEK_PLAYTHROUGH);
			render_float(a, x, 1, 60);
			s = save(a, &size);
			po.midi_events = 1;
			b = player_for(files[i], &po);
			CHECK(s && tabby_player_load_state(b, s, size) == TABBY_PLAYER_OK
				&& render_float(a, x, 5, 1000) == render_float(b, y, 5, 1000) && !memcmp(x, y, sizeof(x)),
				"%s: a state inside a declick", files[i]);
			free(s);
			tabby_player_destroy(a);
			tabby_player_destroy(b);
		}
	}
	CHECK(tested > 0, "no songs long enough");
	free(whole);
	if (!bad)
		printf("     %d songs, largest state %lu bytes\n", tested, (unsigned long)largest);
}

/* ------------------------------------------------------------------------ */
/* States and edited songs (SPEC-player-it-seek 5.8). The edits are made on
 * the imported song before its player exists. */

static uint8_t *state_at(const char *name, struct tabby_player_options *po, size_t frames, size_t *size)
{
	tabby_player *p = player_for(name, po);
	static float buf[2 * 512];
	uint8_t *s = NULL;

	while (p && frames) {
		const size_t n = frames < 512 ? frames : 512;

		if (tabby_player_render(p, buf, n, TABBY_PLAYER_FLOAT) < n)
			break;
		frames -= n;
	}
	if (p && !frames)
		s = save(p, size);
	tabby_player_destroy(p);
	return s;
}

static void edits(int n, char **files)
{
	int i, used[8] = { 0 };

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		struct tabby_song song;
		tabby_player *p, *ref;
		const struct it_player *ip;
		size_t size = 0;
		uint8_t *s;
		int k, voice = -1;
		uint32_t playing, order, smp = 0;

		defaults(&po);
		po.loops = -1;
		s = state_at(files[i], &po, 12345, &size);
		ref = player_for(files[i], &po);
		if (!s || !ref || tabby_player_load_state(ref, s, size) != TABBY_PLAYER_OK) {
			free(s);
			tabby_player_destroy(ref);
			continue;
		}
		ip = tabby_player_it_of(ref);
		playing = ip->cur_pattern;
		order = ip->cur_order;
		for (k = 0; k < IT_VOICES; k++)
			if (ip->v[k].has_data && voice < 0) {
				voice = k;
				smp = ip->v[k].smp;
			}

#define OPEN() do { \
		p = NULL; \
		CHECK(import(files[i], &song, 0) == TABBY_SONG_OK, "import"); \
	} while (0)
#define LOAD() (tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK \
		? tabby_player_load_state(p, s, size) : -100)
#define CLOSE() do { \
		tabby_player_destroy(p); \
		tabby_song_release(&song); \
	} while (0)

		/* another song identity, and none */
		OPEN();
		song.sequence->settings.identity = 12;
		CHECK(LOAD() == TABBY_PLAYER_ERR_STATE, "%s: another identity", files[i]);
		CLOSE();

		/* the playing pattern lost a row; a 669 pattern of 32 or fewer plays 32
		 * rows either way */
		OPEN();
		if (playing < song.sequence->pattern_slots && song.sequence->patterns
		    && song.sequence->patterns[playing].rows
			> (song.sequence->profile.format == TABBY_SONG_FORMAT_669 ? 32 : 1)) {
			song.sequence->patterns[playing].rows--;
			CHECK(LOAD() == TABBY_PLAYER_ERR_STATE, "%s: the playing pattern's rows", files[i]);
			used[0]++;
		}
		CLOSE();

		/* an order inserted at the start: everything moves up by one */
		OPEN();
		if (song.sequence->orders[254] == 255) {
			memmove(song.sequence->orders + 1, song.sequence->orders, 254);
			song.sequence->orders[0] = 254;
			song.sequence->order_length++;
			CHECK(LOAD() == TABBY_PLAYER_OK, "%s: an inserted order", files[i]);
			ip = tabby_player_it_of(p);
			/* the restart rewrite of some formats rearranges the list further */
			if (tabby_player_it_of(ref)->order_count > order
			    && ip->order_count == tabby_player_it_of(ref)->order_count + 1
			    && !memcmp(ip->itr.orders + 1, tabby_player_it_of(ref)->itr.orders, ip->order_count - 1)) {
				const struct it_player *rp = tabby_player_it_of(ref);
				const uint32_t from = rp->rec.row_at[order], to = ip->rec.row_at[order + 1];

				CHECK(ip->cur_order == order + 1 && ip->reported_order == rp->reported_order + 1,
					"%s: the playing order after an insert", files[i]);
				for (k = 0; k < (int)(rp->rec.row_at[order + 1] - from); k++)
					CHECK(((rp->rec.bits[(from + k) >> 3] >> ((from + k) & 7)) & 1)
						== ((ip->rec.bits[(to + k) >> 3] >> ((to + k) & 7)) & 1), "%s: moved record row %d",
						files[i], k);
				used[1]++;
			}
		}
		CLOSE();

		if (voice >= 0) {
			struct tabby_song_sample *S;
			uint32_t keep;

			/* a voice's sample cut short, and then lost altogether */
			OPEN();
			S = &song.bank->samples[smp - 1];
			keep = S->length;
			S->length = 1;
			CHECK(LOAD() == TABBY_PLAYER_OK, "%s: a shorter sample", files[i]);
			ip = tabby_player_it_of(p);
			if (tabby_player_it_of(ref)->v[voice].plen > 1)
				CHECK(!ip->v[voice].has_data && !ip->v[voice].plen && !ip->v[voice].tail[0], "%s: still playing",
					files[i]);
			S->length = keep;
			CLOSE();
			OPEN();
			keep = song.bank->count;
			song.bank->count = smp - 1;
			k = LOAD();
			ip = p ? tabby_player_it_of(p) : NULL;
			if (k == TABBY_PLAYER_OK) {
				static float buf[2 * 512];

				CHECK(!ip->v[voice].has_data && !ip->v[voice].plen, "%s: a removed sample plays", files[i]);
				tabby_player_render(p, buf, 512, TABBY_PLAYER_FLOAT);
				used[2]++;
			}
			tabby_player_destroy(p);
			p = NULL;
			song.bank->count = keep;
			CLOSE();

			/* A sample that no voice plays or names changes nothing in the next frames. A tick
			 * can start in them, so the voices count at both ends. */
			OPEN();
			{
				static float a[2 * 64], b[2 * 64];
				static uint8_t in_use[65536];
				int end;

				memset(in_use, 0, sizeof(in_use));
				for (end = 0; end < 2; end++) {
					for (k = 0; k < IT_VOICES; k++) {
						const struct it_voice *v = &tabby_player_it_of(ref)->v[k];

						in_use[v->smp & 65535] = 1;
						in_use[v->lastins & 65535] = 1;
					}
					if (!end)
						tabby_player_render(ref, b, 64, TABBY_PLAYER_FLOAT);
				}
				for (keep = 0; keep < song.bank->count && in_use[(keep + 1) & 65535]; keep++)
					;
				if (keep < song.bank->count) {
					song.bank->samples[keep].volume = 1;
					CHECK(LOAD() == TABBY_PLAYER_OK, "%s: an edited spare sample", files[i]);
					tabby_player_render(p, a, 64, TABBY_PLAYER_FLOAT);
					CHECK(!memcmp(a, b, sizeof(a)), "%s: a spare sample changed the output", files[i]);
					used[3]++;
				}
			}
			CLOSE();
		}
		free(s);
		tabby_player_destroy(ref);
	}
	CHECK(used[0] && used[1] && used[2] && used[3], "edits not reached: %d %d %d %d", used[0], used[1], used[2], used[3]);
}

/* ------------------------------------------------------------------------ */
/* Out of memory */

static void oom(int n, char **files)
{
	unsigned long sweeps = 0;
	int i;

	for (i = 0; i < n; i++) {
		struct tabby_song song;
		struct counting c;
		struct tabby_song_allocator a;
		struct tabby_player_options po;
		unsigned long total;
		tabby_player *p;
		static float buf[2 * 1000];
		size_t size;
		uint8_t *s;

		if (import(files[i], &song, 0) != TABBY_SONG_OK)
			continue;
		memset(&c, 0, sizeof(c));
		a.alloc = c_alloc;
		a.free = c_free;
		a.user = &c;
		defaults(&po);
		po.allocator = &a;
		CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "%s: create", files[i]);
		CHECK(tabby_player_bytes(p) == c.live, "%s: bytes", files[i]);
		total = c.calls;
		/* nothing after create allocates */
		tabby_player_render(p, buf, 1000, TABBY_PLAYER_FLOAT);
		tabby_player_seek(p, 0, 9, TABBY_SEEK_PLAYTHROUGH);
		tabby_player_seek(p, 0, 3, TABBY_SEEK_CUT);
		tabby_player_render(p, buf, 1000, TABBY_PLAYER_FLOAT);
		s = save(p, &size);
		CHECK(s && tabby_player_load_state(p, s, size) == TABBY_PLAYER_OK, "%s: state", files[i]);
		free(s);
		po.rate = 32000;
		CHECK(tabby_player_set_options(p, &po) == TABBY_PLAYER_OK && c.calls == total, "%s: a later allocation",
			files[i]);
		tabby_player_destroy(p);
		for (c.fail_at = 1; c.fail_at <= total; c.fail_at++) {
			c.calls = 0;
			CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_ERR_NOMEM && !p && !c.live,
				"%s: allocation %lu", files[i], c.fail_at);
			sweeps++;
		}
		tabby_song_release(&song);
	}
	if (!bad)
		printf("     %lu creates failed in turn\n", sweeps);
}

/* ------------------------------------------------------------------------ */
/* Fuzz */

static uint32_t rnd = 12345;

static uint32_t draw(void)
{
	rnd = rnd * 1103515245u + 12345u;
	return rnd >> 4;
}

/* Renders about frames frames with seeks, option changes, states and mutes
 * along the way */
static void exercise(tabby_player *p, const struct tabby_player_options *base, size_t frames)
{
	static float buf[2 * 4096];
	struct tabby_player_options po = *base;
	size_t done = 0;

	while (done < frames) {
		const size_t n = 1 + draw() % 4096;
		size_t got;

		switch (draw() % 12) {
		case 0:
			tabby_player_seek(p, (int)(draw() % 8), (int)(draw() % 70), (int)(draw() % 4));
			break;
		case 1:
			tabby_player_mute(p, (int)(draw() % 64), (int)(draw() & 1));
			if (base->tracker_mute && draw() % 4 == 0)
				tabby_player_solo(p, (int)(draw() % 8), (int)(draw() & 1));
			break;
		case 2:
			po.rate = 4000 + draw() % 188000;
			po.interpolation = (int)(draw() % 5);
			po.ramping = (int)(draw() & 1);
			po.voice_limit = draw() & 1 ? 4 + (int)(draw() % 12) : 0;
			tabby_player_set_options(p, &po);
			break;
		case 3: {
			size_t size;
			uint8_t *s = save(p, &size);

			CHECK(s && tabby_player_load_state(p, s, size) == TABBY_PLAYER_OK, "fuzz: own state refused");
			free(s);
			break;
		}
		default:
			break;
		}
		memset(buf, 0, sizeof(buf));
		got = tabby_player_render(p, buf, n, (int)(draw() % 4));
		done += n;
		if (got < n)
			tabby_player_seek(p, 0, 0, TABBY_SEEK_CUT);
	}
}

static int fuzz_run(const char *name, const uint8_t *data, size_t size, int variant)
{
	struct counting c;
	struct tabby_song_allocator a;
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_event_ring *ring = NULL;
	tabby_player *p = NULL;
	int e, played = 0;

	memset(&c, 0, sizeof(c));
	c.ceiling = (size_t)16 << 20;
	a.alloc = c_alloc;
	a.free = c_free;
	a.user = &c;
	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	so.allocator = &a;
	if (tabby_song_import(data, size, &so, &song) != TABBY_SONG_OK)
		return 0;
	tabby_event_ring_create(&ring, 64, NULL);
	defaults(&po);
	po.channels = (variant & 1) ? 1 : 2;
	po.loops = (variant & 2) ? -1 : 0;
	po.interpolation = variant % 5;
	po.ignore_backward_jumps = (variant >> 4) & 1;
	po.tracker_mute = variant % 3 == 0;
	po.tracker_compat = (variant >> 1) & 1;
	po.midi_events = 1;
	po.events = ring;
	po.allocator = &a;
	e = tabby_player_create(&p, song.sequence, &po);
	tabby_song_release(&song);
	if (e == TABBY_PLAYER_OK) {
		played = 1;
		exercise(p, &po, 44100);
		tabby_player_destroy(p);
	}
	CHECK(e == TABBY_PLAYER_OK || e == TABBY_PLAYER_ERR_NOMEM, "%s: create gave %d", name, e);
	CHECK(c.live == 0, "%s: %lu bytes left", name, (unsigned long)c.live);
	tabby_event_ring_destroy(ring);
	return played;
}

/* 4 cuts and 8 copies with 1 to 8 random bytes changed */
static void fuzz(int n, char **files)
{
	unsigned long played = 0;
	int i, k;

	for (i = 0; i < n && !bad; i++) {
		size_t size = 0;
		uint8_t *d = read_file(files[i], &size), *copy = malloc(size ? size : 1);

		for (k = 0; d && copy && k < 4; k++)
			played += (unsigned long)fuzz_run(files[i], d, size - size * (size_t)k / 8, k * 5);
		for (k = 0; d && copy && size && k < 8; k++) {
			int m;

			memcpy(copy, d, size);
			for (m = 0; m < 1 + k % 8; m++) {
				const uint32_t at = draw();

				copy[at % size] = (uint8_t)draw();
			}
			played += (unsigned long)fuzz_run(files[i], copy, size, k + 3);
		}
		free(copy);
		free(d);
	}
	if (!bad)
		printf("     %d files, %lu damaged songs played\n", n, played);
}

/* States with 1 to 4 random bytes changed and a good check: refused, or
 * loaded and played without harm */
static void fuzz_states(int n, char **files)
{
	unsigned long loaded = 0, refused = 0;
	int i, k;

	for (i = 0; i < n && !bad; i++) {
		struct tabby_player_options po;
		tabby_player *p;
		size_t size = 0;
		uint8_t *s, *copy;

		defaults(&po);
		po.loops = -1;
		po.tracker_compat = i & 1;
		s = state_at(files[i], &po, 7777, &size);
		p = player_for(files[i], &po);
		copy = malloc(size ? size : 1);
		for (k = 0; s && p && copy && k < 60; k++) {
			int m;

			memcpy(copy, s, size);
			for (m = 0; m < 1 + k % 4; m++) {
				const uint32_t at = draw();

				copy[40 + at % (size - 40)] = (uint8_t)draw();
			}
			reseal(copy, size);
			if (tabby_player_load_state(p, copy, size) == TABBY_PLAYER_OK) {
				static float buf[2 * 4096];

				loaded++;
				tabby_player_render(p, buf, 4096, TABBY_PLAYER_S16);
				tabby_player_render(p, buf, 4096, TABBY_PLAYER_FLOAT);
			} else {
				refused++;
			}
		}
		free(copy);
		free(s);
		tabby_player_destroy(p);
	}
	if (!bad)
		printf("     %lu damaged states loaded, %lu refused\n", loaded, refused);
}

/* ------------------------------------------------------------------------ */
/* Tracker mute (SPEC-player-it-control 9.7) */

#define ALL (~(uint64_t)0)
#define BIT(c) ((uint64_t)1 << (c))

/* Whether every voice has the muted flag its channel's setting asks for */
static int flags_follow(const struct it_player *ip)
{
	int i;

	for (i = 0; i < IT_VOICES; i++) {
		const int c = i < IT_CHANNELS ? i : ip->v[i].owner - 1;

		if (c >= 0 && ((ip->mutes >> c) & 1) != ((ip->v[i].flags & IT_F_MUTED) != 0))
			return 0;
	}
	return 1;
}

static void solo_steps(tabby_player *p, const char *name)
{
	struct it_player *ip = tabby_player_it_of(p);
	const int c = 5, other = 9;
	uint64_t file;
	int k;

	for (k = 0; k < 64; k++)
		CHECK(((ip->mutes >> k) & 1) == (ip->q->channels[k].flags & TABBY_CHANNEL_MUTED), "%s: channel %d at the start",
			name, k);
	CHECK(ip->remembered == ip->mutes, "%s: remembered at the start", name);
	/* as if the file muted the channel */
	tabby_player_mute(p, c, 1);
	ip->remembered |= BIT(c);
	file = ip->mutes;

#define IS(want, what) CHECK(ip->mutes == (want) && flags_follow(ip), "%s: %s", name, what)
	tabby_player_solo(p, c, 1);
	IS(~BIT(c), "solo");
	tabby_player_solo(p, c, 1);
	tabby_player_solo(p, other, 0);
	IS(~BIT(c), "solo again, and undo on a channel that isn't soloed");
	tabby_player_solo(p, c, 0);
	IS(file & ~BIT(c), "undo");
	/* a mute by hand isn't remembered */
	tabby_player_mute(p, 3, 1);
	tabby_player_solo(p, c, 1);
	tabby_player_solo(p, c, 0);
	IS(file & ~BIT(c), "undo after a mute by hand");
	tabby_player_solo(p, c, 1);
	tabby_player_solo(p, other, 1);
	IS(~BIT(other), "solo another");
	tabby_player_solo(p, other, 0);
	IS(file & ~BIT(c) & ~BIT(other), "and undo it");
	for (k = 0; k < 64; k++)
		tabby_player_mute(p, k, k != 2);
	tabby_player_solo(p, 2, 0);
	IS(file & ~BIT(c) & ~BIT(other) & ~BIT(2), "every other channel muted by hand is a solo");
#undef IS
}

static int32_t decay_step(int32_t t)
{
	return t > 0 ? (int32_t)(((int64_t)t + 255) >> 8) : t >> 8;
}

/* Renders n frames with every sounding channel muted, and returns how many samples were heard. In
 * the first tick's first frame, for which first is set, that's a step of the shared tail's decay
 * and one of the tail of each voice that stopped there, which joins the shared one. After it
 * there's only the shared tail, which left keeps from call to call. */
static unsigned long muted_call(tabby_player *p, int32_t left[2], int first, size_t n, const char *name)
{
	static int32_t buf[2 * 4096], tail[IT_VOICES][2];
	struct it_player *ip = tabby_player_it_of(p);
	unsigned long heard = 0;
	size_t got, f;
	int k, v;

	if (first) {
		n = 1;
		left[0] = ip->en.dry[0];
		left[1] = ip->en.dry[1];
		for (v = 0; v < IT_VOICES; v++)
			memcpy(tail[v], ip->v[v].tail, sizeof(tail[v]));
	}
	got = tabby_player_render(p, buf, n, TABBY_PLAYER_S32);
	for (f = 0; f < got; f++)
		for (k = 0; k < 2; k++) {
			uint32_t want = (uint32_t)decay_step(left[k]);

			left[k] -= decay_step(left[k]);
			for (v = 0; first && v < IT_VOICES; v++)
				if (!ip->v[v].plen) {
					want += (uint32_t)decay_step(tail[v][k]);
					left[k] = (int32_t)((uint32_t)left[k] + (uint32_t)tail[v][k]
						- (uint32_t)decay_step(tail[v][k]));
				}
			if (buf[2 * f + (size_t)k] != (int32_t)(want * 32)) {
				CHECK(0, "%s: %ld heard while muted%s, frame %d, not %ld", name, (long)buf[2 * f + (size_t)k],
					first ? ", as the mute takes effect" : "", (int)f, (long)(int32_t)(want * 32));
				return heard;
			}
			heard += want != 0;
		}
	CHECK(!got || (ip->en.dry[0] == left[0] && ip->en.dry[1] == left[1]), "%s: the shared tail", name);
	return heard;
}

static void tracker_mute(int n, char **files)
{
	static const int modes[] = { TABBY_SEEK_RESET, TABBY_SEEK_KEEP, TABBY_SEEK_CUT, TABBY_SEEK_PLAYTHROUGH };
	static int32_t a[2 * 4096], b[2 * 4096];
	int i, k, c, silent = 0, within = 0;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		struct it_player *ip, *iq;
		tabby_player *p, *q, *r;
		uint8_t *s, *t;
		size_t size = 0, other = 0, got;
		uint64_t mutes;
		int32_t left[2] = { 0, 0 };

		defaults(&po);
		po.loops = -1;
		p = player_for(files[i], &po);
		if (!p)
			continue;
		po.tracker_mute = 1;
		q = player_for(files[i], &po);
		if (!q) {
			tabby_player_destroy(p);
			continue;
		}
		ip = tabby_player_it_of(p);
		iq = tabby_player_it_of(q);

		/* the option by itself, and a mute that's undone inside a tick, change
		 * nothing */
		for (k = 0; k < 40; k++) {
			got = tabby_player_render(p, a, 700, TABBY_PLAYER_S32);
			CHECK(tabby_player_render(q, b, 700, TABBY_PLAYER_S32) == got && !memcmp(a, b, got * 8),
				"%s: tracker_mute alone changes the render", files[i]);
			if (iq->frames_left > 2) {
				const size_t part = iq->frames_left / 2 < 100 ? iq->frames_left / 2 : 100;
				const uint64_t was = iq->mutes, remembered = iq->remembered;

				for (c = 0; c < 64; c++)
					tabby_player_mute(q, c, !((was >> c) & 1));
				tabby_player_render(p, a, part, TABBY_PLAYER_S32);
				tabby_player_render(q, b, part, TABBY_PLAYER_S32);
				CHECK(!memcmp(a, b, part * 8), "%s: a mute is heard before the next tick", files[i]);
				for (c = 0; c < 64; c++)
					tabby_player_mute(q, c, (int)((was >> c) & 1));
				iq->remembered = remembered;
				within++;
			}
			if (got < 700)
				break;
		}

		/* everything muted: the tick plays out, then only tails are left */
		for (c = 0; c < 64; c++)
			tabby_player_mute(q, c, 1);
		CHECK(iq->mutes == ALL && flags_follow(iq), "%s: flags", files[i]);
		while (iq->frames_left && !tabby_player_ended(q)) {
			const size_t part = iq->frames_left < 512 ? iq->frames_left : 512;

			tabby_player_render(p, a, part, TABBY_PLAYER_S32);
			tabby_player_render(q, b, part, TABBY_PLAYER_S32);
			CHECK(!memcmp(a, b, part * 8), "%s: the tick doesn't play out", files[i]);
		}
		for (k = 0; k < 31; k++) {
			const size_t part = k ? 512 : 1;

			silent += !muted_call(q, left, !k, part, files[i]);
			tabby_player_render(p, a, part, TABBY_PLAYER_S32);
			CHECK(ip->cur_order == iq->cur_order && ip->cur_row == iq->cur_row && ip->frames_left == iq->frames_left
				&& ip->en.t.speed == iq->en.t.speed && ip->en.tempo == iq->en.tempo, "%s: the song moves differently",
				files[i]);
		}

		/* every seek keeps the settings */
		for (c = 0; c < 64; c++)
			tabby_player_mute(q, c, (int)(draw() & 1));
		mutes = iq->mutes;
		for (k = 0; k < 6; k++) {
			tabby_player_seek(q, 0, k < 4 ? 1 : 0, modes[k % 4]);
			tabby_player_render(q, b, 1000, TABBY_PLAYER_S32);
			CHECK(iq->mutes == mutes && flags_follow(iq), "%s: seek %d", files[i], modes[k % 4]);
		}
		tabby_player_stop(q);
		CHECK(iq->mutes == mutes && flags_follow(iq), "%s: stop", files[i]);

		/* a state keeps both settings, and fits only this kind of player */
		tabby_player_seek(q, 0, 0, TABBY_SEEK_RESET);
		tabby_player_mute(q, 1, 1);
		tabby_player_solo(q, 0, 1);
		tabby_player_render(q, b, 3000, TABBY_PLAYER_S32);
		s = save(q, &size);
		t = save(p, &other);
		r = player_for(files[i], &po);
		CHECK(s && t && tabby_player_load_state(p, s, size) == TABBY_PLAYER_ERR_STATE
			&& tabby_player_load_state(q, t, other) == TABBY_PLAYER_ERR_STATE, "%s: the other kind of state",
			files[i]);
		CHECK(r && tabby_player_load_state(r, s, size) == TABBY_PLAYER_OK, "%s: load", files[i]);
		for (k = 0; r && k < 20; k++) {
			if (k == 5) {
				tabby_player_solo(q, 0, 0);
				tabby_player_solo(r, 0, 0);
			}
			got = tabby_player_render(q, a, 997, TABBY_PLAYER_S32);
			CHECK(tabby_player_render(r, b, 997, TABBY_PLAYER_S32) == got && !memcmp(a, b, got * 8)
				&& tabby_player_it_of(r)->mutes == iq->mutes, "%s: a loaded state plays on differently", files[i]);
		}
		free(s);
		free(t);
		tabby_player_destroy(r);

		tabby_player_destroy(q);
		q = player_for(files[i], &po);
		solo_steps(q, files[i]);
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
	CHECK(silent && within, "nothing tested");
	if (!bad)
		printf("     %d mutes within a tick, %d silent calls with everything muted\n", within, silent);
}

/* A mute just before a voice stops (SPEC-player-it-control 9.7). A looped note on row 0 meets a
 * cell on row 4 that stops its voice, or one that doesn't. The first leaves the voice's tail to
 * be heard, if the mute takes effect on that very tick; nothing else is. */

enum { IN_SAMPLES = 1, IN_INSTRUMENTS = 2, IN_S3M = 4, IN_ANY = 7, BACKGROUND = 8, RUNS_OUT = 16 };
#define EVENT_TICK 24

struct mute_case {
	const char *name;
	int where, tail;               /* IN_*; whether the voice stops */
	int note, instr, type, param;  /* type: 0, 'V' for a volume or an IT letter */
	int dca;
};

static const struct mute_case mute_cases[] = {
	{ "a note on an empty sample", IN_ANY, 1, 61, 3, 0, 0, 0 },
	{ "an empty sample's number", IN_ANY, 1, 0, 3, 0, 0, 0 },
	{ "a note on a missing sample", IN_SAMPLES | IN_S3M, 1, 61, 9, 0, 0, 0 },
	{ "a missing sample's number", IN_SAMPLES | IN_S3M, 1, 0, 9, 0, 0, 0 },
	{ "a sample that runs out", IN_ANY | RUNS_OUT, 1, 0, 0, 0, 0, 0 },
	{ "a duplicate that's cut", IN_INSTRUMENTS | BACKGROUND, 1, 61, 1, 0, 0, 0 },
	{ "a note on another sample", IN_ANY, 0, 61, 2, 0, 0, 0 },
	{ "another sample's number", IN_ANY, 0, 0, 2, 0, 0, 0 },
	{ "a note without a number", IN_ANY, 0, 64, 0, 0, 0, 0 },
	{ "a note cut", IN_ANY, 0, TABBY_NOTE_CUT, 0, 0, 0, 0 },
	{ "a note off", IN_SAMPLES | IN_INSTRUMENTS, 0, TABBY_NOTE_OFF, 0, 0, 0, 0 },
	{ "SC1", IN_ANY, 0, 0, 0, 'S', 0xC1, 0 },
	{ "a volume of 0", IN_ANY, 0, 0, 0, 'V', 0, 0 },
	{ "a note on a missing instrument", IN_INSTRUMENTS, 0, 61, 9, 0, 0, 0 },
	{ "a missing instrument's number", IN_INSTRUMENTS, 0, 0, 9, 0, 0, 0 },
	{ "S70", IN_INSTRUMENTS | BACKGROUND, 0, 0, 0, 'S', 0x70, 0 },
	{ "S72", IN_INSTRUMENTS | BACKGROUND, 0, 0, 0, 'S', 0x72, 0 },
	{ "a duplicate that's let go", IN_INSTRUMENTS | BACKGROUND, 0, 61, 1, 0, 0, 1 },
};

/* s3m is any S3M, whose format the song takes */
static int mute_song(struct tabby_song *song, const struct mute_case *c, int where, const char *s3m)
{
	const uint8_t order = 0;
	struct tabby_song_settings *st;
	struct tabby_song_cell *cells;
	tabby_edit *e;
	uint32_t s, f, rows;

	if (where == IN_S3M) {
		if (import(s3m, song, 0) != TABBY_SONG_OK)
			return 0;
	} else {
		struct tabby_song_options so;

		tabby_song_options_default(&so);
		so.ruleset = TABBY_SONG_RULES_IT;
		if (tabby_song_create_empty(&so, song) != TABBY_SONG_OK)
			return 0;
	}
	if (tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK)
		return 0;
	st = tabby_edit_settings(e);
	st->speed = 6;
	st->tempo = 125;
	st->flags = (st->flags & ~(uint32_t)TABBY_SONG_INSTRUMENTS) | (where == IN_INSTRUMENTS ? TABBY_SONG_INSTRUMENTS : 0);
	for (s = 1; s <= 3; s++) {
		const uint32_t frames = s == 3 ? 0 : c->where & RUNS_OUT ? EVENT_TICK * 882 : 3000;
		struct tabby_song_sample *S = tabby_edit_sample(e, s);
		int16_t *d = (int16_t *)tabby_edit_sample_data(e, s, frames, TABBY_DATA_16BIT);

		S->volume = 256;
		S->global_volume = 64;
		S->c5speed = 44100;
		S->flags = 0;
		if (frames && !(c->where & RUNS_OUT)) {
			S->flags = TABBY_SAMPLE_LOOP;
			S->loop_start = 0;
			S->loop_end = frames;
		}
		for (f = 0; f < frames; f++)
			d[f] = (int16_t)(12000 + f % 100);
		if (where == IN_INSTRUMENTS) {
			struct tabby_song_instrument *in = tabby_edit_instrument(e, s);
			int k;

			for (k = 0; k < 120; k++)
				in->sample_map[k] = (uint16_t)s;
			in->fadeout = 100;
			if (c->where & BACKGROUND) {
				in->nna = 1;          /* goes on */
				in->dct = 1;          /* by note */
				in->dca = (uint8_t)c->dca;
			}
		}
	}
	rows = 64;
	cells = tabby_edit_pattern(e, 0, rows, TABBY_FORM_SOURCE);
	if (!cells) {
		tabby_edit_end(e);
		return 0;
	}
	memset(cells, 0, sizeof(*cells) * 64 * 16);
	cells[0].note = 61;
	cells[0].instrument = 1;
	if (c->where & BACKGROUND) {
		cells[64 * 2].note = 66;
		cells[64 * 2].instrument = 1;
	}
	cells += 64 * 4;
	cells->note = (uint16_t)c->note;
	cells->instrument = (uint8_t)c->instr;
	if (c->type == 'V') {
		cells->type[0] = TABBY_CMD_IT_VOLUME;
		cells->param[0] = (uint8_t)c->param;
	} else if (c->type) {
		cells->type[1] = (uint16_t)TABBY_CMD_IT_LETTER(c->type);
		cells->param[1] = (uint8_t)c->param;
	}
	tabby_edit_orders(e, &order, 1, TABBY_FORM_SOURCE, TABBY_KEEP_ORDER_NUMBER);
	return tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK;
}

static void mute_tail(int n, char **files)
{
	/* in the middle of the tick before the row, before that tick's last frame, on the row's first
	 * frame, a tick too early, and before the song starts */
	static const int at[] = { EVENT_TICK * 882 - 441, EVENT_TICK * 882 - 1, EVENT_TICK * 882, EVENT_TICK * 882 - 1300, 0 };
	static int32_t buf[2 * EVENT_TICK * 882];
	const char *s3m = NULL;
	int i, w, m, k, heard = 0, silent = 0;

	for (i = 0; i < n && !s3m; i++) {
		const size_t l = strlen(files[i]);

		if (l > 15 && !strcmp(files[i] + l - 15, "s00-minimal.s3m"))
			s3m = files[i];
	}
	CHECK(s3m, "no S3M");
	for (i = 0; s3m && i < (int)(sizeof(mute_cases) / sizeof(mute_cases[0])); i++)
		for (w = IN_SAMPLES; w <= IN_S3M; w *= 2)
			for (m = 0; m < 5 && (mute_cases[i].where & w); m++) {
				const struct mute_case *c = &mute_cases[i];
				struct tabby_player_options po;
				struct tabby_song song;
				tabby_player *p = NULL;
				struct it_player *ip;
				unsigned long count = 0;
				int32_t left[2];
				char name[96];
				int first = at[m];

				snprintf(name, sizeof(name), "%s, form %d, mute %d", c->name, w, m);
				if (!mute_song(&song, c, w, s3m)) {
					CHECK(0, "%s: the song", name);
					continue;
				}
				defaults(&po);
				po.tracker_mute = 1;
				CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "%s: create", name);
				ip = tabby_player_it_of(p);
				tabby_player_render(p, buf, (size_t)first, TABBY_PLAYER_S32);
				CHECK(!first || buf[2 * (first - 1)], "%s: nothing sounds before the mute", name);
				tabby_player_mute(p, 0, 1);
				/* the tick plays out */
				tabby_player_render(p, buf, ip->frames_left, TABBY_PLAYER_S32);
				for (k = 0; k < 20; k++)
					count += muted_call(p, left, !k, 1000, name);
				CHECK(!count == !(c->tail && m < 3), "%s: %lu samples heard", name, count);
				CHECK(!left[0] && !left[1], "%s: the tail doesn't end", name);
				heard += count != 0;
				silent += !count;
				tabby_player_destroy(p);
				tabby_song_release(&song);
			}
	if (!bad)
		printf("     %d mutes with a tail, %d without\n", heard, silent);
}

/* The NNA-mute mark, which only a note played by hand sets, and the free voices a
 * muted channel holds on to */
static void mute_mark(int n, char **files)
{
	int i, tested = 0;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		struct tabby_note note;
		struct it_player *ip;
		tabby_player *p;
		int16_t buf[2 * 64];
		uint32_t id = 0, s;
		int a, on, host;

		for (host = 0; host < 2; host++) {
			defaults(&po);
			po.tracker_mute = !host;
			p = player_for(files[i], &po);
			if (!p)
				break;
			ip = tabby_player_it_of(p);
			for (s = 1; s <= ip->en.nsamples && !(it_sample(&ip->en, s) && it_sample(&ip->en, s)->length > 200
			    && it_sample(&ip->en, s)->data); s++)
				;
			tabby_player_stop(p);
			for (on = 1; s <= ip->en.nsamples && on >= 0; on--) {
				memset(&note, 0, sizeof(note));
				note.size = sizeof(note);
				note.channel = 7;
				note.sample = s;
				note.cell.note = TABBY_NOTE_FIRST + 60;
				tabby_player_mute(p, 7, on);
				CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK && id, "%s: note", files[i]);
				tabby_player_render(p, buf, 64, TABBY_PLAYER_S16);
				CHECK(!(ip->v[7].flags & IT_F_NNAMUTE) == !(on && !host), "%s: mark with mute %d", files[i], on);
				tested++;
			}
			/* an ended background voice */
			a = it_free_voice(&ip->en, &ip->v[7]);
			CHECK(a >= IT_CHANNELS, "%s: no free voice", files[i]);
			if (a >= 0 && !host) {
				ip->v[a].owner = 7 + 1;
				tabby_player_mute(p, 7, 1);
				CHECK(it_free_voice(&ip->en, &ip->v[7]) != a, "%s: an ended muted voice is taken", files[i]);
				ip->v[a].flags |= IT_F_NNAMUTE;
				CHECK(it_free_voice(&ip->en, &ip->v[7]) == a, "%s: a marked one isn't", files[i]);
				ip->v[a].flags &= ~IT_F_NNAMUTE;
				tabby_player_mute(p, 7, 0);
				CHECK(it_free_voice(&ip->en, &ip->v[7]) == a, "%s: still held after unmuting", files[i]);
			}
			tabby_player_destroy(p);
		}
	}
	CHECK(tested, "nothing tested");
}

/* ------------------------------------------------------------------------ */
/* The voice limit (SPEC-player-it-mixer 2.6, SPEC-player-it-voice 1.3) */

/* The reordering as the spec words it, on volumes alone */
static void one_pass(int32_t *vol, int *who, int n)
{
	int i, k;

	for (i = 0; i < n; i++)
		for (k = i; k + 1 < n && vol[k + 1] > vol[k]; k++) {
			const int32_t v = vol[k];
			const int w = who[k];

			vol[k] = vol[k + 1];
			vol[k + 1] = v;
			who[k] = who[k + 1];
			who[k + 1] = w;
		}
}

static unsigned long reordered;

static void check_order(void *user, const struct it_player *ip, int ended)
{
	int32_t vol[IT_VOICES];
	int who[IT_VOICES], i, n = 0, plain = 1;

	(void)user;
	if (ended)
		return;
	for (i = 0; i < ip->nmix; i++) {
		who[i] = ip->mixlist[i];
		plain &= !i || who[i] > who[i - 1];
	}
	if (ip->nmix < ip->en.voice_limit) {
		CHECK(plain, "a list of %d is reordered at a limit of %d", ip->nmix, ip->en.voice_limit);
		return;
	}
	for (i = 0; i < IT_VOICES; i++) {
		int k;

		for (k = 0; k < ip->nmix && ip->mixlist[k] != i; k++)
			;
		if (k < ip->nmix) {
			who[n] = i;
			vol[n++] = ip->v[i].has_data ? ip->v[i].fvol : 0;
		}
	}
	CHECK(n == ip->nmix, "a voice is listed twice");
	one_pass(vol, who, n);
	for (i = 0; i < n; i++)
		CHECK(who[i] == ip->mixlist[i], "place %d of %d: voice %d, not %d", i, n, ip->mixlist[i], who[i]);
	reordered += !plain;
}

static void order_examples(void)
{
	static const struct { int n; int32_t in[5], out[5]; int who[5]; } ex[] = {
		{ 3, { 1, 2, 3 }, { 2, 3, 1 }, { 1, 2, 0 } },
		{ 5, { 1, 2, 3, 4, 5 }, { 2, 4, 5, 3, 1 }, { 1, 3, 4, 2, 0 } },
		{ 5, { 5, 1, 4, 2, 3 }, { 5, 4, 3, 2, 1 }, { 0, 2, 4, 3, 1 } },
		{ 3, { 4, 4, 6 }, { 4, 6, 4 }, { 0, 2, 1 } },
	};
	size_t e;
	int i;

	for (e = 0; e < sizeof(ex) / sizeof(ex[0]); e++) {
		int32_t vol[5];
		int who[5] = { 0, 1, 2, 3, 4 };

		memcpy(vol, ex[e].in, sizeof(vol));
		one_pass(vol, who, ex[e].n);
		for (i = 0; i < ex[e].n; i++)
			CHECK(vol[i] == ex[e].out[i] && who[i] == ex[e].who[i], "example %d", (int)e);
	}
}

/* A dozen long notes at different volumes on channels songs seldom use, so that any
 * song goes past the limit */
static void crowd(tabby_player *p, int start)
{
	struct it_player *ip = tabby_player_it_of(p);
	uint32_t s, best = 0, length = 0, id;
	int i;

	for (s = 1; s <= ip->en.nsamples; s++) {
		const struct tabby_song_sample *S = it_sample(&ip->en, s);
		const uint32_t l = S && S->data ? (S->flags & TABBY_SAMPLE_LOOP ? UINT32_MAX : S->length) : 0;

		if (l > length) {
			best = s;
			length = l;
		}
	}
	for (i = 0; best && i < 12; i++) {
		struct tabby_note note;

		memset(&note, 0, sizeof(note));
		note.size = sizeof(note);
		note.channel = 40 + i;
		note.start = start;
		note.sample = best;
		note.cell.note = (uint8_t)(TABBY_NOTE_FIRST + 40 + i);
		note.cell.type[0] = TABBY_CMD_IT_VOLUME;
		note.cell.param[0] = (uint8_t)(8 + i * 23 % 57);
		CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_OK, "note");
	}
}

static void voice_limit(int n, char **files)
{
	static int32_t a[2 * 512], b[2 * 512];
	unsigned long skipped = 0, saved = 0, marked = 0;
	int i, k, c, f, lim;

	order_examples();
	reordered = 0;
	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		tabby_player *p, *q, *x[2];
		struct it_player *ip, *iq, *ix[2];

		/* 256 is no limit */
		defaults(&po);
		po.loops = -1;
		p = player_for(files[i], &po);
		if (!p)
			continue;
		po.voice_limit = 256;
		q = player_for(files[i], &po);
		for (k = 0; k < 60; k++) {
			const size_t got = tabby_player_render(p, a, 512, TABBY_PLAYER_S32);

			CHECK(tabby_player_render(q, b, 512, TABBY_PLAYER_S32) == got && !memcmp(a, b, got * 8),
				"%s: a limit of 256 is heard", files[i]);
		}
		tabby_player_destroy(p);
		tabby_player_destroy(q);

		for (lim = 4; lim <= 6; lim += 2) {
			po.voice_limit = 0;
			p = player_for(files[i], &po);
			po.voice_limit = lim;
			q = player_for(files[i], &po);
			x[0] = player_for(files[i], &po);
			x[1] = player_for(files[i], &po);
			ip = tabby_player_it_of(p);
			iq = tabby_player_it_of(q);
			iq->hook = check_order;
			/* the host's mutes split the voices between two players, which are
			 * heard together as the one that has them all */
			for (c = 0; c < 64; c++) {
				tabby_player_mute(x[0], c, c & 1);
				tabby_player_mute(x[1], c, !(c & 1));
			}
			for (k = 0; k < 2; k++)
				ix[k] = tabby_player_it_of(x[k]);
			for (k = 0; k < 300; k++) {
				/* one piece of the mixer each */
				const size_t want = ip->frames_left && ip->frames_left < 512 ? ip->frames_left : 441;
				size_t got;
				int off = 0, heard = 0;

				if (k % 75 == 0) {
					const int start = k % 2 ? TABBY_NOTE_NEXT_FRAME : TABBY_NOTE_NEXT_TICK;

					crowd(p, start);
					crowd(q, start);
					crowd(x[0], start);
					crowd(x[1], start);
				}
				got = tabby_player_render(p, a, want, TABBY_PLAYER_S32);
				CHECK(tabby_player_render(q, b, want, TABBY_PLAYER_S32) == got, "%s: length", files[i]);
				tabby_player_render(x[0], b, want, TABBY_PLAYER_S32);
				tabby_player_render(x[1], b, want, TABBY_PLAYER_S32);
				/* a skipped voice moves as it would have */
				for (c = 0; c < IT_VOICES; c++) {
					const struct it_voice *v = &ip->v[c], *w = &iq->v[c];

					off += v->pos != w->pos || v->inc != w->inc || v->plen != w->plen || v->fvol != w->fvol
						|| v->rampn != w->rampn || v->has_data != w->has_data;
					heard += w->tail[0] || w->tail[1];
				}
				CHECK(!off && ip->en.rng == iq->en.rng, "%s: limit %d, call %d: %d voices elsewhere", files[i], lim, k,
					off);
				if (off)
					break;
				CHECK(heard <= lim, "%s: %d voices heard at a limit of %d", files[i], heard, lim);
				{
					/* the snapshot tells the voices past the limit from the others */
					static struct tabby_player_voice shot[IT_VOICES];
					struct tabby_player_snapshot whole;
					int j, voices, past = 0, in = 0;

					whole.size = sizeof(whole);
					voices = tabby_player_snapshot(q, &whole, shot, IT_VOICES);
					for (j = 0; j < voices; j++) {
						past += (shot[j].flags & TABBY_VOICE_UNHEARD) != 0;
						/* a channel the song mutes doesn't count */
						in += !(shot[j].flags & (TABBY_VOICE_UNHEARD | TABBY_VOICE_MUTED)) && shot[j].final_volume;
					}
					marked += (unsigned long)past;
					CHECK(k % 75 < 2 || in <= lim, "%s: %d voices aren't marked at a limit of %d", files[i], in, lim);
					voices = tabby_player_snapshot(p, &whole, shot, IT_VOICES);
					for (j = 0; j < voices; j++)
						CHECK(!(shot[j].flags & TABBY_VOICE_UNHEARD), "%s: marked without a limit", files[i]);
				}
				skipped += ip->nmix > lim;
				if (got == want && want <= 512 && ip->frames_left != ip->en.t.tick_len) {
					int32_t worst = 0;

					for (f = 0; f < (int)(2 * got); f++) {
						const int32_t d = iq->work[f] - ix[0]->work[f] - ix[1]->work[f];

						worst = abs(d) > worst ? abs(d) : worst;
					}
					CHECK(worst <= 16, "%s: limit %d, call %d: a host mute moves the others by %d", files[i], lim, k,
						worst);
				}
				if (got < want)
					break;
			}
			tabby_player_destroy(p);
			tabby_player_destroy(q);
			tabby_player_destroy(x[0]);
			tabby_player_destroy(x[1]);
		}

		/* saved with the limit reached, the list goes along in its order */
		po.voice_limit = 4;
		p = player_for(files[i], &po);
		q = player_for(files[i], &po);
		crowd(p, TABBY_NOTE_NEXT_TICK);
		for (k = 0; k < 80; k++) {
			size_t size, got;
			uint8_t *s;

			tabby_player_render(p, a, 311, TABBY_PLAYER_S32);
			/* a state leaves out the rest of a recorded note's row */
			if (k % 8 == 7 && !tabby_player_it_of(p)->live_set) {
				saved += tabby_player_it_of(p)->nmix > 4;
				s = save(p, &size);
				CHECK(s && tabby_player_load_state(q, s, size) == TABBY_PLAYER_OK, "%s: load", files[i]);
				free(s);
				got = tabby_player_render(p, a, 512, TABBY_PLAYER_S32);
				CHECK(tabby_player_render(q, b, 512, TABBY_PLAYER_S32) == got && !memcmp(a, b, got * 8),
					"%s: a state with the limit reached", files[i]);
			}
		}
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
	CHECK(reordered && skipped && saved && marked, "no song reached the limit");
	if (!bad)
		printf("     %lu lists reordered, %lu calls past the limit\n", reordered, skipped);
}

/* ------------------------------------------------------------------------ */
/* Numbers past the song's count (SPEC-player-it-control 1.3) */

#define ROW 5760                 /* frames, at 48000 Hz, speed 6 and tempo 125 */

struct past {
	int instruments, old_effects;
	int nna, map;                /* the instrument's, and the sample its map has for note 62 */
	int note, number;            /* row 8's cell; -1 for no note, 0 for no number */
};

/* The module above with one sample and one instrument, its first note held, and
 * another cell on row 8 */
static size_t past_module(uint8_t *m, const struct past *c)
{
	size_t at;
	uint8_t *p;

	empty_envelope_module(m, 0);
	w16(m + 0x2C, 9u | (c->instruments ? 4u : 0) | (c->old_effects ? 16u : 0));
	p = m + (m[194] | m[195] << 8);
	p[26] = (uint8_t)c->nna;
	p[65 + 2 * 62] = (uint8_t)c->map;
	at = (size_t)(m[202] | m[203] << 8);
	p = m + at + 8 + 4 + 8;       /* row 8 */
	memset(p, 0, 16);
	if (c->note >= 0 || c->number) {
		*p++ = 0x81;
		*p++ = (uint8_t)((c->note >= 0 ? 1 : 0) | (c->number ? 2 : 0));
		if (c->note >= 0)
			*p++ = (uint8_t)c->note;
		if (c->number)
			*p++ = (uint8_t)c->number;
	}
	p += 8;
	w16(m + at, (unsigned)(p - (m + at + 8)));
	return (size_t)(p - m);
}

static tabby_player *past_player(const struct past *c, int32_t *buf, size_t frames)
{
	uint8_t m[1024];
	const size_t size = past_module(m, c);
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p = NULL;

	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	if (tabby_song_import(m, size, &so, &song) != TABBY_SONG_OK) {
		CHECK(0, "past the count: import");
		return NULL;
	}
	defaults(&po);
	po.rate = 48000;
	CHECK(tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK, "past the count: create");
	tabby_song_release(&song);
	if (p)
		tabby_player_render(p, buf, frames, TABBY_PLAYER_S32);
	return p;
}

static int background(const struct it_player *ip)
{
	int i, n = 0;

	for (i = IT_CHANNELS; i < IT_VOICES; i++)
		n += ip->v[i].has_data && ip->v[i].plen;
	return n;
}

static void past_cells(int number)
{
	static int32_t buf[2 * 9 * ROW], same[2 * 9 * ROW];
	const int slot = number <= 235;
	struct past c = { 0, 0, 1, 1, 62, 0 };
	const struct it_voice *v;
	tabby_player *p, *q;

	/* sample mode, a new note */
	c.number = number;
	p = past_player(&c, buf, 8 * ROW + 100);
	v = &tabby_player_it_of(p)->v[0];
	CHECK(slot ? (int)v->smp == number && !v->has_data && !v->plen && v->c5 == 8363 : v->smp == 1 && v->has_data,
		"sample %d: a note plays sample %u", number, v->smp);
	if (slot) {
		/* a state keeps the voice on its slot */
		size_t size;
		uint8_t *s = save(p, &size);

		q = past_player(&c, same, 10);
		CHECK(s && tabby_player_load_state(q, s, size) == TABBY_PLAYER_OK
			&& (int)tabby_player_it_of(q)->v[0].smp == number, "sample %d: state", number);
		tabby_player_render(p, buf, ROW, TABBY_PLAYER_S32);
		tabby_player_render(q, same, ROW, TABBY_PLAYER_S32);
		CHECK(!memcmp(buf, same, ROW * 8), "sample %d: after a state", number);
		free(s);
		tabby_player_destroy(q);
	}
	tabby_player_destroy(p);

	/* sample mode, the number alone: a slot takes the channel, and a refused one is
	 * as if it weren't there */
	c.note = -1;
	p = past_player(&c, buf, 9 * ROW);
	c.number = 0;
	q = past_player(&c, same, 9 * ROW);
	v = &tabby_player_it_of(p)->v[0];
	CHECK(slot ? (int)v->smp == number && !v->plen : !memcmp(buf, same, sizeof(buf)), "sample %d without a note", number);
	tabby_player_destroy(p);
	tabby_player_destroy(q);

	/* the sample map: a slot's note still gives the old one its new note action */
	c.instruments = 1;
	c.map = number;
	c.note = 62;
	c.number = 1;
	p = past_player(&c, buf, 8 * ROW + 100);
	v = &tabby_player_it_of(p)->v[0];
	CHECK(background(tabby_player_it_of(p)) == slot, "map to %d: %d old notes", number, background(tabby_player_it_of(p)));
	CHECK(!slot || ((int)v->smp == number && !v->has_data), "map to %d: sample %u", number, v->smp);
	tabby_player_destroy(p);

	/* a note off with an instrument that isn't there, under old effects */
	c.map = 1;
	c.note = 255;
	c.number = number;
	c.old_effects = 1;
	p = past_player(&c, buf, 8 * ROW + 100);
	CHECK(tabby_player_it_of(p)->v[0].ins == (slot ? 0u : 1u), "note off, instrument %d: %u stays", number,
		tabby_player_it_of(p)->v[0].ins);
	tabby_player_destroy(p);
}

/* The same numbers in notes played by hand */
static void past_notes(int number)
{
	static int32_t buf[2 * 9 * ROW];
	const int slot = number <= 235;
	struct past c = { 1, 0, 1, 1, -1, 0 };
	struct tabby_preview_options vo;
	struct tabby_note note;
	tabby_player *p = past_player(&c, buf, ROW);
	struct it_player *ip = tabby_player_it_of(p);
	tabby_preview *v = NULL;
	uint32_t id = 77;
	size_t k;
	int loud = 0, err;

	memset(&note, 0, sizeof(note));
	note.size = sizeof(note);
	note.sample = (uint32_t)number;
	note.cell.note = TABBY_NOTE_FIRST + 60;
	err = tabby_player_note_on(p, &note, &id);
	tabby_player_render(p, buf, 100, TABBY_PLAYER_S32);
	CHECK(id == 0 && err == (slot ? TABBY_PLAYER_OK : TABBY_PLAYER_ERR_ARGUMENT), "recorded sample %d: %d", number, err);
	CHECK(background(ip) == slot && ip->v[0].has_data == !slot && (int)ip->v[0].smp == (slot ? number : 1),
		"recorded sample %d: the old note", number);
	note.sample = 0;
	note.cell.instrument = (uint16_t)number;
	CHECK(tabby_player_note_on(p, &note, &id) == TABBY_PLAYER_ERR_ARGUMENT, "recorded instrument %d", number);

	/* a preview's sample note has no instrument, so the old one is cut */
	tabby_preview_options_default(&vo);
	vo.ruleset = TABBY_SONG_RULES_IT;
	vo.rate = 48000;
	CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK && tabby_preview_follow(v, p) == TABBY_PLAYER_OK, "preview");
	note.cell.instrument = 0;
	note.sample = 1;
	CHECK(tabby_preview_note_on(v, &note, &id) == TABBY_PLAYER_OK && id, "preview note");
	tabby_preview_render(v, buf, 2000, TABBY_PLAYER_S32);
	note.sample = (uint32_t)number;
	CHECK(tabby_preview_note_on(v, &note, &id) == (slot ? TABBY_PLAYER_OK : TABBY_PLAYER_ERR_ARGUMENT) && !id,
		"preview of sample %d", number);
	tabby_preview_render(v, buf, 4000, TABBY_PLAYER_S32);
	tabby_preview_render(v, buf, 2000, TABBY_PLAYER_S32);
	for (k = 0; k < 2 * 2000; k++)
		loud += buf[k] != 0;
	CHECK((loud == 0) == slot, "preview of sample %d: %d samples of the old note", number, loud);
	tabby_preview_destroy(v);
	tabby_player_destroy(p);
}

static void past_count(int n, char **files)
{
	static const int numbers[] = { 2, 100, 235, 236, 255 };
	size_t i;

	(void)n;
	(void)files;
	for (i = 0; i < sizeof(numbers) / sizeof(numbers[0]); i++) {
		past_cells(numbers[i]);
		past_notes(numbers[i]);
	}
}

/* ------------------------------------------------------------------------ */
/* The saved pan (SPEC-player-it-control 9.4): S91 lasts past the note that
 * goes back to a pan the pitch-pan separation saved */

static void restored_pan(int n, char **files)
{
	const struct past c = { 1, 0, 0, 1, 60, 1 };
	static int32_t buf[2 * ROW];
	struct tabby_song_cell *cells;
	tabby_edit *e;
	tabby_player *p = past_player(&c, buf, 1);
	struct it_player *ip;
	int row;

	(void)n;
	(void)files;
	if (!p)
		return;
	ip = tabby_player_it_of(p);
	CHECK(tabby_edit_begin(&e, (tabby_song_sequence *)(uintptr_t)ip->q) == TABBY_SONG_OK, "edit");
	tabby_edit_instrument(e, 1)->pps = 16;
	cells = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	cells[64 * 4].type[1] = TABBY_CMD_IT_LETTER('S');
	cells[64 * 4].param[1] = 0x91;
	cells[64 * 12] = cells[64 * 8];
	cells[64 * 14] = cells[64 * 8];
	cells[64 * 14].type[1] = TABBY_CMD_IT_LETTER('S');
	cells[64 * 14].param[1] = 0x90;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "edit");
	/* each time a frame into the row */
	for (row = 1; row < 16; row++) {
		tabby_player_render(p, buf, ROW, TABBY_PLAYER_S32);
		CHECK(!(ip->v[0].flags & IT_F_SURROUND) == !(row >= 4 && row < 14), "surround in row %d", row);
		if (row == 8 || row == 12)
			CHECK(ip->v[0].span == 129, "row %d: saved pan %d", row, ip->v[0].span);
	}
	tabby_player_destroy(p);
}

/* ------------------------------------------------------------------------ */
/* The tracker_compat option (SPEC-player-it-control 3.3) */

/* The module with other compatibility flags and the cells fill writes. With once its sample
 * has no loop and its instrument a MIDI channel. */
static int compat_song(struct tabby_song *song, int once, uint32_t compat, void (*fill)(struct tabby_song_cell *))
{
	const struct past c = { 1, 0, 0, 1, -1, 0 };
	uint8_t m[1024];
	const size_t size = past_module(m, &c);
	struct tabby_song_options so;
	struct tabby_song_cell *cells;
	int16_t *data;
	tabby_edit *e;
	int i;

	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_IT;
	if (tabby_song_import(m, size, &so, song) != TABBY_SONG_OK || tabby_edit_begin(&e, song->sequence) != TABBY_SONG_OK) {
		CHECK(0, "tracker_compat: the song");
		return 0;
	}
	if (once) {
		tabby_edit_sample(e, 1)->flags &= ~(uint32_t)TABBY_SAMPLE_LOOP;
		tabby_edit_instrument(e, 1)->midi_channel_mask = 1;
	}
	tabby_edit_settings(e)->compat = compat;
	/* the module's sample is flat, which sounds the same at any speed */
	data = (int16_t *)tabby_edit_sample_data(e, 1, 64, TABBY_DATA_16BIT);
	for (i = 0; i < 64; i++)
		data[i] = (int16_t)(i * i * 7 - 9000);
	cells = tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
	memset(cells, 0, sizeof(*cells) * 64 * 16);
	if (fill)
		fill(cells);
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "tracker_compat: the edit");
	return 1;
}

/* With a MIDI channel, a sample that's over gets its retriggers, but none with the option */
static void retrigger_cell(struct tabby_song_cell *c)
{
	c->note = 61;
	c->instrument = 1;
	c->type[1] = TABBY_CMD_IT_LETTER('Q');
	c->param[1] = 2;
}

/* A slide up past 2^31 - 1, and a retrigger on a channel that has nothing to play */
static void edge_cells(struct tabby_song_cell *cells)
{
	int row;

	cells[0].note = 61;
	cells[0].instrument = 1;
	for (row = 0; row < 16; row++) {
		cells[64 * row].type[1] = TABBY_CMD_IT_LETTER('F');
		cells[64 * row].param[1] = 0xDF;
		cells[64 * row + 1].type[1] = TABBY_CMD_IT_LETTER('Q');
		cells[64 * row + 1].param[1] = 1;
	}
}

static tabby_player *compat_player(const struct tabby_song *song, int compat)
{
	struct tabby_player_options po;
	tabby_player *p = NULL;

	defaults(&po);
	po.rate = 48000;
	po.tracker_compat = compat;
	CHECK(tabby_player_create(&p, song->sequence, &po) == TABBY_PLAYER_OK, "tracker_compat: create");
	return p;
}

static void compat_states(void)
{
	static int32_t a[2 * ROW], b[2 * ROW];
	struct tabby_song song;
	tabby_player *on, *off, *other;
	struct it_player *ip;
	int row, below = 0, counted = 0;

	if (!compat_song(&song, 0, TABBY_COMPAT_ALL, edge_cells))
		return;
	on = compat_player(&song, 1);
	off = compat_player(&song, 0);
	other = compat_player(&song, 1);
	ip = tabby_player_it_of(on);
	for (row = 0; row < 15; row++) {
		size_t size;
		uint8_t *s;

		tabby_player_render(on, a, ROW - 700, TABBY_PLAYER_S32);
		below += ip->v[0].freq < 0;
		counted += ip->v[1].retrig < 0;
		s = save(on, &size);
		CHECK(s && tabby_player_load_state(off, s, size) == TABBY_PLAYER_ERR_STATE, "row %d: a player without it takes the state",
			row);
		CHECK(s && tabby_player_load_state(other, s, size) == TABBY_PLAYER_OK, "row %d: the state", row);
		free(s);
		tabby_player_render(on, a, 700, TABBY_PLAYER_S32);
		tabby_player_render(other, b, 700, TABBY_PLAYER_S32);
		CHECK(!memcmp(a, b, 700 * 8), "row %d: another sound from the state", row);
		tabby_player_render(off, a, ROW, TABBY_PLAYER_S32);
		CHECK(tabby_player_it_of(off)->v[0].freq >= 0, "row %d: a negative frequency without the option", row);
		s = save(off, &size);
		CHECK(s && tabby_player_load_state(other, s, size) == TABBY_PLAYER_ERR_STATE, "row %d: a player with it takes the state", row);
		free(s);
	}
	CHECK(below && counted, "tracker_compat: %d negative frequencies, %d counters below 0", below, counted);
	tabby_player_destroy(on);
	tabby_player_destroy(off);
	tabby_player_destroy(other);
	tabby_song_release(&song);
}

/* Eleven flags count as set, also after an edit; the song keeps its own */
static void compat_flags(void)
{
	static int32_t buf[2 * ROW];
	const uint32_t own = 1u << TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG | 1u << TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN
		| 1u << TABBY_COMPAT_IT_PANNING_RESET | 1u << TABBY_COMPAT_IT_PITCH_PAN_SEPARATION
		| 1u << TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT | 1u << TABBY_COMPAT_IT_PORTAMENTO_SWAP_RESETS_POS
		| 1u << TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER | 1u << TABBY_COMPAT_IT_CARRY_AFTER_NOTE_OFF
		| 1u << TABBY_COMPAT_IT_COMPAT_GXX_CARRY_PORTA_WITH_INS;
	const uint32_t all = (uint32_t)TABBY_COMPAT_ALL;
	struct tabby_song song;
	tabby_player *p[2];
	tabby_edit *e;
	int k;

	if (!compat_song(&song, 0, 0, edge_cells))
		return;
	for (k = 0; k < 2; k++) {
		p[k] = compat_player(&song, k);
		CHECK(tabby_player_it_of(p[k])->en.compat == (k ? all & ~own : 0), "flags at create, %d", k);
		tabby_player_render(p[k], buf, ROW / 2, TABBY_PLAYER_S32);
	}
	tabby_edit_begin(&e, song.sequence);
	tabby_edit_settings(e)->compat = 1u << TABBY_COMPAT_IT_PANNING_RESET;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "flags: the edit");
	for (k = 0; k < 2; k++) {
		tabby_player_render(p[k], buf, ROW, TABBY_PLAYER_S32);
		CHECK(tabby_player_it_of(p[k])->en.compat == ((k ? all & ~own : 0) | 1u << TABBY_COMPAT_IT_PANNING_RESET),
			"flags after an edit, %d", k);
		tabby_player_destroy(p[k]);
	}
	CHECK(tabby_song_sequence_settings(song.sequence)->compat == 1u << TABBY_COMPAT_IT_PANNING_RESET, "the song's flags");
	tabby_song_release(&song);
}

/* A pool plays by the option of the player it follows, or by its own */
static void compat_previews(void)
{
	static int32_t want[2][2 * ROW], got[2 * ROW];
	struct tabby_song song, empty;
	int k, follow, loud;

	if (!compat_song(&song, 1, TABBY_COMPAT_ALL, retrigger_cell) || !compat_song(&empty, 1, TABBY_COMPAT_ALL, NULL))
		return;
	for (k = 0; k < 2; k++) {
		tabby_player *p = compat_player(&song, k), *q = compat_player(&empty, k);

		tabby_player_render(p, want[k], ROW, TABBY_PLAYER_S32);
		for (follow = 0; follow < 2; follow++) {
			struct tabby_preview_options vo;
			struct tabby_note n;
			tabby_preview *v = NULL;
			uint32_t id = 0;

			tabby_preview_options_default(&vo);
			vo.interpolation = TABBY_INTERP_LINEAR;
			vo.tracker_compat = follow ? !k : k;
			CHECK(tabby_preview_create(&v, &vo) == TABBY_PLAYER_OK, "preview");
			if (follow)
				CHECK(tabby_preview_follow(v, q) == TABBY_PLAYER_OK, "follow");
			vo.tracker_compat = !vo.tracker_compat;
			CHECK(tabby_preview_set_options(v, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "a preview's tracker_compat change");
			memset(&n, 0, sizeof(n));
			n.size = sizeof(n);
			n.instruments = song.instruments;
			n.bank = song.bank;
			retrigger_cell(&n.cell);
			CHECK(tabby_preview_note_on(v, &n, &id) == TABBY_PLAYER_OK && id, "preview note");
			tabby_preview_render(v, got, ROW, TABBY_PLAYER_S32);
			CHECK(!memcmp(got, want[k], sizeof(got)), "option %d, %s: the preview isn't the player's note", k,
				follow ? "following" : "alone");
			tabby_preview_destroy(v);
		}
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
	for (k = 2 * ROW / 2, loud = 0; k < 2 * ROW; k++)
		loud += want[0][k] != 0;
	CHECK(loud && memcmp(want[0], want[1], sizeof(want[0])), "the option makes no difference to the note");
	tabby_song_release(&song);
	tabby_song_release(&empty);
}

/* C-6 with instrument 1, and later the instrument without a note */
static void pan_cells(struct tabby_song_cell *cells)
{
	cells[0].note = 73;
	cells[0].instrument = 1;
	cells[64 * 4].instrument = 1;
}

/* Without kITDoNotOverrideChannelPan an instrument's pan leaves the saved pan, and
 * clears it with the option (control 3.2.2) */
static void compat_saved_pan(void)
{
	static int32_t buf[2 * 4 * ROW];
	struct tabby_song song;
	struct tabby_song_instrument *I;
	tabby_edit *e;
	int k;

	if (!compat_song(&song, 0, TABBY_COMPAT_ALL & ~(1ul << TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN
		| 1ul << TABBY_COMPAT_IT_PANNING_RESET), pan_cells))
		return;
	tabby_edit_begin(&e, song.sequence);
	I = tabby_edit_instrument(e, 1);
	I->flags |= TABBY_INS_SET_PAN;
	I->pan = 64;
	I->pps = 32;
	I->ppc = 60;
	CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "saved pan: the edit");
	for (k = 0; k < 2; k++) {
		tabby_player *p = compat_player(&song, k);
		const struct it_voice *v = &tabby_player_it_of(p)->v[0];

		tabby_player_render(p, buf, ROW, TABBY_PLAYER_S32);
		CHECK(v->pan == 256 && v->span == 65, "option %d: pan %d, saved %d after the note", k, v->pan, v->span);
		tabby_player_render(p, buf, 4 * ROW, TABBY_PLAYER_S32);
		CHECK(v->pan == 64 && v->span == (k ? 0 : 65), "option %d: pan %d, saved %d after the instrument", k, v->pan, v->span);
		tabby_player_destroy(p);
	}
	tabby_song_release(&song);
}

static void tracker_compat(int n, char **files)
{
	(void)n;
	(void)files;
	compat_saved_pan();
	compat_states();
	compat_flags();
	compat_previews();
}

/* ------------------------------------------------------------------------ */
/* Pitches past 2^31 - 1 in the voice update (SPEC-player-it-voice 3.3, control 3.1.1 items 9
 * and 10). Each step's result has to be back in range before the next one. */

static void held_cell(struct tabby_song_cell *cells)
{
	cells[0].note = 61;
	cells[0].instrument = 1;
}

/* A frequency's low 32 bits as a signed number, without a cast that depends on the compiler */
static int64_t wrapped(int64_t x)
{
	const int64_t u = x & 0xFFFFFFFF;

	return u > 2147483647 ? u - ((int64_t)1 << 32) : u;
}

static void pitch_range(int n, char **files)
{
	static int32_t buf[2 * ROW];
	static const struct {
		int hertz, envelope;       /* the envelope's value, 0..64 */
		int arpeggio, vibrato, autovib, backward;
		int32_t pitch;
	} runs[] = {
		{ 1, 64, 0, 0, 0, 1, 1000000000 },      /* 2 510 757 446 wraps below 0 */
		{ 1, 64, 0, 0, 0, 0, 2000000000 },      /* 5 021 514 892 wraps past it */
		{ 1, 64, 1, 0, 0, 1, 2000000000 },
		{ 1, 64, 0, 1, 0, 1, 1000000000 },
		{ 1, 32, 0, 0, 1, 1, 2140000000 },
		{ 0, 0, 0, 0, 0, 0, 1000000000 },
		{ 0, 0, 0, 1, 0, 0, 1000000000 },
		{ 0, 0, 0, 1, 1, 0, 2147483647 },
		{ 0, 0, 1, 1, 1, 0, 2147483647 },
	};
	size_t i;

	(void)n;
	(void)files;
	for (i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
		const int down = runs[i].envelope == 0;
		struct tabby_song song;
		struct tabby_song_envelope *E;
		struct it_voice *v;
		tabby_player *p;
		tabby_edit *e;
		int64_t f = runs[i].pitch, inc;

		if (!compat_song(&song, 0, TABBY_COMPAT_ALL & ~(runs[i].hertz ? 0ul : 1ul << TABBY_COMPAT_PERIODS_ARE_HERTZ),
			held_cell))
			return;
		tabby_edit_begin(&e, song.sequence);
		E = &tabby_edit_instrument(e, 1)->env[TABBY_ENV_PITCH];
		E->nodes = 2;
		E->ticks[0] = 0;
		E->ticks[1] = 200;
		E->values[0] = E->values[1] = (uint8_t)runs[i].envelope;
		tabby_edit_instrument(e, 1)->flags |= TABBY_INS_ENV_ON << (4 * TABBY_ENV_PITCH);
		if (runs[i].autovib) {
			struct tabby_song_sample *s = tabby_edit_sample(e, 1);

			s->vib_depth = 100;
			s->vib_speed = 64;
			s->vib_rate = 255;
			s->vib_type = 2;       /* the square, 64 at first */
		}
		CHECK(tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK, "run %d: the edit", (int)i);
		p = compat_player(&song, 0);
		tabby_player_render(p, buf, 1000, TABBY_PLAYER_S32);
		v = &tabby_player_it_of(p)->v[0];
		/* tick 2 of the row, with these as the cell and the sample would leave them */
		v->freq = runs[i].pitch;
		v->avib_pos = 0;
		v->avib_depth = 100 << 8;
		v->rowcmd = runs[i].arpeggio ? IT_CMD_ARPEGGIO : IT_CMD_NONE;
		v->m_j = 0xCC;
		if (runs[i].vibrato) {
			v->flags |= IT_F_VIBRATO;
			v->vib_type = 0;
			v->vib_pos = 0;        /* the sine's 0: the slide leaves what it's given */
			v->vib_depth = 60;
		}
		if (runs[i].hertz) {
			if (runs[i].arpeggio)
				f = wrapped(f * 131072 / 65536);
			if (runs[i].envelope == 64)
				f = wrapped(f * 164545 / 65536);
			if (runs[i].autovib)
				f = wrapped(f - (f * 59880 / 65536 - f));
			inc = f * ((int64_t)1 << 32) / 48000;
			CHECK((f < 0) == runs[i].backward, "run %d: the pitch is %ld", (int)i, (long)f);
		} else {
			/* far past 2^24 - 1, which is as long as a period gets: 8363 x 1712 x 16 / that is 13 */
			inc = ((int64_t)13 << 28) / 48000;
		}
		it_voice_update(&tabby_player_it_of(p)->en, v, 0);
		CHECK(v->inc == inc, "run %d, envelope %s: increment %lld, not %lld", (int)i, down ? "down" : "up", (long long)v->inc,
			(long long)inc);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* ------------------------------------------------------------------------ */
/* An idle player's ticks (SPEC-player-it-control 6.5): none starts a row */

static int idle_ticks, idle_first;

static void see_idle(void *user, const struct it_player *ip, int ended)
{
	(void)user;
	(void)ended;
	if (ip->mode != TABBY_MODE_IDLE)
		return;
	idle_ticks++;
	idle_first += ip->en.t.first || ip->en.t.row_pass;
}

static void idle(int n, char **files)
{
	static int16_t buf[2 * 44100];
	int i, k;

	for (i = 0; i < n; i++) {
		struct tabby_player_options po;
		struct it_player *ip;
		tabby_player *p;

		defaults(&po);
		p = player_for(files[i], &po);
		if (!p)
			continue;
		ip = tabby_player_it_of(p);
		ip->hook = see_idle;
		tabby_player_render(p, buf, 5000, TABBY_PLAYER_S16);
		tabby_player_stop(p);
		tabby_player_render(p, buf, 44100, TABBY_PLAYER_S16);
		tabby_player_play_row(p, 0, 0);
		/* a slow song's row takes a while */
		for (k = 0; k < 60 && ip->mode != TABBY_MODE_IDLE; k++)
			tabby_player_render(p, buf, 44100, TABBY_PLAYER_S16);
		/* a row at speed 0 has 2^32 ticks */
		if (!ip->en.t.speed)
			tabby_player_stop(p);
		tabby_player_render(p, buf, 44100, TABBY_PLAYER_S16);
		/* a song at tempo 0 ends in its first tick instead */
		CHECK(!idle_first && (ip->mode == TABBY_MODE_IDLE || (!ip->en.tempo && tabby_player_ended(p))),
			"%s: %d idle ticks start a row", files[i], idle_first);
		idle_first = 0;
		tabby_player_destroy(p);
	}
	CHECK(idle_ticks > 0, "nothing tested");
}

/* ------------------------------------------------------------------------ */
/* Notes played like a tracker key (TABBY_NOTE_TRACKER_KEY, SPEC-edit 6.8) */

/* A player inside the module's held note, and the instrument to change */
static struct it_player *key_player(tabby_player **p, const struct past *c, size_t frames)
{
	static int32_t buf[2 * 16 * ROW];

	*p = past_player(c, buf, frames);
	return tabby_player_it_of(*p);
}

static struct tabby_song_instrument *key_instrument(struct it_player *ip)
{
	return (struct tabby_song_instrument *)it_instrument(&ip->en, 1);
}

static uint32_t key_flags;       /* besides TABBY_NOTE_TRACKER_KEY */

static uint32_t key(tabby_player *p, uint32_t sample, int instrument, int note, int volume)
{
	struct tabby_note n;
	uint32_t id = 99;

	memset(&n, 0, sizeof(n));
	n.size = sizeof(n);
	n.flags = TABBY_NOTE_TRACKER_KEY | key_flags;
	n.start = 77;                 /* not read */
	n.sample = sample;
	n.cell.instrument = (uint16_t)instrument;
	n.cell.note = (uint16_t)note;
	if (volume >= 0) {
		n.cell.type[0] = TABBY_CMD_IT_VOLUME;
		n.cell.param[0] = (uint8_t)volume;
	}
	CHECK(tabby_player_note_on(p, &n, &id) == TABBY_PLAYER_OK, "key");
	return id;
}

static void key_channel(void)
{
	struct past c = { 1, 0, 1, 1, -1, 0 };
	tabby_player *p;
	struct it_player *ip = key_player(&p, &c, ROW + 100);
	struct tabby_song_instrument *I = key_instrument(ip);
	struct it_voice *v = &ip->v[0];
	const uint32_t rng = ip->en.rng;
	const int64_t before = v->pos;
	static int32_t buf[2 * ROW];
	size_t k;
	int loud = 0, left;

	/* what an earlier note and the song left on the channel */
	I->cutoff = 0x80 | 127;
	I->resonance = 0x80 | 77;
	I->vol_swing = 9;
	I->pan_swing = 7;
	I->pan = 40;
	v->reso = 77;
	v->cvol = 20;
	v->pan = 200;
	v->flags |= IT_F_SURROUND | IT_F_GLISSANDO | IT_F_FILTER | IT_F_KEYOFF;

	CHECK(key(p, 1, 0, 61, 32), "a sample alone sounds");
	CHECK(v->reso == 0 && v->cutoff == 127 && v->cvol == 64 && v->pan == 128 && v->span == 201 && v->vol == 128 && v->ins == 0
		&& v->smp == 1 && v->lastins == IT_NO_LAST && v->pos == 0 && before != 0 && !v->vswing && !v->pswing
		&& !(v->flags & (IT_F_SURROUND | IT_F_GLISSANDO | IT_F_FILTER | IT_F_KEYOFF)),
		"a sample alone: res %d cut %d chan %d pan %d saved %d vol %d last %d", v->reso, v->cutoff, v->cvol, v->pan, v->span,
		v->vol, v->lastins);
	CHECK(!background(ip), "a sample alone moves the old note");
	/* nothing until the next tick */
	left = (int)ip->frames_left;
	tabby_player_render(p, buf, (size_t)left, TABBY_PLAYER_S32);
	for (k = 0; k < 2 * (size_t)left; k++)
		loud += buf[k] != 0;
	CHECK(left > 100 && !loud, "%d samples before the next tick", loud);
	tabby_player_render(p, buf, 900, TABBY_PLAYER_S32);
	for (k = 0; k < 2 * 900; k++)
		loud += buf[k] != 0;
	CHECK(loud > 1000, "silent after the next tick");

	/* an instrument: its filter, its swings as they are, and the old note's action */
	CHECK(key(p, 0, 1, 61, -1), "an instrument sounds");
	CHECK(v->reso == 77 && v->cutoff == 127 && v->vswing == 9 && v->pswing == 7 && v->ins == 1 && v->lastins == 1
		&& v->vol == 256 && ip->en.rng == rng, "an instrument: res %d swings %d %d", v->reso, v->vswing, v->pswing);
	CHECK(!background(ip) == (v->nna == 0), "an instrument: the old note");
	/* an empty slot, and a map with nothing in it */
	CHECK(!key(p, 200, 0, 61, -1) && v->smp == 200 && !v->plen, "an empty slot");
	I->sample_map[60] = 0;
	CHECK(!key(p, 1, 1, 61, -1) && !v->plen && v->smp == 1, "a chosen sample with an instrument that maps nothing");
	tabby_player_destroy(p);
}

/* A key that names nothing: silence, or the channel's last number */
static void key_numbers(void)
{
	int instruments;

	for (instruments = 0; instruments < 2; instruments++) {
		const struct past c = { instruments, 0, 1, 1, -1, 0 };
		static int32_t buf[2 * 960], same[2 * 960];
		tabby_player *p, *q;
		struct it_player *ip = key_player(&p, &c, ROW + 100);
		struct it_voice *v = &ip->v[0];
		int k;

		key_player(&q, &c, ROW + 100);
		CHECK(v->lastins == 1, "the song's number: %d", v->lastins);
		key_flags = TABBY_NOTE_LAST_NUMBER;
		CHECK(key(p, 0, 0, 65, -1) && v->note == 65 && v->smp == 1 && v->lastins == 1, "mode %d: the last number", instruments);
		tabby_player_destroy(p);

		/* nothing given: the old note goes on, and the channel has no last number */
		ip = key_player(&p, &c, ROW + 100);
		v = &ip->v[0];
		key_flags = 0;
		CHECK(!key(p, 0, 0, 65, -1) && v->note == 61 && v->has_data && v->lastins == IT_NO_LAST, "mode %d: no number",
			instruments);
		tabby_player_render(p, buf, 960, TABBY_PLAYER_S32);
		tabby_player_render(q, same, 960, TABBY_PLAYER_S32);
		CHECK(!memcmp(buf, same, sizeof(buf)), "mode %d: no number is heard", instruments);
		/* so the last one is nothing now */
		key_flags = TABBY_NOTE_LAST_NUMBER;
		CHECK(!key(p, 0, 0, 65, -1) && v->note == 61 && v->lastins == IT_NO_LAST, "mode %d: the last after none", instruments);
		/* a channel that has had none keeps its 0 */
		CHECK(!key(p, 0, 0, 65, -1), "again");
		ip->v[0].lastins = 0;
		CHECK(!key(p, 0, 0, 65, -1) && v->lastins == 0, "mode %d: a last number of 0 becomes %d", instruments, v->lastins);
		/* and the flag is nothing without the other */
		for (k = 0; k < 2; k++) {
			struct tabby_note n;
			uint32_t id;

			memset(&n, 0, sizeof(n));
			n.size = sizeof(n);
			n.channel = 2;
			n.cell.note = 61;
			n.cell.instrument = 1;
			n.flags = k ? TABBY_NOTE_LAST_NUMBER : 0;
			tabby_player_note_on(k ? q : p, &n, &id);
			CHECK(!(id & IT_KEY_ID), "the flag alone");
		}
		key_flags = 0;
		tabby_player_destroy(p);
		tabby_player_destroy(q);
	}
}

/* What the song's later cells do on the channel */
static void key_after(void)
{
	struct past c = { 1, 0, 1, 1, 64, 0 };
	tabby_player *p;
	struct it_player *ip;
	int number;

	for (number = 0; number < 2; number++) {
		static int32_t buf[2 * ROW];

		c.number = number;
		ip = key_player(&p, &c, 7 * ROW + 100);
		key(p, 1, 0, 61, -1);
		tabby_player_render(p, buf, ROW, TABBY_PLAYER_S32);
		CHECK((ip->v[0].note == 65) == number && ip->cur_row == 8, "row 8 plays note %d after a sample alone, number %d",
			ip->v[0].note, number);
		tabby_player_destroy(p);
	}
}

static void key_release(void)
{
	struct past c = { 1, 0, 1, 1, 64, 1 };
	static int32_t buf[2 * ROW];
	tabby_player *p;
	struct it_player *ip = key_player(&p, &c, 7 * ROW + 100);
	struct tabby_note n;
	uint32_t id = key(p, 0, 1, 61, -1), other;

	/* the song has started a note of its own since */
	tabby_player_render(p, buf, ROW, TABBY_PLAYER_S32);
	CHECK(ip->v[0].note == 65 && !(ip->v[0].flags & IT_F_KEYOFF), "the song's note");
	tabby_player_note_off(p, id, TABBY_NOTE_RELEASE);
	CHECK(ip->v[0].flags & IT_F_KEYOFF, "a release acts on the song's note");
	ip->v[0].flags &= ~(uint32_t)IT_F_KEYOFF;
	tabby_player_note_off(p, id, TABBY_NOTE_RELEASE);
	tabby_player_note_off(p, 0, TABBY_NOTE_RELEASE);
	CHECK(!(ip->v[0].flags & IT_F_KEYOFF), "a second release acts");

	/* another recorded note takes the release's place; the first one's copy goes on */
	id = key(p, 0, 1, 61, -1);
	other = key(p, 0, 1, 63, -1);
	tabby_player_note_off(p, id, TABBY_NOTE_RELEASE);
	CHECK(!(ip->v[0].flags & IT_F_KEYOFF), "a release after another note");
	tabby_player_note_off(p, 0, TABBY_NOTE_RELEASE);
	CHECK(ip->v[0].flags & IT_F_KEYOFF, "a release of everything");
	(void)other;

	/* stop acts on the note itself */
	id = key(p, 0, 1, 61, -1);
	tabby_player_note_off(p, id, TABBY_NOTE_STOP);
	CHECK(ip->v[0].fade == 0 && (ip->v[0].flags & IT_F_NOTEFADE), "stop");

	/* control notes and none go in too, but only with the flag */
	memset(&n, 0, sizeof(n));
	n.size = sizeof(n);
	n.cell.note = TABBY_NOTE_OFF;
	CHECK(tabby_player_note_on(p, &n, &id) == TABBY_PLAYER_ERR_ARGUMENT, "a note off as a plain cell");
	id = key(p, 0, 1, 61, -1);
	CHECK(key(p, 0, 0, TABBY_NOTE_OFF, -1) == 0 && (ip->v[0].flags & IT_F_KEYOFF), "a note off");
	CHECK(key(p, 0, 0, 0, -1) == 0, "no note");
	n.flags = TABBY_NOTE_TRACKER_KEY;
	n.cell.note = 61;
	n.cell.instrument = 2;
	CHECK(tabby_player_note_on(p, &n, &id) == TABBY_PLAYER_ERR_ARGUMENT, "an absent instrument");
	tabby_player_destroy(p);
}

/* Saved between the key and its tick, and during the note */
static void key_states(void)
{
	static int32_t a[2 * 4 * ROW], b[2 * 4 * ROW];
	struct past c = { 1, 0, 1, 1, 64, 0 };
	int when, alone;

	for (when = 0; when < 2; when++)
		for (alone = 0; alone < 2; alone++) {
			tabby_player *p, *q;
			struct it_player *ip = key_player(&p, &c, 6 * ROW + 100);
			size_t size;
			uint8_t *s;

			key_instrument(ip)->vol_swing = 30;
			key(p, alone, !alone, 63, 40);
			if (when)
				tabby_player_render(p, a, 1500, TABBY_PLAYER_S32);
			s = save(p, &size);
			ip = key_player(&q, &c, 10);
			key_instrument(ip)->vol_swing = 30;
			CHECK(s && tabby_player_load_state(q, s, size) == TABBY_PLAYER_OK && ip->v[0].lastins == (alone ? IT_NO_LAST : 1),
				"key: load, last instrument %d", ip->v[0].lastins);
			tabby_player_render(p, a, 4 * ROW, TABBY_PLAYER_S32);
			tabby_player_render(q, b, 4 * ROW, TABBY_PLAYER_S32);
			CHECK(!memcmp(a, b, sizeof(a)), "key: a state %s, sample alone %d", when ? "during the note" : "before its tick",
				alone);
			free(s);
			tabby_player_destroy(p);
			tabby_player_destroy(q);
		}
}

/* After the song's end the other channels' voices and the count of ticks go on */
static void key_after_end(void)
{
	static int32_t buf[2 * 17 * ROW];
	const struct past c = { 1, 0, 1, 1, -1, 0 };
	tabby_player *p;
	struct it_player *ip = key_player(&p, &c, 100);
	struct tabby_note n;
	uint32_t id;
	int64_t pos;

	/* a held note on another channel */
	memset(&n, 0, sizeof(n));
	n.size = sizeof(n);
	n.channel = 1;
	n.sample = 1;
	n.cell.note = 61;
	tabby_player_note_on(p, &n, &id);
	tabby_player_render(p, buf, 17 * ROW, TABBY_PLAYER_S32);
	CHECK(tabby_player_ended(p) && ip->v[1].has_data && ip->en.t.remain == 6, "the end: %u ticks left", ip->en.t.remain);
	pos = ip->v[1].pos;
	CHECK(key(p, 1, 0, 61, -1), "a key after the end");
	CHECK(tabby_player_render(p, buf, 960, TABBY_PLAYER_S32) == 960 && ip->mode == TABBY_MODE_IDLE && ip->en.t.remain == 5
		&& ip->v[1].has_data && ip->v[1].pos != pos && ip->v[0].has_data, "after it: %u ticks left", ip->en.t.remain);
	tabby_player_destroy(p);
}

static void tracker_key(int n, char **files)
{
	(void)n;
	(void)files;
	key_channel();
	key_numbers();
	key_after();
	key_release();
	key_states();
	key_after_end();
}

/* ------------------------------------------------------------------------ */
/* A rebind with a note sounding: the same number is still the same sample and
 * instrument, whatever the new records hold */

enum { SAME, OTHER_VOLUME, OTHER_LOOP, OTHER_WAVEFORM, OTHER_CHANNEL };

/* The module with a check for duplicates in its instrument, and one of the changes */
static int rebind_song(const struct past *c, int ruleset, int change, struct tabby_song *song)
{
	uint8_t m[1024];
	const size_t size = past_module(m, c);
	uint8_t *s = m + (m[198] | m[199] << 8);
	struct tabby_song_options so;
	struct tabby_song_instrument *I;

	if (change == OTHER_VOLUME)
		s[19] = 20;
	else if (change == OTHER_LOOP)
		w16(s + 52, 32);
	else if (change == OTHER_CHANNEL)
		m[0x80] = 40;
	else if (change == OTHER_WAVEFORM)
		memset(m + (s[72] | s[73] << 8), 30, 64);
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	if (tabby_song_import(m, size, &so, song) != TABBY_SONG_OK)
		return -1;
	if (c->instruments) {
		I = (struct tabby_song_instrument *)song->instruments->ins[0];
		I->dct = 3;           /* by instrument, and cut */
		I->dca = 0;
	}
	return 0;
}

static void rebind_numbers(int n, char **files)
{
	static const int rulesets[] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	static int32_t a[2 * 6 * ROW], b[2 * 6 * ROW];
	int r, instruments, note, change;

	(void)n;
	(void)files;
	for (r = 0; r < 3; r++)
		for (instruments = 0; instruments < 2; instruments++)
			for (note = 0; note < 2; note++)
				for (change = SAME; change <= OTHER_WAVEFORM; change++) {
					/* row 8 has the number, alone or with a note */
					const struct past c = { instruments, 0, 1, 1, note ? 60 : -1, 1 };
					struct tabby_player_options po;
					struct tabby_song song, still, other;
					tabby_player *p = NULL, *q = NULL;
					int same;

					defaults(&po);
					po.rate = 48000;
					po.ruleset = rulesets[r];
					if (rebind_song(&c, po.ruleset, SAME, &song) || rebind_song(&c, po.ruleset, SAME, &still)
					    || rebind_song(&c, po.ruleset, change, &other)
					    || tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK
					    || tabby_player_create(&q, still.sequence, &po) != TABBY_PLAYER_OK) {
						CHECK(0, "rebind numbers: rules %d", r);
						return;
					}
					tabby_player_render(p, a, 4 * ROW, TABBY_PLAYER_S32);
					tabby_player_render(q, b, 4 * ROW, TABBY_PLAYER_S32);
					tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
					CHECK(tabby_player_rebind(p) == TABBY_PLAYER_OK, "rebind numbers: rebind");
					tabby_player_render(p, a, 4 * ROW, TABBY_PLAYER_S32);
					tabby_player_render(q, b, 4 * ROW, TABBY_PLAYER_S32);
					CHECK(!memcmp(a, b, 4 * ROW * 8), "rules %d, change %d: the note goes on", r, change);
					tabby_player_render(p, a, 6 * ROW, TABBY_PLAYER_S32);
					tabby_player_render(q, b, 6 * ROW, TABBY_PLAYER_S32);
					same = !memcmp(a, b, sizeof(a));
					if (change == SAME)
						CHECK(same, "rules %d, instruments %d, note %d: an equal bank changes the song", r, instruments,
							note);
					else if (note)
						CHECK(change == OTHER_LOOP || !same, "rules %d, instruments %d: a new note doesn't take change %d", r,
							instruments, change);
					else if (r == 0) {
						/* the number alone: the note carries on in its old data and loop, at
						 * the new default volume */
						const struct it_voice *v = &tabby_player_it_of(p)->v[0], *w = &tabby_player_it_of(q)->v[0];

						CHECK(v->pos == w->pos && v->plen == w->plen && v->has_data
							&& (v->vol == w->vol) == (change != OTHER_VOLUME) && same == (change != OTHER_VOLUME),
							"instruments %d, change %d: the number alone starts the sample", instruments, change);
					}
					tabby_player_destroy(p);
					tabby_player_destroy(q);
					tabby_song_release(&song);
					tabby_song_release(&still);
					tabby_song_release(&other);
				}
}

/* A snapshot's channel volume and fade, in the same units under every rule set */
static void snapshot_units(int n, char **files)
{
	static const int rulesets[] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	static int32_t buf[2 * 8 * ROW];
	/* the note is released on row 8, and its instrument fades it out */
	const struct past c = { 1, 0, 1, 1, 255, 0 };
	int r;

	(void)n;
	(void)files;
	for (r = 0; r < 3; r++) {
		struct tabby_player_options po;
		struct tabby_player_snapshot s;
		struct tabby_player_voice v, first;
		struct tabby_song song;
		tabby_player *p = NULL;

		defaults(&po);
		po.rate = 48000;
		po.ruleset = rulesets[r];
		CHECK(rebind_song(&c, po.ruleset, OTHER_CHANNEL, &song) == 0, "units: import");
		((struct tabby_song_instrument *)song.instruments->ins[0])->fadeout = 1024;
		if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
			CHECK(0, "units: create");
			return;
		}
		s.size = sizeof(s);
		tabby_player_render(p, buf, 100, TABBY_PLAYER_S32);
		CHECK(tabby_player_snapshot(p, &s, &first, 1) == 1 && first.channel_volume == 40 && first.fade == 65535,
			"rules %d: channel volume %d, fade %d", r, first.channel_volume, first.fade);
		tabby_player_render(p, buf, 8 * ROW, TABBY_PLAYER_S32);
		tabby_player_render(p, buf, 10 * 960, TABBY_PLAYER_S32);
		CHECK(tabby_player_snapshot(p, &s, &v, 1) == 1 && (v.flags & TABBY_VOICE_FADING) && v.fade > 0 && v.fade < 65000
			&& abs(v.final_volume - (int)((int64_t)first.final_volume * v.fade / 65535)) < 700,
			"rules %d: fade %d, final volume %d from %d", r, v.fade, v.final_volume, first.final_volume);
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
}

/* The MIDI messages posted since the last look: how many, and how many of them are
 * note-ons and note-offs */
struct midi_count {
	int all, on, off;
};

static struct midi_count midi_seen(tabby_event_ring *ring)
{
	struct midi_count c = { 0, 0, 0 };
	struct tabby_event ev;

	while (tabby_event_ring_pop(ring, &ev))
		if (ev.type == TABBY_EVENT_SONG_MIDI) {
			c.all++;
			c.on += (ev.id & 0xF0) == 0x90 && (ev.id >> 16 & 0x7F);
			c.off += (ev.id & 0xF0) == 0x80 || ((ev.id & 0xF0) == 0x90 && !(ev.id >> 16 & 0x7F));
		}
	return c;
}

/* What a cell on channel 0 sends when the count stands at t, by the table of
 * SPEC-player-it-control 11.4. The press has the cell; a row's later ticks only act on
 * SCx and SDx. *note says whether a note is tracked. */
static struct midi_count midi_table(int effect, int param, int t, int press, int *note)
{
	const int hi = effect == 'S' ? param >> 4 : 0, x = param & 15;
	struct midi_count c = { 0, 0, 0 };
	int all, cut = 0;

	if (hi == 0xC) {
		cut = t == x;
		all = t == 0 && x;
	} else if (hi == 0xD) {
		all = t == x;
	} else {
		all = t == 0 || (press && effect != 'S');
	}
	c.off = (all || cut) && *note;
	c.on = all;
	*note = all ? 1 : cut ? 0 : *note;
	return c;
}

/* What a key sends, on a stopped song and in a playing one */
static void key_midi(int count, char **files)
{
	static const struct { int effect, param; } fx[] = {
		{ 0, 0 }, { 'D', 4 }, { 'S', 0xC2 }, { 'S', 0xC0 }, { 'S', 0xD2 }, { 'S', 0xD0 }, { 'S', 0x91 },
	};
	static int16_t buf[2 * 960];
	const struct past c = { 1, 0, 1, 1, -1, 0 };
	size_t f;
	int at, k, playing;

	(void)count;
	(void)files;
	for (f = 0; f < sizeof(fx) / sizeof(fx[0]); f++)
		for (at = 0; at < 12; at++) {
			struct tabby_player_options po;
			struct tabby_song song;
			struct tabby_note n;
			struct midi_count m, want;
			tabby_event_ring *ring = NULL;
			tabby_player *p = NULL;
			struct it_player *ip;
			uint32_t id;
			int note;

			playing = at >= 6;
			CHECK(rebind_song(&c, TABBY_SONG_RULES_IT, SAME, &song) == 0 && tabby_event_ring_create(&ring, 1024, NULL) == 0,
				"key MIDI: song");
			((struct tabby_song_instrument *)song.instruments->ins[0])->midi_channel_mask = 1;
			defaults(&po);
			po.rate = 48000;
			po.events = ring;
			po.midi_events = 1;
			if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
				CHECK(0, "key MIDI: create");
				return;
			}
			tabby_song_release(&song);
			ip = tabby_player_it_of(p);
			/* the module is too old to have macros */
			strcpy((char *)ip->macros + 32 * IT_MACRO_START, "FF");
			strcpy((char *)ip->macros + 32 * IT_MACRO_NOTE_ON, "9c n v");
			strcpy((char *)ip->macros + 32 * IT_MACRO_NOTE_OFF, "9c n 0");
			if (!playing)
				tabby_player_stop(p);
			for (k = 0; k < 12 + at % 6; k++)
				tabby_player_render(p, buf, 960, TABBY_PLAYER_S16);
			m = midi_seen(ring);
			CHECK(playing ? m.on == 1 : !m.all, "%d messages before any key", m.all);
			note = playing;

			memset(&n, 0, sizeof(n));
			n.size = sizeof(n);
			n.flags = TABBY_NOTE_TRACKER_KEY;
			n.cell.note = 61;
			n.cell.instrument = 1;
			if (fx[f].effect) {
				n.cell.type[1] = (uint16_t)TABBY_CMD_IT_LETTER(fx[f].effect);
				n.cell.param[1] = (uint8_t)fx[f].param;
			}
			want = midi_table(fx[f].effect, fx[f].param, (int)(ip->en.t.remain % ip->en.t.speed), 1, &note);
			tabby_player_note_on(p, &n, &id);
			for (k = 0; k < 20; k++) {
				const uint32_t row = ip->cur_row;

				tabby_player_render(p, buf, 960, TABBY_PLAYER_S16);
				if (playing && k < 6 && ip->cur_row == row) {
					const struct midi_count later = midi_table(fx[f].effect, fx[f].param,
						(int)(ip->en.t.remain % ip->en.t.speed), 0, &note);

					want.on += later.on;
					want.off += later.off;
				} else if (playing) {
					/* the next row's cell is an empty one */
					note |= 2;
				}
				m = midi_seen(ring);
				CHECK(m.on == want.on && m.off == want.off, "%s, effect %X, tick %d: %d note-ons and %d note-offs %d ticks "
					"after the key, not %d and %d", playing ? "playing" : "stopped", (unsigned)fx[f].param, at % 6, m.on, m.off, k,
					want.on, want.off);
				want.on = want.off = 0;
				if (note & 2)
					break;
			}
			/* a second key ends a note that's still there */
			n.cell.type[1] = 0;
			n.cell.param[1] = 0;
			tabby_player_note_on(p, &n, &id);
			tabby_player_render(p, buf, 960, TABBY_PLAYER_S16);
			m = midi_seen(ring);
			CHECK(m.on == 1 && m.off == (note & 1), "effect %X, tick %d: a second key: %d on, %d off", (unsigned)fx[f].param, at,
				m.on, m.off);
			tabby_player_destroy(p);
			tabby_event_ring_destroy(ring);
		}
}

int main(int argc, char **argv)
{
	static const struct { const char *name; void (*run)(int, char **); } cases[] = {
		{ "forms", forms }, { "seeks", seeks }, { "events", events }, { "mute", mute }, { "rebind", rebind },
		{ "options", options }, { "states", states }, { "edits", edits }, { "oom", oom }, { "fuzz", fuzz },
		{ "fuzz-states", fuzz_states }, { "empty-envelope", empty_envelope },
		{ "gaussian", gaussian }, { "durations", durations }, { "speed-0", speed_0 }, { "tracker-mute", tracker_mute },
		{ "mute-tail", mute_tail },
		{ "mute-mark", mute_mark }, { "voice-limit", voice_limit }, { "past-count", past_count },
		{ "restored-pan", restored_pan }, { "tracker-compat", tracker_compat },
		{ "pitch-range", pitch_range }, { "idle", idle },
		{ "tracker-key", tracker_key }, { "rebind-numbers", rebind_numbers },
		{ "snapshot-units", snapshot_units }, { "key-midi", key_midi },
	};
	size_t i;

	if (argc >= 4 && !strcmp(argv[1], "renders")) {
		renders(argv[2], argc - 3, argv + 3);
	} else if (argc >= 4 && !strcmp(argv[1], "reference")) {
		reference(argv[2], argc - 3, argv + 3);
	} else if (argc >= 4 && !strcmp(argv[1], "stops")) {
		stops(argv[2], argc - 3, argv + 3);
	} else if (argc >= 4 && !strcmp(argv[1], "write")) {
		FILE *f = fopen(argv[2], "w");

		if (!f)
			return 1;
		render_lines(argc - 3, argv + 3, f);
		return fclose(f) != 0 || bad;
	} else {
		for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
			if (argc >= 2 && !strcmp(argv[1], cases[i].name))
				break;
		if (i == sizeof(cases) / sizeof(cases[0])) {
			fprintf(stderr, "usage: it-player-test CASE [LIST] FILE...\n");
			return 2;
		}
		cases[i].run(argc - 2, argv + 2);
	}
	if (bad) {
		fprintf(stderr, "FAIL it player %s: %d\n", argv[1], bad);
		return 1;
	}
	printf("ok   it player %s\n", argv[1]);
	return 0;
}
