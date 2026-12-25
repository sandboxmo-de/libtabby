/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Cases for the Sandbox sound back end (ports/sandbox).
 *
 *   sbx-test [case...]
 *
 * With no arguments every case runs; otherwise only the named ones. Built
 * with SBT_THREADS, "threads" renders on a second thread (pthreads). Built
 * together with the library's sources and TABBY_ATOMIC_HOOK, "interrupts"
 * renders in the middle of the app's calls. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SBT_THREADS
#include <pthread.h>
#endif

#include "tabby/decode.h"
#include "tabby/player.h"
#include "tabby-sbx.h"
#include "../decode/decode-vectors.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
			return 0; \
		} \
	} while (0)

#define RATE 48000
#define RAMP 240 /* 5 ms, what a change takes */

static uint32_t rnd(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

/* FNV-1a, written out from its definition */
static SbxId id_of(const char *name)
{
	uint32_t h = 0x811c9dc5u;

	while (*name) {
		h ^= (unsigned char)*name++;
		h *= 0x01000193u;
	}
	return h;
}

/* ------------------------------------------------------------------------ */
/* banks */

struct sound {
	const char *name;
	uint32_t frames, rate;
	int channels, loop;
	uint32_t loop_start, loop_end;
	int value;     /* every sample, or 0 for noise */
};

/* a bank's memory, from malloc so that a read past it or after its end shows up */
static void *make_bank(const struct sound *s, uint32_t count, size_t *size)
{
	size_t at = sizeof(SbxPcmBank) + count * sizeof(SbxPcmSound), n = at;
	SbxPcmBank *h;
	SbxPcmSound *e;
	uint32_t i, seed = 4242;
	char *d;

	for (i = 0; i < count; i++)
		n += (size_t)s[i].frames * (size_t)s[i].channels * 2;
	d = calloc(1, n);
	h = (SbxPcmBank *)(void *)d;
	h->magic = SBX_PCM_BANK_MAGIC;
	h->version = SBX_PCM_BANK_VERSION;
	h->count = count;
	e = (SbxPcmSound *)(void *)(h + 1);
	for (i = 0; i < count; i++) {
		int16_t *p = (int16_t *)(void *)(d + at);
		uint32_t k;

		e[i].name = id_of(s[i].name);
		e[i].offset = (uint32_t)at;
		e[i].frames = s[i].frames;
		e[i].rate = s[i].rate;
		e[i].channels = (uint8_t)s[i].channels;
		e[i].loop = (uint8_t)s[i].loop;
		e[i].loop_start = s[i].loop_start;
		e[i].loop_end = s[i].loop_end;
		for (k = 0; k < s[i].frames * (uint32_t)s[i].channels; k++)
			p[k] = (int16_t)(s[i].value ? s[i].value : (int)(rnd(&seed) & 0x3fff) - 0x2000);
		at += (size_t)s[i].frames * (size_t)s[i].channels * 2;
	}
	*size = n;
	return d;
}

static const int16_t *samples_of(const void *bank, uint32_t sound)
{
	const SbxPcmSound *e = (const SbxPcmSound *)(const void *)((const char *)bank + sizeof(SbxPcmBank));

	return (const int16_t *)(const void *)((const char *)bank + e[sound].offset);
}

static SbxResult load(SbxAudio *a, const void *data, size_t size, SbxBank *out)
{
	SbxAudioPart part;

	part.role = id_of("pcm");
	part.data = data;
	part.size = size;
	return a->vt->bank_load(a, id_of("pcm"), &part, 1, out);
}

static SbxVoiceParams params(int volume, int pan)
{
	SbxVoiceParams p;

	memset(&p, 0, sizeof(p));
	p.struct_size = sizeof(p);
	p.volume = volume;
	p.pan = pan;
	return p;
}

/* what was reported */
struct seen {
	uint32_t kind;    /* 1 a voice, 2 a bank */
	uint32_t id;
	SbxVoiceEnd reason;
};

static struct seen seen[4096];
static uint32_t num_seen;

static int host_calls;

static SbxReply on_event(void *user, SbxEvent *ev)
{
	*(int *)user += 1;
	if (ev->struct_size != sizeof(*ev) || ev->from || ev->to || num_seen == ARRAY_SIZE(seen))
		abort();
	if (ev->type == SBX_EV_VOICE_ENDED) {
		seen[num_seen].kind = 1;
		seen[num_seen].id = ev->data.voice_ended.voice;
		seen[num_seen].reason = (SbxVoiceEnd)ev->data.voice_ended.reason;
	} else if (ev->type == SBX_EV_BANK_IDLE) {
		seen[num_seen].kind = 2;
		seen[num_seen].id = (uint32_t)ev->data.i[0];
	} else {
		abort();
	}
	num_seen++;
	return 1;
}

static SbxAudio *make_with(uint32_t voices, uint32_t commands, SbxHostEventFn fn, void *user)
{
	struct tabby_sbx_options o;
	SbxAudio *a;

	tabby_sbx_options_default(&o);
	o.max_voices = voices;
	o.max_commands = commands;
	o.host_event = fn;
	o.host_user = user;
	if (tabby_sbx_create(&a, &o) != SBX_OK)
		abort();
	num_seen = 0;
	return a;
}

static SbxAudio *make(uint32_t voices, uint32_t commands)
{
	return make_with(voices, commands, on_event, &host_calls);
}

static int16_t out[20000 * 2];

static void render(SbxAudio *a, uint32_t frames)
{
	a->vt->render(a, out, frames, 2, RATE);
}

static int is_seen(uint32_t i, uint32_t kind, uint32_t id, SbxVoiceEnd reason)
{
	return i < num_seen && seen[i].kind == kind && seen[i].id == id && (kind == 2 || seen[i].reason == reason);
}

/* ------------------------------------------------------------------------ */

static int test_load(void)
{
	static const struct sound s[] = {
		{ "one", 100, 22050, 1, 0, 0, 0, 0 },
		{ "two", 50, 44100, 2, 1, 10, 50, 0 },
	};
	const SbxId pcm = id_of("pcm");
	SbxAudio *a = make(4, 64);
	SbxAudioPart part[2];
	SbxPcmBank *h;
	SbxPcmSound *e;
	SbxVoice v;
	SbxBank b, banks[40];
	SbxVoiceParams p = params(1024, 0);
	size_t size;
	char *d = make_bank(s, 2, &size), *copy = malloc(size + 4);
	uint32_t i;

	/* the hash of a name, against values known from elsewhere */
	CHECK(id_of("") == 0x811c9dc5u && id_of("a") == 0xe40c292cu && id_of("foobar") == 0xbf9cf968u);

	part[0].role = pcm;
	part[0].data = d;
	part[0].size = size;
	part[1] = part[0];
	CHECK(a->vt->bank_load(a, pcm, part, 1, &b) == SBX_OK && b);
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);
	CHECK(a->vt->bank_load(a, id_of("it"), part, 1, &b) == SBX_ERR_UNSUPPORTED && !b);
	CHECK(a->vt->bank_load(a, pcm, part, 1, NULL) == SBX_ERR_INVALID_ARG);
	CHECK(a->vt->bank_load(a, pcm, NULL, 1, &b) == SBX_ERR_INVALID_ARG);
	CHECK(a->vt->bank_load(a, pcm, part, 0, &b) == SBX_ERR_INVALID_ARG);
	CHECK(a->vt->bank_load(a, pcm, part, 2, &b) == SBX_ERR_INVALID_ARG);
	part[0].role = id_of("sbk");
	CHECK(a->vt->bank_load(a, pcm, part, 1, &b) == SBX_ERR_INVALID_ARG);
	part[0].role = 0;
	CHECK(a->vt->bank_load(a, pcm, part, 1, &b) == SBX_ERR_INVALID_ARG);
	CHECK(load(a, NULL, size, &b) == SBX_ERR_INVALID_ARG);

	/* cut anywhere, the last sound doesn't fit any more */
	for (i = 0; i < size; i++)
		CHECK(load(a, d, i, &b) == SBX_ERR_INVALID_ARG && !b);
	memcpy(copy + 2, d, size);
	CHECK(load(a, copy + 2, size, &b) == SBX_ERR_INVALID_ARG);

	h = (SbxPcmBank *)(void *)copy;
	e = (SbxPcmSound *)(void *)(h + 1);
#define BAD(field, value, result) \
	do { \
		memcpy(copy, d, size); \
		field = value; \
		CHECK(load(a, copy, size, &b) == result && !b); \
	} while (0)
	BAD(h->magic, 0x5350434Du, SBX_ERR_INVALID_ARG);
	BAD(h->version, 2, SBX_ERR_INVALID_ARG);
	BAD(h->count, 0xffffffffu, SBX_ERR_INVALID_ARG);
	BAD(e[0].channels, 0, SBX_ERR_INVALID_ARG);
	BAD(e[0].channels, 3, SBX_ERR_INVALID_ARG);
	BAD(e[0].rate, 0, SBX_ERR_INVALID_ARG);
	BAD(e[0].offset, e[0].offset + 1, SBX_ERR_INVALID_ARG);
	BAD(e[0].offset, 0xfffffffeu, SBX_ERR_INVALID_ARG);
	BAD(e[0].frames, 0xffffffffu, SBX_ERR_INVALID_ARG);
	BAD(e[1].loop_start, 50, SBX_ERR_INVALID_ARG);
	BAD(e[1].loop_end, 51, SBX_ERR_INVALID_ARG);
	BAD(e[0].rate, 99, SBX_ERR_UNSUPPORTED);
	BAD(e[0].rate, 200001, SBX_ERR_UNSUPPORTED);
#undef BAD
	/* a sound that doesn't loop can have anything in its loop fields */
	memcpy(copy, d, size);
	e[0].loop_start = 7;
	e[0].loop_end = 0xffffffffu;
	CHECK(load(a, copy, size, &b) == SBX_OK);
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);

	/* no sounds at all */
	h->count = 0;
	CHECK(load(a, copy, sizeof(*h), &b) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("one"), &p, &v) == SBX_ERR_NOT_FOUND && !v);
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);

	/* freed banks keep their place until frame has reported them */
	a->vt->frame(a);
	CHECK(num_seen == 3);
	for (i = 0; i < 32; i++)
		CHECK(load(a, d, size, &banks[i]) == SBX_OK);
	CHECK(load(a, d, size, &b) == SBX_ERR_FULL);
	a->vt->bank_free(a, banks[5], SBX_BANK_LET_FINISH, 0);
	CHECK(load(a, d, size, &b) == SBX_ERR_FULL);
	a->vt->frame(a);
	CHECK(load(a, d, size, &b) == SBX_OK && b != banks[5]);
	tabby_sbx_destroy(a);
	free(d);
	free(copy);
	return 1;
}

static int test_names(void)
{
	static const struct sound s1[] = { { "a", 50, RATE, 1, 0, 0, 0, 100 }, { "b", 50, RATE, 1, 0, 0, 0, 200 },
		{ "a", 50, RATE, 1, 0, 0, 0, 999 } };
	static const struct sound s2[] = { { "b", 50, RATE, 1, 0, 0, 0, 300 }, { "c", 50, RATE, 1, 0, 0, 0, 400 } };
	static struct sound many[1000];
	static char names[1000][8];
	SbxAudio *a = make(4, 64);
	size_t n1, n2, n3;
	void *d1 = make_bank(s1, 3, &n1), *d2 = make_bank(s2, 2, &n2), *d3;
	SbxVoiceParams p = params(1024, 0);
	SbxBank b1, b2, b3;
	SbxVoice v = 77;
	int i;

#define HEARS(bank, name, level) \
	do { \
		CHECK(a->vt->play(a, bank, id_of(name), &p, &v) == SBX_OK && v); \
		render(a, 60); \
		CHECK(out[0] == level && out[1] == level && out[99] == level && !out[100]); \
		a->vt->frame(a); \
	} while (0)

	CHECK(a->vt->play(a, 0, id_of("a"), &p, &v) == SBX_ERR_NOT_FOUND && !v);
	CHECK(load(a, d1, n1, &b1) == SBX_OK && load(a, d2, n2, &b2) == SBX_OK);
	HEARS(b1, "a", 100);
	HEARS(b1, "b", 200);
	HEARS(b2, "b", 300);
	HEARS(0, "b", 200);
	HEARS(0, "c", 400);
	/* a missing name changes nothing */
	num_seen = 0;
	v = 77;
	CHECK(a->vt->play(a, b1, id_of("c"), &p, &v) == SBX_ERR_NOT_FOUND && !v);
	CHECK(a->vt->play(a, 0, id_of("d"), &p, &v) == SBX_ERR_NOT_FOUND);
	CHECK(a->vt->play(a, 12345, id_of("a"), &p, &v) == SBX_ERR_NOT_FOUND);
	render(a, 100);
	for (i = 0; i < 200; i++)
		CHECK(!out[i]);
	a->vt->frame(a);
	CHECK(!num_seen);
	/* a freed bank isn't searched, and a bank loaded in its place comes last */
	a->vt->bank_free(a, b1, SBX_BANK_STOP, 0);
	CHECK(a->vt->play(a, b1, id_of("a"), &p, &v) == SBX_ERR_NOT_FOUND);
	HEARS(0, "b", 300);
	CHECK(load(a, d1, n1, &b1) == SBX_OK);
	HEARS(0, "b", 300);
	HEARS(0, "a", 100);
	/* nowhere to put the handle */
	CHECK(a->vt->play(a, b1, id_of("a"), &p, NULL) == SBX_OK);
	render(a, 10);
	CHECK(out[0] == 100);

	for (i = 0; i < 1000; i++) {
		snprintf(names[i], sizeof(names[i]), "s%d", i);
		many[i].name = names[i];
		many[i].frames = 1;
		many[i].rate = RATE;
		many[i].channels = 1;
		many[i].value = i + 1;
	}
	d3 = make_bank(many, 1000, &n3);
	CHECK(load(a, d3, n3, &b3) == SBX_OK);
	render(a, 100);
	for (i = 0; i < 1000; i++) {
		CHECK(a->vt->play(a, i & 1 ? b3 : 0, id_of(names[i]), &p, &v) == SBX_OK);
		render(a, 2);
		CHECK(out[0] == i + 1 && !out[2]);
		a->vt->frame(a);
	}
#undef HEARS
	tabby_sbx_destroy(a);
	free(d1);
	free(d2);
	free(d3);
	return 1;
}

/* the level a sample of 16384 comes out at, for one side */
static double side(int volume, int pan, int bus, int right)
{
	const double far = 1.0 - (right ? (pan < 0 ? -pan : 0) : (pan > 0 ? pan : 0)) / 1024.0;

	return 16384.0 * volume / 1024 * far * bus / 1024;
}

static int test_volume_pan(void)
{
	static const struct sound s[] = { { "level", 100000, RATE, 1, 1, 0, 100000, 16384 } };
	static const int volumes[] = { 0, 1, 100, 256, 512, 1000, 1024 }, pans[] = { -1024, -512, -1, 0, 3, 700, 1024 },
		buses[] = { 1024, 512, 0, 33 };
	SbxAudio *a = make(4, 64);
	size_t n, i, k, m;
	void *d = make_bank(s, 1, &n);
	SbxVoiceParams p;
	SbxBank b;
	SbxVoice v;

	CHECK(load(a, d, n, &b) == SBX_OK);
	p = params(1024, 0);
	p.bus = 7;
	CHECK(a->vt->play(a, b, id_of("level"), &p, &v) == SBX_OK);
	for (i = 0; i < ARRAY_SIZE(volumes); i++)
		for (k = 0; k < ARRAY_SIZE(pans); k++)
			for (m = 0; m < ARRAY_SIZE(buses); m++) {
				p.volume = volumes[i];
				p.pan = pans[k];
				a->vt->set(a, v, &p);
				a->vt->set_bus_volume(a, 7, buses[m]);
				a->vt->set_bus_volume(a, 0, 5);
				render(a, RAMP);
				render(a, 10);
				CHECK(fabs(out[0] - side(volumes[i], pans[k], buses[m], 0)) <= 0.5);
				CHECK(fabs(out[1] - side(volumes[i], pans[k], buses[m], 1)) <= 0.5);
				CHECK(out[18] == out[0] && out[19] == out[1]);
			}
	/* outside the ranges */
	a->vt->set_bus_volume(a, 7, 5000);
	p.volume = 99999;
	p.pan = -99999;
	a->vt->set(a, v, &p);
	render(a, RAMP);
	render(a, 1);
	CHECK(out[0] == 16384 && out[1] == 0);
	p.volume = -1;
	a->vt->set(a, v, &p);
	render(a, RAMP);
	render(a, 1);
	CHECK(out[0] == 0 && out[1] == 0);
	a->vt->set_bus_volume(a, 7, -3);
	p.volume = 1024;
	a->vt->set(a, v, &p);
	render(a, RAMP);
	CHECK(out[2 * RAMP - 2] == 0);

	/* a set that isn't one leaves the voice alone, and so does a positional one */
	a->vt->set_bus_volume(a, 7, 1024);
	p = params(512, 0);
	p.bus = 7;
	a->vt->set(a, v, &p);
	a->vt->set(a, v, NULL);
	p.volume = 1;
	p.struct_size = 4;
	a->vt->set(a, v, &p);
	p.struct_size = sizeof(p);
	p.positional = 1;
	a->vt->set(a, v, &p);
	a->vt->set(a, v + 1, &p);
	a->vt->set(a, 0, &p);
	render(a, RAMP);
	render(a, 1);
	CHECK(out[0] == 8192);

	/* four at full level clip */
	p = params(1024, 0);
	for (i = 0; i < 3; i++)
		CHECK(a->vt->play(a, b, id_of("level"), &p, NULL) == SBX_OK);
	a->vt->set_bus_volume(a, 0, 1024);
	render(a, RAMP);
	render(a, 1);
	CHECK(out[0] == 32767 && out[1] == 32767);
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

/* A change is a straight line over 5 ms, however render is called, and
 * nothing steps by more than its share */
static int test_ramps(void)
{
	static const struct sound s[] = { { "level", 1000, RATE, 1, 1, 0, 1000, 16000 }, { "zero", 100, RATE, 1, 1, 0, 1, 16000 } };
	static int16_t whole[1200 * 2];
	size_t n;
	void *d = make_bank(s, 2, &n);
	int blocks, i;

	for (blocks = 0; blocks < 2; blocks++) {
		SbxAudio *a = make(2, 64);
		SbxVoiceParams p = params(1024, 0);
		uint32_t seed = 21, done, k;
		SbxBank b;
		SbxVoice v, w;

		CHECK(load(a, d, n, &b) == SBX_OK);
		/* what's set before the first render counts from the first frame */
		CHECK(a->vt->play(a, b, id_of("level"), &p, &v) == SBX_OK);
		p.volume = 512;
		a->vt->set(a, v, &p);
		a->vt->set_bus_volume(a, 0, 512);
		render(a, 100);
		for (i = 0; i < 200; i++)
			CHECK(out[i] == 4000);
		a->vt->set_bus_volume(a, 0, 1024);
		render(a, RAMP);
		for (i = 0; i < RAMP; i++)
			CHECK(fabs(out[2 * i] - (4000 + 4000.0 * (i + 1) / RAMP)) <= 1.5);

		/* volume and pan together, and another change half way through */
		p.volume = 1024;
		p.pan = 1024;
		a->vt->set(a, v, &p);
		render(a, RAMP / 2);
		p.volume = 0;
		a->vt->set(a, v, &p);
		for (done = 0; done < 1200; done += k) {
			k = blocks ? 1 + rnd(&seed) % 70 : 1200;
			k = k < 1200 - done ? k : 1200 - done;
			a->vt->render(a, out + 2 * done, k, 2, RATE);
		}
		if (!blocks)
			memcpy(whole, out, sizeof(whole));
		CHECK(!memcmp(whole, out, sizeof(whole)));
		CHECK(fabs(out[0] - 6000.0) <= 150 && fabs(out[1] - 12000.0) <= 150);
		for (i = 1; i < 1200; i++)
			CHECK(out[2 * i] <= out[2 * i - 2] && out[2 * i - 2] - out[2 * i] <= 60 && out[2 * i - 1] - out[2 * i + 1] <= 60);
		CHECK(!out[2 * RAMP]);

		/* a stopped voice goes the same way, and is reported once it's gone */
		p = params(1024, 0);
		a->vt->set(a, v, &p);
		render(a, RAMP);
		a->vt->stop(a, v);
		num_seen = 0;
		render(a, RAMP - 1);
		a->vt->frame(a);
		CHECK(!num_seen && fabs(out[0] - 16000.0) <= 70 && fabs(out[2 * (RAMP / 2)] - 8000.0) <= 70 && out[2 * RAMP - 4] <= 70);
		render(a, 2);
		a->vt->frame(a);
		CHECK(num_seen == 1 && is_seen(0, 1, v, SBX_VOICE_STOPPED) && !out[2]);

		/* one that nobody heard is just gone */
		CHECK(a->vt->play(a, b, id_of("level"), &p, &v) == SBX_OK);
		a->vt->stop(a, v);
		render(a, 1);
		a->vt->frame(a);
		CHECK(num_seen == 2 && !out[0]);

		/* more stops and plays than the pool has room for: every voice that
		 * should be heard is, and the ends are all reported */
		for (i = 0; i < 40; i++) {
			CHECK(a->vt->play(a, b, id_of("zero"), &p, &v) == SBX_OK && a->vt->play(a, b, id_of("zero"), &p, &w) == SBX_OK);
			render(a, 1);
			CHECK(out[0] == 32000 || i);
			a->vt->stop(a, v);
			a->vt->stop(a, w);
			a->vt->frame(a);
		}
		render(a, RAMP);
		a->vt->frame(a);
		CHECK(num_seen == 82);

		/* the time a change takes is the same when the rate changes during it */
		CHECK(a->vt->play(a, b, id_of("level"), &p, &v) == SBX_OK);
		render(a, 1);
		p.volume = 0;
		a->vt->set(a, v, &p);
		render(a, RAMP / 2);
		a->vt->render(a, out, RAMP, 2, 2 * RATE);
		CHECK(out[2 * RAMP - 4] > 0 && out[2 * RAMP - 4] < 100 && out[2 * RAMP - 2] == 0);
		CHECK(fabs(out[0] - 8000.0) <= 70);
		tabby_sbx_destroy(a);
	}
	free(d);
	return 1;
}

static int test_params(void)
{
	static const struct sound s[] = { { "x", 500, 22050, 2, 0, 0, 0, 0 } };
	SbxAudio *a = make(4, 64);
	size_t n;
	void *d = make_bank(s, 1, &n);
	const int16_t *pcm = samples_of(d, 0);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;
	SbxVoice v = 9;
	int i;

	CHECK(load(a, d, n, &b) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("x"), NULL, &v) == SBX_ERR_INVALID_ARG && !v);
	p.struct_size = 8;
	CHECK(a->vt->play(a, b, id_of("x"), &p, &v) == SBX_ERR_STRUCT_SIZE && !v);
	p.struct_size = sizeof(p);
	p.positional = 1;
	CHECK(a->vt->play(a, b, id_of("x"), &p, &v) == SBX_ERR_UNSUPPORTED && !v);
	CHECK(a->vt->call(a, id_of("anything"), NULL, 0) == SBX_ERR_UNSUPPORTED);
	CHECK(a->vt->struct_size == sizeof(SbxAudioVt));
#if SBX_HAS_3D
	{
		SbxMat4 m;

		memset(&m, 0, sizeof(m));
		a->vt->set_listener(a, &m);
	}
#endif
	/* only volume and pan set: the sound as it is, at its own pitch */
	p = params(1024, 0);
	CHECK(a->vt->play(a, b, id_of("x"), &p, &v) == SBX_OK);
	a->vt->render(a, out, 600, 2, 22050);
	for (i = 0; i < 1000; i++)
		CHECK(out[i] == pcm[i]);
	for (; i < 1200; i++)
		CHECK(!out[i]);
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

/* how many frames a sound of 24000 lasts */
static int test_pitch(void)
{
	static const struct sound s[] = { { "x", 24000, 24000, 1, 0, 0, 0, 1000 }, { "low", 100, 100, 1, 0, 0, 0, 1000 },
		{ "high", 60000, 200000, 1, 0, 0, 0, 1000 } };
	static const int cents[] = { 0, 1200, -1200, 700, -700, 1, -1, 50, 1199, 2400, 3500, -2350 };
	SbxAudio *a = make(4, 64);
	size_t n, i;
	void *d = make_bank(s, 3, &n);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;

	CHECK(load(a, d, n, &b) == SBX_OK);
	for (i = 0; i < ARRAY_SIZE(cents); i++) {
		const double want = 24000 / (24000 * pow(2, cents[i] / 1200.0) / RATE);
		uint32_t frames = 0;

		p.pitch = cents[i];
		CHECK(a->vt->play(a, b, id_of("x"), &p, NULL) == SBX_OK);
		do {
			render(a, 1000);
			frames += 1000;
			a->vt->frame(a);
		} while (out[1998]);
		while (frames && !out[2 * ((frames - 1) % 1000)])
			if (!(--frames % 1000))
				break;
		/* half a Hz of rounding, and the frame it ends on */
		CHECK(fabs(frames - want) <= want * 0.5 / (24000 * pow(2, cents[i] / 1200.0)) + 2);
	}
	/* further than the pool goes, both ways */
	p.pitch = INT32_MIN;
	CHECK(a->vt->play(a, b, id_of("high"), &p, NULL) == SBX_OK);
	p.pitch = INT32_MAX;
	CHECK(a->vt->play(a, b, id_of("low"), &p, NULL) == SBX_OK);
	render(a, 100);
	CHECK(out[0] == 2000 && out[198] == 1000);
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

static int test_loop(void)
{
	static const struct sound s[] = { { "x", 100, RATE, 1, 1, 30, 70, 0 } };
	SbxAudio *a = make(4, 64);
	size_t n;
	void *d = make_bank(s, 1, &n);
	const int16_t *pcm = samples_of(d, 0);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;
	SbxVoice v;
	int i, at = 0, looping = 1;

	CHECK(load(a, d, n, &b) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("x"), &p, &v) == SBX_OK);
	render(a, 1010);
	for (i = 0; i < 1010; i++) {
		CHECK(out[2 * i] == pcm[at]);
		if (++at == 70)
			at = 30;
	}
	/* let go of, it plays on through the loop's end to the end of its data */
	a->vt->bank_free(a, b, SBX_BANK_LET_FINISH, 0);
	a->vt->frame(a);
	CHECK(!num_seen);
	render(a, 200);
	for (i = 0; i < 200; i++) {
		CHECK(out[2 * i] == (looping ? pcm[at] : 0));
		if (looping && ++at == 100)
			looping = 0;
	}
	CHECK(!num_seen);
	a->vt->frame(a);
	CHECK(num_seen == 2 && is_seen(0, 1, v, SBX_VOICE_FINISHED) && is_seen(1, 2, b, 0));
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

/* the setting in the parameters, and a set that changes it */
static int test_loop_param(void)
{
	static const struct sound s[] = { { "once", 100, RATE, 1, 0, 0, 0, 0 }, { "loop", 100, RATE, 1, 1, 30, 70, 0 },
		{ "tail", 400, RATE, 1, 1, 0, 1, 500 } };
	SbxAudio *a = make(4, 64);
	size_t n;
	void *d = make_bank(s, 3, &n);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;
	SbxVoice v;
	int sound, loop, i;

	CHECK(load(a, d, n, &b) == SBX_OK);
	for (sound = 0; sound < 2; sound++)
		for (loop = 0; loop < 3; loop++) {
			const int16_t *pcm = samples_of(d, (uint32_t)sound);
			const int repeats = loop == 2 || (!loop && sound), first = sound ? 30 : 0, last = repeats && sound ? 70 : 100;
			int at = 0;

			p.loop = (uint8_t)loop;
			CHECK(a->vt->play(a, b, id_of(s[sound].name), &p, &v) == SBX_OK);
			render(a, 1000);
			for (i = 0; i < 1000; i++) {
				CHECK(out[2 * i] == (at < 0 ? 0 : pcm[at]));
				if (at >= 0 && ++at == last)
					at = repeats ? first : -1;
			}
			a->vt->stop(a, v);
			render(a, RAMP + 1);
			a->vt->frame(a);
		}
	p.loop = 3;
	CHECK(a->vt->play(a, b, id_of("once"), &p, &v) == SBX_ERR_INVALID_ARG && !v);

	/* parameters from before there was more than the reserved byte */
	p.loop = 0;
	p.struct_size = (uint32_t)offsetof(SbxVoiceParams, loop) + 1;
	CHECK(a->vt->play(a, b, id_of("once"), &p, &v) == SBX_OK);
	p.struct_size--;
	CHECK(a->vt->play(a, b, id_of("once"), &p, &v) == SBX_ERR_STRUCT_SIZE);
	p.struct_size = sizeof(p);
	render(a, 200);
	a->vt->frame(a);

	/* a set turns the loop off and on, from past the loop too */
	num_seen = 0;
	CHECK(a->vt->play(a, b, id_of("tail"), &p, &v) == SBX_OK);
	render(a, 1000);
	CHECK(out[1998] == 500);
	p.loop = 1;
	a->vt->set(a, v, &p);
	render(a, 300);
	p.loop = 9;
	a->vt->set(a, v, &p);
	render(a, 50);
	CHECK(out[98] == 500);
	p.loop = 2;
	a->vt->set(a, v, &p);
	render(a, 5000);
	CHECK(out[9998] == 500);
	/* but not once the bank is let go of */
	a->vt->bank_free(a, b, SBX_BANK_LET_FINISH, 0);
	a->vt->set(a, v, &p);
	render(a, 500);
	a->vt->frame(a);
	CHECK(num_seen == 2 && is_seen(0, 1, v, SBX_VOICE_FINISHED) && is_seen(1, 2, b, 0));
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

static int test_fade(void)
{
	static const struct sound s[] = { { "level", 1000, RATE, 1, 1, 0, 1000, 16000 }, { "short", 100, RATE, 1, 0, 0, 0, 16000 } };
	SbxAudio *a = make(4, 16);
	size_t n;
	void *d = make_bank(s, 2, &n);
	SbxVoiceParams p = params(0, 0);
	const SbxId level = id_of("level");
	SbxBank b;
	SbxVoice v;
	int i;

	CHECK(a->vt->struct_size == sizeof(SbxAudioVt) && a->vt->fade);
	CHECK(load(a, d, n, &b) == SBX_OK);
	/* in: played at 0 and then faded, from the first frame */
	CHECK(a->vt->play(a, b, level, &p, &v) == SBX_OK);
	a->vt->fade(a, v, 1024, 100, 0);
	render(a, 6000);
	for (i = 0; i < 4800; i++)
		CHECK(fabs(out[2 * i] - 16000.0 * (i + 1) / 4800) <= 1.5);
	CHECK(out[9600] == 16000 && out[11998] == 16000);
	/* half way down another one takes over from where it is */
	a->vt->fade(a, v, 0, 100, 1);
	render(a, 2400);
	a->vt->fade(a, v, 1024, 50, 0);
	render(a, 3000);
	for (i = 0; i < 2400; i++)
		CHECK(fabs(out[2 * i] - (8000 + 8000.0 * (i + 1) / 2400)) <= 1.5);
	CHECK(out[5998] == 16000);
	/* a set ends a fade and its stop */
	a->vt->fade(a, v, 0, 100, 1);
	render(a, 2400);
	p.volume = 256;
	a->vt->set(a, v, &p);
	render(a, 9000);
	CHECK(fabs(out[2 * (RAMP / 2)] - 6000.0) <= 50 && out[2 * RAMP] == 4000 && out[17998] == 4000);
	a->vt->frame(a);
	CHECK(!num_seen);
	/* pan and bus go on beside it */
	a->vt->fade(a, v, 1024, 100, 0);
	a->vt->set_bus_volume(a, 0, 512);
	render(a, 4801);
	CHECK(out[9600] == 8000 && fabs(out[4800] - 8000 * 0.625) <= 5);
	a->vt->set_bus_volume(a, 0, 1024);
	render(a, RAMP);
	/* out, and the voice is gone */
	a->vt->fade(a, v, -5, 100, 1);
	render(a, 4799);
	a->vt->frame(a);
	CHECK(!num_seen);
	render(a, 2);
	a->vt->frame(a);
	CHECK(!out[2] && num_seen == 1 && is_seen(0, 1, v, SBX_VOICE_STOPPED));
	a->vt->fade(a, v, 1024, 100, 1);

	/* no time: at the next render, as softly as a stop */
	p.volume = 1024;
	CHECK(a->vt->play(a, b, level, &p, &v) == SBX_OK);
	render(a, 10);
	a->vt->fade(a, v, 512, 0, 0);
	render(a, RAMP + 1);
	CHECK(out[0] < 16000 && out[0] > 15900 && out[2 * RAMP] == 8000);
	a->vt->fade(a, v, 512, 0, 1);
	render(a, RAMP + 1);
	a->vt->frame(a);
	CHECK(!out[2 * RAMP] && num_seen == 2 && is_seen(1, 1, v, SBX_VOICE_STOPPED));
	/* ending at a volume that isn't 0 doesn't click either */
	CHECK(a->vt->play(a, b, level, &p, &v) == SBX_OK);
	a->vt->fade(a, v, 512, 10, 1);
	render(a, 1000);
	a->vt->frame(a);
	for (i = 1; i < 1000; i++)
		CHECK(out[2 * i - 2] - out[2 * i] <= 40);
	CHECK(fabs(out[2 * 479] - 8000.0) <= 2 && !out[2 * (480 + RAMP)] && num_seen == 3);

	/* a sound that ends first is finished; the rate changes in the middle */
	CHECK(a->vt->play(a, b, id_of("short"), &p, &v) == SBX_OK);
	a->vt->fade(a, v, 0, 1000, 1);
	render(a, 200);
	a->vt->frame(a);
	CHECK(num_seen == 4 && is_seen(3, 1, v, SBX_VOICE_FINISHED));
	CHECK(a->vt->play(a, b, level, &p, &v) == SBX_OK);
	a->vt->fade(a, v, 0, 100, 1);
	render(a, 2400);
	a->vt->render(a, out, 1200, 2, RATE / 2);
	CHECK(fabs(out[0] - 8000.0) <= 10 && out[2 * 1195] && out[2 * 1195] < 40);
	a->vt->frame(a);
	CHECK(num_seen == 5);

	/* with the queue full, the last word counts: a fade after a set, a set
	 * after a fade */
	CHECK(a->vt->play(a, b, level, &p, &v) == SBX_OK);
	for (i = 0; i < 20; i++)
		a->vt->set(a, v, &p);
	a->vt->fade(a, v, 0, 10, 1);
	a->vt->fade(a, v, 512, 10, 0);
	render(a, 1);
	a->vt->frame(a);
	render(a, 1000);
	CHECK(out[1998] == 8000);
	for (i = 0; i < 20; i++)
		a->vt->fade(a, v, 0, 10, 1);
	a->vt->set(a, v, &p);
	render(a, 1);
	a->vt->frame(a);
	render(a, 1000);
	a->vt->frame(a);
	CHECK(out[1998] == 16000 && num_seen == 5);
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

static int test_release(void)
{
	static const struct sound s[] = { { "loop", 1000, RATE, 1, 1, 0, 1000, 10000 }, { "short", 300, RATE, 1, 0, 0, 0, 1 } };
	SbxAudio *a = make(8, 64);
	size_t n;
	void *d = make_bank(s, 2, &n);
	SbxVoiceParams p = params(1024, 0), half = params(512, 0);
	SbxBank b;
	SbxVoice v, w, x;
	int i, blocks;

	/* stop: nothing more is heard, but the memory is only free once frame says so */
	CHECK(load(a, d, n, &b) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("loop"), &p, &v) == SBX_OK);
	render(a, 100);
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);
	a->vt->frame(a);
	CHECK(!num_seen);
	render(a, 100);
	CHECK(!out[0] && !num_seen);
	a->vt->frame(a);
	CHECK(num_seen == 2 && is_seen(0, 1, v, SBX_VOICE_STOPPED) && is_seen(1, 2, b, 0));
	a->vt->frame(a);
	CHECK(num_seen == 2);

	/* a bank nothing plays from is idle at the next frame, whether render runs or not */
	num_seen = 0;
	CHECK(load(a, d, n, &b) == SBX_OK);
	a->vt->bank_free(a, b, SBX_BANK_FADE, 1000);
	CHECK(!num_seen);
	a->vt->frame(a);
	CHECK(num_seen == 1 && is_seen(0, 2, b, 0));

	/* fade: in a line to nothing, the same however render is called */
	for (blocks = 0; blocks < 2; blocks++) {
		static int16_t first[2000 * 2];
		uint32_t done = 0, seed = 3;

		num_seen = 0;
		CHECK(load(a, d, n, &b) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("loop"), &p, &v) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("loop"), &half, &w) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("short"), &p, &x) == SBX_OK);
		a->vt->bank_free(a, b, SBX_BANK_FADE, 1000);
		CHECK(a->vt->play(a, b, id_of("loop"), &p, NULL) == SBX_ERR_NOT_FOUND);
		if (!blocks) {
			render(a, 2000);
			memcpy(first, out, sizeof(first));
		}
		while (blocks && done < 2000) {
			uint32_t k = 1 + rnd(&seed) % 150;

			k = k < 2000 - done ? k : 2000 - done;
			a->vt->render(a, out + 2 * done, k, 2, RATE);
			done += k;
		}
		CHECK(!memcmp(first, out, sizeof(first)));
		for (i = 0; i < 1000; i++)
			CHECK(fabs(out[2 * i] - 15000.0 * (999 - i) / 1000 - (i < 300)) <= 2);
		for (; i < 2000; i++)
			CHECK(!out[2 * i]);
		a->vt->frame(a);
		CHECK(num_seen == 4 && is_seen(3, 2, b, 0));
		for (i = 0; i < 3; i++)
			CHECK(seen[i].id == x ? is_seen((uint32_t)i, 1, x, SBX_VOICE_FINISHED)
				: seen[i].id == v ? is_seen((uint32_t)i, 1, v, SBX_VOICE_STOPPED) : is_seen((uint32_t)i, 1, w, SBX_VOICE_STOPPED));
	}

	/* a fade over nothing is a stop, and so is a policy that isn't one */
	for (i = 0; i < 2; i++) {
		num_seen = 0;
		CHECK(load(a, d, n, &b) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("loop"), &p, &v) == SBX_OK);
		a->vt->bank_free(a, b, i ? 200 : SBX_BANK_FADE, 0);
		render(a, 1);
		CHECK(!out[0]);
		a->vt->frame(a);
		CHECK(num_seen == 2 && is_seen(0, 1, v, SBX_VOICE_STOPPED));
	}
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

static int test_steal(void)
{
	static const struct sound s[] = { { "loop", 1000, RATE, 1, 1, 0, 1000, 1000 } };
	SbxAudio *a = make(3, 64);
	size_t n;
	void *d = make_bank(s, 1, &n);
	SbxVoiceParams p = params(1024, 0);
	const SbxId loop = id_of("loop");
	SbxBank b;
	SbxVoice v[8];
	int i;

	CHECK(load(a, d, n, &b) == SBX_OK);
	p.priority = 5;
	CHECK(a->vt->play(a, b, loop, &p, &v[0]) == SBX_OK);
	p.priority = 2;
	CHECK(a->vt->play(a, b, loop, &p, &v[1]) == SBX_OK);
	CHECK(a->vt->play(a, b, loop, &p, &v[2]) == SBX_OK);
	/* below every voice: nothing happens */
	p.priority = 1;
	CHECK(a->vt->play(a, b, loop, &p, &v[3]) == SBX_ERR_FULL && !v[3]);
	render(a, RAMP);
	render(a, 10);
	a->vt->frame(a);
	CHECK(out[0] == 3000 && !num_seen);
	/* an equal one takes the oldest of the lowest */
	p.priority = 2;
	CHECK(a->vt->play(a, b, loop, &p, &v[3]) == SBX_OK);
	CHECK(!num_seen);
	render(a, RAMP);
	render(a, 10);
	a->vt->frame(a);
	CHECK(out[0] == 3000 && num_seen == 1 && is_seen(0, 1, v[1], SBX_VOICE_STOLEN));
	/* set changes the priority */
	p.priority = 0;
	a->vt->set(a, v[0], &p);
	CHECK(a->vt->play(a, b, loop, &p, &v[4]) == SBX_OK);
	render(a, RAMP);
	a->vt->frame(a);
	CHECK(num_seen == 2 && is_seen(1, 1, v[0], SBX_VOICE_STOLEN));
	/* a stopped voice makes room at once, and its handle does nothing more */
	a->vt->stop(a, v[2]);
	a->vt->stop(a, v[2]);
	a->vt->set(a, v[2], &p);
	CHECK(a->vt->play(a, b, loop, &p, &v[5]) == SBX_OK);
	render(a, RAMP);
	render(a, 10);
	a->vt->frame(a);
	CHECK(out[0] == 3000 && num_seen == 3 && is_seen(2, 1, v[2], SBX_VOICE_STOPPED));
	/* so does a voice whose bank is stopped */
	a->vt->bank_free(a, b, SBX_BANK_STOP, 0);
	CHECK(load(a, d, n, &b) == SBX_OK);
	for (i = 0; i < 3; i++)
		CHECK(a->vt->play(a, b, loop, &p, &v[i]) == SBX_OK);
	render(a, RAMP);
	render(a, 10);
	a->vt->frame(a);
	CHECK(out[0] == 3000 && num_seen == 7 && seen[6].kind == 2);
	for (i = 3; i < 6; i++)
		CHECK(seen[i].kind == 1 && seen[i].reason == SBX_VOICE_STOPPED);
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

/* With render not running, commands pile up: play fails, and nothing else
 * gets lost */
static int test_full(void)
{
	static const struct sound s[] = { { "loop", 1000, RATE, 1, 1, 0, 1000, 16000 }, { "none", 0, RATE, 1, 0, 0, 0, 0 } };
	SbxAudio *a = make(8, 16);
	size_t n;
	void *d = make_bank(s, 2, &n);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b, c;
	SbxVoice v[3], w;
	int i;

	CHECK(load(a, d, n, &b) == SBX_OK && load(a, d, n, &c) == SBX_OK);
	for (i = 0; i < 2; i++)
		CHECK(a->vt->play(a, b, id_of("loop"), &p, &v[i]) == SBX_OK);
	CHECK(a->vt->play(a, c, id_of("loop"), &p, &v[2]) == SBX_OK);
	for (i = 0; i < 30; i++) {
		p.volume = i;
		a->vt->set(a, v[0], &p);
	}
	CHECK(a->vt->play(a, b, id_of("loop"), &p, &w) == SBX_ERR_FULL && !w);
	a->vt->stop(a, v[1]);
	a->vt->bank_free(a, c, SBX_BANK_STOP, 0);
	a->vt->set_bus_volume(a, 0, 512);
	p.volume = 256;
	a->vt->set(a, v[0], &p);
	a->vt->frame(a);
	CHECK(!num_seen);
	render(a, 10);
	a->vt->frame(a);
	render(a, RAMP);
	render(a, 10);
	CHECK(out[0] == 2000 && out[19] == 2000);
	a->vt->frame(a);
	CHECK(num_seen == 3 && is_seen(0, 1, v[2], SBX_VOICE_STOPPED) && is_seen(1, 1, v[1], SBX_VOICE_STOPPED)
		&& is_seen(2, 2, c, 0));

	/* a sound of no frames ends as soon as it starts */
	num_seen = 0;
	CHECK(a->vt->play(a, b, id_of("none"), &p, &w) == SBX_OK);
	render(a, 0);
	a->vt->frame(a);
	CHECK(num_seen == 1 && is_seen(0, 1, w, SBX_VOICE_FINISHED));

	/* sounds queued while no device is there: the last ones are heard when it is */
	num_seen = 0;
	p.volume = 1024;
	for (i = 0; a->vt->play(a, b, id_of("loop"), &p, &w) == SBX_OK; i++)
		a->vt->frame(a);
	CHECK(i == 16);
	render(a, RAMP);
	a->vt->frame(a);
	CHECK(out[0] == 32767 && num_seen == 9);
	tabby_sbx_destroy(a);

	/* A voice stopped by hand while its bank's stop still waits ends once and
	 * makes room for one voice, not two */
	a = make(8, 16);
	p.volume = 1024;
	CHECK(load(a, d, n, &b) == SBX_OK && load(a, d, n, &c) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("loop"), &p, &v[0]) == SBX_OK);
	CHECK(a->vt->play(a, c, id_of("loop"), &p, &v[2]) == SBX_OK);
	for (i = 0; i < 30; i++)
		a->vt->set_bus_volume(a, 1, i);
	a->vt->bank_free(a, c, SBX_BANK_STOP, 0);
	render(a, 1);
	a->vt->stop(a, v[2]);
	p.volume = 1;
	for (i = 0; i < 9; i++)
		CHECK(a->vt->play(a, b, id_of("loop"), &p, NULL) == SBX_OK);
	render(a, RAMP);
	a->vt->frame(a);
	CHECK(num_seen == 4 && is_seen(0, 1, v[2], SBX_VOICE_STOPPED));
	CHECK(is_seen(2, 1, v[0], SBX_VOICE_STOLEN) && seen[1].reason == SBX_VOICE_STOLEN && is_seen(3, 2, c, 0));
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

static int test_formats(void)
{
	static const struct sound s[] = { { "wave", 48000, RATE, 2, 1, 0, 48000, 0 }, { "short", 480, RATE, 1, 0, 0, 0, 1000 } };
	static const uint32_t rates[] = { 1, 800, 3999, 4000, 8000, 11025, 22050, 32000, 44100, 48000, 96000, 192000, 192001,
		384000, 768000, 4000000000u };
	static int16_t big[3000 * 9 + 4];
	SbxAudio *a = make(4, 64);
	size_t n, r;
	void *d = make_bank(s, 2, &n);
	const int16_t *pcm = samples_of(d, 0);
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;
	SbxVoice v;
	uint32_t seed = 11, i, k;
	int t;

	CHECK(load(a, d, n, &b) == SBX_OK);
	CHECK(a->vt->play(a, b, id_of("wave"), &p, &v) == SBX_OK);
	/* mono, stereo and more channels, going on from one to the next */
	for (i = 0, k = 1; k <= 8; k++) {
		uint32_t f;

		memset(big, 0x55, sizeof(big));
		a->vt->render(a, big, 300, k, RATE);
		for (f = 0; f < 300; f++, i++) {
			uint32_t ch;

			if (k == 1)
				CHECK(big[f] == (pcm[2 * i] + pcm[2 * i + 1]) / 2);
			for (ch = 0; k > 1 && ch < k; ch++)
				CHECK(big[f * k + ch] == (ch < 2 ? pcm[2 * i + ch] : 0));
		}
		CHECK(big[300 * k] == 0x5555);
	}
	/* no channels, no rate, nowhere to write */
	a->vt->render(a, big, 100, 0, RATE);
	CHECK(big[0] != 0);
	a->vt->render(a, big, 100, 2, 0);
	for (i = 0; i < 200; i++)
		CHECK(!big[i]);
	a->vt->render(a, NULL, 100, 2, RATE);
	a->vt->render(a, big, 1, 2, RATE);
	CHECK(big[0] == pcm[4800] && big[1] == pcm[4801]);

	/* any mix of rates, channels and sizes fills the buffer and no more */
	for (t = 0; t < 3000; t++) {
		const uint32_t rate = rates[rnd(&seed) % ARRAY_SIZE(rates)], ch = 1 + rnd(&seed) % 8;
		const uint32_t f = rate < 100 ? 1 + rnd(&seed) % 3 : rnd(&seed) % 3000;

		big[f * ch] = 0x5555;
		a->vt->render(a, big, f, ch, rate);
		CHECK(big[f * ch] == 0x5555);
	}
	a->vt->stop(a, v);
	a->vt->render(a, big, 1, 2, RATE);

	/* a hundredth of a second lasts that long at every rate */
	for (r = 1; r < ARRAY_SIZE(rates) - 1; r++) {
		uint32_t heard = 0, done;

		CHECK(a->vt->play(a, b, id_of("short"), &p, NULL) == SBX_OK);
		for (done = 0; done < 9000; done += 90) {
			a->vt->render(a, big, 90, 1, rates[r]);
			for (i = 0; i < 90; i++)
				heard += big[i] != 0;
		}
		CHECK(fabs(heard - rates[r] / 100.0) <= 1 + rates[r] / 192000);
		a->vt->frame(a);
	}
	tabby_sbx_destroy(a);
	free(d);
	return 1;
}

/* ------------------------------------------------------------------------ */

struct counting {
	long live, calls, fail_at;
};

static void *count_alloc(void *user, size_t n)
{
	struct counting *c = user;

	if (++c->calls == c->fail_at)
		return NULL;
	c->live++;
	return malloc(n ? n : 1);
}

static void count_free(void *user, void *p, size_t n)
{
	struct counting *c = user;

	(void)n;
	c->calls++;
	c->live--;
	free(p);
}

static int test_memory(void)
{
	static const struct sound s[] = { { "loop", 1000, RATE, 1, 1, 0, 1000, 100 }, { "short", 30, RATE, 1, 0, 0, 0, 1 } };
	struct counting c = { 0, 0, 0 };
	struct tabby_sfx_allocator al = { count_alloc, count_free, NULL };
	struct tabby_sbx_options o;
	SbxVoiceParams p = params(1024, 0);
	size_t n;
	void *d = make_bank(s, 2, &n);
	SbxAudio *a;
	SbxBank b;
	SbxVoice v;
	long k, calls;
	int i;

	al.user = &c;
	tabby_sbx_options_default(&o);
	o.allocator = &al;
	CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
	calls = c.calls;
	tabby_sbx_destroy(a);
	CHECK(!c.live);
	for (k = 1; k <= calls; k++) {
		c.calls = 0;
		c.fail_at = k;
		CHECK(tabby_sbx_create(&a, &o) == SBX_ERR_NO_MEMORY && !a && !c.live);
	}
	c.fail_at = 0;
	CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
	c.calls = 0;
	c.fail_at = 1;
	CHECK(load(a, d, n, &b) == SBX_ERR_NO_MEMORY && !b);
	CHECK(load(a, d, n, &b) == SBX_OK);
	c.calls = 0;
	for (i = 0; i < 500; i++) {
		CHECK(a->vt->play(a, b, id_of(i & 1 ? "loop" : "short"), &p, &v) == SBX_OK);
		a->vt->set(a, v, &p);
		if (i % 3)
			a->vt->stop(a, v);
		a->vt->set_bus_volume(a, (uint8_t)i, i);
		a->vt->render(a, out, 64, 2, i % 5 ? 48000 : 44100);
		a->vt->frame(a);
	}
	a->vt->bank_free(a, b, SBX_BANK_FADE, 500);
	render(a, 1000);
	CHECK(!c.calls);
	/* destroyed with the bank never reported */
	tabby_sbx_destroy(a);
	CHECK(!c.live);
	tabby_sbx_destroy(NULL);

	CHECK(tabby_sbx_create(NULL, NULL) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_create(&a, NULL) == SBX_OK);
	tabby_sbx_destroy(a);
#define BAD(field, value, result) \
	do { \
		tabby_sbx_options_default(&o); \
		o.field = value; \
		CHECK(tabby_sbx_create(&a, &o) == result && !a); \
	} while (0)
	BAD(size, 0, SBX_ERR_STRUCT_SIZE);
	BAD(max_voices, 0, SBX_ERR_INVALID_ARG);
	BAD(max_voices, 1025, SBX_ERR_INVALID_ARG);
	BAD(max_banks, 0, SBX_ERR_INVALID_ARG);
	BAD(max_banks, 1025, SBX_ERR_INVALID_ARG);
	BAD(max_commands, 15, SBX_ERR_INVALID_ARG);
	BAD(max_commands, 65537, SBX_ERR_INVALID_ARG);
#undef BAD
	free(d);
	return 1;
}

/* ------------------------------------------------------------------------ */
/* files */

/* a mu-law .au of these bytes, or another encoding */
static size_t make_au(uint8_t *f, uint32_t encoding, const uint8_t *d, uint32_t n)
{
	const uint32_t h[6] = { 0x2e736e64, 24, n, encoding, 8000, 1 };
	int i;

	for (i = 0; i < 24; i++)
		f[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
	memcpy(f + 24, d, n);
	return 24 + n;
}

/* a mono 16-bit WAV of 50 frames with a loop from 10 to 39, or without one */
static size_t make_wav(uint8_t *f, uint32_t rate, int channels, int loop)
{
	static const uint8_t smpl[] = { 's', 'm', 'p', 'l', 60, 0, 0, 0 };
	size_t n = 44;
	int i;

	if (tabby_decode_write_wav_header(f, 50, channels, rate) != TABBY_DECODE_OK)
		abort();
	for (i = 0; i < 50 * channels; i++) {
		f[n++] = (uint8_t)(i * 7);
		f[n++] = (uint8_t)i;
	}
	if (loop) {
		memcpy(f + n, smpl, 8);
		memset(f + n + 8, 0, 60);
		f[n + 8 + 28] = 1;
		f[n + 8 + 44] = 10;
		f[n + 8 + 48] = 39;
		n += 68;
	}
	f[4] = (uint8_t)(n - 8);
	f[5] = (uint8_t)((n - 8) >> 8);
	return n;
}

static int test_files(void)
{
	static const uint8_t ulaw[6] = { 0x00, 0x80, 0xff, 0x7f, 0x0f, 0x8f };
	static const int16_t ulaw_pcm[6] = { -32124, 32124, 0, 0, -16764, 16764 };
	static uint8_t wav[1000], au[100], bad[sizeof(tdv_vorbis_stereo)];
	struct counting c = { 0, 0, 0 };
	struct tabby_sfx_allocator al = { count_alloc, count_free, NULL };
	struct { SbxId id; const uint8_t *d; size_t n; int loop; } files[7];
	SbxAudio *a = make(4, 64);
	tabby_sbx_files *f;
	SbxAudioPart part, again;
	const SbxPcmSound *e;
	SbxVoiceParams p = params(1024, 0);
	SbxBank b;
	SbxVoice v;
	size_t wav_n = make_wav(wav, 22050, 1, 1), au_n = make_au(au, 1, ulaw, 6), i, k;
	long calls, fail;
	uint32_t seed = 8;

	files[0].id = 7; files[0].d = tdv_vorbis_stereo; files[0].n = sizeof(tdv_vorbis_stereo); files[0].loop = TABBY_SBX_LOOP_FILE;
	files[1].id = 0; files[1].d = au; files[1].n = au_n; files[1].loop = TABBY_SBX_LOOP_NONE;
	files[2].id = 0xffffffffu; files[2].d = wav; files[2].n = wav_n; files[2].loop = TABBY_SBX_LOOP_FILE;
	files[3].id = 8; files[3].d = wav; files[3].n = wav_n; files[3].loop = TABBY_SBX_LOOP_NONE;
	files[4].id = 9; files[4].d = wav; files[4].n = wav_n; files[4].loop = TABBY_SBX_LOOP_ALL;
	files[5].id = 10; files[5].d = tdv_cbr_mono; files[5].n = sizeof(tdv_cbr_mono); files[5].loop = TABBY_SBX_LOOP_NONE;
	files[6].id = 11; files[6].d = au; files[6].n = au_n; files[6].loop = TABBY_SBX_LOOP_FILE;

	al.user = &c;
	CHECK(tabby_sbx_files_create(NULL, NULL) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_files_create(&f, &al) == SBX_OK);
	for (i = 0; i < ARRAY_SIZE(files); i++) {
		uint8_t other[1000];
		size_t n;

		CHECK(tabby_sbx_files_add(f, files[i].id, files[i].d, files[i].n, files[i].loop) == SBX_OK);
		/* what goes wrong in between must not show in the bank */
		CHECK(tabby_sbx_files_add(f, files[i].id, wav, wav_n, 0) == SBX_ERR_INVALID_ARG);
		CHECK(tabby_sbx_files_add(f, 99, NULL, 5, 0) == SBX_ERR_INVALID_ARG);
		CHECK(tabby_sbx_files_add(f, 99, wav, wav_n, 3) == SBX_ERR_INVALID_ARG);
		CHECK(tabby_sbx_files_add(f, 99, wav, wav_n, -1) == SBX_ERR_INVALID_ARG);
		CHECK(tabby_sbx_files_add(f, 99, wav, 0, 0) != SBX_OK);
		CHECK(tabby_sbx_files_add(f, 99, wav, 30, 0) == SBX_ERR_INVALID_ARG);
		CHECK(tabby_sbx_files_add(f, 99, "just some text, not a sound", 27, 0) == SBX_ERR_UNSUPPORTED);
		n = make_wav(other, 22050, 3, 0);
		CHECK(tabby_sbx_files_add(f, 99, other, n, 0) == SBX_ERR_UNSUPPORTED);
		n = make_wav(other, 200001, 1, 0);
		CHECK(tabby_sbx_files_add(f, 99, other, n, 0) == SBX_ERR_UNSUPPORTED);
		n = make_au(other, 23, ulaw, 6);
		CHECK(tabby_sbx_files_add(f, 99, other, n, 0) == SBX_ERR_UNSUPPORTED);
	}
	CHECK(tabby_sbx_files_part(f, NULL) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_files_part(f, &part) == SBX_OK && tabby_sbx_files_part(f, &again) == SBX_OK);
	CHECK(part.role == id_of("pcm") && part.data == again.data && part.size == again.size);
	CHECK(tabby_sbx_files_add(f, 99, wav, wav_n, 0) == SBX_ERR_BUSY);
	CHECK(((const SbxPcmBank *)part.data)->count == ARRAY_SIZE(files));
	e = (const SbxPcmSound *)(const void *)((const char *)part.data + sizeof(SbxPcmBank));
	for (i = 0; i < ARRAY_SIZE(files); i++) {
		struct tabby_pcm pcm;

		CHECK(tabby_decode(files[i].d, files[i].n, NULL, &pcm) == TABBY_DECODE_OK);
		CHECK(e[i].name == files[i].id && e[i].frames == pcm.frames && e[i].rate == pcm.rate && e[i].channels == pcm.channels);
		CHECK(!memcmp(samples_of(part.data, (uint32_t)i), pcm.s16, pcm.frames * (size_t)pcm.channels * 2));
		tabby_decode_free(&pcm);
	}
	CHECK(!memcmp(samples_of(part.data, 1), ulaw_pcm, sizeof(ulaw_pcm)) && e[1].rate == 8000);
	CHECK(!e[0].loop && !e[1].loop && !e[3].loop && !e[5].loop && !e[6].loop);
	CHECK(e[2].loop && e[2].loop_start == 10 && e[2].loop_end == 40);
	CHECK(e[4].loop && e[4].loop_start == 0 && e[4].loop_end == 50);

	CHECK(a->vt->bank_load(a, id_of("pcm"), &part, 1, &b) == SBX_OK);
	c.calls = 0;
	CHECK(a->vt->play(a, b, 99, &p, &v) == SBX_ERR_NOT_FOUND);
	CHECK(a->vt->play(a, b, 0, &p, &v) == SBX_OK);
	a->vt->render(a, out, 10, 2, 8000);
	for (i = 0; i < 10; i++)
		CHECK(out[2 * i] == (i < 6 ? ulaw_pcm[i] : 0));
	CHECK(a->vt->play(a, b, 0xffffffffu, &p, &v) == SBX_OK);
	a->vt->render(a, out, 200, 2, 22050);
	CHECK(out[2 * 40] == out[2 * 10] && out[2 * 199] == out[2 * 19]);
	CHECK(!c.calls);
	tabby_sbx_destroy(a);
	tabby_sbx_files_destroy(f);
	CHECK(!c.live);

	/* every allocation failing in turn: the file can be added again */
	for (fail = 1, calls = 1; calls; fail++) {
		calls = 0;
		c.calls = 0;
		c.fail_at = fail;
		if (tabby_sbx_files_create(&f, &al) != SBX_OK) {
			CHECK(!f && !c.live);
			calls = 1;
			continue;
		}
		for (i = 0; i < 20; i++) {
			const SbxResult r = tabby_sbx_files_add(f, (SbxId)i, i ? wav : tdv_vorbis_stereo,
				i ? wav_n : sizeof(tdv_vorbis_stereo), 0);

			if (r != SBX_OK) {
				CHECK(r == SBX_ERR_NO_MEMORY);
				calls = 1;
				CHECK(tabby_sbx_files_add(f, (SbxId)i, i ? wav : tdv_vorbis_stereo,
					i ? wav_n : sizeof(tdv_vorbis_stereo), 0) == SBX_OK);
			}
		}
		if (tabby_sbx_files_part(f, &part) != SBX_OK) {
			calls = 1;
			CHECK(tabby_sbx_files_part(f, &part) == SBX_OK);
		}
		CHECK(((const SbxPcmBank *)part.data)->count == 20);
		/* a decoder can do without some of its allocations */
		if (c.calls >= fail)
			calls = 1;
		tabby_sbx_files_destroy(f);
		CHECK(!c.live);
	}
	c.fail_at = 0;

	/* cut and damaged files: an error or a sound, and the part always loads */
	a = make(4, 64);
	CHECK(tabby_sbx_files_create(&f, &al) == SBX_OK);
	for (k = 0; k < 3000; k++) {
		const size_t which = k % 4 == 0 ? 0 : k % 4 == 1 ? 5 : k % 4 == 2 ? 1 : 2;
		const size_t n = files[which].n < sizeof(bad) ? files[which].n : sizeof(bad);
		size_t cut = k & 8 ? n : rnd(&seed) % (n + 1);

		memcpy(bad, files[which].d, n);
		for (i = k & 8 ? 1 + rnd(&seed) % 6 : 0; i; i--)
			bad[rnd(&seed) % (k & 16 && n > 100 ? 100 : n)] = (uint8_t)rnd(&seed);
		(void)tabby_sbx_files_add(f, (SbxId)k, bad, cut, (int)(k % 3));
	}
	CHECK(tabby_sbx_files_part(f, &part) == SBX_OK && ((const SbxPcmBank *)part.data)->count > 500);
	CHECK(a->vt->bank_load(a, id_of("pcm"), &part, 1, &b) == SBX_OK);
	tabby_sbx_destroy(a);
	tabby_sbx_files_destroy(f);
	CHECK(!c.live);
	tabby_sbx_files_destroy(NULL);
	return 1;
}

/* The same sound in blocks of 576 frames at 48000 Hz stereo, the size the
 * Wii's sound thread asks for, as in one go */
static int test_blocks(void)
{
	static const struct sound s[] = { { "a", 9000, 22050, 2, 1, 500, 8000, 0 }, { "b", 9000, 44100, 1, 0, 0, 0, 0 } };
	static int16_t whole[576 * 30 * 2];
	size_t size;
	void *d = make_bank(s, 2, &size);
	int pass, i;

	for (pass = 0; pass < 2; pass++) {
		SbxAudio *a = make(4, 64);
		SbxVoiceParams p = params(900, -300);
		SbxBank b;
		SbxVoice v;

		CHECK(load(a, d, size, &b) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("a"), &p, &v) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("b"), &p, NULL) == SBX_OK);
		render(a, 576);
		a->vt->fade(a, v, 100, 250, 1);
		if (!pass) {
			a->vt->render(a, whole, 576 * 30, 2, RATE);
		} else {
			for (i = 0; i < 30; i++) {
				render(a, 576);
				CHECK(!memcmp(out, whole + i * 576 * 2, 576 * 2 * sizeof(*out)));
			}
		}
		tabby_sbx_destroy(a);
	}
	free(d);
	return 1;
}

/* ------------------------------------------------------------------------ */
/* songs */

#define SONG_ORDERS 5
#define SONG_FRAMES 61440 /* an order, at 48000 Hz: 64 rows of one tick at tempo 125 */

/* A MOD with a loud and a quiet sample, and patterns that differ */
static uint8_t *make_mod(uint32_t seed, size_t *size)
{
	static const uint8_t orders[SONG_ORDERS] = { 0, 1, 2, 1, 0 };
	static const uint16_t periods[8] = { 428, 381, 339, 320, 285, 254, 226, 214 };
	const size_t n = 1084 + 3 * 1024 + 2 * 512;
	uint8_t *d = calloc(1, n), *p = d + 1084;
	int i, c;

	for (i = 0; i < 2; i++) {
		uint8_t *h = d + 20 + 30 * i;

		h[22] = 1;                     /* 256 words, */
		h[25] = (uint8_t)(i ? 30 : 64);
		h[28] = 1;                     /* all of it looped */
	}
	d[950] = SONG_ORDERS;
	d[951] = 127;
	memcpy(d + 952, orders, SONG_ORDERS);
	memcpy(d + 1080, "M.K.", 4);
	for (i = 0; i < 3 * 64; i++)
		for (c = 0; c < 4; c++, p += 4) {
			const uint16_t period = periods[rnd(&seed) & 7];

			if (!(rnd(&seed) & 3)) {
				p[0] = (uint8_t)(period >> 8);
				p[1] = (uint8_t)period;
				p[2] = (uint8_t)((1 + (rnd(&seed) & 1)) << 4);
			}
			if (c == 0 && i % 64 == 0) {
				p[2] = (p[2] & 0xf0) | 0xf;
				p[3] = 1;
			}
		}
	for (i = 0; i < 1024; i++)
		*p++ = (uint8_t)((i & 63) < 20 + (int)(rnd(&seed) & 7) ? 100 : 160);
	*size = n;
	return d;
}

static tabby_sbx_songs *make_songs_ready(int style, uint32_t ready, SbxAudioPart *part)
{
	static const char *const names[] = { "song", "other", "a" };
	tabby_sbx_songs *s;
	int i;

	if (tabby_sbx_songs_create(&s, NULL) != SBX_OK)
		abort();
	for (i = 0; i < 3; i++) {
		size_t n;
		uint8_t *d = make_mod(1000 + (uint32_t)i, &n);

		if (tabby_sbx_songs_add(s, id_of(names[i]), d, n, style, ready) != SBX_OK)
			abort();
		memset(d, 0xee, n);
		free(d);
	}
	if (tabby_sbx_songs_part(s, part) != SBX_OK)
		abort();
	return s;
}

static tabby_sbx_songs *make_songs(int style, SbxAudioPart *part)
{
	return make_songs_ready(style, 0, part);
}

static SbxBank load_songs(SbxAudio *a, const SbxAudioPart *part)
{
	SbxBank b;

	if (a->vt->bank_load(a, id_of("mod"), part, 1, &b) != SBX_OK)
		abort();
	return b;
}

/* The player by itself, made with its default options */
static tabby_player *make_player(int style, uint32_t which, int order, int loops, uint32_t rate)
{
	struct tabby_song_options so;
	struct tabby_player_options po;
	struct tabby_song song;
	tabby_player *p;
	size_t n;
	uint8_t *d = make_mod(1000 + which, &n);

	tabby_song_options_default(&so);
	so.ruleset = style;
	if (tabby_song_import(d, n, &so, &song) != TABBY_SONG_OK)
		abort();
	tabby_player_options_default(&po);
	po.loops = loops;
	po.rate = rate;
	if (tabby_player_create(&p, song.sequence, &po) != TABBY_PLAYER_OK)
		abort();
	if (order && tabby_player_seek(p, order, 0, TABBY_SEEK_RESET) != TABBY_PLAYER_OK)
		abort();
	tabby_song_release(&song);
	free(d);
	return p;
}

/* A player's next n frames, added, with the player called in the back end's
 * blocks */
struct reference {
	tabby_player *p;
	size_t at, have;
	int32_t block[2 * TABBY_SBX_SONG_BLOCK];
};

static void reference_add(struct reference *r, int32_t *sum, uint32_t n)
{
	for (; n; n--, r->at++) {
		if (r->at == r->have) {
			memset(r->block, 0, sizeof(r->block));
			r->at = 0;
			r->have = tabby_player_render(r->p, r->block, TABBY_SBX_SONG_BLOCK, TABBY_PLAYER_S32_ADD);
			if (!r->have)
				return;
		}
		*sum++ += r->block[2 * r->at];
		*sum++ += r->block[2 * r->at + 1];
	}
}

static struct reference make_reference(int style, uint32_t which, int order, int loops, uint32_t rate)
{
	struct reference r;

	memset(&r, 0, sizeof(r));
	r.p = make_player(style, which, order, loops, rate);
	return r;
}

/* The back end's output is the players' sum, clipped, in calls of any size.
 * *loud counts the samples that aren't 0. */
static int same_as(SbxAudio *a, struct reference *p, int players, uint32_t frames, uint32_t rate, long *loud)
{
	static int32_t sum[700 * 2];
	static int16_t want[700 * 2];
	uint32_t seed = frames;

	while (frames) {
		uint32_t n = 1 + rnd(&seed) % 700, i;
		int k;

		n = n < frames ? n : frames;
		memset(sum, 0, sizeof(sum));
		for (k = 0; k < players; k++)
			reference_add(&p[k], sum, n);
		for (i = 0; i < 2 * n; i++) {
			want[i] = (int16_t)(sum[i] < -32768 ? -32768 : sum[i] > 32767 ? 32767 : sum[i]);
			*loud += want[i] != 0;
		}
		a->vt->render(a, out, n, 2, rate);
		CHECK(!memcmp(out, want, 2 * n * sizeof(*out)));
		frames -= n;
	}
	return 1;
}

static int test_songs(void)
{
	static const int styles[] = { TABBY_SBX_STYLE_DEFAULT, TABBY_SBX_STYLE_IT, TABBY_SBX_STYLE_BASS20, TABBY_SBX_STYLE_BASS18 };
	size_t s;

	for (s = 0; s < ARRAY_SIZE(styles); s++) {
		SbxAudioPart part;
		tabby_sbx_songs *songs = make_songs(styles[s], &part);
		SbxVoiceParams p = params(1024, 0);
		struct reference q[2];
		tabby_player *w;
		SbxVoice v[2];
		static int16_t alone[512];
		static int32_t sum[8 * 512];
		long loud = 0;
		uint32_t order, i;

		/* from each order, past the song's end, which repeats */
		for (order = 0; order < SONG_ORDERS; order++) {
			SbxAudio *a = make(4, 64);
			const SbxBank b = load_songs(a, &part);

			p.start = order;
			CHECK(a->vt->play(a, order & 1 ? 0 : b, id_of("song"), &p, &v[0]) == SBX_OK && v[0]);
			q[0] = make_reference(styles[s], 0, (int)order, -1, RATE);
			CHECK(same_as(a, q, 1, (SONG_ORDERS + 1) * SONG_FRAMES, RATE, &loud));
			tabby_player_destroy(q[0].p);
			a->vt->frame(a);
			CHECK(!num_seen);
			tabby_sbx_destroy(a);
		}
		CHECK(loud > 100000);

		/* the 16-bit output itself, and two at once */
		{
			SbxAudio *a = make(4, 64);
			const SbxBank b = load_songs(a, &part);

			p.start = 0;
			CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_OK);
			q[0] = make_reference(styles[s], 0, 0, -1, RATE);
			q[1] = make_reference(styles[s], 1, 2, -1, RATE);
			w = make_player(styles[s], 0, 0, -1, RATE);
			for (i = 0; i < 8; i++) {
				CHECK(tabby_player_render(w, alone, 256, TABBY_PLAYER_S16) == 256);
				render(a, 256);
				CHECK(!memcmp(out, alone, sizeof(alone)));
			}
			tabby_player_destroy(w);
			memset(sum, 0, sizeof(sum));
			reference_add(&q[0], sum, 8 * 256);
			p.start = 2;
			CHECK(a->vt->play(a, b, id_of("other"), &p, &v[1]) == SBX_OK);
			loud = 0;
			CHECK(same_as(a, q, 2, 2 * SONG_FRAMES, RATE, &loud));
			CHECK(loud > 100000);
			/* the first ends, and the second goes on as it was */
			a->vt->stop(a, v[0]);
			render(a, RAMP);
			reference_add(&q[1], sum, RAMP);
			CHECK(same_as(a, q + 1, 1, SONG_FRAMES, RATE, &loud));
			a->vt->frame(a);
			CHECK(num_seen == 1 && is_seen(0, 1, v[0], SBX_VOICE_STOPPED));
			for (i = 0; i < 2; i++)
				tabby_player_destroy(q[i].p);
			tabby_sbx_destroy(a);
		}
		tabby_sbx_songs_destroy(songs);
	}
	return 1;
}

/* Frames until the bank is idle, with a frame() after each 480 */
static uint32_t until_idle(SbxAudio *a, SbxBank b)
{
	uint32_t n;

	for (n = 0; n < 400000; n += 480) {
		a->vt->frame(a);
		if (num_seen && seen[num_seen - 1].kind == 2 && seen[num_seen - 1].id == b)
			return n;
		render(a, 480);
	}
	return n;
}

static int test_song_params(void)
{
	static const struct sound snd[] = { { "tone", 100, RATE, 1, 1, 0, 100, 10 } };
	SbxAudioPart part, bad;
	tabby_sbx_songs *songs = make_songs(TABBY_SBX_STYLE_DEFAULT, &part);
	SbxVoiceParams p = params(1024, 0);
	struct tabby_sbx_options o;
	tabby_player *q;
	SbxVoice v[8];
	SbxAudio *a = make(2, 64);
	SbxBank b, c;
	size_t size;
	void *d = make_bank(snd, 1, &size);
	int32_t raw[600] = { 0 };
	uint32_t i, n;

	/* the part has to be the prepared one, whole */
	CHECK(a->vt->bank_load(a, id_of("pcm"), &part, 1, &b) == SBX_ERR_INVALID_ARG && !b);
	bad = part;
	bad.size--;
	CHECK(a->vt->bank_load(a, id_of("mod"), &bad, 1, &b) == SBX_ERR_INVALID_ARG);
	bad = part;
	bad.role = id_of("pcm");
	CHECK(a->vt->bank_load(a, id_of("mod"), &bad, 1, &b) == SBX_ERR_INVALID_ARG);
	CHECK(a->vt->bank_load(a, id_of("mod"), &part, 2, &b) == SBX_ERR_INVALID_ARG);

	/* orders, past the last one too, and a caller whose params end before them */
	b = load_songs(a, &part);
	CHECK(load(a, d, size, &c) == SBX_OK);
	p.start = SONG_ORDERS;
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_ERR_INVALID_ARG && !v[0]);
	p.start = UINT32_MAX;
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_ERR_INVALID_ARG);
	CHECK(a->vt->play(a, b, id_of("nothing"), &p, &v[0]) == SBX_ERR_NOT_FOUND);
	p.struct_size = (uint32_t)offsetof(SbxVoiceParams, start);
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_OK);
	/* a sound has no orders */
	p.struct_size = sizeof(p);
	CHECK(a->vt->play(a, c, id_of("tone"), &p, &v[1]) == SBX_OK);
	a->vt->stop(a, v[1]);
	p.start = 0;
	p.positional = 1;
	CHECK(a->vt->play(a, b, id_of("song"), &p, NULL) == SBX_ERR_UNSUPPORTED);
	p.positional = 0;
	p.loop = 3;
	CHECK(a->vt->play(a, b, id_of("song"), &p, NULL) == SBX_ERR_INVALID_ARG);
	tabby_sbx_destroy(a);

	/* once: it ends where the player does, and says so. A pitch is ignored. */
	for (i = 0; i < 2; i++) {
		a = make(2, 64);
		b = load_songs(a, &part);
		p.loop = i ? 0 : 1;
		p.pitch = 700;
		CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_OK);
		if (i) {
			/* and when that's asked for later */
			render(a, 1000);
			p.loop = 1;
			a->vt->set(a, v[0], &p);
		}
		q = make_player(0, 0, 0, 0, RATE);
		for (n = 0; tabby_player_render(q, raw, 1, TABBY_PLAYER_S32); n++)
			;
		tabby_player_destroy(q);
		CHECK(n >= SONG_ORDERS * SONG_FRAMES);
		for (n -= i ? 1000 : 0; n; n -= size) {
			a->vt->frame(a);
			CHECK(!num_seen);
			size = n < 4800 ? n : 4800;
			render(a, (uint32_t)size);
		}
		render(a, 1);
		CHECK(!out[0] && !out[1]);
		a->vt->frame(a);
		CHECK(num_seen == 1 && is_seen(0, 1, v[0], SBX_VOICE_FINISHED));
		tabby_sbx_destroy(a);
	}
	free(d);
	d = make_bank(snd, 1, &size);

	/* songs and sounds each have their own places, with the same rules */
	tabby_sbx_options_default(&o);
	o.max_voices = 1;
	o.max_songs = 2;
	o.host_event = on_event;
	o.host_user = &host_calls;
	CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
	num_seen = 0;
	b = load_songs(a, &part);
	CHECK(load(a, d, size, &c) == SBX_OK);
	p = params(1024, 0);
	p.priority = 5;
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v[0]) == SBX_OK);
	p.priority = 3;
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v[1]) == SBX_OK);
	p.priority = 9;
	CHECK(a->vt->play(a, c, id_of("tone"), &p, &v[2]) == SBX_OK);
	render(a, 100);
	CHECK(a->vt->play(a, c, id_of("tone"), &p, &v[3]) == SBX_OK);
	p.priority = 2;
	CHECK(a->vt->play(a, b, id_of("other"), &p, &v[4]) == SBX_ERR_FULL);
	p.priority = 3;
	CHECK(a->vt->play(a, b, id_of("other"), &p, &v[4]) == SBX_OK);
	render(a, 2 * RAMP);
	a->vt->frame(a);
	CHECK(num_seen == 2);
	CHECK(is_seen(0, 1, v[2], SBX_VOICE_STOLEN) || is_seen(1, 1, v[2], SBX_VOICE_STOLEN));
	CHECK(is_seen(0, 1, v[1], SBX_VOICE_STOLEN) || is_seen(1, 1, v[1], SBX_VOICE_STOLEN));
	tabby_sbx_destroy(a);

	tabby_sbx_songs_destroy(songs);
	free(d);
	return 1;
}

static int test_song_fades(void)
{
	SbxAudioPart part;
	tabby_sbx_songs *songs = make_songs(TABBY_SBX_STYLE_DEFAULT, &part);
	SbxVoiceParams p = params(300, -512);
	static int32_t raw[2 * 24000];
	struct reference q;
	SbxAudio *a;
	SbxBank b;
	SbxVoice v;
	uint32_t i, n;
	int k;

	/* volume, pan and bus scale the player's samples */
	a = make(2, 64);
	b = load_songs(a, &part);
	a->vt->set_bus_volume(a, 3, 700);
	p.bus = 3;
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
	q = make_reference(0, 0, 0, -1, RATE);
	reference_add(&q, raw, 5000);
	render(a, 5000);
	for (i = 0; i < 5000; i++) {
		CHECK(fabs(out[2 * i] - raw[2 * i] * (300 * 700 / 1048576.0)) <= 1);
		CHECK(fabs(out[2 * i + 1] - raw[2 * i + 1] * (300 * 700 / 2097152.0)) <= 1);
	}
	tabby_sbx_destroy(a);
	tabby_player_destroy(q.p);

	/* a fade over 100 ms, in a straight line, with a stop at the end */
	p = params(1024, 0);
	a = make(2, 64);
	b = load_songs(a, &part);
	CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
	q = make_reference(0, 0, 0, -1, RATE);
	memset(raw, 0, sizeof(raw));
	reference_add(&q, raw, 10000);
	render(a, 1000);
	a->vt->fade(a, v, 0, 100, 1);
	render(a, 6000);
	for (i = 0; i < 6000; i++) {
		const double gain = i < 4800 ? 1 - (i + 1) / 4800.0 : 0;

		CHECK(fabs(out[2 * i] - raw[2 * (i + 1000)] * gain) <= 2);
	}
	a->vt->frame(a);
	CHECK(num_seen == 1 && is_seen(0, 1, v, SBX_VOICE_STOPPED));
	tabby_sbx_destroy(a);
	tabby_player_destroy(q.p);

	/* the three ways to let a bank go. A song has no end to play to, so
	 * LET_FINISH fades it over two seconds, one that plays once as well. */
	for (k = 0; k < 4; k++) {
		static const uint8_t policy[] = { SBX_BANK_LET_FINISH, SBX_BANK_FADE, SBX_BANK_STOP, SBX_BANK_LET_FINISH };
		static const uint32_t least[] = { 95520, 23520, 480, 95520 }, most[] = { 96960, 24960, 960, 96960 };

		a = make(2, 64);
		b = load_songs(a, &part);
		p.loop = k == 3;
		CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
		CHECK(a->vt->play(a, b, id_of("other"), &p, NULL) == SBX_OK);
		render(a, 5000);
		a->vt->bank_free(a, b, policy[k], 24000);
		CHECK(a->vt->play(a, b, id_of("song"), &p, NULL) == SBX_ERR_NOT_FOUND);
		n = until_idle(a, b);
		CHECK(n >= least[k] && n <= most[k]);
		CHECK(num_seen == 3 && seen[0].reason == SBX_VOICE_STOPPED && seen[1].reason == SBX_VOICE_STOPPED);
		tabby_sbx_destroy(a);
	}
	tabby_sbx_songs_destroy(songs);
	return 1;
}

/* A reminder: whether a player still has no option for its highest rate. The
 * words after the options there are now, padding included, all ask for 96000.
 * If one of them is such an option, the change to 96000 allocates nothing or
 * the player isn't made, and song_options() in tabby-sbx-songs.c has to set
 * it. */
static int rate_option_missing(int style)
{
	const size_t end = offsetof(struct tabby_player_options, tracker_compat) + sizeof(int);
	const uint32_t rate = 96000;
	struct counting c = { 0, 0, 0 };
	struct tabby_song_allocator al = { count_alloc, count_free, NULL };
	struct tabby_song_options so;
	struct tabby_player_options o;
	struct tabby_song song;
	tabby_player *p;
	size_t n, at;
	uint8_t *d = make_mod(1, &n);
	long calls;

	al.user = &c;
	tabby_song_options_default(&so);
	so.ruleset = style;
	CHECK(tabby_song_import(d, n, &so, &song) == TABBY_SONG_OK);
	free(d);
	tabby_player_options_default(&o);
	o.allocator = &al;
	for (at = end; at + 4 <= sizeof(o); at += 4)
		memcpy((char *)&o + at, &rate, 4);
	CHECK(tabby_player_create(&p, song.sequence, &o) == TABBY_PLAYER_OK);
	o.rate = rate;
	calls = c.calls;
	CHECK(tabby_player_set_options(p, &o) == TABBY_PLAYER_OK);
	CHECK(c.calls != calls);
	tabby_player_destroy(p);
	tabby_song_release(&song);
	return 1;
}

static int test_song_rate(void)
{
	int style;

	for (style = TABBY_SBX_STYLE_IT; style <= TABBY_SBX_STYLE_BASS18; style++) {
		const int bass = style != TABBY_SBX_STYLE_IT;
		struct counting c = { 0, 0, 0 };
		struct tabby_sfx_allocator al = { count_alloc, count_free, NULL };
		struct tabby_sbx_options o;
		struct tabby_player_options po;
		SbxAudioPart part;
		tabby_sbx_songs *songs = make_songs(style, &part);
		SbxVoiceParams p = params(1024, 0);
		struct reference q = make_reference(style, 0, 2, -1, RATE);
		SbxAudio *a;
		SbxBank b;
		SbxVoice v;
		long calls, loud = 0;
		uint32_t i;

		al.user = &c;
		tabby_sbx_options_default(&o);
		o.allocator = &al;
		o.host_event = on_event;
		o.host_user = &host_calls;
		CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
		num_seen = 0;
		b = load_songs(a, &part);

		/* a song that starts on a device with another rate than the back
		 * end was made for: the first render tells it */
		p.start = 2;
		CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
		CHECK(same_as(a, &q, 1, 5000, RATE, &loud));

		/* a change within render, the same as the player's own */
		tabby_player_options_default(&po);
		po.loops = -1;
		po.rate = 32000;
		CHECK(tabby_player_set_options(q.p, &po) == TABBY_PLAYER_OK);
		calls = c.calls;
		CHECK(same_as(a, &q, 1, 5000, 32000, &loud));
		/* The BASS rules' player still gets new buffers here: two allocations
		 * and two frees. Once a player can be made for a highest rate,
		 * song_options() in tabby-sbx-songs.c has to ask for max_song_rate, and
		 * this is 0 for every rule set. */
		CHECK(c.calls - calls == (bass ? 4 : 0));
		CHECK(!bass || rate_option_missing(style));

		/* above max_song_rate: silent until frame, then on from there */
		po.rate = 96000;
		calls = c.calls;
		if (bass) {
			a->vt->render(a, out, 3000, 2, 96000);
			for (i = 0; i < 6000; i++)
				CHECK(!out[i]);
			CHECK(c.calls == calls);
			a->vt->frame(a);
			CHECK(c.calls != calls);
		}
		calls = c.calls;
		CHECK(tabby_player_set_options(q.p, &po) == TABBY_PLAYER_OK);
		CHECK(same_as(a, &q, 1, 5000, 96000, &loud));
		CHECK(c.calls == calls);

		/* it changes again while the song is away: back to 48000 */
		if (bass) {
			render(a, 100);
			a->vt->render(a, out, 100, 2, 192000);
			render(a, 100);
			a->vt->frame(a);
			render(a, 1000);
			for (loud = 0, i = 0; i < 2000; i++)
				loud += out[i] != 0;
			CHECK(loud);

			/* a stop while it's away ends it when it's back */
			a->vt->render(a, out, 100, 2, 192000);
			a->vt->stop(a, v);
			a->vt->render(a, out, 100, 2, 192000);
			a->vt->frame(a);
			a->vt->render(a, out, 100, 2, 192000);
			a->vt->frame(a);
			CHECK(num_seen == 1 && is_seen(0, 1, v, SBX_VOICE_STOPPED));

			/* no memory for it: the song ends */
			render(a, 100);
			CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
			render(a, 100);
			a->vt->render(a, out, 100, 2, 192000);
			c.fail_at = c.calls + 1;
			a->vt->frame(a);
			c.fail_at = 0;
			a->vt->render(a, out, 100, 2, 192000);
			a->vt->frame(a);
			CHECK(num_seen == 2 && is_seen(1, 1, v, SBX_VOICE_STOPPED));
		}
		/* destroyed with a song playing, and one away */
		CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
		a->vt->render(a, out, 100, 2, 48000);
		a->vt->render(a, out, 100, 2, 176400);
		tabby_sbx_destroy(a);
		CHECK(!c.live);
		tabby_player_destroy(q.p);
		tabby_sbx_songs_destroy(songs);
	}
	return 1;
}

/* Players made ahead: the same sound, whatever the output rate, order and
 * loop setting, and nothing allocated by play() while they last */
static int test_song_ready(void)
{
	static const uint32_t rates[] = { 48000, 32000 };
	int style, k;

	for (style = TABBY_SBX_STYLE_IT; style <= TABBY_SBX_STYLE_BASS18; style++) {
		for (k = 0; k < 2; k++) {
			SbxAudioPart part;
			tabby_sbx_songs *songs = make_songs_ready(style, 2, &part);
			SbxVoiceParams p = params(1024, 0);
			struct counting c = { 0, 0, 0 };
			struct tabby_sfx_allocator al = { count_alloc, count_free, NULL };
			struct tabby_sbx_options o;
			SbxAudio *a;
			SbxBank b;
			SbxVoice v;
			long calls, loud = 0;
			int i;

			al.user = &c;
			tabby_sbx_options_default(&o);
			o.allocator = &al;
			CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
			b = load_songs(a, &part);
			a->vt->render(a, out, 1, 2, rates[k]);
			calls = c.calls;
			for (i = 0; i < 4; i++) {
				const int order = i * 2 % 5;
				struct reference q = make_reference(style, 0, order, i & 1 ? 0 : -1, rates[k]);

				p.start = (uint32_t)order;
				p.loop = i & 1;
				CHECK(a->vt->play(a, b, id_of("song"), &p, &v) == SBX_OK);
				/* the last two are made by play */
				CHECK((c.calls == calls) == (i < 2));
				CHECK(same_as(a, &q, 1, 20000, rates[k], &loud));
				a->vt->stop(a, v);
				a->vt->render(a, out, 2 * RAMP, 2, rates[k]);
				a->vt->frame(a);
				tabby_player_destroy(q.p);
			}
			CHECK(loud > 10000);
			tabby_sbx_destroy(a);
			CHECK(!c.live);
			/* the others' players haven't been used */
			tabby_sbx_songs_destroy(songs);
		}
	}
	return 1;
}

static int test_song_files(void)
{
	struct counting c = { 0, 0, 0 };
	struct tabby_sfx_allocator al = { count_alloc, count_free, NULL };
	struct tabby_sbx_options o;
	tabby_sbx_songs *s;
	SbxAudioPart part;
	SbxVoiceParams p = params(1024, 0);
	SbxAudio *a;
	SbxBank b;
	SbxVoice v;
	size_t n, i;
	uint8_t *d = make_mod(1, &n), *cut;
	long k, calls;
	SbxResult r;

	al.user = &c;
	CHECK(tabby_sbx_songs_create(NULL, NULL) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_songs_create(&s, &al) == SBX_OK);
	CHECK(tabby_sbx_songs_add(s, 1, NULL, n, 0, 0) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_songs_add(s, 1, d, n, -1, 0) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_songs_add(s, 1, d, n, 4, 0) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_songs_add(s, 1, d, n, 0, 65) == SBX_ERR_INVALID_ARG);
	CHECK(tabby_sbx_songs_add(s, 1, "not a song", 10, 0, 0) == SBX_ERR_UNSUPPORTED);
	CHECK(tabby_sbx_songs_add(s, 1, d, n, 0, 0) == SBX_OK);
	CHECK(tabby_sbx_songs_add(s, 1, d, n, 0, 0) == SBX_ERR_INVALID_ARG);
	/* cut anywhere: an error or a song */
	for (i = 0; i < n; i += i < 1100 ? 7 : 101) {
		cut = malloc(i + !i);
		memcpy(cut, d, i);
		r = tabby_sbx_songs_add(s, 1000 + (SbxId)i, cut, i, 0, 0);
		CHECK(r == SBX_OK || r == SBX_ERR_INVALID_ARG || r == SBX_ERR_UNSUPPORTED);
		free(cut);
	}
	CHECK(tabby_sbx_songs_part(s, &part) == SBX_OK && part.role == id_of("mod"));
	CHECK(tabby_sbx_songs_add(s, 2, d, n, 0, 0) == SBX_ERR_BUSY);
	tabby_sbx_songs_destroy(s);
	CHECK(!c.live);

	/* every allocation failing once, in the making and in play */
	CHECK(tabby_sbx_songs_create(&s, &al) == SBX_OK);
	for (k = 1; ; k++) {
		const long live = c.live;

		c.calls = 0;
		c.fail_at = k;
		r = tabby_sbx_songs_add(s, 5, d, n, TABBY_SBX_STYLE_BASS20, 2);
		c.fail_at = 0;
		if (r == SBX_OK)
			break;
		CHECK(r == SBX_ERR_NO_MEMORY && c.live == live);
	}
	CHECK(k > 5);
	CHECK(tabby_sbx_songs_part(s, &part) == SBX_OK);
	tabby_sbx_options_default(&o);
	o.allocator = &al;
	CHECK(tabby_sbx_create(&a, &o) == SBX_OK);
	b = load_songs(a, &part);
	/* with the two players made ahead, which a failure leaves for later, and
	 * one that play makes */
	for (i = 0; i < 3; i++) {
		for (k = 1; ; k++) {
			const long live = c.live;

			c.calls = 0;
			c.fail_at = k;
			r = a->vt->play(a, b, 5, &p, &v);
			calls = c.calls;
			c.fail_at = 0;
			if (r == SBX_OK)
				break;
			CHECK(r == SBX_ERR_NO_MEMORY && !v && c.live == live);
		}
		CHECK(i < 2 ? k == 3 && calls == 4 : k > 5 && calls < 100);
	}
	tabby_sbx_destroy(a);
	tabby_sbx_songs_destroy(s);
	tabby_sbx_songs_destroy(NULL);
	CHECK(!c.live);
	free(d);
	return 1;
}

/* ------------------------------------------------------------------------ */
/* Random calls, checked by the promises: one end for every voice, one idle
 * report for every freed bank and only after its voices' ends, and no read
 * of a bank's memory after that. The memory is overwritten and freed as
 * soon as it's reported, so the sanitizers see a read that comes late. */

#define SOAK_BANKS 6
#define SOAK_VOICES 400

struct soak {
	SbxAudio *a;
	struct { SbxBank id; void *data; size_t size; tabby_sbx_songs *songs; int freed; int voices; } banks[SOAK_BANKS];
	struct { SbxVoice id; int bank; int stopped; } voices[SOAK_VOICES];
	long played, ended, stolen, idle, refused;
	int bad, calls_back;
	uint32_t seed;
};

static struct soak soak;
static const char *const soak_names[] = { "a", "b", "c", "d", "song", "missing" };

static void soak_play(int bank)
{
	SbxVoiceParams p = params((int)(rnd(&soak.seed) % 1025), (int)(rnd(&soak.seed) % 2049) - 1024);
	const SbxId name = id_of(soak_names[rnd(&soak.seed) % 6]);
	SbxVoice v;
	SbxResult r;
	int i;

	p.priority = (uint8_t)(rnd(&soak.seed) % 4);
	p.loop = (uint8_t)(rnd(&soak.seed) % 3);
	p.bus = (uint8_t)(rnd(&soak.seed) % 3);
	p.pitch = (int32_t)(rnd(&soak.seed) % 4800) - 2400;
	p.start = rnd(&soak.seed) % SONG_ORDERS;
	r = soak.a->vt->play(soak.a, soak.banks[bank].id, name, &p, &v);
	if (name == id_of("missing") || soak.banks[bank].freed || !soak.banks[bank].id) {
		/* bank 0 is any bank, so only the missing name is sure to fail there */
		if (soak.banks[bank].id || name == id_of("missing")) {
			soak.bad += r != SBX_ERR_NOT_FOUND || v;
			return;
		}
	}
	if (r != SBX_OK) {
		soak.bad += (r != SBX_ERR_FULL && r != SBX_ERR_NOT_FOUND) || v;
		soak.refused++;
		return;
	}
	soak.played++;
	for (i = 0; i < SOAK_VOICES && soak.voices[i].id; i++)
		;
	if (i == SOAK_VOICES) {
		soak.bad++;
		return;
	}
	soak.voices[i].id = v;
	soak.voices[i].stopped = 0;
	soak.voices[i].bank = soak.banks[bank].id ? bank : -1;
	if (soak.banks[bank].id)
		soak.banks[bank].voices++;
}

static void soak_voice_ended(SbxVoice v, SbxVoiceEnd reason)
{
	int i;

	for (i = 0; i < SOAK_VOICES && soak.voices[i].id != v; i++)
		;
	if (i == SOAK_VOICES) {
		soak.bad++;
		return;
	}
	if (soak.voices[i].bank >= 0) {
		soak.banks[soak.voices[i].bank].voices--;
		if (reason == SBX_VOICE_STOPPED)
			soak.bad += !soak.voices[i].stopped && !soak.banks[soak.voices[i].bank].freed;
	}
	soak.voices[i].id = 0;
	soak.ended++;
	soak.stolen += reason == SBX_VOICE_STOLEN;
	if (soak.calls_back && !(rnd(&soak.seed) % 8))
		soak_play((int)(rnd(&soak.seed) % SOAK_BANKS));
}

static void soak_bank_idle(SbxBank bank)
{
	int i;

	for (i = 0; i < SOAK_BANKS && soak.banks[i].id != bank; i++)
		;
	if (i == SOAK_BANKS || !soak.banks[i].freed || soak.banks[i].voices) {
		soak.bad++;
		return;
	}
	if (soak.banks[i].data)
		memset(soak.banks[i].data, 0xff, soak.banks[i].size);
	free(soak.banks[i].data);
	tabby_sbx_songs_destroy(soak.banks[i].songs);
	memset(&soak.banks[i], 0, sizeof(soak.banks[i]));
	soak.idle++;
}

/* Events come only inside frame, on the app's thread */
static int soak_in_frame;

static SbxReply soak_event(void *user, SbxEvent *ev)
{
	soak.bad += user != &soak || !soak_in_frame;
	if (ev->type == SBX_EV_VOICE_ENDED)
		soak_voice_ended(ev->data.voice_ended.voice, (SbxVoiceEnd)ev->data.voice_ended.reason);
	else
		soak_bank_idle((uint32_t)ev->data.i[0]);
	return 0;
}

static void soak_frame(void)
{
	soak_in_frame = 1;
	soak.a->vt->frame(soak.a);
	soak_in_frame = 0;
}

static void soak_step(void)
{
	static const struct sound s[] = { { "a", 3000, 22050, 1, 0, 0, 0, 0 }, { "b", 700, 44100, 2, 1, 100, 650, 0 },
		{ "c", 0, 100, 1, 0, 0, 0, 0 }, { "d", 20000, 48000, 1, 1, 0, 5, 0 } };
	const SbxAudioVt *vt = soak.a->vt;
	const int bank = (int)(rnd(&soak.seed) % SOAK_BANKS), i = (int)(rnd(&soak.seed) % SOAK_VOICES);
	SbxVoiceParams p = params((int)(rnd(&soak.seed) % 1025), 0);

	p.loop = (uint8_t)(rnd(&soak.seed) % 3);

	switch (rnd(&soak.seed) % 16) {
	case 0:
		if (!soak.banks[bank].id && bank >= SOAK_BANKS - 2) {
			SbxAudioPart part;

			soak.banks[bank].songs = make_songs_ready((int)(rnd(&soak.seed) % 4), rnd(&soak.seed) % 3, &part);
			soak.banks[bank].id = load_songs(soak.a, &part);
		} else if (!soak.banks[bank].id) {
			soak.banks[bank].data = make_bank(s, 4, &soak.banks[bank].size);
			soak.bad += load(soak.a, soak.banks[bank].data, soak.banks[bank].size, &soak.banks[bank].id) != SBX_OK;
		} else if (!soak.banks[bank].freed && !(rnd(&soak.seed) % 3)) {
			vt->bank_free(soak.a, soak.banks[bank].id, (uint8_t)(rnd(&soak.seed) % 3), rnd(&soak.seed) % 5000);
			soak.banks[bank].freed = 1;
		}
		break;
	case 1:
	case 2:
		if (soak.voices[i].id) {
			vt->stop(soak.a, soak.voices[i].id);
			soak.voices[i].stopped = 1;
		}
		break;
	case 3:
	case 4:
		vt->set(soak.a, soak.voices[i].id, &p);
		break;
	case 5:
		if (rnd(&soak.seed) & 1) {
			const uint8_t end = rnd(&soak.seed) & 1;

			vt->fade(soak.a, soak.voices[i].id, p.volume, rnd(&soak.seed) % 40, end);
			soak.voices[i].stopped |= end;
			break;
		}
		vt->set_bus_volume(soak.a, (uint8_t)(rnd(&soak.seed) % 3), (int32_t)(rnd(&soak.seed) % 1025));
		break;
	case 6:
	case 7:
		soak_frame();
		break;
	default:
		soak_play(bank);
		break;
	}
}

static void soak_begin(uint32_t seed, uint32_t voices, uint32_t commands)
{
	memset(&soak, 0, sizeof(soak));
	soak.seed = seed;
	soak.a = make_with(voices, commands, soak_event, &soak);
	soak.calls_back = 1;
}

static void soak_render(uint32_t *seed, int16_t *buf)
{
	static const uint32_t rates[] = { 48000, 48000, 48000, 44100, 22050, 384000, 2000 };

	soak.a->vt->render(soak.a, buf, rnd(seed) % 600, 1 + rnd(seed) % 4, rates[rnd(seed) % 7]);
}

/* frees every bank, renders until all is reported, and looks at the counts */
static int soak_end(void)
{
	uint32_t seed = 5;
	int i;

	soak.calls_back = 0;
	for (i = 0; i < SOAK_BANKS; i++) {
		if (soak.banks[i].id && !soak.banks[i].freed) {
			soak.a->vt->bank_free(soak.a, soak.banks[i].id, (uint8_t)(i % 3), 1000);
			soak.banks[i].freed = 1;
		}
	}
	for (i = 0; i < 3000; i++) {
		soak_render(&seed, out);
		soak_frame();
	}
	for (i = 0; i < SOAK_BANKS; i++)
		CHECK(!soak.banks[i].id);
	for (i = 0; i < SOAK_VOICES; i++)
		CHECK(!soak.voices[i].id);
	CHECK(!soak.bad);
	CHECK(soak.played == soak.ended);
	CHECK(soak.played && soak.stolen && soak.idle && soak.refused);
	tabby_sbx_destroy(soak.a);
	return 1;
}

static int test_soak(void)
{
	uint32_t run, seed = 99;
	int i;

	for (run = 0; run < 12; run++) {
		soak_begin(1000 + run, run % 3 ? 16 : 3, run % 2 ? 16 : 256);
		for (i = 0; i < 40000; i++) {
			soak_step();
			if (!(rnd(&seed) % 12))
				soak_render(&seed, out);
		}
		if (!soak_end())
			return 0;
	}
	return 1;
}

#ifdef TABBY_ATOMIC_HOOK
/* render() called on the app's thread, in the middle of the app's calls, as
 * the Wii's sound thread interrupts them: on one core it runs from there to
 * its end. The two sides meet only in the rings, so the points that differ
 * are the ones before and after each access to a ring's counters. The
 * library's sources are built with a hook there (src/tabby-atomic.h). */
static struct {
	SbxAudio *a;       /* NULL when nothing is to be interrupted */
	int in_render;
	long points;       /* so far in this call */
	long at;           /* the point to interrupt */
	uint32_t one_in;   /* or one point in this many, if it isn't 0 */
	uint32_t seed;
	long renders, most_points;
	uint32_t hash;     /* of everything render wrote */
} irq;

/* More accesses than any call comes to. One that waits for the other side
 * would go on past it. */
#define IRQ_MOST_POINTS 20000

static void irq_render(void)
{
	static int16_t buf[576 * 2];
	size_t i;

	irq.in_render = 1;
	irq.a->vt->render(irq.a, buf, 576, 2, RATE);
	irq.in_render = 0;
	irq.renders++;
	for (i = 0; i < ARRAY_SIZE(buf); i++)
		irq.hash = (irq.hash ^ (uint16_t)buf[i]) * 0x01000193u;
}

void tabby_atomic_hook(void)
{
	const long point = irq.points;

	if (!irq.a || irq.in_render)
		return;
	if (++irq.points > IRQ_MOST_POINTS) {
		printf("a call waits for the other side\n");
		exit(1);
	}
	if (irq.one_in ? !(rnd(&irq.seed) % irq.one_in) : irq.at == point)
		irq_render();
}

/* Before a call of the app's; irq_leave() after it returns the number of
 * points it had */
static void irq_enter(SbxAudio *a, long at)
{
	irq.points = 0;
	irq.at = at;
	irq.a = a;
}

static long irq_leave(void)
{
	irq.a = NULL;
	if (irq.points > irq.most_points)
		irq.most_points = irq.points;
	return irq.points;
}

#define IRQ_CALLS 28
#define IRQ_BEFORE (-2) /* an extra render just before the call */
#define IRQ_AFTER (-3)  /* or just after it */

/* Fixed calls with a render after each. `call` gets another, at one of its
 * points or beside it. Returns 0 if a promise is broken. */
static int irq_script(int call, long at, long *points, uint32_t *hash)
{
	static const struct sound s[] = { { "a", 3000, 22050, 1, 0, 0, 0, 0 }, { "b", 700, 44100, 2, 1, 100, 650, 0 } };
	SbxAudio *a = make(8, 16);
	const SbxAudioVt *vt = a->vt;
	SbxVoiceParams p = params(700, 100);
	SbxVoice v[8] = { 0 };
	SbxBank b[4] = { 0 };
	SbxAudioPart part;
	tabby_sbx_songs *songs = make_songs(TABBY_SBX_STYLE_BASS20, &part);
	size_t size;
	void *d = make_bank(s, 2, &size);
	uint32_t voices = 0, banks = 0, i;
	int n;

	irq.hash = 0x811c9dc5u;
	irq.one_in = 0;
	*points = 0;
	for (n = 0; n < IRQ_CALLS; n++) {
		SbxResult r = SBX_OK;

		irq.a = a;
		if (n == call && at == IRQ_BEFORE)
			irq_render();
		irq_enter(a, n == call && at >= 0 ? at : IRQ_MOST_POINTS);
		p.volume = 300 + 30 * n;
		p.loop = 0;
		switch (n) {
		case 0: case 1: r = load(a, d, size, &b[n]); break;
		case 2: r = vt->play(a, b[0], id_of("a"), &p, &v[0]); break;
		case 3: r = vt->play(a, b[0], id_of("b"), &p, &v[1]); break;
		case 4: r = vt->play(a, 0, id_of("b"), &p, &v[2]); break;
		case 5: vt->set(a, v[1], &p); break;
		case 6: vt->fade(a, v[2], 100, 30, 0); break;
		case 7: vt->set_bus_volume(a, 0, 600); break;
		case 8: r = vt->play(a, b[1], id_of("b"), &p, &v[3]); break;
		case 9: vt->stop(a, v[1]); break;
		case 10: case 14: case 20: vt->frame(a); break;
		case 11: vt->fade(a, v[2], 0, 40, 1); break;
		case 12: r = vt->play(a, b[1], id_of("a"), &p, &v[4]); break;
		case 13: vt->bank_free(a, b[0], SBX_BANK_STOP, 0); break;
		case 15: r = load(a, d, size, &b[2]); break;
		case 16: r = vt->play(a, b[2], id_of("b"), &p, &v[5]); break;
		case 17: vt->bank_free(a, b[1], SBX_BANK_FADE, 2000); break;
		case 18: vt->set(a, v[5], &p); break;
		case 19: vt->bank_free(a, b[2], SBX_BANK_LET_FINISH, 0); break;
		case 21: r = vt->bank_load(a, id_of("mod"), &part, 1, &b[3]); break;
		case 22: r = vt->play(a, b[3], id_of("song"), &p, &v[6]); break;
		case 23: vt->set(a, v[6], &p); break;
		case 24: p.start = 2; r = vt->play(a, b[3], id_of("other"), &p, &v[7]); break;
		case 25: vt->fade(a, v[6], 0, 30, 1); break;
		case 26: vt->frame(a); break;
		case 27: vt->bank_free(a, b[3], SBX_BANK_FADE, 1500); break;
		}
		if (n == call)
			*points = irq_leave();
		irq.a = a;
		if (n == call && at == IRQ_AFTER)
			irq_render();
		irq_render();
		irq.a = NULL;
		CHECK(r == SBX_OK);
	}
	for (i = 0; i < 10; i++) {
		irq.a = a;
		irq_render();
		irq.a = NULL;
		vt->frame(a);
	}
	*hash = irq.hash;
	/* each voice's end and each bank once, the bank after its voices */
	for (i = 0; i < num_seen; i++) {
		if (seen[i].kind == 1)
			voices++;
		else
			banks++;
	}
	CHECK(voices == 8 && banks == 4 && num_seen == 12);
	for (n = 0; n < 8; n++) {
		uint32_t found = 0;

		for (i = 0; i < num_seen; i++)
			found += seen[i].kind == 1 && seen[i].id == v[n];
		CHECK(found == 1);
	}
	CHECK(seen[num_seen - 1].kind == 2);
	tabby_sbx_destroy(a);
	tabby_sbx_songs_destroy(songs);
	free(d);
	return 1;
}

static int test_interrupts(void)
{
	long at, points, total = 0;
	uint32_t before, after, hash, run;
	int n, i;

	/* Every point of every call: what's heard is the same as with that
	 * render just before the call or just after it */
	for (n = 0; n < IRQ_CALLS; n++) {
		CHECK(irq_script(n, IRQ_BEFORE, &points, &before));
		CHECK(irq_script(n, IRQ_AFTER, &points, &after));
		for (at = 0; at < points; at++) {
			long now;

			CHECK(irq_script(n, at, &now, &hash));
			CHECK(hash == before || hash == after);
		}
		total += points;
	}
	CHECK(total > 100);

	/* random calls, never interrupted, so that one which waits is found by
	 * its accesses, then everywhere, often, and now and then, with small
	 * rings that fill up */
	for (run = 0; run < 15; run++) {
		static const uint32_t one_in[] = { 0, 1, 3, 20, 300 };

		soak_begin(3000 + run, run % 3 ? 16 : 3, run % 2 ? 16 : 256);
		irq.seed = 77 + run;
		irq.one_in = one_in[run % 5];
		for (i = 0; i < 15000; i++) {
			irq_enter(soak.a, IRQ_MOST_POINTS);
			soak_step();
			(void)irq_leave();
			if (!(i % 12))
				render(soak.a, 576);
		}
		if (!soak_end())
			return 0;
	}
	printf("      %ld points in the fixed calls, %ld renders, at most %ld points in a call\n",
		total, irq.renders, irq.most_points);
	return 1;
}
#endif

#ifdef SBT_THREADS
static volatile int soak_quit_flag;
static pthread_mutex_t soak_mutex = PTHREAD_MUTEX_INITIALIZER;

static int soak_quit(int set)
{
	int q;

	pthread_mutex_lock(&soak_mutex);
	q = soak_quit_flag |= set;
	pthread_mutex_unlock(&soak_mutex);
	return q;
}

/* The mutex is only looked at every 50 calls, so that it doesn't order the
 * two threads for the sanitizer everywhere else */
static void *soak_thread(void *arg)
{
	static int16_t buf[600 * 4];
	uint32_t seed = 31337;
	int i;

	(void)arg;
	do
		for (i = 0; i < 50; i++)
			soak_render(&seed, buf);
	while (!soak_quit(0));
	return NULL;
}

static int test_threads(void)
{
	uint32_t run;
	pthread_t t;
	int i;

	for (run = 0; run < 6; run++) {
		soak_begin(2000 + run, run % 3 ? 16 : 3, run % 2 ? 16 : 256);
		soak_quit_flag = 0;
		CHECK(!pthread_create(&t, NULL, soak_thread, NULL));
		for (i = 0; i < 150000; i++)
			soak_step();
		(void)soak_quit(1);
		pthread_join(t, NULL);
		if (!soak_end())
			return 0;
	}
	return 1;
}
#endif

/* ------------------------------------------------------------------------ */

static const struct {
	const char *name;
	int (*run)(void);
} cases[] = {
	{ "load", test_load },
	{ "names", test_names },
	{ "volume_pan", test_volume_pan },
	{ "ramps", test_ramps },
	{ "params", test_params },
	{ "pitch", test_pitch },
	{ "loop", test_loop },
	{ "loop_param", test_loop_param },
	{ "fade", test_fade },
	{ "release", test_release },
	{ "steal", test_steal },
	{ "full", test_full },
	{ "formats", test_formats },
	{ "memory", test_memory },
	{ "blocks", test_blocks },
	{ "songs", test_songs },
	{ "song_params", test_song_params },
	{ "song_fades", test_song_fades },
	{ "song_rate", test_song_rate },
	{ "song_ready", test_song_ready },
	{ "song_files", test_song_files },
	{ "files", test_files },
	{ "soak", test_soak },
#ifdef TABBY_ATOMIC_HOOK
	{ "interrupts", test_interrupts },
#endif
#ifdef SBT_THREADS
	{ "threads", test_threads },
#endif
};

int main(int argc, char **argv)
{
	size_t i;
	int k, failed = 0, ran = 0;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		int wanted = argc < 2;

		for (k = 1; k < argc; k++)
			wanted |= !strcmp(argv[k], cases[i].name);
		if (!wanted)
			continue;
		ran++;
		if (cases[i].run()) {
			printf("ok    %s\n", cases[i].name);
		} else {
			printf("FAIL  %s\n", cases[i].name);
			failed++;
		}
	}
	return failed || !ran;
}
