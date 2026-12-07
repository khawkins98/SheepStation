/*
 * adb_button_queue.h - Production/test seam for queued ADB button reports.
 *
 * Copyright (C) 2026 Ken Hawkins
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */
#ifndef ADB_BUTTON_QUEUE_H
#define ADB_BUTTON_QUEUE_H

#include "mouse_button_queue.h"

typedef struct {
	MouseButtonQueue pending;
	uint8_t last_reported;
} ADBMouseButtonQueue;

static inline void adb_mouse_button_queue_reset(ADBMouseButtonQueue *q)
{
	mouse_button_queue_reset(&q->pending, 0);
	q->last_reported = 0;
}

static inline bool adb_mouse_button_queue_set(ADBMouseButtonQueue *q,
	int button, bool down)
{
	if (button < 0 || button >= 3)
		return false;
	const uint8_t bit = (uint8_t)(1u << button);
	const uint8_t state = down ? (uint8_t)(q->pending.current | bit) :
		(uint8_t)(q->pending.current & ~bit);
	return mouse_button_queue_set(&q->pending, state);
}

static inline bool adb_mouse_button_queue_next(ADBMouseButtonQueue *q,
	uint8_t *previous, uint8_t *current)
{
	uint8_t next = q->last_reported;
	if (!mouse_button_queue_next(&q->pending, q->last_reported, &next))
		return false;
	if (previous)
		*previous = q->last_reported;
	q->last_reported = next;
	if (current)
		*current = next;
	return true;
}

/* Apply active-low ADB button bits after the caller has encoded X/Y motion. */
static inline void adb_mouse_button_queue_encode(uint8_t state, bool extended,
	uint8_t *reply)
{
	if (!(state & 0x01)) reply[0] |= 0x80;
	if (!(state & 0x02)) reply[1] |= 0x80;
	if (extended)
		reply[2] |= (state & 0x04) ? 0x08 : 0x88;
}

#endif
