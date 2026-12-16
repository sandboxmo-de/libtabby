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

/* Imports data under ruleset (a TABBY_SONG_RULES_* value) and returns the
 * dump as a NUL-terminated string from malloc, or NULL if the dump's own
 * memory ran out. alloc may be NULL; it's used for the import and the
 * derivations, so a test can count or fail those allocations. *result gets
 * the import's return code when it isn't NULL. */
char *tabby_song_dump(const void *data, size_t size, int ruleset, int structure_only,
	const struct tabby_song_allocator *alloc, int *result);

/* "it", "bass20", "bass18" to TABBY_SONG_RULES_*, or -1 */
int tabby_song_dump_ruleset(const char *name);

#endif
