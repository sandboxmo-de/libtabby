/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* A small program that uses the library the way a game would, for
 * tools/check-reach.sh to link and inspect. It touches every component that
 * the build turned on (TABBY_REACH_AX, TABBY_REACH_DECODE, TABBY_REACH_SFX,
 * TABBY_REACH_STREAM, TABBY_REACH_SONG) and prints one line per call. */

#include <stdio.h>
#include <string.h>

#include "tabby/config.h"
#include "tabby/version.h"

#ifdef TABBY_REACH_AX
#include "tabby/ax.h"
#endif

#ifdef TABBY_REACH_SFX
#include "tabby/sfx.h"

/* a pool with the default allocator, one looping voice, one block mixed */
static int reach_sfx(void)
{
	static const int16_t pcm[4] = { 0, 8000, 0, -8000 };
	int32_t acc[2 * 64];
	tabby_sfx *s;
	tabby_sfx_sound_id snd;
	tabby_sfx_voice_id v;

	memset(acc, 0, sizeof(acc));
	if (tabby_sfx_create(&s, NULL) != TABBY_SFX_OK
	    || tabby_sfx_sound_from_pcm(s, pcm, 4, 16, 1, 44100, 1, &snd) != TABBY_SFX_OK
	    || tabby_sfx_voice_create(s, snd, &v) != TABBY_SFX_OK
	    || tabby_sfx_voice_play(s, v, 1) != TABBY_SFX_OK
	    || tabby_sfx_mix_s32(s, acc, 64) != TABBY_SFX_OK) {
		printf("sfx    failed\n");
		return 1;
	}
	printf("sfx    frame 1 left %ld, BASS volume at 50/100 %ld\n", (long)acc[2],
	       (long)tabby_sfx_bass_attenuation(50, 100, TABBY_SFX_BASS20));
	tabby_sfx_destroy(s);
	return 0;
}
#endif

#ifdef TABBY_REACH_SONG
#include "tabby/song.h"

/* an IT file with one 4-point sample and one empty 64-row pattern, imported
 * with the default allocator and its edge records made for both rule sets */
static int reach_song(void)
{
	static unsigned char f[384];
	struct tabby_song song;
	const struct tabby_song_sample *smp;
	size_t n;

	memset(f, 0, sizeof(f));
	memcpy(f, "IMPM", 4);
	f[0x20] = 1;                            /* one order */
	f[0x24] = 1;                            /* one sample */
	f[0x26] = 1;                            /* one pattern */
	f[0x28] = 0x14; f[0x29] = 2;
	f[0x2A] = 0x14; f[0x2B] = 2;
	f[0x2C] = 9;
	f[0x30] = 128; f[0x31] = 48; f[0x32] = 6; f[0x33] = 125; f[0x34] = 128;
	memset(f + 0x40, 32, 64);
	memset(f + 0x80, 64, 64);
	f[0xC0] = 0;                            /* the order list */
	n = 0xCD;                               /* past both offset tables and the MODU word */
	f[0xC1] = (unsigned char)n;             /* sample header offset */
	memcpy(f + n, "IMPS", 4);
	f[n + 0x11] = 64;
	f[n + 0x12] = 1;
	f[n + 0x13] = 64;
	f[n + 0x2E] = 1;
	f[n + 0x30] = 4;
	f[n + 0x3C] = 0xAC; f[n + 0x3D] = 0x20;
	f[n + 0x48] = (unsigned char)(n + 80);
	f[n + 0x49] = (unsigned char)((n + 80) >> 8);
	n += 80;
	f[n] = 1; f[n + 1] = 2; f[n + 2] = 3; f[n + 3] = 4;
	n += 4;
	f[0xC5] = (unsigned char)n;             /* pattern offset */
	f[0xC6] = (unsigned char)(n >> 8);
	f[n + 2] = 64;
	n += 8 + 64;

	if (tabby_song_import(f, n, NULL, &song) != TABBY_SONG_OK
	    || tabby_song_bank_prepare(song.bank, TABBY_SONG_RULES_BASS20) != TABBY_SONG_OK) {
		printf("song   failed\n");
		return 1;
	}
	smp = tabby_song_bank_sample(song.bank, 1);
	printf("song   %u sample, %lu points, %lu bytes held\n", (unsigned)tabby_song_bank_count(song.bank),
	       smp ? (unsigned long)smp->length : 0ul,
	       (unsigned long)(tabby_song_bank_bytes(song.bank) + tabby_song_instruments_bytes(song.instruments)
	                       + tabby_song_sequence_bytes(song.sequence)));
	tabby_song_release(&song);
	return 0;
}
#endif

#ifdef TABBY_REACH_DECODE
#include "tabby/decode.h"
#include "../decode/decode-vectors.h"
#include "../decode/flac-vectors.h"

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

#ifdef TABBY_REACH_STREAM
#include "tabby/stream.h"

/* the Vorbis vector (or the WAV, in a build without Vorbis) streamed through
 * the music player at 48 kHz */
static int reach_stream(void)
{
	struct tabby_build_info bi;
	struct tabby_music_options mo;
	int32_t acc[2 * 256];
	tabby_stream *s;
	tabby_music *m;
	tabby_music_id id;
	struct tabby_music_status st;

	memset(acc, 0, sizeof(acc));
	tabby_music_options_default(&mo);
	mo.rate = 48000;
	tabby_build_info(&bi);
	if ((bi.decoders & TABBY_DEC_VORBIS)
		    ? tabby_stream_open_memory(&s, tdv_vorbis_stereo, sizeof(tdv_vorbis_stereo), NULL) != TABBY_DECODE_OK
		    : tabby_stream_open_memory(&s, reach_wav, sizeof(reach_wav), NULL) != TABBY_DECODE_OK) {
		printf("stream failed to open\n");
		return 1;
	}
	if (tabby_music_create(&m, &mo) != TABBY_SFX_OK) {
		tabby_stream_close(s);
		printf("music  failed\n");
		return 1;
	}
	if (tabby_music_add(m, s, &id) != TABBY_SFX_OK) {
		tabby_stream_close(s);
		tabby_music_destroy(m);
		printf("music  failed\n");
		return 1;
	}
	if (tabby_music_play(m, id, (bi.decoders & TABBY_DEC_VORBIS) ? 1000 : 2, TABBY_STREAM_LOOP_WHOLE) != TABBY_SFX_OK
	    || tabby_music_fade(m, id, 5000, 128, TABBY_MUSIC_FADE_KEEP) != TABBY_SFX_OK
	    || tabby_music_mix_s32(m, acc, 256) != TABBY_SFX_OK
	    || tabby_music_status(m, id, &st) != TABBY_SFX_OK) {
		tabby_music_destroy(m);
		printf("music  failed\n");
		return 1;
	}
	printf("music  at frame %lu, volume %lu, last left %ld\n", (unsigned long)st.position,
	       (unsigned long)st.volume, (long)acc[2 * 255]);
	tabby_music_destroy(m);
	return 0;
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
	fails += reach_decode("flac", TABBY_DEC_FLAC, tdf_noise8_mono, sizeof(tdf_noise8_mono));
#endif
#ifdef TABBY_REACH_SFX
	fails += reach_sfx();
#endif
#ifdef TABBY_REACH_STREAM
	fails += reach_stream();
#endif
#ifdef TABBY_REACH_SONG
	fails += reach_song();
#endif
	return fails ? 1 : 0;
}
