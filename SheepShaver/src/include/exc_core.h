/*
 *  exc_core.h - Machine Layer M3a OEA exception-transition math
 *               (docs/archive/2026-06/superpowers/plans/2026-06-10-machine-layer-m3a.md §Task 1).
 *
 *  Pure module: no globals, no emulator dependencies, stdint only.
 *
 *  Shared transform: DEC/EXT/SC/PROGRAM/DSI/ISI use the SAME three MSR masks.
 *  Per-class differences are confined to SRR0 semantics and the dispatch target
 *  (rev 2 #7 — do NOT invent per-class mask differences).
 *
 *  Mask derivation (written against the PEM, rev 2 #3 — these values are LAW):
 *
 *  EXC_MSR_CLEAR_MASK  Bits cleared on 7400 entry:
 *                      VEC|POW|EE|PR|FP|FE0|SE|BE|FE1|IR|DR|PMM|RI
 *                      ME and IP are preserved.
 *                      MSR bit positions: VEC=0x02000000, POW=0x40000,
 *                      EE=0x8000, PR=0x4000, FP=0x2000,
 *                      ME=0x1000 (KEEP), FE0=0x800, SE=0x400, BE=0x200, FE1=0x100,
 *                      IP=0x40 (KEEP), IR=0x20, DR=0x10, PMM=0x4, RI=0x2.
 *
 *  EXC_SRR1_KEEP_MASK  SRR1 captures VEC plus the low 16 bits of the pre-exception
 *                      MSR. Other upper bits (including POW) are not preserved.
 *
 *  EXC_RFI_MSR_MASK    rfi restores these bits from SRR1; remaining bits come from
 *                      the handler's MSR. Compare with EXC_MSR_CLEAR_MASK low half:
 *                      VEC and PMM are restored from SRR1 as required by the 7400;
 *                      ME/IP/LE are also restored while entry preserves ME/IP.
 *
 *  POW: architecturally lost on rfi. POW is cleared on entry (in EXC_MSR_CLEAR_MASK)
 *  is outside the target's SRR1 keep set, so it is never captured and rfi
 *  cannot restore it. This is correct OEA behaviour.
 *
 *  0xf072 PR=1 note: the live NK MSR 0xf072 claims PR=1 (user mode) while the
 *  nanokernel runs supervisor — a legacy fiction preserved, not fixed. It propagates
 *  through real SRR1/rfi byte-for-byte and is harmless (PR is unenforced in the
 *  SheepShaver MMU model). Task 1 test 3 documents the byte-equality explicitly.
 *
 *  LE/ILE: exception entry sets LE from the preserved ILE bit. This is usually
 *  zero on the supported big-endian Mac, but keeping the transform explicit
 *  prevents a canonical DSI path from authenticating a stale endian state.
 */

#ifndef EXC_CORE_H
#define EXC_CORE_H

#include <stdint.h>

/* --- PEM masks (LAW — do not change without updating the plan) --- */
#define EXC_MSR_CLEAR_MASK  0x0204EF36u   /* VEC|POW|EE|PR|FP|FE0|SE|BE|FE1|IR|DR|PMM|RI */
#define EXC_SRR1_KEEP_MASK  0x0200FFFFu   /* SRR1 = msr & this */
#define EXC_RFI_MSR_MASK    0x0200FF77u   /* rfi: restored VEC + low architectural fields */

/* Returned in ExcTransition.pc when the class's table entry is 0 (unresolved). */
#define EXC_PC_UNRESOLVED   0xFFFFFFFFu

/* FE1F-service-surface Task A (plan rev 3, 2026-06-11): program-exception SRR1
 * cause bit for a TRAP-type program interrupt (vector 0x700). PEM program-
 * interrupt SRR1 semantics (32-bit, IBM bit numbering, bit 0 = MSB):
 *   bit 11 (0x00100000)  FP enabled exception
 *   bit 12 (0x00080000)  illegal instruction
 *   bit 13 (0x00040000)  privileged instruction
 *   bit 14 (0x00020000)  TRAP (tw/twi with condition satisfied)  <- this one
 *   bit 15 (0x00010000)  SRR0 points at the NEXT instruction (0 for trap:
 *                        SRR0 = the address of the tw/twi itself)
 * Only the trap bit is modeled (the only program-exception cause we deliver);
 * bits 11-13/15 stay 0 by construction. SRR1 also keeps the target VEC and
 * low-16 MSR snapshot per EXC_SRR1_KEEP_MASK. */
#define EXC_SRR1_PROGRAM_TRAP  0x00020000u

/* --- Types --- */

enum ExcClass {
	EXC_DECREMENTER,   /* DEC expiry — vector 0x900 */
	EXC_EXTERNAL,      /* external interrupt — vector 0x500 */
	EXC_SC,            /* sc instruction — vector 0xC00 (EXC_SYSCALL avoided: conflicts with
	                    * macOS SDK <mach/exception_types.h> macro of the same name) */
	EXC_PROGRAM,       /* program interrupt — vector 0x700, trap type (tw/twi taken).
	                    * SRR0 = the trap instruction itself (verbatim, NOT +4);
	                    * SRR1 gains EXC_SRR1_PROGRAM_TRAP atop the masked MSR.
	                    * FE1F-service-surface Task A. */
	EXC_DATA_STORAGE,  /* synchronous data-storage interrupt; SRR0 retries the
	                    * faulting instruction verbatim. */
	EXC_INSTRUCTION_STORAGE, /* synchronous instruction-storage interrupt */
	EXC_VECTOR_UNAVAILABLE, /* MPC7400 physical F20; never the DEC fallback */
	EXC_ALIGNMENT      /* alignment interrupt, vector 0x600 (appended last).
	                    * SRR0 = the faulting instruction, SRR1 = masked MSR with
	                    * no cause bits; the caller writes DAR/DSISR
	                    * (ExcAlignmentSyndrome). Raised only by the MSR[LE]=1
	                    * interpreter model (ppc_le_mode.h, PPC-LE-MODE.md). */
};

/* 7400 DSI cause classes for the first canonical scalar data transaction.
 * These are architectural faults, not protocol/backend failures. In
 * particular SR[T]=1 is the 7400's unsupported direct-store indication (DSISR
 * bit 5), not a page miss and not the generic interface-error bit 0 used by
 * implementations that support direct-store accesses. */
enum ExcDataStorageCause {
	EXC_DSI_TRANSLATION_MISS,
	EXC_DSI_PROTECTION,
	EXC_DSI_UNSUPPORTED_DIRECT_STORE
};

/* Compose the exact 7400 DSISR for a restartable scalar access. The store bit
 * is orthogonal to the cause; widths, byte reversal, WIMG, and RAM-vs-MMIO do
 * not add syndrome bits. */
/* Returns nonzero and writes `out_dsisr` only for a defined cause. Invalid enum
 * values and a null output fail closed so a protocol/backend error cannot be
 * cast into a valid-looking zero/store-only DSI. */
extern int ExcDataStorageSyndrome(ExcDataStorageCause cause, int is_store,
                                  uint32_t *out_dsisr);

/* Canonical MPC7400 instruction-storage causes. Keep N, T, and G distinct at
 * the semantic boundary even though the 7400 reports all three in SRR1 with
 * the same implementation-specific instruction-access bit. Backend/protocol
 * failures have no member here and therefore cannot be recast as an ISI. */
enum ExcInstructionStorageCause {
	EXC_ISI_TRANSLATION_MISS,
	EXC_ISI_NO_EXECUTE,
	EXC_ISI_UNSUPPORTED_DIRECT_STORE,
	EXC_ISI_GUARDED,
	EXC_ISI_PROTECTION
};

/* Compose the complete MPC7400 instruction-storage SRR1 image:
 *
 *   (interrupted_msr & EXC_SRR1_KEEP_MASK) | exactly one cause
 *
 * The admitted cause is exactly one of no-PTE 0x40000000, N/T/G 0x10000000,
 * or protection 0x08000000. In particular this never combines cause bits and
 * never emits the unverified 64-bit-only 0x00200000 bit. Invalid enum values or
 * a null output fail closed and leave a non-null output untouched. */
extern int ExcInstructionStorageSyndrome(
	ExcInstructionStorageCause cause, uint32_t interrupted_msr,
	uint32_t *out_srr1);

/* Legacy DEC KDP-shim ABI: splice SRR1 bits into CR fields 1-3 after CR0 has
 * been recorded. This is not an architectural exception transform; keeping it
 * pure and tested prevents the correct 7400 VEC bit in SRR1 from becoming an
 * undocumented CR mutation at the host shim boundary. */
extern uint32_t ExcKdpShimCrSplice(uint32_t srr1, uint32_t current_cr);

/* Entry table: resolved handler PCs. 0 = unresolved (ExcEnter returns EXC_PC_UNRESOLVED).
 * Fields are appended LAST only (standing rule — existing aggregate initializers
 * {intr, sc} keep compiling with later fields zero-initialized). */
struct ExcEntryTable {
	uint32_t interrupt_entry;   /* DEC and EXT share this target */
	uint32_t syscall_entry;     /* SC target; 0 = descoped/unresolved */
	uint32_t program_entry;     /* PROGRAM (0x700) target; 0 = unresolved
	                             * (FE1F-service-surface Task A, appended last) */
	uint32_t external_entry;    /* EXT (0x500) target (Wave-2 rev 2 F6, appended
	                             * last; CONSUMED since W2-3 — the deliberate,
	                             * sanctioned U12 flip). ExcEnter(EXC_EXTERNAL)
	                             * dispatches HERE when nonzero and falls back to
	                             * interrupt_entry when 0 (test_exc_chain U12 pins
	                             * BOTH arms). Q-W2 verdict (EE-CHAIN-RECON.md
	                             * §W2S-2): the NK discriminates sources by entry
	                             * point — the published EXT handler
	                             * [KDP+0x374]=0x50314880 (primary copy) is the
	                             * live default; its shim is the sc/program 2-SPR
	                             * shim, NOT the DEC KDP save shim. */
	uint32_t data_storage_entry; /* DSI target; 0 = unresolved (appended last) */
	uint32_t instruction_storage_entry; /* ISI target; 0 = unresolved
	                                     * (appended last) */
	uint32_t vector_unavailable_entry; /* physical IP-selected F20, not a KDP slot */
	uint32_t alignment_entry;   /* ALIGNMENT (0x600) target; 0 = unresolved
	                             * (appended last; see ExcAlignmentVectorPC) */
};

/* MPC7400UM table 4-15: IP selects the physical exception prefix. */
static inline uint32_t ExcVectorUnavailablePC(uint32_t msr)
{
	return ((msr & 0x40u) ? 0xfff00000u : 0u) + 0xf20u;
}

/* PEM section 6.4.6: the alignment interrupt enters the physical vector 0x600,
 * offset by the IP-selected prefix exactly like every other vector. This is the
 * architectural target; a NanoKernel-specific route (SPRG3 tables) is a policy
 * layered on top by the caller, never by this pure module. */
static inline uint32_t ExcAlignmentVectorPC(uint32_t msr)
{
	return ((msr & 0x40u) ? 0xfff00000u : 0u) + 0x600u;
}

/* Alignment-interrupt DSISR for the 32-bit instruction word `insn` (PEM Table 6-14,
 * MPC7450UM Table 4-12 p.4-26). IBM bit numbers:
 *   DSISR 0-11   zero
 *   DSISR 12-14  zero (12-13 carry DS-form bits, which are 64-bit only)
 *   X-form (primary 31):   DSISR 15-16 <- insn 29-30, DSISR 17 <- insn 25,
 *                          DSISR 18-21 <- insn 21-24
 *   D-form (others):       DSISR 17 <- insn 5, DSISR 18-21 <- insn 1-4
 *   DSISR 22-26  <- insn 6-10 (rD/rS)
 *   DSISR 27-31  <- insn 11-15 (rA). The PEM defines this field for update forms and
 *                lmw/lswi/lswx and leaves it undefined otherwise; copying rA always is
 *                one of the permitted values and matches Linux's make_dsisr().
 * There is no little-endian-specific encoding. */
static inline uint32_t ExcAlignmentSyndrome(uint32_t insn)
{
	uint32_t dsisr = (insn & 0x03ff0000u) >> 16;          /* insn 6-15 -> 22-31 */
	if ((insn >> 26) == 31u) {
		dsisr |= (insn & 0x00000006u) << 14;              /* insn 29-30 -> 15-16 */
		dsisr |= (insn & 0x00000040u) << 8;               /* insn 25 -> 17 */
		dsisr |= (insn & 0x00000780u) << 3;               /* insn 21-24 -> 18-21 */
	} else {
		dsisr |= (insn & 0x04000000u) >> 12;              /* insn 5 -> 17 */
		dsisr |= (insn & 0x78000000u) >> 17;              /* insn 1-4 -> 18-21 */
	}
	return dsisr;
}

/* Result of ExcEnter: the common machine-state transition. PROGRAM carries its
 * cause directly; an ISI caller must replace the base srr1 with the successful
 * result of ExcInstructionStorageSyndrome before applying the transition. */
struct ExcTransition {
	uint32_t srr0;   /* restart address: pc (DEC/EXT/DSI/ISI) or pc+4 (SC) */
	uint32_t srr1;   /* masked pre-exception MSR; PROGRAM also carries its cause */
	uint32_t msr;    /* new handler MSR (pre-exception with CLEAR bits zeroed) */
	uint32_t pc;     /* dispatch target from ExcEntryTable (or EXC_PC_UNRESOLVED) */
};

/* --- API --- */

/*
 * ExcEnter — compute the full exception-entry transition.
 *
 * cur_pc_restart: for DEC/EXT, the not-yet-executed restart PC (block-start
 *                 at the poll site); for DSI, the faulting instruction; for
 *                 ISI, the failed fetch EA; for SC, the address of the sc
 *                 instruction itself (ExcEnter adds the +4 — ownership pinned
 *                 here).
 * cur_msr:        current machine MSR at the moment of delivery.
 * cls:            exception class (determines SRR0 and target selection).
 * tbl:            resolved entry table (from Task 0 / g_exc_entry_table).
 *
 * Returns the common ExcTransition. For ISI only, this deliberately contains
 * no guessed cause: the caller must obtain and stage a complete SRR1 from
 * ExcInstructionStorageSyndrome before applying all four fields atomically.
 * The caller is responsible for the KDP register-save shim (M3a Task 4) when
 * operating in KDP-SHIM mode.
 */
extern ExcTransition ExcEnter(uint32_t cur_pc_restart, uint32_t cur_msr,
                              ExcClass cls, const ExcEntryTable *tbl);

/*
 * ExcRfi — compute the rfi MSR/PC restore.
 *
 * srr0, srr1: saved by ExcEnter (or written by the handler).
 * cur_msr:    the handler's current MSR at rfi time.
 *
 * out_pc:  guest PC after rfi = srr0 & ~3 (low 2 bits always cleared per OEA).
 * out_msr: restored MSR = (srr1 & EXC_RFI_MSR_MASK) | (cur_msr & ~EXC_RFI_MSR_MASK).
 */
extern void ExcRfi(uint32_t srr0, uint32_t srr1, uint32_t cur_msr,
                   uint32_t *out_pc, uint32_t *out_msr);

/*
 * ExcDeliverable — true if MSR[EE] (bit 15) permits interrupt delivery.
 * Used by the delivery hook in check_spcflags (Task 4).
 */
static inline int ExcDeliverable(uint32_t msr) { return (msr & 0x8000u) != 0; }

/* --- Wave-2 W2-0: the delivery-decision chain, extracted pure
 *     (docs/archive/2026-06/superpowers/plans/2026-06-11-wave2-interrupt-chain.md, recon §C.1) --- */

/*
 * ExcDecision — the outcome of one delivery-gate evaluation.
 *
 * THE GATE ORDER IS CONTRACT: pending -> depth -> EE -> native.
 * The live `exc=` telemetry tuple counts per-gate (deferred_depth /
 * deferred_ee / deferred_native / delivered_*); transposing two gates
 * changes which counter a given machine state increments, i.e. changes
 * the tuple class on a boot. Do not reorder (test_exc_chain U2/U4 pin
 * depth-outranks-EE and EE-outranks-native).
 */
enum ExcDecision {
	EXC_DECIDE_NONE,           /* no pending condition — nothing to do, no counter */
	EXC_DECIDE_DEFER_DEPTH,    /* nested execute() in flight (depth != 1)          */
	EXC_DECIDE_DEFER_EE,       /* MSR[EE] = 0                                      */
	EXC_DECIDE_DEFER_NATIVE,   /* [XLM_RUN_MODE] != 0 — MixedMode native excursion */
	EXC_DECIDE_DELIVER         /* all gates open — deliver now                     */
};

/*
 * ExcDeliveryDecision — pure composition of the four delivery gates.
 *
 * pending:       the exception-condition latch (caller samples it; e.g.
 *                VirtClockDECPending for DEC, the PIC output flag for EXT).
 * execute_depth: the emulator's nested-execute() depth (deliverable only at
 *                the outermost depth, == 1).
 * msr:           current machine MSR (EE gate via ExcDeliverable).
 * run_mode_word: the sampled guest [XLM_RUN_MODE] word (0x2810).
 *
 * CALLER OBLIGATIONS (the real contract — this function is pure and touches
 * NO state; everything stateful stays with the caller):
 *  - The caller samples guest memory ([XLM_RUN_MODE]) and passes the word in.
 *    Sanctioned lazy-sampling idiom where the guest read is costly or unsafe
 *    (e.g. unmapped lowmem in the NS_TEST harness): call once with
 *    run_mode_word=0, and only on EXC_DECIDE_DELIVER re-sample and re-call —
 *    the first three gates never consult the word, so the two-phase form is
 *    decision-identical to a single sampled call.
 *  - On any DEFER_* result the caller leaves the source latch SET (the EE-edge
 *    re-raises and the block-boundary poll pick it up later) and increments
 *    exactly the counter matching the decision.
 *  - On EXC_DECIDE_DELIVER the caller clears a one-shot latch (DEC) EXACTLY
 *    ONCE, before applying the ExcEnter transition. Level-held sources (the
 *    W2-3 PIC output) are NOT cleared by the caller — they stay asserted
 *    until the guest's IACK/EOI/mask drops the line.
 *  - EXC_DECIDE_NONE increments nothing and consumes nothing.
 */
extern ExcDecision ExcDeliveryDecision(int pending, int execute_depth,
                                       uint32_t msr, uint32_t run_mode_word);

/*
 * ExcEdgeReRaise — the EE-edge re-raise predicate shared by the three
 * re-raise families: execute_mtmsr, execute_rfi, and the glue
 * nested-execute-return rechecks.
 *
 * Fires iff (old EE=0  AND  new EE=1  AND  pending) — a rising EE edge with
 * a deliverable condition outstanding. The caller's only obligation on a
 * nonzero return is to kick the poll (trigger_interrupt()); the delivery hook
 * re-gates on the REAL machine state, so a spurious kick is safe and a missed
 * kick is not (no 60 Hz safety net on the newworld diagnostic boot — the
 * edge re-raises are load-bearing, M3A-ENTRY-TABLE.md).
 *
 * Nested-return canonical form: across a nested execute() the MSR may have
 * changed arbitrarily, so those sites pass the synthetic full edge
 * (old_msr=0, new_msr=0x8000) — i.e. re-raise whenever pending, behavior-
 * identical to the pre-extraction unconditional-if-pending recheck.
 */
extern int ExcEdgeReRaise(uint32_t old_msr, uint32_t new_msr, int pending);

/* --- M8 slot-4 consumption Task A: rfi-atomicity emulation (deferred EE edge)
 *     (docs/archive/2026-06/superpowers/plans/2026-06-12-slot4-consumption.md Task A, coordinator
 *     ACK 2026-06-12; root cause: INTERRUPT-INJECTION-RECON.md "Slot-4 consumption
 *     recon (M8 Task 0)" Q-C1, fork-(iii)).
 *
 *     The patched trap_return tail raises MSR.EE via mtmsr BEFORE the ctx reloads
 *     and the bctr complete (rom_patches.cpp trap_return riser stub); the raw NK
 *     exits via rfi, which raises MSR and the resume PC ATOMICALLY (oracle: raw
 *     tail `mtspr SRR0,r10; mtspr SRR1,r11; ...; rfi`, rom901_inventory.bin
 *     0x3244d8-0x324524). When the EE 0->1 edge re-raise fires with the guest PC
 *     inside the stub, delivery lands at a block boundary inside the reload
 *     region and saves a TORN context (ctx r10/r11 images = the riser's 0x9040
 *     composed-MSR scratch; the 0x3244e4<->0x3244e8 self-loop — Task-0 [PROBE✓]).
 *     The emulation: LATCH that edge instead of firing it, and FIRE at the first
 *     block boundary whose entry PC is outside the stub + reload windows (past
 *     the bctr — the resume PC is real again), restoring the rfi's atomicity.
 *
 *     Window single-source (ACK note 1): the windows are NOT hand-copied
 *     constants — rom_patches.cpp fills g_exc_riser_window at patch time from
 *     the very values it emits (the stub emission extent, the trap_return
 *     find_rom_data result, the reload-region branch target). The predicates
 *     below are pure (windows passed in) so test_exc_chain pins them. */

struct ExcRiserWindow {
	uint32_t stub_base;     /* guest addr of the derived trap_return riser reservation */
	uint32_t stub_end;      /* exclusive end = the emission extent (7 words riser-on -> +0x1c:
	                         * 3 nest words + 3 riser words + the final b) */
	uint32_t reload_start;  /* guest addr of the ctx reload region (the stub's branch-back target) */
	uint32_t reload_end;    /* exclusive end one word PAST the bctr (the replaced rfi word + 4) */
	uint32_t armed;         /* 1 iff the riser words were actually emitted (newworld +
	                         * NS_NW_EE_RISER not opted out) — recorded at the rom_patches
	                         * gate's ONE eval site (the same predicate, single-source,
	                         * rev-2 A7 riser-conditional by construction). Primary copy
	                         * only: the staged +0x100000 NK copy has zero visits
	                         * (EE-CHAIN-RECON.md D-1) — no staged window. */
};

/* ExcDeferredEdgeLatch — 1 iff a rising-EE edge at pc must be LATCHED (deferred)
 * rather than fired: pc inside [stub_base, stub_end). Empty window -> never. */
extern int ExcDeferredEdgeLatch(uint32_t pc, uint32_t stub_base, uint32_t stub_end);

/* ExcDeferredEdgeFire — 1 iff a latched edge may FIRE at this block boundary:
 * entry_pc outside BOTH [stub_base, stub_end) and [reload_start, reload_end). */
extern int ExcDeferredEdgeFire(uint32_t entry_pc, uint32_t stub_base, uint32_t stub_end,
                               uint32_t reload_start, uint32_t reload_end);

/* Convert the patch-time static-NanoKernel reload-window end into the exact
 * relocated instruction that replaced ExternalInt6's terminal rfi.  The
 * window contract makes reload_end one word past that instruction.  Returning
 * zero for a non-NanoKernel value keeps callers fail-closed. */
extern uint32_t ExcRelocatedNkRfiPC(uint32_t reload_end);

/* Exact v02.13 predates the later-family ExternalInt6 return shape.  Resolve
 * its direct publication rfi only when the sealed v02.13 reload-window
 * identity is present; zero keeps every other family on its existing seam. */
extern uint32_t ExcV0213ExternalRfiPC(int is_v0213, uint32_t reload_end);

/* Accumulate FlatPageList owners for one physical page without copying the live
 * table.  Each entry is a 68040 Page Descriptor: bit 0 M68pdResident, bit 0x800
 * M68pdInHTAB (upper bits then hold a PTE index, not a frame), frame in the top
 * 20 bits only when resident and not InHTAB -- the same decode as
 * NsVmFlatPageDecode() in vm_page_census.cpp.  Non-resident rows describe no
 * frame and never match; InHTAB rows cannot be resolved without the HTAB and
 * increment *unresolved instead.  Callers accept an inverse mapping only when
 * matches==1 AND unresolved==0 after the complete bounded scan -- matches==1
 * alone is an unearned uniqueness claim (#1665 F1). */
extern void ExcFlatPageMatchObserve(uint32_t physical_page, uint32_t entry,
                                    uint32_t index, uint32_t *matched_index,
                                    uint32_t *matches, uint32_t *unresolved);

/* Emulator-owned deferred-edge state (declaration-only here, the
 * g_exc_entry_table pattern; the pure module never references these —
 * standalone tests stay link-clean): */
extern ExcRiserWindow g_exc_riser_window;   /* defined in rom_patches.cpp (patch-time fill) */
extern uint32_t g_exc_deferred_ee_edge;     /* the latch — defined in ppc-cpu.cpp */
/* Tick-writer fields are appended LAST (house rule). ticks_keepset counts the
 * HandleInterrupt(MODE_68K) host keep-set contribution; ticks_unix60 counts
 * the Unix 60.15 Hz thread's NewWorld host contribution; ticks_guest60 latches
 * nonzero once the signature-discovered authentic ROM `addq.l #1,$16a` is
 * reached. Together
 * they let a paired low-memory Ticks observation distinguish every producer
 * without guessing from endpoint time. ticks_guest_owner is the renewable
 * host-fallback retirement lease. Its publication crosses the tick and CPU
 * threads, so ownership uses release/acquire atomics; the adjacent monotonic
 * evidence counters remain relaxed because they do not publish guest state. */
struct ExcConsumeStats {
	uint32_t deferred, held, fired, ticks_keepset, ticks_unix60;
	uint32_t ticks_guest60, ticks_guest_owner;
};
extern ExcConsumeStats g_exc_consume_stats; /* defined in ppc-cpu.cpp */
extern int ExcIrqConsumeEnabled(void);      /* NS_NW_IRQ_CONSUME gate (default OFF,
                                             * NS_NW_PIC polarity) — ppc-cpu.cpp */

/* Pure, sampled ownership detector for low-memory Ticks. The caller supplies
 * paired monotonic time, Ticks, both host-writer counters, and the authentic-ROM
 * producer reach latch once per ~1 second. Two consecutive intervals must put
 * the real Ticks remainder at 60.15 +/- 1.0 Hz. This is positive ownership
 * evidence, not a wall-clock delay. After acquisition, a valid positive residual
 * renews ownership without certifying its rate; two valid zero-residual intervals
 * release it. A second full-rate writer cannot correct a slow-but-live one. */
struct GuestClockHandoffState {
	uint64_t last_host_us;
	uint32_t last_ticks, last_unix60, last_keepset, last_guest60;
	uint32_t consecutive, missed;
	int initialized;
	/* Legacy renewal's first off-cadence interval. Retained solely for the
	 * explicit same-binary control; never used to correct guest state. */
	uint64_t missed_residual_ticks, missed_guest_us;
};

enum GuestClockHandoffResult {
	GUEST_CLOCK_WAIT = 0,
	GUEST_CLOCK_CLAIM = 1,
	GUEST_CLOCK_RELEASE = 2
};

extern GuestClockHandoffResult GuestClockHandoffObserve(
	GuestClockHandoffState *state, uint64_t host_us, uint32_t ticks,
	uint32_t unix60, uint32_t keepset, uint32_t guest60, int guest_owner);

/* Same detector under NS_TIME_SCALE (#1608). With guest time dilated xS, every
 * guest-time producer (VBL events via the scheduler, the host rider's +S per
 * host tick) advances Ticks S times per host second, so the 60.15 Hz window is
 * applied to GUEST time: residual / (host elapsed * S). time_scale outside
 * 1..16 is treated as 1, matching VirtClockSetTimeScale. time_scale == 1 is
 * exactly GuestClockHandoffObserve. A producer still running at 60 Hz of HOST
 * time under S > 1 is 60/S Hz of guest time and cannot claim ownership.
 * renew_live_writer=false selects the legacy cadence-based renewal for a
 * same-binary control; it never changes acquisition or rate qualification. */
extern GuestClockHandoffResult GuestClockHandoffObserveScaled(
	GuestClockHandoffState *state, uint64_t host_us, uint32_t ticks,
	uint32_t unix60, uint32_t keepset, uint32_t guest60, int guest_owner,
	uint32_t time_scale, bool renew_live_writer = true);

/*
 * The emulator's resolved entry table (defined in sheepshaver_glue.cpp, filled
 * at newworld init from M3A-ENTRY-TABLE.md / NS_EXC_ENTRY). Declaration lives
 * here so consumers (ppc-execute.cpp, the delivery hook) share one typed decl
 * (quality-review M3: no function-scope externs). Declaration-only: the pure
 * module itself never references it — standalone tests stay link-clean.
 */
extern ExcEntryTable g_exc_entry_table;

#ifdef SHEEPSHAVER
/* NS_M18 S3-impl T4 (Operation NewSheep): the sc/program LIVE-vector resolvers
 * (defined in sheepshaver_glue.cpp). Called from execute_syscall / execute_illegal's
 * twi-arm UNDER NkSupervisorEnabled() (default OFF), in place of
 * ExcEnter(&g_exc_entry_table). They resolve the NK's REAL sc/program vector from the
 * LIVE KDP table (SC=KDP+0x390 / PROGRAM=KDP+0x37c — never hardcoded) and ExcEnter
 * re-pointed at the NK vector (the T2 EXT-injection precedent). Returns a transition
 * with pc==EXC_PC_UNRESOLVED iff the KDP slot is uninstalled / poisoned (the NK install
 * has not run — EXPECTED gated-ON pre-S2b; the caller STOPs). Inert at default-OFF
 * (never called paravirtual or gated-OFF newworld). Declared here (the ExcTransition
 * home, shared by glue + ppc-execute.cpp) per the no-function-scope-externs rule. */
/* S3 A1 (KDP-base reconciliation): kdp_base is the NK's LIVE kernel-data base
 * (= (live SDR1 HTAB) - 0x2000), threaded from the trap site — the forge's
 * KERNEL_DATA_BASE (0x68ffe000) is stale once the real NK relocates KDP to RAM-top. */
extern "C" ExcTransition SheepExcSyscallVectorNk(uint32_t restart_pc, uint32_t cur_msr, uint32_t kdp_base);
extern "C" ExcTransition SheepExcProgramVectorNk(uint32_t restart_pc, uint32_t cur_msr, uint32_t kdp_base);
/* The NK-supervisor sc route (sc_sprg3_route.h; DEFAULT ON, NS_EXC_SC_VIA_SPRG3=0 is the
 * escape): returns the transition re-pointed at [sprg3+0x30] and sets *via_sprg3, as the
 * real 0xC00 stub does. Returns kdp_route unchanged with *via_sprg3 false when escaped or
 * when that slot does not resolve (one receipt per fallback reason). r0 is the caller's sc
 * selector, passed in for the receipt (the glue must not touch ppc_cpu here). */
extern "C" ExcTransition SheepExcSyscallRouteSprg3(uint32_t restart_pc, uint32_t cur_msr,
                                                   uint32_t sprg3, uint32_t r0,
                                                   ExcTransition kdp_route, bool *via_sprg3);
/* Foreign-realm physical vector entry (guest_vec_route.h): call only after
 * ns_guest_vec::foreign_route() returned true. Returns `arch` (the caller's ExcEnter
 * transition) re-pointed at the physical vector once its stub checks out; a refusal
 * fail-stops inside with a receipt. Apply with ExcEntryPlan(t): no SPRG/r1/LR writes. */
extern "C" ExcTransition SheepExcGuestVectorRoute(uint32_t vec, ExcTransition arch,
                                                  uint32_t pc, uint32_t msr, uint32_t sprg0,
                                                  uint32_t sprg3, const char *lane);
#endif

#endif /* EXC_CORE_H */
