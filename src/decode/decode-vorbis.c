/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Ogg Vorbis reader for tabby_decode, using the bundled stb_vorbis. */

/* The audio comes from stb_vorbis (src/bundled/stb_vorbis, MIT or public
 * domain), built here into this object with its own names, through its
 * push API with fused multiply-adds off. The float samples become 16-bit by
 * the rule in the options: clamp to [-1, 1] then round half away from zero,
 * as libopenmpt does, or round half to even and saturate, as BASS does.
 *
 * stb_vorbis works out of one buffer we give it. How much it needs depends
 * on the stream's codebooks, and it reports VORBIS_outofmem when it opens
 * the stream if the buffer is too small, so the buffer starts at 128 KB and
 * doubles, up to 64 MB, until the stream opens. Opening also checks there's
 * room for decoding, so a stream that opens doesn't run out later. Its own
 * malloc() is never used with a buffer; it's pointed at a function that
 * returns NULL so this object doesn't refer to the libc heap at all.
 *
 * stb_vorbis has one global, its CRC table, which every open fills with the
 * same 256 values. Two threads opening streams at once write identical
 * data, which a thread sanitizer reports but which can't give a wrong
 * value.
 *
 * The probe reads the Ogg page headers (RFC 3533) and the Vorbis
 * identification header (Vorbis I specification, section 4.2.2) itself:
 * channels and rate from the first packet, the length from the granule
 * position of the stream's last page. */

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "decode-internal.h"

static void *tabby_dec_vorbis_no_heap(size_t size)
{
	(void)size;
	return NULL;
}

static void tabby_dec_vorbis_no_free(void *p)
{
	(void)p;
}

#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
# pragma GCC optimize("fp-contract=off")
#endif

#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_STDIO

#define malloc(size) tabby_dec_vorbis_no_heap(size)
#define free(p) tabby_dec_vorbis_no_free(p)

#define stb_vorbis_close tabby_decode_stb_vorbis_close
#define stb_vorbis_decode_frame_pushdata tabby_decode_stb_vorbis_decode_frame_pushdata
#define stb_vorbis_flush_pushdata tabby_decode_stb_vorbis_flush_pushdata
#define stb_vorbis_get_comment tabby_decode_stb_vorbis_get_comment
#define stb_vorbis_get_error tabby_decode_stb_vorbis_get_error
#define stb_vorbis_get_file_offset tabby_decode_stb_vorbis_get_file_offset
#define stb_vorbis_get_info tabby_decode_stb_vorbis_get_info
#define stb_vorbis_get_sample_offset tabby_decode_stb_vorbis_get_sample_offset
#define stb_vorbis_open_pushdata tabby_decode_stb_vorbis_open_pushdata

#include "../bundled/stb_vorbis/stb_vorbis.c"

#undef malloc
#undef free

#define TDV_START_BUFFER (128 * 1024)
#define TDV_MAX_BUFFER (64 * 1024 * 1024)

/* ------------------------------------------------------------------------ */
/* Ogg pages and the identification header */

struct tdv_scan {
	int channels;
	uint32_t rate;
	uint32_t serial;
	uint64_t last_granule;
	int have_granule;
	size_t comment_len;   /* length of the comment header packet */
};

/* One byte of the data, or -1 past its end */
static int tdv_byte(struct tabby_dec_src *src, uint64_t at)
{
	size_t got;
	const uint8_t *p = tabby_dec_src_get(src, at, 1, &got);

	return got ? p[0] : -1;
}

/* Reads the bytes of one logical stream's packets in order, across pages */
struct tdv_packets {
	struct tabby_dec_src *src;
	uint32_t serial;
	uint64_t page;        /* start of the current page */
	int nseg, seg;        /* segments on it, and the next one to start */
	uint64_t data;        /* where the next segment's data starts */
	uint32_t left;        /* bytes left in the current segment */
	int last;             /* the current segment ends a packet */
};

/* The page at `at`: whether it's a whole page header, and its header
 * bytes (27 plus the segment table) */
static const uint8_t *tdv_page_at(struct tabby_dec_src *src, uint64_t at, size_t *hdr_len)
{
	size_t got;
	const uint8_t *p = tabby_dec_src_get(src, at, 27 + 255, &got);

	if (got < 27 || memcmp(p, "OggS", 4) || p[4] != 0 || 27 + (size_t)p[26] > got)
		return NULL;
	*hdr_len = 27 + (size_t)p[26];
	return p;
}

/* Moves to the next segment, on a later page of the stream if need be.
 * Returns 0 at the end of the data or on a broken page. */
static int tdv_next_segment(struct tdv_packets *k)
{
	while (k->seg >= k->nseg) {
		const uint64_t next = k->data; /* the data of the last segment ends the page */
		const uint8_t *p;
		size_t hdr;

		p = tdv_page_at(k->src, next, &hdr);
		if (!p)
			return 0;
		k->page = next;
		k->nseg = p[26];
		k->seg = 0;
		k->data = next + hdr;
		if (tabby_dec_le32(p + 14) != k->serial) {
			/* another stream's page: step over it */
			uint64_t i, len = 0;
			for (i = 0; i < (uint64_t)k->nseg; i++)
				len += p[27 + i];
			if (len > k->src->size - k->data)
				return 0;
			k->data += len;
			k->seg = k->nseg;
		}
	}
	k->left = (uint32_t)tdv_byte(k->src, k->page + 27 + (uint64_t)k->seg);
	k->last = k->left < 255;
	k->seg++;
	if (k->left > k->src->size - k->data)
		return 0;
	return 1;
}

/* The next byte of the current packet, or -1 at its end (or the data's) */
static int tdv_packet_byte(struct tdv_packets *k)
{
	while (!k->left) {
		if (k->last || !tdv_next_segment(k))
			return -1;
	}
	k->left--;
	return tdv_byte(k->src, k->data++);
}

/* Starts the next packet; 0 if there isn't one */
static int tdv_packet_start(struct tdv_packets *k)
{
	while (tdv_packet_byte(k) >= 0)
		;
	if (k->left || !k->last)
		return 0; /* the data ended inside the packet */
	k->last = 0;
	return 1;
}

static int tdv_packet_u32(struct tdv_packets *k, uint32_t *v)
{
	int i, b;

	*v = 0;
	for (i = 0; i < 4; i++) {
		if ((b = tdv_packet_byte(k)) < 0)
			return 0;
		*v |= (uint32_t)b << (8 * i);
	}
	return 1;
}

/* Skips len bytes of the packet, a segment's worth at a time */
static int tdv_packet_skip(struct tdv_packets *k, uint32_t len, size_t *used)
{
	while (len) {
		uint32_t n;

		if (!k->left) {
			if (tdv_packet_byte(k) < 0)
				return 0;
			len--;
			(*used)++;
			continue;
		}
		n = k->left < len ? k->left : len;
		k->left -= n;
		k->data += n;
		len -= n;
		*used += n;
	}
	return 1;
}

/* stb_vorbis copies the comment header with the lengths in it and doesn't
 * check them against the packet, so a length past the end makes it write
 * past its buffer. This walks the header first and refuses any length
 * that doesn't fit. */
static int tdv_check_comments(struct tabby_dec_src *src, uint32_t serial, size_t *packet_len)
{
	struct tdv_packets k;
	uint32_t len, count, i;
	size_t used = 0;
	int b;

	memset(&k, 0, sizeof(k));
	k.src = src;
	k.serial = serial;
	k.last = 1;   /* so the first call opens page 0 */
	if (!tdv_next_segment(&k))
		return TABBY_DECODE_ERR_CORRUPT;
	if (!tdv_packet_start(&k)) /* past the identification header */
		return TABBY_DECODE_ERR_CORRUPT;

	for (i = 0; i < 7; i++, used++) {
		b = tdv_packet_byte(&k);
		if (b != "\3vorbis"[i])
			return TABBY_DECODE_ERR_CORRUPT;
	}
	if (!tdv_packet_u32(&k, &len) || !tdv_packet_skip(&k, len, &used))
		return TABBY_DECODE_ERR_CORRUPT;
	if (!tdv_packet_u32(&k, &count) || count > 0x7FFFFFFF)
		return TABBY_DECODE_ERR_CORRUPT;
	used += 8;
	for (i = 0; i < count; i++) {
		if (!tdv_packet_u32(&k, &len) || len > 0x7FFFFFF0u || !tdv_packet_skip(&k, len, &used))
			return TABBY_DECODE_ERR_CORRUPT;
		used += 4;
	}
	*packet_len = used;
	return TABBY_DECODE_OK;
}

/* The granule position of the last page of the stream that has one,
 * searched for backwards from the end */
static void tdv_last_granule(struct tabby_dec_src *src, struct tdv_scan *s)
{
	const uint64_t n = src->size;
	uint64_t hi = n - 27 + 1;

	while (hi > 0) {
		const uint64_t lo = hi > 32768 ? hi - 32768 : 0;
		size_t got;
		const uint8_t *base = tabby_dec_src_get(src, lo, (size_t)(hi - lo) + 26, &got);
		uint64_t pos;

		if (got < (size_t)(hi - lo) + 26)
			return; /* an io that came up short */
		for (pos = hi; pos-- > lo;) {
			const uint8_t *q = base + (pos - lo);
			uint64_t g;

			if (q[0] != 'O' || memcmp(q, "OggS", 4) || q[4] != 0 || tabby_dec_le32(q + 14) != s->serial
			    || 27 + (uint64_t)q[26] > n - pos)
				continue;
			g = ((uint64_t)tabby_dec_le32(q + 10) << 32) | tabby_dec_le32(q + 6);
			if (g == UINT64_MAX)
				continue; /* no packet ends on this page */
			s->last_granule = g;
			s->have_granule = 1;
			return;
		}
		hi = lo;
	}
}

static int tdv_scan(struct tabby_dec_src *src, struct tdv_scan *s)
{
	const uint64_t n = src->size;
	size_t hdr, plen = 0, i, got;
	const uint8_t *d, *p;
	int nseg;

	memset(s, 0, sizeof(*s));
	d = tabby_dec_src_get(src, 0, 27 + 255, &got);
	if (got < 27 || d[4] != 0)
		return TABBY_DECODE_ERR_CORRUPT;
	nseg = d[26];
	hdr = 27 + (size_t)nseg;
	if (hdr > n)
		return TABBY_DECODE_ERR_CORRUPT;
	s->serial = tabby_dec_le32(d + 14);

	/* the first packet: lacing values up to the first one below 255 */
	for (i = 0; i < (size_t)nseg; i++) {
		plen += d[27 + i];
		if (d[27 + i] < 255)
			break;
	}
	if (plen > n - hdr)
		plen = (size_t)(n - hdr);
	p = tabby_dec_src_get(src, hdr, plen < 16 ? plen : 16, &got);
	if (got < (plen < 16 ? plen : 16))
		return TABBY_DECODE_ERR_CORRUPT;

	if (plen < 7 || p[0] != 1 || memcmp(p + 1, "vorbis", 6))
		return TABBY_DECODE_ERR_UNSUPPORTED; /* Opus, FLAC, Speex... in Ogg */
	if (plen < 16)
		return TABBY_DECODE_ERR_CORRUPT;
	if (tabby_dec_le32(p + 7) != 0)
		return TABBY_DECODE_ERR_UNSUPPORTED; /* a later Vorbis version */
	s->channels = p[11];
	s->rate = tabby_dec_le32(p + 12);
	if (!s->channels || !s->rate)
		return TABBY_DECODE_ERR_CORRUPT;
	if (s->channels > STB_VORBIS_MAX_CHANNELS || s->channels > TABBY_DECODE_MAX_CHANNELS)
		return TABBY_DECODE_ERR_UNSUPPORTED;

	{
		int r = tdv_check_comments(src, s->serial, &s->comment_len);
		if (r != TABBY_DECODE_OK)
			return r;
	}

	tdv_last_granule(src, s);
	return TABBY_DECODE_OK;
}

int tabby_dec_vorbis_probe(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	struct tdv_scan s;
	int r = tdv_scan(src, &s);

	if (r != TABBY_DECODE_OK)
		return r;
	if (s.have_granule && s.last_granule > src->c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;
	info->codec = TABBY_DECODE_CODEC_VORBIS;
	info->channels = s.channels;
	info->rate = s.rate;
	info->frames = s.have_granule ? (uint32_t)s.last_granule : 0;
	info->frames_exact = s.have_granule;
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */
/* decoding */

static int tdv_int_len(uint64_t n)
{
	return (n > INT_MAX) ? INT_MAX : (int)n;
}

/* Where the decode loop sends its output: put() gets each block of planar
 * floats and returns TABBY_DECODE_OK to go on, TDV_STOP to stop early, or
 * a negative error. */
#define TDV_STOP 1

struct tdv_sink {
	int (*put)(void *user, float **out, int channels, int n);
	void *user;
};

/* how much of an io source is offered for one packet to start with, and
 * the most; a packet that needs more than that ends the stream */
#define TDV_WANT 8192
#define TDV_MAX_WANT (TABBY_DEC_SRC_MAX_WINDOW / 2)

/* A page whose last finished packet has a known position: the offset of
 * the page and of the end of that packet, and the page's granule
 * position */
struct tdv_page {
	uint64_t offset, pkt_end, granule;
};

#define TDV_ANCHORS 8

struct tdv_state {
	stb_vorbis *v;
	stb_vorbis_alloc alloc;
	size_t buf_size;
	struct tdv_scan s;
	const uint8_t *head;   /* headers kept apart from the audio (MO3), or NULL */
	size_t head_len;
	uint64_t pos;          /* the next byte of the data for stb_vorbis */
	uint64_t audio_start;  /* where the first audio packet starts */
	size_t open_want;      /* what opening needed of an io source */
	size_t want;           /* what to offer of it for the next packet */
	int error;             /* stb_vorbis's error after the last call */

	/* Positions, for seeking (only when `track` is set). out_pos is where
	 * the next sample goes in the output of a decode from the start, once
	 * out_known. At the end of the last packet finished on a page, that
	 * output has (granule - d) samples, with d worked out on the first
	 * such page; granule_ok stays set while that holds. */
	int track;
	uint64_t out_pos;
	int out_known;
	int64_t d;
	int have_d, granule_ok;
	uint64_t next_page;    /* the next page header not looked at yet */
	struct tdv_page anchor[TDV_ANCHORS];
	int anchors;

	/* every page of the stream, made at the first seek */
	struct tdv_page *pages;
	size_t npages, pages_cap;
};

/* Opens stb_vorbis on the headers: from t->head if there is one,
 * otherwise from the start of src. The comment header must already have
 * passed tdv_check_comments(). The buffer starts with room for the
 * comments several times over (if stb_vorbis runs out of memory while it
 * reads them, it frees the half-read list through a NULL pointer) and
 * doubles until the stream opens. With a buffer already there (reopening)
 * it's used as it is. */
static int tdv_open_stb(struct tdv_state *t, struct tabby_dec_src *src)
{
	const struct tabby_dec_ctx *c = src->c;
	int used = 0, error = VORBIS__no_error, size;

	t->v = NULL;
	if (!t->alloc.alloc_buffer) {
		if (t->s.comment_len > TDV_MAX_BUFFER / 4)
			return TABBY_DECODE_ERR_NOMEM;
		size = TDV_START_BUFFER;
		while ((size_t)size < t->s.comment_len * 4 + 65536)
			size *= 2;
	} else {
		size = (int)t->buf_size;
	}

	for (; size <= TDV_MAX_BUFFER; size *= 2) {
		if (!t->alloc.alloc_buffer) {
			t->alloc.alloc_buffer = tabby_dec_alloc(c, (size_t)size);
			t->alloc.alloc_buffer_length_in_bytes = size;
			if (!t->alloc.alloc_buffer)
				return TABBY_DECODE_ERR_NOMEM;
			t->buf_size = (size_t)size;
		}
		for (;;) {
			error = VORBIS__no_error;
			used = 0;
			if (t->head) {
				t->v = stb_vorbis_open_pushdata(t->head, tdv_int_len(t->head_len), &used, &error, &t->alloc);
			} else if (src->mem) {
				t->v = stb_vorbis_open_pushdata(src->mem, tdv_int_len(src->size), &used, &error, &t->alloc);
			} else {
				size_t got;
				const uint8_t *p = tabby_dec_src_get(src, 0, t->open_want, &got);

				t->v = p ? stb_vorbis_open_pushdata(p, tdv_int_len(got), &used, &error, &t->alloc) : NULL;
				/* the headers go on past the window: offer more */
				if (!t->v && error == VORBIS_need_more_data && got == t->open_want
				    && got < src->size && t->open_want < TABBY_DEC_SRC_MAX_WINDOW) {
					t->open_want *= 2;
					continue;
				}
			}
			break;
		}
		if (t->v || error != VORBIS_outofmem)
			break;
		tabby_dec_free(c, t->alloc.alloc_buffer, t->buf_size);
		t->alloc.alloc_buffer = NULL;
	}
	if (!t->v) {
		tabby_dec_free(c, t->alloc.alloc_buffer, t->buf_size);
		t->alloc.alloc_buffer = NULL;
		if (error == VORBIS_outofmem)
			return TABBY_DECODE_ERR_NOMEM;
		if (error == VORBIS_too_many_channels || error == VORBIS_feature_not_supported)
			return TABBY_DECODE_ERR_UNSUPPORTED;
		return TABBY_DECODE_ERR_CORRUPT;
	}

	/* without a separate header, the header pages are at the start */
	t->pos = t->head ? 0 : (uint64_t)used;
	t->audio_start = t->pos;
	t->error = VORBIS__no_error;
	t->want = TDV_WANT;
	t->out_pos = 0;
	t->out_known = 1;
	t->next_page = 0;
	t->anchors = 0;
	return TABBY_DECODE_OK;
}

static void tdv_state_free(struct tdv_state *t, const struct tabby_dec_ctx *c)
{
	if (t->v)
		stb_vorbis_close(t->v);
	t->v = NULL;
	tabby_dec_free(c, t->alloc.alloc_buffer, t->buf_size);
	t->alloc.alloc_buffer = NULL;
	tabby_dec_free(c, t->pages, t->pages_cap * sizeof(*t->pages));
	t->pages = NULL;
}

/* Reads the page header at `at` into pg (pkt_end 0 if no packet ends on
 * it, which also goes for another stream's page) and returns its length,
 * or 0 if there isn't a whole page header there */
static uint64_t tdv_read_page(struct tabby_dec_src *src, uint32_t serial, uint64_t at, struct tdv_page *pg)
{
	size_t hdr, i;
	const uint8_t *p = tdv_page_at(src, at, &hdr);
	uint64_t len = 0, end = 0;

	if (!p)
		return 0;
	for (i = 27; i < hdr; i++) {
		len += p[i];
		if (p[i] < 255)
			end = at + hdr + len;
	}
	pg->offset = at;
	pg->granule = ((uint64_t)tabby_dec_le32(p + 10) << 32) | tabby_dec_le32(p + 6);
	pg->pkt_end = (tabby_dec_le32(p + 14) == serial && pg->granule != UINT64_MAX) ? end : 0;
	return hdr + len;
}

/* After a call that consumed data and gave n samples: follows the pages
 * stb_vorbis has entered and checks the position at the end of each page's
 * last finished packet. */
static void tdv_track(struct tdv_state *t, struct tabby_dec_src *src, int n)
{
	int i, k;

	if (t->out_known && n > 0)
		t->out_pos += (uint64_t)n;

	while (t->next_page < t->pos) {
		struct tdv_page pg;
		uint64_t len = tdv_read_page(src, t->s.serial, t->next_page, &pg);

		if (!len) {
			/* lost the pages: nothing more to check against */
			t->next_page = UINT64_MAX;
			break;
		}
		t->next_page += len;
		if (pg.pkt_end && pg.pkt_end >= t->pos) {
			if (t->anchors == TDV_ANCHORS) {
				memmove(t->anchor, t->anchor + 1, sizeof(t->anchor[0]) * (TDV_ANCHORS - 1));
				t->anchors--;
			}
			t->anchor[t->anchors++] = pg;
		}
	}

	for (i = 0, k = 0; i < t->anchors; i++) {
		const struct tdv_page *a = &t->anchor[i];

		if (a->pkt_end > t->pos) {
			t->anchor[k++] = *a;
			continue;
		}
		if (a->pkt_end < t->pos)
			continue;
		/* The packet that ends this page has been decoded. If stb_vorbis
		 * has decoded one since it was opened or flushed, what comes next
		 * is what a decode from the start gives there. */
		if (!t->v->previous_length)
			continue;
		if (!t->out_known) {
			if (t->have_d) {
				t->out_pos = a->granule - (uint64_t)t->d;
				t->out_known = 1;
			}
		} else if (!t->have_d) {
			t->d = (int64_t)(a->granule - t->out_pos);
			t->have_d = 1;
		} else if (a->granule - (uint64_t)t->d != t->out_pos) {
			t->granule_ok = 0;
		}
	}
	t->anchors = k;
}

/* One call of the push decoder: the whole-file decode and a stream both
 * call this until *done. Sets *done at the end, and *truncated if the
 * stream stopped with an error or a packet cut off. */
static int tdv_step(struct tdv_state *t, struct tabby_dec_src *src, const struct tdv_sink *sink, int *done,
	int *truncated)
{
	const uint64_t left = src->size > t->pos ? src->size - t->pos : 0;
	int channels = 0, got = 0, consumed, error, r = TABBY_DECODE_OK;
	float **out = NULL;
	const uint8_t *p;
	size_t avail;

	if (*done)
		return TABBY_DECODE_OK;
	if (!(t->error == VORBIS__no_error || (t->error == VORBIS_need_more_data && left > 0)))
		goto finish;

	if (src->mem) {
		p = src->mem + t->pos;
		avail = (size_t)tdv_int_len(left);
	} else {
		static const uint8_t none[1] = { 0 };

		p = tabby_dec_src_get(src, t->pos, (size_t)(left < t->want ? left : t->want), &avail);
		if (!p)
			p = none;
	}
	consumed = stb_vorbis_decode_frame_pushdata(t->v, p, (int)avail, &channels, &out, &got);
	error = stb_vorbis_get_error(t->v);

	/* An io window that ends inside the packet: offer more and try again.
	 * With all of the data it would have decoded the packet. */
	if (!src->mem && consumed == 0 && got <= 0 && error == VORBIS_need_more_data && avail < left
	    && t->want < TDV_MAX_WANT) {
		t->want *= 2;
		return TABBY_DECODE_OK;
	}
	if (got > 0)
		t->want = TDV_WANT;

	if (consumed < 0)
		consumed = 0;
	if ((size_t)consumed > avail)
		consumed = (int)avail;
	t->pos += (uint64_t)consumed;
	t->error = error;

	if (t->track && consumed > 0)
		tdv_track(t, src, got);
	if (got > 0)
		r = sink->put(sink->user, out, channels, got);

	/* Nothing used and nothing made: the input doesn't change, so asking
	 * again gets the same answer forever. That's a packet cut off by the
	 * end of the data, or a damaged page stb_vorbis can't get past (it
	 * reports some of those with no error set). */
	if (r == TABBY_DECODE_OK && consumed == 0 && got <= 0) {
		if (error != VORBIS_need_more_data || left > 0)
			*truncated = 1;
		goto finish;
	}
	if (r == TABBY_DECODE_OK)
		return TABBY_DECODE_OK;
	*done = 1;
	return r == TDV_STOP ? TABBY_DECODE_OK : r;

finish:
	if (t->error != VORBIS__no_error && t->error != VORBIS_need_more_data)
		*truncated = 1;
	*done = 1;
	return TABBY_DECODE_OK;
}

/* the sink for tabby_decode(): everything into a tabby_dec_out */
struct tdv_to_out {
	struct tabby_dec_out o;
	int channel_change;
};

static int tdv_out_put(void *user, float **out, int channels, int n)
{
	struct tdv_to_out *t = user;
	int r;

	if (channels != t->o.channels) {
		t->channel_change = 1;
		return TDV_STOP;
	}
	if ((uint64_t)t->o.frames + (uint32_t)n > t->o.c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;
	r = tabby_dec_out_reserve(&t->o, t->o.frames + (uint32_t)n, 0);
	if (r != TABBY_DECODE_OK)
		return r;
	tabby_dec_out_put_planar(&t->o, (float *const *)out, (uint32_t)n, t->o.c->rounding);
	return TABBY_DECODE_OK;
}

int tabby_dec_vorbis_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm)
{
	const struct tabby_dec_ctx *c = src->c;
	struct tdv_state t;
	struct tdv_to_out to;
	struct tdv_sink sink = { tdv_out_put, &to };
	int r, done = 0, truncated = 0;

	memset(&t, 0, sizeof(t));
	r = tdv_scan(src, &t.s);
	if (r != TABBY_DECODE_OK)
		return r;

	memset(&to, 0, sizeof(to));
	tabby_dec_out_init(&to.o, c, t.s.channels);
	t.open_want = TABBY_DEC_SRC_WINDOW;
	r = tdv_open_stb(&t, src);
	if (r != TABBY_DECODE_OK)
		return r;

	{
		const stb_vorbis_info vi = stb_vorbis_get_info(t.v);

		if (vi.channels < 1 || vi.channels > TABBY_DECODE_MAX_CHANNELS)
			r = TABBY_DECODE_ERR_UNSUPPORTED;
		to.o.channels = vi.channels;
		pcm->rate = vi.sample_rate;
	}
	if (r == TABBY_DECODE_OK && t.s.have_granule && t.s.last_granule <= c->max_frames && t.s.last_granule > 0)
		r = tabby_dec_out_reserve(&to.o, (uint32_t)t.s.last_granule, 1);
	while (r == TABBY_DECODE_OK && !done)
		r = tdv_step(&t, src, &sink, &done, &truncated);
	tdv_state_free(&t, c);
	if (r != TABBY_DECODE_OK) {
		tabby_dec_out_release(&to.o);
		pcm->rate = 0;
		return r;
	}

	/* the last page's granule position is the stream's length */
	if (t.s.have_granule && to.o.frames > t.s.last_granule)
		to.o.frames = (uint32_t)t.s.last_granule;

	r = tabby_dec_out_finish(&to.o, pcm);
	if (r != TABBY_DECODE_OK) {
		pcm->rate = 0;
		return r;
	}
	pcm->codec = TABBY_DECODE_CODEC_VORBIS;
	pcm->truncated = truncated || to.channel_change;
	return TABBY_DECODE_OK;
}

/* the module loaders' sink: the caller's put() */
struct tdv_raw_sink {
	int (*put)(void *user, float **out, int channels, int frames);
	void *user;
};

static int tdv_raw_put(void *user, float **out, int channels, int n)
{
	struct tdv_raw_sink *s = user;

	return s->put(s->user, out, channels, n);
}

int tabby_dec_vorbis_decode_raw(const uint8_t *head, size_t head_len, const uint8_t *d, size_t n,
	const struct tabby_dec_ctx *c, int (*put)(void *user, float **out, int channels, int frames), void *user)
{
	struct tabby_dec_src hsrc, src;
	struct tdv_state t;
	struct tdv_raw_sink rs;
	struct tdv_sink sink;
	int r, done = 0, truncated = 0;

	tabby_dec_src_memory(&hsrc, c, head ? head : d, head ? head_len : n);
	if (hsrc.size < 27)
		return TABBY_DECODE_ERR_CORRUPT;
	memset(&t, 0, sizeof(t));
	t.s.serial = tabby_dec_le32(hsrc.mem + 14);
	r = tdv_check_comments(&hsrc, t.s.serial, &t.s.comment_len);
	if (r != TABBY_DECODE_OK)
		return r;

	tabby_dec_src_memory(&src, c, d, n);
	t.head = head;
	t.head_len = head_len;
	r = tdv_open_stb(&t, &src);
	if (r != TABBY_DECODE_OK)
		return r;

	rs.put = put;
	rs.user = user;
	sink.put = tdv_raw_put;
	sink.user = &rs;
	while (r == TABBY_DECODE_OK && !done)
		r = tdv_step(&t, &src, &sink, &done, &truncated);
	tdv_state_free(&t, c);
	return r;
}

/* ------------------------------------------------------------------------ */
/* the stream reader */

/* the sink for a stream: into its block, or nowhere */
struct tdv_to_block {
	struct tabby_dec_reader *r;
	struct tabby_dec_out *o;
};

static int tdv_block_put(void *user, float **out, int channels, int n)
{
	struct tdv_to_block *b = user;

	if (channels != b->r->channels) {
		b->r->truncated = 1;
		return TDV_STOP;
	}
	if (!b->o)
		return TABBY_DECODE_OK;
	if (tabby_dec_out_reserve(b->o, b->o->frames + (uint32_t)n, 0) != TABBY_DECODE_OK)
		return TABBY_DECODE_ERR_NOMEM;
	tabby_dec_out_put_planar(b->o, (float *const *)out, (uint32_t)n, b->r->c.rounding);
	return TABBY_DECODE_OK;
}

static int tdv_decode_op(struct tabby_dec_reader *r, struct tabby_dec_out *o)
{
	struct tdv_to_block b;
	struct tdv_sink sink;

	struct tdv_state *t = r->state;
	int e;

	b.r = r;
	b.o = o;
	sink.put = tdv_block_put;
	sink.user = &b;
	e = tdv_step(t, &r->src, &sink, &r->done, &r->truncated);
	/* a packet bigger than the usual offer is asked for again with more */
	r->lookahead = t->want > TABBY_DEC_LOOKAHEAD ? (uint64_t)t->want : TABBY_DEC_LOOKAHEAD;
	return e;
}

/* Back to the first audio packet, as when the reader opened. stb_vorbis is
 * opened again in the same buffer, so nothing is allocated. */
static int tdv_restart(struct tabby_dec_reader *r)
{
	struct tdv_state *t = r->state;

	if (t->v)
		stb_vorbis_close(t->v);
	t->v = NULL;
	r->done = 0;
	return tdv_open_stb(t, &r->src);
}

/* Lists every page in the data, for seeking */
static int tdv_index(struct tabby_dec_reader *r)
{
	struct tdv_state *t = r->state;
	uint64_t at = 0;

	while (at < r->src.size) {
		struct tdv_page pg;
		const uint64_t len = tdv_read_page(&r->src, t->s.serial, at, &pg);

		if (!len)
			break;
		if (t->npages == t->pages_cap) {
			size_t cap = t->pages_cap ? t->pages_cap * 2 : 64;
			struct tdv_page *p;

			if (cap > SIZE_MAX / sizeof(*p))
				return TABBY_DECODE_ERR_NOMEM;
			p = tabby_dec_alloc(&r->c, cap * sizeof(*p));
			if (!p)
				return TABBY_DECODE_ERR_NOMEM;
			if (t->npages)
				memcpy(p, t->pages, t->npages * sizeof(*p));
			tabby_dec_free(&r->c, t->pages, t->pages_cap * sizeof(*p));
			t->pages = p;
			t->pages_cap = cap;
		}
		t->pages[t->npages++] = pg;
		at += len;
	}
	return TABBY_DECODE_OK;
}

/* Restarts at the page after the one at `offset`: flushes stb_vorbis and
 * gives it that page, which it checks and steps over. Decoding then starts
 * on the next page, where the first whole packet only fills the decoder
 * (and a packet carried over from before is dropped). Returns 0 if the
 * page isn't there. */
static int tdv_restart_after(struct tabby_dec_reader *r, uint64_t offset)
{
	struct tdv_state *t = r->state;

	stb_vorbis_flush_pushdata(t->v);
	(void)stb_vorbis_get_error(t->v);
	t->pos = offset;
	t->error = VORBIS__no_error;
	t->want = TDV_WANT;
	t->out_known = 0;
	t->anchors = 0;
	r->done = 0;
	while (t->v->page_crc_tests >= 0) {
		size_t got;
		int channels = 0, n = 0, consumed;
		float **out = NULL;
		const uint8_t *p = tabby_dec_src_get(&r->src, t->pos, 65536, &got);

		if (!p)
			return 0;
		consumed = stb_vorbis_decode_frame_pushdata(t->v, p, (int)got, &channels, &out, &n);
		(void)stb_vorbis_get_error(t->v);
		if (consumed <= 0)
			return 0;
		t->pos += (uint64_t)consumed;
	}
	t->next_page = t->pos;
	return 1;
}

/* Seeking: restart on the page before page k, the last page whose
 * position is at or before the target, and decode without output until
 * the end of page k's last packet, where the position is known again. The
 * stream layer then decodes on to the target. Page k mustn't be the
 * stream's last page: stb_vorbis cuts that one short by a position that
 * is only right if an earlier page ended on the way. If page k doesn't
 * give the position (its only finished packet was carried over from the
 * page before, say), an earlier page is tried, and after four tries the
 * decode starts from the beginning. */
static int tdv_seek(struct tabby_dec_reader *r, uint64_t target, uint64_t *at)
{
	struct tdv_state *t = r->state;
	size_t k, last = 0;
	int e = TABBY_DECODE_OK, tries = 0;

	/* the reader measured d and listed the pages when it opened */
	*at = 0;
	if (target == 0 || !t->have_d || !t->granule_ok)
		goto from_start;

	/* the stream's last page with a position */
	for (k = t->npages; k-- > 0;) {
		if (t->pages[k].pkt_end) {
			last = k;
			break;
		}
	}

	for (k = last; k-- > 1 && tries < 4;) {
		const struct tdv_page *pg = &t->pages[k];

		/* unsigned, as a damaged position can be anything */
		const int64_t end = (int64_t)(pg->granule - (uint64_t)t->d);

		if (!pg->pkt_end || pg->pkt_end <= t->audio_start || end < 0 || (uint64_t)end > target)
			continue;
		tries++;
		if (!tdv_restart_after(r, t->pages[k - 1].offset))
			break;
		while (e == TABBY_DECODE_OK && !r->done && !t->out_known && t->pos <= pg->pkt_end)
			e = tdv_decode_op(r, NULL);
		if (e != TABBY_DECODE_OK)
			return e;
		if (t->out_known && t->out_pos <= target && !r->done) {
			*at = t->out_pos;
			return TABBY_DECODE_OK;
		}
	}

from_start:
	e = tdv_restart(r);
	*at = 0;
	return e;
}

static void tdv_close(struct tabby_dec_reader *r)
{
	struct tdv_state *t = r->state;

	if (!t)
		return;
	tdv_state_free(t, &r->c);
	tabby_dec_free(&r->c, t, sizeof(*t));
	r->state = NULL;
}

static const struct tabby_dec_ops tdv_ops = { tdv_decode_op, tdv_seek, tdv_close, NULL };

int tabby_dec_vorbis_open(struct tabby_dec_reader *r)
{
	struct tdv_state *t;
	stb_vorbis_info vi;
	int e;

	t = tabby_dec_alloc(&r->c, sizeof(*t));
	if (!t)
		return TABBY_DECODE_ERR_NOMEM;
	memset(t, 0, sizeof(*t));
	e = tdv_scan(&r->src, &t->s);
	if (e == TABBY_DECODE_OK) {
		t->open_want = TABBY_DEC_SRC_WINDOW;
		e = tdv_open_stb(t, &r->src);
	}
	if (e != TABBY_DECODE_OK) {
		tdv_state_free(t, &r->c);
		tabby_dec_free(&r->c, t, sizeof(*t));
		return e;
	}
	vi = stb_vorbis_get_info(t->v);
	if (vi.channels < 1 || vi.channels > TABBY_DECODE_MAX_CHANNELS) {
		tdv_state_free(t, &r->c);
		tabby_dec_free(&r->c, t, sizeof(*t));
		return TABBY_DECODE_ERR_UNSUPPORTED;
	}
	t->track = !r->no_seek;
	t->granule_ok = 1;
	r->state = t;
	r->ops = &tdv_ops;
	r->codec = TABBY_DECODE_CODEC_VORBIS;
	r->channels = vi.channels;
	r->rate = vi.sample_rate;
	r->frames = t->s.have_granule ? t->s.last_granule : 0;
	r->frames_exact = t->s.have_granule;
	r->limit = t->s.have_granule ? t->s.last_granule : UINT64_MAX;
	r->block = (uint32_t)vi.max_frame_size * 2;
	r->audio_off = 0; /* a restart reads the header pages again */
	r->lookahead = TABBY_DEC_LOOKAHEAD;
	if (r->no_seek)
		return TABBY_DECODE_OK;

	/* What seeking needs: every page, and d from decoding the first page
	 * that ends a packet. Then back to the start. */
	e = tdv_index(r);
	while (e == TABBY_DECODE_OK && !r->done && !t->have_d)
		e = tdv_decode_op(r, NULL);
	if (e == TABBY_DECODE_OK)
		e = tdv_restart(r);
	if (e != TABBY_DECODE_OK) {
		tdv_close(r);
		r->ops = NULL;
		return e;
	}
	r->truncated = 0;
	return TABBY_DECODE_OK;
}
