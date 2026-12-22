/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The byte reader every importer reads through (SPEC-song section 4).
 * Much of what a damaged file loads as comes from these rules: a short read
 * zero-fills and sets a sticky end flag, only a successful seek clears it,
 * and a failed seek changes nothing. */

#include <string.h>

#include "song-internal.h"

void tabby_rd_init(struct tabby_rd *r, const void *data, size_t len)
{
	r->d = (const uint8_t *)data;
	r->len = len;
	r->pos = 0;
	r->end = 0;
	r->wall = 0;
}

int tabby_rd_seek(struct tabby_rd *r, int64_t t)
{
	if (t < 0 || (uint64_t)t > r->len)
		return -1;
	r->pos = (uint64_t)t;
	r->end = 0;
	return 0;
}

int tabby_rd_seek_rel(struct tabby_rd *r, int64_t offset)
{
	return tabby_rd_seek(r, (int64_t)r->pos + offset);
}

int tabby_rd_seek_end(struct tabby_rd *r, int64_t offset)
{
	return tabby_rd_seek(r, (int64_t)r->len + offset);
}

/* How many of n bytes a read at the current position would take, ignoring
 * the end flag. A wall only limits a read that starts at or before it,
 * because the reference compares the distance to it as an unsigned
 * number. */
static uint64_t rd_count(const struct tabby_rd *r, uint64_t n)
{
	uint64_t c = r->len - r->pos;

	if (c > n)
		c = n;
	if (r->wall != 0 && r->pos <= r->wall && c > r->wall - r->pos)
		c = r->wall - r->pos;
	return c;
}

size_t tabby_rd_read(struct tabby_rd *r, void *buf, size_t n)
{
	uint64_t c = 0;

	if (!r->end)
		c = rd_count(r, n);
	if (c)
		memcpy(buf, r->d + r->pos, (size_t)c);
	if (c < n)
		memset((uint8_t *)buf + c, 0, n - (size_t)c);
	r->pos += c;
	if (c < n)
		r->end = 1;
	return (size_t)c;
}

int tabby_rd_byte(struct tabby_rd *r)
{
	uint8_t b;

	if (tabby_rd_read(r, &b, 1) != 1)
		return -1;
	return b;
}

size_t tabby_rd_peek(struct tabby_rd *r, void *buf, size_t n)
{
	uint64_t c = 0;

	if (!r->end)
		c = rd_count(r, n);
	if (c)
		memcpy(buf, r->d + r->pos, (size_t)c);
	if (c < n)
		memset((uint8_t *)buf + c, 0, n - (size_t)c);
	r->end = 0;
	return (size_t)c;
}

int tabby_rd_avail(const struct tabby_rd *r, uint64_t n)
{
	return n <= r->len - r->pos;
}

void tabby_rd_set_limit(struct tabby_rd *r, int64_t n)
{
	r->wall = (uint64_t)((int64_t)r->pos + n);
}

void tabby_rd_clear_limit(struct tabby_rd *r)
{
	r->wall = 0;
}

void tabby_rd_clear_limit_seek(struct tabby_rd *r)
{
	if (r->wall != 0)
		tabby_rd_seek(r, (int64_t)r->wall);
	r->wall = 0;
}

uint32_t tabby_rd_u16le(struct tabby_rd *r)
{
	uint8_t b[2];

	tabby_rd_read(r, b, 2);
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8);
}

uint32_t tabby_rd_u32le(struct tabby_rd *r)
{
	uint8_t b[4];

	tabby_rd_read(r, b, 4);
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

void tabby_rd_skip(struct tabby_rd *rd, uint64_t n)
{
	uint8_t buf[256];

	do {
		size_t k = n > sizeof(buf) ? sizeof(buf) : (size_t)n;

		tabby_rd_read(rd, buf, k);
		n -= k;
	} while (n > 0 && !rd->end);
}
