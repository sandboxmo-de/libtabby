/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests for streams and the music player (include/tabby/stream.h).
 *
 *   stream-test [case...]
 *
 * With no arguments every case runs; otherwise only the named ones.
 *
 * Every stream check compares against tabby_decode() on the same bytes,
 * which tests/decode checks on its own. The files are the MP3, Vorbis and
 * FLAC vectors from tests/decode and the longer ones in stream-vectors.h (all
 * made by tools/gen-decode-vectors.py from sines), the Vorbis floor 0 vectors
 * from tests/decode, and WAV and AU files built here from a seeded generator. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/stream.h"

#include "../decode/decode-vectors.h"
#include "../decode/flac-vectors.h"
#include "../decode/floor0-vectors.h"
#include "stream-vectors.h"
#include "stream/stream-internal.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef enum { TST_PASS, TST_FAIL } testresult_t;

#define TST_CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return TST_FAIL; \
		} \
	} while (0)

#define TST_CHECK_MSG(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s: ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			return TST_FAIL; \
		} \
	} while (0)

static uint32_t tst_rand(uint32_t *s)
{
	/* xorshift32 */
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* ------------------------------------------------------------------------ */
/* files */

struct tst_buf {
	uint8_t *d;
	size_t n, cap;
};

static void tst_put(struct tst_buf *b, const void *p, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = (b->n + n) * 2 + 256;
		b->d = realloc(b->d, b->cap);
	}
	memcpy(b->d + b->n, p, n);
	b->n += n;
}

static void tst_le16(struct tst_buf *b, unsigned v)
{
	uint8_t x[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
	tst_put(b, x, 2);
}

static void tst_le32(struct tst_buf *b, uint32_t v)
{
	tst_le16(b, v & 0xFFFF);
	tst_le16(b, v >> 16);
}

static void tst_be32(struct tst_buf *b, uint32_t v)
{
	uint8_t x[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
	tst_put(b, x, 4);
}

/* A WAV of `frames` frames of seeded noise: format tag 1 (PCM) or 3
 * (float), with a smpl loop [loop_start, loop_last] if loop_last isn't 0 */
static struct tst_buf tst_wav(int tag, int bits, int channels, uint32_t rate, uint32_t frames, uint32_t seed,
	uint32_t loop_start, uint32_t loop_last)
{
	struct tst_buf b = { NULL, 0, 0 };
	const int bytes = bits / 8;
	const uint32_t data_len = frames * channels * bytes;
	uint32_t i;
	int k;

	tst_put(&b, "RIFF", 4);
	tst_le32(&b, 0);
	tst_put(&b, "WAVE", 4);
	tst_put(&b, "fmt ", 4);
	tst_le32(&b, 16);
	tst_le16(&b, tag);
	tst_le16(&b, channels);
	tst_le32(&b, rate);
	tst_le32(&b, rate * channels * bytes);
	tst_le16(&b, channels * bytes);
	tst_le16(&b, bits);
	if (loop_last) {
		tst_put(&b, "smpl", 4);
		tst_le32(&b, 36 + 24);
		for (k = 0; k < 7; k++)
			tst_le32(&b, 0);
		tst_le32(&b, 1);
		tst_le32(&b, 0);
		tst_le32(&b, 0);
		tst_le32(&b, 0);
		tst_le32(&b, loop_start);
		tst_le32(&b, loop_last);
		tst_le32(&b, 0);
		tst_le32(&b, 0);
	}
	tst_put(&b, "data", 4);
	tst_le32(&b, data_len);
	for (i = 0; i < frames * (uint32_t)channels; i++) {
		uint32_t r = tst_rand(&seed);

		if (tag == 3) {
			float f = (float)((int32_t)r) / 2147483648.0f * 1.1f;
			uint32_t u;
			memcpy(&u, &f, 4);
			tst_le32(&b, u);
		} else {
			uint8_t x[4] = { (uint8_t)r, (uint8_t)(r >> 8), (uint8_t)(r >> 16), (uint8_t)(r >> 24) };
			tst_put(&b, x, (size_t)bytes);
		}
	}
	b.d[4] = (uint8_t)(b.n - 8);
	b.d[5] = (uint8_t)((b.n - 8) >> 8);
	b.d[6] = (uint8_t)((b.n - 8) >> 16);
	b.d[7] = (uint8_t)((b.n - 8) >> 24);
	return b;
}

/* A WAV whose every sample is `value`: mono 16-bit */
static struct tst_buf tst_wav_dc(uint32_t rate, uint32_t frames, int16_t value)
{
	struct tst_buf b = { NULL, 0, 0 };
	uint32_t i;

	tst_put(&b, "RIFF", 4);
	tst_le32(&b, 36 + frames * 2);
	tst_put(&b, "WAVEfmt ", 8);
	tst_le32(&b, 16);
	tst_le16(&b, 1);
	tst_le16(&b, 1);
	tst_le32(&b, rate);
	tst_le32(&b, rate * 2);
	tst_le16(&b, 2);
	tst_le16(&b, 16);
	tst_put(&b, "data", 4);
	tst_le32(&b, frames * 2);
	for (i = 0; i < frames; i++)
		tst_le16(&b, (uint16_t)value);
	return b;
}

/* A big-endian 24-bit AU of seeded noise */
static struct tst_buf tst_au(int channels, uint32_t rate, uint32_t frames, uint32_t seed)
{
	struct tst_buf b = { NULL, 0, 0 };
	uint32_t i;

	tst_put(&b, ".snd", 4);
	tst_be32(&b, 24);
	tst_be32(&b, frames * channels * 3);
	tst_be32(&b, 4);
	tst_be32(&b, rate);
	tst_be32(&b, channels);
	for (i = 0; i < frames * (uint32_t)channels; i++) {
		uint32_t r = tst_rand(&seed);
		uint8_t x[3] = { (uint8_t)r, (uint8_t)(r >> 8), (uint8_t)(r >> 16) };
		tst_put(&b, x, 3);
	}
	return b;
}

struct tst_file {
	const char *name;
	const uint8_t *d;
	size_t n;
	int compressed;   /* MP3, Vorbis or FLAC */
};

static struct tst_buf tst_built[5];
static struct tst_file tst_files[40];
static size_t tst_nfiles;

static void tst_add(const char *name, const uint8_t *d, size_t n, int compressed)
{
	tst_files[tst_nfiles].name = name;
	tst_files[tst_nfiles].d = d;
	tst_files[tst_nfiles].n = n;
	tst_files[tst_nfiles].compressed = compressed;
	tst_nfiles++;
}

/* A mono 16-bit WAV of seeded noise with a chunk of 33 bytes between the format and the data, without
 * the pad byte the chunk should have */
static uint8_t *tst_wav_no_pad(uint32_t frames, uint32_t seed, size_t *n)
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
		d[sizeof(head) + more + i] = (uint8_t)tst_rand(&seed);
	return d;
}

static void tst_make_files(void)
{
	size_t k;

	if (tst_nfiles)
		return;
	tst_built[0] = tst_wav(1, 16, 2, 22050, 20000, 1, 5000, 14999);
	tst_built[1] = tst_wav(3, 32, 1, 44100, 9000, 2, 0, 0);
	tst_built[2] = tst_wav(1, 24, 3, 32000, 7001, 3, 100, 100);
	tst_built[3] = tst_au(2, 8000, 6000, 4);
	tst_add("wav_s16_smpl", tst_built[0].d, tst_built[0].n, 0);
	tst_add("wav_f32", tst_built[1].d, tst_built[1].n, 0);
	tst_add("wav_s24_3ch", tst_built[2].d, tst_built[2].n, 0);
	tst_add("au_s24", tst_built[3].d, tst_built[3].n, 0);
	tst_built[4].d = tst_wav_no_pad(3001, 5, &tst_built[4].n);
	tst_add("wav_no_pad", tst_built[4].d, tst_built[4].n, 0);
	tst_add("cbr_mono", tdv_cbr_mono, sizeof(tdv_cbr_mono), 1);
	tst_add("vbr_stereo", tdv_vbr_stereo, sizeof(tdv_vbr_stereo), 1);
	tst_add("vorbis_stereo", tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo), 1);
	tst_add("mp3_8k", tsv_mp3_8k, sizeof(tsv_mp3_8k), 1);
	tst_add("mp3_stereo", tsv_mp3_stereo, sizeof(tsv_mp3_stereo), 1);
	tst_add("mp3_notag", tsv_mp3_notag, sizeof(tsv_mp3_notag), 1);
	tst_add("mp3_lowrate", tsv_mp3_lowrate, sizeof(tsv_mp3_lowrate), 1);
	tst_add("vorbis_pages", tsv_vorbis_pages, sizeof(tsv_vorbis_pages), 1);
	tst_add("vorbis_split", tsv_vorbis_split, sizeof(tsv_vorbis_split), 1);
	for (k = 0; k < ARRAY_SIZE(f0v_vectors); k++)
		tst_add(f0v_vectors[k].name, f0v_vectors[k].data, f0v_vectors[k].size, 1);
	for (k = 0; k < ARRAY_SIZE(tdf_vectors); k++)
		tst_add(tdf_vectors[k].name, tdf_vectors[k].data, tdf_vectors[k].size, 1);
}

/* ------------------------------------------------------------------------ */
/* the io: memory read in random pieces */

struct tst_io {
	const uint8_t *d;
	size_t n;       /* what there is */
	uint64_t pos;
	uint32_t seed;  /* 0 reads all it's asked for */
	unsigned long reads, seeks;
};

static size_t tst_io_read(void *user, void *buf, size_t size)
{
	struct tst_io *io = user;
	size_t n;

	io->reads++;
	if (io->pos >= io->n)
		return 0;
	n = io->n - (size_t)io->pos;
	if (n > size)
		n = size;
	if (io->seed && n > 1)
		n = 1 + tst_rand(&io->seed) % n;
	memcpy(buf, io->d + io->pos, n);
	io->pos += n;
	return n;
}

static int tst_io_seek(void *user, uint64_t offset)
{
	struct tst_io *io = user;

	io->seeks++;
	io->pos = offset;
	return 0;
}

/* Opens a stream on f: from memory, or through the io in random pieces */
static int tst_open(tabby_stream **s, const uint8_t *d, size_t n, const struct tabby_decode_options *opt,
	int use_io, struct tst_io *io, uint32_t seed)
{
	if (!use_io)
		return tabby_stream_open_memory(s, d, n, opt);
	{
		struct tabby_stream_io sio = { tst_io_read, tst_io_seek, io };

		memset(io, 0, sizeof(*io));
		io->d = d;
		io->n = n;
		io->seed = seed | 1;
		return tabby_stream_open_io(s, &sio, n, opt);
	}
}

static void tst_options(struct tabby_decode_options *opt, int rounding, int trim)
{
	tabby_decode_options_default(opt);
	opt->outputs = TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32;
	opt->rounding = rounding;
	opt->mp3_trim = trim;
}

/* Reads `frames` frames (or to the end) in random pieces, s16 and f32
 * picked at random for each piece, into s16 and f32 */
static int tst_read(tabby_stream *s, int16_t *s16, float *f32, uint32_t frames, uint32_t *seed,
	uint32_t *total)
{
	const int ch = s->r.channels;
	uint32_t done = 0;

	while (done < frames) {
		uint32_t want = 1 + tst_rand(seed) % 3000, got = 0;
		int e;

		if (want > frames - done)
			want = frames - done;
		if (tst_rand(seed) & 1) {
			e = tabby_stream_read_s16(s, s16 + (size_t)done * ch, want, &got);
			if (e == TABBY_DECODE_OK) {
				uint32_t i;
				for (i = 0; i < got * (uint32_t)ch; i++)
					f32[(size_t)done * ch + i] = 0.0f;
			}
		} else {
			e = tabby_stream_read_f32(s, f32 + (size_t)done * ch, want, &got);
			if (e == TABBY_DECODE_OK)
				memset(s16 + (size_t)done * ch, 0, (size_t)got * ch * sizeof(int16_t));
		}
		if (e != TABBY_DECODE_OK)
			return e;
		/* mark which kind each frame was read as: f32 0 and s16 0 both
		 * mean "not read as this" */
		done += got;
		if (got < want)
			break;
	}
	*total = done;
	return TABBY_DECODE_OK;
}

/* Compares frames read by tst_read with pcm from frame `at`: each sample
 * has to match in whichever form it was read */
static int tst_same(const struct tabby_pcm *pcm, uint64_t at, const int16_t *s16, const float *f32,
	uint32_t frames, uint64_t *bad)
{
	const size_t ch = (size_t)pcm->channels;
	size_t i;

	for (i = 0; i < frames * ch; i++) {
		const size_t k = (size_t)at * ch + i;
		uint32_t a, b;

		memcpy(&a, &f32[i], 4);
		memcpy(&b, &pcm->f32[k], 4);
		if (s16[i] != pcm->s16[k] && !(s16[i] == 0 && a == b)) {
			*bad = i / ch;
			return 0;
		}
		if (a != b && !(a == 0 && s16[i] == pcm->s16[k])) {
			*bad = i / ch;
			return 0;
		}
	}
	return 1;
}

/* ------------------------------------------------------------------------ */
/* streamed decode equals tabby_decode */

static testresult_t test_equal(void)
{
	size_t f;
	uint32_t seed = 0x5eed0001;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		const struct tst_file *tf = &tst_files[f];
		int rounding, trim, use_io;

		for (rounding = 0; rounding <= 1; rounding++) {
			for (trim = 1; trim >= 0; trim--) {
				struct tabby_decode_options opt;
				struct tabby_pcm pcm;
				struct tabby_decode_info probe;

				tst_options(&opt, rounding, trim);
				TST_CHECK(tabby_decode(tf->d, tf->n, &opt, &pcm) == TABBY_DECODE_OK);
				TST_CHECK(tabby_decode_probe(tf->d, tf->n, &opt, &probe) == TABBY_DECODE_OK);

				for (use_io = 0; use_io <= 1; use_io++) {
					tabby_stream *s;
					struct tst_io io;
					struct tabby_stream_info info;
					int16_t *s16 = malloc((size_t)(pcm.frames + 10) * pcm.channels * 2);
					float *f32 = malloc((size_t)(pcm.frames + 10) * pcm.channels * 4);
					uint32_t total = 0, got = 99;
					uint64_t bad = 0;

					TST_CHECK(tst_open(&s, tf->d, tf->n, &opt, use_io, &io, tst_rand(&seed)) == TABBY_DECODE_OK);
					TST_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
					TST_CHECK(info.format == pcm.format && info.codec == pcm.codec);
					TST_CHECK(info.channels == pcm.channels && info.rate == pcm.rate);
					TST_CHECK(info.frames == probe.frames && info.frames_exact == probe.frames_exact);
					TST_CHECK(!info.frames_exact || info.frames == pcm.frames);
					TST_CHECK(info.has_loop == pcm.has_loop);
					TST_CHECK(!info.has_loop || (info.loop_start == pcm.loop_start && info.loop_end == pcm.loop_end));

					TST_CHECK(tst_read(s, s16, f32, pcm.frames + 10, &seed, &total) == TABBY_DECODE_OK);
					TST_CHECK_MSG(total == pcm.frames, "%s: %lu frames streamed, %lu decoded", tf->name,
						(unsigned long)total, (unsigned long)pcm.frames);
					TST_CHECK_MSG(tst_same(&pcm, 0, s16, f32, total, &bad), "%s rounding %d trim %d io %d: frame %llu",
						tf->name, rounding, trim, use_io, (unsigned long long)bad);
					TST_CHECK(tabby_stream_tell(s) == pcm.frames);
					TST_CHECK(tabby_stream_read_s16(s, s16, 10, &got) == TABBY_DECODE_OK && got == 0);
					TST_CHECK(tabby_stream_truncated(s) == pcm.truncated);
					tabby_stream_close(s);
					free(s16);
					free(f32);
				}
				tabby_decode_free(&pcm);
			}
		}
	}
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* seeking */

/* Seeks to target and checks the next `len` frames against pcm */
static testresult_t tst_seek_check(tabby_stream *s, const struct tabby_pcm *pcm, uint64_t target, uint32_t len,
	uint32_t *seed, const char *name)
{
	const size_t ch = (size_t)pcm->channels;
	int16_t *s16 = malloc((len + 1) * ch * 2);
	float *f32 = malloc((len + 1) * ch * 4);
	uint32_t total = 0, want = len;
	uint64_t bad = 0;

	if (want > pcm->frames - target)
		want = (uint32_t)(pcm->frames - target);
	TST_CHECK(tabby_stream_seek(s, target) == TABBY_DECODE_OK);
	TST_CHECK(tabby_stream_tell(s) == target);
	TST_CHECK(tst_read(s, s16, f32, want, seed, &total) == TABBY_DECODE_OK);
	TST_CHECK_MSG(total == want, "%s: seek to %llu read %lu of %lu", name, (unsigned long long)target,
		(unsigned long)total, (unsigned long)want);
	TST_CHECK_MSG(tst_same(pcm, target, s16, f32, total, &bad), "%s: seek to %llu, frame %llu after it differs",
		name, (unsigned long long)target, (unsigned long long)bad);
	free(s16);
	free(f32);
	return TST_PASS;
}

static testresult_t test_seek(void)
{
	size_t f;
	uint32_t seed = 0x5eed0002;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		const struct tst_file *tf = &tst_files[f];
		int trim, use_io;

		for (trim = 1; trim >= 0; trim--) {
			struct tabby_decode_options opt;
			struct tabby_pcm pcm;

			tst_options(&opt, 0, trim);
			TST_CHECK(tabby_decode(tf->d, tf->n, &opt, &pcm) == TABBY_DECODE_OK);
			for (use_io = 0; use_io <= 1; use_io++) {
				tabby_stream *s;
				struct tabby_stream_info si;
				struct tst_io io;
				const uint32_t stride = pcm.frames > 20000 ? 487 : 97;
				uint64_t t;
				int k;

				TST_CHECK(tst_open(&s, tf->d, tf->n, &opt, use_io, &io, tst_rand(&seed)) == TABBY_DECODE_OK);
				/* every stride-th frame, forwards, with a short read after each */
				for (t = 0; t < pcm.frames; t += stride)
					if (tst_seek_check(s, &pcm, t, 40, &seed, tf->name) != TST_PASS)
						return TST_FAIL;
				/* the ends */
				if (tst_seek_check(s, &pcm, pcm.frames - 1, 5, &seed, tf->name) != TST_PASS
				    || tst_seek_check(s, &pcm, pcm.frames, 5, &seed, tf->name) != TST_PASS
				    || tst_seek_check(s, &pcm, 0, 5, &seed, tf->name) != TST_PASS)
					return TST_FAIL;
				/* past the end is refused when the length is exact, and stops at the
				 * real end when it's an estimate or unknown */
				TST_CHECK(tabby_stream_get_info(s, &si) == TABBY_DECODE_OK);
				if (si.frames_exact) {
					TST_CHECK(tabby_stream_seek(s, (uint64_t)pcm.frames + 1) == TABBY_DECODE_ERR_ARGUMENT);
				} else {
					TST_CHECK(tabby_stream_seek(s, (uint64_t)pcm.frames + 1) == TABBY_DECODE_OK);
					TST_CHECK(tst_seek_check(s, &pcm, pcm.frames / 2, 5, &seed, tf->name) == TST_PASS);
				}
				/* random places, backwards and forwards, with longer reads */
				for (k = 0; k < 40; k++)
					if (tst_seek_check(s, &pcm, tst_rand(&seed) % pcm.frames, 1 + tst_rand(&seed) % 4000,
						&seed, tf->name) != TST_PASS)
						return TST_FAIL;
				/* a compressed stream seeks from inside it, not from the start,
				 * in its last third (past an MP3's priming frames) */
				if (tf->compressed && pcm.frames > 20000) {
					const uint32_t before = s->seeks_from_start;
					for (k = 0; k < 20; k++)
						if (tst_seek_check(s, &pcm, pcm.frames * 2 / 3 + tst_rand(&seed) % (pcm.frames / 4), 100,
							&seed, tf->name) != TST_PASS)
							return TST_FAIL;
					TST_CHECK_MSG(s->seeks_from_start == before, "%s: %lu of 20 seeks went back to the start",
						tf->name, (unsigned long)(s->seeks_from_start - before));
				}
				tabby_stream_close(s);
			}
			tabby_decode_free(&pcm);
		}
	}
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* small io windows */

/* n copies of d one after the other */
static struct tst_buf tst_repeat(const uint8_t *d, size_t n, int times)
{
	struct tst_buf b = { NULL, 0, 0 };
	int k;

	for (k = 0; k < times; k++)
		tst_put(&b, d, n);
	return b;
}

/* Every file again through io windows far smaller than the files, so that
 * the window moves and grows while decoding and seeking; with two longer
 * MP3 streams (the vectors repeated) bigger than the normal window too */
static testresult_t test_window(void)
{
	static const size_t windows[] = { 1, 700, 4096, 20000 };
	struct tst_buf extra[3];
	struct tst_file files[ARRAY_SIZE(tst_files) + 3];
	size_t nfiles, f, w;
	uint32_t seed = 0x5eed0008;

	tst_make_files();
	extra[0] = tst_repeat(tsv_mp3_stereo, sizeof(tsv_mp3_stereo), 24);
	extra[1] = tst_repeat(tsv_mp3_8k, sizeof(tsv_mp3_8k), 12);
	extra[2] = tst_wav(1, 16, 2, 44100, 50000, 9, 0, 0);
	memcpy(files, tst_files, tst_nfiles * sizeof(files[0]));
	nfiles = tst_nfiles;
	files[nfiles].name = "mp3_stereo x24";
	files[nfiles].d = extra[0].d;
	files[nfiles++].n = extra[0].n;
	files[nfiles].name = "mp3_8k x12";
	files[nfiles].d = extra[1].d;
	files[nfiles++].n = extra[1].n;
	files[nfiles].name = "wav 200 KB";
	files[nfiles].d = extra[2].d;
	files[nfiles++].n = extra[2].n;

	for (f = 0; f < nfiles; f++) {
		struct tabby_decode_options opt;
		struct tabby_pcm pcm;

		tst_options(&opt, 0, (int)(f & 1));
		TST_CHECK(tabby_decode(files[f].d, files[f].n, &opt, &pcm) == TABBY_DECODE_OK);
		for (w = 0; w < ARRAY_SIZE(windows); w++) {
			struct tst_io io;
			struct tabby_stream_io sio = { tst_io_read, tst_io_seek, &io };
			tabby_stream *s;
			int16_t *s16 = malloc((size_t)(pcm.frames + 1) * pcm.channels * 2);
			float *f32 = malloc((size_t)(pcm.frames + 1) * pcm.channels * 4);
			uint32_t total = 0;
			uint64_t bad = 0;
			int k;

			memset(&io, 0, sizeof(io));
			io.d = files[f].d;
			io.n = files[f].n;
			io.seed = tst_rand(&seed) | 1;
			TST_CHECK(tabby_stream_open_io_window(&s, &sio, files[f].n, &opt, windows[w]) == TABBY_DECODE_OK);
			TST_CHECK(tst_read(s, s16, f32, pcm.frames + 1, &seed, &total) == TABBY_DECODE_OK);
			TST_CHECK_MSG(total == pcm.frames && tst_same(&pcm, 0, s16, f32, total, &bad),
				"%s, window %lu: %lu of %lu frames, frame %llu", files[f].name, (unsigned long)windows[w],
				(unsigned long)total, (unsigned long)pcm.frames, (unsigned long long)bad);
			TST_CHECK(!tabby_stream_truncated(s) == !pcm.truncated);
			for (k = 0; k < 25; k++)
				if (tst_seek_check(s, &pcm, tst_rand(&seed) % pcm.frames, 1 + tst_rand(&seed) % 3000, &seed,
					files[f].name) != TST_PASS)
					return TST_FAIL;
			tabby_stream_close(s);
			free(s16);
			free(f32);
		}
		tabby_decode_free(&pcm);
	}
	for (f = 0; f < ARRAY_SIZE(extra); f++)
		free(extra[f].d);
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* loops */

/* Reads `frames` frames and checks them against pcm played from `from` to
 * loop_end, then round [loop_start, loop_end) */
static testresult_t tst_loop_check(tabby_stream *s, const struct tabby_pcm *pcm, uint64_t from,
	uint64_t loop_start, uint64_t loop_end, uint32_t frames, uint32_t *seed, const char *name)
{
	const size_t ch = (size_t)pcm->channels;
	int16_t *s16 = malloc(frames * ch * 2);
	float *f32 = malloc(frames * ch * 4);
	uint32_t total = 0, i, seams = 0;
	uint64_t at = from, bad = 0;

	TST_CHECK(tst_read(s, s16, f32, frames, seed, &total) == TABBY_DECODE_OK);
	TST_CHECK_MSG(total == frames, "%s: a looping read came up short (%lu of %lu)", name,
		(unsigned long)total, (unsigned long)frames);
	for (i = 0; i < frames; i++) {
		if (at == loop_end) {
			at = loop_start;
			seams++;
		}
		TST_CHECK_MSG(tst_same(pcm, at, s16 + i * ch, f32 + i * ch, 1, &bad),
			"%s: loop [%llu, %llu): read frame %lu should be frame %llu", name,
			(unsigned long long)loop_start, (unsigned long long)loop_end, (unsigned long)i, (unsigned long long)at);
		at++;
	}
	TST_CHECK(seams >= 2);
	free(s16);
	free(f32);
	return TST_PASS;
}

static testresult_t test_loop(void)
{
	size_t f;
	uint32_t seed = 0x5eed0003;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		const struct tst_file *tf = &tst_files[f];
		struct tabby_decode_options opt;
		struct tabby_pcm pcm;
		tabby_stream *s;
		struct tabby_stream_info si;
		struct tst_io io;
		uint64_t a, b;
		int k;

		tst_options(&opt, 0, 1);
		TST_CHECK(tabby_decode(tf->d, tf->n, &opt, &pcm) == TABBY_DECODE_OK);
		TST_CHECK(tst_open(&s, tf->d, tf->n, &opt, (int)(f & 1), &io, tst_rand(&seed)) == TABBY_DECODE_OK);

		/* the whole stream */
		TST_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_WHOLE) == TABBY_DECODE_OK);
		if (tst_loop_check(s, &pcm, 0, 0, pcm.frames, pcm.frames * 2 + 1234, &seed, tf->name) != TST_PASS)
			return TST_FAIL;

		/* the file's own loop, or the whole stream */
		TST_CHECK(tabby_stream_seek(s, 0) == TABBY_DECODE_OK);
		TST_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_FILE) == TABBY_DECODE_OK);
		a = pcm.has_loop ? pcm.loop_start : 0;
		b = pcm.has_loop ? pcm.loop_end : pcm.frames;
		if (tst_loop_check(s, &pcm, 0, a, b, (uint32_t)(b + (b - a) * 2 + 7), &seed, tf->name) != TST_PASS)
			return TST_FAIL;

		/* points anywhere, from a seek inside them */
		for (k = 0; k < 6; k++) {
			uint64_t from;

			a = tst_rand(&seed) % pcm.frames;
			b = a + 1 + tst_rand(&seed) % (pcm.frames - a);
			if (k == 0) {
				a = 0;
				b = 1;
			}
			from = a + tst_rand(&seed) % (b - a);
			TST_CHECK(tabby_stream_set_loop_points(s, a, b) == TABBY_DECODE_OK);
			TST_CHECK(tabby_stream_seek(s, from) == TABBY_DECODE_OK);
			if (tst_loop_check(s, &pcm, from, a, b, (uint32_t)((b - from) + (b - a) * 2 + 5), &seed, tf->name)
			    != TST_PASS)
				return TST_FAIL;
		}

		TST_CHECK(tabby_stream_set_loop_points(s, 5, 5) == TABBY_DECODE_ERR_ARGUMENT);
		TST_CHECK(tabby_stream_get_info(s, &si) == TABBY_DECODE_OK);
		if (si.frames_exact)
			TST_CHECK(tabby_stream_set_loop_points(s, 0, (uint64_t)pcm.frames + 1) == TABBY_DECODE_ERR_ARGUMENT);
		TST_CHECK(tabby_stream_set_loop(s, 7) == TABBY_DECODE_ERR_ARGUMENT);

		/* off again: plays to the end */
		TST_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_OFF) == TABBY_DECODE_OK);
		TST_CHECK(tabby_stream_seek(s, pcm.frames - 3) == TABBY_DECODE_OK);
		{
			int16_t buf[8 * 64];
			uint32_t got = 0;
			TST_CHECK(tabby_stream_read_s16(s, buf, 8, &got) == TABBY_DECODE_OK && got == 3);
		}
		tabby_stream_close(s);
		tabby_decode_free(&pcm);
	}
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* the music player */

static tabby_stream *tst_stream(const uint8_t *d, size_t n)
{
	tabby_stream *s = NULL;

	if (tabby_stream_open_memory(&s, d, n, NULL) != TABBY_DECODE_OK)
		return NULL;
	return s;
}

static tabby_music *tst_player(uint32_t rate)
{
	struct tabby_music_options mo;
	tabby_music *m = NULL;

	tabby_music_options_default(&mo);
	mo.rate = rate;
	if (tabby_music_create(&m, &mo) != TABBY_SFX_OK)
		return NULL;
	return m;
}

/* Mixes `frames` frames in random blocks */
static void tst_mix(tabby_music *m, int32_t *acc, uint32_t frames, uint32_t *seed)
{
	uint32_t done = 0;

	while (done < frames) {
		uint32_t n = 1 + tst_rand(seed) % 1500;
		if (n > frames - done)
			n = frames - done;
		tabby_music_mix_s32(m, acc + (size_t)done * 2, n);
		done += n;
	}
}

/* The player against a pool voice playing the whole decoded file: the
 * same samples, at each output rate, looping or not, in random blocks */
static testresult_t test_music_voice(void)
{
	static const uint32_t rates[] = { 22050, 44100, 48000, 8000 };
	size_t f, r;
	uint32_t seed = 0x5eed0004;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		const struct tst_file *tf = &tst_files[f];
		struct tabby_pcm pcm;

		TST_CHECK(tabby_decode(tf->d, tf->n, NULL, &pcm) == TABBY_DECODE_OK);
		if (pcm.channels > 2) {
			tabby_stream *s = tst_stream(tf->d, tf->n);
			tabby_music *m = tst_player(44100);
			tabby_music_id id;
			TST_CHECK(s && m);
			TST_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_ERR_ARGUMENT);
			tabby_stream_close(s);
			tabby_music_destroy(m);
			tabby_decode_free(&pcm);
			continue;
		}
		for (r = 0; r < ARRAY_SIZE(rates); r++) {
			int loop;

			for (loop = 0; loop <= 1; loop++) {
				const uint32_t out = rates[r];
				const uint32_t len = (uint32_t)((uint64_t)pcm.frames * out / pcm.rate) * (loop ? 2 : 1) + 5000;
				int32_t *want = calloc((size_t)len * 2, sizeof(int32_t));
				int32_t *got = calloc((size_t)len * 2, sizeof(int32_t));
				struct tabby_sfx_options so;
				tabby_sfx *pool;
				tabby_sfx_sound_id snd;
				tabby_sfx_voice_id v;
				tabby_music *m = tst_player(out);
				tabby_stream *s = tst_stream(tf->d, tf->n);
				tabby_music_id id;
				struct tabby_music_status st;
				uint32_t i;

				tabby_sfx_options_default(&so);
				so.rate = out;
				TST_CHECK(tabby_sfx_create(&pool, &so) == TABBY_SFX_OK);
				TST_CHECK(tabby_sfx_sound_from_pcm(pool, pcm.s16, pcm.frames, 16, pcm.channels, pcm.rate, 0, &snd) == TABBY_SFX_OK);
				TST_CHECK(tabby_sfx_voice_create(pool, snd, &v) == TABBY_SFX_OK);
				TST_CHECK(tabby_sfx_voice_set_volume(pool, v, -601) == TABBY_SFX_OK);
				TST_CHECK(tabby_sfx_voice_play(pool, v, loop) == TABBY_SFX_OK);
				TST_CHECK(tabby_sfx_mix_s32(pool, want, len) == TABBY_SFX_OK);

				TST_CHECK(m && s);
				TST_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK);
				/* 5000 of 10000 is BASS's -601 */
				TST_CHECK(tabby_music_set_volume(m, id, 5000) == TABBY_SFX_OK);
				TST_CHECK(tabby_music_play(m, id, 0, loop ? TABBY_STREAM_LOOP_WHOLE : TABBY_STREAM_LOOP_OFF) == TABBY_SFX_OK);
				tst_mix(m, got, len, &seed);
				for (i = 0; i < len * 2; i++)
					TST_CHECK_MSG(got[i] == want[i], "%s at %lu Hz, loop %d: sample %lu is %ld, the voice gives %ld",
						tf->name, (unsigned long)out, loop, (unsigned long)i, (long)got[i], (long)want[i]);
				TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK);
				if (!loop) {
					TST_CHECK(st.state == TABBY_MUSIC_STOPPED && st.ended);
					TST_CHECK_MSG(st.position == pcm.frames, "%s at %lu: position %llu of %lu", tf->name, (unsigned long)out, (unsigned long long)st.position, (unsigned long)pcm.frames);
					TST_CHECK(tabby_sfx_voices_playing(pool) == 0);
				} else {
					uint32_t frame;
					TST_CHECK(st.state == TABBY_MUSIC_PLAYING);
					TST_CHECK(tabby_sfx_voice_status(pool, v, &frame) == (TABBY_SFX_STATUS_PLAYING | TABBY_SFX_STATUS_LOOPING));
					/* a looping stream of unknown length can't say where in the loop
					 * it is after its first turn */
					struct tabby_stream_info si;
					TST_CHECK(tabby_stream_get_info(s, &si) == TABBY_DECODE_OK);
					if (si.frames_exact)
						TST_CHECK_MSG(st.position == frame, "%s: position %llu, the voice is at %lu", tf->name,
							(unsigned long long)st.position, (unsigned long)frame);
				}
				tabby_music_destroy(m);
				tabby_sfx_destroy(pool);
				free(want);
				free(got);
			}
		}
		tabby_decode_free(&pcm);
	}
	return TST_PASS;
}

/* Mixes a fresh accumulator of n frames and returns its left side */
static void tst_mix_left(tabby_music *m, int32_t *left, uint32_t n, uint32_t *seed)
{
	int32_t *acc = calloc((size_t)n * 2, sizeof(int32_t));
	uint32_t i;

	tst_mix(m, acc, n, seed);
	for (i = 0; i < n; i++)
		left[i] = acc[2 * i];
	free(acc);
}

static testresult_t test_music_fade(void)
{
	struct tst_buf dc = tst_wav_dc(44100, 200000, 20000);
	uint32_t seed = 0x5eed0005;
	int32_t *out = malloc(sizeof(int32_t) * 200000);
	int32_t level[3];
	tabby_music *m = tst_player(44100);
	tabby_music_id id;
	struct tabby_music_status st;
	uint32_t i;
	int k;

	TST_CHECK(m);
	TST_CHECK(tabby_music_add(m, tst_stream(dc.d, dc.n), &id) == TABBY_SFX_OK);

	/* the steady output at three volumes */
	for (k = 0; k < 3; k++) {
		static const uint32_t vols[3] = { 10000, 3000, 0 };
		TST_CHECK(tabby_music_set_volume(m, id, vols[k]) == TABBY_SFX_OK);
		TST_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
		tst_mix_left(m, out, 100, &seed);
		level[k] = out[50];
		for (i = 0; i < 100; i++)
			TST_CHECK(out[i] == level[k]);
	}
	TST_CHECK(level[0] == 20000 && level[2] == 0 && level[1] > 0 && level[1] < level[0]);

	/* in from silence: up all the way, never down, exactly at the level */
	TST_CHECK(tabby_music_set_volume(m, id, 0) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_fade(m, id, 10000, 44100, TABBY_MUSIC_FADE_KEEP) == TABBY_SFX_OK);
	tst_mix_left(m, out, 60000, &seed);
	TST_CHECK(out[0] == 0);
	for (i = 1; i < 60000; i++)
		TST_CHECK_MSG(out[i] >= out[i - 1], "fade in goes down at frame %lu", (unsigned long)i);
	TST_CHECK(out[44100 - 64] < level[0]);
	for (i = 44100; i < 60000; i++)
		TST_CHECK(out[i] == level[0]);
	TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK && !st.fading && st.volume == 10000);

	/* down to 3000 over an odd length, with the global volume at half */
	TST_CHECK(tabby_music_set_global_volume(m, 10000) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_fade(m, id, 3000, 12345, TABBY_MUSIC_FADE_KEEP) == TABBY_SFX_OK);
	tst_mix_left(m, out, 20000, &seed);
	for (i = 1; i < 20000; i++)
		TST_CHECK(out[i] <= out[i - 1]);
	for (i = 12345; i < 20000; i++)
		TST_CHECK(out[i] == level[1]);

	/* the global volume multiplies: 6000 of 5000 is the same as 3000 */
	TST_CHECK(tabby_music_set_global_volume(m, 5000) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_set_volume(m, id, 6000) == TABBY_SFX_OK);
	tst_mix_left(m, out, 100, &seed);
	TST_CHECK(out[99] == level[1]);
	TST_CHECK(tabby_music_set_global_volume(m, 10000) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_set_global_volume(m, 10001) == TABBY_SFX_ERR_ARGUMENT);

	/* out to silence and stop, exactly at the end of the fade */
	TST_CHECK(tabby_music_set_volume(m, id, 10000) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_fade(m, id, 0, 1000, TABBY_MUSIC_FADE_STOP) == TABBY_SFX_OK);
	tst_mix_left(m, out, 3000, &seed);
	for (i = 1; i < 1000; i++)
		TST_CHECK(out[i] <= out[i - 1]);
	TST_CHECK(out[999] > 0);
	for (i = 1000; i < 3000; i++)
		TST_CHECK(out[i] == 0);
	TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK && st.state == TABBY_MUSIC_STOPPED && !st.ended);
	TST_CHECK(st.volume == 0);

	/* a fade to pause, then resume at the faded level */
	TST_CHECK(tabby_music_set_volume(m, id, 10000) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_fade(m, id, 3000, 500, TABBY_MUSIC_FADE_PAUSE) == TABBY_SFX_OK);
	tst_mix_left(m, out, 1000, &seed);
	for (i = 500; i < 1000; i++)
		TST_CHECK(out[i] == 0);
	TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK && st.state == TABBY_MUSIC_PAUSED);
	TST_CHECK(tabby_music_resume(m, id) == TABBY_SFX_OK);
	tst_mix_left(m, out, 10, &seed);
	TST_CHECK(out[0] == level[1] && out[9] == level[1]);

	/* errors */
	TST_CHECK(tabby_music_fade(m, id, 10001, 5, 0) == TABBY_SFX_ERR_ARGUMENT);
	TST_CHECK(tabby_music_fade(m, id, 100, 5, 3) == TABBY_SFX_ERR_ARGUMENT);
	TST_CHECK(tabby_music_set_volume(m, id, 10001) == TABBY_SFX_ERR_ARGUMENT);

	tabby_music_destroy(m);
	free(dc.d);
	free(out);
	return TST_PASS;
}

/* Pausing for a while and resuming gives the same samples, with the pause
 * in between, as playing straight through, fade and resampling included */
static testresult_t test_music_pause(void)
{
	static const struct { const uint8_t *d; size_t n; } files[] = {
		{ tsv_vorbis_pages, sizeof(tsv_vorbis_pages) },
		{ tsv_mp3_8k, sizeof(tsv_mp3_8k) },
	};
	static const uint32_t rates[] = { 44100, 48000 };
	uint32_t seed = 0x5eed0006;
	size_t f, r;

	for (f = 0; f < ARRAY_SIZE(files); f++) {
		for (r = 0; r < ARRAY_SIZE(rates); r++) {
			const uint32_t total = 60000, p_at = 12345, p_len = 7000;
			int32_t *a = calloc((size_t)total * 2, sizeof(int32_t));
			int32_t *b = calloc((size_t)(total + p_len) * 2, sizeof(int32_t));
			tabby_music *ma = tst_player(rates[r]), *mb = tst_player(rates[r]);
			tabby_music_id ia, ib;
			struct tabby_music_status sa, sb;
			uint32_t i;

			TST_CHECK(ma && mb);
			TST_CHECK(tabby_music_add(ma, tst_stream(files[f].d, files[f].n), &ia) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_add(mb, tst_stream(files[f].d, files[f].n), &ib) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_play(ma, ia, 777, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_play(mb, ib, 777, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_fade(ma, ia, 2500, 20000, TABBY_MUSIC_FADE_KEEP) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_fade(mb, ib, 2500, 20000, TABBY_MUSIC_FADE_KEEP) == TABBY_SFX_OK);

			tst_mix(ma, a, total, &seed);

			tst_mix(mb, b, p_at, &seed);
			TST_CHECK(tabby_music_pause(mb, ib) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_status(mb, ib, &sb) == TABBY_SFX_OK && sb.state == TABBY_MUSIC_PAUSED);
			tst_mix(mb, b + (size_t)p_at * 2, p_len, &seed);
			TST_CHECK(tabby_music_resume(mb, ib) == TABBY_SFX_OK);
			tst_mix(mb, b + (size_t)(p_at + p_len) * 2, total - p_at, &seed);

			for (i = 0; i < p_at * 2; i++)
				TST_CHECK_MSG(a[i] == b[i], "file %lu rate %lu sample %lu: %ld vs %ld", (unsigned long)f, (unsigned long)rates[r], (unsigned long)i, (long)a[i], (long)b[i]);
			for (i = 0; i < p_len * 2; i++)
				TST_CHECK(b[p_at * 2 + i] == 0);
			for (i = p_at * 2; i < total * 2; i++)
				TST_CHECK_MSG(a[i] == b[i + p_len * 2], "file %lu at %lu Hz: sample %lu differs after the pause",
					(unsigned long)f, (unsigned long)rates[r], (unsigned long)i);
			TST_CHECK(tabby_music_status(ma, ia, &sa) == TABBY_SFX_OK);
			TST_CHECK(tabby_music_status(mb, ib, &sb) == TABBY_SFX_OK);
			TST_CHECK(sa.position == sb.position && sa.volume == sb.volume && sa.volume == 2500);
			tabby_music_destroy(ma);
			tabby_music_destroy(mb);
			free(a);
			free(b);
		}
	}
	return TST_PASS;
}

static testresult_t test_music_api(void)
{
	struct tabby_music_options mo;
	tabby_music *m;
	tabby_music_id ids[3], id;
	struct tabby_music_status st;
	tabby_stream *s;
	int32_t acc[64];
	int k;

	TST_CHECK(tabby_music_create(NULL, NULL) == TABBY_SFX_ERR_ARGUMENT);
	tabby_music_options_default(&mo);
	mo.rate = 3999;
	TST_CHECK(tabby_music_create(&m, &mo) == TABBY_SFX_ERR_ARGUMENT && !m);
	tabby_music_options_default(&mo);
	mo.max_streams = 0;
	TST_CHECK(tabby_music_create(&m, &mo) == TABBY_SFX_ERR_ARGUMENT);
	tabby_music_options_default(&mo);
	mo.max_streams = 2;
	TST_CHECK(tabby_music_create(&m, &mo) == TABBY_SFX_OK);

	for (k = 0; k < 2; k++)
		TST_CHECK(tabby_music_add(m, tst_stream(tdv_cbr_mono, sizeof(tdv_cbr_mono)), &ids[k]) == TABBY_SFX_OK);
	s = tst_stream(tdv_cbr_mono, sizeof(tdv_cbr_mono));
	TST_CHECK(tabby_music_add(m, s, &ids[2]) == TABBY_SFX_ERR_FULL && ids[2] == TABBY_MUSIC_ID_NONE);
	TST_CHECK(ids[0] != ids[1] && ids[0] && ids[1]);

	/* a removed ID stops working, and the slot comes back with a new one */
	TST_CHECK(tabby_music_remove(m, ids[0]) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_remove(m, ids[0]) == TABBY_SFX_ERR_ID);
	TST_CHECK(tabby_music_play(m, ids[0], 0, 0) == TABBY_SFX_ERR_ID);
	TST_CHECK(tabby_music_status(m, ids[0], &st) == TABBY_SFX_ERR_ID);
	TST_CHECK(tabby_music_add(m, s, &id) == TABBY_SFX_OK && id != ids[0]);
	TST_CHECK(tabby_music_pause(m, 0) == TABBY_SFX_ERR_ID);
	TST_CHECK(tabby_music_resume(m, 12345) == TABBY_SFX_ERR_ID);
	TST_CHECK(tabby_music_stop(NULL, id) == TABBY_SFX_ERR_ARGUMENT);

	/* play past the end is refused, a loop mode it doesn't know too */
	TST_CHECK(tabby_music_play(m, id, 5001, 0) == TABBY_SFX_ERR_ARGUMENT);
	TST_CHECK(tabby_music_play(m, id, 0, 9) == TABBY_SFX_ERR_ARGUMENT);
	TST_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_POINTS) == TABBY_SFX_ERR_ARGUMENT);

	/* stopped music adds nothing; a start offset starts there */
	memset(acc, 0, sizeof(acc));
	TST_CHECK(tabby_music_mix_s32(m, acc, 32) == TABBY_SFX_OK);
	for (k = 0; k < 64; k++)
		TST_CHECK(acc[k] == 0);
	TST_CHECK(tabby_music_play(m, id, 4990, 0) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK && st.position == 4990 && st.state == TABBY_MUSIC_PLAYING);
	/* the MP3 is at 22050 and the player at 44100: 10 frames take 20 */
	TST_CHECK(tabby_music_mix_s32(m, acc, 20) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_status(m, id, &st) == TABBY_SFX_OK && st.state == TABBY_MUSIC_STOPPED && st.ended);
	TST_CHECK(tabby_music_mix_s32(m, NULL, 0) == TABBY_SFX_OK);
	TST_CHECK(tabby_music_mix_s32(m, NULL, 5) == TABBY_SFX_ERR_ARGUMENT);

	tabby_music_destroy(m);
	tabby_music_destroy(NULL);
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* cut and damaged files */

/* Opens d through memory, or through an io that claims `claim` bytes and
 * has n, and plays it every way: reads, seeks, a loop */
static testresult_t tst_abuse(const uint8_t *d, size_t n, uint64_t claim, int use_io, uint32_t *seed,
	const struct tabby_decode_options *opt, struct tabby_pcm *whole, int *compared)
{
	tabby_stream *s = NULL;
	struct tst_io io;
	struct tabby_stream_info info;
	int e;

	if (use_io) {
		struct tabby_stream_io sio = { tst_io_read, tst_io_seek, &io };

		memset(&io, 0, sizeof(io));
		io.d = d;
		io.n = n;
		io.seed = tst_rand(seed) | 1;
		e = tabby_stream_open_io(&s, &sio, claim, opt);
	} else {
		e = tabby_stream_open_memory(&s, d, n, opt);
	}
	TST_CHECK(e <= 0 && e >= TABBY_DECODE_ERR_EMPTY);
	if (e != TABBY_DECODE_OK) {
		TST_CHECK(!s);
		return TST_PASS;
	}
	TST_CHECK(tabby_stream_get_info(s, &info) == TABBY_DECODE_OK);
	TST_CHECK(info.channels >= 1 && info.channels <= TABBY_DECODE_MAX_CHANNELS && info.rate > 0);
	{
		const uint32_t cap = 200000;
		int16_t *s16 = malloc((size_t)cap * info.channels * 2);
		float *f32 = malloc((size_t)cap * info.channels * 4);
		uint32_t total = 0, got;
		uint64_t bad;
		int k;

		TST_CHECK(tst_read(s, s16, f32, cap, seed, &total) == TABBY_DECODE_OK);
		TST_CHECK(total < cap);
		/* a file cut short, in memory, streams what tabby_decode gives */
		if (whole && !use_io) {
			TST_CHECK_MSG(total == whole->frames, "%lu bytes: %lu frames streamed, %lu decoded",
				(unsigned long)n, (unsigned long)total, (unsigned long)whole->frames);
			TST_CHECK_MSG(tst_same(whole, 0, s16, f32, total, &bad), "%lu bytes: frame %llu differs",
				(unsigned long)n, (unsigned long long)bad);
			(*compared)++;
		}
		for (k = 0; k < 6; k++) {
			uint64_t t = total ? tst_rand(seed) % (total + 1) : 0;
			e = tabby_stream_seek(s, t);
			TST_CHECK(e == TABBY_DECODE_OK || e == TABBY_DECODE_ERR_ARGUMENT);
			TST_CHECK(tabby_stream_read_s16(s, s16, 1 + tst_rand(seed) % 5000, &got) == TABBY_DECODE_OK);
		}
		if (total > 2) {
			TST_CHECK(tabby_stream_set_loop_points(s, total / 3, total) == TABBY_DECODE_OK);
			TST_CHECK(tabby_stream_read_f32(s, f32, 1 + tst_rand(seed) % 9000, &got) == TABBY_DECODE_OK);
		}
		TST_CHECK(tabby_stream_set_loop(s, TABBY_STREAM_LOOP_WHOLE) == TABBY_DECODE_OK);
		TST_CHECK(tabby_stream_read_s16(s, s16, 1 + tst_rand(seed) % 9000, &got) == TABBY_DECODE_OK);
		free(s16);
		free(f32);
	}
	tabby_stream_close(s);
	return TST_PASS;
}

static testresult_t test_fuzz(void)
{
	uint32_t seed = 0x5eed0007;
	size_t f;
	long compared_total = 0;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		const struct tst_file *tf = &tst_files[f];
		uint8_t *copy = malloc(tf->n);
		size_t n;
		int m, compared = 0;

		/* cut at every length up to 600 bytes, then in steps */
		for (n = 0; n <= tf->n; n += (n < 600 ? 1 : 1 + n / 50)) {
			struct tabby_decode_options opt;
			struct tabby_pcm whole;
			int ok;

			tst_options(&opt, (int)(n & 1), (int)((n >> 1) & 1));
			ok = (tabby_decode(tf->d, n, &opt, &whole) == TABBY_DECODE_OK);
			if (tst_abuse(tf->d, n, n, 0, &seed, &opt, ok ? &whole : NULL, &compared) != TST_PASS
			    || tst_abuse(tf->d, n, n, 1, &seed, &opt, NULL, &compared) != TST_PASS
			    || tst_abuse(tf->d, n, tf->n, 1, &seed, &opt, NULL, &compared) != TST_PASS) {
				printf("  %s cut to %lu bytes\n", tf->name, (unsigned long)n);
				return TST_FAIL;
			}
			if (ok)
				tabby_decode_free(&whole);
		}

		/* random damage */
		for (m = 0; m < 150; m++) {
			int k, hits = 1 + (int)(tst_rand(&seed) % 8);

			memcpy(copy, tf->d, tf->n);
			for (k = 0; k < hits; k++)
				copy[tst_rand(&seed) % tf->n] = (uint8_t)tst_rand(&seed);
			if (tst_abuse(copy, tf->n, tf->n, (int)(m & 1), &seed, NULL, NULL, &compared) != TST_PASS) {
				printf("  %s damaged, try %d\n", tf->name, m);
				return TST_FAIL;
			}
		}
		compared_total += compared;
		free(copy);
	}
	TST_CHECK(compared_total > 1000);
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* the caller's allocator */

#define TST_MAX_BLOCKS 64

struct tst_alloc {
	void *p[TST_MAX_BLOCKS];
	size_t size[TST_MAX_BLOCKS];
	int live, calls, fail_at, bad_free;
};

static void *tst_alloc_fn(void *user, size_t size)
{
	struct tst_alloc *a = user;
	int i;

	a->calls++;
	if (a->fail_at && a->calls >= a->fail_at)
		return NULL;
	for (i = 0; i < TST_MAX_BLOCKS; i++) {
		if (!a->p[i]) {
			a->p[i] = malloc(size);
			a->size[i] = size;
			a->live++;
			return a->p[i];
		}
	}
	return NULL;
}

static void tst_free_fn(void *user, void *ptr, size_t size)
{
	struct tst_alloc *a = user;
	int i;

	for (i = 0; i < TST_MAX_BLOCKS; i++) {
		if (a->p[i] == ptr) {
			if (a->size[i] != size)
				a->bad_free++;
			free(ptr);
			a->p[i] = NULL;
			a->live--;
			return;
		}
	}
	a->bad_free++;
}

/* Opens, plays every way, closes. Returns the open's result. */
static int tst_alloc_run(const struct tst_file *tf, int use_io, struct tst_alloc *a, int *calls_after_open)
{
	struct tabby_decode_allocator al = { tst_alloc_fn, tst_free_fn, a };
	struct tabby_decode_options opt;
	tabby_stream *s;
	struct tst_io io;
	int e, before;

	tst_options(&opt, 0, 1);
	opt.allocator = &al;
	e = tst_open(&s, tf->d, tf->n, &opt, use_io, &io, 77);
	if (e != TABBY_DECODE_OK)
		return e;
	before = a->calls;
	{
		static int16_t buf[4096 * 8];
		uint32_t got;
		int k;

		tabby_stream_set_loop(s, TABBY_STREAM_LOOP_WHOLE);
		for (k = 0; k < 20; k++) {
			tabby_stream_seek(s, (uint64_t)k * 997 % (s->r.frames + 1));
			tabby_stream_read_s16(s, buf, 4096, &got);
		}
	}
	*calls_after_open = a->calls - before;
	tabby_stream_close(s);
	return TABBY_DECODE_OK;
}

static testresult_t test_allocator(void)
{
	size_t f;

	tst_make_files();
	for (f = 0; f < tst_nfiles; f++) {
		int use_io;

		for (use_io = 0; use_io <= 1; use_io++) {
			struct tst_alloc a;
			int calls, k, after = -1;

			memset(&a, 0, sizeof(a));
			TST_CHECK(tst_alloc_run(&tst_files[f], use_io, &a, &after) == TABBY_DECODE_OK);
			TST_CHECK(a.live == 0 && !a.bad_free);
			/* nothing is allocated after opening: not reading, seeking
			 * or looping */
			TST_CHECK_MSG(after == 0, "%s: %d allocations after opening", tst_files[f].name, after);
			calls = a.calls;
			for (k = 1; k <= calls; k++) {
				memset(&a, 0, sizeof(a));
				a.fail_at = k;
				TST_CHECK(tst_alloc_run(&tst_files[f], use_io, &a, &after) == TABBY_DECODE_ERR_NOMEM);
				TST_CHECK(a.live == 0 && !a.bad_free);
			}
		}
	}

	/* the player */
	{
		struct tst_alloc a;
		struct tabby_sfx_allocator al = { tst_alloc_fn, tst_free_fn, &a };
		struct tabby_music_options mo;
		int calls, k;

		for (k = 0;; k++) {
			tabby_music *m = NULL;
			tabby_music_id id;
			int32_t acc[2 * 300];
			int e;

			memset(&a, 0, sizeof(a));
			a.fail_at = k;
			tabby_music_options_default(&mo);
			mo.allocator = &al;
			e = tabby_music_create(&m, &mo);
			if (e == TABBY_SFX_OK) {
				tabby_stream *s = tst_stream(tsv_mp3_stereo, sizeof(tsv_mp3_stereo));
				e = tabby_music_add(m, s, &id);
				if (e != TABBY_SFX_OK)
					tabby_stream_close(s);
				else {
					calls = a.calls;
					TST_CHECK(tabby_music_play(m, id, 0, TABBY_STREAM_LOOP_WHOLE) == TABBY_SFX_OK);
					TST_CHECK(tabby_music_mix_s32(m, acc, 300) == TABBY_SFX_OK);
					/* mixing doesn't allocate */
					TST_CHECK(a.calls == calls);
				}
				tabby_music_destroy(m);
			}
			TST_CHECK(e == TABBY_SFX_OK || e == TABBY_SFX_ERR_NOMEM);
			TST_CHECK(a.live == 0 && !a.bad_free);
			if (e == TABBY_SFX_OK && k > 0)
				break;
			TST_CHECK(k < 50);
		}
	}
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */
/* arguments */

static testresult_t test_arguments(void)
{
	tabby_stream *s = (tabby_stream *)1;
	struct tabby_stream_io io = { tst_io_read, tst_io_seek, NULL };
	struct tabby_stream_io no_seek = { tst_io_read, NULL, NULL };
	struct tabby_decode_options opt;
	struct tabby_stream_info info;
	uint32_t got = 5;
	int16_t buf[8];

	TST_CHECK(tabby_stream_open_memory(NULL, tdv_cbr_mono, 10, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_open_memory(&s, NULL, 10, NULL) == TABBY_DECODE_ERR_ARGUMENT && !s);
	TST_CHECK(tabby_stream_open_io(&s, NULL, 10, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_open_io(&s, &no_seek, 10, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_options_default(&opt);
	opt.rounding = 5;
	TST_CHECK(tabby_stream_open_memory(&s, tdv_cbr_mono, sizeof(tdv_cbr_mono), &opt) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_open_memory(&s, "hello world", 11, NULL) == TABBY_DECODE_ERR_FORMAT);
	(void)io;

	TST_CHECK(tabby_stream_open_memory(&s, tdv_cbr_mono, sizeof(tdv_cbr_mono), NULL) == TABBY_DECODE_OK);
	TST_CHECK(tabby_stream_get_info(NULL, &info) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_get_info(s, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_read_s16(s, NULL, 4, &got) == TABBY_DECODE_ERR_ARGUMENT && got == 0);
	TST_CHECK(tabby_stream_read_s16(s, buf, 4, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_read_s16(s, NULL, 0, &got) == TABBY_DECODE_OK && got == 0);
	TST_CHECK(tabby_stream_seek(NULL, 0) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_seek(s, 5001) == TABBY_DECODE_ERR_ARGUMENT);
	TST_CHECK(tabby_stream_seek(s, 5000) == TABBY_DECODE_OK);
	TST_CHECK(tabby_stream_read_s16(s, buf, 4, &got) == TABBY_DECODE_OK && got == 0);
	TST_CHECK(tabby_stream_tell(NULL) == 0);
	TST_CHECK(tabby_stream_truncated(NULL) == 0);
	tabby_stream_close(s);
	tabby_stream_close(NULL);
	return TST_PASS;
}

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} tst_cases[] = {
	{ "arguments", test_arguments },
	{ "equal", test_equal },
	{ "seek", test_seek },
	{ "window", test_window },
	{ "loop", test_loop },
	{ "music_voice", test_music_voice },
	{ "music_fade", test_music_fade },
	{ "music_pause", test_music_pause },
	{ "music_api", test_music_api },
	{ "allocator", test_allocator },
	{ "fuzz", test_fuzz },
};

static int tst_run(size_t k)
{
	testresult_t t = tst_cases[k].fn();
	printf("%s  %s\n", t == TST_PASS ? "ok  " : "FAIL", tst_cases[k].name);
	fflush(stdout);
	return t == TST_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(tst_cases); k++)
			fails += tst_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(tst_cases); k++)
			if (!strcmp(argv[a], tst_cases[k].name))
				break;
		if (k == ARRAY_SIZE(tst_cases)) {
			fprintf(stderr, "stream-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += tst_run(k);
	}
	return fails ? 1 : 0;
}
