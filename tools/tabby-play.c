/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-play: renders a module to a WAV file through tabby/player.h. It
 * takes the reference renders' command line (tools/tabby-play-args.c), so
 * their manifests can be checked unchanged. The file is imported under the
 * rule set it's played with.
 *
 * Without --loop the song plays once: no wraps at its end, and the IT rules
 * ignore backward jumps. With --loop it wraps for ever, and -l sets the
 * length. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"
#include "tabby-play-args.h"

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

static int write_header(FILE *f, unsigned rate, int channels, int format, uint32_t data_bytes)
{
	unsigned char h[44];
	const unsigned bits = format == TABBY_PLAYER_S16 ? 16 : 32;
	const unsigned frame = (unsigned)channels * bits / 8;

	memcpy(h, "RIFF", 4);
	put32(h + 4, 36 + data_bytes);
	memcpy(h + 8, "WAVEfmt ", 8);
	put32(h + 16, 16);
	put16(h + 20, format == TABBY_PLAYER_FLOAT ? 3 : 1);
	put16(h + 22, (unsigned)channels);
	put32(h + 24, rate);
	put32(h + 28, rate * frame);
	put16(h + 32, frame);
	put16(h + 34, bits);
	memcpy(h + 36, "data", 4);
	put32(h + 40, data_bytes);
	return fwrite(h, 1, sizeof(h), f) == sizeof(h) ? 0 : -1;
}

/* The allocator behind --arena, --mem-limit and --mem-stats: malloc with a
 * cap on the bytes held at once, and a record of the peak. */
struct budget {
	size_t limit, live, peak;
};

static void *b_alloc(void *user, size_t size)
{
	struct budget *b = user;
	void *p;

	if (b->limit && (size > b->limit || b->live > b->limit - size))
		return NULL;
	p = malloc(size ? size : 1);
	if (p) {
		b->live += size;
		if (b->live > b->peak)
			b->peak = b->live;
	}
	return p;
}

static void b_free(void *user, void *ptr, size_t size)
{
	struct budget *b = user;

	if (ptr) {
		b->live -= size;
		free(ptr);
	}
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

static const char *player_error(int err)
{
	switch (err) {
	case TABBY_PLAYER_ERR_ARGUMENT: return "the player refused an option";
	case TABBY_PLAYER_ERR_NOMEM: return "out of memory";
	case TABBY_PLAYER_ERR_RULESET: return "that rule set isn't in this build";
	case TABBY_PLAYER_ERR_CONTENT: return "the rule set can't play this file";
	case TABBY_PLAYER_ERR_POSITION: return "the position isn't in the song";
	default: return "player error";
	}
}

int main(int argc, char **argv)
{
	struct play_args a;
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song_allocator alloc;
	struct budget budget = { 0, 0, 0 };
	struct tabby_song song;
	tabby_player *p = NULL;
	char err[256];
	int format, sample_bytes, e;
	uint64_t limit, done = 0;
	void *data, *buf;
	size_t size = 0, frame_bytes;
	FILE *f;

	if (play_args_parse(argc, argv, &a, err, sizeof(err)) < 0) {
		fprintf(stderr, "tabby-play: %s\n", err);
		fprintf(stderr, "usage: tabby-play -o OUT [-q] [-r HZ] [-c 1|2] [-l SECONDS] [-s N] [--loop]\n"
			"         [-b 16|32] [--module-api[=ORDER[:ROW]]] [--behaviour NAME[:FLAGS]]\n"
			"         [--chunk FRAMES] [--amplify N] [--poslog N] [-i MODE]\n"
			"         [--arena SIZE] [--mem-limit SIZE] [--mem-stats] IN\n");
		return 2;
	}
	format = play_args_format(&a, err, sizeof(err));
	if (format < 0) {
		fprintf(stderr, "tabby-play: %s\n", err);
		return 2;
	}
	sample_bytes = format == TABBY_PLAYER_S16 ? 2 : 4;
	frame_bytes = (size_t)sample_bytes * (size_t)a.channels;

	budget.limit = a.arena;
	if (a.mem_limit && (!budget.limit || a.mem_limit < budget.limit))
		budget.limit = a.mem_limit;
	alloc.alloc = b_alloc;
	alloc.free = b_free;
	alloc.user = &budget;

	data = read_file(a.in, &size);
	if (!data) {
		fprintf(stderr, "tabby-play: can't read %s\n", a.in);
		return 1;
	}
	tabby_song_options_default(&so);
	so.ruleset = a.ruleset;
	so.allocator = &alloc;
	e = tabby_song_import(data, size, &so, &song);
	free(data);
	if (e != TABBY_SONG_OK) {
		fprintf(stderr, "tabby-play: %s: %s\n", a.in, tabby_song_error_string(e));
		return 1;
	}
	tabby_player_options_default(&po);
	po.ruleset = a.ruleset;
	po.flags = a.flags;
	po.rate = a.rate;
	po.channels = a.channels;
	po.seed = a.seed;
	po.loops = a.loops;
	po.amplify = a.amplify;
	po.interpolation = a.interp;
	po.ignore_backward_jumps = a.ignore_back;
	po.allocator = &alloc;
	e = tabby_player_create(&p, song.sequence, &po);
	tabby_song_release(&song);
	if (e != TABBY_PLAYER_OK) {
		fprintf(stderr, "tabby-play: %s: %s\n", a.in, player_error(e));
		return 1;
	}
	/* the module API's seek: BASS_MusicPlayEx's full reset under the BASS
	 * rules, a play-through under the IT rules */
	if (a.seek && (e = tabby_player_seek(p, a.seek_order, a.seek_row, a.ruleset == TABBY_SONG_RULES_IT
	    ? TABBY_SEEK_PLAYTHROUGH : TABBY_SEEK_RESET)) < 0) {
		fprintf(stderr, "tabby-play: %s: can't seek to %d:%d: %s\n", a.in, a.seek_order, a.seek_row,
			player_error(e));
		tabby_player_destroy(p);
		return 1;
	}

	f = fopen(a.out, "wb");
	buf = malloc((size_t)a.chunk * frame_bytes);
	if (!f || !buf || write_header(f, a.rate, a.channels, format, 0) < 0) {
		fprintf(stderr, "tabby-play: can't write %s\n", a.out);
		return 1;
	}
	limit = a.seconds < 0 ? UINT64_MAX : (uint64_t)(a.seconds * a.rate);
	while (done < limit) {
		size_t want = (size_t)(limit - done < a.chunk ? limit - done : a.chunk), got;

		/* With --poslog the position is printed at every multiple of N
		 * frames, before the read from there, and no read goes past the
		 * next one. */
		if (a.poslog) {
			const uint64_t to_mark = a.poslog - done % a.poslog;
			if (done % a.poslog == 0) {
				struct tabby_player_position pos;
				tabby_player_position(p, &pos);
				printf("poslog %llu %d %d\n", (unsigned long long)done, pos.order, pos.row);
			}
			if (to_mark < want)
				want = (size_t)to_mark;
		}
		if (format == TABBY_PLAYER_S32_ADD)
			memset(buf, 0, want * frame_bytes);
		got = tabby_player_render(p, buf, want, format);
		if (got && fwrite(buf, frame_bytes, got, f) != got) {
			fprintf(stderr, "tabby-play: can't write %s\n", a.out);
			return 1;
		}
		done += got;
		if (got < want)
			break;
	}
	if (done * frame_bytes > 0xFFFFFFFFu - 36) {
		fprintf(stderr, "tabby-play: %s: too long for a WAV file\n", a.out);
		return 1;
	}
	if (fseek(f, 0, SEEK_SET) != 0 || write_header(f, a.rate, a.channels, format, (uint32_t)(done * frame_bytes)) < 0
	    || fclose(f) != 0) {
		fprintf(stderr, "tabby-play: can't write %s\n", a.out);
		return 1;
	}
	free(buf);
	tabby_player_destroy(p);
	if (!a.quiet)
		fprintf(stderr, "tabby-play: %s: %llu frames\n", a.in, (unsigned long long)done);
	if (a.mem_stats)
		fprintf(stderr, "tabby-play: peak memory %lu bytes\n", (unsigned long)budget.peak);
	return 0;
}
