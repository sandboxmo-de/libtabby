/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* A BASS voice's live state in the units every rule set shares (SPEC-edit 9) */

#include "bass-engine.h"

/* BASS's 0..255, where 127 and 128 are the middle, on 0..256 */
static int pan_out(int p)
{
	return p <= 0 ? 0 : p >= 255 ? 256 : p;
}

void bass_voice_snapshot(const struct bass_engine *en, const struct bass_chan *ch, struct tabby_player_voice *out)
{
	const struct bass_voice *v = &ch->v;
	const struct bass_instrument *ip = ins_mode(en) ? ch->ip : NULL;
	struct bass_voice at = *v;      /* where the next frame reads */
	const int32_t fade = is_xm(en) ? ch->heard_fade : ch->fade;
	int k;

	if (!bass_voice_bound(en, &at))
		at.pos = at.smp->length;
	memset(out, 0, sizeof(*out));
	out->background = ch->master >= 0;
	out->channel = out->background ? ch->master : ch->num;
	out->id = ch->id;
	out->position = at.pos;
	out->step = at.step > INT32_MAX / 2 ? INT32_MAX : at.step < -(INT32_MAX / 2) ? -INT32_MAX : 2 * at.step;
	out->volume = CLAMP(ch->vol, 0, 64);
	out->final_volume = CLAMP(4 * ch->vv, 0, 65535);
	out->channel_volume = CLAMP(ch->chvol, 0, 64);
	/* from what a note starts with */
	out->fade = (int)((int64_t)CLAMP(fade, 0, bass_full_fade(en)) * 65535 / bass_full_fade(en));
	out->pan = v->surround ? 128 : pan_out(ch->pan);
	out->final_pan = v->surround ? 128 : pan_out(ch->final_pan);
	if (v->surround)
		out->flags |= TABBY_VOICE_SURROUND;
	if (bass_chan_muted(en, ch))
		out->flags |= TABBY_VOICE_MUTED;
	if (!ch->keyon)
		out->flags |= TABBY_VOICE_RELEASED;
	if (ch->fading)
		out->flags |= TABBY_VOICE_FADING;
	if (v->filter)
		out->flags |= TABBY_VOICE_FILTER;
	out->cutoff = CLAMP(ch->cutoff, 0, 127);
	out->resonance = CLAMP(ch->resonance, 0, 127);
	for (k = 0; k < 3; k++) {
		const struct env_state *e = &ch->env[k];

		if (!ip || !(ip->env[k].flags & BASS_ENV_ON) || ch->env_off[k])
			out->envelope[k] = -1;
		else if (is_xm(en) && bass_xm_env_waits(e, &ip->env[k]))
			out->envelope[k] = ip->env[k].x[e->node];
		else
			out->envelope[k] = MAX(e->pos, 0);
	}
}

void bass_voice_level(const struct bass_chan *ch, const struct tabby_song_sample *s, struct tabby_player_voice *out)
{
	const struct bass_voice *v = &ch->v;

	tabby_voice_level(out, s, v->lmode ? v->lstart : 0, v->lmode ? v->lend : v->smp->length, v->lmode);
}
