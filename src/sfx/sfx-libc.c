/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The malloc()/free() allocator the effects pool uses when the options don't
 * name one. It's in its own file so the rest of the pool never refers to the
 * libc heap. */

#include <stdlib.h>

#include "tabby/sfx.h"

const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

static void *sfx_libc_alloc(void *user, size_t size)
{
	(void)user;
	return malloc(size);
}

static void sfx_libc_free(void *user, void *ptr, size_t size)
{
	(void)user;
	(void)size;
	free(ptr);
}

const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void)
{
	static const struct tabby_sfx_allocator a = { sfx_libc_alloc, sfx_libc_free, NULL };
	return &a;
}
