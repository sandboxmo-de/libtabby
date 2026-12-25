/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Making a "mod" bank out of module files (tabby-sbx.h), and the calls the
 * back end plays its songs with. */

#include <string.h>

#include "tabby/player.h"
#include "tabby/song.h"

#include "tabby-internal.h"
#include "tabby-sbx-internal.h"

struct tabby_sbx_song {
	struct tabby_sbx_song_head head;
	struct tabby_song song;
};

struct tabby_sbx_songs {
	struct tabby_sfx_allocator a;
	struct tabby_sbx_song *songs;
	uint32_t count, room;
	int done;
	struct tabby_sbx_song_bank bank;
};

/* in sfx-libc.c */
const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

/* ------------------------------------------------------------------------ */
/* playing */

/* A player and the frames it's ahead. What the BASS rules give depends a
 * little on how many frames each call asks for, so the player is always asked
 * for the same number, whatever the device or a fade does. */
struct playing {
	tabby_player *player;
	const struct tabby_sfx_allocator *a;
	uint32_t at, have;                  /* in block, in frames */
	int32_t block[TABBY_SBX_SONG_BLOCK * 2];
};

/* The options a player is made with, and changed with later: set_options()
 * wants the same allocator pointer each time. The two allocator structs have
 * the same members. */
static void song_options(struct tabby_player_options *o, uint32_t rate, int repeats,
	const struct tabby_sfx_allocator *a)
{
	tabby_player_options_default(o);
	o->rate = rate;
	o->loops = repeats ? -1 : 0;
	o->playthrough = 0;
	o->allocator = (const struct tabby_song_allocator *)(const void *)a;
}

static SbxResult player_result(int r)
{
	switch (r) {
	case TABBY_PLAYER_OK: return SBX_OK;
	case TABBY_PLAYER_ERR_NOMEM: return SBX_ERR_NO_MEMORY;
	case TABBY_PLAYER_ERR_RULESET:
	case TABBY_PLAYER_ERR_CONTENT:
	case TABBY_PLAYER_ERR_UNSUPPORTED: return SBX_ERR_UNSUPPORTED;
	default: return SBX_ERR_INVALID_ARG;
	}
}

static void song_close(void *song)
{
	struct playing *p = song;

	tabby_player_destroy(p->player);
	p->a->free(p->a->user, p, sizeof(*p));
}

static SbxResult song_open(const struct tabby_sbx_song *song, uint32_t start, int repeats, uint32_t rate,
	uint32_t max_rate, const struct tabby_sfx_allocator *a, void **out)
{
	struct tabby_player_options o;
	struct playing *p;
	int r;

	(void)max_rate;
	*out = NULL;
	p = a->alloc(a->user, sizeof(*p));
	if (!p)
		return SBX_ERR_NO_MEMORY;
	p->a = a;
	p->at = p->have = 0;
	song_options(&o, rate, repeats, a);
	r = tabby_player_create(&p->player, song->song.sequence, &o);
	if (r == TABBY_PLAYER_OK && start)
		r = tabby_player_seek(p->player, (int)start, 0, TABBY_SEEK_RESET);
	if (r == TABBY_PLAYER_OK)
		*out = p;
	else
		song_close(p);
	return player_result(r);
}

/* The one place that depends on what a player's rate change costs. The IT
 * rules only take note of the new rate. The BASS rules have buffers that go
 * with it, so a rate past max_rate is left to the app's thread. */
static int song_set(void *song, uint32_t rate, int repeats, uint32_t max_rate, const struct tabby_sfx_allocator *a,
	int in_render)
{
	struct playing *p = song;
	struct tabby_player_options o;

	if (in_render && rate > max_rate && tabby_player_ruleset(p->player) != TABBY_SONG_RULES_IT)
		return 0;
	song_options(&o, rate, repeats, a);
	return tabby_player_set_options(p->player, &o) == TABBY_PLAYER_OK;
}

static void song_restart(void *song, uint32_t start)
{
	struct playing *p = song;

	(void)tabby_player_seek(p->player, (int)start, 0, TABBY_SEEK_RESET);
	p->at = p->have = 0;
}

static uint32_t song_render(void *song, int32_t *acc, uint32_t n)
{
	struct playing *p = song;
	uint32_t done = 0;

	while (done < n) {
		if (p->at == p->have) {
			memset(p->block, 0, sizeof(p->block));
			p->at = 0;
			p->have = (uint32_t)tabby_player_render(p->player, p->block, TABBY_SBX_SONG_BLOCK, TABBY_PLAYER_S32_ADD);
			if (!p->have)
				break;
		}
		for (; done < n && p->at < p->have; done++, p->at++) {
			*acc++ += p->block[2 * p->at];
			*acc++ += p->block[2 * p->at + 1];
		}
	}
	return done;
}

static const struct tabby_sbx_song_ops song_ops = { song_open, song_close, song_set, song_restart, song_render };

/* ------------------------------------------------------------------------ */
/* preparing */

static SbxResult import_result(int r)
{
	switch (r) {
	case TABBY_SONG_OK: return SBX_OK;
	case TABBY_SONG_ERR_NOMEM: return SBX_ERR_NO_MEMORY;
	case TABBY_SONG_ERR_UNSUPPORTED:
	case TABBY_SONG_ERR_RULESET: return SBX_ERR_UNSUPPORTED;
	default: return SBX_ERR_INVALID_ARG;
	}
}

SbxResult tabby_sbx_songs_create(tabby_sbx_songs **out, const struct tabby_sfx_allocator *allocator)
{
	const struct tabby_sfx_allocator *a = allocator ? allocator : tabby_sfx_libc_allocator_();
	tabby_sbx_songs *s;

	if (!out)
		return SBX_ERR_INVALID_ARG;
	*out = NULL;
	if (!a->alloc || !a->free)
		return SBX_ERR_INVALID_ARG;
	s = a->alloc(a->user, sizeof(*s));
	if (!s)
		return SBX_ERR_NO_MEMORY;
	memset(s, 0, sizeof(*s));
	s->a = *a;
	*out = s;
	return SBX_OK;
}

void tabby_sbx_songs_destroy(tabby_sbx_songs *s)
{
	struct tabby_sfx_allocator a;
	uint32_t i;

	if (!s)
		return;
	a = s->a;
	for (i = 0; i < s->count; i++)
		tabby_song_release(&s->songs[i].song);
	if (s->songs)
		a.free(a.user, s->songs, s->room * sizeof(*s->songs));
	a.free(a.user, s, sizeof(*s));
}

/* room for one more song */
static int grow(tabby_sbx_songs *s)
{
	const size_t room = s->room ? (size_t)s->room * 2 : 4;
	struct tabby_sbx_song *p;

	if (s->count < s->room)
		return 1;
	if (room > SIZE_MAX / 2 / sizeof(*p) || room > UINT32_MAX / 2)
		return 0;
	p = s->a.alloc(s->a.user, room * sizeof(*p));
	if (!p)
		return 0;
	if (s->songs) {
		memcpy(p, s->songs, s->count * sizeof(*p));
		s->a.free(s->a.user, s->songs, s->room * sizeof(*p));
	}
	s->songs = p;
	s->room = (uint32_t)room;
	return 1;
}

SbxResult tabby_sbx_songs_add(tabby_sbx_songs *s, SbxId id, const void *data, size_t size, int style)
{
	struct tabby_song_allocator sa;
	struct tabby_song_options opt;
	struct tabby_player_options po;
	struct tabby_sbx_song song;
	tabby_player *p;
	uint32_t i;
	SbxResult r;
	int orders = 0;

	if (!s || !data || style < TABBY_SBX_STYLE_DEFAULT || style > TABBY_SBX_STYLE_BASS18)
		return SBX_ERR_INVALID_ARG;
	if (s->done)
		return SBX_ERR_BUSY;
	for (i = 0; i < s->count; i++)
		if (s->songs[i].head.name == id)
			return SBX_ERR_INVALID_ARG;

	sa.alloc = s->a.alloc;
	sa.free = s->a.free;
	sa.user = s->a.user;
	tabby_song_options_default(&opt);
	opt.allocator = &sa;
	opt.ruleset = style;
	memset(&song, 0, sizeof(song));
	r = import_result(tabby_song_import(data, size, &opt, &song.song));
	if (r != SBX_OK)
		return r;

	/* A player that's never heard shows whether the rules can play the song,
	 * and leaves what it derives from the samples in the bank, so play()
	 * doesn't have to. */
	song_options(&po, 48000, 1, &s->a);
	po.ruleset = style;
	r = player_result(tabby_player_create(&p, song.song.sequence, &po));
	if (r == SBX_OK) {
		(void)tabby_player_orders(p, &orders);
		tabby_player_destroy(p);
		if (orders <= 0)
			r = SBX_ERR_INVALID_ARG;
		else if (!grow(s))
			r = SBX_ERR_NO_MEMORY;
	}
	if (r != SBX_OK) {
		tabby_song_release(&song.song);
		return r;
	}
	song.head.name = id;
	song.head.orders = (uint32_t)orders;
	s->songs[s->count++] = song;
	return SBX_OK;
}

SbxResult tabby_sbx_songs_part(tabby_sbx_songs *s, SbxAudioPart *part)
{
	if (!s || !part)
		return SBX_ERR_INVALID_ARG;
	s->done = 1;
	s->bank.magic = TABBY_SBX_SONGS_MAGIC;
	s->bank.version = TABBY_SBX_SONGS_VERSION;
	s->bank.count = s->count;
	s->bank.stride = sizeof(*s->songs);
	s->bank.ops = &song_ops;
	s->bank.songs = s->songs;
	part->role = 0xdf9e7283u; /* sbx_id("mod") */
	part->data = &s->bank;
	part->size = sizeof(s->bank);
	return SBX_OK;
}
