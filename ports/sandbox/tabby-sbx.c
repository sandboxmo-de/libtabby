/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Sandbox sound back end (tabby-sbx.h).
 *
 * The state is in two halves. The app's half knows the banks and gives out
 * the handles. The audio half owns the effects pool and is touched only by
 * render. Two rings join them, each with one writer and one reader:
 * commands to the audio half, and one event back for each voice that ended.
 *
 * A voice's slot isn't used again until its event has come back, so the
 * event ring, with room for every slot, never fills. That event also means
 * the audio half no longer reads the voice's sound, and since commands carry
 * everything render needs, a freed bank is idle once its voices' events are
 * in. When the command ring is full, play fails, and everything else is
 * marked as pending and sent by a later call.
 *
 * Another source of sound, such as a music player, would mix into `acc` in
 * mix_some() beside the pool, with its own commands. */

#include <string.h>

#include "tabby/asset.h"

#include "sfx/sfx-internal.h"
#include "tabby-atomic.h"
#include "tabby-internal.h"
#include "tabby-sbx.h"

#define LEVEL_ONE 1024      /* full volume, and the end of the pan's range */
#define NUM_BUSES 256
#define SLOTS_PER_VOICE 4u  /* voices that ended keep their slot until frame() */
#define MIX_FRAMES 256u
#define FADE_STEP 64u       /* a fade's level changes every so many frames */
#define NO_SLOT UINT32_MAX

/* the fields every version of the struct has */
#define PARAMS_MIN_SIZE (offsetof(SbxVoiceParams, reserved) + 1)

enum { CMD_START, CMD_SET, CMD_STOP, CMD_RELEASE, CMD_BUS };

struct command {
	const int16_t *pcm;
	uint32_t type;
	uint32_t slot;       /* the voice */
	uint32_t victim;     /* START: a voice to end first, or NO_SLOT */
	uint32_t bank;       /* slot */
	uint32_t frames, rate, loop_start, loop_end;
	uint32_t hz;
	uint32_t left, right; /* 0 to 2^20 */
	uint32_t fade_frames; /* RELEASE */
	uint32_t level;       /* BUS */
	uint8_t channels, loop, bus, policy;
};

struct command_ring {
	struct command *slots;
	uint32_t mask;
	tabby_atomic_u32 head;  /* written by the app's thread */
	tabby_atomic_u32 tail;  /* written by the audio thread */
};

/* ---- the app's half ---- */

enum { VOICE_FREE, VOICE_LIVE, VOICE_ENDING, VOICE_ENDED };

struct app_voice {
	uint64_t age;        /* counts up with every play */
	uint32_t bank;       /* slot */
	uint32_t rate;       /* the sound's own */
	uint32_t hz, left, right;
	uint32_t reason;
	uint16_t generation;
	uint8_t state;       /* ENDING: the audio half has been told to end it */
	uint8_t priority;
	uint8_t bus;
	uint8_t set_pending, stop_pending;
};

struct app_bank {
	const uint8_t *data;
	const SbxPcmSound *sounds;
	uint32_t *index;     /* open addressing by name: 1 + the sound's number, 0 for empty */
	size_t index_bytes;
	uint32_t index_mask;
	uint64_t age;
	uint32_t voices;     /* whose end hasn't been reported */
	uint32_t fade_frames;
	uint16_t generation;
	uint8_t used, freed, policy, release_pending;
};

/* ---- the audio half ---- */

struct audio_voice {
	tabby_sfx_voice_id id;
	uint32_t bank;
	uint32_t left, right;
	uint32_t fade_len, fade_t;  /* fade_len is 0 when it isn't fading */
	uint32_t list_index;
	uint8_t active, bus;
};

struct backend {
	SbxAudio base;
	struct tabby_sfx_allocator a;
	uint32_t max_voices, max_banks, num_slots;

	struct command_ring commands;
	tabby_event_ring *events;

	/* the app's thread */
	struct app_voice *voices;
	uint32_t *free_slots;       /* a stack */
	uint32_t num_free;
	uint32_t *ended;            /* a circular queue of slots to report */
	uint32_t ended_first, num_ended;
	uint32_t live;              /* voices in VOICE_LIVE */
	struct app_bank *banks;
	uint64_t next_age;
	int32_t bus_level[NUM_BUSES];
	uint8_t bus_pending[NUM_BUSES];
	int pending;                /* something is marked as pending */
	SbxHostEventFn host_event;
	void *host_user;

	/* the audio thread */
	tabby_sfx *pool;
	struct audio_voice *playing;
	uint32_t *list;             /* the active ones */
	uint32_t num_active, num_fading;
	uint32_t audio_bus[NUM_BUSES];
	uint32_t rate;              /* the device's */
	uint32_t repeat, decimate;  /* for rates the pool doesn't have */
	uint32_t held;              /* times the last frame is still to be written */
	uint32_t skip;              /* frames to drop before the next one written */
	int32_t last[2];
	int32_t acc[MIX_FRAMES * 2];
};

/* in sfx-libc.c */
const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

/* ------------------------------------------------------------------------ */
/* small things */

/* sbx_id(), so that this doesn't have to link the framework */
static SbxId name_id(const char *s)
{
	uint32_t h = 2166136261u;

	for (; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

static uint32_t make_handle(uint32_t slot, uint16_t generation)
{
	return ((uint32_t)generation << 16) | (slot + 1);
}

static int32_t clamp(int32_t x, int32_t lo, int32_t hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

static void *zalloc(const struct tabby_sfx_allocator *a, size_t n, size_t size)
{
	void *p;

	if (n > SIZE_MAX / size)
		return NULL;
	p = a->alloc(a->user, n * size);
	if (p)
		memset(p, 0, n * size);
	return p;
}

static void zfree(const struct tabby_sfx_allocator *a, void *p, size_t bytes)
{
	if (p)
		a->free(a->user, p, bytes);
}

/* rate * 2^(cents / 1200), in Hz, within what the pool can play */
static uint32_t pitched(uint32_t rate, int32_t cents)
{
	/* 2^(2^i / 1200) in 2.30 */
	static const uint32_t factor[11] = {
		0x4009776d, 0x4012f040, 0x4025e61b, 0x404be2a7, 0x40981f47, 0x4131a823,
		0x4269040f, 0x44e944b0, 0x4a33042f, 0x56062259, 0x73a07ce4,
	};
	uint64_t m = UINT64_C(1) << 30;
	uint32_t rest;
	int octave, shift, i;

	/* 12 octaves cover the pool's range from any rate */
	cents = clamp(cents, -12 * 1200, 12 * 1200) + 12 * 1200;
	octave = (int)(cents / 1200) - 12;
	rest = (uint32_t)(cents % 1200);
	for (i = 0; i < 11; i++)
		if (rest & (1u << i))
			m = (m * factor[i] + (1u << 29)) >> 30;
	shift = 30 - octave;
	m = (m * rate + (UINT64_C(1) << (shift - 1))) >> shift;
	return (uint32_t)TABBY_MIN(TABBY_MAX(m, TABBY_SFX_FREQUENCY_MIN), TABBY_SFX_FREQUENCY_MAX);
}

/* ------------------------------------------------------------------------ */
/* the app's half */

static int push(struct backend *b, const struct command *c)
{
	struct command_ring *r = &b->commands;
	const uint32_t head = tabby_load_relaxed(&r->head);

	if (head - tabby_load_acquire(&r->tail) > r->mask)
		return 0;
	r->slots[head & r->mask] = *c;
	tabby_store_release(&r->head, head + 1);
	return 1;
}

/* Takes in the voices the audio half has ended. frame() reports them. */
static void collect(struct backend *b)
{
	struct tabby_event ev;

	while (tabby_event_ring_pop(b->events, &ev)) {
		struct app_voice *v = &b->voices[ev.id];

		if (v->state == VOICE_LIVE)
			b->live--;
		v->state = VOICE_ENDED;
		v->reason = ev.detail;
		v->set_pending = v->stop_pending = 0;
		b->ended[(b->ended_first + b->num_ended++) % b->num_slots] = ev.id;
	}
}

static int send_set(struct backend *b, uint32_t slot)
{
	const struct app_voice *v = &b->voices[slot];
	struct command c;

	memset(&c, 0, sizeof(c));
	c.type = CMD_SET;
	c.slot = slot;
	c.hz = v->hz;
	c.left = v->left;
	c.right = v->right;
	c.bus = v->bus;
	return push(b, &c);
}

/* Once the command is in the ring the voice has made room for another: any
 * play comes after it */
static int send_stop(struct backend *b, uint32_t slot)
{
	struct command c;

	memset(&c, 0, sizeof(c));
	c.type = CMD_STOP;
	c.slot = slot;
	if (!push(b, &c))
		return 0;
	b->voices[slot].state = VOICE_ENDING;
	b->live--;
	return 1;
}

static int send_release(struct backend *b, uint32_t bank)
{
	const struct app_bank *k = &b->banks[bank];
	struct command c;
	uint32_t i;

	memset(&c, 0, sizeof(c));
	c.type = CMD_RELEASE;
	c.bank = bank;
	c.policy = k->policy;
	c.fade_frames = k->fade_frames;
	if (!push(b, &c))
		return 0;
	if (k->policy == SBX_BANK_STOP) {
		for (i = 0; i < b->num_slots; i++) {
			if (b->voices[i].state == VOICE_LIVE && b->voices[i].bank == bank) {
				b->voices[i].state = VOICE_ENDING;
				b->live--;
			}
		}
	}
	return 1;
}

static int send_bus(struct backend *b, uint32_t bus)
{
	struct command c;

	memset(&c, 0, sizeof(c));
	c.type = CMD_BUS;
	c.bus = (uint8_t)bus;
	c.level = (uint32_t)b->bus_level[bus];
	return push(b, &c);
}

/* Sends what didn't fit in the ring before. Returns whether all of it went. */
static int flush(struct backend *b)
{
	uint32_t i;

	if (!b->pending)
		return 1;
	for (i = 0; i < b->num_slots; i++) {
		struct app_voice *v = &b->voices[i];

		if (v->state != VOICE_LIVE) {
			v->set_pending = v->stop_pending = 0;
		} else if (v->stop_pending) {
			if (!send_stop(b, i))
				return 0;
			v->set_pending = v->stop_pending = 0;
		} else if (v->set_pending) {
			if (!send_set(b, i))
				return 0;
			v->set_pending = 0;
		}
	}
	for (i = 0; i < b->max_banks; i++) {
		if (b->banks[i].release_pending) {
			if (!send_release(b, i))
				return 0;
			b->banks[i].release_pending = 0;
		}
	}
	for (i = 0; i < NUM_BUSES; i++) {
		if (b->bus_pending[i]) {
			if (!send_bus(b, i))
				return 0;
			b->bus_pending[i] = 0;
		}
	}
	b->pending = 0;
	return 1;
}

/* the loaded bank a handle names, or NULL */
static struct app_bank *bank_get(struct backend *b, SbxBank bank)
{
	const uint32_t slot = (bank & 0xffff) - 1;

	if (!(bank & 0xffff) || slot >= b->max_banks)
		return NULL;
	if (!b->banks[slot].used || b->banks[slot].freed || b->banks[slot].generation != bank >> 16)
		return NULL;
	return &b->banks[slot];
}

/* the playing voice a handle names, or NULL */
static struct app_voice *voice_get(struct backend *b, SbxVoice voice)
{
	const uint32_t slot = (voice & 0xffff) - 1;

	if (!(voice & 0xffff) || slot >= b->num_slots)
		return NULL;
	if (b->voices[slot].state != VOICE_LIVE || b->voices[slot].generation != voice >> 16)
		return NULL;
	return &b->voices[slot];
}

/* where a name is in a bank's index, or the empty place where it would go */
static uint32_t index_find(const struct app_bank *k, SbxId name)
{
	uint32_t i = ((name * 2654435769u) >> 7) & k->index_mask;

	while (k->index[i] && k->sounds[k->index[i] - 1].name != name)
		i = (i + 1) & k->index_mask;
	return i;
}

static const SbxPcmSound *bank_sound(const struct app_bank *k, SbxId name)
{
	const uint32_t n = k->index[index_find(k, name)];

	return n ? &k->sounds[n - 1] : NULL;
}

static SbxResult check_pcm_bank(const void *data, size_t size)
{
	const SbxPcmBank *h = data;
	const SbxPcmSound *s;
	SbxResult r = SBX_OK;
	uint32_t i;

	if (!data || ((uintptr_t)data & 3) || size < sizeof(*h))
		return SBX_ERR_INVALID_ARG;
	if (h->magic != SBX_PCM_BANK_MAGIC || h->version != SBX_PCM_BANK_VERSION
		|| h->count > (size - sizeof(*h)) / sizeof(*s))
		return SBX_ERR_INVALID_ARG;
	s = (const SbxPcmSound *)(h + 1);
	for (i = 0; i < h->count; i++, s++) {
		if ((s->channels != 1 && s->channels != 2) || !s->rate || (s->offset & 1) || s->offset > size
			|| (uint64_t)s->frames * s->channels * 2 > size - s->offset
			|| (s->loop && (s->loop_start >= s->loop_end || s->loop_end > s->frames)))
			return SBX_ERR_INVALID_ARG;
		if (s->rate < TABBY_SFX_FREQUENCY_MIN || s->rate > TABBY_SFX_FREQUENCY_MAX || s->frames > TABBY_SFX_MAX_FRAMES)
			r = SBX_ERR_UNSUPPORTED;
	}
	return r;
}

static SbxResult sbx_bank_load(SbxAudio *a, SbxId kind, const SbxAudioPart *parts, uint32_t count, SbxBank *out)
{
	struct backend *b = (struct backend *)a;
	struct app_bank *k;
	uint32_t slot, n = 2, i;
	SbxResult r;

	if (out)
		*out = 0;
	if (!out)
		return SBX_ERR_INVALID_ARG;
	if (kind != name_id("pcm"))
		return SBX_ERR_UNSUPPORTED;
	if (!parts || count != 1 || parts[0].role != name_id("pcm"))
		return SBX_ERR_INVALID_ARG;
	r = check_pcm_bank(parts[0].data, parts[0].size);
	if (r != SBX_OK)
		return r;

	for (slot = 0; slot < b->max_banks && b->banks[slot].used; slot++)
		;
	if (slot == b->max_banks)
		return SBX_ERR_FULL;
	k = &b->banks[slot];
	k->data = parts[0].data;
	k->sounds = (const SbxPcmSound *)(k->data + sizeof(SbxPcmBank));
	count = ((const SbxPcmBank *)k->data)->count;

	/* at most half full */
	if (count > (UINT32_C(1) << 30))
		return SBX_ERR_NO_MEMORY;
	while (n < 2 * count)
		n *= 2;
	k->index = zalloc(&b->a, n, sizeof(*k->index));
	if (!k->index)
		return SBX_ERR_NO_MEMORY;
	k->index_bytes = n * sizeof(*k->index);
	k->index_mask = n - 1;
	for (i = 0; i < count; i++) {
		const uint32_t at = index_find(k, k->sounds[i].name);

		if (!k->index[at])
			k->index[at] = i + 1;
	}

	k->used = 1;
	k->freed = 0;
	k->release_pending = 0;
	k->voices = 0;
	k->age = b->next_age++;
	*out = make_handle(slot, k->generation);
	return SBX_OK;
}

static void sbx_bank_free(SbxAudio *a, SbxBank bank, uint8_t policy, uint32_t fade_frames)
{
	struct backend *b = (struct backend *)a;
	struct app_bank *k = bank_get(b, bank);

	if (!k)
		return;
	k->freed = 1;
	/* a policy this doesn't know is a stop, the one that can't go on */
	if (policy != SBX_BANK_LET_FINISH && (policy != SBX_BANK_FADE || !fade_frames))
		policy = SBX_BANK_STOP;
	k->policy = policy;
	k->fade_frames = fade_frames;
	if (k->voices && (!flush(b) || !send_release(b, (uint32_t)(k - b->banks))))
		k->release_pending = b->pending = 1;
}

/* What a voice's parameters come to. A volume or pan outside its range
 * counts as the nearest end of it. */
static void take_params(struct app_voice *v, const SbxVoiceParams *p)
{
	const uint32_t volume = (uint32_t)clamp(p->volume, 0, LEVEL_ONE);
	const int32_t pan = clamp(p->pan, -LEVEL_ONE, LEVEL_ONE);

	v->left = volume * (uint32_t)(LEVEL_ONE - (pan > 0 ? pan : 0));
	v->right = volume * (uint32_t)(LEVEL_ONE + (pan < 0 ? pan : 0));
	v->hz = pitched(v->rate, p->pitch);
	v->priority = p->priority;
	v->bus = p->bus;
}

static SbxResult sbx_play(SbxAudio *a, SbxBank bank, SbxId sound, const SbxVoiceParams *params, SbxVoice *out)
{
	struct backend *b = (struct backend *)a;
	struct app_bank *k = NULL;
	struct app_voice *v;
	const SbxPcmSound *s = NULL;
	struct command c;
	uint32_t slot, victim = NO_SLOT, i;

	if (out)
		*out = 0;
	SBX_CHECK_STRUCT(params, PARAMS_MIN_SIZE);
	if (bank) {
		k = bank_get(b, bank);
		s = k ? bank_sound(k, sound) : NULL;
	} else {
		/* the bank loaded first, if several have the name */
		for (i = 0; i < b->max_banks; i++) {
			struct app_bank *t = &b->banks[i];
			const SbxPcmSound *found;

			if (!t->used || t->freed || (k && t->age > k->age))
				continue;
			found = bank_sound(t, sound);
			if (found) {
				k = t;
				s = found;
			}
		}
	}
	if (!s)
		return SBX_ERR_NOT_FOUND;
	if (params->positional)
		return SBX_ERR_UNSUPPORTED;

	collect(b);
	if (!flush(b) || !b->num_free)
		return SBX_ERR_FULL;
	if (b->live == b->max_voices) {
		for (i = 0; i < b->num_slots; i++) {
			const struct app_voice *t = &b->voices[i], *best = &b->voices[victim == NO_SLOT ? i : victim];

			if (t->state == VOICE_LIVE && (victim == NO_SLOT || t->priority < best->priority
				|| (t->priority == best->priority && t->age < best->age)))
				victim = i;
		}
		if (b->voices[victim].priority > params->priority)
			return SBX_ERR_FULL;
	}

	slot = b->free_slots[b->num_free - 1];
	v = &b->voices[slot];
	v->bank = (uint32_t)(k - b->banks);
	v->rate = s->rate;
	take_params(v, params);

	memset(&c, 0, sizeof(c));
	c.type = CMD_START;
	c.slot = slot;
	c.victim = victim;
	c.bank = v->bank;
	c.pcm = (const int16_t *)(const void *)(k->data + s->offset);
	c.frames = s->frames;
	c.rate = s->rate;
	c.channels = s->channels;
	c.loop = s->loop != 0;
	c.loop_start = s->loop_start;
	c.loop_end = s->loop_end;
	c.hz = v->hz;
	c.left = v->left;
	c.right = v->right;
	c.bus = v->bus;
	if (!push(b, &c))
		return SBX_ERR_FULL;

	b->num_free--;
	v->state = VOICE_LIVE;
	v->age = b->next_age++;
	v->set_pending = v->stop_pending = 0;
	k->voices++;
	if (victim == NO_SLOT)
		b->live++;
	else
		b->voices[victim].state = VOICE_ENDING;
	if (out)
		*out = make_handle(slot, v->generation);
	return SBX_OK;
}

static void sbx_set(SbxAudio *a, SbxVoice voice, const SbxVoiceParams *params)
{
	struct backend *b = (struct backend *)a;
	struct app_voice *v = voice_get(b, voice);

	if (!v || !params || params->struct_size < PARAMS_MIN_SIZE || params->positional)
		return;
	take_params(v, params);
	if (!flush(b) || !send_set(b, (uint32_t)(v - b->voices)))
		v->set_pending = 1, b->pending = 1;
}

static void sbx_stop(SbxAudio *a, SbxVoice voice)
{
	struct backend *b = (struct backend *)a;
	struct app_voice *v = voice_get(b, voice);

	if (!v || v->stop_pending)
		return;
	if (!flush(b)) {
		v->stop_pending = 1;
		return;
	}
	/* flush() may have sent the stop of the voice's bank, which ends it */
	if (v->state == VOICE_LIVE && !send_stop(b, (uint32_t)(v - b->voices)))
		v->stop_pending = 1, b->pending = 1;
}

static void sbx_set_bus_volume(SbxAudio *a, uint8_t bus, int32_t volume)
{
	struct backend *b = (struct backend *)a;

	b->bus_level[bus] = clamp(volume, 0, LEVEL_ONE);
	if (!flush(b) || !send_bus(b, bus))
		b->bus_pending[bus] = 1, b->pending = 1;
}

#if SBX_HAS_3D
/* Nothing is placed by the back end, so there's no listener to keep */
static void sbx_set_listener(SbxAudio *a, const SbxMat4 *listener)
{
	(void)a;
	(void)listener;
}
#endif

static SbxResult sbx_call(SbxAudio *a, SbxId op, void *args, size_t args_size)
{
	(void)a;
	(void)op;
	(void)args;
	(void)args_size;
	return SBX_ERR_UNSUPPORTED;
}

/* what is an SbxVoiceEnded or an SbxBankIdle */
static void send_event(struct backend *b, uint32_t type, const void *what, size_t size)
{
	SbxEvent ev;

	if (!b->host_event)
		return;
	memset(&ev, 0, sizeof(ev));
	ev.struct_size = sizeof(ev);
	ev.type = type;
	memcpy(&ev.data, what, size);
	(void)b->host_event(b->host_user, &ev);
}

static void sbx_frame(SbxAudio *a)
{
	struct backend *b = (struct backend *)a;
	uint32_t n, i;

	collect(b);
	/* the host can call back in, so each event goes out with its slot already
	 * free, and voices that end meanwhile wait for the next frame */
	for (n = b->num_ended; n && b->num_ended; n--) {
		const uint32_t slot = b->ended[b->ended_first];
		struct app_voice *v = &b->voices[slot];
		SbxVoiceEnded what;

		what.voice = make_handle(slot, v->generation);
		what.reason = v->reason;
		b->ended_first = (b->ended_first + 1) % b->num_slots;
		b->num_ended--;
		b->banks[v->bank].voices--;
		v->state = VOICE_FREE;
		v->generation++;
		b->free_slots[b->num_free++] = slot;
		send_event(b, SBX_EV_VOICE_ENDED, &what, sizeof(what));
	}
	for (i = 0; i < b->max_banks; i++) {
		struct app_bank *k = &b->banks[i];
		SbxBankIdle what;

		if (!k->used || !k->freed || k->voices)
			continue;
		what.bank = make_handle(i, k->generation);
		zfree(&b->a, k->index, k->index_bytes);
		k->index = NULL;
		k->used = 0;
		k->release_pending = 0;
		k->generation++;
		send_event(b, SBX_EV_BANK_IDLE, &what, sizeof(what));
	}
	(void)flush(b);
}

/* ------------------------------------------------------------------------ */
/* the audio half */

static void voice_gains(struct backend *b, const struct audio_voice *v)
{
	uint64_t left = (uint64_t)v->left * b->audio_bus[v->bus], right = (uint64_t)v->right * b->audio_bus[v->bus];

	if (v->fade_len) {
		const uint32_t left_over = v->fade_len - (v->fade_t - v->fade_t % FADE_STEP);

		left = left * left_over / v->fade_len;
		right = right * left_over / v->fade_len;
	}
	(void)tabby_sfx_voice_set_gains(b->pool, v->id, (uint32_t)left, (uint32_t)right);
}

/* Ends a voice if it's still there, and says so */
static void voice_end(struct backend *b, uint32_t slot, uint32_t reason)
{
	struct audio_voice *v = &b->playing[slot];
	const uint32_t last = b->num_active - 1;

	if (!v->active)
		return;
	(void)tabby_sfx_voice_free(b->pool, v->id);
	if (v->fade_len)
		b->num_fading--;
	v->active = 0;
	b->list[v->list_index] = b->list[last];
	b->playing[b->list[last]].list_index = v->list_index;
	b->num_active = last;
	(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, slot, 0, reason, 0);
}

static void voice_start(struct backend *b, const struct command *c)
{
	struct audio_voice *v = &b->playing[c->slot];
	tabby_sfx_sound_id sound;

	if (c->victim != NO_SLOT)
		voice_end(b, c->victim, SBX_VOICE_STOLEN);
	if (!c->frames) {
		(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, c->slot, 0, SBX_VOICE_FINISHED, 0);
		return;
	}
	/* The pool has as many slots as the app's half lets play at once and the
	 * bank was checked, so these work. The sound goes with its voice. */
	if (tabby_sfx_sound_from_pcm(b->pool, c->pcm, c->frames, 16, c->channels, c->rate, 0, &sound) != TABBY_SFX_OK
		|| (c->loop && tabby_sfx_sound_set_loop(b->pool, sound, c->loop_start, c->loop_end) != TABBY_SFX_OK)
		|| tabby_sfx_voice_create(b->pool, sound, &v->id) != TABBY_SFX_OK) {
		(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, c->slot, 0, SBX_VOICE_STOPPED, 0);
		return;
	}
	(void)tabby_sfx_sound_free(b->pool, sound);
	(void)tabby_sfx_voice_set_frequency(b->pool, v->id, c->hz);
	v->bank = c->bank;
	v->bus = c->bus;
	v->left = c->left;
	v->right = c->right;
	v->fade_len = v->fade_t = 0;
	v->active = 1;
	v->list_index = b->num_active;
	b->list[b->num_active++] = c->slot;
	voice_gains(b, v);
	(void)tabby_sfx_voice_play(b->pool, v->id, c->loop);
}

static void bank_release(struct backend *b, const struct command *c)
{
	/* in frames of the pool, which runs at another rate for some devices */
	const uint64_t fade = TABBY_MAX((uint64_t)c->fade_frames * b->decimate / b->repeat, 1);
	uint32_t i;

	for (i = b->num_active; i-- > 0; ) {
		const uint32_t slot = b->list[i];
		struct audio_voice *v = &b->playing[slot];

		if (v->bank != c->bank)
			continue;
		if (c->policy == SBX_BANK_STOP) {
			voice_end(b, slot, SBX_VOICE_STOPPED);
		} else if (c->policy == SBX_BANK_FADE) {
			v->fade_len = (uint32_t)TABBY_MIN(fade, UINT32_MAX);
			v->fade_t = 0;
			b->num_fading++;
		} else {
			(void)tabby_sfx_voice_play(b->pool, v->id, 0);
		}
	}
}

static void run_commands(struct backend *b)
{
	struct command_ring *r = &b->commands;
	const uint32_t head = tabby_load_acquire(&r->head);
	uint32_t tail = tabby_load_relaxed(&r->tail), i;

	for (; tail != head; tail++) {
		const struct command *c = &r->slots[tail & r->mask];
		struct audio_voice *v = &b->playing[c->slot];

		switch (c->type) {
		case CMD_START:
			voice_start(b, c);
			break;
		case CMD_SET:
			/* a voice that ended by itself can still get these */
			if (!v->active)
				break;
			v->left = c->left;
			v->right = c->right;
			v->bus = c->bus;
			(void)tabby_sfx_voice_set_frequency(b->pool, v->id, c->hz);
			voice_gains(b, v);
			break;
		case CMD_STOP:
			voice_end(b, c->slot, SBX_VOICE_STOPPED);
			break;
		case CMD_RELEASE:
			bank_release(b, c);
			break;
		case CMD_BUS:
			b->audio_bus[c->bus] = c->level;
			for (i = 0; i < b->num_active; i++)
				if (b->playing[b->list[i]].bus == c->bus)
					voice_gains(b, &b->playing[b->list[i]]);
			break;
		}
	}
	tabby_store_release(&r->tail, tail);
}

/* Follows the device's rate. Past the pool's highest rate each frame is
 * written several times, and below its lowest one in several is. */
static void take_rate(struct backend *b, uint32_t rate)
{
	if (rate == b->rate)
		return;
	b->rate = rate;
	b->repeat = rate > TABBY_SFX_RATE_MAX ? (rate - 1) / TABBY_SFX_RATE_MAX + 1 : 1;
	b->decimate = rate < TABBY_SFX_RATE_MIN ? (TABBY_SFX_RATE_MIN - 1) / rate + 1 : 1;
	b->held = b->skip = 0;
	(void)tabby_sfx_set_rate(b->pool, rate / b->repeat * b->decimate);
}

/* Mixes n frames of the pool into acc, in pieces that end where a fade's
 * level changes */
static void mix_some(struct backend *b, uint32_t n)
{
	int32_t *acc = b->acc;

	memset(acc, 0, n * 2 * sizeof(*acc));
	while (n) {
		uint32_t part = n, i;

		if (b->num_fading) {
			for (i = 0; i < b->num_active; i++) {
				const struct audio_voice *v = &b->playing[b->list[i]];

				if (!v->fade_len)
					continue;
				part = TABBY_MIN(part, FADE_STEP - v->fade_t % FADE_STEP);
				part = TABBY_MIN(part, v->fade_len - v->fade_t);
				if (!(v->fade_t % FADE_STEP))
					voice_gains(b, v);
			}
		}
		(void)tabby_sfx_mix_s32(b->pool, acc, part);
		if (b->num_fading) {
			for (i = b->num_active; i-- > 0; ) {
				const uint32_t slot = b->list[i];
				struct audio_voice *v = &b->playing[slot];

				if (!v->fade_len)
					continue;
				v->fade_t += part;
				if (v->fade_t == v->fade_len)
					voice_end(b, slot, tabby_sfx_voice_status(b->pool, v->id, NULL) ? SBX_VOICE_STOPPED : SBX_VOICE_FINISHED);
			}
		}
		acc += part * 2;
		n -= part;
	}
}

static int16_t clip(int32_t x)
{
	return (int16_t)clamp(x, INT16_MIN, INT16_MAX);
}

/* One output frame: mono gets the mean of both sides, and channels past the
 * second are silent */
static int16_t *put_frame(int16_t *out, const int32_t *frame, uint32_t channels)
{
	uint32_t c;

	if (channels == 1) {
		*out++ = clip((frame[0] + frame[1]) / 2);
		return out;
	}
	*out++ = clip(frame[0]);
	*out++ = clip(frame[1]);
	for (c = 2; c < channels; c++)
		*out++ = 0;
	return out;
}

static void sbx_render(SbxAudio *a, int16_t *out, uint32_t frames, uint32_t channels, uint32_t rate)
{
	struct backend *b = (struct backend *)a;
	uint32_t i;

	if (rate)
		take_rate(b, rate);
	run_commands(b);
	if (!out || !channels)
		return;
	if (!rate) {
		memset(out, 0, (size_t)frames * channels * sizeof(*out));
		return;
	}

	for (; frames && b->held; frames--, b->held--)
		out = put_frame(out, b->last, channels);
	while (frames) {
		const uint64_t need = b->skip + ((uint64_t)(frames - 1) / b->repeat) * b->decimate + 1;
		const uint32_t n = (uint32_t)TABBY_MIN(need, MIX_FRAMES);

		mix_some(b, n);
		for (i = 0; i < n; i++) {
			uint32_t times = TABBY_MIN(b->repeat, frames);

			if (b->skip) {
				b->skip--;
				continue;
			}
			b->skip = b->decimate - 1;
			b->held = b->repeat - times;
			b->last[0] = b->acc[2 * i];
			b->last[1] = b->acc[2 * i + 1];
			frames -= times;
			while (times--)
				out = put_frame(out, b->last, channels);
		}
	}

	for (i = b->num_active; i-- > 0; ) {
		const uint32_t slot = b->list[i];

		if (!tabby_sfx_voice_status(b->pool, b->playing[slot].id, NULL))
			voice_end(b, slot, SBX_VOICE_FINISHED);
	}
}

/* ------------------------------------------------------------------------ */

static const SbxAudioVt backend_vt = {
	.struct_size = sizeof(SbxAudioVt),
	.bank_load = sbx_bank_load,
	.bank_free = sbx_bank_free,
	.play = sbx_play,
	.set = sbx_set,
	.stop = sbx_stop,
	.set_bus_volume = sbx_set_bus_volume,
#if SBX_HAS_3D
	.set_listener = sbx_set_listener,
#endif
	.call = sbx_call,
	.frame = sbx_frame,
	.render = sbx_render,
};

void tabby_sbx_options_default(struct tabby_sbx_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->max_voices = 64;
	opt->max_banks = 32;
	opt->max_commands = 1024;
}

SbxResult tabby_sbx_create(SbxAudio **out, const struct tabby_sbx_options *opt)
{
	struct tabby_sbx_options o;
	struct tabby_sfx_options pool;
	struct tabby_sfx_allocator a;
	struct backend *b;
	uint32_t n = 16, i;

	if (!out)
		return SBX_ERR_INVALID_ARG;
	*out = NULL;
	tabby_sbx_options_default(&o);
	if (opt) {
		if (opt->size < sizeof(o.size))
			return SBX_ERR_STRUCT_SIZE;
		memcpy(&o, opt, TABBY_MIN(opt->size, sizeof(o)));
	}
	if (o.max_voices < 1 || o.max_voices > 1024 || o.max_banks < 1 || o.max_banks > 1024
		|| o.max_commands < 16 || o.max_commands > 65536
		|| (o.allocator && (!o.allocator->alloc || !o.allocator->free)))
		return SBX_ERR_INVALID_ARG;
	a = o.allocator ? *o.allocator : *tabby_sfx_libc_allocator_();
	while (n < o.max_commands)
		n *= 2;

	b = zalloc(&a, 1, sizeof(*b));
	if (!b)
		return SBX_ERR_NO_MEMORY;
	b->base.vt = &backend_vt;
	b->a = a;
	b->host_event = o.host_event;
	b->host_user = o.host_user;
	b->max_voices = o.max_voices;
	b->max_banks = o.max_banks;
	b->num_slots = o.max_voices * SLOTS_PER_VOICE;
	b->commands.mask = n - 1;
	b->commands.slots = zalloc(&a, n, sizeof(*b->commands.slots));
	b->voices = zalloc(&a, b->num_slots, sizeof(*b->voices));
	b->free_slots = zalloc(&a, b->num_slots, sizeof(*b->free_slots));
	b->ended = zalloc(&a, b->num_slots, sizeof(*b->ended));
	b->banks = zalloc(&a, b->max_banks, sizeof(*b->banks));
	b->playing = zalloc(&a, b->num_slots, sizeof(*b->playing));
	b->list = zalloc(&a, b->max_voices, sizeof(*b->list));

	tabby_sfx_options_default(&pool);
	pool.max_sounds = pool.max_voices = b->max_voices;
	pool.allocator = &a;
	b->rate = pool.rate;
	b->repeat = b->decimate = 1;
	if (!b->commands.slots || !b->voices || !b->free_slots || !b->ended || !b->banks || !b->playing || !b->list
		|| tabby_event_ring_create(&b->events, b->num_slots, &a) != TABBY_SFX_OK
		|| tabby_sfx_create(&b->pool, &pool) != TABBY_SFX_OK) {
		tabby_sbx_destroy(&b->base);
		return SBX_ERR_NO_MEMORY;
	}

	for (i = 0; i < b->num_slots; i++)
		b->free_slots[i] = b->num_slots - 1 - i;
	b->num_free = b->num_slots;
	for (i = 0; i < NUM_BUSES; i++) {
		b->bus_level[i] = LEVEL_ONE;
		b->audio_bus[i] = LEVEL_ONE;
	}
	*out = &b->base;
	return SBX_OK;
}

void tabby_sbx_destroy(SbxAudio *audio)
{
	struct backend *b = (struct backend *)audio;
	struct tabby_sfx_allocator a;
	uint32_t i;

	if (!b)
		return;
	a = b->a;
	if (b->banks)
		for (i = 0; i < b->max_banks; i++)
			zfree(&a, b->banks[i].index, b->banks[i].index_bytes);
	tabby_sfx_destroy(b->pool);
	tabby_event_ring_destroy(b->events);
	zfree(&a, b->commands.slots, (b->commands.mask + (size_t)1) * sizeof(*b->commands.slots));
	zfree(&a, b->voices, b->num_slots * sizeof(*b->voices));
	zfree(&a, b->free_slots, b->num_slots * sizeof(*b->free_slots));
	zfree(&a, b->ended, b->num_slots * sizeof(*b->ended));
	zfree(&a, b->banks, b->max_banks * sizeof(*b->banks));
	zfree(&a, b->playing, b->num_slots * sizeof(*b->playing));
	zfree(&a, b->list, b->max_voices * sizeof(*b->list));
	zfree(&a, b, sizeof(*b));
}
