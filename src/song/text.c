/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Names and messages to UTF-8 from CP437 or Windows-1252 (SPEC-song 13). */

#include "song-internal.h"
#include "codepage-tables.h"

uint32_t tabby_song_codepoint(uint8_t b, int codepage)
{
	return codepage == TABBY_SONG_WINDOWS1252 ? tabby_cp1252[b] : tabby_cp437[b];
}

/* Every code point in the tables is below 0x10000, so at most 3 bytes */
static size_t put_utf8(uint32_t cp, char *out)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	out[0] = (char)(0xE0 | (cp >> 12));
	out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[2] = (char)(0x80 | (cp & 0x3F));
	return 3;
}

size_t tabby_song_message_line(const uint8_t *src, size_t n, uint8_t *out)
{
	size_t len = 0;

	while (len < n && src[len] != 0)
		len++;
	while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r'
	    || src[len - 1] == '\n'))
		len--;
	for (n = 0; n < len; n++)
		out[n] = src[n];
	out[len] = '\n';
	return len + 1;
}

uint8_t tabby_song_name_blank(const uint8_t *name, size_t n)
{
	size_t i;

	for (i = 0; i < n && i < 25; i++)
		if (name[i] != 0 && name[i] != ' ')
			return 0;
	return 1;
}

size_t tabby_song_to_utf8(const uint8_t *src, size_t n, int codepage, int message, char *out,
	size_t outsize)
{
	size_t len = 0, i;
	char tmp[3];

	if (outsize == 0)
		return 0;
	for (i = 0; i < n && src[i] != 0; i++) {
		size_t k;
		uint32_t cp;

		if (message && (src[i] == 0x0D || src[i] == 0x0A))
			cp = 0x0A;
		else
			cp = tabby_song_codepoint(src[i], codepage);
		k = put_utf8(cp, tmp);
		if (len + k >= outsize)
			break;
		for (size_t j = 0; j < k; j++)
			out[len + j] = tmp[j];
		len += k;
	}
	out[len] = 0;
	return len;
}
