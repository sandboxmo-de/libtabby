/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-play's command line: the calls the gate scripts make, both value
 * forms of every option, the defaults, and the errors. */

#include <stdio.h>
#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"
#include "player/bass/bass.h"
#include "tabby-play-args.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

/* parses a command line given as one string of words */
static int parse(const char *line, struct play_args *a, char *err)
{
	static char words[1024];
	char *argv[64];
	int argc = 0;
	char *w;

	snprintf(words, sizeof(words), "tabby-play %s", line);
	for (w = strtok(words, " "); w && argc < 63; w = strtok(NULL, " "))
		argv[argc++] = w;
	argv[argc] = NULL;
	return play_args_parse(argc, argv, a, err, 256);
}

static int format_of(const char *line)
{
	struct play_args a;
	char err[256];

	if (parse(line, &a, err) < 0)
		return -2;
	return play_args_format(&a, err, sizeof(err));
}

int main(void)
{
	struct play_args a;
	char err[256];

	/* defaults */
	CHECK(parse("-o out.wav in.it", &a, err) == 0);
	CHECK(!strcmp(a.in, "in.it") && !strcmp(a.out, "out.wav"));
	CHECK(a.rate == 44100 && a.channels == 2 && a.seconds < 0 && a.seed == 1);
	CHECK(a.bits == 16 && a.chunk == 16384 && a.amplify == 50 && a.poslog == 0);
	CHECK(!a.loop && a.loops == 0 && a.ignore_back == 1);
	CHECK(!a.module_api && !a.seek && !a.quiet && !a.mem_stats && !a.arena && !a.mem_limit);
	CHECK(a.ruleset == TABBY_SONG_RULES_IT && a.flags == 0);

	/* the corpus call */
	CHECK(parse("-o OUT --seed 1 -l 60 --module-api --behaviour bass20 IN", &a, err) == 0);
	CHECK(!strcmp(a.in, "IN") && !strcmp(a.out, "OUT"));
	CHECK(a.seed == 1 && a.seconds == 60 && a.module_api && !a.seek);
	CHECK(a.ruleset == TABBY_SONG_RULES_BASS20 && a.flags == BASS_B_PRESET_20);

	/* the suite call, with every option in its = form */
	CHECK(parse("-q -o OUT.wav -r 44100 --behaviour=bass20:0x10001 --chunk=4096 -l 12.5 -b 32 "
		"--amplify=70 --loop --module-api=3:16 --poslog=512 MOD", &a, err) == 0);
	CHECK(a.quiet && a.rate == 44100 && a.chunk == 4096 && a.seconds == 12.5 && a.bits == 32);
	CHECK(a.ruleset == TABBY_SONG_RULES_BASS20 && a.flags == 0x10001);
	CHECK(a.amplify == 70 && a.loop && a.loops == -1 && a.ignore_back == 0);
	CHECK(a.module_api && a.seek && a.seek_order == 3 && a.seek_row == 16 && a.poslog == 512);
	CHECK(!strcmp(a.in, "MOD"));

	/* and in the space form */
	CHECK(parse("--quiet -o OUT.wav -r 22050 --behaviour bass18:+400000 --chunk 1000 -l 2 "
		"--amplify 0 --module-api 7 --poslog 100 --seed 9 MOD", &a, err) == 0);
	CHECK(a.quiet && a.rate == 22050 && a.chunk == 1000 && a.seconds == 2 && a.amplify == 0);
	CHECK(a.ruleset == TABBY_SONG_RULES_BASS18 && a.flags == (BASS_B_PRESET_18 | 0x400000));
	CHECK(a.module_api && a.seek && a.seek_order == 7 && a.seek_row == 0 && a.poslog == 100);
	CHECK(a.seed == 9 && !a.loop && a.loops == 0 && a.ignore_back == 1 && !strcmp(a.in, "MOD"));

	/* the reference suites' call: no --module-api, which the BASS rule set
	 * implies, so -b 32 is float; no --seed, so the seed is 1 */
	CHECK(parse("-q -o OUT.wav -r 44100 --behaviour=bass20:0x2F01 --chunk=4096 -l 12.5 -b 32 "
		"--amplify=60 --loop MOD", &a, err) == 0);
	CHECK(a.module_api && !a.seek && a.seed == 1 && a.flags == 0x2F01 && a.loops == -1);
	CHECK(play_args_format(&a, err, sizeof(err)) == TABBY_PLAYER_FLOAT);
	CHECK(parse("-q -o OUT.wav -r 44100 --behaviour bass18:0x80 --chunk 4096 -l 3 -b 32 "
		"--module-api=2:8 --poslog=1024 MOD", &a, err) == 0);
	CHECK(a.module_api && a.seek && a.seek_order == 2 && a.seek_row == 8);
	CHECK(play_args_format(&a, err, sizeof(err)) == TABBY_PLAYER_FLOAT);
	CHECK(format_of("-o O -b 32 --behaviour bass20 I") == TABBY_PLAYER_FLOAT);
	CHECK(format_of("-o O -b 32 --behaviour schism I") == TABBY_PLAYER_S32);
	CHECK(parse("-o O --behaviour schism I", &a, err) == 0 && !a.module_api);
	CHECK(parse("-o O --behaviour=bass20:+STOPBACK I", &a, err) == 0
		&& a.flags == (BASS_B_PRESET_20 | BASS_B_STOPBACK));

	/* the other example call */
	CHECK(parse("-q -o OUT -r 44100 -b 16 -c 2 -l 25 --loop --seed 1 --module-api=3 --behaviour=bass20 "
		"--chunk=4096 MODULE", &a, err) == 0);
	CHECK(a.bits == 16 && a.channels == 2 && a.seconds == 25 && a.loops == -1 && a.seek_order == 3);
	CHECK(a.chunk == 4096 && !strcmp(a.in, "MODULE"));

	/* short options with attached values, and -s */
	CHECK(parse("-oOUT -r48000 -c1 -l0.5 -s 3 -i linear IN", &a, err) == 0);
	CHECK(!strcmp(a.out, "OUT") && a.rate == 48000 && a.channels == 1 && a.seconds == 0.5 && a.seed == 3);
	CHECK(!strcmp(a.interpolation, "linear"));

	/* flags: hex replaces the preset, +hex adds, names work too */
	CHECK(parse("-o O --behaviour bass20:1 I", &a, err) == 0 && a.flags == 1);
	CHECK(parse("-o O --behaviour bass20:+RAMPS I", &a, err) == 0 && a.flags == (BASS_B_PRESET_20 | BASS_B_RAMPS));
	CHECK(parse("-o O --behaviour bass20:-RAMP I", &a, err) == 0 && a.flags == (BASS_B_PRESET_20 & ~BASS_B_RAMP));
	CHECK(parse("-o O --behavior bass18 I", &a, err) == 0 && a.flags == BASS_B_PRESET_18);
	CHECK(parse("-o O --behaviour schism I", &a, err) == 0 && a.ruleset == TABBY_SONG_RULES_IT);
	CHECK(parse("-o O --behaviour bass21 I", &a, err) < 0);
	CHECK(parse("-o O --behaviour bass20: I", &a, err) < 0);
	CHECK(parse("-o O --behaviour bass20:+xyz I", &a, err) < 0);
	CHECK(parse("-o O --behaviour schism:1 I", &a, err) < 0);

	/* memory options */
	CHECK(parse("-o O --arena 256M --mem-limit=1G --mem-stats I", &a, err) == 0);
	CHECK(a.arena == (size_t)256 << 20 && a.mem_limit == (size_t)1 << 30 && a.mem_stats);
	CHECK(parse("-o O --arena=4096 I", &a, err) == 0 && a.arena == 4096);
	CHECK(parse("-o O --arena 12X I", &a, err) < 0);
	CHECK(parse("-o O --mem-limit 0 I", &a, err) < 0);

	/* output forms: 32 bits is float in module-API mode */
	CHECK(format_of("-o O I") == TABBY_PLAYER_S16);
	CHECK(format_of("-o O -b 32 --module-api I") == TABBY_PLAYER_FLOAT);
	CHECK(format_of("-o O -b 32 I") == TABBY_PLAYER_S32);
	CHECK(format_of("-o O -b 8 I") == -1);
	CHECK(format_of("-o O -b 24 I") == -1);
	CHECK(parse("-o O -b 12 I", &a, err) < 0);

	/* errors */
	CHECK(parse("-o O", &a, err) < 0);
	CHECK(parse("in.it", &a, err) < 0);
	CHECK(parse("-o O A B", &a, err) < 0);
	CHECK(parse("-o O --frobnicate I", &a, err) < 0);
	CHECK(parse("-o O -c 3 I", &a, err) < 0);
	CHECK(parse("-o O --amplify 101 I", &a, err) < 0);
	CHECK(parse("-o O --amplify -1 I", &a, err) < 0);
	CHECK(parse("-o O --chunk 0 I", &a, err) < 0);
	CHECK(parse("-o O --poslog 0 I", &a, err) < 0);
	CHECK(parse("-o O -l abc I", &a, err) < 0);
	CHECK(parse("-o O -l -1 I", &a, err) < 0);
	CHECK(parse("-o O --seed x I", &a, err) < 0);
	CHECK(parse("-o O --module-api=x I", &a, err) < 0);
	CHECK(parse("-o O --module-api=1:x I", &a, err) < 0);
	CHECK(parse("-o O --behaviour bass20 -i cubic I", &a, err) < 0 && strstr(err, "cubic"));
	CHECK(parse("-o O -i cubic I", &a, err) == 0 && a.interp == TABBY_INTERP_CUBIC);
	CHECK(parse("-o O -i gaussian I", &a, err) == 0 && a.interp == TABBY_INTERP_GAUSSIAN);
	CHECK(parse("-o O -i sinc I", &a, err) < 0 && strstr(err, "sinc"));
	CHECK(parse("-o O I --chunk", &a, err) < 0 && strstr(err, "needs a value"));
	CHECK(parse("-o", &a, err) < 0);

	if (failures) {
		fprintf(stderr, "FAIL play-args: %d checks\n", failures);
		return 1;
	}
	printf("ok   tabby-play command line\n");
	return 0;
}
