/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The host-pulled effects pool (include/tabby/sfx.h, docs/sfx-api.md).
 *
 * Per voice and output frame, with p the 32.32 position, i = p >> 32, and
 * f the top 16 bits of p's fraction:
 *
 *   a = frame i, b = frame i + 1, or the loop's first frame past the end of
 *       a looping voice's loop, or frame i again past the end of a sound
 *       that isn't looping (both as 16-bit values; 8-bit u becomes
 *       (u - 128) * 256)
 *   x = a * 65536 + (b - a) * f    (linear; a * 65536 for nearest)
 *   out = floor((x * g + 2^45) / 2^46) for each side's 2.30 gain g
 *   p += step, where step = round(frequency * 2^32 / rate)
 *
 * Everything is integer, so the result is the same on every platform. */

#include <stdint.h>
#include <string.h>

#include "tabby/asset.h"
#include "tabby/sfx.h"

#include "../tabby-internal.h"
#include "sfx-internal.h"
#include "sfx-tables.h"

/* A sound's end as a 32.32 position, plus a step, has to fit in 63 bits,
 * and a frame index times the channel count in 32. */
TABBY_STATIC_ASSERT(TABBY_SFX_MAX_FRAMES <= 0x7fffffffu, "the longest sound");

#define FRAC_BITS 32
#define INTERP_BITS 16
#define OUT_SHIFT (INTERP_BITS + TABBY_SFX_GAIN_SHIFT)

struct sound {
	const void *data;
	void *copy;          /* what to free, if the pool made a copy */
	uint32_t frames;
	uint32_t rate;
	uint32_t loop_start, loop_end; /* what a looping voice repeats */
	uint8_t bits;
	uint8_t channels;
	uint8_t used;        /* the slot holds a sound */
	uint8_t held;        /* the host hasn't freed it */
	uint16_t generation;
	uint32_t voices;     /* voices made from it and not freed yet */
	tabby_asset_id bank; /* the bank it belongs to, or 0 */
};

struct voice {
	uint32_t sound;      /* slot */
	uint64_t pos;        /* 32.32 frames */
	uint64_t step;
	uint32_t gain_l, gain_r;
	int32_t volume, pan;
	int32_t fade;        /* attenuation added by its bank's fade, 0 otherwise */
	uint32_t frequency;  /* as set, 0 for the sound's own */
	uint32_t active_index;
	uint16_t generation;
	uint8_t used;
	uint8_t playing;
	uint8_t loop;
	struct tabby_gain_ramp ramp;
};

/* An effects bank (tabby/asset.h) */
struct bank {
	uint64_t bytes;      /* its sounds' data */
	uint32_t refs;       /* 0 once released */
	uint32_t playing;    /* voices of its sounds playing now */
	uint32_t fade_len, fade_t;
	uint16_t generation;
	uint8_t used;
	uint8_t fading;
};

struct tabby_sfx {
	struct tabby_sfx_options opt;
	struct tabby_sfx_allocator a;  /* the caller's, or malloc and free */
	struct sound *sounds;
	struct voice *voices;
	uint32_t *free_sounds;  /* stacks of free slots */
	uint32_t *free_voices;
	uint32_t num_free_sounds, num_free_voices;
	uint32_t *active;       /* the playing voices, in no particular order */
	uint32_t num_active;
	struct bank *banks;
	uint32_t *free_banks;
	uint32_t num_free_banks;
	uint32_t num_fading;    /* banks fading out */
	struct tabby_event_ring *events;
};

/* ------------------------------------------------------------------------ */
/* memory */

/* malloc() and free(), in sfx-libc.c so that a program that always passes
 * its own allocator never calls the libc heap through the pool */
const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

/* n zeroed objects of size bytes, or NULL */
static void *pool_calloc(const struct tabby_sfx_allocator *a, size_t n, size_t size)
{
	void *p;

	if (n && size > SIZE_MAX / n)
		return NULL;
	p = a->alloc(a->user, n * size);
	if (p)
		memset(p, 0, n * size);
	return p;
}

/* frees what pool_calloc(a, n, size) gave; NULL is fine */
static void pool_free(const struct tabby_sfx_allocator *a, void *p, size_t n, size_t size)
{
	if (p)
		a->free(a->user, p, n * size);
}

/* the size of a sound's data, which is also the size of its copy */
static size_t sound_bytes(const struct sound *snd)
{
	return (size_t)snd->frames * snd->channels * (snd->bits / 8);
}

/* ------------------------------------------------------------------------ */

static uint32_t make_id(uint32_t slot, uint16_t generation)
{
	return ((uint32_t)generation << 16) | (slot + 1);
}

/* the slot an ID names, or -1 */
static int32_t sound_slot(const tabby_sfx *s, tabby_sfx_sound_id id)
{
	uint32_t slot = (id & 0xffff) - 1;

	if (!s || !(id & 0xffff) || slot >= s->opt.max_sounds)
		return -1;
	if (!s->sounds[slot].used || !s->sounds[slot].held || s->sounds[slot].generation != (id >> 16))
		return -1;
	return (int32_t)slot;
}

static struct voice *voice_get(const tabby_sfx *s, tabby_sfx_voice_id id)
{
	uint32_t slot = (id & 0xffff) - 1;

	if (!s || !(id & 0xffff) || slot >= s->opt.max_voices)
		return NULL;
	if (!s->voices[slot].used || s->voices[slot].generation != (id >> 16))
		return NULL;
	return &s->voices[slot];
}

/* the gain for an attenuation in hundredths of a dB; DSBVOLUME_MIN and
 * anything past it is silence */
static uint32_t gain_for(int32_t attenuation)
{
	return (attenuation >= TABBY_SFX_GAIN_ENTRIES) ? 0 : tabby_sfx_gain_table[attenuation];
}

/* the pan takes its value off the far side and adds to the volume's
 * attenuation there */
static void gains_for(int32_t volume, int32_t pan, uint32_t *left, uint32_t *right)
{
	*left = gain_for(-volume + (pan > 0 ? pan : 0));
	*right = gain_for(-volume + (pan < 0 ? -pan : 0));
}

static void voice_update_gains(struct voice *v)
{
	gains_for(v->volume - v->fade, v->pan, &v->gain_l, &v->gain_r);
	v->ramp.left = 0;
}

static void voice_update_step(const tabby_sfx *s, struct voice *v)
{
	uint64_t hz = v->frequency ? v->frequency : s->sounds[v->sound].rate;

	v->step = ((hz << FRAC_BITS) + s->opt.rate / 2) / s->opt.rate;
}

/* the bank a slot and generation name, or NULL */
static struct bank *bank_get(const tabby_sfx *s, tabby_asset_id id)
{
	uint32_t slot = (id & 0xffff) - 1;

	if (!s || !(id & 0xffff) || slot >= s->opt.max_banks)
		return NULL;
	if (!s->banks[slot].used || s->banks[slot].generation != (id >> 16))
		return NULL;
	return &s->banks[slot];
}

static void active_add(tabby_sfx *s, struct voice *v)
{
	struct bank *b = bank_get(s, s->sounds[v->sound].bank);

	v->active_index = s->num_active;
	s->active[s->num_active++] = (uint32_t)(v - s->voices);
	if (b)
		b->playing++;
}

/* Takes the voice off the playing list. A bank left with no voice once
 * it's released is idle; the caller checks with bank_check_idle(), after
 * posting the voice's own event. */
static void active_remove(tabby_sfx *s, struct voice *v)
{
	uint32_t last = s->active[--s->num_active];
	struct bank *b = bank_get(s, s->sounds[v->sound].bank);

	s->active[v->active_index] = last;
	s->voices[last].active_index = v->active_index;
	if (b)
		b->playing--;
}

/* A released bank with no voice playing is idle: its slot is freed and the
 * event posted. Nothing reads its memory from here on. */
static void bank_check_idle(tabby_sfx *s, tabby_asset_id id)
{
	struct bank *b = bank_get(s, id);

	if (!b || b->refs || b->playing)
		return;
	if (s->events)
		(void)tabby_event_post(s->events, TABBY_EVENT_BANK_IDLE, id, id, 0, b->bytes);
	if (b->fading)
		s->num_fading--;
	b->fading = 0;
	b->used = 0;
	b->generation++;
	s->free_banks[s->num_free_banks++] = (uint32_t)(b - s->banks);
}

/* A voice the pool ended: off the playing list, its event, its bank */
static void voice_ended(tabby_sfx *s, struct voice *v, uint32_t reason)
{
	const tabby_asset_id bank = s->sounds[v->sound].bank;

	v->playing = 0;
	active_remove(s, v);
	if (s->events)
		(void)tabby_event_post(s->events, TABBY_EVENT_VOICE_ENDED,
			make_id((uint32_t)(v - s->voices), v->generation), bank, reason, 0);
	if (bank)
		bank_check_idle(s, bank);
}

static void sound_release(tabby_sfx *s, uint32_t slot)
{
	struct sound *snd = &s->sounds[slot];

	pool_free(&s->a, snd->copy, 1, sound_bytes(snd));
	snd->copy = NULL;
	snd->data = NULL;
	snd->used = 0;
	s->free_sounds[s->num_free_sounds++] = slot;
}

/* ------------------------------------------------------------------------ */
/* the pool */

void tabby_sfx_options_default(struct tabby_sfx_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->rate = 44100;
	opt->max_sounds = 256;
	opt->max_voices = 64;
	opt->behaviour = TABBY_SFX_DSOUND;
	opt->interpolation = TABBY_SFX_INTERP_LINEAR;
}

int tabby_sfx_create(tabby_sfx **out, const struct tabby_sfx_options *opt)
{
	struct tabby_sfx_options o;
	struct tabby_sfx_allocator a;
	tabby_sfx *s;
	uint32_t i;

	if (!out)
		return TABBY_SFX_ERR_ARGUMENT;
	*out = NULL;

	tabby_sfx_options_default(&o);
	if (opt) {
		size_t n = TABBY_MIN(opt->size, sizeof(o));

		if (opt->size < sizeof(o.size))
			return TABBY_SFX_ERR_ARGUMENT;
		memcpy((char *)&o + sizeof(o.size), (const char *)opt + sizeof(opt->size), n - sizeof(opt->size));
	}
	if (o.rate < TABBY_SFX_RATE_MIN || o.rate > TABBY_SFX_RATE_MAX
		|| o.max_banks > TABBY_SFX_MAX_SLOTS
		|| o.max_sounds < 1 || o.max_sounds > TABBY_SFX_MAX_SLOTS
		|| o.max_voices < 1 || o.max_voices > TABBY_SFX_MAX_SLOTS
		|| o.behaviour != TABBY_SFX_DSOUND
		|| (o.interpolation != TABBY_SFX_INTERP_NEAREST && o.interpolation != TABBY_SFX_INTERP_LINEAR)
		|| (o.allocator && (!o.allocator->alloc || !o.allocator->free)))
		return TABBY_SFX_ERR_ARGUMENT;
	a = o.allocator ? *o.allocator : *tabby_sfx_libc_allocator_();
	o.allocator = NULL;

	s = pool_calloc(&a, 1, sizeof(*s));
	if (!s)
		return TABBY_SFX_ERR_NOMEM;
	s->opt = o;
	s->a = a;
	s->sounds = pool_calloc(&a, o.max_sounds, sizeof(*s->sounds));
	s->voices = pool_calloc(&a, o.max_voices, sizeof(*s->voices));
	s->free_sounds = pool_calloc(&a, o.max_sounds, sizeof(*s->free_sounds));
	s->free_voices = pool_calloc(&a, o.max_voices, sizeof(*s->free_voices));
	s->active = pool_calloc(&a, o.max_voices, sizeof(*s->active));
	if (!s->sounds || !s->voices || !s->free_sounds || !s->free_voices || !s->active) {
		tabby_sfx_destroy(s);
		return TABBY_SFX_ERR_NOMEM;
	}
	if (o.max_banks) {
		s->banks = pool_calloc(&a, o.max_banks, sizeof(*s->banks));
		s->free_banks = pool_calloc(&a, o.max_banks, sizeof(*s->free_banks));
		if (!s->banks || !s->free_banks) {
			tabby_sfx_destroy(s);
			return TABBY_SFX_ERR_NOMEM;
		}
		for (i = 0; i < o.max_banks; i++)
			s->free_banks[i] = o.max_banks - 1 - i;
		s->num_free_banks = o.max_banks;
	}

	/* stacks, so slot 0 comes out first */
	for (i = 0; i < o.max_sounds; i++)
		s->free_sounds[i] = o.max_sounds - 1 - i;
	s->num_free_sounds = o.max_sounds;
	for (i = 0; i < o.max_voices; i++)
		s->free_voices[i] = o.max_voices - 1 - i;
	s->num_free_voices = o.max_voices;

	*out = s;
	return TABBY_SFX_OK;
}

void tabby_sfx_destroy(tabby_sfx *s)
{
	struct tabby_sfx_allocator a;
	uint32_t i;

	if (!s)
		return;
	a = s->a;
	if (s->sounds)
		for (i = 0; i < s->opt.max_sounds; i++)
			pool_free(&a, s->sounds[i].copy, 1, sound_bytes(&s->sounds[i]));
	pool_free(&a, s->sounds, s->opt.max_sounds, sizeof(*s->sounds));
	pool_free(&a, s->voices, s->opt.max_voices, sizeof(*s->voices));
	pool_free(&a, s->free_sounds, s->opt.max_sounds, sizeof(*s->free_sounds));
	pool_free(&a, s->free_voices, s->opt.max_voices, sizeof(*s->free_voices));
	pool_free(&a, s->active, s->opt.max_voices, sizeof(*s->active));
	pool_free(&a, s->banks, s->opt.max_banks, sizeof(*s->banks));
	pool_free(&a, s->free_banks, s->opt.max_banks, sizeof(*s->free_banks));
	pool_free(&a, s, 1, sizeof(*s));
}

const char *tabby_sfx_error_string(int error)
{
	switch (error) {
	case TABBY_SFX_OK: return "no error";
	case TABBY_SFX_ERR_ARGUMENT: return "invalid argument";
	case TABBY_SFX_ERR_NOMEM: return "out of memory";
	case TABBY_SFX_ERR_ID: return "no such sound or voice";
	case TABBY_SFX_ERR_FULL: return "no free sound or voice slot";
	default: return "unknown error";
	}
}

uint32_t tabby_sfx_rate(const tabby_sfx *s)
{
	return s ? s->opt.rate : 0;
}

int tabby_sfx_set_rate(tabby_sfx *s, uint32_t rate)
{
	uint32_t i;

	if (!s || rate < TABBY_SFX_RATE_MIN || rate > TABBY_SFX_RATE_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	if (rate == s->opt.rate)
		return TABBY_SFX_OK;
	s->opt.rate = rate;
	for (i = 0; i < s->opt.max_voices; i++)
		if (s->voices[i].used)
			voice_update_step(s, &s->voices[i]);
	return TABBY_SFX_OK;
}

uint32_t tabby_sfx_voices_playing(const tabby_sfx *s)
{
	return s ? s->num_active : 0;
}

/* ------------------------------------------------------------------------ */
/* sounds */

static int sound_make(tabby_sfx *s, const void *pcm, uint32_t frames, int bits,
	int channels, uint32_t rate, int copy, tabby_asset_id bank, tabby_sfx_sound_id *out);

int tabby_sfx_sound_from_pcm(tabby_sfx *s, const void *pcm, uint32_t frames, int bits,
	int channels, uint32_t rate, int copy, tabby_sfx_sound_id *out)
{
	return sound_make(s, pcm, frames, bits, channels, rate, copy, 0, out);
}

static int sound_make(tabby_sfx *s, const void *pcm, uint32_t frames, int bits,
	int channels, uint32_t rate, int copy, tabby_asset_id bank, tabby_sfx_sound_id *out)
{
	struct sound *snd;
	uint32_t slot;
	size_t bytes;

	if (out)
		*out = TABBY_SFX_ID_NONE;
	if (!s || !pcm || !out || frames < 1 || frames > TABBY_SFX_MAX_FRAMES
		|| (bits != 8 && bits != 16) || (channels != 1 && channels != 2)
		|| rate < TABBY_SFX_FREQUENCY_MIN || rate > TABBY_SFX_FREQUENCY_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	if (!copy && bits == 16 && ((uintptr_t)pcm & 1))
		return TABBY_SFX_ERR_ARGUMENT;

	bytes = (size_t)channels * (size_t)(bits / 8);
	if (frames > SIZE_MAX / bytes)
		return TABBY_SFX_ERR_NOMEM;
	bytes *= frames;

	if (!s->num_free_sounds)
		return TABBY_SFX_ERR_FULL;
	slot = s->free_sounds[s->num_free_sounds - 1];
	snd = &s->sounds[slot];

	snd->copy = NULL;
	if (copy) {
		snd->copy = s->a.alloc(s->a.user, bytes);
		if (!snd->copy)
			return TABBY_SFX_ERR_NOMEM;
		memcpy(snd->copy, pcm, bytes);
	}
	s->num_free_sounds--;

	snd->data = copy ? snd->copy : pcm;
	snd->frames = frames;
	snd->rate = rate;
	snd->loop_start = 0;
	snd->loop_end = frames;
	snd->bits = (uint8_t)bits;
	snd->channels = (uint8_t)channels;
	snd->used = 1;
	snd->held = 1;
	snd->voices = 0;
	snd->bank = bank;
	*out = make_id(slot, snd->generation);
	return TABBY_SFX_OK;
}

int tabby_sfx_sound_set_loop(tabby_sfx *s, tabby_sfx_sound_id sound, uint32_t start, uint32_t end)
{
	const int32_t slot = sound_slot(s, sound);

	if (slot < 0)
		return s ? TABBY_SFX_ERR_ID : TABBY_SFX_ERR_ARGUMENT;
	if (start >= end || end > s->sounds[slot].frames)
		return TABBY_SFX_ERR_ARGUMENT;
	s->sounds[slot].loop_start = start;
	s->sounds[slot].loop_end = end;
	return TABBY_SFX_OK;
}

int tabby_sfx_sound_free(tabby_sfx *s, tabby_sfx_sound_id sound)
{
	int32_t slot = sound_slot(s, sound);
	struct sound *snd;

	if (slot < 0)
		return s ? TABBY_SFX_ERR_ID : TABBY_SFX_ERR_ARGUMENT;
	snd = &s->sounds[slot];
	if (snd->bank)
		return TABBY_SFX_ERR_ARGUMENT; /* it goes with its bank */
	snd->held = 0;
	snd->generation++;
	if (!snd->voices)
		sound_release(s, (uint32_t)slot);
	return TABBY_SFX_OK;
}

/* ------------------------------------------------------------------------ */
/* voices */

int tabby_sfx_voice_create(tabby_sfx *s, tabby_sfx_sound_id sound, tabby_sfx_voice_id *out)
{
	int32_t snd = sound_slot(s, sound);
	struct voice *v;
	uint32_t slot;

	if (out)
		*out = TABBY_SFX_ID_NONE;
	if (!s || !out)
		return TABBY_SFX_ERR_ARGUMENT;
	if (snd < 0)
		return TABBY_SFX_ERR_ID;
	if (!s->num_free_voices)
		return TABBY_SFX_ERR_FULL;

	slot = s->free_voices[--s->num_free_voices];
	v = &s->voices[slot];
	v->sound = (uint32_t)snd;
	v->pos = 0;
	v->volume = TABBY_SFX_VOLUME_MAX;
	v->pan = TABBY_SFX_PAN_CENTER;
	v->fade = 0;
	v->frequency = TABBY_SFX_FREQUENCY_ORIGINAL;
	v->used = 1;
	v->playing = 0;
	v->loop = 0;
	voice_update_gains(v);
	voice_update_step(s, v);
	s->sounds[snd].voices++;
	*out = make_id(slot, v->generation);
	return TABBY_SFX_OK;
}

/* the error for an ID that doesn't name a voice */
#define VOICE_OR_FAIL(v, s, id) \
	do { \
		if (!s) \
			return TABBY_SFX_ERR_ARGUMENT; \
		v = voice_get(s, id); \
		if (!v) \
			return TABBY_SFX_ERR_ID; \
	} while (0)

int tabby_sfx_voice_free(tabby_sfx *s, tabby_sfx_voice_id voice)
{
	struct voice *v;
	struct sound *snd;

	VOICE_OR_FAIL(v, s, voice);
	snd = &s->sounds[v->sound];
	if (v->playing) {
		active_remove(s, v);
		if (snd->bank)
			bank_check_idle(s, snd->bank);
	}
	v->playing = 0;
	v->used = 0;
	v->generation++;
	s->free_voices[s->num_free_voices++] = (uint32_t)(v - s->voices);

	if (!--snd->voices && !snd->held)
		sound_release(s, v->sound);
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_set_volume(tabby_sfx *s, tabby_sfx_voice_id voice, int32_t volume)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (volume < TABBY_SFX_VOLUME_MIN || volume > TABBY_SFX_VOLUME_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	v->volume = volume;
	voice_update_gains(v);
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_set_pan(tabby_sfx *s, tabby_sfx_voice_id voice, int32_t pan)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (pan < TABBY_SFX_PAN_LEFT || pan > TABBY_SFX_PAN_RIGHT)
		return TABBY_SFX_ERR_ARGUMENT;
	v->pan = pan;
	voice_update_gains(v);
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_set_gains(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t left, uint32_t right)
{
	return tabby_sfx_voice_ramp_gains(s, voice, left, right, 0);
}

int tabby_sfx_voice_ramp_gains(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t left, uint32_t right, uint32_t frames)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (left > TABBY_SFX_GAIN_ONE || right > TABBY_SFX_GAIN_ONE || s->sounds[v->sound].bank)
		return TABBY_SFX_ERR_ARGUMENT;
	tabby_gain_ramp_begin(&v->ramp, v->gain_l, v->gain_r, left, right, frames);
	if (!frames) {
		v->gain_l = left;
		v->gain_r = right;
	}
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_set_frequency(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t frequency)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (frequency != TABBY_SFX_FREQUENCY_ORIGINAL
		&& (frequency < TABBY_SFX_FREQUENCY_MIN || frequency > TABBY_SFX_FREQUENCY_MAX))
		return TABBY_SFX_ERR_ARGUMENT;
	v->frequency = frequency;
	voice_update_step(s, v);
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_set_position(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t frame)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (frame >= s->sounds[v->sound].frames)
		return TABBY_SFX_ERR_ARGUMENT;
	v->pos = (uint64_t)frame << FRAC_BITS;
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_play(tabby_sfx *s, tabby_sfx_voice_id voice, int loop)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	{
		const tabby_asset_id bank = s->sounds[v->sound].bank;

		/* no voice starts from a released bank */
		if (bank && (!bank_get(s, bank) || !bank_get(s, bank)->refs))
			return TABBY_SFX_ERR_ID;
	}
	v->loop = loop ? 1 : 0;
	if (v->playing)
		return TABBY_SFX_OK;
	/* the end of the sound is frame 0 of the buffer going round again */
	if ((v->pos >> FRAC_BITS) >= s->sounds[v->sound].frames)
		v->pos = 0;
	v->playing = 1;
	active_add(s, v);
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_stop(tabby_sfx *s, tabby_sfx_voice_id voice)
{
	struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (v->playing) {
		active_remove(s, v);
		v->playing = 0;
		if (s->sounds[v->sound].bank)
			bank_check_idle(s, s->sounds[v->sound].bank);
	}
	v->playing = 0;
	return TABBY_SFX_OK;
}

int tabby_sfx_voice_status(const tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t *frame)
{
	const struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	if (frame)
		*frame = (uint32_t)(v->pos >> FRAC_BITS);
	if (!v->playing)
		return 0;
	return TABBY_SFX_STATUS_PLAYING | (v->loop ? TABBY_SFX_STATUS_LOOPING : 0);
}

int tabby_sfx_voice_fixed_position(const tabby_sfx *s, tabby_sfx_voice_id voice, uint64_t *pos, uint64_t *step)
{
	const struct voice *v;

	VOICE_OR_FAIL(v, s, voice);
	*pos = v->pos;
	*step = v->step;
	return TABBY_SFX_OK;
}

/* ------------------------------------------------------------------------ */
/* mixing */

static inline TABBY_ALWAYS_INLINE
int32_t pcm_get(const void *data, int bits, uint32_t index)
{
	if (bits == 16)
		return ((const int16_t *)data)[index];
	return ((int32_t)((const uint8_t *)data)[index] - 128) * 256;
}

static inline TABBY_ALWAYS_INLINE
int32_t scale_round(int64_t x, uint32_t gain)
{
	return (int32_t)tabby_floor_shr64(x * (int64_t)gain + (INT64_C(1) << (OUT_SHIFT - 1)), OUT_SHIFT);
}

static inline TABBY_ALWAYS_INLINE
void acc_add(int32_t *acc, int32_t value)
{
	/* unsigned, so a sum that overflows wraps instead of being undefined */
	*acc = (int32_t)((uint32_t)*acc + (uint32_t)value);
}

/* Mixes up to frames frames of a playing voice. Returns 1 if it ran out,
 * which leaves its position at the end of the sound. */
static inline TABBY_ALWAYS_INLINE
int mix_voice_generic(struct voice *v, const struct sound *snd, int32_t *acc, uint32_t frames,
	const int bits, const int channels, const int linear, const int ramp)
{
	const void *data = snd->data;
	const int loop = v->loop;
	const uint32_t first = loop ? snd->loop_start : 0;
	const uint32_t len = loop ? snd->loop_end : snd->frames;
	const uint64_t end = (uint64_t)len << FRAC_BITS;
	const uint64_t span = end - ((uint64_t)first << FRAC_BITS);
	const uint64_t step = v->step;
	const uint32_t gl = v->gain_l, gr = v->gain_r;
	uint64_t pos = v->pos;
	uint32_t n;

	for (n = 0; n < frames; n++) {
		uint32_t i0 = (uint32_t)(pos >> FRAC_BITS);
		uint32_t i1 = i0 + 1;
		int64_t xl, xr;

		if (i1 >= len)
			i1 = loop ? first : i0;

		if (linear) {
			int64_t f = (int64_t)((uint32_t)pos >> (FRAC_BITS - INTERP_BITS));
			int32_t a = pcm_get(data, bits, i0 * channels);
			int32_t b = pcm_get(data, bits, i1 * channels);

			xl = (int64_t)a * (1 << INTERP_BITS) + (int64_t)(b - a) * f;
			if (channels == 2) {
				a = pcm_get(data, bits, i0 * 2 + 1);
				b = pcm_get(data, bits, i1 * 2 + 1);
				xr = (int64_t)a * (1 << INTERP_BITS) + (int64_t)(b - a) * f;
			} else {
				xr = xl;
			}
		} else {
			xl = (int64_t)pcm_get(data, bits, i0 * channels) * (1 << INTERP_BITS);
			xr = (channels == 2) ? (int64_t)pcm_get(data, bits, i0 * 2 + 1) * (1 << INTERP_BITS) : xl;
		}

		if (ramp)
			tabby_gain_ramp_next(&v->ramp, &v->gain_l, &v->gain_r);
		acc_add(&acc[2 * n], scale_round(xl, ramp ? v->gain_l : gl));
		acc_add(&acc[2 * n + 1], scale_round(xr, ramp ? v->gain_r : gr));

		pos += step;
		if (pos >= end) {
			if (!loop) {
				v->pos = end;
				return 1;
			}
			/* back into the loop, without a 64-bit division on
			 * 32-bit targets; it goes round more than once only
			 * when a step is longer than the loop */
			do
				pos -= span;
			while (pos >= end);
		}
	}
	v->pos = pos;
	return 0;
}

/* A voice with both gains at zero adds nothing, so it only has to move. The
 * position after k steps is pos + k * step, wrapped into the loop for a
 * looping voice, the same as stepping one frame at a time. */
static int advance_silent(struct voice *v, const struct sound *snd, uint32_t frames)
{
	const uint64_t end = (uint64_t)(v->loop ? snd->loop_end : snd->frames) << FRAC_BITS;
	uint64_t start, pos = v->pos;

	if (!v->loop) {
		/* the steps it takes to reach the end */
		uint64_t k = (end - pos + v->step - 1) / v->step;

		if (k <= frames) {
			v->pos = end;
			return 1;
		}
		v->pos = pos + v->step * frames;
		return 0;
	}

	/* step < 2^38 and chunks of 2^24 frames keep the sum in range */
	start = (uint64_t)snd->loop_start << FRAC_BITS;
	while (frames) {
		uint32_t chunk = TABBY_MIN(frames, UINT32_C(1) << 24);

		pos += v->step * chunk;
		if (pos >= end)
			pos = start + (pos - start) % (end - start);
		frames -= chunk;
	}
	v->pos = pos;
	return 0;
}

/* Puts back a looping voice that's past its loop: it was moved there, or
 * began to loop there */
static inline void voice_into_loop(struct voice *v, const struct sound *snd)
{
	if (v->loop && (v->pos >> FRAC_BITS) >= snd->loop_end) {
		const uint64_t start = (uint64_t)snd->loop_start << FRAC_BITS;

		v->pos = start + (v->pos - start) % (((uint64_t)snd->loop_end << FRAC_BITS) - start);
	}
}

/* returns 1 if the voice ran out */
static int mix_voice(const tabby_sfx *s, struct voice *v, int32_t *acc, uint32_t frames)
{
	const struct sound *snd = &s->sounds[v->sound];
	int linear = (s->opt.interpolation == TABBY_SFX_INTERP_LINEAR);

	voice_into_loop(v, snd);
	if (!v->gain_l && !v->gain_r)
		return advance_silent(v, snd, frames);

#define MIX_CASE(BITS, CHANNELS) \
	case (BITS) * 4 + (CHANNELS): \
		return linear \
			? mix_voice_generic(v, snd, acc, frames, BITS, CHANNELS, 1, 0) \
			: mix_voice_generic(v, snd, acc, frames, BITS, CHANNELS, 0, 0);

	switch (snd->bits * 4 + snd->channels) {
	MIX_CASE(8, 1)
	MIX_CASE(8, 2)
	MIX_CASE(16, 1)
	MIX_CASE(16, 2)
	default:
		return 0;
	}

#undef MIX_CASE
}

/* mix_voice() for a voice whose gains are moving. Only a few do at a time, so
 * the format isn't worked into the loop. */
static int mix_voice_ramp(const tabby_sfx *s, struct voice *v, int32_t *acc, uint32_t frames)
{
	const struct sound *snd = &s->sounds[v->sound];
	const uint32_t n = TABBY_MIN(frames, v->ramp.left);

	voice_into_loop(v, snd);
	if (mix_voice_generic(v, snd, acc, n, snd->bits, snd->channels, s->opt.interpolation == TABBY_SFX_INTERP_LINEAR, 1))
		return 1;
	return frames > n ? mix_voice(s, v, acc + (size_t)n * 2, frames - n) : 0;
}

/* Every playing voice, `frames` frames */
static void mix_active(tabby_sfx *s, int32_t *acc, uint32_t frames)
{
	uint32_t i;

	/* backwards, so a voice that stops can take the last one's place in
	 * the list after the last one has been mixed */
	for (i = s->num_active; i-- > 0; ) {
		struct voice *v = &s->voices[s->active[i]];

		if (v->ramp.left ? mix_voice_ramp(s, v, acc, frames) : mix_voice(s, v, acc, frames))
			voice_ended(s, v, TABBY_VOICE_END_FINISHED);
	}
}

/* Bank fades, in fixed steps of BANK_FADE_STEP frames from the fade's
 * start, so the result doesn't depend on how the mix is split. The level
 * falls in a straight line from 1 to 0, and the attenuation for it is the
 * smallest whose gain in the table is at or below the level (2^30 times
 * level / 10000, rounded down), found by binary search: the pool's own
 * gain path, with no floating point. */
#define BANK_FADE_STEP 64u
#define FADE_LEVEL_MAX 10000u

static int32_t fade_attenuation(uint32_t level)
{
	uint32_t lo = 0, hi = TABBY_SFX_GAIN_ENTRIES;
	const uint32_t target = (uint32_t)(((uint64_t)level << 30) / FADE_LEVEL_MAX);

	if (level >= FADE_LEVEL_MAX)
		return 0;
	/* the first entry at or below the target; past the table is silence */
	while (lo < hi) {
		const uint32_t mid = lo + (hi - lo) / 2;

		if (tabby_sfx_gain_table[mid] <= target)
			hi = mid;
		else
			lo = mid + 1;
	}
	return (int32_t)lo;
}

/* Sets every playing voice of bank b to its fade's level for this step */
static void bank_fade_apply(tabby_sfx *s, struct bank *b)
{
	const tabby_asset_id id = make_id((uint32_t)(b - s->banks), b->generation);
	const uint32_t t = b->fade_t - b->fade_t % BANK_FADE_STEP;
	const uint32_t level = (uint32_t)((uint64_t)FADE_LEVEL_MAX * (b->fade_len - t) / b->fade_len);
	const int32_t att = fade_attenuation(level);
	uint32_t i;

	for (i = 0; i < s->num_active; i++) {
		struct voice *v = &s->voices[s->active[i]];

		if (s->sounds[v->sound].bank == id && v->fade != att) {
			v->fade = att;
			voice_update_gains(v);
		}
	}
}

/* Stops every playing voice of a bank, as its release does */
static void bank_stop_voices(tabby_sfx *s, tabby_asset_id id)
{
	uint32_t i;

	for (i = s->num_active; i-- > 0; ) {
		struct voice *v = &s->voices[s->active[i]];

		if (s->sounds[v->sound].bank == id)
			voice_ended(s, v, TABBY_VOICE_END_RELEASED);
	}
}

int tabby_sfx_mix_s32(tabby_sfx *s, int32_t *acc, uint32_t frames)
{
	if (!s || (!acc && frames))
		return TABBY_SFX_ERR_ARGUMENT;
	if (!frames)
		return TABBY_SFX_OK;
	if (!s->num_fading) {
		mix_active(s, acc, frames);
		return TABBY_SFX_OK;
	}

	/* in pieces that end where a fading bank's level changes */
	while (frames) {
		uint32_t n = frames, k;

		for (k = 0; k < s->opt.max_banks; k++) {
			struct bank *b = &s->banks[k];
			uint32_t left;

			if (!b->used || !b->fading)
				continue;
			left = BANK_FADE_STEP - b->fade_t % BANK_FADE_STEP;
			if (left > b->fade_len - b->fade_t)
				left = b->fade_len - b->fade_t;
			if (n > left)
				n = left;
			bank_fade_apply(s, b);
		}
		mix_active(s, acc, n);
		for (k = 0; k < s->opt.max_banks; k++) {
			struct bank *b = &s->banks[k];

			if (!b->used || !b->fading)
				continue;
			b->fade_t += n;
			if (b->fade_t >= b->fade_len)
				bank_stop_voices(s, make_id(k, b->generation));
		}
		acc += (size_t)n * 2;
		frames -= n;
	}
	return TABBY_SFX_OK;
}

/* ------------------------------------------------------------------------ */
/* banks and events (tabby/asset.h) */

int tabby_sfx_set_event_ring(tabby_sfx *s, tabby_event_ring *ring)
{
	if (!s)
		return TABBY_SFX_ERR_ARGUMENT;
	s->events = ring;
	return TABBY_SFX_OK;
}

int tabby_sfx_bank_create(tabby_sfx *s, tabby_asset_id *out)
{
	struct bank *b;
	uint32_t slot;

	if (out)
		*out = TABBY_ASSET_NONE;
	if (!s || !out)
		return TABBY_SFX_ERR_ARGUMENT;
	if (!s->num_free_banks)
		return s->opt.max_banks ? TABBY_SFX_ERR_FULL : TABBY_SFX_ERR_ARGUMENT;
	slot = s->free_banks[--s->num_free_banks];
	b = &s->banks[slot];
	b->used = 1;
	b->refs = 1;
	b->playing = 0;
	b->bytes = 0;
	b->fading = 0;
	*out = make_id(slot, b->generation);
	return TABBY_SFX_OK;
}

int tabby_sfx_bank_add_sound(tabby_sfx *s, tabby_asset_id bank, const void *pcm, uint32_t frames,
	int bits, int channels, uint32_t rate, tabby_sfx_sound_id *out)
{
	struct bank *b = bank_get(s, bank);
	int e;

	if (out)
		*out = TABBY_SFX_ID_NONE;
	if (!s)
		return TABBY_SFX_ERR_ARGUMENT;
	if (!b || !b->refs)
		return TABBY_SFX_ERR_ID;
	e = sound_make(s, pcm, frames, bits, channels, rate, 0, bank, out);
	if (e == TABBY_SFX_OK)
		b->bytes += sound_bytes(&s->sounds[(*out & 0xffff) - 1]);
	return e;
}

int tabby_asset_retain(tabby_sfx *s, tabby_asset_id bank)
{
	struct bank *b = bank_get(s, bank);

	if (!s)
		return TABBY_SFX_ERR_ARGUMENT;
	if (!b || !b->refs)
		return TABBY_SFX_ERR_ID;
	if (b->refs == UINT32_MAX)
		return TABBY_SFX_ERR_FULL;
	b->refs++;
	return TABBY_SFX_OK;
}

int tabby_asset_release(tabby_sfx *s, tabby_asset_id bank, int policy, uint32_t fade_frames)
{
	struct bank *b = bank_get(s, bank);
	uint32_t i;

	if (!s || policy < TABBY_RELEASE_LET_FINISH || policy > TABBY_RELEASE_STOP)
		return TABBY_SFX_ERR_ARGUMENT;
	if (!b || !b->refs)
		return TABBY_SFX_ERR_ID;
	if (--b->refs)
		return TABBY_SFX_OK;

	/* the sounds' IDs stop working; their slots go as their voices do */
	for (i = 0; i < s->opt.max_sounds; i++) {
		struct sound *snd = &s->sounds[i];

		if (!snd->used || snd->bank != bank || !snd->held)
			continue;
		snd->held = 0;
		snd->generation++;
		if (!snd->voices)
			sound_release(s, i);
	}

	if (policy == TABBY_RELEASE_FADE && fade_frames && b->playing) {
		b->fading = 1;
		b->fade_len = fade_frames;
		b->fade_t = 0;
		s->num_fading++;
	} else if (policy == TABBY_RELEASE_LET_FINISH) {
		for (i = 0; i < s->num_active; i++) {
			struct voice *v = &s->voices[s->active[i]];

			if (s->sounds[v->sound].bank == bank)
				v->loop = 0;
		}
	} else {
		bank_stop_voices(s, bank);
	}
	bank_check_idle(s, bank);
	return TABBY_SFX_OK;
}

int tabby_asset_idle(const tabby_sfx *s, tabby_asset_id bank)
{
	uint32_t slot = (bank & 0xffff) - 1;

	if (!s || !(bank & 0xffff) || slot >= s->opt.max_banks)
		return TABBY_SFX_ERR_ARGUMENT;
	/* an idle bank's slot has moved on to the next generation */
	if (!s->banks[slot].used || s->banks[slot].generation != (bank >> 16))
		return 1;
	return 0;
}

int tabby_sfx_mix_stream_s16(tabby_sfx *s, int32_t *acc, const int16_t *src, uint32_t frames,
	int channels, int32_t volume, int32_t pan)
{
	uint32_t gl, gr, n;

	if (!s || ((!acc || !src) && frames) || (channels != 1 && channels != 2)
		|| volume < TABBY_SFX_VOLUME_MIN || volume > TABBY_SFX_VOLUME_MAX
		|| pan < TABBY_SFX_PAN_LEFT || pan > TABBY_SFX_PAN_RIGHT)
		return TABBY_SFX_ERR_ARGUMENT;

	gains_for(volume, pan, &gl, &gr);
	if (!gl && !gr)
		return TABBY_SFX_OK;
	for (n = 0; n < frames; n++) {
		int64_t xl = (int64_t)src[n * channels] * (1 << INTERP_BITS);
		int64_t xr = (channels == 2) ? (int64_t)src[n * 2 + 1] * (1 << INTERP_BITS) : xl;

		acc_add(&acc[2 * n], scale_round(xl, gl));
		acc_add(&acc[2 * n + 1], scale_round(xr, gr));
	}
	return TABBY_SFX_OK;
}
