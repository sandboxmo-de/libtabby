/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* Live state under the IT rules (SPEC-edit 9) */

#include <string.h>

#include "player/it/it.h"

static int within(int x, int lo, int hi)
{
	return x < lo ? lo : x > hi ? hi : x;
}

void it_voice_snapshot(const struct it_engine *en, const struct it_voice *v, int channel, int background,
	struct tabby_player_voice *out)
{
	static const uint32_t on[3] = { IT_F_VOLENV, IT_F_PANENV, IT_F_PITCHENV };
	const struct tabby_song_instrument *I = v->ins ? it_voice_instrument(en, v) : NULL;
	struct it_voice at = *v;       /* where the next frame reads */
	int64_t step;
	const int loops = (v->flags & IT_F_LOOP) != 0;
	int k;

	if (!it_voice_bound(&at) && (at.pos < 0 || at.pos >> 32 > v->plen))
		at.pos = (int64_t)v->plen << 32;
	step = at.inc / 65536;
	memset(out, 0, sizeof(*out));
	out->channel = channel;
	out->background = background;
	out->sample = v->smp;
	out->bank = en->recs[v->smp_rec].bank;
	if (I) {
		out->instrument = v->ins;
		out->instruments = en->recs[v->ins_rec].insset;
	}
	out->note = v->note;
	out->id = v->id;
	out->position = (uint32_t)(at.pos >> 32);
	out->step = step > INT32_MAX ? INT32_MAX : step < -INT32_MAX ? -INT32_MAX : (int32_t)step;
	out->volume = within(v->vol / 4, 0, 64);
	out->final_volume = within(4 * v->fvol, 0, 65535);
	out->channel_volume = within(v->cvol, 0, 64);
	out->fade = within(v->fade, 0, 65535);
	out->pan = within(v->pan, 0, 256);
	out->final_pan = within(v->fpan, 0, 256);
	if (v->flags & IT_F_SURROUND)
		out->flags |= TABBY_VOICE_SURROUND;
	if ((v->flags & IT_F_MUTED) || (channel >= 0 && channel < IT_CHANNELS && ((en->muted >> channel) & 1)))
		out->flags |= TABBY_VOICE_MUTED;
	if (en->voice_limit && v->unheard)
		out->flags |= TABBY_VOICE_UNHEARD;
	if (v->flags & IT_F_KEYOFF)
		out->flags |= TABBY_VOICE_RELEASED;
	if (v->flags & IT_F_NOTEFADE)
		out->flags |= TABBY_VOICE_FADING;
	if (v->flags & IT_F_FILTER)
		out->flags |= TABBY_VOICE_FILTER;
	out->cutoff = within(v->cutoff, 0, 127);
	out->resonance = within(v->reso, 0, 127);
	/* the counter is one past the tick whose value plays */
	for (k = 0; k < 3; k++)
		out->envelope[k] = I && (v->flags & on[k]) && v->env[k] > 0 ? v->env[k] - 1 : -1;
	tabby_voice_level(out, it_voice_sample(en, v), loops ? v->loop_start : 0, loops ? v->loop_end : v->plen, loops);
}

static int sounds(const struct it_voice *v)
{
	return v->has_data && v->plen;
}

int it_player_snapshot(const struct it_player *ip, struct tabby_player_snapshot *s, struct tabby_player_voice *voices,
	int max)
{
	static const int modes[] = { TABBY_PLAYER_SONG, TABBY_PLAYER_PATTERN, TABBY_PLAYER_IDLE, TABBY_PLAYER_IDLE };
	uint32_t listed[IT_VOICES / 32] = { 0 };
	int i, idx, n = 0;

	/* in voice order, which a voice limit doesn't leave the list in */
	for (i = 0; i < ip->nmix; i++)
		listed[ip->mixlist[i] >> 5] |= 1u << (ip->mixlist[i] & 31);
	for (idx = 0; idx < IT_VOICES; idx++) {
		const struct it_voice *v = &ip->v[idx];

		if (!((listed[idx >> 5] >> (idx & 31)) & 1) || !sounds(v))
			continue;
		if (n < max)
			it_voice_snapshot(&ip->en, v, idx < IT_CHANNELS ? idx : v->owner - 1, idx >= IT_CHANNELS, &voices[n]);
		n++;
	}
	s->mode = ip->ended ? TABBY_PLAYER_ENDED : modes[ip->mode];
	/* the restart rewrite's copy is the pattern it copied */
	s->pattern = ip->reported_order >= 0 && ip->itr.copy_of >= 0 && ip->reported_pattern == ip->itr.jump_pattern
		? ip->itr.copy_of : ip->reported_pattern;
	s->speed = (int)(ip->next_speed ? ip->next_speed : ip->en.t.speed);
	s->tempo = (int)ip->en.tempo;
	s->global_volume = within(ip->en.gvol, 0, 128);
	s->peak_voices = ip->peak;
	s->next_order = ip->queued;
	s->order_locked = ip->locked;
	return n;
}

void it_player_mark_sounding(struct it_player *ip)
{
	int i;

	for (i = 0; i < ip->nmix; i++) {
		const struct it_voice *v = &ip->v[ip->mixlist[i]];

		if (sounds(v)) {
			tabby_played_mark(ip->en.played, TABBY_PLAYED_SAMPLES, v->smp);
			tabby_played_mark(ip->en.played, TABBY_PLAYED_INSTRUMENTS, v->ins);
		}
	}
}
