/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Checks the tables stb_vorbis makes at setup against fixed hashes: the inverse
 * MDCT's factors and the window for all eight block sizes, and floor 0's bark
 * map with its cosines.
 *
 * The tables need pi. C99 doesn't define M_PI, so some platforms' math.h has it
 * and some don't, and stb_vorbis brings its own value for the second kind. This
 * test takes M_PI away before it includes stb_vorbis, so every platform checks
 * that value. The hashes come from a build that used macOS's M_PI. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#undef M_PI
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_NO_STDIO
#include "../../src/bundled/stb_vorbis/stb_vorbis.c"

#define VTT_BASIS UINT64_C(0xcbf29ce484222325)

/* 64-bit FNV-1a over the bits of each value, low byte first */
static uint64_t vtt_hash(uint64_t h, uint32_t bits)
{
	int i;

	for (i = 0; i < 4; i++) {
		h ^= (bits >> (8 * i)) & 0xFF;
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

static uint64_t vtt_floats(const float *v, int n)
{
	uint64_t h = VTT_BASIS;
	int i;

	for (i = 0; i < n; i++) {
		uint32_t bits;

		memcpy(&bits, &v[i], 4);
		h = vtt_hash(h, bits);
	}
	return h;
}

static int vtt_check(const char *name, int n, uint64_t got, uint64_t want)
{
	if (got == want)
		return 0;
	printf("FAIL %s, block size %d: %016llx, not %016llx\n", name, n, (unsigned long long)got,
		(unsigned long long)want);
	return 1;
}

int main(void)
{
	static const struct {
		uint64_t a, b, c, window, floor0;
	} want[8] = {
		{ UINT64_C(0x766a7a9d3efdd561), UINT64_C(0xc48026a0cc7a773a), UINT64_C(0xe3a4fc88b079663d),
		  UINT64_C(0x342414ae4ae529e4), UINT64_C(0x78496f5c7f37743e) }, /* 64 */
		{ UINT64_C(0x13ecc7f5a26909a1), UINT64_C(0x2ebb2f4df7883938), UINT64_C(0x73bdb6578a86271d),
		  UINT64_C(0x4f520b3ccb0ec29e), UINT64_C(0xebd877e7be96a950) }, /* 128 */
		{ UINT64_C(0x0830cf6e4b6caaf1), UINT64_C(0xff715b94ae15b61c), UINT64_C(0x5ec41137dcb0f559),
		  UINT64_C(0xd2aeed6d737d62e1), UINT64_C(0xd77a853b9d1d284f) }, /* 256 */
		{ UINT64_C(0xd37b504edff33c91), UINT64_C(0x7769fb7cf87dc708), UINT64_C(0x8def94517a29a235),
		  UINT64_C(0x9792a99df359a1fa), UINT64_C(0xae7838a0fe66ee52) }, /* 512 */
		{ UINT64_C(0xd9fc86679bed0401), UINT64_C(0xb8f1fe429fdb9473), UINT64_C(0x37ccf745fa5cb4b5),
		  UINT64_C(0xbe9ff4b704704336), UINT64_C(0xf90eff76a2fed810) }, /* 1024 */
		{ UINT64_C(0xf11aaaebc94f04c1), UINT64_C(0x9970891709b317c8), UINT64_C(0xe9682d5b6111ee9d),
		  UINT64_C(0x67a52fff113207fb), UINT64_C(0x4cbbf53d4a9525a7) }, /* 2048 */
		{ UINT64_C(0x410bd431ad547079), UINT64_C(0x1227e8df13660522), UINT64_C(0x73349f659e92d2ed),
		  UINT64_C(0xc4b64e4b5cf61fd9), UINT64_C(0xabf111091e38e70f) }, /* 4096 */
		{ UINT64_C(0x53ec10f5b2968589), UINT64_C(0x80568bc149a58c96), UINT64_C(0xb191afff1f5360c5),
		  UINT64_C(0xd1d458afc4735e05), UINT64_C(0x8b51feaae95ea267) }, /* 8192 */
	};
	static double mem[32768];
	static float a[4096], b[4096], c[2048], window[4096], cosines[4096];
	int k, fails = 0;

	for (k = 0; k < 8; k++) {
		const int n = 64 << k;
		stb_vorbis_alloc alloc;
		stb_vorbis f;
		Floor0 g;
		uint64_t h;
		int i;

		compute_twiddle_factors(n, a, b, c);
		compute_window(n, window);
		fails += vtt_check("A", n, vtt_floats(a, n / 2), want[k].a);
		fails += vtt_check("B", n, vtt_floats(b, n / 2), want[k].b);
		fails += vtt_check("C", n, vtt_floats(c, n / 4), want[k].c);
		fails += vtt_check("window", n, vtt_floats(window, n / 2), want[k].window);

		/* the cosines are doubles, whose last bit can depend on the C library,
		 * so they're compared as floats */
		alloc.alloc_buffer = (char *)mem;
		alloc.alloc_buffer_length_in_bytes = (int)sizeof(mem);
		vorbis_init(&f, &alloc);
		memset(&g, 0, sizeof(g));
		g.rate = 44100;
		g.bark_map_size = 256;
		if (!floor0_init_map(&f, &g, 0, n / 2)) {
			printf("FAIL floor 0, block size %d: no memory\n", n);
			return 1;
		}
		for (i = 0; i < g.runs[0]; i++)
			cosines[i] = (float)g.run_cos[0][i];
		h = vtt_floats(cosines, g.runs[0]);
		for (i = 0; i < g.runs[0]; i++)
			h = vtt_hash(h, g.run_end[0][i]);
		fails += vtt_check("floor 0", n, h, want[k].floor0);
	}
	if (!fails)
		printf("ok   Vorbis setup tables match for all block sizes\n");
	return fails ? 1 : 0;
}
