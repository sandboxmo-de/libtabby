/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT licence. The full text is in LICENSE.
 */

/* The music player (include/tabby/stream.h, docs/stream-api.md).
 *
 * Each music is one voice of the effects pool, in a pool of its own,
 * playing a looping 16-bit sound that is a ring buffer of RING_FRAMES
 * frames. The pool reads that buffer in place, so before each mix the
 * player decodes into the ring the frames the voice will reach, and never
 * overwrites one it hasn't passed. The voice's own frequency is the
 * stream's rate, so the pool resamples. The pool's arithmetic does all of
 * the mixing; nothing here touches a sample except to copy it.
 *
 * The voice's position counts ring frames from the last play. When the
 * stream ends, the frame after its last one in the ring is a copy of it,
 * as the pool holds the last frame of a sound that doesn't loop, and the
 * voice is mixed for exactly the frames it would have played of such a
 * sound and then stopped.
 *
 * Volumes are linear, 0 to 10000, and the music's level times the global
 * volume over 10000 becomes the voice's volume through
 * tabby_sfx_bass_attenuation(), BASS's curve for this. A fade moves the
 * level in a straight line and sets the voice's volume every FADE_STEP
 * frames of the fade, counted from its start, so the result doesn't depend
 * on how the program splits its mix calls.
 *
 * A stream on a ring can come up short before its end (an underrun). The
 * player then mixes only the output frames whose ring frames are all there,
 * leaves the rest of that mix silent with the voice and any fade where they
 * are, posts one TABBY_EVENT_UNDERRUN, and carries on from the same point on
 * a later mix once the data has come. */

#include <string.h>

#include "tabby/stream.h"

#include "../sfx/sfx-internal.h"
#include "stream-internal.h"

#define RING_FRAMES 8192u
#define FADE_STEP 64u
#define MAX_STREAMS 256u

struct music {
	tabby_stream *stream;
	tabby_sfx *pool;
	tabby_sfx_sound_id sound;
	tabby_sfx_voice_id voice;
	int16_t *ring;
	size_t ring_bytes;
	int channels;
	uint16_t generation;
	uint8_t used;
	uint8_t state;           /* TABBY_MUSIC_STOPPED, _PLAYING, _PAUSED */
	uint8_t ended;

	/* ring frames since the last play: the voice is at play_abs plus the
	 * fraction in its position, and fill_abs have been written */
	uint64_t play_abs, fill_abs;
	uint64_t end_abs;        /* the stream's end, once have_end */
	int have_end;

	uint32_t volume;         /* the level, when not fading */
	int fading;
	uint32_t fade_from, fade_to;
	uint64_t fade_len, fade_t;
	int fade_then;
	int32_t cb;              /* the voice's volume as last set */
	int starved;             /* in an underrun, its event posted */
};

struct tabby_music {
	struct tabby_music_options opt;
	struct tabby_sfx_allocator a;
	uint32_t global;
	struct music *slots;
	uint32_t count;
	struct tabby_event_ring *events;
};

/* malloc() and free(), for a player made without an allocator (sfx-libc.c) */
const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

void tabby_music_options_default(struct tabby_music_options *opt)
{
	if (!opt)
		return;
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->rate = 44100;
	opt->max_streams = 8;
	opt->interpolation = TABBY_SFX_INTERP_LINEAR;
	opt->allocator = NULL;
}

int tabby_music_create(tabby_music **out, const struct tabby_music_options *user)
{
	struct tabby_music_options opt;
	tabby_music *m;
	size_t bytes;

	if (out)
		*out = NULL;
	if (!out)
		return TABBY_SFX_ERR_ARGUMENT;
	tabby_music_options_default(&opt);
	if (user) {
		if (user->size < sizeof(size_t) || user->size > sizeof(opt))
			return TABBY_SFX_ERR_ARGUMENT;
		memcpy(&opt, user, user->size);
		opt.size = sizeof(opt);
	}
	if (opt.rate < 4000 || opt.rate > 192000 || opt.max_streams < 1 || opt.max_streams > MAX_STREAMS
	    || (opt.interpolation != TABBY_SFX_INTERP_NEAREST && opt.interpolation != TABBY_SFX_INTERP_LINEAR)
	    || (opt.allocator && (!opt.allocator->alloc || !opt.allocator->free)))
		return TABBY_SFX_ERR_ARGUMENT;

	{
		const struct tabby_sfx_allocator a = opt.allocator ? *opt.allocator : *tabby_sfx_libc_allocator_();

		m = a.alloc(a.user, sizeof(*m));
		if (!m)
			return TABBY_SFX_ERR_NOMEM;
		memset(m, 0, sizeof(*m));
		m->a = a;
	}
	m->opt = opt;
	m->opt.allocator = NULL;
	m->global = TABBY_MUSIC_VOLUME_MAX;
	m->count = opt.max_streams;
	bytes = sizeof(*m->slots) * m->count;
	m->slots = m->a.alloc(m->a.user, bytes);
	if (!m->slots) {
		m->a.free(m->a.user, m, sizeof(*m));
		return TABBY_SFX_ERR_NOMEM;
	}
	memset(m->slots, 0, bytes);
	*out = m;
	return TABBY_SFX_OK;
}

static void music_release(tabby_music *m, struct music *mu)
{
	if (mu->pool)
		tabby_sfx_destroy(mu->pool);
	if (mu->ring)
		m->a.free(m->a.user, mu->ring, mu->ring_bytes);
	tabby_stream_close(mu->stream);
	mu->pool = NULL;
	mu->ring = NULL;
	mu->stream = NULL;
}

void tabby_music_destroy(tabby_music *m)
{
	uint32_t i;

	if (!m)
		return;
	for (i = 0; i < m->count; i++)
		if (m->slots[i].used)
			music_release(m, &m->slots[i]);
	m->a.free(m->a.user, m->slots, sizeof(*m->slots) * m->count);
	m->a.free(m->a.user, m, sizeof(*m));
}

static struct music *music_get(const tabby_music *m, tabby_music_id id)
{
	uint32_t slot = (id & 0xFFFF) - 1;

	if (!m || !id || slot >= m->count || !m->slots[slot].used || m->slots[slot].generation != (id >> 16))
		return NULL;
	return &m->slots[slot];
}

#define MUSIC_OR_FAIL(mu, m, id) \
	do { \
		if (!(m)) \
			return TABBY_SFX_ERR_ARGUMENT; \
		mu = music_get(m, id); \
		if (!mu) \
			return TABBY_SFX_ERR_ID; \
	} while (0)

int tabby_music_add(tabby_music *m, tabby_stream *stream, tabby_music_id *id)
{
	struct tabby_sfx_options so;
	struct music *mu = NULL;
	uint32_t i;
	int e;

	if (id)
		*id = TABBY_MUSIC_ID_NONE;
	if (!m || !stream || !id)
		return TABBY_SFX_ERR_ARGUMENT;
	if ((stream->r.channels != 1 && stream->r.channels != 2)
	    || stream->r.rate < TABBY_SFX_FREQUENCY_MIN || stream->r.rate > TABBY_SFX_FREQUENCY_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	for (i = 0; i < m->count; i++) {
		if (!m->slots[i].used) {
			mu = &m->slots[i];
			break;
		}
	}
	if (!mu)
		return TABBY_SFX_ERR_FULL;

	tabby_sfx_options_default(&so);
	so.rate = m->opt.rate;
	so.max_sounds = 1;
	so.max_voices = 1;
	so.interpolation = m->opt.interpolation;
	so.allocator = &m->a;
	e = tabby_sfx_create(&mu->pool, &so);
	if (e != TABBY_SFX_OK) {
		mu->pool = NULL;
		return e;
	}
	mu->channels = stream->r.channels;
	mu->ring_bytes = (size_t)RING_FRAMES * mu->channels * sizeof(int16_t);
	mu->ring = m->a.alloc(m->a.user, mu->ring_bytes);
	if (!mu->ring) {
		tabby_sfx_destroy(mu->pool);
		mu->pool = NULL;
		return TABBY_SFX_ERR_NOMEM;
	}
	memset(mu->ring, 0, mu->ring_bytes);
	e = tabby_sfx_sound_from_pcm(mu->pool, mu->ring, RING_FRAMES, 16, mu->channels, stream->r.rate, 0, &mu->sound);
	if (e == TABBY_SFX_OK)
		e = tabby_sfx_voice_create(mu->pool, mu->sound, &mu->voice);
	if (e != TABBY_SFX_OK) {
		music_release(m, mu);
		return e;
	}

	mu->stream = stream;
	mu->used = 1;
	mu->state = TABBY_MUSIC_STOPPED;
	mu->ended = 0;
	mu->volume = TABBY_MUSIC_VOLUME_MAX;
	mu->fading = 0;
	mu->cb = TABBY_SFX_VOLUME_MAX;
	mu->play_abs = mu->fill_abs = 0;
	mu->have_end = 0;
	mu->starved = 0;
	*id = ((uint32_t)mu->generation << 16) | (uint32_t)(mu - m->slots + 1);
	return TABBY_SFX_OK;
}

int tabby_music_remove(tabby_music *m, tabby_music_id id)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	music_release(m, mu);
	mu->used = 0;
	mu->generation++;
	return TABBY_SFX_OK;
}

/* the level now: during a fade, the level at the start of the current
 * FADE_STEP frames */
static uint32_t music_level(const struct music *mu)
{
	const int64_t t = (int64_t)(mu->fade_t - mu->fade_t % FADE_STEP);
	int64_t d;

	if (!mu->fading)
		return mu->volume;
	d = (int64_t)mu->fade_to - (int64_t)mu->fade_from;
	return (uint32_t)((int64_t)mu->fade_from + d * t / (int64_t)mu->fade_len);
}

/* Sets the voice's volume for the level now */
static void music_apply_volume(const tabby_music *m, struct music *mu)
{
	const uint32_t v = (uint32_t)((uint64_t)m->global * music_level(mu) / TABBY_MUSIC_VOLUME_MAX);
	const int32_t cb = tabby_sfx_bass_attenuation(v, TABBY_MUSIC_VOLUME_MAX, TABBY_SFX_BASS20);

	if (cb != mu->cb) {
		(void)tabby_sfx_voice_set_volume(mu->pool, mu->voice, cb);
		mu->cb = cb;
	}
}

int tabby_music_play(tabby_music *m, tabby_music_id id, uint64_t start, int loop)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	if (tabby_stream_set_loop(mu->stream, loop) != TABBY_DECODE_OK)
		return TABBY_SFX_ERR_ARGUMENT;
	if (tabby_stream_seek(mu->stream, start) != TABBY_DECODE_OK) {
		(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
		mu->state = TABBY_MUSIC_STOPPED;
		return TABBY_SFX_ERR_ARGUMENT;
	}
	mu->play_abs = mu->fill_abs = 0;
	mu->have_end = 0;
	mu->ended = 0;
	mu->starved = 0;
	(void)tabby_sfx_voice_set_position(mu->pool, mu->voice, 0);
	(void)tabby_sfx_voice_play(mu->pool, mu->voice, 1);
	mu->state = TABBY_MUSIC_PLAYING;
	music_apply_volume(m, mu);
	return TABBY_SFX_OK;
}

int tabby_music_stop(tabby_music *m, tabby_music_id id)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
	if (mu->fading) {
		mu->volume = music_level(mu);
		mu->fading = 0;
	}
	mu->state = TABBY_MUSIC_STOPPED;
	return TABBY_SFX_OK;
}

int tabby_music_pause(tabby_music *m, tabby_music_id id)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	if (mu->state == TABBY_MUSIC_PLAYING) {
		(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
		mu->state = TABBY_MUSIC_PAUSED;
	}
	return TABBY_SFX_OK;
}

int tabby_music_resume(tabby_music *m, tabby_music_id id)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	if (mu->state == TABBY_MUSIC_PAUSED) {
		(void)tabby_sfx_voice_play(mu->pool, mu->voice, 1);
		mu->state = TABBY_MUSIC_PLAYING;
	}
	return TABBY_SFX_OK;
}

int tabby_music_set_volume(tabby_music *m, tabby_music_id id, uint32_t volume)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	if (volume > TABBY_MUSIC_VOLUME_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	mu->fading = 0;
	mu->volume = volume;
	music_apply_volume(m, mu);
	return TABBY_SFX_OK;
}

int tabby_music_set_global_volume(tabby_music *m, uint32_t volume)
{
	uint32_t i;

	if (!m || volume > TABBY_MUSIC_VOLUME_MAX)
		return TABBY_SFX_ERR_ARGUMENT;
	m->global = volume;
	for (i = 0; i < m->count; i++)
		if (m->slots[i].used)
			music_apply_volume(m, &m->slots[i]);
	return TABBY_SFX_OK;
}

int tabby_music_fade(tabby_music *m, tabby_music_id id, uint32_t volume, uint32_t frames, int then)
{
	struct music *mu;

	MUSIC_OR_FAIL(mu, m, id);
	if (volume > TABBY_MUSIC_VOLUME_MAX || then < TABBY_MUSIC_FADE_KEEP || then > TABBY_MUSIC_FADE_PAUSE)
		return TABBY_SFX_ERR_ARGUMENT;
	mu->fade_from = music_level(mu);
	mu->fade_to = volume;
	mu->fade_len = frames;
	mu->fade_t = 0;
	mu->fade_then = then;
	mu->fading = 1;
	mu->volume = volume;
	if (!frames) {
		/* at once, and whatever comes after it too */
		mu->fading = 0;
		if (then == TABBY_MUSIC_FADE_STOP && mu->state != TABBY_MUSIC_STOPPED) {
			(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
			mu->state = TABBY_MUSIC_STOPPED;
		} else if (then == TABBY_MUSIC_FADE_PAUSE && mu->state == TABBY_MUSIC_PLAYING) {
			(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
			mu->state = TABBY_MUSIC_PAUSED;
		}
	}
	music_apply_volume(m, mu);
	return TABBY_SFX_OK;
}

int tabby_music_status(const tabby_music *m, tabby_music_id id, struct tabby_music_status *st)
{
	const struct music *mu;
	uint64_t start, end, tell;
	int64_t p;

	if (st)
		memset(st, 0, sizeof(*st));
	if (!m || !st)
		return TABBY_SFX_ERR_ARGUMENT;
	mu = music_get(m, id);
	if (!mu)
		return TABBY_SFX_ERR_ID;
	st->state = mu->state;
	st->ended = mu->ended;
	st->fading = mu->fading;
	st->volume = music_level(mu);

	/* the frames in the ring not played yet were read before the stream's
	 * position; going back past the start of a loop is going back from its
	 * end */
	tell = tabby_stream_tell(mu->stream);
	p = (int64_t)tell - (int64_t)(mu->fill_abs - mu->play_abs);
	if (tabby_stream_loop_info(mu->stream, &start, &end) && end != UINT64_MAX && end > start) {
		while (p < (int64_t)start && tell >= start && tell <= end)
			p += (int64_t)(end - start);
		/* the frame at the end of a loop is the one at its start */
		if (p == (int64_t)end)
			p = (int64_t)start;
	}
	st->position = p < 0 ? 0 : (uint64_t)p;
	return TABBY_SFX_OK;
}

/* Decodes into the ring until it holds frame need - 1, or the stream ends */
static int music_fill(struct music *mu, uint64_t need)
{
	while (!mu->have_end && mu->fill_abs < need) {
		const uint32_t at = (uint32_t)(mu->fill_abs % RING_FRAMES);
		uint64_t n = need - mu->fill_abs;
		uint32_t got;
		int e;

		/* read a little ahead, never onto a frame the voice hasn't
		 * passed, and leave room for the copy of the last frame */
		if (n < 1024)
			n = 1024;
		if (n > RING_FRAMES - at)
			n = RING_FRAMES - at;
		if (n > mu->play_abs + RING_FRAMES - 1 - mu->fill_abs)
			n = mu->play_abs + RING_FRAMES - 1 - mu->fill_abs;
		if (!n)
			return TABBY_DECODE_OK;
		e = tabby_stream_read_s16(mu->stream, mu->ring + (size_t)at * mu->channels, (uint32_t)n, &got);
		if (e != TABBY_DECODE_OK)
			return e;
		mu->fill_abs += got;
		if (got < n && tabby_stream_underrun(mu->stream))
			return TABBY_DECODE_OK; /* the rest isn't in its ring yet */
		if (got < n) {
			const uint32_t last = (uint32_t)((mu->fill_abs + RING_FRAMES - 1) % RING_FRAMES);
			const uint32_t next = (uint32_t)(mu->fill_abs % RING_FRAMES);

			mu->have_end = 1;
			mu->end_abs = mu->fill_abs;
			if (mu->fill_abs)
				memcpy(mu->ring + (size_t)next * mu->channels, mu->ring + (size_t)last * mu->channels,
					(size_t)mu->channels * sizeof(int16_t));
		}
	}
	return TABBY_DECODE_OK;
}

static void music_stop_now(struct music *mu, int ended)
{
	(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
	mu->state = TABBY_MUSIC_STOPPED;
	mu->ended = (uint8_t)ended;
}

static void music_mix(tabby_music *m, struct music *mu, int32_t *acc, uint32_t frames)
{
	uint32_t done = 0;

	while (done < frames && mu->state == TABBY_MUSIC_PLAYING) {
		uint64_t pos, step, frac, need, newpos, delta, sum, max_n;
		uint32_t n = frames - done;
		int ending = 0, starving = 0;

		(void)tabby_sfx_voice_fixed_position(mu->pool, mu->voice, &pos, &step);
		frac = pos & 0xFFFFFFFFu;

		/* a fade sets the volume every FADE_STEP frames from its start */
		if (mu->fading) {
			uint64_t left = FADE_STEP - mu->fade_t % FADE_STEP;

			if (left > mu->fade_len - mu->fade_t)
				left = mu->fade_len - mu->fade_t;
			if (n > left)
				n = (uint32_t)left;
		}
		music_apply_volume(m, mu);

		/* no more than half the ring per step */
		max_n = ((uint64_t)(RING_FRAMES / 2) << 32) / step;
		if (n > max_n)
			n = (uint32_t)max_n;

		/* the voice reads frames up to the one after where it gets to */
		need = mu->play_abs + ((frac + (uint64_t)(n - 1) * step) >> 32) + 2;
		if (music_fill(mu, need) != TABBY_DECODE_OK) {
			music_stop_now(mu, 1);
			break;
		}
		if (!mu->have_end && mu->fill_abs < need) {
			/* an underrun: only the frames that read no further than
			 * the last one there, frac + (k - 1) * step < (avail - 1) << 32 */
			const uint64_t avail = mu->fill_abs - mu->play_abs;
			uint64_t k = 0;

			if (avail >= 2 && ((avail - 1) << 32) > frac)
				k = (((avail - 1) << 32) - frac + step - 1) / step;
			if (k < n) {
				n = (uint32_t)k;
				starving = 1;
			}
		}
		if (mu->have_end) {
			/* the frames it plays before it reaches the end */
			uint64_t k = 0;

			if (mu->end_abs > mu->play_abs) {
				const uint64_t left = ((mu->end_abs - mu->play_abs) << 32) - frac;
				k = (left + step - 1) / step;
			}
			if (k <= n) {
				n = (uint32_t)k;
				ending = 1;
			}
		}

		if (n) {
			(void)tabby_sfx_mix_s32(mu->pool, acc + (size_t)done * 2, n);
			(void)tabby_sfx_voice_fixed_position(mu->pool, mu->voice, &newpos, &step);
			delta = (newpos - pos) & (((uint64_t)RING_FRAMES << 32) - 1);
			sum = frac + delta;
			mu->play_abs += sum >> 32;
		}
		done += n;

		if (mu->fading) {
			mu->fade_t += n;
			if (mu->fade_t >= mu->fade_len) {
				mu->fading = 0;
				mu->volume = mu->fade_to;
				music_apply_volume(m, mu);
				if (mu->fade_then == TABBY_MUSIC_FADE_STOP) {
					music_stop_now(mu, 0);
				} else if (mu->fade_then == TABBY_MUSIC_FADE_PAUSE) {
					(void)tabby_sfx_voice_stop(mu->pool, mu->voice);
					mu->state = TABBY_MUSIC_PAUSED;
				}
			}
		}
		if (ending) {
			/* the last step can carry the position past the end */
			mu->play_abs = mu->end_abs;
			if (mu->state == TABBY_MUSIC_PLAYING)
				music_stop_now(mu, 1);
		}
		if (starving) {
			if (!mu->starved && m->events)
				(void)tabby_event_post(m->events, TABBY_EVENT_UNDERRUN,
					((uint32_t)mu->generation << 16) | (uint32_t)(mu - m->slots + 1), 0, 0, 0);
			mu->starved = 1;
			break; /* the rest of this mix is silent */
		}
		if (n)
			mu->starved = 0;
	}
}

int tabby_music_set_event_ring(tabby_music *m, struct tabby_event_ring *ring)
{
	if (!m)
		return TABBY_SFX_ERR_ARGUMENT;
	m->events = ring;
	return TABBY_SFX_OK;
}

int tabby_music_mix_s32(tabby_music *m, int32_t *acc, uint32_t frames)
{
	uint32_t i;

	if (!m || (!acc && frames))
		return TABBY_SFX_ERR_ARGUMENT;
	for (i = 0; i < m->count; i++)
		if (m->slots[i].used && m->slots[i].state == TABBY_MUSIC_PLAYING)
			music_mix(m, &m->slots[i], acc, frames);
	return TABBY_SFX_OK;
}
