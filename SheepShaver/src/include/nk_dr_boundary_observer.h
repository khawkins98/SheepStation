/*
 * nk_dr_boundary_observer.h - authenticated NanoKernel/DR boundary observer.
 *
 * Exact versioned producers may mutate emulator-private BoundaryState only
 * after their complete fail-closed lifetime grammar commits. Evidence-only
 * routes never mint realm, ownership, or stack authority from numeric values.
 *
 * Refs #1084. Part of #1036.
 */
#ifndef NK_DR_BOUNDARY_OBSERVER_H
#define NK_DR_BOUNDARY_OBSERVER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* #1092 complete exact-v02.27 stack/context transition stream. The interpreter
   calls the hook for every instruction. The JIT emits it at authenticated sites
   and their exact successors; a missing successor remains pending at report,
   so a fault or branch cannot manufacture a completion. The RTS load result is
   captured only at its unique branch successor: the pre-load r24 has no result
   authority, and the hot branch target is deliberately not an observation site. */
enum NsDrStackTransitionEngine {
	NS_DR_STACK_ENGINE_JIT = 1,
	NS_DR_STACK_ENGINE_INTERP = 2
};
int ns_dr_stack_transition_observe_enabled(void);
int ns_dr_stack_transition_is_site(uint32_t pc);
/* Exact block-overlap query for decode-cache execution. This is intentionally
   not an NK-range predicate: only the six authenticated v02.27 relocated
   RunAlternateContext words can make a non-arena block observable. */
int ns_dr_stack_transition_block_has_site(uint32_t pc, uint32_t instructions);
int ns_dr_stack_transition_operands(uint32_t pc, uint32_t opcode,
	int *ra, int *rb, int *rc);
void ns_dr_stack_transition_instruction(int engine, uint32_t pc, uint32_t opcode,
	uint32_t opa, uint32_t opb, uint32_t opc);

/* Engine-neutral architectural RFI commit. This semantic event is emitted by
   execute_rfi after PC/MSR commit and can seal the scoped input to the later
   bounded e1a0/e1a4 authority transaction. It performs no direct BoundaryState
   mutation and does not add an instruction/block site. */
void ns_dr_rac_rfi_committed(uint32_t rfi_pc, uint32_t target, uint32_t lr,
	uint32_t r1);

/* Evidence-only census of every architectural RFI committed while an exact
   scheduler-sealed child is active. Unlike ns_dr_rac_rfi_committed, this
   callback never creates or censors a route receipt or mutates BoundaryState. */
void ns_dr_rac_rfi_census_committed(uint32_t rfi_pc, uint32_t target,
	uint32_t lr, uint32_t r1);

/* Opaque, observer-only Execute68k host-reentry lifetime. Enter stages and
   validates an exact typed parent; the caller commits only after its setup is
   complete. Every false result self-cleans its own pending transaction. */
uint64_t ns_dr_host_reentry_enter(void);
int ns_dr_host_reentry_commit_enter(uint64_t token);
int ns_dr_host_reentry_exit(uint64_t token, int authenticated_exec_return);

/* atexit census. Safe to call when the authoritative gate is explicitly off. */
void ns_dr_boundary_report(void);

#ifdef __cplusplus
}
#endif

#endif  /* NK_DR_BOUNDARY_OBSERVER_H */
