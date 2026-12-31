/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests of tabby/player.h with the BASS rule sets.
 *
 *   player-test renders DIR LIST    renders DIR's modules and compares with LIST
 *   player-test write DIR LIST      writes LIST from the current renders
 *   player-test oom DIR             fails each allocation of create and set_options in turn
 *   player-test options DIR         argument errors of create and set_options
 *   player-test max-rate FILE...    a max_rate: rates that change in the middle of a tick, with
 *                                   an allocator that fails
 *   player-test formats DIR         the 32-bit forms against the 16-bit form
 *   player-test hashes SECONDS FILE...  prints render hashes of any modules, for
 *                                   comparing two builds of the player
 *   player-test seeks FILE...       the play-through seek against rendering to the
 *                                   target, and the keep and cut seeks
 *   player-test events FILE...      row, wrap and end events
 *   player-test mute FILE...        mute and solo keep the channels running
 *   player-test rebind FILE...      rebinding to equal assets changes nothing
 *   player-test rebind-points FILE...  the same at many places in a song
 *   player-test math                samebits' ln, sin and exp2 against libtabby's pins
 *   player-test stopback DIR        the STOPBACK flag on the jump-back vectors
 *   player-test delay-repeat DIR    a delayed note under a pattern delay
 *   player-test gslide-delay DIR    an XM global volume slide under a pattern delay
 *   player-test tremor-note DIR     IT tremor across two notes
 *   player-test s3m-effects DIR     S3M C, V, X and S effects against BASS's traces
 *   player-test loud-ramps DIR      ramps that go over the end of 32 bits
 *   player-test wild-filter DIR     a filter that grows to infinity and NaN
 *   player-test xm-loop DIR         an XM instrument that starts in the song's second pass
 *   player-test rates LIST DIR      BASS 1.8's own renders at other rates and in mono
 *   player-test left-loop DIR       pattern loops that a jump leaves early, or that never end
 *   player-test note-cut DIR        SC0 with and without a note
 *   player-test blank-patterns DIR  orders that name blank, absent and missing patterns
 *   player-test import-rules DIR    songs imported under one rule set and played under another
 *   player-test mono FILE...        mono's call-size rule
 *   player-test fuzz FILE...        cut and damaged modules through the player
 *   player-test s6x-row DIR         an S3M's S6x beside a loop, a jump, a break and an SEx
 *   player-test restarts DIR        an order of 255 on 1.8 with a loop left
 *   player-test posloop DIR         seeks during a pattern loop against the traced rows
 *   player-test posloop-wav MODULE RULESET NAME CALL OUT.wav
 *                                   one pattern-loop seek scenario's output, for the WAV gate
 *
 * The render list holds the player's own earlier renders of the synthetic
 * modules that tools/gen-player-vectors.py writes. It's a regression check
 * of the player against itself; the reference renders are checked outside
 * this repository. */

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "samebits/f64.h"
#include "player/bass/bass.h"
#include "player/player-internal.h"
#include "tabby/asset.h"
#include "tabby/edit.h"
#include "tabby/player.h"
#include "tabby/preview.h"
#include "tabby/song.h"
#include "sha256.h"
#define LEND_IMPORT
#include "../lend.h"

struct counting {
	unsigned long calls, fail_at;
	size_t live;
	size_t ceiling;         /* refuse anything larger, when it isn't 0 */
};

static void *c_alloc(void *user, size_t size)
{
	struct counting *c = user;
	c->calls++;
	if (c->fail_at && c->calls == c->fail_at)
		return NULL;
	if (c->ceiling && size > c->ceiling)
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

static int import(const char *path, int ruleset, struct tabby_song *song)
{
	struct tabby_song_options so;
	size_t size = 0;
	void *d = read_file(path, &size);
	int err;

	if (!d)
		return -1;
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	err = lend_import(d, size, &so, song);
	free(d);
	return err;
}

/* the .it files of dir, sorted */
static int list_dir(const char *dir, char names[][64], int max)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	int n = 0, i, j;

	if (!d)
		return 0;
	while ((e = readdir(d)) != NULL && n < max) {
		const size_t l = strlen(e->d_name);
		if (l > 3 && l < 64 && !strcmp(e->d_name + l - 3, ".it"))
			strcpy(names[n++], e->d_name);
	}
	closedir(d);
	for (i = 1; i < n; i++)
		for (j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
			char t[64];
			strcpy(t, names[j]);
			strcpy(names[j], names[j - 1]);
			strcpy(names[j - 1], t);
		}
	return n;
}

static const struct { const char *name; int ruleset; uint32_t flags; } configs[] = {
	{ "bass20", TABBY_SONG_RULES_BASS20, 0 },
	{ "bass18", TABBY_SONG_RULES_BASS18, 0 },
};

/* one render line: file, rule set, call size, format, sha256 */
static int render_lines(const char *dir, FILE *out)
{
	char names[64][64];
	const int n = list_dir(dir, names, 64);
	static const unsigned calls[] = { 1000, 4096 };
	int i, k, m, f, bad = 0;

	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++)
			for (m = 0; m < 2; m++)
				for (f = 0; f < 2; f++) {
					char path[512], hex[65];
					struct tabby_song song;
					struct tabby_player_options po;
					tabby_player *p;
					struct sha256 h;
					float buf[4096 * 2];
					size_t done = 0;

					snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
					if (import(path, configs[k].ruleset, &song) != TABBY_SONG_OK) {
						fprintf(stderr, "FAIL import %s\n", path);
						bad++;
						continue;
					}
					tabby_player_options_default(&po);
					po.ruleset = configs[k].ruleset;
					po.rate = 44100;
					if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
						fprintf(stderr, "FAIL create %s\n", path);
						tabby_song_release(&song);
						bad++;
						continue;
					}
					tabby_song_release(&song);
					sha256_init(&h);
					while (done < 3 * 44100) {
						const size_t got = tabby_player_render(p, buf, calls[m],
							f ? TABBY_PLAYER_FLOAT : TABBY_PLAYER_S16);
						sha256_update(&h, buf, got * (f ? 8 : 4));
						done += got;
						if (got < calls[m])
							break;
					}
					tabby_player_destroy(p);
					sha256_hex(&h, hex);
					fprintf(out, "%s %s %u %s %s\n", names[i], configs[k].name, calls[m],
						f ? "float" : "s16", hex);
				}
	return bad;
}

static int check_renders(const char *dir, const char *list)
{
	char *want, *got;
	size_t wn = 0, gn;
	FILE *t = tmpfile();
	int bad;

	if (!t)
		return 1;
	bad = render_lines(dir, t);
	gn = (size_t)ftell(t);
	rewind(t);
	got = malloc(gn + 1);
	if (!got || fread(got, 1, gn, t) != gn)
		return 1;
	fclose(t);
	want = read_file(list, &wn);
	if (!want || wn != gn || memcmp(want, got, gn) != 0) {
		fprintf(stderr, "FAIL renders differ from %s\n", list);
		bad++;
	}
	if (!bad)
		printf("ok   player renders: %s\n", list);
	free(want);
	free(got);
	return bad != 0;
}

static int write_renders(const char *dir, const char *list)
{
	FILE *f = fopen(list, "w");
	int bad;

	if (!f)
		return 1;
	bad = render_lines(dir, f);
	return (fclose(f) != 0 || bad) ? 1 : 0;
}

/* Every allocation of create, and of set_options with a new rate, failed in
 * turn: the call fails with out of memory and leaves nothing behind. */
static int oom(const char *dir)
{
	char names[64][64];
	const int n = list_dir(dir, names, 64);
	int i, k, bad = 0;
	unsigned long sweeps = 0;

	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++) {
			char path[512];
			struct tabby_song song;
			struct counting c;
			struct tabby_song_allocator a;
			struct tabby_player_options po;
			unsigned long total;
			tabby_player *p;

			snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
			if (import(path, configs[k].ruleset, &song) != TABBY_SONG_OK)
				return 1;
			memset(&c, 0, sizeof(c));
			a.alloc = c_alloc;
			a.free = c_free;
			a.user = &c;
			tabby_player_options_default(&po);
			po.ruleset = configs[k].ruleset;
			po.allocator = &a;
			/* the play-through seek's record is reserved at create */
			po.playthrough = k == 0;
			if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
				return 1;
			tabby_player_destroy(p);
			total = c.calls;
			for (c.fail_at = 1; c.fail_at <= total; c.fail_at++) {
				int e;
				c.calls = 0;
				e = tabby_player_create(&p, song.sequence, &po);
				if (e != TABBY_PLAYER_ERR_NOMEM || p || c.live) {
					fprintf(stderr, "FAIL oom %s %s at %lu: %d, %lu bytes left\n", names[i],
						configs[k].name, c.fail_at, e, (unsigned long)c.live);
					bad++;
				}
				sweeps++;
			}
			/* a new rate: its one allocation fails, the player keeps the old */
			c.fail_at = 0;
			c.calls = 0;
			if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
				return 1;
			c.fail_at = c.calls + 1;
			po.rate = 22050;
			if (tabby_player_set_options(p, &po) != TABBY_PLAYER_ERR_NOMEM) {
				fprintf(stderr, "FAIL oom set_options %s\n", names[i]);
				bad++;
			}
			c.fail_at = 0;
			if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK) {
				fprintf(stderr, "FAIL set_options %s\n", names[i]);
				bad++;
			}
			tabby_player_destroy(p);
			if (c.live) {
				fprintf(stderr, "FAIL leak %s\n", names[i]);
				bad++;
			}
			tabby_song_release(&song);
		}
	if (!bad)
		printf("ok   player oom: %lu creates failed in turn\n", sweeps);
	return bad != 0;
}

static tabby_player *make_player(const char *path, int ruleset)
{
	struct tabby_song song;
	struct tabby_player_options po;
	tabby_player *p = NULL;

	if (import(path, ruleset, &song) != TABBY_SONG_OK)
		return NULL;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
		p = NULL;
	tabby_song_release(&song);
	return p;
}

/* The mix-add form into a zeroed buffer, clipped, equals the 16-bit form;
 * the PCM form's top 16 bits equal it wherever it doesn't clip. */
static int formats(const char *dir)
{
	char names[64][64];
	const int n = list_dir(dir, names, 64);
	int i, k, bad = 0;
	unsigned long frames = 0;

	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++) {
			char path[512];
			tabby_player *a, *b, *c;
			int16_t s16[1000 * 2];
			int32_t add[1000 * 2], pcm[1000 * 2];

			snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
			a = make_player(path, configs[k].ruleset);
			b = make_player(path, configs[k].ruleset);
			c = make_player(path, configs[k].ruleset);
			if (!a || !b || !c)
				return 1;
			for (;;) {
				const size_t na = tabby_player_render(a, s16, 1000, TABBY_PLAYER_S16);
				size_t nb, nc, j;

				memset(add, 0, sizeof(add));
				nb = tabby_player_render(b, add, 1000, TABBY_PLAYER_S32_ADD);
				nc = tabby_player_render(c, pcm, 1000, TABBY_PLAYER_S32);
				if (na != nb || na != nc) {
					bad++;
					break;
				}
				for (j = 0; j < 2 * na; j++) {
					const int32_t v = add[j] < -32768 ? -32768 : add[j] > 32767 ? 32767 : add[j];
					if (v != s16[j])
						bad++;
					if (add[j] == s16[j] && (pcm[j] >> 16) != s16[j])
						bad++;
				}
				frames += na;
				if (na < 1000 || frames > 200000UL * (unsigned long)(i * 2 + k + 1))
					break;
			}
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_player_destroy(c);
		}
	if (bad)
		fprintf(stderr, "FAIL formats: %d points differ\n", bad);
	else
		printf("ok   player formats: %lu frames in three forms\n", frames);
	return bad != 0;
}

static int options(const char *dir)
{
	char names[64][64], path[512];
	const int n = list_dir(dir, names, 64);
	struct tabby_song song;
	struct tabby_player_options po;
	tabby_player *p;
	int bad = 0;

	if (n < 1)
		return 1;
	snprintf(path, sizeof(path), "%s/%s", dir, names[0]);
	if (import(path, TABBY_SONG_RULES_BASS20, &song) != TABBY_SONG_OK)
		return 1;
	tabby_player_options_default(&po);
	po.ruleset = TABBY_SONG_RULES_BASS20;
	po.rate = 1000;
	bad += tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_ERR_ARGUMENT;
	po.rate = 44100;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
		return 1;
	bad += tabby_player_ruleset(p) != TABBY_SONG_RULES_BASS20 || tabby_player_ruleset(NULL) != 0;
	/* the tail fade is read once */
	po.flags = 0x23F01;    /* the 2.0 preset without TAIL_FADE */
	bad += tabby_player_set_options(p, &po) != TABBY_PLAYER_ERR_ARGUMENT;
	po.flags = 0;
	po.seed = 2;
	bad += tabby_player_set_options(p, &po) != TABBY_PLAYER_ERR_ARGUMENT;
	po.seed = 1;
	bad += tabby_player_seek(p, 0, 0, TABBY_SEEK_RESET) != TABBY_PLAYER_OK;
	bad += tabby_player_seek(p, 5, 0, TABBY_SEEK_RESET) != TABBY_PLAYER_ERR_POSITION;
	bad += tabby_player_seek(p, 0, 999, TABBY_SEEK_RESET) != TABBY_PLAYER_ERR_POSITION;
	tabby_player_destroy(p);
	tabby_song_release(&song);
	if (bad)
		fprintf(stderr, "FAIL options: %d\n", bad);
	else
		printf("ok   player options\n");
	return bad != 0;
}

/* Render hashes of any modules under both rule sets, looping, at two call
 * sizes and in 16-bit and float. Unlike the render list these aren't
 * committed: they're for checking that a change to the player leaves the
 * output of a larger set of modules alone. */
static int hashes(double seconds, int n, char **files)
{
	static const struct { unsigned call; int format; const char *name; } runs[] = {
		{ 4096, TABBY_PLAYER_S16, "s16" }, { 4096, TABBY_PLAYER_FLOAT, "float" },
		{ 1000, TABBY_PLAYER_S16, "s16" },
	};
	const size_t limit = (size_t)(seconds * 44100);
	int i, k, r;

	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++)
			for (r = 0; r < 3; r++) {
				struct tabby_song song;
				struct tabby_player_options po;
				tabby_player *p;
				struct sha256 h;
				float buf[4096 * 2];
				size_t done = 0;
				char hex[65];
				int e = import(files[i], configs[k].ruleset, &song);

				if (e != TABBY_SONG_OK) {
					printf("%s %s import %d\n", files[i], configs[k].name, e);
					break;
				}
				tabby_player_options_default(&po);
				po.ruleset = configs[k].ruleset;
				po.rate = 44100;
				po.loops = -1;
				e = tabby_player_create(&p, song.sequence, &po);
				tabby_song_release(&song);
				if (e != TABBY_PLAYER_OK) {
					printf("%s %s create %d\n", files[i], configs[k].name, e);
					break;
				}
				sha256_init(&h);
				while (done < limit) {
					const size_t want = limit - done < runs[r].call ? limit - done : runs[r].call;
					const size_t got = tabby_player_render(p, buf, want, runs[r].format);
					sha256_update(&h, buf, got * (runs[r].format == TABBY_PLAYER_FLOAT ? 8 : 4));
					done += got;
					if (got < want)
						break;
				}
				tabby_player_destroy(p);
				sha256_hex(&h, hex);
				printf("%s %s %u %s %lu %s\n", files[i], configs[k].name, runs[r].call, runs[r].name,
					(unsigned long)done, hex);
			}
	return 0;
}


/* ------------------------------------------------------------------------ */
/* seeks, events, mute and rebind, on any modules */

static tabby_player *player_for(const char *path, int ruleset, int loops, int playthrough,
	tabby_event_ring *ring, struct tabby_song *keep)
{
	struct tabby_song song;
	struct tabby_player_options po;
	tabby_player *p = NULL;

	if (import(path, ruleset, &song) != TABBY_SONG_OK)
		return NULL;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.loops = loops;
	po.playthrough = playthrough;
	po.events = ring;
	po.row_events = ring != NULL;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
		p = NULL;
	if (keep && p)
		*keep = song;
	else
		tabby_song_release(&song);
	return p;
}

/* renders up to frames frames in calls of call frames into the hash (if
 * any); returns the frames rendered */
static size_t render_hash(tabby_player *p, size_t frames, size_t call, int format, struct sha256 *h)
{
	static int32_t buf[4096 * 2];
	size_t done = 0;

	while (done < frames) {
		const size_t want = frames - done < call ? frames - done : call;
		size_t got;
		if (format == TABBY_PLAYER_S32_ADD)
			memset(buf, 0, sizeof(buf));
		got = tabby_player_render(p, buf, want, format);
		if (h)
			sha256_update(h, buf, got * (format == TABBY_PLAYER_S16 ? 4 : 8));
		done += got;
		if (got < want)
			break;
	}
	return done;
}

static void tail_hash(tabby_player *p, char *hex)
{
	struct sha256 h;

	sha256_init(&h);
	render_hash(p, 3 * 44100, 4096, TABBY_PLAYER_S16, &h);
	sha256_hex(&h, hex);
}

#define MAX_ROWS 4096

static unsigned char seen[256][256];

/* The rows a song plays, each with the frame its first pass starts at,
 * from the row events of a render in 512-frame calls */
static int first_rows(const char *path, int ruleset, uint64_t *frame, int *order, int *row)
{
	tabby_event_ring *ring;
	tabby_player *p;
	struct tabby_event ev;
	int n = 0;
	size_t done = 0;

	if (tabby_event_ring_create(&ring, 65536, NULL) != 0)
		return -1;
	p = player_for(path, ruleset, 0, 0, ring, NULL);
	if (!p) {
		tabby_event_ring_destroy(ring);
		return -1;
	}
	memset(seen, 0, sizeof(seen));
	while (done < 60 * 44100) {
		const size_t got = render_hash(p, 512, 512, TABBY_PLAYER_S16, NULL);
		while (tabby_event_ring_pop(ring, &ev)) {
			if (ev.type != TABBY_EVENT_SONG_ROW || ev.id > 255 || ev.asset > 255 || seen[ev.id][ev.asset])
				continue;
			seen[ev.id][ev.asset] = 1;
			if (n < MAX_ROWS) {
				frame[n] = ev.bytes;
				order[n] = (int)ev.id;
				row[n] = (int)ev.asset;
				n++;
			}
		}
		done += got;
		if (got < 512)
			break;
	}
	tabby_player_destroy(p);
	tabby_event_ring_destroy(ring);
	return n;
}

/* A row of the song that a minute of looped play never started: play-through
 * returns TABBY_PLAYER_SEEK_UNREACHED and the reset mode's state if the
 * song never gets there, or the state on the way as usual. -1 for a song
 * that has no such row, 0 for a pass, 1 for a failure. */
static int unreached(const char *path, int ruleset)
{
	tabby_player *a = player_for(path, ruleset, 0, 1, NULL, NULL);
	tabby_player *b = player_for(path, ruleset, 0, 0, NULL, NULL);
	char ha[65], hb[65];
	int o, r, found = 0, res = -1;

	if (!a || !b) {
		tabby_player_destroy(a);
		tabby_player_destroy(b);
		return 1;
	}
	for (o = 0; o < 256 && !found; o++)
		for (r = 0; r < 256 && !found; r++)
			if (!seen[o][r] && tabby_player_seek(b, o, r, TABBY_SEEK_RESET) == TABBY_PLAYER_OK)
				found = 1;
	if (found) {
		const int st = tabby_player_seek(a, o - 1, r - 1, TABBY_SEEK_PLAYTHROUGH);
		if (st == TABBY_PLAYER_SEEK_UNREACHED) {
			tail_hash(a, ha);
			tail_hash(b, hb);
			res = strcmp(ha, hb) != 0;
		} else {
			res = st != TABBY_PLAYER_OK;
		}
		if (res)
			fprintf(stderr, "FAIL unreached %s %d:%d gave %d\n", path, o - 1, r - 1, st);
	}
	tabby_player_destroy(a);
	tabby_player_destroy(b);
	return res;
}

/* The play-through seek leaves the state rendering to the target in
 * 512-frame calls leaves (TESTPLAN-players 6): five targets per song, the
 * next 3 s hash-equal. A row the song never plays, as unreached() above.
 * Then the keep and cut seeks' validation and reported position. */
static int seeks(int nfiles, char **files)
{
	static uint64_t frame[MAX_ROWS];
	static int order[MAX_ROWS], row[MAX_ROWS];
	int i, k, t, bad = 0, checked = 0, nunreached = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++) {
			const int n = first_rows(files[i], configs[k].ruleset, frame, order, row);
			for (t = 0; t < 5 && n > 1; t++) {
				const int j = (int)((long)(n - 1) * (t + 1) / 5);
				tabby_player *a = player_for(files[i], configs[k].ruleset, 0, 1, NULL, NULL);
				tabby_player *b = player_for(files[i], configs[k].ruleset, 0, 0, NULL, NULL);
				struct tabby_player_position pos;
				char ha[65], hb[65];
				size_t got;

				if (!a || !b)
					return 1;
				if (tabby_player_seek(a, order[j], row[j], TABBY_SEEK_PLAYTHROUGH) != TABBY_PLAYER_OK) {
					fprintf(stderr, "FAIL seek %s %s %d:%d\n", files[i], configs[k].name, order[j], row[j]);
					bad++;
				}
				tabby_player_position(a, &pos);
				if (pos.order != order[j] || pos.row != row[j] || pos.frames != 0) {
					fprintf(stderr, "FAIL seek position %s %d:%d gave %d:%d\n", files[i], order[j], row[j],
						pos.order, pos.row);
					bad++;
				}
				/* to the target's frame in 512-frame calls, the last one short */
				got = render_hash(b, (size_t)frame[j], 512, TABBY_PLAYER_S16, NULL);
				if (got != frame[j])
					bad++;
				tail_hash(a, ha);
				tail_hash(b, hb);
				if (strcmp(ha, hb)) {
					fprintf(stderr, "FAIL playthrough %s %s to %d:%d (frame %llu)\n", files[i],
						configs[k].name, order[j], row[j], (unsigned long long)frame[j]);
					bad++;
				}
				tabby_player_destroy(a);
				tabby_player_destroy(b);
				checked++;
			}
			if (n > 0) {
				const int u = unreached(files[i], configs[k].ruleset);
				if (u > 0)
					bad++;
				else if (u == 0)
					nunreached++;
			}
			if (n > 1) {
				/* keep and cut: refused outside the song, the target reported
				 * at once under bass20, after its first frame under bass18 */
				tabby_player *p = player_for(files[i], configs[k].ruleset, -1, 0, NULL, NULL);
				struct tabby_player_position pos;
				int16_t buf[2 * 100];
				const int j = n / 2;

				if (!p)
					return 1;
				render_hash(p, 44100, 4096, TABBY_PLAYER_S16, NULL);
				if (tabby_player_seek(p, 256, 0, TABBY_SEEK_KEEP) != TABBY_PLAYER_ERR_POSITION
				    || tabby_player_seek(p, order[j], 65535, TABBY_SEEK_CUT) != TABBY_PLAYER_ERR_POSITION
				    || tabby_player_seek(p, order[j], row[j], 7) != TABBY_PLAYER_ERR_ARGUMENT
				    || tabby_player_seek(p, order[j], row[j], TABBY_SEEK_PLAYTHROUGH) != TABBY_PLAYER_ERR_ARGUMENT) {
					fprintf(stderr, "FAIL seek errors %s %s\n", files[i], configs[k].name);
					bad++;
				}
				if (tabby_player_seek(p, order[j], row[j], TABBY_SEEK_KEEP) != TABBY_PLAYER_OK) {
					fprintf(stderr, "FAIL keep %s %d:%d\n", files[i], order[j], row[j]);
					bad++;
				}
				tabby_player_position(p, &pos);
				if (pos.frames != 0 || (k == 0 && (pos.order != order[j] || pos.row != row[j]))) {
					fprintf(stderr, "FAIL keep position %s %s before a frame\n", files[i], configs[k].name);
					bad++;
				}
				tabby_player_render(p, buf, 1, TABBY_PLAYER_S16);
				tabby_player_position(p, &pos);
				if (pos.frames != 1 || pos.order != order[j] || pos.row != row[j]) {
					fprintf(stderr, "FAIL keep position %s %s\n", files[i], configs[k].name);
					bad++;
				}
				if (tabby_player_seek(p, order[j], row[j], TABBY_SEEK_CUT) != TABBY_PLAYER_OK)
					bad++;
				tabby_player_render(p, buf, 100, TABBY_PLAYER_S16);
				tabby_player_destroy(p);
			}
		}
	if (bad)
		fprintf(stderr, "FAIL seeks: %d\n", bad);
	else
		printf("ok   player seeks: %d play-through targets, %d rows a minute doesn't reach\n", checked,
			nunreached);
	return bad != 0;
}

/* Row events come in order with frames that match the render; with one
 * loop left the song wraps once, then ends, and the end event's frame is
 * the frame count rendered. */
static int events(int nfiles, char **files)
{
	int i, k, bad = 0, ended = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++) {
			tabby_event_ring *ring;
			tabby_player *p;
			struct tabby_event ev;
			uint64_t done = 0, last = 0;
			int wraps = 0, ends = 0, rows = 0;

			if (tabby_event_ring_create(&ring, 65536, NULL) != 0)
				return 1;
			p = player_for(files[i], configs[k].ruleset, 1, 0, ring, NULL);
			if (!p) {
				tabby_event_ring_destroy(ring);
				continue;
			}
			for (;;) {
				const size_t got = render_hash(p, 1000, 1000, TABBY_PLAYER_S16, NULL);
				while (tabby_event_ring_pop(ring, &ev)) {
					if (ev.detail > got || ev.bytes != done + ev.detail || ev.bytes < last) {
						fprintf(stderr, "FAIL event frame %s %s: type %u at %llu+%u\n", files[i],
							configs[k].name, ev.type, (unsigned long long)done, ev.detail);
						bad++;
					}
					last = ev.bytes;
					if (ev.type == TABBY_EVENT_SONG_ROW)
						rows++;
					else if (ev.type == TABBY_EVENT_SONG_WRAP)
						wraps++;
					else if (ev.type == TABBY_EVENT_SONG_END) {
						ends++;
						if (ev.bytes != done + got)
							bad++;
					}
				}
				done += got;
				if (got < 1000 || done > 600 * 44100)
					break;
			}
			if (tabby_player_ended(p)) {
				ended++;
				/* a song with nothing to play just ends; some songs end
				 * without reaching the end of the order list, and an
				 * MTM that starts with an F00 loops without a row */
				if (done ? (ends != 1 || wraps > 1 || rows + wraps < 1) : (ends != 1 || wraps || rows)) {
					fprintf(stderr, "FAIL events %s %s: %d wraps, %d ends, %d rows\n", files[i],
						configs[k].name, wraps, ends, rows);
					bad++;
				}
			}
			if (tabby_event_ring_dropped(ring))
				bad++;
			tabby_player_destroy(p);
			tabby_event_ring_destroy(ring);
		}
	if (bad)
		fprintf(stderr, "FAIL events: %d\n", bad);
	else
		printf("ok   player events: %d songs ended\n", ended);
	return bad != 0;
}

/* The PCM form is linear in the voices, so with channel 0 muted plus with
 * channel 0 soloed sums to the render with nothing muted, as long as a muted
 * channel goes on exactly as if it were heard. The low-pass filter that a MOD's E00
 * switches on under the 1.8 rules rounds its output, so there the sum can be a step
 * of the mix off, which is 4 here. */
static int mute(int nfiles, char **files)
{
	int i, k, bad = 0;
	unsigned long frames = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++) {
			tabby_player *a = player_for(files[i], configs[k].ruleset, 0, 0, NULL, NULL);
			tabby_player *b = player_for(files[i], configs[k].ruleset, 0, 0, NULL, NULL);
			tabby_player *c = player_for(files[i], configs[k].ruleset, 0, 0, NULL, NULL);
			static int32_t ba[1000 * 2], bb[1000 * 2], bc[1000 * 2];
			const char *ext = strrchr(files[i], '.');
			const uint32_t off = configs[k].ruleset == TABBY_SONG_RULES_BASS18 && ext && !strcmp(ext, ".mod") ? 4 : 0;
			int calls;

			if (!a || !b || !c) {
				/* files the rule set doesn't play */
				tabby_player_destroy(a);
				tabby_player_destroy(b);
				tabby_player_destroy(c);
				continue;
			}
			bad += tabby_player_mute(a, 64, 1) != TABBY_PLAYER_ERR_ARGUMENT;
			bad += tabby_player_solo(a, -1, 1) != TABBY_PLAYER_ERR_ARGUMENT;
			tabby_player_mute(a, 0, 1);
			tabby_player_solo(b, 0, 1);
			for (calls = 0; calls < 600; calls++) {
				const size_t na = tabby_player_render(a, ba, 1000, TABBY_PLAYER_S32);
				const size_t nb = tabby_player_render(b, bb, 1000, TABBY_PLAYER_S32);
				const size_t nc = tabby_player_render(c, bc, 1000, TABBY_PLAYER_S32);
				size_t j;
				if (na != nb || na != nc) {
					bad++;
					break;
				}
				for (j = 0; j < 2 * na; j++)
					if ((uint32_t)ba[j] + (uint32_t)bb[j] - (uint32_t)bc[j] + off > 2 * off)
						bad++;
				frames += na;
				/* half way, swap: channel 0 heard on a, muted on b */
				if (calls == 300) {
					tabby_player_mute(a, 0, 0);
					tabby_player_solo(a, 0, 0);
					tabby_player_mute(b, 0, 1);
					tabby_player_solo(b, 1, 1);
					tabby_player_mute(a, 1, 1);
					tabby_player_solo(b, 0, 0);
				}
				if (na < 1000)
					break;
			}
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_player_destroy(c);
		}
	if (bad)
		fprintf(stderr, "FAIL mute: %d points\n", bad);
	else
		printf("ok   player mute: %lu frames add up\n", frames);
	return bad != 0;
}

/* Rebinding to a second import of the same file changes no output; a
 * rebind to nothing is refused; every allocation of a rebind failed in turn
 * leaves the player as it was. */
static int rebind(int nfiles, char **files)
{
	int i, k, bad = 0;
	unsigned long sweeps = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++) {
			struct tabby_song song, other;
			struct counting cnt;
			struct tabby_song_allocator al;
			struct tabby_player_options po;
			tabby_player *a, *b;
			char ha[65], hb[65];
			unsigned long total, f;

			if (import(files[i], configs[k].ruleset, &song) != TABBY_SONG_OK)
				continue;
			memset(&cnt, 0, sizeof(cnt));
			al.alloc = c_alloc;
			al.free = c_free;
			al.user = &cnt;
			tabby_player_options_default(&po);
			po.ruleset = configs[k].ruleset;
			po.rate = 44100;
			po.allocator = &al;
			if (tabby_player_create(&a, song.sequence, &po) != TABBY_PLAYER_OK) {
				tabby_song_release(&song);
				continue;
			}
			if (tabby_player_create(&b, song.sequence, &po) != TABBY_PLAYER_OK)
				return 1;
			render_hash(a, 44100, 4096, TABBY_PLAYER_S16, NULL);
			render_hash(b, 44100, 4096, TABBY_PLAYER_S16, NULL);
			/* each allocation of the rebind fails in turn, then it works */
			if (import(files[i], configs[k].ruleset, &other) != TABBY_SONG_OK)
				return 1;
			tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
			tabby_song_release(&other);
			cnt.calls = 0;
			if (tabby_player_rebind(a) != TABBY_PLAYER_OK)
				bad++;
			total = cnt.calls;
			for (f = 1; f <= total; f++) {
				int e;
				cnt.calls = 0;
				cnt.fail_at = f;
				e = tabby_player_rebind(b);
				cnt.fail_at = 0;
				if (e != TABBY_PLAYER_ERR_NOMEM) {
					fprintf(stderr, "FAIL rebind oom %s at %lu: %d\n", files[i], f, e);
					bad++;
				}
				sweeps++;
			}
			tail_hash(a, ha);
			tail_hash(b, hb);
			if (strcmp(ha, hb)) {
				fprintf(stderr, "FAIL rebind %s %s changed the output\n", files[i], configs[k].name);
				bad++;
			}
			tabby_song_sequence_bind(song.sequence, NULL, NULL);
			bad += tabby_player_rebind(a) != TABBY_PLAYER_ERR_ARGUMENT;
			tabby_player_destroy(a);
			tabby_player_destroy(b);
			tabby_song_release(&song);
			if (cnt.live) {
				fprintf(stderr, "FAIL rebind leak %s\n", files[i]);
				bad++;
			}
		}
	if (bad)
		fprintf(stderr, "FAIL rebind: %d\n", bad);
	else
		printf("ok   player rebind: %lu rebinds failed in turn\n", sweeps);
	return bad != 0;
}

/* A song in two calls, with or without a rebind to a second import of the same file between them.
 * A second one follows at once when nothing sounds. */
static int rebind_at(const char *file, int ruleset, int frames, int place, int rebinds, int16_t *out)
{
	struct tabby_song song, other;
	struct tabby_player_options po;
	struct tabby_player_snapshot s;
	tabby_player *p;
	int ok;

	if (import(file, ruleset, &song) != TABBY_SONG_OK)
		return 0;
	if (import(file, ruleset, &other) != TABBY_SONG_OK)
		return 0;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 22050;
	ok = tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK;
	memset(out, 0, sizeof(*out) * 2 * (size_t)frames);
	if (ok) {
		tabby_player_render(p, out, place, TABBY_PLAYER_S16);
		if (rebinds) {
			tabby_song_sequence_bind(song.sequence, other.instruments, other.bank);
			ok = tabby_player_rebind(p) == TABBY_PLAYER_OK;
			if (tabby_player_snapshot(p, &s, NULL, 0) == 0)
				ok &= tabby_player_rebind(p) == TABBY_PLAYER_OK;
		}
		tabby_player_render(p, out + 2 * place, frames - place, TABBY_PLAYER_S16);
		tabby_player_destroy(p);
	}
	tabby_song_release(&other);
	tabby_song_release(&song);
	return ok;
}

static int rebind_points(int nfiles, char **files)
{
	enum { FRAMES = 22050 * 5 / 2, STEP = 22050 / 5 + 7 };
	static int16_t want[2 * FRAMES], have[2 * FRAMES];
	int i, k, place, bad = 0, points = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++)
			for (place = STEP; place < FRAMES; place += STEP, points++) {
				if (!rebind_at(files[i], configs[k].ruleset, FRAMES, place, 0, want))
					break;
				if (!rebind_at(files[i], configs[k].ruleset, FRAMES, place, 1, have) || memcmp(want, have, sizeof(want))) {
					fprintf(stderr, "FAIL rebind %s %s at %d changed the output\n", files[i], configs[k].name, place);
					bad++;
					break;
				}
			}
	if (bad || !points)
		fprintf(stderr, "FAIL rebind-points: %d\n", bad);
	else
		printf("ok   player rebind-points: %d places\n", points);
	return bad || !points;
}

/* The sha256 of the values the player can ask samebits for, as little-endian
 * doubles, one run of integer inputs at a time (SPEC-player-bass 10.5) */
static double v_ln(int n) { return sb_f64_log((double)n); }
static double v_sin(int i) { return sb_f64_sin(i * 0.024736950028266088); }
static double v_arp(int k) { return sb_f64_exp2(-k / 12.0); }
static double v_penv(int pe) { return sb_f64_exp2(-(double)(pe - 1024) / 768.0); }
static double v_res_c1(int r) { return sb_f64_exp2((double)r * (double)-0.031143074855208397f); }
static double v_res_c(int r) { return sb_f64_exp2(-(double)r * 0.031143076087580063); }
static double v_cut_c2(int x) { return sb_f64_exp2((double)x * (double)-0.0416666679084301f); }
static double v_cut_c3(int x) { return sb_f64_exp2((double)x * (double)-0.05000000074505806f); }
static double v_cut_24(int x) { return sb_f64_exp2(-(double)x / 24.0); }
static double v_cut_120(int x) { return sb_f64_exp2(-(double)x / 120.0); }

static const struct { const char *name; double (*fn)(int); int first, last; const char *sha256; } math_pins[] = {
	{ "ln", v_ln, 1, 67, "545e4f5659bb05e679e910a6b8b3066dca3033a9582a0827d83d37f9370eb358" },
	{ "sin", v_sin, 0, 127, "d28921a0d996503b7f39c7335067b6698f805c8ddef090fbc2eb96edee7f6f65" },
	{ "arp", v_arp, 0, 15, "4f0aa5e5aa5633879fd4af144fb55a52a6f638c7f7bd05b3b3a684a70ece0250" },
	{ "penv", v_penv, 0, 2048, "bc0f42e71d6bba5016f4f87543378c7ead06b50d7c37448e7774a0c607209ba8" },
	{ "res_c1", v_res_c1, 0, 127, "620864c4074f622e81ba634693893b9347f94d375823d4d18ccafce2cb811691" },
	{ "res_c", v_res_c, 0, 127, "d4e39ffe04f29f02ef6593fc90a11d6835445d6873ac37b2c5237ca0450dda82" },
	{ "cut_c2", v_cut_c2, 0, 127, "ff9392e4d6af4926ce2bbf2bd52af53e585070e49fa28a8c5758d9441c25a4e9" },
	{ "cut_c3", v_cut_c3, 0, 127, "1e9422051a410a02dbbf7e3527517f72db598bcd4bebf23b06b2a6773fa23dbe" },
	{ "cut_24", v_cut_24, 0, 127, "e3abc7238beb0cbecb917298140508bfd68627e070c6da01705baa3310c43183" },
	{ "cut_120", v_cut_120, 0, 127, "1b281ddccb3c873d9104b0e1fc9099b1681957e1b7b4ddfe602a4e06905e1c48" },
	/* what only MO3 envelope values outside IT's range reach */
	{ "penv below", v_penv, -22783, -1, "739e0059616c8498ad3e4e1ee3d75e1a02a8297a639da436cfdeba041b10a23c" },
	{ "penv above", v_penv, 2049, 24832, "73de29b95e719e0597ab1f7a1d84b8b8b3f2b1ec79e1c8b6710f1177d412936c" },
	{ "cut_c2 above", v_cut_c2, 128, 2047, "889966b5be7ee122be63a9478211ac974bdade3ad98fa7dcc57832cd56c7c2ee" },
	{ "cut_c3 above", v_cut_c3, 128, 2047, "d9d1beb8aa7e5e031dd0eb37ab21fbeb8bffc697a1826509700f70116de92508" },
	{ "cut_24 above", v_cut_24, 128, 2047, "20e06485762862a481caf08804aff1228cd07d0d0988dfb7690d0c599debea0d" },
	{ "cut_120 above", v_cut_120, 128, 2047, "d60fb75d213287bfd22db585f35182a8d0f0e54068aecc166c6a7e2bb312bc3d" },
};

static int math(void)
{
	const int runs = (int)(sizeof(math_pins) / sizeof(math_pins[0]));
	int id, i, b, bad = 0, values = 0;

	for (id = 0; id < runs; id++) {
		struct sha256 h;
		char hex[65];

		sha256_init(&h);
		for (i = math_pins[id].first; i <= math_pins[id].last; i++) {
			union { double d; uint64_t u; } v;
			unsigned char le[8];

			v.d = math_pins[id].fn(i);
			for (b = 0; b < 8; b++)
				le[b] = (unsigned char)(v.u >> (8 * b));
			sha256_update(&h, le, 8);
			values++;
		}
		sha256_hex(&h, hex);
		if (strcmp(hex, math_pins[id].sha256)) {
			fprintf(stderr, "FAIL math: %s hashes to %s\n", math_pins[id].name, hex);
			bad++;
		}
	}
	if (!bad)
		printf("ok   player math: %d values from samebits %s match their pins\n", values, "f64");
	return bad != 0;
}

/* A player for one of the jump-back vectors with the preset's flags plus
 * STOPBACK, or NULL */
static tabby_player *stopback_player(const char *dir, const char *name, int ruleset, int loops,
	tabby_event_ring *ring)
{
	char path[1024];
	struct tabby_player_options po;
	tabby_player *p;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	p = player_for(path, ruleset, loops, 0, ring, NULL);
	if (!p)
		return NULL;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.loops = loops;
	po.events = ring;
	po.row_events = ring != NULL;
	po.flags = (ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20) | BASS_B_STOPBACK;
	if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK) {
		tabby_player_destroy(p);
		return NULL;
	}
	return p;
}

/* SPEC-player-bass 6.7 and the decomp's SPEC-position 6.4 and 10.1. Order 0
 * and order 1 are 16 rows of 3 ticks of 882 frames; order 1 jumps back on
 * its row 8, to order 0 or to its own row 0. */
static int stopback(const char *dir)
{
	const size_t row = 3 * 882, minute = 60 * 44100;
	tabby_event_ring *ring;
	struct tabby_event ev;
	tabby_player *p;
	int k, bad = 0, wraps;
	size_t got;

	if (tabby_event_ring_create(&ring, 65536, NULL) != 0)
		return 1;
	for (k = 0; k < 2; k++) {
		const int rs = configs[k].ruleset;

		/* to order 0 with no loops: the jump's row is the last one played */
		p = stopback_player(dir, "p-back-order.it", rs, 0, NULL);
		got = p ? render_hash(p, minute, 4096, TABBY_PLAYER_S16, NULL) : 0;
		if (got != 25 * row) {
			fprintf(stderr, "FAIL stopback %s order: %zu frames\n", configs[k].name, got);
			bad++;
		}
		tabby_player_destroy(p);

		/* with LOOP the jump is taken, with a wrap event each time: after
		 * rows 25, 50 and 75 */
		p = stopback_player(dir, "p-back-order.it", rs, -1, ring);
		got = p ? render_hash(p, 100 * row, 4096, TABBY_PLAYER_S16, NULL) : 0;
		wraps = 0;
		while (tabby_event_ring_pop(ring, &ev))
			wraps += ev.type == TABBY_EVENT_SONG_WRAP;
		if (got != 100 * row || wraps != 3) {
			fprintf(stderr, "FAIL stopback %s loop: %zu frames, %d wraps\n", configs[k].name, got, wraps);
			bad++;
		}
		tabby_player_destroy(p);

		/* to an earlier row of the same order: an end in 2.x only */
		p = stopback_player(dir, "p-back-row.it", rs, 0, NULL);
		got = p ? render_hash(p, minute, 4096, TABBY_PLAYER_S16, NULL) : 0;
		if (got != (k == 0 ? 25 * row : minute)) {
			fprintf(stderr, "FAIL stopback %s row: %zu frames\n", configs[k].name, got);
			bad++;
		}
		tabby_player_destroy(p);

		/* a keep seek back to order 0 from order 1: 1.8 ends at once, 2.x
		 * plays on */
		p = stopback_player(dir, "p-back-order.it", rs, 0, NULL);
		got = p ? render_hash(p, 20 * row, 4096, TABBY_PLAYER_S16, NULL) : 0;
		if (!p || tabby_player_seek(p, 0, 4, TABBY_SEEK_KEEP) != TABBY_PLAYER_OK) {
			bad++;
		} else {
			got = render_hash(p, 4 * row, 4096, TABBY_PLAYER_S16, NULL);
			if (got != (k == 0 ? 4 * row : 0)) {
				fprintf(stderr, "FAIL stopback %s seek: %zu frames\n", configs[k].name, got);
				bad++;
			}
		}
		tabby_player_destroy(p);

		/* without the flag the jump back is only a jump */
		{
			char path[1024];
			snprintf(path, sizeof(path), "%s/p-back-order.it", dir);
			p = player_for(path, rs, 0, 0, NULL, NULL);
			got = p ? render_hash(p, minute, 4096, TABBY_PLAYER_S16, NULL) : 0;
			if (got != minute) {
				fprintf(stderr, "FAIL stopback %s off: %zu frames\n", configs[k].name, got);
				bad++;
			}
			tabby_player_destroy(p);
		}
	}
	tabby_event_ring_destroy(ring);
	if (!bad)
		printf("ok   player stopback\n");
	return bad != 0;
}

/* the sha256 of frames mono frames rendered in calls of call frames */
static int mono_hash(const char *path, int ruleset, size_t frames, size_t call, char *hex)
{
	struct tabby_song song;
	struct tabby_player_options po;
	tabby_player *p;
	struct sha256 h;
	int16_t buf[4096];
	size_t done = 0;

	if (import(path, ruleset, &song) != TABBY_SONG_OK)
		return -1;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.channels = 1;
	po.loops = -1;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
		tabby_song_release(&song);
		return -1;
	}
	tabby_song_release(&song);
	sha256_init(&h);
	while (done < frames) {
		const size_t want = frames - done < call ? frames - done : call;
		const size_t got = tabby_player_render(p, buf, want, TABBY_PLAYER_S16);
		sha256_update(&h, buf, got * 2);
		done += got;
		if (got < want)
			break;
	}
	tabby_player_destroy(p);
	sha256_hex(&h, hex);
	return (int)(done == frames);
}

/* Mono mixes a call of n frames as a span of 2 * floor(n / 2) (SPEC-player-bass
 * 6.6), so calls of an odd n give the stream calls of n - 1 give, and a call
 * of 1 the one calls of 2 give. The lengths are whole numbers of spans
 * (27720 is a multiple of 2, 4, ... 12), since a last short call starts a
 * shorter span of its own. */
static int mono(int nfiles, char **files)
{
	int i, k, n, bad = 0, checked = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 2; k++) {
			char a[65], b[65];
			if (mono_hash(files[i], configs[k].ruleset, 27720, 2, a) < 0)
				continue;
			for (n = 1; n <= 13; n += 2) {
				const int even = n == 1 ? 2 : n - 1;
				if (n > 1 && mono_hash(files[i], configs[k].ruleset, 27720, (size_t)even, a) < 0)
					bad++;
				if (mono_hash(files[i], configs[k].ruleset, 27720, (size_t)n, b) < 0 || strcmp(a, b)) {
					fprintf(stderr, "FAIL mono %s %s: calls of %d and %d differ\n", files[i],
						configs[k].name, n, even);
					bad++;
				}
			}
			if (mono_hash(files[i], configs[k].ruleset, 24 * 4094, 4094, a) < 0
			    || mono_hash(files[i], configs[k].ruleset, 24 * 4094, 4095, b) < 0 || strcmp(a, b)) {
				fprintf(stderr, "FAIL mono %s %s: calls of 4095 and 4094 differ\n", files[i], configs[k].name);
				bad++;
			}
			checked++;
		}
	if (!bad)
		printf("ok   player mono: %d renders\n", checked);
	return bad != 0;
}

static void put32le(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

/* The row sequences of traces/bass-posloop.txt in libtabby-specs: the
 * position read every 1323 frames, repeats left out, "|" at the seek */
static const struct { int ruleset; const char *name, *rows; } posloop_trace[] = {
	{ TABBY_SONG_RULES_BASS20, "it_nat",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5" },
	{ TABBY_SONG_RULES_BASS20, "it_early",
	  "0.0 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2" },
	{ TABBY_SONG_RULES_BASS20, "it_k01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS20, "it_c01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS20, "it_k03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS20, "it_c03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS20, "it_k10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.0 2.1 2.2 2.3 2.4 2.5" },
	{ TABBY_SONG_RULES_BASS20, "it_c10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.0 2.1 2.2 2.3 2.4 2.5" },
	{ TABBY_SONG_RULES_BASS20, "it_k20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS20, "it_c20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS20, "xm_nat",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3" },
	{ TABBY_SONG_RULES_BASS20, "xm_early",
	  "0.0 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS20, "xm_k01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS20, "xm_c01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS20, "xm_k03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS20, "xm_c03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS20, "xm_k10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.2 2.3 2.4 2.5 2.6 2.7" },
	{ TABBY_SONG_RULES_BASS20, "xm_c10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.2 2.3 2.4 2.5 2.6 2.7" },
	{ TABBY_SONG_RULES_BASS20, "xm_k20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS20, "xm_c20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS18, "it_nat",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5" },
	{ TABBY_SONG_RULES_BASS18, "it_early",
	  "0.0 | 0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2" },
	{ TABBY_SONG_RULES_BASS18, "it_k01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS18, "it_c01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS18, "it_k03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS18, "it_c03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS18, "it_k10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.0 2.1 2.2 2.3 2.4 2.5" },
	{ TABBY_SONG_RULES_BASS18, "it_c10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.0 2.1 2.2 2.3 2.4 2.5" },
	{ TABBY_SONG_RULES_BASS18, "it_k20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 0.5 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS18, "it_c20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 0.5 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS18, "xm_nat",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3" },
	{ TABBY_SONG_RULES_BASS18, "xm_early",
	  "0.0 | 0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS18, "xm_k01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS18, "xm_c01",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4" },
	{ TABBY_SONG_RULES_BASS18, "xm_k03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS18, "xm_c03",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.6 0.7 0.8 0.9 0.10 0.11 0.12 0.13 0.14 0.15 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2" },
	{ TABBY_SONG_RULES_BASS18, "xm_k10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.2 2.3 2.4 2.5 2.6 2.7" },
	{ TABBY_SONG_RULES_BASS18, "xm_c10",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 | 0.3 1.0 1.1 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.2 1.3 1.4 1.5 1.6 1.7 1.8 1.9 1.10 1.11 1.12 1.13 1.14 1.15 2.2 2.3 2.4 2.5 2.6 2.7" },
	{ TABBY_SONG_RULES_BASS18, "xm_k20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 0.5 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
	{ TABBY_SONG_RULES_BASS18, "xm_c20",
	  "0.0 0.1 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 0.2 0.3 0.4 0.5 | 0.5 2.0 2.1 2.2 2.3 2.4 2.5 2.6 2.7 2.8 2.9 2.10 2.11 2.12 2.13 2.14 2.15 3.0 3.1 3.2 3.3 3.4 3.5 3.6 3.7 3.8 3.9 3.10 3.11 3.12 3.13" },
};

/* name: the mode (k keep, c cut, early keep, nat none), the seek frame and
 * the target, as tools/bass-posloop.py in libtabby-specs runs them */
static const struct { const char *name; int mode, at, order, row; } posloop_scen[] = {
	{ "nat", -1, 0, 0, 0 },
	{ "early", TABBY_SEEK_KEEP, 2646, 0, 1 },
	{ "k01", TABBY_SEEK_KEEP, 39690, 0, 1 }, { "c01", TABBY_SEEK_CUT, 39690, 0, 1 },
	{ "k03", TABBY_SEEK_KEEP, 39690, 0, 3 }, { "c03", TABBY_SEEK_CUT, 39690, 0, 3 },
	{ "k10", TABBY_SEEK_KEEP, 39690, 1, 0 }, { "c10", TABBY_SEEK_CUT, 39690, 1, 0 },
	{ "k20", TABBY_SEEK_KEEP, 92610, 2, 0 }, { "c20", TABBY_SEEK_CUT, 92610, 2, 0 },
};

/* Appends the position to rows as "order.row", or " |" for the seek */
static void posloop_note(tabby_player *p, char *rows, size_t len, int *lo, int *lr, int force)
{
	struct tabby_player_position pos;
	const size_t l = strlen(rows);

	tabby_player_position(p, &pos);
	if (!force && pos.order == *lo && pos.row == *lr)
		return;
	snprintf(rows + l, len - l, "%s%d.%d", l ? " " : "", pos.order, pos.row);
	*lo = pos.order;
	*lr = pos.row;
}

/* Plays one scenario: 200000 frames without a seek, or at frames, the seek,
 * and 160000 more, in calls of up to call frames that stop at every
 * multiple of 1323 as the probe's position log does, with the traced flags
 * (LOOP, POSRESET for cut, no ramping). Notes the position every 1323
 * frames and right after the seek into rows when it isn't NULL, and writes
 * the 16-bit stereo output to wav when that isn't NULL. Returns 0, or -1
 * when the module won't play. */
static int posloop_run(const char *path, int ruleset, int mode, size_t at, int order, int row,
	size_t call, char *rows, size_t rows_len, FILE *wav)
{
	struct tabby_song song;
	struct tabby_player_options po;
	tabby_player *p;
	int16_t buf[2 * 4096];
	const size_t total = mode < 0 ? 200000 : at + 160000;
	size_t done = 0;
	int lo = -1, lr = -1, seeked = mode < 0;

	if (call > 4096)
		call = 4096;
	if (import(path, ruleset, &song) != TABBY_SONG_OK)
		return -1;
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.rate = 44100;
	po.loops = -1;
	po.flags = ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20 & ~BASS_B_RAMP;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
		tabby_song_release(&song);
		return -1;
	}
	tabby_song_release(&song);
	if (rows)
		rows[0] = 0;
	for (;;) {
		size_t want, got;
		if (rows && done % 1323 == 0)
			posloop_note(p, rows, rows_len, &lo, &lr, 0);
		if (done == total)
			break;
		if (!seeked && done == at) {
			if (tabby_player_seek(p, order, row, mode) != TABBY_PLAYER_OK) {
				tabby_player_destroy(p);
				return -1;
			}
			seeked = 1;
			if (rows) {
				const size_t l = strlen(rows);
				snprintf(rows + l, rows_len - l, " |");
				posloop_note(p, rows, rows_len, &lo, &lr, 1);
			}
		}
		want = total - done < call ? total - done : call;
		/* the probe reads the position every 1323 frames and never reads
		 * past the next one, so its calls end there too */
		if (want > 1323 - done % 1323)
			want = 1323 - done % 1323;
		if (!seeked && want > at - done)
			want = at - done;
		got = tabby_player_render(p, buf, want, TABBY_PLAYER_S16);
		if (wav && fwrite(buf, 4, got, wav) != got) {
			tabby_player_destroy(p);
			return -1;
		}
		done += got;
		if (got < want)
			break;
	}
	tabby_player_destroy(p);
	return 0;
}

/* TESTPLAN-players 6: the pattern-loop seeks give the traced row sequences
 * on both rule sets, for IT and XM */
static int posloop(const char *dir)
{
	static char rows[8192];
	int i, k, bad = 0, checked = 0;

	for (i = 0; i < (int)(sizeof(posloop_trace) / sizeof(posloop_trace[0])); i++) {
		char path[1024];
		const char *name = posloop_trace[i].name;
		snprintf(path, sizeof(path), "%s/posloop.%.2s", dir, name);
		for (k = 0; k < (int)(sizeof(posloop_scen) / sizeof(posloop_scen[0])); k++)
			if (!strcmp(posloop_scen[k].name, name + 3))
				break;
		if (posloop_run(path, posloop_trace[i].ruleset, posloop_scen[k].mode, (size_t)posloop_scen[k].at,
			    posloop_scen[k].order, posloop_scen[k].row, 1323, rows, sizeof(rows), NULL) < 0
		    || strcmp(rows, posloop_trace[i].rows)) {
			fprintf(stderr, "FAIL posloop %s %s\n  got  %s\n  want %s\n", path,
				posloop_trace[i].ruleset == TABBY_SONG_RULES_BASS18 ? "bass18" : "bass20", rows,
				posloop_trace[i].rows);
			bad++;
		}
		checked++;
	}
	if (!bad)
		printf("ok   player posloop: %d traced row sequences\n", checked);
	return bad != 0;
}

/* One scenario's output for the WAV gate: player-test posloop-wav MODULE
 * bass20|bass18 NAME CALL OUT.wav */
static int posloop_wav(char **argv)
{
	const int rs = !strcmp(argv[1], "bass18") ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_BASS20;
	FILE *f;
	long bytes;
	int k, ok;
	unsigned char h[44];

	for (k = 0; k < (int)(sizeof(posloop_scen) / sizeof(posloop_scen[0])); k++)
		if (!strcmp(posloop_scen[k].name, argv[2]))
			break;
	if (k == (int)(sizeof(posloop_scen) / sizeof(posloop_scen[0])) || atoi(argv[3]) < 1)
		return 2;
	f = fopen(argv[4], "wb");
	if (!f)
		return 1;
	memset(h, 0, sizeof(h));
	fwrite(h, 1, sizeof(h), f);
	ok = posloop_run(argv[0], rs, posloop_scen[k].mode, (size_t)posloop_scen[k].at, posloop_scen[k].order,
		posloop_scen[k].row, (size_t)atoi(argv[3]), NULL, 0, f) == 0;
	bytes = ftell(f) - 44;
	memcpy(h, "RIFF", 4);
	put32le(h + 4, (uint32_t)(36 + bytes));
	memcpy(h + 8, "WAVEfmt ", 8);
	put32le(h + 16, 16);
	h[20] = 1;
	h[22] = 2;
	put32le(h + 24, 44100);
	put32le(h + 28, 44100 * 4);
	h[32] = 4;
	h[34] = 16;
	memcpy(h + 36, "data", 4);
	put32le(h + 40, (uint32_t)bytes);
	fseek(f, 0, SEEK_SET);
	fwrite(h, 1, sizeof(h), f);
	if (fclose(f) != 0 || !ok) {
		fprintf(stderr, "player-test: posloop-wav %s failed\n", argv[0]);
		return 1;
	}
	return 0;
}

/* Files whose samples the rule sets read differently: the length of sample
 * n and whether it loops, as the IT rules, bass20 and bass18 import it */
static const struct {
	const char *file;
	uint32_t n;
	struct { uint32_t length; int loops; } read[3];
} mixed[] = {
	{ "p-mod-a-len-2-play.mod", 1, { { 2, 0 }, { 0, 0 }, { 0, 0 } } },
	{ "p-mod-d-loop-2-2.mod", 1, { { 2000, 0 }, { 2000, 0 }, { 2000, 1 } } },
	{ "p-mod-adpcm-both.mod", 2, { { 4000, 0 }, { 4000, 0 }, { 4000, 0 } } },
	{ "p-mod-adpcm-cut-codes.mod", 2, { { 4000, 0 }, { 4000, 0 }, { 4000, 0 } } },
	{ "p-mod-g-cut-loop.mod", 2, { { 4000, 1 }, { 4000, 1 }, { 4000, 1 } } },
	{ "p-mod-g-cut-two.mod", 3, { { 3000, 0 }, { 0, 0 }, { 0, 0 } } },
	{ "p-xm-g-16-cut-101.xm", 2, { { 2000, 0 }, { 2000, 0 }, { 2000, 0 } } },
	{ "p-xm-g-cut-0.xm", 2, { { 2000, 0 }, { 0, 0 }, { 0, 0 } } },
	{ "p-mtm-g-cut-101.mtm", 2, { { 2000, 0 }, { 2000, 0 }, { 2000, 0 } } },
	{ "p-mtm-g-cut-0.mtm", 2, { { 2000, 0 }, { 0, 0 }, { 0, 0 } } },
};

/* The bank's lengths, loops and data */
static void bank_hash(const tabby_song_bank *b, char out[65])
{
	struct sha256 h;
	uint32_t n;

	sha256_init(&h);
	for (n = 1; n <= tabby_song_bank_count(b); n++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(b, n);
		const uint32_t v[4] = { s->length, s->loop_start, s->loop_end, s->flags };

		sha256_update(&h, v, sizeof(v));
		if (s->data)
			sha256_update(&h, s->data, (size_t)s->length * ((s->flags & TABBY_SAMPLE_16BIT) ? 2 : 1));
	}
	sha256_hex(&h, out);
}

/* A song keeps the samples of the rule set it was imported under. Each file,
 * imported under each rule set, plays to its end under all of them. */
static int import_rules(const char *dir)
{
	static const int sets[3] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	static float buf[2 * 1024];
	size_t i;
	int from, to, bad = 0;

	for (i = 0; i < sizeof(mixed) / sizeof(mixed[0]); i++)
		for (from = 0; from < 3; from++) {
			const struct tabby_song_sample *s;
			struct tabby_song song;
			char before[65], after[65];
			char path[1024];

			snprintf(path, sizeof(path), "%s/%s", dir, mixed[i].file);
			if (import(path, sets[from], &song) != TABBY_SONG_OK) {
				fprintf(stderr, "FAIL import rules %s: no import\n", mixed[i].file);
				return 1;
			}
			s = tabby_song_bank_sample(song.bank, mixed[i].n);
			if (!s || s->length != mixed[i].read[from].length
			    || ((s->flags & TABBY_SAMPLE_LOOP) != 0) != mixed[i].read[from].loops) {
				fprintf(stderr, "FAIL import rules %s: sample %u under rule set %d\n", mixed[i].file,
					(unsigned)mixed[i].n, sets[from]);
				bad++;
			}
			bank_hash(song.bank, before);
			for (to = 0; to < 3; to++) {
				struct tabby_player_options po;
				tabby_player *p;
				size_t done = 0, got;

				tabby_player_options_default(&po);
				po.ruleset = sets[to];
				po.rate = 44100;
				if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
					fprintf(stderr, "FAIL import rules %s: no player\n", mixed[i].file);
					bad++;
					continue;
				}
				do {
					got = tabby_player_render(p, buf, 1024, TABBY_PLAYER_FLOAT);
					done += got;
				} while (got == 1024 && done < 44100 * 30);
				tabby_player_destroy(p);
				if (got == 1024 || done == 0) {
					fprintf(stderr, "FAIL import rules %s: %lu frames under rule set %d\n", mixed[i].file,
						(unsigned long)done, sets[to]);
					bad++;
				}
			}
			bank_hash(song.bank, after);
			if (strcmp(before, after)) {
				fprintf(stderr, "FAIL import rules %s: playing changed the samples\n", mixed[i].file);
				bad++;
			}
			tabby_song_release(&song);
		}
	if (!bad)
		printf("ok   player import rules\n");
	return bad != 0;
}

/* One cut or damaged module: if it imports, a player for it renders a
 * second in calls of random sizes and formats, seeks with keep and
 * play-through, and mutes a channel, and every byte comes back. A damaged
 * length can ask for hundreds of megabytes, so allocations over 16 MB are
 * refused and those imports end in NOMEM. Returns 1 for a failure. */
static int fuzz_run(const char *name, const unsigned char *data, size_t size, int variant, uint32_t *x,
	unsigned long *played)
{
	static float buf[2 * 4096];
	struct counting c;
	struct tabby_song_allocator a;
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p = NULL;
	const int rs = configs[variant & 1].ruleset;
	size_t done = 0;
	int e;

	memset(&c, 0, sizeof(c));
	c.ceiling = (size_t)16 << 20;
	a.alloc = c_alloc;
	a.free = c_free;
	a.user = &c;
	tabby_song_options_default(&so);
	so.ruleset = rs;
	so.allocator = &a;
	e = tabby_song_import(data, size, &so, &song);
	if (e != TABBY_SONG_OK)
		return c.live != 0;
	tabby_player_options_default(&po);
	po.ruleset = rs;
	po.rate = 44100;
	po.channels = (variant & 2) ? 1 : 2;
	po.loops = (variant & 4) ? -1 : 0;
	po.playthrough = (variant & 8) != 0;
	po.allocator = &a;
	e = tabby_player_create(&p, song.sequence, &po);
	tabby_song_release(&song);
	if (e == TABBY_PLAYER_OK) {
		static const int formats[] = { TABBY_PLAYER_S16, TABBY_PLAYER_FLOAT, TABBY_PLAYER_S32,
			TABBY_PLAYER_S32_ADD };
		(*played)++;
		while (done < 44100) {
			size_t n, got;
			*x = *x * 1103515245u + 12345u;
			n = 1 + (*x >> 8) % 4096;
			if (done > 22050 && done < 22050 + 4096) {
				tabby_player_seek(p, (int)((*x >> 4) % 8), (int)((*x >> 12) % 70), TABBY_SEEK_KEEP);
				tabby_player_mute(p, (int)((*x >> 20) % 64), 1);
			}
			if (po.playthrough && done == 0)
				tabby_player_seek(p, (int)((*x >> 4) % 4), (int)((*x >> 12) % 64), TABBY_SEEK_PLAYTHROUGH);
			memset(buf, 0, sizeof(buf));
			got = tabby_player_render(p, buf, n, formats[(*x >> 28) & 3]);
			done += got;
			if (got < n)
				break;
		}
		tabby_player_destroy(p);
	} else if (e != TABBY_PLAYER_ERR_NOMEM && e != TABBY_PLAYER_ERR_CONTENT && e != TABBY_PLAYER_ERR_ARGUMENT) {
		fprintf(stderr, "FAIL fuzz %s: create gave %d\n", name, e);
		return 1;
	}
	if (c.live) {
		fprintf(stderr, "FAIL fuzz %s: %lu bytes left\n", name, (unsigned long)c.live);
		return 1;
	}
	return 0;
}

/* Cut and damaged copies of each module through the player: 16 cuts and 48
 * copies with 1 to 8 random bytes changed, over both rule sets, mono and
 * stereo, with and without loops and the play-through seek */
static int fuzz(int nfiles, char **files)
{
	int i, k, bad = 0;
	unsigned long runs = 0, played = 0;
	uint32_t x = 12345;

	for (i = 0; i < nfiles && !bad; i++) {
		size_t size = 0;
		unsigned char *d = read_file(files[i], &size), *copy;
		if (!d)
			continue;
		copy = malloc(size ? size : 1);
		if (!copy) {
			free(d);
			return 1;
		}
		for (k = 0; k < 16 && !bad; k++) {
			bad += fuzz_run(files[i], d, size * (size_t)k / 16, k, &x, &played);
			runs++;
		}
		for (k = 0; k < 48 && !bad && size; k++) {
			int m;
			memcpy(copy, d, size);
			for (m = 0; m < 1 + k % 8; m++) {
				x = x * 1103515245u + 12345u;
				copy[(x >> 8) % size] = (unsigned char)(x >> 24);
			}
			bad += fuzz_run(files[i], copy, size, k + 3, &x, &played);
			runs++;
		}
		free(copy);
		free(d);
	}
	if (bad)
		fprintf(stderr, "FAIL player fuzz\n");
	else
		printf("ok   player fuzz: %d files, %lu modules, %lu played\n", nfiles, runs, played);
	return bad != 0;
}

/* A note with SD2 under SE2 starts again on tick 2 of every play of the row
 * (the decomp's SPEC-formats 4.2): with no ramping, the 300 frames from each
 * start equal the first play's. Without the rule the repeats carry on from
 * where the sample was. */
static int delay_repeat(const char *dir)
{
	static int16_t buf[2 * 4 * 6 * 882];
	char path[1024];
	int k, bad = 0;

	snprintf(path, sizeof(path), "%s/p-delay-repeat.it", dir);
	for (k = 0; k < 2; k++) {
		tabby_player *p = player_for(path, configs[k].ruleset, 0, 0, NULL, NULL);
		struct tabby_player_options po;
		const size_t row = 6 * 882, start = row + 2 * 882;
		int play;
		if (!p)
			return 1;
		tabby_player_options_default(&po);
		po.ruleset = configs[k].ruleset;
		po.rate = 44100;
		po.flags = (k ? BASS_B_PRESET_18 : BASS_B_PRESET_20) & ~(uint32_t)(BASS_B_RAMP | BASS_B_RAMPS);
		if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK) {
			tabby_player_destroy(p);
			return 1;
		}
		if (tabby_player_render(p, buf, 4 * row, TABBY_PLAYER_S16) != 4 * row)
			bad++;
		tabby_player_destroy(p);
		for (play = 1; play < 3; play++)
			if (memcmp(buf + 2 * start, buf + 2 * (start + play * row), 300 * 4)) {
				fprintf(stderr, "FAIL delay repeat %s: play %d doesn't start the note again\n",
					configs[k].name, play + 1);
				bad++;
			}
	}
	if (!bad)
		printf("ok   player delay repeat\n");
	return bad != 0;
}

/* An XM global volume slide on a row with EE2, ramps off: with speed 6 the
 * row plays on ticks 6 to 23 and the next row, also sliding, on 24 to 29.
 * Retail BASS 2.0 changes the volume on ticks 8 to 23 and 25 to 29. */
static int gslide_delay(const char *dir)
{
	static int16_t buf[2 * 31 * 882];
	char path[1024];
	tabby_player *p;
	struct tabby_player_options po;
	int t, bad = 0;

	snprintf(path, sizeof(path), "%s/p-gslide-delay.xm", dir);
	p = player_for(path, configs[0].ruleset, 0, 0, NULL, NULL);
	if (!p)
		return 1;
	tabby_player_options_default(&po);
	po.ruleset = configs[0].ruleset;
	po.rate = 44100;
	po.flags = BASS_B_PRESET_20 & ~(uint32_t)(BASS_B_RAMP | BASS_B_RAMPS);
	if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK
	    || tabby_player_render(p, buf, 31 * 882, TABBY_PLAYER_S16) != 31 * 882)
		bad++;
	tabby_player_destroy(p);
	for (t = 6; t < 30 && !bad; t++) {
		const int moved = buf[2 * (t * 882 + 441)] != buf[2 * ((t - 1) * 882 + 441)];
		const int want = (t >= 8 && t <= 23) || t >= 25;
		if (moved != want) {
			fprintf(stderr, "FAIL gslide delay: tick %d %s\n", t,
				moved ? "changes the volume" : "keeps the volume");
			bad++;
		}
	}
	if (!bad)
		printf("ok   player gslide delay\n");
	return bad != 0;
}

/* IT tremor I32 (new effects: on 3 ticks, off 2) at speed 6 with notes on
 * rows 0 and 2, ramps off. Retail 1.8 counts again from the second note on
 * tick 12; 2.0 carries on counting. */
static int tremor_note(const char *dir)
{
	static int16_t buf[2 * 24 * 882];
	char path[1024];
	int k, t, bad = 0;

	snprintf(path, sizeof(path), "%s/p-tremor-note.it", dir);
	for (k = 0; k < 2; k++) {
		tabby_player *p = player_for(path, configs[k].ruleset, 0, 0, NULL, NULL);
		struct tabby_player_options po;
		if (!p)
			return 1;
		tabby_player_options_default(&po);
		po.ruleset = configs[k].ruleset;
		po.rate = 44100;
		po.flags = (k ? BASS_B_PRESET_18 : BASS_B_PRESET_20) & ~(uint32_t)(BASS_B_RAMP | BASS_B_RAMPS);
		if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK
		    || tabby_player_render(p, buf, 24 * 882, TABBY_PLAYER_S16) != 24 * 882)
			bad++;
		tabby_player_destroy(p);
		for (t = 0; t < 24 && !bad; t++) {
			const int count = (k && t >= 12) ? t - 12 : t;
			const int on = buf[2 * (t * 882 + 441)] != 0;
			if (on != (count % 5 < 3)) {
				fprintf(stderr, "FAIL tremor note %s: tick %d is %s\n", configs[k].name, t,
					on ? "on" : "off");
				bad++;
			}
		}
	}
	if (!bad)
		printf("ok   player tremor note\n");
	return bad != 0;
}

/* S3M's C, V, X and S effects against retail BASS 2.0.0.22 and 1.8, from
 * libtabby-specs' traces/bass-s3m-effects.txt: the row each Cxx lands on,
 * and the left and right level in the middle of each odd row, without
 * ramps. */
struct s3m_levels { const char *file; int n; int16_t level[2][16][2]; };
static const struct s3m_levels s3m_levels[] = {
	{ "p-s3m-volume.s3m", 16, {
		{ { 4690, 1172 }, { 0, 0 }, { 585, 146 }, { 1172, 292 }, { 1758, 439 }, { 2345, 585 }, { 2418, 604 },
		  { 2931, 732 }, { 3518, 879 }, { 4104, 1025 }, { 4617, 1154 }, { 4690, 1172 }, { 4690, 1172 },
		  { 4690, 1172 }, { 4690, 1172 }, { 2345, 585 } },
		{ { 3722, 930 }, { 0, 0 }, { 464, 115 }, { 930, 232 }, { 1395, 348 }, { 1860, 464 }, { 1918, 479 },
		  { 2326, 581 }, { 2791, 697 }, { 3256, 813 }, { 3664, 915 }, { 3722, 930 }, { 3722, 930 },
		  { 3722, 930 }, { 3722, 930 }, { 1860, 464 } } } },
	{ "p-s3m-pan.s3m", 10, {
		{ { 6055, 0 }, { 5295, 759 }, { 4535, 1519 }, { 3015, 3039 }, { 1495, 4558 }, { 23, 6031 }, { 0, 6055 },
		  { 0, 6055 }, { 3039, -3040 }, { 0, 6055 } },
		{ { 4652, 0 }, { 4069, 583 }, { 3485, 1167 }, { 2317, 2335 }, { 1149, 3503 }, { 17, 4634 }, { 0, 4652 },
		  { 0, 4652 }, { 0, 4652 }, { 0, 4652 } } } },
	{ "p-s3m-special.s3m", 14, {
		{ { 4843, 1210 }, { 2421, 605 }, { 0, 0 }, { 4843, 1210 }, { 4843, 1210 }, { 4843, 1210 }, { 4843, 1210 },
		  { 4843, 1210 }, { 6055, 0 }, { 355, 5698 }, { 177, 2849 }, { 355, 5698 }, { 0, 0 }, { 355, 5698 } },
		{ { 3722, 930 }, { 1860, 464 }, { 0, 0 }, { 3722, 930 }, { 3722, 930 }, { 3722, 930 }, { 3722, 930 },
		  { 3722, 930 }, { 4652, 0 }, { 273, 4378 }, { 136, 2189 }, { 273, 4378 }, { 0, 0 }, { 273, 4378 } } } },
};
static const uint8_t s3m_breaks[10] = { 0, 9, 10, 15, 30, 63, 20, 40, 0, 0 };

static tabby_player *s3m_player(const char *dir, const char *file, int k)
{
	struct tabby_player_options po;
	char path[1024];
	tabby_player *p;

	snprintf(path, sizeof(path), "%s/%s", dir, file);
	p = player_for(path, configs[k].ruleset, 0, 0, NULL, NULL);
	if (!p)
		return NULL;
	tabby_player_options_default(&po);
	po.ruleset = configs[k].ruleset;
	po.rate = 44100;
	po.flags = (k ? BASS_B_PRESET_18 : BASS_B_PRESET_20) & ~(uint32_t)(BASS_B_RAMP | BASS_B_RAMPS);
	if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK) {
		tabby_player_destroy(p);
		return NULL;
	}
	return p;
}

static int s3m_effects(const char *dir)
{
	static int16_t buf[2 * 5292];
	int k, i, j, bad = 0;

	for (k = 0; k < 2; k++) {
		tabby_player *p;
		struct tabby_player_position pos;

		for (i = 0; i < 3; i++) {
			const struct s3m_levels *t = &s3m_levels[i];

			p = s3m_player(dir, t->file, k);
			if (!p)
				return 1;
			for (j = 0; j < 2 * t->n; j++) {
				const int16_t *want = t->level[k][j / 2];

				if (tabby_player_render(p, buf, 5292, TABBY_PLAYER_S16) != 5292)
					bad++;
				/* SC0 lets the note sound for one tick */
				if (i == 2 && j == 4 && (buf[2 * 440] != t->level[k][0][0] || buf[2 * 900])) {
					fprintf(stderr, "FAIL s3m effects %s: SC0's tick 0\n", configs[k].name);
					bad++;
				}
				if ((j & 1) && (buf[5292] != want[0] || buf[5293] != want[1])) {
					fprintf(stderr, "FAIL s3m effects %s %s row %d: %d/%d, not %d/%d\n", t->file,
						configs[k].name, j, buf[5292], buf[5293], want[0], want[1]);
					bad++;
				}
			}
			tabby_player_destroy(p);
		}
		p = s3m_player(dir, "p-s3m-break.s3m", k);
		if (!p)
			return 1;
		for (j = 0; j < 11; j++) {
			tabby_player_render(p, buf, 2646, TABBY_PLAYER_S16);
			tabby_player_position(p, &pos);
			if (j && (pos.order != j || pos.row != s3m_breaks[j - 1])) {
				fprintf(stderr, "FAIL s3m effects %s: break %d landed on order %d row %d\n", configs[k].name,
					j - 1, (int)pos.order, (int)pos.row);
				bad++;
			}
			tabby_player_render(p, buf, 2646, TABBY_PLAYER_S16);
		}
		tabby_player_destroy(p);
	}
	if (!bad)
		printf("ok   player s3m effects\n");
	return bad != 0;
}

/* Lines of a module, a rate, the channels, the frames and their hash: 1.8 plays the
 * module once, in calls of 4096 frames. */
static int rates(const char *list, const char *dir)
{
	FILE *f = fopen(list, "r");
	char name[256], want[65], hex[65], path[1024];
	unsigned rate, channels;
	unsigned long frames;
	int n = 0, bad = 0;

	if (!f)
		return 1;
	while (fscanf(f, "%255s %u %u %lu %64s", name, &rate, &channels, &frames, want) == 5) {
		struct tabby_player_options po;
		struct tabby_song song;
		struct sha256 h;
		tabby_player *p;
		int16_t buf[4096 * 2];
		size_t done = 0;

		snprintf(path, sizeof(path), "%s/%s", dir, name);
		if (import(path, TABBY_SONG_RULES_BASS18, &song) != TABBY_SONG_OK) {
			bad++;
			break;
		}
		tabby_player_options_default(&po);
		po.ruleset = TABBY_SONG_RULES_BASS18;
		po.rate = rate;
		po.channels = (int)channels;
		if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK) {
			tabby_song_release(&song);
			bad++;
			break;
		}
		tabby_song_release(&song);
		sha256_init(&h);
		while (done < 2 * rate) {
			const size_t ask = 2 * rate - done < 4096 ? 2 * rate - done : 4096;
			const size_t got = tabby_player_render(p, buf, ask, TABBY_PLAYER_S16);

			sha256_update(&h, buf, got * 2 * channels);
			done += got;
			if (got < ask)
				break;
		}
		sha256_hex(&h, hex);
		if (done != frames || strcmp(hex, want)) {
			fprintf(stderr, "FAIL rates %s %u %u: %lu frames %s\n", name, rate, channels,
				(unsigned long)done, hex);
			bad++;
		}
		tabby_player_destroy(p);
		n++;
	}
	fclose(f);
	if (!n)
		bad++;
	if (!bad)
		printf("ok   player rates: %d renders\n", n);
	return bad != 0;
}

/* Whether the play-through seek would notice that the song goes in circles. The last
 * order played is in *order. -1 for an error. */
static int comes_round(const void *d, size_t size, int ruleset, int *order)
{
	unsigned char seen[4][64] = {{0}};
	struct tabby_song_options so;
	struct tabby_song_mem mem;
	struct tabby_seek_step st;
	struct tabby_song song;
	struct bass_player *bp;
	int err = 0, back = 0, call_left = 512;
	long ticks;

	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	if (tabby_song_import(d, size, &so, &song) != TABBY_SONG_OK)
		return -1;
	mem.a = *tabby_song_libc_allocator();
	mem.bytes = 0;
	bp = bass_player_create(song.sequence, ruleset, 0, 8000, 0, &mem, &err);
	if (!bp) {
		tabby_song_release(&song);
		return -1;
	}
	bass_player_set_loops(bp, -1);
	for (ticks = 0; ticks < 5000 && !back; ticks++) {
		bass_player_step(bp, &st);
		if (st.row_started) {
			back = seen[st.order & 3][st.row & 63] && bass_player_circles(bp);
			seen[st.order & 3][st.row & 63] = 1;
		}
		bass_player_advance(bp, &call_left, 512);
	}
	*order = st.order;
	bass_player_destroy(bp);
	tabby_song_release(&song);
	return back;
}

/* Pattern loops that a seek mustn't wait for. In the MOD a Bxx beside an E62 leaves the
 * loop with passes to go, for an order that a second Bxx keeps repeating. The S3M's row
 * has SB2, SB0 and SB1: on 2.0 they share one count, which the last starts again when the
 * first ends it, so the row plays for ever with a count that's never 0. */
static int left_loop(const char *dir)
{
	/* row 8 of the second pattern, first channel */
	const size_t cell = 1084 + 1024 + 8 * 16;
	/* rows 3 and 4 of the first pattern */
	const size_t rows = 0xC0 + 19;
	static const unsigned char was[] = { 0x42, 0x04, 0, 0x80, 0x13, 0xB1, 0x81, 0x13, 0xB1, 0x42, 0x05, 0 };
	static const unsigned char now[] = { 0, 0x80, 0x13, 0xB2, 0x81, 0x13, 0xB0, 0x82, 0x13, 0xB1, 0, 0 };
	char path[1024];
	size_t size = 0;
	unsigned char *d;
	int k, order, bad = 0;

	snprintf(path, sizeof(path), "%s/p-mod-rows-2-e60-3-e62-and-b01.mod", dir);
	d = read_file(path, &size);
	if (!d || size < cell + 4) {
		free(d);
		return 1;
	}
	d[cell + 2] = 0x0B;
	d[cell + 3] = 1;
	for (k = 0; k < 2; k++)
		if (comes_round(d, size, configs[k].ruleset, &order) != 1 || order != 1) {
			fprintf(stderr, "FAIL left loop %s\n", configs[k].name);
			bad++;
		}
	free(d);

	snprintf(path, sizeof(path), "%s/p-s3m-rows-2-sb0-and-sb0-4-sb1-and-sb1.s3m", dir);
	d = read_file(path, &size);
	if (!d || size < rows + sizeof(was) || memcmp(d + rows, was, sizeof(was)) != 0) {
		free(d);
		return 1;
	}
	/* this one plays for ever with a count of 0 between the passes */
	if (comes_round(d, size, TABBY_SONG_RULES_BASS20, &order) != 1 || order != 0) {
		fprintf(stderr, "FAIL endless loop with a count of 0\n");
		bad++;
	}
	memcpy(d + rows, now, sizeof(now));
	if (comes_round(d, size, TABBY_SONG_RULES_BASS20, &order) != 1 || order != 0) {
		fprintf(stderr, "FAIL endless loop\n");
		bad++;
	}
	free(d);
	if (!bad)
		printf("ok   player left loop\n");
	return bad != 0;
}

/* The number alone on row 0 names an instrument that hasn't started in the first pass, and starts
 * it in the second. The hashes are retail BASS's with its LOOP flag. */
static int xm_loop(const char *dir)
{
	static const char *const want[2] = {
		"c766f762e4227e6f127a5c1200bc7494b75fb695c4703937dd567aa57cb767d1",
		"962b85f9ba7f8f5f914b9060efda739d53bc70bf793b9b4bc02306d508ac2172",
	};
	char path[1024], hex[65];
	int k, bad = 0;

	snprintf(path, sizeof(path), "%s/p-xm-c-never-volcol-both.xm", dir);
	for (k = 0; k < 2; k++) {
		struct sha256 h;
		tabby_player *p = player_for(path, configs[k].ruleset, -1, 0, NULL, NULL);

		if (!p)
			return 1;
		sha256_init(&h);
		if (render_hash(p, 88200, 4096, TABBY_PLAYER_S16, &h) != 88200)
			bad++;
		sha256_hex(&h, hex);
		if (strcmp(hex, want[k])) {
			fprintf(stderr, "FAIL xm loop %s: %s\n", configs[k].name, hex);
			bad++;
		}
		tabby_player_destroy(p);
	}
	if (!bad)
		printf("ok   player xm loop\n");
	return bad != 0;
}

/* p-s3m-pan with a global volume of vol in its header, 0 for its own */
static tabby_player *loud_player(const char *dir, int vol, int ramps)
{
	struct tabby_player_options po;
	struct tabby_song_options so;
	struct tabby_song song;
	char path[1024];
	tabby_player *p = NULL;
	size_t size;
	uint8_t *d;

	snprintf(path, sizeof(path), "%s/p-s3m-pan.s3m", dir);
	d = read_file(path, &size);
	if (!d)
		return NULL;
	if (vol)
		d[48] = (uint8_t)vol;
	tabby_song_options_default(&so);
	so.ruleset = TABBY_SONG_RULES_BASS20;
	if (tabby_song_import(d, size, &so, &song) == TABBY_SONG_OK) {
		tabby_player_options_default(&po);
		po.ruleset = so.ruleset;
		po.rate = 44100;
		if (!ramps)
			po.flags = BASS_B_PRESET_20 & ~(uint32_t)(BASS_B_RAMP | BASS_B_RAMPS);
		if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
			p = NULL;
		tabby_song_release(&song);
	}
	free(d);
	return p;
}

/* A note louder than full, here from an S3M's global volume of 255, can have side volumes past
 * 32 bits. They wrap, and a ramp to one goes over the end on the way. In the middle of each row
 * the ramped player is where the one without ramps is. */
static int loud_ramps(const char *dir)
{
	static float buf[3][2 * 5292];
	tabby_player *p[3];
	int i, row, side, wrapped = 0, bad = 0;

	p[0] = loud_player(dir, 0, 0);
	p[1] = loud_player(dir, 255, 0);
	p[2] = loud_player(dir, 255, 1);
	if (!p[0] || !p[1] || !p[2])
		return 1;
	for (row = 0; row < 20; row++) {
		for (i = 0; i < 3; i++)
			if (tabby_player_render(p[i], buf[i], 5292, TABBY_PLAYER_FLOAT) != 5292)
				bad++;
		for (side = 0; side < 2; side++) {
			const float own = buf[0][5292 + side], want = buf[1][5292 + side], got = buf[2][5292 + side];

			wrapped += own * want < 0;
			if (fabsf(want - got) > 2.0f / 32768) {
				fprintf(stderr, "FAIL loud ramps: row %d side %d is at %f, not %f\n", row, side, got, want);
				bad++;
			}
		}
	}
	for (i = 0; i < 3; i++)
		tabby_player_destroy(p[i]);
	if (!wrapped) {
		fprintf(stderr, "FAIL loud ramps: no side volume wraps\n");
		bad++;
	}
	if (!bad)
		printf("ok   player loud ramps\n");
	return bad != 0;
}

/* A resonant filter with a high cutoff can be unstable at a low rate. Its output grows to
 * infinity and then NaN within the first tick, and NaN is silence, until the next note. */
static int wild_filter(const char *dir)
{
	static int32_t buf[2 * 80];
	struct tabby_player_options po;
	char path[1024];
	tabby_player *p;
	int tick, k, bad = 0;

	snprintf(path, sizeof(path), "%s/p-filter-note.it", dir);
	p = player_for(path, TABBY_SONG_RULES_BASS20, 0, 0, NULL, NULL);
	if (!p)
		return 1;
	tabby_player_options_default(&po);
	po.ruleset = TABBY_SONG_RULES_BASS20;
	po.rate = 4000;
	if (tabby_player_set_options(p, &po) != TABBY_PLAYER_OK)
		bad++;
	for (tick = 0; tick < 26; tick++) {
		int loud = 0;

		if (tabby_player_render(p, buf, 80, TABBY_PLAYER_S32) != 80)
			bad++;
		for (k = 0; k < 2 * 80; k++)
			loud |= buf[k] != 0;
		if (loud != (tick == 0 || tick >= 24)) {
			fprintf(stderr, "FAIL wild filter: tick %d is %s\n", tick, loud ? "heard" : "silent");
			bad++;
		}
	}
	tabby_player_destroy(p);
	if (!bad)
		printf("ok   player wild filter\n");
	return bad != 0;
}

/* SC0, from the retail renders of libtabby-specs'
 * traces/bass-blank-patterns.txt (2.0.0.22 and 1.8 alike), at speeds 1 and
 * 3: without a note it cuts at once, and a note with it sounds for one tick,
 * or plays on at speed 1. In an S3M an S00 after SA1 repeats the SA1, which
 * does nothing, and not the S8F before it. */
static int note_cut(const char *dir)
{
	static const char *const files[] = { "p-s3m-cut-1.s3m", "p-s3m-cut-3.s3m", "p-cut-1.it", "p-cut-3.it" };
	static int16_t buf[2 * 12 * 3 * 882];
	int k, i, t, bad = 0;

	for (k = 0; k < 2; k++)
		for (i = 0; i < (int)(sizeof(files) / sizeof(files[0])); i++) {
			const int speed = i & 1 ? 3 : 1, ticks = 12 * speed;
			tabby_player *p = s3m_player(dir, files[i], k);

			if (!p)
				return 1;
			if (tabby_player_render(p, buf, (size_t)ticks * 882, TABBY_PLAYER_S16) != (size_t)ticks * 882)
				bad++;
			tabby_player_destroy(p);
			for (t = 0; t < ticks; t++) {
				const int row = t / speed, on = buf[2 * (t * 882 + 441)] != 0;
				const int want = row < 2 || (row >= 4 && row < 8 && (speed == 1 || t == 4 * speed)) || row >= 8;

				if (on != want) {
					fprintf(stderr, "FAIL note cut %s %s: tick %d of row %d is %s\n", files[i],
						configs[k].name, t % speed, row, on ? "on" : "off");
					bad++;
				}
			}
			/* the X00 of row 9 still holds after the S00 of row 11 */
			if (buf[2 * ((ticks - 1) * 882 + 441) + 1]) {
				fprintf(stderr, "FAIL note cut %s %s: S00 moved the pan\n", files[i], configs[k].name);
				bad++;
			}
		}
	if (!bad)
		printf("ok   player note cut\n");
	return bad != 0;
}

/* Blank patterns, from the retail logs of libtabby-specs'
 * traces/bass-blank-patterns.txt: the orders played and the rows each
 * plays. The IT file has blank patterns of 64, 32 and 100 rows, one with
 * offset 0, one of 300 rows, and orders 6 and 150 past its pattern count;
 * the S3M a stored blank one, one with offset 0, and orders 3 and 150. */
struct visit { int order, rows; };
static const struct { const char *file; struct visit visit[2][18]; } blank_visits[] = {
	{ "p-blank.it", {
		{ { 0, 2 }, { 1, 64 }, { 2, 2 }, { 3, 32 }, { 4, 2 }, { 5, 100 }, { 6, 2 }, { 7, 64 }, { 8, 2 }, { 9, 64 },
		  { 10, 2 }, { 12, 2 }, { 14, 2 }, { 15, 64 }, { 0, 2 } },
		{ { 0, 2 }, { 1, 64 }, { 2, 2 }, { 3, 32 }, { 4, 2 }, { 5, 100 }, { 6, 2 }, { 7, 64 }, { 8, 2 }, { 9, 300 },
		  { 10, 2 }, { 11, 64 }, { 12, 2 }, { 13, 64 }, { 14, 2 }, { 15, 64 }, { 0, 2 } } } },
	{ "p-blank.s3m", {
		{ { 0, 2 }, { 1, 64 }, { 2, 2 }, { 3, 64 }, { 4, 2 }, { 6, 2 }, { 8, 2 }, { 9, 64 }, { 0, 2 } },
		{ { 0, 2 }, { 1, 64 }, { 2, 2 }, { 3, 64 }, { 4, 2 }, { 6, 2 }, { 8, 2 }, { 9, 64 }, { 0, 2 } } } },
};

/* An MTM's order list 0, 255, 1 (SPEC-load-mtm 8): 1.8 ends the song at the
 * 255 and starts over, 2.0 skips it. One track of 64 rows whose first row
 * sets speed 1, played by both patterns. */
static int mtm_end_marker(void)
{
	static int16_t buf[2 * 882];
	static const int want[2][3] = { { 0, 2, 0 }, { 0, 0, 0 } };
	unsigned char f[66 + 128 + 192 + 2 * 64];
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	int k, v, r, bad = 0;

	memset(f, 0, sizeof(f));
	memcpy(f, "MTM", 3);
	f[24] = 1;                       /* tracks */
	f[26] = 1;                       /* the last pattern */
	f[27] = 2;                       /* the last order */
	f[32] = 64;
	f[33] = 1;                       /* channels */
	f[66 + 1] = 255;
	f[66 + 2] = 1;
	f[66 + 128 + 1] = 15;            /* F01 */
	f[66 + 128 + 2] = 1;
	f[66 + 128 + 192] = f[66 + 128 + 192 + 64] = 1;
	for (k = 0; k < 2; k++) {
		tabby_player *p;

		tabby_song_options_default(&so);
		so.ruleset = configs[k].ruleset;
		tabby_player_options_default(&po);
		po.ruleset = configs[k].ruleset;
		po.rate = 44100;
		po.loops = -1;
		if (tabby_song_import(f, sizeof(f), &so, &song) != TABBY_SONG_OK)
			return 1;
		if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
			return 1;
		for (v = 0; v < 3; v++)
			for (r = 0; r < 64; r++) {
				struct tabby_player_position pos;

				tabby_player_render(p, buf, 441, TABBY_PLAYER_S16);
				tabby_player_position(p, &pos);
				tabby_player_render(p, buf, 441, TABBY_PLAYER_S16);
				if (bad < 10 && (pos.order != want[k][v] || pos.row != r)) {
					fprintf(stderr, "FAIL MTM end marker %s: at %d.%d, not %d.%d\n", configs[k].name,
						(int)pos.order, (int)pos.row, want[k][v], r);
					bad++;
				}
			}
		tabby_player_destroy(p);
		tabby_song_release(&song);
	}
	return bad;
}

static int blank_patterns(const char *dir)
{
	static int16_t buf[2 * 882];
	int k, i, v, r, bad = mtm_end_marker();

	for (i = 0; i < 2; i++)
		for (k = 0; k < 2; k++) {
			char path[1024];
			tabby_player *p;

			snprintf(path, sizeof(path), "%s/%s", dir, blank_visits[i].file);
			p = player_for(path, configs[k].ruleset, -1, 0, NULL, NULL);
			if (!p)
				return 1;
			/* speed 1: a row is one tick of 882 frames */
			for (v = 0; blank_visits[i].visit[k][v].rows && bad < 10; v++)
				for (r = 0; r < blank_visits[i].visit[k][v].rows; r++) {
					struct tabby_player_position pos;

					tabby_player_render(p, buf, 441, TABBY_PLAYER_S16);
					tabby_player_position(p, &pos);
					tabby_player_render(p, buf, 441, TABBY_PLAYER_S16);
					if (pos.order != blank_visits[i].visit[k][v].order || pos.row != r) {
						fprintf(stderr, "FAIL blank patterns %s %s: at %d.%d, not %d.%d\n",
							blank_visits[i].file, configs[k].name, (int)pos.order, (int)pos.row,
							blank_visits[i].visit[k][v].order, r);
						bad++;
						break;
					}
				}
			tabby_player_destroy(p);
		}
	if (!bad)
		printf("ok   player blank patterns\n");
	return bad != 0;
}

/* The p-mtm-*.mtm modules, and MO3s made from some of them, which play the
 * same, or the p-mod-*.mod and the p-xm*-*.xm. One line for each and rule set: the frames of its first 8 seconds at
 * 44100 Hz without looping, and the hash of the 16-bit output in calls of 4096
 * frames, the last one of what's left. A rounding can depend on where a call ends. write prints the lines, otherwise they're compared with the list.
 * The lines are retail BASS's. p-xm-gvol.xm isn't in the list, because libtabby is off
 * by 1 from it in a few frames. A line with "-" for its frames has no result to compare. */
static int rules(const char *list, int n, char **files, int write)
{
	FILE *f = fopen(list, write ? "w" : "r");
	int i, k, bad = 0;

	if (!f)
		return 1;
	for (i = 0; i < n; i++)
		for (k = 0; k < 2; k++) {
			const char *slash = strrchr(files[i], '/'), *name = slash ? slash + 1 : files[i];
			char hex[65] = "refused", line[256], want[256], none[256];
			unsigned long done = 0;
			struct tabby_song song;
			struct tabby_player_options po;
			tabby_player *p;

			if (import(files[i], configs[k].ruleset, &song) != TABBY_SONG_OK) {
				fclose(f);
				return 1;
			}
			tabby_player_options_default(&po);
			po.ruleset = configs[k].ruleset;
			po.rate = 44100;
			if (tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK) {
				struct sha256 h;

				sha256_init(&h);
				done = (unsigned long)render_hash(p, 8 * 44100, 4096, TABBY_PLAYER_S16, &h);
				sha256_hex(&h, hex);
				tabby_player_destroy(p);
			}
			tabby_song_release(&song);
			snprintf(line, sizeof(line), "%s %s %lu %s\n", name, configs[k].name, done, hex);
			snprintf(none, sizeof(none), "%s %s -\n", name, configs[k].name);
			if (write) {
				fputs(line, f);
			} else if (!fgets(want, sizeof(want), f) || (strcmp(line, want) != 0 && strcmp(none, want) != 0)) {
				fprintf(stderr, "FAIL rules: %s", line);
				bad++;
			}
		}
	fclose(f);
	if (!bad && !write)
		printf("ok   player rules: %s, %d modules\n", list, n);
	return bad != 0;
}

/* An S6x with x at or above the speed counts from 0 a second time, but the row isn't read again
 * (SPEC-player-bass 6.12, 17). So a loop beside it counts once each time the row plays, and a
 * jump, a break or another delay acts once. The song's length shows it. */
static int s6x_row(const char *dir)
{
	enum { TICK = 882, SPEED = 3, ROW = 4 };
	static const char *const files[] = { "p-s3m-ticks-s61-d02.s3m", "p-mo3-s3m-ticks-s61-d02.mo3" };
	/* what's to the left of the S6x, how often that row plays, the rows before and after it
	 * each time, and the rows of the second pattern */
	static const struct { char letter; uint8_t param; int plays, others, second; } cells[] = {
		{ 0, 0, 1, 63, 64 },
		{ 'S', 0xB2, 3, 63 + 2 * 3, 64 },       /* back to the row after SB0's */
		{ 'S', 0xE2, 1, 63, 64 },               /* the S6x counts instead */
		{ 'C', 0x02, 1, ROW, 64 - 3 },          /* one row further than it says */
		{ 'B', 0x01, 1, ROW, 64 - 1 },
	};
	static const uint8_t orders[2] = { 0, 1 }, extra[2] = { SPEED, 15 };
	size_t f, i, x, k, bad = 0;

	for (f = 0; f < 2; f++)
		for (i = 0; i < sizeof(cells) / sizeof(cells[0]); i++)
			for (x = 0; x < 2; x++)
				for (k = 0; k < 2; k++) {
					static float out[2 * 4096];
					const size_t want = (size_t)TICK * (cells[i].plays * (SPEED + extra[x])
						+ SPEED * (cells[i].others + cells[i].second));
					struct tabby_song_cell *grid;
					struct tabby_song song;
					struct tabby_player_options po;
					tabby_player *p = NULL;
					tabby_edit *e;
					char path[512];
					size_t frames = 0, got;

					snprintf(path, sizeof(path), "%s/%s", dir, files[f]);
					if (import(path, configs[k].ruleset, &song) != TABBY_SONG_OK)
						return 1;
					tabby_edit_begin(&e, song.sequence);
					tabby_edit_pattern_remove(e, 0);
					tabby_edit_pattern_remove(e, 1);
					tabby_edit_pattern(e, 1, 64, TABBY_FORM_IT);
					grid = tabby_edit_pattern(e, 0, 64, TABBY_FORM_IT);
					if (grid) {
						grid[0].type[1] = TABBY_CMD_IT_LETTER('S');
						grid[0].param[1] = 0xB0;
						grid[1].type[1] = TABBY_CMD_IT_LETTER('A');
						grid[1].param[1] = SPEED;
						if (cells[i].letter)
							grid[64 * ROW].type[1] = (uint16_t)TABBY_CMD_IT_LETTER(cells[i].letter);
						grid[64 * ROW].param[1] = cells[i].param;
						grid[64 * ROW + 1].type[1] = TABBY_CMD_IT_LETTER('S');
						grid[64 * ROW + 1].param[1] = 0x60 | extra[x];
					}
					tabby_edit_orders(e, orders, 2, TABBY_FORM_IT, TABBY_KEEP_ORDER_NUMBER);
					tabby_player_options_default(&po);
					po.ruleset = configs[k].ruleset;
					po.rate = 44100;
					if (tabby_edit_apply(e, NULL, NULL, NULL) == TABBY_SONG_OK
					    && tabby_player_create(&p, song.sequence, &po) == TABBY_PLAYER_OK)
						while (frames < 2 * want && (got = tabby_player_render(p, out, 4096, TABBY_PLAYER_FLOAT)) > 0)
							frames += got;
					if (frames != want) {
						fprintf(stderr, "FAIL S6x row: %s %s, %c%02X beside S6%X: %lu frames, not %lu\n", files[f], configs[k].name,
							cells[i].letter ? cells[i].letter : '-', cells[i].param, extra[x], (unsigned long)frames, (unsigned long)want);
						bad++;
					}
					tabby_player_destroy(p);
					tabby_song_release(&song);
				}
	if (!bad)
		printf("ok   player S6x rows\n");
	return bad != 0;
}

/* An order of 255 on 1.8, with a loop left: the song goes on at its restart order, and an
 * XM plays a 255 there as 64 empty rows. A row has 1764 frames and a pattern 4 rows. */
static int restarts(const char *dir)
{
	enum { PATTERN = 4 * 1764, MARKER = 64 * 1764 };
	static const struct { const char *name; size_t frames; } songs[] = {
		{ "p-xm-z-orders-0-1-255-restart-0.xm", 4 * PATTERN },
		{ "p-xm-z-orders-0-1-255-restart-1.xm", 3 * PATTERN },
		{ "p-xm-z-orders-0-1-255-restart-2.xm", 2 * PATTERN + MARKER },
		{ "p-xm-z-orders-0-1-255-2-restart-3.xm", 3 * PATTERN },
		{ "p-xm-z-orders-255-0-1-restart-0.xm", 2 * PATTERN + MARKER },
		{ "p-xm-z-orders-255-0-1-restart-1.xm", 2 * PATTERN },
	};
	size_t i, bad = 0;

	for (i = 0; i < sizeof(songs) / sizeof(songs[0]); i++) {
		static float x[2 * 4096];
		char path[512];
		tabby_player *p;
		size_t frames = 0, got = 0;

		snprintf(path, sizeof(path), "%s/%s", dir, songs[i].name);
		p = player_for(path, TABBY_SONG_RULES_BASS18, 1, 0, NULL, NULL);
		while (p && frames < 1000000 && (got = tabby_player_render(p, x, 4096, TABBY_PLAYER_FLOAT)) > 0)
			frames += got;
		if (frames != songs[i].frames) {
			fprintf(stderr, "FAIL restarts: %s plays %lu frames, not %lu\n", songs[i].name, (unsigned long)frames,
				(unsigned long)songs[i].frames);
			bad++;
		}
		tabby_player_destroy(p);
	}
	if (!bad)
		printf("ok   player restarts: %lu songs\n", (unsigned long)i);
	return bad != 0;
}

/* ------------------------------------------------------------------------ */
/* max_rate */

struct strict {
	unsigned long calls;
	size_t live;
	int closed;             /* every allocation fails */
	int closed_calls;       /* allocations and frees while closed */
};

static void *s_alloc(void *user, size_t size)
{
	struct strict *c = user;

	c->calls++;
	if (c->closed) {
		c->closed_calls++;
		return NULL;
	}
	c->live += size;
	return malloc(size ? size : 1);
}

static void s_free(void *user, void *ptr, size_t size)
{
	struct strict *c = user;

	if (!ptr)
		return;
	c->closed_calls += c->closed;
	c->live -= size;
	free(ptr);
}

/* Creates a player on song with an allocator of its own */
static tabby_player *strict_player(struct tabby_song *song, struct tabby_player_options *po, unsigned max_rate,
	struct strict *c, struct tabby_song_allocator *a)
{
	tabby_player *p = NULL;

	memset(c, 0, sizeof(*c));
	a->alloc = s_alloc;
	a->free = s_free;
	a->user = c;
	po->allocator = a;
	po->max_rate = max_rate;
	return tabby_player_create(&p, song->sequence, po) == TABBY_PLAYER_OK ? p : NULL;
}

#define EXPECT(x, what) do { \
		if (!(x)) { \
			fprintf(stderr, "FAIL max-rate %s, rules %d, %d channels: %s\n", file, rules, channels, what); \
			bad++; \
		} \
	} while (0)

/* A note on a song channel, or a preview's lane */
static void test_note(struct tabby_note *n, int channel, int key)
{
	memset(n, 0, sizeof(*n));
	n->size = sizeof(*n);
	n->channel = channel;
	n->start = TABBY_NOTE_NEXT_FRAME;
	n->cell.note = (uint8_t)key;
	n->cell.instrument = 1;
}

static int max_rate_file(const char *file, int rules, int channels)
{
	static const unsigned changes[] = { 48000, 192000, 4000, 191999, 44100, 8000, 96000, 22050, 48000, 44100 };
	static float x[2 * 3000], y[2 * 3000];
	struct tabby_song song;
	struct tabby_player_options po, oa, ob;
	struct tabby_preview_options vo, wo;
	struct strict ca, cb, cv, cw;
	struct tabby_song_allocator aa, ab, av, aw;
	struct tabby_note n;
	tabby_player *a, *b;
	tabby_preview *v = NULL, *w = NULL;
	tabby_edit *e = NULL;
	uint32_t id;
	size_t kept;
	int i, k, bad = 0;

	if (import(file, rules, &song) != TABBY_SONG_OK)
		return 0;
	tabby_player_options_default(&po);
	po.ruleset = rules;
	po.rate = 44100;
	po.channels = channels;
	po.loops = -1;
	oa = ob = po;
	a = strict_player(&song, &oa, 192000, &ca, &aa);
	b = strict_player(&song, &ob, 0, &cb, &ab);
	if (!a || !b) {
		tabby_player_destroy(a);
		tabby_player_destroy(b);
		tabby_song_release(&song);
		return 0;
	}
	/* 2 buffers of (rate >> 6) * 4 + 4 values */
	EXPECT(ca.live - cb.live == (rules == TABBY_SONG_RULES_IT ? 0 : 2 * 4 * 4 * ((192000u >> 6) - (44100u >> 6))),
		"the memory");
	EXPECT(tabby_player_bytes(a) == ca.live && tabby_player_bytes(b) == cb.live, "the bytes");

	/* previews that follow each */
	tabby_preview_options_default(&vo);
	vo.ruleset = rules;
	vo.rate = 44100;
	vo.channels = channels;
	vo.voices = 8;
	wo = vo;
	memset(&cv, 0, sizeof(cv));
	memset(&cw, 0, sizeof(cw));
	av = aa;
	av.user = &cv;
	aw = aa;
	aw.user = &cw;
	vo.allocator = &av;
	vo.max_rate = 192000;
	wo.allocator = &aw;
	if (tabby_preview_create(&v, &vo) != TABBY_PLAYER_OK || tabby_preview_create(&w, &wo) != TABBY_PLAYER_OK)
		return 1;
	tabby_preview_follow(v, a);
	tabby_preview_follow(w, b);

	kept = ca.live;
	for (i = 0; i < 40; i++) {
		const size_t frames = 137 + 311 * (size_t)(i % 9);
		size_t got;

		/* a held key, on both players and pools */
		if (i % 8 == 3) {
			test_note(&n, 1, 60 + i % 12);
			k = tabby_player_note_on(a, &n, &id);
			EXPECT(tabby_player_note_on(b, &n, &id) == k, "a note");
			test_note(&n, 0, 64);
			k = tabby_preview_note_on(v, &n, &id);
			EXPECT(tabby_preview_note_on(w, &n, &id) == k, "a preview");
		}
		/* with no change of the rate up to here, max_rate changes nothing */
		got = tabby_player_render(a, x, frames, TABBY_PLAYER_FLOAT);
		EXPECT(tabby_player_render(b, y, frames, TABBY_PLAYER_FLOAT) == got
			&& !memcmp(x, y, got * (size_t)channels * sizeof(*x)), "the output");
		tabby_preview_render(v, x, frames, TABBY_PLAYER_FLOAT);
		tabby_preview_render(w, y, frames, TABBY_PLAYER_FLOAT);
		EXPECT(!memcmp(x, y, frames * (size_t)channels * sizeof(*x)), "a preview's output");
		if (i < 5)
			continue;

		ca.closed = cv.closed = 1;
		/* above it nothing changes, which the next render shows */
		oa.rate = 192001;
		EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_ERR_ARGUMENT, "above the highest rate there is");
		oa.rate = ob.rate = vo.rate = wo.rate = changes[i % 10];
		EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_OK, "a new rate");
		EXPECT(tabby_preview_set_options(v, &vo) == TABBY_PLAYER_OK, "a preview's new rate");
		ca.closed = cv.closed = 0;
		EXPECT(tabby_player_set_options(b, &ob) == TABBY_PLAYER_OK, "a new rate without a max_rate");
		EXPECT(tabby_preview_set_options(w, &wo) == TABBY_PLAYER_OK, "a preview's without one");
		EXPECT(tabby_player_next_tick(a) == tabby_player_next_tick(b), "the rest of the tick");
	}
	EXPECT(!ca.closed_calls && !cv.closed_calls && ca.live == kept, "an allocation or a free");

	/* a new maximum, or none, needs a new player */
	oa.max_rate = 0;
	EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_ERR_ARGUMENT, "another max_rate");
	oa.max_rate = 192000;
	vo.max_rate = 0;
	EXPECT(tabby_preview_set_options(v, &vo) == TABBY_PLAYER_ERR_ARGUMENT, "a preview's other max_rate");

	/* an edit that's open, prepared and committed */
	if (tabby_edit_begin(&e, song.sequence) == TABBY_SONG_OK) {
		EXPECT(tabby_player_set_options(b, &ob) == TABBY_PLAYER_ERR_BUSY, "an edit without a max_rate");
		if (rules != TABBY_SONG_RULES_IT) {
			oa.flags = rules == TABBY_SONG_RULES_BASS20 ? BASS_B_PRESET_20 ^ BASS_B_STOPBACK : BASS_B_PRESET_18 ^ BASS_B_STOPBACK;
			EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_ERR_BUSY, "new flags during an edit");
			oa.flags = 0;
		}
		for (k = 0; k < 3; k++) {
			ca.closed = 1;
			oa.rate = changes[k];
			EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_OK, "a new rate during an edit");
			ca.closed = 0;
			tabby_player_render(a, x, 333, TABBY_PLAYER_FLOAT);
			if (k == 0) {
				tabby_edit_pattern(e, 0, 0, TABBY_FORM_SOURCE);
				EXPECT(tabby_edit_prepare(e) == TABBY_SONG_OK, "prepare");
			} else if (k == 1) {
				EXPECT(tabby_edit_commit(e) == TABBY_SONG_OK, "commit");
			}
		}
		tabby_edit_end(e);
	}
	EXPECT(!ca.closed_calls, "an allocation or a free during an edit");

	tabby_preview_destroy(v);
	tabby_preview_destroy(w);
	tabby_player_destroy(a);
	tabby_player_destroy(b);
	EXPECT(!ca.live && !cb.live && !cv.live && !cw.live, "a leak");

	/* a max_rate between the two: the rate above it fails, and the player goes on */
	oa = ob = po;
	oa.rate = 48001;
	EXPECT(!strict_player(&song, &oa, 48000, &ca, &aa) && !ca.calls, "a max_rate below the rate");
	oa.rate = 44100;
	EXPECT(!strict_player(&song, &oa, 192001, &ca, &aa) && !ca.calls, "a max_rate that's too high");
	a = strict_player(&song, &oa, 48000, &ca, &aa);
	b = strict_player(&song, &ob, 0, &cb, &ab);
	if (!a || !b)
		return 1;
	for (i = 0; i < 6; i++) {
		const size_t got = tabby_player_render(a, x, 1501, TABBY_PLAYER_FLOAT);

		EXPECT(tabby_player_render(b, y, 1501, TABBY_PLAYER_FLOAT) == got
			&& !memcmp(x, y, got * (size_t)channels * sizeof(*x)), "the output after a refused rate");
		ca.closed = 1;
		oa.rate = 48001;
		oa.loops = i;
		EXPECT(tabby_player_set_options(a, &oa) == TABBY_PLAYER_ERR_ARGUMENT, "a rate above max_rate");
		ca.closed = 0;
	}
	/* the tick's rest keeps its length, and goes on where it was: at twice the rate, every
	 * other frame is about the one that the old rate would have had */
	if (rules != TABBY_SONG_RULES_IT) {
		const uint32_t left = tabby_player_next_tick(b);

		ob.rate = 88200;
		tabby_player_set_options(b, &ob);
		EXPECT(tabby_player_next_tick(b) == 2 * left, "the length of the tick's rest");
		if (left > 0 && left <= 1500) {
			double most = 0, far = 0;
			size_t s, c;

			tabby_player_render(a, x, left, TABBY_PLAYER_FLOAT);
			tabby_player_render(b, y, 2 * left, TABBY_PLAYER_FLOAT);
			for (s = 0; s < left; s++)
				for (c = 0; c < (size_t)channels; c++) {
					const double was = x[s * (size_t)channels + c], now = y[2 * s * (size_t)channels + c];

					most += was * was;
					far += (was - now) * (was - now);
				}
			EXPECT(far <= most * 0.1, "the tick's rest sounds different");
		}
	}
	tabby_player_destroy(a);
	tabby_player_destroy(b);
	EXPECT(!ca.closed_calls && !ca.live && !cb.live, "a leak or an allocation");
	tabby_song_release(&song);
	return bad;
}

static int max_rate(int nfiles, char **files)
{
	static const int rules[] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	int i, k, bad = 0;

	for (i = 0; i < nfiles; i++)
		for (k = 0; k < 6; k++)
			bad += max_rate_file(files[i], rules[k / 2], 1 + (k & 1));
	if (bad)
		fprintf(stderr, "FAIL max-rate: %d\n", bad);
	else
		printf("ok   player max-rate: %d files\n", nfiles);
	return bad != 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "max-rate"))
		return max_rate(argc - 2, argv + 2);
	if (argc == 3 && !strcmp(argv[1], "s6x-row"))
		return s6x_row(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "restarts"))
		return restarts(argv[2]);
	if (argc == 2 && !strcmp(argv[1], "math"))
		return math();
	if (argc == 3 && !strcmp(argv[1], "posloop"))
		return posloop(argv[2]);
	if (argc == 7 && !strcmp(argv[1], "posloop-wav"))
		return posloop_wav(argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "fuzz"))
		return fuzz(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "mono"))
		return mono(argc - 2, argv + 2);
	if (argc == 3 && !strcmp(argv[1], "delay-repeat"))
		return delay_repeat(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "gslide-delay"))
		return gslide_delay(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "tremor-note"))
		return tremor_note(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "xm-loop"))
		return xm_loop(argv[2]);
	if (argc == 4 && !strcmp(argv[1], "rates"))
		return rates(argv[2], argv[3]);
	if (argc == 3 && !strcmp(argv[1], "left-loop"))
		return left_loop(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "loud-ramps"))
		return loud_ramps(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "wild-filter"))
		return wild_filter(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "s3m-effects"))
		return s3m_effects(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "note-cut"))
		return note_cut(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "blank-patterns"))
		return blank_patterns(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "import-rules"))
		return import_rules(argv[2]);
	if (argc >= 3 && (!strcmp(argv[1], "rules") || !strcmp(argv[1], "write-rules")))
		return rules(argv[2], argc - 3, argv + 3, argv[1][0] == 'w');
	if (argc == 3 && !strcmp(argv[1], "stopback"))
		return stopback(argv[2]);
	if (argc >= 2 && !strcmp(argv[1], "seeks"))
		return seeks(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "events"))
		return events(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "mute"))
		return mute(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "rebind-points"))
		return rebind_points(argc - 2, argv + 2);
	if (argc >= 2 && !strcmp(argv[1], "rebind"))
		return rebind(argc - 2, argv + 2);
	if (argc >= 3 && !strcmp(argv[1], "hashes"))
		return hashes(atof(argv[2]), argc - 3, argv + 3);
	if (argc == 4 && !strcmp(argv[1], "renders"))
		return check_renders(argv[2], argv[3]);
	if (argc == 4 && !strcmp(argv[1], "write"))
		return write_renders(argv[2], argv[3]);
	if (argc == 3 && !strcmp(argv[1], "oom"))
		return oom(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "options"))
		return options(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "formats"))
		return formats(argv[2]);
	fprintf(stderr, "usage: player-test renders|write DIR LIST | rules|write-rules LIST FILE... | oom|options|formats DIR | hashes SECONDS FILE...\n"
		"       | seeks|events|mute|rebind|rebind-points|max-rate FILE... | mono FILE... | fuzz FILE... | math | stopback DIR\n"
		"       | delay-repeat DIR | gslide-delay DIR | tremor-note DIR | s3m-effects DIR | loud-ramps DIR | wild-filter DIR | xm-loop DIR | rates LIST DIR | left-loop DIR | note-cut DIR | blank-patterns DIR | import-rules DIR | posloop DIR | s6x-row DIR | restarts DIR | posloop-wav MODULE RULESET NAME CALL OUT\n");
	return 2;
}
