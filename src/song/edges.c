/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edge records (SPEC-song 9): the values the mixers read around a sample's
 * ends and loops that aren't the sample's own points, kept beside the data
 * so the data is never written after import. One record per rule set. */

#include <string.h>

#include "song-internal.h"

int tabby_song_sample_has_edges(const struct tabby_song_sample *s)
{
	return s->data != NULL && s->length >= 1 && !(s->flags & TABBY_SAMPLE_ADLIB);
}

static int channels_of(const struct tabby_song_sample *s)
{
	return (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
}

static size_t frame_bytes(const struct tabby_song_sample *s)
{
	return (size_t)channels_of(s) * ((s->flags & TABBY_SAMPLE_16BIT) ? 2 : 1);
}

static void copy_frame(const struct tabby_song_sample *s, uint32_t frame, uint8_t *out)
{
	const size_t fb = frame_bytes(s);

	memcpy(out, (const uint8_t *)s->data + (size_t)frame * fb, fb);
}

/* The loop frame at block position k (0..63) for a loop of n frames:
 * position 31 is the loop's last frame and the walks go out from it */
static uint32_t block_frame(uint32_t n, int pingpong, int k)
{
	int64_t off = k - 31;
	uint64_t m;

	if (!pingpong) {
		int64_t j = ((int64_t)n - 1 + off) % (int64_t)n;

		if (j < 0)
			j += n;
		return (uint32_t)j;
	}
	/* forward and backward from 31 read the same sequence: n - 1 down to 0,
	 * 0 again, up to n - 2, then n - 1 again, a period of 2n - 1 */
	m = (uint64_t)(off < 0 ? -off : off) % (2 * (uint64_t)n - 1);
	if (m < n)
		return (uint32_t)(n - 1 - m);
	return (uint32_t)(m - n);
}

static void make_block(const struct tabby_song_sample *s, uint32_t start, uint32_t end, int pingpong,
	uint8_t *out)
{
	const size_t fb = frame_bytes(s);
	const uint32_t n = end - start;
	int k;

	for (k = 0; k < 64; k++)
		copy_frame(s, start + block_frame(n, pingpong, k), out + (size_t)k * fb);
}

static int loop_ok(const struct tabby_song_sample *s, uint32_t start, uint32_t end)
{
	return end > start && end <= s->length;
}

/* Whether a loop has a block of its own */
static int has_loop(const struct tabby_song_sample *s)
{
	return (s->flags & TABBY_SAMPLE_LOOP) && loop_ok(s, s->loop_start, s->loop_end);
}

static int has_sustain(const struct tabby_song_sample *s)
{
	return (s->flags & TABBY_SAMPLE_SUSTAIN) && loop_ok(s, s->sustain_start, s->sustain_end);
}

size_t tabby_song_edge_it_size(const struct tabby_song_sample *s)
{
	return tabby_song_sample_has_edges(s) ? frame_bytes(s) * (2 + (has_loop(s) ? 64 : 0) + (has_sustain(s) ? 64 : 0)) : 0;
}

void tabby_song_edge_it_fill(const struct tabby_song_sample *s, struct tabby_edge_it *e, void *block)
{
	const size_t fb = frame_bytes(s);
	uint8_t *p = (uint8_t *)block;

	memset(e, 0, sizeof(*e));
	e->bytes = tabby_song_edge_it_size(s);
	if (!e->bytes)
		return;
	e->before = p;
	copy_frame(s, 0, p);
	p += fb;
	e->after = p;
	copy_frame(s, s->length - 1, p);
	p += fb;
	if (has_loop(s)) {
		e->loop = p;
		make_block(s, s->loop_start, s->loop_end, (s->flags & TABBY_SAMPLE_PINGPONG) != 0, p);
		p += 64 * fb;
	}
	if (has_sustain(s)) {
		e->sus = p;
		make_block(s, s->sustain_start, s->sustain_end, (s->flags & TABBY_SAMPLE_SUS_PINGPONG) != 0, p);
	}
}

static int make_it(tabby_song_bank *b)
{
	uint32_t i;

	b->edge_it = (struct tabby_edge_it *)tabby_song_mem_zalloc(&b->mem,
		sizeof(*b->edge_it) * (b->count ? b->count : 1));
	if (!b->edge_it)
		return -1;
	for (i = 0; i < b->count; i++) {
		const struct tabby_song_sample *s = &b->samples[i];
		void *block;

		if (!tabby_song_sample_has_edges(s))
			continue;
		block = tabby_song_mem_alloc(&b->mem, tabby_song_edge_it_size(s));
		if (!block)
			return -1;
		tabby_song_edge_it_fill(s, &b->edge_it[i], block);
	}
	b->edges |= TABBY_EDGES_IT;
	return 0;
}

/* The point widened to 16 bits */
static int32_t widened(const struct tabby_song_sample *s, uint32_t frame, int c)
{
	const size_t idx = (size_t)frame * channels_of(s) + c;

	if (s->flags & TABBY_SAMPLE_16BIT)
		return ((const int16_t *)s->data)[idx];
	return (int32_t)((const int8_t *)s->data)[idx] * 256;
}

/* Fills ov (when not NULL) with the BASS overrides of one sample and returns
 * how many there are, in frame order then channel order */
uint32_t tabby_song_edge_bass_list(const struct tabby_song_sample *s, struct tabby_edge_override *ov)
{
	const int ch = channels_of(s);
	const int lp = (s->flags & TABBY_SAMPLE_LOOP) && s->loop_end > s->loop_start;
	const int up = (s->flags & TABBY_SAMPLE_SUSTAIN) && s->sustain_end > s->sustain_start;
	const int xm = s->origin == TABBY_SONG_FORMAT_XM || s->mo3_xm;
	const uint32_t len = s->length;
	/* overrides per channel; at most 64 each, collected then merged by frame */
	struct tabby_edge_override tmp[2][64];
	uint32_t cnt[2] = { 0, 0 };
	uint32_t total = 0;
	int c;

	for (c = 0; c < ch; c++) {
		struct tabby_edge_override *t = tmp[c];
		uint32_t k = 0;

		if (lp && (s->loop_end == len || !up)) {
			uint32_t src;

			if (!(s->flags & TABBY_SAMPLE_PINGPONG))
				src = s->loop_start;
			else {
				src = xm ? s->loop_end - 1u : s->loop_end - 2u;
				if (src > s->loop_end)
					src = s->loop_start;
			}
			t[k].frame = s->loop_end;
			t[k].channel = (uint16_t)c;
			t[k].value = (int16_t)widened(s, src, c);
			k++;
			if (s->loop_end < len) {
				t[k].frame = len;
				t[k].channel = (uint16_t)c;
				t[k].value = 0;
				k++;
			}
		} else if (up && s->sustain_end == len) {
			uint32_t src = (s->flags & TABBY_SAMPLE_SUS_PINGPONG) ? len - 1 : s->sustain_start;

			t[k].frame = len;
			t[k].channel = (uint16_t)c;
			t[k].value = (int16_t)widened(s, src, c);
			k++;
		} else {
			if (!lp) {
				int32_t w = widened(s, len - 1, c);
				int32_t kk = w / 512;

				if (kk < 0)
					kk = -kk;
				if (kk > 1 && (uint32_t)kk < len) {
					int32_t j;

					/* frames length - (k - 1) .. length - 1, in frame order */
					for (j = kk - 1; j >= 1; j--) {
						int32_t v = widened(s, len - (uint32_t)j, c);

						t[k].frame = len - (uint32_t)j;
						t[k].channel = (uint16_t)c;
						t[k].value = (int16_t)((v * j) / kk);
						k++;
					}
				}
			}
			t[k].frame = len;
			t[k].channel = (uint16_t)c;
			t[k].value = 0;
			k++;
		}
		cnt[c] = k;
		total += k;
	}

	if (ov) {
		uint32_t a = 0, bi = 0, o = 0;

		if (ch == 1) {
			memcpy(ov, tmp[0], sizeof(*ov) * cnt[0]);
		} else {
			while (a < cnt[0] || bi < cnt[1]) {
				if (bi >= cnt[1] || (a < cnt[0] && tmp[0][a].frame <= tmp[1][bi].frame))
					ov[o++] = tmp[0][a++];
				else
					ov[o++] = tmp[1][bi++];
			}
		}
	}
	return total;
}

static int make_bass(tabby_song_bank *b)
{
	uint32_t i;

	b->edge_bass = (struct tabby_edge_bass *)tabby_song_mem_zalloc(&b->mem,
		sizeof(*b->edge_bass) * (b->count ? b->count : 1));
	if (!b->edge_bass)
		return -1;
	for (i = 0; i < b->count; i++) {
		const struct tabby_song_sample *s = &b->samples[i];
		struct tabby_edge_bass *e = &b->edge_bass[i];
		uint32_t n;

		if (!tabby_song_sample_has_edges(s))
			continue;
		n = tabby_song_edge_bass_list(s, NULL);
		e->ov = (struct tabby_edge_override *)tabby_song_mem_alloc(&b->mem, sizeof(*e->ov) * n);
		if (!e->ov)
			return -1;
		e->count = n;
		tabby_song_edge_bass_list(s, e->ov);
	}
	b->edges |= TABBY_EDGES_BASS;
	return 0;
}

int tabby_song_edges_make(tabby_song_bank *b, unsigned which)
{
	if ((which & TABBY_EDGES_IT) && !(b->edges & TABBY_EDGES_IT) && make_it(b) != 0)
		return -1;
	if ((which & TABBY_EDGES_BASS) && !(b->edges & TABBY_EDGES_BASS) && make_bass(b) != 0)
		return -1;
	return 0;
}

const struct tabby_edge_it *tabby_song_edge_it(const tabby_song_bank *b, uint32_t n)
{
	/* render reads this while another rule set's records may be made, so it
	 * looks at the table and not at the flags */
	if (!b || !b->edge_it || n < 1 || n > b->count)
		return NULL;
	if (!tabby_song_sample_has_edges(&b->samples[n - 1]))
		return NULL;
	return &b->edge_it[n - 1];
}

const struct tabby_edge_bass *tabby_song_edge_bass(const tabby_song_bank *b, uint32_t n)
{
	if (!b || !b->edge_bass || n < 1 || n > b->count)
		return NULL;
	if (!tabby_song_sample_has_edges(&b->samples[n - 1]))
		return NULL;
	return &b->edge_bass[n - 1];
}
