/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Where the readers get their bytes. A memory source hands out pointers
 * into the caller's data. An io source keeps a window of the file in a
 * buffer from the caller's allocator: a request inside the window is
 * served from it, anything else moves the window there (keeping the part
 * it already has) and reads ahead as far as the buffer goes. The window
 * grows only for a request bigger than it is. */

#include <string.h>

#include "decode-internal.h"

void tabby_dec_src_memory(struct tabby_dec_src *s, const struct tabby_dec_ctx *c, const uint8_t *d, size_t n)
{
	memset(s, 0, sizeof(*s));
	s->c = c;
	s->mem = d;
	s->size = n;
}

int tabby_dec_src_io(struct tabby_dec_src *s, const struct tabby_dec_ctx *c, const struct tabby_dec_io *io,
	uint64_t size, size_t window)
{
	memset(s, 0, sizeof(*s));
	s->c = c;
	s->io = *io;
	s->size = size;
	s->io_pos = UINT64_MAX;
	s->cap = window;
	s->buf = tabby_dec_alloc(c, s->cap);
	if (!s->buf) {
		s->cap = 0;
		return TABBY_DECODE_ERR_NOMEM;
	}
	return TABBY_DECODE_OK;
}

void tabby_dec_src_release(struct tabby_dec_src *s)
{
	if (s->buf)
		tabby_dec_free(s->c, s->buf, s->cap);
	s->buf = NULL;
	s->cap = 0;
	s->win_len = 0;
}

void tabby_dec_src_forget(struct tabby_dec_src *s)
{
	s->win_off = 0;
	s->win_len = 0;
	s->io_pos = UINT64_MAX;
}

void tabby_dec_src_skip(struct tabby_dec_src *s, uint64_t skip)
{
	if (skip > s->size)
		skip = s->size;
	s->size -= skip;
	if (s->mem) {
		s->mem += skip;
		return;
	}
	s->base += skip;
	tabby_dec_src_forget(s);
}

/* Makes the buffer at least `want` bytes, keeping the window's contents */
static int src_grow(struct tabby_dec_src *s, size_t want)
{
	size_t cap = s->cap;
	uint8_t *buf;

	while (cap < want)
		cap *= 2;
	if (cap > TABBY_DEC_SRC_MAX_WINDOW)
		cap = TABBY_DEC_SRC_MAX_WINDOW;
	if (cap <= s->cap)
		return 0;
	buf = tabby_dec_alloc(s->c, cap);
	if (!buf)
		return 0;
	if (s->win_len)
		memcpy(buf, s->buf, s->win_len);
	tabby_dec_free(s->c, s->buf, s->cap);
	s->buf = buf;
	s->cap = cap;
	return 1;
}

/* The data ends at `end` after all */
static void src_cut(struct tabby_dec_src *s, uint64_t end)
{
	if (end < s->size) {
		s->size = end;
		s->short_read = 1;
	}
}

const uint8_t *tabby_dec_src_get(struct tabby_dec_src *s, uint64_t off, size_t want, size_t *got)
{
	uint64_t fill;
	size_t keep;

	*got = 0;
	if (off >= s->size)
		return NULL;
	if (want > s->size - off)
		want = (size_t)(s->size - off);

	if (s->mem) {
		*got = want;
		return s->mem + off;
	}

	/* already there */
	if (off >= s->win_off && off - s->win_off <= s->win_len && want <= s->win_len - (size_t)(off - s->win_off)) {
		*got = want;
		return s->buf + (off - s->win_off);
	}

	if (want > s->cap && !src_grow(s, want)) {
		s->nomem = 1;
		want = s->cap;
	}

	/* move the window to off, keeping what it already has from there on */
	if (off >= s->win_off && off - s->win_off < s->win_len) {
		keep = s->win_len - (size_t)(off - s->win_off);
		memmove(s->buf, s->buf + (off - s->win_off), keep);
	} else {
		keep = 0;
	}
	s->win_off = off;
	s->win_len = keep;

	/* read ahead to fill the buffer, or to the end of the data */
	fill = s->size - off;
	if (fill > s->cap)
		fill = s->cap;
	while (s->win_len < fill) {
		const uint64_t at = off + s->win_len;
		size_t n;

		if (s->io_pos != at) {
			if (!s->io.seek || s->io.seek(s->io.user, at + s->base) != 0) {
				s->io_pos = UINT64_MAX;
				if (!s->nonblocking)
					src_cut(s, at);
				break;
			}
			s->io_pos = at;
		}
		n = s->io.read(s->io.user, s->buf + s->win_len, (size_t)fill - s->win_len);
		if (n > (size_t)fill - s->win_len)
			n = 0; /* a read that claims more than it was asked for counts as failing */
		if (!n) {
			if (s->nonblocking)
				break; /* the rest isn't in the ring yet */
			s->io_pos = UINT64_MAX;
			src_cut(s, at);
			break;
		}
		s->win_len += n;
		s->io_pos += n;
	}

	*got = want < s->win_len ? want : s->win_len;
	if (*got < want)
		s->starved |= s->nonblocking;
	return *got ? s->buf : NULL;
}
