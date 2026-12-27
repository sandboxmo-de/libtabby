/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* A host that lends an import its sample points (borrow in tabby/song.h), for the tests.
 *
 * The points come from an earlier import of the same file. Each sample gets pages of its
 * own that can only be read, between two that can't be touched, so a write to the points
 * and a read past either end of them stop the test. A sample's last point is at the end of
 * its pages or its first one at their start, by turns. */

#ifndef TABBY_TEST_LEND_H
#define TABBY_TEST_LEND_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
# include <sys/mman.h>
# include <unistd.h>
#endif

#include "tabby/song.h"

struct lent_sample {
	const void *points;      /* NULL: nothing to lend */
	uint32_t frames, flags;
	int differs;             /* the last import that asked said bass_differs */
	void *block;
	size_t block_bytes;
};

struct lender {
	uint32_t count;
	struct lent_sample *s;   /* sample n is s[n - 1] */
	int only;                /* 0 lends all, 1 the odd numbers, 2 the even ones, -1 none, and
	                            -2 those BASS reads as the IT rules do */
	int spoil;               /* 0, or what's wrong with each answer: LEND_* */
	/* what the last import asked for */
	unsigned long asked, lent, differs, estimates;
};

enum { LEND_NO_POINTS = 1, LEND_FRAMES, LEND_NO_FRAMES, LEND_FORMAT, LEND_BAD_FLAGS, LEND_ODD, LEND_SPOILS };

static size_t lend_bytes(uint32_t frames, uint32_t flags)
{
	return (size_t)frames << (((flags & TABBY_SAMPLE_16BIT) != 0) + ((flags & TABBY_SAMPLE_STEREO) != 0));
}

/* 0, or -1 when there's no memory */
static int lend_guarded(struct lent_sample *l, const void *points, size_t bytes, int at_start)
{
#ifndef _WIN32
	const size_t page = (size_t)sysconf(_SC_PAGESIZE), body = (bytes + page - 1) / page * page;
	char *p = (char *)mmap(NULL, body + 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	char *to;

	if (p == (char *)MAP_FAILED)
		return -1;
	to = p + page + (at_start ? 0 : body - bytes);
	memcpy(to, points, bytes);
	if (mprotect(p, page, PROT_NONE) || mprotect(p + page, body, PROT_READ) || mprotect(p + page + body, page, PROT_NONE)) {
		munmap(p, body + 2 * page);
		return -1;
	}
	l->block = p;
	l->block_bytes = body + 2 * page;
#else
	void *to = malloc(bytes);

	(void)at_start;
	if (!to)
		return -1;
	memcpy(to, points, bytes);
	l->block = to;
	l->block_bytes = bytes;
#endif
	l->points = to;
	return 0;
}

static void lender_free(struct lender *l)
{
	uint32_t i;

	for (i = 0; l->s && i < l->count; i++)
		if (l->s[i].block)
#ifndef _WIN32
			munmap(l->s[i].block, l->s[i].block_bytes);
#else
			free(l->s[i].block);
#endif
	free(l->s);
	memset(l, 0, sizeof(*l));
}

/* The host has taken sample n's points back: from here on reading them stops the test, or on
 * Windows gives noise. 0, or -1 when that fails. */
static inline int lender_take(struct lender *l, uint32_t n)
{
	struct lent_sample *s = &l->s[n - 1];

	if (!s->block)
		return 0;
#ifndef _WIN32
	return mprotect(s->block, s->block_bytes, PROT_NONE);
#else
	memset(s->block, 0x55, s->block_bytes);
	return 0;
#endif
}

/* Changes sample n's points where they are */
static inline int lender_change(struct lender *l, uint32_t n)
{
	struct lent_sample *s = &l->s[n - 1];
	const size_t count = (size_t)s->frames << ((s->flags & TABBY_SAMPLE_STEREO) != 0);
	size_t i;
#ifndef _WIN32
	const size_t page = (size_t)sysconf(_SC_PAGESIZE);
#endif

	if (!s->block)
		return 0;
#ifndef _WIN32
	if (mprotect((char *)s->block + page, s->block_bytes - 2 * page, PROT_READ | PROT_WRITE))
		return -1;
#endif
	for (i = 0; i < count; i++)
		if (s->flags & TABBY_SAMPLE_16BIT)
			((int16_t *)(uintptr_t)s->points)[i] = (int16_t)(((const int16_t *)s->points)[i] / 2 - 3000);
		else
			((int8_t *)(uintptr_t)s->points)[i] = (int8_t)(((const int8_t *)s->points)[i] / 2 - 12);
#ifndef _WIN32
	return mprotect((char *)s->block + page, s->block_bytes - 2 * page, PROT_READ);
#else
	return 0;
#endif
}

/* A lender with the points of bank b. 0, or -1 when there's no memory. */
static int lender_make(struct lender *l, const tabby_song_bank *b)
{
	uint32_t i;

	memset(l, 0, sizeof(*l));
	l->count = tabby_song_bank_count(b);
	l->s = (struct lent_sample *)calloc(l->count + 1u, sizeof(*l->s));
	if (!l->s)
		return -1;
	for (i = 0; i < l->count; i++) {
		const struct tabby_song_sample *s = tabby_song_bank_sample(b, i + 1);

		if (!s->data || !s->length || (s->flags & TABBY_SAMPLE_ADLIB))
			continue;
		l->s[i].frames = s->length;
		l->s[i].flags = s->flags & (TABBY_SAMPLE_16BIT | TABBY_SAMPLE_STEREO);
		if (lend_guarded(&l->s[i], s->data, lend_bytes(s->length, s->flags), i & 1) != 0) {
			lender_free(l);
			return -1;
		}
	}
	return 0;
}

static int lender_borrow(void *user, struct tabby_song_points *p)
{
	struct lender *l = (struct lender *)user;
	struct lent_sample *s = p->number >= 1 && p->number <= l->count ? &l->s[p->number - 1] : NULL;

	if (s)
		s->differs = p->bass_differs;
	l->asked++;
	l->differs += p->bass_differs != 0;
	l->estimates += p->estimate != 0;
	if (!s || !s->points || l->only == -1 || (l->only > 0 && (p->number & 1) != (l->only == 1))
	    || (l->only == -2 && p->bass_differs))
		return 0;
	p->points = s->points;
	/* where they have to be what was asked for, a change here is refused */
	p->frames = s->frames;
	p->flags = s->flags;
	switch (l->spoil) {
	case LEND_NO_POINTS: p->points = NULL; break;
	/* a length and a format that would do for an estimate are only wrong otherwise */
	case LEND_FRAMES: if (!p->estimate && !p->bass_differs) p->frames++; else p->frames = 0x10000001u; break;
	case LEND_NO_FRAMES: p->frames = 0; break;
	case LEND_FORMAT: if (!p->estimate && !p->bass_differs) p->flags ^= TABBY_SAMPLE_STEREO; else p->flags |= TABBY_SAMPLE_LOOP; break;
	case LEND_BAD_FLAGS: p->flags |= TABBY_SAMPLE_ADLIB; break;
	case LEND_ODD: if (p->flags & TABBY_SAMPLE_16BIT) p->points = (const char *)p->points + 1; else p->points = NULL; break;
	default: l->lent++; break;
	}
	return 1;
}

/* For borrow_changed in an import whose points stay as they are */
static inline void lender_changed(void *user, uint32_t number)
{
	(void)user;
	fprintf(stderr, "FAIL lent sample %u changed\n", (unsigned)number);
	abort();
}

#ifdef LEND_IMPORT
/* tabby_song_import(), and with TABBY_TEST_BORROW set in the environment, of a song that
 * borrows all its points. What one file lends is kept until the test ends. */
static int lend_import(const void *data, size_t size, const struct tabby_song_options *opt, struct tabby_song *song)
{
	static struct kept {
		struct kept *next;
		void *data;
		size_t size;
		int ruleset, untagged;
		struct lender l;
	} *all;
	struct tabby_song_options o;
	struct kept *k;
	int r;

	if (!getenv("TABBY_TEST_BORROW"))
		return tabby_song_import(data, size, opt, song);
	o = *opt;
	for (k = all; k; k = k->next)
		if (k->size == size && k->ruleset == o.ruleset && k->untagged == o.untagged_mod && !memcmp(k->data, data, size))
			break;
	if (!k) {
		o.allocator = NULL;
		o.structure_only = 0;
		r = tabby_song_import(data, size, &o, song);
		if (r != TABBY_SONG_OK)
			return tabby_song_import(data, size, opt, song);
		k = (struct kept *)calloc(1, sizeof(*k));
		if (k)
			k->data = malloc(size ? size : 1);
		if (!k || !k->data || lender_make(&k->l, song->bank) != 0)
			abort();
		tabby_song_release(song);
		memcpy(k->data, data, size);
		k->size = size;
		k->ruleset = o.ruleset;
		k->untagged = o.untagged_mod;
		k->next = all;
		all = k;
		o = *opt;
	}
	o.borrow = lender_borrow;
	o.borrow_user = &k->l;
	o.borrow_changed = lender_changed;
	return tabby_song_import(data, size, &o, song);
}
#endif

#endif
