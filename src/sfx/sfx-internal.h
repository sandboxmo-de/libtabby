/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the music player needs from the effects pool beyond its public
 * calls. Not installed. */

#ifndef TABBY_SFX_INTERNAL_H_
#define TABBY_SFX_INTERNAL_H_

#include "tabby/sfx.h"

/* Posts an event if there's room (1), or counts it as dropped (0). The
 * producer side only. */
struct tabby_event_ring;
int tabby_event_post(struct tabby_event_ring *r, uint32_t type, uint32_t id, uint32_t asset, uint32_t detail,
	uint64_t bytes);
/* Free slots in the ring, and counting n events as dropped. The producer
 * side only. */
uint32_t tabby_event_room(struct tabby_event_ring *r);
void tabby_event_drop(struct tabby_event_ring *r, uint32_t n);

/* A voice's whole 32.32 position and its step, as the mix uses them */
int tabby_sfx_voice_fixed_position(const tabby_sfx *s, tabby_sfx_voice_id voice, uint64_t *pos, uint64_t *step);

#endif /* TABBY_SFX_INTERNAL_H_ */
