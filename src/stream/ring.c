/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* PCM and byte rings (include/tabby/stream.h, docs/stream-api.md).
 *
 * Both are a power-of-two buffer with two wrapping 32-bit counters: wr,
 * the units written, stored only by the producer, and rd, the units read,
 * stored only by the consumer. Each side stores its own counter with
 * release after touching the buffer and loads the other's with acquire
 * before (src/tabby-atomic.h), so the bytes between rd and wr are always
 * whole when the consumer sees them and free when the producer does.
 *
 * A byte ring also carries requests from the consumer: it writes the file
 * offset it wants into req_off and then bumps req_seq. The producer, on
 * its next call, starts writing at that offset, records in ack_mark how
 * far its counter had got, and sets ack_seq to req_seq. The consumer then
 * drops everything before ack_mark. Until the ack, the consumer treats the
 * ring as empty and posts no other request, so req_off and ack_mark are
 * each written by one side while the other isn't reading them. Since the
 * consumer reads nothing between its request and the ack, the producer
 * counts the ring as emptied down to ack_mark at once, without waiting for
 * the consumer to move rd there. */

#include <string.h>

#include "tabby/stream.h"

#include "../tabby-atomic.h"
#include "stream-internal.h"

struct tabby_pcm_ring {
	struct tabby_decode_allocator a;
	uint8_t *buf;
	uint32_t frames, mask;     /* capacity in frames, a power of two */
	uint32_t fb;               /* bytes per frame */
	int format, channels;
	uint32_t rate;
	tabby_atomic_u32 wr, rd;   /* frames */
	tabby_atomic_u32 finished;
	int attached;              /* consumer side */
};

struct tabby_byte_ring {
	struct tabby_decode_allocator a;
	uint8_t *buf;
	uint32_t cap, mask;
	tabby_atomic_u32 wr, rd;   /* bytes */
	tabby_atomic_u32 req_seq, ack_seq;
	tabby_atomic_u32 loop;     /* the stream loops: the file's start follows its end */
	tabby_atomic_u32 ahead;    /* frames the stream has decoded and not handed out */
	tabby_atomic_u32 fpk;      /* frames per 1024 bytes of the file, 0 if not known */

	/* written before req_seq is bumped, the first time and after */
	uint64_t size;
	uint64_t req_off;
	/* written by the producer before ack_seq */
	uint32_t ack_mark;

	/* the producer's own */
	uint64_t wr_off;           /* the file offset of the next byte it writes */
	uint32_t seen_req;
	int fresh;                 /* acked, and the consumer's rd isn't at ack_mark yet */

	/* the consumer's own */
	uint64_t rd_off;           /* the file offset of the byte at rd */
	uint32_t my_req;
	int waiting;               /* a request isn't acked yet */
	int has_next;              /* and another is wanted after it, at next_off */
	uint64_t next_off;
	int attached;
};

/* ------------------------------------------------------------------------ */
/* PCM rings */

int tabby_pcm_ring_create(tabby_pcm_ring **out, int format, int channels, uint32_t rate, uint32_t frames,
	const struct tabby_decode_allocator *allocator)
{
	struct tabby_decode_allocator a;
	tabby_pcm_ring *r;
	uint32_t n = 1;

	if (out)
		*out = NULL;
	if (!out || (format != TABBY_PCM_S16 && format != TABBY_PCM_F32) || channels < 1 || channels > 8
	    || rate < 100 || rate > 200000 || !frames || frames > (1u << 24)
	    || (allocator && (!allocator->alloc || !allocator->free)))
		return TABBY_DECODE_ERR_ARGUMENT;
	while (n < frames)
		n *= 2;
	a = allocator ? *allocator : *tabby_dec_libc_allocator();
	r = a.alloc(a.user, sizeof(*r));
	if (!r)
		return TABBY_DECODE_ERR_NOMEM;
	memset(r, 0, sizeof(*r));
	r->a = a;
	r->frames = n;
	r->mask = n - 1;
	r->format = format;
	r->channels = channels;
	r->rate = rate;
	r->fb = (uint32_t)channels * (format == TABBY_PCM_S16 ? 2u : 4u);
	r->buf = a.alloc(a.user, (size_t)n * r->fb);
	if (!r->buf) {
		a.free(a.user, r, sizeof(*r));
		return TABBY_DECODE_ERR_NOMEM;
	}
	*out = r;
	return TABBY_DECODE_OK;
}

void tabby_pcm_ring_destroy(tabby_pcm_ring *r)
{
	struct tabby_decode_allocator a;

	if (!r)
		return;
	a = r->a;
	a.free(a.user, r->buf, (size_t)r->frames * r->fb);
	a.free(a.user, r, sizeof(*r));
}

uint32_t tabby_pcm_ring_space(const tabby_pcm_ring *r)
{
	tabby_pcm_ring *w = (tabby_pcm_ring *)r;

	if (!r)
		return 0;
	return r->frames - (tabby_load_relaxed(&w->wr) - tabby_load_acquire(&w->rd));
}

uint32_t tabby_pcm_ring_write(tabby_pcm_ring *r, const void *pcm, uint32_t frames)
{
	uint32_t wr, n, at, first;

	if (!r || (!pcm && frames) || tabby_load_relaxed(&r->finished))
		return 0;
	wr = tabby_load_relaxed(&r->wr);
	n = r->frames - (wr - tabby_load_acquire(&r->rd));
	if (n > frames)
		n = frames;
	at = wr & r->mask;
	first = r->frames - at < n ? r->frames - at : n;
	memcpy(r->buf + (size_t)at * r->fb, pcm, (size_t)first * r->fb);
	memcpy(r->buf, (const uint8_t *)pcm + (size_t)first * r->fb, (size_t)(n - first) * r->fb);
	tabby_store_release(&r->wr, wr + n);
	return n;
}

void tabby_pcm_ring_finish(tabby_pcm_ring *r)
{
	if (r)
		tabby_store_release(&r->finished, 1);
}

uint32_t tabby_pcm_ring_frames_until_underrun(const tabby_pcm_ring *r)
{
	tabby_pcm_ring *w = (tabby_pcm_ring *)r;
	uint32_t rd;

	if (!r)
		return 0;
	rd = tabby_load_acquire(&w->rd);
	return tabby_load_acquire(&w->wr) - rd;
}

void tabby_pcm_ring_info(const tabby_pcm_ring *r, int *format, int *channels, uint32_t *rate)
{
	*format = r->format;
	*channels = r->channels;
	*rate = r->rate;
}

int tabby_pcm_ring_claim(tabby_pcm_ring *r)
{
	if (r->attached)
		return 0;
	r->attached = 1;
	return 1;
}

uint32_t tabby_pcm_ring_read(tabby_pcm_ring *r, int16_t *s16, float *f32, uint32_t frames, int rounding,
	int *end)
{
	/* finished first: a producer stores it after its last write */
	const uint32_t fin = tabby_load_acquire(&r->finished);
	const uint32_t rd = tabby_load_relaxed(&r->rd);
	const uint32_t avail = tabby_load_acquire(&r->wr) - rd;
	const uint32_t ch = (uint32_t)r->channels;
	uint32_t n = avail < frames ? avail : frames, k;

	for (k = 0; k < n; k++) {
		const uint8_t *p = r->buf + (size_t)((rd + k) & r->mask) * r->fb;
		uint32_t c;

		if (r->format == TABBY_PCM_S16) {
			const int16_t *x = (const int16_t *)(const void *)p;

			if (s16)
				memcpy(s16 + (size_t)k * ch, x, (size_t)ch * sizeof(int16_t));
			else
				for (c = 0; c < ch; c++)
					f32[(size_t)k * ch + c] = (float)x[c] / 32768.0f;
		} else {
			const float *x = (const float *)(const void *)p;

			if (f32)
				memcpy(f32 + (size_t)k * ch, x, (size_t)ch * sizeof(float));
			else
				for (c = 0; c < ch; c++)
					s16[(size_t)k * ch + c] = tabby_dec_float_to_s16(x[c], rounding);
		}
	}
	tabby_store_release(&r->rd, rd + n);
	*end = (n == avail && fin);
	return n;
}

/* ------------------------------------------------------------------------ */
/* Byte rings: the producer */

int tabby_byte_ring_create(tabby_byte_ring **out, uint32_t bytes, const struct tabby_decode_allocator *allocator)
{
	struct tabby_decode_allocator a;
	tabby_byte_ring *r;
	uint32_t n = TABBY_BYTE_RING_MIN;

	if (out)
		*out = NULL;
	if (!out || bytes > (1u << 30) || (allocator && (!allocator->alloc || !allocator->free)))
		return TABBY_DECODE_ERR_ARGUMENT;
	while (n < bytes)
		n *= 2;
	a = allocator ? *allocator : *tabby_dec_libc_allocator();
	r = a.alloc(a.user, sizeof(*r));
	if (!r)
		return TABBY_DECODE_ERR_NOMEM;
	memset(r, 0, sizeof(*r));
	r->a = a;
	r->cap = n;
	r->mask = n - 1;
	r->buf = a.alloc(a.user, n);
	if (!r->buf) {
		a.free(a.user, r, sizeof(*r));
		return TABBY_DECODE_ERR_NOMEM;
	}
	*out = r;
	return TABBY_DECODE_OK;
}

void tabby_byte_ring_destroy(tabby_byte_ring *r)
{
	struct tabby_decode_allocator a;

	if (!r)
		return;
	a = r->a;
	a.free(a.user, r->buf, r->cap);
	a.free(a.user, r, sizeof(*r));
}

/* Takes up a request the consumer has posted, and wraps to the file's
 * start at its end when the stream loops. 0 before any request, which is
 * before a stream is attached. */
static int producer_sync(tabby_byte_ring *r)
{
	const uint32_t req = tabby_load_acquire(&r->req_seq);

	if (req != r->seen_req) {
		r->wr_off = r->req_off;
		r->ack_mark = tabby_load_relaxed(&r->wr);
		r->fresh = 1;
		r->seen_req = req;
		tabby_store_release(&r->ack_seq, req);
	}
	if (!r->seen_req)
		return 0;
	if (r->wr_off >= r->size && tabby_load_acquire(&r->loop))
		r->wr_off = 0;
	return 1;
}

static uint32_t producer_room(tabby_byte_ring *r)
{
	const uint32_t wr = tabby_load_relaxed(&r->wr), rd = tabby_load_acquire(&r->rd);
	uint64_t n;

	/* rd is at or past ack_mark once the consumer has taken up the ack;
	 * until then the bytes before ack_mark are as good as read */
	if (r->fresh && rd - r->ack_mark <= r->cap)
		r->fresh = 0;
	n = r->cap - (r->fresh ? wr - r->ack_mark : wr - rd);

	if (r->wr_off >= r->size)
		return 0;
	if (n > r->size - r->wr_off)
		n = r->size - r->wr_off;
	return (uint32_t)n;
}

uint32_t tabby_byte_ring_wanted(tabby_byte_ring *r, uint64_t *offset)
{
	if (offset)
		*offset = 0;
	if (!r || !offset || !producer_sync(r))
		return 0;
	*offset = r->wr_off;
	return producer_room(r);
}

uint32_t tabby_byte_ring_write(tabby_byte_ring *r, uint64_t offset, const void *data, uint32_t bytes)
{
	uint32_t wr, n, at, first;

	if (!r || (!data && bytes) || !producer_sync(r) || offset != r->wr_off)
		return 0;
	n = producer_room(r);
	if (n > bytes)
		n = bytes;
	wr = tabby_load_relaxed(&r->wr);
	at = wr & r->mask;
	first = r->cap - at < n ? r->cap - at : n;
	memcpy(r->buf + at, data, first);
	memcpy(r->buf, (const uint8_t *)data + first, n - first);
	r->wr_off += n;
	tabby_store_release(&r->wr, wr + n);
	return n;
}

uint32_t tabby_byte_ring_frames_until_underrun(const tabby_byte_ring *r)
{
	tabby_byte_ring *w = (tabby_byte_ring *)r;
	uint64_t f;
	uint32_t rd;

	if (!r)
		return 0;
	rd = tabby_load_acquire(&w->rd);
	f = tabby_load_relaxed(&w->ahead)
		+ (((uint64_t)(tabby_load_acquire(&w->wr) - rd) * tabby_load_relaxed(&w->fpk)) >> 10);
	return f > UINT32_MAX ? UINT32_MAX : (uint32_t)f;
}

/* ------------------------------------------------------------------------ */
/* Byte rings: the consumer, which is the stream's source io */

static void consumer_request(tabby_byte_ring *r, uint64_t off)
{
	if (r->waiting) {
		if (off != r->req_off) {
			r->has_next = 1;
			r->next_off = off;
		}
		return;
	}
	r->req_off = off;
	r->my_req++;
	r->waiting = 1;
	r->has_next = 0;
	tabby_store_release(&r->req_seq, r->my_req);
}

/* Takes up the producer's ack, if it has come */
static void consumer_sync(tabby_byte_ring *r)
{
	if (!r->waiting || tabby_load_acquire(&r->ack_seq) != r->my_req)
		return;
	r->waiting = 0;
	r->rd_off = r->req_off;
	tabby_store_release(&r->rd, r->ack_mark);
	if (r->has_next)
		consumer_request(r, r->next_off);
}

static uint32_t consumer_avail(tabby_byte_ring *r)
{
	if (r->waiting)
		return 0;
	return tabby_load_acquire(&r->wr) - tabby_load_relaxed(&r->rd);
}

static void consumer_drop(tabby_byte_ring *r, uint32_t n)
{
	tabby_store_release(&r->rd, tabby_load_relaxed(&r->rd) + n);
}

/* How many ring bytes come before file offset `at`, if the ring will have
 * it next; -1 if it won't without a request */
static int64_t consumer_distance(tabby_byte_ring *r, uint64_t at)
{
	if (r->waiting)
		return at == r->req_off ? 0 : -1;
	if (at >= r->rd_off && at <= r->size)
		return (int64_t)(at - r->rd_off);
	if (at < r->rd_off && r->rd_off <= r->size && tabby_load_relaxed(&r->loop))
		return (int64_t)(r->size - r->rd_off + at);
	return -1;
}

static int consumer_seek(void *user, uint64_t at)
{
	tabby_byte_ring *r = user;
	int64_t d;

	consumer_sync(r);
	d = consumer_distance(r, at);
	if (d < 0 || (!r->waiting && (uint64_t)d > consumer_avail(r))) {
		consumer_request(r, at);
		return r->waiting && at == r->req_off ? 0 : -1;
	}
	if (r->waiting)
		return 0;
	consumer_drop(r, (uint32_t)d);
	r->rd_off = at;
	return 0;
}

static size_t consumer_read(void *user, void *buf, size_t size)
{
	tabby_byte_ring *r = user;
	uint32_t avail, n, rd, at, first;

	consumer_sync(r);
	avail = consumer_avail(r);
	if (r->rd_off >= r->size)
		return 0;
	n = avail < size ? avail : (uint32_t)size;
	if (n > r->size - r->rd_off)
		n = (uint32_t)(r->size - r->rd_off);
	rd = tabby_load_relaxed(&r->rd);
	at = rd & r->mask;
	first = r->cap - at < n ? r->cap - at : n;
	memcpy(buf, r->buf + at, first);
	memcpy((uint8_t *)buf + first, r->buf, n - first);
	tabby_store_release(&r->rd, rd + n);
	r->rd_off += n;
	return n;
}

int tabby_byte_ring_claim(tabby_byte_ring *r, uint64_t size, uint32_t fpk, uint64_t start, struct tabby_dec_io *io)
{
	if (r->attached)
		return 0;
	r->attached = 1;
	r->size = size;
	tabby_store_relaxed(&r->fpk, fpk);
	io->read = consumer_read;
	io->seek = consumer_seek;
	io->user = r;
	/* the first request is what tells the producer a stream is there */
	consumer_request(r, start);
	return 1;
}

int tabby_byte_ring_covers(tabby_byte_ring *r, uint64_t at, uint64_t bytes)
{
	int64_t d;

	consumer_sync(r);
	if (at + bytes > r->size)
		bytes = at < r->size ? r->size - at : 0;
	if (bytes > r->cap / 2)
		bytes = r->cap / 2;
	d = consumer_distance(r, at);
	if (d < 0 || (uint64_t)d + bytes > r->cap) {
		/* not without starting over there */
		consumer_request(r, at);
		return 0;
	}
	return !r->waiting && (uint64_t)d + bytes <= consumer_avail(r);
}

void tabby_byte_ring_set_loop(tabby_byte_ring *r, int loop)
{
	tabby_store_release(&r->loop, loop ? 1u : 0u);
}

void tabby_byte_ring_set_ahead(tabby_byte_ring *r, uint32_t frames)
{
	tabby_store_relaxed(&r->ahead, frames);
}

uint32_t tabby_byte_ring_capacity(const tabby_byte_ring *r)
{
	return r->cap;
}
