/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Streams (include/tabby/stream.h): a decode reader from src/decode, a
 * block of its output, a position and a loop. The reader is the one
 * tabby_decode() runs to the end; here it runs a block at a time. */

#include <string.h>

#include "tabby/stream.h"

#include "../decode/decode-internal.h"
#include "stream-internal.h"

/* The CMake build compiles only the readers its options ask for. */
#if defined(TABBY_BUILD_DECODERS) && ((TABBY_DECODERS) & ~(TABBY_BUILD_DECODERS))
#error "TABBY_DECODERS names a reader this build doesn't compile; check the TABBY_DECODE_* options"
#endif

static void stream_free(tabby_stream *s)
{
	struct tabby_decode_allocator a = s->r.c.a;

	if (s->r.ops)
		s->r.ops->close(&s->r);
	tabby_dec_out_release(&s->blk);
	tabby_dec_src_release(&s->r.src);
	a.free(a.user, s, sizeof(*s));
}

/* Opens the reader for whatever the source holds */
static int stream_open(tabby_stream *s)
{
	struct tabby_dec_reader *r = &s->r;
	int e, format = tabby_dec_detect(&r->src);

	switch (format) {
#if TABBY_HAS_DECODER(TABBY_DEC_WAV)
	case TABBY_DECODE_FORMAT_WAV:    e = tabby_dec_wav_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_AU)
	case TABBY_DECODE_FORMAT_AU:     e = tabby_dec_au_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	case TABBY_DECODE_FORMAT_MP3:    e = tabby_dec_mp3_open(r, 1); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
	case TABBY_DECODE_FORMAT_VORBIS: e = tabby_dec_vorbis_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_FLAC)
	case TABBY_DECODE_FORMAT_FLAC:   e = tabby_dec_flac_open(r); break;
#endif
	case TABBY_DECODE_FORMAT_UNKNOWN: e = TABBY_DECODE_ERR_FORMAT; break;
	default:                         e = TABBY_DECODE_ERR_UNSUPPORTED; break;
	}
	if (e != TABBY_DECODE_OK) {
		r->ops = NULL;
		return e;
	}
	r->format = format;

	/* the block holds both kinds of sample, so either read gets what
	 * tabby_decode() would have given */
	s->ctx_blk = r->c;
	s->ctx_blk.outputs = TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32;
	tabby_dec_out_init(&s->blk, &s->ctx_blk, r->channels);
	e = tabby_dec_out_reserve(&s->blk, r->block, 1);
	if (e != TABBY_DECODE_OK)
		return e;
	s->loop_mode = TABBY_STREAM_LOOP_OFF;
	return TABBY_DECODE_OK;
}

static int stream_new(tabby_stream **out, const struct tabby_decode_options *opt, struct tabby_dec_ctx *c)
{
	tabby_stream *s;
	int e;

	*out = NULL;
	e = tabby_dec_setup(opt, c);
	if (e != TABBY_DECODE_OK)
		return e;
	s = c->a.alloc(c->a.user, sizeof(*s));
	if (!s)
		return TABBY_DECODE_ERR_NOMEM;
	memset(s, 0, sizeof(*s));
	s->r.c = *c;
	s->r.c.max_frames = TABBY_DECODE_MAX_FRAMES;
	*out = s;
	return TABBY_DECODE_OK;
}

int tabby_stream_open_memory(tabby_stream **out, const void *data, size_t size,
	const struct tabby_decode_options *opt)
{
	struct tabby_dec_ctx c;
	tabby_stream *s;
	int e;

	if (out)
		*out = NULL;
	if (!out || !data)
		return TABBY_DECODE_ERR_ARGUMENT;
	e = stream_new(&s, opt, &c);
	if (e != TABBY_DECODE_OK)
		return e;
	tabby_dec_src_memory(&s->r.src, &s->r.c, data, size);
	e = stream_open(s);
	if (e != TABBY_DECODE_OK) {
		stream_free(s);
		return e;
	}
	*out = s;
	return TABBY_DECODE_OK;
}

int tabby_stream_open_io(tabby_stream **out, const struct tabby_stream_io *io, uint64_t size,
	const struct tabby_decode_options *opt)
{
	return tabby_stream_open_io_window(out, io, size, opt, TABBY_DEC_SRC_WINDOW);
}

int tabby_stream_open_io_window(tabby_stream **out, const struct tabby_stream_io *io, uint64_t size,
	const struct tabby_decode_options *opt, size_t window)
{
	struct tabby_dec_ctx c;
	struct tabby_dec_io dio;
	tabby_stream *s;
	int e;

	if (out)
		*out = NULL;
	if (!out || !io || !io->read || !io->seek || !window)
		return TABBY_DECODE_ERR_ARGUMENT;
	e = stream_new(&s, opt, &c);
	if (e != TABBY_DECODE_OK)
		return e;
	dio.read = io->read;
	dio.seek = io->seek;
	dio.user = io->user;
	e = tabby_dec_src_io(&s->r.src, &s->r.c, &dio, size, window);
	if (e == TABBY_DECODE_OK)
		e = stream_open(s);
	if (e != TABBY_DECODE_OK) {
		stream_free(s);
		return e;
	}
	*out = s;
	return TABBY_DECODE_OK;
}

void tabby_stream_close(tabby_stream *s)
{
	if (s)
		stream_free(s);
}

int tabby_stream_get_info(const tabby_stream *s, struct tabby_stream_info *info)
{
	if (info)
		memset(info, 0, sizeof(*info));
	if (!s || !info)
		return TABBY_DECODE_ERR_ARGUMENT;
	info->format = s->r.format;
	info->codec = s->r.codec;
	info->channels = s->r.channels;
	info->rate = s->r.rate;
	info->frames = s->r.frames;
	info->frames_exact = s->r.frames_exact;
	info->has_loop = s->r.has_loop;
	info->loop_start = s->r.loop_start;
	info->loop_end = s->r.loop_end;
	info->loop_type = s->r.loop_type;
	return TABBY_DECODE_OK;
}

int tabby_stream_truncated(const tabby_stream *s)
{
	return s ? (s->r.truncated || s->r.src.short_read) : 0;
}

uint64_t tabby_stream_tell(const tabby_stream *s)
{
	return s ? s->pos : 0;
}

/* The frame the loop goes back from: UINT64_MAX for the end of the data */
static uint64_t loop_end_of(const tabby_stream *s)
{
	switch (s->loop_mode) {
	case TABBY_STREAM_LOOP_FILE:
		if (s->r.has_loop)
			return s->r.loop_end;
		/* fall through */
	case TABBY_STREAM_LOOP_WHOLE:
		return s->r.frames_exact ? s->r.frames : UINT64_MAX;
	case TABBY_STREAM_LOOP_POINTS:
		return s->points_end;
	default:
		return UINT64_MAX;
	}
}

static uint64_t loop_start_of(const tabby_stream *s)
{
	if (s->loop_mode == TABBY_STREAM_LOOP_FILE && s->r.has_loop)
		return s->r.loop_start;
	if (s->loop_mode == TABBY_STREAM_LOOP_POINTS)
		return s->points_start;
	return 0;
}

/* Decodes the next block. Returns an error, or OK with the block empty at
 * the end of the stream. */
static int stream_fill(tabby_stream *s)
{
	struct tabby_dec_reader *r = &s->r;

	s->blk.frames = 0;
	s->blk_pos = 0;
	while (!s->blk.frames && !r->done) {
		int e = r->ops->decode(r, &s->blk);

		if (e != TABBY_DECODE_OK)
			return e;
		if (r->src.nomem)
			return TABBY_DECODE_ERR_NOMEM;
		/* the length after trimming */
		if (s->pos + s->blk.frames >= r->limit) {
			s->blk.frames = (uint32_t)(r->limit > s->pos ? r->limit - s->pos : 0);
			r->done = 1;
		}
	}
	return TABBY_DECODE_OK;
}

/* The reader's seek, then decoding up to the frame */
static int stream_seek(tabby_stream *s, uint64_t frame)
{
	uint64_t at = 0;
	int e;

	/* inside the block already decoded */
	if (frame >= s->pos && frame - s->pos <= s->blk.frames - s->blk_pos) {
		s->blk_pos += (uint32_t)(frame - s->pos);
		s->pos = frame;
		return TABBY_DECODE_OK;
	}
	e = s->r.ops->seek(&s->r, frame, &at);
	if (at == 0 && frame > 0)
		s->seeks_from_start++;
	s->blk.frames = 0;
	s->blk_pos = 0;
	s->pos = at;
	if (e != TABBY_DECODE_OK)
		return e;
	while (s->pos < frame) {
		uint32_t n;

		e = stream_fill(s);
		if (e != TABBY_DECODE_OK)
			return e;
		if (!s->blk.frames)
			break;
		n = s->blk.frames;
		if (n > frame - s->pos)
			n = (uint32_t)(frame - s->pos);
		s->blk_pos = n;
		s->pos += n;
	}
	return TABBY_DECODE_OK;
}

int tabby_stream_seek(tabby_stream *s, uint64_t frame)
{
	if (!s)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (s->r.frames_exact && frame > s->r.frames)
		return TABBY_DECODE_ERR_ARGUMENT;
	return stream_seek(s, frame);
}

int tabby_stream_set_loop(tabby_stream *s, int mode)
{
	if (!s || mode < TABBY_STREAM_LOOP_OFF || mode > TABBY_STREAM_LOOP_POINTS)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (mode == TABBY_STREAM_LOOP_POINTS && !s->have_points)
		return TABBY_DECODE_ERR_ARGUMENT;
	s->loop_mode = mode;
	return TABBY_DECODE_OK;
}

int tabby_stream_set_loop_points(tabby_stream *s, uint64_t start, uint64_t end)
{
	if (!s || start >= end || (s->r.frames_exact && end > s->r.frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	s->points_start = start;
	s->points_end = end;
	s->have_points = 1;
	s->loop_mode = TABBY_STREAM_LOOP_POINTS;
	return TABBY_DECODE_OK;
}

/* Copies frames out of the block into s16 or f32 */
static int stream_read(tabby_stream *s, int16_t *s16, float *f32, uint32_t frames, uint32_t *got)
{
	const int ch = s->r.channels;
	uint32_t done = 0;
	int wrapped_empty = 0;

	while (done < frames) {
		const uint64_t end = s->loop_mode ? loop_end_of(s) : UINT64_MAX;
		uint32_t n;
		int e;

		if (s->loop_mode && end != UINT64_MAX && s->pos == end) {
			/* the loop's end: back to its start */
			e = stream_seek(s, loop_start_of(s));
			if (e != TABBY_DECODE_OK)
				return e;
		}
		if (s->blk_pos == s->blk.frames) {
			e = stream_fill(s);
			if (e != TABBY_DECODE_OK)
				return e;
			if (!s->blk.frames) {
				/* the end of the data: a loop that ends there goes round,
				 * unless going round gave nothing either */
				if (!s->loop_mode || wrapped_empty)
					break;
				wrapped_empty = 1;
				e = stream_seek(s, loop_start_of(s));
				if (e != TABBY_DECODE_OK)
					return e;
				continue;
			}
		}
		wrapped_empty = 0;

		n = s->blk.frames - s->blk_pos;
		if (n > frames - done)
			n = frames - done;
		if (s->loop_mode && end != UINT64_MAX && s->pos < end && n > end - s->pos)
			n = (uint32_t)(end - s->pos);
		if (s16)
			memcpy(s16 + (size_t)done * ch, s->blk.s16 + (size_t)s->blk_pos * ch, (size_t)n * ch * sizeof(int16_t));
		else
			memcpy(f32 + (size_t)done * ch, s->blk.f32 + (size_t)s->blk_pos * ch, (size_t)n * ch * sizeof(float));
		s->blk_pos += n;
		s->pos += n;
		done += n;
	}
	*got = done;
	return TABBY_DECODE_OK;
}

int tabby_stream_read_s16(tabby_stream *s, int16_t *out, uint32_t frames, uint32_t *got)
{
	if (got)
		*got = 0;
	if (!s || !got || (!out && frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	return stream_read(s, out, NULL, frames, got);
}

int tabby_stream_read_f32(tabby_stream *s, float *out, uint32_t frames, uint32_t *got)
{
	if (got)
		*got = 0;
	if (!s || !got || (!out && frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	return stream_read(s, NULL, out, frames, got);
}

int tabby_stream_loop_info(const tabby_stream *s, uint64_t *start, uint64_t *end)
{
	if (!s->loop_mode)
		return 0;
	*start = loop_start_of(s);
	*end = loop_end_of(s);
	return 1;
}
