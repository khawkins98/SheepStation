/*
 * mouse_button_queue.h - Bounded host-to-guest mouse button transitions.
 *
 * Copyright (C) 2026 Ken Hawkins
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef MOUSE_BUTTON_QUEUE_H
#define MOUSE_BUTTON_QUEUE_H

#include <stdint.h>
#include <string.h>

#define MOUSE_BUTTON_QUEUE_CAPACITY 8

typedef struct {
	uint8_t states[MOUSE_BUTTON_QUEUE_CAPACITY];
	uint8_t read_index;
	uint8_t count;
	uint8_t current;
	bool needs_convergence;
	uint64_t transitions_in;
	uint64_t transitions_out;
	uint64_t duplicates_coalesced;
	uint64_t overflow_dropped;
} MouseButtonQueue;

static inline void mouse_button_queue_reset(MouseButtonQueue *q, uint8_t initial)
{
	memset(q, 0, sizeof(*q));
	q->current = initial & 7u;
}

/*
 * A host can deliver press and release between guest polls. Snow commit
 * f23dda7d781b317460cc4611fca4a65522bb4b98 by Glenn Schmidt (MIT), in
 * core/src/mac/adb/mouse.rs, was the Tier-2 technique lead for consuming at
 * most one button transition per guest report while motion may coalesce:
 * https://github.com/twvd/snow/commit/f23dda7d781b317460cc4611fca4a65522bb4b98
 *
 * This independently written fixed queue preserves that ordering without an
 * unbounded input backlog. Eight entries cover 80-88 ms at NewSheep's USB/ADB
 * poll rates. Once full, later intermediate states are counted and dropped
 * until the preserved prefix drains; `current` then supplies one convergence
 * report so overflow cannot strand the guest with a stale held button.
 * Callers provide their existing input/device lock around these helpers.
 */
static inline bool mouse_button_queue_set(MouseButtonQueue *q, uint8_t state)
{
	state &= 7u;
	if (state == q->current) {
		q->duplicates_coalesced++;
		return false;
	}
	q->current = state;
	q->transitions_in++;
	if (q->needs_convergence || q->count == MOUSE_BUTTON_QUEUE_CAPACITY) {
		q->needs_convergence = true;
		q->overflow_dropped++;
		return true;
	}
	const uint8_t write_index =
		(uint8_t)((q->read_index + q->count) % MOUSE_BUTTON_QUEUE_CAPACITY);
	q->states[write_index] = state;
	q->count++;
	return true;
}

static inline bool mouse_button_queue_pending(const MouseButtonQueue *q,
	uint8_t last_reported)
{
	return q->count != 0 || (q->needs_convergence && q->current != last_reported);
}

static inline bool mouse_button_queue_next(MouseButtonQueue *q,
	uint8_t last_reported, uint8_t *state)
{
	if (q->count != 0) {
		*state = q->states[q->read_index];
		q->read_index = (uint8_t)((q->read_index + 1) % MOUSE_BUTTON_QUEUE_CAPACITY);
		q->count--;
		q->transitions_out++;
		return true;
	}
	if (!q->needs_convergence)
		return false;
	q->needs_convergence = false;
	if (q->current == last_reported)
		return false;
	*state = q->current;
	q->transitions_out++;
	return true;
}

#endif
