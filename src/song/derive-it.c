/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the IT-rules player derives at start (SPEC-song 14.1): the IT-rules
 * form of the cells, the IT-rules order list and the restart rewrite of
 * 14.3. The module API's counts (SPEC-song 15) are computed on this form.
 * IT content needs no conversion; the other formats convert here, each by
 * its importer spec. An edit updates the form a pattern at a time
 * (SPEC-edit 2.3). */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "song-internal.h"

static int imin(int a, int b)
{
	return a < b ? a : b;
}

/* ------------------------------------------------------------------------ */
/* XM cells (SPEC-load-xm 10.2 to 10.5) */

/* A command on the effect-column scale while the two columns are worked
 * out: c is a TABBY_ITR_FX_* type */
struct cmd {
	int c, p;
};

#define FX(letter) (TABBY_ITR_FX_A + ((letter) - 'A'))

/* The XM effect (e, q) as an IT-rules effect (10.3) */
static struct cmd xm_effect(int e, int q)
{
	struct cmd r;
	const int x = q >> 4, y = q & 15;

	r.c = TABBY_ITR_FX_NONE;
	r.p = q;
	if (e == 14 && q == 0x90) {
		r.p = 0;
		return r;
	}
	switch (e) {
	case 0:
		if (q != 0)
			r.c = FX('J');
		break;
	case 1: r.c = FX('F'); break;
	case 2: r.c = FX('E'); break;
	case 3: r.c = FX('G'); break;
	case 4: r.c = FX('H'); break;
	case 7: r.c = FX('R'); break;
	case 8: r.c = FX('X'); break;
	case 9: r.c = FX('O'); break;
	case 11: r.c = FX('B'); break;
	case 5:
	case 6:
		r.c = e == 5 ? FX('L') : FX('K');
		r.p = (q & 0xF0) ? (q & 0xF0) : q;
		break;
	case 10:
		r.c = FX('D');
		r.p = (q & 0xF0) ? (q & 0xF0) : (q & 0x0F);
		if (r.p == 0xF0)
			r.p = 0xE0;
		else if (r.p == 0x0F)
			r.p = 0x0E;
		break;
	case 12: r.c = TABBY_ITR_FX_SET_VOLUME; break;
	case 13:
		r.c = FX('C');
		r.p = (x * 10 + y) & 0xFF;
		break;
	case 14:
		switch (x) {
		case 1: r.c = FX('F'); r.p = 0xF0 | y; break;
		case 2: r.c = FX('E'); r.p = 0xF0 | y; break;
		case 3: r.c = FX('S'); r.p = 0x10 | y; break;
		case 4: r.c = FX('S'); r.p = 0x30 | y; break;
		case 5: r.c = FX('S'); r.p = 0x20 | y; break;
		case 6: r.c = FX('S'); r.p = 0xB0 | y; break;
		case 7: r.c = FX('S'); r.p = 0x40 | y; break;
		case 9: r.c = FX('Q'); r.p = y; break;
		case 10: r.c = FX('D'); r.p = y ? ((y * 16) | 15) : 0; break;
		case 11: r.c = FX('D'); r.p = y ? (0xF0 | imin(y, 14)) : 0; break;
		default: r.c = FX('S'); break;
		}
		break;
	case 15: r.c = q < 0x20 ? FX('A') : FX('T'); break;
	case 16: r.c = FX('V'); r.p = imin(q * 2, 0x80); break;
	case 17:
		r.c = FX('W');
		r.p = imin((q & 0xF0) * 2, 0xF0) | imin((q & 15) * 2, 15);
		break;
	case 20: r.c = TABBY_ITR_FX_KEY_OFF; break;
	case 21: r.c = TABBY_ITR_FX_ENV_POS; break;
	case 22: r.c = FX('M'); break;
	case 23: r.c = FX('N'); break;
	case 25:
		r.c = FX('P');
		r.p = (q & 0xF0) ? (q >> 4) : ((q & 15) * 16);
		break;
	case 27: r.c = FX('Q'); break;
	case 29: r.c = FX('I'); break;
	case 34: r.c = FX('Y'); break;
	case 35: r.c = FX('Z'); break;
	case 33:
		switch (x) {
		case 1: r.c = FX('F'); r.p = 0xE0 | y; break;
		case 2: r.c = FX('E'); r.p = 0xE0 | y; break;
		case 5: case 6: case 7: case 9: case 10: r.c = FX('S'); break;
		default: r.p = 0; break;
		}
		break;
	default:
		break;   /* none, the parameter kept */
	}
	return r;
}

/* The XM volume column as a command on the effect-column scale (10.2 step 4) */
static struct cmd xm_volume(unsigned type, int x)
{
	struct cmd r;

	r.c = TABBY_ITR_FX_NONE;
	r.p = 0;
	switch (type) {
	case TABBY_CMD_XM_VOLUME: r.c = TABBY_ITR_FX_SET_VOLUME; r.p = x; break;
	case TABBY_CMD_XM_VOLUME_SLIDE_DOWN:
		if (x) { r.c = FX('D'); r.p = x; }
		break;
	case TABBY_CMD_XM_VOLUME_SLIDE_UP:
		if (x) { r.c = FX('D'); r.p = x * 16; }
		break;
	case TABBY_CMD_XM_FINE_VOLUME_DOWN:
		if (x) { r.c = FX('D'); r.p = x == 15 ? 0xFE : (0xF0 | x); }
		break;
	case TABBY_CMD_XM_FINE_VOLUME_UP:
		if (x) { r.c = FX('D'); r.p = x * 16 + 15; }
		break;
	case TABBY_CMD_XM_VIBRATO_SPEED: r.c = FX('H'); r.p = x * 16; break;
	case TABBY_CMD_XM_VIBRATO: r.c = FX('H'); r.p = x; break;
	case TABBY_CMD_XM_PAN: r.c = FX('S'); r.p = 0x80 | x; break;
	case TABBY_CMD_XM_PAN_SLIDE_LEFT:
		r.c = x ? FX('P') : FX('S');
		r.p = x ? x * 16 : 0x80;
		break;
	case TABBY_CMD_XM_PAN_SLIDE_RIGHT:
		if (x) { r.c = FX('P'); r.p = x; }
		break;
	case TABBY_CMD_XM_TONE_PORTAMENTO: r.c = FX('G'); r.p = x * 16; break;
	default: break;
	}
	return r;
}

/* Tries to turn the command in the volume column into an IT-rules volume
 * command (10.4). 1 with *vt and *vp on success. A pan slide that doesn't
 * fit changes the column on its way out: Schism stores it as its volume
 * command, whose number reads as X (left) or O (right) in the effect
 * column. */
static int fit(struct cmd *col, int forced, int *vt, int *vp)
{
	static const int speeds[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };
	const int p = col->p;
	int i, d, s, v;

	switch (col->c) {
	case TABBY_ITR_FX_NONE:
		*vt = TABBY_ITR_VOL_NONE;
		*vp = p;
		return 1;
	case TABBY_ITR_FX_SET_VOLUME:
		*vt = TABBY_ITR_VOL_VOLUME;
		*vp = imin(p, 64);
		return 1;
	case FX('F'):
	case FX('E'):
		if (!forced && ((p & 3) || p > 39))
			return 0;
		*vt = col->c == FX('F') ? TABBY_ITR_VOL_PITCH_UP : TABBY_ITR_VOL_PITCH_DOWN;
		*vp = imin(p / 4, 9);
		return 1;
	case FX('G'):
		*vt = TABBY_ITR_VOL_TONE_PORTAMENTO;
		if (p >= 0xF0) {
			*vp = 9;
			return 1;
		}
		for (i = 0; i < 10; i++)
			if (forced ? speeds[i] >= p : speeds[i] == p) {
				*vp = i;
				return 1;
			}
		return 0;
	case FX('H'):
		d = p & 15;
		s = p & 0xF0;
		if (!forced && s && d)
			return 0;
		if (s) {
			if (!forced)
				return 0;
			*vt = TABBY_ITR_VOL_VIBRATO_SPEED;
			*vp = 9;
			return 1;
		}
		if (d || forced) {
			if (!forced && d > 9)
				return 0;
			*vt = TABBY_ITR_VOL_VIBRATO_DEPTH;
			*vp = imin(d, 9);
			return 1;
		}
		return 0;
	case FX('U'):
		if (!forced && p != 0)
			return 0;
		*vt = TABBY_ITR_VOL_VIBRATO_DEPTH;
		*vp = 0;
		return 1;
	case FX('X'):
		*vt = TABBY_ITR_VOL_PAN;
		*vp = imin(64, p * 64 / 255);
		return 1;
	case FX('D'):
		if (p == 0)
			return 0;
		if ((p & 15) == 0) {
			*vt = TABBY_ITR_VOL_SLIDE_UP;
			v = p >> 4;
		} else if ((p & 0xF0) == 0) {
			*vt = TABBY_ITR_VOL_SLIDE_DOWN;
			v = p;
		} else if ((p & 15) == 15) {
			*vt = TABBY_ITR_VOL_FINE_UP;
			v = p >> 4;
		} else if ((p & 0xF0) == 0xF0) {
			*vt = TABBY_ITR_VOL_FINE_DOWN;
			v = p & 15;
		} else {
			return 0;
		}
		if (!forced && v > 9)
			return 0;
		*vp = imin(v, 9);
		return 1;
	case FX('S'):
		if ((p >> 4) == 8) {
			const int x = p & 15;

			*vt = TABBY_ITR_VOL_PAN;
			*vp = ((x * 16 + x) + 2) >> 2;
			return 1;
		}
		if ((p >> 4) == 0 || (p >> 4) == 1 || (p >> 4) == 2 || (p >> 4) == 15) {
			if (!forced)
				return 0;
			*vt = TABBY_ITR_VOL_NONE;
			*vp = 0;
			return 1;
		}
		return 0;
	case FX('P'):
		if ((p & 0xF0) == 0) {
			if ((p & 15) < 10) {
				*vt = TABBY_ITR_VOL_PAN_SLIDE_RIGHT;
				*vp = p & 15;
				return 1;
			}
			col->c = FX('O');
			col->p = p & 15;
			return 0;
		}
		if ((p & 15) == 0) {
			if ((p >> 4) < 10) {
				*vt = TABBY_ITR_VOL_PAN_SLIDE_LEFT;
				*vp = p >> 4;
				return 1;
			}
			col->c = FX('X');
			col->p = p >> 4;
			return 0;
		}
		return 0;
	default:
		return 0;
	}
}

/* Higher keeps the effect column when the two can't share (10.5) */
static int rank(int c)
{
	static const char order[] = "CBATVWMNLGJQIO";
	const char *s;

	if (c >= TABBY_ITR_FX_A && c <= TABBY_ITR_FX_Z) {
		const char letter = (char)('A' + (c - TABBY_ITR_FX_A));

		s = strchr(order, letter);
		if (s)
			return 100 - (int)(s - order);
		switch (letter) {
		case 'K': return 84;
		case 'D': return 83;
		case 'E': return 82;
		case 'F': return 81;
		case 'X': return 78;
		case 'P': return 77;
		case 'Z': return 76;
		case 'S': return 75;
		case 'Y': return 74;
		case 'H': return 73;
		case 'U': return 72;
		case 'R': return 71;
		}
		return 0;
	}
	switch (c) {
	case TABBY_ITR_FX_SET_VOLUME: return 85;
	case TABBY_ITR_FX_NOTE_SLIDE_DOWN: return 80;
	case TABBY_ITR_FX_NOTE_SLIDE_UP: return 79;
	case TABBY_ITR_FX_KEY_OFF: return 70;
	case TABBY_ITR_FX_ENV_POS: return 69;
	}
	return 0;
}

static void swap(struct cmd *a, struct cmd *b)
{
	struct cmd t = *a;

	*a = *b;
	*b = t;
}

/* Puts two commands into a cell, v into the volume column and e into the
 * effect column, or the other way round if only that fits. When neither does,
 * the one that ranks lower is lost (10.2, steps 8 and 9). */
static void place(struct cmd v, struct cmd e, struct tabby_itr_cell *out, int *dropped)
{
	int attempt, vt = TABBY_ITR_VOL_NONE, vp = 0;

	for (attempt = 0; attempt < 4; attempt++) {
		if (fit(&v, attempt >= 2, &vt, &vp))
			break;
		swap(&e, &v);
	}
	if (attempt == 4) {
		if (rank(v.c) > rank(e.c))
			e = v;
		vt = TABBY_ITR_VOL_NONE;
		vp = 0;
		if (dropped)
			(*dropped)++;
	}
	out->vt = (uint8_t)vt;
	out->vp = (uint8_t)vp;
	out->ft = (uint8_t)e.c;
	out->fp = (uint8_t)e.p;
}

void tabby_itr_xm_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out, int *dropped)
{
	struct cmd e, v;
	int note = in->note, ins = in->instrument;

	memset(out, 0, sizeof(*out));
	/* 1 */
	if (note == TABBY_NOTE_OFF)
		ins = 0;
	/* 2 */
	e.c = TABBY_ITR_FX_NONE;
	e.p = 0;
	if (in->type[1] >= TABBY_CMD_XM_FX && in->type[1] <= TABBY_CMD_XM_FX + 255)
		e = xm_effect((int)(in->type[1] - TABBY_CMD_XM_FX), in->param[1]);
	/* 3 */
	if (ins == 255)
		ins = 0;
	/* 4 */
	v = xm_volume(in->type[0], in->param[0]);
	/* 5 */
	if (e.c == TABBY_ITR_FX_KEY_OFF && e.p == 0) {
		note = TABBY_NOTE_NONE;
		ins = 0;
	} else if (note == TABBY_NOTE_OFF && e.c == FX('S') && e.p >= 0xD0 && e.p <= 0xDF) {
		note = TABBY_NOTE_NONE;
		ins = 0;
	}
	/* 6 */
	if (e.c == TABBY_ITR_FX_NONE && v.c != TABBY_ITR_FX_NONE) {
		swap(&e, &v);
	} else if (e.c == v.c) {
		v.c = TABBY_ITR_FX_NONE;
		v.p = 0;
	}
	/* 7 */
	if (e.c == TABBY_ITR_FX_SET_VOLUME)
		swap(&e, &v);
	/* 8, 9 */
	place(v, e, out, dropped);
	out->note = (uint16_t)note;
	out->instrument = (uint16_t)ins;
}

/* ------------------------------------------------------------------------ */
/* IT cells, and cells in the IT form: the stored cell, renamed */

/* The commands the IT-rules form has and IT has no letter for, with the
 * types that store them in the IT form */
static const struct { uint8_t itr; uint16_t stored; } it_form_volume[] = {
	{ TABBY_ITR_VOL_VIBRATO_SPEED, TABBY_CMD_XM_VIBRATO_SPEED },
	{ TABBY_ITR_VOL_PAN_SLIDE_LEFT, TABBY_CMD_XM_PAN_SLIDE_LEFT },
	{ TABBY_ITR_VOL_PAN_SLIDE_RIGHT, TABBY_CMD_XM_PAN_SLIDE_RIGHT },
}, it_form_effect[] = {
	{ TABBY_ITR_FX_SET_VOLUME, TABBY_CMD_XM_EFFECT(12) },
	{ TABBY_ITR_FX_KEY_OFF, TABBY_CMD_XM_EFFECT(20) },
	{ TABBY_ITR_FX_ENV_POS, TABBY_CMD_XM_EFFECT(21) },
	{ TABBY_ITR_FX_NOTE_SLIDE_UP, TABBY_CMD_IT_NOTE_SLIDE_UP },
	{ TABBY_ITR_FX_NOTE_SLIDE_DOWN, TABBY_CMD_IT_NOTE_SLIDE_DOWN },
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

void tabby_itr_it_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	size_t i;

	out->note = in->note;
	out->instrument = in->instrument;
	out->vt = in->type[0] >= TABBY_CMD_IT_VOLUME && in->type[0] <= TABBY_CMD_IT_VIBRATO_DEPTH
		? (uint8_t)in->type[0] : 0;
	out->vp = in->param[0];
	out->ft = in->type[1] >= TABBY_CMD_IT_A && in->type[1] <= TABBY_CMD_IT_Z
		? (uint8_t)(TABBY_ITR_FX_A + (in->type[1] - TABBY_CMD_IT_A)) : 0;
	out->fp = in->param[1];
	for (i = 0; i < COUNT(it_form_volume); i++)
		if (in->type[0] == it_form_volume[i].stored)
			out->vt = it_form_volume[i].itr;
	for (i = 0; i < COUNT(it_form_effect); i++)
		if (in->type[1] == it_form_effect[i].stored)
			out->ft = it_form_effect[i].itr;
}

void tabby_itr_to_cell(const struct tabby_itr_cell *in, struct tabby_song_cell *out)
{
	size_t i;

	memset(out, 0, sizeof(*out));
	/* the IT rules play the ignored note as a fade */
	out->note = in->note == TABBY_NOTE_IGNORED ? TABBY_NOTE_FADE : in->note;
	out->instrument = in->instrument;
	if (in->vt <= TABBY_ITR_VOL_VIBRATO_DEPTH)
		out->type[0] = in->vt;
	if (in->ft >= TABBY_ITR_FX_A && in->ft <= TABBY_ITR_FX_Z)
		out->type[1] = (uint16_t)(TABBY_CMD_IT_A + (in->ft - TABBY_ITR_FX_A));
	for (i = 0; i < COUNT(it_form_volume); i++)
		if (in->vt == it_form_volume[i].itr)
			out->type[0] = it_form_volume[i].stored;
	for (i = 0; i < COUNT(it_form_effect); i++)
		if (in->ft == it_form_effect[i].itr)
			out->type[1] = it_form_effect[i].stored;
	out->param[0] = in->vp;
	out->param[1] = in->fp;
}

/* ------------------------------------------------------------------------ */
/* MOD cells (SPEC-load-mod 6.3) */

uint16_t tabby_mod_it_note(uint32_t period)
{
	double n;

	if (period < 14)
		return TABBY_NOTE_NONE;
	n = 12.0 * sb_f64_log2(13696.0 / (double)period);
	n = n >= 0 ? floor(n + 0.5) : ceil(n - 0.5);
	return (uint16_t)((int)n + 1);
}

void tabby_itr_mod_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	struct cmd e;
	int q = in->param[1], n;

	memset(out, 0, sizeof(*out));
	out->note = tabby_mod_it_note(in->note);
	out->instrument = in->instrument;
	if (in->type[1] < TABBY_CMD_MOD_FX || in->type[1] > TABBY_CMD_MOD_FX + 15) {
		out->fp = (uint8_t)q;
		return;
	}
	n = (int)(in->type[1] - TABBY_CMD_MOD_FX);
	/* MOD's no-op strip: 1, 2 and A with 0, and E1x, E2x, EAx, EBx with x 0 */
	if ((q == 0 && (n == 1 || n == 2 || n == 10))
	    || (n == 14 && (q & 15) == 0 && ((q >> 4) == 1 || (q >> 4) == 2 || (q >> 4) == 10 || (q >> 4) == 11)))
		return;
	if (n == 12) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)imin(q, 64);
		return;
	}
	e = xm_effect(n, q);
	if (n == 15)
		e.c = q < 0x21 ? FX('A') : FX('T');
	out->ft = (uint8_t)e.c;
	out->fp = (uint8_t)e.p;
}

/* ------------------------------------------------------------------------ */
/* MTM cells (SPEC-load-mtm 7) */

/* The ProTracker effect (e, q) as MultiTracker means it: a volume slide with
 * an upward part keeps only that, and the pan effect and six of the extended
 * ones do nothing */
static void mtm_effect(int *e, int *q)
{
	const int x = *q >> 4;

	if (*e == 10 && x)
		*q &= 0xF0;
	if (*e == 8 || (*e == 14 && (x == 0 || x == 3 || x == 4 || x == 6 || x == 7 || x == 15)))
		*e = *q = 0;
}

static void mtm_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	struct tabby_song_cell mod = *in;

	mod.note = 0;    /* a MOD's is a period */
	if (in->type[1] >= TABBY_CMD_MOD_FX && in->type[1] <= TABBY_CMD_MOD_FX + 15) {
		int e = in->type[1] - TABBY_CMD_MOD_FX, q = in->param[1];

		mtm_effect(&e, &q);
		mod.type[1] = (uint16_t)(e || q ? TABBY_CMD_MOD_FX + e : TABBY_CMD_NONE);
		mod.param[1] = (uint8_t)q;
	}
	tabby_itr_mod_cell(&mod, out);
	out->note = in->note;
}

/* ------------------------------------------------------------------------ */
/* OKT cells (SPEC-load-okt 6) */

/* Oktalyzer's volume command: a volume up to 0x40, then slides by range */
static void okt_volume(int p, struct tabby_itr_cell *out)
{
	const int y = p & 15, up = imin(y, 14) * 16 + 15, down = 0xF0 + imin(y, 14);

	if (p <= 0x40) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)p;
	} else if (p < 0x80) {
		out->ft = FX('D');
		out->fp = (uint8_t)(p < 0x50 ? y : p < 0x60 ? 16 * y : p < 0x70 ? down : up);
	}
}

static void okt_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	const int p = in->param[1];
	int ft = TABBY_ITR_FX_NONE, fp = p, n = 0;

	memset(out, 0, sizeof(*out));
	out->note = in->note;
	out->instrument = in->instrument;
	if (in->type[1] >= TABBY_CMD_OKT_FX && in->type[1] <= TABBY_CMD_OKT_FX + 255)
		n = in->type[1] - TABBY_CMD_OKT_FX;
	switch (n) {
	case 0:
		break;
	case 1:
	case 2:
		if (p)
			ft = n == 1 ? FX('F') : FX('E');
		fp = imin(p, 0xDF);    /* from 0xE0 on it would be a fine slide */
		break;
	case 12:
		if (p)
			ft = FX('J');
		break;
	case 13:
	case 17:
	case 21:
	case 30:
		/* D and U on each tick, L and H once */
		if (p) {
			ft = n == 13 || n == 21 ? TABBY_ITR_FX_NOTE_SLIDE_DOWN : TABBY_ITR_FX_NOTE_SLIDE_UP;
			fp = (n == 13 || n == 30 ? 0x10 : 0x50) + imin(p, 15);
		}
		break;
	case 15:
		ft = FX('S');
		fp = p != 0;
		break;
	case 25:
		ft = FX('B');
		break;
	case 27:
		memset(out, 0, sizeof(*out));
		out->note = TABBY_NOTE_OFF;
		return;
	case 28:
		ft = FX('A');
		break;
	case 31:
		okt_volume(p, out);
		return;
	default:
		ft = TABBY_ITR_FX_NOOP;
		break;
	}
	out->ft = (uint8_t)ft;
	out->fp = (uint8_t)fp;
}

/* ------------------------------------------------------------------------ */
/* ULT cells (SPEC-load-ult 5) */

/* UltraTracker command (c, p) on the effect-column scale */
static struct cmd ult_effect(int c, int p)
{
	static const char letters[17] = "JFEGH--R-ODX-C--";
	const int x = p >> 4, y = p & 15;
	struct cmd r;

	r.c = letters[c] == '-' ? TABBY_ITR_FX_NONE : FX(letters[c]);
	r.p = p;
	switch (c) {
	case 0:
		if (p == 0)
			r.c = TABBY_ITR_FX_NONE;
		break;
	case 3:
		if (p == 0)
			r.p = 1;
		break;
	case 10:
		if (x)
			r.p = p & 0xF0;
		break;
	case 11: r.p = 17 * y; break;
	case 12: r.c = TABBY_ITR_FX_SET_VOLUME; r.p = p >> 2; break;
	case 13: r.p = 10 * x + y; break;
	case 14:
		switch (x) {
		case 1: r.c = FX('F'); r.p = 0xF0 + y; break;
		case 2: r.c = FX('E'); r.p = 0xF0 + y; break;
		case 8: r.c = FX('S'); r.p = 0x60 + y; break;
		case 9: r.c = FX('Q'); r.p = y; break;
		case 10: r.c = FX('D'); r.p = 16 * y + 15; break;
		case 11: r.c = FX('D'); r.p = 0xF0 + y; break;
		case 12:
		case 13: r.c = FX('S'); break;
		}
		break;
	case 15: r.c = p >= 0x30 ? FX('T') : FX('A'); break;
	}
	return r;
}

static void ult_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out, int *dropped)
{
	struct cmd k[2];
	int i;

	for (i = 0; i < 2; i++) {
		k[i].c = TABBY_ITR_FX_NONE;
		k[i].p = 0;
		if (in->type[i] >= TABBY_CMD_ULT_FX && in->type[i] <= TABBY_CMD_ULT_FX + 15)
			k[i] = ult_effect(in->type[i] - TABBY_CMD_ULT_FX, in->param[i]);
	}
	/* UltraTracker's offsets are in steps of 1024 points, IT's in steps of
	 * 256. Two in a cell are the high and low byte of one. */
	if (k[0].c == FX('O') && k[1].c == FX('O')) {
		k[1].p = imin((k[0].p * 256 + k[1].p) >> 6, 255);
		k[0].c = TABBY_ITR_FX_NONE;
	} else if (k[0].c == FX('O') || k[1].c == FX('O')) {
		struct cmd *o = k[0].c == FX('O') ? &k[0] : &k[1];

		o->p = imin(4 * o->p, 255);
	} else if (k[0].c == k[1].c) {
		k[1].c = TABBY_ITR_FX_NONE;
	}
	if (k[1].c == TABBY_ITR_FX_SET_VOLUME
	    || (k[1].c == TABBY_ITR_FX_NONE && k[0].c != TABBY_ITR_FX_SET_VOLUME))
		swap(&k[0], &k[1]);
	for (i = 0; i < 2; i++)
		if (k[i].c == TABBY_ITR_FX_NONE)
			k[i].p = 0;
	out->note = in->note;
	out->instrument = in->instrument;
	place(k[0], k[1], out, dropped);
}

/* ------------------------------------------------------------------------ */
/* FAR cells (SPEC-load-far 5) */

/* The pattern break an import puts on the 17th channel is already IT's. */
static void far_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	static const char letters[17] = "-FEGQHHDDH-XS--A";
	const unsigned type = in->type[1];
	const int y = in->param[1] & 15, n = type >= TABBY_CMD_FAR_FX && type <= TABBY_CMD_FAR_FX + 15
		? (int)(type - TABBY_CMD_FAR_FX) : 0;
	int p = y;

	tabby_itr_it_cell(in, out);
	out->vt = TABBY_ITR_VOL_NONE;
	out->vp = 0;
	if (in->type[0] == TABBY_CMD_FAR_VOLUME && (in->param[0] & 15)) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)(4 * (in->param[0] & 15));
	}
	if (type == TABBY_CMD_IT_LETTER('C'))
		return;
	switch (n) {
	case 3: p = 4 * y; break;
	case 4: p = 6 / (1 + y) + 1; break;
	case 6:
	case 7:
	case 11: p = 16 * y; break;
	case 10:
		/* slides to a volume over some rows in Farandole. Here it's set. */
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)(4 * y + 4);
		break;
	case 12: p = (6 / (1 + y) + 1) | 13; break;
	}
	out->ft = letters[n] == '-' ? TABBY_ITR_FX_NONE : (uint8_t)FX(letters[n]);
	out->fp = (uint8_t)(letters[n] == '-' ? 0 : p);
}

/* ------------------------------------------------------------------------ */
/* MDL cells (SPEC-load-mdl 7) */

/* Digitrakker command c with parameter p on the effect-column scale. One
 * that does nothing keeps its parameter, which can be part of an offset, except
 * for a pan slide of 0. */
static struct cmd mdl_effect(int c, int p)
{
	/* '*' is one the switch works out. '-' does nothing. */
	static const char letters[23] = "-FEGHJ-TX*-BVC*ADDQRI-";
	const int x = p >> 4, y = p & 15;
	struct cmd r;

	r.c = letters[c] == '-' || letters[c] == '*' ? TABBY_ITR_FX_NONE : FX(letters[c]);
	r.p = p;
	switch (c) {
	case 7: r.p = p < 0x20 ? 0x20 : p; break;
	case 8: r.p = imin(2 * p, 255); break;
	case 9: r.c = TABBY_ITR_FX_ENV_POS; break;
	case 12: r.p = (p + 1) / 2; break;
	case 13: r.p = (10 * x + y) & 255; break;
	case 14:
		switch (x) {
		case 1:
		case 2:
			if (y)
				r.c = FX('P');
			r.p = !y ? 0 : x == 1 ? 16 * imin(y, 14) + 15 : 0xF0 + imin(y, 14);
			break;
		case 4: r.c = FX('S'); r.p = 0x30 + y; break;
		case 6: r.c = FX('S'); r.p = 0xB0 + y; break;
		case 7: r.c = FX('S'); r.p = 0x40 + y; break;
		case 9: r.c = FX('Q'); r.p = y; break;
		case 10: r.c = FX('W'); r.p = (y + 1) * 8 & 0xF0; break;
		case 11: r.c = FX('W'); r.p = (y + 1) / 2; break;
		case 12:
		case 13:
		case 14: r.c = FX('S'); break;
		case 15: r.c = FX('O'); break;
		}
		break;
	case 16: r.p = p < 0xE0 ? 16 * imin(p >> 2, 15) : p < 0xF0 ? (4 * y & 0xF0) | 15 : 16 * y + 15; break;
	case 17: r.p = p < 0xE0 ? imin(p >> 2, 15) : p < 0xF0 ? 0xF0 + (y >> 2) : p; break;
	}
	return r;
}

static void mdl_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out, int *dropped)
{
	struct cmd k[2], *a = &k[0], *b = &k[1];
	const int volume = in->type[2] == TABBY_CMD_MDL_VOLUME && in->param[2];
	int i;

	memset(out, 0, sizeof(*out));
	out->note = in->note;
	out->instrument = in->instrument;
	for (i = 0; i < 2; i++) {
		k[i].c = TABBY_ITR_FX_NONE;
		k[i].p = 0;
		if (in->type[i] >= TABBY_CMD_MDL_FX && in->type[i] <= TABBY_CMD_MDL_FX + 21)
			k[i] = mdl_effect(in->type[i] - TABBY_CMD_MDL_FX, in->param[i]);
	}
	/* 1: an offset is yxx00 in the first place, xx being the other parameter */
	if (a->c == FX('O')) {
		a->p = a->p & 15 ? 255 : b->p;
		if (b->c == FX('O'))
			b->c = TABBY_ITR_FX_NONE;
	} else if (b->c == FX('O')) {
		b->p = b->p & 15 ? 255 : 0;
	}
	/* 2 */
	if (volume) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)((in->param[2] + 2) >> 2);
	}
	/* 3 */
	if (b->c == FX('D') && a->p == 0 && (a->c == FX('G') || a->c == FX('H'))) {
		b->c = a->c == FX('G') ? FX('L') : FX('K');
		a->c = TABBY_ITR_FX_NONE;
	}
	/* 4, 5 */
	if (a->c == TABBY_ITR_FX_NONE || (a->c == b->c && a->c != FX('S'))) {
		out->ft = (uint8_t)b->c;
		out->fp = (uint8_t)b->p;
	} else if (b->c == TABBY_ITR_FX_NONE) {
		out->ft = (uint8_t)a->c;
		out->fp = (uint8_t)a->p;
	} else if (!volume) {
		/* 6, 7 */
		place(*a, *b, out, dropped);
	} else {
		/* 7 */
		if (rank(a->c) > rank(b->c))
			b = a;
		out->ft = (uint8_t)b->c;
		out->fp = (uint8_t)b->p;
		(*dropped)++;
	}
}

/* ------------------------------------------------------------------------ */
/* PSM and PSM16 cells (SPEC-load-psm 2.3 and 3.3) */

/* Command c of a PSM with parameter p. Sinaria's variant has other scales. One that
 * does nothing keeps its parameter. */
static struct cmd psm_effect(int c, int p, int sinaria)
{
	const int x = p >> 4, y = p & 15, porta = sinaria ? p : p < 4 ? 0xF0 + p : p >> 2;
	struct cmd r;

	r.c = TABBY_ITR_FX_NONE;
	r.p = p;
	switch (c) {
	case 0x01: r.c = FX('D'); r.p = (sinaria ? 16 * y : (p & 0x1E) << 3) + 15; break;
	case 0x02: r.c = FX('D'); r.p = sinaria ? 16 * y : p << 3 & 0xF0; break;
	case 0x03: r.c = FX('D'); r.p = 0xF0 | (sinaria ? p : p >> 1); break;
	case 0x04: r.c = FX('D'); r.p = sinaria ? y : p < 2 ? 0xF0 + p : p >> 1 & 15; break;
	case 0x0B: r.c = FX('F'); r.p = 0xF0 | porta; break;
	case 0x0C: r.c = FX('F'); r.p = porta; break;
	case 0x0D: r.c = FX('E'); r.p = 0xF0 | porta; break;
	case 0x0E: r.c = FX('E'); r.p = porta; break;
	case 0x0F: r.c = FX('G'); r.p = sinaria ? p : p >> 2; break;
	case 0x10: r.c = FX('L'); r.p = p & 0xF0; break;
	case 0x11: r.c = FX('S'); r.p = 0x10 + (p & 1); break;
	case 0x12: r.c = FX('L'); r.p = x; break;
	case 0x13: r.c = FX('S'); r.p = p; break;
	case 0x15: r.c = FX('H'); r.p = p; break;
	case 0x16: r.c = FX('S'); r.p = 0x30 + y; break;
	case 0x17: r.c = FX('K'); r.p = p & 0xF0; break;
	case 0x18: r.c = FX('K'); r.p = p; break;
	case 0x1F: r.c = FX('R'); r.p = p; break;
	case 0x20: r.c = FX('S'); r.p = 0x40 + y; break;
	case 0x29: r.c = FX('O'); r.p = p; break;
	case 0x2A: r.c = FX('Q'); r.p = p; break;
	case 0x2B: r.c = FX('S'); r.p = 0xC0 + y; break;
	case 0x2C: r.c = FX('S'); r.p = 0xD0 + y; break;
	case 0x33: r.c = FX('B'); r.p = p >> 1; break;
	case 0x34: r.c = FX('C'); r.p = 0; break;
	case 0x35: r.c = FX('S'); r.p = 0xB0 + y; break;
	case 0x36: r.c = FX('S'); r.p = 0xE0 + y; break;
	case 0x3D: r.c = FX('A'); r.p = p; break;
	case 0x3E: r.c = FX('T'); r.p = p; break;
	case 0x47: r.c = FX('J'); r.p = p; break;
	case 0x48: r.c = FX('S'); r.p = 0x20 + y; break;
	case 0x49: r.c = FX('S'); r.p = 0x80 + y; break;
	}
	return r;
}

static struct cmd psm16_effect(int c, int p)
{
	/* the commands that keep their parameter, and S's, which have a high digit in front of the low one */
	static const struct { uint8_t c; char letter; uint8_t special; } table[] = {
		{ 0x0B, 'F', 0 }, { 0x0D, 'E', 0 }, { 0x0E, 'G', 0 }, { 0x0F, 'S', 0x10 }, { 0x14, 'H', 0 }, { 0x15, 'S', 0x30 },
		{ 0x1E, 'R', 0 }, { 0x1F, 'S', 0x40 }, { 0x28, 'O', 0 }, { 0x2A, 'S', 0xC0 }, { 0x2B, 'S', 0xD0 }, { 0x32, 'B', 0 },
		{ 0x33, 'C', 0 }, { 0x34, 'S', 0xB0 }, { 0x35, 'S', 0xE0 }, { 0x3C, 'A', 0 }, { 0x3D, 'T', 0 }, { 0x46, 'J', 0 },
		{ 0x47, 'S', 0x20 }, { 0x48, 'S', 0x80 },
	};
	const int y = p & 15;
	struct cmd r;
	size_t i;

	r.c = TABBY_ITR_FX_NONE;
	r.p = p;
	switch (c) {
	case 0x01: r.c = FX('D'); r.p = 16 * y + 15; break;
	case 0x02: r.c = FX('D'); r.p = 16 * y; break;
	case 0x03: r.c = FX('D'); r.p = 0xF0 | p; break;
	case 0x04: r.c = FX('D'); r.p = y; break;
	case 0x0A: r.c = FX('F'); r.p = 0xF0 | p; break;
	case 0x0C: r.c = FX('E'); r.p = 0xF0 | p; break;
	case 0x10: r.c = FX('L'); r.p = 16 * y; break;
	case 0x11: r.c = FX('L'); r.p = y; break;
	case 0x16: r.c = FX('K'); r.p = 16 * y; break;
	case 0x17: r.c = FX('K'); r.p = y; break;
	case 0x29: r.c = FX('Q'); r.p = y; break;
	}
	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		if (table[i].c == c) {
			r.c = FX(table[i].letter);
			r.p = table[i].letter == 'S' ? table[i].special + y : p;
		}
	return r;
}

static void psm_cell(const tabby_song_sequence *q, const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	const int old = q->profile.format == TABBY_SONG_FORMAT_PSM16;

	memset(out, 0, sizeof(*out));
	out->note = in->note;
	out->instrument = in->instrument;
	if (in->type[0] == TABBY_CMD_PSM_VOLUME || in->type[0] == TABBY_CMD_IT_VOLUME) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = (uint8_t)(in->type[0] == TABBY_CMD_IT_VOLUME ? in->param[0] : (imin(in->param[0], 127) + 1) / 2);
	}
	if (in->type[1] >= TABBY_CMD_PSM_FX && in->type[1] <= TABBY_CMD_PSM_FX + 255) {
		const int c = in->type[1] - TABBY_CMD_PSM_FX;
		const struct cmd r = old ? psm16_effect(c, in->param[1]) : psm_effect(c, in->param[1], q->facts[0]);

		out->ft = (uint8_t)r.c;
		out->fp = (uint8_t)r.p;
	}
}

/* ------------------------------------------------------------------------ */
/* S3M cells (SPEC-load-s3m 6.1) */

void tabby_itr_s3m_cell(const struct tabby_song_cell *in, int setting, unsigned gus,
	struct tabby_itr_cell *out)
{
	const int p = in->param[1];

	out->note = in->note;
	out->instrument = in->instrument;
	out->vt = 0;
	out->vp = 0;
	if (in->type[0] == TABBY_CMD_IT_VOLUME || in->type[0] == TABBY_CMD_IT_PAN) {
		out->vt = (uint8_t)in->type[0];
		out->vp = in->param[0];
	} else if (in->type[0] == TABBY_CMD_S3M_VOLUME) {
		out->vt = TABBY_ITR_VOL_VOLUME;
		out->vp = 64;
	}

	out->fp = (uint8_t)p;
	switch (in->type[1]) {
	case TABBY_CMD_S3M_C:
		out->ft = TABBY_ITR_FX_A + ('C' - 'A');
		out->fp = (uint8_t)((p >> 4) * 10 + (p & 15));
		break;
	case TABBY_CMD_S3M_V:
		out->ft = TABBY_ITR_FX_A + ('V' - 'A');
		out->fp = (uint8_t)(2 * p);
		break;
	case TABBY_CMD_S3M_X:
		if (p == 0xA4) {
			out->ft = TABBY_ITR_FX_A + ('S' - 'A');
			out->fp = 0x91;
		} else {
			out->ft = TABBY_ITR_FX_A + ('X' - 'A');
			out->fp = (uint8_t)(p > 0x7F ? 0xFF : 2 * p);
		}
		break;
	default:
		out->ft = in->type[1] >= TABBY_CMD_IT_A && in->type[1] <= TABBY_CMD_IT_Z
			? (uint8_t)(TABBY_ITR_FX_A + (in->type[1] - TABBY_CMD_IT_A)) : TABBY_ITR_FX_NONE;
		break;
	}

	if (out->ft == TABBY_ITR_FX_A + ('S' - 'A')) {
		const int r = out->fp, t = setting & 0x7F;

		if (r == 0xD0) {
			memset(out, 0, sizeof(*out));
		} else if (r == 0xC0) {
			out->ft = TABBY_ITR_FX_NONE;
			out->fp = 0;
		} else if (r >= 0xA0 && r <= 0xAF) {
			if (gus > 1 || t >= 16 || r >= 0xA8) {
				out->ft = TABBY_ITR_FX_NONE;
			} else if (r >= 0xA4) {
				out->fp = 0x88;
			} else {
				/* A0 and A2 put a right channel on the right, A1 and A3 swap */
				const int right = (t & 8) != 0;

				out->fp = (uint8_t)((((r & 1) == 0) == right) ? 0x8C : 0x83);
			}
		}
	}
}

/* ------------------------------------------------------------------------ */
/* MO3 entries (SPEC-load-mo3 8) */

/* The working cell's effects, by meaning: libopenmpt's command vocabulary */
enum {
	E_NONE, E_ARPEGGIO, E_PORTA_UP, E_PORTA_DOWN, E_TONE_PORTA, E_VIBRATO, E_TONE_PORTA_VOL,
	E_VIBRATO_VOL, E_TREMOLO, E_PAN8, E_OFFSET, E_VOLSLIDE, E_JUMP, E_VOLUME, E_BREAK, E_MODEX,
	E_TEMPO, E_TREMOR, E_GLOBALVOL, E_GLOBALVOLSLIDE, E_KEYOFF, E_ENVPOS, E_PANSLIDE, E_RETRIG,
	E_XFINE, E_SPEED, E_FINEVIBRATO, E_CHANVOL, E_CHANVOLSLIDE, E_S3MEX, E_PANBRELLO, E_MIDI,
	E_SMOOTHMIDI, E_DUMMY, E_XPARAM, E_DELAYCUT, E_FINETUNE, E_FINETUNE_SMOOTH,
};

/* Its volume commands */
enum {
	V_NONE, V_VOLUME, V_PAN, V_SLIDE_UP, V_SLIDE_DOWN, V_FINE_UP, V_FINE_DOWN, V_VIB_SPEED,
	V_VIB_DEPTH, V_PANSLIDE_LEFT, V_PANSLIDE_RIGHT, V_TONE_PORTA, V_PORTA_UP, V_PORTA_DOWN, V_OFFSET,
};

/* libopenmpt's effTrans, by k (8.1) */
static const uint8_t mo3_effects[58] = {
	E_NONE, E_NONE, E_NONE, E_ARPEGGIO, E_PORTA_UP, E_PORTA_DOWN, E_TONE_PORTA, E_VIBRATO,
	E_TONE_PORTA_VOL, E_VIBRATO_VOL, E_TREMOLO, E_PAN8, E_OFFSET, E_VOLSLIDE, E_JUMP, E_VOLUME,
	E_BREAK, E_MODEX, E_TEMPO, E_TREMOR, E_NONE, E_NONE, E_GLOBALVOL, E_GLOBALVOLSLIDE,
	E_KEYOFF, E_ENVPOS, E_PANSLIDE, E_NONE, E_RETRIG, E_XFINE, E_XFINE, E_NONE,
	E_NONE, E_SPEED, E_VOLSLIDE, E_PORTA_DOWN, E_PORTA_UP, E_TREMOR, E_RETRIG, E_FINEVIBRATO,
	E_CHANVOL, E_CHANVOLSLIDE, E_PANSLIDE, E_S3MEX, E_TEMPO, E_GLOBALVOLSLIDE, E_PANBRELLO, E_MIDI,
	E_NONE, E_NONE, E_NONE, E_DUMMY, E_NONE, E_XPARAM, E_SMOOTHMIDI, E_DELAYCUT,
	E_FINETUNE, E_FINETUNE_SMOOTH,
};

struct work {
	int note, ins, vc, vv, fx, fp;
};

/* Applies one track command (8.1) */
static void mo3_apply(struct work *w, int type, unsigned k, unsigned q)
{
	static const int speeds[10] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255 };
	const int it = type == TABBY_SONG_FORMAT_IT, xm = type == TABBY_SONG_FORMAT_XM;
	int i;

	switch (k) {
	case 0x01: {
		const int shift = it ? 0 : type == TABBY_SONG_FORMAT_MTM ? 13 : 12;

		w->note = q < 120 ? TABBY_NOTE_FIRST + (int)q + shift : q == 255 ? TABBY_NOTE_OFF
			: q == 254 ? TABBY_NOTE_CUT : TABBY_NOTE_FADE;
		return;
	}
	case 0x02:
		w->ins = (int)((q + 1) & 255);
		return;
	case 0x06:
		if (w->vc == V_NONE) {
			if (xm && (q & 15) == 0) {
				w->vc = V_TONE_PORTA;
				w->vv = (int)(q >> 4);
				return;
			}
			if (it)
				for (i = 0; i < 10; i++)
					if (speeds[i] == (int)q) {
						w->vc = V_TONE_PORTA;
						w->vv = i;
						return;
					}
		}
		w->fx = E_TONE_PORTA;
		w->fp = (int)q;
		return;
	case 0x07:
		if (it && w->vc == V_NONE && q < 10) {
			w->vc = V_VIB_DEPTH;
			w->vv = (int)q;
		} else {
			w->fx = E_VIBRATO;
			w->fp = (int)q;
		}
		return;
	case 0x0B:
		if (w->vc == V_NONE) {
			if (it && q == 255) {
				w->vc = V_PAN;
				w->vv = 64;
				return;
			}
			if ((it && (q & 3) == 0) || (xm && (q & 15) == 0)) {
				w->vc = V_PAN;
				w->vv = (int)(q / 4);
				return;
			}
		}
		w->fx = E_PAN8;
		w->fp = (int)q;
		return;
	case 0x0F:
		if (type != TABBY_SONG_FORMAT_MOD && w->vc == V_NONE && q <= 64) {
			w->vc = V_VOLUME;
			w->vv = (int)q;
		} else {
			w->fx = E_VOLUME;
			w->fp = (int)q;
		}
		return;
	case 0x10:
		w->fx = E_BREAK;
		w->fp = it ? (int)q : (int)((q >> 4) * 10 + (q & 15));
		return;
	case 0x12:
		w->fx = q < 0x20 ? E_SPEED : E_TEMPO;
		w->fp = (int)q;
		return;
	case 0x14:
	case 0x15:
		if (q & 0xF0) {
			w->vc = k == 0x14 ? V_SLIDE_UP : V_FINE_UP;
			w->vv = (int)(q >> 4);
		} else {
			w->vc = k == 0x14 ? V_SLIDE_DOWN : V_FINE_DOWN;
			w->vv = (int)(q & 15);
		}
		return;
	case 0x1B:
		if (q & 0xF0) {
			w->vc = V_PANSLIDE_RIGHT;
			w->vv = (int)(q >> 4);
		} else {
			w->vc = V_PANSLIDE_LEFT;
			w->vv = (int)(q & 15);
		}
		return;
	case 0x1D:
	case 0x1E:
		w->fx = E_XFINE;
		w->fp = (int)((k == 0x1D ? 0x10 : 0x20) | q);
		return;
	case 0x1F:
	case 0x20:
		w->vc = k == 0x1F ? V_VIB_SPEED : V_VIB_DEPTH;
		w->vv = (int)q;
		return;
	case 0x22:
		w->fx = w->fx == E_TONE_PORTA ? E_TONE_PORTA_VOL : w->fx == E_VIBRATO ? E_VIBRATO_VOL : E_VOLSLIDE;
		w->fp = (int)q;
		return;
	case 0x30:
		if (q < 40)
			w->vc = q < 10 ? V_FINE_UP : q < 20 ? V_FINE_DOWN : q < 30 ? V_SLIDE_UP : V_SLIDE_DOWN;
		w->vv = (int)(q % 10);
		return;
	case 0x31:
	case 0x32:
		w->vc = k == 0x31 ? V_PORTA_DOWN : V_PORTA_UP;
		w->vv = (int)q;
		return;
	case 0x34:
		if (q >= 223 && q <= 232) {
			w->vc = V_OFFSET;
			w->vv = (int)(q - 223);
		}
		return;
	default:
		if (k < 58) {
			w->fx = mo3_effects[k];
			w->fp = (int)q;
		}
		return;
	}
}

/* The XM effect number of a working effect, or -1 (8.3) */
static int mo3_xm_number(int fx)
{
	switch (fx) {
	case E_ARPEGGIO: return 0;
	case E_PORTA_UP: return 1;
	case E_PORTA_DOWN: return 2;
	case E_TONE_PORTA: return 3;
	case E_VIBRATO: return 4;
	case E_TONE_PORTA_VOL: return 5;
	case E_VIBRATO_VOL: return 6;
	case E_TREMOLO: return 7;
	case E_PAN8: return 8;
	case E_OFFSET: return 9;
	case E_VOLSLIDE: return 10;
	case E_JUMP: return 11;
	case E_VOLUME: return 12;
	case E_BREAK: return 13;
	case E_MODEX: return 14;
	case E_SPEED:
	case E_TEMPO: return 15;
	case E_GLOBALVOL: return 16;
	case E_GLOBALVOLSLIDE: return 17;
	case E_KEYOFF: return 20;
	case E_ENVPOS: return 21;
	case E_CHANVOL: return 22;
	case E_CHANVOLSLIDE: return 23;
	case E_PANSLIDE: return 25;
	case E_RETRIG: return 27;
	case E_TREMOR: return 29;
	case E_XFINE: return 33;
	case E_PANBRELLO: return 34;
	case E_MIDI:
	case E_SMOOTHMIDI: return 35;
	}
	return -1;
}

/* The XM volume byte of a working volume command, or 0 */
static int mo3_xm_volume(int vc, int v)
{
	const int x = v & 15;

	switch (vc) {
	case V_VOLUME: return 0x10 + imin(v, 64);
	case V_SLIDE_DOWN: return 0x60 | x;
	case V_SLIDE_UP: return 0x70 | x;
	case V_FINE_DOWN: return 0x80 | x;
	case V_FINE_UP: return 0x90 | x;
	case V_VIB_SPEED: return 0xA0 | x;
	case V_VIB_DEPTH: return 0xB0 | x;
	case V_PAN: return 0xC0 | ((v >> 2) & 15);
	case V_PANSLIDE_LEFT: return 0xD0 | x;
	case V_PANSLIDE_RIGHT: return 0xE0 | x;
	case V_TONE_PORTA: return 0xF0 | x;
	}
	return 0;
}

/* The IT letter of a working effect, as a TABBY_ITR_FX type, or NONE */
static int mo3_it_letter(int fx)
{
	static const struct { uint8_t fx; char letter; } map[] = {
		{ E_SPEED, 'A' }, { E_JUMP, 'B' }, { E_VOLSLIDE, 'D' }, { E_PORTA_DOWN, 'E' },
		{ E_PORTA_UP, 'F' }, { E_TONE_PORTA, 'G' }, { E_VIBRATO, 'H' }, { E_TREMOR, 'I' },
		{ E_ARPEGGIO, 'J' }, { E_VIBRATO_VOL, 'K' }, { E_TONE_PORTA_VOL, 'L' }, { E_CHANVOL, 'M' },
		{ E_CHANVOLSLIDE, 'N' }, { E_OFFSET, 'O' }, { E_PANSLIDE, 'P' }, { E_RETRIG, 'Q' },
		{ E_TREMOLO, 'R' }, { E_S3MEX, 'S' }, { E_TEMPO, 'T' }, { E_FINEVIBRATO, 'U' },
		{ E_GLOBALVOL, 'V' }, { E_GLOBALVOLSLIDE, 'W' }, { E_PAN8, 'X' }, { E_PANBRELLO, 'Y' },
		{ E_MIDI, 'Z' }, { E_SMOOTHMIDI, 'Z' },
	};
	size_t i;

	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (map[i].fx == fx)
			return FX(map[i].letter);
	return TABBY_ITR_FX_NONE;
}

/* The IT volume column of a working volume command; -1 for one it drops */
static int mo3_it_volume(int vc)
{
	switch (vc) {
	case V_NONE: return TABBY_ITR_VOL_NONE;
	case V_VOLUME: return TABBY_ITR_VOL_VOLUME;
	case V_PAN: return TABBY_ITR_VOL_PAN;
	case V_SLIDE_UP: return TABBY_ITR_VOL_SLIDE_UP;
	case V_SLIDE_DOWN: return TABBY_ITR_VOL_SLIDE_DOWN;
	case V_FINE_UP: return TABBY_ITR_VOL_FINE_UP;
	case V_FINE_DOWN: return TABBY_ITR_VOL_FINE_DOWN;
	case V_VIB_SPEED: return TABBY_ITR_VOL_VIBRATO_SPEED;
	case V_VIB_DEPTH: return TABBY_ITR_VOL_VIBRATO_DEPTH;
	case V_PANSLIDE_LEFT: return TABBY_ITR_VOL_PAN_SLIDE_LEFT;
	case V_PANSLIDE_RIGHT: return TABBY_ITR_VOL_PAN_SLIDE_RIGHT;
	case V_TONE_PORTA: return TABBY_ITR_VOL_TONE_PORTAMENTO;
	case V_PORTA_UP: return TABBY_ITR_VOL_PITCH_UP;
	case V_PORTA_DOWN: return TABBY_ITR_VOL_PITCH_DOWN;
	}
	return -1;
}

/* One track entry's IT-rules cell (8.1 to 8.3) */
static void mo3_entry_cell(const uint8_t *cmds, unsigned declared, unsigned whole, int type,
	struct tabby_itr_song *s, struct tabby_itr_cell *out)
{
	struct work w;
	unsigned i;

	memset(&w, 0, sizeof(w));
	memset(out, 0, sizeof(*out));
	for (i = 0; i < declared; i++) {
		/* a command the track cuts short reads as (0, 0) */
		if (i < whole)
			mo3_apply(&w, type, cmds[2 * i], cmds[2 * i + 1]);
		else
			mo3_apply(&w, type, 0, 0);
	}

	/* 8.2 */
	if (w.note >= TABBY_NOTE_FIRST && w.note <= 0xFFF && w.note > TABBY_NOTE_LAST) {
		w.note = TABBY_NOTE_NONE;
		s->mo3_notes++;
	}

	if (type == TABBY_SONG_FORMAT_XM) {
		struct tabby_song_cell c;
		const int e = mo3_xm_number(w.fx);
		const int v = mo3_xm_volume(w.vc, w.vv);

		memset(&c, 0, sizeof(c));
		c.note = (uint16_t)w.note;
		c.instrument = (uint16_t)(w.note == TABBY_NOTE_OFF ? 0 : w.ins);
		if (e >= 0) {
			int q = w.fp;

			if (w.fx == E_BREAK)
				q = (q / 10) * 16 + q % 10;
			if (e != 0 || q != 0) {
				c.type[1] = (uint16_t)(TABBY_CMD_XM_FX + e);
				c.param[1] = (uint8_t)q;
			}
		} else if (w.fx != E_NONE) {
			s->mo3_effects++;
		}
		if (v >= 0x10 && v <= 0x50) {
			c.type[0] = TABBY_CMD_XM_VOLUME;
			c.param[0] = (uint8_t)(v - 0x10);
		} else if (v >= 0x60) {
			static const uint16_t t[10] = {
				TABBY_CMD_XM_VOLUME_SLIDE_DOWN, TABBY_CMD_XM_VOLUME_SLIDE_UP,
				TABBY_CMD_XM_FINE_VOLUME_DOWN, TABBY_CMD_XM_FINE_VOLUME_UP,
				TABBY_CMD_XM_VIBRATO_SPEED, TABBY_CMD_XM_VIBRATO, TABBY_CMD_XM_PAN,
				TABBY_CMD_XM_PAN_SLIDE_LEFT, TABBY_CMD_XM_PAN_SLIDE_RIGHT,
				TABBY_CMD_XM_TONE_PORTAMENTO,
			};

			c.type[0] = t[(v >> 4) - 6];
			c.param[0] = (uint8_t)(v & 15);
		} else if (w.vc != V_NONE) {
			s->mo3_volfx++;
		}
		tabby_itr_xm_cell(&c, out, &s->dropped);
		return;
	}

	out->note = (uint16_t)w.note;
	out->instrument = (uint16_t)w.ins;

	if (type == TABBY_SONG_FORMAT_MOD || type == TABBY_SONG_FORMAT_MTM) {
		int e = mo3_xm_number(w.fx), q = w.fp;

		if (e < 0) {
			if (w.fx != E_NONE)
				s->mo3_effects++;
			e = 0;
			q = 0;
		} else if (w.fx == E_BREAK) {
			q = (q / 10) * 16 + q % 10;
		}
		if (type == TABBY_SONG_FORMAT_MTM)
			mtm_effect(&e, &q);
		if (e != 0 || q != 0) {
			if (e <= 15) {
				struct tabby_song_cell c;
				struct tabby_itr_cell m;

				memset(&c, 0, sizeof(c));
				c.type[1] = (uint16_t)(TABBY_CMD_MOD_FX + e);
				c.param[1] = (uint8_t)q;
				tabby_itr_mod_cell(&c, &m);
				out->vt = m.vt;
				out->vp = m.vp;
				out->ft = m.ft;
				out->fp = m.fp;
			} else {
				const struct cmd r = xm_effect(e, q);

				out->ft = (uint8_t)r.c;
				out->fp = (uint8_t)r.p;
			}
		}
		if (w.vc == V_VOLUME) {
			if (out->vt == TABBY_ITR_VOL_NONE) {
				out->vt = TABBY_ITR_VOL_VOLUME;
				out->vp = (uint8_t)imin(w.vv, 64);
			}
		} else if (w.vc != V_NONE) {
			s->mo3_volfx++;
		}
		return;
	}

	/* IT and S3M */
	{
		const int vt = mo3_it_volume(w.vc);
		int ft = TABBY_ITR_FX_NONE, fp = w.fx == E_NONE ? 0 : w.fp;

		if (vt < 0) {
			s->mo3_volfx++;
		} else {
			out->vt = (uint8_t)vt;
			out->vp = (uint8_t)(vt == TABBY_ITR_VOL_NONE ? 0 : w.vv);
		}
		switch (w.fx) {
		case E_NONE:
			break;
		case E_BREAK:
			ft = FX('C');
			break;
		case E_VOLUME:
			ft = TABBY_ITR_FX_SET_VOLUME;
			break;
		case E_KEYOFF:
			ft = TABBY_ITR_FX_KEY_OFF;
			break;
		case E_ENVPOS:
			ft = TABBY_ITR_FX_ENV_POS;
			break;
		case E_XFINE:
		case E_MODEX: {
			const struct cmd r = xm_effect(w.fx == E_XFINE ? 33 : 14, w.fp);

			ft = r.c;
			fp = r.p;
			break;
		}
		default:
			ft = mo3_it_letter(w.fx);
			if (ft == TABBY_ITR_FX_NONE) {
				s->mo3_effects++;
				fp = 0;
			}
			break;
		}
		if (type == TABBY_SONG_FORMAT_S3M) {
			if (ft == FX('V')) {
				fp = 2 * fp;
			} else if (ft == FX('X')) {
				if (fp == 0xA4) {
					ft = FX('S');
					fp = 0x91;
				} else {
					fp = fp > 0x7F ? 0xFF : 2 * fp;
				}
			}
		}
		out->ft = (uint8_t)ft;
		out->fp = (uint8_t)fp;
		if (type == TABBY_SONG_FORMAT_S3M && ft == FX('S')) {
			if (fp == 0xD0) {
				memset(out, 0, sizeof(*out));
			} else if (fp == 0xC0) {
				out->ft = TABBY_ITR_FX_NONE;
				out->fp = 0;
			}
		}
	}
}

/* Fills one derived pattern from its tracks (8.4) */
static int mo3_pattern(const tabby_song_sequence *q, struct tabby_itr_song *s, uint32_t p,
	struct tabby_itr_pattern *dp)
{
	const int type = q->profile.made_from;
	const struct tabby_mo3_tracks *t = &q->tracks;
	const uint32_t width = t->width;
	const int32_t rows = q->patterns[p].rows;
	uint32_t c;

	dp->rows = rows;
	if (!t->block || width == 0 || rows == 0)
		return 0;
	dp->cells = (struct tabby_itr_cell *)tabby_song_mem_zalloc(s->mem, sizeof(*dp->cells) * (size_t)rows * width);
	if (!dp->cells)
		return -1;
	dp->width = width;
	for (c = 0; c < width; c++) {
		const uint32_t tn = t->map[(size_t)p * width + c];
		const uint8_t *d;
		uint32_t len, pos = 0, r = 0;

		if (tn >= t->count)
			continue;
		d = t->data + t->start[tn];
		len = t->start[tn + 1] - t->start[tn];
		while (pos < len && d[pos] != 0 && r < (uint32_t)rows) {
			const unsigned n = d[pos] >> 4, k = d[pos] & 15;
			const uint32_t left = len - pos - 1;
			const unsigned whole = left / 2 < k ? left / 2 : k;

			if (n > 0) {
				struct tabby_itr_cell cell;
				uint32_t i;

				mo3_entry_cell(d + pos + 1, k, whole, type, s, &cell);
				for (i = 0; i < n && r + i < (uint32_t)rows; i++)
					dp->cells[(size_t)(r + i) * width + c] = cell;
				r += n;
			}
			pos += 1 + 2 * k;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* 669 patterns (SPEC-load-669 6) */

/* What a running 669 command b does on a row, as an effect; *on is cleared
 * for one that acts on a single row */
static struct cmd fx669(int b, int *on)
{
	const int p = b & 15;
	struct cmd r;

	r.c = TABBY_ITR_FX_NONE;
	r.p = p;
	switch (b >> 4) {
	case 0: r.c = FX('F'); break;
	case 1: r.c = FX('E'); break;
	case 2: r.c = FX('G'); break;
	case 3: r.c = FX('F'); r.p = 0xF0 | p; *on = 0; break;
	case 4: r.c = FX('J'); r.p = p * 17; break;
	case 5: r.c = FX('A'); *on = 0; break;
	case 6:
		/* UNIS's slide to the right; the others have no IT command */
		if (p == 1) {
			r.c = FX('P');
			r.p = 0xF4;
		}
		break;
	case 7: r.c = FX('Q'); break;
	default: break;
	}
	return r;
}

/* The first of channels 0..8 with no effect, or -1. A channel with an effect
 * of type stop before it means there's nothing to find; -1 for no such type. */
static int free_669(const struct tabby_itr_cell *row, int stop)
{
	int c;

	for (c = 0; c < 9; c++) {
		if (row[c].ft == stop)
			return -1;
		if (row[c].ft == TABBY_ITR_FX_NONE)
			return c;
	}
	return -1;
}

/* Writes the commands out on every row they carry on over, then puts the
 * pattern's speed on row 0 and, in a pattern of fewer than 32 rows, which the
 * IT rules get as 32, a break on its last row. Channel 8 is one the format
 * doesn't have, so the two always find room unless an A comes first. */
static int pattern_669(const tabby_song_sequence *q, struct tabby_itr_song *s, uint32_t p,
	const struct tabby_song_pattern *sp, struct tabby_itr_pattern *dp)
{
	const uint32_t rows = (uint32_t)sp->rows, width = sp->width > 9 ? sp->width : 9;
	uint32_t r, c;
	int k;

	dp->rows = rows < 32 ? 32 : (int32_t)rows;
	dp->cells = (struct tabby_itr_cell *)tabby_song_mem_zalloc(s->mem,
		sizeof(*dp->cells) * (size_t)dp->rows * width);
	if (!dp->cells)
		return -1;
	dp->width = width;
	for (c = 0; sp->cells && c < sp->width; c++) {
		int running = 0, on = 0;

		for (r = 0; r < rows; r++) {
			const struct tabby_song_cell *in = &sp->cells[(size_t)r * sp->width + c];
			struct tabby_itr_cell *out = &dp->cells[(size_t)r * width + c];

			out->note = in->note;
			out->instrument = in->instrument;
			if (in->type[0] == TABBY_CMD_IT_VOLUME) {
				out->vt = TABBY_ITR_VOL_VOLUME;
				out->vp = in->param[0];
			}
			if (in->note != TABBY_NOTE_NONE)
				on = 0;
			if (in->type[1] >= TABBY_CMD_669_FX && in->type[1] <= TABBY_CMD_669_FX + 15) {
				running = (in->type[1] - TABBY_CMD_669_FX) << 4 | (in->param[1] & 15);
				/* 0 stops a command, but d0 is one */
				on = (running & 15) != 0 || running == 0x30;
			}
			if (on) {
				const struct cmd e = fx669(running, &on);

				out->ft = (uint8_t)e.c;
				out->fp = (uint8_t)e.p;
			}
		}
	}

	k = free_669(dp->cells, FX('A'));
	if (k >= 0) {
		/* a pattern the file doesn't have, which only an edit adds, starts at
		 * the song's initial speed */
		dp->cells[k].ft = FX('A');
		dp->cells[k].fp = p < q->settings.raw_pattern_count && p < 128 ? q->facts[p] : q->settings.speed;
	}
	if (rows >= 1 && rows < 32) {
		struct tabby_itr_cell *row = dp->cells + (size_t)(rows - 1) * width;

		k = free_669(row, -1);
		if (k >= 0) {
			row[k].ft = FX('C');
			row[k].fp = 0;
		}
	}
	return 0;
}

/* ------------------------------------------------------------------------ */

/* STM patterns (SPEC-load-stm 6) */

/* STM effect n with parameter p */
static struct cmd stm_effect(int n, int p)
{
	struct cmd r;

	r.c = TABBY_ITR_FX_NONE;
	r.p = p;
	if (n < 1 || n > 10)
		return r;
	/* Scream Tracker 2 has no effect memory, so only A, B, C and I act with 0 */
	if (p == 0 && n > 3 && n != 9)
		return r;
	r.c = FX('A') + n - 1;
	if (n == 1)
		r.p = p >> 4;
	else if (n == 3)
		r.p = ((p & 0xF0) * 10 + (p & 15)) & 0xFF;
	else if (n == 4 && (p & 0xF0) && (p & 15))
		r.p = p & 15;
	return r;
}

/* An A sets the tempo too. The T for it goes to the row's first channel
 * without an effect, which may be one the format doesn't have. */
static int pattern_stm(struct tabby_itr_song *s, const struct tabby_song_pattern *sp,
	struct tabby_itr_pattern *dp)
{
	const uint32_t rows = (uint32_t)sp->rows, width = 2 * 4;
	uint32_t r, c, k;

	dp->rows = sp->rows;
	if (!sp->cells || rows == 0)
		return 0;
	dp->cells = (struct tabby_itr_cell *)tabby_song_mem_zalloc(s->mem, sizeof(*dp->cells) * (size_t)rows * width);
	if (!dp->cells)
		return -1;
	dp->width = width;
	for (r = 0; r < rows; r++) {
		const struct tabby_song_cell *in = &sp->cells[(size_t)r * sp->width];
		struct tabby_itr_cell *out = &dp->cells[(size_t)r * width];

		for (c = 0; c < sp->width && c < 4; c++) {
			out[c].note = in[c].note;
			out[c].instrument = in[c].instrument;
			if (in[c].type[0] == TABBY_CMD_IT_VOLUME) {
				out[c].vt = TABBY_ITR_VOL_VOLUME;
				out[c].vp = in[c].param[0];
			}
			if (in[c].type[1] >= TABBY_CMD_STM_FX && in[c].type[1] <= TABBY_CMD_STM_FX + 15) {
				const struct cmd e = stm_effect(in[c].type[1] - TABBY_CMD_STM_FX, in[c].param[1]);

				out[c].ft = (uint8_t)e.c;
				out[c].fp = (uint8_t)e.p;
			}
		}
		for (c = 0; c < sp->width && c < 4; c++) {
			if (out[c].ft != FX('A'))
				continue;
			for (k = 0; k < width && out[k].ft != TABBY_ITR_FX_NONE; k++)
				;
			if (k < width) {
				out[k].ft = FX('T');
				out[k].fp = (uint8_t)tabby_stm_tempo(in[c].param[1]);
			}
		}
	}
	return 0;
}

/* ------------------------------------------------------------------------ */

static size_t itr_bytes(const struct tabby_itr_pattern *pat)
{
	return sizeof(*pat->cells) * (size_t)(pat->rows > 0 ? pat->rows : 0) * pat->width;
}

void tabby_itr_free(struct tabby_itr_song *s)
{
	uint32_t p;

	if (!s->mem)
		return;
	for (p = 0; p < 240; p++)
		tabby_song_mem_free(s->mem, s->pat[p].cells, itr_bytes(&s->pat[p]));
	memset(s, 0, sizeof(*s));
}

int tabby_itr_cell_empty(const struct tabby_itr_cell *c)
{
	return c->note == TABBY_NOTE_NONE && c->instrument == 0 && c->vt == 0 && c->vp == 0
		&& c->ft == 0 && c->fp == 0;
}

/* Widens a pattern to 64 channels, for an effect that goes past its width */
static int widen(struct tabby_itr_song *s, struct tabby_itr_pattern *pat)
{
	struct tabby_itr_cell *cells;
	int32_t r;

	if (pat->width == 64)
		return 0;
	cells = (struct tabby_itr_cell *)tabby_song_mem_zalloc(s->mem, sizeof(*cells) * (size_t)pat->rows * 64);
	if (!cells)
		return -1;
	for (r = 0; r < pat->rows; r++)
		if (pat->width)
			memcpy(cells + (size_t)r * 64, pat->cells + (size_t)r * pat->width,
				sizeof(*cells) * pat->width);
	tabby_song_mem_free(s->mem, pat->cells, sizeof(*pat->cells) * (size_t)pat->rows * pat->width);
	pat->cells = cells;
	pat->width = 64;
	return 0;
}

/* The restart rewrite (SPEC-song 14.3) */
static int restart_rewrite(struct tabby_itr_song *s, const tabby_song_sequence *q, uint32_t R)
{
	uint32_t i, last = 0, visited = 0, highest = 0, p, named = 0, n;
	struct tabby_itr_pattern *pat;
	int32_t r;

	for (i = 0; i < 256 && s->orders[i] < 240; i++) {
		last = i;
		visited++;
		if (s->orders[i] > highest)
			highest = s->orders[i];
	}
	p = s->orders[last];
	/* a pattern in the IT form was edited, and says itself where it goes */
	if (p >= 240 || s->pat[p].rows <= 0 || q->patterns[p].form == TABBY_FORM_IT)
		return 0;
	s->final_order = (int)last;
	for (i = 0; i < visited; i++)
		if (s->orders[i] == p)
			named++;
	if (named > 1) {
		struct tabby_itr_pattern *src = &s->pat[p], *dst;

		for (n = highest + 1; n < 240 && s->pat[n].rows >= 0; n++)
			;
		if (n >= 240)
			return 0;
		dst = &s->pat[n];
		dst->rows = src->rows;
		dst->width = src->width;
		dst->cells = NULL;
		if (src->width) {
			const size_t bytes = sizeof(*dst->cells) * (size_t)src->rows * src->width;

			dst->cells = (struct tabby_itr_cell *)tabby_song_mem_alloc(s->mem, bytes);
			if (!dst->cells) {
				dst->rows = -1;
				dst->width = 0;
				return -1;
			}
			memcpy(dst->cells, src->cells, bytes);
		}
		s->orders[last] = (uint8_t)n;
		s->copy_of = (int)p;
		p = n;
	}
	pat = &s->pat[p];
	for (r = 0; r < pat->rows; r++) {
		int has_b = 0, has_c = 0, target = -1, c;

		for (c = 0; c < 64; c++) {
			struct tabby_itr_cell empty;
			const struct tabby_itr_cell *cell = &empty;

			memset(&empty, 0, sizeof(empty));
			if ((uint32_t)c < pat->width)
				cell = &pat->cells[(size_t)r * pat->width + c];
			if (cell->ft == FX('B'))
				has_b = 1;
			if (cell->ft == FX('C')) {
				has_c = 1;
				if (cell->fp == 0)
					target = c;
			}
			if (cell->ft == TABBY_ITR_FX_NONE && target < 0)
				target = c;
		}
		if (!has_b && target >= 0 && (has_c || r == pat->rows - 1)) {
			struct tabby_itr_cell *t;

			if ((uint32_t)target >= pat->width && widen(s, pat) != 0)
				return -1;
			t = &pat->cells[(size_t)r * pat->width + target];
			t->ft = FX('B');
			t->fp = (uint8_t)(R & 0xFF);
			s->jump_pattern = (int)p;
		}
	}
	return 0;
}

/* The order list as the IT rules play it, before the restart rewrite */
static void derive_orders(const tabby_song_sequence *q, uint8_t orders[256])
{
	const int format = q->profile.format;
	uint32_t i;

	memcpy(orders, q->orders, 256);
	if (q->orders_form == TABBY_FORM_IT)
		return;
	if (format == TABBY_SONG_FORMAT_MO3) {
		/* SPEC-load-mo3 4 */
		const int from = q->profile.made_from;
		const int markers = from == TABBY_SONG_FORMAT_IT || from == TABBY_SONG_FORMAT_S3M
			|| from == TABBY_SONG_FORMAT_MTM;

		for (i = 0; i < 256; i++)
			if (i >= q->order_length)
				orders[i] = 255;
			else if (orders[i] >= 240 && !(markers && orders[i] >= 254))
				orders[i] = 254;
	} else if (format == TABBY_SONG_FORMAT_XM) {
		for (i = 0; i < 256; i++)
			if (i >= q->order_length)
				orders[i] = 255;
			else if (orders[i] >= 240)
				orders[i] = 254;
	} else if (format == TABBY_SONG_FORMAT_STM) {
		/* SPEC-load-stm 3: Scream Tracker 2 ends its list with 99 */
		for (i = 0; i < 256; i++)
			if (orders[i] >= 64)
				orders[i] = 255;
	} else if (format == TABBY_SONG_FORMAT_MOD) {
		/* SPEC-load-mod 6.2: skip markers over 0..127, then 255 from the
		 * stored length on */
		for (i = 0; i < 128; i++)
			if (orders[i] >= 240)
				orders[i] = 254;
		for (i = q->order_length; i < 256; i++)
			orders[i] = 255;
	}
}

/* The restart order the rewrite runs with, 0 for no rewrite */
static uint32_t rewrite_order(const tabby_song_sequence *q)
{
	const uint32_t R = q->settings.restart;

	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_XM:
	case TABBY_SONG_FORMAT_669:
	case TABBY_SONG_FORMAT_FAR:
	case TABBY_SONG_FORMAT_MDL:
	case TABBY_SONG_FORMAT_PSM:
		return R;
	case TABBY_SONG_FORMAT_MOD: {
		/* SPEC-load-mod 6.4: only for 0 < R < H, H the highest pattern of
		 * 3.2, which the importer keeps as the pattern count H + 1 */
		const uint32_t h = q->settings.raw_pattern_count ? q->settings.raw_pattern_count - 1u : 0;

		return R < h ? R : 0;
	}
	case TABBY_SONG_FORMAT_MO3: {
		const int from = q->profile.made_from;

		return from == TABBY_SONG_FORMAT_XM || from == TABBY_SONG_FORMAT_MOD || from == TABBY_SONG_FORMAT_MTM
			? R : 0;
	}
	}
	return 0;
}

/* A pattern of an MTM file with fewer than 32 rows is stored with 32: the
 * last one that counts gets a break, on the first channel without an effect
 * (SPEC-load-mtm 7). One an edit added or resized plays as long as it is. */
static int mtm_break(const tabby_song_sequence *q, struct tabby_itr_song *s, uint32_t p,
	struct tabby_itr_pattern *dp)
{
	const int at = tabby_itr_mtm_break_row(q, p, (uint32_t)dp->rows);
	struct tabby_itr_cell *row;
	uint32_t c = 0;

	if (at < 0)
		return 0;
	row = dp->cells + (size_t)at * dp->width;
	while (c < dp->width && (row[c].ft != TABBY_ITR_FX_NONE || row[c].fp != 0))
		c++;
	if (c >= dp->width) {
		if (dp->width == 64)
			return 0;
		if (widen(s, dp) != 0)
			return -1;
		row = dp->cells + (size_t)at * dp->width;
	}
	row[c].ft = FX('C');
	return 0;
}

/* One source-form cell on its own. A 669 or STM pattern is converted as a
 * whole, by its own function. */
static void source_cell(const tabby_song_sequence *q, unsigned gus, const struct tabby_song_cell *in,
	uint32_t channel, struct tabby_itr_song *s, struct tabby_itr_cell *out)
{
	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_XM:
		tabby_itr_xm_cell(in, out, &s->dropped);
		break;
	case TABBY_SONG_FORMAT_MOD:
		tabby_itr_mod_cell(in, out);
		break;
	case TABBY_SONG_FORMAT_MTM:
		mtm_cell(in, out);
		break;
	case TABBY_SONG_FORMAT_OKT:
		okt_cell(in, out);
		break;
	case TABBY_SONG_FORMAT_FAR:
		far_cell(in, out);
		break;
	case TABBY_SONG_FORMAT_MDL:
		mdl_cell(in, out, &s->dropped);
		break;
	case TABBY_SONG_FORMAT_PSM:
	case TABBY_SONG_FORMAT_PSM16:
		psm_cell(q, in, out);
		break;
	case TABBY_SONG_FORMAT_ULT:
		ult_cell(in, out, &s->dropped);
		break;
	case TABBY_SONG_FORMAT_S3M:
		tabby_itr_s3m_cell(in, q->channels[channel].setting, gus, out);
		break;
	case TABBY_SONG_FORMAT_MO3: {
		uint8_t cmds[12];
		const unsigned count = tabby_mo3_commands(in, q->profile.made_from, cmds);

		mo3_entry_cell(cmds, count, count, q->profile.made_from, s, out);
		break;
	}
	default:
		tabby_itr_it_cell(in, out);
		break;
	}
}

void tabby_itr_source_cell(const tabby_song_sequence *q, const struct tabby_song_cell *in, uint32_t channel,
	struct tabby_itr_cell *out)
{
	struct tabby_itr_song counts;

	memset(&counts, 0, sizeof(counts));
	source_cell(q, q->profile.format == TABBY_SONG_FORMAT_S3M ? tabby_s3m_gus(q) : 0, in, channel, &counts, out);
}

/* The cells of pattern p into dp, from the stored form sp. s takes the
 * memory and the counts. */
static int derive_stored(const tabby_song_sequence *q, struct tabby_itr_song *s, uint32_t p,
	const struct tabby_song_pattern *sp, struct tabby_itr_pattern *dp)
{
	const int format = q->profile.format;
	int mtm = 0;
	const unsigned gus = format == TABBY_SONG_FORMAT_S3M ? tabby_s3m_gus(q) : 0;
	size_t k, n;

	dp->rows = -1;
	dp->width = 0;
	dp->cells = NULL;
	if (format == TABBY_SONG_FORMAT_MO3 && !sp->edited)
		return mo3_pattern(q, s, p, dp);
	if (format == TABBY_SONG_FORMAT_669 && sp->form == TABBY_FORM_SOURCE)
		return pattern_669(q, s, p, sp, dp);
	if (format == TABBY_SONG_FORMAT_STM && sp->form == TABBY_FORM_SOURCE)
		return pattern_stm(s, sp, dp);
	dp->rows = sp->rows;
	mtm = format == TABBY_SONG_FORMAT_MTM && sp->form == TABBY_FORM_SOURCE;
	if (!sp->cells || sp->width == 0 || sp->rows == 0)
		return mtm ? mtm_break(q, s, p, dp) : 0;
	n = (size_t)sp->rows * sp->width;
	dp->cells = (struct tabby_itr_cell *)tabby_song_mem_alloc(s->mem, sizeof(*dp->cells) * n);
	if (!dp->cells)
		return -1;
	dp->width = sp->width;
	for (k = 0; k < n; k++) {
		const struct tabby_song_cell *in = &sp->cells[k];
		struct tabby_itr_cell *out = &dp->cells[k];

		if (sp->form == TABBY_FORM_IT)
			tabby_itr_it_cell(in, out);
		else
			source_cell(q, gus, in, (uint32_t)(k % sp->width), s, out);
	}
	return mtm ? mtm_break(q, s, p, dp) : 0;
}

/* The same for the pattern the sequence has; absent when it doesn't */
static int derive_pattern(const tabby_song_sequence *q, struct tabby_itr_song *s, uint32_t p,
	struct tabby_itr_pattern *dp)
{
	if (p < q->pattern_slots && q->patterns[p].rows >= 0)
		return derive_stored(q, s, p, &q->patterns[p], dp);
	dp->rows = -1;
	dp->width = 0;
	dp->cells = NULL;
	return 0;
}

static void itr_init(struct tabby_itr_song *s, struct tabby_song_mem *mem)
{
	uint32_t p;

	memset(s, 0, sizeof(*s));
	s->mem = mem;
	s->jump_pattern = s->copy_of = s->final_order = -1;
	for (p = 0; p < 240; p++)
		s->pat[p].rows = -1;
}

int tabby_itr_derive_stored(const tabby_song_sequence *q, uint32_t p, const struct tabby_song_pattern *stored,
	struct tabby_song_mem *mem, struct tabby_itr_pattern *out)
{
	struct tabby_itr_song s;

	memset(&s, 0, sizeof(s));
	s.mem = mem;
	return derive_stored(q, &s, p, stored, out) != 0 ? TABBY_SONG_ERR_NOMEM : TABBY_SONG_OK;
}

int tabby_itr_mtm_break_row(const tabby_song_sequence *q, uint32_t p, uint32_t rows)
{
	return q->mtm_rows < 1 || q->mtm_rows >= 32 || rows != 32 || p >= q->settings.raw_pattern_count ? -1
		: q->mtm_rows - 1;
}

int tabby_itr_derive_pattern(const tabby_song_sequence *q, uint32_t p, struct tabby_song_mem *mem,
	struct tabby_itr_pattern *out)
{
	struct tabby_itr_song s;

	memset(&s, 0, sizeof(s));
	s.mem = mem;
	return derive_pattern(q, &s, p, out) != 0 ? TABBY_SONG_ERR_NOMEM : TABBY_SONG_OK;
}

void tabby_itr_free_pattern(struct tabby_song_mem *mem, struct tabby_itr_pattern *pat)
{
	tabby_song_mem_free(mem, pat->cells, itr_bytes(pat));
	pat->cells = NULL;
}

int tabby_itr_derive(const tabby_song_sequence *q, struct tabby_song_mem *mem, struct tabby_itr_song *s)
{
	const uint32_t R = rewrite_order(q);
	uint32_t p;

	itr_init(s, mem);
	derive_orders(q, s->orders);
	for (p = 0; p < 240; p++)
		if (derive_pattern(q, s, p, &s->pat[p]) != 0)
			goto nomem;
	for (; q->profile.format == TABBY_SONG_FORMAT_MO3 && p < q->pattern_slots; p++)
		s->mo3_patterns += q->patterns[p].rows >= 0;
	if (R && restart_rewrite(s, q, R) != 0)
		goto nomem;
	return TABBY_SONG_OK;
nomem:
	tabby_itr_free(s);
	return TABBY_SONG_ERR_NOMEM;
}

void tabby_itr_free_patterns(struct tabby_itr_song *s, const uint8_t own[30])
{
	uint32_t p;

	for (p = 0; p < 240; p++)
		if ((own[p >> 3] >> (p & 7)) & 1) {
			tabby_song_mem_free(s->mem, s->pat[p].cells, itr_bytes(&s->pat[p]));
			s->pat[p].cells = NULL;
		}
}

int tabby_itr_update(const struct tabby_itr_song *old, const tabby_song_sequence *now, const uint8_t *changed,
	struct tabby_song_mem *mem, struct tabby_itr_song *s, uint8_t made[30])
{
	const uint32_t R = rewrite_order(now);
	uint32_t p, last = 0;

	itr_init(s, mem);
	memset(made, 0, 30);
	derive_orders(now, s->orders);
	/* The rewrite changes the pattern the song ends in. That one, and the one
	 * it changed before, are derived again; a copy made before goes. */
	while (last < 255 && s->orders[last] < 240 && s->orders[last + 1] < 240)
		last++;
	for (p = 0; p < 240; p++) {
		if (!tabby_changed(changed, p) && (int)p != old->jump_pattern && !(R && p == s->orders[last])) {
			s->pat[p] = old->pat[p];
			continue;
		}
		made[p >> 3] |= (uint8_t)(1u << (p & 7));
		if (derive_pattern(now, s, p, &s->pat[p]) != 0)
			goto nomem;
	}
	if (R) {
		/* a copy goes into a slot nothing had, so s owns it whatever it is */
		const int e = restart_rewrite(s, now, R);

		if (s->copy_of >= 0) {
			p = s->orders[s->final_order];
			made[p >> 3] |= (uint8_t)(1u << (p & 7));
		}
		if (e != 0)
			goto nomem;
	}
	return TABBY_SONG_OK;
nomem:
	tabby_itr_free_patterns(s, made);
	return TABBY_SONG_ERR_NOMEM;
}

static int pattern_empty(const struct tabby_itr_pattern *pat)
{
	size_t k, n;

	if (pat->rows < 0)
		return 1;
	if (pat->rows != 64)
		return 0;
	n = (size_t)pat->rows * pat->width;
	for (k = 0; k < n; k++)
		if (!tabby_itr_cell_empty(&pat->cells[k]))
			return 0;
	return 1;
}

void tabby_itr_counts(const struct tabby_itr_song *s, struct tabby_song_counts *out)
{
	uint32_t p, i;
	int last = -1;

	for (i = 0; i < 256; i++)
		if (s->orders[i] != 255)
			last = (int)i;
	out->orders = (uint32_t)(last + 1);
	out->patterns = 1;
	for (p = 239; p >= 1; p--)
		if (!pattern_empty(&s->pat[p])) {
			out->patterns = p + 1;
			break;
		}
	out->channels = 0;
	for (p = 0; p < 240; p++) {
		const struct tabby_itr_pattern *pat = &s->pat[p];
		size_t r;
		uint32_t c;

		if (pat->rows <= 0 || !pat->cells)
			continue;
		for (r = 0; r < (size_t)pat->rows; r++)
			for (c = 0; c < pat->width; c++) {
				const struct tabby_itr_cell *cell = &pat->cells[r * pat->width + c];

				if ((cell->note != TABBY_NOTE_NONE || cell->instrument != 0 || cell->vt != 0
				     || cell->ft != 0) && c + 1 > out->channels)
					out->channels = c + 1;
			}
	}
}

const char *tabby_itr_volume_name(int vt)
{
	static const char *const n[14] = {
		"-", "v", "p", "a", "b", "c", "d", "e", "f", "g", "h", "$", "<", ">",
	};

	return vt >= 0 && vt < 14 ? n[vt] : NULL;
}

const char *tabby_itr_effect_name(int ft)
{
	static const char *const extra[6] = { "!", "#k", "#l", "(", ")", "?" };

	if (ft == TABBY_ITR_FX_NONE)
		return "-";
	if (ft >= TABBY_ITR_FX_A && ft <= TABBY_ITR_FX_Z)
		return tabby_song_command_name(TABBY_CMD_IT_A + (unsigned)(ft - TABBY_ITR_FX_A));
	if (ft >= TABBY_ITR_FX_SET_VOLUME && ft <= TABBY_ITR_FX_NOOP)
		return extra[ft - TABBY_ITR_FX_SET_VOLUME];
	return NULL;
}
