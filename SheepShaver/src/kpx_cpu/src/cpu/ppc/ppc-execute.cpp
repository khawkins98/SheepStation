/*
 *  ppc-execute.cpp - PowerPC semantics
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"
#ifdef __has_include
#if __has_include("ns_diagnostics_gate.h")
#include "ns_diagnostics_gate.h"
#endif
#endif
#ifndef NS_ENABLE_DIAGNOSTICS
#define NS_ENABLE_DIAGNOSTICS 1
#endif
#include "ns_copy_call_observer.h"
#include "ns_dispatch_observe.h"   /* #2927 WP5 C1 */
#include "ns_jit_flush_latch.h"    /* #2967 */
#include "ns_jit_flush_gap.h"      /* #2967 NS_JIT_FLUSH_GAP_CENSUS (default off) */
#include "ns_xlate_fetch_memo.h"    /* #2871/#2927: fetch-class memo entry, shared with the JIT */

#include <stdio.h>
#include <stddef.h>    /* offsetof: the fetch-memo layout pins (#2871 perf3) */
#include <math.h>
#include <time.h>
#include <dlfcn.h>     /* dladdr: the alias-tail receipt names its host caller */
#ifdef __MINGW64__
#include <fenv.h>
#endif
#include "cpu/vm.hpp"
#include "ns_exit_dumps.h"       /* #1366 E2: named end-of-run dump */
#include "host_mapping_probe.h"  /* #2588: [FAULT-HANDOFF] forge-page probe */
#include "ns_instrument_guard.h" /* #1366 E2: Arming/Measure guards */
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-bitfields.hpp"
#include "cpu/ppc/ppc-operands.hpp"
#include "cpu/ppc/ppc-operations.hpp"
#include "cpu/ppc/ppc-execute.hpp"
#if PPC_ENABLE_FPU_EXCEPTIONS
#include "cpu/ppc/ppc-fp-adjusted-division.hpp"
#include "cpu/ppc/ppc-fused-adjusted.hpp"
#endif

extern "C" int ns_jit_gap_target_armed(void);
extern "C" int ns_jit_gap_target_state;
extern "C" void ns_jit_gap_target_observe(uint32_t, uint32_t, uint32_t,
	uint32_t, uint32_t, int, const char *);

#ifndef SHEEPSHAVER
#include "basic-kernel.hpp"
#endif

#ifdef SHEEPSHAVER
#include "main.h"
#include "prefs.h"
#include "machine_profile.h"
#include "pseudo_kernel.h"   /* #2847 PK-0 trap/sc seam */
#include "ns_2337_shutdown_history.h"
#include "ns_chrp_transition_observer.h"
#include "ns_native_transition_observer.h"
#include "ns_passive_caller_observer.h"
#include <algorithm>   /* swap_ranges: swap_register_bank */
#include <new>
#include <unistd.h>
#include "rom_patches.h"
#include "virt_clock.h"
#include "exc_core.h"
#include "exc_entry_plan.h"
#include "ns_exc_ring_hook.h"   /* NS_EXC_RING applier hook (default off) */
#include "sc_sprg3_route.h"    /* sc entry: [SPRG3+0x30] and the stub's r1/LR */
#include "guest_vec_route.h"   /* foreign realm: enter the physical vector (NS_EXC_GUEST_VECTORS) */
#include "wp4_ext_trial.h"
#include "wp4_dec_frame.h"
#include "wp4_context_return.h"
#include "wp4_path_census.h"
#include "wp4_context_native.h"
#ifdef SHEEPSHAVER
extern "C" {
alignas(8) uint64_t ns_wp4_native_fault_ordinal=0;
uint32_t ns_wp4_native_fault_armed=0;
}
#endif
#include "ns_wp3.h"
#include "ns_wp3_trap_latch.h"
#include "ns_wp3_rfi_latch.h"
#include "wp4_program_witness.h"
#include "ns_wp4_program_exc.h"
#ifdef SHEEPSHAVER
#include "ns_cpu_model.h"
extern uint32 PVR;
#endif
#include "nk_kdp.h"
#include "nk_mmu_trace.h"
#include "ns_detlog.h"         /* #1938 Stage A: NS_DETLOG determinism event log */
#include "ns_virt_tick.h"      /* #1950 NS_VIRT_TICK=icount: nap warp + pacing */
#include "ns_virt_events.h"    /* #1999/#2000 NS_VIRT_EVENTS=cpu: a queued host event ends a nap */
#include "ns_lowmem_write_obs.h" /* #1959: NS_LOWMEM_WRITE_OBS aliased low-memory writes */
#include "ns_fp_tbstore_watch.h" /* #1959 step 2: NS_FP_TBSTORE_WATCH timebase-double stores */
#include "guest_clock.h"       /* #1981 NS_GUEST_CLOCK=cpu: nap slices credit guest time */
#include "cpu_pace.h"
#include "timer.h"             /* #2001 NS_NAP_TICKLESS: idle_wait_kick_ns */
#include "cpu_emulation.h"
#include "paged_mmu_live.h"   /* S1 T3: live MMU shadow interception wrappers */
#include "vm_shadow_map.h"
#include "vm_data_realm.h"
#include "ns_observer_snapshot_lock.h"
#include "mmio_bus.h"
#include "phase_ledger_widths.h"
#include "nk_dr_boundary_observer.h"
#include "../../../guest_dsi_live.h"
#include "guest_data_mmu_live.hpp"
#include "core99_native_route.hpp"
#include "edp_redirect.h"          /* #1620: forge EDP/KDP page redirect (W-A seam, exit reports) */
#include "ns_kdp_inforec_alias.h"  /* #2871: Coherent VM-on live-KDP InfoRecord alias */
#include "ns_irp_redirect.h"       /* #2927/#2871: WP3-K Stage 8 4 KiB IRP XLATE aperture redirect */
#include "ns_jit_exit_census.h"    /* #15 / Track 3.4 xlate_slow breakdown */
#include "ns_xlate_multi_straddle.h" /* Track 3.4 2-page lmw/stmw RAM straddle helper */
#include "../../../guest_isi_live.h"
#include "../../../opcode_test_authority.h"
#include "ppc_memory_realm.h"
#include "ns_contract_tripwire.h"   /* #2927 WP2: NS_CONTRACT_TRIPWIRE counters */
#include "ns_wp3_phase.h"
#include "ns_wp3_line_witness.h"
#include "ns_wp3.h"
#include "trampoline_loader.h"     /* #2927 WP2: v02.28-only relocation classification */
#include "ns_architecture.h"       /* #3256 arena-poll scope */
#include "ns_guest_vm.h"            /* #3451: the published guest VM policy */
#include "ns_actual_tail_scalar.h"
#include "ns_lodr_value_journal.h"
#include "ns_nk_copy_dsisr_trace.h"   /* #1170 Task-1.0: read-only DSISR-at-fault diagnostic */
#include "ns_htab_pte_snapshot_trace.h" /* #1170 Task-1a: HTAB/PTE fingerprint verification instrument */
#include "ns_nk_copy_access.h"        /* #1170 Task-1: fault-chain admission/closure classifier (pure logic) */
#include "../../../guest_data_mmu_live_platform.h" /* GuestDataMmuCpuSnapshot for ns_nk_copy_access's CPU/PML check */
extern "C" void ppc_jit_dump_trace_ring(void);   /* S3 divergence trace (gated diagnostic) */
/* #142: live BAT shadow-arena hook (defined in main_unix.cpp, Apple arm64 only;
 * no-op elsewhere). Gated NS_M18_BAT_ARENA, DEFAULT-ON on the
 * paged-MMU/HEAVY path since 2026-06-28; "=0" opts out. */
extern "C" void ns_m18_bat_arena_notify_bat(uint32 spr, uint32 val);
extern "C" void ns_m18_paged_read_dump(powerpc_registers *);  /* DIAG: paged-MMU-aware live read */
extern "C" uint64_t ns_m18_natmem_emu_base;
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
extern "C" uint64_t ns_m18_natmem_logical_base;

/* #1665 F1: every rejection inside ns_v0213_mp_pool_logical_page() used to be a
 * bare `return page;` -- no log, no counter.  That is indistinguishable from
 * "no inversion was needed", which is the [REACH] VOID failure shape this
 * project has already been bitten by: a silent path that reads as success.  The
 * reasons below give each refusal a name, a count and (capped) a line, so a
 * later reader can tell "never asked" from "asked and refused every time".
 *
 * These are OBSERVABILITY ONLY -- no routing decision reads them, and nothing
 * here changes which pages are inverted.  WHAT THEY DO NOT ESTABLISH: a zero in
 * every bucket means only that this function was never reached with the
 * capability armed; it is not evidence the inverse succeeded.  Read ATTEMPTS
 * beside them. */
enum NsV0213MpPoolReject {
	NS_V0213_MPP_OK = 0,
	NS_V0213_MPP_NOT_APPLICABLE,   /* capability off, wrong selector, bad page  */
	NS_V0213_MPP_PAGE_OUTSIDE_RAM,
	NS_V0213_MPP_NOT_IDENTITY,
	NS_V0213_MPP_KDP_RANGE,
	NS_V0213_MPP_COUNT_ZERO,
	NS_V0213_MPP_COUNT_OVER_PHYSICAL, /* THE conflation: see the note below      */
	NS_V0213_MPP_FLAT_PTR_BAD,
	NS_V0213_MPP_FLAT_END_RANGE,
	NS_V0213_MPP_NO_UNIQUE_MATCH,
	NS_V0213_MPP_UNRESOLVED_INHTAB,
	NS_V0213_MPP__COUNT
};
static const char *const kNsV0213MpPoolRejectName[NS_V0213_MPP__COUNT] = {
	"ok", "not-applicable", "page-outside-ram", "not-identity", "kdp-range",
	"count-zero", "count-over-physical", "flat-ptr-bad", "flat-end-range",
	"no-unique-match", "unresolved-inhtab"
};
static unsigned long g_ns_v0213_mpp_counts[NS_V0213_MPP__COUNT];
static unsigned long g_ns_v0213_mpp_attempts;

static void ns_v0213_mp_pool_dump(void)
{
	if (!g_ns_v0213_mpp_attempts) return;
	fprintf(stderr, "[V0213-MPPOOL] attempts=%lu ok=%lu",
	        g_ns_v0213_mpp_attempts, g_ns_v0213_mpp_counts[NS_V0213_MPP_OK]);
	for (int i = 1; i < NS_V0213_MPP__COUNT; i++)
		if (g_ns_v0213_mpp_counts[i])
			fprintf(stderr, " %s=%lu", kNsV0213MpPoolRejectName[i],
			        g_ns_v0213_mpp_counts[i]);
	fprintf(stderr, "\n");
	fflush(stderr);
}

static uint32 ns_v0213_mp_pool_note(NsV0213MpPoolReject why, uint32 page,
                                    uint32 count, uint32 matches,
                                    uint32 unresolved)
{
	static bool registered = false;
	if (!registered) { registered = true; atexit(ns_v0213_mp_pool_dump); }
	g_ns_v0213_mpp_counts[why]++;
	if (why == NS_V0213_MPP_NOT_APPLICABLE)
		return page;              /* the gate being off is not a rejection */
	g_ns_v0213_mpp_attempts++;
	if (why == NS_V0213_MPP_OK)
		return page;
	/* Cap per reason so a hot refusal cannot flood the log; the atexit dump
	 * carries the totals, so the cap loses volume, never the fact. */
	if (g_ns_v0213_mpp_counts[why] <= 4ul)
		fprintf(stderr,
		        "[V0213-MPPOOL] REFUSED reason=%s page=%08x vmlogicalpages=%u "
		        "physical_pages=%u matches=%u unresolved=%u (inverse not applied, "
		        "r3 preserved)\n",
		        kNsV0213MpPoolRejectName[why], page, count,
		        (unsigned)(RAMSize >> 12), matches, unresolved);
	return page;
}

/* Exact v02.13 MPLibrary allocates the page through Sheep's V=P Memory
 * Manager, then gives it to MPCall 0, whose ABI instead names a logical PAR
 * page.  The NK's FlatPageList is the authority connecting those domains.
 * Invert it only when the live mapping classifier resolves the incoming pointer
 * as identity-mapped; the acceptance run independently verifies that classifier
 * against the HTAB so a misclassified page cannot be mistaken for evidence.
 * subtracting RAMBase is unsound because the NK's reserved prefix makes the
 * logical-to-physical relation non-linear (and donated a different live page).
 * Every uncertainty preserves r3 so the NK returns its own failure.
 *
 * SCOPE (#1665 F1, settled from the repo 2026-09-18, zero boots): this is
 * LATENT, not live.  Gated by ROM_COMPAT_RUNTIME_MP_POOL_FLAT_PAGE_INVERSE,
 * minted only for the sealed v02.13 identity (rom_patches.cpp), which is the
 * ROM extracted from Mac OS 9.0.4 media (assets.toml rom-newworld-904-v0213,
 * NanoKernel word 0x02130009) -- NOT the 1998 v1.1 ROM.  All four v02.13 boot
 * profiles (heavy-ata-aim-addbus-v0213{,-904}, newworld-e2e-v0213{,-904}) run
 * guest VM OFF: their media are write-locked installer-CD Systems, and the
 * 9.2.1 one is VERIFIED to carry no `ptch` 420 at all, so VM cannot start on
 * it whatever PRAM says (I1151-VM-MEDIUM-SEPARATION.md).  Since #1198 the
 * VM-off StartVM stub is additionally the NewWorld default.  The frontier is
 * v02.27, where this capability is never minted.
 * ⚠ WHAT THAT DOES NOT ESTABLISH: no v02.13 boot has ever had its VM state
 * MEASURED (no [NW-VM-SHADOW] receipt exists for one), and the 9.0.4 medium's
 * System has never been resource-parsed for `ptch` 420 -- that half is
 * inference from how the image was built, not a reading.  If a v02.13 x VM-on
 * arm is ever constructed, the KDP+0x6a8 guard below becomes live and rejects
 * every call; see the note on it. */
static uint32 ns_v0213_mp_pool_logical_page(uint32 selector, uint32 page,
                                            uint32 sdr1, unsigned *matches_out)
{
	if (matches_out) *matches_out = 0;
	if (!RomCompatRuntimeHasCapability(
	        ROM_COMPAT_RUNTIME_MP_POOL_FLAT_PAGE_INVERSE) ||
	    selector != 0u || !page || (page & 0xfffu))
		return ns_v0213_mp_pool_note(NS_V0213_MPP_NOT_APPLICABLE, page, 0, 0, 0);
	const uint64_t ram_end = (uint64_t)RAMBase + RAMSize;
	if (ram_end > 0x100000000ull || page < RAMBase ||
	    (uint64_t)page + 0x1000u > ram_end)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_PAGE_OUTSIDE_RAM, page, 0, 0, 0);

	uint32 physical = page;
	pml_regime_t regime = PML_IDENTITY;
	if (!pml_translate(pml_live(), page, &physical, &regime) ||
	    regime != PML_IDENTITY || physical != page)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_NOT_IDENTITY, page, 0, 0, 0);

	const uint32 kdp = ns_nk_live_kdp_base(sdr1);
	if (kdp < RAMBase || (uint64_t)kdp + 0x6b4u > ram_end)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_KDP_RANGE, page, 0, 0, 0);
	const uint32 count = vm_phys_read_memory_4(kdp + 0x6a8u); /* KDP.VMLogicalPages */
	const uint32 flat = vm_phys_read_memory_4(kdp + 0x6b0u);  /* KDP.FlatPageListPtr */
	if (!count)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_COUNT_ZERO, page, count, 0, 0);
	/* ⚠ #1665 F1, KNOWN MIXED-UNIT GUARD, DELIBERATELY LEFT IN PLACE.
	 * `count` is KDP+0x6a8 VMLogicalPages -- a count of pages in the guest's
	 * LOGICAL address space.  `RAMSize >> 12` is PHYSICAL RAM pages.  They are
	 * two different quantities and comparing them is the #1653 defect's shape
	 * (ledger row 1653-CONFIGURED-PAGES-IS-NOT-LOGICAL-SPACE).
	 *
	 * Pre-VMInit the NK sets VMLogicalPages == TotalPhysicalPages, so the guard
	 * passes (ledger row 1151-NO-PAGEIN-SYNTHESIS measured VMLogicalPages=64035
	 * == TotalPhysicalPages).  POST-VMInit the measured v02.27 value is 0x3ff00
	 * = 261,376 against 65,536 physical pages (addresses.tsv, the 0x0fdfe000
	 * KDP row), so this guard REJECTS FOREVER: the inverse mapping works only
	 * while logical space happens to be the identity.
	 *
	 * It is NOT widened here.  The scan below is bounded by `count` and walks
	 * `flat`, and letting a ~1 GiB logical count size that walk is a different,
	 * unmeasured change; the loop bound is doing real fail-closed work even
	 * though its units are wrong.  Fixing it properly means bounding the walk on
	 * the array the NK actually published rather than on either page count, and
	 * that needs a v02.13 arm to validate.  What changed in #1665 is only that
	 * the refusal is now COUNTED AND LOGGED instead of silent -- see the
	 * count-over-physical bucket.  Tracked, not fixed. */
	if (count > (RAMSize >> 12))
		return ns_v0213_mp_pool_note(NS_V0213_MPP_COUNT_OVER_PHYSICAL, page,
		                             count, 0, 0);
	if ((flat & 3u) || flat < RAMBase)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_FLAT_PTR_BAD, page, count, 0, 0);
	const uint64_t flat_end = (uint64_t)flat + (uint64_t)count * 4u;
	if (flat_end > ram_end)
		return ns_v0213_mp_pool_note(NS_V0213_MPP_FLAT_END_RANGE, page, count, 0, 0);

	uint32 index = 0, matches = 0, unresolved = 0;
	for (uint32 i = 0; i < count; i++)
		ExcFlatPageMatchObserve(physical, vm_phys_read_memory_4(flat + i * 4u),
		                        i, &index, &matches, &unresolved);
	/* An InHTAB row is undecidable without the HTAB, so matches==1 beside a
	 * nonzero `unresolved` is not a uniqueness result -- refuse rather than
	 * claim one (#1665 F1). */
	if (unresolved) {
		if (matches_out) *matches_out = matches;
		return ns_v0213_mp_pool_note(NS_V0213_MPP_UNRESOLVED_INHTAB, page, count,
		                             matches, unresolved);
	}
	if (matches != 1) {
		if (matches_out) *matches_out = matches;
		return ns_v0213_mp_pool_note(NS_V0213_MPP_NO_UNIQUE_MATCH, page, count,
		                             matches, unresolved);
	}
	if (matches_out) *matches_out = 1;
	ns_v0213_mp_pool_note(NS_V0213_MPP_OK, page, count, 1, 0);
	return index << 12;
}

/* NS_M18_MM_XCUR_COUNT (S3 milestone Task-0 recon, default-OFF): uncapped per-slot KCall
 * census. The [EXC] PROGRAM log caps at 5 and [KCALL] at 200; this counts every KCall slot
 * (opcode 0x0FFFxxxx, xxxx=slot) and dumps at atexit -- answers BQ1 (slot-1
 * RunAlternateContext switch-away volume + the slot distribution). Read-only, gated. */
static unsigned long g_mm_xcur_slotcnt[NS_PHASE_KCALL_SLOTS];
extern "C" void ns_m18_kcall_counts(uint64_t out[NS_PHASE_KCALL_SLOTS]) {
	if (!out) return;
	for (int i = 0; i < NS_PHASE_KCALL_SLOTS; i++)
		out[i] = (uint64_t)g_mm_xcur_slotcnt[i];
}
static void ns_m18_mm_xcur_dump(void) {
	unsigned long tot = 0;
	for (int i = 0; i < NS_PHASE_KCALL_SLOTS; i++) tot += g_mm_xcur_slotcnt[i];
	if (!tot) return;
	fprintf(stderr, "[MM-XCUR] KCall slot census (uncapped, total=%lu):\n", tot);
	for (int i = 0; i < NS_PHASE_KCALL_SLOTS; i++) if (g_mm_xcur_slotcnt[i])
		fprintf(stderr, "[MM-XCUR]   slot%s%d = %lu\n",
		        i == NS_PHASE_KCALL_SLOTS - 1 ? ">=" : " ",
		        i == NS_PHASE_KCALL_SLOTS - 1 ? NS_PHASE_KCALL_SLOTS - 1 : i,
		        g_mm_xcur_slotcnt[i]);
	fprintf(stderr, "[MM-XCUR] slot-1 RunAlternateContext(switch-away)=%lu slot-0=%lu\n",
	        g_mm_xcur_slotcnt[1], g_mm_xcur_slotcnt[0]);
	fflush(stderr);
}

/* NS_M18_XCUR_TRACE (S3 milestone-5 same-mechanism differential, default-OFF, NewWorld-only):
 * rolling ring of the LAST N slot-1 RunAlternateContext switch-aways, capturing the
 * switch-driving state (requested-context regs r3..r7/r30/r31, the KDP context-descriptor
 * stack top [KDP+0x340], the Task-W switch-back-target seed [KDP+0x658] / world-flip
 * [KDP+0x65c], current-ctx [KDP-0x14], and selected MMCB words at r3). Each entry is paired
 * with the next slot-0 ReturnFromAlternateContext trap, including its result registers, raw
 * live r24, and post-return MMCB resume word. Pairing matters because another slot-1 entry
 * alone cannot prove the
 * preceding native excursion returned; an incomplete row keeps that distinction explicit.
 * The eight-row rolling bound deliberately favors the late retry regime and avoids turning
 * early startup traffic into the claimed wall identity. Dumped at atexit; read-only, gated. */
#define NS_XT_N 8
struct ns_xt_rec { unsigned long seq; uint32 srr0, lr, r3, r4, r5, r6, r7, r30, r31,
                   kdp340, kdp658, kdp65c, kdpm14, mmcb5c, mmcba4, mmcbfc;
                   uint32 ret_srr0, ret_lr, ret_r3, ret_r4, ret_r5, ret_r24, ret_mmcbfc;
                   uint32 fetch_r24, fetch_d0, fetch_d1, fetch_a0, fetch_a1, fetch_a7;
                   uint16 fetch_opcode;
                   uint32 first_intervening_slot, intervening;
                   bool paired, fetch_joined; double t; };
static struct ns_xt_rec g_xt_ring[NS_XT_N];
static unsigned long g_xt_seq = 0;
static unsigned long g_xt_paired = 0, g_xt_superseded = 0, g_xt_lost = 0;
static unsigned long g_xt_fetch_joined = 0, g_xt_fetch_superseded = 0,
                     g_xt_fetch_lost = 0;
#define NS_XT_FETCH_IDENTITIES 8
struct ns_xt_fetch_identity { uint32 pc; uint16 opcode; unsigned long count; };
static struct ns_xt_fetch_identity g_xt_fetch_id[NS_XT_FETCH_IDENTITIES];
static unsigned g_xt_fetch_id_count = 0;
static unsigned long g_xt_fetch_id_overflow = 0;
static unsigned long g_xt_seen = 0, g_xt_skipped = 0, g_xt_after = 0;
static unsigned long g_xt_pending_seq = 0;
static bool g_xt_pending = false, g_xt_config_error = false;
static unsigned long g_xt_fetch_pending_seq = 0;
static bool g_xt_fetch_pending = false;
static bool g_xt_frozen = false, g_xt_writer_active = false;

/* The paired slot-0 seam still has the exact guest-saved native resume
 * continuation. Publish it before later DR calls overwrite LR; ppc-cpu.cpp
 * joins it once to the next genuine arena 68k dispatch. */
extern "C" void NSM18MixedModeResumePublish(uint64_t pair_seq,
	uint32_t resume_lr, uint32_t resume_mmcbfc);
static bool ns_xt_writer_begin(void);
static void ns_xt_writer_end(void);

/* Join a paired native return to its first real 68k dispatch.  This callback is
 * invoked only after ppc-cpu.cpp has proved that r24 belongs to the DR arena;
 * doing the join at slot 0 would merely preserve the known-stale native r24 and
 * could falsely name it as the caller that requested the next round trip. */
extern "C" void NSM18XcurFirst68kJoin(uint32_t r24, uint16_t opcode,
	uint32_t d0, uint32_t d1, uint32_t a0, uint32_t a1, uint32_t a7)
{
	if (!g_xt_fetch_pending || !ns_xt_writer_begin()) return;
	struct ns_xt_rec *r = &g_xt_ring[g_xt_fetch_pending_seq % NS_XT_N];
	if (r->seq != g_xt_fetch_pending_seq || !r->paired || r->fetch_joined) {
		g_xt_fetch_lost++;
	} else {
		r->fetch_r24 = r24; r->fetch_opcode = opcode;
		r->fetch_d0 = d0; r->fetch_d1 = d1;
		r->fetch_a0 = a0; r->fetch_a1 = a1; r->fetch_a7 = a7;
		r->fetch_joined = true;
		g_xt_fetch_joined++;
		const uint32_t pc = r24 - 2u;
		unsigned i = 0;
		for (; i < g_xt_fetch_id_count; ++i) {
			if (g_xt_fetch_id[i].pc == pc && g_xt_fetch_id[i].opcode == opcode) {
				g_xt_fetch_id[i].count++;
				break;
			}
		}
		if (i == g_xt_fetch_id_count) {
			if (g_xt_fetch_id_count < NS_XT_FETCH_IDENTITIES) {
				g_xt_fetch_id[i].pc = pc;
				g_xt_fetch_id[i].opcode = opcode;
				g_xt_fetch_id[i].count = 1;
				g_xt_fetch_id_count++;
			} else {
				g_xt_fetch_id_overflow++;
			}
		}
	}
	g_xt_fetch_pending = false;
	ns_xt_writer_end();
}

extern "C" bool NSM18XcurFirst68kPending(void)
{
	/* Keep the per-block hook as cheap as the pre-existing resume join when
	 * XCUR is off or no paired return is awaiting its first 68k dispatch. */
	return g_xt_fetch_pending &&
	       !__atomic_load_n(&g_xt_frozen, __ATOMIC_ACQUIRE);
}

/* NS_TERM_DUMP runs atexit from its sigwait thread while the emulation thread can
 * still be retiring KCalls. Freeze plus a one-writer handshake prevents a torn
 * ring from printing impossible sequence/result joins. This synchronization exists
 * only when XCUR_TRACE is armed; the ordinary emulator path never enters it. */
static bool ns_xt_writer_begin(void) {
	if (__atomic_load_n(&g_xt_frozen, __ATOMIC_ACQUIRE)) return false;
	__atomic_store_n(&g_xt_writer_active, true, __ATOMIC_RELEASE);
	if (__atomic_load_n(&g_xt_frozen, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&g_xt_writer_active, false, __ATOMIC_RELEASE);
		return false;
	}
	return true;
}
static void ns_xt_writer_end(void) {
	__atomic_store_n(&g_xt_writer_active, false, __ATOMIC_RELEASE);
}
static double ns_xt_now(void) {
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
static void ns_m18_xcur_trace_dump(void) {
	__atomic_store_n(&g_xt_frozen, true, __ATOMIC_RELEASE);
	while (__atomic_load_n(&g_xt_writer_active, __ATOMIC_ACQUIRE)) { }
	int n = g_xt_seq < NS_XT_N ? (int)g_xt_seq : NS_XT_N;
	const double now = ns_xt_now();
	fprintf(stderr, "[XCUR-TRACE] last %d slot-1 RunAlternateContext entries (seen=%lu skipped=%lu "
	        "after=%lu total=%lu paired=%lu superseded=%lu lost=%lu active_pending=%u "
	        "fetch_joined=%lu fetch_superseded=%lu fetch_lost=%lu fetch_pending=%u "
	        "config_error=%u); age=seconds-before-atexit:\n",
	        n, g_xt_seen, g_xt_skipped, g_xt_after, g_xt_seq, g_xt_paired,
	        g_xt_superseded, g_xt_lost, g_xt_pending ? 1u : 0u,
	        g_xt_fetch_joined, g_xt_fetch_superseded, g_xt_fetch_lost,
	        g_xt_fetch_pending ? 1u : 0u,
	        g_xt_config_error ? 1u : 0u);
	const unsigned long fetch_accounted = g_xt_fetch_joined + g_xt_fetch_superseded +
		g_xt_fetch_lost + (g_xt_fetch_pending ? 1ul : 0ul);
	fprintf(stderr, "[XCUR-FETCH-SUMMARY] paired=%lu accounted=%lu account_ok=%u "
	        "identities=%u overflow=%lu\n", g_xt_paired, fetch_accounted,
	        fetch_accounted == g_xt_paired ? 1u : 0u, g_xt_fetch_id_count,
	        g_xt_fetch_id_overflow);
	for (unsigned i = 0; i < g_xt_fetch_id_count; ++i)
		fprintf(stderr, "[XCUR-FETCH-IDENTITY] pc=%08x opcode=%04x count=%lu\n",
		        g_xt_fetch_id[i].pc, g_xt_fetch_id[i].opcode,
		        g_xt_fetch_id[i].count);
	for (int k = 0; k < n; k++) {
		struct ns_xt_rec *r = &g_xt_ring[((g_xt_seq - n + k) % NS_XT_N + NS_XT_N) % NS_XT_N];
		fprintf(stderr, "[XCUR-TRACE] #%lu%s age=%.2fs srr0=%08x lr=%08x r3=%08x r4=%08x r5=%08x "
		        "r6=%08x r7=%08x r30=%08x r31=%08x | KDP+340=%08x +658=%08x +65c=%08x -14=%08x | "
		        "MMCB[r3]+5c=%08x +a4=%08x +fc=%08x | ",
		        r->seq, (k == n - 1) ? " <<LAST" : "", now - r->t, r->srr0, r->lr, r->r3, r->r4,
		        r->r5, r->r6, r->r7, r->r30, r->r31, r->kdp340, r->kdp658, r->kdp65c,
		        r->kdpm14, r->mmcb5c, r->mmcba4, r->mmcbfc);
		if (r->paired)
			fprintf(stderr, "RETURN slot0 srr0=%08x lr=%08x r3=%08x r4=%08x r5=%08x r24=%08x "
			        "MMCB[r3_entry]+fc=%08x "
			        "intervening=%u first_slot=%d\n", r->ret_srr0, r->ret_lr, r->ret_r3, r->ret_r4,
			        r->ret_r5, r->ret_r24, r->ret_mmcbfc, r->intervening,
			        r->intervening ? (int)r->first_intervening_slot : -1);
		else
			fprintf(stderr, "RETURN INCOMPLETE intervening=%u first_slot=%d\n", r->intervening,
			        r->intervening ? (int)r->first_intervening_slot : -1);
		if (r->fetch_joined)
			fprintf(stderr, "[XCUR-TRACE] #%lu FIRST68K pc=%08x prefetch_r24=%08x opcode=%04x "
			        "d0=%08x d1=%08x a0=%08x a1=%08x a7=%08x\n",
			        r->seq, r->fetch_r24 - 2u, r->fetch_r24, r->fetch_opcode, r->fetch_d0,
			        r->fetch_d1, r->fetch_a0, r->fetch_a1, r->fetch_a7);
		else if (r->paired)
			fprintf(stderr, "[XCUR-TRACE] #%lu FIRST68K INCOMPLETE\n", r->seq);
	}
	fflush(stderr);
}

#ifdef SHEEPSHAVER
/* S3 A1 (KDP-base reconciliation): follow the NK's LIVE kernel-data base instead of
 * the stale forge constant. Shared mechanism (reused at S4) lives in nk_kdp.h. */
#include "nk_kdp.h"
#endif
#endif

#if ENABLE_MON
#include "mon.h"
#include "mon_disass.h"
#endif

#define DEBUG 0
#include "debug.h"

/**
 *	Stub-pressure trace (NS_STUB_TRACE) — the MMU/nanokernel "second wall" probe.
 *
 *	SheepShaver runs the guest as a flat-addressed CPU by FAKING/DROPPING the privileged
 *	supervisor ops (mfspr-other→0, mtspr DEC→dropped; SDR1+SPRG+BAT are now real registers,
 *	mtmsr/mtsr/tlbie/rfi→illegal-ignored). On the aarch64 JIT these all route through the
 *	INTERPRETER (the JIT only inlines LR/CTR/XER and `return false`s the rest), so counting
 *	here is runtime-accurate. We bucket boot vs steady-state (flipped at the first guest idle
 *	via ns_stub_trace_steady(), called from emul_op.cpp) to answer the decisive question:
 *	are the supervisor stubs hit only at BOOT (→ real MMU/nanokernel emulation is a small
 *	delta, the "second wall" is shallow) or CONSTANTLY (→ deep change)? Decides whether to
 *	invest in NewWorld-ROM/9.x before that work. Zero cost when NS_STUB_TRACE unset.
 *	See docs/archive/2026-06/planning/MMU-NANOKERNEL-MP-PLAN.md "stub-pressure trace".
 **/
#ifdef SHEEPSHAVER
static int    ns_stub_enabled = -1;
static int    ns_stub_phase = 0;            /* 0 = boot, 1 = steady (set at first idle) */
static bool   ns_stub_registered = false;
static uint64 ns_stub_mfspr[2][1024];       /* [phase][spr] faked SPR reads (SDR1 + default-0) */
static uint64 ns_stub_mtspr[2][1024];       /* [phase][spr] dropped SPR writes */
static uint64 ns_stub_ill31[2][1024];       /* [phase][xo]  primop-31 undecoded (mtmsr/mtsr/tlbie/rfi) */
static uint64 ns_stub_ill_other[2];         /* [phase] non-primop-31 illegal */

static void ns_stub_dump(void)
{
	static bool dumped = false;   /* idempotent: atexit fallback + explicit teardown can both call */
	if (dumped) return;
	dumped = true;
	FILE *o = stderr;
	fprintf(o, "\n[STUB-TRACE] supervisor-stub pressure (boot | steady) — MMU 2nd-wall probe\n");
	fprintf(o, "  (boot = before first guest idle; steady = after. Constant steady hits => deep change.)\n");
	uint64 tot_boot = 0, tot_steady = 0;
	fprintf(o, "  -- mfspr (faked reads) --\n");
	for (int s = 0; s < 1024; s++)
		if (ns_stub_mfspr[0][s] || ns_stub_mfspr[1][s]) {
			fprintf(o, "    spr %-4d : %12llu | %12llu\n", s,
			        (unsigned long long)ns_stub_mfspr[0][s], (unsigned long long)ns_stub_mfspr[1][s]);
			tot_boot += ns_stub_mfspr[0][s]; tot_steady += ns_stub_mfspr[1][s];
		}
	fprintf(o, "  -- mtspr (dropped writes; BAT/SDR1/SPRG = MMU-relevant) --\n");
	for (int s = 0; s < 1024; s++)
		if (ns_stub_mtspr[0][s] || ns_stub_mtspr[1][s]) {
			fprintf(o, "    spr %-4d : %12llu | %12llu\n", s,
			        (unsigned long long)ns_stub_mtspr[0][s], (unsigned long long)ns_stub_mtspr[1][s]);
			tot_boot += ns_stub_mtspr[0][s]; tot_steady += ns_stub_mtspr[1][s];
		}
	fprintf(o, "  -- illegal/undecoded primop-31 (xo; 146=mtmsr 210=mtsr 306=tlbie ...) --\n");
	for (int x = 0; x < 1024; x++)
		if (ns_stub_ill31[0][x] || ns_stub_ill31[1][x]) {
			fprintf(o, "    xo %-5d : %12llu | %12llu\n", x,
			        (unsigned long long)ns_stub_ill31[0][x], (unsigned long long)ns_stub_ill31[1][x]);
			tot_boot += ns_stub_ill31[0][x]; tot_steady += ns_stub_ill31[1][x];
		}
	if (ns_stub_ill_other[0] || ns_stub_ill_other[1]) {
		fprintf(o, "    illegal-other: %12llu | %12llu\n",
		        (unsigned long long)ns_stub_ill_other[0], (unsigned long long)ns_stub_ill_other[1]);
		tot_boot += ns_stub_ill_other[0]; tot_steady += ns_stub_ill_other[1];
	}
	fprintf(o, "  TOTAL: boot=%llu  steady=%llu  => %s\n",
	        (unsigned long long)tot_boot, (unsigned long long)tot_steady,
	        tot_steady == 0 ? "boot-time only (2nd wall SHALLOW)"
	                        : "ongoing steady-state pressure (investigate which SPR/op)");
}

static inline bool ns_stub_on(void)
{
	if (ns_stub_enabled < 0) {
		const char *e = getenv("NS_STUB_TRACE");
		ns_stub_enabled = (e && *e && *e != '0') ? 1 : 0;
	}
	if (ns_stub_enabled && !ns_stub_registered) { ns_stub_registered = true; atexit(ns_stub_dump); }
	return ns_stub_enabled != 0;
}

/* Called from emul_op.cpp at the first guest idle ([BOOT] marker) to split boot vs steady.
 * Also force-initializes the probe (ns_stub_on registers the atexit dump) so the result prints
 * even if ZERO supervisor stubs were ever hit — a guaranteed-reached hook on any successful boot. */
extern "C" void ns_stub_trace_steady(void) { ns_stub_on(); ns_stub_phase = 1; }
/* Called from ppc_jit_aarch64_exit() on clean shutdown (the reliable teardown path — QuitEmulator
 * doesn't run atexit). Idempotent. The atexit() registration in ns_stub_on() is the fallback. */
extern "C" void ns_stub_trace_dump(void)
{
	/* ns_stub_on() force-initializes the env check, so we dump even when ZERO supervisor
	 * stubs were hit — "TOTAL boot=0 steady=0" is itself the decisive result (2nd wall absent),
	 * distinct from "the probe never ran". (ns_stub_dump is idempotent.) */
	if (ns_stub_on()) ns_stub_dump();
}
#endif // SHEEPSHAVER

#ifdef SHEEPSHAVER
// This adapter samples named initialized registers only after the existing TLS
// CPU scope authenticates their pointer. PML parity is diagnostic corroboration;
// neither scope nor parity excludes PTE/backing writers or authorizes serving.
struct NsPassiveCallerContext { powerpc_registers *registers; powerpc_cpu *cpu; };
static bool ns_passive_caller_read(void *opaque, ns_passive_caller::Snapshot &s)
{
    ns_passive_caller::ErrnoGuard guard;
    NsPassiveCallerContext &c=*static_cast<NsPassiveCallerContext *>(opaque);
    newsheep::nkdr::internal::GuestDataMmuCpuSnapshot cpu;
    if (!newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&cpu) ||
        cpu.owner_cookie!=reinterpret_cast<uintptr_t>(c.cpu) ||
        !newsheep::nkdr::internal::guest_data_mmu_live_matches_registers(
            c.registers,cpu.owner_cookie,cpu.scope_serial)) return false;
    const powerpc_registers &r=*c.registers;
    s.cpu=cpu.owner_cookie; s.scope=cpu.scope_serial;
    s.depth=c.cpu->current_execute_depth(); s.pc=r.pc; s.lr=r.lr;
    s.ctr=r.ctr; s.cr=r.cr.get(); s.sp=r.gpr[1];
    for(unsigned i=0;i<32;++i) s.gpr[i]=r.gpr[i];
    for(unsigned i=0;i<16;++i) { s.sr[i]=r.sr[i]; s.bat[i]=r.bat[i]; }
    s.msr=r.msr; s.sdr1=r.sdr1; s.available=true;
    paged_mmu_arch_state_t pml={};
    s.pml_available=pml_live_try_arch_state(&pml)!=0;
    if (s.pml_available) {
        s.pml_generation=pml.mapping_generation;
        s.pml_equal=pml.msr==s.msr && pml.sdr1==s.sdr1 &&
            !memcmp(pml.sr,s.sr,sizeof(s.sr)) && !memcmp(pml.bat,s.bat,sizeof(s.bat));
    }
    // Reentry can restore identical registers while advancing the real scope
    // serial. Recheck after the last copy, especially POST_NOTIFY where no later
    // sample exists to reveal a scope change; this is still not writer exclusion.
    if (!newsheep::nkdr::internal::guest_data_mmu_live_matches_registers(
            c.registers,cpu.owner_cookie,cpu.scope_serial) ||
        s.depth!=uint32_t(c.cpu->current_execute_depth())) {
        s.available=false; return false;
    }
    return true;
}
static ns_passive_caller::Core &ns_passive_caller_core();
static bool ns_passive_caller_sink(void *,const char *bytes,size_t size)
{ return fwrite(bytes,1,size,stderr)==size; }
static void ns_passive_caller_finish()
{ ns_passive_caller_core().finish(ns_passive_caller_sink,nullptr); }
static ns_passive_caller::Core &ns_passive_caller_core()
{
    ns_passive_caller::ErrnoGuard guard;
    // Immortal storage: diagnostic shutdown may race a late producer. Core's
    // mutex closes capture before one drain; no destroyed mutex/storage is used.
    alignas(ns_passive_caller::Core) static unsigned char storage[sizeof(ns_passive_caller::Core)];
    static ns_passive_caller::Core *const core=new(storage) ns_passive_caller::Core;
    static const bool configured=[]() {
        const bool armed=core->configure(getenv("NS_PASSIVE_CALLER_OBSERVER"),
                                        getenv("NS_PASSIVE_CALLER_NONCE"));
        if(armed) atexit(ns_passive_caller_finish);
        return armed;
    }();
    (void)configured; return *core;
}
extern "C" int ns_passive_caller_armed(void)
{ return ns_passive_caller_core().enabled()?1:0; }
extern "C" void ns_passive_caller_native_record(uint32_t site,uint32_t opcode,
    uint32_t old_lr,uint32_t target,int taken,int pc_published,void *registers)
{
    ns_passive_caller::ErrnoGuard guard;
    ns_passive_caller::Core &core=ns_passive_caller_core();
    if (!core.enabled()) return;
    if (!ns_passive_caller::is_branch(opcode)) { core.refuse("native-branch-prestate-unavailable"); return; }
    if (!ns_passive_caller::Core::accepts_branch(site,target)) return;
    newsheep::nkdr::internal::GuestDataMmuCpuSnapshot snapshot;
    if (!newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&snapshot) || !snapshot.owner_cookie) {
        core.refuse("native-cpu-scope-unavailable"); return;
    }
    powerpc_cpu *cpu=reinterpret_cast<powerpc_cpu *>(snapshot.owner_cookie);
    NsPassiveCallerContext context={static_cast<powerpc_registers *>(registers),cpu};
    ns_passive_caller::branch(core,ns_passive_caller_read,&context,
        site,opcode,old_lr,target,taken!=0,true,pc_published!=0);
}
#endif

/**
 *	Illegal & NOP instructions
 **/

#ifdef SHEEPSHAVER
/* #2927 stage 1 of 2: name the benign no-ops, report everything else, stop only on request.
 *
 * Known-benign words that used to retire through the generic illegal path now retire in their
 * own executors and are only counted here: tlbie/tlbia/tlbsync while XLATE is unarmed (no
 * software TLB exists yet, and arming discards the JIT TLB, so dropping them is exact; on
 * Routed/OldWorld arms XLATE never arms) and untaken tw/twi (architecturally a no-op on every
 * profile).  Every OTHER word that reaches the generic path is tabled (ns_illegal_opcode_census.h)
 * and printed as [ILLEGAL-OPCODE] at READY and exit, with the first few hits printed live.  This
 * is default-on and changes no guest behaviour: `ignoreillegal` still skips the word.
 *
 * NS_ILLEGAL_OPCODE_STOP=1 (default OFF) turns the generic path into a hard stop with the table
 * printed.  A stop, not a program exception: main host-resolves exception delivery, its 0x700
 * path today serves only taken traps on the NewWorld profile (SRR1 trap bit, the NanoKernel's
 * KCall dispatch), and the paravirtual/OldWorld path has no 0x700 vector at all.  Delivering an
 * illegal-instruction program exception belongs with WP4 (real vector stubs).  Do not make the
 * stop default until surveys of every arm and workload print generic=0. */
#include "ns_illegal_opcode_census.h"
static NsIllegalCensus s_illegal_census;
static uint64 s_illegal_benign_tlb_unarmed, s_illegal_benign_untaken_trap;
enum { NS_ILLEGAL_LIVE_LINES = 8 };

static bool ns_illegal_stop_armed(void)
{
	static const bool armed = MachineEnvFlag("NS_ILLEGAL_OPCODE_STOP");
	return armed;
}

extern "C" void ns_illegal_opcode_report(const char *when)
{
	/* Read on another thread at exit without a lock: counts may be one hit stale, never torn
	 * across rows (rows are appended only, on the CPU thread). */
	fprintf(stderr, "[ILLEGAL-OPCODE] when=%s generic=%llu identities=%u overflow=%llu "
	        "benign_tlb_unarmed=%llu benign_untaken_trap=%llu stop=%s\n", when,
	        (unsigned long long)s_illegal_census.total_hits, s_illegal_census.nrows,
	        (unsigned long long)s_illegal_census.overflow_hits,
	        (unsigned long long)s_illegal_benign_tlb_unarmed,
	        (unsigned long long)s_illegal_benign_untaken_trap,
	        ns_illegal_stop_armed() ? "armed" : "off");
	for (uint32 i = 0; i < s_illegal_census.nrows; i++) {
		const NsIllegalCensusRow &r = s_illegal_census.rows[i];
		fprintf(stderr, "[ILLEGAL-OPCODE] when=%s id=%u/%u first_pc=%08x first_op=%08x last_pc=%08x hits=%llu\n",
		        when, r.identity >> 10, r.identity & 0x3ffu, r.first_pc, r.first_opcode, r.last_pc,
		        (unsigned long long)r.hits);
	}
}

/* Exit table through the named exit-dump registry (ns_exit_dumps.h), not a bare atexit:
 * the registry also runs it on a term-dump drain and in the controlled fatal rescue.
 * Registered from the running path (first note or READY), never from static init. */
static void ns_illegal_opcode_exit_report(void)
{
	ns_illegal_opcode_report(NSExitDumpInFatalRescue() ? "fatal" : "exit");
}
static void ns_illegal_register_exit(void)
{
	static bool registered;
	if (!registered) {
		registered = true;
		NS_EXIT_DUMP(ns_illegal_opcode_exit_report);
	}
}
extern "C" void ns_illegal_opcode_ready(void)
{
	ns_illegal_register_exit();
	ns_illegal_opcode_report("READY");
}

static void ns_fatal_exit_dumps(const char *site);   /* below: registered-dump rescue */
/* The generic path: table the word, print the first few live, and stop if asked.  The stop
 * runs the controlled fatal rescue first so every registered exit dump (this table included,
 * printed as when=fatal) survives the abort. */
static void ns_illegal_generic(uint32 pc, uint32 opcode, uint32 lr, uint32 msr)
{
	ns_illegal_register_exit();
	const uint64 nth = ns_illegal_census_note(&s_illegal_census, pc, opcode);
	if (nth <= NS_ILLEGAL_LIVE_LINES)
		fprintf(stderr, "[ILLEGAL-OPCODE] hit #%llu pc=%08x op=%08x lr=%08x msr=%08x%s\n",
		        (unsigned long long)nth, pc, opcode, lr, msr,
		        nth == NS_ILLEGAL_LIVE_LINES ? " (further hits: table at READY/exit)" : "");
	if (ns_illegal_stop_armed()) {
		fprintf(stderr, "[ILLEGAL-OPCODE] STOP NS_ILLEGAL_OPCODE_STOP=1: undecoded word "
		        "pc=%08x op=%08x lr=%08x msr=%08x (hit #%llu)\n", pc, opcode, lr, msr,
		        (unsigned long long)nth);
		fflush(stderr);
		ns_fatal_exit_dumps("illegal-opcode-stop");
		fflush(stderr);
		abort();
	}
}
#endif

void powerpc_cpu::execute_illegal(uint32 opcode)
{
#ifdef SHEEPSHAVER
if (ns_stub_on()) {
		uint32 primary = opcode >> 26;
		if (primary == 31) ns_stub_ill31[ns_stub_phase][(opcode >> 1) & 0x3ff]++;
		else ns_stub_ill_other[ns_stub_phase]++;
	}
#endif
	/* NS_LOG_ILLEGAL=1: log every undecoded opcode reaching this handler, with
	 * special attention to mtmsr (op31/XO146) and the MSR[VEC] bit (0x02000000).
	 * Probe for AltiVec-detection task #21: does the OS try to enable the vector
	 * unit via an mtmsr WRITE that we currently silently drop? Placed at the very
	 * top so it fires in NS_TEST_HEX mode (probe self-validation) and before the
	 * ignoreillegal early-return that would otherwise swallow the op silently. */
	/* Environment configuration is fixed before emulation starts. Illegal-op
	 * fallbacks are frequent on the NewWorld 68k bridge, so do not enter libc's
	 * getenv lock three times for every retired instruction when this diagnostic
	 * is disabled. */
	static const bool s_log_illegal = MachineEnvFlag("NS_LOG_ILLEGAL");
	if (s_log_illegal) {
		uint32 primary = opcode >> 26;
		uint32 xo = (opcode >> 1) & 0x3FF;
		if (primary == 31 && xo == 146) { /* mtmsr — UNREACHABLE since Wave 0 decoded
			mtmsr (execute_mtmsr carries this same MSR[VEC] log); fires only if the
			decode entry ever regresses — kept as that tripwire. */
			uint32 rs = (opcode >> 21) & 0x1F;
			uint32 val = gpr(rs);
			fprintf(stderr, "[NS_LOG_ILLEGAL] mtmsr pc=%08x op=%08x rS=r%u val=%08x MSR[VEC]=%s\n",
			        pc(), opcode, rs, val, (val & 0x02000000) ? "SET" : "clear");
		} else if (primary == 31 && xo == 178) { /* mtmsrd (64-bit, unlikely) */
			fprintf(stderr, "[NS_LOG_ILLEGAL] mtmsrd pc=%08x op=%08x\n", pc(), opcode);
		} else {
			fprintf(stderr, "[NS_LOG_ILLEGAL] illegal pc=%08x op=%08x primary=%u xo=%u\n",
			        pc(), opcode, primary, xo);
		}
	}

#ifdef SHEEPSHAVER
	/* Foreign supervisor realm (guest_vec_route.h): a TAKEN tw/twi is a program
	 * exception the foreign system handles through its own physical 0x700 stub. Ahead
	 * of the NanoKernel trap arm below, whose pre-delivery hooks (ECB republish, the
	 * program shim's page-coordinate patch, the trap latch) write kernel data, and
	 * ahead of the opcode-harness exit so the fixture can test it. Bounded to the
	 * NewWorld profile and to taken traps; untaken traps, other illegal words and every
	 * Kernel-realm trap take exactly the paths below. */
	if (MachineProfileIsNewWorld()) {
		const uint32 g_primary = opcode >> 26;
		const bool g_twi = (g_primary == 3);
		const bool g_tw = (g_primary == 31 && ((opcode >> 1) & 0x3FF) == 4);
		if ((g_twi || g_tw) && guest_vector_foreign()) {
			const uint32 to = (opcode >> 21) & 0x1F;
			const int32 a = (int32)gpr((opcode >> 16) & 0x1F);
			const int32 b = g_twi ? (int32)(int16)(opcode & 0xFFFF)
			                      : (int32)gpr((opcode >> 11) & 0x1F);
			const bool taken = ((to & 0x10) && (a < b)) || ((to & 0x08) && (a > b)) ||
			                   ((to & 0x04) && (a == b)) ||
			                   ((to & 0x02) && ((uint32)a < (uint32)b)) ||
			                   ((to & 0x01) && ((uint32)a > (uint32)b));
			if (taken) {
				ExcEntryTable none = {};
				guest_vector_enter(ns_guest_vec::kProgram,
				                   ExcEnter(pc(), regs().msr, EXC_PROGRAM, &none),
				                   "program_trap");
				return;   /* PC set absolutely: no increment_pc */
			}
		}
	}
#endif

	/* In opcode test mode, illegal instruction = clean exit (single or batch) */
	static const char *s_test_hex = getenv("NS_TEST_HEX");
	static const char *s_test_hex_file = getenv("NS_TEST_HEX_FILE");
	if ((s_test_hex && *s_test_hex) || (s_test_hex_file && *s_test_hex_file)) {
#ifdef SHEEPSHAVER
		/* #2927: count (and, if armed, stop) here too, so the harness can test the
		 * generic path.  tw/twi keep their old test-mode exit untouched: their trap
		 * classification below is profile-dependent and not this lane's subject. */
		const uint32 t_primary = opcode >> 26;
		if (!(t_primary == 3 || (t_primary == 31 && ((opcode >> 1) & 0x3FF) == 4)))
			ns_illegal_generic((uint32)pc(), opcode, (uint32)lr(), regs().msr);
#endif
		spcflags().set(SPCFLAG_CPU_EXEC_RETURN);
		return;
	}

#ifdef SHEEPSHAVER
	/* #2847 PK-0: newclassic serves the emulator's KCall traps on the host.
	 * This is the same trap-taken seam the newworld arm below uses (it hands
	 * the trap to SheepExcProgramShim + the NK's 0x700 vector); newclassic has
	 * no NK, so the host PseudoKernel consumes the trap and sets the resume PC
	 * absolutely. Untaken traps fall through unchanged. */
	if (MachineProfileIsNewClassic()) {
		const uint32 primary = opcode >> 26;
		const bool is_twi = (primary == 3);
		const bool is_tw  = (primary == 31 && ((opcode >> 1) & 0x3FF) == 4);
		if (is_twi || is_tw) {
			const uint32 to = (opcode >> 21) & 0x1F;
			const int32  a  = (int32)gpr((opcode >> 16) & 0x1F);
			const int32  b  = is_twi ? (int32)(int16)(opcode & 0xFFFF)
			                         : (int32)gpr((opcode >> 11) & 0x1F);
			const bool taken = ((to & 0x10) && (a <  b)) ||
			                   ((to & 0x08) && (a >  b)) ||
			                   ((to & 0x04) && (a == b)) ||
			                   ((to & 0x02) && ((uint32)a <  (uint32)b)) ||
			                   ((to & 0x01) && ((uint32)a >  (uint32)b));
			if (taken && PkHandleTrap(regs_ptr(), opcode))
				return;
		}
	}
	/* FE1F-service-surface Task A (plan rev 3): twi/tw trap-taken on the
	 * newworld profile = a REAL program exception (vector 0x700, PEM trap type)
	 * delivered to the NK-published handler — the execute_syscall precedent one
	 * vector over (§2d slow-path seam, no JIT changes).
	 *
	 * Where twi/tw land today (Task-A recon, pinned): NEITHER is in the decode
	 * table (ppc-decode.cpp has no primary-3 / 31-xo-4 entries) — both fall to
	 * the INVALID entry (this handler) with CFLOW_TRAP, so decoded blocks
	 * already END at the trap site; the aarch64 JIT explicitly falls back
	 * (ppc-jit.cpp case 3 "twi — fall back so trap conditions are evaluated",
	 * case 31/xo-4 "tw", case 2 "tdi"), so this arm runs in JIT boots too.
	 *
	 * Scope honesty: only the trap-TAKEN arm is rerouted. An UNTAKEN twi/tw
	 * (architecturally a no-op) still falls through to the legacy illegal path
	 * below — unchanged behavior, recorded limitation (no untaken-trap sites
	 * exist on the boot path; the entry-vector placeholders are all TO=31
	 * unconditional). tdi (primary 2) is 64-bit-only and stays illegal.
	 * Paravirtual: this arm never runs (profile-gated) — byte-identical. */
	if (MachineProfileIsNewWorld()) {
		const uint32 primary = opcode >> 26;
		const bool is_twi = (primary == 3);
		const bool is_tw  = (primary == 31 && ((opcode >> 1) & 0x3FF) == 4);
		if (is_twi || is_tw) {
			const uint32 to = (opcode >> 21) & 0x1F;
			const int32  a  = (int32)gpr((opcode >> 16) & 0x1F);
			const int32  b  = is_twi ? (int32)(int16)(opcode & 0xFFFF)
			                         : (int32)gpr((opcode >> 11) & 0x1F);
			const bool taken = ((to & 0x10) && (a <  b)) ||
			                   ((to & 0x08) && (a >  b)) ||
			                   ((to & 0x04) && (a == b)) ||
			                   ((to & 0x02) && ((uint32)a <  (uint32)b)) ||
			                   ((to & 0x01) && ((uint32)a >  (uint32)b));
			if (taken) {
				/* #2847 PK-1 item 6: kernel-boundary trace (NS_PK_KTRACE, off). Slot
				 * from the PC as TBE does (slot 14 is encoded 13), else -1. */
				{
					const uint32 pk_tt = 0x6806e8c0u;
					const int pk_slot = (pc() - pk_tt <= 0x40u && !(pc() & 3u))
						? (int)((pc() - pk_tt) >> 2) : -1;
					PK_KT_FROM_CPU("KCALL", (uint32)pk_slot, pc());
				}
				/* v02.13 MPCall 0 consumes a logical PAR page while Sheep's
				 * Memory Manager returns a V=P pointer. Resolve its unique logical
				 * owner at the KCall#8 ABI boundary before the handler saves r3;
				 * the NK still validates/removes the PTE and extends its own pool. */
				if ((opcode & 0xffff0000u) == 0x0fff0000u &&
				    (opcode & 0xffffu) == 8u) {
					const uint32 old_page = gpr(3);
					unsigned matches = 0;
					const uint32 logical_page = ns_v0213_mp_pool_logical_page(
						gpr(0), old_page, regs().sdr1, &matches);
					if (logical_page != old_page) {
						gpr(3) = logical_page;
						static const bool s_trace_mp_page =
							MachineEnvFlag("NS_M18_TRACE_MPSEL");
						if (s_trace_mp_page)
							fprintf(stderr, "[V0213-MP-PAGE] selector=0 physical=%08x logical=%08x matches=%u pc=%08x lr=%08x\n",
							        old_page, logical_page, matches, pc(), lr());
					}
				}
				/* NS_M18_TRACE_KCALL15 (default-OFF recon): log taken slot-twis
				 * (0x0fff000N, slot>=2 + always slot-15) at the trap-arm BEFORE any
				 * NK-dispatch resolution, so the slot-15 (DR allocator pool-grow
				 * exhaustion) raise is caught even if it would fall through unresolved
				 * — bypassing the decode-cache blindness that defeats PC probes on the
				 * arena 0x6806xxxx region. Skips the hot slot-0 (ReturnFromException);
				 * bounded line cap. Pure recon, no behavior change. */
				/* NS_M18_TRACE_SRR0 (default-OFF recon, NewWorld): srr0-at-trap, settles (i)/(D).
				 * Latch any twi/tw trap firing while the 68k PC (gpr 24) is in the wall region
				 * [0x10060000,0x10070000) = DURING the FE01 MixedMode excursion. pc()=srr0. A
				 * late KCall#1 (slot 1, pc=0x6806e8c4) => (D) reaches KCall#1; NO trap => the
				 * excursion branches direct to the panic-halt (not a clean KCall#1). Bounded. */
				{
					static int s0 = -1;
					if (s0 < 0) s0 = (getenv("NS_M18_TRACE_SRR0") && MachineProfileIsNewWorld()) ? 1 : 0;
					if (s0) {
						const uint32 r24 = gpr(24);
						if (r24 >= 0x10060000u && r24 < 0x10070000u) {
							static unsigned long s0lines = 0;
							if (s0lines < 40) {
								s0lines++;
								fprintf(stderr, "[SRR0-TRAP] #%lu srr0(pc)=%08x lr=%08x opcode=%08x "
								        "slot=%d r24=%08x r3=%08x\n",
								        s0lines, pc(), lr(), opcode,
								        ((opcode & 0xFFFF0000u) == 0x0FFF0000u) ? (int)(opcode & 0xFFFFu) : -1,
								        r24, gpr(3));
								/* #62 S3 Task-0 final read: AT the KCall#1 (slot 1) RunAlternateContext
								 * instant, dump the EDP cell the handler will dereference at r3 (forge
								 * MMCB) vs the live base (0x1fdff*). Decides forge-empty-at-switch
								 * (population-ordering) vs live-base-read (single-live-EDP convergence).
								 * In-context (vm_read_memory_4 = the NK's own read path). Read-only. */
								if (((opcode & 0xFFFFu) == 1) &&
								    (gpr(3) & 0xFFFF0000u) == 0x68FF0000u) {
									const uint32 r3v = gpr(3);
									const uint32 lk = ns_nk_live_kdp_base(regs().sdr1);
									/* #62 measurement (1): forge vs live KDP flags [0x660] (kFlagBlue
									 * source) + MRU [0x340] AT the KCall instant — is the NS_NW_MM_SWITCH
									 * seed present at the switch, and in which KDP? */
									fprintf(stderr, "[SRR0-KDP @KCall1] r3=%08x live_kdp=%08x | flags forge[68ffe660]=%08x "
									        "live[%08x]=%08x | MRU forge[68ffe340]=%08x live[%08x]=%08x\n",
									        r3v, lk,
									        vm_read_memory_4(0x68ffe660u), lk + 0x660u, vm_read_memory_4(lk + 0x660u),
									        vm_read_memory_4(0x68ffe340u), lk + 0x340u, vm_read_memory_4(lk + 0x340u));
									/* #62 S3 RAC reject-branch decoder (default-OFF, read-only): dump the
									 * exact GPRs the handler reads at entry so the reject branch is
									 * computable offline. kcRunAlternateContext does:
									 *   mtcrf 0x3f,r7 ; bcl BO_IF_NOT kFlagBlue IntReturn   (live 0x00f143a4:
									 *     bnel cr2 → tests CR bit 10 = r7 & 0x00200000, NOT 0x10000)
									 *   and. r8,r4,r13 ; lwz r9,NCBCacheLA0(KDP=r1) ; r8=r3&~0x3f
									 *   cmpw cr1,r8,r9 ; bne IntReturn ; bne cr1,@search_cache
									 * r1 at the handler == live KDP (PA_KDP). Dump r4/r7/r13 + the 4
									 * NCBCacheLA slots. MEASURED ROOT: (1) kFlagBlue clear — r7 holds leftover
									 * 68k-excursion garbage (0x1006xxxx PC), r7&0x00200000==0 every retry,
									 * because our forge slot-1 KCall skips the NK trap prologue
									 * `lwz r7, EWA.Flags(r1)` (NKInterrupts.s:1811). */
									fprintf(stderr, "[SRR0-RAC @KCall1] r4=%08x r7=%08x r13=%08x | r7&blue(0x00200000)=%08x r4&r13=%08x | "
									        "r8(r3&~3f)=%08x | LA0=%08x LA1=%08x LA2=%08x LA3=%08x\n",
									        gpr(4), gpr(7), gpr(13),
									        gpr(7) & 0x00200000u, gpr(4) & gpr(13),
									        r3v & 0xFFFFFFC0u,
									        vm_read_memory_4(lk + 0x340u), vm_read_memory_4(lk + 0x348u),
									        vm_read_memory_4(lk + 0x350u), vm_read_memory_4(lk + 0x358u));
										/* #62 r7-force probe — DONE & NEGATIVE (2026-06-25, reverted): forcing
										 * r7 |= 0x00200000 HERE (at the twi, before the exception is raised) did
										 * NOT advance the boot (program_max=8, 40 retries). ⟹ r7 is reloaded
										 * between this twi and the handler's `bcl` (or the handler's tested r7 is
										 * not this twi r7). So twi-r7 != handler-r7: the kFlagBlue VALUE at the
										 * handler entry (0x00f143a4) is not yet directly measured. The bounce
										 * BRANCH (kFlagBlue) is solid; the fix is the EWA blue-task classification
										 * layer, not a register poke. NEXT = decode-cache hook at the handler entry
										 * to read/force r7 THERE + check EWA.Flags kFlagBlue. */
									/* #62 (C) FALSIFIABLE PROBE — DONE & FALSIFIED (2026-06-25): setting
									 * kFlagBlue 0x00200000 in BOTH forge & live [0x660] did NOT advance the
									 * boot (program_max=8, 40 retries unchanged). So [KDP+0x660] is NOT the
									 * gate; the bounce is elsewhere in kcRunAlternateContext (and. r4,r13 /
									 * MRU / page-walk, or r7/kFlagBlue sourced from the EWA not [0x660]).
									 * State-mutating probe reverted; next = handler control-flow trace. */
								}
								fflush(stderr);
							}
						}
					}
				}
				/* NS_M18_TRACE_KCALLSEQ (default-OFF recon, NewWorld): map the DISTINCT KCall sequence
				 * (twi 0x0fff000N) to find a register-context KCall before the failing RunAlternateContext
				 * (slot 1). Logs the FIRST occurrence of each (slot,lr) site in order + r3/r4/r24. Catches
				 * KCalls pre-NK-dispatch (JIT/interp-agnostic), so it sees what the glue PROGRAM log misses. */
				{
					static int kq = -1;
					if (kq < 0) kq = (getenv("NS_M18_TRACE_KCALLSEQ") && MachineProfileIsNewWorld()) ? 1 : 0;
					if (kq && (opcode & 0xFFFF0000u) == 0x0FFF0000u) {
						const unsigned slot = opcode & 0xFFFFu;
						if (slot != 0) {
							static uint32 seen[128]; static int nseen = 0; static unsigned long nlog = 0;
							const uint32 key = (slot << 24) ^ (lr() & 0x00ffffffu);
							int dup = 0; for (int i = 0; i < nseen; i++) if (seen[i] == key) { dup = 1; break; }
							if (!dup && nseen < 128 && nlog < 80) {
								seen[nseen++] = key; nlog++;
								fprintf(stderr, "[KSEQ] #%lu slot=%u lr=%08x r3=%08x r4=%08x r24=%08x pc=%08x\n",
								        nlog, slot, lr(), gpr(3), gpr(4), gpr(24), pc());
								fflush(stderr);
							}
						}
					}
				}
				/* NS_M18_TRACE_MPSEL (default-OFF recon, NewWorld): for every KCall#8 (MPDispatch /
				 * kcMPDispatch), log the MPCall selector in r15 (per elliotnunn powermac-rom NKMPCalls.s)
				 * plus r3/r4. Pins whether MPCreateQueue(#15) / MPSetExceptionHandler(#56) — the R2 lazy
				 * producer of Task.ExceptionHandlerID=[task+0xf4] — is ever issued by HEAVY's boot.
				 * Read-only diagnostic, gated, NewWorld-only. NOT deduped (counts every MPDispatch). */
				{
					static int mp = -1;
					if (mp < 0) mp = (getenv("NS_M18_TRACE_MPSEL") && MachineProfileIsNewWorld()) ? 1 : 0;
					if (mp && (opcode & 0xFFFFu) == 8 && (opcode & 0xFFFF0000u) == 0x0FFF0000u) {
						static unsigned long mpn = 0;
						if (mpn < 200) {
							mpn++;
							/* MPDispatch selector = caller's saved r0 (kcMPDispatch: r15 := ContextBlock.r0),
							 * NOT r15-at-trap (a mode word). Log r0 = the MPCall number; r3=TaskID-arg. */
							fprintf(stderr, "[MPSEL] #%lu r0(MPCall)=%u r3=%08x r4=%08x r5=%08x r6=%08x r24=%08x lr=%08x\n",
							        mpn, (unsigned)gpr(0), gpr(3), gpr(4), gpr(5), gpr(6), gpr(24), lr());
							fflush(stderr);
						}
					}
				}
				{
					static int xc = -1, phase_ledger = -1;
					if (xc < 0) { xc = getenv("NS_M18_MM_XCUR_COUNT") ? 1 : 0; if (xc) atexit(ns_m18_mm_xcur_dump); }
					if (phase_ledger < 0) {
						const char *e = getenv("NS_JIT_PHASE_LEDGER");
						phase_ledger = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
					}
					if ((xc || phase_ledger) &&
					    (opcode & 0xFFFF0000u) == 0x0FFF0000u) {
						const unsigned slot = opcode & 0xFFFFu;
						/* The final shared slot is the >=16 overflow bucket; using the
						 * shared width keeps this producer bounded by the RPC snapshot. */
						g_mm_xcur_slotcnt[slot < NS_PHASE_KCALL_SLOTS - 1
							? slot : NS_PHASE_KCALL_SLOTS - 1]++;
					}
				}
				/* NS_M18_XCUR_TRACE: last-N slot-1 entries paired to the next slot-0 return. */
				{
					static int xt = -1;
					if (xt < 0) { const char *e = getenv("NS_M18_XCUR_TRACE");
					              xt = (e && *e && strcmp(e, "0") != 0 && MachineProfileIsNewWorld()) ? 1 : 0;
					              if (xt) {
						              const char *a = getenv("NS_M18_XCUR_TRACE_AFTER");
						              if (a && *a) {
							              char *end = NULL;
							              g_xt_after = strtoul(a, &end, 0);
							              if (*a == '-' || end == a || *end != '\0') {
								              g_xt_config_error = true;
								              g_xt_after = ~0ul;
								              fprintf(stderr, "[XCUR-TRACE] ERROR: invalid "
								                      "NS_M18_XCUR_TRACE_AFTER=%s; snapshots disabled\n", a);
							              }
						              }
						              atexit(ns_m18_xcur_trace_dump);
					              } }
					if (xt && (opcode & 0xFFFF0000u) == 0x0FFF0000u && ns_xt_writer_begin()) {
						const uint32 slot = opcode & 0xFFFFu;
						if (slot == 1) {
							g_xt_seen++;
							if (g_xt_seen <= g_xt_after) {
								/* Count-only before the requested ordinal: early snapshot reads changed
								 * the v02.13 timing branch, so the late arm must remain genuinely cheap. */
								g_xt_skipped++;
							} else {
								if (g_xt_fetch_pending) {
									g_xt_fetch_superseded++;
									g_xt_fetch_pending = false;
								}
								/* A second entry before slot 0 makes the prior row honestly incomplete;
								 * replacing it is preferable to falsely joining two excursions. */
								if (g_xt_pending) g_xt_superseded++;
								const uint32 lk = ns_nk_live_kdp_base(regs().sdr1);
								struct ns_xt_rec *r = &g_xt_ring[g_xt_seq % NS_XT_N];
								memset(r, 0, sizeof(*r));
								r->seq = g_xt_seq;
								r->srr0 = pc(); r->lr = lr();
								r->r3 = gpr(3); r->r4 = gpr(4); r->r5 = gpr(5);
								r->r6 = gpr(6); r->r7 = gpr(7); r->r30 = gpr(30); r->r31 = gpr(31);
								r->kdp340 = vm_read_memory_4(lk + 0x340);
								r->kdp658 = vm_read_memory_4(lk + 0x658);
								r->kdp65c = vm_read_memory_4(lk + 0x65c);
								r->kdpm14 = vm_read_memory_4(lk - 0x14);
								/* The requested MMCB must be in the measured EmulatorData aperture;
								 * fail closed outside it so a corrupt argument cannot become a host read. */
								if (gpr(3) >= 0x68000000u && gpr(3) <= 0x68ffff00u) {
									r->mmcb5c = vm_read_memory_4(gpr(3) + 0x5c);
									r->mmcba4 = vm_read_memory_4(gpr(3) + 0xa4);
									r->mmcbfc = vm_read_memory_4(gpr(3) + 0xfc);
								}
								r->t = ns_xt_now();
								g_xt_pending_seq = g_xt_seq++;
								g_xt_pending = true;
							}
						} else if (slot == 0 && g_xt_pending) {
							struct ns_xt_rec *r = &g_xt_ring[g_xt_pending_seq % NS_XT_N];
							if (r->seq == g_xt_pending_seq && !r->paired) {
								r->ret_srr0 = pc(); r->ret_lr = lr();
								r->ret_r3 = gpr(3); r->ret_r4 = gpr(4); r->ret_r5 = gpr(5);
								r->ret_r24 = gpr(24);
								/* r24 may be stale during the native seam. Re-read the exact
								 * entry MMCB's saved resume word so the row does not promote
								 * that proxy into a claimed 68k continuation. */
								if (r->r3 >= 0x68000000u && r->r3 <= 0x68ffff00u) {
									r->ret_mmcbfc = vm_read_memory_4(r->r3 + 0xfc);
									NSM18MixedModeResumePublish((uint64_t)r->seq,
									    r->ret_lr, r->ret_mmcbfc);
								}
								r->paired = true;
								g_xt_paired++;
								g_xt_fetch_pending_seq = r->seq;
								g_xt_fetch_pending = true;
							} else {
								g_xt_lost++;
							}
							g_xt_pending = false;
						} else if (g_xt_pending) {
							struct ns_xt_rec *r = &g_xt_ring[g_xt_pending_seq % NS_XT_N];
							if (r->seq == g_xt_pending_seq) {
								if (r->intervening++ == 0) r->first_intervening_slot = slot;
							} else {
								g_xt_lost++;
								g_xt_pending = false;
							}
						}
						ns_xt_writer_end();
					}
				}
				{
					static int k15 = -1;
					if (k15 < 0) k15 = getenv("NS_M18_TRACE_KCALL15") ? 1 : 0;
					if (k15 && (opcode & 0xFFFF0000u) == 0x0FFF0000u) {
						const unsigned slot = opcode & 0xFFFFu;
						static unsigned long klines = 0;
						if ((slot >= 2 || slot == 15) && klines < 200) {
							klines++;
							const uint32 lk = ns_nk_live_kdp_base(regs().sdr1);
							fprintf(stderr, "[KCALL] #%lu slot=%u pc=%08x lr=%08x r3=%08x "
							        "KDP=%08x +0x37c=%08x +0x648=%08x +0x5f0=%08x "
							        "slot15[+0x%x]=%08x%s\n",
							        klines, slot, pc(), lr(), gpr(3), lk,
							        vm_read_memory_4(lk+0x37c), vm_read_memory_4(lk+0x648),
							        vm_read_memory_4(lk+0x5f0), 0x5f0u+4u*15u,
							        vm_read_memory_4(lk+0x5f0u+4u*15u),
							        slot == 15 ? "  <<< SLOT-15 POOL-GROW EXHAUSTION" : "");
							fflush(stderr);
						}
					}
				}
				/* NS_M18 S3-impl T4: under the master gate the real NK PROGRAM
				 * vector (0x50314700, NK-published [KDP+0x37c]) owns the 0x700
				 * trap. Resolve it LIVE (the forged g_exc_entry_table.program_entry
				 * is NULLED by the T3/T4 retirement) and ExcEnter re-pointed at the
				 * NK vector — symmetric with the sc retirement above. Stop-rule #6:
				 * an unresolved slot (install not run — pre-S2b) STOPs. Inert at
				 * default-OFF (the legacy forged-table path below is byte-identical). */
				if (NkSupervisorEnabled()) {
					/* #3116/#3220 WP3 (NS_WP3=trap-latch, default off): once all boot-era
					 * trap-leg publications have completed for the active SDR1, bypass the
					 * per-trap MMU-consult/reconciliation polls while keeping lowmem [0]
					 * watched and all exception/slot-15/apply semantics intact.
					 * Default off: latched_sdr1 stays 0 so this is one not-taken branch. */
					if (__builtin_expect(ns_wp3_trap_latch_fast_eligible(regs().sdr1), false)) {
						uint32 fast_vec = 0;
						const uint32 caller_r1 = gpr(1), caller_lr = lr();
						if (SheepExcProgramTrapLatched(caller_r1, opcode, pc(),
						                               regs().sdr1, &fast_vec)) {
							ExcEntryTable fast_tbl = {};
							fast_tbl.program_entry = fast_vec;
							const ExcTransition tnk = ExcEnter(pc(), regs().msr, EXC_PROGRAM, &fast_tbl);
							apply_exception_entry(ExcEntryPlan::with_sprg_save(tnk, caller_r1, caller_lr),
							                      "HOST_PROGRAM", "program_tnk_latched");
							return;
						}
					}
					/* S3 ECB re-publish (reviewer MSG-34 arm A): publish the producer-built
					 * ECB at the live KDP HERE — the first PROGRAM trap is post-NK-KDP-init
					 * (the NK already published +0x37c, read just below) yet BEFORE the slot-0
					 * handler consumes the ECB on this same invocation → publish-before-consume,
					 * no livelock. (SDR1-set was too early: the NK's KDP self-publish clobbers
					 * an early write.) One-shot + self-gated inside the helper. */
					ns_nk_republish_ecb_live(regs().sdr1);
					ns_m18_heavy_resume_redirect(regs().sdr1, pc());  /* B2 step 2 (HEAVY): propagate e904 continuation EDP->live CB once populated */
					ns_diag_seed_dispatch_live(regs().sdr1);  /* DIAG default-OFF: causal test for dr68k=0 */
					ns_m18_paged_read_dump(&regs());  /* DIAG default-OFF: paged-MMU-aware live read */
					/* NS_M18 Leg-C (default-OFF NS_M18_SYSTASK_SHIM): cause the GUEST to run
					 * the real NK MakeUnready/MakeReady on the pre-existing System task →
					 * dr68k→1. Transparent to this trap delivery (snapshots/restores regs);
					 * the persistent effect is the NK's own queue/priority writes. */
					ns_m18_systask_shim(regs().sdr1);
					ExcTransition tnk = SheepExcProgramVectorNk(pc(), regs().msr,
					                        ns_nk_live_kdp_base(regs().sdr1));   /* S3 A1: live KDP */
					if (tnk.pc == EXC_PC_UNRESOLVED) {
						fprintf(stderr, "[EXC-NK] FATAL: trap (%s) taken at pc=%08x but "
						        "KDP+0x37c (NK PROGRAM vector) unresolved — install not "
						        "run (pre-S2b expected). STOP (Stop-rule #6).\n",
						        is_twi ? "twi" : "tw", pc());
						/* S3 Task-0 DYNAMIC TRACE (gated, DIAGNOSTIC — NOT the fix).
						 * Instead of STOPping, deliver the program exception to the KNOWN
						 * NK handler 0x50314700 (the [PROBE✓] default the retired forge used
						 * to publish at KDP+0x37c) and CONTINUE, to answer the i-vs-ii fork:
						 * does the NK then run its own init and SELF-PUBLISH KDP+0x37c (→ (i),
						 * watch 68ffe37c) or wander/re-trap (→ (ii)/other)? Hardcodes the handler
						 * ON PURPOSE as a probe (Stop-rule #6 forbids it in the SHIPPED path —
						 * this is default-OFF + explicitly diagnostic). The real S3-impl fix
						 * wires the NK's own publication. */
						if (getenv("NS_NK_PROBE_DELIVER")) {
							/* Handler configurable: NS_NK_PROBE_HANDLER (default = forge 0x50314700;
							 * the NK-intended PROGRAM vector is relocbase+0x4b80 = 0x50314b80, which
							 * advances SRR0+4 and rfi's — CD-1 lead #2). */
							const char *he = getenv("NS_NK_PROBE_HANDLER");
							uint32 handler = he ? (uint32)strtoul(he, 0, 0) : 0x50314700u;
							ExcEntryTable pt; pt.interrupt_entry = 0; pt.syscall_entry = 0;
							pt.program_entry = handler; pt.external_entry = 0;
							ExcTransition td = ExcEnter(pc(), regs().msr, EXC_PROGRAM, &pt);
							const uint32 caller_r1 = gpr(1), caller_lr = lr();
							SheepExcProgramShim(caller_r1, caller_lr, opcode, td.srr0, td.pc);
							apply_exception_entry(ExcEntryPlan::with_sprg_save(td, caller_r1, caller_lr),
							                      "HOST_PROGRAM", "program_td");
							fprintf(stderr, "[NK-PROBE] DIAGNOSTIC deliver: PROGRAM trap -> %08x "
							        "(srr0=%08x srr1=%08x msr=%08x) — watch KDP+0x37c for self-publish\n",
							        handler, td.srr0, td.srr1, td.msr);
							return;
						}
						/* S3 Task-0 DYNAMIC TRACE mode 2 (gated, DIAGNOSTIC — the reviewer's exact
						 * suggestion): instead of running the handler, just SKIP the twi (let the
						 * service call "return" as a no-op, pc+=4) and continue, to test the ORDERING
						 * hypothesis directly: if the NK is allowed PAST this first service-call trap,
						 * does it REACH and RUN its own code that writes KDP+0x37c (→ (i)), or
						 * quiesce/loop without it (→ (ii))? Does NOT run/​hardcode a handler — purely
						 * lets the NK proceed. Default-OFF, diagnostic. */
						if (getenv("NS_NK_PROBE_SKIP")) {
							static long skips = 0;
							if ((skips++ & (skips - 1)) == 0)   /* log 1,2,4,8,… */
								fprintf(stderr, "[NK-PROBE] SKIP twi at pc=%08x (#%ld) — pc+=4, watch KDP+0x37c\n",
								        pc(), skips);
							increment_pc(4);
							return;
						}
						/* S1/S3 recon (gated): dump the LIVE NK bytes around the trap PC
						 * via the consult-translated reader, so the trap instruction +
						 * surrounding NK code can be decoded offline (capstone) — confirms
						 * the wall-move target is coherent NK code, not a wrong-address
						 * artifact. Diagnostic only, on an already-aborting path. */
						if (getenv("NS_DUMP_TRAP_BYTES")) {
							/* S3 divergence trace: LR/CTR reveal the caller that branched into
							 * the window placeholder slot (where execution left the ROM-NK init). */
							fprintf(stderr, "[TRAP-REGS] pc=%08x lr=%08x ctr=%08x srr0=%08x srr1=%08x "
							        "r1=%08x r3=%08x r9=%08x r12=%08x\n",
							        pc(), lr(), ctr(), regs().srr0, regs().srr1,
							        gpr(1), gpr(3), gpr(9), gpr(12));
							/* S3 divergence (reviewer MSG22 (b)): dump the block-transition ring so
							 * the LAST ROM-NK PC before the window entry is visible — and whether the
							 * entry was a trap-vector vs a branch/rfi. Needs NS_JIT_TRACE_RING=1. */
							ppc_jit_dump_trace_ring();
							uint32 base = pc() - 0x20;
							fprintf(stderr, "[TRAP-BYTES] virt %08x window (phys via consult), 24 words from %08x:\n", pc(), base);
							for (int w = 0; w < 24; w += 4) {
								fprintf(stderr, "  %08x: %08x %08x %08x %08x\n",
								        base + w*4,
								        vm_read_memory_4(base + (w+0)*4), vm_read_memory_4(base + (w+1)*4),
								        vm_read_memory_4(base + (w+2)*4), vm_read_memory_4(base + (w+3)*4));
							}
							/* S3 recon: dump the live KDP exception-vector table (KDP=0x68ffe000;
							 * EXT=+0x374, PROGRAM=+0x37c, EXT-published=+0x384, SC=+0x390) to see
							 * which vectors the NK has published by this trap — disambiguates
							 * install-ordering (all unset) vs wrong-resolver-cell (handler value
							 * present at a different offset). 0x50314700 = the published PROGRAM
							 * handler we expect at +0x37c. */
							uint32 kdp = 0x68ffe000;
							fprintf(stderr, "[TRAP-KDP] KDP exc-vector cells (want PROGRAM@+0x37c=0x50314700):\n");
							for (uint32 o = 0x360; o <= 0x394; o += 4)
								fprintf(stderr, "  KDP+0x%03x (%08x) = %08x\n", o, kdp + o, vm_read_memory_4(kdp + o));
						}
						abort();
					}
					/* S3 A1 livelock debug (gated): what handler did the live KDP resolve to,
					 * and why does it return to 0x6806e8c0? Log the first few deliveries. */
						static const bool s_nk_deliver_debug = MachineEnvFlag("NS_NK_DELIVER_DEBUG");
						if (s_nk_deliver_debug) {
						static long dn = 0;
						if (dn++ < 8) {
							uint32 lk = ns_nk_live_kdp_base(regs().sdr1);
							uint32 svc = vm_read_memory_4(lk+0x5f0);
							uint32 ecb = vm_read_memory_4(lk+0x65c);
							fprintf(stderr, "[A1-DELIVER #%ld] trap@%08x -> handler tnk.pc=%08x "
							        "(srr0=%08x srr1=%08x msr=%08x) | KDP=%08x [KDP+0x37c]=%08x "
							        "svc[KDP+0x5f0]=%08x ECB[KDP+0x65c]=%08x [KDP+0x648]=%08x | "
							        "r3=%08x r6=%08x r7=%08x\n", dn, pc(), tnk.pc,
							        tnk.srr0, tnk.srr1, tnk.msr, lk, vm_read_memory_4(lk+0x37c),
							        svc, ecb, vm_read_memory_4(lk+0x648), gpr(3), gpr(6), gpr(7));
							if (dn == 1 && getenv("NS_DUMP_LOWMEM")) {
								/* dump the LIVE slot-0 base service + the RFI source (lr-0x70..lr)
								 * for the reviewer's fresh subagent. lr=the caller into the table. */
								uint32 rfi_src = 0x00f24460;   /* loaded-NK RFI source (trace ring: 0x00f244e8 rfi -> 0x6806e8c0) */
								fprintf(stderr, "[LOWMEM] slot-0 service @%08x (live), 24 words:\n", svc);
								for (int w = 0; w < 24; w += 4)
									fprintf(stderr, "  %08x: %08x %08x %08x %08x\n", svc+w*4,
									        vm_read_memory_4(svc+(w+0)*4), vm_read_memory_4(svc+(w+1)*4),
									        vm_read_memory_4(svc+(w+2)*4), vm_read_memory_4(svc+(w+3)*4));
								fprintf(stderr, "[LOWMEM] RFI-source region @%08x (live, lr=%08x), 28 words:\n", rfi_src, lr());
								for (int w = 0; w < 28; w += 4)
									fprintf(stderr, "  %08x: %08x %08x %08x %08x\n", rfi_src+w*4,
									        vm_read_memory_4(rfi_src+(w+0)*4), vm_read_memory_4(rfi_src+(w+1)*4),
									        vm_read_memory_4(rfi_src+(w+2)*4), vm_read_memory_4(rfi_src+(w+3)*4));
								/* S3 ECB-base confirm-dump (reviewer MSG-32 H1): side-by-side the
								 * NK's LIVE KDP handoff cells vs the producer's FORGE KDP. Expect:
								 * live +0x648/+0x5f0/+0x37c populated, live +0x65c (ECB) = 0 (the lone
								 * hole — producer's field, written to the abandoned forge base);
								 * forge +0x65c populated + the forge ECB block at 0x68fff000 valid.
								 * Forge side uses the FLAT phys reader — the 0x68xxxxxx cells must NOT
								 * go through the live DBAT-window consult (reviewer's addr-space trap). */
								uint32 fk = NK_KDP_FORGE_BASE;   /* 0x68ffe000 */
								fprintf(stderr, "[ECB-CMP] live KDP=%08x  vs  forge KDP=%08x\n", lk, fk);
								for (uint32 o = 0x640; o <= 0x66c; o += 4)
									fprintf(stderr, "  +0x%03x: live[%08x]=%08x  forge[%08x]=%08x\n",
									        o, lk+o, vm_read_memory_4(lk+o),
									        fk+o, vm_phys_read_memory_4(fk+o));
								uint32 fecb = fk + 0x1000;       /* forge ECB @ 0x68fff000 (glue:3254) */
								/* producer pre-pop (glue:3331-3354): ctx = ecb+0x100, then
								 *   ctx+0xfc  (= ecb+0x1fc) = dispatch (ROMBase+0x46f900)
								 *   ctx+0x1c4 (= ecb+0x2c4) = saved r24 (68k reset PC)
								 *   ctx+0x1ec (= ecb+0x2ec) = saved r29 (mirror dispatch table)
								 *   ecb+0x7fc..            = 0x97-entry 68k opcode table
								 * (the 3326-3327 comment header's "+0xfc/+0x104" are RELATIVE TO ctx,
								 * not ecb — the earlier dump read the wrong absolute offsets.) */
								fprintf(stderr, "[ECB-CMP] forge ECB @%08x (flat): dispatch[+0x1fc]=%08x "
								        "r24[+0x2c4]=%08x r29[+0x2ec]=%08x table[+0x7fc]=%08x\n", fecb,
								        vm_phys_read_memory_4(fecb+0x1fc), vm_phys_read_memory_4(fecb+0x2c4),
								        vm_phys_read_memory_4(fecb+0x2ec), vm_phys_read_memory_4(fecb+0x7fc));
								/* live KDP +0x654 -> forge ctx base (ecb+0x100 = 0x68fff100); dump the ctx
								 * dispatch there too (ctx+0xfc = 0x68fff1fc). */
								fprintf(stderr, "[ECB-CMP] live[+0x654]=%08x ctx@%08x: +0x00=%08x ctx_dispatch[+0xfc]=%08x\n",
								        vm_read_memory_4(lk+0x654), fecb+0x100,
								        vm_phys_read_memory_4(fecb+0x100), vm_phys_read_memory_4(fecb+0x1fc));
								/* T0 ECB-fix recon (reviewer MSG-33): classify the mirror refs. Read the
								 * LIVE targets in the ROM AREA (0x50000000..0x50500000, ROM_AREA_SIZE=5MB;
								 * dispatch 0x5046f900 + r29 0x50480000 are in the extra-1MB mirror region
								 * past ROM_SIZE=4MB). Identity-mapped (V=P), so vm_read_memory_4 reads the
								 * live value. Valid PPC code/data here ⇒ ROM-resident (ref STAYS). */
								fprintf(stderr, "[ECB-T0] dispatch@5046f900: %08x %08x %08x %08x | r29@50480000: %08x %08x %08x\n",
								        vm_read_memory_4(0x5046f900), vm_read_memory_4(0x5046f904),
								        vm_read_memory_4(0x5046f908), vm_read_memory_4(0x5046f90c),
								        vm_read_memory_4(0x50480000), vm_read_memory_4(0x50480004),
								        vm_read_memory_4(0x50480008));
								/* VERIFICATION (dr68k): does the LIVE loaded-NK init match the static NS_DUMP_ROM disasm?
								 * Static: 0x10484 page-fill (lwz r12,-0x20(r1)); 0x100b8 seed (stw r5,-0x900). If LIVE
								 * differs the staged prcl != NS_DUMP_ROM image -> entry-structure analysis SUSPECT. */
								fprintf(stderr, "[NK-ENTRY] live 0x00f10000:%08x %08x %08x | 0x10040:%08x | 0x10484:%08x | 0x100b8:%08x | 0x100bc:%08x\n",
								        vm_read_memory_4(0x00f10000), vm_read_memory_4(0x00f10004), vm_read_memory_4(0x00f10008),
								        vm_read_memory_4(0x00f10040), vm_read_memory_4(0x00f10484), vm_read_memory_4(0x00f100b8),
								        vm_read_memory_4(0x00f100bc));
								/* dr68k (a): dump the guest MacOS.elf Trampoline code around the r3 writer
								 * 0x0020beb0 (24 words) + ConfigInfo fields it may read, to find what INPUT
								 * yields r3=0x3000 (live bytes — the Trampoline is RAM, not in NS_DUMP_ROM). */
								fprintf(stderr, "[TRAMP-R3] code@0x0020be80:");
								for (uint32 a = 0x0020be80; a < 0x0020bf00; a += 4) fprintf(stderr, " %08x", vm_read_memory_4(a));
								fprintf(stderr, "\n[TRAMP-R3] ConfigInfo@0x00f0d000 +0x38(base)=%08x +0x4c(off)=%08x | boot-args[+0xc]=%08x [[+0xc]+0xc]=%08x\n",
								        vm_read_memory_4(0x00f0d038), vm_read_memory_4(0x00f0d04c), vm_read_memory_4(0x0118000c), vm_read_memory_4(0x0118300c));
							}
						}
					}
					const uint32 caller_r1 = gpr(1), caller_lr = lr();
					SheepExcProgramShim(caller_r1, caller_lr, opcode, tnk.srr0, tnk.pc);
					apply_exception_entry(ExcEntryPlan::with_sprg_save(tnk, caller_r1, caller_lr),
					                      "HOST_PROGRAM", "program_tnk");
					return;
				}
				ExcTransition t = ExcEnter(pc(), regs().msr, EXC_PROGRAM,
				                           &g_exc_entry_table);
				if (t.pc == EXC_PC_UNRESOLVED) {
					/* Trap taken with no resolved 0x700 entry (the
					 * NS_NW_FE1F_SURFACE=0 opt-out — the surface is newworld
					 * default since Task C — or a stray trap): loud
					 * capture-abort — the execute_syscall FATAL idiom, with
					 * the trap word + slot-id decode (the entry-vector
					 * placeholders encode their slot id:
					 * twi 31,r31,N = 0x0fff000N). */
					const bool is_slot = (opcode & 0xFFFF0000u) == 0x0FFF0000u;
					fprintf(stderr, "[EXC] FATAL: trap (%s) taken at pc=%08x with "
					        "unresolved program entry (word=%08x slot=%d "
					        "SRR0=%08x SRR1=%08x msr=%08x lr=%08x r1=%08x) - "
					        "NS_NW_FE1F_SURFACE=0 opt-out is set (newworld default arms it)\n",
					        is_twi ? "twi" : "tw", pc(), opcode,
					        is_slot ? (int)(opcode & 0xFFFFu) : -1,
					        t.srr0, t.srr1, regs().msr, lr(), gpr(1));
					fprintf(stderr, "[EXC] FATAL: trap capture: r0=%08x r3=%08x "
					        "r4=%08x r5=%08x r6=%08x r7=%08x r8=%08x r9=%08x r10=%08x\n",
					        gpr(0), gpr(3), gpr(4), gpr(5), gpr(6), gpr(7),
					        gpr(8), gpr(9), gpr(10));
					abort();
				}
				/* Resolved: the 0x700 vector-stub shim (SPRG1:=caller r1,
				 * SPRG2:=caller LR — the same two SPR writes as the sc stub;
				 * the 0x700 handler's save helper 0x50313d40 consumes both)
				 * + the delivered-program counter/telemetry. Then apply the
				 * transition atomically. NO increment_pc — PC set absolutely
				 * (SRR0 = the trap instruction itself, per PEM). */
				const uint32 caller_r1 = gpr(1), caller_lr = lr();
				SheepExcProgramShim(caller_r1, caller_lr, opcode, t.srr0, t.pc);
				apply_exception_entry(ExcEntryPlan::with_sprg_save(t, caller_r1, caller_lr),
				                      "HOST_PROGRAM", "program_t");
				return;
			}
			/* untaken trap: handled below as a named no-op */
		}
	}
	/* #2927: an untaken tw/twi is a no-op on every profile (PEM), not an illegal word. */
	{
		const uint32 primary = opcode >> 26;
		const bool is_twi = (primary == 3);
		const bool is_tw  = (primary == 31 && ((opcode >> 1) & 0x3FF) == 4);
		if (is_twi || is_tw) {
			const uint32 to = (opcode >> 21) & 0x1F;
			const int32  a  = (int32)gpr((opcode >> 16) & 0x1F);
			const int32  b  = is_twi ? (int32)(int16)(opcode & 0xFFFF)
			                         : (int32)gpr((opcode >> 11) & 0x1F);
			const bool taken = ((to & 0x10) && (a <  b)) ||
			                   ((to & 0x08) && (a >  b)) ||
			                   ((to & 0x04) && (a == b)) ||
			                   ((to & 0x02) && ((uint32)a <  (uint32)b)) ||
			                   ((to & 0x01) && ((uint32)a >  (uint32)b));
			if (!taken) {
				s_illegal_benign_untaken_trap++;
				ns_ct_illegal_nop(opcode, pc());   /* tripwire row illegal_nop.untaken_trap */
				increment_pc(4);
				return;
			}
			/* A taken trap reaches here only where no 0x700 delivery exists (paravirtual,
			 * OldWorld, an unserved newclassic trap): a real leniency, so it is reported. */
		}
	}

	/* #3599: G3/750 ((PVR >> 16) == 8) has no AltiVec unit (or dst/dstst/dss).
	 * Deliver architectural 0x700 PROGRAM illegal before generic counting or
	 * ignoreillegal so NK probes stay scalar and generic illegals stay clean.
	 * When NS_WP4_PROGRAM_EXC=illegal is armed, let it handle and count below. */
	if (__builtin_expect(ns_cpu_model_is_g3_pvr((uint32_t)PVR), false) &&
	    ns_cpu_model_is_altivec_opcode(opcode) &&
	    !ns_wp4_program_exc_state().illegal &&
	    deliver_g3_altivec_program_exception(opcode))
		return;

	/* #2927: the generic path (census, live lines, optional stop), then the old skip. */
	ns_illegal_generic((uint32)pc(), opcode, (uint32)lr(), regs().msr);
	/* #3117 WP4 step 4 (opt-in): raise the architectural illegal-instruction exception
	 * instead of the NOP skip below. Untaken tw/twi returned above and never reach here. */
	if (__builtin_expect(ns_wp4_program_exc_state().illegal, false) &&
	    wp4_program_exception(opcode, NS_WP4_PROGRAM_ILLEGAL))
		return;
	if (PrefsFindBool("ignoreillegal")) {
		ns_ct_illegal_nop(opcode, pc());   /* #2927: count-only */
		increment_pc(4);
		return;
	}
#endif
	fprintf(stderr, "Illegal instruction at %08x, opcode = %08x\n", pc(), opcode);

#ifdef SHEEPSHAVER
	if (PrefsFindBool("ignoreillegal")) {
		increment_pc(4);
		return;
	}
#endif

#if ENABLE_MON
	disass_ppc(stdout, pc(), opcode);

	// Start up mon in real-mode
	const char *arg[4] = {"mon", "-m", "-r", NULL};
	mon(3, arg);
#endif
	abort();
}

#ifdef SHEEPSHAVER
namespace wp4_program_witness {
std::atomic<bool> active{false};
std::atomic<bool> enabled{false};
// The exit-dump drain can race a late CPU hook; never destroy its mutex.
Core &core() { static Core *const c=new Core;return *c; }
static bool sink(void *,const char *p,size_t n) {
    return fwrite(p,1,n,stderr)==n && fflush(stderr)==0;
}
Identity observation_identity(const powerpc_registers *r) {
    Identity i=identity(r);
    if(!core().scope_supported || !TrampolineLoaderRomIdentityBound() ||
        !TrampolineLoaderActiveRomIsExactV0228() || ns_m18_vm_shadow_active_flag)
        i.depth=0; // Scope changes refuse the current frame; never repair its state.
    return i;
}
static void finish() {core().stop("process-end");}
void init() {
    const char *gate=getenv("NS_WP4_PROGRAM_WITNESS");
    if(!gate || !*gate)return;
    const auto &p=ns_wp4_program_exc_state();
    const char *wp3=getenv("NS_WP3");
    if((enabled=core().configure(gate,p.illegal,p.privileged,!wp3 || !*wp3,sink,nullptr)))
        NSExitDumpRegisterNamed("wp4_program_witness",finish);
}
uint64_t before_active(const powerpc_registers *r,uint32_t pc,uint32_t op,bool native) {
    if(!active.load())return 0;
    return core().before(capture(*r),observation_identity(r),pc,op,native);
}
void after_active(uint64_t token,const powerpc_registers *r,bool native) {
    if(token && active.load())core().after(token,capture(*r),observation_identity(r),native);
}
}

/* #3117 WP4 step 4: deliver an illegal or privileged program exception through the same
 * route a taken tw/twi uses on the NanoKernel-supervisor arm (execute_illegal above): the
 * same pre-delivery publications, the live KDP+0x37c program vector, SheepExcProgramShim's
 * SPRG1/SPRG2 save, and the shared entry writer. Only SRR1's cause bit differs.
 * Why a copy rather than a shared function: the trap route is the default product path and
 * this trial is opt-in with no live traffic, so the trap code is left byte-for-byte alone.
 * If the trap route gains a pre-delivery step, this copy must gain it too.
 * Not covered: the trap-latch fast route (it serves only the trap words it sealed on) and
 * every non-NanoKernel arm, which keep the lenient behaviour and count a refusal. */
bool powerpc_cpu::wp4_program_exception(uint32 opcode, int cause_index)
{
	NsWp4ProgramExcState &s = ns_wp4_program_exc_state();
	const NsWp4ProgramCause cause = (NsWp4ProgramCause)cause_index;
    // Capture the actual faulting registers BEFORE pre-delivery publications.
    // A matching nonce is data evidence, not proof that the app prefix retired.
    if(wp4_program_witness::enabled)
        wp4_program_witness::core().begin(wp4_program_witness::capture(regs()),
            wp4_program_witness::observation_identity(regs_ptr()),unsigned(cause),opcode,
            wp4_program_witness::core().scope_supported && NkSupervisorEnabled() &&
            TrampolineLoaderRomIdentityBound() && TrampolineLoaderActiveRomIsExactV0228() &&
            !ns_m18_vm_shadow_active_flag);
	if (!NkSupervisorEnabled()) {
		s.refused_scope[cause]++;
		return false;
	}
	/* Foreign supervisor realm (guest_vec_route.h): its own physical 0x700 stub, with
	 * the same cause bits; none of the NanoKernel pre-delivery hooks below run. */
	if (guest_vector_foreign()) {
		ExcEntryTable none = {};
		guest_vector_enter(ns_guest_vec::kProgram,
		                   ns_wp4_program_with_cause(ExcEnter(pc(), regs().msr, EXC_PROGRAM, &none),
		                                             cause),
		                   "program_wp4");
		s.delivered[cause]++;
		return true;
	}
	ns_nk_republish_ecb_live(regs().sdr1);
	ns_m18_heavy_resume_redirect(regs().sdr1, pc());
	ns_diag_seed_dispatch_live(regs().sdr1);
	ns_m18_paged_read_dump(&regs());
	ns_m18_systask_shim(regs().sdr1);
	const ExcTransition trap_entry = SheepExcProgramVectorNk(pc(), regs().msr,
	                                     ns_nk_live_kdp_base(regs().sdr1));
	if (trap_entry.pc == EXC_PC_UNRESOLVED) {
        if(wp4_program_witness::active.load())wp4_program_witness::core().stop("unresolved-target");
		s.unresolved[cause]++;
		return false;
	}
	const ExcTransition t = ns_wp4_program_with_cause(trap_entry, cause);
	if (s.logged < 16) {
		s.logged++;
		fprintf(stderr, "[WP4-PROGRAM] DELIVER #%llu cause=%s pc=%08x opcode=%08x msr=%08x "
		        "srr0=%08x srr1=%08x handler=%08x handler_msr=%08x planned_only=1\n",
		        (unsigned long long)(s.delivered[cause] + 1), ns_wp4_program_cause_name(cause),
		        (uint32)pc(), opcode, regs().msr, t.srr0, t.srr1, t.pc, t.msr);
		fflush(stderr);
	}
	const uint32 caller_r1 = gpr(1), caller_lr = lr();
	SheepExcProgramShim(caller_r1, caller_lr, opcode, t.srr0, t.pc);
	const ExcEntryPlan plan=ExcEntryPlan::with_sprg_save(t,caller_r1,caller_lr);
	if(wp4_program_witness::active.load())
		wp4_program_witness::core().permit(plan,wp4_program_witness::observation_identity(regs_ptr()),opcode);
	apply_exception_entry(plan,"HOST_PROGRAM","program_wp4");
    if(wp4_program_witness::active.load())
        wp4_program_witness::core().committed_entry(wp4_program_witness::capture(regs()),
            wp4_program_witness::observation_identity(regs_ptr()));
	s.delivered[cause]++;
	return true;
}

bool powerpc_cpu::deliver_g3_altivec_program_exception(uint32 opcode)
{
	if (!NkSupervisorEnabled())
		return false;
	if (guest_vector_foreign()) {   /* foreign realm: its own 0x700 stub (guest_vec_route.h) */
		ExcEntryTable none = {};
		guest_vector_enter(ns_guest_vec::kProgram,
		                   ns_wp4_program_with_cause(ExcEnter(pc(), regs().msr, EXC_PROGRAM, &none),
		                                             NS_WP4_PROGRAM_ILLEGAL),
		                   "program_g3_altivec");
		return true;
	}
	ns_nk_republish_ecb_live(regs().sdr1);
	ns_m18_heavy_resume_redirect(regs().sdr1, pc());
	ns_diag_seed_dispatch_live(regs().sdr1);
	ns_m18_paged_read_dump(&regs());
	ns_m18_systask_shim(regs().sdr1);
	const ExcTransition trap_entry = SheepExcProgramVectorNk(pc(), regs().msr,
	                                     ns_nk_live_kdp_base(regs().sdr1));
	if (trap_entry.pc == EXC_PC_UNRESOLVED)
		return false;
	const ExcTransition t = ns_wp4_program_with_cause(trap_entry, NS_WP4_PROGRAM_ILLEGAL);
	const uint32 caller_r1 = gpr(1), caller_lr = lr();
	SheepExcProgramShim(caller_r1, caller_lr, opcode, t.srr0, t.pc);
	apply_exception_entry(ExcEntryPlan::with_sprg_save(t, caller_r1, caller_lr),
	                      "HOST_PROGRAM", "program_g3_altivec");
	return true;
}
#endif

/* Privileged-instruction gate for the opt-in trial: placed first in each handler, so a
 * faulting instruction has no side effect (a real 7400 checks privilege before executing).
 * Default off: one predictable load of a process-static flag. */
#ifdef SHEEPSHAVER
#define NS_WP4_PRIVILEGED_GATE(opcode)                                                \
	do {                                                                            \
		if (__builtin_expect(ns_wp4_program_privileged_faults(regs().msr), false) && \
		    wp4_program_exception((opcode), NS_WP4_PROGRAM_PRIVILEGED))              \
			return;                                                             \
	} while (0)
#else
#define NS_WP4_PRIVILEGED_GATE(opcode) do { } while (0)
#endif

void powerpc_cpu::execute_nop(uint32 opcode)
{
	increment_pc(4);
}

/**
 *	Helper class to compute the overflow/carry condition
 *
 *		OP		Operation to perform
 */

template< class OP >
struct op_carry {
	static inline bool apply(uint32, uint32, uint32) {
		return false;
	}
};

template<>
struct op_carry<op_add> {
	static inline bool apply(uint32 a, uint32 b, uint32 c) {
		// TODO: use 32-bit arithmetics
		uint64 carry = (uint64)a + (uint64)b + (uint64)c;
		return (carry >> 32) != 0;
	}
};

template< class OP >
struct op_overflow {
	static inline bool apply(uint32, uint32, uint32) {
		return false;
	}
};

template<>
struct op_overflow<op_neg> {
	static inline bool apply(uint32 a, uint32, uint32) {
		return a == 0x80000000;
	};
};

template<>
struct op_overflow<op_add> {
	static inline bool apply(uint32 a, uint32 b, uint32 c) {
		// TODO: use 32-bit arithmetics
		int64 overflow = (int64)(int32)a + (int64)(int32)b + (int64)(int32)c;
		return (((uint64)overflow) >> 63) ^ (((uint32)overflow) >> 31);
	}
};

/**
 *	Perform an addition/substraction
 *
 *		RA		Input operand register, possibly 0
 *		RB		Input operand either register or immediate
 *		RC		Input carry
 *		CA		Predicate to compute the carry out of the operation
 *		OE		Predicate to compute the overflow flag
 *		Rc		Predicate to record CR0
 **/

template< class RA, class RB, class RC, class CA, class OE, class Rc >
void powerpc_cpu::execute_addition(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 c = RC::get(this, opcode);
	uint32 d = a + b + c;

	// Set XER (CA) if instruction affects carry bit
	if (CA::test(opcode))
		xer().set_ca(op_carry<op_add>::apply(a, b, c));

	// Set XER (OV, SO) if instruction has OE set
	if (OE::test(opcode))
		xer().set_ov(op_overflow<op_add>::apply(a, b, c));

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Generic arithmetic instruction
 *
 *		OP		Operation to perform
 *		RD		Output register
 *		RA		Input operand register
 *		RB		Input operand register or immediate (optional: operand_NONE)
 *		RC		Input operand register or immediate (optional: operand_NONE)
 *		OE		Predicate to compute overflow flag
 *		Rc		Predicate to record CR0
 **/

template< class OP, class RD, class RA, class RB, class RC, class OE, class Rc >
void powerpc_cpu::execute_generic_arith(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 c = RC::get(this, opcode);

	uint32 d = op_apply<uint32, OP, RA, RB, RC>::apply(a, b, c);

	// Set XER (OV, SO) if instruction has OE set
	if (OE::test(opcode))
		xer().set_ov(op_overflow<OP>::apply(a, b, c));

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// commit result to output operand
	RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Rotate Left Word Immediate then Mask Insert
 *
 *		SH		Shift count
 *		MA		Mask value
 *		Rc		Predicate to record CR0
 **/

template< class SH, class MA, class Rc >
void powerpc_cpu::execute_rlwimi(uint32 opcode)
{
	const uint32 n = SH::get(this, opcode);
	const uint32 m = MA::get(this, opcode);
	const uint32 rs = operand_RS::get(this, opcode);
	const uint32 ra = operand_RA::get(this, opcode);
	uint32 d = op_ppc_rlwimi::apply(rs, n, m, ra);

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RA::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Shift instructions
 *
 *		OP		Operation to perform
 *		RD		Output operand
 *		RA		Source operand
 *		SH		Shift count
 *		SO		Shift operation
 *		CA		Predicate to compute carry bit
 *		Rc		Predicate to record CR0
 **/

template< class OP >
struct invalid_shift {
	static inline uint32 value(uint32) {
		return 0;
	}
};

template<>
struct invalid_shift<op_shra> {
	static inline uint32 value(uint32 r) {
		return 0 - (r >> 31);
	}
};

template< class OP, class RD, class RA, class SH, class SO, class CA, class Rc >
void powerpc_cpu::execute_shift(uint32 opcode)
{
	const uint32 n = SO::apply(SH::get(this, opcode));
	const uint32 r = RA::get(this, opcode);
	uint32 d;

	// Shift operation is valid only if rB[26] = 0
	if (n & 0x20) {
		d = invalid_shift<OP>::value(r);
		if (CA::test(opcode))
			xer().set_ca(d >> 31);
	}
	else {
		d = OP::apply(r, n);
		if (CA::test(opcode)) {
			const uint32 ca = (r & 0x80000000) && (r & ~(0xffffffff << n));
			xer().set_ca(ca);
		}
	}

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Branch conditional instructions
 *
 *		PC		Input program counter (PC, LR, CTR)
 *		BO		BO operand
 *		DP		Displacement operand
 *		AA		Predicate for absolute address
 *		LK		Predicate to record NPC into link register
 **/

template< class PC, class BO, class DP, class AA, class LK >
void powerpc_cpu::execute_branch(uint32 opcode)
{
#ifdef SHEEPSHAVER
    ns_passive_caller::Core &caller_core=ns_passive_caller_core();
    const uint32 caller_site=caller_core.enabled()?pc():0;
    const uint32 caller_lr=caller_core.enabled()?lr():0;
#endif
	const int bo = BO::get(this, opcode);
	bool ctr_ok = true;
	bool cond_ok = true;

	if (BO_CONDITIONAL_BRANCH(bo)) {
		cond_ok = cr().test(BI_field::extract(opcode));
		if (!BO_BRANCH_IF_TRUE(bo))
			cond_ok = !cond_ok;
	}

	if (BO_DECREMENT_CTR(bo)) {
		ctr_ok = (ctr() -= 1) == 0;
		if (!BO_BRANCH_IF_CTR_ZERO(bo))
			ctr_ok = !ctr_ok;
	}

	const uint32 npc = pc() + 4;
	if (ctr_ok && cond_ok)
		pc() = ((AA::test(opcode) ? 0 : PC::get(this, opcode)) + DP::get(this, opcode)) & -4;
	else
		pc() = npc;
	/* The shared interpreter handler covers cached, uncached and JIT bridge
	 * execution. Sample before LK overwrites LR; a taken branch to PC+4 is
	 * still correctly recorded as taken. The probe ignores non-indirect words. */
	if (__builtin_expect((opcode >> 26) == 19 &&
	                     (((opcode >> 1) & 0x3ffu) == 16 ||
	                      ((opcode >> 1) & 0x3ffu) == 528) &&
	                     ns_jit_gap_target_state != 0 && ns_jit_gap_target_armed(), false))
		ns_jit_gap_target_observe(npc - 4, opcode, lr(), ctr(), pc(),
		                          ctr_ok && cond_ok, "interpreter");

	if (LK::test(opcode))
		lr() = npc;
#ifdef SHEEPSHAVER
    if (caller_core.enabled()) {
        NsPassiveCallerContext context={&regs(),this};
        ns_passive_caller::branch(caller_core,ns_passive_caller_read,&context,
            caller_site,opcode,caller_lr,pc(),ctr_ok && cond_ok);
    }
#endif
}

/**
 *	Compare instructions
 *
 *		RB		Second operand (GPR, SIMM, UIMM)
 *		CT		Type of variables to be compared (uint32, int32)
 **/

template< class RB, typename CT >
void powerpc_cpu::execute_compare(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 crfd = crfD_field::extract(opcode);
	record_cr(crfd, (CT)a < (CT)b ? -1 : ((CT)a > (CT)b ? +1 : 0));
	increment_pc(4);
}

/**
 *	Operations on condition register
 *
 *		OP		Operation to perform
 **/

template< class OP >
void powerpc_cpu::execute_cr_op(uint32 opcode)
{
	const uint32 crbA = crbA_field::extract(opcode);
	uint32 a = (cr().get() >> (31 - crbA)) & 1;
	const uint32 crbB = crbB_field::extract(opcode);
	uint32 b = (cr().get() >> (31 - crbB)) & 1;
	const uint32 crbD = crbD_field::extract(opcode);
	uint32 d = OP::apply(a, b) & 1;
	cr().set((cr().get() & ~(1 << (31 - crbD))) | (d << (31 - crbD)));
	increment_pc(4);
}

/**
 *	Divide instructions
 *
 *		SB		Signed division
 *		OE		Predicate to compute overflow
 *		Rc		Predicate to record CR0
 **/

template< bool SB, class OE, class Rc >
void powerpc_cpu::execute_divide(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = operand_RB::get(this, opcode);
	uint32 d;

	// Specialize divide semantic action
	if (OE::test(opcode))
		d = do_execute_divide<SB, true>(a, b);
	else
		d = do_execute_divide<SB, false>(a, b);

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, d);

	increment_pc(4);
}

/**
 *	Multiply instructions
 *
 *		HI		Predicate for multiply high word
 *		SB		Predicate for signed operation
 *		OE		Predicate to compute overflow
 *		Rc		Predicate to record CR0
 **/

template< bool HI, bool SB, class OE, class Rc >
void powerpc_cpu::execute_multiply(uint32 opcode)
{
	const uint32 a = operand_RA::get(this, opcode);
	const uint32 b = operand_RB::get(this, opcode);
	uint64 d = SB ? (int64)(int32)a * (int64)(int32)b : (uint64)a * (uint64)b;

	// Overflow if the product cannot be represented in 32 bits
	if (OE::test(opcode)) {
		xer().set_ov((d & UVAL64(0xffffffff80000000)) != 0 &&
					 (d & UVAL64(0xffffffff80000000)) != UVAL64(0xffffffff80000000));
	}

	// Only keep high word if multiply high instruction
	if (HI)
		d >>= 32;

	// Set CR0 (LT, GT, EQ, SO) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr0((int32)d);

	// Commit result to output operand
	operand_RD::set(this, opcode, (uint32)d);

	increment_pc(4);
}

/**
 *  Record FPSCR
 *
 *		Update FP exception bits
 **/

static inline bool fpscr_has_invalid_cause(uint32 value)
{
	return value & (FPSCR_VXSNAN_field::mask() | FPSCR_VXISI_field::mask() |
					FPSCR_VXIDI_field::mask() | FPSCR_VXZDZ_field::mask() |
					FPSCR_VXIMZ_field::mask() | FPSCR_VXVC_field::mask() |
					FPSCR_VXSOFT_field::mask() | FPSCR_VXSQRT_field::mask() |
					FPSCR_VXCVI_field::mask());
}

void powerpc_cpu::record_fpscr(int exceptions)
{
	// VX and FEX describe software-visible state on every build. Callers
	// gate host arithmetic exception collection separately.
	// Reset non-sticky bits
	fpscr() &= ~(FPSCR_VX_field::mask() | FPSCR_FEX_field::mask());

	// PEM Table 2-4 sets FX on a new sticky cause. Re-raising an
	// already-set cause must preserve a software-cleared FX bit.
	if (exceptions & ~fpscr())
		fpscr() |= FPSCR_FX_field::mask();
	fpscr() |= exceptions;

	// Always update VX
	if (fpscr_has_invalid_cause(fpscr()))
		fpscr() |= FPSCR_VX_field::mask();

	// Always update FEX
	if (((fpscr() & FPSCR_VX_field::mask()) && (fpscr() & FPSCR_VE_field::mask())) ||
		((fpscr() & FPSCR_OX_field::mask()) && (fpscr() & FPSCR_OE_field::mask())) ||
		((fpscr() & FPSCR_UX_field::mask()) && (fpscr() & FPSCR_UE_field::mask())) ||
		((fpscr() & FPSCR_ZX_field::mask()) && (fpscr() & FPSCR_ZE_field::mask())) ||
		((fpscr() & FPSCR_XX_field::mask()) && (fpscr() & FPSCR_XE_field::mask())))
		fpscr() |= FPSCR_FEX_field::mask();
}

#if PPC_ENABLE_FPU_EXCEPTIONS
/* Power ISA enabled overflow/underflow returns an exponent-adjusted result,
 * rather than the host IEEE infinity/zero. The adjustment is 3/4 of the target
 * exponent range: 1536 for double and 192 for single. QEMU 11.0.2 independently
 * implements the same contract with FloatFmt.exp_re_bias:
 * https://github.com/qemu/qemu/blob/v11.0.2/fpu/softfloat-parts.c.inc#L355-L405
 * Re-evaluating the operation with one result-scale factor also gives us the
 * architectural inexact state; the host's original overflow/underflow rounding
 * can otherwise manufacture XX/FI and the wrong FPRF. Keep this XO list beside
 * the arithmetic template so adding a producer cannot silently inherit a bogus
 * host result.
 */
static double ppc_rebiased_fp_result(uint32 opcode, double a, double b, double c,
									 int scale)
{
	// Multiplication/division split the exponent adjustment symmetrically.
	// Scaling just the first operand made 2*MAX differ from MAX*2 because
	// scalbn(2,-1536) underflows before the multiply. Half-adjustments keep
	// both operands representable whenever the adjusted result is representable.
	const int left_scale = scale / 2;
	const int right_scale = scale - left_scale;
	switch ((opcode >> 1) & 0x1f) {
	case 18: return scalbn(a, left_scale) /
				 scalbn(b, -right_scale);                // fdiv[s]
	case 20: return scalbn(a, scale) -
				 scalbn(b, scale);                       // fsub[s]
	case 21: return scalbn(a, scale) +
				 scalbn(b, scale);                       // fadd[s]
	// Scale the numerator first so even a subnormal binary64 input
	// produces a finite adjusted reciprocal without an intermediate overflow.
	case 24: return scalbn(1.0, scale) / a;                 // fres
	case 25: return scalbn(a, left_scale) *
				 scalbn(b, right_scale);                 // fmul[s]
	case 28: return mathlib_fmsub(scalbn(a, left_scale),
				 scalbn(b, right_scale), scalbn(c, scale)); // fmsub[s]
	case 29: return mathlib_fmadd(scalbn(a, left_scale),
				 scalbn(b, right_scale), scalbn(c, scale)); // fmadd[s]
	case 30:
		// Scaling supplies the binary64 intermediate. Keep the same
		// round-before-negate rule as the ordinary double fused forms.
		if ((opcode >> 26) == 63)
			return ppc_negated_fused_double<true>(scalbn(a, left_scale),
				scalbn(b, right_scale), scalbn(c, scale));
		return -mathlib_fmsub(scalbn(a, left_scale),
				scalbn(b, right_scale), scalbn(c, scale)); // fnmsubs
	case 31:
		if ((opcode >> 26) == 63)
			return ppc_negated_fused_double<false>(scalbn(a, left_scale),
				scalbn(b, right_scale), scalbn(c, scale));
		return -mathlib_fmadd(scalbn(a, left_scale),
				scalbn(b, right_scale), scalbn(c, scale)); // fnmadds
	default:
		// Only the audited arithmetic XOs above can raise OX/UX here.
		return nan("");
	}
}

// PEM §3.3.6.2: UE also reports exact tiny results, which do not
// set the host's masked underflow flag. The exact subnormal delivered
// by the host is enough to recover the adjusted value without rounding.
static bool ppc_exact_tiny(double result, double min_normal, int raised)
{
	return !(raised & FE_INEXACT) && result != 0.0 && fabs(result) < min_normal;
}

static bool ppc_round_adjusted_sum_product(unsigned primary, unsigned xo, double a, double b,
					  int scale, unsigned rn, ppc_adjusted_fused::Result &result)
{
	if (xo != 20 && xo != 21 && xo != 25)
		return false;
	if (primary != 59 && primary != 63)
		return false;
	if (primary == 59 && (!ppc_exact_finite_binary32(a) || !ppc_exact_finite_binary32(b)))
		return false;

	// The same exact accumulator handles a*b+0, a*1+b and a*1-b.
	// Adjust the sum or product before rounding to the target width.
	const uint64 one = uint64(1023) << 52;
	const uint64 multiplier = xo == 25 ? any_register(b).j : one;
	const uint64 addend = xo == 25 ? 0 :
		any_register(b).j ^ (xo == 20 ? ppc_adjusted_fused::sign_bit : 0);
	const uint64 operand = any_register(a).j;
	if (primary == 59)
		return ppc_adjusted_fused::round<24>(operand, multiplier, addend, scale, rn, result);
	return ppc_adjusted_fused::round<53>(operand, multiplier, addend, scale, rn, result);
}

static double ppc_rebiased_fused_single(int xo, double a, double c, double b, int scale,
                                        bool &fraction_incremented)
{
#if defined(__clang__)
	// The truncation and final narrowing use different host rounding
	// modes. Keep their rounding and exception effects observable.
#pragma STDC FENV_ACCESS ON
#endif
	const bool subtract = xo == 28 || xo == 30;
	const bool negate = xo == 30 || xo == 31;
	const int mode = fegetround();
	fesetround(FE_TOWARDZERO);
	febarrier();
	const volatile double truncated = fma(a, c, subtract ? -b : b);
	febarrier();
	const bool discarded = fetestexcept(FE_INEXACT);
	fesetround(mode);
	feclearexcept(FE_ALL_EXCEPT);
	febarrier();

	// Binary64 can hold the exponent of every exact binary32 fused result.
	// Jam discarded bits into its low bit so the exact scale and binary32
	// rounding preserve the side of each target midpoint (round to odd).
	double intermediate = truncated;
	if (discarded) {
		uint64 bits;
		memcpy(&bits, &intermediate, sizeof(bits));
		bits |= 1;
		memcpy(&intermediate, &bits, sizeof(intermediate));
	}

	// The ±192 adjustment of an actual single overflow or underflow puts
	// the finite result in the normal binary32 range. This narrowing uses
	// guest RN and supplies the adjusted inexact status.
	const double adjusted = scalbn(intermediate, scale);
	const volatile float rounded = static_cast<float>(adjusted);
	// PEM Tables 3-14/3-16 take FR from the adjusted rounding. A
	// binary32 boundary cannot equal an inexact round-to-odd binary64
	// intermediate, so its magnitude still determines the direction.
	fraction_incremented = fabs(rounded) > fabs(adjusted);
	return negate ? -rounded : rounded;
}

static double ppc_round_rebiased_single(double value)
{
	// Opcode-59 keeps the 192-adjusted exponent in a double-width FPR but rounds
	// the significand to the target single format. A direct float cast also narrows
	// the exponent and recreates the overflow/underflow we just adjusted away.
	int exponent;
	const double fraction = frexp(value, &exponent);
	volatile double significand = rint(scalbn(fraction, 24));
	return scalbn(significand, exponent - 24);
}

template< class FP, class OP, class RA, class RB, class RC >
static bool ppc_fp_fraction_incremented(double a, double b, double c,
                                        double rounded)
{
	PPC_SCALAR_FP_ENV
	// PEM §3.3.5: the rounded fraction grew if its magnitude exceeds
	// the toward-zero result. Keep the replay's host flags and RN private.
	fenv_t saved;
	if (fegetround() == FE_TOWARDZERO || feholdexcept(&saved) != 0)
		return false;
	if (fesetround(FE_TOWARDZERO) != 0) {
		fesetenv(&saved);
		return false;
	}

	febarrier();
	const volatile double trunc_a = a, trunc_b = b, trunc_c = c;
	const volatile FP truncated = op_apply<double, OP, RA, RB, RC>::apply(trunc_a, trunc_b, trunc_c);
	febarrier();
	fesetenv(&saved);
	return fabs(rounded) > fabs(static_cast<double>(truncated));
}

#endif

// PEM §§3.3.1.7 and 3.3.6.1.1 select a NaN in register order A, B, C,
// even though the operation evaluates A*C before adding B. Inspect raw
// bits so host FMA cannot change the payload, sign, or invalid causes.
static bool ppc_fused_special_result(unsigned xo, double a, double b, double c,
                                      uint64 &result, uint32 &causes)
{
	const uint64 infinity = UVAL64(0x7ff0000000000000);
	const uint64 sign = UVAL64(0x8000000000000000);
	const uint64 quiet = UVAL64(0x0008000000000000);
	const uint64 a_bits = any_register(a).j;
	const uint64 b_bits = any_register(b).j;
	const uint64 c_bits = any_register(c).j;
	const uint64 a_abs = a_bits & ~sign;
	const uint64 b_abs = b_bits & ~sign;
	const uint64 c_abs = c_bits & ~sign;
	if (a_abs < infinity && b_abs < infinity && c_abs < infinity)
		return false;

	const bool subtract = (xo & 1) == 0;
	const bool negate = xo >= 30;
	const bool invalid_product =
		(a_abs == infinity && c_abs == 0) || (a_abs == 0 && c_abs == infinity);
	causes = invalid_product ? FPSCR_VXIMZ_field::mask() : 0;
	if ((a_abs > infinity && !(a_bits & quiet)) ||
	    (b_abs > infinity && !(b_bits & quiet)) ||
	    (c_abs > infinity && !(c_bits & quiet)))
		causes |= FPSCR_VXSNAN_field::mask();

	if (a_abs > infinity || b_abs > infinity || c_abs > infinity) {
		const uint64 selected = a_abs > infinity ? a_bits : b_abs > infinity ? b_bits : c_bits;
		result = selected | quiet;
		return true;
	}

	const bool infinite_product = a_abs == infinity || c_abs == infinity;
	const uint64 product_sign = (a_bits ^ c_bits) & sign;
	const uint64 addend_sign = (b_bits & sign) ^ (subtract ? sign : 0);
	if (!invalid_product && infinite_product && b_abs == infinity && product_sign != addend_sign)
		causes |= FPSCR_VXISI_field::mask();
	if (causes)
		result = infinity | quiet;
	else
		result = infinity | ((infinite_product ? product_sign : addend_sign) ^ (negate ? sign : 0));
	return true;
}

// MPC7400 UM §2.2.4 and PEM Table 3-9 deliver signed zero for a
// subnormal result in non-IEEE mode. Test before widening binary32,
// since its subnormals are normal binary64 values.
template< class FP >
static FP ppc_flush_non_ieee_result(FP value)
{
	return fpclassify(value) == FP_SUBNORMAL ? copysign(FP(0), value) : value;
}

/**
 *	Floating-point arithmetics
 *
 *		FP		Floating Point type
 *		OP		Operation to perform
 *		RD		Output register
 *		RA		Input operand
 *		RB		Input operand (optional)
 *		RC		Input operand (optional)
 *		Rc		Predicate to record CR1
 *		FPSCR	Predicate to compute FPSCR bits
 **/

template< class FP, class OP, class RD, class RA, class RB, class RC, class Rc, bool FPSCR >
void powerpc_cpu::execute_fp_arith(uint32 opcode)
{
	PPC_SCALAR_FP_ENV
	const double a = RA::get(this, opcode);
	const double b = RB::get(this, opcode);
	const double c = RC::get(this, opcode);
	bool write_result = true;

	const unsigned primary = opcode >> 26;
	const unsigned xo = (opcode >> 1) & 31;
	if (FPSCR && (primary == 59 || primary == 63) && xo >= 28) {
		uint64 result;
		uint32 causes;
		if (ppc_fused_special_result(xo, a, c, b, result, causes)) {
			bool write_result = true;
#if PPC_ENABLE_FPU_EXCEPTIONS
			fpscr() &= ~(FPSCR_FR_field::mask() | FPSCR_FI_field::mask());
			// FX records a newly sticky cause. VE suppresses the destination
			// and FPRF writes even when the same cause was already sticky.
			record_fpscr(causes & ~fpscr());
			write_result = !causes || !FPSCR_VE_field::test(fpscr());
#endif
			if (write_result) {
				const double value = any_register(result).d;
				fp_classify(value);
				RD::set(this, opcode, value);
			}
			if (Rc::test(opcode))
				record_cr1();
			increment_pc(4);
			return;
		}
	}

#if PPC_ENABLE_FPU_EXCEPTIONS
	const unsigned basic_xo = (opcode >> 1) & 31;
	const unsigned basic_primary = opcode >> 26;
	const bool basic_arithmetic = (basic_primary == 59 || basic_primary == 63) &&
		(basic_xo == 18 || basic_xo == 20 || basic_xo == 21 || basic_xo == 25);
	int exceptions;
	if (FPSCR) {
		// FR/FI describe this result, unlike the sticky XX cause. Clear the prior
		// result before sampling host exceptions; the #889 QEMU 750 oracle otherwise
		// exposes stale FI after a later exact operation.
		fpscr() &= ~(FPSCR_FR_field::mask() | FPSCR_FI_field::mask());
		exceptions = op_apply<uint32, fp_exception_condition<OP>, RA, RB, RC>::apply(a, b, c);
		if (basic_arithmetic &&
		    ((fpscr_has_invalid_cause(exceptions) && FPSCR_VE_field::test(fpscr())) ||
		     (FPSCR_ZX_field::test(exceptions) && FPSCR_ZE_field::test(fpscr())))) {
			// PEM §3.3.6.1 preserves frD and FPRF for current enabled
			// invalid or zero divide. Update status before recording CR1.
			record_fpscr(exceptions);
			if (Rc::test(opcode))
				record_cr1();
			increment_pc(4);
			return;
		}
		feclearexcept(FE_ALL_EXCEPT);
		febarrier();
	}
#endif

#if PPC_ENABLE_FPU_EXCEPTIONS
	// Materialize the target-width result before fetestexcept. With fenv access
	// implicit in this legacy build, an optimizer may otherwise defer the pure
	// arithmetic past the status read and make every exception vector look clean.
	volatile FP evaluated = op_apply<double, OP, RA, RB, RC>::apply(a, b, c);
	double d = evaluated;
#else
	double d = (FP)op_apply<double, OP, RA, RB, RC>::apply(a, b, c);
#endif

	if (FPSCR) {
		// PEM §3.3.4 classifies opcode-59 arithmetic at its binary32 result
		// width. Classifying the widened FPR mislabels finite subnormals as
		// normal. Infer precision from the opcode because fnmadds and fnmsubs
		// round in their helpers and instantiate FP as double. fres (XO 24)
		// also returns a single-precision result.
		bool classify_single = (opcode >> 26) == 59;
		bool range_adjusted = false;

		// Update FPSCR exception bits
#if PPC_ENABLE_FPU_EXCEPTIONS
		febarrier();
		int raised = fetestexcept(FE_ALL_EXCEPT);
		const int estimate_xo = (opcode >> 1) & 0x1f;
		const bool reciprocal_estimate = (opcode >> 26) == 59 && estimate_xo == 24;
		const bool estimate = reciprocal_estimate ||
			((opcode >> 26) == 63 && estimate_xo == 26);
		// PEM section 3.3.6.2 applies enabled underflow to a tiny result,
		// including exact subnormals that do not raise host FE_UNDERFLOW.
		if (reciprocal_estimate && FPSCR_UE_field::test(fpscr()) &&
			isfinite(a) && fabs(a) > 0x1p126)
			raised |= FE_UNDERFLOW;
		const bool overflow_enabled =
			(raised & FE_OVERFLOW) && FPSCR_OE_field::test(fpscr());
		const bool exact_tiny_enabled = FPSCR_UE_field::test(fpscr()) &&
			!((opcode >> 26) == 59 && ((opcode >> 1) & 0x1f) == 24) &&
			ppc_exact_tiny(d, classify_single ? 0x1p-126 : 0x1p-1022, raised);
		if (exact_tiny_enabled)
			raised |= FE_UNDERFLOW;
		const bool underflow_enabled =
			(raised & FE_UNDERFLOW) && FPSCR_UE_field::test(fpscr());
		if (overflow_enabled || underflow_enabled) {
			// The adjusted result has the target significand precision but
			// lives in the double exponent range.
			classify_single = false;
			range_adjusted = true;
			const int exponent_adjustment =
				((opcode >> 26) == 59) ? 192 : 1536;
			const int scale = overflow_enabled ? -exponent_adjustment
											   : exponent_adjustment;
			feclearexcept(FE_ALL_EXCEPT);
			febarrier();
			// Opcode-59 rounds its ordinary result to single, but an enabled
			// exception's exponent-adjusted result remains a 64-bit FPR value.
			// Casting the 192-adjusted value back to float can recreate infinity
			// or zero and discard the very result this path exists to preserve.
			const unsigned primary = opcode >> 26;
			const unsigned xo = (opcode >> 1) & 31;
			ppc_adjusted_division::Result quotient;
			ppc_adjusted_fused::Result exact;
			bool inexact;
			// A tiny binary64 addend can disappear if it is scaled
			// separately. Adjust the fused intermediate instead.
			if (exact_tiny_enabled) {
				d = scalbn(d, exponent_adjustment);
				inexact = false;
			} else if (primary == 59 && xo >= 28 && ppc_exact_finite_binary32(a) &&
				   ppc_exact_finite_binary32(b) && ppc_exact_finite_binary32(c)) {
				bool fraction_incremented;
				const volatile double adjusted = ppc_rebiased_fused_single(xo, a, b, c, scale, fraction_incremented);
				if (fraction_incremented)
					fpscr() |= FPSCR_FR_field::mask();
				d = adjusted;
				febarrier();
				inexact = fetestexcept(FE_INEXACT);
			} else if (ppc_round_adjusted_sum_product(primary, xo, a, b, scale,
						FPSCR_RN_field::extract(fpscr()), exact) ||
				   (primary == 63 && xo >= 28 &&
				    ppc_adjusted_fused::round(any_register(a).j, any_register(b).j,
					any_register(c).j ^ ((xo & 1) ? 0 : ppc_adjusted_fused::sign_bit),
					scale, FPSCR_RN_field::extract(fpscr()), exact))) {
				// Negative forms negate only after the adjusted rounding.
				const uint64 sign = xo >= 30 ? ppc_adjusted_fused::sign_bit : 0;
				d = any_register(uint64(exact.bits ^ sign)).d;
				inexact = exact.inexact;
				if (exact.incremented)
					fpscr() |= FPSCR_FR_field::mask();
			} else if ((primary == 59 || primary == 63) && xo == 18 &&
			    ppc_adjusted_division::round(any_register(a).j, any_register(b).j,
				primary == 59 ? 24 : 53, scale, FPSCR_RN_field::extract(fpscr()),
				quotient)) {
				d = any_register(uint64(quotient.bits)).d;
				inexact = quotient.inexact;
				if (quotient.incremented)
					fpscr() |= FPSCR_FR_field::mask();
			} else {
				double adjusted = ppc_rebiased_fp_result(opcode, a, b, c, scale);
				if (primary == 59)
					adjusted = ppc_round_rebiased_single(adjusted);
				const volatile double materialized_adjusted = adjusted;
				d = materialized_adjusted;
				febarrier();
				inexact = fetestexcept(FE_INEXACT);
			}
			// Keep the original OX/UX cause. XX/FI describe the
			// adjusted result's rounding.
			raised = (raised & ~FE_INEXACT) | (inexact ? FE_INEXACT : 0);
		}
		if (raised & FE_INEXACT) {
			exceptions |= FPSCR_XX_field::mask();
			fpscr() |= FPSCR_FI_field::mask();
			const unsigned primary = opcode >> 26;
			const unsigned xo = (opcode >> 1) & 31;
			const bool arithmetic = (primary == 59 || primary == 63) &&
				(xo == 18 || xo == 20 || xo == 21 || xo == 25 || xo >= 28);
			// Table 3-16 also defines FR for a disabled underflow. Compare
			// the value rounded at the guest's precision to its toward-zero
			// replay, even when the result is a subnormal or signed zero.
			const bool ordinary_result = (raised & FE_UNDERFLOW) ? !underflow_enabled :
				(classify_single ? fpclassify(static_cast<float>(d)) : fpclassify(d)) == FP_NORMAL;
			if (arithmetic && !(raised & FE_OVERFLOW) && ordinary_result &&
			    ppc_fp_fraction_incremented<FP, OP, RA, RB, RC>(a, b, c, d))
				fpscr() |= FPSCR_FR_field::mask();
		}
		// Estimate ZX describes the original guest operand. A narrowing
		// conversion inside an estimate can underflow a nonzero value.
		if (estimate ? a == 0.0 : (raised & FE_DIVBYZERO) != 0)
			exceptions |= FPSCR_ZX_field::mask();
		if (raised & FE_UNDERFLOW)
			exceptions |= FPSCR_UX_field::mask();
		if (raised & FE_OVERFLOW)
			exceptions |= FPSCR_OX_field::mask();
		record_fpscr(estimate ? exceptions & ~fpscr() : exceptions);

		// The estimate instructions leave frD and FPRF unchanged for
		// enabled invalid or zero divide. The cause and CR1 still update.
		if (estimate) {
			const uint32 invalid = FPSCR_VXSNAN_field::mask() | FPSCR_VXSQRT_field::mask();
			write_result = !((exceptions & invalid && FPSCR_VE_field::test(fpscr())) ||
				(exceptions & FPSCR_ZX_field::mask() && FPSCR_ZE_field::test(fpscr())));
		}
#endif

		// PEM §3.3.1.7 selects frA before the other source. The host can
		// prefer an SNaN in the second source. Keep the measured causes
		// and replace only the returned NaN's sign and payload.
		const unsigned primary = opcode >> 26;
		const unsigned xo = (opcode >> 1) & 31;
		if ((primary == 59 || primary == 63) &&
		    (xo == 18 || xo == 20 || xo == 21 || xo == 25) && isnan(d)) {
			const uint64 magnitude = UVAL64(0x7fffffffffffffff);
			const uint64 infinity = UVAL64(0x7ff0000000000000);
			const uint64 quiet = UVAL64(0x0008000000000000);
			const uint64 first = any_register(a).j;
			const uint64 second = any_register(b).j;
			const uint64 selected = (first & magnitude) > infinity ? first : second;
			if ((selected & magnitude) > infinity)
				d = any_register(uint64(selected | quiet)).d;
		}

		// The 7400 NI rule flushes only ordinary subnormal results. Keep
		// the selected NaN's full FPR payload, even for single arithmetic.
		if (write_result && FPSCR_NI_field::test(fpscr()) && !range_adjusted &&
		    (primary == 59 || primary == 63) &&
		    (xo == 18 || xo == 20 || xo == 21 || xo == 25 || xo >= 28)) {
			if (!classify_single)
				d = ppc_flush_non_ieee_result(d);
			else if (!isnan(d)) {
				const float single = static_cast<float>(d);
				if (fpclassify(single) == FP_SUBNORMAL)
					d = copysign(0.0, d);
			}
		}

		// FPRF comes from the value committed to frD, including an adjusted result.
		// A suppressed result preserves the preceding FPRF.
		if (write_result) {
			if (classify_single)
				fp_classify(static_cast<float>(d));
			else
				fp_classify(d);
		}
	}
	
	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	// Commit result to output operand
	if (write_result)
		RD::set(this, opcode, d);
	increment_pc(4);
}

/**
 *	Load/store instructions
 *
 *		OP		Operation to perform on loaded value
 *		RA		Base operand
 *		RB		Displacement (GPR(RB), EXTS(d))
 *		LD		Load operation?
 *		SZ		Size of load/store operation
 *		UP		Update RA with EA
 *		RX		Reverse operand
 **/

template< int SZ, bool RX >
struct memory_helper;

/* #1621 S1a (NS_M18_BLUE_VIEW=low, default OFF): the static low-memory alias.
 * Contract and limits: s1_lowmem_view.h and the "#1621 S1a" block below.  The
 * flag is written once, before any guest code runs (main_unix.cpp
 * ns_m18_build_natmem_emu), and never cleared, so every reader sees one value
 * for the whole run. */
#include "s1_lowmem_view.h"
extern "C" { volatile uint32_t ns_s1_low_armed = 0; }
/* Receipts-only mode (NS_M18_BLUE_VIEW=off): the control arm's witnesses (the
 * resume-redirect and 0x284c counters) without the alias. */
extern "C" { volatile uint32_t ns_s1_receipts = 0; }
/* Requested and admitted by the interlock at build; activation pending. */
extern "C" { volatile uint32_t ns_s1_requested = 0; }
/* Set at activation, consumed at the dispatcher (ppc-cpu.cpp): full JIT flush
 * and decode-cache invalidation, so no block translated before the S1 rule
 * (without the base swap, or IR=0 low code) survives. */
extern "C" { volatile uint32_t ns_s1_cache_flush_pending = 0; }
static uint64_t s_s1_interp_route[2];   /* [0] DR=0 physical, [1] DR=1 alias */

/* #1621 S3 PR1 (NS_M18_XLATE=1, default OFF): the interpreter lane of the live software
 * TLB.  Contract: guest_xlate.h; the arming interlock, the low-memory coupling and the
 * receipts are in the "#1621 S3 PR1" block after the S1a report below.  Declared here
 * because ppc_data_shadow_address (next) is the seam that serves a granted access. */
#include "guest_xlate.h"
#include "vm_guest_buffer.h"
static uint8 *ns_xlate_served(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 width);

/* The interpreted arena SUBPAGE path resolves bytes before touching storage.
 * Count only completed accessor transactions below, not preflight planning:
 * string/multiple instructions can plan the same span twice. The address and
 * planner anchors are phase-local liveness controls, not a count of completed
 * guest accesses (MMIO and other earlier exits are outside this observer). */
static int s_shadow_access_interp_census = -1;
static uint64_t s_shadow_access_interp_address[2]; /* pre/post shadow_address calls */
static uint64_t s_shadow_access_interp_plan_consults;
static uint64_t s_shadow_access_interp_subpage_transactions;
static uint64_t s_shadow_access_interp_subpage_bytes[3]; /* BODY/TAIL/EMU */
/* #1164: split the planner's outcomes without changing its route. The result
 * split includes preflight duplicates. Sparse CPU-clock brackets are only a
 * sensitivity bound: the clock pair can exceed one planner call, so these raw
 * durations cannot rank planner cost or explain guest speed. */
static int s_shadow_plan_cost = -1;
static uint64_t s_shadow_plan_calls;
static uint64_t s_shadow_plan_results[3];
static uint64_t s_shadow_plan_samples[3];
static uint64_t s_shadow_plan_sample_ns[3];
static uint64_t s_shadow_plan_clock_failures;
static void ns_shadow_plan_cost_summary(void)
{
	fprintf(stderr, "[SHADOW-PLAN-COST] mode=%s status=%s calls=%llu rejected=%llu "
	        "ready=%llu invalid=%llu sample_stride=1024 "
	        "rejected_samples=%llu rejected_bracket_ns=%llu "
	        "ready_samples=%llu ready_bracket_ns=%llu "
	        "invalid_samples=%llu invalid_bracket_ns=%llu clock_failures=%llu "
	        "scope=planner-call-only clock=thread-cpu bracket-includes-clock-overhead "
	        "cost-rank=UNMEASURED\n",
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ? "SUBPAGE" :
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_HOST_ALIAS ? "HOST_ALIAS" : "UNKNOWN",
	        s_shadow_plan_calls ? "LIVE" : "NON-MEASUREMENT",
	        (unsigned long long)s_shadow_plan_calls,
	        (unsigned long long)s_shadow_plan_results[NS_VM_ARENA_SHADOW_NOT_APPLICABLE],
	        (unsigned long long)s_shadow_plan_results[NS_VM_ARENA_SHADOW_READY],
	        (unsigned long long)s_shadow_plan_results[NS_VM_ARENA_SHADOW_INVALID],
	        (unsigned long long)s_shadow_plan_samples[NS_VM_ARENA_SHADOW_NOT_APPLICABLE],
	        (unsigned long long)s_shadow_plan_sample_ns[NS_VM_ARENA_SHADOW_NOT_APPLICABLE],
	        (unsigned long long)s_shadow_plan_samples[NS_VM_ARENA_SHADOW_READY],
	        (unsigned long long)s_shadow_plan_sample_ns[NS_VM_ARENA_SHADOW_READY],
	        (unsigned long long)s_shadow_plan_samples[NS_VM_ARENA_SHADOW_INVALID],
	        (unsigned long long)s_shadow_plan_sample_ns[NS_VM_ARENA_SHADOW_INVALID],
	        (unsigned long long)s_shadow_plan_clock_failures);
}

static inline bool ns_shadow_plan_cost_enabled()
{
	if (__builtin_expect(s_shadow_plan_cost < 0, false)) {
		const char *v = getenv("NS_M18_SHADOW_PLAN_COST");
		s_shadow_plan_cost = v && strcmp(v, "1") == 0 ? 1 : 0;
		if (s_shadow_plan_cost) atexit(ns_shadow_plan_cost_summary);
	}
	return s_shadow_plan_cost == 1;
}

static inline uint64_t ns_shadow_plan_thread_ns()
{
	struct timespec ts;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static void ns_shadow_access_interp_summary(void)
{
	const uint64_t pre = s_shadow_access_interp_address[0];
	const uint64_t post_anchor = s_shadow_access_interp_address[1] +
	                             s_shadow_access_interp_plan_consults;
	fprintf(stderr, "[SHADOW-ACCESS] lane=interp phase=pre status=%s "
	        "address_calls=%llu\n", pre ? "LIVE" : "NON-MEASUREMENT",
	        (unsigned long long)pre);
	fprintf(stderr, "[SHADOW-ACCESS] lane=interp phase=post mode=%s status=%s "
	        "address_calls=%llu planner_consults=%llu "
	        "subpage_status=%s subpage_transactions=%llu body_bytes=%llu tail_bytes=%llu "
	        "emu_bytes=%llu scope=successful-accessor-transactions\n",
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ? "SUBPAGE" :
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_HOST_ALIAS ? "HOST_ALIAS" :
	        "UNKNOWN", post_anchor ? "LIVE" : "NON-MEASUREMENT",
	        (unsigned long long)s_shadow_access_interp_address[1],
	        (unsigned long long)s_shadow_access_interp_plan_consults,
	        ns_m18_vm_shadow_geometry.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE ?
	        (s_shadow_access_interp_plan_consults ? "LIVE" : "NON-MEASUREMENT") :
	        "NOT-APPLICABLE",
	        (unsigned long long)s_shadow_access_interp_subpage_transactions,
	        (unsigned long long)s_shadow_access_interp_subpage_bytes[0],
	        (unsigned long long)s_shadow_access_interp_subpage_bytes[1],
	        (unsigned long long)s_shadow_access_interp_subpage_bytes[2]);
}

static inline bool ns_shadow_access_interp_enabled()
{
	if (__builtin_expect(s_shadow_access_interp_census < 0, false)) {
		const char *v = getenv("NS_M18_SHADOW_ACCESS_CENSUS");
		s_shadow_access_interp_census = v && strcmp(v, "1") == 0 ? 1 : 0;
		if (s_shadow_access_interp_census) atexit(ns_shadow_access_interp_summary);
	}
	return s_shadow_access_interp_census == 1;
}

static inline void ns_shadow_access_interp_served(const NsVmArenaShadowByteRoute *route,
	                                                uint32 width)
{
	if (!ns_shadow_access_interp_enabled()) return;
	++s_shadow_access_interp_subpage_transactions;
	for (uint32 i = 0; i < width; ++i)
		++s_shadow_access_interp_subpage_bytes[route[i].owner];
}

#ifdef SHEEPSHAVER
/* #2927 WP2 forge-vs-live (NS_CONTRACT_TRIPWIRE=1 only; the caller tests the flag).
 * WHY (technical): census C4/C5 -- an operand in the forge realm [0x68ff0000,0x69000000)
 * is served from a host view picked by the instruction PC and EA (routes below), and the
 * arena 68k emulator reads the forge KDP/EDP where the NanoKernel keeps live ones.  If
 * the two views always hold the same bytes when read, the dual view is vacuous and can
 * go.  So compare the bytes the route below will serve with the other view at the same
 * offset: inside the widened IRP alias granule the other host view (NATMEM vs
 * NATMEM_EMU); in the forge KDP/EDP pages the live KDP/EDP (SDR1-derived) at the same
 * offset.  WHY (plain): check whether the copy the 68k side reads ever disagrees with the
 * original.  Read-only: both pointers are host memory the route or the NK already
 * maps (the served one is the access's own bytes; the live KDP/EDP is RAM), nothing is
 * written and the route below is unchanged.  NOT covered: other forge records (no live
 * twin named), accesses before the NK sets SDR1, and native JIT accesses (no C call). */
static __attribute__((noinline)) void ns_ct_forge_access(uint32 pc, uint32 ea, uint32 width)
{
	if (!ns_m18_natmem_emu_base || !MachineProfileIsNewWorld() || width == 0 || width > 32 ||
	    !NsVmForgeDataContains(ea, width))
		return;
	const NsVmAliasCollateral c = ns_m18_irp_collateral;
	/* Mirrors the route order below: arena PC -> NATMEM_EMU; non-arena operand in the
	 * collateral -> NATMEM; any other forge operand -> NATMEM_EMU. */
	const bool served_emu = NsVmArenaInstructionPc(pc) || c.hi == 0 ||
	                        !NsVmAliasCollateralContains(c, ea, width);
	uint8 *natmem = (uint8 *)(VMBaseDiff + (uintptr)ea);
	uint8 *emu = (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	uint8 *served = served_emu ? emu : natmem, *other;
	int id;
	if (c.hi != 0 && ea >= c.lo && (uint64)ea + width <= (uint64)c.hi) {
		other = served_emu ? natmem : emu;
		id = NS_CT_FORGE_ACCESS_IRP_GRANULE;
	} else {
		const uint32 off = ea - (uint32)KernelDataAddr;   /* forge KDP page, EDP = +0x1000 */
		const uint32 live_kdp = ns_nk_live_kdp_base(pml_live_get_sdr1());
		if (off >= 0x2000u || off + width > 0x2000u ||
		    !live_kdp || live_kdp == (uint32)KernelDataAddr)
			return;
		other = (uint8 *)(VMBaseDiff + (uintptr)(live_kdp + off));
		id = off < 0x1000u ? NS_CT_FORGE_ACCESS_KDP : NS_CT_FORGE_ACCESS_EDP;
	}
	uint32 a = 0, b = 0;   /* first <=4 bytes, big-endian */
	for (uint32 i = 0; i < width && i < 4; ++i) { a = a << 8 | served[i]; b = b << 8 | other[i]; }
	/* A relocated code pointer: one side names an EmulatorCode address in the arena, the
	 * other the SAME byte of the ROM image it was copied from, by the exact relocation the
	 * ROM plan uses (rom_patches.h kEmulatorCode*).  Still a difference -- the bytes differ --
	 * but one a relocation-aware unification could map.  Any other arena/ROM pair is a real
	 * difference and is NOT counted here. */
	/* The kEmulatorCode* relation is the v02.28 cutover's; other NewWorld ROMs can place
	 * EmulatorCode elsewhere (rom_patches.cpp patch_nanokernel_boot), so only classify
	 * there.  Elsewhere every difference counts as real and the report says reloc=unchecked. */
	static const bool reloc_checkable = TrampolineLoaderActiveRomIsExactV0228();
	if (!reloc_checkable)
		ns_ct_state().reloc_unchecked = 1;
	const uint32 rom_img = (uint32)ROMBase + kEmulatorCodeRomOffset;
	const bool reloc = reloc_checkable && width == 4 &&
		((a - kEmulatorCodeArenaBase < kEmulatorCodeSize &&
		  b == a - kEmulatorCodeArenaBase + rom_img) ||
		 (b - kEmulatorCodeArenaBase < kEmulatorCodeSize &&
		  a == b - kEmulatorCodeArenaBase + rom_img));
	ns_ct_cmp(id, pc, ea, memcmp(served, other, width) == 0, a, b, reloc);
}
#endif

/* PPC instructions name an architectural EA. Once Mac OS publishes its VM
 * shadow, DR-on accesses in the complete logical/physical union must retain
 * that original EA on NATMEM_EMU. Sending those accesses through the older
 * flat accessor can split one guest mapping across two host views. This is
 * deliberately instruction-local: host and diagnostic vm_* users retain their
 * existing semantics. */
static inline uint8 *ppc_data_shadow_address(uint32 instruction_pc, uint32 msr,
	                                          uint32 ea, uint32 width)
{
	if (ns_shadow_access_interp_enabled())
		++s_shadow_access_interp_address[ns_m18_vm_shadow_active_flag != 0];
#ifdef SHEEPSHAVER
	if (ns_ct_on())	/* #2927 WP2: count-only compare, route below unchanged */
		ns_ct_forge_access(instruction_pc, ea, width);
#endif
	/* #1621 S3 PR1 (NS_M18_XLATE=1, default off).  An MSR[DR]=1 access that
	 * ppc_data_needs_canonical_dr1 granted (returned false after a TLB hit or fill) is
	 * served at the frame the guest's live map named, NATMEM + PA.  WHY first: every
	 * route below picks a host base from the EA alone, which is the flat serving this
	 * stage removes; under XLATE none of them may see a translated access (the EDP and
	 * #1882 routes are interlocked off, the arena/forge/low-memory routes would hand
	 * out EA-based bytes).  NULL comes back only for an aperture EA (§2.4), which keeps
	 * every route below exactly as today; a granted access with no TLB entry is a
	 * broken invariant and fail-stops inside, never silently flat.  Unarmed: one load
	 * of a zero word. */
#ifdef SHEEPSHAVER
	if (__builtin_expect(ns_xlate_armed != 0, 0) && (msr & 0x10u) != 0) {
		uint8 *granted = ns_xlate_served(instruction_pc, msr, ea, width);
		if (granted)
			return granted;
	}
#endif
	/* #1620 T1a W-A (NS_M18_EDP_REDIRECT, default off; one load + not-taken branch when off
	 * or before activation). An interpreted operand wholly inside the forge EmulatorData
	 * page goes to the live EDP page, for EVERY PC: arena emulator PCs (68fff+0x400, +0x48,
	 * +0x1cc...), NK/ROM helpers (the NS_SOURCE_FORGE route below) alike, because on the
	 * QEMU oracle both name the same physical page. It must run BEFORE the arena and forge
	 * routes below, which would otherwise hand out NATMEM_EMU + 0x68fff000 (the forge bytes).
	 * Target: the NATMEM view of the physical live page, the bytes the NK reads and writes;
	 * reported to the source-route hooks with the LIVE ea. NOT redirected: an operand
	 * straddling the page end (counted), one starting below the page, and 68ffc/68ffd.
	 * Cost when ON and active: one subtract+compare per interpreted data access. */
	{
		const int edp_off = ns_edp_redirect_offset(ea, width);
		if (__builtin_expect(edp_off != -1, 0)) {
			if (edp_off >= 0) {
				ns_edp_redirect_count[NS_EDP_REDIRECT_W_A]
					[ns_m18_vm_shadow_active_flag != 0]++;
				const uint32 live_ea = ns_edp_redirect_live_edp + (uint32)edp_off;
				return (uint8 *)(VMBaseDiff + (uintptr)live_ea);
			}
			ns_edp_redirect_straddle[NS_EDP_REDIRECT_W_A]++;
		}
	}
	if (__builtin_expect(ns_kdp_inforec_alias_live_kdp != 0, 0)) {
		uint32_t live_pa = 0;
		if (ns_kdp_inforec_alias_map(ns_kdp_inforec_alias_live_kdp, ea, width, &live_pa)) {
			return (uint8 *)(VMBaseDiff + (uintptr)live_pa);
		}
	}
	if (__builtin_expect(ns_irp_redirect_live_irp != 0, 0)) {
		uint32_t live_pa = 0;
		if (ns_irp_redirect_map(ns_irp_redirect_live_irp, ea, width, &live_pa)) {
			ns_irp_redirect_note_interp_hit(instruction_pc, ea, live_pa, width);
			return (uint8 *)(VMBaseDiff + (uintptr)live_pa);
		}
		if (ns_irp_redirect_crosses_edge(ea, width))
			ns_irp_redirect_stats.interp_straddle++;
	}
	/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off).  Every interpreted data
	 * access below LOW_END goes to the S1 alias when MSR[DR]=1 and to physical
	 * NATMEM when DR=0 -- the rule every other lane applies (s1::data_view).
	 * WHY before the arena/forge/low-memory routes: those pick NATMEM_EMU by PC
	 * or by [0,0x3000) regardless of DR, and under S1 NATMEM_EMU's low range IS
	 * the alias, so a DR=0 access routed there would land 16 KiB off its
	 * physical byte (the PPC vector page is real-mode, #1277).  An access that
	 * straddles LOW_END continues into the alias view's flat mirror, as the
	 * other lanes do.  Unarmed: one load of a zero flag. */
#ifdef SHEEPSHAVER
	if (__builtin_expect(ns_s1_low_armed != 0, 0) && ea < s1::LOW_END) {
		if (msr & s1::MSR_DR) {
			++s_s1_interp_route[1];
			return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
		}
		++s_s1_interp_route[0];
		return (uint8 *)(VMBaseDiff + (uintptr)ea);
	}
#endif
	/* The 68k DR arena is emulator-owned code whose operands already name the
	 * NATMEM_EMU view. The A64 JIT's emit_load_mem_base has always selected that
	 * base for PCs in this exact interval; inline interpretation must preserve
	 * the same realm before consulting guest DR or the published VM shadow. */
	/* NATMEM_EMU is built only for the NewWorld 68k split realm. Admitting a
	 * classic profile here makes interpreter fallbacks read a different world
	 * from the JIT's NATMEM path, corrupting MixedMode transition targets. */
	const bool emu_realm_active =
		ns_m18_natmem_emu_base != 0 && MachineProfileIsNewWorld();
	if (__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0)) {
		const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
		if (NsVmArenaInstructionPc(instruction_pc) &&
		    NsVmShadowSubpageTailContains(g, msr, ea, width))
			return (uint8 *)(uintptr_t)(g.tail_host_base +
			       (uint64_t)(ea - (g.ea + g.size)));
	}
	if (emu_realm_active && NsVmArenaInstructionPc(instruction_pc))
		return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	/* #2041: IRP-alias collateral.  On a 16 KiB host the IRP alias could only be
	 * installed as a whole granule, so NATMEM_EMU 0x68ff5000..0x68ff7fff (measured
	 * layout) now shows live NK pages while NATMEM still holds the forge cells that
	 * host C++ and the legacy JIT read and write (table[0]'s cold/warm word 0x68ff6080,
	 * the Mixed Mode pool 0x68ff5800).  A non-arena operand wholly inside that
	 * collateral takes the NATMEM view here, the same bytes as those lanes and the same
	 * verdict VmDataRealmClassify gives the ijit, instead of the forge route below.
	 * Arena PCs returned above and keep the 68k context's view.  Inactive unless the
	 * alias was widened (ns_m18_irp_collateral all zero): one load + compare. */
	if (emu_realm_active &&
	    __builtin_expect(ns_m18_irp_collateral.hi != 0, 0) &&
	    NsVmAliasCollateralContains(ns_m18_irp_collateral, ea, width)) {
		++ns_m18_irp_collateral_routes[0];
		return (uint8 *)(VMBaseDiff + (uintptr)ea);
	}
	/* ROM helpers also consume forge KDP/EDP/Hnfo records through the established
	 * [68ff0000,69000000) pointer realm. This data aperture is separate from the
	 * executable arena; do not infer a wider realm from mapped top-up storage and
	 * do not admit a boundary-straddling operand. */
	if (emu_realm_active && NsVmForgeDataContains(ea, width)) {
		/* Task-0 diagnostic for #1198 (shares NS_M18_LOWMEM_BYPASS_TRACE): same
		 * mismatch check as the low-mem branch below, for the forge KDP/EDP/Hnfo
		 * pointer realm [0x68ff0000,0x69000000) instead. */
		static int s_trace = -1;
		if (s_trace < 0) s_trace = getenv("NS_M18_LOWMEM_BYPASS_TRACE") ? 1 : 0;
		if (s_trace) {
			const uint32 consulted_pa = pml_live_consult_ea(ea);
			if (consulted_pa != ea)
				fprintf(stderr, "[FORGE-BYPASS-MISMATCH] pc=%08x ea=%08x width=%u "
				        "consulted_pa=%08x\n", instruction_pc, ea, width, consulted_pa);
		}
		return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	}
	/* ROM helpers can access 68k low-memory globals while executing outside the
	 * arena. The private EMU overlay owns exactly [0,3000); keep page-zero PPC
	 * state separate and reject any operand that straddles the regime boundary. */
	if (emu_realm_active && NsVmEmuLowmemContains(ea, width)) {
		/* Task-0 diagnostic for #1198 (NS_M18_LOWMEM_BYPASS_TRACE, default-off):
		 * this bypass assumes coherent identity backing for [0,0x3000) and skips
		 * pml_live_consult_ea() entirely. Log whenever the guest's live paged-MMU
		 * translation for this EA would actually have disagreed, so a genuine
		 * split-brain view (EMU overlay vs. real PA) can be told apart from the
		 * intended, harmless coherent-identity case. */
		static int s_trace = -1;
		if (s_trace < 0) s_trace = getenv("NS_M18_LOWMEM_BYPASS_TRACE") ? 1 : 0;
		if (s_trace) {
			const uint32 consulted_pa = pml_live_consult_ea(ea);
			if (consulted_pa != ea)
				fprintf(stderr, "[LOWMEM-BYPASS-MISMATCH] pc=%08x ea=%08x width=%u "
				        "consulted_pa=%08x\n", instruction_pc, ea, width, consulted_pa);
		}
		return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	}
	/* Publication writes the geometry before setting this boot-lifetime flag and
	 * never tears an active mapping down. The direct snapshot avoids a function
	 * call on every interpreted data access while retaining an almost-free off
	 * path. Both are owned by the emulation thread. */
	if (__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0)) {
		const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
		/* Subpage body/boundary operands must have been consumed by the
		 * canonical route above; never fall through to a coarse EMU alias. */
		if (g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE &&
		    NsVmShadowUseEmu(g, msr, ea, width))
			return NULL;
		if (NsVmShadowUseEmu(g, msr, ea, width))
			return (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	}
	return NULL;
}

static inline NsVmArenaShadowPlanStatus ppc_data_arena_shadow_pointers(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width, uint8 **pointers,
	NsVmArenaShadowByteRoute *resolved_route = NULL)
{
	if (__builtin_expect(ns_m18_vm_shadow_active_flag == 0, 1))
		return NS_VM_ARENA_SHADOW_NOT_APPLICABLE;
	const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
	/* Decline every non-subpage publication here rather than inside the planner.
	 * A HOST_ALIAS shadow is served by the plain NATMEM_EMU base that
	 * ppc_data_shadow_address already returns, which is the same realm the JIT
	 * keeps compiling for these PCs. */
	if (!NsVmArenaShadowPlanApplies(g, ns_m18_vm_shadow_active_flag,
	                                 instruction_pc))
		return NS_VM_ARENA_SHADOW_NOT_APPLICABLE;
	if (ns_shadow_access_interp_enabled())
		++s_shadow_access_interp_plan_consults;
	NsVmArenaShadowByteRoute route[128];
	const bool cost_enabled = ns_shadow_plan_cost_enabled();
	const bool sample = cost_enabled && ((++s_shadow_plan_calls & 1023u) == 0);
	const uint64_t start_ns = sample ? ns_shadow_plan_thread_ns() : 0;
	const NsVmArenaShadowPlanStatus status =
		NsVmArenaShadowPlanBytes(g, msr, ea, width, route);
	if (cost_enabled) {
		++s_shadow_plan_results[status];
		if (sample) {
			const uint64_t end_ns = ns_shadow_plan_thread_ns();
			if (start_ns && end_ns >= start_ns) {
				++s_shadow_plan_samples[status];
				s_shadow_plan_sample_ns[status] += end_ns - start_ns;
			} else {
				++s_shadow_plan_clock_failures;
			}
		}
	}
	if (status != NS_VM_ARENA_SHADOW_READY)
		return status;
	/* Resolve the complete span before the caller reads or writes a byte.  All
	 * three owners are boot-lifetime allocations, so a successful plan cannot
	 * partially fault after a boundary store has begun. */
	for (uint32 i = 0; i < width; ++i) {
		if (resolved_route)
			resolved_route[i] = route[i];
		switch (route[i].owner) {
		case NS_VM_ARENA_SHADOW_BODY:
			/* BODY.offset is already physical. The EA codec can translate it
			 * again through a retained OF map; keep physical byte identity while
			 * preserving raw-pointer MMIO refusal before any span is accessed. */
			if (vm_is_mmio(route[i].offset))
				mmio_mac2host_abort(route[i].offset);
			pointers[i] = (uint8 *)(VMBaseDiff + vm_wrap_address(route[i].offset));
			break;
		case NS_VM_ARENA_SHADOW_TAIL:
			pointers[i] = (uint8 *)(uintptr_t)(g.tail_host_base + route[i].offset);
			break;
		case NS_VM_ARENA_SHADOW_EMU:
			if (!ns_m18_natmem_emu_base)
				return NS_VM_ARENA_SHADOW_INVALID;
			pointers[i] = (uint8 *)(uintptr_t)(ns_m18_natmem_emu_base +
			                                      route[i].offset);
			break;
		}
	}
	return NS_VM_ARENA_SHADOW_READY;
}

// BEGIN LODR VALUE PRODUCTION ADAPTER
static NsLodrValueJournal s_lodr_value;
static NsObserverSnapshotLock s_lodr_value_lock = {false};
static uint32 s_lodr_value_failure=0; // atomic terminal refusal; never touches guest state
static void ns_lodr_value_row(const NsLodrValueRow &r)
{
 const NsLodrValueContext &c=r.context;
 fprintf(stderr,"[LODR-VALUE] status=RAW_DATA sequence=%llu cpu=%p depth=%u pc=%08x decoder_word=%08x msr=%08x ea=%08x width=%u relative=%08x kind=%u signed_half=%u update=%u reversed=%u value=%016llx value_origin=%s bytes_origin=%s bytes=",
  (unsigned long long)c.sequence,(void *)c.cpu,c.depth,c.pc,c.opcode,c.msr,r.ea,r.width,r.relative,r.kind,c.signed_half,c.update,c.reversed,(unsigned long long)r.value,
  r.copied ? "assembled-original-copy" : "successful-vm-do-read-return",
  r.copied ? "original-copied-buffer" : "derived-from-returned-scalar-endian-contract");
 for(uint32 i=0;i<r.width;++i) fprintf(stderr,"%02x",r.bytes[i]);
 fprintf(stderr," pointers=");
 for(uint32 i=0;i<r.width;++i) fprintf(stderr,"%s%p",i ? "," : "",(void *)r.pointers[i]);
 fprintf(stderr," owners=");
 for(uint32 i=0;i<r.width;++i) fprintf(stderr,"%c",!r.copied ? '?' : r.routes[i].owner==NS_VM_ARENA_SHADOW_BODY ? 'B' : r.routes[i].owner==NS_VM_ARENA_SHADOW_TAIL ? 'T' : 'E');
 fprintf(stderr," ra=%u rb_field_index=%u rd=%u old_ra=%08x old_gpr_at_rb_field=%08x old_rd=%08x rd_after=%08x ra_after=%08x rd_committed=%u committed=%u raw_r3=%08x raw_r4=%08x raw_r16=%08x raw_r24=%08x raw_r27=%08x raw_r29=%08x\n",
 c.ra,c.rb,c.rd,c.old_ra,c.old_rb,c.old_rd,r.rd_after,r.ra_after,r.rd_committed,r.committed,c.raw[0],c.raw[1],c.raw[2],c.raw[3],c.raw[4],c.raw[5]);
}
static void ns_lodr_value_report()
{
 if(!s_lodr_value.enabled) return;
 static bool reported=false;
 if (__atomic_exchange_n(&reported,true,__ATOMIC_ACQ_REL)) return;
 if(!s_lodr_value_lock.reader_lock_bounded(64)) {
  __atomic_store_n(&s_lodr_value_failure,1u,__ATOMIC_RELEASE);
  fprintf(stderr,"[LODR-VALUE-SUMMARY] coverage=REFUSED-SNAPSHOT rows=UNPRINTED\n");
  return;
 }
 const NsLodrValueJournal o=s_lodr_value;
 s_lodr_value.refuse("snapshot-finalized");
 s_lodr_value_lock.unlock();
 unsigned siblings=0;
 for(uint32 i=0;i<o.controls_used;++i) if(o.controls[i].kind==2 && !o.controls[i].copied && o.controls[i].committed) ++siblings;
 fprintf(stderr,"[LODR-VALUE-SUMMARY] status=RAW_DATA candidate=%u base=%08x patch_view_extent=%u handle=%08x master=%08x payload=%p boundary=%s type=lodr id_as_passed=-16385 view_epoch=%u epoch_meaning=observation-identity generation=%u body_ea=%08x body_size=%u tail_end=%08x geometry_pa=%08x rows=%u controls=%u first_tail=%u tail_interpretation=first-filtered-transfer-uncertain order=access-sequence-not-semantic coverage=%s refusal=%s candidate_control=%s body_control=%s lifetime=UNKNOWN resource_return=UNKNOWN logical_extent=UNKNOWN file=UNKNOWN engine=UNKNOWN semantics68k=UNKNOWN producer=UNKNOWN missing_lanes=canonical,vm-read-fallback,MMIO,split,reverse-accessor,native-JIT,bulk no_guest_write=1\n",
 o.candidate,o.base,o.extent,o.handle,o.base,(void *)o.payload,o.boundary==1 ? "vCheckLoad-emulop" : o.boundary==2 ? "native-shared-funnel-api-provenance-UNKNOWN" : "UNKNOWN",o.view_epoch,o.generation,o.geometry.ea,o.geometry.size,o.geometry.union_end,o.geometry.pa,o.used,o.controls_used,o.tails,
 !o.candidate ? "CANDIDATE-VIEW-NOT-OBSERVED" : o.frozen ? "REFUSED-INCOMPLETE" : "BOUNDED-POSITIVES-NO-NEGATIVE-CLAIM",o.reason,
 siblings ? "SAME-REPORTED-VIEW-SAME-WINDOW" : "MISSING-IN-WINDOW-CANDIDATE-CONTROL",
 o.bodies ? "SHADOW-COPY-ONLY" : "MISSING-BODY-CONTROL");
 for(uint32 i=0;i<o.events_used;++i) fprintf(stderr,"[LODR-VALUE-CONTEXT] ordinal=%u event=%s sequence=%llu cpu=%p depth=%u pc=%08x decoder_word=%08x ea=%08x\n",i,o.events[i].name,(unsigned long long)o.events[i].context.sequence,(void *)o.events[i].context.cpu,o.events[i].context.depth,o.events[i].context.pc,o.events[i].context.opcode,o.events[i].context.ea);
 for(uint32 i=0;i<o.used;++i) ns_lodr_value_row(o.rows[i]);
 for(uint32 i=0;i<o.controls_used;++i) ns_lodr_value_row(o.controls[i]);
 if(fflush(stderr)!=0 || ferror(stderr)) {
  __atomic_store_n(&s_lodr_value_failure,2u,__ATOMIC_RELEASE);
  s_lodr_value_lock.writer_lock(); s_lodr_value.frozen=true; s_lodr_value.reason="output-failure"; s_lodr_value_lock.unlock();
 }
}
static inline bool ns_lodr_value_enabled()
{
 static const bool enabled=[]() {
  const char *v=getenv("NS_M18_LODR_VALUE_JOURNAL");
  const bool on=v && strcmp(v,"1")==0;
  s_lodr_value.enabled=on;
  if(on) NSExitDumpRegisterNamed("lodr_value_journal",ns_lodr_value_report);
  return on;
 }();
 return enabled;
}
void ns_lodr_candidate_view(uint32_t type,int id,uint32_t h,uint32_t p,uint32_t size,
 const void *host,uint32_t boundary,bool checked)
{
 if(!ns_lodr_value_enabled()) return;
 s_lodr_value_lock.writer_lock();
 if(__atomic_load_n(&s_lodr_value_failure,__ATOMIC_ACQUIRE)) s_lodr_value.refuse("snapshot-or-output-failure");
 s_lodr_value.view(type,id,h,p,size,host,boundary,checked); s_lodr_value_lock.unlock();
}
static inline void ns_lodr_value_return(uint32 pc,uint32 msr,uint32 ea,uint32 width,
 bool reversed,uint64 value,const uint8 *bytes,uint8 *const *pointers,const NsVmArenaShadowByteRoute *route)
{
 if(!ns_lodr_value_enabled()) return;
 s_lodr_value_lock.writer_lock();
 if(__atomic_load_n(&s_lodr_value_failure,__ATOMIC_ACQUIRE)) s_lodr_value.refuse("snapshot-or-output-failure");
 s_lodr_value.returned(ns_m18_vm_shadow_active_flag,ns_m18_vm_shadow_publication_generation,
  ns_m18_vm_shadow_geometry,pc,msr,ea,width,reversed,value,bytes,pointers,route);
 s_lodr_value_lock.unlock();
}
// END LODR VALUE PRODUCTION ADAPTER

static NsActualTailScalarObserver s_actual_tail_scalar;
static NsObserverSnapshotLock s_actual_tail_scalar_lock = { false };
static NsActualTailScalarContext s_actual_tail_context = {};
static void ns_actual_tail_scalar_row(const NsActualTailScalarRow &r)
{
	fprintf(stderr, "[ACTUAL-TAIL-SCALAR] seq=%llu control=%u generation=%u "
	        "pc=%08x ea=%08x width=%u msr=%08x reversed=%u value=%016llx "
	        "context=%s word=%08x raw_r24=%08x raw_r27=%08x "
	        "mode=%u shadow_ea=%08x shadow_pa=%08x size=%08x union_end=%08x "
	        "tail_host=%016llx bytes=",
	        (unsigned long long)r.sequence, r.control, r.generation,
	        r.pc, r.ea, r.width, r.msr, r.reversed, (unsigned long long)r.value,
	        r.context.valid ? "decoder-argument" : "UNAVAILABLE",
	        r.context.word, r.context.r24, r.context.r27, r.geometry.mode,
	        r.geometry.ea, r.geometry.pa, r.geometry.size, r.geometry.union_end,
	        (unsigned long long)r.geometry.tail_host_base);
	for (uint32 i = 0; i < r.width; ++i) fprintf(stderr, "%02x", r.bytes[i]);
	fprintf(stderr, " selected=");
	for (uint32 i = 0; i < r.width; ++i)
		fprintf(stderr, "%s%c:%08x:%016llx", i ? "," : "",
		        r.route[i].owner == NS_VM_ARENA_SHADOW_BODY ? 'B' :
		        r.route[i].owner == NS_VM_ARENA_SHADOW_TAIL ? 'T' : 'E',
		        r.route[i].offset, (unsigned long long)r.host[i]);
	fprintf(stderr, " semantic=RAW_DATA architectural_pa=UNMEASURED no_guest_write=1\n");
}
static void ns_actual_tail_scalar_report()
{
	static bool printed;
	if (!s_actual_tail_scalar.enabled ||
	    __atomic_exchange_n(&printed, true, __ATOMIC_ACQ_REL)) return;
	/* SIGTERM dumps may run while the CPU is alive. Use the existing bounded
	 * observer-only exclusion; a partial ring would forge byte custody. Never
	 * wait indefinitely or read the served host pointers during teardown. */
	NsActualTailScalarObserver snapshot;
	if (!s_actual_tail_scalar_lock.reader_lock_bounded(64)) {
		fprintf(stderr, "[ACTUAL-TAIL-SCALAR-SUMMARY] coverage=NON-MEASUREMENT "
		        "reason=live-writer-snapshot-busy counts=UNPRINTED rows=UNPRINTED\n");
		fflush(stderr);
		return;
	}
	snapshot = s_actual_tail_scalar;
	s_actual_tail_scalar_lock.unlock();
	const NsActualTailScalarObserver &o = snapshot;
	fprintf(stderr, "[ACTUAL-TAIL-SCALAR-SUMMARY] generation=%u "
	        "served_dr0=%llu served_dr1=%llu tail_dr0=%llu tail_dr1=%llu "
	        "retained=%u overwritten=%llu refused=%llu missing_context=%llu "
	        "generation_changed=%u coverage=%s native_jit=UNMEASURED "
	        "full_vector_bulk=UNMEASURED vector_elements=SCALAR-CONTEXT-UNAVAILABLE "
	        "stores=UNMEASURED producer=UNMEASURED\n",
	        o.generation, (unsigned long long)o.served[0],
	        (unsigned long long)o.served[1], (unsigned long long)o.tail[0],
	        (unsigned long long)o.tail[1], o.used, (unsigned long long)o.overwritten,
	        (unsigned long long)o.refused, (unsigned long long)o.missing_context,
	        o.changed, !o.generation ? "NON-MEASUREMENT" :
	        o.refused || o.changed || o.missing_context ? "REFUSED-INCOMPLETE" :
	        o.overwritten ? "CENSORED-LAST-256" : "BOUNDED-SERVED-SCALARS");
	for (uint32 i = 0; i < NsActualTailScalarObserver::Controls; ++i)
		if (o.controls[i].width) ns_actual_tail_scalar_row(o.controls[i]);
	for (uint32 i = 0; i < o.used; ++i)
		ns_actual_tail_scalar_row(o.rows[(o.next + NsActualTailScalarObserver::Capacity - o.used + i) % NsActualTailScalarObserver::Capacity]);
	fflush(stderr);
}
static inline bool ns_actual_tail_scalar_enabled()
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *v = getenv("NS_M18_ACTUAL_TAIL_SCALAR");
		enabled = v && strcmp(v, "1") == 0;
		s_actual_tail_scalar.enabled = enabled;
		if (enabled) {
			NSExitDumpRegisterNamed("actual_tail_scalar", ns_actual_tail_scalar_report);
			fprintf(stderr, "[ACTUAL-TAIL-SCALAR-ARM] capacity=256 "
			        "filter=active-detached-tail-overlap controls=last-two-nontail-served-per-dr "
			        "generation=successful-shadow-publication no_ledger_activation=1\n");
		}
	}
	return enabled == 1;
}
static inline void ns_actual_tail_scalar_client_begin(uint32 pc, uint32 word,
	uint32 r24, uint32 r27)
{
	if (ns_actual_tail_scalar_enabled())
		s_actual_tail_context = {true, pc, word, r24, r27};
}
static inline void ns_actual_tail_scalar_client_end()
{
	if (ns_actual_tail_scalar_enabled())
		s_actual_tail_context.valid = false;
}

static inline bool ppc_data_arena_shadow_ready_or_fatal(
	NsVmArenaShadowPlanStatus status, uint32 instruction_pc, uint32 msr,
	uint32 ea, uint32 width)
{
	if (status == NS_VM_ARENA_SHADOW_READY)
		return true;
	if (status == NS_VM_ARENA_SHADOW_NOT_APPLICABLE)
		return false;
	/* The byte planner only ever refuses a well-formed subpage geometry, so the
	 * published mode/extent is the first thing a reader needs. Printing it keeps
	 * a future INVALID from being mistaken for an out-of-window operand. */
	const NsVmShadowActiveGeometry gdiag = ns_m18_vm_shadow_geometry;
	fprintf(stderr,
	        "[PPC-ARENA-SHADOW] FATAL pc=%08x ea=%08x width=%u msr=%08x "
	        "mode=%u shadow_ea=%08x shadow_pa=%08x union_end=%08x tail_host=%u "
	        "active=%u\n",
	        instruction_pc, ea, width, msr, gdiag.mode, gdiag.ea, gdiag.pa,
	        gdiag.union_end, gdiag.tail_host_base ? 1u : 0u,
	        (unsigned)ns_m18_vm_shadow_active_flag);
	fflush(stderr);
	abort();
}

/* Multiple/string instructions mutate registers or memory incrementally in the
 * legacy interpreter.  Resolve their complete operand first so an invalid wrap
 * or malformed shadow cannot leave half of one PPC instruction committed. */
static inline void ppc_data_arena_shadow_preflight(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width)
{
	if (!width || !NsVmArenaShadowPlanApplies(ns_m18_vm_shadow_geometry,
	        ns_m18_vm_shadow_active_flag, instruction_pc))
		return;
	uint8 *pointers[128];
	(void)ppc_data_arena_shadow_ready_or_fatal(
		ppc_data_arena_shadow_pointers(
			instruction_pc, msr, ea, width, pointers),
		instruction_pc, msr, ea, width);
}

static inline bool ppc_data_arena_shadow_read(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width, bool reversed, uint64 *value)
{
	uint8 *pointers[32];
	NsVmArenaShadowByteRoute route[8];
	if (!value || width > 8u)
		return false;
	const NsVmArenaShadowPlanStatus status = ppc_data_arena_shadow_pointers(
	        instruction_pc, msr, ea, width, pointers, route);
	if (!ppc_data_arena_shadow_ready_or_fatal(
	        status,
	        instruction_pc, msr, ea, width))
		return false;
	uint8 bytes[8];
	for (uint32 i = 0; i < width; ++i)
		bytes[i] = *pointers[i];
	*value = NsVmArenaShadowAssembleScalar(bytes, width, reversed);
	ns_lodr_value_return(instruction_pc, msr, ea, width, reversed, *value, bytes, pointers, route);
	if (__builtin_expect(ns_actual_tail_scalar_enabled(), false)) {
		s_actual_tail_scalar_lock.writer_lock();
		s_actual_tail_scalar.observe(ns_m18_vm_shadow_active_flag,
			ns_m18_vm_shadow_publication_generation, ns_m18_vm_shadow_geometry,
			instruction_pc, msr, ea, width, reversed, *value, bytes, route, pointers,
			s_actual_tail_context);
		s_actual_tail_scalar_lock.unlock();
	}
	ns_shadow_access_interp_served(route, width);
	return true;
}

static inline bool ppc_data_arena_shadow_write(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width, bool reversed, uint64 value)
{
	uint8 *pointers[32];
	NsVmArenaShadowByteRoute route[8];
	if (width > 8u)
		return false;
	if (!ppc_data_arena_shadow_ready_or_fatal(
	        ppc_data_arena_shadow_pointers(
	        instruction_pc, msr, ea, width, pointers, route),
	        instruction_pc, msr, ea, width))
		return false;
	uint8 bytes[8];
	if (!NsVmArenaShadowScatterScalar(value, width, reversed, bytes))
		return false;
	for (uint32 i = 0; i < width; ++i)
		*pointers[i] = bytes[i];
	ns_shadow_access_interp_served(route, width);
	return true;
}

static inline bool ppc_data_arena_shadow_read_bytes(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width, uint8 *bytes)
{
	uint8 *pointers[32];
	NsVmArenaShadowByteRoute route[32];
	if (!bytes)
		return false;
	if (!ppc_data_arena_shadow_ready_or_fatal(
	        ppc_data_arena_shadow_pointers(
	        instruction_pc, msr, ea, width, pointers, route),
	        instruction_pc, msr, ea, width))
		return false;
	for (uint32 i = 0; i < width; ++i)
		bytes[i] = *pointers[i];
	ns_shadow_access_interp_served(route, width);
	return true;
}

static inline bool ppc_data_arena_shadow_write_bytes(uint32 instruction_pc,
	uint32 msr, uint32 ea, uint32 width, const uint8 *bytes)
{
	uint8 *pointers[32];
	NsVmArenaShadowByteRoute route[32];
	if (!bytes)
		return false;
	if (!ppc_data_arena_shadow_ready_or_fatal(
	        ppc_data_arena_shadow_pointers(
	        instruction_pc, msr, ea, width, pointers, route),
	        instruction_pc, msr, ea, width))
		return false;
	for (uint32 i = 0; i < width; ++i)
		*pointers[i] = bytes[i];
	ns_shadow_access_interp_served(route, width);
	return true;
}

static inline MMIOBusSpanClass ppc_data_mmio_span(uint32 ea, unsigned width,
	                                               MMIOResolvedSpan *span)
{
	return mmio_bus_active ? MMIOBusClassifySpan(ea, width, span)
	                       : MMIO_SPAN_ABSENT;
}

static inline void ppc_data_mmio_fatal(uint32 instruction_pc, uint32 ea,
	                                    unsigned width, const char *reason)
{
	fprintf(stderr, "[PPC-INTERP-MMIO] FATAL pc=%08x ea=%08x width=%u reason=%s\n",
	        instruction_pc, ea, width, reason);
	fflush(stderr);
	abort();
}

static inline bool ppc_data_mmio_read(uint32 instruction_pc, uint32 msr, uint32 ea,
	                                  unsigned width, bool reversed,
	                                  uint64 *out)
{
	MMIOResolvedSpan span;
	const MMIOBusSpanClass cls = ppc_data_mmio_span(ea, width, &span);
	if (cls == MMIO_SPAN_ABSENT)
		return false;
	{
		MMIOAccessPCScope pc_scope(instruction_pc, "interp");
		if (cls != MMIO_SPAN_RESOLVED || width > 8 ||
		    !MMIOBusReadResolvedStrict(&span, out))
			ppc_data_mmio_fatal(instruction_pc, ea, width, "invalid-or-stale-read-span");
	}
	if (reversed) {
		if (width == 2) *out = __builtin_bswap16(static_cast<uint16>(*out));
		else if (width == 4) *out = __builtin_bswap32(static_cast<uint32>(*out));
		else if (width == 8) *out = __builtin_bswap64(*out);
	}
	return true;
}

static inline bool ppc_data_mmio_write(uint32 instruction_pc, uint32 ea,
	                                   unsigned width, bool reversed,
	                                   uint64 value)
{
	MMIOResolvedSpan span;
	const MMIOBusSpanClass cls = ppc_data_mmio_span(ea, width, &span);
	if (cls == MMIO_SPAN_ABSENT)
		return false;
	if (reversed) {
		if (width == 2) value = __builtin_bswap16(static_cast<uint16>(value));
		else if (width == 4) value = __builtin_bswap32(static_cast<uint32>(value));
		else if (width == 8) value = __builtin_bswap64(value);
	}
	{
		MMIOAccessPCScope pc_scope(instruction_pc, "interp");
		if (cls != MMIO_SPAN_RESOLVED || width > 8 ||
		    !MMIOBusWriteResolvedStrict(&span, value))
			ppc_data_mmio_fatal(instruction_pc, ea, width, "invalid-or-stale-write-span");
	}
	return true;
}

static inline uint32 ppc_data_read_1(uint32 instruction_pc, uint32 msr, uint32 ea)
{
	uint64 value;
	if (ppc_data_mmio_read(instruction_pc, msr, ea, 1, false, &value)) return value;
	if (ppc_data_arena_shadow_read(instruction_pc, msr, ea, 1, false, &value)) return value;
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, 1);
	if (p) return vm_do_read_memory_1(p);
#ifdef SHEEPSHAVER
	if (__builtin_expect(vm_is_mmio(ea), 0)) {
		MMIOAccessPCScope mmio_pc_scope(instruction_pc, "interp");
		return vm_read_memory_1(ea);
	}
#endif
	return vm_read_memory_1(ea);
}
static inline uint32 ppc_data_read_1_reversed(uint32 instruction_pc, uint32 msr, uint32 ea)
{
	return ppc_data_read_1(instruction_pc, msr, ea);
}
static inline void ppc_data_write_1(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 value)
{
	if (ppc_data_mmio_write(instruction_pc, ea, 1, false, value)) return;
	if (ppc_data_arena_shadow_write(instruction_pc, msr, ea, 1, false, value)) return;
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, 1);
	if (p) { vm_do_write_memory_1(p, value); return; }
#ifdef SHEEPSHAVER
	if (__builtin_expect(vm_is_mmio(ea), 0)) {
		MMIOAccessPCScope mmio_pc_scope(instruction_pc, "interp");
		vm_write_memory_1(ea, value);
		return;
	}
#endif
	vm_write_memory_1(ea, value);
}
static inline void ppc_data_write_1_reversed(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 value)
{
	if (ppc_data_mmio_write(instruction_pc, ea, 1, true, value)) return;
	ppc_data_write_1(instruction_pc, msr, ea, value);
}

#ifdef SHEEPSHAVER
#define PPC_INTERP_MMIO_READ_FALLBACK(PC, EA, EXPR) do {                              \
	if (__builtin_expect(vm_is_mmio(EA), 0)) {                                         \
		MMIOAccessPCScope mmio_pc_scope((PC), "interp");                               \
		return (EXPR);                                                                 \
	}                                                                                  \
	return (EXPR);                                                                     \
} while (0)
#define PPC_INTERP_MMIO_WRITE_FALLBACK(PC, EA, STMT) do {                             \
	if (__builtin_expect(vm_is_mmio(EA), 0)) {                                         \
		MMIOAccessPCScope mmio_pc_scope((PC), "interp");                               \
		STMT;                                                                          \
		return;                                                                        \
	}                                                                                  \
	STMT;                                                                              \
} while (0)
#else
#define PPC_INTERP_MMIO_READ_FALLBACK(PC, EA, EXPR) return (EXPR)
#define PPC_INTERP_MMIO_WRITE_FALLBACK(PC, EA, STMT) STMT
#endif

#define DEFINE_PPC_DATA_ACCESS(SIZE, TYPE)                                         \
static inline uint32 ppc_data_read_##SIZE(uint32 instruction_pc, uint32 msr, uint32 ea, const void **served = nullptr) \
{                                                                                  \
	if (served) *served = nullptr;                                                \
	uint64 value;                                                                     \
	if (ppc_data_mmio_read(instruction_pc, msr, ea, SIZE, false, &value)) return value;     \
	if (ppc_data_arena_shadow_read(instruction_pc, msr, ea, SIZE, false, &value)) return value; \
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, SIZE);               \
	/* vm.hpp normal accessor returns guest big-endian value; no second read. */             \
 if (!p) PPC_INTERP_MMIO_READ_FALLBACK(instruction_pc, ea, SIZE == 4 && served ? vm_read_memory_4(ea, served) : vm_read_memory_##SIZE(ea)); \
 const uint32 returned = vm_do_read_memory_##SIZE((TYPE *)p); \
 if (served) *served = p;                    \
 if (ns_lodr_value_enabled()) {                                                \
  uint8 *selected[SIZE]; for (unsigned i=0;i<SIZE;++i) selected[i]=p+i;           \
  ns_lodr_value_return(instruction_pc,msr,ea,SIZE,false,returned,NULL,selected,NULL); \
 }                                                                           \
 return returned;                                                             \
}                                                                                  \
static inline uint32 ppc_data_read_##SIZE##_reversed(uint32 instruction_pc, uint32 msr, uint32 ea) \
{                                                                                  \
	uint64 value;                                                                     \
	if (ppc_data_mmio_read(instruction_pc, msr, ea, SIZE, true, &value)) return value;      \
	if (ppc_data_arena_shadow_read(instruction_pc, msr, ea, SIZE, true, &value)) return value; \
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, SIZE);               \
	if (p) return vm_do_read_memory_##SIZE##_reversed((TYPE *)p);                    \
	PPC_INTERP_MMIO_READ_FALLBACK(instruction_pc, ea, vm_read_memory_##SIZE##_reversed(ea)); \
}                                                                                  \
static inline void ppc_data_write_##SIZE(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 value, const void **served = nullptr) \
{                                                                                  \
	if (served) *served = nullptr;                                                \
	if (ppc_data_mmio_write(instruction_pc, ea, SIZE, false, value)) return;           \
	if (ppc_data_arena_shadow_write(instruction_pc, msr, ea, SIZE, false, value)) return; \
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, SIZE);               \
	if (p) { vm_do_write_memory_##SIZE((TYPE *)p, value); if (served) *served = p; return; } \
	if (SIZE == 4 && served) { PPC_INTERP_MMIO_WRITE_FALLBACK(instruction_pc, ea, vm_write_memory_4(ea, value, served)); } \
	else { PPC_INTERP_MMIO_WRITE_FALLBACK(instruction_pc, ea, vm_write_memory_##SIZE(ea, value)); } \
}                                                                                  \
static inline void ppc_data_write_##SIZE##_reversed(                               \
	uint32 instruction_pc, uint32 msr, uint32 ea, uint32 value)                      \
{                                                                                  \
	if (ppc_data_mmio_write(instruction_pc, ea, SIZE, true, value)) return;            \
	if (ppc_data_arena_shadow_write(instruction_pc, msr, ea, SIZE, true, value)) return; \
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, SIZE);               \
	if (p) { vm_do_write_memory_##SIZE##_reversed((TYPE *)p, value); return; }       \
	PPC_INTERP_MMIO_WRITE_FALLBACK(instruction_pc, ea, vm_write_memory_##SIZE##_reversed(ea, value)); \
}

DEFINE_PPC_DATA_ACCESS(2, uint16)
DEFINE_PPC_DATA_ACCESS(4, uint32)

static inline uint64 ppc_data_read_8(uint32 instruction_pc, uint32 msr, uint32 ea)
{
	uint64 value;
	if (ppc_data_mmio_read(instruction_pc, msr, ea, 8, false, &value)) return value;
	if (ppc_data_arena_shadow_read(instruction_pc, msr, ea, 8, false, &value)) return value;
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, 8);
	if (p) return vm_do_read_memory_8((uint64 *)p);
	PPC_INTERP_MMIO_READ_FALLBACK(instruction_pc, ea, vm_read_memory_8(ea));
}
#ifdef SHEEPSHAVER
/* Native ABI entry, not a copy completion: the decoded helper preserves
 * original r3/r4/r5 through both admitted entries. Chaining bypasses dispatcher
 * entries, so this observer refuses that configuration instead of claiming a
 * complete census. Pair the captured extent with native TraceDB's real store;
 * two entry receipts may describe the same copy and are not independent calls. */
// NS_COPY_ENTRY_AUDIT_TEST_BEGIN: compile this actual adapter in the focused fixture.
static int ns_nk_copy_entry_enabled = -1;
static bool ns_nk_copy_entry_typed_enabled = false;
static bool ns_nk_copy_entry_typed_selected = false, ns_nk_copy_entry_typed_invalid = false;
static uint64_t ns_nk_copy_entry_typed_nonce = 0;
static bool ns_nk_copy_entry_typed_output_failed = false;
static unsigned ns_nk_copy_entry_typed_aux_bytes = 0;

/* Two auxiliary records have separate fixed 512-byte allowances. A failed
 * required phase permanently censors this observer; a later closure cannot
 * repair delivery. The helper reserves these 1024 bytes from its own budget. */
static bool ns_nk_copy_entry_typed_aux(const char *record, int length)
{
	if (ns_nk_copy_entry_typed_output_failed) return false;
	if (length < 0 || length >= 512 || ns_nk_copy_entry_typed_aux_bytes + length > 1024) {
		ns_nk_copy_entry_typed_output_failed = true; return false;
	}
	const size_t written = fwrite(record, 1, length, stderr);
	ns_nk_copy_entry_typed_aux_bytes += (unsigned)written;
	const int flushed = fflush(stderr);
	if (written != (size_t)length || ferror(stderr) || flushed != 0)
		ns_nk_copy_entry_typed_output_failed = true;
	return !ns_nk_copy_entry_typed_output_failed;
}
static unsigned long long ns_nk_copy_entry_seen[2] = {}, ns_nk_copy_entry_overlaps = 0;
static unsigned long long ns_nk_copy_entry_rejected = 0;

static void ns_nk_copy_entry_summary()
{
	const unsigned long long fp = __atomic_load_n(&ns_nk_copy_entry_seen[0], __ATOMIC_RELAXED);
	const unsigned long long vector = __atomic_load_n(&ns_nk_copy_entry_seen[1], __ATOMIC_RELAXED);
	fprintf(stderr, "[NK-COPY-ENTRY] summary entry_4e40=%llu entry_4f44=%llu "
	        "overlaps=%llu rejected=%llu coverage=%s scope=native-dispatch-entry-only "
	        "copy_completion=UNOBSERVED entries_may_duplicate_copy=1 no_guest_writes=1\n",
	        fp, vector, __atomic_load_n(&ns_nk_copy_entry_overlaps, __ATOMIC_RELAXED),
	        __atomic_load_n(&ns_nk_copy_entry_rejected, __ATOMIC_RELAXED),
	        fp || vector ? "LIVE-bounded" : "NON-MEASUREMENT");
}

extern "C" void ns_nk_copy_entry_audit_init()
{
	if (ns_nk_copy_entry_enabled >= 0) return;
	const char *e = getenv("NS_M18_NK_COPY_ENTRY_AUDIT");
	ns_nk_copy_entry_enabled = e && strcmp(e, "1") == 0 ? 1 : 0;
	if (!ns_nk_copy_entry_enabled) return;
	const char *no_chain = getenv("NS_JIT_NO_CHAIN");
	if (!no_chain || strcmp(no_chain, "1") != 0) {
		fprintf(stderr, "[NK-COPY-ENTRY] REFUSED requires=NS_JIT_NO_CHAIN=1 "
		        "reason=dispatcher-blind-to-native-chains\n");
		ns_nk_copy_entry_enabled = 0;
		return;
	}
	fprintf(stderr, "[NK-COPY-ENTRY] armed exact-v02.27 entries=500f4e40,500f4f44 "
	        "watch=[00f1ad34,00f1ad38) liveness_cap=2-per-entry overlap_cap=8 "
	        "require-runtime-receipt=block-chaining-DISABLED "
	        "atexit-summary=not-guaranteed-on-fault-or-_exit\n");
	atexit(ns_nk_copy_entry_summary);
	const char *typed = getenv("NS_M18_NK_COPY_ENTRY_TYPED");
	ns_nk_copy_entry_typed_enabled = typed && strcmp(typed, "1") == 0;
	if (ns_nk_copy_entry_typed_enabled) {
		struct timespec stamp = {}; clock_gettime(CLOCK_MONOTONIC, &stamp);
		ns_nk_copy_entry_typed_nonce = (uint64_t)stamp.tv_sec * UINT64_C(1000000000) + stamp.tv_nsec;
		const char armed[] = "[NK-COPY-TYPED] armed primary=500f4e40 require=authenticated-entry-audit,chaining-DISABLED pages_per_operand=8 walks=32 reads=1024 bytes=65536 scope=ENTRY-ONLY native_copy=NOT-YET-ENTERED\n";
		ns_nk_copy_entry_typed_aux(armed, sizeof(armed)-1);
	}
}

extern "C" void ns_nk_copy_entry_audit(powerpc_registers *r, uint32 pc)
{
	if (ns_nk_copy_entry_enabled != 1) return;
	const unsigned index = pc == 0x500f4e40u ? 0u : 1u;
	if (pc != 0x500f4e40u && pc != 0x500f4f44u) return;
	const uint32 expected = index == 0u ? 0x550807beu : 0x7cc042a6u;
	/* Guard the direct ROM read; it authenticates the mapped instruction bytes,
	 * not a guessed translation or a heap address carried over from another run. */
	const bool rom_backed = ROMBase == 0x50000000u &&
		(uint64)pc + 4u <= (uint64)ROMBase + ROM_SIZE;
	const uint32 opcode = rom_backed ? vm_phys_read_memory_4(pc) : 0u;
	if (!r || r->pc != pc || !RomCompatIsV0227() || !rom_backed || opcode != expected) {
		if (__atomic_add_fetch(&ns_nk_copy_entry_rejected, 1ull, __ATOMIC_RELAXED) <= 2)
			fprintf(stderr, "[NK-COPY-ENTRY] REFUSED pc=%08x opcode=%08x "
			        "reason=family-entry-pc-or-opcode scope=UNAUTHENTICATED\n", pc, opcode);
		return;
	}
	const unsigned long long visits = __atomic_add_fetch(&ns_nk_copy_entry_seen[index], 1ull, __ATOMIC_RELAXED);
	const uint32 source = r->gpr[3], dest = r->gpr[4], length = r->gpr[5];
	const uint64 dest_end = (uint64)dest + length;
	const uint64 source_end = (uint64)source + length;
	const bool extent_valid = length != 0 && dest_end <= UINT64_C(0x100000000) &&
		source_end <= UINT64_C(0x100000000);
	const bool overlap = extent_valid && dest < 0x00f1ad38u && dest_end > 0x00f1ad34u;
	const unsigned long long overlaps = overlap
		? __atomic_add_fetch(&ns_nk_copy_entry_overlaps, 1ull, __ATOMIC_RELAXED) : 0;
	/* Selection precedes OLD output suppression: otherwise earlier siblings or
	 * liveness rows could silently hide the invocation. Latch before caps; never
	 * replace a censored first selection with a later convenient copy. */
	if (ns_nk_copy_entry_typed_enabled && !ns_nk_copy_entry_typed_output_failed && index == 0u && !ns_nk_copy_entry_typed_selected) {
		if (!extent_valid && !ns_nk_copy_entry_typed_invalid) {
			ns_nk_copy_entry_typed_invalid = true;
			char refusal[512];
			const int size = snprintf(refusal, sizeof(refusal), "[NK-COPY-TYPED] refusal nonce=%016llx serial=%016llx reason=invalid-extent src=%08x dst=%08x len=%08x verdict=INCONCLUSIVE native_copy=NOT-YET-ENTERED\n",
				(unsigned long long)ns_nk_copy_entry_typed_nonce, visits, source, dest, length);
			ns_nk_copy_entry_typed_aux(refusal, size);
		} else if (overlap) {
			ns_nk_copy_entry_typed_selected = true;
			const bool shadow = ns_m18_vm_shadow_active_flag != 0;
			const bool emu = ns_m18_natmem_emu_base != 0;
			const bool early = ns_m18_nk_namespace_early_authority_armed() > 0 && ns_m18_nk_namespace_installed() != 0;
			const newsheep::nkdr::NativeCopyEntryObservationRequest request = {
				ns_nk_copy_entry_typed_nonce, visits, pc, opcode, source, dest, length,
				r->lr, r->ctr, r->gpr[1], r->gpr[24], r->sprg[0], r->sprg[3],
				shadow, NsPpcIsArenaInstruction(pc, emu), early,
				NsPpcCanonicalDataAuthority(pc, emu, shadow, early)};
			newsheep::nkdr::NativeCopyEntryObservationSummary summary;
			newsheep::nkdr::guest_data_mmu_live_observe_copy_entry(request, &summary, stderr);
		}
	}
	if (visits > 2 && !(overlap && overlaps <= 8)) return;
	paged_mmu_arch_state_t snapshot = {};
	const bool available = pml_live_try_arch_state(&snapshot) != 0;
	bool coherent = available && snapshot.msr == r->msr && snapshot.sdr1 == r->sdr1;
	for (unsigned i = 0; i < 16; ++i)
		coherent = coherent && snapshot.sr[i] == r->sr[i] && snapshot.bat[i] == r->bat[i];
	uint32 first_pa = 0xffffffffu, last_pa = 0xffffffffu;
	const int first_ok = available && pml_live_translate_arch_data(0x00f1ad34u, &first_pa);
	const int last_ok = available && pml_live_translate_arch_data(0x00f1ad37u, &last_pa);
	const bool shadow = ns_m18_vm_shadow_active_flag != 0;
	const bool emu = ns_m18_natmem_emu_base != 0;
	/* #1151 Rung 1 diagnostic-accuracy fix: this trace's own canonical_authority
	 * field must reflect the SAME admission decision ppc_data_needs_canonical_dr1
	 * actually makes, or an agent arming NS_M18_NK_NAMESPACE_EARLY_AUTHORITY and
	 * reading this trace as evidence would see canonical_authority=0 on an access
	 * the real admission path just accepted via namespace_installed=1. Compute
	 * the same gate-armed AND sticky-latch term the real call site uses. */
	const bool namespace_early_authority =
		ns_m18_nk_namespace_early_authority_armed() > 0 &&
		ns_m18_nk_namespace_installed() != 0;
	const bool table_backed = RAMBase <= 0x00f1ad34u &&
		(uint64)RAMBase + RAMSize >= 0x00f1ad38u;
	const uint32 table = table_backed ? vm_phys_read_memory_4(0x00f1ad34u) : 0u;
	fprintf(stderr, "[NK-COPY-ENTRY] pre entry_visits=%llu overlaps=%llu pc=%08x opcode=%08x "
	        "src=%08x dst=%08x len=%08x src_end=%09llx dst_end=%09llx extent_valid=%u overlap=%u "
	        "lr=%08x ctr=%08x r1=%08x r24=%08x msr=%08x sdr1=%08x sprg0=%08x sprg3=%08x "
	        "shadow=%u arena=%u namespace_early_authority=%u canonical_authority=%u "
	        "pml_available=%u pml_cpu_coherent=%u "
	        "pml_msr=%08x pml_sdr1=%08x cpu_watch_sr=%08x pml_watch_sr=%08x "
	        "query=address-only-not-access query_ea=00f1ad34..00f1ad37 "
	        "arch_first=%d/%08x arch_last=%d/%08x table_pa=00f1ad34 table_backed=%u table_be=%08x "
	        "native_copy=NOT-YET-ENTERED actual_store_pointer=UNOBSERVED\n",
	        visits, __atomic_load_n(&ns_nk_copy_entry_overlaps, __ATOMIC_RELAXED), pc, opcode,
	        source, dest, length, (unsigned long long)source_end, (unsigned long long)dest_end,
	        extent_valid ? 1u : 0u, overlap ? 1u : 0u, r->lr, r->ctr, r->gpr[1], r->gpr[24],
	        r->msr, r->sdr1, r->sprg[0], r->sprg[3], shadow ? 1u : 0u,
	        NsPpcIsArenaInstruction(pc, emu) ? 1u : 0u,
	        namespace_early_authority ? 1u : 0u,
	        NsPpcCanonicalDataAuthority(pc, emu, shadow, namespace_early_authority) ? 1u : 0u,
	        available ? 1u : 0u, coherent ? 1u : 0u, snapshot.msr, snapshot.sdr1,
	        r->sr[0], snapshot.sr[0], first_ok, first_pa, last_ok, last_pa,
	        table_backed ? 1u : 0u, table);
}
// NS_COPY_ENTRY_AUDIT_TEST_END

/* Exact-v02.27 BlockMove observer: the ordinary ROM helper is outside the
 * arena and can retain flat stores before VM-shadow publication. Observe that
 * contract without enabling translation or substituting the queried PA. The
 * admitted FP/vector instruction words and one table word are deliberate bounds,
 * not a general store watch; native JIT stores require an external
 * INTERP_RANGE control. */
static unsigned long long ns_nk_store_sites = 0, ns_nk_store_overlaps = 0;
static unsigned long long ns_nk_store_fp_sites = 0, ns_nk_store_vector_sites = 0;
static unsigned long long ns_nk_store_completed = 0, ns_nk_store_rejected = 0;

static void ns_nk_store_audit_summary()
{
	const unsigned long long sites = __atomic_load_n(&ns_nk_store_sites, __ATOMIC_RELAXED);
	fprintf(stderr, "[NK-STORE-AUDIT] summary sites=%llu fp_sites=%llu vector_sites=%llu overlaps=%llu "
	        "sampled_legacy_completed=%llu rejected=%llu scope=admitted-interpreted-fp-vector-sites "
	        "coverage=%s native=UNOBSERVED no_guest_writes_by_observer=1\n",
	        sites, __atomic_load_n(&ns_nk_store_fp_sites, __ATOMIC_RELAXED),
	        __atomic_load_n(&ns_nk_store_vector_sites, __ATOMIC_RELAXED),
	        __atomic_load_n(&ns_nk_store_overlaps, __ATOMIC_RELAXED),
	        __atomic_load_n(&ns_nk_store_completed, __ATOMIC_RELAXED),
	        __atomic_load_n(&ns_nk_store_rejected, __ATOMIC_RELAXED),
	        sites ? "LIVE-not-full-copy" : "NON-MEASUREMENT");
}

static bool ns_nk_store_audit_on()
{
	static const bool enabled = []() {
		const char *e = getenv("NS_M18_NK_STORE_AUDIT");
		if (!e || strcmp(e, "1") != 0) return false;
		fprintf(stderr, "[NK-STORE-AUDIT] armed exact-v02.27 fp_sites=2 vector_sites=12 "
		        "watch=[00f1ad34,00f1ad38) overlap_cap=8 liveness_cap=2-per-family "
		        "requires=NS_JIT_INTERP_RANGE=500f4e40-500f515c "
		        "atexit-summary=not-guaranteed-on-fault-or-_exit\n");
		atexit(ns_nk_store_audit_summary);
		return true;
	}();
	return enabled;
}

static bool ns_nk_store_audit_begin(powerpc_registers *r, uint32 pc,
	uint32 opcode, uint32 ea, uint32 width = 8u)
{
	if (!ns_nk_store_audit_on()) return false;
	uint32 expected = 0, expected_width = 16u;
	/* The VM-off physical watch named the sibling vector BlockMove. Admit only
	 * its independently decoded stvx words; unrelated vector stores remain blind. */
	switch (pc) {
	case 0x500f4e74u: expected = 0xd8040000u; expected_width = 8u; break;
	case 0x500f4e78u: expected = 0xd8240008u; expected_width = 8u; break;
	case 0x500f4fc0u: case 0x500f5014u: case 0x500f5070u:
		expected = 0x7ca021ceu; break;
	case 0x500f501cu: expected = 0x7cc921ceu; break;
	case 0x500f5024u: expected = 0x7cea21ceu; break;
	case 0x500f502cu: expected = 0x7cab21ceu; break;
	case 0x500f50b4u: case 0x500f5104u: case 0x500f514cu:
		expected = 0x7c2021ceu; break;
	case 0x500f5108u: expected = 0x7c4921ceu; break;
	case 0x500f510cu: expected = 0x7c6a21ceu; break;
	case 0x500f5110u: expected = 0x7c8b21ceu; break;
	default: return false;
	}
	if (!RomCompatIsV0227() || opcode != expected || width != expected_width) {
		if (__atomic_add_fetch(&ns_nk_store_rejected, 1ull, __ATOMIC_RELAXED) == 1)
			fprintf(stderr, "[NK-STORE-AUDIT] REFUSED pc=%08x opcode=%08x "
			        "reason=family-opcode-or-width scope=UNAUTHENTICATED\n", pc, opcode);
		return false;
	}
	const unsigned long long sites = __atomic_add_fetch(&ns_nk_store_sites, 1ull, __ATOMIC_RELAXED);
	const unsigned long long family_sites = __atomic_add_fetch(
		width == 8u ? &ns_nk_store_fp_sites : &ns_nk_store_vector_sites,
		1ull, __ATOMIC_RELAXED);
	const bool overlap = ea < 0x00f1ad38u && (uint64)ea + width > 0x00f1ad34u;
	const unsigned long long overlaps = overlap
		? __atomic_add_fetch(&ns_nk_store_overlaps, 1ull, __ATOMIC_RELAXED) : 0;
	const bool selected = overlap && overlaps <= 8;
	if (family_sites > 2 && !selected) return false;
	uint32 first_pa = 0xffffffffu, last_pa = 0xffffffffu;
	paged_mmu_arch_state_t snapshot = {};
	const bool pml_available = pml_live_try_arch_state(&snapshot) != 0;
	bool pml_cpu_coherent = pml_available && snapshot.msr == r->msr &&
		snapshot.sdr1 == r->sdr1;
	for (unsigned i = 0; i < 16; ++i)
		pml_cpu_coherent = pml_cpu_coherent && snapshot.sr[i] == r->sr[i] &&
			snapshot.bat[i] == r->bat[i];
	const int first_ok = pml_available && pml_live_translate_arch_data(ea, &first_pa);
	const int last_ok = pml_available && (uint64)ea + width - 1u <= 0xffffffffu &&
		pml_live_translate_arch_data(ea + width - 1u, &last_pa);
	const bool shadow = ns_m18_vm_shadow_active_flag != 0;
	const bool emu = ns_m18_natmem_emu_base != 0;
	/* #1151 Rung 1 diagnostic-accuracy fix: same rationale as the sibling
	 * NK-COPY-ENTRY trace above -- keep this printed canonical_authority
	 * synchronized with the real ppc_data_needs_canonical_dr1 admission term. */
	const bool namespace_early_authority =
		ns_m18_nk_namespace_early_authority_armed() > 0 &&
		ns_m18_nk_namespace_installed() != 0;
	fprintf(stderr, "[NK-STORE-AUDIT] pre sites=%llu family_sites=%llu kind=%s overlaps=%llu pc=%08x op=%08x "
	        "ea=%08x width=%u overlap=%u r3=%08x r4=%08x r5=%08x r24=%08x "
	        "lr=%08x ctr=%08x msr=%08x sprg0=%08x "
	        "shadow=%u arena=%u namespace_early_authority=%u canonical_authority=%u "
	        "pml_available=%u pml_cpu_coherent=%u pml_msr=%08x pml_sdr1=%08x "
	        "cpu_sdr1=%08x cpu_sr=%08x pml_sr=%08x query=address-only-not-access "
	        "arch_first=%d/%08x arch_last=%d/%08x route=PENDING\n",
	        sites, family_sites, width == 8u ? "fp" : "vector",
	        __atomic_load_n(&ns_nk_store_overlaps, __ATOMIC_RELAXED), pc, opcode,
	        ea, width, overlap ? 1u : 0u, r->gpr[3], r->gpr[4], r->gpr[5], r->gpr[24],
	        r->lr, r->ctr, r->msr, r->sprg[0],
	        shadow ? 1u : 0u, NsPpcIsArenaInstruction(pc, emu) ? 1u : 0u,
	        namespace_early_authority ? 1u : 0u,
	        NsPpcCanonicalDataAuthority(pc, emu, shadow, namespace_early_authority) ? 1u : 0u,
	        pml_available ? 1u : 0u, pml_cpu_coherent ? 1u : 0u,
	        snapshot.msr, snapshot.sdr1, r->sdr1, r->sr[ea >> 28], snapshot.sr[ea >> 28],
	        first_ok, first_pa, last_ok, last_pa);
	return true;
}

static void ns_nk_store_audit_route(uint32 pc, uint32 ea, const char *backend,
	const void *host, uint64 value, bool completed)
{
	if (completed) __atomic_add_fetch(&ns_nk_store_completed, 1ull, __ATOMIC_RELAXED);
	/* Physical observer read: never feed table bytes back into the guest or
	 * use the logical accessor to accidentally inspect a different table. */
	const bool table_backed = RAMBase <= 0x00f1ad34u &&
		(uint64)RAMBase + RAMSize >= 0x00f1ad38u;
	const uint32 table = table_backed ? vm_phys_read_memory_4(0x00f1ad34u) : 0u;
	fprintf(stderr, "[NK-STORE-AUDIT] access pc=%08x ea=%08x backend=%s "
	        "actual_host=%p store_be=%016llx completed=%u "
	        "table_pa=00f1ad34 table_backed=%u table_be=%08x\n",
	        pc, ea, backend, host, (unsigned long long)value, completed ? 1u : 0u,
	        table_backed ? 1u : 0u, table);
}


/* These four existing scalar stores remain the execution authority. Do not
 * manufacture one contiguous host pointer for them: each accessor owns routing. */
static void ns_nk_store_audit_vector(uint32 pc, uint32 ea, const uint32 *words,
	bool completed)
{
	if (completed) __atomic_add_fetch(&ns_nk_store_completed, 1ull, __ATOMIC_RELAXED);
	const bool table_backed = RAMBase <= 0x00f1ad34u &&
		(uint64)RAMBase + RAMSize >= 0x00f1ad38u;
	const uint32 table = table_backed ? vm_phys_read_memory_4(0x00f1ad34u) : 0u;
	fprintf(stderr, "[NK-STORE-AUDIT] access pc=%08x ea=%08x width=16 "
	        "backend=vector-existing-word-stores actual_host=NULL pointer=NOT_CAPTURED "
	        "store_words_be=%08x,%08x,%08x,%08x completed=%u "
	        "table_pa=00f1ad34 table_backed=%u table_be=%08x\n",
	        pc, ea, words[0], words[1], words[2], words[3], completed ? 1u : 0u,
	        table_backed ? 1u : 0u, table);
}

#endif // SHEEPSHAVER

static inline void ppc_data_write_8(uint32 instruction_pc, uint32 msr, uint32 ea, uint64 value, bool audit = false)
{
	if (ppc_data_mmio_write(instruction_pc, ea, 8, false, value)) return;
	if (ppc_data_arena_shadow_write(instruction_pc, msr, ea, 8, false, value)) return;
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, 8);
#ifdef SHEEPSHAVER
	/* The legacy accessor also checks the coarse MMIO aperture. Preserve that
	 * check even if the strict span classifier above found no registered device. */
	if (audit && (p || !vm_is_mmio(ea))) {
		/* Resolve once through the same accessor the ordinary store uses. The
		 * observational arch walk above never supplies this pointer. */
		const char *backend = p ? "shadow-address" : "legacy-vm-accessor";
		uint8 *actual = p ? p : vm_do_get_real_address(ea);
		ns_nk_store_audit_route(instruction_pc, ea, backend, actual, value, false);
		vm_do_write_memory_8((uint64 *)actual, value);
		ns_nk_store_audit_route(instruction_pc, ea, backend, actual, value, true);
		return;
	}
	if (audit)
		fprintf(stderr, "[NK-STORE-AUDIT] route=legacy-mmio pc=%08x ea=%08x "
		        "completion=NOT-INSTRUMENTED-BY-THIS-PROBE\n", instruction_pc, ea);
#else
	(void)audit;
#endif
	if (p) { vm_do_write_memory_8((uint64 *)p, value); return; }
	PPC_INTERP_MMIO_WRITE_FALLBACK(instruction_pc, ea, vm_write_memory_8(ea, value));
}

static inline void ppc_data_zero_cache_line(uint32 instruction_pc, uint32 msr, uint32 ea)
{
	MMIOResolvedSpan span;
	if (ppc_data_mmio_span(ea, 32, &span) != MMIO_SPAN_ABSENT)
		ppc_data_mmio_fatal(instruction_pc, ea, 32, "dcbz-mmio-overlap");
	const uint8 zeroes[32] = {};
	if (ppc_data_arena_shadow_write_bytes(
	        instruction_pc, msr, ea, 32, zeroes)) {
		return;
	}
	uint8 *p = ppc_data_shadow_address(instruction_pc, msr, ea, 32);
	if (p) memset(p, 0, 32); else vm_memset(ea, 0, 32);
}

#ifdef SHEEPSHAVER
/*
 * #1170 Task-1: bounded per-CPU authenticated fault chain for the NanoKernel
 * copy-family routine's native (real) copy accesses. Design doc
 * docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md (rev-4) is the
 * authority; section references below (S1-S9) point back at it. Default-off
 * (NS_M18_NK_COPY_ACCESS=1, see ns_nk_copy_access.h's NsNkCopyAccessRequested);
 * every entry point below is a single branch, zero effect, when the gate is
 * off, so the whole namespace is byte-identical-when-off by construction.
 *
 * Supersedes draft PR #1171's same-PC-only `Custody`/`Frame` state machine
 * (design doc S0/S0.1): #1171 hard-coded "the eventual rfi returns to the
 * same instruction" and a fixed instruction-offset script for the sc/PR-
 * clear/completion sequence. Neither is reused here. What IS reused from
 * #1171, per S0's own "what is salvageable" analysis: the 57-site exact-
 * match whitelist (ns_nk_copy_access.h), the fail-closed stop()-with-full-
 * state-dump posture, and the table-offset constants for System(+0x360)/
 * Alternate(+0x420)/MemRetry(+0x4e0) (these are real architectural vector-
 * table offsets from I1151-MAKE-IT-FAULT.md and guest_dsi_live.h, not part
 * of the same-PC-only invariant that is NOT salvageable).
 *
 * Two hook sites carry the whole design (deliberately fewer than #1171's
 * per-instruction dispatch-seam hooks in ppc-cpu.cpp -- the corrected
 * completion/nested-fault model (S2.1) only needs to observe well-defined
 * architectural transitions, not police every instruction in between):
 *   1. PPC_CANONICAL_DR1_REQUIRE_COMPLETED's FaultPrepared branch (below)
 *      calls fault_applied() with an already-applied GuestDsiLiveDeliveryPlan
 *      -- this mints the root frame (first fault on an admitted site) or
 *      pushes a nested frame (a fault while a frame is already open).
 *   2. powerpc_cpu::execute_rfi() calls on_rfi() with the pre-commit SRR0/
 *      SRR1/MSR and the post-commit new_pc/new_msr ExcRfi() already computed
 *      -- this classifies the closure (S2.1/S4) and pops the frame, or stops.
 *
 * KNOWN, DISCLOSED LIMITATIONS (conservative choices, not silent gaps):
 *   - S2.2's coverage-bitmap "duplicate root byte store" corroboration from
 *     #1171 is NOT reimplemented here. S2.2 assumed the variable-width
 *     (lswx/stswx) sites reach the whole-vector fault-before-commit
 *     ppc_data_composite_dr1() contract; a 2026-09-06 independent review
 *     found this is FALSE for those sites specifically (correction: they go
 *     through execute_load_string/execute_store_string's own per-byte
 *     canonical-DR1 loop, ppc-execute.cpp, NOT ppc_data_composite_dr1() --
 *     see that function's own doc comment for the full analysis and why it
 *     is disclosed as a POKE rather than fixed with a new preflight this
 *     task did not attempt). The lvx/stvx (16-byte, fixed-width) sites DO
 *     go through ppc_data_composite_dr1() and are unaffected. Re-deriving a
 *     correct per-chunk duplicate detector for the op-table's internal
 *     MRPriDone iteration would need live-ROM disassembly of that iteration
 *     this task did not perform, and an incorrect detector risks a false
 *     "clean" verdict, which is worse than no belt-and-suspenders check at
 *     all.
 *   - "Unsupported aperture" (S4) is checked only against the two apertures
 *     this design can name a concrete address range for from within this
 *     file (ROM, the published VM-shadow window) -- forge-data and emulator-
 *     low-mem partial overlap are not independently re-derived here. Any
 *     access to those apertures at one of the 57 sites either never reaches
 *     this code (the existing realm classifier routes it elsewhere before
 *     ppc_data_needs_canonical_dr1 would return true) or, if it somehow did,
 *     would fail the ordinary-RAM check below and stop -- never silently
 *     succeed.
 *   - "Table-selector mismatch mid-chain" (S4) is checked at fault_applied()
 *     and at on_rfi() -- the architecturally significant transition points
 *     this design models -- not at every dispatched instruction in between
 *     (S0's #1171 dispatch-seam hooks are not reused, see above). A mismatch
 *     occurring strictly between those two points and self-correcting before
 *     the next check would not be caught; this is a real, disclosed scope
 *     narrowing versus #1171, traded for not reintroducing the same-PC-only
 *     per-instruction bookkeeping S0.1 says is not salvageable.
 *   - The 4-frame nesting-depth cap is kept from #1171 unmodified (design doc
 *     S4/S6 item 4 flags this as an open question the red-team did not
 *     resolve: whether the op-table's own internal multi-chunk iteration
 *     could need a deeper cap). No evidence gathered in this task shows 4 is
 *     wrong; kept as the documented, conservative default rather than
 *     guessed wider.
 *   - The little-endian exclusion (S1.2) is only checked in
 *     admit_variable_width_or_stop(), i.e. only for the EIGHT VariableWidth
 *     (lswx/stswx) sites, across the two opcode families lswx (XO=533) and
 *     stswx (XO=661) -- the 49 fixed-width sites (57 total - 8, corrected
 *     count per independent architecture review 2026-09-06; an earlier
 *     version of this comment said "two...55" and undercounted the
 *     VariableWidth group by 4x, see ns_nk_copy_access.h's own "COUNT
 *     CORRECTION" note) carry no explicit LE check of their own (technical
 *     review, 2026-09-06).
 *
 *     The asymmetry is deliberate, not an oversight this task is silently
 *     leaving asymmetric -- but its justification was WRONG in an earlier
 *     revision of this comment and is corrected here (independent
 *     architecture review follow-up, 2026-09-06, citing the MPC604e user's
 *     manual S2.3.4.3.7): classic PowerPC implementations, the 604e
 *     included, DO define behavior for a string instruction executed under
 *     MSR[LE] -- they take an alignment exception in some cases, they are
 *     not "invalid" or "undefined" the way the earlier comment claimed.
 *     There is therefore no architectural-impossibility fact this design
 *     can lean on here at all, for either the VariableWidth sites or the 49
 *     fixed-width ones.
 *
 *     What actually justifies the asymmetry is narrower and entirely
 *     environmental, not architectural: `admit_variable_width_or_stop()`
 *     (below) is a REAL, LIVE runtime guard -- it reads the CPU's actual
 *     MSR at the instant a VariableWidth site is admitted and hard-stops
 *     (`"little-endian-outside-domain"`) if MSR[LE] is set, rather than
 *     assuming it never will be. This repo carries no standing assertion
 *     anywhere that the NanoKernel's boot-time code runs with MSR[LE]=0 (no
 *     evidence search of this tree found one), so this guard is not resting
 *     on an unverified environmental invariant either -- it is a fail-closed
 *     check that would catch a real MSR[LE]=1 access at one of these 8
 *     sites if it ever happened, converting an unproven assumption into an
 *     enforced one. The 49 fixed-width sites get no equivalent admission-
 *     time LE check because their LE byte-order handling (or lack of live
 *     MSR[LE]-awareness) is a property of the SHARED canonical-DR1/
 *     guest_dsi_live machinery (GuestByteOrder, fixed per instruction class
 *     in this codebase's execute_loadstore_x/execute_vector_load/store
 *     templates, not re-derived from live MSR[LE] at all) every other DR1
 *     call site in this file also uses -- widening a check here would stop
 *     on an emulator-wide byte-order property #1170's admission gate does
 *     not own and could not fix by widening its own check, while leaving
 *     that property unchanged everywhere else it is used. This is a
 *     narrower, honest claim than the earlier revision's: "we fail closed on
 *     the one site class where we added a live check," not "the other 49
 *     sites are architecturally safe under LE by design."
 *   - on_rfi() classifies EVERY rfi observed while any custody frame is open
 *     for the current CPU, not only an rfi this design can prove originated
 *     from the fault chain itself (technical review + ADVERSARY review,
 *     2026-09-06, both independently raised this). A genuinely unrelated
 *     rfi interleaving with an open frame (e.g. an unrelated interrupt
 *     serviced mid-completion) that lands on neither the expected
 *     OuterCompletion nor NestedRetry PC hits "unclassifiable-closure" --
 *     a hard stop, not a misattributed silent success. This is the
 *     documented fail-closed posture working as designed, not a correctness
 *     bug: an aggressive, disclosed false-positive-abort risk under real
 *     interrupt timing, traded against ever silently accepting a closure
 *     this design cannot actually verify. Narrowing on_rfi() to filter by
 *     provable fault-chain origin (rather than "a frame happens to be open")
 *     was not attempted this task -- flagged as a real follow-up if this
 *     gate is ever armed against a live, interrupt-bearing boot.
 */
namespace ns_nk_copy_access {

using Attempt = NsNkRetryAccess;

struct Frame {
	/* ROOT frame (depth 0->1): the guest's own original faulting access.
	 * NESTED frame (depth>=1 -> depth+1): MemRetry's own faulting access
	 * (opcode re-fetch, PTE fill, or the retried access itself, S2.1). */
	Attempt origin;
	uint32 handler_pc, dar, dsisr, srr0, srr1;
	/* S3/Task-1a: "before" HTAB/PTE fingerprint of `dar`, captured at the
	 * instant this frame's fault was delivered. Only meaningful for NESTED
	 * frames (the retry-without-mapping-production check is specifically
	 * about a nested DSI's own retry, S3) -- root frames leave this unused. */
	newsheep::nkdr::HtabPteFingerprint fault_fingerprint;
	bool have_fingerprint;
	NsNkFrameKind kind;
	NsNkScExcursion sc;
	uint32 operand_ra, operand_rb;
	powerpc_vr operand_vr;
	unsigned retries;
	bool pending_retry;
	uint64 scope_serial;
	bool retry_validated;
	Attempt validated_attempt;
};

struct Custody {
	powerpc_registers *regs;
	uintptr_t owner_cookie;
	uint32 kdp;
	unsigned depth;
	Frame frames[4];
};

static Custody owners[4] = {};

/* Fail-closed abort with full state dump (issue's own "stop with evidence"
 * requirement, kept from #1171 in spirit -- S0's "what is salvageable"). Each
 * distinct stop condition (S4) passes its own `reason` tag so a reader of the
 * log can tell which one fired without guessing from context. */
[[noreturn]] static void stop(const char *reason, const powerpc_registers *r,
                               uint32 pc, uint32 opcode) {
	fprintf(stderr,
	        "[NK-COPY-ACCESS] STOP reason=%s pc=%08x opcode=%08x msr=%08x sdr1=%08x "
	        "sprg0=%08x sprg3=%08x srr0=%08x srr1=%08x\n",
	        reason, pc, opcode, r ? r->msr : 0u, r ? r->sdr1 : 0u,
	        r ? r->sprg[0] : 0u, r ? r->sprg[3] : 0u,
	        r ? (uint32)r->srr0 : 0u, r ? (uint32)r->srr1 : 0u);
	fflush(stderr);
	abort();
}

[[noreturn]] static void stop_frame(const char *reason, const Custody &s,
                                     const powerpc_registers *r, uint32 pc,
                                     uint32 opcode) {
	const Frame &root = s.frames[0];
	fprintf(stderr,
	        "[NK-COPY-ACCESS] STOP reason=%s pc=%08x opcode=%08x depth=%u "
	        "root_pc=%08x root_opcode=%08x root_ea=%08x root_width=%u root_write=%d "
	        "msr=%08x sdr1=%08x sprg0=%08x sprg3=%08x srr0=%08x srr1=%08x\n",
	        reason, pc, opcode, s.depth, root.origin.pc, root.origin.opcode,
	        root.origin.ea, root.origin.width, root.origin.write ? 1 : 0,
	        r ? r->msr : 0u, r ? r->sdr1 : 0u, r ? r->sprg[0] : 0u,
	        r ? r->sprg[3] : 0u, r ? (uint32)r->srr0 : 0u, r ? (uint32)r->srr1 : 0u);
	fflush(stderr);
	abort();
}

static Custody *find(powerpc_registers *r, bool create = false) {
	for (Custody &s : owners)
		if (s.regs == r)
			return &s;
	if (!create)
		return nullptr;
	for (Custody &s : owners)
		if (!s.regs) {
			s = Custody{};
			s.regs = r;
			return &s;
		}
	/* S4 "cross-CPU frame collision": owners[4] capacity exceeded. This
	 * emulator is single-CPU in practice (s_active_cpu is a singleton, see
	 * ppc-cpu.cpp), but nested Execute68k re-entrancy can hand back a
	 * different powerpc_registers*; 4 slots matches #1171's own bound. */
	stop("cpu-capacity", r, r ? (uint32)r->pc : 0u, 0u);
}

/* S2.1: which fault-vector table is the guest currently inside, keyed off
 * sprg[3]-kdp. Table-offset constants are genuine architectural facts (see
 * this namespace's doc comment), not part of #1171's non-salvageable model. */
static inline NsNkTableSelector current_table(const powerpc_registers *r, uint32 kdp) {
	return NsNkCopyAccessTableSelector(r->sprg[3], kdp);
}

/* S1.1's admission gate: run for EVERY canonical-DR1 attempt at an admitted
 * site's PC while the gate is armed, whether or not it ends up faulting. A PC
 * match with a mismatched opcode word, or a failed ROM-compatibility family
 * check, is a hard stop (S1.3) -- never silently treated as an ordinary
 * non-copy access. This never substitutes for the existing BAT/DR1/HTAB
 * permission walk (S1.1 gate 2): it only narrows which instructions may
 * attempt the canonical route at all; the route itself still decides
 * permission exactly as it does for every other canonical-DR1 caller. */
static inline void admit_or_stop(uint32 pc, uint32 opcode) {
	const bool family = RomCompatIsV0227() ||
		ns_opcode_test_v0227_data_mmu_scope_active();
	const NsNkCopyAccessAdmission match = NsNkCopyAccessClassify(pc, opcode, family);
	if (match.status == NsNkCopyAccessStatus::Rejected)
		stop("copy-family-opcode", nullptr, pc, opcode);
}

/*
 * S1.2/S1.3's little-endian exclusion, checked against a VariableWidth (lswx/
 * stswx) site's actual runtime MSR. width is deliberately NOT re-validated
 * against the 127-byte XER[25:31] ceiling here: this codebase's
 * execute_load_string/execute_store_string (the only callers that ever reach
 * a VariableWidth site) always invoke ppc_data_needs_canonical_dr1() one BYTE
 * at a time (width==1 per call, S1.2's own "TECHNICAL drift fix" section
 * confirms this is how the routine's own MRPriLSWX/MRPriSTSWX read the count
 * field) -- the total transfer count is bounded by XER's own 7-bit field at
 * decode time, before this function is ever called, not by anything visible
 * at this per-byte call site. Re-deriving a total-width check here would
 * require threading the whole-instruction NB count through this call, which
 * this task's scope decided against (see this namespace's "KNOWN, DISCLOSED
 * LIMITATIONS" doc comment) rather than add an unverifiable, always-trivially-
 * true per-byte substitute for it. Similarly, "partial vector commit" (a
 * composite crossing a page boundary, S1.2/S4) cannot fire at this per-byte
 * granularity by construction -- a single byte never crosses a 4 KiB page
 * boundary -- and is not re-checked here for the same reason. */
static inline void admit_variable_width_or_stop(uint32 pc, uint32 opcode, uint32 msr) {
	if (msr & 1u) /* MSR[LE], bit 31 in IBM order = value 1 -- S1.2's excluded domain */
		stop("little-endian-outside-domain", nullptr, pc, opcode);
}

/*
 * BLOCK-verdict fix (independent architecture review follow-up, 2026-09-06):
 * S1.2 already claimed the site table excludes any "copy whose destination
 * register set overlaps its own base/index registers", but nothing ever
 * checked it -- confirmed reachable, not merely hypothetical, by direct
 * decode of the pinned lswx opcode words (ns_nk_copy_access.h): all four
 * lswx sites share rD=8, rB=3 (one site, 0x500f4f0cu, additionally has
 * rA=7); the four stswx sites share rD=8, rB=4 (one site, 0x500f4f10u,
 * additionally has rA=7) -- the two families' index registers differ, so a
 * transfer of NB bytes touches ceil(NB/4) GPRs starting at rD, wrapping mod
 * 32, so NB==127 (the architectural ceiling, S1.2) touches all 32 registers
 * -- necessarily including rB (first touched at NB>=109 for the lswx sites'
 * rB=3, NB>=113 for the stswx sites' rB=4) and,
 * at the rA=7 site, rA itself (touched at NB>=125). execute_load_string's
 * own "same-PC retry recomputes every byte identically" argument
 * (ppc-execute.cpp's #1170 DISCLOSED GAP comment above execute_load_string)
 * is FALSE once such an overlap has actually happened: a fault partway
 * through the transfer leaves rA/rB already overwritten with loaded data,
 * so a same-PC retry's own RA::get()/operand_RB::get() would compute a
 * DIFFERENT effective address than the original fault used, not replay it.
 * execute_store_string never writes a GPR (no update-form VariableWidth
 * site is admitted -- every width==0 table entry's `update` field is
 * false, ns_nk_copy_access.h) and therefore cannot self-corrupt its own
 * address computation; this guard is load-only by construction, not by
 * omission -- do not add a symmetric store-side call believing one is
 * missing. Fail-closed: stop before committing a single byte rather than
 * let a partially-clobbered retry run. */
static inline void admit_variable_width_register_overlap_or_stop(
	uint32 pc, uint32 opcode, unsigned rd, unsigned ra, unsigned rb, int nb) {
	const int words = (nb + 3) / 4;
	for (int k = 0; k < words; ++k) {
		const unsigned touched = (rd + static_cast<unsigned>(k)) & 0x1fu;
		/* ra==0 in the X-form encoding means "no base register" (literal
		 * zero), never GPR r0 as a live operand -- RA::get() for these sites'
		 * template instantiation returns the constant 0, so a clobbered r0
		 * cannot corrupt the EA recomputation; only compare when ra!=0. */
		if ((ra != 0 && touched == ra) || touched == rb)
			stop("string-register-overlap", nullptr, pc, opcode);
	}
}

/*
 * S1.1 gate 2 corollary / S4 "unsupported aperture": the 57 sites are
 * admitted only for ordinary guest RAM (S1.2). This is checked in addition
 * to (never instead of) the existing canonical-route permission walk -- a
 * partial overlap with the ROM aperture or the published VM-shadow window
 * must hard-stop rather than fall through to a partial/ambiguous admission
 * (S1.2's "any EA that partially overlaps one of those apertures... is a
 * hard stop, not a partial admission"). Forge-data/emulator-low-mem partial
 * overlap is not independently re-derived here -- see this namespace's
 * doc-comment "KNOWN, DISCLOSED LIMITATIONS" above.
 */
static inline void reject_partial_aperture_or_stop(uint32 pc, uint32 opcode, uint32 ea,
                                                    uint32 width) {
	const uint64 lo = ea, hi = (uint64)ea + width;
	const uint64 rom_lo = ROMBase, rom_hi = (uint64)ROMBase + ROM_SIZE;
	const bool rom_full = lo >= rom_lo && hi <= rom_hi;
	const bool rom_none = hi <= rom_lo || lo >= rom_hi;
	if (!rom_full && !rom_none)
		stop("unsupported-aperture", nullptr, pc, opcode);
	if (ns_m18_vm_shadow_active_flag) {
		const uint64 shadow_lo = ns_m18_vm_shadow_geometry.ea;
		const uint64 shadow_hi = shadow_lo + ns_m18_vm_shadow_geometry.size;
		const bool shadow_full = lo >= shadow_lo && hi <= shadow_hi;
		const bool shadow_none = hi <= shadow_lo || lo >= shadow_hi;
		if (!shadow_full && !shadow_none)
			stop("unsupported-aperture", nullptr, pc, opcode);
	}
}

/*
 * S1.1 gate 2 / S2.1: called from PPC_CANONICAL_DR1_REQUIRE_COMPLETED's
 * FaultPrepared branch with an already-applied GuestDsiLiveDeliveryPlan --
 * `pc` is still the ORIGINAL faulting instruction's PC (the assignment to
 * the handler PC happens in the same macro, immediately after this call).
 * No-op for any PC that is not one of the 57 admitted sites AND not already
 * inside an open frame (an ordinary canonical-DR1 DSI elsewhere in the boot
 * is out of #1170's scope entirely). `r` must be the live CPU whose fault
 * this is (regs_ptr() at the call site).
 */
static inline void fault_applied(powerpc_registers *r, uint32 pc, uint32 opcode,
                                  uint32 access_ea, unsigned width,
                                  const newsheep::nkdr::internal::GuestDsiLiveDeliveryPlan &plan) {
	if (!NsNkCopyAccessRequested())
		return;
	Custody *existing = find(r);
	const bool site_match = NsNkCopyAccessClassify(
		pc, opcode, RomCompatIsV0227() || ns_opcode_test_v0227_data_mmu_scope_active())
		.status != NsNkCopyAccessStatus::NotTarget;
	const bool active = existing && existing->depth;
	if (!site_match && !active)
		return; /* an ordinary DSI unrelated to #1170's admitted sites */

	/* S3's no-synthetic-completion rule: everything below is read back from
	 * an already-applied plan or live register/MMU state, never authored. */
	if (plan.handler_pc() == 0 || plan.dsisr() == 0)
		stop("failed-handler-authentication", r, pc, opcode);

	Custody &s = *find(r, true);
	if (s.depth >= 4)
		stop_frame("nested-frame-cap", s, r, pc, opcode);

	newsheep::nkdr::internal::GuestDataMmuCpuSnapshot now;
	if (!newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&now))
		stop_frame("cpu-pml-mismatch", s, r, pc, opcode);

	/* The table selector this fault entered through is observed from the
	 * live SPRG3 relative to this custody's own kdp. BLOCK-verdict fix
	 * (independent architecture review, 2026-09-06): `kdp` here must always
	 * be freshly read from live CPU state (r->sprg[0]) -- this used to read
	 * `s.kdp` back for a nested frame (`s.depth ? s.kdp : r->sprg[0]`), which
	 * made the cross-check below (`s.kdp != kdp`) compare the frame's own
	 * stored value against itself, so it could never catch drift. The ROOT
	 * frame still establishes both owner_cookie and s.kdp for the whole
	 * chain (assigned below); every subsequent nested frame must observe the
	 * SAME live kdp the root captured (S2.1/S2.3's "keyed off sprg[3]-kdp"),
	 * and this fresh read is what actually lets the comparison detect a real
	 * mismatch instead of trivially agreeing with itself. */
	const uint32 kdp = r->sprg[0];
	const NsNkTableSelector table = current_table(r, kdp);
	if (!s.depth) {
		/* ROOT frame: first fault on this admitted access. */
		s.owner_cookie = now.owner_cookie;
		s.kdp = kdp;
		if (!NsNkCopyAccessIsRootTable(table))
			stop_frame("root-table-not-system-alternate", s, r, pc, opcode);
	} else {
		if (s.owner_cookie != now.owner_cookie || s.kdp != kdp)
			stop_frame("cpu-pml-mismatch", s, r, pc, opcode);
		/* C1 does not implement recovery inside an SC body, even when a
		 * coincidental MemRetry selector would otherwise admit that DSI. */
		if (s.frames[s.depth - 1].kind != NsNkFrameKind::Memory)
			stop_frame("dsi-inside-unsupported-sc", s, r, pc, opcode);
		if (table != NsNkTableSelector::MemRetry)
			stop_frame("nested-fault-failure", s, r, pc, opcode);
	}

	Frame &f = s.frames[s.depth];
	/* Keep the closed child's bound until its actual access completes. A new
	 * DSI at that retry cannot erase history by popping/reopening the frame. */
	const unsigned retries = f.pending_retry ? f.retries : 0;
	if (f.pending_retry && (f.origin.pc != pc || f.origin.opcode != opcode ||
	    f.origin.ea != access_ea || f.origin.width != width))
		stop_frame("retry-access-drift", s, r, pc, opcode);
	f = Frame{};
	f.retries = retries;
	f.scope_serial = now.scope_serial;
	f.kind = NsNkFrameKind::Memory;
	f.origin = Attempt{pc, opcode, access_ea, width, (plan.dsisr() & 0x02000000u) != 0};
	const unsigned ra = (opcode >> 16) & 31u, rb = (opcode >> 11) & 31u;
	f.operand_ra = ra ? r->gpr[ra] : 0;
	f.operand_rb = r->gpr[rb];
	f.operand_vr = r->vr[(opcode >> 21) & 31u];
	f.handler_pc = plan.handler_pc();
	f.dar = plan.dar();
	f.dsisr = plan.dsisr();
	f.srr0 = plan.srr0();
	f.srr1 = plan.srr1();
	f.have_fingerprint = newsheep::nkdr::guest_data_mmu_live_capture_htab_pte_fingerprint(
		plan.dar(), f.origin.write, &f.fault_fingerprint);
	++s.depth;

	if (NsNkCopyAccessTraceRequested())
		fprintf(stderr,
		        "[NK-COPY-ACCESS] fault-applied pc=%08x opcode=%08x depth=%u dar=%08x "
		        "dsisr=%08x handler_pc=%08x table=%s\n",
		        pc, opcode, s.depth, plan.dar(), plan.dsisr(), plan.handler_pc(),
		        table == NsNkTableSelector::System ? "System"
		        : table == NsNkTableSelector::Alternate ? "Alternate" : "MemRetry");
}

static inline bool active(powerpc_registers *r) {
	if (!NsNkCopyAccessRequested())
		return false;
	Custody *s = find(r);
	return s && (s->depth || s->frames[0].pending_retry);
}

static inline bool vector_operands_match(const Frame &f, const powerpc_registers *r) {
	const unsigned ra = (f.origin.opcode >> 16) & 31u, rb = (f.origin.opcode >> 11) & 31u;
	return NsNkCopyAccessVectorOperands(f.origin, f.operand_ra, f.operand_rb, &f.operand_vr,
		ra ? r->gpr[ra] : 0, r->gpr[rb], &r->vr[(f.origin.opcode >> 21) & 31u]);
}

static inline bool retry_authority(const Custody &s, const Frame &f, const powerpc_registers *r) {
	newsheep::nkdr::internal::GuestDataMmuCpuSnapshot now;
	const bool captured = newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&now);
	return NsNkCopyAccessRetryAuthority(captured,
		NsNkRetryAuthority{s.owner_cookie, f.scope_serial, s.kdp},
		NsNkRetryAuthority{now.owner_cookie, now.scope_serial, r->sprg[0]});
}

static inline void completed(powerpc_registers *r, uint32 pc, uint32 opcode, uint32 ea, unsigned width) {
	if (!NsNkCopyAccessRequested()) return;
	Custody *s = find(r);
	if (!s || s->depth >= 4) return;
	Frame &pending = s->frames[s->depth];
	if (!pending.pending_retry) return;
	// Only the successful operation validated before effects may retire custody.
	// A load has legitimately changed its destination VR by this point.
	const Attempt result{pc, opcode, ea, width, ((opcode >> 1) & 1023u) == 231u};
	if (!retry_authority(*s, pending, r) ||
	    !NsNkCopyAccessMayComplete(pending.pending_retry, pending.retry_validated,
	                              pending.validated_attempt, result))
		stop_frame("retry-completion-without-matching-validation", *s, r, pc, opcode);
	pending = Frame{};
	if (!s->depth) *s = Custody{};
}

static inline void retry_attempt(powerpc_registers *r, uint32 pc, uint32 opcode,
                                uint32 ea, unsigned width, bool write) {
	if (!NsNkCopyAccessRequested()) return;
	// Find by actual CPU pointer first: failed authentication must never skip a
	// pending obligation and allow the operand effect.
	Custody *s = find(r);
	if (!s || s->depth >= 4) return;
	Frame &f = s->frames[s->depth];
	if (!f.pending_retry) return;
	if (!retry_authority(*s, f, r))
		stop_frame("retry-attempt-owner-unavailable-or-drift", *s, r, pc, opcode);
	const Attempt actual{pc, opcode, ea, width, write};
	if (f.retry_validated || !NsNkCopyAccessSameAttempt(f.origin, actual) ||
	    !vector_operands_match(f, r))
		stop_frame("retry-attempt-drift", *s, r, pc, opcode);
	f.validated_attempt = actual;
	f.retry_validated = true;
}

/* Register only AFTER execute_syscall applies the real exception transition.
 * Guest GPR/SPRG effects belong to that transition/body and are never restored
 * from this record. This repairs diagnostic custody, not production delivery. */
static inline void syscall_applied(powerpc_registers *r, uint32 source_pc, uint32 opcode) {
	if (!NsNkCopyAccessRequested())
		return;
	Custody *sp = find(r);
	if (!sp) return;
	Custody &s = *sp;
	if (s.depth < 4 && !NsNkCopyAccessMayReplacePending(s.frames[s.depth].pending_retry))
		stop_frame("sc-would-overwrite-pending-retry", s, r, source_pc, opcode);
	if (!s.depth) return;
	newsheep::nkdr::internal::GuestDataMmuCpuSnapshot now;
	if (!newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&now) ||
	    now.owner_cookie != s.owner_cookie || r->sprg[0] != s.kdp)
		stop_frame("sc-owner-mismatch", s, r, source_pc, opcode);
	if (s.depth >= 4 || s.frames[s.depth - 1].kind != NsNkFrameKind::Memory)
		stop_frame("unsupported-sc-nesting", s, r, source_pc, opcode);
	if (!r->pc || (uint32)r->srr0 != source_pc + 4u)
		stop_frame("sc-transition-mismatch", s, r, source_pc, opcode);
	Frame &f = s.frames[s.depth];
	f = Frame{};
	f.kind = NsNkFrameKind::Syscall;
	f.sc = NsNkScExcursion{now.owner_cookie, r->sprg[0], s.depth + 1,
		source_pc, (uint32)r->pc, (uint32)r->srr0, (uint32)r->srr1, r->msr};
	++s.depth;
	if (NsNkCopyAccessTraceRequested())
		fprintf(stderr, "[NK-COPY-ACCESS] sc-applied source=%08x handler=%08x depth=%u srr0=%08x srr1=%08x msr=%08x\n",
			source_pc, f.sc.handler_pc, s.depth, f.sc.srr0, f.sc.srr1, f.sc.handler_msr);
}

/*
 * S2.1/S4: called from powerpc_cpu::execute_rfi() with the pre-commit
 * SRR0/SRR1 and the post-commit new_pc/new_msr ExcRfi() already computed.
 * Classifies this rfi as the outer completion (root frame closes) or a
 * nested-fault retry (a nested frame closes, control falls back into the
 * still-open outer completion) per NsNkCopyAccessClassifyClosure(), checks
 * S3's retry-without-mapping-production condition for a nested closure, and
 * pops exactly one frame on success. Any transition this cannot classify, or
 * whose corroborating landing PC does not match, is a hard stop (S4's
 * "unclassifiable closure" -- the direct fix for #1171's same-PC-only bug,
 * S0.1). No-op when custody is not active for this CPU. */
static inline void on_rfi(powerpc_registers *r, uint32 new_pc, uint32 new_msr) {
	if (!NsNkCopyAccessRequested())
		return;
	Custody *sp = find(r);
	if (!sp || !sp->depth)
		return;
	Custody &s = *sp;
	newsheep::nkdr::internal::GuestDataMmuCpuSnapshot now;
	if (!newsheep::nkdr::internal::guest_data_mmu_live_capture_cpu_snapshot(&now) ||
	    now.owner_cookie != s.owner_cookie || r->sprg[0] != s.kdp)
		stop_frame("rfi-owner-mismatch", s, r, new_pc, 0);
	const Frame &top = s.frames[s.depth - 1];
	if (top.kind == NsNkFrameKind::Syscall) {
		const NsNkScReturn result = NsNkCopyAccessScReturn(top.kind,
			s.depth > 1 ? s.frames[s.depth - 2].kind : NsNkFrameKind::Unknown,
			top.sc, now.owner_cookie, r->sprg[0], s.depth, new_pc, new_msr);
		if (result != NsNkScReturn::Match)
			stop_frame("sc-return-mismatch", s, r, new_pc, 0);
		const uint32 saved_msr = top.sc.srr1;
		--s.depth;
		if (NsNkCopyAccessTraceRequested())
			fprintf(stderr, "[NK-COPY-ACCESS] sc-rfi target=%08x depth=%u saved_msr=%08x msr=%08x pr_changed=%u\n",
				new_pc, s.depth, saved_msr, new_msr,
				((saved_msr ^ new_msr) & kNsNkCopyAccessMsrPR) != 0);
		return;
	}
	if (top.kind != NsNkFrameKind::Memory || s.frames[0].kind != NsNkFrameKind::Memory)
		stop_frame("unknown-frame-kind", s, r, new_pc, 0);
	/* NOTE: the table-selector check (S2.1/S4's "table-selector mismatch
	 * mid-chain") is deliberately NOT re-checked here at the rfi instant
	 * itself: S2.1's own text says the outer completion's rfi ("MRSecDone's
	 * rfi") "selects no further table at all -- it returns straight to guest
	 * code," so sprg[3]'s value at exactly this point is not a verified
	 * invariant this design can assert without risking a false stop on a
	 * legitimate completion. The check IS performed, safely, at
	 * fault_applied() above (both the root fault's System/Alternate
	 * requirement and every nested fault's MemRetry requirement) -- those are
	 * the well-evidenced observation points (S2.1/S9). Classification here
	 * relies instead on depth + the corroborating landing PC, per S2.1's own
	 * "checked after the table classification, as a corroborating signature,
	 * not used as the classifier itself." */
	Frame &deepest = s.frames[s.depth - 1];
	if (deepest.scope_serial != now.scope_serial)
		stop_frame("rfi-scope-drift", s, r, new_pc, 0);
	/* BLOCK-verdict fix: thread the ROOT frame's actually-captured DSISR
	 * (fault_applied() already stores it in Frame::dsisr, S3's "read back
	 * from an already-applied plan" contract) into the classifier so a
	 * depth==1 closure is judged against the real DSISR-bit switch (rev-4
	 * S9.3/S7 addendum), not a fixed origin_pc+4 assumption that would hard-
	 * stop on this emulator's ordinary VM-off TranslationMiss fault. */
	const NsNkClosureExpectation exp = NsNkCopyAccessClassifyClosure(
		s.depth, s.frames[0].origin.pc, s.frames[0].origin.opcode,
		s.frames[0].dsisr, deepest.srr0);
	if (exp.kind == NsNkClosureKind::Unclassifiable || new_pc != exp.expected_pc)
		stop_frame("unclassifiable-closure", s, r, new_pc, 0);

	const bool root_same_pc_retry = exp.kind == NsNkClosureKind::OuterCompletion &&
		s.depth == 1 && exp.expected_pc == s.frames[0].origin.pc;
	const bool retry = exp.kind == NsNkClosureKind::NestedRetry || root_same_pc_retry;
	/* Translation realms stay fixed; PR is guest-owned on a retry and is
	 * qualified against the proposed whole access below. Completed outer
	 * operations retain their existing context invariant. */
	const uint32 context_mask = retry ? (kNsNkCopyAccessMsrIR | kNsNkCopyAccessMsrDR)
	                                 : kNsNkCopyAccessMsrAuthMask;
	if ((new_msr ^ deepest.srr1) & context_mask)
		stop_frame("msr-context-mismatch", s, r, new_pc, 0);

	if (exp.kind == NsNkClosureKind::NestedRetry || root_same_pc_retry) {
		/* BLOCK-verdict fix (independent architecture review follow-up,
		 * 2026-09-06): the fingerprint-machinery failure paths (no "before"
		 * fingerprint captured at fault time, or the "after" capture failing
		 * now) are translated to IndeterminateFailure explicitly, NOT folded
		 * into the same value guest_data_mmu_live_htab_pte_mapping_changed()
		 * uses for a real, verified Changed result -- see
		 * NsNkFingerprintComparison's own doc comment in ns_nk_copy_access.h
		 * for why collapsing these was the actual bug. */
		using newsheep::nkdr::FingerprintComparisonResult;
		NsNkFingerprintComparison mapping;
		if (!deepest.have_fingerprint) {
			mapping = NsNkFingerprintComparison::IndeterminateFailure;
		} else {
			newsheep::nkdr::HtabPteFingerprint after;
			const bool captured = newsheep::nkdr::guest_data_mmu_live_capture_htab_pte_fingerprint(
				deepest.dar, deepest.origin.write, &after);
			if (!captured) {
				mapping = NsNkFingerprintComparison::IndeterminateFailure;
			} else {
				switch (newsheep::nkdr::guest_data_mmu_live_htab_pte_mapping_changed(
					deepest.fault_fingerprint, after)) {
				case FingerprintComparisonResult::Unchanged:
					mapping = NsNkFingerprintComparison::Unchanged;
					break;
				case FingerprintComparisonResult::Changed:
					mapping = NsNkFingerprintComparison::Changed;
					break;
				default:
					mapping = NsNkFingerprintComparison::IndeterminateFailure;
					break;
				}
			}
		}
		if (!NsNkCopyAccessVectorShape(deepest.origin))
			stop_frame("unsupported-nonvector-retry-identity", s, r, new_pc, 0);
		if (!vector_operands_match(deepest, r))
			stop_frame("retry-vector-operand-drift", s, r, new_pc, 0);
		const bool same_access = true; // qualified whole-vector identity above
		const auto access = newsheep::nkdr::guest_data_mmu_live_proposed_access(
			deepest.origin.ea, deepest.origin.width, deepest.origin.write, new_msr,
			s.owner_cookie);
		const bool permitted_backed = access == newsheep::nkdr::ProposedAccessStatus::Permitted;
		if (NsNkCopyAccessRetryRequiresStop(mapping, permitted_backed,
		    permitted_backed, same_access, deepest.retries))
			stop_frame("retry-not-permitted-backed-owned-or-bounded", s, r, new_pc, 0);
		++deepest.retries;
		deepest.pending_retry = true;
		if (NsNkCopyAccessTraceRequested())
			fprintf(stderr, "[NK-COPY-ACCESS] retry-qualified pc=%08x opcode=%08x ea=%08x width=%u write=%u proposed_msr=%08x mapping=%u retries=%u\n",
				deepest.origin.pc, deepest.origin.opcode, deepest.origin.ea,
				deepest.origin.width, deepest.origin.write, new_msr, unsigned(mapping), deepest.retries);
	}

	--s.depth;
	if (NsNkCopyAccessTraceRequested())
		fprintf(stderr,
		        "[NK-COPY-ACCESS] rfi-applied target=%08x depth=%u kind=%s msr=%08x\n",
		        new_pc, s.depth,
		        exp.kind == NsNkClosureKind::OuterCompletion ? "outer-completion" : "nested-retry",
		        new_msr);
	if (!s.depth && !root_same_pc_retry)
		*sp = Custody{}; /* completed root; a retry retains its bounded history */
}

} // namespace ns_nk_copy_access


bool ns_nk_copy_access_active(powerpc_registers *r) {
	return ns_nk_copy_access::active(r);
}

/* #2927 C4 stage 4: the RAM-target jump-cache stub (ppc-jit.cpp emit_ilk_ram_stub) enters a
 * validated block without passing through the dispatcher's ns_nk_copy_access_active() force, so
 * it must not exist in a process where that force can ever fire.  WHY (technical): active() is
 * false unless NsNkCopyAccessRequested(), a function-static latch of NS_M18_NK_COPY_ACCESS that is
 * the gate's ONLY arming input (no prefs, profile, preset or setenv in this tree writes that
 * variable).  This returns that very latch (the same static in this translation unit, not a
 * second getenv), so whichever caller resolves it first fixes the value the other one sees: the
 * JIT reading it at stub-lay time cannot disagree with a dispatcher that resolves it later.
 * Plain terms: if the copy-access fault chain is switched on at all, the stub is never laid.
 * Reading it has no side effect beyond resolving the latch early. */
extern "C" int ns_nk_copy_access_requested_latched(void) {
	return NsNkCopyAccessRequested() ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * #1366 E2 (default-OFF, read-only) -- NS_SHEEPMEM_DATA_CENSUS.
 *
 * THE UNMEASURED HALF.  #1358/#1366/#1369 are entirely about INSTRUCTION
 * fetches into SheepMem.  But SheepMem also holds data the guest dereferences:
 * SheepRoutineDescriptors, SheepVar/SheepArray temporaries, and XLM_ZERO_PAGE.
 * The data MMU classifies endpoints as RAM / ROM / MMIO only, so a SheepMem
 * physical address classifies as Unsupported, and under MSR[DR]=1 a
 * translation miss is delivered as an architectural DSI.  Whether that ever
 * HAPPENS has never been counted -- so a second, silent #1366 may exist on the
 * data side and nobody would know.  In plain terms: we know the guest cannot
 * FETCH from our invented region under VM; we have never checked whether it
 * can READ from it.
 *
 * The counter records calls reaching sheepmem_data_census_note inside the
 * admission predicate, including its ordinary unadmitted return. It is not
 * an all-memory-access or instruction-retirement census: special/fatal exits
 * can precede the note, and multiple/string instructions split accesses.
 * The outcome split is recorded separately at the canonical funnel below.
 *
 * MEASUREMENT LIMITS, stated up front:
 *  - Native AArch64 paths can bypass this predicate, including the canonical
 *    compiler's seven scalar fast forms. The diagnostic live-route switch is
 *    not equivalent to guest VM-on or production canonical admission. Neither
 *    VM-on nor VM-off totals establish a whole-guest coverage fraction.
 *  - Interpreted arena PPC handlers can reach this predicate before a later
 *    NATMEM_EMU access; native arena accesses are not covered. Backing-view
 *    identity alone does not determine observation-lane coverage.
 *  - See DIAGNOSTICS.md "Guest data-access observation lanes" for the current
 *    route map and the correction to E2's former complete-coverage inference.
 *  - The window is the DECLARED one, [ROM_BASE+ROM_AREA_SIZE, thunk_end):
 *    sig stack plus SheepMem.  It is read from the live platform globals, not
 *    from layout arithmetic repeated here.
 * ------------------------------------------------------------------------- */
extern "C" uint32 ns_sheepmem_window_base;
extern "C" uint32 ns_sheepmem_window_size;

static ns_instrument::Arming s_sheepmem_data_arm(
	"NS_SHEEPMEM_DATA_CENSUS",
	"an interpreter load/store reaches ppc_data_needs_canonical_dr1 (i.e. the "
	"PPC interpreter executes at least one data instruction)");
/* Hits are SheepMem-window data accesses; the witness is every data access the
 * same call site saw.  A zero SheepMem count with a zero witness would be a
 * dead instrument, not a finding -- Measure refuses to let the two be
 * confused. */
static ns_instrument::Measure s_sheepmem_data_measure(
	"NS_SHEEPMEM_DATA_CENSUS", "data accesses whose EA lies in the emulator's "
	"declared sig-stack+SheepMem window",
	"data accesses observed at this call site");
static uint64_t s_sheepmem_data_read, s_sheepmem_data_write;
static uint64_t s_sheepmem_data_admitted;      /* canonical route taken */
static uint64_t s_sheepmem_outcome[8];         /* by GuestDsiLiveOutcomeStatus */
static uint32_t s_sheepmem_first_ea, s_sheepmem_first_pc;
static uint32_t s_sheepmem_first_fault_ea, s_sheepmem_first_fault_pc;

static bool sheepmem_data_census_requested(void)
{
	static int requested = -1;
	if (requested < 0) {
		const char *value = getenv("NS_SHEEPMEM_DATA_CENSUS");
		requested = value && strcmp(value, "1") == 0 ? 1 : 0;
		s_sheepmem_data_arm.request(requested != 0);
		if (!requested)
			s_sheepmem_data_arm.emit(stderr);
	}
	return requested != 0;
}

static inline bool sheepmem_window_contains(uint32 ea, uint32 width)
{
	if (!ns_sheepmem_window_size)
		return false;
	const uint64_t lo = ns_sheepmem_window_base;
	const uint64_t hi = lo + ns_sheepmem_window_size;
	return (uint64_t)ea >= lo && (uint64_t)ea + width <= hi;
}

static void sheepmem_data_census_report(void)
{
	if (!sheepmem_data_census_requested())
		return;
	s_sheepmem_data_arm.emit(stderr);
	char line[512];
	s_sheepmem_data_measure.render(line, sizeof line,
	                               "[SHEEPMEM-DATA] window accesses");
	fprintf(stderr, "%s\n", line);
	/* Slot order is GuestDsiLiveOutcomeStatus's own (guest_dsi_live.h):
	 * 0 Invalid, 1 PreflightRejected, 2 Completed, 3 FaultPrepared,
	 * 4 TransactionRejected, 5 TransactionFatal, 6 PostTransactionFatal. */
	fprintf(stderr, "[SHEEPMEM-DATA] window=%08x..%08x read=%llu write=%llu "
	        "admitted_canonical=%llu invalid=%llu preflight_rejected=%llu "
	        "completed=%llu fault_prepared=%llu transaction_rejected=%llu "
	        "transaction_fatal=%llu post_fatal=%llu first ea=%08x pc=%08x "
	        "first_fault ea=%08x pc=%08x\n",
	        (unsigned)ns_sheepmem_window_base,
	        (unsigned)(ns_sheepmem_window_base + ns_sheepmem_window_size),
	        (unsigned long long)s_sheepmem_data_read,
	        (unsigned long long)s_sheepmem_data_write,
	        (unsigned long long)s_sheepmem_data_admitted,
	        (unsigned long long)s_sheepmem_outcome[0],
	        (unsigned long long)s_sheepmem_outcome[1],
	        (unsigned long long)s_sheepmem_outcome[2],
	        (unsigned long long)s_sheepmem_outcome[3],
	        (unsigned long long)s_sheepmem_outcome[4],
	        (unsigned long long)s_sheepmem_outcome[5],
	        (unsigned long long)s_sheepmem_outcome[6],
	        s_sheepmem_first_ea, s_sheepmem_first_pc,
	        s_sheepmem_first_fault_ea, s_sheepmem_first_fault_pc);
	fflush(stderr);
}

static inline void sheepmem_data_census_note(uint32 instruction_pc, uint32 ea,
	                                         uint32 width, bool write,
	                                         bool admitted)
{
	if (!sheepmem_data_census_requested())
		return;
	static bool registered;
	if (!registered) {
		registered = true;
		s_sheepmem_data_arm.arm();
		NSExitDumpRegisterNamed("sheepmem_data_census_report",
		                        sheepmem_data_census_report);
	}
	s_sheepmem_data_measure.witnessed();
	if (!sheepmem_window_contains(ea, width))
		return;
	s_sheepmem_data_measure.hit();
	if (write) ++s_sheepmem_data_write; else ++s_sheepmem_data_read;
	if (admitted)
		++s_sheepmem_data_admitted;
	if (!s_sheepmem_first_ea) {
		s_sheepmem_first_ea = ea;
		s_sheepmem_first_pc = instruction_pc;
		fprintf(stderr, "[SHEEPMEM-DATA] first window access pc=%08x ea=%08x "
		        "width=%u write=%u admitted_canonical=%u\n",
		        instruction_pc, ea, width, write ? 1u : 0u, admitted ? 1u : 0u);
		fflush(stderr);
	}
}

/* #1603 NS_M18_ARENA_PAST_RAM_FAULT (DEFAULT ON since #1883; =0 is a temporary opt-out; table
 * and review pointer in ns_apr_ext_bound.h): narrow past-RAM fault for arena data.
 *
 * WHAT. A post-publish arena DR=1 data operand wholly inside the guest VM's logical
 * extension [RAM end, VMGlobals logical end) walks the HTAB instead of reading the EMU view
 * (see VmDataRealmRequest::arena_fault_past_ram), so a miss becomes the architectural DSI.
 * WHY (technical). The ROM $FE07 handler probes the faulting DAR with `lbz r4,0(r3)` (arena
 * 0x6806e3f8) and relies on that probe MISSING translation. Served from NATMEM_EMU it read the
 * 64 KiB zero slop past RAM, returned, and the guest retried its dcbz forever (#1603 md1 DSI
 * storm; runtime-confirmed by the slop-guard arm tR).
 * WHY (plain). A safety margin past the end of RAM answered a question the guest needed to
 * fault on, so the guest's own pager was never asked for the page.
 *
 * COST WHEN ON. Every post-publish arena operand pays three compares; one past RAM pays the
 * extension compare plus a BAT-only identity recompute, and a rerouted one takes the canonical
 * slow path (HTAB walk). COST WHEN OFF: one cached int compare per classified data access.
 *
 * WHAT IT DOES NOT MEASURE OR COVER. Receipt counts only rerouted and BAT-covered operands,
 * not every past-RAM access; it is not a census (the count-mode census and the probe/exception
 * delivery witnesses from #1609 are instruments and ship separately). Interpreter classifier
 * only: legacy-JIT inline arena accesses are not seen (they do not run post-publish). DR=0,
 * BAT-covered operands, spans straddling RAM end or the extension end, the rest of
 * [RAM end, ROM) above the latched bound are left on their route.  Which field supplies that
 * bound is selectable (#1653 NS_M18_APR_EXT_BOUND); a VM extension that SHRINKS after the latch
 * is refused, not followed.
 * ⚠ NARROWED 2026-09-17 (#1653): an earlier revision named a "file-mapped window" as the
 * thing up there that keeps its flat route.  Narrow reading only: the range IS file-mapped
 * (CFM containers load through the File Mapping API).  What is WITHDRAWN is that the window
 * has a RUN-INVARIANT EXTENT -- 0x3fef9000 is the top of logical space and 0x3f8c2 is merely
 * where that run's CFM containers began -- and with it the inference that being file-mapped
 * entitles a range to a flat route.  It does not: serving it flat is ledger row
 * 1151-NO-PAGEIN-SYNTHESIS (CLOSED: FALSE as the cause of the #859 park, TRUE as a standing
 * defect), because an access that cannot fault never tells the guest a page is absent.
 * The exit line prints whenever the gate was
 * consulted, armed or not, so "no reroute" is a printed count, never a missing line (#1605).
 * Expected zero: on a gate-off arm rerouted=0 is by construction, not a measurement. */
static int s_arena_past_ram_fault_armed = -1;
/* #1883: where each resolved value came from (default|env|default-unrecognised-env). */
static const char *s_apr_gate_source = "unresolved";
static const char *s_apr_floor_source = "unresolved";
static uint64_t s_arena_past_ram_fault_rerouted, s_arena_past_ram_fault_bat_covered;
static uint64_t s_apr_extension_unavailable;

/* Big-endian 32-bit read of guest logical address `ea` through the EMU view.  Only valid
 * while ram_base == 0 (the callers check). */
static inline uint32_t ns_apr_emu_be32(uint32_t ea)
{
	const uint8_t *p = (const uint8_t *)(uintptr_t)(ns_m18_natmem_emu_base + ea);
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* The extension end, latched from the guest's own VM globals.  Two selectable sources; the
 * default is bound=logical (#1883 Z6).  bound=configured reproduces the pre-#1653 behaviour
 * byte for byte and is kept only as a temporary opt-out (see ns_apr_ext_bound_mode).
 *
 * bound=configured (OPT-OUT, NS_M18_APR_EXT_BOUND=configured; #1603 as shipped and the
 * default until #1883 Z6): VMGlobals+0x00.  ptch 420 reads `(a4)` with
 * a4 = VMGlobals at its page-sum compare +0x7a92, and the md1 dumps on the #1603 arm read
 * +0x00 = 0x10900 pages, +0x1c = 0xfc00 physical pages -- the zone MemoryMgr was building
 * over [0x10000000, 0x10900000) when the storm began.  +0x04 holds the same number in bytes
 * and is the cross-check.
 *
 * bound=logical (#1653; DEFAULT since #1883 Z6, previously opt-in via
 * NS_M18_APR_EXT_BOUND=logical): VMGlobals+0x17c, the 68k
 * VM Manager's top of logical space, cross-checked against KDP+0x6a8 VMLogicalPages.
 * WHY (technical).  The defect in one sentence: WE BOUNDED ON `configured` PAGES WHERE THE
 * GUEST'S `logical` PAGES WERE REQUIRED.  +0x00 is the CONFIGURED page count -- how much
 * backing store the guest set up -- not the end of the guest's address space.  Measured
 * offline in
 * /Users/Shared/macemu/dumps/i1653-dumpfix-20260917/T3-ram-at-exit.bin (VERIFIED, re-walked
 * 2026-09-17): VMGlobals [$0B78] = 0x0026dc80, +0x00 = 0x00010900 (265 MiB of backing store),
 * +0x04 = 0x10900000, +0x17c = 0x0003fef9, KDP+0x6a8 VMLogicalPages = 0x0003ff00,
 * KDP+0x6b4 VMMaxVirtualPages = 0x0005fffe.  The #1653 host SIGSEGV EA 0x3f8c2b30 lies in
 * [0x10900000, 0x3fef9000) -- inside the guest's declared logical space but above the latched
 * bound -- and the fault-time HTAB (SDR1 = 0x0fe0001f) holds a VALID PTE for it
 * (VSID 0x300000 -> RPN 0x087fc000, R=1).  Corroboration already in the tree:
 * docs/newworld-boot/addresses.tsv:547, where the NK page-array bit-set run starts at
 * configured_pages 0x10900 and ends 7 pages short of VMLogicalPages 0x3ff00.
 * WHY (plain).  We were treating "how much swap file the guest configured" as "where the
 * guest's addresses stop", so every address above the swap size was served flat out of host
 * memory even when the guest had a perfectly good page-table entry for it.
 *
 * WHAT THIS PREDICATE DOES NOT ESTABLISH.  That the rerouted EA is mapped -- it is a numeric
 * range test, nothing more; a miss inside the range is still a DSI, which is the point.  It
 * does not establish that the guest's logical space is CONTIGUOUS from RAM end to the bound,
 * nor that anything in [configured_pages, logical end) is backed.  It is not evidence that
 * the #1653 fault is a flat-serving fault: that is what the paired arm measures.
 *
 * WHAT IT DOES NOT COVER (fail closed -- no reroute, counted as extension_unavailable):
 * [$0B78] not yet a RAM pointer (0 or a negative OSErr high word); a VMGlobals block in
 * the packed band or the published shadow window (their EMU view is not the guest's);
 * RAMBase != 0 (logical pages are counted from 0); an end not in (RAM end, ROM]; in
 * bound=logical, a cross-check that CONTRADICTS the primary (see below). */
#include "ns_apr_ext_bound.h"   /* #1653: the pure re-validation decision + its default cadence */

static uint32_t s_apr_ext_end;
static const char *s_apr_ext_reason = "never-consulted";

/* #1653 bound selector.  logical = 1 (DEFAULT since #1883 Z6), configured = 0 (opt-out,
 * pre-#1653).  s_apr_ext_bound_source records whether the value came from the default or
 * from the env, so both the arm-time and the exit receipts say which. */
static int s_apr_ext_bound = -1;
static const char *s_apr_ext_bound_source = "unread";
static uint32_t s_apr_ext_primary_pages;   /* the page count the latch came from */
static uint32_t s_apr_ext_recheck;         /* countdown to the next re-validation */
static uint64_t s_apr_ext_relatched, s_apr_ext_shrank;
static uint64_t s_apr_ext_refused_shrink, s_apr_ext_refused_range;  /* #1653 breakdown */
static uint64_t s_apr_ext_revalidations;   /* times the decision was actually asked for */
/* Re-validation cadence.  s_apr_ext_end is consulted only for operands already known to be
 * past RAM end, so one decrement there is not on any hot path.
 *
 * NS_M18_APR_EXT_RECHECK (default NS_APR_EXT_RECHECK_PERIOD_DEFAULT = 65536) exists because the
 * shipped cadence made the path UNREACHABLE on the only arm that has ever run it: #1658's measured
 * T arm made ~10,360 consults against a 65,536 countdown, so `relatched=0 relatch_refused=0` was a
 * statement about arithmetic, not about the guest.  A diagnostic arm that wants to EXERCISE the
 * re-validation sets this low (e.g. 256) and reads `revalidations=` in the exit line to confirm the
 * path ran.  WHAT SETTING IT DOES NOT DO: it does not make the arm comparable to a default-cadence
 * control -- it changes how often the guest's field is re-read, which is a different experiment.
 * Leave it unset on any decision pair.  0 and unparseable values fall back to the default rather
 * than disabling re-validation, because "0" most plausibly means "off" to a reader and an off
 * switch here would silently restore the latch-once bug under a name that looks like a cadence. */
#define NS_APR_EXT_RECHECK_PERIOD ns_apr_ext_recheck_period()
static uint32_t s_apr_ext_period;
static inline uint32_t ns_apr_ext_recheck_period(void)
{
	if (__builtin_expect(s_apr_ext_period == 0, 0)) {
		const char *e = getenv("NS_M18_APR_EXT_RECHECK");   /* cached in the static (#1634) */
		unsigned long v = (e && *e) ? strtoul(e, NULL, 0) : 0;
		s_apr_ext_period = (v >= 1 && v <= 0xffffffffull) ? (uint32_t)v
		                                                  : NS_APR_EXT_RECHECK_PERIOD_DEFAULT;
		if (e && *e)
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXT-RECHECK period=%u consults "
			        "[NS_M18_APR_EXT_RECHECK='%s'%s] (bound=logical only; NOT for a decision "
			        "pair) (#1653)\n", s_apr_ext_period, e,
			        s_apr_ext_period == NS_APR_EXT_RECHECK_PERIOD_DEFAULT && v != NS_APR_EXT_RECHECK_PERIOD_DEFAULT
			        ? " unparseable/0: using the default" : "");
	}
	return s_apr_ext_period;
}

/* #1883 Z6: bound=logical is the DEFAULT; NS_M18_APR_EXT_BOUND=configured is a temporary
 * opt-out.
 * WHY (technical): bound=configured is the #1653 wrong-field defect -- VMGlobals+0x00 is the
 * guest's CONFIGURED (backing-store) page count, not the end of its LOGICAL address space
 * (VMGlobals+0x17c), so every arena operand in [configured end, logical end) was served flat
 * even where the guest's HTAB held a valid PTE (ledger 1653-CONFIGURED-PAGES-IS-NOT-LOGICAL-
 * SPACE; `configured` died at ordinal 290,836 in 2/2 on the VM-on recipe arm, #1883).
 * WHY (plain): the old default treated "how big is the swap file" as "where do the guest's
 * addresses stop", which is simply the wrong number.
 * WHY THE OPT-OUT IS RETAINED (temporarily): it is the only way to reproduce a pre-flip run on
 * a post-flip binary, e.g. to re-score a historical control.  It is not a supported
 * configuration and should be removed once no open comparison needs it.
 * SCOPE, deliberately unchanged: the selector is consulted for BEHAVIOUR only by
 * ns_apr_extension_end(), which is reached only with NS_M18_ARENA_PAST_RAM_FAULT on (default
 * ON since #1883) AND the NewWorld VM shadow published.  Without the publish -- every VM-off
 * and OldWorld profile in the tree -- this selector changes the two receipt lines and nothing
 * else.  Do not read this default as "the past-RAM reroute runs everywhere"; it does not.
 * An unrecognised value falls back to the DEFAULT (logical), loudly: a typo must not
 * silently re-arm the known-wrong bound. */
static inline int ns_apr_ext_bound_mode(void)
{
	if (__builtin_expect(s_apr_ext_bound < 0, 0)) {
		/* getenv is cached in the static -- #1634: an uncached getenv on a per-access path
		 * cost 66% of the CPU thread. */
		const char *e = getenv("NS_M18_APR_EXT_BOUND");
		if (!e || !*e) {
			s_apr_ext_bound = 1;
			s_apr_ext_bound_source = "default";
		} else if (strcmp(e, "logical") == 0) {
			s_apr_ext_bound = 1;
			s_apr_ext_bound_source = "env";
		} else if (strcmp(e, "configured") == 0) {
			s_apr_ext_bound = 0;
			s_apr_ext_bound_source = "env";
		} else {
			s_apr_ext_bound = 1;
			s_apr_ext_bound_source = "default-unrecognised-env";
		}
		/* The word after EXT-BOUND is the effective value (existing recipe greps key on
		 * `EXT-BOUND logical`); source= says where it came from. */
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXT-BOUND %s source=%s%s%s%s%s (#1653)\n",
		        s_apr_ext_bound ? "logical: extension ends at VMGlobals+0x17c, cross-checked "
		                          "against KDP+0x6a8 VMLogicalPages"
		                        : "configured (OPT-OUT, retained temporarily): extension ends "
		                          "at VMGlobals+0x00 << 12, the CONFIGURED page count, which "
		                          "is not the guest's logical extent -- the #1653 wrong-field "
		                          "bound",
		        s_apr_ext_bound_source,
		        e ? " [NS_M18_APR_EXT_BOUND='" : "", e ? e : "", e ? "']" : "",
		        strcmp(s_apr_ext_bound_source, "default-unrecognised-env") == 0
		            ? " (unrecognised; expected logical or configured -- using the default)"
		            : "");
		fflush(stderr);
	}
	return s_apr_ext_bound;
}

/* KDP+0x6a8 VMLogicalPages, read through the LIVE SDR1-derived kernel-data page.  The base
 * formula is the NK's own Init.s relation and is owned by ns_nk_live_kdp_base() in
 * SheepShaver/src/include/nk_kdp.h: KDP = (SDR1 & 0xffff0000) - 0x2000.  It is repeated here
 * rather than included because nk_kdp.h pulls in MachineFrontierGate, which this CPU-core TU
 * must not depend on; if that formula ever changes, it changes in both places.
 * Returns 0 when SDR1 has no HTAB yet or the KDP is not inside RAM -- i.e. "unavailable",
 * never a guess.  This tells us nothing about whether the KDP fields are INITIALISED; a zero
 * VMLogicalPages is reported as unavailable for exactly that reason. */
static uint32_t ns_apr_kdp_logical_pages(uint32_t ram_size, uint32_t *out_max_virtual)
{
	if (out_max_virtual) *out_max_virtual = 0;
	const uint32_t htab = pml_live_get_sdr1() & 0xffff0000u;
	if (htab < 0x2000u) return 0;
	const uint32_t kdp = htab - 0x2000u;
	if ((uint64_t)kdp + 0x6b8u > (uint64_t)ram_size) return 0;
	const uint32_t pages = ns_apr_emu_be32(kdp + 0x6a8u);
	if (pages == 0) return 0;
	if (out_max_virtual) *out_max_virtual = ns_apr_emu_be32(kdp + 0x6b4u);
	return pages;
}

/* #1621 T14: NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0 (DEFAULT ON since #1883, =0 opts out;
 * only takes effect while NS_M18_ARENA_PAST_RAM_FAULT is on; ns_apr_floor_effective).  Ported from diag/1621-t14-bank0-floor a194fbbc5 for #1621
 * Option 1 (main had only #1609's RAM-end floor).  Lowers the reroute floor from RAM end to the
 * top of the usable extent the glue publishes to the NK (NKSystemInfo Bank0Start+Bank0Size,
 * the value logged as `[NW-TRAMP] ... Bank0=[00000000..+0fc00000)`).
 * WHY (technical): NK_MEM_CARVE withholds [Bank0 top, RAM end) from the NK's free-page
 * list; the NK uses those frames for its own HTAB (SDR1=0fe0001f) and KDP, and no guest PTE
 * maps a PA there.  A post-publish arena DR=1 operand with a logical EA in that band is
 * therefore never identity, yet the classifier serves it flat from the EMU view, i.e. onto
 * the NK's HTAB frames.  #1621 W1 measured exactly that: arena interpreter PCs wrote the
 * 68k [$378] ring link to logical 0fffbd40 = the HTAB PTE slot the NK later reused in sel 7.
 * With the floor lowered the band takes #1609's route (CANONICAL_SLOW -> HTAB walk -> DSI on
 * a miss), which is what a real Mac's MMU would do.
 * WHY (plain): the guest was writing its own list data straight over the kernel's page
 * table because we pretended its virtual address was the physical RAM of the same number.
 * ⛔ #1882 CORRECTION (ledger 1151-WILD-BLR, ROOT paragraph): the "Bank0 the glue
 * publishes to the NK" is our forge NKSystemInfo, which the live NanoKernel does not read on
 * the real-Trampoline path, so NK_MEM_CARVE does not set the NK's free-page list.  The live
 * NK computes its own usable top (0x0fa23000 at 256 MiB on v02.27, below this floor) from the
 * Trampoline's bank table, with its HTAB at 0x0fe00000.  So this floor is our constant
 * (RAMSize - 4 MiB), not the NK's carve boundary.  The W1 measurement stands (0fffbd40 is an
 * HTAB frame, above the live logical top).  What this correction does NOT establish: that no
 * guest PTE maps a PA in [floor, RAM end); that was argued from the forge table, not measured.
 * LIMITS (do not widen without a new arm):
 *   - #1665: since NS_NW_NK_CONSISTENT_TOP went default on, ns_nk_usable_top is 0x0fa23000
 *     at 256 MiB (the live NK's own top), not 0x0fc00000, so this VM-on floor moved down by
 *     0x1dd000; that VM-on consequence is UNMEASURED (=0 restores the old floor);
 *   - the floor is ns_nk_usable_top, set by the glue when it publishes NKSystemInfo; until
 *     it is set (or if it is not in [RAMBase, RAM end)) the floor stays RAM end and the
 *     line `FLOOR unavailable` prints once; latched once, a later bank rewrite is not seen;
 *   - interpreter lane only, post-publish arena PCs, DR=1, not BAT-covered, span wholly in
 *     [floor, RAM end) or [floor, extension end) -- a span straddling the floor keeps its
 *     EMU route;
 *   - earlier classifier apertures (IRP, forge, lowmem, published shadow) still win;
 *   - logical pages the guest VM remaps BELOW the floor are NOT covered;
 *   - it is NOT a faithful MMU for arena data; it only removes one numeric band from the
 *     flat logical=physical assumption.  Alone it only moves the fault: the NK MemRetry leaf
 *     re-executes the access flat and resumes at pc+4 (W2a), which NS_MEMRETRY_TOKEN_ROUTE
 *     addresses. */
extern "C" { uint32_t ns_nk_usable_top = 0; }
static int s_apr_floor_req = -1;          /* -1 unread, 0 RAM end, 1 bank0 */
static uint32_t s_apr_floor_latched;      /* 0 until latched */
static uint64_t s_apr_band_dr1, s_apr_band_rerouted, s_apr_band_bat_covered;
static uint64_t s_apr_floor_unavailable;
static uint64_t ns_dsi_band_now_ms(void);
static inline uint32_t ns_apr_floor(uint32_t ram_base, uint32_t ram_size)
{
	if (__builtin_expect(s_apr_floor_req <= 0, 1)) return 0;
	if (__builtin_expect(s_apr_floor_latched != 0, 1)) return s_apr_floor_latched;
	const uint32_t top = ns_nk_usable_top;
	if (top != 0 && top >= ram_base && (uint64_t)top < (uint64_t)ram_base + ram_size) {
		s_apr_floor_latched = top;
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] FLOOR latched floor=%08x source=NKSystemInfo "
		        "Bank0Start+Bank0Size ram=[%08x,%08x) band=[%08x,%08x) t_ms=%llu (#1621 T14)\n",
		        top, ram_base, ram_base + ram_size, top, ram_base + ram_size,
		        (unsigned long long)ns_dsi_band_now_ms());
		fflush(stderr);
		return top;
	}
	if (s_apr_floor_unavailable++ == 0) {
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] FLOOR unavailable ns_nk_usable_top=%08x "
		        "ram=[%08x,+%08x) (floor stays RAM end until it is published)\n",
		        top, ram_base, ram_size);
		fflush(stderr);
	}
	return 0;
}
/* Re-validate an already-latched bound.  WHY (technical): the #1603 bound came from
 * VMGlobals+0x00, a configured size that every dump showed stable to exit, so latch-once was
 * adequate.  A LOGICAL extent is likelier to grow -- the 68k VM Manager can raise its top of
 * logical space while the boot runs -- so bound=logical re-reads its source on a cadence.
 * WHY (plain): if the guest's address space gets bigger later, a bound frozen at boot would
 * quietly go back to serving the new part flat, which is the exact bug this change fixes.
 * DELIBERATE LIMIT -- GROW ONLY.  A shrink is recorded and REFUSED, not followed: operands in
 * the retired range have already been rerouted and faulted this boot, and narrowing the bound
 * mid-run would put those same addresses back on the flat route, i.e. make the emulator's
 * answer for one address depend on when it was asked.  Do not widen this to follow shrinks
 * without an arm that measures a shrink actually happening. */
static void ns_apr_ext_revalidate(uint32_t ram_size, uint32_t rom_base, uint32_t vmg)
{
	s_apr_ext_recheck = NS_APR_EXT_RECHECK_PERIOD;
	++s_apr_ext_revalidations;
	const uint32_t now = ns_apr_emu_be32(vmg + (s_apr_ext_bound ? 0x17cu : 0x00u));
	/* The rule itself lives in ns_apr_ext_bound.h so that all four outcomes are exercised
	 * offline by test_ns_apr_ext_bound -- this site owns only WHEN to ask and what to print. */
	const struct ns_apr_ext_decision d =
		ns_apr_ext_decide(s_apr_ext_primary_pages, now, ram_size, rom_base);
	switch (d.action) {
	case NS_APR_EXT_UNCHANGED:
		return;
	case NS_APR_EXT_REFUSE_SHRINK:
		++s_apr_ext_shrank;
		if (s_apr_ext_refused_shrink++ == 0) {
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION SHRANK pages %08x -> %08x "
			        "(REFUSED: the latch is grow-only; extension stays [%08x,%08x)) (#1653)\n",
			        s_apr_ext_primary_pages, now, ram_size, s_apr_ext_end);
			fflush(stderr);
		}
		return;
	case NS_APR_EXT_REFUSE_RANGE:
		++s_apr_ext_shrank;
		if (s_apr_ext_refused_range++ == 0) {
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION GREW out of range pages %08x -> "
			        "%08x (REFUSED; extension stays [%08x,%08x)) (#1653)\n",
			        s_apr_ext_primary_pages, now, ram_size, s_apr_ext_end);
			fflush(stderr);
		}
		return;
	default:
		break;
	}
	fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION RELATCHED pages %08x -> %08x "
	        "extension=[%08x,%08x) -> [%08x,%08x) (#1653)\n",
	        s_apr_ext_primary_pages, now, ram_size, s_apr_ext_end, ram_size, d.new_end);
	fflush(stderr);
	s_apr_ext_primary_pages = now;
	s_apr_ext_end = d.new_end;
	++s_apr_ext_relatched;
}

static uint32_t s_apr_ext_vmg;   /* the VMGlobals pointer the latch came from */
static uint32_t ns_apr_extension_end(uint32_t ram_base, uint32_t ram_size, uint32_t rom_base)
{
	if (__builtin_expect(s_apr_ext_end != 0, 1)) {
		/* Re-validation is bound=logical only, so the configured opt-out stays byte-for-byte
		 * the pre-#1653 latch-once and a C/T pair differs in exactly one thing. */
		if (__builtin_expect(s_apr_ext_bound == 1 && --s_apr_ext_recheck == 0, 0))
			ns_apr_ext_revalidate(ram_size, rom_base, s_apr_ext_vmg);
		return s_apr_ext_end;
	}
	const int bound = ns_apr_ext_bound_mode();
	const char *why = NULL;
	uint32_t vmg = 0, pages = 0;
	if (!ns_m18_natmem_emu_base) why = "emu-view-absent";
	else if (ram_base != 0) why = "ram-base-nonzero";
	else {
		vmg = ns_apr_emu_be32(0x0b78u);
		const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
		/* The span that must be inside guest RAM and outside the remapped windows.  It is
		 * the range we actually read: 0x20 for bound=configured (unchanged from #1603),
		 * 0x200 for bound=logical because +0x17c is read as well.  Keeping the configured
		 * opt-out at 0x20 means it cannot refuse where the pre-#1653 gate latched. */
		const uint32_t need = ns_apr_ext_bound_mode() ? 0x200u : 0x20u;
		if (vmg < 0x4000u || (vmg & 1u) || (uint64_t)vmg + need > ram_size)
			why = "vmglobals-not-a-ram-pointer";
		else if (NsVmPackedAmbiguityOverlaps(ram_base, ram_size, vmg, need) ||
		         (g.size && vmg < g.ea + g.size && (uint64_t)vmg + need > g.ea))
			why = "vmglobals-in-remapped-band";
		else {
			const uint32_t configured = ns_apr_emu_be32(vmg);
			const uint32_t phys = ns_apr_emu_be32(vmg + 0x1cu);
			const uint32_t bytes = ns_apr_emu_be32(vmg + 0x04u);
			/* +0x17c is only read when the 0x200 span was validated above; in
			 * bound=configured the validated span is 0x20, so it is reported as 0
			 * rather than read out of bounds. */
			const uint32_t vm_top = ((uint64_t)vmg + 0x200u <= ram_size)
				? ns_apr_emu_be32(vmg + 0x17cu) : 0u;
			uint32_t kdp_max = 0;
			const uint32_t kdp_pages = ns_apr_kdp_logical_pages(ram_size, &kdp_max);
			pages = bound ? vm_top : configured;
			const uint64_t end = (uint64_t)pages << 12;
			/* The cross-check.  bound=configured compares VMGlobals+0x04, the same number
			 * in bytes (that is what the pre-#1653 line called "consistent").  bound=logical
			 * compares the NK's own VMLogicalPages: the invariant is an ORDERING, not
			 * equality -- the 68k VM Manager's top of logical space must not exceed the
			 * kernel's logical page count.  On the measured arm they differ by 7 pages
			 * (0x3fef9 vs 0x3ff00), which is why equality would be the wrong test. */
			const char *xcheck;
			if (!bound)
				xcheck = (bytes == (uint32_t)end) ? "consistent" : "MISMATCH";
			else if (kdp_pages == 0) xcheck = "unavailable";
			else if (pages <= kdp_pages) xcheck = "consistent";
			else xcheck = "MISMATCH";
			if (end <= ram_size || end > rom_base) why = "logical-end-out-of-range";
			/* Fail closed on a contradiction: if the guest's two accounts of its own
			 * logical space disagree in the impossible direction we do not pick a winner.
			 * An "unavailable" cross-check (no SDR1 yet, KDP outside RAM, field still zero)
			 * is NOT a contradiction and does not refuse -- it is printed and moved past. */
			else if (bound && strcmp(xcheck, "MISMATCH") == 0)
				why = "logical-cross-check-contradicts";
			else {
				s_apr_ext_end = (uint32_t)end;
				s_apr_ext_vmg = vmg;
				s_apr_ext_primary_pages = pages;
				s_apr_ext_recheck = NS_APR_EXT_RECHECK_PERIOD;
				s_apr_ext_reason = "latched";
				fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION latched bound=%s "
				        "vmglobals=%08x configured_pages=%08x physical_pages=%08x "
				        "bytes_field=%08x vm_top_pages=%08x kdp_logical_pages=%08x "
				        "kdp_max_virtual_pages=%08x cross_check=%s extension=[%08x,%08x) "
				        "(#1653)\n", bound ? "logical" : "configured", vmg, configured, phys,
				        bytes, vm_top, kdp_pages, kdp_max, xcheck, ram_size, s_apr_ext_end);
				fflush(stderr);
				return s_apr_ext_end;
			}
			/* Same rate limit as the unavailable line below (first refusal, then only on a
			 * change of reason), so a gate consulted millions of times prints twice. */
			if (s_apr_extension_unavailable == 0 || s_apr_ext_reason != why)
				fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION refused bound=%s reason=%s "
				        "configured_pages=%08x vm_top_pages=%08x kdp_logical_pages=%08x "
				        "cross_check=%s (#1653)\n", bound ? "logical" : "configured", why,
				        configured, vm_top, kdp_pages, xcheck);
		}
	}
	if (s_apr_extension_unavailable++ == 0 || s_apr_ext_reason != why)
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] EXTENSION unavailable reason=%s vmglobals=%08x "
		        "pages=%08x (no reroute while unavailable)\n", why, vmg, pages);
	s_apr_ext_reason = why;
	return 0;
}

static void ns_arena_past_ram_fault_report(void)
{
	/* #1883: source= / floor= / floor_source= are appended AFTER the historical fields so an
	 * existing `armed=1 rerouted=` grep keeps matching. */
	fprintf(stderr, "[ARENA-PAST-RAM-FAULT] armed=%d rerouted=%llu bat_covered=%llu "
	        "extension_unavailable=%llu extension_end=%08x extension_state=%s "
	        "source=%s floor=%s floor_source=%s "
	        "(rerouted = arena DR=1 operands in the VM extension sent to the HTAB walk; "
	        "not a census of past-RAM accesses)\n",
	        s_arena_past_ram_fault_armed > 0 ? 1 : 0,
	        (unsigned long long)s_arena_past_ram_fault_rerouted,
	        (unsigned long long)s_arena_past_ram_fault_bat_covered,
	        (unsigned long long)s_apr_extension_unavailable,
	        s_apr_ext_end, s_apr_ext_reason, s_apr_gate_source,
	        s_apr_floor_req == 1 ? "bank0" : "ram-end", s_apr_floor_source);
	/* #1653: printed in BOTH arms, armed or not, so "bound=configured, relatched=0" is a
	 * measured statement and not a missing line (#1605). */
	/* #1653: `revalidations` is the DENOMINATOR.  Without it, relatched=0 is ambiguous between
	 * "asked and the bound never moved" and "never asked" -- and on every run to date it was the
	 * latter (period 65,536 vs ~10,360 consults).  A zero relatch count with revalidations=0 has
	 * ABSTAINED, not passed; only revalidations>0 makes the other three fields a measurement. */
	/* period=0 is not a cadence of zero: it means the cadence was never consulted, which is the
	 * normal state under bound=configured, where re-validation does not run at all. */
	fprintf(stderr, "[ARENA-PAST-RAM-FAULT] ext_bound=%s ext_bound_source=%s primary_pages=%08x "
	        "period=%u revalidations=%llu relatched=%llu relatch_refused=%llu (shrink=%llu "
	        "range=%llu) (bound=logical reads VMGlobals+0x17c, the guest's LOGICAL pages; "
	        "bound=configured reads VMGlobals+0x00, its CONFIGURED pages, which bound the wrong "
	        "thing) (#1653)\n",
	        s_apr_ext_bound == 1 ? "logical" : (s_apr_ext_bound == 0 ? "configured" : "unread"),
	        s_apr_ext_bound_source, s_apr_ext_primary_pages, s_apr_ext_period,
	        (unsigned long long)s_apr_ext_revalidations,
	        (unsigned long long)s_apr_ext_relatched,
	        (unsigned long long)s_apr_ext_shrank,
	        (unsigned long long)s_apr_ext_refused_shrink,
	        (unsigned long long)s_apr_ext_refused_range);
	if (s_apr_floor_req == 1)
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] floor=bank0 latched=%08x band_dr1[floor,RAM end)=%llu "
		        "band_rerouted=%llu band_bat_covered=%llu floor_unavailable_consults=%llu "
		        "(band counts are separate from rerouted= above, which counts only past RAM end)\n",
		        s_apr_floor_latched, (unsigned long long)s_apr_band_dr1,
		        (unsigned long long)s_apr_band_rerouted, (unsigned long long)s_apr_band_bat_covered,
		        (unsigned long long)s_apr_floor_unavailable);
	fflush(stderr);
}
static inline bool ns_arena_past_ram_fault_armed(void)
{
	if (__builtin_expect(s_arena_past_ram_fault_armed < 0, 0)) {
		/* #1883: both envs are DEFAULT ON (=0 opts out); the resolution table, the why and what
		 * a default does NOT establish are in ns_apr_ext_bound.h (ns_default_on_parse).  Short
		 * form: resolving ON reroutes nothing unless the NewWorld VM shadow is published, so a
		 * VM-off, OldWorld or paravirtual boot changes only these receipt lines.  The ARMED /
		 * OFF / "ARMED floor=bank0" grep keys are unchanged; source= says where the value came
		 * from, and the exit line repeats both. */
		const char *e = getenv("NS_M18_ARENA_PAST_RAM_FAULT");
		s_arena_past_ram_fault_armed = ns_apr_gate_parse(e, &s_apr_gate_source);
		if (s_arena_past_ram_fault_armed)
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] ARMED: post-publish arena DR=1 operands "
			        "in the guest VM extension walk the HTAB (#1603) source=%s%s%s%s\n",
			        s_apr_gate_source, e && *e ? " [NS_M18_ARENA_PAST_RAM_FAULT='" : "",
			        e && *e ? e : "", e && *e ? "']" : "");
		else
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] OFF (OPT-OUT, retained temporarily) source=%s "
			        "[NS_M18_ARENA_PAST_RAM_FAULT='0']: past-RAM and band operands keep the flat "
			        "EMU route (#1603, #1883)\n", s_apr_gate_source);
		const char *fe = getenv("NS_M18_ARENA_PAST_RAM_FAULT_FLOOR");
		const int floor_own = ns_apr_floor_parse(fe, &s_apr_floor_source);
		s_apr_floor_req = (s_arena_past_ram_fault_armed == 1 && floor_own) ? 1 : 0;
		if (s_apr_floor_req == 1)
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] ARMED floor=bank0: reroute floor lowered from "
			        "RAM end to the published Bank0 top (value printed at FLOOR latched; "
			        "ns_nk_usable_top now=%08x) (#1621 T14) source=%s%s%s%s\n", ns_nk_usable_top,
			        s_apr_floor_source, fe && *fe ? " [NS_M18_ARENA_PAST_RAM_FAULT_FLOOR='" : "",
			        fe && *fe ? fe : "", fe && *fe ? "']" : "");
		else
			fprintf(stderr, "[ARENA-PAST-RAM-FAULT] floor NOT armed (%s; floor source=%s); "
			        "floor=RAM end\n",
			        floor_own ? "NS_M18_ARENA_PAST_RAM_FAULT is off, and the floor only modifies it"
			                  : "NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=0, OPT-OUT retained temporarily",
			        s_apr_floor_source);
		/* #1653: resolve and print the bound selector here so the receipt is in the boot log
		 * on both arms, whether or not the extension is ever consulted. */
		ns_apr_ext_bound_mode();
		NSExitDumpRegisterNamed("arena_past_ram_fault_report", ns_arena_past_ram_fault_report);
	}
	return s_arena_past_ram_fault_armed == 1;
}
static void ns_arena_past_ram_fault_note(uint32_t pc, uint32_t ea, uint32_t width,
                                         uint32_t msr, bool bat_covered)
{
	if (bat_covered) { ++s_arena_past_ram_fault_bat_covered; return; }
	if (s_arena_past_ram_fault_rerouted++ < 8)
		fprintf(stderr, "[ARENA-PAST-RAM-FAULT] reroute#%llu pc=%08x ea=%08x w=%u msr=%08x\n",
		        (unsigned long long)s_arena_past_ram_fault_rerouted, pc, ea, width, msr);
}

/* ---- #1653 A1: the realm-split boot receipt ([REALM-SPLIT], passive, always on) -----------
 *
 * WHY (technical). Every current argument about how much of the arena is still served flat
 * leans on one 2026-09-03 figure -- FALSIFICATION-LEDGER row 1151-MISSING-EDGE-IS-THE-WALL,
 * "9.4M of 10.1M rerouted arena spans are claimed by LOGICAL_DIRECT/EMU_DIRECT before the
 * walk" -- and the tree carried no way to re-measure it on a boot. The only realm counter
 * that existed, ns_canonical_scalar_realm_counts (ppc-jit.cpp), is read exclusively by the
 * INSTRUCTION-MMU-RAW test fixture in sheepshaver_glue.cpp, and the interpreter classifier --
 * the lane that actually serves post-publish arena PCs -- was not counted at all.
 * WHY (plain). We kept arguing about a percentage nobody could recompute.
 *
 * WHAT IS COUNTED. One increment per VmDataRealmClassify verdict taken in this lane, read
 * AFTER the #1621 Option 1 token override, so it records the route actually taken rather
 * than the classifier's first answer. Two partitions:
 *   all[]        every access this lane admitted and classified;
 *   arena_dr1[]  the population the question is about -- shadow published AND an arena
 *                instruction PC AND MSR[DR]=1.
 *
 * WHAT IT DOES NOT ESTABLISH. It is a census of CLASSIFIER VERDICTS, not of guest memory
 * accesses. An access that returns early above (not admitted) is never classified and is
 * absent here; so is anything served by the legacy JIT or by the ijit scalar realm, which
 * keeps its own counters and -- because it never sets request.arena_context -- has no arena
 * population at all. Absence from this receipt is UNCOUNTED, not zero. It also says nothing
 * about how many BYTES or PAGES each verdict covers: these are per-access tallies.
 *
 * NON-PERTURBING BY CONSTRUCTION. Two unconditional array increments on a path that has just
 * run the whole classifier; no branch on an env var, no formatting, no logging, no allocation
 * in the hot path. All output happens once, at exit. Keep it that way: an instrument that
 * costs time on this path changes the guest (HOW-WE-WORK, "instruments can change guest
 * timing"), and this receipt is meant to be safe to leave armed on a decision pair.
 * Deliberately NOT gated behind an env var, because a default-off census would reproduce the
 * exact failure it exists to fix -- an unprinted reading read as a zero.
 */
static uint64_t s_realm_split_all[NS_VM_DATA_REALM_KINDS];
static uint64_t s_realm_split_arena_dr1[NS_VM_DATA_REALM_KINDS];
#if defined(__aarch64__)
extern "C" volatile uint64_t ns_canonical_scalar_realm_counts[NS_VM_DATA_REALM_KINDS]; /* ppc-jit.cpp */
#endif

/* #1685: an unsupported RAM geometry must decline the Core99-only packed
 * policy.  This opt-in receipt proves that a run actually reached that choice;
 * READY or the absence of a FATAL cannot.  It observes the post-override realm
 * and never changes routing. */
static int s_packed_geometry_trace_armed = -1;
static uint64_t s_packed_geometry_candidates;
static uint64_t s_packed_geometry_numeric_overlap;
static uint64_t s_packed_geometry_supported;
static uint64_t s_packed_geometry_guard_declined;
static uint64_t s_packed_geometry_guard_declined_realms[NS_VM_DATA_REALM_KINDS];
static uint64_t s_packed_geometry_realms[NS_VM_DATA_REALM_KINDS];
static uint64_t s_packed_geometry_overlap_realms[NS_VM_DATA_REALM_KINDS];
static uint32_t s_packed_geometry_overlap_ram_base;
static uint32_t s_packed_geometry_overlap_ram_size;
static bool s_packed_geometry_overlap_geometry_set;
static bool s_packed_geometry_overlap_geometry_mixed;
/* A SIGTERM drain runs its atexit handlers on a different thread while the CPU
 * can still retire guest accesses.  A successful report must exclude writers,
 * not merely compare two sequence values: a stale-even sequence can miss a
 * concurrent writer.  The lock serializes every complete observation; a busy
 * live CPU yields an explicit non-measurement instead of a torn aggregate. */
static NsObserverSnapshotLock s_packed_geometry_trace_lock = { false };

struct NsPackedGeometryTraceSnapshot {
	uint64_t candidates;
	uint64_t numeric_overlap;
	uint64_t supported;
	uint64_t guard_declined;
	uint64_t guard_declined_realms[NS_VM_DATA_REALM_KINDS];
	uint64_t realms[NS_VM_DATA_REALM_KINDS];
	uint64_t overlap_realms[NS_VM_DATA_REALM_KINDS];
	uint32_t overlap_ram_base;
	uint32_t overlap_ram_size;
	bool overlap_geometry_set;
	bool overlap_geometry_mixed;
};

static bool ns_packed_geometry_trace_snapshot(NsPackedGeometryTraceSnapshot *out)
{
	/* A normal Quit has already called exit_emul_ppc() before atexit, so this
	 * acquires immediately there.  A term drain gets only a bounded attempt: the
	 * report is evidence, never a reason to stall destructive teardown. */
	if (!s_packed_geometry_trace_lock.reader_lock_bounded(64))
		return false;
	out->candidates = s_packed_geometry_candidates;
	out->numeric_overlap = s_packed_geometry_numeric_overlap;
	out->supported = s_packed_geometry_supported;
	out->guard_declined = s_packed_geometry_guard_declined;
	out->overlap_ram_base = s_packed_geometry_overlap_ram_base;
	out->overlap_ram_size = s_packed_geometry_overlap_ram_size;
	out->overlap_geometry_set = s_packed_geometry_overlap_geometry_set;
	out->overlap_geometry_mixed = s_packed_geometry_overlap_geometry_mixed;
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i) {
		out->guard_declined_realms[i] = s_packed_geometry_guard_declined_realms[i];
		out->realms[i] = s_packed_geometry_realms[i];
		out->overlap_realms[i] = s_packed_geometry_overlap_realms[i];
	}
	s_packed_geometry_trace_lock.unlock();
	return true;
}

static void ns_packed_geometry_trace_report(void)
{
	static const char *const names[NS_VM_DATA_REALM_KINDS] = NS_VM_DATA_REALM_NAMES;
	NsPackedGeometryTraceSnapshot snapshot = {};
	if (!ns_packed_geometry_trace_snapshot(&snapshot)) {
		fprintf(stderr, "[PACKED-GEOMETRY] snapshot=UNMEASURED-LIVE-CPU "
		        "(writer did not quiesce between 64 bounded reads; no counts printed)\n");
		return;
	}
	fprintf(stderr, "[PACKED-GEOMETRY] candidates=%llu numeric_overlap=%llu supported=%llu "
	        "(candidate=arena DR=1 packed-policy classifier access; numeric_overlap is "
	        "the legacy interval before its geometry guard)\n",
	        (unsigned long long)snapshot.candidates,
	        (unsigned long long)snapshot.numeric_overlap,
	        (unsigned long long)snapshot.supported);
	fprintf(stderr, "[PACKED-GEOMETRY] guard_declined=%llu (exact classifier decision for "
	        "a legacy numeric overlap; earlier apertures are excluded)\n",
	        (unsigned long long)snapshot.guard_declined);
	if (snapshot.overlap_geometry_set && !snapshot.overlap_geometry_mixed)
		fprintf(stderr, "[PACKED-GEOMETRY] numeric-overlap-geometry ram_base=%#x ram_size=%#x\n",
		        snapshot.overlap_ram_base, snapshot.overlap_ram_size);
	else if (snapshot.overlap_geometry_mixed)
		fprintf(stderr, "[PACKED-GEOMETRY] numeric-overlap-geometry=MIXED\n");
	else
		fprintf(stderr, "[PACKED-GEOMETRY] numeric-overlap-geometry=UNPRINTED\n");
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
		fprintf(stderr, "[PACKED-GEOMETRY] realm=%s count=%llu\n", names[i],
		        (unsigned long long)snapshot.realms[i]);
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
		fprintf(stderr, "[PACKED-GEOMETRY] numeric-overlap-realm=%s count=%llu\n", names[i],
		        (unsigned long long)snapshot.overlap_realms[i]);
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
		fprintf(stderr, "[PACKED-GEOMETRY] guard-declined-realm=%s count=%llu\n", names[i],
		        (unsigned long long)snapshot.guard_declined_realms[i]);
}

static inline void ns_packed_geometry_trace_note(const VmDataRealmRequest &r,
	                                                const VmDataRealmResult &result,
	                                                VmDataRealmKind final_realm)
{
	const VmDataRealmKind realm = final_realm;
	if (__builtin_expect(s_packed_geometry_trace_armed < 0, 0)) {
		const char *trace = getenv("NS_M18_PACKED_GEOMETRY_TRACE");
		s_packed_geometry_trace_armed = trace && !strcmp(trace, "1") ? 1 : 0;
		if (s_packed_geometry_trace_armed)
			NSExitDumpRegisterNamed("packed_geometry_trace", ns_packed_geometry_trace_report);
	}
	/* The packed-policy branch runs before ordinary BAT-identity fallback.  Do
	 * not filter identity spans here: doing so turns exactly those accesses
	 * into a false zero even though result says the classifier consulted the
	 * policy.  The result flag is the branch witness; early semantic apertures
	 * still return with it clear and remain deliberately outside this receipt. */
	if (!s_packed_geometry_trace_armed || !r.arena_context ||
	    (r.msr & 0x10u) == 0 || !result.packed_policy_consulted)
		return;
	/* This lock is observer-only and runs only after the explicit trace opt-in.
	 * It serializes every complete observation, including a future non-CPU
	 * writer, so the reporter never has to infer a coherent aggregate. */
	s_packed_geometry_trace_lock.writer_lock();
	++s_packed_geometry_candidates;
	const uint64_t end = (uint64_t)r.ea + r.width;
	if (end > NS_VM_PACKED_AMBIGUITY_LO && r.ea < NS_VM_PACKED_AMBIGUITY_HI) {
		++s_packed_geometry_numeric_overlap;
		if (!s_packed_geometry_overlap_geometry_set) {
			s_packed_geometry_overlap_ram_base = r.ram_base;
			s_packed_geometry_overlap_ram_size = r.ram_size;
			s_packed_geometry_overlap_geometry_set = true;
		} else if (s_packed_geometry_overlap_ram_base != r.ram_base ||
		           s_packed_geometry_overlap_ram_size != r.ram_size)
			s_packed_geometry_overlap_geometry_mixed = true;
		if ((unsigned)realm < NS_VM_DATA_REALM_KINDS)
			++s_packed_geometry_overlap_realms[(unsigned)realm];
	}
	if (NsVmPackedAmbiguityBandAppliesTo(r.ram_base, r.ram_size))
		++s_packed_geometry_supported;
	if (result.packed_policy_consulted && !result.packed_policy_applies &&
	    end > NS_VM_PACKED_AMBIGUITY_LO && r.ea < NS_VM_PACKED_AMBIGUITY_HI &&
	    (unsigned)realm < NS_VM_DATA_REALM_KINDS) {
		++s_packed_geometry_guard_declined;
		++s_packed_geometry_guard_declined_realms[(unsigned)realm];
	}
	if ((unsigned)realm < NS_VM_DATA_REALM_KINDS)
		++s_packed_geometry_realms[(unsigned)realm];
	s_packed_geometry_trace_lock.unlock();
}

static void ns_realm_split_print_row(const char *lane, const uint64_t *counts)
{
	static const char *const names[NS_VM_DATA_REALM_KINDS] = NS_VM_DATA_REALM_NAMES;
	uint64_t total = 0;
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
		total += counts[i];
	fprintf(stderr, "[REALM-SPLIT] %-18s total=%llu\n", lane, (unsigned long long)total);
	for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
		fprintf(stderr, "[REALM-SPLIT] %-18s %-15s %20llu %8.4f%%\n",
		        lane, names[i], (unsigned long long)counts[i],
		        total ? 100.0 * (double)counts[i] / (double)total : 0.0);
}

static void ns_realm_split_report(void)
{
	fprintf(stderr, "[REALM-SPLIT] BEGIN (#1653 A1) -- per-ACCESS classifier verdicts, not "
	        "bytes, not pages; accesses that never reach a classifier are UNCOUNTED, not 0\n");
	ns_realm_split_print_row("interp-all", s_realm_split_all);
	ns_realm_split_print_row("interp-arena-dr1", s_realm_split_arena_dr1);
#if defined(__aarch64__)
	{
		uint64_t jit[NS_VM_DATA_REALM_KINDS];
		for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
			jit[i] = ns_canonical_scalar_realm_counts[i];
		ns_realm_split_print_row("ijit-scalar", jit);
	}
#else
	fprintf(stderr, "[REALM-SPLIT] ijit-scalar UNMEASURED (not an A64 build)\n");
#endif
	/* THE fork's number, printed explicitly so nobody has to recompute it from the rows:
	 * of the arena DR=1 accesses this lane classified, the share still answered by a FLAT
	 * host view (EMU_DIRECT, LOGICAL_DIRECT, NATMEM_DIRECT) rather than by the
	 * architectural translation (CANONICAL_SLOW). A zero denominator prints NO-DENOMINATOR,
	 * never 0.00% -- an empty domain has abstained, it has not passed. */
	{
		uint64_t tot = 0, flat = 0;
		for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i)
			tot += s_realm_split_arena_dr1[i];
		flat = s_realm_split_arena_dr1[VM_DATA_EMU_DIRECT] +
		       s_realm_split_arena_dr1[VM_DATA_LOGICAL_DIRECT] +
		       s_realm_split_arena_dr1[VM_DATA_NATMEM_DIRECT];
		if (tot == 0)
			fprintf(stderr, "[REALM-SPLIT] FLAT-SHARE arena_dr1 NO-DENOMINATOR "
			        "(0 arena DR=1 accesses classified in this lane; NOT a 0%% flat share)\n");
		else
			fprintf(stderr, "[REALM-SPLIT] FLAT-SHARE arena_dr1 flat=%llu of %llu = %.4f%% "
			        "(flat = EMU+LOGICAL+NATMEM direct; walked = CANONICAL_SLOW %llu = %.4f%%)\n",
			        (unsigned long long)flat, (unsigned long long)tot,
			        100.0 * (double)flat / (double)tot,
			        (unsigned long long)s_realm_split_arena_dr1[VM_DATA_CANONICAL_SLOW],
			        100.0 * (double)s_realm_split_arena_dr1[VM_DATA_CANONICAL_SLOW] / (double)tot);
	}
	/* #2041: the IRP-alias collateral route.  Unpublished means the route was never
	 * live in this run (alias not widened), so its counts are not a measured zero. */
	{
		const NsVmAliasCollateral c = ns_m18_irp_collateral;
		if (c.hi <= c.lo)
			fprintf(stderr, "[ALIAS-SUBPAGE] COLLATERAL-ROUTE UNPUBLISHED (no widened "
			        "IRP alias in this run; NOT a count of 0)\n");
		else
			fprintf(stderr, "[ALIAS-SUBPAGE] COLLATERAL-ROUTE collateral=[%08x,%08x)-[%08x,%08x) "
			        "interp=%llu ijit=%llu (non-arena operands served from NATMEM; arena "
			        "and legacy-JIT accesses are not counted here)\n",
			        c.lo, c.hi, c.req_lo, c.req_hi,
			        (unsigned long long)ns_m18_irp_collateral_routes[0],
			        (unsigned long long)ns_m18_irp_collateral_routes[1]);
	}
	fprintf(stderr, "[REALM-SPLIT] END\n");
	fflush(stderr);
}

/* Registered lazily on the first classified access rather than from a static constructor:
 * static-init ordering has silently dropped receipts here before. One predictable branch. */
static inline void ns_realm_split_note(VmDataRealmKind realm, bool arena_dr1)
{
	static bool registered = false;
	if (__builtin_expect(!registered, 0)) {
		registered = true;
		NSExitDumpRegisterNamed("realm_split_report", ns_realm_split_report);
	}
	if ((unsigned)realm < (unsigned)NS_VM_DATA_REALM_KINDS) {
		++s_realm_split_all[(unsigned)realm];
		if (arena_dr1)
			++s_realm_split_arena_dr1[(unsigned)realm];
	}
}

/* ===========================================================================
 * #1621 FLAT-vs-ARCHITECTURAL DISAGREEMENT CENSUS -- NS_M18_FLATMAP_CENSUS.
 * DEFAULT OFF.  OBSERVER ONLY.  Design: dumps/i1621-census-design-20260919.
 *
 * ⛔ THE HEADLINE IS REVERSED FROM THE DESIGN DOC.  The design said "a real zero
 * would be a major result".  IT WOULD NOT.  This census was already built once
 * (NS_ARENA_IDENTITY_CENSUS, branch diag/1621-arena-identity-census @ 203f33f25, NOT on
 * main) and run on 2026-09-17 (dumps/i1621-census-20260917/T12/boot.log): of 1,014,432
 * sampled post-publish arena DR=1 operands, `translated` (= BLIND-REMAP) was 0 and
 * `miss` (= BOTH-BLIND) was 100%.  So BLIND-REMAP = 0 with BOTH-BLIND carrying the mass
 * is the PRE-REGISTERED NULL here, not a discovery.  Suspected mechanism: V=P serving
 * never takes a DSI, so the NK is never asked to insert a PTE, so the HTAB has no entry,
 * so the walk answers "no mapping" -- which cannot separate "would be identity" from
 * "would be translated".  Read PREREGISTRATION.md in the design dump before quoting any
 * number out of this instrument.
 *
 * WHAT IT ANSWERS.  [REALM-SPLIT]'s FLAT-SHARE says ~98.6% of post-publish arena
 * DR=1 accesses are answered by a flat host view rather than by the architectural
 * translation.  That one number FOLDS TOGETHER two facts that mean opposite things:
 *   - the architecture names a DIFFERENT physical page and we ignored it
 *     (BLIND-REMAP -- the #1621 class, e.g. #1691's buf=102d5e00 pa=089a2e00), and
 *   - there is NO architectural mapping at all, so serving flat is not "ignoring
 *     the NK map" (BOTH-BLIND -- there is no map to ignore).
 * A percentage cannot separate them.  Crossing pml_live_consult_ea() (which returns
 * the EA unchanged for BOTH a miss and an identity mapping -- ambiguous) against
 * pml_live_translate_arch_data() (which reports a miss AS a miss) can, and yields
 * six classes.  Adjudicating BLIND-REMAP vs BOTH-BLIND is what HANDOFF §4 action #1
 * has been blocked on.
 *
 * ⛔ IT MAY WALK; IT NEVER SERVES AND NEVER FAULTS.  It takes `realm` BY VALUE,
 * returns void, and writes only the file-statics below.  The call site is the LAST
 * statement before `return realm == VM_DATA_CANONICAL_SLOW`, after every override,
 * and `realm` is not reassigned afterwards -- so this observer is STRUCTURALLY
 * incapable of changing a serving decision or of raising an exception.
 *
 * ⛔ pml_live_translate_arch_data() IS EVIDENCE, NOT AUTHORITY.  Read its contract
 * comment at its definition in machine/paged_mmu_live.cpp: it consults NO PP bits and
 * mutates NO PTE R/C.  Its ONLY licensed use is exactly this -- a diagnostic
 * cross-check taken AFTER a decision.  Nothing here may grow into a serving route:
 * routing a BLIND-REMAP EA through it is precisely what that contract forbids, so a
 * BLIND-REMAP row names a CANDIDATE, never a licensed fix.
 *   That comment scopes the sanction to ONE named refusal ("and it is all this function
 *   is for"), and a continuous per-page census stretches it, so the stretch is argued
 *   rather than assumed: every hazard the comment names is a hazard of USING the PA --
 *   serving a read through a wrong PP, leaving a written page Changed=0.  This code
 *   never dereferences the PA, never passes it to a caller and never lets it reach the
 *   `realm` the function returns; it compares it to an address and increments a counter.
 *   What it does add is FREQUENCY, and frequency is answered by the budget, the page
 *   dedup and the measured est_overhead_ms below, not by a promise.
 *
 * NOT REDUNDANT WITH THE 2026-09-17 RUN, for three reasons a reviewer will ask about:
 * that arm BOMBed at ~88 s and never reached a Finder, so its population is PRE-SETTLE
 * while this window opens at ~360 s; it was restricted to EA in [0, RAMSize), which put
 * the 0x102d5e00 positive control OUTSIDE it by construction; and it sampled 1-in-64
 * rather than deduping by page, so a rare disagreeing page could be missed outright.
 *
 * COST.  Default OFF: one static load and a predicted-not-taken branch (the env is
 * read ONCE, from the constructor below -- #1634 measured an uncached getenv at 66%
 * of this thread's CPU, so there is no getenv anywhere on this path).  ON: a counter
 * bump and a 32 KB direct-mapped (page, mutation_generation) probe per access, and a
 * walk only for a page not yet classified under the current generation.  The clock is
 * sampled once per 4096 notes, never per access.  The instrument MEASURES its own
 * walk cost (see est_overhead_ms) instead of asserting it.  The reference point is the
 * 194 ns/walk this codebase's own live walker MEASURED on 2026-09-17, not the design
 * doc's ~400 ns, which was derived from instruction counts and never profiled.
 *
 * WHAT IT CANNOT ESTABLISH (state these with any reading):
 *  - Candidates, not bugs: a BLIND-REMAP page whose architectural PA happens to hold
 *    the same bytes is benign.  It compares ADDRESSES, not contents.
 *  - Blind to PP bits and to R/C, by the contract above.
 *  - ONE LANE ONLY: this interpreter predicate.  JIT and ijit accesses are UNCOUNTED,
 *    not zero.
 *  - PAGE-GRANULAR: a class is recorded once per (page, generation), so it cannot be
 *    weighted by access count and must NOT be set beside the 98.6% figure.
 *  - The arena_dr1/flat splits are attributed to the access that FIRST witnessed a
 *    (page, generation), not to every access to that page.
 *  - est_overhead_ms covers the WALK only; the per-access filter probe is not in it.
 * ------------------------------------------------------------------------- */
enum NsFmcClass {
	NS_FMC_AGREE_IDENTITY = 0,  /* consult = ea, arch ok  = ea   : genuine V=P (the mass) */
	NS_FMC_BLIND_REMAP,         /* consult = ea, arch ok != ea   : ⭐ the #1621 class      */
	NS_FMC_BOTH_BLIND,          /* consult = ea, arch MISS       : no mapping exists      */
	NS_FMC_AGREE_XLATE,         /* consult != ea, arch ok = c    : positive control       */
	NS_FMC_CONFLICT,            /* consult != ea, arch ok != c   : ⛔ new defect shape     */
	NS_FMC_RESOLVE_NO_ARCH,     /* consult != ea, arch MISS      : ⛔ new defect shape     */
	NS_FMC_CLASSES
};
static const char *const ns_fmc_class_name[NS_FMC_CLASSES] = {
	"AGREE-IDENTITY", "BLIND-REMAP", "BOTH-BLIND",
	"AGREE-XLATE", "CONFLICT", "RESOLVE-NO-ARCH"
};
/* Only these three are worth a row; AGREE-* and BOTH-BLIND are counted, not listed. */
static inline bool ns_fmc_class_is_interesting(int k)
{
	return k == NS_FMC_BLIND_REMAP || k == NS_FMC_CONFLICT || k == NS_FMC_RESOLVE_NO_ARCH;
}

/* The known positive: #1691's ExtFS icon buffer, measured BLIND-REMAP (consult=ea,
 * arch ok, PA 0x089a2e00) on three dumps.  Classified once, INSIDE the window the
 * claim covers -- a control that is non-zero only somewhere else in the run has
 * certified a wrong zero before. */
enum { NS_FMC_SELFTEST_EA = 0x102d5e00u };

enum { NS_FMC_TAGS = 4096, NS_FMC_ROW_MAX = 256 };

static ns_instrument::Arming s_fmc_arm(
	"NS_M18_FLATMAP_CENSUS",
	"an interpreter load/store reaches ppc_data_needs_canonical_dr1 INSIDE the "
	"configured time window (i.e. the PPC interpreter is still executing data "
	"instructions after the window opens)");

/* Resolved ONCE, by the constructor below.  Zero until then, which reads as OFF. */
static int      s_fmc_armed;
static uint64_t s_fmc_open_ms   = 360000;   /* before the fastest observed [READY] (400.8 s) */
static uint64_t s_fmc_close_ms;             /* 0 = stays open until exit                     */
/* Hard walk cap.  It backstops the one design parameter nobody checked: how often
 * mutation_generation bumps.  If it bumps per PTE edit the novelty filter degenerates. */
static uint64_t s_fmc_budget    = 200000;
static unsigned s_fmc_row_cap   = NS_FMC_ROW_MAX;

static uint64_t s_fmc_seen;            /* notes reaching the armed path                  */
static uint64_t s_fmc_now_ms;          /* clock sampled once per 4096 notes, not per one */
static uint64_t s_fmc_origin_ms;       /* the shared t_ms origin, as this gate saw it     */
static uint64_t s_fmc_in_window;
static uint64_t s_fmc_novel;           /* passed the (page, generation) filter            */
static uint64_t s_fmc_walks;           /* walks charged to the budget (excl. calibration) */
static uint64_t s_fmc_classified;      /* walks that produced a class                     */
static uint64_t s_fmc_skipped_budget, s_fmc_skipped_pml_off, s_fmc_skipped_no_sdr1;
static int      s_fmc_budget_exhausted;
static uint64_t s_fmc_class[NS_FMC_CLASSES];
static uint64_t s_fmc_class_arena_dr1[NS_FMC_CLASSES];
static uint64_t s_fmc_class_flat[NS_FMC_CLASSES];   /* triggering access served flat */
static uint32_t s_fmc_tag_key[NS_FMC_TAGS];         /* (page>>12)+1; 0 = empty slot  */
static uint32_t s_fmc_tag_gen[NS_FMC_TAGS];         /* low 32 bits of the generation */

/* ★ THE WALKER POSITIVE CONTROL -- the defect that voided the 2026-09-17 census.
 * That run's control compared `sampled x N` against `ram_fast`: it proved the SAMPLER
 * fired and said NOTHING about whether the WALK could resolve anything.  It then
 * printed mapped_route{real=0 bat=0 pte=0 other=0} -- nothing resolved by any route,
 * anywhere in the run -- and nobody noticed, so a blind walker was read as a finding.
 * These counters make that unmissable: an all-zero tally is a BLIND INSTRUMENT, and the
 * report says so in those words instead of printing a distribution. */
enum NsFmcRoute { NS_FMC_ROUTE_REAL = 0, NS_FMC_ROUTE_BAT, NS_FMC_ROUTE_PTE,
                  NS_FMC_ROUTE_OTHER, NS_FMC_ROUTES };
static const char *const ns_fmc_route_name[NS_FMC_ROUTES] = { "real", "bat", "pte", "other" };
static uint64_t s_fmc_route[NS_FMC_ROUTES];
static uint64_t s_fmc_arch_ok;      /* pages the architectural walk RESOLVED, any route */
static int      s_fmc_selftest_route = -1;
/* The 2026-09-17 run's own "next cheap discriminator": no sample reached the ~1,591
 * resident VSID-0x300000 PTEs, and it could not say whether that was because no operand
 * touched those pages or because the snapshot's SR0 VSID is not 0x300000.  Printed once,
 * at window open, so that question is answerable from this run's log alone. */
static int      s_fmc_arch_dumped;

struct NsFmcRow {
	uint64_t t_ms, gen;
	uint32_t page, ea, pc, consult, arch_pa, msr, width;
	uint8_t  klass, arena_dr1, arch_ok, realm;
};
static NsFmcRow s_fmc_rows[NS_FMC_ROW_MAX];
static unsigned s_fmc_rows_n;
static uint64_t s_fmc_rows_overflow;

static double   s_fmc_walk_ns;         /* MEASURED ns per (consult + arch walk) pair */
static int      s_fmc_calibrated;
static uint64_t s_fmc_calib_walks;

static int      s_fmc_selftest_done;
static int      s_fmc_selftest_class = -1;
static int      s_fmc_selftest_arch_ok;
static uint32_t s_fmc_selftest_consult, s_fmc_selftest_pa;
static uint64_t s_fmc_selftest_ms;
/* #1621 2026-09-23: the selftest is RETRIED inside the window until it reproduces.
 * WHY: it used to run exactly once, at the first walk after the window opened; the
 * 0x102d5e00 PTE is created by the guest's ExtFS icon path, which on the VM-on recipe
 * arm runs near the desktop settle, long after an early window opens.  A one-shot taken
 * before the page exists would report "did not reproduce" for a control that is simply
 * not live YET, and void a run whose window later contains it.  Retrying every
 * NS_FMC_SELFTEST_RETRY_MS keeps the control inside the window it certifies; it stops at
 * the first reproduction, so its cost is bounded by (window / retry) walks. */
enum { NS_FMC_SELFTEST_RETRY_MS = 10000 };
static uint64_t s_fmc_selftest_tries, s_fmc_selftest_first_ok_ms;

static uint64_t ns_dsi_band_now_ms(void);

/* THE cross-check.  Page-aligned on purpose: consult and the architectural walk are
 * both page-granular, and the novelty filter is keyed on the page, so classifying the
 * page base keeps the memo and the verdict describing the same object. */
static int ns_fmc_classify(uint32_t page, uint32_t *out_consult,
                           uint32_t *out_pa, int *out_arch_ok)
{
	const uint32_t consult = pml_live_consult_ea(page);
	uint32_t pa = 0;
	const int arch_ok = pml_live_translate_arch_data(page, &pa) != 0;
	*out_consult = consult;
	*out_pa = arch_ok ? pa : 0u;
	*out_arch_ok = arch_ok;
	if (consult == page)
		return arch_ok ? (pa == page ? NS_FMC_AGREE_IDENTITY : NS_FMC_BLIND_REMAP)
		               : NS_FMC_BOTH_BLIND;
	return arch_ok ? (pa == consult ? NS_FMC_AGREE_XLATE : NS_FMC_CONFLICT)
	               : NS_FMC_RESOLVE_NO_ARCH;
}

/* Which architectural route resolved a page.  Derived, not reported by the walker:
 * pml_live_translate_arch_data() returns only ok/PA, and widening its signature would
 * touch a function whose contract comment deliberately keeps it minimal.  DR=0 is real
 * mode; otherwise a DBAT that covers the page is the BAT route; otherwise the HTAB walk
 * resolved it, which is the PTE route.  `other` is kept so an unforeseen answer shows up
 * as a name rather than being folded into `pte`. */
static int ns_fmc_route_of(uint32_t page)
{
	const uint32_t msr = pml_live_get_msr();
	uint32_t bat_pa = 0;
	if ((msr & 0x10u) == 0)
		return NS_FMC_ROUTE_REAL;
	if (pml_live_span_dbat_translate(page, 1u, msr, &bat_pa))
		return NS_FMC_ROUTE_BAT;
	return NS_FMC_ROUTE_PTE;
}

/* One line, once, at window open.  The shadow the walker actually uses -- so "no sample
 * resolved" can be told apart from "the snapshot's segment registers point somewhere
 * else", which the 2026-09-17 run named as its own unanswered question. */
static void ns_fmc_dump_arch_state(void)
{
	paged_mmu_arch_state_t st;
	s_fmc_arch_dumped = 1;
	if (!pml_live_try_arch_state(&st)) {
		fprintf(stderr, "[FLATMAP-CENSUS] ARCH-STATE UNAVAILABLE -- a walker that "
		        "resolves nothing cannot be told apart from a wrong shadow in this run\n");
		return;
	}
	fprintf(stderr, "[FLATMAP-CENSUS] ARCH-STATE sdr1=%08x msr=%08x gen=%llu\n",
	        st.sdr1, st.msr, (unsigned long long)st.mapping_generation);
	for (int i = 0; i < 16; i += 8)
		fprintf(stderr, "[FLATMAP-CENSUS] ARCH-STATE sr[%2d..%2d]=%08x %08x %08x %08x "
		        "%08x %08x %08x %08x\n", i, i + 7,
		        st.sr[i], st.sr[i+1], st.sr[i+2], st.sr[i+3],
		        st.sr[i+4], st.sr[i+5], st.sr[i+6], st.sr[i+7]);
	for (int i = 0; i < 16; i += 8)
		fprintf(stderr, "[FLATMAP-CENSUS] ARCH-STATE bat[%2d..%2d]=%08x %08x %08x %08x "
		        "%08x %08x %08x %08x\n", i, i + 7,
		        st.bat[i], st.bat[i+1], st.bat[i+2], st.bat[i+3],
		        st.bat[i+4], st.bat[i+5], st.bat[i+6], st.bat[i+7]);
	fflush(stderr);
}

/* Self-calibration, run once on the first page this census walks.  The design's
 * nanosecond figures were derived from instruction counts and never profiled, so the
 * instrument refuses to inherit them: it times 1,000 WARM walks of a page it is about
 * to classify anyway and reports the product against wall time.  >3% means the run is
 * UNMEASURED on cost and the design's estimate was wrong. */
static void ns_fmc_calibrate(uint32_t page)
{
	uint32_t c, pa; int ok;
	struct timespec a, b;
	s_fmc_calibrated = 1;
	ns_fmc_classify(page, &c, &pa, &ok);            /* warm the softmmu/TLB state */
	if (clock_gettime(CLOCK_MONOTONIC, &a) != 0)
		return;
	for (int i = 0; i < 1000; ++i)
		ns_fmc_classify(page, &c, &pa, &ok);
	if (clock_gettime(CLOCK_MONOTONIC, &b) != 0)
		return;
	s_fmc_calib_walks = 1001;
	s_fmc_walk_ns = (double)((b.tv_sec - a.tv_sec) * 1000000000ll +
	                         (b.tv_nsec - a.tv_nsec)) / 1000.0;
}

/* The seeded positive control, classified inside the window, through the same
 * classifier as every other page.  It is NOT counted into the census. */
static void ns_fmc_selftest(void)
{
	s_fmc_selftest_done = 1;
	s_fmc_selftest_class = ns_fmc_classify((uint32_t)NS_FMC_SELFTEST_EA & 0xfffff000u,
	                                       &s_fmc_selftest_consult, &s_fmc_selftest_pa,
	                                       &s_fmc_selftest_arch_ok);
	s_fmc_selftest_ms = ns_dsi_band_now_ms();
	++s_fmc_selftest_tries;
	if (s_fmc_selftest_class == NS_FMC_BLIND_REMAP && !s_fmc_selftest_first_ok_ms)
		s_fmc_selftest_first_ok_ms = s_fmc_selftest_ms ? s_fmc_selftest_ms : 1u;
	s_fmc_selftest_route = -1;
	if (s_fmc_selftest_arch_ok)
		s_fmc_selftest_route = ns_fmc_route_of((uint32_t)NS_FMC_SELFTEST_EA & 0xfffff000u);
	/* Every retry is logged up to 8; the report carries the total and the first pass. */
	if (s_fmc_selftest_tries > 8 && s_fmc_selftest_class != NS_FMC_BLIND_REMAP)
		return;
	fprintf(stderr, "[FLATMAP-CENSUS] SELFTEST try=%llu ea=%08x page=%08x class=%s consult=%08x "
	        "arch_ok=%d arch_pa=%08x route=%s t_ms=%llu%s\n",
	        (unsigned long long)s_fmc_selftest_tries,
	        (unsigned)NS_FMC_SELFTEST_EA, (unsigned)NS_FMC_SELFTEST_EA & 0xfffff000u,
	        ns_fmc_class_name[s_fmc_selftest_class], s_fmc_selftest_consult,
	        s_fmc_selftest_arch_ok, s_fmc_selftest_pa,
	        s_fmc_selftest_route >= 0 ? ns_fmc_route_name[s_fmc_selftest_route] : "NONE",
	        (unsigned long long)s_fmc_selftest_ms,
	        s_fmc_selftest_class == NS_FMC_BLIND_REMAP ? "" :
	        "  <== POSITIVE CONTROL DID NOT REPRODUCE");
	fflush(stderr);
}

/* ===========================================================================
 * #1621 EFFECTIVE-MAP extension (2026-09-23) -- the "EFF" lines.  Same gate
 * (NS_M18_FLATMAP_CENSUS), same window, same observer-only contract as above.
 *
 * WHY IT EXISTS (technical).  The six classes above cross our consult against the
 * ARCHITECTURAL walk, i.e. DBAT + HTAB PTE.  On a flat-serving arm that walk is
 * structurally blind: the NanoKernel inserts a PTE only when a DR=1 access takes a DSI
 * and its handler looks the page up in its FlatPageList (KDP+0x6b0, one 68040 page
 * descriptor per LOGICAL page, NKInit.s), and V=P serving never takes that DSI.  So an
 * HTAB miss does not mean "no mapping"; it usually means "mapped in the page list, PTE
 * not installed yet".  That is the pre-registered null the 2026-09-17 run hit
 * (translated=0, miss=100%), and it cannot size #1621.  The guest's EFFECTIVE map --
 * what a real CPU would reach after the NK's own DSI handler ran -- is DBAT, then HTAB
 * PTE, then the FlatPageList frame.  These lines classify against THAT.
 *
 * WHY (plain).  "Is this access going to the memory the guest thinks it is?" needs the
 * guest's own table.  The hardware hash table is only a cache of it, and on our arm the
 * cache is almost empty because we never ask the guest to fill it.
 *
 * What changes versus the six classes: (1) the page list is a third oracle; (2) counts
 * are ACCESS-weighted, so they partition the same population [REALM-SPLIT]'s flat
 * share counts (and can be set beside it, unlike the page counts above); (3) split by
 * lane (arena context vs native), phase (VM shadow published or not), EA region and
 * served-flat vs routed; (4) the verdict cache is re-walked every epoch, because the
 * page list changes on page-in/out without bumping mutation_generation.
 *
 * ⛔ Limits, to state with any reading.  INTERPRETER LANE ONLY (JIT/ijit accesses are
 * UNCOUNTED, not zero).  DR=1 accesses only; DR=0 is physical and counted apart.  The
 * page list covers logical pages [0, KDP.VMLogicalPages) only; an EA above that and not
 * BAT/PTE mapped is UNMAPPED, which may still be mapped by a route we do not model.  It
 * compares ADDRESSES, not contents, and is blind to PP and R/C.  A REMAP names a place
 * where flat serving and the guest's map disagree; it is harmful only where something
 * else uses the physical frame (NK window, HTAB, a DMA or physical-mode agent), which
 * this does not decide.  The verdict cache may be up to one epoch stale for a page the
 * guest pages in or out.  Never dereferences the PA it computes. */
#include "vm_page_census.h"
enum NsFmcEffClass { NS_FMC_EFF_IDENTITY = 0, NS_FMC_EFF_REMAP, NS_FMC_EFF_NONRESIDENT,
                     NS_FMC_EFF_UNMAPPED, NS_FMC_EFF_UNDECIDABLE, NS_FMC_EFF_CLASSES };
static const char *const ns_fmc_eff_name[NS_FMC_EFF_CLASSES] = {
	"IDENTITY", "REMAP", "NONRESIDENT", "UNMAPPED", "UNDECIDABLE" };
enum NsFmcEffSrc { NS_FMC_EFF_SRC_BAT = 0, NS_FMC_EFF_SRC_PTE, NS_FMC_EFF_SRC_PAGELIST,
                   NS_FMC_EFF_SRC_NONE, NS_FMC_EFF_SRCS };
static const char *const ns_fmc_eff_src_name[NS_FMC_EFF_SRCS] = {
	"bat", "pte", "pagelist", "none" };
/* EA regions.  nkwin is #1882's NanoKernel window; ram_top is the NK data/HTAB band
 * (RAMSize-4MiB..RAMSize, the top[fc00000,10000000) region of the M1 census at 256 MiB);
 * above_ram is #1760's seam (logical pointers past RAMSize). */
enum { NS_FMC_REG_LOW = 0, NS_FMC_REG_NKWIN, NS_FMC_REG_RAM, NS_FMC_REG_RAMTOP,
       NS_FMC_REG_ABOVE_RAM, NS_FMC_REG_OTHER, NS_FMC_REGS };
static const char *const ns_fmc_reg_name[NS_FMC_REGS] = {
	"low[0,00eff000)", "nkwin[00eff000,01000000)", "ram[01000000,top-4M)",
	"ram_top[top-4M,RAMtop)", "above_ram[RAMtop,40000000)", "other" };
/* native_unadmitted: an interpreter DR=1 access that ppc_data_needs_canonical_dr1()
 * refused to admit (no VM shadow and not an arena PC -- e.g. blue PPC code on a VM-off
 * arm, the #1882 population).  It takes the direct V=P host path, i.e. it is served
 * flat, and no realm classifier ever sees it. */
enum { NS_FMC_LANE_ARENA = 0, NS_FMC_LANE_NATIVE, NS_FMC_LANE_UNADMITTED, NS_FMC_LANES };
static const char *const ns_fmc_lane_name[NS_FMC_LANES] = {
	"arena", "native", "native_unadmitted" };

/* 64K hashed slots (~1.2 MB).  Run V (2026-09-23) used 4096 direct-mapped slots keyed on
 * the page number's low bits: the arena's own 0x680xx pages alias low memory's 0x000xx
 * pages, the cache thrashed at ~26 accesses per walk, and the 20M-walk budget ran out
 * with 25% of DR=1 accesses unclassified -- the counts stopped being a partition. */
enum { NS_FMC_EFF_TAGS = 65536, NS_FMC_EFF_TOP = 2048, NS_FMC_EFF_TOP_PRINT = 32 };
static uint64_t s_fmc_eff_epoch_ms = 2000;   /* NS_M18_FLATMAP_CENSUS_EPOCH_MS */
static uint64_t s_fmc_eff_budget   = 60000000; /* NS_M18_FLATMAP_CENSUS_EFF_BUDGET (walks) */
static uint64_t s_fmc_eff_budget_hit_ms;        /* 0 = never exhausted */
static uint64_t s_fmc_eff_miss_key, s_fmc_eff_miss_gen, s_fmc_eff_miss_epoch;
static uint32_t s_fmc_eff_epoch;               /* now_ms / epoch_ms, updated with the clock */
static uint32_t s_fmc_eff_tag_key[NS_FMC_EFF_TAGS], s_fmc_eff_tag_gen[NS_FMC_EFF_TAGS];
static uint32_t s_fmc_eff_tag_epoch[NS_FMC_EFF_TAGS], s_fmc_eff_tag_pa[NS_FMC_EFF_TAGS];
static uint8_t  s_fmc_eff_tag_cls[NS_FMC_EFF_TAGS], s_fmc_eff_tag_src[NS_FMC_EFF_TAGS];
/* [phase][lane][region][flat][class]: phase 1 = VM shadow published. */
static uint64_t s_fmc_eff_acc[2][NS_FMC_LANES][NS_FMC_REGS][2][NS_FMC_EFF_CLASSES];
static uint64_t s_fmc_eff_remap_src[2][NS_FMC_LANES][2][NS_FMC_EFF_SRCS]; /* REMAP only */
static uint64_t s_fmc_eff_flat_remap_writes;
static uint64_t s_fmc_eff_dr1, s_fmc_eff_dr0, s_fmc_eff_skipped_budget, s_fmc_eff_skipped_no_sdr1;
static uint64_t s_fmc_eff_walks, s_fmc_eff_timed_walks, s_fmc_eff_timed_ns;
static uint64_t s_fmc_eff_pl_bad, s_fmc_eff_pte_pl_agree, s_fmc_eff_pte_pl_disagree;
static uint64_t s_fmc_eff_pte_pl_nonres;
/* #1621 S0: DR=1 post-publish arena accesses the EFF tally could not classify
 * (budget or no SDR1) -- the third term of the [REALM-SPLIT] reconciliation. */
static uint64_t s_fmc_eff_uncl_arena_post;
static uint32_t s_fmc_eff_last_entries, s_fmc_eff_last_flat;
struct NsFmcEffTop {
	uint32_t page, pa, pc; uint64_t n, writes, first_ms;
	uint8_t cls, src, lane, used, owner;
};
/* WHO OWNS THE FRAME A FLAT ACCESS ACTUALLY TOUCHES.  A flat access to logical page N
 * lands on physical frame N.  REMAP says the guest keeps logical N elsewhere; it does
 * not say whether frame N matters.  Frame N can be: another logical page's storage in
 * the NK page list (ALIAS), a bank frame no logical page holds (FREE), a frame outside
 * every live bank -- NK body/vectors/ROM image, i.e. #1882's class (NK_PRIVATE), or not
 * guest RAM at all -- #1760's above-RAMSize seam (OUT_OF_RAM).  Rebuilt from the live
 * page list and IRP bank table once per epoch (a ~RAMSize/4096-byte map).
 * ⚠ Pure blue traffic is SELF-CONSISTENT under flat serving (every blue access to N goes
 * to frame N), so an ALIAS is harmful only when a physical-address agent (NK, DMA, the
 * pager, a translating HLE path) also uses frame N as logical M.  This tally names
 * EXPOSURE, not observed corruption. */
enum { NS_FMC_OWN_ALIAS = 0, NS_FMC_OWN_FREE, NS_FMC_OWN_NK_PRIVATE, NS_FMC_OWN_OUT_OF_RAM,
       NS_FMC_OWN_UNKNOWN, NS_FMC_OWNS };
static const char *const ns_fmc_own_name[NS_FMC_OWNS] = {
	"ALIAS", "UNOWNED_BANK", "NK_PRIVATE", "OUT_OF_RAM", "UNKNOWN" };
static uint8_t *s_fmc_own_map;          /* per physical frame: bit0 owned, bit1 in a bank */
static uint32_t s_fmc_own_frames;
static uint32_t s_fmc_own_built_epoch = 0xffffffffu;
static uint64_t s_fmc_own_builds, s_fmc_own_build_ns, s_fmc_own_failures;
static uint32_t s_fmc_own_last_owned, s_fmc_own_last_bank, s_fmc_own_last_irp;
static uint64_t s_fmc_eff_flat_remap_owner[2][NS_FMC_LANES][NS_FMC_REGS][NS_FMC_OWNS];
static NsFmcEffTop s_fmc_eff_top[NS_FMC_EFF_TOP];
static uint64_t s_fmc_eff_top_overflow;
/* Controls, each classified through the SAME function as every access. */
static int      s_fmc_eff_ctl_done, s_fmc_eff_ctl_cls = -1, s_fmc_eff_ctl_src = -1;
static uint32_t s_fmc_eff_ctl_pa;
static int      s_fmc_eff_st_cls = -1, s_fmc_eff_st_src = -1;
static uint32_t s_fmc_eff_st_pa;
static uint64_t s_fmc_eff_st_ms, s_fmc_eff_st_tries, s_fmc_eff_st_first_ok_ms;

static int ns_fmc_eff_read32(uint32_t pa, uint32_t *out, void *ctx)
{
	(void)ctx;
	if (!out) return -1;
	*out = vm_phys_read_memory_4(pa);
	return 0;
}

static unsigned ns_fmc_eff_region(uint32_t page)
{
	const uint64_t top = (uint64_t)RAMBase + RAMSize;
	const uint64_t top_band = top > 0x400000u ? top - 0x400000u : 0u;
	if (page < 0x00eff000u) return NS_FMC_REG_LOW;
	if (page < 0x01000000u) return NS_FMC_REG_NKWIN;
	if (page < top_band) return NS_FMC_REG_RAM;
	if (page < top) return NS_FMC_REG_RAMTOP;
	if (page < 0x40000000u) return NS_FMC_REG_ABOVE_RAM;
	return NS_FMC_REG_OTHER;
}

/* Rebuild the frame-ownership map (see NS_FMC_OWN_*).  Reads the live page list and the
 * NK-published IRP bank table (IRP = [KDP-0x20], banks at IRP+0xDF0, 26 {start,size}
 * pairs -- the same table [NK-WINDOW-GUARD] prints).  Fails closed: on any unreadable
 * input the map is left unbuilt and every owner reads UNKNOWN. */
static void ns_fmc_own_build(void)
{
	s_fmc_own_built_epoch = s_fmc_eff_epoch;
	struct timespec a, b;
	const bool timed = clock_gettime(CLOCK_MONOTONIC, &a) == 0;
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	const uint32_t frames = (uint32_t)(ram_top >> 12);
	if (!s_fmc_own_map || s_fmc_own_frames != frames) {
		free(s_fmc_own_map);
		s_fmc_own_map = (uint8_t *)calloc(frames ? frames : 1u, 1);
		s_fmc_own_frames = s_fmc_own_map ? frames : 0u;
	}
	const uint32_t sdr1 = pml_live_get_sdr1();
	if (!s_fmc_own_map || !sdr1) { ++s_fmc_own_failures; s_fmc_own_frames = 0; return; }
	memset(s_fmc_own_map, 0, s_fmc_own_frames);
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((sdr1 & 0x1ffu) + 1u) << 16;
	const uint32_t kdp = ns_nk_live_kdp_base(sdr1);
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);
	const uint32_t irp = kdp >= 0x20u ? vm_phys_read_memory_4(kdp - 0x20u) : 0u;
	if (!flat || (flat & 3u) || flat < RAMBase ||
	    (uint64_t)flat + (uint64_t)entries * 4u > ram_top ||
	    !irp || (uint64_t)irp + 0xDF0u + 26u * 8u > ram_top) {
		++s_fmc_own_failures; s_fmc_own_frames = 0; return;   /* UNKNOWN until next epoch */
	}
	uint32_t bank_frames = 0, owned = 0;
	for (unsigned i = 0; i < 26u; ++i) {
		const uint32_t start = vm_phys_read_memory_4(irp + 0xDF0u + 8u * i);
		const uint32_t size = vm_phys_read_memory_4(irp + 0xDF0u + 8u * i + 4u);
		for (uint64_t f = start >> 12; size && f < ((uint64_t)start + size) >> 12 &&
		     f < s_fmc_own_frames; ++f) {
			if (!(s_fmc_own_map[f] & 2u)) ++bank_frames;
			s_fmc_own_map[f] |= 2u;
		}
	}
	for (uint32_t i = 0; i < entries; ++i) {
		uint32_t frame = 0;
		if (NsVmFlatPageDecode(vm_phys_read_memory_4(flat + i * 4u), htaborg, htab_bytes,
		                       ns_fmc_eff_read32, 0, &frame) == 1 &&
		    (frame >> 12) < s_fmc_own_frames) {
			if (!(s_fmc_own_map[frame >> 12] & 1u)) ++owned;
			s_fmc_own_map[frame >> 12] |= 1u;
		}
	}
	s_fmc_own_last_owned = owned; s_fmc_own_last_bank = bank_frames; s_fmc_own_last_irp = irp;
	++s_fmc_own_builds;
	if (timed && clock_gettime(CLOCK_MONOTONIC, &b) == 0)
		s_fmc_own_build_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll +
		                                 (b.tv_nsec - a.tv_nsec));
}

static unsigned ns_fmc_own_of(uint32_t frame_page)
{
	if ((uint64_t)frame_page >= (uint64_t)RAMBase + RAMSize) return NS_FMC_OWN_OUT_OF_RAM;
	if (!s_fmc_own_frames) return NS_FMC_OWN_UNKNOWN;
	const uint8_t m = s_fmc_own_map[frame_page >> 12];
	if (m & 1u) return NS_FMC_OWN_ALIAS;
	return (m & 2u) ? NS_FMC_OWN_FREE : NS_FMC_OWN_NK_PRIVATE;
}

/* The effective map for a DR=1 data access to `page`.  Evidence only: never serves.
 * paged_mmu_translate() is called with msr_dr=1 explicitly, not with the shadow MSR,
 * because the caller has already established that THIS access ran with DR=1; the
 * shadow can lag an interpreter-side MSR change and would turn a DR=1 access into a
 * real-mode identity verdict. */
static int ns_fmc_eff_classify(uint32_t page, uint32_t *out_pa, int *out_src)
{
	*out_pa = 0; *out_src = NS_FMC_EFF_SRC_NONE;
	paged_mmu_arch_state_t st;
	if (!pml_live_try_arch_state(&st) || st.sdr1 == 0)
		return NS_FMC_EFF_UNDECIDABLE;
	uint32_t pa = page;
	const bool arch_ok = paged_mmu_translate(st.sr, st.bat, st.sdr1, page, 1u, &pa);
	int src = NS_FMC_EFF_SRC_NONE;
	if (arch_ok) {
		uint32_t bpa = 0;
		src = pml_live_span_dbat_translate(page, 1u, 0x10u, &bpa)
			? NS_FMC_EFF_SRC_BAT : NS_FMC_EFF_SRC_PTE;
	}
	/* The NanoKernel's software map.  KDP = HTABORG - 0x2000 (nk_kdp.h). */
	const uint32_t htaborg = st.sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((st.sdr1 & 0x1ffu) + 1u) << 16;
	const uint32_t kdp = ns_nk_live_kdp_base(st.sdr1);
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);  /* VMLogicalPages */
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);     /* FlatPageListPtr */
	s_fmc_eff_last_entries = entries; s_fmc_eff_last_flat = flat;
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	const bool pl_ok = flat != 0 && (flat & 3u) == 0 && flat >= RAMBase &&
		(uint64_t)flat + (uint64_t)entries * 4u <= ram_top;
	int pl = -2;          /* -2 = not consulted/uncovered, -1 undecidable, 0 nonres, 1 frame */
	uint32_t frame = 0;
	if (!pl_ok) {
		++s_fmc_eff_pl_bad;
	} else if ((page >> 12) < entries) {
		const uint32_t desc = vm_phys_read_memory_4(flat + (page >> 12) * 4u);
		pl = NsVmFlatPageDecode(desc, htaborg, htab_bytes, ns_fmc_eff_read32, 0, &frame);
	}
	if (arch_ok) {
		/* Cross-read: a PTE the page list disagrees with is its own defect shape. */
		if (src == NS_FMC_EFF_SRC_PTE) {
			if (pl == 1) { if (frame == (pa & 0xfffff000u)) ++s_fmc_eff_pte_pl_agree;
			               else ++s_fmc_eff_pte_pl_disagree; }
			else if (pl == 0) ++s_fmc_eff_pte_pl_nonres;
		}
		*out_pa = pa & 0xfffff000u; *out_src = src;
		return *out_pa == page ? NS_FMC_EFF_IDENTITY : NS_FMC_EFF_REMAP;
	}
	if (pl == 1) {
		*out_pa = frame; *out_src = NS_FMC_EFF_SRC_PAGELIST;
		return frame == page ? NS_FMC_EFF_IDENTITY : NS_FMC_EFF_REMAP;
	}
	if (pl == 0) return NS_FMC_EFF_NONRESIDENT;
	if (pl == -1 || !pl_ok) return NS_FMC_EFF_UNDECIDABLE;
	return NS_FMC_EFF_UNMAPPED;
}

static void ns_fmc_eff_controls(void)
{
	/* Known-good decoder control: logical page 0 is wired low memory, and every live
	 * bank table on this ROM family starts at physical 0x4000 (I1882 design §1; the
	 * QEMU oracle translates logical 0x2000 to 0x6000).  Expect REMAP to 0x00004000. */
	if (!s_fmc_eff_ctl_done) {
		s_fmc_eff_ctl_done = 1;
		s_fmc_eff_ctl_cls = ns_fmc_eff_classify(0u, &s_fmc_eff_ctl_pa, &s_fmc_eff_ctl_src);
		fprintf(stderr, "[FLATMAP-CENSUS] EFF CONTROL page=00000000 class=%s src=%s pa=%08x "
		        "expect=REMAP/00004000 %s vmlogicalpages=%08x flatpagelist=%08x t_ms=%llu\n",
		        ns_fmc_eff_name[s_fmc_eff_ctl_cls], ns_fmc_eff_src_name[s_fmc_eff_ctl_src],
		        s_fmc_eff_ctl_pa,
		        (s_fmc_eff_ctl_cls == NS_FMC_EFF_REMAP && s_fmc_eff_ctl_pa == 0x4000u)
		          ? "PASS" : "<== DECODER CONTROL FAILED",
		        s_fmc_eff_last_entries, s_fmc_eff_last_flat,
		        (unsigned long long)s_fmc_now_ms);
	}
	/* In-window positive control at #1691's buffer (retried, as the six-class one). */
	if (s_fmc_eff_st_first_ok_ms ||
	    (s_fmc_eff_st_tries && s_fmc_now_ms < s_fmc_eff_st_ms + NS_FMC_SELFTEST_RETRY_MS))
		return;
	++s_fmc_eff_st_tries;
	s_fmc_eff_st_ms = s_fmc_now_ms;
	s_fmc_eff_st_cls = ns_fmc_eff_classify((uint32_t)NS_FMC_SELFTEST_EA & 0xfffff000u,
	                                       &s_fmc_eff_st_pa, &s_fmc_eff_st_src);
	if (s_fmc_eff_st_cls == NS_FMC_EFF_REMAP)
		s_fmc_eff_st_first_ok_ms = s_fmc_now_ms ? s_fmc_now_ms : 1u;
	if (s_fmc_eff_st_tries <= 8 || s_fmc_eff_st_first_ok_ms)
		fprintf(stderr, "[FLATMAP-CENSUS] EFF SELFTEST try=%llu page=%08x class=%s src=%s "
		        "pa=%08x t_ms=%llu%s\n", (unsigned long long)s_fmc_eff_st_tries,
		        (unsigned)NS_FMC_SELFTEST_EA & 0xfffff000u, ns_fmc_eff_name[s_fmc_eff_st_cls],
		        ns_fmc_eff_src_name[s_fmc_eff_st_src], s_fmc_eff_st_pa,
		        (unsigned long long)s_fmc_now_ms,
		        s_fmc_eff_st_cls == NS_FMC_EFF_REMAP ? "" : "  (not yet; will retry)");
}

static void ns_fmc_eff_top_note(uint32_t page, uint32_t pa, int cls, int src, unsigned lane,
                                uint32_t pc, bool is_write, unsigned owner)
{
	unsigned h = ((page >> 12) * 2654435761u) >> 21;   /* 11 bits */
	for (int probe = 0; probe < 8; ++probe) {
		NsFmcEffTop &t = s_fmc_eff_top[(h + probe) & (NS_FMC_EFF_TOP - 1)];
		if (t.used && t.page == page && t.cls == cls) {
			++t.n; if (is_write) ++t.writes;
			t.pa = pa; t.src = (uint8_t)src; t.owner = (uint8_t)owner;
			return;
		}
		if (!t.used) {
			t.used = 1; t.page = page; t.pa = pa; t.pc = pc; t.n = 1;
			t.writes = is_write ? 1u : 0u; t.first_ms = s_fmc_now_ms;
			t.cls = (uint8_t)cls; t.src = (uint8_t)src; t.lane = (uint8_t)lane;
			t.owner = (uint8_t)owner;
			return;
		}
	}
	++s_fmc_eff_top_overflow;
}

static void ns_fmc_eff_note(uint32 instruction_pc, uint32 ea, uint32 msr,
                            bool flat, unsigned lane, bool is_write,
                            bool shadow_published)
{
	if ((msr & 0x10u) == 0) { ++s_fmc_eff_dr0; return; }
	++s_fmc_eff_dr1;
	/* pml_live_*() accessors must be gated on PagedMmuEnabled() (paged_mmu_live.h), and
	 * with no hash-table base there is no KDP to find the page list from. */
	if (!PagedMmuEnabled() || pml_live_get_sdr1() == 0) {
		++s_fmc_eff_skipped_no_sdr1;
		if (shadow_published && lane == NS_FMC_LANE_ARENA) ++s_fmc_eff_uncl_arena_post;
		return;
	}
	const uint32_t page = ea & 0xfffff000u;
	const unsigned idx = (((page >> 12) * 2654435761u) >> 16) & (NS_FMC_EFF_TAGS - 1u);
	const uint32_t key = (page >> 12) + 1u;
	const uint32_t gen = (uint32_t)pml_live_get_mutation_generation();
	int cls, src; uint32_t pa;
	if (s_fmc_eff_tag_key[idx] == key && s_fmc_eff_tag_gen[idx] == gen &&
	    s_fmc_eff_tag_epoch[idx] == s_fmc_eff_epoch) {
		cls = s_fmc_eff_tag_cls[idx]; src = s_fmc_eff_tag_src[idx]; pa = s_fmc_eff_tag_pa[idx];
	} else {
		if (s_fmc_eff_tag_key[idx] != key) ++s_fmc_eff_miss_key;
		else if (s_fmc_eff_tag_gen[idx] != gen) ++s_fmc_eff_miss_gen;
		else ++s_fmc_eff_miss_epoch;
		if (s_fmc_eff_walks >= s_fmc_eff_budget) {
			if (!s_fmc_eff_budget_hit_ms) s_fmc_eff_budget_hit_ms = s_fmc_now_ms ? s_fmc_now_ms : 1u;
			++s_fmc_eff_skipped_budget;
			if (shadow_published && lane == NS_FMC_LANE_ARENA) ++s_fmc_eff_uncl_arena_post;
			return;
		}
		ns_fmc_eff_controls();
		struct timespec a, b;
		const bool timed = s_fmc_eff_timed_walks < 4096 &&
			clock_gettime(CLOCK_MONOTONIC, &a) == 0;
		cls = ns_fmc_eff_classify(page, &pa, &src);
		if (timed && clock_gettime(CLOCK_MONOTONIC, &b) == 0) {
			++s_fmc_eff_timed_walks;
			s_fmc_eff_timed_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll +
			                                 (b.tv_nsec - a.tv_nsec));
		}
		++s_fmc_eff_walks;
		s_fmc_eff_tag_key[idx] = key; s_fmc_eff_tag_gen[idx] = gen;
		s_fmc_eff_tag_epoch[idx] = s_fmc_eff_epoch;
		s_fmc_eff_tag_cls[idx] = (uint8_t)cls; s_fmc_eff_tag_src[idx] = (uint8_t)src;
		s_fmc_eff_tag_pa[idx] = pa;
	}
	const unsigned phase = shadow_published ? 1u : 0u;
	++s_fmc_eff_acc[phase][lane][ns_fmc_eff_region(page)][flat ? 1 : 0][cls];
	if (cls == NS_FMC_EFF_REMAP)
		++s_fmc_eff_remap_src[phase][lane][flat ? 1 : 0][src];
	if (!flat || cls == NS_FMC_EFF_IDENTITY)
		return;
	unsigned owner = NS_FMC_OWN_UNKNOWN;
	if (cls == NS_FMC_EFF_REMAP) {
		if (is_write)
			++s_fmc_eff_flat_remap_writes;
		if (s_fmc_own_built_epoch != s_fmc_eff_epoch)
			ns_fmc_own_build();
		owner = ns_fmc_own_of(page);
		++s_fmc_eff_flat_remap_owner[phase][lane][ns_fmc_eff_region(page)][owner];
	}
	ns_fmc_eff_top_note(page, pa, cls, src, lane, instruction_pc, is_write, owner);
}

static void ns_fmc_eff_report(void)
{
	fprintf(stderr, "[FLATMAP-CENSUS] EFF BEGIN -- effective guest map = DBAT -> HTAB PTE -> "
	        "NK FlatPageList frame (what the NK would install on a DSI); ACCESS-weighted; "
	        "interpreter lane only (JIT/ijit UNCOUNTED, not 0); DR=1 only\n");
	const double walk_ns = s_fmc_eff_timed_walks
		? (double)s_fmc_eff_timed_ns / (double)s_fmc_eff_timed_walks : 0.0;
	const uint64_t wall_ms = ns_dsi_band_now_ms();
	const double est_ms = walk_ns * (double)s_fmc_eff_walks / 1e6;
	fprintf(stderr, "[FLATMAP-CENSUS] EFF config epoch_ms=%llu budget=%llu walks=%llu "
	        "walk_ns=%.1f (timed %llu) est_walk_ms=%.1f (%.3f%% of %llu ms wall; WALKS ONLY)%s\n",
	        (unsigned long long)s_fmc_eff_epoch_ms, (unsigned long long)s_fmc_eff_budget,
	        (unsigned long long)s_fmc_eff_walks, walk_ns,
	        (unsigned long long)s_fmc_eff_timed_walks, est_ms,
	        wall_ms ? 100.0 * est_ms / (double)wall_ms : 0.0, (unsigned long long)wall_ms,
	        (wall_ms && 100.0 * est_ms / (double)wall_ms > 3.0)
	          ? "  <== >3%: UNMEASURED ON COST" : "");
	fprintf(stderr, "[FLATMAP-CENSUS] EFF CACHE miss{key=%llu gen=%llu epoch=%llu} "
	        "budget_exhausted_t_ms=%llu%s\n",
	        (unsigned long long)s_fmc_eff_miss_key, (unsigned long long)s_fmc_eff_miss_gen,
	        (unsigned long long)s_fmc_eff_miss_epoch,
	        (unsigned long long)s_fmc_eff_budget_hit_ms,
	        s_fmc_eff_budget_hit_ms ? "  <== BUDGET HIT: accesses after this time are "
	        "unclassified, so the classes are NOT a whole-window partition" : " (never)");
	fprintf(stderr, "[FLATMAP-CENSUS] EFF DENOM dr1_accesses=%llu dr0_accesses=%llu "
	        "unclassified(budget=%llu no_sdr1=%llu) pagelist_unreadable=%llu "
	        "pte_vs_pagelist{agree=%llu disagree=%llu pl_nonresident=%llu}\n",
	        (unsigned long long)s_fmc_eff_dr1, (unsigned long long)s_fmc_eff_dr0,
	        (unsigned long long)s_fmc_eff_skipped_budget,
	        (unsigned long long)s_fmc_eff_skipped_no_sdr1,
	        (unsigned long long)s_fmc_eff_pl_bad,
	        (unsigned long long)s_fmc_eff_pte_pl_agree,
	        (unsigned long long)s_fmc_eff_pte_pl_disagree,
	        (unsigned long long)s_fmc_eff_pte_pl_nonres);
	const bool ctl_ok = s_fmc_eff_ctl_cls == NS_FMC_EFF_REMAP && s_fmc_eff_ctl_pa == 0x4000u;
	fprintf(stderr, "[FLATMAP-CENSUS] EFF CONTROLS decoder(page0->00004000)=%s "
	        "selftest(102d5000 REMAP in window)=%s tries=%llu first_t_ms=%llu last=%s/%s/%08x\n",
	        !s_fmc_eff_ctl_done ? "NEVER-RAN" : ctl_ok ? "PASS" : "FAIL",
	        s_fmc_eff_st_first_ok_ms ? "PASS" : s_fmc_eff_st_tries ? "NOT-REPRODUCED" : "NEVER-RAN",
	        (unsigned long long)s_fmc_eff_st_tries,
	        (unsigned long long)s_fmc_eff_st_first_ok_ms,
	        s_fmc_eff_st_cls >= 0 ? ns_fmc_eff_name[s_fmc_eff_st_cls] : "-",
	        s_fmc_eff_st_src >= 0 ? ns_fmc_eff_src_name[s_fmc_eff_st_src] : "-",
	        s_fmc_eff_st_pa);
	if (!ctl_ok)
		fprintf(stderr, "[FLATMAP-CENSUS] EFF VERDICT=NON-MEASUREMENT -- the page-list decoder "
		        "control did not pass, so no EFF class below can be cited\n");
	/* Totals per phase x lane x flat. */
	for (unsigned ph = 0; ph < 2; ++ph)
	for (unsigned ln = 0; ln < NS_FMC_LANES; ++ln)
	for (unsigned fl = 0; fl < 2; ++fl) {
		uint64_t tot[NS_FMC_EFF_CLASSES] = {0}, all = 0;
		for (unsigned r = 0; r < NS_FMC_REGS; ++r)
			for (unsigned k = 0; k < NS_FMC_EFF_CLASSES; ++k) {
				tot[k] += s_fmc_eff_acc[ph][ln][r][fl][k];
				all += s_fmc_eff_acc[ph][ln][r][fl][k];
			}
		if (!all) continue;
		fprintf(stderr, "[FLATMAP-CENSUS] EFF TOTAL phase=%s lane=%s served=%s n=%llu "
		        "IDENTITY=%llu REMAP=%llu (%.3f%%) NONRESIDENT=%llu UNMAPPED=%llu UNDECIDABLE=%llu "
		        "remap_src{bat=%llu pte=%llu pagelist=%llu}\n",
		        ph ? "post-publish" : "pre-publish", ns_fmc_lane_name[ln], fl ? "FLAT" : "routed",
		        (unsigned long long)all, (unsigned long long)tot[0], (unsigned long long)tot[1],
		        100.0 * (double)tot[1] / (double)all, (unsigned long long)tot[2],
		        (unsigned long long)tot[3], (unsigned long long)tot[4],
		        (unsigned long long)s_fmc_eff_remap_src[ph][ln][fl][NS_FMC_EFF_SRC_BAT],
		        (unsigned long long)s_fmc_eff_remap_src[ph][ln][fl][NS_FMC_EFF_SRC_PTE],
		        (unsigned long long)s_fmc_eff_remap_src[ph][ln][fl][NS_FMC_EFF_SRC_PAGELIST]);
		for (unsigned r = 0; r < NS_FMC_REGS; ++r) {
			const uint64_t *c = s_fmc_eff_acc[ph][ln][r][fl];
			if (!(c[0] | c[1] | c[2] | c[3] | c[4])) continue;
			fprintf(stderr, "[FLATMAP-CENSUS] EFF   region=%-27s IDENTITY=%llu REMAP=%llu "
			        "NONRESIDENT=%llu UNMAPPED=%llu UNDECIDABLE=%llu\n", ns_fmc_reg_name[r],
			        (unsigned long long)c[0], (unsigned long long)c[1],
			        (unsigned long long)c[2], (unsigned long long)c[3],
			        (unsigned long long)c[4]);
		}
	}
	fprintf(stderr, "[FLATMAP-CENSUS] EFF OWNER-MAP builds=%llu failures=%llu avg_build_us=%.1f "
	        "last{irp=%08x bank_frames=%u owned_frames=%u of %u} -- the frame a FLAT x REMAP "
	        "access actually touches: ALIAS=another logical page's frame, UNOWNED_BANK=bank frame "
	        "no logical page holds (includes NK-reserved top), NK_PRIVATE=outside every live bank, "
	        "OUT_OF_RAM=not guest RAM; EXPOSURE, not observed corruption\n",
	        (unsigned long long)s_fmc_own_builds, (unsigned long long)s_fmc_own_failures,
	        s_fmc_own_builds ? (double)s_fmc_own_build_ns / 1000.0 / (double)s_fmc_own_builds : 0.0,
	        s_fmc_own_last_irp, s_fmc_own_last_bank, s_fmc_own_last_owned, s_fmc_own_frames);
	for (unsigned ph = 0; ph < 2; ++ph)
	for (unsigned ln = 0; ln < NS_FMC_LANES; ++ln)
	for (unsigned r = 0; r < NS_FMC_REGS; ++r) {
		const uint64_t *o = s_fmc_eff_flat_remap_owner[ph][ln][r];
		if (!(o[0] | o[1] | o[2] | o[3] | o[4])) continue;
		fprintf(stderr, "[FLATMAP-CENSUS] EFF FLAT-REMAP-OWNER phase=%s lane=%s region=%-27s "
		        "ALIAS=%llu UNOWNED_BANK=%llu NK_PRIVATE=%llu OUT_OF_RAM=%llu UNKNOWN=%llu\n",
		        ph ? "post-publish" : "pre-publish", ns_fmc_lane_name[ln], ns_fmc_reg_name[r],
		        (unsigned long long)o[0], (unsigned long long)o[1], (unsigned long long)o[2],
		        (unsigned long long)o[3], (unsigned long long)o[4]);
	}
	fprintf(stderr, "[FLATMAP-CENSUS] EFF flat_remap_writes=%llu top_overflow=%llu -- "
	        "#1621's BLIND-REMAP is served=FLAT x REMAP above\n",
	        (unsigned long long)s_fmc_eff_flat_remap_writes,
	        (unsigned long long)s_fmc_eff_top_overflow);
	/* Top pages by access count among flat non-identity accesses (selection, not sort
	 * of the whole table: NS_FMC_EFF_TOP_PRINT passes over 2048 entries at exit). */
	static uint8_t printed[NS_FMC_EFF_TOP];
	for (int i = 0; i < NS_FMC_EFF_TOP_PRINT; ++i) {
		int best = -1;
		for (int j = 0; j < NS_FMC_EFF_TOP; ++j)
			if (s_fmc_eff_top[j].used && !printed[j] &&
			    (best < 0 || s_fmc_eff_top[j].n > s_fmc_eff_top[best].n))
				best = j;
		if (best < 0) break;
		printed[best] = 1;
		const NsFmcEffTop &t = s_fmc_eff_top[best];
		fprintf(stderr, "[FLATMAP-CENSUS] EFF top#%d page=%08x class=%s src=%s pa=%08x "
		        "owner=%s n=%llu writes=%llu lane=%s region=%s first_pc=%08x first_t_ms=%llu\n",
		        i, t.page, ns_fmc_eff_name[t.cls], ns_fmc_eff_src_name[t.src], t.pa,
		        t.cls == NS_FMC_EFF_REMAP ? ns_fmc_own_name[t.owner] : "-",
		        (unsigned long long)t.n, (unsigned long long)t.writes,
		        ns_fmc_lane_name[t.lane], ns_fmc_reg_name[ns_fmc_eff_region(t.page)],
		        t.pc, (unsigned long long)t.first_ms);
	}
	fprintf(stderr, "[FLATMAP-CENSUS] EFF END\n");
}

/* ===========================================================================
 * #1621 S0 -- the census extended to every lane: NS_M18_FLATMAP_CENSUS_LANES.
 * Sub-gate of NS_M18_FLATMAP_CENSUS (read only when that is =1); a comma list of
 * ijit, jit, hle, fetch, split, or "all".  DEFAULT EMPTY: with only the parent
 * gate armed the run is exactly #1976's interpreter tally.  Design:
 * docs/newworld-boot/I1621-TRANSLATION-DESIGN.md §6 S0 and §7 "What the JIT/ijit
 * census extension needs".
 *
 * WHY (technical).  #1976's EFF tally sees only the interpreter.  V2 (#1621,
 * 2026-09-23) left 596,531,444 ijit scalar accesses, every legacy-JIT access,
 * every host HLE accessor and every instruction fetch UNCOUNTED -- and the
 * design's staging rule (§3.1) is about AGREEMENT between lanes, which one lane
 * cannot measure.  Each lane below bumps a per-page counter
 * (fmc_lanes_core.h); once per epoch the counters drain, each touched page is
 * classified against the SAME effective map (DBAT -> PTE -> NK FlatPageList)
 * #1976 uses, and the host frame every lane served it at is compared (the
 * split-view census).
 * WHY (plain).  "The interpreter reads the wrong place" was one lane's answer.
 * This asks every lane the same question, and asks whether two lanes ever
 * disagree about where one guest page lives.
 *
 * OBSERVER ONLY.  Every hook takes its inputs by value and returns void; the
 * emitted JIT sequence saves and restores NZCV, x10 and x11 and writes only the
 * census arrays.  Nothing here changes a route, a base, or an exception.
 *
 * ⛔ Limits, to state with any reading:
 *  - Classification is per PAGE PER EPOCH, at drain (up to one epoch stale), and
 *    the window is epoch-granular: an epoch that straddles the window edge is
 *    counted by where its drain falls.
 *  - ijit-handoff is NOT served by the ijit: CANONICAL_SLOW and MMIO_SLOW verdicts
 *    re-execute in the interpreter, whose own tally counts them again.
 *  - jit-*-alt counts accesses whose host base differs from the block's own base
 *    (the VM-shadow EMU selection for blue/canonical blocks; the EDP or #1882
 *    redirect for arena blocks).
 *  - hle-acc is every host vm_do_get_real_address_width() resolution inside an
 *    EmulOp/native-op handler on the CPU thread (nested guest execution
 *    excluded); its read/write split is unknown (all filed as reads), and it
 *    includes vm_guest_buffer's fast path, which hle-res-fast counts once per
 *    CALL as well.  DR is the trapping context's MSR, captured at handler entry.
 *  - fetch lanes are IR=1 block dispatches (legacy JIT, ijit, decode cache) or
 *    instruction fetches (do_interpret); IR=0 is counted, not classified.  The
 *    ijit and do_interpret-ISI fetches are translated by their own sessions, so a
 *    REMAP there names the map, not a blind fetch.
 *  - Addresses, not contents; blind to PP and R/C (as #1976).
 * ------------------------------------------------------------------------- */
#include "fmc_lanes_core.h"
#include <pthread.h>

enum NsFlLane {
	/* data lanes whose classes are counted HERE */
	FL_IJIT_NATMEM = 0, FL_IJIT_EMU, FL_IJIT_HANDOFF,
	FL_JIT_ARENA_SAME, FL_JIT_ARENA_ALT, FL_JIT_BLUE_SAME, FL_JIT_BLUE_ALT,
	FL_JIT_CANON_SAME, FL_JIT_CANON_ALT,
	FL_HLE_ACC, FL_HLE_RES_FAST, FL_HLE_RES_XLATE,
	/* interpreter: split feed only (its classes are #1976's EFF tally above) */
	FL_INTERP_NATMEM, FL_INTERP_EMU, FL_INTERP_LOGICAL, FL_INTERP_XLATE,
	FL_DATA_LANES,
	/* fetch lanes */
	FL_F_INTERP_CACHED = FL_DATA_LANES, FL_F_INTERP_DIRECT, FL_F_INTERP_ISI,
	FL_F_JIT_DISPATCH, FL_F_JIT_COMPILE, FL_F_IJIT,
	FL_LANES
};
static_assert(FL_DATA_LANES == fmc::DATA_LANES, "the split table keeps one bit per data lane");
static_assert(FL_JIT_ARENA_SAME == fmc::LANE_JIT_ARENA_SAME && FL_JIT_BLUE_SAME == fmc::LANE_JIT_BLUE_SAME &&
              FL_JIT_CANON_SAME == fmc::LANE_JIT_CANON_SAME && FL_JIT_ARENA_ALT == FL_JIT_ARENA_SAME + 1 &&
              FL_JIT_BLUE_ALT == FL_JIT_BLUE_SAME + 1 && FL_JIT_CANON_ALT == FL_JIT_CANON_SAME + 1,
              "the JIT emitter bakes these lane ids (fmc_lanes_core.h)");
static const char *const ns_fl_lane_name[FL_LANES] = {
	"ijit-natmem", "ijit-emu", "ijit-handoff",
	"jit-arena-same", "jit-arena-alt", "jit-blue-same", "jit-blue-alt",
	"jit-canon-same", "jit-canon-alt",
	"hle-acc", "hle-res-fast", "hle-res-xlate",
	"interp-natmem", "interp-emu", "interp-logical", "interp-xlate",
	"fetch-interp-cached", "fetch-interp-direct", "fetch-interp-isi",
	"fetch-jit-dispatch", "fetch-jit-compile", "fetch-ijit" };
/* Which host view a lane's access used, to find the frame it reached. */
enum NsFlView { FLV_NONE = 0, FLV_NATMEM, FLV_NATMEM_CONSULT, FLV_EMU, FLV_LOGICAL,
                FLV_XLATE, FLV_OTHER };
static const uint8_t ns_fl_view[FL_DATA_LANES] = {
	FLV_NATMEM, FLV_EMU, FLV_NONE,
	FLV_EMU, FLV_OTHER, FLV_NATMEM, FLV_EMU, FLV_NATMEM, FLV_EMU,
	FLV_NATMEM_CONSULT, FLV_NATMEM_CONSULT, FLV_XLATE,
	FLV_NATMEM_CONSULT, FLV_EMU, FLV_LOGICAL, FLV_XLATE };
/* Served flat = the host address is EA plus a fixed base (no architectural walk). */
static const uint8_t ns_fl_flat[FL_DATA_LANES] = {
	1, 1, 0,  1, 1, 1, 1, 1, 1,  1, 1, 0,  1, 1, 1, 0 };
static inline bool ns_fl_counts_classes(unsigned lane)
{
	return lane < FL_INTERP_NATMEM;
}

/* Arming.  Bit per group; resolved once at static init with the parent gate. */
enum { FLG_IJIT = 1, FLG_JIT = 2, FLG_HLE = 4, FLG_FETCH = 8, FLG_SPLIT = 16 };
static unsigned s_fl_groups;
extern "C" {
/* Read by the JIT at TRANSLATION time (ppc-jit.cpp emit_fmc_jit_lane): nonzero
 * only when the jit group is armed, so an unarmed translation emits nothing. */
volatile uint32_t ns_fl_jit_armed = 0;
volatile uint32_t ns_fl_jit_flush_pending = 0;   /* consumed at the dispatcher (ppc-cpu.cpp) */
/* #2967: the census lane's flush request, through the shared request (wake bit). */
extern "C" void ns_fl_request_jit_flush(void)
{
	ns_jit_flush_latch_request(&ns_fl_jit_flush_pending, 1u, NS_JIT_LATCH_FL);
}
/* Cheap flags for the ppc-cpu.cpp hot loops (one load each when off). */
volatile uint32_t ns_fl_fetch_on = 0;            /* fetch group armed */
volatile uint32_t ns_fl_tick_on = 0;             /* any group armed: dispatcher drives the clock */
uint64_t ns_fl_jit_sites = 0, ns_fl_jit_sites_refused = 0, ns_fl_jit_words = 0;
uint64_t ns_fl_jit_dr0[FL_DATA_LANES][2];        /* emitted DR=0 bumps */
uint64_t ns_fl_jit_straddle[FL_DATA_LANES][2];   /* emitted 4 KiB-straddle bumps (DR=1) */
/* HLE scope: nonzero only inside an armed EmulOp/native-op handler (glue). */
volatile uint32_t ns_fl_hle_scope = 0;
uint32_t ns_fl_hle_res_armed = 0;                /* read by vm_guest_buffer.cpp */
}
static uint32_t s_fl_hle_msr;
static pthread_t s_fl_hle_thread;
static uint64_t s_fl_hle_other_thread, s_fl_hle_scopes;

static fmc::PageCounts s_fl_pc[FL_LANES][2];
static uint64_t s_fl_dr0[FL_LANES];              /* C-side DR=0 / IR=0 notes */
static uint64_t s_fl_prewin[FL_LANES];
static uint64_t s_fl_unclassified[FL_LANES];
/* [lane][phase][region][class]; rw split kept for writes only. */
static uint64_t s_fl_acc[FL_LANES][2][fmc::REGS][NS_FMC_EFF_CLASSES];
static uint64_t s_fl_acc_w[FL_LANES][2][NS_FMC_EFF_CLASSES];
static uint64_t s_fl_remap_src[FL_LANES][2][NS_FMC_EFF_SRCS];   /* [lane][phase][src] */
static uint64_t s_fl_in_window[FL_LANES];
/* In-band positive control per data lane: DR=1 accesses to logical page 0 (the
 * low-memory globals: $16A Ticks, $AF0 DSErrCode...) that classify REMAP to
 * 0x00004000 inside the window.  Page 0 is known-REMAP on every live bank table
 * of this ROM family (I1882 §1; the #1976 decoder control reads the same page). */
static uint64_t s_fl_ctl_page0[FL_LANES];
/* The known-answer anchors (fmc_lanes_core.h "known-answer anchors"): in-window
 * accesses per lane whose page lies in an anchor's domain, split by whether the
 * classification agreed with the anchor.  A lane is witnessed by an anchor with
 * agreements and no contradiction; the first contradiction per (lane, anchor) is
 * kept so a failed control names its page. */
static_assert(fmc::CLS_IDENTITY == NS_FMC_EFF_IDENTITY && fmc::CLS_REMAP == NS_FMC_EFF_REMAP &&
              fmc::CLS_NONRESIDENT == NS_FMC_EFF_NONRESIDENT && fmc::CLS_UNMAPPED == NS_FMC_EFF_UNMAPPED &&
              fmc::CLS_UNDECIDABLE == NS_FMC_EFF_UNDECIDABLE, "anchor classes mirror NsFmcEffClass");
static_assert(fmc::SRC_BAT == NS_FMC_EFF_SRC_BAT && fmc::SRC_PTE == NS_FMC_EFF_SRC_PTE &&
              fmc::SRC_PAGELIST == NS_FMC_EFF_SRC_PAGELIST && fmc::SRC_NONE == NS_FMC_EFF_SRC_NONE,
              "anchor sources mirror NsFmcEffSrc");
/* Served frame against the map's frame, for REMAP pages of the class-counted data
 * lanes: did the lane's host view reach the SAME storage as NATMEM + PA (the
 * physical frame the guest's map names), or another frame (BLIND-REMAP)?  Keys are
 * Mach VM (object, offset) pairs (fmc::host_frame_key), so this MEASURES where each
 * view's bytes live instead of assuming FLAT == blind.  What it does NOT measure:
 * which view a lane used -- that is the lane's static view (ns_fl_view), e.g. the
 * jit _same/_alt split says whether x10 differed from the block base, and the
 * view table names what the other base is.  [lane][phase][region][k], k = 0 served
 * at PA, 1 blind (another frame), 2 unknown (a key could not be read, or the
 * lane's view is not modelled). */
enum { FL_SV_AT_PA = 0, FL_SV_BLIND, FL_SV_UNKNOWN, FL_SV_KINDS };
/* #1621 S1a witness: in-window DR=1 WRITES whose served frame is one of the
 * physical PPC vector pages [0,0x3000) (the #1277 collision: a logical write
 * landing on the real-mode vector page).  Counted for every data lane with a
 * modelled view, over logical pages [0,0x10000) only -- the pages a flat or
 * consult route can put there; a PTE that sends a high logical page to
 * physical 0..2 is NOT seen.  domain = the in-window DR=1 writes to those
 * logical pages (the zero rule's traffic witness).  hle-acc's writes are filed
 * as reads (its limit), so host writes are not in this count. */
enum : uint32_t { FL_PL_DOMAIN_END = 0x00010000u, FL_PL_PHYS_END = 0x3000u };
static uint64_t s_fl_phys_low_w[FL_DATA_LANES], s_fl_phys_low_domain[FL_DATA_LANES];
static uint64_t s_fl_phys_low_unknown;
static uint64_t s_fl_remap_served[FL_LANES][2][fmc::REGS][FL_SV_KINDS];
/* #1621: S0's REG_LOW continues to 0x00eff000, beyond S1a's 0x00c00000
 * boundary.  Keep a generic, per-phase LOW12 row so VM-on post-publish
 * traffic has its own denominator, and the VM-off S1a pair can attribute its
 * own range.  A pre-publish anchor cannot certify a post-publish zero.  The
 * static S1a alias itself is VM-off only; these observer counts do not enable
 * it or establish a boot-speed effect. */
struct NsFlLow12Row {
	uint64_t classified, unclassified, remap;
	uint64_t anchor_agree[2], anchor_contra[2];
	uint64_t served[FL_SV_KINDS];
};
static NsFlLow12Row s_fl_low12[FL_DATA_LANES][2][2]; /* shadow phase, S1a route */
static uint64_t s_fl_low12_dropped[FL_DATA_LANES];
static uint64_t s_fl_low12_transition_drains;
static int s_fl_low12_last_shadow = -1, s_fl_low12_last_alias = -1;
static uint64_t s_fl_anchor_agree[FL_LANES][fmc::ANCHORS];
static uint64_t s_fl_anchor_contra[FL_LANES][fmc::ANCHORS];
struct NsFlAnchorBad { uint32_t page, pa, pl_frame; uint8_t cls, src, used; };
static NsFlAnchorBad s_fl_anchor_bad[FL_LANES][fmc::ANCHORS];
struct NsFlTop { uint32_t page, pa; uint64_t n, w; uint8_t cls, used; };
enum { FL_TOP = 64 };
static NsFlTop s_fl_top[FL_LANES][FL_TOP];
static uint64_t s_fl_top_overflow[FL_LANES];

/* Split-view census. */
static fmc::SplitTable s_fl_split;
static fmc::FrameKeyCache *s_fl_keys;
static uint32_t s_fl_epoch_tag = 1;              /* 0 is the table's "empty" */
static uint64_t s_fl_split_pages, s_fl_split_again, s_fl_split_unknown_key;
static uint64_t s_fl_split_pair[FL_DATA_LANES][FL_DATA_LANES];
static uint64_t s_fl_split_region[fmc::REGS];
struct NsFlSplitEx { uint32_t page; uint8_t a, b; uint64_t ka, kb; uint64_t t_ms; };
enum { FL_SPLIT_EX = 24 };
static NsFlSplitEx s_fl_split_ex[FL_SPLIT_EX];
static unsigned s_fl_split_ex_n;
static int s_fl_split_ctl = -1;                  /* -1 not run, 0 FAIL, 1 PASS, 2 UNAVAILABLE */
static uint64_t s_fl_split_ctl_k[4];

/* Drain bookkeeping. */
static uint64_t s_fl_tick, s_fl_now_ms, s_fl_drains, s_fl_drain_ns;
static uint32_t s_fl_last_epoch = 0xffffffffu;
static uint64_t s_fl_walks, s_fl_budget_hit_ms;
struct NsFlMemo { uint32_t key, drain; uint32_t pa, pl_frame; uint8_t cls, src; int8_t pl_state; };
enum { FL_MEMO = 65536 };
static NsFlMemo *s_fl_memo;
static int s_fl_fetch_ctl_cls = -1, s_fl_fetch_ctl_src = -1;
static uint32_t s_fl_fetch_ctl_pa;
/* Q9: the first DR=1 data access each C lane saw, against SDR1 at that moment. */
static uint64_t s_fl_first_dr1_ms[2];            /* 0 = interpreter, 1 = ijit */
static uint32_t s_fl_first_dr1_sdr1[2], s_fl_first_dr1_ea[2];
static int s_fl_first_dr1_seen[2];
/* Reconciliation witnesses (counted from arm, as the receipts they match are). */
static uint64_t s_fl_interp_arena_dr1_seen, s_fl_interp_arena_dr1_prewin;
static uint64_t s_fl_ijit_seen;
static uint64_t s_fl_interp_iters;               /* == ns_arena_work LANE_INTERP_INSN */
/* CPU-thread reconciliation snapshots, taken at every non-exit drain
 * (fmc_lanes_core.h PairSnap): do_interpret census iterations against
 * LANE_INTERP_INSN, and every array's notes against what drained out. */
static fmc::PairSnap s_fl_snap_interp;
static fmc::PairSnap s_fl_snap_arrays;
static unsigned s_fl_snap_arrays_bad_lane, s_fl_snap_arrays_bad_rw;

extern "C" uint64_t ns_fl_interp_blocks_total(void);   /* ppc-cpu.cpp, rgn_interp_blocks sum */
extern "C" uint64_t ns_fl_arena_work_interp_insn(void);   /* ppc-cpu.cpp */

static inline bool ns_fl_on(unsigned g) { return (s_fl_groups & g) != 0; }

/* The instruction-side twin of ns_fmc_eff_classify: IBAT, then SR + HTAB PTE
 * (paged_mmu_translate_instruction), then the NK FlatPageList frame. */
static int ns_fl_fetch_classify(uint32_t page, uint32_t *out_pa, int *out_src)
{
	*out_pa = 0; *out_src = NS_FMC_EFF_SRC_NONE;
	paged_mmu_arch_state_t st;
	if (!pml_live_try_arch_state(&st) || st.sdr1 == 0)
		return NS_FMC_EFF_UNDECIDABLE;
	uint32_t pa = page;
	if (paged_mmu_translate_instruction(st.sr, st.bat, st.sdr1, page, 1u, &pa)) {
		*out_pa = pa & 0xfffff000u;
		*out_src = fmc::ibat_hit(st.bat, page, NULL) ? NS_FMC_EFF_SRC_BAT : NS_FMC_EFF_SRC_PTE;
		return *out_pa == page ? NS_FMC_EFF_IDENTITY : NS_FMC_EFF_REMAP;
	}
	const uint32_t htaborg = st.sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((st.sdr1 & 0x1ffu) + 1u) << 16;
	const uint32_t kdp = ns_nk_live_kdp_base(st.sdr1);
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	if (!flat || (flat & 3u) || flat < RAMBase || (uint64_t)flat + (uint64_t)entries * 4u > ram_top)
		return NS_FMC_EFF_UNDECIDABLE;
	if ((page >> 12) >= entries)
		return NS_FMC_EFF_UNMAPPED;
	uint32_t frame = 0;
	const int pl = NsVmFlatPageDecode(vm_phys_read_memory_4(flat + (page >> 12) * 4u),
	                                  htaborg, htab_bytes, ns_fmc_eff_read32, 0, &frame);
	if (pl == 1) {
		*out_pa = frame; *out_src = NS_FMC_EFF_SRC_PAGELIST;
		return frame == page ? NS_FMC_EFF_IDENTITY : NS_FMC_EFF_REMAP;
	}
	return pl == 0 ? NS_FMC_EFF_NONRESIDENT : NS_FMC_EFF_UNDECIDABLE;
}

/* One classification per (page, side) per drain, charged to the lanes' own walk
 * budget (NS_M18_FLATMAP_CENSUS_EFF_BUDGET's value, counted separately so the
 * interpreter tally is never starved by these lanes).  Returns -1 when the
 * budget is spent: the caller files the count as unclassified. */
/* The NK FlatPageList's own verdict for `page` (fmc::PL_*), read independently of
 * the HTAB: the PTE_PL anchor compares a PTE-served frame against it.  Evidence
 * only; the same KDP fields ns_fmc_eff_classify reads. */
static int ns_fl_pagelist_lookup(uint32_t page, uint32_t *frame)
{
	*frame = 0;
	const uint32_t sdr1 = pml_live_get_sdr1();
	if (!sdr1)
		return fmc::PL_UNDECIDABLE;
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((sdr1 & 0x1ffu) + 1u) << 16;
	const uint32_t kdp = ns_nk_live_kdp_base(sdr1);
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	if (!flat || (flat & 3u) || flat < RAMBase || (uint64_t)flat + (uint64_t)entries * 4u > ram_top)
		return fmc::PL_UNDECIDABLE;
	if ((page >> 12) >= entries)
		return fmc::PL_UNCOVERED;
	const int pl = NsVmFlatPageDecode(vm_phys_read_memory_4(flat + (page >> 12) * 4u),
	                                  htaborg, htab_bytes, ns_fmc_eff_read32, 0, frame);
	return pl == 1 ? fmc::PL_FRAME : pl == 0 ? fmc::PL_NONRESIDENT : fmc::PL_UNDECIDABLE;
}

static int ns_fl_classify(uint32_t page, bool fetch, uint32_t *pa, int *src,
                          int *pl_state, uint32_t *pl_frame)
{
	const uint32_t key = ((page >> 12) + 1u) | (fetch ? 0x80000000u : 0u);
	const unsigned i = ((key * 2654435761u) >> 16) & (FL_MEMO - 1u);
	NsFlMemo &m = s_fl_memo[i];
	*pl_state = fmc::PL_UNDECIDABLE; *pl_frame = 0;
	if (m.key == key && m.drain == (uint32_t)s_fl_drains) {
		*pa = m.pa; *src = m.src; *pl_state = m.pl_state; *pl_frame = m.pl_frame;
		return m.cls;
	}
	if (!PagedMmuEnabled() || pml_live_get_sdr1() == 0) {
		*pa = 0; *src = NS_FMC_EFF_SRC_NONE;
		return NS_FMC_EFF_UNDECIDABLE;
	}
	if (s_fl_walks >= s_fmc_eff_budget) {
		if (!s_fl_budget_hit_ms) s_fl_budget_hit_ms = s_fl_now_ms ? s_fl_now_ms : 1u;
		return -1;
	}
	++s_fl_walks;
	const int cls = fetch ? ns_fl_fetch_classify(page, pa, src) : ns_fmc_eff_classify(page, pa, src);
	/* Only a PTE-served page needs the list's independent verdict (PTE_PL anchor). */
	if (*src == NS_FMC_EFF_SRC_PTE)
		*pl_state = ns_fl_pagelist_lookup(page, pl_frame);
	m.key = key; m.drain = (uint32_t)s_fl_drains; m.pa = *pa;
	m.cls = (uint8_t)cls; m.src = (uint8_t)*src;
	m.pl_state = (int8_t)*pl_state; m.pl_frame = *pl_frame;
	return cls;
}

/* The host address a lane's view reached for `page` (0 = unknown). */
static uint64_t ns_fl_view_host(unsigned view, uint32_t page, int cls, int src, uint32_t pa)
{
	switch (view) {
	case FLV_NATMEM:
		return (uint64_t)VMBaseDiff + page;
	case FLV_NATMEM_CONSULT:
		/* #1621 S1a: under the alias every host VM-API access below LOW_END goes to
		 * the alias view (vm.hpp vm_do_get_real_address_width), before the consult. */
		if (ns_s1_low_armed != 0 && page < s1::LOW_END && ns_m18_natmem_emu_base)
			return ns_m18_natmem_emu_base + page;
		return (uint64_t)VMBaseDiff +
			((PagedMmuEnabled() && g_paged_mmu_active) ? pml_live_consult_ea(page) : page);
	case FLV_EMU:
		return ns_m18_natmem_emu_base ? ns_m18_natmem_emu_base + page : 0u;
	case FLV_LOGICAL:
		return ns_m18_natmem_logical_base ? ns_m18_natmem_logical_base + page : 0u;
	case FLV_XLATE:
		/* A translated route served the PA only if a BAT or PTE existed; a
		 * page-list-only page takes a DSI instead, and no frame was served. */
		return (cls == NS_FMC_EFF_IDENTITY || cls == NS_FMC_EFF_REMAP) &&
			(src == NS_FMC_EFF_SRC_BAT || src == NS_FMC_EFF_SRC_PTE)
			? (uint64_t)VMBaseDiff + pa : 0u;
	default:
		return 0;
	}
}

/* Split-instrument decoder control: a byte the NATMEM_EMU mirror shares with
 * NATMEM must give one key, and two different NATMEM frames two keys.  Printed
 * as the split verdict's precondition; FAIL makes every split count UNMEASURED. */
static void ns_fl_split_control(void)
{
	if (!ns_m18_natmem_emu_base) { s_fl_split_ctl = 2; return; }
	s_fl_split_ctl_k[0] = fmc::host_frame_key((void *)(uintptr_t)(VMBaseDiff + 0x68080000u));
	s_fl_split_ctl_k[1] = fmc::host_frame_key((void *)(uintptr_t)(ns_m18_natmem_emu_base + 0x68080000u));
	s_fl_split_ctl_k[2] = fmc::host_frame_key((void *)(uintptr_t)(VMBaseDiff + 0x00001000u));
	s_fl_split_ctl_k[3] = fmc::host_frame_key((void *)(uintptr_t)(VMBaseDiff + 0x00002000u));
	s_fl_split_ctl = (s_fl_split_ctl_k[0] && s_fl_split_ctl_k[0] == s_fl_split_ctl_k[1] &&
	                  s_fl_split_ctl_k[2] && s_fl_split_ctl_k[3] &&
	                  s_fl_split_ctl_k[2] != s_fl_split_ctl_k[3]) ? 1 : 0;
}

static void ns_fl_top_note(unsigned lane, uint32_t page, uint32_t pa, int cls, uint64_t n, uint64_t w)
{
	const unsigned h = ((page >> 12) * 2654435761u) >> 26;
	for (unsigned probe = 0; probe < 8; ++probe) {
		NsFlTop &t = s_fl_top[lane][(h + probe) & (FL_TOP - 1u)];
		if (t.used && t.page == page && t.cls == cls) { t.n += n; t.w += w; t.pa = pa; return; }
		if (!t.used) { t.used = 1; t.page = page; t.pa = pa; t.cls = (uint8_t)cls; t.n = n; t.w = w; return; }
	}
	s_fl_top_overflow[lane] += n;
}

/* Drain every lane's counters.  Runs on the CPU thread only (guest memory is
 * read by the classifier), at an epoch change and once at exit. */
/* exit_tail: the report's final drain.  It runs from atexit, and on a fatal
 * exit (SIGSEGV -> QuitEmulator -> exit) guest RAM is already released, so a
 * classification walk there faults inside the report -- MEASURED 2026-09-24,
 * #1621 S0 runs L2/L3: htab_walk read physical 0fe01000 after Quit and the
 * whole LANES report was lost.  So the tail since the last epoch is counted
 * (notes still reconcile with drained) but filed as exit_tail, never walked. */
static uint64_t s_fl_exit_tail[FL_LANES];
static void ns_fl_drain(bool exit_tail = false)
{
	/* The census's own guest reads (page list, PTEs) must never be filed as HLE
	 * accesses: the drain can run from inside a handler's tick. */
	const uint32_t hle_saved = ns_fl_hle_scope;
	ns_fl_hle_scope = 0;
	struct timespec a, b;
	const bool timed = clock_gettime(CLOCK_MONOTONIC, &a) == 0;
	++s_fl_drains;
	const bool in_window = s_fl_now_ms >= s_fmc_open_ms &&
		(s_fmc_close_ms == 0 || s_fl_now_ms < s_fmc_close_ms);
	const unsigned phase = ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u;
	const unsigned alias = ns_s1_low_armed != 0 ? 1u : 0u;
	/* Per-page counters do not retain the phase of each note.  An epoch
	 * spanning shadow publication or S1a activation therefore belongs to
	 * neither route.  Exclude it from LOW12, including the first epoch whose
	 * starting state is unknown; later stable epochs alone may certify zero.
	 * Both state transitions are one-way during guest execution. */
	const bool low12_transition = s_fl_low12_last_shadow < 0 ||
		s_fl_low12_last_shadow != (int)phase || s_fl_low12_last_alias != (int)alias;
	if (!exit_tail) {
		s_fl_low12_last_shadow = (int)phase;
		s_fl_low12_last_alias = (int)alias;
		if (low12_transition) ++s_fl_low12_transition_drains;
	}
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	if (!exit_tail && s_fl_keys && s_fl_split_ctl < 0)
		ns_fl_split_control();
	/* The page-0 decoder control is the interpreter tally's (ns_fmc_eff_controls,
	 * run on its first walk).  On an arm where the interpreter tally never walks
	 * -- e.g. VM off, where no arena DR=1 access may reach it -- every lane would
	 * print UNMEASURED(decoder) for a control that simply never ran.  So the
	 * lanes run the same control themselves, once, when a map exists. */
	if (!exit_tail && !s_fmc_eff_ctl_done && PagedMmuEnabled() && pml_live_get_sdr1() != 0)
		ns_fmc_eff_controls();
	++s_fl_epoch_tag;
	if (!s_fl_epoch_tag) s_fl_epoch_tag = 1;
	for (unsigned lane = 0; lane < FL_LANES; ++lane) {
		const bool fetch = lane >= FL_DATA_LANES;
		for (unsigned rw = 0; rw < 2; ++rw) {
			fmc::PageCounts &pc = s_fl_pc[lane][rw];
			if (!pc.cells) continue;
			fmc::drain(pc, [&](uint32_t pidx, uint32_t n) {
				const uint32_t page = pidx << 12;
				if (exit_tail) { s_fl_exit_tail[lane] += n; return; }
				if (!in_window) { s_fl_prewin[lane] += n; return; }
				s_fl_in_window[lane] += n;
				NsFlLow12Row *low12 = !fetch && page < s1::LOW_END && !low12_transition
					? &s_fl_low12[lane][phase][alias] : NULL;
				if (!fetch && page < s1::LOW_END && low12_transition)
					s_fl_low12_dropped[lane] += n;
				uint32_t pa = 0, pl_frame = 0; int src = NS_FMC_EFF_SRC_NONE, pl_state = fmc::PL_UNDECIDABLE;
				const int cls = ns_fl_classify(page, fetch, &pa, &src, &pl_state, &pl_frame);
				if (cls < 0) {
					s_fl_unclassified[lane] += n;
					if (low12) low12->unclassified += n;
					return;
				}
				if (low12) {
					low12->classified += n;
					unsigned agree = 0, contra = 0;
					fmc::anchor_eval(page, cls, src, pa, pl_state, pl_frame, &agree, &contra);
					for (unsigned a = 0; a < 2; ++a) {
						if (agree & (1u << a)) low12->anchor_agree[a] += n;
						if (contra & (1u << a)) low12->anchor_contra[a] += n;
					}
					if (cls == NS_FMC_EFF_REMAP) {
						low12->remap += n;
					}
				}
				if (fetch || ns_fl_counts_classes(lane)) {
					unsigned agree = 0, contra = 0;
					fmc::anchor_eval(page, cls, src, pa, pl_state, pl_frame, &agree, &contra);
					for (unsigned a = 0; a < fmc::ANCHORS; ++a) {
						if (agree & (1u << a)) s_fl_anchor_agree[lane][a] += n;
						if (contra & (1u << a)) {
							s_fl_anchor_contra[lane][a] += n;
							NsFlAnchorBad &bad = s_fl_anchor_bad[lane][a];
							if (!bad.used) {
								bad.used = 1; bad.page = page; bad.pa = pa; bad.pl_frame = pl_frame;
								bad.cls = (uint8_t)cls; bad.src = (uint8_t)src;
							}
						}
					}
				}
				if (!fetch && lane < FL_DATA_LANES && ns_fl_on(FLG_SPLIT) &&
				    ns_fl_view[lane] != FLV_NONE && ns_fl_view[lane] != FLV_OTHER) {
					const uint64_t host = ns_fl_view_host(ns_fl_view[lane], page, cls, src, pa);
					const uint64_t key = host ? s_fl_keys->lookup((void *)(uintptr_t)host,
					                                              s_fl_epoch_tag) : 0u;
					unsigned fl = 0; uint64_t fk = 0;
					const int r = fmc::split_note(s_fl_split, pidx, key, lane,
					                              s_fl_epoch_tag, &fl, &fk);
					if (r == fmc::SPLIT_UNKNOWN_KEY) ++s_fl_split_unknown_key;
					else if (r == fmc::SPLIT_AGAIN) ++s_fl_split_again;
					else if (r == fmc::SPLIT_NEW) {
						++s_fl_split_pages;
						++s_fl_split_pair[fl < FL_DATA_LANES ? fl : 0][lane];
						++s_fl_split_region[fmc::region_of(page, ram_top)];
						if (s_fl_split_ex_n < FL_SPLIT_EX) {
							NsFlSplitEx &e = s_fl_split_ex[s_fl_split_ex_n++];
							e.page = page; e.a = (uint8_t)fl; e.b = (uint8_t)lane;
							e.ka = fk; e.kb = key; e.t_ms = s_fl_now_ms;
						}
					}
				}
				if (!fetch && rw && page < FL_PL_DOMAIN_END && s_fl_keys && lane < FL_DATA_LANES &&
				    ns_fl_view[lane] != FLV_NONE && ns_fl_view[lane] != FLV_OTHER) {
					s_fl_phys_low_domain[lane] += n;
					const uint64_t host = ns_fl_view_host(ns_fl_view[lane], page, cls, src, pa);
					const uint64_t k = host ? s_fl_keys->lookup((void *)(uintptr_t)host, s_fl_epoch_tag) : 0u;
					bool hit = false, known = k != 0;
					for (uint32_t ph = 0; known && ph < FL_PL_PHYS_END; ph += 0x1000u) {
						const uint64_t kp = s_fl_keys->lookup((void *)(uintptr_t)((uint64_t)VMBaseDiff + ph),
						                                      s_fl_epoch_tag);
						if (!kp) known = false;
						else if (kp == k) hit = true;
					}
					if (!known) s_fl_phys_low_unknown += n;
					else if (hit) s_fl_phys_low_w[lane] += n;
				}
				if (!fetch && !ns_fl_counts_classes(lane)) {
					/* Interpreter rows are split-feed only in the old census, so
					 * LOW12 resolves their served frame here.  Other data lanes
					 * reuse their existing REMAP-served resolution below. */
					if (low12 && cls == NS_FMC_EFF_REMAP) {
						unsigned sv = FL_SV_UNKNOWN;
						const unsigned view = ns_fl_view[lane];
						if (s_fl_keys && view != FLV_NONE && view != FLV_OTHER) {
							const uint64_t host = ns_fl_view_host(view, page, cls, src, pa);
							const uint64_t served = host ? s_fl_keys->lookup((void *)(uintptr_t)host,
							                                              s_fl_epoch_tag) : 0u;
							const uint64_t want = s_fl_keys->lookup((void *)(uintptr_t)
							                                      ((uint64_t)VMBaseDiff + pa), s_fl_epoch_tag);
							if (served && want) sv = served == want ? FL_SV_AT_PA : FL_SV_BLIND;
						}
						low12->served[sv] += n;
					}
					return;   /* interpreter: split feed only */
				}
				s_fl_acc[lane][phase][fmc::region_of(page, ram_top)][cls] += n;
				if (rw) s_fl_acc_w[lane][phase][cls] += n;
				if (!fetch && cls == NS_FMC_EFF_REMAP && s_fl_keys) {
					unsigned sv = FL_SV_UNKNOWN;
					const unsigned view = lane < FL_DATA_LANES ? ns_fl_view[lane] : (unsigned)FLV_NONE;
					if (view != FLV_NONE && view != FLV_OTHER) {
						const uint64_t host = ns_fl_view_host(view, page, cls, src, pa);
						const uint64_t served = host ? s_fl_keys->lookup((void *)(uintptr_t)host,
						                                                 s_fl_epoch_tag) : 0u;
						const uint64_t want = s_fl_keys->lookup((void *)(uintptr_t)
						                                        ((uint64_t)VMBaseDiff + pa), s_fl_epoch_tag);
						if (served && want)
							sv = served == want ? FL_SV_AT_PA : FL_SV_BLIND;
					}
					s_fl_remap_served[lane][phase][fmc::region_of(page, ram_top)][sv] += n;
					if (low12) low12->served[sv] += n;
				} else if (!fetch && cls == NS_FMC_EFF_REMAP && low12) {
					low12->served[FL_SV_UNKNOWN] += n; /* frame-key allocation failed */
				}
				if (cls == NS_FMC_EFF_REMAP) s_fl_remap_src[lane][phase][src] += n;
				if (page == 0 && cls == NS_FMC_EFF_REMAP && pa == 0x4000u)
					s_fl_ctl_page0[lane] += n;
				if (cls != NS_FMC_EFF_IDENTITY)
					ns_fl_top_note(lane, page, pa, cls, n, rw ? n : 0);
			});
		}
	}
	if (!exit_tail && ns_fl_on(FLG_FETCH) && s_fl_fetch_ctl_cls < 0 && PagedMmuEnabled() && pml_live_get_sdr1()) {
		int src = 0; uint32_t pa = 0;
		s_fl_fetch_ctl_cls = ns_fl_fetch_classify(0u, &pa, &src);
		s_fl_fetch_ctl_src = src; s_fl_fetch_ctl_pa = pa;
	}
	/* CPU-thread reconciliation (fmc::PairSnap).  A non-exit drain runs on the CPU
	 * thread -- every note that can drain is refused off it (the HLE hooks check
	 * the thread first) -- so nothing is in flight between these reads:
	 *  - every array's notes must equal what has drained out, exactly;
	 *  - the do_interpret census must equal LANE_INTERP_INSN, exactly: the two
	 *    increments are adjacent statements in the do_interpret loop with no
	 *    census call between them (ppc-cpu.cpp, "#1621 S0: every do_interpret
	 *    iteration"), and a drain is only ever reached through a later call.
	 * The exit drain is skipped: it can run on the dump thread (ns_fl_report). */
	if (!exit_tail) {
		for (unsigned lane = 0; lane < FL_LANES; ++lane)
			for (unsigned rw = 0; rw < 2; ++rw) {
				const fmc::PageCounts &pc = s_fl_pc[lane][rw];
				if (!pc.cells) continue;
				const uint64_t bad_before = s_fl_snap_arrays.mismatches;
				s_fl_snap_arrays.take(pc.drained, *pc.total(), s_fl_now_ms);
				if (s_fl_snap_arrays.mismatches == 1 && bad_before == 0) {
					s_fl_snap_arrays_bad_lane = lane; s_fl_snap_arrays_bad_rw = rw;
				}
			}
		if (ns_fl_on(FLG_FETCH))
			s_fl_snap_interp.take(s_fl_interp_iters, ns_fl_arena_work_interp_insn(), s_fl_now_ms);
	}
	if (timed && clock_gettime(CLOCK_MONOTONIC, &b) == 0)
		s_fl_drain_ns += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec));
	ns_fl_hle_scope = hle_saved;
}

/* The lanes' clock.  Every C note ticks it; the dispatcher ticks it for the
 * emitted JIT lane (ns_fl_dispatch_tick).  The clock is read once per 4096 ticks
 * and a drain runs when the epoch number changes. */
static void ns_fmc_register_report(void);
static bool s_fl_report_registered;
static inline void ns_fl_tick(void)
{
	if (__builtin_expect(!s_fl_report_registered, 0)) {
		s_fl_report_registered = true;
		ns_fmc_register_report();
	}
	if (__builtin_expect((++s_fl_tick & 0xfffu) != 0, 1))
		return;
	s_fl_now_ms = ns_dsi_band_now_ms();
	const uint32_t ep = (uint32_t)(s_fl_now_ms / (s_fmc_eff_epoch_ms ? s_fmc_eff_epoch_ms : 1u));
	if (ep != s_fl_last_epoch) {
		s_fl_last_epoch = ep;
		ns_fl_drain();
	}
}

static inline void ns_fl_note(unsigned lane, uint32_t ea, bool write)
{
	s_fl_pc[lane][write ? 1 : 0].note(ea >> 12);
	ns_fl_tick();
}

/* ---- lane hooks ------------------------------------------------------------ */

/* Interpreter split feed: called from ns_flatmap_census_walk with the route the
 * access actually took.  DR=0 is physical and not a logical-page question. */
static void ns_fl_interp_note(uint32_t ea, uint32_t msr, VmDataRealmKind realm, bool is_write)
{
	if (!s_fl_first_dr1_seen[0] && (msr & 0x10u)) {
		s_fl_first_dr1_seen[0] = 1;
		s_fl_first_dr1_ms[0] = ns_dsi_band_now_ms();
		s_fl_first_dr1_sdr1[0] = PagedMmuEnabled() ? pml_live_get_sdr1() : 0u;
		s_fl_first_dr1_ea[0] = ea;
	}
	if (!ns_fl_on(FLG_SPLIT) || (msr & 0x10u) == 0)
		return;
	unsigned lane;
	switch (realm) {
	case VM_DATA_NATMEM_DIRECT: lane = FL_INTERP_NATMEM; break;
	case VM_DATA_EMU_DIRECT:    lane = FL_INTERP_EMU; break;
	case VM_DATA_LOGICAL_DIRECT: lane = FL_INTERP_LOGICAL; break;
	case VM_DATA_CANONICAL_SLOW: lane = FL_INTERP_XLATE; break;
	default: return;   /* MMIO, IRP, FATAL: no guest RAM frame */
	}
	ns_fl_note(lane, ea, is_write);
}

/* ijit scalar realm (ppc-jit.cpp ppc_jit_canonical_scalar_realm), placed beside
 * the [REALM-SPLIT] ijit-scalar increment and under the same condition, so
 * census_notes == that receipt's total is an exact, pre-registerable check. */
extern "C" void ns_fl_ijit_note(uint32_t ea, uint32_t msr, uint32_t kind, uint32_t write_access)
{
	++s_fl_ijit_seen;
	if ((msr & 0x10u) == 0) { ++s_fl_dr0[FL_IJIT_NATMEM]; ns_fl_tick(); return; }
	if (!s_fl_first_dr1_seen[1]) {
		s_fl_first_dr1_seen[1] = 1;
		s_fl_first_dr1_ms[1] = ns_dsi_band_now_ms();
		s_fl_first_dr1_sdr1[1] = PagedMmuEnabled() ? pml_live_get_sdr1() : 0u;
		s_fl_first_dr1_ea[1] = ea;
	}
	const unsigned lane = kind == VM_DATA_NATMEM_DIRECT ? FL_IJIT_NATMEM
		: kind == VM_DATA_EMU_DIRECT ? FL_IJIT_EMU : FL_IJIT_HANDOFF;
	ns_fl_note(lane, ea, write_access != 0);
}
extern "C" uint32_t ns_fl_ijit_armed_flag(void) { return ns_fl_on(FLG_IJIT) ? 1u : 0u; }

/* Legacy/canonical JIT emitted lanes: the cell pointers the emitter bakes in. */
extern "C" uint32_t *ns_fl_jit_cells(unsigned lane, unsigned rw)
{
	if (lane < FL_JIT_ARENA_SAME || lane > FL_JIT_CANON_ALT || rw > 1)
		return NULL;
	return s_fl_pc[lane][rw].cells;
}
/* Called at every legacy dispatch while the jit group is armed: the emitted
 * lanes have no C call of their own to drive the epoch clock. */
extern "C" void ns_fl_dispatch_tick(void)
{
	ns_fl_tick();
}

/* HLE accessor lane (vm.hpp vm_do_get_real_address_width, in handler scope). */
extern "C" void ns_fl_hle_note(uint32_t addr, uint32_t width)
{
	(void)width;
	if (!pthread_equal(pthread_self(), s_fl_hle_thread)) { ++s_fl_hle_other_thread; return; }
	if ((s_fl_hle_msr & 0x10u) == 0) { ++s_fl_dr0[FL_HLE_ACC]; return; }
	ns_fl_note(FL_HLE_ACC, addr, false);
}
/* Handlers nest (a native op's nested execute() can reach an EmulOp), so the
 * trapping MSR is kept per nesting level and restored on leave; a deeper nest
 * than the stack keeps the innermost recorded MSR and is counted. */
enum { FL_HLE_NEST = 16 };
static uint32_t s_fl_hle_msr_stack[FL_HLE_NEST];
static unsigned s_fl_hle_depth;
static uint64_t s_fl_hle_nest_overflow;
extern "C" uint32_t ns_fl_hle_scope_enter(uint32_t trapping_msr)
{
	if (!ns_fl_on(FLG_HLE))
		return 0;
	const uint32_t token = 2u | (ns_fl_hle_scope ? 1u : 0u);
	if (s_fl_hle_depth < FL_HLE_NEST)
		s_fl_hle_msr_stack[s_fl_hle_depth] = s_fl_hle_msr;
	else
		++s_fl_hle_nest_overflow;
	++s_fl_hle_depth;
	s_fl_hle_msr = trapping_msr;
	s_fl_hle_thread = pthread_self();
	ns_fl_hle_scope = 1;
	++s_fl_hle_scopes;
	return token;
}
extern "C" void ns_fl_hle_scope_leave(uint32_t token)
{
	if (!(token & 2u))
		return;
	ns_fl_hle_scope = token & 1u;
	if (s_fl_hle_depth) {
		--s_fl_hle_depth;
		if (s_fl_hle_depth < FL_HLE_NEST)
			s_fl_hle_msr = s_fl_hle_msr_stack[s_fl_hle_depth];
	}
}
extern "C" uint32_t ns_fl_hle_scope_suspend(void)
{
	const uint32_t prev = ns_fl_hle_scope;
	ns_fl_hle_scope = 0;
	return prev;
}
extern "C" void ns_fl_hle_scope_resume(uint32_t prev)
{
	ns_fl_hle_scope = prev;
}
/* HLE resolver lane (vm_guest_buffer_host_ex's single `done:` exit): one count
 * per CALL at the span's first page, by outcome.  Refusals are counted, not
 * classified (nothing was served). */
static uint64_t s_fl_hle_res_refused, s_fl_hle_res_calls;
extern "C" void ns_fl_hle_res_note(uint32_t addr, uint32_t len, int served_fast, int served_xlate)
{
	(void)len;
	++s_fl_hle_res_calls;
	/* CPU thread only: a note can drain, and the drain reads guest memory. */
	if (!pthread_equal(pthread_self(), s_fl_hle_thread)) { ++s_fl_hle_other_thread; return; }
	if (served_fast) ns_fl_note(FL_HLE_RES_FAST, addr, false);
	else if (served_xlate) ns_fl_note(FL_HLE_RES_XLATE, addr, false);
	else ++s_fl_hle_res_refused;
}

/* Fetch lanes (ppc-cpu.cpp).  IR=0 is counted, not classified. */
extern "C" void ns_fl_fetch_note(unsigned which, uint32_t pc, uint32_t msr)
{
	const unsigned lane = FL_F_INTERP_CACHED + which;
	if (lane >= FL_LANES) return;
	if ((msr & 0x20u) == 0) { ++s_fl_dr0[lane]; ns_fl_tick(); return; }
	ns_fl_note(lane, pc, false);
}
extern "C" void ns_fl_interp_iter(void) { ++s_fl_interp_iters; }
extern "C" uint32_t ns_fl_fetch_armed_flag(void) { return ns_fl_on(FLG_FETCH) ? 1u : 0u; }

/* ---- arming ---------------------------------------------------------------- */
static void ns_fl_arm(const char *spec)
{
#if !NS_ENABLE_DIAGNOSTICS
	/* Dispatcher flatmap-census tick/flush consumption is compiled out in
	 * release builds (ppc-cpu.cpp ns_m18_vm_shadow_consume_jit_flush); refuse
	 * arming here so ns_fl_tick_on, ns_fl_jit_armed, and ns_fl_jit_flush_pending
	 * stay 0 and never strand SPCFLAG_JIT_FLUSH_REQUEST. */
	if (spec && *spec) {
		fprintf(stderr, "[FLATMAP-CENSUS] LANES refused (release build; NS_ENABLE_DIAGNOSTICS=0) spec='%s'\n", spec);
		fflush(stderr);
	}
	return;
#else
	unsigned g = 0;
	if (spec && *spec) {
		const char *p = spec;
		while (*p) {
			const char *e = p;
			while (*e && *e != ',') ++e;
			const size_t n = (size_t)(e - p);
			if (n == 3 && !strncmp(p, "all", 3)) g |= FLG_IJIT | FLG_JIT | FLG_HLE | FLG_FETCH | FLG_SPLIT;
			else if (n == 4 && !strncmp(p, "ijit", 4)) g |= FLG_IJIT;
			else if (n == 3 && !strncmp(p, "jit", 3)) g |= FLG_JIT;
			else if (n == 3 && !strncmp(p, "hle", 3)) g |= FLG_HLE;
			else if (n == 5 && !strncmp(p, "fetch", 5)) g |= FLG_FETCH;
			else if (n == 5 && !strncmp(p, "split", 5)) g |= FLG_SPLIT;
			else fprintf(stderr, "[FLATMAP-CENSUS] LANES unknown group '%.*s' ignored\n", (int)n, p);
			p = *e ? e + 1 : e;
		}
	}
	/* Allocate before publishing any flag: a hook that sees its group armed may
	 * write immediately.  A failed allocation disarms that group, loudly. */
	s_fl_memo = g ? (NsFlMemo *)calloc(FL_MEMO, sizeof(NsFlMemo)) : NULL;
	if (g && !s_fl_memo) {
		fprintf(stderr, "[FLATMAP-CENSUS] LANES memo allocation FAILED -- lanes NOT armed\n");
		return;
	}
	for (unsigned lane = 0; lane < FL_LANES; ++lane) {
		const bool want =
			((lane == FL_IJIT_NATMEM || lane == FL_IJIT_EMU || lane == FL_IJIT_HANDOFF) && (g & FLG_IJIT)) ||
			(lane >= FL_JIT_ARENA_SAME && lane <= FL_JIT_CANON_ALT && (g & FLG_JIT)) ||
			(lane >= FL_HLE_ACC && lane <= FL_HLE_RES_XLATE && (g & FLG_HLE)) ||
			(lane >= FL_INTERP_NATMEM && lane < FL_DATA_LANES && (g & FLG_SPLIT)) ||
			(lane >= FL_DATA_LANES && (g & FLG_FETCH));
		if (!want) continue;
		for (unsigned rw = 0; rw < 2; ++rw)
			if (!s_fl_pc[lane][rw].alloc()) {
				fprintf(stderr, "[FLATMAP-CENSUS] LANES counter allocation FAILED lane=%s -- "
				        "lanes NOT armed\n", ns_fl_lane_name[lane]);
				return;
			}
	}
	/* The frame-key cache also serves the REMAP-served attribution of every
	 * class-counted data lane, so it is allocated for those groups too. */
	if (g & (FLG_IJIT | FLG_JIT | FLG_HLE | FLG_SPLIT)) {
		s_fl_keys = (fmc::FrameKeyCache *)calloc(1, sizeof(fmc::FrameKeyCache));
		if (!s_fl_keys)
			fprintf(stderr, "[FLATMAP-CENSUS] LANES frame-key cache allocation FAILED -- "
			        "REMAP-served prints unknown\n");
	}
	if (g & FLG_SPLIT) {
		if (!s_fl_keys || !s_fl_split.alloc()) {
			fprintf(stderr, "[FLATMAP-CENSUS] LANES split table allocation FAILED -- split NOT armed\n");
			g &= ~(unsigned)FLG_SPLIT;
		}
	}
	s_fl_groups = g;
	ns_fl_hle_res_armed = (g & FLG_HLE) ? 1u : 0u;
	ns_fl_fetch_on = (g & FLG_FETCH) ? 1u : 0u;
	if (ns_fl_fetch_on)   /* WP5 C1: its block-entry note is on the dispatcher's cold path */
		ns_dispatch_observe_arm(NS_DOBS_FL_FETCH);
	ns_fl_tick_on = g ? 1u : 0u;
	if (g & FLG_JIT) {
		ns_fl_jit_armed = 1;
		/* Blocks translated before this point carry no counters; the dispatcher
		 * discards them at its next boundary ([FLATMAP-CENSUS] JIT-FLUSH).  At
		 * static init the cache is empty, so this is a guarantee, not a cost. */
		ns_fl_request_jit_flush();
	}
	fprintf(stderr, "[FLATMAP-CENSUS] LANES REQUESTED spec='%s' armed=%s%s%s%s%s%s "
	        "(counters per 4 KiB page, drained per %llu ms epoch)\n", spec ? spec : "",
	        g ? "" : "none", (g & FLG_IJIT) ? "ijit," : "", (g & FLG_JIT) ? "jit," : "",
	        (g & FLG_HLE) ? "hle," : "", (g & FLG_FETCH) ? "fetch," : "",
	        (g & FLG_SPLIT) ? "split," : "", (unsigned long long)s_fmc_eff_epoch_ms);
#endif /* NS_ENABLE_DIAGNOSTICS */
}

/* ---- the report -------------------------------------------------------------- */
extern "C" uint64_t ns_fl_arena_work_interp_insn(void);   /* ppc-cpu.cpp */
extern "C" uint64_t ns_fl_arena_work_ijit(void);          /* ppc-cpu.cpp */

static uint64_t s_fl_pre_exit_total[FL_LANES][2];
static uint64_t s_fl_iters_at_report, s_fl_aw_pre;
static void ns_fl_report(void)
{
	if (!s_fl_groups) {
		fprintf(stderr, "[FLATMAP-CENSUS] LANES none armed (NS_M18_FLATMAP_CENSUS_LANES unset): "
		        "ijit, legacy JIT, HLE and fetch are UNCOUNTED, not 0\n");
		return;
	}
	s_fl_now_ms = ns_dsi_band_now_ms();
	/* The exit report can run on the dump thread while the CPU thread is still
	 * retiring accesses (NS_TERM_DUMP / SIGTERM drain -- the same hazard the
	 * [PACKED-GEOMETRY] snapshot lock documents).  MEASURED 2026-09-24, #1621 S0
	 * L4/L5: notes kept rising after the drain (do_interpret census vs
	 * LANE_INTERP_INSN differed by 1, and 2 / 14 arrays by <0.01%).  So the
	 * per-array check brackets the drain between two reads of each total:
	 * pre <= drained <= post is exact for everything noted before the report
	 * began; notes after `pre` are in flight and named, never folded into a 0.
	 * The CPU thread is detected by the HLE scope thread id when known. */
	for (unsigned lane = 0; lane < FL_LANES; ++lane)
		for (unsigned rw = 0; rw < 2; ++rw)
			s_fl_pre_exit_total[lane][rw] = s_fl_pc[lane][rw].cells
				? __atomic_load_n(s_fl_pc[lane][rw].total(), __ATOMIC_RELAXED) : 0u;
	const uint64_t aw_pre = ns_fl_arena_work_interp_insn();
	s_fl_iters_at_report = __atomic_load_n(&s_fl_interp_iters, __ATOMIC_RELAXED);
	s_fl_aw_pre = aw_pre;
	ns_fl_drain(true);   /* the tail since the last epoch: counted, not walked */
	char b0[32], b1[32], b2[32], b3[32];
	fprintf(stderr, "[FLATMAP-CENSUS] LANES BEGIN groups=%s%s%s%s%s drains=%llu drain_ms=%.1f "
	        "walks=%llu budget=%llu budget_hit_t_ms=%llu -- per-page counters classified at drain "
	        "against the effective map (DBAT -> PTE -> NK FlatPageList)\n",
	        ns_fl_on(FLG_IJIT) ? "ijit," : "", ns_fl_on(FLG_JIT) ? "jit," : "",
	        ns_fl_on(FLG_HLE) ? "hle," : "", ns_fl_on(FLG_FETCH) ? "fetch," : "",
	        ns_fl_on(FLG_SPLIT) ? "split," : "",
	        (unsigned long long)s_fl_drains, (double)s_fl_drain_ns / 1e6,
	        (unsigned long long)s_fl_walks, (unsigned long long)s_fmc_eff_budget,
	        (unsigned long long)s_fl_budget_hit_ms);
	const bool decoder_ok = s_fmc_eff_ctl_cls == NS_FMC_EFF_REMAP && s_fmc_eff_ctl_pa == 0x4000u;
	fprintf(stderr, "[FLATMAP-CENSUS] LANES DECODER data(page0->00004000)=%s fetch(page0 IR=1)=%s/%s/%08x "
	        "split(frame-key: EMU mirror shared, NATMEM frames distinct)=%s keys{%016llx %016llx %016llx %016llx}\n",
	        !s_fmc_eff_ctl_done ? "NEVER-RAN" : decoder_ok ? "PASS" : "FAIL",
	        s_fl_fetch_ctl_cls >= 0 ? ns_fmc_eff_name[s_fl_fetch_ctl_cls] : "NEVER-RAN",
	        s_fl_fetch_ctl_src >= 0 ? ns_fmc_eff_src_name[s_fl_fetch_ctl_src] : "-", s_fl_fetch_ctl_pa,
	        s_fl_split_ctl == 1 ? "PASS" : s_fl_split_ctl == 0 ? "FAIL" :
	        s_fl_split_ctl == 2 ? "UNAVAILABLE(no NATMEM_EMU)" : "NEVER-RAN",
	        (unsigned long long)s_fl_split_ctl_k[0], (unsigned long long)s_fl_split_ctl_k[1],
	        (unsigned long long)s_fl_split_ctl_k[2], (unsigned long long)s_fl_split_ctl_k[3]);
	/* ---- reconciliation ---- */
	{
		uint64_t rs = 0;
		for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i) rs += s_realm_split_arena_dr1[i];
		uint64_t eff = 0, uncl = 0;
		for (unsigned r = 0; r < NS_FMC_REGS; ++r)
			for (unsigned f = 0; f < 2; ++f)
				for (unsigned k = 0; k < NS_FMC_EFF_CLASSES; ++k)
					eff += s_fmc_eff_acc[1][NS_FMC_LANE_ARENA][r][f][k];
		uncl = s_fmc_eff_uncl_arena_post;
		const uint64_t part = s_fl_interp_arena_dr1_prewin + eff + uncl;
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE interp-arena-dr1 census_seen=%llu "
		        "realm_split=%llu %s; partition outside_window=%llu + in_window_classified=%llu + "
		        "unclassified=%llu = %llu %s\n",
		        (unsigned long long)s_fl_interp_arena_dr1_seen, (unsigned long long)rs,
		        fmc::reconcile(s_fl_interp_arena_dr1_seen, rs),
		        (unsigned long long)s_fl_interp_arena_dr1_prewin, (unsigned long long)eff,
		        (unsigned long long)uncl, (unsigned long long)part,
		        fmc::reconcile(part, s_fl_interp_arena_dr1_seen));
	}
#if defined(__aarch64__)
	if (ns_fl_on(FLG_IJIT)) {
		uint64_t rs = 0;
		for (unsigned i = 0; i < NS_VM_DATA_REALM_KINDS; ++i) rs += ns_canonical_scalar_realm_counts[i];
		uint64_t dr1 = 0;
		for (unsigned l = FL_IJIT_NATMEM; l <= FL_IJIT_HANDOFF; ++l)
			dr1 += *s_fl_pc[l][0].total() + *s_fl_pc[l][1].total();
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE ijit-scalar census_notes=%llu "
		        "realm_split_ijit_total=%llu %s; partition dr0=%llu + dr1=%llu = %llu %s\n",
		        (unsigned long long)s_fl_ijit_seen, (unsigned long long)rs,
		        fmc::reconcile(s_fl_ijit_seen, rs), (unsigned long long)s_fl_dr0[FL_IJIT_NATMEM],
		        (unsigned long long)dr1, (unsigned long long)(s_fl_dr0[FL_IJIT_NATMEM] + dr1),
		        fmc::reconcile(s_fl_dr0[FL_IJIT_NATMEM] + dr1, s_fl_ijit_seen));
	}
#endif
	if (ns_fl_on(FLG_FETCH)) {
		/* LANE_INTERP_INSN ticks just before the census iteration in the same loop,
		 * so on a live CPU: aw_pre <= census(at report) + 1 and census <= aw_post. */
		const uint64_t aw_post = ns_fl_arena_work_interp_insn();
		const uint64_t it = s_fl_iters_at_report;
		const bool exact = it == s_fl_aw_pre && it == aw_post;
		const bool bracket = s_fl_aw_pre <= it + 1u && it <= aw_post;
		/* SCORED: the CPU-thread snapshots taken at every drain (fmc::PairSnap). */
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE do_interpret cpu-thread snapshots=%llu "
		        "mismatches=%llu last{t_ms=%llu census_iterations=%llu arena_work_interp_insn=%llu} %s",
		        (unsigned long long)s_fl_snap_interp.checks, (unsigned long long)s_fl_snap_interp.mismatches,
		        (unsigned long long)s_fl_snap_interp.last_t_ms, (unsigned long long)s_fl_snap_interp.last_a,
		        (unsigned long long)s_fl_snap_interp.last_b, s_fl_snap_interp.verdict());
		if (s_fl_snap_interp.mismatches)
			fprintf(stderr, " first_bad{t_ms=%llu census=%llu arena_work=%llu}",
			        (unsigned long long)s_fl_snap_interp.bad_t_ms, (unsigned long long)s_fl_snap_interp.bad_a,
			        (unsigned long long)s_fl_snap_interp.bad_b);
		fprintf(stderr, " -- read on the CPU thread at each epoch drain; this is the scored check\n");
		/* DESCRIPTIVE: the exit-time cross-thread read (may be torn on a live CPU). */
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE do_interpret exit-read census_iterations=%llu "
		        "arena_work_interp_insn{pre=%llu post=%llu} %s (descriptive: read from the exit thread)\n",
		        (unsigned long long)it,
		        (unsigned long long)s_fl_aw_pre, (unsigned long long)aw_post,
		        exact ? "MATCH" : bracket ? "BRACKETED (CPU live during the exit report)" : "MISMATCH");
		const uint64_t cached = *s_fl_pc[FL_F_INTERP_CACHED][0].total() + s_fl_dr0[FL_F_INTERP_CACHED];
		const uint64_t rgn = ns_fl_interp_blocks_total();
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE fetch-interp-cached census_blocks=%llu "
		        "rgn_interp_blocks=%llu %s\n", (unsigned long long)cached,
		        (unsigned long long)rgn, fmc::reconcile(cached, rgn));
		const uint64_t ij = *s_fl_pc[FL_F_IJIT][0].total() + s_fl_dr0[FL_F_IJIT];
		fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE fetch-ijit census_dispatches=%llu <= "
		        "arena_work_ijit_sessions=%llu %s (a session can leave before dispatch)\n",
		        (unsigned long long)ij, (unsigned long long)ns_fl_arena_work_ijit(),
		        ij <= ns_fl_arena_work_ijit() ? "HOLDS" : "VIOLATED");
	}
	/* Every array: what went in (the 64-bit total bumped beside each cell)
	 * must equal what drained out. */
	unsigned mism = 0, bracketed = 0;
	uint64_t in_flight = 0;
	for (unsigned lane = 0; lane < FL_LANES; ++lane)
		for (unsigned rw = 0; rw < 2; ++rw) {
			const fmc::PageCounts &pc = s_fl_pc[lane][rw];
			if (!pc.cells) continue;
			const uint64_t pre = s_fl_pre_exit_total[lane][rw];
			const uint64_t post = __atomic_load_n(pc.total(), __ATOMIC_RELAXED);
			if (pre == post && post == pc.drained)
				continue;
			if (pre <= pc.drained && pc.drained <= post) {
				++bracketed;
				in_flight += post - pc.drained;
				continue;
			}
			++mism;
			fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE lane=%s rw=%u notes{pre=%llu post=%llu} "
			        "drained=%llu MISMATCH\n", ns_fl_lane_name[lane], rw, (unsigned long long)pre,
			        (unsigned long long)post, (unsigned long long)pc.drained);
		}
	fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE per-array notes==drained: %s (%u mismatches, "
	        "%u bracketed by a live CPU with %llu notes after the report's drain)\n",
	        mism ? "MISMATCH" : bracketed ? "BRACKETED" : "MATCH", mism, bracketed,
	        (unsigned long long)in_flight);
	fprintf(stderr, "[FLATMAP-CENSUS] LANES RECONCILE per-array cpu-thread checks=%llu mismatches=%llu %s",
	        (unsigned long long)s_fl_snap_arrays.checks, (unsigned long long)s_fl_snap_arrays.mismatches,
	        s_fl_snap_arrays.verdict());
	if (s_fl_snap_arrays.mismatches)
		fprintf(stderr, " first_bad{lane=%s rw=%u t_ms=%llu drained=%llu notes=%llu}",
		        ns_fl_lane_name[s_fl_snap_arrays_bad_lane], s_fl_snap_arrays_bad_rw,
		        (unsigned long long)s_fl_snap_arrays.bad_t_ms, (unsigned long long)s_fl_snap_arrays.bad_a,
		        (unsigned long long)s_fl_snap_arrays.bad_b);
	fprintf(stderr, " -- every array, notes==drained at each epoch drain on the CPU thread (scored); "
	        "the line above adds the exit tail\n");
	if (ns_fl_on(FLG_JIT))
		fprintf(stderr, "[FLATMAP-CENSUS] LANES JIT-EMIT sites=%llu refused=%llu words=%llu "
		        "(%.1f words/site when armed; 0 when unarmed -- see NS_JIT_EMIT_DIGEST)\n",
		        (unsigned long long)ns_fl_jit_sites, (unsigned long long)ns_fl_jit_sites_refused,
		        (unsigned long long)ns_fl_jit_words,
		        ns_fl_jit_sites ? (double)ns_fl_jit_words / (double)ns_fl_jit_sites : 0.0);
	if (ns_fl_on(FLG_HLE))
		fprintf(stderr, "[FLATMAP-CENSUS] LANES HLE scopes=%llu other_thread=%llu nest_overflow=%llu "
		        "res_calls=%llu res_refused=%llu\n", (unsigned long long)s_fl_hle_scopes,
		        (unsigned long long)s_fl_hle_other_thread, (unsigned long long)s_fl_hle_nest_overflow,
		        (unsigned long long)s_fl_hle_res_calls, (unsigned long long)s_fl_hle_res_refused);
	/* ---- per lane ---- */
	for (unsigned lane = 0; lane < FL_LANES; ++lane) {
		const bool fetch = lane >= FL_DATA_LANES;
		if (!s_fl_pc[lane][0].cells || (!fetch && !ns_fl_counts_classes(lane)))
			continue;
		const uint64_t dr1_total = *s_fl_pc[lane][0].total() + *s_fl_pc[lane][1].total();
		const bool jit = lane >= FL_JIT_ARENA_SAME && lane <= FL_JIT_CANON_ALT;
		const uint64_t dr0 = jit ? ns_fl_jit_dr0[lane][0] + ns_fl_jit_dr0[lane][1] : s_fl_dr0[lane];
		/* The in-window positive control, for data AND fetch lanes: a known-answer
		 * anchor (fmc_lanes_core.h) that this lane's own traffic reproduced with no
		 * contradiction.  #1988 required logical page 0 for data lanes and nothing
		 * for fetch lanes; the anchors keep page 0 and add four more known answers,
		 * so a lane that never touches page 0 can still be witnessed, and a fetch
		 * lane now needs one too. */
		const bool fetch_decoder_ok = s_fl_fetch_ctl_cls == NS_FMC_EFF_REMAP && s_fl_fetch_ctl_pa == 0x4000u;
		const int witness = fmc::anchor_witness(s_fl_anchor_agree[lane], s_fl_anchor_contra[lane]);
		const int verdict = fmc::zero_rule(s_fl_in_window[lane], fetch ? fetch_decoder_ok : decoder_ok,
		                                   witness >= 0, s_fl_unclassified[lane] > 0);
		fprintf(stderr, "[FLATMAP-CENSUS] LANE lane=%s served=%s %s=%llu (in_window=%llu outside_window=%llu "
		        "unclassified=%llu exit_tail_unwalked=%llu) %s=%llu ctl_page0_remap=%llu verdict=%s\n",
		        ns_fl_lane_name[lane],
		        fetch ? (lane == FL_F_INTERP_ISI || lane == FL_F_IJIT ? "TRANSLATED-fetch" : "FLAT-fetch")
		              : (ns_fl_flat[lane] ? "FLAT" : "handed-to-interpreter"),
		        fetch ? "ir1" : "dr1", (unsigned long long)dr1_total,
		        (unsigned long long)s_fl_in_window[lane], (unsigned long long)s_fl_prewin[lane],
		        (unsigned long long)s_fl_unclassified[lane], (unsigned long long)s_fl_exit_tail[lane],
		        fetch ? "ir0" : "dr0",
		        (unsigned long long)dr0,
		        (unsigned long long)s_fl_ctl_page0[lane], fmc::verdict_name(verdict));
		fprintf(stderr, "[FLATMAP-CENSUS] LANE   lane=%s ctl{", ns_fl_lane_name[lane]);
		for (unsigned a = 0; a < fmc::ANCHORS; ++a)
			fprintf(stderr, "%s%s=%llu/%llu", a ? " " : "", fmc::anchor_name((int)a),
			        (unsigned long long)s_fl_anchor_agree[lane][a],
			        (unsigned long long)s_fl_anchor_contra[lane][a]);
		fprintf(stderr, "} (agree/contradict, in-window accesses) witness=%s\n",
		        witness >= 0 ? fmc::anchor_name(witness) : "none");
		for (unsigned a = 0; a < fmc::ANCHORS; ++a) {
			const NsFlAnchorBad &bad = s_fl_anchor_bad[lane][a];
			if (bad.used)
				fprintf(stderr, "[FLATMAP-CENSUS] LANE   lane=%s ctl-contradiction anchor=%s first{page=%08x "
				        "class=%s src=%s pa=%08x pagelist_frame=%08x}\n", ns_fl_lane_name[lane],
				        fmc::anchor_name((int)a), bad.page, ns_fmc_eff_name[bad.cls],
				        ns_fmc_eff_src_name[bad.src], bad.pa, bad.pl_frame);
		}
		if (jit)
			fprintf(stderr, "[FLATMAP-CENSUS] LANE   lane=%s straddles(dr1, counted by first page; "
			        "DR=0 and straddles are filed under the block's _same lane)=%llu\n",
			        ns_fl_lane_name[lane],
			        (unsigned long long)(ns_fl_jit_straddle[lane][0] + ns_fl_jit_straddle[lane][1]));
		for (unsigned ph = 0; ph < 2; ++ph) {
			uint64_t t[NS_FMC_EFF_CLASSES] = {0}, all = 0;
			for (unsigned r = 0; r < fmc::REGS; ++r)
				for (unsigned k = 0; k < NS_FMC_EFF_CLASSES; ++k) {
					t[k] += s_fl_acc[lane][ph][r][k]; all += s_fl_acc[lane][ph][r][k];
				}
			fprintf(stderr, "[FLATMAP-CENSUS] LANE   lane=%s phase=%s n=%llu IDENTITY=%s REMAP=%s "
			        "NONRESIDENT=%s UNMAPPED=%s UNDECIDABLE=%llu writes{REMAP=%llu} "
			        "remap_src{bat=%llu pte=%llu pagelist=%llu}\n",
			        ns_fl_lane_name[lane], ph ? "post-publish" : "pre-publish",
			        (unsigned long long)all,
			        fmc::count_text(b0, sizeof b0, t[NS_FMC_EFF_IDENTITY], verdict),
			        fmc::count_text(b1, sizeof b1, t[NS_FMC_EFF_REMAP], verdict),
			        fmc::count_text(b2, sizeof b2, t[NS_FMC_EFF_NONRESIDENT], verdict),
			        fmc::count_text(b3, sizeof b3, t[NS_FMC_EFF_UNMAPPED], verdict),
			        (unsigned long long)t[NS_FMC_EFF_UNDECIDABLE],
			        (unsigned long long)s_fl_acc_w[lane][ph][NS_FMC_EFF_REMAP],
			        (unsigned long long)s_fl_remap_src[lane][ph][NS_FMC_EFF_SRC_BAT],
			        (unsigned long long)s_fl_remap_src[lane][ph][NS_FMC_EFF_SRC_PTE],
			        (unsigned long long)s_fl_remap_src[lane][ph][NS_FMC_EFF_SRC_PAGELIST]);
			for (unsigned r = 0; r < fmc::REGS; ++r) {
				const uint64_t *c = s_fl_acc[lane][ph][r];
				if (!(c[0] | c[1] | c[2] | c[3] | c[4])) continue;
				const uint64_t *sv = s_fl_remap_served[lane][ph][r];
				fprintf(stderr, "[FLATMAP-CENSUS] LANE     lane=%s phase=%s region=%-27s IDENTITY=%llu "
				        "REMAP=%llu NONRESIDENT=%llu UNMAPPED=%llu UNDECIDABLE=%llu "
				        "REMAP-served{at_pa=%llu BLIND-REMAP=%llu unknown=%llu}\n",
				        ns_fl_lane_name[lane], ph ? "post-publish" : "pre-publish", ns_fmc_reg_name[r],
				        (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
				        (unsigned long long)c[3], (unsigned long long)c[4],
				        (unsigned long long)sv[FL_SV_AT_PA], (unsigned long long)sv[FL_SV_BLIND],
				        (unsigned long long)sv[FL_SV_UNKNOWN]);
			}
		}
		static uint8_t printed[FL_TOP];
		memset(printed, 0, sizeof printed);
		for (int i = 0; i < 6; ++i) {
			int best = -1;
			for (int j = 0; j < FL_TOP; ++j)
				if (s_fl_top[lane][j].used && !printed[j] &&
				    (best < 0 || s_fl_top[lane][j].n > s_fl_top[lane][best].n))
					best = j;
			if (best < 0) break;
			printed[best] = 1;
			const NsFlTop &t = s_fl_top[lane][best];
			fprintf(stderr, "[FLATMAP-CENSUS] LANE     lane=%s top#%d page=%08x class=%s pa=%08x n=%llu "
			        "writes=%llu region=%s\n", ns_fl_lane_name[lane], i, t.page,
			        ns_fmc_eff_name[t.cls], t.pa, (unsigned long long)t.n, (unsigned long long)t.w,
			        ns_fmc_reg_name[fmc::region_of(t.page, (uint64_t)RAMBase + RAMSize)]);
		}
		if (s_fl_top_overflow[lane])
			fprintf(stderr, "[FLATMAP-CENSUS] LANE     lane=%s top_overflow=%llu (the top list is a "
			        "sample; the class counts above are complete)\n", ns_fl_lane_name[lane],
			        (unsigned long long)s_fl_top_overflow[lane]);
	}
	/* LOW12 is generic S0 evidence on VM-on post-publish as well as the exact
	 * range of VM-off S1a.  Transition epochs were excluded, because their
	 * per-page notes cannot be assigned to either side of the route change.
	 * The launch record must still attest ROM, guest VM setting and medium. */
	fprintf(stderr, "[FLATMAP-CENSUS] LOW12 range=[00000000,00c00000) shadow_published_at_report=%u "
	        "s1_alias_armed_at_report=%u s1_alias_requested_at_report=%u "
	        "transition_drains_excluded=%llu guest_vm_pref=UNATTESTED -- stable epochs only; "
	        "S1a is VM-off only\n",
	        ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u,
	        ns_s1_low_armed != 0 ? 1u : 0u, ns_s1_requested != 0 ? 1u : 0u,
	        (unsigned long long)s_fl_low12_transition_drains);
	for (unsigned lane = 0; lane < FL_DATA_LANES; ++lane) {
		if (!s_fl_pc[lane][0].cells) continue;
		fprintf(stderr, "[FLATMAP-CENSUS] LOW12 lane=%s dropped_transition_dr1=%llu "
		        "(neither phase; first and route-change epochs)\n",
		        ns_fl_lane_name[lane], (unsigned long long)s_fl_low12_dropped[lane]);
		for (unsigned ph = 0; ph < 2; ++ph)
		for (unsigned al = 0; al < 2; ++al) {
			const NsFlLow12Row &r = s_fl_low12[lane][ph][al];
			const bool anchor_ok = (r.anchor_agree[0] || r.anchor_agree[1]) &&
			                       !r.anchor_contra[0] && !r.anchor_contra[1];
			const int v = fmc::zero_rule(r.classified, decoder_ok, anchor_ok,
			                             r.unclassified != 0);
			/* An unknown served frame can hide either served class.  Even a
			 * live lane cannot certify a served-frame zero until every REMAP
			 * has a frame key and the frame-key control passes. */
			const int blind_v = (s_fl_split_ctl != 1 || r.served[FL_SV_UNKNOWN])
				? fmc::UNMEASURED_NO_WITNESS : v;
			fprintf(stderr, "[FLATMAP-CENSUS] LOW12 lane=%s phase=%s s1_alias=%u classified_dr1=%llu "
			        "unclassified=%llu anchors{page0=%llu/%llu low_shift=%llu/%llu} "
			        "REMAP=%s REMAP-served{at_pa=%s BLIND-REMAP=%s unknown=%llu} "
			        "verdict=%s frame_control=%s%s\n",
			        ns_fl_lane_name[lane], ph ? "post-publish" : "pre-publish", al,
			        (unsigned long long)r.classified, (unsigned long long)r.unclassified,
			        (unsigned long long)r.anchor_agree[0], (unsigned long long)r.anchor_contra[0],
			        (unsigned long long)r.anchor_agree[1], (unsigned long long)r.anchor_contra[1],
			        fmc::count_text(b0, sizeof b0, r.remap, v),
			        fmc::count_text(b1, sizeof b1, r.served[FL_SV_AT_PA], blind_v),
			        fmc::count_text(b2, sizeof b2, r.served[FL_SV_BLIND], blind_v),
			        (unsigned long long)r.served[FL_SV_UNKNOWN], fmc::verdict_name(v),
			        s_fl_split_ctl == 1 ? "PASS" : "UNMEASURED",
			        r.served[FL_SV_UNKNOWN] ? " blind_zero=UNMEASURED(unknown frame)" :
			        s_fl_split_ctl != 1 ? " blind_zero=UNMEASURED(frame control)" : "");
		}
	}
	/* ---- split view ---- */
	if (ns_fl_on(FLG_SPLIT)) {
		const bool split_ok = s_fl_split_ctl == 1 && decoder_ok;
		uint64_t fed = 0;
		for (unsigned lane = 0; lane < FL_DATA_LANES; ++lane)
			if (s_fl_pc[lane][0].cells && ns_fl_view[lane] != FLV_NONE && ns_fl_view[lane] != FLV_OTHER)
				fed += s_fl_in_window[lane];
		const int sv = fmc::zero_rule(fed, split_ok, true, s_fl_budget_hit_ms != 0);
		fprintf(stderr, "[FLATMAP-CENSUS] LANES SPLIT pages_split=%s split_again=%llu unknown_frame=%llu "
		        "fed_accesses=%llu frame_key{queries=%llu misses=%llu failures=%llu} verdict=%s -- a "
		        "logical page served at more than one host frame by different lanes in one epoch (design §3.1)\n",
		        fmc::count_text(b0, sizeof b0, s_fl_split_pages, sv),
		        (unsigned long long)s_fl_split_again, (unsigned long long)s_fl_split_unknown_key,
		        (unsigned long long)fed,
		        (unsigned long long)(s_fl_keys ? s_fl_keys->queries : 0),
		        (unsigned long long)(s_fl_keys ? s_fl_keys->misses : 0),
		        (unsigned long long)(s_fl_keys ? s_fl_keys->failures : 0), fmc::verdict_name(sv));
		for (unsigned r = 0; r < fmc::REGS; ++r)
			if (s_fl_split_region[r])
				fprintf(stderr, "[FLATMAP-CENSUS] LANES SPLIT region=%s pages=%llu\n",
				        ns_fmc_reg_name[r], (unsigned long long)s_fl_split_region[r]);
		for (unsigned a = 0; a < FL_DATA_LANES; ++a)
			for (unsigned c = 0; c < FL_DATA_LANES; ++c)
				if (s_fl_split_pair[a][c])
					fprintf(stderr, "[FLATMAP-CENSUS] LANES SPLIT pair lanes=%s,%s pages=%llu (lane order is drain order, "
					        "not time order)\n",
					        ns_fl_lane_name[a], ns_fl_lane_name[c],
					        (unsigned long long)s_fl_split_pair[a][c]);
		for (unsigned i = 0; i < s_fl_split_ex_n; ++i) {
			const NsFlSplitEx &e = s_fl_split_ex[i];
			fprintf(stderr, "[FLATMAP-CENSUS] LANES SPLIT ex#%u page=%08x %s key=%016llx vs %s "
			        "key=%016llx t_ms=%llu\n", i, e.page, ns_fl_lane_name[e.a],
			        (unsigned long long)e.ka, ns_fl_lane_name[e.b], (unsigned long long)e.kb,
			        (unsigned long long)e.t_ms);
		}
	}
	{
		uint64_t w = 0, dom = 0;
		for (unsigned lane = 0; lane < FL_DATA_LANES; ++lane) { w += s_fl_phys_low_w[lane]; dom += s_fl_phys_low_domain[lane]; }
		const int pv = fmc::zero_rule(dom, decoder_ok, s_fl_keys != NULL, s_fl_budget_hit_ms != 0);
		fprintf(stderr, "[FLATMAP-CENSUS] LANES PHYS-LOW dr1_writes_to_phys[0,3000)=%s domain_writes(logical [0,10000))=%llu "
		        "unknown_frame=%llu verdict=%s -- DR=1 writes whose served frame is a physical PPC vector page (#1277)\n",
		        fmc::count_text(b0, sizeof b0, w, pv), (unsigned long long)dom,
		        (unsigned long long)s_fl_phys_low_unknown, fmc::verdict_name(pv));
		for (unsigned lane = 0; lane < FL_DATA_LANES; ++lane)
			if (s_fl_phys_low_domain[lane])
				fprintf(stderr, "[FLATMAP-CENSUS] LANES PHYS-LOW   lane=%s writes_to_phys=%llu domain_writes=%llu\n",
				        ns_fl_lane_name[lane], (unsigned long long)s_fl_phys_low_w[lane],
				        (unsigned long long)s_fl_phys_low_domain[lane]);
	}
	fprintf(stderr, "[FLATMAP-CENSUS] LANES Q9 first-DR1 interp{t_ms=%llu ea=%08x sdr1=%08x seen=%d} "
	        "ijit{t_ms=%llu ea=%08x sdr1=%08x seen=%d} -- sdr1=00000000 means a DR=1 access before "
	        "any hash table was live\n",
	        (unsigned long long)s_fl_first_dr1_ms[0], s_fl_first_dr1_ea[0], s_fl_first_dr1_sdr1[0],
	        s_fl_first_dr1_seen[0], (unsigned long long)s_fl_first_dr1_ms[1], s_fl_first_dr1_ea[1],
	        s_fl_first_dr1_sdr1[1], s_fl_first_dr1_seen[1]);
	fprintf(stderr, "[FLATMAP-CENSUS] LANES END\n");
}

/* ===========================================================================
 * #1621 S1a -- the runtime half of the static low-memory alias
 * (NS_M18_BLUE_VIEW=low; "off" = receipts only; default unset).  The alias is
 * built and armed in main_unix.cpp (ns_s1_arm); the per-lane routes are beside
 * each lane; the rules are s1_lowmem_view.h.  This block owns what must run on
 * the CPU thread with the live map: the fail-stop, the vector-page witness, the
 * 0x284c fetch witness, the resume-redirect witness and the exit report.
 *
 * ⛔ Limits, to state with any reading:
 *  - The fail-stop is PERIODIC (every NS_S1_VERIFY_MS of guest-thread interrupt
 *    polls, and once at exit), not per access: a remap between two checks is
 *    served stale for up to that long before the run stops.
 *  - It checks the page list and the BAT/PTE walk for [0, 0x00bfc000); the
 *    tail [0x00bfc000, 0x00c00000) is reported, not failed (the alias serves it
 *    from a private block by design).
 *  - The 0x284c witness counts Execute68k returns the F-line bridge
 *    authenticated at fault_pc == 0x284c; the opcode is read back through the
 *    view the 68k emulator fetches through (NATMEM_EMU).  A 68k fetch of 0x284c
 *    that never reaches the bridge is not counted.
 * ------------------------------------------------------------------------- */
static void ns_fatal_exit_dumps(const char *site);
extern "C" void ns_s1_fetch_report(uint64_t *diverts, uint64_t *alias_words);   /* ppc-cpu.cpp */
extern "C" uint64_t ns_s1_jit_sites __attribute__((weak));                      /* ppc-jit.cpp */
extern "C" uint64_t ns_s1_jit_sites_refused __attribute__((weak));
extern "C" uint64_t ns_s1_jit_chain_suppressed __attribute__((weak));
enum { NS_S1_VERIFY_MS = 2000 };
static struct {
	uint64_t verifies, not_ready, first_pass_ms, last_ms, polls, foreign_deferred;
	s1::VerifyReport first, last;
	uint32_t f20[3], f20_now[3], f20_bad[3];
	int f20_have;
	uint64_t f20_changes, f20_bad_ms;
	uint64_t xr_count, xr_ok, xr_bad;
	uint16_t xr_bad_alias, xr_bad_phys;
	uint32_t xr_bad_pc;
	uint64_t rr_writes, rr_phys01, rr_alias, rr_other;
	int reported;
} s_s1;
static int ns_s1_pl_cb(void *, uint32_t page, uint32_t *frame)
{
	return ns_fl_pagelist_lookup(page, frame);
}
static_assert(s1::PL_FRAME == fmc::PL_FRAME && s1::PL_NONRESIDENT == fmc::PL_NONRESIDENT &&
              s1::PL_UNDECIDABLE == fmc::PL_UNDECIDABLE && s1::PL_UNCOVERED == fmc::PL_UNCOVERED,
              "the S1 fail-stop reads the census's page-list decode");
static int ns_s1_xl_cb(void *ctx, uint32_t page, uint32_t *pa)
{
	const paged_mmu_arch_state_t *st = (const paged_mmu_arch_state_t *)ctx;
	uint32_t p = page;
	if (!paged_mmu_translate(st->sr, st->bat, st->sdr1, page, 1u, &p))
		return s1::XL_NONE;
	*pa = p;
	uint32_t bpa = 0;
	return pml_live_span_dbat_translate(page, 1u, 0x10u, &bpa) ? s1::XL_BAT : s1::XL_PTE;
}
static void ns_s1_report(void);
extern "C" void ns_s1_fail_stop(const char *why)
{
	fprintf(stderr, "[S1-LOWMEM] FAIL-STOP reason=%s t_ms=%llu -- the static alias no longer matches "
	        "the guest's map (or an interlocked lane started); stopping rather than serving a split\n",
	        why, (unsigned long long)ns_dsi_band_now_ms());
	ns_s1_report();
	fflush(stderr);
	ns_fatal_exit_dumps("s1-lowmem");
	abort();
}
static void ns_s1_vector_check(void)
{
	/* The #1277 witness: the AltiVec-unavailable stub the NK copies to physical
	 * 0xF20 (7c3143a6 38200f20 4bfff258 on this ROM family).  Snapshotted at the
	 * first passing verify -- the NK has installed its vectors by then -- and
	 * compared at every later one.  Read PHYSICALLY (vm_phys_*): under the alias
	 * a ReadMacInt(0xf20) would read the logical cell 0x4f20. */
	for (unsigned i = 0; i < 3; ++i)
		s_s1.f20_now[i] = vm_phys_read_memory_4(0xf20u + 4u * i);
	if (!s_s1.f20_have) {
		memcpy(s_s1.f20, s_s1.f20_now, sizeof s_s1.f20);
		s_s1.f20_have = 1;
		return;
	}
	if (memcmp(s_s1.f20, s_s1.f20_now, sizeof s_s1.f20) != 0) {
		if (!s_s1.f20_changes) {
			memcpy(s_s1.f20_bad, s_s1.f20_now, sizeof s_s1.f20_bad);
			s_s1.f20_bad_ms = ns_dsi_band_now_ms();
			fprintf(stderr, "[S1-LOWMEM] VECTOR-0xF20 CHANGED t_ms=%llu was{%08x %08x %08x} now{%08x %08x %08x}\n",
			        (unsigned long long)s_s1.f20_bad_ms, s_s1.f20[0], s_s1.f20[1], s_s1.f20[2],
			        s_s1.f20_now[0], s_s1.f20_now[1], s_s1.f20_now[2]);
		}
		++s_s1.f20_changes;
		memcpy(s_s1.f20, s_s1.f20_now, sizeof s_s1.f20);
	}
}
extern "C" { volatile uint32_t ns_xlate_static_low_end = s1::SHIFT_END; }
static s1::VerifyReport ns_s1_verify_range(const s1::LowMapProbe &p, uint32_t limit)
{
	if (limit >= s1::SHIFT_END)
		return s1::verify_low_map(p);
	s1::VerifyReport r = {};
	r.result = s1::VERIFY_PASS;
	static uint32_t s_p0_handoff_streak = 0;
	for (uint32_t page = 0; page < limit; page += s1::PAGE) {
		uint32_t frame = 0;
		const int pl = p.pagelist(p.ctx, page, &frame);
		if (pl == s1::PL_UNDECIDABLE) {
			r.result = s1::VERIFY_NOT_READY;
			r.bad_page = page; r.bad_src = pl;
			return r;
		}
		++r.pages;
		if (pl != s1::PL_FRAME) {
			if (pl == s1::PL_NONRESIDENT) {
				uint32_t pa = 0;
				const int xl = p.translate(p.ctx, page, &pa);
				if (xl != s1::XL_NONE) {
					if ((pa & ~(s1::PAGE - 1u)) != page + s1::SHIFT) {
						r.result = s1::VERIFY_XLATE_MOVED;
						r.bad_page = page; r.bad_frame = pa & ~(s1::PAGE - 1u); r.bad_src = xl;
						return r;
					}
					r.result = s1::VERIFY_NOT_READY;
					r.bad_page = page; r.bad_src = pl;
					return r;
				}
				/* Right after VMInit installs its freshly-zeroed FlatPageList at
				 * KDP+0x6b0 and flushes the HTAB, page 0 briefly reads NONRESIDENT
				 * until the fill loop completes (~1 ms).  Treat up to two transient
				 * polls as NOT_READY; a persistent zero page 0 still fail-stops. */
				if (page == 0 && s_p0_handoff_streak < 2u) {
					++s_p0_handoff_streak;
					r.result = s1::VERIFY_NOT_READY;
					r.bad_page = page; r.bad_src = pl;
					return r;
				}
			}
			r.result = pl == s1::PL_NONRESIDENT ? s1::VERIFY_NONRESIDENT : s1::VERIFY_UNCOVERED;
			r.bad_page = page; r.bad_src = pl;
			return r;
		}
		if (page == 0)
			s_p0_handoff_streak = 0;
		if (frame != page + s1::SHIFT) {
			r.result = s1::VERIFY_MOVED;
			r.bad_page = page; r.bad_frame = frame; r.bad_src = pl;
			return r;
		}
		++r.pl_frames;
		uint32_t pa = 0;
		const int xl = p.translate(p.ctx, page, &pa);
		if (xl != s1::XL_NONE) {
			if ((pa & ~(s1::PAGE - 1u)) != page + s1::SHIFT) {
				r.result = s1::VERIFY_XLATE_MOVED;
				r.bad_page = page; r.bad_frame = pa & ~(s1::PAGE - 1u); r.bad_src = xl;
				return r;
			}
			if (xl == s1::XL_BAT) ++r.bat_agree; else ++r.pte_agree;
		}
	}
	return r;
}
static void ns_s1_verify_now(bool at_exit, uint64_t now)
{
	paged_mmu_arch_state_t st;
	const bool ready = PagedMmuEnabled() && pml_live_get_sdr1() != 0 &&
	                   pml_live_try_arch_state(&st) && st.sdr1 != 0;
	/* The static alias belongs to Mac OS. A FlatPageList descriptor may
	 * index the kernel HTAB, while both the live HTAB and the SR/BATs now
	 * belong to another supervisor. Leave the deadline due so the first
	 * kernel poll rechecks both sources. Do not count a deferral as a pass. */
	if (ready && !ns_nk_identity_kernel_context(st.sdr1)) {
		++s_s1.foreign_deferred;
		if (s_s1.foreign_deferred <= 4 || at_exit)
			fprintf(stderr, "[S1-LOWMEM] VERIFY deferred live_sdr1=%08x kernel_sdr1=%08x "
			        "at_exit=%u count=%llu\n", st.sdr1, ns_nk_kdp_identity_state().kernel_sdr1,
			        unsigned(at_exit), (unsigned long long)s_s1.foreign_deferred);
		if (at_exit)
			s_s1.last.result = s1::VERIFY_NOT_READY;
		return;
	}
	if (!at_exit)
		s_s1.last_ms = now ? now : 1;
	if (!ready) { ++s_s1.not_ready; return; }
	s1::LowMapProbe probe = { ns_s1_pl_cb, ns_s1_xl_cb, &st };
	const s1::VerifyReport r = ns_s1_verify_range(probe, ns_xlate_static_low_end);
	++s_s1.verifies;
	s_s1.last = r;
	if (r.result == s1::VERIFY_NOT_READY) { ++s_s1.not_ready; return; }
	if (s1::verify_fail_stops(r.result)) {
		fprintf(stderr, "[S1-LOWMEM] VERIFY %s page=%08x frame=%08x src=%d after %u pages sdr1=%08x\n",
		        s1::verify_name(r.result), r.bad_page, r.bad_frame, r.bad_src, r.pages, st.sdr1);
		if (at_exit)
			return;   /* reported by the exit report; never abort from an exit handler */
		ns_s1_fail_stop("low-map-moved");
	}
	if (!s_s1.first_pass_ms) {
		s_s1.first = r;
		s_s1.first_pass_ms = ns_dsi_band_now_ms();
		if (!s_s1.first_pass_ms) s_s1.first_pass_ms = 1;
		fprintf(stderr, "[S1-LOWMEM] VERIFY first PASS t_ms=%llu pages=%u pagelist_at_plus_4000=%u "
		        "bat_agree=%u pte_agree=%u tail{%d:%08x %d:%08x %d:%08x %d:%08x} sdr1=%08x\n",
		        (unsigned long long)s_s1.first_pass_ms, r.pages, r.pl_frames, r.bat_agree, r.pte_agree,
		        r.tail_state[0], r.tail_frame[0], r.tail_state[1], r.tail_frame[1],
		        r.tail_state[2], r.tail_frame[2], r.tail_state[3], r.tail_frame[3], st.sdr1);
	}
	if (!at_exit)
		ns_s1_vector_check();
}
/* #1621 S1a activation, from the first HEAVY 68k resume (sheepshaver_glue.cpp
 * ns_m18_heavy_resume_redirect, CPU thread), retried at most every 50 ms until
 * the NK's low map verifies.  Returns true once active. */
extern "C" bool ns_s1_activate_now(void);   /* main_unix.cpp */
static uint64_t s_s1_act_tries, s_s1_act_last_ms, s_s1_active_ms, s_s1_resume_calls;
extern "C" void ns_s1_try_activate(void)
{
	++s_s1_resume_calls;
	if (!ns_s1_requested || ns_s1_low_armed)
		return;
	const uint64_t now = ns_dsi_band_now_ms();
	if (s_s1_act_tries && now - s_s1_act_last_ms < 50)
		return;
	s_s1_act_last_ms = now;
	++s_s1_act_tries;
	if (!PagedMmuEnabled() || pml_live_get_sdr1() == 0)
		return;
	paged_mmu_arch_state_t st;
	if (!pml_live_try_arch_state(&st) || st.sdr1 == 0)
		return;
	s1::LowMapProbe probe = { ns_s1_pl_cb, ns_s1_xl_cb, &st };
	const s1::VerifyReport r = ns_s1_verify_range(probe, ns_xlate_static_low_end);
	if (r.result != s1::VERIFY_PASS) {
		if (s_s1_act_tries <= 4 || s1::verify_fail_stops(r.result))
			fprintf(stderr, "[S1-LOWMEM] ACTIVATION try=%llu verify=%s page=%08x frame=%08x -- %s\n",
			        (unsigned long long)s_s1_act_tries, s1::verify_name(r.result), r.bad_page,
			        r.bad_frame, s1::verify_fail_stops(r.result) ? "the map disagrees: NOT activating"
			                                                  : "not ready, will retry");
		if (s1::verify_fail_stops(r.result))
			ns_s1_requested = 0;   /* a map that disagrees now will not be aliased */
		return;
	}
	if (!ns_s1_activate_now()) {
		ns_s1_requested = 0;
		return;
	}
	s_s1_active_ms = now ? now : 1;
	s_s1.first = r; s_s1.first_pass_ms = s_s1_active_ms; s_s1.last = r; ++s_s1.verifies;
	ns_s1_vector_check();
	fprintf(stderr, "[S1-LOWMEM] ACTIVE t_ms=%llu seam=heavy-resume call#%llu try#%llu verify=PASS pages=%u "
	        "pagelist_at_plus_4000=%u bat_agree=%u pte_agree=%u tail{%d:%08x %d:%08x %d:%08x %d:%08x} "
	        "sdr1=%08x -- JIT and decode-cache flush requested\n",
	        (unsigned long long)s_s1_active_ms, (unsigned long long)s_s1_resume_calls,
	        (unsigned long long)s_s1_act_tries, r.pages, r.pl_frames, r.bat_agree, r.pte_agree,
	        r.tail_state[0], r.tail_frame[0], r.tail_state[1], r.tail_frame[1],
	        r.tail_state[2], r.tail_frame[2], r.tail_state[3], r.tail_frame[3], st.sdr1);
}

/* Called from HandleInterrupt (sheepshaver_glue.cpp) on the CPU thread: the
 * one poll every lane reaches (the 60 Hz tick), before its IRQ_NEST early return. */
extern "C" void ns_s1_periodic(void)
{
	if (!ns_s1_low_armed)
		return;
	++s_s1.polls;
	const uint64_t now = ns_dsi_band_now_ms();
	if (s_s1.last_ms && now - s_s1.last_ms < NS_S1_VERIFY_MS)
		return;
	ns_s1_verify_now(false, now);
}
/* The 0x284c fetch witness (XLM_EXEC_RETURN_OPCODE), from the F-line bridge's
 * authenticated M68K_EXEC_RETURN arm (sheepshaver_glue.cpp try_fline_emulop_bridge). */
extern "C" void ns_s1_note_exec_return(uint32_t fault_pc)
{
	if (!ns_s1_receipts)
		return;
	++s_s1.xr_count;
	const uint16_t alias = ns_m18_natmem_emu_base
		? __builtin_bswap16(*(volatile uint16_t *)(uintptr_t)(ns_m18_natmem_emu_base + 0x284cu)) : 0;
	const uint16_t phys = (uint16_t)vm_phys_read_memory_2(0x284cu);
	if (fault_pc == 0x284cu && alias == 0xfe41u) {
		++s_s1.xr_ok;
	} else {
		if (!s_s1.xr_bad) { s_s1.xr_bad_alias = alias; s_s1.xr_bad_phys = phys; s_s1.xr_bad_pc = fault_pc; }
		++s_s1.xr_bad;
	}
}
/* ns_m18_heavy_resume_redirect's two WriteMacInt32 (words 0 and 1): where did
 * they land?  Resolved exactly as the writes were (vm_do_get_real_address). */
extern "C" void ns_s1_note_resume_write(void)
{
	if (!ns_s1_receipts)
		return;
	const uint8 *h = vm_do_get_real_address(0);
	s_s1.rr_writes += 2;
	if (h == (const uint8 *)VMBaseDiff) s_s1.rr_phys01 += 2;
	else if (ns_m18_natmem_emu_base && h == (const uint8 *)(uintptr_t)ns_m18_natmem_emu_base) s_s1.rr_alias += 2;
	else s_s1.rr_other += 2;
}
extern "C" bool ns_m18_guest_mem_is_gone(void);  /* ppc-cpu.cpp */
static void ns_s1_report(void)
{
	if (s_s1.reported++)
		return;
	/* The exit verify and the vector_f20 read below touch guest physical memory.  On a
	 * normal guest Shut Down, Quit() calls ns_s1_report_before_release() while RAM is
	 * still mapped.  Any later caller (the atexit chain after vm_mac_release) must fail
	 * closed: measured 2026-10-02, the control arm of the S1a pair SIGSEGV'd here reading
	 * NATMEM+0xf20 after release, which turned an authentic shutdown into exit 139. */
	const bool mem_gone = ns_m18_guest_mem_is_gone();
	if (ns_s1_low_armed && !mem_gone)
		ns_s1_verify_now(true, 0);
	fprintf(stderr, "[S1-LOWMEM] REPORT activation{active=%d t_ms=%llu tries=%llu heavy_resume_calls=%llu requested=%d}\n",
	        ns_s1_low_armed ? 1 : 0, (unsigned long long)s_s1_active_ms, (unsigned long long)s_s1_act_tries,
	        (unsigned long long)s_s1_resume_calls, ns_s1_requested ? 1 : 0);
	fprintf(stderr, "[S1-LOWMEM] REPORT mode=%s verifies=%llu not_ready=%llu polls=%llu first_pass_t_ms=%llu "
	        "last=%s pages=%u pagelist_at_plus_4000=%u bat_agree=%u pte_agree=%u\n",
	        ns_s1_low_armed ? "low" : "off", (unsigned long long)s_s1.verifies,
	        (unsigned long long)s_s1.not_ready, (unsigned long long)s_s1.polls,
	        (unsigned long long)s_s1.first_pass_ms,
	        ns_s1_low_armed ? s1::verify_name(s_s1.last.result) : "NOT-ARMED",
	        s_s1.last.pages, s_s1.last.pl_frames, s_s1.last.bat_agree, s_s1.last.pte_agree);
	if (mem_gone) {
		/* No matches_stub field: the scorer must not read an absent read as a mismatch. */
		fprintf(stderr, "[S1-LOWMEM] REPORT vector_f20{UNMEASURED: guest memory already released "
		        "snapshot=%s changes_since_first_verify=%llu}\n",
		        s_s1.f20_have ? "taken" : "NONE(no passing verify)", (unsigned long long)s_s1.f20_changes);
	} else {
		uint32_t f20[3];
		for (unsigned i = 0; i < 3; ++i) f20[i] = vm_phys_read_memory_4(0xf20u + 4u * i);
		const bool stub = f20[0] == 0x7c3143a6u && f20[1] == 0x38200f20u && f20[2] == 0x4bfff258u;
		fprintf(stderr, "[S1-LOWMEM] REPORT vector_f20{phys_now=%08x %08x %08x matches_stub=%d snapshot=%s "
		        "changes_since_first_verify=%llu}\n", f20[0], f20[1], f20[2], stub ? 1 : 0,
		        s_s1.f20_have ? "taken" : "NONE(no passing verify)", (unsigned long long)s_s1.f20_changes);
	}
	fprintf(stderr, "[S1-LOWMEM] REPORT exec_return_0x284c{fetches=%llu opcode_ok=%llu bad=%llu",
	        (unsigned long long)s_s1.xr_count, (unsigned long long)s_s1.xr_ok, (unsigned long long)s_s1.xr_bad);
	if (s_s1.xr_bad)
		fprintf(stderr, " first_bad{pc=%08x alias=%04x phys=%04x}", s_s1.xr_bad_pc, s_s1.xr_bad_alias,
		        s_s1.xr_bad_phys);
	fprintf(stderr, "} -- the F-line bridge's authenticated Execute68k returns; opcode read through NATMEM_EMU "
	        "(the view the 68k emulator fetches through), expect fe41\n");
	fprintf(stderr, "[S1-LOWMEM] REPORT resume_redirect_words01{writes=%llu to_phys_0_4=%llu to_alias=%llu "
	        "other=%llu}\n", (unsigned long long)s_s1.rr_writes, (unsigned long long)s_s1.rr_phys01,
	        (unsigned long long)s_s1.rr_alias, (unsigned long long)s_s1.rr_other);
	fprintf(stderr, "[S1-LOWMEM] REPORT interp_route{dr1_alias=%llu dr0_physical=%llu}\n",
	        (unsigned long long)s_s1_interp_route[1], (unsigned long long)s_s1_interp_route[0]);
	uint64_t diverts = 0, alias_words = 0;
	ns_s1_fetch_report(&diverts, &alias_words);
	fprintf(stderr, "[S1-LOWMEM] REPORT fetch{ir0_low_uncached_diverts=%llu alias_fetch_words=%llu} "
	        "jit{sites=%llu refused=%llu chains_into_low_suppressed=%llu}%s\n",
	        (unsigned long long)diverts, (unsigned long long)alias_words,
	        (unsigned long long)(&ns_s1_jit_sites ? ns_s1_jit_sites : 0),
	        (unsigned long long)(&ns_s1_jit_sites_refused ? ns_s1_jit_sites_refused : 0),
	        (unsigned long long)(&ns_s1_jit_chain_suppressed ? ns_s1_jit_chain_suppressed : 0),
	        &ns_s1_jit_sites ? "" : " (legacy JIT not linked: jit counts UNPRINTED)");
	fflush(stderr);
}
/* Quit() calls this after the CPU is quiescent and before guest RAM is released, the
 * same slot as ns_exit_ramdump_now().  Runs only when S1 receipts were requested, so an
 * unarmed run prints nothing new; the report is once-guarded, so the atexit
 * registration then does nothing. */
extern "C" void ns_s1_report_before_release(void)
{
	if (ns_s1_receipts)
		ns_s1_report();
}
extern "C" void ns_s1_register_report(void)
{
	static bool registered;
	if (!registered) {
		registered = true;
		NSExitDumpRegisterNamed("s1_lowmem_report", ns_s1_report);
	}
}

/* ===========================================================================
 * #1621 S3 PR1 -- NS_M18_XLATE=1 (DEFAULT OFF): the interpreter lane and the host HLE
 * accessor (inside a DR=1 handler) translate through the guest's LIVE map.
 * Design: docs/newworld-boot/I1621-TRANSLATION-DESIGN.md §2, §3.1, §4.1, §6 S3; plan:
 * #1621 "S3 implementation plan" (PR1).  Adapter: guest_xlate.h (guest_data_mmu_live.cpp).
 *
 * WHY (technical).  Flat serving puts a DR=1 access on frame == EA.  The NanoKernel's own
 * map (DBAT, then SR + HTAB PTE, installed on demand from its FlatPageList by its DSI
 * handler) names a different frame for most of RAM -- low memory +0x4000, higher pieces
 * +0x25c000/+0x35d000/+0x360000 on VM off (§3.2).  Any agent that uses the guest's map
 * (the NK in real mode, a device, our canonical paths) then disagrees with flat code about
 * where one page lives (#2288's clobbered DSI handler).  Here a DR=1 interpreter access is
 * looked up in a software TLB; a miss walks the live map and sets R/C; a miss with no PTE
 * is the guest's DSI, delivered by the existing canonical transaction; a hit is served at
 * NATMEM + PA.  An IR=1 fetch does the same through the fetch table and the canonical ISI.
 * WHY (plain).  Ask the Mac where its memory is, instead of assuming.
 *
 * LANE CONSISTENCY (§3.1) -- the part that decides what PR1 may arm on:
 *  - CPU lanes: only the interpreter runs.  The legacy JIT, the ijit, the #1882 split, the
 *    EDP redirect and S1a are refused by the startup interlock (main_unix.cpp
 *    ns_xlate_prepare); the VM shadow's publish fail-stops (main_unix.cpp).
 *  - Host HLE inside an EmulOp/native-op handler whose trapping MSR has DR=1: resolved by
 *    guest_tlb_resolve_effective (TLB, DBAT, PTE, then the page-list frame), §2.3.
 *  - Host code OUTSIDE such a handler (the 60 Hz Ticks bump on the timer thread, Time, the
 *    XLM_* block, the 68k vector seeds, DisableInterrupt's XLM_IRQ_NEST) cannot use the
 *    CPU-thread TLB.  For low memory it keeps the STATIC view S1a built and verified:
 *    flat until the NK's page list says +0x4000, then the alias (ns_s1_activate_now, which
 *    also migrates the XLM block and re-seeds the 68k vectors).  XLATE re-uses that
 *    machinery for its host half only; s1::xlate_low_consistent() is the rule that a CPU
 *    frame must match the host's view, and a disagreement either activates the alias (the
 *    first shifted access) or fail-stops.  Host code outside a handler ABOVE 0x00c00000
 *    keeps its existing route (the paged-MMU consult) and is NOT made consistent here --
 *    see "WHAT THIS DOES NOT ESTABLISH".
 *
 * WHAT THIS DOES NOT ESTABLISH (state with any reading):
 *  - Out-of-handler host accesses above 0x00c00000 are served by the paged-MMU consult,
 *    which is identity on a soft miss.  They are UNCOUNTED here; the S0 census's hle lane
 *    counts only in-handler accesses.  SUSPECTED rare (DMA uses physical addresses).
 *  - The HLE accessor does not know the access direction: it resolves as a READ (sets R,
 *    not C, and does not refuse a write to a write-protected page).  VM off has no pager
 *    that trusts C.
 *  - A bare host pointer (width 0, Mac2HostAddr) is translated on its first page only; a
 *    caller that walks it across a piece boundary reaches the flat neighbour (counted as
 *    hle_w0, not refused).
 *  - The 68k re-seed at a synchronous alias activation can overwrite guest-written vector
 *    cells (S1a has the same seed at its activation seam).
 * ======================================================================== */
extern "C" uint32 ns_sheepmem_data_base, ns_sheepmem_data_size; /* main_unix.cpp */
extern "C" bool ns_s1_activate_now(void);                       /* main_unix.cpp */
extern "C" void ns_xlate_dcache_counts(uint64_t out[11]);       /* ppc-cpu.cpp */
static void ns_xlate_report(void);
static struct {
	uint64_t armed_ms, refused_ms;
	uint32_t arm_pc, arm_msr, arm_sdr1;
	const char *arm_lane, *refused;
	uint64_t low_sync_activations, low_checks_slow;
	uint64_t hle_scopes, hle_served, hle_refused_flat, hle_aperture, hle_multi_page;
	uint64_t hle_other_thread, hle_w0;
	uint64_t host_tail;
	uint64_t data_mmio_fallthrough, data_census_served;
	int reported;
} s_xl;

/* The one reader of NS_M18_XLATE.  Exactly "1" requests; anything else set is a refused
 * value (printed by ns_xlate_prepare), unset is silence.  Latched: #1634 measured an
 * uncached getenv at 66% of the CPU thread. */
extern "C" const char *ns_xlate_env(void)
{
	static int done;
	static const char *value;
	if (!done) {
		done = 1;
		value = getenv("NS_M18_XLATE");
	}
	return value;
}

extern "C" void ns_xlate_fail_stop(const char *why)
{
	fprintf(stderr, "[XLATE] FAIL-STOP reason=%s t_ms=%llu -- one guest page would be served on "
	        "two host frames (design §3.1); stopping rather than serving a split\n", why,
	        (unsigned long long)ns_dsi_band_now_ms());
	ns_xlate_report();
	fflush(stderr);
	ns_fatal_exit_dumps("xlate");
	abort();
}

/* A late reconciliation (nk_kdp_identity.h) moves the identity KDP outside the
 * SDR1 write that the handler below guards, so the same two consequences must
 * follow here: an armed Stage 6 EDP frame cannot be retargeted (stop, exactly as
 * for a relocation seen at the write), and the KDP/InfoRecord alias follows the
 * new KDP under the handler's own range check.  Called from every seam that can
 * promote (the SDR1 handler, the DEC delivery seam); the ISI/DSI units only set
 * late_pending and leave this to the next of those seams. */
extern "C" void ns_nk_identity_apply_late_relocation(void)
{
	NsNkKdpIdentity &id = ns_nk_kdp_identity_state();
	if (__builtin_expect(!id.late_pending, 1))
		return;
	id.late_pending = 0;
	const uint32_t new_kdp = ns_nk_live_kdp_base(id.kernel_sdr1);
	if (ns_wp3_edp_one_page() && ns_edp_redirect_live_edp != 0 &&
	    new_kdp + 0x1000u != ns_edp_redirect_live_edp)
		ns_xlate_fail_stop("wp3-edp-live-frame-changed");
	if (ns_kdp_inforec_alias_live_kdp != 0) {
		ns_kdp_inforec_alias_live_kdp =
			(new_kdp != 0 && new_kdp != (uint32_t)KernelDataAddr &&
			 new_kdp >= RAMBase + 0x1000u &&
			 (uint64_t)new_kdp + 0x1000u <= (uint64_t)RAMBase + (uint64_t)RAMSize)
			? new_kdp : 0u;
		ns_xlate_edp_route_changed();
	}
}

extern "C" void ns_xlate_register_report(void)
{
	static bool registered;
	if (!registered) {
		registered = true;
		NSExitDumpRegisterNamed("xlate_report", ns_xlate_report);
	}
}

/* A refusal after startup: nothing has been served translated yet (the lanes consult
 * ns_xlate_armed, still 0), and the S1a host alias is withdrawn before it activates, so
 * the run continues exactly as an unrequested one.  If the alias is already active the
 * host has moved low memory and the CPU cannot follow: that is a fail-stop, not a
 * refusal. */
static void ns_xlate_refuse_runtime(const char *why, uint32 pc, uint32 msr)
{
	if (ns_s1_low_armed)
		ns_xlate_fail_stop(why);
	ns_xlate_requested = 0;
	ns_s1_requested = 0;
	s_xl.refused = why;
	s_xl.refused_ms = ns_dsi_band_now_ms();
	fprintf(stderr, "[XLATE] REFUSED reason=%s at=first-translated-access pc=%08x msr=%08x -- NOT "
	        "armed; every lane unchanged, host low-memory alias withdrawn before activation\n",
	        why, pc, msr);
	fflush(stderr);
}

/* #2871 Coherent Memory: withdraw a startup XLATE request before any guest instruction
 * has run (main_unix.cpp ns_memory_arch_finalize, after PatchROM binds the ROM identity and
 * finds it outside Coherent Memory's measured scope, exact v02.28).
 * WHY (technical): the request has to be made at the NATMEM_EMU seam, where XLATE prepares
 * the S1a host alias, but the ROM identity is bound only later, in PatchROM.  Between the
 * two nothing has been translated (ns_xlate_armed is 0, the alias has not activated), so
 * clearing the request leaves the run exactly as an unrequested one -- the same state
 * ns_xlate_refuse_runtime relies on.  WHY (plain): if the ROM turns out to be one Coherent
 * Memory was never measured on, back out before the Mac starts, cleanly.
 * Limits: refuses (fail-stop) if XLATE already armed or the alias already activated; that
 * cannot happen before guest execution and would mean the call site moved. */
extern "C" void ns_xlate_withdraw_before_execution(const char *why)
{
	if (!ns_xlate_requested)
		return;
	if (ns_xlate_armed || ns_s1_low_armed)
		ns_xlate_fail_stop("withdraw-after-arming");
	ns_xlate_requested = 0;
	ns_s1_requested = 0;
	s_xl.refused = why;
	s_xl.refused_ms = ns_dsi_band_now_ms();
	fprintf(stderr, "[XLATE] WITHDRAWN reason=%s before guest execution -- NOT armed; every lane "
	        "unchanged, host low-memory alias never activated\n", why);
	fflush(stderr);
}

/* Runtime half of the interlock, at the first MSR[DR]=1 or [IR]=1 access (the earliest
 * point a translation can matter, and the earliest the ROM family is certainly known).
 * The environment half ran at startup (main_unix.cpp ns_xlate_prepare). */
extern void DiskSetSpanStagingHook(bool (*needs_staging)(uint32_t, uint32_t)); /* shared/disk.cpp */
static uint32_t s_xl_jit_flush_pending;   /* B-prime JIT lane (defined in use below) */
/* #2967: the XLATE JIT flush requests, through the shared request (wake bit): level 1 =
 * flush unconditionally (arming), 2 = re-check the arena alias at the next IR=1 dispatch.
 * Exported so the NS_TEST_JIT_FLUSH_WAKE fixture drives exactly these requests; level 0
 * withdraws a fixture's request (the fixture plays the dispatcher; never a production call). */
extern "C" void ns_xlate_request_jit_flush(uint32_t level)
{
	if (level == 0) {
		s_xl_jit_flush_pending = 0;
		return;
	}
	ns_jit_flush_latch_request(&s_xl_jit_flush_pending, level,
	                           level == 1u ? NS_JIT_LATCH_XL_ARM : NS_JIT_LATCH_XL_ALIAS);
}
static void ns_xlate_jit_tlb_clear(void);
static bool ns_xlate_prime_needs_staging(uint32_t addr, uint32_t len);
static int ns_xlate_vmgb_precheck(uint32_t addr, uint32_t len, int *out_reason, uint32_t *out_pa);
static int ns_xlate_vmgb_precheck_access(uint32_t addr, uint32_t len, int access, int *out_reason, uint32_t *out_pa);
/* #2967 NS_TEST_JIT_FLUSH_GAP fixture only: forces the alias re-check's answer (1 = alias where
 * it was, 0 = moved); -1 = production (the real translation decides). */
static int s_xl_test_alias_ok = -1;
extern "C" void ns_xlate_test_force_alias(int ok) { s_xl_test_alias_ok = ok; }
static uint64_t s_xl_pre_sdr1_defers = 0;   /* translated accesses before the guest set SDR1 (#1621 Q9) */
/* The "rom-area" aperture as registered below (guest_xlate.h); size 0 = not registered. */
extern "C" { uint32_t ns_xlate_rom_area_base = 0, ns_xlate_rom_area_size = 0; }
static bool s_xl_apertures_registered;
extern "C" uint64_t ns_xlate_pre_sdr1_defer_count(void)
{
	return s_xl_pre_sdr1_defers;
}

/* #2871 Coherent VM-on Stage 1: miss-only fallback admission for fw-handoff and
 * nk-private-above-usable.  Before StartVM, VMLogicalPages == usable_pages (0xfa23 on
 * 256 MiB) so pre-VM unmapped accesses to BootGlobsAddr (0x0fa22xxx) and live-KDP mirrors
 * (0x0fdfxxxx) keep flat host backing.  Once StartVM grows VMLogicalPages past usable_pages,
 * admission closes cleanly so BAT/HTAB mappings and kDsiNoTranslation VM demand-paging faults
 * both work through [0x0fa22000, 0x10000000). */
/* Bounded receipt (first 8, then powers of two) for a Mac OS-specific host
 * surface serving while a FOREIGN SDR1 is current (nk_kdp_identity.h): the
 * eager forge-kdp-edp aperture and the upper-RAM fallback both encode Mac OS
 * layout, not the foreign context's map.  Observation only; scoping these
 * surfaces to the kernel context is follow-up work.  Blind to JIT accesses that
 * hit an already-cached host page (they never reach these C paths). */
static void ns_xlate_foreign_flat_note(const char *what, uint32_t ea, uint32_t sdr1)
{
	static uint64_t s_n = 0;
	const uint64_t n = ++s_n;
	if (ns_nk_identity_receipt_due(n))
		fprintf(stderr, "[NK-KDP] FOREIGN-FLAT #%llu what=%s ea=%08x sdr1=%08x identity_kdp=%08x "
		        "-- Mac OS host surface served under a foreign SDR1\n",
		        (unsigned long long)n, what, ea, sdr1, ns_nk_kdp_identity_state().kdp);
}

static bool ns_xlate_upper_ram_fallback_admit(void *opaque, uint32_t ea)
{
	const bool is_handoff = opaque != NULL;
	const uint32_t sdr1 = PagedMmuEnabled() ? pml_live_get_sdr1() : 0u;
	if (sdr1 == 0u)
		return false;
	const uint32_t kdp = ns_nk_live_kdp_base(sdr1);
	if (kdp < RAMBase || (uint64_t)kdp + 0x6acu > (uint64_t)RAMBase + RAMSize)
		return false;
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);   /* VMLogicalPages */
	const uint32_t usable_top = ns_nk_usable_top != 0 ? ns_nk_usable_top : RAMBase + RAMSize;
	const uint32_t usable_pages = (usable_top - RAMBase + 0xfffu) >> 12;
	const bool admit = is_handoff
		? (entries <= usable_pages)
		: (ea >= RAMBase && ((ea - RAMBase) >> 12) >= entries);
	static uint32_t s_admit_logged = 0, s_refuse_logged = 0;
	if (admit && s_admit_logged < 16u) {
		++s_admit_logged;
		fprintf(stderr, "[XLATE] UPPER-RAM-FALLBACK #%u kind=%s ea=%08x kdp=%08x "
		        "logical_pages=0x%x usable_pages=0x%x\n",
		        s_admit_logged, is_handoff ? "fw-handoff" : "nk-private",
		        ea, kdp, entries, usable_pages);
	} else if (!admit && s_refuse_logged < 16u) {
		++s_refuse_logged;
		fprintf(stderr, "[XLATE] UPPER-RAM-VM-FAULT #%u kind=%s ea=%08x kdp=%08x "
		        "logical_pages=0x%x usable_pages=0x%x\n",
		        s_refuse_logged, is_handoff ? "fw-handoff" : "nk-private",
		        ea, kdp, entries, usable_pages);
	}
	if (admit && __builtin_expect(!ns_nk_identity_kernel_context(sdr1), 0))
		ns_xlate_foreign_flat_note("upper-ram-fallback", ea, sdr1);
	return admit;
}

extern "C" bool ns_xlate_try_arm(uint32 msr, uint32 pc, const char *lane)
{
	if (ns_xlate_armed)
		return true;
	if (!ns_xlate_requested)
		return false;
	/* #1621 Q9 (refuted 2026-10-03, n=2): translated accesses DO happen before the NK's
	 * page table exists.  The Trampoline runs under Open Firmware with IR=DR=1 and SDR1=0
	 * (first one: pc 0020f078, msr f072), and arming there sent its first fetch to the
	 * canonical ISI path, which has no table to walk -> reject=4 -> abort at 0.7 s.  On
	 * this emulator OF's /mmu is the V=P stub ([S2B-OFCI] MINIMALLY-REAL V=P), so those
	 * accesses are identity by construction, which is exactly what the unarmed lanes
	 * serve.  So stay requested-but-unarmed, and retry on the next translated access,
	 * until the guest installs a page table (the NK's mtsdr1).  Plain terms: don't start
	 * translating until the guest's own memory map exists.  This is not a refusal. */
	if (PagedMmuEnabled() && pml_live_get_sdr1() == 0u) {
		++s_xl_pre_sdr1_defers;
		return false;
	}
	using namespace newsheep::nkdr::internal;
	const char *why = NULL;
	/* A miss must become the guest's DSI/ISI, which only the canonical transactions can
	 * deliver, and they are authorized per ROM family (guest_dsi_live.cpp header). */
	if (!guest_dsi_live_route_authorized())
		why = "dsi-route-not-authorized-on-this-rom";
	/* The S1a verify and the census page-list decode read the PML shadow. */
	else if (!PagedMmuEnabled())
		why = "paged-mmu-off";
	else if (ns_m18_vm_shadow_active_flag != 0)
		why = "vm-shadow-already-published";
	if (!why && !s_xl_apertures_registered) {
		/* §2.4 apertures: regions the real machine does not have stay on their host
		 * backing.  Each is a page-rounded EA range the TLB never translates. */
		/* #2927 C4: the JIT's jump cache admits RAM-source probes into the ROM area only
		 * when its target range lies inside THIS registration (ppc-jit.cpp
		 * jit_indirect_lookup_site_ok), so the record is written from the same two values
		 * and only when the registration succeeded.  Apertures are never removed. */
		const int rom_area_idx = guest_xlate_add_aperture("rom-area", ROMBase, ROM_AREA_SIZE);
		if (rom_area_idx >= 0) {
			ns_xlate_rom_area_base = ROMBase;
			ns_xlate_rom_area_size = ROM_AREA_SIZE;
		}
		bool ok = rom_area_idx >= 0 &&
		          guest_xlate_add_aperture("rom-shadow-ffc", 0xffc00000u, 0x00400000u) >= 0 &&
		          guest_xlate_add_aperture("forge-kdp-edp", 0x68ff0000u, 0x00010000u) >= 0 &&
		          /* The emulator-built device tree and UniversalInfoTable: published to the
		           * guest as DeviceTreeBase=0x6400000c / UniversalInfoTableBase=0x6403c4a4
		           * and backed by the NATMEM_EMU top-up [64000000,64080000).  No guest map
		           * holds it, so translating it faulted the arena's first UIT store and the
		           * NK's retry, which then spun (#1621 PR1 round 2, receipt #3/#4). */
		          guest_xlate_add_aperture("dt-uit-topup", 0x64000000u, 0x00080000u) >= 0 &&
		          /* The OF->MacOS handoff block the emulator populates at BootGlobsAddr
		           * (above usable RAM): read by early 68k code by physical EA with DR=1,
		           * but reclaimed as logical RAM once StartVM expands VMLogicalPages.
		           * Miss-only fallback keeps pre-VM flat serving while letting BAT/HTAB
		           * mappings and VM demand-paging DSIs work (#2871). */
		          (BootGlobsAddr == 0 ||
		           guest_xlate_add_fallback_aperture("fw-handoff", BootGlobsAddr & ~0xfffu, 0x1000u,
		                                             ns_xlate_upper_ram_fallback_admit,
		                                             (void *)(uintptr_t)1) >= 0) &&
		          /* NK-private physical memory above the usable bank top: the live KDP, IRP
		           * and HTAB.  CFGINFO/INFORECS mirrors hand pre-VM 68k code live-KDP
		           * pointers with DR=1; miss-only fallback preserves that pre-VM route while
		           * returning the range to BAT/HTAB translation and VM faults once
		           * VMLogicalPages grows past EA (#2871). */
		          (ns_nk_usable_top == 0 || ns_nk_usable_top >= RAMBase + RAMSize ||
		           guest_xlate_add_fallback_aperture("nk-private-above-usable",
		                                             ns_nk_usable_top & ~0xfffu,
		                                             RAMBase + RAMSize - (ns_nk_usable_top & ~0xfffu),
		                                             ns_xlate_upper_ram_fallback_admit,
		                                             NULL) >= 0);
		/* The signal stack and SheepMem follow the ROM area (main_unix.cpp SheepMem::Init);
		 * thunks and EmulOp scratch live there, outside every guest map. */
		if (ok && ns_sheepmem_data_base > ROMBase + ROM_AREA_SIZE && ns_sheepmem_data_size)
			ok = guest_xlate_add_aperture("sigstack-sheepmem", ROMBase + ROM_AREA_SIZE,
			                              ns_sheepmem_data_base + ns_sheepmem_data_size -
			                              (ROMBase + ROM_AREA_SIZE)) >= 0;
		if (!ok)
			why = "aperture-registration-failed";
		else
			s_xl_apertures_registered = true;
	}
	if (!why) {
		if (!guest_xlate_arm())
			why = "no-ram-geometry";
		/* Last, because it is the one check with an effect: the ISI module owns its
		 * authority and this admits the XLATE-only widening of its route
		 * (guest_isi_live.cpp guest_isi_live_route_live) iff the ROM family's ISI row
		 * exists. */
		else if (!guest_isi_live_xlate_admit())
			why = "isi-route-not-authorized-on-this-rom";
	}
	if (why) {
		ns_xlate_refuse_runtime(why, pc, msr);
		return false;
	}
	s_xl.armed_ms = ns_dsi_band_now_ms();
	s_xl.arm_pc = pc;
	s_xl.arm_msr = msr;
	s_xl.arm_sdr1 = PagedMmuEnabled() ? pml_live_get_sdr1() : 0u;
	s_xl.arm_lane = lane;
	ns_xlate_register_report();
	/* The E1 harness token (#2847 sizing report §1.8): the lanes that translate when they run.
	 * jit = the legacy JIT overlay + fetch gate; ijit = DR=1 deopt through its realm (it runs
	 * only with NS_GUEST_INSTRUCTION_A64=1); hle = in-handler host accesses. */
	fprintf(stderr, "[XLATE] ARMED lanes=interp,ijit,jit,hle legacy_jit_running=%d ijit_running=%d\n",
	        getenv("NS_USE_JIT") && strcmp(getenv("NS_USE_JIT"), "0") == 0 ? 0 : 1,
	        getenv("NS_GUEST_INSTRUCTION_A64") && strcmp(getenv("NS_GUEST_INSTRUCTION_A64"), "1") == 0);
	fprintf(stderr, "[XLATE] ARMED source=env NS_M18_XLATE=1 lane=%s pc=%08x msr=%08x sdr1=%08x "
	        "t_ms=%llu rule=DR/IR=1->guest-map(TLB) miss->canonical DSI/ISI; lanes=interp-data,"
	        "interp-fetch(decode-cache keyed by mode+pa),hle-in-handler-DR1(intent,no-flat-fallback); host-low=static(S1a alias at activation)%s\n",
	        lane, pc, msr, s_xl.arm_sdr1, (unsigned long long)s_xl.armed_ms,
	        "");
	fprintf(stderr, "[XLATE] ARMED deferred_pre_sdr1=%llu -- translated accesses before the guest "
	        "installed SDR1, served as today (OF's /mmu is V=P here, #1621 Q9)\n",
	        (unsigned long long)s_xl_pre_sdr1_defers);
	guest_xlate_report_apertures(stderr, "[XLATE] ARMED");
	fflush(stderr);
	DiskSetSpanStagingHook(ns_xlate_prime_needs_staging);   /* review gap 3 */
	vmgb_hle_span_precheck = ns_xlate_vmgb_precheck;
	vmgb_hle_span_precheck_access = ns_xlate_vmgb_precheck_access;
	/* B-prime JIT lane: blocks translated before arming carry no TLB overlay. */
	memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
	ns_xlate_jit_tlb_clear_meta();
	/* #2967: arming can run in the interp-data lane inside an inline bridge, i.e. under
	 * generated code: the shared request also raises the wake bit (ns_jit_flush_latch.h). */
	ns_xlate_request_jit_flush(1u);
	__atomic_store_n(&ns_xlate_armed, 1u, __ATOMIC_RELEASE);
	return true;
}

/* The CPU-frame / host-view coupling (s1::xlate_low_consistent).  The inline test runs on
 * every served low access; this slow path runs only on a disagreement. */
extern "C" void ns_xlate_low_disagree(uint32 ea, uint32 pa, const char *lane)
{
	++s_xl.low_checks_slow;
	const uint32_t static_end = ns_xlate_static_low_end;
	if (ns_s1_low_armed) {
		fprintf(stderr, "[XLATE] low frame disagrees with active static alias: lane=%s ea=%08x "
		        "pa=%08x static_end=%08x\n", lane, ea, pa, static_end);
		ns_xlate_fail_stop(ea < static_end ? "low-frame-disagrees-with-active-alias"
		                                   : "low-tail-unmodelled");
	}
	/* Before activation the host view is flat.  The first translated low access on a
	 * shifted frame is the moment the CPU's view moves, so the host's must move with it,
	 * now, before this access is served. */
	if (ea < static_end && pa != ea + s1::SHIFT) {
		fprintf(stderr, "[XLATE] low frame not modelled by the static alias: lane=%s ea=%08x "
		        "pa=%08x static_end=%08x\n", lane, ea, pa, static_end);
		ns_xlate_fail_stop("low-frame-unmodelled-before-alias");
	}
	if (!ns_s1_requested)
		ns_xlate_fail_stop("low-remap-without-alias-request");
	paged_mmu_arch_state_t st;
	if (!pml_live_try_arch_state(&st) || st.sdr1 == 0)
		ns_xlate_fail_stop("low-remap-before-sdr1");
	s1::LowMapProbe probe = { ns_s1_pl_cb, ns_s1_xl_cb, &st };
	const s1::VerifyReport r = ns_s1_verify_range(probe, static_end);
	if (r.result != s1::VERIFY_PASS) {
		fprintf(stderr, "[XLATE] low alias cannot activate: verify=%s page=%08x frame=%08x "
		        "(lane=%s ea=%08x pa=%08x static_end=%08x)\n", s1::verify_name(r.result), r.bad_page,
		        r.bad_frame, lane, ea, pa, static_end);
		ns_xlate_fail_stop("low-remap-before-alias-verifies");
	}
	if (!ns_s1_activate_now())
		ns_xlate_fail_stop("low-alias-build-failed");
	++s_xl.low_sync_activations;
	s_s1.first = r; s_s1.last = r; ++s_s1.verifies;
	s_s1.first_pass_ms = ns_dsi_band_now_ms();
	if (!s_s1.first_pass_ms) s_s1.first_pass_ms = 1;
	ns_s1_vector_check();
	fprintf(stderr, "[XLATE] LOW-ALIAS ACTIVE seam=first-shifted-access lane=%s ea=%08x pa=%08x "
	        "t_ms=%llu verify=PASS pages=%u sdr1=%08x static_end=%08x -- host low memory now follows the guest map\n",
	        lane, ea, pa, (unsigned long long)s_s1.first_pass_ms, r.pages, st.sdr1, static_end);
	fflush(stderr);
}
static inline void ns_xlate_low_note(uint32 ea, uint32 pa, const char *lane)
{
	const bool active_alias = ns_s1_low_armed != 0;
	if (active_alias && ea >= ns_xlate_static_low_end)
		return;
	if (__builtin_expect(!s1::xlate_low_consistent(ea, pa, active_alias), 0))
		ns_xlate_low_disagree(ea, pa, lane);
}

/* vm.hpp's S1 branch, under XLATE: a host access outside a DR=1 handler to the alias's
 * private tail [SHIFT_END, LOW_END) would read bytes no CPU lane serves (the CPU serves
 * the tail's real frame).
 * #2847 B-prime E2: first OBSERVED on the make-e2e installer-CD arm (newworld-e2e-v0228,
 * 9.2.2 ISO, VM off), 21 s in, right after a code resource was CheckLoad-staged at
 * 0x00bfb9c0..0x00bfc440, i.e. heap that reaches into the tail.  E1d's installed-disk arm
 * never touched it.  WHY (technical): the tail is ordinary heap the NK maps like any other
 * page; the S1a private block is a stale second home.  So resolve the address through the
 * NanoKernel's FlatPageList (ns_xlate_host_thread_pa, read-only, the table the CPU lanes'
 * fills come from) and serve the real frame.  WHY (plain): a host helper reading the top
 * of low memory now sees the same bytes the Mac does, instead of stopping the run.
 * Limits: a page the list cannot resolve (non-resident, BAT/HTAB-only) still fail-stops;
 * the answer is per access (no caching), and it races the guest exactly as a flat access
 * would.  Returns the physical address to serve. */
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa);
static int ns_xlate_resolve_mac_logical(uint32_t ea, uint32_t *pa, bool identified_reader);
extern "C" uint32_t ns_xlate_host_tail(uint32_t addr, void *caller)
{
	++s_xl.host_tail;
	uint32_t pa = 0;
	/* Generic accessor: not an identified host reader, so a CPU-thread caller keeps
	 * the live map under a foreign SDR1 (see ns_xlate_resolve_mac_logical). */
	const int r = ns_xlate_resolve_mac_logical(addr, &pa, false);
	static unsigned printed;
	if (r != 1 || printed < 8) {
		++printed;
		Dl_info di;
		const char *sym = dladdr(caller, &di) && di.dli_sname ? di.dli_sname : "?";
		fprintf(stderr, "[XLATE] host access to the alias tail addr=%08x outside a DR=1 handler "
		        "caller=%p sym=%s resolve=%d pa=%08x%s\n", addr, caller, sym, r, pa,
		        r == 1 ? " -- served at the page-list frame" : "");
	}
	if (r != 1)
		ns_xlate_fail_stop("host-access-to-alias-tail");
	return pa;
}

/* ---- §2.3: the HLE accessor inside an EmulOp/native-op handler ---------------------
 * Scope is entered by the two handler entries (sheepshaver_glue.cpp execute_emul_op and
 * NksNativeOpScope) and suspended across nested guest execution (ppc-cpu.cpp execute()),
 * the #1882 phase-2c precedent.  Only a DR=1 trapping context is translated: a DR=0
 * caller's pointers are physical.  CPU thread only (the TLB is not thread-safe). */
extern "C" { volatile uint32_t ns_xlate_hle_scope = 0; }
static pthread_t s_xl_hle_thread;
extern "C" uint32_t ns_xlate_hle_scope_enter(uint32_t trapping_msr)
{
	if (!ns_xlate_armed)
		return 0;
	const uint32_t token = 2u | (ns_xlate_hle_scope ? 1u : 0u);
	s_xl_hle_thread = pthread_self();
	ns_xlate_hle_scope = (trapping_msr & 0x10u) ? 1u : 0u;
	++s_xl.hle_scopes;
	return token;
}
extern "C" void ns_xlate_hle_scope_leave(uint32_t token)
{
	if (token & 2u)
		ns_xlate_hle_scope = token & 1u;
}
extern "C" uint32_t ns_xlate_hle_scope_suspend(void)
{
	const uint32_t prev = ns_xlate_hle_scope;
	ns_xlate_hle_scope = 0;
	return prev;
}
extern "C" void ns_xlate_hle_scope_resume(uint32_t prev)
{
	ns_xlate_hle_scope = prev;
}
/* The NanoKernel FlatPageList frame for logical `ea` -- what its DSI handler would
 * install.  Same KDP fields the census reads (ns_fl_pagelist_lookup), plus the 68040
 * descriptor's write-protect bit (M68pdWriteProtect, 0x4; VMInit sets it on its own page
 * array, I1151-EXTERNAL-VM-RESEARCH.md). */
/* Bounded receipt for an HLE FlatPageList consult refused under a foreign SDR1
 * (nk_kdp_identity.h): first 8, then powers of two. */
static void ns_xlate_hle_foreign_refusal_note(const char *what, uint32_t sdr1)
{
	static uint64_t s_n = 0;
	const uint64_t n = ++s_n;
	if (ns_nk_identity_receipt_due(n))
		fprintf(stderr, "[NK-KDP] HLE-REFUSED #%llu what=%s sdr1=%08x identity_kdp=%08x "
		        "-- FlatPageList is not consulted outside the kernel's translation context\n",
		        (unsigned long long)n, what, sdr1, ns_nk_kdp_identity_state().kdp);
}
/* Decode Mac OS's FlatPageList row for logical `ea` against the HTAB that `sdr1`
 * names.  Callers choose the SDR1: the live one in the kernel's own context, or
 * the NanoKernel identity's kernel SDR1 for host-side readers under a foreign
 * SDR1 (ns_xlate_host_thread_pa).  Reads are physical; no SR is consulted. */
static guest_tlb_page_list_status_t ns_xlate_page_list_decode(uint32_t sdr1, uint32_t kdp,
                                                              uint32_t ea,
                                                              uint32_t *out_frame,
                                                              bool *out_writable)
{
	*out_frame = 0;
	*out_writable = false;
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((sdr1 & 0x1ffu) + 1u) << 16;
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	/* Physical KDP fields must fit before the first read, even if a
	 * restored or just-relocated map has not been used by the CPU yet. */
	if (kdp < RAMBase || (uint64_t)kdp + 0x6b4u > ram_top)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);
	if (!flat || (flat & 3u) || flat < RAMBase ||
	    (uint64_t)flat + (uint64_t)entries * 4u > ram_top || (ea >> 12) >= entries)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	const uint32_t desc = vm_phys_read_memory_4(flat + (ea >> 12) * 4u);
	uint32_t frame = 0;
	const int pl = NsVmFlatPageDecode(desc, htaborg, htab_bytes, ns_fmc_eff_read32, 0, &frame);
	if (pl == 0)
		return GUEST_TLB_PAGE_LIST_NONRESIDENT;
	if (pl != 1)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	*out_frame = frame;
	*out_writable = (desc & 0x4u) == 0;
	return GUEST_TLB_PAGE_LIST_RESIDENT;
}
static guest_tlb_page_list_status_t ns_xlate_page_list_cb(void *, uint32_t ea,
                                                          uint32_t *out_frame,
                                                          bool *out_writable)
{
	*out_frame = 0;
	*out_writable = false;
	const uint32_t sdr1 = pml_live_get_sdr1();
	if (!sdr1)
		return GUEST_TLB_PAGE_LIST_FAILURE;
	/* The FlatPageList is Mac OS's map for the KERNEL's HTAB; pairing it with a
	 * foreign HTAB would decode Mac descriptor indices against someone else's
	 * PTEGs.  Refuse (the HLE caller counts hle_refused) rather than act. */
	if (!ns_nk_identity_kernel_context(sdr1)) {
		ns_xlate_hle_foreign_refusal_note("page-list", sdr1);
		return GUEST_TLB_PAGE_LIST_FAILURE;
	}
	return ns_xlate_page_list_decode(sdr1, ns_nk_live_kdp_base(sdr1), ea, out_frame,
	                                 out_writable);
}
/* #2871 Stage 4: live adapter entry points in guest_data_mmu_live.cpp for FlatPageList
 * write-side dirtying (S5) and PA->EA reverse-indexed icbi cross-alias invalidation. */
extern "C" {
guest_tlb_resolve_status_t guest_xlate_hle_resolve_flat(
	uint32_t ea, bool write, guest_tlb_flat_page_list_info_fn flat_info, void *opaque,
	uint8_t **out_host, uint32_t *out_pa);
void guest_xlate_pa_index_record(uint32_t pa_page, uint32_t ea_page);
unsigned guest_xlate_pa_index_take_aliases(uint32_t pa_page, uint32_t exclude_ea_page,
                                           uint32_t *out, unsigned cap, bool *out_overflow);
void guest_xlate_pa_index_reset(void);
void guest_xlate_get_pa_index_stats(guest_tlb_pa_index_stats_t *out);
}
static bool ns_xlate_flat_page_list_info_cb(void *, guest_tlb_flat_page_list_t *out)
{
	if (!out)
		return false;
	const uint32_t sdr1 = pml_live_get_sdr1();
	if (!sdr1)
		return false;
	/* Write-side dirtying CASes PTEs in the CURRENT HTAB using Mac OS descriptor
	 * indices: only valid in the kernel's own translation context. */
	if (!ns_nk_identity_kernel_context(sdr1)) {
		ns_xlate_hle_foreign_refusal_note("flat-page-list", sdr1);
		return false;
	}
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htab_bytes = ((sdr1 & 0x1ffu) + 1u) << 16;
	const uint32_t kdp = ns_nk_live_kdp_base(sdr1);
	const uint64_t ram_top = (uint64_t)RAMBase + RAMSize;
	if (kdp < RAMBase || (uint64_t)kdp + 0x6b4u > ram_top)
		return false;
	const uint32_t entries = vm_phys_read_memory_4(kdp + 0x6a8u);
	const uint32_t flat = vm_phys_read_memory_4(kdp + 0x6b0u);
	if (!flat || (flat & 3u) || flat < RAMBase ||
	    (uint64_t)flat + (uint64_t)entries * 4u > ram_top)
		return false;
	out->flat_pa = flat;
	out->entries = entries;
	out->htaborg = htaborg;
	out->htab_bytes = htab_bytes;
	return true;
}
/* #2847 B-prime E1d: a read-only logical->physical answer for HOST threads (the disk-repair
 * auto-confirm detector polls the Window Manager's lists from the tick thread at ~4 Hz).
 * WHY (technical).  Under XLATE blue's heap is not at its flat address (E0: pieces with
 * delta +0x4000..+0x360000), so the detector's flat ReadMacInt walk of WindowList read the
 * wrong frames (E1c outside_scope_flat named disk_repair_find_confirmable_dialog_impl) and
 * never recognised the completed Disk First Aid alert; every T run then sat on [Done] until
 * the alert's own timeout.  The CPU-side TLB is not thread-safe, so this answers from the
 * NanoKernel's FlatPageList (the same table its DSI handler installs from, read-only, as
 * ns_xlate_page_list_cb does for HLE resolves).
 * WHY (plain).  Let the repair helper find the dialog in the Mac's real memory layout.
 * Returns 0 = XLATE not armed or a low-memory page (< 0x3000, which the host low view
 * already serves through the S1a alias): use the address as is; 1 = *pa is the physical
 * address; -1 = armed but not resident / not decodable (treat as unreadable).
 * Limits: VM-off FlatPageList mapping only -- BAT-mapped or HTAB-only logical ranges are not
 * resolved (answer -1), and the read races the guest exactly as the flat read did. */
/* Host-side Mac OS resolution under a FOREIGN SDR1 (nk_kdp_identity.h).
 * WHY (technical).  Host readers (ReadMacInt32 callers, the [APP]/Ticks pollers,
 * RPC, disk-repair) name Mac OS LOGICAL addresses whatever context the CPU is in.
 * When supervisor code such as Virtual PC 6.1 has its own SDR1 and segment
 * registers loaded, the live map is the foreign one: the FlatPageList consult is
 * refused and the architectural walk would use the foreign SRs/HTAB, so the first
 * host poll during the excursion fail-stopped (host-access-to-alias-tail, vpc12
 * stop #2 at 000688d0 -- SUSPECTED as a live need: it came during the fatal dumps
 * after stop #1).  So, for genuinely HOST-SIDE callers, decode Mac OS's FlatPageList
 * against the identity's KERNEL SDR1.  Host-side means: (a) a thread that is not
 * inside powerpc_cpu::execute (ns_cpu_execution_tls_active() false: the tick/60 Hz,
 * RPC, disk-repair and redraw threads), or (b) an explicitly identified host reader
 * on any thread: the direct callers of ns_xlate_host_thread_pa (RPC, ui_introspect,
 * disk-repair).  The generic vm.hpp alias-tail path (ns_xlate_host_tail) running ON
 * the CPU thread with no DR=1 scope -- DR=0 handlers, nested-execute suspension,
 * exception/delivery code -- acts for the current (foreign) context, whose
 * addresses are physical or foreign-logical, so it keeps the live behaviour
 * (refusal / live walk / fail-stop) and prints [NK-KDP] HOST-LIVE-KEPT.  The page list needs no segment registers;
 * the kernel's SRs are not saved anywhere SheepStation can read, so the SR-based
 * architectural walk is skipped under a foreign SDR1 (BAT- or HTAB-only Mac ranges
 * then stay unresolved, -1, as a non-resident page always did).
 * Scope: only Mac OS logical addresses that reach this resolver -- the S1a alias
 * tail [0x3000, 0x00c00000) through vm.hpp, and the direct callers above.  Host
 * reads at or above 0x00c00000 still go through pml_live_consult_ea, i.e. the live
 * (foreign) map.  Inside a DR=1 handler on the CPU thread the access belongs to the
 * trapping context and keeps the live behaviour. Pin the published pair even when the
 * first sample looks like the kernel. A context switch before fallback must
 * never redirect a Mac read to a foreign architectural walk. */
extern "C" bool ns_cpu_execution_tls_active(void);   /* ppc-cpu.cpp */
/* Harness only (NS_TEST_FOREIGN_LOWFETCH=cpu-scope0): make the calling thread
 * classify as the CPU thread outside any DR=1 scope. */
extern "C" { thread_local int ns_xlate_test_cpu_thread_override = 0; }
enum NsXlHostClass { NS_XL_HOST_KERNEL_CONTEXT = 0, NS_XL_HOST_THREAD, NS_XL_HOST_CPU_READER,
                     NS_XL_HOST_CPU_DR1, NS_XL_HOST_CPU_SCOPE0 };
static const char *const k_xl_host_class_name[] = {
	"kernel-context", "host-thread", "cpu-identified-reader", "cpu-dr1-handler", "cpu-scope0" };
static uint64_t s_xl_host_kernel_resolves[5], s_xl_host_live_kept[5];
static NsXlHostClass ns_xlate_host_classify(bool identified_reader, NsNkKernelMap id)
{
	const uint32_t live = pml_live_get_sdr1();
	if (!live || !id.kdp || ns_nk_kdp_derive(live) == id.kdp)
		return NS_XL_HOST_KERNEL_CONTEXT;
	const bool cpu = ns_xlate_test_cpu_thread_override != 0 || ns_cpu_execution_tls_active() ||
	                 (ns_xlate_hle_scope != 0 && pthread_equal(pthread_self(), s_xl_hle_thread));
	if (!cpu)
		return NS_XL_HOST_THREAD;
	if (ns_xlate_hle_scope != 0 && pthread_equal(pthread_self(), s_xl_hle_thread))
		return NS_XL_HOST_CPU_DR1;
	return identified_reader ? NS_XL_HOST_CPU_READER : NS_XL_HOST_CPU_SCOPE0;
}
static void ns_xlate_host_kernel_note(NsXlHostClass c, uint32_t ea, uint32_t pa, int r,
                                      uint32_t kernel_sdr1)
{
	const uint64_t n = __atomic_add_fetch(&s_xl_host_kernel_resolves[c], 1, __ATOMIC_RELAXED);
	if (ns_nk_identity_receipt_due(n))
		fprintf(stderr, "[NK-KDP] HOST-KERNEL-RESOLVE thread=%s #%llu ea=%08x resolve=%d pa=%08x "
		        "kernel_sdr1=%08x live_sdr1=%08x -- host read resolved in the kernel's "
		        "context under a foreign SDR1\n", k_xl_host_class_name[c],
		        (unsigned long long)n, ea, r, pa, kernel_sdr1, pml_live_get_sdr1());
}
static void ns_xlate_host_live_note(NsXlHostClass c, uint32_t ea)
{
	const uint64_t n = __atomic_add_fetch(&s_xl_host_live_kept[c], 1, __ATOMIC_RELAXED);
	if (ns_nk_identity_receipt_due(n))
		fprintf(stderr, "[NK-KDP] HOST-LIVE-KEPT thread=%s #%llu ea=%08x live_sdr1=%08x -- "
		        "CPU-thread access under a foreign SDR1 keeps the live map\n",
		        k_xl_host_class_name[c], (unsigned long long)n, ea, pml_live_get_sdr1());
}
static int ns_xlate_resolve_mac_logical(uint32_t ea, uint32_t *pa, bool identified_reader)
{
	if (!ns_xlate_armed || ea < 0x3000u)
		return 0;
	uint32_t frame = 0;
	bool writable = false;
	const NsNkKernelMap id = ns_nk_read_kernel(ns_nk_kdp_identity_state());
	const NsXlHostClass c = ns_xlate_host_classify(identified_reader, id);
	const bool foreign_reader = c == NS_XL_HOST_THREAD || c == NS_XL_HOST_CPU_READER;
	/* A snapshot taken inside a foreign context may identify the kernel
	 * without its HTAB. Never borrow the guest supervisor's map for Mac reads. */
	if (id.kdp && !id.kernel_sdr1 && (foreign_reader || c == NS_XL_HOST_KERNEL_CONTEXT))
		return -1;
	const bool pinned = id.kernel_sdr1 && id.kdp &&
	                    (foreign_reader || c == NS_XL_HOST_KERNEL_CONTEXT);
	if (c == NS_XL_HOST_CPU_SCOPE0)
		ns_xlate_host_live_note(c, ea);
	auto lookup = [&](uint32_t addr, uint32_t *out, bool *w) {
		return pinned ? ns_xlate_page_list_decode(id.kernel_sdr1, id.kdp, addr, out, w)
		              : ns_xlate_page_list_cb(NULL, addr, out, w);
	};
	if (lookup(ea, &frame, &writable) == GUEST_TLB_PAGE_LIST_RESIDENT) {
		*pa = (frame & 0xfffff000u) | (ea & 0xfffu);
		const bool valid = *pa >= RAMBase && (uint64_t)*pa < (uint64_t)RAMBase + RAMSize;
		if (pinned && foreign_reader)
			ns_xlate_host_kernel_note(c, ea, valid ? *pa : 0u, valid ? 1 : -1, id.kernel_sdr1);
		return valid ? 1 : -1;
	}
	if (pinned && foreign_reader) {
		ns_xlate_host_kernel_note(c, ea, 0, -1, id.kernel_sdr1);
		return -1;
	}
	/* During VMInit's FlatPageList handoff (or for BAT/HTAB-only mappings), the live
	 * architectural DR=1 BAT/SR/HTAB walk still holds the guest's active translation. */
	paged_mmu_arch_state_t st;
	if (PagedMmuEnabled() && pml_live_try_arch_state(&st) && st.sdr1 != 0 &&
	    (!pinned || id.accepts(st.sdr1))) {
		uint32_t arch_pa = 0;
		if (paged_mmu_translate(st.sr, st.bat, st.sdr1, ea, 1u, &arch_pa) &&
		    arch_pa >= RAMBase && (uint64_t)arch_pa < (uint64_t)RAMBase + RAMSize) {
			*pa = arch_pa;
			return 1;
		}
	}
	/* Self-authenticating VMInit table-handoff window: right after VMInit writes its
	 * freshly-zeroed FlatPageList pointer to KDP+0x6b0 and flushes the HTAB, even page 0
	 * (wired low memory) briefly reads NONRESIDENT until VMInit's fill loop populates the
	 * new table.  Before VMInit finishes that fill, no page in [0, SHIFT_END) has moved
	 * from its boot-time +0x4000 bank mapping.  Once page 0 is resident again, this branch
	 * never fires and any genuinely paged-out page still fails closed (-1). */
	if (ns_s1_low_armed != 0 && ea < s1::SHIFT_END) {
		uint32_t p0_frame = 0;
		bool p0_w = false;
		if (lookup(0u, &p0_frame, &p0_w) == GUEST_TLB_PAGE_LIST_NONRESIDENT) {
			static unsigned s_handoff_logged = 0;
			if (s_handoff_logged < 8u) {
				++s_handoff_logged;
				fprintf(stderr, "[XLATE] HOST-TAIL-VMINIT-HANDOFF #%u ea=%08x -> pa=%08x "
				        "(FlatPageList[0] transiently NONRESIDENT during VMInit swap)\n",
				        s_handoff_logged, ea, ea + s1::SHIFT);
			}
			*pa = ea + s1::SHIFT;
			return 1;
		}
	}
	return -1;
}
/* The direct host readers (RPC, ui_introspect, disk-repair) are identified host-side
 * callers; the vm.hpp tail path classifies by thread (ns_xlate_host_tail). */
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa)
{
	return ns_xlate_resolve_mac_logical(ea, pa, true);
}
/* vm.hpp vm_do_get_real_address_intent, while ns_xlate_hle_scope is set.
 *
 * #1621 S3 review gaps closed here (B-prime, #2847; the 2026-10-04 source review on #1621):
 *  gap 1, write intent.  The resolver now gets the caller's direction (vm.hpp NS_XL_HLE_*):
 *    a WriteMacInt/vm_memcpy-to-guest resolves as a write, which sets PTE C through the same
 *    CAS the CPU lanes use and refuses a write-protected page.  WHY (technical): PR1 passed
 *    `false` for every caller, so an HLE store never set C and could write a read-only page
 *    the CPU lanes would have faulted.  Plain terms: a disk read into Mac memory now marks
 *    that page dirty, as the Mac's own store would.  A bare pointer (Mac2HostAddr, width 0)
 *    has no direction: it is resolved as a write first (over-marking dirty is safe for a
 *    pager; under-marking loses data), and as a read only if the write was refused for
 *    protection (counted hle_w0_readonly).
 *  gap 2, no flat fallback.  A refused page (non-resident, protection, unhosted frame,
 *    page-list failure) fail-stops with an [XLATE] HLE-REFUSED receipt.  WHY: PR1 returned
 *    NULL, and vm.hpp then served the same logical address flat -- the exact split this
 *    experiment exists to remove.  An HLE handler cannot take the DSI the guest would, so
 *    stopping is the only honest outcome.  NULL still means "not a guest RAM page" (an
 *    aperture, MMIO, or a non-CPU thread), which keeps its existing route as before.
 *  gap 3, span.  Sized spans that cross a page are split per page in vm.hpp before they get
 *    here (VM_XL_STRADDLE); a sized span that still arrives here crossing a page (a
 *    vm_guest_buffer pointer, see vm_guest_buffer.cpp) must be physically contiguous, else
 *    fail-stop as before.  A bare pointer is translated on its FIRST page only; its later
 *    pages are checked once and, when the next page is mapped elsewhere, named in a bounded
 *    [XLATE] HLE-W0-DISCONTIGUOUS receipt with the caller's return address.  That is a
 *    witness, not a fix: the caller's extent is unknown here.
 * Deliberate limits (do not widen silently): CPU thread only; host threads keep their old
 * route (counted hle_other_thread); retained pointers (SCSI/Ethernet buffers kept past the
 * handler) are not tracked; Host2MacAddr of a served pointer yields a PHYSICAL address
 * (ns_xlate_host2mac_note counts and names the first few). */
static uint64_t s_xl_hle_w0_readonly, s_xl_hle_w0_discontig, s_xl_hle_split_ops,
                s_xl_host2mac_in_scope;
static inline bool ns_xl_resolve_served(guest_tlb_resolve_status_t s)
{
	return s == GUEST_TLB_RESOLVE_TLB || s == GUEST_TLB_RESOLVE_MAP ||
	       s == GUEST_TLB_RESOLVE_PAGE_LIST || s == GUEST_TLB_RESOLVE_REAL;
}
static guest_tlb_resolve_status_t ns_xl_hle_resolve_intent(uint32_t addr, uint32_t intent,
                                                           uint8_t **host, uint32_t *pa)
{
	/* #2871 Stage 4 (S5 closure): resolve PAGE_LIST writes through the atomic
	 * FlatPageList dirty-marking path so VM Storage page-out never discards an
	 * HLE-written page whose HTAB PTE has not yet been installed. */
	guest_tlb_resolve_status_t s = guest_xlate_hle_resolve_flat(
		addr, intent != NS_XL_HLE_READ, ns_xlate_flat_page_list_info_cb, NULL, host, pa);
	if (intent == NS_XL_HLE_UNKNOWN && s == GUEST_TLB_RESOLVE_REFUSED_PROTECTION) {
		++s_xl_hle_w0_readonly;
		s = guest_xlate_hle_resolve_flat(addr, false, ns_xlate_flat_page_list_info_cb,
		                                 NULL, host, pa);
	}
	return s;
}
extern "C" uint8 *ns_xlate_hle_host(uint32_t addr, uint32_t width, uint32_t intent)
{
	if (!pthread_equal(pthread_self(), s_xl_hle_thread)) {
		++s_xl.hle_other_thread;
		return NULL;
	}
	/* Device and frame-buffer addresses keep their route: they are not guest RAM pages,
	 * and the accessors' own MMIO dispatch decides them (as on the CPU lane). */
	const uint32_t span = width ? width : 1u;
	if (MMIOApertureSpanInRange(addr, span) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(addr, span))) {
		++s_xl.hle_aperture;
		return NULL;
	}
	uint8_t *host = 0;
	uint32_t pa = 0;
	const guest_tlb_resolve_status_t s = ns_xl_hle_resolve_intent(addr, intent, &host, &pa);
	if (s == GUEST_TLB_RESOLVE_APERTURE) {
		++s_xl.hle_aperture;
		return NULL;
	}
	if (!ns_xl_resolve_served(s)) {
		++s_xl.hle_refused_flat;
		fprintf(stderr, "[XLATE] HLE-REFUSED addr=%08x width=%u intent=%u status=%d caller=%p -- "
		        "no flat fallback (review gap 2)\n", addr, width, intent, (int)s,
		        __builtin_return_address(0));
		ns_xlate_fail_stop("hle-refused-no-flat-fallback");
	}
	ns_xlate_low_note(addr, pa, "hle");
	if (width == 0) {
		++s_xl.hle_w0;
		/* Bounded witness for a bare pointer whose next page is mapped elsewhere. */
		const uint32_t next = (addr & 0xfffff000u) + 0x1000u;
		if (next != 0 && s_xl_hle_w0_discontig < 16) {
			uint8_t *h2 = 0;
			uint32_t pa2 = 0;
			const guest_tlb_resolve_status_t s2 = guest_xlate_hle_resolve(
				next, false, ns_xlate_page_list_cb, &h2, &pa2);
			if (ns_xl_resolve_served(s2) && pa2 != (pa & 0xfffff000u) + 0x1000u) {
				++s_xl_hle_w0_discontig;
				fprintf(stderr, "[XLATE] HLE-W0-DISCONTIGUOUS #%llu addr=%08x pa=%08x next_pa=%08x "
				        "caller=%p -- a bare pointer walked past its page would reach the wrong "
				        "frame\n", (unsigned long long)s_xl_hle_w0_discontig, addr, pa, pa2,
				        __builtin_return_address(0));
			}
		}
	}
	const uint64_t end = (uint64_t)addr + (width ? width : 1u);
	if ((uint64_t)(addr & 0xfffu) + (width ? width : 1u) > 0x1000u) {
		++s_xl.hle_multi_page;
		for (uint64_t page = (uint64_t)(addr & 0xfffff000u) + 0x1000u; page < end; page += 0x1000u) {
			uint8_t *h2 = 0;
			uint32_t pa2 = 0;
			const guest_tlb_resolve_status_t s2 =
				ns_xl_hle_resolve_intent((uint32_t)page, intent, &h2, &pa2);
			const uint32_t want = (pa & 0xfffff000u) + (uint32_t)(page - (addr & 0xfffff000u));
			if (!ns_xl_resolve_served(s2) || pa2 != want) {
				fprintf(stderr, "[XLATE] HLE span addr=%08x width=%u page=%08x status=%d pa=%08x "
				        "expected=%08x caller=%p\n", addr, width, (uint32_t)page, (int)s2, pa2, want,
				        __builtin_return_address(0));
				ns_xlate_fail_stop("hle-span-discontiguous");
			}
			ns_xlate_low_note((uint32_t)page, pa2, "hle");
		}
	}
	++s_xl.hle_served;
	if (__builtin_expect(ns_fl_hle_res_armed != 0, 0))
		ns_fl_hle_res_note(addr, width, 0, 1);
	return host;
}

/* Review gap 3: the page-split mover behind vm.hpp's VM_XL_STRADDLE.  Each chunk stays inside
 * one guest page and resolves through vm_do_get_real_address_intent, so it gets exactly the
 * route a single-page access would (translated frame, aperture, or MMIO-free host route).
 * op: 0 = guest -> buf, 1 = buf -> guest, 2 = memset(guest, *buf). */
extern "C" void ns_xlate_hle_bytes(uint32_t guest, uint8 *buf, size_t n, int op)
{
	ns_edp_stage6_guard_span(guest, n);
	++s_xl_hle_split_ops;
	size_t done = 0;
	while (done < n) {
		const uint32_t a = guest + (uint32_t)done;
		size_t chunk = 0x1000u - (a & 0xfffu);
		if (chunk > n - done)
			chunk = n - done;
		uint8 *m = vm_do_get_real_address_intent(a, (uint32)chunk,
		                                         op == 0 ? NS_XL_HLE_READ : NS_XL_HLE_WRITE);
		if (op == 0)
			memcpy(buf + done, m, chunk);
		else if (op == 1)
			memcpy(m, buf + done, chunk);
		else
			memset(m, buf[0], chunk);
		done += chunk;
	}
}
extern "C" void ns_xlate_hle_copy(uint32_t dest, uint32_t src, size_t n)
{
	ns_edp_stage6_guard_span(src, n);
	ns_edp_stage6_guard_span(dest, n);
	uint8 tmp[0x1000];
	size_t done = 0;
	while (done < n) {
		size_t chunk = n - done < sizeof tmp ? n - done : sizeof tmp;
		ns_xlate_hle_bytes(src + (uint32_t)done, tmp, chunk, 0);
		ns_xlate_hle_bytes(dest + (uint32_t)done, tmp, chunk, 1);
		done += chunk;
	}
}
/* DiskPrime's staging predicate (shared/disk.cpp DiskSetSpanStagingHook, review gap 3): true
 * inside a DR=1 handler when [addr, addr+len) crosses a page whose frame is not adjacent to the
 * previous page's.  A page this cannot resolve also answers true, so the per-page mover (which
 * fail-stops on a refusal) decides it instead of one flat pointer. */
extern "C" bool ns_xlate_hle_span_discontiguous(uint32_t addr, uint32_t len)
{
	return ns_xlate_prime_needs_staging(addr, len);
}
static bool ns_xlate_prime_needs_staging(uint32_t addr, uint32_t len)
{
	if (!ns_xlate_hle_scope || !len || (uint64_t)(addr & 0xfffu) + len <= 0x1000u)
		return false;
	uint8_t *h = 0;
	uint32_t pa0 = 0;
	const guest_tlb_resolve_status_t s0 =
		guest_xlate_hle_resolve(addr, false, ns_xlate_page_list_cb, &h, &pa0);
	if (s0 == GUEST_TLB_RESOLVE_APERTURE)
		return false;   /* an aperture (ROM area, ...) is flat by definition: never staged */
	if (!ns_xl_resolve_served(s0))
		return true;
	const uint64_t end = (uint64_t)addr + len;
	for (uint64_t page = (uint64_t)(addr & 0xfffff000u) + 0x1000u; page < end; page += 0x1000u) {
		uint32_t pa = 0;
		if (!ns_xl_resolve_served(guest_xlate_hle_resolve((uint32_t)page, false,
		                                                  ns_xlate_page_list_cb, &h, &pa)) ||
		    pa != (pa0 & 0xfffff000u) + (uint32_t)(page - (addr & 0xfffff000u)))
			return true;
	}
	return false;
}
/* Non-aborting span precheck for vm_guest_buffer_host_ex() when a declared host region
 * (RAM) sits inside a guest-VM logical space: discontiguous or unresolved pages become a
 * clean VMGB refusal so ns_hle_guest_fields_ok() can retry page-by-page and span callers
 * can refuse/stage instead of hitting ns_xlate_hle_host()'s fail-stop. */
static int ns_xlate_vmgb_precheck_access(uint32_t addr, uint32_t len, int access, int *out_reason, uint32_t *out_pa)
{
	if (!ns_xlate_hle_scope)
		return 1;
	if (!pthread_equal(pthread_self(), s_xl_hle_thread))
		return 1;
	if (ns_edp_redirect_offset(addr, len) >= 0)
		return 1;
	const uint32_t span = len ? len : 1u;
	if (MMIOApertureSpanInRange(addr, span) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(addr, span)))
		return 1;
	const bool want_write = (access == VMGB_ACCESS_WRITE || access == VMGB_ACCESS_READWRITE);
	uint8_t *h = 0;
	uint32_t pa0 = 0;
	const guest_tlb_resolve_status_t s0 = want_write
		? guest_xlate_hle_resolve_flat(addr, true, ns_xlate_flat_page_list_info_cb, NULL, &h, &pa0)
		: guest_xlate_hle_resolve(addr, false, ns_xlate_page_list_cb, &h, &pa0);
	if (s0 == GUEST_TLB_RESOLVE_APERTURE)
		return 1;
	if (!ns_xl_resolve_served(s0)) {
		if (out_reason)
			*out_reason = VMGB_REFUSED_NO_TRANSLATION;
		if (out_pa)
			*out_pa = 0;
		return 0;
	}
	if ((uint64_t)(addr & 0xfffu) + (uint64_t)len > 0x1000u) {
		const uint64_t end = (uint64_t)addr + (uint64_t)len;
		for (uint64_t page = (uint64_t)(addr & 0xfffff000u) + 0x1000u; page < end; page += 0x1000u) {
			uint8_t *h2 = 0;
			uint32_t pa2 = 0;
			const guest_tlb_resolve_status_t s2 = want_write
				? guest_xlate_hle_resolve_flat((uint32_t)page, true, ns_xlate_flat_page_list_info_cb, NULL, &h2, &pa2)
				: guest_xlate_hle_resolve((uint32_t)page, false, ns_xlate_page_list_cb, &h2, &pa2);
			const uint32_t want = (pa0 & 0xfffff000u) + (uint32_t)(page - (addr & 0xfffff000u));
			if (!ns_xl_resolve_served(s2) || pa2 != want) {
				if (out_reason)
					*out_reason = VMGB_REFUSED_DISCONTIGUOUS;
				if (out_pa)
					*out_pa = pa0;
				return 0;
			}
		}
	}
	if (out_pa)
		*out_pa = pa0;
	return 2;
}
static int ns_xlate_vmgb_precheck(uint32_t addr, uint32_t len, int *out_reason, uint32_t *out_pa)
{
	return ns_xlate_vmgb_precheck_access(addr, len, VMGB_ACCESS_READ, out_reason, out_pa);
}
extern "C" void ns_xlate_host2mac_note(uint32_t result)
{
	if (s_xl_host2mac_in_scope++ < 8)
		fprintf(stderr, "[XLATE] HOST2MAC-IN-HLE #%llu result=%08x caller=%p -- a served "
		        "pointer's inverse is PHYSICAL under XLATE (review gap 3 contract)\n",
		        (unsigned long long)s_xl_host2mac_in_scope, result, __builtin_return_address(0));
}

/* ppc_data_shadow_address: the frame for an access ppc_data_needs_canonical_dr1 granted.
 * NULL = an aperture (the caller keeps its routes).  Anything else without an entry is a
 * broken grant and fail-stops -- the one thing this must never do is fall back to flat. */
static uint8 *ns_xlate_served(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 width)
{
	uint8_t *host = guest_xlate_served_host(ea, width, msr);
	if (__builtin_expect(host != 0, 1))
		return host;
	if (guest_xlate_is_aperture(ea) || guest_xlate_is_fallback_admitted(ea) ||
	    MMIOApertureSpanInRange(ea, width) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(ea, width))) {
		/* forge-kdp-edp is registered eagerly at [0x68ff0000, +64 KiB). */
		if (__builtin_expect((ea - 0x68ff0000u) < 0x00010000u, 0)) {
			const uint32_t cur_sdr1 = pml_live_get_sdr1();
			if (!ns_nk_identity_kernel_context(cur_sdr1))
				ns_xlate_foreign_flat_note("forge-kdp-edp", ea, cur_sdr1);
		}
		return NULL;
	}
	fprintf(stderr, "[XLATE] served-without-grant pc=%08x msr=%08x ea=%08x width=%u\n",
	        instruction_pc, msr, ea, width);
	ns_xlate_fail_stop("served-without-grant");
	return NULL;
}

/* ---- tlbie / tlbia / tlbsync and the SR/SDR1/BAT flush hooks ------------------------ */
/* #1621 S3: the decode cache keeps blocks keyed by the translation they were decoded under
 * (ppc-cpu.cpp ns_xlate_dcache_gate).  A mapping change asks it to drop every block at its
 * next depth-1 dispatch boundary rather than here, because these hooks run mid-block (and
 * host-bat outside any CPU member).  bit0 = flush_all cause (BAT/SR/SDR1/tlbia/host BAT),
 * bit1 = tlbie.  The per-lookup pa check is what makes reuse exact; this bounds residency.
 * Plain terms: when the guest changes its memory map, throw away cached code soon. */
extern "C" { uint32_t ns_xlate_dcache_flush_pending = 0; }
extern "C" void ns_xlate_reset_boot(void)
{
	if (!ns_xlate_armed)
		return;
	/* The old CPU has unwound and its SDR1 no longer authorizes translation.
	 * Re-enter the pre-SDR1 firmware route until the next NK installs its own
	 * table. Host apertures still name the same backing and must stay registered. */
	__atomic_store_n(&ns_xlate_armed, 0u, __ATOMIC_RELEASE);
	guest_xlate_reset_boot();
	newsheep::nkdr::internal::guest_isi_live_xlate_reset_boot();
	DiskSetSpanStagingHook(nullptr);
	vmgb_hle_span_precheck = NULL;
	vmgb_hle_span_precheck_access = NULL;
	ns_xlate_jit_tlb_clear();
	ns_xlate_dcache_flush_pending = 0;
	s_xl_jit_flush_pending = 0;
	/* The caller flushes generated code and the new CPU owns a fresh decode cache. */
}

extern "C" void ns_xlate_flush(const char *why)
{
	if (ns_xlate_armed) {
		guest_xlate_flush_all(why);
		ns_xlate_jit_tlb_clear();   /* B-prime JIT lane: its mirror follows every flush */
		/* Kept (PR1 rule 5): the depth-1 gate re-checks (mode, pa) on reuse, but nested
		 * execute() sites are not gated, so the whole-cache drop is what keeps them exact.
		 * E1 dev run 5 removed it and stalled; restored. */
		ns_xlate_dcache_flush_pending |= 1u;
		/* A BAT or SDR1 change can move the arena alias the JIT fetch gate admitted (SR
		 * changes cannot: admitted IR=1 code is BAT/aperture only).  Re-check the alias at
		 * the next IR=1 dispatch and drop compiled code only if it moved: dev run 1 measured
		 * ~1,500 BAT value changes in two seconds at ATI driver load, and a whole-JIT flush on
		 * each one is a flush storm, not a correctness requirement. */
		if (strcmp(why, "mtsr") != 0 && s_xl_jit_flush_pending == 0)
			ns_xlate_request_jit_flush(2u);
	}
}

static uint64_t s_xl_jit_page_invals, s_xl_jit_seg_clears, s_xl_jit_bat_clears,
                s_xl_bat_noop_invalid, s_xl_bat_dbat_flushes, s_xl_bat_ibat_flushes;

static inline bool ns_xlate_bat_overlaps_arena(uint32_t batu)
{
	if ((batu & 3u) == 0)
		return false;
	const uint32_t bl = (batu >> 2) & 0x7ffu;
	const uint32_t hmask = (bl << 17) | 0x1ffffu;
	const uint32_t bepi = batu & 0xfffe0000u;
	/* Arena is [0x68000000, 0x68100000) (bits 31..20 == 0x680).  Two bit-masked subspaces
	 * intersect iff their fixed values agree on every bit fixed by both masks. */
	const uint32_t both = ~hmask & 0xfff00000u;
	return (bepi & both) == (0x68000000u & both);
}

extern "C" void ns_xlate_flush_segment(uint32_t sr_idx)
{
	if (ns_xlate_armed) {
		guest_xlate_flush_segment(sr_idx);
		++s_xl_jit_seg_clears;
		ns_xlate_jit_tlb_clear_segment(sr_idx);
		ns_xlate_dcache_flush_pending |= 1u;
		/* SR changes cannot move the BAT/aperture arena alias, matching ns_xlate_flush("mtsr"). */
	}
}

extern "C" void ns_xlate_flush_bat(bool is_dbat, uint32_t old_batu, uint32_t new_batu)
{
	if (!ns_xlate_armed || ((old_batu | new_batu) & 3u) == 0)
		return;
	guest_xlate_flush_bat(is_dbat, old_batu, new_batu);
	if (is_dbat) {
		/* DBAT writes affect data translations only (paged_mmu_walk_data); they cannot
		 * alter instruction fetch, the decode cache, or the IR=1 arena alias. */
		++s_xl_bat_dbat_flushes;
		++s_xl_jit_bat_clears;
		ns_xlate_jit_tlb_clear_bat_range(old_batu, new_batu);
		return;
	}
	/* IBAT writes affect instruction fetch only (paged_mmu_walk_instruction); they cannot
	 * alter data translations or the JIT data-TLB mirror. */
	++s_xl_bat_ibat_flushes;
	ns_xlate_dcache_flush_pending |= 1u;
	if ((ns_xlate_bat_overlaps_arena(old_batu) || ns_xlate_bat_overlaps_arena(new_batu)) &&
	    s_xl_jit_flush_pending == 0)
		ns_xlate_request_jit_flush(2u);
}

/* ---- B-prime (#2847 E1): the legacy JIT's translation lane ---------------------------
 * WHY (technical).  Design §3.1: XLATE may arm only if every lane that can run translates,
 * and PR1 therefore refused the legacy JIT.  E1 has to run the product's JIT-on lane, so the
 * JIT now translates too, with the same TLB authority as the interpreter:
 *  - data (ppc-jit.cpp emit_shadow_base): an inline lookup in ns_xlate_jit_tlb, a direct-
 *    mapped mirror of entries the adapter granted (guest_xlate_data OK), holding the host
 *    base that makes [base + EA] the guest-physical frame.  A miss calls ns_xlate_jit_miss.
 *    A grant fills the entry and the access continues natively; an aperture/MMIO answer
 *    keeps today's route for that access; anything else (a fault the guest must take, a
 *    page straddle, an unserved frame) leaves the block through the inline interpreter
 *    bridge for this instruction, which re-runs it through the interpreter's XLATE seam
 *    (and so delivers the precise DSI).  The compile loop writes the register cache back
 *    before every data instruction, so that exit sees the pre-instruction state.
 *  - fetch (ns_xlate_jit_fetch_class, both JIT dispatch sites in ppc-cpu.cpp): above
 *    0x50000000 the JIT keeps compiling flat bytes keyed by PC where flat IS the translated
 *    frame: an aperture (served flat by definition) or the arena BAT alias
 *    [0x68000000,0x68100000) -> 0x00f00000 (addresses.tsv); other IR=1 code there runs on the
 *    decode cache.  At RAM PCs every block is keyed by (frame page, mode) through a side table
 *    the dispatcher checks before each lookup (ppc-jit.cpp ppc_jit_aarch64_xlate_prepare), is
 *    compiled from that frame and ends at its page.  Chains: same-page same-key (E1c/P1), and
 *    since #2871 perf3 cross-page behind an inline guard that re-asks the fetch-class memo
 *    (ppc-jit.cpp emit_xl_cross_chain_guard), so every entry still passes an equivalent check.
 * WHY (plain).  The JIT must ask the Mac's page map too, or JIT code and interpreted code
 * would put one Mac page in two places.
 * Deliberate limits: no inline TLB for the ijit (it deopts every DR=1 scalar to the
 * interpreter, ppc-jit.cpp ppc_jit_canonical_scalar_realm); blocks translated before arming
 * are flushed at the first dispatch after it, but the block running at the moment of arming
 * finishes flat (bounded by one block). */
extern "C" {
/* #3174 WP6 + #36 Item 10.2b: 4 KiB-aligned asymmetric JIT data-TLB mirror (2048 ld / 512 st =
 * 40 KiB total; st starts at +0x8000, also 4 KiB-aligned for ADRP and ADD X14, X13, #0x8000). */
__attribute__((aligned(4096))) ns_xlate_jit_tlb_tables_t ns_xlate_jit_tlb;
uint16_t ns_xlate_jit_tlb_seg_mask = 0;
ns_xlate_jit_tlb_meta_t ns_xlate_jit_tlb_meta = {};
}
static_assert(sizeof(ns_xlate_jit_tlb_entry_t) == 16 && offsetof(ns_xlate_jit_tlb_entry_t, tag) == 0 &&
              offsetof(ns_xlate_jit_tlb_entry_t, ftag) == 4 && offsetof(ns_xlate_jit_tlb_entry_t, base) == 8,
              "generated code (ppc-jit.cpp emit_xlate_overlay, emit_xlate_fast_hit) reads these offsets");
static_assert(NS_XLATE_JIT_TLB_LD_ENTRIES >= 256u &&
              (NS_XLATE_JIT_TLB_LD_ENTRIES & (NS_XLATE_JIT_TLB_LD_ENTRIES - 1u)) == 0 &&
              NS_XLATE_JIT_TLB_LD_ENTRIES <= 65536u && NS_XLATE_JIT_TLB_LD_ENTRIES <= GUEST_TLB_ENTRIES,
              "tlbie single-slot LD mirror invalidation requires power-of-two table in [256, GUEST_TLB_ENTRIES]");
static_assert(NS_XLATE_JIT_TLB_ST_ENTRIES >= 256u &&
              (NS_XLATE_JIT_TLB_ST_ENTRIES & (NS_XLATE_JIT_TLB_ST_ENTRIES - 1u)) == 0 &&
              NS_XLATE_JIT_TLB_ST_ENTRIES <= 65536u && NS_XLATE_JIT_TLB_ST_ENTRIES <= GUEST_TLB_ENTRIES,
              "tlbie single-slot ST mirror invalidation requires power-of-two table in [256, GUEST_TLB_ENTRIES]");
static_assert(sizeof(ns_xlate_jit_tlb.ld) == 0x8000u &&
              offsetof(ns_xlate_jit_tlb_tables_t, st) == 0x8000u &&
              sizeof(ns_xlate_jit_tlb.st) == 0x2000u,
              "asymmetric 2048/512 JIT data-TLB layout (32 KiB ld + 8 KiB st = 40 KiB, st at +0x8000)");
/* s_xl_fetch_*: counted per ns_xlate_jit_fetch_class call, i.e. per C dispatch only (see the memo
 * comment in that function for what bypasses it). */
static uint64_t s_xl_jit_miss, s_xl_jit_fill, s_xl_jit_keep_route, s_xl_jit_slow,
                s_xl_jit_clears, s_xl_fetch_admit_aperture, s_xl_fetch_admit_arena,
                s_xl_fetch_admit_ir0, s_xl_fetch_refuse_mapped, s_xl_fetch_refuse_other,
                s_xl_jit_flushes, s_xl_jit_alias_checks, s_xl_fetch_admit_mapped;
static void ns_xlate_jit_tlb_clear(void)
{
	++s_xl_jit_clears;
	memset(&ns_xlate_jit_tlb, 0, sizeof ns_xlate_jit_tlb);
	ns_xlate_jit_tlb_clear_meta();
}

extern "C" void ns_xlate_edp_route_changed(void)
{
	// An old base-zero entry would keep using the fallback after activation.
	// An old nonzero entry would use the previous generation's frame after reset.
	ns_xlate_jit_tlb_clear();
}
/* B-prime P1: device-page answers cached in the mirror (ns_xlate_jit_miss) depend on the MMIO
 * registry, which no guest flush tracks.  mmio_bus.cpp calls this hook (on whichever thread
 * changed the registry); it only latches a flag, and the CPU thread clears the mirror at its
 * next JIT dispatch (ns_xlate_jit_fetch_class).  The block running at that moment may still
 * hit one stale device-page entry until it ends: a registry change made on another thread has
 * no ordering against guest instructions anyway, so this equals the change landing one block
 * later.  Plain terms: when the emulator adds or removes a device window, forget cached
 * "this page is a device" answers before the next block runs. */
static volatile uint32_t s_xl_mmio_changed = 0;
static uint64_t s_xl_jit_keep_mmio_cached = 0, s_xl_jit_keep_mmio_partial = 0,
                s_xl_jit_keep_aperture = 0, s_xl_jit_mmio_clears = 0;
/* #2967: through the shared request so the wake bit returns stage-1 exits to the dispatcher,
 * which clears the mirror (any thread: the latch store and the spcflags set are atomic). */
static void ns_xlate_mmio_registry_hook(void)
{
	ns_jit_flush_latch_request(&s_xl_mmio_changed, 1u, NS_JIT_LATCH_XL_MMIO);
}
/* NS_TEST_JIT_FLUSH_WAKE fixture: the hook as the MMIO registry calls it. */
extern "C" void ns_xlate_test_mmio_hook(void)
{
	ns_xlate_mmio_registry_hook();
}
static void ns_xlate_jit_tlb_invalidate(uint32_t ea)
{
	/* Architectural tlbie matches EA[4:19] across all segments and PR states.  With
	 * LD=2048 and ST=512 (both powers of two <= 65536), every matching entry lives in
	 * one O(1) slot per table. */
	++s_xl_jit_page_invals;
	ns_xlate_jit_tlb_clear_page(ea);
}
/* #3174 WP6 fixture seams (xlate-fast-hit-fixture.inc, NS_TEST_JIT_XLATE_FAST_HIT=1); production
 * never sets the hook, and the other two are only called by that fixture. */
extern "C" {
guest_xlate_status_t (*ns_xlate_jit_test_data)(uint32_t ea, uint32_t width, bool store,
                                               uint32_t msr, uint8_t **host) = NULL;
/* #36 Item 10.2b: C-linkage pointers published to the -mgeneral-regs-only leaf TU
 * (ns_xlate_jit_leaf.c) so Tier-1 fast-fill reads/updates live emulator state with
 * zero extern calls and zero C++ symbol dependencies. */
uint64_t *const ns_xlate_leaf_jit_miss_ptr = &s_xl_jit_miss;
uint64_t *const ns_xlate_leaf_jit_fill_ptr = &s_xl_jit_fill;
const uint64_t *const ns_xlate_leaf_mmio_fast_clear_lo_ptr = &mmio_fast_clear_lo;
void (**const ns_xlate_leaf_mmio_hook_slot_ptr)(void) = &mmio_registry_change_hook;
void (*const ns_xlate_leaf_expected_mmio_hook)(void) = ns_xlate_mmio_registry_hook;
const void *const *const ns_xlate_leaf_test_data_slot_ptr =
	(const void *const *)(const void *)&ns_xlate_jit_test_data;
const uint32_t ns_xlate_leaf_msr_offset = (uint32_t)offsetof(powerpc_registers, msr);
}
extern "C" void ns_xlate_jit_test_counts(uint64_t out[4])
{
	out[0] = s_xl_jit_miss; out[1] = s_xl_jit_fill; out[2] = s_xl_jit_keep_route; out[3] = s_xl_jit_slow;
}
/* The pending ns_xlate_request_jit_flush() level (0 = none). Fixture read-out, no production caller. */
extern "C" uint32_t ns_xlate_jit_test_flush_pending(void) { return s_xl_jit_flush_pending; }
/* Each guest-visible route that empties the mirror, through the same function the real
 * handler calls.  Every latch is raised by the production code path itself, so through
 * ns_jit_flush_latch_request (the #2967 rule jit-test/run-flush-wake.py pins).  Afterwards the
 * JIT-flush request a BAT/SDR1/host-BAT flush raises is discarded the way its consumer does
 * (stored 0, ns_xlate_jit_fetch_class), because the fixture recompiles every block itself and
 * a level-2 request would otherwise flush mid-case at the next IR=1 dispatch; the wake bit it set
 * lives in the fixture CPU's spcflags word, which the fixture zeroes before each run.  The
 * decode-cache flag is not a JIT latch (no wake bit) and is put back as it was. */
extern "C" bool ns_xlate_jit_test_flush(const char *kind, uint32_t ea, uint32_t msr)
{
	const uint32_t saved_dc = ns_xlate_dcache_flush_pending;
	if (!strcmp(kind, "mtsr"))
		ns_xlate_flush_segment(ea >> 28);             /* execute_mtsr / execute_mtsrin */
	else if (!strcmp(kind, "bat"))
		ns_xlate_flush_bat(true, (ea & 0xfffe0000u) | 0x3u, 0u);   /* execute_mtspr DBAT */
	else if (!strcmp(kind, "mtsdr1") || !strcmp(kind, "host-bat"))
		ns_xlate_flush(kind);                         /* ppc-execute mtsdr1, glue host BAT */
	else if (!strcmp(kind, "tlbie"))
		ns_xlate_jit_tlb_invalidate(ea);              /* execute_tlbie */
	else if (!strcmp(kind, "tlbia"))
		ns_xlate_jit_tlb_clear();                     /* execute_tlbia */
	else if (!strcmp(kind, "edp-route") || !strcmp(kind, "edp-keep"))
		ns_xlate_edp_route_changed();
	else if (!strcmp(kind, "mmio-registry")) {
		ns_xlate_mmio_registry_hook();                /* as mmio_bus.cpp calls it on a registry change */
		uint32_t key = 0;
		const uint8_t *host = 0;
		(void)ns_xlate_jit_fetch_class(0x00002000u, msr & ~0x20u, &key, &host);   /* the consumer */
	} else
		return false;
	s_xl_jit_flush_pending = 0;                       /* discarded, as its consumer clears it */
	ns_xlate_dcache_flush_pending = saved_dc;
	return true;
}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
static NsJitXlateSlowCauses s_jit_xlate_slow_causes;
extern "C" int ns_jit_exit_census_armed(void);
extern uint64_t s_xl_straddle_hits, s_xl_straddle_slow;
#endif

extern "C" void ns_jit_exit_census_note_ea_wrap(void)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (__builtin_expect(ns_jit_exit_census_armed(), 0))
		++s_jit_xlate_slow_causes.ea_wrap;
#endif
}

extern "C" void ns_jit_exit_census_xlate_slow_dump(void)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	static int dumped = 0;
	if (!ns_jit_exit_census_armed() || __atomic_exchange_n(&dumped, 1, __ATOMIC_RELAXED))
		return;
	ns_jit_exit_census_xlate_slow_format(stderr, &s_jit_xlate_slow_causes);
#endif
}

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
static inline void ns_xlate_slow_census_note(uint32_t ea, uint32_t width, bool store,
                                             uint32_t msr, guest_xlate_status_t xs,
                                             bool redirected_aperture)
{
	if (!__builtin_expect(ns_jit_exit_census_armed(), 0))
		return;
	if (redirected_aperture) {
		const bool is_straddle = ((ea & 0xfffu) + (uint64_t)width) > 0x1000u ||
			ns_irp_redirect_crosses_edge(ea, width) ||
			ns_edp_crosses_edge_u8(ea, static_cast<uint8_t>(width));
		if (is_straddle)
			++s_jit_xlate_slow_causes.straddle_redirect;
		else
			++s_jit_xlate_slow_causes.unserved;
		return;
	}
	if (xs == GUEST_XLATE_FAULT) {
		++s_jit_xlate_slow_causes.fault_dsi;
	} else if (xs == GUEST_XLATE_STRADDLE) {
		const guest_xlate_status_t ps = guest_xlate_probe_ram_nopte_mutate(
			ea, width, store, msr, ns_s1_low_armed != 0, ns_xlate_static_low_end,
			nullptr, nullptr);
		if (ps == GUEST_XLATE_OK) {
			if (width <= 8u)
				++s_jit_xlate_slow_causes.straddle_ram_scalar;
			else
				++s_jit_xlate_slow_causes.straddle_ram_wide;
		} else if (ps == GUEST_XLATE_APERTURE) {
			++s_jit_xlate_slow_causes.straddle_redirect;
		} else if (ps == GUEST_XLATE_FAULT) {
			++s_jit_xlate_slow_causes.straddle_fault;
		} else {
			++s_jit_xlate_slow_causes.unserved;
		}
	} else {
		++s_jit_xlate_slow_causes.unserved;
	}
}
#endif

/* Called from the generated miss stub (ppc-jit.cpp ns_xlate_jit_miss_stub) with every
 * caller-saved register preserved.  Returns the base for [base + EA], or 1 = keep the
 * existing route for this access, or 2 = multi-register straddle helper (when flags & 0x200),
 * or 0 = leave through the interpreter for this instruction. */
extern "C" uint64_t ns_xlate_jit_miss(uint32_t ea, uint32_t flags, powerpc_registers *r)
{
	if (__builtin_expect(mmio_registry_change_hook != ns_xlate_mmio_registry_hook, 0))
		mmio_registry_change_hook = ns_xlate_mmio_registry_hook;   /* before any entry exists */
	++s_xl_jit_miss;
	const uint32_t width = flags & 0xffu;
	const bool store = (flags & 0x100u) != 0;
	// The aperture lookup classifies the first byte. Reject a mixed backing
	// before it can cache an answer or hand the operand to flat serving.
	if (ns_edp_stage6_armed &&
	    ns_edp_crosses_edge_u8(ea, static_cast<uint8_t>(width)) &&
	    __builtin_expect(ns_edp_redirect_live_edp != 0, 0))
		ns_edp_stage6_reject_span(ea, width);
	const uint32_t msr = r->msr;
	if (!ns_xlate_armed || (msr & 0x10u) == 0) {
		++s_xl_jit_keep_route;
		return 1;
	}
	if (MMIOApertureSpanInRange(ea, width) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(ea, width))) {
		++s_xl_jit_keep_route;
		/* B-prime P1: cache "keep the existing route" (base 0, as for an aperture below) when
		 * the device claim covers the WHOLE page, so the next access to the page takes the
		 * generated hit path to the legacy route instead of this stub.
		 * WHY (technical): the P1 baseline (p1/A2) made 40.8 M stub calls for 2.4 M fills;
		 * 38.2 M were keep-route answers that were never cached, each paying the stub's
		 * save/restore of x0-x17, NZCV/FPSR/FPCR and q0-q31 plus this call.  Exact: if every
		 * byte of the page is claimed, every access in the page satisfies the test above
		 * (the predicate is by EA alone, so the guest's translation does not enter it), so
		 * caching the answer changes no route.  A partly claimed page is not cached (the
		 * unclaimed bytes must still translate).  Registry changes clear the mirror
		 * (ns_xlate_mmio_registry_hook).  Plain terms: remember that a whole page is a
		 * device window instead of asking again on every access. */
		if (MMIOSpanFullyClaimed(ea & 0xfffff000u, 0x1000u)) {
			ns_xlate_jit_tlb_put(store ? 1u : 0u, ea, msr, 0);
			++s_xl_jit_keep_mmio_cached;
		} else {
			++s_xl_jit_keep_mmio_partial;
		}
		return 1;
	}
	uint8_t *host = 0;
	uint32_t pa = 0, fb = 0;
	/* NS_TEST_JIT_XLATE_FAST_HIT fixture only (NULL in production): the fixture has no guest
	 * page table, so it names guest_xlate_data's answer; everything after it is the real code. */
	const guest_xlate_status_t xs = __builtin_expect(ns_xlate_jit_test_data != NULL, 0)
		? ns_xlate_jit_test_data(ea, width, store, msr, &host)
		: guest_xlate_data(ea, width, store, msr, &host, &pa, &fb);
	const bool edp_aperture = xs == GUEST_XLATE_APERTURE && ns_wp3_edp_one_page() &&
	    ns_edp_redirect_live_edp != 0 &&
	    (ea & 0xfffff000u) == NS_EDP_REDIRECT_FORGE_EDP;
	const bool kdp_inforec_aperture = !edp_aperture && xs == GUEST_XLATE_APERTURE &&
	    ns_kdp_inforec_alias_live_kdp != 0 &&
	    ea >= NS_KDP_INFOREC_ALIAS_BASE &&
	    ea < NS_KDP_INFOREC_ALIAS_BASE + NS_KDP_INFOREC_ALIAS_SIZE;
	const bool irp_aperture = !edp_aperture && !kdp_inforec_aperture &&
	    xs == GUEST_XLATE_APERTURE && ns_irp_redirect_live_irp != 0 &&
	    ((ea & 0xfffff000u) == NS_IRP_REDIRECT_FORGE_BASE ||
	     ns_irp_redirect_crosses_edge(ea, width));
	const bool redirected_aperture = edp_aperture || kdp_inforec_aperture || irp_aperture;
	if (edp_aperture) {
		// Keep the aperture registered. It still owns fetch and the interpreter
		// fallback. Only a wholly in-page JIT data miss may cache the live frame.
		if (!ns_edp_redirect_map(ns_edp_redirect_live_edp, ea, width, &pa, NULL)) {
			++s_xl_jit_slow;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			ns_xlate_slow_census_note(ea, width, store, msr, xs, true);
#endif
			return 0;
		}
		host = (uint8_t *)(VMBaseDiff + (uintptr_t)pa);
		static bool reported[2] = {};
		if (!reported[store]) {
			fprintf(stderr, "[WP3-EDP] JIT-DATA-FILL direction=%s ea=%08x pa=%08x width=%u\n",
			        store ? "write" : "read", ea, pa, width);
			reported[store] = true;
		}
	} else if (kdp_inforec_aperture) {
		// Coherent VM-on (#2871): redirect [0x68ff2000,0x68ff4000) to live
		// [live_kdp-0x1000, live_kdp+0x1000) so InfoRecords stay out of the 1 GiB VM space.
		if (!ns_kdp_inforec_alias_map(ns_kdp_inforec_alias_live_kdp, ea, width, &pa)) {
			++s_xl_jit_slow;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			ns_xlate_slow_census_note(ea, width, store, msr, xs, true);
#endif
			return 0;
		}
		host = (uint8_t *)(VMBaseDiff + (uintptr_t)pa);
	} else if (irp_aperture) {
		// WP3-K Stage 8 (#2927/#2871): redirect [0x68ff4000,0x68ff5000) to live IRP
		// under Coherent Memory, retiring K2's 16 KiB NATMEM_EMU mach_vm_remap and
		// #2041 collateral. Page-straddling operands reject cleanly to the slow path
		// without caching a TLB entry.
		if (!ns_irp_redirect_map(ns_irp_redirect_live_irp, ea, width, &pa)) {
			ns_irp_redirect_stats.jit_straddle++;
			++s_xl_jit_slow;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			ns_xlate_slow_census_note(ea, width, store, msr, xs, true);
#endif
			return 0;
		}
		host = (uint8_t *)(VMBaseDiff + (uintptr_t)pa);
		ns_irp_redirect_note_jit_fill(r->pc, r->gpr[24], ea, pa, width, store ? 1 : 0);
	} else if (xs == GUEST_XLATE_APERTURE) {
		/* An eager aperture is decided by EA alone (page-rounded registry), so its whole
		 * page keeps the existing route: cache that as base 0, which the generated hit path
		 * sends to the legacy base selection.  Fallback apertures depend on dynamic
		 * VMLogicalPages and must never be pinned in the JIT TLB. */
		if (guest_xlate_is_eager_aperture(ea))
			ns_xlate_jit_tlb_put(store ? 1u : 0u, ea, msr, 0);
		++s_xl_jit_keep_route;
		++s_xl_jit_keep_aperture;
		return 1;
	}
	if (!redirected_aperture && xs != GUEST_XLATE_OK) {
		if ((flags & 0x200u) != 0 && xs == GUEST_XLATE_STRADDLE)
			return 2;
		++s_xl_jit_slow;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ns_xlate_slow_census_note(ea, width, store, msr, xs, false);
#endif
		return 0;
	}
	if (!redirected_aperture)
		ns_xlate_low_note(ea, pa, "jit-data");
	/* #3174 WP6: every entry goes through ns_xlate_jit_tlb_put (guest_xlate.h), which writes
	 * the old tag and the fast-hit ftag from the same (ea, msr) into the slot that EA indexes. */
	const uint64_t base = (uint64_t)(uintptr_t)host - (uint64_t)ea;
	ns_xlate_jit_tlb_put(store ? 1u : 0u, ea, msr, base);
	if (store && !redirected_aperture) /* architectural grant also primes the load entry */
		ns_xlate_jit_tlb_put(0u, ea, msr, base);
	++s_xl_jit_fill;
	return base;
}

static_assert(offsetof(powerpc_registers, gpr) == NS_XLATE_PPCR_GPR_OFFSET,
              "ns_xlate_multi_straddle requires gpr at offset 0");
static_assert(offsetof(powerpc_registers, msr) == NS_XLATE_PPCR_MSR_OFFSET,
              "ns_xlate_multi_straddle requires msr at offset 1224");

static void ns_xlate_multi_straddle_low_note(uint32_t ea, uint32_t pa, const char *lane)
{
	ns_xlate_low_note(ea, pa, lane);
}

extern "C" uint64_t ns_xlate_multi_straddle_c(uint32_t ea, uint32_t desc, powerpc_registers *rstate)
{
	if (!rstate) {
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		++s_xl_straddle_slow;
#endif
		return 1u;
	}
	const uint32_t start_reg = desc & 0x1fu;
	const bool is_store = (desc & 0x20u) != 0;
	const uint32_t width = (32u - start_reg) * 4u;
	const uint32_t msr = rstate->msr;
	const uint64_t ea_end = static_cast<uint64_t>(ea) + static_cast<uint64_t>(width);
	if ((msr & 1u) == 0u && (!ns_xlate_armed || (msr & 0x10u) == 0u))
		return 2u; /* keep route (DR=0 / disarmed) */
	if (__builtin_expect(ns_xlate_jit_test_data != NULL, 0)) {
		uint8_t *host = NULL;
		if ((msr & 1u) == 0u &&
		    (MMIOApertureSpanInRange(ea, width) ||
		     (mmio_bus_active && MMIOBusSpanIntersects(ea, width)) ||
		     ns_xlate_jit_test_data(ea, width, is_store, msr, &host) == GUEST_XLATE_APERTURE))
			return 2u;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		++s_xl_straddle_slow;
#endif
		return 1u;
	}
	if ((msr & 1u) == 0u && ea_end <= UINT64_C(0x100000000) &&
	    (MMIOApertureSpanInRange(ea, width) ||
	     (mmio_bus_active && MMIOBusSpanIntersects(ea, width))))
		return 2u; /* keep route (non-wrapping MMIO / eager aperture span) */
	const uint64_t rc = ns_xlate_multi_straddle_exec<false>(
		ea, desc, rstate, ns_s1_low_armed != 0, ns_xlate_static_low_end,
		ns_xlate_multi_straddle_low_note);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (rc == 0u)
		++s_xl_straddle_hits;
	else
		++s_xl_straddle_slow;
#endif
	return rc;
}

/* Non-mutating 1-byte probe under XLATE DR=1 for 32-bit EA-wrapping JIT accesses:
 * pre-validates every byte before ns_xlate_jit_resolve_byte can mutate page-0 PTE.R/C. */
extern "C" guest_xlate_status_t ns_xlate_jit_probe_byte(
	uint32_t byte_ea, bool store, uint32_t msr)
{
	if (!ns_xlate_armed || (msr & 0x10u) == 0)
		return GUEST_XLATE_APERTURE;
	if (MMIOApertureSpanInRange(byte_ea, 1u) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(byte_ea, 1u)))
		return GUEST_XLATE_APERTURE;
	if (__builtin_expect(ns_xlate_jit_test_data != NULL, 0)) {
		uint8_t *host = NULL;
		const guest_xlate_status_t xs = ns_xlate_jit_test_data(byte_ea, 1u, store, msr, &host);
		if (xs == GUEST_XLATE_OK && !host)
			return GUEST_XLATE_FAULT;
		return xs;
	}
	return guest_xlate_probe_ram_nopte_mutate(
		byte_ea, 1u, store, msr, ns_s1_low_armed != 0, ns_xlate_static_low_end,
		NULL, NULL);
}

/* Resolve a single byte under XLATE DR=1 for 32-bit EA-wrapping JIT accesses (#3730). */
extern "C" guest_xlate_status_t ns_xlate_jit_resolve_byte(
	uint32_t byte_ea, bool store, uint32_t msr, uint8_t **out_host, uint32_t *out_fault_bits)
{
	if (out_host)
		*out_host = NULL;
	if (out_fault_bits)
		*out_fault_bits = 0;
	if (!ns_xlate_armed || (msr & 0x10u) == 0)
		return GUEST_XLATE_APERTURE;
	if (MMIOApertureSpanInRange(byte_ea, 1u) ||
	    (mmio_bus_active && MMIOBusSpanIntersects(byte_ea, 1u)))
		return GUEST_XLATE_APERTURE;
	uint8_t *host = NULL;
	uint32_t pa = 0, fb = 0;
	const guest_xlate_status_t xs = __builtin_expect(ns_xlate_jit_test_data != NULL, 0)
		? ns_xlate_jit_test_data(byte_ea, 1u, store, msr, &host)
		: guest_xlate_data(byte_ea, 1u, store, msr, &host, &pa, &fb);
	if (xs == GUEST_XLATE_OK) {
		if (!host)
			return GUEST_XLATE_FAULT;
		if (__builtin_expect(ns_xlate_jit_test_data == NULL, 1))
			ns_xlate_low_note(byte_ea, pa, "jit-data");
		if (out_host)
			*out_host = host;
	}
	if (out_fault_bits)
		*out_fault_bits = fb;
	return xs;
}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
void ppc_jit_aarch64_flush(void);
extern "C" void ppc_jit_aarch64_xlate_counts(uint64_t out[8]);
extern "C" void ppc_jit_aarch64_xlate_cross_report(void);   /* #2871 perf3 */
extern "C" void ppc_jit_aarch64_xlate_handoff_report(void);
extern "C" void ppc_jit_aarch64_xlate_prof_report(void);
#endif
/* The fetch half of the JIT lane (see the block comment above).  Returns
 *   0 = JIT as before (IR=0 or aperture/arena code above 0x50000000),
 *   1 = no JIT block now: run on the translation-safe decode cache (a fault, an unserved
 *       frame, or IR=1 code above 0x50000000 that is neither aperture nor arena alias),
 *   2 = JIT with a (PA, IR) key: a RAM-PC block compiled from frame `*host` (one page) and
 *       validated by ppc_jit_aarch64_xlate_prepare against `*key` = frame page | mode
 *       (0 = IR=0, 1 = IR=1 mapped, 2 = IR=1 aperture served flat). */
extern "C" { extern uint64_t g_guest_tlb_fetch_epoch; }   /* #2871 perf2 (guest_tlb.h) */
static uint64_t s_xl_fc_misses;   /* #2871 perf2: IR=1 fetch-class memo misses (REPORT fetch_memo) */
static uint64_t s_xl_fc_miss_stale, s_xl_fc_miss_cls[3];   /* same tag, older epoch; by result */
/* The fetch-class memo table (see ns_xlate_jit_fetch_class below).  File scope since #2871 perf3
 * so the JIT's cross-page chain guard (ppc-jit.cpp emit_xl_cross_chain_guard) can read the same
 * entry the dispatcher would: its generated code loads tag/key/epoch at these fixed offsets, so
 * the layout is pinned by the static_asserts (a reorder would silently disable or, worse, mis-key
 * the guard).  Plain terms: the chain shortcut asks the same "is this page still mapped where it
 * was?" question as the dispatcher, from the same table. */
/* The entry, its slot formula and its packing live in ns_xlate_fetch_memo.h, shared with the
 * generated readers (the cross-page guard and the #2927 C4 RAM-target stub), so the writer and
 * every reader decode one definition (a drift would mis-key or silently disable them). */
__attribute__((aligned(4096))) static ns_xl_fc_entry s_xl_fc[NS_XL_FC_SLOTS];
extern "C" void *ns_xlate_jit_fetch_memo_entry(uint32_t pc) { return &s_xl_fc[ns_xl_fc_slot(pc)]; }
extern "C" int ns_xlate_jit_fetch_class(uint32_t pc, uint32_t msr, uint32_t *key,
                                        const uint8_t **host)
{
	if (!ns_xlate_armed &&
	    ((msr & 0x20u) == 0 || !ns_xlate_try_arm(msr, pc, "jit-dispatch")))
		return 0;
	if (__builtin_expect(s_xl_mmio_changed != 0, 0)) {   /* P1: see ns_xlate_mmio_registry_hook */
		s_xl_mmio_changed = 0;
		++s_xl_jit_mmio_clears;
		ns_xlate_jit_tlb_clear();
		if (__builtin_expect(ns_jit_flush_gap_on, false))   /* #2967 census, default off */
			ns_jit_flush_gap_on_consume(NS_JIT_LATCH_XL_MMIO, NS_FGAP_CH_MIRROR, pc);
	}
	/* pending 1 = flush unconditionally (arming); 2 = flush only if the arena alias moved,
	 * decided at an IR=1 dispatch (the alias is an IR=1 translation). */
	if (__builtin_expect(s_xl_jit_flush_pending != 0, 0) &&
	    (s_xl_jit_flush_pending == 1 || (msr & 0x20u) != 0)) {
		const uint32_t level = s_xl_jit_flush_pending;
		bool flush = level == 1;
		if (!flush) {
			uint32_t apa = 0;
			const guest_xlate_status_t as = guest_xlate_fetch_pa(0x68000000u, msr, &apa);
			flush = !(as == GUEST_XLATE_OK && apa == 0x00f00000u);
			/* NS_TEST_JIT_FLUSH_GAP fixture only (-1 in production): the harness has no
			 * guest map, so it names the re-check's answer. */
			if (__builtin_expect(s_xl_test_alias_ok >= 0, 0))
				flush = s_xl_test_alias_ok == 0;
			++s_xl_jit_alias_checks;
		}
		s_xl_jit_flush_pending = 0;
		/* #2967 census (default off).  Level 1 = the arm request (the census also ends an
		 * alias window the arm overwrote: one shared latch); 2 = the alias re-check, a no-op
		 * when the alias did not move. */
		if (__builtin_expect(ns_jit_flush_gap_on, false)) {
			if (level == 1) {
				ns_jit_flush_gap_on_consume(NS_JIT_LATCH_XL_ARM, NS_FGAP_CH_FLUSH, pc);
			} else {
				ns_jit_flush_gap_note_alias(flush ? 0 : 1);
				ns_jit_flush_gap_on_consume(NS_JIT_LATCH_XL_ALIAS,
				                            flush ? NS_FGAP_CH_FLUSH : NS_FGAP_CH_NOOP, pc);
			}
		}
		if (flush) {
			++s_xl_jit_flushes;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			ppc_jit_aarch64_flush();
#endif
			guest_xlate_pa_index_reset();
		}
	}
	const bool ram_pc = ns_xl_is_ram_pc(pc);
	if ((msr & 0x20u) == 0) {
		++s_xl_fetch_admit_ir0;
		if (!ram_pc)
			return 0;
		if (pc >= RAMBase + RAMSize || pc < RAMBase)
			return 1;
		/* Record IR=0 RAM code outside the static low-vector/NK-window range so a
		 * later icbi via a logical alias still evicts it. */
		if (pc >= 0x3000u && !(pc >= 0x00eff000u && pc < 0x01000000u))
			guest_xlate_pa_index_record(pc, pc);
		/* ns_xl_ir0_key (ns_xlate_fetch_memo.h): the same definition the RAM-target stub's
		 * IR=0 arm keys with (#3218), so the two cannot drift. */
		*key = ns_xl_ir0_key(pc);
		*host = RAMBaseHost + ((pc & 0xfffff000u) - RAMBase);
		return 2;
	}
	/* #2871 perf2: IR=1 fetch-class memo.  WHY (technical): every IR=1 JIT dispatch asked
	 * guest_xlate_fetch_pa (a cross-file call into the TLB lookup, plus the aperture scan on a
	 * miss) for the same handful of pages: ~490 M asks per boot to READY, ~317 M of them the
	 * arena alias, and the three leaves (this function, guest_xlate_fetch_pa, guest_tlb_lookup)
	 * were ~5.4% of the Coherent CPU thread against 0 on Routed (p1/P2-X sample).  The answer
	 * for a page is a pure function of the TLB table and the aperture list, so it is memoised
	 * with g_guest_tlb_fetch_epoch, which every change that can alter either bumps (guest_tlb.h:
	 * flush, page invalidation, an evicting fetch install, a direct clear, an aperture).  A hit is
	 * therefore exactly what the full path would return now.  Plain terms: remember "this code
	 * page is the arena / ROM / mapped to frame F" until the Mac changes any translation.
	 * Limits: only answers derived from a translation (OK or APERTURE) are memoised; a fault or
	 * an unserved fetch is always asked again, because the guest may add a mapping without
	 * any invalidation.  Not covered: IR=0 dispatches (already a range test, above) and
	 * misaligned PCs (asked directly).  The admission counters (REPORT jit{fetch_admit_* fetch_refuse_*})
	 * still count every call, memo hit or not -- but a call is a C DISPATCH, not every block entry:
	 * entries that never reach this function are not in them.  Those are direct and cross-page
	 * chains (the cross-page guard reads the memo, it does not call this) and, since #2927 C4
	 * stage 4, taken bclr to IR=1 RAM targets served by the JIT's RAM-target stub (about 488 M per
	 * 9.2.2 install, n=1), which are counted in [JIT-ILOOKUP-RAM] hits= instead; and since #3218
	 * the same stub's IR=0 arm serves taken bclr to IR=0 RAM targets, which therefore never reach
	 * the IR=0 branch above either (fetch_admit_ir0 undercounts by [JIT-ILOOKUP-RAM] hits_ir0=,
	 * about 65 M per install).  Plain terms: do
	 * not read these as a total of guest fetches or block entries, or compare them against one;
	 * deliberately, the stub's hit path adds no counter of its own here. */
	/* Sizing (perf2 M1, n=1): a 64-entry table indexed by (pc>>12)&63 missed 73.8 M of 516 M
	 * asks, 67 M of them tag conflicts -- the arena alias alone is 256 hot pages.  2048 entries
	 * with the high bits folded in: the arena MiB [0x68000000,0x68100000) maps one page per slot
	 * (bijective), and ROM 0x5031xxxx lands clear of it.  An entry is 16 bytes; the host pointer
	 * is re-derived from the key's frame page (key = frame page | mode for class 2). */
	static uint64_t *const s_xl_fc_ctrs[4] = { &s_xl_fetch_admit_aperture, &s_xl_fetch_admit_arena,
	                                           &s_xl_fetch_admit_mapped, &s_xl_fetch_refuse_mapped };
	const uint32_t fc_tag = ns_xl_fc_tag(pc, msr);   /* page | PR | valid */
	ns_xl_fc_entry &fe = s_xl_fc[ns_xl_fc_slot(pc)];
	const uint64_t fc_epoch = g_guest_tlb_fetch_epoch;
	/* epoch_cls_ctr = epoch bits 0..47 | cls << 48 | counter index << 56 (ns_xlate_fetch_memo.h);
	 * the epoch moves ~1.6 M times per boot, so 48 bits cannot wrap within any session. */
	if ((pc & 3u) == 0 && fe.tag == fc_tag && ns_xl_fc_epoch(fe) == ns_xl_fc_epoch_held(fc_epoch)) {
		const uint32_t cls = ns_xl_fc_cls(fe);
		++*s_xl_fc_ctrs[ns_xl_fc_ctr(fe) & 3u];
		if (cls == 2) {
			*key = fe.key;
			*host = RAMBaseHost + ((fe.key & 0xfffff000u) - RAMBase);
		}
		return (int)cls;
	}
	++s_xl_fc_misses;   /* witness: dispatches that took the full path below */
	if (fe.tag == fc_tag)
		++s_xl_fc_miss_stale;
	auto memo = [&](int cls, uint64_t *ctr) -> int {
		const uint32_t ci = ctr == &s_xl_fetch_admit_aperture ? 0u : ctr == &s_xl_fetch_admit_arena ? 1u
		                  : ctr == &s_xl_fetch_admit_mapped ? 2u : 3u;
		++s_xl_fc_miss_cls[ci < 3u ? ci : 2u];
		if ((pc & 3u) == 0) {
			ns_xl_fc_record(fe, fc_tag, cls == 2 ? *key : 0, fc_epoch, (uint32_t)cls, ci);
		}
		++*ctr;
		return cls;
	};
	uint32_t pa = 0;
	switch (guest_xlate_fetch_pa(pc, msr, &pa)) {
	case GUEST_XLATE_APERTURE:
		if (!guest_xlate_is_eager_aperture(pc)) {
			++s_xl_fetch_admit_aperture;
			return 1;
		}
		if (!ram_pc)
			return memo(0, &s_xl_fetch_admit_aperture);
		if (pc >= RAMBase + RAMSize || pc < RAMBase)
			return memo(1, &s_xl_fetch_admit_aperture);
		*key = (pc & 0xfffff000u) | 2u;
		*host = RAMBaseHost + ((pc & 0xfffff000u) - RAMBase);
		return memo(2, &s_xl_fetch_admit_aperture);
	case GUEST_XLATE_OK:
		if (pc >= 0x68000000u && pc < 0x68100000u && pa == pc - 0x68000000u + 0x00f00000u)
			return memo(0, &s_xl_fetch_admit_arena);
		if (ram_pc && pa >= RAMBase && pa < RAMBase + RAMSize) {
			*key = (pa & 0xfffff000u) | 1u;
			*host = RAMBaseHost + ((pa & 0xfffff000u) - RAMBase);
			return memo(2, &s_xl_fetch_admit_mapped);
		}
		return memo(1, &s_xl_fetch_refuse_mapped);
	default:
		++s_xl_fetch_refuse_other;
		return 1;
	}
}
/* NS_TEST_JIT_FLUSH_WAKE fixture: run the real XLATE consumer (the JIT dispatch sites' fetch
 * class) once, as if armed, at a ROM PC with the given MSR, so the fixture can show that the
 * arm, alias and MMIO latches are consumed (and the JIT flushed) by production code. */
extern "C" void ns_xlate_test_consume(uint32_t msr)
{
	const uint32_t armed = ns_xlate_armed;
	ns_xlate_armed = 1;
	uint32_t key = 0;
	const uint8_t *host = NULL;
	(void)ns_xlate_jit_fetch_class(NS_XL_RAM_PC_LIMIT, msr, &key, &host);
	ns_xlate_armed = armed;
}

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
void ppc_jit_aarch64_invalidate_range(uint32_t start, uint64_t end);
extern "C" { extern unsigned g_jit_census_inval_src; }   /* #2871 census tag (ppc-jit.cpp) */
#endif
static uint64_t s_xl_icbi_cross, s_xl_icbi_jit_pa_evicts, s_xl_icbi_pa_index_evicts,
                s_xl_icbi_full_flushes;
/* Review gap 4 & #2871 Stage 4 (see caller in ppc-cpu.cpp).  Returns the physical/alias
 * pages the caller must also drop from the decode cache (out[], at most `cap`), and evicts
 * the JIT at the same pages.  Covers:
 *  - Static IR=0 code aliases (low vectors < 0x3000, NK window [0x00eff000, 0x01000000))
 *    and the arena BAT alias [0x68000000, 0x68100000) of 0x00f00000 (addresses.tsv).
 *  - Dynamic PA->EA reverse-indexed aliases recorded on every mapped fetch: covers both
 *    simultaneous multi-EA aliases of one physical frame and evicted/reused physical frames
 *    whose earlier EA still holds a (pc, xl_key=pa|1) JIT block.  If a reverse-index bucket
 *    overflowed or the range exceeds 1 MiB, fails safe by flushing the JIT, flagging a full
 *    decode-cache invalidation, and resetting the PA index. */
extern "C" unsigned ns_xlate_icbi_cross_alias(uint32_t start, uint64_t end, uint32_t msr,
                                              uint32_t *out, unsigned cap)
{
	++s_xl_icbi_cross;
	if (end <= (uint64_t)start)
		return 0;
	auto fail_safe_flush = [&]() -> unsigned {
		++s_xl_icbi_full_flushes;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_flush();
#endif
		ns_xlate_dcache_flush_pending |= 4u;
		guest_xlate_pa_index_reset();
		return 0;
	};
	if (end - (uint64_t)start > 0x100000ull)
		return fail_safe_flush();
	unsigned n = 0;
	for (uint64_t page64 = (uint64_t)(start & 0xfffff000u); page64 < end; page64 += 0x1000u) {
		const uint32_t page = (uint32_t)page64;
		uint32_t pa = page;
		if (msr & 0x10u) {
			uint8_t *host = 0;
			uint32_t fb = 0;
			const guest_xlate_status_t xs = guest_xlate_data(page, 1, false, msr, &host, &pa, &fb);
			if (xs == GUEST_XLATE_FAULT) {
				/* A deferred icbi->isync can commit after a tlbie or before an HTAB fill;
				 * consult FlatPageList read-only (without touching HLE stats) so a resident
				 * frame still invalidates all cached aliases. */
				bool writable = false;
				if (ns_xlate_page_list_cb(NULL, page, &pa, &writable) != GUEST_TLB_PAGE_LIST_RESIDENT)
					continue;
			} else if (xs != GUEST_XLATE_OK) {
				continue;
			}
			pa &= 0xfffff000u;
		}
		/* E1c: static physical names only where IR=0 code lives without dynamic tracking
		 * (low vectors + NK window + arena BAT alias); arbitrary logical RAM aliases come
		 * from the exact PA->EA reverse index so unrelated logical PCs are never evicted. */
		uint32_t cand[2 + GUEST_TLB_PA_WAYS];
		bool cand_is_dyn[2 + GUEST_TLB_PA_WAYS];
		unsigned nc = 0;
		auto push_cand = [&](uint32_t ea_page, bool is_dyn) {
			if (ea_page == page)
				return;
			for (unsigned i = 0; i < nc; ++i)
				if (cand[i] == ea_page)
					return;
			cand[nc] = ea_page;
			cand_is_dyn[nc] = is_dyn;
			++nc;
		};
		const bool phys_code = pa < 0x3000u || (pa >= 0x00eff000u && pa < 0x01000000u);
		if (phys_code)
			push_cand(pa, false);
		if (pa >= 0x00f00000u && pa < 0x01000000u)
			push_cand(pa - 0x00f00000u + 0x68000000u, false);
		uint32_t dyn[GUEST_TLB_PA_WAYS];
		bool overflow = false;
		const unsigned nd = guest_xlate_pa_index_take_aliases(
			pa, page, dyn, GUEST_TLB_PA_WAYS, &overflow);
		if (overflow)
			return fail_safe_flush();
		for (unsigned d = 0; d < nd; ++d)
			push_cand(dyn[d], true);
		for (unsigned k = 0; k < nc; ++k) {
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			g_jit_census_inval_src = 3u;   /* #2871 census: icbi cross-alias */
			ppc_jit_aarch64_invalidate_range(cand[k], (uint64_t)cand[k] + 0x1000ull);
			g_jit_census_inval_src = 0;
#endif
			++s_xl_icbi_jit_pa_evicts;
			if (cand_is_dyn[k])
				++s_xl_icbi_pa_index_evicts;
			if (n < cap && out)
				out[n++] = cand[k];
			else
				ns_xlate_dcache_flush_pending |= 4u;
		}
	}
	return n;
}

static void ns_xlate_report(void)
{
	if (s_xl.reported++)
		return;
	guest_xlate_counts_t c;
	guest_tlb_stats_t t;
	guest_xlate_get_counts(&c);
	guest_xlate_get_tlb_stats(&t);
	static const char *const sn[GUEST_XLATE_STATUS_COUNT] = {
		"ok", "aperture", "straddle", "fault", "unserved" };
	fprintf(stderr, "[XLATE] REPORT armed=%d requested=%d armed_t_ms=%llu arm_lane=%s arm_pc=%08x "
	        "arm_msr=%08x arm_sdr1=%08x refused=%s\n", ns_xlate_armed ? 1 : 0,
	        ns_xlate_requested ? 1 : 0, (unsigned long long)s_xl.armed_ms,
	        s_xl.arm_lane ? s_xl.arm_lane : "-", s_xl.arm_pc, s_xl.arm_msr, s_xl.arm_sdr1,
	        s_xl.refused ? s_xl.refused : "-");
	for (int w = 0; w < 2; ++w) {
		fprintf(stderr, "[XLATE] REPORT data_%s{", w ? "write" : "read");
		for (int k = 0; k < GUEST_XLATE_STATUS_COUNT; ++k)
			fprintf(stderr, "%s%s=%llu", k ? " " : "", sn[k], (unsigned long long)c.data[w][k]);
		fprintf(stderr, "}\n");
	}
	fprintf(stderr, "[XLATE] REPORT fetch{");
	for (int k = 0; k < GUEST_XLATE_STATUS_COUNT; ++k)
		fprintf(stderr, "%s%s=%llu", k ? " " : "", sn[k], (unsigned long long)c.fetch[k]);
	fprintf(stderr, "} (per uncached instruction AND per word decoded into the cache)\n");
	/* #1621 S3: the translation-safe decode cache.  ir1_hits/ir0_hits = cached block reuses
	 * that passed the (mode, pa) check; mismatch_redecodes = blocks dropped as stale;
	 * uncached = PCs sent to do_interpret because the ITLB faulted or named an unfetchable
	 * frame (the canonical ISI branch handled each); page_ends/insn_ends = blocks ended by
	 * rule 3 (4 KiB) and rule 4 (translation-changing instruction); invalidations = whole-
	 * cache drops on a pending mapping change, with the causes that were pending. */
	uint64_t dc[11];
	ns_xlate_dcache_counts(dc);
	fprintf(stderr, "[XLATE] REPORT dcache{ir1_hits=%llu ir0_hits=%llu ir1_blocks_decoded=%llu "
	        "mismatch_redecodes=%llu uncached_fault_or_unserved=%llu page_end_block_ends=%llu "
	        "xlate_insn_block_ends=%llu empty_ir1_decodes=%llu invalidations=%llu "
	        "invalidations_flush_all=%llu invalidations_tlbie=%llu}\n",
	        (unsigned long long)dc[0], (unsigned long long)dc[1], (unsigned long long)dc[2],
	        (unsigned long long)dc[3], (unsigned long long)dc[4], (unsigned long long)dc[5],
	        (unsigned long long)dc[6], (unsigned long long)dc[7], (unsigned long long)dc[8],
	        (unsigned long long)dc[9], (unsigned long long)dc[10]);
	fprintf(stderr, "[XLATE] REPORT tlb{hits_r=%llu hits_w=%llu hits_f=%llu misses_r=%llu misses_w=%llu "
	        "misses_f=%llu fills_r=%llu fills_w=%llu fills_f=%llu faults_r=%llu faults_w=%llu "
	        "faults_f=%llu rc_updates=%llu rc_retries=%llu page_invalidations=%llu flushes=%llu "
	        "hle_page_list=%llu hle_refused=%llu}\n",
	        (unsigned long long)t.hits[0], (unsigned long long)t.hits[1], (unsigned long long)t.hits[2],
	        (unsigned long long)t.misses[0], (unsigned long long)t.misses[1], (unsigned long long)t.misses[2],
	        (unsigned long long)t.fills[0], (unsigned long long)t.fills[1], (unsigned long long)t.fills[2],
	        (unsigned long long)t.faults[0], (unsigned long long)t.faults[1], (unsigned long long)t.faults[2],
	        (unsigned long long)t.rc_updates, (unsigned long long)t.rc_retries,
	        (unsigned long long)t.page_invalidations, (unsigned long long)t.flushes,
	        (unsigned long long)t.hle_page_list, (unsigned long long)t.hle_refused);
	fprintf(stderr, "[XLATE] REPORT invalidation{tlbie=%llu tlbia=%llu mtsr=%llu mtsdr1=%llu bat=%llu "
	        "host_bat=%llu other=%llu} served_peek_miss=%llu mmio_fallthrough=%llu\n",
	        (unsigned long long)c.tlbie, (unsigned long long)c.flush_tlbia,
	        (unsigned long long)c.flush_mtsr, (unsigned long long)c.flush_sdr1,
	        (unsigned long long)c.flush_bat, (unsigned long long)c.flush_host_bat,
	        (unsigned long long)c.flush_other, (unsigned long long)c.served_peek_miss,
	        (unsigned long long)s_xl.data_mmio_fallthrough);
	fprintf(stderr, "[XLATE] REPORT hle{scopes=%llu served=%llu refused_failstop=%llu "
	        "aperture=%llu multi_page=%llu bare_pointer_w0=%llu other_thread=%llu "
	        "resolve_tlb=%llu resolve_map=%llu resolve_page_list=%llu resolve_real=%llu "
	        "refused_nonresident=%llu refused_protection=%llu refused_other=%llu} "
	        "(scope: in-handler DR=1 host accesses; out-of-handler host accesses are NOT counted)\n",
	        (unsigned long long)s_xl.hle_scopes, (unsigned long long)s_xl.hle_served,
	        (unsigned long long)s_xl.hle_refused_flat, (unsigned long long)s_xl.hle_aperture,
	        (unsigned long long)s_xl.hle_multi_page, (unsigned long long)s_xl.hle_w0,
	        (unsigned long long)s_xl.hle_other_thread,
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_TLB],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_MAP],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_PAGE_LIST],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_REAL],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_REFUSED_NONRESIDENT],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_REFUSED_PROTECTION],
	        (unsigned long long)c.hle[GUEST_TLB_RESOLVE_REFUSED_OTHER]);
	uint64_t xk[8] = {0, 0, 0, 0, 0, 0, 0, 0};
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_xlate_counts(xk);
#endif
	fprintf(stderr, "[XLATE] REPORT jit{data_misses=%llu fills=%llu keep_route=%llu "
	        "slow_exits=%llu mirror_clears=%llu code_flushes=%llu alias_checks=%llu fetch_admit_ir0=%llu "
	        "fetch_admit_aperture=%llu fetch_admit_arena=%llu fetch_admit_mapped=%llu fetch_refuse_mapped=%llu "
	        "fetch_refuse_other=%llu keyed{mismatch_invalidations=%llu key_compiles=%llu "
	        "chains_suppressed=%llu chains_intrapage=%llu repatch_ram=%llu repatch_cross=%llu "
	        "repatch_refused=%llu chains_deferred=%llu} keep{mmio_cached=%llu mmio_partial=%llu "
	        "aperture=%llu mmio_registry_clears=%llu}}\n",
	        (unsigned long long)s_xl_jit_miss, (unsigned long long)s_xl_jit_fill,
	        (unsigned long long)s_xl_jit_keep_route, (unsigned long long)s_xl_jit_slow,
	        (unsigned long long)s_xl_jit_clears, (unsigned long long)s_xl_jit_flushes,
	        (unsigned long long)s_xl_jit_alias_checks, (unsigned long long)s_xl_fetch_admit_ir0, (unsigned long long)s_xl_fetch_admit_aperture,
	        (unsigned long long)s_xl_fetch_admit_arena, (unsigned long long)s_xl_fetch_admit_mapped,
	        (unsigned long long)s_xl_fetch_refuse_mapped,
	        (unsigned long long)s_xl_fetch_refuse_other, (unsigned long long)xk[0],
	        (unsigned long long)xk[1], (unsigned long long)xk[2], (unsigned long long)xk[3],
	        (unsigned long long)xk[4], (unsigned long long)xk[5], (unsigned long long)xk[6],
	        (unsigned long long)xk[7], (unsigned long long)s_xl_jit_keep_mmio_cached,
	        (unsigned long long)s_xl_jit_keep_mmio_partial, (unsigned long long)s_xl_jit_keep_aperture,
	        (unsigned long long)s_xl_jit_mmio_clears);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_xlate_cross_report();
	ppc_jit_aarch64_xlate_handoff_report();
#endif
	fprintf(stderr, "[XLATE] REPORT fetch_memo{misses=%llu stale_epoch=%llu aperture=%llu arena=%llu "
	        "mapped=%llu epoch=%llu} (IR=1 C dispatches that asked guest_xlate_fetch_pa; the rest were "
	        "answered by the memo; RAM-target stub hits are in [JIT-ILOOKUP-RAM] hits=)\n",
	        (unsigned long long)s_xl_fc_misses, (unsigned long long)s_xl_fc_miss_stale,
	        (unsigned long long)s_xl_fc_miss_cls[0], (unsigned long long)s_xl_fc_miss_cls[1],
	        (unsigned long long)s_xl_fc_miss_cls[2], (unsigned long long)g_guest_tlb_fetch_epoch);
	fprintf(stderr, "[XLATE] REPORT tlb_narrow{bat_noop_invalid=%llu bat_dbat=%llu bat_ibat=%llu "
	        "mirror_page_invals=%llu mirror_seg_clears=%llu mirror_bat_clears=%llu fetch_evicts=%llu "
	        "data_4way=%u data_evicts_r=%llu data_evicts_w=%llu}\n",
	        (unsigned long long)s_xl_bat_noop_invalid, (unsigned long long)s_xl_bat_dbat_flushes,
	        (unsigned long long)s_xl_bat_ibat_flushes, (unsigned long long)s_xl_jit_page_invals,
	        (unsigned long long)s_xl_jit_seg_clears, (unsigned long long)s_xl_jit_bat_clears,
	        (unsigned long long)t.fetch_evicts,
	        guest_xlate_ctlb_4way_enabled() ? 1u : 0u,
	        (unsigned long long)t.data_evicts[GUEST_TLB_READ],
	        (unsigned long long)t.data_evicts[GUEST_TLB_WRITE]);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	fprintf(stderr, "[XLATE] REPORT leaf_fastfill{armed=%u hits=%llu fallbacks=%llu "
	        "straddle_armed=%u straddle_hits=%llu straddle_fallbacks=%llu}\n",
	        ns_xlate_leaf_fastfill_armed,
	        (unsigned long long)ns_xlate_leaf_hits,
	        (unsigned long long)ns_xlate_leaf_fallbacks,
	        ns_xlate_leaf_straddle_armed,
	        (unsigned long long)ns_xlate_leaf_straddle_hits,
	        (unsigned long long)ns_xlate_leaf_straddle_fallbacks);
#endif
	fprintf(stderr, "[XLATE] REPORT hle_writes{tlb=%llu map=%llu page_list=%llu page_list_reads=%llu "
	        "dirty_updates=%llu dirty_retries=%llu dirty_inhtab=%llu}\n",
	        (unsigned long long)t.hle_tlb_writes, (unsigned long long)t.hle_map_writes,
	        (unsigned long long)t.hle_page_list_writes, (unsigned long long)t.hle_page_list_reads,
	        (unsigned long long)t.hle_page_list_dirty_updates,
	        (unsigned long long)t.hle_page_list_dirty_retries,
	        (unsigned long long)t.hle_page_list_dirty_inhtab);
	guest_tlb_pa_index_stats_t pa_idx = {};
	guest_xlate_get_pa_index_stats(&pa_idx);
	fprintf(stderr, "[XLATE] REPORT icbi{cross_alias_invalidations=%llu jit_pa_evicts=%llu "
	        "pa_index_evicts=%llu full_flushes=%llu pa_inserts=%llu pa_dedup=%llu "
	        "pa_queries=%llu pa_alias_hits=%llu pa_bucket_overflows=%llu pa_overflow_flushes=%llu}\n",
	        (unsigned long long)s_xl_icbi_cross, (unsigned long long)s_xl_icbi_jit_pa_evicts,
	        (unsigned long long)s_xl_icbi_pa_index_evicts,
	        (unsigned long long)s_xl_icbi_full_flushes,
	        (unsigned long long)pa_idx.inserts, (unsigned long long)pa_idx.dedup_hits,
	        (unsigned long long)pa_idx.queries, (unsigned long long)pa_idx.alias_hits,
	        (unsigned long long)pa_idx.bucket_overflows,
	        (unsigned long long)pa_idx.overflow_flushes);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_xlate_prof_report();   /* #2847 E1d: emitted bytes, compile reasons, sampler */
#endif
	fprintf(stderr, "[XLATE] REPORT hle_contracts{w0_readonly_retry=%llu w0_next_page_discontiguous=%llu "
	        "page_split_ops=%llu host2mac_in_scope=%llu}\n",
	        (unsigned long long)s_xl_hle_w0_readonly, (unsigned long long)s_xl_hle_w0_discontig,
	        (unsigned long long)s_xl_hle_split_ops, (unsigned long long)s_xl_host2mac_in_scope);
	fprintf(stderr, "[XLATE] REPORT low{alias_active=%d sync_activations=%llu disagreements=%llu "
	        "host_tail_accesses=%llu}\n", ns_s1_low_armed ? 1 : 0,
	        (unsigned long long)s_xl.low_sync_activations, (unsigned long long)s_xl.low_checks_slow,
	        (unsigned long long)s_xl.host_tail);
	guest_xlate_report_apertures(stderr, "[XLATE] REPORT");
	fflush(stderr);
}

static void ns_flatmap_census_report(void);
/* The exit report is registered once, by whichever lane first runs: the
 * interpreter hook (which also arms the #1976 receipt) or, on a run where the
 * interpreter never reaches it, the first S0 lane note.  Registered from the
 * RUNNING path, never from static init (ns_exit_dumps.h, [DUMP-DONE]). */
static bool s_fmc_report_registered;
static void ns_fmc_register_report(void)
{
	if (!s_fmc_report_registered) {
		s_fmc_report_registered = true;
		NSExitDumpRegisterNamed("flatmap_census_report", ns_flatmap_census_report);
	}
}
static void ns_flatmap_census_report(void)
{
	s_fmc_arm.emit(stderr);
	const uint64_t wall_ms = ns_dsi_band_now_ms();
	fprintf(stderr, "[FLATMAP-CENSUS] BEGIN (#1621) -- per-(page, mutation_generation) "
	        "verdicts from ONE lane (this interpreter predicate); JIT/ijit accesses are "
	        "UNCOUNTED, not 0; addresses only, never contents; blind to PP and R/C\n");
	fprintf(stderr, "[FLATMAP-CENSUS] config armed=%d window=[%llu,%s) ms budget=%llu "
	        "rows<=%u tags=%d t_ms_origin_at_gate_init=%llu wall_ms=%llu\n",
	        s_fmc_armed, (unsigned long long)s_fmc_open_ms,
	        s_fmc_close_ms ? "close" : "exit", (unsigned long long)s_fmc_budget,
	        s_fmc_row_cap, (int)NS_FMC_TAGS,
	        (unsigned long long)s_fmc_origin_ms, (unsigned long long)wall_ms);
	if (s_fmc_close_ms)
		fprintf(stderr, "[FLATMAP-CENSUS] config close_ms=%llu\n",
		        (unsigned long long)s_fmc_close_ms);
	/* THE ZERO RULE, printed in full.  A BLIND-REMAP count of 0 is a finding only if
	 * EVERY line below is satisfied; otherwise the instrument was blind and the 0 is a
	 * NON-MEASUREMENT.  Printed unconditionally so a reader never has to assume it. */
	fprintf(stderr, "[FLATMAP-CENSUS] ZERO-RULE notes=%llu in_window=%llu novel=%llu "
	        "walks=%llu classified=%llu budget_exhausted=%d skipped(budget=%llu "
	        "pml_off=%llu no_sdr1=%llu) selftest=%s\n",
	        (unsigned long long)s_fmc_seen, (unsigned long long)s_fmc_in_window,
	        (unsigned long long)s_fmc_novel, (unsigned long long)s_fmc_walks,
	        (unsigned long long)s_fmc_classified, s_fmc_budget_exhausted,
	        (unsigned long long)s_fmc_skipped_budget,
	        (unsigned long long)s_fmc_skipped_pml_off,
	        (unsigned long long)s_fmc_skipped_no_sdr1,
	        s_fmc_selftest_done ? ns_fmc_class_name[s_fmc_selftest_class] : "NEVER-RAN");
	fprintf(stderr, "[FLATMAP-CENSUS] SELFTEST-RETRY tries=%llu first_reproduced_t_ms=%s%llu "
	        "(retried every %d ms in the window until it reproduces)\n",
	        (unsigned long long)s_fmc_selftest_tries,
	        s_fmc_selftest_first_ok_ms ? "" : "NEVER ",
	        (unsigned long long)s_fmc_selftest_first_ok_ms, (int)NS_FMC_SELFTEST_RETRY_MS);
	/* ★ WALKER POSITIVE CONTROL.  The 2026-09-17 census printed a PASSING control and an
	 * all-zero resolve tally in the same report and was read as a finding.  Here the
	 * tally IS the control: if the architectural walk resolved nothing by any route,
	 * every class below is an artefact of a blind walker, and this says so. */
	uint64_t route_total = 0;
	for (int i = 0; i < NS_FMC_ROUTES; ++i)
		route_total += s_fmc_route[i];
	fprintf(stderr, "[FLATMAP-CENSUS] WALKER-CONTROL resolved=%llu of %llu classified "
	        "mapped_route{real=%llu bat=%llu pte=%llu other=%llu} selftest_route=%s\n",
	        (unsigned long long)s_fmc_arch_ok, (unsigned long long)s_fmc_classified,
	        (unsigned long long)s_fmc_route[NS_FMC_ROUTE_REAL],
	        (unsigned long long)s_fmc_route[NS_FMC_ROUTE_BAT],
	        (unsigned long long)s_fmc_route[NS_FMC_ROUTE_PTE],
	        (unsigned long long)s_fmc_route[NS_FMC_ROUTE_OTHER],
	        s_fmc_selftest_route >= 0 ? ns_fmc_route_name[s_fmc_selftest_route] : "NONE");
	const bool walker_live = route_total > 0 || s_fmc_selftest_route >= 0;
	if (!walker_live)
		fprintf(stderr, "[FLATMAP-CENSUS] WALKER-CONTROL verdict=BLIND INSTRUMENT -- the "
		        "architectural walk resolved NOTHING by any route in this run, exactly as "
		        "on 2026-09-17 (mapped_route all 0). The classes below are an artefact of "
		        "a walker that could not answer, NOT a measurement of the guest\n");
	else
		fprintf(stderr, "[FLATMAP-CENSUS] WALKER-CONTROL verdict=LIVE -- the walk resolved "
		        "at least one page, so a miss below is evidence of absence rather than an "
		        "absence of evidence (still only for the pages this lane saw)\n");
	/* The plumbing check.  [REALM-SPLIT] reports ~10.7 M accesses/run reaching
	 * CANONICAL_SLOW, i.e. our own route DOES translate somewhere; if this census sees
	 * AGREE-XLATE = 0 with the mass in AGREE-IDENTITY, the census is not looking where
	 * the translations are and its zeros describe the instrument, not the guest. */
	if (s_fmc_classified > 0 && s_fmc_class[NS_FMC_AGREE_XLATE] == 0 &&
	    s_fmc_class[NS_FMC_AGREE_IDENTITY] > 0)
		fprintf(stderr, "[FLATMAP-CENSUS] PLUMBING SUSPECT: AGREE-XLATE=0 with the mass in "
		        "AGREE-IDENTITY, yet [REALM-SPLIT] reports accesses reaching CANONICAL_SLOW "
		        "-- this census is probably not sampling the pages that translate\n");
	const bool zero_rule_ok = s_fmc_armed && s_fmc_classified > 0 && s_fmc_walks > 0 &&
		!s_fmc_budget_exhausted && s_fmc_selftest_done && walker_live &&
		s_fmc_selftest_class == NS_FMC_BLIND_REMAP;
	fprintf(stderr, "[FLATMAP-CENSUS] ZERO-RULE verdict=%s -- %s\n",
	        zero_rule_ok ? "SATISFIED" : "NOT-SATISFIED",
	        zero_rule_ok
	          ? "a 0 in any class below is a measured 0 for the pages this lane saw in "
	            "the window (still not a whole-guest 0)"
	          : "every count below is a NON-MEASUREMENT: this run cannot be cited for a 0");
	if (s_fmc_classified == 0) {
		fprintf(stderr, "[FLATMAP-CENSUS] NO-DENOMINATOR: 0 pages classified in the "
		        "window -- the classes below are NOT a distribution and NOT zeros\n");
	} else {
		for (int k = 0; k < NS_FMC_CLASSES; ++k)
			fprintf(stderr, "[FLATMAP-CENSUS] class %-15s pages=%8llu %7.3f%%  "
			        "of_which arena_dr1=%llu served_flat=%llu\n",
			        ns_fmc_class_name[k], (unsigned long long)s_fmc_class[k],
			        100.0 * (double)s_fmc_class[k] / (double)s_fmc_classified,
			        (unsigned long long)s_fmc_class_arena_dr1[k],
			        (unsigned long long)s_fmc_class_flat[k]);
		fprintf(stderr, "[FLATMAP-CENSUS] ADJUDICATION blind_remap=%llu both_blind=%llu "
		        "-- these are the two the FLAT-SHARE percentage folds together; they are "
		        "PAGE counts and must NOT be set beside that access-weighted figure\n",
		        (unsigned long long)s_fmc_class[NS_FMC_BLIND_REMAP],
		        (unsigned long long)s_fmc_class[NS_FMC_BOTH_BLIND]);
		/* The pre-registered null, named in band so nobody reports it as a discovery. */
		if (s_fmc_class[NS_FMC_BLIND_REMAP] == 0)
			fprintf(stderr, "[FLATMAP-CENSUS] NULL REPRODUCED: blind_remap=0 is the "
			        "PRE-REGISTERED EXPECTED outcome (2026-09-17 NS_ARENA_IDENTITY_CENSUS "
			        "saw translated=0 / miss=100%% of 1,014,432 samples). It is NOT a new "
			        "result. Only the WALKER-CONTROL verdict above decides whether it is a "
			        "measured absence or a blind walker\n");
		else
			fprintf(stderr, "[FLATMAP-CENSUS] NULL BROKEN: blind_remap=%llu > 0, which the "
			        "2026-09-17 arm did not see. Check WALKER-CONTROL and the rows before "
			        "claiming it\n", (unsigned long long)s_fmc_class[NS_FMC_BLIND_REMAP]);
	}
	static const char *const realm_name[NS_VM_DATA_REALM_KINDS] = NS_VM_DATA_REALM_NAMES;
	fprintf(stderr, "[FLATMAP-CENSUS] rows=%u (cap %u) overflow=%llu -- first access to "
	        "reach each listed page, not every access to it\n",
	        s_fmc_rows_n, s_fmc_row_cap, (unsigned long long)s_fmc_rows_overflow);
	if (s_fmc_rows_overflow)
		fprintf(stderr, "[FLATMAP-CENSUS] !! ROW CAP HIT: %llu interesting pages were "
		        "classified and COUNTED but not listed -- the rows are a sample, the "
		        "class counts are not\n", (unsigned long long)s_fmc_rows_overflow);
	for (unsigned i = 0; i < s_fmc_rows_n; ++i) {
		const NsFmcRow &r = s_fmc_rows[i];
		fprintf(stderr, "[FLATMAP-CENSUS] row#%u %-15s page=%08x ea=%08x w=%u pc=%08x "
		        "consult=%08x arch_ok=%u arch_pa=%08x msr=%08x realm=%s arena_dr1=%u "
		        "gen=%llu t_ms=%llu\n",
		        i, ns_fmc_class_name[r.klass], r.page, r.ea, r.width, r.pc, r.consult,
		        r.arch_ok, r.arch_pa, r.msr,
		        (unsigned)r.realm < (unsigned)NS_VM_DATA_REALM_KINDS ? realm_name[r.realm] : "?",
		        r.arena_dr1, (unsigned long long)r.gen, (unsigned long long)r.t_ms);
	}
	/* Cost, MEASURED in band rather than asserted.  Covers the walks only. */
	if (!s_fmc_calibrated || s_fmc_walk_ns <= 0.0) {
		fprintf(stderr, "[FLATMAP-CENSUS] est_overhead_ms UNMEASURED (no calibration "
		        "ran: no page was ever walked)\n");
	} else {
		const double est_ms = s_fmc_walk_ns *
			(double)(s_fmc_walks + s_fmc_calib_walks) / 1000000.0;
		const double pct = wall_ms ? 100.0 * est_ms / (double)wall_ms : 0.0;
		fprintf(stderr, "[FLATMAP-CENSUS] est_overhead_ms=%.1f (%.4f%% of %llu ms wall) "
		        "walk_ns=%.1f walks=%llu calib_walks=%llu -- WALKS ONLY: the per-access "
		        "filter probe is NOT in this figure (reference: this codebase's own live "
		        "walker measured 194 ns/walk on 2026-09-17; the design doc's ~400 ns was "
		        "derived from instruction counts and is NOT used here)%s\n",
		        est_ms, pct, (unsigned long long)wall_ms, s_fmc_walk_ns,
		        (unsigned long long)s_fmc_walks,
		        (unsigned long long)s_fmc_calib_walks,
		        pct > 3.0 ? "  <== >3%: this run is UNMEASURED ON COST and the design's "
		                    "estimate was wrong" : "");
	}
	ns_fmc_eff_report();
	ns_fl_report();   /* #1621 S0: the other lanes (NS_M18_FLATMAP_CENSUS_LANES) */
	fprintf(stderr, "[FLATMAP-CENSUS] END\n");
	fflush(stderr);
}

/* Registered from the RUNNING path, never from static init: [DUMP-DONE]'s _exit()
 * discards everything registered before the barrier (ns_exit_dumps.h).  Shared by the
 * admitted and the unadmitted entry points so either one arms the report. */
static void ns_fmc_register_once(void)
{
	static bool registered;
	if (__builtin_expect(!registered, 0)) {
		registered = true;
		s_fmc_arm.arm();
		s_fmc_arm.emit(stderr);
		s_fmc_origin_ms = ns_dsi_band_now_ms();
		ns_fmc_register_report();
	}
}

/* Out-of-line on purpose: the ON path must not be inlined into every load/store site,
 * so the OFF cost stays one static load and one predicted-not-taken branch. */
static void ns_flatmap_census_walk(uint32 instruction_pc, uint32 ea, uint32 width,
                                   uint32 msr, VmDataRealmKind realm, bool arena_dr1,
                                   bool arena_ctx, bool is_write, bool shadow_published)
{
	/* Registered from the RUNNING path, never from static init: [DUMP-DONE]'s _exit()
	 * discards everything registered before the barrier (ns_exit_dumps.h). */
	ns_fmc_register_once();
	/* The clock is sampled once per 4096 notes (~5 ms of guest work at the measured
	 * ~860 k accesses/s).  A per-access clock_gettime would itself cost more than the
	 * whole instrument's budget -- the window boundary does not need that precision. */
	if ((++s_fmc_seen & 0xfffu) == 0) {
		s_fmc_now_ms = ns_dsi_band_now_ms();
		s_fmc_eff_epoch = (uint32_t)(s_fmc_now_ms / (s_fmc_eff_epoch_ms ? s_fmc_eff_epoch_ms : 1u));
	}
	/* #1621 S0: counted BEFORE the window test, beside the [REALM-SPLIT]
	 * arena_dr1 increment's own condition, so census_seen == that receipt's total
	 * is an exact check and the window partition (outside + classified +
	 * unclassified) must re-add to it.  The split feed drains per epoch and
	 * applies the window itself. */
	if (arena_dr1)
		++s_fl_interp_arena_dr1_seen;
	if (s_fl_groups)
		ns_fl_interp_note(ea, msr, realm, is_write);
	if (s_fmc_now_ms < s_fmc_open_ms ||
	    (s_fmc_close_ms != 0 && s_fmc_now_ms >= s_fmc_close_ms)) {
		if (arena_dr1)
			++s_fl_interp_arena_dr1_prewin;
		return;
	}
	++s_fmc_in_window;
	/* Effective-map tally: every in-window access, before the six-class novelty filter
	 * (it keeps its own per-epoch verdict cache).  Observer only; returns void. */
	{
		/* "Served flat" uses [REALM-SPLIT]'s own definition, as the six-class tally does.
		 * #1621 S1a: a DR=1 low access served through the S1 alias is not flat -- it
		 * reaches page + 0x4000, the frame the census classifies it against (the
		 * alias's own falsifier and the lanes' REMAP-served frame check verify that). */
		const bool s1_alias = ns_s1_low_armed != 0 && ea < s1::LOW_END && (msr & s1::MSR_DR) != 0;
		const bool flat = !s1_alias &&
			(realm == VM_DATA_EMU_DIRECT || realm == VM_DATA_LOGICAL_DIRECT ||
			 realm == VM_DATA_NATMEM_DIRECT);
		ns_fmc_eff_note(instruction_pc, ea, msr, flat,
		                arena_ctx ? NS_FMC_LANE_ARENA : NS_FMC_LANE_NATIVE,
		                is_write, shadow_published);
	}
	/* Novelty filter: 32 KB direct-mapped, keyed on (page, mutation_generation) so a
	 * verdict cached across an SR/BAT/SDR1 change is invalidated by the same event that
	 * invalidates the classifier's own identity memo.  A key collision only costs a
	 * re-walk; a truncated generation only costs a re-walk after 2^32 mutations. */
	const uint32_t page = ea & 0xfffff000u;
	const uint32_t key  = (page >> 12) + 1u;
	const unsigned idx  = (page >> 12) & (NS_FMC_TAGS - 1u);
	const uint64_t gen  = pml_live_get_mutation_generation();
	if (s_fmc_tag_key[idx] == key && s_fmc_tag_gen[idx] == (uint32_t)gen)
		return;
	++s_fmc_novel;
	/* Hard budget.  The one design parameter that was NOT checked is how often
	 * mutation_generation bumps; if it bumps per PTE edit the filter degenerates and
	 * this latch stops the instrument from becoming the experiment (#1608: host load
	 * changes the guest outcome). */
	if (s_fmc_walks >= s_fmc_budget) {
		s_fmc_budget_exhausted = 1;
		++s_fmc_skipped_budget;
		return;
	}
	/* pml_live_consult_ea()'s contract requires this gate; asked here rather than at
	 * gate-init so the census never resolves the frontier gate earlier than the
	 * emulator would have. */
	if (!PagedMmuEnabled()) { ++s_fmc_skipped_pml_off; return; }
	/* With no hash-table base there is no architectural answer to cross against, so a
	 * walk would manufacture BOTH-BLIND for every page.  Counted, not classified. */
	if (pml_live_get_sdr1() == 0) { ++s_fmc_skipped_no_sdr1; return; }
	if (__builtin_expect(!s_fmc_arch_dumped, 0))
		ns_fmc_dump_arch_state();
	if (__builtin_expect(!s_fmc_calibrated, 0))
		ns_fmc_calibrate(page);
	if (__builtin_expect(!s_fmc_selftest_done, 0) ||
	    (s_fmc_selftest_class != NS_FMC_BLIND_REMAP &&
	     s_fmc_now_ms >= s_fmc_selftest_ms + NS_FMC_SELFTEST_RETRY_MS))
		ns_fmc_selftest();
	++s_fmc_walks;
	uint32_t consult = 0, arch_pa = 0;
	int arch_ok = 0;
	const int klass = ns_fmc_classify(page, &consult, &arch_pa, &arch_ok);
	s_fmc_tag_key[idx] = key;
	s_fmc_tag_gen[idx] = (uint32_t)gen;
	++s_fmc_classified;
	++s_fmc_class[klass];
	if (arch_ok) {
		++s_fmc_arch_ok;
		++s_fmc_route[ns_fmc_route_of(page)];
	}
	if (arena_dr1)
		++s_fmc_class_arena_dr1[klass];
	/* "Served flat" uses [REALM-SPLIT]'s own definition so the two receipts cannot
	 * drift apart in what the word means. */
	if (realm == VM_DATA_EMU_DIRECT || realm == VM_DATA_LOGICAL_DIRECT ||
	    realm == VM_DATA_NATMEM_DIRECT)
		++s_fmc_class_flat[klass];
	if (!ns_fmc_class_is_interesting(klass))
		return;
	if (s_fmc_rows_n >= s_fmc_row_cap) { ++s_fmc_rows_overflow; return; }
	NsFmcRow &r = s_fmc_rows[s_fmc_rows_n++];
	r.t_ms = s_fmc_now_ms; r.gen = gen;
	r.page = page; r.ea = ea; r.pc = instruction_pc; r.consult = consult;
	r.arch_pa = arch_pa; r.msr = msr; r.width = width;
	r.klass = (uint8_t)klass; r.arena_dr1 = arena_dr1 ? 1u : 0u;
	r.arch_ok = (uint8_t)arch_ok;
	r.realm = (uint8_t)((unsigned)realm < (unsigned)NS_VM_DATA_REALM_KINDS
	                    ? (unsigned)realm : (unsigned)NS_VM_DATA_REALM_KINDS);
}

/* `realm` BY VALUE, `void` return: the observer cannot alter the serving decision. */
static inline void ns_flatmap_census_note(uint32 instruction_pc, uint32 ea, uint32 width,
                                          uint32 msr, VmDataRealmKind realm, bool arena_dr1,
                                          bool arena_ctx, bool is_write, bool shadow_published)
{
	if (__builtin_expect(s_fmc_armed == 0, 1))
		return;
	ns_flatmap_census_walk(instruction_pc, ea, width, msr, realm, arena_dr1,
	                       arena_ctx, is_write, shadow_published);
}

/* The unadmitted interpreter path (see NS_FMC_LANE_UNADMITTED).  EFF tally only: the
 * six classes and their rows stay scoped to admitted accesses, as #1749 defined them.
 * Out of line so the OFF cost at the early return stays one load and one branch. */
static void ns_flatmap_census_unadmitted_walk(uint32 instruction_pc, uint32 ea, uint32 msr,
                                              bool is_write)
{
	ns_fmc_register_once();
	if ((++s_fmc_seen & 0xfffu) == 0) {
		s_fmc_now_ms = ns_dsi_band_now_ms();
		s_fmc_eff_epoch = (uint32_t)(s_fmc_now_ms / (s_fmc_eff_epoch_ms ? s_fmc_eff_epoch_ms : 1u));
	}
	/* #1621 S0 lane controls: the split view also needs the unadmitted interpreter
	 * accesses -- on a VM-off arm they are nearly all of the interpreter's DR=1
	 * traffic, and #1988 fed only admitted ones.  An unadmitted access is served by
	 * ppc_data_shadow_address's routes or its NULL fallback (vm_read_memory_N ->
	 * NATMEM + pml_live_consult_ea), so it is filed under interp-natmem, whose view
	 * is exactly that consult route.  NOT modelled: the [0,0x3000) EMU low-memory
	 * and arena EMU routes, whose frames equal NATMEM's under the default
	 * NS_M18_LOWMEM_COHERENT (the NATMEM_EMU mirror shares storage there). */
	/* #1621 S1a: an unadmitted DR=1 low access takes the S1 alias (interp-emu's
	 * view), not the flat consult route, and is not flat for the EFF tally. */
	const bool s1_alias = ns_s1_low_armed != 0 && ea < s1::LOW_END && (msr & s1::MSR_DR) != 0;
	if (s_fl_groups)
		ns_fl_interp_note(ea, msr, s1_alias ? VM_DATA_EMU_DIRECT : VM_DATA_NATMEM_DIRECT, is_write);
	if (s_fmc_now_ms < s_fmc_open_ms)
		return;
	if (s_fmc_close_ms != 0 && s_fmc_now_ms >= s_fmc_close_ms)
		return;
	ns_fmc_eff_note(instruction_pc, ea, msr, !s1_alias, NS_FMC_LANE_UNADMITTED, is_write, false);
}
static inline void ns_flatmap_census_unadmitted(uint32 instruction_pc, uint32 ea, uint32 msr,
                                                bool is_write)
{
	if (__builtin_expect(s_fmc_armed == 0, 1))
		return;
	ns_flatmap_census_unadmitted_walk(instruction_pc, ea, msr, is_write);
}

/* ALL FIVE controls are read HERE, exactly once, at static init -- never on the hot
 * path (#1634).  Declaration order matters: s_fmc_arm above is constructed first, so
 * request() below reaches a live object. */
static uint64_t ns_fmc_env_u64(const char *name, uint64_t fallback)
{
	const char *v = getenv(name);
	if (!v || !*v)
		return fallback;
	char *end = 0;
	const unsigned long long n = strtoull(v, &end, 0);
	return (end && *end == '\0') ? (uint64_t)n : fallback;
}

namespace {
struct NsFlatmapCensusEnvInit {
	NsFlatmapCensusEnvInit()
	{
		const char *want = getenv("NS_M18_FLATMAP_CENSUS");
		const bool requested = want && strcmp(want, "1") == 0;
		s_fmc_arm.request(requested);
		if (!requested) {
			s_fmc_arm.emit(stderr);
			return;
		}
		s_fmc_armed = 1;
		s_fmc_open_ms  = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_OPEN_MS", s_fmc_open_ms);
		s_fmc_close_ms = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_CLOSE_MS", 0);
		s_fmc_budget   = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_BUDGET", s_fmc_budget);
		const uint64_t rows = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_ROWS", NS_FMC_ROW_MAX);
		s_fmc_row_cap = (unsigned)(rows > NS_FMC_ROW_MAX ? NS_FMC_ROW_MAX : rows);
		s_fmc_eff_epoch_ms = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_EPOCH_MS", s_fmc_eff_epoch_ms);
		if (!s_fmc_eff_epoch_ms) s_fmc_eff_epoch_ms = 1;
		s_fmc_eff_budget = ns_fmc_env_u64("NS_M18_FLATMAP_CENSUS_EFF_BUDGET", s_fmc_eff_budget);
		/* #1621 S0 sub-gate: which extra lanes (see the NS_M18_FLATMAP_CENSUS_LANES
		 * block).  Read here, once, with the parent gate; never on a hot path. */
		ns_fl_arm(getenv("NS_M18_FLATMAP_CENSUS_LANES"));
		/* Printed from the constructor so that a run which is armed but never reaches
		 * the hook still shows the REQUEST.  The absence of a later [FLATMAP-CENSUS]
		 * ARMED line then reads as "the hook was never reached", which is a different
		 * fact from a zero. */
		fprintf(stderr, "[FLATMAP-CENSUS] REQUESTED open_ms=%llu close_ms=%llu "
		        "budget=%llu rows=%u (env read once, at static init)\n",
		        (unsigned long long)s_fmc_open_ms, (unsigned long long)s_fmc_close_ms,
		        (unsigned long long)s_fmc_budget, s_fmc_row_cap);
		fflush(stderr);
	}
} s_fmc_env_init;
}  /* namespace */

/* ---- #1621 Option 1: NS_MEMRETRY_TOKEN_ROUTE (DEFAULT ON since #1883; =0 opts out) --------
 * Contract, precedence and limits: ns_memretry_token.h.  This block owns the process state
 * (one token, counters), the arming/refusal, the interpreter classifier hook, the canonical
 * outcome hooks, the arena-resume hook (ppc-cpu.cpp), and the [MEMRETRY-TOKEN] report.
 *
 * Two modes, deliberately separate:
 *  - TRACK (ns_mrt_track_flag): set when the gate is armed OR the bank0 floor is armed
 *    (ns_apr_floor_effective; both default ON since #1883).  The token is
 *    set and cleared and every disposition is counted, but NOTHING is routed.  This is the
 *    control arm's receipt: "band DSIs resume at pc+4 with 0 completions" is read from it.
 *  - ROUTE (ns_mrt_armed_flag): NS_MEMRETRY_TOKEN_ROUTE on (unset or =1; ns_mrt_arm_decide).
 *    Adds the routing decision and the unbacked-EA conversion.  Routing still needs a live
 *    token, and a token is only set by a DSI delivered for an arena-PC operand after the
 *    NewWorld VM shadow publish, so on VM-off/OldWorld/paravirtual it never routes.
 * Cost when neither: one byte test per interpreted arena instruction (token never goes live)
 * and one byte test per canonical outcome.  Counters are plain totals (CPU thread only). */
#include "ns_fault_handoff.h"
#include "ns_memretry_token.h"
extern "C" uint64_t ns_mrt_ijit_counts[NS_MRT_IJIT_SLOTS] __attribute__((weak));
extern "C" { uint8_t ns_mrt_armed_flag = 0; uint8_t ns_mrt_track_flag = 0; NsMrtToken ns_mrt_token = {}; }
static bool s_mrt_resolved, s_mrt_registered;
static const char *s_mrt_source = "unresolved";   /* #1883: default|env|default-unrecognised-env */
enum { NS_MRT_REGION_BELOW_FLOOR = 0, NS_MRT_REGION_BAND = 1, NS_MRT_REGION_PAST_RAM = 2, NS_MRT_REGIONS = 3 };
static const char *const kMrtRegion[NS_MRT_REGIONS] = { "below_floor", "band", "past_ram" };
static uint64_t s_mrt_set[NS_MRT_SET_KINDS];
static uint64_t s_mrt_set_region[NS_MRT_REGIONS];
static uint64_t s_mrt_resume[NS_MRT_REGIONS][NS_MRT_RESUME_KINDS];
static uint64_t s_mrt_decision[NS_MRT_DECISIONS];
static uint64_t s_mrt_arena_dsi[NS_MRT_REGIONS], s_mrt_arena_completed[NS_MRT_REGIONS];
static uint64_t s_mrt_leaf_dsi_total, s_mrt_leaf_dsi_handler_ovf;
static uint32_t s_mrt_leaf_dsi_handler[8]; static uint64_t s_mrt_leaf_dsi_handler_n[8];
/* Outcome of a matched (routed or already-slow) interpreter access: [0]=routed [1]=already slow. */
static uint64_t s_mrt_out_completed[2], s_mrt_out_dsi[2], s_mrt_orphan_mismatch, s_mrt_orphan_superseded;
static bool s_mrt_pending; static uint8_t s_mrt_pending_kind; static uint32_t s_mrt_pending_pc, s_mrt_pending_ea;
static uint32_t s_mrt_nested_handler[8]; static uint64_t s_mrt_nested_handler_n[8], s_mrt_nested_handler_ovf;
static uint32_t s_mrt_routed_page[16]; static uint64_t s_mrt_routed_page_n[16], s_mrt_routed_page_ovf;
static uint32_t s_mrt_routed_pc[16]; static uint64_t s_mrt_routed_pc_n[16], s_mrt_routed_pc_ovf;
static uint32_t s_mrt_unmatched_page[8]; static uint64_t s_mrt_unmatched_page_n[8], s_mrt_unmatched_page_ovf;
static uint32_t s_mrt_resume_other_pc[8]; static uint64_t s_mrt_resume_other_pc_n[8], s_mrt_resume_other_pc_ovf;
static uint64_t s_mrt_unbacked_converted, s_mrt_unbacked_offered;
static uint64_t s_mrt_vec_total, s_mrt_vec_n[64], s_mrt_vec_other, s_mrt_buserr_p420, s_mrt_buserr_other;
static uint64_t s_mrt_first_route_ms, s_mrt_first_set_ms;
struct NsMrtRec { uint64_t ms; uint32_t pc, ea, dar, dsisr, handler, aux; };
static NsMrtRec s_mrt_first_set[8], s_mrt_first_routed[8], s_mrt_first_nested[8], s_mrt_first_expired[8],
	s_mrt_first_unbacked[8], s_mrt_first_resume[8];
static uint64_t s_mrt_resume_total;

static void ns_mrt_hist(uint32_t *k, uint64_t *n, unsigned cap, uint64_t *ovf, uint32_t key)
{
	for (unsigned i = 0; i < cap; ++i) {
		if (n[i] && k[i] == key) { ++n[i]; return; }
		if (!n[i]) { k[i] = key; n[i] = 1; return; }
	}
	++*ovf;
}
static unsigned ns_mrt_region(uint32_t addr)
{
	if ((uint64_t)addr >= (uint64_t)RAMBase + RAMSize) return NS_MRT_REGION_PAST_RAM;
	if (s_apr_floor_latched != 0 && addr >= s_apr_floor_latched) return NS_MRT_REGION_BAND;
	return NS_MRT_REGION_BELOW_FLOOR;
}

/* DSI delivery sites (loadstore and PPC_CANONICAL_DR1_REQUIRE_COMPLETED).  fault_pc is still the
 * faulting instruction's PC here; width is the access width at that site. */
static void ns_mrt_dsi_slow(uint32_t fault_pc, uint32_t access_ea, uint32_t width, uint32_t msr,
                            uint32_t dar, uint32_t dsisr, uint32_t handler) __attribute__((noinline));
static void ns_mrt_dsi_slow(uint32_t fault_pc, uint32_t access_ea, uint32_t width, uint32_t msr,
                            uint32_t dar, uint32_t dsisr, uint32_t handler)
{
	const uint64_t now = ns_dsi_band_now_ms();
	if (ns_mrt_arena_pc(fault_pc)) ++s_mrt_arena_dsi[ns_mrt_region(dar)];
	if (ns_mrt_leaf_pc(fault_pc)) {
		++s_mrt_leaf_dsi_total;
		ns_mrt_hist(s_mrt_leaf_dsi_handler, s_mrt_leaf_dsi_handler_n, 8, &s_mrt_leaf_dsi_handler_ovf, handler);
	}
	if (s_mrt_pending) {
		s_mrt_pending = false;
		if (fault_pc != s_mrt_pending_pc || access_ea != s_mrt_pending_ea) {
			++s_mrt_orphan_mismatch;
		} else {
			const unsigned k = s_mrt_pending_kind;
			const uint64_t n = s_mrt_out_dsi[0] + s_mrt_out_dsi[1];
			++s_mrt_out_dsi[k];
			ns_mrt_hist(s_mrt_nested_handler, s_mrt_nested_handler_n, 8, &s_mrt_nested_handler_ovf, handler);
			if (n < 8) {
				s_mrt_first_nested[n] = NsMrtRec{now, fault_pc, access_ea, dar, dsisr, handler, k};
				if (n == 0) {
					fprintf(stderr, "[MEMRETRY-TOKEN] first nested DSI on a matched leaf access pc=%08x "
					        "ea=%08x dar=%08x dsisr=%08x handler=%08x %s t_ms=%llu\n", fault_pc, access_ea,
					        dar, dsisr, handler, k ? "already_slow" : "routed", (unsigned long long)now);
					fflush(stderr);
				}
			}
		}
	}
	const NsMrtSet set = ns_mrt_on_dsi(&ns_mrt_token, fault_pc, msr, width, dar, now);
	++s_mrt_set[set];
	if (set == NS_MRT_SET_NEW || set == NS_MRT_SET_SUPERSEDED) {
		const uint64_t n = s_mrt_set[NS_MRT_SET_NEW] + s_mrt_set[NS_MRT_SET_SUPERSEDED];
		++s_mrt_set_region[ns_mrt_region(dar)];
		if (n <= 8) s_mrt_first_set[n - 1] = NsMrtRec{now, fault_pc, access_ea, dar, dsisr, handler, width};
		if (n == 1) {
			s_mrt_first_set_ms = now;
			fprintf(stderr, "[MEMRETRY-TOKEN] first token set pc=%08x dar=%08x w=%u handler=%08x region=%s "
			        "routing=%s t_ms=%llu\n", fault_pc, dar, width, handler, kMrtRegion[ns_mrt_region(dar)],
			        ns_mrt_armed_flag ? "ON" : "OFF(track only)", (unsigned long long)now);
			fflush(stderr);
		}
	}
}
static inline void ns_mrt_dsi_note(uint32_t fault_pc, uint32_t access_ea, uint32_t width, uint32_t msr,
                                   uint32_t dar, uint32_t dsisr, uint32_t handler)
{
	if (__builtin_expect(ns_mrt_track_flag != 0, 0))
		ns_mrt_dsi_slow(fault_pc, access_ea, width, msr, dar, dsisr, handler);
}

/* Canonical completion sites. */
static void ns_mrt_completed_slow(uint32_t pc, uint32_t ea) __attribute__((noinline));
static void ns_mrt_completed_slow(uint32_t pc, uint32_t ea)
{
	if (ns_mrt_arena_pc(pc)) ++s_mrt_arena_completed[ns_mrt_region(ea)];
	if (!s_mrt_pending) return;
	s_mrt_pending = false;
	if (pc != s_mrt_pending_pc || ea != s_mrt_pending_ea) { ++s_mrt_orphan_mismatch; return; }
	++s_mrt_out_completed[s_mrt_pending_kind];
}
static inline void ns_mrt_completed_note(uint32_t pc, uint32_t ea)
{
	if (__builtin_expect(ns_mrt_track_flag != 0, 0))
		ns_mrt_completed_slow(pc, ea);
}

/* ppc-cpu.cpp, interpreted arena instruction with a live token: the token's scope ends here. */
extern "C" void ns_mrt_arena_resume(uint32_t pc)
{
	const NsMrtToken before = ns_mrt_token;
	const NsMrtResume r = ns_mrt_on_arena_insn(&ns_mrt_token, pc);
	if (r == NS_MRT_RESUME_NONE) return;
	++s_mrt_resume[ns_mrt_region(before.dar)][r];
	if (r == NS_MRT_RESUME_OTHER_PC)
		ns_mrt_hist(s_mrt_resume_other_pc, s_mrt_resume_other_pc_n, 8, &s_mrt_resume_other_pc_ovf, pc);
	if (s_mrt_resume_total++ < 8)
		s_mrt_first_resume[s_mrt_resume_total - 1] =
			NsMrtRec{ns_dsi_band_now_ms(), before.fault_pc, before.page, before.dar, 0, pc, (uint32_t)r};
}

/* ppc-cpu.cpp, interpreted arena 6806d7e0 (68k exception dispatch, frame complete): r7 = VBR offset,
 * r24 = target.  Same reading as mini-M3 / M3-band.  Another lane's dispatch is NOT counted. */
extern "C" void ns_mrt_vec_dispatch(const powerpc_registers *r)
{
	const uint32_t vecoff = r->gpr[7], target = r->gpr[24];
	const bool p420 = vecoff == 8u && RAMBaseHost && target >= 0x4448u &&
		(uint64_t)target + 12u <= RAMSize && ns_handoff_p420_sig_ok(RAMBaseHost + target);
	++s_mrt_vec_total;
	if ((vecoff & 3u) == 0 && vecoff / 4u < 64u) ++s_mrt_vec_n[vecoff / 4u]; else ++s_mrt_vec_other;
	if (vecoff == 8u) { if (p420) ++s_mrt_buserr_p420; else ++s_mrt_buserr_other; }
}

/* Interpreter classifier hook; the caller has tested ns_mrt_armed_flag and the leaf PC range.
 * Returns the (possibly changed) verdict.  A matched access (routed or already slow) is recorded
 * as pending, for its outcome and for the unbacked conversion in execute_loadstore. */
static VmDataRealmKind ns_mrt_apply_interp(VmDataRealmKind realm, uint32_t pc, uint32_t msr, uint32_t ea,
                                           uint32_t width, bool shadow_published) __attribute__((noinline));
static VmDataRealmKind ns_mrt_apply_interp(VmDataRealmKind realm, uint32_t pc, uint32_t msr, uint32_t ea,
                                           uint32_t width, bool shadow_published)
{
	NsMrtQuery q = {};
	q.armed = true; q.shadow_published = shadow_published;
	q.pc = pc; q.msr = msr; q.ea = ea; q.width = width;
	q.verdict = realm == VM_DATA_NATMEM_DIRECT ? NS_MRT_VERDICT_NATMEM_DIRECT
		: realm == VM_DATA_CANONICAL_SLOW ? NS_MRT_VERDICT_CANONICAL_SLOW : NS_MRT_VERDICT_OTHER;
	if (!ns_mrt_candidate(&q)) return realm;
	if (ns_mrt_token.live) {
		/* Only computed while a token is live: the live-DBAT and EDP tests are the precedence
		 * terms, and the clock is the bounded fallback. */
		q.now_ms = ns_dsi_band_now_ms();
		q.dbat_covered = pml_live_span_dbat_translate(ea, width, msr, NULL) != 0;
		q.edp_redirect = ns_edp_redirect_offset(ea, width) != -1;
	}
	const NsMrtToken before = ns_mrt_token;
	const NsMrtDecision d = ns_mrt_decide(&ns_mrt_token, &q);
	ns_mrt_apply(&ns_mrt_token, d);
	++s_mrt_decision[d];
	if (d == NS_MRT_EXPIRED) {
		const uint64_t n = s_mrt_decision[NS_MRT_EXPIRED];
		if (n <= 8) s_mrt_first_expired[n - 1] = NsMrtRec{q.now_ms, pc, ea, before.dar, 0, before.fault_pc, before.routes};
		return realm;
	}
	if (d == NS_MRT_UNMATCHED)
		ns_mrt_hist(s_mrt_unmatched_page, s_mrt_unmatched_page_n, 8, &s_mrt_unmatched_page_ovf, ea & ~0xfffu);
	if (!ns_mrt_matched(d)) return realm;
	if (s_mrt_pending) ++s_mrt_orphan_superseded;
	s_mrt_pending = true; s_mrt_pending_pc = pc; s_mrt_pending_ea = ea;
	s_mrt_pending_kind = d == NS_MRT_ROUTE ? 0 : 1;
	if (d != NS_MRT_ROUTE) return realm;
	ns_mrt_hist(s_mrt_routed_page, s_mrt_routed_page_n, 16, &s_mrt_routed_page_ovf, ea & ~0xfffu);
	ns_mrt_hist(s_mrt_routed_pc, s_mrt_routed_pc_n, 16, &s_mrt_routed_pc_ovf, pc);
	const uint64_t n = s_mrt_decision[NS_MRT_ROUTE];
	if (n <= 8) s_mrt_first_routed[n - 1] = NsMrtRec{q.now_ms, pc, ea, before.dar, 0, before.fault_pc, width};
	if (n == 1) {
		s_mrt_first_route_ms = q.now_ms;
		fprintf(stderr, "[MEMRETRY-TOKEN] first routed leaf access pc=%08x ea=%08x w=%u token{dar=%08x "
		        "fault_pc=%08x age_ms=%llu} t_ms=%llu\n", pc, ea, width, before.dar, before.fault_pc,
		        (unsigned long long)(q.now_ms - before.set_ms), (unsigned long long)q.now_ms);
		fflush(stderr);
	}
	return VM_DATA_CANONICAL_SLOW;
}

/* execute_loadstore: may this canonical transaction convert BackingUnsupported into a DSI?
 * Only the access the classifier just matched (same pc and EA, still pending). */
static inline bool ns_mrt_unbacked_may_convert(uint32_t pc, uint32_t ea)
{
	return __builtin_expect(ns_mrt_armed_flag != 0, 0) && s_mrt_pending &&
	       s_mrt_pending_pc == pc && s_mrt_pending_ea == ea;
}
static void ns_mrt_note_unbacked(uint32_t pc, uint32_t ea, uint32_t width, uint32_t handler, bool converted)
{
	++s_mrt_unbacked_offered;
	if (!converted) return;
	const uint64_t n = s_mrt_unbacked_converted++;
	if (n < 8) s_mrt_first_unbacked[n] = NsMrtRec{ns_dsi_band_now_ms(), pc, ea, ea, 0x40000000u, handler, width};
	if (n == 0) {
		fprintf(stderr, "[MEMRETRY-TOKEN] first unbacked leaf retry delivered as a DSI (BackingUnsupported "
		        "-> translation miss) pc=%08x ea=%08x w=%u handler=%08x\n", pc, ea, width, handler);
		fflush(stderr);
	}
}

static void ns_mrt_report(void)
{
	const bool ijl = &ns_mrt_ijit_counts != NULL;
	const bool armed = ns_mrt_armed_flag != 0;
	uint64_t cleared = 0, pc4 = 0;
	for (unsigned g = 0; g < NS_MRT_REGIONS; ++g)
		for (unsigned k = 1; k < NS_MRT_RESUME_KINDS; ++k) {
			cleared += s_mrt_resume[g][k];
			if (k == NS_MRT_RESUME_PC_PLUS4) pc4 += s_mrt_resume[g][k];
		}
	uint64_t matched = 0;
	for (unsigned d = NS_MRT_MATCHED_ALREADY_SLOW; d < NS_MRT_DECISIONS; ++d) matched += s_mrt_decision[d];
	fprintf(stderr, "[MEMRETRY-TOKEN] SUMMARY armed=%d track=%d source=%s floor_latched=%08x "
	        "tokens{set=%llu new=%llu superseded=%llu cleared_on_arena_resume=%llu expired=%llu live_at_exit=%d "
	        "ignored{not_arena=%llu dr0=%llu width=%llu}} "
	        "leaf{no_token=%llu unmatched=%llu straddle=%llu excluded_dbat=%llu excluded_edp=%llu matched=%llu "
	        "routed=%llu matched_already_slow=%llu matched_other_realm=%llu} "
	        "outcome{routed{completed=%llu nested_dsi=%llu} already_slow{completed=%llu nested_dsi=%llu} "
	        "orphan_mismatch=%llu orphan_superseded=%llu pending_at_exit=%d} "
	        "pc+4_resumes=%llu unbacked{offered=%llu converted_to_dsi=%llu} "
	        "bus_error_off8{p420_sig=%llu other=%llu} "
	        "ijit{routed=%llu unmatched=%llu no_token=%llu linked=%d} first_ms{set=%llu route=%llu}%s\n",
	        armed ? 1 : 0, ns_mrt_track_flag ? 1 : 0, s_mrt_source, s_apr_floor_latched,
	        (unsigned long long)(s_mrt_set[NS_MRT_SET_NEW] + s_mrt_set[NS_MRT_SET_SUPERSEDED]),
	        (unsigned long long)s_mrt_set[NS_MRT_SET_NEW], (unsigned long long)s_mrt_set[NS_MRT_SET_SUPERSEDED],
	        (unsigned long long)cleared, (unsigned long long)s_mrt_decision[NS_MRT_EXPIRED],
	        ns_mrt_token.live ? 1 : 0,
	        (unsigned long long)s_mrt_set[NS_MRT_SET_IGNORED_NOT_ARENA],
	        (unsigned long long)s_mrt_set[NS_MRT_SET_IGNORED_DR0],
	        (unsigned long long)s_mrt_set[NS_MRT_SET_IGNORED_WIDTH],
	        (unsigned long long)s_mrt_decision[NS_MRT_NO_TOKEN], (unsigned long long)s_mrt_decision[NS_MRT_UNMATCHED],
	        (unsigned long long)s_mrt_decision[NS_MRT_STRADDLE], (unsigned long long)s_mrt_decision[NS_MRT_EXCLUDED_DBAT],
	        (unsigned long long)s_mrt_decision[NS_MRT_EXCLUDED_EDP], (unsigned long long)matched,
	        (unsigned long long)s_mrt_decision[NS_MRT_ROUTE],
	        (unsigned long long)s_mrt_decision[NS_MRT_MATCHED_ALREADY_SLOW],
	        (unsigned long long)s_mrt_decision[NS_MRT_MATCHED_OTHER_REALM],
	        (unsigned long long)s_mrt_out_completed[0], (unsigned long long)s_mrt_out_dsi[0],
	        (unsigned long long)s_mrt_out_completed[1], (unsigned long long)s_mrt_out_dsi[1],
	        (unsigned long long)s_mrt_orphan_mismatch, (unsigned long long)s_mrt_orphan_superseded,
	        s_mrt_pending ? 1 : 0, (unsigned long long)pc4,
	        (unsigned long long)s_mrt_unbacked_offered, (unsigned long long)s_mrt_unbacked_converted,
	        (unsigned long long)s_mrt_buserr_p420, (unsigned long long)s_mrt_buserr_other,
	        (unsigned long long)(ijl ? ns_mrt_ijit_counts[NS_MRT_ROUTE] : 0),
	        (unsigned long long)(ijl ? ns_mrt_ijit_counts[NS_MRT_UNMATCHED] : 0),
	        (unsigned long long)(ijl ? ns_mrt_ijit_counts[NS_MRT_NO_TOKEN] : 0), ijl ? 1 : 0,
	        (unsigned long long)s_mrt_first_set_ms, (unsigned long long)s_mrt_first_route_ms,
	        armed ? " (ijit counts overlap interp counts; not additive)"
	              : " (routing off: leaf/outcome/unbacked counters are 0 by construction, not measured)");
	fprintf(stderr, "[MEMRETRY-TOKEN] BOTH-ARMS arena_dsi_by_dar_region{below_floor=%llu band=%llu past_ram=%llu} "
	        "arena_canonical_completed_by_ea_region{below_floor=%llu band=%llu past_ram=%llu} "
	        "tokens_set_by_region{below_floor=%llu band=%llu past_ram=%llu}\n",
	        (unsigned long long)s_mrt_arena_dsi[0], (unsigned long long)s_mrt_arena_dsi[1], (unsigned long long)s_mrt_arena_dsi[2],
	        (unsigned long long)s_mrt_arena_completed[0], (unsigned long long)s_mrt_arena_completed[1],
	        (unsigned long long)s_mrt_arena_completed[2],
	        (unsigned long long)s_mrt_set_region[0], (unsigned long long)s_mrt_set_region[1], (unsigned long long)s_mrt_set_region[2]);
	for (unsigned g = 0; g < NS_MRT_REGIONS; ++g)
		fprintf(stderr, "[MEMRETRY-TOKEN] BOTH-ARMS resume{token_region=%s same_pc=%llu pc+4=%llu other_pc=%llu}\n",
		        kMrtRegion[g], (unsigned long long)s_mrt_resume[g][NS_MRT_RESUME_SAME_PC],
		        (unsigned long long)s_mrt_resume[g][NS_MRT_RESUME_PC_PLUS4],
		        (unsigned long long)s_mrt_resume[g][NS_MRT_RESUME_OTHER_PC]);
	fprintf(stderr, "[MEMRETRY-TOKEN] BOTH-ARMS resume_other_pc_hist(overflow=%llu):", (unsigned long long)s_mrt_resume_other_pc_ovf);
	for (unsigned i = 0; i < 8 && s_mrt_resume_other_pc_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_resume_other_pc[i], (unsigned long long)s_mrt_resume_other_pc_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] BOTH-ARMS leaf_pc_dsi{total=%llu} handler_hist(overflow=%llu):",
	        (unsigned long long)s_mrt_leaf_dsi_total, (unsigned long long)s_mrt_leaf_dsi_handler_ovf);
	for (unsigned i = 0; i < 8 && s_mrt_leaf_dsi_handler_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_leaf_dsi_handler[i], (unsigned long long)s_mrt_leaf_dsi_handler_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] BOTH-ARMS vec_dispatch_6806d7e0{total=%llu bus_error_off8{p420_sig=%llu other=%llu} "
	        "other_off=%llu}%s:", (unsigned long long)s_mrt_vec_total, (unsigned long long)s_mrt_buserr_p420,
	        (unsigned long long)s_mrt_buserr_other, (unsigned long long)s_mrt_vec_other,
	        s_mrt_vec_total ? "" : " NON-MEASUREMENT(interpreted-arena hook saw no dispatch)");
	for (unsigned i = 0; i < 64; ++i)
		if (s_mrt_vec_n[i]) fprintf(stderr, " off%02x:%llu", i * 4, (unsigned long long)s_mrt_vec_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] nested_dsi_handler_hist(overflow=%llu):", (unsigned long long)s_mrt_nested_handler_ovf);
	for (unsigned i = 0; i < 8 && s_mrt_nested_handler_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_nested_handler[i], (unsigned long long)s_mrt_nested_handler_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] routed_page_hist(top16, overflow=%llu):", (unsigned long long)s_mrt_routed_page_ovf);
	for (unsigned i = 0; i < 16 && s_mrt_routed_page_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_routed_page[i], (unsigned long long)s_mrt_routed_page_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] routed_pc_hist(top16, overflow=%llu):", (unsigned long long)s_mrt_routed_pc_ovf);
	for (unsigned i = 0; i < 16 && s_mrt_routed_pc_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_routed_pc[i], (unsigned long long)s_mrt_routed_pc_n[i]);
	fprintf(stderr, "\n[MEMRETRY-TOKEN] unmatched_page_hist(top8, overflow=%llu):", (unsigned long long)s_mrt_unmatched_page_ovf);
	for (unsigned i = 0; i < 8 && s_mrt_unmatched_page_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_mrt_unmatched_page[i], (unsigned long long)s_mrt_unmatched_page_n[i]);
	fprintf(stderr, "\n");
	const uint64_t nset = s_mrt_set[NS_MRT_SET_NEW] + s_mrt_set[NS_MRT_SET_SUPERSEDED];
	for (unsigned i = 0; i < 8 && i < nset; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] set#%u pc=%08x ea=%08x dar=%08x w=%u handler=%08x t_ms=%llu\n", i,
		        s_mrt_first_set[i].pc, s_mrt_first_set[i].ea, s_mrt_first_set[i].dar, s_mrt_first_set[i].aux,
		        s_mrt_first_set[i].handler, (unsigned long long)s_mrt_first_set[i].ms);
	for (unsigned i = 0; i < 8 && i < s_mrt_resume_total; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] resume#%u token{fault_pc=%08x dar=%08x} arena_pc=%08x kind=%s t_ms=%llu\n", i,
		        s_mrt_first_resume[i].pc, s_mrt_first_resume[i].dar, s_mrt_first_resume[i].handler,
		        s_mrt_first_resume[i].aux == NS_MRT_RESUME_SAME_PC ? "same_pc"
		        : s_mrt_first_resume[i].aux == NS_MRT_RESUME_PC_PLUS4 ? "pc+4" : "other_pc",
		        (unsigned long long)s_mrt_first_resume[i].ms);
	for (unsigned i = 0; i < 8 && i < s_mrt_decision[NS_MRT_ROUTE]; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] routed#%u pc=%08x ea=%08x w=%u token{dar=%08x fault_pc=%08x} t_ms=%llu\n", i,
		        s_mrt_first_routed[i].pc, s_mrt_first_routed[i].ea, s_mrt_first_routed[i].aux,
		        s_mrt_first_routed[i].dar, s_mrt_first_routed[i].handler, (unsigned long long)s_mrt_first_routed[i].ms);
	for (unsigned i = 0; i < 8 && i < s_mrt_out_dsi[0] + s_mrt_out_dsi[1]; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] nested_dsi#%u pc=%08x ea=%08x dar=%08x dsisr=%08x handler=%08x %s t_ms=%llu\n", i,
		        s_mrt_first_nested[i].pc, s_mrt_first_nested[i].ea, s_mrt_first_nested[i].dar,
		        s_mrt_first_nested[i].dsisr, s_mrt_first_nested[i].handler,
		        s_mrt_first_nested[i].aux ? "already_slow" : "routed", (unsigned long long)s_mrt_first_nested[i].ms);
	for (unsigned i = 0; i < 8 && i < s_mrt_decision[NS_MRT_EXPIRED]; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] expired#%u leaf_pc=%08x ea=%08x token{dar=%08x fault_pc=%08x routes=%u} t_ms=%llu\n", i,
		        s_mrt_first_expired[i].pc, s_mrt_first_expired[i].ea, s_mrt_first_expired[i].dar,
		        s_mrt_first_expired[i].handler, s_mrt_first_expired[i].aux, (unsigned long long)s_mrt_first_expired[i].ms);
	for (unsigned i = 0; i < 8 && i < s_mrt_unbacked_converted; ++i)
		fprintf(stderr, "[MEMRETRY-TOKEN] unbacked#%u pc=%08x ea=%08x w=%u handler=%08x t_ms=%llu\n", i,
		        s_mrt_first_unbacked[i].pc, s_mrt_first_unbacked[i].ea, s_mrt_first_unbacked[i].aux,
		        s_mrt_first_unbacked[i].handler, (unsigned long long)s_mrt_first_unbacked[i].ms);
	fflush(stderr);
}

/* main_unix.cpp, once, before guest code runs. */
extern "C" void ns_memretry_token_arm_value(const char *v)
{
	if (s_mrt_resolved) return;
	s_mrt_resolved = true;
	/* #1883: the floor is resolved from the raw envs by the same pure rule the lazy
	 * ns_arena_past_ram_fault_armed() uses (ns_apr_floor_effective), so the tracker and the
	 * reroute cannot disagree about whether the band faults. */
	const bool floor_env = ns_apr_floor_effective(getenv("NS_M18_ARENA_PAST_RAM_FAULT"),
	                                              getenv("NS_M18_ARENA_PAST_RAM_FAULT_FLOOR")) != 0;
	const char *mm3 = getenv("NS_MINI_M3"), *band = getenv("NS_M3_BAND");
	const bool conflicting = ns_mrt_conflicting_env(mm3) || ns_mrt_conflicting_env(band);
	const NsMrtArm arm = ns_mrt_arm_decide(v, conflicting, &s_mrt_source);
	if (arm == NS_MRT_ARM_REFUSE) {
		fprintf(stderr, "[MEMRETRY-TOKEN] REFUSED: NS_MEMRETRY_TOKEN_ROUTE=1 with NS_MINI_M3=%s NS_M3_BAND=%s. "
		        "Each routes NK leaf/band accesses off the flat lane by a different rule; one arm, one rule "
		        "(#1621).\n", mm3 ? mm3 : "(unset)", band ? band : "(unset)");
		fflush(stderr);
		exit(2);
	}
	if (arm == NS_MRT_ARM_OFF)
		fprintf(stderr, "[MEMRETRY-TOKEN] NOT-ARMED NS_MEMRETRY_TOKEN_ROUTE=0 (OPT-OUT, retained "
		        "temporarily) source=%s\n", s_mrt_source);
	else if (arm == NS_MRT_ARM_YIELD)
		fprintf(stderr, "[MEMRETRY-TOKEN] NOT-ARMED source=%s: the default yields to NS_MINI_M3=%s "
		        "NS_M3_BAND=%s (one arm, one rule; set NS_MEMRETRY_TOKEN_ROUTE=1 to refuse instead) "
		        "(#1621, #1883)\n", s_mrt_source, mm3 ? mm3 : "(unset)", band ? band : "(unset)");
	const bool want = arm == NS_MRT_ARM_ROUTE;
	if (want) ns_mrt_armed_flag = 1;
	if (want || floor_env) ns_mrt_track_flag = 1;
	if (!ns_mrt_track_flag) return;
	(void)ns_dsi_band_now_ms();
	s_mrt_registered = true;
	NSExitDumpRegisterNamed("memretry_token_report", ns_mrt_report);
	fprintf(stderr, "[MEMRETRY-TOKEN] %s (#1621 Option 1): token=(DAR page, width, time) set when a DSI is "
	        "delivered for an arena-PC DR=1 scalar operand, cleared at the next interpreted arena "
	        "instruction (fallback: age>%ums or >%u routes); %s; leaf PCs=64 [%08x..%08x] (ROM 0x503158f8.., "
	        "v02.27); precedence live DBAT > EDP redirect > token; floor=bank0 env %s; source=%s\n",
	        want ? "ARMED" : "TRACK-ONLY (routing OFF)", (unsigned)NS_MRT_MAX_AGE_MS, (unsigned)NS_MRT_MAX_ROUTES,
	        want ? "leaf DR=1 NATMEM_DIRECT access wholly in the token page -> CANONICAL_SLOW (interp classifier "
	               "+ ijit scalar realm); a matched loadstore retry rejected BackingUnsupported is delivered "
	               "as a translation-miss DSI"
	             : "nothing is routed",
	        (unsigned)NS_MRT_LEAF_LO, (unsigned)NS_MRT_LEAF_HI,
	        floor_env ? "set" : "NOT set (band DSIs will not occur; tokens only for past-RAM DSIs)",
	        s_mrt_source);
	fflush(stderr);
}

/* #1959 NS_LOWMEM_WRITE_OBS hook (default NULL = off; contract in ns_lowmem_write_obs.h).
 * Defined in this translation unit so every binary that compiles the interpreter links it. */
ns_lmwo_hook_fn ns_lmwo_hook_ppc;

#ifdef SHEEPSHAVER
/* #1937/#1959 NS_FP_TBSTORE_WATCH step-3 extension: the register snapshot for a trigger (the
 * recorder does not know powerpc_registers).  Also used by ppc-cpu.cpp's T2 site. */
void ns_fptb_fill_snap(ns_fptb_cpu_snap *s, const powerpc_registers *r)
{
	for (int i = 0; i < 32; ++i) {
		s->gpr[i] = r->gpr[i];
		s->fpr[i] = r->fpr[i].j;
	}
	s->pc = r->pc; s->lr = r->lr; s->ctr = r->ctr; s->cr = r->cr.get(); s->xer = r->xer.get();
	s->msr = r->msr; s->srr0 = r->srr0; s->srr1 = r->srr1; s->dar = r->dar; s->dsisr = r->dsisr;
}

/* T1 at a prepared DSI.  Called before the delivery plan is published, so `r` still holds the
 * faulting instruction's registers; the plan's DAR/DSISR are passed separately.  The snapshot
 * is built only when the T1 predicate matches, so an armed run's ordinary DSI storm (150k+ per
 * boot, #1937 O1) pays one predicate, not a 400-byte copy. */
static void ns_fptb_dsi_trigger(uint32 dar, uint32 dsisr, uint32 fault_pc,
                                const powerpc_registers *r)
{
	if (!ns_fptb_t1_match(fault_pc, dar))
		return;
	ns_fptb_cpu_snap snap;
	ns_fptb_fill_snap(&snap, r);
	snap.pc = fault_pc; snap.dar = dar; snap.dsisr = dsisr;
	ns_fptb_hook_dsi(dar, dsisr, fault_pc, &snap);
}
#endif

/* #2043/#2162 NS_M18_ARENA_UNBACKED_FAULT (DEFAULT ON; literal 0 opts out).
 *
 * WHAT. A post-publish arena DR=1 data operand whose final route is a flat EMU read
 * (VM_DATA_EMU_DIRECT), but whose NATMEM_EMU host page is not mapped readable (or
 * writable, for a store), takes the architectural walk (CANONICAL_SLOW) instead.
 * A translation miss then raises the guest DSI the real machine would raise.
 * WHY (technical). The EMU window mirrors NATMEM over [0, 0x69000000), but nothing
 * backs, for example, [ROM end, arena base). #2043's wild 68k PC (executing a zero-size
 * handle's garbage) fetches from there. On the arena JIT route (#2162) the DR
 * emulator's `lha r27,0(r24)` at r24=0x670c5472 read NATMEM_EMU+ea and the HOST took
 * SIGSEGV (2/6 route-on arms, i2162-rate-20260929). The other 4/6 ended in the guest
 * address/bus-error codes a fault produces. NS_M18_ARENA_PAST_RAM_FAULT covers only
 * [floor, extension end), so this range escaped it.
 * WHY (plain). A wild pointer should crash the Mac, not the emulator.
 * WHY IT CANNOT BREAK A WORKING ACCESS. It fires only when the host page is
 * unmapped or lacks the needed protection, i.e. exactly when the flat read or write
 * would have killed the process. Known-backed ranges (exact RAM, ROM for reads,
 * the arena) skip the probe. A page found mapped is cached as mapped; an unmapped
 * verdict is never cached, so a later mapping is honoured.
 * COVERAGE. Every post-publish arena data access reaches this interpreter path:
 * with a published shadow, the legacy arena JIT bridges every opcode that
 * NsPpcOpcodeHasArchitecturalDataAccess() names (D-form, indexed, atomic, string,
 * vector and cache ops) through the inline interpreter. That is
 * NsPpcLegacyJitArenaHostAliasDataMustDeopt for HOST_ALIAS with #2162's route on,
 * and NsPpcLegacyJitDataMustDeopt for SUBPAGE, the only two shadow modes. So no
 * native legacy-JIT arena data access exists to bypass it. If either predicate
 * narrows, or a third shadow mode is added, this guard must be revisited.
 * WHAT IT DOES NOT COVER. Only EMU_DIRECT
 * verdicts (not NATMEM/LOGICAL flat routes); only DR=1, where a walk is meaningful;
 * only a post-publish arena context. It does not fix #2043's producer: the guest
 * still takes an error, just not the host. A walk that HITS maps the EA to a
 * physical address the canonical transaction then serves under its own checks. */
static int s_arena_unbacked_armed = -1;
static uint64_t s_arena_unbacked_rerouted, s_arena_unbacked_probes;
static void ns_arena_unbacked_report(void)
{
	fprintf(stderr, "[ARENA-UNBACKED-FAULT] armed=%d rerouted=%llu probes=%llu "
	        "(scope: post-publish arena DR=1 EMU_DIRECT operands on an unmapped host page)\n",
	        s_arena_unbacked_armed, (unsigned long long)s_arena_unbacked_rerouted,
	        (unsigned long long)s_arena_unbacked_probes);
}
static inline bool ns_arena_unbacked_armed(void)
{
	if (__builtin_expect(s_arena_unbacked_armed < 0, 0)) {
		const char *e = getenv("NS_M18_ARENA_UNBACKED_FAULT");
		s_arena_unbacked_armed = (e && e[0] == '0') ? 0 : 1;
		fprintf(stderr, "[ARENA-UNBACKED-FAULT] armed=%d (NS_M18_ARENA_UNBACKED_FAULT; "
		        "literal 0 opts out)\n", s_arena_unbacked_armed);
		atexit(ns_arena_unbacked_report);
	}
	return s_arena_unbacked_armed == 1;
}
/* Positive cache of 16 KiB host pages seen mapped with the needed protection.
 * Direct-mapped; a collision just costs another probe. Index 0 means empty. */
enum { NS_EMU_BACKED_SLOTS = 256 };
static uint64_t s_emu_backed_page[NS_EMU_BACKED_SLOTS];
static bool ns_emu_host_page_backed(uint64_t host, bool write)
{
#if defined(__APPLE__)
	const uint64_t page = host & ~UINT64_C(0x3fff);
	const uint64_t tag = (page | (write ? 1u : 0u)) + 1u;
	uint64_t &slot = s_emu_backed_page[(page >> 14) & (NS_EMU_BACKED_SLOTS - 1)];
	if (slot == tag)
		return true;
	++s_arena_unbacked_probes;
	mach_vm_address_t addr = page;
	mach_vm_size_t size = 0;
	vm_region_basic_info_data_64_t info;
	mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t object = MACH_PORT_NULL;
	if (mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
	                   (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS)
		return false;
	if (object != MACH_PORT_NULL)
		mach_port_deallocate(mach_task_self(), object);
	/* mach_vm_region returns the region AT OR AFTER addr: a later region means a hole. */
	if (addr > page || page >= addr + size)
		return false;
	const vm_prot_t need = VM_PROT_READ | (write ? VM_PROT_WRITE : 0);
	if ((info.protection & need) != need)
		return false;
	slot = tag;
	return true;
#else
	(void)host; (void)write;
	return true;   /* no probe available: keep the existing route */
#endif
}
static inline bool ns_emu_span_backed(uint32 ea, uint32 width, bool write)
{
	const uint64_t end = (uint64_t)ea + width;
	/* Known-backed EMU ranges: no probe on the hot path. Exact RAM only: the
	 * 64 KiB slop past RAM may be PROT_NONE (#1603 slop guard), so it is probed. */
	if (end <= (uint64_t)RAMBase + RAMSize && ea >= RAMBase)
		return true;
	if (ea >= ROMBase && end <= (uint64_t)ROMBase + ROM_SIZE && !write)
		return true;
	if (ea >= 0x68000000u && end <= 0x69000000u)
		return true;
	const uint64_t base = ns_m18_natmem_emu_base;
	if (!base)
		return true;   /* no EMU window: nothing to judge, keep the route */
	return ns_emu_host_page_backed(base + ea, write) &&
	       ns_emu_host_page_backed(base + end - 1u, write);
}

// These are the scalar families whose existing canonical request/completion
// bodies preserve byte order, RD/RA and fault PC. Multiple/string/vector/cache
// and reservation operations deliberately cannot acquire scalar chip authority.
static inline bool ppc_native_scalar_opcode(uint32 op)
{
	const uint32 prim = op >> 26;
	if ((prim >= 32 && prim <= 45) || (prim >= 48 && prim <= 55)) return true;
	if (prim != 31) return false;
	switch ((op >> 1) & 1023u) {
	case 23: case 55: case 87: case 119: case 151: case 183:
	case 215: case 247: case 279: case 311: case 343: case 375:
	case 407: case 439: case 534: case 662: case 790: case 918:
	case 535: case 567: case 599: case 631: case 663: case 695:
	case 727: case 759: return true;
	default: return false;
	}
}

extern "C" void ns_test_native_guard_refused();

static inline bool ppc_native_data_guard(uint32 pc, uint32 msr, uint32 ea,
                                  uint32 width, bool write, bool supported)
{
	using namespace newsheep::core99;
	if (!ns_core99_native_engine_active()) return false;
	const NativeGuard decision = classify_native_live(ea, width, write, pc, msr);
	if (decision == NativeGuard::LegacyExcluded) return false;
	if (decision == NativeGuard::Refused || !supported ||
	    !width || width > 8 || (ea & (width - 1u))) {
		fprintf(stderr, "[CORE99-NATIVE-GUARD] FATAL pc=%08x ea=%08x width=%u write=%u decision=%u supported=%u\n",
		        pc, ea, width, write, unsigned(decision), supported);
		ns_test_native_guard_refused(); // Closed synthetic receipt only, no override.
		abort(); // No legacy fallback, signal replay, device effect or PC advance.
	}
	return true;
}

/* #1621 S3 PR1 (NS_M18_XLATE=1): the interpreter data seam.  Returns -1 = not XLATE's
 * access (unarmed, refused, or an aperture: the existing admission below decides exactly
 * as today), 0 = granted (served at NATMEM + PA by ppc_data_shadow_address), 1 = the
 * canonical transaction must run (a page-straddling span, a fault the guest must take as
 * a DSI, a direct-store segment, a backend failure, or a frame we do not host -- the
 * transaction owns ROM/MMIO endpoints and the precise DSI).
 * Census: an access served here is reported as routed, not flat (VM_DATA_CANONICAL_SLOW
 * is the census's "translated" verdict: the EFF tally files it served-not-flat and the
 * split feed files it under interp-xlate, whose view is NATMEM + the BAT/PTE frame), so
 * BLIND-REMAP for this lane is measurable.  arena_dr1 is false by construction: PR1 is
 * VM-off and the census's arena_dr1 is a post-publish partition. */
static inline int ns_xlate_data_check(uint32 instruction_pc, uint32 msr, uint32 ea,
                                      uint32 width, bool write, MMIOBusSpanClass mmio,
                                      bool mmio_fast_clear = false)
{
	if (__builtin_expect(!ns_xlate_armed, 0) && !ns_xlate_try_arm(msr, instruction_pc, "interp-data"))
		return -1;
	/* MMIO by EA keeps its route: the accessors dispatch it before any host pointer is
	 * chosen, as they do today (identity under the guest's I/O BAT). */
	if (mmio != MMIO_SPAN_ABSENT || (!mmio_fast_clear && MMIOApertureSpanInRange(ea, width))) {
		++s_xl.data_mmio_fallthrough;
		return -1;
	}
	uint8_t *host = 0;
	uint32_t pa = 0, fault_bits = 0;
	const guest_xlate_status_t xs =
		guest_xlate_data(ea, width, write, msr, &host, &pa, &fault_bits);
	if (xs == GUEST_XLATE_APERTURE)
		return -1;
	if (xs == GUEST_XLATE_OK) {
		/* Only the interpreter data grant may name a foreign LE page.
		 * Keep the host alias, fetch and JIT checks unchanged. */
		const bool active = ns_s1_low_armed != 0;
		if (__builtin_expect((!active || ea < ns_xlate_static_low_end) &&
		                     !s1::xlate_low_consistent(ea, pa, active), 0) &&
		    !(active && guest_xlate_foreign_low_matches(instruction_pc, ea, width,
		                                                 write, msr, pa, host)))
			ns_xlate_low_disagree(ea, pa, "interp-data");
	} else {
		/* Bounded receipt: the first 32 accesses XLATE did not serve, each of which goes
		 * to the canonical transaction (normally the guest's DSI).  Round 2 of the PR1
		 * acceptance (#1621) stalled in the NK right after 8 such faults with no record of
		 * which ones; this names them.  Plain terms: say which memory accesses we sent
		 * back to the guest as page faults. */
		static unsigned s_xl_fault_receipts;
		if (s_xl_fault_receipts < 32) {
			++s_xl_fault_receipts;
			fprintf(stderr, "[XLATE] DATA-NOT-SERVED #%u pc=%08x ea=%08x width=%u %s status=%d "
			        "fault_bits=%08x pa=%08x msr=%08x\n", s_xl_fault_receipts, instruction_pc, ea,
			        width, write ? "store" : "load", (int)xs, fault_bits, pa, msr);
		}
	}
	if (__builtin_expect(s_fmc_armed != 0, 0)) {
		if (xs == GUEST_XLATE_OK)
			++s_xl.data_census_served;
		ns_flatmap_census_note(instruction_pc, ea, width, msr, VM_DATA_CANONICAL_SLOW, false,
		                       NsPpcIsArenaInstruction(instruction_pc, ns_m18_natmem_emu_base != 0),
		                       write, false);
	}
	return xs == GUEST_XLATE_OK ? 0 : 1;
}

#ifdef SHEEPSHAVER
static void ppc_le_stray_data_access(uint32 instruction_pc, uint32 msr, uint32 ea,
                                     uint32 width);   /* ppc-le-mode.inc */
static void ppc_le_edge_note(uint32 old_msr, uint32 new_msr, const char *caller,
                             uint32 pc);              /* ppc-le-mode.inc */
#endif
static inline bool ppc_data_needs_canonical_dr1(powerpc_registers *access_owner, uint32 instruction_pc,
	                                            uint32 msr, uint32 ea,
	                                            uint32 width,
	                                            VmDataAccessKind access,
	                                            bool atomic = false,
	                                            uint32 opcode = 0)
{
#ifdef SHEEPSHAVER
	/* PPC-LE: every interpreter load/store reaches this entry. With MSR[LE]=1 the only
	 * admitted caller is the LE model (ppc-le-mode.inc), which has already munged the
	 * EA and passes LE masked; anything else here would be a silent big-endian access
	 * of LE data, so under NS_PPC_LE_MODEL=munge it stops. One bit test when LE=0. */
	if (__builtin_expect((msr & 1u) != 0, 0))
		ppc_le_stray_data_access(instruction_pc, msr, ea, width);
	ns_edp_stage6_guard_span(ea, width);
#endif
	// Native physical ownership precedes both EA-MMIO and VM-publication
	// admission. A declined hybrid/DR0 access cannot bypass this guard.
	if (ppc_native_data_guard(instruction_pc, msr, ea, width,
	        access == VM_DATA_WRITE, !atomic && ppc_native_scalar_opcode(opcode)))
		return true;
	/* #1959: every interpreter load/store reaches this entry, whatever it decides below, so
	 * an MSR[DR]=0 store is seen here before any route is chosen.  A real-mode store addresses
	 * PHYSICAL memory; in `low` the guest's map puts a different logical page on that frame
	 * than flat code does, so the observer reports it.  WHAT THIS DOES NOT SEE: DR=0 stores
	 * in the legacy JIT (inline) -- the ijit scalar realm has its own hook in ppc-jit.cpp. */
	if (__builtin_expect(ns_lmwo_hook_ppc != 0, 0) && access == VM_DATA_WRITE &&
	    (msr & 0x10u) == 0)
		ns_lmwo_hook_ppc(NS_LMWO_AGENT_DR0_INTERP, ea, ea, width, instruction_pc);
	/* #1170 Task-1 (S1.1): site-membership admission gate, run for EVERY
	 * canonical-DR1 attempt while NS_M18_NK_COPY_ACCESS is armed -- not only
	 * ones that end up faulting (S1.3's "a ROM patch or relocation cannot
	 * silently widen scope" requires catching a mismatched opcode word even
	 * on a non-faulting access). Never substitutes for the BAT/DR1/HTAB
	 * permission walk below (S1.1 gate 2): this only narrows admission. */
	if (__builtin_expect(NsNkCopyAccessRequested(), 0)) {
		ns_nk_copy_access::admit_or_stop(instruction_pc, opcode);
		ns_nk_copy_access::retry_attempt(access_owner, instruction_pc, opcode, ea, width, access == VM_DATA_WRITE);
		const bool family = RomCompatIsV0227() ||
			ns_opcode_test_v0227_data_mmu_scope_active();
		const NsNkCopyAccessAdmission site =
			NsNkCopyAccessClassify(instruction_pc, opcode, family);
		if (site.status == NsNkCopyAccessStatus::VariableWidth)
			ns_nk_copy_access::admit_variable_width_or_stop(instruction_pc, opcode, msr);
		if (site.status != NsNkCopyAccessStatus::NotTarget)
			ns_nk_copy_access::reject_partial_aperture_or_stop(
				instruction_pc, opcode, ea, width);
	}
	MMIOResolvedSpan mmio_span;
	// #3242: when NS_MMIO_SPAN_HULL=1 and NS_MMIO_SPAN_CENSUS=0, any span
	// strictly below mmio_fast_clear_lo is provably absent from both trapped
	// MMIO regions and apertures, avoiding two out-of-line mmio_bus calls on
	// ordinary RAM/ROM/68k interpreter accesses.
	const bool mmio_fast_clear = MMIOBusSpanFastClear(ea, width);
	const MMIOBusSpanClass mmio = __builtin_expect(mmio_fast_clear, 1)
		? MMIO_SPAN_ABSENT : ppc_data_mmio_span(ea, width, &mmio_span);
	/* #1621 S3 PR1 (NS_M18_XLATE=1, default off): an MSR[DR]=1 access is translated
	 * through the guest's live map BEFORE any admission or realm verdict below, every
	 * one of which serves flat (or by a partial translator, §3.1) -- and before the VM
	 * shadow, which PR1 forbids.  Placed after the #1959 DR=0 observer and the #1170
	 * NK-copy admission instrument so both keep seeing every access.  Unarmed: one load
	 * of a zero word. */
	if (__builtin_expect(ns_xlate_requested != 0, 1) && (msr & 0x10u) != 0) {
		const int xlate = ns_xlate_data_check(instruction_pc, msr, ea, width,
		                                      access == VM_DATA_WRITE, mmio, mmio_fast_clear);
		/* Companion to DATA-NOT-SERVED: the register state the walk used, for the first 16
		 * faults, so a NK retry that maps the page by BAT and still faults can be read off. */
		static unsigned s_xl_fault_regs;
		if (xlate == 1 && access_owner && s_xl_fault_regs < 16) {
			++s_xl_fault_regs;
			const uint32 *b = access_owner->bat;
			fprintf(stderr, "[XLATE] DATA-NOT-SERVED-REGS #%u ea=%08x sr=%08x sdr1=%08x "
			        "dbat0=%08x/%08x dbat1=%08x/%08x dbat2=%08x/%08x dbat3=%08x/%08x\n",
			        s_xl_fault_regs, ea, access_owner->sr[ea >> 28], access_owner->sdr1,
			        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
		}
		if (xlate >= 0)
			return xlate != 0;
	}
	/* The lexical opcode-test lease is the only non-production activation. It
	 * exists so the sealed synthetic-v02.27 vectors exercise this exact route;
	 * unlike the old env knob it cannot leak beyond the harness execution. */
	const bool shadow_published =
		__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0);
	const bool emulator_ready = ns_m18_natmem_emu_base != 0;
	/* #1151 Rung 1 (NS_M18_NK_NAMESPACE_EARLY_AUTHORITY, default-OFF): the
	 * caller-side AND of gate-armed and the sticky mtsdr1 latch -- see
	 * paged_mmu_live.h. Zero cost on the default path: both calls are cheap
	 * reads once the gate's own lazy env parse has run once. */
	const bool namespace_early_authority =
		__builtin_expect(ns_m18_nk_namespace_early_authority_armed() > 0, 0) &&
		ns_m18_nk_namespace_installed() != 0;
	/* Request-shape trap (scoping doc §4.3): production_shape_active is the
	 * ORIGINAL (pre-Rung-1) authority signal. request.ram_base/ram_size/
	 * rom_base/rom_size and dr1_bat_identity_span below stay keyed on THIS,
	 * not on production_active, so arming the early-authority gate changes
	 * ONLY the admission-phase timing, never the request shape in the same
	 * instant -- the two are deliberately kept as two different booleans so a
	 * future edit cannot silently recombine them. */
	const bool production_shape_active = NsPpcCanonicalDataAuthority(
		instruction_pc, emulator_ready, shadow_published);
	const bool production_active = NsPpcCanonicalDataAuthority(
		instruction_pc, emulator_ready, shadow_published, namespace_early_authority);
	const bool opcode_test_active = ns_opcode_test_v0227_data_mmu_scope_active() &&
		!ns_opcode_test_native_vector_scope_active() &&
		newsheep::nkdr::internal::guest_dsi_live_route_enabled();
	/* The ordinary native copy vectors obey current PPC translation before
	 * VM publication too. Publication/arena/early-latch authority was the
	 * bypass, not a permission requirement. Keep this exception to precisely
	 * the executed words in the admitted family; every other caller retains
	 * its existing activation and request geometry. */
	const bool native_vector_site =
		((instruction_pc == 0x500f50f4u && opcode == 0x7c4918ceu) ||
		 (instruction_pc == 0x500f5108u && opcode == 0x7c4921ceu)) &&
		(RomCompatIsV0227() || ns_opcode_test_v0227_data_mmu_scope_active());
	/* #1170 Task-1.0 RESEARCH INSTRUMENT (NS_M18_NK_COPY_DSISR_FORCE_ADMIT,
	 * default-off): forces admission for EXACTLY one of the 57 whitelisted
	 * (pc, opcode) NK copy sites, purely so its real DSISR can be observed
	 * once (see ns_nk_copy_dsisr_trace.h for the full contract and the
	 * fail-closed pairing in PPC_CANONICAL_DR1_REQUIRE_COMPLETED below). This
	 * is deliberately ORed into the gate only -- production_active itself is
	 * never touched, so every other PC's admission decision is bit-for-bit
	 * unchanged whether or not this knob is armed. */
	const bool force_admit_site = !production_active &&
		NsNkCopyDsisrForceAdmitRequested() &&
		NsNkCopyDsisrIsForcedSite(instruction_pc, opcode);
	if (ns_opcode_test_native_vector_scope_active())
		fprintf(stderr, "[NATIVE-VECTOR-ADMISSION] pc=%08x op=%08x ea=%08x width=%u write=%u shadow=%u arena=%u early=%u production=%u opcode_test=%u force=%u native=%u family_lease=%u instruction_lease=%u\n",
			instruction_pc, opcode, ea, width, access == VM_DATA_WRITE,
			shadow_published, emulator_ready, namespace_early_authority,
			production_active, opcode_test_active, force_admit_site, native_vector_site,
			ns_opcode_test_v0227_data_mmu_scope_active(), ns_opcode_test_v0227_instruction_mmu_scope_active());
	if (!(production_active || opcode_test_active || force_admit_site || native_vector_site)) {
		/* #1366 E2: counted BEFORE the early return, so an unadmitted SheepMem
		 * access -- which silently takes the direct V=P host path and is
		 * exactly the case nobody has looked at -- is still seen. */
		sheepmem_data_census_note(instruction_pc, ea, width,
		                          access == VM_DATA_WRITE, false);
		/* #1621 census (default OFF): the unadmitted accesses are served flat too. */
		ns_flatmap_census_unadmitted(instruction_pc, ea, msr, access == VM_DATA_WRITE);
		return false;
	}
	VmDataRealmRequest request = {};
	request.ea = ea; request.width = width; request.instruction_pc = instruction_pc;
	request.msr = msr; request.access = access; request.atomic = atomic || width > 8;
	request.mmio = mmio;
	request.arena_context = NsPpcIsArenaInstruction(
		instruction_pc, emulator_ready);
	const NsPpcArenaMmu32Snapshot arena_mode = NsPpcArenaMmu32ModeSnapshot(
		instruction_pc, emulator_ready, ns_m18_natmem_emu_base);
	request.arena_mmu32_available = arena_mode.available;
	request.arena_mmu32_enabled = arena_mode.enabled;
	request.logical_ready = ns_m18_natmem_logical_base != 0;
	request.shadow_active = shadow_published;
	request.shadow = ns_m18_vm_shadow_geometry;
	request.irp_collateral = ns_m18_irp_collateral;   /* #2041; zero = inactive */
	const bool current_geometry = production_shape_active || native_vector_site;
	request.ram_base = current_geometry ? RAMBase : 0u;
	request.ram_size = current_geometry ? RAMSize : 0u;
	request.rom_base = current_geometry ? ROMBase : 0u;
	request.rom_size = current_geometry ? ROM_SIZE : 0u;
	request.dr0_backing_valid =
		NsVmDirectRamContains(0u, RAMBase, ea, width) ||
		NsVmDirectRamContains(RAMBase, RAMSize, ea, width) ||
		NsVmDirectRamContains(ROMBase, ROM_SIZE, ea, width);
	request.dr1_bat_identity_span = production_shape_active &&
		pml_live_span_is_identity(ea, width) != 0;
	/* #1151 spike (NS_M18_HTAB_FAULT=1): post-publish, replace the not-remapped
	 * identity predicate with BAT-covered identity so an uncovered DR=1 span
	 * walks the HTAB and can raise the architectural DSI. Arena PCs keep their
	 * completed-only contract; DR=0 keeps real-mode identity. */
	const int htab_fault_level = __builtin_expect(ns_m18_htab_fault_armed() > 0, 0)
		? ns_m18_htab_fault_armed() : 0;
	request.arena_walk_htab = htab_fault_level >= 2 && shadow_published &&
		request.arena_context;
	/* Level 3 additionally routes the packed-ambiguity band through the walk. */
	request.arena_walk_htab_packed = htab_fault_level >= 3;
	request.arena_walk_htab_shadow = htab_fault_level >= 4;
	/* #1603, DEFAULT ON since #1883 (NS_M18_ARENA_PAST_RAM_FAULT=0 opts out): see the gate
	 * block above and VmDataRealmRequest::arena_fault_past_ram.  Off, or before the VM shadow
	 * is published, this is one cached compare plus the shadow_published test.
	 * dr1_bat_identity_span above comes from pml_live_span_is_identity(), which reports
	 * identity on a soft miss; for a rerouted span that would suppress exactly the fault we
	 * need, so it is recomputed with the BAT-only predicate, as the NS_M18_HTAB_FAULT
	 * consult does. */
	/* #1621 T14 band [floor, RAM end): see ns_apr_floor.  Only when the floor is armed; the
	 * floor-off path is one cached compare inside ns_apr_floor.  A span that starts in the band
	 * and runs into the latched extension takes the same route (it starts in the band). */
	if (__builtin_expect(ns_arena_past_ram_fault_armed(), 0) && shadow_published &&
	    request.arena_context && (msr & 0x10u) != 0 && request.ram_size != 0 &&
	    __builtin_expect(s_apr_floor_req == 1, 0)) {
		const uint32_t floor = ns_apr_floor(request.ram_base, request.ram_size);
		const uint64_t ram_end = (uint64_t)request.ram_base + request.ram_size;
		if (floor != 0 && ea >= floor && (uint64_t)ea < ram_end &&
		    ((uint64_t)ea + width <= ram_end ||
		     (s_apr_ext_end != 0 && (uint64_t)ea + width <= s_apr_ext_end))) {
			++s_apr_band_dr1;
			request.arena_fault_past_ram = true;
			request.past_ram_floor = floor;
			request.vm_extension_end = s_apr_ext_end;   /* may be 0: the band needs no extension */
			request.dr1_bat_identity_span = pml_live_span_is_bat_identity(ea, width) != 0;
			if (request.dr1_bat_identity_span) ++s_apr_band_bat_covered;
			else if (s_apr_band_rerouted++ < 8)
				fprintf(stderr, "[ARENA-PAST-RAM-FAULT] band-reroute#%llu pc=%08x ea=%08x w=%u "
				        "msr=%08x floor=%08x t_ms=%llu\n",
				        (unsigned long long)s_apr_band_rerouted, instruction_pc, ea, width,
				        msr, floor, (unsigned long long)ns_dsi_band_now_ms());
		}
	}
	if (__builtin_expect(ns_arena_past_ram_fault_armed(), 0) && shadow_published &&
	    request.arena_context && (msr & 0x10u) != 0 && request.ram_size != 0 &&
	    (uint64_t)ea >= (uint64_t)request.ram_base + request.ram_size &&
	    (uint64_t)ea + width <= request.rom_base) {
		const uint32_t ext_end = ns_apr_extension_end(request.ram_base,
			request.ram_size, request.rom_base);
		if (ext_end != 0 && (uint64_t)ea + width <= ext_end) {
			request.arena_fault_past_ram = true;
			request.vm_extension_end = ext_end;
			request.dr1_bat_identity_span = pml_live_span_is_bat_identity(ea, width) != 0;
			ns_arena_past_ram_fault_note(instruction_pc, ea, width, msr,
			                             request.dr1_bat_identity_span);
		}
	}
	if (htab_fault_level > 0 && shadow_published && production_active &&
	    (!request.arena_context || htab_fault_level >= 2) && (msr & 0x10u) != 0) {
		ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_CONSULTED);
		/* The relocated ROM aperture [ROMBase, +ROM_SIZE) is an emulator artifact
		 * standing in for the real machine's DBAT0 0xffc00000 window: the NK reads
		 * the faulting instruction word from SRR0 under DR=1, so it must stay
		 * direct or every first-level DSI nests into a bogus MemRetry fault. */
		const bool bat_identity = pml_live_span_is_bat_identity(ea, width) != 0 ||
			NsVmDirectRamContains(ROMBase, ROM_SIZE, ea, width);
		if (request.dr1_bat_identity_span && !bat_identity)
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_REROUTED);
		request.dr1_bat_identity_span = bat_identity;
		ns_m18_htab_fault_trace("consult-interp", instruction_pc, ea, width, msr,
		        bat_identity, (uint32)access, pml_live_get_sdr1());
		/* Upper bound on the level-3 delta: band spans this gate leaves
		 * non-identity.  Earlier aperture rules (shadow window, forge, IRP) may
		 * still claim some of them before the band branch is reached. */
		if (request.arena_walk_htab_packed && request.arena_context &&
		    !bat_identity && NsVmPackedAmbiguityOverlaps(request.ram_base,
		                                                  request.ram_size, ea, width))
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_PACKED);
	}
		VmDataRealmResult classified(VM_DATA_FATAL);
		VmDataRealmKind realm;
	if (native_vector_site) {
		using namespace newsheep::admission;
		AdmissionRequest native = {};
		native.realm = request;
		native.opcode = opcode;
		native.family_v0227 = true; // authenticated above, including sealed fixture scope
		native.emulator_ready = emulator_ready;
		native.representations_available = true;
		const AdmissionResult admitted = classify(native);
		if (admitted.status == AdmissionStatus::ArchitecturalEvaluationRequired) {
			const SpanEvaluation preflight = newsheep::nkdr::guest_data_mmu_live_evaluate_span(
				ea, width, access);
			if (preflight.status != EvaluationStatus::PermittedIdentity &&
			    preflight.status != EvaluationStatus::PermittedTranslation &&
			    preflight.status != EvaluationStatus::ArchitecturalFault)
				ppc_data_mmio_fatal(instruction_pc, ea, width, "native-vector-preflight-unavailable");
			/* A fault enters the same real DSI route as a permitted access.
			 * The transaction re-walks the original EA; an evaluated PA is
			 * neither a host backing certificate nor a new effective address. */
			return true;
		}
		if (admitted.status != AdmissionStatus::PreservedDisposition)
			ppc_data_mmio_fatal(instruction_pc, ea, width, "native-vector-admission-refused");
			classified = admitted.disposition;
			realm = classified.kind;
		} else {
			classified = VmDataRealmClassify(request);
			realm = classified.kind;
	}
	/* #1621 Option 1 (NS_MEMRETRY_TOKEN_ROUTE, DEFAULT ON since #1883; contract in ns_memretry_token.h).
	 * Applied after the classifier so only a NATMEM_DIRECT verdict can change and every earlier
	 * route (forge/EDP, MMIO, apertures) stands.  OFF cost: one byte compare. */
	if (__builtin_expect(ns_mrt_armed_flag != 0, 0) &&
	    instruction_pc - (uint32)NS_MRT_LEAF_LO <= (uint32)(NS_MRT_LEAF_HI - NS_MRT_LEAF_LO))
		realm = ns_mrt_apply_interp(realm, instruction_pc, msr, ea, width, shadow_published);
	/* #1621 S1a: a flat verdict for a low EA is served by the S1 route in
	 * ppc_data_shadow_address (alias for DR=1, physical for DR=0), whatever view
	 * the classifier named; relabel it so [REALM-SPLIT] and the census name the
	 * route actually taken.  Only flat verdicts change, and only between flat
	 * kinds, so the return value (CANONICAL_SLOW or not) is unaffected. */
	if (__builtin_expect(ns_s1_low_armed != 0, 0) && ea < s1::LOW_END &&
	    (realm == VM_DATA_NATMEM_DIRECT || realm == VM_DATA_EMU_DIRECT ||
	     realm == VM_DATA_LOGICAL_DIRECT))
		realm = (msr & s1::MSR_DR) ? VM_DATA_EMU_DIRECT : VM_DATA_NATMEM_DIRECT;
		ns_packed_geometry_trace_note(request, classified, realm);
	/* #2043/#2162 unbacked-EMU guard: see NS_M18_ARENA_UNBACKED_FAULT above. Last
	 * override, so it judges the route actually chosen. */
	if (realm == VM_DATA_EMU_DIRECT && shadow_published && request.arena_context &&
	    (msr & 0x10u) != 0 && ns_arena_unbacked_armed() &&
	    !ns_emu_span_backed(ea, width, access == VM_DATA_WRITE)) {
		realm = VM_DATA_CANONICAL_SLOW;
		if (s_arena_unbacked_rerouted++ < 8)
			fprintf(stderr, "[ARENA-UNBACKED-FAULT] reroute#%llu pc=%08x ea=%08x w=%u "
			        "write=%d msr=%08x\n",
			        (unsigned long long)s_arena_unbacked_rerouted, instruction_pc, ea,
			        width, access == VM_DATA_WRITE ? 1 : 0, msr);
	}
	/* #1653 A1: count the route actually taken, after every override above. */
	ns_realm_split_note(realm, shadow_published && request.arena_context &&
	                    (msr & 0x10u) != 0);
	if (realm == VM_DATA_FATAL)
		ppc_data_mmio_fatal(instruction_pc, ea, width, "realm-classifier-fatal");
	sheepmem_data_census_note(instruction_pc, ea, width,
	                          access == VM_DATA_WRITE,
	                          realm == VM_DATA_CANONICAL_SLOW);
	/* #1621 census (default OFF).  LAST statement before the return, and `realm` is
	 * passed BY VALUE and never reassigned after this point, so the observer cannot
	 * change the route this call just decided.  Taxonomy, cost model and limits: the
	 * NS_M18_FLATMAP_CENSUS block above (search "FLAT-vs-ARCHITECTURAL"). */
	ns_flatmap_census_note(instruction_pc, ea, width, msr, realm,
	                       shadow_published && request.arena_context &&
	                       (msr & 0x10u) != 0,
	                       request.arena_context, access == VM_DATA_WRITE,
	                       shadow_published);
	return realm == VM_DATA_CANONICAL_SLOW;
}

static inline newsheep::nkdr::internal::GuestDsiLiveOutcome
ppc_data_canonical_dr1(uint32 ea, uint8 width,
	                   newsheep::nkdr::GuestByteOrder order,
	                   newsheep::nkdr::AccessKind kind, uint32 fault_pc,
	                   uint64 store_value)
{
	using namespace newsheep::nkdr;
	DataAccessRequest request;
	request.source = GuestAddress::claim_effective(
		ea, kind == AccessKind::DataRead
			? AccessIntent::DataRead : AccessIntent::DataWrite);
	request.kind = kind;
	request.width = width;
	request.byte_order = order;
	request.fault_pc = fault_pc;
	request.store_value = store_value;
	const newsheep::nkdr::internal::GuestDsiLiveOutcome outcome =
		newsheep::nkdr::internal::guest_dsi_live_execute(request);
	/* #1366 E2: the outcome split for SheepMem-window data accesses that
	 * actually reached the canonical transaction.  A FaultPrepared here is the
	 * data-side twin of the #1358 instruction ISI -- the thing the review said
	 * had never been counted. */
	if (sheepmem_data_census_requested() && sheepmem_window_contains(ea, width)) {
		const unsigned slot = (unsigned)outcome.status();
		if (slot < 8u)
			++s_sheepmem_outcome[slot];
		if (outcome.status() == newsheep::nkdr::internal::
		        GuestDsiLiveOutcomeStatus::FaultPrepared &&
		    !s_sheepmem_first_fault_ea) {
			s_sheepmem_first_fault_ea = ea;
			s_sheepmem_first_fault_pc = fault_pc;
			fprintf(stderr, "[SHEEPMEM-DATA] FIRST ARCHITECTURAL DSI in the "
			        "emulator's own data window: pc=%08x ea=%08x width=%u\n",
			        fault_pc, ea, (unsigned)width);
			fflush(stderr);
		}
	}
	return outcome;
}

/* ---- [DSI-BAND] DSI census by EA band and phase (NS_DSI_BAND_CENSUS=1, default OFF) ----
 * Ported from investigation/vm-frontier-1451 84eaf0e22 + 4588e5d41, with the branch's
 * own-clock fix (5abb4a788) folded in.  On that branch it was UNCONDITIONAL; here it is
 * gated default-off, because it printed four lines at every exit of every boot (a log
 * surface change on runs that did not ask for it) and paid a clock_gettime plus two
 * 16-entry linear scans per prepared DSI, and #1451 md1-r1 saw ~1.3k DSIs/s for minutes.
 * Small, but not free, and not exit-only.
 *
 * WHY (technical): every VM-on frontier arm ran with NS_M18_HTAB_FAULT unarmed.  Main's
 * [HTAB-FAULT] exit line now prints dsi_prepared unarmed (#1605), but only as one total:
 * it cannot say whether the DSIs were on RAM, the published shadow window or above RAM,
 * before or after `[NW-VM-SHADOW] INSTALLED`, under which MSR[DR], or on which pages and
 * PCs.  md1-r1's 476,420 post-publish DSIs on 0x10000080 were named by this census.
 * WHY (plain): "the guest took N faults" is not enough; this says where and from where.
 *
 * COST WHEN OFF: one cached int compare per prepared DSI (FaultPrepared path only);
 * nothing on the ordinary data-access path.  COST WHEN ON: per prepared DSI, a clock read,
 * a few compares/increments and, post-publish, two bounded linear table scans.  Exit: a
 * handful of lines.
 * Bands: RAM = guest physical [0, RAMSize); SHADOW = the published VM shadow window
 * [geometry.ea, ea+size) when installed; OTHER = everything else.
 * DOES NOT MEASURE: DSIs delivered by any path other than the two FaultPrepared sites
 * (canonical DR1 macro and execute_loadstore) -- e.g. legacy-JIT or ISI deliveries; data
 * accesses that did not fault; which DSIs the guest handled vs retried.  The top tables are
 * the FIRST 16 distinct DAR pages / PCs, not the 16 most frequent; later keys go to the
 * overflow count.  t_ms is from the census origin (arming), not process start. */
static int s_dsi_band_armed = -1;
static volatile uint64_t s_dsi_band[2][3];
static uint32_t s_dsi_band_first_dar[2][3];
static uint32_t s_dsi_band_first_pc[2][3];
static uint64_t s_dsi_band_first_ms[2][3];
static uint64_t s_dsi_band_last_ms;
static uint32_t s_dsi_band_last_dar;
static uint32_t s_dsi_band_last_pc;
#include "ns_dsi_band.h"
#define NS_DSI_TOP 16
static uint32_t s_dsi_top_dar[NS_DSI_TOP]; static uint64_t s_dsi_top_dar_n[NS_DSI_TOP];
static uint32_t s_dsi_top_pc[NS_DSI_TOP];  static uint64_t s_dsi_top_pc_n[NS_DSI_TOP];
static uint64_t s_dsi_top_dar_overflow, s_dsi_top_pc_overflow;
static uint64_t s_dsi_post_dr[2];
static uint64_t s_dsi_band_t0_ns;
static uint64_t ns_dsi_band_now_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	const uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
	if (!s_dsi_band_t0_ns) s_dsi_band_t0_ns = now;
	return (now - s_dsi_band_t0_ns) / 1000000ull;
}
static inline void ns_dsi_band_note(uint32_t dar, uint32_t fault_pc, uint32_t msr)
{
	if (__builtin_expect(s_dsi_band_armed != 1, 1)) return;
	const unsigned phase = ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u;
	const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
	const unsigned band = ns_dsi_band_classify(dar, RAMSize, phase != 0, g.ea, g.size);
	if (phase) {
		s_dsi_post_dr[(msr & 0x10u) ? 1u : 0u]++;
		ns_dsi_top_bump(s_dsi_top_dar, s_dsi_top_dar_n, NS_DSI_TOP, &s_dsi_top_dar_overflow, dar & 0xfffff000u);
		ns_dsi_top_bump(s_dsi_top_pc, s_dsi_top_pc_n, NS_DSI_TOP, &s_dsi_top_pc_overflow, fault_pc);
	}
	const uint64_t now = ns_dsi_band_now_ms();
	if (s_dsi_band[phase][band]++ == 0) {
		s_dsi_band_first_dar[phase][band] = dar;
		s_dsi_band_first_pc[phase][band] = fault_pc;
		s_dsi_band_first_ms[phase][band] = now;
	}
	s_dsi_band_last_ms = now; s_dsi_band_last_dar = dar; s_dsi_band_last_pc = fault_pc;
}
static void ns_dsi_band_report(void)
{
	if (s_dsi_band_armed != 1) return;
	/* Witnesses come from the same counter family as the DSI count
	 * (ns_m18_htab_fault_note).  `consulted` counts only when NS_M18_HTAB_FAULT is armed
	 * (md1-r1 printed consulted=0 completed=3.28M and was first mislabelled NOT-LIVE), so
	 * canonical completions are the unconditional lane witness.  A live lane does NOT
	 * prove a DSI could be counted -- only band_total>0 does. */
	const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
	const uint64_t consulted = ns_m18_htab_fault_count(NS_M18_HTAB_FAULT_CONSULTED);
	const uint64_t completed = ns_m18_htab_fault_count(NS_M18_HTAB_FAULT_COMPLETED);
	const uint64_t dsi = ns_m18_htab_fault_count(NS_M18_HTAB_FAULT_DSI);
	uint64_t total = 0;
	for (unsigned p = 0; p < 2; ++p) for (unsigned b = 0; b < 3; ++b) total += s_dsi_band[p][b];
	fprintf(stderr, "[DSI-BAND] dsi_prepared=%llu band_total=%llu htab_fault_armed=%d "
	        "pre{ram=%llu shadow=%llu other=%llu} post{ram=%llu shadow=%llu other=%llu} "
	        "ram=[00000000,%08x) shadow=[%08x,%08x)%s "
	        "lane_witness{consulted=%llu canonical_completed=%llu}=%s "
	        "dsi_counter_positive_case=%s no-forge=1\n",
	        (unsigned long long)dsi, (unsigned long long)total, ns_m18_htab_fault_cached_level(),
	        (unsigned long long)s_dsi_band[0][0], (unsigned long long)s_dsi_band[0][1], (unsigned long long)s_dsi_band[0][2],
	        (unsigned long long)s_dsi_band[1][0], (unsigned long long)s_dsi_band[1][1], (unsigned long long)s_dsi_band[1][2],
	        RAMSize, g.ea, g.ea + g.size, g.size ? "" : "(NOT-INSTALLED)",
	        (unsigned long long)consulted, (unsigned long long)completed,
	        completed ? "LIVE" : "NOT-LIVE(band zeros are NON-MEASUREMENTS)",
	        total ? "DEMONSTRATED-IN-RUN" : "UNDEMONSTRATED-IN-RUN(zero is an absence, not a count of faults the guest cannot take)");
	for (unsigned p = 0; p < 2; ++p) for (unsigned b = 0; b < 3; ++b) {
		if (!s_dsi_band[p][b]) continue;
		static const char *const bn[3] = { "ram", "shadow", "other" };
		fprintf(stderr, "[DSI-BAND] first %s/%s n=%llu dar=%08x pc=%08x t_ms=%llu\n",
		        p ? "post" : "pre", bn[b], (unsigned long long)s_dsi_band[p][b],
		        s_dsi_band_first_dar[p][b], s_dsi_band_first_pc[p][b],
		        (unsigned long long)s_dsi_band_first_ms[p][b]);
	}
	if (total)
		fprintf(stderr, "[DSI-BAND] last dar=%08x pc=%08x t_ms=%llu\n",
		        s_dsi_band_last_dar, s_dsi_band_last_pc, (unsigned long long)s_dsi_band_last_ms);
	fprintf(stderr, "[DSI-BAND] post_msr_dr{dr0=%llu dr1=%llu} first16_distinct_dar_pages(overflow=%llu):",
	        (unsigned long long)s_dsi_post_dr[0], (unsigned long long)s_dsi_post_dr[1],
	        (unsigned long long)s_dsi_top_dar_overflow);
	for (unsigned i = 0; i < NS_DSI_TOP && s_dsi_top_dar_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_dsi_top_dar[i], (unsigned long long)s_dsi_top_dar_n[i]);
	fprintf(stderr, "\n[DSI-BAND] first16_distinct_pc(overflow=%llu):", (unsigned long long)s_dsi_top_pc_overflow);
	for (unsigned i = 0; i < NS_DSI_TOP && s_dsi_top_pc_n[i]; ++i)
		fprintf(stderr, " %08x:%llu", s_dsi_top_pc[i], (unsigned long long)s_dsi_top_pc_n[i]);
	fprintf(stderr, "\n");
	fflush(stderr);
}
static void ns_dsi_band_arm(void)
{
	if (s_dsi_band_armed >= 0) return;
	const char *e = getenv("NS_DSI_BAND_CENSUS");
	s_dsi_band_armed = (e && strcmp(e, "1") == 0) ? 1 : 0;
	if (s_dsi_band_armed) {
		(void)ns_dsi_band_now_ms();   /* fix the t_ms origin at arming */
		fprintf(stderr, "[DSI-BAND] ARMED (NS_DSI_BAND_CENSUS=1): prepared DSIs by band/phase, "
		        "MSR[DR] split, first-16 distinct DAR pages/PCs; exit report (#1451)\n");
		NSExitDumpRegisterNamed("dsi_band_report", ns_dsi_band_report);
	} else if (e && *e) {
		fprintf(stderr, "[DSI-BAND] NOT-ARMED (unrecognised value '%s'; expected 1)\n", e);
	}
	fflush(stderr);
}

/* ---- [NK-MEMRETRY-Q7] (NS_NK_MEMRETRY_CENSUS=1, default OFF) ------------------------
 * #1621 design question Q7 / #1970.
 * WHY (technical): Q7 (#1621 comment 5806066249) says #1970's ~0.5M-DSI storm on ROM
 * 9.0.1 v02.27 x VM off is the NanoKernel's MemRetry leaf being served flat: the
 * first-level DSI at the C4 copy sites (500f50f4 lvx / 500f5108 stvx, strictly walked
 * since #1225) enters 00f132c0/00f13460, the NK re-executes the access from its
 * vector-register retry table (00f17e20..00f1861f) with DR on, and because no lane
 * admits that PC to a translated access the retry never takes the nested DSI that would
 * reach 00f135a0 -> 00f14c20 (PutPTE).  No PTE, so the next access faults again.  The
 * existing token census (#1621 Option 1) keys nested DSIs on NS_MRT_LEAF, the SCALAR
 * table only, so it would read a structural zero for the vector leaves.
 * WHY (plain): this counts which PCs took the DSIs, whether the kernel's retry ever
 * faulted, and whether the retry actually ran, in the same window.
 *
 * WHAT IT COUNTS:
 *   - every prepared DSI at the two FaultPrepared sites (the same sites as [DSI-BAND]),
 *     by fault-PC bucket (ns_nk_memretry_q7.h) and phase, with a first-8-distinct handler
 *     histogram per bucket and first-16-distinct fault PCs for the leaf and OTHER buckets;
 *   - first-level vector DSIs per 4 KiB DAR page (exact, a 1M-entry table), reported as
 *     a refault distribution;
 *   - NK landmark entries per execution lane (ns_nk_memretry_q7_hooks.h), including the
 *     vector-leaf PCs themselves, so a zero nested count is read beside a non-zero count
 *     of retries that actually ran;
 *   - interpreted vector loads/stores at vector-leaf PCs, and how many of the 16-byte ones
 *     the canonical data route admitted (the rest were served flat).
 * WHAT IT DOES NOT SEE: legacy-JIT native blocks entered by a direct chain (only the
 * dispatcher-seen entry counts; force the range with NS_JIT_INTERP_RANGE to see every
 * entry), landmarks in the middle of a block, retirement (an entry is not a completed
 * instruction), DSIs delivered by any path other than the two FaultPrepared sites, and the
 * guest's HTAB contents (PTE inserts are inferred from PutPTE-routine entries only).  The
 * exit report reads CPU-thread counters from the dump thread without a lock while the CPU
 * may still be running, so totals are a snapshot, not a bracket.
 * COST WHEN OFF: one load per prepared DSI, per lane hook site and per interpreted vector
 * load/store.  WHEN ON: a range compare per hooked instruction/block, a table increment per
 * DSI; 4 MiB for the page table. */
#include "ns_nk_memretry_q7.h"
#include "ns_nk_memretry_q7_hooks.h"
extern "C" { volatile uint32_t ns_q7_on = 0; }
enum { NS_Q7_LANES = 6, NS_Q7_HIST = 8, NS_Q7_PCS = 16 };
static const char *const kQ7Bucket[NS_Q7_BUCKETS] = {
	"first_level_vec", "vec_leaf", "scalar_leaf", "other" };
static const char *const kQ7Lane[NS_Q7_LANES] = {
	"decode-cache-block", "interp-raw-insn", "interp-isi-insn", "legacy-native-dispatch",
	"legacy-compile", "ijit-dispatch" };
static const char *const kQ7Landmark[NS_Q7_LM_COUNT] = {
	"h1_00f132c0", "h2_00f13460", "nested_00f135a0", "nopte_00f13768", "putpte_00f14c20",
	"tail_00f13548", "sc_00f1591c", "vec_leaf", "scalar_leaf" };
static uint64_t s_q7_dsi[2][NS_Q7_BUCKETS];
static uint32_t s_q7_handler_key[NS_Q7_BUCKETS][NS_Q7_HIST];
static uint64_t s_q7_handler_n[NS_Q7_BUCKETS][NS_Q7_HIST], s_q7_handler_ovf[NS_Q7_BUCKETS];
static uint32_t s_q7_pc_key[NS_Q7_BUCKETS][NS_Q7_PCS];
static uint64_t s_q7_pc_n[NS_Q7_BUCKETS][NS_Q7_PCS], s_q7_pc_ovf[NS_Q7_BUCKETS];
static uint32_t *s_q7_page_n;               /* [1 << 20]: first-level vector DSIs per page */
static uint64_t s_q7_leaf_dsi_on_storm_page;  /* vec-leaf DSIs whose page had a first-level DSI */
static uint64_t s_q7_lane_calls[NS_Q7_LANES];
static uint64_t s_q7_lm[NS_Q7_LANES][NS_Q7_LM_COUNT];
static uint64_t s_q7_vexec[2], s_q7_vexec16[2], s_q7_vadmit16[2];   /* [0]=load [1]=store */
static void ns_q7_dsi_slow(uint32_t fault_pc, uint32_t dar, uint32_t handler) __attribute__((noinline));
static void ns_q7_dsi_slow(uint32_t fault_pc, uint32_t dar, uint32_t handler)
{
	const unsigned b = ns_q7_dsi_bucket(fault_pc);
	s_q7_dsi[ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u][b]++;
	ns_dsi_top_bump(s_q7_handler_key[b], s_q7_handler_n[b], NS_Q7_HIST, &s_q7_handler_ovf[b], handler);
	if (b != NS_Q7_FIRST_LEVEL_VEC)
		ns_dsi_top_bump(s_q7_pc_key[b], s_q7_pc_n[b], NS_Q7_PCS, &s_q7_pc_ovf[b], fault_pc);
	if (b == NS_Q7_FIRST_LEVEL_VEC && s_q7_page_n)
		s_q7_page_n[dar >> 12]++;
	if (b == NS_Q7_VEC_LEAF && s_q7_page_n && s_q7_page_n[dar >> 12])
		s_q7_leaf_dsi_on_storm_page++;
}
static inline void ns_q7_dsi_note(uint32_t fault_pc, uint32_t dar, uint32_t handler)
{
	if (__builtin_expect(ns_q7_on != 0, 0))
		ns_q7_dsi_slow(fault_pc, dar, handler);
}
extern "C" void ns_q7_pc_note(unsigned lane, uint32_t pc)
{
	if (lane >= NS_Q7_LANES) return;
	s_q7_lane_calls[lane]++;
	const int lm = ns_q7_landmark(pc);
	if (lm >= 0) s_q7_lm[lane][lm]++;
}
/* Interpreted vector load/store (execute_vector_load/_store).  `admitted16` is called only
 * inside the canonical 16-byte branch, so exec16 - admitted16 were served flat. */
static inline void ns_q7_vec_exec(uint32_t pc, bool store, bool width16)
{
	if (__builtin_expect(ns_q7_on != 0, 0) && ns_q7_is_vec_leaf(pc)) {
		s_q7_vexec[store]++;
		if (width16) s_q7_vexec16[store]++;
	}
}
static inline void ns_q7_vec_admitted16(uint32_t pc, bool store)
{
	if (__builtin_expect(ns_q7_on != 0, 0) && ns_q7_is_vec_leaf(pc))
		s_q7_vadmit16[store]++;
}
static void ns_q7_report(void)
{
	if (!ns_q7_on) return;
	uint64_t sum = 0;
	for (unsigned p = 0; p < 2; ++p) for (unsigned b = 0; b < NS_Q7_BUCKETS; ++b) sum += s_q7_dsi[p][b];
	fprintf(stderr, "[NK-MEMRETRY-Q7] DSI dsi_prepared(all, since start)=%llu bucket_sum=%llu "
	        "pre{first_level_vec=%llu vec_leaf=%llu scalar_leaf=%llu other=%llu} "
	        "post{first_level_vec=%llu vec_leaf=%llu scalar_leaf=%llu other=%llu}\n",
	        (unsigned long long)ns_m18_htab_fault_count(NS_M18_HTAB_FAULT_DSI), (unsigned long long)sum,
	        (unsigned long long)s_q7_dsi[0][0], (unsigned long long)s_q7_dsi[0][1],
	        (unsigned long long)s_q7_dsi[0][2], (unsigned long long)s_q7_dsi[0][3],
	        (unsigned long long)s_q7_dsi[1][0], (unsigned long long)s_q7_dsi[1][1],
	        (unsigned long long)s_q7_dsi[1][2], (unsigned long long)s_q7_dsi[1][3]);
	for (unsigned b = 0; b < NS_Q7_BUCKETS; ++b) {
		if (!s_q7_handler_n[b][0]) continue;
		fprintf(stderr, "[NK-MEMRETRY-Q7] HANDLER bucket=%s first8_distinct(overflow=%llu):",
		        kQ7Bucket[b], (unsigned long long)s_q7_handler_ovf[b]);
		for (unsigned i = 0; i < NS_Q7_HIST && s_q7_handler_n[b][i]; ++i)
			fprintf(stderr, " %08x:%llu", s_q7_handler_key[b][i], (unsigned long long)s_q7_handler_n[b][i]);
		fprintf(stderr, "\n");
		if (b == NS_Q7_FIRST_LEVEL_VEC) continue;
		fprintf(stderr, "[NK-MEMRETRY-Q7] FAULT-PC bucket=%s first16_distinct(overflow=%llu):",
		        kQ7Bucket[b], (unsigned long long)s_q7_pc_ovf[b]);
		for (unsigned i = 0; i < NS_Q7_PCS && s_q7_pc_n[b][i]; ++i)
			fprintf(stderr, " %08x:%llu", s_q7_pc_key[b][i], (unsigned long long)s_q7_pc_n[b][i]);
		fprintf(stderr, "\n");
	}
	uint64_t leaf_witness = 0;
	for (unsigned l = 0; l < NS_Q7_LANES; ++l) {
		fprintf(stderr, "[NK-MEMRETRY-Q7] LANE %s calls=%llu%s", kQ7Lane[l],
		        (unsigned long long)s_q7_lane_calls[l],
		        s_q7_lane_calls[l] ? "" : "(NOT-LIVE: its zeros are non-measurements)");
		for (unsigned m = 0; m < NS_Q7_LM_COUNT; ++m)
			fprintf(stderr, " %s=%llu", kQ7Landmark[m], (unsigned long long)s_q7_lm[l][m]);
		fprintf(stderr, "\n");
		/* Compiles are not executions: the witness excludes lane 4. */
		if (l != 4) leaf_witness += s_q7_lm[l][NS_Q7_LM_VEC_LEAF];
	}
	fprintf(stderr, "[NK-MEMRETRY-Q7] INTERP-VEC-LEAF load{exec=%llu w16=%llu admitted16=%llu flat16=%llu} "
	        "store{exec=%llu w16=%llu admitted16=%llu flat16=%llu}\n",
	        (unsigned long long)s_q7_vexec[0], (unsigned long long)s_q7_vexec16[0],
	        (unsigned long long)s_q7_vadmit16[0], (unsigned long long)(s_q7_vexec16[0] - s_q7_vadmit16[0]),
	        (unsigned long long)s_q7_vexec[1], (unsigned long long)s_q7_vexec16[1],
	        (unsigned long long)s_q7_vadmit16[1], (unsigned long long)(s_q7_vexec16[1] - s_q7_vadmit16[1]));
	leaf_witness += s_q7_vexec[0] + s_q7_vexec[1];
	/* Per-page refault distribution of first-level vector DSIs, plus the 8 largest pages. */
	uint64_t bins[NS_Q7_REFAULT_BINS] = {0}, pages = 0, faults = 0;
	uint32_t top_page[8] = {0}, top_n[8] = {0};
	if (s_q7_page_n) {
		for (uint32_t pg = 0; pg < (1u << 20); ++pg) {
			const uint32_t n = s_q7_page_n[pg];
			if (!n) continue;
			++pages; faults += n; bins[ns_q7_refault_bin(n)]++;
			for (unsigned t = 0; t < 8; ++t) {
				if (n > top_n[t]) {
					for (unsigned u = 7; u > t; --u) { top_n[u] = top_n[u - 1]; top_page[u] = top_page[u - 1]; }
					top_n[t] = n; top_page[t] = pg << 12; break;
				}
			}
		}
	}
	fprintf(stderr, "[NK-MEMRETRY-Q7] PAGES first_level_vec distinct=%llu faults=%llu "
	        "bins{1=%llu 2=%llu 3-15=%llu 16-255=%llu 256-1023=%llu >=1024=%llu} "
	        "vec_leaf_dsi_on_storm_page=%llu top8:",
	        (unsigned long long)pages, (unsigned long long)faults,
	        (unsigned long long)bins[0], (unsigned long long)bins[1], (unsigned long long)bins[2],
	        (unsigned long long)bins[3], (unsigned long long)bins[4], (unsigned long long)bins[5],
	        (unsigned long long)s_q7_leaf_dsi_on_storm_page);
	for (unsigned t = 0; t < 8 && top_n[t]; ++t)
		fprintf(stderr, " %08x:%u", top_page[t], top_n[t]);
	fprintf(stderr, "\n");
	const uint64_t first = s_q7_dsi[0][NS_Q7_FIRST_LEVEL_VEC] + s_q7_dsi[1][NS_Q7_FIRST_LEVEL_VEC];
	const uint64_t nested = s_q7_dsi[0][NS_Q7_VEC_LEAF] + s_q7_dsi[1][NS_Q7_VEC_LEAF];
	const unsigned v = ns_q7_verdict(first, leaf_witness, nested);
	fprintf(stderr, "[NK-MEMRETRY-Q7] VERDICT first_level_vec=%llu vec_leaf_witness=%llu "
	        "nested_vec_leaf_dsi=%llu -> %s\n",
	        (unsigned long long)first, (unsigned long long)leaf_witness, (unsigned long long)nested,
	        v == NS_Q7_NESTED_ZERO ? "NESTED-ZERO(both controls live in the window)"
	        : v == NS_Q7_NESTED_NONZERO ? "NESTED-NONZERO"
	        : "NON-MEASUREMENT(a positive control is 0; the nested count is NOT a count of 0)");
	fflush(stderr);
}
static void ns_q7_arm(void)
{
	const char *e = getenv("NS_NK_MEMRETRY_CENSUS");
	if (!(e && strcmp(e, "1") == 0)) {
		if (e && *e)
			fprintf(stderr, "[NK-MEMRETRY-Q7] NOT-ARMED (unrecognised value '%s'; expected 1)\n", e);
		return;
	}
	s_q7_page_n = (uint32_t *)calloc(1u << 20, sizeof(uint32_t));
	if (!s_q7_page_n) {
		fprintf(stderr, "[NK-MEMRETRY-Q7] NOT-ARMED (page table allocation failed)\n");
		return;
	}
	NSExitDumpRegisterNamed("nk_memretry_q7_report", ns_q7_report);
	ns_q7_on = 1;
	ns_dispatch_observe_arm(NS_DOBS_Q7);   /* WP5 C1: block-entry note is on the cold path */
	fprintf(stderr, "[NK-MEMRETRY-Q7] ARMED (NS_NK_MEMRETRY_CENSUS=1): prepared DSIs by fault-PC bucket "
	        "(first_level_vec 500f50f4/500f5108, vec_leaf [%08x,%08x), scalar_leaf [%08x,%08x], other; "
	        "ROM aliases folded), NK landmark entries per lane, interpreted vector-leaf realm; exit report "
	        "(#1621 Q7, #1970)\n", (unsigned)NS_Q7_VEC_LEAF_LO, (unsigned)NS_Q7_VEC_LEAF_END,
	        (unsigned)NS_Q7_SCALAR_LEAF_LO, (unsigned)NS_Q7_SCALAR_LEAF_HI);
	fflush(stderr);
}

/* ---- #1603 fault hand-off ring (NS_FAULT_HANDOFF_RING=1, default OFF) -------------
 * WHY (technical): qF1 (2026-09-16) showed the fixed $FE07 probe take its DSI, the NK
 * MemRetry re-fault at 0x00f15c90, and then silence -- no DSI, no $FE06 selector, no
 * SIGSEGV, and no UI-AUTH snapshot at exit.  The offline walk (frontier log,
 * 2026-09-16 "fault hand-off") names the SUSPECTED drop: the emulator (system)
 * context's live EWA.Enables is 0 because the emulator's own cold entry e904 writes
 * SavedEnables=-1 / ExceptionHandler=0x6806d440 into the FORGE EDP (0x68fff000) while
 * the NK reads the LIVE ECB, so ExceptionMemRetried routes code 20 to
 * UnhandledDataFault -> hatch 3 -> IntReturnToSystemContext -> kFlagEmu ->
 * SuspendBlueTask.  This instrument measures that path instead of asserting it.
 * WHY (plain): the storm stopped but nothing after it is visible; this records what
 * actually ran, and what the kernel's own tables say at exit.
 *
 * Cost when OFF: the hooks in ppc-cpu.cpp test one byte (ns_fault_handoff_latched)
 * per interpreted instruction / ijit dispatch, and the DSI path tests one cached int;
 * nothing else runs.  Cost when ON, before the latch: one call per prepared DSI.  After
 * the latch: a record build plus an open-addressed set insert on EVERY interpreted
 * instruction and ijit block entry, plus the arena-lane checks below (including an $AF0
 * read per arena instruction).  That is heavy enough to shift guest timing: treat any
 * selector-count drift on a ring-armed arm as a SUSPECTED instrument perturbation.  Latch = the first
 * POST-publish prepared DSI at arena pc 0x6806e3f8 (the probe).  A run that never
 * latches prints NOT-LATCHED and its ring zeros are NON-MEASUREMENTS.
 * Does NOT establish: that a landmark was skipped when it sits mid-ijit-block (see
 * ns_fault_handoff.h), or anything about the guest before the latch.
 * Exit report is guest-RAM reads only (no CPU registers after the run); the CPU is
 * believed stopped at SIGTERM, but a read racing a still-running guest is possible.
 * Landmark PCs are 9.0.1 v02.27 NK/arena addresses: on any other ROM the landmark and
 * P420 tables are unmeasured, not zero.  Under #1642's NS_M18_EDP_REDIRECT the lines
 * labelled "forge" read whatever page the 0x68fff000 view resolves to on this host; they
 * are not independent evidence that a separate forge page still exists. */
#include "ns_fault_handoff.h"
#include "ns_fault_handoff_hooks.h"
uint8_t ns_fault_handoff_latched;
static int s_fho_armed = -1;
static NsHandoffRing s_fho_ring;
static uint32_t s_fho_kdp, s_fho_kdp_src_pc, s_fho_curtask;
static uint64_t s_fho_t0_ns, s_fho_now_ms, s_fho_post_dsi_before_latch;
/* ---- H4/H5 additions (2026-09-16, after the H3b offline read) ----------------------
 * WHY (technical): H3b showed vector 2 reach ptch 420 +0x4448, +0x0008 return 0, and the
 * ROM default handler post SysError(1).  Offline, the $B frame's fault address was
 * 6806e964 (the forge EDP continuation), not the DAR, because the emulator exception
 * handler (ROM 0x5036d440) reads the NK's ContextBlock via r31 = 0x68fff000 (forge page)
 * while the NK wrote the live ECB.  These records measure that at runtime:
 *   VEC-DISPATCH  every 68k exception dispatch the emulator performs at arena 6806d7e0
 *                 (frame complete, r7 = vector offset, r28 = VBR, r24 = handler), with
 *                 the 92 frame bytes; first 8 kept, all counted.
 *   P420          entries into ptch 420 regions (ns_p420_regions), base derived from the
 *                 first vector-2 target whose bytes match the +0x4448 signature.
 *   ROM-VEC       first entries into the ROM default vector stubs 500049b0..500049d0
 *                 (the SysError(vector index) path), with the preceding 68k PCs.
 *   AF0           every $AF0 (DSErrCode) transition after the latch, ms since latch.
 * WHY (plain): H3b told us the handler declined; these say with what frame, how often,
 * and when the bomb code was written.
 * Does NOT establish: anything before the latch; a frame built by any other code path. */
static NsP420Counter s_fho_p420;
struct NsFhoVecRec { uint64_t seq, ms; uint32_t a7, fmtvec, vecoff, vbr, target; uint8_t frame[0x5c]; };
static NsFhoVecRec s_fho_vec[8];
static uint64_t s_fho_vec_n;
struct NsFhoAf0Rec { uint64_t seq, ms; uint16_t from, to; uint32_t r24, pc; uint32_t prev[8]; };
static NsFhoAf0Rec s_fho_af0[8];
static uint64_t s_fho_af0_n;
static uint16_t s_fho_af0_last;
static bool s_fho_af0_init;
static NsFhoAf0Rec s_fho_romvec[4];
static uint64_t s_fho_romvec_n;
static uint32_t s_fho_r24_hist[8];
static unsigned s_fho_r24_hist_head;
/* Layer-4 records (added after H5, 2026-09-16).
 *   B-RTE   arena 6806d6f8 = ROM 0x5036d6f8 `mtlr r3`, the tail of the emulator's $B rte:
 *           r3 was just loaded from [r31+0x15c] (CB+0x5c) and is where `blr` goes next.
 *           Recorded with the resume PC/LR the rte stored on the forge CB (+0x184/+0x18c).
 *   LOWPC   PPC execution at pc < 0x200 after the latch (H5's TAIL walked 0..0xcc), any lane.
 * Does NOT establish: which other forge cells the handled-fault return path still lacks. */
struct NsFhoBrteRec { uint64_t seq, ms; uint32_t r3, r1, fpc, flr, fflags, r24; };
static NsFhoBrteRec s_fho_brte[8];
static uint64_t s_fho_brte_n, s_fho_brte_zero_n;
struct NsFhoLowpcRec { uint64_t seq, ms; uint32_t pc, lr, r3, r24; unsigned lane; };
static NsFhoLowpcRec s_fho_lowpc[4];
static uint64_t s_fho_lowpc_n;
static uint64_t ns_fho_mono_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint32_t ns_fho_phys32(uint32_t pa, bool *ok)
{
	if (!RAMBaseHost || (uint64_t)pa + 4 > RAMSize) { *ok = false; return 0; }
	return ns_handoff_be32(RAMBaseHost + pa);
}
static void ns_fho_print_rec(const char *tag, const NsHandoffRec &r)
{
	static const char *const lane[4] = { "ijit", "interp", "arena68k", "dsi" };
	const int li = ns_handoff_landmark_index(r.pc);
	fprintf(stderr, "[FAULT-HANDOFF] %s seq=%llu ms~%llu lane=%s pc=%08x r24=%08x msr=%08x srr0=%08x "
	        "srr1=%08x dar=%08x dsisr=%08x sprg0=%08x r1=%08x r3=%08x r8=%08x lr=%08x aux=%08x%s%s\n",
	        tag, (unsigned long long)r.seq, (unsigned long long)r.ms, r.lane < 4 ? lane[r.lane] : "?",
	        r.pc, r.r24, r.msr, r.srr0, r.srr1, r.dar, r.dsisr, r.sprg0, r.r1, r.r3, r.r8, r.lr, r.aux,
	        li >= 0 ? " landmark=" : "", li >= 0 ? ns_handoff_landmarks[li].name : "");
}
static void ns_fault_handoff_report(void)
{
	NsHandoffRing &g = s_fho_ring;
	const bool latched = ns_fault_handoff_latched != 0;
	fprintf(stderr, "[FAULT-HANDOFF] SUMMARY latched=%d notes=%llu (ijit=%llu interp=%llu arena68k=%llu dsi=%llu) "
	        "distinct_ppc=%u(+%llu overflow) distinct_68k=%u(+%llu overflow) set_full=%llu "
	        "post_publish_dsis_before_latch=%llu %s\n",
	        latched ? 1 : 0, (unsigned long long)g.notes, (unsigned long long)g.notes_by_lane[0],
	        (unsigned long long)g.notes_by_lane[1], (unsigned long long)g.notes_by_lane[2],
	        (unsigned long long)g.notes_by_lane[3], g.ppc_n, (unsigned long long)g.ppc_overflow, g.m68k_n,
	        (unsigned long long)g.m68k_overflow, (unsigned long long)g.set_full,
	        (unsigned long long)s_fho_post_dsi_before_latch,
	        latched ? "" : "NOT-LATCHED: every ring zero below is a NON-MEASUREMENT, not a count of 0");
	for (unsigned i = 0; i < NS_HO_LANDMARKS; ++i)
		fprintf(stderr, "[FAULT-HANDOFF] LANDMARK pc=%08x hits=%llu name=%s%s\n", ns_handoff_landmarks[i].pc,
		        (unsigned long long)g.lm_hits[i], ns_handoff_landmarks[i].name,
		        latched ? "" : " (NOT-LATCHED)");
	for (unsigned i = 0; i < NS_HO_LANDMARKS; ++i)
		for (uint64_t k = 0; k < g.lm_hits[i] && k < NS_HO_PER_LANDMARK; ++k)
			ns_fho_print_rec("LANDMARK-HIT", g.lm[i][k]);
	for (unsigned i = 0; i < g.dsi_n; ++i) ns_fho_print_rec("DSI", g.dsi[i]);
	for (unsigned i = 0; i < g.ppc_n; ++i) ns_fho_print_rec("PPC", g.ppc[i]);
	for (unsigned i = 0; i < g.m68k_n; ++i) ns_fho_print_rec("68K", g.m68k[i]);
	for (unsigned i = 0; i < g.tail_n; ++i) ns_fho_print_rec("TAIL", *ns_handoff_tail_at(&g, i));

	for (uint64_t i = 0; i < s_fho_vec_n && i < 8; ++i) {
		const NsFhoVecRec &v = s_fho_vec[i];
		const NsFrameDecode fd = ns_handoff_decode_frame(v.frame);
		fprintf(stderr, "[FAULT-HANDOFF] VEC-DISPATCH #%llu seq=%llu ms~%llu a7=%08x vbr=%08x vecoff=%03x target=%08x "
		        "frame{sr=%04x pc=%08x fmt=$%X vec=%03x ssw=%04x fa=%08x}", (unsigned long long)i,
		        (unsigned long long)v.seq, (unsigned long long)v.ms, v.a7, v.vbr, v.vecoff, v.target,
		        fd.sr, fd.pc, fd.format, fd.vecoff, fd.ssw, fd.fa);
		fprintf(stderr, " bytes=");
		for (unsigned k = 0; k < 0x5c; k += 4) fprintf(stderr, "%08x", ns_handoff_be32(v.frame + k));
		fprintf(stderr, "\n");
	}
	fprintf(stderr, "[FAULT-HANDOFF] VEC-DISPATCH total=%llu (arena 6806d7e0 after the latch)%s\n",
	        (unsigned long long)s_fho_vec_n, latched ? "" : " NOT-LATCHED");
	fprintf(stderr, "[FAULT-HANDOFF] P420 base=%08x%s\n", s_fho_p420.base,
	        s_fho_p420.base ? "" : " UNKNOWN: no vector-2 dispatch to a target with the +0x4448 signature; region zeros are NON-MEASUREMENTS");
	for (unsigned i = 0; i < NS_P420_REGIONS; ++i)
		fprintf(stderr, "[FAULT-HANDOFF] P420 region=%s addr=%08x entries=%llu\n", ns_p420_regions[i].name,
		        s_fho_p420.base ? s_fho_p420.base + ns_p420_regions[i].off : 0,
		        (unsigned long long)s_fho_p420.entries[i]);
	for (uint64_t i = 0; i < s_fho_romvec_n && i < 4; ++i) {
		const NsFhoAf0Rec &v = s_fho_romvec[i];
		fprintf(stderr, "[FAULT-HANDOFF] ROM-VEC #%llu seq=%llu ms~%llu stub=%08x vector=%u d0_to_AF0=%u prev68k(newest first)=",
		        (unsigned long long)i, (unsigned long long)v.seq, (unsigned long long)v.ms, v.r24,
		        /* ROM 50004970: d0 = (bsr return - 500049b0)/2, so stub 500049b0 (= low-mem [8],
		         * vector 2) posts d0 = 1 = dsBusError; vector = stub index + 2. */
		        (unsigned)((v.r24 - 0x500049b0u) / 2u + 2u), (unsigned)((v.r24 - 0x500049b0u) / 2u + 1u));
		for (unsigned k = 0; k < 8; ++k) fprintf(stderr, "%s%08x", k ? "," : "", v.prev[k]);
		fprintf(stderr, "\n");
	}
	fprintf(stderr, "[FAULT-HANDOFF] ROM-VEC total=%llu (entries into ROM default vector stubs 500049b0..500049d0)\n",
	        (unsigned long long)s_fho_romvec_n);
	for (uint64_t i = 0; i < s_fho_af0_n && i < 8; ++i) {
		const NsFhoAf0Rec &v = s_fho_af0[i];
		fprintf(stderr, "[FAULT-HANDOFF] AF0-TRANSITION #%llu seq=%llu ms~%llu %04x->%04x r24=%08x pc=%08x prev68k(newest first)=",
		        (unsigned long long)i, (unsigned long long)v.seq, (unsigned long long)v.ms, v.from, v.to, v.r24, v.pc);
		for (unsigned k = 0; k < 8; ++k) fprintf(stderr, "%s%08x", k ? "," : "", v.prev[k]);
		fprintf(stderr, "\n");
	}
	fprintf(stderr, "[FAULT-HANDOFF] AF0-TRANSITION total=%llu (after the latch; value at latch=%04x)\n",
	        (unsigned long long)s_fho_af0_n, s_fho_af0_init ? s_fho_af0[0].from : 0);
	for (uint64_t i = 0; i < s_fho_brte_n && i < 8; ++i) {
		const NsFhoBrteRec &v = s_fho_brte[i];
		fprintf(stderr, "[FAULT-HANDOFF] B-RTE #%llu seq=%llu ms~%llu blr_to(r3=[forge CB+5c])=%08x forge{+84 pc=%08x +8c lr=%08x "
		        "+40 flags=%08x} r1=%08x r24=%08x\n", (unsigned long long)i, (unsigned long long)v.seq,
		        (unsigned long long)v.ms, v.r3, v.fpc, v.flr, v.fflags, v.r1, v.r24);
	}
	fprintf(stderr, "[FAULT-HANDOFF] B-RTE total=%llu blr_to_zero=%llu (arena 6806d6f8, emulator $B rte tail, after the latch)%s\n",
	        (unsigned long long)s_fho_brte_n, (unsigned long long)s_fho_brte_zero_n, latched ? "" : " NOT-LATCHED");
	for (uint64_t i = 0; i < s_fho_lowpc_n && i < 4; ++i) {
		const NsFhoLowpcRec &v = s_fho_lowpc[i];
		fprintf(stderr, "[FAULT-HANDOFF] LOWPC #%llu seq=%llu ms~%llu lane=%u pc=%08x lr=%08x r3=%08x r24=%08x\n",
		        (unsigned long long)i, (unsigned long long)v.seq, (unsigned long long)v.ms, v.lane, v.pc, v.lr, v.r3, v.r24);
	}
	fprintf(stderr, "[FAULT-HANDOFF] LOWPC total=%llu (PPC block/instruction notes at pc<0x200 after the latch)\n",
	        (unsigned long long)s_fho_lowpc_n);

	/* #2588: everything below reads guest memory: RAMBaseHost-relative cells (ns_fho_phys32,
	 * whose RAMSize bound guards only while RAM is mapped), the ECB and blue-task pointers
	 * read out of the KDP, the forge page and the whole-RAM scans. This report is an atexit
	 * dump, and on a normal Shut Down Quit() has already released guest RAM, so each of those
	 * loads would fault and take the rest of the exit chain with it. Say so instead. */
	if (ns_m18_guest_mem_is_gone()) {
		fprintf(stderr, "[FAULT-HANDOFF] KDP/LIVE-ECB/FORGE-EDP-CB/BLUE-TASK/AF0/FRAME-SCAN/"
		        "NK-CONSOLE UNMEASURED: guest memory already released at this exit; not "
		        "dereferenced (#2588)\n");
		fflush(stderr);
		return;
	}
	/* Kernel tables at exit (guest RAM only). KDP = SPRG0 (EWA of CPU0) captured on the
	 * CPU thread at the first post-publish DSI. */
	const uint32_t K = s_fho_kdp;
	bool ok = K != 0;
	if (!ok) {
		fprintf(stderr, "[FAULT-HANDOFF] KDP NOT-CAPTURED (no post-publish DSI); kernel cells NOT-MEASURED\n");
	} else {
		fprintf(stderr, "[FAULT-HANDOFF] KDP=%08x (sprg0 at post-publish DSI pc=%08x) EWA.PA_ContextBlock=%08x "
		        "EWA.Flags=%08x EWA.Enables=%08x EWA.PA_CurTask=%08x KDP+0x648=%08x PA_ECB=%08x\n",
		        K, s_fho_kdp_src_pc, ns_fho_phys32(K - 0x14, &ok), ns_fho_phys32(K - 0x10, &ok),
		        ns_fho_phys32(K - 0x0c, &ok), ns_fho_phys32(K - 0x08, &ok), ns_fho_phys32(K + 0x648, &ok),
		        ns_fho_phys32(K + 0x658, &ok));
		fprintf(stderr, "[FAULT-HANDOFF] ExceptionCauseCounts(KDP+0xdc0):");
		for (unsigned c = 0; c < 32; ++c) {
			const uint32_t v = ns_fho_phys32(K + 0xdc0 + 4 * c, &ok);
			if (v) fprintf(stderr, " code%u=%u", c, v);
		}
		fprintf(stderr, " | ExternalIntCount=%u HashTableCreateCount(KDP+0xe94)=%u HashTableDeleteCount=%u\n",
		        ns_fho_phys32(K + 0xe80, &ok), ns_fho_phys32(K + 0xe94, &ok), ns_fho_phys32(K + 0xe98, &ok));
		const uint32_t ecb = ns_fho_phys32(K + 0x658, &ok);
		fprintf(stderr, "[FAULT-HANDOFF] LIVE-ECB %08x Flags=%08x Enables=%08x SavedFlags(+40)=%08x "
		        "SavedEnables(+44)=%08x ExceptionHandler(+4c)=%08x LR(+ec)=%08x CodePtr(+fc)=%08x\n",
		        ecb, ns_fho_phys32(ecb, &ok), ns_fho_phys32(ecb + 4, &ok), ns_fho_phys32(ecb + 0x40, &ok),
		        ns_fho_phys32(ecb + 0x44, &ok), ns_fho_phys32(ecb + 0x4c, &ok), ns_fho_phys32(ecb + 0xec, &ok),
		        ns_fho_phys32(ecb + 0xfc, &ok));
		/* The FORGE EDP control block the emulator's e904 writes (r31 = LA_EmulatorData). */
		const uint32_t fe = 0x68fff100u;
		/* #2588: the forge page exists only on the arena profiles; elsewhere ReadMacInt32()
		 * would load an unbacked host page. Probe the resolved host span (and the EMU view)
		 * once; a refusal prints ffffffff plus a named UNMEASURED line, a readable page is
		 * read exactly as before. */
		const bool fe_ok = !vm_is_mmio(fe) &&
		        ns_host_span_readable((uintptr_t)vm_do_get_real_address(fe), 0x60);
		const bool fe_emu_ok = ns_m18_natmem_emu_base &&
		        ns_host_span_readable((uintptr_t)(ns_m18_natmem_emu_base + fe + 0x5c), 4);
		if (!fe_ok)
			fprintf(stderr, "[FAULT-HANDOFF] FORGE-EDP-CB %08x UNMEASURED: no host mapping; "
			        "not dereferenced, ffffffff below is that sentinel (#2588)\n", fe);
		auto fe32 = [fe_ok](uint32_t a) { return fe_ok ? (uint32_t)ReadMacInt32(a) : 0xffffffffu; };
		fprintf(stderr, "[FAULT-HANDOFF] FORGE-EDP-CB %08x Flags=%08x Enables=%08x SavedFlags(+40)=%08x "
		        "SavedEnables(+44)=%08x ExceptionHandler(+4c)=%08x (read via ReadMacInt32; forge page, NOT what the NK reads)\n",
		        fe, fe32(fe), fe32(fe + 4), fe32(fe + 0x40), fe32(fe + 0x44),
		        fe32(fe + 0x4c));
		fprintf(stderr, "[FAULT-HANDOFF] CB+5c LA_EmulatorKernelTrapTable live=%08x forge=%08x forge_emu_view=%08x "
		        "(read only by the emulator $B rte tail at 6806d6f0)\n", ns_fho_phys32(ecb + 0x5c, &ok),
		        fe32(fe + 0x5c), !ns_m18_natmem_emu_base ? 0u : fe_emu_ok
		            ? ns_handoff_be32((const uint8_t *)(uintptr_t)(ns_m18_natmem_emu_base + fe + 0x5c))
		            : 0xffffffffu);
		const uint32_t T = s_fho_curtask;
		if (T) {
			const uint32_t sig = ns_fho_phys32(T + 4, &ok);
			fprintf(stderr, "[FAULT-HANDOFF] BLUE-TASK %08x (EWA.PA_CurTask at latch) sig=%c%c%c%c State(+18)=%02x "
			        "Flags(+64)=%08x DataFaultCtr(+e4)=%u ExceptionHandlerID(+f4)=%08x ErrToReturnIfIDie(+f8)=%08x\n",
			        T, (char)(sig >> 24), (char)(sig >> 16), (char)(sig >> 8), (char)sig,
			        (unsigned)(ns_fho_phys32(T + 0x18, &ok) >> 24), ns_fho_phys32(T + 0x64, &ok),
			        ns_fho_phys32(T + 0xe4, &ok), ns_fho_phys32(T + 0xf4, &ok), ns_fho_phys32(T + 0xf8, &ok));
		} else {
			fprintf(stderr, "[FAULT-HANDOFF] BLUE-TASK NOT-CAPTURED (no latch)\n");
		}
		if (!ok) fprintf(stderr, "[FAULT-HANDOFF] WARNING some kernel cells were outside RAM and read as 0\n");
	}
	/* (c) $AF0 without the UI-AUTH CPU snapshot: UI-AUTH copies its state only from a
	 * later DR callback on the CPU thread, so when no 68k DR callback runs in the 250 ms
	 * exit window it prints SNAPSHOT UNAVAILABLE and zero candidate_AF0 rows.  Read the
	 * word directly instead (NATMEM physical view and the EMU view the arena uses). */
	if (RAMBaseHost && RAMSize > 0xaf2) {
		const uint16_t nat = (uint16_t)((RAMBaseHost[0xaf0] << 8) | RAMBaseHost[0xaf1]);
		const uint8_t *emu = ns_m18_natmem_emu_base ? (uint8_t *)(uintptr_t)(ns_m18_natmem_emu_base + 0xaf0) : NULL;
		if (emu)
			fprintf(stderr, "[FAULT-HANDOFF] AF0 DSErrCode nat=%04x emu=%04x (exit-time RAM read; records the "
			        "last value, not transitions)\n", nat, (unsigned)((emu[0] << 8) | emu[1]));
		else
			fprintf(stderr, "[FAULT-HANDOFF] AF0 DSErrCode nat=%04x emu=UNAVAILABLE\n", nat);
	}
	/* 68k frames carrying the probe's fault address, and NK console "Blue task" lines. */
	if (RAMBaseHost) {
		NsHandoffFrameHit hits[32]; uint64_t raw = 0;
		const unsigned n = ns_handoff_scan_frames(RAMBaseHost, RAMSize, 0x10000080u, hits, 32, &raw);
		fprintf(stderr, "[FAULT-HANDOFF] FRAME-SCAN fault=10000080 raw_word_hits=%llu frame_shaped=%u\n",
		        (unsigned long long)raw, n);
		for (unsigned i = 0; i < n && i < 32; ++i) {
			const uint32_t f = hits[i].frame;
			bool fok = true;
			fprintf(stderr, "[FAULT-HANDOFF] FRAME kind=$%X at=%08x fmtvec=%04x words=%08x %08x %08x %08x\n",
			        hits[i].kind, f, hits[i].fmtvec, ns_fho_phys32(f, &fok), ns_fho_phys32(f + 4, &fok),
			        ns_fho_phys32(f + 8, &fok), ns_fho_phys32(f + 12, &fok));
		}
		uint32_t offs[8];
		const unsigned c = ns_handoff_scan_console(RAMBaseHost, RAMSize, offs, 8);
		fprintf(stderr, "[FAULT-HANDOFF] NK-CONSOLE blue_task_lines=%u (0 is a measurement only if the "
		        "console ring holds boot text: see 'Hello from the builtin' in a RAM dump)\n", c);
		for (unsigned i = 0; i < c && i < 8; ++i) {
			char line[161]; unsigned j = 0;
			for (; j < 160 && offs[i] + j < RAMSize; ++j) {
				const uint8_t ch = RAMBaseHost[offs[i] + j];
				if (ch < 0x20 || ch >= 0x7f) break;
				line[j] = (char)ch;
			}
			line[j] = 0;
			fprintf(stderr, "[FAULT-HANDOFF] NK-CONSOLE at=%08x \"%s\"\n", offs[i], line);
		}
	}
	fflush(stderr);
}
static inline bool ns_fault_handoff_armed(void)
{
	/* Resolved once, normally from ns_vm_fault_instruments_arm() at init_emul_ppc so the
	 * ARMED receipt and the exit report exist even on a run that never takes a DSI (the
	 * branch resolved lazily on the first DSI, so a DSI-free run printed nothing at all,
	 * which reads as "not armed" rather than NOT-LATCHED).  Exactly "1" arms. */
	if (__builtin_expect(s_fho_armed < 0, 0)) {
		const char *e = getenv("NS_FAULT_HANDOFF_RING");
		s_fho_armed = (e && strcmp(e, "1") == 0) ? 1 : 0;
		if (s_fho_armed) {
			ns_handoff_reset(&s_fho_ring);
			fprintf(stderr, "[FAULT-HANDOFF] ARMED latch=first-post-publish-DSI@6806e3f8 distinct=%u+%u tail=%u "
			        "(#1603; observation only, no copy gates; RAM image via NS_EXIT_RAMDUMP)\n",
			        NS_HO_DISTINCT, NS_HO_DISTINCT, NS_HO_TAIL);
			NSExitDumpRegisterNamed("fault_handoff_report", ns_fault_handoff_report);
		} else if (e && *e) {
			fprintf(stderr, "[FAULT-HANDOFF] NOT-ARMED (unrecognised value '%s'; expected 1)\n", e);
		}
		fflush(stderr);
	}
	return s_fho_armed == 1;
}
static NsHandoffRec ns_fho_rec(uint32_t lane, uint32_t pc, const powerpc_registers *r)
{
	NsHandoffRec rec;
	memset(&rec, 0, sizeof rec);
	rec.lane = lane; rec.pc = pc; rec.ms = s_fho_now_ms;
	rec.r24 = r->gpr[24]; rec.msr = r->msr; rec.srr0 = r->srr0; rec.srr1 = r->srr1; rec.dar = r->dar;
	rec.dsisr = r->dsisr; rec.sprg0 = r->sprg[0]; rec.r1 = r->gpr[1]; rec.r3 = r->gpr[3]; rec.r8 = r->gpr[8];
	rec.lr = r->lr;
	/* At ExceptionMemRetried the enable test is `lwz r9,EWA.Enables(r1)` with r1 = SPRG0:
	 * record the mask the kernel is about to test (block entry, before the load). */
	if (pc == 0x00f12980u) { bool ok = true; rec.aux = ns_fho_phys32(r->sprg[0] - 0xc, &ok); }
	return rec;
}
/* DSI path (FaultPrepared only). */
static void ns_fault_handoff_dsi(uint32_t dar, uint32_t fault_pc, uint32_t dsisr, const powerpc_registers *r)
{
	if (!ns_fault_handoff_armed() || ns_m18_vm_shadow_active_flag == 0) return;
	if (!s_fho_kdp) { s_fho_kdp = r->sprg[0]; s_fho_kdp_src_pc = fault_pc; }
	if (!ns_fault_handoff_latched) {
		if (fault_pc != 0x6806e3f8u) { s_fho_post_dsi_before_latch++; return; }
		s_fho_t0_ns = ns_fho_mono_ns();
		bool ok = true;
		s_fho_curtask = ns_fho_phys32(r->sprg[0] - 0x8, &ok);
		ns_fault_handoff_latched = 1;
		fprintf(stderr, "[FAULT-HANDOFF] LATCHED pc=%08x dar=%08x msr=%08x sprg0=%08x curtask=%08x\n",
		        fault_pc, dar, r->msr, r->sprg[0], s_fho_curtask);
		fflush(stderr);
	}
	NsHandoffRec rec = ns_fho_rec(NS_HO_LANE_DSI, fault_pc, r);
	rec.dar = dar; rec.dsisr = dsisr;
	ns_handoff_note(&s_fho_ring, rec);
}
static uint64_t ns_fho_now_ms_exact(void)
{
	const uint64_t now = ns_fho_mono_ns();
	return now > s_fho_t0_ns ? (now - s_fho_t0_ns) / 1000000ull : 0;
}
static void ns_fho_prev68k(uint32_t out[8])
{
	for (unsigned k = 0; k < 8; ++k) out[k] = s_fho_r24_hist[(s_fho_r24_hist_head + 8 - 1 - k) % 8];
}
/* Arena-lane additions, called for every interpreted arena instruction after the latch
 * (before it executes).  Each piece is bounded: fixed-size records, counters beyond. */
static void ns_fault_handoff_arena68k(uint32_t pc, const powerpc_registers *r)
{
	const uint32_t r24 = r->gpr[24];
	/* B-RTE: ROM 0x5036d6f8 `mtlr r3` with r3 = [r31+0x15c] loaded at d6f0 (see NsFhoBrteRec). */
	if (pc == 0x6806d6f8u) {
		if (s_fho_brte_n < 8) {
			NsFhoBrteRec &v = s_fho_brte[s_fho_brte_n];
			const uint32_t f = r->gpr[31];
			v.seq = s_fho_ring.notes; v.ms = ns_fho_now_ms_exact(); v.r3 = r->gpr[3]; v.r1 = r->gpr[1]; v.r24 = r24;
			v.fpc = ReadMacInt32(f + 0x184); v.flr = ReadMacInt32(f + 0x18c); v.fflags = ReadMacInt32(f + 0x140);
		}
		if (r->gpr[3] == 0) s_fho_brte_zero_n++;
		s_fho_brte_n++;
	}
	/* Vector dispatch: ROM 0x5036d7dc `sth r6,6(r1)` completes the frame; at d7e0 r1 = a7,
	 * r6 = format/vector word, r7 = vector offset, r28 = VBR, r24 = handler. */
	if (pc == 0x6806d7e0u) {
		const uint32_t a7 = r->gpr[1];
		if (s_fho_vec_n < 8) {
			NsFhoVecRec &v = s_fho_vec[s_fho_vec_n];
			v.seq = s_fho_ring.notes; v.ms = ns_fho_now_ms_exact(); v.a7 = a7; v.fmtvec = r->gpr[6] & 0xffffu;
			v.vecoff = r->gpr[7]; v.vbr = r->gpr[28]; v.target = r24;
			memset(v.frame, 0, sizeof v.frame);
			if (RAMBaseHost && (uint64_t)a7 + sizeof v.frame <= RAMSize) memcpy(v.frame, RAMBaseHost + a7, sizeof v.frame);
		}
		s_fho_vec_n++;
		if (!s_fho_p420.base && r->gpr[7] == 8u && RAMBaseHost && (uint64_t)r24 + 12 <= RAMSize &&
		    r24 >= 0x4448u && ns_handoff_p420_sig_ok(RAMBaseHost + r24))
			s_fho_p420.base = r24 - 0x4448u;
	}
	if (r24 != s_fho_p420.last_r24) {
		ns_handoff_p420_step(&s_fho_p420, r24);
		if (r24 >= 0x500049b0u && r24 < 0x500049d0u && (s_fho_r24_hist[(s_fho_r24_hist_head + 7) % 8] < 0x500049b0u ||
		                                                  s_fho_r24_hist[(s_fho_r24_hist_head + 7) % 8] >= 0x500049d0u)) {
			if (s_fho_romvec_n < 4) {
				NsFhoAf0Rec &v = s_fho_romvec[s_fho_romvec_n];
				v.seq = s_fho_ring.notes; v.ms = ns_fho_now_ms_exact(); v.r24 = r24; v.pc = pc; v.from = v.to = 0;
				ns_fho_prev68k(v.prev);
			}
			s_fho_romvec_n++;
		}
		s_fho_r24_hist[s_fho_r24_hist_head] = r24;
		s_fho_r24_hist_head = (s_fho_r24_hist_head + 1) % 8;
	}
	if (RAMBaseHost && RAMSize > 0xaf2) {
		const uint16_t af0 = (uint16_t)((RAMBaseHost[0xaf0] << 8) | RAMBaseHost[0xaf1]);
		if (!s_fho_af0_init) { s_fho_af0_init = true; s_fho_af0_last = af0; s_fho_af0[0].from = af0; }
		else if (af0 != s_fho_af0_last) {
			if (s_fho_af0_n < 8) {
				NsFhoAf0Rec &v = s_fho_af0[s_fho_af0_n];
				v.seq = s_fho_ring.notes; v.ms = ns_fho_now_ms_exact(); v.from = s_fho_af0_last; v.to = af0;
				v.r24 = r24; v.pc = pc; ns_fho_prev68k(v.prev);
			}
			s_fho_af0_n++;
			s_fho_af0_last = af0;
		}
	}
}
/* Execution hooks (ppc-cpu.cpp), called only while latched. */
extern "C" void ns_fault_handoff_note_exec(unsigned lane, uint32_t pc, const powerpc_registers *r)
{
	NsHandoffRing &g = s_fho_ring;
	if ((g.notes & 4095u) == 0) {
		const uint64_t now = ns_fho_mono_ns();
		s_fho_now_ms = now > s_fho_t0_ns ? (now - s_fho_t0_ns) / 1000000ull : 0;
	}
	if (lane == NS_HO_LANE_ARENA68K)
		ns_fault_handoff_arena68k(pc, r);
	if (__builtin_expect(pc < 0x200u, 0)) {
		if (s_fho_lowpc_n < 4) {
			NsFhoLowpcRec &v = s_fho_lowpc[s_fho_lowpc_n];
			v.seq = g.notes; v.ms = ns_fho_now_ms_exact(); v.pc = pc; v.lr = r->lr; v.r3 = r->gpr[3];
			v.r24 = r->gpr[24]; v.lane = lane;
		}
		s_fho_lowpc_n++;
	}
	/* Arena instructions: one record per 68k step (r24 change) unless the PC is a
	 * named arena landmark; the rest only feed the live witness counters. */
	if (lane == NS_HO_LANE_ARENA68K && r->gpr[24] == g.last_r24 &&
	    (pc < 0x6806d000u || pc >= 0x6806f000u || ns_handoff_landmark_index(pc) < 0)) {
		g.notes++; g.notes_by_lane[NS_HO_LANE_ARENA68K]++;
		return;
	}
	ns_handoff_note(&g, ns_fho_rec(lane, pc, r));
}


/* Arming entry point for the two default-off VM fault instruments above, called once from
 * init_emul_ppc (sheepshaver_glue.cpp) before guest execution.  WHY here rather than lazily
 * on the first DSI: an arm that never takes a DSI must still print its ARMED receipt and its
 * exit report, or its silence is indistinguishable from "the env var was not passed". */
extern "C" void ns_vm_fault_instruments_arm(void)
{
	ns_dsi_band_arm();
	ns_q7_arm();
	(void)ns_fault_handoff_armed();
}

/* ---- #1620 T8: NS_FATAL_EXIT_DUMPS=1 (default OFF) -------------------------
 *
 * WHY (technical). Every [GUEST-DATA-MMU] FATAL ends in abort(); the tree has no
 * SIGABRT handler, so no atexit report runs. #1620 T6/T6r lost the whole
 * VM-SEL-CENSUS POST block (selector totals, TAIL, SILENCE window) and could
 * not report its last $FE06 arrivals.
 * WHY (plain). The runs that reach a new wall are exactly the runs whose
 * end-of-run readouts we most need, and the abort threw them away.
 *
 * OPTIONAL FIXED FALLBACKS, in this order, on the CPU thread before abort().
 * Explicitly registered reports run first in registry LIFO order; their exact
 * callback identities below are then skipped to avoid duplicate output:
 *   1. ns_vm_selector_census_fatal_dump() -> ns_vm_selector_census_summary().
 *      Self-gated: prints nothing unless NS_VM_SELECTOR_CENSUS armed it.
 *   2. ns_edp_redirect_report(stderr) (prints SUMMARY armed=0 when not armed; its
 *      host-page probes print UNMEASURED rather than fault on an unmapped page).
 *   3. guest_data_mmu_live_host_aperture_report() (gate summary or gate=off).
 *   4. ns_arena_past_ram_fault_report() ONLY IF NS_M18_ARENA_PAST_RAM_FAULT was
 *      evaluated (the same condition that registers it for normal exit).
 *   5. ns_dsi_band_report() ONLY IF NS_DSI_BAND_CENSUS=1 armed it.
 *   6. ns_fault_handoff_report() ONLY IF NS_FAULT_HANDOFF_RING=1 armed it (prints
 *      NOT-LATCHED itself when the latch never fired).
 *   7. ns_mrt_report() ONLY IF NS_MEMRETRY_TOKEN_ROUTE or the bank0 floor made it track
 *      (#1621 Option 1).
 *   8. ns_realm_split_report() ALWAYS (#1653 A1). It is not gated, and it prints
 *      NO-DENOMINATOR rather than 0%% when nothing was classified.
 * Registered diagnostics also run independently of NS_FATAL_EXIT_DUMPS (#2312),
 * before abort and before any memory release, including armed NS_EXIT_RAMDUMP.
 * Only explicit NS_EXIT_DUMP/RegisterNamed callbacks are eligible: bare atexit,
 * [DUMP-DONE], NoRescue and foreign-image handlers remain excluded. This is a
 * controlled CPU-thread abort, not arbitrary fatal/signal safety. The fixed list
 * skips callbacks already rescued by the registry, retaining unregistered fallbacks.
 * COST. Only on this fatal path: a once-latch and the registered reports' own cost.
 * Reentry never repeats the dispatch; abort itself and guest semantics are unchanged. */
/* WP3 Stage 3 (#3116) DSI entry plan. Kept above the fatal-exit-dump block on purpose:
 * tools/test_fatal_exit_dumps.py compiles the span from the selector-census extern to
 * the "Consume the sealed DSI outcome" comment on its own, without the WP3 headers. */
static ExcEntryPlan dsi_exception_entry_plan(
	const newsheep::nkdr::internal::GuestDsiLiveDeliveryPlan &plan)
{
	/* Foreign realm (guest_vec_route.h): physical 0x300, whose stub saves r1/LR itself. */
	auto entry = plan.guest_vector()
		? ExcEntryPlan({plan.srr0(), plan.srr1(), plan.msr(), plan.handler_pc()})
		: ExcEntryPlan::with_sprg_save(
			{plan.srr0(), plan.srr1(), plan.msr(), plan.handler_pc()}, plan.sprg1(), plan.sprg2());
	entry.writes |= ExcEntryPlan::WriteDarDsisr;
	entry.dar = plan.dar();
	entry.dsisr = plan.dsisr();
	return entry;
}

extern "C" void ns_vm_selector_census_fatal_dump(void);   /* ppc-cpu.cpp */
static int s_fatal_exit_dumps = -1;
__attribute__((constructor)) static void ns_fatal_exit_dumps_arm(void)
{
	const char *e = getenv("NS_FATAL_EXIT_DUMPS");
	s_fatal_exit_dumps = (e && strcmp(e, "1") == 0) ? 1 : 0;
	if (s_fatal_exit_dumps)
		fprintf(stderr, "[FATAL-EXIT-DUMPS] ARMED (#1620 T8): a [GUEST-DATA-MMU] FATAL "
		        "runs vm_selector_census_summary, edp_redirect_report, "
		        "host_aperture_report, arena_past_ram_fault_report(if evaluated), "
		        "dsi_band_report(if armed), fault_handoff_report(if armed), "
		        "memretry_token_report(if tracking) before abort()\n");
}
static void ns_fatal_exit_dumps(const char *site)
{
	static uint8_t entered = 0;
	if (__atomic_test_and_set(&entered, __ATOMIC_SEQ_CST)) {
		fprintf(stderr, "[FATAL-EXIT-DUMPS] RE-ENTERED site=%s: reports not re-run\n", site);
		fflush(stderr);
		return;
	}
	/* The CPU has reached a controlled fail-stop with RAM still mapped. Abort
	 * skips libc's chain, so rescue registered diagnostics even when the optional
	 * fixed list is off; never enter generic teardown from this thread. */
	NSExitDumpRunFatalRegistered(site);
	/* The FP recorder once-guards its report, including the registered callback. */
	if (__builtin_expect(ns_fptb_hook_fatal != 0, 0))
		ns_fptb_hook_fatal(site);
	if (s_fatal_exit_dumps != 1)
		return;
	fprintf(stderr, "[FATAL-EXIT-DUMPS] BEGIN site=%s reports=vm_selector_census_summary,"
	        "edp_redirect_report,host_aperture_report,arena_past_ram_fault_report:%s,"
	        "dsi_band_report:%s,fault_handoff_report:%s,realm_split_report:always\n",
	        site, s_arena_past_ram_fault_armed >= 0 ? "evaluated" : "never-evaluated(skipped)",
	        s_dsi_band_armed == 1 ? "armed" : "not-armed(skipped)",
	        s_fho_armed == 1 ? "armed" : "not-armed(skipped)");
	fflush(stderr);
	ns_vm_selector_census_fatal_dump();
	fflush(stderr);
	ns_edp_redirect_report(stderr);
	ns_irp_redirect_report(stderr);
	newsheep::nkdr::internal::guest_data_mmu_live_host_aperture_report();
	if (s_arena_past_ram_fault_armed >= 0 && !NSExitDumpWasRun(ns_arena_past_ram_fault_report))
		ns_arena_past_ram_fault_report();
	if (s_dsi_band_armed == 1 && !NSExitDumpWasRun(ns_dsi_band_report))
		ns_dsi_band_report();
	if (s_fho_armed == 1 && !NSExitDumpWasRun(ns_fault_handoff_report))
		ns_fault_handoff_report();
	if (s_mrt_registered && !NSExitDumpWasRun(ns_mrt_report))
		ns_mrt_report();   /* #1621 Option 1: both arms when tracking */
	if (!NSExitDumpWasRun(ns_realm_split_report))
		ns_realm_split_report(); /* retain the unregistered empty-domain fallback */
	fprintf(stderr, "[FATAL-EXIT-DUMPS] END site=%s (abort follows)\n", site);
	fflush(stderr);
}

/* Consume the sealed DSI outcome in the instruction member itself, where the
 * protected PC is available. FaultPrepared is a completed exception entry,
 * not a failed load/store: its handler PC is the final commit marker. */
#define PPC_CANONICAL_DR1_REQUIRE_COMPLETED(OUTCOME, RESULT, ACCESS_EA, WIDTH)                       \
	if (NsNkCopyDsisrForceAdmitRequested() &&                                        \
	    NsNkCopyDsisrIsForcedSite(pc(), opcode)) {                                    \
		/* #1170 Task-1.0/round-2 RESEARCH INSTRUMENT: this call reached      \
		 * canonical DR1 ONLY because NS_M18_NK_COPY_DSISR_FORCE_ADMIT        \
		 * overrode admission for this exact whitelisted (pc, opcode) --      \
		 * there is no real fault-chain retry/completion contract for it.    \
		 * Record this observation against the bounded record-and-continue   \
		 * state (ns_nk_copy_dsisr_trace.h's NsNkCopyDsisrForceAdmitObserve   \
		 * -- at most N distinct sites, or a wall-clock ceiling, whichever    \
		 * comes first) and fail closed the moment either bound is exceeded: \
		 * never let the guest resume past an admission this instrument, not \
		 * a designed contract, granted, for more than that bounded window.  \
		 * This is the same fail-closed abort() convention used below for a  \
		 * genuinely unrecognized outcome -- reused, not reinvented. */      \
		const NsNkCopyDsisrForceAdmitState ns_nk_copy_admit =                          \
			NsNkCopyDsisrForceAdmitObserve(pc());                                        \
		if (ns_nk_copy_admit.bound_exceeded) {                                          \
			fprintf(stderr, "[NK-COPY-DSISR-FORCE-ADMIT] FATAL (by design) "           \
			        "reason=distinct-site-or-timeout-bound-exceeded "                  \
			        "pc=%08x op=%08x distinct_sites=%zu/%zu "                          \
			        "elapsed_s=%ld/%ld, stopping\n", pc(), opcode,                     \
			        ns_nk_copy_admit.distinct_count, ns_nk_copy_admit.max_sites,        \
			        ns_nk_copy_admit.elapsed_s, ns_nk_copy_admit.timeout_s);            \
			fflush(stderr); abort();                                                    \
		}                                                                              \
		/* #1170 round-2 red-team fix: a per-(site, page) repeat-fault stop     \
		 * (design doc S3/S4's "retry without guest mapping production" hard-  \
		 * stop condition -- see ns_nk_copy_dsisr_trace.h's                    \
		 * NsNkCopyDsisrForceAdmitTrackRepeat for the full rationale and the   \
		 * real fault-storm measurement that made this necessary). Distinct   \
		 * from the bound-exceeded abort above: this fires on the SEMANTIC    \
		 * signal that the guest is not converging, not on a raw count/time   \
		 * ceiling, and is reported with its own tag so a reader of the log   \
		 * or the evidence manifest cannot conflate the two stop causes. */   \
		const bool ns_nk_copy_is_fault_prepared =                                      \
			(OUTCOME).status() == newsheep::nkdr::internal::                            \
			                        GuestDsiLiveOutcomeStatus::FaultPrepared &&          \
			(OUTCOME).has_delivery_plan();                                               \
		const uint32_t ns_nk_copy_repeat_dar = ns_nk_copy_is_fault_prepared ?           \
			(OUTCOME).delivery_plan().dar() : 0u;                                        \
		const NsNkCopyDsisrRepeatFaultState ns_nk_copy_repeat =                         \
			NsNkCopyDsisrForceAdmitTrackRepeat(pc(), ns_nk_copy_repeat_dar,              \
			        ns_nk_copy_is_fault_prepared);                                       \
		if (ns_nk_copy_repeat.repeat_fault_stop) {                                      \
			fprintf(stderr, "[NK-COPY-DSISR-FORCE-ADMIT] FATAL (by design) "           \
			        "reason=repeat-fault-without-progress "                            \
			        "pc=%08x op=%08x page=%08x -- same (site, page) faulted again "    \
			        "with no intervening successful non-faulting access to this "      \
			        "site (design doc S3/S4 retry-without-mapping-production "         \
			        "stop condition), stopping\n", pc(), opcode, ns_nk_copy_repeat.page); \
			fflush(stderr); abort();                                                    \
		}                                                                              \
		if (ns_nk_copy_is_fault_prepared) {                                            \
			if (ns_nk_copy_admit.is_new_site) {                                          \
				const newsheep::nkdr::internal::GuestDsiLiveDeliveryPlan &plan =            \
					(OUTCOME).delivery_plan();                                                \
				fprintf(stderr, "[NK-COPY-DSISR-FORCE-ADMIT] observed site %zu/%zu "      \
				        "(elapsed_s=%ld/%ld) pc=%08x op=%08x dsisr=%08x dar=%08x "         \
				        "handler_pc=%08x -- continuing (bounded)\n",                       \
				        ns_nk_copy_admit.distinct_count, ns_nk_copy_admit.max_sites,        \
				        ns_nk_copy_admit.elapsed_s, ns_nk_copy_admit.timeout_s, pc(),       \
				        opcode, plan.dsisr(), plan.dar(), plan.handler_pc());               \
			}                                                                              \
			/* NsNkCopyDsisrTraceOnFault is NOT called here -- the ordinary       \
			 * FaultPrepared handling a few lines below (the pre-existing,        \
			 * force-admit-independent branch) calls it unconditionally for      \
			 * every FaultPrepared outcome, forced-admit or not. Calling it       \
			 * here too was the round-2 red-team's double-print bug: every real  \
			 * fault was logged twice (once here, once below), inflating what    \
			 * looked like "6 clean observations" into a 10,904-line storm that  \
			 * was actually 5,452 real deliveries (measured directly from the   \
			 * round-2 boot.log -- see ns_nk_copy_dsisr_trace.h's repeat-fault   \
			 * stop comment for the exact per-site breakdown). */                \
		} else if (ns_nk_copy_admit.is_new_site) {                                     \
			fprintf(stderr, "[NK-COPY-DSISR-FORCE-ADMIT] observed site %zu/%zu "         \
			        "(elapsed_s=%ld/%ld) pc=%08x op=%08x status=%u (no fault) -- "        \
			        "continuing (bounded)\n", ns_nk_copy_admit.distinct_count,             \
			        ns_nk_copy_admit.max_sites, ns_nk_copy_admit.elapsed_s,                \
			        ns_nk_copy_admit.timeout_s, pc(), opcode,                              \
			        static_cast<unsigned>((OUTCOME).status()));                            \
		}                                                                              \
		/* Bound not yet exceeded: fall through to the ordinary handling      \
		 * below so a FaultPrepared outcome is actually delivered to the     \
		 * guest (its own real DSI handler resolves it) and a Completed      \
		 * outcome is accepted normally -- this is what "continue" means.    \
		 */                                                                            \
	}                                                                                 \
	if ((OUTCOME).status() == newsheep::nkdr::internal::                            \
	                            GuestDsiLiveOutcomeStatus::FaultPrepared &&          \
	    (OUTCOME).has_delivery_plan()) {                                             \
		const newsheep::nkdr::internal::GuestDsiLiveDeliveryPlan &plan =               \
			(OUTCOME).delivery_plan();                                                   \
		ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_DSI);                                 \
		ns_dsi_band_note(plan.dar(), pc(), regs().msr);                                \
		ns_q7_dsi_note(pc(), plan.dar(), plan.handler_pc());   /* #1621 Q7 */          \
		if (__builtin_expect(ns_fptb_hook_dsi != 0, 0))   /* #1937 FP-TBSTORE T1 */     \
			ns_fptb_dsi_trigger(plan.dar(), plan.dsisr(), pc(), regs_ptr());         \
		ns_fault_handoff_dsi(plan.dar(), pc(), plan.dsisr(), &regs());                 \
		ns_mrt_dsi_note(pc(), (uint32_t)(ACCESS_EA), (uint32_t)(WIDTH), regs().msr,     \
		        plan.dar(), plan.dsisr(), plan.handler_pc());   /* #1621 Option 1 */     \
		ns_m18_htab_fault_trace("dsi-macro", pc(), plan.dar(), 0, regs().msr,           \
		        plan.dsisr(), sprg_reg(3), plan.handler_pc());                            \
		/* #1170 Task-1.0 (read-only, default-OFF): capture the real DSISR at   \
		 * first fault for one of the 57 admitted copy sites and predict which  \
		 * of the two live completion branches it takes -- see                  \
		 * ns_nk_copy_dsisr_trace.h. pc() here is still the ORIGINAL faulting   \
		 * PC (the assignment to the handler PC happens below); this must never \
		 * become a gating input, only an observation. */                       \
		NsNkCopyDsisrTraceOnFault(pc(), opcode, plan.dsisr(), plan.dar(),              \
		        plan.handler_pc());                                                     \
		/* #1170 Task-1a (read-only, default-OFF): record a "before" HTAB/PTE \
		 * fingerprint of the faulting EA, matched later at this same origin  \
		 * PC's eventual Completed outcome -- see                             \
		 * ns_htab_pte_snapshot_trace.h. Not scoped to the 57 copy sites: it  \
		 * verifies the new primitive against any ordinary canonical-DR1 DSI. \
		 * The DSISR store bit (0x02000000) is a real captured value, not an  \
		 * inferred/synthesized write flag. */                                \
		NsHtabPteSnapshotOnFault(pc(), plan.dar(),                                     \
		        (plan.dsisr() & 0x02000000u) != 0);                                     \
		/* #1170 Task-1 (default-OFF, NS_M18_NK_COPY_ACCESS): admit/classify   \
		 * this fault into the bounded custody chain -- see the                \
		 * ns_nk_copy_access namespace above. pc() is still the ORIGINAL      \
		 * faulting PC; a true no-op for any PC that is neither one of the 57 \
		 * admitted sites nor already inside an open frame. */                 \
		ns_nk_copy_access::fault_applied(regs_ptr(), pc(), opcode, ACCESS_EA, WIDTH, plan);              \
		apply_exception_entry(dsi_exception_entry_plan(plan),                                        \
			"HOST_DSI_COMPOSITE", "canonical_fault_macro");                                          \
		if (__builtin_expect(ns_m18_2337_history_on != 0, false))                    \
			ns_m18_2337_history_note(ns2337::DsiCommit, regs_ptr(), execute_depth,    \
				plan.srr0(), opcode, plan.dar(), plan.dsisr(), plan.handler_pc());    \
		return;                                                                         \
	}                                                                                 \
	if ((OUTCOME).status() != newsheep::nkdr::internal::                            \
	                            GuestDsiLiveOutcomeStatus::Completed ||              \
	    !(OUTCOME).has_transaction_result() ||                                       \
	    (OUTCOME).transaction_result().status !=                                    \
	        newsheep::nkdr::DataTransactionStatus::Completed ||                      \
	    !(OUTCOME).transaction_result().witness.authenticated()) {                   \
		fprintf(stderr, "[GUEST-DATA-MMU] FATAL pc=%08x op=%08x status=%u reject=%u\n",\
		        pc(), opcode, static_cast<unsigned>((OUTCOME).status()),                \
		        static_cast<unsigned>((OUTCOME).reject_cause()));                       \
		ns_fatal_exit_dumps("guest-data-mmu-macro");                                   \
		fflush(stderr); abort();                                                        \
	}                                                                                 \
	ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_COMPLETED);                             \
	ns_mrt_completed_note(pc(), (uint32_t)(ACCESS_EA));   /* #1621 Option 1 */         \
	/* #1170 Task-1a (read-only, default-OFF): if this origin PC has a pending \
	 * "before" fingerprint recorded above, this Completed outcome is exactly \
	 * the retry's closure -- capture "after" and report whether real guest   \
	 * mapping production occurred. No-op (and no pending-table growth) for   \
	 * the overwhelming majority of Completed outcomes that never faulted. */ \
	NsHtabPteSnapshotOnCompleted(pc());                                              \
	ns_nk_copy_access::completed(regs_ptr(), pc(), opcode, ACCESS_EA, WIDTH);                           \
	const newsheep::nkdr::DataTransactionResult &RESULT =                           \
		(OUTCOME).transaction_result()

static inline newsheep::nkdr::DataCompositeTransactionResult
ppc_data_composite_dr1(uint32 ea, uint8 width,
	                   newsheep::nkdr::AccessKind kind, uint32 fault_pc,
	                   const uint8 *bytes)
{
	using namespace newsheep::nkdr;
	DataCompositeAccessRequest request;
	request.source = GuestAddress::claim_effective(
		ea, kind == AccessKind::DataRead
			? AccessIntent::DataRead : AccessIntent::DataWrite);
	request.kind = kind;
	request.width = width;
	request.wrap_32bit = true;
	request.fault_pc = fault_pc;
	if (bytes)
		memcpy(request.bytes, bytes, width);
	return guest_data_mmu_execute_composite_live(request);
}

#define PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(COMPOSITE, EA, BYTES, WIDTH)            \
	if ((COMPOSITE).status == newsheep::nkdr::                                      \
	                            DataTransactionStatus::ArchitecturalFault) {         \
		const newsheep::nkdr::DataTransactionResult &fault =                           \
			(COMPOSITE).fault_result;                                                    \
		const uint32 fault_offset = fault.dar - (EA);                                  \
		const newsheep::nkdr::internal::GuestDsiLiveOutcome fault_outcome =            \
			ppc_data_canonical_dr1(                                                      \
			fault.dar, 1, newsheep::nkdr::GuestByteOrder::BigEndian,                    \
			fault.store_fault ? newsheep::nkdr::AccessKind::DataWrite                    \
			                  : newsheep::nkdr::AccessKind::DataRead, pc(),              \
			fault.store_fault && fault_offset < 32 ? (BYTES)[fault_offset] : 0);          \
		PPC_CANONICAL_DR1_REQUIRE_COMPLETED(fault_outcome, impossible_completed, EA, WIDTH);      \
		fprintf(stderr, "[GUEST-DATA-MMU] FATAL composite fault rerun completed\n");   \
		ns_fatal_exit_dumps("guest-data-mmu-composite-rerun");                          \
		abort();                                                                        \
	}                                                                                 \
	if ((COMPOSITE).status != newsheep::nkdr::DataTransactionStatus::Completed) {    \
		/* #1653: ea/width are printed because without them the PC alone cannot say  \
		 * WHERE the refused access went, and a whole analysis round was spent       \
		 * inferring the EA from the [DATA-TXN-HOST-APERTURE] counters instead. */    \
		fprintf(stderr, "[GUEST-DATA-MMU] FATAL pc=%08x op=%08x ea=%08x width=%u "     \
		        "composite=%u reject=%u\n",                                           \
		        pc(), opcode, (uint32)(EA), (unsigned)(WIDTH),                        \
		        static_cast<unsigned>((COMPOSITE).status),                            \
		        static_cast<unsigned>((COMPOSITE).reject));                           \
		ns_fatal_exit_dumps("guest-data-mmu-composite");                                \
		fflush(stderr); abort();                                                        \
	}                                                                                 \
	ns_mrt_completed_note(pc(), (uint32_t)(EA));   /* #1621 Option 1 */                \
	ns_nk_copy_access::completed(regs_ptr(), pc(), opcode, EA, WIDTH)
#endif

#define DEFINE_MEMORY_HELPER(SIZE)																\
template< bool RX >																				\
struct memory_helper<SIZE, RX>																	\
{																								\
	static inline uint32 load(uint32 instruction_pc, uint32 msr, uint32 ea, const void **served = nullptr) {						\
		return RX ? ppc_data_read_##SIZE##_reversed(instruction_pc, msr, ea) : ppc_data_read_##SIZE(instruction_pc, msr, ea, served); \
	}																							\
	static inline void store(uint32 instruction_pc, uint32 msr, uint32 ea, uint32 value, const void **served = nullptr) {			\
		RX ? ppc_data_write_##SIZE##_reversed(instruction_pc, msr, ea, value) : ppc_data_write_##SIZE(instruction_pc, msr, ea, value, served); \
	}																							\
}

// Byte operands never produce a ContextBlock word receipt.
template<bool RX>
struct memory_helper<1, RX>
{
	static inline uint32 load(uint32 pc, uint32 msr, uint32 ea, const void ** = nullptr)
	{
		return RX ? ppc_data_read_1_reversed(pc, msr, ea) : ppc_data_read_1(pc, msr, ea);
	}
	static inline void store(uint32 pc, uint32 msr, uint32 ea, uint32 value, const void ** = nullptr)
	{
		if (RX)
			ppc_data_write_1_reversed(pc, msr, ea, value);
		else
			ppc_data_write_1(pc, msr, ea, value);
	}
};

DEFINE_MEMORY_HELPER(2);
DEFINE_MEMORY_HELPER(4);

#ifdef SHEEPSHAVER
namespace wp4_ext_trial {
bool context_open=false;
static void context_operand(const powerpc_registers *, unsigned depth, uint32 pc,
							uint32 opcode, uint32 address, uint32 value, const void *served, bool native=false);
static void context_exception(const powerpc_registers *, const ExcTransition &);
}
#endif

template< class OP, class RA, class RB, bool LD, int SZ, bool UP, bool RX >
void powerpc_cpu::execute_loadstore(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 ea = a + b;

#ifdef SHEEPSHAVER
	/* PRE_ACCESS only: observe the CPU before routing/translation or the store.
	 * A row proves this interpreted attempt, never completion or an intended PA. */
	if (!LD && SZ == 4 && !UP && !RX && (opcode >> 26) == 36 &&
	    pc() == 0x68061414u && ea == 0x00000f20u) {
		static const bool enabled = []() {
			const char *trace = getenv("NS_M18_INTERP_F20_CONTEXT");
			const char *engine = getenv("NS_USE_JIT");
			return trace && strcmp(trace, "1") == 0 &&
			       engine && strcmp(engine, "0") == 0;
		}();
		static bool emitted = false; // CPU-thread-only; exact STW specialization.
		if (enabled && !emitted) {
			const uint32 observed_pc = pc();
			const uint32 observed_msr = regs().msr;
			const uint32 observed_sdr1 = regs().sdr1;
			const uint32 rs = rS_field::extract(opcode);
			const uint32 source = gpr(rs);
			static const bool query_enabled = []() {
				const char *v = getenv("NS_M18_INTERP_F20_WRITE_QUERY");
				return v && strcmp(v, "1") == 0;
			}();
			const bool query = query_enabled && opcode == 0x90900000u && rs == 4;
			uint32 observed_sr0 = 0, observed_dbat[8] = {};
			if (query) {
				observed_sr0 = regs().sr[0];
				for (unsigned i = 0; i < 8; ++i)
					observed_dbat[i] = regs().bat[8 + i];
			}
			emitted = true;
			fprintf(stderr, "[INTERP-F20-CONTEXT] boundary=PRE_ACCESS "
			        "pc=%08x op=%08x ea=%08x rs=%u source=%08x "
			        "msr=%08x sdr1=%08x\n",
			        observed_pc, opcode, ea, rs, source,
			        observed_msr, observed_sdr1);
			fflush(stderr);
			if (query) {
				// Uncached WRITE side evaluation, not the route consumed by the store.
				fprintf(stderr, "[INTERP-F20-ARCH] sr0=%08x "
				        "dbat0u=%08x dbat0l=%08x dbat1u=%08x dbat1l=%08x "
				        "dbat2u=%08x dbat2l=%08x dbat3u=%08x dbat3l=%08x\n",
				        observed_sr0, observed_dbat[0], observed_dbat[1],
				        observed_dbat[2], observed_dbat[3], observed_dbat[4],
				        observed_dbat[5], observed_dbat[6], observed_dbat[7]);
				fflush(stderr);
				using newsheep::admission::EvaluationStatus;
				const newsheep::admission::SpanEvaluation q =
					newsheep::nkdr::guest_data_mmu_live_evaluate_span(
						0x00000f20u, 4, VM_DATA_WRITE);
				const unsigned status = static_cast<unsigned>(q.status);
				static const char *const names[] = {
					"PermittedIdentity", "PermittedTranslation", "ArchitecturalFault",
					"InvalidInput", "ReaderFailure", "ReaderBudgetFailure"};
				const bool permitted_status = q.status == EvaluationStatus::PermittedIdentity ||
					q.status == EvaluationStatus::PermittedTranslation;
				const bool range_valid = status < 6 && q.status != EvaluationStatus::InvalidInput &&
					q.range_count == 1 && q.ranges[0].ea == 0xf20u &&
					q.ranges[0].width == 4 && q.ranges[0].walk.ea == 0xf20u &&
					q.first_failure == (permitted_status ? 0xffu : 0u);
				// InvalidInput can discard a provisional walk after final revalidation.
				// Its returned zero read count is not proof no physical reads happened.
				fprintf(stderr, "[INTERP-F20-WRITE] status=%s status_id=%u "
				        "range_count=%u first_failure=%u returned_attempted_reads=%u "
				        "range_valid=%u\n", status < 6 ? names[status] : "Unknown", status,
				        unsigned(q.range_count), unsigned(q.first_failure),
				        q.attempted_reads, unsigned(range_valid));
				if (range_valid) {
					const paged_mmu_data_walk_t &w = q.ranges[0].walk;
					const bool permitted = permitted_status &&
						((q.status == EvaluationStatus::PermittedIdentity) == (w.pa == 0xf20u));
					const bool denied = q.status == EvaluationStatus::ArchitecturalFault &&
						w.status == PAGED_MMU_DATA_PROTECTION;
					const bool real = q.status == EvaluationStatus::PermittedIdentity &&
						w.pa == w.ea && w.status == PAGED_MMU_DATA_RESOLVED_REAL &&
						w.bat_pair == 0xffu && w.pte_slot == 0xffu;
					// REAL/BAT/PTE preserve the EA page offset, including denied entries.
					// Reject inconsistent candidates, not physical address zero generally.
					const bool offset_valid = (w.pa & 0xfffu) == (w.ea & 0xfffu);
					const bool bat = ((permitted && w.status == PAGED_MMU_DATA_RESOLVED_BAT) ||
						denied) && offset_valid && w.bat_pair < 4 && w.pte_slot == 0xffu;
					const bool pte = ((permitted && w.status == PAGED_MMU_DATA_RESOLVED_PTE) ||
						denied) && offset_valid && w.pte_slot < 8 && w.bat_pair == 0xffu;
					fprintf(stderr, "[INTERP-F20-WALK] status_id=%u ea=%08x width=4 "
					        "candidate_valid=%u write_permitted=%u\n",
					        unsigned(w.status), w.ea, unsigned(real || bat || pte),
					        unsigned((real || bat || pte) && permitted));
					if (real)
						fprintf(stderr, "[INTERP-F20-CANDIDATE] kind=REAL pa=%08x\n", w.pa);
					else if (bat)
						fprintf(stderr, "[INTERP-F20-CANDIDATE] kind=BAT pa=%08x "
						        "pair=%u upper=%08x lower=%08x pp=%u\n", w.pa,
						        unsigned(w.bat_pair), w.bat_upper, w.bat_lower, unsigned(w.pp));
					else if (pte)
						fprintf(stderr, "[INTERP-F20-CANDIDATE] kind=PTE pa=%08x "
						        "slot=%u secondary=%u pte0_address=%08x pte1_address=%08x "
						        "pte0=%08x pte1=%08x sr=%08x key=%u pp=%u\n",
						        w.pa, unsigned(w.pte_slot), unsigned(w.pte_secondary),
						        w.pte0_address, w.pte1_address, w.pte0, w.pte1,
						        w.relevant_sr, unsigned(w.selected_key), unsigned(w.pp));
				}
				fprintf(stderr, "[INTERP-F20-WRITE-END] evaluation_returned=1\n");
				fflush(stderr);
			}
		}
	}
	/* Table caller context only: live registers before routing/access, not proof
	 * of the complete 68k dispatch copy, store completion or intended backing. */
	if (!LD && SZ == 4 && !UP && !RX && opcode == 0x90910000u &&
	    pc() == 0x68061474u && ea == 0x00000f20u) {
		static const bool table_enabled = []() {
			const char *trace = getenv("NS_M18_INTERP_F20_TABLE_CONTEXT");
			const char *engine = getenv("NS_USE_JIT");
			return trace && strcmp(trace, "1") == 0 &&
			       engine && strcmp(engine, "0") == 0;
		}();
		static bool table_emitted = false; // Independent of fill/context/query.
		if (table_enabled && !table_emitted) {
			const uint32 table_pc = pc(), table_op = opcode, table_ea = ea;
			const uint32 table_r4 = gpr(4), table_r17 = gpr(17);
			const uint32 table_r24 = gpr(24), table_r27 = gpr(27);
			const uint32 table_r18 = gpr(18), table_r19 = gpr(19);
			table_emitted = true;
			fprintf(stderr, "[INTERP-F20-TABLE] boundary=PRE_ACCESS "
			        "pc=%08x op=%08x ea=%08x r4=%08x r17=%08x "
			        "r24=%08x r27=%08x r18=%08x r19=%08x\n",
			        table_pc, table_op, table_ea, table_r4, table_r17,
			        table_r24, table_r27, table_r18, table_r19);
			fflush(stderr);
		}
	}
	/* Once the authenticated VM shadow is published it is also the activation
	 * boundary for canonical DR-on data transactions.  Shadow overlap wins
	 * above this route, while DR-off remains the legacy physical path below.
	 * Do not key correctness to NS_GUEST_DATA_MMU: that switch is a diagnostic,
	 * whereas publication is the guest's proven transition into VM-live state. */
	if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, SZ, LD ? VM_DATA_READ : VM_DATA_WRITE, false, opcode)) {
		using namespace newsheep::nkdr;
		using namespace newsheep::nkdr::internal;
		if ((ea >> 12) !=
		    ((static_cast<uint64>(ea) + SZ - 1u) >> 12)) {
			uint8 bytes[32] = {};
			const uint32 store = LD ? 0u : operand_RS::get(this, opcode);
			for (unsigned i = 0; i < SZ; ++i) {
				const unsigned shift = RX ? i * 8u : (SZ - 1u - i) * 8u;
				bytes[i] = static_cast<uint8>(store >> shift);
			}
			const DataCompositeTransactionResult composite = ppc_data_composite_dr1(
				ea, SZ, LD ? AccessKind::DataRead : AccessKind::DataWrite,
				pc(), bytes);
			PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, bytes, SZ);
			if (LD) {
				uint32 value = 0;
				for (unsigned i = 0; i < SZ; ++i) {
					const unsigned shift = RX ? i * 8u : (SZ - 1u - i) * 8u;
					value |= uint32(composite.bytes[i]) << shift;
				}
				operand_RD::set(this, opcode, OP::apply(value));
			}
			if (UP)
				RA::set(this, opcode, ea);
			increment_pc(4);
			return;
		}
		DataAccessRequest request;
		request.source = GuestAddress::claim_effective(
			ea, LD ? AccessIntent::DataRead : AccessIntent::DataWrite);
		request.kind = LD ? AccessKind::DataRead : AccessKind::DataWrite;
		request.width = SZ;
		request.byte_order = RX ? GuestByteOrder::LittleEndian
		                        : GuestByteOrder::BigEndian;
		request.fault_pc = pc();
		request.store_value = LD ? 0u : operand_RS::get(this, opcode);

		/* #1621 Option 1 (NS_MEMRETRY_TOKEN_ROUTE=1 only): the NK MemRetry leaf retry of a guest
		 * operand whose EA translates to a frame with no host backing is delivered as a
		 * translation-miss DSI instead of the FATAL below, so the NK takes its nested-fault path
		 * (MemRetryDSI -> 68k bus error) rather than the host aborting.  WHY (plain): a real Mac
		 * cannot abort the host; the guest's own fault handling must see the bad access.
		 * LIMIT: only the scalar loadstore of the access the classifier just token-matched
		 * (same pc and EA); lwarx/stwcx., composite and macro-routed accesses keep the FATAL.
		 * It does NOT establish what the real machine raises for such a PTE (a machine check is
		 * also possible); it is the design consult's chosen stand-in, counted as converted. */
		bool mrt_converted = false;
		const bool mrt_may_convert = ns_mrt_unbacked_may_convert(pc(), ea);
		const GuestDsiLiveOutcome outcome = mrt_may_convert
			? guest_dsi_live_execute_unbacked_as_miss(request, &mrt_converted)
			: guest_dsi_live_execute(request);
		if (__builtin_expect(mrt_converted, 0))
			ns_mrt_note_unbacked(pc(), ea, SZ, outcome.has_delivery_plan()
			        ? outcome.delivery_plan().handler_pc() : 0u, outcome.has_delivery_plan());
		if (outcome.status() == GuestDsiLiveOutcomeStatus::Completed &&
		    outcome.has_transaction_result()) {
			const DataTransactionResult &result = outcome.transaction_result();
			if (result.status != DataTransactionStatus::Completed ||
			    !result.witness.authenticated()) {
				fprintf(stderr,
				        "[GUEST-DATA-MMU] FATAL pc=%08x op=%08x "
				        "reason=completed-without-witness\n", pc(), opcode);
				fflush(stderr);
				ns_fatal_exit_dumps("loadstore-completed-without-witness");
				abort();
			}
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_COMPLETED);
			/* #2337: this is the authenticated transaction outcome, before RD
			 * publication. It is not a claim that the instruction retired. */
			if (__builtin_expect(ns_m18_2337_history_on != 0, false) &&
			    ea >= 0x00eff000u && uint64(ea) + SZ <= 0x01000000ull)
				ns_m18_2337_history_note(ns2337::WindowOutcome, regs_ptr(), execute_depth,
					pc(), opcode, ea, unsigned(outcome.status()),
					result.candidate_present ? result.candidate.common.resolved_pa : 0xffffffffu);
			ns_mrt_completed_note(pc(), ea);   /* #1621 Option 1 */
			if (LD)
				operand_RD::set(this, opcode,
				                OP::apply(static_cast<uint32>(result.load_value)));
			if (!LD && ea == 0x3f91b000u) {
				const uint32 resolved_pa = result.candidate_present
					? result.candidate.common.resolved_pa : 0xffffffffu;
				fprintf(stderr,
				        "[VM-HIGH-DATA] pc=%08x ea=%08x width=%u pa=%08x "
				        "witness=%u completed=1\n",
				        pc(), ea, SZ, resolved_pa,
				        result.witness.authenticated() ? 1u : 0u);
			}
			if (UP)
				RA::set(this, opcode, ea);
			increment_pc(4);
			return;
		}

		if (outcome.status() == GuestDsiLiveOutcomeStatus::FaultPrepared &&
		    outcome.has_delivery_plan()) {
			const GuestDsiLiveDeliveryPlan &plan = outcome.delivery_plan();
			if (__builtin_expect(ns_m18_2337_history_on != 0, false) &&
			    ea >= 0x00eff000u && uint64(ea) + SZ <= 0x01000000ull)
				ns_m18_2337_history_note(ns2337::WindowOutcome, regs_ptr(), execute_depth,
					pc(), opcode, ea, unsigned(outcome.status()), 0xffffffffu);
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_DSI);
			ns_dsi_band_note(plan.dar(), pc(), regs().msr);
			ns_q7_dsi_note(pc(), plan.dar(), plan.handler_pc());   /* #1621 Q7 */
			if (__builtin_expect(ns_fptb_hook_dsi != 0, 0))   /* #1937 FP-TBSTORE T1 */
				ns_fptb_dsi_trigger(plan.dar(), plan.dsisr(), pc(), regs_ptr());
			ns_fault_handoff_dsi(plan.dar(), pc(), plan.dsisr(), &regs());
			ns_mrt_dsi_note(pc(), ea, SZ, regs().msr, plan.dar(), plan.dsisr(),
			                plan.handler_pc());   /* #1621 Option 1 */
			ns_m18_htab_fault_trace("dsi-loadstore", pc(), plan.dar(), SZ, regs().msr,
			        plan.dsisr(), sprg_reg(3), plan.handler_pc());
			/* Publish the precise exception as one CPU-thread transition.  PC is
			 * the commit marker and is written last; no guest handler can run
			 * between these writes.  The faulting RD/store and PC+4 remain
			 * untouched so rfi retries the exact instruction. */
			apply_exception_entry(dsi_exception_entry_plan(plan),
			                      "HOST_DSI_SCALAR", "loadstore_fault");
			if (__builtin_expect(ns_m18_2337_history_on != 0, false))
				ns_m18_2337_history_note(ns2337::DsiCommit, regs_ptr(), execute_depth,
					plan.srr0(), opcode, plan.dar(), plan.dsisr(), plan.handler_pc());
			return;
		}

		/* Rejected and fatal protocol outcomes are never reinterpreted as a
		 * guest DSI or retried through the legacy flat accessor.  A fatal may
		 * follow an endpoint or PTE side effect, so continuing would be worse
		 * than a loud host stop. */
		const DataTransactionResult *failed_result =
			outcome.has_transaction_result()
				? &outcome.transaction_result() : NULL;
		fprintf(stderr,
		        "[GUEST-DATA-MMU] FATAL pc=%08x op=%08x ea=%08x width=%u msr=%08x "
		        "status=%u reject=%u "
		        "hasResult=%u hasPlan=%u txnStatus=%u txnReject=%u txnFault=%u\n",
		        pc(), opcode, ea, SZ, regs().msr,
		        static_cast<unsigned>(outcome.status()),
		        static_cast<unsigned>(outcome.reject_cause()),
		        failed_result ? 1u : 0u,
		        outcome.has_delivery_plan() ? 1u : 0u,
		        failed_result ? static_cast<unsigned>(failed_result->status) : 0u,
		        failed_result ? static_cast<unsigned>(failed_result->reject) : 0u,
		        failed_result ? static_cast<unsigned>(failed_result->fault) : 0u);
		fflush(stderr);
		ns_fatal_exit_dumps("loadstore");
		abort();
	}
#endif

#ifdef SHEEPSHAVER
 // Raw decoder/register arguments only. Signed-half identity is mechanical
 // PPC specialization, not an inferred 68k opcode or r24-minus-two fetch.
 const bool lodr_on=LD && ns_lodr_value_enabled();
 NsLodrValueContext lodr_context={};
 if(lodr_on) {
  lodr_context.cpu=(uintptr_t)this; lodr_context.depth=execute_depth;
  lodr_context.pc=pc(); lodr_context.opcode=opcode; lodr_context.ea=ea;
  lodr_context.msr=regs().msr; lodr_context.width=SZ;
  lodr_context.ra=(opcode>>16)&31; lodr_context.rb=(opcode>>11)&31; lodr_context.rd=(opcode>>21)&31;
  lodr_context.old_ra=gpr(lodr_context.ra); lodr_context.old_rb=gpr(lodr_context.rb); lodr_context.old_rd=gpr(lodr_context.rd);
  const unsigned major=opcode>>26, xo=(opcode>>1)&1023;
  lodr_context.signed_half=SZ==2 && (major==42 || major==43 || (major==31 && (xo==343 || xo==375)));
  lodr_context.update=UP; lodr_context.reversed=RX;
  lodr_context.raw[0]=gpr(3); lodr_context.raw[1]=gpr(4); lodr_context.raw[2]=gpr(16);
  lodr_context.raw[3]=gpr(24); lodr_context.raw[4]=gpr(27); lodr_context.raw[5]=gpr(29);
 }
 // Off avoids locks and context registration entirely.
 uint64 lodr_sequence=0;
 if(lodr_on) { s_lodr_value_lock.writer_lock(); lodr_sequence=s_lodr_value.begin(lodr_context); s_lodr_value_lock.unlock(); }
 struct LodrCleanup {
  uint64 sequence;
  ~LodrCleanup() { if(sequence) { s_lodr_value_lock.writer_lock(); s_lodr_value.abandon(sequence); s_lodr_value_lock.unlock(); } }
 } lodr_cleanup={lodr_sequence};
#endif

	const void **receipt = nullptr;
#ifdef SHEEPSHAVER
	// Use the ordinary scalar operand after the access and PC advance. A
	// prepared DSI exits above and cannot supply a retired operand.
	const uint32 context_pc = pc();
	uint32 context_value = 0;
	const void *context_host = nullptr;
	if (SZ == 4 && !UP && !RX &&
	    __builtin_expect(wp4_ext_trial::active && wp4_ext_trial::context_open, false) &&
	    wp4_context_return::site_at(context_pc) >= 0)
		receipt = &context_host;
#endif
	if (LD) {
#ifdef SHEEPSHAVER
		ns_actual_tail_scalar_client_begin(pc(), opcode, gpr(24), gpr(27));
#endif
		const uint32 loaded = memory_helper<SZ, RX>::load(pc(), regs().msr, ea, receipt);
#ifdef SHEEPSHAVER
		ns_actual_tail_scalar_client_end();
#endif
		operand_RD::set(this, opcode, OP::apply(loaded));
#ifdef SHEEPSHAVER
		context_value = loaded;
		if(lodr_sequence) { s_lodr_value_lock.writer_lock(); s_lodr_value.rd_commit(lodr_sequence,gpr(lodr_context.rd)); s_lodr_value_lock.unlock(); }
#endif
	}
	else {
		const uint32 stored=operand_RS::get(this, opcode);
		memory_helper<SZ, RX>::store(pc(), regs().msr, ea, stored, receipt);
#ifdef SHEEPSHAVER
		context_value = stored;
#endif
	}

	if (UP)
		RA::set(this, opcode, ea);

#ifdef SHEEPSHAVER
 if(lodr_sequence) { s_lodr_value_lock.writer_lock(); s_lodr_value.finish(lodr_sequence,gpr(lodr_context.ra)); s_lodr_value_lock.unlock(); lodr_cleanup.sequence=0; }
#endif

	increment_pc(4);
#ifdef SHEEPSHAVER
	if (receipt)
		wp4_ext_trial::context_operand(regs_ptr(), execute_depth, context_pc, opcode, ea,
		                               context_value, context_host);
#endif
}

template< class RA, class DP, bool LD >
void powerpc_cpu::execute_loadstore_multiple(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 d = DP::get(this, opcode);
	uint32 ea = a + d;
/*
	// FIXME: generate exception if ea is not word-aligned
	if ((ea & 3) != 0) {
#ifdef SHEEPSHAVER
		D(bug("unaligned load/store multiple to %08x\n", ea));
		increment_pc(4);
		return;
#else
		abort();
#endif
	}
*/
	int r = LD ? rD_field::extract(opcode) : rS_field::extract(opcode);
#ifdef SHEEPSHAVER
	ns_edp_stage6_guard_span(ea, (32 - r) * 4u);
	ppc_native_data_guard(pc(), regs().msr, ea, (32 - r) * 4u, !LD, false);
	ppc_data_arena_shadow_preflight(
		pc(), regs().msr, ea, static_cast<uint32>((32 - r) * 4));
#endif
	while (r <= 31) {
#ifdef SHEEPSHAVER
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 4, LD ? VM_DATA_READ : VM_DATA_WRITE, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			if ((ea >> 12) !=
			    ((static_cast<uint64>(ea) + 3u) >> 12)) {
				uint8 bytes[32] = {};
				if (!LD) {
					const uint32 value = gpr(r);
					bytes[0] = static_cast<uint8>(value >> 24);
					bytes[1] = static_cast<uint8>(value >> 16);
					bytes[2] = static_cast<uint8>(value >> 8);
					bytes[3] = static_cast<uint8>(value);
				}
				const DataCompositeTransactionResult composite =
					ppc_data_composite_dr1(
						ea, 4, LD ? AccessKind::DataRead : AccessKind::DataWrite,
						pc(), bytes);
				PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, bytes, 4);
				if (LD)
					gpr(r) = (uint32(composite.bytes[0]) << 24) |
					         (uint32(composite.bytes[1]) << 16) |
					         (uint32(composite.bytes[2]) << 8) |
					         uint32(composite.bytes[3]);
			} else {
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 4, GuestByteOrder::BigEndian,
				LD ? AccessKind::DataRead : AccessKind::DataWrite, pc(),
				LD ? 0u : gpr(r));
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 4);
			if (LD)
				gpr(r) = static_cast<uint32>(result.load_value);
			}
		} else
#endif
		if (LD)
			gpr(r) = ppc_data_read_4(pc(), regs().msr, ea);
		else
			ppc_data_write_4(pc(), regs().msr, ea, gpr(r));
		r++;
		ea += 4;
	}

	increment_pc(4);
}

#ifdef SHEEPSHAVER
/* #1959 step 2 NS_FP_TBSTORE_WATCH hook (default NULL = off; contract in ns_fp_tbstore_watch.h).
 * Defined in this translation unit so every binary that compiles the interpreter links it. */
ns_fptb_hook_fn ns_fptb_hook_ppc;
/* #1937/#1959 step-3 extension hooks (default NULL = off; contract in ns_fp_tbstore_watch.h).
 * ns_fptb_lane_tag is (lane << 32 | pc): do_interpret and the JIT's inline-interpreter bridge
 * write it just before the handler runs; the handler consumes it and honours it only when its
 * pc is the accessing pc, so a tag left behind by a nonlocal exit (a DSI longjmp between tag
 * and access) cannot relabel a later access at another PC.  Untagged = the decode-cache lane. */
ns_fptb_hook_fn ns_fptb_hook_load;
ns_fptb_dsi_fn ns_fptb_hook_dsi;
ns_fptb_fatal_fn ns_fptb_hook_fatal;
volatile uint64_t ns_fptb_lane_tag;

static inline int ns_fptb_consume_lane(uint32 pc)
{
	const uint64_t t = ns_fptb_lane_tag;
	ns_fptb_lane_tag = 0;
	return (t != 0 && (uint32)t == pc) ? (int)(t >> 32) : NS_FPTB_LANE_CACHED;
}

/* One interpreted double FP store, reported BEFORE it commits (the watch reads no guest memory
 * except DSErrCode, so the order does not change what is stored).  So a line is an ATTEMPT: a
 * canonical store that then takes a DSI is logged, and logged again when it is retried; the
 * offline matcher must accept duplicates and must not read one line as a completed write
 * without the exit dump agreeing.  The architectural PA is
 * queried only for a TB-shaped value, and only with the paged MMU live (its accessors must be
 * gated on PagedMmuEnabled()); it is EVIDENCE of where the guest's map would put the bytes,
 * not the route this store takes -- `route` says that.  kind=LOAD (the extension) is reported
 * AFTER the load completed, with the loaded bits, through ns_fptb_hook_load. */
static inline void ns_fptb_observe(powerpc_registers *r, uint32 pc, uint32 opcode, uint32 ea,
                                   uint64 bits, uint32 base, int route, int kind = NS_FPTB_STORE)
{
	ns_fptb_store_t s;
	memset(&s, 0, sizeof s);
	s.pc = pc; s.op = opcode; s.ea = ea; s.bits = bits; s.base = base; s.route = route;
	s.msr = r->msr; s.r1 = r->gpr[1]; s.lr = r->lr;
	s.kind = kind; s.base_ok = 1; s.r1_ok = 1;
	s.lane = ns_fptb_consume_lane(pc);
	s.pa = 0; s.pa_ok = 0;
	if (kind == NS_FPTB_STORE && ns_fptb_is_tb_double(bits) && PagedMmuEnabled() &&
	    pml_live_get_sdr1() != 0)
		s.pa_ok = pml_live_translate_arch_data(ea, &s.pa);
	if (kind == NS_FPTB_STORE)
		ns_fptb_hook_ppc(&s);
	else
		ns_fptb_hook_load(&s);
}
#endif

/**
 *	Floating-point load/store instructions
 *
 *		RA		Base operand
 *		RB		Displacement (GPR(RB), EXTS(d))
 *		LD		Load operation?
 *		DB		Predicate for double value
 *		UP		Predicate to update RA with EA
 *		INTEGER_WORD	Predicate to store the raw low FPR word
 **/

template< class RA, class RB, bool LD, bool DB, bool UP, bool INTEGER_WORD >
void powerpc_cpu::execute_fp_loadstore(uint32 opcode)
{
	const uint32 a = RA::get(this, opcode);
	const uint32 b = RB::get(this, opcode);
	const uint32 ea = a + b;
	uint64 v;

#ifdef SHEEPSHAVER
	const uint8 width = DB ? 8u : 4u;
	const bool nk_store_audit = !LD && DB &&
		ns_nk_store_audit_begin(regs_ptr(), pc(), opcode, ea);
	if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, width, LD ? VM_DATA_READ : VM_DATA_WRITE, false, opcode)) {
		if (nk_store_audit)
			fprintf(stderr, "[NK-STORE-AUDIT] route=canonical pc=%08x ea=%08x "
			        "completion=NOT-INSTRUMENTED-BY-THIS-PROBE\n", pc(), ea);
		using namespace newsheep::nkdr;
		using namespace newsheep::nkdr::internal;
		const uint64 source = LD ? 0u : operand_fp_dw_RS::get(this, opcode);
		// stfiwx stores the low word without a floating-point conversion.
		const uint64 store = LD || DB ? source
			: (INTEGER_WORD ? uint32(source) : fp_store_single_convert(source));
		/* #1959 step 2: a double store through the canonical DR=1 transaction (both the
		 * page-straddling composite and the single-page form below). */
		if (__builtin_expect(ns_fptb_hook_ppc != 0, 0) && !LD && DB)
			ns_fptb_observe(regs_ptr(), pc(), opcode, ea, store, a, NS_FPTB_ROUTE_CANONICAL);
		if ((ea >> 12) !=
		    ((static_cast<uint64>(ea) + width - 1u) >> 12)) {
			uint8 bytes[32] = {};
			for (unsigned i = 0; i < width; ++i)
				bytes[i] = static_cast<uint8>(store >> ((width - 1u - i) * 8u));
			const DataCompositeTransactionResult composite = ppc_data_composite_dr1(
				ea, width, LD ? AccessKind::DataRead : AccessKind::DataWrite,
				pc(), bytes);
			PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, bytes, width);
			if (LD) {
				uint64 loaded = 0;
				for (unsigned i = 0; i < width; ++i)
					loaded = (loaded << 8) | composite.bytes[i];
				v = DB ? loaded : fp_load_single_convert(static_cast<uint32>(loaded));
				operand_fp_dw_RD::set(this, opcode, v);
				/* #1937/#1959 step 3: a completed double load (composite DR=1 form). */
				if (DB && __builtin_expect(ns_fptb_hook_load != 0, 0))
					ns_fptb_observe(regs_ptr(), pc(), opcode, ea, v, a,
					                NS_FPTB_ROUTE_CANONICAL, NS_FPTB_LOAD);
			}
			if (UP)
				RA::set(this, opcode, ea);
			increment_pc(4);
			return;
		}
		const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
			ea, width, GuestByteOrder::BigEndian,
			LD ? AccessKind::DataRead : AccessKind::DataWrite, pc(), store);
		PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, width);
		if (LD) {
			v = DB ? result.load_value
			       : fp_load_single_convert(static_cast<uint32>(result.load_value));
			operand_fp_dw_RD::set(this, opcode, v);
			/* #1937/#1959 step 3: a completed double load (single-page DR=1 form). */
			if (DB && __builtin_expect(ns_fptb_hook_load != 0, 0))
				ns_fptb_observe(regs_ptr(), pc(), opcode, ea, v, a, NS_FPTB_ROUTE_CANONICAL,
				                NS_FPTB_LOAD);
		}
		if (UP)
			RA::set(this, opcode, ea);
		increment_pc(4);
		return;
	}
#endif

	if (LD) {
		if (DB)
			v = ppc_data_read_8(pc(), regs().msr, ea);
		else
			v = fp_load_single_convert(ppc_data_read_4(pc(), regs().msr, ea));
		operand_fp_dw_RD::set(this, opcode, v);
#ifdef SHEEPSHAVER
		/* #1937/#1959 step 3: a completed double load through the flat accessor. */
		if (DB && __builtin_expect(ns_fptb_hook_load != 0, 0))
			ns_fptb_observe(regs_ptr(), pc(), opcode, ea, v, a, NS_FPTB_ROUTE_FLAT, NS_FPTB_LOAD);
#endif
	}
	else {
		v = operand_fp_dw_RS::get(this, opcode);
#ifdef SHEEPSHAVER
		/* #1959 step 2: a double store through the flat accessor (every store the canonical
		 * transaction above did not admit, whatever MSR[DR] is). */
		if (__builtin_expect(ns_fptb_hook_ppc != 0, 0) && DB)
			ns_fptb_observe(regs_ptr(), pc(), opcode, ea, v, a, NS_FPTB_ROUTE_FLAT);
#endif
		if (DB)
#ifdef SHEEPSHAVER
			ppc_data_write_8(pc(), regs().msr, ea, v, nk_store_audit);
#else
			ppc_data_write_8(pc(), regs().msr, ea, v);
#endif
		else
			ppc_data_write_4(pc(), regs().msr, ea,
				INTEGER_WORD ? uint32(v) : fp_store_single_convert(v));
	}

	if (UP)
		RA::set(this, opcode, ea);

	increment_pc(4);
}

static inline uint32 ppc_string_load_be32(const uint8 *p)
{
	uint32 v;
	memcpy(&v, p, sizeof(v));
#ifndef WORDS_BIGENDIAN
	v = __builtin_bswap32(v);
#endif
	return v;
}

static inline void ppc_string_store_be32(uint8 *p, uint32 v)
{
#ifndef WORDS_BIGENDIAN
	v = __builtin_bswap32(v);
#endif
	memcpy(p, &v, sizeof(v));
}

static inline void ppc_data_string_load_fast(uint32 *gprs, int rd, int nb, const uint8 *host)
{
	int w = 0;
	const int words = nb >> 2;
	for (; w < words; ++w) {
		gprs[rd] = ppc_string_load_be32(host + w * 4);
		rd = (rd + 1) & 0x1f;
	}
	const int rem = nb & 3;
	if (rem > 0) {
		const uint8 *tail = host + w * 4;
		uint32 v = static_cast<uint32>(tail[0]) << 24;
		if (rem >= 2)
			v |= static_cast<uint32>(tail[1]) << 16;
		if (rem == 3)
			v |= static_cast<uint32>(tail[2]) << 8;
		gprs[rd] = v;
	}
}

static inline void ppc_data_string_store_fast(const uint32 *gprs, int rs, int nb, uint8 *host)
{
	int w = 0;
	const int words = nb >> 2;
	for (; w < words; ++w) {
		ppc_string_store_be32(host + w * 4, gprs[rs]);
		rs = (rs + 1) & 0x1f;
	}
	const int rem = nb & 3;
	if (rem > 0) {
		const uint32 v = gprs[rs];
		uint8 *tail = host + w * 4;
		tail[0] = static_cast<uint8>(v >> 24);
		if (rem >= 2)
			tail[1] = static_cast<uint8>(v >> 16);
		if (rem == 3)
			tail[2] = static_cast<uint8>(v >> 8);
	}
}

#ifdef SHEEPSHAVER
/*
 * Fail-closed single-page host-RAM resolver for the string-load (lswi/lswx)
 * and string-store (stswi/stswx) handlers.
 *
 * Returns a host pointer to nb contiguous bytes of ordinary host RAM (readable
 * on load, writable on store) iff every invariant below holds; returns nullptr
 * on ANY violation so the caller runs the existing per-byte loop unchanged.
 *
 * Deliberate limits (must never be widened without re-proving):
 * 1. nb must lie in [1, 127]; nb == 0 is handled by the caller with zero
 *    memory accesses and zero GPR writes.
 * 2. MSR[LE] (bit 0) must be clear; little-endian accesses fall back.
 * 3. [ea, ea + nb) must stay within one 4 KiB guest page with no 32-bit
 *    wraparound, and exclude the top page [0xfffff000, 0xffffffff] so
 *    uint32(ea + nb) cannot wrap to 0 inside downstream MMIO helpers.
 * 4. Common observers active before ns_xlate_data_check / ns_xlate_served
 *    or inside per-byte read/write helpers (native engine, #1170 NK copy
 *    access / DSISR force admit, flatmap census, 2043 CDEF, VM shadow /
 *    shadow access interp, CT, opcode-test scopes, ns_lmwo_hook_ppc,
 *    sheepmem_data_census_requested, ns_vm_touch_bitmap, and
 *    ns_source_route_access_active) must all be inactive, and [ea, ea + nb)
 *    must be absent from MMIOBus regions and MMIO apertures.
 * 5. Arm 1 — Coherent XLATE DR=1 (ns_xlate_armed != 0 && (msr & 0x10u) != 0):
 *    - Allows g_paged_mmu_active (NewWorld boots enable PagedMmuEnabled(),
 *      and guest_xlate_data() walks the guest's paged MMU) and allows
 *      ns_edp_stage6_armed (ns_edp_stage6_guard_span(ea, nb) already ran at
 *      the entry of execute_load_string / execute_store_string, and
 *      guest_xlate_data() excludes apertures).
 *    - Requires guest_xlate_data(ea, nb, is_write, msr, &host, &pa, &fault_bits)
 *      == GUEST_XLATE_OK && host != nullptr, plus ns_xlate_low_note() on both
 *      span endpoints.
 * 6. Arm 2 — Non-XLATE flat RAM (!ns_xlate_requested && !ns_xlate_armed):
 *    - Requires all legacy/flat/paged/EDP/hook scopes inactive (including
 *      g_paged_mmu_active, ns_edp_stage6_armed, ns_fl_hle_scope,
 *      arena/EDP/KDP/IRP/NKS/S1/NK-namespace),
 *      [ea, ea + nb - 1] strictly inside [RAMBase + 0x3000, RAMBase + RAMSize),
 *      and disjoint from KernelData [0x5fffe000, 0x60000000) / [0x68ffe000, 0x69000000).
 *
 * DSI / fault-safety proof (why no byte inside [ea, ea + nb - 1] can take a
 * DSI or fault partway through after this function returns non-null):
 * - Single-page containment ((ea & 0xfffu) + nb <= 0x1000u) and non-wrap ensure
 *   all nb bytes share one guest page, one BAT/PTE entry, and one page-aligned
 *   aperture classification; MMIOBusSpanFastClear / ppc_data_mmio_span and
 *   MMIOApertureSpanInRange exclude all device and aperture spans up front.
 * - Under XLATE DR=1, guest_xlate_data() checks aperture exclusion, walks or
 *   hits the guest DBAT/PTE for the exact read/write permission, sets R and C
 *   BEFORE returning GUEST_XLATE_OK (or fails with GUEST_XLATE_FAULT on any
 *   unmapped or read-only page before any state mutates so fallback delivers the
 *   precise DSI at byte 0), and confirms ram_extent_for_span(pa, nb, &host) >= 0
 *   in ordinary host-backed writable RAM (ROM is excluded from g.ram[]).
 * - Under unpaged flat RAM, g_paged_mmu_active is false and the span lies
 *   wholly within allocated ordinary host RAM above gZeroPage.
 */
static inline bool ppc_data_string_mmio_absent(uint32 ea, uint32 nb)
{
	if (__builtin_expect(MMIOBusSpanFastClear(ea, nb), 1))
		return true;
	if (__builtin_expect(mmio_fast_clear_lo != 0 &&
	        static_cast<uint64>(ea) + static_cast<uint64>(nb) <= static_cast<uint64>(mmio_fast_clear_lo), 1))
		return true;
	if (MMIOApertureSpanInRange(ea, nb))
		return false;
	for (uint32 off = 0; off < nb; off += 32u) {
		const uint32 chunk = (nb - off > 32u) ? 32u : (nb - off);
		MMIOResolvedSpan mmio_span;
		if (ppc_data_mmio_span(ea + off, chunk, &mmio_span) != MMIO_SPAN_ABSENT)
			return false;
	}
	return true;
}

static inline uint8 *ppc_data_string_fastpath_host(uint32 msr, uint32 ea, uint32 nb, bool is_write)
{
	if (__builtin_expect(nb == 0 || nb > 127u || (msr & 1u) != 0, 0))
		return nullptr;
	if (__builtin_expect((ea & 0xfffu) + nb > 0x1000u, 0))
		return nullptr;
	const uint32 last_ea = ea + (nb - 1u);
	if (__builtin_expect(last_ea < ea || ea >= UINT32_C(0xfffff000), 0))
		return nullptr;
	/* Common observers active before ns_xlate_data_check / ns_xlate_served or
	 * inside the per-byte load/store helpers.  Gating the opt-in diagnostic
	 * observers (ns_lmwo_hook_ppc, sheepmem_data_census_requested,
	 * ns_vm_touch_bitmap) here ensures Arm 1
	 * (Coherent XLATE DR=1) falls back to the per-byte path whenever any of
	 * them is armed, preserving observer fidelity with zero hot-path overhead
	 * when off.  Note g_paged_mmu_active and ns_edp_stage6_armed are NOT here:
	 * NewWorld XLATE runs with PagedMmuEnabled() (and ns_edp_stage6_armed on
	 * VM-on), and ns_edp_stage6_guard_span(ea, nb) already ran at handler entry. */
	if (__builtin_expect(
	        ns_core99_native_engine_active() ||
	        NsNkCopyAccessRequested() ||
	        s_fmc_armed != 0 ||
	        ns_m18_vm_shadow_active_flag != 0 ||
	        ns_shadow_access_interp_enabled() ||
	        ns_ct_on() ||
	        ns_opcode_test_v0227_data_mmu_scope_active() ||
	        ns_opcode_test_native_vector_scope_active() ||
	        ns_lmwo_hook_ppc != 0 ||
	        sheepmem_data_census_requested() ||
	        ns_vm_touch_bitmap != nullptr ||
	        NsNkCopyDsisrForceAdmitRequested(), 0))
		return nullptr;
	if (__builtin_expect(!ppc_data_string_mmio_absent(ea, nb), 0))
		return nullptr;
	/* Arm 1: Coherent XLATE DR=1 */
	if (__builtin_expect(ns_xlate_armed != 0, 1) && (msr & 0x10u) != 0) {
		uint8_t *host = nullptr;
		uint32_t pa = 0, fault_bits = 0;
		if (__builtin_expect(
		        guest_xlate_data(ea, nb, is_write, msr, &host, &pa, &fault_bits) != GUEST_XLATE_OK ||
		        host == nullptr, 0))
			return nullptr;
		ns_xlate_low_note(ea, pa, "interp-data");
		if (nb > 1u)
			ns_xlate_low_note(last_ea, pa + (nb - 1u), "interp-data");
		return reinterpret_cast<uint8 *>(host);
	}
	/* Arm 2: Non-XLATE flat RAM */
	if (__builtin_expect(ns_xlate_requested != 0 || ns_xlate_armed != 0, 0))
		return nullptr;
	if (__builtin_expect(
	        g_paged_mmu_active ||
	        ns_edp_stage6_armed ||
	        ns_fl_hle_scope != 0 ||
	        ns_m18_natmem_emu_base != 0 ||
	        ns_edp_redirect_live_edp != 0 ||
	        ns_kdp_inforec_alias_live_kdp != 0 ||
	        ns_irp_redirect_live_irp != 0 ||
	        (ns_s1_low_armed != 0 && ea < s1::LOW_END) ||
	        ns_m18_nk_namespace_installed() != 0, 0))
		return nullptr;
	const uint64 ea64 = static_cast<uint64>(ea);
	const uint64 last64 = static_cast<uint64>(last_ea);
	const uint64 ram_lo = static_cast<uint64>(RAMBase) + 0x3000ULL;
	const uint64 ram_hi = static_cast<uint64>(RAMBase) + static_cast<uint64>(RAMSize);
	if (__builtin_expect(ea64 < ram_lo || last64 >= ram_hi, 0))
		return nullptr;
	if (__builtin_expect(
	        (ea < 0x60000000u && last_ea >= 0x5fffe000u) ||
	        (ea < 0x69000000u && last_ea >= 0x68ffe000u), 0))
		return nullptr;
	return reinterpret_cast<uint8 *>(VMBaseDiff + static_cast<uintptr>(vm_wrap_address(ea)));
}
#endif

/**
 *	Load/Store String Word instruction
 *
 *		RA		Input operand as base EA
 *		IM		lswi mode?
 *		NB		Number of bytes to transfer
 **/

/*
 * #1170 DISCLOSED GAP (independent architecture review, 2026-09-06; POKE
 * ledger entry, docs/planning/newsheep/POKE-LEDGER.md): these two handlers
 * are the ONLY place any of the 57 ns_nk_copy_access-admitted sites commit
 * guest-visible state byte-by-byte rather than as one atomic unit -- they
 * back the 8 VariableWidth (lswx/stswx) sites (ns_nk_copy_access.h's
 * NsNkCopyAccessStatus::VariableWidth), which call
 * ppc_data_needs_canonical_dr1()/ppc_data_canonical_dr1() once PER BYTE
 * inside the loop below (width==1 each call), never through
 * ppc_data_composite_dr1() the way execute_vector_load/store's 16-byte
 * lvx/stvx path (the OTHER admitted variable-length-looking sites, actually
 * fixed-width AltiVec loads) does. Design doc rev-4 S2.2 assumed the
 * variable-width sites reach the whole-vector fault-before-commit
 * `ppc_data_composite_dr1()` contract; they do not -- a fault at byte i
 * (i>0) leaves bytes 0..i-1 of THIS host function's own gpr/memory writes
 * already committed when the fault is delivered and this function returns.
 *
 * This is a real, disclosed violation of "whole-transfer atomicity" as a
 * general claim, but is NOT currently a reachable correctness bug given
 * this design's own closure model (ns_nk_copy_access::on_rfi(),
 * NsNkCopyAccessClassifyClosure): every closure this custody chain accepts
 * for a VariableWidth root either (a) resumes at the SAME pc (the
 * TranslationMiss/hash-miss branch, the only branch VM-off can produce per
 * design doc S7's closed Task-1.0 finding), which re-enters this function
 * from i=0 and recomputes every byte identically from the same source data,
 * overwriting the partial pre-fault state -- self-healing, not corrupting;
 * or (b) resumes at origin_pc+4 (Protection/DirectStore, VM-on only), which
 * means the NanoKernel's own op-table software fully re-emulated the
 * instruction via its own real guest code (this file's ordinary interpreter
 * executing THAT code, not a re-entry into this function), which overwrites
 * the same destination bytes/registers from scratch -- also self-healing.
 * Retirement condition: if a future closure shape is added that can land
 * here with i>0 bytes only PARTIALLY superseded (neither full self-rerun
 * nor full NK-software-redo), this comment's "not currently reachable"
 * conclusion must be re-verified before that shape is accepted, and a real
 * preflight (translate-only probe of the full [ea, ea+nb) span with no side
 * effects, commit only after the whole span is proven reachable) added
 * here if it is not. Not attempted in this task: the two closure shapes
 * above are believed to be exhaustive per design doc S2.1/S9.3, but that
 * belief is what must be re-checked, not assumed permanent.
 */
template< class RA, bool IM, class NB >
void powerpc_cpu::execute_load_string(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode);
	if (!IM)
		ea += operand_RB::get(this, opcode);

	int nb = NB::get(this, opcode);
	if (IM && nb == 0)
		nb = 32;

#ifdef SHEEPSHAVER
	ns_edp_stage6_guard_span(ea, nb);
	if (nb) ppc_native_data_guard(pc(), regs().msr, ea, nb, false, false);
	ppc_data_arena_shadow_preflight(
		pc(), regs().msr, ea, static_cast<uint32>(nb));
	/* Register-overlap preflight (independent architecture review follow-up,
	 * 2026-09-06, see admit_variable_width_register_overlap_or_stop's own
	 * doc comment): must run BEFORE the byte loop below commits anything,
	 * and only for an actually-admitted VariableWidth site -- an ordinary,
	 * non-admitted lswx/lswi is out of #1170's scope and untouched here. */
	if (NsNkCopyAccessRequested()) {
		const bool family = RomCompatIsV0227() ||
			ns_opcode_test_v0227_data_mmu_scope_active();
		if (NsNkCopyAccessClassify(pc(), opcode, family).status ==
		    NsNkCopyAccessStatus::VariableWidth)
			ns_nk_copy_access::admit_variable_width_register_overlap_or_stop(
				pc(), opcode, static_cast<unsigned>(rD_field::extract(opcode)),
				static_cast<unsigned>(rA_field::extract(opcode)),
				static_cast<unsigned>(rB_field::extract(opcode)), nb);
	}
#endif
	if (nb == 0) {
		increment_pc(4);
		return;
	}
#ifdef SHEEPSHAVER
	if (const uint8 *host = ppc_data_string_fastpath_host(
	        regs().msr, ea, static_cast<uint32>(nb), false)) {
		ppc_data_string_load_fast(
			regs().gpr, static_cast<int>(rD_field::extract(opcode)),
			nb, host);
		increment_pc(4);
		return;
	}
#endif

	int rd = rD_field::extract(opcode);
	for (int i = 0; i < nb; i++) {
		uint32 value;
#ifdef SHEEPSHAVER
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea + i, 1, VM_DATA_READ, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea + i, 1, GuestByteOrder::BigEndian, AccessKind::DataRead,
				pc(), 0);
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea + i, 1);
			value = static_cast<uint32>(result.load_value);
		} else
#endif
			value = ppc_data_read_1(pc(), regs().msr, ea + i);
		switch (i & 3) {
		case 0:
			gpr(rd) = value << 24;
			break;
		case 1:
			gpr(rd) = (gpr(rd) & 0xff00ffff) | (value << 16);
			break;
		case 2:
			gpr(rd) = (gpr(rd) & 0xffff00ff) | (value << 8);
			break;
		case 3:
			gpr(rd) = (gpr(rd) & 0xffffff00) | value;
			rd = (rd + 1) & 0x1f;
			break;
		}
	}

	increment_pc(4);
}

template< class RA, bool IM, class NB >
void powerpc_cpu::execute_store_string(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode);
	if (!IM)
		ea += operand_RB::get(this, opcode);

	int nb = NB::get(this, opcode);
	if (IM && nb == 0)
		nb = 32;

#ifdef SHEEPSHAVER
	ns_edp_stage6_guard_span(ea, nb);
	if (nb) ppc_native_data_guard(pc(), regs().msr, ea, nb, true, false);
	ppc_data_arena_shadow_preflight(
		pc(), regs().msr, ea, static_cast<uint32>(nb));
#endif
	if (nb == 0) {
		increment_pc(4);
		return;
	}
#ifdef SHEEPSHAVER
	if (uint8 *host = ppc_data_string_fastpath_host(
	        regs().msr, ea, static_cast<uint32>(nb), true)) {
		ppc_data_string_store_fast(
			regs().gpr, static_cast<int>(rS_field::extract(opcode)),
			nb, host);
		increment_pc(4);
		return;
	}
#endif

	int rs = rS_field::extract(opcode);
	int sh = 24;
	for (int i = 0; i < nb; i++) {
		const uint32 value = gpr(rs) >> sh;
#ifdef SHEEPSHAVER
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea + i, 1, VM_DATA_WRITE, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea + i, 1, GuestByteOrder::BigEndian, AccessKind::DataWrite,
				pc(), value);
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea + i, 1);
		} else
#endif
			ppc_data_write_1(pc(), regs().msr, ea + i, value);
		sh -= 8;
		if (sh < 0) {
			sh = 24;
			rs = (rs + 1) & 0x1f;
		}
	}

	increment_pc(4);
}

#ifdef SHEEPSHAVER
/* Compile-time observer and flat-RAM predicates shared with the AArch64 JIT's
 * lswx/stswx lowering (ppc-jit.cpp emit_string_x). Kept outside the
 * ppc_data_string_fastpath_host #ifdef block (which check_string_fastpath_test.py
 * extracts verbatim) while mirroring its exact observer and flat-RAM guards. */
extern "C" bool ns_string_x_observers_active(void)
{
	return ns_core99_native_engine_active() ||
	       NsNkCopyAccessRequested() ||
	       s_fmc_armed != 0 ||
	       ns_m18_vm_shadow_active_flag != 0 ||
	       ns_shadow_access_interp_enabled() ||
	       ns_ct_on() ||
	       ns_opcode_test_v0227_data_mmu_scope_active() ||
	       ns_opcode_test_native_vector_scope_active() ||
	       ns_lmwo_hook_ppc != 0 ||
	       sheepmem_data_census_requested() ||
	       ns_vm_touch_bitmap != nullptr ||
	       MachineEnvFlag("NS_VM_PAGE_CENSUS_TOUCH") ||
	       NsNkCopyDsisrForceAdmitRequested();
}

extern "C" bool ns_string_x_flat_ram_allowed(void)
{
	if (ns_xlate_requested != 0 || ns_xlate_armed != 0)
		return false;
	if (g_paged_mmu_active ||
	    ns_edp_stage6_armed ||
	    ns_fl_hle_scope != 0 ||
	    ns_m18_natmem_emu_base != 0 ||
	    ns_edp_redirect_live_edp != 0 ||
	    ns_kdp_inforec_alias_live_kdp != 0 ||
	    ns_irp_redirect_live_irp != 0 ||
	    ns_s1_low_armed != 0 ||
	    ns_m18_nk_namespace_installed() != 0 ||
	    mmio_bus_active != 0 ||
	    RAMSize <= 0x3000u ||
	    MMIOApertureSpanInRange(RAMBase, RAMSize))
		return false;
	return true;
}
#endif

/**
 *	Load Word and Reserve Indexed / Store Word Conditional Indexed
 *
 *		RA		Input operand as base EA
 **/

#ifdef SHEEPSHAVER
extern "C" bool ns_lwarx_align_trap_enabled(void)
{
	return MachineProfileIsNewWorld() || MachineEnvFlag("NS_TEST_ALIGN_STUB");
}
#endif

template< class RA >
void powerpc_cpu::execute_lwarx(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + operand_RB::get(this, opcode);
#ifdef SHEEPSHAVER
	if (__builtin_expect((ea & 3u) != 0, false) && ns_lwarx_align_trap_enabled()) {
		deliver_alignment_interrupt(opcode, ea, "lwarx_align");
		return;
	}
#endif
	uint32 reserve_data;
#ifdef SHEEPSHAVER
	if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 4, VM_DATA_READ, true, opcode)) {
		using namespace newsheep::nkdr;
		using namespace newsheep::nkdr::internal;
		const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
			ea, 4, GuestByteOrder::BigEndian, AccessKind::DataRead, pc(), 0);
		PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 4);
		reserve_data = static_cast<uint32>(result.load_value);
	} else
#endif
		reserve_data = ppc_data_read_4(pc(), regs().msr, ea);
	/* Reservation identity remains the architectural EA, as in the legacy
	 * interpreter. Two different EAs that alias the same shadow backing therefore
	 * do not form a successful lwarx/stwcx pair; supporting that requires a proven
	 * physical reservation-granule contract, not an ad-hoc shadow canonicalizer. */
	regs().reserve_valid = 1;
	regs().reserve_addr = ea;
	operand_RD::set(this, opcode, reserve_data);
	increment_pc(4);
}

template< class RA >
void powerpc_cpu::execute_stwcx(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + operand_RB::get(this, opcode);
#ifdef SHEEPSHAVER
	if (__builtin_expect((ea & 3u) != 0, false) && ns_lwarx_align_trap_enabled()) {
		deliver_alignment_interrupt(opcode, ea, "stwcx_align");
		return;
	}
	ppc_native_data_guard(pc(), regs().msr, ea, 4, true, false);
#endif
	bool stored = false;
	if (regs().reserve_valid) {
		if (NsVmShadowReservationMatches(regs().reserve_addr, ea)) {
			const uint32 value = operand_RS::get(this, opcode);
#ifdef SHEEPSHAVER
			if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 4, VM_DATA_WRITE, true, opcode)) {
				using namespace newsheep::nkdr;
				using namespace newsheep::nkdr::internal;
				const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
					ea, 4, GuestByteOrder::BigEndian, AccessKind::DataWrite,
					pc(), value);
				PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 4);
			} else
#endif
				ppc_data_write_4(pc(), regs().msr, ea, value);
			stored = true;
		}
		/* QEMU's gen_conditional_store emits the potentially faulting memory
		 * operation before CR0 and cpu_reserve are changed. Preserve that restart
		 * contract: FaultPrepared returns above with both values untouched, while
		 * every nonfaulting stwcx. attempt consumes an existing reservation. */
		regs().reserve_valid = 0;
	}
	cr().clear(0);
	if (stored)
		cr().set(0, standalone_CR_EQ_field::mask());
	cr().set_so(0, xer().get_so());
	increment_pc(4);
}

/**
 *	Floating-point compare instruction
 *
 *		OC		Predicate for ordered compare
 **/

template< bool OC >
void powerpc_cpu::execute_fp_compare(uint32 opcode)
{
	const double a = operand_fp_RA::get(this, opcode);
	const double b = operand_fp_RB::get(this, opcode);
	const int crfd = crfD_field::extract(opcode);
	int c;

	if (is_NaN(a) || is_NaN(b))
		c = 1;
	else if (isless(a, b))
		c = 8;
	else if (isgreater(a, b))
		c = 4;
	else
		c = 2;

	FPSCR_FPCC_field::insert(fpscr(), c);
	cr().set(crfd, c);

	// Update FPSCR exception bits
#if PPC_ENABLE_FPU_EXCEPTIONS
	int exceptions = 0;
	if (is_SNaN(a) || is_SNaN(b)) {
		exceptions |= FPSCR_VXSNAN_field::mask();
		if (OC && !FPSCR_VE_field::test(fpscr()))
			exceptions |= FPSCR_VXVC_field::mask();
	}
	else if (OC && (is_QNaN(a) || is_QNaN(b)))
		exceptions |= FPSCR_VXVC_field::mask();
	// PEM Table 2-4 sets FX only when an exception cause becomes sticky.
	// Recompute VX/FEX from every cause, including ones already set.
	record_fpscr(exceptions & ~fpscr());
#endif

	increment_pc(4);
}

/**
 *	Floating Convert to Integer Word instructions
 *
 *		RN		Rounding mode
 *		Rc		Predicate to record CR1
 **/

template< class RN, class Rc >
void powerpc_cpu::execute_fp_int_convert(uint32 opcode)
{
	const double b = operand_fp_RB::get(this, opcode);
	const uint32 mode = RN::get(this, opcode);
	const double minimum = -2147483648.0;
	const double maximum = 2147483647.0;
	double rounded = b;

	// PEM D.4.2 rounds before checking the signed word range. Values
	// just beyond an endpoint can still produce an in-range integer.
	if (b > minimum - 1 && b < maximum + 1) {
		switch (mode) {
		case 0:
			rounded = op_frin::apply(b);
			if (static_cast<int64>(rounded) % 2 != 0 && fabs(b - rounded) == 0.5)
				rounded += rounded < 0 ? 1 : -1;
			break;
		case 1: rounded = op_friz::apply(b); break;
		case 2: rounded = op_frip::apply(b); break;
		case 3: rounded = op_frim::apply(b); break;
		}
	}

	const bool fits = rounded >= minimum && rounded <= maximum;
	bool write_result = true;
#if PPC_ENABLE_FPU_EXCEPTIONS
	uint32 exceptions = 0;
	fpscr() &= ~(FPSCR_FR_field::mask() | FPSCR_FI_field::mask());
	if (!fits) {
		exceptions = FPSCR_VXCVI_field::mask();
		if (is_SNaN(b))
			exceptions |= FPSCR_VXSNAN_field::mask();
		write_result = !FPSCR_VE_field::test(fpscr());
	} else if (rounded != b) {
		// Derive FI and FR from the exact integer result. Host rounding
		// helpers vary in whether they raise FE_INEXACT.
		exceptions = FPSCR_XX_field::mask();
		fpscr() |= FPSCR_FI_field::mask();
		if (fabs(rounded) > fabs(b))
			fpscr() |= FPSCR_FR_field::mask();
	}
	record_fpscr(exceptions & ~fpscr());
#endif

	if (Rc::test(opcode))
		record_cr1();

	if (write_result) {
		any_register result;
		if (fits)
			result.j = static_cast<int32>(rounded);
		else
			result.j = b > 0 ? 0x7fffffff : 0x80000000;
		operand_fp_RD::set(this, opcode, result.d);
	}
	increment_pc(4);
}

/**
 *	Floating-point Round to Single
 *
 *		Rc		Predicate to record CR1
 **/

#ifndef FPCLASSIFY_RETURN_T
#ifdef __MINGW32__
#define FPCLASSIFY_RETURN_T int
#else
#define FPCLASSIFY_RETURN_T uint8
#endif
#endif

template< class FP >
void powerpc_cpu::fp_classify(FP x)
{
	uint32 c = fpscr() & ~FPSCR_FPRF_field::mask();
	FPCLASSIFY_RETURN_T fc = fpclassify(x);
	switch (fc) {
	case FP_NAN:
		c |= FPSCR_FPRF_FU_field::mask() | FPSCR_FPRF_C_field::mask();
		break;
	case FP_ZERO:
		c |= FPSCR_FPRF_FE_field::mask();
		if (signbit(x))
			c |= FPSCR_FPRF_C_field::mask();
		break;
	case FP_INFINITE:
		c |= FPSCR_FPRF_FU_field::mask();
		goto FL_FG_field;
	case FP_SUBNORMAL:
		c |= FPSCR_FPRF_C_field::mask();
		// fall-through
	case FP_NORMAL:
	  FL_FG_field:
		if (x < 0)
			c |= FPSCR_FPRF_FL_field::mask();
		else
			c |= FPSCR_FPRF_FG_field::mask();
		break;
	}
	fpscr() = c;
}

template< class Rc >
void powerpc_cpu::execute_fp_round(uint32 opcode)
{
	const double b = operand_fp_RB::get(this, opcode);
	bool write_result = true;

#if PPC_ENABLE_FPU_EXCEPTIONS
	int exceptions =
		fp_invalid_operation_condition<double>::
		apply(FPSCR_VXSNAN_field::mask(), b);
	fpscr() &= ~(FPSCR_FR_field::mask() | FPSCR_FI_field::mask());

	feclearexcept(FE_ALL_EXCEPT);
	febarrier();
	const volatile float rounded = (float)b;
	const float d = rounded;
#else
	const float d = (float)b;
#endif
	double result = d;
	bool classify_single = true;

	// Update FPSCR exception bits
#if PPC_ENABLE_FPU_EXCEPTIONS
	febarrier();
	int raised = fetestexcept(FE_ALL_EXCEPT);
	// Book I Appendix A.1 selects underflow from the original operand.
	// A host cast may round a tiny operand up to the minimum normal.
	const double magnitude = fabs(b);
	const bool underflow_enabled =
		FPSCR_UE_field::test(fpscr()) && magnitude != 0.0 && magnitude < 0x1p-126;
	const bool overflow_enabled = FPSCR_OE_field::test(fpscr()) && isfinite(b) &&
		((raised & FE_OVERFLOW) || magnitude >= 0x1p128);
	const bool range_adjusted = underflow_enabled || overflow_enabled;
	if (range_adjusted) {
		const double adjusted = scalbn(b, underflow_enabled ? 192 : -192);
		result = ppc_round_rebiased_single(adjusted);
		// The FPR keeps the adjusted exponent even when it lies outside
		// binary32. Report loss of significand bits from this result.
		raised &= ~FE_INEXACT;
		raised |= underflow_enabled ? FE_UNDERFLOW : FE_OVERFLOW;
		if (result != adjusted) {
			raised |= FE_INEXACT;
			// PEM Tables 3-14 and 3-16 make FR describe the rounding of the
			// adjusted fraction. Compare at that exponent, where both values
			// are finite and the exact scaling preserves their magnitudes.
			if (fabs(result) > fabs(adjusted))
				fpscr() |= FPSCR_FR_field::mask();
		}
		classify_single = false;
	}
	if (raised & FE_UNDERFLOW)
		exceptions |= FPSCR_UX_field::mask();
	if (raised & FE_OVERFLOW)
		exceptions |= FPSCR_OX_field::mask();
	if (raised & FE_INEXACT) {
		exceptions |= FPSCR_XX_field::mask();
		fpscr() |= FPSCR_FI_field::mask();
		// The widened binary32 result preserves its magnitude exactly,
		// including when a disabled underflow produces a subnormal.
		// The PEM leaves FR undefined on disabled overflow.
		if (!range_adjusted && !(raised & FE_OVERFLOW) && isfinite(b) && fabs(result) > magnitude)
			fpscr() |= FPSCR_FR_field::mask();
	}
	const bool signaling_nan = (exceptions & FPSCR_VXSNAN_field::mask()) != 0;
	// Book I Appendix A.1 preserves the destination and FPRF when
	// a signaling NaN raises an enabled invalid operation.
	write_result = !(signaling_nan && FPSCR_VE_field::test(fpscr()));
	record_fpscr(exceptions);
#endif

	if (write_result) {
		if (classify_single) {
			// NI flushes ordinary binary32 results. An adjusted result
			// keeps its binary64 exponent and has its own classification.
			const float ordinary = FPSCR_NI_field::test(fpscr()) ? ppc_flush_non_ieee_result(d) : d;
			result = ordinary;
			fp_classify(ordinary);
		} else {
			fp_classify(result);
		}
	}

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	// Commit result to output operand
	if (write_result)
		operand_fp_RD::set(this, opcode, result);
	increment_pc(4);
}

/**
 *		System Call instruction
 **/

void powerpc_cpu::execute_syscall(uint32 opcode)
{
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
#ifdef SHEEPSHAVER
	if (nk_mmu_trace_enabled())
		nk_mmu_trace_record(NK_MMU_SC, pc(), opcode, 0, gpr(0));
	/* #2847 PK-0: the `sc` seam (the newworld arm below hands it to
	 * SheepExcSyscallShim + the NK's 0xC00 vector). newclassic serves it on
	 * the host; PK-0 implements no selector, so this prints and halts. */
	if (!MachineProfileIsNewClassic())
		PK_KT_FROM_CPU("SC", gpr(0), pc() + 4);   /* #2847 item 6 (NS_PK_KTRACE, off) */
	if (MachineProfileIsNewClassic() && PkHandleSyscall(regs_ptr()))
		return;
	if (MachineProfileIsNewWorld()) {
		/* NS_M18_TRACE_MPSEL also covers the direct `sc` MP-services surface.
		 * The older emul-op hook above sees only KCall#8 callers; native
		 * MPLibrary clients (including TimeManagerLib) issue the selector in
		 * r0 with `sc` and therefore bypass that hook. Keep this read-only,
		 * default-off, and bounded so a live boot can distinguish queue/task
		 * creation from timer notification without changing guest state. */
		{
			static int mp_sc = -1;
			if (mp_sc < 0)
				mp_sc = getenv("NS_M18_TRACE_MPSEL") ? 1 : 0;
			if (mp_sc) {
				static unsigned long mp_sc_n = 0;
				const uint32 selector = gpr(0);
				const bool timer_or_task =
					selector == 7 || selector == 8 || selector == 15 || selector == 18 ||
					selector == 27 || selector == 28 || selector == 30 ||
					selector == 31 || selector == 32 || selector == 40 ||
					selector == 41;
				if (timer_or_task && mp_sc_n < 400) {
					mp_sc_n++;
					fprintf(stderr,
					        "[MPSEL-SC] #%lu r0(MPCall)=%u r3=%08x r4=%08x "
					        "r5=%08x r6=%08x r7=%08x r8=%08x r9=%08x "
					        "r10=%08x pc=%08x lr=%08x\n",
					        mp_sc_n, (unsigned)selector, gpr(3), gpr(4),
					        gpr(5), gpr(6), gpr(7), gpr(8), gpr(9),
					        gpr(10), pc(), lr());
					fflush(stderr);
				}
			}
		}
		/* M3a Task 3: sc as a real PPC exception on the newworld profile.
		 * CFLOW_TRAP ensures this handler owns the PC absolutely — no increment_pc
		 * after return (the decoded block ends at sc; the JIT already falls back).
		 * NS_EXC_SC=legacy restores the legacy no-op for diagnostics (no rebuild needed). */
		static const bool sc_legacy_mode = []() -> bool {
			const char *e = getenv("NS_EXC_SC");
			return e && e[0] == 'l';  /* "legacy" prefix */
		}();
		/* A foreign sc belongs to the installed physical stub. Looking up
		 * the kernel slot first would bypass validation of that stub and
		 * pre-save the registers that the guest itself must save. */
		if (__builtin_expect(guest_vector_foreign(), 0)) {
			ExcEntryTable table = {};
			table.syscall_entry = ns_guest_vec::kSc;
			guest_vector_enter(ns_guest_vec::kSc, ExcEnter(pc(), regs().msr, EXC_SC, &table), "sc");
			return;
		}
		/* NS_M18 S3-impl T4 (Operation NewSheep): under the master gate the real NK
		 * SC vector (0x50314ac0, NK-published [KDP+0x390]) OWNS sc. Resolve it LIVE
		 * (never the forged g_exc_entry_table.syscall_entry — that field is NULLED by
		 * the T3/T4 retirement) and ExcEnter re-pointed at the NK vector. This RETIRES
		 * the SS sc-as-illegal handling: under the gate sc NEVER falls to
		 * execute_illegal / the legacy abort. Stop-rule #5 closure (NK SC live AND
		 * sc-as-illegal retired). Stop-rule #6: an unresolved KDP slot (install not run
		 * — EXPECTED pre-S2b) STOPs rather than vector into junk. Inert at default-OFF
		 * (gate false => the legacy forged-table path below runs byte-identically). */
		if (NkSupervisorEnabled()) {
			const uint32 syscall_pc = pc();
			ExcTransition tnk = SheepExcSyscallVectorNk(pc(), regs().msr,
			                        ns_nk_live_kdp_base(regs().sdr1));   /* S3 A1: live KDP */
			/* The real 0xC00 stub enters [SPRG3+0x30]; [KDP+0x390] is only the System
			 * table's copy of that slot, so a guest that hooks sc in the CURRENT table
			 * (suspected: Virtual PC's 'AltR' calls) was bypassed. Default ON
			 * (sc_sprg3_route.h); NS_EXC_SC_VIA_SPRG3=0, or a slot that does not resolve,
			 * keeps the KDP+0x390 route with today's register contract. */
			bool sc_via_sprg3 = false;
			tnk = SheepExcSyscallRouteSprg3(pc(), regs().msr, sprg_reg(3), gpr(0), tnk,
			                                &sc_via_sprg3);
			if (tnk.pc == EXC_PC_UNRESOLVED) {
				fprintf(stderr, "[EXC-NK] FATAL: sc at pc=%08x but KDP+0x390 (NK SC "
				        "vector) unresolved — the NK install has not run (pre-S2b "
				        "expected; gated-ON requires S2b). STOP rather than vector "
				        "into junk (Stop-rule #6).\n", pc());
				abort();
			}
			const uint32 caller_r1 = gpr(1), caller_lr = lr();
			SheepExcSyscallShim(caller_r1, caller_lr, gpr(0), tnk.pc);
			ExcEntryPlan sc_plan = ExcEntryPlan::with_sprg_save(tnk, caller_r1, caller_lr);
			if (sc_via_sprg3) {
				/* What the stub leaves on entry: `lwz r1,0x30(r1)` makes r1 the handler and
				 * `blrl` makes LR the word after it (sc_sprg3_route.h kStubReturn). The
				 * KDP+0x390 route keeps the caller's r1/LR, as it always has. */
				sc_plan.writes |= ExcEntryPlan::WriteStubR1Lr;
				sc_plan.r1 = tnk.pc;
				sc_plan.lr = ns_sc_sprg3::kStubReturn;
			}
			apply_exception_entry(sc_plan, "HOST_SC", "sc_tnk");
			ns_nk_copy_access::syscall_applied(regs_ptr(), syscall_pc, opcode);
			return;  /* NO increment_pc — PC set absolutely; sc-as-illegal retired */
		}
		const uint32 syscall_pc = pc();
		ExcTransition t = ExcEnter(pc(), regs().msr, EXC_SC, &g_exc_entry_table);
		if (t.pc == EXC_PC_UNRESOLVED) {
			if (sc_legacy_mode) {
				execute_illegal(opcode);
				increment_pc(4);
				return;
			}
			fprintf(stderr, "[EXC] FATAL: sc at pc=%08x with unresolved syscall entry "
			        "(SRR0=%08x SRR1=%08x msr=%08x lr=%08x r1=%08x) - set NS_EXC_ENTRY or NS_EXC_SC=legacy\n",
			        pc(), t.srr0, t.srr1, regs().msr, lr(), gpr(1));
			/* NK-syscall-surface Task 0 (plan rev 2 P-M2): the dying sc IS the
			 * conformance-vector sample point — print the selector (r0) and the
			 * argument registers (r3..r10) before aborting. Capture-only telemetry. */
			fprintf(stderr, "[EXC] FATAL: sc capture: r0=%08x r3=%08x r4=%08x r5=%08x "
			        "r6=%08x r7=%08x r8=%08x r9=%08x r10=%08x\n",
			        gpr(0), gpr(3), gpr(4), gpr(5), gpr(6), gpr(7), gpr(8), gpr(9), gpr(10));
			abort();
		}
		/* NK-syscall-surface Task A: the resolved-entry pre-entry surface.
		 * The real vector-0xC00 stub's postconditions (Q-S2, M3A-ENTRY-TABLE.md
		 * "Syscall entry resolution") are exactly two SPR writes — SPRG1:=caller
		 * r1, SPRG2:=caller LR — performed by the glue helper (§2d seam, the DEC
		 * precedent). Must run BEFORE the transition is applied (it samples the
		 * caller's live r1/LR; ExcEnter never touches them, but ordering here
		 * mirrors the real stub: SPR saves, then dispatch). Also the delivered-sc
		 * counter site (P-M4). */
		const uint32 caller_r1 = gpr(1), caller_lr = lr();
		SheepExcSyscallShim(caller_r1, caller_lr, gpr(0), t.pc);
		apply_exception_entry(ExcEntryPlan::with_sprg_save(t, caller_r1, caller_lr),
		                      "HOST_SC", "sc_t");
		ns_nk_copy_access::syscall_applied(regs_ptr(), syscall_pc, opcode);
		return;  /* NO increment_pc — PC set absolutely */
	}
	/* paravirtual: byte-identical legacy */
	execute_illegal(opcode);
#else
	cr().set_so(0, execute_do_syscall && !execute_do_syscall(this));
#endif
	increment_pc(4);
}

/**
 *		Instructions dealing with system registers
 **/

void powerpc_cpu::execute_mcrf(uint32 opcode)
{
	const int crfS = crfS_field::extract(opcode);
	const int crfD = crfD_field::extract(opcode);
	cr().set(crfD, cr().get(crfS));
	increment_pc(4);
}

void powerpc_cpu::execute_mcrfs(uint32 opcode)
{
	const int crfS = crfS_field::extract(opcode);
	const int crfD = crfD_field::extract(opcode);

	// The contents of FPSCR field crfS are copied to CR field crfD
	const uint32 m = 0xf << (28 - 4 * crfS);
	cr().set(crfD, (fpscr() & m) >> (28 - 4 * crfS));

	// All exception bits copied (except FEX and VX) are cleared in the FPSCR
	fpscr() &= ~(m & (FPSCR_FX_field::mask() | FPSCR_OX_field::mask() |
					  FPSCR_UX_field::mask() | FPSCR_ZX_field::mask() |
					  FPSCR_XX_field::mask() | FPSCR_VXSNAN_field::mask() |
					  FPSCR_VXISI_field::mask() | FPSCR_VXIDI_field::mask() |
					  FPSCR_VXZDZ_field::mask() | FPSCR_VXIMZ_field::mask() |
					  FPSCR_VXVC_field::mask() | FPSCR_VXSOFT_field::mask() |
					  FPSCR_VXSQRT_field::mask() | FPSCR_VXCVI_field::mask()));

	// Power ISA v2.07B Book I §4.6.7 requires derived VX/FEX to reflect the
	// remaining sticky causes after mcrfs clears its selected field. QEMU 11.0.2's
	// 750 model confirms zero/zero then mcrfs field 2 changes A0211000 -> 80011000.
	// Recompute here so the interpreter bridge cannot leave a stale summary bit.
	record_fpscr(0);

	increment_pc(4);
}

void powerpc_cpu::execute_mcrxr(uint32 opcode)
{
	const int crfD = crfD_field::extract(opcode);
	const uint32 x = xer().get();
	cr().set(crfD, x >> 28);
	xer().set(x & 0x0fffffff);
	increment_pc(4);
}

void powerpc_cpu::execute_mtcrf(uint32 opcode)
{
	uint32 mask = field2mask[CRM_field::extract(opcode)];
	cr().set((operand_RS::get(this, opcode) & mask) | (cr().get() & ~mask));
	increment_pc(4);
}

template< class FM, class RB, class Rc >
void powerpc_cpu::execute_mtfsf(uint32 opcode)
{
	const uint64 fsf = RB::get(this, opcode);
	const uint32 f = FM::get(this, opcode);
	uint32 m = field2mask[f];

	// FPSCR[FX] is altered only if FM[0] = 1
	if ((f & 0x80) == 0)
		m &= ~FPSCR_FX_field::mask();

	// The mtfsf instruction cannot alter FPSCR[FEX] nor FPSCR[VX] explicitly
	int exceptions = fsf & m;
	exceptions &= ~(FPSCR_FEX_field::mask() | FPSCR_VX_field::mask());

	// Move frB bits to FPSCR according to field mask
	fpscr() = (fpscr() & ~m) | exceptions;

	// Update FPSCR exception bits (don't implicitly update FX)
	record_fpscr(0);

	// Update native FP control word
	if (m & FPSCR_RN_field::mask())
		fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class RB, class Rc >
void powerpc_cpu::execute_mtfsfi(uint32 opcode)
{
	const uint32 crfD = crfD_field::extract(opcode);
	uint32 m = 0xf << (4 * (7 - crfD));

	// IMM is an unshifted nibble; place it in the selected FPSCR field before
	// masking. Applying the field mask directly to IMM silently wrote zero for
	// every field except field 7 (QEMU 750: mtfsfi 0,8 -> FX=1).
	int exceptions = (RB::get(this, opcode) & 0xf) << (4 * (7 - crfD));

	// The mtfsfi instruction cannot alter FPSCR[FEX] nor FPSCR[VX] explicitly.
	exceptions &= m;
	exceptions &= ~(FPSCR_FEX_field::mask() | FPSCR_VX_field::mask());

	// Move immediate to FPSCR according to field crfD
	fpscr() = (fpscr() & ~m) | exceptions;

	// Update native FP control word
	if (m & FPSCR_RN_field::mask())
		fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Update FPSCR exception bits (don't implicitly update FX)
	record_fpscr(0);

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class RB, class Rc >
void powerpc_cpu::execute_mtfsb(uint32 opcode)
{
	const bool set_bit = RB::get(this, opcode);

	// The mtfsb0 and mtfsb1 instructions cannot alter FPSCR[FEX] nor FPSCR[VX] explicitly
	uint32 m = uint32(1) << (31 - crbD_field::extract(opcode));
	m &= ~(FPSCR_FEX_field::mask() | FPSCR_VX_field::mask());

	// PEM mtfsb1 sets sticky FX only on a new exception cause. An
	// already-set cause stays set even if software cleared FX meanwhile.
	const uint32 sticky = FPSCR_OX_field::mask() | FPSCR_UX_field::mask() |
		FPSCR_ZX_field::mask() | FPSCR_XX_field::mask();
	const bool new_cause = set_bit && !(fpscr() & m) &&
		((m & sticky) || fpscr_has_invalid_cause(m));
	fpscr() = (fpscr() & ~m) | (set_bit ? m : 0);
	if (new_cause)
		fpscr() |= FPSCR_FX_field::mask();

	// Recompute only the derived VX/FEX summaries.
	record_fpscr(0);

	// Update native FP control word if FPSCR[RN] changed
	if (m & FPSCR_RN_field::mask())
		fesetround(ppc_to_native_rounding_mode(FPSCR_RN_field::extract(fpscr())));

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

template< class Rc >
void powerpc_cpu::execute_mffs(uint32 opcode)
{
	// Move FPSCR to FPR(FRD)
	operand_fp_dw_RD::set(this, opcode, fpscr());

	// Set CR1 (FX, FEX, VX, VOX) if instruction has Rc set
	if (Rc::test(opcode))
		record_cr1();

	increment_pc(4);
}

/* Forward declaration — ns_vclk_active is defined below near the SPR handlers.
 * Needed by execute_mtmsr (EE-edge re-raise, M3a Task 3). */
#ifdef SHEEPSHAVER
static inline bool ns_vclk_active(void);
#endif

void powerpc_cpu::execute_mfmsr(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
#ifdef SHEEPSHAVER
	ns_ct_priv(NS_CT_PRIV_PR1_MSR, pc(), regs().msr);
#endif
	// Wave 0: return stored MSR (cold value 0xf072 = byte-identical to old hardcode).
	operand_RD::set(this, opcode, regs().msr);
	increment_pc(4);
}

#ifdef SHEEPSHAVER
/* ---- MSR[POW] architectural nap (#421) ----
 *
 * PowerPC OEA: setting MSR[POW] stops the processor until an asynchronous
 * exception. We stored the bit and kept executing, so the NanoKernel's nap
 * idiom -- `mtmsr MSR|POW; isync; b .` at 0x50319df0 -- ran its self-loop at
 * full host speed: NS_INTERP_PCHIST measured 12.6M dispatches of that single
 * branch across 7 nap entries.
 *
 * This is NOT a host accelerator and invents nothing in the interrupt/timer/
 * Cuda complex (R4/#124): no interrupt is created, none is suppressed, and the
 * wake is the ordinary delivery path. We simply decline to EXECUTE while the
 * architecture says the processor is halted. The wait is bounded, so a nap
 * that is never woken degrades to today's spin rather than hanging the guest.
 */
#define NS_MSR_POW 0x00040000u

static uint64 pownap_entries, pownap_wake_pending, pownap_wake_cap, pownap_ns;
static uint64 pownap_trigger_fires;
static uint64 pownap_wake_events;   /* #1999: ring polls run inside a nap (NS_VIRT_EVENTS) */
static uint64 pownap_timer_steps;   /* #2000: scheduler deadlines taken inside a nap */
/* #2001: host sleep calls the nap made, in every mode (1 ms slices, NS_GUEST_CLOCK slices or
 * tickless waits) -- the per-nap host wakeup count the tickless switch is meant to cut. */
static uint64 pownap_host_sleeps;
/* #2001 NS_NAP_TICKLESS counters, CPU thread only. waits = host sleeps taken; kicked =
 * waits ended by idle_resume (interrupt or #1999 queued event); sliced = naps kept at 1 ms
 * because NS_GUEST_CLOCK was armed (see pownap_wait). */
static uint64 pownap_tl_waits, pownap_tl_kicked, pownap_tl_sliced;
static bool pownap_tickless_enabled(void);

static void pownap_dump(void)
{
	if (!pownap_entries)
		return;
	fprintf(stderr, "[MSR-POW] naps=%llu woke_pending=%llu woke_cap=%llu slept=%.2fs host_sleeps=%llu\n",
	        (unsigned long long)pownap_entries,
	        (unsigned long long)pownap_wake_pending,
	        (unsigned long long)pownap_wake_cap,
	        (double)pownap_ns / 1e9,
	        (unsigned long long)pownap_host_sleeps);
	if (pownap_tickless_enabled())
		fprintf(stderr, "[NAP-TICKLESS] naps=%llu waits=%llu kicked=%llu sliced_naps=%llu\n",
		        (unsigned long long)pownap_entries,
		        (unsigned long long)pownap_tl_waits,
		        (unsigned long long)pownap_tl_kicked,
		        (unsigned long long)pownap_tl_sliced);
	if (pownap_trigger_fires)
		fprintf(stderr, "[MSR-POW-TRIGGER] fires=%llu (of %llu woke_pending)\n",
		        (unsigned long long)pownap_trigger_fires,
		        (unsigned long long)pownap_wake_pending);
	/* A separate line, printed only when armed events ended a nap, so the [MSR-POW] line
	 * that existing log readers parse keeps its exact shape. */
	if (pownap_wake_events || pownap_timer_steps)
		fprintf(stderr, "[MSR-POW] in_nap_event_polls=%llu in_nap_timer_steps=%llu "
		        "(NS_VIRT_EVENTS work done inside a nap; the nap continued)\n",
		        (unsigned long long)pownap_wake_events,
		        (unsigned long long)pownap_timer_steps);
}

/* #421 addendum: does pownap_wait's woke_pending outcome force immediate interrupt
 * delivery, or leave the guest to free-spin on `b .` until the next natural
 * check_spcflags() kick? Default-OFF pending A/B (docs/planning/2026-07-29-421-idle-cpu-
 * handoff.md §9): post-poke profiling found the spin loop at 72.3% of all interpreted
 * dispatches, averaging ~472 `b .` re-dispatches per nap between "pending detected" in
 * pownap_wait and actual delivery. */
static bool pownap_trigger_enabled(void)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_M18_MSR_POW_TRIGGER");
		on = (e && e[0] != '0') ? 1 : 0;
	}
	return on > 0;
}

static bool pownap_enabled(void)
{
	static int on = -1;
	if (on < 0) {
		/* Default-ON: honouring POW is the architectural behaviour. Set 0 for
		 * the pre-#421 spin. */
		const char *e = getenv("NS_M18_MSR_POW");
		on = (e && e[0] == '0') ? 0 : 1;
		atexit(pownap_dump);
		fprintf(stderr, "[MSR-POW] architectural nap: %s\n",
		        on ? "HALT until interrupt (#421)" : "SPIN (pre-#421 legacy)");
	}
	return on > 0;
}

/* #2001 NS_NAP_TICKLESS (DEFAULT ON since the 2026-09-26 defaults flip): replace the nap's
 * 1 ms nanosleep poll with a condition-variable wait to its next deadline (the 25 ms cap, or
 * the NS_VIRT_TICK / NS_VIRT_TB pacing ceiling when that is sooner). A TriggerInterrupt kick or
 * #1999 queued event ends the wait early (timer_unix.cpp idle_wait_kick_ns); an in-nap #2000
 * timer step can start another wait. Unset, empty or '1' arm it; '0', 'off', 'false' or 'no'
 * (any case) keep the 1 ms poll; any other value exits 2, so a typo cannot run the control arm
 * under the treatment's name.  Latched once: pownap_wait runs on every nap.
 * Why default-on: fewer host wakeups while the guest idles, same wake sources.  What it does
 * NOT establish: the #2001 idle-CPU / input-latency acceptance is still unmeasured, and under
 * NS_GUEST_CLOCK (default clamp) the nap keeps its 1 ms slices by design, so it is inert there;
 * it acts only when the guest clock is opted out. */
static bool pownap_tickless_enabled(void)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_NAP_TICKLESS");
		if (!e || !e[0] || !strcmp(e, "1")) {
			on = 1;
			const char *gclk_status = !ns_guest_clock_armed()
			    ? "unarmed: active"
			    : (ns_guest_clock_idle_relax_armed()
			        ? "clamp idle-relax: active"
			        : "armed: INERT, 1 ms slices kept");
			fprintf(stderr, "[NAP-TICKLESS] ARMED (%s): MSR[POW] nap waits on the interrupt kick "
			        "until its deadline (cap 25 ms or the virtual-tick ceiling); "
			        "NS_GUEST_CLOCK=%s (#2001)\n",
			        (e && e[0]) ? "env" : "default",
			        gclk_status);
		} else if (!strcmp(e, "0") || !strcasecmp(e, "off") || !strcasecmp(e, "false") ||
		           !strcasecmp(e, "no")) {
			on = 0;
			fprintf(stderr, "[NAP-TICKLESS] OFF (opt-out NS_NAP_TICKLESS=%s): 1 ms nap poll\n", e);
		} else {
			fprintf(stderr, "[NAP-TICKLESS] FATAL: NS_NAP_TICKLESS='%s' (want 1, 0/off/false/no)\n", e);
			exit(2);
		}
	}
	return on > 0;
}

/* Sleep until an asynchronous source is pending, or the cap expires. Returns
 * true iff it woke because a source was pending (vs the cap expiring). */
static bool pownap_wait(uint32 nap_pc, const uint32 *nap_gpr)
{
	const uint64 CAP_NS   = 25000000ull;   /* 25ms; interrupts arrive ~100/s */
	const long   SLICE_NS = 1000000L;      /* 1ms poll granularity (post-poke tuned) */
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	pownap_entries++;
	bool woke_pending = false;
	/* #1950 NS_VIRT_TICK=icount: the tick no longer comes from a host thread, so nothing
	 * would wake this nap for it.  The caller warps the tick counter after the nap
	 * (execute_mtmsr); here the nap only needs a real-time CEILING so an idle guest does
	 * not tick faster than ~60 Hz of wall time: stop sleeping once one nominal period
	 * (16625 us, tick_func's) has passed since the last CPU-thread tick.  This bound changes
	 * only how long the host sleeps, never the counter, so it cannot move where the tick
	 * lands.  Unarmed: vt_pace_ns stays 0 and the loop is unchanged. */
	uint64 vt_pace_ns = 0;
	uint64 vt_tick_pace_ns = 0;   /* #2000: the tick's own ceiling, kept for in-nap timer steps */
	if (ns_virt_tick_armed()) {
		const uint64 now_us = (uint64)t0.tv_sec * 1000000ull + (uint64)t0.tv_nsec / 1000ull;
		const uint64 due_us = ns_virt_tick_state()->last_host_us + 16625ull;
		vt_pace_ns = due_us > now_us ? (due_us - now_us) * 1000ull : 1ull;
		vt_tick_pace_ns = vt_pace_ns;
		/* #1950 increment 2 (NS_VIRT_TB=icount): a DEC deadline sooner than the next tick
		 * shortens the ceiling to that DEC's NOMINAL distance (units -> ns at the documented
		 * rate).  Without this, a DEC nap -- which no longer wakes on a host one-shot -- would
		 * sleep a whole tick period before the warp.  Like the tick ceiling, it bounds only
		 * the host sleep; the warp target (min of the two deadlines) is unchanged by it. */
		/* #2000 (NS_VIRT_EVENTS=cpu): the same applies to a scheduler timer deadline, which
		 * rearm folds into vs->deadline.  `deadline < tick_deadline` is exactly the old
		 * `tb_armed && dec_deadline < tick_deadline` when no timer deadline is armed
		 * (deadline = min(tick, tb_armed ? dec : MAX)), so the TB-only arm is unchanged. */
		const ns_virt_tick_rt *vs = ns_virt_tick_state();
		if (vs->deadline < vs->tick_deadline && vs->deadline > vs->work) {
			uint64 dec_ns = ns_virt_tick_units_to_nominal_ns(vs->deadline - vs->work, vs->units);
			if (!dec_ns)
				dec_ns = 1;
			if (dec_ns < vt_pace_ns)
				vt_pace_ns = dec_ns;
		}
	}
	/* #2001 NS_NAP_TICKLESS: under NS_GUEST_CLOCK=cpu|work the nap stays sliced, because
	 * those paced clocks only advance when ns_guest_clock_nap_sleep notes each slice (capped
	 * at 2 ms) and checkpoints. Under mode=clamp with NS_GCLK_IDLE_RELAX=1 (default; tracker
	 * #36, census #394), guest time is wall time minus whole-process freezes: bracketing the
	 * tickless wait with ns_guest_clock_idle_begin/end lets non-owner timers advance smoothly
	 * and relaxes gclk_heartbeat_main without 1 kHz nap wakeups. */
	const bool clamp_idle_relax = ns_guest_clock_armed() && ns_guest_clock_idle_relax_armed();
	const bool tickless = pownap_tickless_enabled() &&
	                      (!ns_guest_clock_armed() || clamp_idle_relax);
	if (pownap_tickless_enabled() && !tickless)
		pownap_tl_sliced++;
	if (tickless)
		idle_kick_clear();   /* must precede the first pending check; see timer_unix.cpp */
	for (;;) {
		if (ExcAsyncPending()) {
			pownap_wake_pending++;
			woke_pending = true;
			break;
		}
		/* #1999/#2000 NS_VIRT_EVENTS=cpu: a host producer no longer makes its interrupt
		 * pending itself -- it queues it and raises SPCFLAG_CPU_VIRT_EVENTS, and only the CPU
		 * thread's poll applies it.  So the checks above cannot see it until this nap ends:
		 * end it now (counted as a cap-less early exit, not woke_pending, because nothing is
		 * pending YET) and let the poll after this mtmsr drain the ring.  Unarmed: one
		 * predicted-not-taken branch per slice. */
		/* The poll runs HERE, inside the nap, on this (the CPU) thread, instead of ending the
		 * nap: ending it put the guest back in its post-nap `b .` safety loop until the next
		 * interrupt, and under NS_VIRT_TICK=icount every iteration of that loop is a work unit
		 * that races the counter toward the next tick (#1999 follow-up: 23x the work of the
		 * icount-only control).  A drained SetInterruptFlag makes its source pending, which the
		 * check at the top of the loop then wakes on, exactly as a host thread's direct write
		 * used to. */
		if (ns_virt_events_armed() &&
		    ns_virt_events_state()->kick.load(std::memory_order_acquire)) {
			pownap_wake_events++;
			ns_virt_events_nap_poll(nap_pc, nap_gpr);
			continue;
		}
		clock_gettime(CLOCK_MONOTONIC, &t1);
		uint64 el = (uint64)(t1.tv_sec - t0.tv_sec) * 1000000000ull +
		            (uint64)(t1.tv_nsec - t0.tv_nsec);
		if (el >= CAP_NS) {
			pownap_wake_cap++;
			break;
		}
		if (vt_pace_ns && el >= vt_pace_ns) {
			/* #2000 NS_VIRT_EVENTS=cpu composed with icount: take the deadline whose ceiling
			 * ran out (timer, DEC or tick) INSIDE the nap -- warp to it, run the same poll the
			 * next check_spcflags would -- and keep sleeping unless that made a source pending
			 * (the check at the top of the loop).  Ending the nap instead left the guest in its
			 * `b .` loop until a host-timed device interrupt, every iteration counted as work
			 * (the #1999 follow-up's 23x).  Only CAP_NS or a pending source now end an armed
			 * nap.  0 = not armed: warp and end the nap as before. */
			const uint64 ticks_before = ns_virt_tick_state()->consumed;
			const uint64 more = ns_virt_events_armed()
			                  ? ns_virt_events_nap_timer_step(nap_pc, nap_gpr) : 0;
			if (!more)
				break;   /* the virtual tick's pacing ceiling; the caller warps */
			pownap_timer_steps++;
			/* A tick taken in the nap restarts the tick's real-time ceiling from now, the
			 * same 16625 us after the last CPU-thread tick that set it at nap entry. */
			if (ns_virt_tick_state()->consumed != ticks_before)
				vt_tick_pace_ns = el + 16625000ull;
			vt_pace_ns = el + more;
			if (vt_tick_pace_ns && vt_pace_ns > vt_tick_pace_ns)
				vt_pace_ns = vt_tick_pace_ns;
			continue;
		}
		/* #2001: after a #2000 deadline step, recompute the next deadline above before
		 * waiting. A kick from TriggerInterrupt or the #1999 event queue then returns to
		 * the pending/event checks at the top of this loop. The wait is bounded by the same
		 * cap and pacing deadline as the sliced path. */
		if (tickless) {
			uint64 until = CAP_NS - el;
			if (vt_pace_ns && vt_pace_ns - el < until)
				until = vt_pace_ns - el;
			pownap_tl_waits++;
			pownap_host_sleeps++;
			ns_cpu_pace_idle_begin();
			if (clamp_idle_relax)
				ns_guest_clock_idle_begin(until);
			const bool kicked = idle_wait_kick_ns(until);
			if (clamp_idle_relax)
				ns_guest_clock_idle_end();
			ns_cpu_pace_idle_end();
			if (kicked)
				pownap_tl_kicked++;
			continue;
		}
		/* #1981 NS_GUEST_CLOCK=cpu: a napping guest has asked to wait, so the slice it sleeps
		 * is guest time -- but it burns no CPU, so the paced clock would otherwise stand still
		 * and the DEC the nap is waiting for would never expire.  The glue sleeps the same
		 * slice, notes the measured wall time as nap idle (capped at 2 ms per slice, so a
		 * SIGSTOP landing inside the sleep leaks at most that), and checkpoints so the pump
		 * thread sees the time pass while the nap is still in progress.  Unarmed: the
		 * original nanosleep, unchanged. */
		/* #1950 increment 2: with a sub-slice pacing ceiling (a short DEC under NS_VIRT_TB),
		 * sleep only to the ceiling, not a whole 1 ms slice.  Real-time pacing only: the warp
		 * after the nap is the same whatever this sleeps.  Unarmed, vt_pace_ns is 0 and the
		 * slice is SLICE_NS exactly as before. */
		long slice_ns = SLICE_NS;
		if (vt_pace_ns && vt_pace_ns - el < (uint64)slice_ns)
			slice_ns = (long)(vt_pace_ns - el);
		pownap_host_sleeps++;
		ns_cpu_pace_idle_begin();
		if (ns_guest_clock_armed()) {
			ns_guest_clock_nap_sleep(slice_ns);
			ns_cpu_pace_idle_end();
			continue;
		}
		struct timespec ts = { 0, slice_ns };
		nanosleep(&ts, NULL);
		ns_cpu_pace_idle_end();
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	pownap_ns += (uint64)(t1.tv_sec - t0.tv_sec) * 1000000000ull +
	             (uint64)(t1.tv_nsec - t0.tv_nsec);
	return woke_pending;
}
#endif

#ifdef SHEEPSHAVER
#include "ppc-wp4-dec-frame.inc"
#endif

/* WP3 Stage 3 (#3116) applier. Placement is load-bearing for tooling, not the compiler:
 * tools/test_native_transition_producer.py and passive-caller-observer/adapter_fixture.py
 * cut the native-transition block below up to the `#endif` that directly precedes
 * set_msr_architectural. A block placed between them makes that cut end on this block's
 * #endif and the extracted adapters stop compiling. Keep it above the adapter block. */
#ifdef SHEEPSHAVER
void powerpc_cpu::apply_exception_entry(const ExcEntryPlan &plan, const char *srr_kind,
                                        const char *srr_site)
{
#ifdef SHEEPSHAVER
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	// NS_EXC_RING (default off, observation only): record the frame before any register
	// write so msr_before is the interrupted MSR. Unset: one cached compare.
	NS_EXC_RING_APPLY(regs(), plan, srr_kind, srr_site);
    // Any competing entry invalidates the one-use permit before register writes.
    if(wp4_program_witness::active.load())
        wp4_program_witness::core().applying(plan,wp4_program_witness::observation_identity(regs_ptr()));
	if (__builtin_expect(wp4_ext_trial::active && wp4_ext_trial::context_open, false))
		wp4_ext_trial::context_exception(regs_ptr(), plan.entry);
#endif
	if (wp4_dec_frame::active.load())
		wp4_dec_frame::core().applying_entry(plan, wp4_dec_frame::identity(regs_ptr()));
	ns_wp3_apply_count((plan.writes & ExcEntryPlan::WriteDarDsisr) != 0,
	                   (plan.writes & ExcEntryPlan::WriteStubR1Lr) != 0,
	                   (plan.writes & (ExcEntryPlan::SaveSprg1 | ExcEntryPlan::SaveSprg2)) != 0);
	// DSI publishes the fault address and syndrome before the entry frame,
	// so observers of the frame see the fault that produced it.
	if (plan.writes & ExcEntryPlan::WriteDarDsisr) {
		dar_reg() = plan.dar;
		dsisr_reg() = plan.dsisr;
	}
	// Save interrupted registers before SRR publication, as the NK stubs do.
	if (plan.writes & ExcEntryPlan::SaveSprg1)
		sprg_reg(1) = plan.sprg1;
	if (plan.writes & ExcEntryPlan::SaveSprg2)
		sprg_reg(2) = plan.sprg2;

	// Keep the WP3 SRR-write ordering witness between the SPRG and SRR writes,
	// and report while the interrupted MSR and PC are still visible. Inert in
	// production (ns_wp3_srr_write_before returns compile-time false).
	uint32 srr_before0 = 0, srr_before1 = 0;
	const bool trace_srr = srr_kind &&
		ns_wp3_srr_write_before(this, current_execute_depth(), srr_kind, srr_site,
		                        &srr_before0, &srr_before1);
	srr0_reg() = plan.entry.srr0;
	srr1_reg() = plan.entry.srr1;
	if (trace_srr)
		ns_wp3_srr_write_after(this, current_execute_depth(), srr_kind, srr_site,
		                       srr_before0, srr_before1);
	set_msr_architectural(plan.entry.msr);
	// The unavailable stubs install their handler ABI after the MSR commit.
	if (plan.writes & ExcEntryPlan::WriteStubR1Lr) {
		gpr(1) = plan.r1;
		lr() = plan.lr;
	}
	// During MSR publication observers still see the interrupted PC. Publish
	// the handler only once the full register frame is ready for dispatch.
	pc() = plan.entry.pc;
}
#endif

#ifdef SHEEPSHAVER
/* Foreign supervisor realm (guest_vec_route.h). The realm check is a few loads; the
 * first call of the process prints the [EXC-GUEST-VEC] ARMED line on every arm. */
bool powerpc_cpu::guest_vector_foreign()
{
	return ns_guest_vec::foreign_route(regs().sdr1, regs().sprg[0]);
}

ExcTransition powerpc_cpu::guest_vector_route(uint32 vec, const ExcTransition &arch,
                                              const char *site)
{
	return SheepExcGuestVectorRoute(vec, arch, (uint32)pc(), regs().msr, regs().sprg[0],
	                                regs().sprg[3], site);
}

void powerpc_cpu::guest_vector_enter(uint32 vec, const ExcTransition &arch, const char *site)
{
	const ExcTransition t = guest_vector_route(vec, arch, site);
	NS_EXC_RING_HINT(vec);
	/* Architectural frame only: SRR0, SRR1, MSR (IR=DR=0, LE from ILE), PC = physical
	 * vector. The guest's stub saves r1/LR; nothing of the NanoKernel is touched. */
	apply_exception_entry(ExcEntryPlan(t), "HOST_GUEST_VEC", site);
}
#endif

#ifdef SHEEPSHAVER
// The adapter runs synchronously on the committing CPU, not an RPC reporter.
// Scope covers only the named register assignment, before any MMU notification.
static ns_native_transition::Core &ns_native_transition_core();
static void ns_native_transition_finish() { ns_native_transition_core().finish(); }
static bool ns_native_transition_sink(void *,const char *bytes,size_t size)
{
    flockfile(stderr);
    const bool written=fwrite(bytes,1,size,stderr)==size;
    const bool flushed=fflush(stderr)==0;
    funlockfile(stderr);
    return written && flushed;
}
static ns_native_transition::Core &ns_native_transition_core()
{
    // NS_TERM_DUMP exits on its drain thread without stopping the CPU. Keep
    // the recorder and its mutex alive after finish(): a late CPU commit must
    // lock live storage to see closed_, not a destroyed mutex. Placement new
    // uses static storage, so no heap/OOM path or shutdown destructor is added.
    alignas(ns_native_transition::Core) static unsigned char storage[sizeof(ns_native_transition::Core)];
    static ns_native_transition::Core *const core=new (storage) ns_native_transition::Core;
    static const bool configured=[] {
        const int saved=errno;
        const bool armed=core->configure(getenv("NS_NATIVE_TRANSITION_OBSERVER"),
            getenv("NS_NATIVE_TRANSITION_NONCE"),(unsigned long)getpid(),
            ns_native_transition_sink,nullptr);
        if(armed) atexit(ns_native_transition_finish);
        else if(const char *gate=getenv("NS_NATIVE_TRANSITION_OBSERVER")) {
            if(!strcmp(gate,"1"))
                fprintf(stderr,"[NATIVE-TRANSITION-REFUSED] invalid supplied nonce; observation unavailable\n");
        }
        errno=saved;
        return armed;
    }();
    (void)configured;
    return *core;
}
class NsNativeTransitionCapture {
    ns_native_transition::Core &core_;
    const powerpc_registers &registers_;
    const void *cpu_;
    const char *site_;
    uint32_t pc_;
    ns_native_transition::State before_;
    bool enabled_;
public:
    NsNativeTransitionCapture(const powerpc_registers &r,const void *cpu,const char *site)
        : core_(ns_native_transition_core()), registers_(r),cpu_(cpu),site_(site),pc_(0),
          enabled_(core_.enabled()) {
        if(enabled_) { pc_=r.pc; before_=ns_native_transition::capture(r); }
    }
    void committed() {
        if(enabled_) core_.transition(cpu_,site_,pc_,before_,ns_native_transition::capture(registers_));
    }
};
#endif

void powerpc_cpu::set_msr_architectural(uint32 value, const char *caller)
{
#ifdef SHEEPSHAVER
	// Even same-value exception/RFI commits invalidate a selected diagnostic window.
	if (__builtin_expect(ns_copy_call_observer_on, false)) ns_copy_call_observer_invalidate("msr-architectural-commit");
#endif
#ifdef SHEEPSHAVER
	const uint32 previous = regs().msr;
    NsNativeTransitionCapture native_transition(regs(),this,"msr-architectural-commit");
#endif
	regs().msr = value;
#ifdef SHEEPSHAVER
	/* PPC-LE: receipt for every MSR[LE] change (mtmsr, rfi, exception entry); one
	 * XOR and test otherwise. Observation only. */
	if (__builtin_expect(((previous ^ value) & 1u) != 0, 0))
		ppc_le_edge_note(previous, value, caller, (uint32)pc());
    native_transition.committed();
	if (__builtin_expect(ns_wp3_line_witness::enabled, false) && ExcEdgeReRaise(previous, value, 1))
		ns_wp3_line_witness::ee_rise(caller, execute_depth, ExcAsyncPending());
#endif
#ifdef SHEEPSHAVER
	/* The live MMU accessors consult this shadow rather than regs().msr. Notify
	 * beside every architectural assignment so mtmsr, rfi, and exception entry
	 * cannot disagree about the active address space. Native ownership is an
	 * independent activation: a real DSI under that guard must notify too. */
	/* #1621 S3: NS_M18_XLATE keeps the PML shadow in step too -- the canonical DSI/ISI
	 * transactions it hands faults to refuse a CPU/PML register mismatch. */
	if (PagedMmuEnabled() || ns_core99_native_engine_active() ||
	    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
	    newsheep::nkdr::internal::guest_isi_live_route_requested() ||
	    ns_xlate_requested)
		pml_live_notify_msr(value);
	if (__builtin_expect(ns_m18_2337_history_on != 0, false))
		ns_m18_2337_history_note(ns2337::MsrStore, regs_ptr(), execute_depth,
			pc(), 0, previous);
#endif
}

void powerpc_cpu::execute_mtmsr(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	ns_ct_priv(NS_CT_PRIV_PR1_MSR, pc(), regs().msr);   /* #2927: count-only */
	// Wave 0: store MSR (previously silently dropped via execute_illegal).
	// Replicate the NS_LOG_ILLEGAL mtmsr/MSR[VEC] telemetry from execute_illegal
	// (:167-171) — live AltiVec-probe diagnostic; must not be orphaned.
	uint32 rs = rS_field::extract(opcode);
	uint32 val = gpr(rs);
#ifdef SHEEPSHAVER
	uint32 old_msr = regs().msr;
	bool irq_after_pc_commit = false;
#endif
	set_msr_architectural(val);
	static const bool s_log_illegal = MachineEnvFlag("NS_LOG_ILLEGAL");
	if (s_log_illegal) {
		fprintf(stderr, "[NS_LOG_ILLEGAL] mtmsr pc=%08x op=%08x rS=r%u val=%08x MSR[VEC]=%s\n",
		        pc(), opcode, rs, val, (val & 0x02000000) ? "SET" : "clear");
	}
#ifdef SHEEPSHAVER
	irq_after_pc_commit = represent_msr_irq(old_msr, val, MsrIrqSite::mtmsr);

	/* #421: the guest just asked the processor to HALT. Do that instead of
	 * executing its `b .` safety-net loop at full speed. Placed after the EE
	 * edge above so an already-pending interrupt is delivered rather than
	 * napped on. */
	if ((val & NS_MSR_POW) && MachineProfileIsNewWorld() && ns_vclk_active() &&
	    pownap_enabled()) {
		bool woke_pending = pownap_wait((uint32)pc(), regs().gpr);
		/* #1950 NS_VIRT_TICK=icount idle rule: a napping guest retires no work, so without
		 * this it would never reach the next deadline.  Warp the counter to that deadline on
		 * EVERY nap, whatever woke it (a pending source, the pacing ceiling or the cap):
		 * making the warp conditional on why the nap ended would make the tick point depend
		 * on host timing again.  The flag is consumed by the poll that follows this mtmsr.
		 * Consequence, stated: while other sources (DEC, host IRQs) wake naps more often
		 * than the pacing ceiling, idle ticks run faster than 60 Hz of wall time. */
		if (ns_virt_tick_armed() && ns_virt_tick_cpu_nap_warp())
			spcflags().set(SPCFLAG_CPU_VIRT_TICK);
		/* #1938 Stage A (NS_DETLOG, default off): how long the nap lasted is host-paced
		 * (1 ms slices, or kickable waits under NS_NAP_TICKLESS; 25 ms cap), so TB
		 * advances by a host-chosen amount across it; the
		 * record names the boundary and whether a source was pending or the cap expired. */
		if (__builtin_expect(ns_detlog_armed(), 0)) {
			uint64_t ord[NS_DETLOG_NORD];
			ns_detlog_read_cpu_ordinals(ord);
			ns_detlog_cpu(NS_DETLOG_K_POWNAP, pc(), woke_pending ? 1u : 0u, 0,
			              ns_detlog_reghash(regs().gpr), ord);
		}
		/* #421 EE-gating probe (NS_M18_POWNAP_EE_LOG, default-OFF, diagnostic
		 * only, capped): does the guest's own nap value keep MSR[EE]=1? If
		 * delivery is gated pending->depth->EE (sheepshaver_glue.cpp
		 * ExcDeliveryDecision) and EE=0 here, TRIGGER_INTERRUPT cannot shorten
		 * the pending->delivered gap -- delivery stays blocked on whatever
		 * later re-enables EE, independent of when TRIGGER was set. */
		{
			static int s_ee_log = -1, s_ee_n = 0;
			if (s_ee_log < 0) {
				const char *e = getenv("NS_M18_POWNAP_EE_LOG");
				s_ee_log = (e && e[0] && e[0] != '0') ? 1 : 0;
			}
			if (s_ee_log && woke_pending && s_ee_n++ < 20) {
				const int dec_pending = VirtClockDECPending(&g_virt_clock) ? 1 : 0;
				const int ext_pending = SheepExcExtPending() ? 1 : 0;
				const int host_pending = SheepExcHostIrqPending() ? 1 : 0;
				int pending = dec_pending || ext_pending || host_pending;
				ExcDecision d = ExcDeliveryDecision(pending, current_execute_depth(),
				                                     regs().msr, 0);
				fprintf(stderr, "[POWNAP-EE] #%d nap-val EE=%d MSR[EE]=%d pc=%08x "
				        "depth=%d pending=%d(dec=%d ext=%d host=%d) "
				        "decision=%d(0=NONE 1=DEFER_DEPTH 2=DEFER_EE "
				        "3=DEFER_NATIVE 4=DELIVER)\n",
				        s_ee_n, (val & 0x8000) ? 1 : 0,
				        (regs().msr & 0x8000) ? 1 : 0, pc(),
				        current_execute_depth(), pending, dec_pending, ext_pending,
				        host_pending, (int)d);
			}
		}
		/* #421 addendum, NS_M18_MSR_POW_TRIGGER (default-OFF, pending A/B):
		 * pownap_wait polls the same pending sources check_spcflags' HANDLE arm
		 * later re-derives, but detecting "pending" here does not itself deliver
		 * the interrupt -- the guest resumes at the nap's `isync; b .` and
		 * re-executes it until the next natural check_spcflags() kick sets
		 * SPCFLAG_CPU_HANDLE_INTERRUPT. Measured (2026-07-28, one run): ~472
		 * `b .` re-dispatches per nap in that gap, 72.3% of all interpreted
		 * dispatches post-#421. Setting TRIGGER here does not invent an
		 * interrupt -- it is the same signal pownap_wait already found,
		 * surfaced through the ordinary cross-thread trigger_interrupt() path
		 * one block boundary earlier instead of waiting for an unrelated kick. */
		if (woke_pending && pownap_trigger_enabled()) {
			pownap_trigger_fires++;
			trigger_interrupt();
		}
	}
#endif
	increment_pc(4);
#ifdef SHEEPSHAVER
	// The exact handoff belongs after both MSR and PC commit. In particular
	// the optional pownap above can service events while the PC is still here.
	if (irq_after_pc_commit)
		present_exact_msr_irq();
#endif
}

#ifdef SHEEPSHAVER
// Call at the architectural opcode's original observation point. Mtmsr
// observes before its optional nap, whereas RFI observes after PC commit.
bool powerpc_cpu::represent_msr_irq(uint32 old_msr, uint32 new_msr, MsrIrqSite site)
{
	if (!MachineProfileIsNewWorld() || !ns_vclk_active() ||
	    !ExcEdgeReRaise(old_msr, new_msr, ExcAsyncPending() || tau_async_pending()))
		return false;

	/* M8 slot-4 consumption Task A (NS_NW_IRQ_CONSUME, default OFF):
	 * rfi-atomicity emulation. The riser stub's mtmsr raises EE BEFORE the
	 * ctx reloads + bctr complete; firing this edge here delivers at a
	 * block boundary INSIDE the reload region and saves a torn ctx (the
	 * 0x9040-image self-loop — Task-0 recon Q-C1 [PROBE✓], observed
	 * directly as `EXT delivered #1: restart=50318018`). Oracle: the raw
	 * NK tail is `mtspr SRR0,r10; mtspr SRR1,r11; ...; rfi`
	 * (rom901_inventory.bin 0x3244d8-0x324524) — MSR.EE and the resume PC
	 * rise ATOMICALLY. Emulate that: when the edge fires with pc() inside
	 * the riser stub window, LATCH it; check_spcflags' HANDLE arm holds
	 * delivery until the first block boundary outside the stub+reload
	 * windows (past the bctr). Windows are patch-time-filled by
	 * rom_patches.cpp (single source, ACK note 1); riser-conditional by
	 * construction (rev-2 A7): riser opted out => armed=0 + empty window
	 * => this latch is dead and behavior is byte-identical.
	 *
	 * Re-pin 2026-06-12 (one-iteration rule, plan addendum): the latch
	 * path does NOT trigger_interrupt() — the original shape (latch +
	 * trigger + HANDLE re-arm hold) STARVED the guest: the JIT exits on
	 * non-empty spcflags at block entry before executing, so a re-armed
	 * HANDLE is a pure dispatcher spin (boot s4ta-b1r: held=1.12e9,
	 * fired=0, guest frozen at 0x318018 with the defer-pass register
	 * values). Passive form instead: latch silently, let the guest run
	 * the reload+bctr unmolested, and let the NEXT natural kick (DEC
	 * cadence / host edge re-check) poll delivery at an out-of-window
	 * boundary where check_spcflags' fire check releases the latch.
	 * Deferred-edge delivery latency is bounded by the next natural
	 * kick — the diagnostic boot's DEC metronome. */
	if (site == MsrIrqSite::mtmsr && ExcIrqConsumeEnabled() && g_exc_riser_window.armed &&
	    ExcDeferredEdgeLatch(pc(), g_exc_riser_window.stub_base,
	                         g_exc_riser_window.stub_end)) {
		g_exc_deferred_ee_edge = 1;
		if (g_exc_consume_stats.deferred++ < 4)
			fprintf(stderr, "[IRQ-CONSUME] EE edge deferred at pc=%08x (stub %08x-%08x)\n",
			        pc(), g_exc_riser_window.stub_base, g_exc_riser_window.stub_end);
		return false;
	}

	if (wp3_line_exact_irq_boundary())
		return true;

	trigger_interrupt();
	ns_wp3_line_witness::line_post("msr-trigger", execute_depth);
	return false;
}
#endif

void powerpc_cpu::execute_mtsr(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	ns_ct_priv(NS_CT_PRIV_PR1_SR, pc(), regs().msr);
	// Wave 0: store to segment register SR[n] (previously silently dropped).
	uint32 mtsr_idx = SR_field::extract(opcode);
	uint32 mtsr_val = gpr(rS_field::extract(opcode));
	const bool sr_changed_mtsr_idx = regs().sr[mtsr_idx] != mtsr_val;   /* #1621 S3: flush only on change */
	regs().sr[mtsr_idx] = mtsr_val;
	regs().reserve_valid = 0;
	if (nk_mmu_trace_enabled())
		nk_mmu_trace_record(NK_MMU_MTSR, pc(), opcode, mtsr_idx, mtsr_val);
	if (PagedMmuEnabled() || ns_core99_native_engine_active() ||
	    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
	    newsheep::nkdr::internal::guest_isi_live_route_requested() ||
	    ns_xlate_requested)
		pml_live_notify_sr(mtsr_idx, mtsr_val);
	/* #1621 S3 / #3493: a segment register names the VSID for PTE translations in
	 * segment mtsr_idx; flush only PTE entries in that segment. */
	if (sr_changed_mtsr_idx)
		ns_xlate_flush_segment(mtsr_idx);
	increment_pc(4);
}

void powerpc_cpu::execute_mtsrin(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	ns_ct_priv(NS_CT_PRIV_PR1_SR, pc(), regs().msr);
	// Wave 0: store to SR indexed by high 4 bits of rB (previously silently dropped).
	uint32 mtsrin_idx = gpr(rB_field::extract(opcode)) >> 28;
	uint32 mtsrin_val = gpr(rS_field::extract(opcode));
	const bool sr_changed_mtsrin_idx = regs().sr[mtsrin_idx] != mtsrin_val;   /* #1621 S3: flush only on change */
	regs().sr[mtsrin_idx] = mtsrin_val;
	regs().reserve_valid = 0;
	if (nk_mmu_trace_enabled())
		nk_mmu_trace_record(NK_MMU_MTSRIN, pc(), opcode, mtsrin_idx, mtsrin_val);
	if (PagedMmuEnabled() || ns_core99_native_engine_active() ||
	    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
	    newsheep::nkdr::internal::guest_isi_live_route_requested() ||
	    ns_xlate_requested)
		pml_live_notify_sr(mtsrin_idx, mtsrin_val);
	/* #1621 S3 / #3493: a segment register names the VSID for PTE translations in
	 * segment mtsrin_idx; flush only PTE entries in that segment. */
	if (sr_changed_mtsrin_idx)
		ns_xlate_flush_segment(mtsrin_idx);
	increment_pc(4);
}

/* #1621 S3: TLB management (design §3.3, Q8).  These were undecoded and dropped as
 * illegal (ignoreillegal defaults true); the NanoKernel issues tlbie at 7 sites and tlbsync
 * at 6 after editing PTEs.  Under NS_M18_XLATE the software TLB must see them, or a cached
 * translation outlives the PTE the guest just changed (a stale frame, the §3.1 split in
 * time).  tlbsync orders tlbie across processors; on one CPU with a synchronous software
 * TLB it has nothing left to wait for.
 *
 * #2927: with XLATE unarmed they are a named no-op, no longer routed through
 * execute_illegal.  Exact, not lenient: the software TLB they invalidate is empty before
 * arming, and arming resets it and clears the JIT TLB (ns_xlate_try_arm, guest_xlate_arm);
 * on Routed and OldWorld arms XLATE never arms and these stay no-ops as before.  Changes from the old
 * route: they no longer reach NS_LOG_ILLEGAL or the NS_STUB_TRACE illegal counters, and
 * ignoreillegal=false no longer aborts on them (they are not illegal).  Counted as
 * benign_tlb_unarmed in the [ILLEGAL-OPCODE] report and, under NS_CONTRACT_TRIPWIRE, as
 * illegal_nop.tlb_pre_xlate (#2943), which this arm must keep feeding. */
static inline void ns_tlb_unarmed_nop(void) { s_illegal_benign_tlb_unarmed++; }
void powerpc_cpu::execute_tlbie(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	regs().reserve_valid = 0;
	if (__builtin_expect(ns_xlate_armed == 0, 1)) {
		ns_tlb_unarmed_nop();
		ns_ct_illegal_nop(opcode, pc());   /* tripwire row illegal_nop.tlb_pre_xlate */
		increment_pc(4);
		return;
	}
	/* #2927: privilege row only once XLATE decodes it; the unarmed arm above is the named
	 * no-op and feeds the tripwire's illegal_nop.tlb_pre_xlate row itself. */
	ns_ct_priv(NS_CT_PRIV_PR1_TLB, pc(), regs().msr);
	guest_xlate_invalidate_page(gpr(rB_field::extract(opcode)));
	ns_xlate_jit_tlb_invalidate(gpr(rB_field::extract(opcode)));
	ns_xlate_dcache_flush_pending |= 2u;   /* #1621 S3: whole decode cache (see the flag) */
	increment_pc(4);
}

void powerpc_cpu::execute_tlbia(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
	regs().reserve_valid = 0;
	if (__builtin_expect(ns_xlate_armed == 0, 1)) {
		ns_tlb_unarmed_nop();
		ns_ct_illegal_nop(opcode, pc());   /* tripwire row illegal_nop.tlb_pre_xlate */
		increment_pc(4);
		return;
	}
	/* #2927: privilege row only once XLATE decodes it; the unarmed arm above is the named
	 * no-op and feeds the tripwire's illegal_nop.tlb_pre_xlate row itself. */
	ns_ct_priv(NS_CT_PRIV_PR1_TLB, pc(), regs().msr);
	guest_xlate_flush_all("tlbia");
	ns_xlate_jit_tlb_clear();
	ns_xlate_dcache_flush_pending |= 1u;   /* #1621 S3: whole decode cache (see the flag) */
	increment_pc(4);
}

void powerpc_cpu::execute_tlbsync(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(ns_xlate_armed == 0, 1)) {
		ns_tlb_unarmed_nop();
		ns_ct_illegal_nop(opcode, pc());   /* tripwire row illegal_nop.tlb_pre_xlate */
		increment_pc(4);
		return;
	}
	/* #2927: privilege row only once XLATE decodes it; the unarmed arm above is the named
	 * no-op and feeds the tripwire's illegal_nop.tlb_pre_xlate row itself. */
	ns_ct_priv(NS_CT_PRIV_PR1_TLB, pc(), regs().msr);
	increment_pc(4);
}

void powerpc_cpu::execute_mfsr(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	ns_ct_priv(NS_CT_PRIV_PR1_SR, pc(), regs().msr);
	// Wave 0: return stored SR[n] (previously returned 0 from JIT / garbage from interp).
	operand_RD::set(this, opcode, regs().sr[SR_field::extract(opcode)]);
	increment_pc(4);
}

void powerpc_cpu::execute_mfsrin(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	ns_ct_priv(NS_CT_PRIV_PR1_SR, pc(), regs().msr);
	// Wave 0: return stored SR indexed by high 4 bits of rB (previously returned 0).
	operand_RD::set(this, opcode, regs().sr[gpr(rB_field::extract(opcode)) >> 28]);
	increment_pc(4);
}

static inline uint64 get_tb_ticks(void);	// defined below; used by the synthetic decrementer

/* M2 (MACHINE-LAYER-PLAN §2c): one gate for all virtual-clock SPR seams.
 * Resolution (once): NS_SYNTH_DEC, if set, is honored as a deprecated alias
 * (=0 forces the clock OFF on any profile - escape hatch; non-zero forces it ON,
 * absorbing the old synthetic-DEC experiment); otherwise the newworld profile
 * gets the clock, paravirtual stays frozen (byte-identical default). */
static inline bool ns_vclk_active(void)
{
	static const int active = []() -> int {
		const char *e = getenv("NS_SYNTH_DEC");
		if (e) {
			fprintf(stderr, "[VCLK] NS_SYNTH_DEC is deprecated (absorbed by the M2 "
			        "virtual clock); honoring it as a force-%s override\n",
			        e[0] != '0' ? "on" : "off");
			return e[0] != '0';
		}
		return MachineProfileIsNewWorld() ? 1 : 0;
	}();
	return active != 0;
}

/* HID0 (SPR 1008) model, #2927. Upstream SheepShaver (kpx_cpu, 2003) never ran supervisor
 * code, so every SPR it did not know read 0 and dropped writes. On the NewWorld arms the
 * real NanoKernel runs, and to READY on 9.2.2/v02.28 its HID0 traffic is the slot-5 power
 * service (NK+0x9dac/9dcc/9e08: read HID0, write it with the DOZE/NAP/SLEEP field from
 * KDP+0x6b8/0x6b9 plus bit 15, `mtmsr POW`, `b .`, restore the read value on wake). That
 * path never branches on what it read, so storing the register is invisible there; it
 * matters to NK paths that read back what they or an earlier write left (the cache-status
 * query at NK+0xaac4 tests the ICE/DCE field; the reset-vector stub tests bit 15).
 *
 * Plain terms: HID0 now remembers what the guest wrote. It does NOT drive anything: caches,
 * nap/doze selection and MSR[POW] behaviour are unchanged (main naps on POW alone), and no
 * bit is masked or self-clears (the NK clears its own flash-invalidate bits, NK+0xa104).
 * NS_HID0_MODEL=0 restores the legacy read-0/drop-write stub for an A/B or a rollback. */
static bool ns_hid0_model_armed(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_HID0_MODEL");
		cached = e && e[0] == '0' && e[1] == '\0' ? 0 : 1;
		fprintf(stderr, "[HID0-MODEL] armed=%d (%s)\n", cached,
		        cached ? "default on; NS_HID0_MODEL=0 restores read-0/drop-write"
		               : "opted out by NS_HID0_MODEL=0: legacy read-0/drop-write");
	}
	return cached == 1;
}

template< class SPR >
void powerpc_cpu::execute_mfspr(uint32 opcode)
{
	const uint32 spr = SPR::get(this, opcode);
	if (spr & 0x10u)   /* supervisor-only SPR (PEM); #3117 privileged gate */
		NS_WP4_PRIVILEGED_GATE(opcode);
	uint32 d;
	if (ns_ct_on() && (spr & 0x10u))	/* SPR bit 4 set = supervisor-only SPR (PEM) */
		ns_ct_priv(NS_CT_PRIV_PR1_SPR, pc(), regs().msr);
	switch (spr) {
	case powerpc_registers::SPR_XER:	d = xer().get();break;
	case powerpc_registers::SPR_LR:		d = lr();		break;
	case powerpc_registers::SPR_CTR:	d = ctr();		break;
	case powerpc_registers::SPR_VRSAVE:	d = vrsave();	break;
#ifdef SHEEPSHAVER
	case powerpc_registers::SPR_SDR1:
		d = regs().sdr1;
		break;
	case powerpc_registers::SPR_DSISR:
		d = regs().dsisr;
		break;
	case powerpc_registers::SPR_DAR:
		d = regs().dar;
		break;
	case powerpc_registers::SPR_SRR0:
		d = regs().srr0;
		break;
	case powerpc_registers::SPR_SRR1:
		d = regs().srr1;
		break;
	case powerpc_registers::SPR_PVR: {
		extern uint32 PVR;
		d = PVR;
		break;
	}
	case powerpc_registers::SPR_SPRG0:
	case powerpc_registers::SPR_SPRG0 + 1:
	case powerpc_registers::SPR_SPRG0 + 2:
	case powerpc_registers::SPR_SPRG3:
		/* SPRG0-3: real scratch registers. The New World nanokernel stores its per-CPU/KernelData
		 * pointer here and reads it back; dropping them (returning 0) caused a spinlock deadlock. */
		d = regs().sprg[spr - powerpc_registers::SPR_SPRG0];
		break;
	case powerpc_registers::SPR_IBAT0U ... powerpc_registers::SPR_DBAT3L:
		d = regs().bat[spr - powerpc_registers::SPR_IBAT0U];
		break;
	case 22: {	/* DEC (decrementer) — M2 virtual clock (MACHINE-LAYER-PLAN §2c) */
		/* Newworld (or NS_SYNTH_DEC force-on): a real down-counter honoring mtspr,
		 * with the expiry condition latched (delivery is M3). Cold state (no mtspr
		 * yet) is 0 - TB, bit-identical to M1's synthetic counter. VirtClockReady
		 * guards the NS_TEST_HEX-style early paths (clock is init'd there too, but
		 * belt-and-braces: an unready clock reads as the legacy synthetic value).
		 *
		 * History: NS_SYNTH_DEC first surfaced this need (parcels 9.0.1 nanokernel
		 * spin-wait at ROM 0x3127a8). M1 made it newworld-default. M2 absorbs it
		 * into the virtual clock — NS_SYNTH_DEC is now a deprecated force override. */
		if (ns_vclk_active()) {
			d = VirtClockReady(&g_virt_clock)
			    ? VirtClockReadDEC(&g_virt_clock)
			    : (uint32)(0u - (uint32)get_tb_ticks());
			/* #1938 Stage A (NS_DETLOG, default off): the DEC value is host-time derived
			 * and VirtClockReadDEC may latch a lazy expiry here, so this read is a candidate
			 * first divergence.  The JIT compiles mfspr natively only for LR/CTR/VRSAVE/XER
			 * and SRR0/SRR1/SPRG0-3 (#2927); DEC falls back to this handler in every lane. */
			if (__builtin_expect(ns_detlog_armed(), 0)) {
				uint64_t ord[NS_DETLOG_NORD];
				ns_detlog_read_cpu_ordinals(ord);
				ns_detlog_cpu(NS_DETLOG_K_DEC_READ, (uint32)pc(), d, 0,
				              ns_detlog_reghash(regs().gpr), ord);
			}
			break;
		}
		d = 0;
		if (ns_stub_on()) ns_stub_mfspr[ns_stub_phase][spr & 1023]++;
		break;
	}
	case powerpc_registers::SPR_THRM1:
	case powerpc_registers::SPR_THRM2:
	case powerpc_registers::SPR_THRM3:
		// #323: Read ONLY resolved MachineConfig (never getenv per instruction).
		// Switch OFF retains exact legacy read-0 + ns_ct_spr behaviour.
		if (CurrentMachineConfig().experimental_tau) {
			d = (spr == powerpc_registers::SPR_THRM3)
				? regs().thrm3
				: tau_read_thrm((int)(spr - powerpc_registers::SPR_THRM1));
			break;
		}
		d = 0;
		if (ns_stub_on()) ns_stub_mfspr[ns_stub_phase][spr & 1023]++;
		ns_ct_spr(0, spr, pc());
		break;
	case powerpc_registers::SPR_HID0:	/* stored state, see ns_hid0_model_armed */
		if (ns_hid0_model_armed()) {
			d = regs().hid0;
			break;
		}
		d = 0;
		if (ns_stub_on()) ns_stub_mfspr[ns_stub_phase][spr & 1023]++;
		ns_ct_spr(0, spr, pc());   /* rollback arm is an unmodelled SPR again: count it */
		break;
	default:
		d = 0;
		if (ns_stub_on()) ns_stub_mfspr[ns_stub_phase][spr & 1023]++;  /* faked-0 SPR read */
		ns_ct_spr(0, spr, pc());   /* #2927: unmodelled SPR reads 0 */
#else
	default: execute_illegal(opcode);
#endif
	}
	operand_RD::set(this, opcode, d);
	increment_pc(4);
}

template< class SPR >
void powerpc_cpu::execute_mtspr(uint32 opcode)
{
	const uint32 spr = SPR::get(this, opcode);
	if (spr & 0x10u)   /* supervisor-only SPR (PEM); #3117 privileged gate */
		NS_WP4_PRIVILEGED_GATE(opcode);
	const uint32 s = operand_RS::get(this, opcode);
	if (ns_ct_on() && (spr & 0x10u))	/* supervisor-only SPR, as in execute_mfspr */
		ns_ct_priv(NS_CT_PRIV_PR1_SPR, pc(), regs().msr);
#ifdef SHEEPSHAVER
	/* Flush deferred icbi before SDR1 or BAT updates change address translation.
	 * Placed before switch (spr) to keep source-slicing fixtures intact. */
	if (spr == powerpc_registers::SPR_SDR1 ||
	    (spr >= powerpc_registers::SPR_IBAT0U && spr <= powerpc_registers::SPR_DBAT3L)) {
		if (__builtin_expect(cache_range.start != cache_range.end, false))
			execute_invalidate_cache_range((uint32)pc(), 1);
	}
#endif

	switch (spr) {
	case powerpc_registers::SPR_XER:	xer().set(s);	break;
	case powerpc_registers::SPR_LR:		lr() = s;		break;
	case powerpc_registers::SPR_CTR:	ctr() = s;		break;
	case powerpc_registers::SPR_VRSAVE:	vrsave() = s;	break;
#ifdef SHEEPSHAVER
	case powerpc_registers::SPR_SDR1: {
#ifdef NS_PASSIVE_CALLER_OBSERVER_H
        NsPassiveCallerContext caller_context={&regs(),this};
        ns_passive_caller::Writer caller_writer(ns_passive_caller_core(),
            ns_passive_caller_read,&caller_context,opcode,s);
#endif
        NsNativeTransitionCapture native_transition(regs(),this,"mtspr-sdr1");
		/* #2967 census: same-value rewrite or a change.  maybe_unused: source-extracting tool
		 * fixtures (test_passive_caller_observer, test_native_transition_producer) compile this
		 * case only up to the trace call, before the census note that reads it. */
		[[maybe_unused]] const uint32 sdr1_before = regs().sdr1;
		regs().sdr1 = s;
#ifdef NS_PASSIVE_CALLER_OBSERVER_H
        caller_writer.assigned();
#endif
        native_transition.committed();
		if (nk_mmu_trace_enabled())
			nk_mmu_trace_record(NK_MMU_MTSDR1, pc(), opcode, 0, s);
        const bool caller_notify=PagedMmuEnabled() || ns_core99_native_engine_active() ||
            newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
            newsheep::nkdr::internal::guest_isi_live_route_requested() ||
            ns_xlate_requested;
        if (caller_notify) pml_live_notify_sdr1(s);
        // POST_NOTIFY names the boundary even when the original gate skipped
        // notification. The packet says whether it ran and whether PML exists.
        caller_writer.notified(caller_notify);
		regs().reserve_valid = 0;
		/* #1621 S3: a new HTAB base/size invalidates every PTE-filled entry. */
		if (__builtin_expect(ns_jit_flush_gap_on, false))   /* #2967 census, default off */
			ns_jit_flush_gap_note_mapping_write(NS_FGAP_TRIG_SDR1, 0, sdr1_before, s);
		ns_xlate_flush("mtsdr1");
		/* Everything above follows EVERY SDR1 write: register, PML shadow, TLB/JIT
		 * mirror and decode-cache invalidation, so translation always uses the
		 * HTAB the guest just installed.  Only the KERNEL-DATA identity below is
		 * not re-derived from it (nk_kdp_identity.h): supervisor code such as
		 * Virtual PC 6.1 installs its own HTAB without moving KDP.  The note
		 * classifies this write by the kernel's own SPRG0 pointer; after it,
		 * ns_nk_live_kdp_base(s) returns the identity KDP, so the EDP-frame
		 * stop and the InfoRecord alias re-point below act only when that
		 * identity really moved (relocation, or a not-positively-foreign write
		 * that follows SDR1 exactly as before).  This does not establish that a
		 * foreign context's own exception handling or world switch works. */
		{
			NsNkKdpIdentity &nk_id = ns_nk_kdp_identity_state();
			/* Late reconciliation first: if the SDR1 being replaced was classified
			 * foreign but SPRG0 has since followed it, it was a kernel install. */
			if (ns_nk_identity_reconcile(nk_id, sdr1_before, regs().sprg[0],
			                             (uint32_t)RAMBase, (uint32_t)RAMSize) &&
			    ns_nk_identity_receipt(stderr, nk_id, NS_NK_SDR1_RELOCATED_LATE, pc(),
			                           sdr1_before, sdr1_before, regs().sprg[0],
			                           (uint32_t)RAMSize, ns_nk_live_kdp_base(sdr1_before)))
				fflush(stderr);
			ns_nk_identity_apply_late_relocation();   /* this write or an ISI/DSI seam */
			const NsNkSdr1Class nk_cls = ns_nk_identity_note_sdr1(
				nk_id, s, regs().sprg[0], (uint32_t)RAMBase, (uint32_t)RAMSize);
			if (ns_nk_identity_receipt(stderr, nk_id, nk_cls, pc(), sdr1_before, s,
			                           regs().sprg[0], (uint32_t)RAMSize,
			                           ns_nk_live_kdp_base(s)))
				fflush(stderr);
		}
		// A redirect survives a same-frame SDR1 update. A moved EDP must
		// never keep supplying bytes from the previously published frame.
		if (s != sdr1_before && ns_wp3_edp_one_page() && ns_edp_redirect_live_edp != 0 &&
		    ns_nk_live_kdp_base(s) + 0x1000u != ns_edp_redirect_live_edp)
			ns_xlate_fail_stop("wp3-edp-live-frame-changed");
		if (s != sdr1_before && ns_kdp_inforec_alias_live_kdp != 0) {
			const uint32_t new_kdp = ns_nk_live_kdp_base(s);
			ns_kdp_inforec_alias_live_kdp =
				(new_kdp != 0 && new_kdp != (uint32_t)KernelDataAddr &&
				 new_kdp >= RAMBase + 0x1000u &&
				 (uint64_t)new_kdp + 0x1000u <= (uint64_t)RAMBase + (uint64_t)RAMSize)
				? new_kdp : 0u;
		}
		/* #3116/#3220 WP3 (NS_WP3=trap-latch / rfi-latch): the sealed arms are keyed
		 * to the SDR1 they sealed under, so any mtsdr1 invalidates them (kept for a
		 * foreign SDR1 too; they cannot re-seal until the kernel context returns). */
		if (__builtin_expect(ns_wp3_trap_latch(), false))
			ns_wp3_trap_latch_invalidate(ns_wp3_trap_latch_state());
		if (__builtin_expect(ns_wp3_rfi_latch(), false))
			ns_wp3_rfi_latch_invalidate(ns_wp3_rfi_latch_state());
		/* #1151 Rung 1 (NS_M18_NK_NAMESPACE_EARLY_AUTHORITY, default-OFF): the guest's
		 * own first nonzero mtsdr1 IS the NK cold-init namespace install (scoping doc
		 * §4.2). No-op unless the gate is armed; see paged_mmu_live.h for the full
		 * contract and the request-shape trap this is deliberately NOT coupled to. */
		ns_m18_nk_namespace_installed_note(pc(), s);
		/* NS_M18_EDP_PAGEMAP (default-OFF): faithful Option-B for the EmulatorData forge/live
		 * split. THE PRE-LAUNCH SEAM — this mtsdr1 write runs BEFORE the guest producer
		 * InitEmulator (0x50310960) reads ConfigInfo.LA_EmulatorData and builds blue's CB at
		 * the arena EDP 0x68fff000 (producer-register evidence, same seam the retired
		 * ns_m18_configinfo_repin_edp used). Establishing the host page alias HERE means
		 * InitEmulator's writes to 0x68fff000 land on the shared live backing, so the emulator
		 * and the NK's PA_EmulatorIplValue post share ONE page — exactly the real Trampoline's
		 * PageMap PTE. Distinct from the rejected VALUE-repin below: the alias keeps r3=0x68fff000
		 * (arena LA) everywhere; only the backing coincides with live_kdp+0x1000, so the emulator
		 * entry's `addi r1,r3,0x1000` is unaffected. Self-gated + one-shot inside the helper. */
		ns_m18_edp_pagemap_alias(s);
		/* NS_M18 dr68k=0 fix — Part-1 (ConfigInfo LA_EmulatorData forge->live redirect)
		 * DISABLED 2026-06-18 (rev-4 reframe): S-1 disasm proved the launch context is a
		 * COHERENT forge-arena set (FaultSrcPC=0x6806e8b0 is a REAL emulator entry; the
		 * emulator at 0x6806e8b0 does `addi r1,r3,0x1000` expecting r3=ARENA EDP 0x68fff000,
		 * NOT live RAM 0x1fdff000). So redirecting LA_EmulatorData to live was a mis-correction.
		 * The fix is the whole-CB PRESERVE in ns_nk_republish_ecb_live (glue), not this redirect.
		 * Helper kept for the record; call neutralized. */
		(void)ns_m18_configinfo_repin_edp;   // P1 redirect retired (see glue rev-4 + S-1 reframe)
		/* DECIDER (default-OFF, NOT a shipped fix) — the un-confounded dr68k test (PM
		 * 2026-06-17). Establish the live System-context ECB at the SDR1 seam (BEFORE the
		 * live NK's context-selection), vs the slot-0 seam (post-selection, where the
		 * existing republish runs too late). The forge ECB's saved state is shared-ROM-valid
		 * (0x5046f900 etc. mapped+executable in live), so the only remaining variable is the
		 * SEAM/timing. If the live NK then SELECTS + ENTERS the context (dr68k->1 / PC-reach
		 * Start68k 0x00f244d4) -> targeted live-establishment works (bounded). If not -> no
		 * live selection path -> the root is the interrupt/re-entry trigger (A2). Stop-rule
		 * #6: this reproduces the producer's OWN ECB at the live base the NK reads, never
		 * forges contents. */
		if (PagedMmuEnabled() && MachineEnvFlag("NS_M18_EARLY_ECB"))
			ns_nk_republish_ecb_live(s);
		break;
    }
	case powerpc_registers::SPR_SRR0: {
		regs().srr0 = s;
		if (__builtin_expect(ns_m18_2337_history_on != 0, false))
			ns_m18_2337_history_note(ns2337::Srr0Store, regs_ptr(), execute_depth,
				pc(), opcode, s);
		break;
	}
	case powerpc_registers::SPR_SRR1: {
		regs().srr1 = s;
		if (__builtin_expect(ns_m18_2337_history_on != 0, false))
			ns_m18_2337_history_note(ns2337::Srr1Store, regs_ptr(), execute_depth,
				pc(), opcode, s);
		break;
	}
	case powerpc_registers::SPR_DSISR:
		regs().dsisr = s;
		break;
	case powerpc_registers::SPR_DAR:
		regs().dar = s;
		break;
	case powerpc_registers::SPR_SPRG0:
	case powerpc_registers::SPR_SPRG0 + 1:
	case powerpc_registers::SPR_SPRG0 + 2:
	case powerpc_registers::SPR_SPRG3:	/* real scratch regs — see execute_mfspr note */
		regs().sprg[spr - powerpc_registers::SPR_SPRG0] = s;
		break;
#endif
#ifndef SHEEPSHAVER
	default: execute_illegal(opcode);
#else
	case powerpc_registers::SPR_IBAT0U ... powerpc_registers::SPR_DBAT3L: {
		const uint32 bat_slot = spr - powerpc_registers::SPR_IBAT0U;
		const uint32 bat_before = regs().bat[bat_slot];
		const bool bat_changed = bat_before != s;
		const uint32 pair_u_slot = bat_slot & ~1u;
		const uint32 old_batu = regs().bat[pair_u_slot];
		regs().bat[spr - powerpc_registers::SPR_IBAT0U] = s;
		if (bat_slot >= 8u)
			regs().reserve_valid = 0;
		const uint32 new_batu = regs().bat[pair_u_slot];
		if (nk_mmu_trace_enabled()) {
			int bat_kind; uint32 bat_idx;
			if (nk_mmu_classify_bat_spr(spr, &bat_kind, &bat_idx))
				nk_mmu_trace_record(bat_kind, pc(), opcode, bat_idx, s);
		}
		/* #1621 S3: a valid BAT outranks every PTE in its block (BATs have no tlbie of
		 * their own).  Skip flushing on identical rewrites AND when the BAT pair is
		 * invalid (Vs=Vp=0) both before and after (e.g. writing BATnL while BATnU=0);
		 * otherwise flush only the affected side (DBAT vs IBAT) and old/new EA range. */
		if (bat_changed) {
			if (((old_batu | new_batu) & 3u) == 0) {
				if (ns_xlate_armed)
					++s_xl_bat_noop_invalid;
			} else {
				const bool is_dbat = bat_slot >= 8u;
				if (!is_dbat &&
				    (ns_xlate_bat_overlaps_arena(old_batu) || ns_xlate_bat_overlaps_arena(new_batu)) &&
				    __builtin_expect(ns_jit_flush_gap_on, false))   /* #2967 census, default off */
					ns_jit_flush_gap_note_mapping_write(NS_FGAP_TRIG_BAT,
						bat_slot, bat_before, s);
				ns_xlate_flush_bat(is_dbat, old_batu, new_batu);
			}
		}
		if (PagedMmuEnabled() || ns_core99_native_engine_active() ||
		    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
		    newsheep::nkdr::internal::guest_isi_live_route_requested() ||
		    ns_xlate_requested) {
			pml_live_notify_bat(spr, s);
		}
		// Native classification needs a current architectural shadow, not a
		// new host alias. Preserve the old BAT-arena activation separately:
		// broadening it would remap executing code during a DBAT update.
		if (PagedMmuEnabled() ||
		    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
		    newsheep::nkdr::internal::guest_isi_live_route_requested()) {
			/* #142 BAT shadow-arena coherence hook (gated NS_M18_BAT_ARENA, default-OFF
			 * -> early-return no-op). This is the site that maintains the invariant:
			 * "after every DBAT mtspr, NATMEM+EA reads what the live BAT program resolves."
			 * On a non-identity DBAT it re-aliases the host pages under NATMEM+EA so they
			 * ARE the BAT's physical (BRPN) bytes -> the JIT's UNCHANGED bare [NATMEM+EA]
			 * load lands correctly with ZERO codegen change (the whole thesis). Runs
			 * synchronously, same-thread, BEFORE the next guest access, so a JIT load can
			 * never see a stale window. Teardown (restore-identity on a BAT *invalidate*)
			 * would also hook HERE -- deferred because the measured boot programs the DBATs
			 * once and never reprograms them. Full rationale: ns_m18_bat_arena_notify_bat
			 * (main_unix.cpp) + design issue #142. (decl at file scope below the includes.) */
			ns_m18_bat_arena_notify_bat(spr, s);
		}
		/* Retain the post-write architectural BAT value even when it differs
		 * from the expected clear.  The receipt must expose divergence, not hide it. */
		ns_chrp_transition_bat_observe(regs_ptr(), spr, s);
		break;
	}
	case 560 ... 575:	/* High BATs (SPR 0x230..0x23f): IBAT4-7U/L, DBAT4-7U/L.
						 * Dead-code insurance (plan AD-2): feature-gated off on every
						 * presentable PVR, so never read in production — but capture the
						 * write rather than drop it via default. Mirrors the bat[16] arm. */
		regs().high_bat[spr - 560] = s;
		break;
	case 22:	/* DEC — M2: honored on the virtual clock (was: dropped) */
		if (ns_vclk_active() && VirtClockReady(&g_virt_clock)) {
			VirtClockNoteDECWritePC(&g_virt_clock, pc());  // W2-4 cadence capture
			VirtClockWriteDEC(&g_virt_clock, s);
			/* A write-driven 0->1 DEC MSB transition latches synchronously in
			 * VirtClockWriteDEC. Arm the ordinary block-boundary interrupt poll;
			 * timer-driven transitions get the same kick from vclk_dec_arm. */
			if (VirtClockDECPending(&g_virt_clock))
				trigger_interrupt();
			break;
		}
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		break;
	case 284:	/* TBL write */
		if (ns_vclk_active() && VirtClockReady(&g_virt_clock)) {
			VirtClockWriteTBL(&g_virt_clock, s);
			break;
		}
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		break;
	case 285:	/* TBU write */
		if (ns_vclk_active() && VirtClockReady(&g_virt_clock)) {
			VirtClockWriteTBU(&g_virt_clock, s);
			break;
		}
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		break;
	case powerpc_registers::SPR_THRM1:
	case powerpc_registers::SPR_THRM2:
	case powerpc_registers::SPR_THRM3:
		// #323: Read ONLY resolved MachineConfig (never getenv per instruction).
		// Switch OFF retains exact legacy drop-write + ns_ct_spr behaviour.
		if (CurrentMachineConfig().experimental_tau) {
			if (spr == powerpc_registers::SPR_THRM3)
				tau_write_thrm3(s);
			else
				tau_write_thrm((int)(spr - powerpc_registers::SPR_THRM1), s);
			break;
		}
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		ns_ct_spr(1, spr, pc());
		break;
	case powerpc_registers::SPR_HID0:	/* stored state only, see ns_hid0_model_armed */
		if (ns_hid0_model_armed()) {
			regs().hid0 = s;
			break;
		}
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		ns_ct_spr(1, spr, pc());   /* rollback arm is an unmodelled SPR again: count it */
		break;
	default:  /* SheepShaver drops all other SPR writes — stub */
		if (ns_stub_on()) ns_stub_mtspr[ns_stub_phase][spr & 1023]++;
		ns_ct_spr(1, spr, pc());   /* #2927: unmodelled SPR write dropped */
		break;
#endif
	}

	increment_pc(4);
}

// Compute with 96 bit intermediate result: (a * b) / c
static uint64 muldiv64(uint64 a, uint32 b, uint32 c)
{
	union {
		uint64 ll;
		struct {
#ifdef WORDS_BIGENDIAN
			uint32 high, low;
#else
			uint32 low, high;
#endif
		} l;
	} u, res;

	u.ll = a;
	uint64 rl = (uint64)u.l.low * (uint64)b;
	uint64 rh = (uint64)u.l.high * (uint64)b;
	rh += (rl >> 32);
	res.l.high = rh / c;
	res.l.low = (((rh % c) << 32) + (rl & 0xffffffff)) / c;
	return res.ll;
}

static inline uint64 get_tb_ticks(void)
{
	uint64 ticks;
#ifdef SHEEPSHAVER
	const uint32 TBFreq = TimebaseSpeed;
	ticks = muldiv64(GetTicks_usec(), TBFreq, 1000000);
#else
	const uint32 TBFreq = 25 * 1000 * 1000; // 25 MHz
	ticks = muldiv64((uint64)clock(), TBFreq, CLOCKS_PER_SEC);
#endif
	return ticks;
}

/* #2847 PK-1: the guest-visible 64-bit timebase (the same value mftb reads),
 * for the newclassic PseudoKernel's MP timers. */
extern "C" uint64_t pk_guest_tb(void)
{
	return (ns_vclk_active() && VirtClockReady(&g_virt_clock)) ? VirtClockTB(&g_virt_clock)
	                                                           : get_tb_ticks();
}

template< class TBR >
void powerpc_cpu::execute_mftbr(uint32 opcode)
{
	uint32 tbr = TBR::get(this, opcode);
	uint32 d = 0;
	switch (tbr) {
	case 268:
		d = (uint32)((ns_vclk_active() && VirtClockReady(&g_virt_clock))
		             ? VirtClockTB(&g_virt_clock) : get_tb_ticks());
		break;
	case 269:
		d = (uint32)(((ns_vclk_active() && VirtClockReady(&g_virt_clock))
		             ? VirtClockTB(&g_virt_clock) : get_tb_ticks()) >> 32);
		break;
	default: execute_illegal(opcode);
	}
#ifdef SHEEPSHAVER
	/* #1938 Stage A (NS_DETLOG, default off): the value the guest reads from the timebase is
	 * host time x NS_TIME_SCALE, so it is the most likely first input to differ between two
	 * otherwise identical runs.  Every mftb reaches this handler in every lane: the AArch64
	 * JIT refuses to compile it (ppc-jit.cpp case 371 returns false) and runs the word through
	 * ppc_jit_interp_one.  Recorded after the value is chosen, before the register write. */
	if (__builtin_expect(ns_detlog_armed(), 0)) {
		uint64_t ord[NS_DETLOG_NORD];
		ns_detlog_read_cpu_ordinals(ord);
		ns_detlog_cpu(NS_DETLOG_K_MFTB, (uint32)pc(), d, tbr, ns_detlog_reghash(regs().gpr), ord);
	}
#endif
	operand_RD::set(this, opcode, d);
	increment_pc(4);
}

/**
 *		Instruction cache management
 **/

void powerpc_cpu::execute_invalidate_cache_range()
{
	execute_invalidate_cache_range(0, 0);
}

void powerpc_cpu::execute_invalidate_cache_range(uint32 source_pc, uint32 source_kind)
{
	if (cache_range.start != cache_range.end) {
		invalidate_cache_range(cache_range.start, cache_range.end,
		                       source_pc, source_kind);
		cache_range.start = cache_range.end = 0;
	}
}

template< class RA, class RB >
void powerpc_cpu::execute_icbi(uint32 opcode)
{
	const uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	const uint32 block_start = ea - (ea % 32);

	if (block_start == cache_range.end) {
		// Extend region to invalidate
		cache_range.end += 32;
	}
	else {
		// New region to invalidate
		execute_invalidate_cache_range(regs().pc, 2 /* discontiguous icbi */);
		cache_range.start = block_start;
		cache_range.end = cache_range.start + 32;
	}

	increment_pc(4);
}

void powerpc_cpu::execute_isync(uint32 opcode)
{
	execute_invalidate_cache_range(regs().pc, 1 /* isync commit */);
	increment_pc(4);
}

/* #284: EXT-scoped, generation-tagged rfi trace. Set by the EXT injector (glue);
 * read here, at the ACTUAL rfi instruction.
 *
 * WHY THIS EXISTS: my previous "CR at rfi-return" discriminator was WRONG. It
 * sampled at the next spcflag poll inside deliver_ext_injection_nk(), NOT at the
 * rfi -- and the logs showed pc_now != saved_srr0, i.e. the NK had already switched
 * contexts and guest code had run. cr2lt=0 there proved only that SOME LATER context
 * had CR2 clear. It did NOT prove the NK never set it, nor that the bit wasn't parked
 * in a ContextBlock, nor that the restore lost it. This samples at the rfi itself so
 * the question is actually answerable. (Reviewer catch — the conclusion it overturned
 * was mine.) */
extern "C" {
	int      ns_ext_gen_active = 0;   /* an EXT injection is in flight */
	uint32_t ns_ext_origin_pc  = 0;   /* the PC we interrupted */
	uint32_t ns_ext_origin_cr  = 0;   /* the CR at the moment we interrupted */
	int      ns_cr2_rfi_trace  = 0;   /* armed by NS_CR2_TRACE in the glue */
	extern volatile uint32_t g_ext_eoi_rfi_sample_budget;
	void     ns_ext_eoi_rfi_stage(uint32_t, uint32_t);
}

/* #314/#974: publish the NanoKernel's guest-produced ExternalInt6 result to
 * the arena-relocated emulator at the producer boundary.
 *
 * NS_M18_IPL_MIRROR already keeps only EDP+0x70 coherent between the live NK
 * EDP and the forge EDP used by the relocated 68k emulator.  Its original
 * DEC-seam poll is sufficient for periodic posts, but an ATA OpenPIC edge can
 * complete ExternalInt6 and return to the emulator before another DEC seam.
 * The result is a timing-dependent IACK with no queued/main re-entry.
 *
 * The sealed ROM plan identifies the relocated NK publication returns. v02.13
 * can return directly from its older ExternalInt6 body or take the scheduler's
 * generic context-restore return; later families use the generic return. At
 * either selected boundary ExternalInt6 has already stored its computed level
 * (including zero on completion) through
 * KDP.EmuIntLevelPtr before this rfi.  Copying that halfword here therefore
 * transports a value authored by the guest at its exact publication boundary;
 * it neither invents an interrupt level nor acknowledges the OpenPIC source.
 * The address check also keeps unrelated rfi paths byte-for-byte unchanged. */
static inline void ns_m18_ipl_mirror_ext_rfi(uint32 cur_pc, uint32 ext_rfi_pc,
                                             uint32 alternate_ext_rfi_pc,
                                             uint32 sdr1)
{
	static int s_enabled = -1;
	if (s_enabled < 0)
		s_enabled = MachineProfileIsNewWorld() && MachineEnvFlag("NS_M18_IPL_MIRROR");
	/* The sealed rfi PCs are the scope.  Do not use ns_ext_gen_active here: that
	 * tag covers only host-routed EXT injection, while later device-model IRQs
	 * enter the same guest ExternalInt6 handler through the normal spcflag path.
	 * Exact v02.13 disassembly proves the direct and scheduler restore exits are
	 * both downstream of the EDP publication; intervening code does not rewrite
	 * that guest-authored cell. */
	if (!s_enabled ||
	    ((!ext_rfi_pc || cur_pc != ext_rfi_pc) &&
	     (!alternate_ext_rfi_pc || cur_pc != alternate_ext_rfi_pc)))
		return;

	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!live_kdp || live_kdp == (uint32)KernelDataAddr)
		return;
	const uint32 live_cell  = live_kdp + 0x1000u + 0x70u;
	const uint32 forge_cell = (uint32)KernelDataAddr + 0x1000u + 0x70u;
	const uint16 live  = (uint16)vm_read_memory_2(live_cell);
	const uint16 forge = (uint16)vm_read_memory_2(forge_cell);
	/* #2927: was this copy load-bearing (forge stale) or a no-op (views agree)? */
	if (ns_ct_on())
		ns_wp3_phase::compare(NS_CT_FORGE_COPY_IPL_RFI, cur_pc, live_cell, forge_cell, live, forge);
	static const bool s_alternate_trace = MachineEnvFlag("NS_M18_EXT_EOI_RING");
	if (s_alternate_trace && alternate_ext_rfi_pc && cur_pc == alternate_ext_rfi_pc) {
		static unsigned s_alternate_visits = 0;
		static unsigned s_alternate_copies = 0;
		const bool first_visits = s_alternate_visits++ < 2;
		const bool first_copies = live != forge && s_alternate_copies++ < 16;
		if (first_visits || first_copies) {
			fprintf(stderr,
			        "[IPL-MIRROR-ALT] pc=%08x live=%04x forge=%04x copy=%u\n",
			        cur_pc, live, forge, live != forge);
			fflush(stderr);
		}
	}
	/* #1620 T4: count the visit and whether the copy is a self-copy under the redirect.
	 * No-op unless NS_M18_EDP_REDIRECT is armed. */
	ns_edp_redirect_note_ipl_mirror(1, live == forge ? -1 : NS_EDP_IPL_MIRROR_EXT_RFI,
	                                live_cell, forge_cell);
	if (live == forge)
		return;

	vm_write_memory_2(forge_cell, live);
	static unsigned s_logged = 0;
	if (s_logged++ < 16) {
		fprintf(stderr, "[IPL-MIRROR-RFI] pc=%08x NK EXT publish %04x: live(%08x) -> forge(%08x)\n",
		        cur_pc, live, live_cell, forge_cell);
		fflush(stderr);
	}
}

#ifdef SHEEPSHAVER
namespace wp4_arena_poll {
/* The environment is read once.  The scope (wp4_ext_trial.h scope_refusal: exact v02.28 ROM,
 * guest VM off, no VM shadow) is re-checked on every call until the trial arms, then on every
 * call for the VM shadow, which a publish can raise later (a publish flushes every block, so no
 * poll compiled before it survives).  While the ROM identity is not bound yet the trial is
 * off and nothing is latched or printed.  A value or scope that cannot apply must not read as
 * "unset", so it is refused with a receipt naming the reason, and the trial stays off. */
Mode mode()
{
	static int requested = -1;
	static int scope = -1;   /* -1 pending, 0 refused, 1 armed */
	static const char *trial;
	if (__builtin_expect(requested < 0, false)) {
		requested = off;
		const char *e = getenv("NS_WP4_ARENA_POLL");
		trial = getenv("NS_WP4_EXT_TRIAL");
		const bool sustained = trial && strcmp(trial, "sustained") == 0;
		const bool sustained_control = trial && strcmp(trial, "sustained-control") == 0;
		if (e && *e) {
			if (strcmp(e, "1") == 0 && sustained)
				requested = poll;
			else if (strcmp(e, "count") == 0 && (sustained || sustained_control))
				requested = count;
			else
				fprintf(stderr, "[WP4-ARENA-POLL] REFUSED reason=env NS_WP4_ARENA_POLL=%s NS_WP4_EXT_TRIAL=%s "
				        "(=1 needs sustained; =count needs sustained or sustained-control); off\n",
				        e, trial ? trial : "(unset)");
		}
	}
	if (requested == off || scope == 0)
		return off;
	/* #3451: guest VM on is the policy ns_architecture_finalize() published (explicit
	 * NS_M18_GUEST_VM_OFF=0 or the scoped default), not the env var. Before publication the
	 * scope is pending like an unbound ROM identity: caching the env here, as this did
	 * before #3451, would arm the VM-off trial under a default VM-on guest. */
	if (!ns_guest_vm_resolved())
		return off;
	const char *why = scope_refusal(TrampolineLoaderRomIdentityBound(),
	                                TrampolineLoaderActiveRomIsExactV0228(), ns_guest_vm_on(),
	                                ns_m18_vm_shadow_active_flag != 0);
	if (why == scope_pending)
		return off;
	if (why) {
		scope = 0;
		fprintf(stderr, "[WP4-ARENA-POLL] REFUSED reason=%s mode=%s; off (the 13 PCs are v02.28 "
		        "guest-VM-off arena addresses)\n", why, requested == poll ? "poll" : "count");
		return off;
	}
	if (scope < 0) {
		scope = 1;
		char list[site_count * 9 + 1];
		size_t used = 0;
		for (unsigned i = 0; i < site_count; ++i)
			used += snprintf(list + used, sizeof list - used, "%s%08x", i ? "," : "", sites[i]);
		fprintf(stderr, "[WP4-ARENA-POLL] armed mode=%s trial=%s rom=v02.28 vm=off sites=%u list=%s\n",
		        requested == poll ? "poll" : "count", trial, site_count, list);
	}
	return static_cast<Mode>(requested);
}
}
namespace wp4_ext_trial {
bool active;
static const powerpc_registers *owner;
static uint32 expected_handler;
static uint32 initial_pc;
static uint32 initial_msr;
static uint32 initial_gpr[32];
static uint32 initial_lr;
static uint32 initial_ctr;
static uint32 initial_xer;
/* #3249: XER[16-23] (the lscbx compare byte) now persists as on a 7400, and the
 * NanoKernel's EXT return legitimately sets XER 0x100 itself (#3117 XER follow-up).
 * The trial scores the architectural flags and byte count the interrupted code relies
 * on (SO/OV/CA, bits 0-6), not that NK-owned byte, so a genuine same-context return is
 * not reported as state-mismatch. The full value is still printed in the diff row. */
static const uint32 NS_WP4_XER_SCORED = 0xe000007fu;
static uint32 initial_cr;
static bool handler_seen;
static unsigned vector_steps;
static unsigned dispatch_samples;
static unsigned deliveries;
static bool stopped;
static bool physical_entry;
static bool sustained_sample;
constexpr unsigned delivery_limit = 4;
static Phase current_phase = Phase::boot;
static const char *const phase_names[] = {"boot", "desktop", "application", "shutdown", "exit"};
struct PhaseCounts {
	uint64_t accepted, eligible, physical, guard_failed;
	unsigned sampled;
};
static PhaseCounts phase_counts{};
static bool sustained_seen;

/* #3117 arena-poll trial counters (wp4_ext_trial.h, wp4_arena_poll).  Per listed site:
 * EXT deliveries by route (physical vector, eligible but stock because the arm is the
 * control mode, guard failed, route conditions not met) and DEC deliveries.  Per phase and
 * for the whole run.  Off: offer_ext_site/note_dec return at their first test. */
struct ArenaSiteCounts { uint64_t physical, stock, guard_failed, unrouted, dec; };
static ArenaSiteCounts arena_phase[wp4_arena_poll::site_count], arena_run[wp4_arena_poll::site_count];
static int arena_pending_site = -1;
#include "wp4_arena_poll_budget.h"
static Wp4ArenaPollBudget<wp4_arena_poll::site_count> arena_phase_budget{};

void offer_ext_site(uint32 interrupted_pc)
{
	arena_pending_site = wp4_arena_poll::mode() != wp4_arena_poll::off
		? wp4_arena_poll::site_index(interrupted_pc) : -1;
}

void note_dec(uint32 interrupted_pc)
{
	if (wp4_arena_poll::mode() == wp4_arena_poll::off)
		return;
	const int site = wp4_arena_poll::site_index(interrupted_pc);
	if (site >= 0) {
		++arena_phase[site].dec;
		++arena_run[site].dec;
	}
}

static void arena_print(const char *when, const char *phase_name, const ArenaSiteCounts *c)
{
	ArenaSiteCounts t{};
	char rows[wp4_arena_poll::site_count * 64];
	size_t used = 0;
	rows[0] = '\0';
	for (unsigned i = 0; i < wp4_arena_poll::site_count; ++i) {
		t.physical += c[i].physical; t.stock += c[i].stock;
		t.guard_failed += c[i].guard_failed; t.unrouted += c[i].unrouted; t.dec += c[i].dec;
		if (c[i].physical | c[i].stock | c[i].guard_failed | c[i].unrouted | c[i].dec)
			used += snprintf(rows + used, sizeof rows - used, " %08x=%llu/%llu/%llu/%llu/%llu",
			                 wp4_arena_poll::sites[i], (unsigned long long)c[i].physical,
			                 (unsigned long long)c[i].stock, (unsigned long long)c[i].guard_failed,
			                 (unsigned long long)c[i].unrouted, (unsigned long long)c[i].dec);
		if (used >= sizeof rows) used = sizeof rows - 1;
	}
	fprintf(stderr, "[WP4-ARENA-POLL] %s phase=%s mode=%s ext_physical=%llu ext_stock=%llu "
	        "ext_guard_failed=%llu ext_unrouted=%llu dec=%llu sites(phys/stock/guard/unrouted/dec):%s\n",
	        when, phase_name, wp4_arena_poll::mode() == wp4_arena_poll::poll ? "poll" : "count",
	        (unsigned long long)t.physical, (unsigned long long)t.stock,
	        (unsigned long long)t.guard_failed, (unsigned long long)t.unrouted,
	        (unsigned long long)t.dec, used ? rows : " none");
}


/* #3117 criterion 6 (arena CR contract), default off: NS_WP4_EXT_FOLLOW=N (1..64).
 * After a sustained sample returns to the SAME context at an arena PC, keep the
 * sample's observer armed for N more boundary calls and print each one's PC and
 * full CR.  WHY (technical): the 68k emulator consumes the NanoKernel's CR2
 * LT/GT/EQ hint at its next gate (`bgelr cr2`) or GT/EQ loop exit, so joining
 * the returned CR to the next consumer's direction needs the boundaries AFTER
 * the rfi, which the sample above stops before.  WHY (plain): it shows whether
 * the interrupt's "attention" bits reach the code that reads them.
 * LIMITS: it only follows; it adds no poll and changes no delivery point.  The
 * "native" lane reports C-dispatch boundaries only, so a direct-chained block
 * between two boundaries is not printed; interpreter lanes print per
 * instruction.  A second EXT, a nested dispatch, another rfi, or any other
 * exception entry (detected as SRR0/SRR1 changing or MSR[EE] dropping since the
 * follow began: every 7400 exception entry writes SRR0/SRR1 and clears EE, and
 * arena 68k-emulator code writes neither) ends the follow with its own reason,
 * so a printed row is not stitched across contexts.  NOT covered: an entry that
 * happens to rewrite identical SRR0/SRR1 values with EE already clear. */
static int follow_limit = -1;
static int follow_left;
static uint32 follow_resume_cr, follow_srr0, follow_srr1, follow_msr;
void init_follow_from_env()
{
	if (__builtin_expect(follow_limit < 0, false)) {
		const char *e = getenv("NS_WP4_EXT_FOLLOW");
		follow_limit = 0;
		if (e && *e) {
			/* A bad value must not read as "unset": refuse it with a receipt. */
			char *end = nullptr;
			const long n = strtol(e, &end, 10);
			if (*end == '\0' && n >= 1 && n <= 64)
				follow_limit = (int)n;
			else
				fprintf(stderr, "[WP4-EXT] follow REFUSED NS_WP4_EXT_FOLLOW=%s (expected 1..64); "
				        "follow off\n", e);
		}
	}
}
static int follow_limit_get()
{
    init_follow_from_env();
    // Valid configuration keeps its existing lazy arm receipt; startup only
    // validates it so a typo is visible even when no eligible return occurs.
    static bool announced;
    if (follow_limit && !announced) {
        fprintf(stderr,"[WP4-EXT] follow armed=%d\n",follow_limit);
        announced=true;
    }
    return follow_limit;
}

static void follow_end(const char *reason, bool srr0_changed=false,
                       bool srr1_changed=false, bool ee_dropped=false)
{
	fprintf(stderr, "[WP4-EXT] follow-end seq=%u reason=%s left=%d "
            "srr0_changed=%u srr1_changed=%u ee_dropped=%u\n", deliveries, reason, follow_left,
            unsigned(srr0_changed),unsigned(srr1_changed),unsigned(ee_dropped));
	follow_left = 0;
	active = false;
}

void phase(Phase next)
{
	if (sustained_seen)
		fprintf(stderr, "[WP4-EXT] phase-end phase=%s accepted=%llu eligible=%llu physical=%llu "
		        "guard_failed=%llu sampled=%u\n",
		        phase_names[static_cast<unsigned>(current_phase)],
		        (unsigned long long)phase_counts.accepted, (unsigned long long)phase_counts.eligible,
		        (unsigned long long)phase_counts.physical, (unsigned long long)phase_counts.guard_failed,
		        phase_counts.sampled);
	if (wp4_arena_poll::mode() != wp4_arena_poll::off) {
		arena_print("phase-end", phase_names[static_cast<unsigned>(current_phase)], arena_phase);
		if (next == Phase::exit)
			arena_print("run-total", "all", arena_run);
	}
	memset(arena_phase, 0, sizeof arena_phase);
	arena_phase_budget.reset();
	current_phase = next;
	phase_counts = {};
}

void foreground_app(const char *name)
{
	// Give the actual app a separate sample budget even under a flood of
	// eligible interrupts between Finder READY and the first document.
	if (sustained_seen && current_phase == Phase::desktop && strcmp(name, "SimpleText") == 0)
		phase(Phase::application);
}

void reset_lifecycle()
{
	// READY may advance the phase on a boot without an accepted interrupt.
	if (active && sustained_sample) {
		fprintf(stderr, "[WP4-EXT] incomplete seq=%u reason=restart\n", deliveries);
		active = false;
	}
	follow_left = 0;
	current_phase = Phase::boot;
	phase_counts = {};
	sustained_seen = false;
	memset(arena_phase, 0, sizeof arena_phase);
	arena_phase_budget.reset();
}

bool record_sustained(bool eligible, bool physical, bool guard_failed)
{
	sustained_seen = true;
	++phase_counts.accepted;
	phase_counts.physical += physical;
	phase_counts.guard_failed += guard_failed;
	const int site = arena_pending_site;
	arena_pending_site = -1;
	if (site >= 0) {
		uint64_t ArenaSiteCounts::*field = physical ? &ArenaSiteCounts::physical
			: eligible ? &ArenaSiteCounts::stock
			: guard_failed ? &ArenaSiteCounts::guard_failed : &ArenaSiteCounts::unrouted;
		++(arena_phase[site].*field);
		++(arena_run[site].*field);
	}
	if (!eligible)
		return false;
	const uint64_t number = ++phase_counts.eligible;
	// Arena-poll trial (#3256): each listed site gets its own per-phase sample cap
	// (16/site across the 13 sites) so a dominant site (e.g. 0x6806e1a0) cannot starve
	// quieter active sites from being scored; the ordinary cadence below is unchanged.
	if (arena_phase_budget.try_take(site, active))
		return true;
	// Bound receipts independently in each phase and leave the interval
	// between samples available for ordinary native dispatch.
	if (active || phase_counts.sampled == 64 || (number > 8 && number % 16 != 0))
		return false;
	++phase_counts.sampled;
	return true;
}

bool can_start()
{
	return !active && !stopped && deliveries < delivery_limit;
}

void refuse()
{
	stopped = true;
}

#ifdef SHEEPSHAVER
bool path_open=false;
uint32_t path_attempts_left=wp4_path_census::attempt_cap,path_window_left=0;
static wp4_path_census::Sample path_sample;
static bool path_recording=false,path_cap_announced=false;
static wp4_context_return::Sample context_sample;
static uint16_t context_native_seen,context_native_refused;
static uint32_t context_refusal;
static bool context_entry_pending;
static unsigned context_receipts;
constexpr unsigned context_receipt_cap = 128;

static bool context_scope()
{
	/* #3451: read the published policy on every call. This was a `static const` of the env
	 * var, latched at the first call -- possibly before ns_architecture_finalize() resolved
	 * the scoped default -- so a default VM-on boot could pass a VM-off-only scope check.
	 * Unresolved is out of scope (the census stays closed), never "VM off". */
	return ns_guest_vm_resolved() &&
	       !wp4_arena_poll::scope_refusal(TrampolineLoaderRomIdentityBound(),
										  TrampolineLoaderActiveRomIsExactV0228(), ns_guest_vm_on(),
										  ns_m18_vm_shadow_active_flag != 0);
}

static void context_begin(bool physical, bool sustained)
{
    static const bool path_requested=[] {
        const char *e=getenv("NS_WP4_EXT_PATH_CENSUS");
        return e && strcmp(e,"1")==0;
    }();
    path_open=path_recording=false;
	static const bool requested = [] {
		const char *value = getenv("NS_WP4_EXT_CONTEXT");
		return value && strcmp(value, "1") == 0;
	}();
	context_open = requested && physical && sustained &&
				   context_receipts < context_receipt_cap && context_scope();
    if (context_open && path_requested) {
        path_sample={};path_window_left=wp4_path_census::window_cap;
        path_recording=true;path_open=path_attempts_left!=0;
        static bool path_announced;
        if (!path_announced) {
            fprintf(stderr,"[WP4-PATH] armed attempts=%u window=%u context_cap=%u\n",
                wp4_path_census::attempt_cap,wp4_path_census::window_cap,context_receipt_cap);
            path_announced=true;
        }
    }
	if (context_open) {
		static bool announced;
		if (!announced) {
			fprintf(stderr, "[WP4-CONTEXT] armed rom=v02.28 vm=off cap=%u\n", context_receipt_cap);
			announced = true;
		}
		context_sample = {};
        context_native_seen=context_native_refused=0; context_refusal=0;
		context_sample.interrupted_pc = initial_pc;
		context_entry_pending = true;
	}
}

static void context_exception(const powerpc_registers *regs, const ExcTransition &entry)
{
	// The first application is the sampled physical EXT. Any later commit
	// would let another handler's operands masquerade as this return.
	if (!context_entry_pending || regs != owner || entry.pc != 0x500u ||
		entry.srr0 != initial_pc || entry.srr1 != (initial_msr & EXC_SRR1_KEEP_MASK)) {
        context_refusal|=0x10000u;
		context_sample.interrupted = true;
    }
	context_entry_pending = false;
}

void context_nested()
{
	if (__builtin_expect(context_open && active, false)) {
        context_refusal|=0x8000u;
		context_sample.interrupted = true;
    }
}

static bool context_ram_word(uint32 address, uint32 &value)
{
	if (address < RAMBase || uint64(address) + 4u > uint64(RAMBase) + RAMSize ||
		uint64(address) + 4u > 0x100000000ull || (address & 3u) ||
		vm_is_mmio(address) || vm_is_mmio(address + 3u) ||
		!ns_host_span_readable(uintptr_t(VMBaseDiff + vm_wrap_address(address)), 4))
		return false;
	value = vm_phys_read_memory_4(address);
	return true;
}

static void context_operand(const powerpc_registers *regs, unsigned depth, uint32 pc,
							uint32 opcode, uint32 address, uint32 value, const void *served, bool native)
{
	if (!active || context_sample.interrupted || context_entry_pending ||
		!handler_seen || vector_steps != 3)
		return;
	const int step = wp4_context_return::site_at(pc);
	if (step < 0)
		return;

	// Bind the actual host word selected by the scalar accessor. Equal
	// values alone cannot distinguish an alias from the real KDP/TCB bytes.
	const uint32 kdp = ns_nk_live_kdp_base(regs->sdr1);
	uint32 physical_value;
    // Low bits describe native custody (wp4_context_native::Refusal); high
    // bits describe the existing collector joins. Missing steps alone cannot
    // say whether a native site was unreached or reached and refused.
    uint32_t refusal=(regs!=owner ? 0x100u : 0u) | (depth!=1 ? 0x200u : 0u) |
        ((!native && regs->pc!=pc+4u) ? 0x400u : 0u) |
        (((regs->msr&0xc031u) || !context_scope() || !kdp || kdp!=regs->sprg[0]) ? 0x800u : 0u) |
        ((!served || uintptr_t(served)!=uintptr_t(VMBaseDiff+vm_wrap_address(address))) ? 0x1000u : 0u);
    if (!refusal && (!context_ram_word(address,physical_value) || physical_value!=value))
        refusal|=0x2000u;
    if (refusal) {
        context_refusal|=refusal; context_sample.interrupted=true;
        if (native) context_native_refused|=uint16_t(1u<<step);
        return;
    }
    context_sample.observe(step,opcode,address,value,kdp,native);
    if (context_sample.interrupted) {
        context_refusal|=0x4000u;
        if (native) context_native_refused|=uint16_t(1u<<step);
    }
}

// Native PC is emitter metadata, not regs->pc (which names the block).
// The JIT bridge authenticates the actual native word and its fault custody;
// writing an invented next PC here would turn an observation into guest state.
void native_operand(powerpc_registers *regs,uint64_t pc_opcode,uint32_t address,
                    uint32_t value,const void *served,uint32_t refusal)
{
    if (!context_open || !active) return;
    const int step=wp4_context_return::site_at(uint32_t(pc_opcode>>32));
    if (step>=0) context_native_seen|=uint16_t(1u<<step);
    if (refusal) {
        context_refusal|=refusal; context_sample.interrupted=true;
        if (step>=0) context_native_refused|=uint16_t(1u<<step);
        return;
    }
    context_operand(regs,ns_wp4_native_cpu_depth(regs),uint32_t(pc_opcode>>32),
                    uint32_t(pc_opcode),address,value,served,true);
}

// Census operands use the same owner, native access and live KDP authority.
// A refusal here does not poison the original full-switch collector's result.
void native_path_operand(powerpc_registers *regs,uint64_t pc_opcode,uint32_t address,
                         uint32_t value,const void *served,uint32_t refusal)
{
    if (!path_recording || !context_open || !active) return;
    const int n=wp4_path_census::site_at(uint32_t(pc_opcode>>32));
    const uint32_t kdp=ns_nk_live_kdp_base(regs->sdr1);
    uint32_t physical=0;
    refusal|=(regs!=owner ? 0x100u:0u) |
        (ns_wp4_native_cpu_depth(regs)!=1 ? 0x200u:0u) |
        ((context_entry_pending || !handler_seen || vector_steps!=3 || context_sample.interrupted) ? 0x400u:0u) |
        (((regs->msr&0xc031u) || !context_scope() || !kdp || kdp!=regs->sprg[0]) ? 0x800u:0u) |
        ((!served || uintptr_t(served)!=uintptr_t(VMBaseDiff+vm_wrap_address(address))) ? 0x1000u:0u);
    if (!refusal && (!context_ram_word(address,physical) || physical!=value)) refusal|=0x2000u;
    if (refusal) { path_sample.refused|=refusal;path_sample.invalid=true;return; }
    path_sample.observe(n,uint32_t(pc_opcode),address,value,kdp);
}

static void context_close(const powerpc_registers *regs, uint32 rfi_pc,
						  bool observed_entry, bool same_destination)
{
	if (!context_open)
		return;
    path_open=false;
    if (path_recording && !path_attempts_left && !path_cap_announced) {
        fprintf(stderr,"[WP4-PATH] capped attempts=%u result=unmeasured\n",wp4_path_census::attempt_cap);
        path_cap_announced=true;
    }
	context_open = false;
	if (same_destination)
		return;
	++context_receipts;
	const auto &s = context_sample;
	wp4_context_return::Return committed{regs->pc, regs->gpr[1], 0, 0};
	uint32 saved_tcb_context = 0;
	const uint32 kdp = ns_nk_live_kdp_base(regs->sdr1);
	const bool complete = observed_entry && !context_entry_pending &&
		!s.interrupted && s.next == wp4_context_return::end &&
		rfi_pc == 0x00f24524u && context_scope() && kdp == s.live_kdp && kdp == regs->sprg[0] &&
		context_ram_word(kdp - 8u, committed.tcb) &&
		context_ram_word(kdp - 0x14u, committed.context) &&
		context_ram_word(s.selected_tcb + 0x88u, saved_tcb_context);

	const char *result = !complete ? "unmeasured" :
		s.agrees(committed) && saved_tcb_context == s.final_context ? "matched" : "mismatch";
	fprintf(stderr, "[WP4-CONTEXT] return seq=%u result=%s step=%d invalid=%u "
			"rfi_pc=%08x kdp=%08x outgoing_tcb=%08x outgoing_cb=%08x "
			"selected_tcb=%08x initial_cb=%08x final_cb=%08x loaded_pc=%08x loaded_sp=%08x "
			"active_tcb=%08x active_cb=%08x tcb_cb=%08x resume_pc=%08x resume_sp=%08x "
            "native_steps=%03x interp_steps=%03x native_seen=%03x native_refused=%03x refusal=%05x\n",
			deliveries, result, s.next, unsigned(s.interrupted), rfi_pc, kdp,
			s.outgoing_tcb, s.outgoing_context, s.selected_tcb, s.initial_context,
			s.final_context, s.loaded_pc, s.loaded_sp, committed.tcb, committed.context,
			saved_tcb_context, committed.pc, committed.sp,s.native_steps,s.interp_steps,context_native_seen,context_native_refused,
            context_refusal | (rfi_pc!=0x00f24524u ? 0x20000u : 0u));
    if (path_recording) {
        const bool full=!strcmp(result,"matched");
        // Even an incomplete retired full-switch prefix makes a later fast
        // arrival mixed evidence. Do not turn that into an exclusive form.
        const bool mixed=(path_sample.seen&1u) && (s.native_steps || s.interp_steps);
        const bool path_scope=observed_entry && !context_entry_pending &&
            !context_sample.interrupted && !mixed && regs==owner && ns_wp4_native_cpu_depth(regs)==1 &&
            rfi_pc==0x00f24524u && context_scope() && kdp==regs->sprg[0] &&
            (!path_sample.seen || path_sample.kdp==kdp); // committed MSR is the return target, not the load-time scope
        const bool saturated=!path_attempts_left || !path_window_left;
        fprintf(stderr,"[WP4-PATH] return seq=%u form=%s supplier=%s seen=%x refused=%x "
            "scope=%u saturated=%u attempts=%u window=%u pc_ea=%08x loaded_pc=%08x "
            "sp_ea=%08x loaded_sp=%08x rfi_pc=%08x resume_pc=%08x resume_sp=%08x\n",
            deliveries,mixed?"ambiguous":path_sample.form(full),path_sample.supplier(path_scope,full,committed.pc,committed.sp,saturated),
            path_sample.seen,path_sample.refused,unsigned(path_scope),unsigned(saturated),
            wp4_path_census::attempt_cap-path_attempts_left,wp4_path_census::window_cap-path_window_left,
            path_sample.pc_ea,path_sample.pc,path_sample.sp_ea,path_sample.sp,rfi_pc,committed.pc,committed.sp);
    }
	if (context_receipts == context_receipt_cap)
		fprintf(stderr, "[WP4-CONTEXT] capped returns=%u\n", context_receipts);
}
#endif

void begin(const powerpc_registers *regs, uint32 handler, bool physical, bool sustained)
{
	owner = regs;
	expected_handler = handler;
	initial_pc = regs->pc;
	initial_msr = regs->msr;
#ifdef SHEEPSHAVER
	context_begin(physical, sustained);
#endif
	memcpy(initial_gpr, regs->gpr, sizeof initial_gpr);
	initial_lr = regs->lr;
	initial_ctr = regs->ctr;
	initial_xer = regs->xer.get();
	initial_cr = regs->cr.get();
	handler_seen = false;
	vector_steps = 0;
	dispatch_samples = 0;
	physical_entry = physical;
	sustained_sample = sustained;
	++deliveries;
	active = true;
	ns_dispatch_observe_arm(NS_DOBS_WP4_EXT);
	fprintf(stderr, "[WP4-EXT] begin seq=%u mode=%s pc=%08x msr=%08x handler=%08x "
	        "r1=%08x r11=%08x lr=%08x ctr=%08x xer=%08x cr=%08x phase=%s\n",
	        deliveries, physical ? "physical" : "control", initial_pc, initial_msr, expected_handler,
	        initial_gpr[1], initial_gpr[11], initial_lr, initial_ctr, initial_xer, initial_cr,
	        phase_names[static_cast<unsigned>(current_phase)]);
}

void supersede(const powerpc_registers *regs)
{
	if (regs != owner)
		return;
	if (follow_left > 0) {
		follow_end("second-ext");
		return;
	}
	fprintf(stderr, "[WP4-EXT] incomplete seq=%u reason=second-ext pc=%08x\n", deliveries, regs->pc);
	active = false;
	stopped |= !sustained_sample;
}

void instruction(const powerpc_registers *regs, uint32 pc, int depth, const char *lane, uint32 opcode)
{
	if (regs != owner)
		return;
	if (follow_left > 0) {
		if (depth != 1) {
			follow_end("nested-dispatch");
			return;
		}
        // Keep every observed entry signal: a combined OR or first-match
        // label hides simultaneous changes and cannot explain why we stopped.
        // These signals still do not identify an exception's vector/cause.
        const bool srr0_changed=regs->srr0 != follow_srr0;
        const bool srr1_changed=regs->srr1 != follow_srr1;
        const bool ee_dropped=(follow_msr & 0x8000u) && !(regs->msr & 0x8000u);
        if (srr0_changed || srr1_changed || ee_dropped) {
            follow_end("exception-entry",srr0_changed,srr1_changed,ee_dropped);
			return;
		}
		const uint32 cr_now = regs->cr.get();
		fprintf(stderr, "[WP4-EXT] follow seq=%u n=%d pc=%08x lane=%s opcode=%08x cr=%08x "
		        "hint_kept=%08x lr=%08x ctr=%08x\n",
		        deliveries, follow_limit - follow_left + 1, pc, lane, opcode, cr_now,
		        cr_now & follow_resume_cr & 0x00e00000u, regs->lr, regs->ctr);
		if (--follow_left == 0)
			follow_end("limit");
		return;
	}
	if (depth != 1) {
		fprintf(stderr, "[WP4-EXT] incomplete seq=%u reason=nested-dispatch depth=%d\n",
		        deliveries, depth);
		active = false;
		stopped |= !sustained_sample;
		return;
	}
	if (pc == 0x500u || pc == 0x508u || pc == 0x520u) {
		constexpr uint32 pcs[] = {0x500u, 0x508u, 0x520u};
		constexpr uint32 opcodes[] = {0x48000008u, 0x7c3143a6u, 0x4e800021u};
		// A repeated, translated or out-of-order fetch cannot certify real entry.
		if (!physical_entry || vector_steps >= 3 || pc != pcs[vector_steps] ||
		    opcode != opcodes[vector_steps] || strcmp(lane, "phys-interp") != 0) {
			fprintf(stderr, "[WP4-EXT] incomplete seq=%u reason=vector-fetch "
			        "pc=%08x opcode=%08x lane=%s\n", deliveries, pc, opcode, lane);
			active = false;
			stopped |= !sustained_sample;
			return;
		}
		++vector_steps;
		fprintf(stderr, "[WP4-EXT] vector pc=%08x opcode=%08x msr=%08x lane=%s "
		        "r1=%08x lr=%08x sprg1=%08x sprg2=%08x\n",
		        pc, opcode, regs->msr, lane, regs->gpr[1], regs->lr,
		        regs->sprg[1], regs->sprg[2]);
	}
	if (!sustained_sample && dispatch_samples < 16 && (opcode == 0 || pc >= 0x540u)) {
		++dispatch_samples;
		fprintf(stderr, "[WP4-EXT] dispatch pc=%08x lane=%s opcode=%08x msr=%08x\n",
		        pc, lane, opcode, regs->msr);
	}
	if (!handler_seen && pc == expected_handler) {
		handler_seen = true;
		fprintf(stderr, "[WP4-EXT] handler pc=%08x lane=%s opcode=%08x "
		        "r11=%08x lr=%08x sprg1=%08x sprg2=%08x\n",
		        pc, lane, opcode, regs->gpr[11], regs->lr, regs->sprg[1], regs->sprg[2]);
	}
}

void rfi(const powerpc_registers *regs, uint32 pc, uint32 srr0, uint32 srr1, uint32 old_msr, int depth)
{
	if (regs != owner)
		return;
	if (follow_left > 0) {
		follow_end("rfi");
		return;
	}
	uint32 gpr_diff = 0;
	for (unsigned index = 0; index < 32; ++index) {
		if (regs->gpr[index] != initial_gpr[index])
			gpr_diff |= 1u << index;
	}
	fprintf(stderr, "[WP4-EXT] rfi seq=%u pc=%08x srr0=%08x srr1=%08x old_msr=%08x "
	        "resume_pc=%08x resume_msr=%08x initial_pc=%08x initial_msr=%08x "
	        "handler_seen=%u vector_steps=%u gpr_diff=%08x lr_xor=%08x "
	        "ctr_xor=%08x xer_xor=%08x cr_xor=%08x r11=%08x\n",
	        deliveries, pc, srr0, srr1, old_msr, regs->pc, regs->msr, initial_pc, initial_msr,
	        handler_seen ? 1u : 0u, vector_steps, gpr_diff, regs->lr ^ initial_lr,
	        regs->ctr ^ initial_ctr, regs->xer.get() ^ initial_xer, regs->cr.get() ^ initial_cr,
	        regs->gpr[11]);
	// A new resume PC alone cannot identify a scheduler transition. Keep
	// that sample distinct from both a completed same-context return and
	// a failed entry join. The original four-shot mode still stops here.
	const bool observed_entry = depth == 1 && handler_seen && vector_steps == (physical_entry ? 3u : 0u);
	const bool same_destination = regs->pc == initial_pc && regs->msr == initial_msr;
#ifdef SHEEPSHAVER
	context_close(regs, pc, observed_entry, same_destination);
#endif
	const bool preserved = gpr_diff == 0 && regs->lr == initial_lr &&
	                       regs->ctr == initial_ctr &&
	                       ((regs->xer.get() ^ initial_xer) & NS_WP4_XER_SCORED) == 0;
	if (sustained_sample) {
		const char *result = !observed_entry ? "incomplete" :
		                     !same_destination ? "different-destination" :
		                     preserved ? "same-context" : "state-mismatch";
		fprintf(stderr, "[WP4-EXT] disposition seq=%u result=%s\n", deliveries, result);
		const bool arena_resume = regs->pc >= 0x68000000u && regs->pc < 0x68100000u;
		if (observed_entry && same_destination && preserved && arena_resume &&
		    follow_limit_get() > 0) {
			follow_left = follow_limit;
			follow_resume_cr = regs->cr.get();
			follow_srr0 = regs->srr0;
			follow_srr1 = regs->srr1;
			follow_msr = regs->msr;
			fprintf(stderr, "[WP4-EXT] follow-begin seq=%u pc=%08x cr=%08x\n",
			        deliveries, regs->pc, follow_resume_cr);
			return;   /* stays active: the boundary hooks print the follow rows */
		}
	} else if (!observed_entry || !same_destination || !preserved) {
		stopped = true;
		fprintf(stderr, "[WP4-EXT] incomplete seq=%u reason=return-scope\n", deliveries);
	}
	active = false;
}
}
#ifdef SHEEPSHAVER
extern "C" void ns_wp4_path_native_retired(powerpc_registers *regs,uint64_t pc_opcode,
    uint32_t address,uint32_t value,const void *served,uint32_t refusal)
{
    wp4_ext_trial::native_path_operand(regs,pc_opcode,address,value,served,refusal);
}
extern "C" void ns_wp4_context_native_retired(powerpc_registers *regs,uint64_t pc_opcode,
    uint32_t address,uint32_t value,const void *served,uint32_t refusal)
{
    wp4_ext_trial::native_operand(regs,pc_opcode,address,value,served,refusal);
}
#endif
static const char *ns_wp3_rfi_latch_interlock_reason(bool diag_rfi_probe,
                                                     bool rfi_compare_active)
{
	if (!MachineProfileIsNewWorld())
		return "not-newworld";
	if (!NkSupervisorEnabled())
		return "no-nk-supervisor";
	if (RomCompatIsV0213())
		return "rom-v0213";
	uint32 direct_pc = 0;
	if (RomCompatDirectExternalIntRfiPC(&direct_pc))
		return "direct-ext-rfi";
	if (ns_ct_on())
		return "contract-tripwire";
	if (ns_edp_redirect_armed != 0 && !ns_edp_stage6_armed)
		return "edp-redirect";
	/* ns_cr2_rfi_trace is only latched at the first EXT injection
	 * (sheepshaver_glue.cpp ns_cr2_trace_enabled), which comes after the first rfi
	 * that runs this check, so read its source too; same parse (non-empty, not "0"). */
	{
		const char *cr2 = getenv("NS_CR2_TRACE");
		if (ns_cr2_rfi_trace || (cr2 && *cr2 && *cr2 != '0'))
			return "cr2-rfi-trace";
	}
	if (diag_rfi_probe)
		return "diag-rfi-probe";
	if (rfi_compare_active)
		return "diag-rfi-compare";
	if (ns_m18_2337_history_on != 0)
		return "2337-history";
	if (ns_copy_call_observer_on != 0)
		return "copy-call-observer";
	if (ns_native_transition_core().enabled())
		return "native-transition-observer";
	if (ns_wp3_line_witness::enabled)
		return "wp3-line-witness";
	if (ns_chrp_transition_is_armed_or_requested() != 0)
		return "chrp-transition";
	if (NsNkCopyAccessRequested())
		return "nk-copy-access";
	if (ns_dr_stack_transition_observe_enabled() != 0)
		return "dr-stack-transition";
	if (ns_vm_touch_bitmap != nullptr || MachineEnvFlag("NS_VM_PAGE_CENSUS_TOUCH"))
		return "vm-page-census-touch";
	if (MachineEnvFlag("NS_M18_EXT_EOI_RING"))
		return "ext-eoi-ring";
	return nullptr;
}

static void ns_wp3_rfi_latch_try_seal_live(uint32 sdr1, uint32 old_msr,
                                           uint32 ext_rfi_pc, uint32 reload_end,
                                           bool diag_rfi_probe,
                                           bool rfi_compare_active)
{
	static_assert(NS_WP3_RFI_MSR_MASK == EXC_RFI_MSR_MASK,
	              "NS_WP3_RFI_MSR_MASK must match EXC_RFI_MSR_MASK");
	NsWp3RfiLatchState &s = ns_wp3_rfi_latch_state();
	if (s.blocked || s.latched_sdr1 != 0)
		return;
	static bool s_interlock_checked = false;
	if (!s_interlock_checked) {
		s_interlock_checked = true;
		if (const char *reason =
		        ns_wp3_rfi_latch_interlock_reason(diag_rfi_probe, rfi_compare_active)) {
			ns_wp3_rfi_latch_set_blocked(s, reason);
			fprintf(stderr, "[WP3-RFI-LATCH] BLOCKED reason=%s\n", reason);
			fflush(stderr);
			return;
		}
	}
	if (sdr1 == 0 || ext_rfi_pc == 0 || (old_msr & NS_WP3_RFI_MSR_DR) != 0)
		return;
	if (g_paged_mmu_active && pml_live_data_translation_on())
		return;
	if ((ns_edp_redirect_live_edp != 0 && !ns_edp_stage6_armed) ||
	    ns_xlate_hle_scope != 0 || ns_fl_hle_scope != 0)
		return;
	/* The fast path caches the MSR notification decision. PagedMmuEnabled is
	 * process-latched, so its true value keeps the slow-path OR predicate true
	 * throughout this latch's lifetime. Another term being true at seal is not
	 * enough: a dynamic route may later close, making the cached notification
	 * differ from the slow path. Refuse those configurations; this establishes
	 * notification parity only, not parity of the other slow-path hooks. */
	if (!PagedMmuEnabled())
		return;
	const uint32 live_kdp = ns_nk_live_kdp_base(sdr1);
	if (!live_kdp || live_kdp == (uint32)KernelDataAddr)
		return;
	const uint32 live_edp = live_kdp + 0x1000u;
	const uint32 forge_edp = (uint32)KernelDataAddr + 0x1000u;
	if (live_edp < NS_WP3_RFI_S1_LOW_BOUND || forge_edp < NS_WP3_RFI_S1_LOW_BOUND ||
	    live_edp == forge_edp)
		return;
	const bool notify_pml_msr = true;   /* process-latched PagedMmuEnabled holds the gate open */
	if (ns_edp_stage6_armed) {
		/* #3398: Wait until Stage 6 activates at [ECB-REPUB] for this exact
		 * live_edp (leaving pre-activation RFIs on the unmodified slow path),
		 * then seal in one-page mode with K6/K8 disabled. */
		if (ns_edp_redirect_live_edp != live_edp)
			return;
		uint32_t gen1 = 0;
		if (!pml_live_real_mode_page_identity(live_edp, &gen1))
			return;
		if (ns_wp3_rfi_latch_try_seal_one_page(s, sdr1, old_msr, ext_rfi_pc,
		                                       reload_end, gen1, live_edp,
		                                       notify_pml_msr)) {
			fprintf(stderr,
			        "[WP3-RFI-LATCH] SEALED #%llu sdr1=%08x ext_rfi=%08x live_edp=%08x "
			        "forge_edp=%08x ipl=0 swi=0 pml_msr=%u pml_gen=%u mode=one-page\n",
			        (unsigned long long)s.seal_count, sdr1, ext_rfi_pc,
			        live_edp, forge_edp, notify_pml_msr ? 1u : 0u,
			        (unsigned)gen1);
			fflush(stderr);
		}
		return;
	}
	uint32_t gen1 = 0, gen2 = 0;
	if (!pml_live_real_mode_page_identity(live_edp, &gen1) ||
	    !pml_live_real_mode_page_identity(forge_edp, &gen2) ||
	    gen1 != gen2)
		return;
	uint8_t *live_edp_host = vm_do_get_real_address_width(live_edp, 4);
	uint8_t *forge_edp_host = vm_do_get_real_address_width(forge_edp, 4);
	const bool ipl_mirror_enabled =
		MachineProfileIsNewWorld() && MachineEnvFlag("NS_M18_IPL_MIRROR");
	const bool swi_mailbox_enabled = ns_m18_swi_mailbox_is_enabled() != 0;
	if (ns_wp3_rfi_latch_try_seal(s, sdr1, old_msr, ext_rfi_pc, reload_end, gen1,
	                              live_edp, forge_edp, live_edp_host, forge_edp_host,
	                              ipl_mirror_enabled, swi_mailbox_enabled,
	                              notify_pml_msr)) {
		fprintf(stderr,
		        "[WP3-RFI-LATCH] SEALED #%llu sdr1=%08x ext_rfi=%08x live_edp=%08x "
		        "forge_edp=%08x ipl=%u swi=%u pml_msr=%u pml_gen=%u\n",
		        (unsigned long long)s.seal_count, sdr1, ext_rfi_pc,
		        live_edp, forge_edp, ipl_mirror_enabled ? 1u : 0u,
		        swi_mailbox_enabled ? 1u : 0u, notify_pml_msr ? 1u : 0u,
		        (unsigned)gen1);
		fflush(stderr);
	}
}
#endif

void powerpc_cpu::execute_rfi(uint32 opcode)
{
	NS_WP4_PRIVILEGED_GATE(opcode);   /* #3117: before any effect, as on a 7400 */
	if (__builtin_expect(cache_range.start != cache_range.end, false))
		execute_invalidate_cache_range((uint32)pc(), 1);
#ifdef SHEEPSHAVER
	// DEC observes both existing commits before IRQ presentation; it must never
	// become an eligibility interlock that changes which RFI path executes.
	NsWp3RfiLatchState &rfi_latch = ns_wp3_rfi_latch_state();
	if (__builtin_expect(rfi_latch.latched_sdr1 != 0, false)) {
		const uint32 old_msr = regs().msr;
		const uint32 cur_sdr1 = regs().sdr1;
		if (__builtin_expect(
		        ns_wp3_rfi_latch_fast_eligible(rfi_latch, cur_sdr1, old_msr,
		                                       g_exc_riser_window.reload_end,
		                                       g_pml_real_mode_identity_gen) &&
		        g_ext_eoi_rfi_sample_budget == 0 &&
		        !wp4_ext_trial::active &&
		        ns_edp_redirect_live_edp == rfi_latch.sealed_edp_live &&
		        ns_xlate_hle_scope == 0 &&
		        ns_fl_hle_scope == 0 &&
		        ns_copy_call_observer_on == 0,
		        true)) {
			const uint32 cur_pc = (uint32)pc();
			const uint32 rfi_srr0 = (uint32)regs().srr0;
			const uint32 rfi_srr1 = (uint32)regs().srr1;
			if (cur_pc == rfi_latch.ext_rfi_pc) {
				if (rfi_latch.ipl_mirror_enabled) {
					uint16 copied = 0;
					if (__builtin_expect(ns_wp3_rfi_latch_ipl_sync(rfi_latch, &copied), false)) {
						if (__builtin_expect(rfi_latch.ipl_fast_logged < 16u, false)) {
							rfi_latch.ipl_fast_logged++;
							fprintf(stderr,
							        "[IPL-MIRROR-RFI] pc=%08x NK EXT publish %04x: live(%08x) -> forge(%08x)\n",
							        cur_pc, copied, rfi_latch.live_ipl_addr,
							        rfi_latch.forge_ipl_addr);
							fflush(stderr);
						}
					}
				}
				if (rfi_latch.swi_mailbox_enabled &&
				    (rfi_srr0 - 0x68000000u) < 0x00100000u &&
				    __builtin_expect(ns_wp3_rfi_latch_swi_nonzero(rfi_latch), false)) {
					rfi_latch.swi_slow++;
					ns_m18_swi_mailbox_deliver(cur_sdr1);
				}
			}
			if (__builtin_expect(ns_ext_gen_active != 0 && rfi_srr0 == ns_ext_origin_pc, false))
				ns_ext_gen_active = 0;
			uint32 next_pc, next_msr;
			ns_wp3_rfi_compute(rfi_srr0, rfi_srr1, old_msr, &next_pc, &next_msr);
			const uint64_t dec_token = wp4_dec_frame::active.load() ?
                wp4_dec_frame::rfi_before_active(regs_ptr(),{cur_pc,opcode,rfi_srr0,rfi_srr1,old_msr,next_pc,next_msr,true}) : 0;
			regs().msr = next_msr;
			/* The latched path bypasses set_msr_architectural. Observe the
			 * same byte-order changes without changing RFI eligibility. */
			if (__builtin_expect(((old_msr ^ next_msr) & 1u) != 0, 0))
				ppc_le_edge_note(old_msr, next_msr, "execute_rfi", cur_pc);
			if (rfi_latch.notify_pml_msr)
				pml_live_notify_msr(next_msr);
			pc() = next_pc;
			if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());
			rfi_latch.fast_hits++;
			if (((old_msr & NS_WP3_RFI_MSR_EE) == 0) &&
			    ((next_msr & NS_WP3_RFI_MSR_EE) != 0) &&
			    represent_msr_irq(old_msr, next_msr, MsrIrqSite::rfi))
				present_exact_msr_irq();
			return;
		}
	}
	if (__builtin_expect(ns_wp3_rfi_latch(), false))
		rfi_latch.slow_calls++;
	const uint32 cur_pc = (uint32)pc();
	ns_ct_priv(NS_CT_PRIV_PR1_RFI, cur_pc, regs().msr);   /* #2927: count-only */
	const bool returns_to_arena =
		regs().srr0 >= 0x68000000u && regs().srr0 < 0x68100000u;
	const uint32 ext_rfi_pc =
		ExcRelocatedNkRfiPC(g_exc_riser_window.reload_end);
	uint32 direct_ext_rfi_pc = 0;
	const bool direct_ext_rfi =
		RomCompatDirectExternalIntRfiPC(&direct_ext_rfi_pc);
	/* v02.13's exact 0x5032152c sth and 0x50321570 rfi are the
	 * producer boundary. Waiting for its unrelated generic trap return made
	 * source 0x0d timing-dependent: IACK could precede the arena dispatch with
	 * no member-2 call. The sealed ROM identity plus reload-window check keeps later families on
	 * their established seam and transports only the guest-authored halfword. */
	const uint32 ipl_publish_rfi_pc = direct_ext_rfi
	                                      ? (returns_to_arena ? direct_ext_rfi_pc : 0u)
	                                      : ext_rfi_pc;
	/* v02.13 ExternalInt6 has two exits after its one guest-authored IPL store:
	 * the direct rfi above and a scheduler/context-restore leg ending at the
	 * sealed generic rfi.  The old single-PC selection made the latter skip the
	 * live-to-arena EDP cell transport, leaving an acknowledged level source in
	 * service and starving Cuda.  Keep the direct seam for prompt delivery and
	 * admit the generic seam only for the exact v02.13 capability and an arena
	 * return.  This copies the guest's halfword; it creates no level or EOI. */
	const uint32 alternate_ipl_publish_rfi_pc =
		direct_ext_rfi && returns_to_arena ? ext_rfi_pc : 0u;
	if (ext_rfi_pc && cur_pc == ext_rfi_pc &&
	    regs().srr0 >= 0x68000000u && regs().srr0 < 0x68100000u &&
	    g_ext_eoi_rfi_sample_budget)
		ns_ext_eoi_rfi_stage((uint32_t)regs().srr0, (uint32_t)cr().get());
	ns_m18_ipl_mirror_ext_rfi(cur_pc, ipl_publish_rfi_pc,
	                           alternate_ipl_publish_rfi_pc, regs().sdr1);
	/* #336: the same measured context-publication boundary also carries
	 * software interrupts back to the arena 68k emulator. Transport only
	 * the live guest-produced active priority/EventGroup ID when this rfi
	 * actually targets the arena. rfi is interpreter-owned, so this is
	 * chaining-safe and precedes the DR's mailbox reads at 0x6806d3e4. */
	if (ext_rfi_pc && cur_pc == ext_rfi_pc && returns_to_arena)
		ns_m18_swi_mailbox_deliver(regs().sdr1);
	/* #436: v02.13's exact SetEvent producer is a PROGRAM syscall, so its
	 * direct mailbox word must cross at that handler's arena return rather
	 * than borrowing the later-ROM external-interrupt boundary. The callee
	 * identity-gates the exact ROM and leaves the 9.0.1 table bridge above
	 * on its original, narrower seam. */
	if (returns_to_arena)
		ns_m18_swi_mailbox_deliver_v0213(regs().sdr1);
	/* #284: log EVERY rfi while an EXT injection is in flight. This is the only
	 * place that can answer "did the NK set cr2, and did the bit survive to the
	 * context it resumed?" -- see the note above. The generation ends at the first
	 * rfi back to the interrupted PC. Retire the tag there so an early host interrupt
	 * cannot exhaust the trace budget and hide a later device interrupt. */
	if (__builtin_expect(ns_cr2_rfi_trace && ns_ext_gen_active, false)) {
		static int s_n = 0;
		static int s_cap = -1;
		if (s_cap < 0) {
			const char *e = getenv("NS_CR2_TRACE_MAX");
			s_cap = (e && *e) ? atoi(e) : 200;
		}
		if (s_n < s_cap) {
			const uint32 cr_now  = (uint32)cr().get();
			const uint32 tgt     = (uint32)regs().srr0;
			const bool   same_ctx = (tgt == ns_ext_origin_pc);
			/* THE 68k INTERRUPT MASK = the LOW 3 BITS of r25. Derived, not guessed:
			 * the emulator's mask check (arena 0x6806d248) is
			 *     lbz    r7, 0x71(r31)   ; interrupt LEVEL from the EDP
			 *     clrlwi r6, r25, 0x1d   ; mask = r25 & 7
			 *     cmpw   cr7, r7, r6
			 *     bgt    cr7, take_it    ; take ONLY IF level > mask
			 *     cmpwi  cr7, r7, 7      ; else NMI?
			 *     bnelr  cr7             ; no -> RETURN, INTERRUPT DISCARDED
			 * (An earlier reading of bits 8-10 was a GUESS and was wrong.)
			 * mask=7 => a level-1 tick is silently discarded, the EDP cell is never
			 * retired, and the emulator re-trips cr2 forever (the retrigger storm). */
			const uint32 sr25 = (uint32)gpr(25);
			/* VALID-SR GATE (critical -- without it the mask reading is GARBAGE).
			 * r25 is the 68k SR MSB only when it LOOKS like one: <= 0xff with the
			 * supervisor bit (0x20) set. The 68k-emulator arena ALSO runs emulator
			 * HELPER code, where r25 is plain scratch (observed: 0x827, and on QEMU
			 * 0x93eb8 / 0x7ef830). Sampling r25 there and calling it "the mask"
			 * produces bogus readings -- and is exactly why my earlier mask histogram
			 * was unstable across runs (I banked a wrong conclusion on it). Only count
			 * a sample when the SR is VALID. */
			const bool sr_valid = (sr25 <= 0xffu) && (sr25 & 0x20u);
			const unsigned ipl = sr25 & 7u;
			/* #284 step-1: ALSO log r24 (the DR's 68k PC, prefetch+2 — the ROM
			 * INTERPRETER's convention; the ROM's other 68k engine, the dynamic
			 * recompiler, does not publish its PC here: see
			 * docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md) and r31 (the
			 * EDP pointer the mask check reads its level from). Both are read at the
			 * SAME instant as r25, so the (68k-PC, mask) pair is coherent. r31 is
			 * printed so the "these are the emulator's restored regs, not the NK's"
			 * claim is checkable: r31 must be the EDP (0x68fff000). */
			fprintf(stderr, "[CR2-RFI] #%d rfi@%08x -> srr0=%08x cr=%08x cr2lt=%d | "
			        "origin pc=%08x cr=%08x | r24(68k PC+2)=%08x r31(EDP)=%08x "
			        "r25(68k SR)=%08x IPL=%u %s %s | %s\n",
			        ++s_n, (uint32)pc(), tgt, cr_now,
			        (cr_now & 0x00800000u) ? 1 : 0,
			        ns_ext_origin_pc, ns_ext_origin_cr,
			        (uint32)gpr(24), (uint32)gpr(31),
			        sr25, ipl,
			        sr_valid ? "SR-VALID" : "SR-INVALID(scratch,ignore)",
			        (ipl >= 1) ? "<== level-1 MASKED (discarded)" : "<== level-1 PERMITTED (would be taken)",
			        same_ctx ? "SAME-CTX (resuming what we interrupted)"
			                 : "DIFF-CTX (NK switched contexts)");
			fflush(stderr);
		}
	}
	/* Generation lifetime is semantic state, not trace state.  Keep retirement
	 * outside the optional CR2 logger: otherwise a normal (trace-off) boot leaves
	 * the first EXT tag sticky forever and makes later rfis look part of the same
	 * trace generation.  The boundary publication above must see the final rfi
	 * before this tag is retired. */
	if (ns_ext_gen_active && (uint32)regs().srr0 == ns_ext_origin_pc)
		ns_ext_gen_active = 0;
	/* DIAGNOSTIC (default-OFF, read-only) — dr68k A1-early Step-1 confirm (2026-06-17).
	 * NS_PROBE_PC is JIT-block-entry only and three-gate NK runs interp, so it cannot
	 * fire at the boot first-entry rfi. This fires in the INTERP rfi handler at the
	 * boot-scheduler rfi PCs (0x503165d8 / 0x5031660c, the context-restore rfi tail),
	 * one-shot each, and dumps: SDR1 (live 0x1fe… vs forge), the rfi TARGET (srr0 = where
	 * first entry goes), and ContextPtr/Flags at BOTH the live (0x1fdfe…) and forge
	 * (0x68ffe…) KDP. Confirms whether the first-entry rfi reads the live (empty) KDP. */
	/* This is a process-lifetime diagnostic gate. RFI is an architectural hot
	 * path, so resolve it once instead of taking getenv's lock per return. */
	static const bool s_diag_rfi_probe = MachineEnvFlag("NS_DIAG_RFI_PROBE");
	if (s_diag_rfi_probe) {
		const uint32 cur = (uint32)pc();
		/* Net-wide: log the first 24 DISTINCT rfi PCs that reach the interp handler,
		 * so we find the real boot-scheduler rfi (the hardcoded pair may be stubbed
		 * elsewhere / never reached). Full cell dump only at the two candidate PCs. */
		{
			static uint32 s_pcs[24]; static int s_npc = 0; bool known = false;
			for (int k = 0; k < s_npc; k++) if (s_pcs[k] == cur) { known = true; break; }
			if (!known && s_npc < 24) {
				s_pcs[s_npc++] = cur;
				const uint32 sdr1 = regs().sdr1;
				fprintf(stderr, "[RFI-SEEN] #%d pc=%08x srr0=%08x SDR1=%08x\n",
				        s_npc, cur, (uint32)regs().srr0, sdr1);
				/* Differential interrupt-post state at the first 3 rfis (forge-vs-three-gate,
				 * config-attributed by the SDR1-derived KDP). EmuIntLevel is INDIRECT:
				 * deref [kdp+0x67c] then read the level word at that ptr (marker≠measured-0). */
				if (s_npc <= 3) {
					const uint32 kdp = (sdr1 & 0xFFFF0000u) - 0x2000u;
					const uint32 eilp = vm_read_memory_4(kdp + 0x67c);  /* EmuIntLevelPtr */
					const uint32 eil  = eilp ? vm_read_memory_4(eilp) : 0xffffffffu;
					fprintf(stderr, "  [INT-STATE] kdp=%08x CR=%08x MSR=%08x | EmuIntLevelPtr+0x67c=%08x *=%08x | "
					        "PostIntMask+0x674=%08x ClearIntMask+0x678=%08x | KDP-0x900(SCC)=%08x | "
					        "+0x660=%08x +0x65c=%08x | XLM_IRQ_NEST[0x2818]=%08x XLM_RUN_MODE[0x2810]=%08x\n",
					        kdp, (uint32)cr().get(), (uint32)regs().msr, eilp, eil,
					        vm_read_memory_4(kdp + 0x674), vm_read_memory_4(kdp + 0x678),
					        vm_read_memory_4(kdp - 0x900), vm_read_memory_4(kdp + 0x660),
					        vm_read_memory_4(kdp + 0x65c),
					        vm_read_memory_4(0x2818), vm_read_memory_4(0x2810));
					/* The EXT handler reads the KDP via SPRG0 (mfspr 0x110), then its pending word
					 * = [[SPRG0-0x338]+0x38]; or.;beqlr → 0 means "nothing pending, @clear". Pin
					 * WHICH KDP SPRG0 points at (forge 0x68ffe000 vs live) and that pending word. */
					const uint32 sprg0 = regs().sprg[0];
					const uint32 devp  = vm_read_memory_4(sprg0 - 0x338);
					fprintf(stderr, "  [EXT-READS] SPRG0=%08x %s | CGRP[SPRG0-0x338]=%08x tag[+0]=%08x [+4]=%08x"
					        " gate[+0x20]=%08x(cmpwi2:blt@50314894) | guard[+0x38]=%08x count[+0x44]=%08x\n",
					        sprg0, (sprg0 == 0x68ffe000u) ? "(FORGE)" : (sprg0 == kdp ? "(LIVE=kdp)" : "(other)"),
					        devp, devp ? vm_read_memory_4(devp) : 0xffffffffu,
					        devp ? vm_read_memory_4(devp + 4) : 0xffffffffu,
					        devp ? vm_read_memory_4(devp + 0x20) : 0xffffffffu,
					        devp ? vm_read_memory_4(devp + 0x38) : 0xffffffffu,
					        devp ? vm_read_memory_4(devp + 0x44) : 0xffffffffu);
				}
			}
		}
		if (cur == 0x503165d8 || cur == 0x5031660c ||
		    (ext_rfi_pc && cur == ext_rfi_pc)) {
			static uint32 s_seen = 0;
			const uint32 bit = (cur == 0x503165d8) ? 1u :
			                       (cur == 0x5031660c) ? 2u : 4u;
			if (!(s_seen & bit)) {
				s_seen |= bit;
				const uint32 sdr1 = regs().sdr1;
				const uint32 live_kdp = (sdr1 & 0xFFFF0000u) - 0x2000u;
				const uint32 tgt = (uint32)regs().srr0;
				fprintf(stderr, "[RFI-PROBE] pc=%08x srr0(target)=%08x srr1=%08x msr=%08x SDR1=%08x "
				        "live_kdp=%08x %s\n", cur, tgt, (uint32)regs().srr1,
				        (uint32)regs().msr, sdr1, live_kdp,
				        (live_kdp == 0x68ffe000u) ? "(FORGE)" : "(LIVE)");
				fprintf(stderr, "  live  +0x65c=%08x +0x660=%08x +0x658=%08x | forge +0x65c=%08x +0x660=%08x +0x658=%08x\n",
				        vm_read_memory_4(live_kdp + 0x65c), vm_read_memory_4(live_kdp + 0x660),
				        vm_read_memory_4(live_kdp + 0x658),
				        vm_read_memory_4(0x68ffe65cu), vm_read_memory_4(0x68ffe660u), vm_read_memory_4(0x68ffe658u));
				fprintf(stderr, "  target[srr0]=%08x: %08x %08x %08x %08x (is Start68k 0x00f244d4? %s)\n",
				        tgt, vm_read_memory_4(tgt), vm_read_memory_4(tgt+4),
				        vm_read_memory_4(tgt+8), vm_read_memory_4(tgt+12),
				        (tgt == 0x00f244d4u) ? "YES" : "no");
			}
		}
	}
	/* Optional relocation check at the architectural handoff.  Syntax is
	 * SRC,DST,LEN (hex): if SRR0 lands in DST..DST+LEN, compare four physical
	 * words with their source counterparts.  This avoids another broad trace
	 * when a classic Mac OS loader copies code low and immediately enters it;
	 * the strict range gate also prevents speculative reads at unrelated rfis. */
	static int s_rfi_compare_state = -1;
	static uint32 s_rfi_compare_src, s_rfi_compare_dst, s_rfi_compare_len;
	if (s_rfi_compare_state < 0) {
		const char *spec = getenv("NS_DIAG_RFI_COMPARE");
		unsigned src = 0, dst = 0, len = 0;
		s_rfi_compare_state = spec && sscanf(spec, "%x,%x,%x", &src, &dst, &len) == 3 &&
		                        len >= 16u && src <= 0xffffffffu - len &&
		                        dst <= 0xffffffffu - len;
		if (s_rfi_compare_state) {
			s_rfi_compare_src = (uint32)src;
			s_rfi_compare_dst = (uint32)dst;
			s_rfi_compare_len = (uint32)len;
		}
	}
	if (s_rfi_compare_state > 0) {
		const uint32 target = (uint32)regs().srr0;
		const uint32 offset = target - s_rfi_compare_dst;
		if (target >= s_rfi_compare_dst && offset <= s_rfi_compare_len - 16u) {
			const uint32 source = s_rfi_compare_src + offset;
			fprintf(stderr, "[RFI-COMPARE] pc=%08x target=%08x source=%08x msr=%08x srr1=%08x\n",
			        cur_pc, target, source, (uint32)regs().msr, (uint32)regs().srr1);
			fprintf(stderr, "  src-phys: %08x %08x %08x %08x | dst-phys: %08x %08x %08x %08x\n",
			        vm_phys_read_memory_4(source), vm_phys_read_memory_4(source + 4u),
			        vm_phys_read_memory_4(source + 8u), vm_phys_read_memory_4(source + 12u),
			        vm_phys_read_memory_4(target), vm_phys_read_memory_4(target + 4u),
			        vm_phys_read_memory_4(target + 8u), vm_phys_read_memory_4(target + 12u));
			/* The ordinary accessor is deliberately reported separately: it follows the
			 * live data-side translation contract, while src/dst-phys bypass it.  A
			 * disagreement proves distinct address views; it does not prove either view
			 * is the instruction-fetch view selected by SRR1[IR]. */
			fprintf(stderr, "  src-data: %08x %08x %08x %08x | dst-data: %08x %08x %08x %08x\n",
			        vm_read_memory_4(source), vm_read_memory_4(source + 4u),
			        vm_read_memory_4(source + 8u), vm_read_memory_4(source + 12u),
			        vm_read_memory_4(target), vm_read_memory_4(target + 4u),
			        vm_read_memory_4(target + 8u), vm_read_memory_4(target + 12u));
			s_rfi_compare_state = 0;
		}
	}
	/* rfi is an OEA state transition on every SheepShaver machine profile: SRR1
	 * supplies the restorable MSR bits and SRR0 supplies an aligned PC.  Keeping
	 * the old PC-only paravirtual shortcut leaves IR/DR at the handler's values;
	 * a guest that copies a physical continuation and clears IR in SRR1 then
	 * resumes through the wrong address space.  Use the same tested transition
	 * math as NewWorld, while retaining NewWorld's separate interrupt policy. */
	uint32 old_msr = regs().msr;
	/* Never seal the RFI arm (its live EDP/KDP cells are Mac OS kernel data) while a
	 * foreign SDR1 is current; see nk_kdp_identity.h. */
	if (__builtin_expect(ns_wp3_rfi_latch() && rfi_latch.latched_sdr1 == 0 && !rfi_latch.blocked, false) &&
	    ns_nk_identity_kernel_context(regs().sdr1))
		ns_wp3_rfi_latch_try_seal_live(regs().sdr1, old_msr, ext_rfi_pc,
		                               g_exc_riser_window.reload_end,
		                               s_diag_rfi_probe, s_rfi_compare_state > 0);
	const uint32 rfi_srr0 = (uint32)regs().srr0;
	const uint32 rfi_lr = (uint32)lr();
	const uint32 rfi_r1 = (uint32)gpr(1);
	uint32 new_pc, new_msr;
	const uint32 rfi_srr1 = regs().srr1;
	/* Retain every rfi row after an authenticated entry.  The receipt itself
	 * classifies a wrong handler PC; filtering it here would turn divergence silent. */
	ns_chrp_transition_rfi_pre_observe(regs_ptr());
	ExcRfi(rfi_srr0, rfi_srr1, old_msr, &new_pc, &new_msr);
	/* #1170 Task-1 (default-OFF, NS_M18_NK_COPY_ACCESS): classify this rfi as
	 * a copy-access custody closure -- see ns_nk_copy_access::on_rfi(). Runs
	 * against the post-ExcRfi() new_pc/new_msr (the actual architectural
	 * transition about to be committed below), before either takes effect, so
	 * a stop() fires with the CPU still in its pre-commit state. A true no-op
	 * whenever custody is not open for this CPU. */
	ns_nk_copy_access::on_rfi(regs_ptr(), new_pc, new_msr);
	const uint64_t dec_token = wp4_dec_frame::active.load() ?
        wp4_dec_frame::rfi_before_active(regs_ptr(),{cur_pc,opcode,rfi_srr0,rfi_srr1,old_msr,new_pc,new_msr,false}) : 0;
	set_msr_architectural(new_msr);
	pc() = new_pc;
	if (dec_token) wp4_dec_frame::rfi_after_active(dec_token,regs_ptr());
	if (__builtin_expect(wp4_ext_trial::active, false))
		wp4_ext_trial::rfi(regs_ptr(), cur_pc, rfi_srr0, rfi_srr1, old_msr, execute_depth);
	if (__builtin_expect(ns_m18_2337_history_on != 0, false))
		ns_m18_2337_history_note(ns2337::RfiCommit, regs_ptr(), execute_depth,
			cur_pc, opcode, old_msr);
	ns_chrp_transition_rfi_post_observe(regs_ptr());
	/* #1036: every committed RFI is visible only to the bounded, evidence-only
	 * scheduler-child census. It cannot mint a route receipt; the exact
	 * compatibility-derived callback below remains the sole authority input. */
	ns_dr_rac_rfi_census_committed(cur_pc,new_pc,rfi_lr,rfi_r1);
	/* Use the compatibility-derived coordinate, not a second relocated literal.
	 * This callback directly mutates no BoundaryState, but its exact SRR0/LR can
	 * seal the scoped input to a later bounded e1a0/e1a4 authority commit. */
	if (ext_rfi_pc && cur_pc == ext_rfi_pc)
		ns_dr_rac_rfi_committed(ext_rfi_pc,rfi_srr0,rfi_lr,rfi_r1);
	if (represent_msr_irq(old_msr, new_msr, MsrIrqSite::rfi))
		present_exact_msr_irq();
	return;
#endif
	/* non-SHEEPSHAVER: byte-identical legacy */
	pc() = regs().srr0;
}

/**
 *		(Fake) data cache management
 **/

template< class RA, class RB >
void powerpc_cpu::execute_dcbz(uint32 opcode)
{
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	ea -= ea % 32;
#ifdef SHEEPSHAVER
	if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 32, VM_DATA_WRITE, false, opcode)) {
		using namespace newsheep::nkdr;
		uint8 zeroes[32] = {};
		const DataCompositeTransactionResult composite = ppc_data_composite_dr1(
			ea, 32, AccessKind::DataWrite, pc(), zeroes);
		PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, zeroes, 32);
		increment_pc(4);
		return;
	}
#endif
	ppc_data_zero_cache_line(pc(), regs().msr, ea);
	increment_pc(4);
}

/**
 *		Vector load/store instructions
 **/

template< bool SL >
void powerpc_cpu::execute_vector_load_for_shift(uint32 opcode)
{
	const uint32 ra = operand_RA_or_0::get(this, opcode);
	const uint32 rb = operand_RB::get(this, opcode);
	const uint32 ea = ra + rb;
	powerpc_vr & vD = vr(vD_field::extract(opcode));
	int j = SL ? (ea & 0xf) : (0x10 - (ea & 0xf));
	for (int i = 0; i < 16; i++)
		vD.b[ev_mixed::byte_element(i)] = j++;
	increment_pc(4);
}

template< class VD, class RA, class RB >
void powerpc_cpu::execute_vector_load(uint32 opcode)
{
#ifdef SHEEPSHAVER
	/* #1621 Q7: an interpreted access at an NK vector MemRetry leaf (all widths). */
	ns_q7_vec_exec(pc(), false, VD::element_size == 8);
#endif
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	switch (VD::element_size) {
	case 1:
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 1, VM_DATA_READ, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 1, GuestByteOrder::BigEndian, AccessKind::DataRead, pc(), 0);
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 1);
			VD::set_element(vD, (ea & 0x0f), result.load_value);
		} else
			VD::set_element(vD, (ea & 0x0f), ppc_data_read_1(pc(), regs().msr, ea));
		break;
	case 2:
		ea &= ~1u;
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 2, VM_DATA_READ, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 2, GuestByteOrder::BigEndian, AccessKind::DataRead, pc(), 0);
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 2);
			VD::set_element(vD, ((ea >> 1) & 0x07), result.load_value);
		} else
		VD::set_element(vD, ((ea >> 1) & 0x07),
		                ppc_data_read_2(pc(), regs().msr, ea));
		break;
	case 4:
		ea &= ~3u;
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 4, VM_DATA_READ, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 4, GuestByteOrder::BigEndian, AccessKind::DataRead, pc(), 0);
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 4);
			VD::set_element(vD, ((ea >> 2) & 0x03), result.load_value);
		} else
		VD::set_element(vD, ((ea >> 2) & 0x03),
		                ppc_data_read_4(pc(), regs().msr, ea));
		break;
	case 8:
		ea &= ~15;
#ifdef SHEEPSHAVER
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 16, VM_DATA_READ, false, opcode)) {
			using namespace newsheep::nkdr;
			ns_q7_vec_admitted16(pc(), false);
			uint8 no_store[32] = {};
			const DataCompositeTransactionResult composite = ppc_data_composite_dr1(
				ea, 16, AccessKind::DataRead, pc(), no_store);
			PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, no_store, 16);
			for (unsigned word = 0; word < 4; ++word) {
				const unsigned i = word * 4;
				vD.w[word] = (uint32(composite.bytes[i]) << 24) |
				              (uint32(composite.bytes[i + 1]) << 16) |
				              (uint32(composite.bytes[i + 2]) << 8) |
				              uint32(composite.bytes[i + 3]);
			}
			increment_pc(4);
			return;
		}
#endif
		uint8 arena_bytes[16];
		if (ppc_data_arena_shadow_read_bytes(
		        pc(), regs().msr, ea, 16, arena_bytes)) {
			for (unsigned word = 0; word < 4; ++word) {
				const unsigned i = word * 4;
				vD.w[word] = static_cast<uint32>(
					NsVmArenaShadowAssembleScalar(arena_bytes + i, 4u, false));
			}
			break;
		}
		vD.w[0] = ppc_data_read_4(pc(), regs().msr, ea +  0);
		vD.w[1] = ppc_data_read_4(pc(), regs().msr, ea +  4);
		vD.w[2] = ppc_data_read_4(pc(), regs().msr, ea +  8);
		vD.w[3] = ppc_data_read_4(pc(), regs().msr, ea + 12);
		break;
	}
	increment_pc(4);
}

template< class VS, class RA, class RB >
void powerpc_cpu::execute_vector_store(uint32 opcode)
{
#ifdef SHEEPSHAVER
	/* #1621 Q7: an interpreted access at an NK vector MemRetry leaf (all widths). */
	ns_q7_vec_exec(pc(), true, VS::element_size == 8);
#endif
	uint32 ea = RA::get(this, opcode) + RB::get(this, opcode);
	typename VS::type & vS = VS::ref(this, opcode);
	switch (VS::element_size) {
	case 1:
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 1, VM_DATA_WRITE, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 1, GuestByteOrder::BigEndian, AccessKind::DataWrite, pc(),
				VS::get_element(vS, (ea & 0x0f)));
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 1);
		} else
			ppc_data_write_1(pc(), regs().msr, ea, VS::get_element(vS, (ea & 0x0f)));
		break;
	case 2:
		ea &= ~1u;
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 2, VM_DATA_WRITE, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 2, GuestByteOrder::BigEndian, AccessKind::DataWrite, pc(),
				VS::get_element(vS, ((ea >> 1) & 0x07)));
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 2);
		} else
		ppc_data_write_2(pc(), regs().msr, ea & ~1,
		                 VS::get_element(vS, ((ea >> 1) & 0x07)));
		break;
	case 4:
		ea &= ~3u;
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 4, VM_DATA_WRITE, false, opcode)) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const GuestDsiLiveOutcome outcome = ppc_data_canonical_dr1(
				ea, 4, GuestByteOrder::BigEndian, AccessKind::DataWrite, pc(),
				VS::get_element(vS, ((ea >> 2) & 0x03)));
			PPC_CANONICAL_DR1_REQUIRE_COMPLETED(outcome, result, ea, 4);
		} else
		ppc_data_write_4(pc(), regs().msr, ea & ~3,
		                 VS::get_element(vS, ((ea >> 2) & 0x03)));
		break;
	case 8:
		ea &= ~15;
#ifdef SHEEPSHAVER
		const bool nk_store_audit = ns_nk_store_audit_begin(
			regs_ptr(), pc(), opcode, ea, 16u);
		if (ppc_data_needs_canonical_dr1(regs_ptr(), pc(), regs().msr, ea, 16, VM_DATA_WRITE, false, opcode)) {
			ns_q7_vec_admitted16(pc(), true);
			if (nk_store_audit)
				fprintf(stderr, "[NK-STORE-AUDIT] route=canonical-vector pc=%08x ea=%08x "
				        "completion=NOT-INSTRUMENTED-BY-THIS-PROBE\n", pc(), ea);
			using namespace newsheep::nkdr;
			uint8 bytes[32] = {};
			for (unsigned word = 0; word < 4; ++word) {
				const unsigned i = word * 4;
				bytes[i] = static_cast<uint8>(vS.w[word] >> 24);
				bytes[i + 1] = static_cast<uint8>(vS.w[word] >> 16);
				bytes[i + 2] = static_cast<uint8>(vS.w[word] >> 8);
				bytes[i + 3] = static_cast<uint8>(vS.w[word]);
			}
			const DataCompositeTransactionResult composite = ppc_data_composite_dr1(
				ea, 16, AccessKind::DataWrite, pc(), bytes);
			PPC_CANONICAL_COMPOSITE_REQUIRE_COMPLETED(composite, ea, bytes, 16);
			increment_pc(4);
			return;
		}
#endif
		uint8 arena_bytes[16];
		for (unsigned word = 0; word < 4; ++word) {
			const unsigned i = word * 4;
			(void)NsVmArenaShadowScatterScalar(
				vS.w[word], 4u, false, arena_bytes + i);
		}
		if (ppc_data_arena_shadow_write_bytes(
		        pc(), regs().msr, ea, 16, arena_bytes))
			break;
#ifdef SHEEPSHAVER
		if (nk_store_audit) ns_nk_store_audit_vector(pc(), ea, vS.w, false);
#endif
		ppc_data_write_4(pc(), regs().msr, ea +  0, vS.w[0]);
		ppc_data_write_4(pc(), regs().msr, ea +  4, vS.w[1]);
		ppc_data_write_4(pc(), regs().msr, ea +  8, vS.w[2]);
		ppc_data_write_4(pc(), regs().msr, ea + 12, vS.w[3]);
#ifdef SHEEPSHAVER
		if (nk_store_audit) ns_nk_store_audit_vector(pc(), ea, vS.w, true);
#endif
		break;
	}
	increment_pc(4);
}

#ifdef SHEEPSHAVER
/* MSR[LE]=1 interpreter model (NS_PPC_LE_MODEL). Kept in its own file; it reuses this
 * file's static data-access helpers, so it must be included after them. */
#include "ppc-le-mode.inc"
#endif

/**
 *	Vector arithmetic
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		Rc		Predicate to record CR6
 *		C1		If recording CR6, do we check for '1' bits in vD?
 **/

template< class OP, class VD, class VA, class VB, class VC, class Rc, int C1 >
void powerpc_cpu::execute_vector_arith(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	for (int i = 0; i < n_elements; i++) {
		const typename VA::element_type a = VA::get_element(vA, i);
		const typename VB::element_type b = VB::get_element(vB, i);
		const typename VC::element_type c = VC::get_element(vC, i);
		typename VD::element_type d = op_apply<typename VD::element_type, OP, VA, VB, VC>::apply(a, b, c);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	// Propagate all conditions to CR6
	if (Rc::test(opcode))
		record_cr6(vD, C1);

	increment_pc(4);
}

// ALTIVECPEM Rev. 3 §3.2.1.2 and the vaddfp/vsubfp/vmaddfp/vnmsubfp descriptions require NJ to
// flush denormal vector-FP inputs and results to same-sign zero. This limited
// helper serves only those four opcode-specific paths; inspect guest binary32
// bits so host FPCR/fenv state and existing rounding remain untouched.
static inline float vscr_nj_flush_denormal(float value)
{
	uint32 bits;
	memcpy(&bits, &value, sizeof(bits));
	if ((bits & 0x7f800000) == 0 && (bits & 0x007fffff) != 0)
		bits &= 0x80000000; // same-sign zero
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* ALTIVECPEM Rev. 3 §3.2.1.2 and vexptefp/vlogefp require NJ to flush
 * denormal inputs and results. This is deliberately only those two operations:
 * it preserves the existing host exp2f/log2f estimate behavior otherwise.
 *
 * G4 7447A hardware delta (clean-room Tier 1/2 reference: alollini/ShapeShiftShaver
 * ShapeShift Probe 1.3, G4-7447A-1.5GHz-Classic-9.2.2-probe1.3.txt; no code copied):
 * host libm exp2f()/log2f() meets ALTIVECPEM error bounds (2^-4 / 2^-5), whereas
 * real MPC7447A hardware uses 32-segment linear interpolation tables with slopes
 * 1 or 1/2 and a 12-bit fraction; bit-level differences stay within PEM spec bounds. */
template< class OP >
void powerpc_cpu::execute_vector_explog(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj)
			b = vscr_nj_flush_denormal(b);
		float d = OP::apply(b);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

/* See execute_vector_explog for the G4 7447A 32-segment linear table hardware
 * delta (slopes 1 or 1/2, 12-bit fraction; alollini/ShapeShiftShaver ShapeShift
 * Probe 1.3, Tier 1/2 reference only): host libm log2f() stays within PEM bounds. */
void powerpc_cpu::execute_vlogefp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float b = operand_vB_V4SF::get_element(vB, i);
		/* ALTIVECPEM Rev. 3 §3.2.5 selects the unary NaN before log2f.
		 * Quieting its binary32 quiet bit preserves the source sign and payload.
		 * In plain language, do not let host libm leave a guest SNaN signaling. */
		if (is_NaN(b)) {
			any_register selected;
			selected.f = b;
			selected.i |= 0x00400000;
			operand_vD_V4SF::set_element(vD, i, selected.f);
			continue;
		}
		if (nj)
			b = vscr_nj_flush_denormal(b);
		float d = op_log2::apply(b);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

/* ALTIVECPEM Rev. 3 §3.2.1.2 and each vector-FP comparison definition require
 * VSCR[NJ] to flush denormal source operands before comparison.  Keep this
 * comparison-only template separate from generic vector arithmetic: widening a
 * VSCR check there would silently claim semantics for unrelated operations.
 * C1 is the existing CR6 all-ones rule: vcmpbfp. reports only zero/mixed,
 * while the other dot forms also report all-ones. */
template< class OP, int C1 >
void powerpc_cpu::execute_vector_fp_compare(uint32 opcode)
{
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SI::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
		}
		operand_vD_V4SI::set_element(vD, i, OP::apply(a, b));
	}
	if (vRC_BIT_G::test(opcode))
		record_cr6(vD, C1);
	increment_pc(4);
}

/* ALTIVECPEM Rev. 3 §3.2.1.2 flushes denormal inputs before use in non-Java
 * mode; vrfip §6-99 states that rule explicitly and vrfim §6-97 is governed
 * by the same mode. Keep only directional rounding here: vrfin and vrfiz
 * explicitly ignore VSCR[NJ], so widening this helper would break them. */
template< class OP >
void powerpc_cpu::execute_vector_directional_round(uint32 opcode)
{
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj)
			b = vscr_nj_flush_denormal(b);
		operand_vD_V4SF::set_element(vD, i, OP::apply(b));
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vaddfp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		/* ALTIVECPEM §3.2.5 selects a NaN before arithmetic: vA, then vB.
		 * Quiet by guest bits so the host add cannot select B or rewrite A's
		 * payload. In plain language, a QNaN in A wins over an SNaN in B. */
		if (is_NaN(a) || is_NaN(b)) {
			any_register selected;
			selected.f = is_NaN(a) ? a : b;
			selected.i |= 0x00400000;
			operand_vD_V4SF::set_element(vD, i, selected.f);
			continue;
		}
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
		}
		float d = op_fadds::apply(a, b);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vsubfp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		/* See execute_vaddfp: the architecture selects vA before vB and only
		 * quiets a selected SNaN. Do this before subtraction so host FP cannot
		 * choose a lower-priority payload. */
		if (is_NaN(a) || is_NaN(b)) {
			any_register selected;
			selected.f = is_NaN(a) ? a : b;
			selected.i |= 0x00400000;
			operand_vD_V4SF::set_element(vD, i, selected.f);
			continue;
		}
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
		}
		float d = op_fsubs::apply(a, b);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vmaddfp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr const & vC = operand_vC_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		float c = operand_vC_V4SF::get_element(vC, i);
		/* ALTIVECPEM 3.2.5 selects NaNs before arithmetic: A, then B, then C.
		 * Quieting by bits preserves the selected sign and payload.  In plain
		 * language, do not let a host multiply/add pick a different NaN. */
		if (is_NaN(a) || is_NaN(b) || is_NaN(c)) {
			any_register selected;
			selected.f = is_NaN(a) ? a : (is_NaN(b) ? b : c);
			selected.i |= 0x00400000;
			operand_vD_V4SF::set_element(vD, i, selected.f);
			continue;
		}
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
			c = vscr_nj_flush_denormal(c);
		}
		// Preserve the existing interpreter operation and its rounding behavior.
		float d = op_vmaddfp::apply(a, b, c);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vnmsubfp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr const & vC = operand_vC_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		float c = operand_vC_V4SF::get_element(vC, i);
		/* The selected NaN is the result, not an operand to the final negate.
		 * Select A/B/C and quiet it by bits before -((A*C)-B), preserving the
		 * sign and payload required by ALTIVECPEM 3.2.5. */
		if (is_NaN(a) || is_NaN(b) || is_NaN(c)) {
			any_register selected;
			selected.f = is_NaN(a) ? a : (is_NaN(b) ? b : c);
			selected.i |= 0x00400000;
			operand_vD_V4SF::set_element(vD, i, selected.f);
			continue;
		}
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
			c = vscr_nj_flush_denormal(c);
		}
		// Preserve -((A*C)-B): an algebraic rewrite can change signed-zero/rounding.
		float d = op_vnmsubfp::apply(a, b, c);
		operand_vD_V4SF::set_element(vD, i, nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

/* ALTIVECPEM Rev. 3 §3.2.1.2 requires VSCR[NJ] to flush denormal operands
 * before an operation and denormal results after it. These handlers keep
 * the vector estimates at their original binary32 arithmetic precision and
 * apply NJ at the operand and result boundaries. */
void powerpc_cpu::execute_vrefp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj)
			b = vscr_nj_flush_denormal(b);
		const float d = op_vrefp::apply(b);
		operand_vD_V4SF::set_element(vD, i,
			nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vrsqrtefp(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj)
			b = vscr_nj_flush_denormal(b);
		const float d = op_vrsqrtefp::apply(b);
		operand_vD_V4SF::set_element(vD, i,
			nj ? vscr_nj_flush_denormal(d) : d);
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vcfsx(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	execute_vector_arith<op_cvt_si2fp<int32>, operand_vD_V4SF, operand_vA_UIMM, operand_vB_V4SIs, operand_vC_NONE, fake_bit_field< bool, false >, 0>(opcode);
}

void powerpc_cpu::execute_vcfux(uint32 opcode)
{
	ScopedAltiVecRoundingGuard altivec_round_guard(*this);
	execute_vector_arith<op_cvt_si2fp<uint32>, operand_vD_V4SF, operand_vA_UIMM, operand_vB_V4SI, operand_vC_NONE, fake_bit_field< bool, false >, 0>(opcode);
}

// ALTIVECPEM Rev. 3 vmaxfp §6-72 and vminfp §6-81 require VSCR[NJ] to
// truncate denormal operands before comparison.  These instructions select an
// input rather than create a new FP result, so this path deliberately flushes
// sources only; it retains the signed-zero tie rule in op_max/op_min.
void powerpc_cpu::execute_vmaxfp(uint32 opcode)
{
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
		}
		operand_vD_V4SF::set_element(vD, i, op_max<float>::apply(a, b));
	}
	increment_pc(4);
}

void powerpc_cpu::execute_vminfp(uint32 opcode)
{
	powerpc_vr const & vA = operand_vA_V4SF::const_ref(this, opcode);
	powerpc_vr const & vB = operand_vB_V4SF::const_ref(this, opcode);
	powerpc_vr & vD = operand_vD_V4SF::ref(this, opcode);
	const bool nj = vscr().get_nj() != 0;
	for (int i = 0; i < 4; i++) {
		float a = operand_vA_V4SF::get_element(vA, i);
		float b = operand_vB_V4SF::get_element(vB, i);
		if (nj) {
			a = vscr_nj_flush_denormal(a);
			b = vscr_nj_flush_denormal(b);
		}
		operand_vD_V4SF::set_element(vD, i, op_min<float>::apply(a, b));
	}
	increment_pc(4);
}

/**
 *	Vector mixed arithmetic
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 **/

template< class OP, class VD, class VA, class VB, class VC >
void powerpc_cpu::execute_vector_arith_mixed(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;
	const int n_sub_elements = 4 / VA::element_size;

	for (int i = 0; i < n_elements; i++) {
		const typename VC::element_type c = VC::get_element(vC, i);
		typename VD::element_type d = c;
		for (int j = 0; j < n_sub_elements; j++) {
			const typename VA::element_type a = VA::get_element(vA, i * n_sub_elements + j);
			const typename VB::element_type b = VB::get_element(vB, i * n_sub_elements + j);
			d += op_apply<typename VD::element_type, OP, VA, VB, null_vector_operand>::apply(a, b, c);
		}
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	increment_pc(4);
}

/**
 *	Vector odd/even arithmetic
 *
 *		ODD		Flag: are we computing every odd element?
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 **/

template< int ODD, class OP, class VD, class VA, class VB, class VC >
void powerpc_cpu::execute_vector_arith_odd(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VC::type const & vC = VC::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	for (int i = 0; i < n_elements; i++) {
		const typename VA::element_type a = VA::get_element(vA, (i * 2) + ODD);
		const typename VB::element_type b = VB::get_element(vB, (i * 2) + ODD);
		const typename VC::element_type c = VC::get_element(vC, (i * 2) + ODD);
		typename VD::element_type d = op_apply<typename VD::element_type, OP, VA, VB, VC>::apply(a, b, c);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	increment_pc(4);
}

/**
 *	Vector merge instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		LO		Flag: use lower part of element
 **/

template< class VD, class VA, class VB, int LO >
void powerpc_cpu::execute_vector_merge(uint32 opcode)
{
	// ALTIVECPEM Rev. 3, vmrgh{b,h,w}: interleave the original source halves.
	// VD may equal either source, so snapshot both before a high-merge write
	// overwrites an element still needed below. Low forms share this template;
	// their element mapping and all architectural state handling stay unchanged.
	typename VA::type const vA = VA::const_ref(this, opcode);
	typename VB::type const vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	for (int i = 0; i < n_elements; i += 2) {
		VD::set_element(vD, i    , VA::get_element(vA, (i / 2) + LO * (n_elements / 2)));
		VD::set_element(vD, i + 1, VB::get_element(vB, (i / 2) + LO * (n_elements / 2)));
	}

	increment_pc(4);
}

/**
 *	Vector pack/unpack instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		LO		Flag: use lower part of element
 **/

template< class VD, class VA, class VB >
void powerpc_cpu::execute_vector_pack(uint32 opcode)
{
	// VD may alias either input (or both). Snapshot the complete architectural
	// sources before narrowing writes: the first packed half can otherwise
	// overwrite unread VB elements and create both wrong bytes and false SAT.
	// Keep the existing clamp conversions and sticky VSCR[SAT] updates below.
	typename VA::type const vA = VA::const_ref(this, opcode);
	typename VB::type const vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;
	const int n_pivot = n_elements / 2;

	for (int i = 0; i < n_elements; i++) {
		typename VD::element_type d;
		if (i < n_pivot)
			d = VA::get_element(vA, i);
		else
			d = VB::get_element(vB, i - n_pivot);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, i, d);
	}

	increment_pc(4);
}

template< int LO, class VD, class VA >
void powerpc_cpu::execute_vector_unpack(uint32 opcode)
{
	// ALTIVECPEM Rev. 3, vupkhs{b,h}: sign-extend the original high elements.
	// VA here names the operand type for architectural VB. Snapshot it before
	// widening into an aliased VD, which otherwise destroys unread elements.
	// The low-form instantiations retain the same conversion and lane mapping.
	typename VA::type const vA = VA::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	for (int i = 0; i < n_elements; i++)
		VD::set_element(vD, i, VA::get_element(vA, i + LO * n_elements));

	increment_pc(4);
}

void powerpc_cpu::execute_vector_pack_pixel(uint32 opcode)
{
	// ALTIVECPEM Rev. 3 vpkpx packs the original A and B pixels. Take both
	// snapshots before narrowing writes can overwrite unread aliased pixels.
	powerpc_vr const vA = vr(vA_field::extract(opcode));
	powerpc_vr const vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	for (int i = 0; i < 4; i++) {
		const uint32 a = vA.w[i];
		vD.h[ev_mixed::half_element(i)] = ((a >> 9) & 0xfc00) | ((a >> 6) & 0x03e0) | ((a >> 3) & 0x001f);
		const uint32 b = vB.w[i];
		vD.h[ev_mixed::half_element(i + 4)] = ((b >> 9) & 0xfc00) | ((b >> 6) & 0x03e0) | ((b >> 3) & 0x001f);
	}

	increment_pc(4);
}

template< int LO >
void powerpc_cpu::execute_vector_unpack_pixel(uint32 opcode)
{
	// ALTIVECPEM Rev. 3 vupkhpx/vupklpx expand the original B pixels. An
	// aliased word write can clobber the next high halfword before it is read.
	powerpc_vr const vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	for (int i = 0; i < 4; i++) {
		const uint32 h = vB.h[ev_mixed::half_element(i + LO * 4)];
		vD.w[i] = (((h & 0x8000) ? 0xff000000 : 0) |
				   ((h & 0x7c00) << 6) |
				   ((h & 0x03e0) << 3) |
				   (h & 0x001f));
	}

	increment_pc(4);
}

/**
 *	Vector shift instructions
 *
 *		SD		Shift direction: left (-1), right (+1)
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		VC		Input operand vector (optional: operand_NONE)
 *		SH		Shift count operand
 **/

template< int SD >
void powerpc_cpu::execute_vector_shift(uint32 opcode)
{
	powerpc_vr const & vA = vr(vA_field::extract(opcode));
	powerpc_vr const & vB = vr(vB_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	// The contents of the low-order three bits of all byte
	// elements in vB must be identical to vB[125-127]; otherwise
	// the value placed into vD is undefined.
	const int sh = vB.b[ev_mixed::byte_element(15)] & 7;
	if (sh == 0) {
		for (int i = 0; i < 4; i++)
			vD.w[i] = vA.w[i];
	}
	else {
		uint32 prev_bits = 0;
		if (SD < 0) {
			for (int i = 3; i >= 0; i--) {
				uint32 next_bits = vA.w[i] >> (32 - sh);
				vD.w[i] = ((vA.w[i] << sh) | prev_bits);
				prev_bits = next_bits;
			}
		}
		else if (SD > 0) {
			for (int i = 0; i < 4; i++) {
				uint32 next_bits = vA.w[i] << (32 - sh);
				vD.w[i] = ((vA.w[i] >> sh) | prev_bits);
				prev_bits = next_bits;
			}
		}
	}

	increment_pc(4);
}

template< int SD, class VD, class VA, class VB, class SH >
void powerpc_cpu::execute_vector_shift_octet(uint32 opcode)
{
	// ALTIVECPEM Rev. 3, vsldoi/vsro: consume the original source bytes.
	// An aliased VD can overwrite unread concatenation bytes or a right-shift
	// predecessor. Snapshot data before writing; retain the existing count latch
	// below. For vslo/vsro, template VB is zero padding, while SH reads real VB.
	typename VA::type const vA = VA::const_ref(this, opcode);
	typename VB::type const vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);

	const int sh = SH::get(this, opcode);
	if (SD < 0) {
		for (int i = 0; i < 16; i++) {
			if (i + sh < 16)
				VD::set_element(vD, i, VA::get_element(vA, i + sh));
			else
				VD::set_element(vD, i, VB::get_element(vB, i - (16 - sh)));
		}
	}
	else if (SD > 0) {
		for (int i = 0; i < 16; i++) {
			if (i < sh)
				VD::set_element(vD, i, VB::get_element(vB, 16 - (i - sh)));
			else
				VD::set_element(vD, i, VA::get_element(vA, i - sh));
		}
	}

	increment_pc(4);
}

/**
 *	Vector splat instructions
 *
 *		OP		Operation to perform on element
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 *		IM		Immediate value to replicate
 **/

template< class OP, class VD, class VB, bool IM >
void powerpc_cpu::execute_vector_splat(uint32 opcode)
{
	typename VD::type & vD = VD::ref(this, opcode);
	const int n_elements = 16 / VD::element_size;

	uint32 value;
	if (IM)
		value = OP::apply(vUIMM_field::extract(opcode));
	else {
		typename VB::type const & vB = VB::const_ref(this, opcode);
		const int n = vUIMM_field::extract(opcode) & (n_elements - 1);
		value = OP::apply(VB::get_element(vB, n));
	}

	for (int i = 0; i < n_elements; i++)
		VD::set_element(vD, i, value);

	increment_pc(4);
}

/**
 *	Vector sum instructions
 *
 *		SZ		Size of destination vector elements
 *		VD		Output operand vector
 *		VA		Input operand vector
 *		VB		Input operand vector (optional: operand_NONE)
 **/

template< int SZ, class VD, class VA, class VB >
void powerpc_cpu::execute_vector_sum(uint32 opcode)
{
	typename VA::type const & vA = VA::const_ref(this, opcode);
	typename VB::type const & vB = VB::const_ref(this, opcode);
	typename VD::type & vD = VD::ref(this, opcode);
	typename VD::element_type d;
	
	switch (SZ) {
	case 1: // vsum
		d = VB::get_element(vB, 3);
		for (int j = 0; j < 4; j++)
			d += VA::get_element(vA, j);
		if (VD::saturate(d))
			vscr().set_sat(1);
		VD::set_element(vD, 0, 0);
		VD::set_element(vD, 1, 0);
		VD::set_element(vD, 2, 0);
		VD::set_element(vD, 3, d);
		break;

	case 2: // vsum2
		for (int i = 0; i < 4; i += 2) {
			d = VB::get_element(vB, i + 1);
			for (int j = 0; j < 2; j++)
				d += VA::get_element(vA, i + j);
			if (VD::saturate(d))
				vscr().set_sat(1);
			VD::set_element(vD, i + 0, 0);
			VD::set_element(vD, i + 1, d);
		}
		break;

	case 4: // vsum4
		for (int i = 0; i < 4; i += 1) {
			d = VB::get_element(vB, i);
			const int n_elements = 4 / VA::element_size;
			for (int j = 0; j < n_elements; j++)
				d += VA::get_element(vA, i * n_elements + j);
			if (VD::saturate(d))
				vscr().set_sat(1);
			VD::set_element(vD, i, d);
		}
		break;
	}

	increment_pc(4);
}

/**
 *		Misc vector instructions
 **/

void powerpc_cpu::execute_vector_permute(uint32 opcode)
{
	// ALTIVECPEM Rev. 3, vperm: select from original A||B with original C.
	// Every operand equality is legal. Preserve complete inputs before VD
	// writes can replace table bytes needed by later selectors. Only input
	// lifetime changes here; keep the selector mask and ev_mixed lane mapping.
	powerpc_vr const vA = vr(vA_field::extract(opcode));
	powerpc_vr const vB = vr(vB_field::extract(opcode));
	powerpc_vr const vC = vr(vC_field::extract(opcode));
	powerpc_vr & vD = vr(vD_field::extract(opcode));

	for (int i = 0; i < 16; i++) {
		const int ei = ev_mixed::byte_element(i);
		const int n  = vC.b[ei] & 0x1f;
		const int en = ev_mixed::byte_element(n & 0xf);
		vD.b[ei] = (n & 0x10) ? vB.b[en] : vA.b[en];
	}

	increment_pc(4);
}

void powerpc_cpu::execute_mfvscr(uint32 opcode)
{
	const int vD = vD_field::extract(opcode);
	vr(vD).w[0] = 0;
	vr(vD).w[1] = 0;
	vr(vD).w[2] = 0;
	vr(vD).w[3] = vscr().get();
	increment_pc(4);
}

void powerpc_cpu::execute_mtvscr(uint32 opcode)
{
	const int vB = vB_field::extract(opcode);
	vscr().set(vr(vB).w[3]);
	increment_pc(4);
}

#ifdef SHEEPSHAVER
/* #334: exchange the live registers with `bank`, so that two guest CPUs can take turns in this
 * one CPU object. A bank is a whole powerpc_registers, which is why the JIT-addressed prefix
 * must not depend on KPX_MAX_CPUS.
 *
 * Call it from a turn hook (check_spcflags, a block boundary) or while execute() is not
 * running. It refuses, and changes nothing, when the state is not only in the registers:
 *   - a nested execute(): host C++ frames below it hold this CPU's values;
 *   - an EXEC_RETURN or TERMINAL_UNWIND request: the running CPU raised it, and the other one
 *     would return in its place;
 *   - a pending exact-MSR interrupt poll, which belongs to the running CPU.
 * The caller tries again at a later boundary.
 *
 * What moves: every register except spcflags (host threads set those bits on this object) and
 * the return-address ring (host addresses; emptied). What must not survive: the reservation,
 * because the other CPU is about to store without anything snooping it, and every cached
 * translation, because the caches are not tagged by CPU. Compiled code is kept: it is keyed by
 * address and mode, and both CPUs run the same RAM.
 *
 * Not covered: interrupts, the timebase and decrementer, per-CPU devices, and a processor
 * number for the second CPU. The BAT shadow arena (ns_m18_bat_arena_notify_bat) is not remapped
 * either, so banks with different BATs are right only where accesses are translated (XLATE), not
 * where compiled code reads the arena directly. No guest runs two CPUs with this. */
bool powerpc_cpu::swap_register_bank(powerpc_registers *bank, bool flush_translations)
{
	typedef powerpc_registers R;
	if (!bank || execute_depth > 1 || wp3_exact_msr_poll_pending ||
	    (regs().spcflags.get() & (SPCFLAG_CPU_EXEC_RETURN | SPCFLAG_CPU_TERMINAL_UNWIND)) != 0)
		return false;

	/* The three ranges plus the two exceptions are the whole struct, so a register added
	 * anywhere moves with the bank. */
	static_assert(offsetof(R, reserve_valid) == offsetof(R, spcflags) + sizeof(R::spcflags),
	              "a register next to spcflags would not be swapped");
	static_assert(offsetof(R, thrm1) == offsetof(R, ras_ring) + sizeof(R::ras_ring),
	              "a register after ras_ring would not be swapped");
	static_assert(offsetof(R, ras_ring) == offsetof(R, ras_top) + sizeof(R::ras_top),
	              "a register between ras_top and ras_ring would not be swapped");
	R &r = regs();
	auto exchange = [&](size_t from, size_t to) {
		std::swap_ranges((uint8 *)&r + from, (uint8 *)&r + to, (uint8 *)bank + from);
	};
	exchange(0, offsetof(R, spcflags));
	exchange(offsetof(R, reserve_valid), offsetof(R, ras_top));
	exchange(offsetof(R, thrm1), sizeof(R));
	r.ras_top = 0;
	r.reserve_valid = 0;

	/* The live MMU keeps its own copy of these registers. Same condition as execute_mtsr. */
	if (PagedMmuEnabled() || ns_core99_native_engine_active() ||
	    newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
	    newsheep::nkdr::internal::guest_isi_live_route_requested() ||
	    ns_xlate_requested) {
		for (uint32_t i = 0; i < 16u; ++i)
			pml_live_notify_sr(i, r.sr[i]);
		for (uint32_t i = 0; i < 16u; ++i)
			pml_live_notify_bat(528u + i, r.bat[i]);
		pml_live_notify_sdr1(r.sdr1);
	}
	set_msr_architectural(r.msr, "swap_register_bank");

	/* ns_xlate_flush re-checks the compiled arena alias unless told that only segment
	 * registers changed. The re-check waits for an IR=1 dispatch and sends every exit through
	 * C until then, so ask for it only when a BAT or SDR1 really differs. */
	if (flush_translations) {
		const bool only_segments = r.sdr1 == bank->sdr1 &&
			memcmp(r.bat, bank->bat, sizeof r.bat) == 0;
		ns_xlate_flush(only_segments ? "mtsr" : "bank-swap");
	}
	return true;
}
#endif

/**
 *		Explicit template instantiations
 **/

#include "ppc-execute-impl.cpp"
