/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The common player interface (tabby/player.h): options, the rule-set
 * check, and the dispatch to each rule set's player. */

#include <string.h>

#include "tabby/config.h"
#include "tabby/player.h"
#include "song/song-internal.h"
#include "player/bass/bass.h"

struct tabby_player {
	struct tabby_song_mem mem;
	tabby_song_sequence *seq;
	int ruleset;
	struct tabby_player_options opt;
	struct bass_player *bass;
};

void tabby_player_options_default(struct tabby_player_options *opt)
{
	if (!opt)
		return;
	memset(opt, 0, sizeof(*opt));
	opt->size = sizeof(*opt);
	opt->ruleset = TABBY_SONG_RULES_DEFAULT;
	opt->rate = 48000;
	opt->channels = 2;
	opt->seed = 1;
	opt->amplify = 50;
}

/* the caller's options over the defaults, for the fields its size covers */
static void read_options(const struct tabby_player_options *in, struct tabby_player_options *out)
{
	tabby_player_options_default(out);
	if (in) {
		const size_t n = in->size < sizeof(*out) ? in->size : sizeof(*out);
		memcpy(out, in, n);
		out->size = sizeof(*out);
	}
}

static int is_bass(int ruleset)
{
	return ruleset == TABBY_SONG_RULES_BASS20 || ruleset == TABBY_SONG_RULES_BASS18;
}

static int in_build(int ruleset)
{
	switch (ruleset) {
	case TABBY_SONG_RULES_BASS20:
		return TABBY_HAS_RULESET(TABBY_RS_BASS20);
	case TABBY_SONG_RULES_BASS18:
		return TABBY_HAS_RULESET(TABBY_RS_BASS18);
	default:
		return 0;
	}
}

static uint32_t bass_flags(int ruleset, uint32_t flags)
{
	if (flags)
		return flags;
	return ruleset == TABBY_SONG_RULES_BASS18 ? BASS_B_PRESET_18 : BASS_B_PRESET_20;
}

/* The import decided the S3M channel rule and MO3's Vorbis rounding. A flag
 * set other than the rule set's preset may not ask for the other value. */
static int bass_flags_ok(const tabby_song_sequence *q, int ruleset, uint32_t flags)
{
	const struct tabby_song_profile *pr = &q->profile;

	if (flags == bass_flags(ruleset, 0))
		return 1;
	if (pr->s3m_rule && !(flags & BASS_B_S3M_1X) != (pr->s3m_rule != TABBY_SONG_S3MRULE_1X))
		return 0;
	if (pr->mo3_vorbis && !(flags & BASS_B_VORBIS_RNE) != (pr->mo3_vorbis != TABBY_SONG_MO3VORBIS_RNE))
		return 0;
	return 1;
}

static int options_ok(const struct tabby_player_options *o)
{
	return o->rate >= 4000 && o->rate <= 192000 && o->channels == 2 && o->loops >= -1;
}

int tabby_player_create(tabby_player **out, tabby_song_sequence *sequence,
	const struct tabby_player_options *opt)
{
	struct tabby_player_options o;
	struct tabby_song_mem mem;
	tabby_player *p;
	tabby_song_bank *bank;
	int ruleset, err;
	uint32_t flags;

	if (out)
		*out = NULL;
	if (!out || !sequence)
		return TABBY_PLAYER_ERR_ARGUMENT;
	read_options(opt, &o);
	if (!options_ok(&o))
		return TABBY_PLAYER_ERR_ARGUMENT;
	ruleset = o.ruleset == TABBY_SONG_RULES_DEFAULT ? sequence->profile.ruleset : o.ruleset;
	if (ruleset < TABBY_SONG_RULES_IT || ruleset > TABBY_SONG_RULES_BASS18)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (!in_build(ruleset))
		return TABBY_PLAYER_ERR_RULESET;
	if (!is_bass(ruleset))
		return TABBY_PLAYER_ERR_RULESET;
	if (!tabby_bass_available(sequence))
		return TABBY_PLAYER_ERR_CONTENT;
	flags = bass_flags(ruleset, o.flags);
	if (!bass_flags_ok(sequence, ruleset, flags))
		return TABBY_PLAYER_ERR_ARGUMENT;
	bank = tabby_song_sequence_bank(sequence);
	if (!bank)
		return TABBY_PLAYER_ERR_ARGUMENT;

	mem.a = o.allocator ? *o.allocator : *tabby_song_libc_allocator();
	mem.bytes = 0;
	p = tabby_song_mem_zalloc(&mem, sizeof(*p));
	if (!p)
		return TABBY_PLAYER_ERR_NOMEM;
	p->mem = mem;
	p->seq = sequence;
	p->ruleset = ruleset;
	p->opt = o;
	p->opt.flags = flags;

	err = tabby_song_bank_prepare(bank, ruleset);
	if (err == 0) {
		p->bass = bass_player_create(sequence, ruleset, flags, o.rate, &p->mem, &err);
		if (p->bass) {
			bass_player_set_seed(p->bass, o.seed);
			bass_player_set_loops(p->bass, o.loops);
			bass_player_set_amplify(p->bass, o.amplify);
		}
	}
	if (!p->bass) {
		mem = p->mem;
		tabby_song_mem_free(&mem, p, sizeof(*p));
		return err ? err : TABBY_PLAYER_ERR_NOMEM;
	}
	tabby_song_sequence_retain(sequence);
	*out = p;
	return TABBY_PLAYER_OK;
}

void tabby_player_destroy(tabby_player *p)
{
	struct tabby_song_mem mem;
	tabby_song_sequence *q;

	if (!p)
		return;
	bass_player_destroy(p->bass);
	q = p->seq;
	mem = p->mem;
	tabby_song_mem_free(&mem, p, sizeof(*p));
	tabby_song_sequence_release(q);
}

int tabby_player_set_options(tabby_player *p, const struct tabby_player_options *opt)
{
	struct tabby_player_options o;
	uint32_t flags;

	if (!p || !opt)
		return TABBY_PLAYER_ERR_ARGUMENT;
	read_options(opt, &o);
	if (!options_ok(&o))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if ((o.ruleset != TABBY_SONG_RULES_DEFAULT && o.ruleset != p->ruleset) || o.seed != p->opt.seed
	    || o.channels != p->opt.channels || o.allocator != p->opt.allocator)
		return TABBY_PLAYER_ERR_ARGUMENT;
	flags = bass_flags(p->ruleset, o.flags);
	/* the tail fade is read once, at create */
	if ((flags ^ p->opt.flags) & BASS_B_TAIL_FADE)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (!bass_flags_ok(p->seq, p->ruleset, flags))
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (o.rate != p->opt.rate && bass_player_set_rate(p->bass, o.rate) < 0)
		return TABBY_PLAYER_ERR_NOMEM;
	if (flags != p->opt.flags)
		bass_player_set_flags(p->bass, flags);
	bass_player_set_loops(p->bass, o.loops);
	bass_player_set_amplify(p->bass, o.amplify);
	p->opt.rate = o.rate;
	p->opt.flags = flags;
	p->opt.loops = o.loops;
	p->opt.amplify = o.amplify;
	p->opt.playthrough = o.playthrough;
	return TABBY_PLAYER_OK;
}

size_t tabby_player_render(tabby_player *p, void *out, size_t frames, int format)
{
	if (!p || !out)
		return 0;
	switch (format) {
	case TABBY_PLAYER_S16:
		return bass_player_render(p->bass, out, frames, 0);
	case TABBY_PLAYER_FLOAT:
		return bass_player_render(p->bass, out, frames, 1);
	default:
		return 0;
	}
}

int tabby_player_seek(tabby_player *p, int order, int row, int mode)
{
	if (!p)
		return TABBY_PLAYER_ERR_ARGUMENT;
	if (mode != TABBY_SEEK_RESET)
		return TABBY_PLAYER_ERR_ARGUMENT;
	return bass_player_play(p->bass, order, row) < 0 ? TABBY_PLAYER_ERR_POSITION : TABBY_PLAYER_OK;
}

void tabby_player_position(const tabby_player *p, struct tabby_player_position *pos)
{
	if (!pos)
		return;
	memset(pos, 0, sizeof(*pos));
	if (!p)
		return;
	bass_player_position(p->bass, &pos->order, &pos->row);
	pos->frames = bass_player_delivered(p->bass);
}

int tabby_player_ended(const tabby_player *p)
{
	return p ? bass_player_ended(p->bass) : 1;
}

const uint8_t *tabby_player_orders(const tabby_player *p, int *count)
{
	return bass_player_orders(p ? p->bass : NULL, count);
}

size_t tabby_player_bytes(const tabby_player *p)
{
	return p ? p->mem.bytes : 0;
}
