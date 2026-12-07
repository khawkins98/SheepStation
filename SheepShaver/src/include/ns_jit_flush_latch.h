/*
 *  ns_jit_flush_latch.h - deferred JIT flush requests (#2967, part of #2927)
 *
 *  Several rule changes cannot flush the JIT where they happen, because the change may run
 *  inside generated code and a flush there would unmap the block that has to return:
 *  XLATE arming (also reached from the interp-data lane inside an inline bridge), the
 *  arena-alias re-check after a BAT/SDR1 change, the MMIO-registry mirror clear, NK-split
 *  arm/disarm (the DEC seam), a vec-gate unit disarm, the flat-map census JIT lane, the
 *  VM-shadow publish and the #1621 S1a activation (both EMUL_OPs).  Each sets a LATCH, and
 *  the C dispatcher consumes it at its next safe boundary.
 *
 *  The gap (#2967): generated code can keep running without crossing that boundary, through
 *  stage-1 not-taken exits (#2952), direct chains, and (later) the stage-2 inline lookup.  In
 *  that window it can run a block translated under the old rule.  So every latch is set
 *  through ns_jit_flush_latch_request(), which also raises the wake-only
 *  SPCFLAG_JIT_FLUSH_REQUEST.  Exits that test every spcflags bit but JIT_EXEC_RETURN then
 *  return to the dispatcher instead.
 *
 *  Clear rule: check_spcflags() clears the bit only when no registered latch is still pending
 *  (ns_jit_flush_latch_pending()), so a wake is never lost before its flush has run.  The
 *  latches that one boundary cannot consume are:
 *    - S1a: consumed only at execute depth 1.  While it is pending, both JIT dispatch sites
 *      already divert every block to the interpreter (ppc-cpu.cpp, the S1 fast-edge rule), so
 *      no generated code runs then; the kept bit costs one check_spcflags call per
 *      interpreted instruction (do_interpret) until the depth-1 flush.
 *    - The XLATE alias re-check: consumed at the next IR=1 dispatch.
 *  Bound: the bit stays set until the consuming boundary.  Meanwhile each stage-1 not-taken
 *  exit costs one C round trip and the dispatcher calls check_spcflags once per dispatch.
 *  Generated code still makes progress: the dispatcher runs the next block normally.  Block
 *  entry polls never test this bit, so the kept bit cannot stop a block from starting.
 *  Without a JIT lane (NS_USE_JIT=0) nothing consumes the XLATE latches and no generated
 *  code tests the bit, so check_spcflags never keeps it there.
 *  Plain terms: the "flush me" signal stays up until the flush has actually happened.
 *
 *  What this does NOT cover: direct chains (B chain_code) and block entry polls do not test
 *  bit 11, and arena/DR blocks have no entry poll at all (D8).  Their exposure is unchanged
 *  and is listed in #2967.  Making entry polls test the bit would add an instruction to every
 *  polled block entry.  Under the keep rule above it could also livelock: a block at IR=0
 *  would return before executing for as long as the alias re-check waited for IR=1.
 */
#ifndef NS_JIT_FLUSH_LATCH_H
#define NS_JIT_FLUSH_LATCH_H

#include <stdint.h>

enum {
	NS_JIT_LATCH_VM_SHADOW = 0,  /* main_unix.cpp: VM-shadow publish (EMUL_OP) */
	NS_JIT_LATCH_S1A       = 1,  /* main_unix.cpp: #1621 S1a activation (EMUL_OP); depth 1 */
	NS_JIT_LATCH_XL_ARM    = 2,  /* ppc-execute.cpp: XLATE arming (any lane, incl. interp-data) */
	NS_JIT_LATCH_XL_ALIAS  = 3,  /* ppc-execute.cpp: BAT/SDR1 change, alias re-check at IR=1 */
	NS_JIT_LATCH_XL_MMIO   = 4,  /* ppc-execute.cpp: MMIO registry change (may be another thread) */
	NS_JIT_LATCH_NKS       = 5,  /* sheepshaver_glue.cpp: NK-split arm/disarm (DEC seam) */
	NS_JIT_LATCH_VEC_GATE  = 6,  /* ppc-cpu.cpp: #1286 vec/fp gate unit disarm */
	NS_JIT_LATCH_FL        = 7,  /* ppc-execute.cpp: flat-map census JIT lane (static init) */
	NS_JIT_LATCH_COUNT     = 8,
};

#ifdef __cplusplus
extern "C" {
#endif
/* Store `value` into `*latch` (release), register the latch for the pending test, count
 * the request (and whether generated code was on the calling thread's stack), and raise
 * SPCFLAG_JIT_FLUSH_REQUEST.  The only sanctioned writer of a non-zero value into any of the
 * latches above.  Safe on any thread: the latch store and the spcflags set are atomic.
 * Before the CPU exists, the raise is a no-op and the latch alone stands: nothing has been
 * translated yet. */
void ns_jit_flush_latch_request(volatile uint32_t *latch, uint32_t value, unsigned id);
/* Non-zero while any registered latch is non-zero (check_spcflags' clear rule). */
uint32_t ns_jit_flush_latch_pending(void);
/* Receipt line [JIT-FLUSH-WAKE] phase=<when> (READY and exit). */
void ns_jit_flush_latch_report(const char *when);
#ifdef __cplusplus
}
#endif

#endif /* NS_JIT_FLUSH_LATCH_H */
