/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Making a "pcm" bank out of sound files (tabby-sbx.h). It's apart from the
 * back end so that a program that doesn't use it links no decoder.
 *
 * Each sound stays as the decoder gave it until the part is asked for, since
 * where the samples go depends on how many sounds there are. */

#include <string.h>

#include "tabby/decode.h"

#include "tabby-internal.h"
#include "tabby-sbx.h"

struct file_sound {
	SbxPcmSound entry;
	struct tabby_pcm pcm;
};

struct tabby_sbx_files {
	struct tabby_sfx_allocator a;
	struct file_sound *sounds;
	uint32_t count, room;
	uint64_t sample_bytes;
	void *part;
	size_t part_size;
};

/* in sfx-libc.c */
const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

static SbxResult decode_result(int r)
{
	switch (r) {
	case TABBY_DECODE_OK: return SBX_OK;
	case TABBY_DECODE_ERR_NOMEM: return SBX_ERR_NO_MEMORY;
	case TABBY_DECODE_ERR_FORMAT:
	case TABBY_DECODE_ERR_UNSUPPORTED: return SBX_ERR_UNSUPPORTED;
	default: return SBX_ERR_INVALID_ARG;
	}
}

static uint64_t part_bytes(uint32_t count, uint64_t sample_bytes)
{
	return sizeof(SbxPcmBank) + (uint64_t)count * sizeof(SbxPcmSound) + sample_bytes;
}

SbxResult tabby_sbx_files_create(tabby_sbx_files **out, const struct tabby_sfx_allocator *allocator)
{
	const struct tabby_sfx_allocator *a = allocator ? allocator : tabby_sfx_libc_allocator_();
	tabby_sbx_files *f;

	if (!out)
		return SBX_ERR_INVALID_ARG;
	*out = NULL;
	if (!a->alloc || !a->free)
		return SBX_ERR_INVALID_ARG;
	f = a->alloc(a->user, sizeof(*f));
	if (!f)
		return SBX_ERR_NO_MEMORY;
	memset(f, 0, sizeof(*f));
	f->a = *a;
	*out = f;
	return SBX_OK;
}

void tabby_sbx_files_destroy(tabby_sbx_files *f)
{
	struct tabby_sfx_allocator a;
	uint32_t i;

	if (!f)
		return;
	a = f->a;
	for (i = 0; i < f->count; i++)
		tabby_decode_free(&f->sounds[i].pcm);
	if (f->sounds)
		a.free(a.user, f->sounds, f->room * sizeof(*f->sounds));
	if (f->part)
		a.free(a.user, f->part, f->part_size);
	a.free(a.user, f, sizeof(*f));
}

/* room for one more sound */
static int grow(tabby_sbx_files *f)
{
	const size_t room = f->room ? (size_t)f->room * 2 : 16;
	struct file_sound *p;

	if (f->count < f->room)
		return 1;
	if (room > SIZE_MAX / 2 / sizeof(*p) || room > UINT32_MAX / 2)
		return 0;
	p = f->a.alloc(f->a.user, room * sizeof(*p));
	if (!p)
		return 0;
	if (f->sounds) {
		memcpy(p, f->sounds, f->count * sizeof(*p));
		f->a.free(f->a.user, f->sounds, f->room * sizeof(*p));
	}
	f->sounds = p;
	f->room = (uint32_t)room;
	return 1;
}

SbxResult tabby_sbx_files_add(tabby_sbx_files *f, SbxId id, const void *data, size_t size, int loop)
{
	struct tabby_decode_allocator da;
	struct tabby_decode_options opt;
	struct file_sound s;
	uint64_t bytes;
	uint32_t i;
	SbxResult r;

	if (!f || !data || loop < TABBY_SBX_LOOP_NONE || loop > TABBY_SBX_LOOP_ALL)
		return SBX_ERR_INVALID_ARG;
	if (f->part)
		return SBX_ERR_BUSY;
	for (i = 0; i < f->count; i++)
		if (f->sounds[i].entry.name == id)
			return SBX_ERR_INVALID_ARG;

	da.alloc = f->a.alloc;
	da.free = f->a.free;
	da.user = f->a.user;
	tabby_decode_options_default(&opt);
	opt.allocator = &da;
	memset(&s, 0, sizeof(s));
	r = decode_result(tabby_decode(data, size, &opt, &s.pcm));
	if (r != SBX_OK)
		return r;

	bytes = (uint64_t)s.pcm.frames * (uint32_t)s.pcm.channels * 2;
	if (s.pcm.channels > 2 || s.pcm.rate < TABBY_SFX_FREQUENCY_MIN || s.pcm.rate > TABBY_SFX_FREQUENCY_MAX)
		r = SBX_ERR_UNSUPPORTED;
	else if (part_bytes(f->count + 1, f->sample_bytes + bytes) > TABBY_MIN(UINT32_MAX, SIZE_MAX))
		r = SBX_ERR_FULL; /* offsets in the part are 32 bits */
	else if (!grow(f))
		r = SBX_ERR_NO_MEMORY;
	if (r != SBX_OK) {
		tabby_decode_free(&s.pcm);
		return r;
	}

	s.entry.name = id;
	s.entry.frames = s.pcm.frames;
	s.entry.rate = s.pcm.rate;
	s.entry.channels = (uint8_t)s.pcm.channels;
	if (loop == TABBY_SBX_LOOP_ALL) {
		s.entry.loop = 1;
		s.entry.loop_end = s.pcm.frames;
	} else if (loop == TABBY_SBX_LOOP_FILE && s.pcm.has_loop) {
		s.entry.loop = 1;
		s.entry.loop_start = s.pcm.loop_start;
		s.entry.loop_end = s.pcm.loop_end;
	}
	f->sounds[f->count++] = s;
	f->sample_bytes += bytes;
	return SBX_OK;
}

SbxResult tabby_sbx_files_part(tabby_sbx_files *f, SbxAudioPart *part)
{
	/* sbx_id("pcm") */
	static const SbxId role = 0x4e4fdd2bu;
	SbxPcmBank *h;
	SbxPcmSound *e;
	size_t at;
	uint32_t i;

	if (!f || !part)
		return SBX_ERR_INVALID_ARG;
	if (!f->part) {
		f->part_size = (size_t)part_bytes(f->count, f->sample_bytes);
		h = f->a.alloc(f->a.user, f->part_size);
		if (!h)
			return SBX_ERR_NO_MEMORY;
		h->magic = SBX_PCM_BANK_MAGIC;
		h->version = SBX_PCM_BANK_VERSION;
		h->count = f->count;
		h->reserved = 0;
		e = (SbxPcmSound *)(h + 1);
		at = (size_t)part_bytes(f->count, 0);
		for (i = 0; i < f->count; i++) {
			struct file_sound *s = &f->sounds[i];
			const size_t bytes = (size_t)s->pcm.frames * (size_t)s->pcm.channels * 2;

			s->entry.offset = (uint32_t)at;
			e[i] = s->entry;
			memcpy((char *)h + at, s->pcm.s16, bytes);
			tabby_decode_free(&s->pcm);
			at += bytes;
		}
		f->part = h;
	}
	part->role = role;
	part->data = f->part;
	part->size = f->part_size;
	return SBX_OK;
}
