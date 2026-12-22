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

#include "player/it/it.h"
#ifndef TABBY_PLAYER_NO_EVENTS
# include "sfx/sfx-internal.h"
#endif

#define FX(c) (TABBY_ITR_FX_A + ((c) - 'A'))
#define NEXT_ORDER_MARKER 0xFFFEu

static int compat(const struct it_player *ip, int flag)
{
	return (ip->compat >> flag) & 1;
}

static int insmode(const struct it_player *ip)
{
	return (ip->song_flags & TABBY_SONG_INSTRUMENTS) != 0;
}

static int oldfx(const struct it_player *ip)
{
	return (ip->song_flags & TABBY_SONG_OLD_EFFECTS) != 0;
}

static int compat_gxx(const struct it_player *ip)
{
	return (ip->song_flags & TABBY_SONG_COMPAT_GXX) != 0;
}

static int real_note(int n)
{
	return n >= 1 && n <= 120;
}

const struct tabby_song_instrument *it_instrument(const struct it_player *ip, uint32_t n)
{
	if (n < 1 || n > ip->ninstruments || !ip->insset)
		return NULL;
	return ip->insset->ins[n - 1];
}

const struct tabby_song_sample *it_sample(const struct it_player *ip, uint32_t n)
{
	if (n < 1 || n > ip->nsamples)
		return NULL;
	return &ip->bank->samples[n - 1];
}

const struct tabby_song_instrument *it_voice_instrument(const struct it_player *ip, const struct it_voice *v)
{
	const tabby_song_instruments *set = v->ins_old ? ip->old.insset : ip->insset;

	if (!v->ins || !set || v->ins > set->count)
		return NULL;
	return set->ins[v->ins - 1];
}

const struct tabby_song_sample *it_voice_sample(const struct it_player *ip, const struct it_voice *v)
{
	const tabby_song_bank *bank = v->smp_old ? ip->old.bank : ip->bank;

	if (!v->smp || !bank || v->smp > bank->count)
		return NULL;
	return &bank->samples[v->smp - 1];
}

static int valid_sample(const struct it_player *ip, uint32_t n)
{
	return n >= 1 && n <= ip->nsamples;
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

/* The note map: model entries are 0..119, the player's notes 1..120 */
static int map_note(const struct tabby_song_instrument *I, int n)
{
	return I->note_map[n - 1] + 1;
}

uint32_t it_draw(struct it_player *ip)
{
	uint32_t s = ip->rng;

	if (s == 0)
		s = 0x9E3779B9u;
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	ip->rng = s;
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

void it_reset_voices(struct it_player *ip)
{
	int i;

	memset(ip->v, 0, sizeof(ip->v));
	for (i = 0; i < IT_VOICES; i++) {
		struct it_voice *v = &ip->v[i];

		v->note = v->pnote = compat(ip, TABBY_COMPAT_IT_INITIAL_NOTE_MEMORY) ? 1 : 0;
		v->cutoff = 127;
		v->vol = 256;
		if (i < IT_CHANNELS) {
			const struct tabby_song_channel *ch = &ip->q->channels[i];

			v->pan = ch->pan;
			v->cvol = ch->volume;
			if (ch->flags & TABBY_CHANNEL_MUTED)
				v->flags |= IT_F_MUTED;
			if (ch->flags & TABBY_CHANNEL_SURROUND)
				v->flags |= IT_F_SURROUND;
		} else {
			v->pan = 128;
			v->cvol = 64;
		}
	}
}

void it_restart(struct it_player *ip, uint32_t order, uint32_t row)
{
	it_reset_voices(ip);
	ip->gvol = ip->q->settings.global_volume;
	ip->speed = ip->q->settings.speed;
	ip->tempo = ip->q->settings.tempo;
	ip->pgvol = 0;
	ip->next_order = order - 1;
	ip->next_row = NEXT_ORDER_MARKER;
	ip->break_row = row;
	ip->cur_row = 0;
	ip->remain = 1;
	ip->repeats = 0;
	ip->extra = 0;
	ip->frames_left = 0;
	ip->last_moved = -1;
	ip->wraps = 0;
	ip->dry[0] = ip->dry[1] = 0;
	ip->rng = ip->seed ? ip->seed : 0x9E3779B9u;
	ip->step_from = UINT32_MAX;
	ip->stopped = 0;
	ip->first = 0;
	ip->loop_running = 0;
	ip->start_count = 0;
	ip->flow_count = 0;
}

/* ------------------------------------------------------------------------ */
/* MIDI macros (control 11) */

static void post_event(struct it_player *ip, const uint8_t *msg, size_t n);

/* Acts on one message (control 11.1) and offers it to the event ring */
static void keep_pending(struct it_player *ip, const uint8_t *msg, size_t n);

static void midi_message(struct it_player *ip, struct it_voice *v, const uint8_t *msg, size_t n, int post)
{
	if (ip->midi_keep) {
		if (post && !(n >= 4 && msg[0] == 0xF0 && msg[1] == 0xF0))
			keep_pending(ip, msg, n);
		return;
	}
	if (n >= 4 && msg[0] == 0xF0 && msg[1] == 0xF0) {
		if (n == 4 && msg[3] < 0x80 && (msg[2] == 0 || msg[2] == 1)) {
			if (msg[2] == 0)
				v->cutoff = msg[3];
			else
				v->reso = msg[3];
			it_filter_setup(ip, v, 256, !(v->flags & IT_F_FILTER));
		}
		return;
	}
	if (n >= 1 && (msg[0] == 0xFA || msg[0] == 0xFC || msg[0] == 0xFF)) {
		int i;

		for (i = 0; i < IT_VOICES; i++) {
			ip->v[i].cutoff = 127;
			ip->v[i].reso = 0;
		}
	}
	if (post)
		post_event(ip, msg, n);
}

/* Evaluates a macro string (control 11.2) for channel voice c */
static void eval_macro(struct it_player *ip, int c, const uint8_t *str, int param, int note, int vel, int u)
{
	struct it_voice *v = &ip->v[c];
	const struct tabby_song_instrument *I = NULL;
	uint8_t bytes[40];
	int nb = 0, half = -1, i, has_c = 0, fake;
	unsigned midich;
	uint8_t running = 0;

	/* A last instrument of 0 is in range, so u still names one */
	if (insmode(ip) && (uint32_t)v->lastins <= ip->ninstruments)
		I = it_instrument(ip, (uint32_t)(u ? u : v->lastins));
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
			const int64_t uv = ((int64_t)v->calc * ip->pgvol) * ((int64_t)v->cvol * v->last_ivol) / ((int64_t)1 << 26);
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
				midi_message(ip, v, msg, (size_t)len, !(fake && has_c));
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
			midi_message(ip, v, msg, (size_t)len, !(fake && has_c));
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
		midi_message(ip, v, msg, (size_t)len, !(fake && has_c));
		i += len;
	}
}

static const uint8_t *macro_slot(const struct it_player *ip, int slot)
{
	return ip->macros + (size_t)slot * 32;
}

/* Zxx (control 11.3) */
static void zxx(struct it_player *ip, int c)
{
	struct it_voice *v = &ip->v[c];
	const int xx = v->r_fp;
	int64_t vel = 0;
	int slot;

	if (xx < 0x80)
		slot = IT_MACRO_SFX + (v->macro & 15);
	else
		slot = IT_MACRO_ZXX + (xx - 0x80);
	if (v->smp)
		vel = ((int64_t)(v->vol + v->vswing) * ip->gvol) * ((int64_t)v->cvol * v->ivol) / ((int64_t)1 << 20);
	eval_macro(ip, c, macro_slot(ip, slot), xx, v->note, (int)vel, 0);
}

void it_zxx_again(struct it_player *ip, int c)
{
	zxx(ip, c);
}

/* MIDI events (control 11.5) */
static void post_event(struct it_player *ip, const uint8_t *msg, size_t n)
{
#ifndef TABBY_PLAYER_NO_EVENTS
	tabby_event_ring *r = ip->events;
	size_t pieces, k;

	if (!ip->midi_events || !ip->posting || !r || n == 0)
		return;
	pieces = (n + 6) / 7;
	if ((size_t)tabby_event_room(r) < pieces) {
		tabby_event_drop(r, (uint32_t)pieces);
		return;
	}
	if (msg[0] >= 0x80 && msg[0] <= 0xEF)
		ip->midi_used |= (uint16_t)(1u << (msg[0] & 15));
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
		tabby_event_post(r, TABBY_EVENT_SONG_MIDI, id, asset, ip->ev_frame, ip->ev_at);
	}
	ip->midi_posted++;
#else
	(void)ip;
	(void)msg;
	(void)n;
#endif
}

static void post_raw(struct it_player *ip, const uint8_t *msg, size_t n)
{
	post_event(ip, msg, n);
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

/* The MIDI-out pass for one channel (control 11.4); cell NULL on a tick
 * without one */
static void midi_out(struct it_player *ip, int c, const struct tabby_itr_cell *cell)
{
	struct it_midi_track *t = &ip->mt[c];
	struct it_voice *v = &ip->v[c];
	const struct tabby_song_instrument *I;
	struct tabby_itr_cell cl;
	int insno, note, note_on = 0, vel_change = 0;
	uint32_t tmod;
	int had_cell = cell != NULL;

	if (cell) {
		t->cell = *cell;
		t->have_cell = 1;
		ip->last_cells_row = (int32_t)ip->cur_row;
	} else {
		if (!t->have_cell || ip->last_cells_row != (int32_t)ip->cur_row)
			return;
	}
	cl = t->cell;
	insno = cl.instrument ? cl.instrument : t->ins;
	if (insno == 0 || (uint32_t)insno > ip->ninstruments)
		return;
	I = it_instrument(ip, (uint32_t)insno);
	if (!I)
		return;
	if (ip->speed == 0)
		return;
	tmod = ip->remain % ip->speed;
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
			eval_macro(ip, c, macro_slot(ip, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
			ip->note_on_posted &= ~((uint64_t)1 << c);
		}
		t->note = 0;
		t->vel = cl.vt == TABBY_ITR_VOL_VOLUME ? cl.vp : 64;
	} else if (note == 0 && cl.vt == TABBY_ITR_VOL_VOLUME) {
		t->vel = cl.vp;
		vel_change = 1;
	} else if (real_note(note)) {
		if (t->note) {
			eval_macro(ip, c, macro_slot(ip, IT_MACRO_NOTE_OFF), 0, t->note, 0, t->ins);
			ip->note_on_posted &= ~((uint64_t)1 << c);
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

			if ((b >> 7) != ip->bank_msb[m]) {
				ip->bank_msb[m] = b >> 7;
				msg[0] = (uint8_t)(0xB0 + m);
				msg[1] = 0;
				msg[2] = (uint8_t)(b >> 7);
				post_raw(ip, msg, 3);
			}
			if ((b & 127) != ip->bank_lsb[m]) {
				ip->bank_lsb[m] = b & 127;
				msg[0] = (uint8_t)(0xB0 + m);
				msg[1] = 0x20;
				msg[2] = (uint8_t)(b & 127);
				post_raw(ip, msg, 3);
			}
		}
		if (I->midi_program != -1 && I->midi_program != ip->prog[m]) {
			ip->prog[m] = I->midi_program;
			eval_macro(ip, c, macro_slot(ip, IT_MACRO_PROGRAM), I->midi_program, 0, 0, insno);
		}
	}
	if (v->flags & IT_F_MUTED)
		return;
	if (note_on) {
		const int vel = 2 * t->vel < 127 ? 2 * t->vel : 127;
		const uint32_t before = ip->midi_posted;

		eval_macro(ip, c, macro_slot(ip, IT_MACRO_NOTE_ON), 0, t->note, vel, insno);
		if (ip->midi_posted != before)
			ip->note_on_posted |= (uint64_t)1 << c;
	} else if (vel_change && t->note) {
		const int vel = 2 * t->vel < 127 ? 2 * t->vel : 127;

		eval_macro(ip, c, macro_slot(ip, IT_MACRO_VOLUME), vel, t->note, vel, insno);
	}
}

static void start_macro(struct it_player *ip)
{
	if (!ip->midi_started) {
		ip->midi_started = 1;
		eval_macro(ip, 0, macro_slot(ip, IT_MACRO_START), 0, 0, 0, 0);
	}
}

/* Keeps a message for the next render call (control 11.5) */
static void keep_pending(struct it_player *ip, const uint8_t *msg, size_t n)
{
	if (ip->midi_pending_len + 1 + n > sizeof(ip->midi_pending))
		return;
	ip->midi_pending[ip->midi_pending_len++] = (uint8_t)n;
	memcpy(ip->midi_pending + ip->midi_pending_len, msg, n);
	ip->midi_pending_len += n;
}

/* At a seek or load that discards the notes the player was playing: the
 * note-off macros for every channel whose note-on was posted, then all
 * notes off on every MIDI channel used, kept for the next render call.
 * Nothing here acts on the sound. */
void it_seek_midi_flush(struct it_player *ip)
{
	int c, m;

	if (!ip->midi_events)
		return;
	ip->midi_keep = 1;
	for (c = 0; c < IT_CHANNELS; c++) {
		if (!((ip->note_on_posted >> c) & 1))
			continue;
		ip->note_on_posted &= ~((uint64_t)1 << c);
		eval_macro(ip, c, macro_slot(ip, IT_MACRO_NOTE_OFF), 0, ip->mt[c].note, 0, ip->mt[c].ins);
	}
	ip->midi_keep = 0;
	for (m = 0; m < 16; m++) {
		if ((ip->midi_used >> m) & 1) {
			uint8_t msg[3];

			msg[0] = (uint8_t)(0xB0 + m);
			msg[1] = 0x7B;
			msg[2] = 0;
			keep_pending(ip, msg, 3);
		}
	}
	ip->midi_used = 0;
}

void it_midi_post_pending(struct it_player *ip)
{
	size_t i = 0;

	if (ip->midi_events && ip->events) {
		while (i < ip->midi_pending_len) {
			const size_t n = ip->midi_pending[i];

			post_event(ip, ip->midi_pending + i + 1, n);
			i += 1 + n;
		}
	}
	ip->midi_pending_len = 0;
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

/* An instrument's initial cutoff and resonance, each used when its top bit
 * is set */
static void initial_filter(struct it_voice *v, const struct tabby_song_instrument *I)
{
	if (I->cutoff & 0x80)
		v->cutoff = I->cutoff & 0x7F;
	if (I->resonance & 0x80)
		v->reso = I->resonance & 0x7F;
}

static void instrument_pan(struct it_player *ip, struct it_voice *v, const struct tabby_song_instrument *I,
	const struct tabby_song_sample *S)
{
	int p;

	if (I && (I->flags & TABBY_INS_SET_PAN))
		p = I->pan;
	else if (S && (S->flags & TABBY_SAMPLE_PAN))
		p = (int)S->pan;
	else
		return;
	if (compat(ip, TABBY_COMPAT_IT_DO_NOT_OVERRIDE_CHANNEL_PAN))
		v->span = (uint16_t)(((v->pan + 1) & 0x7FFF) | ((v->flags & IT_F_SURROUND) ? 0x8000 : 0));
	else
		v->span = 0;
	v->pan = p;
	v->flags &= ~IT_F_SURROUND;
}

static void restore_pan(struct it_voice *v)
{
	v->pan = (v->span & 0x7FFF) - 1;
	if (v->span & 0x8000)
		v->flags |= IT_F_SURROUND;
	else
		v->flags &= ~IT_F_SURROUND;
	v->span = 0;
}

static void env_reset(struct it_player *ip, struct it_voice *v, int always, int porta)
{
	const struct tabby_song_instrument *I = it_voice_instrument(ip, v);
	int e;

	if (v->ins) {
		v->flags |= IT_F_FASTRAMP;
		for (e = 0; e < 3; e++) {
			if (always || !I || !(I->flags & (TABBY_INS_ENV_CARRY << (4 * e))))
				v->env[e] = 0;
			else if (compat(ip, TABBY_COMPAT_IT_COMPAT_GXX_CARRY_PORTA_WITH_INS) && porta && compat_gxx(ip))
				v->env[e] = ip->last_moved >= 0 ? ip->v[ip->last_moved].env[e] : 0;
		}
	}
	v->fade = 65536;
}

static void key_off(struct it_player *ip, struct it_voice *v)
{
	const struct tabby_song_instrument *I = it_voice_instrument(ip, v);

	v->flags |= IT_F_KEYOFF;
	if (insmode(ip) && v->ins && !(v->flags & IT_F_VOLENV))
		v->flags |= IT_F_NOTEFADE;
	if (!v->plen)
		return;
	if ((v->flags & IT_F_SUSTAIN) && v->smp) {
		const struct tabby_song_sample *S = it_voice_sample(ip, v);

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
	if (insmode(ip) && I && I->fadeout && (I->flags & TABBY_INS_ENV_LOOP))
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

static int free_voice(struct it_player *ip, const struct it_voice *ch)
{
	uint32_t best_score = 64u * 65536u;
	int32_t best_env = 0xFFFFFF;
	int i, best = -1;

	for (i = IT_CHANNELS; i < IT_VOICES; i++)
		if (!ip->v[i].plen && !(ip->v[i].flags & IT_F_MUTED))
			return i;
	if (!ch->fade)
		return -1;
	for (i = IT_CHANNELS; i < IT_VOICES; i++) {
		const struct it_voice *b = &ip->v[i];
		uint32_t score;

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
		ip->v[best].flags &= ~IT_F_MUTED;
	return best;
}

static void copy_to_background(struct it_voice *bg, const struct it_voice *ch, int c)
{
	*bg = *ch;
	bg->flags &= ~(IT_F_VIBRATO | IT_F_TREMOLO | IT_F_PORTA);
	bg->pbr_delta = 0;
	bg->trem_delta = 0;
	bg->owner = c + 1;
	bg->rowcmd = IT_CMD_NONE;
}

static void nna(struct it_player *ip, int c, int ins, int n, int force)
{
	struct it_voice *v = &ip->v[c];
	const struct tabby_song_instrument *R;
	uint32_t D, Rno;
	int i, vi;

	if (force || !insmode(ip)) {
		if (!v->plen || (v->flags & IT_F_MUTED) || (!v->cur[0] && !v->cur[1]))
			return;
		vi = free_voice(ip, v);
		if (ip->last_moved == c)
			ip->last_moved = vi;
		if (vi < 0)
			return;
		copy_to_background(&ip->v[vi], v, c);
		ip->v[vi].fade = 0;
		ip->v[vi].flags |= IT_F_NOTEFADE | IT_F_FASTRAMP;
		v->plen = 0;
		v->pos = 0;
		v->tail[0] = v->tail[1] = 0;
		v->cur[0] = v->cur[1] = 0;
		return;
	}
	if ((uint32_t)ins > ip->ninstruments)
		ins = 0;
	D = v->has_data ? v->smp : 0;
	Rno = ins ? (uint32_t)ins : v->ins;
	R = it_instrument(ip, Rno);
	if (!R)
		Rno = 0;
	if (R) {
		const uint32_t m = R->sample_map[n - 1];

		if (valid_sample(ip, m))
			D = m;
		else if (compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !midi_instrument(R))
			return;
	}
	for (i = c; i < IT_VOICES; i = i == c ? IT_CHANNELS : i + 1) {
		struct it_voice *w = &ip->v[i];
		const struct tabby_song_instrument *J;
		int match = 0;

		if (i >= IT_CHANNELS && w->owner != c + 1)
			continue;
		if (!(J = it_voice_instrument(ip, w)))
			continue;
		switch (J->dct) {
		case 1:
			if (compat(ip, TABBY_COMPAT_IT_DCT_BEHAVIOUR))
				match = real_note(n) && w->note == n && Rno == w->ins;
			else {
				const int n2 = R ? map_note(R, n) : n;
				match = n2 && w->note == n2 && Rno == w->ins;
			}
			break;
		case 2:
			if (compat(ip, TABBY_COMPAT_IT_DCT_BEHAVIOUR))
				match = D && w->has_data && w->smp == D && Rno == w->ins;
			else
				match = D && w->has_data && w->smp == D;
			break;
		case 3:
			match = Rno == w->ins;
			break;
		default:
			break;
		}
		if (!match)
			continue;
		switch (J->dca) {
		case 0:
			key_off(ip, w);
			w->vol = 0;
			break;
		case 1:
			key_off(ip, w);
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
	ip->last_moved = -1;
	if (v->inc && v->plen) {
		vi = free_voice(ip, v);
		if (v->ins == Rno && Rno)
			ip->last_moved = vi;
		if (vi >= 0) {
			struct it_voice *b = &ip->v[vi];

			copy_to_background(b, v, c);
			switch (v->nna) {
			case 2:
				key_off(ip, b);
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
			v->plen = 0;
			v->pos = 0;
			v->tail[0] = v->tail[1] = 0;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* Instrument change (control 9.2) and note change (9.3) */

static void swing_draws(struct it_player *ip, struct it_voice *v, const struct tabby_song_instrument *I)
{
	const double R = 2147483647.0;

	v->vswing = v->pswing = 0;
	if (I->vol_swing) {
		const double d = 2.0 * ((double)it_draw(ip) / R) - 1.0;
		v->vswing = (int32_t)floor(((d * I->vol_swing) / 100.0) * v->ivol);
	}
	if (I->pan_swing) {
		const double d = 2.0 * ((double)it_draw(ip) / R) - 1.0;
		v->pswing = (int32_t)((d * I->pan_swing) * 4);
	}
}

static void instrument_change(struct it_player *ip, int c, uint32_t i, int porta, int from_cell)
{
	struct it_voice *v = &ip->v[c];
	const struct tabby_song_instrument *I = NULL;
	const struct tabby_song_sample *S = NULL;
	uint32_t s = 0;
	const uint32_t smp1 = v->smp;
	const int32_t ivol1 = v->ivol;
	int changed, reset, had_keyoff, sustain, retained = 0;

	if (insmode(ip) ? i > ip->ninstruments : i > ip->nsamples)
		return;
	if (!v->pnote)
		return;
	if (insmode(ip))
		I = it_instrument(ip, i);
	else
		s = valid_sample(ip, i) ? i : 0;
	if (I && real_note(v->pnote)) {
		const uint32_t m = I->sample_map[v->pnote - 1];

		if (compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !midi_instrument(I) && m == 0) {
			v->ins = i;
			v->ins_old = 0;
			return;
		}
		s = valid_sample(ip, m) ? m : 0;
	} else if (insmode(ip)) {
		if (v->pnote > 120)
			return;
		if (compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !I) {
			v->ins = 0;
			v->pins = 0;
			return;
		}
		s = 0;
	}
	S = s ? it_sample(ip, s) : NULL;
	if (from_cell && S)
		v->vol = S->volume;
	changed = (I ? i : 0) != v->ins || v->ins_old || !v->has_data;
	v->ins = I ? i : 0;
	v->ins_old = 0;
	v->pins = 0;
	if (S) {
		v->ivol = I ? (S->global_volume * I->global_volume) >> 7 : S->global_volume;
		if (!compat(ip, TABBY_COMPAT_IT_PANNING_RESET))
			instrument_pan(ip, v, I, S);
	}
	if (compat_gxx(ip) && porta && v->smp && s != v->smp && v->inc) {
		s = v->smp;
		S = it_voice_sample(ip, v);
		retained = 1;
	}
	if (compat(ip, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && I && !changed && s != smp1 && v->smp
	    && !real_note(v->r_note))
		return;
	if (!I && s != smp1 && porta)
		v->flags |= IT_F_NEWNOTE;
	reset = !v->plen || (from_cell && porta && compat_gxx(ip))
		|| (from_cell && !porta && (v->flags & (IT_F_KEYOFF | IT_F_NOTEFADE)) && oldfx(ip));
	if (I) {
		if (reset) {
			int always;

			if (compat(ip, TABBY_COMPAT_IT_CARRY_AFTER_NOTE_OFF))
				always = changed || v->fade == 0 || !real_note(v->r_note);
			else
				always = changed || v->fade == 0 || (v->flags & IT_F_KEYOFF);
			env_reset(ip, v, always, porta);
		} else if (!(I->flags & TABBY_INS_ENV_ON)) {
			v->env[0] = 0;
		}
		if (!porta)
			swing_draws(ip, v, I);
	} else if (reset) {
		v->flags |= IT_F_FASTRAMP;
	}
	if (!S) {
		v->smp = 0;
		v->ivol = 0;
		return;
	}
	had_keyoff = (v->flags & IT_F_KEYOFF) != 0;
	if (s == v->smp && (retained || !v->smp_old) && v->has_data && v->plen) {
		if (porta && changed && I && compat(ip, TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO))
			v->flags &= ~(IT_F_KEYOFF | IT_F_NOTEFADE);
		return;
	}
	if (porta && !v->plen && compat(ip, TABBY_COMPAT_IT_PORTA_NO_NOTE))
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
	if (v->r_note == IT_NOTE_OFF && oldfx(ip) && s != smp1) {
		if (v->smp) {
			const struct tabby_song_sample *C = it_voice_sample(ip, v);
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
		v->smp_old = 0;
	v->c5 = S->c5speed;
	v->loop_start = S->loop_start;
	v->loop_end = S->loop_end;
	/* a slide after a key off doesn't go back into the sustain loop */
	sustain = !porta || (I && !had_keyoff) || !compat(ip, TABBY_COMPAT_IT_NO_SUSTAIN_ON_PORTAMENTO);
	if (sustain && (v->flags & IT_F_SUSTAIN))
		activate_sustain_loop(v, S);
	else if (v->flags & IT_F_LOOP)
		activate_sample_loop(v, S);
}

/* Starts a sample for a note (control 9.3 step 9) */
static void start_sample(struct it_voice *v, uint32_t s, const struct tabby_song_sample *S)
{
	take_sample(v, s, S);
	v->smp_old = 0;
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
static void fresh_note(struct it_player *ip, struct it_voice *v, const struct tabby_song_instrument *I, int retrig)
{
	env_reset(ip, v, 0, 0);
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

static void note_change(struct it_player *ip, int c, int note, int porta, int retrig, int keep)
{
	struct it_voice *v = &ip->v[c];
	const struct tabby_song_instrument *I;
	const struct tabby_song_sample *S;
	uint32_t s;
	int t;
	int32_t f;

	if (!note)
		return;
	t = note;
	s = v->smp;
	I = insmode(ip) && v->ins ? it_instrument(ip, v->ins) : NULL;
	v->ins_old = 0;
	if (I && real_note(note)) {
		const uint32_t m = I->sample_map[note - 1];

		if (compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT) && !midi_instrument(I) && m == 0)
			return;
		if (!(keep && porta && v->smp) && valid_sample(ip, m))
			s = m;
		note = map_note(I, note);
	}
	if (note > 120) {
		v->pnote = IT_NOTE_OFF;
		if (note == IT_NOTE_OFF) {
			key_off(ip, v);
			if (!porta && oldfx(ip) && v->r_ins)
				v->flags &= ~(IT_F_NOTEFADE | IT_F_KEYOFF);
		} else if (note == IT_NOTE_CUT) {
			note_cut(v);
		} else if (insmode(ip)) {
			v->flags |= IT_F_NOTEFADE;
		}
		return;
	}
	S = s ? it_sample(ip, s) : NULL;
	if (!S)
		return;
	if (!porta)
		v->c5 = S->c5speed;
	if (porta && !v->inc && compat(ip, TABBY_COMPAT_IT_PORTA_NO_NOTE))
		porta = 0;
	if (note < 1)
		note = 1;
	v->note = t < 1 ? 1 : t > 120 ? 120 : t;
	v->pins = 0;
	f = it_pitch_of_note(ip, note, v->c5);
	v->pbr_delta = 0;
	if (f) {
		if (porta && v->freq) {
			v->ptarget = f;
		} else {
			v->ptarget = 0;
			v->freq = f;
		}
		if (!porta || !v->plen)
			start_sample(v, s, S);
		if ((v->pos >> 32) >= (int64_t)v->plen)
			v->pos = (int64_t)v->loop_start << 32;
	} else {
		porta = 0;
	}
	if (compat(ip, TABBY_COMPAT_IT_PANNING_RESET))
		instrument_pan(ip, v, I, S);
	if (compat(ip, TABBY_COMPAT_IT_PITCH_PAN_SEPARATION) && I && I->pps) {
		int32_t p;

		if (!v->span)
			v->span = (uint16_t)(v->pan + 1);
		p = v->pan + ((v->note - (int32_t)I->ppc - 1) * I->pps) / 2;
		v->pan = p < 0 ? 0 : p > 256 ? 256 : p;
	}
	if (I)
		v->nna = I->nna;
	if (!(porta && (!compat_gxx(ip) || !v->r_ins)))
		v->flags &= ~IT_F_KEYOFF;
	if (!porta)
		fresh_note(ip, v, I, retrig);
}

/* Control 8.3 */
static void notes_and_instruments(struct it_player *ip, int c, int *porta)
{
	struct it_voice *v = &ip->v[c];
	int note = v->r_note, ins = v->r_ins, p;

	if (insmode(ip) && (real_note(note) || note == 0)) {
		const int k = ins ? ins : v->lastins;

		if (k && !it_instrument(ip, (uint32_t)k)) {
			note = 0;
			ins = 0;
		}
	}
	if (insmode(ip) && ins && !real_note(note)) {
		if ((*porta && compat_gxx(ip)) || (!*porta && oldfx(ip)))
			env_reset(ip, v, 1, *porta);
	}
	if (ins && note == 0) {
		if (insmode(ip)) {
			const struct tabby_song_sample *S = it_voice_sample(ip, v);

			if (S)
				v->vol = S->volume;
			if ((uint32_t)ins != v->ins
			    || (compat(ip, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && !v->has_data))
				note = v->pnote;
		} else {
			if (valid_sample(ip, (uint32_t)ins))
				v->vol = it_sample(ip, (uint32_t)ins)->volume;
			if ((uint32_t)ins != v->smp
			    || (compat(ip, TABBY_COMPAT_IT_MULTI_SAMPLE_INSTRUMENT_NUMBER) && !v->has_data))
				note = v->pnote;
		}
	}
	if (insmode(ip) ? (uint32_t)ins > ip->ninstruments : (uint32_t)ins > ip->nsamples)
		ins = 0;
	if (note > 120) {
		if (ins) {
			uint32_t s = 0;

			if (!insmode(ip)) {
				s = (uint32_t)ins;
			} else {
				const struct tabby_song_instrument *I = it_instrument(ip, (uint32_t)ins);

				if (I && v->note >= 0 && v->note < 120)
					s = I->sample_map[v->note];
			}
			if (valid_sample(ip, s))
				v->vol = it_sample(ip, s)->volume;
			if (!oldfx(ip))
				ins = 0;
		}
	}
	p = v->pnote;
	if (real_note(note)) {
		v->pnote = note;
		if (!*porta)
			nna(ip, c, ins, note, 0);
		if (v->span)
			restore_pan(v);
	}
	if (ins) {
		const uint32_t before = v->smp;

		instrument_change(ip, c, (uint32_t)ins, *porta, 1);
		if (real_note(note))
			v->pins = 0;
		if (compat(ip, TABBY_COMPAT_IT_PORTAMENTO_SWAP_RESETS_POS)) {
			if (real_note(note) && v->smp != before)
				v->pos = 0;
		} else if (v->smp != before && real_note(note)) {
			*porta = 0;
		}
	}
	if (note) {
		if (!ins && v->pins && real_note(note)) {
			if (real_note(p) && compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL))
				v->pnote = p;
			instrument_change(ip, c, (uint32_t)v->pins, *porta, 0);
			v->pnote = note;
			v->pins = 0;
		}
		note_change(ip, c, note, *porta, 0, !ins);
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

static void p_step(struct it_player *ip, struct it_voice *v, int param, int fr)
{
	int x, y, d = 0;

	(void)ip;
	if (param)
		v->m_p = param;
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

static void tone_porta(struct it_player *ip, struct it_voice *v, int g, int fr)
{
	const int hertz = compat(ip, TABBY_COMPAT_PERIODS_ARE_HERTZ);

	v->flags |= IT_F_PORTA;
	if (fr || !v->freq || !v->ptarget)
		return;
	if (g == 0 && v->r_ft == FX('L')) {
		if (!compat(ip, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES))
			return;
		if ((ip->song_flags & TABBY_SONG_LINEAR) && v->freq > 1)
			v->freq--;
		if (v->freq < v->ptarget) {
			v->freq = v->ptarget;
			v->ptarget = 0;
		}
	} else if (g && v->freq < v->ptarget) {
		v->freq = it_slide(ip, v, v->freq, hertz ? 4 * g : -4 * g, 1);
		if (v->freq >= v->ptarget) {
			v->freq = v->ptarget;
			v->ptarget = 0;
		}
	} else if (g) {
		v->freq = it_slide(ip, v, v->freq, hertz ? -4 * g : 4 * g, 1);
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
static void porta_memory(struct it_player *ip, struct it_voice *v)
{
	const int gxx = compat_gxx(ip);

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

static void volume_column(struct it_player *ip, int c, int start, int fr)
{
	struct it_voice *v = &ip->v[c];
	const int p = v->r_vp;
	const int dps = compat(ip, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	const int ftick = compat(ip, TABBY_COMPAT_IT_FIRST_TICK_HANDLING);
	/* the start tick volume c, d, e, f and g go by: the first-tick flag
	 * when kITFirstTickHandling is clear (control 3.1.6) */
	const int start2 = ftick ? start : ip->first;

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
			v->freq = it_slide(ip, v, v->freq, (v->r_vt == TABBY_ITR_VOL_PITCH_UP ? 4 : -4) * v->m_ef, 0);
		break;
	case TABBY_ITR_VOL_TONE_PORTAMENTO:
		if (!dps) {
			int q = volcol_porta[p & 15];

			if (!compat_gxx(ip)) {
				if (!q)
					q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		if (!start2)
			tone_porta(ip, v, v->m_g, fr);
		break;
	case TABBY_ITR_VOL_VIBRATO_DEPTH:
		vibrato_setup(v, p);
		break;
	case TABBY_ITR_VOL_VIBRATO_SPEED:
		v->vib_speed = p;
		break;
	case TABBY_ITR_VOL_PAN_SLIDE_LEFT:
		p_step(ip, v, 16 * p + 15, ip->first);
		break;
	case TABBY_ITR_VOL_PAN_SLIDE_RIGHT:
		p_step(ip, v, 0xF0 + (p & 15), ip->first);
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

static void s_effect(struct it_player *ip, int c, int param)
{
	struct it_voice *v = &ip->v[c];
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
		if (ip->first) {
			ip->extra += (uint32_t)x;
			ip->remain += (uint32_t)x;
		}
		break;
	case 0x7:
		if (!ip->first)
			break;
		if (x <= 2) {
			for (i = IT_CHANNELS; i < IT_VOICES; i++) {
				struct it_voice *b = &ip->v[i];

				if (b->owner != c + 1)
					continue;
				if (x == 0) {
					b->flags |= IT_F_NOTEFADE;
					b->fade = 0;
				} else if (x == 1) {
					key_off(ip, b);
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
		if (ip->first) {
			v->pan = 16 * x + 8;
			v->flags &= ~IT_F_SURROUND;
			v->pbr_delta = 0;
			v->span = 0;
			v->flags |= IT_F_FASTRAMP;
			v->pswing = 0;
		}
		break;
	case 0x9:
		if (!ip->first)
			break;
		if (x == 0) {
			v->flags &= ~IT_F_SURROUND;
			v->span = 0;
		} else if (x == 1) {
			v->flags |= IT_F_SURROUND;
			v->pan = 128;
			v->span = 0;
		} else if (x == 0xE) {
			v->flags &= ~IT_F_BACKWARDS;
		} else if (x == 0xF) {
			if (v->pos == 0 && v->plen && (real_note(v->r_note) || !(v->flags & IT_F_LOOP)))
				v->pos = ((int64_t)(v->plen - 1) << 32) | 0xFFFFFFFFll;
			v->flags |= IT_F_BACKWARDS;
		}
		break;
	case 0xA:
		if (ip->first)
			v->m_offset = (v->m_offset & 0xFFFFu) | ((uint32_t)x << 16);
		break;
	case 0xB:
		if (ip->first)
			pattern_loop(ip, v, x);
		break;
	case 0xC:
		if (ip->first) {
			v->cut = x ? x : 1;
		} else {
			v->cut = (int)((uint32_t)v->cut - 1u);
			if (v->cut == 0)
				note_cut(v);
		}
		break;
	case 0xE:
		if (ip->first && ip->repeats == 0)
			ip->repeats = x + 1;
		break;
	case 0xF:
		v->macro = x;
		break;
	default:
		break;
	}
}

static void effect(struct it_player *ip, int c)
{
	struct it_voice *v = &ip->v[c];
	const int p = v->r_fp;
	const int first = ip->first, fr = ip->first || ip->row_pass;
	const int dps = compat(ip, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	int x, y;

	switch (v->r_ft) {
	case FX('A'):
		if (first && p)
			ip->speed = ip->remain = (uint32_t)p;
		break;
	case FX('B'):
		if (ip->next_order >= (uint32_t)p)
			ip->jumped_back = 1;
		if (!ip->ignore_back || ip->next_order < (uint32_t)p)
			ip->next_order = (uint32_t)p - 1;
		ip->next_row = NEXT_ORDER_MARKER;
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
				v->freq = it_slide(ip, v, v->freq, down ? -y : y, 0);
				if (!compat(ip, TABBY_COMPAT_PERIODS_ARE_HERTZ) && !(ip->song_flags & TABBY_SONG_LINEAR)
				    && v->freq > 65535)
					v->freq = 65535;
			}
		} else if (!fr) {
			v->freq = it_slide(ip, v, v->freq, down ? -4 * m : 4 * m, 0);
		}
		break;
	}
	case FX('G'):
		if (!dps) {
			int q = p;
			if (!compat_gxx(ip)) {
				if (!q)
					q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		tone_porta(ip, v, v->m_g, fr);
		break;
	case FX('H'):
		vibrato_setup(v, p);
		break;
	case FX('I'):
		if (first) {
			int m = p;

			if (!m)
				m = v->m_i;
			else if (!oldfx(ip))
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
			if (!compat_gxx(ip)) {
				q = v->m_ef;
				v->m_ef = q;
			}
			if (q)
				v->m_g = q;
		}
		tone_porta(ip, v, v->m_g, fr);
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
			if (compat(ip, TABBY_COMPAT_IT_OFFSET_WITH_INSTR_NUMBER))
				n = v->r_ins ? v->pnote : v->r_note;
			else
				n = v->r_note;
			if (real_note(n)) {
				if (v->m_offset > v->plen)
					v->pos = oldfx(ip) ? (int64_t)v->plen << 32 : 0;
				else
					v->pos = (int64_t)v->m_offset << 32;
			}
		}
		break;
	case FX('P'):
		p_step(ip, v, p, fr);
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

				v->retrig = y;
				if (compat(ip, TABBY_COMPAT_IT_SHORT_SAMPLE_RETRIG) && !v->plen
				    && !midi_instrument(it_voice_instrument(ip, v)))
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
					nna(ip, c, 0, n, 1);
				note_change(ip, c, n, 1, 1, 0);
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
		if (!(fr && oldfx(ip))) {
			const int pos = v->trem_pos & 255;

			v->trem_pos = (pos + 4 * v->trem_speed) & 255;
			v->trem_delta = (it_wave(ip, v->trem_type, pos) * v->trem_depth) >> 5;
		}
		break;
	case FX('S'):
		s_effect(ip, c, v->m_s);
		break;
	case FX('T'):
		if (first) {
			if (p)
				v->m_t = p;
			if (v->m_t >= 0x20)
				ip->tempo = (uint32_t)v->m_t;
		} else {
			const int m = v->m_t;

			if ((m >> 4) == 0) {
				int t = (int)ip->tempo - (m & 15);
				ip->tempo = (uint32_t)(t < 32 ? 32 : t);
			} else if ((m >> 4) == 1) {
				int t = (int)ip->tempo + (m & 15);
				ip->tempo = (uint32_t)(t > 255 ? 255 : t);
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
		if (ip->row_pass && p <= 128)
			ip->gvol = p;
		break;
	case FX('W'):
		if (p)
			v->m_w = p;
		x = v->m_w >> 4;
		y = v->m_w & 15;
		if (y == 0xF && x) {
			if (first)
				ip->gvol += x;
		} else if (x == 0xF && y) {
			if (first)
				ip->gvol -= y;
		} else if (!first) {
			ip->gvol += x ? x : -y;
		}
		ip->gvol = clamp(ip->gvol, 0, 128);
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
			const int val = (int)(it_draw(ip) % 128) - 64;

			if (compat(ip, TABBY_COMPAT_IT_SAMPLE_AND_HOLD_PANBRELLO)) {
				if (v->pbr_pos == 0 || v->pbr_pos >= v->pbr_speed) {
					v->pbr_pos = 0;
					v->pbr_held = val;
				}
				v->pbr_pos++;
				v->pbr_delta = v->pbr_held;
			} else {
				v->pbr_pos += v->pbr_speed;
				v->pbr_delta = val;
			}
		} else {
			v->pbr_delta = it_wave(ip, v->pbr_type, v->pbr_pos & 255);
			v->pbr_pos += v->pbr_speed;
		}
		break;
	case FX('Z'):
		if (first)
			zxx(ip, c);
		break;
	case TABBY_ITR_FX_SET_VOLUME:
		if (first) {
			v->vol = p < 64 ? 4 * p : 256;
			v->flags |= IT_F_FASTRAMP;
		}
		break;
	case TABBY_ITR_FX_KEY_OFF:
		if (ip->speed - ip->remain == (uint32_t)p)
			key_off(ip, v);
		break;
	case TABBY_ITR_FX_ENV_POS:
		if (first) {
			v->env[0] = v->env[1] = v->env[2] = p;
			if (insmode(ip) && v->ins) {
				const struct tabby_song_instrument *I = it_voice_instrument(ip, v);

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
			const int n = it_note_of_pitch(ip, v->freq, v->c5);

			v->ns_count = (uint32_t)v->ns_speed;
			v->freq = it_pitch_of_note(ip, v->r_ft == TABBY_ITR_FX_NOTE_SLIDE_UP ? n + v->ns_step : n - v->ns_step, v->c5);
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
static int empty_slot(const struct it_player *ip, struct it_voice *v)
{
	const struct tabby_song_instrument *I;
	const int n = v->r_note ? v->r_note : v->pnote;

	if (!v->r_ins || !compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL) || !insmode(ip))
		return 0;
	I = it_instrument(ip, (uint32_t)v->r_ins);
	if (!I || midi_instrument(I) || !real_note(n) || I->sample_map[n - 1] != 0)
		return 0;
	v->pnote = n;
	v->r_vt = 0;
	v->r_ft = 0;
	return 1;
}

static void cell_pass(struct it_player *ip)
{
	const int dps = compat(ip, TABBY_COMPAT_IT_DOUBLE_PORTAMENTO_SLIDES);
	const int ftick = compat(ip, TABBY_COMPAT_IT_FIRST_TICK_HANDLING);
	const int count = ip->flow_only ? ip->flow_count : IT_CHANNELS;
	int c, i;

	ip->loop_running = 0;
	for (i = 0; i < count; i++) {
		struct it_voice *v;
		int porta, start, sdx = 0;

		c = ip->flow_only ? ip->flow_list[i] : i;
		v = &ip->v[c];

		v->rowcmd = IT_CMD_NONE;
		v->flags &= ~(IT_F_FASTRAMP | IT_F_NEWNOTE);
		if (!compat(ip, TABBY_COMPAT_IT_PANBRELLO_HOLD))
			v->pbr_delta = 0;
		porta = v->r_ft == FX('G') || v->r_ft == FX('L') || v->r_vt == TABBY_ITR_VOL_TONE_PORTAMENTO;
		start = ip->first;
		if (v->r_ins && start)
			v->pins = v->r_ins;
		if (empty_slot(ip, v))
			continue;
		if (v->r_ft == FX('S')) {
			if (v->r_fp)
				v->m_s = v->r_fp;
			if ((v->m_s >> 4) == 0xD) {
				sdx = 1;
				if (ip->row_pass) {
					v->delay = (v->m_s & 15) ? (v->m_s & 15) : 1;
					if (dps && !ftick)
						porta_memory(ip, v);
					continue;
				}
				v->delay--;
				if (v->delay > 0)
					continue;
				start = v->delay == 0;
			}
		}
		if (start && !ip->flow_only)
			notes_and_instruments(ip, c, &porta);
		/* With SDx the memories are set on the tick the delay runs out, after
		 * the note starts, so an NNA copy keeps the earlier values */
		if (dps && (sdx ? start && ftick : ip->row_pass))
			porta_memory(ip, v);
		if (!ip->flow_only)
			volume_column(ip, c, start, ip->first || ip->row_pass);
		effect(ip, c);
		if (v->r_vt == TABBY_ITR_VOL_VIBRATO_DEPTH && v->r_ft == FX('H'))
			vibrato_setup(v, v->r_vp);
		if (v->pl_count)
			ip->loop_running = 1;
	}
	for (i = 0; i < count; i++) {
		const struct it_voice *v = &ip->v[ip->flow_only ? ip->flow_list[i] : i];

		if (v->r_ft == FX('C') && !ip->loop_running) {
			ip->break_row = (uint32_t)v->r_fp;
			ip->next_row = NEXT_ORDER_MARKER;
		}
	}
}

/* ------------------------------------------------------------------------ */
/* The order walk (control 6.1) and the tick (5.1) */

/* 0, or -1 when the song ends */
static int walk(struct it_player *ip)
{
	unsigned e;

	ip->next_row++;
	if (ip->next_row < it_pattern_rows(ip, ip->cur_pattern)) {
		ip->cur_row = ip->next_row;
		return 0;
	}
	ip->next_row = ip->break_row;
	ip->break_row = 0;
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
	const int count = ip->flow_only ? ip->flow_count : IT_CHANNELS;
	uint64_t h = 0xCBF29CE484222325ull;
	int c, i;

	for (i = 0; i < count; i++) {
		c = ip->flow_only ? ip->flow_list[i] : i;
		if (ip->v[c].pl_count) {
			h = (h ^ (uint64_t)c) * 0x100000001B3ull;
			h = (h ^ (uint64_t)(ip->v[c].pl_count & 0xFF)) * 0x100000001B3ull;
		}
	}
	return h;
}

static void latch(struct it_player *ip, int c, const struct tabby_itr_cell *cell)
{
	struct it_voice *v = &ip->v[c];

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
	const int slots = insmode(ip) && compat(ip, TABBY_COMPAT_IT_EMPTY_NOTE_MAP_SLOT_IGNORE_CELL);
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
				latch(ip, c, &cells[c]);
				if (empty_slot(ip, &ip->v[c]))
					continue;
			}
			if (!flow_effect(&ip->v[c], &cells[c]))
				continue;
		}
		latch(ip, c, &cells[c]);
		ip->flow_list[ip->flow_count++] = (uint8_t)c;
	}
	for (; next < loops; next++) {
		latch(ip, looping[next], &none);
		ip->flow_list[ip->flow_count++] = looping[next];
	}
}

int it_tick(struct it_player *ip, struct it_step *st)
{
	int c;

	memset(st, 0, sizeof(*st));
	st->from = UINT32_MAX;
	ip->first = 0;
	ip->row_pass = 0;
	ip->remain--;
	if (ip->remain == 0) {
		ip->remain = ip->speed + ip->extra;
		ip->repeats--;
		if (ip->repeats <= 0) {
			ip->repeats = 0;
			if (walk(ip) < 0) {
				st->stopped = 1;
				ip->tick_len = 0;
				return 1;
			}
			st->row_started = 1;
			st->order = (int)ip->cur_order;
			st->row = (int)ip->cur_row;
			st->from = ip->step_from;
			ip->step_from = UINT32_MAX;
			st->hash = loop_hash(ip);
			ip->reported_order = st->order;
			ip->reported_row = st->row;
			if (ip->on_row && ip->on_row(ip, st) == IT_ROW_STOP) {
				ip->tick_len = 0;
				return 1;
			}
			ip->extra = 0;
			ip->remain = ip->speed;
			ip->first = 1;
			ip->start_count = 0;
		}
		ip->start_count++;
		ip->row_pass = 1;
		ip->pgvol = ip->gvol;
		if (insmode(ip) && !ip->flow_only)
			start_macro(ip);
		if (ip->flow_only)
			latch_flow(ip);
		for (c = 0; c < IT_CHANNELS && !ip->flow_only; c++) {
			struct tabby_itr_cell cell;

			cell_at(ip, ip->cur_pattern, ip->cur_row, c, &cell);
			if (insmode(ip))
				midi_out(ip, c, &cell);
			latch(ip, c, &cell);
		}
		cell_pass(ip);
	} else {
		ip->start_count++;
		if (insmode(ip) && !ip->flow_only) {
			start_macro(ip);
			for (c = 0; c < IT_CHANNELS; c++)
				midi_out(ip, c, NULL);
		}
		if (ip->speed + ip->extra && ip->remain % (ip->speed + ip->extra) == 0)
			ip->first = 1;
		cell_pass(ip);
	}
	if (ip->tempo == 0) {
		ip->stopped = 1;
		st->stopped = 1;
		ip->tick_len = 0;
		return 1;
	}
	ip->tick_len = it_tick_length(ip->rate, ip->tempo);
	st->length = ip->tick_len;
	if (!ip->flow_only)
		it_voice_pass(ip);
	return 0;
}
