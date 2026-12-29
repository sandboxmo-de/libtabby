/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The shared sample reader (SPEC-song 8.5), the loop fix-up (8.8), and the
 * IT 2.14 and 2.15 compressed formats (SPEC-load-it 7). */

#include <string.h>

#include "song-internal.h"

#define MAX_FRAMES 0x10000000u

void tabby_song_loop_fixup(struct tabby_song_sample *s)
{
	if (s->sustain_end > s->length)
		s->sustain_end = s->length;
	if (s->loop_end > s->length)
		s->loop_end = s->length;
	if (s->sustain_start >= s->sustain_end) {
		s->sustain_start = s->sustain_end = 0;
		s->flags &= ~(TABBY_SAMPLE_SUSTAIN | TABBY_SAMPLE_SUS_PINGPONG);
	}
	if (s->loop_start >= s->loop_end) {
		s->loop_start = s->loop_end = 0;
		s->flags &= ~(TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG);
	}
}

int tabby_import_adlib_placeholder(struct tabby_import *imp, uint32_t n)
{
	tabby_song_bank *b = imp->bank;
	struct tabby_song_sample *s = &b->samples[n - 1];
	void *p = tabby_import_try_alloc(&b->mem, 1);

	s->flags |= TABBY_SAMPLE_ADLIB;
	if (!p) {
		/* partial mode keeps the length the placeholder gives */
		if (tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, 1) != 0) {
			s->length = 0;
			return -1;
		}
		s->length = 1;
		return 0;
	}
	s->length = 1;
	s->data = p;
	b->data_size[n - 1] = 1;
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Uncompressed encodings */

static void convert8(int8_t *d, uint32_t frames, int channels, int encoding)
{
	uint32_t i;
	int c;

	if (encoding == TABBY_SR_UNSIGNED) {
		for (i = 0; i < frames * (uint32_t)channels; i++)
			d[i] = (int8_t)((uint8_t)d[i] ^ 0x80);
	} else if (encoding == TABBY_SR_DELTA) {
		for (c = 0; c < channels; c++) {
			uint8_t sum = 0;

			for (i = 0; i < frames; i++) {
				sum = (uint8_t)(sum + (uint8_t)d[i * channels + c]);
				d[i * channels + c] = (int8_t)sum;
			}
		}
	} else if (encoding == TABBY_SR_7BIT) {
		for (i = 0; i < frames * (uint32_t)channels; i++)
			d[i] = (int8_t)(d[i] < -64 ? -128 : d[i] > 63 ? 127 : d[i] * 2);
	}
}

/* One 16-bit point from two bytes, plus the running term */
static int16_t point16(const uint8_t *b, int big_endian, int encoding, uint16_t *run)
{
	uint16_t v = big_endian ? (uint16_t)((b[0] << 8) | b[1]) : (uint16_t)(b[0] | (b[1] << 8));

	if (encoding == TABBY_SR_UNSIGNED)
		v = (uint16_t)(v + 0x8000u);
	else if (encoding == TABBY_SR_DELTA) {
		v = (uint16_t)(v + *run);
		*run = v;
	}
	return (int16_t)v;
}

/* ModPlug ADPCM (SPEC-load-mod 5.4): a 16-step table, then 4-bit codes,
 * low nibble first. The running value wraps at 8 bits, or with
 * imp->clamp_adpcm stops at the ends of the range. data may be NULL. */
static void read_adpcm(struct tabby_import *imp, int8_t *data, uint32_t len)
{
	struct tabby_rd *const rd = &imp->rd;
	const uint64_t n = ((uint64_t)len + 1) / 2;
	int8_t table[16];
	uint8_t buf[256];
	uint64_t done = 0;
	uint32_t at = 0;
	int v = 0;

	if (!imp->cut_samples && !tabby_rd_avail(rd, n + 16))
		return;
	if (!data && !imp->clamp_adpcm) {
		tabby_rd_skip(rd, n + 16);
		return;
	}
	tabby_rd_read(rd, table, 16);
	while (done < n) {
		const size_t k = n - done > sizeof(buf) ? sizeof(buf) : (size_t)(n - done);
		size_t i;

		tabby_rd_read(rd, buf, k);
		for (i = 0; i < 2 * k && at < len; i++, at++) {
			v += table[i & 1 ? buf[i / 2] >> 4 : buf[i / 2] & 15];
			if (v < -128 || v > 127) {
				if (imp->clamp_adpcm) {
					v = v < 0 ? -128 : 127;
					imp->adpcm_clamped = 1;
				} else {
					v += v < 0 ? 256 : -256;
				}
			}
			if (data)
				data[at] = (int8_t)v;
		}
		done += k;
	}
}

static void read_pcm(struct tabby_rd *rd, void *data, uint32_t len, const struct tabby_sr_format *f, int cut)
{
	const int stereo = f->layout != TABBY_SR_MONO;
	const int ch = stereo ? 2 : 1;
	uint32_t i;
	int c;

	/* no data (a partial import left it out): move the reader as the reads
	 * below would */
	if (!data) {
		if (cut || tabby_rd_avail(rd, (uint64_t)len * (f->bits == 8 ? ch : 2)))
			tabby_rd_skip(rd, (uint64_t)len * ch * (f->bits / 8));
		return;
	}

	if (f->bits == 8) {
		int8_t *d = (int8_t *)data;

		if (!cut && !tabby_rd_avail(rd, (uint64_t)len * ch))
			return;
		if (f->layout == TABBY_SR_STEREO_SPLIT) {
			for (c = 0; c < 2; c++)
				for (i = 0; i < len; i++) {
					uint8_t b;

					tabby_rd_read(rd, &b, 1);
					d[i * 2 + c] = (int8_t)b;
				}
		} else {
			tabby_rd_read(rd, d, (size_t)len * ch);
		}
		convert8(d, len, ch, f->encoding);
		return;
	}

	{
		int16_t *d = (int16_t *)data;
		uint8_t b[2];

		/* every 16-bit layout checks only 2 * length bytes */
		if (!cut && !tabby_rd_avail(rd, (uint64_t)len * 2))
			return;
		if (f->layout == TABBY_SR_MONO) {
			uint16_t run = 0;

			for (i = 0; i < len; i++) {
				tabby_rd_read(rd, b, 2);
				d[i] = point16(b, f->big_endian, f->encoding, &run);
			}
		} else if (f->layout == TABBY_SR_STEREO_SPLIT) {
			for (c = 0; c < 2; c++) {
				uint16_t run = 0;

				for (i = 0; i < len; i++) {
					tabby_rd_read(rd, b, 2);
					d[i * 2 + c] = point16(b, f->big_endian, f->encoding, &run);
				}
			}
		} else {
			/* one read of 4 * length bytes into the buffer itself, then the
			 * conversion in place, each channel's points in order */
			uint8_t *raw = (uint8_t *)data;
			uint16_t run[2] = { 0, 0 };

			tabby_rd_read(rd, raw, (size_t)len * 4);
			for (i = 0; i < len * 2; i++) {
				uint8_t pb[2];

				pb[0] = raw[i * 2];
				pb[1] = raw[i * 2 + 1];
				d[i] = point16(pb, f->big_endian, f->encoding, &run[i & 1]);
			}
		}
	}
}

/* ------------------------------------------------------------------------ */
/* IT 2.14 and 2.15 compression */

struct bits {
	struct tabby_rd *rd;
	uint32_t buf;    /* the byte being used, or all ones past the end */
	int left;        /* bits left in it */
};

static uint32_t get_bits(struct bits *br, int w)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < w; i++) {
		if (br->left == 0) {
			int b = tabby_rd_byte(br->rd);

			br->buf = (uint32_t)b;  /* -1 is all ones */
			br->left = 8;
		}
		v |= (br->buf & 1u) << i;
		br->buf >>= 1;
		if (br->buf == 0x7FFFFFFFu)
			br->buf = 0xFFFFFFFFu;  /* past the end every bit stays 1 */
		br->left--;
	}
	return v;
}

/* Decodes one channel's run of blocks into d (stride step points). Returns
 * nothing; the reader ends wherever the run stopped. */
static void it_compressed_channel(struct tabby_rd *rd, void *data, int step, uint32_t len,
	int sixteen, int it215)
{
	const int maxw = sixteen ? 17 : 9;
	const uint32_t blockmax = sixteen ? 0x4000u : 0x8000u;
	uint32_t done = 0;

	while (done < len) {
		struct bits br;
		uint32_t n = len - done, produced = 0;
		uint32_t d1 = 0, d2 = 0;
		int b0, b1, w = maxw;
		uint32_t c;

		b0 = tabby_rd_byte(rd);
		b1 = tabby_rd_byte(rd);
		if (b0 < 0 || b1 < 0)
			return;
		c = (uint32_t)b0 | ((uint32_t)b1 << 8);
		if (!tabby_rd_avail(rd, c))
			return;
		if (n > blockmax)
			n = blockmax;
		br.rd = rd;
		br.buf = 0;
		br.left = 0;

		while (produced < n) {
			uint32_t v;
			int32_t delta;

			if (w > maxw)
				return;
			v = w > 0 ? get_bits(&br, w) : 0;
			if (w >= 1 && w <= 6) {
				if (v == 1u << (w - 1)) {
					int x = (int)get_bits(&br, sixteen ? 4 : 3) + 1;

					w = x < w ? x : x + 1;
					continue;
				}
			} else if (w >= 7 && w < maxw) {
				uint32_t b = sixteen ? (uint32_t)((0xFFFFu >> (17 - w)) - 8)
					: (uint32_t)((0xFFu >> (9 - w)) - 4);
				uint32_t span = sixteen ? 16u : 8u;

				if (v > b && v <= b + span) {
					int x = (int)(v - b);

					w = x < w ? x : x + 1;
					continue;
				}
			} else if (w == maxw) {
				if (v & (1u << (maxw - 1))) {
					w = (int)((v + 1) & 0xFF);
					continue;
				}
			}

			/* a delta */
			if (w == 0) {
				delta = 0;
			} else if (w < (sixteen ? 16 : 8)) {
				uint32_t sign = 1u << (w - 1);

				delta = (int32_t)((v ^ sign) - sign);
			} else if (sixteen) {
				delta = (int16_t)(uint16_t)(v & 0xFFFFu);
			} else {
				delta = (int8_t)(uint8_t)(v & 0xFFu);
			}
			if (sixteen) {
				d1 = (uint16_t)(d1 + (uint32_t)delta);
				d2 = (uint16_t)(d2 + d1);
				if (data)
					((int16_t *)data)[(size_t)(done + produced) * step] =
						(int16_t)(uint16_t)(it215 ? d2 : d1);
			} else {
				d1 = (uint8_t)(d1 + (uint32_t)delta);
				d2 = (uint8_t)(d2 + d1);
				if (data)
					((int8_t *)data)[(size_t)(done + produced) * step] =
						(int8_t)(uint8_t)(it215 ? d2 : d1);
			}
			produced++;
		}
		done += n;
	}
}

/* The next bits of Digitrakker's packed points, the lowest first. Past the
 * end of the file they're 1. */
struct mdl_bits {
	const struct tabby_rd *rd;
	uint64_t at;
	int bit;
};
static unsigned mdl_bits(struct mdl_bits *b, int n)
{
	unsigned v = 0;
	int i;

	for (i = 0; i < n; i++) {
		if (b->at >= b->rd->len)
			return v | ((1u << n) - (1u << i));
		v |= (b->rd->d[b->at] >> b->bit & 1u) << i;
		if (++b->bit == 8) {
			b->bit = 0;
			b->at++;
		}
	}
	return v;
}

/* Digitrakker's packed points into data, or past them without any. The
 * high byte is a delta with a sign and a length in front of it, and a
 * 16-bit point has its low byte as it is (SPEC-load-mdl 6). */
static void mdl_packed(struct tabby_rd *rd, void *data, uint32_t len, int sixteen)
{
	struct mdl_bits b;
	uint8_t point = 0;
	uint32_t i, bytes;

	if (!tabby_rd_avail(rd, 8))
		return;
	bytes = tabby_rd_u32le(rd);
	b.rd = rd;
	b.at = rd->pos;
	b.bit = 0;
	for (i = 0; data && i < len; i++) {
		const unsigned low = sixteen ? mdl_bits(&b, 8) : 0, sign = mdl_bits(&b, 1);
		unsigned h = 8;

		if (mdl_bits(&b, 1)) {
			h = mdl_bits(&b, 3);
		} else {
			while (!mdl_bits(&b, 1))
				h += 16;
			h += mdl_bits(&b, 4);
		}
		point = (uint8_t)(point + (sign ? h ^ 255 : h));
		if (sixteen)
			((int16_t *)data)[i] = (int16_t)(uint16_t)(point << 8 | low);
		else
			((int8_t *)data)[i] = (int8_t)point;
	}
	if (tabby_rd_seek_rel(rd, bytes) != 0)
		tabby_rd_seek_end(rd, 0);
}

/* ------------------------------------------------------------------------ */

void tabby_import_sample_cut_off(struct tabby_import *imp, struct tabby_song_sample *s, uint64_t bytes)
{
	if (!imp->cut_samples || s->length == 0 || tabby_rd_avail(&imp->rd, bytes))
		return;
	imp->samples_cut = 1;
	if (!tabby_rd_avail(&imp->rd, 1))
		s->length = 0;
}

void tabby_import_sample_pass(struct tabby_import *imp, int64_t bytes)
{
	if (tabby_rd_seek_rel(&imp->rd, bytes) != 0 && imp->cut_samples)
		tabby_rd_seek_end(&imp->rd, 0);
}

void tabby_import_adpcm_pass(struct tabby_import *imp, uint32_t frames)
{
	read_adpcm(imp, NULL, frames);
}

int tabby_import_borrow(struct tabby_import *imp, uint32_t n, int estimate, int differs)
{
	const uint32_t format = TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	struct tabby_song_points p;

	if (!imp->borrow || s->length == 0)
		return 0;
	memset(&p, 0, sizeof(p));
	p.number = n;
	p.frames = s->length;
	p.flags = s->flags & format;
	p.estimate = estimate != 0;
	p.bass_differs = differs != 0;
	if (!imp->borrow(imp->borrow_user, &p) || !p.points || p.frames == 0 || p.frames > MAX_FRAMES || (p.flags & ~format)
	    || ((p.flags & TABBY_SAMPLE_16BIT) && (uintptr_t)p.points % sizeof(int16_t))
	    || (!estimate && !differs && (p.frames != s->length || p.flags != (s->flags & format))))
		return 0;
	s->length = p.frames;
	s->flags = (s->flags & ~format) | p.flags;
	s->data = p.points;
	s->ownership = TABBY_POINTS_BORROWED;
#if TABBY_CHECK_BORROWED
	imp->bank->data_size[n - 1] = tabby_points_sum(s);
#endif
	return 1;
}

#if TABBY_CHECK_BORROWED
/* Takes bytes from p into the sum. All parts but the last are a multiple of 8 long. */
static uint64_t sum_part(uint64_t sum, const uint8_t *p, size_t bytes)
{
	while (bytes) {
		const size_t n = bytes < 8 ? bytes : 8;
		uint64_t w = 0;

		memcpy(&w, p, n);
		sum = (sum ^ w) * 0x9E3779B97F4A7C15u;
		sum ^= sum >> 32;
		p += n;
		bytes -= n;
	}
	return sum;
}

size_t tabby_points_sum(const struct tabby_song_sample *s)
{
	return (size_t)sum_part(1, (const uint8_t *)s->data, s->length * tabby_song_frame_bytes(s));
}

int tabby_points_step(struct tabby_points_check *k, const tabby_song_bank *b, uint32_t n, size_t *left)
{
	const struct tabby_song_sample *s = tabby_song_bank_sample(b, n);
	size_t bytes, part;

	if (!s || s->ownership != TABBY_POINTS_BORROWED)
		return 1;
	if (k->bank != b || k->n != n || k->changes != b->changes) {
		k->bank = b;
		k->n = n;
		k->changes = b->changes;
		k->at = 0;
		k->sum = 1;
	}
	bytes = s->length * tabby_song_frame_bytes(s) - k->at;
	part = *left & ~(size_t)7;
	if (part > bytes)
		part = bytes;
	k->sum = sum_part(k->sum, (const uint8_t *)s->data + k->at, part);
	k->at += part;
	*left -= part;
	if (part < bytes) {
		*left = 0;
		return 0;
	}
	if ((size_t)k->sum != b->data_size[n - 1] && b->borrow_changed)
		b->borrow_changed(b->borrow_user, n);
	k->bank = NULL;
	return 1;
}

void tabby_points_check(const tabby_song_bank *b, uint32_t n)
{
	uint32_t i;

	for (i = n ? n : 1; i <= (n ? n : b->count); i++) {
		struct tabby_points_check k = { 0 };
		size_t all = SIZE_MAX;

		tabby_points_step(&k, b, i, &all);
	}
}
#endif

/* Whether BASS reads other points than the IT rules do from what the reader is at */
static int bass_differs(struct tabby_import *imp, uint32_t n, const struct tabby_sr_format *f, uint32_t len)
{
	const uint64_t bytes = f->encoding == TABBY_SR_ADPCM ? 16 + ((uint64_t)len + 1) / 2
		: (uint64_t)len * (f->layout == TABBY_SR_MONO ? 1 : 2) * (uint32_t)(f->bits / 8);
	const int clamped = imp->adpcm_clamped;
	int differs;

	if (imp->other_points || (imp->moved_from && n >= imp->moved_from))
		return 1;
	if (imp->cut_samples && !tabby_rd_avail(&imp->rd, bytes))
		return 1;
	if (f->encoding != TABBY_SR_ADPCM || !imp->clamp_adpcm)
		return 0;
	imp->adpcm_clamped = 0;
	read_adpcm(imp, NULL, len);
	tabby_rd_seek_rel(&imp->rd, -(int64_t)bytes);
	differs = imp->adpcm_clamped;
	imp->adpcm_clamped = clamped;
	return differs;
}

int tabby_import_sample_data(struct tabby_import *imp, uint32_t n, const struct tabby_sr_format *f)
{
	tabby_song_bank *b = imp->bank;
	struct tabby_song_sample *s = &b->samples[n - 1];
	const int stereo = f->layout != TABBY_SR_MONO;
	uint32_t len;
	size_t bytes;
	void *data;

	if ((s->flags & TABBY_SAMPLE_ADLIB) || s->length == 0)
		return 0;
	if (s->length > MAX_FRAMES)
		s->length = MAX_FRAMES;
	s->flags &= ~(TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO);
	if (f->bits == 16)
		s->flags |= TABBY_SAMPLE_16BIT;
	if (stereo)
		s->flags |= TABBY_SAMPLE_STEREO;

	len = s->length;
	bytes = (size_t)len * tabby_song_frame_bytes(s);
	if (imp->borrow && tabby_import_borrow(imp, n, 0, bass_differs(imp, n, f, len))) {
		/* the reader still has to pass the stored data, but for these two only IT has,
		 * whose importer looks up where each sample starts */
		if (f->encoding == TABBY_SR_IT214 || f->encoding == TABBY_SR_IT215) {
			tabby_song_loop_fixup(s);
			return 0;
		}
		data = NULL;
	} else if (!(data = tabby_import_try_alloc(&b->mem, bytes))) {
		/* fail mode ends the import; partial mode keeps the header, length
		 * and loop points included, without data (SPEC-song 8.5 step 4), and
		 * still reads the stored data below with nowhere to put it, so the
		 * reader ends where it would have */
		if (tabby_import_omit(imp, TABBY_SONG_OMIT_SAMPLE, n, bytes) != 0) {
			s->length = 0;
			return -1;
		}
	} else {
		s->data = data;
		b->data_size[n - 1] = bytes;
	}

	if (f->encoding == TABBY_SR_IT214 || f->encoding == TABBY_SR_IT215) {
		const int it215 = f->encoding == TABBY_SR_IT215;
		const int sixteen = f->bits == 16;

		if (stereo) {
			it_compressed_channel(&imp->rd, data, 2, len, sixteen, it215);
			it_compressed_channel(&imp->rd, !data ? NULL : sixteen ? (void *)((int16_t *)data + 1)
				: (void *)((int8_t *)data + 1), 2, len, sixteen, it215);
		} else {
			it_compressed_channel(&imp->rd, data, 1, len, sixteen, it215);
		}
	} else if (f->encoding == TABBY_SR_MDL) {
		mdl_packed(&imp->rd, data, len, f->bits == 16);
	} else if (f->encoding == TABBY_SR_ADPCM) {
		read_adpcm(imp, (int8_t *)data, len);
	} else {
		read_pcm(&imp->rd, data, len, f, imp->cut_samples);
	}
	/* SPEC-song 8.8: only a sample that has its data */
	if (s->data)
		tabby_song_loop_fixup(s);
	return 0;
}
