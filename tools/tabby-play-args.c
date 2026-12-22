/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-play's command line. It's the reference renders' command line, so
 * the gate scripts can call tabby-play the way they call the reference
 * program:
 *
 *   -o FILE, -q/--quiet, -r HZ, -c 1|2, -l SECONDS, -s/--seed N, --loop,
 *   -b 8|16|24|32, --module-api[=ORDER[:ROW]], --behaviour NAME[:FLAGS] (a BASS
 *   rule set implies --module-api),
 *   --chunk FRAMES, --amplify N, --poslog N, -i MODE, --arena SIZE,
 *   --mem-limit SIZE, --mem-stats
 *
 * Long options take their value as --opt=value or --opt value, short ones as
 * -o value or -ovalue. */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"
#include "player/bass/bass.h"
#include "tabby-play-args.h"

static const struct { const char *name; uint32_t bit; } flag_names[] = {
	{ "RAMP", BASS_B_RAMP }, { "RAMPS", BASS_B_RAMPS }, { "NONINTER", BASS_B_NONINTER },
	{ "STOPBACK", BASS_B_STOPBACK },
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

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
	return -1;
}

/* A flag term: a hex number (with or without 0x), or a flag's name from
 * docs/bass-preset.md */
static int flag_term(const char *s, size_t n, uint32_t *bits)
{
	char buf[32];
	char *end;
	unsigned long v;
	size_t i;

	if (n == 0 || n >= sizeof(buf))
		return -1;
	memcpy(buf, s, n);
	buf[n] = 0;
	for (i = 0; i < sizeof(flag_names) / sizeof(flag_names[0]); i++) {
		if (!strcmp(buf, flag_names[i].name)) {
			*bits = flag_names[i].bit;
			return 0;
		}
	}
	errno = 0;
	v = strtoul(buf, &end, 16);
	if (*end || errno || v > 0xFFFFFFFFul)
		return -1;
	*bits = (uint32_t)v;
	return 0;
}

/* NAME[:FLAGS][+FLAGS...][-FLAGS...]: FLAGS without a sign replaces the
 * preset's flags, +FLAGS adds to them and -FLAGS takes away */
static int parse_behavior(const char *s, struct play_args *a)
{
	const char *colon = strchr(s, ':');
	const size_t n = colon ? (size_t)(colon - s) : strlen(s);
	uint32_t flags;

	if (n == 6 && !strncmp(s, "schism", 6)) {
		a->ruleset = TABBY_SONG_RULES_IT;
		a->flags = 0;
		return colon ? -1 : 0;
	}
	if (n == 6 && !strncmp(s, "bass20", 6)) {
		a->ruleset = TABBY_SONG_RULES_BASS20;
		flags = BASS_B_PRESET_20;
	} else if (n == 6 && !strncmp(s, "bass18", 6)) {
		a->ruleset = TABBY_SONG_RULES_BASS18;
		flags = BASS_B_PRESET_18;
	} else {
		return -1;
	}
	if (colon) {
		s = colon + 1;
		if (!*s)
			return -1;
		while (*s) {
			const char sign = (*s == '+' || *s == '-') ? *s++ : 0;
			const size_t k = strcspn(s, "+-");
			uint32_t bits;

			if (flag_term(s, k, &bits) < 0)
				return -1;
			if (sign == '+')
				flags |= bits;
			else if (sign == '-')
				flags &= ~bits;
			else
				flags = bits;
			s += k;
		}
	}
	a->flags = flags;
	return 0;
}

/* a decimal count that fits an int, at least lo */
static int parse_int(const char *s, long lo, long hi, long *out)
{
	char *end;
	long v;

	errno = 0;
	v = strtol(s, &end, 10);
	if (end == s || *end || errno || v < lo || v > hi)
		return -1;
	*out = v;
	return 0;
}

/* a byte count with an optional K, M or G suffix (powers of 1024) */
static int parse_size(const char *s, size_t *out)
{
	char *end;
	unsigned long long v;
	unsigned shift = 0;

	errno = 0;
	if (*s == '-')
		return -1;
	v = strtoull(s, &end, 10);
	if (end == s || errno)
		return -1;
	if (*end == 'K' || *end == 'k')
		shift = 10;
	else if (*end == 'M' || *end == 'm')
		shift = 20;
	else if (*end == 'G' || *end == 'g')
		shift = 30;
	if (shift)
		end++;
	if (*end || v > ((unsigned long long)SIZE_MAX >> shift))
		return -1;
	*out = (size_t)(v << shift);
	return 0;
}

/* ORDER[:ROW] */
static int parse_position(const char *s, struct play_args *a)
{
	char buf[32];
	char *colon;
	long o, r = 0;

	if (strlen(s) >= sizeof(buf))
		return -1;
	strcpy(buf, s);
	colon = strchr(buf, ':');
	if (colon) {
		*colon = 0;
		if (parse_int(colon + 1, 0, 0xFFFF, &r) < 0)
			return -1;
	}
	if (parse_int(buf, 0, 0xFFFF, &o) < 0)
		return -1;
	a->seek = 1;
	a->seek_order = (int)o;
	a->seek_row = (int)r;
	return 0;
}

static int is_position(const char *s)
{
	struct play_args t;
	return parse_position(s, &t) == 0;
}

/* The value of a long option, as --name=value or --name value. 1 with *v set
 * when argv[*i] is the option, 0 when it isn't, -1 when its value is
 * missing. */
static int long_value(int argc, char **argv, int *i, const char *name, const char **v)
{
	const size_t n = strlen(name);

	if (strncmp(argv[*i], name, n))
		return 0;
	if (argv[*i][n] == '=') {
		*v = argv[*i] + n + 1;
		return 1;
	}
	if (argv[*i][n])
		return 0;
	if (*i + 1 >= argc)
		return -1;
	*v = argv[++*i];
	return 1;
}

/* The value of a short option, as -x value or -xvalue */
static int short_value(int argc, char **argv, int *i, char name, const char **v)
{
	if (argv[*i][0] != '-' || argv[*i][1] != name)
		return 0;
	if (argv[*i][2]) {
		*v = argv[*i] + 2;
		return 1;
	}
	if (*i + 1 >= argc)
		return -1;
	*v = argv[++*i];
	return 1;
}

static void defaults(struct play_args *a)
{
	memset(a, 0, sizeof(*a));
	a->rate = 44100;
	a->channels = 2;
	a->seconds = -1;
	a->seed = 1;
	a->bits = 16;
	a->ruleset = TABBY_SONG_RULES_IT;
	a->chunk = 16384;
	a->interp = TABBY_INTERP_LINEAR;
	a->amplify = 50;
}

int play_args_parse(int argc, char **argv, struct play_args *a, char *err, size_t errlen)
{
	int i, r;
	const char *v;
	long n;

	defaults(a);
	for (i = 1; i < argc; i++) {
		const char *opt = argv[i];

		if (!strcmp(opt, "-q") || !strcmp(opt, "--quiet")) {
			a->quiet = 1;
			continue;
		}
		if (!strcmp(opt, "--loop")) {
			a->loop = 1;
			continue;
		}
		if (!strcmp(opt, "--mem-stats")) {
			a->mem_stats = 1;
			continue;
		}
		if (!strcmp(opt, "--module-api")) {
			a->module_api = 1;
			/* the space form only when the next word is a position */
			if (i + 1 < argc && is_position(argv[i + 1]))
				parse_position(argv[++i], a);
			continue;
		}
		if (!strncmp(opt, "--module-api=", 13)) {
			a->module_api = 1;
			if (parse_position(opt + 13, a) < 0)
				return fail(err, errlen, "bad position %s: want ORDER or ORDER:ROW", opt + 13);
			continue;
		}

		if ((r = short_value(argc, argv, &i, 'o', &v)) != 0) {
			if (r < 0) goto missing;
			a->out = v;
		} else if ((r = short_value(argc, argv, &i, 'r', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--rate", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 1, 0x7FFFFFFF, &n) < 0)
				return fail(err, errlen, "bad rate %s", v);
			a->rate = (unsigned)n;
		} else if ((r = short_value(argc, argv, &i, 'c', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--channels", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 1, 2, &n) < 0)
				return fail(err, errlen, "bad channel count %s: want 1 or 2", v);
			a->channels = (int)n;
		} else if ((r = short_value(argc, argv, &i, 'l', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--length", &v)) != 0) {
			char *end;
			if (r < 0) goto missing;
			a->seconds = strtod(v, &end);
			if (end == v || *end || !(a->seconds >= 0) || a->seconds > 1e9)
				return fail(err, errlen, "bad length %s", v);
		} else if ((r = short_value(argc, argv, &i, 's', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--seed", &v)) != 0) {
			char *end;
			unsigned long s;
			if (r < 0) goto missing;
			errno = 0;
			s = strtoul(v, &end, 0);
			if (end == v || *end || errno || s > 0xFFFFFFFFul || *v == '-')
				return fail(err, errlen, "bad seed %s", v);
			a->seed = (uint32_t)s;
		} else if ((r = short_value(argc, argv, &i, 'b', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--bits", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 8, 32, &n) < 0 || (n != 8 && n != 16 && n != 24 && n != 32))
				return fail(err, errlen, "bad sample size %s: want 8, 16, 24 or 32", v);
			a->bits = (int)n;
		} else if ((r = short_value(argc, argv, &i, 'i', &v)) != 0
			   || (r = long_value(argc, argv, &i, "--interpolation", &v)) != 0) {
			if (r < 0) goto missing;
			a->interpolation = v;
		} else if ((r = long_value(argc, argv, &i, "--behaviour", &v)) != 0
			   || (r = long_value(argc, argv, &i, "--behavior", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_behavior(v, a) < 0)
				return fail(err, errlen, "bad behavior %s: want schism, bass20 or bass18, "
					"then :FLAGS or :+FLAGS in hex for the BASS ones", v);
		} else if ((r = long_value(argc, argv, &i, "--chunk", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 1, 1 << 24, &n) < 0)
				return fail(err, errlen, "bad chunk %s", v);
			a->chunk = (unsigned)n;
		} else if ((r = long_value(argc, argv, &i, "--amplify", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 0, 100, &n) < 0)
				return fail(err, errlen, "bad amplify level %s: want 0 to 100", v);
			a->amplify = (int)n;
		} else if ((r = long_value(argc, argv, &i, "--poslog", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_int(v, 1, 0x7FFFFFFF, &n) < 0)
				return fail(err, errlen, "bad poslog interval %s", v);
			a->poslog = (unsigned long)n;
		} else if ((r = long_value(argc, argv, &i, "--arena", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_size(v, &a->arena) < 0 || !a->arena)
				return fail(err, errlen, "bad arena size %s", v);
		} else if ((r = long_value(argc, argv, &i, "--mem-limit", &v)) != 0) {
			if (r < 0) goto missing;
			if (parse_size(v, &a->mem_limit) < 0 || !a->mem_limit)
				return fail(err, errlen, "bad memory limit %s", v);
		} else if (opt[0] == '-' && opt[1]) {
			return fail(err, errlen, "unknown option %s", opt);
		} else if (a->in) {
			return fail(err, errlen, "more than one input: %s and %s", a->in, opt);
		} else {
			a->in = opt;
		}
		continue;
	missing:
		return fail(err, errlen, "%s needs a value", opt);
	}
	if (!a->in)
		return fail(err, errlen, "no input file");
	if (!a->out)
		return fail(err, errlen, "no output file (-o)");
	if (a->interpolation && strcmp(a->interpolation, "linear")) {
		static const char *const names[] = { "nearest", "linear", "cubic", "polyphase", "gaussian" };
		int k;

		if (a->ruleset != TABBY_SONG_RULES_IT)
			return fail(err, errlen, "interpolation %s isn't available: the BASS rule sets "
				"interpolate linearly", a->interpolation);
		for (k = 0; k < 5 && strcmp(a->interpolation, names[k]); k++)
			;
		if (k == 5)
			return fail(err, errlen, "no interpolation called %s", a->interpolation);
		a->interp = k;
	}
	/* the BASS presets play only through the module API, so naming one
	 * turns module-API mode on, as in the reference program */
	if (a->ruleset != TABBY_SONG_RULES_IT)
		a->module_api = 1;
	a->loops = a->loop ? -1 : 0;
	a->ignore_back = !a->loop;
	return 0;
}

int play_args_format(const struct play_args *a, char *err, size_t errlen)
{
	switch (a->bits) {
	case 16:
		return TABBY_PLAYER_S16;
	case 32:
		/* in module-API mode 32 bits means float, as the reference does */
		return a->module_api ? TABBY_PLAYER_FLOAT : TABBY_PLAYER_S32;
	default:
		return fail(err, errlen, "%d-bit output isn't supported: use -b 16 or -b 32", a->bits);
	}
}
