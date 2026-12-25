/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* What the music player and the Sandbox back end (ports/sandbox) need from
 * the effects pool beyond its public calls. Not installed. */

#ifndef TABBY_SFX_INTERNAL_H_
#define TABBY_SFX_INTERNAL_H_

#include "tabby/sfx.h"

/* Posts an event if there's room (1), or counts it as dropped (0). The
 * producer side only. */
struct tabby_event_ring;
int tabby_event_post(struct tabby_event_ring *r, uint32_t type, uint32_t id, uint32_t asset, uint32_t detail,
	uint64_t bytes);
/* Free slots in the ring, and counting n events as dropped. The producer
 * side only. */
uint32_t tabby_event_room(struct tabby_event_ring *r);
void tabby_event_drop(struct tabby_event_ring *r, uint32_t n);

/* A voice's whole 32.32 position and its step, as the mix uses them */
int tabby_sfx_voice_fixed_position(const tabby_sfx *s, tabby_sfx_voice_id voice, uint64_t *pos, uint64_t *step);

/* Sets a voice's two gains directly, in 2.30 fixed point up to 2^30 (the
 * sound's own level), for a volume law that isn't in dB. They hold until the
 * voice's volume or pan is set. Not for sounds in a bank: a bank's fade works
 * them out again from the volume and pan. */
#define TABBY_SFX_GAIN_ONE (UINT32_C(1) << 30)
int tabby_sfx_voice_set_gains(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t left, uint32_t right);
/* The same, moving there from the gains it has now in a straight line over
 * the next `frames` frames, which can go over several mix calls. 0 frames
 * sets them at once. */
int tabby_sfx_voice_ramp_gains(tabby_sfx *s, tabby_sfx_voice_id voice, uint32_t left, uint32_t right, uint32_t frames);

/* Two gains on their way to others: 2.30 with 16 more fraction bits */
struct tabby_gain_ramp {
	int64_t l, r, step_l, step_r;
	uint32_t to_l, to_r;
	uint32_t left;             /* frames until it's there, 0 for no ramp */
};

static inline void tabby_gain_ramp_begin(struct tabby_gain_ramp *g, uint32_t from_l, uint32_t from_r, uint32_t to_l,
	uint32_t to_r, uint32_t frames)
{
	g->l = (int64_t)from_l << 16;
	g->r = (int64_t)from_r << 16;
	g->to_l = to_l;
	g->to_r = to_r;
	g->left = frames;
	if (frames) {
		g->step_l = (((int64_t)to_l << 16) - g->l) / (int64_t)frames;
		g->step_r = (((int64_t)to_r << 16) - g->r) / (int64_t)frames;
	}
}

/* The gains for the next frame of a ramp that has frames left. The last one
 * has the new gains exactly. */
static inline void tabby_gain_ramp_next(struct tabby_gain_ramp *g, uint32_t *l, uint32_t *r)
{
	if (!--g->left) {
		*l = g->to_l;
		*r = g->to_r;
		return;
	}
	g->l += g->step_l;
	g->r += g->step_r;
	*l = (uint32_t)(g->l >> 16);
	*r = (uint32_t)(g->r >> 16);
}

#endif /* TABBY_SFX_INTERNAL_H_ */
