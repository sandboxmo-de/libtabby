/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* A sound back end for the Sandbox app framework (its sbx/audio.h), on the
 * effects pool (tabby/sfx.h) and players (tabby/player.h). It plays the "pcm"
 * and "mod" bank kinds. README.md beside this file has the details.
 *
 * The app's thread makes every call here and in the vtable except render,
 * which the audio thread makes. */

#ifndef TABBY_SBX_H_
#define TABBY_SBX_H_

#include <stddef.h>
#include <stdint.h>

#include "sbx/app.h" /* SbxHostEventFn; brings in sbx/audio.h and sbx/event.h */
#include "tabby/sfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fill one in with tabby_sbx_options_default() and change what you need.
 * Fields past a caller's size keep their defaults. */
struct tabby_sbx_options {
	size_t size;           /* sizeof(struct tabby_sbx_options) */
	uint32_t max_voices;   /* sounds heard at once, 1-1024 (64) */
	uint32_t max_banks;    /* banks loaded or not idle yet, 1-1024 (32) */
	uint32_t max_commands; /* commands waiting for render, rounded up to a power of two, 16-65536 (1024) */
	/* Where SBX_EV_VOICE_ENDED and SBX_EV_BANK_IDLE go, with host_user as its
	 * first argument, usually what the app's SbxAppDesc has. It's called from
	 * frame only, and may call the back end. The bank of an idle event is in
	 * data.i[0], where SbxBankIdle has it. NULL sends nothing. */
	SbxHostEventFn host_event;
	void *host_user;
	/* NULL for malloc and free. It's called from the app's thread, in create,
	 * destroy, bank_load, frame, and play for a song. A song under a BASS
	 * style also calls it from render when the output rate changes, so for
	 * those it has to be safe on two threads. */
	const struct tabby_sfx_allocator *allocator;
	uint32_t max_songs;    /* songs heard at once, apart from max_voices, 1-64 (4) */
	/* The highest output rate a playing song can change to within render, 4000-192000
	 * (48000). For a higher one it's silent until frame has made the change. */
	uint32_t max_song_rate;
};

void tabby_sbx_options_default(struct tabby_sbx_options *opt);

/* Makes a back end. opt may be NULL for the defaults. On failure *out is
 * NULL. */
SbxResult tabby_sbx_create(SbxAudio **out, const struct tabby_sbx_options *opt);

/* Frees it. The platform must have stopped calling render first. Nothing
 * reads any bank's memory once this returns. NULL is fine. */
void tabby_sbx_destroy(SbxAudio *a);

/* ------------------------------------------------------------------------ */
/* A "pcm" bank out of sound files. It holds an SbxPcmBank, which goes to
 * bank_load like any other:
 *
 *   tabby_sbx_files_create(&f, NULL);
 *   tabby_sbx_files_add(f, id, bytes, size, TABBY_SBX_LOOP_NONE);  (each file)
 *   tabby_sbx_files_part(f, &part);
 *   a->vt->bank_load(a, sbx_id("pcm"), &part, 1, &bank);
 *
 * These allocate and decode, so they belong where a program loads things. */

typedef struct tabby_sbx_files tabby_sbx_files;

/* what of a sound repeats until it's stopped */
enum {
	TABBY_SBX_LOOP_NONE = 0, /* nothing, even if the file has a loop */
	TABBY_SBX_LOOP_FILE = 1, /* the loop in the file (a WAV's smpl chunk), if it has one; always forward */
	TABBY_SBX_LOOP_ALL = 2,  /* the whole sound */
};

/* allocator NULL means malloc and free */
SbxResult tabby_sbx_files_create(tabby_sbx_files **out, const struct tabby_sfx_allocator *allocator);

/* Decodes one file, size bytes at data, and adds it under id, the number
 * play() takes. The format is worked out from the bytes: WAV, .au, Ogg
 * Vorbis, MP3 or FLAC, as far as libtabby was built with them. The bytes
 * aren't needed afterwards. A file that ends early gives the sound that's
 * there. On an error the bank is as it was:
 *
 *   SBX_ERR_INVALID_ARG  a bad argument, an id that's taken, or a damaged or empty file
 *   SBX_ERR_UNSUPPORTED  not a format this build decodes, more than two
 *                        channels, or a rate outside 100 to 200000 Hz
 *   SBX_ERR_NO_MEMORY    the allocator ran out
 *   SBX_ERR_FULL         the bank would pass 4 GB
 *   SBX_ERR_BUSY         tabby_sbx_files_part() has already been called */
SbxResult tabby_sbx_files_add(tabby_sbx_files *f, SbxId id, const void *data, size_t size, int loop);

/* The finished bank. Its memory belongs to f, so keep f until the back end
 * is done with the bank. Nothing can be added after this. */
SbxResult tabby_sbx_files_part(tabby_sbx_files *f, SbxAudioPart *part);

/* Frees it all, the bank's memory included. NULL is fine. */
void tabby_sbx_files_destroy(tabby_sbx_files *f);

/* ------------------------------------------------------------------------ */
/* A "mod" bank out of module files: IT, XM, S3M, MOD, MO3 and the others
 * tabby/song.h reads. It works like the one above, with sbx_id("mod") as the
 * kind for bank_load. The calls decode and allocate, and can run on any
 * thread, one at a time for each tabby_sbx_songs. */

typedef struct tabby_sbx_songs tabby_sbx_songs;

/* A song at full volume is what tabby_player_render() gives in calls of this
 * many frames, whatever sizes render is called with */
#define TABBY_SBX_SONG_BLOCK 256

/* whose rules a song plays by: tabby/song.h's TABBY_SONG_RULES_* */
enum {
	TABBY_SBX_STYLE_DEFAULT = 0, /* BASS 2.0's for an MO3, Schism Tracker's for anything else */
	TABBY_SBX_STYLE_IT,          /* Schism Tracker's */
	TABBY_SBX_STYLE_BASS20,      /* BASS 2.0's */
	TABBY_SBX_STYLE_BASS18,      /* BASS 1.8's */
};

/* allocator NULL means malloc and free. Its functions are called on the
 * thread that prepares, and for players made ahead also where the back end's
 * own allocator is. */
SbxResult tabby_sbx_songs_create(tabby_sbx_songs **out, const struct tabby_sfx_allocator *allocator);

/* Reads one module, size bytes at data, and adds it under id, the number
 * play() takes. The bytes aren't needed afterwards.
 *
 * ready is how many players to make for it now, 0 to
 * TABBY_SBX_SONG_READY_MAX. Each serves one play(), which then has little to
 * do; when they're used up, or with 0, play() makes its own. Each takes as
 * much memory as the song does while it plays (README.md), from here on until
 * its play() has ended or this is destroyed. On an error the bank is as it was:
 *
 *   SBX_ERR_INVALID_ARG  a bad argument, an id that's taken, or a damaged file or one with no orders
 *   SBX_ERR_UNSUPPORTED  not a module this build reads, or one the style can't play
 *   SBX_ERR_NO_MEMORY    the allocator ran out
 *   SBX_ERR_BUSY         tabby_sbx_songs_part() has already been called */
SbxResult tabby_sbx_songs_add(tabby_sbx_songs *s, SbxId id, const void *data, size_t size, int style,
	uint32_t ready);
#define TABBY_SBX_SONG_READY_MAX 64

/* The finished bank. Its memory belongs to s, so keep s until the back end
 * is done with the bank. Nothing can be added after this. */
SbxResult tabby_sbx_songs_part(tabby_sbx_songs *s, SbxAudioPart *part);

/* Frees it all, the songs included. NULL is fine. */
void tabby_sbx_songs_destroy(tabby_sbx_songs *s);

#ifdef __cplusplus
}
#endif

#endif /* TABBY_SBX_H_ */
