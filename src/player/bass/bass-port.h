/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the BASS player needs from the rest of libtabby: the song model's
 * internals, the player's allocator and a few small macros. */

#ifndef TABBY_PLAYER_BASS_PORT_H_
#define TABBY_PLAYER_BASS_PORT_H_

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "tabby/player.h"
#include "song/song-internal.h"

#ifndef MIN
# define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
# define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

#if defined(__GNUC__) || defined(__clang__)
# define TABBY_ALWAYS_INLINE __attribute__((always_inline))
#else
# define TABBY_ALWAYS_INLINE
#endif

#endif
