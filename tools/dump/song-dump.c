/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The libtabby side of the structural dump (TESTPLAN-song-loaders 3): the
 * base type, the profile, the edge records of both rule sets and what each
 * player derives at start, one item per line. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "song-internal.h"
#include "sha256.h"
#include "song-dump.h"

struct out {
	char *buf;
	size_t len, cap;
	int failed;
	int unnamed;    /* a note or command type the dump has no name for */
};

static void put(struct out *o, const char *s, size_t n)
{
	if (o->failed)
		return;
	if (o->len + n + 1 > o->cap) {
		size_t cap = o->cap ? o->cap : 4096;
		char *b;

		while (o->len + n + 1 > cap)
			cap *= 2;
		b = (char *)realloc(o->buf, cap);
		if (!b) {
			o->failed = 1;
			return;
		}
		o->buf = b;
		o->cap = cap;
	}
	memcpy(o->buf + o->len, s, n);
	o->len += n;
	o->buf[o->len] = 0;
}

static void pf(struct out *o, const char *fmt, ...)
{
	char tmp[1024];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	put(o, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1);
}

static void hex_bytes(struct out *o, const uint8_t *p, size_t n)
{
	static const char hx[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < n; i++) {
		char t[2];

		t[0] = hx[p[i] >> 4];
		t[1] = hx[p[i] & 15];
		put(o, t, 2);
	}
}

/* A UTF-8 string in quotes, every byte below 0x20, 0x7F, the quote and the
 * backslash written as \x and two hex digits (TESTPLAN 3) */
static void quoted(struct out *o, const char *s)
{
	put(o, "\"", 1);
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (c < 0x20 || c == 0x7F || c == '"' || c == '\\') {
			pf(o, "\\x%02x", c);
		} else {
			put(o, (const char *)&c, 1);
		}
	}
	put(o, "\"", 1);
}

static const char *ruleset_name(int r)
{
	switch (r) {
	case TABBY_SONG_RULES_IT: return "it";
	case TABBY_SONG_RULES_BASS20: return "bass20";
	case TABBY_SONG_RULES_BASS18: return "bass18";
	}
	return "-";
}

int tabby_song_dump_ruleset(const char *name)
{
	if (strcmp(name, "it") == 0)
		return TABBY_SONG_RULES_IT;
	if (strcmp(name, "bass20") == 0)
		return TABBY_SONG_RULES_BASS20;
	if (strcmp(name, "bass18") == 0)
		return TABBY_SONG_RULES_BASS18;
	return -1;
}

static const char *format_name(int f)
{
	switch (f) {
	case TABBY_SONG_FORMAT_IT: return "it";
	case TABBY_SONG_FORMAT_S3M: return "s3m";
	case TABBY_SONG_FORMAT_XM: return "xm";
	case TABBY_SONG_FORMAT_MOD: return "mod";
	case TABBY_SONG_FORMAT_MO3: return "mo3";
	case TABBY_SONG_FORMAT_MTM: return "mtm";
	case TABBY_SONG_FORMAT_669: return "669";
	case TABBY_SONG_FORMAT_STM: return "stm";
	case TABBY_SONG_FORMAT_OKT: return "okt";
	case TABBY_SONG_FORMAT_ULT: return "ult";
	case TABBY_SONG_FORMAT_FAR: return "far";
	case TABBY_SONG_FORMAT_MDL: return "mdl";
	case TABBY_SONG_FORMAT_PSM: return "psm";
	case TABBY_SONG_FORMAT_PSM16: return "psm16";
	}
	return "-";
}

/* Names joined by commas for the set bits, or "-" */
static void flag_list(struct out *o, uint32_t flags, const uint32_t *bits, const char *const *names,
	int n)
{
	int i, any = 0;

	for (i = 0; i < n; i++)
		if (flags & bits[i]) {
			if (any)
				put(o, ",", 1);
			put(o, names[i], strlen(names[i]));
			any = 1;
		}
	if (!any)
		put(o, "-", 1);
}

static void note_name(char *buf, size_t size, unsigned note, int format)
{
	static const char *const names[12] = {
		"C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-",
	};

	if (format == TABBY_SONG_FORMAT_MOD) {
		if (note == 0)
			strcpy(buf, "...");
		else
			snprintf(buf, size, "p%03x", note & 0xFFF);
		return;
	}
	if (note == TABBY_NOTE_NONE)
		strcpy(buf, "...");
	else if (note == TABBY_NOTE_OFF)
		strcpy(buf, "===");
	else if (note == TABBY_NOTE_CUT)
		strcpy(buf, "^^^");
	else if (note == TABBY_NOTE_FADE)
		strcpy(buf, "~~~");
	else if (note == TABBY_NOTE_IGNORED)
		strcpy(buf, "***");
	else if (note >= TABBY_NOTE_FIRST && note <= TABBY_NOTE_LAST)
		snprintf(buf, size, "%s%u", names[(note - 1) % 12], (note - 1) / 12);
	else
		snprintf(buf, size, "?");    /* the caller reports it */
}

static void slot_text(struct out *o, unsigned type, unsigned param)
{
	const char *m;

	if (type == TABBY_CMD_NONE && param == 0) {
		put(o, "..", 2);
		return;
	}
	m = tabby_song_command_name(type);
	if (!m)
		o->unnamed = 1;
	else
		pf(o, "%s:%02x", m, param);
}

/* ------------------------------------------------------------------------ */

static const char *walk_name(int w)
{
	switch (w) {
	case TABBY_SONG_WALK_BASS_SAME: return "bass same";
	case TABBY_SONG_WALK_BASS_DIFFERS: return "bass differs";
	case TABBY_SONG_WALK_BASS_FAILED: return "bass failed";
	}
	return "schism";
}

static void dump_profile(struct out *o, const tabby_song_sequence *q)
{
	const struct tabby_song_profile *pr = tabby_song_sequence_profile(q);

	if (pr->format == TABBY_SONG_FORMAT_MO3)
		pf(o, "[profile]\nsource mo3 %s\n", format_name(pr->made_from));
	else
		pf(o, "[profile]\nsource %s\n", format_name(pr->format));
	pf(o, "codepage %s\n", pr->codepage == TABBY_SONG_WINDOWS1252 ? "windows-1252" : "cp437");
	if (pr->format == TABBY_SONG_FORMAT_IT) {
		pf(o, "itnote %s\n", pr->it_note == TABBY_SONG_ITNOTE_BASS ? "bass" : "fade");
		pf(o, "itmacro %s\n", pr->it_macro == TABBY_SONG_ITMACRO_BASS ? "bass"
			: pr->it_macro == TABBY_SONG_ITMACRO_DEFAULT ? "default" : "it");
		pf(o, "itdmo %d\n", pr->it_dmo ? 1 : 0);
	}
	if (pr->format == TABBY_SONG_FORMAT_MO3) {
		pf(o, "mo3vorbis %s\n", pr->mo3_vorbis == TABBY_SONG_MO3VORBIS_RNE ? "rne" : "schism");
		pf(o, "mo3mp3 %s\n", pr->mo3_mp3 == TABBY_SONG_MO3MP3_BASS ? "bass" : "schism");
	}
	if (pr->format == TABBY_SONG_FORMAT_XM)
		pf(o, "xmwalk %s\n", walk_name(pr->xm_walk));
	if (pr->format == TABBY_SONG_FORMAT_MOD)
		pf(o, "modwalk %s\n", walk_name(pr->mod_walk));
	if (pr->format == TABBY_SONG_FORMAT_MTM)
		pf(o, "mtmwalk %s\n", walk_name(pr->mtm_walk));
	if (pr->format == TABBY_SONG_FORMAT_S3M) {
		pf(o, "s3mrule %s\n", pr->s3m_rule == TABBY_SONG_S3MRULE_1X ? "1x" : "20");
		pf(o, "s3mnote %s\n", pr->s3m_note == TABBY_SONG_S3MNOTE_IGNORED ? "ignored" : "fade");
	}
}

static void dump_song(struct out *o, const tabby_song_sequence *q)
{
	static const uint32_t bits[7] = {
		TABBY_SONG_MONO, TABBY_SONG_INSTRUMENTS, TABBY_SONG_LINEAR, TABBY_SONG_OLD_EFFECTS,
		TABBY_SONG_COMPAT_GXX, TABBY_SONG_EMBED_MIDI, TABBY_SONG_EXT_FILTER,
	};
	static const char *const names[7] = {
		"mono", "instruments", "linear", "oldfx", "compatgxx", "embedmidi", "extfilter",
	};
	const struct tabby_song_settings *st = tabby_song_sequence_settings(q);
	const uint8_t *facts;
	size_t nfacts;

	put(o, "[song]\nflags ", 13);
	flag_list(o, st->flags, bits, names, 7);
	pf(o, "\nspeed %u\ntempo %u\nglobalvol %u\nmixvol %u\n", st->speed, st->tempo,
		st->global_volume, st->mixing_volume);
	pf(o, "raw %u %u %u %u\n", st->raw_speed, st->raw_tempo, st->raw_global_volume,
		st->raw_mixing_volume);
	pf(o, "pansep %u\nrestart %u\nhighlight %u %u\n", st->pan_separation, st->restart,
		st->highlight_minor, st->highlight_major);
	put(o, "created", 7);
	if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_MO3) {
		/* the VERS chunk by the format the file was made from */
		const int from = tabby_song_sequence_profile(q)->made_from;

		if (st->created_count == 0 || from == TABBY_SONG_FORMAT_MOD)
			put(o, " 0", 2);
		else if (from == TABBY_SONG_FORMAT_IT)
			pf(o, " %04x %04x", (unsigned)st->created[0], (unsigned)st->created[1]);
		else if (from == TABBY_SONG_FORMAT_S3M)
			pf(o, " %04x", (unsigned)st->created[0]);
		else if (from == TABBY_SONG_FORMAT_MTM)
			pf(o, " %02x", (unsigned)st->created[0]);
		else {
			put(o, " ", 1);
			hex_bytes(o, st->created_bytes, (size_t)st->created_bytes_count);
		}
	} else if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_IT && st->created_count == 3)
		pf(o, " %04x %04x %08lx", (unsigned)st->created[0], (unsigned)st->created[1],
			(unsigned long)st->created[2]);
	else if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_S3M)
		pf(o, " %04x", (unsigned)st->created[0]);
	else if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_MOD)
		put(o, " 0", 2);
	else if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_MTM)
		pf(o, " %02x", (unsigned)st->created[0]);
	else if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_XM) {
		pf(o, " %04x ", (unsigned)st->created[0]);
		hex_bytes(o, st->created_bytes, (size_t)st->created_bytes_count);
	} else if (st->created_count == 0)
		put(o, " -", 2);
	else {
		int i;

		for (i = 0; i < st->created_count; i++)
			pf(o, " %lx", (unsigned long)st->created[i]);
	}
	put(o, "\nfacts ", 7);
	facts = tabby_song_sequence_facts(q, &nfacts);
	if (nfacts)
		hex_bytes(o, facts, nfacts);
	else
		put(o, "-", 1);
	put(o, "\n", 1);
}

static void dump_channels(struct out *o, const tabby_song_sequence *q)
{
	int i;

	put(o, "[channels]\n", 11);
	for (i = 0; i < 64; i++) {
		const struct tabby_song_channel *c = tabby_song_sequence_channel(q, i);
		const char *f = (c->flags & TABBY_CHANNEL_MUTED)
			? ((c->flags & TABBY_CHANNEL_SURROUND) ? "mute,surround" : "mute")
			: ((c->flags & TABBY_CHANNEL_SURROUND) ? "surround" : "-");

		pf(o, "%d %u %u %s %u %u %u\n", i, c->pan, c->volume, f, c->raw_pan, c->raw_volume,
			c->setting);
	}
}

static void order_lines(struct out *o, const uint8_t *orders)
{
	int r, c;

	for (r = 0; r < 16; r++) {
		for (c = 0; c < 16; c++)
			pf(o, c ? " %03u" : "%03u", orders[r * 16 + c]);
		put(o, "\n", 1);
	}
}

static void dump_orders(struct out *o, const tabby_song_sequence *q)
{
	uint32_t len;
	const uint8_t *orders = tabby_song_sequence_orders(q, &len);

	pf(o, "[orders]\nlength %u\n", (unsigned)len);
	order_lines(o, orders);
}

/* MO3 patterns print the raw track entries (TESTPLAN 3.6) */
static void dump_mo3_patterns(struct out *o, const tabby_song_sequence *q)
{
	const uint32_t slots = tabby_song_sequence_pattern_slots(q);
	const uint32_t channels = q->settings.channel_count < 64 ? q->settings.channel_count : 64;
	uint32_t p;

	for (p = 0; p < slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);
		uint32_t r, c, width = 0;
		struct out cells;
		char h[65];

		if (rows < 0)
			continue;
		memset(&cells, 0, sizeof(cells));
		for (r = 0; r < (uint32_t)rows; r++)
			for (c = 0; c < 64; c++) {
				const uint8_t *cmd;
				unsigned declared, whole, i;

				if (!tabby_mo3_entry(q, p, r, c, &cmd, &declared, &whole) || declared == 0)
					continue;
				if (c + 1 > width)
					width = c + 1;
				pf(&cells, "%u %u", (unsigned)r, (unsigned)c);
				for (i = 0; i < whole; i++)
					pf(&cells, " %02x:%02x", cmd[2 * i], cmd[2 * i + 1]);
				put(&cells, "\n", 1);
			}
		if (cells.failed)
			o->failed = 1;
		sha256_of(cells.buf ? cells.buf : "", cells.len, h);
		pf(o, "pattern %u rows %d width %u hash %s tracks", (unsigned)p, (int)rows, (unsigned)width, h);
		for (c = 0; c < channels; c++) {
			const struct tabby_mo3_tracks *t = &q->tracks;

			if (t->block && c < t->width && t->map[(size_t)p * t->width + c] < t->count)
				pf(o, " %u", (unsigned)t->map[(size_t)p * t->width + c]);
			else
				put(o, " -", 2);
		}
		put(o, "\n", 1);
		if (cells.len)
			put(o, cells.buf, cells.len);
		free(cells.buf);
	}
}

static void dump_patterns(struct out *o, const tabby_song_sequence *q)
{
	const int format = tabby_song_sequence_profile(q)->format;
	uint32_t p, slots = tabby_song_sequence_pattern_slots(q);
	struct out cells;

	put(o, "[patterns]\n", 11);
	if (format == TABBY_SONG_FORMAT_MO3) {
		dump_mo3_patterns(o, q);
		return;
	}
	for (p = 0; p < slots; p++) {
		int32_t rows = tabby_song_pattern_rows(q, p);
		uint32_t r, width = 0;
		char h[65];

		if (rows < 0)
			continue;
		memset(&cells, 0, sizeof(cells));
		for (r = 0; r < (uint32_t)rows; r++) {
			uint32_t c;

			for (c = 0; c < 64; c++) {
				struct tabby_song_cell cell;
				char nb[16];
				int s;

				tabby_song_cell_get(q, p, r, c, &cell);
				if (tabby_song_cell_empty(&cell))
					continue;
				if (c + 1 > width)
					width = c + 1;
				note_name(nb, sizeof(nb), cell.note, format);
				if (nb[0] == '?')
					o->unnamed = 1;
				pf(&cells, "%u %u %s %03u", (unsigned)r, (unsigned)c, nb, cell.instrument);
				for (s = 0; s < 4; s++) {
					put(&cells, " ", 1);
					slot_text(&cells, cell.type[s], cell.param[s]);
				}
				put(&cells, "\n", 1);
			}
		}
		if (cells.failed)
			o->failed = 1;
		if (cells.unnamed)
			o->unnamed = 1;
		sha256_of(cells.buf ? cells.buf : "", cells.len, h);
		pf(o, "pattern %u rows %d width %u hash %s\n", (unsigned)p, (int)rows, (unsigned)width, h);
		if (cells.len)
			put(o, cells.buf, cells.len);
		free(cells.buf);
	}
}

static const char *vib_name(int t)
{
	static const char *const n[4] = { "sine", "ramp", "square", "random" };

	return n[t & 3];
}

static void data_hash(const struct tabby_song_sample *s, char *h)
{
	const int ch = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	size_t points = (size_t)s->length * ch, i;

	if (!s->data) {
		strcpy(h, "-");
		return;
	}
	if (s->flags & TABBY_SAMPLE_16BIT) {
		struct sha256 st;
		const int16_t *d = (const int16_t *)s->data;

		sha256_init(&st);
		for (i = 0; i < points; i++) {
			uint8_t b[2];

			b[0] = (uint8_t)((uint16_t)d[i] & 0xFF);
			b[1] = (uint8_t)((uint16_t)d[i] >> 8);
			sha256_update(&st, b, 2);
		}
		sha256_hex(&st, h);
	} else {
		sha256_of(s->data, points, h);
	}
}

static void dump_samples(struct out *o, const tabby_song_bank *b)
{
	static const uint32_t bits[8] = {
		TABBY_SAMPLE_16BIT, TABBY_SAMPLE_STEREO, TABBY_SAMPLE_LOOP, TABBY_SAMPLE_PINGPONG,
		TABBY_SAMPLE_SUSTAIN, TABBY_SAMPLE_SUS_PINGPONG, TABBY_SAMPLE_PAN, TABBY_SAMPLE_ADLIB,
	};
	static const char *const names[8] = {
		"16bit", "stereo", "loop", "pingpong", "sus", "suspingpong", "pan", "adlib",
	};
	uint32_t i, n = tabby_song_bank_count(b);

	pf(o, "[samples]\ncount %u\nnonempty %u\n", (unsigned)n, (unsigned)tabby_song_sample_count_rule(b));
	for (i = 1; i <= n; i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(b, i);
		char h[65];

		pf(o, "smp %u len %lu loop %lu %lu sus %lu %lu tune ", (unsigned)i,
			(unsigned long)s->length, (unsigned long)s->loop_start, (unsigned long)s->loop_end,
			(unsigned long)s->sustain_start, (unsigned long)s->sustain_end);
		switch (s->tuning) {
		case TABBY_TUNING_XM:
			pf(o, "xm:%d:%d:%lu", s->relative_note, s->finetune, (unsigned long)s->c5speed);
			break;
		case TABBY_TUNING_MOD:
			pf(o, "%s:%02x:%lu", s->mod_alt == TABBY_FINETUNE_MTM ? "mtm" : s->mod_alt ? "modalt" : "mod", s->mod_finetune,
				(unsigned long)s->c5speed);
			break;
		case TABBY_TUNING_MO3:
			pf(o, "mo3:%08lx:%d:%lu", (unsigned long)s->mo3_word, s->mo3_transpose,
				(unsigned long)s->c5speed);
			break;
		default:
			pf(o, "hz:%lu", (unsigned long)s->c5speed);
		}
		pf(o, " vol %u rawvol %u gvol %u pan %lu rawpan %u flags ", s->volume, s->raw_volume,
			s->global_volume, (unsigned long)s->pan, s->raw_pan);
		flag_list(o, s->flags, bits, names, 8);
		pf(o, " vib %s %u %u %u adlib ", vib_name(s->vib_type), s->vib_rate, s->vib_depth,
			s->vib_speed);
		if (s->flags & TABBY_SAMPLE_ADLIB)
			hex_bytes(o, s->adlib, 12);
		else
			put(o, "-", 1);
		data_hash(s, h);
		if (s->origin == TABBY_SONG_FORMAT_MO3)
			pf(o, " origin mo3-%s data %s\n", format_name(s->made_from), h);
		else
			pf(o, " origin %s data %s\n", format_name(s->origin), h);
	}
}

static void env_line(struct out *o, const char *name, const struct tabby_song_envelope *e,
	uint32_t flags, int pitch)
{
	static const uint32_t bits[5] = {
		TABBY_INS_ENV_ON, TABBY_INS_ENV_LOOP, TABBY_INS_ENV_SUSTAIN, TABBY_INS_ENV_CARRY,
		TABBY_INS_FILTER,
	};
	static const char *const names[5] = { "on", "loop", "sus", "carry", "filter" };
	int i;

	pf(o, "%s flags ", name);
	flag_list(o, flags, bits, names, pitch ? 5 : 4);
	pf(o, " nodes %u loop %u %u sus %u %u", e->nodes, e->loop_start, e->loop_end,
		e->sustain_start, e->sustain_end);
	for (i = 0; i < e->nodes && i < TABBY_ENV_NODES; i++)
		pf(o, " %ld:%u", (long)e->ticks[i], e->values[i]);
	put(o, "\n", 1);
}

static void xm_env_line(struct out *o, const char *name, const struct tabby_song_xm_envelope *e)
{
	int i;

	pf(o, "%s %u %u %u %u %u", name, e->count, e->type, e->sustain, e->loop_start, e->loop_end);
	for (i = 0; i < 12; i++)
		pf(o, " %u:%u", e->ticks[i], e->values[i]);
	put(o, "\n", 1);
}

static void dump_instruments(struct out *o, const tabby_song_instruments *s)
{
	int format = tabby_song_instruments_format(s, NULL);

	static const char *const envnames[3] = { "volenv", "panenv", "pitchenv" };
	uint32_t i, n = tabby_song_instruments_count(s);

	pf(o, "[instruments]\ncount %u\nnonempty %u\n", (unsigned)n,
		(unsigned)tabby_song_instrument_count_rule(s));
	for (i = 1; i <= n; i++) {
		const struct tabby_song_instrument *in = tabby_song_instruments_get(s, i);
		int k, e;

		if (!in) {
			pf(o, "ins %u absent\n", (unsigned)i);
			continue;
		}
		pf(o, "ins %u fade %lu gvol %u pan %u setpan %s nna %u dct %u dca %u pps %d ppc %u "
			"vswing %u pswing %u ifc %u ifr %u midi %lu prog %ld bank %ld layout %s mute ",
			(unsigned)i, (unsigned long)in->fadeout, in->global_volume, in->pan,
			(in->flags & TABBY_INS_SET_PAN) ? "y" : "n", in->nna, in->dct, in->dca, in->pps,
			in->ppc, in->vol_swing, in->pan_swing, in->cutoff, in->resonance,
			(unsigned long)in->midi_channel_mask, (long)in->midi_program, (long)in->midi_bank,
			format != TABBY_SONG_FORMAT_IT ? "-" : in->layout == TABBY_INS_LAYOUT_OLD ? "old" : "new");
		if (in->mute < 0)
			put(o, "-\n", 2);
		else
			pf(o, "%d\n", in->mute);
		put(o, "notemap", 7);
		for (k = 0; k < 120; k++)
			pf(o, " %02x", in->note_map[k]);
		put(o, "\nsmpmap", 7);
		for (k = 0; k < 120; k++)
			pf(o, " %04x", in->sample_map[k]);
		put(o, "\n", 1);
		for (e = 0; e < 3; e++) {
			uint32_t f = (in->flags >> (4 * e)) & 0xFu;

			if (e == TABBY_ENV_PITCH)
				f |= in->flags & TABBY_INS_FILTER;
			env_line(o, envnames[e], &in->env[e], f, e == TABBY_ENV_PITCH);
		}
		if (format == TABBY_SONG_FORMAT_XM) {
			if (in->xm_env) {
				xm_env_line(o, "xmvol", &in->xm_env->env[0]);
				xm_env_line(o, "xmpan", &in->xm_env->env[1]);
			}
			pf(o, "autovib %u %u %u %u\n", in->vib_type, in->vib_sweep, in->vib_depth, in->vib_rate);
		}
	}
}

static void dump_midi(struct out *o, const tabby_song_sequence *q)
{
	static const char *const glob[9] = {
		"start", "stop", "tick", "noteon", "noteoff", "volume", "pan", "bank", "program",
	};
	const uint8_t *m = tabby_song_sequence_macros(q);
	int i;

	put(o, "[midi]\n", 7);
	for (i = 0; i < TABBY_SONG_MACROS; i++) {
		if (i < 9)
			pf(o, "%s ", glob[i]);
		else if (i < 25)
			pf(o, "sf%x ", i - 9);
		else
			pf(o, "z%02x ", 0x80 + (i - 25));
		hex_bytes(o, m + 32 * i, 32);
		put(o, "\n", 1);
	}
}

static void dump_compat(struct out *o, const tabby_song_sequence *q)
{
	const uint32_t c = tabby_song_sequence_settings(q)->compat;
	int i;

	put(o, "[compat]\n", 9);
	for (i = 0; i < TABBY_COMPAT_COUNT; i++)
		pf(o, "%s %d\n", tabby_song_compat_name(i), (int)((c >> i) & 1));
}

/* SHA-256 of `count` copies of one frame, or of `count` frames */
static void frames_hash(const void *p, size_t fb, int count, int repeat, char *h)
{
	struct sha256 st;
	int i;

	sha256_init(&st);
	for (i = 0; i < count; i++)
		sha256_update(&st, (const uint8_t *)p + (repeat ? 0 : (size_t)i * fb), fb);
	sha256_hex(&st, h);
}

/* Frames as they're hashed: 8-bit points as signed bytes, 16-bit points
 * little-endian, whatever the machine's order */
static void frames_le(const struct tabby_song_sample *s, const void *p, int frames, uint8_t *out)
{
	const int ch = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
	int i;

	if (!(s->flags & TABBY_SAMPLE_16BIT)) {
		memcpy(out, p, (size_t)frames * ch);
		return;
	}
	for (i = 0; i < frames * ch; i++) {
		uint16_t v = (uint16_t)((const int16_t *)p)[i];

		out[2 * i] = (uint8_t)(v & 0xFF);
		out[2 * i + 1] = (uint8_t)(v >> 8);
	}
}

static void dump_edges(struct out *o, const tabby_song_bank *b)
{
	uint32_t i, n = tabby_song_bank_count(b);
	uint8_t buf[64 * 4];

	put(o, "[edge it]\n", 10);
	for (i = 1; i <= n; i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(b, i);
		const struct tabby_edge_it *e = tabby_song_edge_it(b, i);
		const size_t fb = (size_t)((s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1)
			* ((s->flags & TABBY_SAMPLE_16BIT) ? 2 : 1);
		char h1[65], h2[65], h3[65], h4[65];

		if (!e)
			continue;
		frames_le(s, e->before, 1, buf);
		frames_hash(buf, fb, 16, 1, h1);
		frames_le(s, e->after, 1, buf);
		frames_hash(buf, fb, 16, 1, h2);
		strcpy(h3, "-");
		strcpy(h4, "-");
		if (e->loop) {
			frames_le(s, e->loop, 64, buf);
			frames_hash(buf, fb, 64, 0, h3);
		}
		if (e->sus) {
			frames_le(s, e->sus, 64, buf);
			frames_hash(buf, fb, 64, 0, h4);
		}
		pf(o, "smp %u before %s after %s loop %s sus %s\n", (unsigned)i, h1, h2, h3, h4);
	}
	put(o, "[edge bass]\n", 12);
	for (i = 1; i <= n; i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(b, i);
		const struct tabby_edge_bass *e = tabby_song_edge_bass(b, i);
		/* TESTPLAN 3.11: for an 8-bit sample without a loop L (SPEC-song 9.3),
		 * an override below the length equal to the widened data point isn't
		 * printed */
		const int quiet_same = !(s->flags & TABBY_SAMPLE_16BIT)
			&& !((s->flags & TABBY_SAMPLE_LOOP) && s->loop_end > s->loop_start);
		const int ch = (s->flags & TABBY_SAMPLE_STEREO) ? 2 : 1;
		uint32_t k;

		if (!e)
			continue;
		pf(o, "smp %u", (unsigned)i);
		for (k = 0; k < e->count; k++) {
			const struct tabby_edge_override *v = &e->ov[k];

			if (quiet_same && v->frame < s->length && s->data
			    && v->value == ((const int8_t *)s->data)[(size_t)v->frame * ch + v->channel] * 256)
				continue;
			pf(o, " %lu:%u:%d", (unsigned long)v->frame, v->channel, v->value);
		}
		put(o, "\n", 1);
	}
}

static void bass_env(struct out *o, int k, const struct tabby_bass_envelope *e)
{
	int n;

	pf(o, "env %d flags %02x nodes %d sus %d %d loop %d %d", k, e->flags & 0xFFu, e->nodes,
		e->sustain_start, e->sustain_end, e->loop_start, e->loop_end);
	for (n = 0; n < e->nodes; n++)
		pf(o, " %u:%ld", e->ticks[n], (long)e->values[n]);
	put(o, "\n", 1);
}

/* TESTPLAN 3.13, in the numbering of SPEC-song appendix A. Under `it` the
 * derivation runs as under bass20. */
static int dump_derive_bass(struct out *o, const tabby_song_sequence *q,
	const struct tabby_song_allocator *a)
{
	struct tabby_song_mem mem;
	struct tabby_bass_song bs;
	int ruleset = tabby_song_sequence_profile(q)->ruleset;
	uint32_t i, p;
	int c;

	put(o, "[derive bass]\n", 14);
	if (ruleset == TABBY_SONG_RULES_IT)
		ruleset = TABBY_SONG_RULES_BASS20;
	if (!tabby_bass_available(q, ruleset)) {
		put(o, "unavailable\n", 12);
		return 0;
	}
	mem.a = *a;
	mem.bytes = 0;
	switch (tabby_bass_derive(q, ruleset, &mem, &bs)) {
	case TABBY_SONG_OK:
		break;
	case TABBY_SONG_ERR_UNSUPPORTED:
		put(o, "unavailable\n", 12);
		return 0;
	default:
		return -1;
	}

	pf(o, "flags %08lx\n", (unsigned long)bs.flags);
	pf(o, "level %d\nnch %d\nchannels %d\nspeed %d\ntempo %d\nglobalvol %d\nseparation %d\n"
		"restart %d\n", bs.level, bs.nch, bs.channels, bs.speed, bs.tempo, bs.globalvol,
		bs.separation, bs.restart);
	pf(o, "orders %d\n", bs.order_count);
	order_lines(o, bs.orders);
	for (c = 0; c < 64; c++) {
		if (bs.chn_pan[c] < 0)
			pf(o, "chn %d s", c);
		else
			/* the header's own pan, where an S3M channel that an edit adds could get another */
			pf(o, "chn %d %d", c, q->profile.format == TABBY_SONG_FORMAT_S3M && c < 32
				? tabby_bass_s3m_pan(q, c, q->channels[c].setting) : bs.chn_pan[c]);
		pf(o, " %d %d %d %d\n", bs.chn_vol[c], bs.used[c], bs.dropped[c], bs.dropfx[c]);
	}
	for (c = 0; c < 16; c++) {
		if (bs.sfx_kind[c] < 0)
			pf(o, "sfx %d -\n", c);
		else
			pf(o, "sfx %d %d\n", c, bs.sfx_kind[c]);
	}
	for (c = 0; c < 128; c++) {
		if (bs.zxx_kind[c] < 0)
			pf(o, "zxx %d -\n", c);
		else
			pf(o, "zxx %d %d %d\n", c, bs.zxx_kind[c], bs.zxx_value[c]);
	}
	pf(o, "patterns %u\n", (unsigned)bs.pattern_count);
	for (p = 0; p < TABBY_BASS_PATTERNS && p < bs.rows_count; p++) {
		uint32_t r;

		if (!bs.rows[p])
			continue;
		pf(o, "pattern %u rows %u\n", (unsigned)p, (unsigned)bs.rows[p]);
		for (r = 0; r < bs.rows[p]; r++) {
			struct tabby_bass_cell row[64];

			tabby_bass_row(&bs, q, p, r, row);
			for (c = 0; c < 64; c++) {
				const struct tabby_bass_cell *bc = &row[c];
				int k;

				if (bc->note == 0 && bc->instrument == 0 && bc->count == 0)
					continue;
				pf(o, "%u %d %u %u", (unsigned)r, c, bc->note, bc->instrument);
				for (k = 0; k < bc->count; k++)
					pf(o, " %u:%u", bc->cmd[k], bc->param[k]);
				put(o, "\n", 1);
			}
		}
	}
	pf(o, "samples %u\n", (unsigned)bs.sample_count);
	for (i = 0; i < bs.sample_count; i++) {
		const struct tabby_bass_sample *s = &bs.samples[i];

		pf(o, "smp %u %ld %d %d %d %d %d %d %d %d%s\n", (unsigned)(i + 1), (long)s->tune,
			s->relnote, s->vol, s->pan, s->gvol, s->vibtype, s->sweep, s->depth, s->rate,
			s->silent ? " silent" : "");
	}
	pf(o, "instruments %u\n", (unsigned)bs.instrument_count);
	for (i = 0; i < bs.instrument_count; i++) {
		const struct tabby_bass_instrument *in = &bs.instruments[i];
		int k;

		/* an absent instrument's record is all zero and prints like any other
		 * (SPEC-song 14.2) */
		pf(o, "ins %u %lu %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", (unsigned)(i + 1),
			(unsigned long)in->fade, in->gvol, in->pan, in->nna, in->dct, in->dca, in->pps,
			in->ppc, in->vswing, in->pswing, in->cutoff, in->reso, in->vibtype, in->sweep,
			in->depth, in->rate, in->mute);
		put(o, "notes", 5);
		for (k = 0; k < 120; k++)
			pf(o, " %u", in->note_map[k]);
		put(o, "\nsamples", 8);
		for (k = 0; k < 120; k++)
			pf(o, " %u", in->sample_map[k]);
		put(o, "\n", 1);
		for (k = 0; k < 3; k++)
			bass_env(o, k, &in->env[k]);
	}
	tabby_bass_free(&bs);
	return 0;
}

/* TESTPLAN 3.12: the IT-rules form, after the restart rewrite */
static int dump_derive_it(struct out *o, const tabby_song_sequence *q, const struct tabby_itr_song *itr)
{
	struct tabby_song_counts c;
	uint32_t p;

	put(o, "[derive it]\n", 12);
	if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_IT) {
		put(o, "same\n", 5);
		return 0;
	}
	memset(&c, 0, sizeof(c));
	tabby_itr_counts(itr, &c);
	pf(o, "orders %u\n", (unsigned)c.orders);
	order_lines(o, itr->orders);
	for (p = 0; p < 240; p++) {
		const struct tabby_itr_pattern *pat = &itr->pat[p];
		struct out cells;
		uint32_t r, width = 0;
		char h[65];

		if (pat->rows < 0)
			continue;
		memset(&cells, 0, sizeof(cells));
		for (r = 0; r < (uint32_t)pat->rows; r++) {
			uint32_t ch;

			for (ch = 0; ch < pat->width; ch++) {
				const struct tabby_itr_cell *cell = &pat->cells[(size_t)r * pat->width + ch];
				const char *vn = tabby_itr_volume_name(cell->vt), *fn = tabby_itr_effect_name(cell->ft);
				char nb[16];

				if (tabby_itr_cell_empty(cell))
					continue;
				if (ch + 1 > width)
					width = ch + 1;
				note_name(nb, sizeof(nb), cell->note, TABBY_SONG_FORMAT_IT);
				if (nb[0] == '?' || !vn || !fn)
					o->unnamed = 1;
				pf(&cells, "%u %u %s %03u ", (unsigned)r, (unsigned)ch, nb, cell->instrument);
				if (cell->vt == 0 && cell->vp == 0)
					put(&cells, "..", 2);
				else
					pf(&cells, "%s:%02x", vn ? vn : "?", cell->vp);
				if (cell->ft == 0 && cell->fp == 0)
					put(&cells, " ..\n", 4);
				else
					pf(&cells, " %s:%02x\n", fn ? fn : "?", cell->fp);
			}
		}
		if (cells.failed)
			o->failed = 1;
		sha256_of(cells.buf ? cells.buf : "", cells.len, h);
		pf(o, "pattern %u rows %d width %u hash %s\n", (unsigned)p, (int)pat->rows, (unsigned)width, h);
		if (cells.len)
			put(o, cells.buf, cells.len);
		free(cells.buf);
	}
	return 0;
}

static void dump_counts(struct out *o, const tabby_song_sequence *q, const struct tabby_itr_song *itr)
{
	struct tabby_song_counts c;
	uint32_t p;

	tabby_song_counts(q, &c);
	if (tabby_song_sequence_profile(q)->format != TABBY_SONG_FORMAT_IT)
		tabby_itr_counts(itr, &c);
	pf(o, "[counts]\norders %u\npatterns %u\nchannels %u\nadlib %d\n", (unsigned)c.orders,
		(unsigned)c.patterns, (unsigned)c.channels, c.adlib ? 1 : 0);
	for (p = 0; p < 240; p++) {
		int32_t rows = tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_IT
			? tabby_song_pattern_rows(q, p) : itr->pat[p].rows;

		if (p % 16 == 0)
			put(o, "rows", 4);
		pf(o, " %ld", (long)(rows < 0 ? 0 : rows));
		if (p % 16 == 15)
			put(o, "\n", 1);
	}
}

static void dump_info(struct out *o, const tabby_song_sequence *q, const struct tabby_itr_song *itr)
{
	uint32_t n, i;
	const struct tabby_song_history_entry *h = tabby_song_sequence_history(q, &n);

	put(o, "[info]\n", 7);
	for (i = 0; i < n; i++)
		pf(o, "history %u %04x %04x %08lx\n", (unsigned)i, h[i].date, h[i].time,
			(unsigned long)h[i].run_time);
	pf(o, "tracker -\n");
	pf(o, "warning it-copy-unset %lu\n", (unsigned long)q->warnings[TABBY_WARN_IT_COPY_UNSET]);
	pf(o, "warning limit-ignored %lu\n", (unsigned long)q->warnings[TABBY_WARN_LIMIT_IGNORED]);
	pf(o, "warning s3m-double-entry %lu\n", (unsigned long)q->warnings[TABBY_WARN_S3M_DOUBLE_ENTRY]);
	pf(o, "warning mo3-cell-overflow %lu\n", (unsigned long)q->warnings[TABBY_WARN_MO3_CELL_OVERFLOW]);
	if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_MO3) {
		pf(o, "warning mo3-dropped-effects %lu\n", itr->mo3_effects);
		pf(o, "warning mo3-dropped-volfx %lu\n", itr->mo3_volfx);
		pf(o, "warning mo3-dropped-merged %lu\n", (unsigned long)itr->dropped);
		pf(o, "warning mo3-dropped-notes %lu\n", itr->mo3_notes);
		pf(o, "warning mo3-dropped-patterns %lu\n", itr->mo3_patterns);
		pf(o, "warning mo3-silenced-samples %lu\n", (unsigned long)q->warnings[TABBY_WARN_MO3_SILENCED]);
		pf(o, "decoder -\n");
		pf(o, "bassread other\n");
		return;
	}
	if (tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_669
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_STM
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_OKT
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_ULT
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_FAR
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_MDL
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_PSM
	    || tabby_song_sequence_profile(q)->format == TABBY_SONG_FORMAT_PSM16)
		pf(o, "bassread none\n");
	else
		pf(o, "bassread %s\n", format_name(tabby_song_sequence_profile(q)->format));
}

/* MO3's stored records (TESTPLAN 3.17) */
static void dump_raw(struct out *o, const tabby_song_sequence *q)
{
	const tabby_song_bank *b = tabby_song_sequence_bank(q);
	const tabby_song_instruments *s = tabby_song_sequence_instruments(q);
	uint32_t i;

	if (tabby_song_sequence_profile(q)->format != TABBY_SONG_FORMAT_MO3)
		return;
	put(o, "[raw]\n", 6);
	for (i = 1; i <= tabby_song_instruments_count(s); i++) {
		const uint8_t *r = tabby_song_instruments_mo3_record(s, i);

		pf(o, "ins %u ", (unsigned)i);
		if (r)
			hex_bytes(o, r, TABBY_SONG_MO3_INSTRUMENT_RECORD);
		else
			put(o, "-", 1);
		put(o, "\n", 1);
	}
	for (i = 1; i <= tabby_song_bank_count(b); i++) {
		pf(o, "smp %u ", (unsigned)i);
		hex_bytes(o, tabby_song_bank_sample(b, i)->mo3_record, 41);
		put(o, "\n", 1);
	}
	for (i = 1; i <= tabby_song_bank_count(b); i++) {
		const struct tabby_song_sample *sm = tabby_song_bank_sample(b, i);

		if (sm->mo3_shared)
			pf(o, "sharedhdr %u %d\n", (unsigned)i, sm->mo3_shared_index);
	}
}

static void dump_text(struct out *o, const tabby_song_sequence *q)
{
	const tabby_song_bank *b = tabby_song_sequence_bank(q);
	const tabby_song_instruments *s = tabby_song_sequence_instruments(q);
	size_t mlen;
	const char *msg = tabby_song_sequence_message(q, &mlen);
	char h[65];
	uint32_t i;

	put(o, "[text]\ntitle ", 13);
	quoted(o, tabby_song_sequence_settings(q)->title);
	sha256_of(msg ? msg : "", mlen, h);
	pf(o, "\nmessage %lu %s\n", (unsigned long)mlen, h);
	for (i = 1; i <= tabby_song_bank_count(b); i++) {
		const struct tabby_song_sample *sm = tabby_song_bank_sample(b, i);

		pf(o, "smp %u ", (unsigned)i);
		quoted(o, sm->name);
		put(o, " ", 1);
		quoted(o, sm->filename);
		put(o, "\n", 1);
	}
	for (i = 1; i <= tabby_song_instruments_count(s); i++) {
		const struct tabby_song_instrument *in = tabby_song_instruments_get(s, i);
		const char *mn = tabby_mo3_instrument_name(s, i, 0), *mf = tabby_mo3_instrument_name(s, i, 1);

		pf(o, "ins %u ", (unsigned)i);
		quoted(o, in ? in->name : mn ? mn : "");
		put(o, " ", 1);
		quoted(o, in ? in->filename : mf ? mf : "");
		put(o, "\n", 1);
	}
}

static const char *result_name(int r)
{
	switch (r) {
	case TABBY_SONG_OK: return "ok";
	case TABBY_SONG_ERR_UNSUPPORTED: return "unsupported";
	case TABBY_SONG_ERR_FORMAT: return "format-error";
	case TABBY_SONG_ERR_NOMEM: return "nomem";
	}
	return tabby_song_error_string(r);
}

/* A dump of only [load] and its result */
static char *result_only(int r)
{
	struct out o;

	memset(&o, 0, sizeof(o));
	pf(&o, "[load]\nresult %s\n", result_name(r));
	if (o.failed) {
		free(o.buf);
		return NULL;
	}
	return o.buf;
}

char *tabby_song_dump_song(struct tabby_song *song, const struct tabby_song_allocator *alloc,
	int *result)
{
	const tabby_song_sequence *q = song->sequence;
	const struct tabby_song_allocator *a = alloc ? alloc : tabby_song_libc_allocator();
	struct tabby_song_mem itr_mem;
	struct tabby_itr_song itr;
	struct out o;
	uint32_t i;

	if (result)
		*result = TABBY_SONG_OK;
	memset(&o, 0, sizeof(o));
	pf(&o, "[load]\nresult ok\nformat %s\nruleset %s\n",
		format_name(tabby_song_sequence_profile(q)->format),
		ruleset_name(tabby_song_sequence_profile(q)->ruleset));
	for (i = 0; i < song->omitted_count; i++)
		pf(&o, "omitted %s %lu %lu\n", tabby_song_omission_name(song->omitted[i].kind),
			(unsigned long)song->omitted[i].index, (unsigned long)song->omitted[i].bytes);
	dump_profile(&o, q);
	dump_song(&o, q);
	dump_channels(&o, q);
	dump_orders(&o, q);
	dump_patterns(&o, q);
	dump_samples(&o, song->bank);
	dump_instruments(&o, song->instruments);
	dump_midi(&o, q);
	dump_compat(&o, q);
	/* both records, whatever the import rule set: a bank can be bound by
	 * players of either */
	if (tabby_song_bank_prepare(song->bank, TABBY_SONG_RULES_IT) != TABBY_SONG_OK
	    || tabby_song_bank_prepare(song->bank, TABBY_SONG_RULES_BASS20) != TABBY_SONG_OK) {
		free(o.buf);
		if (result)
			*result = TABBY_SONG_ERR_NOMEM;
		return result_only(TABBY_SONG_ERR_NOMEM);
	}
	dump_edges(&o, song->bank);
	itr_mem.a = *a;
	itr_mem.bytes = 0;
	if (tabby_itr_derive(q, &itr_mem, &itr) != TABBY_SONG_OK) {
		free(o.buf);
		if (result)
			*result = TABBY_SONG_ERR_NOMEM;
		return result_only(TABBY_SONG_ERR_NOMEM);
	}
	dump_derive_it(&o, q, &itr);
	if (dump_derive_bass(&o, q, a) != 0) {
		tabby_itr_free(&itr);
		free(o.buf);
		if (result)
			*result = TABBY_SONG_ERR_NOMEM;
		return result_only(TABBY_SONG_ERR_NOMEM);
	}
	dump_counts(&o, q, &itr);
	dump_info(&o, q, &itr);
	tabby_itr_free(&itr);
	dump_text(&o, q);
	dump_raw(&o, q);
	if (o.unnamed) {
		free(o.buf);
		if (result)
			*result = TABBY_SONG_DUMP_UNNAMED;
		return NULL;
	}
	if (o.failed) {
		free(o.buf);
		return NULL;
	}
	return o.buf;
}

char *tabby_song_dump(const void *data, size_t size, int ruleset, int flags,
	const struct tabby_song_allocator *alloc, int *result)
{
	struct tabby_song_options opt;
	struct tabby_song song;
	char *text;
	int r;

	tabby_song_options_default(&opt);
	opt.ruleset = ruleset;
	opt.structure_only = (flags & TABBY_DUMP_STRUCTURE_ONLY) != 0;
	/* Schism tries the 15-sample MOD reading last, and the dump follows it */
	opt.untagged_mod = 1;
	opt.out_of_memory = (flags & TABBY_DUMP_PARTIAL) ? TABBY_SONG_OOM_PARTIAL : TABBY_SONG_OOM_FAIL;
	opt.allocator = alloc;
	r = tabby_song_import(data, size, &opt, &song);
	if (result)
		*result = r;
	if (r != TABBY_SONG_OK)
		return result_only(r);
	text = tabby_song_dump_song(&song, alloc, result);
	tabby_song_release(&song);
	return text;
}
