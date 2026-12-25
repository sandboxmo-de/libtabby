/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Unit cases for the effects pool (include/tabby/sfx.h).
 *
 *   sfx-test [case...]
 *
 * With no arguments every case runs; otherwise only the named ones. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/sfx.h"
#include "sfx/sfx-internal.h"
#include "sfx/sfx-tables.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define TSX_MIN(a, b) ((a) < (b) ? (a) : (b))

typedef enum { TSX_PASS, TSX_FAIL } testresult_t;

/* Every check ends the case on failure, saying where. */
#define ASSERT(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return TSX_FAIL; \
		} \
	} while (0)
#define REQUIRE(cond) ASSERT(cond)
#define ASSERT_PRINTF(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s: ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			return TSX_FAIL; \
		} \
	} while (0)
#define RETURN_PASS return TSX_PASS

#define RATE 44100

static uint32_t rng_state;

static uint32_t rng(void)
{
	/* xorshift32 */
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static tabby_sfx *make_pool(uint32_t rate, uint32_t sounds, uint32_t voices, int interp)
{
	struct tabby_sfx_options opt;
	tabby_sfx *s;

	tabby_sfx_options_default(&opt);
	opt.rate = rate;
	opt.max_sounds = sounds;
	opt.max_voices = voices;
	opt.interpolation = interp;
	return (tabby_sfx_create(&s, &opt) == TABBY_SFX_OK) ? s : NULL;
}

/* the mixing rule from docs/sfx-api.md, written out the long way */
static int32_t expect(int32_t a, int32_t b, uint32_t frac16, uint32_t gain)
{
	int64_t x = (int64_t)a * 65536 + (int64_t)(b - a) * frac16;
	int64_t y = x * gain + (INT64_C(1) << 45);

	/* floor division by 2^46 without relying on >> of a negative number */
	return (int32_t)(y >= 0 ? y / (INT64_C(1) << 46) : -((-y + (INT64_C(1) << 46) - 1) / (INT64_C(1) << 46)));
}

static uint32_t gain_of(int32_t attenuation)
{
	return attenuation >= 10000 ? 0 : tabby_sfx_gain_table[attenuation];
}

/* ------------------------------------------------------------------------ */

static testresult_t test_tabby_sfx_options(void)
{
	struct tabby_sfx_options opt;
	tabby_sfx *s = (tabby_sfx *)&opt;

	ASSERT(tabby_sfx_create(NULL, NULL) == TABBY_SFX_ERR_ARGUMENT);

	ASSERT(tabby_sfx_create(&s, NULL) == TABBY_SFX_OK);
	ASSERT(s != NULL);
	ASSERT(tabby_sfx_rate(s) == 44100);
	ASSERT(tabby_sfx_voices_playing(s) == 0);
	tabby_sfx_destroy(s);
	tabby_sfx_destroy(NULL);
	ASSERT(tabby_sfx_rate(NULL) == 0);

#define BAD_OPTION(field, value) \
	do { \
		tabby_sfx_options_default(&opt); \
		opt.field = value; \
		s = (tabby_sfx *)&opt; \
		ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_ERR_ARGUMENT); \
		ASSERT(s == NULL); \
	} while (0)

	BAD_OPTION(size, 0);
	BAD_OPTION(rate, 3999);
	BAD_OPTION(rate, 192001);
	BAD_OPTION(max_sounds, 0);
	BAD_OPTION(max_sounds, 65536);
	BAD_OPTION(max_voices, 0);
	BAD_OPTION(max_voices, 65536);
	BAD_OPTION(behaviour, 1);
	BAD_OPTION(interpolation, 2);
	BAD_OPTION(interpolation, -1);
#undef BAD_OPTION

	/* the rates the consumer uses */
	tabby_sfx_options_default(&opt);
	opt.rate = 22050;
	ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_rate(s) == 22050);
	tabby_sfx_destroy(s);
	opt.rate = 48000;
	ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_rate(s) == 48000);
	tabby_sfx_destroy(s);

	/* an older, shorter struct: what's past its size keeps the default */
	tabby_sfx_options_default(&opt);
	opt.size = offsetof(struct tabby_sfx_options, behaviour);
	opt.rate = 22050;
	opt.behaviour = 99;
	opt.interpolation = 99;
	ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_rate(s) == 22050);
	tabby_sfx_destroy(s);

	/* the biggest pool */
	tabby_sfx_options_default(&opt);
	opt.max_sounds = TABBY_SFX_MAX_SLOTS;
	opt.max_voices = TABBY_SFX_MAX_SLOTS;
	ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_OK);
	tabby_sfx_destroy(s);

	ASSERT(strcmp(tabby_sfx_error_string(TABBY_SFX_OK), "no error") == 0);
	ASSERT(strcmp(tabby_sfx_error_string(TABBY_SFX_ERR_ARGUMENT), "unknown error") != 0);
	ASSERT(strcmp(tabby_sfx_error_string(TABBY_SFX_ERR_NOMEM), "unknown error") != 0);
	ASSERT(strcmp(tabby_sfx_error_string(TABBY_SFX_ERR_ID), "unknown error") != 0);
	ASSERT(strcmp(tabby_sfx_error_string(TABBY_SFX_ERR_FULL), "unknown error") != 0);
	ASSERT(strcmp(tabby_sfx_error_string(-99), "unknown error") == 0);

	RETURN_PASS;
}

static testresult_t test_tabby_sfx_sound_errors(void)
{
	static int16_t pcm[16 + 1];
	tabby_sfx_sound_id id = 12345, ids[4];
	tabby_sfx *s = make_pool(RATE, 4, 4, TABBY_SFX_INTERP_LINEAR);
	int i;

	REQUIRE(s);

	ASSERT(tabby_sfx_sound_from_pcm(NULL, pcm, 16, 16, 1, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(id == TABBY_SFX_ID_NONE);
	ASSERT(tabby_sfx_sound_from_pcm(s, NULL, 16, 16, 1, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, RATE, 1, NULL) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 0, 16, 1, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, UINT32_C(0x80000000), 16, 1, RATE, 0, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 12, 1, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 0, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 3, RATE, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, 99, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, 200001, 1, &id) == TABBY_SFX_ERR_ARGUMENT);
	/* a 16-bit buffer kept by reference has to be aligned; a copy doesn't */
	ASSERT(tabby_sfx_sound_from_pcm(s, (const char *)pcm + 1, 16, 16, 1, RATE, 0, &id) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_sound_from_pcm(s, (const char *)pcm + 1, 16, 16, 1, RATE, 1, &id) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_free(s, id) == TABBY_SFX_OK);
	/* the rate limits themselves are fine */
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 8, 2, 100, 0, &id) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_free(s, id) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 8, 2, 200000, 0, &id) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_free(s, id) == TABBY_SFX_OK);

	/* fill it */
	for (i = 0; i < 4; i++)
		ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, RATE, 0, &ids[i]) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, RATE, 0, &id) == TABBY_SFX_ERR_FULL);
	ASSERT(id == TABBY_SFX_ID_NONE);
	for (i = 0; i < 4; i++)
		ASSERT(ids[i] != TABBY_SFX_ID_NONE);
	ASSERT(ids[0] != ids[1] && ids[1] != ids[2] && ids[2] != ids[3]);

	/* freeing twice, and IDs that were never made */
	ASSERT(tabby_sfx_sound_free(s, ids[2]) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_free(s, ids[2]) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(s, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(s, 5) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(s, 0xffffffffu) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(NULL, ids[0]) == TABBY_SFX_ERR_ARGUMENT);

	/* the slot comes back with a new ID, and the old one stays dead */
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, RATE, 0, &id) == TABBY_SFX_OK);
	ASSERT(id != ids[2]);
	ASSERT((id & 0xffff) == (ids[2] & 0xffff));
	ASSERT(tabby_sfx_sound_free(s, ids[2]) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(s, id) == TABBY_SFX_OK);

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

static testresult_t test_tabby_sfx_voice_errors(void)
{
	static int16_t pcm[16];
	static int32_t acc[64 * 2];
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v[3], w = 777, dead;
	uint32_t frame;
	tabby_sfx *s = make_pool(RATE, 2, 2, TABBY_SFX_INTERP_LINEAR);
	int i;

	REQUIRE(s);
	for (i = 0; i < 16; i++)
		pcm[i] = (int16_t)(1000 * (i + 1));
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 16, 16, 1, RATE, 0, &snd) == TABBY_SFX_OK);

	ASSERT(tabby_sfx_voice_create(NULL, snd, &w) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_create(s, snd, NULL) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_create(s, 0, &w) == TABBY_SFX_ERR_ID);
	ASSERT(w == TABBY_SFX_ID_NONE);
	ASSERT(tabby_sfx_voice_create(s, snd + 0x10000, &w) == TABBY_SFX_ERR_ID);

	ASSERT(tabby_sfx_voice_create(s, snd, &v[0]) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_create(s, snd, &v[1]) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_create(s, snd, &v[2]) == TABBY_SFX_ERR_FULL);
	ASSERT(v[2] == TABBY_SFX_ID_NONE);

	/* a new voice: stopped at frame 0 */
	frame = 99;
	ASSERT(tabby_sfx_voice_status(s, v[0], &frame) == 0);
	ASSERT(frame == 0);
	ASSERT(tabby_sfx_voice_status(s, v[0], NULL) == 0);

	/* out of range: an error, and nothing changes */
	ASSERT(tabby_sfx_voice_set_volume(s, v[0], 1) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_volume(s, v[0], -10001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_pan(s, v[0], 10001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_pan(s, v[0], -10001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_frequency(s, v[0], 99) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_frequency(s, v[0], 200001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_position(s, v[0], 16) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_set_position(s, v[0], 0xffffffffu) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_play(s, v[0], 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 4) == TABBY_SFX_OK);
	for (i = 0; i < 4; i++)
		ASSERT(acc[2 * i] == pcm[i] && acc[2 * i + 1] == pcm[i]);
	ASSERT(tabby_sfx_voice_stop(s, v[0]) == TABBY_SFX_OK);

	/* the limits are allowed */
	ASSERT(tabby_sfx_voice_set_volume(s, v[1], TABBY_SFX_VOLUME_MIN) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_volume(s, v[1], TABBY_SFX_VOLUME_MAX) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_pan(s, v[1], TABBY_SFX_PAN_LEFT) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_pan(s, v[1], TABBY_SFX_PAN_RIGHT) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_frequency(s, v[1], TABBY_SFX_FREQUENCY_MIN) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_frequency(s, v[1], TABBY_SFX_FREQUENCY_MAX) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_frequency(s, v[1], TABBY_SFX_FREQUENCY_ORIGINAL) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_position(s, v[1], 15) == TABBY_SFX_OK);

	/* every call on a freed voice is an error and does nothing */
	dead = v[1];
	ASSERT(tabby_sfx_voice_play(s, dead, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voices_playing(s) == 1);
	ASSERT(tabby_sfx_voice_free(s, dead) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voices_playing(s) == 0);
	ASSERT(tabby_sfx_voice_free(s, dead) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_set_volume(s, dead, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_set_pan(s, dead, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_set_frequency(s, dead, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_set_position(s, dead, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_play(s, dead, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_stop(s, dead) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_status(s, dead, &frame) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voices_playing(s) == 0);

	/* and on IDs that were never made, and without a pool */
	ASSERT(tabby_sfx_voice_play(s, 0, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_play(s, 3, 0) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_status(s, 0xffffffffu, NULL) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_play(NULL, v[0], 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_free(NULL, v[0]) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_voice_status(NULL, v[0], NULL) == TABBY_SFX_ERR_ARGUMENT);

	/* the slot comes back under a new ID */
	ASSERT(tabby_sfx_voice_create(s, snd, &w) == TABBY_SFX_OK);
	ASSERT(w != dead && (w & 0xffff) == (dead & 0xffff));
	ASSERT(tabby_sfx_voice_status(s, dead, NULL) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_voice_status(s, w, &frame) == 0 && frame == 0);

	/* mixing */
	ASSERT(tabby_sfx_mix_s32(NULL, acc, 4) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_s32(s, NULL, 4) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_s32(s, NULL, 0) == TABBY_SFX_OK);

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* The gain table against 2^30 * 10^(-a / 2000): every entry has to be the
 * nearest integer, as far as double precision can tell, and they fall
 * strictly. */
static testresult_t test_tabby_sfx_gain_table(void)
{
	int a;

	ASSERT(TABBY_SFX_GAIN_SHIFT == 30);
	ASSERT(TABBY_SFX_GAIN_ENTRIES == 10000);
	ASSERT(tabby_sfx_gain_table[0] == (UINT32_C(1) << 30));
	for (a = 0; a < TABBY_SFX_GAIN_ENTRIES; a++) {
		double exact = ldexp(pow(10.0, -a / 2000.0), 30);
		double err = fabs((double)tabby_sfx_gain_table[a] - exact);

		ASSERT_PRINTF(err <= 0.5 + 1e-6, "entry %d is %lu, against %.6f", a,
			(unsigned long)tabby_sfx_gain_table[a], exact);
		if (a)
			ASSERT(tabby_sfx_gain_table[a] < tabby_sfx_gain_table[a - 1]);
	}
	/* -6.02 dB is about half, -20 dB a tenth */
	ASSERT(tabby_sfx_gain_table[602] == 536907994u);
	ASSERT(tabby_sfx_gain_table[2000] == 107374182u);
	RETURN_PASS;
}

/* Volume and pan: the pan's attenuation goes on the far side and adds to the
 * volume's, through one lookup; -10000 or more is silence. */
static testresult_t test_tabby_sfx_volume_pan(void)
{
	static const struct { int32_t volume, pan; } cases[] = {
		{ 0, 0 }, { -600, 0 }, { -600, 2000 }, { -600, -2000 }, { 0, 10000 }, { 0, -10000 },
		{ -1, 1 }, { -5000, 4999 }, { -5000, 5000 }, { -5000, -6000 }, { -10000, 0 },
		{ -9999, 0 }, { -9999, 1 }, { -1234, 567 },
	};
	static int16_t pcm[64];
	static int32_t acc[64 * 2];
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v;
	tabby_sfx *s = make_pool(RATE, 1, 1, TABBY_SFX_INTERP_LINEAR);
	size_t c;
	int i;

	REQUIRE(s);
	rng_state = 12345;
	for (i = 0; i < 64; i++)
		pcm[i] = (int16_t)rng();
	pcm[0] = 32767;
	pcm[1] = -32768;
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 64, 16, 1, RATE, 0, &snd) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);

	for (c = 0; c < ARRAY_SIZE(cases); c++) {
		int32_t vol = cases[c].volume, pan = cases[c].pan;
		uint32_t gl = gain_of(-vol + (pan > 0 ? pan : 0));
		uint32_t gr = gain_of(-vol + (pan < 0 ? -pan : 0));

		ASSERT(tabby_sfx_voice_set_volume(s, v, vol) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_pan(s, v, pan) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_position(s, v, 0) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 64) == TABBY_SFX_OK);
		for (i = 0; i < 64; i++) {
			double want_l = pcm[i] * pow(10.0, (vol - (pan > 0 ? pan : 0)) / 2000.0);
			double want_r = pcm[i] * pow(10.0, (vol - (pan < 0 ? -pan : 0)) / 2000.0);

			ASSERT_PRINTF(acc[2 * i] == expect(pcm[i], pcm[i], 0, gl), "case %d frame %d", (int)c, i);
			ASSERT_PRINTF(acc[2 * i + 1] == expect(pcm[i], pcm[i], 0, gr), "case %d frame %d", (int)c, i);
			/* and within rounding of the formula itself */
			if (gl)
				ASSERT(fabs(acc[2 * i] - want_l) <= 0.5 + 1e-3);
			else
				ASSERT(acc[2 * i] == 0);
			if (gr)
				ASSERT(fabs(acc[2 * i + 1] - want_r) <= 0.5 + 1e-3);
			else
				ASSERT(acc[2 * i + 1] == 0);
		}
	}

	/* full volume, centred, at the output rate: the samples themselves */
	ASSERT(tabby_sfx_voice_set_volume(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_pan(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_position(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 64) == TABBY_SFX_OK);
	for (i = 0; i < 64; i++)
		ASSERT(acc[2 * i] == pcm[i] && acc[2 * i + 1] == pcm[i]);

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* 8 and 16 bits, mono and stereo, at half speed so every other output frame
 * sits halfway between two of the sound's */
static testresult_t test_tabby_sfx_formats(void)
{
	static const uint8_t u8m[4] = { 128, 255, 0, 64 };
	static const uint8_t u8s[8] = { 128, 0, 255, 128, 0, 200, 64, 32 };
	static const int16_t s16m[4] = { 0, 32767, -32768, 1001 };
	static const int16_t s16s[8] = { 0, -32768, 32767, 0, -32768, 20000, 101, -3 };
	static int32_t acc[16 * 2];
	const void *data[4] = { u8m, u8s, s16m, s16s };
	const int bits[4] = { 8, 8, 16, 16 }, channels[4] = { 1, 2, 1, 2 };
	tabby_sfx *s = make_pool(RATE, 4, 4, TABBY_SFX_INTERP_LINEAR);
	int f, i, c;

	REQUIRE(s);
	for (f = 0; f < 4; f++) {
		tabby_sfx_sound_id snd;
		tabby_sfx_voice_id v;

		ASSERT(tabby_sfx_sound_from_pcm(s, data[f], 4, bits[f], channels[f], RATE / 2, 1, &snd) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 16) == TABBY_SFX_OK);

		/* 8 frames from 4, then nothing */
		for (i = 0; i < 8; i++) {
			for (c = 0; c < 2; c++) {
				int ch = (channels[f] == 2) ? c : 0;
				int i0 = i / 2, i1 = (i / 2 + 1 < 4) ? i / 2 + 1 : 3;
				int32_t a, b;

				if (bits[f] == 8) {
					a = ((int32_t)((const uint8_t *)data[f])[i0 * channels[f] + ch] - 128) * 256;
					b = ((int32_t)((const uint8_t *)data[f])[i1 * channels[f] + ch] - 128) * 256;
				} else {
					a = ((const int16_t *)data[f])[i0 * channels[f] + ch];
					b = ((const int16_t *)data[f])[i1 * channels[f] + ch];
				}
				ASSERT_PRINTF(acc[2 * i + c] == expect(a, b, (i & 1) ? 32768 : 0, 1u << 30),
					"format %d frame %d side %d: %ld", f, i, c, (long)acc[2 * i + c]);
				if (!(i & 1))
					ASSERT(acc[2 * i + c] == a);
			}
		}
		for (i = 8; i < 16; i++)
			ASSERT(acc[2 * i] == 0 && acc[2 * i + 1] == 0);
		ASSERT(tabby_sfx_voice_status(s, v, NULL) == 0);
	}

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

static testresult_t test_tabby_sfx_nearest(void)
{
	static const int16_t pcm[3] = { 100, 200, 300 };
	static int32_t acc[8 * 2];
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v;
	tabby_sfx *s = make_pool(RATE, 1, 1, TABBY_SFX_INTERP_NEAREST);
	int i;

	REQUIRE(s);
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 3, 16, 1, RATE / 2, 0, &snd) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc, 8) == TABBY_SFX_OK);
	for (i = 0; i < 8; i++)
		ASSERT(acc[2 * i] == pcm[(i / 2) % 3] && acc[2 * i + 1] == pcm[(i / 2) % 3]);
	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* Status is exact to the frame wherever the blocks split, and stop, play
 * and set_position between two parts of a block act from the next frame. */
static testresult_t test_tabby_sfx_status_timing(void)
{
	static int16_t pcm[100];
	static int32_t acc[256 * 2];
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v;
	uint32_t frame;
	tabby_sfx *s = make_pool(RATE, 1, 1, TABBY_SFX_INTERP_LINEAR);
	int i;

	REQUIRE(s);
	for (i = 0; i < 100; i++)
		pcm[i] = (int16_t)(i + 1);
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 100, 16, 1, RATE, 0, &snd) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);

	/* run out exactly at the end of a block */
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 37) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 37);
	ASSERT(tabby_sfx_mix_s32(s, acc + 37 * 2, 63) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 100);
	ASSERT(tabby_sfx_voices_playing(s) == 0);
	for (i = 0; i < 100; i++)
		ASSERT(acc[2 * i] == i + 1);

	/* stays stopped at the end */
	ASSERT(tabby_sfx_mix_s32(s, acc, 10) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 100);

	/* run out part way through a block: the rest of it is untouched */
	ASSERT(tabby_sfx_voice_set_position(s, v, 90) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 90);
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 20) == TABBY_SFX_OK);
	for (i = 0; i < 10; i++)
		ASSERT(acc[2 * i] == 91 + i);
	for (i = 10; i < 20; i++)
		ASSERT(acc[2 * i] == 0 && acc[2 * i + 1] == 0);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 100);

	/* play after running out starts from the top */
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 0);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 10) == TABBY_SFX_OK);
	ASSERT(acc[0] == 1 && acc[18] == 10);

	/* stop between two parts of a block, then play: it carries on */
	ASSERT(tabby_sfx_voice_stop(s, v) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 10);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 5) == TABBY_SFX_OK);
	for (i = 0; i < 5; i++)
		ASSERT(acc[2 * i] == 0);
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc + 5 * 2, 5) == TABBY_SFX_OK);
	for (i = 0; i < 5; i++)
		ASSERT(acc[2 * (5 + i)] == 11 + i);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 15);

	/* set_position on a playing voice */
	ASSERT(tabby_sfx_voice_set_position(s, v, 50) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 3) == TABBY_SFX_OK);
	ASSERT(acc[0] == 51 && acc[2] == 52 && acc[4] == 53);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 53);

	/* looping: status shows it, and the frame wraps */
	ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == (TABBY_SFX_STATUS_PLAYING | TABBY_SFX_STATUS_LOOPING));
	ASSERT(tabby_sfx_mix_s32(s, acc, 147) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == (TABBY_SFX_STATUS_PLAYING | TABBY_SFX_STATUS_LOOPING));
	ASSERT(frame == 0);
	/* and turning the loop off on a playing voice lets it run out */
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc, 99) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 99);
	ASSERT(tabby_sfx_mix_s32(s, acc, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 100);

	/* at a fractional step the status frame is the whole part */
	ASSERT(tabby_sfx_voice_set_frequency(s, v, RATE / 4) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_position(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc, 7) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 1);
	ASSERT(tabby_sfx_mix_s32(s, acc, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 2);
	/* 400 output frames play 100 sound frames; it stops on the 400th */
	ASSERT(tabby_sfx_mix_s32(s, acc, 256) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc, 135) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == TABBY_SFX_STATUS_PLAYING && frame == 99);
	ASSERT(tabby_sfx_mix_s32(s, acc, 1) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, v, &frame) == 0 && frame == 100);

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* The seam of a looping sound: past the last frame the interpolation reads
 * frame 0, at any rate. A sound that isn't looping holds its last frame. */
static testresult_t test_tabby_sfx_loop_seam(void)
{
	static const int16_t pcm[5] = { 10000, 2000, 3000, 4000, 0 };
	static int32_t acc[4096 * 2];
	static const uint32_t freqs[] = { 22050, 31337, 44100, 48000, 96000, 199999 };
	static const uint32_t rates[] = { 22050, 44100, 48000 };
	size_t r, q;
	int i;

	for (r = 0; r < ARRAY_SIZE(rates); r++) {
		for (q = 0; q < ARRAY_SIZE(freqs); q++) {
			tabby_sfx *s = make_pool(rates[r], 1, 1, TABBY_SFX_INTERP_LINEAR);
			tabby_sfx_sound_id snd;
			tabby_sfx_voice_id v;
			uint64_t step = (((uint64_t)freqs[q] << 32) + rates[r] / 2) / rates[r];
			uint64_t pos = 0, end = (uint64_t)5 << 32;
			uint32_t frame;

			REQUIRE(s);
			REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 5, 16, 1, 44100, 0, &snd) == TABBY_SFX_OK);
			REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_frequency(s, v, freqs[q]) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
			memset(acc, 0, sizeof(acc));
			ASSERT(tabby_sfx_mix_s32(s, acc, 4096) == TABBY_SFX_OK);
			for (i = 0; i < 4096; i++) {
				uint32_t i0 = (uint32_t)(pos >> 32);
				int32_t want = expect(pcm[i0], pcm[(i0 + 1) % 5], (uint32_t)pos >> 16, 1u << 30);

				ASSERT_PRINTF(acc[2 * i] == want, "rate %lu freq %lu frame %d: %ld, want %ld",
					(unsigned long)rates[r], (unsigned long)freqs[q], i, (long)acc[2 * i], (long)want);
				pos = (pos + step) % end;
			}
			ASSERT(tabby_sfx_voice_status(s, v, &frame) == (TABBY_SFX_STATUS_PLAYING | TABBY_SFX_STATUS_LOOPING));
			ASSERT(frame == (uint32_t)(pos >> 32));
			tabby_sfx_destroy(s);
		}
	}

	/* halfway across the seam at half speed: between 0 and 10000 when
	 * looping, the last frame held when not */
	{
		tabby_sfx *s = make_pool(RATE, 1, 1, TABBY_SFX_INTERP_LINEAR);
		tabby_sfx_sound_id snd;
		tabby_sfx_voice_id v;

		REQUIRE(s);
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 5, 16, 1, RATE / 2, 0, &snd) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 12) == TABBY_SFX_OK);
		ASSERT(acc[2 * 8] == 0 && acc[2 * 9] == 5000 && acc[2 * 10] == 10000 && acc[2 * 11] == 6000);

		ASSERT(tabby_sfx_voice_stop(s, v) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_position(s, v, 4) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 4) == TABBY_SFX_OK);
		ASSERT(acc[0] == 0 && acc[2] == 0 && acc[4] == 0 && acc[6] == 0);

		/* a one-frame sound loops on itself */
		REQUIRE(tabby_sfx_voice_free(s, v) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_sound_free(s, snd) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 1, 16, 1, 31337, 0, &snd) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 100) == TABBY_SFX_OK);
		for (i = 0; i < 100; i++)
			ASSERT(acc[2 * i] == 10000);
		tabby_sfx_destroy(s);
	}

	RETURN_PASS;
}

/* ------------------------------------------------------------------------ */
/* order and block size */

#define SCENE_VOICES 24
#define SCENE_FRAMES 20000

struct scene_voice {
	int bits, channels, loop;
	uint32_t frames, rate, freq, start;
	int32_t volume, pan;
	/* a change part way through: at frame `at`, one of stop, set_position,
	 * set_volume, set_pan or set_frequency */
	uint32_t at;
	int change;
	uint32_t value;
	uint8_t data[2000 * 4];
};

static struct scene_voice scene[SCENE_VOICES];
static int32_t acc_a[SCENE_FRAMES * 2], acc_b[SCENE_FRAMES * 2], acc_c[SCENE_FRAMES * 2];

static void make_scene(void)
{
	int i;
	uint32_t k;

	rng_state = 2024;
	for (i = 0; i < SCENE_VOICES; i++) {
		struct scene_voice *sv = &scene[i];

		sv->bits = (rng() & 1) ? 16 : 8;
		sv->channels = (rng() & 1) ? 2 : 1;
		sv->loop = rng() & 1;
		sv->frames = 1 + rng() % 2000;
		sv->rate = 8000 + rng() % 40000;
		sv->freq = (rng() & 3) ? 0 : 100 + rng() % 100000;
		sv->volume = (rng() & 3) ? -(int32_t)(rng() % 3000) : -(int32_t)(rng() % 10001);
		sv->pan = (int32_t)(rng() % 20001) - 10000;
		sv->start = rng() % 3000;
		sv->at = sv->start + rng() % 10000;
		sv->change = rng() % 5;
		sv->value = rng();
		/* a few that are silent from the start, to take the shortcut */
		if (i % 7 == 3)
			sv->volume = -10000;
		for (k = 0; k < sizeof(sv->data); k++)
			sv->data[k] = (uint8_t)rng();
	}
}

/* Plays the scene into acc. Voices are made in the order given by `order`
 * (all of them if only is -1, or just that one), and the output is pulled
 * in blocks whose sizes come from block_seed (0 for one block). */
static int play_scene(int32_t *acc, const int *order, int only, uint32_t block_seed, int interp)
{
	tabby_sfx *s = make_pool(48000, SCENE_VOICES, SCENE_VOICES, interp);
	tabby_sfx_voice_id ids[SCENE_VOICES];
	uint32_t done = 0;
	int n;

	if (!s)
		return 0;
	memset(acc, 0, SCENE_FRAMES * 2 * sizeof(int32_t));
	for (n = 0; n < SCENE_VOICES; n++) {
		int i = order[n];
		struct scene_voice *sv = &scene[i];
		tabby_sfx_sound_id snd;

		ids[i] = TABBY_SFX_ID_NONE;
		if (only >= 0 && i != only)
			continue;
		if (tabby_sfx_sound_from_pcm(s, sv->data, sv->frames, sv->bits, sv->channels, sv->rate, 0, &snd) != TABBY_SFX_OK
			|| tabby_sfx_voice_create(s, snd, &ids[i]) != TABBY_SFX_OK
			|| tabby_sfx_voice_set_volume(s, ids[i], sv->volume) != TABBY_SFX_OK
			|| tabby_sfx_voice_set_pan(s, ids[i], sv->pan) != TABBY_SFX_OK
			|| tabby_sfx_voice_set_frequency(s, ids[i], sv->freq) != TABBY_SFX_OK
			|| tabby_sfx_sound_free(s, snd) != TABBY_SFX_OK) {
			tabby_sfx_destroy(s);
			return 0;
		}
	}

	while (done < SCENE_FRAMES) {
		/* the next frame anything happens at */
		uint32_t next = SCENE_FRAMES, len;

		for (n = 0; n < SCENE_VOICES; n++) {
			if (ids[n] == TABBY_SFX_ID_NONE)
				continue;
			if (scene[n].start >= done && scene[n].start < next)
				next = scene[n].start;
			if (scene[n].at >= done && scene[n].at < next)
				next = scene[n].at;
		}
		for (n = 0; n < SCENE_VOICES; n++) {
			struct scene_voice *sv = &scene[n];

			if (ids[n] == TABBY_SFX_ID_NONE)
				continue;
			if (sv->start == done)
				tabby_sfx_voice_play(s, ids[n], sv->loop);
			if (sv->at == done) {
				switch (sv->change) {
				case 0: tabby_sfx_voice_stop(s, ids[n]); break;
				case 1: tabby_sfx_voice_set_position(s, ids[n], sv->value % sv->frames); break;
				case 2: tabby_sfx_voice_set_volume(s, ids[n], -(int32_t)(sv->value % 10001)); break;
				case 3: tabby_sfx_voice_set_pan(s, ids[n], (int32_t)(sv->value % 20001) - 10000); break;
				case 4: tabby_sfx_voice_set_frequency(s, ids[n], 100 + sv->value % 199901); break;
				}
			}
		}
		if (next == done)
			next = done + 1;
		while (done < next) {
			len = next - done;
			if (block_seed) {
				rng_state = block_seed;
				block_seed = rng();
				len = TSX_MIN(len, 1 + block_seed % 700);
			}
			tabby_sfx_mix_s32(s, acc + done * 2, len);
			done += len;
		}
	}
	tabby_sfx_destroy(s);
	return 1;
}

static testresult_t test_tabby_sfx_order_and_blocks(void)
{
	int forward[SCENE_VOICES], backward[SCENE_VOICES], shuffled[SCENE_VOICES];
	int i, interp, nonzero = 0;

	make_scene();
	for (i = 0; i < SCENE_VOICES; i++) {
		forward[i] = i;
		backward[i] = SCENE_VOICES - 1 - i;
		shuffled[i] = i;
	}
	rng_state = 99;
	for (i = SCENE_VOICES - 1; i > 0; i--) {
		int j = rng() % (i + 1), t = shuffled[i];

		shuffled[i] = shuffled[j];
		shuffled[j] = t;
	}

	for (interp = 0; interp < 2; interp++) {
		REQUIRE(play_scene(acc_a, forward, -1, 0, interp));
		REQUIRE(play_scene(acc_b, backward, -1, 7, interp));
		ASSERT(memcmp(acc_a, acc_b, sizeof(acc_a)) == 0);
		REQUIRE(play_scene(acc_b, shuffled, -1, 12345, interp));
		ASSERT(memcmp(acc_a, acc_b, sizeof(acc_a)) == 0);

		/* and the mix is the sum of each voice alone */
		memset(acc_c, 0, sizeof(acc_c));
		for (i = 0; i < SCENE_VOICES; i++) {
			int k;

			REQUIRE(play_scene(acc_b, forward, i, (uint32_t)i + 1, interp));
			for (k = 0; k < SCENE_FRAMES * 2; k++)
				acc_c[k] += acc_b[k];
		}
		ASSERT(memcmp(acc_a, acc_c, sizeof(acc_a)) == 0);
		for (i = 0; i < SCENE_FRAMES * 2; i++)
			nonzero += (acc_a[i] != 0);
	}
	/* the scene does make sound */
	ASSERT(nonzero > SCENE_FRAMES);
	RETURN_PASS;
}

/* The mixing rule for one voice of a mono 16-bit sound at full volume, one frame at a time */
struct model {
	const int16_t *pcm;
	uint32_t frames, start, end;
	uint64_t p, step;
	int loop, stopped;
};

static int32_t model_next(struct model *m, int linear)
{
	const uint32_t i = (uint32_t)(m->p >> 32), last = m->loop ? m->end : m->frames;
	const uint32_t next = i + 1 < last ? i + 1 : m->loop ? m->start : i;
	int32_t out;

	if (m->stopped)
		return 0;
	out = expect(m->pcm[i], m->pcm[next], linear ? (uint32_t)(m->p >> 16) & 0xffff : 0, gain_of(0));
	m->p += m->step;
	if ((m->p >> 32) >= last) {
		if (m->loop)
			while ((m->p >> 32) >= last)
				m->p -= (uint64_t)(last - m->start) << 32;
		else
			m->stopped = 1;
	}
	return out;
}

static uint64_t model_step(uint32_t hz, uint32_t rate)
{
	return (((uint64_t)hz << 32) + rate / 2) / rate;
}

static testresult_t test_tabby_sfx_loop_region(void)
{
	static const struct { uint32_t start, end; } loops[] = {
		{ 0, 500 }, { 0, 200 }, { 100, 500 }, { 120, 333 }, { 499, 500 }, { 0, 1 }, { 250, 252 },
	};
	static const uint32_t freqs[] = { 100, 22050, 44100, 60000, 199999 };
	static int16_t pcm[500];
	static int32_t acc[4000 * 2];
	tabby_sfx_sound_id snd;
	size_t l, q;
	int linear, i, from;

	rng_state = 77;
	for (i = 0; i < 500; i++)
		pcm[i] = (int16_t)rng();
	for (l = 0; l < ARRAY_SIZE(loops); l++)
	for (q = 0; q < ARRAY_SIZE(freqs); q++)
	for (linear = 0; linear < 2; linear++)
	for (from = 0; from < 500; from += 499) {
		const uint32_t rate = 44100;
		tabby_sfx *s = make_pool(rate, 1, 2, linear ? TABBY_SFX_INTERP_LINEAR : TABBY_SFX_INTERP_NEAREST);
		tabby_sfx_voice_id v, quiet;
		uint32_t a, b;
		struct model m;
		int done = 0;

		REQUIRE(s);
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 500, 16, 1, 22050, 0, &snd) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_sound_set_loop(s, snd, loops[l].start, loops[l].end) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &quiet) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_volume(s, quiet, -10000) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_frequency(s, v, freqs[q]) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_frequency(s, quiet, freqs[q]) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_position(s, v, (uint32_t)from) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_position(s, quiet, (uint32_t)from) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, quiet, 1) == TABBY_SFX_OK);
		memset(&m, 0, sizeof(m));
		m.pcm = pcm;
		m.frames = 500;
		m.start = loops[l].start;
		m.end = loops[l].end;
		m.step = model_step(freqs[q], rate);
		m.loop = 1;
		m.p = (uint64_t)from << 32;
		while ((m.p >> 32) >= m.end)
			m.p -= (uint64_t)(m.end - m.start) << 32;
		while (done < 8000) {
			const uint32_t n = 1 + rng() % 1500;

			/* the last part without the loop, through its end to the sound's */
			if (done > 5000 && m.loop) {
				m.loop = 0;
				ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
				ASSERT(tabby_sfx_voice_play(s, quiet, 0) == TABBY_SFX_OK);
			}
			memset(acc, 0, n * 2 * sizeof(*acc));
			ASSERT(tabby_sfx_mix_s32(s, acc, n) == TABBY_SFX_OK);
			for (i = 0; i < (int)n; i++) {
				const int32_t x = model_next(&m, linear);

				ASSERT_PRINTF(acc[2 * i] == x && acc[2 * i + 1] == x, "loop %d freq %d linear %d from %d frame %d",
					(int)l, (int)q, linear, from, done + i);
			}
			ASSERT((tabby_sfx_voice_status(s, v, &a) != 0) == !m.stopped);
			ASSERT(tabby_sfx_voice_status(s, v, &a) == tabby_sfx_voice_status(s, quiet, &b) && a == b);
			ASSERT(a == (m.stopped ? 500 : (uint32_t)(m.p >> 32)));
			done += (int)n;
		}
		tabby_sfx_destroy(s);
	}

	{
		tabby_sfx *s = make_pool(44100, 1, 1, TABBY_SFX_INTERP_LINEAR);

		REQUIRE(s);
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 500, 16, 1, 22050, 0, &snd) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_sound_set_loop(NULL, snd, 0, 1) == TABBY_SFX_ERR_ARGUMENT);
		ASSERT(tabby_sfx_sound_set_loop(s, 0, 0, 1) == TABBY_SFX_ERR_ID);
		ASSERT(tabby_sfx_sound_set_loop(s, snd, 5, 5) == TABBY_SFX_ERR_ARGUMENT);
		ASSERT(tabby_sfx_sound_set_loop(s, snd, 6, 5) == TABBY_SFX_ERR_ARGUMENT);
		ASSERT(tabby_sfx_sound_set_loop(s, snd, 0, 501) == TABBY_SFX_ERR_ARGUMENT);
		tabby_sfx_destroy(s);
	}
	RETURN_PASS;
}

static testresult_t test_tabby_sfx_rate_change(void)
{
	static const uint32_t rates[] = { 44100, 48000, 22050, 192000, 4000, 44100 };
	static int16_t pcm[700];
	static int32_t acc[1000 * 2];
	tabby_sfx *s = make_pool(44100, 1, 3, TABBY_SFX_INTERP_LINEAR);
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v, idle;
	struct model m;
	uint32_t at;
	size_t r;
	int i;

	REQUIRE(s);
	rng_state = 78;
	for (i = 0; i < 700; i++)
		pcm[i] = (int16_t)rng();
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 700, 16, 1, 32000, 0, &snd) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_voice_create(s, snd, &idle) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
	memset(&m, 0, sizeof(m));
	m.pcm = pcm;
	m.frames = m.end = 700;
	m.loop = 1;
	for (r = 0; r < ARRAY_SIZE(rates); r++) {
		ASSERT(tabby_sfx_set_rate(s, rates[r]) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_rate(s) == rates[r]);
		m.step = model_step(32000, rates[r]);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 1000) == TABBY_SFX_OK);
		for (i = 0; i < 1000; i++)
			ASSERT(acc[2 * i] == model_next(&m, 1));
	}
	/* a voice that was stopped all along has the new rate too */
	ASSERT(tabby_sfx_set_rate(s, 64000) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, idle, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_s32(s, acc, 100) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_status(s, idle, &at) == TABBY_SFX_STATUS_PLAYING && at == 50);

	ASSERT(tabby_sfx_set_rate(s, 3999) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_set_rate(s, 192001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_set_rate(NULL, 44100) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_rate(s) == 64000);
	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* The library's own calls for gains that aren't in dB, and that move */
static testresult_t test_tabby_sfx_gain_ramp(void)
{
	static const struct { uint32_t l, r, frames; } moves[] = {
		{ 0, TABBY_SFX_GAIN_ONE, 1000 }, { TABBY_SFX_GAIN_ONE, 0, 333 }, { 12345678, 5, 1 }, { 0, 0, 700 }, { 99, 1 << 29, 0 },
	};
	static int16_t pcm[2] = { 20000, 20000 };
	static int32_t acc[2000 * 2], whole[2000 * 2];
	int blocks;

	for (blocks = 0; blocks < 2; blocks++) {
		tabby_sfx *s = make_pool(RATE, 1, 1, TABBY_SFX_INTERP_LINEAR);
		tabby_sfx_sound_id snd;
		tabby_sfx_voice_id v;
		double l = 1, r = 1;
		uint32_t at;
		size_t m;
		int i, done;

		REQUIRE(s);
		rng_state = 5;
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 2, 16, 1, RATE, 0, &snd) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_ramp_gains(s, v, TABBY_SFX_GAIN_ONE + 1, 0, 5) == TABBY_SFX_ERR_ARGUMENT);
		ASSERT(tabby_sfx_voice_ramp_gains(s, 0, 0, 0, 5) == TABBY_SFX_ERR_ID);
		for (m = 0; m < ARRAY_SIZE(moves); m++) {
			const double tl = moves[m].l / 1073741824.0, tr = moves[m].r / 1073741824.0, n = moves[m].frames;

			ASSERT(tabby_sfx_voice_ramp_gains(s, v, moves[m].l, moves[m].r, moves[m].frames) == TABBY_SFX_OK);
			memset(acc, 0, sizeof(acc));
			for (done = 0; done < 2000; ) {
				int k = blocks ? 1 + (int)(rng() % 90) : 2000;

				k = TSX_MIN(k, 2000 - done);
				ASSERT(tabby_sfx_mix_s32(s, acc + 2 * done, (uint32_t)k) == TABBY_SFX_OK);
				done += k;
			}
			for (i = 0; i < 2000; i++) {
				const double f = i + 1 < n ? (i + 1) / n : 1;

				ASSERT(fabs(acc[2 * i] - 20000 * (l + (tl - l) * f)) <= 0.51);
				ASSERT(fabs(acc[2 * i + 1] - 20000 * (r + (tr - r) * f)) <= 0.51);
			}
			l = tl;
			r = tr;
			if (!blocks && !m)
				memcpy(whole, acc, sizeof(whole));
			if (blocks && !m)
				ASSERT(!memcmp(whole, acc, sizeof(whole)));
		}
		/* a volume in dB takes over from a ramp, and a sound ends during one */
		ASSERT(tabby_sfx_voice_ramp_gains(s, v, 0, 0, 1000) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_volume(s, v, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 10) == TABBY_SFX_OK && acc[0] == 20000 && acc[19] == 20000);
		ASSERT(tabby_sfx_voice_ramp_gains(s, v, 0, 0, 1000) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(acc));
		ASSERT(tabby_sfx_mix_s32(s, acc, 10) == TABBY_SFX_OK && acc[0] && acc[2] && !acc[4]);
		ASSERT(tabby_sfx_voice_status(s, v, &at) == 0 && at == 2);
		tabby_sfx_destroy(s);
	}
	RETURN_PASS;
}

/* A silent voice moves on without mixing; it has to end up exactly where an
 * audible one does. */
static testresult_t test_tabby_sfx_silent_position(void)
{
	static uint8_t pcm[777];
	static int32_t acc[3000 * 2];
	static const uint32_t freqs[] = { 100, 22050, 31337, 44100, 199999 };
	tabby_sfx *s = make_pool(48000, 1, 2, TABBY_SFX_INTERP_LINEAR);
	tabby_sfx_sound_id snd;
	size_t q;
	int loop, i;

	REQUIRE(s);
	memset(pcm, 200, sizeof(pcm));
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 777, 8, 1, 22050, 0, &snd) == TABBY_SFX_OK);
	for (loop = 0; loop < 2; loop++) {
		for (q = 0; q < ARRAY_SIZE(freqs); q++) {
			tabby_sfx_voice_id loud, quiet;

			REQUIRE(tabby_sfx_voice_create(s, snd, &loud) == TABBY_SFX_OK);
			REQUIRE(tabby_sfx_voice_create(s, snd, &quiet) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_volume(s, quiet, -10000) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_frequency(s, loud, freqs[q]) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_frequency(s, quiet, freqs[q]) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_position(s, loud, 123) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_position(s, quiet, 123) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, loud, loop) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, quiet, loop) == TABBY_SFX_OK);
			rng_state = 5 + (uint32_t)q;
			for (i = 0; i < 40; i++) {
				uint32_t fl, fq;
				int sl = tabby_sfx_voice_status(s, loud, &fl);
				int sq = tabby_sfx_voice_status(s, quiet, &fq);

				ASSERT_PRINTF(sl == sq && fl == fq, "loop %d freq %lu round %d: %d@%lu against %d@%lu",
					loop, (unsigned long)freqs[q], i, sl, (unsigned long)fl, sq, (unsigned long)fq);
				ASSERT(tabby_sfx_mix_s32(s, acc, 1 + rng() % 3000) == TABBY_SFX_OK);
			}
			/* and a frame at a time over the end of the sound, so a
			 * voice that stops a frame early or late shows up */
			ASSERT(tabby_sfx_voice_set_position(s, loud, 770) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_position(s, quiet, 770) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, loud, loop) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, quiet, loop) == TABBY_SFX_OK);
			for (i = 0; i < 5000; i++) {
				uint32_t fl, fq;
				int sl = tabby_sfx_voice_status(s, loud, &fl);
				int sq = tabby_sfx_voice_status(s, quiet, &fq);

				ASSERT_PRINTF(sl == sq && fl == fq, "loop %d freq %lu frame %d: %d@%lu against %d@%lu",
					loop, (unsigned long)freqs[q], i, sl, (unsigned long)fl, sq, (unsigned long)fq);
				ASSERT(tabby_sfx_mix_s32(s, acc, 1) == TABBY_SFX_OK);
			}
			ASSERT(tabby_sfx_voice_free(s, loud) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_free(s, quiet) == TABBY_SFX_OK);
		}
	}
	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* Sounds shared by voices, freed while they play, and read in place. */
static testresult_t test_tabby_sfx_sound_sharing(void)
{
	static int16_t pcm[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	static int16_t copied[8] = { 10, 20, 30, 40, 50, 60, 70, 80 };
	static int32_t acc[16 * 2];
	tabby_sfx_sound_id snd, snd2, other;
	tabby_sfx_voice_id a, b, c;
	tabby_sfx *s = make_pool(RATE, 2, 3, TABBY_SFX_INTERP_LINEAR);
	int i;

	REQUIRE(s);
	REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 8, 16, 1, RATE, 0, &snd) == TABBY_SFX_OK);
	REQUIRE(tabby_sfx_sound_from_pcm(s, copied, 8, 16, 1, RATE, 1, &snd2) == TABBY_SFX_OK);

	/* two voices on one sound keep their own state, like duplicates */
	ASSERT(tabby_sfx_voice_create(s, snd, &a) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_create(s, snd, &b) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_position(s, b, 4) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_set_pan(s, b, 10000) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, a, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, b, 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 2) == TABBY_SFX_OK);
	ASSERT(acc[0] == 1 && acc[1] == 1 + 5 && acc[2] == 2 && acc[3] == 2 + 6);

	/* freeing the sound: its ID dies, its voices carry on, and the slot
	 * stays taken while they're there */
	ASSERT(tabby_sfx_sound_free(s, snd) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_create(s, snd, &c) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_free(s, snd) == TABBY_SFX_ERR_ID);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 8, 16, 1, RATE, 0, &other) == TABBY_SFX_ERR_FULL);

	/* the referenced buffer is read when mixing, so changes between mix
	 * calls are heard; the copy doesn't follow its source */
	pcm[2] = 300;
	copied[0] = -1;
	ASSERT(tabby_sfx_voice_create(s, snd2, &c) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_voice_play(s, c, 0) == TABBY_SFX_OK);
	memset(acc, 0, sizeof(acc));
	ASSERT(tabby_sfx_mix_s32(s, acc, 1) == TABBY_SFX_OK);
	ASSERT(acc[0] == 300 + 10 && acc[1] == 300 + 7 + 10);
	pcm[2] = 3;
	copied[0] = 10;

	ASSERT(tabby_sfx_voice_free(s, a) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 8, 16, 1, RATE, 0, &other) == TABBY_SFX_ERR_FULL);
	ASSERT(tabby_sfx_voice_free(s, b) == TABBY_SFX_OK);
	/* now the slot is free again */
	ASSERT(tabby_sfx_sound_from_pcm(s, pcm, 8, 16, 1, RATE, 0, &other) == TABBY_SFX_OK);
	ASSERT(other != snd);
	ASSERT(tabby_sfx_voices_playing(s) == 1);

	/* destroying the pool with voices and sounds alive frees everything */
	tabby_sfx_destroy(s);

	for (i = 0; i < 8; i++)
		ASSERT(pcm[i] == i + 1);
	RETURN_PASS;
}

/* The last frame of a voice that doesn't loop, from a consumer's report: a
 * 30000-frame 22050 Hz sound played at 30000 Hz takes exactly 44100 output
 * frames at 44.1 kHz, since 30000 * 44100 / 30000 = 44100. The 44100th frame
 * reads the last sound frame held (its next frame is itself, not frame 0),
 * and output frame 44100 sits at position 30000, past the data, so the voice
 * adds nothing there and reports stopped at 30000. A second voice on the
 * same sound, still playing, isn't affected. A float mixer stepping by the
 * double 30000.0 / 44100 falls just short of 30000 after 44100 steps and
 * plays the held last frame once more; that's its rounding, not this. */
static testresult_t test_tabby_sfx_last_frame(void)
{
	static int16_t pcm[30000];
	static int32_t both[46 * 1024 * 2], one[46 * 1024 * 2], other[46 * 1024 * 2];
	const uint64_t step = (((uint64_t)30000 << 32) + RATE / 2) / RATE;
	int32_t *bufs[3] = { both, one, other };
	uint32_t frame;
	int pass, i;

	for (i = 0; i < 30000; i++)
		pcm[i] = (int16_t)((i * 7919) % 20001 - 10000);
	pcm[0] = 30000; /* so reading frame 0 at the end would show */
	pcm[29999] = -5282;

	/* pass 0: both voices; 1: the ending voice alone; 2: the other alone */
	for (pass = 0; pass < 3; pass++) {
		tabby_sfx *s = make_pool(RATE, 1, 2, TABBY_SFX_INTERP_LINEAR);
		tabby_sfx_sound_id snd;
		tabby_sfx_voice_id a, b;
		int32_t *acc = bufs[pass];

		REQUIRE(s);
		REQUIRE(tabby_sfx_sound_from_pcm(s, pcm, 30000, 16, 1, 22050, 0, &snd) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &a) == TABBY_SFX_OK);
		REQUIRE(tabby_sfx_voice_create(s, snd, &b) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_volume(s, a, -300) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_frequency(s, a, 30000) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_volume(s, b, -600) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_pan(s, b, -2500) == TABBY_SFX_OK);
		ASSERT(tabby_sfx_voice_set_frequency(s, b, 18000) == TABBY_SFX_OK);
		if (pass != 2)
			ASSERT(tabby_sfx_voice_play(s, a, 0) == TABBY_SFX_OK);
		if (pass != 1)
			ASSERT(tabby_sfx_voice_play(s, b, 0) == TABBY_SFX_OK);
		memset(acc, 0, sizeof(both));
		/* in 1024-frame blocks, so the end falls part way through one */
		for (i = 0; i < 46; i++) {
			ASSERT(tabby_sfx_mix_s32(s, acc + i * 1024 * 2, 1024) == TABBY_SFX_OK);
			if (pass == 1 && i == 42) {
				ASSERT(tabby_sfx_voice_status(s, a, &frame) == TABBY_SFX_STATUS_PLAYING);
				ASSERT(frame == (uint32_t)((43 * 1024 * step) >> 32));
			}
		}
		if (pass != 2) {
			ASSERT(tabby_sfx_voice_status(s, a, &frame) == 0 && frame == 30000);
		}
		if (pass != 1)
			ASSERT(tabby_sfx_voice_status(s, b, &frame) == TABBY_SFX_STATUS_PLAYING);
		tabby_sfx_destroy(s);
	}

	/* the ending voice's last frame holds frame 29999, and then it's silent */
	{
		uint64_t pos = 44099 * step;
		uint32_t g = tabby_sfx_gain_table[300];

		ASSERT((pos >> 32) == 29999);
		ASSERT(44100 * step >= ((uint64_t)30000 << 32));
		ASSERT(one[2 * 44099] == expect(-5282, -5282, (uint32_t)pos >> 16, g));
		ASSERT(one[2 * 44099] == one[2 * 44099 + 1]);
		ASSERT(one[2 * 44099] < 0);
		for (i = 44100; i < 46 * 1024; i++)
			ASSERT(one[2 * i] == 0 && one[2 * i + 1] == 0);
	}
	/* and the two voices sum exactly */
	for (i = 0; i < 46 * 1024 * 2; i++)
		ASSERT_PRINTF(both[i] == one[i] + other[i], "sample %d: %ld against %ld + %ld", i,
			(long)both[i], (long)one[i], (long)other[i]);
	RETURN_PASS;
}

/* An external 16-bit stream goes through the same gains and rounding as a
 * voice playing the same data at the output rate, keeps nothing between
 * calls, and adds to the voices' sum in any order and block split. */
static testresult_t test_tabby_sfx_stream(void)
{
	static const struct { int32_t volume, pan; } cases[] = {
		{ 0, 0 }, { -602, 0 }, { -300, -2500 }, { -1234, 567 }, { 0, 10000 }, { -5000, -5000 }, { -10000, 0 },
	};
	static int16_t src[3000 * 2];
	static int32_t a[3000 * 2], b[3000 * 2];
	tabby_sfx *s = make_pool(48000, 4, 4, TABBY_SFX_INTERP_LINEAR);
	size_t c;
	int ch, i;

	REQUIRE(s);
	rng_state = 777;
	for (i = 0; i < 3000 * 2; i++)
		src[i] = (int16_t)rng();
	src[0] = -32768;
	src[1] = 32767;

	ASSERT(tabby_sfx_mix_stream_s16(NULL, a, src, 1, 1, 0, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, NULL, src, 1, 1, 0, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, NULL, 1, 1, 0, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, NULL, NULL, 0, 1, 0, 0) == TABBY_SFX_OK);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, src, 1, 3, 0, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, src, 1, 1, 1, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, src, 1, 1, -10001, 0) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, src, 1, 1, 0, 10001) == TABBY_SFX_ERR_ARGUMENT);
	ASSERT(tabby_sfx_mix_stream_s16(s, a, src, 1, 1, 0, -10001) == TABBY_SFX_ERR_ARGUMENT);

	for (ch = 1; ch <= 2; ch++) {
		for (c = 0; c < ARRAY_SIZE(cases); c++) {
			tabby_sfx_sound_id snd;
			tabby_sfx_voice_id v;
			uint32_t done, n;

			/* a voice on the same data at the output rate */
			REQUIRE(tabby_sfx_sound_from_pcm(s, src, 3000, 16, ch, 48000, 0, &snd) == TABBY_SFX_OK);
			REQUIRE(tabby_sfx_voice_create(s, snd, &v) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_volume(s, v, cases[c].volume) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_pan(s, v, cases[c].pan) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK);
			memset(a, 0, sizeof(a));
			ASSERT(tabby_sfx_mix_s32(s, a, 3000) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_free(s, v) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_sound_free(s, snd) == TABBY_SFX_OK);

			/* the stream, in random pieces */
			memset(b, 0, sizeof(b));
			rng_state = 31 + (uint32_t)c;
			for (done = 0; done < 3000; done += n) {
				/* TSX_MIN evaluates its arguments twice, so draw the piece first */
				n = 1 + rng() % 500;
				n = TSX_MIN(3000 - done, n);
				ASSERT(tabby_sfx_mix_stream_s16(s, b + done * 2, src + done * ch, n, ch,
					cases[c].volume, cases[c].pan) == TABBY_SFX_OK);
			}
			ASSERT_PRINTF(memcmp(a, b, sizeof(a)) == 0, "channels %d case %d", ch, (int)c);
		}
	}

	/* with voices playing too: stream then voices, or voices then the
	 * stream, in different block splits, give the same sum */
	{
		static const uint32_t splits[2][3] = { { 3000, 0, 0 }, { 7, 1993, 1000 } };
		tabby_sfx_sound_id snd;
		tabby_sfx_voice_id v1, v2;
		int order;

		for (order = 0; order < 2; order++) {
			int32_t *acc = order ? b : a;
			uint32_t done = 0;
			int k;

			REQUIRE(tabby_sfx_sound_from_pcm(s, src, 3000, 16, 1, 31337, 0, &snd) == TABBY_SFX_OK);
			REQUIRE(tabby_sfx_voice_create(s, snd, &v1) == TABBY_SFX_OK);
			REQUIRE(tabby_sfx_voice_create(s, snd, &v2) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_pan(s, v2, 4000) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_set_frequency(s, v2, 9000) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, v1, 1) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_play(s, v2, 0) == TABBY_SFX_OK);
			memset(acc, 0, sizeof(a));
			for (k = 0; k < 3 && splits[order][k]; k++) {
				uint32_t n = splits[order][k];

				if (order) {
					ASSERT(tabby_sfx_mix_stream_s16(s, acc + done * 2, src + done * 2, n, 2, -700, -1500) == TABBY_SFX_OK);
					ASSERT(tabby_sfx_mix_s32(s, acc + done * 2, n) == TABBY_SFX_OK);
				} else {
					ASSERT(tabby_sfx_mix_s32(s, acc + done * 2, n) == TABBY_SFX_OK);
					ASSERT(tabby_sfx_mix_stream_s16(s, acc + done * 2, src + done * 2, n, 2, -700, -1500) == TABBY_SFX_OK);
				}
				done += n;
			}
			ASSERT(tabby_sfx_voice_free(s, v1) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_voice_free(s, v2) == TABBY_SFX_OK);
			ASSERT(tabby_sfx_sound_free(s, snd) == TABBY_SFX_OK);
		}
		ASSERT(memcmp(a, b, sizeof(a)) == 0);
	}

	tabby_sfx_destroy(s);
	RETURN_PASS;
}

/* ------------------------------------------------------------------------ */
/* BASS's DirectSound values: every SetVolume and SetPan value captured from
 * BASS 2.0.0.22 and 1.8 at MAXVOL 100, with the default curves and with the
 * curve options set */

static const int16_t bass20_pan[201] = {
	-10000, -3999, -3397, -3045, -2795, -2601, -2443, -2309, -2193, -2091, -1999, -1917,
	-1841, -1771, -1707, -1647, -1591, -1538, -1489, -1442, -1397, -1355, -1315, -1276,
	-1239, -1204, -1169, -1137, -1105, -1075, -1045, -1017, -989, -962, -936, -911,
	-887, -863, -840, -817, -795, -774, -753, -732, -713, -693, -674, -655,
	-637, -619, -602, -584, -567, -551, -535, -519, -503, -488, -473, -458,
	-443, -429, -415, -401, -387, -374, -360, -347, -334, -322, -309, -297,
	-285, -273, -261, -249, -238, -226, -215, -204, -193, -183, -172, -161,
	-151, -141, -130, -120, -111, -101, -91, -81, -72, -63, -53, -44,
	-35, -26, -17, -8, 0, 8, 17, 26, 35, 44, 53, 63,
	72, 81, 91, 101, 111, 120, 130, 141, 151, 161, 172, 183,
	193, 204, 215, 226, 238, 249, 261, 273, 285, 297, 309, 322,
	334, 347, 360, 374, 387, 401, 415, 429, 443, 458, 473, 488,
	503, 519, 535, 551, 567, 584, 602, 619, 637, 655, 674, 693,
	713, 732, 753, 774, 795, 817, 840, 863, 887, 911, 936, 962,
	989, 1017, 1045, 1075, 1105, 1137, 1169, 1204, 1239, 1276, 1315, 1355,
	1397, 1442, 1489, 1538, 1591, 1647, 1707, 1771, 1841, 1917, 1999, 2091,
	2193, 2309, 2443, 2601, 2795, 3045, 3397, 3999, 10000,
};
static const int16_t bass20_pan_curve[201] = {
	-10000, -9900, -9800, -9700, -9600, -9500, -9400, -9300, -9200, -9100, -9000, -8900,
	-8800, -8700, -8600, -8500, -8400, -8300, -8200, -8100, -8000, -7900, -7800, -7700,
	-7600, -7500, -7400, -7300, -7200, -7100, -7000, -6900, -6800, -6700, -6600, -6500,
	-6400, -6300, -6200, -6100, -6000, -5900, -5800, -5700, -5600, -5500, -5400, -5300,
	-5200, -5100, -5000, -4900, -4800, -4700, -4600, -4500, -4400, -4300, -4200, -4100,
	-4000, -3900, -3800, -3700, -3600, -3500, -3400, -3300, -3200, -3100, -3000, -2900,
	-2800, -2700, -2600, -2500, -2400, -2300, -2200, -2100, -2000, -1900, -1800, -1700,
	-1600, -1500, -1400, -1300, -1200, -1100, -1000, -900, -800, -700, -600, -500,
	-400, -300, -200, -100, 0, 100, 200, 300, 400, 500, 600, 700,
	800, 900, 1000, 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800, 1900,
	2000, 2100, 2200, 2300, 2400, 2500, 2600, 2700, 2800, 2900, 3000, 3100,
	3200, 3300, 3400, 3500, 3600, 3700, 3800, 3900, 4000, 4100, 4200, 4300,
	4400, 4500, 4600, 4700, 4800, 4900, 5000, 5100, 5200, 5300, 5400, 5500,
	5600, 5700, 5800, 5900, 6000, 6100, 6200, 6300, 6400, 6500, 6600, 6700,
	6800, 6900, 7000, 7100, 7200, 7300, 7400, 7500, 7600, 7700, 7800, 7900,
	8000, 8100, 8200, 8300, 8400, 8500, 8600, 8700, 8800, 8900, 9000, 9100,
	9200, 9300, 9400, 9500, 9600, 9700, 9800, 9900, 10000,
};
static const int16_t bass20_vol[101] = {
	-10000, -3999, -3397, -3045, -2795, -2601, -2443, -2309, -2193, -2091, -1999, -1917,
	-1841, -1771, -1707, -1647, -1591, -1538, -1489, -1442, -1397, -1355, -1315, -1276,
	-1239, -1203, -1169, -1137, -1105, -1075, -1045, -1017, -989, -962, -936, -911,
	-887, -863, -840, -817, -795, -774, -753, -732, -713, -693, -674, -655,
	-637, -619, -601, -584, -567, -551, -535, -519, -503, -488, -473, -458,
	-443, -429, -415, -401, -387, -374, -360, -347, -334, -322, -309, -297,
	-285, -273, -261, -249, -238, -226, -215, -204, -193, -183, -172, -161,
	-151, -141, -130, -120, -111, -101, -91, -81, -72, -63, -53, -44,
	-35, -26, -17, -8, 0,
};
static const int16_t bass20_vol_curve[101] = {
	-10000, -9900, -9800, -9700, -9600, -9500, -9400, -9300, -9200, -9100, -9000, -8900,
	-8800, -8700, -8600, -8500, -8400, -8300, -8200, -8100, -8000, -7900, -7800, -7700,
	-7600, -7500, -7400, -7300, -7200, -7100, -7000, -6900, -6800, -6700, -6600, -6500,
	-6400, -6300, -6200, -6100, -6000, -5900, -5800, -5700, -5600, -5500, -5400, -5300,
	-5200, -5100, -5000, -4900, -4800, -4700, -4600, -4500, -4400, -4300, -4200, -4100,
	-4000, -3900, -3800, -3700, -3600, -3500, -3400, -3300, -3200, -3100, -3000, -2900,
	-2800, -2700, -2600, -2500, -2400, -2300, -2200, -2100, -2000, -1900, -1800, -1700,
	-1600, -1500, -1400, -1300, -1200, -1100, -1000, -900, -800, -700, -600, -500,
	-400, -300, -200, -100, 0,
};

static const int16_t bass18_pan[201] = {
	-10000, -3999, -3397, -3045, -2795, -2601, -2443, -2309, -2193, -2091, -1999, -1917,
	-1841, -1771, -1707, -1647, -1591, -1538, -1489, -1442, -1397, -1355, -1315, -1276,
	-1239, -1203, -1169, -1137, -1105, -1075, -1045, -1017, -989, -962, -936, -911,
	-887, -863, -840, -817, -795, -774, -753, -732, -713, -693, -674, -655,
	-637, -619, -601, -584, -567, -551, -535, -519, -503, -488, -473, -458,
	-443, -429, -415, -401, -387, -374, -360, -347, -334, -322, -309, -297,
	-285, -273, -261, -249, -238, -226, -215, -204, -193, -183, -172, -161,
	-151, -141, -130, -120, -111, -101, -91, -81, -72, -63, -53, -44,
	-35, -26, -17, -8, 0, 8, 17, 26, 35, 44, 53, 63,
	72, 81, 91, 101, 111, 120, 130, 141, 151, 161, 172, 183,
	193, 204, 215, 226, 238, 249, 261, 273, 285, 297, 309, 322,
	334, 347, 360, 374, 387, 401, 415, 429, 443, 458, 473, 488,
	503, 519, 535, 551, 567, 584, 601, 619, 637, 655, 674, 693,
	713, 732, 753, 774, 795, 817, 840, 863, 887, 911, 936, 962,
	989, 1017, 1045, 1075, 1105, 1137, 1169, 1203, 1239, 1276, 1315, 1355,
	1397, 1442, 1489, 1538, 1591, 1647, 1707, 1771, 1841, 1917, 1999, 2091,
	2193, 2309, 2443, 2601, 2795, 3045, 3397, 3999, 10000,
};
static const int16_t bass18_pan_curve[201] = {
	-10000, -9900, -9800, -9700, -9600, -9500, -9400, -9300, -9200, -9100, -9000, -8900,
	-8800, -8700, -8600, -8500, -8400, -8300, -8200, -8100, -8000, -7900, -7800, -7700,
	-7600, -7500, -7400, -7300, -7200, -7100, -7000, -6900, -6800, -6700, -6600, -6500,
	-6400, -6300, -6200, -6100, -6000, -5900, -5800, -5700, -5600, -5500, -5400, -5300,
	-5200, -5100, -5000, -4900, -4800, -4700, -4600, -4500, -4400, -4300, -4200, -4100,
	-4000, -3900, -3800, -3700, -3600, -3500, -3400, -3300, -3200, -3100, -3000, -2900,
	-2800, -2700, -2600, -2500, -2400, -2300, -2200, -2100, -2000, -1900, -1800, -1700,
	-1600, -1500, -1400, -1300, -1200, -1100, -1000, -900, -800, -700, -600, -500,
	-400, -300, -200, -100, 0, 100, 200, 300, 400, 500, 600, 700,
	800, 900, 1000, 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800, 1900,
	2000, 2100, 2200, 2300, 2400, 2500, 2600, 2700, 2800, 2900, 3000, 3100,
	3200, 3300, 3400, 3500, 3600, 3700, 3800, 3900, 4000, 4100, 4200, 4300,
	4400, 4500, 4600, 4700, 4800, 4900, 5000, 5100, 5200, 5300, 5400, 5500,
	5600, 5700, 5800, 5900, 6000, 6100, 6200, 6300, 6400, 6500, 6600, 6700,
	6800, 6900, 7000, 7100, 7200, 7300, 7400, 7500, 7600, 7700, 7800, 7900,
	8000, 8100, 8200, 8300, 8400, 8500, 8600, 8700, 8800, 8900, 9000, 9100,
	9200, 9300, 9400, 9500, 9600, 9700, 9800, 9900, 10000,
};
static const int16_t bass18_vol[101] = {
	-10000, -7000, -3397, -3045, -2795, -2601, -2443, -2309, -2193, -2091, -1999, -1917,
	-1841, -1771, -1707, -1647, -1591, -1538, -1489, -1442, -1397, -1355, -1315, -1276,
	-1239, -1203, -1169, -1137, -1105, -1075, -1045, -1017, -989, -962, -936, -911,
	-887, -863, -840, -817, -795, -774, -753, -732, -713, -693, -674, -655,
	-637, -619, -601, -584, -567, -551, -535, -519, -503, -488, -473, -458,
	-443, -429, -415, -401, -387, -374, -360, -347, -334, -322, -309, -297,
	-285, -273, -261, -249, -238, -226, -215, -204, -193, -183, -172, -161,
	-151, -141, -130, -120, -111, -101, -91, -81, -72, -63, -53, -44,
	-35, -26, -17, -8, 0,
};
static const int16_t bass18_vol_curve[101] = {
	-10000, -9900, -9800, -9700, -9600, -9500, -9400, -9300, -9200, -9100, -9000, -8900,
	-8800, -8700, -8600, -8500, -8400, -8300, -8200, -8100, -8000, -7900, -7800, -7700,
	-7600, -7500, -7400, -7300, -7200, -7100, -7000, -6900, -6800, -6700, -6600, -6500,
	-6400, -6300, -6200, -6100, -6000, -5900, -5800, -5700, -5600, -5500, -5400, -5300,
	-5200, -5100, -5000, -4900, -4800, -4700, -4600, -4500, -4400, -4300, -4200, -4100,
	-4000, -3900, -3800, -3700, -3600, -3500, -3400, -3300, -3200, -3100, -3000, -2900,
	-2800, -2700, -2600, -2500, -2400, -2300, -2200, -2100, -2000, -1900, -1800, -1700,
	-1600, -1500, -1400, -1300, -1200, -1100, -1000, -900, -800, -700, -600, -500,
	-400, -300, -200, -100, 0,
};

static testresult_t test_tabby_sfx_bass_values(void)
{
	static const struct {
		unsigned flags;
		const int16_t *pan, *pan_curve, *vol, *vol_curve;
	} versions[2] = {
		{ TABBY_SFX_BASS20, bass20_pan, bass20_pan_curve, bass20_vol, bass20_vol_curve },
		{ TABBY_SFX_BASS18, bass18_pan, bass18_pan_curve, bass18_vol, bass18_vol_curve },
	};
	int n, i;

	for (n = 0; n < 2; n++) {
		unsigned f = versions[n].flags;

		for (i = -100; i <= 100; i++) {
			ASSERT_PRINTF(tabby_sfx_bass_pan(i, f) == versions[n].pan[i + 100], "version %d pan %d: %ld",
				n, i, (long)tabby_sfx_bass_pan(i, f));
			ASSERT(tabby_sfx_bass_pan(i, f | TABBY_SFX_BASS_CURVE_PAN) == versions[n].pan_curve[i + 100]);
			/* the volume flags don't touch the pan */
			ASSERT(tabby_sfx_bass_pan(i, f | TABBY_SFX_BASS_CURVE_VOL | TABBY_SFX_BASS_X87_24BIT)
				== versions[n].pan[i + 100]);
		}
		for (i = 0; i <= 100; i++) {
			int32_t got = tabby_sfx_bass_attenuation((uint32_t)i, 100, f);

			ASSERT_PRINTF(got == versions[n].vol[i], "version %d volume %d: %ld", n, i, (long)got);
			ASSERT(tabby_sfx_bass_attenuation((uint32_t)i, 100, f | TABBY_SFX_BASS_CURVE_VOL)
				== versions[n].vol_curve[i]);
			/* the pan flag doesn't touch the volume */
			ASSERT(tabby_sfx_bass_attenuation((uint32_t)i, 100, f | TABBY_SFX_BASS_CURVE_PAN) == got);
			/* at 24-bit precision only 25 and 50 change, by one */
			got = tabby_sfx_bass_attenuation((uint32_t)i, 100, f | TABBY_SFX_BASS_X87_24BIT);
			if (i == 25)
				ASSERT(got == -1204);
			else if (i == 50)
				ASSERT(got == -602);
			else
				ASSERT_PRINTF(got == versions[n].vol[i], "version %d volume %d at 24 bits: %ld", n, i, (long)got);
			/* and the curve doesn't care about precision */
			ASSERT(tabby_sfx_bass_attenuation((uint32_t)i, 100, f | TABBY_SFX_BASS_CURVE_VOL | TABBY_SFX_BASS_X87_24BIT)
				== versions[n].vol_curve[i]);
		}
	}

	/* the examples in the write-up */
	ASSERT(tabby_sfx_bass_attenuation(50, 100, 0) == -601);
	ASSERT(tabby_sfx_bass_attenuation(25, 100, 0) == -1203);
	ASSERT(tabby_sfx_bass_attenuation(40, 100, 0) == -795);
	ASSERT(tabby_sfx_bass_attenuation(1, 100, 0) == -3999);
	ASSERT(tabby_sfx_bass_attenuation(1, 100, TABBY_SFX_BASS18) == -7000);
	ASSERT(tabby_sfx_bass_attenuation(1, 1000, TABBY_SFX_BASS18) == -7000);
	ASSERT(tabby_sfx_bass_attenuation(50, 100, TABBY_SFX_BASS_CURVE_VOL) == -5000);
	ASSERT(tabby_sfx_bass_pan(-50, TABBY_SFX_BASS20) == -602);
	ASSERT(tabby_sfx_bass_pan(-50, TABBY_SFX_BASS18) == -601);
	ASSERT(tabby_sfx_bass_pan(75, TABBY_SFX_BASS20) == 1204);
	ASSERT(tabby_sfx_bass_pan(75, TABBY_SFX_BASS18) == 1203);

	/* ranges */
	ASSERT(tabby_sfx_bass_attenuation(150, 100, 0) == 0);
	ASSERT(tabby_sfx_bass_attenuation(50, 0, 0) == TABBY_SFX_VOLUME_MIN);
	ASSERT(tabby_sfx_bass_attenuation(50, 10001, 0) == TABBY_SFX_VOLUME_MIN);
	ASSERT(tabby_sfx_bass_attenuation(50, 200, TABBY_SFX_BASS18) == TABBY_SFX_VOLUME_MIN);
	ASSERT(tabby_sfx_bass_attenuation(500, 1000, TABBY_SFX_BASS18) == -601);
	ASSERT(tabby_sfx_bass_attenuation(1, 10000, 0) == -7999);
	ASSERT(tabby_sfx_bass_attenuation(9999, 10000, 0) == 0);
	ASSERT(tabby_sfx_bass_pan(-101, 0) == -10000 && tabby_sfx_bass_pan(1000, 0) == 10000);

	/* Other maxvols, every v, against the formula in double precision
	 * where that can tell; at 53 bits BASS's result is the double one. */
	{
		static const uint32_t maxvols[] = { 1, 2, 7, 64, 127, 128, 255, 999, 1000, 4096, 9999, 10000 };
		const double c = 868.5024122286543;
		size_t m;
		uint32_t v;

		for (m = 0; m < ARRAY_SIZE(maxvols); m++) {
			uint32_t mv = maxvols[m];

			ASSERT(tabby_sfx_bass_attenuation(0, mv, 0) == TABBY_SFX_VOLUME_MIN);
			for (v = 1; v <= mv; v++) {
				double y = log((double)v / mv) * c;
				int32_t got = tabby_sfx_bass_attenuation(v, mv, 0);

				if (fabs(y - nearbyint(y)) > 1e-6)
					ASSERT_PRINTF(got == (int32_t)y, "%lu/%lu: %ld against %.6f", (unsigned long)v,
						(unsigned long)mv, (long)got, y);
				/* 24 bits moves a value by at most one, towards more attenuation */
				ASSERT(tabby_sfx_bass_attenuation(v, mv, TABBY_SFX_BASS_X87_24BIT) - got <= 0);
				ASSERT(tabby_sfx_bass_attenuation(v, mv, TABBY_SFX_BASS_X87_24BIT) - got >= -1);
			}
		}
	}
	RETURN_PASS;
}

/* ------------------------------------------------------------------------ */
/* the caller's allocator */

#define TSX_MAX_BLOCKS 16

struct tsx_alloc {
	void *p[TSX_MAX_BLOCKS];
	size_t size[TSX_MAX_BLOCKS];
	int live, calls, fail_at, bad_free;
};

static void *tsx_alloc_fn(void *user, size_t size)
{
	struct tsx_alloc *a = user;
	int i;

	if (++a->calls == a->fail_at)
		return NULL;
	for (i = 0; i < TSX_MAX_BLOCKS; i++) {
		if (!a->p[i]) {
			a->p[i] = malloc(size);
			a->size[i] = size;
			a->live++;
			return a->p[i];
		}
	}
	return NULL;
}

static void tsx_free_fn(void *user, void *ptr, size_t size)
{
	struct tsx_alloc *a = user;
	int i;

	for (i = 0; i < TSX_MAX_BLOCKS; i++) {
		if (a->p[i] == ptr) {
			if (a->size[i] != size)
				a->bad_free = 1;
			free(ptr);
			a->p[i] = NULL;
			a->live--;
			return;
		}
	}
	a->bad_free = 1;
}

/* Every block comes from the caller's allocator and goes back to it with
 * its size, a failure at any allocation leaves nothing behind, and an
 * allocator without functions is refused. */
static testresult_t test_tabby_sfx_allocator(void)
{
	static const int16_t pcm[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	struct tabby_sfx_allocator al;
	struct tabby_sfx_options opt;
	struct tsx_alloc a;
	tabby_sfx *s;
	tabby_sfx_sound_id snd;
	int fail_at, total = 0;

	al.alloc = tsx_alloc_fn;
	al.free = tsx_free_fn;
	al.user = &a;
	tabby_sfx_options_default(&opt);
	opt.max_sounds = 4;
	opt.max_voices = 4;
	opt.allocator = &al;

	for (fail_at = 0; fail_at <= total + 1; fail_at++) {
		int r;

		memset(&a, 0, sizeof(a));
		a.fail_at = fail_at;
		r = tabby_sfx_create(&s, &opt);
		if (r == TABBY_SFX_OK) {
			r = tabby_sfx_sound_from_pcm(s, pcm, 8, 16, 1, 44100, 1, &snd);
			ASSERT(r == TABBY_SFX_OK || r == TABBY_SFX_ERR_NOMEM);
			if (!fail_at) {
				ASSERT(r == TABBY_SFX_OK);
				total = a.calls;
			}
			tabby_sfx_destroy(s);
		} else {
			ASSERT(r == TABBY_SFX_ERR_NOMEM && s == NULL);
		}
		ASSERT(a.live == 0 && !a.bad_free);
	}
	ASSERT(total == 7);  /* the pool, five slot arrays and the copy */

	al.free = NULL;
	ASSERT(tabby_sfx_create(&s, &opt) == TABBY_SFX_ERR_ARGUMENT && s == NULL);
	RETURN_PASS;
}

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} tsx_cases[] = {
	{ "options", test_tabby_sfx_options },
	{ "sound_errors", test_tabby_sfx_sound_errors },
	{ "voice_errors", test_tabby_sfx_voice_errors },
	{ "gain_table", test_tabby_sfx_gain_table },
	{ "volume_pan", test_tabby_sfx_volume_pan },
	{ "formats", test_tabby_sfx_formats },
	{ "nearest", test_tabby_sfx_nearest },
	{ "status_timing", test_tabby_sfx_status_timing },
	{ "loop_seam", test_tabby_sfx_loop_seam },
	{ "order_and_blocks", test_tabby_sfx_order_and_blocks },
	{ "loop_region", test_tabby_sfx_loop_region },
	{ "rate_change", test_tabby_sfx_rate_change },
	{ "gain_ramp", test_tabby_sfx_gain_ramp },
	{ "silent_position", test_tabby_sfx_silent_position },
	{ "sound_sharing", test_tabby_sfx_sound_sharing },
	{ "last_frame", test_tabby_sfx_last_frame },
	{ "stream", test_tabby_sfx_stream },
	{ "bass_values", test_tabby_sfx_bass_values },
	{ "allocator", test_tabby_sfx_allocator },
};

static int tsx_run(size_t k)
{
	testresult_t t = tsx_cases[k].fn();
	printf("%s  %s\n", t == TSX_PASS ? "ok  " : "FAIL", tsx_cases[k].name);
	fflush(stdout);
	return t == TSX_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(tsx_cases); k++)
			fails += tsx_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(tsx_cases); k++)
			if (!strcmp(argv[a], tsx_cases[k].name))
				break;
		if (k == ARRAY_SIZE(tsx_cases)) {
			fprintf(stderr, "sfx-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += tsx_run(k);
	}
	return fails ? 1 : 0;
}
