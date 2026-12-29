/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Edits of the song settings, the channels, the macros and the message (SPEC-edit 8.2,
 * 8.3) */

#include <string.h>

#include "edit-internal.h"

#define SONG_FLAGS (TABBY_SONG_MONO | TABBY_SONG_INSTRUMENTS | TABBY_SONG_LINEAR | TABBY_SONG_OLD_EFFECTS \
	| TABBY_SONG_COMPAT_GXX | TABBY_SONG_EMBED_MIDI | TABBY_SONG_EXT_FILTER)
#define CHANNEL_FLAGS (TABBY_CHANNEL_MUTED | TABBY_CHANNEL_SURROUND)

/* ------------------------------------------------------------------------ */
/* Staging */

static struct tabby_staged_song *staged(tabby_edit *e)
{
	struct tabby_staged_song *st;

	if (!e || e->state != TABBY_EDIT_OPEN)
		return NULL;
	if (e->song)
		return e->song;
	st = (struct tabby_staged_song *)tabby_song_mem_zalloc(&e->mem, sizeof(*st));
	if (!st) {
		tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
		return NULL;
	}
	st->settings = e->q->settings;
	/* the restart order's rewrite comes first and takes it away */
	if (e->restart_staged)
		st->settings.restart = 0;
	memcpy(st->channels, e->q->channels, sizeof(st->channels));
	memcpy(st->macros, e->q->macros, sizeof(st->macros));
	e->song = st;
	return st;
}

struct tabby_song_settings *tabby_edit_settings(tabby_edit *e)
{
	struct tabby_staged_song *st = staged(e);

	return st ? &st->settings : NULL;
}

struct tabby_song_channel *tabby_edit_channel(tabby_edit *e, int channel)
{
	struct tabby_staged_song *st;

	if (e && e->state == TABBY_EDIT_OPEN && (channel < 0 || channel >= TABBY_SONG_CHANNELS)) {
		tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
		return NULL;
	}
	st = staged(e);
	return st ? &st->channels[channel] : NULL;
}

uint8_t *tabby_edit_macros(tabby_edit *e)
{
	struct tabby_staged_song *st = staged(e);

	return st ? st->macros : NULL;
}

static void drop_message(tabby_edit *e)
{
	struct tabby_staged_song *st = e->song;

	if (st->message)
		tabby_song_mem_free(&e->q->mem, st->message, st->message_size);
	st->message = NULL;
}

int tabby_edit_message(tabby_edit *e, const char *utf8, size_t length)
{
	struct tabby_staged_song *st;
	size_t i, n = 0;

	if (!e)
		return TABBY_SONG_ERR_ARGUMENT;
	if (e->state != TABBY_EDIT_OPEN)
		return TABBY_SONG_ERR_BUSY;
	if ((!utf8 && length) || length == SIZE_MAX || (length && memchr(utf8, 0, length)))
		return tabby_edit_fail(e, TABBY_SONG_ERR_ARGUMENT);
	st = staged(e);
	if (!st)
		return TABBY_SONG_ERR_NOMEM;
	drop_message(e);
	st->message_staged = 1;
	st->message_size = length + 1;
	st->message = (char *)tabby_song_mem_alloc(&e->q->mem, st->message_size);
	if (!st->message)
		return tabby_edit_fail(e, TABBY_SONG_ERR_NOMEM);
	for (i = 0; i < length; i++) {
		if (utf8[i] == '\r' && i + 1 < length && utf8[i + 1] == '\n')
			continue;
		st->message[n++] = (char)(utf8[i] == '\r' ? '\n' : utf8[i]);
	}
	st->message[n] = 0;
	st->message_length = n;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Prepare */

/* The settings an edit can change. An import can give any value of their fields but for a
 * global volume past an S3M's 255 times 2. */
static int tidy_settings(const struct tabby_song_settings *was, const struct tabby_song_settings *in,
	struct tabby_song_settings *out)
{
	struct tabby_song_settings s = *was;

	if (!tabby_edit_text_ok(in->title) || ((in->flags ^ was->flags) & ~SONG_FLAGS)
	    || ((in->compat ^ was->compat) & ~(uint32_t)TABBY_COMPAT_ALL)
	    || (in->global_volume != was->global_volume && in->global_volume > 510))
		return TABBY_SONG_ERR_ARGUMENT;
	memcpy(s.title, in->title, sizeof(s.title));
	s.flags = in->flags;
	s.compat = in->compat;
	s.speed = in->speed;
	s.tempo = in->tempo;
	s.global_volume = in->global_volume;
	s.mixing_volume = in->mixing_volume;
	s.pan_separation = in->pan_separation;
	s.restart = in->restart;
	s.highlight_minor = in->highlight_minor;
	s.highlight_major = in->highlight_major;
	*out = s;
	return TABBY_SONG_OK;
}

static int same_channel(const struct tabby_song_channel *a, const struct tabby_song_channel *b)
{
	return a->pan == b->pan && a->volume == b->volume && a->flags == b->flags && !a->mute_edited == !b->mute_edited;
}

/* The header's fields for the settings that changed. Several bytes can stand for one value, so
 * the host's own, as in the record of an import, is taken where that's what it means. */
static void raw_settings(tabby_song_sequence *now, const struct tabby_song_settings *was, const struct tabby_song_settings *in)
{
	struct tabby_song_settings *s = &now->settings, means = *in;
	const int s3m = now->profile.format == TABBY_SONG_FORMAT_S3M;

	means.speed = means.tempo = 0;
	means.global_volume = UINT16_MAX;
	tabby_song_header_values(&means, now->profile.format, now->profile.made_from);
	if (in->raw_speed != was->raw_speed && means.speed && means.speed == s->speed)
		s->raw_speed = in->raw_speed;
	else if (s->speed != was->speed)
		s->raw_speed = s->speed;
	if (in->raw_tempo != was->raw_tempo && means.tempo && means.tempo == s->tempo)
		s->raw_tempo = in->raw_tempo;
	else if (s->tempo != was->tempo)
		s->raw_tempo = s->tempo;
	if (in->raw_global_volume != was->raw_global_volume && means.global_volume == s->global_volume)
		s->raw_global_volume = in->raw_global_volume;
	else if (s->global_volume != was->global_volume)
		s->raw_global_volume = now->profile.format == TABBY_SONG_FORMAT_MDL && s->global_volume
			? 2 * s->global_volume - 1 : s3m || now->profile.format == TABBY_SONG_FORMAT_STM
			|| (now->profile.format == TABBY_SONG_FORMAT_MO3 && now->profile.made_from != TABBY_SONG_FORMAT_IT)
			? s->global_volume / 2 : s->global_volume;
	if (now->profile.format == TABBY_SONG_FORMAT_MO3) {
		if (in->raw_mixing_volume != was->raw_mixing_volume && means.mixing_volume == s->mixing_volume)
			s->raw_mixing_volume = in->raw_mixing_volume;
		else if (s->mixing_volume != was->mixing_volume)
			s->raw_mixing_volume = (uint8_t)tabby_bass_level(s->mixing_volume);
		if (in->raw_pan_separation != was->raw_pan_separation && means.pan_separation == s->pan_separation)
			s->raw_pan_separation = in->raw_pan_separation;
		else if (s->pan_separation != was->pan_separation)
			s->raw_pan_separation = s->pan_separation;
	} else if (s->mixing_volume != was->mixing_volume)
		s->raw_mixing_volume = s3m ? (uint8_t)((s->raw_mixing_volume & 0x80)
			| (s->mixing_volume > 127 ? 127 : s->mixing_volume)) : s->mixing_volume;
	if (s3m && ((s->flags ^ was->flags) & TABBY_SONG_MONO))
		s->raw_mixing_volume = (uint8_t)(s->flags & TABBY_SONG_MONO ? s->raw_mixing_volume & 0x7F
			: s->raw_mixing_volume | 0x80);
}

/* A channel's bytes in the header. Its muted flag is part of the pan byte in an IT file and of
 * the channel setting in an S3M. Returns 1 when an S3M got a pan byte. */
static int raw_channel(const tabby_song_sequence *q, int n, const struct tabby_song_channel *was,
	struct tabby_song_channel *c)
{
	const int muted = (c->flags & TABBY_CHANNEL_MUTED) != 0;
	const int turned = ((c->flags ^ was->flags) & TABBY_CHANNEL_MUTED) != 0;
	const int panned = c->pan != was->pan || ((c->flags ^ was->flags) & TABBY_CHANNEL_SURROUND);

	switch (q->profile.format) {
	case TABBY_SONG_FORMAT_MTM:
		if (panned && n < 32)
			c->raw_pan = (uint8_t)(c->pan > 255 ? 15 : (c->pan + 8) / 17);
		break;
	case TABBY_SONG_FORMAT_PSM:
		if (panned)
			c->raw_pan = (uint8_t)((c->pan > 255 ? 255 : c->pan) ^ 128);
		if (c->volume != was->volume)
			c->raw_volume = (uint8_t)(c->volume ? 4 * c->volume - 1 : 0);
		break;
	case TABBY_SONG_FORMAT_PSM16:
		if (panned && n < 32)
			c->raw_pan = (uint8_t)((c->raw_pan & 0xF0) | (15 - (c->pan * 15 + 128) / 256));
		break;
	case TABBY_SONG_FORMAT_MDL:
		if (panned && n < 32)
			c->raw_pan = (uint8_t)((c->raw_pan & 0x80) | (c->pan > 254 ? 127 : c->pan / 2));
		if (turned)
			c->raw_pan = (uint8_t)((c->raw_pan & 0x7F) | muted << 7);
		break;
	case TABBY_SONG_FORMAT_FAR:
		if (panned && n < 16)
			c->raw_pan = (uint8_t)((c->raw_pan & 0xF0) | (c->pan > 255 ? 15 : (c->pan + 8) / 17));
		break;
	case TABBY_SONG_FORMAT_ULT:
		/* there are pan bytes from version 3 on */
		if (panned && q->facts[0] >= 3)
			c->raw_pan = (uint8_t)(c->pan > 255 ? 15 : c->pan / 16);
		break;
	case TABBY_SONG_FORMAT_IT:
		if (panned)
			c->raw_pan = (uint8_t)((c->raw_pan & 0x80) | (c->flags & TABBY_CHANNEL_SURROUND ? 100 : (c->pan + 2) / 4));
		if (turned)
			c->raw_pan = (uint8_t)((c->raw_pan & 0x7F) | muted << 7);
		if (c->volume != was->volume)
			c->raw_volume = c->volume;
		break;
	case TABBY_SONG_FORMAT_S3M: {
		/* a channel the file doesn't use gets a sample channel's setting */
		const int fresh = turned && !muted && n < 32 && (c->setting & 0x7F) > 24;

		if (fresh)
			c->setting = (uint8_t)(n & 15);
		else if (turned)
			c->setting = (uint8_t)((c->setting & 0x7F) | muted << 7);
		if (panned || fresh) {
			const int p = (c->pan * 15 + 128) / 256;

			c->raw_pan = (uint8_t)(0x20 | p);
			return 1;
		}
		break;
	}
	}
	return 0;
}

int tabby_edit_new_channel(const tabby_song_sequence *q, int n, const struct tabby_song_channel *in, struct tabby_song_channel *out)
{
	const struct tabby_song_channel *was = &q->channels[n];

	out->pan = in->pan;
	out->volume = in->volume;
	out->flags = in->flags;
	if (was->mute_edited && !in->mute_edited) {
		/* the whole channel as it was before its flag changed, header and all */
		out->mute_edited = 0;
		out->setting = in->setting;
		out->raw_pan = in->raw_pan;
	} else if (((in->flags ^ was->flags) & TABBY_CHANNEL_MUTED) || in->mute_edited) {
		out->mute_edited = 1;
	}
	return raw_channel(q, n, was, out);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* An MO3's header, which the BASS rules play from (SPEC-load-mo3 10.1) */
static void mo3_header(tabby_song_sequence *now, const struct tabby_song_settings *was,
	const struct tabby_song_channel *channels_were, int macros)
{
	const struct tabby_song_settings *s = &now->settings;
	const int type = now->profile.made_from;
	const uint32_t changed = s->flags ^ was->flags;
	uint8_t *h = now->facts;
	uint32_t flags;
	int n;

	if (now->facts_len < 422)
		return;
	flags = h[15] | (uint32_t)h[16] << 8 | (uint32_t)h[17] << 16 | (uint32_t)h[18] << 24;
	h[13] = (uint8_t)s->raw_speed;
	h[14] = (uint8_t)s->raw_tempo;
	h[19] = (uint8_t)(s->raw_global_volume > 255 ? 255 : s->raw_global_volume);
	h[20] = s->raw_pan_separation;
	h[21] = s->raw_mixing_volume;
	if (changed & TABBY_SONG_LINEAR) {
		flags ^= TABBY_BF_LINEAR;
		now->mo3_slides_turned ^= 1;
	}
	if ((changed & TABBY_SONG_INSTRUMENTS) && type != TABBY_SONG_FORMAT_XM)
		flags = s->flags & TABBY_SONG_INSTRUMENTS ? flags | TABBY_BF_INSTRUMENTS : flags & ~TABBY_BF_INSTRUMENTS;
	if (type == TABBY_SONG_FORMAT_IT) {
		if (changed & TABBY_SONG_OLD_EFFECTS)
			flags = s->flags & TABBY_SONG_OLD_EFFECTS ? flags & ~TABBY_BF_IT_NEW_FX : flags | TABBY_BF_IT_NEW_FX;
		if (changed & TABBY_SONG_COMPAT_GXX)
			flags = s->flags & TABBY_SONG_COMPAT_GXX ? flags & ~TABBY_BF_GXX_SHARED : flags | TABBY_BF_GXX_SHARED;
		if (changed & TABBY_SONG_EXT_FILTER)
			flags = s->flags & TABBY_SONG_EXT_FILTER ? flags | TABBY_BF_EXT_FILTER : flags & ~TABBY_BF_EXT_FILTER;
	}
	put32(h + 15, flags);
	for (n = 0; n < TABBY_SONG_CHANNELS; n++) {
		const struct tabby_song_channel *c = &now->channels[n], *w = &channels_were[n];

		if (c->volume != w->volume)
			h[22 + n] = c->volume;
		if (c->pan == w->pan && !((c->flags ^ w->flags) & TABBY_CHANNEL_SURROUND))
			continue;
		/* 127 is surround in an IT's header */
		h[86 + n] = (uint8_t)(c->pan > 255 ? 255 : c->pan == 127 ? 128 : c->pan);
		if ((c->flags & TABBY_CHANNEL_SURROUND) && type == TABBY_SONG_FORMAT_IT)
			h[86 + n] = 127;
	}
	if (macros)
		tabby_bass_macro_bytes(now->macros, h + 150, h + 166);
}

int tabby_edit_song_build(tabby_edit *e)
{
	struct tabby_staged_song *st = e->song;
	tabby_song_sequence *now = e->now;
	const tabby_song_sequence *q = e->q;
	struct tabby_settings_change *c;
	int n, error, changed;

	if (!st)
		return TABBY_SONG_OK;
	c = &st->change;
	c->was = q->settings;
	memcpy(c->channels_were, q->channels, sizeof(c->channels_were));
	c->macros = memcmp(st->macros, q->macros, sizeof(st->macros)) != 0;
	error = tidy_settings(&q->settings, &st->settings, &now->settings);
	if (error != TABBY_SONG_OK)
		return error;
	raw_settings(now, &c->was, &st->settings);
	changed = c->macros || now->settings.raw_speed != c->was.raw_speed || now->settings.raw_tempo != c->was.raw_tempo
		|| now->settings.raw_global_volume != c->was.raw_global_volume
		|| now->settings.raw_mixing_volume != c->was.raw_mixing_volume
		|| now->settings.raw_pan_separation != c->was.raw_pan_separation
		|| now->settings.flags != c->was.flags || now->settings.compat != c->was.compat
		|| now->settings.speed != c->was.speed || now->settings.tempo != c->was.tempo
		|| now->settings.global_volume != c->was.global_volume || now->settings.mixing_volume != c->was.mixing_volume
		|| now->settings.pan_separation != c->was.pan_separation || now->settings.restart != c->was.restart;
	for (n = 0; n < TABBY_SONG_CHANNELS; n++) {
		const struct tabby_song_channel *in = &st->channels[n], *was = &q->channels[n];
		struct tabby_song_channel *out = &now->channels[n];

		if ((in->pan != was->pan && in->pan > 256) || (in->volume != was->volume && in->volume > 64)
		    || ((in->flags ^ was->flags) & ~CHANNEL_FLAGS))
			return TABBY_SONG_ERR_ARGUMENT;
		if (same_channel(in, was))
			continue;
		changed = 1;
		/* the header says that it has the pan bytes */
		if (tabby_edit_new_channel(q, n, in, out))
			now->facts[5] = 0xFC;
	}
	memcpy(now->macros, st->macros, sizeof(now->macros));
	if (now->profile.format == TABBY_SONG_FORMAT_MO3)
		mo3_header(now, &c->was, c->channels_were, c->macros);
	c->now = now->settings;
	memcpy(c->channels, now->channels, sizeof(c->channels));
	c->changed = changed;
	return TABBY_SONG_OK;
}

/* ------------------------------------------------------------------------ */
/* Commit and after */

void tabby_edit_song_swap(tabby_edit *e)
{
	struct tabby_staged_song *st = e->song;
	tabby_song_sequence *q = e->q;
	const tabby_song_sequence *now = e->now;

	if (!st)
		return;
	memcpy(q->channels, now->channels, sizeof(q->channels));
	memcpy(q->macros, now->macros, sizeof(q->macros));
	memcpy(q->facts, now->facts, sizeof(q->facts));
	q->mo3_slides_turned = now->mo3_slides_turned;
	if (st->message_staged) {
		char *message = q->message;
		const size_t size = q->message_size;

		q->message = st->message;
		q->message_size = st->message_size;
		q->message_len = st->message_length;
		st->message = message;
		st->message_size = size;
	}
}

void tabby_edit_song_end(tabby_edit *e)
{
	if (!e->song)
		return;
	drop_message(e);
	tabby_song_mem_free(&e->mem, e->song, sizeof(*e->song));
	e->song = NULL;
}
