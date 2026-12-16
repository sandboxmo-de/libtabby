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

/* Checks the options and fills in c (decode.c) */
int tabby_dec_setup(const struct tabby_decode_options *user, struct tabby_dec_ctx *c);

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
	/* A caller's buffers of cap frames (tabby_decode_begin()): they never
	 * grow, and frames past cap are counted in `over` and dropped */
	int fixed;
	uint64_t over;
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
/* Appends n interleaved frames of 32-bit integers, left-justified: the
 * 16-bit output is the top 16 bits and the float output is the value over
 * 2^31 */
void tabby_dec_out_put_s32(struct tabby_dec_out *o, const int32_t *in, uint32_t n);
void tabby_dec_out_put_interleaved(struct tabby_dec_out *o, const float *in, const int16_t *s16in, uint32_t n, int rounding);
/* Hands the buffers to pcm, or frees them if no frames were written
 * (returning TABBY_DECODE_ERR_EMPTY) */
int tabby_dec_out_finish(struct tabby_dec_out *o, struct tabby_pcm *pcm);
void tabby_dec_out_release(struct tabby_dec_out *o);
/* An output into the caller's buffers (either may be NULL, not both) */
void tabby_dec_out_init_fixed(struct tabby_dec_out *o, const struct tabby_dec_ctx *c, int channels,
	int16_t *s16, float *f32, uint32_t cap);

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

/* ------------------------------------------------------------------------ */
/* where a reader's bytes come from */

/* A caller's read and seek functions (tabby_stream_io in tabby/stream.h has
 * the same shape) */
struct tabby_dec_io {
	size_t (*read)(void *user, void *buf, size_t size);
	int (*seek)(void *user, uint64_t offset);
	void *user;
};

/* The data a reader works on: either a block of memory, used in place, or
 * a caller's io read through a window buffer. Readers only ever ask for
 * byte ranges by offset, so the same reader code runs on both. */
struct tabby_dec_src {
	const struct tabby_dec_ctx *c;
	uint64_t size;            /* bytes of data; shrinks if a read comes up short */
	const uint8_t *mem;       /* the data, for a memory source */
	struct tabby_dec_io io;   /* otherwise these */
	uint8_t *buf;             /* the window */
	size_t cap;               /* its size */
	uint64_t win_off;         /* the offset of buf[0] in the data */
	size_t win_len;           /* bytes in the window */
	uint64_t io_pos;          /* where the io is, or UINT64_MAX if not known */
	uint64_t base;            /* io offsets are this much past the source's offsets */
	int short_read;           /* the io ended before size, or a seek failed */
	int nomem;                /* the window couldn't grow */
	/* A ring's io: a read of 0 or a failed seek means the bytes aren't
	 * there yet, not that the data ends. A request that can't be met sets
	 * starved instead of cutting the size. */
	int nonblocking;
	int starved;
};

/* the window an io source starts with, normally, and the most it grows to */
#define TABBY_DEC_SRC_WINDOW (64 * 1024)
#define TABBY_DEC_SRC_MAX_WINDOW (16 * 1024 * 1024)

void tabby_dec_src_memory(struct tabby_dec_src *s, const struct tabby_dec_ctx *c, const uint8_t *d, size_t n);
/* window is the buffer's starting size, at least 1 byte. Returns
 * TABBY_DECODE_ERR_NOMEM if the window can't be allocated. */
int tabby_dec_src_io(struct tabby_dec_src *s, const struct tabby_dec_ctx *c, const struct tabby_dec_io *io,
	uint64_t size, size_t window);
void tabby_dec_src_release(struct tabby_dec_src *s);
/* Makes the source start `skip` bytes later (a tag in front of the real
 * format); forgets the window */
void tabby_dec_src_skip(struct tabby_dec_src *s, uint64_t skip);
/* Forgets the window, so the next request reads from the io again */
void tabby_dec_src_forget(struct tabby_dec_src *s);

/* Bytes [off, off + want) of the data, or as many of them as there are:
 * stores the count in *got and returns a pointer that stays good until the
 * next call on the source. *got is short only at the end of the data (or
 * when an io window can't grow to want), and 0 past it. */
const uint8_t *tabby_dec_src_get(struct tabby_dec_src *s, uint64_t off, size_t want, size_t *got);

/* ------------------------------------------------------------------------ */
/* readers: one open file of any format, for tabby_decode() and the streams */

struct tabby_dec_reader;

/* What a format's reader does after opening. decode() appends the next
 * piece of audio to o (whose room it reserves itself, as tabby_decode()
 * grows its buffer), or only counts it if o is NULL, and sets r->done at
 * the end; a call may add nothing. seek() restarts the decoder so that the
 * next decode() starts exactly at output frame *at, which is at or before
 * target; the stream layer decodes and drops the rest. close() frees the
 * reader's state. */
struct tabby_dec_ops {
	int (*decode)(struct tabby_dec_reader *r, struct tabby_dec_out *o);
	int (*seek)(struct tabby_dec_reader *r, uint64_t target, uint64_t *at);
	void (*close)(struct tabby_dec_reader *r);
	/* Optional: once decoding has stopped, the length tabby_decode()
	 * would trim the output to, or UINT64_MAX for no trim (the MP3
	 * reader's end trim without a frame count in its tag) */
	uint64_t (*length)(struct tabby_dec_reader *r);
};

/* the uncompressed formats' position, kept in the reader */
struct tabby_dec_raw {
	uint64_t data_off;        /* where the samples start */
	uint32_t frames;
	uint32_t pos;             /* the next frame */
	int codec, bytes, big_endian;
};

struct tabby_dec_reader {
	struct tabby_dec_ctx c;
	struct tabby_dec_src src;
	const struct tabby_dec_ops *ops;
	void *state;
	int format, codec, channels;
	uint32_t rate;
	uint64_t frames;          /* the length as the probe reports it */
	int frames_exact;
	uint64_t limit;           /* frames past this are dropped; UINT64_MAX for none */
	int has_loop;
	uint64_t loop_start, loop_end;
	int loop_type;
	uint32_t block;           /* the most frames one decode() call adds */
	int done;                 /* decode() reached the end */
	int truncated;            /* the data ended before the file said it would */
	/* Set by the caller before opening: the reader will only run forward
	 * from the start, so it needn't prepare for seeking */
	int no_seek;
	/* Set by the caller before opening: the output has the header's
	 * channel count and can't change it (MP3 whose first frame differs
	 * ends there, marked truncated) */
	int fixed_channels;
	/* For a ring source: where the audio starts, and the most bytes past
	 * the next unread byte one decode() call can ask for */
	uint64_t audio_off;
	uint64_t lookahead;
	struct tabby_dec_raw raw;
};

/* The most a decode() call reads ahead when a reader doesn't say */
#define TABBY_DEC_LOOKAHEAD (64 * 1024)

/* The WAV and AU readers' shared part: samples of one of the PCM, float or
 * G.711 codecs, `bytes` each, starting at data_off. raw_open fills in r's
 * format fields; raw_decode_all decodes everything into pcm the way
 * tabby_decode() always has, in one conversion. */
int tabby_dec_raw_open(struct tabby_dec_reader *r, uint64_t data_off, uint32_t frames, int codec,
	int bytes, int channels, int big_endian);
int tabby_dec_raw_decode_all(struct tabby_dec_reader *r, struct tabby_pcm *pcm);

/* The format of the data at the start of src. A leading ID3v2 tag in front
 * of anything but MP3 is skipped with tabby_dec_src_skip(); the MP3 reader
 * reads its tags itself, so an MP3 source is left as it is. */
int tabby_dec_detect(struct tabby_dec_src *src);

/* tabby_decode_probe() on any source */
int tabby_dec_probe_src(struct tabby_dec_src *src, struct tabby_decode_info *info);

/* Detects the format in r->src and opens its reader; r->c and r->src are
 * set up, and r->no_seek and r->fixed_channels set, by the caller. On
 * failure r->ops is NULL and nothing is left allocated but the source. */
int tabby_dec_reader_open(struct tabby_dec_reader *r, int index);

/* The MP3 frame walk on its own (decode-mp3.c) */
int tabby_dec_mp3_scan_length(struct tabby_dec_src *src, uint64_t *frames, int *exact);

/* The readers' open calls: they read the headers through r->src (set up,
 * with r->c, by the caller) and fill in the rest of r. On failure they free
 * what they allocated. `index` asks for what seeking needs (the MP3 frame
 * walk keeps every 16th frame's offset); tabby_decode() doesn't. */
int tabby_dec_wav_open(struct tabby_dec_reader *r);
int tabby_dec_au_open(struct tabby_dec_reader *r);
int tabby_dec_mp3_open(struct tabby_dec_reader *r, int index);
int tabby_dec_vorbis_open(struct tabby_dec_reader *r);
int tabby_dec_flac_open(struct tabby_dec_reader *r);

/* The readers. probe fills info (already zeroed); decode fills pcm
 * (already zeroed) and frees everything it allocated on failure. Both run
 * the same open and decode steps as the streams. */
int tabby_dec_wav_probe(struct tabby_dec_src *src, struct tabby_decode_info *info);
int tabby_dec_wav_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm);
int tabby_dec_au_probe(struct tabby_dec_src *src, struct tabby_decode_info *info);
int tabby_dec_au_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm);
int tabby_dec_mp3_detect(struct tabby_dec_src *src);
int tabby_dec_mp3_probe(struct tabby_dec_src *src, struct tabby_decode_info *info);
int tabby_dec_mp3_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm);
int tabby_dec_vorbis_probe(struct tabby_dec_src *src, struct tabby_decode_info *info);
int tabby_dec_vorbis_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm);
int tabby_dec_flac_probe(struct tabby_dec_src *src, struct tabby_decode_info *info);
int tabby_dec_flac_decode(struct tabby_dec_src *src, struct tabby_pcm *pcm);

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
