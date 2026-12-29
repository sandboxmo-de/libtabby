/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* tabby_edit_it_cell(): one IT cell written into a pattern that's staged in
 * the song's own form (SPEC-edit 3.4). The tables here propose source cells,
 * in order of preference, and the IT-rules conversion decides: the first
 * that reads back as the cell asked for, and leaves the others reading as
 * they did, is taken. A row missing from a table can only make the answer
 * TABBY_CELL_NO_SOURCE too often. */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "edit-internal.h"

#define GRID 64
#define LETTER(c) TABBY_CMD_IT_LETTER(c)
#define SET_VOLUME TABBY_CMD_XM_EFFECT(12)
#define KEY_OFF TABBY_CMD_XM_EFFECT(20)
#define ENV_POS TABBY_CMD_XM_EFFECT(21)

/* A command in whatever types the function it's in deals with */
struct cmd {
	unsigned type;
	int p;
};

/* What fills a cell's slots. A list has room for twice the 16 forms of an
 * STM's A, which is the most there are. */
struct slots {
	struct cmd c[4];
	int count;
	int kept;      /* bit s: slot s is as it was in the stored cell */
};
struct list {
	struct slots v[40];
	int count;
};

struct job {
	tabby_edit *e;
	const tabby_song_sequence *q;
	int format;                    /* MO3: MO3, with from what it was made from */
	int from;                      /* the format whose commands it has */
	uint32_t pattern, row, channel;
	struct tabby_song_cell was;    /* the stored cell */
	struct tabby_song_cell shown;  /* what it reads as in the IT form */
	struct tabby_song_cell want;
	/* for a pattern that isn't converted cell by cell: its cells, narrower
	 * than the grid, and what they read as before the change */
	struct tabby_song_pattern stored;
	struct tabby_itr_pattern before;
	int nomem;
};

/* ------------------------------------------------------------------------ */
/* Lists of slots */

static void add(struct list *l, unsigned type, int p)
{
	struct slots *s = &l->v[l->count++];

	memset(s, 0, sizeof(*s));
	s->c[0].type = type;
	s->c[0].p = p;
	s->count = 1;
}

/* One more command for the entry added last */
static void then(struct list *l, unsigned type, int p)
{
	struct slots *s = &l->v[l->count - 1];

	s->c[s->count].type = type;
	s->c[s->count++].p = p;
}

/* ------------------------------------------------------------------------ */
/* The commands of XM, MOD and MTM */

/* The XM number and parameter of an IT effect, or -1 for none that means the
 * same. MOD and MTM have 0 to 15 of them. */
static int xm_effect(int format, unsigned type, int p, int *q)
{
	/* S0 to SF as E's digit, or X's for the ones from 16 on */
	static const uint8_t special[16] = { 0, 3, 5, 4, 7, 21, 22, 23, 8, 25, 26, 6, 12, 13, 14, 15 };
	const int x = p >> 4, y = p & 15, xm = format == TABBY_SONG_FORMAT_XM, mtm = format == TABBY_SONG_FORMAT_MTM;

	*q = p;
	if (type == KEY_OFF || type == ENV_POS)
		return !xm ? -1 : type == KEY_OFF ? 20 : 21;
	switch (type) {
	case LETTER('A'): return p < (xm ? 0x20 : 0x21) ? 15 : -1;
	case LETTER('T'): return p >= (xm ? 0x20 : 0x21) ? 15 : -1;
	case LETTER('B'): return 11;
	case LETTER('C'):
		*q = p / 10 * 16 + p % 10;
		return p < 160 ? 13 : -1;
	case LETTER('D'):
		if (y == 15 && x) {
			*q = 0xA0 + x;
			return 14;
		}
		if (x == 15 && y) {
			*q = 0xB0 + y;
			return 14;
		}
		return (x && y) || p == 0xF0 || p == 0x0F || (!p && !xm) ? -1 : 10;
	case LETTER('E'):
	case LETTER('F'): {
		const int up = type == LETTER('F');

		if (x == 15) {
			*q = (up ? 0x10 : 0x20) + y;
			return xm || y ? 14 : -1;
		}
		if (x == 14) {
			*q = (up ? 0x10 : 0x20) + y;
			return xm ? 33 : -1;
		}
		return p || xm ? (up ? 1 : 2) : -1;
	}
	case LETTER('G'): return 3;
	case LETTER('H'): return 4;
	case LETTER('J'): return p ? 0 : -1;
	case LETTER('K'):
	case LETTER('L'): return x && y ? -1 : type == LETTER('K') ? 6 : 5;
	case LETTER('O'): return 9;
	case LETTER('Q'):
		if (!x && y) {
			*q = 0x90 + y;
			return 14;
		}
		return xm ? 27 : -1;
	case LETTER('R'): return 7;
	case LETTER('S'):
		*q = (special[x] & 15) << 4 | y;
		if (special[x] >= 16)
			return xm ? 33 : -1;
		return mtm && x != 2 && x != 8 && (x < 12 || x == 15) ? -1 : 14;
	case LETTER('X'): return mtm ? -1 : 8;
	}
	if (!xm)
		return -1;
	switch (type) {
	case LETTER('I'): return 29;
	case LETTER('M'): return 22;
	case LETTER('N'): return 23;
	case LETTER('P'):
		*q = x | y << 4;
		return x && y ? -1 : 25;
	case LETTER('V'):
		*q = p / 2;
		return p & 1 || p > 0x80 ? -1 : 16;
	case LETTER('W'):
		*q = (x + 1) / 2 << 4 | (y + 1) / 2;
		return (x & 1 && x != 15) || (y & 1 && y != 15) ? -1 : 17;
	case LETTER('Y'): return 34;
	case LETTER('Z'): return 35;
	}
	return -1;
}

/* The XM pan, 0..15, that reads as IT's 0..64, or -1 */
static int xm_pan(int p)
{
	int x;

	for (x = 0; x < 16; x++)
		if ((17 * x + 2) >> 2 == p)
			return x;
	return -1;
}

/* XM's volume-column tone portamento for IT's 0..9, or -1 */
static int xm_porta(int p)
{
	static const int8_t x[10] = { 0, -1, -1, -1, 1, 2, 4, 6, 8, 15 };

	return p < 10 ? x[p] : -1;
}

static void xm_volume(struct list *l, struct cmd v)
{
	const int slide = v.p >= 1 && v.p <= 9;

	switch (v.type) {
	case TABBY_CMD_IT_VOLUME:
		if (v.p <= 64)
			add(l, TABBY_CMD_XM_VOLUME, v.p);
		break;
	case TABBY_CMD_IT_PAN:
		if (xm_pan(v.p) >= 0)
			add(l, TABBY_CMD_XM_PAN, xm_pan(v.p));
		break;
	case TABBY_CMD_IT_FINE_VOLUME_UP: if (slide) add(l, TABBY_CMD_XM_FINE_VOLUME_UP, v.p); break;
	case TABBY_CMD_IT_FINE_VOLUME_DOWN: if (slide) add(l, TABBY_CMD_XM_FINE_VOLUME_DOWN, v.p); break;
	case TABBY_CMD_IT_VOLUME_SLIDE_UP: if (slide) add(l, TABBY_CMD_XM_VOLUME_SLIDE_UP, v.p); break;
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN: if (slide) add(l, TABBY_CMD_XM_VOLUME_SLIDE_DOWN, v.p); break;
	case TABBY_CMD_IT_VIBRATO_DEPTH: if (v.p <= 9) add(l, TABBY_CMD_XM_VIBRATO, v.p); break;
	case TABBY_CMD_IT_TONE_PORTAMENTO:
		if (xm_porta(v.p) >= 0)
			add(l, TABBY_CMD_XM_TONE_PORTAMENTO, xm_porta(v.p));
		break;
	case TABBY_CMD_XM_PAN_SLIDE_LEFT:
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT: if (slide) add(l, v.type, v.p); break;
	case TABBY_CMD_XM_VIBRATO_SPEED: if (v.p == 9) add(l, v.type, v.p); break;
	}
}

/* ------------------------------------------------------------------------ */
/* MO3's track commands */

static void mo3_volume(int from, struct list *l, struct cmd v)
{
	const int it = from == TABBY_SONG_FORMAT_IT, xm = from == TABBY_SONG_FORMAT_XM;
	const int slide = v.p >= 1 && v.p <= 9, p = v.p;

	if (v.type == TABBY_CMD_IT_VOLUME) {
		if (p <= 64)
			add(l, 15, p);
		return;
	}
	if (from == TABBY_SONG_FORMAT_MOD || from == TABBY_SONG_FORMAT_MTM)
		return;
	switch (v.type) {
	case TABBY_CMD_IT_PAN:
		if (it && p <= 64)
			add(l, 11, p == 64 ? 255 : 4 * p);
		else if (xm && xm_pan(p) >= 0)
			add(l, 11, 16 * xm_pan(p));
		break;
	case TABBY_CMD_IT_FINE_VOLUME_UP:
		if (xm ? slide : p <= 9)
			add(l, xm ? 21 : 48, xm ? 16 * p : p);
		break;
	case TABBY_CMD_IT_FINE_VOLUME_DOWN:
		if (xm ? slide : p <= 9)
			add(l, xm ? 21 : 48, xm ? p : 10 + p);
		break;
	case TABBY_CMD_IT_VOLUME_SLIDE_UP:
		if (xm ? slide : p <= 9)
			add(l, xm ? 20 : 48, xm ? 16 * p : 20 + p);
		break;
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN:
		if (xm ? slide : p <= 9)
			add(l, xm ? 20 : 48, xm ? p : 30 + p);
		break;
	case TABBY_CMD_IT_PITCH_DOWN: if (!xm) add(l, 49, p); break;
	case TABBY_CMD_IT_PITCH_UP: if (!xm) add(l, 50, p); break;
	case TABBY_CMD_IT_TONE_PORTAMENTO: {
		static const uint8_t speeds[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };

		if (it && p <= 9)
			add(l, 6, speeds[p]);
		else if (xm && xm_porta(p) >= 0)
			add(l, 6, 16 * xm_porta(p));
		break;
	}
	case TABBY_CMD_IT_VIBRATO_DEPTH:
		if (it || xm)
			add(l, it ? 7 : 32, p);
		break;
	case TABBY_CMD_XM_VIBRATO_SPEED: if (!xm || p == 9) add(l, 31, p); break;
	case TABBY_CMD_XM_PAN_SLIDE_LEFT: if (xm ? slide : p <= 15) add(l, 27, p); break;
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT: if (p >= 1 && p <= (xm ? 9 : 15)) add(l, 27, 16 * p); break;
	}
}

/* An effect's command, or two for K and L, which have none of their own in a
 * song made from IT or S3M */
static void mo3_effect(int from, struct list *l, struct cmd f)
{
	/* A to Z in a song made from IT or S3M */
	static const uint8_t letters[26] = {
		33, 14, 16, 34, 35, 36, 6, 7, 37, 3, 0, 0, 40, 41, 12, 42, 38, 10, 43, 44, 39, 22, 45, 11, 46, 47,
	};
	/* XM's effects from 16 on */
	static const uint8_t numbers[20] = { 22, 23, 0, 0, 24, 25, 40, 41, 0, 26, 0, 28, 0, 19, 0, 0, 0, 0, 46, 47 };
	int p = f.p, n;

	if (from == TABBY_SONG_FORMAT_IT || from == TABBY_SONG_FORMAT_S3M) {
		if (f.type == SET_VOLUME) {
			add(l, 15, p);
		} else if (f.type == KEY_OFF || f.type == ENV_POS) {
			add(l, f.type == KEY_OFF ? 24 : 25, p);
		} else if (f.type == LETTER('K') || f.type == LETTER('L')) {
			add(l, f.type == LETTER('K') ? 7 : 6, 0);
			then(l, 34, p);
		} else if (f.type >= TABBY_CMD_IT_A && f.type <= TABBY_CMD_IT_Z) {
			if (from == TABBY_SONG_FORMAT_S3M) {
				if (f.type == LETTER('C')) {
					if (p >= 160)
						return;
					p = p / 10 * 16 + p % 10;
				} else if (f.type == LETTER('V') || (f.type == LETTER('X') && p != 255)) {
					if (p & 1)
						return;
					p /= 2;
				}
			}
			add(l, letters[f.type - TABBY_CMD_IT_A], p);
		}
		return;
	}
	n = xm_effect(from, f.type, f.p, &p);
	if (n < 0) {
		/* a track can hold XM's effects from 16 on whatever it was made from */
		n = xm_effect(TABBY_SONG_FORMAT_XM, f.type, f.p, &p);
		if (n < 16)
			return;
	}
	if (n == 15 && p == 0x20 && from != TABBY_SONG_FORMAT_XM)
		add(l, 33, p);
	else if (n < 16)
		add(l, 3 + (unsigned)n, p);
	else if (n == 33 && (p >> 4 == 1 || p >> 4 == 2))
		add(l, p >> 4 == 1 ? 29 : 30, p & 15);
	else if (n < 36 && numbers[n - 16])
		add(l, numbers[n - 16], p);
}

/* All the cells of an MO3. A placeholder takes the volume column's place from
 * an effect that would go there. */
static void mo3_cells(const struct job *j, struct cmd v, struct cmd f, struct list *l)
{
	struct list vol, fx;
	int i, k;

	vol.count = fx.count = 0;
	if (v.type)
		mo3_volume(j->from, &vol, v);
	if (f.type)
		mo3_effect(j->from, &fx, f);
	if (!v.type && !f.type) {
		add(l, 0, 0);
		return;
	}
	if ((f.type && !fx.count) || (j->from == TABBY_SONG_FORMAT_MOD && v.type && f.type))
		return;
	if (!v.type) {
		l->v[l->count++] = fx.v[0];
		add(l, 52, 223);
	} else if (vol.count) {
		l->v[l->count++] = vol.v[0];
	}
	if (f.type && l->count)
		for (k = 0; k < fx.v[0].count; k++)
			then(l, fx.v[0].c[k].type, fx.v[0].c[k].p);
	if (j->from == TABBY_SONG_FORMAT_XM && f.type == LETTER('G') && f.p && !(f.p & 15)
	    && (v.type == TABBY_CMD_IT_PAN || v.type == TABBY_CMD_IT_PITCH_DOWN || v.type == TABBY_CMD_IT_PITCH_UP)) {
		/* the tone portamento goes to the volume column, which moves the other to the
		 * effect column, and IT's columns then change places */
		if (v.type == TABBY_CMD_IT_PAN)
			add(l, 11, v.p >= 64 ? 255 : 4 * v.p);
		else if (v.p <= 9)
			add(l, v.type == TABBY_CMD_IT_PITCH_DOWN ? 5 : 4, 4 * v.p);
		else
			return;
		then(l, 6, f.p);
	}
	for (i = 0; i < l->count; i++)
		for (k = 0; k < l->v[i].count; k++)
			l->v[i].c[k].type += TABBY_CMD_MO3;
}

/* ------------------------------------------------------------------------ */
/* The formats BASS doesn't play */

static void okt_effect(struct list *l, struct cmd f)
{
	const unsigned o = TABBY_CMD_OKT_FX;
	const int p = f.p, x = p >> 4, y = p & 15;

	switch (f.type) {
	case TABBY_CMD_NONE: add(l, p ? o : TABBY_CMD_NONE, p); break;
	case LETTER('A'): add(l, o + 28, p); break;
	case LETTER('B'): add(l, o + 25, p); break;
	case LETTER('D'):
		if (y == 15 && x)
			add(l, o + 31, 0x70 + x);
		else if (x == 15 && y)
			add(l, o + 31, 0x60 + y);
		else if (!x || !y)
			add(l, o + 31, y ? 0x40 + y : 0x50 + x);
		break;
	case LETTER('E'):
	case LETTER('F'): if (p >= 1 && p < 0xE0) add(l, o + (f.type == LETTER('E') ? 2 : 1), p); break;
	case LETTER('J'): if (p) add(l, o + 12, p); break;
	case LETTER('S'): if (p <= 1) add(l, o + 15, p); break;
	case TABBY_CMD_IT_NOTE_SLIDE_DOWN: if (x == 1 || x == 5) add(l, o + (x == 1 ? 13 : 21), y); break;
	case TABBY_CMD_IT_NOTE_SLIDE_UP: if (x == 1 || x == 5) add(l, o + (x == 1 ? 30 : 17), y); break;
	}
}

static void ult_effect(struct list *l, struct cmd f)
{
	/* by the letter; 0 for the ones that need more than that */
	static const uint8_t extended[16] = { 0, 0, 0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 0xC0, 0xD0, 0, 0 };
	const unsigned u = TABBY_CMD_ULT_FX;
	const int p = f.p, x = p >> 4, y = p & 15;

	switch (f.type) {
	case LETTER('A'): if (p < 0x30) add(l, u + 15, p); break;
	case LETTER('T'): if (p >= 0x30) add(l, u + 15, p); break;
	case LETTER('C'):
		/* the low digit goes up to 15 */
		if (p < 166)
			add(l, u + 13, p < 160 ? p / 10 * 16 + p % 10 : 0xF0 + p - 150);
		break;
	case LETTER('D'):
		if (y == 15 && x)
			add(l, u + 14, 0xA0 + x);
		else if (x == 15 && y)
			add(l, u + 14, 0xB0 + y);
		else if (!x || !y)
			add(l, u + 10, p);
		break;
	case LETTER('E'): add(l, u + 2, p); break;
	case LETTER('F'): add(l, u + 1, p); break;
	case LETTER('G'): if (p) add(l, u + 3, p); break;
	case LETTER('H'): add(l, u + 4, p); break;
	case LETTER('J'): if (p) add(l, u, p); break;
	case LETTER('O'):
		if (p == 255 || p % 4 == 0)
			add(l, u + 9, p == 255 ? 64 : p / 4);
		break;
	case LETTER('Q'): if (p <= 15) add(l, u + 14, 0x90 + y); break;
	case LETTER('R'): add(l, u + 7, p); break;
	case LETTER('S'): if (extended[x]) add(l, u + 14, extended[x] + y); break;
	case LETTER('X'): if (x == y) add(l, u + 11, y); break;
	}
}

/* A volume command as the effect that goes to the volume column for it */
static void ult_volume(struct list *l, struct cmd v)
{
	static const uint8_t speeds[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };
	struct cmd f;

	f.type = TABBY_CMD_NONE;
	f.p = 0;
	if (v.type == TABBY_CMD_IT_VOLUME) {
		if (v.p <= 63)
			add(l, TABBY_CMD_ULT_FX + 12, 4 * v.p);
		return;
	}
	if (v.type == TABBY_CMD_IT_PAN) {
		for (f.p = 0; f.p < 16; f.p++)
			if (17 * f.p * 64 / 255 == v.p)
				add(l, TABBY_CMD_ULT_FX + 11, f.p);
		return;
	}
	if (v.p > 9)
		return;
	switch (v.type) {
	case TABBY_CMD_IT_FINE_VOLUME_UP: f.type = LETTER('D'); f.p = 16 * v.p + 15; break;
	case TABBY_CMD_IT_FINE_VOLUME_DOWN: f.type = LETTER('D'); f.p = 0xF0 + v.p; break;
	case TABBY_CMD_IT_VOLUME_SLIDE_UP: f.type = LETTER('D'); f.p = 16 * v.p; break;
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN: f.type = LETTER('D'); f.p = v.p; break;
	case TABBY_CMD_IT_PITCH_DOWN: f.type = LETTER('E'); f.p = 4 * v.p; break;
	case TABBY_CMD_IT_PITCH_UP: f.type = LETTER('F'); f.p = 4 * v.p; break;
	case TABBY_CMD_IT_TONE_PORTAMENTO: f.type = LETTER('G'); f.p = speeds[v.p]; break;
	case TABBY_CMD_IT_VIBRATO_DEPTH: f.type = LETTER('H'); f.p = v.p; break;
	case TABBY_CMD_XM_VIBRATO_SPEED: f.type = LETTER('H'); f.p = 0x90; break;
	}
	ult_effect(l, f);
}

static void ult_cells(struct cmd v, struct cmd f, struct list *l)
{
	struct list vol, fx;
	int i;

	vol.count = fx.count = 0;
	if (v.type)
		ult_volume(&vol, v);
	if (f.type)
		ult_effect(&fx, f);
	if (!v.type && !f.type) {
		add(l, TABBY_CMD_NONE, 0);
	} else if (!f.type || !v.type) {
		const struct list *one = v.type ? &vol : &fx;

		for (i = 0; i < one->count; i++) {
			add(l, TABBY_CMD_NONE, 0);
			then(l, one->v[i].c[0].type, one->v[i].c[0].p);
		}
		/* two offsets are the high and the low byte of one */
		if (f.type == LETTER('O')) {
			add(l, TABBY_CMD_ULT_FX + 9, f.p >> 2);
			then(l, TABBY_CMD_ULT_FX + 9, (f.p & 3) * 64);
		}
	} else {
		for (i = 0; fx.count && i < vol.count; i++) {
			add(l, vol.v[i].c[0].type, vol.v[i].c[0].p);
			then(l, fx.v[0].c[0].type, fx.v[0].c[0].p);
			add(l, fx.v[0].c[0].type, fx.v[0].c[0].p);
			then(l, vol.v[i].c[0].type, vol.v[i].c[0].p);
		}
	}
}

static void stm_effect(struct list *l, struct cmd f)
{
	const int p = f.p;
	int n;

	switch (f.type) {
	case TABBY_CMD_NONE:
		add(l, p ? TABBY_CMD_STM_FX : TABBY_CMD_NONE, p);
		return;
	case LETTER('A'):
		/* the low digit counts for the tempo it sets */
		for (n = 0; p < 16 && n < 16; n++)
			add(l, TABBY_CMD_STM_FX + 1, 16 * p + n);
		return;
	case LETTER('C'):
		for (n = 0; n < 256; n++)
			if ((((n & 0xF0) * 10 + (n & 15)) & 0xFF) == p) {
				add(l, TABBY_CMD_STM_FX + 3, n);
				return;
			}
		return;
	}
	if (f.type >= LETTER('B') && f.type <= LETTER('J'))
		add(l, TABBY_CMD_STM_FX + 1 + (f.type - TABBY_CMD_IT_A), p);
}

/* A command that runs on can already show the effect, so none comes first */
static void effect_669(struct list *l, struct cmd f)
{
	const unsigned c = TABBY_CMD_669_FX;
	const int p = f.p, one = p >= 1 && p <= 15;

	add(l, TABBY_CMD_NONE, 0);
	switch (f.type) {
	case TABBY_CMD_NONE:
		add(l, c + (p > 1 ? 6 : p ? 8 : 0), p & 15);
		break;
	case LETTER('A'): if (one) add(l, c + 5, p); break;
	case LETTER('E'): if (one) add(l, c + 1, p); break;
	case LETTER('F'):
		if (one)
			add(l, c, p);
		else if (p >= 0xF0)
			add(l, c + 3, p & 15);
		break;
	case LETTER('G'): if (one) add(l, c + 2, p); break;
	case LETTER('J'): if (p && p >> 4 == (p & 15)) add(l, c + 4, p & 15); break;
	case LETTER('P'): if (p == 0xF4) add(l, c + 6, 1); break;
	case LETTER('Q'): if (one) add(l, c + 7, p); break;
	}
}

/* ------------------------------------------------------------------------ */
/* Proposals */

static void s3m_effect(struct list *l, struct cmd f)
{
	const int p = f.p;

	if (f.type == LETTER('C')) {
		if (p < 160)
			add(l, TABBY_CMD_S3M_C, p / 10 * 16 + p % 10);
	} else if (f.type == LETTER('V')) {
		if (!(p & 1))
			add(l, TABBY_CMD_S3M_V, p / 2);
	} else if (f.type == LETTER('X')) {
		if (p == 255 || !(p & 1))
			add(l, TABBY_CMD_S3M_X, p == 255 ? 0x80 : p / 2);
	} else if (f.type <= TABBY_CMD_IT_Z) {
		add(l, f.type, p);
	}
}

/* What a source command reads as when it's alone in a cell */
static struct cmd reads_alone(const struct job *j, unsigned type, int p)
{
	struct tabby_song_cell in, out;
	struct tabby_itr_cell cell;
	struct cmd r;

	memset(&in, 0, sizeof(in));
	in.type[1] = (uint16_t)type;
	in.param[1] = (uint8_t)p;
	tabby_itr_source_cell(j->q, &in, j->channel, &cell);
	tabby_itr_to_cell(&cell, &out);
	r.type = out.type[1];
	r.p = out.type[0] ? -1 : out.param[1];
	return r;
}

/* The first command from base on that the IT rules read as f, for a format whose
 * conversion looks at nothing but the cell. It has count commands with params
 * parameters each. A command reads as the same letter whatever its parameter is,
 * but for the one numbered mixed; -1 for none. */
static void find_effect(const struct job *j, struct list *l, struct cmd f, unsigned base, int count, int params, int mixed)
{
	int c, p;

	for (c = 0; c < count; c++) {
		if (c != mixed && reads_alone(j, base + (unsigned)c, 1).type != f.type)
			continue;
		for (p = 0; p < params; p++) {
			const struct cmd r = reads_alone(j, base + (unsigned)c, p);

			if (r.type == f.type && r.p == f.p) {
				add(l, base + (unsigned)c, p);
				return;
			}
		}
	}
}

/* The effect column's commands for an IT effect in a format that has one */
static void column_effect(const struct job *j, struct list *l, struct cmd f)
{
	int n, q;

	switch (j->format) {
	case TABBY_SONG_FORMAT_S3M: s3m_effect(l, f); return;
	case TABBY_SONG_FORMAT_STM: stm_effect(l, f); return;
	case TABBY_SONG_FORMAT_669: effect_669(l, f); return;
	case TABBY_SONG_FORMAT_OKT: okt_effect(l, f); return;
	case TABBY_SONG_FORMAT_PSM:
	case TABBY_SONG_FORMAT_PSM16:
		if (f.type == TABBY_CMD_NONE && !f.p)
			add(l, TABBY_CMD_NONE, 0);
		else
			find_effect(j, l, f, TABBY_CMD_PSM_FX, 0x4A, 256, -1);
		return;
	case TABBY_SONG_FORMAT_FAR:
		/* a break at the row it's on, which only FAR's pattern header has */
		if ((f.type == TABBY_CMD_NONE || f.type == LETTER('C')) && !f.p)
			add(l, f.type, 0);
		else
			find_effect(j, l, f, TABBY_CMD_FAR_FX, 16, 16, -1);
		return;
	}
	if (f.type == TABBY_CMD_NONE) {
		/* XM's effect 18 is one nothing plays */
		add(l, f.p && j->format == TABBY_SONG_FORMAT_XM ? TABBY_CMD_XM_EFFECT(18) : TABBY_CMD_NONE, f.p);
		return;
	}
	n = xm_effect(j->format, f.type, f.p, &q);
	if (n >= 0)
		add(l, (j->format == TABBY_SONG_FORMAT_XM ? TABBY_CMD_XM_FX : TABBY_CMD_MOD_FX) + (unsigned)n, q);
}

static void column_volume(const struct job *j, struct list *l, struct cmd v)
{
	if (v.type == TABBY_CMD_NONE)
		add(l, TABBY_CMD_NONE, 0);
	else if (j->format == TABBY_SONG_FORMAT_XM)
		xm_volume(l, v);
	else if (j->format == TABBY_SONG_FORMAT_PSM && v.type == TABBY_CMD_IT_VOLUME && v.p <= 64)
		add(l, TABBY_CMD_PSM_VOLUME, v.p ? 2 * v.p - 1 : 0);
	else if (j->format == TABBY_SONG_FORMAT_FAR && v.type == TABBY_CMD_IT_VOLUME && v.p <= 60)
		add(l, TABBY_CMD_FAR_VOLUME, v.p / 4);
	else if (v.p <= 64 && (v.type == TABBY_CMD_IT_VOLUME
	                       || (v.type == TABBY_CMD_IT_PAN && j->format == TABBY_SONG_FORMAT_S3M)))
		add(l, v.type, v.p);
}

/* The MDL command whose parameter's high digit says what it does */
#define MDL_SPECIAL 14

/* The effects that can end up as volume command v. Beside none or a volume, the two
 * that make a volume slide another effect. */
static const char *letters_for(struct cmd v)
{
	switch (v.type) {
	case TABBY_CMD_NONE:
	case TABBY_CMD_IT_VOLUME: return "GH";
	case TABBY_CMD_IT_PAN: return "XS";
	case TABBY_CMD_IT_FINE_VOLUME_UP:
	case TABBY_CMD_IT_FINE_VOLUME_DOWN:
	case TABBY_CMD_IT_VOLUME_SLIDE_UP:
	case TABBY_CMD_IT_VOLUME_SLIDE_DOWN: return "D";
	case TABBY_CMD_IT_PITCH_DOWN: return "E";
	case TABBY_CMD_IT_PITCH_UP: return "F";
	case TABBY_CMD_IT_TONE_PORTAMENTO: return "G";
	case TABBY_CMD_IT_VIBRATO_DEPTH:
	case TABBY_CMD_XM_VIBRATO_SPEED: return "H";
	case TABBY_CMD_XM_PAN_SLIDE_LEFT:
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT: return "P";
	}
	return "";
}

/* 1 when an MDL cell with these slots reads as the commands asked for */
static int mdl_reads(const struct job *j, const struct slots *s)
{
	struct tabby_song_cell in, out;
	struct tabby_itr_cell cell;
	int i;

	memset(&in, 0, sizeof(in));
	for (i = 0; i < 3; i++) {
		in.type[i] = (uint16_t)s->c[i].type;
		in.param[i] = (uint8_t)s->c[i].p;
	}
	in.note = j->want.note;
	tabby_itr_source_cell(j->q, &in, j->channel, &cell);
	tabby_itr_to_cell(&cell, &out);
	return out.type[0] == j->want.type[0] && out.type[1] == j->want.type[1] && out.param[1] == j->want.param[1]
		&& (!out.type[0] || out.param[0] == j->want.param[0]);
}

/* Adds an MDL cell. Digitrakker has commands 1 to 6 in the first place and 16
 * to 21 in the second, so the two change places if that reads the same. */
static void mdl_add(const struct job *j, struct list *l, struct slots s)
{
	const unsigned a = s.c[0].type, b = s.c[1].type, u = TABBY_CMD_MDL_FX;
	struct slots t = s;

	t.c[0] = s.c[1];
	t.c[1] = s.c[0];
	s.count = t.count = 3;
	l->v[l->count++] = ((a >= u + 16 && a <= u + 21) || (b >= u + 1 && b <= u + 6)) && mdl_reads(j, &t) ? t : s;
}

/* The MDL cells for v and f. The effect column's command goes in the second
 * place, and the first gets whichever command makes the cell read as asked. */
static void mdl_cells(const struct job *j, struct cmd v, struct cmd f, struct list *l)
{
	const unsigned u = TABBY_CMD_MDL_FX;
	struct slots s, t;
	struct list second;
	int i, k, n;

	memset(&s, 0, sizeof(s));
	if (v.type == TABBY_CMD_IT_VOLUME) {
		if (v.p > 64)
			return;
		s.c[2].type = TABBY_CMD_MDL_VOLUME;
		s.c[2].p = v.p == 64 ? 255 : v.p ? 4 * v.p : 1;
	}
	/* the commands that were there, with another volume */
	for (i = 0; i < 2; i++) {
		s.c[i].type = j->was.type[i];
		s.c[i].p = j->was.param[i];
	}
	if (mdl_reads(j, &s)) {
		s.count = 3;
		l->v[l->count++] = s;
	}

	if (f.type == LETTER('O')) {
		/* the offset is what the parameter in the second place reads as, whatever
		 * the command there */
		s.c[0].type = u + MDL_SPECIAL;
		s.c[0].p = 0xF0;
		for (i = 0; i < 22; i++)
			for (k = 0; k < 256; k++) {
				s.c[1].type = u + (unsigned)i;
				s.c[1].p = k;
				if (reads_alone(j, s.c[1].type, k).p == f.p && mdl_reads(j, &s)) {
					mdl_add(j, l, s);
					return;
				}
			}
	}
	second.count = 0;
	if (f.type == LETTER('O')) {
		/* in the second place it's 0, or 255 with a low digit */
		if (f.p == 0 || f.p == 255)
			add(&second, u + MDL_SPECIAL, f.p ? 0xF1 : 0xF0);
	} else if (f.type == TABBY_CMD_NONE && !f.p) {
		add(&second, TABBY_CMD_NONE, 0);
	} else {
		if (f.type == LETTER('K') || f.type == LETTER('L'))
			f.type = LETTER('D');
		find_effect(j, &second, f, u, 22, 256, MDL_SPECIAL);
	}
	for (n = 0; n < second.count; n++) {
		s.c[1] = second.v[n].c[0];
		s.c[0].type = TABBY_CMD_NONE;
		s.c[0].p = 0;
		if (mdl_reads(j, &s)) {
			mdl_add(j, l, s);
			return;
		}
		for (i = 1; i < 22; i++)
			for (k = 0; k < 256; k++) {
				const struct cmd e = reads_alone(j, u + (unsigned)i, k);

				if (e.type < LETTER('A') || e.type > LETTER('Z') || !strchr(letters_for(v), (int)(e.type - LETTER('A')) + 'A')) {
					if (i != MDL_SPECIAL)
						break;
					continue;
				}
				s.c[0].type = u + (unsigned)i;
				s.c[0].p = k;
				/* a slide after a G or H without a parameter would become part of it */
				t = s;
				t.c[0] = s.c[1];
				t.c[1] = s.c[0];
				if (mdl_reads(j, &s) || mdl_reads(j, &t)) {
					mdl_add(j, l, mdl_reads(j, &s) ? s : t);
					return;
				}
			}
	}
}

/* Every pair of the two lists, as the volume and the effect column */
static void pairs(struct list *l, const struct list *vol, const struct list *fx, int kept)
{
	int i, k;

	for (i = 0; i < vol->count; i++)
		for (k = 0; k < fx->count; k++) {
			add(l, vol->v[i].c[0].type, vol->v[i].c[0].p);
			then(l, fx->v[k].c[0].type, fx->v[k].c[0].p);
			l->v[l->count - 1].kept = kept;
		}
}

/* Everything that might do for the commands v and f, best first */
static void propose(const struct job *j, struct cmd v, struct cmd f, struct list *l)
{
	struct list vol, fx, was;
	struct slots *s = &l->v[0];
	int i;

	l->count = 1;
	memset(s, 0, sizeof(*s));
	s->count = 4;
	s->kept = 15;
	for (i = 0; i < 4; i++) {
		s->c[i].type = j->was.type[i];
		s->c[i].p = j->was.param[i];
	}
	if (j->format == TABBY_SONG_FORMAT_MDL) {
		mdl_cells(j, v, f, l);
		return;
	}
	if (j->format == TABBY_SONG_FORMAT_MO3 || j->format == TABBY_SONG_FORMAT_ULT) {
		struct list all;

		all.count = 0;
		if (j->format == TABBY_SONG_FORMAT_MO3)
			mo3_cells(j, v, f, &all);
		else
			ult_cells(v, f, &all);
		for (i = 0; i < all.count; i++)
			l->v[l->count++] = all.v[i];
		return;
	}

	vol.count = fx.count = 0;
	if (j->format == TABBY_SONG_FORMAT_MOD || j->format == TABBY_SONG_FORMAT_MTM || j->format == TABBY_SONG_FORMAT_OKT) {
		/* one command a cell, which can be a volume */
		add(&vol, TABBY_CMD_NONE, 0);
		if (v.type == TABBY_CMD_NONE)
			column_effect(j, &fx, f);
		else if (v.type == TABBY_CMD_IT_VOLUME && !f.type && !f.p && v.p <= 64)
			add(&fx, j->format == TABBY_SONG_FORMAT_OKT ? TABBY_CMD_OKT_FX + 31 : TABBY_CMD_MOD_FX + 12, v.p);
		pairs(l, &vol, &fx, 0);
		return;
	}
	column_volume(j, &vol, v);
	column_effect(j, &fx, f);
	/* FAR's full volume is a command, and its volume byte stops short of it */
	if (j->format == TABBY_SONG_FORMAT_FAR && v.type == TABBY_CMD_IT_VOLUME && v.p == 64 && !f.type && !f.p) {
		add(&vol, TABBY_CMD_NONE, 0);
		fx.count = 0;
		add(&fx, TABBY_CMD_FAR_FX + 10, 15);
	}
	was.count = 0;
	add(&was, j->was.type[1], j->was.param[1]);
	pairs(l, &vol, &was, 2);
	was.count = 0;
	add(&was, j->was.type[0], j->was.param[0]);
	pairs(l, &was, &fx, 1);
	pairs(l, &vol, &fx, 0);
}

/* The stored form of a note, in *out. 0 when the format has none. */
static int stored_note(const struct job *j, uint16_t note, uint16_t *out)
{
	/* ProTracker's periods for finetune 0, with an octave more on each side */
	static const uint16_t periods[60] = {
		1712, 1616, 1525, 1440, 1357, 1281, 1209, 1141, 1077, 1017, 961, 907,
		856, 808, 762, 720, 678, 640, 604, 570, 538, 508, 480, 453,
		428, 404, 381, 360, 339, 320, 302, 285, 269, 254, 240, 226,
		214, 202, 190, 180, 170, 160, 151, 143, 135, 127, 120, 113,
		107, 101, 95, 90, 85, 80, 76, 71, 67, 64, 60, 57,
	};

	*out = note;
	if (note == TABBY_NOTE_NONE)
		return 1;
	switch (j->format) {
	case TABBY_SONG_FORMAT_MOD:
		if (note < 22 || note > TABBY_NOTE_LAST)
			return 0;
		*out = note >= 37 && note <= 96 ? periods[note - 37]
			: (uint16_t)floor(13696.0 / sb_f64_exp2((note - 1) / 12.0) + 0.5);
		return 1;
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_FAR:
	case TABBY_SONG_FORMAT_ULT:
		return note <= TABBY_NOTE_LAST;
	case TABBY_SONG_FORMAT_STM:
	case TABBY_SONG_FORMAT_OKT:
		return note != TABBY_NOTE_OFF;
	}
	return 1;
}

/* ------------------------------------------------------------------------ */
/* Trying one */

/* The parameter of a volume command that's "none" doesn't count */
static int same_cell(const struct tabby_song_cell *a, const struct tabby_song_cell *b)
{
	return a->note == b->note && a->instrument == b->instrument && a->type[0] == b->type[0] && a->type[1] == b->type[1]
		&& (a->type[0] == TABBY_CMD_NONE || a->param[0] == b->param[0]) && a->param[1] == b->param[1];
}

/* What the stored cell c reads as in its place. 0 when it changes what
 * another place reads as, or when there's no memory. */
static int reads_as(struct job *j, const struct tabby_song_cell *c, struct tabby_song_cell *out)
{
	struct tabby_itr_pattern after;
	struct tabby_itr_cell cell;
	int alone = 1;
	size_t k, n, at;

	if (!j->stored.cells) {
		tabby_itr_source_cell(j->q, c, j->channel, &cell);
		tabby_itr_to_cell(&cell, out);
		return 1;
	}
	j->stored.cells[(size_t)j->row * j->stored.width + j->channel] = *c;
	if (tabby_itr_derive_stored(j->q, j->pattern, &j->stored, &j->e->mem, &after) != 0) {
		j->nomem = 1;
		return 0;
	}
	at = (size_t)j->row * after.width + j->channel;
	tabby_itr_to_cell(&after.cells[at], out);
	if (j->before.cells) {
		/* an MTM's break can be past the channels it had */
		n = (size_t)after.rows * after.width;
		alone = after.rows == j->before.rows && after.width == j->before.width;
		for (k = 0; alone && k < n; k++)
			alone = k == at || memcmp(&after.cells[k], &j->before.cells[k], sizeof(after.cells[k])) == 0;
		tabby_itr_free_pattern(&j->e->mem, &after);
	} else {
		j->before = after;
	}
	return alone;
}

/* The commands BASS has something for */
static void bass_commands(struct tabby_bass_cell *c)
{
	int i, n = 0;

	for (i = 0; i < c->count; i++)
		if (c->cmd[i] <= 50 || c->cmd[i] == TABBY_BASS_SURROUND) {
			c->cmd[n] = c->cmd[i];
			c->param[n++] = c->param[i];
		}
	c->count = (uint8_t)n;
}

static int same_commands(const struct tabby_bass_cell *a, const struct tabby_bass_cell *b)
{
	int i;

	if (a->count != b->count)
		return 0;
	for (i = 0; i < a->count; i++)
		if (a->cmd[i] != b->cmd[i] || a->param[i] != b->param[i])
			return 0;
	return 1;
}

/* The note, and none for a number that BASS doesn't play. In an MO3 not made from an XM it plays them
 * or stops the voice. */
static int bass_note(const struct job *j, const struct tabby_bass_cell *c)
{
	if (j->format == TABBY_SONG_FORMAT_MO3 && j->from != TABBY_SONG_FORMAT_XM)
		return c->note;
	return c->note > TABBY_NOTE_LAST && c->note != TABBY_BASS_NOTE_OFF && c->note != TABBY_BASS_NOTE_CUT ? 0 : c->note;
}

/* 1 when BASS plays something else for c than for the IT cell. The parts
 * that were in the song before count as right, but for a high note. */
static int differs(const struct job *j, const struct tabby_song_cell *c, int note_kept, int ins_kept, int kept)
{
	const unsigned bass = 1u << TABBY_SONG_RULES_BASS20 | 1u << TABBY_SONG_RULES_BASS18;
	struct tabby_song_cell a = *c, b = j->want, x;
	struct tabby_bass_cell from_a, from_b;
	struct tabby_bass_kind kind;
	struct tabby_itr_cell alone;
	int i;

	if (!(tabby_song_sequence_rulesets(j->q) & bass))
		return 0;
	/* an MO3's high note that the IT form can't show: BASS still plays it */
	if (j->format == TABBY_SONG_FORMAT_MO3 && c->note > TABBY_NOTE_LAST && c->note < 0xFF00)
		return 1;
	tabby_bass_kind_of(j->q, &kind);
	tabby_bass_source_cell(&kind, &a, &from_a);
	tabby_bass_note_cell(&kind, &b, &from_b);
	/* a MOD's lowest and highest periods come out as numbers near those of the off and the cut */
	if (j->format == TABBY_SONG_FORMAT_MOD && from_a.note > TABBY_NOTE_LAST)
		from_a.note = 0;
	if ((!note_kept && bass_note(j, &from_a) != bass_note(j, &from_b)) || (!ins_kept && from_a.instrument != from_b.instrument))
		return 1;
	bass_commands(&from_a);
	bass_commands(&from_b);
	if (kept == 15 || same_commands(&from_a, &from_b))
		return 0;
	if (!kept)
		return 1;
	/* One command is new: the comparison leaves out the other, in whichever of IT's
	 * columns it reads as, since the conversion moves commands */
	i = kept == 1 ? 0 : 1;
	a.type[i] = TABBY_CMD_NONE;
	a.param[i] = 0;
	tabby_bass_source_cell(&kind, &a, &from_a);
	bass_commands(&from_a);
	tabby_itr_source_cell(j->q, &a, j->channel, &alone);
	tabby_itr_to_cell(&alone, &x);
	if (x.type[0] == b.type[0] && x.type[1] == b.type[1])
		return !same_commands(&from_a, &from_b);
	for (i = 0; i < 2; i++) {
		x = b;
		if (x.type[i] == TABBY_CMD_NONE)
			continue;
		x.type[i] = TABBY_CMD_NONE;
		tabby_bass_note_cell(&kind, &x, &from_b);
		bass_commands(&from_b);
		if (same_commands(&from_a, &from_b))
			return 0;
	}
	return 1;
}

/* Looks for a source cell for j->want. Returns a TABBY_CELL_* value, with
 * the cell in *out for the first two. */
static int search(struct job *j, struct tabby_song_cell *out)
{
	struct cmd v, f;
	struct list l;
	uint16_t notes[2], instruments[2];
	int nnotes = 0, nins = 0, note_kept, ins_kept, i, k, n, m;

	v.type = j->want.type[0];
	v.p = j->want.param[0];
	f.type = j->want.type[1];
	f.p = j->want.param[1];
	propose(j, v, f, &l);
	/* what's there comes first here too, if it reads as the one asked for */
	note_kept = j->shown.note == j->want.note;
	ins_kept = j->shown.instrument == j->want.instrument;
	if (note_kept)
		notes[nnotes++] = j->was.note;
	if (stored_note(j, j->want.note, &notes[nnotes]))
		nnotes++;
	if (ins_kept)
		instruments[nins++] = j->was.instrument;
	instruments[nins++] = j->want.instrument;

	if (j->format == TABBY_SONG_FORMAT_OKT && j->want.note == TABBY_NOTE_OFF && !v.type && !f.type && !f.p) {
		/* the note off is a command */
		struct slots *s = &l.v[l.count];

		add(&l, TABBY_CMD_NONE, 0);
		then(&l, TABBY_CMD_OKT_FX + 27, 0);
		s->kept = 0;
		notes[nnotes++] = TABBY_NOTE_NONE;
	}
	for (i = 0; i < l.count; i++)
		for (n = 0; n < nnotes; n++)
			for (m = 0; m < nins; m++) {
				struct tabby_song_cell c, read;

				memset(&c, 0, sizeof(c));
				c.note = notes[n];
				c.instrument = instruments[m];
				for (k = 0; k < l.v[i].count; k++) {
					c.type[k] = (uint16_t)l.v[i].c[k].type;
					c.param[k] = (uint8_t)l.v[i].c[k].p;
				}
				if (!tabby_song_cell_ok(&c, j->format, j->from, TABBY_FORM_SOURCE))
					continue;
				if (!reads_as(j, &c, &read)) {
					if (j->nomem)
						return TABBY_SONG_ERR_NOMEM;
					continue;
				}
				if (!same_cell(&read, &j->want))
					continue;
				*out = c;
				return differs(j, &c, note_kept && !n, ins_kept && !m, l.v[i].kept) ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME;
			}
	return TABBY_CELL_NO_SOURCE;
}

/* ------------------------------------------------------------------------ */

/* Copies the pattern for a format whose conversion looks past the cell */
static int copy_pattern(struct job *j, const struct tabby_staged_pattern *s)
{
	const uint32_t width = j->format == TABBY_SONG_FORMAT_MTM ? 32 : j->format == TABBY_SONG_FORMAT_669 ? 8 : 4;
	uint32_t r;

	if (j->format != TABBY_SONG_FORMAT_669 && j->format != TABBY_SONG_FORMAT_STM
	    && !(j->format == TABBY_SONG_FORMAT_MTM && tabby_itr_mtm_break_row(j->q, j->pattern, s->rows) == (int)j->row))
		return 0;
	j->stored.rows = (int32_t)s->rows;
	j->stored.width = width;
	j->stored.form = TABBY_FORM_SOURCE;
	j->stored.edited = 1;
	j->stored.cells = (struct tabby_song_cell *)tabby_song_mem_alloc(&j->e->mem, sizeof(*s->grid) * s->rows * width);
	if (!j->stored.cells)
		return -1;
	for (r = 0; r < s->rows; r++)
		memcpy(j->stored.cells + (size_t)r * width, s->grid + (size_t)r * GRID, sizeof(*s->grid) * width);
	return 0;
}

/* 1 for a cell with something in it on a channel that BASS leaves out, by the channel's muted flag
 * as this edit has it */
static int on_silent_channel(const tabby_edit *e, uint32_t channel, const struct tabby_song_cell *it)
{
	const unsigned bass = 1u << TABBY_SONG_RULES_BASS20 | 1u << TABBY_SONG_RULES_BASS18;
	struct tabby_song_channel ch = e->q->channels[channel];

	if (tabby_song_cell_empty(it) || !(tabby_song_sequence_rulesets(e->q) & bass))
		return 0;
	if (e->song)
		tabby_edit_new_channel(e->q, (int)channel, &e->song->channels[channel], &ch);
	return tabby_bass_stays_off(e->q, &ch, channel);
}

int tabby_edit_it_cell(tabby_edit *e, uint32_t pattern, uint32_t row, uint32_t channel, const struct tabby_song_cell *it)
{
	struct tabby_staged_pattern *s;
	struct tabby_song_cell *place, out;
	struct job j;
	int r;

	if (!e || !it)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	s = tabby_edit_find_pattern(e, pattern);
	if (!s || s->removed || !s->grid || row >= s->rows || channel >= GRID
	    || !tabby_song_cell_ok(it, e->q->profile.format, e->q->profile.made_from, TABBY_FORM_IT))
		return TABBY_SONG_ERR_ARGUMENT;
	place = &s->grid[(size_t)row * GRID + channel];
	if (s->form == TABBY_FORM_IT || e->q->profile.format == TABBY_SONG_FORMAT_IT) {
		*place = *it;
		return on_silent_channel(e, channel, it) ? TABBY_CELL_DIFFERS : TABBY_CELL_SAME;
	}

	memset(&j, 0, sizeof(j));
	j.e = e;
	j.q = e->q;
	j.format = e->q->profile.format;
	j.from = j.format == TABBY_SONG_FORMAT_MO3 ? e->q->profile.made_from : j.format;
	j.pattern = pattern;
	j.row = row;
	j.channel = channel;
	j.was = *place;
	j.want = *it;
	if (j.want.type[0] == TABBY_CMD_NONE)
		j.want.param[0] = 0;
	if (channel >= tabby_edit_source_channels(j.format)) {
		if (it->type[1] == TABBY_CMD_NONE)
			j.want.param[1] = 0;
		if (!tabby_song_cell_empty(&j.want))
			return TABBY_CELL_NO_SOURCE;
		*place = j.want;
		return TABBY_CELL_SAME;
	}
	if (copy_pattern(&j, s) != 0)
		return TABBY_SONG_ERR_NOMEM;
	reads_as(&j, &j.was, &j.shown);
	r = j.nomem ? TABBY_SONG_ERR_NOMEM : search(&j, &out);
	if (r == TABBY_CELL_NO_SOURCE && it->type[1] == TABBY_CMD_NONE && it->param[1]) {
		/* without the parameter of an effect that isn't there */
		j.want.param[1] = 0;
		r = search(&j, &out);
	}
	if (j.before.cells)
		tabby_itr_free_pattern(&e->mem, &j.before);
	if (j.stored.cells)
		tabby_song_mem_free(&e->mem, j.stored.cells, sizeof(*s->grid) * s->rows * j.stored.width);
	if (r == TABBY_CELL_SAME || r == TABBY_CELL_DIFFERS)
		*place = out;
	return r == TABBY_CELL_SAME && on_silent_channel(e, channel, &j.want) ? TABBY_CELL_DIFFERS : r;
}
