/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

#ifndef TABBY_VERSION_H
#define TABBY_VERSION_H

#include <stdint.h>

#define TABBY_VERSION_MAJOR 0
#define TABBY_VERSION_MINOR 0
#define TABBY_VERSION_PATCH 0
#define TABBY_VERSION_STRING "0.0.0"

/* major << 16 | minor << 8 | patch */
#define TABBY_VERSION \
	((TABBY_VERSION_MAJOR << 16) | (TABBY_VERSION_MINOR << 8) | TABBY_VERSION_PATCH)

#ifdef __cplusplus
extern "C" {
#endif

/* The version and masks the library was built with, which can differ from the headers a
 * program was compiled against. */
struct tabby_build_info {
	uint32_t version;     /* TABBY_VERSION */
	uint32_t formats;     /* TABBY_FORMATS */
	uint32_t decoders;    /* TABBY_DECODERS */
	uint32_t rulesets;    /* TABBY_RULESETS */
	uint32_t features;    /* TABBY_FEATURES */
};

const char *tabby_version_string(void);
void tabby_build_info(struct tabby_build_info *out);

#ifdef __cplusplus
}
#endif

#endif
