/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Sandbox Mode
 *
 * Part of libtabby, under the MIT license. The full text is in LICENSE.
 */

/* The event ring (include/tabby/asset.h): a power-of-two array of events
 * and two 32-bit counters, head written only by the producer and tail only
 * by the consumer (src/tabby-atomic.h). The producer writes the event and
 * then publishes head with a release store; the consumer loads head with
 * acquire, copies the event out and publishes tail with a release store,
 * which the producer loads with acquire before it reuses a slot. */

#include <string.h>

#include "tabby/asset.h"

#include "../tabby-atomic.h"
#include "sfx-internal.h"

struct tabby_event_ring {
	struct tabby_sfx_allocator a;
	struct tabby_event *slots;
	uint32_t mask;
	tabby_atomic_u32 head;     /* events posted */
	tabby_atomic_u32 tail;     /* events taken */
	tabby_atomic_u32 dropped;
};

const struct tabby_sfx_allocator *tabby_sfx_libc_allocator_(void);

int tabby_event_ring_create(tabby_event_ring **out, uint32_t capacity,
	const struct tabby_sfx_allocator *allocator)
{
	struct tabby_sfx_allocator a;
	tabby_event_ring *r;
	uint32_t n = 2;

	if (out)
		*out = NULL;
	if (!out || capacity > 65536 || (allocator && (!allocator->alloc || !allocator->free)))
		return TABBY_SFX_ERR_ARGUMENT;
	while (n < capacity)
		n *= 2;
	a = allocator ? *allocator : *tabby_sfx_libc_allocator_();
	r = a.alloc(a.user, sizeof(*r));
	if (!r)
		return TABBY_SFX_ERR_NOMEM;
	memset(r, 0, sizeof(*r));
	r->a = a;
	r->mask = n - 1;
	r->slots = a.alloc(a.user, sizeof(*r->slots) * n);
	if (!r->slots) {
		a.free(a.user, r, sizeof(*r));
		return TABBY_SFX_ERR_NOMEM;
	}
	memset(r->slots, 0, sizeof(*r->slots) * n);
	*out = r;
	return TABBY_SFX_OK;
}

void tabby_event_ring_destroy(tabby_event_ring *r)
{
	struct tabby_sfx_allocator a;

	if (!r)
		return;
	a = r->a;
	a.free(a.user, r->slots, sizeof(*r->slots) * (r->mask + 1));
	a.free(a.user, r, sizeof(*r));
}

int tabby_event_post(tabby_event_ring *r, uint32_t type, uint32_t id, uint32_t asset, uint32_t detail,
	uint64_t bytes)
{
	const uint32_t head = tabby_load_relaxed(&r->head);
	struct tabby_event *ev;

	if (head - tabby_load_acquire(&r->tail) > r->mask) {
		tabby_store_relaxed(&r->dropped, tabby_load_relaxed(&r->dropped) + 1);
		return 0;
	}
	ev = &r->slots[head & r->mask];
	ev->type = type;
	ev->id = id;
	ev->asset = asset;
	ev->detail = detail;
	ev->bytes = bytes;
	tabby_store_release(&r->head, head + 1);
	return 1;
}

uint32_t tabby_event_room(tabby_event_ring *r)
{
	return r->mask + 1 - (tabby_load_relaxed(&r->head) - tabby_load_acquire(&r->tail));
}

void tabby_event_drop(tabby_event_ring *r, uint32_t n)
{
	tabby_store_relaxed(&r->dropped, tabby_load_relaxed(&r->dropped) + n);
}

int tabby_event_ring_pop(tabby_event_ring *r, struct tabby_event *ev)
{
	uint32_t tail;

	if (!r || !ev)
		return 0;
	tail = tabby_load_relaxed(&r->tail);
	if (tail == tabby_load_acquire(&r->head))
		return 0;
	*ev = r->slots[tail & r->mask];
	tabby_store_release(&r->tail, tail + 1);
	return 1;
}

uint32_t tabby_event_ring_dropped(tabby_event_ring *r)
{
	return r ? tabby_load_relaxed(&r->dropped) : 0;
}
