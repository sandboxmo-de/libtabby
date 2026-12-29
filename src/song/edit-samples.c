/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits of a bank (SPEC-edit 7, 8.3): sample records, waveforms and moves */

#include <math.h>
#include <string.h>

#include "samebits/f64.h"
#include "edit-internal.h"

#define MAX_SAMPLES 65535u
#define MAX_FRAMES 0x10000000u

/* what a record's memory is: its data, and its two kinds of edge record */
enum { KEEP_DATA = 1, KEEP_IT = 2, KEEP_BASS = 4, KEEP_ALL = 7 };

#define LOOP_FLAGS (TABBY_SAMPLE_LOOP | TABBY_SAMPLE_PINGPONG | TABBY_SAMPLE_SUSTAIN | TABBY_SAMPLE_SUS_PINGPONG)
#define FORMAT_FLAGS (TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO)
#define EDIT_FLAGS (LOOP_FLAGS | TABBY_SAMPLE_PAN | TABBY_SAMPLE_ADLIB)

/* ------------------------------------------------------------------------ */
/* Staging */

/* The loudest volume an import gives, a FAR's byte of 255 times 16 */
#define VOLUME_MAX 4080

/* The highest pan an import gives, 4 times an IT's 127. A damaged XM's is UINT32_MAX. */
#define PAN_MAX 508

/* The volume as the format the sample came from stores it, up to the most an import takes
 * from its byte. BASS reads a MOD's byte as it is, and a slide down from one past 64 takes
 * longer to be heard than under the IT rules, so an edited one stops there. */
static uint8_t raw_volume(const struct tabby_song_sample *s)
{
	int v = s->volume / 4, most = 64;

	switch (s->origin) {
	case TABBY_SONG_FORMAT_FAR:
		return (uint8_t)(s->volume / 16);
	case TABBY_SONG_FORMAT_PSM:
		v = s->volume ? (s->volume - 1) / 2 : 0;
		most = 255;
		break;
	case TABBY_SONG_FORMAT_ULT:
	case TABBY_SONG_FORMAT_MDL:
		v = s->volume;
		most = 255;
		break;
	case TABBY_SONG_FORMAT_IT:
	case TABBY_SONG_FORMAT_S3M:
	case TABBY_SONG_FORMAT_MTM:
	case TABBY_SONG_FORMAT_STM:
		most = 255;
		break;
	default:
		break;
	}
	return (uint8_t)(v > most ? most : v);
}

/* The record of a slot the bank doesn't have yet: the defaults, in the format of
 * the bank's other samples */
static void new_record(const tabby_edit *e, struct tabby_song_sample *s)
{
	tabby_song_sample_defaults(s);
	s->origin = e->bank->format;
	/* all of a file's samples follow the same rule */
	if (e->bank->count)
		s->mod_alt = e->bank->samples[0].mod_alt;
	if (s->origin == TABBY_SONG_FORMAT_MO3) {
		s->made_from = e->q->profile.made_from;
		s->mo3_xm = s->made_from == TABBY_SONG_FORMAT_XM;
	}
	s->xm_reached = 1;
}

/* The old number of what's in slot n, after the move if there is one, or 0 */
static uint32_t source(const tabby_edit *e, uint32_t n)
{
	if (e->move_staged)
		return n <= e->from_count && e->from ? e->from[n - 1] : 0;
	return n <= e->bank->count ? n : 0;
}

static struct tabby_staged_sample *stage(tabby_edit *e, uint32_t n)
{
	struct tabby_staged_sample *s;
	uint32_t from;

	if (!e || e->state != TABBY_EDIT_OPEN)
		return NULL;
	if (n < 1 || n > MAX_SAMPLES) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	for (s = e->samples; s; s = s->next)
		if (s->n == n)
			return s;
	s = (struct tabby_staged_sample *)tabby_song_mem_zalloc(&e->mem, sizeof(*s));
	if (!s) {
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
		return NULL;
	}
	s->n = n;
	from = source(e, n);
	if (from)
		s->was = e->bank->samples[from - 1];
	else
		new_record(e, &s->was);
	s->rec = s->was;
	s->next = e->samples;
	e->samples = s;
	return s;
}

struct tabby_song_sample *tabby_edit_sample(tabby_edit *e, uint32_t n)
{
	struct tabby_staged_sample *s = stage(e, n);

	return s ? &s->rec : NULL;
}

/* Stages sample n for a waveform, in place of one staged before */
static struct tabby_staged_sample *stage_waveform(tabby_edit *e, uint32_t n, uint32_t frames, uint32_t flags)
{
	struct tabby_staged_sample *s;

	if (frames > MAX_FRAMES || (flags & ~(uint32_t)(TABBY_DATA_16BIT | TABBY_DATA_STEREO | TABBY_DATA_STOP_VOICES))) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	s = stage(e, n);
	if (!s)
		return NULL;
	if (s->data)
		tabby_song_mem_free(&e->bank->mem, s->data, s->data_bytes);
	s->data = NULL;
	s->lent = NULL;
	s->data_staged = 1;
	s->frames = frames;
	s->data_flags = flags;
	return s;
}

void *tabby_edit_sample_data(tabby_edit *e, uint32_t n, uint32_t frames, uint32_t flags)
{
	struct tabby_staged_sample *s;
	size_t bytes;

	if (!e || e->state != TABBY_EDIT_OPEN)
		return NULL;
	s = stage_waveform(e, n, frames, flags);
	if (!s)
		return NULL;
	/* no frames still give a pointer, to a byte nobody reads */
	bytes = frames ? (size_t)frames << (((flags & TABBY_DATA_16BIT) != 0) + ((flags & TABBY_DATA_STEREO) != 0)) : 1;
	s->data = tabby_song_mem_zalloc(&e->bank->mem, bytes);
	s->data_bytes = bytes;
	if (!s->data)
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
	return s->data;
}

int tabby_edit_sample_borrow(tabby_edit *e, uint32_t n, const void *points, uint32_t frames, uint32_t flags)
{
	struct tabby_staged_sample *s;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if (!points || !frames || ((flags & TABBY_DATA_16BIT) && ((uintptr_t)points & 1)))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	s = stage_waveform(e, n, frames, flags);
	if (!s)
		return e->error;
	s->lent = points;
	return TABBY_SONG_OK;
}

int tabby_edit_renumber_cells(tabby_edit *e, const uint32_t *moved, uint32_t count)
{
	const tabby_song_sequence *q = e->q;
	uint32_t p, r, c;

	for (p = 0; p < q->pattern_slots; p++) {
		const int32_t rows = tabby_song_pattern_rows(q, p);
		struct tabby_song_cell *grid = NULL;

		for (r = 0; r < (uint32_t)(rows > 0 ? rows : 0); r++)
			for (c = 0; c < 64; c++) {
				struct tabby_song_cell cell;
				uint32_t to;

				tabby_song_cell_get(q, p, r, c, &cell);
				to = tabby_moved(moved, count, cell.instrument);
				if (to == cell.instrument)
					continue;
				if (!grid && !(grid = tabby_edit_pattern(e, p, 0, tabby_song_pattern_form(q, p))))
					return e->error;
				/* past what a cell can say, prepare refuses it */
				grid[(size_t)r * 64 + c].instrument = (uint16_t)to;
			}
	}
	return TABBY_SONG_OK;
}

int tabby_edit_take_move(tabby_edit *e, const uint32_t *from, uint32_t count, uint32_t had, uint32_t **out_from,
	uint32_t **out_moved)
{
	uint32_t i;

	for (i = 0; i < count; i++)
		if (from[i] > had)
			return TABBY_SONG_ERR_ARGUMENT;
	*out_from = (uint32_t *)tabby_song_mem_zalloc(&e->mem, sizeof(**out_from) * (count + 1u));
	*out_moved = (uint32_t *)tabby_song_mem_zalloc(&e->mem, sizeof(**out_moved) * (had + 1u));
	if (!*out_from || !*out_moved)
		return TABBY_SONG_ERR_NOMEM;
	for (i = 0; i < count; i++) {
		(*out_from)[i] = from[i];
		/* one that's copied keeps its lowest number */
		if (from[i] && !(*out_moved)[from[i] - 1])
			(*out_moved)[from[i] - 1] = i + 1;
	}
	return TABBY_SONG_OK;
}

int tabby_edit_map_samples(tabby_edit *e, const uint32_t *from, uint32_t count, int fix_references)
{
	int error;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if ((!from && count) || count > MAX_SAMPLES || e->move_staged || e->samples
	    || (fix_references && (e->staged || e->instruments)))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	e->from_count = count;
	e->move_staged = 1;
	e->fix_references = fix_references != 0;
	error = tabby_edit_take_move(e, from, count, e->bank_count, &e->from, &e->moved);
	if (error != TABBY_SONG_OK)
		return tabby_edit_fail(e, error);
	if (fix_references && !(e->q->settings.flags & TABBY_SONG_INSTRUMENTS))
		return tabby_edit_renumber_cells(e, e->moved, e->bank_count);
	return TABBY_SONG_OK;
}

void tabby_edit_samples_end(tabby_edit *e)
{
	if (e->from)
		tabby_song_mem_free(&e->mem, e->from, sizeof(*e->from) * (e->from_count + 1u));
	if (e->moved)
		tabby_song_mem_free(&e->mem, e->moved, sizeof(*e->moved) * (e->bank_count + 1u));
	while (e->samples) {
		struct tabby_staged_sample *s = e->samples;

		e->samples = s->next;
		if (s->data)
			tabby_song_mem_free(&e->bank->mem, s->data, s->data_bytes);
		tabby_song_mem_free(&e->mem, s, sizeof(*s));
	}
}

/* ------------------------------------------------------------------------ */
/* Prepare: the records */

int tabby_edit_text_ok(const char *t)
{
	return memchr(t, 0, TABBY_SONG_TEXT_MAX) != NULL;
}

uint8_t tabby_edit_blank(const char *name)
{
	int i;

	for (i = 0; i < 25 && name[i] == ' '; i++)
		;
	return i == 25 || !name[i];
}

/* The pan as the bank's format stores it (SPEC-edit 8.3) */
static uint8_t raw_pan(const struct tabby_song_sample *s)
{
	const uint32_t pan = s->pan > 255 ? 255 : s->pan;

	if (s->origin == TABBY_SONG_FORMAT_IT)
		return (uint8_t)((s->pan > PAN_MAX ? PAN_MAX : s->pan) / 4 | (s->flags & TABBY_SAMPLE_PAN ? 128 : 0));
	return (uint8_t)pan;
}

/* Whether an MO3's form of the tuning means the record's C5 speed in the edited song too. The
 * word's meaning goes by what an MO3 was made from, and by its version and slides. */
static int mo3_form_fits(const tabby_song_sequence *q, const struct tabby_song_sample *s,
	const struct tabby_song_sample *in)
{
	return q->profile.format == TABBY_SONG_FORMAT_MO3 && s->origin == TABBY_SONG_FORMAT_MO3
		&& in->origin == TABBY_SONG_FORMAT_MO3 && in->made_from == q->profile.made_from && s->made_from == in->made_from
		&& tabby_mo3_c5speed(in->made_from, q->mo3_words_hz, in->mo3_word, in->mo3_transpose) == in->c5speed;
}

/* The tuning's four forms. A C5 speed changed by itself makes it the Hz form, and so does an
 * MO3's form that means something else in this song; in the other two the C5 speed follows, as
 * the importers work it out. */
static int tidy_tuning(const tabby_song_sequence *q, const struct tabby_song_sample *was, struct tabby_song_sample *s,
	const struct tabby_song_sample *in)
{
	const int form = s->tuning != was->tuning || s->relative_note != was->relative_note || s->finetune != was->finetune
		|| s->mod_finetune != was->mod_finetune || s->mod_alt != was->mod_alt
		|| (s->tuning == TABBY_TUNING_MO3 && (in->mo3_word != was->mo3_word || in->mo3_transpose != was->mo3_transpose));

	if (!form) {
		if (s->c5speed != was->c5speed)
			s->tuning = TABBY_TUNING_HZ;
		return 0;
	}
	switch (s->tuning) {
	case TABBY_TUNING_HZ:
		return 0;
	case TABBY_TUNING_XM:
		s->c5speed = tabby_xm_c5speed(s->relative_note * 128 + s->finetune);
		return 0;
	case TABBY_TUNING_MOD:
		s->c5speed = tabby_mod_c5speed(s->mod_finetune, s->mod_alt);
		return 0;
	case TABBY_TUNING_MO3:
		if (mo3_form_fits(q, s, in)) {
			s->mo3_word = in->mo3_word;
			s->mo3_transpose = in->mo3_transpose;
		} else {
			s->tuning = TABBY_TUNING_HZ;
		}
		return 0;
	default:
		return -1;
	}
}

/* The record a staged one becomes: the fields an edit can change, checked and with the
 * stored forms of the changed ones to match. data and format come later. */
static int tidy(const tabby_song_sequence *q, const struct tabby_staged_sample *st, struct tabby_song_sample *out)
{
	const struct tabby_song_sample *was = &st->was, *in = &st->rec;
	struct tabby_song_sample s = *was;

	s.loop_start = in->loop_start;
	s.loop_end = in->loop_end;
	s.sustain_start = in->sustain_start;
	s.sustain_end = in->sustain_end;
	s.flags = (was->flags & ~EDIT_FLAGS) | (in->flags & EDIT_FLAGS);
	s.tuning = in->tuning;
	s.c5speed = in->c5speed;
	s.relative_note = in->relative_note;
	s.finetune = in->finetune;
	s.mod_finetune = in->mod_finetune;
	s.mod_alt = in->mod_alt;
	s.volume = in->volume;
	s.global_volume = in->global_volume;
	s.pan = in->pan;
	s.vib_type = in->vib_type;
	s.vib_rate = in->vib_rate;
	s.vib_depth = in->vib_depth;
	s.vib_speed = in->vib_speed;
	memcpy(s.adlib, in->adlib, sizeof(s.adlib));
	memcpy(s.name, in->name, sizeof(s.name));
	memcpy(s.filename, in->filename, sizeof(s.filename));

	if ((s.volume != was->volume && s.volume > VOLUME_MAX)
	    || (s.pan != was->pan && s.pan > PAN_MAX && s.pan != UINT32_MAX) || s.mod_alt > TABBY_FINETUNE_MTM
	    || !tabby_edit_text_ok(s.name) || !tabby_edit_text_ok(s.filename) || tidy_tuning(q, was, &s, in) < 0)
		return TABBY_SONG_ERR_ARGUMENT;
	/* An empty slot has the model's default byte, which isn't the default volume's in a FAR or
	 * PSM, so there the first waveform sets it too. An MDL's sample without a volume in the
	 * file keeps the default byte. */
	if (s.volume != was->volume || (st->data_staged && st->frames && !was->data
	    && (s.origin == TABBY_SONG_FORMAT_FAR || s.origin == TABBY_SONG_FORMAT_PSM)))
		s.raw_volume = raw_volume(&s);
	/* a MOD's or MTM's byte past 64 comes with the record of its sample */
	if ((s.origin == TABBY_SONG_FORMAT_MOD || s.origin == TABBY_SONG_FORMAT_MTM) && s.volume == 256
	    && in->raw_volume != was->raw_volume && in->raw_volume >= 64)
		s.raw_volume = in->raw_volume;
	if (s.pan != was->pan || (s.flags ^ was->flags) & TABBY_SAMPLE_PAN)
		s.raw_pan = raw_pan(&s);
	if (strcmp(s.name, was->name) != 0)
		s.name_blank = tabby_edit_blank(s.name);
	*out = s;
	return TABBY_SONG_OK;
}

static int same_loops(const struct tabby_song_sample *a, const struct tabby_song_sample *b)
{
	return !((a->flags ^ b->flags) & LOOP_FLAGS) && a->loop_start == b->loop_start && a->loop_end == b->loop_end
		&& a->sustain_start == b->sustain_start && a->sustain_end == b->sustain_end;
}

/* Everything an edit can change but the waveform and the loops */
static int same_values(const struct tabby_song_sample *a, const struct tabby_song_sample *b)
{
	return a->flags == b->flags && a->tuning == b->tuning && a->c5speed == b->c5speed
		&& a->relative_note == b->relative_note && a->finetune == b->finetune && a->mod_finetune == b->mod_finetune
		&& a->mod_alt == b->mod_alt && a->mo3_word == b->mo3_word && a->mo3_transpose == b->mo3_transpose
		&& a->raw_volume == b->raw_volume && a->volume == b->volume
		&& a->global_volume == b->global_volume && a->pan == b->pan
		&& a->vib_type == b->vib_type && a->vib_rate == b->vib_rate && a->vib_depth == b->vib_depth
		&& a->vib_speed == b->vib_speed && !memcmp(a->adlib, b->adlib, sizeof(a->adlib));
}

/* ------------------------------------------------------------------------ */
/* Prepare: the table */

static void *table(struct tabby_song_bank *b, uint32_t count, size_t size)
{
	return tabby_song_mem_zalloc(&b->mem, size * (count ? count : 1));
}

static void free_table(struct tabby_song_bank *b, void *t, uint32_t count, size_t size)
{
	if (t)
		tabby_song_mem_free(&b->mem, t, size * (count ? count : 1));
}

/* Edge records of new record i, for the rule sets the bank serves. For lent points there's
 * only the memory, and fill_lent() does the rest. */
static int make_edges(tabby_song_bank *b, struct tabby_bank_build *bb, uint32_t i)
{
	struct tabby_song_bank *now = &bb->change.now;
	const struct tabby_song_sample *s = &now->samples[i];
	const int lent = (bb->what[i] & TABBY_EDIT_LENT) != 0;

	if (now->edge_it) {
		struct tabby_edge_it *e = &now->edge_it[i];

		memset(e, 0, sizeof(*e));
		if (tabby_song_sample_has_edges(s)) {
			void *block = tabby_song_mem_alloc(&b->mem, tabby_song_edge_it_size(s));

			if (!block)
				return TABBY_SONG_ERR_NOMEM;
			if (lent) {
				e->before = block;
				e->bytes = tabby_song_edge_it_size(s);
			} else {
				tabby_song_edge_it_fill(s, e, block);
			}
			bb->mine[i] |= KEEP_IT;
		}
	}
	if (now->edge_bass) {
		struct tabby_edge_bass *e = &now->edge_bass[i];

		memset(e, 0, sizeof(*e));
		if (tabby_song_sample_has_edges(s)) {
			/* how many there are depends on the points */
			e->room = lent ? TABBY_EDGE_BASS_MAX : tabby_song_edge_bass_list(s, NULL);
			e->ov = (struct tabby_edge_override *)tabby_song_mem_alloc(&b->mem, sizeof(*e->ov) * e->room);
			if (!e->ov)
				return TABBY_SONG_ERR_NOMEM;
			if (!lent)
				e->count = tabby_song_edge_bass_list(s, e->ov);
			bb->mine[i] |= KEEP_BASS;
		}
	}
	return TABBY_SONG_OK;
}

static void free_parts(tabby_song_bank *b, struct tabby_song_bank *t, uint32_t i, int parts)
{
	if ((parts & KEEP_DATA) && t->samples[i].data && t->samples[i].ownership == TABBY_POINTS_OWN)
		tabby_song_mem_free(&b->mem, (void *)t->samples[i].data, t->data_size[i]);
	if ((parts & KEEP_IT) && t->edge_it && t->edge_it[i].before)
		tabby_song_mem_free(&b->mem, t->edge_it[i].before, t->edge_it[i].bytes);
	if ((parts & KEEP_BASS) && t->edge_bass && t->edge_bass[i].ov)
		tabby_song_mem_free(&b->mem, t->edge_bass[i].ov, sizeof(*t->edge_bass[i].ov) * t->edge_bass[i].room);
}

static void free_tables(tabby_song_bank *b, struct tabby_song_bank *t)
{
	free_table(b, t->samples, t->cap, sizeof(*t->samples));
	free_table(b, t->data_size, t->cap, sizeof(*t->data_size));
	free_table(b, t->edge_it, t->count, sizeof(*t->edge_it));
	free_table(b, t->edge_bass, t->count, sizeof(*t->edge_bass));
}

/* Frees parts the edit made for new record i, which something else takes the place of */
static void drop_mine(tabby_song_bank *b, struct tabby_bank_build *bb, uint32_t i, int parts)
{
	free_parts(b, &bb->change.now, i, bb->mine[i] & parts);
	bb->mine[i] &= (uint8_t)~parts;
}

/* New record i from what's in the old slot from. The first slot that names it has its
 * memory, and a copy gets its own. */
static int carry(tabby_edit *e, struct tabby_bank_build *bb, uint32_t i, uint32_t from)
{
	tabby_song_bank *b = e->bank;
	struct tabby_song_bank *now = &bb->change.now;
	const struct tabby_song_sample *s = &b->samples[from - 1];
	void *data;

	now->samples[i] = *s;
	now->data_size[i] = b->data_size[from - 1];
	/* the BASS rules read a MOD's finetunes and volumes from its header, slot by slot */
	if (from != i + 1 && b->format == TABBY_SONG_FORMAT_MOD)
		now->samples[i].edited = 1;
	if (!bb->kept[from - 1]) {
		if (now->edge_it)
			now->edge_it[i] = b->edge_it[from - 1];
		if (now->edge_bass)
			now->edge_bass[i] = b->edge_bass[from - 1];
		bb->kept[from - 1] = KEEP_ALL;
		return TABBY_SONG_OK;
	}
	bb->what[i] = TABBY_EDIT_CHANGED | TABBY_EDIT_DATA;
	if (!s->data)
		return TABBY_SONG_OK;
	now->samples[i].data = NULL;
	now->samples[i].ownership = TABBY_POINTS_OWN;
	if (s->ownership == TABBY_POINTS_BORROWED)
		now->data_size[i] = (size_t)s->length * tabby_song_frame_bytes(s);
	data = tabby_song_mem_alloc(&b->mem, now->data_size[i]);
	if (!data)
		return TABBY_SONG_ERR_NOMEM;
	memcpy(data, s->data, now->data_size[i]);
	now->samples[i].data = data;
	bb->mine[i] = KEEP_DATA;
	return make_edges(b, bb, i);
}

/* One staged sample into the new table */
static int apply_staged(tabby_edit *e, struct tabby_bank_build *bb, const struct tabby_staged_sample *st)
{
	tabby_song_bank *b = e->bank;
	struct tabby_song_bank *now = &bb->change.now;
	const uint32_t i = st->n - 1, from = source(e, st->n);
	const int had = from != 0;
	uint8_t none = 0, *const kept = had && !(bb->what[i] & TABBY_EDIT_DATA) ? &bb->kept[from - 1] : &none;
	struct tabby_song_sample s;
	int error = tidy(e->q, st, &s), adlib, what = 0;

	if (error != TABBY_SONG_OK)
		return error;
	/* a copied slot has data of its own already */
	s.data = now->samples[i].data;
	s.ownership = now->samples[i].ownership;
	s.length = st->was.length;
	adlib = (s.flags & TABBY_SAMPLE_ADLIB) != 0;
	if (st->data_staged || adlib != ((st->was.flags & TABBY_SAMPLE_ADLIB) != 0)) {
		/* the FM synthesizer's voices play a point of their own */
		what |= TABBY_EDIT_DATA;
		drop_mine(b, bb, i, KEEP_DATA);
		if (st->data_flags & TABBY_DATA_STOP_VOICES)
			what |= TABBY_EDIT_STOP;
		s.flags &= ~FORMAT_FLAGS;
		s.length = 0;
		s.data = NULL;
		s.ownership = TABBY_POINTS_OWN;
		if (adlib) {
			s.length = 1;
			s.data = tabby_song_mem_zalloc(&b->mem, 1);
			if (!s.data)
				return TABBY_SONG_ERR_NOMEM;
			bb->mine[i] |= KEEP_DATA;
			now->data_size[i] = 1;
		} else if (st->data_staged && st->frames) {
			if (st->lent) {
				what |= TABBY_EDIT_LENT;
				s.ownership = TABBY_POINTS_BORROWED;
			}
			s.length = st->frames;
			s.flags |= (st->data_flags & TABBY_DATA_16BIT ? TABBY_SAMPLE_16BIT : 0)
				| (st->data_flags & TABBY_DATA_STEREO ? TABBY_SAMPLE_STEREO : 0);
			/* it's the edit's until the commit */
			s.data = st->lent ? st->lent : st->data;
			now->data_size[i] = st->lent ? 0 : st->data_bytes;
		}
		*kept &= (uint8_t)~KEEP_DATA;
	}
	/* a record without data keeps the loop its header had, and so does one whose loop and data
	 * nothing changed */
	if (!what && same_loops(&s, &st->was))
		;
	else if (s.data || s.ownership == TABBY_POINTS_LET_GO)
		tabby_song_loop_fixup(&s);
	else if (what)
		s.loop_start = s.loop_end = s.sustain_start = s.sustain_end = 0, s.flags &= ~LOOP_FLAGS;
	if (!same_loops(&s, &st->was))
		what |= TABBY_EDIT_LOOPS;
	if (s.global_volume != st->was.global_volume)
		what |= TABBY_EDIT_GLOBAL_VOLUME;
	if (what || !had || !same_values(&s, &st->was)) {
		what |= TABBY_EDIT_CHANGED;
		s.edited = 1;
	}
	now->samples[i] = s;
	bb->what[i] |= (uint8_t)what;
	if (what & (TABBY_EDIT_DATA | TABBY_EDIT_LOOPS)) {
		drop_mine(b, bb, i, KEEP_IT | KEEP_BASS);
		*kept &= (uint8_t)~(KEEP_IT | KEEP_BASS);
		return make_edges(b, bb, i);
	}
	return TABBY_SONG_OK;
}

int tabby_edit_bank_build(tabby_edit *e)
{
	tabby_song_bank *b = e->bank;
	struct tabby_bank_build *bb;
	struct tabby_song_bank *was, *now;
	const struct tabby_staged_sample *st;
	uint32_t i;
	int error = TABBY_SONG_OK;

	if (!e->samples && !e->move_staged)
		return TABBY_SONG_OK;
	/* others' references would go wrong unseen */
	if (e->move_staged && b->bound != (uint32_t)(e->q->bank == b) + (uint32_t)(e->ins->bank == b))
		return TABBY_SONG_ERR_ARGUMENT;
	bb = (struct tabby_bank_build *)tabby_song_mem_zalloc(&e->mem, sizeof(*bb));
	if (!bb)
		return TABBY_SONG_ERR_NOMEM;
	e->bank_build = bb;
	bb->old_count = b->count;
	bb->count = e->move_staged ? e->from_count : b->count;
	for (st = e->samples; st; st = st->next)
		if (st->n > bb->count)
			bb->count = st->n;
	bb->change.bank = b;
	was = &bb->change.was;
	now = &bb->change.now;
	*was = *now = *b;
	now->count = bb->count;
	now->cap = bb->count ? bb->count : 1;
	now->samples = (struct tabby_song_sample *)table(b, now->cap, sizeof(*now->samples));
	now->data_size = (size_t *)table(b, now->cap, sizeof(*now->data_size));
	if (b->edge_it)
		now->edge_it = (struct tabby_edge_it *)table(b, bb->count, sizeof(*now->edge_it));
	if (b->edge_bass)
		now->edge_bass = (struct tabby_edge_bass *)table(b, bb->count, sizeof(*now->edge_bass));
	bb->what = (uint8_t *)tabby_song_mem_zalloc(&e->mem, bb->count + 1u);
	bb->mine = (uint8_t *)tabby_song_mem_zalloc(&e->mem, bb->count + 1u);
	bb->kept = (uint8_t *)tabby_song_mem_zalloc(&e->mem, bb->old_count + 1u);
	if (!now->samples || !now->data_size || (b->edge_it && !now->edge_it) || (b->edge_bass && !now->edge_bass)
	    || !bb->what || !bb->mine || !bb->kept)
		return TABBY_SONG_ERR_NOMEM;
	bb->change.what = bb->what;
	bb->change.moved = e->moved;
	bb->change.from = e->from;
	bb->change.from_count = e->from_count;
	bb->change.renumbered = e->fix_references;
	for (i = 0; i < bb->count && error == TABBY_SONG_OK; i++) {
		const uint32_t from = source(e, i + 1);

		if (from) {
			error = carry(e, bb, i, from);
		} else {
			new_record(e, &now->samples[i]);
			bb->what[i] = TABBY_EDIT_CHANGED;
		}
	}
	for (st = e->samples; st && error == TABBY_SONG_OK; st = st->next)
		error = apply_staged(e, bb, st);
	return error;
}

int tabby_sample_stops(const struct tabby_bank_change *c, uint32_t n)
{
	const uint32_t to = tabby_new_number(c, n);
	const struct tabby_song_sample *s;

	if (n < 1 || n > c->was.count || (!c->was.samples[n - 1].data && c->was.samples[n - 1].ownership != TABBY_POINTS_LET_GO))
		return 0;
	if (to < 1 || to > c->now.count)
		return 1;
	s = &c->now.samples[to - 1];
	return (!s->data && s->ownership != TABBY_POINTS_LET_GO) || (c->what[to - 1] & TABBY_EDIT_STOP);
}

int tabby_voice_goes_on(const struct tabby_bank_change *c, uint32_t n, int64_t frame, int released)
{
	const struct tabby_song_sample *s;

	if (tabby_sample_stops(c, n))
		return 0;
	n = tabby_new_number(c, n);
	if (n < 1 || n > c->now.count)
		return 0;
	s = &c->now.samples[n - 1];
	if (!(c->what[n - 1] & (TABBY_EDIT_DATA | TABBY_EDIT_LOOPS)) || frame < (int64_t)s->length)
		return 1;
	return (s->flags & TABBY_SAMPLE_LOOP) || ((s->flags & TABBY_SAMPLE_SUSTAIN) && !released);
}

/* ------------------------------------------------------------------------ */
/* Letting go of borrowed points */

static void forget(struct tabby_song_sample *s)
{
	s->data = NULL;
	s->ownership = TABBY_POINTS_LET_GO;
}

void tabby_song_bank_let_go(tabby_song_bank *b, uint32_t n, int how)
{
	tabby_edit *e = b ? b->edit : NULL;
	struct tabby_bank_build *bb = e && e->state == TABBY_EDIT_PREPARED ? e->bank_build : NULL;
	struct tabby_staged_sample *st;
	struct tabby_song_link *l;
	struct tabby_let_go g;
	uint32_t i;

	if (!b || n > b->count)
		return;
#if TABBY_CHECK_BORROWED
	tabby_points_check(b, n);
#endif
	b->changes++;
	g.bank = b;
	g.n = n;
	g.stop = how == TABBY_LET_GO_STOP;
	g.edit = bb ? &bb->change : NULL;
	/* the users stop voices with the points still there, and go by the bank's records */
	for (l = b->users; l; l = l->next)
		l->user->let_go(l->user, &g);
	for (i = 1; bb && i <= bb->count; i++)
		if (tabby_edit_lets_go(&g, i))
			forget(&bb->change.now.samples[i - 1]);
	for (st = e && e->state != TABBY_EDIT_COMMITTED ? e->samples : NULL; st; st = st->next)
		if (tabby_lets_go(&g, source(e, st->n)))
			st->was.data = st->rec.data = NULL;
	for (i = 1; i <= b->count; i++)
		if (tabby_lets_go(&g, i))
			forget(&b->samples[i - 1]);
}

/* ------------------------------------------------------------------------ */
/* Commit and after */

/* The edge records of new record i, whose points are final now */
static void fill_lent(struct tabby_bank_build *bb, uint32_t i)
{
	struct tabby_song_bank *now = &bb->change.now;
	const struct tabby_song_sample *s = &now->samples[i];

	if (now->edge_it)
		tabby_song_edge_it_fill(s, &now->edge_it[i], now->edge_it[i].before);
	if (now->edge_bass)
		now->edge_bass[i].count = tabby_song_edge_bass_list(s, now->edge_bass[i].ov);
#if TABBY_CHECK_BORROWED
	now->data_size[i] = tabby_points_sum(s);
#endif
}

void tabby_edit_bank_swap(tabby_edit *e)
{
	struct tabby_bank_build *bb = e->bank_build;
	const struct tabby_song_bank *now;
	struct tabby_staged_sample *st;
	tabby_song_bank *b = e->bank;

	if (!bb)
		return;
	now = &bb->change.now;
	for (st = e->samples; st; st = st->next)
		if (bb->what[st->n - 1] & TABBY_EDIT_LENT)
			fill_lent(bb, st->n - 1);
	b->changes++;
	b->samples = now->samples;
	b->data_size = now->data_size;
	b->edge_it = now->edge_it;
	b->edge_bass = now->edge_bass;
	b->count = now->count;
	b->cap = now->cap;
	/* the waveforms are the bank's now, unless nothing took them */
	for (st = e->samples; st; st = st->next)
		if (st->data && b->samples[st->n - 1].data == st->data)
			st->data = NULL;
}

void tabby_edit_bank_drop(tabby_edit *e)
{
	struct tabby_bank_build *bb = e->bank_build;
	uint32_t i;

	if (!bb)
		return;
	if (e->state == TABBY_EDIT_COMMITTED) {
		for (i = 0; i < bb->old_count; i++)
			free_parts(e->bank, &bb->change.was, i, KEEP_ALL & ~bb->kept[i]);
		free_tables(e->bank, &bb->change.was);
	} else {
		if (bb->mine)
			for (i = 0; i < bb->count; i++)
				if (bb->mine[i])
					free_parts(e->bank, &bb->change.now, i, bb->mine[i]);
		free_tables(e->bank, &bb->change.now);
	}
	if (bb->what)
		tabby_song_mem_free(&e->mem, bb->what, bb->count + 1u);
	if (bb->mine)
		tabby_song_mem_free(&e->mem, bb->mine, bb->count + 1u);
	if (bb->kept)
		tabby_song_mem_free(&e->mem, bb->kept, bb->old_count + 1u);
	tabby_song_mem_free(&e->mem, bb, sizeof(*bb));
	e->bank_build = NULL;
}
