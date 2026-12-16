/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The structural dump of TESTPLAN-song-loaders section 3, shared by
 * tools/tabby-dump and the song tests. */

#ifndef TABBY_SONG_DUMP_H
#define TABBY_SONG_DUMP_H

#include <stddef.h>

#include "tabby/song.h"

#define TABBY_DUMP_STRUCTURE_ONLY 1   /* import structure only */
#define TABBY_DUMP_PARTIAL        2   /* import in TABBY_SONG_OOM_PARTIAL mode */

/* *result when a cell holds a note or command type the dump has no name for:
 * the dump stops there (TESTPLAN 3.6) and returns NULL */
#define TABBY_SONG_DUMP_UNNAMED (-100)

/* Imports data under ruleset (a TABBY_SONG_RULES_* value) and returns the
 * dump as a NUL-terminated string from malloc, or NULL if the dump's own
 * memory ran out. flags are TABBY_DUMP_* bits. alloc may be NULL; it's used
 * for the import and the derivations, so a test can count or fail those
 * allocations. *result gets the import's return code when it isn't NULL, or
 * TABBY_SONG_ERR_NOMEM when the import worked and an edge record or the BASS
 * derivation then didn't fit (the dump is then only [load] with nomem). */
char *tabby_song_dump(const void *data, size_t size, int ruleset, int flags,
	const struct tabby_song_allocator *alloc, int *result);

/* The dump of a song already imported. It makes the bank's edge records for
 * both rule sets, so it changes the bank; it doesn't release the song. */
char *tabby_song_dump_song(struct tabby_song *song, const struct tabby_song_allocator *alloc,
	int *result);

/* "it", "bass20", "bass18" to TABBY_SONG_RULES_*, or -1 */
int tabby_song_dump_ruleset(const char *name);

#endif
