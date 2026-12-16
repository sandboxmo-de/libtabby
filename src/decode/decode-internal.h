/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Shared parts of the tabby_decode format readers. */

#ifndef TABBY_DECODE_INTERNAL_H_
#define TABBY_DECODE_INTERNAL_H_

#include "tabby/config.h"
#include "tabby/decode.h"

/* The options after checking, with the allocator filled in */
struct tabby_dec_ctx {
	struct tabby_decode_allocator a;
	unsigned outputs;
	int rounding;
	int mp3_trim;
	uint32_t max_frames;
};

/* malloc() and free(), in their own object so that the readers themselves
 * never refer to the libc heap (decode-libc.c) */
const struct tabby_decode_allocator *tabby_dec_libc_allocator(void);

void *tabby_dec_alloc(const struct tabby_dec_ctx *c, size_t size);
void tabby_dec_free(const struct tabby_dec_ctx *c, void *p, size_t size);

/* The growing output of one decode */
struct tabby_dec_out {
	const struct tabby_dec_ctx *c;
	int channels;
	uint32_t frames;  /* written so far */
	uint32_t cap;     /* room for this many */
	int16_t *s16;
	float *f32;
	size_t s16_bytes, f32_bytes;
};

void tabby_dec_out_init(struct tabby_dec_out *o, const struct tabby_dec_ctx *c, int channels);
/* Makes room for at least `frames` frames in total. Returns
 * TABBY_DECODE_ERR_TOO_LONG past max_frames, _ERR_NOMEM if the allocator
 * fails; the buffers already there stay valid either way. With `exact` the
 * room is exactly `frames`, otherwise it grows by doubling. */
int tabby_dec_out_reserve(struct tabby_dec_out *o, uint32_t frames, int exact);
/* Appends n frames of planar float (one pointer per channel) with the
 * given float-to-16-bit rule; the room must be there already */
void tabby_dec_out_put_planar(struct tabby_dec_out *o, float *const *in, uint32_t n, int rounding);
/* Appends n interleaved float frames; s16 comes from s16in if given,
 * otherwise from the rounding rule */
void tabby_dec_out_put_interleaved(struct tabby_dec_out *o, const float *in, const int16_t *s16in, uint32_t n, int rounding);
/* Hands the buffers to pcm, or frees them if no frames were written
 * (returning TABBY_DECODE_ERR_EMPTY) */
int tabby_dec_out_finish(struct tabby_dec_out *o, struct tabby_pcm *pcm);
void tabby_dec_out_release(struct tabby_dec_out *o);

/* Converts frames of uncompressed samples to the output. codec is one of
 * the PCM, float and G.711 codecs, bytes the size of one sample in the
 * file (container), big_endian the byte order. The room must be there. */
void tabby_dec_out_put_raw(struct tabby_dec_out *o, const uint8_t *src, uint32_t frames,
	int codec, int bytes, int big_endian, int rounding);

int16_t tabby_dec_float_to_s16(float x, int rounding);
int16_t tabby_dec_ulaw_to_s16(uint8_t u);
int16_t tabby_dec_alaw_to_s16(uint8_t a);

/* little- and big-endian reads; the caller checks the bounds */
static inline uint32_t tabby_dec_le16(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8); }
static inline uint32_t tabby_dec_le32(const uint8_t *p)
{
	return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint32_t tabby_dec_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The readers. probe fills info (already zeroed); decode fills pcm
 * (already zeroed) and frees everything it allocated on failure. */
int tabby_dec_wav_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info);
int tabby_dec_wav_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm);
int tabby_dec_au_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info);
int tabby_dec_au_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm);
int tabby_dec_mp3_detect(const uint8_t *d, size_t n);
int tabby_dec_mp3_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info);
int tabby_dec_mp3_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm);
int tabby_dec_vorbis_probe(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_decode_info *info);
int tabby_dec_vorbis_decode(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm);

/* The same decoders without detection, tags or trimming, for a module
 * loader's compressed samples (MO3 keeps whole MP3 and Vorbis streams).
 *
 * mp3_decode_raw decodes every frame minimp3 finds in the data, as s16
 * only if the context asks for that, and fails with TABBY_DECODE_ERR_EMPTY
 * if there are none.
 *
 * vorbis_decode_raw opens the stream from `head` if given, otherwise from
 * the start of `d`, and hands each decoded block to put(), which returns
 * TABBY_DECODE_OK to go on or 1 to stop. It returns TABBY_DECODE_OK if the
 * stream opened, however the decoding ended. */
int tabby_dec_mp3_decode_raw(const uint8_t *d, size_t n, const struct tabby_dec_ctx *c, struct tabby_pcm *pcm);
int tabby_dec_vorbis_decode_raw(const uint8_t *head, size_t head_len, const uint8_t *d, size_t n,
	const struct tabby_dec_ctx *c, int (*put)(void *user, float **out, int channels, int frames), void *user);
/* the 8-bit form of TABBY_DECODE_ROUND_HALF_AWAY: clamp, round x * 128 */
int8_t tabby_dec_float_to_s8(float x);

#endif /* TABBY_DECODE_INTERNAL_H_ */
