/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules player's seek, state and duration gates. It prints the lines
 * of the reference's harnesses (SPEC-player-it-seek 4.12, 5.5), so the
 * outputs can be compared or hashed.
 *
 *   it-gates seekdump FILE [SECONDS] [fresh|reverse]
 *   it-gates statecheck FILE SECONDS OTHER
 *   it-gates duration FILE [RATE] */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player/it/it.h"
#include "tabby/player.h"
#include "tabby/song.h"

#define RATE 48000

static struct tabby_song song_of(const char *path, int structure_only, int *err)
{
	struct tabby_song song;
	struct tabby_song_options so;
	FILE *f = fopen(path, "rb");
	unsigned char *d;
	long n;

	memset(&song, 0, sizeof(song));
	*err = -1;
	if (!f)
		return song;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	d = malloc(n > 0 ? (size_t)n : 1);
	if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
		tabby_song_options_default(&so);
		so.ruleset = TABBY_SONG_RULES_IT;
		so.structure_only = structure_only;
		*err = tabby_song_import(d, (size_t)n, &so, &song);
	}
	free(d);
	fclose(f);
	return song;
}

static tabby_player *open_player(const struct tabby_song *song, unsigned rate)
{
	struct tabby_player_options po;
	tabby_player *p = NULL;

	tabby_player_options_default(&po);
	po.ruleset = TABBY_SONG_RULES_IT;
	po.rate = rate;
	po.loops = -1;
	if (tabby_player_create(&p, song->sequence, &po) != TABBY_PLAYER_OK) {
		fprintf(stderr, "player create failed\n");
		exit(1);
	}
	return p;
}

/* ------------------------------------------------------------------------ */

static int seekdump(const char *path, int seconds, const char *mode)
{
	static float buf[1000 * 2];
	const int fresh = !strcmp(mode, "fresh"), reverse = !strcmp(mode, "reverse");
	struct tabby_song_counts counts;
	struct tabby_song song;
	const struct it_player *ip;
	const uint8_t *orders;
	tabby_player *p;
	int err, count, k;

	song = song_of(path, 0, &err);
	if (err != TABBY_SONG_OK) {
		printf("load error %d\n", err);
		return 0;
	}
	p = open_player(&song, RATE);
	ip = tabby_player_it_of(p);
	orders = tabby_player_orders(p, &count);
	tabby_song_counts(song.sequence, &counts);
	printf("orders %d channels %u\n", count, counts.channels);
	for (k = 0; k < count; k++) {
		const int o = reverse ? count - 1 - k : k;
		const int pattern = orders[o];
		const int rows = pattern < 240 && ip->itr.pat[pattern].rows > 0 ? (int)ip->itr.pat[pattern].rows : 0;
		int cand[4], n = 0, i, j;
		int want[4];

		if (pattern == 254) {
			printf("%d skip\n", o);
			continue;
		}
		want[0] = 0;
		want[1] = fresh ? rows / 2 : 1;
		want[2] = fresh ? -1 : rows / 2;
		want[3] = fresh ? -1 : rows - 1;
		for (i = 0; i < 4; i++) {
			for (j = 0; j < n && cand[j] != want[i]; j++)
				;
			if (want[i] >= 0 && j == n)
				cand[n++] = want[i];
		}
		for (i = 0; i < n; i++) {
			struct tabby_player_position pos;
			uint64_t h = 0xCBF29CE484222325ull;
			long left = (long)seconds * RATE, done = 0;
			int e;

			if (fresh) {
				tabby_player_destroy(p);
				p = open_player(&song, RATE);
				ip = tabby_player_it_of(p);
				orders = tabby_player_orders(p, &count);
			}
			e = tabby_player_seek(p, o, cand[i], TABBY_SEEK_PLAYTHROUGH);
			tabby_player_position(p, &pos);
			while (e >= 0 && done < left) {
				const size_t want_n = left - done < 1000 ? (size_t)(left - done) : 1000;
				const size_t got = tabby_player_render(p, buf, want_n, TABBY_PLAYER_FLOAT);
				size_t b;

				for (b = 0; b < got * 2; b++) {
					uint32_t x;
					int c;

					memcpy(&x, &buf[b], 4);
					for (c = 0; c < 4; c++)
						h = (h ^ ((x >> (8 * c)) & 255)) * 0x100000001B3ull;
				}
				done += (long)got;
				if (got < want_n)
					break;
			}
			printf("%d %d pat %d -> %d at %d:%d pos %.6f frames %ld hash %016llx\n", o, cand[i], pattern,
				e == TABBY_PLAYER_ERR_POSITION ? -5 : 0, pos.order, pos.row,
				(double)(pos.section_offset + pos.frames) / RATE, done, (unsigned long long)h);
		}
	}
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return 0;
}

/* ------------------------------------------------------------------------ */

#define CALL 300
#define CMP 1600

/* A row of the song that has an SB1..SBF (what 1), or a control note (0) */
static int row_has(const struct it_player *ip, int order, int row, int what)
{
	const struct tabby_itr_pattern *pt;
	uint32_t c;

	if (order < 0 || order > 255 || ip->itr.orders[order] >= 240)
		return 0;
	pt = &ip->itr.pat[ip->itr.orders[order]];
	if (row < 0 || row >= pt->rows || !pt->cells)
		return 0;
	for (c = 0; c < pt->width; c++) {
		const struct tabby_itr_cell *cell = &pt->cells[(uint32_t)row * pt->width + c];

		if (what ? cell->ft == TABBY_ITR_FX_A + 'S' - 'A' && cell->fp >= 0xB1 && cell->fp <= 0xBF
		    : cell->note >= TABBY_NOTE_FADE)
			return 1;
	}
	return 0;
}

struct place {
	int order, row;
};

/* Renders CMP calls and compares them with the continuous render from call k */
static int equal_run(tabby_player *p, const float *whole, long k)
{
	static float buf[CALL * 2];
	long i;
	int same = 1;

	for (i = 0; i < CMP; i++)
		if (tabby_player_render(p, buf, CALL, TABBY_PLAYER_FLOAT) != CALL
		    || memcmp(buf, whole + (k + i) * CALL * 2, sizeof(buf)) != 0)
			same = 0;
	return same;
}

static int statecheck(const char *path, int seconds, const char *other_path)
{
	const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
	const long most = (long)seconds * RATE / CALL + CMP;
	static const long fixed[] = { 321, 1168, 3203, 7207 };
	static const char *const why_names[] = { "time", "loop", "noteoff" };
	struct { long k; int why; } point[16];
	struct tabby_song song, other, bare;
	struct tabby_song_counts counts;
	struct place *at;
	tabby_player *p;
	const struct it_player *ip;
	float *whole;
	char fails[1024] = "";
	int err, points = 0, loops = 0, offs = 0, exact = 0, undisturbed = 0, reload = 0, i;
	int refused = 0, tried = 0;
	size_t least = 0, largest = 0;
	long H = 0, k;

	song = song_of(path, 0, &err);
	if (err != TABBY_SONG_OK) {
		printf("%s load fail\n", name);
		return 0;
	}
	whole = malloc((size_t)most * CALL * 2 * sizeof(float));
	at = malloc((size_t)(most + 1) * sizeof(*at));
	if (!whole || !at)
		return 1;
	p = open_player(&song, RATE);
	ip = tabby_player_it_of(p);
	for (H = 0; H < most; H++) {
		struct tabby_player_position pos;

		tabby_player_position(p, &pos);
		at[H].order = pos.order;
		at[H].row = pos.row;
		if (tabby_player_render(p, whole + H * CALL * 2, CALL, TABBY_PLAYER_FLOAT) < CALL)
			break;
	}
	{
		struct tabby_player_position pos;

		tabby_player_position(p, &pos);
		at[H].order = pos.order;
		at[H].row = pos.row;
	}
	if (H < 2 * CMP) {
		printf("%s too short (%ld chunks)\n", name, H);
		goto done;
	}
	for (i = 0; i < 4; i++)
		if (fixed[i] + CMP <= H) {
			point[points].k = fixed[i];
			point[points++].why = 0;
		}
	for (k = 1; k + CMP <= H && points < 16; k++) {
		const struct place a = at[k - 1], b = at[k];
		const uint8_t entry = a.order >= 0 && a.order < 256 ? ip->itr.orders[a.order] : 255;

		if (entry >= 240 || ip->itr.pat[entry].rows <= a.row)
			continue;
		if (loops < 3 && row_has(ip, a.order, a.row, 1) && b.order == a.order && b.row < a.row) {
			point[points].k = k;
			point[points++].why = 1;
			loops++;
		} else if (offs < 3 && row_has(ip, a.order, a.row, 0) && b.order == a.order && b.row == a.row
		    && (k < 2 || at[k - 2].row != a.row)) {
			point[points].k = k;
			point[points++].why = 2;
			offs++;
		}
	}

	for (i = 0; i < points; i++) {
		static float buf[CALL * 2];
		tabby_player *b = open_player(&song, RATE), *f = open_player(&song, RATE);
		size_t size;
		uint8_t *st;
		int e, ok;

		for (k = 0; k < point[i].k; k++)
			tabby_player_render(b, buf, CALL, TABBY_PLAYER_FLOAT);
		size = tabby_player_save_state(b, NULL, 0);
		st = malloc(size ? size : 1);
		if (!st || !size || tabby_player_save_state(b, st, size) != size) {
			printf("%s save fail\n", name);
			goto done;
		}
		if (!least || size < least)
			least = size;
		if (size > largest)
			largest = size;
		e = tabby_player_load_state(f, st, size);
		if (e != TABBY_PLAYER_OK) {
			printf("%s load_state error %d at %s %ld\n", name, e == TABBY_PLAYER_ERR_STATE ? -6 : e,
				why_names[point[i].why], point[i].k);
			goto done;
		}
		ok = equal_run(f, whole, point[i].k);
		exact += ok;
		if (!ok) {
			const size_t used = strlen(fails);

			snprintf(fails + used, sizeof(fails) - used, " %s@%ld", why_names[point[i].why], point[i].k);
		}
		undisturbed += equal_run(b, whole, point[i].k);
		reload += tabby_player_load_state(b, st, size) == TABBY_PLAYER_OK && equal_run(b, whole, point[i].k);

		if (i == 0) {
			tabby_player *q;

			st[size / 2] ^= 16;
			tried++;
			refused += tabby_player_load_state(f, st, size) == TABBY_PLAYER_ERR_STATE;
			st[size / 2] ^= 16;
			tried++;
			refused += tabby_player_load_state(f, st, size - 1) == TABBY_PLAYER_ERR_STATE;
			st[8] ^= 1;
			tried++;
			refused += tabby_player_load_state(f, st, size) == TABBY_PLAYER_ERR_STATE;
			st[8] ^= 1;
			bare = song_of(path, 1, &err);
			if (err == TABBY_SONG_OK) {
				q = open_player(&bare, RATE);
				tried++;
				refused += tabby_player_load_state(q, st, size) == TABBY_PLAYER_ERR_STATE;
				tabby_player_destroy(q);
			}
			tabby_song_release(&bare);
			other = song_of(other_path, 0, &err);
			if (err == TABBY_SONG_OK) {
				q = open_player(&other, RATE);
				tried++;
				refused += tabby_player_load_state(q, st, size) == TABBY_PLAYER_ERR_STATE;
				tabby_player_destroy(q);
			}
			tabby_song_release(&other);
			if (tabby_player_load_state(f, st, size) != TABBY_PLAYER_OK || !equal_run(f, whole, point[i].k))
				tried++;
		}
		free(st);
		tabby_player_destroy(b);
		tabby_player_destroy(f);
	}
	tabby_song_counts(song.sequence, &counts);
	printf("%s loops %d noteoffs %d adlib %d points %d exact %d undisturbed %d reload %d rejects %d/%d size %lu-%lu",
		name, loops, offs, counts.adlib, points, exact, undisturbed, reload, refused, tried, (unsigned long)least,
		(unsigned long)largest);
	if (fails[0])
		printf(" FAIL%s", fails);
	printf("\n");
done:
	free(whole);
	free(at);
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 3 && !strcmp(argv[1], "seekdump"))
		return seekdump(argv[2], argc > 3 ? atoi(argv[3]) : 10, argc > 4 ? argv[4] : "seq");
	if (argc >= 5 && !strcmp(argv[1], "statecheck"))
		return statecheck(argv[2], atoi(argv[3]), argv[4]);
	if (argc >= 3 && !strcmp(argv[1], "duration")) {
		const unsigned rate = argc > 3 ? (unsigned)atoi(argv[3]) : RATE;
		struct tabby_song song;
		tabby_player *p;
		int err;

		song = song_of(argv[2], 0, &err);
		if (err != TABBY_SONG_OK) {
			printf("load error %d\n", err);
			return 1;
		}
		p = open_player(&song, rate);
		printf("%.9f\n", (double)tabby_player_duration(p) / rate);
		tabby_player_destroy(p);
		tabby_song_release(&song);
		return 0;
	}
	fprintf(stderr, "usage: it-gates seekdump FILE [SECONDS] [fresh|reverse]\n"
		"       it-gates statecheck FILE SECONDS OTHER\n       it-gates duration FILE [RATE]\n");
	return 2;
}
