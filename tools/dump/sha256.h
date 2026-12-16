/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

#ifndef TABBY_DUMP_SHA256_H
#define TABBY_DUMP_SHA256_H

#include <stddef.h>
#include <stdint.h>

struct sha256 {
	uint32_t h[8];
	uint64_t len;
	uint8_t buf[64];
	size_t fill;
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, size_t n);
/* Finishes and writes 64 lowercase hex digits and a NUL */
void sha256_hex(struct sha256 *s, char out[65]);
void sha256_of(const void *data, size_t n, char out[65]);

#endif
