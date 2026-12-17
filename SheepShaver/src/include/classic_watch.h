/*
 * Clean-room CPU duty-cycle pacer and masked-DEC hang watchdog.
 * Technique / contract inspiration (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * include/cpu_pace.h, include/classic_watch.h, src/firmware.c, GPL-2.0-or-later):
 *   - 4 ms duty-cycle slice with clamped late-wakeup / catch-up credit,
 *     zero-cost 100% bypass, reset on guest idle, and unscaled TB/DEC;
 *   - >=250 ms masked-DEC sampler (dec_pending && !MSR[EE]) with >1 s sleep-gap
 *     reset and 10 s sustained trigger + auto-clear on recovery.
 */

#ifndef CLASSIC_WATCH_H
#define CLASSIC_WATCH_H

#include <stdint.h>

enum {
	CLASSIC_WATCH_SAMPLE_NS    = 250000000ull,  /* >= 250 ms sample cadence */
	CLASSIC_WATCH_GAP_RESET_NS = 1000000000ull, /* > 1 s CLOCK_MONOTONIC sleep-gap reset */
	CLASSIC_WATCH_HANG_NS      = 10000000000ull /* 10 s sustained masked-DEC threshold */
};

struct ClassicWatchState {
	uint64_t last_sample_ns;
	uint64_t stuck_start_ns;
	bool hanging;
	bool delivered_latch;
};

static inline void classic_watch_note_dec_delivered(ClassicWatchState *w)
{
	if (w)
		w->delivered_latch = true;
}

static inline bool classic_watch_reset(ClassicWatchState *w)
{
	if (!w)
		return false;
	const bool was_hanging = w->hanging;
	w->last_sample_ns = 0;
	w->stuck_start_ns = 0;
	w->hanging = false;
	w->delivered_latch = false;
	return was_hanging;
}

/*
 * Sample masked-DEC hang state at >= 250 ms cadence (CLOCK_MONOTONIC ns).
 * Clears immediately when masked_dec clears or delivered_latch is set.
 * Resets stuck_start_ns = 0 on a > 1 s monotonic gap (host sleep / debugger pause).
 * Returns current hanging state; sets *out_changed = true iff hanging transitioned.
 */
static inline bool classic_watch_sample(ClassicWatchState *w, uint64_t now_ns,
                                        bool masked_dec, bool *out_changed)
{
	if (out_changed)
		*out_changed = false;
	if (!w)
		return false;

	if (w->last_sample_ns == 0) {
		w->last_sample_ns = now_ns;
		const bool delivered = w->delivered_latch;
		w->delivered_latch = false;
		w->stuck_start_ns = (masked_dec && !delivered) ? now_ns : 0;
		return w->hanging;
	}

	/* Recovery clears an active hang immediately, even within a 250 ms window. */
	if (w->hanging && (!masked_dec || w->delivered_latch)) {
		w->hanging = false;
		w->stuck_start_ns = 0;
		w->delivered_latch = false;
		w->last_sample_ns = now_ns;
		if (out_changed)
			*out_changed = true;
		return false;
	}

	if (now_ns >= w->last_sample_ns &&
	    (now_ns - w->last_sample_ns) < CLASSIC_WATCH_SAMPLE_NS) {
		return w->hanging;
	}

	const bool sleep_gap = (now_ns > w->last_sample_ns) &&
	                       ((now_ns - w->last_sample_ns) > CLASSIC_WATCH_GAP_RESET_NS);
	const bool delivered = w->delivered_latch;
	w->delivered_latch = false;
	w->last_sample_ns = now_ns;

	if (sleep_gap) {
		w->stuck_start_ns = 0;
		if (w->hanging) {
			w->hanging = false;
			if (out_changed)
				*out_changed = true;
		}
		return w->hanging;
	}

	if (masked_dec && !delivered) {
		if (w->stuck_start_ns == 0) {
			w->stuck_start_ns = now_ns;
		} else if (!w->hanging && (now_ns - w->stuck_start_ns) >= CLASSIC_WATCH_HANG_NS) {
			w->hanging = true;
			if (out_changed)
				*out_changed = true;
		}
	} else {
		w->stuck_start_ns = 0;
		if (w->hanging) {
			w->hanging = false;
			if (out_changed)
				*out_changed = true;
		}
	}

	return w->hanging;
}

#ifdef __cplusplus
extern "C" {
#endif
void ns_classic_watch_reset(const char *reason);
#ifdef __cplusplus
}
#endif

#endif /* CLASSIC_WATCH_H */
