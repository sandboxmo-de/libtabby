/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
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
static size_t mp3_skip_tags(const uint8_t *d, size_t n)
{
	size_t pos = 0;

	while (n - pos >= 10 && !memcmp(d + pos, "ID3", 3) && d[pos + 3] != 0xFF && d[pos + 4] != 0xFF
	       && !((d[pos + 6] | d[pos + 7] | d[pos + 8] | d[pos + 9]) & 0x80)) {
		uint64_t size = ((uint32_t)d[pos + 6] << 21) | ((uint32_t)d[pos + 7] << 14)
			| ((uint32_t)d[pos + 8] << 7) | d[pos + 9];

		size += 10;
		if (d[pos + 5] & 0x10)
			size += 10; /* footer */
		if (size > n - pos)
			return n;
		pos += (size_t)size;
	}
	while (pos < n && d[pos] == 0)
		pos++;
	return pos;
}

/* the end of the audio: before an ID3v1 tag if there is one */
static size_t mp3_audio_end(const uint8_t *d, size_t n, size_t start)
{
	if (n - start >= 128 && !memcmp(d + n - 128, "TAG", 3))
		return n - 128;
	return n;
}

int tabby_dec_mp3_detect(const uint8_t *d, size_t n)
{
	const int tagged = (n >= 10 && !memcmp(d, "ID3", 3));
	const size_t pos = tagged ? mp3_skip_tags(d, n) : 0;
	struct mp3_hdr a, b;

	if (n - pos < 4 || !mp3_parse_header(d + pos, &a))
		return 0;
	if (tagged)
		return 1;
	/* Plain frame sync turns up in random data often enough, so without a
	 * tag the next frame has to be there too, unless the data ends first */
	if (!a.bytes)
		return 0;
	if (n - pos < (size_t)a.bytes + 4)
		return n - pos >= a.bytes;
	return mp3_parse_header(d + pos + a.bytes, &b) && mp3_same_stream(&a, &b);
}

/* ------------------------------------------------------------------------ */
/* the stream as a whole */

struct mp3_scan {
	struct mp3_hdr first;
	size_t start, end;     /* the frames lie in [start, end) */
	uint32_t frames;       /* MPEG frames counted by walking the headers */
	int walk_exact;        /* every frame header followed the last to the end */
	int cut;               /* the last frame runs past the end of the data */
	int info_frame;        /* the first frame is a Xing/Info frame */
	int lame;              /* and it has a LAME extension */
	uint32_t delay, padding;
	uint32_t tag_frames;   /* the frame count in the Xing/Info tag, 0 if none */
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

static int mp3_scan(const uint8_t *d, size_t n, struct mp3_scan *s)
{
	struct mp3_hdr h;
	size_t pos;

	memset(s, 0, sizeof(*s));
	s->start = mp3_skip_tags(d, n);
	if (n - s->start < 4 || !mp3_parse_header(d + s->start, &s->first))
		return TABBY_DECODE_ERR_CORRUPT;
	s->end = mp3_audio_end(d, n, s->start);

	if (s->first.bytes)
		mp3_read_info_frame(d + s->start, &s->first,
			(s->end - s->start < s->first.bytes) ? s->end - s->start : s->first.bytes, s);

	s->walk_exact = 1;
	pos = s->start;
	while (s->end - pos >= 4) {
		if (!mp3_parse_header(d + pos, &h) || !mp3_same_stream(&h, &s->first) || !h.bytes) {
			s->walk_exact = 0;
			break;
		}
		if (h.bytes > s->end - pos) {
			s->cut = 1;
			s->walk_exact = 0;
			break;
		}
		pos += h.bytes;
		if (s->frames == UINT32_MAX)
			break;
		s->frames++;
	}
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

int tabby_dec_mp3_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info)
{
	struct mp3_scan s;
	uint64_t frames, skip, keep;
	int r = mp3_scan(d, n, &s);

	if (r != TABBY_DECODE_OK)
		return r;

	frames = s.frames;
	if (c->mp3_trim && s.info_frame && frames)
		frames--;
	mp3_trim(&s, c, frames * s.first.samples, &skip, &keep);
	if (keep > c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;

	info->codec = TABBY_DECODE_CODEC_MPEG;
	info->channels = s.first.channels;
	info->rate = s.first.rate;
	info->frames = (uint32_t)keep;
	info->frames_exact = s.walk_exact;
	return TABBY_DECODE_OK;
}

/* one block for the decoder state and a frame of samples */
struct mp3_work {
	mp3dec_t dec;
	float f[MINIMP3_MAX_SAMPLES_PER_FRAME];
	int16_t s[MINIMP3_MAX_SAMPLES_PER_FRAME];
};

/* The frame loop: decodes the frames in [start, end) into o, which starts
 * empty. A frame starting at drop_at (SIZE_MAX for none) is decoded but
 * left out, and the first `skip` samples after that are dropped. It stops
 * at the end, at a frame it can't find, or where the channels or rate
 * change (setting *truncated). */
static int mp3_run(const uint8_t *d, size_t start, size_t end, const struct tabby_dec_ctx *c,
	struct tabby_dec_out *o, size_t drop_at, uint64_t skip, uint64_t *decoded, uint32_t *rate, int *truncated)
{
	struct mp3_work *w;
	mp3dec_frame_info_t fi;
	size_t pos = start;
	uint64_t skipped = 0;
	int r, channels = 0, first = 1;

	*decoded = 0;
	*rate = 0;
	*truncated = 0;
	w = tabby_dec_alloc(c, sizeof(*w));
	if (!w)
		return TABBY_DECODE_ERR_NOMEM;
	mp3dec_init(&w->dec);

	while (pos < end) {
		const int chunk = (end - pos > INT_MAX) ? INT_MAX : (int)(end - pos);
		int samples;
		uint32_t take;
		const float *src;

		memset(&fi, 0, sizeof(fi));
		samples = mp3dec_decode_frame(&w->dec, d + pos, chunk, w->f, &fi);
		if (fi.frame_bytes <= 0 || fi.frame_bytes > chunk)
			break;
		pos += (size_t)fi.frame_bytes;
		if (!fi.hz)
			continue; /* skipped data without finding a frame */

		if (!channels) {
			if (fi.channels < 1 || fi.channels > 2)
				break;
			channels = fi.channels;
			*rate = (uint32_t)fi.hz;
			o->channels = channels;
		} else if (fi.channels != channels || (uint32_t)fi.hz != *rate) {
			*truncated = 1;
			break;
		}

		if (first) {
			first = 0;
			if (pos - fi.frame_bytes + fi.frame_offset == drop_at)
				continue;
		}
		if (samples <= 0)
			continue;

		*decoded += (uint64_t)samples;
		src = w->f;
		take = (uint32_t)samples;
		if (skipped < skip) {
			const uint64_t drop = (skip - skipped < take) ? skip - skipped : take;
			skipped += drop;
			take -= (uint32_t)drop;
			src += (size_t)drop * channels;
		}
		if (!take)
			continue;

		if ((uint64_t)o->frames + take > c->max_frames)
			r = TABBY_DECODE_ERR_TOO_LONG;
		else
			r = tabby_dec_out_reserve(o, o->frames + take, 0);
		if (r != TABBY_DECODE_OK) {
			tabby_dec_free(c, w, sizeof(*w));
			return r;
		}
		mp3dec_f32_to_s16(src, w->s, (int)(take * channels));
		tabby_dec_out_put_interleaved(o, src, w->s, take, c->rounding);
	}
	tabby_dec_free(c, w, sizeof(*w));
	return TABBY_DECODE_OK;
}

int tabby_dec_mp3_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm)
{
	struct mp3_scan s;
	struct tabby_dec_out o;
	uint64_t decoded, skip, keep;
	uint32_t rate;
	int r, truncated;

	r = mp3_scan(d, n, &s);
	if (r != TABBY_DECODE_OK)
		return r;

	tabby_dec_out_init(&o, c, s.first.channels);
	mp3_trim(&s, c, UINT64_MAX, &skip, &keep);
	r = mp3_run(d, s.start, s.end, c, &o, (c->mp3_trim && s.info_frame) ? s.start : SIZE_MAX,
		skip, &decoded, &rate, &truncated);
	if (r != TABBY_DECODE_OK) {
		tabby_dec_out_release(&o);
		return r;
	}

	/* the end trim needs the decoded length */
	mp3_trim(&s, c, decoded, &skip, &keep);
	if (o.frames > keep)
		o.frames = (uint32_t)keep;

	r = tabby_dec_out_finish(&o, pcm);
	if (r != TABBY_DECODE_OK)
		return r;
	pcm->codec = TABBY_DECODE_CODEC_MPEG;
	pcm->rate = rate;
	pcm->truncated = truncated || s.cut;
	return TABBY_DECODE_OK;
}

int tabby_dec_mp3_decode_raw(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm)
{
	struct tabby_dec_out o;
	uint64_t decoded;
	uint32_t rate;
	int r, truncated;

	tabby_dec_out_init(&o, c, 1);
	r = mp3_run(d, 0, n, c, &o, SIZE_MAX, 0, &decoded, &rate, &truncated);
	if (r == TABBY_DECODE_OK)
		r = tabby_dec_out_finish(&o, pcm);
	else
		tabby_dec_out_release(&o);
	if (r != TABBY_DECODE_OK)
		return r;
	pcm->format = TABBY_DECODE_FORMAT_MP3;
	pcm->codec = TABBY_DECODE_CODEC_MPEG;
	pcm->rate = rate;
	pcm->truncated = truncated;
	return TABBY_DECODE_OK;
}
