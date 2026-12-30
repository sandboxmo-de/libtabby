/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The IT-rules sequencer (SPEC-player-it-control): the order walk, the tick
 * and its row latch, the cell pass with every effect, notes and
 * instruments, NNA, and the MIDI macros. */

#include <math.h>
#include <string.h>

#include "tabby-internal.h"
#include "player/it/it.h"
#ifndef TABBY_PLAYER_NO_EVENTS
# include "sfx/sfx-internal.h"
#endif

#define FX(c) (TABBY_ITR_FX_A + ((c) - 'A'))
#define NEXT_ORDER_MARKER 0xFFFEu

static int compat(const struct it_engine *en, int flag)
{
	return (en->compat >> flag) & 1;
}

static int insmode(const struct it_engine *en)
{
	return (en->song_flags & TABBY_SONG_INSTRUMENTS) != 0;
}

/* Whether the cell that runs names an instrument; a note from outside can name
 * a sample in either mode */
static int ins_note(const struct it_engine *en)
{
	return insmode(en) && !(en->live && en->live->direct);
}

/* The sample an instrument plays for a note, or the one a note from outside
 * plays in its place */
static uint32_t mapped_sample(const struct it_engine *en, const struct tabby_song_instrument *I, int note)
{
	return en->live && en->live->sample ? en->live->sample : I->sample_map[note - 1];
}

static int oldfx(const struct it_engine *en)
{
	return (en->song_flags & TABBY_SONG_OLD_EFFECTS) != 0;
}

static int compat_gxx(const struct it_engine *en)
{
	return (en->song_flags & TABBY_SONG_COMPAT_GXX) != 0;
}

static int real_note(int n)
{
	return n >= 1 && n <= 120;
}

const struct tabby_song_instrument *it_instrument(const struct it_engine *en, uint32_t n)
{
	if (n < 1 || n > en->ninstruments || !en->recs[en->rec].insset)
		return NULL;
	return en->recs[en->rec].insset->ins[n - 1];
}

const struct tabby_song_sample *it_bank_sample(const tabby_song_bank *bank, uint32_t n)
{
	/* one record for them all: which sample a voice plays goes by its number */
	static const struct tabby_song_sample empty = { .volume = 256, .global_volume = 64, .c5speed = 8363 };

	if (!bank || n < 1)
		return NULL;
	if (n <= bank->count)
		return &bank->samples[n - 1];
	return n <= TABBY_IT_SLOTS ? &empty : NULL;
}

const struct tabby_song_sample *it_sample(const struct it_engine *en, uint32_t n)
{
	return it_bank_sample(en->recs[en->rec].bank, n);
}

const struct tabby_song_instrument *it_voice_instrument(const struct it_engine *en, const struct it_voice *v)
{
	const tabby_song_instruments *set = en->recs[v->ins_rec].insset;

	if (!v->ins || !set || v->ins > set->count)
		return NULL;
	return set->ins[v->ins - 1];
}

const struct tabby_song_sample *it_voice_sample(const struct it_engine *en, const struct it_voice *v)
{
	return it_bank_sample(en->recs[v->smp_rec].bank, v->smp);
}

static int valid_sample(const struct it_engine *en, uint32_t n)
{
	return n >= 1 && (n <= TABBY_IT_SLOTS || n <= en->nsamples);
}

/* Whether an instrument number isn't refused. There may be no instrument there. */
static int instrument_in_range(const struct it_engine *en, uint32_t n)
{
	return n >= 1 && (n <= TABBY_IT_SLOTS || n <= en->ninstruments);
}

/* A bank outside 0..16383 (files write 0xFFFF) means none */
static int has_bank(const struct tabby_song_instrument *I)
{
	return I && I->midi_bank >= 0 && I->midi_bank <= 16383;
}

/* An instrument with a valid MIDI channel, IT's MCh 1..17 (control 3.1.9) */
static int midi_instrument(const struct tabby_song_instrument *I)
{
	return I && ((I->midi_channel_mask >= 1 && I->midi_channel_mask <= 0xFFFF)
		|| I->midi_channel_mask == 0x10011);
}

/* Whether an instrument is exempt from the rules for empty map slots: with
 * tracker_compat none is (control 3.3.2 rule 4) */
static int plays_empty_slots(const struct it_engine *en, const struct tabby_song_instrument *I)
{
	return !en->tracker_compat && midi_instrument(I);
}

/* The note map: model entries are 0..119, the player's notes 1..120 */
static int map_note(const struct tabby_song_instrument *I, int n)
{
	return I->note_map[n - 1] + 1;
}

uint32_t it_draw(struct it_engine *en)
{
	uint32_t s = en->rng;

	if (s == 0)
		s = 0x9E3779B9u;
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	en->rng = s;
	return s >> 1;
}

uint32_t it_tick_length(unsigned rate, uint32_t tempo)
{
	return tempo ? (uint32_t)(rate * 5u * 128u) / (tempo * 256u) : 0;
}

static unsigned order_at(const struct it_player *ip, uint32_t o)
{
	return o < 256 ? ip->itr.orders[o] : 255;
}

uint32_t it_song_rows(const struct tabby_itr_song *s, uint32_t pattern)
{
	if (pattern < 240 && s->pat[pattern].rows >= 1)
		return (uint32_t)s->pat[pattern].rows;
	return 64;
}

uint32_t it_pattern_rows(const struct it_player *ip, uint32_t pattern)
{
	return it_song_rows(&ip->itr, pattern);
}

static void cell_at(const struct it_player *ip, uint32_t pattern, uint32_t row, int ch, struct tabby_itr_cell *out)
{
	const struct tabby_itr_pattern *p;

	memset(out, 0, sizeof(*out));
	if (pattern >= 240)
		return;
	p = &ip->itr.pat[pattern];
	if (p->rows < 1 || !p->cells || row >= (uint32_t)p->rows || (uint32_t)ch >= p->width)
		return;
	*out = p->cells[(size_t)row * p->width + (uint32_t)ch];
}

/* A model note in the player's terms */
static int cell_note(unsigned n)
{
	if (n <= 120)
		return (int)n;
	if (n == TABBY_NOTE_OFF)
		return IT_NOTE_OFF;
	if (n == TABBY_NOTE_CUT)
		return IT_NOTE_CUT;
	return IT_NOTE_FADE;
}

/* ------------------------------------------------------------------------ */
/* Start state (control 4) */

uint32_t it_compat(const struct it_engine *en, uint32_t song)
{
	static const uint32_t set = 1u << TABBY_COMPAT_PERIODS_ARE_HERTZ | 1u << TABBY_COMPAT_IT_INITIAL_NOTE_MEMORY
		| 1u << TABBY_COMPAT_IT_DCT_BEHAVIOUR | 1u << TABBY_COMPAT_IT_SAMPLE_AND_HOLD_PANBRELLO
		| 1u << TABBY_COMPAT_IT_PORTA_NO_NOTE | 1u << TABBY_COMPAT_IT_FIRST_TICK_HANDLING
		| 1u << TABBY_COMPAT_IT_PANBRELLO_HOLD | 1u << TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO
		| 1u << TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL | 1u << TABBY_COMPAT_IT_OFFSET_WITH_INSTR_NUMBER
		| 1u << TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES;

	return en->tracker_compat ? song | set : song;
}

/* The note a channel has before its first one */
static int first_note(const struct it_engine *en)
{
	return compat(en, TABBY_COMPAT_IT_INITIAL_NOTE_MEMORY) ? 1 : 0;
}

void it_voice_init(const struct it_engine *en, struct it_voice *v)
{
	memset(v, 0, sizeof(*v));
	v->note = v->pnote = first_note(en);
	v->cutoff = 127;
	v->vol = 256;
	v->pan = 128;
	v->cvol = 64;
}

void it_reset_voices(struct it_player *ip)
{
	int i;

	ip->live_set = 0;
	memset(ip->keys, 0, sizeof(ip->keys));
	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		it_voice_init(&ip->en, v);
		if (i < IT_CHANNELS) {
			const struct tabby_song_channel *ch = &ip->q->channels[i];

			v->pan = ch->pan;
			v->cvol = ch->volume;
			if (ip->tracker_mute ? (ip->mutes >> i) & 1 : ch->flags & TABBY_CHANNEL_MUTED)
				v->flags |= IT_F_MUTED;
			if (ch->flags & TABBY_CHANNEL_SURROUND)
				v->flags |= IT_F_SURROUND;
		}
	}
}

void it_row_settings(struct it_player *ip)
{
	const struct tabby_song_settings *s = &ip->q->settings;

	/* an edited mono flag is only for players made after it */
	ip->en.song_flags = (s->flags & ~TABBY_SONG_MONO) | (ip->en.song_flags & TABBY_SONG_MONO);
	ip->en.compat = it_compat(&ip->en, s->compat);
	memcpy(ip->macros, ip->q->macros, sizeof(ip->macros));
	ip->row_settings = 0;
}

void it_restart(struct it_player *ip, uint32_t order, uint32_t row)
{
	if (ip->row_settings)
		it_row_settings(ip);
	ip->fresh = 1;
	it_reset_voices(ip);
	ip->en.gvol = ip->q->settings.global_volume;
	ip->en.t.speed = ip->q->settings.speed;
	ip->en.tempo = ip->q->settings.tempo;
	ip->en.pgvol = 0;
	ip->next_order = order - 1;
	ip->next_row = NEXT_ORDER_MARKER;
	ip->break_row = row;
	ip->cur_row = 0;
	ip->en.t.remain = 1;
	ip->repeats = 0;
	ip->en.t.extra = 0;
	ip->frames_left = 0;
	ip->en.last_moved = -1;
	ip->wraps = 0;
	ip->en.dry[0] = ip->en.dry[1] = 0;
	ip->en.rng = ip->seed ? ip->seed : 0x9E3779B9u;
	ip->step_from = UINT32_MAX;
	ip->stopped = 0;
	ip->mode = TABBY_MODE_SONG;
	ip->queued = -1;
	ip->jumped = 0;
	ip->entering = 1;
	ip->next_speed = 0;
	it_update_steered(ip);
	ip->en.t.first = 0;
	ip->loop_running = 0;
	ip->start_count = 0;
	ip->flow_count = 0;
}

/* ------------------------------------------------------------------------ */
/* MIDI macros (control 11) */

static void post_event(struct it_engine *en, const uint8_t *msg, size_t n);

/* Acts on one message (control 11.1) and offers it to the event ring */
static void keep_pending(struct it_engine *en, const uint8_t *msg, size_t n);

static void midi_message(struct it_engine *en, struct it_voice *v, const uint8_t *msg, size_t n, int post)
{
	if (en->midi.keep) {
		if (post && !(n >= 4 && msg[0] == 0xF0 && msg[1] == 0xF0))
			keep_pending(en, msg, n);
		return;
	}
	if (n >= 4 && msg[0] == 0xF0 && msg[1] == 0xF0) {
		if (n == 4 && msg[3] < 0x80 && (msg[2] == 0 || msg[2] == 1)) {
			if (msg[2] == 0)
				v->cutoff = msg[3];
			else
				v->reso = msg[3];
			it_filter_setup(en, v, 256, !(v->flags & IT_F_FILTER));
		}
		return;
	}
	if (n >= 1 && (msg[0] == 0xFA || msg[0] == 0xFC || msg[0] == 0xFF)) {
		int i;

		for (i = 0; i < en->voices; i++) {
			en->v[i].cutoff = 127;
			en->v[i].reso = 0;
		}
	}
	if (post)
		post_event(en, msg, n);
}

/* Evaluates a macro string (control 11.2) for v, the voice of channel c */
static void eval_macro(struct it_engine *en, struct it_voice *v, int c, const uint8_t *str, int param, int note,
	int vel, int u)
{
	const struct tabby_song_instrument *I = NULL;
	uint8_t bytes[40];
	int nb = 0, half = -1, i, has_c = 0, fake;
	unsigned midich;
	uint8_t running = 0;

	/* A last instrument of 0 is in range, so u still names one */
	if (insmode(en) && (!v->lastins || instrument_in_range(en, (uint32_t)v->lastins)))
		I = it_instrument(en, (uint32_t)(u ? u : v->lastins));
	fake = !I || I->midi_channel_mask == 0;
	if (fake)
		midich = 15;
	else if (I->midi_channel_mask >= 0x10000)
		midich = ((unsigned)c - 1u) % 16u;
	else {
		midich = 0;
		while (!((I->midi_channel_mask >> midich) & 1))
			midich++;
	}
	for (i = 0; i < 32 && str[i]; i++) {
		const int ch = str[i];
		int nib = -1, byte = -1;

		if (ch >= '0' && ch <= '9')
			nib = ch - '0';
		else if (ch >= 'A' && ch <= 'F')
			nib = ch - 'A' + 10;
		else if (ch == 'c') {
			nib = (int)midich;
			has_c = 1;
		} else if (ch == 'n')
			byte = (note - 1) & 0xFF;
		else if (ch == 'v')
			byte = vel < 1 ? 1 : vel > 127 ? 127 : vel;
		else if (ch == 'u') {
			const int64_t uv = ((int64_t)v->calc * en->pgvol) * ((int64_t)v->cvol * v->last_ivol) / ((int64_t)1 << 26);
			byte = uv < 1 ? 1 : uv > 127 ? 127 : (int)uv;
		} else if (ch == 'x')
			byte = v->pan < 127 ? v->pan : 127;
		else if (ch == 'y')
			byte = (v->fpan < 127 ? v->fpan : 127) & 0xFF;
		else if (ch == 'a')
			byte = has_bank(I) ? (I->midi_bank >> 7) & 0x7F : 0;
		else if (ch == 'b')
			byte = has_bank(I) ? I->midi_bank & 0x7F : 0;
		else if (ch == 'p')
			byte = I && I->midi_program >= 0 ? I->midi_program & 0x7F : 0;
		else if (ch == 'z')
			byte = param & 0xFF;
		else if (ch == 'h')
			byte = c & 127;
		else if (ch == 'm')
			byte = (v->flags & IT_F_BACKWARDS) ? 1 : 0;
		else if (ch == 'o')
			byte = (v->m_offset >> 8) & 0xFF;
		if (nib >= 0) {
			if (half < 0)
				half = nib;
			else {
				bytes[nb++] = (uint8_t)(half << 4 | nib);
				half = -1;
			}
		} else if (byte >= 0) {
			if (half >= 0) {
				bytes[nb++] = (uint8_t)half;
				half = -1;
			}
			bytes[nb++] = (uint8_t)byte;
		}
	}
	if (half >= 0)
		bytes[nb++] = (uint8_t)half;

	i = 0;
	while (i < nb) {
		uint8_t msg[40];
		int len;

		if (bytes[i] == 0xF0) {
			if (i + 1 < nb && bytes[i + 1] == 0xF0 && nb - i >= 4) {
				len = 4;
				memcpy(msg, bytes + i, 4);
			} else {
				int j = i + 1;

				while (j < nb && bytes[j] != 0xF7)
					j++;
				if (j < nb) {
					len = j - i + 1;
					memcpy(msg, bytes + i, (size_t)len);
				} else {
					len = nb - i + 1;
					memcpy(msg, bytes + i, (size_t)(nb - i));
					msg[len - 1] = 0xF7;
				}
				midi_message(en, v, msg, (size_t)len, !(fake && has_c));
				i += j < nb ? len : nb - i;
				continue;
			}
		} else if (bytes[i] < 0x80) {
			if (!running) {
				i++;
				continue;
			}
			/* the message starts one byte earlier, with the running status */
			msg[0] = running;
			len = 1;
			{
				const int want = running >= 0xC0 && running <= 0xDF ? 2 : 3;
				while (len < want && i < nb)
					msg[len++] = bytes[i++];
			}
			midi_message(en, v, msg, (size_t)len, !(fake && has_c));
			continue;
		} else {
			const uint8_t s = bytes[i];
			int want;

			if (s >= 0xC0 && s <= 0xDF)
				want = 2;
			else if (s == 0xF1 || s == 0xF3)
				want = 2;
			else if (s == 0xF2)
				want = 3;
			else if (s >= 0xF0)
				want = 1;
			else
				want = 3;
			len = want < nb - i ? want : nb - i;
			memcpy(msg, bytes + i, (size_t)len);
			if (s < 0xF0)
				running = s;
		}
		midi_message(en, v, msg, (size_t)len, !(fake && has_c));
		i += len;
	}
}

static const uint8_t *macro_slot(const struct it_engine *en, int slot)
{
	return en->macros + (size_t)slot * 32;
}

/* Zxx (control 11.3) */
static void zxx(struct it_engine *en, struct it_voice *v, int c)
{
	const int xx = v->r_fp;
	int64_t vel = 0;
	int slot;

	if (xx < 0x80)
		slot = IT_MACRO_SFX + (v->macro & 15);
	else
		slot = IT_MACRO_ZXX + (xx - 0x80);
	if (v->smp)
		vel = ((int64_t)(v->vol + v->vswing) * en->gvol) * ((int64_t)v->cvol * v->ivol) / ((int64_t)1 << 20);
	eval_macro(en, v, c, macro_slot(en, slot), xx, v->note, (int)vel, 0);
}

void it_zxx_again(struct it_engine *en, struct it_voice *v, int c)
{
	zxx(en, v, c);
}

/* MIDI events (control 11.5) */
static void post_event(struct it_engine *en, const uint8_t *msg, size_t n)
{
	if (en->midi.posting == IT_POST_KEEP) {
		if (!en->midi.events_on || !en->midi.ring || n == 0)
			return;
		if (msg[0] >= 0x80 && msg[0] <= 0xEF)
			en->midi.used |= (uint16_t)(1u << (msg[0] & 15));
		en->midi.posted++;
		keep_pending(en, msg, n);
		return;
	}
#ifndef TABBY_PLAYER_NO_EVENTS
	tabby_event_ring *r = en->midi.ring;
	size_t pieces, k;

	if (!en->midi.events_on || !en->midi.posting || !r || n == 0)
		return;
	pieces = (n + 6) / 7;
	if ((size_t)tabby_event_room(r) < pieces) {
		tabby_event_drop(r, (uint32_t)pieces);
		return;
	}
	if (msg[0] >= 0x80 && msg[0] <= 0xEF)
		en->midi.used |= (uint16_t)(1u << (msg[0] & 15));
	for (k = 0; k < pieces; k++) {
		const size_t off = k * 7, len = n - off < 7 ? n - off : 7;
		uint32_t id = 0, asset = 0;
		size_t b;

		for (b = 0; b < len && b < 4; b++)
			id |= (uint32_t)msg[off + b] << (8 * b);
		for (b = 4; b < len; b++)
			asset |= (uint32_t)msg[off + b] << (8 * (b - 4));
		asset |= (uint32_t)len << 24;
		if (k + 1 < pieces)
			asset |= 0x80000000u;
		tabby_event_post(r, TABBY_EVENT_SONG_MIDI, id, asset, en->midi.frame, en->midi.at);
	}
	en->midi.posted++;
#else
	(void)en;
	(void)msg;
	(void)n;
#endif
}

static void post_raw(struct it_engine *en, const uint8_t *msg, size_t n)
{
	post_event(en, msg, n);
}

/* The MIDI channel the program check uses (control 11.4) */
static int program_channel(const struct tabby_song_instrument *I, int c)
{
	unsigned m = 0;

	/* an instrument with no MIDI channel shares channel 0's memory */
	if (I->midi_channel_mask == 0)
		return 0;
	if (I->midi_channel_mask >= 0x10000)
		return c % 16;
	while (!((I->midi_channel_mask >> m) & 1))
		m++;
	return (int)m;
}

/* The MIDI-out pass for channel c, whose voice is v, in the row numbered row
 * (control 11.4); cell NULL on a tick without one */
static void midi_out(struct it_engine *en, struct it_voice *v, int c, const struct tabby_itr_cell *cell, int32_t row)
{
	struct it_midi_track *t = &en->midi.mt[c];
	const struct tabby_song_instrument *I;
	struct tabby_itr_cell cl;
	int insno, note, note_on = 0, vel_change = 0;
	uint32_t tmod;
	int had_cell = cell != NULL;

	if (cell) {
		t->cell = *cell;
		t->have_cell = 1;
		en->midi.last_cells_row = row;
	} else {
		if (!t->have_cell || en->midi.last_cells_row != row)
			return;
	}
	cl = t->cell;
	insno = cl.instrument ? cl.instrument : t->ins;
	if (insno == 0 || (uint32_t)insno > en->ninstruments)
		return;
	I = it_instrument(en, (uint32_t)insno);
	if (!I)
		return;
	if (en->t.speed == 0)
		return;
	tmod = en->t.remain % en->t.speed;
	note = cell_note(cl.note);
	if (cl.ft == FX('S') && (cl.fp >> 4) == 0xC) {
		if (tmod == (uint32_t)(cl.fp & 15))
			note = IT_NOTE_CUT;
		else if (tmod != 0)
			return;
	} else if (cl.ft == FX('S') && (cl.fp >> 4) == 0xD) {
		if (tmod != (uint32_t)(cl.fp & 15))
			return;
	} else if (cl.ft == FX('S')) {
		if (tmod != 0)
			return;
	} else if (tmod != 0 && !had_cell) {
		return;
	}
	if (note > 120) {
		if (t->note) {
			eval_macro(en, v, c, macro_slot(en, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
			t->posted = 0;
		}
		t->note = 0;
		t->vel = cl.vt == TABBY_ITR_VOL_VOLUME ? cl.vp : 64;
	} else if (note == 0 && cl.vt == TABBY_ITR_VOL_VOLUME) {
		t->vel = cl.vp;
		vel_change = 1;
	} else if (real_note(note)) {
		if (t->note) {
			eval_macro(en, v, c, macro_slot(en, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
			t->posted = 0;
		}
		t->note = note;
		t->vel = cl.vt == TABBY_ITR_VOL_VOLUME ? cl.vp : 64;
		note_on = 1;
	}
	if (cl.instrument)
		t->ins = cl.instrument;
	{
		const int m = program_channel(I, c);

		if (has_bank(I) && midi_instrument(I)) {
			const int b = I->midi_bank;
			uint8_t msg[3];

			if ((b >> 7) != en->midi.bank_msb[m]) {
				en->midi.bank_msb[m] = b >> 7;
				msg[0] = (uint8_t)(0xB0 + m);
				msg[1] = 0;
				msg[2] = (uint8_t)(b >> 7);
				post_raw(en, msg, 3);
			}
			if ((b & 127) != en->midi.bank_lsb[m]) {
				en->midi.bank_lsb[m] = b & 127;
				msg[0] = (uint8_t)(0xB0 + m);
				msg[1] = 0x20;
				msg[2] = (uint8_t)(b & 127);
				post_raw(en, msg, 3);
			}
		}
		if (I->midi_program != -1 && I->midi_program != en->midi.prog[m]) {
			en->midi.prog[m] = I->midi_program;
			eval_macro(en, v, c, macro_slot(en, IT_MACRO_PROGRAM), I->midi_program, 0, 0, insno);
		}
	}
	if (v->flags & IT_F_MUTED)
		return;
	if (note_on) {
		const int vel = 2 * t->vel < 127 ? 2 * t->vel : 127;
		const uint32_t before = en->midi.posted;

		eval_macro(en, v, c, macro_slot(en, IT_MACRO_NOTE_ON), 0, t->note, vel, insno);
		if (en->midi.posted != before)
			t->posted = 1;
	} else if (vel_change && t->note) {
		const int vel = 2 * t->vel < 127 ? 2 * t->vel : 127;

		eval_macro(en, v, c, macro_slot(en, IT_MACRO_VOLUME), vel, t->note, vel, insno);
	}
}

static void start_macro(struct it_engine *en, struct it_voice *v)
{
	if (!en->midi.started) {
		en->midi.started = 1;
		eval_macro(en, v, 0, macro_slot(en, IT_MACRO_START), 0, 0, 0, 0);
	}
}

/* Keeps a message for the next render call (control 11.5) */
static void keep_pending(struct it_engine *en, const uint8_t *msg, size_t n)
{
	struct it_midi *m = &en->midi;

	if (m->pending_len + 1 + n > m->pending_size)
		return;
	m->pending[m->pending_len++] = (uint8_t)n;
	memcpy(m->pending + m->pending_len, msg, n);
	m->pending_len += n;
}

/* At a seek or load that discards the notes the player was playing: the
 * note-off macros for every channel whose note-on was posted, then all
 * notes off on every MIDI channel used, kept for the next render call.
 * Nothing here acts on the sound. */
void it_seek_midi_flush(struct it_player *ip)
{
	struct it_engine *en = &ip->en;
	int c, m;

	if (!en->midi.events_on)
		return;
	en->midi.keep = 1;
	for (c = 0; c < IT_CHANNELS; c++) {
		struct it_midi_track *t = &en->midi.mt[c];

		if (!t->posted)
			continue;
		t->posted = 0;
		eval_macro(en, &ip->v[c], c, macro_slot(en, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
	}
	en->midi.keep = 0;
	for (m = 0; m < 16; m++) {
		if ((en->midi.used >> m) & 1) {
			uint8_t msg[3];

			msg[0] = (uint8_t)(0xB0 + m);
			msg[1] = 0x7B;
			msg[2] = 0;
			keep_pending(en, msg, 3);
		}
	}
	en->midi.used = 0;
}

void it_midi_post_pending(struct it_engine *en)
{
	struct it_midi *m = &en->midi;
	size_t i = 0;

	if (m->events_on && m->ring) {
		while (i < m->pending_len) {
			const size_t n = m->pending[i];

			post_event(en, m->pending + i + 1, n);
			i += 1 + n;
		}
	}
	m->pending_len = 0;
}

/* ------------------------------------------------------------------------ */
/* Pans, envelopes, key off and note cut (control 9.4, 9.6) */

static void set_sample_flags(struct it_voice *v, const struct tabby_song_sample *s)
{
	v->flags &= ~IT_SAMPLE_FLAGS;
	if (s->flags & TABBY_SAMPLE_16BIT)
		v->flags |= IT_F_16BIT;
	if (s->flags & TABBY_SAMPLE_STEREO)
		v->flags |= IT_F_STEREO;
	if (s->flags & TABBY_SAMPLE_LOOP)
		v->flags |= IT_F_LOOP;
	if (s->flags & TABBY_SAMPLE_PINGPONG)
		v->flags |= IT_F_PINGPONG;
	if (s->flags & TABBY_SAMPLE_SUSTAIN)
		v->flags |= IT_F_SUSTAIN;
	if (s->flags & TABBY_SAMPLE_SUS_PINGPONG)
		v->flags |= IT_F_SUS_PINGPONG;
	if (s->flags & TABBY_SAMPLE_PAN)
		v->flags |= IT_F_PAN;
	if (s->flags & TABBY_SAMPLE_ADLIB)
		v->flags |= IT_F_ADLIB;
}

/* Points a voice at sample number s, record S, from its first frame. Its
 * loop is the caller's to choose. */
static void take_sample(struct it_voice *v, uint32_t s, const struct tabby_song_sample *S)
{
	set_sample_flags(v, S);
	v->smp = s;
	v->has_data = S->data != NULL;
	v->plen = S->length;
	v->pos = 0;
}

/* Makes start..end the voice's active loop; nothing past its end plays.
 * Ping-pong is only ever turned on here: a caller that wants a forward loop
 * for certain clears it first. */
static void activate_loop(struct it_voice *v, uint32_t start, uint32_t end, int pingpong)
{
	v->flags |= pingpong ? IT_F_LOOP | IT_F_PINGPONG : IT_F_LOOP;
	v->loop_start = start;
	v->loop_end = end;
	if (end < v->plen)
		v->plen = end;
}

static void activate_sample_loop(struct it_voice *v, const struct tabby_song_sample *S)
{
	activate_loop(v, S->loop_start, S->loop_end, (S->flags & TABBY_SAMPLE_PINGPONG) != 0);
}

static void activate_sustain_loop(struct it_voice *v, const struct tabby_song_sample *S)
{
	activate_loop(v, S->sustain_start, S->sustain_end, (S->flags & TABBY_SAMPLE_SUS_PINGPONG) != 0);
}

/* ------------------------------------------------------------------------ */
/* Edited samples (SPEC-edit 7.2) */

/* Whether a voice plays a sample of the bank. One that has ended keeps its number. */
static int plays_on(const struct it_engine *en, const struct it_voice *v, const tabby_song_bank *bank)
{
	return v->smp && v->has_data && v->plen && en->recs[v->smp_rec].bank == bank;
}

void it_voice_silence(struct it_engine *en, struct it_voice *v, int muted)
{
	int k;

	for (k = 0; k < 2; k++) {
		if (!muted)
			en->dry[k] = (int32_t)((uint32_t)en->dry[k] + (uint32_t)v->tail[k]);
		v->cur[k] = v->tgt[k] = v->step[k] = v->tail[k] = 0;
	}
	v->pos = 0;
	v->plen = 0;
	v->rampn = 0;
	v->has_data = 0;
	v->flags &= ~IT_F_BACKWARDS;
}

/* Ends the note of a voice an edit stops (SPEC-edit 7.4). The channel has no note, instrument or
 * sample then, as at the song's start, and keeps everything else. Its last value doesn't decay. */
static void stop_voice(const struct it_engine *en, struct it_voice *v)
{
	int k;

	for (k = 0; k < 2; k++)
		v->cur[k] = v->tgt[k] = v->step[k] = v->tail[k] = 0;
	v->rampn = 0;
	v->smp = v->ins = 0;
	v->has_data = 0;
	v->note = v->pnote = first_note(en);
	v->pins = 0;
	v->pos = v->inc = 0;
	v->plen = v->loop_start = v->loop_end = 0;
	v->freq = 0;
	v->fade = 0;
	v->flags = (v->flags & ~IT_F_BACKWARDS) | IT_F_KEYOFF | IT_F_NOTEFADE;
}

void it_voice_leave(const struct it_engine *en, struct it_voice *v, const struct tabby_song_change *change)
{
	const struct tabby_bank_change *c = change->bank;

	/* a voice whose note has ended still has its sample and instrument */
	if ((c && v->smp && en->recs[v->smp_rec].bank == c->bank && tabby_sample_stops(c, v->smp))
	    || (c && plays_on(en, v, c->bank) && !tabby_voice_goes_on(c, v->smp, v->pos >> 32, (v->flags & IT_F_KEYOFF) != 0))
	    || (change->set && v->ins && en->recs[v->ins_rec].insset == change->set->insset
		&& tabby_instrument_gone(change->set, v->ins)))
		stop_voice(en, v);
}

void it_voice_let_go(const struct it_engine *en, struct it_voice *v, const struct tabby_let_go *g)
{
	const struct tabby_song_sample *S;

	if (!v->smp || en->recs[v->smp_rec].bank != g->bank || (g->n && v->smp != g->n))
		return;
	/* a note on an empty sample stays, as in an edit */
	S = tabby_song_bank_sample(g->bank, v->smp);
	if (S && (S->data || S->ownership == TABBY_POINTS_LET_GO))
		stop_voice(en, v);
}

/* The loop a sounding voice should be in: the sustain loop until it's released, then the
 * other one, if the sample has them */
static void follow_loop(struct it_voice *v, const struct tabby_song_sample *S)
{
	const int turning = (v->flags & IT_F_PINGPONG) != 0;
	const int64_t mag = v->inc < 0 ? -v->inc : v->inc;
	int64_t frame = v->pos >> 32, length;

	v->flags &= ~(IT_F_LOOP | IT_F_PINGPONG | IT_F_SUSTAIN | IT_F_SUS_PINGPONG);
	if (S->flags & TABBY_SAMPLE_SUSTAIN)
		v->flags |= IT_F_SUSTAIN;
	if (S->flags & TABBY_SAMPLE_SUS_PINGPONG)
		v->flags |= IT_F_SUS_PINGPONG;
	v->plen = S->length;
	v->loop_start = 0;
	v->loop_end = S->length;
	v->wrapped = 0;
	if ((v->flags & IT_F_SUSTAIN) && !(v->flags & IT_F_KEYOFF))
		activate_sustain_loop(v, S);
	else if (S->flags & TABBY_SAMPLE_LOOP)
		activate_sample_loop(v, S);
	if ((v->flags & IT_F_BACKWARDS) && turning && !(v->flags & IT_F_PINGPONG)) {
		v->flags &= ~IT_F_BACKWARDS;
		v->inc = mag;
	}
	if (!(v->flags & IT_F_LOOP))
		return;
	length = (int64_t)v->loop_end - v->loop_start;
	/* the bound check goes back by one loop at most */
	if (frame - v->loop_start >= 2 * length)
		v->pos = ((v->loop_start + (frame - v->loop_start) % length) << 32) | (v->pos & 0xFFFFFFFF);
	/* as the voice update has it (voice 1.2) */
	if ((mag >> 32) + 1 >= length)
		v->flags &= ~IT_F_LOOP;
}

void it_voice_follow(const struct it_engine *en, struct it_voice *v, const struct tabby_bank_change *c)
{
	const struct tabby_song_sample *S;
	const struct tabby_song_instrument *I;
	const int plays = plays_on(en, v, c->bank);
	const uint32_t was = v->smp;
	int what;

	/* a channel keeps its last sample's number when it's silent too */
	if (en->recs[v->smp_rec].bank == c->bank)
		v->smp = tabby_new_number(c, v->smp);
	if (!plays || v->smp < 1 || v->smp > c->now.count)
		return;
	S = &c->now.samples[v->smp - 1];
	what = c->what[v->smp - 1];
	if (what & TABBY_EDIT_DATA) {
		const int stereo = (S->flags & TABBY_SAMPLE_STEREO) != 0;

		if (stereo && !(v->flags & IT_F_STEREO)) {
			v->hist[1][0] = v->hist[0][0];
			v->hist[1][1] = v->hist[0][1];
		}
		v->flags = (v->flags & ~(IT_F_16BIT | IT_F_STEREO)) | (stereo ? IT_F_STEREO : 0)
			| (S->flags & TABBY_SAMPLE_16BIT ? IT_F_16BIT : 0);
	}
	if (what & TABBY_EDIT_LOOPS)
		follow_loop(v, S);
	else if ((what & TABBY_EDIT_DATA) && v->plen == c->was.samples[was - 1].length)
		v->plen = S->length;     /* it plays to the end of the data */
	if (what & TABBY_EDIT_GLOBAL_VOLUME) {
		I = insmode(en) ? it_voice_instrument(en, v) : NULL;
		v->ivol = I ? (S->global_volume * I->global_volume) >> 7 : S->global_volume;
	}
}

/* An instrument's initial cutoff and resonance, each used when its top bit
 * is set */
static void initial_filter(struct it_voice *v, const struct tabby_song_instrument *I)
{
	if (I->cutoff & 0x80)
		v->cutoff = I->cutoff & 0x7F;
	if (I->resonance & 0x80)
		v->reso = I->resonance & 0x7F;
}

static void instrument_pan(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I,
	const struct tabby_song_sample *S)
{
	int p;

	if (I && (I->flags & TABBY_INS_SET_PAN))
		p = I->pan;
	else if (S && (S->flags & TABBY_SAMPLE_PAN))
		p = (int)S->pan;
	else
		return;
	if (compat(en, TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN))
		v->span = (uint16_t)(((v->pan + 1) & 0x7FFF) | ((v->flags & IT_F_SURROUND) ? 0x8000 : 0));
	else if (en->tracker_compat)
		v->span = 0;
	v->pan = p;
	v->flags &= ~IT_F_SURROUND;
}

static const uint32_t env_on[3] = { IT_F_VOLENV, IT_F_PANENV, IT_F_PITCHENV };

/* All that a note has of its own from its instrument, set again (SPEC-edit 8.1) */
static void edited_in_place(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I,
	const struct tabby_song_sample *S)
{
	int k;

	for (k = 0; k < 3; k++)
		v->flags = I->flags & (TABBY_INS_ENV_ON << (4 * k)) ? v->flags | env_on[k] : v->flags & ~env_on[k];
	if (S) {
		v->ivol = (S->global_volume * I->global_volume) >> 7;
		instrument_pan(en, v, I, S);
	}
	v->reso = 0;
	v->cutoff = 127;
	if (!(I->resonance & 0x80))
		v->flags &= ~IT_F_FILTER;
	initial_filter(v, I);
	/* a filter goes on from the points it has. One that's all the way open isn't set up, and
	 * stays on or off as it is by now. */
	if ((I->cutoff | I->resonance) & 0x80)
		it_filter_setup(en, v, 256, 0);
}

void it_voice_follow_instrument(struct it_engine *en, struct it_voice *v, const struct tabby_set_change *c)
{
	const struct tabby_song_instrument *was, *I;
	const struct tabby_song_sample *S;
	const uint32_t from = v->ins;
	int k, origin;

	if (!from || en->recs[v->ins_rec].insset != c->insset)
		return;
	/* a channel keeps its last instrument's number when it's silent too */
	v->ins = tabby_new_instrument(c, from);
	if (from > c->was.count || !v->ins || v->ins > c->now.count || !v->has_data || !v->plen)
		return;
	was = c->was.ins[from - 1];
	I = c->now.ins[v->ins - 1];
	if (!was || !I || was == I)
		return;
	S = it_voice_sample(en, v);
	/* the envelopes' places are ticks, which stay */
	origin = c->origin ? c->origin[v->ins - 1] : TABBY_INSTRUMENT_CHANGED;
	if (origin == TABBY_INSTRUMENT_FROM_ELSEWHERE)
		return;
	if (origin == TABBY_INSTRUMENT_IN_PLACE) {
		edited_in_place(en, v, I, S);
		return;
	}
	/* an envelope that S7x switched stays so */
	for (k = 0; k < 3; k++)
		if ((was->flags ^ I->flags) & (TABBY_INS_ENV_ON << (4 * k)))
			v->flags = I->flags & (TABBY_INS_ENV_ON << (4 * k)) ? v->flags | env_on[k] : v->flags & ~env_on[k];
	if (S && was->global_volume != I->global_volume)
		v->ivol = (S->global_volume * I->global_volume) >> 7;
	if (was->cutoff != I->cutoff && (I->cutoff & 0x80))
		v->cutoff = I->cutoff & 0x7F;
	if (was->resonance != I->resonance && (I->resonance & 0x80))
		v->reso = I->resonance & 0x7F;
	if ((was->cutoff != I->cutoff || was->resonance != I->resonance) && !(I->flags & TABBY_INS_FILTER)) {
		/* a filter that's all the way open only goes off with a note otherwise */
		if (v->cutoff >= 127 && v->reso <= 0)
			v->flags &= ~IT_F_FILTER;
		else
			it_filter_setup(en, v, 256, !(v->flags & IT_F_FILTER));
	}
	if ((I->flags & TABBY_INS_SET_PAN) && (was->pan != I->pan || !(was->flags & TABBY_INS_SET_PAN))) {
		const uint16_t span = v->span;

		instrument_pan(en, v, I, S);
		/* what a later row goes back to is the channel's own */
		if (span)
			v->span = span;
	}
}

/* Control 9.4. Surround that came on after the pan was saved stays. */
static void restore_pan(struct it_voice *v)
{
	v->pan = (v->span & 0x7FFF) - 1;
	if (v->span & 0x8000)
		v->flags |= IT_F_SURROUND;
	v->span = 0;
}

static void env_reset(struct it_engine *en, struct it_voice *v, int always, int porta)
{
	const struct tabby_song_instrument *I = it_voice_instrument(en, v);
	int e;

	if (v->ins) {
		v->flags |= IT_F_FASTRAMP;
		for (e = 0; e < 3; e++) {
			if (always || !I || !(I->flags & (TABBY_INS_ENV_CARRY << (4 * e))))
				v->env[e] = 0;
			else if (compat(en, TABBY_COMPAT_IT_COMPAT_GXX_CARRY_PORTA_WITH_INS) && porta && compat_gxx(en))
				v->env[e] = en->last_moved >= 0 ? en->v[en->last_moved].env[e] : 0;
		}
	}
	v->fade = 65536;
}

static void key_off(struct it_engine *en, struct it_voice *v)
{
	const struct tabby_song_instrument *I = it_voice_instrument(en, v);

	v->flags |= IT_F_KEYOFF;
	if (insmode(en) && v->ins && !(v->flags & IT_F_VOLENV))
		v->flags |= IT_F_NOTEFADE;
	if (!v->plen)
		return;
	if ((v->flags & IT_F_SUSTAIN) && v->smp) {
		const struct tabby_song_sample *S = it_voice_sample(en, v);

		if (S && (S->flags & TABBY_SAMPLE_LOOP)) {
			if (!(S->flags & TABBY_SAMPLE_PINGPONG))
				v->flags &= ~(IT_F_PINGPONG | IT_F_BACKWARDS);
			v->plen = S->length;
			activate_sample_loop(v, S);
			if ((v->pos >> 32) >= (int64_t)v->plen)
				v->pos = v->pos - ((int64_t)v->plen << 32) + ((int64_t)v->loop_start << 32);
		} else if (S) {
			v->flags &= ~(IT_F_LOOP | IT_F_PINGPONG | IT_F_BACKWARDS);
			v->plen = S->length;
		}
	}
	if (insmode(en) && I && I->fadeout && (I->flags & TABBY_INS_ENV_LOOP))
		v->flags |= IT_F_NOTEFADE;
}

static void note_cut(struct it_voice *v)
{
	if (real_note(v->r_note) && v->r_vt == TABBY_ITR_VOL_TONE_PORTAMENTO)
		return;
	v->flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
	v->inc = 0;
	v->fade = 0;
}

/* ------------------------------------------------------------------------ */
/* NNA (control 9.5) */

int it_free_voice(struct it_engine *en, const struct it_voice *ch)
{
	uint32_t best_score = 64u * 65536u;
	int32_t best_env = 0xFFFFFF;
	int i, best = -1;

	for (i = en->bg; i < en->voices; i++)
		if (!en->v[i].plen && (en->v[i].flags & (IT_F_MUTED | IT_F_NNAMUTE)) != IT_F_MUTED && !en->v[i].front)
			return i;
	if (!ch->fade)
		return -1;
	for (i = en->bg; i < en->voices; i++) {
		const struct it_voice *b = &en->v[i];
		uint32_t score;

		if (b->front)
			continue;
		if (!b->fade) {
			best = i;
			break;
		}
		score = (b->flags & IT_F_NOTEFADE) ? (uint32_t)b->vol * (uint32_t)b->fade : (uint32_t)b->vol * 65536u;
		if (b->flags & IT_F_LOOP)
			score >>= 1;
		if (score < best_score || (score == best_score && b->env[0] > best_env)) {
			best = i;
			best_score = score;
			best_env = b->env[0];
		}
	}
	if (best >= 0)
		en->v[best].flags &= ~IT_F_MUTED;
	return best;
}

static void copy_to_background(struct it_engine *en, struct it_voice *bg, const struct it_voice *ch, int c)
{
	if (bg != ch)
		*bg = *ch;
	bg->flags &= ~(IT_F_VIBRATO | IT_F_TREMOLO | IT_F_PORTA);
	bg->pbr_delta = 0;
	bg->trem_delta = 0;
	bg->owner = c + 1;
	bg->rowcmd = IT_CMD_NONE;
	bg->front = 0;
	if (bg != ch && en->moved)
		en->moved(en, ch, bg);
}

/* Whether two voices' instrument or sample numbers are in the same set or
 * bank. A player's always count as such, an older binding's included. */
static int same_set(const struct it_engine *en, const struct it_voice *w)
{
	return !en->pool || en->recs[w->ins_rec].insset == en->recs[en->rec].insset;
}

static int same_bank(const struct it_engine *en, const struct it_voice *w)
{
	return !en->pool || en->recs[w->smp_rec].bank == en->recs[en->rec].bank;
}

/* Whether a record is the one new notes take theirs from, for a voice whose number is
 * the same. A player's records are the same slots before and after a rebind; a
 * pool's can be of different songs. */
static int same_record(const struct it_engine *en, int rec)
{
	return !en->pool || rec == en->rec;
}

/* The old note of v, channel c's voice, as note n of instrument ins starts */
static void nna(struct it_engine *en, struct it_voice *v, int c, int ins, int n, int force)
{
	const struct tabby_song_instrument *R;
	uint32_t D, Rno;
	int i, vi;

	if (force || !insmode(en)) {
		if (!v->plen || (v->flags & IT_F_MUTED) || (!v->cur[0] && !v->cur[1]))
			return;
		vi = en->pool && !force ? (int)(v - en->v) : it_free_voice(en, v);
		if (en->last_moved == (int)(v - en->v))
			en->last_moved = vi;
		if (vi < 0)
			return;
		copy_to_background(en, &en->v[vi], v, c);
		en->v[vi].fade = 0;
		en->v[vi].flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
		if (v == &en->v[vi])
			return;
		v->plen = 0;
		v->pos = 0;
		v->tail[0] = v->tail[1] = 0;
		v->cur[0] = v->cur[1] = 0;
		return;
	}
	if (!instrument_in_range(en, (uint32_t)ins))
		ins = 0;
	D = v->has_data ? v->smp : 0;
	Rno = ins ? (uint32_t)ins : v->ins;
	R = it_instrument(en, Rno);
	if (!ins_note(en)) {
		D = (uint32_t)ins;
		R = NULL;
	}
	if (!R)
		Rno = 0;
	if (R) {
		const uint32_t m = mapped_sample(en, R, n);

		if (valid_sample(en, m))
			D = m;
		else if (compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !plays_empty_slots(en, R))
			return;
	}
	for (i = en->bg - 1; i < en->voices; i++) {
		/* the channel's own voice comes before its background ones */
		struct it_voice *w = i < en->bg ? v : &en->v[i];
		const struct tabby_song_instrument *J;
		int match = 0;

		if (i >= en->bg && w->owner != c + 1)
			continue;
		if (!(J = it_voice_instrument(en, w)))
			continue;
		switch (J->dct) {
		case 1:
			if (compat(en, TABBY_COMPAT_IT_DCT_BEHAVIOUR))
				match = real_note(n) && w->note == n && Rno == w->ins && same_set(en, w);
			else {
				const int n2 = R ? map_note(R, n) : n;
				match = n2 && w->note == n2 && Rno == w->ins && same_set(en, w);
			}
			break;
		case 2:
			if (compat(en, TABBY_COMPAT_IT_DCT_BEHAVIOUR))
				match = D && w->has_data && w->smp == D && Rno == w->ins && same_bank(en, w) && same_set(en, w);
			else
				match = D && w->has_data && w->smp == D && same_bank(en, w);
			break;
		case 3:
			match = Rno == w->ins && same_set(en, w);
			break;
		default:
			break;
		}
		if (!match)
			continue;
		switch (J->dca) {
		case 0:
			key_off(en, w);
			w->vol = 0;
			break;
		case 1:
			key_off(en, w);
			break;
		case 2:
			w->flags |= IT_F_NOTEFADE;
			break;
		default:
			break;
		}
		if (!w->vol) {
			w->fade = 0;
			w->flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
		}
	}
	if (v->flags & IT_F_MUTED)
		return;
	en->last_moved = -1;
	if (v->inc && v->plen) {
		vi = en->pool ? (int)(v - en->v) : it_free_voice(en, v);
		if (v->ins == Rno && Rno)
			en->last_moved = vi;
		if (vi >= 0) {
			struct it_voice *b = &en->v[vi];

			copy_to_background(en, b, v, c);
			switch (v->nna) {
			case 2:
				key_off(en, b);
				break;
			case 0:
				b->fade = 0;
				b->flags |= IT_F_NOTEFADE;
				break;
			case 3:
				b->flags |= IT_F_NOTEFADE;
				break;
			default:
				break;
			}
			if (!b->vol) {
				b->fade = 0;
				b->flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
			}
			if (v == b)
				return;
			v->plen = 0;
			v->pos = 0;
			v->tail[0] = v->tail[1] = 0;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* Instrument change (control 9.2) and note change (9.3) */

/* Records what a voice has started to play */
static void mark_played(const struct it_engine *en, const struct it_voice *v)
{
	if (en->played && v->has_data && v->plen) {
		tabby_played_mark(en->played, TABBY_PLAYED_SAMPLES, v->smp);
		tabby_played_mark(en->played, TABBY_PLAYED_INSTRUMENTS, v->ins);
	}
}

static void swing_draws(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I)
{
	const double R = 2147483647.0;

	v->vswing = v->pswing = 0;
	if (I->vol_swing) {
		const double d = 2.0 * ((double)it_draw(en) / R) - 1.0;
		v->vswing = (int32_t)floor(((d * I->vol_swing) / 100.0) * v->ivol);
	}
	if (I->pan_swing) {
		const double d = 2.0 * ((double)it_draw(en) / R) - 1.0;
		v->pswing = (int32_t)((d * I->pan_swing) * 4);
	}
}

static void instrument_change(struct it_engine *en, struct it_voice *v, uint32_t i, int porta, int from_cell)
{
	const struct tabby_song_instrument *I = NULL;
	const struct tabby_song_sample *S = NULL;
	uint32_t s = 0;
	const uint32_t smp1 = v->smp;
	const int32_t ivol1 = v->ivol;
	int changed, reset, had_keyoff, sustain, retained = 0;

	if (ins_note(en) ? !instrument_in_range(en, i) : !valid_sample(en, i))
		return;
	if (!v->pnote)
		return;
	if (ins_note(en))
		I = it_instrument(en, i);
	else
		s = valid_sample(en, i) ? i : 0;
	if (I && real_note(v->pnote)) {
		const uint32_t m = mapped_sample(en, I, v->pnote);

		if (compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !plays_empty_slots(en, I) && m == 0) {
			v->ins = i;
			v->ins_rec = en->rec;
			return;
		}
		s = valid_sample(en, m) ? m : 0;
	} else if (ins_note(en)) {
		if (v->pnote > 120)
			return;
		if (compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !I) {
			v->ins = 0;
			v->pins = 0;
			return;
		}
		s = 0;
	}
	S = s ? it_sample(en, s) : NULL;
	if (from_cell && S)
		v->vol = S->volume;
	changed = (I ? i : 0) != v->ins || !same_record(en, v->ins_rec) || !v->has_data;
	v->ins = I ? i : 0;
	v->ins_rec = en->rec;
	v->pins = 0;
	if (S) {
		v->ivol = I ? (S->global_volume * I->global_volume) >> 7 : S->global_volume;
		if (!compat(en, TABBY_COMPAT_IT_PANNING_RESET))
			instrument_pan(en, v, I, S);
	}
	if (compat_gxx(en) && porta && v->smp && s != v->smp && v->inc) {
		s = v->smp;
		S = it_voice_sample(en, v);
		retained = 1;
	}
	if (compat(en, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && I && !changed && s != smp1 && v->smp
	    && !real_note(v->r_note))
		return;
	if (!I && s != smp1 && porta)
		v->flags |= IT_F_NEWNOTE;
	reset = !v->plen || (from_cell && porta && compat_gxx(en))
		|| (from_cell && !porta && (v->flags & (IT_F_KEYOFF | IT_F_NOTEFADE)) && oldfx(en));
	if (I) {
		if (reset) {
			int always;

			if (compat(en, TABBY_COMPAT_IT_CARRY_AFTER_NOTE_OFF))
				always = changed || v->fade == 0 || !real_note(v->r_note);
			else
				always = changed || (v->fade == 0 && !en->tracker_compat) || (v->flags & IT_F_KEYOFF);
			env_reset(en, v, always, porta);
		} else if (!(I->flags & TABBY_INS_ENV_ON)) {
			v->env[0] = 0;
		}
		if (!porta)
			swing_draws(en, v, I);
	} else if (reset) {
		v->flags |= IT_F_FASTRAMP;
	}
	if (!S) {
		v->smp = 0;
		v->ivol = 0;
		return;
	}
	had_keyoff = (v->flags & IT_F_KEYOFF) != 0;
	if (s == v->smp && (retained || same_record(en, v->smp_rec)) && v->has_data && v->plen) {
		if (porta && changed && I && compat(en, TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO))
			v->flags &= ~(IT_F_KEYOFF | IT_F_NOTEFADE);
		if (changed)
			mark_played(en, v);
		return;
	}
	if (porta && !v->plen && compat(en, TABBY_COMPAT_IT_PORTA_NO_NOTE))
		v->inc = 0;
	v->flags &= ~(IT_SAMPLE_FLAGS | IT_F_KEYOFF | IT_F_NOTEFADE | IT_F_VOLENV | IT_F_PANENV | IT_F_PITCHENV);
	if (I) {
		if (I->flags & (TABBY_INS_ENV_ON << 0))
			v->flags |= IT_F_VOLENV;
		if (I->flags & (TABBY_INS_ENV_ON << 4))
			v->flags |= IT_F_PANENV;
		if (I->flags & (TABBY_INS_ENV_ON << 8))
			v->flags |= IT_F_PITCHENV;
		initial_filter(v, I);
	}
	if (v->r_note == IT_NOTE_OFF && oldfx(en) && s != smp1) {
		if (v->smp) {
			const struct tabby_song_sample *C = it_voice_sample(en, v);
			if (C)
				set_sample_flags(v, C);
		}
		if (S->flags & TABBY_SAMPLE_PAN)
			v->pan = (int32_t)S->pan;
		v->ivol = ivol1;
		v->vol = S->volume;
		v->pos = 0;
		return;
	}
	v->avib_depth = v->avib_pos = 0;
	take_sample(v, s, S);
	if (!retained)
		v->smp_rec = en->rec;
	v->c5 = S->c5speed;
	v->loop_start = S->loop_start;
	v->loop_end = S->loop_end;
	/* a slide after a key off doesn't go back into the sustain loop */
	sustain = !porta || (I && !had_keyoff) || !compat(en, TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO);
	if (sustain && (v->flags & IT_F_SUSTAIN))
		activate_sustain_loop(v, S);
	else if (v->flags & IT_F_LOOP)
		activate_sample_loop(v, S);
	/* the new sample sounds even when no note starts it: after a slide, or for an
	 * instrument number alone */
	mark_played(en, v);
}

/* Starts a sample for a note (control 9.3 step 9) */
static void start_sample(const struct it_engine *en, struct it_voice *v, uint32_t s, const struct tabby_song_sample *S)
{
	take_sample(v, s, S);
	v->smp_rec = en->rec;
	v->loop_start = 0;
	v->loop_end = S->length;
	if (v->flags & IT_F_SUSTAIN) {
		v->flags &= ~IT_F_PINGPONG;
		activate_sustain_loop(v, S);
	} else if (v->flags & IT_F_LOOP) {
		activate_sample_loop(v, S);
	}
}

/* What a note that isn't a slide starts over: envelopes, fades, the filter,
 * the volume ramp and, unless it's a retrigger, the vibratos (control 9.3
 * steps 13 and 15) */
static void fresh_note(struct it_engine *en, struct it_voice *v, const struct tabby_song_instrument *I, int retrig)
{
	env_reset(en, v, 0, 0);
	v->flags &= ~(IT_F_NOTEFADE | IT_F_FILTER);
	v->flags |= IT_F_FASTRAMP | IT_F_NEWNOTE;
	v->cur[0] = v->cur[1] = 0;
	if (!retrig)
		v->avib_depth = v->avib_pos = v->vib_pos = 0;
	if (I)
		initial_filter(v, I);
	else
		v->vswing = v->pswing = 0;
}

static void note_change(struct it_engine *en, struct it_voice *v, int note, int porta, int retrig, int keep)
{
	const struct tabby_song_instrument *I;
	const struct tabby_song_sample *S;
	uint32_t s;
	int t;
	int32_t f;

	if (!note)
		return;
	t = note;
	s = v->smp;
	I = ins_note(en) && v->ins ? it_instrument(en, v->ins) : NULL;
	v->ins_rec = en->rec;
	if (I && real_note(note)) {
		const uint32_t m = mapped_sample(en, I, note);

		if (compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !plays_empty_slots(en, I) && m == 0)
			return;
		if (!(keep && porta && v->smp) && valid_sample(en, m))
			s = m;
		note = map_note(I, note);
	}
	if (note > 120) {
		v->pnote = IT_NOTE_OFF;
		if (note == IT_NOTE_OFF) {
			key_off(en, v);
			if (!porta && oldfx(en) && v->r_ins)
				v->flags &= ~(IT_F_NOTEFADE | IT_F_KEYOFF);
		} else if (note == IT_NOTE_CUT) {
			note_cut(v);
		} else if (insmode(en)) {
			v->flags |= IT_F_NOTEFADE;
		}
		return;
	}
	S = s ? it_sample(en, s) : NULL;
	if (!S)
		return;
	if (!porta)
		v->c5 = S->c5speed;
	if (porta && !v->inc && compat(en, TABBY_COMPAT_IT_PORTA_NO_NOTE))
		porta = 0;
	if (note < 1)
		note = 1;
	v->note = t < 1 ? 1 : t > 120 ? 120 : t;
	v->pins = 0;
	f = it_pitch_of_note(en, note, v->c5);
	v->pbr_delta = 0;
	if (f) {
		if (porta && v->freq) {
			v->ptarget = f;
		} else {
			v->ptarget = 0;
			v->freq = f;
		}
		if (!porta || !v->plen) {
			start_sample(en, v, s, S);
			mark_played(en, v);
		}
		if ((v->pos >> 32) >= (int64_t)v->plen)
			v->pos = (int64_t)v->loop_start << 32;
	} else {
		porta = 0;
	}
	if (compat(en, TABBY_COMPAT_IT_PANNING_RESET))
		instrument_pan(en, v, I, S);
	if (compat(en, TABBY_COMPAT_IT_PITCH_PAN_SEPARATION) && I && I->pps) {
		int32_t p;

		if (!v->span)
			v->span = (uint16_t)(v->pan + 1);
		p = v->pan + ((v->note - (int32_t)I->ppc - 1) * I->pps) / 2;
		v->pan = p < 0 ? 0 : p > 256 ? 256 : p;
	}
	if (I)
		v->nna = I->nna;
	if (!(porta && (!compat_gxx(en) || !v->r_ins)))
		v->flags &= ~IT_F_KEYOFF;
	if (!porta)
		fresh_note(en, v, I, retrig);
}

/* Control 8.3 */
static void notes_and_instruments(struct it_engine *en, struct it_voice *v, int c, int *porta)
{
	int note = v->r_note, ins = v->r_ins, p;

	if (ins_note(en) && (real_note(note) || note == 0)) {
		const int k = ins ? ins : v->lastins;

		if (k && !it_instrument(en, (uint32_t)k)) {
			note = 0;
			ins = 0;
		}
	}
	if (ins_note(en) && ins && !real_note(note)) {
		if ((*porta && compat_gxx(en)) || (!*porta && oldfx(en)))
			env_reset(en, v, 1, *porta);
	}
	if (ins && note == 0) {
		if (ins_note(en)) {
			const struct tabby_song_sample *S = it_voice_sample(en, v);

			if (S)
				v->vol = S->volume;
			if ((uint32_t)ins != v->ins
			    || (compat(en, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && !v->has_data))
				note = v->pnote;
		} else {
			if (valid_sample(en, (uint32_t)ins)) {
				v->vol = it_sample(en, (uint32_t)ins)->volume;
				if ((uint32_t)ins != v->smp
				    || (compat(en, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && !v->has_data))
					note = v->pnote;
			}
		}
	}
	if (ins_note(en) ? !instrument_in_range(en, (uint32_t)ins) : !valid_sample(en, (uint32_t)ins))
		ins = 0;
	if (note > 120) {
		if (ins) {
			uint32_t s = 0;

			if (!insmode(en)) {
				s = (uint32_t)ins;
			} else {
				const struct tabby_song_instrument *I = it_instrument(en, (uint32_t)ins);

				if (I && v->note >= 0 && v->note < 120)
					s = I->sample_map[v->note];
			}
			if (valid_sample(en, s))
				v->vol = it_sample(en, s)->volume;
			if (!oldfx(en))
				ins = 0;
		}
	}
	p = v->pnote;
	if (real_note(note)) {
		v->pnote = note;
		if (!*porta)
			nna(en, v, c, ins, note, 0);
		if (en->live)
			v->id = en->live->id;
		else if (!*porta)
			v->id = 0;
		if (v->span)
			restore_pan(v);
	}
	if (ins) {
		const uint32_t before = v->smp;

		instrument_change(en, v, (uint32_t)ins, *porta, 1);
		if (real_note(note))
			v->pins = 0;
		if (compat(en, TABBY_COMPAT_IT_PORTAMENTO_SWAP_RESETS_POS)) {
			if (real_note(note) && v->smp != before)
				v->pos = 0;
		} else if (v->smp != before && real_note(note)) {
			*porta = 0;
		}
	}
	if (note) {
		if (!ins && v->pins && real_note(note)) {
			if (real_note(p) && compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL))
				v->pnote = p;
			instrument_change(en, v, (uint32_t)v->pins, *porta, 0);
			v->pnote = note;
			v->pins = 0;
		}
		note_change(en, v, note, *porta, 0, !ins);
	}
}

/* ------------------------------------------------------------------------ */
/* Effects (control 10) */

static int clamp(int x, int lo, int hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

static void vol_slide(struct it_voice *v, int x, int fr)
{
	const int hi = x >> 4, lo = x & 15;

	if (lo == 0) {
		if (!fr || hi == 0xF)
			v->vol = clamp(v->vol + 4 * hi, 0, 256);
	} else if (hi == 0) {
		if (!fr || lo == 0xF)
			v->vol = clamp(v->vol - 4 * lo, 0, 256);
	} else if (lo == 0xF) {
		if (fr)
			v->vol = clamp(v->vol + 4 * hi, 0, 256);
	} else if (hi == 0xF) {
		if (fr)
			v->vol = clamp(v->vol - 4 * lo, 0, 256);
	}
}

static void d_step(struct it_voice *v, int param, int fr)
{
	if (param)
		v->m_d = param;
	vol_slide(v, v->m_d, fr);
}

static void p_step(struct it_engine *en, struct it_voice *v, int param, int fr)
{
	int x, y, d = 0;

	if (param)
		v->m_p = param;
	if (en->tracker_compat)
		v->pbr_delta = 0;
	x = v->m_p >> 4;
	y = v->m_p & 15;
	if (y == 0xF && x) {
		if (fr)
			d = -4 * x;
	} else if (x == 0xF && y) {
		if (fr)
			d = 4 * y;
	} else if (!fr) {
		d = y ? 4 * y : -4 * x;
	}
	if (d) {
		v->pan = clamp(v->pan + d, 0, 256);
		v->span = 0;
	}
	v->flags &= ~IT_F_SURROUND;
}

static void tone_porta(struct it_engine *en, struct it_voice *v, int g, int fr)
{
	const int hertz = compat(en, TABBY_COMPAT_PERIODS_ARE_HERTZ);

	v->flags |= IT_F_PORTA;
	if (fr || !v->freq || !v->ptarget)
		return;
	if (g == 0 && v->r_ft == FX('L')) {
		if (!compat(en, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES))
			return;
		if ((en->song_flags & TABBY_SONG_LINEAR) && v->freq > 1)
			v->freq--;
		if (v->freq < v->ptarget) {
			v->freq = v->ptarget;
			v->ptarget = 0;
		}
	} else if (g && v->freq < v->ptarget) {
		v->freq = it_slide(en, v, v->freq, hertz ? 4 * g : -4 * g, 1);
		if (v->freq >= v->ptarget) {
			v->freq = v->ptarget;
			v->ptarget = 0;
		}
	} else if (g) {
		v->freq = it_slide(en, v, v->freq, hertz ? -4 * g : 4 * g, 1);
		if (v->freq < v->ptarget) {
			v->freq = v->ptarget;
			v->ptarget = 0;
		}
	}
}

static void vibrato_setup(struct it_voice *v, int param)
{
	if (param & 15)
		v->vib_depth = 4 * (param & 15);
	if (param >> 4)
		v->vib_speed = param >> 4;
	v->flags |= IT_F_VIBRATO;
}

static const uint8_t volcol_porta[16] = { 0, 1, 4, 8, 16, 32, 64, 96, 128, 255, 255, 255, 255, 255, 255, 255 };

/* Control 8.2 step 6 */
static void porta_memory(struct it_engine *en, struct it_voice *v)
{
	const int gxx = compat_gxx(en);

	if (v->r_ft == FX('G') || v->r_ft == FX('L')) {
		const int g = v->r_ft == FX('G') ? v->r_fp : 0;

		if (g)
			v->m_g = g;
		else if (!gxx)
			v->m_g = v->m_ef;
		if (!gxx)
			v->m_ef = v->m_g;
	}
	if (v->r_vt == TABBY_ITR_VOL_TONE_PORTAMENTO) {
		if (v->r_vp)
			v->m_g = volcol_porta[v->r_vp & 15];
		if (!gxx)
			v->m_ef = v->m_g;
	}
	if ((v->r_vt == TABBY_ITR_VOL_PITCH_DOWN || v->r_vt == TABBY_ITR_VOL_PITCH_UP) && v->r_vp) {
		v->m_ef = 4 * v->r_vp;
		if (!gxx && v->r_ft != FX('G') && v->r_ft != FX('L'))
			v->m_g = v->m_ef;
	}
	if ((v->r_ft == FX('E') || v->r_ft == FX('F')) && v->r_fp) {
		v->m_ef = v->r_fp;
		if (!gxx)
			v->m_g = v->m_ef;
	}
}

static void volume_column(struct it_engine *en, struct it_voice *v, int start, int fr)
{
	const int p = v->r_vp;
	const int dps = compat(en, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	const int ftick = compat(en, TABBY_COMPAT_IT_FIRST_TICK_HANDLING);
	/* the start tick volume c, d, e, f and g go by: the first-tick flag
	 * when kITFirstTickHandling is clear (control 3.1.6) */
	const int start2 = ftick ? start : en->t.first;

	switch (v->r_vt) {
	case TABBY_ITR_VOL_VOLUME:
		if (start) {
			v->vol = 4 * (p < 64 ? p : 64);
			v->flags |= IT_F_FASTRAMP;
		}
		break;
	case TABBY_ITR_VOL_PAN:
		if (start) {
			v->pan = 4 * (p < 64 ? p : 64);
			v->span = 0;
			v->pswing = 0;
			v->pbr_delta = 0;
			v->flags |= IT_F_FASTRAMP;
			v->flags &= ~IT_F_SURROUND;
		}
		break;
	case TABBY_ITR_VOL_FINE_UP:
	case TABBY_ITR_VOL_FINE_DOWN:
		if (start) {
			int x;

			if (p)
				v->m_vslide = p;
			x = p ? p : v->m_vslide;
			v->vol = clamp(v->vol + (v->r_vt == TABBY_ITR_VOL_FINE_UP ? 4 : -4) * x, 0, 256);
		}
		break;
	case TABBY_ITR_VOL_SLIDE_UP:
	case TABBY_ITR_VOL_SLIDE_DOWN:
		if (start && p)
			v->m_vslide = p;
		if (!start2)
			v->vol = clamp(v->vol + (v->r_vt == TABBY_ITR_VOL_SLIDE_UP ? 4 : -4) * v->m_vslide, 0, 256);
		break;
	case TABBY_ITR_VOL_PITCH_DOWN:
	case TABBY_ITR_VOL_PITCH_UP:
		if (!dps && p)
			v->m_ef = 4 * p;
		if (!start2 && !fr)
			v->freq = it_slide(en, v, v->freq, (v->r_vt == TABBY_ITR_VOL_PITCH_UP ? 4 : -4) * v->m_ef, 0);
		break;
	case TABBY_ITR_VOL_TONE_PORTAMENTO:
		if (!dps) {
			int q = volcol_porta[p & 15];

			if (!compat_gxx(en)) {
				if (!q)
					q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		if (!start2)
			tone_porta(en, v, v->m_g, fr);
		break;
	case TABBY_ITR_VOL_VIBRATO_DEPTH:
		vibrato_setup(v, p);
		break;
	case TABBY_ITR_VOL_VIBRATO_SPEED:
		v->vib_speed = p;
		break;
	case TABBY_ITR_VOL_PAN_SLIDE_LEFT:
		p_step(en, v, 16 * p + 15, en->t.first);
		break;
	case TABBY_ITR_VOL_PAN_SLIDE_RIGHT:
		p_step(en, v, 0xF0 + (p & 15), en->t.first);
		break;
	default:
		break;
	}
}

static void pattern_loop(struct it_player *ip, struct it_voice *v, int x)
{
	if (x == 0) {
		v->pl_row = (int)ip->cur_row;
		return;
	}
	if (v->pl_count) {
		if (--v->pl_count == 0) {
			v->pl_row = (int)ip->cur_row + 1;
			return;
		}
	} else {
		v->pl_count = x;
	}
	ip->next_row = (uint32_t)v->pl_row - 1;
}

static void s_effect(struct it_engine *en, struct it_voice *v, int c, int param)
{
	const int x = param & 15;
	int i;

	switch (param >> 4) {
	case 0x1:
		if (x)
			v->flags |= IT_F_GLISSANDO;
		else
			v->flags &= ~IT_F_GLISSANDO;
		break;
	case 0x3:
		v->vib_type = x;
		break;
	case 0x4:
		v->trem_type = x;
		break;
	case 0x5:
		v->pbr_type = x < 4 ? x : 0;
		v->pbr_pos = 0;
		break;
	case 0x6:
		if (en->t.first && en->song) {
			en->t.extra += (uint32_t)x;
			en->t.remain += (uint32_t)x;
		}
		break;
	case 0x7:
		if (!en->t.first)
			break;
		if (x <= 2) {
			for (i = en->bg; i < en->voices; i++) {
				struct it_voice *b = &en->v[i];

				if (b->owner != c + 1)
					continue;
				if (x == 0) {
					b->flags |= IT_F_NOTEFADE;
					b->fade = 0;
				} else if (x == 1) {
					key_off(en, b);
				} else {
					b->flags |= IT_F_NOTEFADE;
				}
			}
		} else if (x <= 6) {
			v->nna = x - 3;
		} else if (x <= 12) {
			static const uint32_t env[3] = { IT_F_VOLENV, IT_F_PANENV, IT_F_PITCHENV };
			const uint32_t f = env[(x - 7) / 2];

			if ((x - 7) & 1)
				v->flags |= f;
			else
				v->flags &= ~f;
		}
		break;
	case 0x8:
		if (en->t.first) {
			v->pan = 16 * x + 8;
			v->flags &= ~IT_F_SURROUND;
			v->pbr_delta = 0;
			v->span = 0;
			v->flags |= IT_F_FASTRAMP;
			v->pswing = 0;
		}
		break;
	case 0x9:
		if (!en->t.first)
			break;
		if (x == 0) {
			v->flags &= ~IT_F_SURROUND;
			v->span = 0;
		} else if (x == 1) {
			v->flags |= IT_F_SURROUND;
			v->pan = 128;
			v->span = 0;
			if (en->tracker_compat)
				v->pbr_delta = 0;
		} else if (x == 0xE) {
			v->flags &= ~IT_F_BACKWARDS;
		} else if (x == 0xF) {
			if (v->pos == 0 && v->plen && (real_note(v->r_note) || !(v->flags & IT_F_LOOP)))
				v->pos = ((int64_t)(v->plen - 1) << 32) | 0xFFFFFFFFll;
			v->flags |= IT_F_BACKWARDS;
		}
		break;
	case 0xA:
		if (en->t.first)
			v->m_offset = (v->m_offset & 0xFFFFu) | ((uint32_t)x << 16);
		break;
	case 0xB:
		if (en->t.first && en->song && en->song->mode != TABBY_MODE_ROW)
			pattern_loop(en->song, v, x);
		break;
	case 0xC:
		if (en->t.first) {
			v->cut = x ? x : 1;
		} else {
			v->cut = (int)((uint32_t)v->cut - 1u);
			if (v->cut == 0)
				note_cut(v);
		}
		break;
	case 0xE:
		if (en->t.first && en->song && en->song->mode != TABBY_MODE_ROW && en->song->repeats == 0)
			en->song->repeats = x + 1;
		break;
	case 0xF:
		v->macro = x;
		break;
	default:
		break;
	}
}

static void effect(struct it_engine *en, struct it_voice *v, int c)
{
	struct it_player *song = en->song;
	const int p = v->r_fp;
	const int first = en->t.first, fr = en->t.first || en->t.row_pass;
	const int dps = compat(en, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	int x, y;

	switch (v->r_ft) {
	case FX('A'):
		if (first && p && song)
			en->t.speed = en->t.remain = (uint32_t)p;
		break;
	case FX('B'):
		if (!song)
			break;
		if (song->mode == TABBY_MODE_ROW)
			break;
		if (song->next_order >= (uint32_t)p)
			song->jumped_back = 1;
		if (!song->ignore_back || song->next_order < (uint32_t)p) {
			song->next_order = (uint32_t)p - 1;
			song->jumped = 1;
		}
		song->next_row = NEXT_ORDER_MARKER;
		break;
	case FX('D'):
		d_step(v, p, fr);
		break;
	case FX('E'):
	case FX('F'): {
		const int down = v->r_ft == FX('E');
		int m;

		if (!dps && p)
			v->m_ef = p;
		m = v->m_ef;
		if ((m >> 4) == 0xE || (m >> 4) == 0xF) {
			const int y = (m >> 4) == 0xE ? (m & 15) : 4 * (m & 15);

			if (fr && v->freq && (m & 15)) {
				v->freq = it_slide(en, v, v->freq, down ? -y : y, 0);
				if (!compat(en, TABBY_COMPAT_PERIODS_ARE_HERTZ) && !(en->song_flags & TABBY_SONG_LINEAR)
				    && v->freq > 65535)
					v->freq = 65535;
			}
		} else if (!fr) {
			v->freq = it_slide(en, v, v->freq, down ? -4 * m : 4 * m, 0);
		}
		break;
	}
	case FX('G'):
		if (!dps) {
			int q = p;
			if (!compat_gxx(en)) {
				if (!q)
					q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		tone_porta(en, v, v->m_g, fr);
		break;
	case FX('H'):
		vibrato_setup(v, p);
		break;
	case FX('I'):
		if (first) {
			int m = p;

			if (!m)
				m = v->m_i;
			else if (!oldfx(en))
				m = m - ((m >> 4) ? 0x10 : 0) - ((m & 15) ? 1 : 0);
			v->m_i = m;
			v->tremor |= 128;
		}
		v->rowcmd = IT_CMD_TREMOR;
		break;
	case FX('J'):
		v->rowcmd = IT_CMD_ARPEGGIO;
		if (first && p)
			v->m_j = p;
		break;
	case FX('K'):
		d_step(v, p, fr);
		v->flags |= IT_F_VIBRATO;
		break;
	case FX('L'):
		if (!dps) {
			int q = 0;
			if (!compat_gxx(en)) {
				q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		tone_porta(en, v, v->m_g, fr);
		d_step(v, p, fr);
		break;
	case FX('M'):
		if (first && p <= 64) {
			v->cvol = p;
			v->flags |= IT_F_FASTRAMP;
		}
		break;
	case FX('N'):
		if (p)
			v->m_n = p;
		x = v->m_n >> 4;
		y = v->m_n & 15;
		if (y == 0xF && x) {
			if (fr)
				v->cvol += x;
		} else if (x == 0xF && y) {
			if (fr)
				v->cvol -= y;
		} else if (!fr) {
			v->cvol += y ? -y : x;
		}
		v->cvol = clamp(v->cvol, 0, 64);
		break;
	case FX('O'):
		if (first) {
			int n;

			if (p)
				v->m_offset = (v->m_offset & ~0xFF00u) | ((uint32_t)p << 8);
			if (compat(en, TABBY_COMPAT_IT_OFFSET_WITH_INSTR_NUMBER))
				n = v->r_ins ? v->pnote : v->r_note;
			else
				n = v->r_note;
			if (real_note(n)) {
				if (v->m_offset > v->plen)
					v->pos = oldfx(en) ? (int64_t)v->plen << 32 : 0;
				else
					v->pos = (int64_t)v->m_offset << 32;
			}
		}
		break;
	case FX('P'):
		p_step(en, v, p, fr);
		break;
	case FX('Q'):
		if (p)
			v->m_q = p;
		x = v->m_q >> 4;
		y = v->m_q & 15;
		if (first && v->r_note) {
			v->retrig = y;
		} else {
			v->retrig--;
			if (v->retrig <= 0) {
				int n;
				int32_t f;

				/* the counter stays down while the position is exactly 0 */
				if (en->tracker_compat && compat(en, TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG) && !v->pos)
					break;
				v->retrig = y;
				if (!en->tracker_compat && compat(en, TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG) && !v->plen
				    && !midi_instrument(it_voice_instrument(en, v)))
					break;
				if (x) {
					static const int add[16] = { 0, -4, -8, -16, -32, -64, 0, 0, 0, 4, 8, 16, 32, 64, 0, 0 };
					static const int mul[16] = { 0, 0, 0, 0, 0, 0, 10, 8, 0, 0, 0, 0, 0, 0, 24, 32 };
					int vol = v->vol;

					if (mul[x])
						vol = (vol * mul[x]) >> 4;
					else
						vol += add[x];
					v->vol = clamp(vol, 0, 256);
					v->flags |= IT_F_FASTRAMP;
				}
				n = v->pnote;
				f = v->freq;
				if (real_note(n) && v->plen)
					nna(en, v, c, 0, n, 1);
				note_change(en, v, n, 1, 1, 0);
				if (f && !v->r_note)
					v->freq = f;
				v->pos = 0;
			}
		}
		break;
	case FX('R'):
		if (p & 15)
			v->trem_depth = 4 * (p & 15);
		if (p >> 4)
			v->trem_speed = p >> 4;
		v->flags |= IT_F_TREMOLO;
		if (!(fr && oldfx(en))) {
			const int pos = v->trem_pos & 255;

			v->trem_pos = (pos + 4 * v->trem_speed) & 255;
			v->trem_delta = (it_wave(en, v->trem_type, pos) * v->trem_depth) >> 5;
		}
		break;
	case FX('S'):
		s_effect(en, v, c, v->m_s);
		break;
	case FX('T'):
		if (!song)
			break;
		if (first) {
			if (p)
				v->m_t = p;
			if (v->m_t >= 0x20)
				en->tempo = (uint32_t)v->m_t;
		} else {
			const int m = v->m_t;

			if ((m >> 4) == 0) {
				int t = (int)en->tempo - (m & 15);
				en->tempo = (uint32_t)(t < 32 ? 32 : t);
			} else if ((m >> 4) == 1) {
				int t = (int)en->tempo + (m & 15);
				en->tempo = (uint32_t)(t > 255 ? 255 : t);
			}
		}
		break;
	case FX('U'):
		if (p & 15)
			v->vib_depth = p & 15;
		if (p >> 4)
			v->vib_speed = p >> 4;
		v->flags |= IT_F_VIBRATO;
		break;
	case FX('V'):
		if (en->t.row_pass && p <= 128 && song)
			en->gvol = p;
		break;
	case FX('W'):
		if (!song)
			break;
		if (p)
			v->m_w = p;
		x = v->m_w >> 4;
		y = v->m_w & 15;
		if (y == 0xF && x) {
			if (first)
				en->gvol += x;
		} else if (x == 0xF && y) {
			if (first)
				en->gvol -= y;
		} else if (!first) {
			en->gvol += x ? x : -y;
		}
		en->gvol = clamp(en->gvol, 0, 128);
		break;
	case FX('X'):
		if (first) {
			v->pan = p;
			v->flags &= ~IT_F_SURROUND;
			v->pbr_delta = 0;
			v->span = 0;
			v->pswing = 0;
			v->flags |= IT_F_FASTRAMP;
		}
		break;
	case FX('Y'):
		if (p & 15)
			v->pbr_depth = p & 15;
		if (p >> 4)
			v->pbr_speed = p >> 4;
		if (v->pbr_type == 3) {
			const int val = (int)(it_draw(en) % 128) - 64;

			if (compat(en, TABBY_COMPAT_IT_SAMPLE_AND_HOLD_PANBRELLO)) {
				if (v->pbr_pos == 0 || v->pbr_pos >= v->pbr_speed) {
					v->pbr_pos = 0;
					v->pbr_held = val;
				}
				v->pbr_pos++;
				v->pbr_delta = en->tracker_compat ? val : v->pbr_held;
			} else {
				v->pbr_pos += v->pbr_speed;
				v->pbr_delta = val;
			}
		} else {
			v->pbr_delta = it_wave(en, v->pbr_type, v->pbr_pos & 255);
			v->pbr_pos += v->pbr_speed;
		}
		break;
	case FX('Z'):
		if (first)
			zxx(en, v, c);
		break;
	case TABBY_ITR_FX_SET_VOLUME:
		if (first) {
			v->vol = p < 64 ? 4 * p : 256;
			v->flags |= IT_F_FASTRAMP;
		}
		break;
	case TABBY_ITR_FX_KEY_OFF:
		if (en->t.speed - en->t.remain == (uint32_t)p)
			key_off(en, v);
		break;
	case TABBY_ITR_FX_ENV_POS:
		if (first) {
			v->env[0] = v->env[1] = v->env[2] = p;
			if (insmode(en) && v->ins) {
				const struct tabby_song_instrument *I = it_voice_instrument(en, v);

				if (I && (v->flags & IT_F_PANENV) && I->env[TABBY_ENV_PAN].nodes
				    && p > I->env[TABBY_ENV_PAN].ticks[I->env[TABBY_ENV_PAN].nodes - 1])
					v->flags &= ~IT_F_PANENV;
			}
		}
		break;
	case TABBY_ITR_FX_NOTE_SLIDE_UP:
	case TABBY_ITR_FX_NOTE_SLIDE_DOWN:
		if (fr) {
			if (p >> 4)
				v->ns_speed = p >> 4;
			if (p & 15)
				v->ns_step = p & 15;
			v->ns_count = (uint32_t)v->ns_speed;
		} else if (--v->ns_count == 0) {
			const int n = it_note_of_pitch(en, v->freq, v->c5);

			v->ns_count = (uint32_t)v->ns_speed;
			v->freq = it_pitch_of_note(en, v->r_ft == TABBY_ITR_FX_NOTE_SLIDE_UP ? n + v->ns_step : n - v->ns_step, v->c5);
		}
		break;
	default:
		break;
	}
}

/* ------------------------------------------------------------------------ */
/* The cell pass (control 8) */

/* With kITEmptyNoteMapSlotIgnoreCell, whether the cell's instrument has no
 * sample for its note, which drops the cell's effects */
static int empty_slot(const struct it_engine *en, struct it_voice *v)
{
	const struct tabby_song_instrument *I;
	const int n = v->r_note ? v->r_note : v->pnote;

	if (!v->r_ins || !compat(en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL) || !ins_note(en))
		return 0;
	I = it_instrument(en, (uint32_t)v->r_ins);
	if (!I || plays_empty_slots(en, I) || !real_note(n) || mapped_sample(en, I, n) != 0)
		return 0;
	v->pnote = n;
	v->r_vt = 0;
	v->r_ft = 0;
	return 1;
}

/* One channel's part (control 8.2). 1 while the channel counts a pattern
 * loop. dps and ftick are kITDoublePortamentoSlides and kITFirstTickHandling. */
static int cell_channel(struct it_engine *en, struct it_voice *v, int c, int dps, int ftick)
{
	int porta, start, sdx = 0;

	v->rowcmd = IT_CMD_NONE;
	v->flags &= ~(IT_F_FASTRAMP | IT_F_NEWNOTE);
	if (!compat(en, TABBY_COMPAT_IT_PANBRELLO_HOLD))
		v->pbr_delta = 0;
	porta = v->r_ft == FX('G') || v->r_ft == FX('L') || v->r_vt == TABBY_ITR_VOL_TONE_PORTAMENTO;
	start = en->t.first;
	if (v->r_ins && start)
		v->pins = v->r_ins;
	if (v->r_ins && empty_slot(en, v))
		return 0;
	if (v->r_ft == FX('S')) {
		if (v->r_fp)
			v->m_s = v->r_fp;
		if ((v->m_s >> 4) == 0xD) {
			sdx = 1;
			if (en->t.row_pass) {
				v->delay = (v->m_s & 15) ? (v->m_s & 15) : 1;
				if (dps && !ftick)
					porta_memory(en, v);
				return 0;
			}
			v->delay--;
			if (v->delay > 0)
				return 0;
			start = v->delay == 0;
		}
	}
	if (start && !en->flow_only)
		notes_and_instruments(en, v, c, &porta);
	/* With SDx the memories are set on the tick the delay runs out, after
	 * the note starts, so an NNA copy keeps the earlier values. With
	 * tracker_compat such a cell doesn't set them. */
	if (dps && (sdx ? start && ftick && !en->tracker_compat : en->t.row_pass))
		porta_memory(en, v);
	if (!en->flow_only)
		volume_column(en, v, start, en->t.first || en->t.row_pass);
	effect(en, v, c);
	if (v->r_vt == TABBY_ITR_VOL_VIBRATO_DEPTH && v->r_ft == FX('H'))
		vibrato_setup(v, v->r_vp);
	return v->pl_count != 0;
}

/* The cells of count channels, whose voices are v on: those in list, or
 * without one the channels from c on. 1 when one counts a pattern loop. The
 * song's pass and a note from outside both come through here, so the compiler
 * can make one loop of it all. */
static int run_cells(struct it_engine *en, struct it_voice *v, int c, const uint8_t *list, int count)
{
	const int dps = compat(en, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	const int ftick = compat(en, TABBY_COMPAT_IT_FIRST_TICK_HANDLING);
	int i, loops = 0;

	for (i = 0; i < count; i++) {
		const int k = list ? list[i] : i;

		if (cell_channel(en, v + k, c + k, dps, ftick))
			loops = 1;
	}
	return loops;
}

static int is_live(const struct it_player *ip, int c)
{
	return (ip->live_set >> c) & 1;
}

/* The pass while some channels have a note from outside */
static int live_cells(struct it_player *ip)
{
	int c, loops = 0;

	for (c = 0; c < IT_CHANNELS; c++) {
		if (is_live(ip, c)) {
			it_live_run(&ip->en, &ip->v[c], c, &ip->live[c], (int32_t)ip->cur_row);
			loops |= ip->v[c].pl_count != 0;
		} else {
			loops |= run_cells(&ip->en, &ip->v[c], c, NULL, 1);
		}
	}
	return loops;
}

static void cell_pass(struct it_player *ip)
{
	const uint8_t *const list = ip->en.flow_only ? ip->flow_list : NULL;
	const int count = list ? ip->flow_count : IT_CHANNELS;
	int i;

	ip->loop_running = ip->live_set ? live_cells(ip) : run_cells(&ip->en, ip->v, 0, list, count);
	for (i = 0; i < count; i++) {
		const int c = list ? list[i] : i;
		const struct it_voice *v = &ip->v[c];

		if (v->r_ft == FX('C') && !ip->loop_running && ip->mode != TABBY_MODE_ROW && !is_live(ip, c)) {
			ip->break_row = (uint32_t)v->r_fp;
			ip->next_row = NEXT_ORDER_MARKER;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* The order walk (control 6.1) and the tick (5.1) */

uint32_t it_own_pattern(const struct it_player *ip, int pattern)
{
	/* the restart rewrite's copy has a number the song doesn't use */
	if (pattern < 0 || pattern >= 240 || (ip->itr.copy_of >= 0 && pattern == ip->itr.jump_pattern))
		return 255;
	return (uint32_t)pattern;
}

void it_update_steered(struct it_player *ip)
{
	ip->steered = ip->mode != TABBY_MODE_SONG || ip->queued >= 0 || ip->locked;
}

/* What pattern mode, a queued order and the order lock make of the step to
 * the next order (control 6.5). next_row already has the row to start at.
 * WALK_ON leaves the step to the order list. */
enum { WALK_ENDS = -1, WALK_DONE = 0, WALK_ON = 1 };
static int steer(struct it_player *ip, struct it_step *st, int entering)
{
	if (ip->mode == TABBY_MODE_SONG && ip->queued >= 0 && ip->jumped && !ip->locked)
		ip->queued = -1;        /* the Bxx came first */
	if (ip->queued >= 0 && !entering) {
		ip->next_order = (uint32_t)ip->queued - 1;
		ip->queued = -1;
		ip->mode = TABBY_MODE_SONG;
		it_update_steered(ip);
		/* rows that have played may play again from here */
		it_record_clear(&ip->rec);
		return WALK_ON;
	}
	if (ip->mode == TABBY_MODE_PATTERN) {
		if (!entering) {
			if (ip->passes == 0)
				return WALK_ENDS;
			if (ip->passes > 0)
				ip->passes--;
			st->wrapped = 1;
			ip->wraps++;
		}
		ip->cur_pattern = it_own_pattern(ip, ip->loop_pattern);
	} else if (ip->locked && !entering) {
		const unsigned e = order_at(ip, ip->cur_order);

		ip->next_order = ip->cur_order;
		if (e < 240)
			ip->cur_pattern = e;
	} else {
		return WALK_ON;
	}
	if (ip->next_row >= it_pattern_rows(ip, ip->cur_pattern))
		ip->next_row = 0;
	ip->cur_row = ip->next_row;
	return WALK_DONE;
}

/* 0, or -1 when the song ends */
static int walk(struct it_player *ip, struct it_step *st, int entering)
{
	unsigned e;

	ip->next_row++;
	if (ip->next_row < it_pattern_rows(ip, ip->cur_pattern)) {
		ip->cur_row = ip->next_row;
		return 0;
	}
	ip->next_row = ip->break_row;
	ip->break_row = 0;
	if (ip->steered) {
		const int to = steer(ip, st, entering);

		if (to != WALK_ON)
			return to;
	}
	ip->step_from = ip->next_order + 1;
	do
		ip->next_order++;
	while (order_at(ip, ip->next_order) == 254);
	e = order_at(ip, ip->next_order);
	if (e == 255) {
		ip->next_order = 0;
		while (order_at(ip, ip->next_order) == 254)
			ip->next_order++;
		ip->wraps++;
		e = order_at(ip, ip->next_order);
	}
	if (e >= 240) {
		ip->stopped = 1;
		return -1;
	}
	ip->cur_order = ip->next_order;
	ip->cur_pattern = e;
	if (ip->next_row >= it_pattern_rows(ip, ip->cur_pattern))
		ip->next_row = 0;
	ip->cur_row = ip->next_row;
	return 0;
}

static uint64_t loop_hash(const struct it_player *ip)
{
	const int count = ip->en.flow_only ? ip->flow_count : IT_CHANNELS;
	uint64_t h = 0xCBF29CE484222325ull;
	int c, i;

	for (i = 0; i < count; i++) {
		c = ip->en.flow_only ? ip->flow_list[i] : i;
		if (ip->v[c].pl_count) {
			h = (h ^ (uint64_t)c) * 0x100000001B3ull;
			h = (h ^ (uint64_t)(ip->v[c].pl_count & 0xFF)) * 0x100000001B3ull;
		}
	}
	return h;
}

/* A channel's cell of the row that's starting */
static void row_cell(const struct it_player *ip, int c, struct tabby_itr_cell *cell)
{
	cell_at(ip, ip->cur_pattern, ip->cur_row, c, cell);
}

/* Control 7; every channel on every row, so it belongs in the loop */
static inline TABBY_ALWAYS_INLINE void latch(struct it_voice *v, const struct tabby_itr_cell *cell)
{
	v->r_note = cell_note(cell->note);
	v->r_ins = cell->instrument;
	v->r_vt = cell->vt;
	v->r_vp = cell->vp;
	v->r_ft = cell->ft;
	v->r_fp = cell->fp;
	if (cell->instrument)
		v->lastins = cell->instrument;
	v->cur[0] = v->tgt[0];
	v->cur[1] = v->tgt[1];
	v->flags &= ~(IT_F_VIBRATO | IT_F_TREMOLO | IT_F_PORTA);
	v->rowcmd = IT_CMD_NONE;
	v->last_ivol = v->ivol;
}

/* Whether a cell's effect can change the order, the row, the speed or the
 * tempo. Takes Sxx's memory, since the channel's ticks may be skipped. */
static int flow_effect(struct it_voice *v, const struct tabby_itr_cell *cell)
{
	switch (cell->ft) {
	case FX('A'):
		return cell->fp != 0;
	case FX('B'):
	case FX('C'):
	case FX('T'):
		return 1;
	case FX('S'):
		if (cell->fp)
			v->m_s = cell->fp;
		return (v->m_s >> 4) == 0x6 || (v->m_s >> 4) == 0xB || (v->m_s >> 4) == 0xE;
	default:
		return 0;
	}
}

/* Latches a row for a flow-only pass, and lists the channels its ticks have
 * to look at: the ones with a flow effect and the ones inside a pattern loop.
 * The rest can't change the flow, and the restart after the pass clears what
 * they'd have left in their voices. */
static void latch_flow(struct it_player *ip)
{
	static const struct tabby_itr_cell none = { 0, 0, 0, 0, 0, 0 };
	const struct tabby_itr_pattern *p = ip->cur_pattern < 240 ? &ip->itr.pat[ip->cur_pattern] : NULL;
	const int slots = insmode(&ip->en) && compat(&ip->en, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL);
	const struct tabby_itr_cell *cells = NULL;
	uint8_t looping[IT_CHANNELS];
	int width = 0, loops = 0, next = 0, i, c;

	for (i = 0; i < ip->flow_count; i++)
		if (ip->v[ip->flow_list[i]].pl_count)
			looping[loops++] = ip->flow_list[i];
	ip->flow_count = 0;
	if (p && p->rows >= 1 && p->cells && ip->cur_row < (uint32_t)p->rows) {
		width = p->width < IT_CHANNELS ? (int)p->width : IT_CHANNELS;
		cells = p->cells + (size_t)ip->cur_row * p->width;
	}
	for (c = 0; c < width; c++) {
		const int loop = next < loops && looping[next] == c;

		next += loop;
		if (!loop) {
			if (slots && cells[c].instrument) {
				latch(&ip->v[c], &cells[c]);
				if (empty_slot(&ip->en, &ip->v[c]))
					continue;
			}
			if (!flow_effect(&ip->v[c], &cells[c]))
				continue;
		}
		latch(&ip->v[c], &cells[c]);
		ip->flow_list[ip->flow_count++] = (uint8_t)c;
	}
	for (; next < loops; next++) {
		latch(&ip->v[looping[next]], &none);
		ip->flow_list[ip->flow_count++] = looping[next];
	}
}

/* ------------------------------------------------------------------------ */
/* Cells from outside the song (SPEC-edit 6, control 6.6) */

int it_live_sample(const struct it_engine *en, const struct it_live *lv)
{
	const uint32_t ins = lv->cell.instrument;
	uint32_t s = lv->sample;
	const struct tabby_song_sample *S;

	if (s && !valid_sample(en, s))
		return -1;
	if (lv->direct || !insmode(en)) {
		if (ins && !valid_sample(en, ins))
			return -1;
		s = s ? s : ins;
	} else if (ins) {
		const struct tabby_song_instrument *I = it_instrument(en, ins);

		if (!I)
			return -1;
		if (!s && real_note(lv->cell.note))
			s = I->sample_map[lv->cell.note - 1];
	}
	if (!real_note(lv->cell.note))
		return 0;
	/* without an instrument the channel's last one plays */
	if (!ins && !s)
		return 1;
	if (!valid_sample(en, s))
		return 0;
	if (s > en->nsamples)
		return IT_LIVE_EMPTY;
	S = it_sample(en, s);
	return S->data && S->length;
}

int it_key_on(struct it_engine *en, struct it_voice *v, int c, const struct tabby_note *n, int32_t row, uint32_t id)
{
	const struct tabby_song_instrument *I = NULL;
	const struct tabby_song_sample *S = NULL;
	struct tabby_itr_cell cell;
	uint32_t ins, s = 0;
	int note, e, no_last = IT_NO_LAST;

	tabby_itr_it_cell(&n->cell, &cell);
	note = cell_note(cell.note);
	if (cell.vt != TABBY_ITR_VOL_VOLUME)
		cell.vt = cell.vp = 0;
	ins = cell.instrument;
	if (!ins && !n->sample && (n->flags & TABBY_NOTE_LAST_NUMBER)) {
		if (v->lastins > 0)
			ins = (uint32_t)v->lastins;
		else if (!v->lastins)
			no_last = 0;
	}
	if (real_note(note) && insmode(en)) {
		I = it_instrument(en, ins);
		s = n->sample ? n->sample : I ? I->sample_map[note - 1] : 0;
		v->lastins = I ? (int)ins : no_last;
	} else if (real_note(note)) {
		s = n->sample ? n->sample : ins;
		v->lastins = valid_sample(en, s) ? (int)s : no_last;
	}
	v->r_ft = cell.ft;
	v->r_fp = cell.fp;
	if (I)
		nna(en, v, c, (int)ins, note, 0);
	if (valid_sample(en, s))
		S = it_sample(en, s);
	else if (real_note(note))
		note = 0;
	if (S) {
		v->flags = v->flags & IT_F_MUTED ? IT_F_MUTED | IT_F_NNAMUTE : 0;
		take_sample(v, s, S);
		v->smp_rec = en->rec;
		v->plen = 0;
		v->wrapped = 0;
		v->cutoff = 127;
		v->reso = 0;
		v->ins = I ? ins : 0;
		v->ins_rec = en->rec;
		v->owner = 0;
		if (I) {
			initial_filter(v, I);
			for (e = 0; e < 3; e++) {
				if (!(I->flags & (TABBY_INS_ENV_CARRY << (4 * e))))
					v->env[e] = 0;
				if (I->flags & (TABBY_INS_ENV_ON << (4 * e)))
					v->flags |= e == 0 ? IT_F_VOLENV : e == 1 ? IT_F_PANENV : IT_F_PITCHENV;
			}
			/* the settings themselves, without a draw */
			v->vswing = I->vol_swing;
			v->pswing = I->pan_swing;
			v->nna = I->nna;
		}
		v->vol = cell.vt ? 4 * cell.vp : (int32_t)S->volume;
		v->ivol = I ? (S->global_volume * I->global_volume) >> 7 : S->global_volume;
		v->cvol = 64;
		v->span = (uint16_t)(v->pan + 1);
		v->pan = I && (I->flags & TABBY_INS_SET_PAN) ? (int32_t)I->pan
			: S->flags & TABBY_SAMPLE_PAN ? (int32_t)S->pan : 128;
		v->c5 = S->c5speed;
		v->pnote = note;
		v->id = id;
	}
	if (v->inc < 0)
		v->inc = -v->inc;
	note_change(en, v, note, 0, 0, 0);
	if (I) {
		cell.instrument = (uint16_t)ins;
		if (!note)
			cell.note = 0;
		if (!cell.vt)
			cell.vp = 255;
		cell.vt = TABBY_ITR_VOL_VOLUME;
		start_macro(en, &en->v[0]);
		midi_out(en, v, c, &cell, row);
	}
	if (S && v->plen)
		return 1;
	if (S)
		v->id = 0;
	return 0;
}

void it_key_off(struct it_engine *en, struct it_voice *v)
{
	v->r_ft = v->r_fp = 0;
	if (v->inc < 0)
		v->inc = -v->inc;
	note_change(en, v, IT_NOTE_OFF, 0, 0, 0);
}

void it_live_replace(struct it_engine *en, struct it_voice *v, int c, const struct it_live *lv)
{
	en->live = lv;
	nna(en, v, c, lv->cell.instrument, lv->cell.note, 0);
	en->live = NULL;
}

void it_live_begin(struct it_engine *en, struct it_voice *v, struct it_live *lv, uint32_t speed)
{
	memset(&lv->t, 0, sizeof(lv->t));
	lv->t.speed = lv->t.remain = speed ? speed : 1;
	lv->t.first = lv->t.row_pass = 1;
	lv->state = IT_LIVE_RUNNING;
	latch(v, &lv->cell);
	/* the number is a sample's, so the channel has no last instrument */
	if (lv->direct && insmode(en))
		v->lastins = 0;
}

void it_live_run(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv, int32_t row)
{
	const struct it_clock t = en->t;
	struct it_player *const song = en->song;

	en->t = lv->t;
	en->song = NULL;
	en->live = lv;
	if (insmode(en)) {
		start_macro(en, v);
		if (!lv->direct)
			midi_out(en, v, c, lv->t.first ? &lv->cell : NULL, row);
	}
	run_cells(en, v, c, NULL, 1);
	en->t = t;
	en->song = song;
	en->live = NULL;
	if (v->id == lv->id && v->plen && !lv->sounded) {
		lv->sounded = 1;
		if (song && song->tracker_mute)
			v->flags = (v->flags & ~IT_F_NNAMUTE) | (v->flags & IT_F_MUTED ? IT_F_NNAMUTE : 0);
	}
}

/* Ends a note that was let go before it started, a tick after the start so it's
 * heard at all */
static void live_let_go(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv)
{
	if (lv->sounded && lv->end)
		it_end_note(en, v, c, lv->end - 1);
	if (lv->sounded)
		lv->end = 0;
}

/* The channel's own row goes on with an empty cell */
void it_live_stop(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv)
{
	static const struct tabby_itr_cell none;

	lv->state = IT_LIVE_NONE;
	latch(v, &none);
	/* a delay or cut in the cell may not come round again */
	en->midi.mt[c].have_cell = 0;
}

void it_live_step(struct it_engine *en, struct it_voice *v, int c, struct it_live *lv)
{
	live_let_go(en, v, c, lv);
	lv->t.first = lv->t.row_pass = 0;
	if (--lv->t.remain == 0)
		it_live_stop(en, v, c, lv);
}

int it_live_update(struct it_engine *en, struct it_voice *v, int c, const struct it_live *lv)
{
	const struct it_clock t = en->t;
	int is;

	en->t = lv->t;
	en->t.tick_len = t.tick_len;
	is = it_voice_update(en, v, c);
	en->t = t;
	return is;
}

void it_end_note(struct it_engine *en, struct it_voice *v, int c, int how)
{
	const struct tabby_song_instrument *I = insmode(en) && v->ins ? it_voice_instrument(en, v) : NULL;

	if (c >= 0 && insmode(en) && en->midi.mt[c].note) {
		struct it_midi_track *t = &en->midi.mt[c];

		eval_macro(en, v, c, macro_slot(en, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
		t->posted = 0;
		t->note = 0;
	}
	if (how == TABBY_NOTE_RELEASE) {
		key_off(en, v);
	} else if (how == TABBY_NOTE_FADE_OUT && I && I->fadeout) {
		v->flags |= IT_F_NOTEFADE;
	} else {
		/* no step: the mixer lets the last value decay */
		v->flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
		v->inc = 0;
		v->fade = 0;
	}
}

/* Whether a channel's live cell goes on over the song's next cell. One that
 * isn't empty takes the channel back, except from a note that starts now. */
static int live_stays(struct it_player *ip, int c, const struct tabby_itr_cell *cell)
{
	struct it_live *lv = &ip->live[c];

	if (!is_live(ip, c))
		return 0;
	if (lv->state == IT_LIVE_WAITING || !ip->en.t.first || tabby_itr_cell_empty(cell))
		return 1;
	live_let_go(&ip->en, &ip->v[c], c, lv);
	lv->state = IT_LIVE_NONE;
	ip->live_set &= ~((uint64_t)1 << c);
	return 0;
}

/* The tick's start for the channels with a live cell */
static void live_tick(struct it_player *ip)
{
	int c;

	for (c = 0; c < IT_CHANNELS; c++) {
		struct it_live *lv = &ip->live[c];

		if (!is_live(ip, c))
			continue;
		if (lv->state == IT_LIVE_WAITING)
			it_live_begin(&ip->en, &ip->v[c], lv, ip->en.t.speed);
		else
			it_live_step(&ip->en, &ip->v[c], c, lv);
		if (lv->state == IT_LIVE_NONE)
			ip->live_set &= ~((uint64_t)1 << c);
	}
}

/* The next row: walked to, played alone, or none while idle. 0, or -1 when
 * the song ends. */
static int new_row(struct it_player *ip, struct it_step *st)
{
	const int entering = ip->entering;
	const uint32_t wraps = ip->wraps;

	ip->repeats = 0;
	ip->entering = 0;
	if (ip->mode != TABBY_MODE_ROW && walk(ip, st, entering) < 0) {
		ip->wraps = wraps;
		return -1;
	}
	ip->jumped = 0;
	st->row_started = 1;
	st->order = ip->mode == TABBY_MODE_SONG ? (int)ip->cur_order : -1;
	st->row = (int)ip->cur_row;
	st->from = ip->step_from;
	ip->step_from = UINT32_MAX;
	st->hash = loop_hash(ip);
	ip->reported_order = st->order;
	ip->reported_row = st->row;
	ip->reported_pattern = ip->mode == TABBY_MODE_SONG ? (int)ip->cur_pattern : ip->loop_pattern;
	if (ip->on_row && ip->on_row(ip, st) == IT_ROW_STOP) {
		ip->wraps = wraps;      /* the song ends here and doesn't start over */
		return -1;
	}
	return 0;
}

/* The end of a row while idle, or of a row played alone (control 6.5): the count
 * starts again and the row slots go, but no row starts, so this is a later tick like
 * the others. 0 when the player isn't idle. */
static int idle_row(struct it_player *ip)
{
	int c;

	if (ip->mode == TABBY_MODE_ROW && !ip->entering)
		ip->mode = TABBY_MODE_IDLE;
	if (ip->mode != TABBY_MODE_IDLE)
		return 0;
	if (ip->next_speed) {
		ip->en.t.speed = ip->next_speed;
		ip->next_speed = 0;
	}
	ip->entering = 0;
	ip->jumped = 0;
	ip->repeats = 0;
	ip->en.t.extra = 0;
	ip->en.t.remain = ip->en.t.speed;
	ip->start_count = 0;
	for (c = 0; c < IT_CHANNELS; c++) {
		struct it_voice *v = &ip->v[c];

		if (is_live(ip, c))
			continue;
		v->r_note = v->r_ins = v->r_vt = v->r_vp = v->r_ft = v->r_fp = 0;
		v->rowcmd = IT_CMD_NONE;
	}
	return 1;
}

int it_tick(struct it_player *ip, struct it_step *st)
{
	int idle;
	int c;

	memset(st, 0, sizeof(*st));
	st->from = UINT32_MAX;
	ip->fresh = 0;
	ip->en.t.first = 0;
	ip->en.t.row_pass = 0;
	ip->en.t.remain--;
	idle = ip->en.t.remain == 0 && idle_row(ip);
	if (idle && ip->row_settings)
		it_row_settings(ip);
	if (!idle && ip->en.t.remain == 0) {
		if (ip->next_speed) {
			ip->en.t.speed = ip->next_speed;
			ip->next_speed = 0;
		}
		ip->en.t.remain = ip->en.t.speed + ip->en.t.extra;
		ip->repeats--;
		if (ip->repeats <= 0) {
			if (ip->row_settings)
				it_row_settings(ip);
			if (new_row(ip, st) < 0) {
				st->stopped = !st->row_started;
				ip->en.t.tick_len = 0;
				return 1;
			}
			ip->en.t.extra = 0;
			ip->en.t.remain = ip->en.t.speed;
			ip->en.t.first = 1;
			ip->start_count = 0;
		}
		ip->start_count++;
		ip->en.t.row_pass = 1;
		ip->en.pgvol = ip->en.gvol;
		if (insmode(&ip->en) && !ip->en.flow_only)
			start_macro(&ip->en, &ip->v[0]);
		if (ip->en.flow_only)
			latch_flow(ip);
		for (c = 0; c < IT_CHANNELS && !ip->en.flow_only; c++) {
			struct tabby_itr_cell cell;

			row_cell(ip, c, &cell);
			if (ip->live_set && live_stays(ip, c, &cell))
				continue;
			if (insmode(&ip->en))
				midi_out(&ip->en, &ip->v[c], c, &cell, (int32_t)ip->cur_row);
			latch(&ip->v[c], &cell);
		}
		if (ip->live_set)
			live_tick(ip);
		cell_pass(ip);
	} else {
		ip->start_count++;
		/* idle, only notes from outside send MIDI, each when it plays */
		if (insmode(&ip->en) && !ip->en.flow_only && ip->mode != TABBY_MODE_IDLE) {
			start_macro(&ip->en, &ip->v[0]);
			for (c = 0; c < IT_CHANNELS; c++)
				if (!is_live(ip, c))
					midi_out(&ip->en, &ip->v[c], c, NULL, (int32_t)ip->cur_row);
		}
		if (!idle && ip->en.t.speed + ip->en.t.extra && ip->en.t.remain % (ip->en.t.speed + ip->en.t.extra) == 0)
			ip->en.t.first = 1;
		if (ip->live_set)
			live_tick(ip);
		cell_pass(ip);
	}
	if (ip->en.tempo == 0 && ip->mode != TABBY_MODE_IDLE) {
		ip->stopped = 1;
		st->stopped = 1;
		ip->en.t.tick_len = 0;
		return 1;
	}
	ip->en.t.tick_len = it_tick_length(ip->en.rate, ip->en.tempo ? ip->en.tempo : 125);
	st->length = ip->en.t.tick_len;
	if (!ip->en.flow_only)
		it_voice_pass(ip);
	return 0;
}
