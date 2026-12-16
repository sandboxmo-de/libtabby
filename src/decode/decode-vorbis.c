/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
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
	uint64_t last_granule;
	int have_granule;
	size_t comment_len;   /* length of the comment header packet */
};

/* Reads the bytes of one logical stream's packets in order, across pages */
struct tdv_packets {
	const uint8_t *d;
	size_t n;
	uint32_t serial;
	size_t page;          /* start of the current page */
	int nseg, seg;        /* segments on it, and the next one to start */
	size_t data;          /* where the next segment's data starts */
	uint32_t left;        /* bytes left in the current segment */
	int last;             /* the current segment ends a packet */
};

static int tdv_page_ok(const struct tdv_packets *k, size_t at)
{
	return k->n - at >= 27 && !memcmp(k->d + at, "OggS", 4) && k->d[at + 4] == 0
		&& 27 + (size_t)k->d[at + 26] <= k->n - at;
}

/* Moves to the next segment, on a later page of the stream if need be.
 * Returns 0 at the end of the data or on a broken page. */
static int tdv_next_segment(struct tdv_packets *k)
{
	while (k->seg >= k->nseg) {
		size_t next = k->data; /* the data of the last segment ends the page */

		if (!tdv_page_ok(k, next))
			return 0;
		k->page = next;
		k->nseg = k->d[next + 26];
		k->seg = 0;
		k->data = next + 27 + (size_t)k->nseg;
		if (tabby_dec_le32(k->d + next + 14) != k->serial) {
			/* another stream's page: step over it */
			size_t i, len = 0;
			for (i = 0; i < (size_t)k->nseg; i++)
				len += k->d[next + 27 + i];
			if (len > k->n - k->data)
				return 0;
			k->data += len;
			k->seg = k->nseg;
		}
	}
	k->left = k->d[k->page + 27 + k->seg];
	k->last = k->left < 255;
	k->seg++;
	if (k->left > k->n - k->data)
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
	return k->d[k->data++];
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

static int tdv_packet_skip(struct tdv_packets *k, uint32_t len, size_t *used)
{
	for (; len; len--, (*used)++)
		if (tdv_packet_byte(k) < 0)
			return 0;
	return 1;
}

/* stb_vorbis copies the comment header with the lengths in it and doesn't
 * check them against the packet, so a length past the end makes it write
 * past its buffer. This walks the header first and refuses any length
 * that doesn't fit. */
static int tdv_check_comments(const uint8_t *d, size_t n, uint32_t serial, size_t *packet_len)
{
	struct tdv_packets k;
	uint32_t len, count, i;
	size_t used = 0;
	int b;

	memset(&k, 0, sizeof(k));
	k.d = d;
	k.n = n;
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

static int tdv_scan(const uint8_t *d, size_t n, struct tdv_scan *s)
{
	size_t hdr, plen = 0, i, pos;
	const uint8_t *p;
	uint32_t serial;
	int nseg;

	memset(s, 0, sizeof(*s));
	if (n < 27 || d[4] != 0)
		return TABBY_DECODE_ERR_CORRUPT;
	nseg = d[26];
	hdr = 27 + (size_t)nseg;
	if (hdr > n)
		return TABBY_DECODE_ERR_CORRUPT;
	serial = tabby_dec_le32(d + 14);

	/* the first packet: lacing values up to the first one below 255 */
	for (i = 0; i < (size_t)nseg; i++) {
		plen += d[27 + i];
		if (d[27 + i] < 255)
			break;
	}
	if (plen > n - hdr)
		plen = n - hdr;
	p = d + hdr;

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
		int r = tdv_check_comments(d, n, serial, &s->comment_len);
		if (r != TABBY_DECODE_OK)
			return r;
	}

	/* the last page of this stream that has a granule position */
	for (pos = n - 27 + 1; pos-- > 0;) {
		const uint8_t *q = d + pos;
		uint64_t g;

		if (q[0] != 'O' || memcmp(q, "OggS", 4) || q[4] != 0 || tabby_dec_le32(q + 14) != serial
		    || 27 + (size_t)q[26] > n - pos)
			continue;
		g = ((uint64_t)tabby_dec_le32(q + 10) << 32) | tabby_dec_le32(q + 6);
		if (g == UINT64_MAX)
			continue; /* no packet ends on this page */
		s->last_granule = g;
		s->have_granule = 1;
		break;
	}
	return TABBY_DECODE_OK;
}

int tabby_dec_vorbis_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info)
{
	struct tdv_scan s;
	int r = tdv_scan(d, n, &s);

	if (r != TABBY_DECODE_OK)
		return r;
	if (s.have_granule && s.last_granule > c->max_frames)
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

static int tdv_int_len(size_t n)
{
	return (n > INT_MAX) ? INT_MAX : (int)n;
}

/* Where the decode loop sends its output. opened() is called once the
 * stream is open; put() gets each block of planar floats. Both return
 * TABBY_DECODE_OK to go on, TDV_STOP to stop early, or a negative error. */
#define TDV_STOP 1

struct tdv_sink {
	int (*opened)(void *user, const stb_vorbis_info *vi);
	int (*put)(void *user, float **out, int channels, int n);
	void *user;
};

/* Opens the stream from `head` if given (headers kept apart from the audio
 * pages, as MO3 stores them) or from the start of `d`, and decodes `d`. The
 * comment header must already have passed tdv_check_comments(), whose
 * packet length is comment_len. */
static int tdv_run(const struct tabby_dec_ctx *c, const uint8_t *head, size_t head_len,
	const uint8_t *d, size_t n, size_t comment_len, const struct tdv_sink *sink, int *truncated)
{
	stb_vorbis_alloc alloc;
	stb_vorbis *v = NULL;
	stb_vorbis_info vi;
	const uint8_t *p = d;
	size_t left = n, buf_size = 0;
	int used = 0, error = VORBIS__no_error, size, r;

	*truncated = 0;

	/* Start with room for the comments several times over: if stb_vorbis
	 * runs out of memory while it reads them, it frees the half-read list
	 * through a NULL pointer. A packet that big can't open at all here. */
	if (comment_len > TDV_MAX_BUFFER / 4)
		return TABBY_DECODE_ERR_NOMEM;
	size = TDV_START_BUFFER;
	while ((size_t)size < comment_len * 4 + 65536)
		size *= 2;

	memset(&alloc, 0, sizeof(alloc));
	for (; size <= TDV_MAX_BUFFER; size *= 2) {
		alloc.alloc_buffer = tabby_dec_alloc(c, (size_t)size);
		alloc.alloc_buffer_length_in_bytes = size;
		if (!alloc.alloc_buffer)
			return TABBY_DECODE_ERR_NOMEM;
		buf_size = (size_t)size;
		error = VORBIS__no_error;
		used = 0;
		if (head)
			v = stb_vorbis_open_pushdata(head, tdv_int_len(head_len), &used, &error, &alloc);
		else
			v = stb_vorbis_open_pushdata(d, tdv_int_len(n), &used, &error, &alloc);
		if (v || error != VORBIS_outofmem)
			break;
		tabby_dec_free(c, alloc.alloc_buffer, buf_size);
		alloc.alloc_buffer = NULL;
	}
	if (!v) {
		tabby_dec_free(c, alloc.alloc_buffer, buf_size);
		if (error == VORBIS_outofmem)
			return TABBY_DECODE_ERR_NOMEM;
		if (error == VORBIS_too_many_channels)
			return TABBY_DECODE_ERR_UNSUPPORTED;
		return TABBY_DECODE_ERR_CORRUPT;
	}
	/* without a separate header, the header pages are at the start of d */
	if (!head) {
		p += used;
		left -= (size_t)used;
	}

	vi = stb_vorbis_get_info(v);
	r = sink->opened(sink->user, &vi);
	error = VORBIS__no_error;
	while (r == TABBY_DECODE_OK && (error == VORBIS__no_error || (error == VORBIS_need_more_data && left > 0))) {
		int channels = 0, got = 0, consumed;
		float **out = NULL;

		consumed = stb_vorbis_decode_frame_pushdata(v, p, tdv_int_len(left), &channels, &out, &got);
		if (consumed < 0)
			consumed = 0;
		if ((size_t)consumed > left)
			consumed = (int)left;
		p += consumed;
		left -= (size_t)consumed;
		error = stb_vorbis_get_error(v);

		if (got > 0)
			r = sink->put(sink->user, out, channels, got);

		/* Nothing used and nothing made: the input doesn't change, so
		 * asking again gets the same answer forever. That's a packet cut
		 * off by the end of the data, or a damaged page stb_vorbis can't
		 * get past (it reports some of those with no error set). */
		if (consumed == 0 && got <= 0) {
			if (error != VORBIS_need_more_data || left > 0)
				*truncated = 1;
			break;
		}
	}
	if (r == TABBY_DECODE_OK && error != VORBIS__no_error && error != VORBIS_need_more_data)
		*truncated = 1;
	if (r == TDV_STOP)
		r = TABBY_DECODE_OK;

	stb_vorbis_close(v);
	tabby_dec_free(c, alloc.alloc_buffer, buf_size);
	return r;
}

/* the sink for tabby_decode(): everything into a tabby_dec_out */
struct tdv_to_out {
	struct tabby_dec_out o;
	const struct tdv_scan *s;
	uint32_t rate;
	int channel_change;
};

static int tdv_out_opened(void *user, const stb_vorbis_info *vi)
{
	struct tdv_to_out *t = user;
	const struct tabby_dec_ctx *c = t->o.c;

	if (vi->channels < 1 || vi->channels > TABBY_DECODE_MAX_CHANNELS)
		return TABBY_DECODE_ERR_UNSUPPORTED;
	t->o.channels = vi->channels;
	t->rate = vi->sample_rate;
	if (t->s->have_granule && t->s->last_granule <= c->max_frames && t->s->last_granule > 0)
		return tabby_dec_out_reserve(&t->o, (uint32_t)t->s->last_granule, 1);
	return TABBY_DECODE_OK;
}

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

int tabby_dec_vorbis_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm)
{
	struct tdv_scan s;
	struct tdv_to_out t;
	struct tdv_sink sink = { tdv_out_opened, tdv_out_put, &t };
	int r, truncated;

	r = tdv_scan(d, n, &s);
	if (r != TABBY_DECODE_OK)
		return r;

	memset(&t, 0, sizeof(t));
	tabby_dec_out_init(&t.o, c, s.channels);
	t.s = &s;
	r = tdv_run(c, NULL, 0, d, n, s.comment_len, &sink, &truncated);
	if (r != TABBY_DECODE_OK) {
		tabby_dec_out_release(&t.o);
		return r;
	}

	/* the last page's granule position is the stream's length */
	if (s.have_granule && t.o.frames > s.last_granule)
		t.o.frames = (uint32_t)s.last_granule;

	r = tabby_dec_out_finish(&t.o, pcm);
	if (r != TABBY_DECODE_OK)
		return r;
	pcm->codec = TABBY_DECODE_CODEC_VORBIS;
	pcm->rate = t.rate;
	pcm->truncated = truncated || t.channel_change;
	return TABBY_DECODE_OK;
}

static int tdv_raw_opened(void *user, const stb_vorbis_info *vi)
{
	(void)user;
	(void)vi;
	return TABBY_DECODE_OK;
}

int tabby_dec_vorbis_decode_raw(const uint8_t *head, size_t head_len, const uint8_t *d, size_t n,
	const struct tabby_dec_ctx *c, int (*put)(void *user, float **out, int channels, int frames), void *user)
{
	const uint8_t *h = head ? head : d;
	const size_t hn = head ? head_len : n;
	struct tdv_sink sink;
	size_t comment_len = 0;
	int r, truncated;

	if (hn < 27)
		return TABBY_DECODE_ERR_CORRUPT;
	r = tdv_check_comments(h, hn, tabby_dec_le32(h + 14), &comment_len);
	if (r != TABBY_DECODE_OK)
		return r;

	sink.opened = tdv_raw_opened;
	sink.put = put;
	sink.user = user;
	return tdv_run(c, head, head_len, d, n, comment_len, &sink, &truncated);
}
