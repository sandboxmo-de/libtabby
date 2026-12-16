/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Decoding a step at a time into the caller's buffer (tabby_decode_begin()
 * and the rest), probing and scanning any source, and the WAV cache
 * header.
 *
 * A step runs the same reader tabby_decode() and the streams run, opened
 * on memory or an io, with its output going straight into the caller's
 * buffer. The reader's decode() makes one codec unit per call. The trims
 * tabby_decode() applies after its whole decode are applied as the output
 * reaches them: the reader's limit (the Vorbis stream's last granule
 * position, an MP3 file's length from its LAME tag) while decoding, and the
 * MP3 end trim from the samples actually decoded once the reader stops.
 * Frames that don't fit the buffer are counted rather than written, so a
 * file longer than its probe said still ends with the right error and the
 * buffer full. */

#include <string.h>

#include "../tabby-internal.h"
#include "decode-internal.h"

enum { STEP_IDLE = 0, STEP_RUNNING, STEP_DONE, STEP_FAILED, STEP_ENDED };

struct step {
	uint32_t magic;
	int state;
	int error;
	struct tabby_dec_reader r;
	struct tabby_dec_out o;
	struct tabby_decode_result res;
};

#define STEP_MAGIC 0x74627364u

TABBY_STATIC_ASSERT(sizeof(struct step) <= TABBY_DECODE_CTX_SIZE, "the context's documented size");

static struct step *step_of(struct tabby_decode_ctx *ctx)
{
	return (struct step *)(void *)ctx->opaque_.bytes;
}

/* Sets up src on the caller's source */
static int src_open(struct tabby_dec_src *s, const struct tabby_dec_ctx *c, const struct tabby_decode_source *src)
{
	if (!src)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (src->data) {
		if (src->io || src->size > SIZE_MAX)
			return TABBY_DECODE_ERR_ARGUMENT;
		tabby_dec_src_memory(s, c, src->data, (size_t)src->size);
		return TABBY_DECODE_OK;
	}
	if (!src->io || !src->io->read || !src->io->seek)
		return TABBY_DECODE_ERR_ARGUMENT;
	{
		struct tabby_dec_io io;

		io.read = src->io->read;
		io.seek = src->io->seek;
		io.user = src->io->user;
		return tabby_dec_src_io(s, c, &io, src->size, TABBY_DEC_SRC_WINDOW);
	}
}

int tabby_decode_probe_source(const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, struct tabby_decode_info *info)
{
	struct tabby_dec_ctx c;
	struct tabby_dec_src s;
	int e;

	if (info)
		memset(info, 0, sizeof(*info));
	if (!info)
		return TABBY_DECODE_ERR_ARGUMENT;
	e = tabby_dec_setup(opt, &c);
	if (e == TABBY_DECODE_OK)
		e = src_open(&s, &c, src);
	if (e != TABBY_DECODE_OK)
		return e;
	e = tabby_dec_probe_src(&s, info);
	tabby_dec_src_release(&s);
	return e;
}

int tabby_decode_scan_mp3_length(const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, uint32_t *frames, int *exact)
{
	struct tabby_dec_ctx c;
	struct tabby_dec_src s;
	uint64_t n = 0;
	int e, x = 0;

	if (frames)
		*frames = 0;
	if (exact)
		*exact = 0;
	if (!frames || !exact)
		return TABBY_DECODE_ERR_ARGUMENT;
	e = tabby_dec_setup(opt, &c);
	if (e == TABBY_DECODE_OK)
		e = src_open(&s, &c, src);
	if (e != TABBY_DECODE_OK)
		return e;
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	if (tabby_dec_detect(&s) != TABBY_DECODE_FORMAT_MP3)
		e = TABBY_DECODE_ERR_FORMAT;
	else
		e = tabby_dec_mp3_scan_length(&s, &n, &x);
#else
	e = TABBY_DECODE_ERR_UNSUPPORTED;
#endif
	tabby_dec_src_release(&s);
	if (e != TABBY_DECODE_OK)
		return e;
	if (n > c.max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;
	*frames = (uint32_t)n;
	*exact = x;
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */

int tabby_decode_begin(struct tabby_decode_ctx *ctx, const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, const struct tabby_decode_dest *dest)
{
	struct step *st;
	struct tabby_dec_reader *r;
	int e;

	if (!ctx)
		return TABBY_DECODE_ERR_ARGUMENT;
	st = step_of(ctx);
	memset(st, 0, sizeof(*st));
	st->magic = STEP_MAGIC;
	st->state = STEP_FAILED;
	st->error = TABBY_DECODE_ERR_ARGUMENT;
	if (!dest || (!dest->s16 && !dest->f32) || dest->frames > TABBY_DECODE_MAX_FRAMES)
		return st->error;

	r = &st->r;
	e = tabby_dec_setup(opt, &r->c);
	if (e == TABBY_DECODE_OK)
		e = src_open(&r->src, &r->c, src);
	if (e != TABBY_DECODE_OK) {
		st->error = e;
		return e;
	}
	r->src.c = &r->c;
	r->no_seek = 1;
	r->fixed_channels = 1;
	e = tabby_dec_reader_open(r, 0);
	if (e == TABBY_DECODE_OK && dest->channels != r->channels)
		e = TABBY_DECODE_ERR_ARGUMENT;
	if (e != TABBY_DECODE_OK) {
		if (r->ops)
			r->ops->close(r);
		r->ops = NULL;
		tabby_dec_src_release(&r->src);
		st->error = e;
		return e;
	}

	tabby_dec_out_init_fixed(&st->o, &r->c, r->channels, dest->s16, dest->f32, dest->frames);
	st->res.format = r->format;
	st->res.codec = r->codec;
	st->res.channels = r->channels;
	st->res.rate = r->rate;
	st->res.has_loop = r->has_loop;
	st->res.loop_start = (uint32_t)r->loop_start;
	st->res.loop_end = (uint32_t)r->loop_end;
	st->res.loop_type = r->loop_type;
	st->state = STEP_RUNNING;
	st->error = TABBY_DECODE_OK;
	return TABBY_DECODE_OK;
}

/* Drops the last n frames made: the dropped ones first, then written ones */
static void step_cut(struct tabby_dec_out *o, uint64_t n)
{
	const uint64_t from_over = n < o->over ? n : o->over;

	o->over -= from_over;
	n -= from_over;
	o->frames -= (uint32_t)(n < o->frames ? n : o->frames);
}

/* The decode has stopped: the end trim, the checks, the result */
static int step_finish(struct step *st)
{
	struct tabby_dec_reader *r = &st->r;
	struct tabby_dec_out *o = &st->o;
	uint64_t total = (uint64_t)o->frames + o->over;
	const uint64_t keep = r->ops->length ? r->ops->length(r) : UINT64_MAX;

	if (total > keep) {
		step_cut(o, total - keep);
		total = keep;
	}
	st->res.frames = o->frames;
	st->res.truncated = r->truncated || r->src.short_read;
	if (!total)
		return TABBY_DECODE_ERR_EMPTY;
	if (total > r->c.max_frames || o->over)
		return TABBY_DECODE_ERR_TOO_LONG;
	return TABBY_DECODE_OK;
}

int tabby_decode_step(struct tabby_decode_ctx *ctx, uint32_t max_frames, int *done)
{
	struct step *st;
	struct tabby_dec_reader *r;
	uint64_t before;
	int e = TABBY_DECODE_OK;

	if (done)
		*done = 0;
	if (!ctx || !done)
		return TABBY_DECODE_ERR_ARGUMENT;
	st = step_of(ctx);
	if (st->magic != STEP_MAGIC || st->state == STEP_IDLE || st->state == STEP_ENDED)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (st->state != STEP_RUNNING) {
		*done = 1;
		return st->error;
	}

	r = &st->r;
	before = (uint64_t)st->o.frames + st->o.over;
	do {
		uint64_t total;

		e = r->ops->decode(r, &st->o);
		if (e == TABBY_DECODE_OK && r->src.nomem)
			e = TABBY_DECODE_ERR_NOMEM;
		if (e != TABBY_DECODE_OK)
			break;
		/* the length after trimming, as the streams apply it */
		total = (uint64_t)st->o.frames + st->o.over;
		if (total >= r->limit) {
			step_cut(&st->o, total - r->limit);
			r->done = 1;
		}
	} while (!r->done && (uint64_t)st->o.frames + st->o.over - before < max_frames);

	if (e == TABBY_DECODE_OK && !r->done)
		return TABBY_DECODE_OK;
	if (e == TABBY_DECODE_OK)
		e = step_finish(st);
	st->state = (e == TABBY_DECODE_OK) ? STEP_DONE : STEP_FAILED;
	st->error = e;
	st->res.frames = st->o.frames;
	*done = 1;
	return e;
}

uint32_t tabby_decode_frames_written(const struct tabby_decode_ctx *ctx)
{
	const struct step *st;

	if (!ctx)
		return 0;
	st = (const struct step *)(const void *)ctx->opaque_.bytes;
	if (st->magic != STEP_MAGIC || st->state == STEP_IDLE || st->state == STEP_ENDED)
		return 0;
	return st->o.frames;
}

void tabby_decode_end(struct tabby_decode_ctx *ctx, struct tabby_decode_result *res)
{
	struct step *st;

	if (res)
		memset(res, 0, sizeof(*res));
	if (!ctx)
		return;
	st = step_of(ctx);
	if (st->magic != STEP_MAGIC)
		return;
	if (res && st->state != STEP_IDLE) {
		*res = st->res;
		if (st->state == STEP_RUNNING)
			res->frames = st->o.frames;
	}
	if (st->state == STEP_RUNNING || st->state == STEP_DONE || st->state == STEP_FAILED) {
		if (st->r.ops)
			st->r.ops->close(&st->r);
		st->r.ops = NULL;
		tabby_dec_src_release(&st->r.src);
	}
	st->state = STEP_ENDED;
}

/* ------------------------------------------------------------------------ */

static void put_le16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	put_le16(p, v & 0xFFFF);
	put_le16(p + 2, v >> 16);
}

int tabby_decode_write_wav_header(uint8_t *buf44, uint32_t frames, int channels, uint32_t rate)
{
	uint64_t data;

	if (!buf44 || channels < 1 || channels > TABBY_DECODE_MAX_CHANNELS || !rate)
		return TABBY_DECODE_ERR_ARGUMENT;
	data = (uint64_t)frames * (uint64_t)channels * 2;
	if (data > 0xFFFFFFFFu - 36 || (uint64_t)rate * (uint64_t)channels * 2 > 0xFFFFFFFFu)
		return TABBY_DECODE_ERR_ARGUMENT;
	memcpy(buf44, "RIFF", 4);
	put_le32(buf44 + 4, (uint32_t)(36 + data));
	memcpy(buf44 + 8, "WAVEfmt ", 8);
	put_le32(buf44 + 16, 16);
	put_le16(buf44 + 20, 1);                       /* WAVE_FORMAT_PCM */
	put_le16(buf44 + 22, (uint32_t)channels);
	put_le32(buf44 + 24, rate);
	put_le32(buf44 + 28, rate * (uint32_t)channels * 2); /* bytes per second */
	put_le16(buf44 + 32, (uint32_t)channels * 2);  /* block align */
	put_le16(buf44 + 34, 16);
	memcpy(buf44 + 36, "data", 4);
	put_le32(buf44 + 40, (uint32_t)data);
	return TABBY_DECODE_OK;
}
