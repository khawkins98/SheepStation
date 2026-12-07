/*
 *  ns_nk_memretry_q7_hooks.h - #1621 Q7 / #1970: the ppc-cpu.cpp side of the
 *  [NK-MEMRETRY-Q7] census (NS_NK_MEMRETRY_CENSUS=1, default off).  Definitions,
 *  contract and limits: ppc-execute.cpp, the "[NK-MEMRETRY-Q7]" block.
 *
 *  A header rather than file-scope externs in ppc-cpu.cpp so the lane-visibility
 *  audit derives only the real call sites of the hook.
 */
#ifndef NS_NK_MEMRETRY_Q7_HOOKS_H
#define NS_NK_MEMRETRY_Q7_HOOKS_H

#include <stdint.h>

extern "C" {
/* Non-zero only when NS_NK_MEMRETRY_CENSUS=1 was accepted. */
extern volatile uint32_t ns_q7_on;
/* lane: 0 decode-cache block entry, 1 do_interpret raw fetch (per instruction),
 * 2 do_interpret ISI fetch (per instruction), 3 legacy native block dispatch,
 * 4 legacy compile, 5 canonical ijit block dispatch.  Same numbering as
 * ns_fl_fetch_note (fmc_lanes_hooks.h). */
void ns_q7_pc_note(unsigned lane, uint32_t pc);
}

#endif
