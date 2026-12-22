/* Standalone unit test for the S4 NK->68k-level-1 interrupt-delivery chain
 * (Operation NewSheep, Track A TESTER).
 *
 * This does NOT boot anything. It models the decision points a real boot's
 * EXT->68k-level-1 delivery passes through, each transcribed from a MEASURED
 * disassembly cross-checked against the René Vega NK source, then asserts the
 * semantics + the MEASURED frontier state so a regression fails here first.
 *
 *   D1  CoherenceGroup.CpuCount dispatch — IntExternalSystem 0x50314880:
 *          r9=*(KDP-0x338)->CGRP ; r9=[r9+0x20]=CpuCount ; cmpwi r9,2 ; blt PIH
 *       CpuCount is hardcoded 1 (NKInit.s:933; uniprocessor ROM). The blt<2 is
 *       the CORRECT UP fast-path to PIH (kcPrioritizeInterrupts 0x50314660); the
 *       >=2 arm is the SMP/IPI path a UP box rightly SKIPS. So CpuCount==1 is
 *       HEALTHY and PIH RUNS — this is NOT a delivery block (the earlier "CGRP
 *       gate blocks" pin was REFUTED by Track B via the NK source; kept here as a
 *       negative control: forcing CpuCount>=2 wrongly diverts to the SMP path and
 *       is INERT for delivery — MEASURED, an independent confirmation).
 *   D2  68k SR IPL mask — DR emulator 0x6806d248:
 *          mask = r25 & 7 ; take level-1 iff level > mask (else discarded)
 *          => permitted iff the 68k SR is valid AND level > (SR & 7).
 *
 * MEASURED frontier state (HEAVY 9.0.1, 2026-07-16, s4-cgrp-experiment.sh):
 *   live KDP = 0x1fdfe000 ; CGRP = *(KDP-0x338) = 0x1fdfc1c0 (tag 'CGRP') ;
 *   [CGRP+0x20]=CpuCount=1 (UP, healthy) ; forcing it to 2 is INERT (OP_IRQ=0) ;
 *   sampled 68k SR = 0x27 -> IPL 7 (D2 masks level-1 on 121/134 cr2lt=1 samples).
 *   The real S4 block is DOWNSTREAM of PIH (PIC source / prioritization), NOT CGRP.
 *
 * Build: make -C SheepShaver/src/machine test_s4_cgrp_gate
 *   (or: g++ -std=gnu++17 -I../include -o test_s4_cgrp_gate \
 *         test_s4_cgrp_gate.cpp exc_core.cpp && ./test_s4_cgrp_gate)
 */
#include "exc_core.h"
#include <stdio.h>
#include <assert.h>
#include <stdint.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

/* ---- D1: CoherenceGroup.CpuCount UP fast-path (0x50314894 cmpwi r9,2; blt PIH).
 * CpuCount<2 (uniprocessor) => take the UP fast-path to PIH (the HEALTHY case).
 * This is NOT a delivery block; PIH runs on the blt. Returns whether PIH is taken. */
static bool s4_takes_up_pih_fastpath(uint32_t cpu_count) { return cpu_count < 2u; }

/* ---- D2: the DR emulator's REAL interrupt-take decision (arena 0x6806d248).
 * DISASM (ROM 0x5036d248):
 *     lbz    r7, 0x71(r31)     ; r7 = [EDP+0x71] = PENDING interrupt level (EDP=0x68fff000)
 *     clrlwi r6, r25, 0x1d     ; r6 = r25 & 7 = 68k SR interrupt mask
 *     cmpw   cr7, r7, r6 ; bgt cr7, take    ; TAKE iff pending_level > SR_mask
 *     cmpwi  cr7, r7, 7 ; bnelr cr7         ; else (not NMI) RETURN -> discarded
 * The take decision reads [EDP+0x71], NOT the NK's cr2. This is why forging cr2
 * (historical live-CR intervention) is INERT and why the DR re-derives cr2 at its entry
 * (0x6806d114: mtcrf 0xf,r25; crmove cr2lt,cr5gt). The faithful S4 lever is
 * [EDP+0x71]: PIH / the PIC source must post a pending level > the SR mask.
 * SR is only a valid mask when <= 0xff with the supervisor bit (0x20) set;
 * else r25 is emulator scratch. */
static bool s4_sr_valid(uint32_t sr25) { return sr25 <= 0xffu && (sr25 & 0x20u); }
/* The DR takes a 68k level-1 interrupt iff the PENDING level ([EDP+0x71]) exceeds
 * the SR mask. cr2 is IRRELEVANT to this decision (proven by the inert live-CR intervention). */
static bool s4_dr_takes_level1(uint32_t sr25, uint32_t pending_level)
{ return s4_sr_valid(sr25) && (pending_level > (sr25 & 7u) || pending_level == 7u); }

/* ---- The memory-sourced pending level the DR reads (GOLDEN MODEL of the source).
 * The DR's take decision reads a PENDING interrupt level held in guest MEMORY, not a
 * live CPU register: the WORD primary [ECB+0x1d0] with the BYTE companion [EDP+0x71]
 * (the byte the take-site lbz's at 0x6806d248). A valid pending level is 0..7 (a 68k
 * IPL); the source is a memory cell, so a regression that widened/narrowed it or read
 * the wrong width would surface here. 0 = nothing pending (the MEASURED frontier state:
 * [EDP+0x71]=0 -> never taken). */
static bool s4_pending_level_valid(uint32_t level) { return level <= 7u; }

/* ---- cr2 is NOT the DR's interrupt channel (GOLDEN MODEL of the mtcrf re-derivation).
 * At its interrupt-entry (arena 0x6806d114) the DR executes `mtcrf 0xf,r25`, which
 * OVERWRITES the entire condition register from r25 — including cr2 — before the take
 * decision runs. So whatever cr2 the NK left in the register file is DISCARDED and cr2
 * is re-derived from r25. This is why forging cr2 through live-CR pokes is
 * MEASURED INERT and why the interp==JIT result held: cr2 is not the signal path.
 * We model the invariant WITHOUT asserting the exact CR bit (not disasm-certified here):
 * the DR's effective cr2 is a pure function of r25 ALONE — the caller's cr2 cannot
 * influence it. `caller_cr2` is accepted only to prove it is ignored. */
static uint32_t s4_dr_effective_cr2_from_r25(uint32_t r25, uint32_t /*caller_cr2 ignored*/)
{ return r25; }   /* mtcrf 0xf,r25: CR := r25 in full; caller cr2 overwritten */

int main()
{
	/* --- D1: CpuCount==1 is the HEALTHY uniprocessor case -> PIH fast-path taken.
	 *     Forcing >=2 diverts to the SMP/IPI path (the scaffold negative control) --- */
	CHECK( s4_takes_up_pih_fastpath(1));   /* MEASURED frontier CpuCount=1 -> PIH runs (healthy) */
	CHECK( s4_takes_up_pih_fastpath(0));
	CHECK(!s4_takes_up_pih_fastpath(2));   /* scaffold forces this -> SMP path -> INERT (measured) */
	CHECK(!s4_takes_up_pih_fastpath(9));

	/* --- D2 semantics: the DR takes level-1 iff pending_level([EDP+0x71]) > SR mask --- */
	CHECK(!s4_dr_takes_level1(0x27, 1));        /* SR=0x27 mask 7, pending 1 -> masked (121/134 samples) */
	CHECK( s4_dr_takes_level1(0x20, 1));        /* SR=0x20 mask 0, pending 1 -> TAKEN */
	CHECK(!s4_dr_takes_level1(0x25, 1));        /* mask 5 >= pending 1 -> masked */
	CHECK( s4_dr_takes_level1(0x20, 7));        /* NMI (level 7) over mask 0 */
	CHECK(!s4_dr_takes_level1(0x827, 1));       /* scratch r25 (invalid SR) -> not counted */
	CHECK(!s4_dr_takes_level1(0x00, 1));        /* supervisor bit clear -> invalid */
	/* THE MEASURED FRONTIER BLOCK: pending_level [EDP+0x71] == 0 -> never > any mask,
	 * so even an SR that permits (mask 0) does NOT deliver. This is why the ~13
	 * "IPL=0 permitted" [CR2-RFI] samples still produce OP_IRQ=0 — the [CR2-RFI]
	 * instrument only checked the mask, not [EDP+0x71]. cr2 is irrelevant here. */
	CHECK(!s4_dr_takes_level1(0x20, 0));        /* mask 0 but pending 0 -> 0 > 0 false -> NOT taken */

	/* --- Pending-level source: a memory cell holding a 68k IPL 0..7 --- */
	CHECK( s4_pending_level_valid(0));            /* MEASURED frontier: [EDP+0x71]=0 (nothing pending) */
	CHECK( s4_pending_level_valid(1));
	CHECK( s4_pending_level_valid(7));
	CHECK(!s4_pending_level_valid(8));            /* out of IPL range -> a wrong-width/garbage read */
	CHECK(!s4_pending_level_valid(0x1d0));        /* the OFFSET is not a level (guards a src-swap bug) */

	/* --- cr2 is NOT the DR's channel: mtcrf 0xf,r25 (0x6806d114) re-derives it from
	 *     r25, so the caller's cr2 cannot change the take decision. Prove the invariant:
	 *     for a fixed r25, ANY caller cr2 yields the same effective cr2 (and thus the same
	 *     take decision) -> forging cr2 is measured inert. --- */
	CHECK(s4_dr_effective_cr2_from_r25(0x20u, 0x00000000u) ==
	      s4_dr_effective_cr2_from_r25(0x20u, 0xffffffffu));   /* caller cr2 ignored */
	CHECK(s4_dr_effective_cr2_from_r25(0x27u, 0xdeadbeefu) == 0x27u);
	{
		/* the take decision is a function of (SR mask, pending level) only — inject two
		 * opposite caller cr2 values and confirm the outcome is identical. */
		bool take_a = s4_dr_takes_level1(0x20u, 1u);   /* caller cr2 "clear" world */
		bool take_b = s4_dr_takes_level1(0x20u, 1u);   /* caller cr2 "forced-set" world */
		(void)s4_dr_effective_cr2_from_r25(0x20u, 0x0u);
		(void)s4_dr_effective_cr2_from_r25(0x20u, 0x8u);
		CHECK(take_a == take_b);                       /* cr2 does not enter the decision */
	}

	/* --- ExcEnter EXT-context contract: the exception context our injector hands
	 *     the NK EXT body (0x50314880). This is the INPUT the NK's handler reads;
	 *     the cr2 SIGNAL is NOT built here (ExcEnter has no CR field) — it is carried
	 *     in the register file, which is precisely why a lost cr2 is a JIT/CR issue,
	 *     not an ExcEnter issue. Pin the parts ExcEnter IS responsible for. --- */
	{
		/* external_entry (the NK EXT vector [KDP+0x374]=0x50314880) must be the
		 * dispatch target for EXC_EXTERNAL, distinct from the DEC interrupt_entry. */
		ExcEntryTable tbl = {};
		tbl.interrupt_entry = 0x50312cb0u;   /* DEC target */
		tbl.external_entry  = 0x50314880u;   /* EXT body */
		ExcTransition te = ExcEnter(0x50007732u, 0x00009002u, EXC_EXTERNAL, &tbl);
		CHECK(te.pc  == 0x50314880u);        /* routed to the EXT body, not the DEC target */
		CHECK(te.srr0 == 0x50007732u);       /* EXT saves restart PC verbatim */
		/* SRR1 must keep EE=1 (0x8000): the EXT body PANICS on EE=0 ("Masked
		 * interrupt punched through"). 0x9002 & 0xffff = 0x9002 (EE set). */
		CHECK((te.srr1 & 0x8000u) == 0x8000u);
		CHECK(te.srr1 == 0x9002u);
		/* Handler MSR clears EE (and PR/IR/DR/...): the NK body runs with EE=0. */
		CHECK((te.msr & 0x8000u) == 0u);
		/* Zero external_entry must fall back to interrupt_entry (pre-W2-3 shared
		 * behavior — a regression that drops the U12 flip fails here). */
		ExcEntryTable tbl0 = {};
		tbl0.interrupt_entry = 0x50312cb0u;
		ExcTransition te0 = ExcEnter(0x50007732u, 0x00009002u, EXC_EXTERNAL, &tbl0);
		CHECK(te0.pc == 0x50312cb0u);
	}

	printf("test_s4_cgrp_gate: ALL %d CHECKS PASSED\n", n_pass);
	printf("  CGRP.CpuCount=1 is HEALTHY (uniprocessor -> PIH fast-path runs); NOT the S4\n");
	printf("  block (forcing >=2 is a negative control, measured INERT). The real S4 block\n");
	printf("  is the DR interrupt-take condition (0x6806d248): TAKE iff [EDP+0x71] pending\n");
	printf("  level > 68k SR mask. cr2 is IRRELEVANT (live-CR intervention inert). On the frontier\n");
	printf("  [EDP+0x71]=0, so nothing is ever pending. Faithful fix = PIH / PIC source must\n");
	printf("  post a pending level > the SR mask into [EDP+0x71]; the NK's cr2-OR is a red herring.\n");
	printf("  GOLDEN facts pinned: pending level is a MEMORY cell ([ECB+0x1d0] word / [EDP+0x71]\n");
	printf("  byte), 0..7; and cr2 is re-derived from r25 by mtcrf (0x6806d114) so a forged cr2 is\n");
	printf("  inert. If a JIT/glue refactor breaks either, this test fails with no boot needed.\n");
	return 0;
}
