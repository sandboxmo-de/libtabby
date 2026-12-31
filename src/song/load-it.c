/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT importer (SPEC-load-it). Field names in comments are ITTECH.TXT's.
 * Damaged files load the way the baselines expect, so the order of reads
 * matters throughout: later steps read from wherever earlier ones left the
 * reader. */

#include <string.h>

#include "song-internal.h"

struct it_header {
	uint8_t name[26];
	uint8_t hilight[2];
	uint32_t ordnum, insnum, smpnum, patnum, cwtv, cmwt, flags, special;
	uint8_t gv, mv, is, it, sep, pwd;
	uint32_t msglen, msgoff, reserved;
	uint8_t chnpan[64], chnvol[64];
};

/* Reads the 192-byte header field by field. 0, or -1 when any field comes
 * up short or the ID is wrong. */
static int read_header(struct tabby_rd *rd, struct it_header *h)
{
	uint8_t id[4], b[2], w[4];
	uint32_t *words[8];
	uint8_t *bytes[6];
	int i;

	if (tabby_rd_read(rd, id, 4) != 4 || memcmp(id, "IMPM", 4) != 0)
		return -1;
	if (tabby_rd_read(rd, h->name, 26) != 26 || tabby_rd_read(rd, h->hilight, 2) != 2)
		return -1;
	words[0] = &h->ordnum; words[1] = &h->insnum; words[2] = &h->smpnum; words[3] = &h->patnum;
	words[4] = &h->cwtv; words[5] = &h->cmwt; words[6] = &h->flags; words[7] = &h->special;
	for (i = 0; i < 8; i++) {
		if (tabby_rd_read(rd, b, 2) != 2)
			return -1;
		*words[i] = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
	}
	bytes[0] = &h->gv; bytes[1] = &h->mv; bytes[2] = &h->is; bytes[3] = &h->it;
	bytes[4] = &h->sep; bytes[5] = &h->pwd;
	for (i = 0; i < 6; i++)
		if (tabby_rd_read(rd, bytes[i], 1) != 1)
			return -1;
	if (tabby_rd_read(rd, b, 2) != 2)
		return -1;
	h->msglen = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
	if (tabby_rd_read(rd, w, 4) != 4)
		return -1;
	h->msgoff = (uint32_t)w[0] | ((uint32_t)w[1] << 8) | ((uint32_t)w[2] << 16) | ((uint32_t)w[3] << 24);
	if (tabby_rd_read(rd, w, 4) != 4)
		return -1;
	h->reserved = (uint32_t)w[0] | ((uint32_t)w[1] << 8) | ((uint32_t)w[2] << 16) | ((uint32_t)w[3] << 24);
	if (tabby_rd_read(rd, h->chnpan, 64) != 64 || tabby_rd_read(rd, h->chnvol, 64) != 64)
		return -1;
	return 0;
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Bytes up to the first NUL, at most n */
static size_t until_nul(const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n && p[i]; i++)
		;
	return i;
}

/* ------------------------------------------------------------------------ */
/* Tracker identification (SPEC-load-it 10) */

/* Rule 4's fingerprints (SPEC-load-it 10.2), in the order they're tried */
enum {
	FP_OPENSPC = 1, FP_OPENMPT, FP_OPENMPT_117, FP_OPENMPT_11702, FP_MODPLUG_COMPAT,
	FP_MODPLUG_100A5, FP_MODPLUG_B33, FP_CHIBI, FP_CHEESE, FP_NONE, FP_UNKNOWN,
};

static int it_fingerprint(const struct it_header *h)
{
	const uint32_t cwtv = h->cwtv, cmwt = h->cmwt;

	if (cwtv == 0x0214 && cmwt == 0x0200 && h->flags == 9 && h->special == 0 && h->hilight[0] == 0
	    && h->hilight[1] == 0 && h->insnum == 0 && h->patnum + 1 == h->ordnum && h->gv == 128
	    && h->mv == 100 && h->is == 1 && h->sep == 128 && h->pwd == 0 && h->msglen == 0
	    && h->msgoff == 0 && h->reserved == 0)
		return FP_OPENSPC;
	if ((cwtv >> 12) == 5)
		return FP_OPENMPT;
	if (cwtv == 0x0888 && cmwt == 0x0888 && h->reserved == 0)
		return FP_OPENMPT_117;
	if (cwtv == 0x0300 && cmwt == 0x0300 && h->reserved == 0 && h->ordnum == 256 && h->sep == 128
	    && h->pwd == 0)
		return FP_OPENMPT_11702;
	if (cwtv == 0x0217 && cmwt == 0x0200 && h->reserved == 0)
		return FP_MODPLUG_COMPAT;
	if (cwtv == 0x0214 && cmwt == 0x0200 && h->reserved == 0)
		return FP_MODPLUG_100A5;
	if (cwtv == 0x0214 && cmwt == 0x0202 && h->reserved == 0)
		return FP_MODPLUG_B33;
	if (cwtv == 0x0214 && cmwt == 0x0214 && h->reserved == 0x49424843u)
		return FP_CHIBI;
	if (cwtv == 0x0214 && cmwt == 0x0214 && (h->flags & 0x10C6) == 4 && h->special <= 1
	    && h->reserved == 0)
		return FP_CHEESE;
	return (cwtv >> 12) == 0 ? FP_NONE : FP_UNKNOWN;
}

/* Windows-1252 when rule 4 matched a fingerprint Schism marks as ModPlug or
 * OpenMPT and no earlier rule matched (10.4) */
static int it_codepage(const struct it_header *h, int bero, uint32_t hist)
{
	if (bero || (h->cwtv >> 12) == 1)
		return TABBY_SONG_CP437;
	if ((h->cwtv >> 12) == 0 && hist != 0 && h->reserved != 0)
		return TABBY_SONG_CP437;
	switch (it_fingerprint(h)) {
	case FP_OPENMPT:
	case FP_OPENMPT_117:
	case FP_OPENMPT_11702:
	case FP_MODPLUG_COMPAT:
	case FP_MODPLUG_100A5:
	case FP_MODPLUG_B33:
		return TABBY_SONG_WINDOWS1252;
	}
	return TABBY_SONG_CP437;
}

/* The first Schism Tracker version with each behaviour; a flag is cleared
 * when its threshold is at least the file's version */
static const struct {
	uint16_t threshold;
	uint8_t flag;
} schism_compat[] = {
	{ 0x079A, TABBY_COMPAT_PERIODS_ARE_HERTZ },
	{ 0x0970, TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG },
	{ 0x1087, TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN },
	{ 0x1087, TABBY_COMPAT_IT_PANNING_RESET },
	{ 0x113E, TABBY_COMPAT_IT_PITCH_PAN_SEPARATION },
	{ 0x11F2, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT },
	{ 0x11F2, TABBY_COMPAT_IT_PORTAMENTO_SWAP_RESETS_POS },
	{ 0x11F2, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER },
	{ 0x132B, TABBY_COMPAT_IT_INITIAL_NOTE_MEMORY },
	{ 0x1409, TABBY_COMPAT_IT_DCT_BEHAVIOUR },
	{ 0x140B, TABBY_COMPAT_IT_SAMPLE_AND_HOLD_PANBRELLO },
	{ 0x140B, TABBY_COMPAT_IT_PORTA_NO_NOTE },
	{ 0x140E, TABBY_COMPAT_IT_FIRST_TICK_HANDLING },
	{ 0x140E, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER },
	{ 0x1499, TABBY_COMPAT_IT_PANBRELLO_HOLD },
	{ 0x14D9, TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO },
	{ 0x14D9, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL },
	{ 0x14E8, TABBY_COMPAT_IT_OFFSET_WITH_INSTR_NUMBER },
	{ 0x1573, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES },
	{ 0x15CA, TABBY_COMPAT_IT_CARRY_AFTER_NOTE_OFF },
	{ 0x17CA, TABBY_COMPAT_IT_COMPAT_GXX_CARRY_PORTA_WITH_INS },
};

/* For the test that checks the table against the spec's hash */
size_t tabby_it_compat_table(uint16_t *thresholds, uint8_t *flags, size_t max);
size_t tabby_it_compat_table(uint16_t *thresholds, uint8_t *flags, size_t max)
{
	size_t n = sizeof(schism_compat) / sizeof(schism_compat[0]), i;

	for (i = 0; i < n && i < max; i++) {
		thresholds[i] = schism_compat[i].threshold;
		flags[i] = schism_compat[i].flag;
	}
	return n;
}

static uint32_t schism_compat_flags(const struct it_header *h, int bero)
{
	uint32_t compat = TABBY_COMPAT_ALL, v;
	size_t i;

	if ((h->cwtv >> 12) != 1 || bero)
		return compat;
	v = h->cwtv == 0x1FFF ? h->reserved : (h->cwtv & 0xFFFu);
	for (i = 0; i < sizeof(schism_compat) / sizeof(schism_compat[0]); i++)
		if (schism_compat[i].threshold >= v)
			compat &= ~(1ul << schism_compat[i].flag);
	/* Schism files saved before 2021-05-02 without linear slides play
	 * Amiga slides on periods (SPEC-load-it 10.1) */
	if (!(h->flags & 8) && 0x1087 >= v)
		compat &= ~(1ul << TABBY_COMPAT_PERIODS_ARE_HERTZ);
	return compat;
}

/* ------------------------------------------------------------------------ */
/* Instruments (SPEC-load-it 5) */

static void set_names(struct tabby_song_instrument *ins, const uint8_t *name, size_t namelen,
	const uint8_t *file, int cp)
{
	ins->name_blank = tabby_song_name_blank(name, 25);
	tabby_song_to_utf8(name, until_nul(name, namelen), cp, 0, ins->name, sizeof(ins->name));
	tabby_song_to_utf8(file, until_nul(file, 12), cp, 0, ins->filename, sizeof(ins->filename));
}

/* The note map: 120 (note, sample) pairs a byte at a time. 0 when it was
 * read in full. */
static int read_note_map(struct tabby_rd *rd, struct tabby_song_instrument *ins)
{
	int n;

	for (n = 0; n < 120; n++) {
		int note = tabby_rd_byte(rd);
		int smp = tabby_rd_byte(rd);

		if (note < 0 || smp < 0)
			return -1;
		ins->note_map[n] = (uint8_t)(note <= 119 ? note : n);
		ins->sample_map[n] = (uint16_t)smp;
	}
	return 0;
}

static uint8_t clamp_u8(int v, int lo, int hi)
{
	return (uint8_t)(v < lo ? lo : v > hi ? hi : v);
}

static void read_instrument_new(struct tabby_rd *rd, struct tabby_song_instrument *ins, int cp, int ruleset)
{
	uint8_t id[4], file[12], z, nna, dct, dca, fo[2], pps, ppc, gbv, dfp, rv, rp, tv[2], nos, un;
	uint8_t name[26], ifc, ifr, mch, mpr, bank[2];
	int e;

#define RD(p, n) if (tabby_rd_read(rd, (p), (n)) != (n)) return
	RD(id, 4); RD(file, 12); RD(&z, 1); RD(&nna, 1); RD(&dct, 1); RD(&dca, 1); RD(fo, 2);
	RD(&pps, 1); RD(&ppc, 1); RD(&gbv, 1); RD(&dfp, 1); RD(&rv, 1); RD(&rp, 1); RD(tv, 2);
	RD(&nos, 1); RD(&un, 1); RD(name, 26); RD(&ifc, 1); RD(&ifr, 1); RD(&mch, 1); RD(&mpr, 1);
	RD(bank, 2);
#undef RD
	/* BASS doesn't look at the mark (11.6) */
	if (ruleset == TABBY_SONG_RULES_IT && memcmp(id, "IMPI", 4) != 0)
		return;

	set_names(ins, name, 25, file, cp);
	ins->layout = TABBY_INS_LAYOUT_NEW;
	ins->nna = nna % 4;
	ins->dct = dct % 4;
	ins->dca = dca % 3;
	if (ruleset != TABBY_SONG_RULES_IT)
		tabby_bass_note_actions(nna, dct, dca, &ins->nna, &ins->dct, &ins->dca);
	ins->fadeout = ((uint32_t)fo[0] | ((uint32_t)fo[1] << 8)) * 32u;
	{
		int s = (int8_t)pps;

		ins->pps = (int8_t)(s < -32 ? -32 : s > 32 ? 32 : s);
	}
	ins->ppc = ppc > 119 ? 119 : ppc;
	ins->global_volume = gbv > 128 ? 128 : gbv;
	ins->pan = (uint16_t)(((dfp & 127) > 64 ? 64 : (dfp & 127)) * 4);
	if (!(dfp & 128))
		ins->flags |= TABBY_INS_SET_PAN;
	ins->vol_swing = rv > 100 ? 100 : rv;
	ins->pan_swing = rp > 64 ? 64 : rp;
	ins->cutoff = ifc;
	ins->resonance = ifr;
	if (mch == 0)
		ins->midi_channel_mask = 0;
	else if (mch <= 16)
		ins->midi_channel_mask = 1u << (mch - 1);
	else
		ins->midi_channel_mask = 0x10000u + mch;
	ins->midi_program = mpr;
	ins->midi_bank = (int32_t)((uint32_t)bank[0] | ((uint32_t)bank[1] << 8));

	if (read_note_map(rd, ins) != 0)
		return;

	for (e = 0; e < 3; e++) {
		struct tabby_song_envelope *env = &ins->env[e];
		const int adj = e == TABBY_ENV_VOLUME ? 0 : 32;
		uint8_t raw[82];
		int count, i;
		unsigned flg;

		tabby_rd_read(rd, raw, 82);
		flg = raw[0];
		count = raw[1] < 2 ? 2 : raw[1] > 25 ? 25 : raw[1];
		env->nodes = (uint8_t)count;
		env->filled = raw[1] < 2 ? (uint8_t)(2 - raw[1]) : 0;
		env->loop_start = raw[2] > count ? (uint8_t)count : raw[2];
		env->loop_end = clamp_u8(raw[3], env->loop_start, count);
		env->sustain_start = raw[4] > count ? (uint8_t)count : raw[4];
		env->sustain_end = clamp_u8(raw[5], env->sustain_start, count);
		for (i = 0; i < count; i++) {
			const uint8_t *node = raw + 6 + 3 * i;

			/* BASS takes the sum as a byte without a sign (SPEC-player-bass 6.13, C14) */
			env->values[i] = ruleset == TABBY_SONG_RULES_IT ? clamp_u8((int8_t)node[0] + adj, 0, 64)
				: clamp_u8((uint8_t)(node[0] + adj), 0, 64);
			env->ticks[i] = (int32_t)((uint32_t)node[1] | ((uint32_t)node[2] << 8));
		}
		env->ticks[0] = 0;
		if (flg & 1)
			ins->flags |= TABBY_INS_ENV_ON << (4 * e);
		if (flg & 2)
			ins->flags |= TABBY_INS_ENV_LOOP << (4 * e);
		if (flg & 4)
			ins->flags |= TABBY_INS_ENV_SUSTAIN << (4 * e);
		if (flg & 8)
			ins->flags |= TABBY_INS_ENV_CARRY << (4 * e);
		if (e == TABBY_ENV_PITCH && (flg & 128))
			ins->flags |= TABBY_INS_FILTER;
	}
	tabby_rd_seek_rel(rd, 4);
}

static void read_instrument_old(struct tabby_rd *rd, struct tabby_song_instrument *ins, int cp, int ruleset)
{
	uint8_t id[4], file[12], z, flg, vls, vle, sls, sle, un2[2], fo[2], nna, dnc, tv[2], nos, un;
	uint8_t name[26], un6[6], env[200], nodes[50];
	struct tabby_song_envelope *ve = &ins->env[TABBY_ENV_VOLUME];
	int i;

#define RD(p, n) if (tabby_rd_read(rd, (p), (n)) != (n)) return
	RD(id, 4); RD(file, 12); RD(&z, 1); RD(&flg, 1); RD(&vls, 1); RD(&vle, 1); RD(&sls, 1);
	RD(&sle, 1); RD(un2, 2); RD(fo, 2); RD(&nna, 1); RD(&dnc, 1); RD(tv, 2); RD(&nos, 1);
	RD(&un, 1); RD(name, 26); RD(un6, 6);
#undef RD
	/* BASS doesn't look at the mark (11.6) */
	if (ruleset == TABBY_SONG_RULES_IT && memcmp(id, "IMPI", 4) != 0)
		return;

	set_names(ins, name, 25, file, cp);
	ins->nna = nna % 4;
	if (ruleset != TABBY_SONG_RULES_IT) {
		tabby_bass_note_actions(nna, dnc, 0, &ins->nna, &ins->dct, &ins->dca);
	} else if (dnc) {
		ins->dct = 1;  /* note */
		ins->dca = 0;  /* note cut */
	}
	ins->fadeout = ((uint32_t)fo[0] | ((uint32_t)fo[1] << 8)) * 64u;
	ins->layout = TABBY_INS_LAYOUT_OLD;
	ins->pps = 0;
	ins->ppc = 61;
	ins->global_volume = 128;
	ins->pan = 128;
	ins->flags &= ~TABBY_INS_SET_PAN;

	if (read_note_map(rd, ins) != 0)
		return;

	if (flg & 1)
		ins->flags |= TABBY_INS_ENV_ON;
	if (flg & 2)
		ins->flags |= TABBY_INS_ENV_LOOP;
	if (flg & 4)
		ins->flags |= TABBY_INS_ENV_SUSTAIN;
	ve->loop_start = vls;
	ve->loop_end = vle;
	ve->sustain_start = sls;
	ve->sustain_end = sle;
	if (tabby_rd_read(rd, env, 200) != 200 || tabby_rd_read(rd, nodes, 50) != 50)
		return;
	ve->nodes = 25;
	for (i = 0; i < 25; i++) {
		if (nodes[2 * i] == 0xFF) {
			ve->nodes = (uint8_t)i;
			break;
		}
		ve->ticks[i] = nodes[2 * i];
		ve->values[i] = nodes[2 * i + 1];
	}
}

/* ------------------------------------------------------------------------ */
/* Samples (SPEC-load-it 6) */

static void read_sample(struct tabby_import *imp, uint32_t n, const struct it_header *h, int cp)
{
	struct tabby_rd *rd = &imp->rd;
	struct tabby_song_sample *s = &imp->bank->samples[n - 1];
	uint8_t id[4], file[12], z, gvl, flg, vol, name[26], cvt, dfp, w[24], ptr[4], vis, vid, vir, vit;
	uint32_t length, after;

#define RD(p, k) if (tabby_rd_read(rd, (p), (k)) != (k)) return
	RD(id, 4); RD(file, 12); RD(&z, 1); RD(&gvl, 1); RD(&flg, 1); RD(&vol, 1); RD(name, 26);
	RD(&cvt, 1); RD(&dfp, 1); RD(w, 24); RD(ptr, 4); RD(&vis, 1); RD(&vid, 1); RD(&vir, 1);
	RD(&vit, 1);
#undef RD
	/* BASS looks at neither the mark nor the version (11.5) */
	imp->other_points = memcmp(id, "IMPS", 4) != 0;
	if (imp->ruleset == TABBY_SONG_RULES_IT && imp->other_points)
		return;

	length = le32(w);
	s->length = length;
	s->global_volume = gvl;
	/* a ping-pong bit counts only with its loop bit (6.1) */
	if (flg & 0x10) {
		s->flags |= TABBY_SAMPLE_LOOP;
		if (flg & 0x40)
			s->flags |= TABBY_SAMPLE_PINGPONG;
	}
	if (flg & 0x20) {
		s->flags |= TABBY_SAMPLE_SUSTAIN;
		if (flg & 0x80)
			s->flags |= TABBY_SAMPLE_SUS_PINGPONG;
	}
	if (h->cwtv < 0x214) {
		if (imp->ruleset == TABBY_SONG_RULES_IT)
			flg &= (uint8_t)~4u;
		else if (flg & 4)
			imp->other_points = 1;
	}
	tabby_song_to_utf8(name, until_nul(name, 26), cp, 0, s->name, sizeof(s->name));
	s->name_blank = tabby_song_name_blank(name, 25);
	tabby_song_to_utf8(file, until_nul(file, 12), cp, 0, s->filename, sizeof(s->filename));
	s->volume = (uint16_t)(vol * 4);
	s->raw_volume = vol;
	s->pan = (uint32_t)(dfp & 127) * 4;
	if (dfp & 128)
		s->flags |= TABBY_SAMPLE_PAN;
	s->raw_pan = dfp;
	s->tuning = TABBY_TUNING_HZ;
	s->origin = TABBY_SONG_FORMAT_IT;
	s->loop_start = le32(w + 4);
	s->loop_end = le32(w + 8);
	s->c5speed = le32(w + 12);
	s->sustain_start = le32(w + 16);
	s->sustain_end = le32(w + 20);
	s->vib_type = vit & 3;
	s->vib_rate = vir;
	s->vib_depth = vid;
	s->vib_speed = vis;

	after = (uint32_t)rd->pos;
	if (!(flg & 1)) {
		s->length = 0;
	} else if (cvt == 64 && length == 12) {
		tabby_rd_seek(rd, le32(ptr));
		tabby_rd_read(rd, s->adlib, 12);
		tabby_import_adlib_placeholder(imp, n);
	} else {
		struct tabby_sr_format f;

		tabby_rd_seek(rd, le32(ptr));
		f.bits = (flg & 2) ? 16 : 8;
		f.layout = (flg & 4) ? TABBY_SR_STEREO_SPLIT : TABBY_SR_MONO;
		f.big_endian = 0;
		if (flg & 8)
			f.encoding = (cvt & 4) ? TABBY_SR_IT215 : TABBY_SR_IT214;
		else if (cvt & 4)
			f.encoding = TABBY_SR_DELTA;
		else if (cvt & 1)
			f.encoding = TABBY_SR_SIGNED;
		else
			f.encoding = TABBY_SR_UNSIGNED;
		tabby_import_sample_data(imp, n, &f);
	}
	tabby_rd_seek(rd, after);
}

/* ------------------------------------------------------------------------ */
/* Patterns (SPEC-load-it 8) */

static uint16_t convert_note(int b, int ruleset)
{
	if (b == 255)
		return TABBY_NOTE_OFF;
	if (b == 254)
		return TABBY_NOTE_CUT;
	if (b <= 119)
		return (uint16_t)(TABBY_NOTE_FIRST + b);
	if (ruleset != TABBY_SONG_RULES_IT)
		return b == 253 ? TABBY_NOTE_OFF : TABBY_NOTE_NONE;
	return TABBY_NOTE_FADE;
}

/* Volume column byte into slot 0; out-of-range bytes leave the cell alone */
static void convert_volume(int v, struct tabby_song_cell *c)
{
	static const struct {
		uint8_t lo, hi;
		uint16_t type;
	} ranges[] = {
		{ 0, 64, TABBY_CMD_IT_VOLUME },
		{ 128, 192, TABBY_CMD_IT_PAN },
		{ 65, 74, TABBY_CMD_IT_FINE_VOLUME_UP },
		{ 75, 84, TABBY_CMD_IT_FINE_VOLUME_DOWN },
		{ 85, 94, TABBY_CMD_IT_VOLUME_SLIDE_UP },
		{ 95, 104, TABBY_CMD_IT_VOLUME_SLIDE_DOWN },
		{ 105, 114, TABBY_CMD_IT_PITCH_DOWN },
		{ 115, 124, TABBY_CMD_IT_PITCH_UP },
		{ 193, 202, TABBY_CMD_IT_TONE_PORTAMENTO },
		{ 203, 212, TABBY_CMD_IT_VIBRATO_DEPTH },
	};
	size_t i;

	for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
		if (v >= ranges[i].lo && v <= ranges[i].hi) {
			c->type[0] = ranges[i].type;
			c->param[0] = (uint8_t)(v - ranges[i].lo);
			return;
		}
}

/* BASS has no effect past 26 and doesn't look at the version (11.4) */
static void convert_effect(int e, int p, uint32_t cwtv, int ruleset, struct tabby_song_cell *c)
{
	const int it = ruleset == TABBY_SONG_RULES_IT, cmd = it ? e & 31 : e;
	uint16_t type = TABBY_CMD_NONE;

	if (cmd >= 1 && cmd <= 26)
		type = (uint16_t)(TABBY_CMD_IT_A + (cmd - 1));
	else if (it && cmd == 28)
		type = TABBY_CMD_IT_LETTER('Z');
	if (it && type == TABBY_CMD_IT_LETTER('S') && p >= 0xA0 && p <= 0xAF && cwtv < 0x200)
		type = TABBY_CMD_NONE;
	else if (it && type == TABBY_CMD_IT_LETTER('V') && p > 0x80 && cwtv >= 0x1000 && cwtv <= 0x1050)
		p = 0x80;
	c->type[1] = type;
	c->param[1] = (uint8_t)p;
}

/* What each channel's next entry can refer back to. IT rules start every pattern with a blank
 * one, and under BASS's it goes on from pattern to pattern (8.3). */
struct packed_state {
	uint8_t mask[64];
	uint8_t have[64];   /* bit k: kind k (note, instrument, volume, effect) was read */
	struct tabby_song_cell prev[64];
};

static void packed_start(struct packed_state *ps, int ruleset)
{
	int c;

	memset(ps, 0, sizeof(*ps));
	if (ruleset == TABBY_SONG_RULES_IT)
		return;
	/* BASS starts from bytes of 0, a C-0 and a volume of 0, as if they had been read */
	for (c = 0; c < 64; c++) {
		ps->have[c] = 15;
		ps->prev[c].note = convert_note(0, ruleset);
		convert_volume(0, &ps->prev[c]);
	}
}

/* A byte of an entry. Past the end of the file IT rules have the end marker, stored as 255, and
 * BASS a 0 (8.1). */
static int packed_byte(struct tabby_rd *rd, int ruleset)
{
	const int b = tabby_rd_byte(rd);

	return b >= 0 ? b : ruleset == TABBY_SONG_RULES_IT ? 255 : 0;
}

/* One pass over a pattern's packed data. With cells NULL it only works out
 * the width (one more than the highest channel any entry writes); otherwise
 * it fills the cells, width channels per row. *written gets the channels with
 * an instrument or effect byte, whatever its value. */
static uint32_t unpack(struct tabby_import *imp, uint32_t rows, struct tabby_song_cell *cells,
	uint32_t width, uint32_t cwtv, struct packed_state *ps, uint64_t *written)
{
	struct tabby_rd *rd = &imp->rd;
	uint8_t *const mask = ps->mask, *const have = ps->have;
	struct tabby_song_cell *const prev = ps->prev;
	uint32_t r = 0, maxw = 0;

	*written = 0;
	while (r < rows) {
		int c = tabby_rd_byte(rd), ch, m;
		struct tabby_song_cell dummy, *cell;
		int unset = 0;

		if (c < 0)
			break;
		if (c == 0) {
			r++;
			continue;
		}
		ch = (c - 1) & 63;
		if (c & 0x80) {
			m = packed_byte(rd, imp->ruleset);
			mask[ch] = (uint8_t)m;
		} else {
			m = mask[ch];
		}
		if ((uint32_t)ch + 1 > maxw)
			maxw = (uint32_t)ch + 1;
		if (cells) {
			cell = &cells[(size_t)r * width + ch];
		} else {
			memset(&dummy, 0, sizeof(dummy));
			cell = &dummy;
		}
		if (m & (2 | 8))
			*written |= (uint64_t)1 << ch;
		if (m & 1) {
			cell->note = convert_note(packed_byte(rd, imp->ruleset), imp->ruleset);
			prev[ch].note = cell->note;
			have[ch] |= 1;
		}
		if (m & 2) {
			cell->instrument = (uint16_t)packed_byte(rd, imp->ruleset);
			prev[ch].instrument = cell->instrument;
			have[ch] |= 2;
		}
		if (m & 4) {
			convert_volume(packed_byte(rd, imp->ruleset), cell);
			prev[ch].type[0] = cell->type[0];
			prev[ch].param[0] = cell->param[0];
			have[ch] |= 4;
		}
		if (m & 8) {
			int e = packed_byte(rd, imp->ruleset);
			int p = packed_byte(rd, imp->ruleset);

			convert_effect(e, p, cwtv, imp->ruleset, cell);
			prev[ch].type[1] = cell->type[1];
			prev[ch].param[1] = cell->param[1];
			have[ch] |= 8;
		}
		if (m & 0x10) {
			cell->note = prev[ch].note;
			unset |= !(have[ch] & 1);
		}
		if (m & 0x20) {
			cell->instrument = prev[ch].instrument;
			unset |= !(have[ch] & 2);
		}
		if (m & 0x40) {
			cell->type[0] = prev[ch].type[0];
			cell->param[0] = prev[ch].param[0];
			unset |= !(have[ch] & 4);
		}
		if (m & 0x80) {
			cell->type[1] = prev[ch].type[1];
			cell->param[1] = prev[ch].param[1];
			unset |= !(have[ch] & 8);
		}
		/* counted on the first pass, which every pattern gets, so a pattern a
		 * partial import leaves out still counts */
		if (!cells && unset)
			imp->q->warnings[TABBY_WARN_IT_COPY_UNSET]++;
	}
	return maxw;
}

static void read_pattern(struct tabby_import *imp, uint32_t p, uint32_t offset, uint32_t cwtv,
	struct packed_state *ps)
{
	struct tabby_rd *rd = &imp->rd;
	struct tabby_rd mark;
	struct packed_state before;
	uint32_t rows, width;
	uint64_t written;
	struct tabby_song_cell *cells;

	tabby_rd_seek(rd, offset);
	tabby_rd_u16le(rd);           /* byte count, ignored */
	rows = tabby_rd_u16le(rd);
	tabby_rd_seek_rel(rd, 4);
	if (imp->ruleset == TABBY_SONG_RULES_IT)
		packed_start(ps, imp->ruleset);
	mark = *rd;
	before = *ps;
	width = unpack(imp, rows, NULL, 0, cwtv, ps, &written);
	cells = tabby_import_pattern(imp, p, rows, width);
	/* the first pass already left the reader where the second would; a
	 * pattern without cells (empty, or left out) keeps it there */
	if (!cells)
		return;
	imp->q->patterns[p].written = written;
	*rd = mark;
	*ps = before;
	unpack(imp, rows, cells, width, cwtv, ps, &written);
}

/* ------------------------------------------------------------------------ */
/* The BASS reading of the data after the offset tables (SPEC-load-it 11.2) */

/* The effects that change the song's level, by the first 32 bits of their class ids: chorus, compressor,
 * distortion, echo, flanger, gargle, I3DL2 reverb, parametric equalizer, and waves reverb */
static int directx_effect(uint32_t id)
{
	static const uint32_t ids[] = {
		0xEFE6629C, 0xEF011F79, 0xEF114C90, 0xEF3E932C, 0xEFCA3D92, 0xDAFD8210, 0xEF985E71, 0x120CED89, 0x87FC0268,
	};
	size_t i;

	for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
		if (ids[i] == id)
			return 1;
	return 0;
}

static void bass_walk(struct tabby_import *imp, const struct it_header *h)
{
	const uint8_t *d = imp->rd.d;
	const uint64_t len = imp->rd.len;
	tabby_song_sequence *q = imp->q;
	uint64_t pos = 0xC0u + (uint64_t)h->ordnum
		+ 4u * ((uint64_t)h->insnum + h->smpnum + h->patnum);
	uint32_t k;

	tabby_song_default_macros(q->macros);
	q->profile.it_macro = TABBY_SONG_ITMACRO_DEFAULT;
	if (pos + 2 > len)
		return;
	k = (uint32_t)d[pos] | ((uint32_t)d[pos + 1] << 8);
	pos += 2 + 8 * (uint64_t)k;
	if (h->special & 8) {
		if (pos + 4896 <= len) {
			memcpy(q->macros, d + pos, 4896);
			q->profile.it_macro = TABBY_SONG_ITMACRO_BASS;
		}
		pos += 4896;
	}
	while (pos + 8 <= len) {
		const uint8_t *id = d + pos;
		uint32_t clen = le32(d + pos + 4);

		if (id[0] == 'F' && id[1] == 'X') {
			if (clen >= 4 && pos + 16 <= len && memcmp(d + pos + 8, "OMXD", 4) == 0
			    && directx_effect(le32(d + pos + 12)))
				q->profile.it_dmo = 1;
		} else if (memcmp(id, "CHFX", 4) != 0 && memcmp(id, "CNAM", 4) != 0
			   && memcmp(id, "PNAM", 4) != 0) {
			break;
		}
		pos += 8 + (uint64_t)clen;
	}
}

/* ------------------------------------------------------------------------ */

int tabby_probe_it(const void *data, size_t size)
{
	struct tabby_rd rd;
	struct it_header h;

	tabby_rd_init(&rd, data, size);
	return read_header(&rd, &h) == 0;
}

int tabby_import_it(struct tabby_import *imp)
{
	struct tabby_rd *rd = &imp->rd;
	tabby_song_sequence *q = imp->q;
	struct tabby_song_settings *st = &q->settings;
	struct it_header h;
	uint32_t insoff[255], smpoff[255], patoff[240];
	uint32_t nins, nsmp, i, hist = 0, lowest;
	int old_midi, bero = 0, cp;
	struct packed_state packed;
	uint8_t name[26];
	size_t nlen;

	if (read_header(rd, &h) != 0)
		return TABBY_IMPORT_NOT_MINE;
	if (h.patnum > 240)
		return TABBY_IMPORT_FORMAT;

	q->profile.format = TABBY_SONG_FORMAT_IT;
	q->profile.it_note = imp->ruleset == TABBY_SONG_RULES_IT ? TABBY_SONG_ITNOTE_FADE
		: TABBY_SONG_ITNOTE_BASS;
	q->profile.it_macro = TABBY_SONG_ITMACRO_IT;

	/* header fields (3) */
	old_midi = h.cmwt < 0x214 && h.cwtv < 0x214;
	if (h.special & 4) {
		st->highlight_minor = h.hilight[0];
		st->highlight_major = h.hilight[1];
	}
	st->flags = 0;
	if (!(h.flags & 1))
		st->flags |= TABBY_SONG_MONO;
	if (h.flags & 4)
		st->flags |= TABBY_SONG_INSTRUMENTS;
	if (h.flags & 8)
		st->flags |= TABBY_SONG_LINEAR;
	if (h.flags & 16)
		st->flags |= TABBY_SONG_OLD_EFFECTS;
	if (h.flags & 32)
		st->flags |= TABBY_SONG_COMPAT_GXX;
	if ((h.flags & 128) && !old_midi)
		st->flags |= TABBY_SONG_EMBED_MIDI;
	if (h.flags & 0x1000)
		st->flags |= TABBY_SONG_EXT_FILTER;
	st->pan_separation = h.sep;
	st->raw_global_volume = h.gv;
	st->raw_mixing_volume = h.mv;
	st->raw_speed = h.is;
	st->raw_tempo = h.it;
	tabby_song_header_values(st, TABBY_SONG_FORMAT_IT, 0);
	st->created[0] = h.cwtv;
	st->created[1] = h.cmwt;
	st->created[2] = h.reserved;
	st->created_count = 3;
	for (i = 0; i < 64; i++) {
		struct tabby_song_channel *c = &q->channels[i];
		uint8_t p = h.chnpan[i];

		c->flags = 0;
		if (p & 128) {
			c->flags |= TABBY_CHANNEL_MUTED;
			p &= 127;
		}
		if (p == 100) {
			c->flags |= TABBY_CHANNEL_SURROUND;
			c->pan = 128;
		} else {
			c->pan = (uint16_t)((p > 64 ? 64 : p) * 4);
		}
		c->volume = h.chnvol[i] > 64 ? 64 : h.chnvol[i];
		c->raw_pan = h.chnpan[i];
		c->raw_volume = h.chnvol[i];
		c->setting = 0;
	}

	/* orders (4.1) */
	q->order_length = h.ordnum > 256 ? 256 : h.ordnum;
	tabby_rd_read(rd, q->orders, q->order_length);
	if (h.ordnum == 257) {
		uint8_t b;

		tabby_rd_read(rd, &b, 1);
	} else if (h.ordnum >= 259) {
		tabby_rd_seek(rd, 1);
	}

	/* offset tables (4.2) */
	nins = h.insnum > 255 ? 255 : h.insnum;
	nsmp = h.smpnum > 255 ? 255 : h.smpnum;
	if (h.insnum > 255)
		q->warnings[TABBY_WARN_LIMIT_IGNORED] += h.insnum - 255;
	if (h.smpnum > 255)
		q->warnings[TABBY_WARN_LIMIT_IGNORED] += h.smpnum - 255;
	lowest = (h.special & 1) && h.msglen ? h.msgoff : 0xFFFFFFFFu;
	for (i = 0; i < h.insnum; i++) {
		uint32_t o = tabby_rd_u32le(rd);

		if (i < 255)
			insoff[i] = o;
		if (o < lowest)
			lowest = o;
	}
	for (i = 0; i < h.smpnum; i++) {
		uint32_t o = tabby_rd_u32le(rd);

		if (i < 255)
			smpoff[i] = o;
		if (o < lowest)
			lowest = o;
	}
	for (i = 0; i < h.patnum; i++) {
		uint32_t o = tabby_rd_u32le(rd);

		patoff[i] = o;
		if (o != 0 && o < lowest)
			lowest = o;
	}

	/* a partial import can leave out the message, the history, and each
	 * instrument, sample and pattern (SPEC-load-it 12) */
	if (tabby_import_reserve_omissions(imp, 2 + nins + nsmp + h.patnum) != 0)
		return TABBY_IMPORT_NOMEM;

	/* edit history (4.3) */
	if (h.special & 2) {
		hist = tabby_rd_u16le(rd);
		if ((uint64_t)lowest < rd->pos + 8u * (uint64_t)hist)
			hist = 0;
	}
	if (hist) {
		struct tabby_song_history_entry spare;

		q->history = (struct tabby_song_history_entry *)tabby_import_try_alloc(&q->mem,
			sizeof(*q->history) * hist);
		if (q->history)
			q->history_count = hist;
		else if (tabby_import_omit(imp, TABBY_SONG_OMIT_HISTORY, 0, sizeof(*q->history) * hist) != 0)
			return TABBY_IMPORT_NOMEM;
		/* an omitted history is still read, into a spare entry, so the reader
		 * ends where it would have */
		for (i = 0; i < hist; i++) {
			struct tabby_song_history_entry *e = q->history ? &q->history[i] : &spare;

			e->date = (uint16_t)tabby_rd_u16le(rd);
			e->time = (uint16_t)tabby_rd_u16le(rd);
			e->run_time = tabby_rd_u32le(rd);
		}
	}

	/* MIDI configuration (4.4) */
	if (old_midi) {
		if (h.special & 8)
			tabby_rd_seek_rel(rd, 4896);
		memset(q->macros, 0, sizeof(q->macros));
	} else if (h.special & 8) {
		if (tabby_rd_avail(rd, 4896))
			tabby_rd_read(rd, q->macros, 4896);
	}

	/* BeroTracker (4.5) */
	if (hist == 0) {
		uint8_t tag[4];

		tabby_rd_read(rd, tag, 4);
		bero = memcmp(tag, "MODU", 4) == 0;
	}

	cp = it_codepage(&h, bero, hist);
	q->profile.codepage = cp;

	/* song name (2.3) */
	memcpy(name, h.name, 26);
	for (i = 0; i < 26; i++)
		if (name[i] == 0)
			name[i] = ' ';
	nlen = 26;
	while (nlen > 0 && name[nlen - 1] == ' ')
		nlen--;
	tabby_song_to_utf8(name, nlen, cp, 0, st->title, sizeof(st->title));

	/* message (4.6) */
	if ((h.special & 1) && h.msglen && rd->len >= (uint64_t)h.msgoff + h.msglen) {
		uint32_t n = h.msglen > 8000 ? 8000 : h.msglen;

		tabby_rd_seek(rd, h.msgoff);
		if (tabby_import_message(imp, rd->d + rd->pos, n, cp) != 0)
			return TABBY_IMPORT_NOMEM;
		tabby_rd_seek_rel(rd, n);
	}

	/* instruments (5) */
	if (tabby_import_instrument_slots(imp, nins) != 0)
		return TABBY_IMPORT_NOMEM;
	if (!imp->structure_only) {
		for (i = 0; i < nins; i++) {
			struct tabby_song_instrument *ins;

			if (insoff[i] == 0)
				continue;
			tabby_rd_seek(rd, insoff[i]);
			ins = tabby_import_instrument(imp, i + 1);
			if (!ins) {
				struct tabby_song_instrument spare;

				if (imp->nomem)
					return TABBY_IMPORT_NOMEM;
				/* left out by a partial import: read into a spare record so
				 * the reader ends where it would have */
				tabby_song_instrument_defaults(&spare);
				ins = &spare;
				if (h.cmwt >= 0x200)
					read_instrument_new(rd, ins, cp, imp->ruleset);
				else
					read_instrument_old(rd, ins, cp, imp->ruleset);
				continue;
			}
			if (h.cmwt >= 0x200)
				read_instrument_new(rd, ins, cp, imp->ruleset);
			else
				read_instrument_old(rd, ins, cp, imp->ruleset);
		}
	}

	/* samples (6) */
	if (tabby_import_samples(imp, nsmp) != 0)
		return TABBY_IMPORT_NOMEM;
	if (!imp->structure_only) {
		for (i = 0; i < nsmp; i++) {
			tabby_rd_seek(rd, smpoff[i]);
			read_sample(imp, i + 1, &h, cp);
			if (imp->nomem)
				return TABBY_IMPORT_NOMEM;
		}
	}

	/* patterns (8) */
	if (tabby_import_pattern_slots(imp, 240) != 0)
		return TABBY_IMPORT_NOMEM;
	st->raw_pattern_count = (uint16_t)h.patnum;
	packed_start(&packed, imp->ruleset);
	for (i = 0; i < h.patnum; i++) {
		if (patoff[i] == 0)
			continue;
		read_pattern(imp, i, patoff[i], h.cwtv, &packed);
		if (imp->nomem)
			return TABBY_IMPORT_NOMEM;
	}

	/* compatibility flags (10.1) */
	st->compat = schism_compat_flags(&h, bero);

	/* the BASS reading (11.2) */
	if (imp->ruleset != TABBY_SONG_RULES_IT)
		bass_walk(imp, &h);

	return TABBY_IMPORT_OK;
}
