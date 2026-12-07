/*
 *  ns_interp_window.h — fast-forward-via-JIT then INTERPRET-a-window switch (#201)
 *
 *  PROBLEM this solves (investigation-tooling item 1, 2026-07-11): the #201 MemMgr
 *  corruption fires ~6M records into the HEAVY boot. The interp-vs-JIT gold-standard
 *  (NS_USE_JIT=0) can NOT reach rec#6M inside the 600s interpreter cap, so we never got
 *  a true interpreter-execution observation of the corruption window — leaving the
 *  "coalesce-gap" verdict without its interp confirmation, and any JIT-codegen divergence
 *  in the MemMgr (which runs as 68k-via-DR at PPC 0x680xxxxx) undetectable.
 *
 *  This gates a DYNAMIC JIT->interp switch keyed on the trace record counter (the same
 *  `rec#` the [WATCH]/[FREE-TRIG]/accl probes print). It runs the JIT (fast) up to a
 *  START trigger, then FORCES the interpreter for a bounded window, then optionally
 *  resumes the JIT. So you fast-forward to ~rec#5.9M via JIT (seconds — the normal boot)
 *  and interpret the rec#6.0M corruption window to get the gold-standard proof.
 *
 *  Unlike NS_JIT_INTERP_RANGE (a static PC range that only blocks *compilation*, so a
 *  block cached before the range was set still runs JIT), this nulls the dispatch fn for
 *  EVERY block while the window is open — including already-cached blocks and the
 *  0x680xxxxx DR MemMgr — so the whole window truly interprets.
 *
 *  Env:  NS_M18_INTERP_WINDOW=<start>[-<end>]
 *    <start>:  <num>            open when recno >= num   (num: decimal or 0xhex)
 *              pc<HEX>[/<v>]    open when block PC 0xHEX is entered (v-th time, default 1);
 *                               the record number at that moment is latched as the base.
 *    <end>:    (omitted/empty)  stay open to end-of-run (no JIT resume)
 *              <num>            close when recno >= num                (absolute)
 *              +<num>           close when recno >= start_recno + num  (relative)
 *              pc<HEX>[/<v>]    close when block PC 0xHEX is entered (v-th time)
 *
 *  Examples (via the slot protocol, HEAVY 8-gate recipe + NS_JIT_TRACE_RING=1 so rec# is
 *  defined and the #201 watches fire):
 *    NS_M18_INTERP_WINDOW=5850000-6200000     # JIT to rec 5.85M, interpret 5.85M..6.2M, resume JIT
 *    NS_M18_INTERP_WINDOW=5900000+200000      # interpret a 200K-record window from rec 5.9M
 *    NS_M18_INTERP_WINDOW=pc50035fd0          # interpret from the first accl-park block to EOF
 *
 *  CAVEAT (record-count granularity drift): forcing interp UN-chains blocks, so a chained
 *  JIT run and a forced-interp run advance the record counter at different granularities.
 *  A window keyed on a rec# measured under full-JIT will therefore not line up exactly once
 *  interp starts — open the window with generous margin and rely on the guest-addressed
 *  #201 probes ([FREE-TRIG]/accl/WATCH), which key on guest state, not rec#, to catch the
 *  event. The `pc` start trigger avoids the drift entirely (it fires on a guest PC).
 *
 *  DECOUPLED: no emulator/powerpc dependency; the caller passes (recno, pc). Unit-tests
 *  standalone. Default-OFF and byte-identical when NS_M18_INTERP_WINDOW is unset.
 */
#ifndef NS_INTERP_WINDOW_H
#define NS_INTERP_WINDOW_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Parse-once arm check. Returns 1 if NS_M18_INTERP_WINDOW is set and parsed OK, else 0.
 * Cheap to cache at the dispatch site: latches a tri-state and never re-getenv. */
int ns_iwindow_armed(void);

/* Query at each JIT block-entry dispatch with the current trace record number and the
 * block's start PC. Returns 1 if the JIT must be BYPASSED (force interpreter) for this
 * block, 0 to let the JIT run. Drives the PENDING->OPEN->CLOSED state machine and emits
 * a single [IWINDOW open]/[IWINDOW close] line at each transition (2 lines total — not
 * per-call, so NOT VBL-toxic). */
int ns_iwindow_force_interp(uint64_t recno, uint32_t pc);

/* Test-only: clear the parse-once / state latches so one process can exercise multiple
 * scenarios. NOT called on any production path. */
void ns_iwindow_reset_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* NS_INTERP_WINDOW_H */
