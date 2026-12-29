/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The song model's assets, their accessors and lifetimes, the record
 * defaults, the counting rules, and the import call with its detection
 * order (SPEC-song sections 2, 3, 5, 8.1, 10.1, 11, 15 and 16). */

#include <string.h>

#include "song-internal.h"

/* ------------------------------------------------------------------------ */
/* Memory */

void *tabby_song_mem_alloc(struct tabby_song_mem *m, size_t size)
{
	void *p;

	if (size == 0)
		size = 1;
	p = m->a.alloc(m->a.user, size);
	if (p)
		m->bytes += size;
	return p;
}

void *tabby_song_mem_zalloc(struct tabby_song_mem *m, size_t size)
{
	void *p = tabby_song_mem_alloc(m, size);

	if (p)
		memset(p, 0, size ? size : 1);
	return p;
}

void tabby_song_mem_free(struct tabby_song_mem *m, void *p, size_t size)
{
	if (!p)
		return;
	if (size == 0)
		size = 1;
	m->a.free(m->a.user, p, size);
	m->bytes -= size;
}

/* ------------------------------------------------------------------------ */
/* Strings */

const char *tabby_song_error_string(int error)
{
	switch (error) {
	case TABBY_SONG_OK: return "no error";
	case TABBY_SONG_ERR_ARGUMENT: return "invalid argument";
	case TABBY_SONG_ERR_NOMEM: return "out of memory";
	case TABBY_SONG_ERR_FORMAT: return "the importer refused the file";
	case TABBY_SONG_ERR_UNSUPPORTED: return "not a module format this build imports";
	case TABBY_SONG_ERR_RULESET: return "rule set not in this build";
	case TABBY_SONG_ERR_BUSY: return "an edit is open, or it's past the stage this call belongs to";
	}
	return "unknown error";
}

static const char *const compat_names[TABBY_COMPAT_COUNT] = {
	"kPeriodsAreHertz", "kITShortSampleRetrig", "kITDoNotOverrideChannelPan",
	"kITPanningReset", "kITPitchPanSeparation", "kITEmptyNoteMapSlot",
	"kITPortamentoSwapResetsPos", "kITInitialNoteMemory", "kITDCTBehaviour",
	"kITSampleAndHoldPanbrello", "kITPortaNoNote", "kITFirstTickHandling",
	"kITMultiSampleInstrumentNumber", "kITPanbrelloHold", "kITNoSustainOnPortamento",
	"kITEmptyNoteMapSlotIgnoreCell", "kITOffsetWithInstrNumber",
	"kITDoublePortamentoSlides", "kITCarryAfterNoteOff", "kITCompatGxxCarryPortaWithIns",
};

const char *tabby_song_omission_name(int kind)
{
	static const char *const names[] = {
		"sample", "pattern", "instrument", "envelope", "message", "history",
	};

	if (kind < TABBY_SONG_OMIT_SAMPLE || kind > TABBY_SONG_OMIT_HISTORY)
		return NULL;
	return names[kind - TABBY_SONG_OMIT_SAMPLE];
}

const char *tabby_song_compat_name(int n)
{
	if (n < 0 || n >= TABBY_COMPAT_COUNT)
		return NULL;
	return compat_names[n];
}

const char *tabby_song_command_name(unsigned type)
{
	static const char *const itvol[10] = { "v", "p", "a", "b", "c", "d", "e", "f", "g", "h" };
	static const char *const xmvol[11] = {
		"xv", "xd", "xu", "xfd", "xfu", "xs", "xh", "xp", "xl", "xr", "xg",
	};
	/* "x00" to "xff", four bytes each */
	static const char xmfx[] =
		"x00\0x01\0x02\0x03\0x04\0x05\0x06\0x07\0x08\0x09\0x0a\0x0b\0x0c\0x0d\0x0e\0x0f\0"
		"x10\0x11\0x12\0x13\0x14\0x15\0x16\0x17\0x18\0x19\0x1a\0x1b\0x1c\0x1d\0x1e\0x1f\0"
		"x20\0x21\0x22\0x23\0x24\0x25\0x26\0x27\0x28\0x29\0x2a\0x2b\0x2c\0x2d\0x2e\0x2f\0"
		"x30\0x31\0x32\0x33\0x34\0x35\0x36\0x37\0x38\0x39\0x3a\0x3b\0x3c\0x3d\0x3e\0x3f\0"
		"x40\0x41\0x42\0x43\0x44\0x45\0x46\0x47\0x48\0x49\0x4a\0x4b\0x4c\0x4d\0x4e\0x4f\0"
		"x50\0x51\0x52\0x53\0x54\0x55\0x56\0x57\0x58\0x59\0x5a\0x5b\0x5c\0x5d\0x5e\0x5f\0"
		"x60\0x61\0x62\0x63\0x64\0x65\0x66\0x67\0x68\0x69\0x6a\0x6b\0x6c\0x6d\0x6e\0x6f\0"
		"x70\0x71\0x72\0x73\0x74\0x75\0x76\0x77\0x78\0x79\0x7a\0x7b\0x7c\0x7d\0x7e\0x7f\0"
		"x80\0x81\0x82\0x83\0x84\0x85\0x86\0x87\0x88\0x89\0x8a\0x8b\0x8c\0x8d\0x8e\0x8f\0"
		"x90\0x91\0x92\0x93\0x94\0x95\0x96\0x97\0x98\0x99\0x9a\0x9b\0x9c\0x9d\0x9e\0x9f\0"
		"xa0\0xa1\0xa2\0xa3\0xa4\0xa5\0xa6\0xa7\0xa8\0xa9\0xaa\0xab\0xac\0xad\0xae\0xaf\0"
		"xb0\0xb1\0xb2\0xb3\0xb4\0xb5\0xb6\0xb7\0xb8\0xb9\0xba\0xbb\0xbc\0xbd\0xbe\0xbf\0"
		"xc0\0xc1\0xc2\0xc3\0xc4\0xc5\0xc6\0xc7\0xc8\0xc9\0xca\0xcb\0xcc\0xcd\0xce\0xcf\0"
		"xd0\0xd1\0xd2\0xd3\0xd4\0xd5\0xd6\0xd7\0xd8\0xd9\0xda\0xdb\0xdc\0xdd\0xde\0xdf\0"
		"xe0\0xe1\0xe2\0xe3\0xe4\0xe5\0xe6\0xe7\0xe8\0xe9\0xea\0xeb\0xec\0xed\0xee\0xef\0"
		"xf0\0xf1\0xf2\0xf3\0xf4\0xf5\0xf6\0xf7\0xf8\0xf9\0xfa\0xfb\0xfc\0xfd\0xfe\0xff\0";
	static const char modfx[] = "m0\0m1\0m2\0m3\0m4\0m5\0m6\0m7\0m8\0m9\0ma\0mb\0mc\0md\0me\0mf";
	static const char fx669[] = "60\0" "61\0" "62\0" "63\0" "64\0" "65\0" "66\0" "67\0"
		"68\0" "69\0" "6a\0" "6b\0" "6c\0" "6d\0" "6e\0" "6f";
	static const char stmfx[] = "t0\0t1\0t2\0t3\0t4\0t5\0t6\0t7\0t8\0t9\0ta\0tb\0tc\0td\0te\0tf";
	/* four bytes each: the key for the effects Oktalyzer has, the number in
	 * hexadecimal for the others */
	static const char oktfx[] =
		"o0\0\0" "o1\0\0" "o2\0\0" "o3\0\0" "o4\0\0" "o5\0\0" "o6\0\0" "o7\0\0" "o8\0\0" "o9\0\0" "oa\0\0" "ob\0\0" "oc\0\0" "od\0\0" "oe\0\0" "of\0\0"
		"og\0\0" "oh\0\0" "oi\0\0" "oj\0\0" "ok\0\0" "ol\0\0" "om\0\0" "on\0\0" "oo\0\0" "op\0\0" "oq\0\0" "or\0\0" "os\0\0" "ot\0\0" "ou\0\0" "ov\0\0"
		"ow\0\0" "ox\0\0" "oy\0\0" "oz\0\0" "o24\0" "o25\0" "o26\0" "o27\0" "o28\0" "o29\0" "o2a\0" "o2b\0" "o2c\0" "o2d\0" "o2e\0" "o2f\0"
		"o30\0" "o31\0" "o32\0" "o33\0" "o34\0" "o35\0" "o36\0" "o37\0" "o38\0" "o39\0" "o3a\0" "o3b\0" "o3c\0" "o3d\0" "o3e\0" "o3f\0"
		"o40\0" "o41\0" "o42\0" "o43\0" "o44\0" "o45\0" "o46\0" "o47\0" "o48\0" "o49\0" "o4a\0" "o4b\0" "o4c\0" "o4d\0" "o4e\0" "o4f\0"
		"o50\0" "o51\0" "o52\0" "o53\0" "o54\0" "o55\0" "o56\0" "o57\0" "o58\0" "o59\0" "o5a\0" "o5b\0" "o5c\0" "o5d\0" "o5e\0" "o5f\0"
		"o60\0" "o61\0" "o62\0" "o63\0" "o64\0" "o65\0" "o66\0" "o67\0" "o68\0" "o69\0" "o6a\0" "o6b\0" "o6c\0" "o6d\0" "o6e\0" "o6f\0"
		"o70\0" "o71\0" "o72\0" "o73\0" "o74\0" "o75\0" "o76\0" "o77\0" "o78\0" "o79\0" "o7a\0" "o7b\0" "o7c\0" "o7d\0" "o7e\0" "o7f\0"
		"o80\0" "o81\0" "o82\0" "o83\0" "o84\0" "o85\0" "o86\0" "o87\0" "o88\0" "o89\0" "o8a\0" "o8b\0" "o8c\0" "o8d\0" "o8e\0" "o8f\0"
		"o90\0" "o91\0" "o92\0" "o93\0" "o94\0" "o95\0" "o96\0" "o97\0" "o98\0" "o99\0" "o9a\0" "o9b\0" "o9c\0" "o9d\0" "o9e\0" "o9f\0"
		"oa0\0" "oa1\0" "oa2\0" "oa3\0" "oa4\0" "oa5\0" "oa6\0" "oa7\0" "oa8\0" "oa9\0" "oaa\0" "oab\0" "oac\0" "oad\0" "oae\0" "oaf\0"
		"ob0\0" "ob1\0" "ob2\0" "ob3\0" "ob4\0" "ob5\0" "ob6\0" "ob7\0" "ob8\0" "ob9\0" "oba\0" "obb\0" "obc\0" "obd\0" "obe\0" "obf\0"
		"oc0\0" "oc1\0" "oc2\0" "oc3\0" "oc4\0" "oc5\0" "oc6\0" "oc7\0" "oc8\0" "oc9\0" "oca\0" "ocb\0" "occ\0" "ocd\0" "oce\0" "ocf\0"
		"od0\0" "od1\0" "od2\0" "od3\0" "od4\0" "od5\0" "od6\0" "od7\0" "od8\0" "od9\0" "oda\0" "odb\0" "odc\0" "odd\0" "ode\0" "odf\0"
		"oe0\0" "oe1\0" "oe2\0" "oe3\0" "oe4\0" "oe5\0" "oe6\0" "oe7\0" "oe8\0" "oe9\0" "oea\0" "oeb\0" "oec\0" "oed\0" "oee\0" "oef\0"
		"of0\0" "of1\0" "of2\0" "of3\0" "of4\0" "of5\0" "of6\0" "of7\0" "of8\0" "of9\0" "ofa\0" "ofb\0" "ofc\0" "ofd\0" "ofe\0" "off";
	static const char ultfx[] = "u0\0u1\0u2\0u3\0u4\0u5\0u6\0u7\0u8\0u9\0ua\0ub\0uc\0ud\0ue\0uf";
	static const char farfx[] = "f0\0f1\0f2\0f3\0f4\0f5\0f6\0f7\0f8\0f9\0fa\0fb\0fc\0fd\0fe\0ff";
	static const char mdlfx[] = "k00\0k01\0k02\0k03\0k04\0k05\0k06\0k07\0k08\0k09\0k0a\0k0b\0k0c\0k0d\0k0e\0k0f\0k10\0k11\0k12\0k13\0k14\0k15";
	/* "p00" to "pff", four bytes each */
	static const char psmfx[] =
		"p00\0p01\0p02\0p03\0p04\0p05\0p06\0p07\0p08\0p09\0p0a\0p0b\0p0c\0p0d\0p0e\0p0f\0"
		"p10\0p11\0p12\0p13\0p14\0p15\0p16\0p17\0p18\0p19\0p1a\0p1b\0p1c\0p1d\0p1e\0p1f\0"
		"p20\0p21\0p22\0p23\0p24\0p25\0p26\0p27\0p28\0p29\0p2a\0p2b\0p2c\0p2d\0p2e\0p2f\0"
		"p30\0p31\0p32\0p33\0p34\0p35\0p36\0p37\0p38\0p39\0p3a\0p3b\0p3c\0p3d\0p3e\0p3f\0"
		"p40\0p41\0p42\0p43\0p44\0p45\0p46\0p47\0p48\0p49\0p4a\0p4b\0p4c\0p4d\0p4e\0p4f\0"
		"p50\0p51\0p52\0p53\0p54\0p55\0p56\0p57\0p58\0p59\0p5a\0p5b\0p5c\0p5d\0p5e\0p5f\0"
		"p60\0p61\0p62\0p63\0p64\0p65\0p66\0p67\0p68\0p69\0p6a\0p6b\0p6c\0p6d\0p6e\0p6f\0"
		"p70\0p71\0p72\0p73\0p74\0p75\0p76\0p77\0p78\0p79\0p7a\0p7b\0p7c\0p7d\0p7e\0p7f\0"
		"p80\0p81\0p82\0p83\0p84\0p85\0p86\0p87\0p88\0p89\0p8a\0p8b\0p8c\0p8d\0p8e\0p8f\0"
		"p90\0p91\0p92\0p93\0p94\0p95\0p96\0p97\0p98\0p99\0p9a\0p9b\0p9c\0p9d\0p9e\0p9f\0"
		"pa0\0pa1\0pa2\0pa3\0pa4\0pa5\0pa6\0pa7\0pa8\0pa9\0paa\0pab\0pac\0pad\0pae\0paf\0"
		"pb0\0pb1\0pb2\0pb3\0pb4\0pb5\0pb6\0pb7\0pb8\0pb9\0pba\0pbb\0pbc\0pbd\0pbe\0pbf\0"
		"pc0\0pc1\0pc2\0pc3\0pc4\0pc5\0pc6\0pc7\0pc8\0pc9\0pca\0pcb\0pcc\0pcd\0pce\0pcf\0"
		"pd0\0pd1\0pd2\0pd3\0pd4\0pd5\0pd6\0pd7\0pd8\0pd9\0pda\0pdb\0pdc\0pdd\0pde\0pdf\0"
		"pe0\0pe1\0pe2\0pe3\0pe4\0pe5\0pe6\0pe7\0pe8\0pe9\0pea\0peb\0pec\0ped\0pee\0pef\0"
		"pf0\0pf1\0pf2\0pf3\0pf4\0pf5\0pf6\0pf7\0pf8\0pf9\0pfa\0pfb\0pfc\0pfd\0pfe\0pff";
	static const char *const s3m[4] = { "sv", "sC", "sV", "sX" };
	static const char *const letters[26] = {
		"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
		"N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
	};

	if (type == TABBY_CMD_NONE)
		return "-";
	if (type >= TABBY_CMD_IT_VOLUME && type <= TABBY_CMD_IT_VIBRATO_DEPTH)
		return itvol[type - TABBY_CMD_IT_VOLUME];
	if (type >= TABBY_CMD_IT_A && type <= TABBY_CMD_IT_Z)
		return letters[type - TABBY_CMD_IT_A];
	if (type == TABBY_CMD_IT_NOTE_SLIDE_UP || type == TABBY_CMD_IT_NOTE_SLIDE_DOWN)
		return type == TABBY_CMD_IT_NOTE_SLIDE_UP ? "(" : ")";
	if (type >= TABBY_CMD_XM_VOLUME && type <= TABBY_CMD_XM_TONE_PORTAMENTO)
		return xmvol[type - TABBY_CMD_XM_VOLUME];
	if (type >= TABBY_CMD_XM_FX && type <= TABBY_CMD_XM_FX + 255)
		return xmfx + 4 * (type - TABBY_CMD_XM_FX);
	if (type >= TABBY_CMD_MOD_FX && type <= TABBY_CMD_MOD_FX + 15)
		return modfx + 3 * (type - TABBY_CMD_MOD_FX);
	if (type >= TABBY_CMD_669_FX && type <= TABBY_CMD_669_FX + 15)
		return fx669 + 3 * (type - TABBY_CMD_669_FX);
	if (type >= TABBY_CMD_STM_FX && type <= TABBY_CMD_STM_FX + 15)
		return stmfx + 3 * (type - TABBY_CMD_STM_FX);
	if (type >= TABBY_CMD_ULT_FX && type <= TABBY_CMD_ULT_FX + 15)
		return ultfx + 3 * (type - TABBY_CMD_ULT_FX);
	if (type >= TABBY_CMD_FAR_FX && type <= TABBY_CMD_FAR_FX + 15)
		return farfx + 3 * (type - TABBY_CMD_FAR_FX);
	if (type == TABBY_CMD_FAR_VOLUME)
		return "fv";
	if (type >= TABBY_CMD_MDL_FX && type <= TABBY_CMD_MDL_FX + 21)
		return mdlfx + 4 * (type - TABBY_CMD_MDL_FX);
	if (type == TABBY_CMD_MDL_VOLUME)
		return "kv";
	if (type >= TABBY_CMD_PSM_FX && type <= TABBY_CMD_PSM_FX + 255)
		return psmfx + 4 * (type - TABBY_CMD_PSM_FX);
	if (type == TABBY_CMD_PSM_VOLUME)
		return "pv";
	if (type >= TABBY_CMD_OKT_FX && type <= TABBY_CMD_OKT_FX + 255)
		return oktfx + 4 * (type - TABBY_CMD_OKT_FX);
	if (type >= TABBY_CMD_S3M_VOLUME && type <= TABBY_CMD_S3M_X)
		return s3m[type - TABBY_CMD_S3M_VOLUME];
	return NULL;
}

/* ------------------------------------------------------------------------ */
/* Defaults */

void tabby_song_sample_defaults(struct tabby_song_sample *s)
{
	memset(s, 0, sizeof(*s));
	s->tuning = TABBY_TUNING_HZ;
	s->c5speed = 8363;
	s->volume = 256;
	s->raw_volume = 64;
	s->global_volume = 64;
	s->name_blank = 1;
}

void tabby_song_envelope_default(struct tabby_song_envelope *e, int which)
{
	memset(e, 0, sizeof(*e));
	e->nodes = 2;
	e->ticks[0] = 0;
	e->ticks[1] = 100;
	e->values[0] = e->values[1] = which == TABBY_ENV_VOLUME ? 64 : 32;
}

void tabby_song_instrument_defaults(struct tabby_song_instrument *ins)
{
	int i;

	memset(ins, 0, sizeof(*ins));
	for (i = 0; i < 120; i++)
		ins->note_map[i] = (uint8_t)i;
	ins->global_volume = 128;
	ins->pan = 128;
	ins->ppc = 60;
	ins->midi_program = -1;
	ins->midi_bank = -1;
	ins->name_blank = 1;
	for (i = 0; i < 3; i++)
		tabby_song_envelope_default(&ins->env[i], i);
	ins->mute = -1;
}

static void put_macro(uint8_t *macros, int slot, const char *text)
{
	size_t n = strlen(text);

	memcpy(macros + 32 * slot, text, n > 32 ? 32 : n);
}

void tabby_song_default_macros(uint8_t *macros)
{
	static const char hex[] = "0123456789abcdef";
	char z[9];
	int i;

	memset(macros, 0, TABBY_SONG_MACROS * 32);
	put_macro(macros, 0, "FF");
	put_macro(macros, 1, "FC");
	put_macro(macros, 3, "9c n v");
	put_macro(macros, 4, "9c n 0");
	put_macro(macros, 8, "Cc p");
	put_macro(macros, 9, "F0F000z");
	memcpy(z, "F0F001", 6);
	z[8] = 0;
	for (i = 0; i < 16; i++) {
		z[6] = hex[(i * 8) >> 4];
		z[7] = hex[(i * 8) & 15];
		put_macro(macros, 25 + i, z);
	}
}

/* ------------------------------------------------------------------------ */
/* Assets */

static void bank_free_edges(tabby_song_bank *b, unsigned which);

static void bank_destroy(tabby_song_bank *b)
{
	struct tabby_song_mem m = b->mem;
	uint32_t i;

	bank_free_edges(b, TABBY_EDGES_IT | TABBY_EDGES_BASS);
	if (b->samples) {
		for (i = 0; i < b->count; i++)
			if (b->samples[i].ownership == TABBY_POINTS_OWN)
				tabby_song_mem_free(&m, (void *)b->samples[i].data, b->data_size[i]);
		tabby_song_mem_free(&m, b->samples, sizeof(*b->samples) * b->cap);
		tabby_song_mem_free(&m, b->data_size, sizeof(*b->data_size) * b->cap);
	}
	m.a.free(m.a.user, b, sizeof(*b));
}

/* Gives back the reference of a sequence or instrument set bound to it */
static void unbind(tabby_song_bank *b)
{
	if (b)
		b->bound--;
	tabby_song_bank_release(b);
}

static void instruments_destroy(tabby_song_instruments *s)
{
	struct tabby_song_mem m = s->mem;
	tabby_song_bank *bank = s->bank;
	uint32_t i;

	if (s->mo3_records)
		tabby_song_mem_free(&m, s->mo3_records, (size_t)TABBY_MO3_INS_BYTES * s->count);
	if (s->ins) {
		for (i = 0; i < s->count; i++) {
			if (s->ins[i])
				tabby_song_mem_free(&m, (void *)s->ins[i]->xm_env, sizeof(*s->ins[i]->xm_env));
			tabby_song_mem_free(&m, s->ins[i], sizeof(*s->ins[i]));
		}
		tabby_song_mem_free(&m, s->ins, sizeof(*s->ins) * s->count);
	}
	m.a.free(m.a.user, s, sizeof(*s));
	unbind(bank);
}

static void sequence_destroy(tabby_song_sequence *q)
{
	struct tabby_song_mem m = q->mem;
	tabby_song_instruments *ins = q->ins;
	tabby_song_bank *bank = q->bank;
	uint32_t i;

	if (q->patterns) {
		for (i = 0; i < q->pattern_slots; i++) {
			struct tabby_song_pattern *p = &q->patterns[i];

			if (p->cells)
				tabby_song_mem_free(&m, p->cells,
					sizeof(*p->cells) * (size_t)p->rows * p->width);
		}
		tabby_song_mem_free(&m, q->patterns, sizeof(*q->patterns) * q->pattern_slots);
	}
	if (q->tracks.block)
		tabby_song_mem_free(&m, q->tracks.block, q->tracks.block_bytes);
	tabby_song_mem_free(&m, q->message, q->message_size);
	tabby_song_mem_free(&m, q->history, sizeof(*q->history) * q->history_count);
	tabby_song_mem_free(&m, q->omitted, sizeof(*q->omitted) * q->omitted_cap);
	m.a.free(m.a.user, q, sizeof(*q));
	if (ins)
		ins->bound--;
	tabby_song_instruments_release(ins);
	unbind(bank);
}

void tabby_song_bank_retain(tabby_song_bank *b)
{
	if (b)
		b->refs++;
}

void tabby_song_bank_release(tabby_song_bank *b)
{
	if (b && --b->refs == 0)
		bank_destroy(b);
}

void tabby_song_instruments_retain(tabby_song_instruments *s)
{
	if (s)
		s->refs++;
}

void tabby_song_instruments_release(tabby_song_instruments *s)
{
	if (s && --s->refs == 0)
		instruments_destroy(s);
}

void tabby_song_sequence_retain(tabby_song_sequence *q)
{
	if (q)
		q->refs++;
}

void tabby_song_sequence_release(tabby_song_sequence *q)
{
	if (q && --q->refs == 0)
		sequence_destroy(q);
}

void tabby_song_release(struct tabby_song *song)
{
	if (!song)
		return;
	tabby_song_sequence_release(song->sequence);
	tabby_song_instruments_release(song->instruments);
	tabby_song_bank_release(song->bank);
	memset(song, 0, sizeof(*song));
}

void tabby_song_instruments_bind(tabby_song_instruments *s, tabby_song_bank *bank)
{
	tabby_song_bank *old;

	if (!s)
		return;
	old = s->bank;
	tabby_song_bank_retain(bank);
	s->bank = bank;
	if (bank)
		bank->bound++;
	unbind(old);
}

void tabby_song_sequence_bind(tabby_song_sequence *q, tabby_song_instruments *ins,
	tabby_song_bank *bank)
{
	tabby_song_instruments *oldi;
	tabby_song_bank *oldb;

	if (!q)
		return;
	oldi = q->ins;
	oldb = q->bank;
	tabby_song_instruments_retain(ins);
	tabby_song_bank_retain(bank);
	q->ins = ins;
	q->bank = bank;
	if (bank)
		bank->bound++;
	if (ins)
		ins->bound++;
	if (oldi)
		oldi->bound--;
	tabby_song_instruments_release(oldi);
	unbind(oldb);
}

tabby_song_bank *tabby_song_instruments_bank(const tabby_song_instruments *s)
{
	return s ? s->bank : NULL;
}

tabby_song_instruments *tabby_song_sequence_instruments(const tabby_song_sequence *q)
{
	return q ? q->ins : NULL;
}

tabby_song_bank *tabby_song_sequence_bank(const tabby_song_sequence *q)
{
	return q ? q->bank : NULL;
}

size_t tabby_song_bank_bytes(const tabby_song_bank *b)
{
	return b ? b->mem.bytes : 0;
}

size_t tabby_song_instruments_bytes(const tabby_song_instruments *s)
{
	return s ? s->mem.bytes : 0;
}

size_t tabby_song_sequence_bytes(const tabby_song_sequence *q)
{
	return q ? q->mem.bytes : 0;
}

/* ------------------------------------------------------------------------ */
/* Who uses an asset (SPEC-edit 2.3) */

void tabby_song_link_add(struct tabby_song_link **list, struct tabby_song_link *l, struct tabby_song_user *u)
{
	l->user = u;
	l->list = list;
	l->next = *list;
	*list = l;
}

void tabby_song_link_remove(struct tabby_song_link *l)
{
	struct tabby_song_link **at;

	if (!l->list)
		return;
	for (at = l->list; *at != l; at = &(*at)->next)
		;
	*at = l->next;
	l->list = NULL;
}

int tabby_song_edit_open(const tabby_song_sequence *q)
{
	return q->edit || (q->ins && q->ins->edit) || (q->bank && q->bank->edit);
}

/* ------------------------------------------------------------------------ */
/* Accessors */

const struct tabby_song_profile *tabby_song_sequence_profile(const tabby_song_sequence *q)
{
	return q ? &q->profile : NULL;
}

int tabby_song_bank_format(const tabby_song_bank *b, int *codepage)
{
	if (!b)
		return TABBY_SONG_FORMAT_NONE;
	if (codepage)
		*codepage = b->codepage;
	return b->format;
}

int tabby_song_instruments_format(const tabby_song_instruments *s, int *codepage)
{
	if (!s)
		return TABBY_SONG_FORMAT_NONE;
	if (codepage)
		*codepage = s->codepage;
	return s->format;
}

uint64_t tabby_song_sequence_identity(const tabby_song_sequence *q)
{
	return q ? q->settings.identity : 0;
}

const struct tabby_song_settings *tabby_song_sequence_settings(const tabby_song_sequence *q)
{
	return q ? &q->settings : NULL;
}

const char *tabby_song_sequence_message(const tabby_song_sequence *q, size_t *length)
{
	if (length)
		*length = q && q->message ? q->message_len : 0;
	return q && q->message ? q->message : "";
}

const uint8_t *tabby_song_sequence_facts(const tabby_song_sequence *q, size_t *length)
{
	if (length)
		*length = q ? q->facts_len : 0;
	return q && q->facts_len ? q->facts : NULL;
}

const struct tabby_song_history_entry *tabby_song_sequence_history(const tabby_song_sequence *q,
	uint32_t *count)
{
	if (count)
		*count = q ? q->history_count : 0;
	return q ? q->history : NULL;
}

const struct tabby_song_channel *tabby_song_sequence_channel(const tabby_song_sequence *q, int channel)
{
	if (!q || channel < 0 || channel >= TABBY_SONG_CHANNELS)
		return NULL;
	return &q->channels[channel];
}

const uint8_t *tabby_song_sequence_orders(const tabby_song_sequence *q, uint32_t *length)
{
	if (length)
		*length = q ? q->order_length : 0;
	return q ? q->orders : NULL;
}

int tabby_song_orders_form(const tabby_song_sequence *q)
{
	return q ? q->orders_form : TABBY_FORM_SOURCE;
}

int tabby_song_pattern_form(const tabby_song_sequence *q, uint32_t pattern)
{
	return q && pattern < q->pattern_slots ? q->patterns[pattern].form : TABBY_FORM_SOURCE;
}

uint32_t tabby_song_sequence_pattern_slots(const tabby_song_sequence *q)
{
	return q ? q->pattern_slots : 0;
}

int32_t tabby_song_pattern_rows(const tabby_song_sequence *q, uint32_t pattern)
{
	if (!q || pattern >= q->pattern_slots)
		return -1;
	return q->patterns[pattern].rows;
}

void tabby_song_cell_get(const tabby_song_sequence *q, uint32_t pattern, uint32_t row,
	uint32_t channel, struct tabby_song_cell *out)
{
	const struct tabby_song_pattern *p;

	memset(out, 0, sizeof(*out));
	if (!q || pattern >= q->pattern_slots)
		return;
	p = &q->patterns[pattern];
	if (p->rows < 0 || row >= (uint32_t)p->rows)
		return;
	if (q->tracks.block && !p->edited) {
		tabby_mo3_cell(q, pattern, row, channel, out);
		return;
	}
	if (channel >= p->width || !p->cells)
		return;
	*out = p->cells[(size_t)row * p->width + channel];
}

const uint8_t *tabby_song_instruments_mo3_record(const tabby_song_instruments *s, uint32_t n)
{
	if (!s || !s->mo3_records || n < 1 || n > s->count)
		return NULL;
	return s->mo3_records + (size_t)TABBY_SONG_MO3_INSTRUMENT_RECORD * (n - 1);
}

const char *tabby_mo3_instrument_name(const tabby_song_instruments *s, uint32_t n, int file)
{
	if (!s || !s->mo3_records || n < 1 || n > s->count)
		return NULL;
	return (const char *)s->mo3_records + (size_t)TABBY_SONG_MO3_INSTRUMENT_RECORD * s->count
		+ (size_t)2 * TABBY_SONG_TEXT_MAX * (n - 1) + (file ? TABBY_SONG_TEXT_MAX : 0);
}

int tabby_song_cell_empty(const struct tabby_song_cell *c)
{
	int i;

	if (c->note != TABBY_NOTE_NONE || c->instrument != 0)
		return 0;
	for (i = 0; i < 4; i++)
		if (c->type[i] != TABBY_CMD_NONE || c->param[i] != 0)
			return 0;
	return 1;
}

const uint8_t *tabby_song_sequence_macros(const tabby_song_sequence *q)
{
	return q ? q->macros : NULL;
}

uint32_t tabby_song_bank_count(const tabby_song_bank *b)
{
	return b ? b->count : 0;
}

const struct tabby_song_sample *tabby_song_bank_sample(const tabby_song_bank *b, uint32_t n)
{
	if (!b || n < 1 || n > b->count)
		return NULL;
	return &b->samples[n - 1];
}

int tabby_song_bank_ownership(const tabby_song_bank *b, uint32_t n)
{
	const struct tabby_song_sample *s = b ? tabby_song_bank_sample(b, n) : NULL;

	return s ? s->ownership : TABBY_POINTS_OWN;
}

uint32_t tabby_song_instruments_count(const tabby_song_instruments *s)
{
	return s ? s->count : 0;
}

const struct tabby_song_instrument *tabby_song_instruments_get(const tabby_song_instruments *s,
	uint32_t n)
{
	if (!s || n < 1 || n > s->count)
		return NULL;
	return s->ins[n - 1];
}

/* ------------------------------------------------------------------------ */
/* Counting rules */

/* The first 25 characters of a UTF-8 name are all spaces, or there are none */
int tabby_song_sample_is_empty(const struct tabby_song_sample *s)
{
	return s->data == NULL && s->name_blank && s->filename[0] == 0
		&& s->c5speed == 8363 && s->volume == 256
		&& s->global_volume == 64 && s->pan == 0
		&& !(s->flags & (TABBY_SAMPLE_LOOP | TABBY_SAMPLE_SUSTAIN | TABBY_SAMPLE_PAN))
		&& s->length == 0 && s->loop_start == 0 && s->loop_end == 0
		&& s->sustain_start == 0 && s->sustain_end == 0
		&& s->vib_type == TABBY_VIB_SINE && s->vib_rate == 0 && s->vib_depth == 0
		&& s->vib_speed == 0;
}

/* 2 nodes at ticks 0 and 100, values 64 (volume) or 32, loop and sustain
 * points 0; nodes past the second don't count */
static int envelope_is_default(const struct tabby_song_envelope *e, int which)
{
	const uint8_t v = which == TABBY_ENV_VOLUME ? 64 : 32;

	return e->nodes == 2 && e->ticks[0] == 0 && e->ticks[1] == 100 && e->values[0] == v
		&& e->values[1] == v && e->loop_start == 0 && e->loop_end == 0 && e->sustain_start == 0
		&& e->sustain_end == 0;
}

int tabby_song_instrument_is_empty(const struct tabby_song_instrument *ins)
{
	int i;

	if (!ins)
		return 1;
	for (i = 0; i < 119; i++)
		if (ins->note_map[i] != i || ins->sample_map[i] != 0)
			return 0;
	for (i = 0; i < 3; i++)
		if (!envelope_is_default(&ins->env[i], i))
			return 0;
	return ins->name_blank && ins->filename[0] == 0 && ins->flags == 0
		&& ins->nna == 0 && ins->dct == 0 && ins->dca == 0 && ins->global_volume == 128
		&& ins->fadeout == 0 && ins->vol_swing == 0 && ins->pan_swing == 0 && ins->pan == 128
		&& ins->ppc == 60 && ins->pps == 0 && ins->cutoff == 0 && ins->resonance == 0
		&& ins->midi_channel_mask == 0 && ins->midi_program == -1 && ins->midi_bank == -1;
}

int tabby_song_pattern_is_empty(const tabby_song_sequence *q, uint32_t p)
{
	const struct tabby_song_pattern *pat;
	size_t i, n;

	if (p >= q->pattern_slots)
		return 1;
	pat = &q->patterns[p];
	if (pat->rows < 0)
		return 1;
	if (pat->rows != 64)
		return 0;
	n = (size_t)pat->rows * pat->width;
	for (i = 0; i < n; i++)
		if (!tabby_song_cell_empty(&pat->cells[i]))
			return 0;
	return 1;
}

uint32_t tabby_song_pattern_count_rule(const tabby_song_sequence *q)
{
	uint32_t p;

	for (p = 239; p >= 1; p--)
		if (!tabby_song_pattern_is_empty(q, p))
			return p + 1;
	return 1;
}

uint32_t tabby_song_sample_count_rule(const tabby_song_bank *b)
{
	uint32_t n;

	if (!b)
		return 0;
	for (n = b->count; n >= 1; n--)
		if (!tabby_song_sample_is_empty(&b->samples[n - 1]))
			return n;
	return 0;
}

uint32_t tabby_song_instrument_count_rule(const tabby_song_instruments *s)
{
	uint32_t n;

	if (!s)
		return 0;
	for (n = s->count; n >= 1; n--)
		if (!tabby_song_instrument_is_empty(s->ins[n - 1]))
			return n;
	return 0;
}

int tabby_song_counts(const tabby_song_sequence *q, struct tabby_song_counts *out)
{
	uint32_t p, i;
	int last = -1;

	if (!q || !out)
		return TABBY_SONG_ERR_ARGUMENT;
	memset(out, 0, sizeof(*out));
	if (q->profile.format != TABBY_SONG_FORMAT_IT) {
		/* the IT-rules form, after the restart rewrite (SPEC-song 15). The
		 * scratch copy goes through the sequence's allocator and is gone
		 * again before this returns. */
		struct tabby_song_mem mem = q->mem;
		struct tabby_itr_song itr;

		if (tabby_itr_derive(q, &mem, &itr) != TABBY_SONG_OK)
			return TABBY_SONG_ERR_NOMEM;
		tabby_itr_counts(&itr, out);
		tabby_itr_free(&itr);
		goto assets;
	}
	for (i = 0; i < 256; i++)
		if (q->orders[i] != 255)
			last = (int)i;
	out->orders = (uint32_t)(last + 1);
	out->patterns = tabby_song_pattern_count_rule(q);
	for (p = 0; p < q->pattern_slots; p++) {
		const struct tabby_song_pattern *pat = &q->patterns[p];
		size_t r;

		if (pat->rows <= 0 || !pat->cells)
			continue;
		for (r = 0; r < (size_t)pat->rows; r++) {
			uint32_t c;

			for (c = 0; c < pat->width; c++) {
				const struct tabby_song_cell *cell = &pat->cells[r * pat->width + c];

				if (cell->note != TABBY_NOTE_NONE || cell->instrument != 0
				    || cell->type[0] != TABBY_CMD_NONE || cell->type[1] != TABBY_CMD_NONE) {
					if (c + 1 > out->channels)
						out->channels = c + 1;
				}
			}
		}
	}
assets:
	out->samples = tabby_song_sample_count_rule(q->bank);
	out->instruments = tabby_song_instrument_count_rule(q->ins);
	if (q->bank)
		for (i = 0; i < q->bank->count; i++)
			if (q->bank->samples[i].flags & TABBY_SAMPLE_ADLIB)
				out->adlib = 1;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Edge record management */

static void bank_free_edges(tabby_song_bank *b, unsigned which)
{
	uint32_t i;

	if ((which & TABBY_EDGES_IT) && b->edge_it) {
		for (i = 0; i < b->count; i++)
			tabby_song_mem_free(&b->mem, b->edge_it[i].before, b->edge_it[i].bytes);
		tabby_song_mem_free(&b->mem, b->edge_it, sizeof(*b->edge_it) * (b->count ? b->count : 1));
		b->edge_it = NULL;
		b->edges &= ~TABBY_EDGES_IT;
	}
	if ((which & TABBY_EDGES_BASS) && b->edge_bass) {
		for (i = 0; i < b->count; i++)
			tabby_song_mem_free(&b->mem, b->edge_bass[i].ov,
				sizeof(*b->edge_bass[i].ov) * b->edge_bass[i].room);
		tabby_song_mem_free(&b->mem, b->edge_bass, sizeof(*b->edge_bass) * (b->count ? b->count : 1));
		b->edge_bass = NULL;
		b->edges &= ~TABBY_EDGES_BASS;
	}
}

void tabby_song_bank_drop_edges(tabby_song_bank *b)
{
	bank_free_edges(b, TABBY_EDGES_IT | TABBY_EDGES_BASS);
}

static unsigned ruleset_edges(int ruleset)
{
	return ruleset == TABBY_SONG_RULES_IT ? TABBY_EDGES_IT : TABBY_EDGES_BASS;
}

int tabby_song_ruleset_built(int ruleset)
{
	switch (ruleset) {
	case TABBY_SONG_RULES_IT: return TABBY_HAS_RULESET(TABBY_RS_IT);
	case TABBY_SONG_RULES_BASS20: return TABBY_HAS_RULESET(TABBY_RS_BASS20);
	case TABBY_SONG_RULES_BASS18: return TABBY_HAS_RULESET(TABBY_RS_BASS18);
	}
	return 0;
}

int tabby_song_bank_prepare(tabby_song_bank *b, int ruleset)
{
	unsigned which;

	if (!b || ruleset < TABBY_SONG_RULES_IT || ruleset > TABBY_SONG_RULES_BASS18)
		return TABBY_SONG_ERR_ARGUMENT;
	if (!tabby_song_ruleset_built(ruleset))
		return TABBY_SONG_ERR_RULESET;
	which = ruleset_edges(ruleset);
	if (b->edges & which)
		return TABBY_SONG_OK;
	if (tabby_song_edges_make(b, which) != 0) {
		bank_free_edges(b, which);
		return TABBY_SONG_ERR_NOMEM;
	}
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Import helpers */

void *tabby_import_alloc(struct tabby_import *imp, struct tabby_song_mem *m, size_t size)
{
	void *p = tabby_song_mem_zalloc(m, size);

	if (!p)
		imp->nomem = 1;
	return p;
}

void *tabby_import_try_alloc(struct tabby_song_mem *m, size_t size)
{
	return tabby_song_mem_zalloc(m, size);
}

int tabby_import_reserve_omissions(struct tabby_import *imp, uint32_t n)
{
	tabby_song_sequence *q = imp->q;

	if (!imp->partial || n == 0)
		return 0;
	q->omitted = (struct tabby_song_omission *)tabby_import_alloc(imp, &q->mem,
		sizeof(*q->omitted) * n);
	if (!q->omitted)
		return -1;
	q->omitted_cap = n;
	return 0;
}

int tabby_import_omit(struct tabby_import *imp, int kind, uint32_t index, size_t bytes)
{
	tabby_song_sequence *q = imp->q;
	struct tabby_song_omission *o;

	if (!imp->partial || q->omitted_count >= q->omitted_cap) {
		imp->nomem = 1;
		return -1;
	}
	o = &q->omitted[q->omitted_count++];
	o->kind = kind;
	o->index = index;
	o->bytes = bytes;
	return 0;
}

int tabby_import_samples(struct tabby_import *imp, uint32_t count)
{
	tabby_song_bank *b = imp->bank;
	uint32_t i;

	if (count == 0)
		return 0;
	b->samples = (struct tabby_song_sample *)tabby_import_alloc(imp, &b->mem,
		sizeof(*b->samples) * count);
	if (!b->samples)
		return -1;
	b->data_size = (size_t *)tabby_import_alloc(imp, &b->mem, sizeof(*b->data_size) * count);
	if (!b->data_size) {
		tabby_song_mem_free(&b->mem, b->samples, sizeof(*b->samples) * count);
		b->samples = NULL;
		return -1;
	}
	b->count = b->cap = count;
	for (i = 0; i < count; i++)
		tabby_song_sample_defaults(&b->samples[i]);
	return 0;
}

int tabby_import_instrument_slots(struct tabby_import *imp, uint32_t count)
{
	tabby_song_instruments *s = imp->ins;

	if (count == 0)
		return 0;
	s->ins = (struct tabby_song_instrument **)tabby_import_alloc(imp, &s->mem,
		sizeof(*s->ins) * count);
	if (!s->ins)
		return -1;
	s->count = count;
	return 0;
}

struct tabby_song_instrument *tabby_import_instrument(struct tabby_import *imp, uint32_t n)
{
	tabby_song_instruments *s = imp->ins;
	struct tabby_song_instrument *ins;

	if (n < 1 || n > s->count)
		return NULL;
	if (s->ins[n - 1])
		return s->ins[n - 1];
	ins = (struct tabby_song_instrument *)tabby_import_try_alloc(&s->mem, sizeof(*ins));
	if (!ins) {
		tabby_import_omit(imp, TABBY_SONG_OMIT_INSTRUMENT, n, sizeof(*ins));
		return NULL;
	}
	tabby_song_instrument_defaults(ins);
	s->ins[n - 1] = ins;
	return ins;
}

uint16_t tabby_import_raw_note(int b)
{
	return b <= 120 ? (uint16_t)b : b == 254 ? TABBY_NOTE_CUT : b == 255 ? TABBY_NOTE_OFF : TABBY_NOTE_FADE;
}

int tabby_import_pattern_slots(struct tabby_import *imp, uint32_t slots)
{
	tabby_song_sequence *q = imp->q;
	uint32_t i;

	q->patterns = (struct tabby_song_pattern *)tabby_import_alloc(imp, &q->mem,
		sizeof(*q->patterns) * (slots ? slots : 1));
	if (!q->patterns)
		return -1;
	q->pattern_slots = slots;
	for (i = 0; i < slots; i++)
		q->patterns[i].rows = -1;
	return 0;
}

struct tabby_song_cell *tabby_import_pattern(struct tabby_import *imp, uint32_t p, uint32_t rows,
	uint32_t width)
{
	tabby_song_sequence *q = imp->q;
	struct tabby_song_pattern *pat = &q->patterns[p];

	pat->rows = (int32_t)rows;
	pat->width = 0;
	pat->cells = NULL;
	if (rows == 0 || width == 0)
		return NULL;
	pat->cells = (struct tabby_song_cell *)tabby_import_try_alloc(&q->mem,
		sizeof(*pat->cells) * (size_t)rows * width);
	if (pat->cells)
		pat->width = width;
	else
		tabby_import_omit(imp, TABBY_SONG_OMIT_PATTERN, p, sizeof(*pat->cells) * (size_t)rows * width);
	return pat->cells;
}

int tabby_import_message(struct tabby_import *imp, const uint8_t *src, size_t n, int codepage)
{
	tabby_song_sequence *q = imp->q;
	size_t size = 3 * n + 1;

	q->message = (char *)tabby_import_try_alloc(&q->mem, size);
	if (!q->message)
		return tabby_import_omit(imp, TABBY_SONG_OMIT_MESSAGE, 0, size);
	q->message_size = size;
	q->message_len = tabby_song_to_utf8(src, n, codepage, 1, q->message, size);
	return 0;
}

void tabby_import_alternate_pans(tabby_song_sequence *q, int count)
{
	int i;

	for (i = 0; i < TABBY_SONG_CHANNELS; i++) {
		q->channels[i].pan = i >= count ? 128 : i & 1 ? 256 : 0;
		q->channels[i].flags = i >= count ? TABBY_CHANNEL_MUTED : 0;
	}
}

int tabby_import_message_lines(struct tabby_import *imp, uint32_t n, uint32_t width)
{
	uint8_t text[8000];
	size_t len = 0;

	while (n > 0) {
		uint8_t field[132];
		const uint32_t part = n < width ? n : width;

		if (len + part + 1 >= sizeof(text))
			break;
		tabby_rd_read(&imp->rd, field, part);
		n -= part;
		len += tabby_song_message_line(field, part, text + len);
	}
	tabby_rd_skip(&imp->rd, n);
	return len ? tabby_import_message(imp, text, len, TABBY_SONG_CP437) : 0;
}

void tabby_import_repeat_raw(tabby_song_sequence *q)
{
	struct tabby_song_settings *st = &q->settings;

	st->raw_speed = st->speed;
	st->raw_tempo = st->tempo;
	st->raw_global_volume = st->global_volume;
	st->raw_mixing_volume = st->mixing_volume;
}

/* ------------------------------------------------------------------------ */
/* The import call */

void tabby_song_options_default(struct tabby_song_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->ruleset = TABBY_SONG_RULES_DEFAULT;
}

static void *assets_alloc(const struct tabby_song_allocator *a, size_t size)
{
	void *p = a->alloc(a->user, size);

	if (p)
		memset(p, 0, size);
	return p;
}

/* Fresh, empty assets for one importer's try */
static int assets_create(struct tabby_import *imp, const struct tabby_song_allocator *a, const struct tabby_song_options *o)
{
	imp->q = (tabby_song_sequence *)assets_alloc(a, sizeof(*imp->q));
	imp->ins = (tabby_song_instruments *)assets_alloc(a, sizeof(*imp->ins));
	imp->bank = (tabby_song_bank *)assets_alloc(a, sizeof(*imp->bank));
	if (imp->bank) {
		imp->bank->borrow_changed = o->borrow_changed;
		imp->bank->borrow_user = o->borrow_user;
	}
	if (imp->q) {
		tabby_song_sequence *q = imp->q;
		int i;

		q->refs = 1;
		q->mem.a = *a;
		q->mem.bytes = sizeof(*q);
		q->settings.speed = 6;
		q->settings.tempo = 125;
		q->settings.global_volume = 128;
		q->settings.mixing_volume = 48;
		q->settings.pan_separation = 128;
		q->settings.highlight_minor = 4;
		q->settings.highlight_major = 16;
		q->settings.compat = TABBY_COMPAT_ALL;
		for (i = 0; i < TABBY_SONG_CHANNELS; i++) {
			q->channels[i].pan = 128;
			q->channels[i].volume = 64;
			q->channels[i].raw_volume = 64;
		}
		memset(q->orders, 255, sizeof(q->orders));
		tabby_song_default_macros(q->macros);
	}
	if (imp->ins) {
		imp->ins->refs = 1;
		imp->ins->mem.a = *a;
		imp->ins->mem.bytes = sizeof(*imp->ins);
	}
	if (imp->bank) {
		imp->bank->refs = 1;
		imp->bank->mem.a = *a;
		imp->bank->mem.bytes = sizeof(*imp->bank);
	}
	return imp->q && imp->ins && imp->bank ? 0 : -1;
}

static void assets_destroy(struct tabby_import *imp)
{
	if (imp->q)
		sequence_destroy(imp->q);
	if (imp->ins)
		instruments_destroy(imp->ins);
	if (imp->bank)
		bank_destroy(imp->bank);
	imp->q = NULL;
	imp->ins = NULL;
	imp->bank = NULL;
}

typedef int (*importer_fn)(struct tabby_import *imp);
typedef int (*probe_fn)(const void *data, size_t size);

struct importer {
	unsigned long fmt;
	int format;
	int untagged;    /* the 15-sample MOD importer, tried only on request */
	int it_only;     /* only the IT rules play it: read as they do, whatever was asked */
	probe_fn probe;
	importer_fn fn;
};

/* Detection order (SPEC-song 5.2). Importers this build doesn't have yet are
 * left out, which is what an excluded format does anyway. */
static const struct importer importers[] = {
	{ TABBY_FMT_669, TABBY_SONG_FORMAT_669, 0, 1, tabby_probe_669, tabby_import_669 },
	{ TABBY_FMT_MOD, TABBY_SONG_FORMAT_MOD, 0, 0, tabby_probe_mod, tabby_import_mod },
	{ TABBY_FMT_S3M, TABBY_SONG_FORMAT_S3M, 0, 0, tabby_probe_s3m, tabby_import_s3m },
	{ TABBY_FMT_FAR, TABBY_SONG_FORMAT_FAR, 0, 1, tabby_probe_far, tabby_import_far },
	{ TABBY_FMT_XM, TABBY_SONG_FORMAT_XM, 0, 0, tabby_probe_xm, tabby_import_xm },
	{ TABBY_FMT_IT, TABBY_SONG_FORMAT_IT, 0, 0, tabby_probe_it, tabby_import_it },
	{ TABBY_FMT_MTM, TABBY_SONG_FORMAT_MTM, 0, 0, tabby_probe_mtm, tabby_import_mtm },
	{ TABBY_FMT_MO3, TABBY_SONG_FORMAT_MO3, 0, 0, tabby_probe_mo3, tabby_import_mo3 },
	{ TABBY_FMT_MDL, TABBY_SONG_FORMAT_MDL, 0, 1, tabby_probe_mdl, tabby_import_mdl },
	{ TABBY_FMT_OKT, TABBY_SONG_FORMAT_OKT, 0, 1, tabby_probe_okt, tabby_import_okt },
	{ TABBY_FMT_PSM, TABBY_SONG_FORMAT_PSM, 0, 1, tabby_probe_psm, tabby_import_psm },
	{ TABBY_FMT_PSM, TABBY_SONG_FORMAT_PSM16, 0, 1, tabby_probe_psm16, tabby_import_psm16 },
	{ TABBY_FMT_ULT, TABBY_SONG_FORMAT_ULT, 0, 1, tabby_probe_ult, tabby_import_ult },
	{ TABBY_FMT_STM, TABBY_SONG_FORMAT_STM, 0, 1, tabby_probe_stm, tabby_import_stm },
	{ TABBY_FMT_MOD, TABBY_SONG_FORMAT_MOD, 1, 0, tabby_probe_mod15, tabby_import_mod15 },
};

/* The song identity (SPEC-song 7.1): four 32-bit lanes over the file's
 * 16-byte blocks, the leftover bytes into lane 0, then a 64-bit fold over the
 * file size and the lanes. Never 0. */
static uint64_t file_identity(const void *data, size_t size)
{
	const uint8_t *d = (const uint8_t *)data;
	uint32_t lane[4] = { 0x811C9DC5u, 0x2545F491u, 0x9E3779B9u, 0x85EBCA6Bu };
	uint64_t h = 0xCBF29CE484222325ull;
	size_t i = 0;
	int k;

	for (; size - i >= 16; i += 16)
		for (k = 0; k < 4; k++) {
			const uint8_t *w = d + i + 4 * k;

			lane[k] = (lane[k] ^ ((uint32_t)w[0] | (uint32_t)w[1] << 8 | (uint32_t)w[2] << 16
				| (uint32_t)w[3] << 24)) * 0x01000193u;
		}
	for (; i < size; i++)
		lane[0] = (lane[0] ^ d[i]) * 0x01000193u;
	h = (h ^ (uint64_t)size) * 0x100000001B3ull;
	for (k = 0; k < 4; k++)
		h = (h ^ lane[k]) * 0x100000001B3ull;
	return h ? h : 1;
}

/* The channels no stored pattern has a cell on */
static uint64_t empty_channels(const tabby_song_sequence *q)
{
	uint64_t full = 0;
	uint32_t p, r, c;

	for (p = 0; p < q->pattern_slots; p++) {
		const struct tabby_song_pattern *pat = &q->patterns[p];

		for (r = 0; pat->cells && (int32_t)r < pat->rows; r++)
			for (c = 0; c < pat->width; c++)
				if (!tabby_song_cell_empty(&pat->cells[(size_t)r * pat->width + c]))
					full |= (uint64_t)1 << c;
	}
	return ~full;
}

int tabby_song_import(const void *data, size_t size, const struct tabby_song_options *opt,
	struct tabby_song *out)
{
	struct tabby_song_options o;
	const struct tabby_song_allocator *a;
	unsigned long formats;
	size_t i;

	if (!out)
		return TABBY_SONG_ERR_ARGUMENT;
	memset(out, 0, sizeof(*out));
	if (!data && size)
		return TABBY_SONG_ERR_ARGUMENT;
	tabby_song_options_default(&o);
	if (opt) {
		size_t n = opt->size < sizeof(o) ? opt->size : sizeof(o);

		if (n < sizeof(size_t))
			return TABBY_SONG_ERR_ARGUMENT;
		memcpy(&o, opt, n);
		o.size = sizeof(o);
	}
	if (o.ruleset < TABBY_SONG_RULES_DEFAULT || o.ruleset > TABBY_SONG_RULES_BASS18)
		return TABBY_SONG_ERR_ARGUMENT;
	if (o.out_of_memory != TABBY_SONG_OOM_FAIL && o.out_of_memory != TABBY_SONG_OOM_PARTIAL)
		return TABBY_SONG_ERR_ARGUMENT;
	if (o.ruleset != TABBY_SONG_RULES_DEFAULT && !tabby_song_ruleset_built(o.ruleset))
		return TABBY_SONG_ERR_RULESET;
	a = o.allocator ? o.allocator : tabby_song_libc_allocator();
	if (!a->alloc || !a->free)
		return TABBY_SONG_ERR_ARGUMENT;
	formats = o.formats ? o.formats : TABBY_FMT_ALL;
	formats &= TABBY_FORMATS;

	for (i = 0; i < sizeof(importers) / sizeof(importers[0]); i++) {
		const struct importer *im = &importers[i];
		struct tabby_import imp;
		int r, ruleset;

		if (!(formats & im->fmt) || (im->untagged && !o.untagged_mod) || !im->probe(data, size))
			continue;
		ruleset = o.ruleset;
		if (ruleset == TABBY_SONG_RULES_DEFAULT)
			ruleset = im->format == TABBY_SONG_FORMAT_MO3 ? TABBY_SONG_RULES_BASS20
				: TABBY_SONG_RULES_IT;
		if (im->it_only)
			ruleset = TABBY_SONG_RULES_IT;

		memset(&imp, 0, sizeof(imp));
		tabby_rd_init(&imp.rd, data, size);
		imp.ruleset = ruleset;
		imp.structure_only = o.structure_only != 0;
		imp.partial = o.out_of_memory == TABBY_SONG_OOM_PARTIAL;
		imp.borrow = o.borrow;
		imp.borrow_user = o.borrow_user;
		imp.scratch.a = *a;
		if (assets_create(&imp, a, &o) != 0) {
			assets_destroy(&imp);
			return TABBY_SONG_ERR_NOMEM;
		}
		imp.q->profile.format = im->format;
		imp.q->profile.ruleset = ruleset;
		imp.bank->format = imp.ins->format = im->format;
		imp.bank->structure_only = imp.structure_only;

		r = im->fn(&imp);
		if (imp.nomem)
			r = TABBY_IMPORT_NOMEM;
		/* an importer can find that BASS wouldn't load the file, and read it
		 * as the IT rules do */
		ruleset = imp.q->profile.ruleset = imp.ruleset;
		if (r == TABBY_IMPORT_OK && !tabby_song_ruleset_built(ruleset)) {
			assets_destroy(&imp);
			return TABBY_SONG_ERR_RULESET;
		}
		if (r != TABBY_IMPORT_OK) {
			assets_destroy(&imp);
			if (r == TABBY_IMPORT_NOT_MINE)
				continue;
			return r == TABBY_IMPORT_FORMAT ? TABBY_SONG_ERR_FORMAT : TABBY_SONG_ERR_NOMEM;
		}

		imp.bank->codepage = imp.ins->codepage = imp.q->profile.codepage;
		imp.q->file_length = size;
		imp.q->settings.identity = file_identity(data, size);
		if (im->format == TABBY_SONG_FORMAT_S3M || im->format == TABBY_SONG_FORMAT_MTM)
			imp.q->empty_channels = empty_channels(imp.q);
		/* SPEC-song 8.1: every record 1..N carries the importing format,
		 * whether its header was read or not */
		{
			uint32_t k;

			for (k = 0; k < imp.bank->count; k++)
				if (imp.bank->samples[k].origin == TABBY_SONG_FORMAT_NONE)
					imp.bank->samples[k].origin = im->format;
		}
		if (tabby_song_edges_make(imp.bank, ruleset_edges(ruleset)) != 0) {
			assets_destroy(&imp);
			return TABBY_SONG_ERR_NOMEM;
		}
		tabby_song_instruments_bind(imp.ins, imp.bank);
		tabby_song_sequence_bind(imp.q, imp.ins, imp.bank);
		out->sequence = imp.q;
		out->instruments = imp.ins;
		out->bank = imp.bank;
		out->omitted = imp.q->omitted;
		out->omitted_count = imp.q->omitted_count;
		return TABBY_SONG_OK;
	}
	return TABBY_SONG_ERR_UNSUPPORTED;
}

int tabby_song_create_empty(const struct tabby_song_options *opt, struct tabby_song *out)
{
	const struct tabby_song_allocator *a = opt && opt->allocator ? opt->allocator : tabby_song_libc_allocator();
	int ruleset = opt ? opt->ruleset : TABBY_SONG_RULES_DEFAULT;
	struct tabby_song_settings *st;
	struct tabby_song_options o;
	struct tabby_import imp;
	int i;

	if (!out)
		return TABBY_SONG_ERR_ARGUMENT;
	memset(out, 0, sizeof(*out));
	tabby_song_options_default(&o);
	if (opt)
		memcpy(&o, opt, opt->size < sizeof(o) ? opt->size : sizeof(o));
	if (ruleset < TABBY_SONG_RULES_DEFAULT || ruleset > TABBY_SONG_RULES_BASS18 || !a->alloc || !a->free)
		return TABBY_SONG_ERR_ARGUMENT;
	if (ruleset == TABBY_SONG_RULES_DEFAULT)
		ruleset = TABBY_SONG_RULES_IT;
	if (!tabby_song_ruleset_built(ruleset))
		return TABBY_SONG_ERR_RULESET;
	memset(&imp, 0, sizeof(imp));
	if (assets_create(&imp, a, &o) != 0 || tabby_song_edges_make(imp.bank, ruleset_edges(ruleset)) != 0) {
		assets_destroy(&imp);
		return TABBY_SONG_ERR_NOMEM;
	}
	imp.q->profile.format = TABBY_SONG_FORMAT_IT;
	imp.q->profile.ruleset = ruleset;
	imp.q->profile.it_note = ruleset == TABBY_SONG_RULES_IT ? TABBY_SONG_ITNOTE_FADE : TABBY_SONG_ITNOTE_BASS;
	imp.q->profile.it_macro = TABBY_SONG_ITMACRO_IT;
	imp.bank->format = imp.ins->format = TABBY_SONG_FORMAT_IT;
	/* the header fields BASS reads, as an IT file with these settings has them */
	st = &imp.q->settings;
	st->flags = TABBY_SONG_LINEAR;
	tabby_import_repeat_raw(imp.q);
	for (i = 0; i < TABBY_SONG_CHANNELS; i++)
		imp.q->channels[i].raw_pan = 32;
	tabby_song_instruments_bind(imp.ins, imp.bank);
	tabby_song_sequence_bind(imp.q, imp.ins, imp.bank);
	out->sequence = imp.q;
	out->instruments = imp.ins;
	out->bank = imp.bank;
	return TABBY_SONG_OK;
}
