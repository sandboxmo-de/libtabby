/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

#include "tabby/config.h"
#include "tabby/version.h"

const char *tabby_version_string(void)
{
	return TABBY_VERSION_STRING;
}

void tabby_build_info(struct tabby_build_info *out)
{
	out->version = TABBY_VERSION;
	out->formats = (uint32_t)(TABBY_FORMATS);
	out->decoders = (uint32_t)(TABBY_DECODERS);
	out->rulesets = (uint32_t)(TABBY_RULESETS);
	out->features = (uint32_t)(TABBY_FEATURES);
}
