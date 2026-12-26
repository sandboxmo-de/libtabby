/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Tests for the file decoder (include/tabby/decode.h).
 *
 *   decode-test [case...]
 *
 * With no arguments every case runs; otherwise only the named ones. The
 * "hashes" case prints a hash of every sample the MP3 and Vorbis vectors
 * decode to, under each rounding and trim setting, and the test scripts
 * compare that against tests/decode/decode-hashes.txt. The FLAC vectors in
 * flac-vectors.h are lossless, so the "flac" case checks them sample for
 * sample against the signals that were encoded. */

/* WAV and AU files are built here for every encoding the readers take, with
 * the expected samples worked out from the values that went in. The MP3 and
 * Vorbis vectors in decode-vectors.h are LAME and FFmpeg encodings of a sine
 * made by tools/gen-decode-vectors.py, and the ones in floor0-vectors.h come
 * with the samples tools/gen-vorbis-floor0-vectors.py worked out for them. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/decode.h"

#include "decode-vectors.h"
#include "flac-vectors.h"
#include "floor0-vectors.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

typedef enum { TDT_PASS, TDT_FAIL } testresult_t;

#define TDT_CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return TDT_FAIL; \
		} \
	} while (0)

#define TDT_CHECK_MSG(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s: ", __FILE__, __LINE__, #cond); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			return TDT_FAIL; \
		} \
	} while (0)

/* ------------------------------------------------------------------------ */
/* building files */

struct tdt_buf {
	uint8_t *d;
	size_t n, cap;
};

static void tdt_init(struct tdt_buf *b)
{
	b->cap = 1 << 16;
	b->n = 0;
	b->d = malloc(b->cap);
}

static void tdt_bytes(struct tdt_buf *b, const void *p, size_t n)
{
	if (b->n + n > b->cap) {
		while (b->n + n > b->cap)
			b->cap *= 2;
		b->d = realloc(b->d, b->cap);
	}
	memcpy(b->d + b->n, p, n);
	b->n += n;
}

static void tdt_u8(struct tdt_buf *b, unsigned v) { uint8_t x = (uint8_t)v; tdt_bytes(b, &x, 1); }
static void tdt_le16(struct tdt_buf *b, unsigned v) { tdt_u8(b, v); tdt_u8(b, v >> 8); }
static void tdt_le32(struct tdt_buf *b, uint32_t v) { tdt_le16(b, v & 0xFFFF); tdt_le16(b, v >> 16); }
static void tdt_be32(struct tdt_buf *b, uint32_t v) { tdt_u8(b, v >> 24); tdt_u8(b, v >> 16); tdt_u8(b, v >> 8); tdt_u8(b, v); }
static void tdt_put_le32_at(struct tdt_buf *b, size_t at, uint32_t v)
{
	b->d[at] = v & 0xFF; b->d[at + 1] = (v >> 8) & 0xFF; b->d[at + 2] = (v >> 16) & 0xFF; b->d[at + 3] = v >> 24;
}

static uint32_t tdt_rand(uint32_t *s)
{
	uint32_t x = *s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* ------------------------------------------------------------------------ */
/* reference conversions, written independently of the library's */

static int16_t tdt_ref_away(float x)
{
	double y;

	if (isnan(x))
		return 0;
	if (x > 1.0f) x = 1.0f;
	if (x < -1.0f) x = -1.0f;
	y = floor(fabs((double)x * 32768.0) + 0.5);
	if (x < 0)
		y = -y;
	return (int16_t)(y > 32767 ? 32767 : y);
}

static int16_t tdt_ref_even(float x)
{
	double y;

	if (isnan(x))
		return 0;
	y = nearbyint((double)x * 32768.0); /* the default rounding mode is to nearest, ties to even */
	if (y > 32767) return 32767;
	if (y < -32768) return -32768;
	return (int16_t)y;
}

static int16_t tdt_ref_ulaw(uint8_t u)
{
	int e, m, mag;

	u = (uint8_t)~u;
	e = (u >> 4) & 7;
	m = u & 15;
	mag = 4 * (((2 * m + 33) << e) - 33);
	return (int16_t)((u & 0x80) ? -mag : mag);
}

static int16_t tdt_ref_alaw(uint8_t a)
{
	int e, m, mag;

	a ^= 0x55;
	e = (a >> 4) & 7;
	m = a & 15;
	mag = e ? ((2 * m + 33) * 8) << (e - 1) : 16 * m + 8;
	return (int16_t)((a & 0x80) ? mag : -mag);
}

/* ------------------------------------------------------------------------ */
/* a test signal: full-scale 32-bit values with the edges in it */

#define TDT_FRAMES 300

static void tdt_signal(int32_t *v, size_t n, uint32_t seed)
{
	static const int32_t edges[] = {
		0, -1, 1, INT32_MAX, INT32_MIN, 0x00008000, -0x00008000, 0x7FFF0000, -0x7FFF0000,
		0x00800000, 0x40000000, -0x40000000, 0x12345678, -0x12345678,
	};
	size_t i;

	for (i = 0; i < n; i++)
		v[i] = (i < ARRAY_SIZE(edges)) ? edges[i] : (int32_t)tdt_rand(&seed);
}

static float tdt_float_value(size_t i, uint32_t *seed)
{
	static const float special[] = {
		0.0f, -0.0f, 1.0f, -1.0f, 2.0f, -2.0f, 0.5f, -0.5f,
		0.5f / 32768, -0.5f / 32768, 1.5f / 32768, -1.5f / 32768, 2.5f / 32768, -2.5f / 32768,
		32766.5f / 32768, -32767.5f / 32768, 32767.5f / 32768, 1e30f, -1e30f, 1e-40f,
	};
	if (i < ARRAY_SIZE(special))
		return special[i];
	if (i == ARRAY_SIZE(special))
		return NAN;
	return ((float)(int32_t)tdt_rand(seed) / 2147483648.0f) * 1.1f;
}

/* the expected s16 of a full-scale value stored in `bits` bits */
static int16_t tdt_expect_int(int32_t v, int bits)
{
	/* keep the top `bits` bits, then take the top 16 of the 32 */
	uint32_t u = (uint32_t)v & (bits == 32 ? 0xFFFFFFFFu : ~((1u << (32 - bits)) - 1));
	return (int16_t)((int32_t)u >> 16);
}

static float tdt_expect_int_f(int32_t v, int bits)
{
	uint32_t u = (uint32_t)v & (bits == 32 ? 0xFFFFFFFFu : ~((1u << (32 - bits)) - 1));
	return (float)((double)(int32_t)u / 2147483648.0);
}

/* ------------------------------------------------------------------------ */
/* WAV and AU writers */

struct tdt_wav {
	unsigned tag;      /* WAVE format tag; 0xFFFE wraps sub_tag */
	unsigned sub_tag;
	int channels;
	uint32_t rate;
	int bits, block_align;
	const uint8_t *data;
	size_t data_len;
	uint32_t data_len_field; /* written as the data chunk's size if not 0 */
	int smpl;                /* add a smpl chunk with loop_start..loop_last */
	uint32_t loop_start, loop_last, loop_type;
	int junk_before_fmt;     /* an odd-length chunk, padded */
	int odd_before_data;     /* one of 33 bytes, without its pad byte */
};

static void tdt_make_wav(struct tdt_buf *b, const struct tdt_wav *w)
{
	static const uint8_t tail[14] = { 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71 };
	const int ext = (w->tag == 0xFFFE);

	tdt_init(b);
	tdt_bytes(b, "RIFF", 4);
	tdt_le32(b, 0);
	tdt_bytes(b, "WAVE", 4);
	if (w->junk_before_fmt) {
		tdt_bytes(b, "JUNK", 4);
		tdt_le32(b, 3);
		tdt_bytes(b, "abc\0", 4);
	}
	tdt_bytes(b, "fmt ", 4);
	tdt_le32(b, ext ? 40 : (w->tag == 1 ? 16 : 18));
	tdt_le16(b, w->tag);
	tdt_le16(b, w->channels);
	tdt_le32(b, w->rate);
	tdt_le32(b, w->rate * w->block_align);
	tdt_le16(b, w->block_align);
	tdt_le16(b, w->bits);
	if (ext) {
		tdt_le16(b, 22);
		tdt_le16(b, w->bits);
		tdt_le32(b, 0);
		tdt_le16(b, w->sub_tag);
		tdt_bytes(b, tail, sizeof(tail));
	} else if (w->tag != 1) {
		tdt_le16(b, 0);
	}
	if (w->smpl) {
		int i;
		tdt_bytes(b, "smpl", 4);
		tdt_le32(b, 36 + 24);
		for (i = 0; i < 7; i++)
			tdt_le32(b, 0);
		tdt_le32(b, 1); /* one loop */
		tdt_le32(b, 0);
		tdt_le32(b, 0); /* cue id */
		tdt_le32(b, w->loop_type);
		tdt_le32(b, w->loop_start);
		tdt_le32(b, w->loop_last);
		tdt_le32(b, 0);
		tdt_le32(b, 0);
	}
	if (w->odd_before_data) {
		tdt_bytes(b, "dep ", 4);
		tdt_le32(b, 33);
		tdt_bytes(b, "a chunk without the pad byte here", 33);
	}
	tdt_bytes(b, "data", 4);
	tdt_le32(b, w->data_len_field ? w->data_len_field : (uint32_t)w->data_len);
	tdt_bytes(b, w->data, w->data_len);
	if (w->data_len & 1)
		tdt_u8(b, 0);
	tdt_put_le32_at(b, 4, (uint32_t)(b->n - 8));
}

static void tdt_make_au(struct tdt_buf *b, uint32_t enc, int channels, uint32_t rate,
	const uint8_t *data, size_t len, uint32_t size_field, uint32_t offset)
{
	tdt_init(b);
	tdt_bytes(b, ".snd", 4);
	tdt_be32(b, offset);
	tdt_be32(b, size_field);
	tdt_be32(b, enc);
	tdt_be32(b, rate);
	tdt_be32(b, channels);
	while (b->n < offset)
		tdt_u8(b, 0);
	tdt_bytes(b, data, len);
}

/* ------------------------------------------------------------------------ */
/* one encoding, both containers */

enum { TDT_INT, TDT_U8, TDT_F32, TDT_F64, TDT_ULAW, TDT_ALAW };

struct tdt_case {
	int kind;
	int bits;       /* integer bits that matter */
	int bytes;      /* container */
	unsigned wav_tag;
	uint32_t au_enc; /* 0 if AU has no such encoding */
	int codec;
};

static const struct tdt_case tdt_cases[] = {
	{ TDT_U8,   8,  1, 1, 0,  TABBY_DECODE_CODEC_PCM_U8 },
	{ TDT_INT,  8,  1, 0, 2,  TABBY_DECODE_CODEC_PCM_S8 },
	{ TDT_INT,  12, 2, 1, 0,  TABBY_DECODE_CODEC_PCM_S16 },
	{ TDT_INT,  16, 2, 1, 3,  TABBY_DECODE_CODEC_PCM_S16 },
	{ TDT_INT,  20, 3, 1, 0,  TABBY_DECODE_CODEC_PCM_S24 },
	{ TDT_INT,  24, 3, 1, 4,  TABBY_DECODE_CODEC_PCM_S24 },
	{ TDT_INT,  32, 4, 1, 5,  TABBY_DECODE_CODEC_PCM_S32 },
	{ TDT_F32,  32, 4, 3, 6,  TABBY_DECODE_CODEC_FLOAT32 },
	{ TDT_F64,  64, 8, 3, 7,  TABBY_DECODE_CODEC_FLOAT64 },
	{ TDT_ULAW, 8,  1, 7, 1,  TABBY_DECODE_CODEC_ULAW },
	{ TDT_ALAW, 8,  1, 6, 27, TABBY_DECODE_CODEC_ALAW },
};

/* Fills data (the bytes in the file's order) and the expected output */
static void tdt_encode(const struct tdt_case *tc, int channels, int big_endian,
	uint8_t *data, int16_t *s16, float *f32, int rounding)
{
	const size_t count = (size_t)TDT_FRAMES * channels;
	int32_t v[TDT_FRAMES * 2];
	uint32_t seed = 12345 + tc->bits * 7 + tc->kind;
	size_t i;
	int k;

	tdt_signal(v, count, 99 + tc->bits);
	for (i = 0; i < count; i++) {
		uint8_t *p = data + i * tc->bytes;

		switch (tc->kind) {
		case TDT_U8: {
			uint8_t b = (uint8_t)(((uint32_t)v[i] >> 24) ^ 0x80);
			p[0] = b;
			s16[i] = (int16_t)((b - 128) * 256);
			f32[i] = (float)(b - 128) / 128.0f;
			break;
		}
		case TDT_ULAW:
		case TDT_ALAW:
			p[0] = (uint8_t)i;
			s16[i] = (tc->kind == TDT_ULAW) ? tdt_ref_ulaw(p[0]) : tdt_ref_alaw(p[0]);
			f32[i] = s16[i] / 32768.0f;
			break;
		case TDT_F32: {
			float x = tdt_float_value(i, &seed);
			uint32_t u;
			memcpy(&u, &x, 4);
			for (k = 0; k < 4; k++)
				p[big_endian ? k : 3 - k] = (uint8_t)(u >> (24 - 8 * k));
			s16[i] = rounding ? tdt_ref_even(x) : tdt_ref_away(x);
			f32[i] = x;
			break;
		}
		case TDT_F64: {
			double x = (i == 3) ? 1e300 : (i == 4) ? -1e300 : (double)tdt_float_value(i, &seed) + 1e-12;
			float xf = (x > 3e38) ? 3e38f : (x < -3e38) ? -3e38f : (float)x;
			uint64_t u;
			memcpy(&u, &x, 8);
			for (k = 0; k < 8; k++)
				p[big_endian ? k : 7 - k] = (uint8_t)(u >> (56 - 8 * k));
			s16[i] = rounding ? tdt_ref_even(xf) : tdt_ref_away(xf);
			f32[i] = xf;
			break;
		}
		default: {
			/* integer, left-justified in its container */
			uint32_t u = (uint32_t)v[i] & (tc->bits == 32 ? 0xFFFFFFFFu : ~((1u << (32 - tc->bits)) - 1));
			for (k = 0; k < tc->bytes; k++) {
				uint8_t byte = (uint8_t)(u >> (24 - 8 * k));
				p[big_endian ? k : tc->bytes - 1 - k] = byte;
			}
			s16[i] = tdt_expect_int(v[i], tc->bits);
			f32[i] = tdt_expect_int_f(v[i], tc->bits);
			break;
		}
		}
	}
}

static int tdt_same_float(float a, float b)
{
	return (isnan(a) && isnan(b)) || !memcmp(&a, &b, sizeof(a));
}

static testresult_t tdt_check_pcm(const struct tabby_pcm *pcm, const int16_t *s16, const float *f32,
	int channels, uint32_t frames)
{
	size_t i;

	TDT_CHECK(pcm->channels == channels);
	TDT_CHECK(pcm->frames == frames);
	TDT_CHECK(pcm->s16 && pcm->f32);
	for (i = 0; i < (size_t)frames * channels; i++) {
		if (pcm->s16[i] != s16[i] || !tdt_same_float(pcm->f32[i], f32[i])) {
			printf("sample %d: got %d %.9g, want %d %.9g\n", (int)i, pcm->s16[i], pcm->f32[i], s16[i], f32[i]);
			return TDT_FAIL;
		}
	}
	return TDT_PASS;
}

static void tdt_options(struct tabby_decode_options *opt, int rounding)
{
	tabby_decode_options_default(opt);
	opt->outputs = TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32;
	opt->rounding = rounding;
}

static testresult_t test_tabby_decode_wav_encodings(void)
{
	size_t c;
	int ch, rounding, ext;

	for (c = 0; c < ARRAY_SIZE(tdt_cases); c++) {
		const struct tdt_case *tc = &tdt_cases[c];

		if (!tc->wav_tag)
			continue;
		for (ch = 1; ch <= 2; ch++)
		for (rounding = 0; rounding <= 1; rounding++)
		for (ext = 0; ext <= 1; ext++) {
			uint8_t data[TDT_FRAMES * 2 * 8];
			int16_t s16[TDT_FRAMES * 2];
			float f32[TDT_FRAMES * 2];
			struct tdt_wav w = { 0 };
			struct tdt_buf b;
			struct tabby_decode_options opt;
			struct tabby_decode_info info;
			struct tabby_pcm pcm;
			testresult_t t;

			tdt_encode(tc, ch, 0, data, s16, f32, rounding);
			w.tag = ext ? 0xFFFE : tc->wav_tag;
			w.sub_tag = tc->wav_tag;
			w.channels = ch;
			w.rate = 8000 + 1000 * (int)c;
			w.bits = (ext && tc->kind == TDT_INT) ? tc->bytes * 8 : tc->bits;
			w.block_align = tc->bytes * ch;
			w.data = data;
			w.data_len = (size_t)TDT_FRAMES * ch * tc->bytes;
			w.junk_before_fmt = ext;
			tdt_make_wav(&b, &w);

			tdt_options(&opt, rounding);
			TDT_CHECK(tabby_decode_probe(b.d, b.n, &opt, &info) == TABBY_DECODE_OK);
			TDT_CHECK(info.format == TABBY_DECODE_FORMAT_WAV);
			TDT_CHECK(info.codec == tc->codec);
			TDT_CHECK(info.channels == ch && info.rate == w.rate);
			TDT_CHECK(info.frames == TDT_FRAMES && info.frames_exact && !info.has_loop);

			TDT_CHECK(tabby_decode(b.d, b.n, &opt, &pcm) == TABBY_DECODE_OK);
			TDT_CHECK(pcm.format == TABBY_DECODE_FORMAT_WAV && pcm.codec == tc->codec);
			TDT_CHECK(pcm.rate == w.rate && !pcm.truncated && !pcm.has_loop);
			t = tdt_check_pcm(&pcm, s16, f32, ch, TDT_FRAMES);
			if (t != TDT_PASS) {
				printf("WAV case %d, %d channels, rounding %d, extensible %d\n", (int)c, ch, rounding, ext);
				return t;
			}
			tabby_decode_free(&pcm);
			TDT_CHECK(!pcm.s16 && !pcm.f32 && !pcm.frames);
			free(b.d);
		}
	}
	return TDT_PASS;
}

static testresult_t test_tabby_decode_au_encodings(void)
{
	size_t c;
	int ch, rounding, unknown_size;

	for (c = 0; c < ARRAY_SIZE(tdt_cases); c++) {
		const struct tdt_case *tc = &tdt_cases[c];

		if (!tc->au_enc)
			continue;
		for (ch = 1; ch <= 2; ch++)
		for (rounding = 0; rounding <= 1; rounding++)
		for (unknown_size = 0; unknown_size <= 1; unknown_size++) {
			uint8_t data[TDT_FRAMES * 2 * 8];
			int16_t s16[TDT_FRAMES * 2];
			float f32[TDT_FRAMES * 2];
			const size_t len = (size_t)TDT_FRAMES * ch * tc->bytes;
			struct tdt_buf b;
			struct tabby_decode_options opt;
			struct tabby_decode_info info;
			struct tabby_pcm pcm;
			testresult_t t;

			tdt_encode(tc, ch, 1, data, s16, f32, rounding);
			tdt_make_au(&b, tc->au_enc, ch, 8012, data, len,
				unknown_size ? 0xFFFFFFFFu : (uint32_t)len, unknown_size ? 24 : 32);

			tdt_options(&opt, rounding);
			TDT_CHECK(tabby_decode_probe(b.d, b.n, &opt, &info) == TABBY_DECODE_OK);
			TDT_CHECK(info.format == TABBY_DECODE_FORMAT_AU && info.codec == tc->codec);
			TDT_CHECK(info.channels == ch && info.rate == 8012 && info.frames == TDT_FRAMES);

			TDT_CHECK(tabby_decode(b.d, b.n, &opt, &pcm) == TABBY_DECODE_OK);
			TDT_CHECK(pcm.format == TABBY_DECODE_FORMAT_AU && !pcm.truncated);
			t = tdt_check_pcm(&pcm, s16, f32, ch, TDT_FRAMES);
			if (t != TDT_PASS) {
				printf("AU encoding %u, %d channels, rounding %d\n", (unsigned)tc->au_enc, ch, rounding);
				return t;
			}
			tabby_decode_free(&pcm);
			free(b.d);
		}
	}
	return TDT_PASS;
}

static testresult_t test_tabby_decode_g711(void)
{
	uint8_t data[256];
	struct tdt_buf b;
	struct tabby_pcm pcm;
	int i;

	for (i = 0; i < 256; i++)
		data[i] = (uint8_t)i;

	/* the end points of G.711's tables */
	TDT_CHECK(tdt_ref_ulaw(0x00) == -32124 && tdt_ref_ulaw(0x80) == 32124);
	TDT_CHECK(tdt_ref_ulaw(0xFF) == 0 && tdt_ref_ulaw(0x7F) == 0);
	TDT_CHECK(tdt_ref_alaw(0xAA) == 32256 && tdt_ref_alaw(0x2A) == -32256);
	TDT_CHECK(tdt_ref_alaw(0xD5) == 8 && tdt_ref_alaw(0x55) == -8);

	tdt_make_au(&b, 1, 1, 8000, data, 256, 256, 28);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 256 && pcm.s16 && !pcm.f32);
	for (i = 0; i < 128; i++) {
		/* the sign bit mirrors; within a half, larger codes are quieter */
		TDT_CHECK(pcm.s16[i] == -pcm.s16[i + 128]);
		if (i < 127)
			TDT_CHECK(pcm.s16[i] < pcm.s16[i + 1]);
	}
	tabby_decode_free(&pcm);
	free(b.d);

	tdt_make_au(&b, 27, 1, 8000, data, 256, 256, 28);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	for (i = 0; i < 128; i++)
		TDT_CHECK(pcm.s16[i] == -pcm.s16[i + 128]);
	tabby_decode_free(&pcm);
	free(b.d);
	return TDT_PASS;
}

static testresult_t test_tabby_decode_rounding(void)
{
	static const struct { float x; int16_t away, even; } v[] = {
		{ 0.5f / 32768, 1, 0 },       { -0.5f / 32768, -1, 0 },
		{ 1.5f / 32768, 2, 2 },       { -1.5f / 32768, -2, -2 },
		{ 2.5f / 32768, 3, 2 },       { -2.5f / 32768, -3, -2 },
		{ 32766.5f / 32768, 32767, 32766 }, { -32767.5f / 32768, -32768, -32768 },
		{ 1.0f, 32767, 32767 },       { -1.0f, -32768, -32768 },
		{ 4.0f, 32767, 32767 },       { -4.0f, -32768, -32768 },
		{ 0.25f / 32768, 0, 0 },      { -0.75f / 32768, -1, -1 },
	};
	size_t i;
	int rounding;

	for (rounding = 0; rounding <= 1; rounding++) {
		uint8_t data[ARRAY_SIZE(v) * 4 + 4];
		struct tabby_decode_options opt;
		struct tabby_pcm pcm;
		struct tdt_wav w = { 0 };
		struct tdt_buf b;
		float nan = NAN;

		for (i = 0; i < ARRAY_SIZE(v); i++)
			memcpy(data + 4 * i, &v[i].x, 4);
		memcpy(data + 4 * i, &nan, 4);
		/* the file is little-endian; so is every machine this test runs on
		 * except PowerPC, where the bytes need swapping */
		{
			const uint16_t probe = 1;
			if (*(const uint8_t *)&probe == 0) {
				size_t k;
				for (k = 0; k < sizeof(data); k += 4) {
					uint8_t t0 = data[k], t1 = data[k + 1];
					data[k] = data[k + 3]; data[k + 1] = data[k + 2];
					data[k + 2] = t1; data[k + 3] = t0;
				}
			}
		}
		w.tag = 3; w.channels = 1; w.rate = 44100; w.bits = 32; w.block_align = 4;
		w.data = data; w.data_len = sizeof(data);
		tdt_make_wav(&b, &w);

		tabby_decode_options_default(&opt);
		opt.rounding = rounding;
		TDT_CHECK(tabby_decode(b.d, b.n, &opt, &pcm) == TABBY_DECODE_OK);
		TDT_CHECK(pcm.frames == ARRAY_SIZE(v) + 1);
		for (i = 0; i < ARRAY_SIZE(v); i++) {
			const int16_t want = rounding ? v[i].even : v[i].away;
			if (pcm.s16[i] != want) {
				printf("rounding %d, %.9g: got %d, want %d\n", rounding, v[i].x * 32768, pcm.s16[i], want);
				return TDT_FAIL;
			}
		}
		TDT_CHECK(pcm.s16[ARRAY_SIZE(v)] == 0); /* NaN */
		tabby_decode_free(&pcm);
		free(b.d);
	}
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* WAV structure: loops, truncation, odd chunks, refusals */

static void tdt_s16_wav(struct tdt_buf *b, struct tdt_wav *w, uint8_t *data, int frames)
{
	int i;

	for (i = 0; i < frames; i++) {
		data[2 * i] = (uint8_t)(i * 37);
		data[2 * i + 1] = (uint8_t)(i * 11);
	}
	w->tag = 1; w->channels = 1; w->rate = 22050; w->bits = 16; w->block_align = 2;
	w->data = data; w->data_len = (size_t)frames * 2;
	tdt_make_wav(b, w);
}

static testresult_t test_tabby_decode_wav_structure(void)
{
	uint8_t data[200];
	struct tdt_wav w;
	struct tdt_buf b;
	struct tabby_pcm pcm;
	struct tabby_decode_info info;

	/* a loop inside the sound */
	memset(&w, 0, sizeof(w));
	w.smpl = 1; w.loop_start = 10; w.loop_last = 59; w.loop_type = 1; w.junk_before_fmt = 1;
	tdt_s16_wav(&b, &w, data, 100);
	TDT_CHECK(tabby_decode_probe(b.d, b.n, NULL, &info) == TABBY_DECODE_OK);
	TDT_CHECK(info.has_loop && info.loop_start == 10 && info.loop_end == 60 && info.loop_type == 1);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 100 && pcm.has_loop && pcm.loop_start == 10 && pcm.loop_end == 60);
	TDT_CHECK(pcm.s16[5] == (int16_t)((5 * 11 & 0xFF) << 8 | (5 * 37 & 0xFF)));
	tabby_decode_free(&pcm);
	free(b.d);

	/* a loop running past the end is cut to it; one starting past it is dropped */
	memset(&w, 0, sizeof(w));
	w.smpl = 1; w.loop_start = 90; w.loop_last = 5000;
	tdt_s16_wav(&b, &w, data, 100);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.has_loop && pcm.loop_start == 90 && pcm.loop_end == 100);
	tabby_decode_free(&pcm);
	free(b.d);
	memset(&w, 0, sizeof(w));
	w.smpl = 1; w.loop_start = 100; w.loop_last = 120;
	tdt_s16_wav(&b, &w, data, 100);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(!pcm.has_loop);
	tabby_decode_free(&pcm);
	free(b.d);
	memset(&w, 0, sizeof(w));
	w.smpl = 1; w.loop_start = 0xFFFFFFFFu; w.loop_last = 0xFFFFFFFFu;
	tdt_s16_wav(&b, &w, data, 100);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK && !pcm.has_loop);
	tabby_decode_free(&pcm);
	free(b.d);

	/* a data chunk claiming more than is there */
	memset(&w, 0, sizeof(w));
	w.data_len_field = 0x7FFFFFF0u;
	tdt_s16_wav(&b, &w, data, 100);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 100 && pcm.truncated);
	tabby_decode_free(&pcm);
	/* and a file cut in the middle of a frame */
	TDT_CHECK(tabby_decode(b.d, b.n - 1, NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 99 && pcm.truncated);
	tabby_decode_free(&pcm);
	free(b.d);

	/* max_frames */
	{
		struct tabby_decode_options opt;
		memset(&w, 0, sizeof(w));
		tdt_s16_wav(&b, &w, data, 100);
		tabby_decode_options_default(&opt);
		opt.max_frames = 99;
		TDT_CHECK(tabby_decode(b.d, b.n, &opt, &pcm) == TABBY_DECODE_ERR_TOO_LONG);
		TDT_CHECK(!pcm.s16 && !pcm.frames);
		TDT_CHECK(tabby_decode_probe(b.d, b.n, &opt, &info) == TABBY_DECODE_ERR_TOO_LONG);
		opt.max_frames = 100;
		TDT_CHECK(tabby_decode(b.d, b.n, &opt, &pcm) == TABBY_DECODE_OK);
		tabby_decode_free(&pcm);
		free(b.d);
	}

	/* refusals */
	memset(&w, 0, sizeof(w));
	tdt_s16_wav(&b, &w, data, 100);
	memcpy(b.d, "RIFX", 4);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_ERR_UNSUPPORTED);
	memcpy(b.d, "RIFF", 4);
	b.d[20] = 2; /* MS ADPCM */
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_ERR_UNSUPPORTED);
	b.d[20] = 1;
	b.d[22] = 0; /* no channels */
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
	free(b.d);

	/* extensible with a GUID that isn't one of the plain tags */
	memset(&w, 0, sizeof(w));
	w.tag = 0xFFFE; w.sub_tag = 1; w.channels = 1; w.rate = 8000; w.bits = 16; w.block_align = 2;
	w.data = data; w.data_len = 100;
	tdt_make_wav(&b, &w);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_OK);
	tabby_decode_free(&pcm);
	b.d[12 + 8 + 24 + 15] ^= 1; /* last byte of the GUID */
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_ERR_UNSUPPORTED);
	free(b.d);

	/* no data chunk; empty data chunk */
	memset(&w, 0, sizeof(w));
	tdt_s16_wav(&b, &w, data, 0);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &pcm) == TABBY_DECODE_ERR_EMPTY);
	TDT_CHECK(tabby_decode(b.d, b.n - 8, NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
	free(b.d);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* chunks of odd length without their pad byte */

/* RIFF, WAVE and the chunks in `list`, one letter each: f the format, d the data (200 bytes, or
 * 201 for D), s a loop, x three bytes of something else. After an odd one comes a pad byte of
 * `pad`, or none when it's -1. */
static void tdt_make_chunks(struct tdt_buf *b, const char *list, int pad)
{
	int i;

	tdt_init(b);
	tdt_bytes(b, "RIFF", 4);
	tdt_le32(b, 0);
	tdt_bytes(b, "WAVE", 4);
	for (; *list; list++) {
		const int bits = strchr(list, 'D') || !strchr(list, 'd') ? 8 : 16;

		switch (*list) {
		case 'f':
			tdt_bytes(b, "fmt ", 4);
			tdt_le32(b, 16);
			tdt_le16(b, 1);
			tdt_le16(b, 1);
			tdt_le32(b, 22050);
			tdt_le32(b, 22050 * bits / 8);
			tdt_le16(b, bits / 8);
			tdt_le16(b, bits);
			break;
		case 'd':
		case 'D':
			tdt_bytes(b, "data", 4);
			tdt_le32(b, *list == 'd' ? 200 : 201);
			for (i = 0; i < (*list == 'd' ? 200 : 201); i++)
				tdt_u8(b, (uint8_t)(i * 29 + 7));
			if (*list == 'D' && pad >= 0)
				tdt_u8(b, (uint8_t)pad);
			break;
		case 's':
			tdt_bytes(b, "smpl", 4);
			tdt_le32(b, 60);
			for (i = 0; i < 15; i++)
				tdt_le32(b, i == 7 ? 1 : i == 11 ? 5 : i == 12 ? 40 : 0);
			break;
		default:
			tdt_bytes(b, "xtra", 4);
			tdt_le32(b, 3);
			tdt_bytes(b, "abc", 3);
			if (pad >= 0)
				tdt_u8(b, (uint8_t)pad);
			break;
		}
	}
	tdt_put_le32_at(b, 4, (uint32_t)(b->n - 8));
}

static testresult_t test_tabby_decode_wav_no_pad(void)
{
	static const struct {
		const char *list;
		int loop;     /* found without the pad bytes too */
	} cases[] = {
		{ "fxd", 0 }, { "xfd", 0 }, { "xfxd", 0 }, { "fxxxd", 0 }, { "fxsd", 1 }, { "xfsxd", 1 }, { "fxds", 1 }, { "fxD", 0 },
		/* these have a sound when they're read by the rule, and that reading stands: the loop
		 * behind the data isn't where the rule has it */
		{ "fD", 0 }, { "fDs", 0 },
		/* here the data is only found without the rule, and then so is the loop */
		{ "fxDs", 1 },
	};
	struct tdt_buf b, padded;
	struct tabby_pcm x, y;
	struct tabby_decode_info info;
	size_t i, k;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		tdt_make_chunks(&b, cases[i].list, -1);
		tdt_make_chunks(&padded, cases[i].list, 0);
		if (tabby_decode(b.d, b.n, NULL, &x) != TABBY_DECODE_OK) {
			printf("chunks %s without padding\n", cases[i].list);
			return TDT_FAIL;
		}
		TDT_CHECK(tabby_decode(padded.d, padded.n, NULL, &y) == TABBY_DECODE_OK);
		TDT_CHECK(x.frames == y.frames && x.rate == y.rate && x.codec == y.codec && !x.truncated);
		TDT_CHECK(!memcmp(x.s16, y.s16, x.frames * sizeof(*x.s16)));
		TDT_CHECK(y.has_loop == (strchr(cases[i].list, 's') != NULL));
		TDT_CHECK(x.has_loop == cases[i].loop);
		TDT_CHECK(!x.has_loop || (x.loop_start == 5 && x.loop_end == 41));
		TDT_CHECK(tabby_decode_probe(b.d, b.n, NULL, &info) == TABBY_DECODE_OK);
		TDT_CHECK(info.frames == x.frames && info.has_loop == x.has_loop && info.rate == x.rate);
		tabby_decode_free(&x);
		tabby_decode_free(&y);
		free(b.d);
		free(padded.d);
	}

	/* a pad byte that isn't 0 is still one, in front of the data and of something else */
	for (k = 0; k < 256; k++) {
		tdt_make_chunks(&b, "fxd", (int)k);
		TDT_CHECK(tabby_decode(b.d, b.n, NULL, &x) == TABBY_DECODE_OK && x.frames == 100);
		tabby_decode_free(&x);
		free(b.d);
	}

	/* no data in either reading */
	tdt_make_chunks(&b, "fxsx", -1);
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &x) == TABBY_DECODE_ERR_CORRUPT);
	free(b.d);
	/* a format the reader doesn't take says so there too */
	tdt_make_chunks(&b, "xfd", -1);
	b.d[12 + 11 + 8] = 2;
	TDT_CHECK(tabby_decode(b.d, b.n, NULL, &x) == TABBY_DECODE_ERR_UNSUPPORTED);
	free(b.d);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* arguments, detection and options */

static testresult_t test_tabby_decode_arguments(void)
{
	static const uint8_t text[] = "This is a text file, not a sound.\n";
	static const uint8_t opus[] = "OggS\0\2\0\0\0\0\0\0\0\0\1\0\0\0\0\0\0\0\0\0\0\0\1\x13OpusHead\1\2\0\0\x80\xbb\0\0\0\0\0";
	uint8_t au[64];
	struct tabby_decode_options opt;
	struct tabby_decode_info info;
	struct tabby_pcm pcm;
	struct tabby_decode_allocator half = { NULL, NULL, NULL };

	TDT_CHECK(tabby_decode(NULL, 10, NULL, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	TDT_CHECK(tabby_decode(text, sizeof(text), NULL, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TDT_CHECK(tabby_decode_probe(text, sizeof(text), NULL, NULL) == TABBY_DECODE_ERR_ARGUMENT);
	TDT_CHECK(tabby_decode(text, 0, NULL, &pcm) == TABBY_DECODE_ERR_FORMAT);
	TDT_CHECK(tabby_decode(text, sizeof(text), NULL, &pcm) == TABBY_DECODE_ERR_FORMAT);
	TDT_CHECK(tabby_decode_probe(text, sizeof(text), NULL, &info) == TABBY_DECODE_ERR_FORMAT);
	TDT_CHECK(info.format == TABBY_DECODE_FORMAT_UNKNOWN);
	TDT_CHECK(tabby_decode(opus, sizeof(opus) - 1, NULL, &pcm) == TABBY_DECODE_ERR_UNSUPPORTED);
	TDT_CHECK(tabby_decode_probe(opus, sizeof(opus) - 1, NULL, &info) == TABBY_DECODE_ERR_UNSUPPORTED);

	memset(au, 0, sizeof(au));
	memcpy(au, ".snd\0\0\0\x18\xff\xff\xff\xff\0\0\0\x17\0\0\x1f\x40\0\0\0\1", 24);
	TDT_CHECK(tabby_decode(au, sizeof(au), NULL, &pcm) == TABBY_DECODE_ERR_UNSUPPORTED); /* G.721 */
	au[15] = 3;
	TDT_CHECK(tabby_decode(au, sizeof(au), NULL, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 20);
	tabby_decode_free(&pcm);
	tabby_decode_free(&pcm);
	tabby_decode_free(NULL);
	TDT_CHECK(tabby_decode(au, 23, NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
	TDT_CHECK(tabby_decode(au, 24, NULL, &pcm) == TABBY_DECODE_ERR_EMPTY);
	au[7] = 65; /* data past the end */
	TDT_CHECK(tabby_decode(au, sizeof(au), NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
	au[7] = 24;
	au[23] = 0; /* no channels */
	TDT_CHECK(tabby_decode(au, sizeof(au), NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
	au[23] = 1;

	tabby_decode_options_default(&opt);
	TDT_CHECK(opt.size == sizeof(opt) && opt.outputs == TABBY_DECODE_OUTPUT_S16);
	TDT_CHECK(opt.rounding == TABBY_DECODE_ROUND_HALF_AWAY && opt.mp3_trim == 1);
	TDT_CHECK(opt.max_frames == TABBY_DECODE_MAX_FRAMES && !opt.allocator);
	opt.outputs = 0;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	opt.outputs = 4;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	opt.outputs = TABBY_DECODE_OUTPUT_F32;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(!pcm.s16 && pcm.f32);
	tabby_decode_free(&pcm);
	opt.rounding = 2;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_options_default(&opt);
	opt.max_frames = 0;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_options_default(&opt);
	opt.allocator = &half;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	tabby_decode_options_default(&opt);
	opt.size = sizeof(opt) + 8;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_ERR_ARGUMENT);
	/* a caller built against a shorter struct gets defaults for the rest */
	opt.size = offsetof(struct tabby_decode_options, rounding);
	opt.outputs = TABBY_DECODE_OUTPUT_F32;
	opt.rounding = 99;
	TDT_CHECK(tabby_decode(au, sizeof(au), &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.f32 && !pcm.s16);
	tabby_decode_free(&pcm);

	TDT_CHECK(!strcmp(tabby_decode_format_name(TABBY_DECODE_FORMAT_VORBIS), "Vorbis"));
	TDT_CHECK(!strcmp(tabby_decode_format_name(42), "unknown"));
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* MP3 */

/* how well `got` matches the source sine at a lag, in dB */
static double tdt_sine_snr(const int16_t *got, uint32_t frames, int channels, int lag)
{
	double e = 0, s = 0;
	uint32_t i;

	for (i = 200; i + 200 < frames; i++) {
		const double ref = floor(0.5 * 32767 * sin(2 * M_PI * 441.0 * (double)i / 22050) + 0.5);
		const long j = (long)i + lag;
		const double d = ref - got[(size_t)j * channels];
		e += d * d;
		s += ref * ref;
	}
	return 10 * log10(s / (e + 1e-9));
}

static testresult_t tdt_mp3_vector(const uint8_t *data, size_t len, int channels, uint32_t source_frames)
{
	struct tabby_decode_options opt;
	struct tabby_decode_info info;
	struct tabby_pcm pcm, raw;
	int lag;
	double at0;

	/* trimmed: the source's length, lined up with it */
	tdt_options(&opt, 0);
	TDT_CHECK(tabby_decode_probe(data, len, &opt, &info) == TABBY_DECODE_OK);
	TDT_CHECK(info.format == TABBY_DECODE_FORMAT_MP3 && info.codec == TABBY_DECODE_CODEC_MPEG);
	TDT_CHECK(info.channels == channels && info.rate == 22050);
	TDT_CHECK(info.frames == source_frames && info.frames_exact);
	TDT_CHECK(tabby_decode(data, len, &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == source_frames && pcm.channels == channels && !pcm.truncated);
	at0 = tdt_sine_snr(pcm.s16, pcm.frames, channels, 0);
	TDT_CHECK(at0 > 20);
	for (lag = -3; lag <= 3; lag++)
		if (lag)
			TDT_CHECK(tdt_sine_snr(pcm.s16, pcm.frames, channels, lag) < at0 - 6);
	{
		/* s16 is minimp3's own conversion of the f32 output */
		size_t i;
		for (i = 0; i < (size_t)pcm.frames * channels; i++) {
			float y = pcm.f32[i] * 32768.0f;
			int16_t s;
			if (y >= 32766.5f) s = 32767;
			else if (y <= -32767.5f) s = -32768;
			else { s = (int16_t)(y + 0.5f); s -= (s < 0); }
			TDT_CHECK(pcm.s16[i] == s);
		}
	}

	/* untrimmed: every sample minimp3 makes */
	opt.mp3_trim = 0;
	TDT_CHECK(tabby_decode_probe(data, len, &opt, &info) == TABBY_DECODE_OK);
	TDT_CHECK(tabby_decode(data, len, &opt, &raw) == TABBY_DECODE_OK);
	TDT_CHECK(raw.frames == info.frames);
	TDT_CHECK(raw.frames > pcm.frames && raw.frames % 576 == 0);

	tabby_decode_free(&pcm);
	tabby_decode_free(&raw);
	return TDT_PASS;
}

static testresult_t test_tabby_decode_mp3(void)
{
	testresult_t t;
	uint8_t *copy;
	struct tabby_pcm pcm, raw;
	struct tabby_decode_options opt;
	size_t i;

	t = tdt_mp3_vector(tdv_cbr_mono, sizeof(tdv_cbr_mono), 1, 5000);
	if (t != TDT_PASS)
		return t;
	t = tdt_mp3_vector(tdv_vbr_stereo, sizeof(tdv_vbr_stereo), 2, 3000);
	if (t != TDT_PASS)
		return t;

	/* With the Info tag overwritten there's nothing to trim by, and the
	 * frame that held it decodes as an ordinary (silent) frame */
	copy = malloc(sizeof(tdv_cbr_mono) + 64);
	memcpy(copy, tdv_cbr_mono, sizeof(tdv_cbr_mono));
	for (i = 0; i + 4 <= 64; i++)
		if (!memcmp(copy + i, "Info", 4))
			memcpy(copy + i, "Nope", 4);
	tdt_options(&opt, 0);
	opt.mp3_trim = 0;
	TDT_CHECK(tabby_decode(tdv_cbr_mono, sizeof(tdv_cbr_mono), &opt, &raw) == TABBY_DECODE_OK);
	opt.mp3_trim = 1;
	TDT_CHECK(tabby_decode(copy, sizeof(tdv_cbr_mono), &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == raw.frames);
	tabby_decode_free(&pcm);
	tabby_decode_free(&raw);
	free(copy);

	/* behind an ID3v2 tag (with a footer) and in front of an ID3v1 tag */

	copy = malloc(30 + sizeof(tdv_vbr_stereo) + 128);
	memset(copy, 0, 30);
	memcpy(copy, "ID3\4\0\x10\0\0\0\x0a", 10);
	memcpy(copy + 20, "3DI\4\0\x10\0\0\0\x0a", 10);
	memcpy(copy + 30, tdv_vbr_stereo, sizeof(tdv_vbr_stereo));
	memset(copy + 30 + sizeof(tdv_vbr_stereo), ' ', 128);
	memcpy(copy + 30 + sizeof(tdv_vbr_stereo), "TAG", 3);
	TDT_CHECK(tabby_decode(copy, 30 + sizeof(tdv_vbr_stereo) + 128, &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames == 3000 && !pcm.truncated);
	tabby_decode_free(&pcm);

	/* cut short: a shorter result, marked truncated */
	TDT_CHECK(tabby_decode(copy, 30 + sizeof(tdv_vbr_stereo) / 2, &opt, &pcm) == TABBY_DECODE_OK);
	TDT_CHECK(pcm.frames < 3000 && pcm.truncated);
	tabby_decode_free(&pcm);
	free(copy);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* Vorbis */

static testresult_t test_tabby_decode_vorbis(void)
{
	struct tabby_decode_options opt;
	struct tabby_decode_info info;
	struct tabby_pcm pcm;
	int rounding;

	for (rounding = 0; rounding <= 1; rounding++) {
		size_t i;

		tdt_options(&opt, rounding);
		TDT_CHECK(tabby_decode_probe(tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo), &opt, &info) == TABBY_DECODE_OK);
		TDT_CHECK(info.format == TABBY_DECODE_FORMAT_VORBIS && info.codec == TABBY_DECODE_CODEC_VORBIS);
		TDT_CHECK(info.channels == 2 && info.rate == 22050 && info.frames_exact);
		/* the encoder pads to whole blocks; the last granule says where the
		 * sound ends */
		TDT_CHECK(info.frames >= 3000 && info.frames < 3000 + 128);

		TDT_CHECK(tabby_decode(tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo), &opt, &pcm) == TABBY_DECODE_OK);
		TDT_CHECK(pcm.frames == info.frames && pcm.channels == 2 && pcm.rate == 22050 && !pcm.truncated);
		for (i = 0; i < (size_t)pcm.frames * 2; i++) {
			const int16_t want = rounding ? tdt_ref_even(pcm.f32[i]) : tdt_ref_away(pcm.f32[i]);
			TDT_CHECK(pcm.s16[i] == want);
		}
		TDT_CHECK(tdt_sine_snr(pcm.s16, pcm.frames, 2, 0) > 20);
		tabby_decode_free(&pcm);
	}

	/* The audio is all in the last page, and a cut page gives nothing */
	TDT_CHECK(tabby_decode(tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo) - 700, NULL, &pcm) == TABBY_DECODE_ERR_EMPTY);
	TDT_CHECK(!pcm.s16);
	return TDT_PASS;
}

/* Copies a floor 0 vector with its setup header cut to `len` bytes */
static uint8_t *tdt_floor0_cut(const struct f0v_vector *v, int len, size_t *n)
{
	const uint8_t *page = v->data + v->setup_page;
	const int old_segs = page[26], segs = len / 255 + 1;
	const uint8_t *packet = page + 27 + old_segs, *rest = packet + v->setup_len;
	const size_t rest_len = v->size - (size_t)(rest - v->data);
	uint8_t *d = malloc(v->size), *q = d;

	memcpy(q, v->data, (size_t)v->setup_page + 27);
	q += v->setup_page + 27;
	q[-1] = (uint8_t)segs;
	memset(q, 255, (size_t)segs);
	q[segs - 1] = (uint8_t)(len % 255);
	q += segs;
	memcpy(q, packet, (size_t)len);
	q += len;
	memcpy(q, rest, rest_len);
	*n = (size_t)(q - d) + rest_len;
	return d;
}

/* Decodes the vector with `bits` bits of its floor 0 header, from bit `at` of
 * it, set to `value` */
static int tdt_floor0_patched(const struct f0v_vector *v, int at, int bits, unsigned value, struct tabby_pcm *pcm)
{
	uint8_t *d = malloc(v->size);
	const size_t packet = (size_t)v->setup_page + 27 + v->data[v->setup_page + 26];
	int i, r;

	memcpy(d, v->data, v->size);
	for (i = 0; i < bits; i++) {
		const int b = v->floor_bit + at + i;
		uint8_t *p = d + packet + b / 8;

		*p = (uint8_t)((*p & ~(1u << (b % 8))) | (((value >> i) & 1u) << (b % 8)));
	}
	r = tabby_decode(d, v->size, NULL, pcm);
	free(d);
	return r;
}

static testresult_t test_tabby_decode_vorbis_floor0(void)
{
	struct tabby_decode_options opt;
	struct tabby_pcm pcm;
	size_t k, i;

	for (k = 0; k < ARRAY_SIZE(f0v_vectors); k++) {
		const struct f0v_vector *v = &f0v_vectors[k];
		int len;

		tdt_options(&opt, 0);
		TDT_CHECK(tabby_decode(v->data, v->size, &opt, &pcm) == TABBY_DECODE_OK);
		TDT_CHECK(pcm.codec == TABBY_DECODE_CODEC_VORBIS && !pcm.truncated);
		TDT_CHECK(pcm.frames == (uint32_t)v->frames && pcm.channels == v->channels && pcm.rate == (uint32_t)v->rate);
		for (i = 0; i < (size_t)pcm.frames * pcm.channels; i++)
			TDT_CHECK_MSG(abs(pcm.s16[i] - v->pcm[i]) <= 1, "%s: sample %lu is %d, not %d", v->name,
				(unsigned long)i, pcm.s16[i], v->pcm[i]);
		tabby_decode_free(&pcm);

		/* a setup header that ends before or inside the floor's header */
		for (len = 0; len <= (v->floor_bit + 58) / 8; len++) {
			size_t n;
			uint8_t *d = tdt_floor0_cut(v, len, &n);
			const int r = tabby_decode(d, n, &opt, &pcm);

			free(d);
			TDT_CHECK_MSG(r == TABBY_DECODE_ERR_CORRUPT, "%s: setup header cut to %d bytes: %d", v->name, len, r);
		}

		/* order, rate and map size of 0, and a first book that doesn't exist
		 * or has no vectors */
		TDT_CHECK(tdt_floor0_patched(v, 0, 8, 0, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tdt_floor0_patched(v, 8, 16, 0, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tdt_floor0_patched(v, 24, 16, 0, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tdt_floor0_patched(v, 58, 8, (unsigned)v->books, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tdt_floor0_patched(v, 58, 8, 255, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tdt_floor0_patched(v, 58, 8, 0, &pcm) == TABBY_DECODE_ERR_CORRUPT);

		/* the largest values are allowed; the packets then mean something else */
		TDT_CHECK(tdt_floor0_patched(v, 0, 8, 255, &pcm) == TABBY_DECODE_OK);
		tabby_decode_free(&pcm);
		TDT_CHECK(tdt_floor0_patched(v, 24, 16, 65535, &pcm) == TABBY_DECODE_OK);
		tabby_decode_free(&pcm);
		TDT_CHECK(tdt_floor0_patched(v, 40, 6, 63, &pcm) == TABBY_DECODE_OK);
		tabby_decode_free(&pcm);

		/* no amplitude bits: every floor 0 is unused */
		TDT_CHECK(tdt_floor0_patched(v, 40, 6, 0, &pcm) == TABBY_DECODE_OK);
		tabby_decode_free(&pcm);
	}

	/* a curve with a pole stays finite */
	tdt_options(&opt, 0);
	TDT_CHECK(tabby_decode(f0v_pole, sizeof(f0v_pole), &opt, &pcm) == TABBY_DECODE_OK);
	for (i = 0; i < pcm.frames; i++)
		TDT_CHECK(pcm.f32[i] - pcm.f32[i] == 0.0f);
	tabby_decode_free(&pcm);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* the allocator */

#define TDT_MAX_BLOCKS 32

struct tdt_alloc {
	void *p[TDT_MAX_BLOCKS];
	size_t size[TDT_MAX_BLOCKS];
	int live, calls, fail_at, bad_free;
};

static void *tdt_alloc_fn(void *user, size_t size)
{
	struct tdt_alloc *a = user;
	int i;

	a->calls++;
	if (a->fail_at && a->calls >= a->fail_at)
		return NULL;
	for (i = 0; i < TDT_MAX_BLOCKS; i++) {
		if (!a->p[i]) {
			a->p[i] = malloc(size);
			a->size[i] = size;
			a->live++;
			return a->p[i];
		}
	}
	return NULL;
}

static void tdt_free_fn(void *user, void *ptr, size_t size)
{
	struct tdt_alloc *a = user;
	int i;

	for (i = 0; i < TDT_MAX_BLOCKS; i++) {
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

static testresult_t test_tabby_decode_allocator(void)
{
	uint8_t data[400];
	struct tdt_wav w;
	struct tdt_buf wav;
	const struct { const uint8_t *d; size_t n; } files[] = {
		{ NULL, 0 },
		{ tdv_cbr_mono, sizeof(tdv_cbr_mono) },
		{ tdv_vbr_stereo, sizeof(tdv_vbr_stereo) },
		{ tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo) },
		{ f0v_stereo, sizeof(f0v_stereo) },
		{ tdf_sine16_st, sizeof(tdf_sine16_st) },
		{ tdf_unknown_len, sizeof(tdf_unknown_len) },
	};
	size_t f;

	memset(&w, 0, sizeof(w));
	tdt_s16_wav(&wav, &w, data, 200);

	for (f = 0; f < ARRAY_SIZE(files); f++) {
		const uint8_t *d = f ? files[f].d : wav.d;
		const size_t n = f ? files[f].n : wav.n;
		struct tdt_alloc a;
		struct tabby_decode_allocator al = { tdt_alloc_fn, tdt_free_fn, &a };
		struct tabby_decode_options opt;
		struct tabby_pcm pcm;
		int calls, k;

		tdt_options(&opt, 0);
		opt.allocator = &al;

		memset(&a, 0, sizeof(a));
		TDT_CHECK(tabby_decode(d, n, &opt, &pcm) == TABBY_DECODE_OK);
		TDT_CHECK(a.live == 2); /* s16 and f32, nothing else left over */
		tabby_decode_free(&pcm);
		TDT_CHECK(a.live == 0 && !a.bad_free);
		calls = a.calls;

		/* every allocation failing in turn: an error, nothing leaked */
		for (k = 1; k <= calls; k++) {
			int r;
			memset(&a, 0, sizeof(a));
			a.fail_at = k;
			r = tabby_decode(d, n, &opt, &pcm);
			if (r == TABBY_DECODE_OK) {
				/* only the final shrink copy may fail without failing the call */
				tabby_decode_free(&pcm);
			} else {
				TDT_CHECK(r == TABBY_DECODE_ERR_NOMEM);
				TDT_CHECK(!pcm.s16 && !pcm.f32);
			}
			TDT_CHECK(a.live == 0 && !a.bad_free);
		}
	}
	free(wav.d);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* cut and mangled files */

static testresult_t tdt_try(const uint8_t *d, size_t n, struct tdt_alloc *a)
{
	struct tabby_decode_allocator al = { tdt_alloc_fn, tdt_free_fn, a };
	struct tabby_decode_options opt;
	struct tabby_decode_info info;
	struct tabby_pcm pcm;
	int r;

	tdt_options(&opt, (int)(n & 1));
	opt.allocator = &al;
	opt.mp3_trim = (int)((n >> 1) & 1);
	r = tabby_decode_probe(d, n, &opt, &info);
	TDT_CHECK(r <= 0 && r >= TABBY_DECODE_ERR_EMPTY);
	if (r == TABBY_DECODE_OK)
		TDT_CHECK(info.channels >= 1 && info.channels <= TABBY_DECODE_MAX_CHANNELS && info.rate > 0);

	r = tabby_decode(d, n, &opt, &pcm);
	TDT_CHECK(r <= 0 && r >= TABBY_DECODE_ERR_EMPTY);
	if (r == TABBY_DECODE_OK) {
		TDT_CHECK(pcm.frames >= 1 && pcm.s16 && pcm.f32);
		TDT_CHECK(pcm.channels >= 1 && pcm.channels <= TABBY_DECODE_MAX_CHANNELS && pcm.rate > 0);
		TDT_CHECK(!pcm.has_loop || (pcm.loop_start < pcm.loop_end && pcm.loop_end <= pcm.frames));
		/* touch the ends so ASan sees a short buffer */
		{
			volatile int16_t last16 = pcm.s16[(size_t)pcm.frames * pcm.channels - 1];
			volatile float last32 = pcm.f32[(size_t)pcm.frames * pcm.channels - 1];
			(void)last16;
			(void)last32;
		}
		tabby_decode_free(&pcm);
	} else {
		TDT_CHECK(!pcm.s16 && !pcm.f32 && !pcm.frames);
	}
	TDT_CHECK(a->live == 0 && !a->bad_free);
	return TDT_PASS;
}

static testresult_t test_tabby_decode_malformed(void)
{
	uint8_t data[TDT_FRAMES * 2 * 8];
	int16_t s16[TDT_FRAMES * 2];
	float f32[TDT_FRAMES * 2];
	struct tdt_buf bases[13];
	struct tdt_wav w;
	struct tdt_alloc a;
	uint32_t seed = 0x5eed1234;
	size_t n;
	int b, m;

	/* the bases: WAV with a loop, extensible float WAV, AU, and the vectors (the
	 * FLAC ones are cut at the same steps, and damaged) */
	memset(&w, 0, sizeof(w));
	w.smpl = 1; w.loop_start = 3; w.loop_last = 40;
	tdt_s16_wav(&bases[0], &w, data, 100);
	tdt_encode(&tdt_cases[7], 2, 0, data, s16, f32, 0);
	memset(&w, 0, sizeof(w));
	w.tag = 0xFFFE; w.sub_tag = 3; w.channels = 2; w.rate = 48000; w.bits = 32; w.block_align = 8;
	w.data = data; w.data_len = 64 * 8; w.junk_before_fmt = 1;
	tdt_make_wav(&bases[1], &w);
	tdt_encode(&tdt_cases[5], 1, 1, data, s16, f32, 0);
	tdt_make_au(&bases[2], 4, 1, 8000, data, 3 * 100, 300, 28);
	tdt_init(&bases[3]);
	tdt_bytes(&bases[3], tdv_cbr_mono, sizeof(tdv_cbr_mono));
	tdt_init(&bases[4]);
	tdt_bytes(&bases[4], tdv_vbr_stereo, sizeof(tdv_vbr_stereo));
	tdt_init(&bases[5]);
	tdt_bytes(&bases[5], tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo));
	tdt_init(&bases[6]);
	tdt_bytes(&bases[6], tdf_sine24_st, sizeof(tdf_sine24_st));
	tdt_init(&bases[7]);
	tdt_bytes(&bases[7], tdf_noise8_mono, sizeof(tdf_noise8_mono));
	tdt_init(&bases[8]);
	tdt_bytes(&bases[8], tdf_unknown_len, sizeof(tdf_unknown_len));
	tdt_init(&bases[9]);
	tdt_bytes(&bases[9], f0v_mono, sizeof(f0v_mono));
	tdt_init(&bases[10]);
	tdt_bytes(&bases[10], f0v_stereo, sizeof(f0v_stereo));
	tdt_init(&bases[11]);
	tdt_bytes(&bases[11], f0v_pole, sizeof(f0v_pole));
	/* odd chunks without a pad byte */
	tdt_make_chunks(&bases[12], "xfxsxxDx", -1);

	/* every prefix of the small files, and a spread of them for the big ones */
	for (b = 0; b < 13; b++) {
		for (n = 0; n <= bases[b].n; n += (n < 600 || bases[b].n < 1000) ? 1 : 37) {
			testresult_t t;
			memset(&a, 0, sizeof(a));
			t = tdt_try(bases[b].d, n, &a);
			if (t != TDT_PASS) {
				printf("base %d cut to %d bytes\n", b, (int)n);
				return t;
			}
		}
	}

	/* mutations: a few bytes changed, mostly in the headers, sometimes cut */
	for (m = 0; m < 5200; m++) {
		struct tdt_buf *base = &bases[m % 13];
		uint8_t *d = malloc(base->n);
		int changes = 1 + (int)(tdt_rand(&seed) % 8), k;
		testresult_t t;

		memcpy(d, base->d, base->n);
		n = base->n;
		for (k = 0; k < changes; k++) {
			const uint32_t r = tdt_rand(&seed);
			/* the floor 0 streams' setup headers end within 440 bytes */
			const size_t head = m % 13 >= 9 && m % 13 < 12 ? 440 : 96;
			const size_t span = (r & 1) ? (n < head ? n : head) : n;
			const size_t at = (tdt_rand(&seed) % span);
			switch ((r >> 1) % 4) {
			case 0: d[at] = (uint8_t)(r >> 8); break;
			case 1: d[at] ^= (uint8_t)(1u << ((r >> 8) % 8)); break;
			case 2: d[at] = (r & 0x100) ? 0xFF : 0x00; break;
			default: d[at] = (uint8_t)(d[at] + 1); break;
			}
		}
		if ((tdt_rand(&seed) % 4) == 0)
			n = tdt_rand(&seed) % (n + 1);

		memset(&a, 0, sizeof(a));
		t = tdt_try(d, n, &a);
		free(d);
		if (t != TDT_PASS) {
			printf("mutation %d\n", m);
			return t;
		}
	}

	for (b = 0; b < 13; b++)
		free(bases[b].d);
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */
/* hashes of the decoded vectors */

/* 64-bit FNV-1a over the samples as little-endian bytes, so a big-endian
 * build prints the same values */
static uint64_t tdt_fnv(uint64_t h, uint32_t v, int bytes)
{
	int i;
	for (i = 0; i < bytes; i++) {
		h ^= (v >> (8 * i)) & 0xFF;
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

static testresult_t test_tabby_decode_hashes(void)
{
	static const struct {
		const char *name;
		const uint8_t *data;
		size_t size;
	} vec[] = {
		{ "cbr_mono", tdv_cbr_mono, sizeof(tdv_cbr_mono) },
		{ "vbr_stereo", tdv_vbr_stereo, sizeof(tdv_vbr_stereo) },
		{ "vorbis_stereo", tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo) },
	};
	size_t v, i;
	int rounding, trim;

	for (v = 0; v < ARRAY_SIZE(vec); v++) {
		for (rounding = 0; rounding <= 1; rounding++) {
			for (trim = 1; trim >= 0; trim--) {
				struct tabby_decode_options opt;
				struct tabby_pcm pcm;
				uint64_t h16 = UINT64_C(0xcbf29ce484222325), h32 = h16;

				tdt_options(&opt, rounding);
				opt.mp3_trim = trim;
				TDT_CHECK(tabby_decode(vec[v].data, vec[v].size, &opt, &pcm) == TABBY_DECODE_OK);
				for (i = 0; i < (size_t)pcm.frames * pcm.channels; i++) {
					uint32_t bits;
					memcpy(&bits, &pcm.f32[i], 4);
					h16 = tdt_fnv(h16, (uint16_t)pcm.s16[i], 2);
					h32 = tdt_fnv(h32, bits, 4);
				}
				printf("%-13s %s trim %d: frames %lu, channels %d, rate %lu, s16 %016llx, f32 %016llx\n",
					vec[v].name, rounding ? "even" : "away", trim, (unsigned long)pcm.frames,
					pcm.channels, (unsigned long)pcm.rate, (unsigned long long)h16,
					(unsigned long long)h32);
				tabby_decode_free(&pcm);
			}
		}
	}
	return TDT_PASS;
}


/* ------------------------------------------------------------------------ */
/* FLAC */

/* The seeded noise the generator (tools/gen-decode-vectors.py) put in the
 * 'n' and 'w' vectors, as the s16 and float values the library has to give.
 * Noise is written in the generator as an integer function of the LCG, so
 * it can be made here again. */
static uint32_t tdt_flac_lcg(uint32_t *x)
{
	*x = (*x * 1103515245u + 12345u) & 0x7FFFFFFFu;
	return *x >> 8;
}

static testresult_t tdt_flac_noise_check(const struct tdf_vector *v, const struct tabby_pcm *pcm)
{
	uint32_t x = v->seed;
	size_t i, n = (size_t)v->frames * v->channels;

	for (i = 0; i < n; i++) {
		int32_t value;
		float f;

		if (v->kind == 'n')
			value = (int32_t)(tdt_flac_lcg(&x) % (1u << v->bits)) - (int32_t)(1u << (v->bits - 1));
		else
			value = ((int32_t)(tdt_flac_lcg(&x) % 4096) - 2048) * 16;
		/* a 16-bit sample is itself, an 8-bit one is shifted up */
		TDT_CHECK(pcm->s16[i] == value * (1 << (16 - v->bits)));
		f = (float)((double)value / (double)(1 << (v->bits - 1)));
		TDT_CHECK(pcm->f32[i] == f);
	}
	return TDT_PASS;
}

static testresult_t test_tabby_decode_flac(void)
{
	size_t k, i;

	TDT_CHECK(!strcmp(tabby_decode_format_name(TABBY_DECODE_FORMAT_FLAC), "FLAC"));
	for (k = 0; k < ARRAY_SIZE(tdf_vectors); k++) {
		const struct tdf_vector *v = &tdf_vectors[k];
		struct tabby_decode_options opt;
		struct tabby_decode_info info;
		struct tabby_pcm pcm, only;
		uint64_t h16 = UINT64_C(0xcbf29ce484222325), h32 = h16;
		int rounding;

		/* probe */
		TDT_CHECK(tabby_decode_probe(v->data, v->size, NULL, &info) == TABBY_DECODE_OK);
		TDT_CHECK(info.format == TABBY_DECODE_FORMAT_FLAC && info.codec == TABBY_DECODE_CODEC_FLAC);
		TDT_CHECK(info.channels == v->channels && info.rate == v->rate);
		TDT_CHECK(info.frames_exact == v->length_known);
		TDT_CHECK(info.frames == (v->length_known ? v->frames : 0));
		TDT_CHECK(!info.has_loop);

		/* decode, both outputs */
		tdt_options(&opt, 0);
		TDT_CHECK(tabby_decode(v->data, v->size, &opt, &pcm) == TABBY_DECODE_OK);
		TDT_CHECK_MSG(pcm.frames == v->frames, "%s: %lu frames", v->name, (unsigned long)pcm.frames);
		TDT_CHECK(pcm.format == TABBY_DECODE_FORMAT_FLAC && pcm.codec == TABBY_DECODE_CODEC_FLAC);
		TDT_CHECK(pcm.channels == v->channels && pcm.rate == v->rate && !pcm.truncated && !pcm.has_loop);
		for (i = 0; i < (size_t)pcm.frames * pcm.channels; i++) {
			uint32_t bits;
			memcpy(&bits, &pcm.f32[i], 4);
			h16 = tdt_fnv(h16, (uint16_t)pcm.s16[i], 2);
			h32 = tdt_fnv(h32, bits, 4);
		}
		TDT_CHECK_MSG(h16 == v->hash_s16, "%s: s16 hash %016llx", v->name, (unsigned long long)h16);
		TDT_CHECK_MSG(h32 == v->hash_f32, "%s: f32 hash %016llx", v->name, (unsigned long long)h32);
		if (v->kind != 's') {
			testresult_t t = tdt_flac_noise_check(v, &pcm);
			if (t != TDT_PASS) {
				printf("  %s\n", v->name);
				return t;
			}
		}

		/* each output alone, and the rounding rule doesn't matter */
		for (rounding = 0; rounding <= 1; rounding++) {
			opt.rounding = rounding;
			opt.outputs = TABBY_DECODE_OUTPUT_S16;
			TDT_CHECK(tabby_decode(v->data, v->size, &opt, &only) == TABBY_DECODE_OK);
			TDT_CHECK(only.s16 && !only.f32);
			TDT_CHECK(!memcmp(only.s16, pcm.s16, (size_t)pcm.frames * pcm.channels * 2));
			tabby_decode_free(&only);
			opt.outputs = TABBY_DECODE_OUTPUT_F32;
			TDT_CHECK(tabby_decode(v->data, v->size, &opt, &only) == TABBY_DECODE_OK);
			TDT_CHECK(!only.s16 && only.f32);
			TDT_CHECK(!memcmp(only.f32, pcm.f32, (size_t)pcm.frames * pcm.channels * 4));
			tabby_decode_free(&only);
		}

		/* a result longer than max_frames */
		tdt_options(&opt, 0);
		opt.max_frames = v->frames - 1;
		TDT_CHECK(tabby_decode(v->data, v->size, &opt, &only) == TABBY_DECODE_ERR_TOO_LONG);
		TDT_CHECK(!only.s16 && !only.f32);
		tabby_decode_free(&pcm);

		/* cut in half: the frames that are there, and marked truncated if
		 * the file said how long it was */
		TDT_CHECK(tabby_decode(v->data, v->size / 2, NULL, &only) == TABBY_DECODE_OK);
		TDT_CHECK(only.frames > 0 && only.frames < v->frames);
		TDT_CHECK(only.truncated == v->length_known);
		tabby_decode_free(&only);
	}

	/* what isn't FLAC: only the magic number is checked up front */
	{
		struct tabby_pcm pcm;
		uint8_t d[64];

		memset(d, 0, sizeof(d));
		memcpy(d, "fLaC", 4);
		TDT_CHECK(tabby_decode(d, 4, NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		TDT_CHECK(tabby_decode(d, sizeof(d), NULL, &pcm) == TABBY_DECODE_ERR_CORRUPT);
		memcpy(d, "flaC", 4);
		TDT_CHECK(tabby_decode(d, sizeof(d), NULL, &pcm) == TABBY_DECODE_ERR_FORMAT);
	}
	return TDT_PASS;
}

static testresult_t test_tabby_decode_error_string(void)
{
	int e;

	TDT_CHECK(!strcmp(tabby_decode_error_string(TABBY_DECODE_OK), "no error"));
	/* every code has a string of its own */
	for (e = TABBY_DECODE_ERR_EMPTY; e < 0; e++) {
		int f;

		TDT_CHECK(strcmp(tabby_decode_error_string(e), "unknown error") != 0);
		for (f = e + 1; f <= 0; f++)
			TDT_CHECK(strcmp(tabby_decode_error_string(e), tabby_decode_error_string(f)) != 0);
	}
	TDT_CHECK(!strcmp(tabby_decode_error_string(1), "unknown error"));
	TDT_CHECK(!strcmp(tabby_decode_error_string(-8), "unknown error"));
	TDT_CHECK(!strcmp(tabby_decode_error_string(-99999), "unknown error"));
	return TDT_PASS;
}

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	testresult_t (*fn)(void);
} tdt_cases_all[] = {
	{ "wav_encodings", test_tabby_decode_wav_encodings },
	{ "au_encodings", test_tabby_decode_au_encodings },
	{ "g711", test_tabby_decode_g711 },
	{ "rounding", test_tabby_decode_rounding },
	{ "wav_structure", test_tabby_decode_wav_structure },
	{ "wav_no_pad", test_tabby_decode_wav_no_pad },
	{ "arguments", test_tabby_decode_arguments },
	{ "mp3", test_tabby_decode_mp3 },
	{ "vorbis", test_tabby_decode_vorbis },
	{ "vorbis_floor0", test_tabby_decode_vorbis_floor0 },
	{ "flac", test_tabby_decode_flac },
	{ "error_string", test_tabby_decode_error_string },
	{ "allocator", test_tabby_decode_allocator },
	{ "malformed", test_tabby_decode_malformed },
	{ "hashes", test_tabby_decode_hashes },
};

static int tdt_run(size_t k)
{
	testresult_t t = tdt_cases_all[k].fn();
	printf("%s  %s\n", t == TDT_PASS ? "ok  " : "FAIL", tdt_cases_all[k].name);
	fflush(stdout);
	return t == TDT_PASS ? 0 : 1;
}

int main(int argc, char **argv)
{
	int fails = 0, a;
	size_t k;

	if (argc < 2) {
		for (k = 0; k < ARRAY_SIZE(tdt_cases_all); k++)
			fails += tdt_run(k);
		return fails ? 1 : 0;
	}
	for (a = 1; a < argc; a++) {
		for (k = 0; k < ARRAY_SIZE(tdt_cases_all); k++)
			if (!strcmp(argv[a], tdt_cases_all[k].name))
				break;
		if (k == ARRAY_SIZE(tdt_cases_all)) {
			fprintf(stderr, "decode-test: no case named %s\n", argv[a]);
			return 2;
		}
		fails += tdt_run(k);
	}
	return fails ? 1 : 0;
}
