/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-play's command line, kept apart from the driver so a test can check
 * the parsing on its own. */

#ifndef TABBY_PLAY_ARGS_H_
#define TABBY_PLAY_ARGS_H_

#include <stddef.h>
#include <stdint.h>

struct play_args {
	const char *in, *out;
	int quiet;
	unsigned rate;             /* -r, 44100 */
	int channels;              /* -c, 2 */
	double seconds;            /* -l; below 0 when not given */
	uint32_t seed;             /* -s, --seed, 1 */
	int loop;                  /* --loop */
	int loops;                 /* -1 with --loop, else 0 */
	int ignore_back;           /* ignore backward jumps: on without --loop */
	int bits;                  /* -b: 8, 16, 24 or 32 */
	int module_api;            /* --module-api */
	int seek;                  /* --module-api=ORDER[:ROW] was given */
	int seek_order, seek_row;
	int ruleset;               /* TABBY_SONG_RULES_*; IT without --behaviour */
	uint32_t flags;            /* BASS behavior flags, 0 for the rule set's preset */
	unsigned chunk;            /* --chunk, 16384 */
	int amplify;               /* --amplify, 50 */
	unsigned long poslog;      /* --poslog, 0 for none */
	const char *interpolation; /* -i, NULL when not given */
	int interp;                /* TABBY_INTERP_* */
	size_t arena;              /* --arena, 0 for none */
	size_t mem_limit;          /* --mem-limit, 0 for none */
	int mem_stats;             /* --mem-stats */
};

/* Fills a from the command line. 0, or -1 with a message in err. */
int play_args_parse(int argc, char **argv, struct play_args *a, char *err, size_t errlen);

/* The output form -b asks for: a TABBY_PLAYER_* format, or -1 with a
 * message in err when the player can't write it. */
int play_args_format(const struct play_args *a, char *err, size_t errlen);

#endif
