/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The malloc()/free() allocator tabby_decode uses by default. */

/* Kept apart from the readers so that they never call the libc heap
 * themselves: a program that always passes its own allocator still links
 * this, but nothing in it runs. */

#include <stdlib.h>

#include "decode-internal.h"

static void *tabby_dec_libc_alloc(void *user, size_t size)
{
	(void)user;
	return malloc(size);
}

static void tabby_dec_libc_free(void *user, void *ptr, size_t size)
{
	(void)user;
	(void)size;
	free(ptr);
}

static const struct tabby_decode_allocator tabby_dec_libc = { tabby_dec_libc_alloc, tabby_dec_libc_free, NULL };

const struct tabby_decode_allocator *tabby_dec_libc_allocator(void)
{
	return &tabby_dec_libc;
}
