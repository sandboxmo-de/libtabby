/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The malloc()/free() allocator the song model uses when the options name
 * none. Kept apart from the importers so they never call the libc heap
 * themselves. */

#include <stdlib.h>

#include "song-internal.h"

static void *song_libc_alloc(void *user, size_t size)
{
	(void)user;
	return malloc(size);
}

static void song_libc_free(void *user, void *ptr, size_t size)
{
	(void)user;
	(void)size;
	free(ptr);
}

static const struct tabby_song_allocator song_libc = { song_libc_alloc, song_libc_free, NULL };

const struct tabby_song_allocator *tabby_song_libc_allocator(void)
{
	return &song_libc;
}
