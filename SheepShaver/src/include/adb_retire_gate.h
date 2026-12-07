/*
 *  adb_retire_gate.h - hold the next NewWorld ADB autopoll report until the guest has
 *  retired the previous one (#2565).
 *
 *  Technical: the NewWorld ADB bridge (main_unix.cpp nw_adb_bridge_service) re-arms the
 *  ROM's one-shot receive request (G+0x34 = G+0x18) and lets CudaAutopollTick dequeue one
 *  edge from the hardware key ring per ~11 ms poll tick. The device reports its transport
 *  idle as soon as the last RX byte is served, but the v02.28 ROM is still inside that
 *  receive transaction: it waits for the final SR completion, makes one more SR read
 *  (0x500092c6 tst.b $1400(a1)), and only then retires the request (G+0x34 back to the
 *  anchor G+0x30) and runs the completion. A report posted inside that tail loses its
 *  first byte to the tail read (#2565 L2, VERIFIED for one packet in the 2026-10-20
 *  witness run paced-1: Return-up posted in the tail, request retired with buffer[2]=a4,
 *  Return held in the exit KeyMap). A report posted after the tail read but before the
 *  retirement arrives with no request armed (L3, SUSPECTED). Both windows end at the
 *  retirement, so one predicate closes both: while the previous post is still outstanding
 *  (G+0x34 still names our request), the device withholds the poll instead of dequeuing.
 *
 *  Plain terms: a key-up the emulator counted as "delivered" could vanish, leaving the
 *  guest believing the key was still held (a stranded Command turned the harness Power key
 *  into MicroBug, #2502). Waiting for the guest to finish the previous packet before
 *  handing it the next one stops that.
 *
 *  Contract (pure data; the caller serialises every call on the tick thread):
 *    1. adb_retire_gate_note_retired() whenever the bridge observes the previous post
 *       retired. The gate stays inert until the first observation ("armed"), so a ROM or
 *       path whose retirement this bridge cannot see is never held at all.
 *    2. adb_retire_gate_decide(outstanding) once per poll tick before the device poll.
 *       HOLD: ask the device to withhold this tick's poll. RELEASE: the bounded wait has
 *       expired; poll anyway (the caller prints the one-shot loud line). PASS: poll.
 *    3. adb_retire_gate_after(deferred, kbd_pending) with whether the device actually
 *       withheld a poll. A HOLD on a busy transport withholds nothing (the busy gate skips
 *       first and keeps its own counters), so it neither counts nor advances the bound.
 *    4. adb_retire_gate_note_post() after a report is posted.
 *
 *  Deliberate limits, so a later change does not widen them by accident:
 *    - The bound counts only ticks the device was idle and withheld a poll. Normal
 *      retirement follows the tail read within one ISR invocation, so 32 consecutive idle
 *      holds (~350 ms at the default 11 ms autopoll) means the retirement is not coming;
 *      RELEASE then restores the pre-gate behaviour for that one report, counted.
 *    - The gate never writes guest memory and never forges a retirement. It only delays
 *      a dequeue; an edge stays in the ring until it is posted.
 *  What it does NOT establish: that every lost key had this cause (the earlier stranded
 *  Option/Command runs predate the witness), that a posted report changed KeyMap, or the
 *  nested-interrupt overwrite (#2565 L4), which no host-side ordering can see. "Outstanding"
 *  is sampled once per poll tick, so a hold can be one tick late or one tick long; it cannot
 *  let a report into the tail, because the retirement it waits for follows the tail read.
 */
#ifndef ADB_RETIRE_GATE_H
#define ADB_RETIRE_GATE_H

#include <stdint.h>

enum { ADB_RETIRE_GATE_BOUND = 32 };

enum ADBRetireGateDecision {
	ADB_RETIRE_GATE_PASS = 0,
	ADB_RETIRE_GATE_HOLD = 1,
	ADB_RETIRE_GATE_RELEASE = 2,
};

struct ADBRetireGate {
	uint8_t enabled;           // NS_ADB_RETIRE_GATE != "0" (default on)
	uint8_t armed;             // a retirement has been observed at least once
	unsigned bound;            // consecutive idle holds before RELEASE
	unsigned streak;           // idle holds for the current outstanding post
	unsigned max_streak;       // largest streak seen (how close to the bound we came)
	uint64_t deferred;         // polls the device withheld
	uint64_t deferred_pending; // ...while the keyboard ring held at least one edge
	uint64_t timeouts;         // RELEASE decisions (bounded wait expired)
};

static inline void adb_retire_gate_init(ADBRetireGate *g, bool enabled, unsigned bound)
{
	g->enabled = enabled ? 1 : 0;
	g->armed = 0;
	g->bound = bound ? bound : 1;
	g->streak = g->max_streak = 0;
	g->deferred = g->deferred_pending = g->timeouts = 0;
}

static inline void adb_retire_gate_note_retired(ADBRetireGate *g)
{
	g->armed = 1;
	g->streak = 0;
}

static inline void adb_retire_gate_note_post(ADBRetireGate *g)
{
	g->streak = 0;
}

static inline int adb_retire_gate_decide(ADBRetireGate *g, bool outstanding)
{
	if (!g->enabled || !g->armed || !outstanding)
		return ADB_RETIRE_GATE_PASS;
	if (g->streak >= g->bound) {
		g->timeouts++;
		g->streak = 0;
		return ADB_RETIRE_GATE_RELEASE;
	}
	return ADB_RETIRE_GATE_HOLD;
}

static inline void adb_retire_gate_after(ADBRetireGate *g, bool deferred, bool kbd_pending)
{
	if (!deferred)
		return;
	g->deferred++;
	if (kbd_pending)
		g->deferred_pending++;
	if (++g->streak > g->max_streak)
		g->max_streak = g->streak;
}

#endif /* ADB_RETIRE_GATE_H */
