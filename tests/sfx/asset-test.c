/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests for effects banks and the event ring (include/tabby/asset.h).
 *
 *   asset-test [case...]
 *
 * The output checks compare a pool using banks with a second pool that
 * does the same thing through the plain calls the banks are built on, so
 * they hold the banks to the pool's own arithmetic. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/asset.h"

#include "sfx/sfx-tables.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef enum { TA_PASS, TA_FAIL } testresult_t;

#define TA_CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return TA_FAIL; \
		} \
	} while (0)

static uint32_t ta_rand(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

#define TA_RATE 44100
#define TA_FRAMES 3000

static int16_t ta_pcm[2][TA_FRAMES * 2];

static void ta_make_pcm(void)
{
	uint32_t seed = 77;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(ta_pcm[0]); i++) {
		ta_pcm[0][i] = (int16_t)(ta_rand(&seed) >> 16);
		ta_pcm[1][i] = (int16_t)(ta_rand(&seed) >> 16);
	}
}

static tabby_sfx *ta_pool(uint32_t banks)
{
	struct tabby_sfx_options opt;
	tabby_sfx *s = NULL;

	tabby_sfx_options_default(&opt);
	opt.rate = TA_RATE;
	opt.max_banks = banks;
	if (tabby_sfx_create(&s, &opt) != TABBY_SFX_OK)
		return NULL;
	return s;
}

/* Mixes n frames in random blocks */
static void ta_mix(tabby_sfx *s, int32_t *acc, uint32_t n, uint32_t *seed)
{
	uint32_t done = 0;

	memset(acc, 0, (size_t)n * 2 * sizeof(int32_t));
	while (done < n) {
		uint32_t k = 1 + ta_rand(seed) % 700;

		if (k > n - done)
			k = n - done;
		tabby_sfx_mix_s32(s, acc + (size_t)done * 2, k);
		done += k;
	}
}

static int ta_pop(tabby_event_ring *r, uint32_t type, uint32_t id, tabby_asset_id asset, uint32_t detail)
{
	struct tabby_event ev;

	if (!tabby_event_ring_pop(r, &ev))
		return 0;
	if (ev.type != type || (id && ev.id != id) || ev.asset != asset || ev.detail != detail) {
		printf("event %u id %08x asset %08x detail %u, wanted %u %08x %08x %u\n", ev.type, ev.id, ev.asset,
			ev.detail, type, id, asset, detail);
		return 0;
	}
	return 1;
}

static int ta_empty(tabby_event_ring *r)
{
	struct tabby_event ev;

	return !tabby_event_ring_pop(r, &ev);
}

/* ------------------------------------------------------------------------ */

/* A bank's sounds play exactly as sounds made with copy 0 do */
static testresult_t test_same_output(void)
{
	tabby_sfx *a = ta_pool(2), *b = ta_pool(0);
	tabby_asset_id bank;
	tabby_sfx_sound_id sa, sb;
	tabby_sfx_voice_id va, vb;
	static int32_t x[2 * 8000], y[2 * 8000];
	uint32_t seed1 = 5, seed2 = 99;

	ta_make_pcm();
	TA_CHECK(a && b);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], TA_FRAMES, 16, 2, 30000, &sa) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_sound_from_pcm(b, ta_pcm[0], TA_FRAMES, 16, 2, 30000, 0, &sb) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_voice_create(a, sa, &va) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_voice_create(b, sb, &vb) == TABBY_SFX_OK);
	tabby_sfx_voice_set_volume(a, va, -700);
	tabby_sfx_voice_set_volume(b, vb, -700);
	tabby_sfx_voice_set_pan(a, va, 1200);
	tabby_sfx_voice_set_pan(b, vb, 1200);
	tabby_sfx_voice_play(a, va, 1);
	tabby_sfx_voice_play(b, vb, 1);
	ta_mix(a, x, 8000, &seed1);
	ta_mix(b, y, 8000, &seed2);
	TA_CHECK(!memcmp(x, y, sizeof(x)));
	tabby_sfx_destroy(a);
	tabby_sfx_destroy(b);
	return TA_PASS;
}

/* LET_FINISH: voices play on with looping turned off, as if the program
 * had called play(v, 0) at that point; then their events and the bank's */
static testresult_t test_let_finish(void)
{
	tabby_sfx *a = ta_pool(2), *b = ta_pool(0);
	tabby_event_ring *ev;
	tabby_asset_id bank;
	tabby_sfx_sound_id sa[2], sb[2];
	tabby_sfx_voice_id va[2], vb[2];
	static int32_t x[2 * 12000], y[2 * 12000];
	uint32_t seed1 = 1, seed2 = 2;
	int k;

	ta_make_pcm();
	TA_CHECK(tabby_event_ring_create(&ev, 16, NULL) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_set_event_ring(a, ev) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	for (k = 0; k < 2; k++) {
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[k], TA_FRAMES, 16, 1 + k, 22050, &sa[k]) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_sound_from_pcm(b, ta_pcm[k], TA_FRAMES, 16, 1 + k, 22050, 0, &sb[k]) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_voice_create(a, sa[k], &va[k]) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_voice_create(b, sb[k], &vb[k]) == TABBY_SFX_OK);
	}
	/* voice 0 loops, voice 1 starts later and doesn't */
	tabby_sfx_voice_play(a, va[0], 1);
	tabby_sfx_voice_play(b, vb[0], 1);
	ta_mix(a, x, 2000, &seed1);
	ta_mix(b, y, 2000, &seed2);
	TA_CHECK(!memcmp(x, y, 2000 * 8));
	tabby_sfx_voice_play(a, va[1], 0);
	tabby_sfx_voice_play(b, vb[1], 0);
	ta_mix(a, x, 3000, &seed1);
	ta_mix(b, y, 3000, &seed2);
	TA_CHECK(!memcmp(x, y, 3000 * 8));

	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_LET_FINISH, 0) == TABBY_SFX_OK);
	tabby_sfx_voice_play(b, vb[0], 0);
	TA_CHECK(tabby_asset_idle(a, bank) == 0);
	TA_CHECK(ta_empty(ev));
	/* nothing new starts from it */
	{
		tabby_sfx_voice_id v;

		TA_CHECK(tabby_sfx_voice_create(a, sa[0], &v) == TABBY_SFX_ERR_ID);
		TA_CHECK(tabby_sfx_voice_play(a, va[0], 1) == TABBY_SFX_ERR_ID);
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], 10, 16, 1, 22050, &sa[0]) == TABBY_SFX_ERR_ID);
	}
	ta_mix(a, x, 12000, &seed1);
	ta_mix(b, y, 12000, &seed2);
	TA_CHECK(!memcmp(x, y, sizeof(x)));
	TA_CHECK(tabby_sfx_voices_playing(a) == 0);

	/* each source frame is two output frames: voice 0 is 2500 frames into
	 * its sound at the release and ends 1000 output frames later, voice 1
	 * 1500 frames in and ends after 3000; then the bank */
	{
		struct tabby_event e1, e2, e3;

		TA_CHECK(tabby_event_ring_pop(ev, &e1) && tabby_event_ring_pop(ev, &e2) && tabby_event_ring_pop(ev, &e3));
		TA_CHECK(e1.type == TABBY_EVENT_VOICE_ENDED && e2.type == TABBY_EVENT_VOICE_ENDED);
		TA_CHECK(e1.asset == bank && e2.asset == bank);
		TA_CHECK(e1.detail == TABBY_VOICE_END_FINISHED && e2.detail == TABBY_VOICE_END_FINISHED);
		TA_CHECK(e1.id == va[0] && e2.id == va[1]);
		TA_CHECK(e3.type == TABBY_EVENT_BANK_IDLE && e3.asset == bank && e3.id == bank);
		TA_CHECK(e3.bytes == TA_FRAMES * 2 + TA_FRAMES * 4);
		TA_CHECK(ta_empty(ev));
	}
	TA_CHECK(tabby_asset_idle(a, bank) == 1);

	/* the lifetime rule: after the idle event nothing reads the memory,
	 * even with the stopped voices still there and moved */
	memset(ta_pcm, 0x55, sizeof(ta_pcm));
	TA_CHECK(tabby_sfx_voice_set_position(a, va[0], 10) == TABBY_SFX_OK);
	ta_mix(a, x, 1000, &seed1);
	for (k = 0; k < 2000; k++)
		TA_CHECK(x[k] == 0);
	TA_CHECK(tabby_sfx_voice_free(a, va[0]) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_voice_free(a, va[1]) == TABBY_SFX_OK);
	TA_CHECK(ta_empty(ev));

	tabby_sfx_destroy(a);
	tabby_sfx_destroy(b);
	tabby_event_ring_destroy(ev);
	return TA_PASS;
}

/* The attenuation the fade gives at a level, worked out here from the
 * table by a plain search: the first entry at or below level/10000 */
static int32_t ta_fade_att(uint32_t level)
{
	const uint64_t target = ((uint64_t)level << 30) / 10000;
	int32_t a;

	if (level >= 10000)
		return 0;
	for (a = 0; a < TABBY_SFX_GAIN_ENTRIES; a++)
		if (tabby_sfx_gain_table[a] <= target)
			return a;
	return 10000;
}

/* FADE: the same as setting the voice's volume down every 64 frames from
 * the release, then stopping it */
static testresult_t test_fade(void)
{
	static const uint32_t lens[] = { 1, 63, 64, 65, 1000, 4410 };
	size_t l;

	ta_make_pcm();
	for (l = 0; l < ARRAY_SIZE(lens); l++) {
		const uint32_t len = lens[l];
		tabby_sfx *a = ta_pool(1), *b = ta_pool(0);
		tabby_event_ring *ev;
		tabby_asset_id bank;
		tabby_sfx_sound_id sa, sb;
		tabby_sfx_voice_id va, vb;
		static int32_t x[2 * 6000], y[2 * 6000];
		uint32_t seed = 3 + (uint32_t)l, t;
		const int32_t vol = -300;

		TA_CHECK(tabby_event_ring_create(&ev, 8, NULL) == TABBY_SFX_OK);
		tabby_sfx_set_event_ring(a, ev);
		TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], TA_FRAMES, 16, 2, 48000, &sa) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_sound_from_pcm(b, ta_pcm[0], TA_FRAMES, 16, 2, 48000, 0, &sb) == TABBY_SFX_OK);
		tabby_sfx_voice_create(a, sa, &va);
		tabby_sfx_voice_create(b, sb, &vb);
		tabby_sfx_voice_set_volume(a, va, vol);
		tabby_sfx_voice_set_volume(b, vb, vol);
		tabby_sfx_voice_play(a, va, 1);
		tabby_sfx_voice_play(b, vb, 1);
		ta_mix(a, x, 777, &seed);
		ta_mix(b, y, 777, &seed);
		TA_CHECK(!memcmp(x, y, 777 * 8));

		TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_FADE, len) == TABBY_SFX_OK);
		ta_mix(a, x, 6000, &seed);
		memset(y, 0, sizeof(y));
		for (t = 0; t < len; t += 64) {
			const uint32_t n = len - t < 64 ? len - t : 64;
			const uint32_t level = (uint32_t)(10000ull * (len - t) / len);
			int32_t v = vol - ta_fade_att(level);

			tabby_sfx_voice_set_volume(b, vb, v < -10000 ? -10000 : v);
			tabby_sfx_mix_s32(b, y + (size_t)t * 2, n);
		}
		TA_CHECK(!memcmp(x, y, sizeof(x)));
		TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, va, bank, TABBY_VOICE_END_RELEASED));
		TA_CHECK(ta_pop(ev, TABBY_EVENT_BANK_IDLE, bank, bank, 0));
		TA_CHECK(ta_empty(ev));
		TA_CHECK(tabby_asset_idle(a, bank) == 1);
		tabby_sfx_destroy(a);
		tabby_sfx_destroy(b);
		tabby_event_ring_destroy(ev);
	}

	/* a fade over a long time falls steadily, one step per 64 frames, and
	 * a voice of another sound plays through it untouched */
	{
		tabby_sfx *a = ta_pool(1);
		tabby_asset_id bank;
		tabby_sfx_sound_id s0, s1;
		tabby_sfx_voice_id v0, v1;
		static int16_t dc[64];
		static int32_t x[2 * 20000];
		uint32_t seed = 9, t;
		int32_t last = 1 << 30;
		size_t i;

		for (i = 0; i < ARRAY_SIZE(dc); i++)
			dc[i] = 10000;
		TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, dc, 64, 16, 1, TA_RATE, &s0) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_sound_from_pcm(a, dc, 64, 16, 1, TA_RATE, 0, &s1) == TABBY_SFX_OK);
		tabby_sfx_voice_create(a, s0, &v0);
		tabby_sfx_voice_create(a, s1, &v1);
		tabby_sfx_voice_set_pan(a, v1, TABBY_SFX_PAN_RIGHT);
		tabby_sfx_voice_set_pan(a, v0, TABBY_SFX_PAN_LEFT);
		tabby_sfx_voice_play(a, v0, 1);
		tabby_sfx_voice_play(a, v1, 1);
		TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_FADE, 19200) == TABBY_SFX_OK);
		ta_mix(a, x, 20000, &seed);
		for (t = 0; t < 20000; t++) {
			TA_CHECK(x[2 * t + 1] == 10000);
			TA_CHECK(x[2 * t] <= last);
			if (t % 64)
				TA_CHECK(x[2 * t] == last);
			else if (t < 19200)
				TA_CHECK(x[2 * t] < last || last == 0);
			last = x[2 * t];
		}
		TA_CHECK(x[2 * 19199] > 0 && x[2 * 19200] == 0);
		tabby_sfx_destroy(a);
	}
	return TA_PASS;
}

/* STOP: voices end inside the release call, then the bank */
static testresult_t test_stop(void)
{
	tabby_sfx *a = ta_pool(2);
	tabby_event_ring *ev;
	tabby_asset_id bank;
	tabby_sfx_sound_id s0;
	tabby_sfx_voice_id v0, v1;
	static int32_t x[2 * 500];
	uint32_t seed = 4;
	int k;

	ta_make_pcm();
	TA_CHECK(tabby_event_ring_create(&ev, 8, NULL) == TABBY_SFX_OK);
	tabby_sfx_set_event_ring(a, ev);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], TA_FRAMES, 16, 1, TA_RATE, &s0) == TABBY_SFX_OK);
	tabby_sfx_voice_create(a, s0, &v0);
	tabby_sfx_voice_create(a, s0, &v1);
	tabby_sfx_voice_play(a, v0, 1);
	tabby_sfx_voice_play(a, v1, 0);
	ta_mix(a, x, 100, &seed);
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_STOP, 0) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_voices_playing(a) == 0);
	/* both voices, in either order, then the bank */
	{
		struct tabby_event e1, e2;

		TA_CHECK(tabby_event_ring_pop(ev, &e1) && tabby_event_ring_pop(ev, &e2));
		TA_CHECK(e1.type == TABBY_EVENT_VOICE_ENDED && e2.type == TABBY_EVENT_VOICE_ENDED);
		TA_CHECK(e1.detail == TABBY_VOICE_END_RELEASED && e2.detail == TABBY_VOICE_END_RELEASED);
		TA_CHECK(e1.id != e2.id && (e1.id == v0 || e1.id == v1) && (e2.id == v0 || e2.id == v1));
	}
	TA_CHECK(ta_pop(ev, TABBY_EVENT_BANK_IDLE, bank, bank, 0));
	TA_CHECK(ta_empty(ev));
	TA_CHECK(tabby_asset_idle(a, bank) == 1);
	ta_mix(a, x, 500, &seed);
	for (k = 0; k < 1000; k++)
		TA_CHECK(x[k] == 0);
	/* a fade of 0 frames is a stop */
	{
		tabby_asset_id b2;
		tabby_sfx_sound_id s;
		tabby_sfx_voice_id v;

		TA_CHECK(tabby_sfx_bank_create(a, &b2) == TABBY_SFX_OK);
		TA_CHECK(b2 != bank);
		TA_CHECK(tabby_sfx_bank_add_sound(a, b2, ta_pcm[1], 100, 16, 1, TA_RATE, &s) == TABBY_SFX_OK);
		tabby_sfx_voice_create(a, s, &v);
		tabby_sfx_voice_play(a, v, 1);
		TA_CHECK(tabby_asset_release(a, b2, TABBY_RELEASE_FADE, 0) == TABBY_SFX_OK);
		TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, v, b2, TABBY_VOICE_END_RELEASED));
		TA_CHECK(ta_pop(ev, TABBY_EVENT_BANK_IDLE, b2, b2, 0));
	}
	tabby_sfx_destroy(a);
	tabby_event_ring_destroy(ev);
	return TA_PASS;
}

/* Release with no voices: idle at once, with the bytes; voices made and
 * stopped don't count */
static testresult_t test_no_voices(void)
{
	tabby_sfx *a = ta_pool(1);
	tabby_event_ring *ev;
	tabby_asset_id bank;
	tabby_sfx_sound_id s0, s1;
	tabby_sfx_voice_id v;
	struct tabby_event e;
	int policy;

	ta_make_pcm();
	TA_CHECK(tabby_event_ring_create(&ev, 8, NULL) == TABBY_SFX_OK);
	tabby_sfx_set_event_ring(a, ev);
	for (policy = 0; policy <= 2; policy++) {
		TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], 1000, 16, 2, TA_RATE, &s0) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[1], 333, 8, 1, TA_RATE, &s1) == TABBY_SFX_OK);
		TA_CHECK(tabby_sfx_voice_create(a, s0, &v) == TABBY_SFX_OK);
		tabby_sfx_voice_play(a, v, 0);
		tabby_sfx_voice_stop(a, v);
		TA_CHECK(tabby_asset_idle(a, bank) == 0);
		TA_CHECK(tabby_asset_release(a, bank, policy, 100) == TABBY_SFX_OK);
		TA_CHECK(tabby_asset_idle(a, bank) == 1);
		TA_CHECK(tabby_event_ring_pop(ev, &e));
		TA_CHECK(e.type == TABBY_EVENT_BANK_IDLE && e.asset == bank && e.bytes == 1000 * 4 + 333);
		TA_CHECK(ta_empty(ev));
		TA_CHECK(tabby_sfx_voice_create(a, s1, &v) == TABBY_SFX_ERR_ID);
		TA_CHECK(tabby_asset_release(a, bank, policy, 0) == TABBY_SFX_ERR_ID);
		TA_CHECK(tabby_asset_retain(a, bank) == TABBY_SFX_ERR_ID);
	}
	tabby_sfx_destroy(a);
	tabby_event_ring_destroy(ev);
	return TA_PASS;
}

/* Two holders: the first release changes nothing */
static testresult_t test_refcount(void)
{
	tabby_sfx *a = ta_pool(1), *b = ta_pool(0);
	tabby_event_ring *ev;
	tabby_asset_id bank;
	tabby_sfx_sound_id sa, sb;
	tabby_sfx_voice_id va, vb, v2;
	static int32_t x[2 * 4000], y[2 * 4000];
	uint32_t seed1 = 8, seed2 = 18;

	ta_make_pcm();
	TA_CHECK(tabby_event_ring_create(&ev, 8, NULL) == TABBY_SFX_OK);
	tabby_sfx_set_event_ring(a, ev);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_asset_retain(a, bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], TA_FRAMES, 16, 1, TA_RATE, &sa) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_sound_from_pcm(b, ta_pcm[0], TA_FRAMES, 16, 1, TA_RATE, 0, &sb) == TABBY_SFX_OK);
	tabby_sfx_voice_create(a, sa, &va);
	tabby_sfx_voice_create(b, sb, &vb);
	tabby_sfx_voice_play(a, va, 1);
	tabby_sfx_voice_play(b, vb, 1);

	/* holder one lets go with STOP: nothing happens */
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_STOP, 0) == TABBY_SFX_OK);
	TA_CHECK(tabby_asset_idle(a, bank) == 0);
	TA_CHECK(ta_empty(ev));
	TA_CHECK(tabby_sfx_voice_create(a, sa, &v2) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_voice_free(a, v2) == TABBY_SFX_OK);
	ta_mix(a, x, 4000, &seed1);
	ta_mix(b, y, 4000, &seed2);
	TA_CHECK(!memcmp(x, y, sizeof(x)));
	/* and back up to two, then both go */
	TA_CHECK(tabby_asset_retain(a, bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_STOP, 0) == TABBY_SFX_OK);
	TA_CHECK(tabby_asset_idle(a, bank) == 0);
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_STOP, 0) == TABBY_SFX_OK);
	TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, va, bank, TABBY_VOICE_END_RELEASED));
	TA_CHECK(ta_pop(ev, TABBY_EVENT_BANK_IDLE, bank, bank, 0));
	TA_CHECK(tabby_asset_idle(a, bank) == 1);
	TA_CHECK(tabby_asset_retain(a, bank) == TABBY_SFX_ERR_ID);
	tabby_sfx_destroy(a);
	tabby_sfx_destroy(b);
	tabby_event_ring_destroy(ev);
	return TA_PASS;
}

/* The order of events from a mix: plain voices ending, a bank's voice
 * ending and then its bank, and the host's own stop posting nothing but
 * the bank */
static testresult_t test_event_order(void)
{
	tabby_sfx *a = ta_pool(2);
	tabby_event_ring *ev;
	tabby_asset_id bank;
	tabby_sfx_sound_id plain, bs;
	tabby_sfx_voice_id p1, p2, b1, b2;
	static int32_t x[2 * 400];

	ta_make_pcm();
	TA_CHECK(tabby_event_ring_create(&ev, 8, NULL) == TABBY_SFX_OK);
	tabby_sfx_set_event_ring(a, ev);
	TA_CHECK(tabby_sfx_sound_from_pcm(a, ta_pcm[0], 100, 16, 1, TA_RATE, 1, &plain) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[1], 200, 16, 1, TA_RATE, &bs) == TABBY_SFX_OK);
	tabby_sfx_voice_create(a, plain, &p1);
	tabby_sfx_voice_create(a, plain, &p2);
	tabby_sfx_voice_create(a, bs, &b1);
	tabby_sfx_voice_create(a, bs, &b2);
	tabby_sfx_voice_play(a, p1, 0);
	tabby_sfx_voice_play(a, b1, 0);
	tabby_sfx_voice_play(a, b2, 1);
	tabby_sfx_mix_s32(a, x, 50);
	tabby_sfx_voice_play(a, p2, 0);       /* ends at 150 */
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_LET_FINISH, 0) == TABBY_SFX_OK);
	tabby_sfx_mix_s32(a, x, 99);          /* to 149: p1 ends at 100 */
	TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, p1, 0, TABBY_VOICE_END_FINISHED));
	TA_CHECK(ta_empty(ev));
	tabby_sfx_mix_s32(a, x, 1);           /* p2 ends */
	TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, p2, 0, TABBY_VOICE_END_FINISHED));
	TA_CHECK(tabby_sfx_voice_stop(a, b2) == TABBY_SFX_OK); /* the host's own stop */
	TA_CHECK(ta_empty(ev));
	tabby_sfx_mix_s32(a, x, 400);         /* b1 ends at 200, then the bank */
	TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, b1, bank, TABBY_VOICE_END_FINISHED));
	TA_CHECK(ta_pop(ev, TABBY_EVENT_BANK_IDLE, bank, bank, 0));
	TA_CHECK(ta_empty(ev));
	tabby_sfx_destroy(a);
	tabby_event_ring_destroy(ev);

	/* a full ring drops and counts */
	{
		tabby_sfx *c = ta_pool(1);
		tabby_sfx_voice_id v[5];
		int k;

		TA_CHECK(tabby_event_ring_create(&ev, 2, NULL) == TABBY_SFX_OK);
		tabby_sfx_set_event_ring(c, ev);
		TA_CHECK(tabby_sfx_sound_from_pcm(c, ta_pcm[0], 10, 16, 1, TA_RATE, 1, &plain) == TABBY_SFX_OK);
		for (k = 0; k < 5; k++) {
			tabby_sfx_voice_create(c, plain, &v[k]);
			tabby_sfx_voice_play(c, v[k], 0);
		}
		tabby_sfx_mix_s32(c, x, 20);
		TA_CHECK(tabby_event_ring_dropped(ev) == 3);
		TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, 0, 0, TABBY_VOICE_END_FINISHED));
		TA_CHECK(ta_pop(ev, TABBY_EVENT_VOICE_ENDED, 0, 0, TABBY_VOICE_END_FINISHED));
		TA_CHECK(ta_empty(ev));
		tabby_sfx_destroy(c);
		tabby_event_ring_destroy(ev);
	}
	return TA_PASS;
}

static testresult_t test_arguments(void)
{
	tabby_sfx *none = ta_pool(0), *a = ta_pool(2);
	tabby_asset_id bank, b2, b3;
	tabby_sfx_sound_id s;
	tabby_event_ring *ev;

	ta_make_pcm();
	TA_CHECK(tabby_sfx_bank_create(none, &bank) == TABBY_SFX_ERR_ARGUMENT && bank == TABBY_ASSET_NONE);
	TA_CHECK(tabby_sfx_bank_create(NULL, &bank) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_sfx_bank_create(a, NULL) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_sfx_bank_create(a, &bank) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_create(a, &b2) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_bank_create(a, &b3) == TABBY_SFX_ERR_FULL);
	TA_CHECK(tabby_sfx_bank_add_sound(a, 0x12345, ta_pcm[0], 10, 16, 1, TA_RATE, &s) == TABBY_SFX_ERR_ID);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], 10, 12, 1, TA_RATE, &s) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, (const char *)ta_pcm[0] + 1, 10, 16, 1, TA_RATE, &s)
		== TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_sfx_bank_add_sound(a, bank, ta_pcm[0], 10, 16, 1, TA_RATE, &s) == TABBY_SFX_OK);
	TA_CHECK(tabby_sfx_sound_free(a, s) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_release(a, bank, 3, 0) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_release(a, bank, -1, 0) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_release(NULL, bank, 0, 0) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_retain(a, 0) == TABBY_SFX_ERR_ID);
	TA_CHECK(tabby_asset_idle(a, 0) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_idle(a, 99) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_asset_idle(a, bank) == 0);
	TA_CHECK(tabby_asset_release(a, bank, TABBY_RELEASE_STOP, 0) == TABBY_SFX_OK);
	/* the slot comes back with a new handle */
	TA_CHECK(tabby_sfx_bank_create(a, &b3) == TABBY_SFX_OK && b3 != bank);
	TA_CHECK(tabby_asset_idle(a, bank) == 1 && tabby_asset_idle(a, b3) == 0);

	TA_CHECK(tabby_event_ring_create(&ev, 70000, NULL) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_event_ring_create(NULL, 4, NULL) == TABBY_SFX_ERR_ARGUMENT);
	TA_CHECK(tabby_event_ring_pop(NULL, NULL) == 0);
	TA_CHECK(tabby_sfx_set_event_ring(NULL, NULL) == TABBY_SFX_ERR_ARGUMENT);
	tabby_event_ring_destroy(NULL);

	/* banks off by default: an older options struct gets none */
	{
		struct tabby_sfx_options opt;
		tabby_sfx *c;

		tabby_sfx_options_default(&opt);
		TA_CHECK(opt.max_banks == 0);
		opt.max_banks = 65536;
		TA_CHECK(tabby_sfx_create(&c, &opt) == TABBY_SFX_ERR_ARGUMENT);
	}
	tabby_sfx_destroy(none);
	tabby_sfx_destroy(a);
	return TA_PASS;
}

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} ta_cases[] = {
	{ "same_output", test_same_output },
	{ "let_finish", test_let_finish },
	{ "fade", test_fade },
	{ "stop", test_stop },
	{ "no_voices", test_no_voices },
	{ "refcount", test_refcount },
	{ "event_order", test_event_order },
	{ "arguments", test_arguments },
};

static int ta_run(size_t k)
{
	testresult_t t = ta_cases[k].fn();
	printf("%s  %s\n", t == TA_PASS ? "ok  " : "FAIL", ta_cases[k].name);
	fflush(stdout);
	return t == TA_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(ta_cases); k++)
			fails += ta_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(ta_cases); k++)
			if (!strcmp(argv[a], ta_cases[k].name))
				break;
		if (k == ARRAY_SIZE(ta_cases)) {
			fprintf(stderr, "asset-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += ta_run(k);
	}
	return fails ? 1 : 0;
}
