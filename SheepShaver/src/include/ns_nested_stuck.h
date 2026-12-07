/*
 *  ns_nested_stuck.h - #2067 stuck nested-execute watchdog decision (NS_NESTED_STUCK_MS,
 *  DEFAULT-OFF, observation only).  Pure and header-only so the emulator seam and
 *  the standalone machine-layer test share one definition.
 *
 *  WHY (technical).  ExcDeliveryDecision (exc_core.cpp) returns DEFER_DEPTH for
 *  every pending DEC/EXT while powerpc_cpu::execute() is nested (execute_depth
 *  != 1), e.g. an EMUL_OP handler's host Execute68k.  That rule protects the host
 *  C++ continuation of the nested call.  Its cost is that a nested call which
 *  never reaches its EXEC_RETURN sentinel holds ALL interrupt delivery for as long
 *  as it runs: Ticks and the DEC stop and the guest freezes without any error.
 *  #1858 measured exactly that: Pinball's fclose(NULL) overwrote the 68k vectors,
 *  and ExtFS PBSetCatInfo -> get_current_dir -> Execute68k(fsDetermineVol) then
 *  never returned (1054/1054 host samples inside it).  The only receipt was a
 *  downstream [CUDA-STALL] sink.
 *
 *  WHY (plain).  When the emulator calls back into the Mac from inside a helper,
 *  it holds the Mac's clock interrupts until the helper finishes.  If the helper
 *  never finishes, the Mac freezes silently.  This names that freeze.
 *
 *  WHAT THIS DECIDES: whether the caller should print one [NESTED-STUCK] receipt
 *  at a DEFER_DEPTH poll.  It fires when an interrupt is pending, depth > 1, and
 *  the outermost nested level (depth 2) was entered more than `threshold_ms` ago.
 *  One receipt per nesting episode (the depth-2 entry serial), at most
 *  NS_NESTED_STUCK_CAP receipts per process.
 *
 *  WHAT IT DOES NOT ESTABLISH (deliberate limits):
 *   - It does not change delivery.  The caller must keep deferring.
 *   - A long nested call is not proof of a hang.  A slow but finite nested call
 *     that outlives the threshold also fires; the receipt says "has run N ms with
 *     an interrupt held", not "will never return".
 *   - It is evaluated only at a DEFER_DEPTH poll.  If no poll happens (nothing
 *     pending, or no kick re-raises the poll) it cannot fire, which is why the
 *     caller also prints a SUMMARY with poll and entry counts as the witness.
 */
#ifndef NS_NESTED_STUCK_H
#define NS_NESTED_STUCK_H

#include <stdint.h>
#include <stdlib.h>

/* Process-wide receipt cap.  A stuck nested call is a terminal state, so a few
 * receipts are enough; the cap keeps a flapping slow path from flooding stderr. */
static const uint32_t NS_NESTED_STUCK_CAP = 8u;
/* Upper bound on the threshold (one hour).  Larger values are clamped. */
static const uint32_t NS_NESTED_STUCK_MAX_MS = 3600000u;

enum NsNestedStuckVerdict {
	NS_NSTUCK_DISARMED = 0,   /* threshold 0 */
	NS_NSTUCK_NOT_NESTED,     /* depth <= 1: nothing is being deferred for depth */
	NS_NSTUCK_NOT_PENDING,    /* no interrupt held */
	NS_NSTUCK_BELOW,          /* nested, pending, not yet past the threshold */
	NS_NSTUCK_ALREADY,        /* this episode has already printed its receipt */
	NS_NSTUCK_CAPPED,         /* past the threshold, but the process cap is spent */
	NS_NSTUCK_FIRE            /* print the receipt */
};

struct NsNestedStuckState {
	uint64_t reported_serial;  /* depth-2 entry serial last reported (0 = none) */
	uint32_t fired;            /* receipts printed so far */
	uint64_t max_elapsed_ms;   /* longest nested age seen at a pending poll (summary) */
};

/* Parse NS_NESTED_STUCK_MS.  NULL, empty, non-numeric, trailing junk or 0
 * disarm (return 0); values above NS_NESTED_STUCK_MAX_MS are clamped. */
static inline uint32_t NsNestedStuckParseMs(const char *s)
{
	if (!s || !*s)
		return 0;
	char *end = 0;
	const unsigned long long v = strtoull(s, &end, 10);
	if (end == s || *end != '\0' || s[0] == '-')
		return 0;
	if (v > NS_NESTED_STUCK_MAX_MS)
		return NS_NESTED_STUCK_MAX_MS;
	return (uint32_t)v;
}

/* Decide at one DEFER_DEPTH (or any delivery) poll.
 *   threshold_ms   - parsed NS_NESTED_STUCK_MS (0 = disarmed)
 *   depth          - current execute_depth
 *   pending        - nonzero if a DEC/EXT is pending at this poll
 *   serial         - entry serial of the current depth-2 level (nonzero once recorded)
 *   start_ns/now_ns- host monotonic ns at depth-2 entry / now
 *   elapsed_ms_out - set to the nested age when depth > 1 (else 0)
 * Updates `st` (max age, reported serial, fired count) only on the paths that
 * say so; a DISARMED/NOT_NESTED call leaves it untouched. */
static inline NsNestedStuckVerdict NsNestedStuckCheck(NsNestedStuckState *st,
                                                      uint32_t threshold_ms, int depth,
                                                      int pending, uint64_t serial,
                                                      uint64_t start_ns, uint64_t now_ns,
                                                      uint64_t *elapsed_ms_out)
{
	if (elapsed_ms_out)
		*elapsed_ms_out = 0;
	if (threshold_ms == 0)
		return NS_NSTUCK_DISARMED;
	/* serial 0 means the depth-2 record was never written (entered before
	 * arming); its age is unknown, so it is treated as not nested rather than
	 * aged from time zero. */
	if (depth <= 1 || serial == 0)
		return NS_NSTUCK_NOT_NESTED;
	const uint64_t elapsed_ms = now_ns > start_ns ? (now_ns - start_ns) / 1000000u : 0u;
	if (elapsed_ms_out)
		*elapsed_ms_out = elapsed_ms;
	if (!pending)
		return NS_NSTUCK_NOT_PENDING;
	if (elapsed_ms > st->max_elapsed_ms)
		st->max_elapsed_ms = elapsed_ms;
	if (elapsed_ms < threshold_ms)
		return NS_NSTUCK_BELOW;
	if (st->reported_serial == serial)
		return NS_NSTUCK_ALREADY;
	if (st->fired >= NS_NESTED_STUCK_CAP)
		return NS_NSTUCK_CAPPED;
	st->reported_serial = serial;
	st->fired++;
	return NS_NSTUCK_FIRE;
}

#endif /* NS_NESTED_STUCK_H */
