/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* tabby-dump: prints the structural dump of a module (TESTPLAN-song-loaders
 * section 3) as libtabby imports it.
 *
 *   tabby-dump [-r it|bass20|bass18] [-s] [-p] FILE
 *
 * -r picks the import rule set (default: the format's own default), -s
 * imports structure only, -p imports in the partial out-of-memory mode. The
 * exit status is 0 when the dump was printed, whatever the import's result,
 * and 1 for a usage or file error, or when a cell holds a type the dump has
 * no name for (TESTPLAN 3.6). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "song-dump.h"

static unsigned char *read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf = NULL;
	size_t cap = 0, len = 0;

	if (!f)
		return NULL;
	for (;;) {
		size_t n;

		if (len == cap) {
			unsigned char *b;

			cap = cap ? cap * 2 : 65536;
			b = (unsigned char *)realloc(buf, cap);
			if (!b) {
				free(buf);
				fclose(f);
				return NULL;
			}
			buf = b;
		}
		n = fread(buf + len, 1, cap - len, f);
		len += n;
		if (n == 0)
			break;
	}
	fclose(f);
	*size = len;
	return buf;
}

static int usage(void)
{
	fprintf(stderr, "usage: tabby-dump [-r it|bass20|bass18] [-s] [-p] FILE\n");
	return 1;
}

int main(int argc, char **argv)
{
	int ruleset = TABBY_SONG_RULES_DEFAULT, flags = 0, i, result;
	const char *path = NULL;
	unsigned char *data;
	size_t size = 0;
	char *text;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
			ruleset = tabby_song_dump_ruleset(argv[++i]);
			if (ruleset < 0)
				return usage();
		} else if (strcmp(argv[i], "-s") == 0) {
			flags |= TABBY_DUMP_STRUCTURE_ONLY;
		} else if (strcmp(argv[i], "-p") == 0) {
			flags |= TABBY_DUMP_PARTIAL;
		} else if (argv[i][0] == '-' || path) {
			return usage();
		} else {
			path = argv[i];
		}
	}
	if (!path)
		return usage();
	data = read_file(path, &size);
	if (!data) {
		fprintf(stderr, "tabby-dump: can't read %s\n", path);
		return 1;
	}
	text = tabby_song_dump(data, size, ruleset, flags, NULL, &result);
	free(data);
	if (!text && result == TABBY_SONG_DUMP_UNNAMED) {
		fprintf(stderr, "tabby-dump: a cell holds a type the dump has no name for\n");
		return 1;
	}
	if (!text) {
		fprintf(stderr, "tabby-dump: out of memory\n");
		return 1;
	}
	fputs(text, stdout);
	free(text);
	return 0;
}
