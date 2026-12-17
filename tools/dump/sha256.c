/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* SHA-256 (FIPS 180-4), for the structural dump's hashes. */

#include <string.h>

#include "sha256.h"

static uint32_t ror(uint32_t x, int n)
{
	return (x >> n) | (x << (32 - n));
}

/* The first 32 bits of the fractional parts of the cube roots of the first 64 primes, worked
 * out at first use instead of written down */
static uint32_t K[64];
static int k_ready;

static uint32_t frac_bits(double x)
{
	double f = x - (double)(uint64_t)x;

	return (uint32_t)(f * 4294967296.0);
}

/* Newton's method in doubles. A double has room for the 32 fractional bits these roots need,
 * and the tests check the digests of known strings. */
static double cbrt_exact(double v)
{
	double r = v > 1 ? v / 3 : 1;
	int i;

	for (i = 0; i < 200; i++)
		r = r - (r * r * r - v) / (3 * r * r);
	return r;
}

static double sqrt_exact(double v)
{
	double r = v > 1 ? v / 2 : 1;
	int i;

	for (i = 0; i < 200; i++)
		r = 0.5 * (r + v / r);
	return r;
}

static void primes(int *p, int n)
{
	int c = 0, x;

	for (x = 2; c < n; x++) {
		int d, ok = 1;

		for (d = 2; d * d <= x; d++)
			if (x % d == 0) {
				ok = 0;
				break;
			}
		if (ok)
			p[c++] = x;
	}
}

static uint32_t H0[8];

static void init_constants(void)
{
	int p[64], i;

	if (k_ready)
		return;
	primes(p, 64);
	for (i = 0; i < 64; i++)
		K[i] = frac_bits(cbrt_exact((double)p[i]));
	for (i = 0; i < 8; i++)
		H0[i] = frac_bits(sqrt_exact((double)p[i]));
	k_ready = 1;
}

static void block(struct sha256 *s, const uint8_t *b)
{
	uint32_t w[64], a, bb, c, d, e, f, g, h;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[4 * i] << 24) | ((uint32_t)b[4 * i + 1] << 16)
			| ((uint32_t)b[4 * i + 2] << 8) | b[4 * i + 3];
	for (i = 16; i < 64; i++) {
		uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = s->h[0]; bb = s->h[1]; c = s->h[2]; d = s->h[3];
	e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
	for (i = 0; i < 64; i++) {
		uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
		uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));

		h = g; g = f; f = e; e = d + t1;
		d = c; c = bb; bb = a; a = t1 + t2;
	}
	s->h[0] += a; s->h[1] += bb; s->h[2] += c; s->h[3] += d;
	s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

void sha256_init(struct sha256 *s)
{
	init_constants();
	memcpy(s->h, H0, sizeof(H0));
	s->len = 0;
	s->fill = 0;
}

void sha256_update(struct sha256 *s, const void *data, size_t n)
{
	const uint8_t *p = (const uint8_t *)data;

	s->len += n;
	while (n) {
		size_t k = 64 - s->fill;

		if (k > n)
			k = n;
		memcpy(s->buf + s->fill, p, k);
		s->fill += k;
		p += k;
		n -= k;
		if (s->fill == 64) {
			block(s, s->buf);
			s->fill = 0;
		}
	}
}

void sha256_hex(struct sha256 *s, char out[65])
{
	static const char hex[] = "0123456789abcdef";
	uint64_t bits = s->len * 8;
	uint8_t pad = 0x80, z = 0, l[8];
	int i;

	sha256_update(s, &pad, 1);
	while (s->fill != 56)
		sha256_update(s, &z, 1);
	for (i = 0; i < 8; i++)
		l[i] = (uint8_t)(bits >> (56 - 8 * i));
	sha256_update(s, l, 8);
	for (i = 0; i < 32; i++) {
		uint8_t b = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));

		out[2 * i] = hex[b >> 4];
		out[2 * i + 1] = hex[b & 15];
	}
	out[64] = 0;
}

void sha256_of(const void *data, size_t n, char out[65])
{
	struct sha256 s;

	sha256_init(&s);
	sha256_update(&s, data, n);
	sha256_hex(&s, out);
}
