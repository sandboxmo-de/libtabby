/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-play: renders a module to a WAV file through tabby/player.h. It
 * takes the command line of the reference renders, so their manifests can
 * be checked unchanged:
 *
 *   tabby-play -o OUT [--seed N] [-l SECONDS] [--module-api]
 *              [--behaviour NAME[:+FLAG...]] [--chunk FRAMES] [-r RATE]
 *              [--float] [--loops N] [--order N] IN
 *
 * The file is imported under the rule set it's played with. NAME is bass20
 * or bass18; each +FLAG adds one of the BASS behavior flags (by name, as in
 * docs/bass-preset.md, or as a number) to the rule set's preset, and -FLAG
 * takes one away. --module-api is accepted and changes nothing. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"
#include "player/bass/bass.h"

static const struct { const char *name; uint32_t bit; } flag_names[] = {
	{ "RAMP", BASS_B_RAMP }, { "RAMPS", BASS_B_RAMPS }, { "NONINTER", BASS_B_NONINTER },
	{ "MMX", BASS_B_MMX }, { "SLIDE_TICK_RAMP", BASS_B_SLIDE_TICK_RAMP },
	{ "FADE_AHEAD", BASS_B_FADE_AHEAD }, { "FLOAT_SIGN", BASS_B_FLOAT_SIGN },
	{ "T20_IGNORED", BASS_B_T20_IGNORED }, { "TEMPO_511", BASS_B_TEMPO_511 },
	{ "RP_REDRAW", BASS_B_RP_REDRAW }, { "GXX_INS_NOTE", BASS_B_GXX_INS_NOTE },
	{ "TAIL_FADE", BASS_B_TAIL_FADE }, { "VORBIS_RNE", BASS_B_VORBIS_RNE },
	{ "GAIN_1X", BASS_B_GAIN_1X }, { "PIECE_1378", BASS_B_PIECE_1378 },
	{ "PITCH_1X", BASS_B_PITCH_1X }, { "VIBRATO_1X", BASS_B_VIBRATO_1X },
	{ "FILTER_1X", BASS_B_FILTER_1X }, { "BXX_LAST", BASS_B_BXX_LAST },
	{ "SURROUND_1X", BASS_B_SURROUND_1X }, { "EFFECTS_1X", BASS_B_EFFECTS_1X },
	{ "S3M_1X", BASS_B_S3M_1X },
};

static int usage(void)
{
	fprintf(stderr, "usage: tabby-play -o OUT [--seed N] [-l SECONDS] [--behaviour NAME[:+FLAG...]]\n"
		"                  [--chunk FRAMES] [-r RATE] [--float] [--loops N] [--order N] IN\n");
	return 2;
}

static int flag_bit(const char *s, size_t n, uint32_t *bit)
{
	size_t i;
	char buf[32];
	char *end;

	if (n == 0 || n >= sizeof(buf))
		return -1;
	memcpy(buf, s, n);
	buf[n] = 0;
	for (i = 0; i < sizeof(flag_names) / sizeof(flag_names[0]); i++) {
		if (!strcmp(buf, flag_names[i].name)) {
			*bit = flag_names[i].bit;
			return 0;
		}
	}
	*bit = (uint32_t)strtoul(buf, &end, 0);
	return *end ? -1 : 0;
}

/* NAME[:+FLAG-FLAG...] */
static int parse_behavior(const char *s, int *ruleset, uint32_t *flags)
{
	const char *colon = strchr(s, ':');
	const size_t n = colon ? (size_t)(colon - s) : strlen(s);

	if (n == 6 && !strncmp(s, "bass20", 6)) {
		*ruleset = TABBY_SONG_RULES_BASS20;
		*flags = BASS_B_PRESET_20;
	} else if (n == 6 && !strncmp(s, "bass18", 6)) {
		*ruleset = TABBY_SONG_RULES_BASS18;
		*flags = BASS_B_PRESET_18;
	} else {
		return -1;
	}
	if (!colon)
		return 0;
	s = colon + 1;
	while (*s) {
		const char sign = *s++;
		size_t k = strcspn(s, "+-");
		uint32_t bit;

		if ((sign != '+' && sign != '-') || flag_bit(s, k, &bit) < 0)
			return -1;
		if (sign == '+')
			*flags |= bit;
		else
			*flags &= ~bit;
		s += k;
	}
	return 0;
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }

static int write_header(FILE *f, unsigned rate, int is_float, uint32_t data_bytes)
{
	unsigned char h[44];
	const unsigned bits = is_float ? 32 : 16;

	memcpy(h, "RIFF", 4);
	put32(h + 4, 36 + data_bytes);
	memcpy(h + 8, "WAVEfmt ", 8);
	put32(h + 16, 16);
	put16(h + 20, is_float ? 3 : 1);
	put16(h + 22, 2);
	put32(h + 24, rate);
	put32(h + 28, rate * 2 * bits / 8);
	put16(h + 32, 2 * bits / 8);
	put16(h + 34, bits);
	memcpy(h + 36, "data", 4);
	put32(h + 40, data_bytes);
	return fwrite(h, 1, sizeof(h), f) == sizeof(h) ? 0 : -1;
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

/* the value of an option written as "--name value" or "--name=value" */
static const char *opt_value(int argc, char **argv, int *i, const char *name)
{
	const size_t n = strlen(name);

	if (!strncmp(argv[*i], name, n)) {
		if (argv[*i][n] == '=')
			return argv[*i] + n + 1;
		if (argv[*i][n] == 0 && *i + 1 < argc)
			return argv[++*i];
	}
	return NULL;
}

int main(int argc, char **argv)
{
	const char *in = NULL, *out = NULL, *v;
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p = NULL;
	int ruleset = TABBY_SONG_RULES_BASS20, is_float = 0, order = 0, loops = -1, i, err;
	uint32_t flags = 0;
	unsigned rate = 44100, chunk = 4096;
	double seconds = -1;
	uint32_t seed = 1;
	uint64_t limit, done = 0;
	void *data, *buf;
	size_t size = 0;
	FILE *f;

	for (i = 1; i < argc; i++) {
		if ((v = opt_value(argc, argv, &i, "-o")) != NULL)
			out = v;
		else if ((v = opt_value(argc, argv, &i, "--seed")) != NULL)
			seed = (uint32_t)strtoul(v, NULL, 0);
		else if ((v = opt_value(argc, argv, &i, "-l")) != NULL)
			seconds = atof(v);
		else if ((v = opt_value(argc, argv, &i, "--behaviour")) != NULL
			 || (v = opt_value(argc, argv, &i, "--behavior")) != NULL) {
			if (parse_behavior(v, &ruleset, &flags) < 0) {
				fprintf(stderr, "tabby-play: bad behavior %s\n", v);
				return 2;
			}
		} else if ((v = opt_value(argc, argv, &i, "--chunk")) != NULL)
			chunk = (unsigned)strtoul(v, NULL, 0);
		else if ((v = opt_value(argc, argv, &i, "-r")) != NULL
			 || (v = opt_value(argc, argv, &i, "--rate")) != NULL)
			rate = (unsigned)strtoul(v, NULL, 0);
		else if ((v = opt_value(argc, argv, &i, "--loops")) != NULL)
			loops = atoi(v);
		else if ((v = opt_value(argc, argv, &i, "--order")) != NULL)
			order = atoi(v);
		else if (!strcmp(argv[i], "--float"))
			is_float = 1;
		else if (!strcmp(argv[i], "--module-api"))
			;
		else if (argv[i][0] == '-' && argv[i][1])
			return usage();
		else
			in = argv[i];
	}
	if (!in || !out || chunk == 0)
		return usage();

	data = read_file(in, &size);
	if (!data) {
		fprintf(stderr, "tabby-play: can't read %s\n", in);
		return 1;
	}
	tabby_song_options_default(&so);
	so.ruleset = ruleset;
	err = tabby_song_import(data, size, &so, &song);
	free(data);
	if (err != TABBY_SONG_OK) {
		fprintf(stderr, "tabby-play: %s: %s\n", in, tabby_song_error_string(err));
		return 1;
	}
	tabby_player_options_default(&po);
	po.ruleset = ruleset;
	po.flags = flags;
	po.rate = rate;
	po.seed = seed;
	po.loops = loops;
	err = tabby_player_create(&p, song.sequence, &po);
	tabby_song_release(&song);
	if (err != TABBY_PLAYER_OK) {
		fprintf(stderr, "tabby-play: %s: player error %d\n", in, err);
		return 1;
	}
	if (order && tabby_player_seek(p, order, 0, TABBY_SEEK_RESET) != TABBY_PLAYER_OK) {
		fprintf(stderr, "tabby-play: %s: order %d isn't in the song\n", in, order);
		tabby_player_destroy(p);
		return 1;
	}

	f = fopen(out, "wb");
	buf = malloc((size_t)chunk * 2 * 4);
	if (!f || !buf || write_header(f, rate, is_float, 0) < 0) {
		fprintf(stderr, "tabby-play: can't write %s\n", out);
		return 1;
	}
	limit = seconds < 0 ? UINT64_MAX : (uint64_t)(seconds * rate);
	while (done < limit) {
		const size_t want = (size_t)(limit - done < chunk ? limit - done : chunk);
		const size_t got = tabby_player_render(p, buf, want, is_float ? TABBY_PLAYER_FLOAT : TABBY_PLAYER_S16);
		if (got && fwrite(buf, (size_t)(is_float ? 8 : 4), got, f) != got) {
			fprintf(stderr, "tabby-play: can't write %s\n", out);
			return 1;
		}
		done += got;
		if (got < want)
			break;
	}
	if (fseek(f, 0, SEEK_SET) != 0 || write_header(f, rate, is_float, (uint32_t)(done * (is_float ? 8 : 4))) < 0
	    || fclose(f) != 0) {
		fprintf(stderr, "tabby-play: can't write %s\n", out);
		return 1;
	}
	free(buf);
	tabby_player_destroy(p);
	return 0;
}
