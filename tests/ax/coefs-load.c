/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Checks tabby_ax_src_coefs_from_be: reads a 4096-byte big-endian table (the probe's table
 * output) and expects it to load back as the built-in table. Also checks a few words by hand
 * for the sign and byte order. */

#include <stdio.h>
#include <string.h>

#include "tabby/ax.h"

int main(int argc, char **argv)
{
	static uint8_t be[2 * TABBY_AX_SRC_COEFS];
	static int16_t out[TABBY_AX_SRC_COEFS];
	static const uint8_t words[8] = { 0x80, 0x00, 0x7f, 0xff, 0xff, 0xff, 0x01, 0x02 };
	static const int16_t want[4] = { -32768, 32767, -1, 0x0102 };
	FILE *f;
	int i;

	if (argc < 2) {
		fprintf(stderr, "usage: %s <table.bin>\n", argv[0]);
		return 2;
	}
	f = fopen(argv[1], "rb");
	if (f == NULL || fread(be, 1, sizeof(be), f) != sizeof(be)) {
		fprintf(stderr, "%s: can't read 4096 bytes\n", argv[1]);
		return 1;
	}
	fclose(f);

	tabby_ax_src_coefs_from_be(out, be);
	if (memcmp(out, tabby_ax_src_coefs_default, sizeof(out)) != 0) {
		printf("FAIL loaded table differs from the built-in one\n");
		return 1;
	}

	memset(be, 0, sizeof(be));
	memcpy(be, words, sizeof(words));
	tabby_ax_src_coefs_from_be(out, be);
	for (i = 0; i < 4; i++) {
		if (out[i] != want[i]) {
			printf("FAIL word %d: got %d, want %d\n", i, out[i], want[i]);
			return 1;
		}
	}
	printf("ok   table loader\n");
	return 0;
}
