/*
 *  exc_core.cpp - Machine Layer M3a OEA exception-transition math
 *                 (docs/archive/2026-06/superpowers/plans/2026-06-10-machine-layer-m3a.md §Task 1).
 *
 *  Pure module: no globals, no emulator dependencies, stdint only.
 *  All external state is passed in; all results are returned by value.
 *  See exc_core.h for the mask derivation and design notes.
 */

#include "exc_core.h"

int ExcDataStorageSyndrome(ExcDataStorageCause cause, int is_store,
                           uint32_t *out_dsisr)
{
	if (!out_dsisr)
		return 0;
	uint32_t syndrome = 0u;
	switch (cause) {
	case EXC_DSI_TRANSLATION_MISS:
		syndrome = 0x40000000u; /* DSISR bit 1 */
		break;
	case EXC_DSI_PROTECTION:
		syndrome = 0x08000000u; /* DSISR bit 4 */
		break;
	case EXC_DSI_UNSUPPORTED_DIRECT_STORE:
		syndrome = 0x04000000u; /* 7400 DSISR bit 5 */
		break;
	default:
		return 0;
	}
	if (is_store)
		syndrome |= 0x02000000u; /* DSISR bit 6 */
	*out_dsisr = syndrome;
	return 1;
}

int ExcInstructionStorageSyndrome(ExcInstructionStorageCause cause,
                                  uint32_t interrupted_msr,
                                  uint32_t *out_srr1)
{
	if (!out_srr1)
		return 0;
	uint32_t cause_bit = 0u;
	switch (cause) {
	case EXC_ISI_TRANSLATION_MISS:
		cause_bit = 0x40000000u; /* SRR1 bit 1 */
		break;
	case EXC_ISI_NO_EXECUTE:
	case EXC_ISI_UNSUPPORTED_DIRECT_STORE:
	case EXC_ISI_GUARDED:
		cause_bit = 0x10000000u; /* 7400 SRR1 bit 3 */
		break;
	case EXC_ISI_PROTECTION:
		cause_bit = 0x08000000u; /* SRR1 bit 4 */
		break;
	default:
		return 0;
	}
	*out_srr1 = (interrupted_msr & EXC_SRR1_KEEP_MASK) | cause_bit;
	return 1;
}

uint32_t ExcKdpShimCrSplice(uint32_t srr1, uint32_t current_cr)
{
	return (srr1 & 0x0fff0000u) | (current_cr & ~0x0fff0000u);
}

ExcTransition ExcEnter(uint32_t cur_pc_restart, uint32_t cur_msr,
                       ExcClass cls, const ExcEntryTable *tbl)
{
	ExcTransition t;

	/* SRR0: DEC/EXT save the restart PC verbatim (not-yet-executed block start),
	 * DSI saves the faulting instruction, and ISI saves the failed fetch EA.
	 * SC saves pc+4: the instruction after the sc (the sc itself is cur_pc_restart).
	 * PROGRAM (trap type) saves the trap instruction itself verbatim — PEM:
	 * SRR1 bit 15 = 0 means SRR0 points AT the offending instruction. */
	t.srr0 = (cls == EXC_SC) ? cur_pc_restart + 4u : cur_pc_restart;

	/* SRR1: capture VEC plus the low 16 bits of the pre-exception MSR.
	 * PROGRAM additionally sets the PEM trap cause bit (FE1F-service-surface
	 * Task A; the masks themselves are LAW and unchanged). */
	t.srr1 = cur_msr & EXC_SRR1_KEEP_MASK;
	if (cls == EXC_PROGRAM)
		t.srr1 |= EXC_SRR1_PROGRAM_TRAP;

	/* New 7400 handler MSR: clear the entry-mask bits, preserve ME/IP/ILE,
	 * and select handler LE from ILE.  In plain terms, an exception cannot
	 * inherit user/vector/performance state or the interrupted endian bit just
	 * because the supported Mac normally leaves those fields zero. */
	t.msr = cur_msr & ~EXC_MSR_CLEAR_MASK;
	if (cur_msr & 0x00010000u) /* ILE */
		t.msr |= 0x00000001u; /* LE */
	else
		t.msr &= ~0x00000001u;

	/* Dispatch target: SC uses syscall_entry; PROGRAM uses program_entry; DSI
	 * uses data_storage_entry; ISI uses instruction_storage_entry;
	 * EXT consumes external_entry WHEN NONZERO and falls back to interrupt_entry
	 * when 0 (Wave-2 W2-3, the deliberate U12 flip — Q-W2 verdict: the NK
	 * discriminates interrupt sources by ENTRY POINT; the published EXT handler
	 * [KDP+0x374]=0x50314880 is a distinct body from the DEC delivery target.
	 * EE-CHAIN-RECON.md §W2S-2. Zero-field tables keep the pre-W2-3 shared-entry
	 * behavior — aggregate initializers stay valid); DEC uses interrupt_entry.
	 * 0 in the resolved entry -> EXC_PC_UNRESOLVED (caller handles via NS_EXC_SC
	 * knob; for PROGRAM/EXT the caller's loud capture-abort handles it). */
	uint32_t entry = (cls == EXC_SC)      ? tbl->syscall_entry
	               : (cls == EXC_PROGRAM) ? tbl->program_entry
	               : (cls == EXC_DATA_STORAGE) ? tbl->data_storage_entry
	               : (cls == EXC_INSTRUCTION_STORAGE)
	                                      ? tbl->instruction_storage_entry
	               : (cls == EXC_VECTOR_UNAVAILABLE)
	                                      ? tbl->vector_unavailable_entry
	               : (cls == EXC_ALIGNMENT) ? tbl->alignment_entry
	               : (cls == EXC_EXTERNAL && tbl->external_entry != 0)
	                                      ? tbl->external_entry
	                                      : tbl->interrupt_entry;
	t.pc = entry ? entry : EXC_PC_UNRESOLVED;

	return t;
}

/* Wave-2 W2-0: the delivery-gate composition, extracted verbatim from
 * sheepshaver_cpu::deliver_pending_dec_exception (sheepshaver_glue.cpp).
 * THE GATE ORDER IS CONTRACT (pending -> depth -> EE -> native): the exc=
 * telemetry tuple counts per-gate. See the header for the caller obligations
 * (latch discipline, counter mapping, lazy run-mode sampling). */
ExcDecision ExcDeliveryDecision(int pending, int execute_depth,
                                uint32_t msr, uint32_t run_mode_word)
{
	if (!pending)
		return EXC_DECIDE_NONE;
	/* Deliverability rule (MACHINE-LAYER-PLAN §2d): never deliver inside
	 * nested executes — depth 1 means the outermost execute(). */
	if (execute_depth != 1)
		return EXC_DECIDE_DEFER_DEPTH;
	if (!ExcDeliverable(msr))
		return EXC_DECIDE_DEFER_EE;
	/* M6a rung-2 W2 DEC fence: defer while a MixedMode native excursion is in
	 * flight ([XLM_RUN_MODE] != 0) — the KDP register-save shim would save into
	 * the world-flip block the NK switch-back is about to rewrite. */
	if (run_mode_word != 0)
		return EXC_DECIDE_DEFER_NATIVE;
	return EXC_DECIDE_DELIVER;
}

/* Wave-2 W2-0: the EE-edge re-raise predicate (mtmsr / rfi / nested-return).
 * Fires iff a rising EE edge meets an outstanding pending condition. */
int ExcEdgeReRaise(uint32_t old_msr, uint32_t new_msr, int pending)
{
	return !(old_msr & 0x8000u) && (new_msr & 0x8000u) && pending;
}

/* M8 slot-4 consumption Task A: the deferred-EE-edge window predicates
 * (rfi-atomicity emulation — see exc_core.h block comment). Pure; the windows
 * are passed in (single source: rom_patches.cpp's patch-time fill of
 * g_exc_riser_window). All windows are half-open [base, end); an empty window
 * (base == end == 0, riser not armed) can never latch and always fires. */
int ExcDeferredEdgeLatch(uint32_t pc, uint32_t stub_base, uint32_t stub_end)
{
	return pc >= stub_base && pc < stub_end;
}

int ExcDeferredEdgeFire(uint32_t entry_pc, uint32_t stub_base, uint32_t stub_end,
                        uint32_t reload_start, uint32_t reload_end)
{
	if (entry_pc >= stub_base && entry_pc < stub_end)
		return 0;   /* still inside the riser stub */
	if (entry_pc >= reload_start && entry_pc < reload_end)
		return 0;   /* still inside the ctx reload region (bctr not yet taken) */
	return 1;       /* past the bctr — the resume PC is real, fire now */
}

uint32_t ExcRelocatedNkRfiPC(uint32_t reload_end)
{
	/* The Trampoline relocates the static 0x50xxxxxx NanoKernel copy down by
	 * 0x4f400000.  Accept only a complete static-NK reload window; malformed or
	 * unpublished runtime metadata must never select an arbitrary instruction. */
	const uint32_t reloc_delta = 0x4f400000u;
	if (reload_end < 0x50000004u || reload_end > 0x50400000u)
		return 0;
	return reload_end - 4u - reloc_delta;
}

uint32_t ExcV0213ExternalRfiPC(int is_v0213, uint32_t reload_end)
{
	/* Require both the sealed ROM identity and its derived reload-window value;
	 * a future manifest reusing the numeric end must not inherit this seam.
	 * Its ExternalInt6 path publishes EmuIntLevel at static 0x5032152c and
	 * reaches its return at 0x50321570; the relocated execution address is
	 * 0x00f21570.  Do not generalize this older-family instruction identity. */
	return is_v0213 && reload_end == 0x5031f8d4u ? 0x00f21570u : 0u;
}

void ExcFlatPageMatchObserve(uint32_t physical_page, uint32_t entry,
                             uint32_t index, uint32_t *matched_index,
                             uint32_t *matches, uint32_t *unresolved)
{
	if (!matched_index || !matches || (physical_page & 0xfffu))
		return;

	/* A FlatPageList entry is a 68040 Page Descriptor, NOT a bare frame.  Decode
	 * it the way this repo's own NsVmFlatPageDecode() (vm_page_census.cpp) does,
	 * because the two disagreed and only one of them was right (#1665 F1).
	 *
	 * WHY (technical): M68pdResident is bit 0 and M68pdInHTAB is bit 0x800.
	 *  - Resident clear  -> the row describes NO frame.  Its upper bits are stale
	 *    residue, not an owner.  On the measured v02.27 arm (addresses.tsv, the
	 *    0x0037c000 row) 227,624 of 261,888 rows are non-resident and carry
	 *    `frame|0x120` -- every one of them could false-match a physical page
	 *    under the old `(entry & 0xfffff000) == physical_page` test.
	 *  - InHTAB set -> bits 12..31 are a PTE INDEX, one PTEG apart, not a frame.
	 *    Admitting that index as an address is the exact error NsVmFlatPageDecode
	 *    warns about in its own comment.  1,976 rows on that arm are InHTAB.
	 * WHY (plain): the old test would hand the caller a confident "unique owner"
	 * derived from a row that owns nothing, and the caller turns that answer into
	 * a guest page number.  A wrong page here is a wrong pointer given to the NK.
	 *
	 * Resolving an InHTAB row needs the HTAB, which this pure observer has no
	 * access to by design.  So it is counted as UNRESOLVED rather than silently
	 * skipped: a skip would let the scan report matches==1 while an undecidable
	 * row might have been the real owner, which is an unearned uniqueness claim.
	 * Callers must refuse on unresolved != 0.  Passing NULL for `unresolved` is
	 * accepted only so non-deciding probes can share this function; a caller that
	 * acts on the result and passes NULL is asserting it has ruled InHTAB rows
	 * out by other means.
	 *
	 * WHAT THIS DOES NOT ESTABLISH: nothing about whether the matched row is the
	 * page's *current* owner, and nothing about rows outside the caller's scan
	 * bound.  It decides one row at a time. */
	if (!(entry & 0x1u))              /* M68pdResident clear: describes no frame */
		return;
	if (entry & 0x800u) {             /* M68pdInHTAB: upper bits are a PTE index */
		if (unresolved && *unresolved != 0xffffffffu)
			(*unresolved)++;
		return;
	}
	if ((entry & 0xfffff000u) != physical_page)
		return;
	*matched_index = index;
	if (*matches != 0xffffffffu)
		(*matches)++;
}

GuestClockHandoffResult GuestClockHandoffObserve(
	GuestClockHandoffState *state, uint64_t host_us, uint32_t ticks,
	uint32_t unix60, uint32_t keepset, uint32_t guest60, int guest_owner)
{
	return GuestClockHandoffObserveScaled(state, host_us, ticks, unix60, keepset,
	                                      guest60, guest_owner, 1u);
}

GuestClockHandoffResult GuestClockHandoffObserveScaled(
	GuestClockHandoffState *state, uint64_t host_us, uint32_t ticks,
	uint32_t unix60, uint32_t keepset, uint32_t guest60, int guest_owner,
	uint32_t time_scale, bool renew_live_writer)
{
	if (time_scale < 1u || time_scale > 16u)
		time_scale = 1u;
	if (!state->initialized) {
		state->initialized = 1;
		state->last_host_us = host_us;
		state->last_ticks = ticks;
		state->last_unix60 = unix60;
		state->last_keepset = keepset;
		state->last_guest60 = guest60;
		state->consecutive = 0;
		state->missed = 0;
		state->missed_residual_ticks = 0;
		state->missed_guest_us = 0;
		return GUEST_CLOCK_WAIT;
	}

	const bool host_time_advanced = host_us > state->last_host_us;
	const uint64_t elapsed_us = host_us - state->last_host_us;
	const uint32_t ticks_delta = ticks - state->last_ticks;
	const uint32_t unix_delta = unix60 - state->last_unix60;
	const uint32_t keepset_delta = keepset - state->last_keepset;

	state->last_host_us = host_us;
	state->last_ticks = ticks;
	state->last_unix60 = unix60;
	state->last_keepset = keepset;
	state->last_guest60 = guest60;

	/* The periodic sampler should span about one second. Reject time resets,
	 * startup fragments, and long scheduling gaps instead of widening truth. */
	bool sample_valid = host_time_advanced && elapsed_us >= 900000u && elapsed_us <= 1100000u;
	const uint32_t host_delta = unix_delta + keepset_delta;
	if (ticks_delta < host_delta)
		sample_valid = false; /* low-memory reset or a writer race: not ownership proof */

	const uint32_t residual = sample_valid ? ticks_delta - host_delta : 0u;
	/* The r24 observer runs at PPC translated-block boundaries, not at every
	 * 68k instruction. It can prove that the signature-derived producer was
	 * reached, but it cannot count every execution when the addq lies inside a
	 * translated block. Measure cadence from the real observable instead:
	 * low-memory Ticks minus every named host contribution. */
	/* guest60 is a process-lifetime reach latch, not a per-tick counter. In-process
	 * Restart retains it, but each reset handoff still has to re-prove two fresh
	 * residual-cadence intervals before retiring the host writers again. */
	const bool producer_reached = guest60 != 0u;
	/* milli-Hz = ticks * 1e9 / microseconds. Target 60.15 Hz +/- 1 Hz of GUEST
	 * time. The sampling window above stays in host time (it bounds scheduler
	 * jitter of this host thread); only the cadence is judged against guest time,
	 * which is host elapsed * time_scale. At scale 1 this is the historical value. */
	const uint64_t guest_elapsed_us = elapsed_us * (uint64_t)time_scale;
	const uint64_t guest_millihz = guest_elapsed_us
	                              ? (uint64_t)residual * 1000000000ull / guest_elapsed_us
	                              : 0u;
	const bool cadence_valid = sample_valid && producer_reached &&
	                           guest_millihz >= 59150u && guest_millihz <= 61150u;

	if (guest_owner) {
		/* #1869: a live residual is not a stopped clock. Once acquisition has
		 * authenticated the guest writer, adding a full-rate host rider to a
		 * slow (or fast) producer compounds its error instead of repairing it.
		 * This renews ownership, NOT rate qualification: acquisition and e2e
		 * tolerances remain strict. Two valid zero-residual intervals still
		 * release below; invalid windows cannot establish a stopped writer.
		 * The explicit legacy-policy control keeps the old decision executable
		 * for same-binary comparisons; it is not an alternate acceptance rule. */
		if (renew_live_writer && sample_valid && residual > 0u) {
			state->missed = 0u;
			state->missed_residual_ticks = 0u;
			state->missed_guest_us = 0u;
			state->consecutive = 0u;
			return GUEST_CLOCK_WAIT;
		}
		/* Ownership is a lease, not a permanent mode bit. Exact v02.13 can run
		 * the authentic writer at 60 Hz long enough to pass acquisition and then
		 * stop scheduling it. In legacy mode, two bad samples release the lease
		 * unless their combined residual has the original valid cadence. #1855's
		 * 58/62-tick split is healthy over both intervals: resuming the rider there
		 * double-counts time while the guest continues writing. This exception is
		 * renewal only, not acquisition evidence or permission to widen the rate
		 * band. Two stopped intervals still release on the second observation.
		 * Invalid windows break the pair; never average across a scheduling gap. */
		if (!sample_valid || cadence_valid) {
			state->missed = 0u;
		} else if (state->missed == 1u) {
			const uint64_t pair_us = state->missed_guest_us + guest_elapsed_us;
			const uint64_t pair_millihz =
			    (state->missed_residual_ticks + residual) * 1000000000ull / pair_us;
			state->missed = producer_reached && pair_millihz >= 59150u &&
			                pair_millihz <= 61150u ? 0u : 2u;
		} else {
			state->missed = state->missed >= 2u ? 2u : 1u;
		}
		state->missed_residual_ticks = residual;
		state->missed_guest_us = guest_elapsed_us;
		state->consecutive = 0u;
		return state->missed >= 2u ? GUEST_CLOCK_RELEASE : GUEST_CLOCK_WAIT;
	}

	state->missed = 0u;
	state->consecutive = cadence_valid ? state->consecutive + 1u : 0u;
	return state->consecutive >= 2u ? GUEST_CLOCK_CLAIM : GUEST_CLOCK_WAIT;
}

void ExcRfi(uint32_t srr0, uint32_t srr1, uint32_t cur_msr,
            uint32_t *out_pc, uint32_t *out_msr)
{
	/* PC: SRR0 with low 2 bits cleared (OEA requirement; PPC is always word-aligned). */
	*out_pc = srr0 & ~3u;

	/* MSR: EXC_RFI_MSR_MASK bits (including VEC and PMM) come from SRR1;
	 * remaining bits come from the handler's current MSR. POW is never restored. */
	*out_msr = (srr1 & EXC_RFI_MSR_MASK) | (cur_msr & ~EXC_RFI_MSR_MASK);
}
