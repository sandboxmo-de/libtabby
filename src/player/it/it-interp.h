/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The interpolation kernels (SPEC-player-it-mixer 3.1) for one kind of
 * sample. it-mix.c includes this file once per kind, after defining
 *
 *   POINT     the type of a sample point, int8_t or int16_t
 *   CHANS     1 or 2
 *   NAME(k)   the name of kernel k for this kind
 *
 * Each kernel writes n frames of values at 16-bit scale to o, a pair per
 * frame for a stereo sample. s is the sample's frame 0. The caller sees to
 * it that every point the kernel reads around these positions is there. */

/* A sum with FRAC fraction bits, at 16-bit scale */
#define SCALED(sum, frac) ((sum) >> (sizeof(POINT) == 1 ? (frac) - 8 : (frac)))

/* The loop every kernel runs. For each output frame, p points at the current
 * frame and f is the position's fraction; setup declares what the kernel
 * derives from f, and value(c) is the result for channel c. */
#define EACH_FRAME(setup, value) \
	do { \
		const POINT *p = s + (ptrdiff_t)(pos >> 32) * CHANS; \
		const uint32_t f = (uint32_t)pos; \
		setup; \
		*o++ = value(0); \
		if (CHANS == 2) \
			*o++ = value(1); \
		pos += inc; \
	} while (--n)

/* The point k frames from the current one */
#define PT(k, c) ((int32_t)p[(k) * CHANS + (c)])

static void NAME(nearest)(const POINT *s, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
#define VALUE(c) (PT(0, c) * (sizeof(POINT) == 1 ? 256 : 1))
	EACH_FRAME((void)f, VALUE);
#undef VALUE
}

static void NAME(linear)(const POINT *s, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
#define VALUE(c) (sizeof(POINT) == 1 ? PT(0, c) * 256 + t * (PT(1, c) - PT(0, c)) \
	: PT(0, c) + ((t * (PT(1, c) - PT(0, c))) >> 8))
	EACH_FRAME(const int32_t t = (int32_t)(f >> 24), VALUE);
#undef VALUE
}

static void NAME(cubic)(const POINT *s, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
#define VALUE(c) SCALED(W[0] * PT(-1, c) + W[1] * PT(0, c) + W[2] * PT(1, c) + W[3] * PT(2, c), 14)
	EACH_FRAME(const int16_t *W = &it_cubic[(f >> 22) * 4], VALUE);
#undef VALUE
}

static void NAME(polyphase)(const POINT *s, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
#define VALUE(c) SCALED(((W[0] * PT(-3, c) + W[1] * PT(-2, c) + W[2] * PT(-1, c) + W[3] * PT(0, c)) >> 1) \
	+ ((W[4] * PT(1, c) + W[5] * PT(2, c) + W[6] * PT(3, c) + W[7] * PT(4, c)) >> 1), 14)
	EACH_FRAME(const int16_t *W = &it_sinc[(((f >> 16) + 16) >> 5) * 8], VALUE);
#undef VALUE
}

static void NAME(gaussian)(const POINT *s, int64_t pos, int64_t inc, uint32_t n, int32_t *o)
{
#define VALUE(c) SCALED(G[255 - i] * PT(-1, c) + G[511 - i] * PT(0, c) + G[256 + i] * PT(1, c) \
	+ G[i] * PT(2, c), 15)
	EACH_FRAME(const int16_t *G = it_gauss; const uint32_t i = f >> 24, VALUE);
#undef VALUE
}

static void NAME(interpolate)(const void *src, int64_t pos, int64_t inc, uint32_t n, int32_t *o, int mode)
{
	const POINT *s = (const POINT *)src;

	switch (mode) {
	case TABBY_INTERP_LINEAR:
		NAME(linear)(s, pos, inc, n, o);
		break;
	case TABBY_INTERP_CUBIC:
		NAME(cubic)(s, pos, inc, n, o);
		break;
	case TABBY_INTERP_POLYPHASE:
		NAME(polyphase)(s, pos, inc, n, o);
		break;
	case TABBY_INTERP_GAUSSIAN:
		NAME(gaussian)(s, pos, inc, n, o);
		break;
	default:
		NAME(nearest)(s, pos, inc, n, o);
		break;
	}
}

#undef PT
#undef EACH_FRAME
#undef SCALED
#undef POINT
#undef CHANS
#undef NAME
