/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The host-pulled effects pool (include/tabby/sfx.h, docs/sfx-api.md).
 *
 * Per voice and output frame, with p the 32.32 position, i = p >> 32, and
 * f the top 16 bits of p's fraction:
 *
 *   a = frame i, b = frame i + 1, or frame 0 past the end of a looping
 *       voice's sound, or frame i again past the end of one that isn't
 *       looping (both as 16-bit values; 8-bit u becomes (u - 128) * 256)
 *   x = a * 65536 + (b - a) * f    (linear; a * 65536 for nearest)
 *   out = floor((x * g + 2^45) / 2^46) for each side's 2.30 gain g
 *   p += step, where step = round(frequency * 2^32 / rate)
 *
 * Everything is integer, so the result is the same on every platform. */

#include <stdint.h>
#include <string.h>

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
	uint8_t bits;
	uint8_t channels;
	uint8_t used;        /* the slot holds a sound */
	uint8_t held;        /* the host hasn't freed it */
	uint16_t generation;
	uint32_t voices;     /* voices made from it and not freed yet */
};

struct voice {
	uint32_t sound;      /* slot */
	uint64_t pos;        /* 32.32 frames */
	uint64_t step;
	uint32_t gain_l, gain_r;
	int32_t volume, pan;
	uint32_t frequency;  /* as set, 0 for the sound's own */
	uint32_t active_index;
	uint16_t generation;
	uint8_t used;
	uint8_t playing;
	uint8_t loop;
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
	gains_for(v->volume, v->pan, &v->gain_l, &v->gain_r);
}

static void voice_update_step(const tabby_sfx *s, struct voice *v)
{
	uint64_t hz = v->frequency ? v->frequency : s->sounds[v->sound].rate;

	v->step = ((hz << FRAC_BITS) + s->opt.rate / 2) / s->opt.rate;
}

static void active_add(tabby_sfx *s, struct voice *v)
{
	v->active_index = s->num_active;
	s->active[s->num_active++] = (uint32_t)(v - s->voices);
}

static void active_remove(tabby_sfx *s, struct voice *v)
{
	uint32_t last = s->active[--s->num_active];

	s->active[v->active_index] = last;
	s->voices[last].active_index = v->active_index;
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
	if (o.rate < 4000 || o.rate > 192000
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

uint32_t tabby_sfx_voices_playing(const tabby_sfx *s)
{
	return s ? s->num_active : 0;
}

/* ------------------------------------------------------------------------ */
/* sounds */

int tabby_sfx_sound_from_pcm(tabby_sfx *s, const void *pcm, uint32_t frames, int bits,
	int channels, uint32_t rate, int copy, tabby_sfx_sound_id *out)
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
	snd->bits = (uint8_t)bits;
	snd->channels = (uint8_t)channels;
	snd->used = 1;
	snd->held = 1;
	snd->voices = 0;
	*out = make_id(slot, snd->generation);
	return TABBY_SFX_OK;
}

int tabby_sfx_sound_free(tabby_sfx *s, tabby_sfx_sound_id sound)
{
	int32_t slot = sound_slot(s, sound);
	struct sound *snd;

	if (slot < 0)
		return s ? TABBY_SFX_ERR_ID : TABBY_SFX_ERR_ARGUMENT;
	snd = &s->sounds[slot];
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
	if (v->playing)
		active_remove(s, v);
	v->playing = 0;
	v->used = 0;
	v->generation++;
	s->free_voices[s->num_free_voices++] = (uint32_t)(v - s->voices);

	snd = &s->sounds[v->sound];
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
	if (v->playing)
		active_remove(s, v);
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
	const int bits, const int channels, const int linear)
{
	const void *data = snd->data;
	const uint32_t len = snd->frames;
	const uint64_t end = (uint64_t)len << FRAC_BITS;
	const uint64_t step = v->step;
	const uint32_t gl = v->gain_l, gr = v->gain_r;
	const int loop = v->loop;
	uint64_t pos = v->pos;
	uint32_t n;

	for (n = 0; n < frames; n++) {
		uint32_t i0 = (uint32_t)(pos >> FRAC_BITS);
		uint32_t i1 = i0 + 1;
		int64_t xl, xr;

		if (i1 >= len)
			i1 = loop ? 0 : i0;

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

		acc_add(&acc[2 * n], scale_round(xl, gl));
		acc_add(&acc[2 * n + 1], scale_round(xr, gr));

		pos += step;
		if (pos >= end) {
			if (!loop) {
				v->pos = end;
				return 1;
			}
			/* pos % end, without a 64-bit division on 32-bit targets;
			 * it goes round more than once only when a step is longer
			 * than the sound */
			do
				pos -= end;
			while (pos >= end);
		}
	}
	v->pos = pos;
	return 0;
}

/* A voice with both gains at zero adds nothing, so it only has to move. The
 * position after k steps is (pos + k * step) mod end for a looping voice,
 * the same as stepping one frame at a time. */
static int advance_silent(struct voice *v, const struct sound *snd, uint32_t frames)
{
	const uint64_t end = (uint64_t)snd->frames << FRAC_BITS;
	uint64_t pos = v->pos;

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

	/* step < 2^38 and chunks of 2^24 frames keep the product in range */
	while (frames) {
		uint32_t chunk = TABBY_MIN(frames, UINT32_C(1) << 24);

		pos = (pos + (v->step % end) * chunk) % end;
		frames -= chunk;
	}
	v->pos = pos;
	return 0;
}

/* returns 1 if the voice ran out */
static int mix_voice(const tabby_sfx *s, struct voice *v, int32_t *acc, uint32_t frames)
{
	const struct sound *snd = &s->sounds[v->sound];
	int linear = (s->opt.interpolation == TABBY_SFX_INTERP_LINEAR);

	if (!v->gain_l && !v->gain_r)
		return advance_silent(v, snd, frames);

#define MIX_CASE(BITS, CHANNELS) \
	case (BITS) * 4 + (CHANNELS): \
		return linear \
			? mix_voice_generic(v, snd, acc, frames, BITS, CHANNELS, 1) \
			: mix_voice_generic(v, snd, acc, frames, BITS, CHANNELS, 0);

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

int tabby_sfx_mix_s32(tabby_sfx *s, int32_t *acc, uint32_t frames)
{
	uint32_t i;

	if (!s || (!acc && frames))
		return TABBY_SFX_ERR_ARGUMENT;
	if (!frames)
		return TABBY_SFX_OK;

	/* backwards, so a voice that stops can take the last one's place in
	 * the list after the last one has been mixed */
	for (i = s->num_active; i-- > 0; ) {
		struct voice *v = &s->voices[s->active[i]];

		if (mix_voice(s, v, acc, frames)) {
			v->playing = 0;
			active_remove(s, v);
		}
	}
	return TABBY_SFX_OK;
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
