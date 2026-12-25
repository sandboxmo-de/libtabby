/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The atomic counters behind the single-producer, single-consumer rings
 * (the PCM and byte rings in src/stream/ring.c, the event ring in
 * src/sfx/events.c). Not installed.
 *
 * Each ring has two 32-bit counters, one written only by the producer and
 * one only by the consumer. A side publishes what it has done with a
 * release store of its own counter and sees the other side's work with an
 * acquire load of the other counter. That's all the ordering the rings
 * need, and 32-bit counters keep them lock-free on 32-bit targets such as
 * the Wii's PowerPC, where 64-bit atomics aren't.
 *
 * C11's <stdatomic.h> when the compiler is in C11 mode; otherwise GCC's and
 * Clang's __atomic builtins (GCC 4.7 and later, which includes devkitPPC),
 * which are the same operations. A compiler with neither can still build
 * the rings if the host defines TABBY_HOST_FENCES and two macros,
 * TABBY_HOST_FENCE_ACQUIRE() and TABBY_HOST_FENCE_RELEASE(): an acquire
 * fence placed after a load and a release fence placed before a store
 * (on PowerPC, lwsync for both). The counters are then volatile, aligned
 * 32-bit words, which the platform has to read and write whole. */

#ifndef TABBY_ATOMIC_H
#define TABBY_ATOMIC_H

#include <stdint.h>

#if defined(TABBY_HOST_FENCES)

typedef volatile uint32_t tabby_atomic_u32;

static inline uint32_t tabby_load_acquire(tabby_atomic_u32 *p)
{
	const uint32_t v = *p;
	TABBY_HOST_FENCE_ACQUIRE();
	return v;
}

static inline void tabby_store_release(tabby_atomic_u32 *p, uint32_t v)
{
	TABBY_HOST_FENCE_RELEASE();
	*p = v;
}

static inline uint32_t tabby_load_relaxed(tabby_atomic_u32 *p)
{
	return *p;
}

static inline void tabby_store_relaxed(tabby_atomic_u32 *p, uint32_t v)
{
	*p = v;
}

#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L && !defined(__STDC_NO_ATOMICS__)

#include <stdatomic.h>

typedef _Atomic uint32_t tabby_atomic_u32;

static inline uint32_t tabby_load_acquire(tabby_atomic_u32 *p)
{
	return atomic_load_explicit(p, memory_order_acquire);
}

static inline void tabby_store_release(tabby_atomic_u32 *p, uint32_t v)
{
	atomic_store_explicit(p, v, memory_order_release);
}

static inline uint32_t tabby_load_relaxed(tabby_atomic_u32 *p)
{
	return atomic_load_explicit(p, memory_order_relaxed);
}

static inline void tabby_store_relaxed(tabby_atomic_u32 *p, uint32_t v)
{
	atomic_store_explicit(p, v, memory_order_relaxed);
}

#elif defined(__GNUC__) || defined(__clang__)

typedef uint32_t tabby_atomic_u32;

static inline uint32_t tabby_load_acquire(tabby_atomic_u32 *p)
{
	return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static inline void tabby_store_release(tabby_atomic_u32 *p, uint32_t v)
{
	__atomic_store_n(p, v, __ATOMIC_RELEASE);
}

static inline uint32_t tabby_load_relaxed(tabby_atomic_u32 *p)
{
	return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static inline void tabby_store_relaxed(tabby_atomic_u32 *p, uint32_t v)
{
	__atomic_store_n(p, v, __ATOMIC_RELAXED);
}

#else
#error "no atomics for the rings: build as C11, with GCC or Clang, or define TABBY_HOST_FENCES (src/tabby-atomic.h)"
#endif

#if defined(TABBY_ATOMIC_HOOK)

/* For tests: with TABBY_ATOMIC_HOOK defined, tabby_atomic_hook(), which the
 * test supplies, is called before and after every access. A test can run
 * the other side there, as an interrupt would. */
void tabby_atomic_hook(void);

static inline uint32_t tabby_load_acquire_hooked(tabby_atomic_u32 *p)
{
	uint32_t v;

	tabby_atomic_hook();
	v = tabby_load_acquire(p);
	tabby_atomic_hook();
	return v;
}

static inline void tabby_store_release_hooked(tabby_atomic_u32 *p, uint32_t v)
{
	tabby_atomic_hook();
	tabby_store_release(p, v);
	tabby_atomic_hook();
}

static inline uint32_t tabby_load_relaxed_hooked(tabby_atomic_u32 *p)
{
	uint32_t v;

	tabby_atomic_hook();
	v = tabby_load_relaxed(p);
	tabby_atomic_hook();
	return v;
}

static inline void tabby_store_relaxed_hooked(tabby_atomic_u32 *p, uint32_t v)
{
	tabby_atomic_hook();
	tabby_store_relaxed(p, v);
	tabby_atomic_hook();
}

#define tabby_load_acquire tabby_load_acquire_hooked
#define tabby_store_release tabby_store_release_hooked
#define tabby_load_relaxed tabby_load_relaxed_hooked
#define tabby_store_relaxed tabby_store_relaxed_hooked

#endif

#endif
