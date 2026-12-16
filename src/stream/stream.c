/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Streams (include/tabby/stream.h): a decode reader from src/decode, a
 * block of its output, a position and a loop. The reader is the one
 * tabby_decode() runs to the end; here it runs a block at a time.
 *
 * On a byte ring (ring.c) the reader's source reads the ring instead of an
 * io. Before each decode call the stream checks that the ring holds the
 * reader's lookahead past what the source has read, and if it doesn't the
 * read stops short as an underrun, so the reader never runs out part way
 * through a codec unit. A seek starts the reader over from the start of
 * the audio and decodes forward to the frame, RING_SEEK_BUDGET frames per
 * read at most. A PCM ring has no reader at all; reads copy out of it. */

#include <string.h>

#include "tabby/stream.h"

#include "../decode/decode-internal.h"
#include "stream-internal.h"

/* The CMake build compiles only the readers its options ask for. */
#if defined(TABBY_BUILD_DECODERS) && ((TABBY_DECODERS) & ~(TABBY_BUILD_DECODERS))
#error "TABBY_DECODERS names a reader this build doesn't compile; check the TABBY_DECODE_* options"
#endif

/* a seek on a byte ring: the reader starts over, then decodes forward */
enum { RING_SEEK_NONE = 0, RING_SEEK_RESTART, RING_SEEK_FORWARD };
#define RING_SEEK_BUDGET 65536u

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
	int e = tabby_dec_reader_open(r, 1);

	if (e != TABBY_DECODE_OK)
		return e;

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

int tabby_stream_open_pcm_ring(tabby_stream **out, tabby_pcm_ring *ring, const struct tabby_decode_options *opt)
{
	struct tabby_dec_ctx c;
	tabby_stream *s;
	int e, format;

	if (out)
		*out = NULL;
	if (!out || !ring)
		return TABBY_DECODE_ERR_ARGUMENT;
	e = stream_new(&s, opt, &c);
	if (e != TABBY_DECODE_OK)
		return e;
	if (!tabby_pcm_ring_claim(ring)) {
		stream_free(s);
		return TABBY_DECODE_ERR_ARGUMENT;
	}
	s->pcm = ring;
	tabby_pcm_ring_info(ring, &format, &s->r.channels, &s->r.rate);
	s->r.format = TABBY_DECODE_FORMAT_UNKNOWN;
	s->r.codec = format == TABBY_PCM_S16 ? TABBY_DECODE_CODEC_PCM_S16 : TABBY_DECODE_CODEC_FLOAT32;
	s->r.limit = UINT64_MAX;
	s->loop_mode = TABBY_STREAM_LOOP_OFF;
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
	if (!s)
		return 0;
	return s->ring_seek ? s->seek_target : s->pos;
}

int tabby_stream_underrun(const tabby_stream *s)
{
	return s ? s->underrun : 0;
}

/* The bytes the reader can ask for in one decode call */
static uint64_t ring_lookahead(const tabby_stream *s)
{
	return s->r.lookahead ? s->r.lookahead : TABBY_DEC_LOOKAHEAD;
}

/* 1 if the byte ring holds enough for the reader's next decode call */
static int ring_admit(tabby_stream *s)
{
	const struct tabby_dec_src *src = &s->r.src;

	return tabby_byte_ring_covers(s->bring, src->base + src->win_off + src->win_len, ring_lookahead(s));
}

int tabby_stream_attach_byte_ring(tabby_stream *s, tabby_byte_ring *ring)
{
	struct tabby_dec_src *src;
	uint64_t fpk = 0;

	if (!s || !ring || s->pcm || s->bring || s->r.src.mem || !s->r.ops)
		return TABBY_DECODE_ERR_ARGUMENT;
	src = &s->r.src;
	if (s->r.frames_exact && s->r.frames && src->size > s->r.audio_off) {
		fpk = (s->r.frames << 10) / (src->size - s->r.audio_off);
		if (fpk > UINT32_MAX)
			fpk = UINT32_MAX;
	}
	if (!tabby_byte_ring_claim(ring, src->base + src->size, (uint32_t)fpk, src->base + s->r.audio_off, &src->io))
		return TABBY_DECODE_ERR_ARGUMENT;
	src->nonblocking = 1;
	src->starved = 0;
	tabby_dec_src_forget(src);
	s->bring = ring;
	tabby_byte_ring_set_loop(ring, s->loop_mode != TABBY_STREAM_LOOP_OFF);

	/* the reader starts over from the ring, at the frame the stream is at */
	s->seek_target = tabby_stream_tell(s);
	s->ring_seek = RING_SEEK_RESTART;
	s->blk.frames = 0;
	s->blk_pos = 0;
	return TABBY_DECODE_OK;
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
		int e;

		if (s->bring && !ring_admit(s)) {
			s->underrun = 1;
			return TABBY_DECODE_OK;
		}
		e = r->ops->decode(r, &s->blk);
		/* it asked for more than its lookahead: the ring is too small
		 * for it, which fails like a window that can't grow */
		if (r->src.starved) {
			s->ring_error = 1;
			return TABBY_DECODE_ERR_NOMEM;
		}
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

/* Carries on with a seek on a byte ring as far as the ring and the budget
 * allow. It's done when ring_seek is back to NONE. */
static int ring_seek_run(tabby_stream *s)
{
	struct tabby_dec_reader *r = &s->r;
	uint32_t budget = RING_SEEK_BUDGET;
	int e;

	if (s->ring_seek == RING_SEEK_RESTART) {
		uint64_t at = 0;

		if (!tabby_byte_ring_covers(s->bring, r->src.base + r->audio_off, ring_lookahead(s)))
			return TABBY_DECODE_OK;
		/* an empty window where the audio starts, which is where the
		 * reader reads next, so ring_admit() checks from there */
		tabby_dec_src_forget(&r->src);
		r->src.win_off = r->audio_off;
		e = r->ops->seek(r, 0, &at);
		if (r->src.starved) {
			s->ring_error = 1;
			return TABBY_DECODE_ERR_NOMEM;
		}
		if (e != TABBY_DECODE_OK)
			return e;
		if (s->seek_target > 0)
			s->seeks_from_start++;
		s->blk.frames = 0;
		s->blk_pos = 0;
		s->pos = at;
		s->ring_seek = RING_SEEK_FORWARD;
	}
	while (s->pos < s->seek_target) {
		uint32_t n;

		if (!budget)
			return TABBY_DECODE_OK;
		e = stream_fill(s);
		if (e != TABBY_DECODE_OK)
			return e;
		if (!s->blk.frames) {
			if (s->underrun)
				return TABBY_DECODE_OK;
			break; /* the data ends before the frame */
		}
		n = s->blk.frames;
		budget = budget > n ? budget - n : 0;
		if (n > s->seek_target - s->pos)
			n = (uint32_t)(s->seek_target - s->pos);
		s->blk_pos = n;
		s->pos += n;
	}
	s->ring_seek = RING_SEEK_NONE;
	return TABBY_DECODE_OK;
}

/* The reader's seek, then decoding up to the frame */
static int stream_seek(tabby_stream *s, uint64_t frame)
{
	uint64_t at = 0;
	int e;

	/* inside the block already decoded */
	if (!s->ring_seek && frame >= s->pos && frame - s->pos <= s->blk.frames - s->blk_pos) {
		s->blk_pos += (uint32_t)(frame - s->pos);
		s->pos = frame;
		return TABBY_DECODE_OK;
	}
	if (s->bring) {
		/* ring_seek_run() does it as the data comes */
		s->ring_seek = RING_SEEK_RESTART;
		s->seek_target = frame;
		s->blk.frames = 0;
		s->blk_pos = 0;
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
	if (s->pcm)
		return frame == s->pos ? TABBY_DECODE_OK : TABBY_DECODE_ERR_ARGUMENT;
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
	if (s->pcm && mode != TABBY_STREAM_LOOP_OFF)
		return TABBY_DECODE_ERR_ARGUMENT;
	s->loop_mode = mode;
	if (s->bring)
		tabby_byte_ring_set_loop(s->bring, mode != TABBY_STREAM_LOOP_OFF);
	return TABBY_DECODE_OK;
}

int tabby_stream_set_loop_points(tabby_stream *s, uint64_t start, uint64_t end)
{
	if (!s || s->pcm || start >= end || (s->r.frames_exact && end > s->r.frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	s->points_start = start;
	s->points_end = end;
	s->have_points = 1;
	s->loop_mode = TABBY_STREAM_LOOP_POINTS;
	if (s->bring)
		tabby_byte_ring_set_loop(s->bring, 1);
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

		if (s->loop_mode && end != UINT64_MAX && s->pos == end && !s->ring_seek) {
			/* the loop's end: back to its start */
			e = stream_seek(s, loop_start_of(s));
			if (e != TABBY_DECODE_OK)
				return e;
		}
		if (s->ring_seek) {
			e = ring_seek_run(s);
			if (e != TABBY_DECODE_OK)
				return e;
			if (s->ring_seek) {
				s->underrun = 1;
				break;
			}
		}
		if (s->blk_pos == s->blk.frames) {
			e = stream_fill(s);
			if (e != TABBY_DECODE_OK)
				return e;
			if (!s->blk.frames) {
				if (s->underrun)
					break;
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

/* stream_read() for every source: a PCM ring copies straight out */
static int stream_read_any(tabby_stream *s, int16_t *s16, float *f32, uint32_t frames, uint32_t *got)
{
	int e;

	s->underrun = 0;
	if (s->ring_error)
		return TABBY_DECODE_ERR_NOMEM;
	if (s->pcm) {
		int end = 0;

		*got = tabby_pcm_ring_read(s->pcm, s16, f32, frames, s->r.c.rounding, &end);
		s->pos += *got;
		s->underrun = *got < frames && !end;
		return TABBY_DECODE_OK;
	}
	e = stream_read(s, s16, f32, frames, got);
	if (s->bring)
		tabby_byte_ring_set_ahead(s->bring, s->ring_seek ? 0 : s->blk.frames - s->blk_pos);
	return e;
}

int tabby_stream_read_s16(tabby_stream *s, int16_t *out, uint32_t frames, uint32_t *got)
{
	if (got)
		*got = 0;
	if (!s || !got || (!out && frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	return stream_read_any(s, out, NULL, frames, got);
}

int tabby_stream_read_f32(tabby_stream *s, float *out, uint32_t frames, uint32_t *got)
{
	if (got)
		*got = 0;
	if (!s || !got || (!out && frames))
		return TABBY_DECODE_ERR_ARGUMENT;
	return stream_read_any(s, NULL, out, frames, got);
}

int tabby_stream_loop_info(const tabby_stream *s, uint64_t *start, uint64_t *end)
{
	if (!s->loop_mode)
		return 0;
	*start = loop_start_of(s);
	*end = loop_end_of(s);
	return 1;
}
