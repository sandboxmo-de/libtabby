/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

#ifndef TABBY_SFX_H_
#define TABBY_SFX_H_

/* A pool of sound-effect voices that a program mixes itself: it creates a
 * pool, gives it PCM sounds, makes voices that play them, and pulls the mix
 * into its own accumulator whenever its audio device wants more. Nothing
 * here starts a thread, opens a device or keeps global state.
 * docs/sfx-api.md has the details.
 *
 * The voices follow DirectSound's documented rules for secondary buffers
 * (TABBY_SFX_DSOUND): volume and pan in hundredths of a dB, frequency in Hz,
 * looping, Stop keeping the position, and many voices sharing one sound the
 * way DuplicateSoundBuffer shares one buffer's data. The mixing arithmetic
 * is integer and fully specified, so the output is the same on every
 * platform, in any voice order and at any block size.
 *
 * Each pool is independent of the others. Calls on one pool must not
 * overlap; the program serialises them (usually with the lock its audio
 * callback already takes). Memory comes from the allocator in the options
 * (malloc and free by default), only in tabby_sfx_create() and in
 * tabby_sfx_sound_from_pcm() with copy set. Mixing never allocates. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tabby_sfx tabby_sfx;

/* Sounds and voices are numbered by IDs that stay invalid once freed, until
 * their slot has been reused 65536 times. 0 is never a valid ID. */
typedef uint32_t tabby_sfx_sound_id;
typedef uint32_t tabby_sfx_voice_id;
#define TABBY_SFX_ID_NONE 0

/* error codes; tabby_sfx_error_string() describes them */
enum {
	TABBY_SFX_OK = 0,
	TABBY_SFX_ERR_ARGUMENT = -1, /* NULL pointer, value out of range, bad format */
	TABBY_SFX_ERR_NOMEM = -2,    /* the allocator ran out */
	TABBY_SFX_ERR_ID = -3,       /* a sound or voice ID that's freed or was never made */
	TABBY_SFX_ERR_FULL = -4,     /* every sound or voice slot is in use */
};

/* behaviour presets: whose rules the voices follow */
enum {
	TABBY_SFX_DSOUND = 0, /* DirectSound secondary buffers */
};

/* interpolation modes */
enum {
	TABBY_SFX_INTERP_NEAREST = 0,
	TABBY_SFX_INTERP_LINEAR = 1,
};

/* DirectSound's ranges, with the same values as its DSBVOLUME_*, DSBPAN_*
 * and DSBFREQUENCY_* constants */
#define TABBY_SFX_VOLUME_MIN (-10000) /* silence */
#define TABBY_SFX_VOLUME_MAX 0        /* the sound's own level */
#define TABBY_SFX_PAN_LEFT   (-10000)
#define TABBY_SFX_PAN_CENTER 0
#define TABBY_SFX_PAN_RIGHT  10000
#define TABBY_SFX_FREQUENCY_ORIGINAL 0 /* the sound's own rate */
#define TABBY_SFX_FREQUENCY_MIN 100
#define TABBY_SFX_FREQUENCY_MAX 200000

/* the output rates a pool can have, in Hz */
#define TABBY_SFX_RATE_MIN 4000
#define TABBY_SFX_RATE_MAX 192000
/* the most sounds and voices a pool can have */
#define TABBY_SFX_MAX_SLOTS 65535
/* the longest sound, in frames */
#define TABBY_SFX_MAX_FRAMES 0x7fffffffu

/* tabby_sfx_voice_status() bits, the same values as DSBSTATUS_PLAYING and
 * DSBSTATUS_LOOPING; 0 is stopped */
#define TABBY_SFX_STATUS_PLAYING 0x1
#define TABBY_SFX_STATUS_LOOPING 0x4

/* Where a pool's memory comes from. alloc returns size bytes, or NULL if it
 * can't; free gets back a pointer alloc returned, with the same size. user
 * is passed to both. The same shape as tabby_decode's allocator. */
struct tabby_sfx_allocator {
	void *(*alloc)(void *user, size_t size);
	void (*free)(void *user, void *ptr, size_t size);
	void *user;
};

/* Fill one in with tabby_sfx_options_default() and change what you need.
 * size lets later versions add fields at the end without breaking programs
 * built against this one; fields past a caller's size keep their
 * defaults. */
struct tabby_sfx_options {
	size_t size;          /* sizeof(struct tabby_sfx_options) */
	uint32_t rate;        /* output rate, 4000-192000 (44100); tabby_sfx_set_rate() changes it */
	uint32_t max_sounds;  /* sound slots, 1-65535 (256) */
	uint32_t max_voices;  /* voice slots, 1-65535 (64) */
	int behaviour;        /* TABBY_SFX_DSOUND (the only one so far) */
	int interpolation;    /* TABBY_SFX_INTERP_* (LINEAR) */
	/* NULL for malloc and free. The pool copies the struct when it's
	 * created, so it needn't outlive tabby_sfx_create(). */
	const struct tabby_sfx_allocator *allocator;
	/* bank slots for tabby/asset.h, 0-65535 (0, no banks) */
	uint32_t max_banks;
};

void tabby_sfx_options_default(struct tabby_sfx_options *opt);

/* Makes a pool and stores it in *out. opt may be NULL for the defaults.
 * Every voice and sound slot is allocated here. On failure *out is NULL. */
int tabby_sfx_create(tabby_sfx **out, const struct tabby_sfx_options *opt);
/* Frees the pool, its voices, and the copies of any sounds it made. */
void tabby_sfx_destroy(tabby_sfx *s);

const char *tabby_sfx_error_string(int error);

/* the output rate */
uint32_t tabby_sfx_rate(const tabby_sfx *s);
/* Changes the output rate between mix calls, for a device that changes its
 * own. Voices keep their position and pitch and carry on at the new rate.
 * Nothing is allocated. */
int tabby_sfx_set_rate(tabby_sfx *s, uint32_t rate);
/* how many voices are playing now */
uint32_t tabby_sfx_voices_playing(const tabby_sfx *s);

/* ------------------------------------------------------------------------ */
/* Sounds */

/* Makes a sound from PCM: bits 8 (unsigned, 128 is silence) or 16 (signed,
 * native byte order), channels 1 or 2 (interleaved, left first), frames
 * 1 to TABBY_SFX_MAX_FRAMES, at rate Hz (TABBY_SFX_FREQUENCY_MIN to _MAX),
 * the frequency a voice plays it at by default.
 *
 * With copy set, the pool copies the data now and the caller can free its
 * buffer when this returns. With copy 0 the pool keeps the pointer and
 * reads the buffer only inside tabby_sfx_mix_s32(), never in this or any
 * other call. The caller keeps it valid until the sound is gone (see
 * tabby_sfx_sound_free()), mustn't write it while a mix call is running, and
 * may change it between mix calls; voices play whatever it holds when they
 * read it. A 16-bit buffer passed without copying must be 2-byte aligned. */
int tabby_sfx_sound_from_pcm(tabby_sfx *s, const void *pcm, uint32_t frames, int bits,
	int channels, uint32_t rate, int copy, tabby_sfx_sound_id *out);

/* Sets which frames a looping voice repeats, start up to but not including
 * end, for every voice on the sound; it's the whole sound to begin with. A
 * looping voice plays from its position to end and goes on from start, so
 * whatever is before start is heard once. One that's at or past end when it
 * plays on goes straight back into the loop. A voice that isn't looping
 * plays to the end of the sound. */
int tabby_sfx_sound_set_loop(tabby_sfx *s, tabby_sfx_sound_id sound, uint32_t start, uint32_t end);

/* Gives up the caller's hold on a sound. The ID stops working at once (no
 * new voices from it), but voices already made from it keep playing, as
 * duplicates of a released DirectSound buffer do. The sound's slot and
 * data are released when the last of those voices is freed, or now if it
 * has none. */
int tabby_sfx_sound_free(tabby_sfx *s, tabby_sfx_sound_id sound);

/* ------------------------------------------------------------------------ */
/* Voices: one for each DirectSound buffer, the original and each duplicate */

/* A new voice on a sound: stopped at frame 0, volume 0 (full), pan centre,
 * the sound's own frequency, not looping. */
int tabby_sfx_voice_create(tabby_sfx *s, tabby_sfx_sound_id sound, tabby_sfx_voice_id *out);
/* Stops the voice and frees its slot. */
int tabby_sfx_voice_free(tabby_sfx *s, tabby_sfx_voice_id voice);

/* The setters work whether the voice is playing or stopped. What they set
 * applies from the next frame the voice plays, with no ramp. A value out of
 * range returns TABBY_SFX_ERR_ARGUMENT and changes nothing.
 *
 * Volume: hundredths of a dB, TABBY_SFX_VOLUME_MIN (silence) to 0.
 * Pan: hundredths of a dB taken off the far side, -10000 (right silent) to
 * 10000 (left silent); it adds to the volume's attenuation.
 * Frequency: the rate in Hz the sound is played at, TABBY_SFX_FREQUENCY_MIN
 * to _MAX, or TABBY_SFX_FREQUENCY_ORIGINAL for the sound's own rate.
 * Position: the frame the voice plays next, below the sound's length. */
int tabby_sfx_voice_set_volume(tabby_sfx *s, tabby_sfx_voice_id voice, int32_t volume);
int tabby_sfx_voice_set_pan(tabby_sfx *s, tabby_sfx_voice_id voice, int32_t pan);
int tabby_sfx_voice_set_frequency(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t frequency);
int tabby_sfx_voice_set_position(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t frame);

/* Starts the voice from its position, looping the sound (its loop, if
 * tabby_sfx_sound_set_loop() gave it one, or all of it) if loop is set. On a playing voice it only changes whether it loops. A voice that ran
 * out at the end of its sound starts again from frame 0. */
int tabby_sfx_voice_play(tabby_sfx *s, tabby_sfx_voice_id voice, int loop);
/* Stops the voice where it is; play carries on from there. */
int tabby_sfx_voice_stop(tabby_sfx *s, tabby_sfx_voice_id voice);

/* Returns the status bits (0 for stopped, TABBY_SFX_STATUS_PLAYING, or that
 * and TABBY_SFX_STATUS_LOOPING) or a negative error, and stores in *frame
 * (if frame isn't NULL) the frame of the sound the voice plays next, as of
 * the end of the last mix call. A voice that played to the end of a sound
 * without looping reports stopped, at the sound's length, until it's moved,
 * played again or freed. */
int tabby_sfx_voice_status(const tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t *frame);

/* ------------------------------------------------------------------------ */
/* Mixing */

/* Adds frames frames of every playing voice to acc, interleaved stereo
 * int32 at 16-bit scale (a 16-bit sound at full volume, centred, at the
 * output rate adds its own sample values). The program applies its own
 * master volume and clipping. Each voice's contribution to each sample is
 * an integer, so the sum doesn't depend on the order of the voices or on
 * how the output is split into calls. Voices that run out stop here. */
int tabby_sfx_mix_s32(tabby_sfx *s, int32_t *acc, uint32_t frames);

/* Adds frames frames of a 16-bit stream at the pool's rate (src, mono or
 * interleaved stereo, no resampling) to acc, through the same gain rule as
 * a voice: volume in hundredths of a dB (TABBY_SFX_VOLUME_MIN to 0) and pan
 * (TABBY_SFX_PAN_LEFT to _RIGHT), applied at once with no ramp, each side
 * rounded the same way. The result is exactly what a voice playing the same
 * data at the output rate would add. This is how a program plays music the
 * way BASS did, through a DirectSound buffer of its own. Nothing is kept
 * between calls. */
int tabby_sfx_mix_stream_s16(tabby_sfx *s, int32_t *acc, const int16_t *src, uint32_t frames,
	int channels, int32_t volume, int32_t pan);

/* ------------------------------------------------------------------------ */
/* The values BASS sends to its music's DirectSound buffer */

/* flags for the two calls below */
enum {
	TABBY_SFX_BASS20 = 0,              /* BASS 2.0 (2.0.0.22) */
	TABBY_SFX_BASS18 = 0x1,            /* BASS 1.8 */
	TABBY_SFX_BASS_CURVE_VOL = 0x2,    /* BASS_CONFIG_CURVE_VOL set (1.8: BASS_SetLogCurves volume TRUE) */
	TABBY_SFX_BASS_CURVE_PAN = 0x4,    /* BASS_CONFIG_CURVE_PAN set (1.8: BASS_SetLogCurves pan TRUE) */
	TABBY_SFX_BASS_X87_24BIT = 0x8,    /* the volume worked out with the x87 at 24-bit precision */
};

/* The DirectSound volume, in hundredths of a dB, that BASS sets on a
 * music's buffer for v out of maxvol. v is what BASS passes: G * c / MAXVOL
 * with integer multiply and divide, G the global music volume and c the
 * channel volume. v above maxvol counts as maxvol, and 0 is silence
 * (TABBY_SFX_VOLUME_MIN).
 *
 * Otherwise it's trunc(ln(v / maxvol) * C), as BASS's x87 code works it
 * out, with C = 868.5024122286543 (602 / ln 2, ln 2 rounded to single
 * precision). BASS 1.8 uses its own constant, which gives the same values,
 * and a fixed -7000 for v = 1. With TABBY_SFX_BASS_CURVE_VOL it's
 * v * 10000 / maxvol - 10000 instead. TABBY_SFX_BASS_X87_24BIT gives what
 * BASS computes on a thread whose x87 is at 24-bit precision, as Direct3D
 * leaves it unless told not to: at maxvol 100 that's -1204 and -602 for 25
 * and 50, where 53 bits give -1203 and -601.
 *
 * maxvol has to be 1 to 10000 for BASS 2.0, and 100 or 1000 for 1.8 (the
 * only ones it has). Anything else gives TABBY_SFX_VOLUME_MIN. */
int32_t tabby_sfx_bass_attenuation(uint32_t v, uint32_t maxvol, unsigned flags);

/* The DirectSound pan, in hundredths of a dB, that BASS sets for its pan
 * -100 (left) to 100 (right): BASS's table, or 100 * pan with
 * TABBY_SFX_BASS_CURVE_PAN. BASS 2.0 and 1.8 differ at +-50 and +-75. A pan
 * outside -100..100 is clamped to it (BASS reads past its table there). */
int32_t tabby_sfx_bass_pan(int32_t pan, unsigned flags);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_SFX_H_ */
