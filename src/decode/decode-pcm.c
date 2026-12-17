/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The parts the tabby_decode readers share: allocation, the output buffer
 * and the sample conversions. They're apart from the public calls in
 * decode.c so that a module loader that calls the MP3 and Vorbis readers
 * directly doesn't link the other readers or the default allocator.
 *
 * The G.711 expansions follow ITU-T Recommendation G.711 (1988), tables 1
 * and 2: mu-law and A-law codes become the 14- and 13-bit linear values the
 * tables give, scaled to 16 bits (end points +-32124 and +-32256). */

#include <math.h>
#include <string.h>

#include "decode-internal.h"

static uint32_t tabby_dec_out_room(struct tabby_dec_out *o, uint32_t n);

void *tabby_dec_alloc(const struct tabby_dec_ctx *c, size_t size)
{
	return size ? c->a.alloc(c->a.user, size) : NULL;
}

void tabby_dec_free(const struct tabby_dec_ctx *c, void *p, size_t size)
{
	if (p)
		c->a.free(c->a.user, p, size);
}

/* ------------------------------------------------------------------------ */
/* sample conversions */

int16_t tabby_dec_float_to_s16(float x, int rounding)
{
	float y;

	if (x != x)
		return 0;

	if (rounding == TABBY_DECODE_ROUND_HALF_EVEN) {
		float f, d;
		int i;

		y = x * 32768.0f;
		if (y >= 32767.0f)
			return 32767;
		if (y <= -32768.0f)
			return -32768;
		/* by hand, so the FPU's rounding mode doesn't matter; y - f is
		 * exact for |y| < 2^23 */
		f = floorf(y);
		d = y - f;
		i = (int)f;
		if (d > 0.5f || (d == 0.5f && (i & 1)))
			i++;
		return (int16_t)i;
	} else {
		long i;

		if (x < -1.0f)
			x = -1.0f;
		else if (x > 1.0f)
			x = 1.0f;
		i = lroundf(x * 32768.0f);
		return (int16_t)(i > 32767 ? 32767 : i);
	}
}

int8_t tabby_dec_float_to_s8(float x)
{
	long i;

	if (x != x)
		return 0;
	if (x < -1.0f)
		x = -1.0f;
	else if (x > 1.0f)
		x = 1.0f;
	i = lroundf(x * 128.0f);
	return (int8_t)(i > 127 ? 127 : i);
}

int16_t tabby_dec_ulaw_to_s16(uint8_t u)
{
	int t;

	u = (uint8_t)~u;
	t = (((u & 0x0F) << 3) + 0x84) << ((u & 0x70) >> 4);
	return (int16_t)((u & 0x80) ? (0x84 - t) : (t - 0x84));
}

int16_t tabby_dec_alaw_to_s16(uint8_t a)
{
	int t, seg;

	a ^= 0x55;
	t = (a & 0x0F) << 4;
	seg = (a & 0x70) >> 4;
	if (seg == 0)
		t += 8;
	else
		t = (t + 0x108) << (seg - 1);
	return (int16_t)((a & 0x80) ? t : -t);
}

/* the top 16 bits of a 32-bit two's complement pattern, as a number */
static int16_t tabby_dec_top16(uint32_t u)
{
	int32_t hi = (int32_t)(u >> 16);
	return (int16_t)(hi >= 0x8000 ? hi - 0x10000 : hi);
}

static double tabby_dec_signed32(uint32_t u)
{
	return (u & 0x80000000u) ? (double)u - 4294967296.0 : (double)u;
}

void tabby_dec_out_put_raw(struct tabby_dec_out *o, const uint8_t *src, uint32_t frames,
	int codec, int bytes, int big_endian, int rounding)
{
	const size_t count = (size_t)(frames = tabby_dec_out_room(o, frames)) * o->channels;
	int16_t *s16 = o->s16 ? o->s16 + (size_t)o->frames * o->channels : NULL;
	float *f32 = o->f32 ? o->f32 + (size_t)o->frames * o->channels : NULL;
	size_t i;

	for (i = 0; i < count; i++, src += bytes) {
		int16_t s;
		float f;

		switch (codec) {
		case TABBY_DECODE_CODEC_PCM_U8:
			s = (int16_t)((src[0] - 128) * 256);
			f = (float)(src[0] - 128) / 128.0f;
			break;
		case TABBY_DECODE_CODEC_PCM_S8:
			s = (int16_t)((int8_t)src[0] * 256);
			f = (float)(int8_t)src[0] / 128.0f;
			break;
		case TABBY_DECODE_CODEC_ULAW:
			s = tabby_dec_ulaw_to_s16(src[0]);
			f = (float)s / 32768.0f;
			break;
		case TABBY_DECODE_CODEC_ALAW:
			s = tabby_dec_alaw_to_s16(src[0]);
			f = (float)s / 32768.0f;
			break;
		case TABBY_DECODE_CODEC_FLOAT32: {
			uint32_t u = big_endian ? tabby_dec_be32(src) : tabby_dec_le32(src);
			memcpy(&f, &u, 4);
			s = tabby_dec_float_to_s16(f, rounding);
			break;
		}
		case TABBY_DECODE_CODEC_FLOAT64: {
			uint64_t u;
			double d;

			if (big_endian)
				u = ((uint64_t)tabby_dec_be32(src) << 32) | tabby_dec_be32(src + 4);
			else
				u = ((uint64_t)tabby_dec_le32(src + 4) << 32) | tabby_dec_le32(src);
			memcpy(&d, &u, 8);
			/* keep the float conversion in range; NaN passes through */
			if (d > 3.0e38)
				d = 3.0e38;
			else if (d < -3.0e38)
				d = -3.0e38;
			f = (float)d;
			s = tabby_dec_float_to_s16(f, rounding);
			break;
		}
		default: {
			/* signed integers of 2 to 4 bytes, moved to the top of 32 bits */
			uint32_t u = 0;
			int b;

			if (big_endian)
				for (b = 0; b < bytes; b++)
					u = (u << 8) | src[b];
			else
				for (b = bytes - 1; b >= 0; b--)
					u = (u << 8) | src[b];
			u <<= 8 * (4 - bytes);
			s = tabby_dec_top16(u);
			f = (float)(tabby_dec_signed32(u) / 2147483648.0);
			break;
		}
		}

		if (s16)
			s16[i] = s;
		if (f32)
			f32[i] = f;
	}
	o->frames += frames;
}

/* ------------------------------------------------------------------------ */
/* the output buffer */

void tabby_dec_out_init(struct tabby_dec_out *o, const struct tabby_dec_ctx *c, int channels)
{
	memset(o, 0, sizeof(*o));
	o->c = c;
	o->channels = channels;
}

void tabby_dec_out_init_fixed(struct tabby_dec_out *o, const struct tabby_dec_ctx *c, int channels,
	int16_t *s16, float *f32, uint32_t cap)
{
	tabby_dec_out_init(o, c, channels);
	o->fixed = 1;
	o->s16 = s16;
	o->f32 = f32;
	o->cap = cap;
}

/* How many of n new frames fit; the rest are counted as dropped */
static uint32_t tabby_dec_out_room(struct tabby_dec_out *o, uint32_t n)
{
	uint32_t room;

	if (!o->fixed)
		return n;
	room = o->cap - o->frames;
	if (n <= room)
		return n;
	o->over += n - room;
	return room;
}

void tabby_dec_out_release(struct tabby_dec_out *o)
{
	if (o->fixed) {
		o->frames = 0;
		o->over = 0;
		return;
	}
	tabby_dec_free(o->c, o->s16, o->s16_bytes);
	tabby_dec_free(o->c, o->f32, o->f32_bytes);
	o->s16 = NULL;
	o->f32 = NULL;
	o->s16_bytes = o->f32_bytes = 0;
	o->frames = o->cap = 0;
}

/* Moves the buffers to a capacity of cap frames (at least o->frames) */
static int tabby_dec_out_resize(struct tabby_dec_out *o, uint32_t cap)
{
	const struct tabby_dec_ctx *c = o->c;
	const size_t used = (size_t)o->frames * o->channels;
	size_t samples, s16_bytes = 0, f32_bytes = 0;
	int16_t *s16 = NULL;
	float *f32 = NULL;

	if ((size_t)cap > SIZE_MAX / sizeof(float) / (size_t)o->channels)
		return TABBY_DECODE_ERR_NOMEM;
	samples = (size_t)cap * o->channels;

	if (c->outputs & TABBY_DECODE_OUTPUT_S16) {
		s16_bytes = samples * sizeof(int16_t);
		s16 = tabby_dec_alloc(c, s16_bytes);
		if (!s16)
			return TABBY_DECODE_ERR_NOMEM;
	}
	if (c->outputs & TABBY_DECODE_OUTPUT_F32) {
		f32_bytes = samples * sizeof(float);
		f32 = tabby_dec_alloc(c, f32_bytes);
		if (!f32) {
			tabby_dec_free(c, s16, s16_bytes);
			return TABBY_DECODE_ERR_NOMEM;
		}
	}
	if (used) {
		if (s16)
			memcpy(s16, o->s16, used * sizeof(int16_t));
		if (f32)
			memcpy(f32, o->f32, used * sizeof(float));
	}
	tabby_dec_free(c, o->s16, o->s16_bytes);
	tabby_dec_free(c, o->f32, o->f32_bytes);
	o->s16 = s16;
	o->f32 = f32;
	o->s16_bytes = s16_bytes;
	o->f32_bytes = f32_bytes;
	o->cap = cap;
	return TABBY_DECODE_OK;
}

int tabby_dec_out_reserve(struct tabby_dec_out *o, uint32_t frames, int exact)
{
	uint64_t cap;

	if (frames <= o->cap || o->fixed)
		return TABBY_DECODE_OK;
	if (frames > o->c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;

	cap = frames;
	if (!exact) {
		uint64_t grown = o->cap ? (uint64_t)o->cap * 2 : 4096;
		if (grown > cap)
			cap = grown;
		if (cap > o->c->max_frames)
			cap = o->c->max_frames;
	}
	return tabby_dec_out_resize(o, (uint32_t)cap);
}

void tabby_dec_out_put_planar(struct tabby_dec_out *o, float *const *in, uint32_t n, int rounding)
{
	const int ch = o->channels;
	n = tabby_dec_out_room(o, n);
	int16_t *s16 = o->s16 ? o->s16 + (size_t)o->frames * ch : NULL;
	float *f32 = o->f32 ? o->f32 + (size_t)o->frames * ch : NULL;
	uint32_t i;
	int c;

	for (i = 0; i < n; i++) {
		for (c = 0; c < ch; c++) {
			const float x = in[c][i];
			if (s16)
				s16[(size_t)i * ch + c] = tabby_dec_float_to_s16(x, rounding);
			if (f32)
				f32[(size_t)i * ch + c] = x;
		}
	}
	o->frames += n;
}

void tabby_dec_out_put_s32(struct tabby_dec_out *o, const int32_t *in, uint32_t n)
{
	const size_t count = (size_t)(n = tabby_dec_out_room(o, n)) * o->channels;
	int16_t *s16 = o->s16 ? o->s16 + (size_t)o->frames * o->channels : NULL;
	float *f32 = o->f32 ? o->f32 + (size_t)o->frames * o->channels : NULL;
	size_t i;

	for (i = 0; i < count; i++) {
		const uint32_t u = (uint32_t)in[i];

		if (s16)
			s16[i] = tabby_dec_top16(u);
		if (f32)
			f32[i] = (float)(tabby_dec_signed32(u) / 2147483648.0);
	}
	o->frames += n;
}

void tabby_dec_out_put_interleaved(struct tabby_dec_out *o, const float *in, const int16_t *s16in, uint32_t n, int rounding)
{
	const size_t count = (size_t)(n = tabby_dec_out_room(o, n)) * o->channels;
	int16_t *s16 = o->s16 ? o->s16 + (size_t)o->frames * o->channels : NULL;
	float *f32 = o->f32 ? o->f32 + (size_t)o->frames * o->channels : NULL;
	size_t i;

	if (s16) {
		if (s16in)
			memcpy(s16, s16in, count * sizeof(int16_t));
		else
			for (i = 0; i < count; i++)
				s16[i] = tabby_dec_float_to_s16(in[i], rounding);
	}
	if (f32)
		memcpy(f32, in, count * sizeof(float));
	o->frames += n;
}

int tabby_dec_out_finish(struct tabby_dec_out *o, struct tabby_pcm *pcm)
{
	if (!o->frames) {
		tabby_dec_out_release(o);
		return TABBY_DECODE_ERR_EMPTY;
	}
	/* give back a buffer that grew well past the end; keep it if the
	 * allocator can't spare the copy */
	if (o->cap - o->frames > o->frames / 4)
		(void)tabby_dec_out_resize(o, o->frames);

	pcm->channels = o->channels;
	pcm->frames = o->frames;
	pcm->s16 = o->s16;
	pcm->f32 = o->f32;
	pcm->s16_bytes_ = o->s16_bytes;
	pcm->f32_bytes_ = o->f32_bytes;
	pcm->alloc_ = o->c->a;
	memset(o, 0, sizeof(*o));
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */
/* the uncompressed formats' reader */

/* frames converted per decode() call when streaming */
#define RAW_BLOCK 1024

static int raw_decode(struct tabby_dec_reader *r, struct tabby_dec_out *o)
{
	struct tabby_dec_raw *w = &r->raw;
	const size_t fb = (size_t)w->bytes * r->channels;
	uint32_t n = w->frames - w->pos;
	const uint8_t *p;
	size_t got;

	if (!n) {
		r->done = 1;
		return TABBY_DECODE_OK;
	}
	if (o && !o->fixed) {
		if (n > o->cap - o->frames)
			n = o->cap - o->frames;
	} else if (n > r->block) {
		n = r->block;
	}

	/* an io window holds a whole number of frames */
	if (!r->src.mem && (size_t)n * fb > r->src.cap)
		n = (uint32_t)(r->src.cap / fb);
	p = tabby_dec_src_get(&r->src, w->data_off + (uint64_t)w->pos * fb, (size_t)n * fb, &got);
	if (got / fb < n) {
		n = (uint32_t)(got / fb);
		if (!n) {
			/* the io ended inside the data chunk */
			r->truncated = 1;
			r->done = 1;
			return TABBY_DECODE_OK;
		}
	}
	if (o)
		tabby_dec_out_put_raw(o, p, n, w->codec, w->bytes, w->big_endian, r->c.rounding);
	w->pos += n;
	if (w->pos == w->frames)
		r->done = 1;
	return TABBY_DECODE_OK;
}

static int raw_seek(struct tabby_dec_reader *r, uint64_t target, uint64_t *at)
{
	struct tabby_dec_raw *w = &r->raw;

	w->pos = target < w->frames ? (uint32_t)target : w->frames;
	r->done = (w->pos == w->frames);
	*at = w->pos;
	return TABBY_DECODE_OK;
}

static void raw_close(struct tabby_dec_reader *r)
{
	(void)r;
}

static const struct tabby_dec_ops raw_ops = { raw_decode, raw_seek, raw_close, NULL };

int tabby_dec_raw_open(struct tabby_dec_reader *r, uint64_t data_off, uint32_t frames, int codec,
	int bytes, int channels, int big_endian)
{
	r->ops = &raw_ops;
	r->codec = codec;
	r->channels = channels;
	r->frames = frames;
	r->frames_exact = 1;
	r->limit = frames;
	r->block = RAW_BLOCK;
	r->audio_off = data_off;
	r->lookahead = (uint64_t)RAW_BLOCK * (uint64_t)bytes * (uint64_t)channels;
	if (r->lookahead > TABBY_DEC_SRC_WINDOW)
		r->lookahead = TABBY_DEC_SRC_WINDOW;
	r->raw.data_off = data_off;
	r->raw.frames = frames;
	r->raw.pos = 0;
	r->raw.codec = codec;
	r->raw.bytes = bytes;
	r->raw.big_endian = big_endian;
	return TABBY_DECODE_OK;
}

int tabby_dec_raw_decode_all(struct tabby_dec_reader *r, struct tabby_pcm *pcm)
{
	struct tabby_dec_out o;
	int e;

	tabby_dec_out_init(&o, r->src.c, r->channels);
	e = tabby_dec_out_reserve(&o, r->raw.frames, 1);
	while (e == TABBY_DECODE_OK && !r->done)
		e = raw_decode(r, &o);
	if (e != TABBY_DECODE_OK) {
		tabby_dec_out_release(&o);
		return e;
	}
	e = tabby_dec_out_finish(&o, pcm);
	if (e != TABBY_DECODE_OK)
		return e;
	pcm->codec = r->codec;
	pcm->rate = r->rate;
	pcm->truncated = r->truncated;
	return TABBY_DECODE_OK;
}
