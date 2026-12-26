/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What tabby-sbx-songs.c prepares and tabby-sbx.c plays. Not installed. */

#ifndef TABBY_SBX_INTERNAL_H_
#define TABBY_SBX_INTERNAL_H_

#include "tabby-sbx.h"

struct tabby_sbx_song;

/* The back end reaches the player only through the bank, so a program that
 * never prepares a song doesn't link it. A song being played is a void *. */
struct tabby_sbx_song_ops {
	/* Takes one of the song's players or makes one, for an output rate and at
	 * order `start`, which has to be one the song has. App's thread; allocates. */
	SbxResult (*open)(struct tabby_sbx_song *song, uint32_t start, int repeats, uint32_t rate,
		const struct tabby_sfx_allocator *a, void **playing);
	/* App's thread */
	void (*close)(void *playing);
	/* Sets the output rate, 4000 to 192000, and whether it repeats. Doesn't
	 * allocate, and can't fail. */
	void (*set)(void *playing, uint32_t rate, int repeats);
	/* Back to order `start`, for a player that hasn't been heard and has a new
	 * rate, since its first tick is laid out at the old one. Doesn't allocate. */
	void (*restart)(void *playing, uint32_t start);
	/* Adds up to n stereo frames to acc, on a 16-bit scale and not clipped.
	 * Fewer than n when the song ends. */
	uint32_t (*render)(void *playing, int32_t *acc, uint32_t n);
};

/* What a "mod" part's data points at */
#define TABBY_SBX_SONGS_MAGIC 0x474e5353u
#define TABBY_SBX_SONGS_VERSION 1u

struct tabby_sbx_song_bank {
	uint32_t magic, version, count;
	uint32_t stride;                    /* bytes from one song to the next */
	const struct tabby_sbx_song_ops *ops;
	void *songs;                  /* struct tabby_sbx_song, each starting with a struct tabby_sbx_song_head */
};

struct tabby_sbx_song_head {
	SbxId name;
	uint32_t orders;
};

#endif /* TABBY_SBX_INTERNAL_H_ */
