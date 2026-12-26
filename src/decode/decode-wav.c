/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The RIFF WAVE reader for tabby_decode. */

/* Written from these public descriptions of the format:
 *
 * - IBM and Microsoft, "Multimedia Programming Interface and Data
 *   Specifications 1.0" (August 1991), the RIFF and WAVE chapters;
 * - Microsoft, "New Multimedia Data Types and Data Techniques", rev. 3.0
 *   (April 1994), which adds the smpl chunk;
 * - Microsoft, "Multiple Channel Audio Data and WAVE Files" (2017), for
 *   WAVE_FORMAT_EXTENSIBLE and its SubFormat GUIDs;
 * - P. Kabal's summary of all three, "Audio File Format Specifications:
 *   WAVE" (McGill University MMSP Lab), and the RecordingBlogs description
 *   of the smpl chunk.
 *
 * What it takes: PCM of 1 to 32 bits in 1- to 4-byte containers (1-8 bit
 * offset binary, wider two's complement, left-justified), IEEE float of 32
 * and 64 bits, G.711 A-law and mu-law, each either as a plain format tag or
 * inside WAVE_FORMAT_EXTENSIBLE. The first loop of a smpl chunk becomes the
 * loop points. RIFX (big-endian RIFF) and RF64 are recognised and refused.
 *
 * RIFF pads a chunk of odd length with a byte, which some old programs leave
 * out before the next chunk. A file that has no format or data when it's read
 * by the rule is read again allowing for that.
 *
 * Every chunk length is checked against what's left of the data before it's
 * used. A data chunk that claims more than is there is cut to what is there,
 * and the result is marked truncated. */

#include <string.h>

#include "decode-internal.h"

#define WAVE_FORMAT_PCM        0x0001
#define WAVE_FORMAT_IEEE_FLOAT 0x0003
#define WAVE_FORMAT_ALAW       0x0006
#define WAVE_FORMAT_MULAW      0x0007
#define WAVE_FORMAT_EXTENSIBLE 0xFFFE

/* The last 14 bytes of every KSDATAFORMAT_SUBTYPE_* GUID that stands for a
 * plain format tag: the tag is in the first two bytes, then these. */
static const uint8_t wav_guid_tail[14] = {
	0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
};

struct wav_scan {
	int codec, channels, bytes;  /* bytes: one sample's container */
	uint32_t rate;
	int have_fmt, have_data, truncated;
	int odd;                     /* a chunk of odd length has others after it */
	uint64_t data_off, data_len;
	int have_smpl;
	uint32_t loop_start, loop_last; /* loop_last is played too */
	int loop_type;
};

static int wav_parse_fmt(const uint8_t *p, uint32_t len, struct wav_scan *s)
{
	uint32_t tag = tabby_dec_le16(p), channels = tabby_dec_le16(p + 2), rate = tabby_dec_le32(p + 4);
	uint32_t align = tabby_dec_le16(p + 12), bits = tabby_dec_le16(p + 14), bytes;

	if (tag == WAVE_FORMAT_EXTENSIBLE) {
		/* cbSize, wValidBitsPerSample, dwChannelMask, SubFormat */
		if (len < 40 || tabby_dec_le16(p + 16) < 22)
			return TABBY_DECODE_ERR_CORRUPT;
		if (memcmp(p + 26, wav_guid_tail, sizeof(wav_guid_tail)))
			return TABBY_DECODE_ERR_UNSUPPORTED;
		tag = tabby_dec_le16(p + 24);
	}

	if (channels == 0 || rate == 0 || align == 0 || align % channels)
		return TABBY_DECODE_ERR_CORRUPT;
	if (channels > TABBY_DECODE_MAX_CHANNELS)
		return TABBY_DECODE_ERR_UNSUPPORTED;
	bytes = align / channels;

	switch (tag) {
	case WAVE_FORMAT_PCM:
		if (bits < 1 || bits > 32 || bytes > 4 || bytes < (bits + 7) / 8)
			return TABBY_DECODE_ERR_UNSUPPORTED;
		s->codec = (bytes == 1) ? TABBY_DECODE_CODEC_PCM_U8
			: (bytes == 2) ? TABBY_DECODE_CODEC_PCM_S16
			: (bytes == 3) ? TABBY_DECODE_CODEC_PCM_S24
			: TABBY_DECODE_CODEC_PCM_S32;
		break;
	case WAVE_FORMAT_IEEE_FLOAT:
		if (bits == 32 && bytes == 4)
			s->codec = TABBY_DECODE_CODEC_FLOAT32;
		else if (bits == 64 && bytes == 8)
			s->codec = TABBY_DECODE_CODEC_FLOAT64;
		else
			return TABBY_DECODE_ERR_UNSUPPORTED;
		break;
	case WAVE_FORMAT_ALAW:
	case WAVE_FORMAT_MULAW:
		if (bits != 8 || bytes != 1)
			return TABBY_DECODE_ERR_UNSUPPORTED;
		s->codec = (tag == WAVE_FORMAT_ALAW) ? TABBY_DECODE_CODEC_ALAW : TABBY_DECODE_CODEC_ULAW;
		break;
	default:
		return TABBY_DECODE_ERR_UNSUPPORTED;
	}

	s->channels = (int)channels;
	s->rate = rate;
	s->bytes = (int)bytes;
	return TABBY_DECODE_OK;
}

static void wav_parse_smpl(const uint8_t *p, uint32_t len, struct wav_scan *s)
{
	/* 36 bytes of header, then 24-byte loop records; only the first loop
	 * is used */
	if (len < 36 + 24 || tabby_dec_le32(p + 28) < 1)
		return;
	s->have_smpl = 1;
	s->loop_type = (int)(tabby_dec_le32(p + 36 + 4) & 0x7FFFFFFF);
	s->loop_start = tabby_dec_le32(p + 36 + 8);
	s->loop_last = tabby_dec_le32(p + 36 + 12);
}

static int wav_needed(const uint8_t *id)
{
	return !memcmp(id, "fmt ", 4) || !memcmp(id, "data", 4);
}

/* Whether the chunk after one of odd length, which ends at pos, starts right
 * there and not after a pad byte. The format and data chunks settle it, and
 * otherwise whether there's an id at pos: a pad byte is normally 0. */
static int wav_pad_missing(struct tabby_dec_src *src, uint64_t pos)
{
	size_t got, i;
	const uint8_t *d = tabby_dec_src_get(src, pos, 5, &got);

	if (got < 5 || wav_needed(d + 1))
		return 0;
	for (i = 0; i < 4; i++)
		if (d[i] < 0x20 || d[i] > 0x7E)
			return 0;
	return 1;
}

/* Reads the chunks. With loose set, a pad byte can be missing. */
static int wav_walk(struct tabby_dec_src *src, struct wav_scan *s, int loose)
{
	const uint64_t n = src->size;
	const uint8_t *d;
	uint32_t riff_size;
	uint64_t end = n, pos = 12;
	size_t got;
	int r;

	memset(s, 0, sizeof(*s));
	d = tabby_dec_src_get(src, 0, 12, &got);
	if (got < 12 || memcmp(d, "RIFF", 4))
		return TABBY_DECODE_ERR_UNSUPPORTED; /* RIFX or RF64 */

	/* A RIFF size that fits is used as the end of the file. One that
	 * doesn't, or a placeholder from a writer that never went back to fill
	 * it in, means the whole buffer. */
	riff_size = tabby_dec_le32(d + 4);
	if (riff_size >= 4 && (uint64_t)riff_size + 8 <= n)
		end = (uint64_t)riff_size + 8;

	while (end - pos >= 8) {
		const uint8_t *id;
		uint32_t len;
		uint64_t body, avail, step;

		id = tabby_dec_src_get(src, pos, 8, &got);
		if (got < 8)
			break;
		len = tabby_dec_le32(id + 4);
		body = pos + 8;
		avail = end - body;

		if (!memcmp(id, "fmt ", 4) && !s->have_fmt) {
			const uint8_t *p;

			if (len < 16 || len > avail)
				return TABBY_DECODE_ERR_CORRUPT;
			/* the parse reads at most 40 bytes */
			p = tabby_dec_src_get(src, body, len < 40 ? len : 40, &got);
			if (got < (len < 40 ? len : 40))
				return TABBY_DECODE_ERR_CORRUPT;
			r = wav_parse_fmt(p, len, s);
			if (r != TABBY_DECODE_OK)
				return r;
			s->have_fmt = 1;
		} else if (!memcmp(id, "data", 4) && !s->have_data) {
			s->have_data = 1;
			s->data_off = body;
			if ((len == 0 || len == 0xFFFFFFFFu) && (riff_size == 0 || riff_size == 0xFFFFFFFFu)) {
				/* streamed: the sizes were never written */
				s->data_len = avail;
			} else if (len > avail) {
				s->data_len = avail;
				s->truncated = 1;
			} else {
				s->data_len = len;
			}
		} else if (!memcmp(id, "smpl", 4) && !s->have_smpl && len <= avail) {
			/* the parse reads at most the header and one loop */
			const uint8_t *p = tabby_dec_src_get(src, body, len < 60 ? len : 60, &got);
			if (got == (len < 60 ? len : 60))
				wav_parse_smpl(p, len, s);
		}

		/* chunks are padded to an even length; the pad byte of the last
		 * chunk is sometimes missing */
		step = (uint64_t)len + (len & 1);
		if (step >= avail)
			break;
		if (len & 1) {
			s->odd = 1;
			if (loose && wav_pad_missing(src, body + len))
				step = len;
		}
		pos = body + step;
	}

	if (!s->have_fmt || !s->have_data)
		return TABBY_DECODE_ERR_CORRUPT;
	return TABBY_DECODE_OK;
}

/* The reading with every pad byte comes first and stands wherever it finds a
 * sound, even if a later chunk, such as a loop, is out of place in it. */
static int wav_scan(struct tabby_dec_src *src, struct wav_scan *s)
{
	int r = wav_walk(src, s, 0);

	if (r == TABBY_DECODE_ERR_CORRUPT && s->odd && !src->starved)
		r = wav_walk(src, s, 1);
	return r;
}

/* frames in the data chunk, and the loop clipped to them */
static int wav_frames(const struct wav_scan *s, const struct tabby_dec_ctx *c, uint32_t *frames,
	int *has_loop, uint32_t *loop_start, uint32_t *loop_end)
{
	const uint64_t frame_bytes = (uint64_t)s->bytes * s->channels;
	const uint64_t count = s->data_len / frame_bytes;

	if (count == 0)
		return TABBY_DECODE_ERR_EMPTY;
	if (count > c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;
	*frames = (uint32_t)count;

	*has_loop = 0;
	if (s->have_smpl && s->loop_start <= s->loop_last && s->loop_start < *frames) {
		uint64_t e = (uint64_t)s->loop_last + 1;
		*has_loop = 1;
		*loop_start = s->loop_start;
		*loop_end = (e > *frames) ? *frames : (uint32_t)e;
	}
	return TABBY_DECODE_OK;
}

/* ------------------------------------------------------------------------ */
/* uncompressed data, shared with the AU reader through tabby_dec_raw_* */

int tabby_dec_wav_probe(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	struct wav_scan s;
	int r = wav_scan(src, &s);

	if (r != TABBY_DECODE_OK)
		return r;
	r = wav_frames(&s, src->c, &info->frames, &info->has_loop, &info->loop_start, &info->loop_end);
	if (r != TABBY_DECODE_OK)
		return r;
	info->codec = s.codec;
	info->channels = s.channels;
	info->rate = s.rate;
	info->frames_exact = 1;
	info->loop_type = info->has_loop ? s.loop_type : 0;
	return TABBY_DECODE_OK;
}

int tabby_dec_wav_open(struct tabby_dec_reader *r)
{
	struct wav_scan s;
	uint32_t frames, loop_start = 0, loop_end = 0;
	int has_loop, e = wav_scan(&r->src, &s);

	if (e != TABBY_DECODE_OK)
		return e;
	e = wav_frames(&s, &r->c, &frames, &has_loop, &loop_start, &loop_end);
	if (e != TABBY_DECODE_OK)
		return e;
	e = tabby_dec_raw_open(r, s.data_off, frames, s.codec, s.bytes, s.channels, 0);
	if (e != TABBY_DECODE_OK)
		return e;
	r->rate = s.rate;
	r->has_loop = has_loop;
	r->loop_start = loop_start;
	r->loop_end = loop_end;
	r->loop_type = has_loop ? s.loop_type : 0;
	r->truncated = s.truncated;
	return TABBY_DECODE_OK;
}

int tabby_dec_wav_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm)
{
	struct tabby_dec_reader r;
	int e;

	memset(&r, 0, sizeof(r));
	r.c = *src->c;
	r.src = *src;
	r.src.c = &r.c;
	e = tabby_dec_wav_open(&r);
	if (e == TABBY_DECODE_OK)
		e = tabby_dec_raw_decode_all(&r, pcm);
	if (e != TABBY_DECODE_OK)
		return e;
	pcm->has_loop = r.has_loop;
	pcm->loop_start = (uint32_t)r.loop_start;
	pcm->loop_end = (uint32_t)r.loop_end;
	pcm->loop_type = r.loop_type;
	return TABBY_DECODE_OK;
}
