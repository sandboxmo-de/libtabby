/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* What the music player needs from the effects pool beyond its public
 * calls. Not installed. */

#ifndef TABBY_SFX_INTERNAL_H_
#define TABBY_SFX_INTERNAL_H_

#include "tabby/sfx.h"

/* A voice's whole 32.32 position and its step, as the mix uses them */
int tabby_sfx_voice_fixed_position(const tabby_sfx *s, tabby_sfx_voice_id voice, uint64_t *pos, uint64_t *step);

#endif /* TABBY_SFX_INTERNAL_H_ */
