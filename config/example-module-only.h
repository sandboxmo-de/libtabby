/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* Example project configuration: a game that plays IT and MO3 music under the BASS 2.0 rules
 * and uses the effects pool with WAV and Vorbis sound effects. Build with
 *   make TABBY_CONFIG=config/example-module-only.h
 * The masks are only defined here; include/tabby/config.h supplies the bit names. */

#define TABBY_FORMATS  (TABBY_FMT_IT | TABBY_FMT_MO3)
#define TABBY_DECODERS (TABBY_DEC_WAV | TABBY_DEC_MP3 | TABBY_DEC_VORBIS)
#define TABBY_RULESETS (TABBY_RS_BASS20)
#define TABBY_FEATURES (TABBY_FEAT_SFX_POOL)
