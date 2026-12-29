/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The MOD importer (SPEC-load-mod), tagged and untagged. Field names in
 * comments are the usual ProTracker ones; every word is big-endian.
 *
 * Under a BASS rule set a second walk, the one the BASS song code uses,
 * supplies the channel count, orders and patterns (7). Schism's walk runs
 * either way: it decides whether the file is a MOD at all, and it reads the
 * sample headers and data. */

#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

struct mod {
	struct tabby_import *imp;
	uint8_t tag[4];
	uint32_t channels, samples;
	int tagged, alt, startrekker;
	uint32_t highest;              /* H of 3.2 */
	uint8_t table[128];
	uint32_t sample_bytes;         /* the 31 (or 15) header lengths in bytes */
	int store_patterns;
	int bass_samples;              /* the samples are read as BASS reads them (7.1) */
	int samples_differ;            /* and that changed one */
	uint64_t schism_print[256], bass_print[256];
};

/* ------------------------------------------------------------------------ */
/* Tags (1.1, 8.1) */

static int digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

/* Schism's tag table: 1 with *channels, 0 for an unknown tag, -1 for more
 * than 64 channels */
static int schism_tag(const uint8_t *t, uint32_t *channels, int *alt, int *flt8)
{
	*alt = 0;
	*flt8 = 0;
	if (!memcmp(t, "M.K.", 4) || !memcmp(t, "M!K!", 4) || !memcmp(t, "N.T.", 4)
	    || !memcmp(t, "FLT4", 4) || !memcmp(t, "EXO4", 4)) {
		*channels = 4;
		return 1;
	}
	if (!memcmp(t, "M&K!", 4) || !memcmp(t, "FEST", 4)) {
		*channels = 4;
		*alt = 1;
		return 1;
	}
	if (!memcmp(t, "FLT8", 4) || !memcmp(t, "EXO8", 4)) {
		*channels = 8;
		*flt8 = 1;
		return 1;
	}
	if (!memcmp(t, "OCTA", 4) || !memcmp(t, "OKTA", 4) || !memcmp(t, "CD61", 4)
	    || !memcmp(t, "CD81", 4)) {
		*channels = 8;
		return 1;
	}
	if (t[0] >= '1' && t[0] <= '9' && !memcmp(t + 1, "CHN", 3)) {
		*channels = (uint32_t)(t[0] - '0');
		return 1;
	}
	if (t[0] >= '1' && t[0] <= '9' && digit(t[1]) && (!memcmp(t + 2, "CH", 2) || !memcmp(t + 2, "CN", 2))) {
		*channels = (uint32_t)(10 * (t[0] - '0') + (t[1] - '0'));
		return *channels > 64 ? -1 : 1;
	}
	if (!memcmp(t, "TDZ", 3) && t[3] >= '1' && t[3] <= '9') {
		*channels = (uint32_t)(t[3] - '0');
		return 1;
	}
	return 0;
}

/* BASS's tag table: the channel count, or 0 for no tag */
uint32_t tabby_mod_bass_tag(const uint8_t *t)
{
	if (!memcmp(t, "M.K.", 4) || !memcmp(t, "M!K!", 4) || !memcmp(t, "M&K!", 4)
	    || !memcmp(t, "FLT4", 4) || !memcmp(t, "NSMS", 4) || !memcmp(t, "N.T.", 4))
		return 4;
	if (t[0] == 'M' && t[2] == 'K' && t[1] >= 0x20 && t[1] <= 0x2F && t[3] >= 0x20 && t[3] <= 0x2F)
		return 4;
	if (!memcmp(t, "CD81", 4))
		return 8;
	if (!memcmp(t, "CD61", 4))
		return 6;
	if (!memcmp(t, "TDZ", 3) && t[3] >= '1' && t[3] <= '9')
		return (uint32_t)(t[3] - '0');
	if (t[0] >= '1' && t[0] <= '9' && !memcmp(t + 1, "CHN", 3))
		return (uint32_t)(t[0] - '0');
	if (t[0] >= '0' && t[0] <= '3' && digit(t[1]) && !memcmp(t + 2, "CH", 2))
		return (uint32_t)(10 * (t[0] - '0') + (t[1] - '0'));
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Cells and fingerprints */

static void make_cell(struct tabby_song_cell *c, const uint8_t *b)
{
	memset(c, 0, sizeof(*c));
	c->note = (uint16_t)((b[0] & 15) * 256 + b[1]);
	c->instrument = (uint16_t)((b[0] & 0xF0) + (b[2] >> 4));
	if ((b[2] & 15) || b[3]) {
		c->type[1] = (uint16_t)(TABBY_CMD_MOD_FX + (b[2] & 15));
		c->param[1] = b[3];
	}
}

static uint64_t fnv(uint64_t h, const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		h ^= p[i];
		h *= 0x100000001b3ull;
	}
	return h;
}

/* A pattern's fingerprint: its channel count and the 4-byte cells, row by
 * row, of channels 0..channels - 1 */
static uint64_t print_start(uint32_t channels)
{
	uint8_t b[4];

	b[0] = (uint8_t)channels;
	b[1] = b[2] = b[3] = 0xA5;
	return fnv(0xcbf29ce484222325ull, b, 4);
}

/* ------------------------------------------------------------------------ */
/* Schism's walk (1..5) */

static int read_be16(struct tabby_rd *rd, uint32_t *v)
{
	uint8_t b[2];

	if (tabby_rd_read(rd, b, 2) != 2)
		return -1;
	*v = ((uint32_t)b[0] << 8) | b[1];
	return 0;
}

static const uint32_t finetune_hz[16] = {
	8363, 8413, 8463, 8529, 8581, 8651, 8723, 8757, 7895, 7941, 7985, 8046, 8107, 8169, 8232, 8280,
};

uint32_t tabby_mod_c5speed(uint8_t fine, int alt)
{
	if (alt == TABBY_FINETUNE_MTM)
		return (uint32_t)(8363.0 * sb_f64_exp2(16.0 * (double)(int8_t)fine / 1536.0));
	if (alt)
		return (uint32_t)(8363.0 * sb_f64_exp2(-(double)(int8_t)(uint8_t)((fine * 8) & 0xFF) / 1536.0));
	return finetune_hz[fine & 15];
}

static int read_sample_headers(struct mod *m)
{
	struct tabby_import *imp = m->imp;
	struct tabby_rd *rd = &imp->rd;
	uint32_t i;

	tabby_rd_seek(rd, 20);
	for (i = 0; i < m->samples; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i];
		uint8_t name[22], fine = 0, vol = 0;
		uint32_t len, rs, rl, r;
		size_t n;

		if (tabby_rd_read(rd, name, 22) != 22 || read_be16(rd, &len) != 0)
			return -1;
		tabby_rd_read(rd, &fine, 1);
		tabby_rd_read(rd, &vol, 1);
		if (read_be16(rd, &rs) != 0 || read_be16(rd, &rl) != 0)
			return -1;
		for (n = 0; n < 22 && name[n]; n++)
			;
		tabby_song_to_utf8(name, n, TABBY_SONG_CP437, 0, s->name, sizeof(s->name));
		s->name_blank = tabby_song_name_blank(name, 22);
		s->length = m->bass_samples && len == 1 ? 0 : len * 2;
		if (s->length != len * 2) {
			m->samples_differ = 1;
			/* its bytes aren't skipped, so the next one starts there */
			if (!imp->moved_from)
				imp->moved_from = i + 2;
		}
		s->volume = (uint16_t)((vol > 64 ? 64 : vol) * 4);
		s->raw_volume = vol;
		s->loop_start = rs * 2;
		r = (rl * 2) & 0xFFFF;
		s->loop_end = s->loop_start + r;
		s->flags = r > 2 ? TABBY_SAMPLE_LOOP : 0;
		/* 1.8 plays a 2-byte loop that isn't at the start */
		if (r == 2 && rs != 0 && s->loop_start < s->length && m->bass_samples
		    && imp->ruleset == TABBY_SONG_RULES_BASS18) {
			s->flags = TABBY_SAMPLE_LOOP;
			m->samples_differ = 1;
		}
		s->tuning = TABBY_TUNING_MOD;
		s->mod_finetune = fine;
		s->mod_alt = (uint8_t)m->alt;
		s->c5speed = tabby_mod_c5speed(fine, m->alt);
		s->global_volume = 64;
		s->vib_type = TABBY_VIB_SINE;
		s->vib_rate = s->vib_depth = s->vib_speed = 0;
		s->origin = TABBY_SONG_FORMAT_MOD;
	}
	return 0;
}

/* Patterns 0..H (4); -1 for a short read */
static int schism_patterns(struct mod *m)
{
	struct tabby_import *imp = m->imp;
	struct tabby_rd *rd = &imp->rd;
	uint8_t buf[64 * 64 * 4];
	uint32_t p;

	tabby_rd_seek(rd, m->samples == 31 ? 1084 : 600);
	for (p = 0; p <= m->highest; p++) {
		struct tabby_song_cell *cells = NULL;
		uint64_t h = print_start(m->channels);
		uint32_t r, c;

		if (m->startrekker) {
			/* two 4-channel blocks: channels 0..3, then 4..7 */
			uint8_t half[64 * 4 * 4];
			int k;

			for (k = 0; k < 2; k++) {
				if (tabby_rd_read(rd, half, sizeof(half)) != sizeof(half))
					return -1;
				for (r = 0; r < 64; r++)
					memcpy(buf + (r * 8 + 4 * (uint32_t)k) * 4, half + r * 16, 16);
			}
		} else if (tabby_rd_read(rd, buf, 64 * m->channels * 4) != 64 * m->channels * 4) {
			return -1;
		}
		if (m->store_patterns) {
			cells = tabby_import_pattern(imp, p, 64, m->channels);
			if (imp->nomem)
				return 0;
		}
		for (r = 0; r < 64; r++)
			for (c = 0; c < m->channels; c++) {
				const uint8_t *b = buf + (r * m->channels + c) * 4;

				h = fnv(h, b, 4);
				if (cells)
					make_cell(&cells[r * m->channels + c], b);
			}
		m->schism_print[p] = h;
	}
	return 0;
}

/* Under BASS's rules (7.1) a one-word sample has length 0 and its bytes
 * aren't skipped, data the end of the file cuts short is kept, and ModPlug
 * ADPCM is clamped */
static int read_sample_data(struct mod *m)
{
	struct tabby_import *imp = m->imp;
	struct tabby_rd *rd = &imp->rd;
	uint32_t i;

	for (i = 0; i < m->samples; i++) {
		struct tabby_song_sample *s = &imp->bank->samples[i];
		struct tabby_sr_format f;
		uint8_t peek[5];
		uint32_t stored;
		int adpcm;

		if (s->length == 0)
			continue;
		if (imp->structure_only && !m->bass_samples) {
			tabby_rd_seek_rel(rd, s->length);
			continue;
		}
		adpcm = tabby_rd_peek(rd, peek, 5) == 5 && memcmp(peek, "ADPCM", 5) == 0;
		stored = adpcm ? 5 + 16 + (s->length + 1) / 2 : s->length;
		tabby_import_sample_cut_off(imp, s, stored);
		if (imp->structure_only) {
			if (adpcm) {
				tabby_rd_seek_rel(rd, 5);
				tabby_import_adpcm_pass(imp, s->length);
			} else {
				tabby_import_sample_pass(imp, stored);
			}
			continue;
		}
		f.bits = 8;
		f.layout = TABBY_SR_MONO;
		f.big_endian = 0;
		f.encoding = TABBY_SR_SIGNED;
		if (adpcm) {
			tabby_rd_seek_rel(rd, 5);
			f.encoding = TABBY_SR_ADPCM;
		}
		if (tabby_import_sample_data(imp, i + 1, &f) != 0)
			return -1;
	}
	return 0;
}

/* The model keeps the table's entries below the song length; every later
 * entry, and every entry from 128 on, is 255 (3.1). The bytes past the
 * length still count for H and N_B, which are worked out from the table. */
static void store_orders(tabby_song_sequence *q, const uint8_t *table, uint32_t length)
{
	memset(q->orders, 255, sizeof(q->orders));
	memcpy(q->orders, table, length < 128 ? length : 128);
	q->order_length = length;
}

/* ------------------------------------------------------------------------ */
/* BASS's walk (7) */

int tabby_mod_bass_walk_ok(uint64_t file_length, const uint8_t *tag, unsigned byte950)
{
	return file_length >= 1084 && tabby_mod_bass_tag(tag) != 0 && byte950 >= 1 && byte950 <= 128;
}

/* Reads the walk's orders and patterns into the model; patterns are stored
 * only when store is set. -1 when an allocation ends the import. */
static int bass_walk(struct mod *m, int store)
{
	struct tabby_import *imp = m->imp;
	tabby_song_sequence *q = imp->q;
	const uint8_t *d = imp->rd.d;
	const uint64_t L = imp->rd.len;
	const uint32_t cb = tabby_mod_bass_tag(d + 1080), width = cb > 64 ? 64 : cb;
	uint32_t i, nb = 0, p;

	for (i = 0; i < 128; i++)
		if ((uint32_t)d[952 + i] + 1 > nb)
			nb = (uint32_t)d[952 + i] + 1;
	for (p = 0; p < nb; p++) {
		const uint64_t at = 1084 + (uint64_t)p * 256 * cb;
		struct tabby_song_cell *cells = NULL;
		uint64_t h = print_start(width);
		uint32_t r, c;

		if (at + 256 * (uint64_t)cb > L)
			break;
		if (store) {
			cells = tabby_import_pattern(imp, p, 64, width);
			if (imp->nomem)
				return -1;
		}
		for (r = 0; r < 64; r++)
			for (c = 0; c < width; c++) {
				const uint8_t *b = d + at + ((uint64_t)r * cb + c) * 4;

				h = fnv(h, b, 4);
				if (cells)
					make_cell(&cells[r * width + c], b);
			}
		m->bass_print[p] = h;
	}
	if (store) {
		store_orders(q, d + 952, d[950]);
		q->settings.raw_song_length = d[950];
		q->settings.restart = d[951];
		q->settings.channel_count = (uint8_t)width;
		q->settings.raw_pattern_count = (uint16_t)nb;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */

static void channels_to_model(tabby_song_sequence *q, uint32_t count)
{
	int n;

	for (n = 0; n < 64; n++) {
		struct tabby_song_channel *c = &q->channels[n];

		c->volume = 64;
		c->raw_volume = 64;
		c->raw_pan = 0;
		c->setting = 0;
		if ((uint32_t)n < count) {
			c->pan = (((n + 1) >> 1) & 1) ? 256 : 0;
			c->flags = 0;
		} else {
			c->pan = 128;
			c->flags = TABBY_CHANNEL_MUTED;
		}
	}
}

/* Works out Schism's layout from the raw bytes (1.1, 3.2) before anything
 * is allocated. Each short read of 1.2 lands before the end of the pattern
 * data, so the file fits exactly when the patterns do. */
static int scan(struct mod *m, const struct tabby_rd *src, int untagged)
{
	struct tabby_rd rd = *src;
	uint32_t i, table_at;
	int flt8, k;

	tabby_rd_seek(&rd, 1080);
	tabby_rd_read(&rd, m->tag, 4);
	k = schism_tag(m->tag, &m->channels, &m->alt, &flt8);
	if (k < 0)
		return TABBY_IMPORT_FORMAT;
	if (k == 0) {
		if (!untagged)
			return TABBY_IMPORT_NOT_MINE;
		m->channels = 4;
		m->samples = 15;
		flt8 = 0;
	} else {
		m->samples = 31;
	}
	m->tagged = k != 0;
	table_at = 20 + 30 * m->samples + 2;
	if (rd.len < table_at + 128)
		return TABBY_IMPORT_NOT_MINE;
	memcpy(m->table, rd.d + table_at, 128);
	for (i = 0; i < m->samples; i++) {
		const uint8_t *h = rd.d + 20 + 30 * i + 22;

		m->sample_bytes += 2 * (((uint32_t)h[0] << 8) | h[1]);
	}

	/* the Startrekker check, H and the WOW test (3.2) */
	if (flt8) {
		int odd = 0;

		for (i = 0; i < 128; i++)
			odd |= m->table[i] & 1;
		if (odd) {
			m->channels = 4;
		} else {
			m->startrekker = 1;
			for (i = 0; i < 128; i++)
				m->table[i] >>= 1;
		}
	}
	for (i = 0; i < 128; i++)
		if (m->table[i] < 240 && m->table[i] > m->highest)
			m->highest = m->table[i];
	if (!memcmp(m->tag, "M.K.", 4)
	    && rd.len == 2048 * (uint64_t)m->highest + m->sample_bytes + 3132)
		m->channels = 8;
	if (rd.len < (m->samples == 31 ? 1084u : 600u) + ((uint64_t)m->highest + 1) * 256 * m->channels)
		return TABBY_IMPORT_NOT_MINE;
	return TABBY_IMPORT_OK;
}

static int probe(const void *data, size_t size, int untagged)
{
	struct tabby_rd rd;
	struct mod m;

	memset(&m, 0, sizeof(m));
	tabby_rd_init(&rd, data, size);
	return scan(&m, &rd, untagged) != TABBY_IMPORT_NOT_MINE;
}

int tabby_probe_mod(const void *data, size_t size)
{
	return probe(data, size, 0);
}

int tabby_probe_mod15(const void *data, size_t size)
{
	return probe(data, size, 1);
}

static int import(struct tabby_import *imp, int untagged)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct mod ms, *m = &ms;
	uint8_t title[20], hdr[2], table[128];
	uint32_t i, schism_length, schism_channels, schism_count;
	uint8_t schism_orders[256];
	int r, bass_ok = 0, bass_only;
	size_t n;

	memset(m, 0, sizeof(*m));
	m->imp = imp;

	/* the tag, the pattern count and whether the file fits, all before the
	 * first allocation */
	r = scan(m, rd, untagged);
	if (r != TABBY_IMPORT_OK)
		return r;
	bass_only = !m->tagged && tabby_mod_bass_tag(m->tag) != 0;

	q->profile.format = TABBY_SONG_FORMAT_MOD;
	q->profile.codepage = TABBY_SONG_CP437;
	q->profile.mod_walk = TABBY_SONG_WALK_SCHISM;
	q->mod_byte950 = rd->len > 950 ? rd->d[950] : 0;
	if (imp->ruleset != TABBY_SONG_RULES_IT)
		bass_ok = tabby_mod_bass_walk_ok(rd->len, m->tag, q->mod_byte950);
	m->store_patterns = !bass_ok;
	m->bass_samples = imp->cut_samples = imp->clamp_adpcm = bass_ok;

	/* a partial import can leave out each pattern and sample's data (10) */
	if (tabby_import_reserve_omissions(imp, 256 + m->samples) != 0)
		return TABBY_IMPORT_NOMEM;
	if (tabby_import_samples(imp, m->samples) != 0 || tabby_import_instrument_slots(imp, 0) != 0
	    || tabby_import_pattern_slots(imp, 256) != 0)
		return TABBY_IMPORT_NOMEM;

	/* the title (2) */
	tabby_rd_seek(rd, 0);
	tabby_rd_read(rd, title, 20);
	for (n = 0; n < 20 && title[n]; n++)
		;
	tabby_song_to_utf8(title, n, TABBY_SONG_CP437, 0, q->settings.title, sizeof(q->settings.title));

	/* sample headers (5.1), then the song length, restart and pattern table (3.1) */
	if (read_sample_headers(m) != 0)
		return TABBY_IMPORT_NOT_MINE;
	tabby_rd_read(rd, hdr, 2);
	if (tabby_rd_read(rd, table, 128) != 128)
		return TABBY_IMPORT_NOT_MINE;

	store_orders(q, m->table, hdr[0]);
	q->settings.raw_song_length = hdr[0];
	q->settings.restart = hdr[1];
	q->settings.channel_count = (uint8_t)m->channels;
	q->settings.raw_pattern_count = (uint16_t)(m->highest + 1);

	/* patterns (4); a short read means this isn't a MOD */
	if (schism_patterns(m) != 0)
		return TABBY_IMPORT_NOT_MINE;
	if (imp->nomem)
		return TABBY_IMPORT_NOMEM;

	/* sample data (5.3) */
	if (read_sample_data(m) != 0)
		return TABBY_IMPORT_NOMEM;

	/* song values (6.1) and the facts */
	q->settings.flags = TABBY_SONG_OLD_EFFECTS | TABBY_SONG_COMPAT_GXX;
	q->settings.pan_separation = 64;
	tabby_import_repeat_raw(q);
	memcpy(q->facts, m->tag, 4);
	q->facts_len = 4;

	/* BASS's walk (7) */
	schism_channels = m->channels;
	if (imp->ruleset != TABBY_SONG_RULES_IT) {
		if (!bass_ok) {
			q->profile.mod_walk = TABBY_SONG_WALK_BASS_FAILED;
		} else {
			int same;

			memcpy(schism_orders, q->orders, 256);
			schism_length = q->order_length;
			schism_count = q->settings.raw_pattern_count;
			if (bass_walk(m, 1) != 0)
				return TABBY_IMPORT_NOMEM;
			same = !bass_only && !m->samples_differ && !imp->samples_cut && !imp->adpcm_clamped
				&& schism_channels == q->settings.channel_count
				&& schism_length == q->order_length
				&& schism_count == q->settings.raw_pattern_count
				&& memcmp(schism_orders, q->orders, 256) == 0
				&& memcmp(m->schism_print, m->bass_print, sizeof(m->bass_print)) == 0;
			q->profile.mod_walk = same ? TABBY_SONG_WALK_BASS_SAME : TABBY_SONG_WALK_BASS_DIFFERS;
			if (bass_only) {
				/* the 31 headers' finetune and volume bytes (D3) */
				for (i = 0; i < 31; i++) {
					q->facts[4 + 2 * i] = rd->d[20 + 30 * i + 24];
					q->facts[5 + 2 * i] = rd->d[20 + 30 * i + 25];
				}
				q->facts_len = 66;
			}
		}
	}
	channels_to_model(q, q->settings.channel_count);
	return imp->nomem ? TABBY_IMPORT_NOMEM : TABBY_IMPORT_OK;
}

int tabby_import_mod(struct tabby_import *imp)
{
	return import(imp, 0);
}

int tabby_import_mod15(struct tabby_import *imp)
{
	return import(imp, 1);
}
