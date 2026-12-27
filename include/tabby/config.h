/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Compile-time build configuration.
 *
 * Each project picks what goes into its build with four masks:
 *
 *   TABBY_FORMATS   module and bank formats the loaders accept
 *   TABBY_DECODERS  formats the decode-to-PCM call accepts
 *   TABBY_RULESETS  rule sets that presets select (IT, BASS, 989snd, ...)
 *   TABBY_FEATURES  everything else that can be left out
 *
 * To override them, write a header that defines any of the masks and pass its name as
 * TABBY_USER_CONFIG, for example -DTABBY_USER_CONFIG='"myproject-tabby.h"'. A mask the
 * project doesn't define gets the default below. Anything left out of the build fails at
 * load or create time with an error naming it; nothing falls back to something else.
 *
 * The bit values are only used inside one build and are never written to files.
 */
#ifndef TABBY_CONFIG_H
#define TABBY_CONFIG_H

#ifdef TABBY_USER_CONFIG
#include TABBY_USER_CONFIG
#endif

/* Module and bank formats. */
#define TABBY_FMT_TAB     (1ul << 0)   /* TABBY's own .tab family */
#define TABBY_FMT_IT      (1ul << 1)
#define TABBY_FMT_XM      (1ul << 2)
#define TABBY_FMT_S3M     (1ul << 3)
#define TABBY_FMT_MOD     (1ul << 4)
#define TABBY_FMT_MO3     (1ul << 5)
#define TABBY_FMT_669     (1ul << 6)
#define TABBY_FMT_D00     (1ul << 7)
#define TABBY_FMT_DSM     (1ul << 8)
#define TABBY_FMT_FAR     (1ul << 9)
#define TABBY_FMT_IMF     (1ul << 10)
#define TABBY_FMT_MDL     (1ul << 11)
#define TABBY_FMT_MID     (1ul << 12)
#define TABBY_FMT_MTM     (1ul << 13)
#define TABBY_FMT_MUS     (1ul << 14)
#define TABBY_FMT_OKT     (1ul << 15)
#define TABBY_FMT_PSM     (1ul << 16)
#define TABBY_FMT_S3I     (1ul << 17)
#define TABBY_FMT_SFX     (1ul << 18)
#define TABBY_FMT_STM     (1ul << 19)
#define TABBY_FMT_STX     (1ul << 20)
#define TABBY_FMT_ULT     (1ul << 21)
#define TABBY_FMT_SBK989  (1ul << 22)  /* 989snd sound and music banks */
#define TABBY_FMT_DSE     (1ul << 23)  /* DSE SWD, SMD and SED */
#define TABBY_FMT_ALL     ((1ul << 24) - 1)

/* Decode-to-PCM call. */
#define TABBY_DEC_WAV     (1ul << 0)
#define TABBY_DEC_AU      (1ul << 1)
#define TABBY_DEC_MP3     (1ul << 2)   /* vendored minimp3 */
#define TABBY_DEC_VORBIS  (1ul << 3)   /* vendored stb_vorbis */
#define TABBY_DEC_FLAC    (1ul << 4)   /* vendored dr_flac */
#define TABBY_DEC_ALL     ((1ul << 5) - 1)

/* Rule sets. A preset names one of these plus its flags and constants. */
#define TABBY_RS_IT          (1ul << 0)
#define TABBY_RS_OPENMPT     (1ul << 1)
#define TABBY_RS_BASS20      (1ul << 2)
#define TABBY_RS_BASS18      (1ul << 3)
#define TABBY_RS_989_PS2     (1ul << 4)
#define TABBY_RS_989_OPENGOAL (1ul << 5)
#define TABBY_RS_DSE_PS2     (1ul << 6)
#define TABBY_RS_AX          (1ul << 7)
#define TABBY_RS_NATIVE      (1ul << 8)
#define TABBY_RS_ALL         ((1ul << 9) - 1)

/* Other features. */
#define TABBY_FEAT_GENERIC_PATH (1ul << 0)  /* stage-by-stage fallback when a fused loop is left out */
#define TABBY_FEAT_SFX_POOL     (1ul << 1)  /* the sound-effects voice pool */
#define TABBY_FEAT_MIDI_IO      (1ul << 2)  /* MIDI parsing and generation; the host supplies ports */
#define TABBY_FEAT_EFFECTS      (1ul << 3)  /* per-bus effect slots and the reverb */
#define TABBY_FEAT_WAVETABLE    (1ul << 4)
#define TABBY_FEAT_SPEECH       (1ul << 5)
#define TABBY_FEAT_PLUGIN_HOST  (1ul << 6)  /* plugin instruments through host callbacks */
#define TABBY_FEAT_FM_OPL       (1ul << 7)  /* OPL generator; no clean-room core exists yet */
#define TABBY_FEAT_DEFAULT      (TABBY_FEAT_GENERIC_PATH | TABBY_FEAT_SFX_POOL | \
                                 TABBY_FEAT_MIDI_IO | TABBY_FEAT_EFFECTS | \
                                 TABBY_FEAT_WAVETABLE | TABBY_FEAT_SPEECH | \
                                 TABBY_FEAT_PLUGIN_HOST)

#ifndef TABBY_FORMATS
#define TABBY_FORMATS TABBY_FMT_ALL
#endif
#ifndef TABBY_DECODERS
#define TABBY_DECODERS TABBY_DEC_ALL
#endif
#ifndef TABBY_RULESETS
#define TABBY_RULESETS TABBY_RS_ALL
#endif
#ifndef TABBY_FEATURES
#define TABBY_FEATURES TABBY_FEAT_DEFAULT
#endif

/* 1 makes a debug build that finds sample points the host lent and then changed or reused
 * (borrow and borrow_changed in tabby/song.h). It costs some time in every render call and
 * more in every commit. */
#ifndef TABBY_CHECK_BORROWED
#define TABBY_CHECK_BORROWED 0
#endif

#if (TABBY_FEATURES) & TABBY_FEAT_FM_OPL
#error "TABBY_FEAT_FM_OPL: libtabby has no OPL core yet, so OPL can't be built in"
#endif

#define TABBY_HAS_FORMAT(f)  (((TABBY_FORMATS) & (f)) != 0)
#define TABBY_HAS_DECODER(d) (((TABBY_DECODERS) & (d)) != 0)
#define TABBY_HAS_RULESET(r) (((TABBY_RULESETS) & (r)) != 0)
#define TABBY_HAS_FEATURE(x) (((TABBY_FEATURES) & (x)) != 0)

#endif
