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
 *   player-test formats DIR         the 32-bit forms against the 16-bit form
 *   player-test hashes SECONDS FILE...  prints render hashes of any modules, for
 *                                   comparing two builds of the player
 *
 * The render list holds the player's own earlier renders of the synthetic
 * modules that tools/gen-player-vectors.py writes. It's a regression check
 * of the player against itself; the reference renders are checked outside
 * this repository. */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"
#include "sha256.h"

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
	err = tabby_song_import(d, size, &so, song);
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

int main(int argc, char **argv)
{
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
	fprintf(stderr, "usage: player-test renders|write DIR LIST | oom|options|formats DIR | hashes SECONDS FILE...\n");
	return 2;
}
