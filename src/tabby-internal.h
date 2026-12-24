/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Small helpers shared by the library's sources. Not installed. */
#ifndef TABBY_INTERNAL_H
#define TABBY_INTERNAL_H

#include <stdint.h>

#define TABBY_MIN(a, b) ((a) < (b) ? (a) : (b))
#define TABBY_MAX(a, b) ((a) > (b) ? (a) : (b))

/* floor(x / 2^n) for 0 <= n < 64, without shifting a negative number (which C leaves to the
 * implementation) */
static inline int64_t tabby_floor_shr64(int64_t x, unsigned n)
{
	if (x >= 0)
		return (int64_t)((uint64_t)x >> n);
	return -(int64_t)(((uint64_t)(-(x + 1)) >> n) + 1);
}

/* A compile-time check that works in C99: the array size goes negative when cond is false.
 * msg is only there for the reader. */
#define TABBY_STATIC_ASSERT(cond, msg) TABBY_STATIC_ASSERT_AT_(cond, __LINE__)
#define TABBY_STATIC_ASSERT_AT_(cond, line) TABBY_STATIC_ASSERT_JOIN_(cond, line)
#define TABBY_STATIC_ASSERT_JOIN_(cond, line) \
	typedef char tabby_static_assert_line_##line[(cond) ? 1 : -1]

/* For the per-sample helpers in the mixing loops. */
#if defined(__GNUC__) || defined(__clang__)
#define TABBY_ALWAYS_INLINE __attribute__((always_inline))
#else
#define TABBY_ALWAYS_INLINE
#endif

#endif
