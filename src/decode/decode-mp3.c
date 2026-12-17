/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The MP3 reader for tabby_decode, using the bundled minimp3. */

/* The audio comes from minimp3 (src/bundled/minimp3, CC0), built here into
 * this object with its own names so it can't clash with another copy in
 * the same program. It's forced onto its scalar code with fused
 * multiply-adds off, so every platform gets the same samples. minimp3
 * produces floats, and the 16-bit samples come from its own
 * mp3dec_f32_to_s16(), which rounds half away from zero and saturates.
 *
 * The rest is written from these public descriptions:
 *
 * - ISO/IEC 11172-3 and 13818-3 frame headers, as tabulated in
 *   G. Bouvigne's "MPEG Audio Layer I/II/III frame header" (mp3-tech.org):
 *   sync, version, layer, bitrate and sample-rate tables, padding slots;
 * - G. Bouvigne, "Mp3 Info Tag rev 1 specifications" (the LAME tag): the
 *   Xing/Info tag after the side information of the first frame, its
 *   flags and optional fields, and the LAME extension whose bytes 21-23
 *   hold the 12-bit encoder delay and end padding;
 * - the ID3v2.4.0 structure document (id3.org): the 10-byte header with
 *   its synchsafe size and the footer flag.
 *
 * A decoder of this kind puts out 528 + 1 samples of its own delay before
 * the encoder's first sample, so with a LAME tag the start trim is the
 * encoder delay plus 529 and the length is (frames * samples per frame) -
 * delay - padding, taken from the frames that actually decoded.
 *
 * Memory: the decoder state and one frame of samples (about 21 KB) come
 * from the caller's allocator; mp3dec_decode_frame() also uses about 16 KB
 * of stack. */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "decode-internal.h"

#define mp3dec_init tabby_decode_mp3dec_init
#define mp3dec_decode_frame tabby_decode_mp3dec_decode_frame
#define mp3dec_f32_to_s16 tabby_decode_mp3dec_f32_to_s16

#if defined(__clang__)
# pragma clang fp contract(off)
#elif defined(__GNUC__)
# pragma GCC optimize("fp-contract=off")
#endif

#define MINIMP3_NO_SIMD
#define MINIMP3_FLOAT_OUTPUT
#define MINIMP3_IMPLEMENTATION
#include "../bundled/minimp3/minimp3.h"

#define MP3_DECODER_DELAY 529

/* ------------------------------------------------------------------------ */
/* frame headers */

struct mp3_hdr {
	int mpeg1;            /* MPEG-1, or 2 / 2.5 */
	int layer;            /* 1-3 */
	int channels;
	uint32_t rate;
	uint32_t bytes;       /* the whole frame; 0 for free format */
	uint32_t samples;     /* per channel */
	uint32_t side_info;   /* layer III side information size */
	int crc;
	uint8_t key[3];       /* the bits that must not change from frame to frame */
};

static const uint16_t mp3_kbps[2][3][15] = {
	{ /* MPEG-1: layer I, II, III */
		{ 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
		{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
		{ 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
	},
	{ /* MPEG-2 and 2.5 */
		{ 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
		{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
		{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
	},
};

static const uint32_t mp3_rates[3][3] = {
	{ 44100, 48000, 32000 }, /* MPEG-1 */
	{ 22050, 24000, 16000 }, /* MPEG-2 */
	{ 11025, 12000, 8000 },  /* MPEG-2.5 */
};

static int mp3_parse_header(const uint8_t *h, struct mp3_hdr *m)
{
	const int version = (h[1] >> 3) & 3; /* 0 = 2.5, 1 reserved, 2 = 2, 3 = 1 */
	const int layer_bits = (h[1] >> 1) & 3;
	const int br_index = h[2] >> 4, sr_index = (h[2] >> 2) & 3;
	const int pad = (h[2] >> 1) & 1;
	uint32_t kbps;

	if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || version == 1 || layer_bits == 0
	    || br_index == 15 || sr_index == 3)
		return 0;

	m->mpeg1 = (version == 3);
	m->layer = 4 - layer_bits;
	m->channels = ((h[3] >> 6) == 3) ? 1 : 2;
	m->rate = mp3_rates[version == 3 ? 0 : version == 2 ? 1 : 2][sr_index];
	m->crc = !(h[1] & 1);
	kbps = mp3_kbps[m->mpeg1 ? 0 : 1][m->layer - 1][br_index];

	if (m->layer == 1)
		m->samples = 384;
	else if (m->layer == 2 || m->mpeg1)
		m->samples = 1152;
	else
		m->samples = 576;

	if (!kbps)
		m->bytes = 0;
	else if (m->layer == 1)
		m->bytes = (12 * kbps * 1000 / m->rate + pad) * 4;
	else
		m->bytes = m->samples / 8 * kbps * 1000 / m->rate + pad;

	if (m->mpeg1)
		m->side_info = (m->channels == 1) ? 17 : 32;
	else
		m->side_info = (m->channels == 1) ? 9 : 17;

	m->key[0] = h[1] & 0xFE;      /* sync, version, layer */
	m->key[1] = h[2] & 0x0C;      /* sample rate */
	m->key[2] = (h[3] >> 6) == 3; /* mono or not */
	return 1;
}

static int mp3_same_stream(const struct mp3_hdr *a, const struct mp3_hdr *b)
{
	return !memcmp(a->key, b->key, sizeof(a->key));
}

/* Skips ID3v2 tags (there can be more than one) and the zero padding some
 * writers leave after them */
static uint64_t mp3_skip_tags(struct tabby_dec_src *src)
{
	const uint64_t n = src->size;
	uint64_t pos = 0;
	const uint8_t *d;
	size_t got;

	for (;;) {
		uint64_t size;

		d = tabby_dec_src_get(src, pos, 10, &got);
		if (got < 10 || memcmp(d, "ID3", 3) || d[3] == 0xFF || d[4] == 0xFF
		    || ((d[6] | d[7] | d[8] | d[9]) & 0x80))
			break;
		size = ((uint32_t)d[6] << 21) | ((uint32_t)d[7] << 14) | ((uint32_t)d[8] << 7) | d[9];
		size += 10;
		if (d[5] & 0x10)
			size += 10; /* footer */
		if (size > n - pos)
			return n;
		pos += size;
	}
	for (;;) {
		size_t i;

		d = tabby_dec_src_get(src, pos, 4096, &got);
		for (i = 0; i < got && d[i] == 0; i++)
			;
		pos += i;
		if (i < got || !got)
			return pos;
	}
}

/* the end of the audio: before an ID3v1 tag if there is one */
static uint64_t mp3_audio_end(struct tabby_dec_src *src, uint64_t start)
{
	const uint64_t n = src->size;
	const uint8_t *d;
	size_t got;

	if (n - start >= 128) {
		d = tabby_dec_src_get(src, n - 128, 3, &got);
		if (got == 3 && !memcmp(d, "TAG", 3))
			return n - 128;
	}
	return n;
}

/* the frame header at pos, if there's a whole one */
static int mp3_header_at(struct tabby_dec_src *src, uint64_t pos, struct mp3_hdr *h)
{
	size_t got;
	const uint8_t *d = tabby_dec_src_get(src, pos, 4, &got);

	return got == 4 && mp3_parse_header(d, h);
}

int tabby_dec_mp3_detect(struct tabby_dec_src *src)
{
	const uint64_t n = src->size;
	const uint8_t *d;
	size_t got;
	int tagged;
	uint64_t pos;
	struct mp3_hdr a, b;

	d = tabby_dec_src_get(src, 0, 10, &got);
	tagged = (got >= 10 && !memcmp(d, "ID3", 3));
	pos = tagged ? mp3_skip_tags(src) : 0;
	if (n - pos < 4 || !mp3_header_at(src, pos, &a))
		return 0;
	if (tagged)
		return 1;
	/* Plain frame sync turns up in random data often enough, so without a
	 * tag the next frame has to be there too, unless the data ends first */
	if (!a.bytes)
		return 0;
	if (n - pos < (uint64_t)a.bytes + 4)
		return n - pos >= a.bytes;
	return mp3_header_at(src, pos + a.bytes, &b) && mp3_same_stream(&a, &b);
}

/* ------------------------------------------------------------------------ */
/* the stream as a whole */

/* the walk keeps the offset of every MP3_INDEX_STEP-th frame for seeking */
#define MP3_INDEX_STEP 16

struct mp3_scan {
	struct mp3_hdr first;
	uint64_t start, end;   /* the frames lie in [start, end) */
	uint32_t frames;       /* MPEG frames counted by walking the headers */
	int walk_exact;        /* every frame header followed the last to the end */
	int cut;               /* the last frame runs past the end of the data */
	int info_frame;        /* the first frame is a Xing/Info frame */
	int lame;              /* and it has a LAME extension */
	uint32_t delay, padding;
	uint32_t tag_frames;   /* the frame count in the Xing/Info tag, 0 if none */
	uint64_t samples;      /* per channel, what the decoder makes of the walked frames */
	uint64_t first_samples; /* of that, what the first frame makes */
	uint64_t *index;       /* offsets of frames 0, 16, 32... if asked for */
	size_t index_count, index_cap;
	uint32_t min_data;     /* the fewest main data bytes in a walked frame */
};

static void mp3_read_info_frame(const uint8_t *d, const struct mp3_hdr *h, size_t frame_len, struct mp3_scan *s)
{
	size_t at = 4 + h->side_info, p;
	uint32_t flags;

	if (h->layer != 3)
		return;
	/* some writers count the CRC, some don't */
	if (frame_len >= at + 8 && (!memcmp(d + at, "Xing", 4) || !memcmp(d + at, "Info", 4))) {
		/* found */
	} else if (h->crc && frame_len >= at + 10 && (!memcmp(d + at + 2, "Xing", 4) || !memcmp(d + at + 2, "Info", 4))) {
		at += 2;
	} else {
		return;
	}
	s->info_frame = 1;

	flags = tabby_dec_be32(d + at + 4);
	p = at + 8;
	if ((flags & 1) && frame_len >= p + 4)
		s->tag_frames = tabby_dec_be32(d + p);
	if (flags & 1)
		p += 4;   /* frames, not counting this one */
	if (flags & 2)
		p += 4;   /* bytes */
	if (flags & 4)
		p += 100; /* table of contents */
	if (flags & 8)
		p += 4;   /* quality */

	if (frame_len < p + 24)
		return;
	if (memcmp(d + p, "LAME", 4) && memcmp(d + p, "Lavc", 4) && memcmp(d + p, "Lavf", 4))
		return;
	s->lame = 1;
	s->delay = ((uint32_t)d[p + 21] << 4) | (d[p + 22] >> 4);
	s->padding = ((uint32_t)(d[p + 22] & 0x0F) << 8) | d[p + 23];
}

static void mp3_scan_free(const struct tabby_dec_ctx *c, struct mp3_scan *s)
{
	tabby_dec_free(c, s->index, s->index_cap * sizeof(*s->index));
	s->index = NULL;
	s->index_count = s->index_cap = 0;
}

static int mp3_index_add(const struct tabby_dec_ctx *c, struct mp3_scan *s, uint64_t pos)
{
	if (s->index_count == s->index_cap) {
		size_t cap = s->index_cap ? s->index_cap * 2 : 256;
		uint64_t *p;

		if (cap > SIZE_MAX / sizeof(*p))
			return TABBY_DECODE_ERR_NOMEM;
		p = tabby_dec_alloc(c, cap * sizeof(*p));
		if (!p)
			return TABBY_DECODE_ERR_NOMEM;
		if (s->index_count)
			memcpy(p, s->index, s->index_count * sizeof(*p));
		tabby_dec_free(c, s->index, s->index_cap * sizeof(*p));
		s->index = p;
		s->index_cap = cap;
	}
	s->index[s->index_count++] = pos;
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */
/* What the decoder makes of each frame, without decoding it.
 *
 * A layer III frame gives no samples when the bit reservoir from the frames
 * before it holds fewer than main_data_begin bytes, and none when its side
 * information is out of range. Both follow from the side information and
 * the frame sizes alone, so the walk can count exactly what a decode from
 * the start gives. The model follows minimp3's handling, read from its
 * source: the side information fields of ISO/IEC 11172-3 2.4.1.7 and
 * 13818-3 2.4.1.7 read with bits past the frame counting as 0; a frame is
 * refused (no samples, reservoir emptied) when big_values is over 288, when
 * a window-switching granule has block type 0, when the side information
 * runs past the frame, or when the granules' part2_3_length sum is more
 * than the frame's main data plus main_data_begin bytes; otherwise it
 * decodes when the reservoir holds main_data_begin bytes; and afterwards
 * the reservoir is what's left of the bytes it had plus this frame's main
 * data, after the decoded bits, rounded up to whole bytes, at most 511. */

#define MP3_RESERVOIR_MAX 511

struct mp3_bitreader {
	const uint8_t *p;
	uint32_t pos, limit;   /* in bits */
};

static uint32_t mp3_bits(struct mp3_bitreader *b, int n)
{
	uint32_t v = 0;
	int i;

	if (b->pos + (uint32_t)n > b->limit) {
		b->pos += (uint32_t)n;
		return 0;
	}
	for (i = 0; i < n; i++, b->pos++)
		v = (v << 1) | ((b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
	return v;
}

/* The samples (per channel) the frame at d gives, and the reservoir after
 * it. d holds the whole frame, h is its header. */
static uint32_t mp3_model_frame(const uint8_t *d, const struct mp3_hdr *h, int *reservoir)
{
	struct mp3_bitreader b;
	const int ch = h->channels;
	int granules = h->mpeg1 ? 2 * ch : ch;
	int mdb, k;
	uint32_t sum = 0, frame_bytes, have;
	int32_t left;

	if (h->layer != 3)
		return h->samples;

	b.p = d + 4;
	b.pos = h->crc ? 16 : 0;
	b.limit = (h->bytes - 4) * 8;
	if (h->mpeg1) {
		mdb = (int)mp3_bits(&b, 9);
		(void)mp3_bits(&b, 7 + granules);
	} else {
		mdb = (int)(mp3_bits(&b, 8 + granules) >> granules);
	}
	for (k = 0; k < granules; k++) {
		const uint32_t part23 = mp3_bits(&b, 12);

		sum += part23;
		if (mp3_bits(&b, 9) > 288)
			goto refused;
		(void)mp3_bits(&b, 8);
		(void)mp3_bits(&b, h->mpeg1 ? 4 : 9);
		if (mp3_bits(&b, 1)) {
			if (!mp3_bits(&b, 2))
				goto refused;
			(void)mp3_bits(&b, 1 + 10 + 9);
		} else {
			(void)mp3_bits(&b, 15 + 4 + 3);
		}
		(void)mp3_bits(&b, h->mpeg1 ? 3 : 2);
	}
	if (sum + b.pos > b.limit + (uint32_t)mdb * 8 || b.pos > b.limit)
		goto refused;

	frame_bytes = (b.limit - b.pos) / 8;
	have = (uint32_t)(*reservoir < mdb ? *reservoir : mdb);
	if (*reservoir >= mdb) {
		left = (int32_t)(have + frame_bytes) - (int32_t)((sum + 7) / 8);
		*reservoir = left > MP3_RESERVOIR_MAX ? MP3_RESERVOIR_MAX : (int)left;
		return h->samples;
	}
	left = (int32_t)(have + frame_bytes);
	*reservoir = left > MP3_RESERVOIR_MAX ? MP3_RESERVOIR_MAX : (int)left;
	return 0;

refused:
	*reservoir = 0;
	return 0;
}

static int mp3_scan(struct tabby_dec_src *src, struct mp3_scan *s, int index)
{
	int reservoir = 0;

	struct mp3_hdr h;
	uint64_t pos;
	int r;

	memset(s, 0, sizeof(*s));
	s->start = mp3_skip_tags(src);
	if (src->size - s->start < 4 || !mp3_header_at(src, s->start, &s->first))
		return TABBY_DECODE_ERR_CORRUPT;
	s->end = mp3_audio_end(src, s->start);

	if (s->first.bytes) {
		const uint64_t len = (s->end - s->start < s->first.bytes) ? s->end - s->start : s->first.bytes;
		size_t got;
		const uint8_t *d = tabby_dec_src_get(src, s->start, (size_t)len, &got);

		if (got == len)
			mp3_read_info_frame(d, &s->first, (size_t)len, s);
	}

	s->walk_exact = 1;
	s->min_data = UINT32_MAX;
	pos = s->start;
	while (s->end - pos >= 4) {
		if (!mp3_header_at(src, pos, &h) || !mp3_same_stream(&h, &s->first) || !h.bytes) {
			s->walk_exact = 0;
			break;
		}
		if (h.bytes > s->end - pos) {
			s->cut = 1;
			s->walk_exact = 0;
			break;
		}
		if (index && s->frames % MP3_INDEX_STEP == 0) {
			r = mp3_index_add(src->c, s, pos);
			if (r != TABBY_DECODE_OK) {
				mp3_scan_free(src->c, s);
				return r;
			}
		}
		{
			const uint32_t fixed = 4 + h.side_info + (h.crc ? 2 : 0);
			const uint32_t data = h.bytes > fixed ? h.bytes - fixed : 0;
			size_t got;
			const uint8_t *d = tabby_dec_src_get(src, pos, h.bytes, &got);
			uint32_t made;

			if (data < s->min_data)
				s->min_data = data;
			if (got < h.bytes) {
				s->walk_exact = 0;
				break;
			}
			made = mp3_model_frame(d, &h, &reservoir);
			if (!s->frames)
				s->first_samples = made;
			s->samples += made;
		}
		pos += h.bytes;
		if (s->frames == UINT32_MAX)
			break;
		s->frames++;
	}
	/* an io source that came up short ends the data there */
	if (s->end > src->size)
		s->end = src->size;
	return TABBY_DECODE_OK;
}

/* How many of `decoded` samples (per channel, not counting the Xing/Info
 * frame) are left after trimming, and how many to skip at the start.
 *
 * The sound is (frames * samples per frame) - delay - padding long, with
 * the frame count from the tag if it has one, so a stream that's cut short
 * loses its end rather than having the padding taken off what's left. It
 * starts delay + 529 samples in, and the decoder can't give more than what
 * follows that. */
static void mp3_trim(const struct mp3_scan *s, const struct tabby_dec_ctx *c, uint64_t decoded,
	uint64_t *skip, uint64_t *keep)
{
	*skip = 0;
	*keep = decoded;
	if (c->mp3_trim && s->lame) {
		const uint64_t start = (uint64_t)s->delay + MP3_DECODER_DELAY;
		const uint64_t total = s->tag_frames ? (uint64_t)s->tag_frames * s->first.samples : decoded;
		const uint64_t length = (total > (uint64_t)s->delay + s->padding) ? total - s->delay - s->padding : 0;
		const uint64_t avail = (decoded > start) ? decoded - start : 0;

		*skip = start;
		*keep = (length < avail) ? length : avail;
	}
}

/* the length the walk predicts, as the probe reports it */
static uint64_t mp3_walk_length(const struct mp3_scan *s, const struct tabby_dec_ctx *c)
{
	uint64_t samples = s->samples, skip, keep;

	/* the Xing/Info frame is decoded and dropped */
	if (c->mp3_trim && s->info_frame && s->frames)
		samples -= s->first_samples;
	mp3_trim(s, c, samples, &skip, &keep);
	return keep;
}

int tabby_dec_mp3_probe(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	struct mp3_scan s;
	uint64_t keep;
	int r = mp3_scan(src, &s, 0);

	if (r != TABBY_DECODE_OK)
		return r;

	keep = mp3_walk_length(&s, src->c);
	if (keep > src->c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;

	info->codec = TABBY_DECODE_CODEC_MPEG;
	info->channels = s.first.channels;
	info->rate = s.first.rate;
	info->frames = (uint32_t)keep;
	info->frames_exact = s.walk_exact;
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */
/* the frame loop */

/* one block for the decoder state and a frame of samples */
struct mp3_work {
	mp3dec_t dec;
	float f[MINIMP3_MAX_SAMPLES_PER_FRAME];
	int16_t s[MINIMP3_MAX_SAMPLES_PER_FRAME];
};

/* A reader's state. The frames in [start, end) are decoded in order. A
 * frame starting at drop_at (UINT64_MAX for none) is decoded but left out,
 * and the first `skip` samples after that are dropped. Decoding stops at
 * the end, at a frame it can't find, or where the channels or rate change
 * (which marks the result truncated). */
struct mp3_state {
	struct mp3_scan s;
	struct mp3_work *w;
	uint64_t pos, end;
	uint64_t drop_at;
	uint64_t skip, skipped;
	uint64_t decoded;      /* samples decoded, not counting a dropped frame */
	uint32_t rate;
	int channels;          /* 0 until the first frame */
	int first;
	int fixed_channels;    /* a stream: its block has the channels of the first header */
};

/* How much data minimp3 is given when the source is an io window. With a
 * memory source it gets everything up to the end, and the result has to
 * be the same, so this follows what mp3dec_decode_frame() reads.
 *
 * When the decoder already has a header and the frame at pos matches it,
 * it reads that frame and the next frame's four header bytes. Otherwise it
 * searches for a frame: a candidate at offset i is checked against up to
 * ten following frames (2881 bytes at most each, so 28814 bytes with the
 * last header) and, for free format, against frames up to 2304 bytes on.
 * A candidate at least MP3_MARGIN before the end of what it's given is
 * judged exactly as with all the data; one closer to the end may not be,
 * so a search that ends there is thrown away and run again from
 * MP3_WINDOW - MP3_MARGIN on, with the decoder cleared the way the search
 * clears it. */
#define MP3_WINDOW 65536
#define MP3_MARGIN 32768
#define MP3_QUICK_BYTES (2 * 2885 + 8)

/* One call of mp3dec_decode_frame() at m->pos */
static int mp3_call(struct tabby_dec_src *src, struct mp3_state *m, mp3dec_frame_info_t *fi, int *chunk_out)
{
	const uint64_t avail = m->end - m->pos;
	const uint8_t *p;
	size_t got;
	int chunk, samples;

	memset(fi, 0, sizeof(*fi));
	if (src->mem) {
		chunk = (avail > INT_MAX) ? INT_MAX : (int)avail;
		*chunk_out = chunk;
		return mp3dec_decode_frame(&m->w->dec, src->mem + m->pos, chunk, m->w->f, fi);
	}

	/* the frame at pos follows the last one: the frame and the next header */
	if (m->w->dec.header[0] == 0xff && avail > 4) {
		p = tabby_dec_src_get(src, m->pos, (size_t)(avail < MP3_QUICK_BYTES ? avail : MP3_QUICK_BYTES), &got);
		if (got >= 4 && got == (avail < MP3_QUICK_BYTES ? avail : MP3_QUICK_BYTES) && hdr_compare(m->w->dec.header, p)) {
			const uint64_t fs = (uint64_t)hdr_frame_bytes(p, m->w->dec.free_format_bytes) + hdr_padding(p);

			if (fs != 0 && (fs == avail || (fs + 4 <= got && hdr_compare(p, p + fs)))) {
				chunk = (int)(avail < fs + 4 ? avail : fs + 4);
				*chunk_out = chunk;
				return mp3dec_decode_frame(&m->w->dec, p, chunk, m->w->f, fi);
			}
		}
	}

	/* a search */
	p = tabby_dec_src_get(src, m->pos, (size_t)(avail < MP3_WINDOW ? avail : MP3_WINDOW), &got);
	if (!got) {
		*chunk_out = 0;
		return 0;
	}
	chunk = (int)got;
	*chunk_out = chunk;
	samples = mp3dec_decode_frame(&m->w->dec, p, chunk, m->w->f, fi);
	if ((uint64_t)got < m->end - m->pos && (!fi->hz || fi->frame_offset > chunk - MP3_MARGIN)) {
		memset(&m->w->dec, 0, sizeof(m->w->dec));
		memset(fi, 0, sizeof(*fi));
		fi->frame_bytes = chunk - MP3_MARGIN;
		return 0;
	}
	return samples;
}

/* The next frame minimp3 finds, skipping what isn't one: 1 with its info
 * and samples, 0 at the end of the frames. */
static int mp3_next_frame(struct tabby_dec_src *src, struct mp3_state *m, mp3dec_frame_info_t *fi, int *samples)
{
	for (;;) {
		int chunk;

		if (m->end > src->size)
			m->end = src->size;
		if (m->pos >= m->end)
			return 0;
		*samples = mp3_call(src, m, fi, &chunk);
		if (fi->frame_bytes <= 0 || fi->frame_bytes > chunk)
			return 0;
		m->pos += (uint64_t)fi->frame_bytes;
		if (fi->hz)
			return 1;
		/* skipped data without finding a frame */
	}
}

/* Decodes the next frame into o (if given) */
static int mp3_step(struct tabby_dec_reader *r, struct mp3_state *m, struct tabby_dec_out *o)
{
	const struct tabby_dec_ctx *c = &r->c;
	mp3dec_frame_info_t fi;
	int samples, e;
	uint32_t take;
	const float *src;

	if (!mp3_next_frame(&r->src, m, &fi, &samples)) {
		r->done = 1;
		return TABBY_DECODE_OK;
	}

	if (!m->channels) {
		if (fi.channels < 1 || fi.channels > 2) {
			r->done = 1;
			return TABBY_DECODE_OK;
		}
		if (m->fixed_channels && fi.channels != r->channels) {
			r->truncated = 1;
			r->done = 1;
			return TABBY_DECODE_OK;
		}
		m->channels = fi.channels;
		m->rate = (uint32_t)fi.hz;
		if (o)
			o->channels = m->channels;
	} else if (fi.channels != m->channels || (uint32_t)fi.hz != m->rate) {
		r->truncated = 1;
		r->done = 1;
		return TABBY_DECODE_OK;
	}

	if (m->first) {
		m->first = 0;
		if (m->pos - (uint64_t)fi.frame_bytes + (uint64_t)fi.frame_offset == m->drop_at)
			return TABBY_DECODE_OK;
	}
	if (samples <= 0)
		return TABBY_DECODE_OK;

	m->decoded += (uint64_t)samples;
	src = m->w->f;
	take = (uint32_t)samples;
	if (m->skipped < m->skip) {
		const uint64_t drop = (m->skip - m->skipped < take) ? m->skip - m->skipped : take;
		m->skipped += drop;
		take -= (uint32_t)drop;
		src += (size_t)drop * m->channels;
	}
	if (!take || !o)
		return TABBY_DECODE_OK;

	if ((uint64_t)o->frames + o->over + take > c->max_frames)
		e = TABBY_DECODE_ERR_TOO_LONG;
	else
		e = tabby_dec_out_reserve(o, o->frames + take, 0);
	if (e != TABBY_DECODE_OK)
		return e;
	mp3dec_f32_to_s16(src, m->w->s, (int)(take * m->channels));
	tabby_dec_out_put_interleaved(o, src, m->w->s, take, c->rounding);
	return TABBY_DECODE_OK;
}

/* Back to the first frame, as when the reader opened */
static void mp3_restart(struct tabby_dec_reader *r, struct mp3_state *m)
{
	mp3dec_init(&m->w->dec);
	m->pos = m->s.start;
	m->first = 1;
	m->skipped = 0;
	m->decoded = 0;
	m->channels = 0;
	r->done = 0;
}

/* How many frames to decode before the target frame when seeking, so the
 * decoder holds what a decode from the start would have there. A layer III
 * frame's main data can begin up to 511 bytes back (the bit reservoir), so
 * the frame before the target needs every frame those bytes come from,
 * which is at most ceil(511 / the fewest main data bytes in a frame) of
 * them. One more frame gives the frame before the target its MDCT overlap,
 * and with it the input the synthesis filter's history was built from. For
 * a 128 kbps 44.1 kHz file that's 4 frames; for 8 kbps at 8 kHz, 11; for 8
 * kbps mono at 24 kHz, 49. Layers I and II have no
 * reservoir and no overlap, only the filter's history, one frame back. */
static uint64_t mp3_prime(const struct mp3_scan *s)
{
	if (s->first.layer != 3)
		return 1;
	if (s->min_data == 0 || s->min_data == UINT32_MAX)
		return UINT64_MAX;
	return 2 + (511 + (uint64_t)s->min_data - 1) / s->min_data;
}

static int mp3_seek(struct tabby_dec_reader *r, uint64_t target, uint64_t *at)
{
	struct mp3_state *m = r->state;
	const uint64_t spf = m->s.first.samples;
	const uint64_t fa = (m->drop_at != UINT64_MAX) ? 1 : 0;
	const uint64_t nf = m->s.frames;
	const uint64_t prime = mp3_prime(&m->s);
	uint64_t j, j0, k, off;
	struct mp3_hdr h;

	*at = 0;
	j = fa + (target + m->skip) / spf;
	if (j >= nf)
		j = nf ? nf - 1 : 0;
	if (prime == UINT64_MAX || j < fa + prime || !m->s.index_count) {
		mp3_restart(r, m);
		return TABBY_DECODE_OK;
	}
	j0 = j - prime;

	/* the frame's offset, from the index and the headers after it */
	if (j0 / MP3_INDEX_STEP >= m->s.index_count) {
		mp3_restart(r, m);
		return TABBY_DECODE_OK;
	}
	off = m->s.index[j0 / MP3_INDEX_STEP];
	for (k = 0; k < j0 % MP3_INDEX_STEP; k++) {
		if (!mp3_header_at(&r->src, off, &h) || !h.bytes) {
			mp3_restart(r, m);
			return TABBY_DECODE_OK;
		}
		off += h.bytes;
	}

	/* decode the frames before it to fill the decoder's state; each one has
	 * to be the next frame of the walk */
	mp3dec_init(&m->w->dec);
	m->pos = off;
	m->first = 0;
	r->done = 0;
	for (k = j0; k < j; k++) {
		mp3dec_frame_info_t fi;
		int samples;
		const uint64_t was = m->pos;

		if (!mp3_next_frame(&r->src, m, &fi, &samples) || fi.frame_offset != 0
		    || was + (uint64_t)fi.frame_bytes != m->pos) {
			mp3_restart(r, m);
			return TABBY_DECODE_OK;
		}
	}

	/* every frame before this one gave a full frame of samples */
	m->decoded = (j - fa) * spf;
	m->skipped = m->decoded < m->skip ? m->decoded : m->skip;
	*at = (m->decoded > m->skip) ? m->decoded - m->skip : 0;
	return TABBY_DECODE_OK;
}

static int mp3_decode(struct tabby_dec_reader *r, struct tabby_dec_out *o)
{
	return mp3_step(r, r->state, o);
}

static void mp3_close(struct tabby_dec_reader *r)
{
	struct mp3_state *m = r->state;

	if (!m)
		return;
	mp3_scan_free(&r->c, &m->s);
	tabby_dec_free(&r->c, m->w, sizeof(*m->w));
	tabby_dec_free(&r->c, m, sizeof(*m));
	r->state = NULL;
}

/* tabby_decode()'s end trim, from the samples actually decoded */
static uint64_t mp3_length(struct tabby_dec_reader *r)
{
	struct mp3_state *m = r->state;
	uint64_t skip, keep;

	if (!r->c.mp3_trim || !m->s.lame)
		return UINT64_MAX;
	mp3_trim(&m->s, &r->c, m->decoded, &skip, &keep);
	return keep;
}

static const struct tabby_dec_ops mp3_ops = { mp3_decode, mp3_seek, mp3_close, mp3_length };

/* Sets up the state for the frames in [start, end) */
static int mp3_state_new(struct tabby_dec_reader *r, const struct mp3_scan *s, uint64_t drop_at, uint64_t skip)
{
	struct mp3_state *m = tabby_dec_alloc(&r->c, sizeof(*m));

	if (!m)
		return TABBY_DECODE_ERR_NOMEM;
	memset(m, 0, sizeof(*m));
	m->w = tabby_dec_alloc(&r->c, sizeof(*m->w));
	if (!m->w) {
		tabby_dec_free(&r->c, m, sizeof(*m));
		return TABBY_DECODE_ERR_NOMEM;
	}
	m->s = *s;
	m->end = s->end;
	m->drop_at = drop_at;
	m->skip = skip;
	m->fixed_channels = r->fixed_channels;
	r->state = m;
	r->ops = &mp3_ops;
	r->block = MINIMP3_MAX_SAMPLES_PER_FRAME / 2;
	r->audio_off = s->start;
	r->lookahead = MP3_WINDOW;
	mp3_restart(r, m);
	return TABBY_DECODE_OK;
}

int tabby_dec_mp3_open(struct tabby_dec_reader *r, int index)
{
	struct mp3_scan s;
	uint64_t skip, keep;
	int e;

	e = mp3_scan(&r->src, &s, index && !r->no_seek);
	if (e != TABBY_DECODE_OK)
		return e;
	mp3_trim(&s, &r->c, UINT64_MAX, &skip, &keep);
	e = mp3_state_new(r, &s, (r->c.mp3_trim && s.info_frame) ? s.start : UINT64_MAX, skip);
	if (e != TABBY_DECODE_OK) {
		mp3_scan_free(&r->c, &s);
		return e;
	}
	r->codec = TABBY_DECODE_CODEC_MPEG;
	r->channels = s.first.channels;
	r->rate = s.first.rate;
	r->frames = mp3_walk_length(&s, &r->c);
	r->frames_exact = s.walk_exact;
	/* the end trim, as tabby_decode() makes it, needs the decoded length,
	 * which the walk predicts */
	r->limit = (r->c.mp3_trim && s.lame) ? r->frames : UINT64_MAX;
	r->truncated = s.cut;
	return TABBY_DECODE_OK;
}

int tabby_dec_mp3_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm)
{
	struct tabby_dec_reader r;
	struct tabby_dec_out o;
	struct mp3_state *m;
	uint64_t skip, keep;
	int e;

	memset(&r, 0, sizeof(r));
	r.c = *src->c;
	r.src = *src;
	r.src.c = &r.c;
	e = tabby_dec_mp3_open(&r, 0);
	if (e != TABBY_DECODE_OK)
		return e;
	m = r.state;

	tabby_dec_out_init(&o, src->c, m->s.first.channels);
	while (e == TABBY_DECODE_OK && !r.done)
		e = mp3_step(&r, m, &o);
	if (e != TABBY_DECODE_OK) {
		tabby_dec_out_release(&o);
		mp3_close(&r);
		return e;
	}

	/* the end trim needs the decoded length */
	mp3_trim(&m->s, src->c, m->decoded, &skip, &keep);
	if (o.frames > keep)
		o.frames = (uint32_t)keep;

	pcm->codec = TABBY_DECODE_CODEC_MPEG;
	pcm->rate = m->rate;
	pcm->truncated = r.truncated;
	mp3_close(&r);
	e = tabby_dec_out_finish(&o, pcm);
	if (e != TABBY_DECODE_OK) {
		pcm->codec = 0;
		pcm->rate = 0;
		pcm->truncated = 0;
	}
	return e;
}

int tabby_dec_mp3_decode_raw(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm)
{
	struct tabby_dec_reader r;
	struct tabby_dec_out o;
	struct mp3_scan s;
	struct mp3_state *m;
	int e;

	memset(&r, 0, sizeof(r));
	r.c = *c;
	tabby_dec_src_memory(&r.src, &r.c, d, n);
	memset(&s, 0, sizeof(s));
	s.start = 0;
	s.end = n;
	e = mp3_state_new(&r, &s, UINT64_MAX, 0);
	if (e != TABBY_DECODE_OK)
		return e;
	m = r.state;

	tabby_dec_out_init(&o, c, 1);
	while (e == TABBY_DECODE_OK && !r.done)
		e = mp3_step(&r, m, &o);
	pcm->rate = m->rate;
	pcm->truncated = r.truncated;
	mp3_close(&r);
	if (e == TABBY_DECODE_OK)
		e = tabby_dec_out_finish(&o, pcm);
	else
		tabby_dec_out_release(&o);
	if (e != TABBY_DECODE_OK) {
		pcm->rate = 0;
		pcm->truncated = 0;
		return e;
	}
	pcm->format = TABBY_DECODE_FORMAT_MP3;
	pcm->codec = TABBY_DECODE_CODEC_MPEG;
	return TABBY_DECODE_OK;
}

int tabby_dec_mp3_scan_length(struct tabby_dec_src *src, uint64_t *frames, int *exact)
{
	struct mp3_scan s;
	int r = mp3_scan(src, &s, 0);

	if (r != TABBY_DECODE_OK)
		return r;
	*frames = mp3_walk_length(&s, src->c);
	*exact = s.walk_exact;
	return TABBY_DECODE_OK;
}
