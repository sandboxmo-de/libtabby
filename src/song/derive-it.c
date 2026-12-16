/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* What the IT-rules player derives at start (SPEC-song 14.1): the IT-rules
 * form of the cells, the IT-rules order list and the restart rewrite of
 * 14.3. The module API's counts (SPEC-song 15) are computed on this form.
 * IT content needs no conversion; the other formats convert here, each by
 * its importer spec. The player itself doesn't exist yet; the counts and the
 * structural dump use this. */

#include <math.h>
#include <string.h>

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

void tabby_itr_xm_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out, int *dropped)
{
	struct cmd e, v;
	int note = in->note, ins = in->instrument, vt = 0, vp = 0, attempt;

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
	/* 8: v is the volume column, e the effect */
	for (attempt = 0; attempt < 4; attempt++) {
		if (fit(&v, attempt >= 2, &vt, &vp))
			break;
		swap(&e, &v);
	}
	if (attempt == 4) {
		/* 9 */
		if (rank(v.c) > rank(e.c))
			e = v;
		vt = TABBY_ITR_VOL_NONE;
		vp = 0;
		if (dropped)
			(*dropped)++;
	}
	out->note = (uint16_t)note;
	out->instrument = (uint16_t)ins;
	out->vt = (uint8_t)vt;
	out->vp = (uint8_t)vp;
	out->ft = (uint8_t)e.c;
	out->fp = (uint8_t)e.p;
}

/* ------------------------------------------------------------------------ */
/* IT cells: the stored cell, renamed */

static void it_cell(const struct tabby_song_cell *in, struct tabby_itr_cell *out)
{
	out->note = in->note;
	out->instrument = in->instrument;
	out->vt = in->type[0] >= TABBY_CMD_IT_VOLUME && in->type[0] <= TABBY_CMD_IT_VIBRATO_DEPTH
		? (uint8_t)in->type[0] : 0;
	out->vp = in->param[0];
	out->ft = in->type[1] >= TABBY_CMD_IT_A && in->type[1] <= TABBY_CMD_IT_Z
		? (uint8_t)(TABBY_ITR_FX_A + (in->type[1] - TABBY_CMD_IT_A)) : 0;
	out->fp = in->param[1];
}

/* ------------------------------------------------------------------------ */
/* MOD cells (SPEC-load-mod 6.3) */

uint16_t tabby_mod_it_note(uint32_t period)
{
	double n;

	if (period < 14)
		return TABBY_NOTE_NONE;
	n = 12.0 * log2(13696.0 / (double)period);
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

void tabby_itr_free(struct tabby_itr_song *s)
{
	uint32_t p;

	if (!s->mem)
		return;
	for (p = 0; p < 240; p++)
		tabby_song_mem_free(s->mem, s->pat[p].cells,
			sizeof(*s->pat[p].cells) * (size_t)(s->pat[p].rows > 0 ? s->pat[p].rows : 0)
			* s->pat[p].width);
	memset(s, 0, sizeof(*s));
}

int tabby_itr_cell_empty(const struct tabby_itr_cell *c)
{
	return c->note == TABBY_NOTE_NONE && c->instrument == 0 && c->vt == 0 && c->vp == 0
		&& c->ft == 0 && c->fp == 0;
}

/* Widens pattern p to 64 channels, for a B the rewrite puts past its width */
static int widen(struct tabby_itr_song *s, uint32_t p)
{
	struct tabby_itr_pattern *pat = &s->pat[p];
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
static int restart_rewrite(struct tabby_itr_song *s, uint32_t R)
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
	if (p >= 240 || s->pat[p].rows <= 0)
		return 0;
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

			if ((uint32_t)target >= pat->width && widen(s, p) != 0)
				return -1;
			t = &pat->cells[(size_t)r * pat->width + target];
			t->ft = FX('B');
			t->fp = (uint8_t)(R & 0xFF);
		}
	}
	return 0;
}

int tabby_itr_derive(const tabby_song_sequence *q, struct tabby_song_mem *mem, struct tabby_itr_song *s)
{
	const int format = q->profile.format;
	const unsigned gus = tabby_s3m_gus(q);
	uint32_t p, i;

	memset(s, 0, sizeof(*s));
	s->mem = mem;
	for (p = 0; p < 240; p++)
		s->pat[p].rows = -1;

	/* orders */
	memcpy(s->orders, q->orders, 256);
	if (format == TABBY_SONG_FORMAT_XM) {
		for (i = 0; i < 256; i++)
			if (i >= q->order_length)
				s->orders[i] = 255;
			else if (s->orders[i] >= 240)
				s->orders[i] = 254;
	} else if (format == TABBY_SONG_FORMAT_MOD) {
		/* SPEC-load-mod 6.2: skip markers over 0..127, then 255 from the
		 * stored length on */
		for (i = 0; i < 128; i++)
			if (s->orders[i] >= 240)
				s->orders[i] = 254;
		for (i = q->order_length; i < 256; i++)
			s->orders[i] = 255;
	}

	/* cells */
	for (p = 0; p < 240 && p < q->pattern_slots; p++) {
		const struct tabby_song_pattern *sp = &q->patterns[p];
		struct tabby_itr_pattern *dp = &s->pat[p];
		size_t k, n;

		if (sp->rows < 0)
			continue;
		dp->rows = sp->rows;
		if (!sp->cells || sp->width == 0 || sp->rows == 0)
			continue;
		n = (size_t)sp->rows * sp->width;
		dp->cells = (struct tabby_itr_cell *)tabby_song_mem_alloc(mem, sizeof(*dp->cells) * n);
		if (!dp->cells) {
			tabby_itr_free(s);
			return TABBY_SONG_ERR_NOMEM;
		}
		dp->width = sp->width;
		for (k = 0; k < n; k++) {
			if (format == TABBY_SONG_FORMAT_XM)
				tabby_itr_xm_cell(&sp->cells[k], &dp->cells[k], &s->dropped);
			else if (format == TABBY_SONG_FORMAT_MOD)
				tabby_itr_mod_cell(&sp->cells[k], &dp->cells[k]);
			else if (format == TABBY_SONG_FORMAT_S3M)
				tabby_itr_s3m_cell(&sp->cells[k], q->channels[k % sp->width].setting, gus,
					&dp->cells[k]);
			else
				it_cell(&sp->cells[k], &dp->cells[k]);
		}
	}

	/* restart */
	if (format == TABBY_SONG_FORMAT_XM && q->settings.restart != 0
	    && restart_rewrite(s, q->settings.restart) != 0) {
		tabby_itr_free(s);
		return TABBY_SONG_ERR_NOMEM;
	}
	if (format == TABBY_SONG_FORMAT_MOD) {
		/* SPEC-load-mod 6.4: only for 0 < R < H, H the highest pattern of
		 * 3.2, which the importer keeps as the pattern count H + 1 */
		const uint32_t h = q->settings.raw_pattern_count ? q->settings.raw_pattern_count - 1u : 0;
		if (q->settings.restart != 0 && q->settings.restart < h
		    && restart_rewrite(s, q->settings.restart) != 0) {
			tabby_itr_free(s);
			return TABBY_SONG_ERR_NOMEM;
		}
	}
	return TABBY_SONG_OK;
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
