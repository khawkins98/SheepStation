/*
 * Pure duration conversion helpers for diagnostic guest-time scaling.
 * Scale 1 is an exact fast path. Guest-to-host rounds up so a host wait never
 * wakes before the requested guest duration; host-to-guest saturates on overflow.
 */
#ifndef TIMER_SCALE_H
#define TIMER_SCALE_H

#include <stdint.h>
#include <limits.h>

static inline uint64_t TimerScaleGuestDurationToHost(uint64_t guest, uint32_t scale)
{
	if (scale <= 1)
		return guest;
	return guest / scale + (guest % scale != 0);
}

static inline uint64_t TimerScaleHostDurationToGuest(uint64_t host, uint32_t scale)
{
	if (scale <= 1)
		return host;
	if (host > UINT64_MAX / scale)
		return UINT64_MAX;
	return host * scale;
}

#endif
