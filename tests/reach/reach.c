/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* A small program that uses the library the way a game would, for
 * tools/check-reach.sh to link and inspect. It touches every component that
 * the build turned on (TABBY_REACH_AX, TABBY_REACH_DECODE) and prints one
 * line per call. */

#include <stdio.h>
#include <string.h>

#include "tabby/config.h"
#include "tabby/version.h"

#ifdef TABBY_REACH_AX
#include "tabby/ax.h"
#endif

#ifdef TABBY_REACH_DECODE
#include "tabby/decode.h"
#include "../decode/decode-vectors.h"

/* a mono 16-bit WAV with four samples */
static const unsigned char reach_wav[] = {
	'R', 'I', 'F', 'F', 44, 0, 0, 0, 'W', 'A', 'V', 'E',
	'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0, 0x44, 0xAC, 0, 0, 0x88, 0x58, 1, 0, 2, 0, 16, 0,
	'd', 'a', 't', 'a', 8, 0, 0, 0, 0, 0, 0xFF, 0x3F, 0, 0, 0x01, 0xC0,
};

/* the same as an 8-bit linear AU */
static const unsigned char reach_au[] = {
	'.', 's', 'n', 'd', 0, 0, 0, 24, 0, 0, 0, 4, 0, 0, 0, 2, 0, 0, 0xAC, 0x44, 0, 0, 0, 1,
	0x00, 0x3F, 0x00, 0xC0,
};

/* bit is the reader's TABBY_DEC_* bit; a reader the library was built without has to
 * refuse the file (as unsupported, or as an unknown format for bare MP3 frames) */
static int reach_decode(const char *what, unsigned long bit, const void *d, size_t n)
{
	struct tabby_build_info bi;
	struct tabby_pcm pcm;
	int r = tabby_decode(d, n, NULL, &pcm);

	tabby_build_info(&bi);
	if (!(bi.decoders & bit)) {
		if (r == TABBY_DECODE_ERR_UNSUPPORTED || r == TABBY_DECODE_ERR_FORMAT) {
			printf("%-6s not in this build\n", what);
			return 0;
		}
		printf("%-6s not in this build, but tabby_decode returned %d\n", what, r);
		return 1;
	}

	if (r == TABBY_DECODE_OK) {
		printf("%-6s %s, %lu frames, %d channels\n", what, tabby_decode_format_name(pcm.format),
		       (unsigned long)pcm.frames, pcm.channels);
		tabby_decode_free(&pcm);
		return 0;
	}
	printf("%-6s error %d\n", what, r);
	return 1;
}
#endif

int main(void)
{
	int fails = 0;

	printf("libtabby %s\n", tabby_version_string());
#ifdef TABBY_REACH_AX
	{
		static const uint8_t frame[8] = { 0x10, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE };
		static const int16_t coefs[16] = { 2048, 0 };
		int16_t yn1 = 0, yn2 = 0, out[14];

		tabby_ax_adpcm_decode_frame(frame, coefs, &yn1, &yn2, out);
		printf("ax     adpcm frame, last sample %d\n", out[13]);
	}
#endif
#ifdef TABBY_REACH_DECODE
	fails += reach_decode("wav", TABBY_DEC_WAV, reach_wav, sizeof(reach_wav));
	fails += reach_decode("au", TABBY_DEC_AU, reach_au, sizeof(reach_au));
	fails += reach_decode("mp3", TABBY_DEC_MP3, tdv_cbr_mono, sizeof(tdv_cbr_mono));
	fails += reach_decode("vorbis", TABBY_DEC_VORBIS, tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo));
#endif
	return fails ? 1 : 0;
}
