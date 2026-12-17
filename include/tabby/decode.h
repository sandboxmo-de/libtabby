/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Decoding WAV, AU, MP3, Ogg Vorbis and FLAC files to PCM. */

#ifndef TABBY_DECODE_H_
#define TABBY_DECODE_H_

/* Turns a whole sound file held in memory into interleaved PCM. The format
 * comes from the data itself (RIFF/WAVE, Sun/NeXT .snd, an ID3 tag or MPEG
 * frame sync, OggS, fLaC), never from a file name. The result is 16-bit signed
 * samples in the machine's byte order, which is what
 * tabby_sfx_sound_from_pcm() takes, and 32-bit float samples if asked for.
 *
 * There's no global state. Every allocation goes through the allocator in
 * the options, or through malloc() and free() if there isn't one, and
 * separate calls can run on separate threads. docs/decode-api.md has the
 * details, including the conversion rules. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes. Every call returns TABBY_DECODE_OK or one of the negative
 * values. */
enum {
	TABBY_DECODE_OK = 0,
	TABBY_DECODE_ERR_ARGUMENT = -1,    /* NULL pointer or bad option */
	TABBY_DECODE_ERR_NOMEM = -2,       /* the allocator returned NULL */
	TABBY_DECODE_ERR_FORMAT = -3,      /* not a format this code knows */
	TABBY_DECODE_ERR_UNSUPPORTED = -4, /* a known container with an encoding it can't decode */
	TABBY_DECODE_ERR_CORRUPT = -5,     /* a header that's cut short or makes no sense */
	TABBY_DECODE_ERR_TOO_LONG = -6,    /* more frames than options.max_frames */
	TABBY_DECODE_ERR_EMPTY = -7,       /* a valid file with no audio in it */
};

/* A fixed, human-readable description of a return code ("no error",
 * "out of memory", ...), or "unknown error" for any other value. The strings
 * are static. The stream calls return these codes too. */
const char *tabby_decode_error_string(int error);

enum tabby_decode_format {
	TABBY_DECODE_FORMAT_UNKNOWN = 0,
	TABBY_DECODE_FORMAT_WAV,
	TABBY_DECODE_FORMAT_AU,
	TABBY_DECODE_FORMAT_MP3,
	TABBY_DECODE_FORMAT_VORBIS,
	TABBY_DECODE_FORMAT_FLAC,
};

/* How the samples are stored in the file */
enum tabby_decode_codec {
	TABBY_DECODE_CODEC_NONE = 0,
	TABBY_DECODE_CODEC_PCM_U8,  /* WAV 1-8 bit, offset binary */
	TABBY_DECODE_CODEC_PCM_S8,  /* AU encoding 2 */
	TABBY_DECODE_CODEC_PCM_S16,
	TABBY_DECODE_CODEC_PCM_S24,
	TABBY_DECODE_CODEC_PCM_S32,
	TABBY_DECODE_CODEC_FLOAT32,
	TABBY_DECODE_CODEC_FLOAT64,
	TABBY_DECODE_CODEC_ULAW,    /* G.711 mu-law */
	TABBY_DECODE_CODEC_ALAW,    /* G.711 A-law */
	TABBY_DECODE_CODEC_MPEG,    /* MPEG-1/2/2.5 layer I, II or III */
	TABBY_DECODE_CODEC_VORBIS,
	TABBY_DECODE_CODEC_FLAC,    /* any FLAC bit depth from 4 to 32 */
};

/* What to do with a float sample when it becomes 16-bit. Both clamp to
 * -32768..32767 and turn NaN into 0. They differ only on values exactly
 * halfway between two integers after scaling by 32768. */
enum tabby_decode_rounding {
	TABBY_DECODE_ROUND_HALF_AWAY = 0, /* clamp to [-1, 1] first, as libopenmpt */
	TABBY_DECODE_ROUND_HALF_EVEN = 1, /* as BASS */
};

/* Bits for tabby_decode_options.outputs */
#define TABBY_DECODE_OUTPUT_S16 0x1
#define TABBY_DECODE_OUTPUT_F32 0x2

#define TABBY_DECODE_MAX_FRAMES 0x7FFFFFFFu
#define TABBY_DECODE_MAX_CHANNELS 64

/* A caller's allocator. free() gets the size that was asked for. alloc()
 * may return NULL, and the call then fails with TABBY_DECODE_ERR_NOMEM
 * after freeing whatever it already had. */
struct tabby_decode_allocator {
	void *(*alloc)(void *user, size_t size);
	void (*free)(void *user, void *ptr, size_t size);
	void *user;
};

struct tabby_decode_options {
	/* sizeof(struct tabby_decode_options); fields past it keep their defaults */
	size_t size;
	/* TABBY_DECODE_OUTPUT_S16 and/or _F32; at least one. Default S16. */
	unsigned outputs;
	/* For float sources (WAV and AU float, Vorbis). Default HALF_AWAY.
	 * MP3 always uses minimp3's own rule. */
	int rounding;
	/* MP3 only: drop the Xing/Info frame and the encoder delay and padding
	 * that a LAME tag records. Without a LAME tag it only drops the
	 * Xing/Info frame. Default 1. */
	int mp3_trim;
	/* Longest result accepted, in frames: 1 to TABBY_DECODE_MAX_FRAMES (the
	 * default, which is also tabby_sfx's limit). */
	uint32_t max_frames;
	/* NULL means malloc() and free() */
	const struct tabby_decode_allocator *allocator;
};

/* Fills in the defaults, including size */
void tabby_decode_options_default(struct tabby_decode_options *opt);

/* What tabby_decode_probe() finds out without decoding any audio */
struct tabby_decode_info {
	int format;            /* enum tabby_decode_format */
	int codec;             /* enum tabby_decode_codec */
	int channels;
	uint32_t rate;         /* Hz */
	uint32_t frames;       /* length in frames, after MP3 trimming */
	int frames_exact;      /* 0 if frames is an estimate (or 0 for unknown) */
	int has_loop;          /* WAV smpl chunk with at least one loop */
	uint32_t loop_start;   /* first frame of the loop */
	uint32_t loop_end;     /* one past its last frame */
	int loop_type;         /* 0 forward, 1 alternating, 2 backward, as stored */
};

/* A decoded sound. Treat everything after "truncated" as private. */
struct tabby_pcm {
	int format;            /* enum tabby_decode_format */
	int codec;             /* enum tabby_decode_codec */
	int channels;          /* 1 to TABBY_DECODE_MAX_CHANNELS, interleaved */
	uint32_t rate;         /* Hz */
	uint32_t frames;       /* at least 1 */
	int16_t *s16;          /* frames * channels samples, or NULL if not asked for */
	float *f32;            /* the same as float, or NULL if not asked for */
	int has_loop;
	uint32_t loop_start;   /* loop_start < loop_end <= frames */
	uint32_t loop_end;
	int loop_type;
	/* 1 if the data ended before the file said it would (a short data
	 * chunk, a cut MP3 frame, a damaged Ogg page) and this is what came
	 * before that point */
	int truncated;

	struct tabby_decode_allocator alloc_;
	size_t s16_bytes_, f32_bytes_;
};

/* Works out the format and reads its headers. info is zeroed first. opt may
 * be NULL. */
int tabby_decode_probe(const void *data, size_t size,
	const struct tabby_decode_options *opt, struct tabby_decode_info *info);

/* Decodes the whole file. out is zeroed first and, on any error, left
 * zeroed with nothing allocated. opt may be NULL. */
int tabby_decode(const void *data, size_t size,
	const struct tabby_decode_options *opt, struct tabby_pcm *out);

/* Frees what tabby_decode() allocated and zeroes the struct. Safe on a
 * zeroed struct and on NULL. */
void tabby_decode_free(struct tabby_pcm *pcm);

/* "WAV", "AU", "MP3", "Vorbis", "FLAC" or "unknown" */
const char *tabby_decode_format_name(int format);

/* ------------------------------------------------------------------------ */
/* Sources: a file in memory or behind a caller's read and seek functions */

/* read() copies up to size bytes from the current position into buf and
 * returns how many; fewer than asked is fine, 0 means the end or an error.
 * seek() moves to offset bytes from the start and returns 0, or anything
 * else if it can't. The same shape as tabby_stream_io in tabby/stream.h. */
struct tabby_decode_io {
	size_t (*read)(void *user, void *buf, size_t size);
	int (*seek)(void *user, uint64_t offset);
	void *user;
};

/* Either data (the whole file, size bytes, valid and unchanged while it's
 * in use) or io with data NULL. An io source reads through a 64 KB window
 * taken from the allocator in the options. */
struct tabby_decode_source {
	const void *data;
	const struct tabby_decode_io *io;
	uint64_t size;
};

/* tabby_decode_probe() on either kind of source */
int tabby_decode_probe_source(const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, struct tabby_decode_info *info);

/* Walks an MP3 file's frame headers and side information and decodes
 * nothing. *frames is the length tabby_decode() gives with the same
 * options (mp3_trim included), and *exact is 1 when every frame header
 * followed the one before to the end of the data, which is when the walk
 * can promise that; 0 means a damaged or free-format file, where it's an
 * estimate. The probe runs the same walk on MP3 files. Returns
 * TABBY_DECODE_ERR_FORMAT for anything that isn't MP3. */
int tabby_decode_scan_mp3_length(const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, uint32_t *frames, int *exact);

/* ------------------------------------------------------------------------ */
/* Budgeted decoding: the same result as tabby_decode(), into the caller's
 * buffer, a step at a time */

/* Where the samples go: frames * channels interleaved samples in s16
 * and/or f32 (one may be NULL; outputs in the options is ignored). Size it
 * from tabby_decode_probe(): info.frames and info.channels. */
struct tabby_decode_dest {
	int16_t *s16;
	float *f32;
	uint32_t frames;       /* room for this many */
	int channels;          /* must be the file's */
};

/* A decode in progress. It lives in the caller's memory; the reader's own
 * state (the MP3 decoder, stb_vorbis's buffer, dr_flac's, an io window)
 * comes from the allocator in the options, as tabby_decode()'s does.
 * Don't move or copy it between tabby_decode_begin() and _end(). */
#define TABBY_DECODE_CTX_SIZE 1024
struct tabby_decode_ctx {
	union {
		unsigned char bytes[TABBY_DECODE_CTX_SIZE];
		uint64_t align_u64;
		void *align_ptr;
		double align_double;
	} opaque_;
};

/* What a decode produced. The format fields are known after begin;
 * frames is the count written to dest, final once the decode is done. */
struct tabby_decode_result {
	int format, codec, channels;
	uint32_t rate;
	uint32_t frames;
	int truncated;         /* as tabby_pcm.truncated */
	int has_loop;
	uint32_t loop_start, loop_end;
	int loop_type;
};

/* Opens the file and reads its headers, as the probe does; nothing is
 * decoded. ctx is set up whatever happens, so tabby_decode_end() is always
 * safe on it. opt may be NULL. */
int tabby_decode_begin(struct tabby_decode_ctx *ctx, const struct tabby_decode_source *src,
	const struct tabby_decode_options *opt, const struct tabby_decode_dest *dest);

/* Decodes at least one codec unit (an MP3 frame, a Vorbis packet, a FLAC
 * block of up to 4096 frames, or 1024 frames of WAV or AU) and goes on
 * until it has made max_frames or more, or the file ends; *done is then 1.
 * 0 for max_frames means one unit. A file longer than dest ends the decode
 * with TABBY_DECODE_ERR_TOO_LONG once the full length is known, with dest
 * filled. After an error or done, further steps return the same. */
int tabby_decode_step(struct tabby_decode_ctx *ctx, uint32_t max_frames, int *done);

/* The frames written to dest so far */
uint32_t tabby_decode_frames_written(const struct tabby_decode_ctx *ctx);

/* Frees the reader's state and, if res isn't NULL, fills it in. Safe to
 * call at any point after begin, and twice. */
void tabby_decode_end(struct tabby_decode_ctx *ctx, struct tabby_decode_result *res);

/* ------------------------------------------------------------------------ */
/* Cache files */

#define TABBY_DECODE_WAV_HEADER_BYTES 44

/* Writes the 44-byte header of a 16-bit PCM WAV file holding `frames`
 * frames of `channels` interleaved channels at `rate` Hz: RIFF, a 16-byte
 * fmt chunk and the data chunk's header, all little-endian. The samples
 * follow it as little-endian 16-bit values. The WAV reader takes such a
 * file on its direct path: no conversion but the byte order, and seeks
 * that go straight to the frame. Returns TABBY_DECODE_ERR_ARGUMENT for
 * channels outside 1 to TABBY_DECODE_MAX_CHANNELS, a rate of 0, or a data
 * size that doesn't fit the header's 32 bits. */
int tabby_decode_write_wav_header(uint8_t *buf44, uint32_t frames, int channels, uint32_t rate);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_DECODE_H_ */
