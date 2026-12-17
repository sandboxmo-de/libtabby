/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Sun/NeXT .au reader for tabby_decode. */

/* Written from these public descriptions of the format:
 *
 * - Sun Microsystems, au(4), "AU audio file format" (SunOS/Solaris manual),
 *   as summarised in the Wikipedia article "Au file format";
 * - P. Kabal's "Audio File Format Specifications: AU" (McGill University
 *   MMSP Lab).
 *
 * The header is six big-endian 32-bit words: ".snd", the offset of the
 * audio data, its size in bytes (0xFFFFFFFF if unknown), the encoding, the
 * sample rate and the channel count. Samples are big-endian and
 * interleaved. Encodings taken: 1 (8-bit G.711 mu-law), 2, 3, 4 and 5
 * (8-, 16-, 24- and 32-bit signed linear), 6 and 7 (32- and 64-bit IEEE
 * float) and 27 (8-bit G.711 A-law).
 *
 * The data offset should be at least 28 (a 4-byte annotation), but files
 * with 24 exist and are fine. A size larger than the data that's there is
 * cut to it, and the result is marked truncated. */

#include <string.h>

#include "decode-internal.h"

#define AU_HEADER 24
#define AU_UNKNOWN_SIZE 0xFFFFFFFFu

struct au_scan {
	int codec, channels, bytes;
	uint32_t rate;
	uint64_t data_off, data_len;
	int truncated;
};

static int au_scan(struct tabby_dec_src *src, struct au_scan *s)
{
	const uint64_t n = src->size;
	const uint8_t *d;
	uint32_t off, size, enc, rate, channels;
	size_t got;

	memset(s, 0, sizeof(*s));
	d = tabby_dec_src_get(src, 0, AU_HEADER, &got);
	if (got < AU_HEADER)
		return TABBY_DECODE_ERR_CORRUPT;
	off = tabby_dec_be32(d + 4);
	size = tabby_dec_be32(d + 8);
	enc = tabby_dec_be32(d + 12);
	rate = tabby_dec_be32(d + 16);
	channels = tabby_dec_be32(d + 20);

	if (off < AU_HEADER || off > n || rate == 0 || channels == 0)
		return TABBY_DECODE_ERR_CORRUPT;

	switch (enc) {
	case 1:  s->codec = TABBY_DECODE_CODEC_ULAW;    s->bytes = 1; break;
	case 2:  s->codec = TABBY_DECODE_CODEC_PCM_S8;  s->bytes = 1; break;
	case 3:  s->codec = TABBY_DECODE_CODEC_PCM_S16; s->bytes = 2; break;
	case 4:  s->codec = TABBY_DECODE_CODEC_PCM_S24; s->bytes = 3; break;
	case 5:  s->codec = TABBY_DECODE_CODEC_PCM_S32; s->bytes = 4; break;
	case 6:  s->codec = TABBY_DECODE_CODEC_FLOAT32; s->bytes = 4; break;
	case 7:  s->codec = TABBY_DECODE_CODEC_FLOAT64; s->bytes = 8; break;
	case 27: s->codec = TABBY_DECODE_CODEC_ALAW;    s->bytes = 1; break;
	default: return TABBY_DECODE_ERR_UNSUPPORTED;
	}
	if (channels > TABBY_DECODE_MAX_CHANNELS)
		return TABBY_DECODE_ERR_UNSUPPORTED;

	s->channels = (int)channels;
	s->rate = rate;
	s->data_off = off;
	s->data_len = n - off;
	if (size != AU_UNKNOWN_SIZE) {
		if (size > s->data_len)
			s->truncated = 1;
		else
			s->data_len = size;
	}
	return TABBY_DECODE_OK;
}

static int au_frames(const struct au_scan *s, const struct tabby_dec_ctx *c, uint32_t *frames)
{
	const uint64_t count = s->data_len / ((uint64_t)s->bytes * s->channels);

	if (count == 0)
		return TABBY_DECODE_ERR_EMPTY;
	if (count > c->max_frames)
		return TABBY_DECODE_ERR_TOO_LONG;
	*frames = (uint32_t)count;
	return TABBY_DECODE_OK;
}

int tabby_dec_au_probe(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	struct au_scan s;
	int r = au_scan(src, &s);

	if (r == TABBY_DECODE_OK)
		r = au_frames(&s, src->c, &info->frames);
	if (r != TABBY_DECODE_OK)
		return r;
	info->codec = s.codec;
	info->channels = s.channels;
	info->rate = s.rate;
	info->frames_exact = 1;
	return TABBY_DECODE_OK;
}

int tabby_dec_au_open(struct tabby_dec_reader *r)
{
	struct au_scan s;
	uint32_t frames;
	int e = au_scan(&r->src, &s);

	if (e == TABBY_DECODE_OK)
		e = au_frames(&s, &r->c, &frames);
	if (e == TABBY_DECODE_OK)
		e = tabby_dec_raw_open(r, s.data_off, frames, s.codec, s.bytes, s.channels, 1);
	if (e != TABBY_DECODE_OK)
		return e;
	r->rate = s.rate;
	r->truncated = s.truncated;
	return TABBY_DECODE_OK;
}

int tabby_dec_au_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm)
{
	struct tabby_dec_reader r;
	int e;

	memset(&r, 0, sizeof(r));
	r.c = *src->c;
	r.src = *src;
	r.src.c = &r.c;
	e = tabby_dec_au_open(&r);
	if (e == TABBY_DECODE_OK)
		e = tabby_dec_raw_decode_all(&r, pcm);
	return e;
}
