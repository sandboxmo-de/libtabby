/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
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
};

/* tabby_stream_open_io() with the io window starting at `window` bytes
 * rather than TABBY_DEC_SRC_WINDOW; the tests use small ones */
int tabby_stream_open_io_window(tabby_stream **out, const struct tabby_stream_io *io, uint64_t size,
	const struct tabby_decode_options *opt, size_t window);

/* The loop in force: 0 for none, otherwise 1 with its start and its end
 * (UINT64_MAX for the end of the data) */
int tabby_stream_loop_info(const struct tabby_stream *s, uint64_t *start, uint64_t *end);

#endif /* TABBY_STREAM_INTERNAL_H_ */
