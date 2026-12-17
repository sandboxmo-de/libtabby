/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The stream object, shared by stream.c and the music player. Not
 * installed. */

#ifndef TABBY_STREAM_INTERNAL_H_
#define TABBY_STREAM_INTERNAL_H_

#include "../decode/decode-internal.h"

struct tabby_stream {
	struct tabby_dec_reader r;
	struct tabby_dec_ctx ctx_blk;  /* r's context, asking for both outputs */
	struct tabby_dec_out blk;      /* the last block decoded */
	uint32_t blk_pos;              /* the next frame of it to hand out */
	uint64_t pos;                  /* the stream frame that is */
	int loop_mode;                 /* TABBY_STREAM_LOOP_* */
	int have_points;
	uint64_t points_start, points_end;
	uint32_t seeks_from_start;     /* for the tests */

	/* ring sources (ring.c) */
	tabby_pcm_ring *pcm;           /* the stream reads only this, with no reader */
	tabby_byte_ring *bring;        /* the reader's source reads only this */
	int underrun;                  /* the last read stopped for want of data */
	int ring_seek;                 /* RING_SEEK_*: a seek on a byte ring under way */
	uint64_t seek_target;
	int ring_error;                /* the reader starved part way through a decode */
};

/* The consumer's half of the rings, for stream.c */
void tabby_pcm_ring_info(const tabby_pcm_ring *r, int *format, int *channels, uint32_t *rate);
/* 1 if no stream had the ring yet, and now this one has */
int tabby_pcm_ring_claim(tabby_pcm_ring *r);
/* Up to `frames` frames into s16 or f32; *end is 1 when the ring is
 * finished and this read took the last of it */
uint32_t tabby_pcm_ring_read(tabby_pcm_ring *r, int16_t *s16, float *f32, uint32_t frames, int rounding,
	int *end);

/* Claims the ring for a file of `size` bytes, fills in io with the
 * functions that read the ring, and asks the producer for the bytes from
 * `start` on; 0 if a stream has it already */
int tabby_byte_ring_claim(tabby_byte_ring *r, uint64_t size, uint32_t fpk, uint64_t start, struct tabby_dec_io *io);
/* 1 if the ring holds the file's bytes [at, at + bytes) where the reader
 * will find them next (bytes is cut to the end of the file and to half the
 * ring). If it can't without starting over at `at`, asks the producer to. */
int tabby_byte_ring_covers(tabby_byte_ring *r, uint64_t at, uint64_t bytes);
void tabby_byte_ring_set_loop(tabby_byte_ring *r, int loop);
void tabby_byte_ring_set_ahead(tabby_byte_ring *r, uint32_t frames);
uint32_t tabby_byte_ring_capacity(const tabby_byte_ring *r);

/* tabby_stream_open_io() with the io window starting at `window` bytes
 * rather than TABBY_DEC_SRC_WINDOW; the tests use small ones */
int tabby_stream_open_io_window(tabby_stream **out, const struct tabby_stream_io *io, uint64_t size,
	const struct tabby_decode_options *opt, size_t window);

/* The loop in force: 0 for none, otherwise 1 with its start and its end
 * (UINT64_MAX for the end of the data) */
int tabby_stream_loop_info(const struct tabby_stream *s, uint64_t *start, uint64_t *end);

#endif /* TABBY_STREAM_INTERNAL_H_ */
