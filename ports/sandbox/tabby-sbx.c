/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The Sandbox sound back end (tabby-sbx.h).
 *
 * A voice is a sound in the effects pool or a song's player.
 *
 * The state is in two halves. The app's half knows the banks and gives out
 * the handles. The audio half owns the effects pool and is touched only by
 * render. Two rings join them, each with one writer and one reader:
 * commands to the audio half, and events back, one for each voice that ended.
 *
 * A voice's slot isn't used again until its event has come back, so the
 * event ring, with room for every slot, never fills. That event also means
 * the audio half no longer reads the voice's sound, and since commands carry
 * everything render needs, a freed bank is idle once its voices' events are
 * in. When the command ring is full, play fails, and everything else is
 * marked as pending and sent by a later call.
 *
 * A song's player is made on the app's thread, by play, goes to the audio
 * half with the command that starts it, and comes back with the voice's end,
 * for frame to free. If the output rate changes to one that render can't
 * give it without allocating, the audio half leaves the player alone (the
 * voice is `away`), asks the app's half with an event, and gets it back with
 * a command. A voice that's away doesn't end, so there's still at most one
 * event for each slot.
 *
 * A voice's level is the product of its volume, pan, bus and bank's fade.
 * Each of them changes along a straight line, and while any does the voice
 * moves in segments of up to SEGMENT frames, each a straight line between
 * the products at its two ends. So nothing changes in a step, and the result
 * doesn't depend on how render's calls divide the time. */

#include <string.h>

#include "tabby/asset.h"

#include "sfx/sfx-internal.h"
#include "tabby-atomic.h"
#include "tabby-internal.h"
#include "tabby-sbx-internal.h"

#define LEVEL_ONE 1024      /* full volume, and the end of the pan's range */
#define NUM_BUSES 256
#define SLOTS_PER_VOICE 4u  /* voices that ended keep their slot until frame() */
#define MIX_FRAMES 256u
#define SEGMENT 64u
#define LET_FINISH_MS 2000u /* how long a song fades when its bank goes with SBX_BANK_LET_FINISH */
#define RAMP_MS 5u          /* how long a volume, a pan or a bus takes to change */
#define ONE (UINT32_C(1) << 20) /* a level of 1 in the audio half */
#define NO_SLOT UINT32_MAX
#define LOOP_REPEAT 2       /* SbxVoiceParams.loop: 0 as the sound has it, 1 once, 2 until stopped */

/* the fields every version of the struct has; in the oldest ones the loop
 * setting was a reserved byte, 0 */
#define PARAMS_MIN_SIZE (offsetof(SbxVoiceParams, loop) + 1)
#define PARAMS_START_SIZE (offsetof(SbxVoiceParams, start) + sizeof(uint32_t))

/* in the event ring, beside TABBY_EVENT_VOICE_ENDED: a song needs the app's
 * thread to change its rate */
#define EVENT_SONG_RATE UINT32_C(0x53524154)

enum { CMD_START, CMD_SET, CMD_FADE, CMD_STOP, CMD_RELEASE, CMD_BUS, CMD_SONG_BACK };

struct command {
	const int16_t *pcm;
	void *song;          /* START: a player, instead of pcm */
	const struct tabby_sbx_song_ops *ops;
	uint32_t type;
	uint32_t slot;       /* the voice */
	uint32_t start;      /* START: a song's order */
	uint32_t victim;     /* START: a voice to end first, or NO_SLOT */
	uint32_t bank;       /* slot */
	uint32_t frames, rate, loop_start, loop_end; /* rate: also a player's, 0 in SONG_BACK if it couldn't be changed */
	uint32_t hz;
	uint32_t volume, left, right; /* 0 to ONE */
	uint32_t fade_frames; /* RELEASE */
	uint32_t fade_ms;     /* FADE */
	uint32_t level;       /* BUS */
	uint8_t channels, loop, bus, policy, then_stop;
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
	void *song;          /* a player, or NULL for a sound */
	const struct tabby_sbx_song_ops *ops;
	uint32_t song_rate;  /* what it goes back with */
	uint32_t bank;       /* slot */
	uint32_t rate;       /* the sound's own */
	uint32_t hz, volume, left, right;
	uint32_t reason;
	uint16_t generation;
	uint8_t state;       /* ENDING: the audio half has been told to end it */
	uint8_t priority;
	uint8_t bus;
	uint8_t sound_loops; /* the sound's own setting */
	uint8_t loop;
	uint8_t set_pending, fade_pending, stop_pending;
	uint8_t back_pending; /* the player has to go back to the audio half, whatever the state */
	uint8_t fade_stop;
	uint32_t fade_volume, fade_ms; /* for a fade that's pending */
};

struct app_bank {
	const uint8_t *data;
	const uint8_t *entries; /* SbxPcmSounds or songs; both begin with the name */
	size_t stride;
	const struct tabby_sbx_song_ops *ops; /* NULL for a "pcm" bank */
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

/* A level from 0 to ONE going from one value to another in a straight line */
struct line {
	uint32_t from, to;
	uint64_t t, len;            /* it's there when t is len */
};

struct audio_voice {
	tabby_sfx_voice_id id;
	void *song;                 /* a player, or NULL for a sound in the pool */
	const struct tabby_sbx_song_ops *ops;
	struct tabby_gain_ramp ramp; /* a song's gains */
	uint32_t gain_l, gain_r;
	uint32_t song_rate, start;
	uint32_t bank;
	struct line volume, left, right, bus_level, bank_level;
	uint32_t segment;           /* frames left of the one it's in */
	uint32_t list_index;
	uint8_t active, bus;
	uint8_t moving;             /* a line isn't at its end, or a segment isn't */
	uint8_t heard;              /* some of it has been mixed */
	uint8_t then_end;           /* it ends when its volume gets there, */
	uint8_t reason;             /* and this is why */
	uint8_t released;           /* its bank is gone, so it doesn't loop again */
	uint8_t tail;               /* the app's half has already counted it out */
	uint8_t repeats;            /* a song's loop setting */
	uint8_t fresh;              /* the player hasn't rendered yet */
	uint8_t over;               /* the song came to its end */
	uint8_t away;               /* the app's half has the player */
	uint8_t end_back;           /* it ends when the player is back */
};

struct backend {
	SbxAudio base;
	struct tabby_sfx_allocator a;
	uint32_t max_voices, max_songs, max_banks, num_slots;
	uint32_t max_song_rate;
	uint32_t pool_voices;       /* max_voices, and room for some that are fading out after a stop */

	struct command_ring commands;
	tabby_event_ring *events;

	/* the app's thread */
	struct app_voice *voices;
	uint32_t *free_slots;       /* a stack */
	uint32_t num_free;
	uint32_t *ended;            /* a circular queue of slots to report */
	uint32_t ended_first, num_ended;
	uint32_t live[2];           /* voices in VOICE_LIVE: sounds, songs */
	struct app_bank *banks;
	uint64_t next_age;
	int32_t bus_level[NUM_BUSES];
	uint8_t bus_pending[NUM_BUSES];
	int pending;                /* something is marked as pending */
	SbxHostEventFn host_event;
	void *host_user;

	tabby_atomic_u32 song_rate; /* the mixing rate, for the players play makes; written by render */

	/* the audio thread */
	tabby_sfx *pool;
	struct audio_voice *playing;
	uint32_t *list;             /* the active ones */
	uint32_t num_active, num_moving;
	uint32_t num_songs;         /* of the active ones */
	uint32_t audio_bus[NUM_BUSES];
	uint32_t rate;              /* the device's */
	uint32_t repeat, decimate;  /* for rates the pool doesn't have */
	uint32_t held;              /* times the last frame is still to be written */
	uint32_t skip;              /* frames to drop before the next one written */
	int32_t last[2];
	int32_t acc[MIX_FRAMES * 2];
	int32_t song_acc[MIX_FRAMES * 2];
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

/* the audio half's level for one of the app's, 0 to 1024 */
static uint32_t level_of(int32_t x)
{
	return (uint32_t)clamp(x, 0, LEVEL_ONE) * (ONE / LEVEL_ONE);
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

static uint32_t *live_count(struct backend *b, const struct app_voice *v)
{
	return &b->live[v->song != NULL];
}

/* Takes in the voices the audio half has ended, which frame() reports, and
 * the songs it can't change the rate of. */
static void collect(struct backend *b)
{
	struct tabby_event ev;

	while (tabby_event_ring_pop(b->events, &ev)) {
		struct app_voice *v = &b->voices[ev.id];

		if (ev.type == EVENT_SONG_RATE) {
			v->song_rate = v->ops->set(v->song, ev.detail, v->loop, b->max_song_rate, &b->a, 0) ? ev.detail : 0;
			v->back_pending = 1;
			b->pending = 1;
			continue;
		}
		if (v->state == VOICE_LIVE)
			--*live_count(b, v);
		v->state = VOICE_ENDED;
		v->reason = ev.detail;
		v->set_pending = v->fade_pending = v->stop_pending = 0;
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
	c.volume = v->volume;
	c.left = v->left;
	c.right = v->right;
	c.bus = v->bus;
	c.loop = v->loop;
	return push(b, &c);
}

static int send_fade(struct backend *b, uint32_t slot)
{
	const struct app_voice *v = &b->voices[slot];
	struct command c;

	memset(&c, 0, sizeof(c));
	c.type = CMD_FADE;
	c.slot = slot;
	c.volume = v->fade_volume;
	c.fade_ms = v->fade_ms;
	c.then_stop = v->fade_stop;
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
	--*live_count(b, &b->voices[slot]);
	return 1;
}

static int send_back(struct backend *b, uint32_t slot)
{
	struct command c;

	memset(&c, 0, sizeof(c));
	c.type = CMD_SONG_BACK;
	c.slot = slot;
	c.rate = b->voices[slot].song_rate;
	return push(b, &c);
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
				--*live_count(b, &b->voices[i]);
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
	c.level = level_of(b->bus_level[bus]);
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

		if (v->back_pending) {
			if (!send_back(b, i))
				return 0;
			v->back_pending = 0;
		}
		if (v->state != VOICE_LIVE) {
			v->set_pending = v->fade_pending = v->stop_pending = 0;
		} else if (v->stop_pending) {
			if (!send_stop(b, i))
				return 0;
			v->set_pending = v->fade_pending = v->stop_pending = 0;
		} else {
			/* a set drops the fade before it, so a fade that waits
			 * came after the set */
			if (v->set_pending && !send_set(b, i))
				return 0;
			v->set_pending = 0;
			if (v->fade_pending && !send_fade(b, i))
				return 0;
			v->fade_pending = 0;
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

static SbxId entry_name(const struct app_bank *k, uint32_t n)
{
	return *(const SbxId *)(const void *)(k->entries + n * k->stride);
}

/* where a name is in a bank's index, or the empty place where it would go */
static uint32_t index_find(const struct app_bank *k, SbxId name)
{
	uint32_t i = ((name * 2654435769u) >> 7) & k->index_mask;

	while (k->index[i] && entry_name(k, k->index[i] - 1) != name)
		i = (i + 1) & k->index_mask;
	return i;
}

/* an SbxPcmSound or a song, or NULL */
static const void *bank_entry(const struct app_bank *k, SbxId name)
{
	const uint32_t n = k->index[index_find(k, name)];

	return n ? k->entries + (n - 1) * k->stride : NULL;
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

/* What tabby_sbx_songs_part() gave */
static SbxResult check_song_bank(const void *data, size_t size)
{
	const struct tabby_sbx_song_bank *h = data;

	if (!data || ((uintptr_t)data & (sizeof(void *) - 1)) || size != sizeof(*h) || h->magic != TABBY_SBX_SONGS_MAGIC
		|| h->version != TABBY_SBX_SONGS_VERSION)
		return SBX_ERR_INVALID_ARG;
	return SBX_OK;
}

static SbxResult sbx_bank_load(SbxAudio *a, SbxId kind, const SbxAudioPart *parts, uint32_t count, SbxBank *out)
{
	struct backend *b = (struct backend *)a;
	const int songs = kind == name_id("mod");
	struct app_bank *k;
	uint32_t slot, n = 2, i;
	SbxResult r;

	if (out)
		*out = 0;
	if (!out)
		return SBX_ERR_INVALID_ARG;
	if (kind != name_id("pcm") && !songs)
		return SBX_ERR_UNSUPPORTED;
	if (!parts || count != 1 || parts[0].role != kind)
		return SBX_ERR_INVALID_ARG;
	r = songs ? check_song_bank(parts[0].data, parts[0].size) : check_pcm_bank(parts[0].data, parts[0].size);
	if (r != SBX_OK)
		return r;

	for (slot = 0; slot < b->max_banks && b->banks[slot].used; slot++)
		;
	if (slot == b->max_banks)
		return SBX_ERR_FULL;
	k = &b->banks[slot];
	k->data = parts[0].data;
	if (songs) {
		const struct tabby_sbx_song_bank *h = parts[0].data;

		k->entries = h->songs;
		k->stride = h->stride;
		k->ops = h->ops;
		count = h->count;
	} else {
		k->entries = k->data + sizeof(SbxPcmBank);
		k->stride = sizeof(SbxPcmSound);
		k->ops = NULL;
		count = ((const SbxPcmBank *)parts[0].data)->count;
	}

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
		const uint32_t at = index_find(k, entry_name(k, i));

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
	const int32_t pan = clamp(p->pan, -LEVEL_ONE, LEVEL_ONE);

	v->volume = level_of(p->volume);
	v->left = level_of(LEVEL_ONE - (pan > 0 ? pan : 0));
	v->right = level_of(LEVEL_ONE + (pan < 0 ? pan : 0));
	v->hz = pitched(v->rate, p->pitch);
	v->priority = p->priority;
	v->bus = p->bus;
	v->loop = p->loop ? p->loop == LOOP_REPEAT : v->sound_loops;
}

static SbxResult sbx_play(SbxAudio *a, SbxBank bank, SbxId sound, const SbxVoiceParams *params, SbxVoice *out)
{
	struct backend *b = (struct backend *)a;
	struct app_bank *k = NULL;
	struct app_voice *v;
	const void *entry = NULL;
	struct command c;
	uint32_t slot, victim = NO_SLOT, start = 0, i;
	int is_song;

	if (out)
		*out = 0;
	SBX_CHECK_STRUCT(params, PARAMS_MIN_SIZE);
	if (params->loop > LOOP_REPEAT)
		return SBX_ERR_INVALID_ARG;
	if (bank) {
		k = bank_get(b, bank);
		entry = k ? bank_entry(k, sound) : NULL;
	} else {
		/* the bank loaded first, if several have the name */
		for (i = 0; i < b->max_banks; i++) {
			struct app_bank *t = &b->banks[i];
			const void *found;

			if (!t->used || t->freed || (k && t->age > k->age))
				continue;
			found = bank_entry(t, sound);
			if (found) {
				k = t;
				entry = found;
			}
		}
	}
	if (!entry)
		return SBX_ERR_NOT_FOUND;
	if (params->positional)
		return SBX_ERR_UNSUPPORTED;
	is_song = k->ops != NULL;
	if (is_song && params->struct_size >= PARAMS_START_SIZE)
		start = params->start;
	if (is_song && start >= ((const struct tabby_sbx_song_head *)entry)->orders)
		return SBX_ERR_INVALID_ARG;

	collect(b);
	if (!flush(b) || !b->num_free)
		return SBX_ERR_FULL;
	/* sounds and songs don't take each other's places */
	if (b->live[is_song] == (is_song ? b->max_songs : b->max_voices)) {
		for (i = 0; i < b->num_slots; i++) {
			const struct app_voice *t = &b->voices[i], *best = &b->voices[victim == NO_SLOT ? i : victim];

			if (t->state == VOICE_LIVE && (t->song != NULL) == is_song && (victim == NO_SLOT
				|| t->priority < best->priority || (t->priority == best->priority && t->age < best->age)))
				victim = i;
		}
		if (b->voices[victim].priority > params->priority)
			return SBX_ERR_FULL;
	}

	slot = b->free_slots[b->num_free - 1];
	v = &b->voices[slot];
	v->bank = (uint32_t)(k - b->banks);
	v->ops = k->ops;
	memset(&c, 0, sizeof(c));
	if (is_song) {
		SbxResult r;

		v->rate = TABBY_SFX_FREQUENCY_MIN; /* unused: a song has no pitch */
		v->sound_loops = 1;
		take_params(v, params);
		c.rate = tabby_load_relaxed(&b->song_rate);
		r = v->ops->open(entry, start, v->loop, c.rate, b->max_song_rate, &b->a, &c.song);
		if (r != SBX_OK)
			return r;
		c.ops = v->ops;
		c.start = start;
	} else {
		const SbxPcmSound *s = entry;

		v->rate = s->rate;
		v->sound_loops = s->loop != 0;
		take_params(v, params);
		c.pcm = (const int16_t *)(const void *)(k->data + s->offset);
		c.frames = s->frames;
		c.rate = s->rate;
		c.channels = s->channels;
		c.loop_start = s->loop ? s->loop_start : 0;
		c.loop_end = s->loop ? s->loop_end : s->frames;
	}
	c.type = CMD_START;
	c.slot = slot;
	c.victim = victim;
	c.bank = v->bank;
	c.hz = v->hz;
	c.volume = v->volume;
	c.left = v->left;
	c.right = v->right;
	c.bus = v->bus;
	c.loop = v->loop;
	v->song = c.song;
	if (!push(b, &c)) {
		if (is_song)
			v->ops->close(v->song);
		v->song = NULL;
		return SBX_ERR_FULL;
	}

	b->num_free--;
	v->state = VOICE_LIVE;
	v->age = b->next_age++;
	v->set_pending = v->fade_pending = v->stop_pending = v->back_pending = 0;
	k->voices++;
	if (victim == NO_SLOT)
		b->live[is_song]++;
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

	if (!v || !params || params->struct_size < PARAMS_MIN_SIZE || params->positional
		|| params->loop > LOOP_REPEAT)
		return;
	take_params(v, params);
	v->fade_pending = 0;
	if (!flush(b) || !send_set(b, (uint32_t)(v - b->voices)))
		v->set_pending = 1, b->pending = 1;
}

static void sbx_fade(SbxAudio *a, SbxVoice voice, int32_t volume, uint32_t ms, uint8_t then_stop)
{
	struct backend *b = (struct backend *)a;
	struct app_voice *v = voice_get(b, voice);

	if (!v)
		return;
	v->fade_volume = level_of(volume);
	v->fade_ms = ms;
	v->fade_stop = then_stop != 0;
	/* an earlier one that still waits is replaced */
	v->fade_pending = 0;
	if (!flush(b) || !send_fade(b, (uint32_t)(v - b->voices)))
		v->fade_pending = 1, b->pending = 1;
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

	b->bus_level[bus] = volume;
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
		if (v->song)
			v->ops->close(v->song);
		v->song = NULL;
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

static uint32_t line_at(const struct line *l, uint64_t t)
{
	if (t >= l->len)
		return l->to;
	return (uint32_t)((int64_t)l->from + ((int64_t)l->to - (int64_t)l->from) * (int64_t)t / (int64_t)l->len);
}

/* From where it is now to `to` over len frames, or at once for 0 */
static void line_to(struct line *l, uint32_t to, uint64_t len)
{
	l->from = line_at(l, l->t);
	l->to = to;
	l->t = 0;
	l->len = len;
}

/* frames of the pool */
static uint64_t ms_frames(const struct backend *b, uint32_t ms)
{
	return (uint64_t)ms * tabby_sfx_rate(b->pool) / 1000;
}

/* How long a change takes: a voice nobody has heard yet takes it at once */
static uint64_t ramp_frames(const struct backend *b, const struct audio_voice *v)
{
	return v->heard ? ms_frames(b, RAMP_MS) : 0;
}

/* The gains `ahead` frames from now, in 2.30. Levels that come from whole
 * numbers of 1024ths multiply without rounding. */
static void voice_gains(const struct audio_voice *v, uint32_t ahead, uint32_t *left, uint32_t *right)
{
	const uint64_t both = ((uint64_t)line_at(&v->bus_level, v->bus_level.t + ahead)
		* line_at(&v->bank_level, v->bank_level.t + ahead)) >> 20;
	const uint64_t volume = line_at(&v->volume, v->volume.t + ahead);

	*left = (uint32_t)((((volume * line_at(&v->left, v->left.t + ahead)) >> 10) * both) >> 20);
	*right = (uint32_t)((((volume * line_at(&v->right, v->right.t + ahead)) >> 10) * both) >> 20);
}

/* One of the voice's lines has changed: a new segment begins with the next
 * frame, from the gains the voice has now */
static void voice_moves(struct backend *b, struct audio_voice *v)
{
	v->segment = 0;
	if (!v->moving)
		b->num_moving++;
	v->moving = 1;
}

/* Whether a voice has come to its own end */
static int voice_over(struct backend *b, const struct audio_voice *v)
{
	return v->song ? v->over : !tabby_sfx_voice_status(b->pool, v->id, NULL);
}

static void voice_set_gains(struct backend *b, struct audio_voice *v, uint32_t left, uint32_t right)
{
	if (!v->song) {
		(void)tabby_sfx_voice_set_gains(b->pool, v->id, left, right);
		return;
	}
	v->gain_l = left;
	v->gain_r = right;
	v->ramp.left = 0;
}

static void voice_ramp_gains(struct backend *b, struct audio_voice *v, uint32_t left, uint32_t right, uint32_t frames)
{
	if (!v->song)
		(void)tabby_sfx_voice_ramp_gains(b->pool, v->id, left, right, frames);
	else if (frames)
		tabby_gain_ramp_begin(&v->ramp, v->gain_l, v->gain_r, left, right, frames);
	else
		voice_set_gains(b, v, left, right);
}

/* A song's player has been given a new rate */
static void song_has_rate(struct audio_voice *v, uint32_t rate)
{
	v->song_rate = rate;
	if (v->fresh)
		v->ops->restart(v->song, v->start);
}

/* Gives a song the mixing rate, if it has another */
static void song_follow(struct backend *b, uint32_t slot)
{
	struct audio_voice *v = &b->playing[slot];
	const uint32_t rate = tabby_sfx_rate(b->pool);

	if (!v->song || v->away || v->song_rate == rate)
		return;
	if (v->ops->set(v->song, rate, v->repeats, b->max_song_rate, &b->a, 1)) {
		song_has_rate(v, rate);
		return;
	}
	v->away = 1;
	(void)tabby_event_post(b->events, EVENT_SONG_RATE, slot, 0, rate, 0);
}

/* Ends a voice if it's still there, and says so */
static void voice_end(struct backend *b, uint32_t slot, uint32_t reason)
{
	struct audio_voice *v = &b->playing[slot];
	const uint32_t last = b->num_active - 1;

	if (!v->active)
		return;
	if (v->tail)
		reason = v->reason;
	if (v->away) {
		if (!v->end_back)
			v->reason = (uint8_t)reason;
		v->end_back = v->tail = 1;
		return;
	}
	/* it may have come to its own end since it was last looked at */
	if (voice_over(b, v))
		reason = SBX_VOICE_FINISHED;
	if (v->song)
		b->num_songs--;
	else
		(void)tabby_sfx_voice_free(b->pool, v->id);
	if (v->moving)
		b->num_moving--;
	v->active = 0;
	b->list[v->list_index] = b->list[last];
	b->playing[b->list[last]].list_index = v->list_index;
	b->num_active = last;
	(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, slot, 0, reason, 0);
}

/* Ends a voice after a short fade, unless there's nothing to fade. The app's
 * half has counted it out already, so it's cut short if the pool needs its
 * place. */
static void voice_tail(struct backend *b, uint32_t slot, uint32_t reason)
{
	struct audio_voice *v = &b->playing[slot];

	if (!v->active || v->tail)
		return;
	if (!v->heard || v->away) {
		voice_end(b, slot, reason);
		return;
	}
	v->tail = v->then_end = 1;
	v->reason = (uint8_t)reason;
	line_to(&v->volume, 0, ramp_frames(b, v));
	voice_moves(b, v);
}

/* Puts a sound in the pool. Returns 0, with its end reported, if there's
 * nothing to play. */
static int start_sound(struct backend *b, struct audio_voice *v, const struct command *c)
{
	tabby_sfx_sound_id sound;
	uint32_t i;

	if (!c->frames) {
		(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, c->slot, 0, SBX_VOICE_FINISHED, 0);
		return 0;
	}
	/* the app's half leaves room for this voice among those that aren't
	 * tails, so when the pool is full there is one: the furthest along goes */
	if (b->num_active - b->num_songs == b->pool_voices) {
		uint32_t oldest = NO_SLOT;

		for (i = 0; i < b->num_active; i++) {
			const struct audio_voice *t = &b->playing[b->list[i]];

			if (!t->song && t->tail && (oldest == NO_SLOT || t->volume.t > b->playing[oldest].volume.t))
				oldest = b->list[i];
		}
		if (oldest != NO_SLOT)
			voice_end(b, oldest, SBX_VOICE_STOPPED);
	}
	/* The bank was checked, so these work. The sound goes with its voice. */
	if (tabby_sfx_sound_from_pcm(b->pool, c->pcm, c->frames, 16, c->channels, c->rate, 0, &sound) != TABBY_SFX_OK
		|| tabby_sfx_sound_set_loop(b->pool, sound, c->loop_start, c->loop_end) != TABBY_SFX_OK
		|| tabby_sfx_voice_create(b->pool, sound, &v->id) != TABBY_SFX_OK) {
		(void)tabby_event_post(b->events, TABBY_EVENT_VOICE_ENDED, c->slot, 0, SBX_VOICE_STOPPED, 0);
		return 0;
	}
	(void)tabby_sfx_sound_free(b->pool, sound);
	(void)tabby_sfx_voice_set_frequency(b->pool, v->id, c->hz);
	return 1;
}

static void voice_start(struct backend *b, const struct command *c)
{
	struct audio_voice *v = &b->playing[c->slot];
	uint32_t left, right;

	if (c->victim != NO_SLOT)
		voice_tail(b, c->victim, SBX_VOICE_STOLEN);
	v->song = c->song;
	if (!v->song && !start_sound(b, v, c))
		return;
	v->ops = c->ops;
	v->song_rate = c->rate;
	v->start = c->start;
	v->fresh = 1;
	v->repeats = c->loop;
	v->ramp.left = 0;
	v->bank = c->bank;
	v->bus = c->bus;
	line_to(&v->volume, c->volume, 0);
	line_to(&v->left, c->left, 0);
	line_to(&v->right, c->right, 0);
	line_to(&v->bus_level, b->audio_bus[c->bus], 0);
	line_to(&v->bank_level, ONE, 0);
	v->segment = 0;
	v->moving = v->heard = v->then_end = v->released = v->tail = 0;
	v->over = v->away = v->end_back = 0;
	v->active = 1;
	v->list_index = b->num_active;
	b->list[b->num_active++] = c->slot;
	voice_gains(v, 0, &left, &right);
	voice_set_gains(b, v, left, right);
	if (v->song) {
		b->num_songs++;
		song_follow(b, c->slot);
	} else {
		(void)tabby_sfx_voice_play(b->pool, v->id, c->loop);
	}
}

/* A fade over no time takes as long as any other change */
static void voice_fade(struct backend *b, struct audio_voice *v, const struct command *c)
{
	line_to(&v->volume, c->then_stop && !c->fade_ms ? 0 : c->volume,
		c->fade_ms ? ms_frames(b, c->fade_ms) : ramp_frames(b, v));
	v->then_end = c->then_stop;
	v->reason = SBX_VOICE_STOPPED;
	voice_moves(b, v);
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
			line_to(&v->bank_level, 0, fade);
			voice_moves(b, v);
		} else if (v->song) {
			/* it has no end to play to */
			line_to(&v->bank_level, 0, ms_frames(b, LET_FINISH_MS));
			voice_moves(b, v);
		} else {
			v->released = 1;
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
			/* a voice that ended by itself can still get one */
			if (!v->active || v->tail)
				break;
			if (v->song) {
				/* at the rate it has, so this can't fail; one that's away
				 * gets it when it's back */
				if (!v->away && v->repeats != c->loop)
					(void)v->ops->set(v->song, v->song_rate, c->loop, b->max_song_rate, &b->a, 0);
				v->repeats = c->loop;
			} else {
				(void)tabby_sfx_voice_set_frequency(b->pool, v->id, c->hz);
				/* on a voice that's playing this only changes whether it loops */
				(void)tabby_sfx_voice_play(b->pool, v->id, c->loop && !v->released);
			}
			v->bus = c->bus;
			v->then_end = 0;
			line_to(&v->volume, c->volume, ramp_frames(b, v));
			line_to(&v->left, c->left, ramp_frames(b, v));
			line_to(&v->right, c->right, ramp_frames(b, v));
			line_to(&v->bus_level, b->audio_bus[c->bus], ramp_frames(b, v));
			voice_moves(b, v);
			break;
		case CMD_FADE:
			if (v->active && !v->tail)
				voice_fade(b, v, c);
			break;
		case CMD_STOP:
			voice_tail(b, c->slot, SBX_VOICE_STOPPED);
			break;
		case CMD_RELEASE:
			bank_release(b, c);
			break;
		case CMD_SONG_BACK:
			v->away = 0;
			if (v->end_back || !c->rate) {
				voice_end(b, c->slot, v->end_back ? v->reason : SBX_VOICE_STOPPED);
				break;
			}
			song_has_rate(v, c->rate);
			(void)v->ops->set(v->song, v->song_rate, v->repeats, b->max_song_rate, &b->a, 0);
			/* the output may have changed again */
			song_follow(b, c->slot);
			break;
		case CMD_BUS:
			b->audio_bus[c->bus] = c->level;
			for (i = 0; i < b->num_active; i++) {
				v = &b->playing[b->list[i]];
				if (v->bus != c->bus)
					continue;
				line_to(&v->bus_level, c->level, ramp_frames(b, v));
				voice_moves(b, v);
			}
			break;
		}
	}
	tabby_store_release(&r->tail, tail);
}

/* Follows the device's rate. Past the pool's highest rate each frame is
 * written several times, and below its lowest one in several is. */
static void take_rate(struct backend *b, uint32_t rate)
{
	const uint32_t old = tabby_sfx_rate(b->pool);
	uint32_t now, i;

	if (rate == b->rate)
		return;
	b->rate = rate;
	b->repeat = rate > TABBY_SFX_RATE_MAX ? (rate - 1) / TABBY_SFX_RATE_MAX + 1 : 1;
	b->decimate = rate < TABBY_SFX_RATE_MIN ? (TABBY_SFX_RATE_MIN - 1) / rate + 1 : 1;
	b->held = b->skip = 0;
	(void)tabby_sfx_set_rate(b->pool, rate / b->repeat * b->decimate);

	/* what's left of a fade takes as long as it would have */
	now = tabby_sfx_rate(b->pool);
	tabby_store_relaxed(&b->song_rate, now);
	for (i = 0; i < b->num_active && now != old; i++) {
		struct audio_voice *v = &b->playing[b->list[i]];
		struct line *l[5];
		int k;

		song_follow(b, b->list[i]);
		if (!v->moving)
			continue;
		l[0] = &v->volume;
		l[1] = &v->left;
		l[2] = &v->right;
		l[3] = &v->bus_level;
		l[4] = &v->bank_level;
		for (k = 0; k < 5; k++)
			line_to(l[k], l[k]->to, (l[k]->len - l[k]->t) * now / old);
		v->segment = 0;
	}
}

/* The frames from now to where a line ends, if that's sooner than n */
static uint32_t line_ends(const struct line *l, uint32_t n)
{
	return l->t < l->len && l->len - l->t < n ? (uint32_t)(l->len - l->t) : n;
}

static void line_step(struct line *l, uint32_t n)
{
	l->t = TABBY_MIN(l->t + n, l->len);
}

/* Starts a segment for a voice that needs one and returns how long it still
 * is */
static uint32_t voice_segment(struct backend *b, struct audio_voice *v)
{
	uint32_t n = SEGMENT, left, right;

	if (v->segment)
		return v->segment;
	n = line_ends(&v->volume, n);
	n = line_ends(&v->left, n);
	n = line_ends(&v->right, n);
	n = line_ends(&v->bus_level, n);
	n = line_ends(&v->bank_level, n);
	if (!v->heard) {
		voice_gains(v, 0, &left, &right);
		voice_set_gains(b, v, left, right);
	}
	voice_gains(v, n, &left, &right);
	voice_ramp_gains(b, v, left, right, n);
	v->segment = n;
	return n;
}

static int line_done(const struct line *l)
{
	return l->t == l->len;
}

/* n frames of a moving voice have been mixed, up to its segment's end */
static void voice_step(struct backend *b, uint32_t slot, uint32_t n)
{
	struct audio_voice *v = &b->playing[slot];

	line_step(&v->volume, n);
	line_step(&v->left, n);
	line_step(&v->right, n);
	line_step(&v->bus_level, n);
	line_step(&v->bank_level, n);
	v->segment -= n;
	if (v->segment)
		return;
	/* ending at a volume that can be heard would click */
	if (v->then_end && line_done(&v->volume) && v->volume.to) {
		line_to(&v->volume, 0, ms_frames(b, RAMP_MS));
		return;
	}
	if ((v->then_end && line_done(&v->volume)) || (line_done(&v->bank_level) && !v->bank_level.to)) {
		voice_end(b, slot, v->then_end && line_done(&v->volume) ? v->reason : SBX_VOICE_STOPPED);
		return;
	}
	if (line_done(&v->volume) && line_done(&v->left) && line_done(&v->right) && line_done(&v->bus_level)
		&& line_done(&v->bank_level)) {
		v->moving = 0;
		b->num_moving--;
	}
}

static int32_t scale(int32_t x, uint32_t gain)
{
	return (int32_t)(((int64_t)x * gain + (TABBY_SFX_GAIN_ONE >> 1)) >> 30);
}

/* Adds n frames of a song to acc. At full volume that's what the player
 * gives, untouched. */
static void song_mix(struct backend *b, struct audio_voice *v, int32_t *acc, uint32_t n)
{
	int32_t *part = b->song_acc;
	uint32_t got = 0, i;

	if (!v->away && !v->over) {
		v->fresh = 0;
		if (!v->ramp.left && v->gain_l == TABBY_SFX_GAIN_ONE && v->gain_r == TABBY_SFX_GAIN_ONE) {
			v->over = v->ops->render(v->song, acc, n) < n;
			return;
		}
		memset(part, 0, n * 2 * sizeof(*part));
		got = v->ops->render(v->song, part, n);
		v->over = got < n;
	}
	for (i = 0; i < got || (i < n && v->ramp.left); i++) {
		if (v->ramp.left)
			tabby_gain_ramp_next(&v->ramp, &v->gain_l, &v->gain_r);
		if (i < got) {
			acc[2 * i] += scale(part[2 * i], v->gain_l);
			acc[2 * i + 1] += scale(part[2 * i + 1], v->gain_r);
		}
	}
}

/* Mixes n frames of the pool and the songs into acc, in pieces that end where a voice's
 * segment does */
static void mix_some(struct backend *b, uint32_t n)
{
	int32_t *acc = b->acc;
	uint32_t i;

	memset(acc, 0, n * 2 * sizeof(*acc));
	while (n) {
		uint32_t part = n;

		for (i = 0; b->num_moving && i < b->num_active; i++) {
			struct audio_voice *v = &b->playing[b->list[i]];

			if (v->moving)
				part = TABBY_MIN(part, voice_segment(b, v));
		}
		(void)tabby_sfx_mix_s32(b->pool, acc, part);
		for (i = 0; b->num_songs && i < b->num_active; i++)
			if (b->playing[b->list[i]].song)
				song_mix(b, &b->playing[b->list[i]], acc, part);
		for (i = b->num_active; b->num_moving && i-- > 0; )
			if (b->playing[b->list[i]].moving)
				voice_step(b, b->list[i], part);
		acc += part * 2;
		n -= part;
	}
	for (i = 0; i < b->num_active; i++)
		b->playing[b->list[i]].heard = 1;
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

		if (voice_over(b, &b->playing[slot]))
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
	.fade = sbx_fade,
};

void tabby_sbx_options_default(struct tabby_sbx_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->max_voices = 64;
	opt->max_banks = 32;
	opt->max_commands = 1024;
	opt->max_songs = 4;
	opt->max_song_rate = 48000;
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
		|| o.max_commands < 16 || o.max_commands > 65536 || o.max_songs < 1 || o.max_songs > 64
		|| o.max_song_rate < TABBY_SFX_RATE_MIN || o.max_song_rate > TABBY_SFX_RATE_MAX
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
	b->max_songs = o.max_songs;
	b->max_song_rate = o.max_song_rate;
	b->num_slots = (o.max_voices + o.max_songs) * SLOTS_PER_VOICE;
	b->commands.mask = n - 1;
	b->commands.slots = zalloc(&a, n, sizeof(*b->commands.slots));
	b->voices = zalloc(&a, b->num_slots, sizeof(*b->voices));
	b->free_slots = zalloc(&a, b->num_slots, sizeof(*b->free_slots));
	b->ended = zalloc(&a, b->num_slots, sizeof(*b->ended));
	b->banks = zalloc(&a, b->max_banks, sizeof(*b->banks));
	b->playing = zalloc(&a, b->num_slots, sizeof(*b->playing));
	b->pool_voices = b->max_voices + b->max_voices / 4 + 4;
	b->list = zalloc(&a, b->num_slots, sizeof(*b->list));

	tabby_sfx_options_default(&pool);
	pool.max_sounds = pool.max_voices = b->pool_voices;
	pool.allocator = &a;
	b->rate = pool.rate;
	b->repeat = b->decimate = 1;
	tabby_store_relaxed(&b->song_rate, pool.rate);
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
		b->audio_bus[i] = ONE;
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
	for (i = 0; b->voices && i < b->num_slots; i++)
		if (b->voices[i].song)
			b->voices[i].ops->close(b->voices[i].song);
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
	zfree(&a, b->list, b->num_slots * sizeof(*b->list));
	zfree(&a, b, sizeof(*b));
}
