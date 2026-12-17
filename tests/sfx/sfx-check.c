/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby-sfx-check: plays a fixed scene through the effects pool API
 * (include/tabby/sfx.h) at 22050, 44100 and 48000 Hz and prints a hash of
 * each mix, plus the voices' status at a few points. Each scene is mixed
 * twice, once in 512-frame blocks and once in blocks of random sizes, and
 * the two have to match.
 *
 *   tabby-sfx-check [-o FILE.wav]
 *
 * The output is the same on every platform, so a program that embeds the
 * pool can run this (or its main() under another name) on its target and
 * compare the lines with the ones in docs/sfx-api.md. With -o it also
 * writes the 44100 Hz mix as a 16-bit WAV, clipped, to listen to.
 *
 * The scene's sounds are made with integer arithmetic only, so they don't
 * depend on the platform's libm either. It exits 0 if both mixes of every
 * scene agree. */

#include "tabby/sfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECONDS 3

static uint32_t rng_state;

static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

/* ------------------------------------------------------------------------ */
/* the sounds */

static uint8_t blip[2205];        /* 8-bit mono, 11025 Hz: a falling square */
static int16_t pad[22050 * 2];    /* 16-bit stereo, 22050 Hz: triangles, loops */
static int16_t noise[4410];       /* 16-bit mono, 44100 Hz: a decaying burst */
static uint8_t buzz[800 * 2];     /* 8-bit stereo, 8000 Hz: saws, loops */

static void make_sounds(void)
{
	uint32_t i;

	for (i = 0; i < 2205; i++) {
		uint32_t period = 20 + i / 40;
		int level = 100 - (int)(i * 90 / 2205);

		blip[i] = (uint8_t)(128 + (((i % period) < period / 2) ? level : -level));
	}
	for (i = 0; i < 22050; i++) {
		/* 220 Hz on the left and 330 Hz on the right: whole cycles in a
		 * second, so the loop is seamless */
		int32_t pl = (int32_t)((i * 220 * 4) % 22050);
		int32_t pr = (int32_t)((i * 330 * 4) % 22050);

		pl = (pl < 11025) ? pl - 5512 : 16537 - pl;
		pr = (pr < 11025) ? pr - 5512 : 16537 - pr;
		pad[2 * i] = (int16_t)(pl * 3);
		pad[2 * i + 1] = (int16_t)(pr * 3);
	}
	rng_state = 1;
	for (i = 0; i < 4410; i++)
		noise[i] = (int16_t)((int32_t)(int16_t)rng() * (int32_t)(4410 - i) / 4410);
	for (i = 0; i < 800; i++) {
		buzz[2 * i] = (uint8_t)((i * 256 / 40) & 0xff);
		buzz[2 * i + 1] = (uint8_t)(255 - ((i * 256 / 50) & 0xff));
	}
}

/* ------------------------------------------------------------------------ */
/* the scene: things that happen at times in milliseconds */

enum { PLAY, PLAY_LOOP, STOP, VOLUME, PAN, FREQUENCY, POSITION, FREE_SOUND, FREE_VOICE, STATUS };

struct event {
	uint32_t ms;
	int voice;
	int what;
	int32_t value;
};

/* voices 0-2 play the blip (one original and two duplicates), 3 the pad, 4
 * the noise, 5 the buzz */
static const int voice_sound[6] = { 0, 0, 0, 1, 2, 3 };

static const struct event scene[] = {
	{ 0, 3, VOLUME, -1200 },
	{ 0, 3, PLAY_LOOP, 0 },
	{ 0, 0, PLAY, 0 },
	{ 100, 1, PAN, -3000 },
	{ 100, 1, FREQUENCY, 16000 },
	{ 100, 1, PLAY, 0 },
	{ 150, 4, PLAY, 0 },
	{ 200, 2, PAN, 2500 },
	{ 200, 2, VOLUME, -600 },
	{ 200, 2, PLAY, 0 },
	{ 250, 0, STATUS, 0 },
	{ 250, 1, STATUS, 0 },
	{ 300, 3, PAN, -2000 },
	{ 400, 3, PAN, 2000 },
	{ 450, 0, FREE_SOUND, 0 },
	{ 500, 5, VOLUME, -1800 },
	{ 500, 5, FREQUENCY, 12345 },
	{ 500, 5, PLAY_LOOP, 0 },
	{ 600, 0, PLAY, 0 },
	{ 700, 3, FREQUENCY, 29000 },
	{ 800, 5, STOP, 0 },
	{ 800, 5, STATUS, 0 },
	{ 900, 5, PLAY_LOOP, 0 },
	{ 1000, 4, POSITION, 2000 },
	{ 1000, 4, PLAY, 0 },
	{ 1100, 3, VOLUME, -2400 },
	{ 1200, 5, PAN, -10000 },
	{ 1300, 1, POSITION, 100 },
	{ 1300, 1, FREQUENCY, 0 },
	{ 1300, 1, PLAY_LOOP, 0 },
	{ 1500, 1, PLAY, 0 },
	{ 1500, 3, STATUS, 0 },
	{ 1500, 1, STATUS, 0 },
	{ 1700, 2, FREE_VOICE, 0 },
	{ 1800, 5, FREQUENCY, 199000 },
	{ 2000, 3, FREQUENCY, 0 },
	{ 2000, 5, STATUS, 0 },
	{ 2200, 3, PLAY, 0 },
	{ 2400, 5, VOLUME, -10000 },
	{ 2500, 4, STATUS, 0 },
	{ 2999, 3, STATUS, 0 },
	{ 2999, 5, STATUS, 0 },
};

#define NUM_EVENTS (sizeof(scene) / sizeof(scene[0]))

static uint64_t fnv1a(uint64_t h, const int32_t *data, size_t n)
{
	size_t i;
	int b;

	for (i = 0; i < n; i++) {
		uint32_t v = (uint32_t)data[i];

		for (b = 0; b < 4; b++) {
			h ^= (v >> (8 * b)) & 0xff;
			h *= UINT64_C(0x100000001b3);
		}
	}
	return h;
}

/* Mixes the scene at rate into acc (SECONDS seconds, stereo), in blocks of
 * block frames or, with block 0, of random sizes. Status lines go to
 * report if it isn't NULL. Returns 0 if any call failed. */
static int run(uint32_t rate, uint32_t block, int32_t *acc, FILE *report)
{
	struct tabby_sfx_options opt;
	tabby_sfx *s;
	tabby_sfx_sound_id sounds[4];
	tabby_sfx_voice_id voices[6];
	uint32_t total = rate * SECONDS, done = 0;
	size_t e = 0;
	int i, ok = 1;

	tabby_sfx_options_default(&opt);
	opt.rate = rate;
	opt.max_sounds = 4;
	opt.max_voices = 8;
	if (tabby_sfx_create(&s, &opt) != TABBY_SFX_OK)
		return 0;

	ok &= tabby_sfx_sound_from_pcm(s, blip, 2205, 8, 1, 11025, 0, &sounds[0]) == TABBY_SFX_OK;
	ok &= tabby_sfx_sound_from_pcm(s, pad, 22050, 16, 2, 22050, 0, &sounds[1]) == TABBY_SFX_OK;
	ok &= tabby_sfx_sound_from_pcm(s, noise, 4410, 16, 1, 44100, 1, &sounds[2]) == TABBY_SFX_OK;
	ok &= tabby_sfx_sound_from_pcm(s, buzz, 800, 8, 2, 8000, 1, &sounds[3]) == TABBY_SFX_OK;
	for (i = 0; ok && i < 6; i++)
		ok &= tabby_sfx_voice_create(s, sounds[voice_sound[i]], &voices[i]) == TABBY_SFX_OK;
	if (!ok) {
		tabby_sfx_destroy(s);
		return 0;
	}

	memset(acc, 0, (size_t)total * 2 * sizeof(int32_t));
	rng_state = 77;
	while (done < total) {
		uint32_t next = total, len;

		for (; e < NUM_EVENTS; e++) {
			const struct event *ev = &scene[e];
			uint32_t at = (uint32_t)((uint64_t)ev->ms * rate / 1000);
			tabby_sfx_voice_id v = voices[ev->voice];
			uint32_t frame;
			int st;

			if (at > done) {
				next = at;
				break;
			}
			switch (ev->what) {
			case PLAY: ok &= tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_OK; break;
			case PLAY_LOOP: ok &= tabby_sfx_voice_play(s, v, 1) == TABBY_SFX_OK; break;
			case STOP: ok &= tabby_sfx_voice_stop(s, v) == TABBY_SFX_OK; break;
			case VOLUME: ok &= tabby_sfx_voice_set_volume(s, v, ev->value) == TABBY_SFX_OK; break;
			case PAN: ok &= tabby_sfx_voice_set_pan(s, v, ev->value) == TABBY_SFX_OK; break;
			case FREQUENCY: ok &= tabby_sfx_voice_set_frequency(s, v, (uint32_t)ev->value) == TABBY_SFX_OK; break;
			case POSITION: ok &= tabby_sfx_voice_set_position(s, v, (uint32_t)ev->value) == TABBY_SFX_OK; break;
			case FREE_SOUND:
				ok &= tabby_sfx_sound_free(s, sounds[voice_sound[ev->voice]]) == TABBY_SFX_OK;
				break;
			case FREE_VOICE:
				ok &= tabby_sfx_voice_free(s, v) == TABBY_SFX_OK;
				/* and the freed ID is refused from now on */
				ok &= tabby_sfx_voice_play(s, v, 0) == TABBY_SFX_ERR_ID;
				break;
			case STATUS:
				st = tabby_sfx_voice_status(s, v, &frame);
				if (report)
					fprintf(report, "  %4lu ms voice %d: %s frame %lu\n", (unsigned long)ev->ms, ev->voice,
						st < 0 ? "error" : (st & TABBY_SFX_STATUS_LOOPING) ? "looping"
						: st ? "playing" : "stopped", (unsigned long)frame);
				break;
			}
		}
		while (done < next) {
			len = next - done;
			if (block)
				len = len < block ? len : block;
			else if (len > 1)
				len = 1 + rng() % (len < 1500 ? len : 1500);
			ok &= tabby_sfx_mix_s32(s, acc + (size_t)done * 2, len) == TABBY_SFX_OK;
			done += len;
		}
	}
	if (report)
		fprintf(report, "  voices playing at the end: %lu\n", (unsigned long)tabby_sfx_voices_playing(s));
	tabby_sfx_destroy(s);
	return ok;
}

static void put_le(FILE *f, uint32_t v, int bytes)
{
	int i;

	for (i = 0; i < bytes; i++)
		fputc((int)((v >> (8 * i)) & 0xff), f);
}

static int write_wav(const char *name, const int32_t *acc, uint32_t frames, uint32_t rate)
{
	FILE *f = fopen(name, "wb");
	uint32_t i;

	if (!f)
		return 0;
	fwrite("RIFF", 1, 4, f);
	put_le(f, 36 + frames * 4, 4);
	fwrite("WAVEfmt ", 1, 8, f);
	put_le(f, 16, 4);
	put_le(f, 1, 2);
	put_le(f, 2, 2);
	put_le(f, rate, 4);
	put_le(f, rate * 4, 4);
	put_le(f, 4, 2);
	put_le(f, 16, 2);
	fwrite("data", 1, 4, f);
	put_le(f, frames * 4, 4);
	for (i = 0; i < frames * 2; i++) {
		int32_t v = acc[i];

		v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
		put_le(f, (uint32_t)v, 2);
	}
	return fclose(f) == 0;
}

int main(int argc, char **argv)
{
	static const uint32_t rates[3] = { 22050, 44100, 48000 };
	const char *wav = NULL;
	int32_t *a, *b;
	int r, status = 0;

	if (argc == 3 && strcmp(argv[1], "-o") == 0) {
		wav = argv[2];
	} else if (argc != 1) {
		fprintf(stderr, "usage: %s [-o FILE.wav]\n", argv[0]);
		return 2;
	}

	make_sounds();
	a = malloc((size_t)48000 * SECONDS * 2 * sizeof(int32_t));
	b = malloc((size_t)48000 * SECONDS * 2 * sizeof(int32_t));
	if (!a || !b) {
		fprintf(stderr, "out of memory\n");
		return 1;
	}

	for (r = 0; r < 3; r++) {
		uint32_t frames = rates[r] * SECONDS, i;
		int32_t peak = 0;

		printf("rate %lu\n", (unsigned long)rates[r]);
		if (!run(rates[r], 512, a, stdout) || !run(rates[r], 0, b, NULL)) {
			printf("  FAIL: a call returned an error\n");
			status = 1;
			continue;
		}
		for (i = 0; i < frames * 2; i++) {
			int32_t v = a[i] < 0 ? -a[i] : a[i];

			peak = v > peak ? v : peak;
		}
		printf("  frames %lu, peak %ld, hash %016llx\n", (unsigned long)frames, (long)peak,
			(unsigned long long)fnv1a(UINT64_C(0xcbf29ce484222325), a, (size_t)frames * 2));
		if (memcmp(a, b, (size_t)frames * 2 * sizeof(int32_t)) == 0) {
			printf("  random block sizes: same\n");
		} else {
			printf("  FAIL: random block sizes give a different mix\n");
			status = 1;
		}
		if (wav && rates[r] == 44100 && !write_wav(wav, a, frames, rates[r])) {
			fprintf(stderr, "couldn't write %s\n", wav);
			status = 1;
		}
	}
	printf(status ? "FAIL\n" : "DONE\n");
	free(a);
	free(b);
	return status;
}
