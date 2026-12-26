/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests for budgeted decoding, the MP3 length scan, the WAV cache header
 * and format detection behind an ID3v2 tag (include/tabby/decode.h).
 *
 *   step-test [case...]
 *
 * With no arguments every case runs; otherwise only the named ones. Every
 * check compares with tabby_decode() on the same bytes, which tests/decode
 * checks against independent expectations and frozen hashes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/decode.h"
#include "tabby/stream.h"

#include "decode-vectors.h"
#include "flac-vectors.h"
#include "floor0-vectors.h"
#include "../stream/stream-vectors.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef enum { TS_PASS, TS_FAIL } testresult_t;

#define TS_CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return TS_FAIL; \
		} \
	} while (0)

#define TS_CHECK_MSG(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s: ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			return TS_FAIL; \
		} \
	} while (0)

static uint32_t ts_rand(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* ------------------------------------------------------------------------ */
/* files */

struct ts_file {
	const char *name;
	const uint8_t *d;
	size_t n;
	int mp3;
};

static struct ts_file ts_files[40];
static size_t ts_nfiles;
static uint8_t *ts_built[8];

static void ts_add(const char *name, const uint8_t *d, size_t n, int mp3)
{
	ts_files[ts_nfiles].name = name;
	ts_files[ts_nfiles].d = d;
	ts_files[ts_nfiles].n = n;
	ts_files[ts_nfiles].mp3 = mp3;
	ts_nfiles++;
}

/* A 16-bit WAV cache file of seeded noise, written with the library's own
 * header */
static uint8_t *ts_cache_wav(uint32_t frames, int channels, uint32_t rate, uint32_t seed, size_t *n)
{
	const size_t samples = (size_t)frames * channels;
	uint8_t *d = malloc(44 + samples * 2);
	size_t i;

	if (tabby_decode_write_wav_header(d, frames, channels, rate) != TABBY_DECODE_OK)
		abort();
	for (i = 0; i < samples; i++) {
		uint32_t v = ts_rand(&seed);
		d[44 + 2 * i] = (uint8_t)v;
		d[44 + 2 * i + 1] = (uint8_t)(v >> 8);
	}
	*n = 44 + samples * 2;
	return d;
}

/* A big-endian 24-bit AU file of seeded noise */
static uint8_t *ts_au(uint32_t frames, int channels, uint32_t rate, uint32_t seed, size_t *n)
{
	const size_t bytes = (size_t)frames * channels * 3;
	uint8_t *d = malloc(28 + bytes);
	const uint32_t hdr[6] = { 0x2e736e64u, 28, (uint32_t)bytes, 4, rate, (uint32_t)channels };
	size_t i;
	int k;

	for (k = 0; k < 6; k++) {
		d[4 * k] = (uint8_t)(hdr[k] >> 24);
		d[4 * k + 1] = (uint8_t)(hdr[k] >> 16);
		d[4 * k + 2] = (uint8_t)(hdr[k] >> 8);
		d[4 * k + 3] = (uint8_t)hdr[k];
	}
	memset(d + 24, 0, 4);
	for (i = 0; i < bytes; i++)
		d[28 + i] = (uint8_t)ts_rand(&seed);
	*n = 28 + bytes;
	return d;
}

/* A mono 16-bit WAV of seeded noise with a chunk of 33 bytes between the format and the data, without
 * the pad byte the chunk should have */
static uint8_t *ts_wav_no_pad(uint32_t frames, uint32_t seed, size_t *n)
{
	static const char extra[] = "dep !\0\0\0" "a chunk without the pad byte here";
	const size_t more = sizeof(extra) - 1;
	uint8_t head[TABBY_DECODE_WAV_HEADER_BYTES], *d;
	uint32_t i, riff;

	*n = sizeof(head) + more + (size_t)frames * 2;
	d = malloc(*n);
	if (!d || tabby_decode_write_wav_header(head, frames, 1, 22050) != TABBY_DECODE_OK)
		abort();
	memcpy(d, head, 36);
	memcpy(d + 36, extra, more);
	memcpy(d + 36 + more, head + 36, 8);
	riff = (uint32_t)*n - 8;
	for (i = 0; i < 4; i++)
		d[4 + i] = (uint8_t)(riff >> (8 * i));
	for (i = 0; i < 2 * frames; i++)
		d[sizeof(head) + more + i] = (uint8_t)ts_rand(&seed);
	return d;
}

static void ts_make_files(void)
{
	size_t k, n;

	if (ts_nfiles)
		return;
	ts_built[0] = ts_cache_wav(20011, 2, 22050, 1, &n);
	ts_add("wav_cache_st", ts_built[0], n, 0);
	ts_built[1] = ts_cache_wav(3000, 1, 44100, 2, &n);
	ts_add("wav_cache_mono", ts_built[1], n, 0);
	ts_built[2] = ts_au(5000, 2, 8000, 3, &n);
	ts_add("au_s24", ts_built[2], n, 0);
	ts_built[3] = ts_wav_no_pad(3001, 5, &n);
	ts_add("wav_no_pad", ts_built[3], n, 0);
	ts_add("cbr_mono", tdv_cbr_mono, sizeof(tdv_cbr_mono), 1);
	ts_add("vbr_stereo", tdv_vbr_stereo, sizeof(tdv_vbr_stereo), 1);
	ts_add("vorbis_stereo", tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo), 0);
	ts_add("mp3_8k", tsv_mp3_8k, sizeof(tsv_mp3_8k), 1);
	ts_add("mp3_stereo", tsv_mp3_stereo, sizeof(tsv_mp3_stereo), 1);
	ts_add("mp3_notag", tsv_mp3_notag, sizeof(tsv_mp3_notag), 1);
	ts_add("mp3_lowrate", tsv_mp3_lowrate, sizeof(tsv_mp3_lowrate), 1);
	ts_add("vorbis_pages", tsv_vorbis_pages, sizeof(tsv_vorbis_pages), 0);
	ts_add("vorbis_split", tsv_vorbis_split, sizeof(tsv_vorbis_split), 0);
	for (k = 0; k < ARRAY_SIZE(f0v_vectors); k++)
		ts_add(f0v_vectors[k].name, f0v_vectors[k].data, f0v_vectors[k].size, 0);
	for (k = 0; k < ARRAY_SIZE(tdf_vectors); k++)
		ts_add(tdf_vectors[k].name, tdf_vectors[k].data, tdf_vectors[k].size, 0);
}

/* ------------------------------------------------------------------------ */
/* an io over memory that returns random short reads */

struct ts_io {
	const uint8_t *d;
	size_t n;
	uint64_t pos;
	uint32_t seed;
	uint64_t bytes;  /* read so far */
};

static size_t ts_io_read(void *user, void *buf, size_t size)
{
	struct ts_io *io = user;
	size_t n;

	if (io->pos >= io->n)
		return 0;
	n = io->n - (size_t)io->pos;
	if (n > size)
		n = size;
	if (io->seed && n > 1)
		n = 1 + ts_rand(&io->seed) % n;
	memcpy(buf, io->d + io->pos, n);
	io->pos += n;
	io->bytes += n;
	return n;
}

static int ts_io_seek(void *user, uint64_t offset)
{
	struct ts_io *io = user;

	io->pos = offset;
	return 0;
}

/* A source on d: memory, or an io with short reads (io and dio are filled
 * in) */
static void ts_source(struct tabby_decode_source *src, const uint8_t *d, size_t n, int use_io,
	struct ts_io *io, struct tabby_decode_io *dio, uint32_t seed)
{
	memset(src, 0, sizeof(*src));
	src->size = n;
	if (!use_io) {
		src->data = d;
		return;
	}
	memset(io, 0, sizeof(*io));
	io->d = d;
	io->n = n;
	io->seed = seed | 1;
	dio->read = ts_io_read;
	dio->seek = ts_io_seek;
	dio->user = io;
	src->io = dio;
}

static void ts_options(struct tabby_decode_options *opt, int rounding, int trim)
{
	tabby_decode_options_default(opt);
	opt->outputs = TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32;
	opt->rounding = rounding;
	opt->mp3_trim = trim;
}

/* Runs a step decode to the end with random budgets (0 to 5000 frames).
 * Returns the last code; *steps is the number of calls. */
static int ts_run_steps(struct tabby_decode_ctx *ctx, uint32_t *seed, unsigned *steps)
{
	int done = 0, e = TABBY_DECODE_OK;

	*steps = 0;
	while (!done) {
		const uint32_t r = ts_rand(seed);
		const uint32_t budget = (r & 3) == 0 ? 0 : (r & 3) == 1 ? 1 : (r >> 8) % 5000;

		e = tabby_decode_step(ctx, budget, &done);
		(*steps)++;
		if (*steps > 10000000)
			return -100;
	}
	return e;
}

/* ------------------------------------------------------------------------ */
/* the step decoder gives tabby_decode()'s bytes */

static testresult_t test_step_equal(void)
{
	size_t f;
	uint32_t seed = 0x5eed2001;

	ts_make_files();
	for (f = 0; f < ts_nfiles; f++) {
		const struct ts_file *tf = &ts_files[f];
		int rounding, trim, use_io, outputs;

		for (rounding = 0; rounding <= 1; rounding++) {
			for (trim = 1; trim >= 0; trim--) {
				struct tabby_decode_options opt;
				struct tabby_pcm pcm;
				struct tabby_decode_info info;

				ts_options(&opt, rounding, trim);
				TS_CHECK(tabby_decode(tf->d, tf->n, &opt, &pcm) == TABBY_DECODE_OK);
				TS_CHECK(tabby_decode_probe(tf->d, tf->n, &opt, &info) == TABBY_DECODE_OK);
				TS_CHECK_MSG(!info.frames_exact || info.frames == pcm.frames, "%s trim %d: probe %lu, decode %lu",
					tf->name, trim, (unsigned long)info.frames, (unsigned long)pcm.frames);

				for (use_io = 0; use_io <= 1; use_io++) {
					for (outputs = 1; outputs <= 3; outputs++) {
						struct tabby_decode_source src;
						struct tabby_decode_io dio;
						struct ts_io io;
						struct tabby_decode_dest dest;
						struct tabby_decode_ctx ctx;
						struct tabby_decode_result res;
						struct tabby_decode_info pinfo;
						/* an inexact length gets room to spare */
						const uint32_t room = info.frames_exact ? info.frames : pcm.frames + 777;
						unsigned steps;
						int e;

						ts_source(&src, tf->d, tf->n, use_io, &io, &dio, ts_rand(&seed));
						TS_CHECK(tabby_decode_probe_source(&src, &opt, &pinfo) == TABBY_DECODE_OK);
						TS_CHECK(!memcmp(&pinfo, &info, sizeof(info)));
						ts_source(&src, tf->d, tf->n, use_io, &io, &dio, ts_rand(&seed));

						memset(&dest, 0, sizeof(dest));
						dest.frames = room;
						dest.channels = info.channels;
						if (outputs & 1)
							dest.s16 = malloc((size_t)room * info.channels * 2 + 2);
						if (outputs & 2)
							dest.f32 = malloc((size_t)room * info.channels * 4 + 4);
						TS_CHECK(tabby_decode_begin(&ctx, &src, &opt, &dest) == TABBY_DECODE_OK);
						e = ts_run_steps(&ctx, &seed, &steps);
						tabby_decode_end(&ctx, &res);
						TS_CHECK_MSG(e == TABBY_DECODE_OK, "%s: %s", tf->name, tabby_decode_error_string(e));
						TS_CHECK_MSG(res.frames == pcm.frames, "%s rounding %d trim %d io %d: %lu frames, decode %lu",
							tf->name, rounding, trim, use_io, (unsigned long)res.frames, (unsigned long)pcm.frames);
						TS_CHECK(res.format == pcm.format && res.codec == pcm.codec);
						TS_CHECK(res.channels == pcm.channels && res.rate == pcm.rate);
						TS_CHECK(res.truncated == pcm.truncated && res.has_loop == pcm.has_loop);
						TS_CHECK(!res.has_loop || (res.loop_start == pcm.loop_start && res.loop_end == pcm.loop_end
							&& res.loop_type == pcm.loop_type));
						if (dest.s16)
							TS_CHECK_MSG(!memcmp(dest.s16, pcm.s16, (size_t)pcm.frames * pcm.channels * 2),
								"%s rounding %d trim %d io %d: s16 differs", tf->name, rounding, trim, use_io);
						if (dest.f32)
							TS_CHECK_MSG(!memcmp(dest.f32, pcm.f32, (size_t)pcm.frames * pcm.channels * 4),
								"%s rounding %d trim %d io %d: f32 differs", tf->name, rounding, trim, use_io);
						free(dest.s16);
						free(dest.f32);
					}
				}
				tabby_decode_free(&pcm);
			}
		}
	}
	return TS_PASS;
}

/* A step makes at least one unit and stops once it has the budget: with a
 * budget of 1 every call but the last adds something, and no call adds
 * more than the budget plus one unit */
static testresult_t test_step_budget(void)
{
	size_t f;

	ts_make_files();
	for (f = 0; f < ts_nfiles; f++) {
		const struct ts_file *tf = &ts_files[f];
		struct tabby_decode_source src;
		struct tabby_decode_dest dest;
		struct tabby_decode_ctx ctx;
		struct tabby_pcm pcm;
		uint32_t budget;

		TS_CHECK(tabby_decode(tf->d, tf->n, NULL, &pcm) == TABBY_DECODE_OK);
		memset(&src, 0, sizeof(src));
		src.data = tf->d;
		src.size = tf->n;
		memset(&dest, 0, sizeof(dest));
		dest.frames = pcm.frames + 5000;
		dest.channels = pcm.channels;
		dest.s16 = malloc((size_t)dest.frames * pcm.channels * 2);

		for (budget = 0; budget <= 3000; budget = budget * 7 + 1) {
			uint32_t last = 0;
			int done = 0;

			TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_OK);
			TS_CHECK(tabby_decode_frames_written(&ctx) == 0);
			while (!done) {
				uint32_t now;

				TS_CHECK(tabby_decode_step(&ctx, budget, &done) == TABBY_DECODE_OK);
				now = tabby_decode_frames_written(&ctx);
				/* a unit is at most 4096 frames (FLAC); MP3 frames and
				 * Vorbis packets are smaller */
				TS_CHECK_MSG(now - last <= budget + 4096, "%s: %lu frames in one step", tf->name,
					(unsigned long)(now - last));
				/* below the budget only at the end; with budget 0 it
				 * may make nothing (an MP3 frame dropped by the trim) */
				TS_CHECK_MSG(now - last >= budget || done, "%s: %lu frames for budget %lu", tf->name,
					(unsigned long)(now - last), (unsigned long)budget);
				last = now;
			}
			TS_CHECK(last == pcm.frames);
			tabby_decode_end(&ctx, NULL);
		}
		free(dest.s16);
		tabby_decode_free(&pcm);
	}
	return TS_PASS;
}

/* A destination shorter than the file fills up and then reports the length
 * error; one exactly the size of the result is enough */
static testresult_t test_step_dest(void)
{
	size_t f;
	uint32_t seed = 0x5eed2003;

	ts_make_files();
	for (f = 0; f < ts_nfiles; f++) {
		const struct ts_file *tf = &ts_files[f];
		struct tabby_decode_source src;
		struct tabby_decode_dest dest;
		struct tabby_decode_ctx ctx;
		struct tabby_decode_result res;
		struct tabby_pcm pcm;
		unsigned steps;
		uint32_t short_by;

		TS_CHECK(tabby_decode(tf->d, tf->n, NULL, &pcm) == TABBY_DECODE_OK);
		memset(&src, 0, sizeof(src));
		src.data = tf->d;
		src.size = tf->n;
		for (short_by = 0; short_by <= 2; short_by++) {
			const uint32_t cut = short_by == 0 ? 0 : short_by == 1 ? 1 : pcm.frames / 2;

			memset(&dest, 0, sizeof(dest));
			dest.frames = pcm.frames - cut;
			dest.channels = pcm.channels;
			dest.s16 = malloc((size_t)pcm.frames * pcm.channels * 2);
			TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_OK);
			TS_CHECK(ts_run_steps(&ctx, &seed, &steps) == (cut ? TABBY_DECODE_ERR_TOO_LONG : TABBY_DECODE_OK));
			tabby_decode_end(&ctx, &res);
			TS_CHECK(res.frames == dest.frames);
			TS_CHECK(!memcmp(dest.s16, pcm.s16, (size_t)dest.frames * pcm.channels * 2));
			free(dest.s16);
		}
		tabby_decode_free(&pcm);
	}
	return TS_PASS;
}

static testresult_t test_step_arguments(void)
{
	struct tabby_decode_source src;
	struct tabby_decode_dest dest;
	struct tabby_decode_ctx ctx;
	struct tabby_decode_result res;
	int16_t buf[64];
	int done = 7;

	memset(&src, 0, sizeof(src));
	memset(&dest, 0, sizeof(dest));
	TS_CHECK(tabby_decode_begin(NULL, &src, NULL, &dest) == TABBY_DECODE_ERR_ARGUMENT);
	TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_ERR_ARGUMENT);
	TS_CHECK(tabby_decode_step(&ctx, 10, &done) == TABBY_DECODE_ERR_ARGUMENT && done == 1);
	tabby_decode_end(&ctx, &res);
	tabby_decode_end(&ctx, &res);
	TS_CHECK(tabby_decode_step(&ctx, 10, &done) == TABBY_DECODE_ERR_ARGUMENT);

	dest.s16 = buf;
	dest.frames = 32;
	dest.channels = 2;
	TS_CHECK(tabby_decode_begin(&ctx, NULL, NULL, &dest) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_end(&ctx, NULL);
	TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_ERR_ARGUMENT); /* no data, no io */
	tabby_decode_end(&ctx, NULL);
	src.data = tdv_cbr_mono;
	src.size = sizeof(tdv_cbr_mono);
	TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_ERR_ARGUMENT); /* mono into stereo */
	tabby_decode_end(&ctx, NULL);
	src.data = "not audio at all";
	src.size = 16;
	TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_ERR_FORMAT);
	tabby_decode_end(&ctx, NULL);
	TS_CHECK(tabby_decode_step(NULL, 1, &done) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_end(NULL, NULL);

	/* the WAV header's refusals */
	{
		uint8_t h[44];

		TS_CHECK(tabby_decode_write_wav_header(NULL, 1, 1, 44100) == TABBY_DECODE_ERR_ARGUMENT);
		TS_CHECK(tabby_decode_write_wav_header(h, 1, 0, 44100) == TABBY_DECODE_ERR_ARGUMENT);
		TS_CHECK(tabby_decode_write_wav_header(h, 1, 65, 44100) == TABBY_DECODE_ERR_ARGUMENT);
		TS_CHECK(tabby_decode_write_wav_header(h, 1, 1, 0) == TABBY_DECODE_ERR_ARGUMENT);
		TS_CHECK(tabby_decode_write_wav_header(h, 0x7FFFFFF0u, 2, 44100) == TABBY_DECODE_ERR_ARGUMENT);
		TS_CHECK(tabby_decode_write_wav_header(h, 0x3FFFFFF0u, 2, 44100) == TABBY_DECODE_OK);
	}
	return TS_PASS;
}

/* ------------------------------------------------------------------------ */
/* the MP3 scan */

/* The frames in an MPEG-2 or 2.5 layer III file with no tags, counted by
 * their headers (ISO/IEC 13818-3: 72 * bitrate / rate bytes, plus the
 * padding slot) */
static uint32_t ts_mp3_frames(const uint8_t *d, size_t n)
{
	static const uint32_t kbps[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };
	static const uint32_t rates[2][3] = { { 11025, 12000, 8000 }, { 22050, 24000, 16000 } };
	size_t pos = 0;
	uint32_t frames = 0;

	while (pos + 4 <= n && d[pos] == 0xFF && (d[pos + 1] & 0xE6) == 0xE2) {
		const uint32_t rate = rates[(d[pos + 1] >> 3) & 1][(d[pos + 2] >> 2) & 3];
		const uint32_t bytes = 72 * kbps[d[pos + 2] >> 4] * 1000 / rate + ((d[pos + 2] >> 1) & 1);

		if (!bytes || pos + bytes > n)
			break;
		pos += bytes;
		frames++;
	}
	return frames;
}

static testresult_t test_scan_mp3(void)
{
	size_t f;
	uint32_t seed = 0x5eed2004;

	ts_make_files();
	for (f = 0; f < ts_nfiles; f++) {
		const struct ts_file *tf = &ts_files[f];
		int trim, use_io;

		for (trim = 0; trim <= 1; trim++) {
			struct tabby_decode_options opt;
			struct tabby_pcm pcm;

			ts_options(&opt, 0, trim);
			TS_CHECK(tabby_decode(tf->d, tf->n, &opt, &pcm) == TABBY_DECODE_OK);
			for (use_io = 0; use_io <= 1; use_io++) {
				struct tabby_decode_source src;
				struct tabby_decode_io dio;
				struct ts_io io;
				uint32_t frames = 1;
				int exact = 1, e;

				ts_source(&src, tf->d, tf->n, use_io, &io, &dio, ts_rand(&seed));
				e = tabby_decode_scan_mp3_length(&src, &opt, &frames, &exact);
				if (!tf->mp3) {
					TS_CHECK(e == TABBY_DECODE_ERR_FORMAT && frames == 0 && exact == 0);
					continue;
				}
				TS_CHECK(e == TABBY_DECODE_OK);
				TS_CHECK_MSG(exact && frames == pcm.frames, "%s trim %d io %d: scan %lu (exact %d), decode %lu",
					tf->name, trim, use_io, (unsigned long)frames, exact, (unsigned long)pcm.frames);
			}
			tabby_decode_free(&pcm);
		}
	}

	/* A file whose first frames lean on a bit reservoir they don't have:
	 * cut the 8 kHz vector (whose reservoir reaches back several frames)
	 * at frame boundaries; the decoder gives nothing for the starved
	 * frames, and the scan has to say the same */
	{
		const uint8_t *d = tsv_mp3_8k;
		const size_t n = sizeof(tsv_mp3_8k);
		size_t at, cuts = 0, starved = 0;

		for (at = 1; at + 4 < n; at++) {
			struct tabby_decode_options opt;
			struct tabby_decode_source src;
			struct tabby_pcm pcm;
			uint32_t frames = 0;
			int exact = 0, e;

			/* only cuts at a frame header, so the rest is a clean file */
			if (d[at] != 0xFF || (d[at + 1] & 0xE0) != 0xE0)
				continue;
			ts_options(&opt, 0, 0);
			memset(&src, 0, sizeof(src));
			src.data = d + at;
			src.size = n - at;
			e = tabby_decode_scan_mp3_length(&src, &opt, &frames, &exact);
			if (e != TABBY_DECODE_OK || !exact)
				continue;
			cuts++;
			if (tabby_decode(d + at, n - at, &opt, &pcm) != TABBY_DECODE_OK) {
				TS_CHECK_MSG(frames == 0, "cut at %lu: scan %lu, decode failed", (unsigned long)at,
					(unsigned long)frames);
				continue;
			}
			TS_CHECK_MSG(frames == pcm.frames, "cut at %lu: scan %lu, decode %lu", (unsigned long)at,
				(unsigned long)frames, (unsigned long)pcm.frames);
			{
				struct tabby_decode_info info;

				TS_CHECK(tabby_decode_probe(d + at, n - at, &opt, &info) == TABBY_DECODE_OK);
				TS_CHECK(info.frames == pcm.frames);
				/* fewer samples than 576 for every frame header in the
				 * piece: some frames had no reservoir to draw on */
				if (pcm.frames < ts_mp3_frames(d + at, n - at) * 576)
					starved++;
			}
			tabby_decode_free(&pcm);
		}
		TS_CHECK(cuts > 10 && starved > 0);
	}
	return TS_PASS;
}

/* ------------------------------------------------------------------------ */
/* the WAV cache */

static testresult_t test_wav_cache(void)
{
	static const struct {
		uint32_t frames, rate;
		int channels;
	} shapes[] = { { 1, 8000, 1 }, { 4097, 44100, 2 }, { 30000, 48000, 1 }, { 1000, 32000, 6 } };
	size_t k;
	uint32_t seed = 0x5eed2005;

	for (k = 0; k < ARRAY_SIZE(shapes); k++) {
		size_t n, i;
		uint8_t *d = ts_cache_wav(shapes[k].frames, shapes[k].channels, shapes[k].rate, (uint32_t)k + 9, &n);
		struct tabby_decode_info info;
		struct tabby_pcm pcm;
		tabby_stream *s;
		struct ts_io io;
		struct tabby_stream_io sio = { ts_io_read, ts_io_seek, &io };
		const int ch = shapes[k].channels;
		int16_t *buf = malloc((size_t)shapes[k].frames * ch * 2);
		int t;

		TS_CHECK(memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WAVEfmt ", 8) == 0 && memcmp(d + 36, "data", 4) == 0);
		TS_CHECK(tabby_decode_probe(d, n, NULL, &info) == TABBY_DECODE_OK);
		TS_CHECK(info.format == TABBY_DECODE_FORMAT_WAV && info.codec == TABBY_DECODE_CODEC_PCM_S16);
		TS_CHECK(info.frames == shapes[k].frames && info.frames_exact && info.channels == ch);
		TS_CHECK(info.rate == shapes[k].rate && !info.has_loop);

		/* the samples come back as written */
		TS_CHECK(tabby_decode(d, n, NULL, &pcm) == TABBY_DECODE_OK);
		TS_CHECK(!pcm.truncated && pcm.frames == shapes[k].frames);
		for (i = 0; i < (size_t)pcm.frames * ch; i++)
			TS_CHECK(pcm.s16[i] == (int16_t)(d[44 + 2 * i] | (d[45 + 2 * i] << 8)));

		/* streamed through an io, seeks go straight to the frame: after
		 * the open, a seek and a read of 16 frames read no more than the
		 * window from where the frame is */
		memset(&io, 0, sizeof(io));
		io.d = d;
		io.n = n;
		TS_CHECK(tabby_stream_open_io(&s, &sio, n, NULL) == TABBY_DECODE_OK);
		for (t = 0; t < 40; t++) {
			const uint32_t at = ts_rand(&seed) % shapes[k].frames;
			uint32_t got = 0, want = shapes[k].frames - at < 16 ? shapes[k].frames - at : 16;
			uint64_t before = io.bytes;

			TS_CHECK(tabby_stream_seek(s, at) == TABBY_DECODE_OK);
			TS_CHECK(tabby_stream_read_s16(s, buf, want, &got) == TABBY_DECODE_OK && got == want);
			TS_CHECK(!memcmp(buf, pcm.s16 + (size_t)at * ch, (size_t)got * ch * 2));
			TS_CHECK(io.bytes - before <= 64 * 1024);
		}
		tabby_stream_close(s);
		tabby_decode_free(&pcm);
		free(buf);
		free(d);
	}
	return TS_PASS;
}

/* ------------------------------------------------------------------------ */
/* FLAC behind an ID3v2 tag */

/* The FLAC vector with an ID3v2.4 tag of `body` bytes in front, with the
 * footer flag and a footer if asked */
static uint8_t *ts_tagged(const uint8_t *d, size_t n, uint32_t body, int footer, size_t *out)
{
	const size_t tag = 10 + body + (footer ? 10 : 0);
	uint8_t *t = calloc(1, tag + n);

	memcpy(t, "ID3\4\0", 5);
	t[5] = footer ? 0x10 : 0;
	t[6] = (uint8_t)((body >> 21) & 0x7F);
	t[7] = (uint8_t)((body >> 14) & 0x7F);
	t[8] = (uint8_t)((body >> 7) & 0x7F);
	t[9] = (uint8_t)(body & 0x7F);
	/* a frame of text, then padding */
	memcpy(t + 10, "TIT2\0\0\0\5\0\0\3abcd", 15 < body ? 15 : body);
	if (footer) {
		memcpy(t + 10 + body, "3DI\4\0\x10", 6);
		memcpy(t + 10 + body + 6, t + 6, 4);
	}
	memcpy(t + tag, d, n);
	*out = tag + n;
	return t;
}

static testresult_t test_id3_flac(void)
{
	static const uint32_t bodies[] = { 0, 17, 300, 70000 };
	size_t v, b;
	int footer;
	uint32_t seed = 0x5eed2006;

	for (v = 0; v < ARRAY_SIZE(tdf_vectors); v++) {
		struct tabby_pcm want;

		TS_CHECK(tabby_decode(tdf_vectors[v].data, tdf_vectors[v].size, NULL, &want) == TABBY_DECODE_OK);
		for (b = 0; b < ARRAY_SIZE(bodies); b++) {
			for (footer = 0; footer <= 1; footer++) {
				size_t n;
				uint8_t *d = ts_tagged(tdf_vectors[v].data, tdf_vectors[v].size, bodies[b], footer, &n);
				struct tabby_pcm pcm;
				struct tabby_decode_info info;
				int use_io;

				/* the whole-file decode */
				TS_CHECK_MSG(tabby_decode(d, n, NULL, &pcm) == TABBY_DECODE_OK, "%s tag %lu footer %d",
					tdf_vectors[v].name, (unsigned long)bodies[b], footer);
				TS_CHECK(pcm.format == TABBY_DECODE_FORMAT_FLAC && pcm.frames == want.frames);
				TS_CHECK(!memcmp(pcm.s16, want.s16, (size_t)want.frames * want.channels * 2));
				TS_CHECK(pcm.truncated == want.truncated);
				tabby_decode_free(&pcm);
				TS_CHECK(tabby_decode_probe(d, n, NULL, &info) == TABBY_DECODE_OK);
				TS_CHECK(info.format == TABBY_DECODE_FORMAT_FLAC && info.channels == want.channels);

				for (use_io = 0; use_io <= 1; use_io++) {
					struct tabby_decode_source src;
					struct tabby_decode_io dio;
					struct ts_io io;
					struct tabby_decode_dest dest;
					struct tabby_decode_ctx ctx;
					struct tabby_decode_result res;
					tabby_stream *s;
					struct tabby_stream_info si;
					int16_t *buf = malloc((size_t)(want.frames + 10) * want.channels * 2);
					uint32_t got = 0;
					unsigned steps;

					/* streams */
					if (use_io) {
						struct tabby_stream_io sio = { ts_io_read, ts_io_seek, &io };

						memset(&io, 0, sizeof(io));
						io.d = d;
						io.n = n;
						io.seed = ts_rand(&seed) | 1;
						TS_CHECK(tabby_stream_open_io(&s, &sio, n, NULL) == TABBY_DECODE_OK);
					} else {
						TS_CHECK(tabby_stream_open_memory(&s, d, n, NULL) == TABBY_DECODE_OK);
					}
					TS_CHECK(tabby_stream_get_info(s, &si) == TABBY_DECODE_OK && si.format == TABBY_DECODE_FORMAT_FLAC);
					TS_CHECK(tabby_stream_read_s16(s, buf, want.frames + 10, &got) == TABBY_DECODE_OK);
					TS_CHECK(got == want.frames && !memcmp(buf, want.s16, (size_t)got * want.channels * 2));
					TS_CHECK(tabby_stream_seek(s, want.frames / 3) == TABBY_DECODE_OK);
					TS_CHECK(tabby_stream_read_s16(s, buf, 100, &got) == TABBY_DECODE_OK);
					TS_CHECK(!memcmp(buf, want.s16 + (size_t)(want.frames / 3) * want.channels,
						(size_t)got * want.channels * 2));
					tabby_stream_close(s);

					/* the step decoder */
					ts_source(&src, d, n, use_io, &io, &dio, ts_rand(&seed));
					memset(&dest, 0, sizeof(dest));
					dest.s16 = buf;
					dest.frames = want.frames + 10;
					dest.channels = want.channels;
					TS_CHECK(tabby_decode_begin(&ctx, &src, NULL, &dest) == TABBY_DECODE_OK);
					TS_CHECK(ts_run_steps(&ctx, &seed, &steps) == TABBY_DECODE_OK);
					tabby_decode_end(&ctx, &res);
					TS_CHECK(res.format == TABBY_DECODE_FORMAT_FLAC && res.frames == want.frames);
					TS_CHECK(!memcmp(buf, want.s16, (size_t)want.frames * want.channels * 2));
					free(buf);
				}
				free(d);
			}
		}
		tabby_decode_free(&want);
	}

	/* An MP3 file behind a tag is still read by the MP3 reader, which
	 * skips the tag itself: a tagged copy decodes as the plain file */
	{
		size_t n;
		uint8_t *d = ts_tagged(tdv_cbr_mono, sizeof(tdv_cbr_mono), 40, 1, &n);
		struct tabby_pcm a, c;

		TS_CHECK(tabby_decode(tdv_cbr_mono, sizeof(tdv_cbr_mono), NULL, &a) == TABBY_DECODE_OK);
		TS_CHECK(tabby_decode(d, n, NULL, &c) == TABBY_DECODE_OK);
		TS_CHECK(c.format == TABBY_DECODE_FORMAT_MP3 && c.frames == a.frames);
		TS_CHECK(!memcmp(a.s16, c.s16, (size_t)a.frames * a.channels * 2));
		tabby_decode_free(&a);
		tabby_decode_free(&c);
		free(d);
	}
	return TS_PASS;
}

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} ts_cases[] = {
	{ "step_equal", test_step_equal },
	{ "step_budget", test_step_budget },
	{ "step_dest", test_step_dest },
	{ "step_arguments", test_step_arguments },
	{ "scan_mp3", test_scan_mp3 },
	{ "wav_cache", test_wav_cache },
	{ "id3_flac", test_id3_flac },
};

static int ts_run(size_t k)
{
	testresult_t t = ts_cases[k].fn();
	printf("%s  %s\n", t == TS_PASS ? "ok  " : "FAIL", ts_cases[k].name);
	fflush(stdout);
	return t == TS_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(ts_cases); k++)
			fails += ts_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(ts_cases); k++)
			if (!strcmp(argv[a], ts_cases[k].name))
				break;
		if (k == ARRAY_SIZE(ts_cases)) {
			fprintf(stderr, "step-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += ts_run(k);
	}
	return fails ? 1 : 0;
}
