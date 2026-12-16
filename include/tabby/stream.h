/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Streamed music: WAV, AU, MP3, Ogg Vorbis and FLAC decoded a block at a time,
 * and a music player that mixes such streams into a program's own mix. */

#ifndef TABBY_STREAM_H_
#define TABBY_STREAM_H_

/* A tabby_stream decodes a file a block at a time instead of all at once.
 * It reads through a caller's read and seek functions, or from memory, and
 * uses the same readers as tabby_decode(), so it gives the same samples,
 * bit for bit. It can seek to any frame and loop over the whole file, the
 * loop in a WAV file's smpl chunk, or any other range.
 *
 * A tabby_music player takes streams and mixes them into the same 32-bit
 * stereo accumulator that tabby_sfx_mix_s32() adds to, with a volume per
 * stream, a global music volume and fades. It mixes through the effects
 * pool's voices, so the resampling and gain arithmetic are the pool's.
 *
 * Neither keeps global state or starts a thread. Memory comes from the
 * allocator in the options. Calls on one stream, or on one player and the
 * streams it holds, must not overlap: a program that mixes on its audio
 * thread makes every call, the mix included, under the lock its audio
 * callback holds, as it does for the effects pool. docs/stream-api.md has
 * the details. */

#include <stddef.h>
#include <stdint.h>

#include "tabby/decode.h"
#include "tabby/sfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Streams. The calls return TABBY_DECODE_OK or a TABBY_DECODE_ERR_* code. */

typedef struct tabby_stream tabby_stream;

/* Where a stream reads from. read() copies up to size bytes from the
 * current position into buf and returns how many it copied; it may return
 * fewer than asked, and 0 means the end of the data or an error. seek()
 * moves the position to offset bytes from the start and returns 0, or
 * anything else if it can't. Both are called from the stream calls,
 * including reads made while mixing. */
struct tabby_stream_io {
	size_t (*read)(void *user, void *buf, size_t size);
	int (*seek)(void *user, uint64_t offset);
	void *user;
};

/* Opens a stream on `size` bytes of data through io, or on data in memory,
 * which must stay valid and unchanged until the stream is closed. The
 * options are tabby_decode()'s (NULL for the defaults); `rounding`,
 * `mp3_trim` and `allocator` apply, `outputs` and `max_frames` don't.
 * Opening reads the headers and, for MP3 and Vorbis, every frame or page
 * header in the file, for the length and for seeking; nothing is decoded
 * but the first Vorbis page or two. On failure *out is NULL. */
int tabby_stream_open_io(tabby_stream **out, const struct tabby_stream_io *io, uint64_t size,
	const struct tabby_decode_options *opt);
int tabby_stream_open_memory(tabby_stream **out, const void *data, size_t size,
	const struct tabby_decode_options *opt);
/* Frees the stream. Safe on NULL. */
void tabby_stream_close(tabby_stream *s);

struct tabby_stream_info {
	int format;            /* enum tabby_decode_format */
	int codec;             /* enum tabby_decode_codec */
	int channels;          /* 1 to TABBY_DECODE_MAX_CHANNELS, interleaved */
	uint32_t rate;         /* Hz */
	uint64_t frames;       /* the length, as tabby_decode_probe() gives it */
	int frames_exact;      /* 0 if frames is an estimate, or 0 for unknown */
	int has_loop;          /* a WAV smpl loop */
	uint64_t loop_start;   /* its first frame */
	uint64_t loop_end;     /* one past its last */
	int loop_type;         /* 0 forward, 1 alternating, 2 backward, as stored */
};

int tabby_stream_get_info(const tabby_stream *s, struct tabby_stream_info *info);

/* Reads up to `frames` frames, interleaved, and stores how many in *got.
 * *got is short only at the end of the stream (never while it loops),
 * and 0 once it's there. s16 is what tabby_decode() puts in pcm.s16, f32
 * what it puts in pcm.f32. */
int tabby_stream_read_s16(tabby_stream *s, int16_t *out, uint32_t frames, uint32_t *got);
int tabby_stream_read_f32(tabby_stream *s, float *out, uint32_t frames, uint32_t *got);

/* Moves to a frame; the next read starts there. A frame past the end of a
 * stream whose length is exact is TABBY_DECODE_ERR_ARGUMENT; one past the
 * end of a stream whose length isn't known leaves it at the end. WAV and
 * AU seek directly. MP3 and Vorbis restart the decoder shortly before the
 * frame and decode up to it, so the frames read are the same as reading
 * from the start would give (docs/stream-api.md says when that holds). */
int tabby_stream_seek(tabby_stream *s, uint64_t frame);
/* The frame the next read starts at */
uint64_t tabby_stream_tell(const tabby_stream *s);

/* Looping. With a loop set, the frame after loop_end - 1 is loop_start,
 * and reads never come up short. */
enum {
	TABBY_STREAM_LOOP_OFF = 0,    /* play to the end */
	TABBY_STREAM_LOOP_WHOLE = 1,  /* the whole stream */
	TABBY_STREAM_LOOP_FILE = 2,   /* the file's own loop (WAV smpl), or the whole stream */
	TABBY_STREAM_LOOP_POINTS = 3, /* the points from tabby_stream_set_loop_points() */
};

/* Picks a loop mode. TABBY_STREAM_LOOP_POINTS needs points set first. */
int tabby_stream_set_loop(tabby_stream *s, int mode);
/* Sets the points for TABBY_STREAM_LOOP_POINTS and selects that mode:
 * start < end, and end no further than the length when that's exact. A
 * stream already past `end` plays on to its end and then goes to start. */
int tabby_stream_set_loop_points(tabby_stream *s, uint64_t start, uint64_t end);

/* 1 if the data ended before the file said it would (a cut data chunk or
 * MP3 frame, a damaged Ogg page, an io that came up short) */
int tabby_stream_truncated(const tabby_stream *s);

/* ------------------------------------------------------------------------ */
/* The music player. The calls return TABBY_SFX_OK or a TABBY_SFX_ERR_*
 * code, except where noted. */

typedef struct tabby_music tabby_music;

/* Streams in a player are numbered by IDs that stay invalid once removed,
 * until their slot has been reused 65536 times. 0 is never an ID. */
typedef uint32_t tabby_music_id;
#define TABBY_MUSIC_ID_NONE 0

/* Volumes are linear, 0 (silent) to TABBY_MUSIC_VOLUME_MAX (the stream's
 * own level). */
#define TABBY_MUSIC_VOLUME_MAX 10000u

struct tabby_music_options {
	size_t size;          /* sizeof(struct tabby_music_options) */
	uint32_t rate;        /* output rate, 4000-192000 (44100) */
	uint32_t max_streams; /* stream slots, 1-256 (8) */
	int interpolation;    /* TABBY_SFX_INTERP_* (LINEAR), for streams at another rate */
	/* NULL for malloc and free; copied when the player is made */
	const struct tabby_sfx_allocator *allocator;
};

void tabby_music_options_default(struct tabby_music_options *opt);

int tabby_music_create(tabby_music **out, const struct tabby_music_options *opt);
/* Frees the player and closes every stream it holds. Safe on NULL. */
void tabby_music_destroy(tabby_music *m);

/* Hands a stream (mono or stereo, 100 to 200000 Hz) to the player, which
 * closes it when it's removed. On failure the caller still has it. The
 * new music is stopped, at volume TABBY_MUSIC_VOLUME_MAX. */
int tabby_music_add(tabby_music *m, tabby_stream *stream, tabby_music_id *id);
/* Stops the music, closes its stream and frees its slot */
int tabby_music_remove(tabby_music *m, tabby_music_id id);

/* Starts playing from frame `start` of the stream with a TABBY_STREAM_LOOP_*
 * mode, from wherever it was. Errors from the stream's seek come back as
 * TABBY_SFX_ERR_ARGUMENT. A fade in progress carries on. */
int tabby_music_play(tabby_music *m, tabby_music_id id, uint64_t start, int loop);
/* Stops; play starts it again. Cancels a fade. */
int tabby_music_stop(tabby_music *m, tabby_music_id id);
/* Pauses and carries on from the same point, fades included, exactly as if
 * the pause hadn't happened */
int tabby_music_pause(tabby_music *m, tabby_music_id id);
int tabby_music_resume(tabby_music *m, tabby_music_id id);

/* The music's own volume, at once (and the end of a fade in progress is
 * dropped), and the volume of all music, which multiplies it */
int tabby_music_set_volume(tabby_music *m, tabby_music_id id, uint32_t volume);
int tabby_music_set_global_volume(tabby_music *m, uint32_t volume);

/* What happens when a fade ends */
enum {
	TABBY_MUSIC_FADE_KEEP = 0,  /* keep playing at the new volume */
	TABBY_MUSIC_FADE_STOP = 1,  /* stop, as for a fade out */
	TABBY_MUSIC_FADE_PAUSE = 2, /* pause */
};

/* Moves the music's volume from where it is now to `volume` in a straight
 * line over `frames` frames of output (0 means at once), counting only
 * frames it plays. A fade in is play at volume 0 and a fade to the level
 * wanted. */
int tabby_music_fade(tabby_music *m, tabby_music_id id, uint32_t volume, uint32_t frames, int then);

enum {
	TABBY_MUSIC_STOPPED = 0,
	TABBY_MUSIC_PLAYING = 1,
	TABBY_MUSIC_PAUSED = 2,
};

struct tabby_music_status {
	int state;            /* TABBY_MUSIC_STOPPED, _PLAYING or _PAUSED */
	int ended;            /* stopped because the stream ended */
	int fading;
	uint32_t volume;      /* now, with the fade so far */
	uint64_t position;    /* the stream frame heard next */
};

int tabby_music_status(const tabby_music *m, tabby_music_id id, struct tabby_music_status *st);

/* Adds `frames` frames of every playing music to acc, interleaved stereo
 * int32 at 16-bit scale, as tabby_sfx_mix_s32() does. It decodes as much as
 * it needs from the streams; an error from one (a failing io, or memory for
 * a damaged Vorbis packet that needs a bigger window) stops that music. */
int tabby_music_mix_s32(tabby_music *m, int32_t *acc, uint32_t frames);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_STREAM_H_ */
