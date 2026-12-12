/*
 *  ns_exc_ring_hook.h - call-site hooks for NS_EXC_RING (core: ns_exc_ring.h).
 *
 *  COVERAGE (why these sites): powerpc_cpu::apply_exception_entry is the one applier that
 *  publishes SRR0/SRR1/MSR/PC for ISI, DSI, program, sc, DEC, EXT and the FP/AltiVec
 *  unavailable vectors on both the interpreter and the AArch64 JIT (the JIT calls the same
 *  C++ delivery routines; emitted code never writes SRR0/SRR1 except for guest mtspr).
 *  NS_EXC_RING_APPLY sits at its top, before any register write, so msr_before is the
 *  interrupted MSR. Call sites that pass no srr_kind (DEC, EXT, unavailable) name their
 *  vector with NS_EXC_RING_HINT immediately before the applier call. The one delivery that
 *  bypasses the applier -- the legacy static-table EXT branch in
 *  sheepshaver_cpu::deliver_pending_dec_exception -- records with NS_EXC_RING_DIRECT.
 *  sc (0xC00): both execute_syscall arms (NK vector "sc_tnk", forged table "sc_t") call the
 *  applier, and the AArch64 JIT never compiles sc (case 17 stops compilation, so the
 *  interpreter executes it), so every delivered sc is a row on both engines; the sc
 *  registers are read here because the applier runs before any register write. Not rows:
 *  sc the host serves without a delivery (newclassic PkHandleSyscall, the paravirtual /
 *  NS_EXC_SC=legacy illegal-opcode path) and EmulOp NanoKernel calls, which are not sc.
 *  NOT COVERED: anything that never reaches an architectural entry (HLE/EmulOp traps,
 *  "lenient" illegal-opcode fallbacks, host SIGSEGV recoveries), and guest-software
 *  dispatch after the NanoKernel vector (e.g. NK calling an installed exception handler).
 *
 *  COST WHEN UNSET: one load and compare of ns_exc_ring_state per delivery. The state is -1
 *  until the first delivery arms it from the environment, then 0 (off, stays off) or 1.
 *
 *  The wp3-stage3 fixture compiles the applier and caller slices without SHEEPSHAVER and
 *  stubs these three macros to nothing; they are observation-only, so its architectural
 *  traces do not change.
 */
#ifndef NS_EXC_RING_HOOK_H
#define NS_EXC_RING_HOOK_H

#include <stdint.h>

struct powerpc_registers;
struct ExcEntryPlan;

extern "C" int ns_exc_ring_state;              /* -1 unarmed, 0 off, 1 on */
extern "C" uint32_t ns_exc_ring_vector_hint;   /* consumed by the next note */

/* `vector` 0 means "derive from kind, else the pending hint". kind/site are static strings. */
void ns_exc_ring_note_entry(const powerpc_registers &regs, const ExcEntryPlan &plan,
                            uint32_t vector, const char *kind, const char *site);

#define NS_EXC_RING_HINT(v) \
	do { if (__builtin_expect(ns_exc_ring_state != 0, 0)) ns_exc_ring_vector_hint = (v); } while (0)
#define NS_EXC_RING_APPLY(regs, plan, kind, site) \
	do { if (__builtin_expect(ns_exc_ring_state != 0, 0)) \
		ns_exc_ring_note_entry((regs), (plan), 0u, (kind), (site)); } while (0)
#define NS_EXC_RING_DIRECT(regs, plan, vec, site) \
	do { if (__builtin_expect(ns_exc_ring_state != 0, 0)) \
		ns_exc_ring_note_entry((regs), (plan), (vec), "DIRECT", (site)); } while (0)

#endif /* NS_EXC_RING_HOOK_H */
