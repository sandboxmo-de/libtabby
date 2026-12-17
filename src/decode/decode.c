/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Decoding WAV, AU, MP3, Ogg Vorbis and FLAC files to PCM: the public calls and
 * format detection.
 *
 * TABBY_DECODERS (tabby/config.h) picks the readers. A file in a format the
 * build left out is still recognised where its magic bytes allow, and comes
 * back as TABBY_DECODE_ERR_UNSUPPORTED. */

#include <string.h>

#include "decode-internal.h"

/* The CMake build compiles only the readers its options ask for. */
#if defined(TABBY_BUILD_DECODERS) && ((TABBY_DECODERS) & ~(TABBY_BUILD_DECODERS))
#error "TABBY_DECODERS names a reader this build doesn't compile; check the TABBY_DECODE_* options"
#endif

/* ------------------------------------------------------------------------ */
/* the public calls */

void tabby_decode_options_default(struct tabby_decode_options *opt)
{
	if (!opt)
		return;
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->outputs = TABBY_DECODE_OUTPUT_S16;
	opt->rounding = TABBY_DECODE_ROUND_HALF_AWAY;
	opt->mp3_trim = 1;
	opt->max_frames = TABBY_DECODE_MAX_FRAMES;
	opt->allocator = NULL;
}

int tabby_dec_setup(const struct tabby_decode_options *user, struct tabby_dec_ctx *c)
{
	struct tabby_decode_options opt;

	tabby_decode_options_default(&opt);
	if (user) {
		if (user->size < sizeof(size_t) || user->size > sizeof(opt))
			return TABBY_DECODE_ERR_ARGUMENT;
		memcpy(&opt, user, user->size);
		opt.size = sizeof(opt);
	}

	if (!opt.outputs || (opt.outputs & ~(unsigned)(TABBY_DECODE_OUTPUT_S16 | TABBY_DECODE_OUTPUT_F32)))
		return TABBY_DECODE_ERR_ARGUMENT;
	if (opt.rounding != TABBY_DECODE_ROUND_HALF_AWAY && opt.rounding != TABBY_DECODE_ROUND_HALF_EVEN)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (opt.max_frames < 1 || opt.max_frames > TABBY_DECODE_MAX_FRAMES)
		return TABBY_DECODE_ERR_ARGUMENT;
	if (opt.allocator && (!opt.allocator->alloc || !opt.allocator->free))
		return TABBY_DECODE_ERR_ARGUMENT;

	c->a = opt.allocator ? *opt.allocator : *tabby_dec_libc_allocator();
	c->outputs = opt.outputs;
	c->rounding = opt.rounding;
	c->mp3_trim = opt.mp3_trim ? 1 : 0;
	c->max_frames = opt.max_frames;
	return TABBY_DECODE_OK;
}

/* The format named by the magic bytes at the start of d, or UNKNOWN */
static int detect_magic(const uint8_t *d, size_t n)
{
	if (n >= 12 && (!memcmp(d, "RIFF", 4) || !memcmp(d, "RIFX", 4) || !memcmp(d, "RF64", 4))
	    && !memcmp(d + 8, "WAVE", 4))
		return TABBY_DECODE_FORMAT_WAV;
	if (n >= 4 && !memcmp(d, ".snd", 4))
		return TABBY_DECODE_FORMAT_AU;
	if (n >= 4 && !memcmp(d, "OggS", 4))
		return TABBY_DECODE_FORMAT_VORBIS;
	if (n >= 4 && !memcmp(d, "fLaC", 4))
		return TABBY_DECODE_FORMAT_FLAC;
	return TABBY_DECODE_FORMAT_UNKNOWN;
}

/* The length of an ID3v2 tag at the start of the data: a 10-byte header
 * whose last four bytes are a synchsafe size, plus a 10-byte footer when
 * flag bit 4 is set (ID3v2.4.0 structure, section 3). 0 if there's no
 * tag or it runs past the data. */
static uint64_t id3v2_length(struct tabby_dec_src *src)
{
	size_t n;
	const uint8_t *d = tabby_dec_src_get(src, 0, 10, &n);
	uint64_t len;

	if (n < 10 || memcmp(d, "ID3", 3) || d[3] == 0xFF || d[4] == 0xFF
	    || ((d[6] | d[7] | d[8] | d[9]) & 0x80))
		return 0;
	len = 10 + (((uint32_t)d[6] << 21) | ((uint32_t)d[7] << 14) | ((uint32_t)d[8] << 7) | d[9]);
	if (d[5] & 0x10)
		len += 10;
	return len < src->size ? len : 0;
}

int tabby_dec_detect(struct tabby_dec_src *src)
{
	size_t n;
	const uint8_t *d;
	const uint64_t tag = id3v2_length(src);

	/* A tag in front of another format: the reader for that format sees
	 * the data from the end of the tag on. Anything else behind a tag is
	 * left to the MP3 reader, which skips its own tags. */
	if (tag) {
		int format;

		d = tabby_dec_src_get(src, tag, 12, &n);
		format = detect_magic(d, n);
		if (format != TABBY_DECODE_FORMAT_UNKNOWN) {
			tabby_dec_src_skip(src, tag);
			return format;
		}
	}

	d = tabby_dec_src_get(src, 0, 12, &n);
	{
		const int format = detect_magic(d, n);

		if (format != TABBY_DECODE_FORMAT_UNKNOWN)
			return format;
	}
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	if (tabby_dec_mp3_detect(src))
		return TABBY_DECODE_FORMAT_MP3;
#else
	/* Without the MP3 reader only a leading ID3v2 tag can be recognised;
	 * bare frames come back as an unknown format. */
	if (n >= 3 && !memcmp(d, "ID3", 3))
		return TABBY_DECODE_FORMAT_MP3;
#endif
	return TABBY_DECODE_FORMAT_UNKNOWN;
}

int tabby_dec_probe_src(struct tabby_dec_src *src, struct tabby_decode_info *info)
{
	int r;
	const int format = tabby_dec_detect(src);

	switch (format) {
#if TABBY_HAS_DECODER(TABBY_DEC_WAV)
	case TABBY_DECODE_FORMAT_WAV:    r = tabby_dec_wav_probe(src, info); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_AU)
	case TABBY_DECODE_FORMAT_AU:     r = tabby_dec_au_probe(src, info); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	case TABBY_DECODE_FORMAT_MP3:    r = tabby_dec_mp3_probe(src, info); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
	case TABBY_DECODE_FORMAT_VORBIS: r = tabby_dec_vorbis_probe(src, info); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_FLAC)
	case TABBY_DECODE_FORMAT_FLAC:   r = tabby_dec_flac_probe(src, info); break;
#endif
	case TABBY_DECODE_FORMAT_UNKNOWN: r = TABBY_DECODE_ERR_FORMAT; break;
	default:                         r = TABBY_DECODE_ERR_UNSUPPORTED; break;
	}
	if (r != TABBY_DECODE_OK) {
		memset(info, 0, sizeof(*info));
		return r;
	}
	info->format = format;
	return TABBY_DECODE_OK;
}

int tabby_dec_reader_open(struct tabby_dec_reader *r, int index)
{
	int e;
	const int format = tabby_dec_detect(&r->src);

	switch (format) {
#if TABBY_HAS_DECODER(TABBY_DEC_WAV)
	case TABBY_DECODE_FORMAT_WAV:    e = tabby_dec_wav_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_AU)
	case TABBY_DECODE_FORMAT_AU:     e = tabby_dec_au_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	case TABBY_DECODE_FORMAT_MP3:    e = tabby_dec_mp3_open(r, index); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
	case TABBY_DECODE_FORMAT_VORBIS: e = tabby_dec_vorbis_open(r); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_FLAC)
	case TABBY_DECODE_FORMAT_FLAC:   e = tabby_dec_flac_open(r); break;
#endif
	case TABBY_DECODE_FORMAT_UNKNOWN: e = TABBY_DECODE_ERR_FORMAT; break;
	default:                         e = TABBY_DECODE_ERR_UNSUPPORTED; break;
	}
	if (e != TABBY_DECODE_OK) {
		r->ops = NULL;
		return e;
	}
	r->format = format;
	return TABBY_DECODE_OK;
}

int tabby_decode_probe(const void *data, size_t size,
	const struct tabby_decode_options *opt, struct tabby_decode_info *info)
{
	struct tabby_dec_ctx c;
	struct tabby_dec_src src;
	int r;

	if (info)
		memset(info, 0, sizeof(*info));
	if (!data || !info)
		return TABBY_DECODE_ERR_ARGUMENT;
	r = tabby_dec_setup(opt, &c);
	if (r != TABBY_DECODE_OK)
		return r;
	tabby_dec_src_memory(&src, &c, data, size);
	return tabby_dec_probe_src(&src, info);
}

int tabby_decode(const void *data, size_t size,
	const struct tabby_decode_options *opt, struct tabby_pcm *out)
{
	struct tabby_dec_ctx c;
	struct tabby_dec_src src;
	int r, format;

	if (out)
		memset(out, 0, sizeof(*out));
	if (!data || !out)
		return TABBY_DECODE_ERR_ARGUMENT;
	r = tabby_dec_setup(opt, &c);
	if (r != TABBY_DECODE_OK)
		return r;
	tabby_dec_src_memory(&src, &c, data, size);

	format = tabby_dec_detect(&src);
	switch (format) {
#if TABBY_HAS_DECODER(TABBY_DEC_WAV)
	case TABBY_DECODE_FORMAT_WAV:    r = tabby_dec_wav_decode(&src, out); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_AU)
	case TABBY_DECODE_FORMAT_AU:     r = tabby_dec_au_decode(&src, out); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_MP3)
	case TABBY_DECODE_FORMAT_MP3:    r = tabby_dec_mp3_decode(&src, out); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_VORBIS)
	case TABBY_DECODE_FORMAT_VORBIS: r = tabby_dec_vorbis_decode(&src, out); break;
#endif
#if TABBY_HAS_DECODER(TABBY_DEC_FLAC)
	case TABBY_DECODE_FORMAT_FLAC:   r = tabby_dec_flac_decode(&src, out); break;
#endif
	case TABBY_DECODE_FORMAT_UNKNOWN: r = TABBY_DECODE_ERR_FORMAT; break;
	default:                         r = TABBY_DECODE_ERR_UNSUPPORTED; break;
	}
	if (r != TABBY_DECODE_OK) {
		/* the readers free their own buffers on failure */
		memset(out, 0, sizeof(*out));
		return r;
	}
	out->format = format;
	return TABBY_DECODE_OK;
}

void tabby_decode_free(struct tabby_pcm *pcm)
{
	if (!pcm)
		return;
	if (pcm->alloc_.free) {
		if (pcm->s16)
			pcm->alloc_.free(pcm->alloc_.user, pcm->s16, pcm->s16_bytes_);
		if (pcm->f32)
			pcm->alloc_.free(pcm->alloc_.user, pcm->f32, pcm->f32_bytes_);
	}
	memset(pcm, 0, sizeof(*pcm));
}

const char *tabby_decode_error_string(int error)
{
	switch (error) {
	case TABBY_DECODE_OK: return "no error";
	case TABBY_DECODE_ERR_ARGUMENT: return "invalid argument";
	case TABBY_DECODE_ERR_NOMEM: return "out of memory";
	case TABBY_DECODE_ERR_FORMAT: return "unknown file format";
	case TABBY_DECODE_ERR_UNSUPPORTED: return "unsupported encoding";
	case TABBY_DECODE_ERR_CORRUPT: return "damaged file";
	case TABBY_DECODE_ERR_TOO_LONG: return "too many frames";
	case TABBY_DECODE_ERR_EMPTY: return "no audio in the file";
	default: return "unknown error";
	}
}

const char *tabby_decode_format_name(int format)
{
	switch (format) {
	case TABBY_DECODE_FORMAT_WAV:    return "WAV";
	case TABBY_DECODE_FORMAT_AU:     return "AU";
	case TABBY_DECODE_FORMAT_MP3:    return "MP3";
	case TABBY_DECODE_FORMAT_VORBIS: return "Vorbis";
	case TABBY_DECODE_FORMAT_FLAC:   return "FLAC";
	default:                         return "unknown";
	}
}
