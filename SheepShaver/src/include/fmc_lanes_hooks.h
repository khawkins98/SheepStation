/*
 *  fmc_lanes_hooks.h - #1621 S0: the ppc-cpu.cpp side of the per-lane flatmap
 *  census (NS_M18_FLATMAP_CENSUS_LANES, default off).  Definitions, contract and
 *  limits: ppc-execute.cpp, the "NS_M18_FLATMAP_CENSUS_LANES" block.
 *
 *  A header rather than file-scope externs in ppc-cpu.cpp so the lane-visibility
 *  audit (SheepShaver/tools/lane-visibility-audit.py) derives only the real call
 *  sites of these hooks.
 */
#ifndef NS_FMC_LANES_HOOKS_H
#define NS_FMC_LANES_HOOKS_H

#include <stdint.h>

extern "C" {
/* Flags: zero unless the census and the named group are armed. */
extern volatile uint32_t ns_fl_jit_flush_pending, ns_fl_fetch_on, ns_fl_tick_on;
extern volatile uint32_t ns_fl_hle_scope;
/* Drives the census clock for the emitted JIT lane (called at the dispatcher). */
void ns_fl_dispatch_tick(void);
/* which: 0 decode-cache block, 1 do_interpret raw fetch, 2 do_interpret ISI
 * fetch, 3 legacy native block dispatch, 4 legacy compile, 5 ijit dispatch. */
void ns_fl_fetch_note(unsigned which, uint32_t pc, uint32_t msr);
/* One do_interpret iteration (reconciles with ns_arena_work LANE_INTERP_INSN). */
void ns_fl_interp_iter(void);
/* Nested execute() is not a handler's host work: suspend the HLE lane scope. */
uint32_t ns_fl_hle_scope_suspend(void);
void ns_fl_hle_scope_resume(uint32_t prev);
}

#endif
