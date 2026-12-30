/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The song model's tests.
 *
 *   song-test CASE [VECTOR-DIR]
 *
 * Cases: reader, codepage, compat_table, sha256, tune, macro_parse, api, vectors, oom, fuzz,
 * fuzz-short (a tenth of the cuts and damaged copies or fewer). vectors, oom and the fuzz cases read the synthetic IT files and their .expect files from
 * tests/song/vectors/it (written by tools/gen-it-vectors.py); see that script for the
 * .expect format. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "song-internal.h"
#include "sha256.h"
#include "song-dump.h"
#include "tabby/edit.h"
#include "../lend.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

/* ------------------------------------------------------------------------ */
/* A counting allocator that can fail from the n-th allocation on, or only
 * the n-th */

struct counting {
	unsigned long calls;
	unsigned long fail_at;   /* 0: never */
	int fail_only_one;
	long long live;          /* bytes allocated and not freed */
	long blocks;
	int size_mismatch;
	size_t ceiling;          /* 0: none; larger requests fail */
};

/* Every block carries its size in front, to check the size free gets */
static void *c_alloc(void *user, size_t size)
{
	struct counting *c = (struct counting *)user;
	size_t *p;

	c->calls++;
	if (c->fail_at && (c->calls == c->fail_at || (!c->fail_only_one && c->calls > c->fail_at)))
		return NULL;
	if (c->ceiling && size > c->ceiling)
		return NULL;
	p = (size_t *)malloc(size + sizeof(size_t) * 2);
	if (!p)
		return NULL;
	p[0] = size;
	c->live += (long long)size;
	c->blocks++;
	return p + 2;
}

static void c_free(void *user, void *ptr, size_t size)
{
	struct counting *c = (struct counting *)user;
	size_t *p;

	if (!ptr)
		return;
	p = (size_t *)ptr - 2;
	if (p[0] != size) {
		c->size_mismatch = 1;
	}
	c->live -= (long long)p[0];
	c->blocks--;
	free(p);
}

static struct tabby_song_allocator counting_allocator(struct counting *c)
{
	struct tabby_song_allocator a;

	memset(c, 0, sizeof(*c));
	a.alloc = c_alloc;
	a.free = c_free;
	a.user = c;
	return a;
}

/* ------------------------------------------------------------------------ */

static int case_reader(void)
{
	static const uint8_t data[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
	struct tabby_rd r;
	uint8_t buf[8];

	tabby_rd_init(&r, data, sizeof(data));
	CHECK(tabby_rd_read(&r, buf, 4) == 4 && buf[3] == 4 && r.pos == 4 && !r.end);
	/* a short read copies what's there, zero-fills, and sets E */
	CHECK(tabby_rd_seek(&r, 8) == 0);
	memset(buf, 0xAA, sizeof(buf));
	CHECK(tabby_rd_read(&r, buf, 4) == 2 && buf[0] == 9 && buf[1] == 10 && buf[2] == 0 && buf[3] == 0);
	CHECK(r.end && r.pos == 10);
	/* E is sticky: reads that would fit after a seek-free move take nothing */
	r.pos = 0;
	memset(buf, 0xAA, sizeof(buf));
	CHECK(tabby_rd_read(&r, buf, 2) == 0 && buf[0] == 0 && buf[1] == 0 && r.pos == 0);
	CHECK(tabby_rd_byte(&r) == -1);
	/* a read of 0 bytes leaves E as it was */
	CHECK(tabby_rd_read(&r, buf, 0) == 0 && r.end);
	/* failed seeks change nothing, E included */
	CHECK(tabby_rd_seek(&r, 11) == -1 && r.end && r.pos == 0);
	CHECK(tabby_rd_seek(&r, -1) == -1 && r.end);
	/* a successful seek clears E; seeking to L succeeds */
	CHECK(tabby_rd_seek(&r, 10) == 0 && !r.end && r.pos == 10);
	CHECK(tabby_rd_byte(&r) == -1 && r.end);
	CHECK(tabby_rd_seek_end(&r, -3) == 0 && r.pos == 7 && !r.end);
	CHECK(tabby_rd_seek_rel(&r, -7) == 0 && r.pos == 0);
	CHECK(tabby_rd_seek_rel(&r, -1) == -1 && r.pos == 0);
	/* peek doesn't move and leaves E clear */
	CHECK(tabby_rd_peek(&r, buf, 3) == 3 && buf[2] == 3 && r.pos == 0 && !r.end);
	r.end = 1;
	CHECK(tabby_rd_peek(&r, buf, 3) == 0 && !r.end && buf[0] == 0);
	/* availability */
	CHECK(tabby_rd_avail(&r, 10) && !tabby_rd_avail(&r, 11) && tabby_rd_avail(&r, 0));
	/* walls */
	tabby_rd_seek(&r, 2);
	tabby_rd_set_limit(&r, 3);
	CHECK(r.wall == 5);
	CHECK(tabby_rd_read(&r, buf, 8) == 3 && buf[0] == 3 && buf[2] == 5 && r.end);
	tabby_rd_seek(&r, 5);
	CHECK(tabby_rd_read(&r, buf, 1) == 0);   /* at the wall */
	tabby_rd_seek(&r, 7);
	CHECK(tabby_rd_read(&r, buf, 2) == 2 && buf[0] == 8);  /* past the wall: no limit */
	tabby_rd_seek(&r, 0);
	tabby_rd_set_limit(&r, 0);               /* a wall at 0 is no wall */
	CHECK(tabby_rd_read(&r, buf, 8) == 8);
	tabby_rd_seek(&r, 3);
	tabby_rd_set_limit(&r, 4);
	tabby_rd_clear_limit_seek(&r);
	CHECK(r.pos == 7 && r.wall == 0);
	tabby_rd_set_limit(&r, 1);
	tabby_rd_clear_limit(&r);
	CHECK(r.pos == 7 && r.wall == 0);
	tabby_rd_seek(&r, 0);
	CHECK(tabby_rd_u16le(&r) == 0x0201 && tabby_rd_u32le(&r) == 0x06050403);
	return 0;
}

static int case_codepage(void)
{
	static const char *const want[2] = {
		"6ef73e624b16e6a692eb8d7c560cf9f720c0b36e092979d9a2f6c7c9d8c2f1ba",
		"fe8a44671fcb8ea3be984011fbc6561e6e855106e86ad8a85b7eedfc80728695",
	};
	int cp, b;

	for (cp = 0; cp < 2; cp++) {
		struct sha256 s;
		char h[65], line[16];
		uint32_t seen = 0;

		sha256_init(&s);
		for (b = 0; b < 256; b++) {
			snprintf(line, sizeof(line), "%02X %04X\n", b, (unsigned)tabby_song_codepoint((uint8_t)b, cp));
			sha256_update(&s, line, strlen(line));
		}
		sha256_hex(&s, h);
		CHECK(strcmp(h, want[cp]) == 0);
		/* one-to-one: no two bytes give the same code point */
		for (b = 0; b < 256; b++) {
			int c;

			for (c = b + 1; c < 256; c++)
				if (tabby_song_codepoint((uint8_t)b, cp) == tabby_song_codepoint((uint8_t)c, cp))
					seen++;
		}
		CHECK(seen == 0);
	}
	{
		static const uint8_t src[] = { 'a', 0x80, 0x01, 0x0D, 'b', 0x0A, 0, 'c' };
		char out[64];

		CHECK(tabby_song_to_utf8(src, sizeof(src), TABBY_SONG_CP437, 0, out, sizeof(out)) == 13);
		CHECK(strcmp(out, "a\xc3\x87\xe2\x98\xba\xe2\x99\xaa" "b\xe2\x97\x99") == 0);
		CHECK(tabby_song_to_utf8(src, sizeof(src), TABBY_SONG_WINDOWS1252, 1, out, sizeof(out)) == 8);
		CHECK(strcmp(out, "a\xe2\x82\xac\x01\nb\n") == 0);
		/* the output is cut at a character boundary and terminated */
		CHECK(tabby_song_to_utf8(src, sizeof(src), TABBY_SONG_CP437, 0, out, 4) == 3);
		CHECK(strcmp(out, "a\xc3\x87") == 0);
	}
	return 0;
}

size_t tabby_it_compat_table(uint16_t *thresholds, uint8_t *flags, size_t max);

static int case_compat_table(void)
{
	uint16_t t[32];
	uint8_t f[32];
	size_t n = tabby_it_compat_table(t, f, 32), i;
	struct sha256 s;
	char h[65], line[64];

	CHECK(n == 21);
	sha256_init(&s);
	for (i = 0; i < n; i++) {
		snprintf(line, sizeof(line), "%04X %s\n", t[i], tabby_song_compat_name(f[i]));
		sha256_update(&s, line, strlen(line));
	}
	sha256_hex(&s, h);
	CHECK(strcmp(h, "b50cfb1bc01107723422805e4b7c2ae8fa1863e64246dbd2b863e4e6d1a1fe6d") == 0);
	return 0;
}

static int case_sha256(void)
{
	char h[65];
	char *big;

	sha256_of("", 0, h);
	CHECK(strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
	sha256_of("abc", 3, h);
	CHECK(strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
	sha256_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, h);
	CHECK(strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
	big = (char *)malloc(1000000);
	if (big) {
		memset(big, 'a', 1000000);
		sha256_of(big, 1000000, h);
		CHECK(strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
		free(big);
	}
	return 0;
}

static int case_tune(void)
{
	/* values worked out from SPEC-load-it 11.5 by hand: at 8363 Hz ln(c B) is about 0 */
	CHECK(tabby_bass_it_tune(8363, TABBY_SONG_RULES_BASS18) == -1408);
	CHECK(tabby_bass_it_tune(0, TABBY_SONG_RULES_BASS18) == 0);
	CHECK(tabby_bass_it_tune(16726, TABBY_SONG_RULES_BASS18) == 128);
	CHECK(tabby_bass_it_tune(4181, TABBY_SONG_RULES_BASS18) == -2944);
	CHECK(tabby_bass_level(0) == -52 && tabby_bass_level(51) == -1 && tabby_bass_level(52) == 0);
	CHECK(tabby_bass_level(128) == 28);
	return 0;
}

/* C5 speeds up to the largest one, in a sample that an XM song gets from elsewhere, play at
 * the highest relative note with the highest finetune */
static int case_top_speed(void)
{
	static const uint32_t speeds[] = { 13615000, 4290000000u, 4290700000u, 4294967294u, 4294967295u };
	static const int rules[] = { TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };
	struct tabby_bass_kind kind;
	struct tabby_song_sample smp;
	struct tabby_bass_sample out;
	size_t i, k;

	memset(&kind, 0, sizeof(kind));
	kind.source = TABBY_SONG_FORMAT_XM;
	for (k = 0; k < 2; k++)
		for (i = 0; i < sizeof(speeds) / sizeof(speeds[0]); i++) {
			memset(&smp, 0, sizeof(smp));
			smp.origin = TABBY_SONG_FORMAT_IT;
			smp.c5speed = speeds[i];
			tabby_bass_sample_record(&kind, rules[k], &smp, &out);
			/* the finetune with its top bit turned: 120 */
			CHECK(out.relnote == 127 && out.tune == (120 ^ 0x80));
		}
	return 0;
}

/* An XM volume envelope whose loop ends on a node at the same tick as the one before: the
 * slope of the node that goes in front of it has no length to divide by */
static int case_loop_tick(void)
{
	static const uint8_t values[3][3] = { { 64, 10, 63 }, { 10, 64, 10 }, { 30, 30, 30 } };
	static struct tabby_song_instrument in;
	struct tabby_song_envelope *const env = &in.env[TABBY_ENV_VOLUME];
	int i;

	for (i = 0; i < 3; i++) {
		memset(&in, 0, sizeof(in));
		in.flags = TABBY_INS_ENV_ON | TABBY_INS_ENV_LOOP;
		env->nodes = 3;
		env->ticks[1] = env->ticks[2] = 20;
		env->values[1] = values[i][0];
		env->values[2] = values[i][1];
		env->loop_end = 2;
		tabby_xm_fix_envelopes(&in);
		CHECK(env->nodes == 4 && env->ticks[2] == 19 && env->ticks[3] == 20);
		CHECK(env->values[2] == values[i][2]);
	}
	return 0;
}

static int case_macro_parse(void)
{
	CHECK(tabby_bass_hex_number("") == 0);
	CHECK(tabby_bass_hex_number("1z") == 1);
	CHECK(tabby_bass_hex_number(" 0x1") == 1);
	CHECK(tabby_bass_hex_number("\t-7f") == -0x7F);
	CHECK(tabby_bass_hex_number("0x") == 0);
	CHECK(tabby_bass_hex_number("0xg") == 0);
	CHECK(tabby_bass_hex_number("+10") == 16);
	CHECK(tabby_bass_hex_number("ffffffffffffffffffff") > 0x7F);
	CHECK(tabby_bass_hex_number("-ffffffffffffffffffff") < 0);
	return 0;
}

/* The counting rules of SPEC-song 16 on records built here */
static int case_counting(void)
{
	struct tabby_song_instrument ins;
	struct tabby_song_sample smp;

	tabby_song_instrument_defaults(&ins);
	CHECK(tabby_song_instrument_is_empty(&ins));
	CHECK(tabby_song_instrument_is_empty(NULL));
	ins.flags = TABBY_INS_SET_PAN;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.flags = TABBY_INS_FILTER;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.flags = TABBY_INS_ENV_CARRY << 8;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.flags = 0;
	/* nodes past the second don't count; the node count, values and points do */
	ins.env[0].ticks[2] = 300;
	ins.env[0].values[2] = 20;
	CHECK(tabby_song_instrument_is_empty(&ins));
	ins.env[1].values[1] = 33;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.env[1].values[1] = 32;
	ins.env[2].sustain_end = 1;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.env[2].sustain_end = 0;
	/* the blank-name bit decides, not the stored name */
	ins.name_blank = 0;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.name_blank = 1;
	strcpy(ins.name, "x");
	CHECK(tabby_song_instrument_is_empty(&ins));
	ins.name[0] = 0;
	ins.note_map[119] = 3;      /* the 120th entry isn't looked at */
	ins.sample_map[119] = 9;
	CHECK(tabby_song_instrument_is_empty(&ins));
	ins.sample_map[118] = 1;
	CHECK(!tabby_song_instrument_is_empty(&ins));
	ins.sample_map[118] = 0;
	ins.midi_program = 0;
	CHECK(!tabby_song_instrument_is_empty(&ins));

	tabby_song_sample_defaults(&smp);
	CHECK(tabby_song_sample_is_empty(&smp));
	smp.flags = TABBY_SAMPLE_PINGPONG | TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO | TABBY_SAMPLE_ADLIB;
	CHECK(tabby_song_sample_is_empty(&smp));
	smp.flags = TABBY_SAMPLE_PAN;
	CHECK(!tabby_song_sample_is_empty(&smp));
	smp.flags = 0;
	smp.name_blank = 0;
	CHECK(!tabby_song_sample_is_empty(&smp));
	smp.name_blank = 1;
	smp.tuning = TABBY_TUNING_XM;   /* any tuning form, as long as the C5 speed is 8363 */
	CHECK(tabby_song_sample_is_empty(&smp));
	smp.c5speed = 8364;
	CHECK(!tabby_song_sample_is_empty(&smp));
	return 0;
}

/* A minimal IT file: one sample of 4 8-bit points, one empty pattern */
static size_t tiny_it(uint8_t *f)
{
	static const uint8_t pts[4] = { 1, 2, 3, 4 };
	size_t n = 0;

	memset(f, 0, 512);
	memcpy(f, "IMPM", 4);
	f[0x20] = 1;                 /* OrdNum */
	f[0x24] = 1;                 /* SmpNum */
	f[0x26] = 1;                 /* PatNum */
	f[0x28] = 0x14; f[0x29] = 2; /* Cwt/v */
	f[0x2A] = 0x14; f[0x2B] = 2; /* Cmwt */
	f[0x2C] = 9;
	f[0x30] = 128; f[0x31] = 48; f[0x32] = 6; f[0x33] = 125; f[0x34] = 128;
	memset(f + 0x40, 32, 64);
	memset(f + 0x80, 64, 64);
	n = 0xC0;
	f[n++] = 0;                  /* order */
	n += 4;                      /* sample offset, filled below */
	n += 4;                      /* pattern offset, filled below */
	n += 4;                      /* MODU read */
	f[0xC1] = (uint8_t)n;
	memcpy(f + n, "IMPS", 4);
	f[n + 0x11] = 64;            /* GvL */
	f[n + 0x12] = 1;             /* Flg: data */
	f[n + 0x13] = 64;            /* Vol */
	f[n + 0x2E] = 1;             /* Cvt: signed */
	f[n + 0x30] = 4;             /* Length */
	f[n + 0x3C] = 0xAC; f[n + 0x3D] = 0x20;  /* C5Speed 8364 */
	f[n + 0x48] = (uint8_t)((n + 80) & 0xFF);
	f[n + 0x49] = (uint8_t)((n + 80) >> 8);
	n += 80;
	memcpy(f + n, pts, 4);
	n += 4;
	f[0xC5] = (uint8_t)n;
	f[0xC6] = (uint8_t)(n >> 8);
	f[n + 2] = 64;               /* 64 rows */
	n += 8;
	memset(f + n, 0, 64);
	n += 64;
	return n;
}

static int case_api(void)
{
	uint8_t f[512];
	size_t n = tiny_it(f);
	struct tabby_song_options opt;
	struct tabby_song song, other;
	struct counting c;
	struct tabby_song_allocator a = counting_allocator(&c);
	const struct tabby_song_sample *s;
	size_t bank_bytes;

	tabby_song_options_default(&opt);
	opt.allocator = &a;
	CHECK(tabby_song_import(f, n, &opt, NULL) == TABBY_SONG_ERR_ARGUMENT);
	CHECK(tabby_song_import(NULL, 5, &opt, &song) == TABBY_SONG_ERR_ARGUMENT);
	opt.ruleset = 99;
	CHECK(tabby_song_import(f, n, &opt, &song) == TABBY_SONG_ERR_ARGUMENT && !song.bank);
	opt.ruleset = TABBY_SONG_RULES_DEFAULT;
	CHECK(tabby_song_import("nothing", 7, &opt, &song) == TABBY_SONG_ERR_UNSUPPORTED);
	CHECK(c.live == 0 && c.blocks == 0);
	opt.formats = TABBY_FMT_XM;
	CHECK(tabby_song_import(f, n, &opt, &song) == TABBY_SONG_ERR_UNSUPPORTED);
	opt.formats = 0;

	CHECK(tabby_song_import(f, n, &opt, &song) == TABBY_SONG_OK);
	CHECK(tabby_song_sequence_profile(song.sequence)->ruleset == TABBY_SONG_RULES_IT);
	CHECK(tabby_song_sequence_rulesets(song.sequence) == (1u << TABBY_SONG_RULES_IT
		| 1u << TABBY_SONG_RULES_BASS20 | 1u << TABBY_SONG_RULES_BASS18));
	CHECK(tabby_song_sequence_rulesets(NULL) == 0);
	CHECK(tabby_song_bank_count(song.bank) == 1);
	s = tabby_song_bank_sample(song.bank, 1);
	CHECK(s && s->length == 4 && s->c5speed == 8364 && ((const int8_t *)s->data)[3] == 4);
	CHECK(tabby_song_bank_sample(song.bank, 0) == NULL && tabby_song_bank_sample(song.bank, 2) == NULL);
	CHECK(tabby_song_sequence_bank(song.sequence) == song.bank);
	CHECK(tabby_song_sequence_instruments(song.sequence) == song.instruments);
	CHECK(tabby_song_instruments_bank(song.instruments) == song.bank);
	CHECK(tabby_song_pattern_rows(song.sequence, 0) == 64 && tabby_song_pattern_rows(song.sequence, 1) == -1);
	/* memory accounting adds up to what the allocator holds */
	CHECK((long long)(tabby_song_bank_bytes(song.bank) + tabby_song_instruments_bytes(song.instruments)
		+ tabby_song_sequence_bytes(song.sequence)) == c.live);
	bank_bytes = tabby_song_bank_bytes(song.bank);
	CHECK(tabby_song_bank_prepare(song.bank, TABBY_SONG_RULES_BASS20) == TABBY_SONG_OK);
	CHECK(tabby_song_bank_bytes(song.bank) > bank_bytes);
	CHECK(tabby_song_bank_prepare(song.bank, TABBY_SONG_RULES_BASS18) == TABBY_SONG_OK);
	CHECK(tabby_song_bank_prepare(song.bank, 0) == TABBY_SONG_ERR_ARGUMENT);
	{
		/* a failed prepare leaves the bank as it was */
		struct tabby_song s2;
		size_t before;

		CHECK(tabby_song_import(f, n, &opt, &s2) == TABBY_SONG_OK);
		before = tabby_song_bank_bytes(s2.bank);
		c.fail_at = c.calls + 1;
		CHECK(tabby_song_bank_prepare(s2.bank, TABBY_SONG_RULES_BASS20) == TABBY_SONG_ERR_NOMEM);
		c.fail_at = 0;
		CHECK(tabby_song_bank_bytes(s2.bank) == before);
		CHECK(tabby_song_edge_bass(s2.bank, 1) == NULL && tabby_song_edge_it(s2.bank, 1) != NULL);
		tabby_song_release(&s2);
	}

	/* sharing: a second import's sequence bound to the first bank, which
	 * stays after the first song lets go of its own references */
	CHECK(tabby_song_import(f, n, &opt, &other) == TABBY_SONG_OK);
	tabby_song_sequence_bind(other.sequence, song.instruments, song.bank);
	tabby_song_bank_release(other.bank);
	tabby_song_instruments_release(other.instruments);
	other.bank = NULL;
	other.instruments = NULL;
	tabby_song_bank_retain(song.bank);
	tabby_song_release(&song);
	CHECK(c.live > 0);
	s = tabby_song_bank_sample(tabby_song_sequence_bank(other.sequence), 1);
	CHECK(s && ((const int8_t *)s->data)[0] == 1);
	tabby_song_bank_release(tabby_song_sequence_bank(other.sequence));
	tabby_song_release(&other);
	CHECK(c.live == 0 && c.blocks == 0 && !c.size_mismatch);
	tabby_song_release(NULL);
	tabby_song_bank_release(NULL);
	CHECK(strcmp(tabby_song_error_string(TABBY_SONG_ERR_NOMEM), "out of memory") == 0);
	CHECK(strcmp(tabby_song_omission_name(TABBY_SONG_OMIT_SAMPLE), "sample") == 0);
	CHECK(tabby_song_omission_name(0) == NULL);
	{
		/* partial mode: the sample's data left out, the rest kept */
		struct tabby_song p;

		opt.out_of_memory = 7;
		CHECK(tabby_song_import(f, n, &opt, &p) == TABBY_SONG_ERR_ARGUMENT);
		opt.out_of_memory = TABBY_SONG_OOM_PARTIAL;
		CHECK(tabby_song_import(f, n, &opt, &p) == TABBY_SONG_OK && p.omitted_count == 0);
		tabby_song_release(&p);
		/* the sample data is the first allocation the size of the points */
		for (c.fail_at = 1; c.fail_at < 40; c.fail_at++) {
			c.calls = 0;
			c.fail_only_one = 1;
			if (tabby_song_import(f, n, &opt, &p) != TABBY_SONG_OK)
				continue;
			if (p.omitted_count == 1 && p.omitted[0].kind == TABBY_SONG_OMIT_SAMPLE) {
				s = tabby_song_bank_sample(p.bank, 1);
				CHECK(p.omitted[0].index == 1 && p.omitted[0].bytes == 4);
				CHECK(s->length == 4 && s->data == NULL);
				CHECK(tabby_song_edge_it(p.bank, 1) == NULL);
				tabby_song_release(&p);
				break;
			}
			tabby_song_release(&p);
		}
		CHECK(c.fail_at < 40);
		c.fail_at = 0;
		c.fail_only_one = 0;
		opt.out_of_memory = TABBY_SONG_OOM_FAIL;
	}
	{
		/* the shortest 669 file, one pattern cut off whole: BASS doesn't load
		 * the format, so whatever is asked for, the IT rules read and play it */
		uint8_t g[113];
		struct tabby_song m;

		memset(g, 0, sizeof(g));
		memcpy(g, "JN", 2);
		g[111] = 1;
		opt.ruleset = TABBY_SONG_RULES_BASS18;
		CHECK(tabby_song_import(g, sizeof(g), &opt, &m) == TABBY_SONG_OK);
		CHECK(tabby_song_sequence_profile(m.sequence)->format == TABBY_SONG_FORMAT_669
			&& tabby_song_sequence_profile(m.sequence)->ruleset == TABBY_SONG_RULES_IT);
		CHECK(tabby_song_sequence_rulesets(m.sequence) == 1u << TABBY_SONG_RULES_IT);
		CHECK(tabby_song_edge_it(m.bank, 1) == NULL && tabby_song_pattern_rows(m.sequence, 0) == 1);
		tabby_song_release(&m);
		opt.formats = TABBY_FMT_ALL & ~TABBY_FMT_669;
		CHECK(tabby_song_import(g, sizeof(g), &opt, &m) == TABBY_SONG_ERR_UNSUPPORTED);
		opt.formats = 0;
		opt.ruleset = TABBY_SONG_RULES_DEFAULT;
	}
	CHECK(strcmp(tabby_song_command_name(TABBY_CMD_IT_LETTER('Q')), "Q") == 0);
	CHECK(strcmp(tabby_song_command_name(TABBY_CMD_IT_VIBRATO_DEPTH), "h") == 0);
	return 0;
}

/* ------------------------------------------------------------------------ */
/* The vector files */

static unsigned char *read_file(const char *path, size_t *size)
{
	FILE *fh = fopen(path, "rb");
	unsigned char *buf;
	long n;

	if (!fh)
		return NULL;
	fseek(fh, 0, SEEK_END);
	n = ftell(fh);
	fseek(fh, 0, SEEK_SET);
	buf = (unsigned char *)malloc((size_t)n + 1);
	if (buf && fread(buf, 1, (size_t)n, fh) != (size_t)n) {
		free(buf);
		buf = NULL;
	}
	if (buf)
		buf[n] = 0;
	fclose(fh);
	*size = (size_t)n;
	return buf;
}

/* Cuts the next line out of *p, or returns NULL at the end */
static char *next_line(char **p)
{
	char *s = *p, *e;

	if (!s || !*s)
		return NULL;
	e = strchr(s, '\n');
	if (e) {
		*e = 0;
		*p = e + 1;
	} else {
		*p = s + strlen(s);
	}
	return s;
}

/* "*" matches any run of characters */
static int glob(const char *p, const char *s)
{
	if (*p == 0)
		return *s == 0;
	if (*p == '*') {
		for (;;) {
			if (glob(p + 1, s))
				return 1;
			if (!*s)
				return 0;
			s++;
		}
	}
	return *s && *p == *s && glob(p + 1, s + 1);
}

/* Does any line of the dump's section match the pattern? */
static int section_match(const char *dump, const char *section, const char *pattern)
{
	const char *p = dump;
	int in = 0;
	char line[16384];

	while (*p) {
		const char *e = strchr(p, '\n');
		size_t n = e ? (size_t)(e - p) : strlen(p);

		if (n >= sizeof(line))
			n = sizeof(line) - 1;
		memcpy(line, p, n);
		line[n] = 0;
		if (line[0] == '[')
			in = strcmp(line, section) == 0;
		else if (in && glob(pattern, line))
			return 1;
		p += n + (e ? 1 : 0);
		if (!e)
			break;
	}
	return 0;
}

struct vector {
	char name[128];
	char sha[65];
	const char *path;        /* a file named on the command line, which has no hash */
};

static char **named_files;
static int named_count;

static int load_manifest(const char *dir, struct vector **out)
{
	char path[1024];
	size_t size;
	unsigned char *m;
	char *p, *rest;
	int n = 0, cap = 0;

	if (named_count) {
		*out = (struct vector *)calloc((size_t)named_count, sizeof(**out));
		for (n = 0; *out && n < named_count; n++) {
			const char *slash = strrchr(named_files[n], '/');

			(*out)[n].path = named_files[n];
			snprintf((*out)[n].name, sizeof((*out)[n].name), "%s", slash ? slash + 1 : named_files[n]);
		}
		return n;
	}
	snprintf(path, sizeof(path), "%s/MANIFEST", dir);
	m = read_file(path, &size);
	if (!m) {
		printf("FAIL can't read %s\n", path);
		return -1;
	}
	*out = NULL;
	rest = (char *)m;
	while ((p = next_line(&rest)) != NULL) {
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			*out = (struct vector *)realloc(*out, sizeof(**out) * cap);
		}
		(*out)[n].path = NULL;
		if (sscanf(p, "%127s %64s", (*out)[n].name, (*out)[n].sha) == 2)
			n++;
	}
	free(m);
	return n;
}

/* A vector folder is named after its files' extension: vectors/it holds .it files */
static const char *vector_extension(const char *dir)
{
	const char *slash = strrchr(dir, '/');

	return slash && slash[1] ? slash + 1 : dir;
}

static unsigned char *load_vector(const char *dir, const struct vector *v, size_t *size)
{
	char path[1024], h[65];
	unsigned char *d;

	snprintf(path, sizeof(path), "%s/%s.%s", dir, v->name, vector_extension(dir));
	if (v->path)
		snprintf(path, sizeof(path), "%s", v->path);
	d = read_file(path, size);
	if (!d) {
		printf("FAIL can't read %s\n", path);
		failures++;
		return NULL;
	}
	sha256_of(d, *size, h);
	if (!v->path && strcmp(h, v->sha) != 0) {
		printf("FAIL %s: hash differs from the manifest\n", v->name);
		failures++;
	}
	return d;
}

static int run_expect(const char *dir, const struct vector *v, const unsigned char *data, size_t size)
{
	char path[1024];
	size_t esize;
	unsigned char *e;
	char *line, *rest;
	char *dump = NULL;
	char section[64] = "";
	int bad = 0, checked = 0;

	snprintf(path, sizeof(path), "%s/%s.expect", dir, v->name);
	e = read_file(path, &esize);
	if (!e) {
		printf("FAIL can't read %s\n", path);
		return 1;
	}
	rest = (char *)e;
	while ((line = next_line(&rest)) != NULL) {
		if (!line[0])
			continue;
		if (line[0] == '@') {
			char rs[32] = "", flag[8] = "";
			int r;

			free(dump);
			sscanf(line + 1, "%31s %7s", rs, flag);
			r = tabby_song_dump_ruleset(rs);
			dump = tabby_song_dump(data, size, r, (strstr(line, " -s") ? TABBY_DUMP_STRUCTURE_ONLY : 0)
				| (strstr(line, " -p") ? TABBY_DUMP_PARTIAL : 0), NULL, NULL);
			strcpy(section, "");
			if (!dump) {
				printf("FAIL %s: the dump ran out of memory\n", v->name);
				bad++;
				break;
			}
			snprintf(path, sizeof(path), "%s %s", v->name, rs);
			continue;
		}
		if (line[0] == '[') {
			snprintf(section, sizeof(section), "%s", line);
			continue;
		}
		if (!dump)
			continue;
		checked++;
		if (line[0] == '!') {
			if (section_match(dump, section, line + 1)) {
				printf("FAIL %s: %s has a line matching \"%s\"\n", path, section, line + 1);
				bad++;
			}
		} else if (!section_match(dump, section, line)) {
			printf("FAIL %s: %s has no line matching \"%s\"\n", path, section, line);
			bad++;
		}
	}
	if (bad && dump && getenv("SONG_TEST_SHOW"))
		fputs(dump, stdout);
	free(dump);
	free(e);
	if (!checked) {
		printf("FAIL %s: nothing checked\n", v->name);
		bad++;
	}
	return bad;
}

static int case_vectors(const char *dir)
{
	struct vector *v;
	int n = load_manifest(dir, &v), i, bad = 0;

	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d = load_vector(dir, &v[i], &size);

		if (!d)
			continue;
		if (run_expect(dir, &v[i], d, size))
			bad++;
		free(d);
	}
	printf("%s vectors: %d files, %d failed\n", bad ? "FAIL" : "ok  ", n, bad);
	failures += bad;
	free(v);
	return 0;
}

/* Puts each omission of a partial import into the full import's model, the
 * way the partial import leaves it (SPEC-song 3.2), and remakes the edge
 * records for the import's rule set. */
/* part is the partial import. A sample left without data keeps the loop
 * fields its header gave (SPEC-song 8.8), which the full import has already
 * fixed up, so those come from part, and only when the fix-up turns them
 * into exactly what the full import holds; otherwise the full import's stay
 * and the dumps differ. */
static void apply_omissions(struct tabby_song *full, const struct tabby_song *part,
	const struct tabby_song_omission *om, uint32_t n)
{
	tabby_song_sequence *q = full->sequence;
	tabby_song_instruments *ins = full->instruments;
	tabby_song_bank *b = full->bank;
	uint32_t k;

	for (k = 0; k < n; k++) {
		const uint32_t i = om[k].index;

		switch (om[k].kind) {
		case TABBY_SONG_OMIT_SAMPLE: {
			struct tabby_song_sample *s = &b->samples[i - 1];
			const struct tabby_song_sample *h = &part->bank->samples[i - 1];
			struct tabby_song_sample fixed = *h;

			tabby_song_mem_free(&b->mem, (void *)s->data, b->data_size[i - 1]);
			s->data = NULL;
			b->data_size[i - 1] = 0;
			if (q->profile.format == TABBY_SONG_FORMAT_MO3) {
				/* an MO3 sample's length and flags come from its decoded stream, so
				 * one left without data keeps its header's */
				s->length = h->length;
				s->flags = h->flags;
				s->loop_start = h->loop_start;
				s->loop_end = h->loop_end;
				s->sustain_start = h->sustain_start;
				s->sustain_end = h->sustain_end;
				break;
			}
			if (h->length > 0)
				tabby_song_loop_fixup(&fixed);
			if (fixed.loop_start == s->loop_start && fixed.loop_end == s->loop_end
			    && fixed.sustain_start == s->sustain_start && fixed.sustain_end == s->sustain_end
			    && fixed.flags == s->flags) {
				s->loop_start = h->loop_start;
				s->loop_end = h->loop_end;
				s->sustain_start = h->sustain_start;
				s->sustain_end = h->sustain_end;
				s->flags = h->flags;
			}
			break;
		}
		case TABBY_SONG_OMIT_PATTERN: {
			struct tabby_song_pattern *pat = &q->patterns[i];

			tabby_song_mem_free(&q->mem, pat->cells, sizeof(*pat->cells) * (size_t)pat->rows * pat->width);
			pat->cells = NULL;
			pat->width = 0;
			/* an MO3 import leaves out its one tracks block, so every pattern goes together */
			if (q->tracks.block) {
				tabby_song_mem_free(&q->mem, q->tracks.block, q->tracks.block_bytes);
				memset(&q->tracks, 0, sizeof(q->tracks));
			}
			break;
		}
		case TABBY_SONG_OMIT_INSTRUMENT:
			if (ins->ins[i - 1])
				tabby_song_mem_free(&ins->mem, (void *)ins->ins[i - 1]->xm_env,
					sizeof(*ins->ins[i - 1]->xm_env));
			tabby_song_mem_free(&ins->mem, ins->ins[i - 1], sizeof(*ins->ins[i - 1]));
			ins->ins[i - 1] = NULL;
			break;
		case TABBY_SONG_OMIT_ENVELOPE:
			if (ins->ins[i - 1]) {
				tabby_song_mem_free(&ins->mem, (void *)ins->ins[i - 1]->xm_env,
					sizeof(*ins->ins[i - 1]->xm_env));
				ins->ins[i - 1]->xm_env = NULL;
			}
			break;
		case TABBY_SONG_OMIT_MESSAGE:
			tabby_song_mem_free(&q->mem, q->message, q->message_size);
			q->message = NULL;
			q->message_len = q->message_size = 0;
			break;
		case TABBY_SONG_OMIT_HISTORY:
			tabby_song_mem_free(&q->mem, q->history, sizeof(*q->history) * q->history_count);
			q->history = NULL;
			q->history_count = 0;
			break;
		}
	}
	tabby_song_bank_drop_edges(b);
	tabby_song_bank_prepare(b, tabby_song_sequence_profile(q)->ruleset);
}

/* The dump without its "omitted" lines, in a new string */
static char *without_omitted(const char *text)
{
	char *out = (char *)malloc(strlen(text) + 1), *w = out;
	const char *p = text;

	if (!out)
		return NULL;
	while (*p) {
		const char *e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) + 1 : strlen(p);

		if (strncmp(p, "omitted ", 8) != 0) {
			memcpy(w, p, len);
			w += len;
		}
		p += len;
	}
	*w = 0;
	return out;
}

struct sweep {
	unsigned long failed;      /* allocations failed in turn */
	unsigned long omissions;   /* partial runs that ended ok with omissions */
	unsigned long nomem;       /* partial runs that ended in nomem */
};

/* Every allocation of an import failed in turn, alone and with every one
 * after it, in one out-of-memory mode (TESTPLAN 5.2). The dump runs after
 * the import with the allocator no longer failing, so only the import's
 * allocations are swept. */
static int oom_one(const char *name, const unsigned char *data, size_t size, int ruleset, int partial,
	struct sweep *sw)
{
	struct counting c;
	struct tabby_song_allocator a = counting_allocator(&c);
	struct tabby_song_options opt;
	struct tabby_song song;
	unsigned long total, k, nomem_alone = 0, essential_bound;
	uint32_t i, with_data = 0;
	int r_full, bad = 0;
	char *full;

	tabby_song_options_default(&opt);
	opt.ruleset = ruleset;
	opt.untagged_mod = 1;
	opt.allocator = &a;
	opt.out_of_memory = partial ? TABBY_SONG_OOM_PARTIAL : TABBY_SONG_OOM_FAIL;
	r_full = tabby_song_import(data, size, &opt, &song);
	total = c.calls;
	if (r_full == TABBY_SONG_OK) {
		if (song.omitted_count) {
			printf("FAIL oom %s: the full import left something out\n", name);
			bad = 1;
		}
		for (i = 1; i <= tabby_song_bank_count(song.bank); i++)
			if (tabby_song_bank_sample(song.bank, i)->data)
				with_data++;
		full = tabby_song_dump_song(&song, &a, NULL);
		tabby_song_release(&song);
	} else {
		full = NULL;
	}
	if (c.live != 0 || c.blocks != 0 || c.size_mismatch) {
		printf("FAIL oom %s: the plain run leaked\n", name);
		free(full);
		return 1;
	}
	/* What a partial import can't do without: the three assets, the omission
	 * list, the sample and instrument tables, the pattern slots, and the edge
	 * records the import makes (a table and one block per sample with data) */
	essential_bound = 8 + 1 + with_data;
	/* MDL adds its import record and the table of its tracks */
	if (size >= 4 && memcmp(data, "DMDL", 4) == 0)
		essential_bound += 2;
	/* MO3 adds the unpacked music data and the instrument record table (SPEC-load-mo3 11) */
	if (size >= 3 && memcmp(data, "MO3", 3) == 0)
		essential_bound += 2;

	for (k = 1; k <= total + 1 && !bad; k++) {
		int only;

		for (only = 0; only < 2 && !bad; only++) {
			char *text;
			int r;

			a = counting_allocator(&c);
			c.fail_at = k;
			c.fail_only_one = only;
			r = tabby_song_import(data, size, &opt, &song);
			c.fail_at = 0;
			if (k > total) {
				/* past the last allocation: the full result, no omissions */
				if (r != r_full || (r == TABBY_SONG_OK && song.omitted_count)) {
					printf("FAIL oom %s: a run past the last allocation differs\n", name);
					bad = 1;
				} else if (r == TABBY_SONG_OK) {
					text = tabby_song_dump_song(&song, &a, NULL);
					if (!text || !full || strcmp(text, full) != 0) {
						printf("FAIL oom %s: a run past the last allocation dumps differently\n", name);
						bad = 1;
					}
					free(text);
				}
			} else if (!partial) {
				if (r != TABBY_SONG_ERR_NOMEM) {
					printf("FAIL oom %s: allocation %lu of %lu failed%s and the result was %d\n",
						name, k, total, only ? " (alone)" : "", r);
					bad = 1;
				}
			} else if (r == TABBY_SONG_ERR_NOMEM) {
				sw->nomem++;
				if (only)
					nomem_alone++;
			} else if (r != TABBY_SONG_OK && r == r_full) {
				/* a file the full import refuses: a partial one still finds the damage */
			} else if (r != TABBY_SONG_OK || song.omitted_count == 0) {
				printf("FAIL oom %s: partial, allocation %lu failed%s, result %d with %u omissions\n",
					name, k, only ? " (alone)" : "", r, (unsigned)song.omitted_count);
				bad = 1;
			} else {
				/* the dump equals the full import's with the omissions applied */
				struct tabby_song ref;
				struct counting c2;
				struct tabby_song_allocator a2 = counting_allocator(&c2);
				struct tabby_song_options o2 = opt;
				char *got, *want = NULL, *stripped;

				sw->omissions++;
				got = tabby_song_dump_song(&song, &a, NULL);
				o2.allocator = &a2;
				if (tabby_song_import(data, size, &o2, &ref) == TABBY_SONG_OK) {
					apply_omissions(&ref, &song, song.omitted, song.omitted_count);
					want = tabby_song_dump_song(&ref, &a2, NULL);
					tabby_song_release(&ref);
				}
				stripped = got ? without_omitted(got) : NULL;
				if (!stripped || !want || strcmp(stripped, want) != 0) {
					printf("FAIL oom %s: partial, allocation %lu failed%s: the dump differs from the "
						"full one with its omissions applied\n", name, k, only ? " (alone)" : "");
					if (getenv("SONG_TEST_SHOW") && stripped && want) {
						printf("--- got\n%s--- want\n%s", stripped, want);
					}
					bad = 1;
				}
				if (c2.live || c2.blocks || c2.size_mismatch) {
					printf("FAIL oom %s: the reference import leaked\n", name);
					bad = 1;
				}
				free(got);
				free(want);
				free(stripped);
			}
			if (r == TABBY_SONG_OK)
				tabby_song_release(&song);
			if (c.live != 0 || c.blocks != 0 || c.size_mismatch) {
				printf("FAIL oom %s: allocation %lu: %lld bytes in %ld blocks left, size mismatch %d\n",
					name, k, c.live, c.blocks, c.size_mismatch);
				bad = 1;
			}
		}
	}
	sw->failed += 2 * (total < k ? total : k);
	if (partial && nomem_alone > essential_bound) {
		printf("FAIL oom %s: partial: %lu single failures gave nomem, more than the %lu essential "
			"allocations\n", name, nomem_alone, essential_bound);
		bad = 1;
	}
	free(full);
	return bad;
}

static int case_oom(const char *dir)
{
	struct vector *v;
	int n = load_manifest(dir, &v), i, bad = 0, runs = 0;
	struct sweep sw;
	static const int rulesets[2] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20 };

	memset(&sw, 0, sizeof(sw));

	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d;
		int r;

		/* the 256 MB sample would make each run slow */
		if (strstr(v[i].name, "huge"))
			continue;
		d = load_vector(dir, &v[i], &size);
		if (!d)
			continue;
		for (r = 0; r < 4; r++) {
			bad += oom_one(v[i].name, d, size, rulesets[r & 1], r >> 1, &sw);
			runs++;
		}
		free(d);
	}
	printf("%s oom: %d imports swept (fail and partial), %lu allocations failed in turn, partial: %lu "
		"ok with omissions, %lu nomem; %d failed\n", bad ? "FAIL" : "ok  ", runs, sw.failed,
		sw.omissions, sw.nomem, bad);
	failures += bad;
	free(v);
	return 0;
}

/* Cut and damaged files: every import ends in one of the results, with every
 * byte given back. A damaged length can ask for a sample of up to 256 MB, so
 * the allocator refuses anything over 16 MB to keep each run short; those
 * imports end in NOMEM. */
#define FUZZ_CEILING ((size_t)16 << 20)
static int fuzz_one(const char *name, const unsigned char *data, size_t size, int quick, unsigned long *runs)
{
	struct counting c;
	struct tabby_song_allocator a;
	unsigned char *copy = (unsigned char *)malloc(size ? size : 1);
	uint32_t x = 12345;
	size_t cut, step;
	int i, bad = 0, damaged;

	if (!copy)
		return 1;
	step = size > 4000 ? size / 1000 : 1;
	if (quick)
		step = size > 100 ? size / 100 : 1;
	for (cut = 0; cut < size && !bad; cut += step) {
		int r, k;

		for (k = 0; k < 2; k++) {
			char *text;

			a = counting_allocator(&c);
			c.ceiling = FUZZ_CEILING;
			text = tabby_song_dump(data, cut, k ? TABBY_SONG_RULES_BASS20 : TABBY_SONG_RULES_IT,
				k ? TABBY_DUMP_PARTIAL : 0,
				&a, &r);
			free(text);
			(*runs)++;
			if (c.live || c.blocks || c.size_mismatch || (r != TABBY_SONG_OK && r != TABBY_SONG_ERR_NOMEM
			    && r != TABBY_SONG_ERR_UNSUPPORTED && r != TABBY_SONG_ERR_FORMAT)) {
				printf("FAIL fuzz %s: cut at %lu gave %d, %lld bytes left\n", name,
					(unsigned long)cut, r, c.live);
				bad = 1;
			}
		}
	}
	/* a damaged byte in a big MO3 file can turn into tens of thousands of
	 * patterns, so those get fewer damaged runs */
	damaged = size > 100000 && memcmp(data, "MO3", 3) == 0 ? 30 : quick ? 24 : 300;
	for (i = 0; i < damaged && !bad && size; i++) {
		int m, r;
		char *text;

		memcpy(copy, data, size);
		for (m = 0; m < 1 + i % 8; m++) {
			x = x * 1103515245u + 12345u;
			copy[(x >> 8) % size] = (unsigned char)(x >> 24);
		}
		a = counting_allocator(&c);
		c.ceiling = FUZZ_CEILING;
		text = tabby_song_dump(copy, size, i & 1 ? TABBY_SONG_RULES_BASS18 : TABBY_SONG_RULES_IT,
			(i & 2) ? TABBY_DUMP_PARTIAL : 0,
			&a, &r);
		free(text);
		(*runs)++;
		if (c.live || c.blocks || c.size_mismatch || (r != TABBY_SONG_OK && r != TABBY_SONG_ERR_NOMEM
		    && r != TABBY_SONG_ERR_UNSUPPORTED && r != TABBY_SONG_ERR_FORMAT)) {
			printf("FAIL fuzz %s: mutation %d gave %d, %lld bytes left\n", name, i, r, c.live);
			bad = 1;
		}
	}
	free(copy);
	return bad;
}

static int case_fuzz(const char *dir, int quick)
{
	struct vector *v;
	int n = load_manifest(dir, &v), i, bad = 0, files = 0;
	unsigned long runs = 0;

	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d;

		if (strstr(v[i].name, "huge"))
			continue;
		d = load_vector(dir, &v[i], &size);
		if (!d)
			continue;
		if (getenv("SONG_TEST_SHOW"))
			printf("fuzz %s\n", v[i].name), fflush(stdout);
		bad += fuzz_one(v[i].name, d, size, quick, &runs);
		files++;
		free(d);
	}
	printf("%s fuzz: %d files, %lu imports, %d failed\n", bad ? "FAIL" : "ok  ", files, runs, bad);
	failures += bad;
	free(v);
	return 0;
}

/* ------------------------------------------------------------------------ */
/* Borrowed points */

static const int all_rules[3] = { TABBY_SONG_RULES_IT, TABBY_SONG_RULES_BASS20, TABBY_SONG_RULES_BASS18 };

#define BORROW_CHECK(cond, ...) do { \
	if (!(cond)) { \
		printf("FAIL borrow %s, rule set %d, line %d: ", name, ruleset, __LINE__); \
		printf(__VA_ARGS__); \
		printf("\n"); \
		bad++; \
	} \
} while (0)

/* The next allocation to fail: each of the first hundred, then ever fewer, since some files
 * have thousands of samples */
#define NEXT_FAIL(k) ((k) + 1 + (k) / 100 * ((k) / 20))

static int borrow_import(const unsigned char *data, size_t size, int ruleset, const struct tabby_song_allocator *a,
	struct lender *l, int partial, struct tabby_song *song)
{
	struct tabby_song_options o;

	tabby_song_options_default(&o);
	o.ruleset = ruleset;
	o.untagged_mod = 1;
	o.allocator = a;
	o.out_of_memory = partial ? TABBY_SONG_OOM_PARTIAL : TABBY_SONG_OOM_FAIL;
	if (l) {
		o.borrow = lender_borrow;
		o.borrow_user = l;
		l->asked = l->lent = l->differs = l->estimates = 0;
	}
	return tabby_song_import(data, size, &o, song);
}

/* A song's dump without the count of MO3 samples whose data can't be decoded: the import
 * doesn't try the ones that are lent */
static char *borrow_dump(struct tabby_song *song, const struct tabby_song_allocator *a)
{
	char *text = tabby_song_dump_song(song, a, NULL), *line = text ? strstr(text, "warning mo3-silenced-samples ") : NULL;

	if (line) {
		const char *next = strchr(line, '\n');

		next = next ? next + 1 : line + strlen(line);
		memmove(line, next, strlen(next) + 1);
	}
	return text;
}

struct borrow_counts {
	unsigned long imports, lent, differs, estimates, edits, failed;
};

/* One import with what l lends, against the dump and the bank of one that decodes everything */
static int borrow_one(const char *name, const unsigned char *data, size_t size, int ruleset, struct lender *l,
	const char *want, size_t want_bytes, struct borrow_counts *n)
{
	struct counting c;
	struct tabby_song_allocator a = counting_allocator(&c);
	struct tabby_song song;
	unsigned long borrowed = 0;
	uint32_t i;
	size_t saved = 0, bytes;
	char *got;
	int bad = 0, r = borrow_import(data, size, ruleset, &a, l, 0, &song);

	n->imports++;
	BORROW_CHECK(r == TABBY_SONG_OK, "the import gave %d", r);
	if (r != TABBY_SONG_OK)
		return bad;
	bytes = tabby_song_bank_bytes(song.bank);
	for (i = 1; i <= tabby_song_bank_count(song.bank); i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(song.bank, i);
		int here;

		if (tabby_song_bank_ownership(song.bank, i) != TABBY_POINTS_BORROWED)
			continue;
		borrowed++;
		here = i <= l->count && s->data == l->s[i - 1].points;
		BORROW_CHECK(here, "sample %u has other points", (unsigned)i);
		saved += lend_bytes(s->length, s->flags);
	}
	BORROW_CHECK(borrowed == l->lent, "%lu borrowed, %lu lent", borrowed, l->lent);
	BORROW_CHECK(!want_bytes || bytes + saved == want_bytes, "%lu bytes and %lu borrowed, not %lu", (unsigned long)bytes,
		(unsigned long)saved, (unsigned long)want_bytes);
	got = borrow_dump(&song, &a);
	BORROW_CHECK(got && (!want || !strcmp(got, want)), "the song differs");
	free(got);
	tabby_song_release(&song);
	BORROW_CHECK(!c.live && !c.blocks && !c.size_mismatch, "%lld bytes left", c.live);
	n->lent += l->lent;
	n->differs += l->differs;
	n->estimates += l->estimates;
	return bad;
}

/* Where BASS's points aren't the IT rules' ones, the import has to say so */
static int borrow_says(const char *name, int ruleset, const struct lender *l, const struct lender *it)
{
	uint32_t i;
	int bad = 0;

	for (i = 0; i < l->count; i++) {
		const struct lent_sample *b = &l->s[i], *s = i < it->count ? &it->s[i] : NULL;

		if (!b->points || b->differs)
			continue;
		BORROW_CHECK(s && s->points && s->frames == b->frames && s->flags == b->flags
			&& !memcmp(s->points, b->points, lend_bytes(b->frames, b->flags)), "sample %u has other points for BASS",
			(unsigned)i + 1);
	}
	return bad;
}

static int borrow_file(const char *name, const unsigned char *data, size_t size, struct borrow_counts *n)
{
	struct lender it;
	struct tabby_song song;
	int bad = 0, i, k, ruleset = TABBY_SONG_RULES_IT;

	if (borrow_import(data, size, ruleset, NULL, NULL, 0, &song) != TABBY_SONG_OK)
		return 0;
	BORROW_CHECK(lender_make(&it, song.bank) == 0, "no memory");
	tabby_song_release(&song);
	for (i = 0; i < 3 && !bad; i++) {
		struct lender l;
		char *want;
		size_t bytes;

		ruleset = all_rules[i];
		if (borrow_import(data, size, ruleset, NULL, NULL, 0, &song) != TABBY_SONG_OK)
			continue;
		BORROW_CHECK(lender_make(&l, song.bank) == 0, "no memory");
		bytes = tabby_song_bank_bytes(song.bank);
		want = borrow_dump(&song, NULL);
		tabby_song_release(&song);
		/* all of them, every other one, and none */
		for (k = -1; k <= 2; k++) {
			l.only = k;
			bad += borrow_one(name, data, size, ruleset, &l, want, bytes, n);
			BORROW_CHECK(k != -1 || !l.lent, "lent some after all");
		}
		bad += borrow_says(name, ruleset, &l, &it);
		l.only = 0;
		for (k = 1; k < LEND_SPOILS; k++) {
			l.spoil = k;
			bad += borrow_one(name, data, size, ruleset, &l, want, bytes, n);
		}
		/* points decoded for the IT rules are BASS's too where the import doesn't say otherwise */
		it.only = -2;
		bad += borrow_one(name, data, size, ruleset, &it, want, bytes, n);
		/* and the song plays them where it does */
		it.only = 0;
		bad += borrow_one(name, data, size, ruleset, &it, NULL, 0, n);
		free(want);
		lender_free(&l);
	}
	lender_free(&it);
	return bad;
}

static int case_borrow(const char *dir)
{
	struct vector *v;
	struct borrow_counts c;
	int n = load_manifest(dir, &v), i, bad = 0;

	memset(&c, 0, sizeof(c));
	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d = strstr(v[i].name, "huge") ? NULL : load_vector(dir, &v[i], &size);

		if (!d)
			continue;
		bad += borrow_file(v[i].name, d, size, &c);
		/* an IT's samples without their marks, which only BASS reads */
		if (size > 4 && !memcmp(d, "IMPM", 4)) {
			size_t at;

			for (at = 4; at + 4 <= size; at++)
				if (!memcmp(d + at, "IMPS", 4))
					d[at] = 'X';
			bad += borrow_file(v[i].name, d, size, &c);
		}
		free(d);
	}
	printf("%s borrow: %lu imports, %lu samples lent, %lu asked for with other points for BASS, %lu with an "
		"estimate; %d failed\n", bad ? "FAIL" : "ok  ", c.imports, c.lent, c.differs, c.estimates, bad);
	failures += bad || !c.lent;
	free(v);
	return 0;
}

/* Edits of a bank with n samples: each kind that keeps, moves, copies, drops or replaces points */
enum { BORROW_LOOP, BORROW_MOVE, BORROW_REPLACE, BORROW_CLEAR, BORROW_ADLIB, BORROW_COPY_EDITED, BORROW_EDITS };

static int borrow_edit(struct tabby_song *song, int kind)
{
	const uint32_t n = tabby_song_bank_count(song->bank);
	struct tabby_song_sample *s;
	uint32_t *from = NULL, i;
	tabby_edit *e;
	int r = tabby_edit_begin(&e, song->sequence);

	if (r != TABBY_SONG_OK)
		return r;
	if (n && (kind == BORROW_MOVE || kind == BORROW_COPY_EDITED)) {
		/* back to front, a move without the last one, and then the first one twice more */
		from = (uint32_t *)calloc(n + 2u, sizeof(*from));
		for (i = 0; from && i < n; i++)
			from[i] = n - i;
		if (from && kind == BORROW_MOVE && n > 1)
			from[0] = 0;
		if (from) {
			from[n] = 1;
			from[n + 1] = 1;
			tabby_edit_map_samples(e, from, n + 2, 0);
		}
		free(from);
	}
	for (i = 1; i <= n + (n && kind == BORROW_COPY_EDITED ? 2 : 0) && kind != BORROW_MOVE; i++) {
		if (kind == BORROW_REPLACE || kind == BORROW_CLEAR) {
			signed char *p = (signed char *)tabby_edit_sample_data(e, i, kind == BORROW_CLEAR ? 0 : 5, 0);

			if (p && kind == BORROW_REPLACE)
				memset(p, (int)i, 5);
			continue;
		}
		s = tabby_edit_sample(e, i);
		if (!s)
			continue;
		if (kind == BORROW_ADLIB) {
			s->flags |= TABBY_SAMPLE_ADLIB;
		} else {
			s->flags |= TABBY_SAMPLE_LOOP;
			s->loop_start = s->length / 3;
			s->loop_end = s->length;
		}
	}
	return tabby_edit_apply(e, NULL, NULL, NULL);
}

static int borrow_edit_file(const char *name, const unsigned char *data, size_t size, struct borrow_counts *n)
{
	int bad = 0, i, kind;

	for (i = 0; i < 3 && !bad; i++) {
		const int ruleset = all_rules[i];

		for (kind = 0; kind < BORROW_EDITS && !bad; kind++) {
			struct counting c;
			struct tabby_song_allocator a = counting_allocator(&c);
			struct tabby_song own, song;
			struct lender l;
			char *want, *got;
			unsigned long k, first;
			uint32_t j, count, borrowed = 0;
			int r;

			if (borrow_import(data, size, ruleset, NULL, NULL, 0, &own) != TABBY_SONG_OK)
				return bad;
			count = tabby_song_bank_count(own.bank);
			/* staging thousands of samples one by one takes a while, so those only move */
			if (count > 500 && kind != BORROW_MOVE) {
				tabby_song_release(&own);
				continue;
			}
			BORROW_CHECK(lender_make(&l, own.bank) == 0, "no memory");
			r = borrow_edit(&own, kind);
			BORROW_CHECK(r == TABBY_SONG_OK, "edit %d of its own points gave %d", kind, r);
			want = borrow_dump(&own, NULL);
			tabby_song_release(&own);
			BORROW_CHECK(borrow_import(data, size, ruleset, &a, &l, 0, &song) == TABBY_SONG_OK, "import");
			/* the edit's allocations failed in turn, then the edit itself */
			for (k = 1, r = TABBY_SONG_ERR_NOMEM; r == TABBY_SONG_ERR_NOMEM && !bad; k = NEXT_FAIL(k)) {
				const long long live = c.live;

				first = c.calls;
				c.fail_at = first + k;
				c.fail_only_one = 1;
				r = borrow_edit(&song, kind);
				c.fail_at = 0;
				BORROW_CHECK(r == TABBY_SONG_OK || (r == TABBY_SONG_ERR_NOMEM && c.live == live),
					"edit %d, allocation %lu gave %d", kind, k, r);
				n->failed++;
			}
			for (j = 1; j <= tabby_song_bank_count(song.bank); j++) {
				const struct tabby_song_sample *s = tabby_song_bank_sample(song.bank, j);

				if (tabby_song_bank_ownership(song.bank, j) != TABBY_POINTS_BORROWED)
					continue;
				borrowed++;
				/* a moved sample took its points with it, and a copy has its own */
				BORROW_CHECK(j <= count && s->data == l.s[(kind == BORROW_MOVE || kind == BORROW_COPY_EDITED ? count - j + 1
					: j) - 1].points, "edit %d: sample %u has other points", kind, (unsigned)j);
			}
			BORROW_CHECK(borrowed == (kind == BORROW_LOOP || kind == BORROW_COPY_EDITED ? l.lent
				: kind == BORROW_MOVE ? l.lent - (count > 1 && l.s[count - 1].points) : 0), "edit %d: %u still borrowed", kind,
				(unsigned)borrowed);
			got = borrow_dump(&song, &a);
			BORROW_CHECK(got && want && !strcmp(got, want), "edit %d: the song differs", kind);
			n->edits++;
			n->lent += l.lent;
			free(got);
			free(want);
			tabby_song_release(&song);
			BORROW_CHECK(!c.live && !c.blocks && !c.size_mismatch, "edit %d: %lld bytes left", kind, c.live);
			lender_free(&l);
		}
	}
	return bad;
}

/* Edits of borrowed samples, against the same edits of a song with its own */
static int case_borrow_edit(const char *dir)
{
	struct vector *v;
	struct borrow_counts c;
	int n = load_manifest(dir, &v), i, bad = 0;

	memset(&c, 0, sizeof(c));
	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d = strstr(v[i].name, "huge") ? NULL : load_vector(dir, &v[i], &size);

		if (!d)
			continue;
		bad += borrow_edit_file(v[i].name, d, size, &c);
		free(d);
	}
	printf("%s borrow-edit: %lu edits, %lu runs with a failed allocation; %d failed\n", bad ? "FAIL" : "ok  ", c.edits,
		c.failed - c.edits, bad);
	failures += bad || !c.lent;
	free(v);
	return 0;
}

/* The allocations of a borrowing import failed in turn, and cut and damaged files that borrow what
 * an import of the same bytes decoded */
static int borrow_damage(const char *name, const unsigned char *data, size_t size, struct borrow_counts *n)
{
	unsigned char *copy = (unsigned char *)malloc(size ? size : 1);
	struct tabby_song song;
	struct counting c;
	struct tabby_song_allocator a;
	unsigned x = 0x5EED;
	int bad = 0, i, ruleset = TABBY_SONG_RULES_IT;

	for (i = 0; i < 4; i++) {
		struct lender l;
		unsigned long k;
		int r = TABBY_SONG_ERR_NOMEM;

		ruleset = all_rules[i & 1];
		if (borrow_import(data, size, ruleset, NULL, NULL, 0, &song) != TABBY_SONG_OK)
			continue;
		BORROW_CHECK(lender_make(&l, song.bank) == 0, "no memory");
		tabby_song_release(&song);
		l.only = 1;
		for (k = 1; !bad; k = NEXT_FAIL(k)) {
			a = counting_allocator(&c);
			c.fail_at = k;
			c.fail_only_one = 1;
			r = borrow_import(data, size, ruleset, &a, &l, i >> 1, &song);
			if (r == TABBY_SONG_OK)
				tabby_song_release(&song);
			BORROW_CHECK((r == TABBY_SONG_OK || r == TABBY_SONG_ERR_NOMEM) && !c.live && !c.blocks && !c.size_mismatch,
				"allocation %lu gave %d, %lld bytes left", k, r, c.live);
			n->failed++;
			if (c.calls < k)
				break;
		}
		lender_free(&l);
	}
	for (i = 0; i < 60 && !bad && size; i++) {
		const size_t cut = i & 1 ? size - (x >> 8) % size : size;
		struct lender l;
		char *want;
		int m;

		memcpy(copy, data, size);
		for (m = 0; m < i % 7; m++) {
			x = x * 1103515245u + 12345u;
			copy[(x >> 8) % size] = (unsigned char)(x >> 24);
		}
		x = x * 1103515245u + 12345u;
		ruleset = all_rules[i % 3];
		a = counting_allocator(&c);
		c.ceiling = FUZZ_CEILING;
		if (borrow_import(copy, cut, ruleset, &a, NULL, 0, &song) != TABBY_SONG_OK)
			continue;
		BORROW_CHECK(lender_make(&l, song.bank) == 0, "no memory");
		want = borrow_dump(&song, NULL);
		tabby_song_release(&song);
		if (want)
			bad += borrow_one(name, copy, cut, ruleset, &l, want, 0, n);
		free(want);
		lender_free(&l);
	}
	free(copy);
	return bad;
}

static int case_borrow_fuzz(const char *dir)
{
	struct vector *v;
	struct borrow_counts c;
	int n = load_manifest(dir, &v), i, bad = 0;

	memset(&c, 0, sizeof(c));
	if (n <= 0)
		return 1;
	for (i = 0; i < n; i++) {
		size_t size;
		unsigned char *d = strstr(v[i].name, "huge") ? NULL : load_vector(dir, &v[i], &size);

		if (!d)
			continue;
		bad += borrow_damage(v[i].name, d, size, &c);
		free(d);
	}
	printf("%s borrow-fuzz: %lu runs with a failed allocation, %lu damaged songs, %lu samples lent; %d failed\n",
		bad ? "FAIL" : "ok  ", c.failed, c.imports, c.lent, bad);
	failures += bad;
	free(v);
	return 0;
}

int main(int argc, char **argv)
{
	const char *dir = argc > 2 ? argv[2] : "tests/song/vectors/it";
	const char *c;

	if (argc < 2) {
		printf("usage: song-test CASE [VECTOR-DIR]\n"
			"       song-test oom|fuzz|fuzz-short|borrow|borrow-edit|borrow-fuzz FILE FILE...\n");
		return 2;
	}
	if (argc > 3) {
		named_files = argv + 2;
		named_count = argc - 2;
	}
	c = argv[1];
	if (strcmp(c, "reader") == 0)
		case_reader();
	else if (strcmp(c, "codepage") == 0)
		case_codepage();
	else if (strcmp(c, "compat_table") == 0)
		case_compat_table();
	else if (strcmp(c, "sha256") == 0)
		case_sha256();
	else if (strcmp(c, "tune") == 0)
		case_tune();
	else if (strcmp(c, "top_speed") == 0)
		case_top_speed();
	else if (strcmp(c, "loop_tick") == 0)
		case_loop_tick();
	else if (strcmp(c, "macro_parse") == 0)
		case_macro_parse();
	else if (strcmp(c, "api") == 0)
		case_api();
	else if (strcmp(c, "counting") == 0)
		case_counting();
	else if (strcmp(c, "vectors") == 0)
		case_vectors(dir);
	else if (strcmp(c, "oom") == 0)
		case_oom(dir);
	else if (strcmp(c, "fuzz") == 0)
		case_fuzz(dir, 0);
	else if (strcmp(c, "fuzz-short") == 0)
		case_fuzz(dir, 1);
	else if (strcmp(c, "borrow") == 0)
		case_borrow(dir);
	else if (strcmp(c, "borrow-edit") == 0)
		case_borrow_edit(dir);
	else if (strcmp(c, "borrow-fuzz") == 0)
		case_borrow_fuzz(dir);
	else {
		printf("unknown case %s\n", c);
		return 2;
	}
	if (failures) {
		printf("FAIL song %s: %d\n", c, failures);
		return 1;
	}
	printf("ok   song %s\n", c);
	return 0;
}
