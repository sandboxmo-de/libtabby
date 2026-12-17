/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The volume and pan BASS sends to a music's DirectSound buffer
 * (include/tabby/sfx.h, docs/sfx-api.md), from generated tables. It's a
 * file of its own so a program that doesn't call these doesn't link the
 * tables.
 *
 * BASS works the volume out as trunc(ln(v / maxvol) * C) on the x87. Taken
 * exactly, that's -k for the largest k with v / maxvol < t_k = exp(-k / C),
 * and the header has floor(2^64 * t_k). The x87's roundings would only
 * change a result if v / maxvol came very close to a t_k, and the
 * generator checks that none does for maxvol up to 10000, so at 53 bits
 * the exact answer is BASS's.
 *
 * At 24 bits the division and the product are rounded to single precision.
 * The ratio is rounded here exactly as the x87 rounds it, and compared with
 * the same thresholds. Then the product's rounding carries |y| up to k + 1
 * when the ratio is at most s_k, the point where |y| is half a 24-bit step
 * below k + 1, which the header also has. */

#include <stdint.h>

#include "tabby/sfx.h"

#include "sfx-bass-tables.h"

/* v / m < t, for t = floor(2^64 * t_k): v * 2^64 against m * t, in 64-bit
 * pieces (v and m are below 2^14) */
static int ratio_below(uint32_t v, uint32_t m, uint64_t t)
{
	uint64_t lo = (t & 0xffffffffu) * m;
	uint64_t mid = (t >> 32) * m + (lo >> 32);
	uint64_t vv = (uint64_t)v << 32;

	return vv < mid || (vv == mid && (lo & 0xffffffffu) != 0);
}

/* v / m (below 1) rounded to 24 bits, ties to even, times 2^64 */
static uint64_t ratio_24bit(uint32_t v, uint32_t m)
{
	uint64_t num = v, q, r;
	int e = 0;

	while (num < ((uint64_t)m << 23)) {
		num <<= 1;
		e++;
	}
	q = num / m;
	r = num % m;
	if (2 * r > m || (2 * r == m && (q & 1)))
		q++;
	if (q == (UINT64_C(1) << 24)) {
		q >>= 1;
		e--;
	}
	return q << (64 - e);
}

int32_t tabby_sfx_bass_attenuation(uint32_t v, uint32_t maxvol, unsigned flags)
{
	uint32_t lo, hi;
	uint64_t x = 0;
	int bits24 = (flags & TABBY_SFX_BASS_X87_24BIT) != 0;

	if (maxvol < 1 || maxvol > TABBY_SFX_BASS_MAXVOL)
		return TABBY_SFX_VOLUME_MIN;
	if ((flags & TABBY_SFX_BASS18) && maxvol != 100 && maxvol != 1000)
		return TABBY_SFX_VOLUME_MIN;
	if (v > maxvol)
		v = maxvol;

	if (flags & TABBY_SFX_BASS_CURVE_VOL)
		return (int32_t)((uint64_t)v * 10000 / maxvol) - 10000;
	if (!v)
		return TABBY_SFX_VOLUME_MIN;
	if (v == maxvol)
		return 0;
	if ((flags & TABBY_SFX_BASS18) && v == 1)
		return -7000;

	/* the largest k whose threshold the ratio is below; t_0 is 1 */
	if (bits24)
		x = ratio_24bit(v, maxvol);
	lo = 0;
	hi = TABBY_SFX_BASS_STEPS - 1;
	while (lo < hi) {
		uint32_t mid = (lo + hi + 1) / 2;
		int below = bits24 ? (x <= tabby_sfx_bass_t[mid]) : ratio_below(v, maxvol, tabby_sfx_bass_t[mid]);

		if (below)
			lo = mid;
		else
			hi = mid - 1;
	}
	if (bits24 && x <= tabby_sfx_bass_s[lo])
		lo++;
	return -(int32_t)lo;
}

int32_t tabby_sfx_bass_pan(int32_t pan, unsigned flags)
{
	if (pan < -100)
		pan = -100;
	else if (pan > 100)
		pan = 100;
	if (flags & TABBY_SFX_BASS_CURVE_PAN)
		return 100 * pan;
	return (flags & TABBY_SFX_BASS18) ? tabby_sfx_bass_pan18[pan + 100] : tabby_sfx_bass_pan20[pan + 100];
}
