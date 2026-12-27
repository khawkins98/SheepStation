/*
 *  ppc-cpu.cpp - PowerPC CPU definition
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
/* #2927 WP5 C1: this file owns g_dispatch_observe_mask (ns_dispatch_observe.h). */
#define NS_DISPATCH_OBSERVE_OWNER 1
#include "ns_copy_call_observer.h"
#include "ns_copy_call_counters.h"
#include "guest_data_mmu_live.hpp"
#include "ns_copy_call_window_model.h"
#include "rom_identity_digest.hpp"
#include <stdlib.h>
#include <assert.h>
#include <string>
#include "mem_scan_safe.h"
#include "runtime_pc_probe.h"
#include "ns_cpu_state_snapshot.h"
#include "../../../../guest_ptr_bounds.h"  /* #1179: guest_ptr_ok/guest_range_ok floor the RAMBase==0 null gap */
#include "host_page_prot.h"  /* NS_SEED_MEM: make write-protected ROM pages writable */
#include "vm_alloc.h"
#include "cpu/vm.hpp"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/cpu_boot_state.hpp"
extern CpuBootState g_cpu_boot_state;
#include "cpu/ppc/ppc-instructions.hpp"
#include "ns_wp3_bridge.h"
#include "ns_altivec_fallback_census.h"
#include "ns_jit_exit_census.h"
#ifdef __APPLE__
#include <libproc.h>
#include <dlfcn.h>
#endif
#ifdef SHEEPSHAVER
#include "process_census_entry_diag.h"
#include "machine_profile.h"   /* M3a Task 4: newworld gate in check_spcflags */
#include "vm_sleep.h"
#include "cpu_mmu_snapshot.h"
#include "pseudo_kernel.h"     /* #2847 PK-0 block hook */
#include "ns_chrp_transition_receipt.h"
#include "ns_chrp_transition_observer.h"
#include "trampoline_loader.h"
#include "exc_core.h"          /* M8 Task A: deferred-EE-edge latch (rfi-atomicity emulation) */
#include "ns_contract_tripwire.h" /* #2927 WP2: NS_CONTRACT_TRIPWIRE counters */
#include "exc_entry_plan.h"
#include "ns_exc_ring_hook.h"   /* NS_EXC_RING vector hints (default off) */
#include "guest_vec_route.h"   /* foreign realm physical vectors (ns_guest_vec) */
#include "wp4_ext_trial.h"
#include "ns_wp3.h"
extern uint32 PVR; // Actual model returned by mfspr PVR (main_unix.cpp).
extern "C" int ns_ui_snapshot_mailbox_pending(void);
extern "C" void ns_ui_snapshot_mailbox_service(void);
extern "C" uint32_t ns_xlate_hle_scope_enter(uint32_t trapping_msr);
extern "C" void ns_xlate_hle_scope_leave(uint32_t token);
#include "../../../opcode_test_authority.h"
#include "../../../guest_data_mmu_live_platform.h"
#include "nvram_native_wire.h"
#include "mmio_bus.h"          /* M6a Wave 1: MMIO region counters on the heartbeat */
#include "dev_via6522.h"       /* M6a Wave 2 #4: top-2 VIA read registers on the heartbeat */
#include "dev_openpic.h"       /* Wave-2 W2-3: pic= brief on the heartbeat (registered instance) */
#include "ns_wp3_line_witness.h"
#include "ns_xlate_fetch_memo.h"
#include "ns_wp4_program_exc.h"   /* #3117: armed causes can move PC mid-block */
#include "ns_wp3.h"
#include "virt_clock.h"       /* passive async-delivery DEC pending predicate */
#include "nk_checkpoint.h"     /* NS_M18 S1: snapshot/restore guest state at the NK-bringup PC */
#include "ns_interp_window.h"  /* investigation-tooling item 1: JIT->interp record-window switch (#201) */
#include "ns_bootstate.h"      /* #201-class detector: boot-state differential capture */
#include "ns_boot_phase.h"     /* #536: gated host-monotonic semantic timeline */
#include "rom_patches.h"       /* #373 signature-derived authentic Ticks producer */
#include "nk_dr_boundary_observer.h" /* #1092 fail-closed per-instruction stream */
#include "video.h"             /* read-only host DM provenance for ATI mode census */
#include <atomic>
#include "decode_trace_receipt.h"
#include "jit_invalidation_profile.h" /* callable #374 invalidation observer state */
#include "ns_fault_handoff_hooks.h" /* #1603 NS_FAULT_HANDOFF_RING hooks (default OFF): one byte test per interpreted insn / ijit dispatch */
#include "vm_shadow_map.h" /* selector-4 shadow publication + deferred JIT flush */
/*
 * CPU duty-cycle pacer and masked-DEC hang watchdog (cpu_pace.h, classic_watch.h).
 * Adapted from Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * include/cpu_pace.h, include/classic_watch.h, src/firmware.c, GPL-2.0-or-later):
 *   - 4 ms duty-cycle slice with clamped late-wakeup / catch-up credit,
 *     zero-cost 100% bypass, reset on guest idle, and unscaled TB/DEC;
 *   - >=250 ms masked-DEC sampler (dec_pending && !MSR[EE]) with >1 s sleep-gap
 *     reset and 10 s sustained trigger + auto-clear on recovery.
 */
#include <pthread.h>
#include <time.h>
#include "boot_ladder_state.h" /* read-only 68k low-memory sequence landmarks */
#include "ns_m18_bomb_frame.h" /* vector-4 frame, independent of SysError sampling */
struct M68kRegisters;
#include "emul_op.h" /* authenticated live ptch/420 range-adapter opcode */

bool PagedMmuEnabled(void);



/* Always-on trace record counter (investigation-tooling item 1). Advances at EXACTLY
 * the points jit_ring_idx does (jit_ring_record + ppc_jit_ring_record_emulop, BEFORE the
 * ring-allocation guard) so it equals the `rec#` the [WATCH]/[FREE-TRIG]/accl probes
 * print when NS_JIT_TRACE_RING=1, but keeps counting even with the ring off. Read by the
 * NS_M18_INTERP_WINDOW dispatch hook to trigger the fast-forward -> interpret switch. */
extern uint64_t g_ns_recno;
#include "nk_kdp.h"            /* NS_M18 S2: ns_m18_light_early_armed/redirect (LIGHT first-launch) */
#include "paged_mmu.h"         /* NS_M18 S1 T2: live paged-MMU phys-reader install (gated) */
#include "paged_mmu_live.h"    /* NS_M18 S1 T4a: pre-create the consult singleton at gate-on */
#include "vm_page_census.h"    /* #1151 FABLE-D: live wiring for the guest page-table census */
#include "vm_selector_census.h" /* #1300: per-selector counts at the arena $FE06 bridge */
#include "vm_walk_segments.h"   /* #1300: run-length shape of a selector's a0 stream */
#include "vm_return_values.h"   /* #1300: what those calls ANSWER, at the return point */
#include "vm_postret_trail.h"   /* #1300: what the guest DOES with the answer, after it */
#include "ns_exit_dumps.h"      /* NS_EXIT_DUMP: named, rescued end-of-run dumps */
#include "host_mapping_probe.h" /* #2588: exit dumps probe a host page before following a guest link */
#include "ns_instrument_guard.h" /* #1151: Coverage/Control guards for the census TOUCH arm */
#include "ns_arena_work.h"        /* #1166: guest-work counter live in the ARENA lane */
#include "ns_detlog.h"            /* #1938 Stage A: NS_DETLOG determinism event log */
#include "ns_virt_tick.h"         /* #1950 NS_VIRT_TICK=icount: CPU-thread 60 Hz tick */
#include "ns_icount.h"            /* #1951 NS_ICOUNT_EXACT: exact per-lane instruction count */
#include "wp4_dec_frame.h"
#include "ns_dispatch_observe.h"  /* #2927 WP5 C1: dispatch observer mask */
#include "wp4_program_witness.h"
#include "ns_ilk_verify.h"        /* #3218 review: RAM-target stub shadow verify (default off) */
extern "C" void ns_exc_rate_sample(void);   /* main_unix.cpp, #3218 review (NS_EXC_RATE_SAMPLE) */
#include "ns_jit_flush_latch.h"   /* #2967: deferred JIT flush requests */
#include "ns_jit_flush_gap.h"     /* #2967: NS_JIT_FLUSH_GAP_CENSUS (default off) */
#include "ns_fp_tbstore_watch.h"      /* #1937/#1959 NS_FP_TBSTORE_WATCH: do_interpret lane tag + T2 */
/* ppc-jit.cpp's ppc_jit_aarch64_virt_tick_crossed() sets this bit by number because the
 * enum is not visible there. */
static_assert(SPCFLAG_CPU_VIRT_TICK == (1u << 7), "JIT virt-tick helper hard-codes bit 7");
#include "guest_clock.h"          /* #1981 NS_GUEST_CLOCK=cpu: paced guest clock checkpoint */
/* ppc-jit.cpp's entry poll tests this bit by number (TBNZ #8) for the same reason. */
static_assert(SPCFLAG_CPU_CLOCK_CHECKPOINT == (1u << 8), "JIT clock-checkpoint poll hard-codes bit 8");
#include "ns_virt_events.h"       /* #1999/#2000 NS_VIRT_EVENTS=cpu: host-event ring drain */
/* ppc-jit.cpp's entry poll tests this bit by number (TBNZ #9) for the same reason. */
static_assert(SPCFLAG_CPU_VIRT_EVENTS == (1u << 9), "JIT virt-events poll hard-codes bit 9");
#ifdef SHEEPSHAVER
extern volatile uint32 InterruptFlags;  /* main.h; read by the NS_DETLOG IRQ_POLL record */
#endif
#include "ns_dwell_work.h"        /* #1166: guest work INSIDE the unmask dwell */
#include "ns_vector_hist.h"       /* #1166: WHICH interrupt we service in that dwell */
#include "ns_vm_cs_bracket.h"     /* #1166: final unmatched VM-CS generation */
#include "ns_post_sweep_caller.h" /* #1166: completed selector-13 external caller */
#include "ns_selector12_normalize.h" /* #1166: selector-12 range normalization */
#include "nk_integrity_observer.h" /* #1166: exact v02.27 NK dispatch integrity */
#include "ijit_68k_owner_runtime.h" /* #1166: Apple-IJIT construction calibration */
#include "../../../guest_data_mmu_live_platform.h" /* private live data-MMU CPU authority */
extern "C" void ns_nk_copy_entry_audit_init();
extern "C" void ns_nk_copy_entry_audit(powerpc_registers *, uint32);
#include "../../../guest_dsi_live.h" /* #1061: default-off precise scalar DSI dispatch */
#include "../../../guest_isi_live.h" /* #1070: default-off canonical one-step fetch */
#include "../../../guest_instruction_jit_live.h" /* #1071: sealed uncached A64 fetch */
#include "thunks.h"            /* NS_M18 #101 NR-PREPARE: SheepVar32 sentinel for nested PPC execute */
#include "ns_nk_copy_access.h" /* #1170 Task-1: fault-chain custody (default-OFF NS_M18_NK_COPY_ACCESS) */
#else
#include "basic-kernel.hpp"
#endif

#if PPC_ENABLE_JIT
#include "cpu/jit/dyngen-exec.h"
#endif

#if ENABLE_MON
#include "mon.h"
#include "mon_disass.h"
#endif

#define DEBUG 0
#include "debug.h"

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
#include "cpu/jit/aarch64/ppc-jit.h"
#include "cpu/ppc/ppc-cpu-observers.hpp"
extern uint32 BootGlobsAddr;
extern "C" void ns_dispatch_observe_arm(uint64_t bits);

#include <cstddef>
#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>
#include "ns_m18_address_records.h"
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/mach.h>
#else
#include <time.h>
#endif

/* M6a Wave 1 telemetry (M6A-DR-HANDOFF-ANALYSIS.md §5.5a / [PROBE-5]): MMIO
 * region read counters on the heartbeat.  SIGTERM/alarm boot-killers skip the
 * atexit MMIO stats dump (verified), so the per-region counts ride the periodic
 * [HB] line instead — same NULL-suffix idiom as exc= (newworld-gated by the
 * caller; paravirtual heartbeat lines stay byte-identical).  Appends
 * " mmio=S:<scc reads>/V:<via reads>" to buf; no-op when the bus is inactive. */
void hb_append_mmio_suffix(char *buf, size_t buflen)
{
	if (!mmio_bus_active)
		return;
	char nm[32]; uint32_t base, size; MMIORegionStats st;
	uint64_t scc_reads = 0, via_reads = 0;
	bool found = false;
	for (int i = 0; MMIOBusGetStats(i, nm, &base, &size, &st); i++) {
		if (strcmp(nm, "scc8530") == 0) { scc_reads = st.reads; found = true; }
		else if (strcmp(nm, "via6522") == 0) { via_reads = st.reads; found = true; }
	}
	if (!found)
		return;
	size_t n = strlen(buf);
	if (n < buflen)
		snprintf(buf + n, buflen - n, " mmio=S:%llu/V:%llu",
		         (unsigned long long)scc_reads, (unsigned long long)via_reads);
	/* M6a Wave 2 #4: WHICH VIA registers a poll loop hammers — top-2 histogram
	 * entries, e.g. " mmio=S:0/V:8123456(IFR=8000000,T2CL=123456)". Unlocked
	 * counter loads (single-copy-atomic on AArch64; see dev_via6522.h note).
	 * Alarm-killed boots skip the atexit [VIA] reads dump, so this rides the
	 * periodic [HB] line instead. Empty when no VIA reads happened. */
	if (via_reads) {
		n = strlen(buf);
		if (n < buflen)
			VIAFormatTopReads(buf + n, buflen - n);
	}
}

/* #2604 Ticks liveness on the heartbeat (contract and limits: ns_tick_live.h).  Appends
 * " ticks=<[0x16a]>(+<delta>) tkw=+<tick-thread wakes> own=<host|guest>" and, only when
 * $16a did not move while this engine retired blocks, " [SUSPECT: Ticks frozen ...]".
 * Runs on the CPU thread so it stays live when the tick thread is the thing that stopped.
 * `blocks` is the same engine counter the [HB] line prints; under VM-on the legacy counter
 * can stop while arena lanes run (lane-visibility.json), and then a frozen clock reads as
 * "CPU still" (not judged) -- a conservative miss, never a false FROZEN.  Newworld-only,
 * like the rest of the suffix, so paravirtual heartbeat lines stay byte-identical. */
void hb_append_tick_live(ns_tick_live::Monitor *m, uint64_t blocks,
                                char *buf, size_t buflen)
{
	ns_tick_live::Sample s;
	int owner = 0, inhibited = 0;
	SheepTickLiveSample(&s.ticks, &s.wakes, &s.bumps, &owner, &inhibited);
	s.cpu_blocks = blocks;
	s.owner_guest = owner != 0;
	s.inhibited = inhibited != 0;
	m->observe(s, buf, buflen);
}

// B1 execution-weighted profiler: per-PC block execution counts.
// Lightweight: one hash-map increment per block dispatch. Guarded by
// NS_JIT_PROFILE=1 env var to avoid any overhead when not profiling.

/* #499 scored-phase CPU-side attribution. Keep measured paths allocation-free:
 * unordered_map would add the allocator/hash cost we are trying to measure.
 * Fixed open-addressed tables publish overflow, making saturation disqualify
 * an artifact instead of silently under-counting it. */
struct jit_phase_cpu_entry {
	uint32_t pc, opcode, depth, words_captured;
	bool words_truncated;
	uint64_t count;
	uint32_t words[JIT_PHASE_CAPTURE_WORDS];
};
struct jit_phase_inline_slot { uint64_t key, count; bool occupied; };
struct jit_phase_uncached_slot {
	uint32_t pc, opcode, depth;
	bool occupied;
	uint64_t count;
};
struct jit_phase_invalidation_entry {
	uint32_t source_pc, start, end, source_kind;
	uint64_t count, requested_bytes, chain_sites_scanned, blocks_scanned;
	uint64_t chains_reverted, blocks_invalidated, write_windows, flushed_bytes;
	uint64_t patch_pages, patch_page_runs, projected_page_flush_bytes;
	uint64_t owner_live_reverted, owner_stale_reverted;
	uint64_t owner_live_at_patch_reverted, owner_stale_at_patch_reverted;
};
struct jit_phase_invalidation_slot {
	jit_phase_invalidation_entry value;
	bool occupied;
};
struct jit_phase_cpu_snapshot {
	uint64_t inline_total, interpreter_blocks, uncached_instructions;
	uint64_t jit_to_interpreter, interpreter_to_jit;
	uint64_t inline_overflow, interpreter_overflow, uncached_overflow;
	uint64_t invalidation_total, invalidation_bytes, invalidation_no_jit_effect;
	uint64_t invalidation_chain_sites_scanned, invalidation_blocks_scanned;
	uint64_t invalidation_chains_reverted, invalidation_blocks_invalidated;
	uint64_t invalidation_write_windows, invalidation_flushed_bytes;
	uint64_t invalidation_patch_pages, invalidation_patch_page_runs;
	uint64_t invalidation_projected_page_flush_bytes;
	uint64_t invalidation_owner_live_reverted, invalidation_owner_stale_reverted;
	uint64_t invalidation_owner_live_at_patch_reverted;
	uint64_t invalidation_owner_stale_at_patch_reverted;
	uint64_t owner_patch_attempts_live, owner_patch_attempts_stale;
	uint64_t owner_patches_live, owner_patches_stale, owner_patches_stale_skipped;
	uint64_t owner_sites_stale_recycled, owner_sites_reused;
	uint32_t owner_registered_live_at_stop, owner_registered_stale_at_stop;
	uint32_t owner_patched_live_at_stop, owner_patched_stale_at_stop;
	uint64_t invalidation_overflow;
	std::vector<jit_phase_cpu_entry> inline_top, interpreter_top, uncached_top;
	std::vector<jit_phase_invalidation_entry> invalidation_top;
};
bool jit_phase_cpu_active = false;
static jit_phase_inline_slot jit_phase_inline[JIT_PHASE_INLINE_SLOTS];
jit_phase_interp_slot jit_phase_interpreter[JIT_PHASE_INTERP_SLOTS];
static jit_phase_uncached_slot jit_phase_uncached[JIT_PHASE_UNCACHED_SLOTS];
static jit_phase_invalidation_slot jit_phase_invalidation[JIT_PHASE_INVALIDATION_SLOTS];
uint64_t jit_phase_inline_total, jit_phase_interpreter_total;
uint64_t jit_phase_uncached_total, jit_phase_jit_to_interpreter;
uint64_t jit_phase_interpreter_to_jit, jit_phase_inline_overflow;
uint64_t jit_phase_interpreter_overflow, jit_phase_uncached_overflow;
static uint64_t jit_phase_invalidation_total, jit_phase_invalidation_bytes;
static uint64_t jit_phase_invalidation_no_jit_effect;
static uint64_t jit_phase_invalidation_chain_sites_scanned;
static uint64_t jit_phase_invalidation_blocks_scanned;
static uint64_t jit_phase_invalidation_chains_reverted;
static uint64_t jit_phase_invalidation_blocks_invalidated;
static uint64_t jit_phase_invalidation_write_windows;
static uint64_t jit_phase_invalidation_flushed_bytes;
static uint64_t jit_phase_invalidation_patch_pages;
static uint64_t jit_phase_invalidation_patch_page_runs;
static uint64_t jit_phase_invalidation_projected_page_flush_bytes;
static uint64_t jit_phase_invalidation_owner_live_reverted;
static uint64_t jit_phase_invalidation_owner_stale_reverted;
static uint64_t jit_phase_invalidation_owner_live_at_patch_reverted;
static uint64_t jit_phase_invalidation_owner_stale_at_patch_reverted;
static uint64_t jit_phase_invalidation_overflow;
static ppc_jit_chain_owner_stats jit_phase_chain_owner_start;
static std::mutex jit_phase_cpu_snapshot_mutex;
static jit_phase_cpu_snapshot jit_phase_cpu_frozen;


void jit_phase_record_inline(uint32_t pc, uint32_t opcode)
{
	const uint64_t key = ((uint64_t)pc << 32) | opcode;
	uint32_t slot = jit_phase_hash(key) & (JIT_PHASE_INLINE_SLOTS - 1);
	for (unsigned probe = 0; probe < JIT_PHASE_INLINE_SLOTS; probe++) {
		jit_phase_inline_slot& s = jit_phase_inline[slot];
		if (!s.occupied) { s.key = key; s.count = 1; s.occupied = true; return; }
		if (s.key == key) { s.count++; return; }
		slot = (slot + 1) & (JIT_PHASE_INLINE_SLOTS - 1);
	}
	jit_phase_inline_overflow++;
}


void jit_phase_record_uncached(uint32_t pc, uint32_t opcode, uint32_t depth)
{
	const uint64_t key = ((uint64_t)pc << 32) ^ opcode ^ ((uint64_t)depth << 24);
	uint32_t slot = jit_phase_hash(key) & (JIT_PHASE_UNCACHED_SLOTS - 1);
	for (unsigned probe = 0; probe < JIT_PHASE_UNCACHED_SLOTS; probe++) {
		jit_phase_uncached_slot& s = jit_phase_uncached[slot];
		if (!s.occupied) { s.pc = pc; s.opcode = opcode; s.depth = depth;
			s.count = 1; s.occupied = true; return; }
		if (s.pc == pc && s.opcode == opcode && s.depth == depth) { s.count++; return; }
		slot = (slot + 1) & (JIT_PHASE_UNCACHED_SLOTS - 1);
	}
	jit_phase_uncached_overflow++;
}

void jit_phase_record_invalidation(uint32_t source_pc, uint32_t source_kind,
	uintptr start_value, uintptr end_value, const ppc_jit_invalidation_effect& effect)
{
	if (!jit_phase_cpu_active || end_value <= start_value) return;
	const uint32_t start = (uint32_t)start_value;
	const uint32_t end = (uint32_t)end_value;
	const uint64_t requested_bytes = (uint64_t)end_value - (uint64_t)start_value;
	jit_phase_invalidation_total++;
	jit_phase_invalidation_bytes += requested_bytes;
	jit_phase_invalidation_chain_sites_scanned += effect.chain_sites_scanned;
	jit_phase_invalidation_blocks_scanned += effect.blocks_scanned;
	jit_phase_invalidation_chains_reverted += effect.chains_reverted;
	jit_phase_invalidation_blocks_invalidated += effect.blocks_invalidated;
	jit_phase_invalidation_write_windows += effect.write_windows;
	jit_phase_invalidation_flushed_bytes += effect.flushed_bytes;
	jit_phase_invalidation_patch_pages += effect.patch_pages;
	jit_phase_invalidation_patch_page_runs += effect.patch_page_runs;
	jit_phase_invalidation_projected_page_flush_bytes += effect.projected_page_flush_bytes;
	jit_phase_invalidation_owner_live_reverted += effect.owner_live_reverted;
	jit_phase_invalidation_owner_stale_reverted += effect.owner_stale_reverted;
	jit_phase_invalidation_owner_live_at_patch_reverted += effect.owner_live_at_patch_reverted;
	jit_phase_invalidation_owner_stale_at_patch_reverted += effect.owner_stale_at_patch_reverted;
	if (effect.chains_reverted == 0 && effect.blocks_invalidated == 0)
		jit_phase_invalidation_no_jit_effect++;

	uint64_t key = ((uint64_t)source_pc << 32) ^ start;
	key ^= ((uint64_t)end << 1) ^ ((uint64_t)source_kind << 56);
	uint32_t slot = jit_phase_hash(key) & (JIT_PHASE_INVALIDATION_SLOTS - 1);
	for (unsigned probe = 0; probe < JIT_PHASE_INVALIDATION_SLOTS; probe++) {
		jit_phase_invalidation_slot& s = jit_phase_invalidation[slot];
		if (!s.occupied) {
			s.occupied = true;
			s.value = {};
			s.value.source_pc = source_pc;
			s.value.start = start;
			s.value.end = end;
			s.value.source_kind = source_kind;
		}
		jit_phase_invalidation_entry& v = s.value;
		if (v.source_pc == source_pc && v.start == start && v.end == end &&
		    v.source_kind == source_kind) {
			v.count++;
			v.requested_bytes += requested_bytes;
			v.chain_sites_scanned += effect.chain_sites_scanned;
			v.blocks_scanned += effect.blocks_scanned;
			v.chains_reverted += effect.chains_reverted;
			v.blocks_invalidated += effect.blocks_invalidated;
			v.write_windows += effect.write_windows;
			v.flushed_bytes += effect.flushed_bytes;
			v.patch_pages += effect.patch_pages;
			v.patch_page_runs += effect.patch_page_runs;
			v.projected_page_flush_bytes += effect.projected_page_flush_bytes;
			v.owner_live_reverted += effect.owner_live_reverted;
			v.owner_stale_reverted += effect.owner_stale_reverted;
			v.owner_live_at_patch_reverted += effect.owner_live_at_patch_reverted;
			v.owner_stale_at_patch_reverted += effect.owner_stale_at_patch_reverted;
			return;
		}
		slot = (slot + 1) & (JIT_PHASE_INVALIDATION_SLOTS - 1);
	}
	jit_phase_invalidation_overflow++;
}

static void jit_phase_sort_top(std::vector<jit_phase_cpu_entry>& result)
{
	std::sort(result.begin(), result.end(), [](const jit_phase_cpu_entry& a,
	                                           const jit_phase_cpu_entry& b) {
		return a.count > b.count;
	});
	if (result.size() > 100) result.resize(100);
}

extern "C" void ppc_jit_cpu_profile_phase_start(void)
{
	jit_phase_cpu_active = false;
	memset(jit_phase_inline, 0, sizeof(jit_phase_inline));
	memset(jit_phase_interpreter, 0, sizeof(jit_phase_interpreter));
	memset(jit_phase_uncached, 0, sizeof(jit_phase_uncached));
	memset(jit_phase_invalidation, 0, sizeof(jit_phase_invalidation));
	jit_phase_inline_total = jit_phase_interpreter_total = 0;
	jit_phase_uncached_total = jit_phase_jit_to_interpreter = 0;
	jit_phase_interpreter_to_jit = jit_phase_inline_overflow = 0;
	jit_phase_interpreter_overflow = jit_phase_uncached_overflow = 0;
	jit_phase_invalidation_total = jit_phase_invalidation_bytes = 0;
	jit_phase_invalidation_no_jit_effect = 0;
	jit_phase_invalidation_chain_sites_scanned = 0;
	jit_phase_invalidation_blocks_scanned = 0;
	jit_phase_invalidation_chains_reverted = 0;
	jit_phase_invalidation_blocks_invalidated = 0;
	jit_phase_invalidation_write_windows = 0;
	jit_phase_invalidation_flushed_bytes = 0;
	jit_phase_invalidation_patch_pages = 0;
	jit_phase_invalidation_patch_page_runs = 0;
	jit_phase_invalidation_projected_page_flush_bytes = 0;
	jit_phase_invalidation_owner_live_reverted = 0;
	jit_phase_invalidation_owner_stale_reverted = 0;
	jit_phase_invalidation_owner_live_at_patch_reverted = 0;
	jit_phase_invalidation_owner_stale_at_patch_reverted = 0;
	jit_phase_invalidation_overflow = 0;
	ppc_jit_aarch64_get_chain_owner_stats(&jit_phase_chain_owner_start);
	jit_phase_cpu_active = true;
}

extern "C" void ppc_jit_cpu_profile_phase_stop(void)
{
	jit_phase_cpu_active = false;
	jit_phase_cpu_snapshot next = {};
	next.inline_total = jit_phase_inline_total;
	next.interpreter_blocks = jit_phase_interpreter_total;
	next.uncached_instructions = jit_phase_uncached_total;
	next.jit_to_interpreter = jit_phase_jit_to_interpreter;
	next.interpreter_to_jit = jit_phase_interpreter_to_jit;
	next.inline_overflow = jit_phase_inline_overflow;
	next.interpreter_overflow = jit_phase_interpreter_overflow;
	next.uncached_overflow = jit_phase_uncached_overflow;
	next.invalidation_total = jit_phase_invalidation_total;
	next.invalidation_bytes = jit_phase_invalidation_bytes;
	next.invalidation_no_jit_effect = jit_phase_invalidation_no_jit_effect;
	next.invalidation_chain_sites_scanned = jit_phase_invalidation_chain_sites_scanned;
	next.invalidation_blocks_scanned = jit_phase_invalidation_blocks_scanned;
	next.invalidation_chains_reverted = jit_phase_invalidation_chains_reverted;
	next.invalidation_blocks_invalidated = jit_phase_invalidation_blocks_invalidated;
	next.invalidation_write_windows = jit_phase_invalidation_write_windows;
	next.invalidation_flushed_bytes = jit_phase_invalidation_flushed_bytes;
	next.invalidation_patch_pages = jit_phase_invalidation_patch_pages;
	next.invalidation_patch_page_runs = jit_phase_invalidation_patch_page_runs;
	next.invalidation_projected_page_flush_bytes =
		jit_phase_invalidation_projected_page_flush_bytes;
	next.invalidation_owner_live_reverted = jit_phase_invalidation_owner_live_reverted;
	next.invalidation_owner_stale_reverted = jit_phase_invalidation_owner_stale_reverted;
	next.invalidation_owner_live_at_patch_reverted =
		jit_phase_invalidation_owner_live_at_patch_reverted;
	next.invalidation_owner_stale_at_patch_reverted =
		jit_phase_invalidation_owner_stale_at_patch_reverted;
	ppc_jit_chain_owner_stats owner_now = {};
	ppc_jit_aarch64_get_chain_owner_stats(&owner_now);
	auto owner_delta = [](uint64_t now, uint64_t before) {
		return now >= before ? now - before : 0;
	};
	next.owner_patch_attempts_live = owner_delta(owner_now.patch_attempts_live,
		jit_phase_chain_owner_start.patch_attempts_live);
	next.owner_patch_attempts_stale = owner_delta(owner_now.patch_attempts_stale,
		jit_phase_chain_owner_start.patch_attempts_stale);
	next.owner_patches_live = owner_delta(owner_now.patches_live,
		jit_phase_chain_owner_start.patches_live);
	next.owner_patches_stale = owner_delta(owner_now.patches_stale,
		jit_phase_chain_owner_start.patches_stale);
	next.owner_patches_stale_skipped = owner_delta(owner_now.patches_stale_skipped,
		jit_phase_chain_owner_start.patches_stale_skipped);
	next.owner_sites_stale_recycled = owner_delta(owner_now.sites_stale_recycled,
		jit_phase_chain_owner_start.sites_stale_recycled);
	next.owner_sites_reused = owner_delta(owner_now.sites_reused,
		jit_phase_chain_owner_start.sites_reused);
	next.owner_registered_live_at_stop = owner_now.registered_live;
	next.owner_registered_stale_at_stop = owner_now.registered_stale;
	next.owner_patched_live_at_stop = owner_now.patched_live;
	next.owner_patched_stale_at_stop = owner_now.patched_stale;
	next.invalidation_overflow = jit_phase_invalidation_overflow;
	for (unsigned i = 0; i < JIT_PHASE_INLINE_SLOTS; i++) if (jit_phase_inline[i].occupied)
		next.inline_top.push_back({(uint32_t)(jit_phase_inline[i].key >> 32),
			(uint32_t)jit_phase_inline[i].key, 1, 0, false, jit_phase_inline[i].count, {}});
	for (unsigned i = 0; i < JIT_PHASE_INTERP_SLOTS; i++) if (jit_phase_interpreter[i].occupied) {
		jit_phase_cpu_entry e = {jit_phase_interpreter[i].pc, 0, 1,
			jit_phase_interpreter[i].words_captured, jit_phase_interpreter[i].words_truncated,
			jit_phase_interpreter[i].count, {}};
		memcpy(e.words, jit_phase_interpreter[i].words, sizeof(e.words));
		next.interpreter_top.push_back(e);
	}
	for (unsigned i = 0; i < JIT_PHASE_UNCACHED_SLOTS; i++) if (jit_phase_uncached[i].occupied)
		next.uncached_top.push_back({jit_phase_uncached[i].pc, jit_phase_uncached[i].opcode,
			jit_phase_uncached[i].depth, 1, false, jit_phase_uncached[i].count,
			{jit_phase_uncached[i].opcode}});
	for (unsigned i = 0; i < JIT_PHASE_INVALIDATION_SLOTS; i++)
		if (jit_phase_invalidation[i].occupied)
			next.invalidation_top.push_back(jit_phase_invalidation[i].value);
	jit_phase_sort_top(next.inline_top);
	jit_phase_sort_top(next.interpreter_top);
	jit_phase_sort_top(next.uncached_top);
	std::sort(next.invalidation_top.begin(), next.invalidation_top.end(),
		[](const jit_phase_invalidation_entry& a,
		   const jit_phase_invalidation_entry& b) { return a.count > b.count; });
	if (next.invalidation_top.size() > 40) next.invalidation_top.resize(40);
	std::lock_guard<std::mutex> lock(jit_phase_cpu_snapshot_mutex);
	jit_phase_cpu_frozen = std::move(next);
}

static int jit_phase_json_words(char *buf, int bufsz, int pos,
	                            const jit_phase_cpu_entry& e)
{
	pos += snprintf(buf + pos, bufsz - pos,
		",\"wordsCaptured\":%u,\"wordsTruncated\":%s,\"words\":[",
		e.words_captured, e.words_truncated ? "true" : "false");
	for (unsigned w = 0; w < e.words_captured && pos < bufsz - 32; w++)
		pos += snprintf(buf + pos, bufsz - pos, "%s\"0x%08x\"",
			w ? "," : "", e.words[w]);
	return pos + snprintf(buf + pos, bufsz - pos, "]");
}

extern "C" void ppc_jit_cpu_profile_phase_get_json(char *buf, int bufsz)
{
	jit_phase_cpu_snapshot snap;
	{ std::lock_guard<std::mutex> lock(jit_phase_cpu_snapshot_mutex);
		snap = jit_phase_cpu_frozen; }
	int pos = snprintf(buf, bufsz,
		"{\"coverage\":\"cpu-exact-entry\",\"qualified\":%s,"
		"\"inlineFallbackTotal\":%llu,\"interpreterBlockTotal\":%llu,"
		"\"uncachedInterpreterInsnTotal\":%llu,\"jitToInterpreter\":%llu,"
		"\"interpreterToJit\":%llu,\"overflow\":{\"inline\":%llu,"
		"\"interpreter\":%llu,\"uncached\":%llu,\"invalidation\":%llu},"
		"\"inlineFallbacks\":[",
		(snap.inline_overflow | snap.interpreter_overflow | snap.uncached_overflow |
		 snap.invalidation_overflow) ? "false" : "true",
		(unsigned long long)snap.inline_total, (unsigned long long)snap.interpreter_blocks,
		(unsigned long long)snap.uncached_instructions,
		(unsigned long long)snap.jit_to_interpreter,
		(unsigned long long)snap.interpreter_to_jit,
		(unsigned long long)snap.inline_overflow,
		(unsigned long long)snap.interpreter_overflow,
		(unsigned long long)snap.uncached_overflow,
		(unsigned long long)snap.invalidation_overflow);
	for (size_t i = 0; i < snap.inline_top.size() && pos < bufsz - 200; i++)
		pos += snprintf(buf + pos, bufsz - pos,
			"%s{\"pc\":\"0x%08x\",\"opcode\":\"0x%08x\",\"count\":%llu}",
			i ? "," : "", snap.inline_top[i].pc, snap.inline_top[i].opcode,
			(unsigned long long)snap.inline_top[i].count);
	pos += snprintf(buf + pos, bufsz - pos, "],\"interpreterBlocks\":[");
	for (size_t i = 0; i < snap.interpreter_top.size() && pos < bufsz - 600; i++) {
		const jit_phase_cpu_entry& e = snap.interpreter_top[i];
		pos += snprintf(buf + pos, bufsz - pos,
			"%s{\"pc\":\"0x%08x\",\"count\":%llu", i ? "," : "", e.pc,
			(unsigned long long)e.count);
		pos = jit_phase_json_words(buf, bufsz, pos, e);
		pos += snprintf(buf + pos, bufsz - pos, "}");
	}
	pos += snprintf(buf + pos, bufsz - pos, "],\"uncachedInterpreterInsns\":[");
	for (size_t i = 0; i < snap.uncached_top.size() && pos < bufsz - 220; i++) {
		const jit_phase_cpu_entry& e = snap.uncached_top[i];
		pos += snprintf(buf + pos, bufsz - pos,
			"%s{\"pc\":\"0x%08x\",\"opcode\":\"0x%08x\",\"depth\":%u,"
			"\"count\":%llu}", i ? "," : "", e.pc, e.opcode, e.depth,
			(unsigned long long)e.count);
	}
	pos += snprintf(buf + pos, bufsz - pos,
		"],\"invalidation\":{\"requests\":%llu,\"requestedBytes\":%llu,"
		"\"noJitEffect\":%llu,\"chainSitesScanned\":%llu,\"blocksScanned\":%llu,"
		"\"chainsReverted\":%llu,\"blocksInvalidated\":%llu,"
		"\"writeWindows\":%llu,\"flushedBytes\":%llu,"
		"\"patchPages\":%llu,\"patchPageRuns\":%llu,"
		"\"projectedPageFlushBytes\":%llu,"
		"\"ownerLiveReverted\":%llu,\"ownerStaleReverted\":%llu,"
		"\"ownerLiveAtPatchReverted\":%llu,\"ownerStaleAtPatchReverted\":%llu,"
		"\"ownerPatchAttemptsLive\":%llu,\"ownerPatchAttemptsStale\":%llu,"
		"\"ownerPatchesLive\":%llu,\"ownerPatchesStale\":%llu,"
		"\"ownerPatchesStaleSkipped\":%llu,"
		"\"ownerSitesStaleRecycled\":%llu,\"ownerSitesReused\":%llu,"
		"\"ownerRegisteredLiveAtStop\":%u,\"ownerRegisteredStaleAtStop\":%u,"
		"\"ownerPatchedLiveAtStop\":%u,\"ownerPatchedStaleAtStop\":%u,\"sites\":[",
		(unsigned long long)snap.invalidation_total,
		(unsigned long long)snap.invalidation_bytes,
		(unsigned long long)snap.invalidation_no_jit_effect,
		(unsigned long long)snap.invalidation_chain_sites_scanned,
		(unsigned long long)snap.invalidation_blocks_scanned,
		(unsigned long long)snap.invalidation_chains_reverted,
		(unsigned long long)snap.invalidation_blocks_invalidated,
		(unsigned long long)snap.invalidation_write_windows,
		(unsigned long long)snap.invalidation_flushed_bytes,
		(unsigned long long)snap.invalidation_patch_pages,
		(unsigned long long)snap.invalidation_patch_page_runs,
		(unsigned long long)snap.invalidation_projected_page_flush_bytes,
		(unsigned long long)snap.invalidation_owner_live_reverted,
		(unsigned long long)snap.invalidation_owner_stale_reverted,
		(unsigned long long)snap.invalidation_owner_live_at_patch_reverted,
		(unsigned long long)snap.invalidation_owner_stale_at_patch_reverted,
		(unsigned long long)snap.owner_patch_attempts_live,
		(unsigned long long)snap.owner_patch_attempts_stale,
		(unsigned long long)snap.owner_patches_live,
		(unsigned long long)snap.owner_patches_stale,
		(unsigned long long)snap.owner_patches_stale_skipped,
		(unsigned long long)snap.owner_sites_stale_recycled,
		(unsigned long long)snap.owner_sites_reused,
		snap.owner_registered_live_at_stop,
		snap.owner_registered_stale_at_stop,
		snap.owner_patched_live_at_stop,
		snap.owner_patched_stale_at_stop);
	for (size_t i = 0; i < snap.invalidation_top.size() && pos < bufsz - 400; i++) {
		const jit_phase_invalidation_entry& e = snap.invalidation_top[i];
		const char *kind = e.source_kind == 1 ? "isync" :
		                   e.source_kind == 2 ? "discontiguous-icbi" : "other";
		pos += snprintf(buf + pos, bufsz - pos,
			"%s{\"sourcePc\":\"0x%08x\",\"sourceKind\":\"%s\","
			"\"start\":\"0x%08x\",\"end\":\"0x%08x\",\"count\":%llu,"
			"\"requestedBytes\":%llu,\"chainSitesScanned\":%llu,"
			"\"blocksScanned\":%llu,\"chainsReverted\":%llu,"
			"\"blocksInvalidated\":%llu,\"writeWindows\":%llu,"
			"\"flushedBytes\":%llu,\"patchPages\":%llu,"
			"\"patchPageRuns\":%llu,\"projectedPageFlushBytes\":%llu,"
			"\"ownerLiveReverted\":%llu,\"ownerStaleReverted\":%llu,"
			"\"ownerLiveAtPatchReverted\":%llu,"
			"\"ownerStaleAtPatchReverted\":%llu}",
			i ? "," : "", e.source_pc, kind, e.start, e.end,
			(unsigned long long)e.count, (unsigned long long)e.requested_bytes,
			(unsigned long long)e.chain_sites_scanned,
			(unsigned long long)e.blocks_scanned,
			(unsigned long long)e.chains_reverted,
			(unsigned long long)e.blocks_invalidated,
			(unsigned long long)e.write_windows,
			(unsigned long long)e.flushed_bytes,
			(unsigned long long)e.patch_pages,
			(unsigned long long)e.patch_page_runs,
			(unsigned long long)e.projected_page_flush_bytes,
			(unsigned long long)e.owner_live_reverted,
			(unsigned long long)e.owner_stale_reverted,
			(unsigned long long)e.owner_live_at_patch_reverted,
			(unsigned long long)e.owner_stale_at_patch_reverted);
	}
	if (pos < bufsz) snprintf(buf + pos, bufsz - pos, "]}}");
	else buf[bufsz - 1] = 0;
}


// ---------------------------------------------------------------------------
// NewWorld-boot ADDRESS CODEX symbolization.
//
// addresses.tsv is compiled in from a generated-and-checked include, so app and
// standalone launches do not depend on process CWD. An explicit override is for
// offline diagnostics and fails loudly on any missing or malformed row. This
// address-only API emits only identity-independent names; qualified conflicts
// are ambiguous and a sole ROM-qualified record retains the NULL fallback.
static const char *ns_m18_symbolize(uint32_t addr)
{
	return ns_m18_symbolize_address(addr);
}

// ns_m18_natmem_emu_base: when non-zero (B2 HEAVY path provides the strong
// definition), it is the host base of the arena 68LC040 emulator's private
// 68k low-mem page (NATMEM_EMU). On `main` this WEAK default is 0, so
// ns_m18_guest_host_addr() degenerates to NATMEM-only (a no-op). See
// docs/newworld-boot/ADDRESS-CODEX.md "The two JIT memory bases".
extern "C" __attribute__((weak)) uint64_t ns_m18_natmem_emu_base = 0;

// #50: the EmulOp F-line bridge wrapper (sheepshaver_glue.cpp). Returns 1 if the
// plan-derived arena F-line site was a SheepShaver EMUL_OP / EXEC_RETURN sentinel it
// handled, 0 for a genuine F-line. Called from BOTH engines now: the JIT codegen
// hook (ppc-jit.cpp) for the depth==1 main stream, and the do_interpret loop
// (below) for a host-nested Execute68k at execute_depth==2 (PPC_REENTRANT_JIT==0).
extern "C" int ns_m18_emulop_fline_bridge(void);
extern "C" int ns_m18_emulop_bridge_recipe(uint32_t *, uint32_t *);
uint32_t s_interp_emulop_raise_pc = 0;
uint32_t s_interp_emulop_loop_top_pc = 0;

// #436 v02.13 interrupt-attachment A/B. Harvests natural MotherBoardHAL and
// DriverServices RTOCs and bridges the exact AddBus RegEntryID through guest APIs.
extern "C" void ns_m18_v0213_interrupt_attach(uint32_t block_pc,
	uint32_t block_end);
// #101 FAITHFUL SHIPPED FIX (Operation NewSheep, gated NS_M18_NRLIB_PEF_FINALIZE, default-OFF).
// Completes NameRegistry's CFM connection via the live $AA5A GetSharedLibrary (sel +1). Fires only
// at prepare#2 (0x500dcbb4); gated inside, flip-last. See sheepshaver_glue.cpp.
extern "C" void ns_m18_nrlib_pef_finalize(uint32_t block_pc);

// Gate for the interpreter-path bridge: opt-out NS_M18_NO_EMULOP_BRIDGE (shared
// with the JIT hook's opt-out name), cached once. HEAVY-only at the call site.
bool ns_m18_interp_emulop_bridge_enabled(void) {
	static int s = -1;
	if (__builtin_expect(s < 0, false)) {
		const char *e = getenv("NS_M18_NO_EMULOP_BRIDGE");
		s = (e && *e && *e != '0') ? 0 : 1;
		if (s && !ns_m18_emulop_bridge_recipe(
		        &s_interp_emulop_raise_pc, &s_interp_emulop_loop_top_pc))
			s = 0;
	}
	return s != 0;
}

#include "ns_interp_emulop_depth1.h"

static inline bool ns_m18_interp_emulop_depth1_enabled(void)
{
	return ns_m18_interp_emulop_depth1_resolve(getenv("NS_M18_INTERP_EMULOP_DEPTH1"));
}

bool ns_m18_interp_emulop_admit(int depth, uint32_t r24)
{
	return ns_m18_interp_emulop_depth1_admit_impl(depth, r24,
	                                              ns_m18_interp_emulop_depth1_enabled);
}

// RPC publishes host-only configuration once; only the CPU thread reads guest
// registers. No guest writes or changes to JIT chaining are permitted here.
static RuntimePCProbeRequest s_runtime_pc_request;
static const char *const s_runtime_pc_lane_names[RPC_LANES] = {
	"original-native-entry", "existing-cached-exact-preexec", "uncached-preexec"
};
static std::atomic<bool> s_runtime_pc_observed[RPC_LANES]{};
static std::atomic<uint64_t> s_runtime_pc_lane_hits[RPC_LANES]{};
static std::atomic<uint64_t> s_runtime_pc_hits{0};
static std::atomic<bool> s_runtime_pc_sink_failed{false};

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static void ns_runtime_pc_summary(void)
{
	const uint64_t request = s_runtime_pc_request.snapshot();
	fprintf(stderr, "[RUNTIME-PC-SUM] nonce=%08x pc=%08x matches=%llu cap=16 sink_failed=%d coverage=selected-existing-seams; silence is not absence in other lanes\n",
		(uint32_t)(request >> 32), (uint32_t)request,
		(unsigned long long)s_runtime_pc_hits.load(),
		(int)s_runtime_pc_sink_failed.load());
	for (int lane = 0; lane < RPC_LANES; ++lane)
		fprintf(stderr, "[RUNTIME-PC-LANE-SUM] nonce=%08x lane=%s observed=%d matches=%llu\n",
			(uint32_t)(request >> 32), s_runtime_pc_lane_names[lane],
			(int)s_runtime_pc_observed[lane].load(),
			(unsigned long long)s_runtime_pc_lane_hits[lane].load());
}
#endif

/* WP5 C1: -1 until the latch below resolves; read by ns_dispatch_observe_peek(). */
int s_runtime_pc_enabled_state = -1;
static bool ns_runtime_pc_enabled(void)
{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	static const bool enabled = [] {
		const char *value = getenv("NS_RUNTIME_PC_PROBE");
		const bool on = value && strcmp(value, "1") == 0;
		s_runtime_pc_enabled_state = on ? 1 : 0;
		if (on) {
			atexit(ns_runtime_pc_summary);
			fprintf(stderr, "[RUNTIME-PC] enabled; waiting for one RPC target; no guest-code authentication implied\n");
		}
		return on;
	}();
	return enabled;
#else
	s_runtime_pc_enabled_state = 0;
	return false;
#endif
}

extern "C" int ns_runtime_pc_publish(uint32_t pc, uint32_t nonce)
{
	return (int)s_runtime_pc_request.publish(ns_runtime_pc_enabled(), pc, nonce);
}

void ns_runtime_pc_observe(const powerpc_registers *regs, uint32_t pc,
                                        RuntimePCLane lane)
{
	if (!ns_runtime_pc_enabled()) return;
	const uint64_t request = s_runtime_pc_request.snapshot();
	if (!request) return;
	if (!s_runtime_pc_observed[lane].load(std::memory_order_relaxed)) {
		s_runtime_pc_observed[lane].store(true, std::memory_order_relaxed);
		if (fprintf(stderr, "[RUNTIME-PC-LIVE] nonce=%08x first_pc=%08x lane=%s\n",
			(uint32_t)(request >> 32), pc, s_runtime_pc_lane_names[lane]) < 0)
			s_runtime_pc_sink_failed.store(true);
	}
	if (pc != (uint32_t)request) return;
	s_runtime_pc_lane_hits[lane].fetch_add(1, std::memory_order_relaxed);
	const uint64_t hit = s_runtime_pc_hits.fetch_add(1, std::memory_order_relaxed) + 1;
	if (hit > 16) return;
	/* Capture r0 at the same existing seam as the other registers: a preceding
	 * load may supply a branch flag which a later memory snapshot cannot prove.
	 * This does not extend lane coverage or establish the value's producer. */
	if (fprintf(stderr, "[RUNTIME-PC] nonce=%08x pc=%08x hit=%llu lane=%s r2=%08x r3=%08x r31=%08x r1=%08x lr=%08x r0=%08x\n",
		(uint32_t)(request >> 32), pc, (unsigned long long)hit,
		s_runtime_pc_lane_names[lane],
		(uint32_t)regs->gpr[2], (uint32_t)regs->gpr[3], (uint32_t)regs->gpr[31],
		(uint32_t)regs->gpr[1], (uint32_t)regs->lr, (uint32_t)regs->gpr[0]) < 0 || fflush(stderr) != 0)
		s_runtime_pc_sink_failed.store(true);
}

// NS_PROBE_PC: dump registers/memory at specified guest PCs without recompilation.
// Format: NS_PROBE_PC=0xADDR[@rN=0xVAL|@lr=0xVAL|@always][:field1,field2,...][;0xADDR2...]
// Fields: rN (GPR), lr (LR), cr (CR), xer (XER), bt (bounded PPC stack backchain), [0xADDR] (guest mem 4-byte read),
//   [rN:SIZE] (SIZE bytes from gpr(N)), or omit for full dump.
// [rN:SIZE]: SIZE in hex (0x prefix optional), clamped to 4KB. Output: hex words 4 bytes each, 8 per line.
// Logarithmic sampling: visit 1, 10, 100, 1000, 10000, 100000, ...
// OPTIONAL GATE @rN=0xVAL, @lr=0xVAL, or @always: fire on EVERY matching visit, and on EVERY such
//   match after an optional skip (NS_PROBE_GATE_SKIP) and up to a cap
//   (NS_PROBE_GATE_CAP, default 8) instead of logarithmic thinning. Lets a
//   probe at a hot SHARED address (e.g. an emulator opcode handler / dispatch stub) catch the
//   ONE invocation for a specific 68k PC (gate on r24) or operand among thousands. Built for the
//   HEAVY 68k-emulator CR0 recon (the tst.w/beq word-flag bug): gate the arena PPC blocks on the
//   68k PC in r24 to read the PPC CR the 68k branch will test.

// ns_m18_symbolize_value(): VALUE-symbolize guard (diag-loop-v2 Q1). The plain
// ns_m18_symbolize(0) returns "[0] 68k reset SSP", so symbolizing a register or
// memory *value* (gv/val below) printed a bogus low-mem name for every zero and
// every small integer that happens to collide with a low-mem global address.
// Values below 0x100 are clearly not PC-shaped, so suppress the name there; the
// FIELD ADDRESS (an, an explicit user-requested probe target) is still symbolized
// unconditionally by the callers. Keeps the EA-symbolize path (which legitimately
// names low addresses) untouched.
const char *ns_m18_symbolize_value(uint32_t v)
{
	return (v >= 0x100) ? ns_m18_symbolize(v) : NULL;
}

/* ---- NS_M18_PC_SAMPLE: nested-68k gpr(24) statistical sampler ---------------
 * The JIT (ppc-jit.cpp emit_entry_spcflags_poll) calls ns_m18_pc_sample() at the
 * (decimated) chain-entry spcflags poll — the ONE code path that executes inside
 * CHAINED codegen.execute blocks, where the outer DR-dispatcher block-entry hooks
 * (r24-ring / probe68k / NS_M18_NESTED_TRACE) are structurally blind. We keep a
 * RING of the most-recent samples (so the terminal wedge spin survives no matter
 * how long early boot ran) and dump a symbolized top-N histogram of both the 68k
 * PC (gpr24) and the emulator PPC block PC atexit — pinning the nested spin PC.
 * Default-OFF: when NS_M18_PC_SAMPLE is unset the JIT emits ZERO code (the gate is
 * a compile-time cached bool), so the build is byte-identical. */
extern "C" { uint32_t g_pcs_tick = 0; }       /* free-running entry counter (inc'd inline by the JIT) */
#define NS_PCS_CAP 65536                       /* ring depth (power of 2) */
static uint32_t s_pcs_pc68k[NS_PCS_CAP];
static uint32_t s_pcs_block[NS_PCS_CAP];
static uint64_t s_pcs_widx = 0;

extern "C" void ns_m18_pc_sample(uint32_t pc68k, uint32_t block_pc)
{
	uint32_t i = (uint32_t)(s_pcs_widx & (NS_PCS_CAP - 1));
	s_pcs_pc68k[i] = pc68k;
	s_pcs_block[i] = block_pc;
	s_pcs_widx++;
}

static int ns_pcs_u32_cmp(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	return (x < y) ? -1 : (x > y) ? 1 : 0;
}

/* Histogram one ring column (sort a copy, run-length the runs, print top-N). */
static void ns_pcs_hist(const char *label, const uint32_t *src, uint32_t n)
{
	uint32_t *tmp = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	if (!tmp) return;
	memcpy(tmp, src, (size_t)n * sizeof(uint32_t));
	qsort(tmp, n, sizeof(uint32_t), ns_pcs_u32_cmp);
	struct { uint32_t pc, cnt; } top[24];
	int ntop = 0;
	uint32_t distinct = 0, i = 0;
	while (i < n) {
		uint32_t pc = tmp[i], j = i + 1;
		while (j < n && tmp[j] == pc) j++;
		uint32_t cnt = j - i;
		distinct++;
		if (ntop < 24 || cnt > top[ntop - 1].cnt) {       /* insert into descending top-24 */
			int p = (ntop < 24) ? ntop : 23;
			if (ntop < 24) ntop++;
			while (p > 0 && top[p - 1].cnt < cnt) { top[p] = top[p - 1]; p--; }
			top[p].pc = pc; top[p].cnt = cnt;
		}
		i = j;
	}
	fprintf(stderr, "[PC-SAMPLE] top %s (%u distinct of %u samples):\n", label, distinct, n);
	for (int k = 0; k < ntop; k++) {
		const char *sym = ns_m18_symbolize(top[k].pc);
		fprintf(stderr, "[PC-SAMPLE]   %08x  %8u  (%.1f%%)  %s\n",
		        top[k].pc, top[k].cnt, 100.0 * (double)top[k].cnt / (double)n, sym ? sym : "");
	}
	free(tmp);
}

static int ns_pcs_u64_cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return (x < y) ? -1 : (x > y) ? 1 : 0;
}

/* 64-bit variant for HOST PCs. Coarse classification (busy-vs-park) is left to the
 * reader from the address: a host PC in the JIT code-cache region (logged at startup,
 * ~0x1xxxxxxxx MAP_JIT) or the SheepShaver text = BUSY executing guest/emulator code;
 * a host PC in libsystem_kernel (nanosleep/poll/__psynch) = PARK/idle. */
static void ns_pcs_hist64(const char *label, const uint64_t *src, uint32_t n)
{
	uint64_t *tmp = (uint64_t *)malloc((size_t)n * sizeof(uint64_t));
	if (!tmp) return;
	memcpy(tmp, src, (size_t)n * sizeof(uint64_t));
	qsort(tmp, n, sizeof(uint64_t), ns_pcs_u64_cmp);
	struct { uint64_t pc; uint32_t cnt; } top[24];
	int ntop = 0;
	uint32_t distinct = 0, i = 0;
	while (i < n) {
		uint64_t pc = tmp[i]; uint32_t j = i + 1;
		while (j < n && tmp[j] == pc) j++;
		uint32_t cnt = j - i;
		distinct++;
		if (ntop < 24 || cnt > top[ntop - 1].cnt) {
			int p = (ntop < 24) ? ntop : 23;
			if (ntop < 24) ntop++;
			while (p > 0 && top[p - 1].cnt < cnt) { top[p] = top[p - 1]; p--; }
			top[p].pc = pc; top[p].cnt = cnt;
		}
		i = j;
	}
	fprintf(stderr, "[PC-PROF] top %s (%u distinct of %u samples):\n", label, distinct, n);
	for (int k = 0; k < ntop; k++)
		fprintf(stderr, "[PC-PROF]   %016llx  %8u  (%.1f%%)\n",
		        (unsigned long long)top[k].pc, top[k].cnt,
		        100.0 * (double)top[k].cnt / (double)n);
	free(tmp);
}

static void ns_m18_pc_sample_dump(void)
{
	if (getenv("NS_M18_PC_SAMPLE") == NULL) return;
	if (s_pcs_widx == 0) {
		fprintf(stderr, "[PC-SAMPLE] INSTRUMENT: armed but 0 samples recorded — the chain-entry "
		        "hook NEVER FIRED. Either NS_M18_PC_SAMPLE was unset at compile time, or no "
		        "chained block ran. This is the BLIND case: do NOT trust as 'measured 0'.\n");
		return;
	}
	uint64_t total = s_pcs_widx;
	uint32_t n = (uint32_t)(total < NS_PCS_CAP ? total : NS_PCS_CAP);
	fprintf(stderr, "[PC-SAMPLE] %llu total chain-entry samples (g_pcs_tick=%u); "
	        "histogramming last %u (ring depth %u)\n",
	        (unsigned long long)total, (unsigned)g_pcs_tick, n, (unsigned)NS_PCS_CAP);
	ns_pcs_hist("68k-PC gpr(24)", s_pcs_pc68k, n);
	ns_pcs_hist("emulator PPC block", s_pcs_block, n);
}

void ns_m18_pc_sample_arm(void)
{
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_PC_SAMPLE");
	armed = (e && *e) ? 1 : 0;
	if (armed) {
		atexit(ns_m18_pc_sample_dump);
		fprintf(stderr, "[PC-SAMPLE] armed (NS_M18_PC_SAMPLE=%s): gpr(24) sampled at the chain-entry "
		        "spcflags poll (runs INSIDE chained codegen.execute); top-N histogram dumped atexit\n", e);
	}
}

/* ---- NS_M18_PC_PROF: TIME-BASED (ITIMER_PROF/SIGPROF) PC profiler -----------
 * The block-entry sampler above only fires on BLOCK ENTRY — it is blind to a
 * terminal state that spins intra-block, runs interpreted, or self-loops without
 * re-entering through the poll (PROVEN at the #40 wedge: g_pcs_tick is
 * timeout-independent — the poll stops firing at the plateau). This profiler
 * samples wherever the CPU ACTUALLY is: an ITIMER_PROF timer raises SIGPROF every
 * ~1/Hz of CONSUMED CPU time, and the handler records the live guest PPC pc() and
 * gpr(24) (68k PC) straight from the register file. So a busy spin -> many samples
 * concentrated on ONE pc() (the spin); an idle/park -> FEW samples (CPU not burning).
 * The sample count itself discriminates busy-spin (i/ii) from park (d). ITIMER_PROF
 * is unused elsewhere (the emulator's timers use SIGALRM — no collision). The handler
 * reads only plain uint32 fields from a cached regs pointer => async-signal-safe.
 * Default-OFF. env NS_M18_PC_PROF[=HZ] (samples/sec of CPU time, default 1000). */

/* #2967 NS_JIT_FLUSH_GAP_CENSUS runtime (default off); placed here because it reads s_active_regs. */
#include "ppc-jit-flush-gap.inc"   /* #2967 NS_JIT_FLUSH_GAP_CENSUS runtime (default off) */
static uint32_t s_prof_pc[NS_PCS_CAP];     /* guest PPC pc() (may be STALE mid-block: JIT caches live values in ARM regs) */
static uint32_t s_prof_r24[NS_PCS_CAP];    /* gpr[24] (68k PC under the DR emulator; same staleness caveat) */
static uint64_t s_prof_host[NS_PCS_CAP];   /* HOST ARM PC from the signal ucontext — STALENESS-IMMUNE busy-vs-park signal */
static volatile uint64_t s_prof_widx = 0;
/* One-shot frozen-state capture: when the 68k PC (gpr[24]) reaches a halt-class
 * self-branch (env NS_M18_PC_PROF_HALT=0xPC, default 0x500047ae the _SysError halt),
 * snapshot the full 68k register file. The halt is a bra.b-to-self so the regs are
 * FROZEN — this recovers the SysError-time register state (d0/d1 = error code/ctx,
 * a-regs = path) that block-entry hooks (probe68k / R24 ring) are blind to. */
static volatile uint32_t s_prof_halt_pc = 0x500047ae;
static volatile int s_prof_halt_captured = 0;
static uint32_t s_prof_halt_d[8];          /* d0..d7 = gpr[8..15] */
static uint32_t s_prof_halt_a[8];          /* a0..a7 = gpr[16..22],gpr[1] */
static uint32_t s_prof_halt_ctx[4];        /* pc(PPC), r24, lr, ctr */

static void ns_m18_prof_sigprof(int, siginfo_t *, void *ucv)
{
	volatile powerpc_registers *r = s_active_regs;
	uint32_t i = (uint32_t)(s_prof_widx & (NS_PCS_CAP - 1));
	/* HOST ARM PC from the ucontext — staleness-immune. Captured FIRST so we always
	 * record where the CPU truly is even if s_active_regs is null/stale. macOS arm64. */
	uint64_t hostpc = 0;
	if (ucv) {
		ucontext_t *uc = (ucontext_t *)ucv;
#if defined(__APPLE__) && defined(__MACH__)
		if (uc->uc_mcontext) hostpc = (uint64_t)uc->uc_mcontext->__ss.__pc;
#elif defined(__linux__) && defined(__aarch64__)
		hostpc = (uint64_t)uc->uc_mcontext.pc;
#endif
	}
	s_prof_host[i] = hostpc;
	if (!r) { s_prof_pc[i] = 0; s_prof_r24[i] = 0; s_prof_widx++; return; }
	s_prof_pc[i]  = r->pc;
	s_prof_r24[i] = r->gpr[24];
	s_prof_widx++;
	if (!s_prof_halt_captured && r->gpr[24] == s_prof_halt_pc) {
		for (int k = 0; k < 8; k++) s_prof_halt_d[k] = r->gpr[8 + k];
		s_prof_halt_a[0] = r->gpr[16]; s_prof_halt_a[1] = r->gpr[17];
		s_prof_halt_a[2] = r->gpr[18]; s_prof_halt_a[3] = r->gpr[19];
		s_prof_halt_a[4] = r->gpr[20]; s_prof_halt_a[5] = r->gpr[21];
		s_prof_halt_a[6] = r->gpr[22]; s_prof_halt_a[7] = r->gpr[1];
		s_prof_halt_ctx[0] = r->pc; s_prof_halt_ctx[1] = r->gpr[24];
		s_prof_halt_ctx[2] = r->lr; s_prof_halt_ctx[3] = r->ctr;
		s_prof_halt_captured = 1;
	}
}

static void ns_pt_prof_dump_owners_and_modes(uint32_t n);

static void ns_m18_prof_dump(void)
{
	static int dumped = 0;
	if (getenv("NS_M18_PC_PROF") == NULL) return;
	if (__atomic_exchange_n(&dumped, 1, __ATOMIC_RELAXED)) return;
	if (s_prof_widx == 0) {
		fprintf(stderr, "[PC-PROF] 0 samples — ITIMER_PROF never fired (process burned no CPU "
		        "time => the terminal state is IDLE/PARK, not a busy spin) OR s_active_regs was NULL.\n");
		return;
	}
	uint64_t total = s_prof_widx;
	uint32_t n = (uint32_t)(total < NS_PCS_CAP ? total : NS_PCS_CAP);
	fprintf(stderr, "[PC-PROF] %llu SIGPROF samples (ITIMER_PROF = CPU-time; count ~ CPU burned); "
	        "histogramming last %u (ring depth %u)\n",
	        (unsigned long long)total, n, (unsigned)NS_PCS_CAP);
	ns_pcs_hist64("HOST ARM pc (staleness-immune)", s_prof_host, n);
	ns_pcs_hist("guest PPC pc()", s_prof_pc, n);
	ns_pcs_hist("68k-PC gpr(24)", s_prof_r24, n);
	ns_pt_prof_dump_owners_and_modes(n);
	if (s_prof_halt_captured) {
		fprintf(stderr, "[PC-PROF] FROZEN 68k register file at halt 0x%08x (bra.b-to-self => regs frozen):\n",
		        (unsigned)s_prof_halt_pc);
		fprintf(stderr, "[PC-PROF]   d0=%08x d1=%08x d2=%08x d3=%08x d4=%08x d5=%08x d6=%08x d7=%08x\n",
		        s_prof_halt_d[0], s_prof_halt_d[1], s_prof_halt_d[2], s_prof_halt_d[3],
		        s_prof_halt_d[4], s_prof_halt_d[5], s_prof_halt_d[6], s_prof_halt_d[7]);
		fprintf(stderr, "[PC-PROF]   a0=%08x a1=%08x a2=%08x a3=%08x a4=%08x a5=%08x a6=%08x a7=%08x\n",
		        s_prof_halt_a[0], s_prof_halt_a[1], s_prof_halt_a[2], s_prof_halt_a[3],
		        s_prof_halt_a[4], s_prof_halt_a[5], s_prof_halt_a[6], s_prof_halt_a[7]);
		fprintf(stderr, "[PC-PROF]   ppc-pc=%08x r24=%08x lr=%08x ctr=%08x\n",
		        s_prof_halt_ctx[0], s_prof_halt_ctx[1], s_prof_halt_ctx[2], s_prof_halt_ctx[3]);
	} else {
		fprintf(stderr, "[PC-PROF] (no frozen-halt capture: 68k PC never reached 0x%08x — set NS_M18_PC_PROF_HALT)\n",
		        (unsigned)s_prof_halt_pc);
	}
}

void ns_m18_prof_arm(void)
{
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_PC_PROF");
	armed = (e && *e) ? 1 : 0;
	if (!armed) return;
	unsigned hz = (unsigned)strtoul(e, NULL, 0);
	if (hz < 1 || hz > 100000) hz = 1000;
	const char *hpc = getenv("NS_M18_PC_PROF_HALT");
	if (hpc && *hpc) s_prof_halt_pc = (uint32_t)strtoul(hpc, NULL, 16);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = ns_m18_prof_sigprof;
	sa.sa_flags = SA_RESTART | SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGPROF, &sa, NULL);
	struct itimerval it;
	long usec = 1000000L / (long)hz;
	if (usec < 1) usec = 1;
	it.it_interval.tv_sec = 0; it.it_interval.tv_usec = usec;
	it.it_value = it.it_interval;
	setitimer(ITIMER_PROF, &it, NULL);
	NS_EXIT_DUMP(ns_m18_prof_dump);
	fprintf(stderr, "[PC-PROF] armed (NS_M18_PC_PROF=%s -> ~%u Hz ITIMER_PROF): samples guest pc()+gpr(24) "
	        "wherever the CPU is (intra-block / interp / spin); [PT-PROF] owners dumped on exit\n", e, hz);
}

// [S82-ZONE] (#82, NS_M18_ZONE_DUMP=<hex base; default RAMBase>) — NON-PERTURBING
// atexit dump of the HEAVY system-zone header + free-block-tree spine. MEASURED (this
// session): the HEAVY MemMgr is TREE-based — node children at +0x20 (right) / +0x24
// (left), key bounds at +0x18 / +0x40 — NOT a classic linear free list. The 68k
// "free-walk" 0x50036256 follows the +0x20 right spine (a4=[a4+0x20]); a degenerate
// zone has the root as its OWN +0x20 child (self-link) so the walk never terminates
// (the 0x680b18a0 spin). Live NS_M18_PAGED_READ / NS_JIT_TRACE_RING perturb the racy
// heap build (they change the crash-vs-spin outcome); this fires at atexit (after the
// boot loop / SIGTERM), so it reads the SETTLED zone WITHOUT perturbing the build.
// Pair with NS_TERM_DUMP=1 so a timeout-killed spin still dumps. Read-only; gate-off
// zero cost. Decoder model: SheepShaver/tools/zone_decode.py (note: that decoder still
// labels the classic linear-free-list model; the +0x20 link is really a tree R-child).
uint32_t ns_m18_zone_rdword(uint32_t ea) {
	uint64_t h = ns_m18_guest_host_addr(ea);
	if (!h) return 0xffffffffu;
	return __builtin_bswap32(*(volatile uint32_t *)(uintptr_t)h);
}

/* Set by Quit() before it releases guest memory (#681; full note at
 * ns_m18_mark_guest_mem_gone below). Declared here so the exit-dump reader can test it. */
bool s_ns_guest_mem_gone = false;

/* #2588: the reader for EXIT DUMPS that follow pointers read out of guest memory.
 *
 * WHY (technical): ns_m18_zone_rdword() above is base arithmetic plus a raw load; its
 * NULL test can never fire. Exit dumps such as [S82-ZONE], [RD-DUMP], [CFM-REG] and
 * [CFM-CENSUS] walk lists whose links are guest data. A garbage link (the #2582 class,
 * NKHWInfo +0x10 = 0xaa715b4d in #2565 T-8) lands on an unbacked NATMEM page and the
 * SIGSEGV kills every exit summary that would have printed after it. On the Quit() path
 * these handlers run after vm_mac_release(), so even a fixed low-memory read faults there.
 * This reader refuses instead: guest memory released -> refuse; inside guest RAM (mapped
 * for the whole run until Quit() sets s_ns_guest_mem_gone) -> load; anything else -> load
 * only if host_mapping_probe.h says the host page is mapped and readable. A probed page
 * is remembered, because nothing in this emulator unmaps a guest view before Quit().
 * WHY (plain): a print-only diagnostic must not be able to crash the run it reports on.
 *
 * Same view and same values as ns_m18_zone_rdword() for every readable address, so a
 * healthy dump is byte-identical. A refusal returns the 0xffffffff sentinel the walks
 * already treat as end-of-chain and counts it in s_ns_diag_refused, which callers turn
 * into an UNMEASURED line. DOES NOT ESTABLISH that the value read is meaningful (a mapped
 * garbage pointer still reads garbage), and it does not dispatch device windows: like
 * zone_rdword it loads the raw NATMEM view, never MMIOBusRead(). Not for hot paths: an
 * address outside RAM costs a mach_vm_region() call until its page is cached. */
uint64_t s_ns_diag_refused = 0;
static inline bool ns_m18_diag_host_ok(uint32_t ea, uint64_t h)
{
	static uint64_t ok_pages[16];
	static unsigned ok_next = 0;
	if ((uint64_t)ea >= RAMBase && (uint64_t)ea + 4 <= (uint64_t)RAMBase + RAMSize &&
	    (ea >= 0x3000 || !ns_m18_natmem_emu_base))
		return true;
	const uint64_t pg = h & ~(uint64_t)0xfff;
	/* A load that straddles a page needs both pages; probing the span covers that. */
	if ((h & 0xfff) <= 0xffc)
		for (unsigned i = 0; i < 16; i++)
			if (ok_pages[i] == pg) return true;
	if (!ns_host_span_readable((uintptr_t)h, 4)) return false;
	if ((h & 0xfff) <= 0xffc) ok_pages[ok_next++ & 15] = pg;
	return true;
}
uint32_t ns_m18_diag_read32(uint32_t ea)
{
	if (s_ns_guest_mem_gone) { s_ns_diag_refused++; return 0xffffffffu; }
	const uint64_t h = ns_m18_guest_host_addr(ea);
	if (!h || !ns_m18_diag_host_ok(ea, h)) { s_ns_diag_refused++; return 0xffffffffu; }
	return __builtin_bswap32(*(volatile uint32_t *)(uintptr_t)h);
}
/* One UNMEASURED line per dump, printed only when that dump had a refusal, so a healthy
 * dump's output is unchanged. `before` is s_ns_diag_refused at the dump's start. */
void ns_m18_diag_refusal_note(const char *tag, uint64_t before)
{
	if (s_ns_diag_refused == before) return;
	fprintf(stderr, "%s UNMEASURED: %llu guest read(s) refused (no host mapping, or guest "
	        "memory already released) -- not dereferenced; a 0xffffffff above is that "
	        "sentinel, not guest data (#2588)\n",
	        tag, (unsigned long long)(s_ns_diag_refused - before));
}

// ns_probe_world_from_bytes(): classify a ROM-space guest PC as 68k vs PPC-native
// by its opcode BYTES — the byte-accurate strengthening of the address-prefix guard
// that made #201/#212 misread silent NS_PROBE_PC/DECODE_TRACE probes as "code never
// ran". Mirrors tools/classify-probe-target.py exactly (same tells).
//
// Returns: 1 = 68k, 2 = PPC-native, 0 = no strong tell / not classifiable.
//
// READER CHOICE (verified 2026-07-16): a ROM PC (0x5000xxxx) is > 0x3000, so
// ns_m18_guest_host_addr() takes the identity NATMEM branch (NATMEM_OFFSET+ea) —
// i.e. the PLAIN NATMEM/ReadMacInt view of the decompressed ROM, NOT the 68k-arena
// low-mem page (that path only fires for ea < 0x3000). ns_m18_zone_rdword returns the
// natural big-endian opcode word (byte[0] in bits 31..24), so the tells map directly:
// 68k link.w a6 = 0x4e56 sits in the top 16 bits, PPC mflr r0 = 0x7c0802a6 is the whole
// word. We restrict to the ROM image [0x50000000,0x50400000) so we never deref a
// possibly-unmapped arena/RAM address at arm time.
//
// ⚠ MAPPING PREMISE, NOW CHECKED (#1256). This used to rely on "callers arm at the
// first JIT block-dispatch, by which point the ROM is decompressed and mapped".
// The NS_PROBE_PC eager arm moves the caller to execute() entry, which the
// NS_TEST_HEX/NS_TEST_JIT harness also reaches — and there NO ROM is loaded, so
// the read faulted mid-parse and swallowed the entire run (no [PROBE] receipt, no
// REGDUMP, no diagnostic). An assumption that only held for one call site is now
// a test: no ROM image means "not classifiable", which is what 0 already means.
static int ns_probe_world_from_bytes(uint32_t pc) {
	if (!ROMBaseHost) return 0;                            // no ROM image in this process
	if (pc < 0x50000000u || pc >= 0x50400000u) return 0;   // outside decompressed ROM image
	uint32_t w = ns_m18_zone_rdword(pc);
	if (w == 0xffffffffu) return 0;                        // unreadable / unmapped
	uint32_t hi = w >> 16;
	// 68k strong prologue/branch tells (classify-probe-target.py _score_68k)
	if (hi == 0x4e56u   /* link.w a6      */ ||
	    hi == 0x48e7u   /* movem.l -(sp)  */ ||
	    hi == 0x61ffu   /* bsr.l          */ ||
	    hi == 0x60ffu)  /* bra.l          */
		return 1;
	// PPC-native strong tells (classify-probe-target.py _score_ppc)
	if (w == 0x7c0802a6u)              /* mflr r0             */ return 2;
	if (hi == 0x9421u)                 /* stwu r1,-x(r1)      */ return 2;
	if ((w & 0xfc000000u) == 0xbc000000u) /* stmw (opcode 47) */ return 2;
	return 0;   // no strong tell — caller falls back to the wide prefix heuristic
}

static void ns_m18_zone_dump_body(void) {
	static int done = 0;            // idempotent: atexit + crash-path can both call
	if (done) return; done = 1;
	const char *e = getenv("NS_M18_ZONE_DUMP");
	if (!e || !*e || !strcmp(e, "0") || !ns_m18_natmem_emu_base) return;
	uint32_t base = (uint32_t)strtoul(e, NULL, 0);
	if (base < 0x1000) base = RAMBase;   // bare "1" -> default SysZone base (#1163: was hardcoded 0x10000000,
	                                      // stale on NewWorld phys-zero where RAMBase==0, commit db4be3e0d)
	// #90: the MemMgr zone globals. #80 set SysZone [0x2a6] but NOT TheZone [0x118] /
	// ApplZone [0x2aa] — a garbage TheZone/ApplZone yields the out-of-RAM 0xd3430000
	// alloc the rect-union @0x50077492 derefs (the post-#82 wall). Non-perturbing.
	uint32_t g_sys = ns_m18_diag_read32(0x2a6), g_the = ns_m18_diag_read32(0x118);
	uint32_t g_appl = ns_m18_diag_read32(0x2aa), g_memtop = ns_m18_diag_read32(0x108);
	fprintf(stderr, "[S90-GLOBALS] SysZone[0x2a6]=0x%08x TheZone[0x118]=0x%08x ApplZone[0x2aa]=0x%08x MemTop[0x108]=0x%08x%s\n",
	        g_sys, g_the, g_appl, g_memtop,
	        ((g_the >> 24) == 0xd3 || (g_appl >> 24) == 0xd3 || (g_the && (g_the < RAMBase || g_the >= 0x40000000)))
	          ? "  *** TheZone/ApplZone GARBAGE (out-of-RAM) -> the 0xd343xxxx alloc source" : "");
	uint32_t bkLim = ns_m18_diag_read32(base+0x00), zcbFree = ns_m18_diag_read32(base+0x0c);
	uint32_t gzProc = ns_m18_diag_read32(base+0x10), head = ns_m18_diag_read32(base+0x20);
	uint32_t lo = ns_m18_diag_read32(base+0x18), hi = ns_m18_diag_read32(base+0x40);
	uint32_t lch = ns_m18_diag_read32(base+0x24);
	fprintf(stderr, "[S82-ZONE] base=0x%08x bkLim=0x%08x zcbFree=0x%08x gzProc=0x%08x\n",
	        base, bkLim, zcbFree, gzProc);
	fprintf(stderr, "[S82-ZONE]   bounds[+0x18]=0x%08x [+0x40]=0x%08x  children R[+0x20]=0x%08x L[+0x24]=0x%08x%s\n",
	        lo, hi, head, lch, (head == base) ? "  *** SELF-LINK (R-child==base) = degenerate empty tree -> 0x50036256 spin" : "");
	// walk the +0x20 right spine up to 16 steps; flag the cycle that makes the walk hang
	uint32_t n = head, prev = base; int steps = 0;
	for (; n && n != 0xffffffffu && steps < 16; steps++) {
		uint32_t nxt = ns_m18_diag_read32(n+0x20);
		fprintf(stderr, "[S82-ZONE]   spine[%d] node=0x%08x R[+0x20]=0x%08x\n", steps, n, nxt);
		if (nxt == n || nxt == prev || nxt == base) {
			fprintf(stderr, "[S82-ZONE]   *** CYCLE at step %d (the non-terminating walk)\n", steps);
			break;
		}
		prev = n; n = nxt;
	}
	if (steps == 0 && head == 0)
		fprintf(stderr, "[S82-ZONE]   R-spine empty (head==0, NIL-terminated) -> walk WOULD terminate\n");
}
/* #2588: the registered name. The body's guest links go through ns_m18_diag_read32(),
 * and a refused read is reported here instead of faulting; healthy output is unchanged. */
void ns_m18_zone_dump(void) {
	const uint64_t before = s_ns_diag_refused;
	ns_m18_zone_dump_body();
	ns_m18_diag_refusal_note("[S82-ZONE]", before);
}
// Crash-path entry: SIGSEGV/SIGBUS skip atexit (the tick thread dumps regs then exits),
// so the spin-only atexit dump is blind to the crash branch (the dominant outcome at an
// enlarged extent). main_unix.cpp's fatal-dump calls this so the zone is readable on a
// crash too. Idempotent via the `done` guard above.
extern "C" void ns_m18_zone_dump_now(void) { ns_m18_zone_dump(); }

// Boot-state DIFFERENTIAL reader (the #201-class detector, ns_bootstate). Exposes the
// dual-page-aware big-endian guest reader so main_unix.cpp's terminal capture site can
// read the 68k-arena low-mem cells correctly (plain ReadMacInt32 misses the private EMU
// low-mem page during HEAVY boot). Same reader ns_bootstate_capture is handed here from
// the DR68K first-instruction milestone below.
/* ⚠ TEARDOWN GUARD (#681, crash reported 2026-08-07). These diagnostic readers
 * are called from atexit handlers, and by then Quit() has already unmapped the
 * guest regions. ns_m18_zone_rdword guards a NULL host address but not an
 * unmapped NON-null one, so it dereferenced into the VM gap and took SIGSEGV at
 * KERN_INVALID_ADDRESS 0x400010042e30 -- inside ns_m18_cursor_clamp_rect_report,
 * killing every atexit report registered after it.
 *
 * This is precisely the standing rule that a diagnostic must never crash the run
 * it diagnoses (PR #639). The flag is set at the top of Quit(), before any
 * teardown, and the diagnostic readers fail closed to the existing unreadable
 * sentinel -- which every caller already handles. The hot emulation path does not
 * go through these wrappers and is untouched. */
/* s_ns_guest_mem_gone itself is declared above ns_m18_diag_read32 (#2588). */
extern "C" void ns_m18_mark_guest_mem_gone(void) { s_ns_guest_mem_gone = true; }
/* Read side of the same guard, for exit reporters outside this file (#1621 S1a
 * vector_f20 read). */
extern "C" bool ns_m18_guest_mem_is_gone(void) { return s_ns_guest_mem_gone; }

/* ---- #15 PT_PROF: PEF / 68k Resource / Traceback / Host-Mode Owner Resolution ----
 * Credits: Ptolemy (`dadanobel/ptolemy`, GPL-2.0 reference) `PT_PROF`
 * methodology: resolve chained JIT host PCs back to owning guest code, break
 * samples into execution modes (JIT PPC / JIT 68k-DR / host C/interp / idle),
 * and attribute hotspots to owning Mac OS PEF containers, PPC traceback-table
 * symbols, ROM/NanoKernel routines, or 68k Resource Manager entries. */
enum {
	NS_PT_OWNER_PEF = 0,
	NS_PT_OWNER_68K_RES = 1,
	NS_PT_OWNER_TRACEBACK = 2
};
enum {
	NS_PT_OWNER_CAP = 768,
	NS_PT_CFRG_CAP = 128
};
struct NsPtOwnerRange {
	uint32_t start;
	uint32_t end;
	uint8_t kind;
	char name[56];
};
struct NsPtCfrgHint {
	uint32_t offset;
	uint32_t length;
	uint8_t where;
	char name[48];
};
static NsPtOwnerRange s_pt_owners[NS_PT_OWNER_CAP];
static uint32_t s_pt_owner_count = 0;
static uint32_t s_pt_owner_overflow = 0;
static bool s_pt_owners_captured = false;

static bool ns_pt_prof_safe_read32(uint32_t ea, uint32_t *out)
{
	if (s_ns_guest_mem_gone) return false;
	const uint64_t h = ns_m18_guest_host_addr(ea);
	if (!h || !ns_m18_diag_host_ok(ea, h)) return false;
	*out = __builtin_bswap32(*(volatile uint32_t *)(uintptr_t)h);
	return true;
}

static bool ns_pt_prof_safe_read16(uint32_t ea, uint16_t *out)
{
	uint32_t w = 0;
	if (!ns_pt_prof_safe_read32(ea & ~3u, &w)) return false;
	const unsigned shift = (ea & 2u) ? 0u : 16u;
	*out = (uint16_t)((w >> shift) & 0xffffu);
	return true;
}

static bool ns_pt_prof_safe_read8(uint32_t ea, uint8_t *out)
{
	uint32_t w = 0;
	if (!ns_pt_prof_safe_read32(ea & ~3u, &w)) return false;
	const unsigned shift = 24u - 8u * (ea & 3u);
	*out = (uint8_t)((w >> shift) & 0xffu);
	return true;
}

static void ns_pt_prof_sanitize_ascii(const char *src, size_t len, char *dst, size_t cap)
{
	size_t o = 0;
	for (size_t i = 0; i < len && o + 1 < cap; i++) {
		unsigned char c = (unsigned char)src[i];
		if (c == 0) break;
		if (c < 0x20u || c > 0x7eu || c == '\n' || c == '\r')
			c = '?';
		dst[o++] = (char)c;
	}
	dst[o] = '\0';
}

static bool ns_pt_prof_safe_read_pstr(uint32_t ea, char *dst, size_t cap)
{
	if (cap == 0) return false;
	dst[0] = '\0';
	uint8_t plen = 0;
	if (!ns_pt_prof_safe_read8(ea, &plen) || plen > 63u) return false;
	char raw[64];
	uint8_t n = 0;
	for (uint8_t i = 0; i < plen; i++) {
		uint8_t ch = 0;
		if (!ns_pt_prof_safe_read8(ea + 1u + i, &ch)) break;
		raw[n++] = (char)ch;
	}
	ns_pt_prof_sanitize_ascii(raw, n, dst, cap);
	return dst[0] != '\0';
}

static bool ns_pt_prof_safe_read_cstr(uint32_t ea, char *dst, size_t cap)
{
	if (cap == 0) return false;
	dst[0] = '\0';
	char raw[64];
	size_t n = 0;
	for (size_t i = 0; i < sizeof(raw) - 1u; i++) {
		uint8_t ch = 0;
		if (!ns_pt_prof_safe_read8(ea + (uint32_t)i, &ch)) break;
		if (ch == 0) break;
		raw[n++] = (char)ch;
	}
	ns_pt_prof_sanitize_ascii(raw, n, dst, cap);
	return dst[0] != '\0';
}

static void ns_pt_owner_add(uint32_t start, uint32_t end, uint8_t kind, const char *name)
{
	if (end <= start || !name || !*name) return;
	for (uint32_t i = 0; i < s_pt_owner_count; i++) {
		NsPtOwnerRange &r = s_pt_owners[i];
		if (r.kind == kind && r.start == start && r.end == end) {
			if (strstr(r.name, "pef@") && !strstr(name, "pef@"))
				snprintf(r.name, sizeof(r.name), "%s", name);
			return;
		}
	}
	if (s_pt_owner_count < NS_PT_OWNER_CAP) {
		NsPtOwnerRange &r = s_pt_owners[s_pt_owner_count++];
		r.start = start;
		r.end = end;
		r.kind = kind;
		snprintf(r.name, sizeof(r.name), "%s", name);
	} else {
		s_pt_owner_overflow++;
	}
}

static bool ns_pt_prof_find_traceback(uint32_t start_pc, uint32_t *out_fn_start, uint32_t *out_fn_end,
                                      char *out_name, size_t out_cap)
{
	if (s_ns_guest_mem_gone || start_pc < 0x3000u) return false;
	const uint32_t scan_base = start_pc & ~3u;
	for (uint32_t off = 0; off < 8192u; off += 4u) {
		const uint32_t ea = scan_base + off;
		uint32_t w0 = 0;
		if (!ns_pt_prof_safe_read32(ea, &w0)) break;
		if (w0 != 0u) continue;
		uint32_t w1 = 0, w2 = 0;
		if (!ns_pt_prof_safe_read32(ea + 4u, &w1) || !ns_pt_prof_safe_read32(ea + 8u, &w2))
			break;
		const uint8_t version = (uint8_t)((w1 >> 24) & 0xffu);
		const uint8_t lang = (uint8_t)((w1 >> 16) & 0xffu);
		const bool has_tboff = (w1 & 0x00002000u) != 0;
		const bool int_hndl = (w1 & 0x00000080u) != 0;
		const bool has_ctl = (w1 & 0x00000800u) != 0;
		const bool name_present = (w1 & 0x00000040u) != 0;
		if (version != 0u || lang > 15u || !name_present) continue;
		const uint8_t fixedparms = (uint8_t)((w2 >> 8) & 0xffu);
		const uint8_t floatparms = (uint8_t)((w2 >> 1) & 0x7fu);
		if (fixedparms > 32u || floatparms > 32u) continue;
		uint32_t cur = ea + 12u;
		if (fixedparms > 0u || floatparms > 0u) cur += 4u;
		uint32_t fn_len = 0;
		if (has_tboff) {
			if (!ns_pt_prof_safe_read32(cur, &fn_len)) continue;
			if (fn_len == 0u || fn_len > 0x00100000u) continue;
			cur += 4u;
		}
		if (int_hndl) cur += 4u;
		if (has_ctl) {
			uint32_t ctl_cnt = 0;
			if (!ns_pt_prof_safe_read32(cur, &ctl_cnt) || ctl_cnt > 32u) continue;
			cur += 4u + 4u * ctl_cnt;
		}
		uint16_t nlen = 0;
		if (!ns_pt_prof_safe_read16(cur, &nlen) || nlen == 0u || nlen > 128u) continue;
		cur += 2u;
		char raw[129];
		bool ok = true;
		for (uint16_t k = 0; k < nlen; k++) {
			uint8_t ch = 0;
			if (!ns_pt_prof_safe_read8(cur + k, &ch) || ch < 0x20u || ch > 0x7eu) {
				ok = false;
				break;
			}
			raw[k] = (char)ch;
		}
		if (!ok) continue;
		raw[nlen] = '\0';
		const char *sym = (raw[0] == '.' && raw[1]) ? &raw[1] : raw;
		uint32_t fn_start = (fn_len > 0u && ea >= fn_len) ? (ea - fn_len) : scan_base;
		if (fn_start > start_pc) fn_start = scan_base;
		if (out_fn_start) *out_fn_start = fn_start;
		if (out_fn_end) *out_fn_end = ea;
		ns_pt_prof_sanitize_ascii(sym, strlen(sym), out_name, out_cap);
		return out_name[0] != '\0';
	}
	return false;
}

static bool ns_pt_prof_is_68k_exec_type(uint32_t t)
{
	switch (t) {
	case 0x434f4445u: /* CODE */
	case 0x44525652u: /* DRVR */
	case 0x494e4954u: /* INIT */
	case 0x57444546u: /* WDEF */
	case 0x4d444546u: /* MDEF */
	case 0x43444546u: /* CDEF */
	case 0x4c444546u: /* LDEF */
	case 0x50444546u: /* PDEF */
	case 0x5041434bu: /* PACK */
	case 0x41444253u: /* ADBS */
	case 0x53455244u: /* SERD */
	case 0x70746368u: /* ptch */
	case 0x67646576u: /* gdev */
	case 0x70726f63u: /* proc */
	case 0x58434d44u: /* XCMD */
	case 0x5846434eu: /* XFCN */
		return true;
	default:
		return false;
	}
}

static void ns_pt_prof_scan_pef_band(uint32_t band_lo, uint32_t band_hi,
                                     const NsPtCfrgHint *cfrg, uint32_t cfrg_cnt)
{
	if (band_hi <= band_lo + 40u) return;
	for (uint32_t pg = band_lo & ~0xfffu; pg < band_hi; pg += 0x1000u) {
		if (pg < band_lo) continue;
		const uint64_t h = ns_m18_guest_host_addr(pg);
		if (!h || !ns_host_span_readable((uintptr_t)h, 0x1000u)) continue;
		const volatile uint32_t *words = (const volatile uint32_t *)(uintptr_t)h;
		for (uint32_t wi = 0; wi < 1024u; wi++) {
			if (words[wi] != __builtin_bswap32(0x4a6f7921u)) /* "Joy!" */
				continue;
			const uint32_t pef_addr = pg + wi * 4u;
			uint32_t tag2 = 0, arch = 0;
			if (!ns_pt_prof_safe_read32(pef_addr + 4u, &tag2) || tag2 != 0x70656666u)
				continue;
			if (!ns_pt_prof_safe_read32(pef_addr + 8u, &arch) || arch != 0x70777063u)
				continue;
			uint16_t sec_cnt = 0;
			if (!ns_pt_prof_safe_read16(pef_addr + 32u, &sec_cnt) || sec_cnt == 0u || sec_cnt > 32u)
				continue;

			char frag_name[48];
			frag_name[0] = '\0';
			uint32_t max_end = 0;
			for (uint16_t si = 0; si < sec_cnt; si++) {
				const uint32_t sh = pef_addr + 40u + (uint32_t)si * 28u;
				uint32_t cont_off = 0, packed_sz = 0;
				if (ns_pt_prof_safe_read32(sh + 0x14u, &cont_off) &&
				    ns_pt_prof_safe_read32(sh + 0x10u, &packed_sz)) {
					if (cont_off + packed_sz > max_end && packed_sz < 0x04000000u)
						max_end = cont_off + packed_sz;
				}
			}
			for (uint32_t ci = 0; ci < cfrg_cnt; ci++) {
				if ((cfrg[ci].where == 0u && cfrg[ci].offset == pef_addr) ||
				    (cfrg[ci].length > 0u && cfrg[ci].length == max_end)) {
					snprintf(frag_name, sizeof(frag_name), "%s", cfrg[ci].name);
					break;
				}
			}

			const uint32_t strtab = pef_addr + 40u + (uint32_t)sec_cnt * 28u;
			char export_hint[32];
			export_hint[0] = '\0';
			if (!frag_name[0]) {
				for (uint16_t si = 0; si < sec_cnt; si++) {
					const uint32_t sh = pef_addr + 40u + (uint32_t)si * 28u;
					uint32_t unpacked_sz = 0, packed_sz = 0, cont_off = 0;
					uint8_t sec_kind = 0xffu;
					if (!ns_pt_prof_safe_read32(sh + 0x0cu, &unpacked_sz) ||
					    !ns_pt_prof_safe_read32(sh + 0x10u, &packed_sz) ||
					    !ns_pt_prof_safe_read32(sh + 0x14u, &cont_off) ||
					    !ns_pt_prof_safe_read8(sh + 0x18u, &sec_kind))
						continue;
					if (sec_kind != 4u) continue; /* PEFLoaderSection */
					const uint32_t ldr = pef_addr + cont_off;
					uint32_t str_off = 0, hash_off = 0, hash_pwr = 0, exp_cnt = 0;
					if (ns_pt_prof_safe_read32(ldr + 0x28u, &str_off) &&
					    ns_pt_prof_safe_read32(ldr + 0x2cu, &hash_off) &&
					    ns_pt_prof_safe_read32(ldr + 0x30u, &hash_pwr) &&
					    ns_pt_prof_safe_read32(ldr + 0x34u, &exp_cnt) &&
					    exp_cnt > 0u && hash_pwr <= 14u) {
						const uint32_t sym_tbl = ldr + hash_off + ((1u << hash_pwr) * 4u) + (exp_cnt * 4u);
						uint32_t class_and_name = 0;
						if (ns_pt_prof_safe_read32(sym_tbl, &class_and_name)) {
							const uint32_t soff = class_and_name & 0x00ffffffu;
							if (soff < 65536u)
								ns_pt_prof_safe_read_cstr(ldr + str_off + soff, export_hint, sizeof(export_hint));
						}
					}
					break;
				}
			}
			for (uint16_t si = 0; si < sec_cnt; si++) {
				const uint32_t sh = pef_addr + 40u + (uint32_t)si * 28u;
				uint32_t name_off = 0, unpacked_sz = 0, packed_sz = 0, cont_off = 0;
				uint8_t sec_kind = 0xffu;
				if (!ns_pt_prof_safe_read32(sh + 0x00u, &name_off) ||
				    !ns_pt_prof_safe_read32(sh + 0x0cu, &unpacked_sz) ||
				    !ns_pt_prof_safe_read32(sh + 0x10u, &packed_sz) ||
				    !ns_pt_prof_safe_read32(sh + 0x14u, &cont_off) ||
				    !ns_pt_prof_safe_read8(sh + 0x18u, &sec_kind))
					continue;
				if (sec_kind != 0u) continue;
				const uint32_t code_sz = packed_sz ? packed_sz : unpacked_sz;
				if (code_sz == 0u || code_sz > 0x04000000u) continue;
				const uint32_t code_start = pef_addr + cont_off;
				char label[56];
				if (frag_name[0]) {
					snprintf(label, sizeof(label), "pef:%s", frag_name);
				} else if (export_hint[0]) {
					snprintf(label, sizeof(label), "pef@%08x[%s]", pef_addr, export_hint);
				} else {
					char sname[32];
					sname[0] = '\0';
					if ((int32_t)name_off >= 0 && name_off < 4096u)
						ns_pt_prof_safe_read_cstr(strtab + name_off, sname, sizeof(sname));
					if (sname[0]) {
						snprintf(label, sizeof(label), "pef:%s@%08x", sname, pef_addr);
					} else {
						char tbsym[32];
						if (ns_pt_prof_find_traceback(code_start, NULL, NULL, tbsym, sizeof(tbsym)))
							snprintf(label, sizeof(label), "pef@%08x:%s", pef_addr, tbsym);
						else
							snprintf(label, sizeof(label), "pef@%08x", pef_addr);
					}
				}
				ns_pt_owner_add(code_start, code_start + code_sz, NS_PT_OWNER_PEF, label);
			}
		}
	}
}

extern "C" void ns_pt_prof_snapshot_owners(void)
{
	if (s_pt_owners_captured || s_ns_guest_mem_gone) return;
	if (getenv("NS_M18_PC_PROF") == NULL) return;
	s_pt_owners_captured = true;

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_host_pc_map_capture();
#endif

	NsPtCfrgHint cfrg_hints[NS_PT_CFRG_CAP];
	uint32_t cfrg_cnt = 0;

	/* 1. Walk Mac OS Resource Manager map chain from TopMapHndl [0x0a50]. */
	uint32_t top_map_h = 0;
	if (ns_pt_prof_safe_read32(0x0a50u, &top_map_h) && top_map_h >= 0x400u) {
		uint32_t seen_maps[24];
		uint32_t map_h = top_map_h;
		for (uint32_t depth = 0; depth < 24u && map_h >= 0x400u; depth++) {
			bool dup = false;
			for (uint32_t k = 0; k < depth; k++) {
				if (seen_maps[k] == map_h) { dup = true; break; }
			}
			if (dup) break;
			seen_maps[depth] = map_h;

			uint32_t map_body = 0;
			if (!ns_pt_prof_safe_read32(map_h, &map_body) || map_body < 0x400u) break;
			uint32_t next_map = 0;
			uint16_t type_off = 0, name_off_base = 0;
			ns_pt_prof_safe_read32(map_body + 0x10u, &next_map);
			if (!ns_pt_prof_safe_read16(map_body + 0x18u, &type_off) ||
			    !ns_pt_prof_safe_read16(map_body + 0x1au, &name_off_base) ||
			    type_off < 0x1cu) {
				map_h = next_map;
				continue;
			}
			const uint32_t type_base = map_body + type_off;
			uint16_t type_cnt_m1 = 0xffffu;
			if (!ns_pt_prof_safe_read16(type_base, &type_cnt_m1) ||
			    type_cnt_m1 == 0xffffu || type_cnt_m1 >= 256u) {
				map_h = next_map;
				continue;
			}
			for (uint32_t ti = 0; ti <= type_cnt_m1; ti++) {
				const uint32_t te = type_base + 2u + ti * 8u;
				uint32_t fourcc = 0;
				uint16_t ref_cnt_m1 = 0, ref_off = 0;
				if (!ns_pt_prof_safe_read32(te, &fourcc) ||
				    !ns_pt_prof_safe_read16(te + 4u, &ref_cnt_m1) ||
				    !ns_pt_prof_safe_read16(te + 6u, &ref_off))
					break;
				const bool is_cfrg = (fourcc == 0x63667267u);
				const bool is_68k = ns_pt_prof_is_68k_exec_type(fourcc);
				if (!is_cfrg && !is_68k) continue;
				const uint32_t max_refs = (ref_cnt_m1 < 256u) ? (uint32_t)ref_cnt_m1 + 1u : 256u;
				for (uint32_t ri = 0; ri < max_refs; ri++) {
					const uint32_t ra = type_base + ref_off + ri * 12u;
					uint16_t res_id_u = 0, rname_off_u = 0;
					uint32_t res_h = 0;
					if (!ns_pt_prof_safe_read16(ra, &res_id_u) ||
					    !ns_pt_prof_safe_read16(ra + 2u, &rname_off_u) ||
					    !ns_pt_prof_safe_read32(ra + 8u, &res_h) || res_h < 0x400u)
						continue;
					uint32_t ptr = 0;
					if (!ns_pt_prof_safe_read32(res_h, &ptr) || ptr < 0x1000u) continue;
					uint32_t tag = 0, extent = 0, len = 0;
					if (ns_pt_prof_safe_read32(ptr - 12u, &tag) &&
					    ns_pt_prof_safe_read32(ptr - 8u, &extent) &&
					    (tag >> 24) == 0xabu && !(extent & 0xfu) &&
					    extent >= 16u + (tag & 0xffu) && extent < 0x02000000u) {
						len = extent - (12u + (tag & 0xffu));
					}
					if (len == 0u) continue;

					if (is_cfrg) {
						uint32_t mcnt = 0;
						if (len >= 32u && ns_pt_prof_safe_read32(ptr + 0x1cu, &mcnt) &&
						    mcnt > 0u && mcnt <= 64u) {
							uint32_t off = 0x20u;
							for (uint32_t mi = 0; mi < mcnt && off + 44u <= len; mi++) {
								uint32_t arch = 0, frag_off = 0, frag_len = 0;
								uint8_t where = 0xffu;
								uint16_t rec_sz = 0;
								ns_pt_prof_safe_read32(ptr + off + 0x00u, &arch);
								ns_pt_prof_safe_read8(ptr + off + 0x17u, &where);
								ns_pt_prof_safe_read32(ptr + off + 0x18u, &frag_off);
								ns_pt_prof_safe_read32(ptr + off + 0x1cu, &frag_len);
								ns_pt_prof_safe_read16(ptr + off + 0x28u, &rec_sz);
								if (rec_sz < 44u || off + rec_sz > len) break;
								if (arch == 0x70777063u && cfrg_cnt < NS_PT_CFRG_CAP) {
									char fname[48];
									if (ns_pt_prof_safe_read_pstr(ptr + off + 0x2au, fname, sizeof(fname))) {
										NsPtCfrgHint &h = cfrg_hints[cfrg_cnt++];
										h.offset = frag_off;
										h.length = frag_len;
										h.where = where;
										snprintf(h.name, sizeof(h.name), "%s", fname);
										if (where == 0u && frag_off >= 0x3000u &&
										    frag_len > 0u && frag_len < 0x04000000u) {
											char plabel[56];
											snprintf(plabel, sizeof(plabel), "cfrg:%s", fname);
											ns_pt_owner_add(frag_off, frag_off + frag_len, NS_PT_OWNER_PEF, plabel);
										}
									}
								}
								off += rec_sz;
							}
						}
					}
					if (is_68k) {
						char tstr[5];
						for (int b = 0; b < 4; b++) {
							unsigned char ch = (unsigned char)((fourcc >> (24 - 8 * b)) & 0xffu);
							tstr[b] = (ch >= 0x20u && ch <= 0x7eu) ? (char)ch : '?';
						}
						tstr[4] = '\0';
						char rname[28];
						rname[0] = '\0';
						if (rname_off_u != 0xffffu)
							ns_pt_prof_safe_read_pstr(map_body + name_off_base + rname_off_u, rname, sizeof(rname));
						char label[56];
						if (rname[0])
							snprintf(label, sizeof(label), "68k:%s(%d)#%s", tstr, (int)(int16_t)res_id_u, rname);
						else
							snprintf(label, sizeof(label), "68k:%s(%d)", tstr, (int)(int16_t)res_id_u);
						ns_pt_owner_add(ptr, ptr + len, NS_PT_OWNER_68K_RES, label);
					}
				}
			}
			map_h = next_map;
		}
	}

	/* 2. Scan ROM and guest RAM for Joy!peffpwpc PEF containers. */
	ns_pt_prof_scan_pef_band(0x50000000u, 0x50400000u, cfrg_hints, cfrg_cnt);
	if (RAMSize > 0x3000u)
		ns_pt_prof_scan_pef_band(RAMBase + 0x3000u, RAMBase + RAMSize, cfrg_hints, cfrg_cnt);

	/* 3. Resolve PPC traceback tables for sampled guest PPC PCs while RAM is still mapped. */
	uint64_t total = s_prof_widx;
	uint32_t n = (uint32_t)(total < NS_PCS_CAP ? total : NS_PCS_CAP);
	uint32_t seen_tb_pcs[128];
	uint32_t seen_tb_n = 0;
	for (uint32_t i = 0; i < n && seen_tb_n < 128u; i++) {
		uint32_t gpc = s_prof_pc[i];
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		if (ppc_jit_aarch64_host_in_code_cache(s_prof_host[i])) {
			uint32_t resolved = 0;
			if (ppc_jit_aarch64_host_pc_lookup(s_prof_host[i], &resolved))
				gpc = resolved;
		}
#endif
		if (gpc < 0x3000u || (gpc >= 0x68000000u && gpc < 0x68100000u)) continue;
		bool already = false;
		for (uint32_t k = 0; k < s_pt_owner_count; k++) {
			if (s_pt_owners[k].kind == NS_PT_OWNER_TRACEBACK &&
			    gpc >= s_pt_owners[k].start && gpc < s_pt_owners[k].end) {
				already = true;
				break;
			}
		}
		if (already) continue;
		const uint32_t page = gpc & ~0xffu;
		for (uint32_t k = 0; k < seen_tb_n; k++) {
			if (seen_tb_pcs[k] == page) { already = true; break; }
		}
		if (already) continue;
		seen_tb_pcs[seen_tb_n++] = page;
		uint32_t fn_s = 0, fn_e = 0;
		char tname[48];
		if (ns_pt_prof_find_traceback(gpc, &fn_s, &fn_e, tname, sizeof(tname))) {
			char label[56];
			snprintf(label, sizeof(label), "tb:%s", tname);
			ns_pt_owner_add(fn_s, fn_e + 4u, NS_PT_OWNER_TRACEBACK, label);
		}
	}
}

static void ns_pt_prof_describe_ppc_owner(uint32_t gpc, char *out, size_t cap)
{
	const char *pef_name = NULL;
	const char *tb_name = NULL;
	for (uint32_t i = 0; i < s_pt_owner_count; i++) {
		const NsPtOwnerRange &r = s_pt_owners[i];
		if (gpc >= r.start && gpc < r.end) {
			if (r.kind == NS_PT_OWNER_TRACEBACK && !tb_name)
				tb_name = r.name;
			else if (r.kind == NS_PT_OWNER_PEF && !pef_name)
				pef_name = r.name;
		}
	}
	if (pef_name && tb_name) {
		snprintf(out, cap, "%s/%s", pef_name, tb_name);
		return;
	}
	if (tb_name) {
		snprintf(out, cap, "%s", tb_name);
		return;
	}
	if (pef_name) {
		snprintf(out, cap, "%s", pef_name);
		return;
	}
	const char *romsym = ns_m18_symbolize(gpc);
	if (romsym && *romsym) {
		snprintf(out, cap, "rom:%s", romsym);
		return;
	}
	if (gpc >= 0x68060000u && gpc < 0x68070000u) {
		snprintf(out, cap, "68k-DR-Arena");
		return;
	}
	if ((gpc >= 0x50300000u && gpc < 0x50400000u) ||
	    (gpc >= 0x00f10000u && gpc < 0x00f50000u)) {
		snprintf(out, cap, "NanoKernel");
		return;
	}
	if ((gpc >= 0x00200000u && gpc < 0x00220000u) ||
	    (gpc >= 0x00f00000u && gpc < 0x00f10000u)) {
		snprintf(out, cap, "Trampoline");
		return;
	}
	if (gpc >= 0x50000000u && gpc < 0x50300000u) {
		snprintf(out, cap, "ROM:Code(%08x)", gpc & ~0xfffu);
		return;
	}
	if (gpc < 0x3000u) {
		snprintf(out, cap, "LowMem(%04x)", gpc);
		return;
	}
	snprintf(out, cap, "SysRAM:PPC(%08x)", gpc & ~0xffffu);
}

static void ns_pt_prof_describe_68k_owner(uint32_t r24, char *out, size_t cap)
{
	for (uint32_t i = 0; i < s_pt_owner_count; i++) {
		const NsPtOwnerRange &r = s_pt_owners[i];
		if (r.kind == NS_PT_OWNER_68K_RES && r24 >= r.start && r24 < r.end) {
			snprintf(out, cap, "%s", r.name);
			return;
		}
	}
	if (r24 >= 0x50000000u && r24 < 0x50400000u) {
		snprintf(out, cap, "ROM:68k(%08x)", r24 & ~0xfffu);
		return;
	}
	snprintf(out, cap, "SysHeap:68k(%08x)", r24 & ~0xffffu);
}

static void ns_pt_prof_dump_owners_and_modes(uint32_t n)
{
	if (!s_pt_owners_captured && !s_ns_guest_mem_gone)
		ns_pt_prof_snapshot_owners();

	struct OwnerBucket { char name[64]; uint32_t hits; uint32_t sample_pc; };
	enum { PT_BUCKET_CAP = 512 };
	static OwnerBucket ppc_b[PT_BUCKET_CAP], m68k_b[PT_BUCKET_CAP], host_b[PT_BUCKET_CAP];
	uint32_t ppc_n = 0, m68k_n = 0, host_n = 0;

	uint32_t cnt_jit_ppc = 0, cnt_jit_68k = 0, cnt_host_emu = 0, cnt_host_idle = 0;
	uint32_t cnt_jit_total = 0, cnt_jit_resolved = 0, cnt_m68k_samples = 0;

	auto add_bucket = [](OwnerBucket *arr, uint32_t &cnt, const char *name, uint32_t pc_sample) {
		for (uint32_t k = 0; k < cnt; k++) {
			if (strncmp(arr[k].name, name, sizeof(arr[k].name)) == 0) {
				arr[k].hits++;
				return;
			}
		}
		if (cnt < PT_BUCKET_CAP) {
			snprintf(arr[cnt].name, sizeof(arr[cnt].name), "%s", name);
			arr[cnt].hits = 1u;
			arr[cnt].sample_pc = pc_sample;
			cnt++;
		}
	};

	for (uint32_t i = 0; i < n; i++) {
		const uint64_t hostpc = s_prof_host[i];
		uint32_t gpc = s_prof_pc[i];
		bool in_jit = false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		in_jit = ppc_jit_aarch64_host_in_code_cache(hostpc);
		if (in_jit) {
			cnt_jit_total++;
			uint32_t resolved = 0;
			if (ppc_jit_aarch64_host_pc_lookup(hostpc, &resolved)) {
				gpc = resolved;
				cnt_jit_resolved++;
			}
		}
#endif
		const bool is_68k_dr = (gpc >= 0x68060000u && gpc < 0x68070000u);
		if (in_jit) {
			if (is_68k_dr) cnt_jit_68k++;
			else cnt_jit_ppc++;

			char owner[64];
			ns_pt_prof_describe_ppc_owner(gpc, owner, sizeof(owner));
			add_bucket(ppc_b, ppc_n, owner, gpc);

			if (is_68k_dr) {
				cnt_m68k_samples++;
				char o68[64];
				ns_pt_prof_describe_68k_owner(s_prof_r24[i], o68, sizeof(o68));
				add_bucket(m68k_b, m68k_n, o68, s_prof_r24[i]);
			}
		} else {
			bool is_idle = false;
			char hname[64];
			snprintf(hname, sizeof(hname), "host:%016llx", (unsigned long long)hostpc);
#ifdef __APPLE__
			Dl_info dli;
			if (hostpc && dladdr((const void *)(uintptr_t)hostpc, &dli)) {
				const char *sname = dli.dli_sname ? dli.dli_sname : "(anon)";
				const char *fname = dli.dli_fname ? strrchr(dli.dli_fname, '/') : NULL;
				const char *mod = fname ? (fname + 1) : (dli.dli_fname ? dli.dli_fname : "?");
				if (strstr(mod, "libsystem_kernel") || strstr(sname, "__psynch") ||
				    strstr(sname, "mach_msg") || strstr(sname, "kevent") ||
				    strstr(sname, "poll") || strstr(sname, "nanosleep") ||
				    strstr(sname, "usleep") || strstr(sname, "__semwait"))
					is_idle = true;
				snprintf(hname, sizeof(hname), "%s:%s", mod, sname);
			}
#endif
			if (is_idle) cnt_host_idle++;
			else cnt_host_emu++;
			add_bucket(host_b, host_n, hname, (uint32_t)(hostpc & 0xffffffffu));
		}
	}

	fprintf(stderr,
	        "[PT-PROF] modes total=%u jit_ppc=%u (%.1f%%) jit_68k_dr=%u (%.1f%%) "
	        "host_emu_c=%u (%.1f%%) host_idle=%u (%.1f%%) jit_pc_resolved=%u/%u "
	        "owners=%u (overflow=%u)\n",
	        n,
	        cnt_jit_ppc, 100.0 * cnt_jit_ppc / (double)n,
	        cnt_jit_68k, 100.0 * cnt_jit_68k / (double)n,
	        cnt_host_emu, 100.0 * cnt_host_emu / (double)n,
	        cnt_host_idle, 100.0 * cnt_host_idle / (double)n,
	        cnt_jit_resolved, cnt_jit_total,
	        s_pt_owner_count, s_pt_owner_overflow);

	auto sort_desc = [](OwnerBucket *arr, uint32_t cnt) {
		for (uint32_t a = 0; a < cnt; a++) {
			uint32_t best = a;
			for (uint32_t b = a + 1; b < cnt; b++) {
				if (arr[b].hits > arr[best].hits) best = b;
			}
			if (best != a) {
				OwnerBucket tmp = arr[a]; arr[a] = arr[best]; arr[best] = tmp;
			}
		}
	};

	if (ppc_n > 0) {
		sort_desc(ppc_b, ppc_n);
		fprintf(stderr, "[PT-PROF] top guest PPC owners (JIT=%u samples):\n", cnt_jit_total);
		const uint32_t lim = ppc_n < 20u ? ppc_n : 20u;
		for (uint32_t k = 0; k < lim; k++) {
			fprintf(stderr, "[PT-PROF]   ppc  %7u  (%5.1f%%)  %-40s  eg_pc=%08x\n",
			        ppc_b[k].hits, 100.0 * ppc_b[k].hits / (double)n,
			        ppc_b[k].name, ppc_b[k].sample_pc);
		}
	}
	if (m68k_n > 0) {
		sort_desc(m68k_b, m68k_n);
		fprintf(stderr, "[PT-PROF] top 68k owners (DR-gated=%u samples):\n", cnt_m68k_samples);
		const uint32_t lim = m68k_n < 16u ? m68k_n : 16u;
		for (uint32_t k = 0; k < lim; k++) {
			fprintf(stderr, "[PT-PROF]   68k  %7u  (%5.1f%%)  %-40s  eg_r24=%08x\n",
			        m68k_b[k].hits, 100.0 * m68k_b[k].hits / (double)n,
			        m68k_b[k].name, m68k_b[k].sample_pc);
		}
	}
	if (host_n > 0) {
		sort_desc(host_b, host_n);
		fprintf(stderr, "[PT-PROF] top host C/runtime symbols (non-JIT=%u samples):\n",
		        cnt_host_emu + cnt_host_idle);
		const uint32_t lim = host_n < 12u ? host_n : 12u;
		for (uint32_t k = 0; k < lim; k++) {
			fprintf(stderr, "[PT-PROF]   host %7u  (%5.1f%%)  %s\n",
			        host_b[k].hits, 100.0 * host_b[k].hits / (double)n,
			        host_b[k].name);
		}
	}
}

/* #2588: probed like the exit-dump reader, so a pointer the caller followed out of guest
 * data cannot fault when it lands off RAM (main_unix.cpp's cursor clamp-rect walk, IRQ
 * flight snapshot, [NW-PROG] SysZone capture and cgrp reader all follow such links behind
 * bounds of 240 MiB-1 GiB, wider than RAMSize). In-RAM reads keep the direct load, so the
 * per-sample cost of in-run callers is one compare. */
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea)
{
	if (s_ns_guest_mem_gone) return 0xffffffffu;
	return ns_m18_diag_read32(ea);
}
/* RESEARCH-ONLY guest writer, for #681 interventions (NS_M18_CURSOR_PIN_FIX).
 * Same dual-page view as the reader, so a poke lands where the probe reads.
 * Returns false when the address is unmapped rather than writing blind. */
extern "C" bool ns_m18_bootstate_write32(uint32_t ea, uint32_t val) {
	if (s_ns_guest_mem_gone) return false;
	uint64_t h = ns_m18_guest_host_addr(ea);
	if (!h) return false;
	*(volatile uint32_t *)(uintptr_t)h = __builtin_bswap32(val);
	return true;
}

// #201 free-block-TREE PROBE (diagnosis-only) — walk the zone's free-block tree from the
// root [0x2a6] SysZone (node children +0x20 R / +0x24 L, bounds +0x18 lo / +0x40 hi) and
// report whether `target` falls inside ANY free node's [lo,hi) extent. Used to answer the
// #201 fix Task-0: is the master-pointer cell 0x10003404 sitting INSIDE a FREE-tree node
// while it is a LIVE handle? (=> the free-tree wrongly presents a live mp-block region as
// free). Bounded DFS (<=512 nodes, depth <=40). Prints each visited node; loudly flags a
// HIT. Read-only; caller gates. Tagged [TREE-PROBE label].
void ns_m18_free_tree_probe(const char *label, uint32_t target)
{
	uint32_t root = ns_m18_zone_rdword(0x2a6);
	fprintf(stderr, "[TREE-PROBE %s] target=%08x root([0x2a6])=%08x\n", label, target, root);
	if (!guest_range_ok(root, RAMBase, 0x10000000u)) {   // #1173: guest_ptr_bounds.h floors the RAMBase==0 null gap
		fprintf(stderr, "[TREE-PROBE %s]   root out of RAM — abort\n", label);
		return;
	}
	uint32_t stack[64]; int sp = 0; stack[sp++] = root;
	int visited = 0, hits = 0;
	uint32_t seen[512]; int nseen = 0;
	while (sp > 0 && visited < 512) {
		uint32_t n = stack[--sp];
		if (!guest_range_ok(n, RAMBase, 0x10000000u)) continue;   // #1173: guest_ptr_bounds.h
		bool dup = false;
		for (int i = 0; i < nseen; i++) if (seen[i] == n) { dup = true; break; }
		if (dup) continue;
		if (nseen < 512) seen[nseen++] = n;
		visited++;
		uint32_t lo = ns_m18_zone_rdword(n + 0x18), hi = ns_m18_zone_rdword(n + 0x40);
		uint32_t rc = ns_m18_zone_rdword(n + 0x20), lc = ns_m18_zone_rdword(n + 0x24);
		// The ROOT node IS the zone (SysZone); its [+0x18,+0x40] is the whole-heap extent
		// (a sentinel), so a "target in root range" is meaningless (just "in the heap"). Only
		// a NON-root free-block node covering target proves the region is FREE-in-tree.
		bool hit = (n != root) && (target >= lo && target < hi);
		if (hit) { hits++;
			fprintf(stderr, "[TREE-PROBE %s]   *** HIT node=%08x [lo=%08x hi=%08x] R=%08x L=%08x — target INSIDE a FREE-tree node\n",
			        label, n, lo, hi, rc, lc);
		} else if (visited <= 40) {
			fprintf(stderr, "[TREE-PROBE %s]   node=%08x [lo=%08x hi=%08x] R=%08x L=%08x\n",
			        label, n, lo, hi, rc, lc);
		}
		if (rc != n && sp < 63) stack[sp++] = rc;
		if (lc != n && sp < 63) stack[sp++] = lc;
	}
	fprintf(stderr, "[TREE-PROBE %s] done: %d node(s) visited, %d HIT%s\n",
	        label, visited, hits, hits ? " (live region IS in the free tree)" : " (target NOT in any free node)");
	fflush(stderr);
}

void ns_m18_zone_dump_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_ZONE_DUMP");
	armed = (e && *e && strcmp(e, "0")) ? 1 : 0;
	if (armed) {
		atexit(ns_m18_zone_dump);
		fprintf(stderr, "[S82-ZONE] armed (NS_M18_ZONE_DUMP=%s): non-perturbing atexit dump of the "
		        "system-zone header + free-block-tree +0x20 spine (pair NS_TERM_DUMP=1)\n", e);
	}
}

// NS_M18_RD_DUMP=0xADDR — programmatic MixedMode RoutineDescriptor walker (#101 tooling,
// 2026-07-01). Decodes the live $AA5A/$AAFE RoutineDescriptor at the given guest address
// ONCE, in reviewed C with correct field offsets, so "which code body is selector N?" is a
// LOOKUP, not hand arithmetic on a decompressed disasm. This exists because the #101
// investigation repeatedly slipped on hand-computed record identity (index 21 vs 22 = sel -2
// vs -1). Non-perturbing atexit dump (reads the settled table at park). Default-off; gate-off
// byte-identical. RD layout (Inside Mac: MixedMode / verified against the forge rd_tab):
//   header: [+0] hi16=magic 0xAAFE, lo8=flags/ver; [+8] hi16=selectorInfo, lo16=count.
//   record i @ RD+12 + i*20: procInfo(+0) ISA_flags(+4) procDescriptor(+8) reserved(+12) selector(+16).
//   procDescriptor -> TVector {code(+0), toc(+4)}.  selector is a SIGNED int32.
static uint32_t s_rd_dump_base = 0;
static void ns_m18_rd_dump_body(void) {
	uint32_t rd = s_rd_dump_base;
	if (!rd) return;
	uint32_t hdr0 = ns_m18_diag_read32(rd + 0);
	uint32_t hdr2 = ns_m18_diag_read32(rd + 8);
	uint32_t magic = hdr0 >> 16;
	uint32_t count = hdr2 & 0xffff;
	// A non-selector RoutineDescriptor encodes routineCount=0 but still carries
	// its one mandatory RoutineRecord at +12.  Refusing zero hid the v02.13
	// Time Manager's native InsTime/PrimeTime targets and falsely made the HLE
	// timer path look like the only producer.  Selector tables retain their
	// literal positive record count; do not generalize this into count+1.
	uint32_t records = count ? count : 1;
	fprintf(stderr, "[RD-DUMP] RD=0x%08x magic=0x%04x%s count=%u selectorInfo=0x%04x\n",
	        rd, magic, (magic == 0xAAFE) ? "" : " (WARNING: not 0xAAFE — wrong RD base?)",
	        count, hdr2 >> 16);
	if (magic != 0xAAFE || count > 256) {
		fprintf(stderr, "[RD-DUMP] refusing to walk (bad header) — check the RD base\n");
		return;
	}
	fprintf(stderr, "[RD-DUMP]  idx  sel  ISA  procDesc   TVector-code  toc        symbol\n");
	for (uint32_t i = 0; i < records; i++) {
		uint32_t base = rd + 12 + i * 20;
		uint32_t isa      = ns_m18_diag_read32(base + 4) & 0xffff;   // low16: ISA(1=PPC)|flags
		uint32_t procdesc = ns_m18_diag_read32(base + 8);
		int32_t  sel      = (int32_t)ns_m18_diag_read32(base + 16);
		uint32_t code = 0, toc = 0;
		if (procdesc) { code = ns_m18_diag_read32(procdesc + 0); toc = ns_m18_diag_read32(procdesc + 4); }
		const char *sym = ns_m18_symbolize_value(code);   // codex: ADDRESS-CODEX.md
		fprintf(stderr, "[RD-DUMP]  %3u %4d  %04x  0x%08x  0x%08x  0x%08x  %s\n",
		        i, sel, isa, procdesc, code, toc, sym ? sym : "");
	}
	fprintf(stderr, "[RD-DUMP] end (%u records). selector->code is now a lookup, not hand math.\n", records);
}
/* #2588: the registered name. The body's guest links go through ns_m18_diag_read32(),
 * and a refused read is reported here instead of faulting; healthy output is unchanged. */
static void ns_m18_rd_dump(void) {
	const uint64_t before = s_ns_diag_refused;
	ns_m18_rd_dump_body();
	ns_m18_diag_refusal_note("[RD-DUMP]", before);
}
void ns_m18_rd_dump_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_RD_DUMP");
	if (e && *e && strcmp(e, "0")) {
		s_rd_dump_base = (uint32_t)strtoul(e, NULL, 0);
		armed = 1;
		atexit(ns_m18_rd_dump);
		fprintf(stderr, "[RD-DUMP] armed (NS_M18_RD_DUMP=%s -> RD base 0x%08x): atexit walk of the "
		        "MixedMode RoutineDescriptor (selector->TVector-code table)\n", e, s_rd_dump_base);
	} else {
		armed = 0;
	}
}

// NS_M18_CFMREG_DUMP=0xHEADCELL — CFM global search-order registry walker (#101 tooling,
// 2026-07-01). Companion to NS_M18_RD_DUMP: walks the CFM library-locator registry (the
// list the by-name resolver 0x500e58e8 searches; a name-miss there => cfragNoLibraryErr -2804)
// and prints, per node, the LOCATOR TVector code target symbolized — inflation-proof (a static
// structure walk, immune to the shared-cell control-flow count trap). Node format (Architect
// disasm of 0x500e5960/64, 0x500e59b0, 0x500e56a8):
//   base   = *(HEADCELL)                 (HEADCELL = TOC+0x30c, e.g. 0x100538d0)
//   head   = *(base + 0x34)              (first node)
//   next   = *(node + 0)                 (linked-list next; 0 = end)
//   locator= *(node + 8) = TVector {code=*(loc+0), toc=*(loc+4)}  (the search callback)
static uint32_t s_cfmreg_head_cell = 0;
// ns_m18_cfm_pascal(): read a Pascal string (len byte + chars) at guest addr into buf.
// RAM-range guarded: only deref pointers in the arena RAM window [RAMBase, RAMBase+0x0f000000) —
// callers may pass a register that is not actually a name pointer (e.g. the prepare 0x500dcbb4
// is hot/recursive and r5 is a name arg only on some entries), and an unguarded deref of a wild
// value faults the whole boot. Out-of-range => empty string (safe).
// #1163: window is RAMBase-relative, not the historical literal 0x10000000 — that base is
// stale on the NewWorld phys-zero profile (RAMBase==0, commit db4be3e0d).
void ns_m18_cfm_pascal(uint32_t p, char *buf, int cap) {
	int n = 0;
	if (guest_range_ok(p, RAMBase, 0x0f000000u)) {   // #1173: guest_ptr_bounds.h
		uint32_t plen = (ns_m18_diag_read32(p) >> 24) & 0xff;
		if ((int)plen > cap - 1) plen = cap - 1;
		for (uint32_t c = 0; c < plen; c++) {
			uint32_t a = p + 1 + c;
			uint8_t ch = (ns_m18_diag_read32(a & ~3u) >> (24 - 8 * (a & 3))) & 0xff;
			buf[n++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
		}
	}
	buf[n] = 0;
}

static void ns_m18_cfmreg_dump_body(void) {
	uint32_t cell = s_cfmreg_head_cell;
	if (!cell) return;
	uint32_t base = ns_m18_diag_read32(cell);
	fprintf(stderr, "[CFMREG] head-cell=0x%08x *(head-cell)=0x%08x\n", cell, base);
	if (!base || base == 0xffffffffu) {
		fprintf(stderr, "[CFMREG] base NULL/unmapped — registry not built (would yield -2804)\n");
		return;
	}
	uint32_t node = ns_m18_diag_read32(base + 0x34);
	fprintf(stderr, "[CFMREG] list-head *(base+0x34)=0x%08x%s\n", node,
	        node ? "" : " — EMPTY locator-kind registry");
	fprintf(stderr, "[CFMREG]  idx  node        locatorTV   loc-code    symbol\n");
	uint32_t seen = 0;
	for (uint32_t i = 0; node && node != 0xffffffffu && i < 64; i++) {
		uint32_t loctv = ns_m18_diag_read32(node + 8);
		uint32_t code = loctv ? ns_m18_diag_read32(loctv + 0) : 0;
		const char *sym = ns_m18_symbolize_value(code);   // codex: ADDRESS-CODEX.md
		fprintf(stderr, "[CFMREG]  %3u  0x%08x  0x%08x  0x%08x  %s\n",
		        i, node, loctv, code, sym ? sym : "");
		seen++;
		node = ns_m18_diag_read32(node + 0);   // next
	}
	fprintf(stderr,
	        "[CFMREG] end (%u locator node(s)). This locator-kind view alone does not decide by-name resolution.\n",
	        seen);

	// The resolver's front NAME CACHE: a 10-slot direct table at base+0x58, stride 0x1c
	// (Architect disasm of the 0x500e33a4 name-lookup). Per slot: key=name-length (halfword)
	// @+0x00, name-POINTER @+0x04, value/result @+0x08 (0 = memoized MISS), chain-head @+0x0c.
	// The resolver matches by (name-ptr == [slot+0x5c]) AND (len == [slot+0x58]) => pointer-keyed.
	// Dump each populated slot + its Pascal name string, so a memoized MISS for NameRegistry
	// (name present, value=0) vs an absent slot (lookup never reached the cache) is directly read.
	fprintf(stderr, "[CFMREG] --- name cache (base+0x58, 10 slots x 0x1c) ---\n");
	fprintf(stderr, "[CFMREG]  slot  key  nameptr     value     name\n");
	uint32_t populated = 0;
	for (uint32_t s = 0; s < 10; s++) {
		uint32_t slot = base + 0x58 + s * 0x1c;
		uint32_t key   = ns_m18_diag_read32(slot + 0x00) >> 16;   // name length in the high halfword
		uint32_t nptr  = ns_m18_diag_read32(slot + 0x04);
		uint32_t value = ns_m18_diag_read32(slot + 0x08);
		if (!nptr || nptr == 0xffffffffu) continue;
		populated++;
		// Pascal string at nptr: len byte then chars. Read via word-granular byte extraction.
		char nm[40]; int nlen = 0;
		uint32_t w0 = ns_m18_diag_read32(nptr);
		uint32_t plen = (w0 >> 24) & 0xff;   // first byte = Pascal length
		if (plen > 31) plen = 31;
		for (uint32_t c = 0; c < plen; c++) {
			uint32_t w = ns_m18_diag_read32((nptr + 1 + c) & ~3u);
			uint8_t ch = (w >> (24 - 8 * ((nptr + 1 + c) & 3))) & 0xff;
			nm[nlen++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '.';
		}
		nm[nlen] = 0;
		fprintf(stderr, "[CFMREG]  %3u  %3u  0x%08x  0x%08x  \"%s\"%s\n",
		        s, key, nptr, value, nm, value ? "" : "  <= memoized MISS (value=0)");
	}
	fprintf(stderr, "[CFMREG] cache: %u/10 slots populated. This pointer-keyed cache is one resolver "
	        "view; absence does not prove the name was never resolved elsewhere.\n", populated);

	// context+0x24 list: one CFM registration view. It is not a complete prepare census:
	// static-ROM resolution can return a real connection while this list remains anchor-only.
	// (Architect signature-grounded map: context = *(*(0x10053510)) [0x10053510 = TOC-0xb4];
	// list anchor = context+0x24 {head@+0,tail@+4}; doubly-linked entries {next@+0, prev@+4,
	// namelen@+0x1a hw, nameptr@+0x20 -> Str63, connID@+0x28, kind@+0x40 byte, locatorTV@+0x60}.)
	{
		uint32_t ctxp = ns_m18_diag_read32(0x10053510);
		uint32_t ctx  = (ctxp && ctxp != 0xffffffffu) ? ns_m18_diag_read32(ctxp) : 0;
		fprintf(stderr, "[CFMREG] --- context+0x24 registration view --- *(0x10053510)=0x%08x context=0x%08x\n",
		        ctxp, ctx);
		if (ctx && ctx != 0xffffffffu) {
			uint32_t anchor = ctx + 0x24;
			uint32_t entry = ns_m18_diag_read32(anchor + 0);
			fprintf(stderr, "[CFMREG]  anchor=0x%08x head=0x%08x tail=0x%08x\n",
			        anchor, entry, ns_m18_diag_read32(anchor + 4));
			uint32_t se = 0;
			for (uint32_t i = 0; entry && entry != 0xffffffffu && entry != anchor && i < 64; i++) {
				uint32_t nptr = ns_m18_diag_read32(entry + 0x20);
				uint32_t nlen = ns_m18_diag_read32(entry + 0x18) & 0xffff;   // halfword @+0x1a
				uint32_t kind = (ns_m18_diag_read32(entry + 0x40) >> 24) & 0xff;
				char nm[72]; ns_m18_cfm_pascal(nptr, nm, sizeof(nm));
				fprintf(stderr, "[CFMREG]  S[%u] entry=0x%08x namelen=%u kind=%u nameptr=0x%08x name=\"%s\"\n",
				        i, entry, nlen, kind, nptr, nm);
				se++;
				entry = ns_m18_diag_read32(entry + 0);   // next
			}
			fprintf(stderr, "[CFMREG] context+0x24: %u fragment entr(y/ies). Absence here does not "
			        "prove recursive prepare or static-ROM resolution did not run.\n", se);
		} else {
			fprintf(stderr, "[CFMREG] context+0x24: context NULL.\n");
		}
	}

	// STORE +0x1c: the fragment list the CONNECT RESOLVER search (0x500e3894) actually walks
	// (#101, 2026-07-02; live-verified by AbiGrounder). Head cell = guest 0x1004d0dc =
	// [locatorctx 0x1004d0c0 + 0x1c]. Search bails empty at 0x500e3928 (=> -2804) when this is 0.
	// Node: next@+0, kind byte@+8, LOCATION/version@+0x10, namelen hw@+0x1e, Str63 name@+0x20,
	// members@+0x34. This is one locator-kind list, not the only resolver source. An empty list
	// cannot explain a transaction that was satisfied by the static-ROM locator.
	{
		const uint32_t LOCCTX_HEAD = 0x1004d0dcu;
		uint32_t node = ns_m18_diag_read32(LOCCTX_HEAD);
		fprintf(stderr, "[CFMREG] --- resolver store (+0x1c list, head cell 0x%08x) --- *(head)=0x%08x%s\n",
		        LOCCTX_HEAD, node,
		        (!node || node == 0xffffffffu) ? " — EMPTY" : "");
		uint32_t rn = 0;
		for (uint32_t i = 0; node && node != 0xffffffffu && i < 64; i++) {
			uint32_t kind    = (ns_m18_diag_read32(node + 8) >> 24) & 0xff;
			uint32_t namelen = ns_m18_diag_read32(node + 0x1c) & 0xffff;   // halfword @ +0x1e
			uint32_t body    = ns_m18_diag_read32(node + 8);              // node+8 = prepared body cell
			// Str63 name lives IN the node at +0x20 (len byte then chars).
			char nm[72]; ns_m18_cfm_pascal(node + 0x20, nm, sizeof(nm));
			fprintf(stderr, "[CFMREG]  L[%u] node=0x%08x kind=%u namelen=%u node+8(body)=0x%08x name=\"%s\"\n",
			        i, node, kind, namelen, body, nm);
			rn++;
			node = ns_m18_diag_read32(node + 0);   // next
		}
		fprintf(stderr, "[CFMREG] resolver +0x1c view: %u node(s). Empty means this locator-kind "
		        "contributes no candidates; other locator kinds may still resolve the name.\n", rn);
	}
}
/* #2588: the registered name. The body's guest links go through ns_m18_diag_read32(),
 * and a refused read is reported here instead of faulting; healthy output is unchanged. */
static void ns_m18_cfmreg_dump(void) {
	const uint64_t before = s_ns_diag_refused;
	ns_m18_cfmreg_dump_body();
	ns_m18_diag_refusal_note("[CFMREG]", before);
}
void ns_m18_cfmreg_dump_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_CFMREG_DUMP");
	if (e && *e && strcmp(e, "0")) {
		s_cfmreg_head_cell = (uint32_t)strtoul(e, NULL, 0);
		armed = 1;
		atexit(ns_m18_cfmreg_dump);
		fprintf(stderr, "[CFMREG] armed (NS_M18_CFMREG_DUMP=%s -> head cell 0x%08x): atexit walk of the "
		        "CFM global search-order locator registry\n", e, s_cfmreg_head_cell);
	} else {
		armed = 0;
	}
}

// NS_M18_MEM_SCAN=tag[,tag...] — GENERIC atexit guest-RAM 4-char-tag scanner (#101 tooling,
// 2026-07-04). Default-OFF. Replaces the two-boot hand lldb census with one zero-lldb boot:
// on exit, sweeps the guest-RAM bands Fable scanned by hand (0..0xc00000 and 0x01000000..
// 0x14000000) for each ASCII tag (e.g. 'pwpc','ncod','cfrg') and prints, per hit,
//   [MEM-SCAN] tag=XXXX guest=0xADDR host=0xADDR
// plus the 16 bytes around the hit. Tags are matched as raw big-endian ASCII bytes in guest
// RAM (a 'pwpc' tag = bytes 'p','w','p','c'), UNALIGNED. Guest->host is NATMEM_OFFSET+ea.
//
// Safety: requested pages are copied through the kernel into bounded local buffers before
// scanning. A refused copy is not called unmapped, protected, nonresident, or absent. This
// avoids the old mincore-then-dereference race and keeps copyability distinct from guest VM
// residency. Adjacent pages are copied sequentially, so a boundary hit proves the assembled
// copied bytes rather than one atomic guest snapshot. Hits are capped per tag (256). Gate-off
// = zero cost (early return).
#define NS_M18_MEM_SCAN_MAX_TAGS 16
#define NS_M18_MEM_SCAN_CAP      256
struct ns_m18_mem_scan_band { uint32_t lo, hi; };
static char     s_mem_scan_tags[NS_M18_MEM_SCAN_MAX_TAGS][4];
static uint32_t s_mem_scan_ntags = 0;

static bool ns_m18_mem_scan_copy(void *, uint32_t ea, uint8_t *out)
{
	return ns_mem_scan_copy_host_page((uint64_t)NATMEM_OFFSET + ea, out);
}

struct NsMemScanReport { uint32_t *hits; };
static void ns_m18_mem_scan_hit(void *opaque, unsigned tag, uint32_t ea,
	uint32_t context_ea, const uint8_t *context, size_t context_n)
{
	NsMemScanReport *report = static_cast<NsMemScanReport *>(opaque);
	const char *tg = s_mem_scan_tags[tag];
	fprintf(stderr, "[MEM-SCAN] tag=%c%c%c%c guest=0x%08x host=0x%llx\n",
		tg[0], tg[1], tg[2], tg[3], ea,
		(unsigned long long)((uint64_t)NATMEM_OFFSET + ea));
	char line[80]; int n = 0;
	for (size_t i = 0; i < context_n; ++i)
		n += snprintf(line + n, sizeof(line) - n, "%02x ", context[i]);
	fprintf(stderr, "[MEM-SCAN]   ctx@0x%08x: %s\n", context_ea, line);
	if (report->hits[tag] + 1 == NS_M18_MEM_SCAN_CAP)
		fprintf(stderr, "[MEM-SCAN] tag=%c%c%c%c CAP %u reached -- further hits suppressed\n",
			tg[0], tg[1], tg[2], tg[3], (unsigned)NS_M18_MEM_SCAN_CAP);
}

static void ns_m18_mem_scan(void) {
	static int done = 0; if (done) return; done = 1;   // atexit + crash-path idempotent
	if (!s_mem_scan_ntags) return;
	static const struct ns_m18_mem_scan_band bands[] = {
		{ 0x00000000u, 0x00c00000u },
		{ 0x01000000u, 0x14000000u },
	};
	uint32_t hits[NS_M18_MEM_SCAN_MAX_TAGS];
	for (uint32_t t = 0; t < s_mem_scan_ntags; t++) hits[t] = 0;
	NsMemScanStats stats = {};
	NsMemScanReport report = { hits };
	fprintf(stderr, "[MEM-SCAN] ===== guest-RAM tag scan (atexit; bands 0..0xc00000, "
	        "0x01000000..0x14000000; kernel-copied pages only) =====\n");
	for (uint32_t b = 0; b < sizeof(bands)/sizeof(bands[0]); b++)
		ns_mem_scan_pages(bands[b].lo, bands[b].hi, s_mem_scan_tags,
			s_mem_scan_ntags, hits, NS_M18_MEM_SCAN_CAP, ns_m18_mem_scan_copy,
			NULL, ns_m18_mem_scan_hit, &report, &stats);
	for (uint32_t t = 0; t < s_mem_scan_ntags; t++)
		fprintf(stderr, "[MEM-SCAN] tag=%c%c%c%c: %u hit(s)%s\n",
		        s_mem_scan_tags[t][0], s_mem_scan_tags[t][1], s_mem_scan_tags[t][2],
		        s_mem_scan_tags[t][3], hits[t], hits[t] >= NS_M18_MEM_SCAN_CAP ? " (capped)" : "");
	fprintf(stderr, "[MEM-SCAN] PAGES considered=%llu copied=%llu refused=%llu "
	        "unit=kernel-checked-4KiB-copy (not mapping/residency)\n",
		(unsigned long long)stats.considered, (unsigned long long)stats.copied,
		(unsigned long long)stats.refused);
	fprintf(stderr, "[MEM-SCAN] COMPLETE status=scan-finished coverage=%s "
	        "copied_pages=%llu refused_pages=%llu\n",
		stats.refused == 0 ? "complete" : "incomplete",
		(unsigned long long)stats.copied, (unsigned long long)stats.refused);
}

void ns_m18_mem_scan_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_MEM_SCAN");
	if (e && *e && strcmp(e, "0")) {
		// Parse comma-separated 4-char tags; skip malformed (not exactly 4 chars).
		const char *p = e;
		while (*p && s_mem_scan_ntags < NS_M18_MEM_SCAN_MAX_TAGS) {
			const char *q = p; int len = 0;
			while (q[len] && q[len] != ',') len++;
			if (len == 4) {
				for (int i = 0; i < 4; i++) s_mem_scan_tags[s_mem_scan_ntags][i] = p[i];
				s_mem_scan_ntags++;
			} else {
				fprintf(stderr, "[MEM-SCAN] skipping malformed tag (need exactly 4 chars): \"%.*s\"\n", len, p);
			}
			p = q[len] ? q + len + 1 : q + len;
		}
		armed = (s_mem_scan_ntags > 0) ? 1 : 0;
		if (armed) {
			atexit(ns_m18_mem_scan);
			fprintf(stderr, "[MEM-SCAN] armed (NS_M18_MEM_SCAN=%s -> %u tag(s)): atexit guest-RAM tag scan\n",
			        e, s_mem_scan_ntags);
		}
	} else {
		armed = 0;
	}
}

// ns_m18_probe_emit_field(): shared NS_PROBE_PC field emitter (diag-loop-v2 Q2).
// The two near-identical probe clusters in powerpc_cpu::execute() (the JIT and the
// interpreter dispatch paths) used to inline this byte-for-byte and could drift;
// both now call this so behavior stays identical. Emits one field to stderr:
// symbolized GPR / memory word (value-symbolize guarded per Q1), plus the EMU-page
// low-mem regime read for sub-0x3000 EAs.
void ns_m18_probe_emit_field(const probe_field &f, powerpc_cpu *cpu)
{
	if (f.type == PROBE_GPR) {
		uint32_t gv = (uint32_t)cpu->gpr(f.value);
		const char *gn = ns_m18_symbolize_value(gv);  // codex: ADDRESS-CODEX.md
		fprintf(stderr, " r%u=0x%08x", f.value, gv);
		if (gn) fprintf(stderr, " (%s)", gn);
	} else if (f.type == PROBE_MEM) {
		// M1: refuse side-effecting device reads (§2b).
		if (vm_is_mmio(f.value)) {
			fprintf(stderr, " [0x%08x]=<MMIO-refused>", f.value);
		} else {
			// No bounds check: unmapped address will SIGSEGV (developer tool)
			uint32_t val = vm_read_memory_4(f.value);
			const char *an = ns_m18_symbolize(f.value);         // field ADDRESS: unguarded
			const char *vn = ns_m18_symbolize_value(val);       // codex: ADDRESS-CODEX.md
			fprintf(stderr, " [0x%08x%s%s]=0x%08x%s%s",
			        f.value, an ? " " : "", an ? an : "",
			        val, vn ? " " : "", vn ? vn : "");
			// low-mem regime-aware reader. No-op on main (weak
			// ns_m18_natmem_emu_base=0); B2 activates the 68k private
			// NATMEM_EMU page. ADDRESS-CODEX.md.
			if (f.value < 0x3000 && ns_m18_natmem_emu_base) {
				// EMU-page VALUE (what the 68k actually reads), byte-swapped to guest order.
				uint32_t hw = *(volatile uint32_t *)(uintptr_t)ns_m18_guest_host_addr(f.value);
				fprintf(stderr, "(EMU=0x%08x)", __builtin_bswap32(hw));
			}
		}
	} else if (f.type == PROBE_CR) {
		fprintf(stderr, " CR=0x%08x", cpu->get_register(powerpc_registers::CR).i);
	} else if (f.type == PROBE_XER) {
		fprintf(stderr, " XER=0x%08x", cpu->get_register(powerpc_registers::XER).i);
	} else if (f.type == PROBE_LR) {
		/* Sample LR at the requested entry seam; a downstream callback replaces
		 * it before a sink-side watch can identify the caller. */
		fprintf(stderr, " LR=0x%08x", cpu->get_register(powerpc_registers::LR).i);
	} else if (f.type == PROBE_BT) {
		/* PowerPC ABI frames store the previous SP at [sp] and the caller's
		 * saved LR at [sp+8]. This bounded, RAM-guarded walk names a native
		 * NDRV call chain in one boot; repeatedly following the live LR one
		 * address per boot was both slow and prone to mistaking an internal
		 * helper return for the external caller. The live LR is still printed
		 * separately because it has not necessarily been spilled at entry. */
		uint32_t sp = (uint32_t)cpu->gpr(1);
		fprintf(stderr, "\n  bt live_lr=0x%08x", cpu->get_register(powerpc_registers::LR).i);
		for (unsigned frame = 0; frame < 16; frame++) {
			if (sp < RAMBase || (uint64_t)sp + 12u > (uint64_t)RAMBase + RAMSize) {
				fprintf(stderr, "\n    #%u sp=0x%08x <outside-RAM>", frame, sp);
				break;
			}
			const uint32_t next = vm_read_memory_4(sp);
			const uint32_t saved_lr = vm_read_memory_4(sp + 8u);
			fprintf(stderr, "\n    #%u sp=0x%08x saved_lr=0x%08x", frame, sp, saved_lr);
			if (next <= sp || next < RAMBase ||
			    (uint64_t)next + 12u > (uint64_t)RAMBase + RAMSize) {
				fprintf(stderr, " next=0x%08x <end>", next);
				break;
			}
			sp = next;
		}
		fprintf(stderr, "\n");
	} else {
		// PROBE_MEM_REG: [rN:SIZE] — dump SIZE bytes from address in gpr(N)
		uint32_t base_addr = (uint32_t)cpu->gpr(f.value);
		uint32_t sz = f.size;
		fprintf(stderr, "\n  mem[r%u=0x%08x +0x0000..+0x%04x]:",
		        f.value, base_addr, sz);
		uint32_t nwords = (sz + 3) / 4;
		for (uint32_t wi = 0; wi < nwords; wi++) {
			if ((wi & 7) == 0)
				fprintf(stderr, "\n    +0x%04x:", wi * 4);
			if (vm_is_mmio(base_addr + wi * 4)) { fprintf(stderr, " <refused>"); continue; }
			uint32_t val = vm_read_memory_4(base_addr + wi * 4);
			fprintf(stderr, " %08x", val);
		}
		fprintf(stderr, "\n");
	}
}
probe_entry s_probes[PROBE_MAX];
int s_probe_count = -1; // -1 = not yet parsed
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static bool s_probe_summary_registered = false;
#endif
/* LIVENESS (#1256). Counts executions of the block-entry probe lane itself, so a
 * visits=0 row can be told apart from a run where that lane never executed. Only
 * touched when at least one probe is armed, so an unset NS_PROBE_PC pays nothing. */
uint64_t s_probe_lane_obs = 0;

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static void ns_probe_summary_atexit(void)
{
	/* State the liveness verdict BEFORE the per-target rows. NS_PROBE_PC fires
	 * only at JIT block-entry; on a run that stays in the interpreter, in the 68k
	 * arena, or in chained JIT that never re-enters the dispatch hook, every row
	 * below would read visits=0 and be indistinguishable from a true "target never
	 * executed". It is not a negative — it is a non-measurement. */
	if (s_probe_count > 0 && s_probe_lane_obs == 0)
		fprintf(stderr,
		        "[PROBE-SUM] VOID: positive control \"any NS_PROBE_PC block-entry hook "
		        "execution\" never fired (lane observations=0) — every visits=0 below is "
		        "UNMEASURED, not a MISS\n");
	else if (s_probe_count > 0)
		fprintf(stderr, "[PROBE-SUM] LIVENESS: block-entry lane ran %llu time(s); a "
		        "visits=0 row below IS a true negative for that PC\n",
		        (unsigned long long)s_probe_lane_obs);
	/* A missing sampled line used to be ambiguous: it could mean zero visits or
	 * merely that the reader missed/truncated the log. Emit every armed target,
	 * including an explicit zero, so NS_PROBE_PC can satisfy the same-run
	 * positive-control rule without adding a purpose-specific counter. */
	for (int i = 0; i < s_probe_count; i++) {
		const probe_entry &p = s_probes[i];
		if (p.gate_always)
			fprintf(stderr,
			        "[PROBE-SUM] 0x%08x visits=%llu gate=always matches=%u\n",
			        p.pc, (unsigned long long)p.visits, p.gate_hits);
		else if (p.gate_lr)
			fprintf(stderr,
			        "[PROBE-SUM] 0x%08x visits=%llu gate=lr=0x%08x matches=%u\n",
			        p.pc, (unsigned long long)p.visits, p.gate_val, p.gate_hits);
		else if (p.gate_reg >= 0)
			fprintf(stderr,
			        "[PROBE-SUM] 0x%08x visits=%llu gate=r%d=0x%08x matches=%u\n",
			        p.pc, (unsigned long long)p.visits, p.gate_reg,
			        p.gate_val, p.gate_hits);
		else
			fprintf(stderr, "[PROBE-SUM] 0x%08x visits=%llu\n",
			        p.pc, (unsigned long long)p.visits);
	}
}
#endif

// NS_DR_R24_RING=1: capture-only telemetry (M6a Wave 2 recon). Records the
// 68k PC (DR-emulator convention: guest r24) at every JIT dispatcher block
// entry, ring-buffered, deduped against the last recorded value so loop
// ping-pong does not flood the ring. Dumped via atexit (pairs with
// NS_TERM_DUMP=1 so a timeout-killed boot still dumps). Zero cost when the
// env var is unset (-1 -> parse once -> 0 forever, same pattern as probes).
// ⚠ SCOPE: r24 is the INTERPRETER-side 68k PC (prefetch+2 — the executing
// instruction is r24-2), sampled at the fixed-ROM dispatcher. The ROM's other
// 68k engine, the dynamic recompiler, runs cache-to-cache once its call sites
// link and NEVER re-enters that dispatcher, so this ring cannot observe its
// steady state. Whether the recompiler is armed is a measurement, not a given;
// see docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md.
#define R24RING_SIZE (1u<<21)  /* 2M entries = ~2 probe cycles at instr granularity */
static uint32_t s_r24ring[R24RING_SIZE];
// Per-slot suppressed-repeat count (instrument-batch item 4): the last-4 dedup
// was MASKING recurrence evidence (the Q-F4 confound — an A/B/A/B loop records
// A and B once, then silently swallows every later recurrence). Each suppression
// now increments the matched slot's count; the dump prints "PC*count" when the
// count exceeds 1 (count = 1 + number of suppressed dispatcher-entry repeats,
// covering BOTH consecutive same-r24 dispatches and last-4 loop suppression).
static uint32_t s_r24ring_cnt[R24RING_SIZE];
static uint32_t s_r24ring_idx = 0;       // monotonically increasing; wraps modulo size at use
static uint32_t s_r24_last = 0;
static uint32_t s_r24_last_slot = 0;     // ring slot holding s_r24_last (valid when idx > 0)
static int s_r24ring_enabled = -1;       // -1 unparsed, 0 off, 1 on

// Canonical genuine-68k-fetch discriminator (shared by the r24-deref probes).
// A running PPC block INSIDE the DR emulator-code arena means r24 is a LIVE 68k
// PC. OUTSIDE it (an NK RESUME of a non-DR PPC context, or a native/A-trap
// excursion) r24 is a STALE register — NOT a valid 68k PC — and must NEVER drive
// a memory deref. Firing an r24-edge-triggered probe on a stale r24 was the
// mechanism behind the NS_PROBE_68K SIGSEGV (EXIT=139) in System-RAM: a stale
// r24 matched the armed target and the downstream deref / disassembler walk
// faulted on garbage. Same window REACH_ARENA/T68K_ARENA already use.
// NS_DR_ARENA_LO, NS_DR_ARENA_HI, and static inline ns_dr_r24_live(uint32_t bpc)
// live in ppc-cpu-observers.hpp to avoid cross-TU call overhead on hot dispatch paths.

// NS_PROBE_68K_ALLBANDS widening (#137/#311 milestone-5 tooling). By milestone-5
// the DR emulates 68k as OUT-OF-ARENA PPC (bpc no longer in [0x68060000,0x68070000)),
// so ns_dr_r24_live(bpc) is false and the arena-gated NS_PROBE_68K goes 0-hit even
// though r24 IS a genuine 68k PC (proven: the r24 ring, which is arena-UNgated, shows
// the ROM 68k loader 0x500019xx run). To let the probe follow that execution SAFELY,
// the opt-in all-bands mode replaces the arena gate with a PLAUSIBILITY gate on r24:
// only treat r24 as a 68k PC when it lands in a band the boot actually executes 68k
// from. This bounds the historical stale-r24 hazard — during a genuine NK RESUME of a
// non-DR PPC context r24 is a stale register, but such a value almost never lands in a
// live 68k execution band AND equals the armed target AND edge-transitions to it. The
// register-field dump reads only r->gpr[] (never faults); memory-window fields carry
// the SAME exposure as the in-arena path (user's responsibility), so this adds no new
// crash surface for the register-only probes the tool is used with. Bands, low->high:
//   ROM      [0x50000000,0x50400000)  low-ROM 68k code (Toolbox / drivers / the loader)
//   Sys-RAM  [0x00001000,0x20000000)  68k executing out of System heap / low RAM (iRAM)
// Both bands sit strictly below the DR arena (0x68xxxxxx) and the MMIO window, so a
// stale high pointer can never satisfy the gate.
bool ns_r24_plausible_68k(uint32_t r24) {
	if (r24 >= 0x50000000u && r24 < 0x50400000u) return true;   // low-ROM 68k
	if (r24 >= 0x00001000u && r24 < 0x20000000u) return true;   // System/low RAM 68k
	return false;
}

// ---------------------------------------------------------------------------
// [PROGRESS-HWM] — the un-foolable "the GUEST actually moved" metric.
//
// The recurring failure this closes: agents/coordinator repeatedly read PPC-side
// PLUMBING churn (NK blocks, dec_expiries, HOT-PC samples) as "the boot advanced"
// while the 68k guest PC (r24) was pinned at a SysError sink. There was no signal
// that ONLY rises when the guest executes NEW 68k code.
//
// This maintains a monotonic HIGH-WATER MARK of DISTINCT 68k instruction PCs (r24)
// retired, gated on ns_dr_r24_live(bpc) so a stale/native r24 can never inflate it.
// A sink spins over a tiny cycle of already-seen PCs -> hwm is flat; only forward
// progress into unseen 68k code raises it. Emitted as "[PROGRESS hwm=N]" on the
// HEAVY heartbeat suffix and at atexit.
//
// Canonicalization: we count DISTINCT r24 VALUES, not true block leaders. r24 is the
// DR's 68k PC at prefetch+2 (see tools/ss-r24-leaders.py), so this slightly OVER-counts
// vs unique leaders — but it is monotonic and plumbing-immune, which is all the metric
// needs. True leader-canonicalization would cost a ROM decode in the hot path; the proxy
// is deliberate (documented per the task).
//
// Storage: open-addressing hash set (linear probe) over a power-of-two table, EMPTY =
// 0xffffffff (never a live 68k PC). Distinct 68k leaders to the current park number in
// the tens of thousands, well under the 1M-slot (4MB) capacity; if the table ever
// saturates we simply stop inserting (hwm plateaus — still monotonic, never wrong-high).
//
// Default-ON (opt out with NS_M18_PROGRESS_HWM=0). Cost on the hot path: two branches
// (arena gate + consecutive-r24 dedup) per DR dispatch, and a single hash insert only
// when r24 changes to an unseen value. The JIT opcode harness never enters the DR arena
// (ns_dr_r24_live is false for harness blocks) so test-jit REGDUMPs are byte-identical.


// NS_DR_R24_STREAM=/path (default-off): non-wrapping stream-to-file twin of the
// r24 ring. Emits the SAME deduped genuine-transition records in the SAME compact
// " %08x" token format the QEMU r24 ring (qemu-r24-plugin.c, "[R24RING-QEMU]")
// and r24-pathdiff.py / r24-runs.py already consume — so a HEAVY-vs-oracle 68k
// TRAJECTORY DIFF is one query instead of a probe safari. Unlike the fixed-size
// ring it NEVER wraps: every recorded transition is appended, so the full
// System-RAM 68k path survives to the 0x68067ed4 park. Line-buffered (8 tokens/
// line); flushed on the crash/atexit path. Enabling it also turns on the record
// path even when NS_DR_R24_RING is unset. Zero cost when unset.
static FILE    *s_r24stream_fp    = NULL;
static FILE    *s_r24opcode_fp    = NULL;   // optional relocation-neutral PC:opcode companion
int      s_r24stream_state = -1;  // -1 unparsed, 0 off, 1 on
static uint32_t s_r24stream_col   = 0;   // token column, for the 8-per-line wrap
static uint32_t s_r24opcode_col   = 0;
static uint32_t s_r24stream_last  = 0;   // last EMITTED token (consecutive-repeat dedup)
static bool     s_r24stream_have  = false;
static uint32_t s_r24stream_n     = 0;   // tokens emitted (for the end trailer)
static uint32_t s_r24stream_max   = 0;   // NS_DR_R24_STREAM_MAX; 0 = unlimited
static uint32_t s_r24stream_start = 0;   // NS_DR_R24_START_PC; 0 = record from boot
static uint32_t s_r24stream_start_bpc = 0; // NS_DR_R24_START_BLOCK_PC; PPC phase arm
static bool     s_r24stream_armed = true;
static bool     s_r24stream_start_host_shutdown = false;
static bool     s_r24stream_host_shutdown_seen = false;
/* #1148 occurrence scope.  It is deliberately a secondary diagnostic gate:
 * the stream still needs an explicit output path, and it opens only after the
 * receipt proved the exact post-publish continuation.  This prevents a
 * boot-global DR trace from being mislabeled as the VM continuation. */
static bool     s_r24stream_postpublish_receipt = false;
static bool     s_r24stream_postpublish_seen = false;
/* NS_DR_R24_STREAM_TMARK=<seconds> (default-off, #1151 68k-tail lane): interleave a
 * wall-clock marker line "[R24STREAM-T] t=<s since first token> n=<tokens>" into the
 * stream every <seconds>. The stream had NO clock, so "did the 68k grind for the whole
 * window or finish fast and park" could only be inferred from tick-PIH token counts.
 * Marker lines start with '[' like the header/trailer, which every existing consumer
 * (r24-pathdiff.py / r24-runs.py / ad-hoc loaders) already skips. Checked every 256
 * tokens so the hot path pays one counter test. Zero cost when unset. */
static double   s_r24stream_tmark   = 0.0;   // interval in seconds; 0 = off
static double   s_r24stream_t0      = 0.0;   // wall time of the first emitted token
static double   s_r24stream_tnext   = 0.0;   // next marker deadline
static inline double r24stream_now(void) {
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
extern "C" volatile uint32 ns_dr_host_shutdown_phase = 0;

extern "C" void ns_dr_input_trace_phase_arm(uint32 phase) {
	ns_dr_host_shutdown_phase = phase;
}

extern "C" void ns_dr_r24_stream_arm_host_shutdown(void) {
	ns_dr_input_trace_phase_arm(2);
	if (s_r24stream_state != 1 || !s_r24stream_start_host_shutdown ||
	    s_r24stream_host_shutdown_seen)
		return;
	s_r24stream_host_shutdown_seen = true;
	/* A host phase and an r24/block anchor are an AND contract.  Starting at the
	 * host request alone floods millions of normal event-loop transitions before
	 * Cuda delivers Power; retain the phase proof while waiting for the requested
	 * guest-side boundary. */
	if (s_r24stream_start == 0 && s_r24stream_start_bpc == 0)
		s_r24stream_armed = true;
	fprintf(stderr, "[R24STREAM] host shutdown request - phase reached%s\n",
	        s_r24stream_armed ? "; ARMED before Power down" : "; waiting for guest anchor");
}

// ADJACENCY-FAITHFUL. The stream's ONLY filter is collapsing CONSECUTIVE
// identical r24 (a busy-wait must not fill the disk). It deliberately does NOT
// share the ring's filters.
//
// It used to: r24stream_emit() was called from the BOTTOM of r24ring_record(),
// i.e. AFTER the ring's 4-deep "short-loop ping-pong" suppressor had already
// early-returned. So the stream silently inherited that suppressor and dropped
// any transition revisiting one of the last 4 PCs -- which is EVERY LOOP, and a
// loop (a gate, a scan, a busy-wait) is exactly the code a trajectory diff is
// aimed at. That made "what ran next?" unanswerable from our own stream while
// the QEMU oracle's stream (a SIBLING of its ring, not a child) stayed faithful,
// so we were diffing a lossy trace against a clean one. Wrong R4 result,
// 2026-07-14. The emit is now a SIBLING here too, called BEFORE the ring filters.
//
// PRESENCE vs ADJACENCY: the ring answers "did the guest ever execute X?" and is
// fine lossy. Only the stream may be used to answer "what ran next?".
// NS_DR_R24_START_PC=0xPC: suppress recording until the exact r24 anchor first
// appears, then include that anchor and every adjacency-faithful transition after
// it. This is the Sheep-side twin of the QEMU oracle's NS_R24_START_PC. A never-hit
// anchor warns at exit so an empty stream cannot be misread as an executed path.
//
// NS_DR_R24_START_BLOCK_PC=0xPC is the phase-local companion. Some investigations
// begin in a loaded PPC fragment whose address has no QEMU equivalent, then need
// the *next* shared-ROM 68k trajectory to derive a portable oracle anchor. Arming
// on the exact PPC block entry supplies only that capture boundary; it neither
// filters nor changes the r24 values subsequently recorded. If both start options
// are supplied, both must match on the same block entry. This avoids silently
// turning two independent phase claims into an OR condition.
// NS_DR_R24_STREAM_MAX=N: close the stream after N tokens. The boot runs on.
//
// A faithful stream has no ping-pong suppressor, so a 2-instruction ALTERNATING
// busy-wait (e.g. the 0x50009c9e <-> 0x50009ca4 wall) is not collapsed by the
// consecutive-repeat rule and floods the file -- measured 1.2 GB in 90s. That
// flood is the CORRECT behaviour (those transitions really did happen); it just
// has to be bounded. A forward diff only ever consumes the first few thousand
// records after its anchor, so cap it. Mirrors NS_R24_STREAM_MAX on the QEMU
// side. The [R24STREAM-END] trailer still marks a CLEAN close.
void r24stream_emit(uint32_t r24, uint32_t opcode, uint32_t block_pc) {
	if (s_r24stream_state != 1 || !s_r24stream_fp) return;
	if (s_r24stream_postpublish_receipt &&
	    !ns_m18_vm_postpublish_receipt_postanchor_active())
		return;
	if (s_r24stream_postpublish_receipt && !s_r24stream_postpublish_seen) {
		s_r24stream_postpublish_seen = true;
		fprintf(stderr,
		        "[R24STREAM] VM postpublish receipt reached - ARMED "
		        "(first genuine DR sample included)\n");
	}
	if (!s_r24stream_armed) {
		if (s_r24stream_start_host_shutdown && !s_r24stream_host_shutdown_seen)
			return;
		if ((s_r24stream_start && r24 != s_r24stream_start) ||
		    (s_r24stream_start_bpc && block_pc != s_r24stream_start_bpc))
			return;
		s_r24stream_armed = true;
		fprintf(stderr,
		        "[R24STREAM] start reached - ARMED (r24=0x%08x block=0x%08x; "
		        "first sample included)\n", r24, block_pc);
	}
	if (s_r24stream_have && r24 == s_r24stream_last) return;   // consecutive repeat ONLY
	s_r24stream_last = r24;
	s_r24stream_have = true;
	s_r24stream_n++;
	fprintf(s_r24stream_fp, " %08x", r24);
	if ((++s_r24stream_col & 7) == 0)
		fputc('\n', s_r24stream_fp);
	if (s_r24stream_tmark > 0.0 && (s_r24stream_n & 255u) == 1u) {
		const double now = r24stream_now();
		if (s_r24stream_t0 == 0.0) {
			s_r24stream_t0 = now; s_r24stream_tnext = now + s_r24stream_tmark;
			fprintf(s_r24stream_fp, "\n[R24STREAM-T] t=0.000 n=%u (first token; markers every %.3fs)\n",
			        s_r24stream_n, s_r24stream_tmark);
			s_r24stream_col = 0;
		} else if (now >= s_r24stream_tnext) {
			fprintf(s_r24stream_fp, "\n[R24STREAM-T] t=%.3f n=%u\n", now - s_r24stream_t0, s_r24stream_n);
			s_r24stream_col = 0;
			while (s_r24stream_tnext <= now) s_r24stream_tnext += s_r24stream_tmark;
		}
	}
	if (s_r24opcode_fp) {
		fprintf(s_r24opcode_fp, " %08x:%08x", r24, opcode);
		if ((++s_r24opcode_col & 7) == 0)
			fputc('\n', s_r24opcode_fp);
	}
	if (s_r24stream_max && s_r24stream_n >= s_r24stream_max) {
		fprintf(s_r24stream_fp, "\n[R24STREAM-END] tokens=%u capped=1\n", s_r24stream_n);
		fflush(s_r24stream_fp);
		fclose(s_r24stream_fp);
		s_r24stream_fp    = NULL;
		if (s_r24opcode_fp) {
			fprintf(s_r24opcode_fp, "\n[R24OPCODE-END] tokens=%u capped=1\n", s_r24stream_n);
			fflush(s_r24opcode_fp);
			fclose(s_r24opcode_fp);
			s_r24opcode_fp = NULL;
		}
		s_r24stream_state = 0;          // stop the record path; boot continues
		fprintf(stderr, "[R24STREAM] NS_DR_R24_STREAM_MAX=%u reached - stream closed "
		                "(boot continues)\n", s_r24stream_max);
	}
}

// The trailer is the TRUNCATION DISCRIMINATOR: a stream that ends without it was
// SIGKILLed (atexit/crash-flush never ran) and up to 64KB of tail is missing.
// NEVER diff a stream with no trailer -- a truncated tail reads as "the guest
// stopped here", which is a fabricated wall.
static void r24stream_flush(void) {
	if (!s_r24stream_fp) return;
	if ((s_r24stream_start || s_r24stream_start_bpc || s_r24stream_start_host_shutdown ||
	     s_r24stream_postpublish_receipt) &&
	    !s_r24stream_armed)
		fprintf(stderr,
		        "[R24STREAM] WARNING: start condition NEVER FIRED "
		        "(r24=0x%08x block=0x%08x) - stream is empty by construction\n",
		        s_r24stream_start, s_r24stream_start_bpc);
	if (s_r24stream_postpublish_receipt && !s_r24stream_postpublish_seen)
		fprintf(stderr,
		        "[R24STREAM] WARNING: VM postpublish receipt NEVER FIRED - "
		        "stream is empty by construction\n");
	fputc('\n', s_r24stream_fp);
	if (s_r24stream_tmark > 0.0 && s_r24stream_t0 != 0.0)
		fprintf(s_r24stream_fp, "[R24STREAM-T] t=%.3f n=%u (trailer)\n",
		        r24stream_now() - s_r24stream_t0, s_r24stream_n);
	fprintf(s_r24stream_fp, "[R24STREAM-END] tokens=%u\n", s_r24stream_n);
	fflush(s_r24stream_fp);
	if (s_r24opcode_fp) {
		fputc('\n', s_r24opcode_fp);
		fprintf(s_r24opcode_fp, "[R24OPCODE-END] tokens=%u\n", s_r24stream_n);
		fflush(s_r24opcode_fp);
	}
}

static void r24ring_dump_atexit(void) {
	uint32_t n = s_r24ring_idx < R24RING_SIZE ? s_r24ring_idx : R24RING_SIZE;
	uint32_t start = s_r24ring_idx < R24RING_SIZE ? 0 : s_r24ring_idx; // oldest entry
	fprintf(stderr, "[R24RING] %u transitions recorded (showing last %u, oldest first; PC*N = N-1 dedup-suppressed repeats)\n",
	        s_r24ring_idx, n);
	// Single buffered write: a per-value fprintf raced the timeout-kill and
	// truncated the dump mid-line on the first live capture.
	// Worst-case per record: " %08x*%u" = 9 + 11 chars.
	char *buf = (char *)malloc((size_t)n * 20 + n / 8 + 16);
	if (!buf) return;
	char *w = buf;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t slot = (start + i) % R24RING_SIZE;
		w += sprintf(w, " %08x", s_r24ring[slot]);
		if (s_r24ring_cnt[slot] > 1)
			w += sprintf(w, "*%u", s_r24ring_cnt[slot]);
		if ((i & 7) == 7) *w++ = '\n';
	}
	*w++ = '\n';
	fwrite(buf, 1, (size_t)(w - buf), stderr);
	fflush(stderr);
	free(buf);

	// Symbolized tail: the compact hex dump above is for machine parsing; this
	// readable tail names the last few 68k PCs via the ADDRESS-CODEX so the loop
	// is legible in the most-used tool. Last up to 24 ring entries, newest last,
	// one per line: "  %08x  %s" (%s = codex name or "").
	uint32_t tail = n < 24 ? n : 24;
	fprintf(stderr, "[R24RING-TAIL] last %u distinct 68k PCs (newest last), symbolized via ADDRESS-CODEX:\n", tail);
	for (uint32_t i = n - tail; i < n; i++) {
		uint32_t slot = (start + i) % R24RING_SIZE;
		uint32_t pc = s_r24ring[slot];
		// _if_primed, not the plain symbolizer: this loop also runs from the
		// SIGSEGV handler, where building the record table (thread-safe-static
		// guard + ~700 KB parse + thousands of allocations, and abort() on a bad
		// row) could deadlock on the malloc lock or kill the process outright --
		// losing the r24 dump on exactly the boots it exists for. r24ring_record()
		// primes the table when the ring arms, so this stays a pure read.
		const char *sym = ns_m18_symbolize_address_if_primed(pc);
		fprintf(stderr, "  %08x  %s\n", pc, sym ? sym : "");
	}
	fflush(stderr);
}

// Crash-path bridge (instrument-batch item 1; rewired instr-hardening item 3):
// atexit never runs on SIGSEGV, so the r24 ring was lost on exactly the boots
// that need it most. Originally this hook rode ppc_jit_dump_trace_ring(), which
// had TWO dump gaps (the recorded "no r24 dump on SIGSEGV" residue):
//   (a) mid-run trace dumps (NS_JIT_WATCH_ADDR change dumps, the stall dump,
//       NS_JIT_RING_DUMP_TRIGGER) consumed the once-shot, so a later real crash
//       printed nothing;
//   (b) the SIGSEGV handler called ppc_jit_dump_trace_ring() only AFTER
//       dump_registers()/dump_disassembly(), which can themselves re-fault —
//       a re-fault killed the process before the r24 flush was reached.
// Now: the SIGSEGV handler calls ppc_jit_r24ring_crash_flush() directly and
// EARLY (before the re-fault-prone dumps), and mid-run trace dumps no longer
// touch the r24 ring. Remaining honest gap: SIGTRAP (and any signal the
// sigsegv library does not route) still produces no dump — only
// SIGSEGV/SIGBUS-routed crashes and clean/SIGTERM exits (atexit) flush the
// ring. The once-guard means the atexit dump can still double-print after a
// handled crash that reaches exit — harmless, both are labeled.
static void a7trace_flush(void);   // #269 SP-trace: defined below, flushed here on crash
static void r24ring_dump_on_crash(void) {
	// Flush the non-wrapping stream FIRST (independent of the ring gate) so a
	// SIGSEGV still leaves a complete .txt for the trajectory diff.
	r24stream_flush();
	// #269: same guarantee for the A7 stack-pointer trace (default-off).
	a7trace_flush();
	static bool done = false;
	if (done || s_r24ring_enabled != 1) return;
	done = true;
	r24ring_dump_atexit();
}

extern "C" void ppc_jit_r24ring_crash_flush(void) {
	r24ring_dump_on_crash();
}

void r24ring_record(uint32_t r24, uint32_t opcode, uint32_t block_pc) {
	if (__builtin_expect(s_r24ring_enabled < 0, false)) {
		const char *e = getenv("NS_DR_R24_RING");
		s_r24ring_enabled = (e && atoi(e)) ? 1 : 0;
		if (s_r24ring_enabled)
			atexit(r24ring_dump_atexit);
		// Build the ADDRESS-CODEX table HERE, on the guest execution path, so the
		// dump's symbolized tail never has to build it inside a fault handler.
		// Unconditional: this block runs once, and the stream twin below shares
		// the same dump path. Cost is a one-off parse, not per-record work.
		ns_m18_prime_address_records();
		// NS_DR_R24_STREAM=/path: open the non-wrapping stream twin. Parsed in the
		// same lazy block so it shares the record path with the ring.
		const char *sp = getenv("NS_DR_R24_STREAM");
		s_r24stream_state = 0;
		const char *stm = getenv("NS_DR_R24_STREAM_TMARK");
		s_r24stream_tmark = (stm && *stm) ? atof(stm) : 0.0;
		const char *smax = getenv("NS_DR_R24_STREAM_MAX");
		s_r24stream_max = (smax && *smax) ? (uint32_t)strtoul(smax, NULL, 0) : 0;
		const char *sstart = getenv("NS_DR_R24_START_PC");
		s_r24stream_start = (sstart && *sstart) ? (uint32_t)strtoul(sstart, NULL, 0) : 0;
		const char *sstart_bpc = getenv("NS_DR_R24_START_BLOCK_PC");
		s_r24stream_start_bpc = (sstart_bpc && *sstart_bpc)
		        ? (uint32_t)strtoul(sstart_bpc, NULL, 0) : 0;
		const char *shost = getenv("NS_DR_R24_START_HOST_SHUTDOWN");
		s_r24stream_start_host_shutdown = shost && *shost && *shost != '0';
		s_r24stream_host_shutdown_seen = false;
		const char *spost = getenv("NS_M18_VM_POSTPUBLISH_R24");
		s_r24stream_postpublish_receipt = spost && *spost && *spost != '0';
		s_r24stream_postpublish_seen = false;
		s_r24stream_armed = s_r24stream_start == 0 && s_r24stream_start_bpc == 0 &&
		                      !s_r24stream_start_host_shutdown;
		if (sp && *sp) {
			s_r24stream_fp = fopen(sp, "w");
			if (s_r24stream_fp) {
				s_r24stream_state = 1;
				setvbuf(s_r24stream_fp, NULL, _IOFBF, 1 << 16);
				fprintf(s_r24stream_fp,
				        "[R24STREAM] non-wrapping genuine 68k-PC (r24) transition stream "
				        "(compatible with r24-pathdiff.py / r24-runs.py; token = deduped r24; "
				        "start-r24=0x%08x start-block=0x%08x host-shutdown=%u postpublish=%u)\n",
				        s_r24stream_start, s_r24stream_start_bpc,
				        s_r24stream_start_host_shutdown ? 1u : 0u,
				        s_r24stream_postpublish_receipt ? 1u : 0u);
				atexit(r24stream_flush);
			} else {
				fprintf(stderr, "[R24STREAM] WARNING: cannot open '%s' for write — stream disabled\n", sp);
			}
		}
		const char *opsp = getenv("NS_DR_R24_OPCODE_STREAM");
		if (s_r24stream_state == 1 && opsp && *opsp) {
			s_r24opcode_fp = fopen(opsp, "w");
			if (s_r24opcode_fp) {
				setvbuf(s_r24opcode_fp, NULL, _IOFBF, 1 << 16);
				fprintf(s_r24opcode_fp,
				        "[R24OPCODE] relocation-neutral companion; token = r24:live-r27; "
				        "start=0x%08x\n", s_r24stream_start);
			} else {
				fprintf(stderr,
				        "[R24OPCODE] WARNING: cannot open '%s' for write — companion disabled\n",
				        opsp);
			}
		}
	}
	if (!s_r24ring_enabled && s_r24stream_state != 1)
		return;
	// SIBLING, not child: emit to the adjacency-faithful stream BEFORE any of the
	// ring's record-dropping filters below can early-return. (See r24stream_emit.)
	r24stream_emit(r24, opcode, block_pc);
	if (r24 == s_r24_last) {
		// Consecutive repeat (same 68k PC across dispatcher entries): count it
		// on the slot that holds it. s_r24_last always lives in one of the
		// last-4 slots (it was either recorded there or matched there, and no
		// record has been added since), so the slot cannot have been recycled.
		if (s_r24ring_idx)
			s_r24ring_cnt[s_r24_last_slot]++;
		return;
	}
	// Suppress short-loop ping-pong: skip if r24 matches any of the last 4
	// recorded values (a 2-3 block loop would otherwise flood the ring) —
	// but count the suppressed recurrence on the matched slot.
	for (uint32_t k = 1; k <= 4 && k <= s_r24ring_idx; k++) {
		uint32_t slot = (s_r24ring_idx - k) % R24RING_SIZE;
		if (s_r24ring[slot] == r24) {
			s_r24_last = r24;
			s_r24_last_slot = slot;
			s_r24ring_cnt[slot]++;
			return;
		}
	}
	s_r24_last = r24;
	s_r24_last_slot = s_r24ring_idx % R24RING_SIZE;
	s_r24ring[s_r24_last_slot] = r24;
	s_r24ring_cnt[s_r24_last_slot] = 1;
	s_r24ring_idx++;
}


// ---------------------------------------------------------------------------
// NS_DR_A7_TRACE (#269 SP-tooling, default-OFF, HEAVY diagnostic): a 68k
// stack-pointer (A7) trajectory tracer twinning the r24 stream. Emits one
// compact record  "<seq> <68k_PC> <A7>"  per genuine 68k-instruction
// transition, so a HEAVY-vs-QEMU FIRST-DIVERGENCE diff (tools/ss-sp-divergence.py)
// can name the first wrong stack event — the round-2 advisory's core method fix
// ("no theory until you name the first divergent tuple (68k PC, A7, bytes)").
//
// A7 REGISTER — CONFIRMED BY DISASM (#269, live-arena NS_M18_PAGED_READ), NOT
// the codebase's widespread "A7 = gpr[23]" comments (those are a myth):
//   * reset continuation 0x6806e9b4: `lwz r1,0(r24)` loads the 68k reset SSP
//     (low-mem [0]) into PPC r1 (0x6806e9b8 `lwz r24,4(r24)` loads the reset PC).
//     0x6806e968 `li r23,0` CLEARS r23 (this is exactly why prior probes saw
//     "gpr[23] reads 0"). r23 is scratch, NOT A7.
//   * dispatch/exception path 0x6806d7cc: `sthu r4,-8(r1)` / `stw r24,2(r1)`
//     push the 68k exception frame onto r1; 0x6806d7b0 `stw r1,0x48(r31)` /
//     `lwz r1,0x4c(r31)` is the MixedMode SP-swap. r1 is the live 68k A7.
//   => 68k A7 = PPC gpr(1). The call sites pass gpr(1).
//
// The record fires ONLY when the running PPC block is inside the DR emulator
// arena [0x68060000,0x68070000) (ns_dr_r24_live) — outside it r24/r1 are stale
// PPC registers, not a live 68k PC/SP (the same false-positive that SIGSEGV'd
// the r24 68k probe). Deduped on r24 change (one record per 68k instruction).
// NS_DR_A7_TRACE_SPONLY=1 narrows to A7-DELTA records only (link/unlk/pea/jsr/
// bsr/rts/movem — the stack-affecting ops), keeping volume sane per the panel.
// Value forms: NS_DR_A7_TRACE=1 -> stderr; NS_DR_A7_TRACE=/path -> a non-wrapping
// file (line-buffered, flushed at atexit + on the SIGSEGV crash path). Zero cost
// when unset (-1 -> parse once -> 0 forever, same pattern as the r24 ring/stream).
// Gate-OFF is byte-identical (the record call is guarded on the -1->0 latch).
static int      s_a7trace_state    = -1;   // -1 unparsed, 0 off, 1 stderr, 2 file
static FILE    *s_a7trace_fp       = NULL;
static int      s_a7trace_sponly   = 0;    // 1 = emit only when A7 changed
static uint32_t s_a7trace_seq      = 0;    // monotonic transition ordinal
static uint32_t s_a7trace_last_r24 = 0;
static uint32_t s_a7trace_last_a7  = 0;
static int      s_a7trace_have     = 0;

static void a7trace_flush(void) {
	if (s_a7trace_fp && s_a7trace_fp != stderr) fflush(s_a7trace_fp);
}

void a7trace_record(uint32_t r24, uint32_t a7, uint32_t bpc) {
	if (__builtin_expect(s_a7trace_state < 0, false)) {
		const char *e = getenv("NS_DR_A7_TRACE");
		s_a7trace_state = 0;
		if (e && *e && strcmp(e, "0")) {
			if (!strcmp(e, "1")) {
				s_a7trace_state = 1; s_a7trace_fp = stderr;
			} else {
				s_a7trace_fp = fopen(e, "w");
				if (s_a7trace_fp) {
					s_a7trace_state = 2;
					setvbuf(s_a7trace_fp, NULL, _IOFBF, 1 << 16);
				} else {
					fprintf(stderr, "[A7TRACE] WARNING: cannot open '%s' — falling back to stderr\n", e);
					s_a7trace_state = 1; s_a7trace_fp = stderr;
				}
			}
			const char *sp = getenv("NS_DR_A7_TRACE_SPONLY");
			s_a7trace_sponly = (sp && atoi(sp)) ? 1 : 0;
			fprintf(s_a7trace_fp,
			        "# ns-dr-a7-trace v1  A7=gpr(1) (disasm-confirmed #269; NOT gpr23)  "
			        "columns: seq 68k_pc a7  sponly=%d\n", s_a7trace_sponly);
			atexit(a7trace_flush);
		}
	}
	if (s_a7trace_state == 0) return;
	// Genuine-68k gate: only when the running PPC block is inside the DR arena,
	// where r24 is a live 68k PC and r1 is the live 68k A7 (same discriminator
	// the r24 68k probes use to reject stale-register A-trap excursions).
	if (!ns_dr_r24_live(bpc)) return;
	// Consecutive-dedup: one record per 68k-instruction boundary (r24 change).
	if (s_a7trace_have && r24 == s_a7trace_last_r24) return;
	// SP-only mode: skip transitions where A7 did not move (non-stack ops), but
	// still advance the PC-dedup cursor so the next distinct PC is evaluated.
	if (s_a7trace_sponly && s_a7trace_have && a7 == s_a7trace_last_a7) {
		s_a7trace_last_r24 = r24;
		return;
	}
	fprintf(s_a7trace_fp, "%u %08x %08x\n", s_a7trace_seq++, r24, a7);
	s_a7trace_last_r24 = r24;
	s_a7trace_last_a7  = a7;
	s_a7trace_have     = 1;
}

// ---------------------------------------------------------------------------
// NS_M18_JSR_LEDGER (#1151) — a SINGLE-EVENT ordered ledger for one 68k window.
// ===========================================================================
// WHY IT EXISTS. Two lanes circled "did the single `jsr ([ExpandMem+$26e])` at
// 0x5000ee8e ever return?" and neither could close it, because every instrument
// that touched it COUNTS. A counter cannot separate "5,663 returns" from
// "5,662 returns plus one hang": the hung call contributes at most +1 against a
// structural noise floor of 3-4 (I1151-NATIVE-CALLOUT-5018792C.md §9b).
//
// WHAT IT DOES INSTEAD. It records, IN ORDER and WITH WALL CLOCK, every 68k-PC
// transition inside a small configured 68k window, keeping the LAST 256 in a
// ring plus per-PC totals; it latches the 68k A7 the FIRST and LAST time r24
// equals a nominated PC; and at exit it reads the guest stack at that latched
// A7. Three independent single-event readings come out of one run:
//
//   (1) ORDER      — the ring tail: is the last thing that ever happened in the
//                    window the `jsr`, with a multi-second gap to process exit?
//   (2) STACK      — is the longword at (A7_at_jsr - 4) still the jsr's return
//                    address? A live `jsr` frame pins it there; nested interrupt
//                    frames push BELOW it, so it survives for the frame's life.
//                    If the jsr returned, SP is back at A7_at_jsr and the very
//                    next push (`bsr.w 0x5000eece` at 0x5000ee90) overwrites it.
//   (3) DURATION   — wall gap between the latched jsr and process exit.
//
// LANE HOSTING (hand-derived; the audit tool cannot see inline block hooks).
// The two call sites are the DR dispatch hooks in powerpc_cpu::execute at the
// interpreter-uncached site and the legacy-JIT fast-dispatch site, placed
// immediately beside probe68k_check() and OUTSIDE the ns_m18_block_observers_armed()
// banks — deliberately, because the block-observers family's post-publish zero is
// a documented NON-MEASUREMENT. Self-gated on s_jsrl_state, like NS_PROBE_68K.
//
// GATE. r24 must lie in the configured window. bpc is RECORDED, never gated on:
// ns_dr_r24_live() is arena-only [0x68060000,0x68070000) and by milestone-5 the
// DR runs 68k as out-of-arena PPC, so an arena gate would silently drop exactly
// the lane the question lives on. A stale register landing inside a 112-byte ROM
// window AND edge-transitioning is the residual false-positive risk; every row
// carries its bpc so provenance is auditable after the fact.
//
// SYNTAX
//   NS_M18_JSR_LEDGER=<lo>-<hi>[:<latchpc>]     hex, 0x optional
//   NS_M18_JSR_LEDGER=1                          the #1151 default:
//                                                0x5000ee58-0x5000eec8:0x5000ee90
//   NS_M18_JSR_LEDGER_SELFTEST=1                 run the ring self-test at arm time
//                                                (proves linked AND invoked), then
//                                                reset and record for real.
// Default-OFF; zero cost unset (-1 -> parse once -> 0 forever). Read-only: it
// never writes guest memory and never changes control flow.
// NOTE on the r24 word+2 convention: while the DR executes the 68k word at X,
// r24 reads X+2. That is WHY this is a window and not a point probe — the dump
// prints raw r24 values and lets the reader apply the convention, instead of
// baking a +2 assumption into the gate.
#define JSRL_RING   256
#define JSRL_PCTAB   64
struct jsrl_ev { uint32_t seq; uint32_t r24; uint32_t a7; uint32_t bpc; double t; };
int      s_jsrl_state   = -1;   // -1 unparsed, 0 off, 1 armed
static uint32_t s_jsrl_lo      = 0;
static uint32_t s_jsrl_hi      = 0;
static uint32_t s_jsrl_latchpc = 0;
static jsrl_ev  s_jsrl_ring[JSRL_RING];
static uint64_t s_jsrl_n       = 0;    // total in-window transitions
static uint32_t s_jsrl_prev    = 0;
static int      s_jsrl_have    = 0;
static uint32_t s_jsrl_pc[JSRL_PCTAB];
static uint64_t s_jsrl_pcn[JSRL_PCTAB];
static int      s_jsrl_pcs     = 0;
static uint64_t s_jsrl_pc_over = 0;    // transitions that did not fit the PC table
static double   s_jsrl_t0      = 0.0;
static int      s_jsrl_first_done = 0;
static jsrl_ev  s_jsrl_first;          // FIRST r24==latchpc
static jsrl_ev  s_jsrl_last;           // LAST  r24==latchpc
static uint64_t s_jsrl_latch_n = 0;

static uint32_t s_jsrlw_lo = 0, s_jsrlw_hi = 0;
static uint64_t s_jsrlw_n  = 0;
static double   s_jsrlw_first = 0.0, s_jsrlw_last = 0.0;
static uint32_t s_jsrlw_prev = 0; static int s_jsrlw_have = 0;
static uint32_t s_jsrlw_last_r24 = 0, s_jsrlw_last_bpc = 0;


static double jsrl_now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void jsrl_reset(void) {
	s_jsrl_n = 0; s_jsrl_prev = 0; s_jsrl_have = 0;
	s_jsrl_pcs = 0; s_jsrl_pc_over = 0;
	s_jsrl_first_done = 0; s_jsrl_latch_n = 0;
	memset(s_jsrl_ring, 0, sizeof(s_jsrl_ring));
	memset(&s_jsrl_first, 0, sizeof(s_jsrl_first));
	memset(&s_jsrl_last,  0, sizeof(s_jsrl_last));
}

// Core recorder, factored out so the self-test can drive it with synthetic
// tuples through EXACTLY the code path a boot uses (a test that exercises a
// copy of the logic certifies nothing).
static void jsrl_push(uint32_t r24, uint32_t a7, uint32_t bpc, double t) {
	if (r24 < s_jsrl_lo || r24 > s_jsrl_hi) return;
	if (s_jsrl_have && r24 == s_jsrl_prev) return;   // one row per 68k insn
	s_jsrl_prev = r24; s_jsrl_have = 1;
	jsrl_ev ev; ev.seq = (uint32_t)s_jsrl_n; ev.r24 = r24; ev.a7 = a7;
	ev.bpc = bpc; ev.t = t;
	s_jsrl_ring[s_jsrl_n % JSRL_RING] = ev;
	s_jsrl_n++;
	int i;
	for (i = 0; i < s_jsrl_pcs; i++) if (s_jsrl_pc[i] == r24) { s_jsrl_pcn[i]++; break; }
	if (i == s_jsrl_pcs) {
		if (s_jsrl_pcs < JSRL_PCTAB) { s_jsrl_pc[s_jsrl_pcs] = r24; s_jsrl_pcn[s_jsrl_pcs] = 1; s_jsrl_pcs++; }
		else s_jsrl_pc_over++;
	}
	if (r24 == s_jsrl_latchpc) {
		s_jsrl_latch_n++;
		if (!s_jsrl_first_done) { s_jsrl_first = ev; s_jsrl_first_done = 1; }
		s_jsrl_last = ev;
	}
}

// Live guest read for the stack window. Same composition NS_M18_PAGED_READ uses
// (pml_translate over the live shadow, then vm_read_memory_4) so it is correct
// under the three-gate paged-MMU config, not only under flat translation.
static int jsrl_read32(uint32_t va, uint32_t *out, uint32_t *pa_out, int *softmmu) {
	/* #2588: the atexit ledger dump reads its latched a7 window after Quit() released
	 * guest RAM on a normal Shut Down; refuse there (callers treat 0 as unreadable). */
	if (s_ns_guest_mem_gone) return 0;
	uint32_t pa = va; pml_regime_t regime = PML_IDENTITY;
	if (!pml_translate(pml_live(), va, &pa, &regime)) return 0;
	*out = vm_read_memory_4(va);
	if (pa_out) *pa_out = pa;
	if (softmmu) *softmmu = (regime == PML_SOFTMMU);
	return 1;
}

static void jsrl_dump(const char *where) {
	double tnow = jsrl_now();
	fprintf(stderr, "[JSR-LEDGER] %s window=0x%08x-0x%08x latchpc=0x%08x "
	        "events=%llu distinct_pcs=%d pctab_overflow=%llu run=%.3fs\n",
	        where, s_jsrl_lo, s_jsrl_hi, s_jsrl_latchpc,
	        (unsigned long long)s_jsrl_n, s_jsrl_pcs,
	        (unsigned long long)s_jsrl_pc_over, tnow - s_jsrl_t0);
	if (s_jsrlw_hi) {
		if (s_jsrlw_n)
			fprintf(stderr, "[JSR-LEDGER] WITNESS 0x%08x-0x%08x events=%llu "
			        "first=%.3fs last=%.3fs GAP-TO-EXIT=%.3fs last_r24=0x%08x last_bpc=0x%08x\n",
			        s_jsrlw_lo, s_jsrlw_hi, (unsigned long long)s_jsrlw_n,
			        s_jsrlw_first - s_jsrl_t0, s_jsrlw_last - s_jsrl_t0,
			        tnow - s_jsrlw_last, s_jsrlw_last_r24, s_jsrlw_last_bpc);
		else
			fprintf(stderr, "[JSR-LEDGER] WITNESS 0x%08x-0x%08x NEVER FIRED -- the "
			        "liveness control itself is silent, so a silent primary window "
			        "licenses NOTHING.\n", s_jsrlw_lo, s_jsrlw_hi);
	}
	if (s_jsrl_n == 0) {
		fprintf(stderr, "[JSR-LEDGER] INSTRUMENT: armed but NEVER FIRED — zero "
		        "in-window transitions. This is a NON-measurement, not a negative.\n");
		return;
	}
	// Per-PC totals, address-ordered.
	fprintf(stderr, "[JSR-LEDGER] --- per-PC totals (r24 value, raw; word+2 convention applies) ---\n");
	for (int a = 0; a < s_jsrl_pcs; a++) {
		int best = -1;
		for (int b = 0; b < s_jsrl_pcs; b++) {
			if (s_jsrl_pcn[b] == (uint64_t)-1) continue;
			if (best < 0 || s_jsrl_pc[b] < s_jsrl_pc[best]) best = b;
		}
		if (best < 0) break;
		fprintf(stderr, "[JSR-LEDGER]   r24=0x%08x n=%llu\n",
		        s_jsrl_pc[best], (unsigned long long)s_jsrl_pcn[best]);
		s_jsrl_pcn[best] = (uint64_t)-1;   // consume (dump is terminal)
	}
	// The latch.
	if (!s_jsrl_first_done) {
		fprintf(stderr, "[JSR-LEDGER] LATCH 0x%08x NEVER SEEN (n=0) — no A7 to read a stack from.\n",
		        s_jsrl_latchpc);
	} else {
		fprintf(stderr, "[JSR-LEDGER] LATCH first: seq=%u t=%.3fs a7=0x%08x bpc=0x%08x\n",
		        s_jsrl_first.seq, s_jsrl_first.t - s_jsrl_t0, s_jsrl_first.a7, s_jsrl_first.bpc);
		fprintf(stderr, "[JSR-LEDGER] LATCH last : seq=%u t=%.3fs a7=0x%08x bpc=0x%08x n=%llu\n",
		        s_jsrl_last.seq, s_jsrl_last.t - s_jsrl_t0, s_jsrl_last.a7, s_jsrl_last.bpc,
		        (unsigned long long)s_jsrl_latch_n);
	}
	// The tail gap — the single-event reading.
	{
		jsrl_ev *tail = &s_jsrl_ring[(s_jsrl_n - 1) % JSRL_RING];
		fprintf(stderr, "[JSR-LEDGER] TAIL last in-window event: seq=%u r24=0x%08x a7=0x%08x "
		        "t=%.3fs  GAP-TO-EXIT=%.3fs\n",
		        tail->seq, tail->r24, tail->a7, tail->t - s_jsrl_t0, tnow - tail->t);
	}
	// Stack window around the latched A7 (oldest latch = the frame in question).
	if (s_jsrl_first_done) {
		uint32_t a7 = s_jsrl_first.a7;
		fprintf(stderr, "[JSR-LEDGER] --- guest stack around A7_at_latch=0x%08x (live read @%s) ---\n",
		        a7, where);
		for (int k = -8; k <= 4; k++) {
			uint32_t va = a7 + (uint32_t)(k * 4);
			uint32_t w = 0, pa = 0; int soft = 0;
			if (jsrl_read32(va, &w, &pa, &soft))
				fprintf(stderr, "[JSR-LEDGER]   [A7%+d] 0x%08x -> pa=0x%08x val=0x%08x %s%s\n",
				        k * 4, va, pa, w, soft ? "SOFTMMU" : "IDENTITY",
				        k == -1 ? "   <== the jsr's pushed return address slot" : "");
			else
				fprintf(stderr, "[JSR-LEDGER]   [A7%+d] 0x%08x -> TRANSLATE-FAIL\n", k * 4, va);
		}
	}
	// Ordered tail.
	uint64_t shown = s_jsrl_n < JSRL_RING ? s_jsrl_n : JSRL_RING;
	fprintf(stderr, "[JSR-LEDGER] --- last %llu in-window transitions, OLDEST FIRST "
	        "(seq r24 a7 bpc t dt) ---\n", (unsigned long long)shown);
	double prev_t = 0.0; int have_prev = 0;
	for (uint64_t i = s_jsrl_n - shown; i < s_jsrl_n; i++) {
		jsrl_ev *e = &s_jsrl_ring[i % JSRL_RING];
		fprintf(stderr, "[JSR-LEDGER]   %u 0x%08x a7=0x%08x bpc=0x%08x t=%.6f dt=%.6f\n",
		        e->seq, e->r24, e->a7, e->bpc, e->t - s_jsrl_t0,
		        have_prev ? e->t - prev_t : 0.0);
		prev_t = e->t; have_prev = 1;
	}
	fprintf(stderr, "[JSR-LEDGER] --- end ---\n");
}

static void jsrl_atexit(void) { if (s_jsrl_state == 1) jsrl_dump("@atexit"); }

// Self-test: drives jsrl_push() (the REAL recorder) with synthetic tuples and
// checks the three properties the verdict rests on — window rejection, per-insn
// dedup, and ring ordering/eviction. Prints PASS/FAIL to stderr, so seeing the
// line in a boot log proves this code is both LINKED and INVOKED.
static void jsrl_selftest(void) {
	uint32_t save_lo = s_jsrl_lo, save_hi = s_jsrl_hi, save_latch = s_jsrl_latchpc;
	jsrl_reset();
	s_jsrl_lo = 0x1000; s_jsrl_hi = 0x1100; s_jsrl_latchpc = 0x1010;
	int fail = 0;
	jsrl_push(0x0500, 0xaaaa, 0x68060000, 1.0);            // outside window
	if (s_jsrl_n != 0) fail |= 1;
	for (int i = 0; i < 300; i++) {
		uint32_t pc = 0x1000 + (uint32_t)((i % 8) * 4);
		jsrl_push(pc, 0x2000 + (uint32_t)i, 0x68060000, (double)i);
		jsrl_push(pc, 0x9999, 0x68060000, (double)i);       // dedup: same r24 twice
	}
	if (s_jsrl_n != 300) fail |= 2;                         // dedup must have held
	if (s_jsrl_ring[(s_jsrl_n - 1) % JSRL_RING].seq != 299) fail |= 4;
	if (s_jsrl_ring[(s_jsrl_n - JSRL_RING) % JSRL_RING].seq != 300 - JSRL_RING) fail |= 8;
	if (s_jsrl_latch_n != 300 / 8) fail |= 16;              // 0x1010 is index 4 of 8
	if (!s_jsrl_first_done || s_jsrl_first.a7 != 0x2000 + 4) fail |= 32;
	fprintf(stderr, "[JSR-LEDGER-SELFTEST] %s (mask=0x%x) n=%llu distinct=%d latch=%llu\n",
	        fail ? "FAIL" : "PASS", fail, (unsigned long long)s_jsrl_n,
	        s_jsrl_pcs, (unsigned long long)s_jsrl_latch_n);
	jsrl_reset();
	s_jsrl_lo = save_lo; s_jsrl_hi = save_hi; s_jsrl_latchpc = save_latch;
}

/* WITNESS WINDOW (NS_M18_JSR_LEDGER_WITNESS=<lo>-<hi>). A second, count-only
 * 68k-PC range recorded by the SAME hook on the SAME lanes, so one run answers
 * "was the hook still seeing 68k execution at all while the primary window was
 * silent?". Without it, a silent primary window is indistinguishable between
 * "the guest stopped running that code" and "the observer went blind" -- the
 * exact ambiguity that makes a zero worthless. Point it at a 68k PC that is
 * KNOWN to execute in the regime under test (e.g. the ROM tick PIH at
 * 0x5000bbb8..0x5000bbdc, which #1151 measured live throughout the park). */
static inline void jsrl_witness(uint32_t r24, uint32_t bpc, double t) {
	if (s_jsrlw_hi == 0) return;
	if (r24 < s_jsrlw_lo || r24 > s_jsrlw_hi) return;
	if (s_jsrlw_have && r24 == s_jsrlw_prev) return;
	s_jsrlw_prev = r24; s_jsrlw_have = 1;
	if (s_jsrlw_n == 0) s_jsrlw_first = t;
	s_jsrlw_last = t; s_jsrlw_last_r24 = r24; s_jsrlw_last_bpc = bpc;
	s_jsrlw_n++;
}

void jsrl_record(uint32_t r24, uint32_t a7, uint32_t bpc) {
	if (__builtin_expect(s_jsrl_state < 0, false)) {
		const char *e = getenv("NS_M18_JSR_LEDGER");
		s_jsrl_state = 0;
		if (e && *e && strcmp(e, "0")) {
			if (!strcmp(e, "1")) {
				s_jsrl_lo = 0x5000ee58u; s_jsrl_hi = 0x5000eec8u; s_jsrl_latchpc = 0x5000ee90u;
			} else {
				const char *dash = strchr(e, '-');
				const char *colon = strchr(e, ':');
				s_jsrl_lo = (uint32_t)strtoul(e, NULL, 16);
				s_jsrl_hi = dash ? (uint32_t)strtoul(dash + 1, NULL, 16) : s_jsrl_lo;
				s_jsrl_latchpc = colon ? (uint32_t)strtoul(colon + 1, NULL, 16) : s_jsrl_lo;
			}
			if (s_jsrl_hi < s_jsrl_lo) { uint32_t t = s_jsrl_lo; s_jsrl_lo = s_jsrl_hi; s_jsrl_hi = t; }
			s_jsrl_state = 1;
			s_jsrl_t0 = jsrl_now();
			fprintf(stderr, "[JSR-LEDGER] ARMED window=0x%08x-0x%08x latchpc=0x%08x ring=%d\n",
			        s_jsrl_lo, s_jsrl_hi, s_jsrl_latchpc, JSRL_RING);
			const char *w = getenv("NS_M18_JSR_LEDGER_WITNESS");
			if (w && *w && strcmp(w, "0")) {
				const char *wd = strchr(w, '-');
				s_jsrlw_lo = (uint32_t)strtoul(w, NULL, 16);
				s_jsrlw_hi = wd ? (uint32_t)strtoul(wd + 1, NULL, 16) : s_jsrlw_lo;
				if (s_jsrlw_hi < s_jsrlw_lo) { uint32_t t2 = s_jsrlw_lo; s_jsrlw_lo = s_jsrlw_hi; s_jsrlw_hi = t2; }
				fprintf(stderr, "[JSR-LEDGER] WITNESS window=0x%08x-0x%08x\n", s_jsrlw_lo, s_jsrlw_hi);
			}
			const char *st = getenv("NS_M18_JSR_LEDGER_SELFTEST");
			if (st && atoi(st)) jsrl_selftest();
			atexit(jsrl_atexit);
		}
	}
	if (s_jsrl_state == 0) return;
	const int in_primary = (r24 >= s_jsrl_lo && r24 <= s_jsrl_hi);
	if (!in_primary && s_jsrlw_hi == 0) return;
	double t = jsrl_now();
	if (in_primary) jsrl_push(r24, a7, bpc, t);
	jsrl_witness(r24, bpc, t);
}

// ---------------------------------------------------------------------------
// NS_M18_FRAME_WATCH (#1151) — is the interrupted 68k context INTACT or LOST?
//
// #1151's wall: the 68k routine 0x002d13ce..0x002d18e8 executes `move.w d0,sr`
// at 0x002d1826, an interrupt is taken with pushed PC 0x002d1828, and the
// routine is NEVER resumed while the machine keeps servicing interrupts for
// another ~119 s. Two mutually exclusive readings fit that equally well:
//   (A) the exception frame is INTACT on the stack and something declines to
//       return to it (descheduled / buried under a frame that never unwinds);
//   (B) the frame is LOST — overwritten, or the stack pointer walked past it.
// Nothing measured so far distinguishes them, because every prior instrument
// counted PCs. This one reads the STACK.
//
// Syntax:  NS_M18_FRAME_WATCH=<lo>-<hi>:<framepc>[:<period_ms>[:<max_samples>]]
//   <lo>-<hi>   r24 window whose FIRST occurrence latches A7 (the pre-interrupt
//               SP). For #1151: 0x002d1826-0x002d182a (the `move.w d0,sr`; the
//               DR's word+2 convention means r24 reads 0x002d1828 there).
//   <framepc>   the longword to hunt for below the latched A7 — the pushed PC
//               of the exception frame (0x002d1828).
//   period_ms   sampling period, default 1000, min 50.
//   max_samples cap on printed samples, default 240.
// All values hex (0x optional) except period/max which are decimal.
//
// What one sample prints: wall time, the CURRENT r24/A7, A7 - A7_latch, a live
// dump of the 12 longwords straddling A7_latch, and every address in
// [A7_latch-1KB, A7_latch+1KB) whose longword equals <framepc>.
//
// POSITIVE CONTROLS BUILT IN — every zero this can print is guarded:
//   * reads=/ok= per sample. If ok==0 the guest reader is dead and the sample
//     is a NON-measurement, printed as such. A sample with ok>0 and hits=0 is
//     a measured absence.
//   * a BASELINE dump taken AT the latch, before the interrupt: <framepc> must
//     be ABSENT there and PRESENT one sample later. That 0 -> 1 transition is
//     the in-run proof the hunt can find the value it is looking for; without
//     it every later "still there" is unlicensed.
//   * a witness: total hook calls, first/last t, gap-to-exit, and the last r24
//     seen — so a silent sampler can be told from a blind observer.
//   * a RESUME detector: any r24 back inside [lo,hi] after the latch, and any
//     r24 anywhere in the routine's code band, with counts and last-seen time.
//   * NS_M18_FRAME_WATCH_SELFTEST=1 drives the REAL scan/latch helpers with
//     synthetic data at arm time and prints PASS/FAIL into the boot log, so the
//     line proves this code is LINKED AND INVOKED, not merely compiled.
//
// Strict observer: reads guest memory only, 4-byte aligned, hard-bounded to
// [0, RAMBase+RAMSize) and the DR arena band; never writes; default-off.
// Hosted at the same three DR dispatch sites as NS_M18_JSR_LEDGER (the two
// legacy-JIT sites plus the interp-lane site beside r24stream_emit, the one 68k
// observer documented to survive the VM-shadow publish), OUTSIDE the
// ns_m18_block_observers_armed() banks.
#define FW_SCAN_BYTES  1024u    /* each side of A7_latch */
#define FW_MAX_HITS    8
int      s_fw_state    = -1;   // -1 unparsed, 0 off, 1 armed
static uint32_t s_fw_lo = 0, s_fw_hi = 0, s_fw_framepc = 0;
static double   s_fw_period   = 1.0;
static uint32_t s_fw_max      = 240;
static double   s_fw_t0       = 0.0;
// witness
static uint64_t s_fw_calls    = 0;
static double   s_fw_tfirst   = 0.0, s_fw_tlast = 0.0;
static uint32_t s_fw_last_r24 = 0, s_fw_last_a7 = 0, s_fw_last_bpc = 0;
// latch
static int      s_fw_latched  = 0;
static uint32_t s_fw_a7latch  = 0, s_fw_bpclatch = 0;
static double   s_fw_tlatch   = 0.0;
static uint64_t s_fw_base_hits = 0;   // <framepc> hits in the BASELINE dump
// resume detectors
static uint64_t s_fw_relatch  = 0;    // r24 back in [lo,hi] after the latch
static double   s_fw_relatch_t = 0.0;
static uint64_t s_fw_band_n   = 0;    // r24 anywhere in the code band, post-latch
static double   s_fw_band_t   = 0.0;
static uint32_t s_fw_band_lo = 0, s_fw_band_hi = 0;
static uint32_t s_fw_band_last = 0;
// a7 trajectory (post-latch)
static uint32_t s_fw_a7min = 0xffffffffu, s_fw_a7max = 0;
// sampling
static double   s_fw_tnext    = 0.0;
static uint32_t s_fw_samples  = 0;
static uint64_t s_fw_hits_last = 0;   // hits in the most recent sample
static uint32_t s_fw_first_hit_addr = 0;
static uint32_t s_fw_hit_addr_stable = 1;
#define FW_VALTAB 16
#define FW_BRING  64
static uint32_t s_fw_val[FW_VALTAB]; static uint64_t s_fw_valn[FW_VALTAB];
static double   s_fw_valf[FW_VALTAB]; static double s_fw_vall[FW_VALTAB];
static int      s_fw_vals = 0;
struct fw_bev { uint32_t r24, a7, bpc; double t; };
static fw_bev   s_fw_bring[FW_BRING];
static uint64_t s_fw_bn = 0;
static double   s_fw_a7_at_latch_t = -1.0;   // last t with a7 >= A7_latch      (frame POPPED)
static uint64_t s_fw_a7_at_latch_n = 0;
static double   s_fw_a7_at_frame_t = -1.0;   // last t with a7 >= A7_latch-8    (stack at/above the frame)
static uint64_t s_fw_a7_at_frame_n = 0;
static uint32_t s_fw_prev_r24 = 0; static int s_fw_prev_have = 0;   /* one row per 68k insn */
#define FW_TRING 128
static fw_bev   s_fw_tring[FW_TRING];
static uint64_t s_fw_tn = 0;
static int32_t  s_fw_topthresh = 0;   /* a7 >= A7_latch - topthresh counts as FOREGROUND */
/* DEPTH-SPLIT COUNTER (NS_M18_FRAME_WATCH_SPLIT=lo-hi). Counts hits in a second
 * 68k-PC band, split by stack depth: FOREGROUND (a7 >= A7_latch - TOP) vs DEEP.
 * This is the cross-check that makes a foreground zero a MEASURED zero: point it
 * at a PC that is known to execute constantly (e.g. the ROM interrupt-exit rte at
 * 0x5000eec8, which a sibling lane counted 24,892 times whole-run), and the DEEP
 * counter is the in-run positive control for the FOREGROUND counter's zero. */
static uint32_t s_fw_b2lo = 0, s_fw_b2hi = 0;
static uint64_t s_fw_b2_fg = 0, s_fw_b2_deep = 0;
static double   s_fw_b2_fg_f = 0.0, s_fw_b2_fg_l = 0.0;
static double   s_fw_b2_deep_f = 0.0, s_fw_b2_deep_l = 0.0;
static uint32_t s_fw_dumplen  = 512;   // NS_M18_FRAME_WATCH_DUMP: bytes of stack below A7_latch
static uint32_t s_fw_chk0     = 0;
static int      s_fw_chk_have = 0;
static uint64_t s_fw_chk_changes = 0;
static double   s_fw_chk_change_t = 0.0;

static double fw_now(void) {
	struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// Hard bound. The briefing's rule: a loose bound SIGSEGV'd two runs.
static inline int fw_addr_ok(uint32_t va) {
	if (va & 3u) return 0;
	uint64_t end = (uint64_t)va + 4u;
	if (end <= (uint64_t)RAMBase + (uint64_t)RAMSize) return 1;       // guest RAM (NewWorld RAMBase==0)
	if (va >= 0x68000000u && end <= 0x69000000u) return 1;            // DR arena band
	return 0;
}

static int fw_read32(uint32_t va, uint32_t *out) {
	/* #2588: fw_addr_ok() is a real bound only while RAM is mapped; the atexit frame
	 * watch runs after Quit() released it on a normal Shut Down. */
	if (s_ns_guest_mem_gone) return 0;
	if (!fw_addr_ok(va)) return 0;
	uint32_t pa = va; pml_regime_t regime = PML_IDENTITY;
	if (!pml_translate(pml_live(), va, &pa, &regime)) return 0;
	*out = vm_read_memory_4(va);
	return 1;
}

// NS_M18_POST_SWEEP_CALLER (#1166): after the authenticated selector-13
// page-sweep return, retain the first external caller, transient stack bridge,
// and subsequent MemoryDispatch re-entry.  This rides the genuine DR r24 seam
// shared by the Apple interpreter and IJIT; it only reads architectural state
// and translated RAM.  Addresses outside the payload are discovered, never
// copied from a prior run.
int s_psc_state = -1, s_psc_reported = 0;
static uint64_t s_psc_calls = 0, s_psc_next_derive = 0;
static ns_post_sweep_caller::Recorder &psc_inst(void) {
	static ns_post_sweep_caller::Recorder r; return r;
}
static int psc_read8(uint32_t va, uint8_t *out) {
	uint32_t w;
	if (!out || !fw_read32(va & ~3u, &w)) return 0;
	*out = (uint8_t)(w >> (24u - 8u * (va & 3u)));
	return 1;
}
static void psc_atexit(void) {
	if (s_psc_reported) return;
	s_psc_reported = 1; psc_inst().report(stderr);
}
static void psc_init(void) {
	const char *e = getenv("NS_M18_POST_SWEEP_CALLER");
	s_psc_state = e && *e && strcmp(e, "0") != 0 ? 1 : 0;
	NS_EXIT_DUMP(psc_atexit);
	if (s_psc_state)
		fprintf(stderr, "[POST-SWEEP-CALLER] REQUESTED read-only; awaiting postpublish and two-source payload authentication\n");
}
namespace { struct PscStaticInit { PscStaticInit() { psc_init(); } }; static PscStaticInit s_psc_static_init; }
void psc_record(uint32_t r24, powerpc_registers *r) {
	if (__builtin_expect(s_psc_state != 1, true) || !r ||
	    !ns_m18_vm_postpublish_receipt_postanchor_active()) return;
	if (__builtin_expect(s_psc_calls++ == 0, false)) NS_EXIT_DUMP(psc_atexit);
	ns_post_sweep_caller::Recorder &rec = psc_inst();
	if (rec.phase() == ns_post_sweep_caller::WAIT_BASE) {
		if (s_psc_calls < s_psc_next_derive) return;
		s_psc_next_derive = s_psc_calls + 4096;
		if (!rec.derive(fw_read32)) return;
		fprintf(stderr, "[POST-SWEEP-CALLER] ARMED base=%08x extent=%x anchor-r24=%08x\n",
		        rec.base(), ns_post_sweep_caller::EXTENT,
		        rec.base() + ns_post_sweep_caller::RETURN_R24);
	}
	ns_post_sweep_caller::Arch a; memset(&a, 0, sizeof a);
	for (unsigned i=0;i<8;i++) a.d[i] = r->gpr[8+i];
	for (unsigned i=0;i<7;i++) a.a[i] = r->gpr[16+i];
	a.a[7] = r->gpr[1];
	const uint32_t packed = r->gpr[25];
	a.sr = (uint16_t)(((packed << 8) | (packed >> 24)) & 0xff00u);
	rec.observe(r24, a, psc_read8);
}

// NS_M18_SELECTOR12_NORMALIZE (#1166): pair each A05C selector-12 wrapper
// invocation with its worker's helper result, normalized page range, callback
// direction/progress and both returns. Active generations live outside the
// bounded report ring, so nested callbacks cannot evict their owner.
int s_sel12_state = -1, s_sel12_reported = 0;
static uint64_t s_sel12_calls = 0, s_sel12_next_derive = 0;
static ns_selector12_normalize::Recorder &sel12_inst(void) {
	static ns_selector12_normalize::Recorder r; return r;
}
static void sel12_atexit(void) {
	if (s_sel12_reported) return;
	s_sel12_reported = 1; sel12_inst().report(stderr);
}
static void sel12_init(void) {
	const char *e = getenv("NS_M18_SELECTOR12_NORMALIZE");
	s_sel12_state = e && *e && strcmp(e, "0") != 0 ? 1 : 0;
	NS_EXIT_DUMP(sel12_atexit);
	if (s_sel12_state)
		fprintf(stderr, "[SEL12-NORM] REQUESTED read-only; awaiting postpublish and two-source payload authentication\n");
}
namespace { struct Sel12StaticInit { Sel12StaticInit() { sel12_init(); } }; static Sel12StaticInit s_sel12_static_init; }
void sel12_record(uint32_t r24, powerpc_registers *r) {
	if (__builtin_expect(s_sel12_state != 1, true) || !r ||
	    !ns_m18_vm_postpublish_receipt_postanchor_active()) return;
	if (__builtin_expect(s_sel12_calls++ == 0, false)) NS_EXIT_DUMP(sel12_atexit);
	ns_selector12_normalize::Recorder &rec = sel12_inst();
	if (!rec.base()) {
		if (s_sel12_calls < s_sel12_next_derive) return;
		s_sel12_next_derive = s_sel12_calls + 4096;
		if (!rec.derive(fw_read32, psc_read8)) return;
		fprintf(stderr, "[SEL12-NORM] ARMED base=%08x extent=%x wrapper-r24=%08x\n",
		        rec.base(), ns_selector12_normalize::EXTENT,
		        rec.base() + ns_selector12_normalize::WRAP);
	}
	ns_selector12_normalize::Arch a; memset(&a, 0, sizeof a);
	for (unsigned i=0;i<8;i++) a.d[i] = r->gpr[8+i];
	for (unsigned i=0;i<7;i++) a.a[i] = r->gpr[16+i];
	// Authenticated DR disassembly at PPC 0x6806e190 maps outer A7 to r1.
	a.a[7] = r->gpr[1];
	const uint32_t packed = r->gpr[25];
	a.sr = (uint16_t)(((packed << 8) | (packed >> 24)) & 0xff00u);
	rec.observe(r24, a, fw_read32, psc_read8);
}

// The scan. Returns hits found; fills hit[]; reports reads attempted/succeeded.
// Factored out so the self-test can drive the REAL comparison logic.
//
// ⚠ EVEN-ADDRESS, NOT LONGWORD-ALIGNED. Run 1 of this instrument scanned on
// 4-byte boundaries and reported hits=0 for 87 consecutive samples while the
// frame it was hunting sat 8 bytes below the latched A7 the whole time: a 68k
// format-0 exception frame is {SR:2, PC:4, format/vector:2}, so its PC field is
// at frame+2 — even, never longword-aligned when the frame starts aligned. The
// zero was an artifact of the scan stride. It is fixed here, and the run-1 zero
// is recorded in the write-up as a falsified reading of my own instrument.
static uint32_t fw_scan(uint32_t centre, uint32_t needle, uint32_t *hit,
                        uint32_t maxhit, uint32_t *reads, uint32_t *ok,
                        int (*rd)(uint32_t, uint32_t *)) {
	uint32_t n = 0; *reads = 0; *ok = 0;
	uint32_t lo = (centre > FW_SCAN_BYTES) ? (centre - FW_SCAN_BYTES) : 0u;
	uint32_t hi = centre + FW_SCAN_BYTES;
	for (uint32_t va = lo & ~3u; va < hi; va += 4) {
		uint32_t w = 0, w2 = 0; (*reads)++;
		if (!rd(va, &w)) continue;
		(*ok)++;
		if (w == needle && n < maxhit) hit[n++] = va;
		/* the odd-word candidate straddling va+2 .. va+6 */
		if (rd(va + 4, &w2)) {
			uint32_t straddle = (w << 16) | (w2 >> 16);
			if (straddle == needle && n < maxhit) hit[n++] = va + 2;
		}
	}
	return n;
}

/* Additive checksum + a full dump of the stack region [centre-len, centre).
 * The checksum makes "the pending frame chain is FROZEN" a per-sample fact
 * rather than an eyeball comparison of two dumps. */
static uint32_t fw_chksum(uint32_t centre, uint32_t len, uint32_t *ok) {
	uint32_t sum = 0; *ok = 0;
	uint32_t lo = (centre > len) ? (centre - len) : 0u;
	for (uint32_t va = lo & ~3u; va < centre; va += 4) {
		uint32_t w = 0;
		if (!fw_read32(va, &w)) continue;
		(*ok)++;
		sum = sum * 16777619u + w;
	}
	return sum;
}

static void fw_dump_region(const char *tag, uint32_t centre, uint32_t len) {
	uint32_t lo = (centre > len) ? (centre - len) : 0u;
	fprintf(stderr, "[FRAMEW] %s region [0x%08x,0x%08x) below A7_latch:\n", tag, lo, centre);
	for (uint32_t va = lo & ~3u; va < centre; va += 16) {
		fprintf(stderr, "[FRAMEW]   %+5d 0x%08x:", (int)((int64_t)va - (int64_t)centre), va);
		for (int k = 0; k < 4; k++) {
			uint32_t w = 0;
			if (va + (uint32_t)k * 4 >= centre) { fprintf(stderr, "         "); continue; }
			if (fw_read32(va + (uint32_t)k * 4, &w)) fprintf(stderr, " %08x", w);
			else fprintf(stderr, " ????????");
		}
		fprintf(stderr, "\n");
	}
}

static void fw_dump_window(const char *tag, uint32_t centre) {
	fprintf(stderr, "[FRAMEW] %s window around 0x%08x:\n", tag, centre);
	for (int k = -8; k <= 3; k++) {
		uint32_t va = centre + (uint32_t)(k * 4); uint32_t w = 0;
		if (fw_read32(va, &w))
			fprintf(stderr, "[FRAMEW]   [%+4d] 0x%08x = 0x%08x\n", k * 4, va, w);
		else
			fprintf(stderr, "[FRAMEW]   [%+4d] 0x%08x = UNREADABLE\n", k * 4, va);
	}
}

static void fw_report(const char *where) {
	double tnow = fw_now();
	fprintf(stderr, "[FRAMEW] %s window=0x%08x-0x%08x framepc=0x%08x period=%.3fs "
	        "samples=%u/%u\n", where, s_fw_lo, s_fw_hi, s_fw_framepc, s_fw_period,
	        s_fw_samples, s_fw_max);
	if (s_fw_calls == 0) {
		fprintf(stderr, "[FRAMEW] WITNESS NEVER FIRED — the observer itself never ran. "
		        "Everything below is a NON-measurement.\n");
		return;
	}
	fprintf(stderr, "[FRAMEW] WITNESS calls=%llu first=%.3fs last=%.3fs GAP-TO-EXIT=%.3fs "
	        "last_r24=0x%08x last_a7=0x%08x last_bpc=0x%08x\n",
	        (unsigned long long)s_fw_calls, s_fw_tfirst - s_fw_t0, s_fw_tlast - s_fw_t0,
	        tnow - s_fw_tlast, s_fw_last_r24, s_fw_last_a7, s_fw_last_bpc);
	if (!s_fw_latched) {
		fprintf(stderr, "[FRAMEW] LATCH NEVER FIRED — r24 never entered 0x%08x-0x%08x. "
		        "No A7 was captured; NOTHING here is a measurement of the frame.\n",
		        s_fw_lo, s_fw_hi);
		return;
	}
	fprintf(stderr, "[FRAMEW] LATCH t=%.3fs a7=0x%08x bpc=0x%08x baseline_hits=%llu "
	        "(baseline MUST be 0 for the 0->1 control to license later hits)\n",
	        s_fw_tlatch - s_fw_t0, s_fw_a7latch, s_fw_bpclatch,
	        (unsigned long long)s_fw_base_hits);
	fprintf(stderr, "[FRAMEW] A7 post-latch: min=0x%08x max=0x%08x (latch=0x%08x, "
	        "min-latch=%+d max-latch=%+d)\n", s_fw_a7min, s_fw_a7max, s_fw_a7latch,
	        (int)((int64_t)s_fw_a7min - (int64_t)s_fw_a7latch),
	        (int)((int64_t)s_fw_a7max - (int64_t)s_fw_a7latch));
	fprintf(stderr, "[FRAMEW] RESUME r24-back-in-latch-window=%llu%s  code-band[0x%08x-0x%08x]"
	        " hits=%llu last_t=%.3fs last_r24=0x%08x\n",
	        (unsigned long long)s_fw_relatch,
	        s_fw_relatch ? "" : " (NONE)", s_fw_band_lo, s_fw_band_hi,
	        (unsigned long long)s_fw_band_n,
	        s_fw_band_n ? s_fw_band_t - s_fw_t0 : -1.0, s_fw_band_last);
	fprintf(stderr, "[FRAMEW] A7-vs-FRAME: samples_with_a7>=A7_latch=%llu last_t=%.3fs   "
	        "samples_with_a7>=A7_latch-8=%llu last_t=%.3fs  (a7>=A7_latch means the frame "
	        "at [A7_latch-8,A7_latch) had been POPPED at that instant)\n",
	        (unsigned long long)s_fw_a7_at_latch_n, s_fw_a7_at_latch_t - s_fw_t0,
	        (unsigned long long)s_fw_a7_at_frame_n, s_fw_a7_at_frame_t - s_fw_t0);
	for (int i = 0; i < s_fw_vals; i++)
		fprintf(stderr, "[FRAMEW] WINDOW-VALUE r24=0x%08x n=%llu first=%.3fs last=%.3fs\n",
		        s_fw_val[i], (unsigned long long)s_fw_valn[i],
		        s_fw_valf[i] - s_fw_t0, s_fw_vall[i] - s_fw_t0);
	{
		uint64_t shown = s_fw_bn < FW_BRING ? s_fw_bn : FW_BRING;
		fprintf(stderr, "[FRAMEW] --- last %llu code-band r24 hits, OLDEST FIRST "
		        "(the last thing the routine's code object ever did) ---\n",
		        (unsigned long long)shown);
		for (uint64_t i = s_fw_bn - shown; i < s_fw_bn; i++) {
			fw_bev *b = &s_fw_bring[i % FW_BRING];
			fprintf(stderr, "[FRAMEW]   #%llu r24=0x%08x a7=0x%08x d_a7=%+d bpc=0x%08x t=%.6f\n",
			        (unsigned long long)i, b->r24, b->a7,
			        (int)((int64_t)b->a7 - (int64_t)s_fw_a7latch), b->bpc, b->t - s_fw_t0);
		}
	}
	if (s_fw_b2hi)
		fprintf(stderr, "[FRAMEW] DEPTH-SPLIT band=0x%08x-0x%08x  FOREGROUND(a7>=A7_latch-%d) "
		        "n=%llu first=%.3fs last=%.3fs | DEEP n=%llu first=%.3fs last=%.3fs  "
		        "(DEEP is the in-run positive control for a FOREGROUND zero)\n",
		        s_fw_b2lo, s_fw_b2hi, s_fw_topthresh,
		        (unsigned long long)s_fw_b2_fg, s_fw_b2_fg ? s_fw_b2_fg_f - s_fw_t0 : -1.0,
		        s_fw_b2_fg ? s_fw_b2_fg_l - s_fw_t0 : -1.0,
		        (unsigned long long)s_fw_b2_deep, s_fw_b2_deep ? s_fw_b2_deep_f - s_fw_t0 : -1.0,
		        s_fw_b2_deep ? s_fw_b2_deep_l - s_fw_t0 : -1.0);
	{
		uint64_t shown = s_fw_tn < FW_TRING ? s_fw_tn : FW_TRING;
		fprintf(stderr, "[FRAMEW] --- FOREGROUND ring: last %llu of %llu hits with "
		        "a7 >= A7_latch-%d, OLDEST FIRST (the shallowest-stack 68k the boot "
		        "ever ran; interrupt service lives hundreds of bytes deeper) ---\n",
		        (unsigned long long)shown, (unsigned long long)s_fw_tn, s_fw_topthresh);
		for (uint64_t i = s_fw_tn - shown; i < s_fw_tn; i++) {
			fw_bev *b = &s_fw_tring[i % FW_TRING];
			fprintf(stderr, "[FRAMEW]   T%llu r24=0x%08x a7=0x%08x d_a7=%+d bpc=0x%08x t=%.6f\n",
			        (unsigned long long)i, b->r24, b->a7,
			        (int)((int64_t)b->a7 - (int64_t)s_fw_a7latch), b->bpc, b->t - s_fw_t0);
		}
	}
	fprintf(stderr, "[FRAMEW] FRAME final: last_sample_hits=%llu first_hit_addr=0x%08x "
	        "hit_addr_stable=%s\n", (unsigned long long)s_fw_hits_last,
	        s_fw_first_hit_addr, s_fw_hit_addr_stable ? "YES" : "NO");
	fprintf(stderr, "[FRAMEW] CHKSUM of [A7_latch-%u, A7_latch): changes=%llu last_change_t=%.3fs "
	        "(0 changes over the whole park == the pending frame chain is FROZEN)\n",
	        s_fw_dumplen, (unsigned long long)s_fw_chk_changes,
	        s_fw_chk_changes ? s_fw_chk_change_t - s_fw_t0 : -1.0);
	fw_dump_window("FINAL", s_fw_a7latch);
	fw_dump_region("FINAL", s_fw_a7latch, s_fw_dumplen);
}

static void fw_atexit(void) { if (s_fw_state == 1) fw_report("@atexit"); }

// Self-test: drives the REAL fw_scan() over a synthetic address space so a PASS
// line in the boot log proves the scanner is linked AND invoked.
static uint32_t s_fw_st_base = 0x00400000u;
static uint32_t s_fw_st_buf[64];
static int fw_st_read(uint32_t va, uint32_t *out) {
	if (va < s_fw_st_base || va >= s_fw_st_base + sizeof(s_fw_st_buf)) return 0;
	*out = s_fw_st_buf[(va - s_fw_st_base) / 4]; return 1;
}
static void fw_selftest(void) {
	int fail = 0;
	uint32_t hit[FW_MAX_HITS], reads = 0, ok = 0, n;
	memset(s_fw_st_buf, 0, sizeof(s_fw_st_buf));
	uint32_t centre = s_fw_st_base + 32 * 4;
	n = fw_scan(centre, 0x002d1828u, hit, FW_MAX_HITS, &reads, &ok, fw_st_read);
	if (n != 0) fail |= 1;                       // absent needle -> 0 hits
	if (ok != 64) fail |= 2;                     // exactly the buffer is readable
	if (reads <= ok) fail |= 4;                  // out-of-range reads were attempted and refused
	s_fw_st_buf[30] = 0x002d1828u;               // 8 bytes below centre, ALIGNED
	s_fw_st_buf[40] = 0x002d1828u;
	n = fw_scan(centre, 0x002d1828u, hit, FW_MAX_HITS, &reads, &ok, fw_st_read);
	if (n != 2) fail |= 8;
	if (hit[0] != s_fw_st_base + 30 * 4) fail |= 16;
	if (hit[1] != s_fw_st_base + 40 * 4) fail |= 32;
	/* the case run 1 MISSED: a real 68k format-0 frame, PC at an even but not
	 * longword-aligned address (SR:2, PC:4, format/vector:2). */
	memset(s_fw_st_buf, 0, sizeof(s_fw_st_buf));
	s_fw_st_buf[50] = 0x2004002du; s_fw_st_buf[51] = 0x18280068u;
	n = fw_scan(centre, 0x002d1828u, hit, FW_MAX_HITS, &reads, &ok, fw_st_read);
	if (n != 1) fail |= 128;
	if (n == 1 && hit[0] != s_fw_st_base + 50 * 4 + 2) fail |= 256;
	if (fw_addr_ok(3) || fw_addr_ok(0xfffffffcu)) fail |= 64;   // alignment + bound refusals
	fprintf(stderr, "[FRAMEW-SELFTEST] %s (mask=0x%x) reads=%u ok=%u\n",
	        fail ? "FAIL" : "PASS", fail, reads, ok);
}

void fw_record(uint32_t r24, uint32_t a7, uint32_t bpc) {
	if (__builtin_expect(s_fw_state < 0, false)) {
		const char *e = getenv("NS_M18_FRAME_WATCH");
		s_fw_state = 0;
		if (e && *e && strcmp(e, "0")) {
			const char *dash = strchr(e, '-');
			s_fw_lo = (uint32_t)strtoul(e, NULL, 16);
			s_fw_hi = dash ? (uint32_t)strtoul(dash + 1, NULL, 16) : s_fw_lo;
			if (s_fw_hi < s_fw_lo) { uint32_t t = s_fw_lo; s_fw_lo = s_fw_hi; s_fw_hi = t; }
			const char *c1 = strchr(e, ':');
			s_fw_framepc = c1 ? (uint32_t)strtoul(c1 + 1, NULL, 16) : s_fw_hi;
			const char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
			if (c2) { long ms = atol(c2 + 1); if (ms < 50) ms = 50; s_fw_period = (double)ms / 1000.0; }
			const char *c3 = c2 ? strchr(c2 + 1, ':') : NULL;
			if (c3) { long m = atol(c3 + 1); if (m > 0 && m < 100000) s_fw_max = (uint32_t)m; }
			s_fw_band_lo = s_fw_lo & 0xffff0000u;
			s_fw_band_hi = s_fw_band_lo | 0x0000ffffu;
			s_fw_state = 1; s_fw_t0 = fw_now();
			fprintf(stderr, "[FRAMEW] ARMED window=0x%08x-0x%08x framepc=0x%08x "
			        "period=%.3fs max=%u scan=+/-%u bytes band=0x%08x-0x%08x\n",
			        s_fw_lo, s_fw_hi, s_fw_framepc, s_fw_period, s_fw_max,
			        FW_SCAN_BYTES, s_fw_band_lo, s_fw_band_hi);
			const char *bd = getenv("NS_M18_FRAME_WATCH_BAND");
			if (bd && *bd) {
				const char *d2 = strchr(bd, '-');
				s_fw_band_lo = (uint32_t)strtoul(bd, NULL, 16);
				s_fw_band_hi = d2 ? (uint32_t)strtoul(d2 + 1, NULL, 16) : s_fw_band_lo;
				if (s_fw_band_hi < s_fw_band_lo) { uint32_t t3 = s_fw_band_lo; s_fw_band_lo = s_fw_band_hi; s_fw_band_hi = t3; }
			}
			const char *b2 = getenv("NS_M18_FRAME_WATCH_SPLIT");
			if (b2 && *b2) {
				const char *d4 = strchr(b2, '-');
				s_fw_b2lo = (uint32_t)strtoul(b2, NULL, 16);
				s_fw_b2hi = d4 ? (uint32_t)strtoul(d4 + 1, NULL, 16) : s_fw_b2lo;
				if (s_fw_b2hi < s_fw_b2lo) { uint32_t t4 = s_fw_b2lo; s_fw_b2lo = s_fw_b2hi; s_fw_b2hi = t4; }
			}
			const char *tp = getenv("NS_M18_FRAME_WATCH_TOP");
			if (tp && *tp) { long v = atol(tp); if (v >= 0 && v <= 65536) s_fw_topthresh = (int32_t)v; }
			const char *dl = getenv("NS_M18_FRAME_WATCH_DUMP");
			if (dl && *dl) { long v = atol(dl); if (v >= 16 && v <= 4096) s_fw_dumplen = (uint32_t)(v & ~3L); }
			const char *st = getenv("NS_M18_FRAME_WATCH_SELFTEST");
			if (st && atoi(st)) fw_selftest();
			atexit(fw_atexit);
		}
	}
	if (s_fw_state == 0) return;
	double t = fw_now();
	if (s_fw_calls == 0) s_fw_tfirst = t;
	s_fw_calls++; s_fw_tlast = t;
	s_fw_last_r24 = r24; s_fw_last_a7 = a7; s_fw_last_bpc = bpc;

	const int in_win = (r24 >= s_fw_lo && r24 <= s_fw_hi);
	if (!s_fw_latched) {
		if (!in_win) return;
		s_fw_latched = 1; s_fw_a7latch = a7; s_fw_bpclatch = bpc; s_fw_tlatch = t;
		s_fw_tnext = t + s_fw_period;
		s_fw_a7min = s_fw_a7max = a7;
		uint32_t hit[FW_MAX_HITS], reads = 0, ok = 0;
		s_fw_base_hits = fw_scan(a7, s_fw_framepc, hit, FW_MAX_HITS, &reads, &ok, fw_read32);
		fprintf(stderr, "[FRAMEW] LATCH t=%.3fs r24=0x%08x a7=0x%08x bpc=0x%08x "
		        "BASELINE hits=%llu reads=%u ok=%u\n", t - s_fw_t0, r24, a7, bpc,
		        (unsigned long long)s_fw_base_hits, reads, ok);
		fw_dump_window("BASELINE", a7);
		fw_dump_region("BASELINE", a7, s_fw_dumplen);
		return;
	}
	// ---- post-latch ----
	/* ONE ROW PER 68k INSTRUCTION. The DR presents the same 68k word at this
	 * hook several times (several PPC blocks per 68k insn), so undeduped counts
	 * are a multiple of the real execution count. Round 2 of this instrument
	 * printed r24=0x002d1826 n=3 for a SINGLE execution; that is the factor. */
	if (s_fw_prev_have && r24 == s_fw_prev_r24) return;
	s_fw_prev_r24 = r24; s_fw_prev_have = 1;
	const int fg = ((int64_t)a7 >= (int64_t)s_fw_a7latch - (int64_t)s_fw_topthresh);
	if (s_fw_b2hi && r24 >= s_fw_b2lo && r24 <= s_fw_b2hi) {
		if (fg) { if (!s_fw_b2_fg) s_fw_b2_fg_f = t; s_fw_b2_fg_l = t; s_fw_b2_fg++; }
		else    { if (!s_fw_b2_deep) s_fw_b2_deep_f = t; s_fw_b2_deep_l = t; s_fw_b2_deep++; }
	}
	if (fg) {
		fw_bev *b = &s_fw_tring[s_fw_tn % FW_TRING];
		b->r24 = r24; b->a7 = a7; b->bpc = bpc; b->t = t; s_fw_tn++;
	}
	if (in_win) {
		s_fw_relatch++; s_fw_relatch_t = t;
		int i; for (i = 0; i < s_fw_vals; i++) if (s_fw_val[i] == r24) break;
		if (i == s_fw_vals && s_fw_vals < FW_VALTAB) {
			s_fw_val[i] = r24; s_fw_valn[i] = 0; s_fw_valf[i] = t; s_fw_vals++;
		}
		if (i < s_fw_vals) { s_fw_valn[i]++; s_fw_vall[i] = t; }
	}
	if (r24 >= s_fw_band_lo && r24 <= s_fw_band_hi) {
		s_fw_band_n++; s_fw_band_t = t; s_fw_band_last = r24;
		fw_bev *b = &s_fw_bring[s_fw_bn % FW_BRING];
		b->r24 = r24; b->a7 = a7; b->bpc = bpc; b->t = t; s_fw_bn++;
	}
	if (a7 >= s_fw_a7latch)       { s_fw_a7_at_latch_n++; s_fw_a7_at_latch_t = t; }
	if (a7 + 8u >= s_fw_a7latch)  { s_fw_a7_at_frame_n++; s_fw_a7_at_frame_t = t; }
	if (a7 < s_fw_a7min) s_fw_a7min = a7;
	if (a7 > s_fw_a7max) s_fw_a7max = a7;
	if (t < s_fw_tnext || s_fw_samples >= s_fw_max) return;
	s_fw_tnext = t + s_fw_period;
	s_fw_samples++;
	uint32_t hit[FW_MAX_HITS], reads = 0, ok = 0;
	uint32_t n = fw_scan(s_fw_a7latch, s_fw_framepc, hit, FW_MAX_HITS, &reads, &ok, fw_read32);
	s_fw_hits_last = n;
	if (n) {
		if (s_fw_first_hit_addr == 0) s_fw_first_hit_addr = hit[0];
		else if (s_fw_first_hit_addr != hit[0]) s_fw_hit_addr_stable = 0;
	}
	uint32_t w[6]; int wok[6];
	for (int k = 0; k < 6; k++) {
		uint32_t va = s_fw_a7latch + (uint32_t)((k - 4) * 4);
		wok[k] = fw_read32(va, &w[k]); if (!wok[k]) w[k] = 0;
	}
	uint32_t chkok = 0;
	uint32_t chk = fw_chksum(s_fw_a7latch, s_fw_dumplen, &chkok);
	if (!s_fw_chk_have) { s_fw_chk0 = chk; s_fw_chk_have = 1; }
	else if (chk != s_fw_chk0) { s_fw_chk_changes++; s_fw_chk_change_t = t; s_fw_chk0 = chk; }
	fprintf(stderr, "[FRAMEW] S%03u t=%.3fs r24=0x%08x a7=0x%08x d_a7=%+d bpc=0x%08x "
	        "reads=%u ok=%u hits=%u chk=0x%08x/%u chg=%llu", s_fw_samples, t - s_fw_t0, r24, a7,
	        (int)((int64_t)a7 - (int64_t)s_fw_a7latch), bpc, reads, ok, n, chk, chkok,
	        (unsigned long long)s_fw_chk_changes);
	for (uint32_t i = 0; i < n; i++) fprintf(stderr, " @0x%08x", hit[i]);
	fprintf(stderr, "  L[-16..+4]=");
	for (int k = 0; k < 6; k++) fprintf(stderr, "%s%08x", k ? "," : "", wok[k] ? w[k] : 0xdeadbeefu);
	if (ok == 0) fprintf(stderr, "  <== READER DEAD: NON-MEASUREMENT");
	fprintf(stderr, "\n");
	if (s_fw_samples == 1) fw_dump_region("S001", s_fw_a7latch, s_fw_dumplen);
}

// ---------------------------------------------------------------------------
// NS_M18_DWELL_WORK (#1166) — COUNT THE GUEST'S OWN WORK INSIDE THE UNMASK DWELL.
//
// The QEMU oracle (docs/newworld-boot/I1166-QEMU-DWELL-ORACLE.md) measured a
// HEALTHY 9.2.1 Finder boot of the same park disk: the interval from ptch 420's
// `move.w d0,sr` at payload +0x7836 to the worker's exit band is ~13 ms and
// contains 16,265..20,863 68k instruction fetches and 71..94 interrupt services.
// Our corpus scores that same interval in HOST SECONDS ONLY, so it cannot tell
// "same work, slower" (a performance problem) from "far more work" (a fidelity
// defect). This counts the comparable unit on our side.
//
// Hosted at the SAME three DR dispatch sites as NS_M18_FRAME_WATCH — the two
// legacy-JIT sites plus the interp-lane site beside r24stream_emit, which is the
// one 68k observer documented to survive the VM-shadow publish. Placing it only
// at the legacy sites would reproduce the MEASURED blind spot that made a
// sibling lane's trajectory set-difference structurally unable to see this very
// routine (see the NS_M18_SYSTRAJ note at the interp site below).
//
// The rule, the units, the exit BAND and the endpoint observability control all
// live in SheepShaver/src/include/ns_dwell_work.h's DOMAIN block, and are unit
// tested by src/machine/test_ns_dwell_work.cpp (59 checks). Read that block
// before quoting any number from here.
int    s_dw_state = -1;      // -1 unparsed, 0 off, 1 armed
static double s_dw_t0    = 0.0;
static uint64_t s_dw_calls = 0;
static uint64_t s_dw_next_derive = 0;

static ns_dwell_work::DwellWork &dw_inst(void)
{
	static ns_dwell_work::DwellWork d;   // registers its Arming receipt here
	return d;
}

static void dw_lane_snapshot(uint64_t out[4]) { ns_arena_work::snapshot(out); }

// MEASURED TRAP, cost this lane its smoke boot: main_unix.cpp's [DUMP-DONE]
// atexit hook calls _exit(0), so atexit ran LIFO only down to that handler and
// everything registered EARLIER was never called. A handler registered at
// static-init time -- the earliest point there is -- was therefore GUARANTEED to
// be skipped on every NS_TERM_DUMP run, which is every diagnostic boot. Silence
// here would have read as "the guest never reached the unmask" -- the campaign's
// signature false headline. This TU's static-init registration below is the only
// static-init atexit registration in the tree, and so was the worst case of it.
//
// FIXED STRUCTURALLY: ns_exit_dumps.cpp interposes atexit, and [DUMP-DONE] now runs
// the whole pre-barrier set by hand before _exit and prints a [DUMP-REGISTRY]
// receipt naming every handler it ran and every one it deliberately held. The
// dual registration below is kept anyway -- it is idempotent, costs nothing, and
// an instrument should not depend on a single mechanism for its own liveness.
static int s_dw_reported = 0;
static void dw_atexit(void)
{
	if (s_dw_reported) return;
	s_dw_reported = 1;
	// The receipt is printed whether or not the instrument ever armed: an
	// UNARMABLE or NOT-REQUESTED verdict is the thing a reader needs most.
	dw_inst().report(stderr, "@atexit");
}

// Env parse at STATIC-INIT time, not on first hook call. A gate resolved lazily
// inside a hot path is silently unarmable when the hot path never runs, and a
// missing line then reads as "nothing happened" — the exact trap recorded in
// ns_instrument_guard.h (TRAP 4 / TRAP 6).
static void dw_init(void)
{
	const char *e = getenv("NS_M18_DWELL_WORK");
	const bool want = (e && *e && strcmp(e, "0") != 0);
	dw_inst().request(want);
	s_dw_state = want ? 1 : 0;
	NS_EXIT_DUMP(dw_atexit);    // unconditional: NOT-REQUESTED is a receipt too.
	                            // PRE-BARRIER (static init) -- rescued + named by
	                            // [DUMP-REGISTRY]; see the comment above.
	if (!want)
		return;
	s_dw_t0 = fw_now();
	dw_inst().set_lane_source(dw_lane_snapshot);
	fprintf(stderr, "[DWELLWORK] REQUESTED — window = ptch420 payload +0x7836 "
	        "(unmask) .. exit band +0x78aa/78ac/78b0/78f0/78f6/78f8; base is "
	        "RUN-LOCAL, derived and cross-checked from [$1804]-0x6a6e and "
	        "[$0570]-0x4ba8 (not yet resolved at this point in the boot)\n");
}
namespace { struct DwStaticInit { DwStaticInit() { dw_init(); } }; static DwStaticInit s_dw_static_init; }

void dw_record(uint32_t r24)
{
	if (__builtin_expect(s_dw_state != 1, true))
		return;
	ns_dwell_work::DwellWork &d = dw_inst();
	if (__builtin_expect(s_dw_calls == 0, false))
		NS_EXIT_DUMP(dw_atexit); // AFTER [DUMP-DONE]'s hook, so LIFO reaches us
	s_dw_calls++;
	if (__builtin_expect(!d.have_base(), false)) {
		// The base needs guest memory to be initialised, which it is not at
		// static-init time. Retry cheaply (once per 4096 dispatches) until the
		// two cells agree; a disagreeing pair NEVER arms, by construction.
		if (s_dw_calls < s_dw_next_derive)
			return;
		s_dw_next_derive = s_dw_calls + 4096;
		if (!d.derive_base(fw_read32))
			return;
		d.arm(fw_read32, s_dw_t0);
		fprintf(stderr, "[DWELLWORK] ARMED base=0x%08x open_r24=0x%08x "
		        "(cross-checked, 2 sources) after %llu dispatches\n",
		        d.base(), d.open_r24(), (unsigned long long)s_dw_calls);
	}
	d.observe(r24, fw_now(), NULL);
}

// ---------------------------------------------------------------------------
// NS_M18_VECTOR_HIST (#1166) — NAME THE INTERRUPT, PER VECTOR, ON OUR MACHINE.
//
// docs/newworld-boot/I1166-IN-DWELL-WORK.md closed the "how much work" question
// (at gates ON we do the HEALTHY amount) and left two open, both of which turn
// on the IDENTITY of the interrupt we service:
//
//   * we spend ~167 68k fetches per service where the oracle spends 222-229 —
//     CHEAPER, consistently. A different (cheaper) source and the same source
//     down a shorter path are very different findings, and one is a fidelity
//     defect. Nothing on our side named a vector.
//   * the margin model's REFILL term has never been measured here. 113 services
//     in 0.123 s is ~920/s against a 60 Hz source's ~7 — so most of the drain
//     was pending before the mask lifted, or arrives far faster than 60 Hz.
//
// ptch 420 installs its OWN VBR forwarding table (64 six-byte stubs at payload
// +0x46a2, table at +0x45a0), so the stub a dispatch lands on CARRIES the vector
// number in its address — no PIC read, no SR read, no machine-layer address, and
// therefore an answer that can be compared with a different emulator's.
//
// ⛔ The QEMU oracle's "every service is stub 22" is a QEMU-MODEL fact and is NOT
// carried across. This derives ours from our own guest.
//
// Hosted at the SAME three DR dispatch sites as dw_record, and scoring the SAME
// window — deliberately, so the two lanes' service counts adjudicate each other:
// dw_record infers services from the Ticks delta, this one OBSERVES them at the
// dispatch address. The unit suite pins the endpoints equal
// (src/machine/test_ns_vector_hist.cpp, 64 checks).
int      s_vh_state = -1;      // -1 unparsed, 0 off, 1 armed
static double   s_vh_t0    = 0.0;
static uint64_t s_vh_calls = 0;
static uint64_t s_vh_next_derive = 0;

static ns_vector_hist::VectorHist &vh_inst(void)
{
	static ns_vector_hist::VectorHist v;   // registers its Arming receipt here
	return v;
}

// Registered from BOTH static init and the first dispatch, behind a once-guard —
// for the reason spelled out above dw_atexit: [DUMP-DONE]'s atexit hook calls
// _exit(0), so anything registered EARLIER than it is skipped on every
// NS_TERM_DUMP boot, and the silence reads as "the guest never got there".
static int s_vh_reported = 0;
static void vh_atexit(void)
{
	if (s_vh_reported) return;
	s_vh_reported = 1;
	vh_inst().report(stderr, "@atexit", fw_now());
}

static void vh_init(void)
{
	const char *e = getenv("NS_M18_VECTOR_HIST");
	const bool want = (e && *e && strcmp(e, "0") != 0);
	vh_inst().request(want);
	s_vh_state = want ? 1 : 0;
	atexit(vh_atexit);          // unconditional: NOT-REQUESTED is a receipt too
	if (!want)
		return;
	s_vh_t0 = fw_now();
	fprintf(stderr, "[VECHIST] REQUESTED — per-vector exception histogram through "
	        "ptch 420's own VBR (64 six-byte stubs at payload +0x46a2; stub index "
	        "== 68k vector number), partitioned pre / in-dwell / post around the "
	        "SAME window ns_dwell_work scores; base is RUN-LOCAL, derived and "
	        "cross-checked from [$1804]-0x6a6e and [$0570]-0x4ba8\n");
}
namespace { struct VhStaticInit { VhStaticInit() { vh_init(); } }; static VhStaticInit s_vh_static_init; }

void vh_record(uint32_t r24)
{
	if (__builtin_expect(s_vh_state != 1, true))
		return;
	ns_vector_hist::VectorHist &v = vh_inst();
	if (__builtin_expect(s_vh_calls == 0, false))
		atexit(vh_atexit);      // AFTER [DUMP-DONE]'s hook, so LIFO reaches us
	s_vh_calls++;
	if (__builtin_expect(!v.have_base(), false)) {
		// Guest memory is not initialised at static-init time; retry cheaply
		// until the two cells agree. A disagreeing pair NEVER arms.
		if (s_vh_calls < s_vh_next_derive)
			return;
		s_vh_next_derive = s_vh_calls + 4096;
		if (!v.derive_base(fw_read32))
			return;
		v.arm(s_vh_t0, fw_now(), fw_read32);
		fprintf(stderr, "[VECHIST] ARMED base=0x%08x open_r24=0x%08x "
		        "stub0_r24=0x%08x (cross-checked, 2 sources) after %llu dispatches\n",
		        v.base(), v.open_r24(), v.stub_r24(0),
		        (unsigned long long)s_vh_calls);
	}
	v.observe(r24, fw_now());
}

// NS_M18_VM_CS_BRACKET (#1166) -- chronology around the selector-0 acquire
// whose missing selector-1 partner distinguishes the terminal park.  This is
// hosted at all three postpublish-capable DR seams below; r24 is leader+2 and
// gpr(1) is the active DR A7 at those seams.  The fixed ring is read-only and
// deliberately cannot acknowledge a vector or repair the guest critical state.
int s_vmcs_state = -1;
static uint64_t s_vmcs_calls = 0, s_vmcs_next_derive = 0;
static int s_vmcs_reported = 0;
static ns_vm_cs_bracket::Bracket &vmcs_inst(void)
{
	static ns_vm_cs_bracket::Bracket b;
	return b;
}
static void vmcs_atexit(void)
{
	if (s_vmcs_reported) return;
	s_vmcs_reported = 1;
	vmcs_inst().report(stderr);
}
static void vmcs_init(void)
{
	const char *e = getenv("NS_M18_VM_CS_BRACKET");
	s_vmcs_state = e && *e && strcmp(e, "0") != 0 ? 1 : 0;
	NS_EXIT_DUMP(vmcs_atexit);
	if (s_vmcs_state)
		fprintf(stderr, "[VMCS] REQUESTED observation-only cap=64 r24=leader+2; "
		        "awaiting two-source ptch420 base authentication\n");
}
namespace { struct VmcsStaticInit { VmcsStaticInit() { vmcs_init(); } }; static VmcsStaticInit s_vmcs_static_init; }
void vmcs_record(uint32_t r24, uint32_t a7)
{
	if (__builtin_expect(s_vmcs_state != 1, true)) return;
	if (__builtin_expect(s_vmcs_calls++ == 0, false)) NS_EXIT_DUMP(vmcs_atexit);
	ns_vm_cs_bracket::Bracket &b = vmcs_inst();
	if (__builtin_expect(!b.armed(), false)) {
		if (s_vmcs_calls < s_vmcs_next_derive) return;
		s_vmcs_next_derive = s_vmcs_calls + 4096;
		if (!b.derive(fw_read32)) return;
		fprintf(stderr, "[VMCS] ARMED base=0x%08x (cross-checked, two sources)\n", b.base());
	}
	b.observe(r24, a7);
}

// ---------------------------------------------------------------------------
// NS_PROBE_68K=0x68KPC[:N][@fields] (instrument-batch item 2): 68k-PC probe at the DR
// dispatch hook — the same JIT-dispatcher block-entry point the r24 ring records
// from. 68k PCs are PPC-probe-blind (NS_PROBE_PC keys on PPC block-entry PCs);
// this fires when guest r24 (the DR emulator's 68k PC) TRANSITIONS to the target
// value, dumping the 68k register file (DR map: D0-D7 = r8-r15, A0-A6 = r16-r22,
// A7 = r1) plus the PPC dispatch context. First N matches (default 8), LINEAR
// (every match), edge-triggered: consecutive dispatcher entries with r24 still
// at the target count as ONE match (the DR executes several PPC blocks per 68k
// insn). NOTE the r24 word+2 convention: while the DR executes the 68k word at
// X, r24 reads X+2 — pass the value you expect r24 to HOLD (e.g. to catch
// execution of 0x5000f246, probe 0x5000f248). Zero cost unset (-1 -> parse
// once -> 0 forever, same pattern as the rings).
//
// IMPORTANT — tool selection: NS_PROBE_68K fires at 68k instruction boundaries
// inside the DR emulator. NS_PROBE_PC fires at PPC JIT block-entry boundaries.
// They are mutually blind: a 68k PC address (0x5000xxxx inside the DR) will
// never trigger NS_PROBE_PC, and a pure PPC address will never trigger
// NS_PROBE_68K. If your probe never fires, check you used the right one.
//
// On first call (state=-1) this function only parses NS_PROBE_68K. The one-shot
// "[DR68K] first instruction" line is NOT emitted here: see ns_dr68k_first_check()
// (#2848). This hook runs at EVERY JIT block entry, so its first call is simply the
// first block of the run (the NanoKernel cold entry on research-flat), not a 68k
// dispatch.
static uint32_t s_probe68k_pc = 0;
static uint32_t s_probe68k_max = 8;
static int      s_probe68k_allbands = 0; // NS_PROBE_68K_ALLBANDS: 0 arena-only (default), 1 widened

// ---- NS_PROBE_68K optional field dump (extends the count-only probe) --------
// Syntax:  NS_PROBE_68K=0xPC[:N][@field1,field2,...]
//   0xPC       the 68k logical PC (r24 value) to match, as before.
//   :N         optional match-count cap (default 8), as before. Purely numeric.
//   @fields    optional comma-separated list of things to dump AT each match.
// The '@' is the unambiguous separator: ':N' stays a pure decimal cap, and the
// field list only ever appears after '@'. When @fields is present we emit a
// focused custom line (header + the requested fields) INSTEAD of the legacy
// full D0-D7/A0-A7 register block; when it is absent the legacy full dump is
// unchanged (backward compatible). Cadence is unchanged: the existing linear,
// edge-triggered "first N matches" cap governs how often fields print.
//
// Field syntax (68k register names, mapped to the DR's PPC regfile per the map
// D0-D7=gpr[8..15], A0-A6=gpr[16..22], A7(SP)=gpr[1]):
//   dN            68k data register N (0-7)
//   aN            68k address register N (0-7)
//   [0xADDR]      32-bit word at absolute guest address ADDR
//   [aN:SIZE]     SIZE bytes starting at the addr in aN (hex; 0x optional)
//   [dN:SIZE]     SIZE bytes starting at the addr in dN
//   [[aN+OFF]]    word at the address held in the word at aN+OFF (hex)
//                 prints both addresses and refuses non-RAM pointers
// SIZE is clamped to 4KB; memory dumps print 8 words/line with +offset labels.
// Example:  NS_PROBE_68K=0x5019cdfa:20@d0,d1,a0,a1,[a0:0x60],[0x8de]
// Strict observer: reads guest regs/memory only, refuses MMIO reads, never
// writes. Zero cost when NS_PROBE_68K is unset (the arm block never runs).
enum p68k_ftype { P68K_REG, P68K_MEM_ABS, P68K_MEM_REG, P68K_MEM_CHAIN };
struct p68k_field {
	p68k_ftype type;
	uint32_t   gpr;    // PPC gpr index (P68K_REG / P68K_MEM_REG base)
	uint32_t   addr;   // absolute guest addr (P68K_MEM_ABS)
	uint32_t   size;   // byte count (P68K_MEM_REG)
	uint32_t   offset; // first dereference offset (P68K_MEM_CHAIN)
	char       label[4]; // "d0".."a7" for display
};
#define PROBE68K_MAXFIELDS 16
static p68k_field s_probe68k_fields[PROBE68K_MAXFIELDS];
static int        s_probe68k_nfields = 0;

// Map a 68k register token (letter 'd'/'a' + index) to its PPC gpr slot in the
// DR emulator's regfile. Returns -1 for an out-of-range/unknown register.
static int probe68k_map_reg(char letter, int n) {
	if (letter == 'd' && n >= 0 && n <= 7) return 8 + n;
	if (letter == 'a' && n >= 0 && n <= 6) return 16 + n;
	if (letter == 'a' && n == 7)           return 1;   // A7 (SP) lives in r1
	return -1;
}

// Parse the '@field,field,...' list into s_probe68k_fields. `s` points just past
// the '@'. Silently skips malformed tokens (developer tool). Returns field count.
static int probe68k_parse_fields(const char *s) {
	int nf = 0;
	while (*s && nf < PROBE68K_MAXFIELDS) {
		while (*s == ',' || *s == ' ') s++;
		if (!*s) break;
		if (*s == '[') {
			// memory field: [0xADDR] or [rN:SIZE]
			const char *p = s + 1;
			if (*p == '[' && (p[1] == 'd' || p[1] == 'a')) {
				// A handle cell changes identity between boots. Reading its current
				// pointee at the same dispatch boundary prevents an exit-time RAM
				// snapshot from being mistaken for its value at the call (#2043).
				char letter = p[1];
				int n = (p[2] >= '0' && p[2] <= '9') ? p[2] - '0' : -1;
				int gi = probe68k_map_reg(letter, n);
				if (gi >= 0 && p[3] == '+') {
					char *end = NULL;
					unsigned long off = strtoul(p + 4, &end, 16);
					if (end != p + 4 && end[0] == ']' && end[1] == ']' && off <= 0x1000) {
						s_probe68k_fields[nf].type = P68K_MEM_CHAIN;
						s_probe68k_fields[nf].gpr = (uint32_t)gi;
						s_probe68k_fields[nf].offset = (uint32_t)off;
						snprintf(s_probe68k_fields[nf].label, 4, "%c%d", letter, n);
						nf++;
					}
				}
			} else if (*p == 'd' || *p == 'a') {
				char letter = *p++;
				int n = (*p >= '0' && *p <= '9') ? (*p++ - '0') : -1;
				int gi = probe68k_map_reg(letter, n);
				uint32_t sz = 0x40;               // default window
				if (*p == ':') sz = (uint32_t)strtoul(p + 1, NULL, 16);
				if (sz > 0x1000) sz = 0x1000;     // clamp to 4KB
				if (gi >= 0) {
					s_probe68k_fields[nf].type = P68K_MEM_REG;
					s_probe68k_fields[nf].gpr  = (uint32_t)gi;
					s_probe68k_fields[nf].size = sz;
					snprintf(s_probe68k_fields[nf].label, 4, "%c%d", letter, n);
					nf++;
				}
			} else {
				uint32_t a = (uint32_t)strtoul(p, NULL, 16);
				s_probe68k_fields[nf].type = P68K_MEM_ABS;
				s_probe68k_fields[nf].addr = a;
				s_probe68k_fields[nf].label[0] = 0;
				nf++;
			}
			const char *close = strchr(s, ']');
			s = close ? close + 1 : s + strlen(s);
		} else if (*s == 'd' || *s == 'a') {
			// register field: dN / aN
			char letter = *s++;
			int n = (*s >= '0' && *s <= '9') ? (*s++ - '0') : -1;
			int gi = probe68k_map_reg(letter, n);
			if (gi >= 0) {
				s_probe68k_fields[nf].type = P68K_REG;
				s_probe68k_fields[nf].gpr  = (uint32_t)gi;
				snprintf(s_probe68k_fields[nf].label, 4, "%c%d", letter, n);
				nf++;
			}
		} else {
			s++; // skip stray char
		}
	}
	return nf;
}

// Emit the parsed field list for one match, reading from the DR regfile `r`.
static void probe68k_emit_fields(powerpc_registers *r) {
	for (int i = 0; i < s_probe68k_nfields; i++) {
		const p68k_field &f = s_probe68k_fields[i];
		if (f.type == P68K_REG) {
			fprintf(stderr, " %s=0x%08x", f.label, (uint32_t)r->gpr[f.gpr]);
		} else if (f.type == P68K_MEM_ABS) {
			if (vm_is_mmio(f.addr)) {
				fprintf(stderr, " [0x%08x]=<MMIO-refused>", f.addr);
			} else {
				// Read the EXACT 4 bytes AT f.addr, honoring MISALIGNMENT. The old
				// `f.addr & ~3` silently read the aligned word instead -- so probing a
				// misaligned guest long (e.g. Ticks, a LONG at low-mem 0x16A) read the
				// WRONG word and its always-0 high bytes, which faked a "frozen Ticks"
				// wall (#311, 2026-07-19). Big-endian assemble across the two aligned
				// words when off != 0.
				uint32_t base = f.addr & ~3u, off = f.addr & 3u;
				uint32_t v = vm_read_memory_4(base);
				if (off) v = (v << (off * 8)) |
				             (vm_read_memory_4(base + 4) >> ((4 - off) * 8));
				fprintf(stderr, " [0x%08x]=0x%08x", f.addr, v);
			}
		} else if (f.type == P68K_MEM_CHAIN) {
			uint32_t base = (uint32_t)r->gpr[f.gpr];
			uint32_t slot = base + f.offset;
			// This observer only claims RAM-backed handle cells. Bad pointers
			// must print as refused rather than making the diagnostic itself
			// fault the emulator or invoke a side-effecting MMIO read.
			if (slot < base || slot > 0xffffffffu - 3u ||
			    !guest_range_ok(slot, RAMBase, RAMSize) ||
			    !guest_range_ok(slot + 3u, RAMBase, RAMSize) ||
			    vm_is_mmio(slot)) {
				fprintf(stderr, " [[%s+0x%x]]=<slot-refused>", f.label, f.offset);
			} else {
				uint32_t cell = vm_read_memory_4(slot);
				if (cell > 0xffffffffu - 3u ||
				    !guest_range_ok(cell, RAMBase, RAMSize) ||
				    !guest_range_ok(cell + 3u, RAMBase, RAMSize) || vm_is_mmio(cell))
					fprintf(stderr, " [[%s+0x%x]]=cell:0x%08x pointee:<refused>",
					        f.label, f.offset, cell);
				else
					fprintf(stderr, " [[%s+0x%x]]=cell:0x%08x pointee:0x%08x",
					        f.label, f.offset, cell, vm_read_memory_4(cell));
			}
		} else { // P68K_MEM_REG
			uint32_t base = (uint32_t)r->gpr[f.gpr];
			fprintf(stderr, "\n  mem[%s=0x%08x +0x0000..+0x%04x]:", f.label, base, f.size);
			uint32_t nwords = (f.size + 3) / 4;
			for (uint32_t wi = 0; wi < nwords; wi++) {
				uint32_t a = base + wi * 4;
				if ((wi & 7) == 0) fprintf(stderr, "\n    +0x%04x:", wi * 4);
				if (vm_is_mmio(a)) { fprintf(stderr, " <refused>"); continue; }
				fprintf(stderr, " %08x", vm_read_memory_4(a & ~3u));
			}
			fprintf(stderr, "\n");
		}
	}
	fprintf(stderr, "\n");
}
// True once a block-entry hook has seen a block inside the DR emulator arena, which
// is the same moment the "[DR68K] first instruction" line prints. Env-independent:
// not gated on NS_PROBE_68K. #2848: this used to read s_probe68k_state >= 0, which
// flips on the FIRST JIT BLOCK OF ANY RUN, so it reported dr68k=1 on research-flat
// runs where no 68k code ever ran (jDR=0, [PROGRESS hwm] VOID). What 0 does NOT
// establish: the hooks are hosted in the legacy-JIT block-entry lane and
// only see the NewWorld DR arena [NS_DR_ARENA_LO, NS_DR_ARENA_HI); a profile that
// runs 68k code elsewhere reads 0 here. ns_dr68k_not_seen_report() says so at exit.
extern "C" int SheepDR68KStarted(void) { return s_dr68k_first_seen ? 1 : 0; }

// S62c event-gate: true once the 68k DR has advanced PAST the flood-sensitive early
// ROM hardware/Toolbox init (VIA poll ~0x50000560, Toolbox-init loop 0x50004xxx).
// The host 60Hz tick gates on this so it never injects an EXT during early init —
// which perturbs the VIA IFR bits the ROM polls there and derails the boot
// (measured: with the tick flooding from t=0 the boot sticks at 0x50004ab0 with
// program_max=0; deferring it lets the boot pass on its own to program_max=8). This
// is an EVENT, not a wall-clock delay — robust to host speed. No deadlock: the boot
// reaches the Toolbox loop on its own (DEC-driven), so the gate always eventually
// opens. Set from probe68k_check (runs per DR block dispatch).

extern "C" int SheepDRPastEarlyInit(void) { return g_dr_past_early_init ? 1 : 0; }


/* #447: GATE3's triage budget was a function-static, so a same-PID restart left
 * generation 2 with zero slots and no way to tell "no out-of-range dispatch" from
 * "budget already spent in generation 1". Re-armed per boot generation below. */


/* These are boot-generation latches, not process-lifetime conclusions.  The
 * nanokernel clears the firmware handoff block on each ROM entry, so the first
 * DR dispatch of a restarted boot must seed it again. */
extern "C" void SheepResetDRBootLatches(void)
{
	g_cpu_boot_state.reset();
	s_probe68k_state = -1;
	/* WP5 C1: -1 makes the NS_PROBE_68K hook parse again on this generation's
	 * first DR block; the dispatcher only calls it while its mask bit is set. */
	ns_dispatch_observe_arm(NS_DOBS_PROBE68K);
}

// NewSheep (ns_m18, HEAVY 68k): reproduce the OpenFirmware -> Mac OS ROM top-of-RAM
// firmware-handoff param block. On a real NewWorld boot OF fills a small block at
// guest 0x1fffffe4 (info/boot-stack base, RAM size, a 0xffffffff-terminated region
// table) before the 68k world starts; StartInit's RAM-config sub-init (0x50000624)
// reads it and computes the boot stack a7 = 0x180000 + [0x1fffffe4]. Our OF-less
// HEAVY producer never builds it AND the guest NK RAM-clear (pc 0x00f12000) zeroes
// it, so StartInit reads 0 -> a7=0 -> push faults at 68k PC 0x5000064a (verified
// 2026-06-19, two-method: measured zero block + intervention seed advances the boot;
// QEMU-differential confirmed the block is OF-filled). We populate it here at the
// FIRST DR dispatch (post-NK-clear, pre-StartInit), computing values from OUR RAM
// config -- NOT QEMU's 512MB layout (those walk off our arena edge). Implicitly
// gated on the HEAVY arena (ns_m18_natmem_emu_base != 0): a no-op on non-HEAVY boots
// (e2e 8.6 -> base is 0), so it cannot regress them. Opt-out: NS_M18_NO_FW_HANDOFF.
void ns_m18_seed_fw_handoff_block(void) {
	// One-shot latch (#270/#1084): the AArch64 dispatcher calls this before
	// selecting JIT, pure interpreter, or a range-forced interpreter block.
	// Latch so it plants the OF->Mac-OS-ROM block exactly once regardless of
	// which engine wins, and so a repeat block-entry can't re-seed
	// (idempotent by construction; the writes below are also idempotent, but the
	// latch keeps the [FW-HANDOFF] log line to a single emission). Latched only
	// AFTER a genuine HEAVY seed, so a pre-natmem or opt-out call cannot arm it.
	if (s_fw_handoff_done) return;
	if (!ns_m18_natmem_emu_base) return;                 // HEAVY path only
	{ const char *o = getenv("NS_M18_NO_FW_HANDOFF"); if (o && *o && *o != '0') return; }
	// #88: BootGlobsAddr = RAMBase+RAMSize-0x1c (main.cpp), the SAME base the StartInit
	// reader lea's into a6 (rom_patches.cpp:3001). Was hardcoded 0x1fffffe4 = correct ONLY
	// at 256 MB; at other ramsizes the seeder wrote to the 256 MB address while the reader
	// looked at RAMBase+RAMSize-0x1c -> mismatch (128 MB: seeder faults at 0x1fffffe0 above
	// RAM; 512 MB: reader walks off the top at 0x30000000). Tracking RAMSize fixes both.
	const uint32_t BLK = BootGlobsAddr;                  // = RAMBase+RAMSize-0x1c (= 0x1fffffe4 at 256 MB)
	const uint32_t info_base = 0x00100000u;              // info-record / boot-stack base -> a7 = 0x180000 + this = 0x280000 (in our low RAM)
	vm_write_memory_4(BLK - 4, info_base);               // [a6-4] region-table ptr (unread by 0x50000624; benign in-bounds)
	vm_write_memory_4(BLK,     info_base);               // [a6]   info-record ptr / boot-stack base
	vm_write_memory_4(BLK + 4, RAMSize);                 // [a6+4] RAM size (routine needs >= 0x200000; ours is RAMSize)
	vm_write_memory_4(BLK + 8, 0xffffffffu);             // [a6+8] region-table sentinel -> terminates the upward walk in-bounds
	s_fw_handoff_done = true;                             // #270: latch AFTER a genuine seed
	fprintf(stderr, "[FW-HANDOFF] populated OF->MacOSROM block @0x%08x "
	        "(info/stack=0x%08x ramsize=0x%08x sentinel @+0x8) [HEAVY]\n",
	        BLK, info_base, (unsigned)RAMSize);
}


// NS_DR_R24_ALLOC_SNAPSHOT (#314 recon, default-OFF): bounded, exit-only
// snapshot of the exact ATADisk allocation, final bulk-read parameter block,
// cache-publication contract, checksum, and loaded-driver handoff.  This
// answers late trajectory questions without printing from the live boot:
// distinguish request/result, disk-address, destination-memory, and execution
// failures at one stable set of 68k anchors.
//
// Safety/phase gate: the diagnostic is inert without NS_DR_R24_STREAM and until
// a non-zero NS_DR_R24_START_PC has genuinely armed that adjacency-faithful stream.
// Milestone-5 loaded 68k code can execute through out-of-arena PPC, so accept
// either the canonical DR arena or an r24 in a measured 68k execution band.
// Structural 68k fields use ns_m18_zone_rdword(), which returns 0xffffffff for
// an unmapped guest address.  The explicit three-view snapshots intentionally
// use independent NATMEM_EMU and paged/VM readers.  The PCs below are raw r24
// values (real 68k PC + 2):
//   0x5019d6bc  before $A71E NewPtrSysClear (D0=request)
//   0x5019d6be  after  $A71E returns (A0=result)
//   0x500365ca  allocator entry after A3/A4 arguments are loaded
//   0x500365d4  physical-block walk head
struct ns_r24_alloc_sample {
	uint64_t seq;
	uint32_t bpc, d1, d2, d4, a3, a4, a6, a7;
	uint32_t zone, zcb_free, bklim, block_size;
};

struct ns_r24_mem_views {
	uint32_t ea;
	uint32_t flat[4], emu[4], paged[4], pa[4];
	uint8_t paged_ok, paged_soft;
};

struct ns_r24_read_pb {
	uint32_t bpc, d3, d7, a6, pb, buffer, requested, actual;
	uint32_t geometry;
	uint16_t geom[4], cylinder;
	uint8_t sector, drive_head;
};

struct ns_r24_ddr_load_sample {
	uint32_t bpc, d0, d3, a0, ea, value, word10, word14;
};

struct ns_r24_d3_event {
	uint32_t bpc, r24, before, after;
};

struct ns_r24_d3_timeline_sample {
	uint32_t bpc, r24, d0, d3, a0, a7;
};

static int s_r24alloc_state = -1;
static bool s_r24alloc_have_pre = false, s_r24alloc_have_post = false;
static bool s_r24alloc_have_entry = false;
static uint32_t s_r24alloc_pre_d0 = 0, s_r24alloc_pre_a6 = 0, s_r24alloc_pre_a7 = 0;
static uint32_t s_r24alloc_pre_bpc = 0;
static uint32_t s_r24alloc_pre_ddr = 0, s_r24alloc_pre_block_size = 0;
static uint32_t s_r24alloc_pre_driver_size = 0, s_r24alloc_pre_driver_index = 0;
static uint32_t s_r24alloc_pre_ddr_words[3];
static uint32_t s_r24alloc_post_d0 = 0, s_r24alloc_post_a0 = 0;
static uint32_t s_r24alloc_post_a6 = 0, s_r24alloc_post_a7 = 0;
static uint32_t s_r24alloc_post_bpc = 0;
static bool s_r24alloc_have_publish = false, s_r24alloc_have_driver_call = false;
static bool s_r24alloc_have_driver_entry = false;
static uint32_t s_r24alloc_publish_bpc = 0, s_r24alloc_publish_d0 = 0;
static uint32_t s_r24alloc_publish_a0 = 0, s_r24alloc_publish_a1 = 0;
static uint32_t s_r24alloc_publish_regs[16];
static ns_r24_mem_views s_r24alloc_publish_views;
static bool s_r24alloc_have_checksum = false;
static uint32_t s_r24alloc_checksum_bpc = 0, s_r24alloc_checksum_regs[16];
static uint32_t s_r24alloc_checksum_expected = 0;
static ns_r24_mem_views s_r24alloc_checksum_a0_views;
static bool s_r24alloc_have_read_pre = false, s_r24alloc_have_read_post = false;
static ns_r24_read_pb s_r24alloc_read_pre, s_r24alloc_read_post;
static bool s_r24alloc_have_ddr_pre = false, s_r24alloc_have_ddr_after = false;
static ns_r24_ddr_load_sample s_r24alloc_ddr_pre;
static ns_r24_ddr_load_sample s_r24alloc_ddr_first, s_r24alloc_ddr_last;
static ns_r24_ddr_load_sample s_r24alloc_ddr_after;
static uint64_t s_r24alloc_ddr_mid_hits = 0;
static bool s_r24alloc_d3_watch = false;
static uint32_t s_r24alloc_d3_last = 0;
static ns_r24_d3_event s_r24alloc_d3_events[32];
static uint32_t s_r24alloc_d3_event_count = 0;
static ns_r24_d3_timeline_sample s_r24alloc_d3_timeline[128];
static uint32_t s_r24alloc_d3_timeline_count = 0;
static uint32_t s_r24alloc_call_bpc = 0, s_r24alloc_call_a0 = 0;
static ns_r24_mem_views s_r24alloc_call_views;
static uint32_t s_r24alloc_entry_bpc = 0, s_r24alloc_entry_r24 = 0;
static ns_r24_mem_views s_r24alloc_entry_views;
static ns_r24_alloc_sample s_r24alloc_entry;
static ns_r24_alloc_sample s_r24alloc_first[8], s_r24alloc_last[8];
static uint64_t s_r24alloc_loops = 0, s_r24alloc_repeats = 0;
static uint64_t s_r24alloc_zero_sizes = 0, s_r24alloc_overshoots = 0;
static uint32_t s_r24alloc_prev_a4 = 0xffffffffu;

static inline uint32_t ns_r24alloc_read(uint32_t base, uint32_t off) {
	if (!base || base > 0xffffffffu - off) return 0xffffffffu;
	return ns_m18_zone_rdword(base + off);
}

static inline uint32_t ns_r24alloc_read_byte(uint32_t addr) {
	uint32_t v = ns_m18_zone_rdword(addr & ~3u);
	if (v == 0xffffffffu) return v;
	return (v >> ((3u - (addr & 3u)) * 8u)) & 0xffu;
}

static inline uint32_t ns_r24alloc_read_half(uint32_t addr) {
	uint32_t hi = ns_r24alloc_read_byte(addr);
	uint32_t lo = ns_r24alloc_read_byte(addr + 1);
	if (hi == 0xffffffffu || lo == 0xffffffffu) return 0xffffffffu;
	return (hi << 8) | lo;
}

static inline uint32_t ns_r24alloc_read_long(uint32_t addr) {
	uint32_t b0 = ns_r24alloc_read_byte(addr);
	uint32_t b1 = ns_r24alloc_read_byte(addr + 1);
	uint32_t b2 = ns_r24alloc_read_byte(addr + 2);
	uint32_t b3 = ns_r24alloc_read_byte(addr + 3);
	if (b0 == 0xffffffffu || b1 == 0xffffffffu ||
	    b2 == 0xffffffffu || b3 == 0xffffffffu) return 0xffffffffu;
	return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
}

static void ns_r24alloc_capture_regs(uint32_t dst[16], powerpc_registers *r) {
	for (unsigned i = 0; i < 8; i++) dst[i] = (uint32_t)r->gpr[8 + i];
	for (unsigned i = 0; i < 8; i++) dst[8 + i] = (uint32_t)r->gpr[16 + i];
}

static ns_r24_mem_views ns_r24alloc_capture_views(uint32_t ea) {
	ns_r24_mem_views v;
	memset(&v, 0, sizeof(v));
	v.ea = ea;
	for (unsigned i = 0; i < 4; i++) {
		uint32_t a = ea + i * 4u;
		v.flat[i] = ns_r24alloc_read(a, 0);
		v.emu[i] = 0xffffffffu;
		if (ns_m18_natmem_emu_base && guest_range_ok(a, RAMBase, RAMSize)) {   // #1173: guest_ptr_bounds.h
			uint32_t hostw = *(volatile uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + a);
			v.emu[i] = __builtin_bswap32(hostw);
		}
		uint32_t pa = a;
		pml_regime_t regime = PML_IDENTITY;
		if (pml_translate(pml_live(), a, &pa, &regime)) {
			v.paged_ok |= (uint8_t)(1u << i);
			if (regime == PML_SOFTMMU) v.paged_soft |= (uint8_t)(1u << i);
			v.pa[i] = pa;
			v.paged[i] = vm_read_memory_4(a);
		} else {
			v.pa[i] = 0xffffffffu;
			v.paged[i] = 0xffffffffu;
		}
	}
	return v;
}

static void ns_r24alloc_print_views(const char *which, const ns_r24_mem_views &v) {
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] %s ea=%08x "
	        "flat=%08x/%08x/%08x/%08x emu=%08x/%08x/%08x/%08x "
	        "paged=%08x/%08x/%08x/%08x pa=%08x/%08x/%08x/%08x ok=%x soft=%x\n",
	        which, v.ea,
	        v.flat[0], v.flat[1], v.flat[2], v.flat[3],
	        v.emu[0], v.emu[1], v.emu[2], v.emu[3],
	        v.paged[0], v.paged[1], v.paged[2], v.paged[3],
	        v.pa[0], v.pa[1], v.pa[2], v.pa[3],
	        v.paged_ok, v.paged_soft);
}

static void ns_r24alloc_print_regs(const char *which, uint32_t bpc, const uint32_t regs[16]) {
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] %s bpc=%08x "
	        "d0-d7=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x "
	        "a0-a7=%08x/%08x/%08x/%08x/%08x/%08x/%08x/%08x\n",
	        which, bpc,
	        regs[0], regs[1], regs[2], regs[3], regs[4], regs[5], regs[6], regs[7],
	        regs[8], regs[9], regs[10], regs[11], regs[12], regs[13], regs[14], regs[15]);
}

static ns_r24_read_pb ns_r24alloc_capture_read_pb(uint32_t bpc, powerpc_registers *r) {
	ns_r24_read_pb p;
	memset(&p, 0, sizeof(p));
	p.bpc = bpc;
	p.d3 = (uint32_t)r->gpr[11];
	p.d7 = (uint32_t)r->gpr[15];
	p.a6 = (uint32_t)r->gpr[22];
	p.pb = p.a6 - 0x4dau;
	p.buffer = ns_r24alloc_read_long(p.pb + 0x38u);
	p.requested = ns_r24alloc_read_long(p.pb + 0x3cu);
	p.actual = ns_r24alloc_read_long(p.pb + 0x40u);
	p.sector = (uint8_t)ns_r24alloc_read_byte(p.pb + 0x4au);
	p.cylinder = (uint16_t)ns_r24alloc_read_half(p.pb + 0x4cu);
	p.drive_head = (uint8_t)ns_r24alloc_read_byte(p.pb + 0x4eu);
	p.geometry = p.a6 - 0x422u;
	for (unsigned i = 0; i < 4; i++)
		p.geom[i] = (uint16_t)ns_r24alloc_read_half(p.geometry + i * 2u);
	return p;
}

static void ns_r24alloc_print_read_pb(const char *which, const ns_r24_read_pb &p) {
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] %s bpc=%08x d3=%08x d7=%08x a6=%08x "
	        "pb=%08x buffer=%08x request=%08x actual=%08x "
	        "CHS=%04x/%02x/%02x drive-head=%02x geometry@%08x=%04x/%04x/%04x/%04x\n",
	        which, p.bpc, p.d3, p.d7, p.a6, p.pb, p.buffer, p.requested, p.actual,
	        p.cylinder, p.drive_head & 0x0fu, p.sector, p.drive_head,
	        p.geometry, p.geom[0], p.geom[1], p.geom[2], p.geom[3]);
}

static ns_r24_ddr_load_sample ns_r24alloc_capture_ddr_load(uint32_t bpc,
		powerpc_registers *r) {
	ns_r24_ddr_load_sample s;
	memset(&s, 0, sizeof(s));
	s.bpc = bpc;
	s.d0 = (uint32_t)r->gpr[8];
	s.d3 = (uint32_t)r->gpr[11];
	s.a0 = (uint32_t)r->gpr[16];
	s.ea = s.a0 + s.d0 + 0x12u;
	s.value = ns_r24alloc_read_long(s.ea);
	s.word10 = ns_r24alloc_read(s.a0 + s.d0, 0x10u);
	s.word14 = ns_r24alloc_read(s.a0 + s.d0, 0x14u);
	return s;
}

static void ns_r24alloc_print_ddr_load(const char *which,
		const ns_r24_ddr_load_sample &s) {
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] %s bpc=%08x d0=%08x d3=%08x a0=%08x "
	        "ea=%08x value=%08x aligned[+10/+14]=%08x/%08x\n",
	        which, s.bpc, s.d0, s.d3, s.a0, s.ea, s.value,
	        s.word10, s.word14);
}

static ns_r24_alloc_sample ns_r24alloc_make_sample(uint64_t seq, uint32_t bpc,
		powerpc_registers *r) {
	ns_r24_alloc_sample s;
	memset(&s, 0, sizeof(s));
	s.seq = seq;
	s.bpc = bpc;
	s.d1 = (uint32_t)r->gpr[9];
	s.d2 = (uint32_t)r->gpr[10];
	s.d4 = (uint32_t)r->gpr[12];
	s.a3 = (uint32_t)r->gpr[19];
	s.a4 = (uint32_t)r->gpr[20];
	s.a6 = (uint32_t)r->gpr[22];
	s.a7 = (uint32_t)r->gpr[1];
	s.zone = ns_r24alloc_read(s.a6, 0x18);
	s.zcb_free = ns_r24alloc_read(s.zone, 0x0c);
	s.bklim = ns_r24alloc_read(s.zone, 0x40);
	s.block_size = ns_r24alloc_read(s.a4, 8);
	return s;
}

static void ns_r24alloc_print_sample(const char *which, const ns_r24_alloc_sample &s) {
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] %s seq=%llu bpc=%08x d1=%08x d2=%08x d4=%08x "
	        "a3=%08x a4=%08x a6=%08x a7=%08x zone=%08x zcbFree=%08x "
	        "bkLim=%08x [a4+8]=%08x\n",
	        which, (unsigned long long)s.seq, s.bpc, s.d1, s.d2, s.d4,
	        s.a3, s.a4, s.a6, s.a7, s.zone, s.zcb_free, s.bklim, s.block_size);
}

static void ns_r24alloc_dump(void) {
	if (s_r24alloc_state != 1) return;
	fprintf(stderr,
	        "[R24-ALLOC-SNAPSHOT] late_anchor=%08x armed=%d pre=%d post=%d entry=%d "
	        "loops=%llu repeated-a4=%llu zero-size=%llu overshoot=%llu\n",
	        s_r24stream_start, s_r24stream_armed ? 1 : 0,
	        s_r24alloc_have_pre ? 1 : 0, s_r24alloc_have_post ? 1 : 0,
	        s_r24alloc_have_entry ? 1 : 0,
	        (unsigned long long)s_r24alloc_loops,
	        (unsigned long long)s_r24alloc_repeats,
	        (unsigned long long)s_r24alloc_zero_sizes,
	        (unsigned long long)s_r24alloc_overshoots);
	if (s_r24alloc_have_pre)
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] pre-A71E bpc=%08x d0(request)=%08x "
		        "a6=%08x a7=%08x driver-index=%08x driver-size-byte=%08x "
		        "block-size=%08x ddr=%08x ddr[10..1b]=%08x/%08x/%08x\n",
		        s_r24alloc_pre_bpc, s_r24alloc_pre_d0, s_r24alloc_pre_a6, s_r24alloc_pre_a7,
		        s_r24alloc_pre_driver_index, s_r24alloc_pre_driver_size,
		        s_r24alloc_pre_block_size, s_r24alloc_pre_ddr,
		        s_r24alloc_pre_ddr_words[0], s_r24alloc_pre_ddr_words[1],
		        s_r24alloc_pre_ddr_words[2]);
	if (s_r24alloc_have_post)
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] post-A71E bpc=%08x d0=%08x a0(result)=%08x a6=%08x a7=%08x\n",
		        s_r24alloc_post_bpc, s_r24alloc_post_d0, s_r24alloc_post_a0,
		        s_r24alloc_post_a6, s_r24alloc_post_a7);
	if (s_r24alloc_have_publish)
	{
		ns_r24alloc_print_regs("pre-A098(selector-9)", s_r24alloc_publish_bpc,
		                         s_r24alloc_publish_regs);
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] pre-A098 contract d0(selector)=%08x "
		        "a0(buffer)=%08x a1(length-value)=%08x\n",
		        s_r24alloc_publish_d0, s_r24alloc_publish_a0, s_r24alloc_publish_a1);
		ns_r24alloc_print_views("pre-A098 buffer", s_r24alloc_publish_views);
	}
	if (s_r24alloc_have_checksum) {
		ns_r24alloc_print_regs("post-checksum", s_r24alloc_checksum_bpc,
		                         s_r24alloc_checksum_regs);
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] post-checksum [a4+0x74](expected)=%08x\n",
		        s_r24alloc_checksum_expected);
		ns_r24alloc_print_views("post-checksum a0", s_r24alloc_checksum_a0_views);
	}
	if (s_r24alloc_have_read_pre)
		ns_r24alloc_print_read_pb("final-read pre-AAF1", s_r24alloc_read_pre);
	if (s_r24alloc_have_read_post)
		ns_r24alloc_print_read_pb("final-read post-AAF1", s_r24alloc_read_post);
	if (s_r24alloc_have_ddr_pre)
		ns_r24alloc_print_ddr_load("DDR-load pre r24=5019d5fc", s_r24alloc_ddr_pre);
	if (s_r24alloc_ddr_mid_hits) {
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] DDR-load mid r24=5019d5fe hits=%llu\n",
		        (unsigned long long)s_r24alloc_ddr_mid_hits);
		ns_r24alloc_print_ddr_load("DDR-load mid-first", s_r24alloc_ddr_first);
		ns_r24alloc_print_ddr_load("DDR-load mid-last", s_r24alloc_ddr_last);
	}
	if (s_r24alloc_have_ddr_after)
		ns_r24alloc_print_ddr_load("DDR-load after r24=5019d600", s_r24alloc_ddr_after);
	for (uint32_t i = 0; i < s_r24alloc_d3_event_count; i++) {
		const ns_r24_d3_event &e = s_r24alloc_d3_events[i];
		fprintf(stderr,
		        "[R24-ALLOC-SNAPSHOT] d3-change #%u bpc=%08x r24=%08x %08x->%08x\n",
		        i + 1, e.bpc, e.r24, e.before, e.after);
	}
	for (uint32_t i = 0; i < s_r24alloc_d3_timeline_count; i++) {
		const ns_r24_d3_timeline_sample &s = s_r24alloc_d3_timeline[i];
		fprintf(stderr,
		        "[R24-ALLOC-SNAPSHOT] d3-timeline #%u bpc=%08x r24=%08x "
		        "d0=%08x d3=%08x a0=%08x a7=%08x\n",
		        i + 1, s.bpc, s.r24, s.d0, s.d3, s.a0, s.a7);
	}
	if (s_r24alloc_have_driver_call)
		ns_r24alloc_print_views("driver-call buffer", s_r24alloc_call_views);
	if (s_r24alloc_have_driver_entry)
	{
		fprintf(stderr, "[R24-ALLOC-SNAPSHOT] driver-entry bpc=%08x r24=%08x\n",
		        s_r24alloc_entry_bpc, s_r24alloc_entry_r24);
		ns_r24alloc_print_views("driver-entry buffer", s_r24alloc_entry_views);
	}
	if (s_r24alloc_have_entry) ns_r24alloc_print_sample("entry", s_r24alloc_entry);
	uint64_t first_n = s_r24alloc_loops < 8 ? s_r24alloc_loops : 8;
	for (uint64_t i = 0; i < first_n; i++) ns_r24alloc_print_sample("first", s_r24alloc_first[i]);
	if (s_r24alloc_loops > 8) {
		uint64_t last_n = s_r24alloc_loops < 16 ? s_r24alloc_loops - 8 : 8;
		uint64_t begin = s_r24alloc_loops - last_n;
		for (uint64_t seq = begin; seq < s_r24alloc_loops; seq++)
			ns_r24alloc_print_sample("last", s_r24alloc_last[seq & 7]);
	}
}

void ns_dr_r24_alloc_snapshot(uint32_t r24, powerpc_registers *r,
		uint32_t bpc) {
	if (__builtin_expect(s_r24alloc_state < 0, false)) {
		const char *e = getenv("NS_DR_R24_ALLOC_SNAPSHOT");
		s_r24alloc_state = (e && *e && strcmp(e, "0")) ? 1 : 0;
		if (s_r24alloc_state) atexit(ns_r24alloc_dump);
	}
	if (!s_r24alloc_state || !s_r24stream_start || !s_r24stream_armed) return;
	if (!ns_dr_r24_live(bpc) && !ns_r24_plausible_68k(r24)) return;
	// The long load at 0x5019d5fa spans several PPC dispatcher blocks while
	// raw r24 remains 0x5019d5fe.  Preserve first+last mid-state plus the next
	// instruction so an intermediate micro-step cannot be mistaken for the
	// architecturally completed 68k result.
	if (r24 == 0x5019d5fcu && !s_r24alloc_have_ddr_pre) {
		s_r24alloc_have_ddr_pre = true;
		s_r24alloc_ddr_pre = ns_r24alloc_capture_ddr_load(bpc, r);
	} else if (r24 == 0x5019d5feu) {
		ns_r24_ddr_load_sample s = ns_r24alloc_capture_ddr_load(bpc, r);
		if (!s_r24alloc_ddr_mid_hits) s_r24alloc_ddr_first = s;
		s_r24alloc_ddr_last = s;
		s_r24alloc_ddr_mid_hits++;
	} else if (r24 == 0x5019d600u && !s_r24alloc_have_ddr_after) {
		s_r24alloc_have_ddr_after = true;
		s_r24alloc_ddr_after = ns_r24alloc_capture_ddr_load(bpc, r);
		s_r24alloc_d3_watch = true;
		s_r24alloc_d3_last = (uint32_t)r->gpr[11];
	}
	if (s_r24alloc_d3_watch) {
		uint32_t d3 = (uint32_t)r->gpr[11];
		if (d3 != s_r24alloc_d3_last && s_r24alloc_d3_event_count < 32) {
			ns_r24_d3_event &e = s_r24alloc_d3_events[s_r24alloc_d3_event_count++];
			e.bpc = bpc;
			e.r24 = r24;
			e.before = s_r24alloc_d3_last;
			e.after = d3;
		}
		s_r24alloc_d3_last = d3;
		if (r24 == 0x5019d6e4u) s_r24alloc_d3_watch = false;
	}
	static uint32_t prev_r24 = 0;
	if (r24 == prev_r24) return;
	prev_r24 = r24;
	if (r24 >= 0x5019d5feu && r24 <= 0x5019d6e4u &&
	    s_r24alloc_d3_timeline_count < 128) {
		ns_r24_d3_timeline_sample &s =
			s_r24alloc_d3_timeline[s_r24alloc_d3_timeline_count++];
		s.bpc = bpc;
		s.r24 = r24;
		s.d0 = (uint32_t)r->gpr[8];
		s.d3 = (uint32_t)r->gpr[11];
		s.a0 = (uint32_t)r->gpr[16];
		s.a7 = (uint32_t)r->gpr[1];
	}
	if (r24 == 0x5019d6bcu && !s_r24alloc_have_pre) {
		s_r24alloc_have_pre = true;
		s_r24alloc_pre_bpc = bpc;
		s_r24alloc_pre_d0 = (uint32_t)r->gpr[8];
		s_r24alloc_pre_a6 = (uint32_t)r->gpr[22];
		s_r24alloc_pre_a7 = (uint32_t)r->gpr[1];
		// ATADisk's frame holds the inputs to the immediately preceding MULU.L:
		// driver index @-1050, selected ddSize low byte @-1169, DDR block size
		// @-1190, and the DDR buffer pointer @-1036.  Record both the copied
		// scalar and its source bytes so a wrong disk value is distinguishable
		// from a DR arithmetic/decode error.
		uint32_t fp = s_r24alloc_pre_a6;
		s_r24alloc_pre_driver_index = ns_r24alloc_read_half(fp - 1050u);
		s_r24alloc_pre_driver_size = ns_r24alloc_read_byte(fp - 1169u);
		s_r24alloc_pre_block_size = ns_r24alloc_read_long(fp - 1190u);
		s_r24alloc_pre_ddr = ns_r24alloc_read_long(fp - 1036u);
		for (unsigned i = 0; i < 3; i++)
			s_r24alloc_pre_ddr_words[i] = ns_r24alloc_read(s_r24alloc_pre_ddr, 0x10u + i * 4u);
	} else if (r24 == 0x5019d6beu && !s_r24alloc_have_post) {
		s_r24alloc_have_post = true;
		s_r24alloc_post_bpc = bpc;
		s_r24alloc_post_d0 = (uint32_t)r->gpr[8];
		s_r24alloc_post_a0 = (uint32_t)r->gpr[16];
		s_r24alloc_post_a6 = (uint32_t)r->gpr[22];
		s_r24alloc_post_a7 = (uint32_t)r->gpr[1];
	} else if (r24 == 0x500365cau && !s_r24alloc_have_entry) {
		s_r24alloc_entry = ns_r24alloc_make_sample(0, bpc, r);
		s_r24alloc_have_entry = true;
	} else if (r24 == 0x500365d4u) {
		uint64_t seq = s_r24alloc_loops++;
		ns_r24_alloc_sample s = ns_r24alloc_make_sample(seq, bpc, r);
		if (seq < 8) s_r24alloc_first[seq] = s;
		s_r24alloc_last[seq & 7] = s;
		if (s.a4 == s_r24alloc_prev_a4) s_r24alloc_repeats++;
		if (s.block_size == 0) s_r24alloc_zero_sizes++;
		if (s.bklim != 0xffffffffu && s.a4 > s.bklim) s_r24alloc_overshoots++;
		s_r24alloc_prev_a4 = s.a4;
	}
	if (r24 == 0x5019d6fau && !s_r24alloc_have_publish) {
		s_r24alloc_have_publish = true;
		s_r24alloc_publish_bpc = bpc;
		s_r24alloc_publish_d0 = (uint32_t)r->gpr[8];
		s_r24alloc_publish_a0 = (uint32_t)r->gpr[16];
		s_r24alloc_publish_a1 = (uint32_t)r->gpr[17];
		ns_r24alloc_capture_regs(s_r24alloc_publish_regs, r);
		s_r24alloc_publish_views = ns_r24alloc_capture_views(s_r24alloc_publish_a0);
	}
	if (r24 == 0x5019d6e4u && !s_r24alloc_have_read_pre) {
		s_r24alloc_have_read_pre = true;
		s_r24alloc_read_pre = ns_r24alloc_capture_read_pb(bpc, r);
	}
	if (r24 == 0x5019d6e8u && !s_r24alloc_have_read_post) {
		s_r24alloc_have_read_post = true;
		s_r24alloc_read_post = ns_r24alloc_capture_read_pb(bpc, r);
	}
	if (r24 == 0x5019d706u && !s_r24alloc_have_checksum) {
		s_r24alloc_have_checksum = true;
		s_r24alloc_checksum_bpc = bpc;
		ns_r24alloc_capture_regs(s_r24alloc_checksum_regs, r);
		s_r24alloc_checksum_expected = ns_r24alloc_read((uint32_t)r->gpr[20], 0x74u);
		s_r24alloc_checksum_a0_views = ns_r24alloc_capture_views((uint32_t)r->gpr[16]);
	}
	if (r24 == 0x5019d34eu && !s_r24alloc_have_driver_call) {
		s_r24alloc_have_driver_call = true;
		s_r24alloc_call_bpc = bpc;
		s_r24alloc_call_a0 = (uint32_t)r->gpr[16];
		s_r24alloc_call_views = ns_r24alloc_capture_views(s_r24alloc_call_a0);
	}
	if (s_r24alloc_have_driver_call && !s_r24alloc_have_driver_entry &&
	    r24 == s_r24alloc_call_a0 + 0x0au) {
		s_r24alloc_have_driver_entry = true;
		s_r24alloc_entry_bpc = bpc;
		s_r24alloc_entry_r24 = r24;
		s_r24alloc_entry_views = ns_r24alloc_capture_views(s_r24alloc_call_a0);
	}
}


// NS_M18_SNAP68K=0xPC[:0xLEN] (TEMPORARY gated recon, default-OFF): when the DR's
// 68k PC (r24) first transitions to PC, dump LEN bytes (default 0x40) of guest RAM
// starting at PC, as big-endian 16-bit words (m68k word order). The point: the RAM
// CFM handler at 0x10026700 is transient System-heap scratch — atexit/lldb read
// garbage; this reads it AT EXECUTION TIME. Reads via vm_read_memory_4 (the same
// path the probe/ring use); for EAs < 0x3000 it would honor the EMU low-mem page,
// but 0x1002xxxx is normal RAM so a plain read is correct. One-shot, self-disarms.
static int s_snap68k_state = -1;   // -1 unparsed, 0 off, 1 armed, 2 done
static uint32_t s_snap68k_pc = 0;
static uint32_t s_snap68k_len = 0x40;
static uint32_t s_snap68k_prev = 0;
static uint32_t s_snap68k_hits = 0;
static int s_snap68k_allbands = 0;   // NS_PROBE_68K_ALLBANDS: 0 arena-only, 1 widened (iRAM)
void snap68k_check(uint32_t r24, uint32_t bpc) {
	if (__builtin_expect(s_snap68k_state < 0, false)) {
		const char *e = getenv("NS_M18_SNAP68K");
		s_snap68k_state = 0;
		if (e && *e) {
			s_snap68k_pc = (uint32_t)strtoul(e, NULL, 16);
			const char *colon = strchr(e, ':');
			if (colon) {
				unsigned long l = strtoul(colon + 1, NULL, 0);
				if (l) s_snap68k_len = (uint32_t)(l > 0x400 ? 0x400 : l);
			}
			// NS_PROBE_68K_ALLBANDS=1 also widens SNAP68K from arena-only to any
			// PLAUSIBLE 68k PC band — needed to read the TRANSIENT loaded-System
			// (iRAM) instruction stream at milestone-5, where the DR emulates 68k
			// as out-of-arena PPC so ns_dr_r24_live(bpc) is false (#311). Shares the
			// probe's env var: one switch = "follow out-of-arena 68k". The reads
			// below stay bounded (vm_read_memory_4 over the fixed LEN window), and
			// the r24-plausibility gate keeps a stale NK-resume r24 from driving the
			// dump off garbage — same safety envelope as NS_PROBE_68K_ALLBANDS.
			{ const char *ab = getenv("NS_PROBE_68K_ALLBANDS");
			  s_snap68k_allbands = (ab && *ab && *ab != '0') ? 1 : 0; }
			if (s_snap68k_pc) {
				s_snap68k_state = 1;
				fprintf(stderr, "[SNAP68K] armed: r24=0x%08x len=0x%x%s\n",
				        s_snap68k_pc, s_snap68k_len,
				        s_snap68k_allbands ? " [ALLBANDS: out-of-arena iRAM, r24-plausibility gated]" : "");
			}
		}
	}
	if (s_snap68k_state != 1) return;
	// Fail-safe: only deref the instruction stream when r24 is a LIVE 68k PC
	// (running PPC block in the DR arena). On an NK-resume/native excursion r24 is
	// stale garbage and the unbounded deref below would SIGSEGV. With ALLBANDS,
	// follow out-of-arena 68k (iRAM) but only when r24 is a plausible 68k PC.
	if (!ns_dr_r24_live(bpc)) {
		if (!s_snap68k_allbands || !ns_r24_plausible_68k(r24)) return;
	}
	uint32_t prev = s_snap68k_prev;
	s_snap68k_prev = r24;
	if (r24 != s_snap68k_pc || prev == s_snap68k_pc) return;
	// Log-sample edge-transitions (1,2,4,8,...) and DO NOT disarm — so the LAST
	// dump before exit reflects the steady-state spin, not an early transient.
	s_snap68k_hits++;
	if (s_snap68k_hits & (s_snap68k_hits - 1)) return;   // only powers of two
	// r24 = realPC+2 (the DR lhau prefetch convention); start a touch before realPC.
	uint32_t base = (s_snap68k_pc - 2 - 8) & ~1u;
	fprintf(stderr, "[SNAP68K hit=%u] r24 hit 0x%08x — dumping 0x%x bytes from 0x%08x (BE16 m68k words):\n",
	        s_snap68k_hits, s_snap68k_pc, s_snap68k_len, base);
	for (uint32_t off = 0; off < s_snap68k_len; off += 16) {
		fprintf(stderr, "  %08x:", base + off);
		for (uint32_t w = 0; w < 16 && off + w < s_snap68k_len; w += 2) {
			uint32_t a = base + off + w;
			uint32_t v = vm_read_memory_4(a & ~3u);
			uint16_t hw = (a & 2) ? (uint16_t)(v & 0xffff) : (uint16_t)(v >> 16);
			fprintf(stderr, " %04x", hw);
		}
		fprintf(stderr, "\n");
	}
	fflush(stderr);
}

/* ---------------------------------------------------------------------------
 * #1300 -- NS_VM_SELECTOR_CENSUS: per-selector call counts at the arena `$FE06`
 * VMDispatch bridge.  Default-OFF, read-only, byte-identical when unset.
 *
 * WHY: PR #1330 VERIFIED that the `$FE06` path does real work at scale (31,747
 * FlatPageList rows lose M68pdResident and 31,747 PTEs are created+deleted on
 * the VM-on arm, against 0/0/0 on a matched VM-off control), but its
 * attribution to selector 8 (`VMMarkBacking`) is MECHANISTIC and therefore
 * SUSPECTED: no per-selector call count had ever been taken on our arm.  This
 * is that count.  See vm_selector_census.h for the bridge disassembly, the
 * r8-not-r3 argument, and the FE06/FE0A split.
 *
 * GRANULARITY, and the one thing that makes it a count: the observer sits in
 * the legacy-JIT block-entry bank, so it sees DISPATCHED BLOCK ENTRIES.  The
 * bridge PC is normally chained into, which is why a bare block-entry count
 * there reads `visits=1` (docs/FALSIFICATION-LEDGER.md).  The gate therefore
 * also arms NS_JIT_CHAIN_BREAK_PC at 0x6806da44 (see jit_chain_break_init),
 * returning every edge to the C dispatcher.  The receipt READS THAT STATE BACK
 * rather than restating the request, and the summary refuses to present its
 * numbers as counts when the break is pointed elsewhere.
 * ------------------------------------------------------------------------- */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" int ppc_jit_aarch64_chain_break_probe(uint32_t pc, uint32_t *armed_pc,
	uint64_t *epilogues, uint64_t *insertions, uint64_t *single_blocks);
#endif

static int s_vm_sel_census_state = -1;   /* -1 unresolved, 0 not requested, 1 armed */
/* #2235: the DR-arena hook (ns_vm_selector_census_observe) runs at EVERY block entry,
 * ~1e9 times a boot, so its not-armed exit must stay ONE load and compare.  This flag
 * is "anything wants the hook": the census, or UI-AUTH on its own.  Set once, when
 * ns_vm_selector_census_arm() has resolved both. */
int s_dr_arena_hook_armed = 0;
static int s_vm_sel_census_break = -1;   /* chain-break probe result at the bridge PC */
static uint32_t s_vm_sel_census_break_pc = 0;
/* TWO tables, split at [NW-VM-SHADOW] INSTALLED.  This is not a nicety: the
 * legacy-JIT lane that hosts this observer STOPS COMPILING once the VM shadow
 * publishes (see SheepShaver/tools/lane-visibility.json "_lanes"), and the VM
 * selectors #1330 cares about are called on BOTH sides of that boundary.  A
 * single whole-run witness is non-zero from the pre-publish traffic alone, so
 * it would certify a post-publish zero that the instrument never had the chance
 * to see -- the "witness alive in the wrong window" failure.  Each window
 * therefore carries its OWN witness and its own VOID verdict. */
static NsVmSelectorCensus s_vm_sel_census;       /* before the shadow publishes */
static NsVmSelectorCensus s_vm_sel_census_post;  /* after it publishes          */
/* AMBIGUOUS upper-bound control: block entries at the bridge's documented
 * return point 0x6806da60.  It is reached by an indirect `blr` (never chained
 * into), so every completed bridge call passes through it -- but it also takes
 * ambient traffic, so it bounds the call count from ABOVE and never confirms
 * it.  Its job is narrow and stated: if bridge executions are far below this,
 * the count is under-reading and the summary says DEGRADED instead of
 * publishing a number. */
static uint64_t s_vm_sel_census_return_hits = 0;
/* IN-BAND positive control / liveness witness.  Registered at the SAME call
 * site, in the SAME lane, over the SAME address space as the thing counted:
 * arena block entries observed here.  A control outside the lane reports
 * success by being absent, which is the exact failure it exists to catch. */
static ns_instrument::Measure s_vm_sel_census_measure(
	"NS_VM_SELECTOR_CENSUS", "executions of the arena $FE06 bridge PRE-publish "
	"(TRUE COUNTS, not samples)",
	"arena block entries observed by this same call site BEFORE [NW-VM-SHADOW]");
static ns_instrument::Measure s_vm_sel_census_measure_post(
	"NS_VM_SELECTOR_CENSUS", "executions of the arena $FE06 bridge POST-publish "
	"(TRUE COUNTS, not samples)",
	"arena block entries observed by this same call site AFTER [NW-VM-SHADOW]");
static uint64_t s_vm_sel_census_return_hits_post = 0;

/* ---- the CLOCK (#1300, after PR #1346) ---------------------------------
 * #1346 could say our arm's selector totals are bit-identical at a 150 s and a
 * 300 s timeout while the in-band witness 2.3x'd, and read that as "the $FE06
 * traffic is terminal, not truncated".  It also stated the gap: no first/last
 * call clock, so WHEN the stream stops was SUSPECTED.  Equal totals over two
 * windows is ALSO what a FROZEN OBSERVER prints, so the inference needed a
 * direct measurement -- a timestamp on the stream AND a liveness witness for
 * the window after the last call.  Both are below. */
static uint64_t s_vm_sel_census_t0_ns = 0;

/* Census clock: monotonic ms since arm.  Called ONLY on bridge arrivals
 * (~1.3e5/boot) and on a masked sample of the witness path -- never per arena
 * block entry, which runs ~1e9 times a boot and would make the instrument the
 * dominant cost of the thing it measures. */
static uint64_t ns_vm_sel_census_now_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
	const uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
	if (!s_vm_sel_census_t0_ns || now <= s_vm_sel_census_t0_ns) return 0;
	return (now - s_vm_sel_census_t0_ns) / 1000000ull;
}

/* Witness value at the last $FE06 arrival in each window.  The difference
 * against the witness at summary is THE fact that turns "the last call I saw"
 * into "the stream stopped": arena block entries this same observer, in this
 * same lane, demonstrably processed AFTER that call. */
static uint64_t s_vm_sel_witness_at_last = 0;
static uint64_t s_vm_sel_witness_at_last_post = 0;
/* #1608: arena block entries at the publish landmark, so a POST phase row can be
 * read as a delta from the window's own origin instead of from census arm. */
static uint64_t s_vm_sel_publish_work = 0;
/* The silence window is rendered through Measure precisely so it CANNOT print a
 * duration without that witness: a zero witness means the observer stopped
 * looking, which is not a measurement that the guest stopped calling. */
static ns_instrument::Measure s_vm_sel_silence(
	"NS_VM_SELECTOR_CENSUS", "ms of $FE06 silence PRE-publish before the window ended",
	"arena block entries observed by this same call site AFTER the last PRE-publish call");
static ns_instrument::Measure s_vm_sel_silence_post(
	"NS_VM_SELECTOR_CENSUS", "ms of $FE06 silence POST-publish before the window ended",
	"arena block entries observed by this same call site AFTER the last POST-publish call");

/* [NW-VM-SHADOW] publish, timestamped on THIS clock, as observed at this call
 * site: the first arena block entry seen with the flag already set.  It is the
 * one landmark our arm produces that the stop must be placed against; a landmark
 * read from another log with another clock could not be. */
static uint64_t s_vm_sel_publish_ms = 0;
static uint8_t  s_vm_sel_publish_seen = 0;

/* Escalating in-band silence report.  Two reasons it is emitted live and not
 * only at atexit: the boot is ended by SIGTERM from the slot wrapper, so a run
 * that never reaches the summary must still carry the answer; and a line in the
 * boot log stream places the stop against everything else the boot prints,
 * which is the second half of the question ("what else is happening"). */
static const uint32_t k_vm_sel_silence_ms[] = { 5000u, 10000u, 20000u, 40000u,
                                                80000u, 160000u };
static unsigned s_vm_sel_silence_idx = 0;
static uint64_t s_vm_sel_census_ticks = 0;
enum { NS_VM_SEL_SILENCE_TICK_MASK = 0xFFFFFu };  /* ~every 1.05e6 block entries */

/* ---- NS_VM_WALK_TRACE (#1300): the SHAPE of the a0 stream ---------------
 * #1352 measured that our last $FE06 activity is a monotone page-by-page
 * `VMIsResident` walk that ceases after `a0 = 0x0000fffc` -- through a 16-entry
 * ring over 99,734 calls, so it could see the walk's END and nothing else, and
 * it said so: "whether 0xfffc is a boundary the ROM chose, or where that walk
 * began, is UNMEASURED".  This is that measurement, as run-length encoding
 * (vm_walk_segments.h) rather than a bigger ring: a monotone walk of N calls is
 * one row, so the whole boot fits in a few kilobytes and the observe path grows
 * by a handful of compares per arrival on an arm whose selector totals are
 * already known to be run-level BIMODAL (#1351/#1359).
 *
 * It is a SECOND gate on top of the census rather than part of it, for the same
 * reason NS_IJIT_FAULT_CLOCK is (#1358): the census's published totals are the
 * comparison baseline for four earlier PRs, and a run that changes them changes
 * what those PRs mean.  With this OFF the census is byte-identical to #1352's.
 *
 * The trackers are per WINDOW (PRE/POST of [NW-VM-SHADOW]) because the windows
 * have different witnesses and a POST-window shape must never be read behind a
 * PRE-window liveness fact. */
enum { NS_VM_WALK_TRACKERS = 4 };
static int s_vm_walk_state = -1;      /* -1 unresolved, 0 off, 1 armed          */
static unsigned s_vm_walk_n = 0;      /* tracked selectors actually configured  */
static struct NsVmWalkTrace s_vm_walk_pre[NS_VM_WALK_TRACKERS];
static struct NsVmWalkTrace s_vm_walk_post[NS_VM_WALK_TRACKERS];

/* Default set: 3 `VMIsResident` (the walk #1352 ended on), 8 `VMMarkBacking`
 * (the page-moving selector whose 31,754 calls reconcile with the PTE work),
 * 10 `VMGetPhysicalPage` (whose pre-publish sweep covers pages 0..0xfbff, the
 * range the walk runs past) and 19 `VMGetPTEntryGivenPage`.  Chosen because
 * those four carry >99.9% of our arm's $FE06 traffic; an explicit comma list
 * overrides, so a later question does not need a code change. */
static const uint32_t k_vm_walk_default[NS_VM_WALK_TRACKERS] = { 3u, 8u, 10u, 19u };

static void ns_vm_walk_arm(void)
{
	if (s_vm_walk_state >= 0) return;
	const char *e = getenv("NS_VM_WALK_TRACE");
	if (!e || !*e || *e == '0') { s_vm_walk_state = 0; return; }
	/* UNARMABLE, not silently off: without the census this observer has no
	 * arrivals to segment and no clock, and an unarmed helper would render
	 * plausible-looking zeros.  Refusing loudly is the #1358 contract. */
	if (s_vm_sel_census_state != 1) {
		s_vm_walk_state = 0;
		fprintf(stderr,
		        "[VM-WALK] UNARMABLE: NS_VM_WALK_TRACE needs NS_VM_SELECTOR_CENSUS=1 "
		        "(it segments THAT observer's arrivals and shares its clock). "
		        "Nothing was measured; this is not a walk of zero runs.\n");
		return;
	}
	uint32_t sels[NS_VM_WALK_TRACKERS];
	unsigned n = 0;
	if (e[0] == '1' && e[1] == '\0') {
		for (n = 0; n < (unsigned)NS_VM_WALK_TRACKERS; ++n) sels[n] = k_vm_walk_default[n];
	} else {
		const char *p = e;
		while (*p && n < (unsigned)NS_VM_WALK_TRACKERS) {
			char *end = NULL;
			const unsigned long v = strtoul(p, &end, 0);
			if (end == p) break;
			if (v < (unsigned long)NS_VM_SELECTOR_SLOTS) sels[n++] = (uint32_t)v;
			p = (*end == ',' || *end == ' ') ? end + 1 : end;
		}
		if (!n) { for (n = 0; n < (unsigned)NS_VM_WALK_TRACKERS; ++n) sels[n] = k_vm_walk_default[n]; }
	}
	for (unsigned i = 0; i < n; ++i) {
		ns_vm_walk_init(&s_vm_walk_pre[i], sels[i]);
		ns_vm_walk_init(&s_vm_walk_post[i], sels[i]);
	}
	s_vm_walk_n = n;
	s_vm_walk_state = 1;
	fprintf(stderr,
	        "[VM-WALK] ARMED selectors=%u/%u [", n, (unsigned)NS_VM_WALK_TRACKERS);
	for (unsigned i = 0; i < n; ++i)
		fprintf(stderr, "%s%u %s", i ? ", " : "", sels[i],
		        NsVmSelectorCensus::name(sels[i]));
	fprintf(stderr,
	        "] unit=one RUN of $FE06 calls whose a0 advances by EXACTLY +1 "
	        "(a gap, a repeat or a backstep BREAKS the run and is counted as such; "
	        "other selectors are counted INSIDE a run as `foreign` and never break "
	        "it) retained=first %u runs + last %u runs + %u distinct start/end "
	        "values with counts, per census window; no clock read and no output on "
	        "the arrival path\n",
	        (unsigned)NS_VM_WALK_HEAD, (unsigned)NS_VM_WALK_TAIL,
	        (unsigned)NS_VM_WALK_VALUES);
}

/* One window's walk tables.  `measured` is the CENSUS window's own witness
 * verdict: with no witness in this window there were no observed arrivals to
 * segment, and a table of zero runs would read as "the guest walked nothing". */
static void ns_vm_walk_report(const char *window, struct NsVmWalkTrace *traces,
                              bool measured)
{
	if (s_vm_walk_state != 1) return;
	if (!measured) {
		fprintf(stderr,
		        "[VM-WALK] %s VOID: the census window carries no liveness witness, so "
		        "the run tables are UNMEASURED, not empty.\n", window);
		return;
	}
	for (unsigned i = 0; i < s_vm_walk_n; ++i) {
		struct NsVmWalkTrace *w = &traces[i];
		ns_vm_walk_close(w);   /* file the still-open final run */
		fprintf(stderr,
		        "[VM-WALK] %s sel=%2u %-24s calls=%llu runs=%llu longest_run="
		        "%llu[%08x..%08x] a0_range=[%08x..%08x] breaks{jump=%llu repeat=%llu "
		        "backstep=%llu}\n",
		        window, w->sel, NsVmSelectorCensus::name(w->sel),
		        (unsigned long long)w->calls, (unsigned long long)w->runs,
		        (unsigned long long)w->longest.calls, w->longest.start_a0,
		        w->longest.end_a0, w->a0_min, w->a0_max,
		        (unsigned long long)w->jumps, (unsigned long long)w->repeats,
		        (unsigned long long)w->backsteps);
		if (!w->calls) continue;
		/* The terminus question in one line: how many runs ended where. */
		fprintf(stderr, "[VM-WALK] %s sel=%2u ENDS n=%u overflow=%llu", window,
		        w->sel, w->ends.n, (unsigned long long)w->ends.overflow);
		for (unsigned k = 0; k < w->ends.n; ++k)
			fprintf(stderr, " %08x:%llu", w->ends.value[k],
			        (unsigned long long)w->ends.count[k]);
		fprintf(stderr, "\n");
		fprintf(stderr, "[VM-WALK] %s sel=%2u STARTS n=%u overflow=%llu", window,
		        w->sel, w->starts.n, (unsigned long long)w->starts.overflow);
		for (unsigned k = 0; k < w->starts.n; ++k)
			fprintf(stderr, " %08x:%llu", w->starts.value[k],
			        (unsigned long long)w->starts.count[k]);
		fprintf(stderr, "\n");
		for (unsigned k = 0; k < w->head_n; ++k) {
			const struct NsVmWalkSegment *g = &w->head[k];
			fprintf(stderr,
			        "[VM-WALK] %s sel=%2u HEAD[%2u] run=%llu a0=%08x..%08x calls=%llu "
			        "ms=%llu..%llu d1=%08x..%08x foreign=%llu r24=%08x\n",
			        window, w->sel, k, (unsigned long long)g->seq, g->start_a0,
			        g->end_a0, (unsigned long long)g->calls,
			        (unsigned long long)g->first_ms, (unsigned long long)g->last_ms,
			        g->first_d1, g->last_d1, (unsigned long long)g->foreign, g->r24);
		}
		for (unsigned k = 0; k < ns_vm_walk_tail_count(w); ++k) {
			const struct NsVmWalkSegment *g = ns_vm_walk_tail_at(w, k);
			fprintf(stderr,
			        "[VM-WALK] %s sel=%2u TAIL[%2u] run=%llu a0=%08x..%08x calls=%llu "
			        "ms=%llu..%llu d1=%08x..%08x foreign=%llu r24=%08x\n",
			        window, w->sel, k, (unsigned long long)g->seq, g->start_a0,
			        g->end_a0, (unsigned long long)g->calls,
			        (unsigned long long)g->first_ms, (unsigned long long)g->last_ms,
			        g->first_d1, g->last_d1, (unsigned long long)g->foreign, g->r24);
		}
	}
}

/* ---- NS_VM_RET_TRACE (#1300): what the bridge ANSWERS ---------------------
 * CLAIM-REF: 1300-WALK-FINISHES-WHERE-THE-ORACLE-TURNS-AROUND status=PARTLY_WITHDRAWN
 * CLAIM-REF: 1300-ISRESIDENT-ANSWERS-NOT-RESIDENT status=PARTLY_WITHDRAWN
 * Every instrument in this campaign records the bridge's ARGUMENTS.  #1368
 * closed the argument question -- our `VMIsResident` traffic is four monotone
 * runs over one range, the last a clean re-survey -- and named this gap in its
 * own §8:
 *
 * (⛔ #1368's further claim that the oracle turns around "on the last call of
 * its own second survey, distance 0" is WITHDRAWN as of 2026-09-13; the
 * `a0`-only walk encoder records no caller and merged two different callers.
 * See vm_return_values.h and I1300-QEMU-POSTRET-TRAIL.md.  Nothing about this
 * instrument's own measurements changes.)
 * "This instrument records call arguments,
 * never results.  It cannot see what `VMIsResident` returned on either engine."
 *
 * WHERE THE ANSWER IS.  The arena bridge is (VERIFIED by disassembly, #1151
 * Spike 21, `docs/newworld-boot/addresses.tsv` row `[0x6806da44,0x6806da84]`,
 * and re-checked IN BAND by ns_vm_ret_decode_bridge() below):
 *
 *     6806da44  lwz   r6,0x968(r31)   <-- census observes here (args: r8/r9/r16/r17)
 *     6806da48  mr    r3,r8           <-- r3 BECOMES the selector
 *     ...
 *     6806da5c  blrl                  <-- into the NanoKernel call
 *     6806da60  cmpwi r3,-1           <-- RETURN POINT; r3 IS the answer here
 *     6806da64  mr    r8,r3           <-- 68k D0 receives it one instruction later
 *
 * So the answer register is r3 AT 0x6806da60, read BEFORE that block executes.
 * The mirror-image trap is real and has already cost this campaign one wrong
 * table: #1340's brief said the SELECTOR was in r3 when it was in r8, because
 * `mr r3,r8` sits one instruction AFTER the observed PC.  Here the direction is
 * reversed -- r3 is right at THIS PC and wrong four instructions earlier -- so
 * the decode receipt asserts both words rather than trusting either brief.
 *
 * WHY A PAIRING AND NOT A SECOND COUNTER.  An answer is only content when it is
 * attached to the call that asked, and the bridge is shared by every selector.
 * The arrival opens a pair (selector + a0), the return closes it (value).  All
 * three failure modes are counted, never smoothed -- see vm_return_values.h.
 * The pairing is not assumed sound: #1352/#1368 measured 262,221 arrivals
 * against 262,222 entries at the return point in the same window, which is what
 * makes a 1:1 pairing plausible, and `nested`/`orphan` say whether it held.
 *
 * A THIRD GATE, on top of the census and independent of the walk trace, for the
 * reason #1358 and #1368 both gave: the census's published totals are the
 * comparison baseline of five earlier PRs, and with this OFF they are unchanged.
 */
static int s_vm_ret_state = -1;       /* -1 unresolved, 0 off, 1 armed          */
static struct NsVmRetCensus s_vm_ret_pre, s_vm_ret_post;
/* Same default set as the walk trace, so an answer table and a run table cover
 * the same selectors and can be read side by side. */
static const uint32_t k_vm_ret_default[NS_VM_RET_TRACKERS] = { 3u, 8u, 10u, 19u };

/* One-shot in-band decode of the bridge tail.  A brief is not evidence; this
 * reads the four words the attribution rests on out of the running arena and
 * prints them, so a reader of the log can check the register claim without
 * trusting this file.  `verified` gates nothing -- a failed decode must not
 * silently discard a boot -- but it is printed on every answer table so a
 * SUSPECTED reading can never be quoted as a VERIFIED one. */
static int s_vm_ret_decoded = 0;      /* 0 not yet, 1 verified, -1 mismatch     */
static uint32_t s_vm_ret_words[4];    /* da44, da48, da60, da64 as read         */

static void ns_vm_ret_decode_bridge(void)
{
	if (s_vm_ret_decoded) return;
	const uint32_t pcs[4] = { 0x6806da44u, 0x6806da48u, 0x6806da60u, 0x6806da64u };
	for (unsigned i = 0; i < 4; ++i)
		s_vm_ret_words[i] = (uint32_t)vm_read_memory_4(pcs[i]);
	/* `mr r3,r8` == `or r3,r8,r8` == 0x7D034378; `cmpwi r3,-1` == 0x2C03FFFF;
	 * `mr r8,r3` == `or r8,r3,r3` == 0x7C681B78 -- all decoded with capstone
	 * (CS_ARCH_PPC, CS_MODE_BIG_ENDIAN), not hand-assembled, because a wrong
	 * constant here would print MISMATCH on a correct bridge and discredit a
	 * sound measurement.  The first word (`lwz r6,0x968(r31)` == 0x80DF0968) is
	 * printed but not asserted: the census already stands or falls on it, and it
	 * is not the word this observer's attribution rests on. */
	const int ok = (s_vm_ret_words[1] == 0x7D034378u) &&
	               (s_vm_ret_words[2] == 0x2C03FFFFu) &&
	               (s_vm_ret_words[3] == 0x7C681B78u);
	s_vm_ret_decoded = ok ? 1 : -1;
	fprintf(stderr,
	        "[VM-RET] DECODE %s 6806da44=%08x 6806da48=%08x 6806da60=%08x "
	        "6806da64=%08x  expect da48=7d034378(mr r3,r8) da60=2c03ffff(cmpwi "
	        "r3,-1) da64=7c681b78(mr r8,r3) -- da60 is the return point and r3 "
	        "there is the ANSWER (68k D0 takes it at da64). %s\n",
	        ok ? "VERIFIED" : "MISMATCH", s_vm_ret_words[0], s_vm_ret_words[1],
	        s_vm_ret_words[2], s_vm_ret_words[3],
	        ok ? "The register attribution below is structurally checked."
	           : "The register attribution below is UNCHECKED: read every answer "
	             "table in this run as SUSPECTED.");
}

static void ns_vm_ret_arm(void)
{
	if (s_vm_ret_state >= 0) return;
	const char *e = getenv("NS_VM_RET_TRACE");
	if (!e || !*e || *e == '0') { s_vm_ret_state = 0; return; }
	/* UNARMABLE, not silently off (the #1358 contract): without the census this
	 * observer sees no arrivals, so it could pair nothing and would print a
	 * plausible table of zero answers -- which reads as "the bridge answered
	 * nothing", the opposite of "nothing was measured". */
	if (s_vm_sel_census_state != 1) {
		s_vm_ret_state = 0;
		fprintf(stderr,
		        "[VM-RET] UNARMABLE: NS_VM_RET_TRACE needs NS_VM_SELECTOR_CENSUS=1 "
		        "(it pairs THAT observer's arrivals with the bridge return and shares "
		        "its clock). Nothing was measured; this is not a table of zero "
		        "answers.\n");
		return;
	}
	uint32_t sels[NS_VM_RET_TRACKERS];
	unsigned n = 0;
	if (e[0] == '1' && e[1] == '\0') {
		for (n = 0; n < (unsigned)NS_VM_RET_TRACKERS; ++n) sels[n] = k_vm_ret_default[n];
	} else {
		const char *p = e;
		while (*p && n < (unsigned)NS_VM_RET_TRACKERS) {
			char *end = NULL;
			const unsigned long v = strtoul(p, &end, 0);
			if (end == p) break;
			if (v < (unsigned long)NS_VM_RET_SLOTS) sels[n++] = (uint32_t)v;
			p = (*end == ',' || *end == ' ') ? end + 1 : end;
		}
		if (!n) { for (n = 0; n < (unsigned)NS_VM_RET_TRACKERS; ++n) sels[n] = k_vm_ret_default[n]; }
	}
	ns_vm_ret_init(&s_vm_ret_pre, sels, n);
	ns_vm_ret_init(&s_vm_ret_post, sels, n);
	s_vm_ret_state = 1;
	fprintf(stderr, "[VM-RET] ARMED answer_reg=r3 at return_pc=%08x (read BEFORE "
	        "`cmpwi r3,-1`; `mr r8,r3` at %08x hands it to 68k D0 -- the selector "
	        "is r8 at the ARRIVAL pc %08x and r3 is NOT the selector there) "
	        "segmented_selectors=%u [", (unsigned)NS_VM_SELECTOR_RETURN_PC,
	        (unsigned)(NS_VM_SELECTOR_RETURN_PC + 4u),
	        (unsigned)NS_VM_SELECTOR_BRIDGE_PC, n);
	for (unsigned i = 0; i < n; ++i)
		fprintf(stderr, "%s%u %s", i ? ", " : "", sels[i],
		        NsVmSelectorCensus::name(sels[i]));
	fprintf(stderr, "] unit=one PAIRED call (arrival opens, return closes); a "
	        "histogram of at most %u distinct answers per selector for ALL %u "
	        "slots, plus answer SEGMENTS (maximal runs of consecutive equal "
	        "answers, first %u + last %u retained) for the segmented selectors; "
	        "no clock read and no output on either path\n",
	        (unsigned)NS_VM_RET_VALUES, (unsigned)NS_VM_RET_SLOTS,
	        (unsigned)NS_VM_RET_HEAD, (unsigned)NS_VM_RET_TAIL);
}

/* One window's answer tables.  `measured` is the CENSUS window's own witness
 * verdict, for the same reason the walk report takes it: with no witness there
 * were no observed arrivals to pair, and a table of zero answers would read as
 * "the bridge answered nothing". */
static void ns_vm_ret_report(const char *window, struct NsVmRetCensus *c,
                             bool measured, uint64_t window_fe06_calls)
{
	if (s_vm_ret_state != 1) return;
	if (!measured) {
		fprintf(stderr,
		        "[VM-RET] %s VOID: the census window carries no liveness witness, so "
		        "the answer tables are UNMEASURED, not empty.\n", window);
		return;
	}
	ns_vm_ret_finish(c);
	/* Pairing health FIRST and unconditionally.  Every number after this line is
	 * only a distribution to the extent this line says it is one. */
	const uint64_t unpaired = c->arrivals > c->paired ? c->arrivals - c->paired : 0u;
	fprintf(stderr,
	        "[VM-RET] %s PAIRING arrivals=%llu paired=%llu unpaired=%llu nested=%llu "
	        "orphan_returns=%llu abandoned=%llu out_of_range=%llu census_fe06_calls=%llu "
	        "decode=%s -- a selector row is a DISTRIBUTION only where paired ~= its "
	        "call count; where it is far below, it is a SAMPLE and nothing about "
	        "the unsampled calls follows from it\n",
	        window, (unsigned long long)c->arrivals, (unsigned long long)c->paired,
	        (unsigned long long)unpaired, (unsigned long long)c->nested,
	        (unsigned long long)c->orphan, (unsigned long long)c->abandoned,
	        (unsigned long long)c->out_of_range,
	        (unsigned long long)window_fe06_calls,
	        s_vm_ret_decoded == 1 ? "VERIFIED" :
	        (s_vm_ret_decoded == -1 ? "MISMATCH(SUSPECTED)" : "NEVER-RUN(no arrival)"));
	if (c->nested)
		fprintf(stderr,
		        "[VM-RET] %s WARNING nested=%llu: the bridge re-entered, so an answer "
		        "may be filed against the wrong call. Every attribution in this "
		        "window is SUSPECTED.\n", window, (unsigned long long)c->nested);
	for (unsigned i = 0; i < (unsigned)NS_VM_RET_SLOTS; ++i) {
		const struct NsVmRetHist *h = &c->rows[i];
		if (!h->seen) continue;   /* selectors never paired say nothing here */
		fprintf(stderr,
		        "[VM-RET] %s sel=%2u %-24s paired=%llu distinct=%u overflow=%llu "
		        "range=[%08x..%08x] first{ans=%08x a0=%08x} last{ans=%08x a0=%08x}",
		        window, i, NsVmSelectorCensus::name(i),
		        (unsigned long long)h->paired, h->n, (unsigned long long)h->overflow,
		        h->min, h->max, h->first, h->first_a0, h->last, h->last_a0);
		for (unsigned k = 0; k < h->n; ++k)
			fprintf(stderr, " %08x:%llu", h->value[k],
			        (unsigned long long)h->count[k]);
		fprintf(stderr, "\n");
	}
	for (unsigned i = 0; i < c->trace_n; ++i) {
		const struct NsVmRetTrace *t = &c->traces[i];
		fprintf(stderr,
		        "[VM-RET] %s sel=%2u %-24s answers=%llu segments=%llu longest="
		        "%llu[ans=%08x a0=%08x..%08x]\n",
		        window, t->sel, NsVmSelectorCensus::name(t->sel),
		        (unsigned long long)t->answers, (unsigned long long)t->segments,
		        (unsigned long long)t->longest.calls, t->longest.value,
		        t->longest.first_a0, t->longest.last_a0);
		if (!t->answers) continue;
		for (unsigned k = 0; k < t->head_n; ++k) {
			const struct NsVmRetSegment *g = &t->head[k];
			fprintf(stderr,
			        "[VM-RET] %s sel=%2u SEG-HEAD[%2u] seq=%llu ans=%08x a0=%08x..%08x "
			        "calls=%llu ms=%llu..%llu\n",
			        window, t->sel, k, (unsigned long long)g->seq, g->value,
			        g->first_a0, g->last_a0, (unsigned long long)g->calls,
			        (unsigned long long)g->first_ms, (unsigned long long)g->last_ms);
		}
		for (unsigned k = 0; k < ns_vm_ret_tail_count(t); ++k) {
			const struct NsVmRetSegment *g = ns_vm_ret_tail_at(t, k);
			fprintf(stderr,
			        "[VM-RET] %s sel=%2u SEG-TAIL[%2u] seq=%llu ans=%08x a0=%08x..%08x "
			        "calls=%llu ms=%llu..%llu\n",
			        window, t->sel, k, (unsigned long long)g->seq, g->value,
			        g->first_a0, g->last_a0, (unsigned long long)g->calls,
			        (unsigned long long)g->first_ms, (unsigned long long)g->last_ms);
		}
	}
}

static void ns_vm_selector_census_silence_check(bool published)
{
	if (s_vm_sel_silence_idx >=
	    sizeof k_vm_sel_silence_ms / sizeof k_vm_sel_silence_ms[0]) return;
	const NsVmSelectorCensus &t = published ? s_vm_sel_census_post : s_vm_sel_census;
	if (!t.fe06_seen) return;   /* nothing has stopped that never started */
	const uint64_t now = ns_vm_sel_census_now_ms();
	if (now < t.last_fe06_ms + (uint64_t)k_vm_sel_silence_ms[s_vm_sel_silence_idx])
		return;
	const ns_instrument::Measure &m =
		published ? s_vm_sel_census_measure_post : s_vm_sel_census_measure;
	const uint64_t at_last =
		published ? s_vm_sel_witness_at_last_post : s_vm_sel_witness_at_last;
	const uint64_t since = m.witness_count() >= at_last
		? m.witness_count() - at_last : 0u;
	fprintf(stderr,
	        "[VM-SEL-CENSUS] SILENCE %s t_ms=%llu since_last_fe06_ms=%llu "
	        "last{sel=%u %s r24=%08x d1=%08x a0=%08x a1=%08x at_ms=%llu "
	        "at_call=%llu} "
	        "witness_since_last=%llu work=%llu (arena block entries at THIS call "
	        "site since that call -- non-zero means the observer kept running and "
	        "saw no further $FE06; zero would mean the window is UNMEASURABLE. "
	        "`work` is the same counter CUMULATIVE, so a run SIGTERM'd before the "
	        "atexit [PHASE] table still yields work-axis samples)\n",
	        published ? "POST" : "PRE", (unsigned long long)now,
	        (unsigned long long)(now - t.last_fe06_ms),
	        (unsigned)t.last_fe06_sel, NsVmSelectorCensus::name(t.last_fe06_sel),
	        (unsigned)t.last_fe06_r24,
	        t.last_fe06_sel < NS_VM_SELECTOR_SLOTS ? t.rows[t.last_fe06_sel].last_d1 : 0u,
	        t.last_fe06_sel < NS_VM_SELECTOR_SLOTS ? t.rows[t.last_fe06_sel].last_a0 : 0u,
	        t.last_fe06_sel < NS_VM_SELECTOR_SLOTS ? t.rows[t.last_fe06_sel].last_a1 : 0u,
	        (unsigned long long)t.last_fe06_ms,
	        /* THE PHASE BOUNDARY, without a magic address (#1608).  No $FE06 has
	         * arrived since, so the running total IS the ordinal of that last
	         * call -- which makes this line the ordinal at which the stream went
	         * quiet.  Deliberately NOT matched on `a0 == 0003fef8`: that value is
	         * the top of the currently latched logical extent, so pinning the
	         * boundary to it would silently stop finding the boundary the moment
	         * #1653's bound moves. */
	        (unsigned long long)t.fe06_calls,
	        (unsigned long long)since,
	        (unsigned long long)m.witness_count());
	s_vm_sel_silence_idx++;
}

/* ---------------------------------------------------------------------------
 * #1608 [PHASE] -- WHERE THE GUEST GOT TO, ON A CLOCK THAT IS NOT WALL TIME.
 *
 * THE DEFECT THIS EXISTS TO REMOVE.  Every arm of this campaign is stopped by a
 * wall-clock `--timeout`, but the guest's schedule stretches with host load and
 * with instrumentation cost.  Two runs given the same 330 s therefore do NOT
 * get the same amount of guest work, so a selector COUNT compared between them
 * is partly a reading of the cap.  Measured on eleven retained boots
 * (`i1653-bound*`, `i1653-converge`, `i1653-realm-split`, `i1653-scribble`,
 * `i1647-rebase`, 2026-09-17/18): first `VMMarkResident` lands at $FE06 call
 * 195,732 in every one of them, at wall times from 13.1 s to 55.8 s -- a 4.3x
 * wall spread and zero ordinal spread.  In the plain case: runs that "lost"
 * `VMMarkCleanUnused` had not regressed, they had been cut off before reaching
 * the call at which it starts.  That reading was published as an outcome twice.
 *
 * THE TWO AXES.  `call` is the $FE06 stream ordinal ($FE0A excluded).  `work`
 * is cumulative arena block entries at the census call site -- a TRUE COUNT,
 * not a sample (`NS_M18_REACH` hits are samples; this is not one).  They are
 * complementary: `call` does not advance at all through a gap in selector
 * traffic, and this arm has a ~50-95 s one; `work` does.  `ms` is printed
 * beside them so the two clocks can be COMPARED, not so one can replace the
 * other -- a phase that moves in `ms` and not in `call` is a slower host, and a
 * phase that moves in `call` is a different guest.
 *
 * WHAT A [PHASE] ROW DOES NOT ESTABLISH.  It is not a health verdict and not a
 * completion claim: a selector whose `last_call` sits at the end of the stream
 * was still running when the window shut, and its count is a LOWER BOUND.  The
 * row says where the cut fell, which is the fact needed to decide whether two
 * counts are comparable at all -- it does not say what the count would have
 * been.  It also cannot see guest work outside the arena band.
 *
 * COST.  Zero added work on the ~1e9-entry witness path.  Two 64-bit stores per
 * $FE06 arrival (~3.7e5 per boot) and this table at exit.  That bound is
 * deliberate and load-bearing: #1351 measured an observer on the bridge path
 * changing the guest's own branch decisions, and a phase instrument that did
 * that would manufacture the variance it is built to explain.
 */
static void ns_vm_phase_report(const char *window, const NsVmSelectorCensus &t,
                               bool measured, uint64_t origin_work,
                               const char *origin_what, uint64_t window_end_ms)
{
	if (!measured) {
		fprintf(stderr,
		        "[PHASE] %s VOID: this window has no liveness witness, so every "
		        "coordinate would be UNMEASURED, not zero. No table is printed.\n",
		        window);
		return;
	}
	if (!t.fe06_seen) {
		fprintf(stderr,
		        "[PHASE] %s NO-TRAFFIC: the witness fired but no $FE06 arrival was "
		        "seen in this window, so there is no phase to report. This is a "
		        "measured absence, not a cut.\n", window);
		return;
	}
	fprintf(stderr,
	        "[PHASE] %s UNITS call=$FE06 stream ordinal, 1-based, $FE0A excluded | "
	        "work=cumulative arena block entries at the census call site in "
	        "[%08x,%08x) (TRUE COUNT, not a sample), origin=%s | ms=census clock, "
	        "HOST wall time. Compare two runs on `call`/`work`; `ms` is NOT "
	        "comparable across hosts, loads or instrument sets.\n",
	        window, 0x68000000u, 0x68100000u, origin_what);
	fprintf(stderr,
	        "[PHASE] %s STREAM first{ms=%llu call=1 work=%llu} "
	        "last{ms=%llu call=%llu work=%llu} fe06_calls=%llu fe0a_calls=%llu "
	        "window_end_ms=%llu quiet_at_end_ms=%llu\n",
	        window, (unsigned long long)t.first_fe06_ms,
	        (unsigned long long)(t.first_fe06_work >= origin_work
	                             ? t.first_fe06_work - origin_work : 0u),
	        (unsigned long long)t.last_fe06_ms,
	        (unsigned long long)t.fe06_calls,
	        (unsigned long long)(t.last_fe06_work >= origin_work
	                             ? t.last_fe06_work - origin_work : 0u),
	        (unsigned long long)t.fe06_calls, (unsigned long long)t.fe0a_calls,
	        (unsigned long long)window_end_ms,
	        (unsigned long long)(window_end_ms > t.last_fe06_ms
	                             ? window_end_ms - t.last_fe06_ms : 0u));
	/* THE CUT VERDICT, stated for the reader rather than left to be inferred.
	 * `last_call == fe06_calls` means the LAST selector arrival of the whole
	 * window belongs to this selector, i.e. it was the live phase when the
	 * window shut. Its count is then a lower bound and MUST NOT be scored
	 * against a completed reference -- which is the mistake this whole receipt
	 * exists to make impossible to repeat silently. */
	for (unsigned i = 0; i < (unsigned)NS_VM_SELECTOR_SLOTS; ++i) {
		const NsVmSelectorRow &r = t.rows[i];
		if (!r.seen) continue;
		const bool live_at_cut = (r.last_call == t.fe06_calls);
		fprintf(stderr,
		        "[PHASE] %s sel=%2u %-24s calls=%llu "
		        "first{ms=%llu call=%llu work=%llu a0=%08x} "
		        "last{ms=%llu call=%llu work=%llu a0=%08x} "
		        "a0_range=[%08x..%08x] at_cut=%s\n",
		        window, i, NsVmSelectorCensus::name(i),
		        (unsigned long long)r.fe06,
		        (unsigned long long)r.first_ms, (unsigned long long)r.first_call,
		        (unsigned long long)(r.first_work >= origin_work
		                             ? r.first_work - origin_work : 0u),
		        r.first_a0,
		        (unsigned long long)r.last_ms, (unsigned long long)r.last_call,
		        (unsigned long long)(r.last_work >= origin_work
		                             ? r.last_work - origin_work : 0u),
		        r.last_a0, r.a0_min, r.a0_max,
		        live_at_cut ? "LIVE(count is a LOWER BOUND)" : "quiet-before-cut");
	}
	fprintf(stderr,
	        "[PHASE] %s HOW-TO-SCORE: to compare this run with another, pick the "
	        "SMALLER of the two runs' STREAM last{call} and read each selector's "
	        "count at that common ordinal -- a selector marked LIVE at the cut has "
	        "not finished and its count is a lower bound, not a deficit. A "
	        "selector absent from this table was never called in this window; "
	        "whether that is a failure or a phase not yet reached is decided by "
	        "the ordinal, not by the clock.\n", window);
}

/* One window's table.  Printed only when that window's OWN witness fired: a
 * zero from a window the observer never saw is UNMEASURED, not a MISS, and this
 * function physically cannot print a number without the witness. */
static void ns_vm_selector_census_window(const char *window,
	const NsVmSelectorCensus &t, const ns_instrument::Measure &m,
	uint64_t return_hits, bool break_ok,
	const ns_instrument::Measure &silence, uint64_t window_end_ms,
	const char *window_end_what)
{
	char label[160];
	snprintf(label, sizeof label, "[VM-SEL-CENSUS] %s bridge executions", window);
	const bool measured = m.report(stderr, label);
	fprintf(stderr,
	        "[VM-SEL-CENSUS] %s control return_point_%08x_entries=%llu "
	        "(AMBIGUOUS: upper bound only -- it also takes ambient traffic)\n",
	        window, (unsigned)NS_VM_SELECTOR_RETURN_PC,
	        (unsigned long long)return_hits);
	if (!measured) {
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s VOID: this call site never observed the arena in "
		        "this window, so every selector row would be UNMEASURED, not a MISS. "
		        "No table is printed.\n", window);
		return;
	}
	if (!break_ok)
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s DEGRADED: the chain break is not armed at %08x, so "
		        "these are DISPATCHED BLOCK ENTRIES that JIT chaining can skip -- an "
		        "UNDER-BOUND, not a call count.\n", window,
		        (unsigned)NS_VM_SELECTOR_BRIDGE_PC);
	fprintf(stderr,
	        "[VM-SEL-CENSUS] %s TOTALS bridge_arrivals=%llu selector_calls_fe06=%llu "
	        "ambient_fe0a=%llu out_of_range=%llu  (the FE0A column is NOT selector "
	        "traffic: the matched VM-OFF control measured 36 FE0A arrivals and ZERO "
	        "FE06 with no VM work at all, so its d0 is whatever the 68k left behind)\n",
	        window, (unsigned long long)t.bridge_calls,
	        (unsigned long long)t.fe06_calls,
	        (unsigned long long)t.fe0a_calls, (unsigned long long)t.out_of_range);
	if (t.out_of_range)
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s RANGE out_of_range_selectors=[%u..%u]\n",
		        window, t.out_of_range_min, t.out_of_range_max);
	/* ---- the stream clock, and the silence window ----------------------
	 * The clock is on the census's own monotonic ms (0 == arm), so every time
	 * here is inside ONE boot and comparable to nothing outside it. */
	if (!t.fe06_seen) {
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s CLOCK: no $FE06 arrival in this window, so it has "
		        "neither a first nor a last call time.\n", window);
	} else {
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s CLOCK first_fe06_ms=%llu last_fe06_ms=%llu "
		        "span_ms=%llu window_end_ms=%llu (%s) last{sel=%u %s r24=%08x}\n",
		        window, (unsigned long long)t.first_fe06_ms,
		        (unsigned long long)t.last_fe06_ms,
		        (unsigned long long)(t.last_fe06_ms - t.first_fe06_ms),
		        (unsigned long long)window_end_ms, window_end_what,
		        (unsigned)t.last_fe06_sel,
		        NsVmSelectorCensus::name(t.last_fe06_sel),
		        (unsigned)t.last_fe06_r24);
		char slabel[160];
		snprintf(slabel, sizeof slabel,
		         "[VM-SEL-CENSUS] %s SILENCE-WINDOW after the last $FE06 call", window);
		/* Renders the duration ONLY if the witness fired after that last call.
		 * A zero there means the observer stopped looking, and "the observer
		 * stopped looking" and "the guest stopped calling" produce the same
		 * absence -- exactly the failure that certified a wrong zero on this
		 * same instrument eight days earlier, one level down. */
		silence.report(stderr, slabel);
		/* The SHAPE of the ending.  Totals cannot tell "stopped at a page
		 * boundary" from "stopped on a refusal" from "got no further request";
		 * the trailing arrivals can. */
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s TAIL last %u of %llu $FE06 arrivals, oldest first "
		        "(r24 is the DR 68k PC register AS READ, i.e. PC+2)\n",
		        window, t.tail_count(), (unsigned long long)t.tail_writes);
		for (unsigned i = 0; i < t.tail_count(); ++i) {
			const NsVmSelectorTailEntry &e = t.tail_at(i);
			fprintf(stderr,
			        "[VM-SEL-CENSUS] %s TAIL[%2u] ms=%llu sel=%2u %-24s "
			        "d1=%08x a0=%08x a1=%08x r24=%08x\n",
			        window, i, (unsigned long long)e.ms, e.sel,
			        NsVmSelectorCensus::name(e.sel), e.d1, e.a0, e.a1, e.r24);
		}
	}
	/* Every slot is printed, zeros included: "expected and never called" is one
	 * of the questions this census exists to answer, and an omitted row cannot
	 * answer it. */
	for (unsigned i = 0; i < NS_VM_SELECTOR_SLOTS; ++i) {
		const NsVmSelectorRow &r = t.rows[i];
		if (!r.seen) {
			fprintf(stderr,
			        "[VM-SEL-CENSUS] %s sel=%2u %-24s calls=0 ambient_fe0a=%llu\n",
			        window, i, NsVmSelectorCensus::name(i),
			        (unsigned long long)r.fe0a);
			continue;
		}
		/* first/last are captured from FE06 arrivals ONLY (see record()), so the
		 * arguments quoted here belong to a real selector call. */
		fprintf(stderr,
		        "[VM-SEL-CENSUS] %s sel=%2u %-24s calls=%llu ambient_fe0a=%llu "
		        "first{ms=%llu d1=%08x a0=%08x a1=%08x} "
		        "last{ms=%llu d1=%08x a0=%08x a1=%08x} a0_range=[%08x..%08x] "
		        "quiet_ms=%llu\n",
		        window, i, NsVmSelectorCensus::name(i),
		        (unsigned long long)r.fe06, (unsigned long long)r.fe0a,
		        (unsigned long long)r.first_ms, r.first_d1, r.first_a0, r.first_a1,
		        (unsigned long long)r.last_ms, r.last_d1, r.last_a0, r.last_a1,
		        r.a0_min, r.a0_max,
		        (unsigned long long)(window_end_ms >= r.last_ms
		                             ? window_end_ms - r.last_ms : 0u));
	}
}

/* ---- NS_VM_POSTRET_TRAIL (#1300): what the guest DOES with the answer ------
 *
 * WHY. The earlier answer stream stopped at the bridge. #1402 withdrew its
 * same-structural-call inference: the page-only walk merged different callers.
 * This instrument measures within-engine raw post-return samples; it does not
 * establish a cross-engine first divergence or exclude the answer as a cause.
 *
 * THE DIFFERENTIAL IS INSIDE ONE ENGINE.  `(sel 3, a0=0x0000fffc)` fires
 * exactly three times a boot (#1368's `ENDS 0000fffc:3`), all three inside an
 * `ans=0` segment (#1372).  Twice the guest carries on; the third time it never
 * touches `$FE06` again.  Same selector, same argument, same answer.  A trail
 * retained per occurrence exhibits the difference with a perfect internal
 * control and, crucially, without any cross-engine clock or address arithmetic
 * -- which this branch forbids for good reason.
 *
 * WHERE THE CALLER IS.  `r24` at the bridge is CONSTANT per selector: it is the
 * `$FE06 ; rts` stub, not the call site, so it cannot show where control goes.
 * The caller is `[A7]`, and `DIAGNOSTICS.md` gives the DR map as `r1 = A7`.
 * That is a doc claim; it is CHECKED IN BAND rather than restated, because
 * #1340's brief already put this campaign's selector in the wrong register.
 * See vm_postret_trail.h for the full argument and the failure modes counted.
 *
 * A FOURTH GATE, on top of the census, the walk trace and the return trace, so
 * that with this OFF every number five earlier PRs published is unchanged.
 */
static int s_vm_trail_state = -1;          /* -1 unresolved, 0 off, 1 armed */
static struct NsTrailCensus s_vm_trail_pre, s_vm_trail_post;
/* The window whose trail is currently open.  NULL is the idle state and is the
 * ONLY thing the ~1e9-entry arena block path tests. */
static struct NsTrailCensus *s_vm_trail_cur = NULL;
static int s_vm_trail_a7_shown = 0;
/* Effective trail depth and printed-trail cap.  The depth is a RUNTIME choice
 * because w1 showed 24 was too shallow to reach the divergence and a shallow
 * trail reports a confident-looking "identical"; the print cap exists so a
 * depth of thousands does not turn one finding into a 300 KB log line.  The
 * DIFF line below always prints a window AROUND the divergence, so the finding
 * survives the cap even when the trail itself does not. */
static unsigned s_vm_trail_depth = 24u;
static unsigned s_vm_trail_print = 64u;
/* The default predicate is the one this observer exists for, plus run 2's end
 * (`a0=0x0000fbfe`, the eviction pass's last call, which answers `1`) as a
 * differently-shaped comparison the primary predicate cannot supply. */
static const uint32_t k_vm_trail_def_sel[2] = { 3u, 3u };
static const uint32_t k_vm_trail_def_a0[2]  = { 0x0000fffcu, 0x0000fbfeu };

/* A7 is only dereferenced inside the mapped guest RAM window.  A wild stack
 * pointer must be COUNTED, never read: a SIGSEGV inside a read-only diagnostic
 * would destroy the boot it is measuring, and a forged 0 would enter the caller
 * histogram as a plausible call site at the reset vector. */
static inline int ns_vm_trail_read_a7(uint32_t a7, uint32_t *out)
{
	const uint64_t top = (uint64_t)RAMBase + (uint64_t)RAMSize;
	if ((a7 & 1u) || a7 < 0x1000u || (uint64_t)a7 + 4u > top) return 0;
	*out = (uint32_t)vm_read_memory_4(a7);
	return 1;
}

static uint64_t ns_vm_cont_now_ns(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ULL+t.tv_nsec;
}
static void ns_vm_cont_pause(void) {
    struct timespec t={0,1000000};nanosleep(&t,NULL);
}
static void ns_vm_cont_out(const char *line) {
    flockfile(stderr); fputs(line,stderr); funlockfile(stderr);
}
#include "ui_auth.h"
/* #1419 UI AUTH BEGIN -- opaque discovery data, one CPU writer, one reporter.
 * PRE/POST names shadow publication only. This seam need not precede System UI.
 * Acknowledged copy ends the observation; atexit never reads mutable CPU state. */
static int s_ui_auth_state=-1;
struct NsUiMeta { uint64_t ns,witness; uint32_t raw,regs[32]; };
struct NsUiRecord { NsUiMeta meta; NsUiState value; };
struct NsUiRomRecord { NsUiMeta meta; NsUiRom value; };
struct NsUiPhase {
    uint64_t witness,first_ns,last_ns,samples,changes,overflow,band_witness,rom_samples,rom_changes,rom_overflow;
    uint64_t read_status[8],field_status[9][8];
    unsigned countdown,n,rom_n,band_captured;
    NsUiRecord records[64],last;
    // The first 64 whole-state changes can fill before the guest's fatal
    // DSErrCode. Retain the first readable sample of each distinct error code
    // so a later partially drawn bomb still has a timestamp and CPU context.
    unsigned error_n;
    uint64_t error_unstored_samples;
    uint16_t error_code[16];
    NsUiRecord first_error[16];
    NsUiRomRecord rom[8],rom_last,first_band;
};
/* service_*: #2927 C4 stage 3b, requests served on the CPU thread (ns_ui_auth_service) and the
 * samples they took; CPU-owned like the rest, so they travel in the acknowledged snapshot. */
struct NsUiData { NsUiPhase phase[2]; uint64_t clock_calls,clock_failed,snapshot_ns,service_served,service_samples; };
static NsUiData s_ui_auth;
static struct { unsigned state; NsUiData value; } s_ui_auth_snapshot;
static unsigned s_ui_auth_owner_ready;
static pthread_t s_ui_auth_owner;
static int ns_ui_auth_now(uint64_t *now) {
    struct timespec t;++s_ui_auth.clock_calls;
    if(clock_gettime(CLOCK_MONOTONIC,&t)!=0){++s_ui_auth.clock_failed;return 0;}
    *now=(uint64_t)t.tv_sec*1000000000ULL+t.tv_nsec;return 1;
}
static int ns_ui_auth_copy(void *,uint64_t host,void *out,unsigned n) {
#if defined(__APPLE__) && defined(__MACH__)
    mach_vm_size_t copied=0;
    return mach_vm_read_overwrite(mach_task_self(),(mach_vm_address_t)host,n,
      (mach_vm_address_t)(uintptr_t)out,&copied)==KERN_SUCCESS && copied==n;
#else
    (void)host;(void)out;(void)n;return 0;
#endif
}
static NsUiView ns_ui_auth_view(void) {
    /* #2851 PK-8: newclassic has no relocated 68k arena (ns_m18_natmem_emu_base
     * stays 0, so every read refused UNAVAILABLE); its 68k emulator runs V=P on
     * direct-addressed RAM at physical 0, i.e. blue's low memory is host
     * NATMEM_OFFSET+ea, the same mapping ReadMacInt/Mac2HostAddr use. Every other
     * profile keeps the arena base (0 there still means "not built"). */
    const uint64_t emu=ns_m18_natmem_emu_base ? ns_m18_natmem_emu_base
                      : (MachineProfileIsNewClassic() ? (uint64_t)NATMEM_OFFSET : 0);
    NsUiView v={};v.emu=emu;v.nat=NATMEM_OFFSET;
    v.rom_host=(uint64_t)(uintptr_t)ROMBaseHost;v.ram_base=RAMBase;v.ram_size=RAMSize;
    v.rom_base=ROMBase;v.rom_size=ROM_SIZE;v.rom_area=ROM_AREA_SIZE;
    v.shadow=ns_m18_vm_shadow_active_flag!=0;v.geometry=ns_m18_vm_shadow_geometry;return v;
}
static void ns_ui_auth_snapshot_poll(void) {
    if(__atomic_load_n(&s_ui_auth_snapshot.state,__ATOMIC_ACQUIRE)!=1)return;
    uint64_t now=0;(void)ns_ui_auth_now(&now);s_ui_auth.snapshot_ns=now;
    memcpy(&s_ui_auth_snapshot.value,&s_ui_auth,sizeof(s_ui_auth));
    __atomic_store_n(&s_ui_auth_snapshot.state,2,__ATOMIC_RELEASE);
}
/* #2851 PK-8: the owner-side publish, callable from the PseudoKernel's idle wait
 * (pseudo_kernel.cpp pk_schedule), where the CPU thread runs no blocks and so
 * never reaches ns_ui_auth_observe: the exit reporter otherwise times out
 * (PK-7: SNAPSHOT UNAVAILABLE timeout_ms=250). final=1 (newclassic CPU-loop
 * exit) publishes without waiting for a request, because the reporter's atexit
 * runs after this thread has stopped polling. Owner thread only; not armed or
 * another thread: nothing. */
static void ns_ui_auth_owner_publish(int final) {
    if(s_ui_auth_state!=1 || !__atomic_load_n(&s_ui_auth_owner_ready,__ATOMIC_ACQUIRE))return;
    if(!pthread_equal(pthread_self(),s_ui_auth_owner))return;
    if(final){unsigned empty=0;__atomic_compare_exchange_n(&s_ui_auth_snapshot.state,&empty,1,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);}
    ns_ui_auth_snapshot_poll();
}
extern "C" void ns_ui_auth_owner_poll(void){ns_ui_auth_owner_publish(0);}
extern "C" void ns_ui_auth_owner_final(void){ns_ui_auth_owner_publish(1);}
static void ns_ui_auth_bytes(const char *name,const NsUiBytes &v) {
    char b[720];int n=snprintf(b,sizeof(b),"[UI-AUTH] BYTES field=%s address=%08x length=%u status=%u domain=%u hex=",name,v.address,v.length,v.status,v.domain);
    if(v.status==NS_UI_OK)for(unsigned i=0;i<v.length;++i)n+=snprintf(b+n,sizeof(b)-(size_t)n,"%02x",v.bytes[i]);
    snprintf(b+n,sizeof(b)-(size_t)n,"\n");ns_vm_cont_out(b);
}
static void ns_ui_auth_meta(unsigned phase,const char *kind,unsigned index,const NsUiMeta &m,const NsUiView &v) {
    char b[1400];int n=snprintf(b,sizeof(b),"[UI-AUTH] RECORD phase=%u kind=%s index=%u ns=%llu witness=%llu raw_r24=%08x emu=%llx nat=%llx rom_host=%llx ram=%08x:%08x rom=%08x:%08x area=%08x shadow=%u geometry=%08x,%08x,%08x,%08x,%u,%llx regs=",
      phase,kind,index,(unsigned long long)m.ns,(unsigned long long)m.witness,m.raw,
      (unsigned long long)v.emu,(unsigned long long)v.nat,(unsigned long long)v.rom_host,
      v.ram_base,v.ram_size,v.rom_base,v.rom_size,v.rom_area,v.shadow,v.geometry.ea,v.geometry.pa,
      v.geometry.size,v.geometry.union_end,v.geometry.mode,(unsigned long long)v.geometry.tail_host_base);
    for(unsigned i=0;i<32;++i)n+=snprintf(b+n,sizeof(b)-(size_t)n,"%s%08x",i?",":"",m.regs[i]);
    snprintf(b+n,sizeof(b)-(size_t)n,"\n");ns_vm_cont_out(b);
}
static void ns_ui_auth_count(NsUiPhase &p,unsigned field,const NsUiBytes &b) {
    if(b.status<8){++p.read_status[b.status];++p.field_status[field][b.status];}
}
static void ns_ui_auth_record(unsigned phase,const char *kind,unsigned index,const NsUiRecord &r) {
    ns_ui_auth_meta(phase,kind,index,r.meta,r.value.view);
    ns_ui_auth_bytes("candidate_AF0",r.value.error);ns_ui_auth_bytes("candidate_2BA",r.value.table_slot);
    ns_ui_auth_bytes("candidate_9D6",r.value.window_slot);ns_ui_auth_bytes("candidate_table",r.value.table);
    ns_ui_auth_bytes("candidate_window",r.value.window);ns_ui_auth_bytes("candidate_title_handle",r.value.title_handle);
    ns_ui_auth_bytes("candidate_title_raw",r.value.title);
}
static void ns_ui_auth_rom_record(unsigned phase,const char *kind,unsigned index,const NsUiRomRecord &r) {
    ns_ui_auth_meta(phase,kind,index,r.meta,r.value.view);
    ns_ui_auth_bytes("ROM_EMU",r.value.emu);ns_ui_auth_bytes("ROM_PRIMARY",r.value.primary);
    char b[160];snprintf(b,sizeof(b),"[UI-AUTH] ROM_JOIN equal=%u scope=256-byte-window-only offset=EA-ROMBase\n",r.value.equal);ns_vm_cont_out(b);
}
/* Reporter-local clock never mutates the CPU-owned observation or reads an
 * uninitialized timespec on OS failure. Failure refuses the snapshot. */
static int ns_ui_auth_wait_now(uint64_t *now) {
    struct timespec t={};
    if(clock_gettime(CLOCK_MONOTONIC,&t)!=0)return 0;
    *now=(uint64_t)t.tv_sec*1000000000ULL+t.tv_nsec;return 1;
}
static uint64_t s_ui_auth_service_calls;   /* every ns_ui_auth_service call, armed or not (fixture witness) */
static void ns_ui_auth_summary(void) {
    if(!__atomic_load_n(&s_ui_auth_owner_ready,__ATOMIC_ACQUIRE))return;
    unsigned empty=0;__atomic_compare_exchange_n(&s_ui_auth_snapshot.state,&empty,1,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
    if(pthread_equal(pthread_self(),s_ui_auth_owner))ns_ui_auth_snapshot_poll();
    /* #2927 C4 stage 3b: otherwise the owner publishes at its next ns_ui_auth_service call (every
     * check_spcflags, at least the 60 Hz tick) or arena C dispatch, whichever comes first. */
    uint64_t start=0;
    if(!ns_ui_auth_wait_now(&start)) {
        ns_vm_cont_out("[UI-AUTH] SNAPSHOT UNAVAILABLE wait-clock-failed no-live-fallback NOT-MEASURED\n");return;
    }
    while(__atomic_load_n(&s_ui_auth_snapshot.state,__ATOMIC_ACQUIRE)!=2) {
        uint64_t now=0;
        if(!ns_ui_auth_wait_now(&now) || now<start) {
            ns_vm_cont_out("[UI-AUTH] SNAPSHOT UNAVAILABLE wait-clock-failed-or-regressed no-live-fallback NOT-MEASURED\n");return;
        }
        if(now-start>=250000000ULL) {
            ns_vm_cont_out("[UI-AUTH] SNAPSHOT UNAVAILABLE timeout_ms=250 no-live-fallback NOT-MEASURED\n");return;
        }
        ns_vm_cont_pause();
    }
    const NsUiData *d=&s_ui_auth_snapshot.value;char b[900];
    snprintf(b,sizeof(b),"[UI-AUTH] BEGIN end=CPU_SNAPSHOT ns=%llu clock_calls=%llu clock_failed=%llu state_bytes=%zu identity=OPAQUE fields=0:AF0,1:2BA,2:9D6,3:TABLE,4:WINDOW,5:TITLE_HANDLE,6:TITLE_RAW,7:ROM_EMU,8:ROM_PRIMARY status=1:READABLE,2:UNAVAILABLE,3:BOUNDS,4:DOMAIN_CROSSING,5:READ_FAILED,6:NULL_POINTER,7:NOT_CAPTURED domains=0:PRIMARY_OR_UNSELECTED,1:EMU,2:SHADOW_BODY,3:SHADOW_TAIL\n",
      (unsigned long long)d->snapshot_ns,(unsigned long long)d->clock_calls,(unsigned long long)d->clock_failed,sizeof(*d));ns_vm_cont_out(b);
    for(unsigned phase=0;phase<2;++phase) {
        const NsUiPhase &p=d->phase[phase];
        snprintf(b,sizeof(b),"[UI-AUTH] PHASE shadow_active=%u witness=%llu first_clock_ns=%llu last_clock_ns=%llu samples=%llu changes=%llu stored=%u overflow=%llu first_error_stored=%u first_error_capacity=16 first_error_unstored_samples=%llu band_witness=%llu rom_samples=%llu rom_changes=%llu rom_stored=%u rom_overflow=%llu sample_scope=first-eligible-and-100ms-clock-stride4096 UI-readiness=UNKNOWN\n",
          phase,(unsigned long long)p.witness,(unsigned long long)p.first_ns,(unsigned long long)p.last_ns,
          (unsigned long long)p.samples,(unsigned long long)p.changes,p.n,(unsigned long long)p.overflow,
          p.error_n,(unsigned long long)p.error_unstored_samples,
          (unsigned long long)p.band_witness,(unsigned long long)p.rom_samples,(unsigned long long)p.rom_changes,p.rom_n,(unsigned long long)p.rom_overflow);ns_vm_cont_out(b);
        snprintf(b,sizeof(b),"[UI-AUTH] READ_STATUS phase=%u unit=sampled-field-outcomes readable=%llu unavailable=%llu bounds=%llu crossing=%llu failed=%llu null=%llu not_captured=%llu\n",phase,(unsigned long long)p.read_status[1],(unsigned long long)p.read_status[2],(unsigned long long)p.read_status[3],(unsigned long long)p.read_status[4],(unsigned long long)p.read_status[5],(unsigned long long)p.read_status[6],(unsigned long long)p.read_status[7]);ns_vm_cont_out(b);
        for(unsigned field=0;field<9;++field) {
            snprintf(b,sizeof(b),"[UI-AUTH] FIELD_STATUS phase=%u field=%u counts_by_status_1_to_7=%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",phase,field,
              (unsigned long long)p.field_status[field][1],(unsigned long long)p.field_status[field][2],(unsigned long long)p.field_status[field][3],
              (unsigned long long)p.field_status[field][4],(unsigned long long)p.field_status[field][5],(unsigned long long)p.field_status[field][6],(unsigned long long)p.field_status[field][7]);ns_vm_cont_out(b);
        }
        for(unsigned i=0;i<p.n;++i)ns_ui_auth_record(phase,"STATE",i,p.records[i]);
        if(p.samples)ns_ui_auth_record(phase,"LAST_SAMPLED_STATE",0,p.last);
        for(unsigned i=0;i<p.error_n;++i)ns_ui_auth_record(phase,"FIRST_ERROR_CODE",p.error_code[i],p.first_error[i]);
        for(unsigned i=0;i<p.rom_n;++i)ns_ui_auth_rom_record(phase,"ROM",i,p.rom[i]);
        if(p.rom_samples)ns_ui_auth_rom_record(phase,"LAST_SAMPLED_ROM",0,p.rom_last);
        if(p.band_captured)ns_ui_auth_rom_record(phase,"FIRST_IN_BAND",0,p.first_band);
    }
    /* #2927 C4 stage 3b: the request path (ns_ui_auth_service).  raised is host-side and read
     * live (an atomic); served and samples come from the acknowledged snapshot. */
    snprintf(b,sizeof(b),"[UI-AUTH] SERVICE served=%llu service_samples=%llu (interrupt-trigger service points while armed; samples taken there, 80 ms stride)\n",
      (unsigned long long)d->service_served,(unsigned long long)d->service_samples);ns_vm_cont_out(b);
    ns_vm_cont_out("[UI-AUTH] END end=CPU_SNAPSHOT delivery=UNVERIFIED no-forge=1 no-dialog-identity-or-pixel-loss-claim\n");
}
static void ns_ui_auth_arm(void) {
    if(s_ui_auth_state>=0)return;
    const char *e=getenv("NS_UI_AUTH");s_ui_auth_state=e && !strcmp(e,"1");
    if(!s_ui_auth_state)return;
#if !defined(__APPLE__) || !defined(__MACH__)
    s_ui_auth_state=0;ns_vm_cont_out("[UI-AUTH] UNARMABLE bounded host copy requires Darwin; NOT-MEASURED\n");return;
#endif
    /* #2235: no census prerequisite any more.  UI-AUTH only ever used the census's
     * DR-arena callback, never its data.  Arming the census DOES change dispatch: its
     * gate arms NS_JIT_CHAIN_BREAK_PC=0x6806da44 (ppc-jit.cpp jit_chain_break_init), so
     * with the census off the bridge block stays chained and UI-AUTH sees a SUBSET of
     * the census-on callbacks.  Its 100 ms sampling does not need the break: a census-off
     * VM-on boot sampled phase 1 for its whole run (2026-09-30, 5 HOLD lines of ~580
     * samples).  PHASE witness counts are therefore not comparable across the two
     * regimes.  The census remains the host of the call site. */
    for(unsigned i=0;i<2;++i)s_ui_auth.phase[i].countdown=1;
    s_ui_auth_owner=pthread_self();__atomic_store_n(&s_ui_auth_owner_ready,1,__ATOMIC_RELEASE);
    atexit(ns_ui_auth_summary);
    ns_vm_cont_out("[UI-AUTH] ARMED first-eligible-DR-callback phases=shadow-active-not-UI raw-r24=sampled-not-canonical candidate-layouts=OPAQUE no-forge=1\n");
}
/* #2235 LIVE DSErrCode.  The exit block above is the authoritative record, but it
 * is printed only at exit, so for a 10-20 minute boot nobody watching the run (the
 * maintainer's `sheep runs` board, an agent tailing boot.log) can see that the guest
 * has already raised a system error; the window can look healthy while it does
 * (CLAUDE.md section 4).  This prints ONE line per change of the sampled value, as
 * it happens, from the same 100 ms-strided readable samples the exit block uses:
 *   [UI-AUTH] AF0-LIVE t_ms=<ms since the first readable sample> phase=<0|1> from=<hhhh|none> to=<hhhh>
 * The first line (from=none) is the initial value, so a reader can tell "no change
 * yet" from "not sampling".  Capped: retained VM-on runs show up to ~100 changes
 * (PHASE changes=) in 10-20 minutes, and 256 lines bound the cost even if one flaps
 * every sample; past the cap one CAP line says the exit block has the rest, and a
 * reader must then treat the value as unknown, not as the last one printed.
 * Unreadable samples (status != 1) print nothing, as they carry no value.
 * WHAT THIS DOES NOT ESTABLISH: the same things as the exit block -- a code raised
 * and cleared between two samples is missed, and a value is not a screen verdict.
 * It never replaces the exit block (which every existing parser reads: they anchor
 * on BYTES/RECORD/PHASE/ARMED, so this distinct line shape cannot change their
 * verdicts). */
/* All-zero is the initial state ("no readable sample yet"), so the test fixture's
 * reset() can clear it with the same memset it applies to s_ui_auth. */
static struct { unsigned have,lines; uint16_t prev; uint64_t t0,last_line,held; } s_ui_af0_live;
static void ns_ui_auth_live_af0(uint64_t now,unsigned phase,uint16_t code) {
    if(s_ui_af0_live.have && code==s_ui_af0_live.prev) {
        /* HOLD: change-only output cannot tell "the value stayed put" from "sampling
         * stopped" (measured 2026-09-30: a 300 s VM-on boot printed two lines, both in
         * its first 100 ms). One line per 60 s without a change says sampling is alive,
         * in which phase, and how many samples it covered. Time-bounded (a 20-minute
         * boot adds ~20 lines), so it is outside the 256-line change cap. */
        ++s_ui_af0_live.held;
        if(now-s_ui_af0_live.last_line>=60000000000ULL) {
            char h[160];
            snprintf(h,sizeof(h),"[UI-AUTH] AF0-LIVE HOLD t_ms=%llu phase=%u value=%04x samples=%llu\n",
                     (unsigned long long)((now-s_ui_af0_live.t0)/1000000ULL),phase,(unsigned)code,
                     (unsigned long long)s_ui_af0_live.held);
            ns_vm_cont_out(h);s_ui_af0_live.last_line=now;s_ui_af0_live.held=0;
        }
        return;
    }
    char from[8];
    if(!s_ui_af0_live.have){snprintf(from,sizeof(from),"none");s_ui_af0_live.t0=now;s_ui_af0_live.have=1;}
    else snprintf(from,sizeof(from),"%04x",(unsigned)s_ui_af0_live.prev);
    s_ui_af0_live.prev=code;s_ui_af0_live.last_line=now;s_ui_af0_live.held=0;
    if(s_ui_af0_live.lines>=256) {
        if(s_ui_af0_live.lines++==256)
            ns_vm_cont_out("[UI-AUTH] AF0-LIVE CAP lines=256 further transitions only in the exit block\n");
        return;
    }
    ++s_ui_af0_live.lines;
    char b[128];
    snprintf(b,sizeof(b),"[UI-AUTH] AF0-LIVE t_ms=%llu phase=%u from=%s to=%04x\n",
             (unsigned long long)((now-s_ui_af0_live.t0)/1000000ULL),phase,from,(unsigned)code);
    ns_vm_cont_out(b);
}
/* The sample itself: a clock read, then (when due) the whole-state record, the AF0-LIVE line and
 * the ROM/in-band record.  `min_ns` is the stride a due sample needs since the last one: 100 ms
 * from the dispatch countdown (as before), 80 ms from a served request (the tick thread raises
 * one every 100 ms; 80 lets scheduling jitter of the serve not skip every other request).
 * Returns 1 when a whole-state sample was taken. */
static int ns_ui_auth_take(powerpc_registers *r,NsUiPhase &p,unsigned phase,uint32_t raw,bool band,
                           bool first_band,uint64_t min_ns) {
    uint64_t now;if(!ns_ui_auth_now(&now))return 0;
    if(p.last_ns && now<p.last_ns){++s_ui_auth.clock_failed;return 0;}
    if(!p.first_ns) { p.first_ns=now; }
    p.last_ns=now;
    const bool due=!p.samples || now-p.last.meta.ns>=min_ns;
    if(!due && !first_band)return 0;
    NsUiMeta meta={};meta.ns=now;meta.witness=p.witness;meta.raw=raw;
    for(unsigned i=0;i<32;++i)meta.regs[i]=(uint32_t)r->gpr[i];
    const NsUiView view=ns_ui_auth_view();
    if(due) {
        NsUiRecord record={};record.meta=meta;record.value=ns_ui_capture(view,ns_ui_auth_copy,NULL);
        ns_ui_auth_count(p,0,record.value.error);ns_ui_auth_count(p,1,record.value.table_slot);
        ns_ui_auth_count(p,2,record.value.window_slot);ns_ui_auth_count(p,3,record.value.table);
        ns_ui_auth_count(p,4,record.value.window);ns_ui_auth_count(p,5,record.value.title_handle);ns_ui_auth_count(p,6,record.value.title);
        if(!p.samples || memcmp(&record.value,&p.last.value,sizeof(record.value))) {
            ++p.changes;if(p.n<64)p.records[p.n++]=record;else ++p.overflow;
        }
        if(record.value.error.status==NS_UI_OK && record.value.error.length==2) {
            const uint16_t code=((uint16_t)record.value.error.bytes[0]<<8)|record.value.error.bytes[1];
            ns_ui_auth_live_af0(now,phase,code);
            if(code && code!=0xffffu) {
                unsigned i=0;
                while(i<p.error_n && p.error_code[i]!=code)++i;
                if(i==p.error_n && p.error_n<16) {
                    p.error_code[p.error_n]=code;
                    p.first_error[p.error_n++]=record;
                } else if(i==p.error_n) ++p.error_unstored_samples;
            }
        }
        p.last=record;++p.samples;
    }
    if(first_band || (phase==1 && !p.rom_samples) ||
       (band && now-p.rom_last.meta.ns>=100000000ULL)) {
        NsUiRomRecord record={};record.meta=meta;record.value=ns_ui_rom(view,ns_ui_auth_copy,NULL);
        ns_ui_auth_count(p,7,record.value.emu);ns_ui_auth_count(p,8,record.value.primary);
        if(first_band){p.first_band=record;p.band_captured=1;}
        if(!p.rom_samples || memcmp(&record.value,&p.rom_last.value,sizeof(record.value))) {
            ++p.rom_changes;if(p.rom_n<8)p.rom[p.rom_n++]=record;else ++p.rom_overflow;
        }
        p.rom_last=record;++p.rom_samples;
    }
    return due?1:0;
}
/* Per C-dispatched arena block entry (ns_vm_selector_census_observe): the witness, the in-band
 * test, and a sample every 4096 entries once 100 ms have passed. */
void ns_ui_auth_observe(powerpc_registers *r) {
    ns_ui_auth_snapshot_poll();
    const unsigned phase=ns_m18_vm_shadow_active_flag!=0;NsUiPhase &p=s_ui_auth.phase[phase];++p.witness;
    const uint32_t raw=(uint32_t)r->gpr[24];const bool band=raw>=0x50078c00 && raw<0x50078d00;
    if(band)++p.band_witness;
    const bool first_band=band && !p.band_captured;
    if(--p.countdown && !first_band)return;
    p.countdown=4096;
    (void)ns_ui_auth_take(r,p,phase,raw,band,first_band,100000000ULL);
}
/* #2927 C4 stage 3b: UI-AUTH must not depend on how often the arena reaches the C dispatcher.
 *
 * WHY (technical): ns_ui_auth_observe runs only at C-dispatched ARENA block entries, and the
 * CPU thread published the exit snapshot only there (or in the PseudoKernel idle wait).  Stage
 * 3b's arena probe turns ~90% of those entries into inline hits, so the 100 ms $AF0 samples the
 * screen verdict reads would thin out and the exit reporter, which waits 250 ms for the CPU
 * thread, could print SNAPSHOT UNAVAILABLE.  NS_UI_AUTH=1 is armed by the installed-target
 * PRODUCT gate (run_installed_target_check.py), so that would fail the gate that certifies 3b.
 * WHY (plain): the error-code watcher has to keep looking even when the 68k emulator stops
 * coming back to C between instructions.
 *
 * HOW: check_spcflags calls this on the CPU thread whenever SPCFLAG_CPU_TRIGGER_INTERRUPT is
 * set: the tick thread raises it at 60 Hz whenever an interrupt is pending (device threads too),
 * and every jump-cache probe and stage-1 exit tests that flag and returns to C for it.
 * MEASURED (9.2.2 installed target, stage 3b PR): about 320k serves per boot, independent of arena
 * C dispatches; samples land at an 83-84 ms stride.  It publishes a requested exit snapshot and
 * takes a sample when 80 ms have passed since the last one (the dispatch countdown keeps its
 * own 100 ms stride).  NOT the observer mask (a mask bit would keep every probe missing while
 * UI-AUTH is armed, i.e. turn 3b off in exactly the gate that measures it).  A 100 ms request
 * bit (spcflags bit 12) was built first in an earlier candidate of this PR; that candidate failed
 * early 9.2.2 boot, cause undetermined.  The bit itself is not the cause: holding bit 12 set for
 * a whole boot passes clean on main and on this PR (review of #3014: every probe misses, all
 * arena entries go through C, 0 arena hits), i.e. a stuck unknown flag degrades to "everything
 * through C".  The request bit was removed anyway; nothing here needs it.
 * WHAT IT DOES NOT ESTABLISH: a bound in time when no interrupt is pending and no C exit
 * happens (a tight native loop with interrupts masked starves it, as it starved the old path);
 * one clock read per check_spcflags while armed (harness-only cost).  The FIRST_IN_BAND record
 * is still taken only when r24 is in the band at an arena C dispatch or at a service point at
 * an arena PC; a run whose every band entry is a hit loses it (no consumer reads it: the screen
 * verdict and gate parsers read PHASE/BYTES/RECORD/AF0-LIVE). */
void ns_ui_auth_service(powerpc_registers *r,uint32_t bpc) {
    ++s_ui_auth_service_calls;
    if(s_ui_auth_state!=1 || !__atomic_load_n(&s_ui_auth_owner_ready,__ATOMIC_ACQUIRE))return;
    if(!pthread_equal(pthread_self(),s_ui_auth_owner))return;
    ++s_ui_auth.service_served;   /* before the publish: the acknowledged snapshot counts this serve */
    ns_ui_auth_snapshot_poll();
    const unsigned phase=ns_m18_vm_shadow_active_flag!=0;NsUiPhase &p=s_ui_auth.phase[phase];
    const uint32_t raw=(uint32_t)r->gpr[24];
    /* in-band only at an arena PC, the condition ns_ui_auth_observe's caller applies */
    const bool band=bpc>=0x68000000u && bpc<0x68100000u && raw>=0x50078c00 && raw<0x50078d00;
    const bool first_band=band && !p.band_captured;
    s_ui_auth.service_samples+=(uint64_t)ns_ui_auth_take(r,p,phase,raw,band,first_band,80000000ULL);
}
extern "C" uint64_t ns_ui_auth_service_calls(void) { return s_ui_auth_service_calls; }   /* fixture */
/* #1419 UI AUTH END */

static void ns_vm_trail_arm(void)
{
	if (s_vm_trail_state >= 0) return;
	const char *e = getenv("NS_VM_POSTRET_TRAIL");
	if (!e || !*e || *e == '0') { s_vm_trail_state = 0; return; }
	/* UNARMABLE, not silently off (the #1358 contract): without the census this
	 * observer is never offered an arrival, so it would print an empty trail
	 * table -- which reads as "the guest did nothing after the answer", the
	 * exact opposite of "nothing was measured". */
	if (s_vm_sel_census_state != 1) {
		s_vm_trail_state = 0;
		fprintf(stderr,
		        "[VM-TRAIL] UNARMABLE: NS_VM_POSTRET_TRAIL needs "
		        "NS_VM_SELECTOR_CENSUS=1 (it hangs off THAT observer's arrivals, "
		        "returns and arena block entries). Nothing was measured; this is "
		        "NOT an empty trail.\n");
		return;
	}
	uint32_t sels[NS_TRAIL_PREDS], a0s[NS_TRAIL_PREDS];
	uint8_t anys[NS_TRAIL_PREDS];
	unsigned n = 0;
	if (e[0] == '1' && e[1] == '\0') {
		for (n = 0; n < 2u; ++n) {
			sels[n] = k_vm_trail_def_sel[n];
			a0s[n] = k_vm_trail_def_a0[n];
			anys[n] = 0u;
		}
	} else {
		/* `sel:a0` pairs, comma separated; `sel:*` matches any a0. */
		const char *p = e;
		while (*p && n < (unsigned)NS_TRAIL_PREDS) {
			char *end = NULL;
			const unsigned long s = strtoul(p, &end, 0);
			if (end == p) break;
			sels[n] = (uint32_t)s; a0s[n] = 0u; anys[n] = 1u;
			p = end;
			if (*p == ':') {
				++p;
				if (*p == '*') { ++p; }
				else {
					const unsigned long a = strtoul(p, &end, 16);
					if (end != p) { a0s[n] = (uint32_t)a; anys[n] = 0u; p = end; }
				}
			}
			++n;
			if (*p == ',') ++p;
		}
		if (!n) {
			for (n = 0; n < 2u; ++n) {
				sels[n] = k_vm_trail_def_sel[n];
				a0s[n] = k_vm_trail_def_a0[n];
				anys[n] = 0u;
			}
		}
	}
	{
		const char *d = getenv("NS_VM_POSTRET_TRAIL_DEPTH");
		const char *pr = getenv("NS_VM_POSTRET_TRAIL_PRINT");
		if (d && *d) {
			unsigned long v = strtoul(d, NULL, 0);
			if (v < 1ul) v = 1ul;
			if (v > (unsigned long)NS_TRAIL_DEPTH) v = (unsigned long)NS_TRAIL_DEPTH;
			s_vm_trail_depth = (unsigned)v;
		}
		if (pr && *pr) s_vm_trail_print = (unsigned)strtoul(pr, NULL, 0);
	}
	ns_trail_init(&s_vm_trail_pre, sels, a0s, anys, n);
	ns_trail_init(&s_vm_trail_post, sels, a0s, anys, n);
	s_vm_trail_pre.depth = s_vm_trail_post.depth = s_vm_trail_depth;
	s_vm_trail_state = 1;
	fprintf(stderr,
	        "[VM-TRAIL] ARMED caller_reg=r1 (68k A7, DEREFERENCED -- the return "
	        "address the stub's `rts` pops; r24 at the bridge is the $FE06 STUB "
	        "and is constant per selector, so it cannot name a call site) "
	        "trail=68k PC (r24) at arena block entries after return_pc=%08x, "
	        "adjacency-faithful (consecutive repeats collapsed AND counted, the "
	        "NS_DR_R24_STREAM rule) depth=%u (cap %u) print=%u stub_span=4 "
	        "slots=%u/predicate predicates=%u [",
	        (unsigned)NS_VM_SELECTOR_RETURN_PC, s_vm_trail_depth,
	        (unsigned)NS_TRAIL_DEPTH, s_vm_trail_print,
	        (unsigned)NS_TRAIL_SLOTS, n);
	for (unsigned i = 0; i < n; ++i) {
		if (anys[i]) fprintf(stderr, "%ssel %u %s:a0=*", i ? ", " : "", sels[i],
		                     NsVmSelectorCensus::name(sels[i]));
		else fprintf(stderr, "%ssel %u %s:a0=%08x", i ? ", " : "", sels[i],
		             NsVmSelectorCensus::name(sels[i]), a0s[i]);
	}
	fprintf(stderr, "] unit=one 68k PC TRANSITION after one paired call; the "
	        "`rts` landing check runs on EVERY call, not only the armed ones, so "
	        "its denominator is a distribution and not a sample\n");
}

static inline void ns_vm_trail_step(uint32_t r24)
{
	if (!ns_trail_step(s_vm_trail_cur, r24)) s_vm_trail_cur = NULL;
}

static void ns_vm_trail_report(const char *window, struct NsTrailCensus *t,
                               bool measured)
{
	if (s_vm_trail_state != 1) return;
	ns_trail_finish(t);
	/* Hold the FILE lock across each fragmented record: competing stderr
	 * stdio output otherwise splices a trail into another diagnostic (#1403).
	 * This protects text only, not census state or raw write(2) writers. */
	/* A window with a dead witness renders VOID.  Two wrong zeros have shipped
	 * in this campaign behind large witnesses alive in the wrong phase; a table
	 * of empty trails would be the third. */
	if (!measured) {
		fprintf(stderr,
		        "[VM-TRAIL] %s VOID-UNMEASURED (the census witness for this window "
		        "is zero, so this observer was never live in it). This is NOT a "
		        "report of empty trails.\n", window);
		return;
	}
	fprintf(stderr,
	        "[VM-TRAIL] %s RTS-CHECK checked=%llu match=%llu mismatch=%llu "
	        "last_mismatch{expected=%08x actual=%08x} arrivals=%llu "
	        "a7_unreadable=%llu abandoned=%llu -- %s\n",
	        window, (unsigned long long)t->rts_checked,
	        (unsigned long long)t->rts_match, (unsigned long long)t->rts_mismatch,
	        t->mismatch_expected, t->mismatch_actual,
	        (unsigned long long)t->arrivals,
	        (unsigned long long)t->caller_unreadable,
	        (unsigned long long)t->abandoned,
	        t->rts_checked == 0 ? "NO CHECK RAN: read every caller below as "
	                              "SUSPECTED"
	        : (t->rts_mismatch == 0
	           ? "r1 IS 68k A7 on every checked call: the callers below are "
	             "structurally verified"
	           : "r1 is NOT reliably A7 here: read every caller below as "
	             "SUSPECTED"));
	for (unsigned s = 0; s < (unsigned)NS_TRAIL_SEL_SLOTS; ++s) {
		if (!t->land[s].checked) continue;
		flockfile(stderr);
		fprintf(stderr,
		        "[VM-TRAIL] %s LANDING sel=%2u %-24s checked=%llu match=%llu "
		        "mismatch=%llu actual_distinct=%u overflow=%llu",
		        window, s, NsVmSelectorCensus::name(s),
		        (unsigned long long)t->land[s].checked,
		        (unsigned long long)t->land[s].match,
		        (unsigned long long)t->land[s].mismatch,
		        t->land[s].actual.n,
		        (unsigned long long)t->land[s].actual.overflow);
		for (unsigned i = 0; i < t->land[s].actual.n; ++i)
			fprintf(stderr, " %08x:%llu", t->land[s].actual.v[i],
			        (unsigned long long)t->land[s].actual.c[i]);
		fprintf(stderr, "\n");
		funlockfile(stderr);
	}
	for (unsigned s = 0; s < (unsigned)NS_TRAIL_SEL_SLOTS; ++s) {
		if (!t->caller[s].n) continue;
		flockfile(stderr);
		fprintf(stderr, "[VM-TRAIL] %s CALLER sel=%2u %-24s distinct=%u overflow=%llu",
		        window, s, NsVmSelectorCensus::name(s), t->caller[s].n,
		        (unsigned long long)t->caller[s].overflow);
		for (unsigned i = 0; i < t->caller[s].n; ++i)
			fprintf(stderr, " %08x:%llu", t->caller[s].v[i],
			        (unsigned long long)t->caller[s].c[i]);
		fprintf(stderr, "\n");
		funlockfile(stderr);
	}
	for (unsigned p = 0; p < t->pred_n; ++p) {
		struct NsTrailPred *pr = &t->pred[p];
		unsigned used = 0;
		for (unsigned s = 0; s < (unsigned)NS_TRAIL_SLOTS; ++s)
			used += pr->occ[s].used ? 1u : 0u;
		fprintf(stderr,
		        "[VM-TRAIL] %s PRED sel=%u %s a0=%s%08x seen=%llu retained=%u/%u\n",
		        window, pr->sel, NsVmSelectorCensus::name(pr->sel),
		        pr->a0_any ? "* " : "", pr->a0_any ? 0u : pr->a0,
		        (unsigned long long)pr->seen, used, (unsigned)NS_TRAIL_SLOTS);
		for (unsigned s = 0; s < (unsigned)NS_TRAIL_SLOTS; ++s) {
			struct NsTrailOcc *o = &pr->occ[s];
			if (!o->used) continue;
			flockfile(stderr);
			fprintf(stderr,
			        "[VM-TRAIL] %s OCC[%u] sel=%u a0=%08x ans=%08x call=%llu "
			        "ms=%llu caller=%08x stub=%08x depth=%u%s trail=",
			        window, s, o->sel, o->a0, o->ans,
			        (unsigned long long)o->call, (unsigned long long)o->ms,
			        o->caller, o->stub, o->n, o->truncated ? " TRUNCATED" : "");
			const unsigned lim = o->n < s_vm_trail_print ? o->n : s_vm_trail_print;
			for (unsigned i = 0; i < lim; ++i) {
				if (o->rep[i] > 1) fprintf(stderr, " %08xx%u", o->pc[i], o->rep[i]);
				else fprintf(stderr, " %08x", o->pc[i]);
			}
			if (lim < o->n) fprintf(stderr, " ...+%u", o->n - lim);
			fprintf(stderr, "\n");
			funlockfile(stderr);
		}
		/* The finding itself, computed rather than left to a reader counting
		 * hex columns: every retained occurrence against the first. */
		for (unsigned s = 1; s < (unsigned)NS_TRAIL_SLOTS; ++s) {
			if (!pr->occ[s].used || !pr->occ[0].used) continue;
			const int d = ns_trail_first_diff(&pr->occ[0], &pr->occ[s]);
			flockfile(stderr);
			fprintf(stderr,
			        "[VM-TRAIL] %s DIFF sel=%u a0=%s%08x occ0(call=%llu)_vs_occ%u"
			        "(call=%llu)=%s%d%s",
			        window, pr->sel, pr->a0_any ? "* " : "",
			        pr->a0_any ? 0u : pr->a0,
			        (unsigned long long)pr->occ[0].call, s,
			        (unsigned long long)pr->occ[s].call,
			        d < 0 ? "IDENTICAL" : "FIRST-DIFF-AT-INDEX ", d < 0 ? 0 : d,
			        d < 0 && (pr->occ[0].truncated || pr->occ[s].truncated)
			                ? " (AS FAR AS RETAINED: a trail was TRUNCATED, so "
			                  "this is NOT `identical`)" : "");
			/* The window around the divergence IS the finding, so it is printed
			 * on the same line as the index and never subject to the print cap:
			 * a reader must be able to name the branch without re-running. */
			if (d >= 0) {
				const unsigned lo = (unsigned)d >= 3u ? (unsigned)d - 3u : 0u;
				for (unsigned w = 0; w < 2u; ++w) {
					const struct NsTrailOcc *o = w ? &pr->occ[s] : &pr->occ[0];
					fprintf(stderr, " | occ%u[%u..]:", w ? s : 0u, lo);
					for (unsigned i = lo; i < lo + 10u && i < o->n; ++i)
						fprintf(stderr, "%s %08xx%u", i == (unsigned)d ? " >>" : "",
						        o->pc[i], o->rep[i]);
				}
			}
			fprintf(stderr, "\n");
			funlockfile(stderr);
		}
	}
}

static void ns_vm_selector_census_summary(void)
{
	if (s_vm_sel_census_state != 1) return;
	uint32_t armed_pc = 0;
	uint64_t epi = 0, ins = 0, single = 0;
	int brk = -1;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	brk = ppc_jit_aarch64_chain_break_probe((uint32_t)NS_VM_SELECTOR_BRIDGE_PC,
	        &armed_pc, &epi, &ins, &single);
#endif
	fprintf(stderr,
	        "[VM-SEL-CENSUS] CHAIN-BREAK probe=%s armed_pc=%08x epilogues=%llu "
	        "insertions=%llu single_blocks=%llu\n",
	        brk < 0 ? "UNAVAILABLE(no-a64-jit)" : (brk ? "AT-BRIDGE" : "ELSEWHERE"),
	        armed_pc, (unsigned long long)epi, (unsigned long long)ins,
	        (unsigned long long)single);
	fprintf(stderr,
	        "[VM-SEL-CENSUS] WINDOW-SPLIT at [NW-VM-SHADOW] INSTALLED "
	        "(shadow_active=%u at exit). The legacy-JIT lane that hosts this "
	        "observer stops compiling at that boundary, so a POST-publish zero is "
	        "only readable next to the POST-publish witness.\n",
	        ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u);
	/* Each window ENDS somewhere, and the silence is measured against that end,
	 * not against the run: the PRE window ends when the shadow publishes (after
	 * which its lane stops compiling and CANNOT see a later call), the POST
	 * window ends here.  Charging PRE silence to the whole run would report a
	 * two-minute "silence" that is really the observer's own boundary. */
	const uint64_t t_exit = ns_vm_sel_census_now_ms();
	const bool published = s_vm_sel_publish_seen != 0;
	const uint64_t pre_end = published ? s_vm_sel_publish_ms : t_exit;
	fprintf(stderr,
	        "[VM-SEL-CENSUS] CLOCK-BASE t0=census arm, monotonic ms, ONE BOOT ONLY "
	        "(not comparable across engines or runs). summary_at_ms=%llu "
	        "shadow_publish_ms=%s%llu\n",
	        (unsigned long long)t_exit, published ? "" : "NEVER-OBSERVED:",
	        (unsigned long long)(published ? s_vm_sel_publish_ms : 0u));
	/* witnessed() BEFORE hit(): Measure refuses to render the duration unless the
	 * witness is non-zero, and the duration is the thing that must not print
	 * without it. */
	if (s_vm_sel_census.fe06_seen) {
		const uint64_t w = s_vm_sel_census_measure.witness_count();
		s_vm_sel_silence.witnessed(w >= s_vm_sel_witness_at_last
		                           ? w - s_vm_sel_witness_at_last : 0u);
		if (pre_end > s_vm_sel_census.last_fe06_ms)
			s_vm_sel_silence.hit(pre_end - s_vm_sel_census.last_fe06_ms);
	}
	if (s_vm_sel_census_post.fe06_seen) {
		const uint64_t w = s_vm_sel_census_measure_post.witness_count();
		s_vm_sel_silence_post.witnessed(w >= s_vm_sel_witness_at_last_post
		                                ? w - s_vm_sel_witness_at_last_post : 0u);
		if (t_exit > s_vm_sel_census_post.last_fe06_ms)
			s_vm_sel_silence_post.hit(t_exit - s_vm_sel_census_post.last_fe06_ms);
	}
	ns_vm_selector_census_window("PRE", s_vm_sel_census, s_vm_sel_census_measure,
	        s_vm_sel_census_return_hits, brk == 1, s_vm_sel_silence, pre_end,
	        published ? "[NW-VM-SHADOW] publish" : "census summary (never published)");
	ns_vm_phase_report("PRE", s_vm_sel_census,
	        s_vm_sel_census_measure.witness_count() != 0, 0u,
	        "census arm", pre_end);
	ns_vm_walk_report("PRE", s_vm_walk_pre,
	        s_vm_sel_census_measure.witness_count() != 0);
	ns_vm_ret_report("PRE", &s_vm_ret_pre,
	        s_vm_sel_census_measure.witness_count() != 0, s_vm_sel_census.fe06_calls);
	ns_vm_trail_report("PRE", &s_vm_trail_pre,
	        s_vm_sel_census_measure.witness_count() != 0);
	ns_vm_selector_census_window("POST", s_vm_sel_census_post,
	        s_vm_sel_census_measure_post, s_vm_sel_census_return_hits_post,
	        brk == 1, s_vm_sel_silence_post, t_exit, "census summary");
	ns_vm_phase_report("POST", s_vm_sel_census_post,
	        s_vm_sel_census_measure_post.witness_count() != 0,
	        s_vm_sel_publish_work,
	        published ? "[NW-VM-SHADOW] publish landmark" : "census arm (never published)",
	        t_exit);
	ns_vm_walk_report("POST", s_vm_walk_post,
	        s_vm_sel_census_measure_post.witness_count() != 0);
	ns_vm_ret_report("POST", &s_vm_ret_post,
	        s_vm_sel_census_measure_post.witness_count() != 0,
	        s_vm_sel_census_post.fe06_calls);
	ns_vm_trail_report("POST", &s_vm_trail_post,
	        s_vm_sel_census_measure_post.witness_count() != 0);
}

/* #1621 Option 1 (ppc-execute.cpp, ns_memretry_token.h): token state and arena hooks. */
#include "ns_memretry_token.h"
extern "C" NsMrtToken ns_mrt_token;
extern "C" uint8_t ns_mrt_track_flag;
extern "C" void ns_mrt_arena_resume(uint32_t pc);
extern "C" void ns_mrt_vec_dispatch(const powerpc_registers *r);

/* #1620 T8: NS_FATAL_EXIT_DUMPS entry point (ppc-execute.cpp). The summary is
 * registered with atexit, which an abort() skips; this lets the FATAL path run
 * it once, explicitly. Self-gated inside the summary on the census being armed. */
extern "C" void ns_vm_selector_census_fatal_dump(void)
{
	ns_vm_selector_census_summary();
}

void ns_vm_selector_census_arm(void)
{
	if (__builtin_expect(s_vm_sel_census_state >= 0, true)) return;
	const char *e = getenv("NS_VM_SELECTOR_CENSUS");
	s_vm_sel_census_state = (e && *e && *e != '0') ? 1 : 0;
	if (!s_vm_sel_census_state) {
		/* Resolve requested dependents even with no census: their UNARMABLE
		 * receipts distinguish a missing prerequisite from an empty measurement.
		 * Keep the enabled path below, after its clock/bridge setup, unchanged. */
		ns_vm_walk_arm();
		ns_vm_ret_arm();
		ns_vm_trail_arm();
	ns_ui_auth_arm();
		s_dr_arena_hook_armed = (s_ui_auth_state == 1);   /* #2235: UI-AUTH alone */
		return;
	}
	s_vm_sel_census.clear();
	s_vm_sel_census_post.clear();
	{
		/* Zero the census clock HERE, so every ms in the output is measured from
		 * a moment this receipt names, not from an unstated process start. */
		struct timespec ts;
		if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
			s_vm_sel_census_t0_ns = (uint64_t)ts.tv_sec * 1000000000ull +
			                        (uint64_t)ts.tv_nsec;
	}
	uint32_t armed_pc = 0;
	uint64_t epi = 0, ins = 0, single = 0;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	s_vm_sel_census_break = ppc_jit_aarch64_chain_break_probe(
	        (uint32_t)NS_VM_SELECTOR_BRIDGE_PC, &armed_pc, &epi, &ins, &single);
#endif
	s_vm_sel_census_break_pc = armed_pc;
	/* The ARMED receipt names WHAT IS ACTUALLY ARMED -- the chain-break state is
	 * read back from the JIT, not restated from this function's own request. */
	fprintf(stderr,
	        "[VM-SEL-CENSUS] ARMED bridge=%08x selector_reg=r8 (68k D0, read BEFORE "
	        "`mr r3,r8` at %08x -- r3 is NOT the selector at the observed PC) "
	        "args=r9/r16/r17 (68k D1/A0/A1) trap_split=cr7un(CR bit31): set=$FE06 "
	        "clear=$FE0A lane=legacy-jit block-entry (ungated) unit=one bridge "
	        "EXECUTION, a true count not a sample  chain_break=%s armed_pc=%08x\n",
	        (unsigned)NS_VM_SELECTOR_BRIDGE_PC, (unsigned)(NS_VM_SELECTOR_BRIDGE_PC + 4u),
	        s_vm_sel_census_break < 0 ? "UNAVAILABLE(no-a64-jit)"
	                : (s_vm_sel_census_break ? "AT-BRIDGE" : "NOT-AT-BRIDGE"),
	        armed_pc);
	fprintf(stderr,
	        "[VM-SEL-CENSUS] CLOCK ARMED t0=now (monotonic ms) sampled ONLY at bridge "
	        "arrivals and every %u arena block entries; silence reported live at "
	        "5/10/20/40/80/160 s of quiet, each line carrying the witness since the "
	        "last call so an UNMEASURABLE window cannot read as a stop\n",
	        (unsigned)(NS_VM_SEL_SILENCE_TICK_MASK + 1u));
	if (s_vm_sel_census_break == 0)
		fprintf(stderr,
		        "[VM-SEL-CENSUS] WARNING the chain break is not at the bridge; this "
		        "run will publish an UNDER-BOUND, not a call count\n");
	atexit(ns_vm_selector_census_summary);
	/* AFTER the census has resolved its own state: both helpers refuse when the
	 * census is off, and that test must not run against an unresolved -1. */
	ns_vm_walk_arm();
	ns_vm_ret_arm();
	ns_vm_trail_arm();
	ns_ui_auth_arm();
	s_dr_arena_hook_armed = 1;
}

void ns_vm_selector_census_observe(powerpc_registers *r, uint32_t bpc)
{
	if (__builtin_expect(!s_dr_arena_hook_armed, true)) return;
	if (s_vm_sel_census_state != 1) {
		/* #2235: UI-AUTH armed without the census.  Same arena band and call as the
		 * census path below; nothing else runs, so the census's own counters and
		 * dependents stay exactly as unarmed as before.  No chain break is armed in
		 * this regime, so fewer block entries reach here than with the census on. */
		if (bpc >= 0x68000000u && bpc < 0x68100000u) ns_ui_auth_observe(r);
		return;
	}
	/* Witness FIRST and unconditionally for the arena band, so the liveness fact
	 * is recorded even on a run where the bridge is never reached. */
	const bool published = ns_m18_vm_shadow_active_flag != 0;
	if (bpc >= 0x68000000u && bpc < 0x68100000u) {
		if(s_ui_auth_state==1)ns_ui_auth_observe(r);
		/* #1300 NS_VM_POSTRET_TRAIL: the ONE thing this ~1e9-entry path pays for
		 * the trail is a null test on an idle pointer.  A trail is open only for
		 * the handful of arena blocks between a bridge return and the first 68k
		 * PC off the stub (checking mode) or the retained depth (armed mode). */
		if (__builtin_expect(s_vm_trail_cur != NULL, false))
			ns_vm_trail_step((uint32_t)r->gpr[24]);
		if (published) s_vm_sel_census_measure_post.witnessed();
		else           s_vm_sel_census_measure.witnessed();
		/* The publish landmark, on the census clock: the first arena block entry
		 * this site sees with the flag already set.  Timestamping it here rather
		 * than quoting [NW-VM-SHADOW] from the log keeps the landmark and the
		 * stop on ONE clock, which is what makes "before/after" legible. */
		if (__builtin_expect(published && !s_vm_sel_publish_seen, false)) {
			s_vm_sel_publish_seen = 1;
			s_vm_sel_publish_ms = ns_vm_sel_census_now_ms();
			s_vm_sel_publish_work = s_vm_sel_census_measure_post.witness_count();
			s_vm_sel_silence_idx = 0;
			fprintf(stderr,
			        "[VM-SEL-CENSUS] LANDMARK shadow_published_by_ms=%llu (first arena "
			        "block entry seen with the flag set -- an upper bound on the publish, "
			        "not the publish instant)\n",
			        (unsigned long long)s_vm_sel_publish_ms);
		}
		/* Masked so the clock is read ~1e3 times a boot instead of ~1e9. */
		if (__builtin_expect((++s_vm_sel_census_ticks &
		                      (uint64_t)NS_VM_SEL_SILENCE_TICK_MASK) == 0, false))
			ns_vm_selector_census_silence_check(published);
	}
	if (bpc == (uint32_t)NS_VM_SELECTOR_RETURN_PC) {
		if (published) s_vm_sel_census_return_hits_post++;
		else           s_vm_sel_census_return_hits++;
		/* #1300 NS_VM_RET_TRACE: r3 HERE is the selector's answer -- this block
		 * has not executed yet, and its next instruction (`mr r8,r3`) is what
		 * hands the value to 68k D0. The CURRENT publication window owns this
		 * return. A call crossing publication remains unpaired in PRE and is
		 * an orphan in POST; pairing receipts expose that boundary loss (see
		 * I1300-RESIDENCY-ANSWER), rather than attributing it to a POST call. */
		if (__builtin_expect(s_vm_ret_state == 1, false))
			ns_vm_ret_return(published ? &s_vm_ret_post : &s_vm_ret_pre,
			                 (uint32_t)r->gpr[3]);
		/* #1300 NS_VM_POSTRET_TRAIL: the same r3, at the same PC, opens the
		 * trail.  It deliberately reuses THIS site rather than adding a second
		 * observer at the same address: two hooks at one PC would let the answer
		 * and the trajectory it belongs to be filed against different calls. */
		if (__builtin_expect(s_vm_trail_state == 1 && s_vm_trail_cur != NULL,
		                     false))
			ns_trail_return(s_vm_trail_cur, (uint32_t)r->gpr[3]);
		return;
	}
	if (__builtin_expect(bpc != (uint32_t)NS_VM_SELECTOR_BRIDGE_PC, true)) return;
	const uint32_t sel = (uint32_t)r->gpr[8];
	const bool fe06 = (r->cr.get() & 1u) != 0u;
	const uint64_t now_ms = ns_vm_sel_census_now_ms();
	NsVmSelectorCensus &t = published ? s_vm_sel_census_post : s_vm_sel_census;
	/* Read BEFORE record(), which is what makes it "first". */
	const bool first_of_sel = fe06 && sel < (uint32_t)NS_VM_SELECTOR_SLOTS &&
	        !t.rows[sel].seen;
	if (published) s_vm_sel_census_measure_post.hit();
	else           s_vm_sel_census_measure.hit();
	/* #1608 phase clock.  This read is on the BRIDGE path (~3.7e5 arrivals per
	 * boot), never on the witness path (~1e9), and the counter it reads was
	 * incremented a few lines above in this same call -- so it is a hot line in
	 * cache, not new work.  Deliberately bounded here: the reason this project
	 * has a phase receipt at all is that a wall-clock cutoff is not a fair
	 * cutoff across host load, and an instrument that itself changed the guest
	 * rate would reintroduce exactly the confound it exists to remove (#1351). */
	const uint64_t work = published ? s_vm_sel_census_measure_post.witness_count()
	                                : s_vm_sel_census_measure.witness_count();
	t.record(sel, (uint32_t)r->gpr[9], (uint32_t)r->gpr[16], (uint32_t)r->gpr[17],
	        fe06, now_ms, (uint32_t)r->gpr[24], work);
	if (__builtin_expect(fe06 && s_vm_ret_state == 1, false)) {
		/* The decode receipt runs on the FIRST arrival rather than at arm time:
		 * at arm time the arena image is not yet executing and the four words
		 * would read as whatever backs that address before the DR is up. */
		ns_vm_ret_decode_bridge();
		ns_vm_ret_arrival(published ? &s_vm_ret_post : &s_vm_ret_pre, sel,
		                  (uint32_t)r->gpr[16], now_ms);
	}
	if (__builtin_expect(fe06 && s_vm_trail_state == 1, false)) {
		const uint32_t a7 = (uint32_t)r->gpr[1];
		uint32_t caller = 0;
		const int ok = ns_vm_trail_read_a7(a7, &caller);
		/* One-shot receipt of the raw registers the caller attribution is built
		 * from, printed on the FIRST arrival rather than at arm time (at arm
		 * time the arena is not executing and A7 is whatever preceded the DR).
		 * A reader can check the claim against the log without trusting this
		 * file, and the RTS-CHECK line at exit adjudicates it over every call. */
		if (__builtin_expect(!s_vm_trail_a7_shown, false)) {
			s_vm_trail_a7_shown = 1;
			fprintf(stderr,
			        "[VM-TRAIL] A7 PROBE sel=%u r1=%08x r24=%08x [r1]=%08x "
			        "readable=%d ram=[%08x..%08x) -- r1 is claimed as 68k A7 by "
			        "DIAGNOSTICS.md; [r1] is the return address this observer "
			        "will PREDICT the `rts` lands on, and RTS-CHECK at exit says "
			        "whether it did\n",
			        sel, a7, (uint32_t)r->gpr[24], ok ? caller : 0u, ok,
			        (unsigned)RAMBase, (unsigned)(RAMBase + RAMSize));
		}
		s_vm_trail_cur = published ? &s_vm_trail_post : &s_vm_trail_pre;
		ns_trail_arrival(s_vm_trail_cur, sel, (uint32_t)r->gpr[16],
		                 (uint32_t)r->gpr[24], caller, ok,
		                 published ? s_vm_sel_census_post.fe06_calls
		                           : s_vm_sel_census.fe06_calls, now_ms);
	}
	if (fe06 && s_vm_walk_state == 1) {
		/* EVERY $FE06 arrival is offered to EVERY tracker, including arrivals of
		 * other selectors: a tracker counts those as `foreign` inside the run it
		 * is building, which is what says whether a walk was exclusive or
		 * interleaved with page-moving work. */
		struct NsVmWalkTrace *wt = published ? s_vm_walk_post : s_vm_walk_pre;
		for (unsigned i = 0; i < s_vm_walk_n; ++i)
			ns_vm_walk_record(&wt[i], sel, (uint32_t)r->gpr[9], (uint32_t)r->gpr[16],
			                  now_ms, (uint32_t)r->gpr[24]);
	}
	if (fe06) {
		/* Snapshot the witness at every call, so the difference at summary is
		 * "since the LAST call" without keeping a history. */
		if (published) s_vm_sel_witness_at_last_post =
		        s_vm_sel_census_measure_post.witness_count();
		else           s_vm_sel_witness_at_last =
		        s_vm_sel_census_measure.witness_count();
		s_vm_sel_silence_idx = 0;   /* quiet is measured from the newest call */
		/* One line per selector per window (<= 64 lines).  Mirrors the oracle
		 * plugin's FIRST-ISSUE line (#1346): an ordering fact must survive a run
		 * that is SIGTERM'd before it reaches the atexit summary. */
		if (__builtin_expect(first_of_sel, false))
			fprintf(stderr,
			        "[VM-SEL-CENSUS] FIRST %s sel=%2u %-24s ms=%llu call=%llu "
			        "work=%llu d1=%08x a0=%08x a1=%08x r24=%08x\n",
			        published ? "POST" : "PRE", sel,
			        NsVmSelectorCensus::name(sel), (unsigned long long)now_ms,
			        (unsigned long long)t.fe06_calls, (unsigned long long)work,
			        (uint32_t)r->gpr[9],
			        (uint32_t)r->gpr[16], (uint32_t)r->gpr[17], (uint32_t)r->gpr[24]);
	}
}

/* ---------------------------------------------------------------------------
 * #1300 -- NS_IJIT_FAULT_CLOCK: a timestamp on the `[GUEST-IJIT] ...
 * ArchitecturalFaultAtEntry` line, ON THE CENSUS CLOCK.  Default-OFF,
 * read-only, byte-identical behaviour when unset.
 *
 * WHY.  PR #1352 put our `$FE06` stream on a clock (last call at
 * t = 19.4/24.9/20.8 s, terminal) and named the one thing it could not order
 * against it: the entry-fault spin at `pc=5058ffc8`, ~580x/run to SIGTERM, is
 * the only recurring guest output through the following two minutes -- and it
 * carries NO timestamp, so its first occurrence brackets only to 9.8-24.4 s
 * from its position between two census lines.  Spin-first means the guest was
 * already stuck and the VM stop is a consequence; stop-first means the VM
 * engine gave up and the spin is downstream.  Ordering them needs both events
 * on ONE clock inside ONE boot.
 *
 * WHICH CLOCK, and why not a new one.  `ns_vm_sel_census_now_ms()` above is
 * already the clock every `[VM-SEL-CENSUS]` ms is on, and it is a file-static
 * in this same translation unit.  A second origin here would produce two
 * numbers that LOOK comparable and are not -- the same shape as the
 * cross-engine arithmetic this campaign has banned.  So this instrument does
 * not own a clock: it REFUSES TO ARM unless the census has already zeroed one
 * (`s_vm_sel_census_t0_ns != 0`, set in `ns_vm_selector_census_arm()`, which
 * runs immediately before this arm at execute_depth == 1).  Unarmed census =>
 * `ns_vm_sel_census_now_ms()` returns a constant 0, which would render as a
 * plausible-looking "t_ms=0" on every line.  UNARMABLE with a reason is the
 * only honest alternative.
 *
 * GRANULARITY / DOMAIN.  One `hit()` is one execution of the
 * `GuestInstructionJitLiveEntryStatus::FaultAtEntry` branch in
 * `do_instruction_jit` -- a true count of that branch, not a sample, and NOT a
 * count of guest instructions or of faults in any other lane.  The witness is
 * dispatches of that same loop.  The fault branch sits on the
 * `!ijit_cache_hit` slow path, so a fault short-circuited by the translation
 * cache (NS_IJIT_CACHE, unset on this arm) would be invisible to both.
 *
 * THE ZERO THIS EXISTS TO QUALIFY.  "No fault had happened yet at time T" is a
 * zero, and the two readings of it -- the guest was not yet spinning, versus
 * this lane was not yet running -- produce the identical absence.  So the
 * witness is in-band (same loop, same lane, same address space) and it is
 * PRINTED PERIODICALLY WITH THE CLOCK (`NOFAULT-YET` lines), not merely
 * totalled at exit: a total proves the lane ran at some point in the boot,
 * which is exactly the wrong-window witness that has now certified two wrong
 * zeros in this campaign.
 * ------------------------------------------------------------------------- */
static int s_ijit_fc_state = -1;        /* -1 unresolved, 0 not requested, 1 armed */
static uint64_t s_ijit_fc_dispatches = 0;      /* in-band witness, raw */
static uint64_t s_ijit_fc_first_dispatch_ms = 0;
uint8_t  s_ijit_fc_first_dispatch_seen = 0;
static uint64_t s_ijit_fc_last_sample_ms = 0;  /* clock at the newest heartbeat sample */
static uint64_t s_ijit_fc_next_report_ms = 0;
static uint64_t s_ijit_fc_heartbeats = 0;
static uint64_t s_ijit_fc_nofault_heartbeats = 0;
static uint64_t s_ijit_fc_last_nofault_ms = 0; /* newest heartbeat printed with 0 faults */
/* Raw fault tally, printed ONLY on lines that also carry the in-band witness
 * (`dispatches=`) from the same instant -- never on its own.  The authoritative
 * rendering is the Measure at exit, which physically cannot print a count
 * without its witness. */
static uint64_t s_ijit_fc_faults_raw = 0;
static uint64_t s_ijit_fc_first_fault_ms = 0;
static uint64_t s_ijit_fc_last_fault_ms = 0;
static uint32_t s_ijit_fc_first_fault_pc = 0;
static uint64_t s_ijit_fc_first_fault_dispatch = 0;
static uint32_t s_ijit_fc_distinct_pcs = 0;    /* bounded distinct-PC set, below */
enum { NS_IJIT_FC_PC_SLOTS = 8 };
static uint32_t s_ijit_fc_pc[NS_IJIT_FC_PC_SLOTS];
static uint64_t s_ijit_fc_pc_hits[NS_IJIT_FC_PC_SLOTS];
static uint64_t s_ijit_fc_pc_overflow = 0;
/* IN-BAND liveness witness: dispatches of the very loop that hosts the fault
 * branch.  A witness anywhere else would report success by being absent. */
static ns_instrument::Measure s_ijit_fc_measure(
	"NS_IJIT_FAULT_CLOCK",
	"executions of the IJIT entry-fault branch (TRUE COUNTS, not samples)",
	"do_instruction_jit dispatches observed by this same loop");
/* Heartbeat cadence.  The mask keeps clock_gettime off the per-dispatch path
 * (this loop can run hot); the ms cadence keeps the log bounded.  Both are
 * stated because they set the RESOLUTION of the ordering claim: a NOFAULT-YET
 * line can only appear once the lane has run a further 2^16 dispatches, so a
 * lane that is alive but nearly idle reports coarsely, and that is a limit of
 * the instrument, not a fact about the guest.
 *
 * 2^16 and NOT 2^6 (measured, and changed for this reason): at ~7e5
 * dispatches/s a 64-dispatch mask reads the clock ~1.6 MILLION times a boot --
 * about 5x the ~3.3e5 bridge-arrival clock reads that #1351/#1355 implicate in
 * an observer-perturbation shift of this very arm's guest branch behaviour.  At
 * 2^16 it is ~1.5e3 reads a boot, three orders of magnitude below that, and
 * still ~10 samples/s, finer than the 500 ms report cadence needs.  Both
 * settings were run: the ordering delta is unchanged (I1300-IJIT-FAULT-CLOCK.md
 * "the instrument's own weight"). */
enum { NS_IJIT_FC_TICK_MASK = 0xFFFFu };        /* sample the clock every 65536 dispatches */
enum { NS_IJIT_FC_REPORT_MS = 500u };           /* at most one heartbeat per 500 ms */

static void ns_ijit_fault_clock_summary(void)
{
	if (s_ijit_fc_state != 1) return;
	const uint64_t t_exit = ns_vm_sel_census_now_ms();
	char buf[512];
	s_ijit_fc_measure.render(buf, sizeof buf, "[IJIT-FAULT-CLOCK] FAULTS");
	fprintf(stderr, "%s\n", buf);
	fprintf(stderr,
	        "[IJIT-FAULT-CLOCK] SUMMARY t_exit_ms=%llu dispatches=%llu "
	        "first_dispatch_ms=%llu last_sample_ms=%llu heartbeats=%llu "
	        "nofault_heartbeats=%llu last_nofault_ms=%llu first_fault_ms=%llu "
	        "first_fault_pc=%08x first_fault_at_dispatch=%llu last_fault_ms=%llu "
	        "distinct_fault_pcs=%u pc_overflow=%llu tick_mask=%u\n",
	        (unsigned long long)t_exit, (unsigned long long)s_ijit_fc_dispatches,
	        (unsigned long long)s_ijit_fc_first_dispatch_ms,
	        (unsigned long long)s_ijit_fc_last_sample_ms,
	        (unsigned long long)s_ijit_fc_heartbeats,
	        (unsigned long long)s_ijit_fc_nofault_heartbeats,
	        (unsigned long long)s_ijit_fc_last_nofault_ms,
	        (unsigned long long)s_ijit_fc_first_fault_ms,
	        (unsigned)s_ijit_fc_first_fault_pc,
	        (unsigned long long)s_ijit_fc_first_fault_dispatch,
	        (unsigned long long)s_ijit_fc_last_fault_ms,
	        (unsigned)s_ijit_fc_distinct_pcs,
	        (unsigned long long)s_ijit_fc_pc_overflow,
	        (unsigned)(NS_IJIT_FC_TICK_MASK + 1u));
	for (unsigned i = 0; i < s_ijit_fc_distinct_pcs; ++i)
		fprintf(stderr, "[IJIT-FAULT-CLOCK] PC[%u] pc=%08x faults=%llu\n",
		        i, s_ijit_fc_pc[i], (unsigned long long)s_ijit_fc_pc_hits[i]);

	/* ---- the ORDER line -------------------------------------------------
	 * Both quantities are on ONE clock in ONE translation unit, so the
	 * comparison is done here rather than by a reader eyeballing two logs --
	 * and, more importantly, so its REFUSALS are structural.  Every condition
	 * below is a way the comparison could look meaningful and not be. */
	if (s_vm_sel_census_state != 1) {
		fprintf(stderr, "[IJIT-FAULT-CLOCK] ORDER UNRESOLVED reason=census-not-armed "
		        "(no $FE06 stop time exists on this clock in this run)\n");
		return;
	}
	if (!s_ijit_fc_measure.is_measurement()) {
		fprintf(stderr, "[IJIT-FAULT-CLOCK] ORDER UNRESOLVED reason=lane-witness-zero "
		        "(the do_instruction_jit loop never ran; a fault count from it is a "
		        "NON-MEASUREMENT, not a zero)\n");
		return;
	}
	if (!s_vm_sel_census_post.fe06_seen) {
		fprintf(stderr, "[IJIT-FAULT-CLOCK] ORDER UNRESOLVED reason=no-post-publish-fe06 "
		        "(nothing stopped that never started)\n");
		return;
	}
	if (!s_ijit_fc_first_fault_ms) {
		fprintf(stderr, "[IJIT-FAULT-CLOCK] ORDER UNRESOLVED reason=no-fault-observed "
		        "dispatches_witness=%llu last_nofault_ms=%llu (the lane ran and saw no "
		        "entry fault -- that is a finding about the run, not an ordering)\n",
		        (unsigned long long)s_ijit_fc_measure.witness_count(),
		        (unsigned long long)s_ijit_fc_last_nofault_ms);
		return;
	}
	const uint64_t L = s_vm_sel_census_post.last_fe06_ms;
	const uint64_t F1 = s_ijit_fc_first_fault_ms;
	const long long delta = (long long)F1 - (long long)L;
	/* The stop-first half carries a zero -- "no fault before L" -- and that zero
	 * is only a measurement if this lane was demonstrably running before L.  The
	 * witness for it is a heartbeat PRINTED at a t_ms < L, not a whole-run total. */
	const int lane_live_before_L =
		(s_ijit_fc_first_dispatch_seen && s_ijit_fc_first_dispatch_ms < L) ? 1 : 0;
	const int nofault_witness_before_L =
		(s_ijit_fc_nofault_heartbeats && s_ijit_fc_last_nofault_ms &&
		 s_ijit_fc_last_nofault_ms < L) ? 1 : 0;
	const char *verdict;
	if (delta < -1000)
		verdict = "SPIN-FIRST";
	else if (delta > 1000)
		verdict = lane_live_before_L
			? (nofault_witness_before_L ? "STOP-FIRST" : "STOP-FIRST-WEAK-WITNESS")
			: "LANE-LATE";
	else
		verdict = "STRADDLE";
	fprintf(stderr,
	        "[IJIT-FAULT-CLOCK] ORDER verdict=%s first_fault_ms=%llu "
	        "last_fe06_post_ms=%llu delta_ms=%lld lane_first_dispatch_ms=%llu "
	        "lane_live_before_stop=%d nofault_heartbeat_before_stop=%d "
	        "last_nofault_ms=%llu (one host-monotonic clock, one boot; ORDERING "
	        "ONLY -- this says nothing about cause)\n",
	        verdict, (unsigned long long)F1, (unsigned long long)L, delta,
	        (unsigned long long)s_ijit_fc_first_dispatch_ms,
	        lane_live_before_L, nofault_witness_before_L,
	        (unsigned long long)s_ijit_fc_last_nofault_ms);
}

void ns_ijit_fault_clock_arm(void)
{
	if (__builtin_expect(s_ijit_fc_state >= 0, true)) return;
	const char *e = getenv("NS_IJIT_FAULT_CLOCK");
	if (!(e && *e && *e != '0')) { s_ijit_fc_state = 0; return; }
	/* The precondition is the CLOCK, not the census's counts: without a zeroed
	 * origin every t_ms here would print 0 and read as "at the very start of the
	 * boot".  Refuse loudly instead. */
	if (!s_vm_sel_census_t0_ns) {
		s_ijit_fc_state = 0;
		fprintf(stderr,
		        "[IJIT-FAULT-CLOCK] UNARMABLE reason=no-shared-clock -- this "
		        "instrument deliberately owns no clock; it reads the census clock so "
		        "its t_ms is directly comparable to [VM-SEL-CENSUS] ms in the same "
		        "boot. Set NS_VM_SELECTOR_CENSUS=1 as well. NOTHING was measured.\n");
		return;
	}
	s_ijit_fc_state = 1;
	memset(s_ijit_fc_pc, 0, sizeof s_ijit_fc_pc);
	memset(s_ijit_fc_pc_hits, 0, sizeof s_ijit_fc_pc_hits);
	fprintf(stderr,
	        "[IJIT-FAULT-CLOCK] ARMED site=do_instruction_jit FaultAtEntry branch "
	        "lane=postpublish-ijit clock=SHARED-WITH-NS_VM_SELECTOR_CENSUS "
	        "(origin = the census arm, this arm reads ms=%llu on it -- so every ms "
	        "below is directly comparable to [VM-SEL-CENSUS] ms in THIS boot, and to "
	        "no other clock) "
	        "unit=one execution of the entry-fault branch, a true count not a sample "
	        "witness=do_instruction_jit dispatches at the same loop "
	        "heartbeat=every %u dispatches, at most one line per %u ms\n",
	        (unsigned long long)ns_vm_sel_census_now_ms(),
	        (unsigned)(NS_IJIT_FC_TICK_MASK + 1u), (unsigned)NS_IJIT_FC_REPORT_MS);
	atexit(ns_ijit_fault_clock_summary);
}

/* Hosted at the top of the do_instruction_jit dispatch loop: the in-band
 * witness, and the heartbeat that makes "no fault yet at time T" a measurement
 * rather than an absence. */
void ns_ijit_fault_clock_dispatch(void)
{
	if (__builtin_expect(s_ijit_fc_state != 1, true)) return;
	s_ijit_fc_measure.witnessed();
	++s_ijit_fc_dispatches;
	if (__builtin_expect(!s_ijit_fc_first_dispatch_seen, false)) {
		s_ijit_fc_first_dispatch_seen = 1;
		s_ijit_fc_first_dispatch_ms = ns_vm_sel_census_now_ms();
		s_ijit_fc_last_sample_ms = s_ijit_fc_first_dispatch_ms;
		fprintf(stderr,
		        "[IJIT-FAULT-CLOCK] LANE-FIRST-DISPATCH ms=%llu (before this instant "
		        "this instrument could not have seen a fault, whatever the guest was "
		        "doing)\n",
		        (unsigned long long)s_ijit_fc_first_dispatch_ms);
		return;
	}
	if (__builtin_expect((s_ijit_fc_dispatches & (uint64_t)NS_IJIT_FC_TICK_MASK) != 0,
	                     true))
		return;
	const uint64_t now = ns_vm_sel_census_now_ms();
	s_ijit_fc_last_sample_ms = now;
	if (now < s_ijit_fc_next_report_ms) return;
	s_ijit_fc_next_report_ms = now + (uint64_t)NS_IJIT_FC_REPORT_MS;
	s_ijit_fc_heartbeats++;
	if (!s_ijit_fc_first_fault_ms) {
		s_ijit_fc_nofault_heartbeats++;
		s_ijit_fc_last_nofault_ms = now;
	}
	fprintf(stderr,
	        "[IJIT-FAULT-CLOCK] %s t_ms=%llu dispatches=%llu faults_so_far=%llu\n",
	        s_ijit_fc_first_fault_ms ? "ALIVE" : "NOFAULT-YET",
	        (unsigned long long)now, (unsigned long long)s_ijit_fc_dispatches,
	        (unsigned long long)s_ijit_fc_faults_raw);
}

/* Hosted in the FaultAtEntry branch itself, beside the existing (ungated,
 * unchanged) `[GUEST-IJIT]` line -- that line is parsed by existing tooling and
 * is deliberately left alone. */
void ns_ijit_fault_clock_fault(uint32_t fault_pc)
{
	if (__builtin_expect(s_ijit_fc_state != 1, true)) return;
	s_ijit_fc_measure.hit();
	s_ijit_fc_faults_raw++;
	const uint64_t now = ns_vm_sel_census_now_ms();
	unsigned slot = 0;
	for (; slot < s_ijit_fc_distinct_pcs; ++slot)
		if (s_ijit_fc_pc[slot] == fault_pc) break;
	if (slot == s_ijit_fc_distinct_pcs) {
		if (s_ijit_fc_distinct_pcs < (unsigned)NS_IJIT_FC_PC_SLOTS) {
			s_ijit_fc_pc[slot] = fault_pc;
			s_ijit_fc_distinct_pcs++;
		} else {
			s_ijit_fc_pc_overflow++;
			slot = (unsigned)NS_IJIT_FC_PC_SLOTS;   /* not recorded per-PC */
		}
	}
	if (slot < (unsigned)NS_IJIT_FC_PC_SLOTS) s_ijit_fc_pc_hits[slot]++;
	if (!s_ijit_fc_first_fault_ms) {
		s_ijit_fc_first_fault_ms = now;
		s_ijit_fc_first_fault_pc = fault_pc;
		s_ijit_fc_first_fault_dispatch = s_ijit_fc_dispatches;
		fprintf(stderr,
		        "[IJIT-FAULT-CLOCK] FIRST-FAULT ms=%llu pc=%08x at_dispatch=%llu "
		        "lane_first_dispatch_ms=%llu\n",
		        (unsigned long long)now, (unsigned)fault_pc,
		        (unsigned long long)s_ijit_fc_dispatches,
		        (unsigned long long)s_ijit_fc_first_dispatch_ms);
	}
	s_ijit_fc_last_fault_ms = now;
	fprintf(stderr, "[IJIT-FAULT-CLOCK] FAULT ms=%llu pc=%08x dispatch=%llu\n",
	        (unsigned long long)now, (unsigned)fault_pc,
	        (unsigned long long)s_ijit_fc_dispatches);
}

// ---------------------------------------------------------------------------
// NS_M18_TRACE_68K — Lane B 68k-RAM control-flow tracer (default-OFF).
//
// WHY: every PPC instrument is structurally blind to 68k-RAM control flow.
// NS_M18_DECODE_TRACE keys on PPC block-entry PCs; the NS_DR_R24_RING dedups
// short loops so the LAST-reached PC drowns; NS_PROBE_68K reports only at a
// single armed 68k PC. The open core of #101 is "where in HEAVY's 68k System
// startup does control diverge before reaching the early-System core-lib
// preconnect?" — a 68k-RAM question. This logs the 68k execution WINDOW (last
// N genuine 68k PCs) so the last-reached PC before the 0x68067ed4 park is
// recoverable from the atexit/crash dump, plus optional poll-based store
// detection on a small NR-root-candidate watch list.
//
// ROBUSTNESS — the NK-resume crash fix (core deliverable): this DR-dispatch
// hook fires not only on genuine 68k fetches but also when the nanokernel
// RESUMES a non-DR PPC context. On those resumes r24 is a STALE register, not
// a valid 68k PC. The memory-deref'ing 68k probes (NS_M18_PROBE68K_MEM,
// NS_M18_SNAP68K, and the NS_PROBE_68K register probe) USED to treat r24 as live
// and deref/dump on a stale r24, faulting (SIGSEGV/SIGBUS) on an NK-resume — the
// reproduced EXIT=139. They are now all gated on ns_dr_r24_live(bpc) (the same
// in-arena discriminator this tracer uses), so a stale-r24 excursion is a no-op
// for them too. This tracer remains defensive two ways regardless:
//   (1) it stores ONLY SCALARS (r24,bpc) in its ring — it NEVER deref's the
//       instruction stream at r24, so no r24-driven fault is possible;
//   (2) "this is a genuine 68k fetch" is gated on bpc lying in the DR
//       emulator-code arena [0x68060000,0x68070000) (LA_EmulatorCode in
//       docs/newworld-boot/ADDRESS-CODEX.md) — the SAME in-arena discriminator
//       reach_latch_record() uses (REACH_ARENA_LO/HI). NK-resume excursions
//       (bpc outside the arena) are skipped entirely: not ringed, no watch read.
//   Watch reads are at FIXED addresses bounds-checked to [RAMBase,RAMBase+
//   RAMSize); an out-of-range watch address is refused at parse time and never
//   deref'd, so a bad watch addr cannot fault either.
// Borrowed mechanism: the in-arena bpc discriminator and the crash-flush
// pattern are reused from this file's reach_latch_record / r24ring (no external
// upstream).
//
// MODES:
//   NS_M18_TRACE_68K=1            ring only (last T68K_RING genuine 68k PCs)
//   NS_M18_TRACE_68K=0xLO-0xHI    same ring, plus emit [T68K-RANGE enter/exit]
//                                 when a genuine 68k PC crosses into/out of
//                                 [LO,HI) — pins a control-flow divergence window
//   NS_M18_TRACE_68K_WATCH=a1,a2,...  (<=8 RAM addrs) poll those words each
//                                 genuine DR dispatch; log [T68K-STORE] on change
#define T68K_RING 512
#define T68K_WATCH_MAX 8
// DR emulator code arena (LA_EmulatorCode, ADDRESS-CODEX); identical window to
// REACH_ARENA_LO/HI (defined later in this file) — genuine-68k-fetch discriminator.
#define T68K_ARENA_LO 0x68060000u
#define T68K_ARENA_HI 0x68070000u
struct t68k_ent { uint32_t r24, bpc; };
static t68k_ent  s_t68k_ring[T68K_RING];
// ⚠ UNIT: s_t68k_idx counts 68k-PC TRANSITIONS, not instruction executions. The
// ring dedups consecutive identical r24, so a hot spin loop of one instruction
// contributes exactly one row and 100M executions read as "1". Reports say
// "transitions" for this reason (#1256); the per-PC execution counts live in the
// [T68K-PC] histogram, which counts every distinct-PC arrival.
static uint32_t  s_t68k_idx       = 0;     // monotonically increasing; wraps mod T68K_RING
// LIVENESS (#1256). Separates three outcomes that were one silence: the tracer
// never armed (no [T68K] lines at all), it armed but its host lane never ran
// (calls==0 → VOID), or it ran but never at an in-arena DR dispatch (in_arena==0
// → measured-but-blind). Incremented only on an armed run.
static uint64_t  s_t68k_calls     = 0;     // t68k_trace() invocations while armed
static uint64_t  s_t68k_inarena   = 0;     // ...of which had an in-arena block PC
static uint32_t  s_t68k_last_r24  = 0;     // suppress consecutive same-PC floods (DR runs many PPC blocks/insn)
static int       s_t68k_enabled   = -1;    // -1 unparsed, 0 off, 1 on
static uint32_t  s_t68k_lo = 0, s_t68k_hi = 0;
static bool      s_t68k_in_range  = false;
static uint32_t  s_t68k_watch[T68K_WATCH_MAX];
static uint32_t  s_t68k_watch_prev[T68K_WATCH_MAX];
static int       s_t68k_watch_n   = 0;
/* EXACT-PC HISTOGRAM (#681). NS_M18_TRACE_68K_PC=addr[,addr...] counts how many
 * times each listed 68k PC executes, reported once at exit. The [T68K-RANGE]
 * enter/exit markers cannot answer "did this instruction run" for code on a
 * 60Hz path -- they would emit tens of thousands of lines per run. A counter
 * costs one compare per distinct PC and prints a number that can be zero.
 *
 * ⚠ 68k PREFETCH+2: r24 is the executing instruction's address PLUS 2, and this
 * counter compares against r24 RAW. List the address you want +2, or read the
 * reported "insn" column, which subtracts it back. Forgetting this is what
 * misread the clamp path in Round 40. */
#define T68K_PCH_MAX 8
static uint32_t  s_t68k_pch[T68K_PCH_MAX];
static uint64_t  s_t68k_pch_n[T68K_PCH_MAX];
static int       s_t68k_pch_count = 0;
/* TIME AXIS (#681 Round 60). A whole-run total cannot distinguish "ran during
 * boot then stopped" from "ran at a low rate throughout" -- and that distinction
 * is the entire question for the ATI arm's 431 JCrsrTask passes against the
 * no-driver arm's 34947. Bucket the matches by wall time.
 *
 * The clock is read ONLY on a match, never per dispatch: matches number in the
 * hundreds-to-tens-of-thousands over a run of ~100M dispatches, so this cannot
 * perturb the hot path. t0 is the first match of ANY watched PC, so all rows
 * share one origin and are directly comparable. */
#define T68K_PCH_BUCKETS 48
#define T68K_PCH_BUCKET_NS 5000000000ull      /* 5s per bucket -> 4 minutes */
static uint32_t  s_t68k_pch_bucket[T68K_PCH_MAX][T68K_PCH_BUCKETS];
static uint64_t  s_t68k_pch_t0_ns = 0;
static uint64_t  s_t68k_pch_last_ns = 0;

/* ONE SHARED ORIGIN. Round 61 compared a sample-index axis (ADB/MBState) against
 * a wall-clock axis whose zero was "first CDM match", and I mis-stated when the
 * sweep happened as a result. Both instruments now report seconds since the
 * SAME t0 so they can be read against each other without inference. */
extern "C" double ns_m18_uptime_s(void);
static uint64_t s_ns_epoch_ns = 0;

/* ⚠ The epoch is established HERE, by whichever instrument samples the clock
 * first -- not at emulator start, which this code has no hook for. The first
 * version set it lazily in ns_m18_uptime_s() only, so the T68K origin (recorded
 * earlier, through this function) preceded the epoch and the unsigned
 * subtraction underflowed to t=+18446744008.5s. Setting it in the single shared
 * reader makes the origin common and monotonic for every caller. The axis is
 * therefore labelled "since first instrument sample", which is what it is. */
static uint64_t t68k_now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
	if (!s_ns_epoch_ns) s_ns_epoch_ns = now;
	return now;
}

extern "C" double ns_m18_uptime_s(void)
{
	const uint64_t now = t68k_now_ns();
	return now >= s_ns_epoch_ns ? (double)(now - s_ns_epoch_ns) / 1e9 : 0.0;
}

static void t68k_dump(const char *why) {
	if (s_t68k_enabled != 1) return;
	/* LIVENESS FIRST (#1256). Every count below is meaningless if the host lane
	 * never executed, and "0 transitions" used to render identically in both
	 * cases. State the verdict before the data so a zero cannot be read as a
	 * measurement. */
	if (s_t68k_calls == 0) {
		fprintf(stderr,
		        "[T68K] VOID: positive control \"any t68k_trace() call\" never fired "
		        "(calls=0) — this tracer's host lane (JIT block-entry observer bank) "
		        "did not run. Everything below is UNMEASURED, not a zero.\n");
	} else if (s_t68k_inarena == 0) {
		/* ⚠ UNEXERCISED BRANCH (#1256). Correct by inspection; NO run has produced
		 * calls>0 with in_arena==0, so this text is SUSPECTED, not VERIFIED.
		 * Why there is no cheap vehicle: t68k_trace() has exactly two call sites,
		 * both inside the JIT block-entry observer bank, so reaching it at all needs
		 * a JIT-dispatching run. The offline NS_TEST_HEX harness cannot supply one --
		 * with NS_TEST_JIT=0 the bank never runs (that is the VOID case above, which
		 * tools/test_instrument_liveness_verdicts.py does pin), and with NS_TEST_JIT=1
		 * the harness never reaches the execute() depth-1 arm bank, so the tracer
		 * prints nothing at all (measured 2026-09-11). Only a real boot reaches both,
		 * and a real boot always has in-arena DR dispatches, which is the LIVENESS
		 * case. Do not read a green gate as coverage of this line; if you ever see it
		 * fire, check its wording against what actually happened before quoting it. */
		fprintf(stderr,
		        "[T68K] BLIND: %llu calls, but 0 were in-arena DR dispatches "
		        "([%08x,%08x)) — r24 was never a live 68k PC in this run, so a zero "
		        "below is a lane/scope result, not a 68k negative.\n",
		        (unsigned long long)s_t68k_calls,
		        (unsigned)T68K_ARENA_LO, (unsigned)T68K_ARENA_HI);
	} else {
		fprintf(stderr, "[T68K] LIVENESS: calls=%llu in-arena=%llu transitions=%u\n",
		        (unsigned long long)s_t68k_calls,
		        (unsigned long long)s_t68k_inarena, s_t68k_idx);
	}
	/* Exact-PC histogram first: it is the answer to a yes/no question and must
	 * not be buried under the ring dump. A zero here is a MEASURED zero only
	 * because the total dispatch count is printed beside it -- if the tracer
	 * itself never armed, every row would read 0 and mean nothing. */
	if (s_t68k_pch_count) {
		fprintf(stderr, "[T68K-PC %s] exact-PC histogram over %u genuine 68k PC TRANSITIONS "
		        "(consecutive same-PC dispatches are deduped; a spin loop = 1 transition):\n",
		        why, s_t68k_idx);
		for (int i = 0; i < s_t68k_pch_count; i++)
			fprintf(stderr, "[T68K-PC]   r24=%08x (insn %08x) executed %llu times%s\n",
			        s_t68k_pch[i], s_t68k_pch[i] - 2,
			        (unsigned long long)s_t68k_pch_n[i],
			        s_t68k_pch_n[i] ? "" : "   <-- NEVER");
		/* TIME AXIS. One row per watched PC, one column per 5s bucket, sharing a
		 * single origin (the first match of any PC). The shape is the answer:
		 *   hits then a long tail of '.'   -> ran during boot, then STOPPED
		 *   an even band across the row    -> ran at a steady low rate throughout
		 * A whole-run total cannot tell those apart, which is why this exists. */
		if (s_t68k_pch_t0_ns) {
			const double span_s =
			    (double)(s_t68k_pch_last_ns - s_t68k_pch_t0_ns) / 1e9;
			fprintf(stderr, "[T68K-PC] axis origin: first match at t=+%.1fs, last at "
	        "t=+%.1fs (seconds since FIRST INSTRUMENT SAMPLE, shared with "
	        "[ADB-BTN])\n",
	        (s_ns_epoch_ns && s_t68k_pch_t0_ns >= s_ns_epoch_ns)
	            ? (double)(s_t68k_pch_t0_ns - s_ns_epoch_ns) / 1e9 : -1.0,
	        (s_ns_epoch_ns && s_t68k_pch_last_ns >= s_ns_epoch_ns)
	            ? (double)(s_t68k_pch_last_ns - s_ns_epoch_ns) / 1e9 : -1.0);
	fprintf(stderr, "[T68K-PC] time axis: %.1fs from first to last match, "
			        "%us per column, '.'=0 '-'=1..9 '+'=10..99 '#'=100+\n",
			        span_s, (unsigned)(T68K_PCH_BUCKET_NS / 1000000000ull));
			for (int i = 0; i < s_t68k_pch_count; i++) {
				char row[T68K_PCH_BUCKETS + 1];
				int last = -1;
				for (int b = 0; b < T68K_PCH_BUCKETS; b++) {
					const uint32_t v = s_t68k_pch_bucket[i][b];
					row[b] = v == 0 ? '.' : (v < 10 ? '-' : (v < 100 ? '+' : '#'));
					if (v) last = b;
				}
				row[T68K_PCH_BUCKETS] = '\0';
				fprintf(stderr, "[T68K-PC]   %08x |%s| last activity in column %d\n",
				        s_t68k_pch[i] - 2, row, last);
			}
		}
	}
	uint32_t n = s_t68k_idx < T68K_RING ? s_t68k_idx : T68K_RING;
	uint32_t start = s_t68k_idx < T68K_RING ? 0 : s_t68k_idx % T68K_RING;
	fprintf(stderr, "[T68K-RING %s] %u genuine 68k PC TRANSITIONS recorded (unit: transitions, "
	        "NOT instruction executions — consecutive same-PC dispatches are deduped); "
	        "last %u (oldest->newest):\n",
	        why, s_t68k_idx, n);
	for (uint32_t k = 0; k < n; k++) {
		uint32_t slot = (start + k) % T68K_RING;
		fprintf(stderr, " %08x", s_t68k_ring[slot].r24);
		if ((k & 7) == 7) fprintf(stderr, "\n");
	}
	if (n & 7) fprintf(stderr, "\n");
	if (n) {
		uint32_t last = (s_t68k_idx - 1) % T68K_RING;
		fprintf(stderr, "[T68K-RING %s] LAST-reached genuine 68k PC = 0x%08x (bpc=0x%08x)\n",
		        why, s_t68k_ring[last].r24, s_t68k_ring[last].bpc);
	}
	fflush(stderr);
}
static void t68k_dump_atexit(void) { t68k_dump("atexit"); }
// Crash-path flush (atexit never runs on SIGSEGV); called from the signal
// handler alongside ppc_jit_r24ring_crash_flush(). No-op unless armed.
extern "C" void ns_m18_t68k_crash_flush(void) {
	static bool done = false;
	if (done) return; done = true;
	t68k_dump("crash");
}

// EAGER ARM (#1256), same defect and same remedy as ns_m18_reach_arm(): the parse
// lived inside t68k_trace(), which is only called from the JIT block-entry
// observer bank. A run where that bank never executes produced no "[T68K] armed"
// receipt and never registered t68k_dump_atexit(), so a dead lane and an unset
// variable were byte-identical. Self-latching; no cost when the env is unset.
void ns_m18_t68k_arm(void) {
	if (s_t68k_enabled >= 0) return;
	{
		s_t68k_enabled = 0;
		const char *e = getenv("NS_M18_TRACE_68K");
		if (e && *e && strcmp(e, "0") != 0) {
			s_t68k_enabled = 1;
			// Optional range form 0xLO-0xHI for [T68K-RANGE] enter/exit markers.
			const char *dash = strchr(e, '-');
			if (dash) {
				s_t68k_lo = (uint32_t)strtoul(e, NULL, 16);
				s_t68k_hi = (uint32_t)strtoul(dash + 1, NULL, 16);
			}
			// Parse the watch list (bounds-checked to RAM at parse time).
			const char *w = getenv("NS_M18_TRACE_68K_WATCH");
			if (w && *w) {
				const uint32_t ram_lo = RAMBase, ram_hi = RAMBase + RAMSize;
				const char *p = w;
				while (*p && s_t68k_watch_n < T68K_WATCH_MAX) {
					while (*p == ',' || *p == ';' || *p == ' ') p++;
					if (!*p) break;
					uint32_t a = (uint32_t)strtoul(p, NULL, 16) & ~3u;
					if (a >= ram_lo && a < ram_hi) {
						s_t68k_watch[s_t68k_watch_n] = a;
						s_t68k_watch_prev[s_t68k_watch_n] =
						    __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(a));
						s_t68k_watch_n++;
					} else {
						fprintf(stderr, "[T68K-WATCH] REFUSED 0x%08x (outside RAM [%08x,%08x))\n",
						        a, ram_lo, ram_hi);
					}
					while (*p && *p != ',' && *p != ';') p++;
				}
			}
			// Exact-PC histogram list (raw r24 values; see T68K_PCH_MAX note).
			{
				const char *pc = getenv("NS_M18_TRACE_68K_PC");
				if (pc && *pc) {
					const char *p = pc;
					while (*p && s_t68k_pch_count < T68K_PCH_MAX) {
						while (*p == ',' || *p == ';' || *p == ' ') p++;
						if (!*p) break;
						s_t68k_pch[s_t68k_pch_count] = (uint32_t)strtoul(p, NULL, 16);
						s_t68k_pch_n[s_t68k_pch_count] = 0;
						s_t68k_pch_count++;
						while (*p && *p != ',' && *p != ';') p++;
					}
				}
			}
			fprintf(stderr, "[T68K] armed: ring=%u", T68K_RING);
			if (dash) fprintf(stderr, " range=[%08x,%08x)", s_t68k_lo, s_t68k_hi);
			if (s_t68k_watch_n) {
				fprintf(stderr, " watch=");
				for (int i = 0; i < s_t68k_watch_n; i++)
					fprintf(stderr, "%s%08x", i ? "," : "", s_t68k_watch[i]);
			}
			fprintf(stderr, " (robust: in-arena bpc gate, scalar-only ring; ring unit = 68k PC "
			        "TRANSITIONS, consecutive same-PC dispatches deduped)\n");
			atexit(t68k_dump_atexit);
		}
	}
}

void t68k_trace(uint32_t r24, uint32_t bpc) {
	if (__builtin_expect(s_t68k_enabled < 0, false))
		ns_m18_t68k_arm();
	if (!s_t68k_enabled) return;
	s_t68k_calls++;   // liveness: proves this lane executed at all (see t68k_dump)
	// In-arena discriminator: only treat r24 as a live 68k PC when the PPC block
	// PC is in the DR emulator code arena. NK-resume excursions skip everything.
	const bool in_arena = (bpc >= T68K_ARENA_LO && bpc < T68K_ARENA_HI);
	if (!in_arena) return;
	s_t68k_inarena++;
	// Ring: suppress consecutive identical PCs (DR executes several PPC blocks per
	// 68k insn) so the window holds distinct 68k PCs, not block-fetch repeats.
	if (r24 != s_t68k_last_r24) {
		s_t68k_last_r24 = r24;
		uint32_t slot = s_t68k_idx % T68K_RING;
		s_t68k_ring[slot].r24 = r24;
		s_t68k_ring[slot].bpc = bpc;
		s_t68k_idx++;
		for (int i = 0; i < s_t68k_pch_count; i++)
			if (r24 == s_t68k_pch[i]) {
				s_t68k_pch_n[i]++;
				const uint64_t now = t68k_now_ns();
				if (!s_t68k_pch_t0_ns) s_t68k_pch_t0_ns = now;
				s_t68k_pch_last_ns = now;
				const uint64_t b = (now - s_t68k_pch_t0_ns) / T68K_PCH_BUCKET_NS;
				if (b < T68K_PCH_BUCKETS) s_t68k_pch_bucket[i][b]++;
				break;
			}
		// Range enter/exit markers.
		if (s_t68k_hi) {
			bool now_in = (r24 >= s_t68k_lo && r24 < s_t68k_hi);
			if (now_in && !s_t68k_in_range)
				fprintf(stderr, "[T68K-RANGE] ENTER 0x%08x (bpc=0x%08x)\n", r24, bpc);
			else if (!now_in && s_t68k_in_range)
				fprintf(stderr, "[T68K-RANGE] EXIT  0x%08x (bpc=0x%08x)\n", r24, bpc);
			s_t68k_in_range = now_in;
		}
	}
	// Poll-based store detection on the watch list (genuine DR dispatch only).
	for (int i = 0; i < s_t68k_watch_n; i++) {
		uint32_t v = __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(s_t68k_watch[i]));
		if (v != s_t68k_watch_prev[i]) {
			fprintf(stderr, "[T68K-STORE] [%08x]=%08x (was %08x) at 68kPC=0x%08x bpc=0x%08x\n",
			        s_t68k_watch[i], v, s_t68k_watch_prev[i], r24, bpc);
			s_t68k_watch_prev[i] = v;
		}
	}
}


// ---------------------------------------------------------------------------
// NS_M18_REACH=0xPC1[:regA,regB,...],0xPC2,... — non-perturbing 68k-PC reach latch.
//
// Records only whether each listed 68k PC was ever dispatched by the DR
// emulator and the observation index of the first hit. Designed as a
// zero-overhead-when-unset, near-zero-overhead-when-set alternative to
// NS_PROBE_68K for the case where you need reachability data without a
// disruptive per-visit register dump.
//
// ⚠ THE r24 = leader+2 TRAP — READ THIS BEFORE CHOOSING TARGET ADDRESSES.
// The match below is a bare `r24 == re->target` with NO adjustment, but while the
// DR executes the 68k word at X, r24 reads X+2. So a target catches execution of
// TARGET-2, and arming a bare instruction leader systematically false-MISSes —
// exactly like NS_PROBE_68K, whose comment (~line 5300) spells the convention out
// while this block historically did not. To probe execution of X, arm X+2.
//
// This is documented in SheepShaver/docs/DIAGNOSTICS.md (NS_M18_REACH row) and
// DIAGNOSTIC-INDEX.md "Hard-won caveats"; the note is repeated HERE because
// reading only this source comment is what misleads (#1126, 2026-08-24: probes at
// bare leaders were read as branch-arm counts, silently attributing every hit to
// the NEIGHBOURING instruction — at a branch point, that means the WRONG ARM).
//
// HOW TO SETTLE PARITY IN ONE PROBE when you are unsure whether a past reading
// used the convention: arm an address that is MID-INSTRUCTION under raw addressing
// but a valid r24 value under +2 (i.e. leader+2 of a 4-byte instruction). A HIT
// proves +2; pair it with a raw-only leader that should then go to 0 hits, and the
// two together resolve every reading in the run.
//
// Extended syntax: a target may include an optional colon-delimited list of
// 68k register names to capture on the first GENUINE DR dispatch:
//   NS_M18_REACH=0x50001188:d0,a0,sp,d1
// DR register mapping: D0..D7 = gpr[8..15], A0..A7 = gpr[16..23]. `sp` is
// gpr[1], the DR's actual stack pointer.  Keep it separate from A7: some
// emulator paths retain the historical A-register bank while gpr[1] owns the
// active exception frame, and conflating them invents a caller.
// A bare target with no ':' stays reachability-only.
//
// ⚠ R24-STALENESS / A-TRAP REGISTER-CAPTURE CONTRACT (the reason this is not a
// naive gpr() read): r24 is the DR's 68k PC, but the latch fires in the JIT
// block-dispatch path, which ALSO runs native/ROM-trap excursions (e.g. a 68k
// A-line trap like `_Gestalt`). During such an excursion r24 holds the STALE
// 68k PC from before the excursion while gpr() holds the WRONG (native) context
// — reading registers there yields garbage and impossible obs ordering
// (FINDINGS-i63 UPDATE 5; the same trap that crashed NS_PROBE_68K). To avoid
// lying we apply the established staleness cross-check (see ns_m18_nulltarget /
// EXC-ENTRY WALK-REAL, ~line 1247): the running PPC block (jit_block_start_pc)
// must be inside the ARENA EMULATOR WINDOW 0x68060000..0x6806ffff (the 68k
// dispatch loop + threaded tails) for r24 to be a LIVE 68k fetch. Register
// capture therefore fires ONLY at the first in-arena (genuine DR) dispatch of
// the target:
//   • captured there  → reliable, well-defined block-entry (PRE-execution) 68k
//     regfile, same semantics as NS_PROBE_68K. To read POST-trap values (e.g.
//     the _Gestalt OSErr/result), probe the NEXT 68k instruction after the trap.
//   • only ever seen on native/A-trap excursions (no in-arena dispatch) → the
//     capture is FLAGGED "[REGS UNRELIABLE: r24-stale at native/A-trap seam]"
//     with the stale value shown, rather than presented as truth.
// Reachability (bare targets / the HIT/obs latch) is UNCHANGED — it latches on
// any r24 match (proven non-perturbing) and is valid for "was this 68k PC ever
// dispatched," not for native-excursion PC tracking.
//
// ⚠ WHAT THE "reliable" CERTIFICATION DOES **NOT** COVER (the #298 over-read).
// "[DR-arena, pre-exec]" attests the CAPTURE SEAM — that the regfile was read at
// a genuine in-arena DR dispatch. It does NOT attest:
//   • that r24 is the LIVE 68k PC at that seam (at a MixedMode/native transition
//     r24 can already have ceased to be the 68k PC), NOR
//   • that the target address holds executed 68k CODE.
// #298 read a certified capture at 0x10053940 — a pointer TABLE — as proof that
// the 68k executed there 735 times, and built a whole (wrong) park story on it.
// The instrument was correct; the CONCLUSION exceeded the guarantee. The HIT line
// now spells this out, because the caveat living only in docs/memory did not stop
// it (cf. memory `newsheep_reach_unreliable_cfm_region`, on file and still missed).
// RULE: an instrument certifies what it MEASURED, not what you CONCLUDE from it.
// To prove a target is executed 68k code, use NS_DR_R24_STREAM (whole-boot 68k-PC
// ground truth) or disassemble the leader — not a REACH capture.
//
// Hot-path cost (all targets): one static branch (s_reach_enabled==0 fast
// exit) + a short integer-compare loop over up to REACH_MAX targets. No
// allocation, no fprintf on the hit path. Parsed once on first call.
//
// Output (atexit + crash-flush): one line per target to stderr:
//   [REACH] 0xPC HIT (first obs #N)                              — reachability only
//   [REACH] 0xPC HIT (first obs #N) [regs @obs #M] D0=.. A0=..   — reliable in-arena capture
//   [REACH] 0xPC HIT (first obs #N) [REGS UNRELIABLE: ...] D0=.. — stale-only capture
//   [REACH] 0xPC MISS
//
// Comma or semicolon separates targets; 0x prefix optional; up to REACH_MAX=16.
// Default OFF (env unset → s_reach_enabled=0 → zero overhead, no output).
// ---------------------------------------------------------------------------
#define REACH_MAX     16
#define REACH_REG_MAX  8    // max register captures per target
// Arena emulator window: a running PPC block here = a GENUINE DR 68k dispatch
// (so r24 / the 68k regfile are LIVE). Outside it, r24 is a stale-excursion read.
#define REACH_ARENA_LO 0x68060000u
#define REACH_ARENA_HI 0x68070000u

struct reach_reg_spec {
	int8_t   gpr_idx;       // PPC GPR index (-1 = unused / mem slot)
	bool     is_mem;        // true => capture a guest-memory long at mem_addr instead of a GPR
	uint32_t mem_addr;      // guest address (68k-addressable; honors NATMEM_EMU low-mem page)
	char     name[8];       // "D0".."D7", "A0".."A7"  (mem slots format their own label at dump)
};
struct reach_entry {
	uint32_t          target;
	uint32_t          obs;              // observation index of first (any) hit
	bool              hit;
	int               n_regs;           // count of regs to capture (0 = none)
	reach_reg_spec    regs[REACH_REG_MAX];
	// Register snapshot, captured at most once. snap_reliable distinguishes a
	// genuine in-arena DR dispatch (true) from a stale native/A-trap read (false).
	bool              snap_done;        // a snapshot (reliable OR stale) has been taken
	bool              snap_reliable;    // the taken snapshot was at an in-arena DR dispatch
	uint32_t          snap_obs;         // obs index at which the snapshot was taken
	uint32_t          reg_vals[REACH_REG_MAX];
	// LAST-hit tracking: total in-arena hit count + the field snapshot from the
	// MOST RECENT in-arena dispatch (overwritten each hit). For loop leaders this
	// gives iteration count (= records processed) and the LAST iteration's state —
	// the stall point — where the first-hit snapshot only shows iteration 1.
	uint32_t          hits;             // in-arena dispatch hit count (reliable only)
	bool              last_done;        // a last-snapshot has been captured
	uint32_t          last_obs;         // obs index of the most recent in-arena hit
	uint32_t          last_vals[REACH_REG_MAX];
};

static int          s_reach_enabled = -1;      // -1 unparsed, 0 off, 1 on
static reach_entry  s_reach[REACH_MAX];
static int          s_reach_n = 0;
static uint32_t     s_reach_obs_idx = 0;

// Parse one register name token ("d0".."d7", "a0".."a7", or "sp") into spec.
// Returns true on success.
static bool reach_parse_reg(const char *tok, reach_reg_spec *spec) {
	if (!tok || !*tok) return false;
	spec->is_mem = false; spec->mem_addr = 0;
	// Guest-memory field: [0xADDR] — captures a 4-byte guest long (big-endian) at
	// ADDR via ns_m18_guest_host_addr (honors the NATMEM_EMU 68k low-mem page, so
	// e.g. [0x220] MemErr / [0x2a6] SysZone read correctly). Captured with the same
	// in-arena staleness guard as a register field, so the sample is at a genuine
	// DR dispatch, not a stale native/A-trap seam.
	if (tok[0] == '[') {
		spec->is_mem  = true;
		spec->gpr_idx = -1;
		spec->mem_addr = (uint32_t)strtoul(tok + 1, NULL, 16);
		spec->name[0] = '\0';   // dump formats "[0xADDR]" from mem_addr
		return true;
	}
	int idx = -1;
	if ((tok[0] == 'd' || tok[0] == 'D') && tok[1] >= '0' && tok[1] <= '7' &&
	    (tok[2] == '\0' || tok[2] == ',' || tok[2] == ';')) {
		idx = 8 + (tok[1] - '0');   // D0..D7 = gpr[8..15]
		snprintf(spec->name, sizeof(spec->name), "D%c", tok[1]);
	} else if ((tok[0] == 'a' || tok[0] == 'A') && tok[1] >= '0' && tok[1] <= '7' &&
	           (tok[2] == '\0' || tok[2] == ',' || tok[2] == ';')) {
		idx = 16 + (tok[1] - '0');  // A0..A7 = gpr[16..23]
		snprintf(spec->name, sizeof(spec->name), "A%c", tok[1]);
	} else if ((tok[0] == 's' || tok[0] == 'S') &&
	           (tok[1] == 'p' || tok[1] == 'P') &&
	           (tok[2] == '\0' || tok[2] == ',' || tok[2] == ';')) {
		idx = 1;                     // active DR stack pointer (not the A7 bank)
		snprintf(spec->name, sizeof(spec->name), "SP");
	}
	if (idx < 0) return false;
	spec->gpr_idx = (int8_t)idx;
	return true;
}

// POSITIVE CONTROL + LANE SCOPE (retrofit 2026-09-02, #1151) -- convention in
// SheepShaver/src/include/ns_instrument_guard.h, lane facts in
// SheepShaver/tools/lane-visibility.json.
//
// A MISS is only a TRUE negative if the recorder ran. Two ways it silently does not:
//   * s_reach_obs_idx == 0: reach_latch_record() was never called at all -- there is
//     no negative result here, only an unarmed instrument.
//   * the run crossed [NW-VM-SHADOW] INSTALLED: the legacy-JIT seams that host this
//     latch stop compiling, and the surviving interp-lane site sits inside
//     `if (other_scope)`, i.e. it only fires when NS_M18_VM_POSTPUBLISH_RECEIPT is
//     armed. DIAGNOSTICS documented NS_M18_REACH as a flat post-publish survivor
//     until 2026-09-02, which retroactively voided every 68k reach measurement taken
//     across the publish. A MISS in that configuration is not evidence.
// Both signals are already-maintained state; nothing is added to the hot path.
static void reach_latch_dump(void) {
	if (s_reach_enabled != 1) return;
	const bool published = ns_m18_vm_shadow_active_flag != 0;
	const bool postpublish_paired = ns_m18_vm_postpublish_receipt_postanchor_active();
	if (s_reach_obs_idx == 0) {
		fprintf(stderr,
		        "[REACH] VOID: positive control \"any reach_latch_record() call\" never "
		        "fired (observations=0) -- every result below is UNMEASURED, not a MISS\n");
	} else if (published && !postpublish_paired) {
		fprintf(stderr,
		        "[REACH] SCOPE: this run crossed [NW-VM-SHADOW] INSTALLED without an armed "
		        "NS_M18_VM_POSTPUBLISH_RECEIPT. The legacy-JIT seams that host this latch "
		        "stop compiling at the publish and the interp-lane site is gated on that "
		        "receipt, so a MISS below covers only the PRE-PUBLISH window and is NOT a "
		        "true negative for the run\n");
	}
	for (int i = 0; i < s_reach_n; i++) {
		const reach_entry *re = &s_reach[i];
		if (!re->hit) {
			fprintf(stderr, "[REACH] 0x%08x %s\n", (unsigned)re->target,
			        s_reach_obs_idx == 0 ? "UNMEASURED (control never fired)"
			                             : (published && !postpublish_paired
			                                ? "MISS (PRE-PUBLISH WINDOW ONLY)" : "MISS"));
			continue;
		}
		char regbuf[256]; int o = 0;
		if (re->n_regs > 0) {
			// The certification states what it COVERS and what it does NOT. It
			// attests the capture SEAM (a genuine in-arena DR dispatch, pre-exec)
			// — it does NOT attest that r24 is the live 68k PC there, nor that the
			// target is executed 68k code. Reading it as the latter produced the
			// #298 misdiagnosis (a pointer TABLE at 0x10053940 read as executed
			// code from a certified capture). An instrument certifies what it
			// MEASURED, not what you CONCLUDE from it — so it now says so.
			if (re->snap_reliable)
				o += snprintf(regbuf + o, sizeof(regbuf) - o,
				              " [regs @obs #%u, DR-arena, pre-exec"
				              " — CERTIFIES capture seam ONLY; does NOT certify r24 is the live 68k PC"
				              " nor that this target is executed 68k code]", (unsigned)re->snap_obs);
			else
				o += snprintf(regbuf + o, sizeof(regbuf) - o,
				              " [REGS UNRELIABLE: r24-stale at native/A-trap seam — "
				              "target never seen at an in-arena DR dispatch; stale @obs #%u]",
				              (unsigned)re->snap_obs);
			for (int j = 0; j < re->n_regs && o < (int)sizeof(regbuf) - 24; j++) {
				if (re->regs[j].is_mem)
					o += snprintf(regbuf + o, sizeof(regbuf) - o, " [0x%08x]=0x%08x",
					              (unsigned)re->regs[j].mem_addr, (unsigned)re->reg_vals[j]);
				else
					o += snprintf(regbuf + o, sizeof(regbuf) - o, " %s=0x%08x",
					              re->regs[j].name, (unsigned)re->reg_vals[j]);
			}
		}
		regbuf[o] = '\0';
		fprintf(stderr, "[REACH] 0x%08x HIT (first obs #%u, in-arena hits=%u)%s\n",
		        (unsigned)re->target, (unsigned)re->obs, (unsigned)re->hits, regbuf);
		// LAST-iteration snapshot (only meaningful when >1 in-arena hit and fields
		// were requested): the FINAL dispatch's state — the stall point for loop leaders.
		if (re->last_done && re->n_regs > 0 && re->hits > 1) {
			char lb[256]; int lo = 0;
			lo += snprintf(lb + lo, sizeof(lb) - lo, " [LAST @obs #%u, DR-arena]", (unsigned)re->last_obs);
			for (int j = 0; j < re->n_regs && lo < (int)sizeof(lb) - 24; j++) {
				if (re->regs[j].is_mem)
					lo += snprintf(lb + lo, sizeof(lb) - lo, " [0x%08x]=0x%08x",
					               (unsigned)re->regs[j].mem_addr, (unsigned)re->last_vals[j]);
				else
					lo += snprintf(lb + lo, sizeof(lb) - lo, " %s=0x%08x",
					               re->regs[j].name, (unsigned)re->last_vals[j]);
			}
			lb[lo] = '\0';
			fprintf(stderr, "[REACH] 0x%08x LAST%s\n", (unsigned)re->target, lb);
		}
	}
	fflush(stderr);
}
static void reach_latch_dump_on_crash(void) {
	static bool done = false;
	if (done || s_reach_enabled != 1) return;
	done = true;
	reach_latch_dump();
}
extern "C" void ppc_jit_reach_crash_flush(void) {
	reach_latch_dump_on_crash();
}

// EAGER ARM (#1256). The parse used to live inside reach_latch_record(), whose
// only call sites are the JIT block-entry observer bank and the receipt-gated
// interpreter seam. If that lane never runs the parse never happens: no
// "[REACH] armed" line, no atexit(reach_latch_dump) registration, and therefore
// no "[REACH] VOID" line either — the run is byte-identical to one with the
// variable unset. "Target never reached", "instrument never armed" and "the
// observer's own lane is dead" collapsed into ONE silence, and the VOID positive
// control above was itself hosted in the lane whose death it exists to report.
// Split out so execute() can arm at depth 1, exactly as NS_M18_DECODE_TRACE and
// NS_M18_PAGED_READ already do. Self-latching; with the env unset this is one
// getenv at startup and a predicted-not-taken branch per record call.
void ns_m18_reach_arm(void) {
	if (s_reach_enabled >= 0) return;
	{
		const char *e = getenv("NS_M18_REACH");
		s_reach_enabled = 0;
		// NS_M18_REACH=0 was NOT an off-switch: the parser accepted "0" as a target
		// ("0x0 is a valid 68k PC"), arming target 0x00000000 and, with it, the whole
		// block-observer bank — then reporting a MISS for an address nobody asked
		// about. Refuse with a stated reason. Pass 0x0 to arm 68k PC 0 deliberately.
		// NS_M18_TRACE_68K has always treated "0" as off; this matches it.
		if (e && strcmp(e, "0") == 0) {
			fprintf(stderr, "[REACH] REFUSED: NS_M18_REACH=0 is not an off-switch and is not "
			        "a target — unset the variable to disable, or pass 0x0 to arm 68k PC 0\n");
			return;
		}
		if (e && *e) {
			const char *p = e;
			while (*p && s_reach_n < REACH_MAX) {
				while (*p == ',' || *p == ';' || *p == ' ') p++;
				if (!*p) break;
				// require at least one hex digit to distinguish a real target from trailing whitespace
				if ((*p < '0' || *p > '9') && (*p < 'a' || *p > 'f') && (*p < 'A' || *p > 'F') &&
				    !(*p == '0' && (*(p+1) == 'x' || *(p+1) == 'X'))) {
					while (*p && *p != ',' && *p != ';') p++;
					continue;
				}
				reach_entry *re = &s_reach[s_reach_n];
				re->hit = false; re->snap_done = false; re->snap_reliable = false;
				re->obs = 0; re->snap_obs = 0; re->n_regs = 0;
				re->target = (uint32_t)strtoul(p, NULL, 16);
				// Advance past the hex address
				while (*p && *p != ':' && *p != ',' && *p != ';') p++;
				// Optional register spec after ':'
				if (*p == ':') {
					p++;
					while (*p && *p != ',' && *p != ';' && re->n_regs < REACH_REG_MAX) {
						while (*p == ' ') p++;
						if (!*p || *p == ',' || *p == ';') break;
						reach_reg_spec spec; spec.gpr_idx = -1; spec.name[0] = '\0';
						if (reach_parse_reg(p, &spec))
							re->regs[re->n_regs++] = spec;
						// advance to next reg name (skip non-separator, non-comma/semicolon)
						while (*p && *p != ',' && *p != ';') p++;
						if (*p == ',') p++;
					}
				}
				s_reach_n++;  // always include; 0x0 is a valid 68k PC
				// skip to next top-level separator
				while (*p && *p != ',' && *p != ';') p++;
				if (*p == ',' || *p == ';') p++;
			}
			if (s_reach_n > 0) {
				s_reach_enabled = 1;
				fprintf(stderr, "[REACH] armed: %d target(s)", s_reach_n);
				for (int i = 0; i < s_reach_n; i++) {
					fprintf(stderr, " 0x%08x", (unsigned)s_reach[i].target);
					if (s_reach[i].n_regs > 0) {
						fprintf(stderr, ":[");
						for (int j = 0; j < s_reach[i].n_regs; j++) {
							if (s_reach[i].regs[j].is_mem)
								fprintf(stderr, "%s[0x%x]", j ? "," : "",
								        (unsigned)s_reach[i].regs[j].mem_addr);
							else
								fprintf(stderr, "%s%s", j ? "," : "", s_reach[i].regs[j].name);
						}
						fprintf(stderr, "]");
					}
				}
				fprintf(stderr, "\n");
				// Disclose a target of 0 rather than letting it look deliberate: an
				// explicit "0x0" is legal, but a stray token that parsed to zero looks
				// identical in the receipt above.
				for (int i = 0; i < s_reach_n; i++)
					if (s_reach[i].target == 0) {
						fprintf(stderr, "[REACH] NOTE: target 0x00000000 is armed — that is a real "
						        "68k PC, but it is also what a malformed token parses to; confirm "
						        "you meant it\n");
						break;
					}
				atexit(reach_latch_dump);
			}
		}
	}
}

void reach_latch_record(uint32_t r24, powerpc_registers *regs, uint32_t bpc) {
	if (__builtin_expect(s_reach_enabled < 0, false))
		ns_m18_reach_arm();
	s_reach_obs_idx++;
	if (!s_reach_enabled) return;
	// Is THIS dispatch a genuine in-arena DR 68k fetch (r24 live), or a stale-r24
	// native/A-trap excursion? Computed once per call (cheap; only matters for
	// register-capture targets, but a single compare is below noise).
	const bool in_arena = (bpc >= REACH_ARENA_LO && bpc < REACH_ARENA_HI);
	for (int i = 0; i < s_reach_n; i++) {
		reach_entry *re = &s_reach[i];
		// Reachability latch: first ANY match (proven non-perturbing; unchanged).
		if (!re->hit) {
			if (r24 != re->target) continue;
			re->hit = true;
			re->obs = s_reach_obs_idx;
		} else if (r24 != re->target) {
			continue;
		}
		// Register capture (only if requested and not yet reliably captured).
		// Prefer an in-arena (genuine DR) dispatch — capture there and lock it in.
		// Until then, keep the FIRST stale value so we can show it (clearly flagged)
		// if an in-arena dispatch never occurs. No per-visit cost once reliable.
		if (re->n_regs > 0 && regs && !re->snap_reliable) {
			if (in_arena || !re->snap_done) {
				re->snap_done = true;
				re->snap_reliable = in_arena;
				re->snap_obs = s_reach_obs_idx;
				for (int j = 0; j < re->n_regs; j++) {
					if (re->regs[j].is_mem)
						re->reg_vals[j] = __builtin_bswap32(
							*(volatile uint32_t *)ns_m18_guest_host_addr(re->regs[j].mem_addr));
					else
						re->reg_vals[j] = (re->regs[j].gpr_idx >= 0)
						                   ? (uint32_t)regs->gpr[re->regs[j].gpr_idx] : 0;
				}
			}
		}
		// LAST-hit tracking: count in-arena (genuine DR) dispatches and overwrite the
		// last-snapshot each time, so a loop leader reports iteration count + the
		// FINAL iteration's state (the stall point), not just iteration 1.
		if (in_arena) {
			re->hits++;
			if (re->n_regs > 0 && regs) {
				re->last_done = true;
				re->last_obs  = s_reach_obs_idx;
				for (int j = 0; j < re->n_regs; j++) {
					if (re->regs[j].is_mem)
						re->last_vals[j] = __builtin_bswap32(
							*(volatile uint32_t *)ns_m18_guest_host_addr(re->regs[j].mem_addr));
					else
						re->last_vals[j] = (re->regs[j].gpr_idx >= 0)
						                   ? (uint32_t)regs->gpr[re->regs[j].gpr_idx] : 0;
				}
			}
		}
	}
}

// NS_M18_PROBE68K_MEM=0xPC[:r][:[0xADDR]...]  — 68k-STATE snapshot AT a 68k r24 PC.
// When the DR's 68k PC (r24) first transitions to PC, dumps the 68k d/a registers
// (d[i]=gpr(8+i), a[i]=gpr(16+i), a7=gpr(1) — the DR register convention,
// sheepshaver_glue.cpp execute_emul_op) and/or the listed 68k-addressable memory longs
// via ns_m18_guest_host_addr (so EA<0x3000 honors the NATMEM_EMU 68k low-mem page —
// reads [$220] MemErr / sysZone [$2a6] / [$5c] etc. CORRECTLY). This closes the gap that
// SNAP68K (instr-stream only), PAGED_READ (twi/atexit only) and the JIT-PC probes (blind
// to 68k arena PCs) left open: capturing live 68k register/low-mem STATE at a chosen 68k
// instruction. Log-sampled at powers of two; does not disarm. ':r'=>all regs; ':[A]'=>mem.
#define P68M_MAX 12
static int s_p68m_state = -1;     // -1 unparsed, 0 off, 1 armed
static uint32_t s_p68m_pc = 0, s_p68m_prev = 0, s_p68m_hits = 0;
static uint32_t s_p68m_addr[P68M_MAX]; static int s_p68m_n = 0;
static bool s_p68m_regs = false;
void probe68k_state(powerpc_registers *r, uint32_t bpc) {
	if (__builtin_expect(s_p68m_state < 0, false)) {
		const char *e = getenv("NS_M18_PROBE68K_MEM");
		s_p68m_state = 0;
		if (e && *e) {
			s_p68m_pc = (uint32_t)strtoul(e, NULL, 16);
			for (const char *p = strchr(e, ':'); p && *p; ) {
				if (*p == 'r' || *p == 'R') { s_p68m_regs = true; p++; continue; }
				if (*p == '[') {
					p++;
					if (s_p68m_n < P68M_MAX) s_p68m_addr[s_p68m_n++] = (uint32_t)strtoul(p, NULL, 16);
					const char *q = strchr(p, ']'); p = q ? q + 1 : p + 1; continue;
				}
				p++;
			}
			if (s_p68m_pc) {
				s_p68m_state = 1;
				fprintf(stderr, "[PROBE68K-MEM] armed: r24=0x%08x regs=%d addrs=%d\n",
				        s_p68m_pc, (int)s_p68m_regs, s_p68m_n);
			}
		}
	}
	if (s_p68m_state != 1) return;
	// Fail-safe: r24 is only a live 68k PC (and the low-mem derefs below only
	// valid) when the running PPC block is in the DR arena. Skip stale-r24
	// NK-resume/native excursions — the historical NS_PROBE_68K-family SIGSEGV.
	if (!ns_dr_r24_live(bpc)) return;
	uint32_t prev = s_p68m_prev; s_p68m_prev = r->gpr[24];
	if (r->gpr[24] != s_p68m_pc || prev == s_p68m_pc) return;   // edge-trigger
	s_p68m_hits++;
	if (s_p68m_hits & (s_p68m_hits - 1)) return;                // powers of two only
	char buf[400]; int o = 0;
	o += snprintf(buf + o, sizeof(buf) - o, "[PROBE68K-MEM hit=%u pc=%08x] CR=%08x XER=%08x",
	              s_p68m_hits, s_p68m_pc, (unsigned)r->cr.get(), (unsigned)r->xer.get());
	if (s_p68m_regs) {
		for (int i = 0; i < 8; i++) o += snprintf(buf + o, sizeof(buf) - o, " d%d=%08x", i, (unsigned)r->gpr[8 + i]);
		for (int i = 0; i < 7; i++) o += snprintf(buf + o, sizeof(buf) - o, " a%d=%08x", i, (unsigned)r->gpr[16 + i]);
		o += snprintf(buf + o, sizeof(buf) - o, " a7=%08x", (unsigned)r->gpr[1]);
	}
	for (int i = 0; i < s_p68m_n && o < (int)sizeof(buf) - 24; i++) {
		uint32_t v = __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(s_p68m_addr[i]));
		o += snprintf(buf + o, sizeof(buf) - o, " [%08x]=%08x", s_p68m_addr[i], v);
	}
	fprintf(stderr, "%s\n", buf);
	fflush(stderr);
}


// NS_M18_VM_POSTPUBLISH_CONTINUATION_TUPLE=1 -- #1148 occurrence key.
//
// The post-RFI stream reaches 5000ef00 on both rigs, but it is recurrent on the
// oracle.  A bare PC therefore cannot identify the same visit.  Retain a small
// read-only tuple at this exact DR boundary so an A7 return address can pair
// occurrences without treating an arbitrary stream ordinal as a causal clock.
// This deliberately requires the existing receipt and the DR-live predicate:
// a stale r24 during native PPC work must not become a fake VM continuation.
static int s_vm_postpublish_tuple_state = -1;
static uint32_t s_vm_postpublish_tuple_hits;
static uint32_t s_vm_postpublish_tuple_kept;
static uint32_t s_vm_postpublish_tuple_dropped;
static uint64_t s_vm_postpublish_tuple_live_samples;
static const uint32_t kVmPostpublishTupleCap = 16;

static void ns_vm_postpublish_tuple_summary(void) {
	if (s_vm_postpublish_tuple_state != 1)
		return;
	fprintf(stderr,
	        "[VM-CONTINUATION-TUPLE] summary target=5000ef00 postanchor-live-samples=%llu "
	        "target-hits=%u kept=%u dropped=%u cap=%u (read-only; boundary samples, not retirements)\n",
	        (unsigned long long)s_vm_postpublish_tuple_live_samples,
	        s_vm_postpublish_tuple_hits, s_vm_postpublish_tuple_kept,
	        s_vm_postpublish_tuple_dropped, kVmPostpublishTupleCap);
	fflush(stderr);
}

void ns_vm_postpublish_continuation_tuple(powerpc_registers *regs,
	                                                      uint32_t r24, uint32_t bpc) {
	if (__builtin_expect(s_vm_postpublish_tuple_state < 0, false)) {
		const char *e = getenv("NS_M18_VM_POSTPUBLISH_CONTINUATION_TUPLE");
		s_vm_postpublish_tuple_state = (e && !strcmp(e, "1")) ? 1 : 0;
		if (s_vm_postpublish_tuple_state == 1) {
			fprintf(stderr,
			        "[VM-CONTINUATION-TUPLE] armed target=5000ef00 cap=%u "
			        "(requires authenticated postpublish receipt and live DR arena)\n",
			        kVmPostpublishTupleCap);
			atexit(ns_vm_postpublish_tuple_summary);
		}
	}
	if (s_vm_postpublish_tuple_state != 1 ||
	    !ns_m18_vm_postpublish_receipt_postanchor_active() || !ns_dr_r24_live(bpc))
		return;
	++s_vm_postpublish_tuple_live_samples;
	if (r24 != 0x5000ef00u || !regs)
		return;
	++s_vm_postpublish_tuple_hits;
	if (s_vm_postpublish_tuple_kept >= kVmPostpublishTupleCap) {
		++s_vm_postpublish_tuple_dropped;
		return;
	}
	++s_vm_postpublish_tuple_kept;
	const uint32_t a7 = (uint32_t)regs->gpr[1];
	/* A stack return may be unaligned, but it must be ordinary RAM.  Refuse
	 * MMIO and every other realm rather than making a diagnostic read observable
	 * to a device or asserting that an unavailable word was zero. */
	const bool return_available = !vm_is_mmio(a7) && a7 >= guest_min_valid_addr(RAMBase) &&   // #1173: guest_ptr_bounds.h floor
	        (uint64_t)a7 + 4u <= (uint64_t)RAMBase + RAMSize;
	const uint32_t return_long = return_available ? vm_read_memory_4(a7) : 0;
	fprintf(stderr,
	        "[VM-CONTINUATION-TUPLE] hit=%u kept=%u r24=%08x bpc=%08x a7=%08x "
	        "return-long-at-a7=%s%08x (authenticated postpublish; live DR; boundary sample)\n",
	        s_vm_postpublish_tuple_hits, s_vm_postpublish_tuple_kept, r24, bpc, a7,
	        return_available ? "" : "UNAVAILABLE ", return_long);
	fflush(stderr);
}

// ===========================================================================
// S48 (#48) FM-1 HOOK-POINT GATE recon (NS_M18_NR_DUMP + NS_M18_NDRV_TRACE,
// default-off, HEAVY-only). Assembled from worktree-s40-nr-dumper +
// s40/stageA-ndrv-trace into this worktree so a SINGLE boot answers the Leg-A
// red-team question: does a node created at the OP_INSTALL_DRIVERS smoke hook
// appear in the loader 0x50001980 descendant walk and get 'ndrv'-queried?
//   [S40-NR]   = every node the loader's RegistryEntryIterate returns (the walk)
//   [S40-WALK] = every node the loader passes to GetNamedResource('ndrv', name)
// Both hook the loader's own DR PCs (r24); they fire only when the loader walks.
// ===========================================================================

// [S40-NR] full descendant-walk dumper. Hook PC = 0x50001a20 (post the per-node
// RegistryPropertyGet(entry,"driver,...") trap-return); -$a4(a6) = node "name",
// d0 (gpr[8]) = driver-get result (0=noErr => inline driver PRESENT => SKIP).
void ns_m18_nr_dump(powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_NR_DUMP");
		gate = (o && *o && *o != '0' && ns_m18_natmem_emu_base) ? 1 : 0; }
	if (gate != 1) return;
	static uint32_t iters = 0;
	if (r->gpr[24] == 0x500019b6u) { iters++; return; }   // RegistryEntryIterate
	if (r->gpr[24] != 0x50001a20u) return;                // post driver-get trap-return
	static uint32_t n = 0; n++;
	uint32_t a6   = r->gpr[22];
	uint32_t d0   = r->gpr[8] & 0xffff;
	uint32_t nameea = a6 - 0xa4;
	unsigned char *p = (unsigned char *)ns_m18_guest_host_addr(nameea);
	char nm[64]; int L = 0;
	for (; L < 60 && p[L]; L++) { unsigned char c = p[L]; nm[L] = (c >= 32 && c < 127) ? c : '.'; }
	nm[L] = 0;
	fprintf(stderr, "[S40-NR] node #%u (iterate#%u) name=\"%s\" inline-driver=%s (d0=%04x)%s\n",
	        n, iters, nm, (d0 == 0) ? "PRESENT->SKIP" : "absent->by-name", d0,
	        (strstr(nm, "ata") || strstr(nm, "disk") || strstr(nm, "scsi") ||
	         strstr(nm, "ide") || strstr(nm, "blk") || strstr(nm, "smoke")) ? "   <<< TEST/STORAGE NODE" : "");
}

// [S48-WILDTRAP] (#48 option Y, NS_M18_WILDTRAP ∧ NewWorld, default-off) — pin the
// CLEAN→WILD transition that lands the boot in 0x1006xxxx zero-RAM (the 0x10066722 loop).
// The NS_DR_R24_RING dumps only the TERMINAL state at exit; this latches the FIRST time the
// 68k PC (gpr[24]) enters the wild RAM window [0x10000000,0x10100000) and one-shot dumps the
// preceding raw 68k-PC trail (the last legit ROM block whose tail rts/jmp went wild = the
// corruption site) + the live a7 candidates (gpr[1]/gpr[23]) + a stack window at each. Read-
// only diagnostic; gate-off byte-identical. Disasm the newest non-wild trail PC to name the
// instruction that produced the bad return address / wild branch.
void ns_m18_wildtrap(powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_WILDTRAP");
		gate = (o && *o && *o != '0' && ns_m18_natmem_emu_base && MachineProfileIsNewWorld()) ? 1 : 0; }
	if (gate != 1) return;
	enum { WT_N = 64, WT_WILD = 12 };
	static uint32_t trail[WT_N];
	static uint32_t widx = 0;
	static int latched = 0;           // 0=arming, 1=collecting stride PCs, 2=done
	static uint32_t wildpc[WT_WILD];
	static uint32_t nwild = 0;
	uint32_t pc = r->gpr[24];
	// NOTE: 0x1004bxxx is LEGIT loaded 68k System-heap code (runs+returns) — the actual wall
	// is the 0x1006xxxx zero region (ring: 0x10064f88/0x10066722 → 00000000). Narrow to it.
	int wild = (pc >= 0x10060000u && pc < 0x10070000u);
	if (latched == 2) return;
	// ROOT-A/B stride discriminator: after the first wild entry, record the next wild PCs.
	// 12-byte/4-aligned stride => arena running a PPC fragment AS 68k (ROOT-B MixedMode
	// desync); varied 68k-ish stride => ROOT-A (garbage / fragment never loaded).
	if (latched == 1) {
		if (nwild < WT_WILD) wildpc[nwild++] = pc;
		if (nwild >= WT_WILD) {
			latched = 2;
			fprintf(stderr, "[S48-WILDTRAP] first %u wild PCs (stride):", nwild);
			for (uint32_t i = 0; i < nwild; i++)
				fprintf(stderr, " %08x(%+d)", wildpc[i], i ? (int32_t)(wildpc[i]-wildpc[i-1]) : 0);
			fprintf(stderr, "\n[S48-WILDTRAP] wildpc[0]&3=%u (0 + uniform +12 => PPC-as-68k ROOT-B; varied => ROOT-A)\n", wildpc[0] & 3);
			fflush(stderr);
		}
		return;
	}
	if (!wild) { trail[widx % WT_N] = pc; widx++; return; }
	// First wild entry — freeze and dump the trail (oldest first, newest = the block that
	// jumped wild) + stack + a MEMORY WINDOW at the wild target (disasm offline as PPC vs 68k
	// to settle ROOT-A garbage/zero vs ROOT-B real-PPC-fragment).
	latched = 1;
	wildpc[nwild++] = pc;
	trail[widx % WT_N] = pc; widx++;
	uint32_t n = widx < WT_N ? widx : WT_N;
	uint32_t start = widx < WT_N ? 0 : widx;
	fprintf(stderr, "[S48-WILDTRAP] FIRST wild 68k PC=%08x; preceding %u-block trail (oldest first, newest=wild):\n", pc, n);
	for (uint32_t i = 0; i < n; i++) {
		uint32_t p = trail[(start + i) % WT_N];
		const char *sym = ns_m18_symbolize(p);
		fprintf(stderr, "  [%2u] %08x  %s\n", i, p, sym ? sym : "");
	}
	// Memory window at the wild target (16 words = 64 bytes from pc&~1, the jsr-target region).
	fprintf(stderr, "[S48-WILDTRAP] mem@%08x (jsr target; disasm as PPC and 68k):", pc & ~1u);
	for (int i = 0; i < 16; i++) {
		uint32_t ea = (pc & ~1u) + i*4;
		uint32_t w = (ea < 0x3000 && ns_m18_natmem_emu_base)
		    ? __builtin_bswap32(*(volatile uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + ea))
		    : __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ea));
		fprintf(stderr, " %08x", w);
	}
	fprintf(stderr, "\n");
	// a7 candidates + stack windows (read low/high RAM via the EMU page for <0x3000).
	for (int which = 0; which < 2; which++) {
		uint32_t a7 = which ? r->gpr[23] : r->gpr[1];
		fprintf(stderr, "[S48-WILDTRAP] %s=%08x stack:", which ? "gpr23(A7?)" : "gpr1(A7?)", a7);
		for (int i = 0; i < 12; i++) {
			uint32_t ea = a7 + i*4;
			uint32_t w = (ea < 0x3000 && ns_m18_natmem_emu_base)
			    ? __builtin_bswap32(*(volatile uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + ea))
			    : __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ea));
			fprintf(stderr, " %08x", w);
		}
		fprintf(stderr, "\n");
	}
	fflush(stderr);
}

// NS_M18_EXC_TRAP (#63/#436/#1253, NewWorld, default-off) samples r24 at
// selected PPC block boundaries. Range membership is not an authenticated fault:
// the later-ROM band admitted #1253's benign installer sample at 0x50004912.
// Native excursions can leave stale r24; the previous sample is not necessarily
// a caller or faulting PC. A-line SysError visibility is not established by this
// hook. Preserve raw values and legacy tags, but explicitly report UNKNOWN provenance.
// docs/AGENT-CONTEXT.md also forbids treating r24 as a per-instruction PC or
// deriving a leader with a fixed subtraction.
// Exact v02.13 uses a different band behind RomCompatIsV0213(); neither band is a
// cross-ROM semantic identity. Existing caps, predicates and guest reads are unchanged.
void ns_m18_excentry(powerpc_registers *r, uint32_t ppc_pc) {
	static bool vm_tail_writer_dumped = false;
	if (!vm_tail_writer_dumped && ppc_pc == 0x10097160u &&
	    r->gpr[4] >= 0x10458000u && r->gpr[4] < 0x1045c000u) {
		vm_tail_writer_dumped = true;
		fprintf(stderr, "[EXC-ENTRY VM-TAIL-WRITER] pc=%08x msr=%08x dr=%u r3=%08x r4=%08x "
		        "r5=%08x r6=%08x r8=%08x lr=%08x code=", ppc_pc,
		        (unsigned)r->msr, (unsigned)((r->msr >> 4) & 1u),
		        (unsigned)r->gpr[3], (unsigned)r->gpr[4], (unsigned)r->gpr[5],
		        (unsigned)r->gpr[6], (unsigned)r->gpr[8], (unsigned)r->lr);
		for (uint32_t i = 0; i < 12u; ++i)
			fprintf(stderr, "%08x%s", ns_m18_bootstate_read32(0x10097160u + i * 4u),
			        i == 11u ? "" : "/");
		fprintf(stderr, "\n");
	}
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_EXC_TRAP");
		gate = (o && *o && *o != '0' && MachineProfileIsNewWorld()) ? 1 : 0; }
	if (gate != 1) return;
	static uint32_t prev = 0;
	static uint32_t prev_ppc = 0;   /* PPC block PC beside the previous raw r24 sample. */
	static uint32_t prev_d0 = 0;
	static uint32_t prev_d2 = 0;
	static uint32_t prev_a7 = 0;
	static int hits = 0;
	static int syserr_hits = 0;     /* #63/#436: separate budget for the family-specific exception range
	                                 * so early native-excursion ->0/->1 samples (which exhaust
	                                 * `hits`) do not starve a later range-edge sample. */
	static int cte_hits = 0;
	/* The 9.2.1 System's `boot` id 3 relocates to 0x100bafc4 on the sealed
	 * v02.13 profile; resource offset 0x0404 is `_SysError($63)`, so r24 holds
	 * 0x100bb3ca after fetching that two-byte A-line word.  The ordinary r24
	 * ring is millions of entries old by the time the serial monitor exits and
	 * the A-trap dispatcher hides the resource caller from the SysError edge.
	 * Retain only the preceding 64 changed-r24 arena-dispatch samples and dump
	 * them at the exact resource seam.  Keeping this under NS_M18_EXC_TRAP and
	 * the exact ROM identity prevents the address from becoming a family-wide
	 * contract; on different media the loaded-resource address is simply inert.
	 * Capture-only: no guest register, memory, trap result, or control flow is
	 * changed. */
	static uint32_t boot3_trail[64] = {};
	static uint32_t boot3_trail_next = 0;
	static uint32_t boot3_trail_count = 0;
	static bool boot3_trail_dumped = false;
	struct Boot3BridgeCall { uint32_t target, result; bool returned; };
	static Boot3BridgeCall boot3_bridge[8] = {};
	static uint32_t boot3_bridge_next = 0;
	/* Liveness, in the NS_M18_DECODE_TRACE idiom. Both seams below are
	 * timing-dependent arms: a run can legitimately take the other one and print
	 * nothing. Without a self-report, that silence is indistinguishable from a
	 * tracer that never armed, and "no [V0213-BOOT3-*] line" reads as a measured
	 * zero when it is only an unmeasured one — the exact mistake this file's
	 * probe-blindness notes exist to prevent. One-shot prints, so the hot
	 * excentry path pays a predictable branch and nothing else. */
	static bool boot3_armed_announced = false;
	/* Update on every call before any cap so the adjacent raw sample is not stale. */
	uint32_t cur = r->gpr[24];
	uint32_t p = prev; prev = cur;
	uint32_t pp = prev_ppc; prev_ppc = ppc_pc;
	uint32_t pd0 = prev_d0; prev_d0 = r->gpr[8];
	uint32_t pd2 = prev_d2; prev_d2 = r->gpr[10];
	uint32_t pa7 = prev_a7; prev_a7 = r->gpr[1];
	/* C5/VM allocator discriminator: this observer runs at the broad legacy-JIT
	 * sample boundary, unlike the payload-scoped observer.  Capture the insertion
	 * arguments before any list write, but only when one argument is the observed
	 * low coordinate 0x80.  Read-only and capped; it cannot manufacture a node. */
	if (cur == 0x50035a82u || cur == 0x50035a84u) {
		static unsigned low_insert_hits = 0;
		const bool linked = cur == 0x50035a84u;
		const uint32_t base = linked ? r->gpr[22] : r->gpr[1];
		auto rd = [](uint32_t ga) -> uint32_t {
			return __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ga));
		};
		const uint32_t ret = rd(base + (linked ? 4u : 0u));
		const uint32_t node = rd(base + (linked ? 8u : 4u));
		const uint32_t pred = rd(base + (linked ? 12u : 8u));
		const uint32_t succ = rd(base + (linked ? 16u : 12u));
		if ((node == 0x80u || pred == 0x80u || succ == 0x80u) &&
		    low_insert_hits++ < 2u) {
			fprintf(stderr,
			        "[EXC-ENTRY FIGMENT-LOW-INSERT] hit=%u boundary=%08x "
			        "caller=%08x frame=%08x new=%08x pred=%08x succ=%08x "
			        "newmeta=%08x/%08x/%08x/%08x/%08x "
			        "a0-a6=%08x/%08x/%08x/%08x/%08x/%08x/%08x\n",
			        low_insert_hits, cur, ret, base, node, pred, succ,
			        rd(node), rd(node + 4u), rd(node + 8u), rd(node + 12u),
			        rd(node + 28u), (uint32_t)r->gpr[16],
			        (uint32_t)r->gpr[17], (uint32_t)r->gpr[18],
			        (uint32_t)r->gpr[19], (uint32_t)r->gpr[20],
			        (uint32_t)r->gpr[21], (uint32_t)r->gpr[22]);
		}
	}
	if (cur == 0x102b520au) {
		static bool dumped = false;
		if (!dumped) {
			dumped = true;
			auto emu16 = [](uint32_t ga) -> uint16_t {
				return __builtin_bswap16(*(const uint16_t *)(uintptr_t)(ns_m18_natmem_emu_base + ga));
			};
			auto emu32 = [](uint32_t ga) -> uint32_t {
				return __builtin_bswap32(*(const uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + ga));
			};
			fprintf(stderr, "[EXC-ENTRY VM-NATIVE-WRITER] pc=%08x code=", cur);
			for (uint32_t ea = cur - 24u; ea < cur + 8u; ea += 2u)
				fprintf(stderr, "%04x%s", emu16(ea),
				        ea + 2u == cur + 8u ? "" : "/");
			fprintf(stderr,
			        " d0=%08x d1=%08x d2=%08x a0=%08x a1=%08x a2=%08x "
			        "a3=%08x a4=%08x a5=%08x a6=%08x sp=%08x "
			        "stack=%08x/%08x/%08x/%08x\n",
			        (uint32_t)r->gpr[8], (uint32_t)r->gpr[9],
			        (uint32_t)r->gpr[10], (uint32_t)r->gpr[16],
			        (uint32_t)r->gpr[17], (uint32_t)r->gpr[18],
			        (uint32_t)r->gpr[19], (uint32_t)r->gpr[20],
			        (uint32_t)r->gpr[21], (uint32_t)r->gpr[22],
			        (uint32_t)r->gpr[1],
			        emu32(r->gpr[1]),
			        emu32(r->gpr[1] + 4u),
			        emu32(r->gpr[1] + 8u),
			        emu32(r->gpr[1] + 12u));
		}
	}
	const bool v0213 = RomCompatIsV0213();
	const bool genuine_68k = ppc_pc >= 0x68060000u && ppc_pc < 0x68070000u;
	if (v0213 && genuine_68k && cur != p) {
		if (!boot3_armed_announced) {
			boot3_armed_announced = true;
			fprintf(stderr, "[V0213-BOOT3-ARMED] exact-v02.13 68k trail observer live "
			        "(first arena dispatch pc=%08x); absence of a later "
			        "[V0213-BOOT3-*] line is a certified other-arm result, not an "
			        "unarmed observer\n", (unsigned)cur);
		}
		/* v02.13's generic 68k-to-native call bridge computes its target from
		 * A2 plus a signed word offset in D1, then returns with the callee's
		 * result in D0.  Retain that pair only until the exact loaded `boot` id
		 * 3 audit seam below.  This tells us which native routine produced the
		 * audit word; treating every visit to this 294-call bridge alike would
		 * attach an unrelated return to the failure.  These ROM and loaded-System
		 * addresses are deliberately exact-family diagnostics, never a portable
		 * compatibility rule. */
		if (cur == 0x50069f00u) {
			Boot3BridgeCall &call = boot3_bridge[boot3_bridge_next++ & 7u];
			call.target = r->gpr[18] + (int16_t)r->gpr[9];
			call.result = 0;
			call.returned = false;
		} else if (cur == 0x50069f0cu && boot3_bridge_next != 0) {
			Boot3BridgeCall &call = boot3_bridge[(boot3_bridge_next - 1u) & 7u];
			call.result = r->gpr[8];
			call.returned = true;
		}
		boot3_trail[boot3_trail_next++ & 63u] = cur;
		if (boot3_trail_count < 64u)
			++boot3_trail_count;
		if (cur == 0x100bb3cau && !boot3_trail_dumped) {
			boot3_trail_dumped = true;
			fprintf(stderr, "[V0213-BOOT3-$63] trail=%u", boot3_trail_count);
			const uint32_t first = boot3_trail_next - boot3_trail_count;
			for (uint32_t i = 0; i < boot3_trail_count; ++i)
				fprintf(stderr, " %08x", boot3_trail[(first + i) & 63u]);
			fprintf(stderr, " d0=%08x d1=%08x d6=%08x d7=%08x a4=%08x a6=%08x a7=%08x",
			        (unsigned)r->gpr[8], (unsigned)r->gpr[9], (unsigned)r->gpr[14],
			        (unsigned)r->gpr[15], (unsigned)r->gpr[20],
			        (unsigned)r->gpr[22], (unsigned)r->gpr[1]);
			const uint32_t bridge_count = boot3_bridge_next < 8u ? boot3_bridge_next : 8u;
			const uint32_t bridge_first = boot3_bridge_next - bridge_count;
			fprintf(stderr, " bridge-calls=%u", bridge_count);
			for (uint32_t i = 0; i < bridge_count; ++i) {
				const Boot3BridgeCall &call = boot3_bridge[(bridge_first + i) & 7u];
				fprintf(stderr, " {%08x->%08x%s}", call.target, call.result,
				        call.returned ? "" : ",no-return");
			}
			/* Dump the audit's own instruction words around the seam. Register
			 * state alone cannot say which instruction produced d6; this tree's
			 * standing rule is to disassemble the actual code first. The window
			 * spans the last bridge target (0x100bb3b0) through the seam itself,
			 * so the error path can be decoded offline as 68k rather than guessed
			 * from the trail order. Loaded-System addresses are exact-media facts,
			 * and the null-checked reader keeps an unmapped page from faulting. */
			fprintf(stderr, " code@100bb3a0:");
			for (uint32_t i = 0; i < 20; ++i)
				fprintf(stderr, " %08x",
				        (unsigned)ns_m18_zone_rdword(0x100bb3a0u + i * 4u));
			fprintf(stderr, "\n");
		}
	}
	const uint32_t exc_first = v0213 ? 0x50007ce0u : 0x50004640u;
	const uint32_t exc_last  = v0213 ? 0x500080b8u : 0x50004ab8u;
	bool cur_exc  = (cur >= exc_first && cur <= exc_last);
	bool prev_exc = (p   >= exc_first && p   <= exc_last);
	/* v02.13 can terminate in the ROM's Software Translation Manager / Code
	 * Translation Engine diagnostic monitor (the embedded version strings and
	 * serial command loop live at 0x500bb434..0x500bbd20). That loop is another
	 * sink, not an explanation. Latch its outside-to-inside edge so the preceding
	 * raw sample is retained before millions of monitor polls
	 * overwrite the ordinary r24 ring. These addresses are exact-family facts. */
	const bool cur_cte = v0213 && cur >= 0x500bb434u && cur <= 0x500bbd20u;
	const bool prev_cte = v0213 && p >= 0x500bb434u && p <= 0x500bbd20u;
	if (cur_cte && !prev_cte && cur != p && cte_hits < 4) {
		++cte_hits;
		fprintf(stderr, "[EXC-ENTRY CTE] family=v02.13 prev_r24_raw=%08x current_r24_raw=%08x  "
		        "prevPPC=%08x thisPPC=%08x prev-d0=%08x prev-d2=%08x "
		        "prev-a7=%08x current-a7=%08x lr=%08x "
		        "observation=cte-range-edge pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN\n",
		        p, cur, pp, ppc_pc, pd0, pd2, pa7,
		        (unsigned)r->gpr[1], (unsigned)r->lr);
	}
	bool sys_entry = cur_exc && !prev_exc && cur != p;
	if (sys_entry && syserr_hits < 6) {
		syserr_hits++;
		auto sys_rd = [](uint32_t ga) -> uint32_t {
			return __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ga)); };
		const uint32_t sys_a7 = r->gpr[1];
		const uint32_t frame0 = sys_rd(sys_a7);
		const uint32_t frame1 = sys_rd(sys_a7 + 4);
		const uint32_t saved_pc = ((frame0 & 0xffffu) << 16) | (frame1 >> 16);
		const uint16_t frame_vector = (uint16_t)frame1;
		const uint32_t sys_edp = r->gpr[31];
		/* Registers may belong to native/A-trap glue. Stack words and decoded bit
		 * slices are retained without authenticating a hardware/call frame. This
		 * receipt alone cannot distinguish installer, fault, or ordinary call. */
		fprintf(stderr, "[EXC-ENTRY SYSERR] family=%s prev_r24_raw=%08x current_r24_raw=%08x  prevPPC=%08x thisPPC=%08x "
		        "prev-d0=%08x prev-d2=%08x prev-a7=%08x current-a7=%08x lr=%08x "
		        "stack=[%08x %08x %08x %08x] frame_pc_bits=%08x frame_vec_bits=%04x frame_format=UNKNOWN "
		        "r31=%08x slot968=%08x lm2c=%08x "
		        "observation=exception-range-edge pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN legacy_tag=SYSERR\n",
		        v0213 ? "v02.13" : "later", p, cur, pp, ppc_pc,
		        pd0, pd2, pa7, sys_a7, (unsigned)r->lr,
		        frame0, frame1, sys_rd(sys_a7 + 8), sys_rd(sys_a7 + 12),
		        saved_pc, frame_vector, sys_edp,
		        ns_m18_bootstate_read32(sys_edp + 0x968u), sys_rd(0x2cu));
		/* A selector-created VM mapping has two legitimate views of the same guest
		 * number.  When the raw frame-PC bits name that interval, dump both views
		 * before later guest activity can reuse the block.  This compares the views
		 * without upgrading the unauthenticated frame bits to a fault origin. */
		if (frame_vector == 0x0010u && guest_range_ok(saved_pc, RAMBase, 0x11000000u)) {   // #1173: guest_ptr_bounds.h
			const uint32_t base = (saved_pc - 16u) & ~3u;
			fprintf(stderr, "[EXC-ENTRY ILLEGAL-VIEWS] pc=%08x base=%08x natmem=", saved_pc, base);
			for (uint32_t i = 0; i < 8u; ++i)
				fprintf(stderr, "%08x%s", ns_m18_bootstate_read32(base + i * 4u),
				        i == 7u ? "" : "/");
			fprintf(stderr, " emu=");
			for (uint32_t i = 0; i < 8u; ++i) {
				const uint32_t ea = base + i * 4u;
				const uint32_t word = __builtin_bswap32(*(const uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + ea));
				fprintf(stderr, "%08x%s", word, i == 7u ? "" : "/");
			}
			fprintf(stderr, "\n");
		}
	}
	if (hits >= 8) return;
	bool entry = (cur_exc && !prev_exc) || (cur < 0x1000u && p >= 0x1000u);
	if (!entry || cur == p) return;
	hits++;
	uint32_t a7 = r->gpr[1];
	uint32_t s[6];
	for (int i = 0; i < 6; i++)
		s[i] = __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(a7 + i*4));
	fprintf(stderr, "[EXC-ENTRY #%d] prev_r24_raw=%08x current_r24_raw=%08x  a7=%08x "
	        "stack=[%08x %08x %08x %08x %08x %08x] observation=range-or-low-r24-edge pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN\n"
	        "  d0=%08x d1=%08x a0=%08x a1=%08x a5=%08x a6=%08x lr=%08x ctr=%08x\n",
	        hits, p, cur, a7, s[0], s[1], s[2], s[3], s[4], s[5],
	        (unsigned)r->gpr[8], (unsigned)r->gpr[9], (unsigned)r->gpr[16],
	        (unsigned)r->gpr[17], (unsigned)r->gpr[21], (unsigned)r->gpr[22],
	        (unsigned)r->lr, (unsigned)r->ctr);
	/* #63 architect (build i63-mmsave): at the MixedMode native->68k wild-to-0
	 * transition (cur==0 && origin==0x10066722, the $FE01 return site), also dump
	 * LA_EmulatorData (r31) MixedMode save/restore fields + the ECB MM save-record
	 * pool, to distinguish OUTBOUND-save-failed vs INBOUND-restore-from-unprovisioned.
	 * Capture-only; same default-off gate. r31 = LA_EmulatorData (forge EDP 0x68fff000);
	 * ECB = r31 & ~0xfff (the EDP sits at ECB+0x1000 on the forge layout, so ECB = EDP-0x1000). */
	/* Legacy low-r24 sampling filter, retained unchanged. This hardcoded PPC
	 * window is not opcode/dispatch authentication; WALK-REAL is a legacy tag,
	 * not proof of a fatal fetch or of benign execution outside that window. */
	if (cur < 0x20u) {
		bool real_68k_fetch = (ppc_pc >= 0x68060000u && ppc_pc < 0x68070000u);
		if (real_68k_fetch) {
			static int walk_hits = 0;
			if (walk_hits++ < 32)
				fprintf(stderr, "[EXC-ENTRY WALK-REAL] prev_r24_raw=%08x current_r24_raw=%08x  prevPPC=%08x thisPPC=%08x "
				        "lr=%08x a7=%08x a4=%08x  observation=low-r24-sample pc_provenance=UNKNOWN fault_origin=UNKNOWN caller=UNKNOWN legacy_tag=WALK-REAL\n",
				        p, cur, pp, ppc_pc, (unsigned)r->lr, (unsigned)r->gpr[1],
				        (unsigned)r->gpr[20]);
		}
	}
	if (cur == 0u && p == 0x10066722u) {
		fprintf(stderr, "[EXC-ENTRY FE01PC] r24 %08x->%08x  PPC block running $FE01 (prev) = %08x  "
		        "this block PPC = %08x  r31(EDP)=%08x\n",
		        p, cur, pp, ppc_pc, (unsigned)r->gpr[31]);
		uint32_t edp = r->gpr[31];
		uint32_t ecb = edp - 0x1000u;
		auto rd = [](uint32_t ga) -> uint32_t {
			return __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ga)); };
		fprintf(stderr, "[EXC-ENTRY MMSAVE] EDP(r31)=%08x [EDP+0x6c]=%08x [EDP+0x68]=%08x "
		        "[EDP+0x814]=%08x [EDP+0x7fc]=%08x | ECB=%08x [ECB+0xe0]=%08x [ECB+0xe4]=%08x "
		        "[ECB+0xe8]=%08x [ECB+0xec]=%08x\n",
		        edp, rd(edp+0x6c), rd(edp+0x68), rd(edp+0x814), rd(edp+0x7fc),
		        ecb, rd(ecb+0xe0), rd(ecb+0xe4), rd(ecb+0xe8), rd(ecb+0xec));
	}
	fflush(stderr);
}

// NS_M18_NULLTARGET (#63 / reusable, NewWorld, default-off, capture-only) — the standing
// instrument for "guest control transfer to a NULL/low target the HEAVY environment never
// provisioned" faults (#63 = a MixedMode native→68k callback through a null fragment pointer;
// #48 = a 68k A-trap dispatch into a zero trap-slot). Fires when the DR's 68k PC (r24)
// transitions to < 0x1000 AND the running PPC block is a REAL 68k fetch (arena emulator code
// 0x68060000..0x6806ffff = the 68k dispatch loop + threaded tails) — i.e. the 68k GENUINELY
// jumped/returned to ~0 (a `jsr/jmp (aN)` or `rts` through a null pointer), NOT a stale-r24
// native excursion (PPC=0x500exxxx, which is benign — SUPPRESSED; see the R24-ring-contamination
// finding, FINDINGS-i63 UPDATE 5). Dumps the writer PPC pc + the FULL 68k register file + the
// 68k stack top so the NULL SOURCE is visible in one shot: which `aN`==0 (=> `jsr (aN)` through a
// null address reg) or `[a7]`==0 (=> `rts`/return to a null pushed address), plus the call chain
// for tracing WHERE that null was loaded (the next, milestone, step). Capture-only; first 8.
void ns_m18_nulltarget(powerpc_registers *r, uint32_t ppc_pc) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_NULLTARGET");
		gate = (o && *o && *o != '0' && MachineProfileIsNewWorld()) ? 1 : 0; }
	if (gate != 1) return;
	static uint32_t prev = 0, prev_ppc = 0;
	static int hits = 0;
	uint32_t cur = r->gpr[24];
	uint32_t p = prev; prev = cur;
	uint32_t pp = prev_ppc; prev_ppc = ppc_pc;
	/* Fire on ANY r24 high->low transition. The writerPPC tells the altitude:
	 *   writerPPC in 0x68060000..0x6806ffff = a REAL 68k jsr/jmp (aN)/rts through a null
	 *     (68k-side null — #48 family); the null source is a 68k aN / [a7] (dumped below).
	 *   writerPPC = 0x500exxxx (native glue) = a NATIVE->68k callback computed the null 68k
	 *     PC (#63 family); the null source is in the NATIVE PPC context (r3=RD/ctx, etc.).
	 * Both benign round-trip switches AND the fatal one show as r24->0; the FATAL one is the
	 * LAST before the park, so we log up to 16 and the tail is the fault. Capture-only. */
	/* #63 S3-Q2 (build i63-q2): the FATAL rts-to-low runs in the rts CONTINUATION block
	 * (arena 0x68067da0 = static 0x50367da0, `lha r27,0(r24)`); the early r24->1 events are
	 * native-excursion noise (prev-r24 = a stale 0x103ffaXX stack addr, writerPPC = the
	 * 0x680ff0xx dispatch-table region). Raise the cap and FLAG the real-rts case so the
	 * fatal one is not starved by the noise. real_rts = writerPPC in the dispatch-loop /
	 * rts-continuation window 0x68060000..0x6806ffff AND prev-r24 was a plausible 68k PC
	 * (>= 0x1000, i.e. a real fetch, not a stale data addr — though both pass p>=0x1000). */
	bool real_rts = (pp >= 0x68060000u && pp < 0x68070000u);
	/* FATAL-RTS capture: unconditional (no hits cap, no sampling) for the first 4 real-rts
	 * events where the resumed 68k PC is null/low.  Because rts increments a7 by 4 BEFORE
	 * this hook fires, the stack slot that HELD the bad return address is at [a7-4].
	 * Reports: target(cur), a7, absolute slot address (a7-4), its current value, a
	 * ±0x20-byte stack window, full 68k regs (a0-7, d0-7), and native PPC r3-r7/r30/r31/lr/ctr. */
	static int fatal_hits = 0;
	/* Narrow to cur==1 (the known fatal return PC) to skip zero-init noise at startup. */
	if (real_rts && cur == 1u && fatal_hits < 4) {
		fatal_hits++;
		auto frd = [](uint32_t ga) -> uint32_t {
			return __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ga)); };
		uint32_t fa7 = r->gpr[1];
		uint32_t slot_addr = fa7 - 4;
		uint32_t slot_val  = frd(slot_addr);
		fprintf(stderr,
		    "[FATAL-RTS #%d] cur(r24)=%08x  a7=%08x  slot_addr=%08x  slot_val=%08x"
		    "  writerPPC=%08x  prev-r24=%08x\n",
		    fatal_hits, cur, fa7, slot_addr, slot_val, pp, p);
		/* stack window [a7-0x20 .. a7+0x20] = 17 longs */
		fprintf(stderr, "  stack window (a7=%08x):\n", fa7);
		for (int wi = -8; wi <= 8; wi++) {
			uint32_t waddr = fa7 + (uint32_t)(wi * 4);
			fprintf(stderr, "    [%08x]%s = %08x\n",
			    waddr, (wi == -1) ? " <slot>" : (wi == 0) ? " <a7>  " : "       ",
			    frd(waddr));
		}
		/* 68k address registers (a0-a7 = gpr[16..23] in DR mapping) */
		fprintf(stderr,
		    "  68k a0-7: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    (unsigned)r->gpr[16],(unsigned)r->gpr[17],(unsigned)r->gpr[18],(unsigned)r->gpr[19],
		    (unsigned)r->gpr[20],(unsigned)r->gpr[21],(unsigned)r->gpr[22],(unsigned)r->gpr[1]);
		/* 68k data registers (d0-d7 = gpr[8..15] in DR mapping) */
		fprintf(stderr,
		    "  68k d0-7: %08x %08x %08x %08x %08x %08x %08x %08x\n",
		    (unsigned)r->gpr[8],(unsigned)r->gpr[9],(unsigned)r->gpr[10],(unsigned)r->gpr[11],
		    (unsigned)r->gpr[12],(unsigned)r->gpr[13],(unsigned)r->gpr[14],(unsigned)r->gpr[15]);
		/* native PPC context */
		fprintf(stderr,
		    "  native ppc: r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x r30=%08x r31=%08x lr=%08x ctr=%08x\n",
		    (unsigned)r->gpr[3],(unsigned)r->gpr[4],(unsigned)r->gpr[5],(unsigned)r->gpr[6],
		    (unsigned)r->gpr[7],(unsigned)r->gpr[30],(unsigned)r->gpr[31],
		    (unsigned)r->lr,(unsigned)r->ctr);
		fflush(stderr);
	}
	if (hits >= 40 || !(cur < 0x1000u && p >= 0x1000u)) return;
	hits++;
	auto rd = [](uint32_t ga) -> uint32_t {
		return __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(ga)); };
	uint32_t a7 = r->gpr[1];
	bool native_writer = (pp >= 0x500e0000u && pp < 0x50100000u);
	if (real_rts)
		fprintf(stderr, "[NULLTARGET REAL-RTS #%d] r24->%08x writerPPC=%08x prev-r24=%08x [a7]=%08x "
		        "(REAL 68k rts/jmp at low PC — candidate FATAL)\n",
		        hits, cur, pp, p, rd(a7));
	int null_an = -1;                       /* which aN held the null target (jsr/jmp (aN)) */
	for (int i = 0; i < 7; i++) if (r->gpr[16+i] < 0x1000u) { null_an = i; break; }
	fprintf(stderr,
	    "[NULLTARGET #%d] r24->%08x  writerPPC=%08x (%s) prev-r24=%08x  null_aN=a%d [a7]=%08x\n"
	    "  NATIVE ppc: r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x r12=%08x r30=%08x r31=%08x lr=%08x ctr=%08x\n"
	    "  68k a0-7: %08x %08x %08x %08x %08x %08x %08x %08x   d0-1=%08x %08x\n"
	    "  stack@a7: %08x %08x %08x %08x %08x %08x %08x %08x\n",
	    hits, cur, pp, native_writer ? "NATIVE->68k callback (#63 family)" : "68k jsr/rts (#48 family)",
	    p, null_an, rd(a7),
	    (unsigned)r->gpr[3],(unsigned)r->gpr[4],(unsigned)r->gpr[5],(unsigned)r->gpr[6],
	    (unsigned)r->gpr[7],(unsigned)r->gpr[12],(unsigned)r->gpr[30],(unsigned)r->gpr[31],
	    (unsigned)r->lr,(unsigned)r->ctr,
	    (unsigned)r->gpr[16],(unsigned)r->gpr[17],(unsigned)r->gpr[18],(unsigned)r->gpr[19],
	    (unsigned)r->gpr[20],(unsigned)r->gpr[21],(unsigned)r->gpr[22],(unsigned)r->gpr[1],
	    (unsigned)r->gpr[8],(unsigned)r->gpr[9],
	    rd(a7),rd(a7+4),rd(a7+8),rd(a7+12),rd(a7+16),rd(a7+20),rd(a7+24),rd(a7+28));
	fflush(stderr);
}

// [S76-NR-TRAP] (#76, NS_M18_NR_TRAP ∧ NewWorld, default-off, flip-last) — install the REAL
// $ABE9 NameRegistry trap handler so the boot's NameRegistry call resolves instead of dsCoreErr'ing.
// MEASURED ROOT (issue #76 Task-0, two-method, positive control): the terminal HEAVY wall is an
// UNIMPLEMENTED $ABE9 trap. The Toolbox trap-table slot for $ABE9, [0x1da4], holds the DEFAULT
// unimplemented-core handler 0x5000e12e (`movem.l …,$c30.w; moveq #$c,d0` = dsCoreErr 12 → SysError
// → Sad-Mac dead-spin 0x500047ae, HOT-PC 0x68067ed4 = its dispatch tail), NOT the real handler
// 0x5008d220 (present in ROM at NameRegistryLib+0x84, reachable via the already-resolved
// NameRegistryLib *(0x2054)=0x50005e00). Positive control: [0x1dac] ($ABEB)=0x50050f60 is a distinct
// INSTALLED handler ⇒ the table is real + selectively populated. The native $ABE9 install never ran
// because #37 NewWorld-SKIPPED the classic PatchNameRegistry EMUL_OP (it hung in FindLibSymbol's
// nested Execute68k) on the premise "native NameRegistry runs instead" — but the native install was
// never re-provided. This gate re-provides JUST the trap install (no hanging FindLibSymbol HLE),
// faithfully pointing $ABE9 at the REAL ROM handler — NOT a stubbed trap return / forged registry.
//
// TIMING (MEASURED #76, 2026-06-26): the trap table is built in two steps — cleared to 0xffffffff,
// then DEFAULT-FILLED to 0x5000e12e; nothing rewrites [0x1da4] after that. The [CFGINFO-MIRROR] glue
// seam (r24=0) fires too EARLY (its install is clobbered by the later default-fill). The de-risk's
// proposed key r24=0x500014e4 (the NameRegistry routine entry) was REFUTED by the reach latch
// (NS_M18_REACH=0x500014e4 → MISS; the 68k routine PC is never the r24 at an in-arena DR dispatch —
// the truth-protocol scout-mechanism-claim hazard). ⟹ anchor instead on the A-trap DISPATCHER
// r24=0x5000dfa2 (the archived #48 dispatcher captures prove it is hit thousands of times); $ABE9
// is an A-line trap so EVERY $abe9 routes through it and reads [0x1da4]. SELF-TIMED + positive
// control: install one-shot on the first dispatcher hit at which the slot ALREADY holds the default
// fill 0x5000e12e (guarantees we are after the default-fill; if an early trap runs pre-fill the slot
// reads 0xffffffff/0 and we skip). Since nothing rewrites [0x1da4] after the fill, installing on the
// first post-fill dispatcher hit is equivalent to installing right before the $abe9 — the table holds
// the real handler by the time the $abe9 dispatches. [0x1da4] is in LOWMEM_COHERENT [0..0x4000)
// (shared 68k↔PPC; the #76 baseline measured the IDENTITY pa and EMU-PAGE views identical), so
// ns_m18_guest_host_addr (EMU-page for <0x3000 = the 68k dispatcher's own view) is the coherent writer.
//
// POKE-LEDGER: FAITHFUL-leaning (#26 parallel) — installs the REAL ROM handler; retire-plan = run
// NameRegistryLib's own native init so it installs $ABE9 itself. The OF-DT→NameRegistry DATA
// population (NR-returns-empty) is the NEXT, separate wall, deferred behind this. Memory
// s76_abe9_trap_uninstalled.
#define NR_TRAP_DISPATCHER_R24  0x5000dfa2u  /* the 68k A-trap dispatcher (hit by every A-line trap incl. $abe9) */
#define NR_TRAP_VECTOR_EA       0x00001da4u  /* the $ABE9 Toolbox trap-table slot (low-mem, coherent) */
#define NR_TRAP_DEFAULT_FILL    0x5000e12eu  /* the unimplemented-core default handler (dsCoreErr 12) */
#define NR_TRAP_HANDLER         0x5008d220u  /* the real handler = NameRegistryLib+0x84 (present in ROM) */
void ns_m18_nr_trap(powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_NR_TRAP");
		gate = (o && *o && *o != '0' && MachineProfileIsNewWorld()) ? 1 : 0; }
	if (gate != 1) return;                                  /* gate-OFF: pure no-op */
	static bool installed = false;
	if (installed) return;                                  /* one-shot — short-circuits with zero reads after */
	if (r->gpr[24] != NR_TRAP_DISPATCHER_R24) return;       /* cheap r24 gate: only at the A-trap dispatcher */
	volatile uint32_t *p = (volatile uint32_t *)ns_m18_guest_host_addr(NR_TRAP_VECTOR_EA);
	uint32_t before = __builtin_bswap32(*p);
	if (before != NR_TRAP_DEFAULT_FILL) return;             /* not yet default-filled (or already ours) — wait */
	*p = __builtin_bswap32(NR_TRAP_HANDLER);
	installed = true;
	uint32_t after = __builtin_bswap32(*p);
	fprintf(stderr, "[S76-NR-TRAP] one-shot at r24=%08x: $ABE9 vector [%08x] %08x -> %08x "
	        "(install real NameRegistryLib handler; before==0x5000e12e = dsCoreErr default-fill)\n",
	        (unsigned)r->gpr[24], NR_TRAP_VECTOR_EA, before, after);
	fflush(stderr);
}

// [S101-CFM-CONNECT] (#101, NS_M18_CFM_CONNECT ^ NewWorld, default-off, flip-last) —
// Synthesize a full NRLib RoutineDescriptor in HEAVY DRAM and install it at [0x1da4].
// Trigger: r24 = A-trap dispatcher, [0x1da4] = _Unimplemented (default-fill after trap-table init).
// Action: builds 36 TVectors + 732-byte RoutineDescriptor in DRAM at 0x10300000/0x10300200;
//   each TVector points to a PPC noErr stub (ROM+0x2fd700) — POKE-classified interim.
// Acceptance gate: [0x1da4] points to a RoutineDescriptor with 0xAAFE header in DRAM.
// Retire-plan: replace stub TVectors with real NRLib ROM functions + synthesized RTOC
//   (when InterfaceLib/StdCLib RTOCs are measured in HEAVY via probe).
// RAM RD structure: header 0xAAFE ver=7 selectorInfo=0x89 count=36, 20-byte entries.
// TVector layout: {code=0x502fd700 (li r3,0;blr), rtoc=0} × 35 + TV[17]→0x502fd708 (nrNotFound),
// RoutineDescriptor: 732 bytes at DRAM[0x10300200..+0x2EB]. [0x1da4] = 0x10300200.
// procInfo/selector values lifted verbatim from QEMU 9.0.1 oracle (2026-06-30).
void ns_m18_cfm_connect(powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_CFM_CONNECT");
		gate = (o && *o && *o != '0' && MachineProfileIsNewWorld()) ? 1 : 0; }
	if (gate != 1) return;
	static bool installed = false;
	if (installed) return;
	if (r->gpr[24] != NR_TRAP_DISPATCHER_R24) return;
	volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)ns_m18_guest_host_addr(NR_TRAP_VECTOR_EA);
	uint32_t before = __builtin_bswap32(*p);
	if (before != NR_TRAP_DEFAULT_FILL) return;

	// ---- DIAGNOSTIC-ONLY WARNING (fires once, when this poke actually installs) ----
	// NS_M18_CFM_CONNECT forges the $ABE9 (NameRegistry) RoutineDescriptor so every selector
	// returns noErr. It exists to BISECT the boot ("what's past the $ABE9 wall?"), NOT to fix it.
	// NameRegistry is LOAD-BEARING on NewWorld (hardware enumeration, driver matching, display,
	// disk): a noErr-for-everything stub makes it LIE, so downstream consumers get empty results
	// and fail later, in a more confusing place. Any boot progress observed with this gate ON is
	// built on that lie and MUST NOT be reported as a real fix or landed as a resolution of #101.
	// Faithful path: run the real CFM registration for NameRegistryLib (producer 0x500dd560) so
	// the real prepare builds the real body. See docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md.
	fprintf(stderr,
	    "\n*** [S101-CFM-CONNECT] DIAGNOSTIC-ONLY POKE ACTIVE — do NOT ship results built on this. ***\n"
	    "    It forges $ABE9 to return noErr for every NameRegistry selector, which UNBLOCKS the\n"
	    "    dsCoreErr park but makes NameRegistry LIE (it is load-bearing: hw enumeration/drivers/\n"
	    "    display/disk). Use ONLY to bisect what is downstream of the $ABE9 wall. Faithful fix =\n"
	    "    run the real CFM registration for NameRegistryLib (0x500dd560). See the CFM publish contract.\n\n");
	fflush(stderr);

	// Write helper: guest EA → big-endian 32-bit write
	auto wm32 = [](uint32_t ea, uint32_t v) {
		*(volatile uint32_t *)(uintptr_t)ns_m18_guest_host_addr(ea) = __builtin_bswap32(v);
	};

	// PPC stubs live at ROM+0x2fd700 (written by rom_patches.cpp):
	//   +0: li r3, 0; blr          — noErr for most selectors
	//   +8: li r3, -5552; blr      — nrNotFound for iterator sel=11 (TV index 17)
	//       -5552 = nrNotFound; terminates RegistryEntryIterate loops immediately (empty NR)
	const uint32_t PPC_STUB_NOERR     = ROMBase + 0x2fd700u;
	const uint32_t PPC_STUB_NRNOTFOUND = ROMBase + 0x2fd708u;
	const uint32_t TV_BASE    = 0x10300000u;  // 36 TVectors × 8 bytes = 288 bytes
	const uint32_t RD_BASE    = 0x10300200u;  // RoutineDescriptor: 12 + 36×20 = 732 bytes

	// --- TVectors (36 × 8 bytes) — per-selector default return value ---
	// This scout has NO real NameRegistry tree behind it (the root [0x8a8] is empty/zero).
	// So the CORRECT default for any selector that SEARCHES / ITERATES / LOOKS UP an entry is
	// nrNotFound (-5553), NOT noErr: a noErr return on an empty tree makes the 68k caller believe
	// it got a valid (but zero) result and spin in a tight retry/iterate loop — observed as a
	// ~3.6M-event MMCB-MAP flood (dec_expiries stalled at 45). Returning nrNotFound lets those
	// loops terminate cleanly (MMCB-MAP -> 59, dec_expiries -> 3607, healthy). Non-search
	// selectors keep noErr. This is honest scaffolding for the default-OFF scout, NOT a result
	// forge — it reports "empty" truthfully. Retire the whole stub when real NRLib init runs.
	// s_nrnotfound[i] = true for the search/iterate/lookup selectors (index = rd_tab position):
	//   idx 8=sel 2 (EntryLookup), 10=sel 4 (EntrySearch), 14=sel 8 (IterateGet),
	//   15=sel 9 (Search), 16=sel 10 (SearchCreate), 17=sel 11 (Iterate),
	//   25=sel 19 (PropertyIterate), 28=sel 22 (CStrEntryLookup — the 0x68067ed4 lookup loop).
	static const bool s_nrnotfound[36] = {
		false, false, false, false, false, false,  // idx 0..5   (sel -6..-1)
		false, false, true,  false, true,  false,  // idx 6..11  (idx 8=sel2, 10=sel4)
		false, false, true,  true,  true,  true,   // idx 12..17 (idx 14=8,15=9,16=10,17=11)
		false, false, false, false, false, false,  // idx 18..23
		false, true,  false, false, true,  false,  // idx 24..29 (idx 25=19, 28=22)
		false, false, false, false, false, false,  // idx 30..35
	};
	for (int i = 0; i < 36; i++) {
		uint32_t stub = s_nrnotfound[i] ? PPC_STUB_NRNOTFOUND : PPC_STUB_NOERR;
		wm32(TV_BASE + (uint32_t)i*8 + 0, stub);
		wm32(TV_BASE + (uint32_t)i*8 + 4, 0x00000000u);    // rtoc (unused by stubs)
	}

	// --- RoutineDescriptor header (12 bytes) ---
	// magic=0xAAFE ver=7 flags=0 reserved1=0 reserved2=0 selectorInfo=0x89 count=36(0x24)
	wm32(RD_BASE + 0, 0xAAFE0700u);
	wm32(RD_BASE + 4, 0x00000000u);
	wm32(RD_BASE + 8, 0x00890024u);

	// --- 36 RoutineRecord entries (20 bytes each) ---
	// Fields: procInfo(4) reserved_ISA_flags(4) procDescriptor(4) reserved2(4) selector(4)
	// procInfo and selector values from QEMU 9.0.1 oracle; procDescriptor = TV_BASE+i*8.
	// ISA=1(PPC), routineFlags=0x000C → word at offset 4 = 0x0001000C
	static const struct { uint32_t proc_info; uint32_t sel; } rd_tab[36] = {
		{0x00003FF1u, (uint32_t)-6}, {0x000003F1u, (uint32_t)-5}, {0x00000FF1u, (uint32_t)-4},
		{0x000FFFF1u, (uint32_t)-3}, {0x000003E1u, (uint32_t)-2}, {0x000003E1u, (uint32_t)-1},
		{0x000000F1u,  0u}, {0x000003D1u,  1u}, {0x000003F1u,  2u}, {0x000000F1u,  3u},
		{0x00000FF1u,  4u}, {0x000000F1u,  5u}, {0x00000FF1u,  6u}, {0x000000F1u,  7u},
		{0x000000F1u,  8u}, {0x000003F1u,  9u}, {0x00003FF1u, 10u}, {0x000FFFF1u, 11u},
		{0x00000FF1u, 12u}, {0x000003F1u, 13u}, {0x00000FF1u, 14u}, {0x00003FF1u, 15u},
		{0x00003FF1u, 16u}, {0x000003F1u, 17u}, {0x00000FF1u, 18u}, {0x000003F1u, 19u},
		{0x000000F1u, 20u}, {0x00000FF1u, 21u}, {0x00000FF1u, 22u}, {0x00003FF1u, 23u},
		{0x00003FF1u, 24u}, {0x000003F1u, 25u}, {0x000003F1u, 26u}, {0x00000FF1u, 27u},
		{0x00000FF1u, 28u}, {0x0000FFF1u, 29u},
	};
	for (int i = 0; i < 36; i++) {
		uint32_t base = RD_BASE + 12u + (uint32_t)i * 20u;
		wm32(base +  0, rd_tab[i].proc_info);
		wm32(base +  4, 0x0001000Cu);              // reserved1=0, ISA=1(PPC), flags=0x000C
		wm32(base +  8, TV_BASE + (uint32_t)i*8); // procDescriptor → TVector[i]
		wm32(base + 12, 0x00000000u);              // reserved2
		wm32(base + 16, rd_tab[i].sel);            // selector
	}

	// Install [0x1da4] = RD_BASE (the $ABE9 RoutineDescriptor).
	//
	// DELIBERATELY we do NOT write [0x1a74] (the $ABE9 do-function / dispatcher pointer).
	// On a real boot NRLib's own PEF init (0x50181a50) writes BOTH [0x1da4] and [0x1a74]
	// (oracle: same PC 0x68061074; real [0x1a74] = 0x0063f64c, the live NRLib dispatcher).
	// The milestone acceptance gate is exactly `[0x1a74] != 0x5008d29c (ROM default)` — it is
	// designed to be UN-FORGEABLE: only the real producer running can satisfy it. Writing a
	// placeholder (e.g. TV_BASE) here would make the gate pass without the real init having run,
	// i.e. it would GAME the gate and destroy its meaning. That is forbidden (truth protocol).
	// So this scout leaves [0x1a74] untouched: it unblocks the $ABE9 *dispatch* (RD present) for
	// downstream exploration, and by construction it CANNOT pass the faithful acceptance gate —
	// which is correct. Retire this whole POKE when real NRLib init installs both cells itself.
	*p = __builtin_bswap32(RD_BASE);
	installed = true;
	fprintf(stderr, "[CFM-CONNECT] NRLib RD synthesized at DRAM %08x (TVs=%08x noErr=%08x nrNotFound=%08x)\n"
	        "  [%08x] %08x -> %08x (POKE; TV[17]=nrNotFound; retire=real NRLib+RTOC)\n",
	        RD_BASE, TV_BASE, PPC_STUB_NOERR, PPC_STUB_NRNOTFOUND, NR_TRAP_VECTOR_EA, before, RD_BASE);
	fflush(stderr);
}

// [S40-BRANCH] (#480) per-branch census of the by-name 'ndrv' loader body.
//
// WHY THIS EXISTS: the #480 investigation needed to know how far the loader at
// 0x50001980 actually gets for a node it does NOT skip, and the single
// [S40-WALK] probe at 0x50001a5e could not answer that. A zero there is
// ambiguous — it means EITHER "the loader never reaches GetNamedResource" OR
// "0x50001a5e is never a DR block leader, so the r24 hook is blind to it"
// (marker-absent != measured-0). One probe cannot separate those; a census of
// several PCs along the SAME straight-line branch can, because they must all
// fire together if the branch is taken and the instrument is sound.
//
// The PCs below are DISASM-GROUNDED (rom901.bin, 0x500019ec..0x50001a64) and lie
// on the fall-through path after the per-node
// RegistryPropertyGet(entry,"driver,AAPL,MacOS,PowerPC") comes back ABSENT:
//   0x50001a20  post-$abe9 sel 0x16 driver-prop-get  (every walked node)
//   0x50001a26  the beq that SKIPS the node when the inline driver is present
//   0x50001a36  return from the jsr 0x500011e0 name->Str255 conversion
//   0x50001a3a  post-$a994 CurResFile        } by-name branch, definitively
//   0x50001a42  post-$a998 UseResFile(0)     } past the skip test
//   0x50001a5e  post-$a820 GetNamedResource('ndrv', name)
//   0x50001a64  the bne that tests whether a resource came back
// Any PC that fires proves the branch was taken; any that stays at 0 while a
// LATER one fires proves that PC is simply not a dispatch leader (instrument
// blindness), not that the code did not run. Read-only, same NS_M18_NDRV_TRACE
// gate, atexit census, gate-off byte-identical.
static const struct { uint32_t pc; const char *what; } s_s40_branch_pcs[] = {
	{ 0x50001a20u, "post driver-prop-get (sel 0x16)" },
	{ 0x50001a26u, "beq -> SKIP node (inline driver present)" },
	{ 0x50001a36u, "post name->Str255 jsr" },
	{ 0x50001a3au, "post $a994 CurResFile" },
	{ 0x50001a42u, "post $a998 UseResFile(0)" },
	{ 0x50001a5eu, "post $a820 GetNamedResource('ndrv',name)" },
	{ 0x50001a64u, "bne -> resource found?" },
};
enum { S40_BRANCH_N = sizeof(s_s40_branch_pcs) / sizeof(s_s40_branch_pcs[0]) };
static uint32_t s_s40_branch_hits[S40_BRANCH_N];
static uint64_t s_s40_branch_calls = 0;   // post-gate invocations of the tracer

static void ns_m18_s40_branch_census(void) {
	// calls==0 means the tracer never ran at all (gate off, or the observer block
	// was never entered) — in that case EVERY zero below is meaningless. Print it
	// first so a dead instrument can never be mistaken for a measured zero.
	fprintf(stderr, "[S40-BRANCH] tracer invocations (post-gate)=%llu%s\n",
	        (unsigned long long)s_s40_branch_calls,
	        s_s40_branch_calls ? "" : "   <<< TRACER NEVER RAN — all counts below are meaningless");
	fprintf(stderr, "[S40-BRANCH] by-name 'ndrv' loader branch census (loader 0x50001980):\n");
	for (int i = 0; i < S40_BRANCH_N; i++)
		fprintf(stderr, "[S40-BRANCH]   %08x hits=%-6u %s%s\n",
		        s_s40_branch_pcs[i].pc, s_s40_branch_hits[i], s_s40_branch_pcs[i].what,
		        s_s40_branch_hits[i] ? "" : "   <<< ZERO (branch not taken OR PC not a DR leader)");
	fprintf(stderr, "[S40-BRANCH] READ: a ZERO with a LATER non-zero = instrument blindness at that PC,\n"
	                "[S40-BRANCH]   NOT proof the code did not run. All-zero after 0x50001a20 = the\n"
	                "[S40-BRANCH]   loader really does not reach the by-name GetNamedResource path.\n");
	fflush(stderr);
}

// Arm the census at startup rather than lazily from inside the tracer: a lazy
// arm can only register once the tracer has already run, so the one case we most
// need to see — "the tracer never ran" — would print nothing at all and look
// exactly like a clean boot. Armed here, the census always reports, and its
// invocation counter says whether its zeros mean anything.
void ns_m18_s40_branch_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_NDRV_TRACE");
	if (e && *e && strcmp(e, "0")) { armed = 1; atexit(ns_m18_s40_branch_census); }
	else armed = 0;
}

// [S40-WALK] GetNamedResource('ndrv', name) query enumeration. Pre-trap
// @0x50001a5e: [a7] = name Str255 ptr.
void ns_m18_ndrv_walk_trace(powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_NDRV_TRACE");
		gate = (o && *o && *o != '0' && ns_m18_natmem_emu_base) ? 1 : 0; }
	if (gate != 1) return;
	static uint32_t iters = 0, queries = 0;
	uint32_t pc = r->gpr[24];
	s_s40_branch_calls++;
	for (int i = 0; i < S40_BRANCH_N; i++)
		if (pc == s_s40_branch_pcs[i].pc) { s_s40_branch_hits[i]++; break; }
	if (pc == 0x500019b6u) { iters++; return; }
	if (pc == 0x50001a5eu) {
		uint32_t a7 = r->gpr[1];
		uint32_t nameptr = __builtin_bswap32(*(volatile uint32_t *)ns_m18_guest_host_addr(a7));
		unsigned char *p = (unsigned char *)ns_m18_guest_host_addr(nameptr);
		char nm[48]; int L = p[0]; if (L > 40) L = 40;
		for (int i = 0; i < L; i++) { unsigned char c = p[1 + i]; nm[i] = (c >= 32 && c < 127) ? c : '.'; }
		nm[L] = 0;
		queries++;
		fprintf(stderr, "[S40-WALK] query#%u (iterate#%u): GetNamedResource('ndrv', \"%s\") nameptr=%08x%s\n",
		        queries, iters, nm, nameptr,
		        (strstr(nm, "ata") || strstr(nm, "disk") || strstr(nm, "smoke")) ? "   <<< TEST/STORAGE QUERY" : "");
	}
}

// [GSL-CENSUS] (#480) NON-SAMPLING by-name GetSharedLibrary census.
//
// WHY THIS EXISTS: #480's surviving binding channel is the `cfrg`-registered CFM
// fragment (the guest's USB stack is 21 kImportLibraryCFrag members in the data
// fork of `Extensions:USB Device Extension`, headed by "USBOpenHCIDriver" — there
// is NO 'ndrv' resource in that file, so the ROM's by-name ndrv-resource loader
// 0x50001980 structurally cannot bind it; see
// docs/newworld-boot/USB-OHCI.md).
//
// The load-bearing question is therefore "does anything ever ASK for
// USBOpenHCIDriver by name?", and neither existing instrument can answer it:
//   * NS_M18_CFM_RESOLVE_LOG arms at the Phase-A resolver 0x500e58e8 and emits a
//     single transaction for the whole boot — its silence is blindness, not zero.
//   * NS_PROBE_PC=0x500df890 decodes the name correctly but samples
//     LOGARITHMICALLY (visit 1, 10, 100, ...), so it saw only 3 of many hundreds
//     of calls. A positive there would be conclusive; a negative is worthless.
// This census records EVERY call, so its zero is a real measured zero.
//
// 0x500df890 is the GetSharedLibrary TVector code ($AA5A selector +1); r3 is the
// Str63 library name. Read-only: name bytes in, counters out, atexit dump.
// Gated NS_M18_GSL_CENSUS, default-off, gate-off byte-identical.
//
// RESULT CAPTURE (step 2, #480): knowing a name was REQUESTED is not knowing it
// was RESOLVED — the #101/#212 arc's canonical failure mode is a by-name lookup
// that structurally cannot succeed (returns cfragNoLibraryErr/-2804) even though
// the library is present and gets asked for. So this also disassembles the return
// path: 0x500df890's body ends with `bl 0x500e9d2c` (the real by-name resolver)
// at guest PC 0x500df960, immediately followed by `lwz r2,0x14(r1)` at
// 0x500df964, which falls through into the shared epilogue at 0x500df968
// (`addi r1,r1,0x70 / lwz r0,8(r1) / mtlr r0 / lmw r25,-0x1c(r1) / blr`).
//
// FIRST ATTEMPT (retracted): hooking block-entry 0x500df968 on the theory that
// it is a JIT block leader (it IS a `b`-branch target from the three
// early-reject paths). PROVEN BLIND empirically (174 calls, result_lost=0,
// zero results captured for all names) — because this JIT's `case 18` (b/bl)
// ALWAYS ends the current block via emit_epilogue_with_pc() and returns to the
// C++ dispatch loop, for EVERY unconditional branch, including the `bl` at
// 0x500df960 itself. So the SUCCESS path never dispatches a fresh block at
// 0x500df968 at all: the callee's `blr` returns to LR=0x500df964, the
// dispatcher re-enters there, and that block runs straight through
// (`lwz r2,0x14(r1)` then falls into 0x500df968's five instructions with no
// intervening branch) to its own `blr` — 0x500df968 is embedded MID-BLOCK for
// every call that actually reaches the resolver. Only the early-reject `b`
// paths would dispatch fresh at 0x500df968, and apparently none did.
//
// FIX: hook 0x500df964 instead — the instruction immediately after the `bl`,
// which by the same case-18 rule (every branch/branch-and-link ends the
// block and hands control back to the dispatcher at the target/return PC) IS
// unconditionally a real block leader for this call's return, not a
// probe-invisible mid-block PC. r3 is untouched by `lwz r2,...` so it still
// holds the resolver's OSErr. This return address is set by exactly one `bl`
// (the one at 0x500df960), so no other caller can alias it. ALSO retain
// 0x500df968 for the three early-reject branches at 0x500df908/24/38. On the
// resolver-success path it remains mid-block and cannot double-fire; on an early
// branch it is a fresh block entry and is the only result boundary. Do not infer
// that every still-pending call took one of those branches: the ordered ATI trace
// measured OTBootLib still in flight while later, nested library calls completed.
//
// Attribution: entry pushes the just-recorded name's table index onto a small
// LIFO (GetSharedLibrary is not expected to reenter itself, but a stack survives
// it if it does); the epilogue hook pops and records against that index. If the
// epilogue is ever reached with an empty stack (attribution lost), the dropped
// counter below is incremented and NO result is recorded for any name — a
// missing result must never be silently attributed to the wrong name.
enum { GSL_CENSUS_MAX = 192 };            // distinct names kept; overflow is counted+reported
enum { GSL_CENSUS_PEND_MAX = 8 };         // pending-return LIFO depth
enum { GSL_ORDER_MAX = 512 };              // complete ordered boot trace, overflow reported
struct GslCensusEntry {
	char name[40];
	uint32_t hits;
	uint32_t results_n;    // how many of `hits` calls had a result captured
	int32_t  last_result;  // most recent captured OSErr (only valid if results_n>0)
};
struct GslOrderEntry {
	char name[40];
	uint32_t lr;
	uint32_t arch;
	uint32_t flags;
	int32_t result;
	bool have_result;
};
struct GslPendingEntry {
	int census_idx;
	int order_idx;
};
static GslCensusEntry s_gsl_census[GSL_CENSUS_MAX];
static GslOrderEntry s_gsl_order[GSL_ORDER_MAX];
static uint32_t s_gsl_census_n = 0;       // distinct names recorded
static uint32_t s_gsl_order_n = 0;        // calls retained in original execution order
static uint64_t s_gsl_census_calls = 0;   // total calls seen at 0x500df890
static uint64_t s_gsl_census_dropped = 0; // calls whose name did not fit the table
static uint64_t s_gsl_order_dropped = 0;  // calls beyond the ordered-trace cap
static uint64_t s_gsl_census_result_lost = 0; // epilogue hits with no pending attribution
static uint32_t s_gsl_census_overflow_depth = 0;
static GslPendingEntry s_gsl_census_pend[GSL_CENSUS_PEND_MAX];
static int      s_gsl_census_pend_n = 0;

static void ns_m18_gsl_census_dump(void) {
	// calls==0 first: a dead instrument must never read as a measured zero.
	fprintf(stderr, "[GSL-CENSUS] by-name GetSharedLibrary calls (0x500df890)=%llu distinct=%u dropped=%llu result_lost=%llu%s\n",
	        (unsigned long long)s_gsl_census_calls, s_gsl_census_n,
	        (unsigned long long)s_gsl_census_dropped,
	        (unsigned long long)s_gsl_census_result_lost,
	        s_gsl_census_calls ? "" : "   <<< CENSUS NEVER FIRED — the list below is meaningless");
	for (uint32_t i = 0; i < s_gsl_census_n; i++) {
		if (s_gsl_census[i].results_n > 0)
			fprintf(stderr, "[GSL-CENSUS]   %-34s hits=%u last_result=%d (%u/%u results captured)\n",
			        s_gsl_census[i].name, s_gsl_census[i].hits,
			        s_gsl_census[i].last_result, s_gsl_census[i].results_n, s_gsl_census[i].hits);
		else
			fprintf(stderr, "[GSL-CENSUS]   %-34s hits=%u RESULT NOT CAPTURED\n",
			        s_gsl_census[i].name, s_gsl_census[i].hits);
	}
	fprintf(stderr, "[GSL-ORDER] calls=%llu kept=%u dropped=%llu result_lost=%llu pending=%d overflow_pending=%u\n",
	        (unsigned long long)s_gsl_census_calls, s_gsl_order_n,
	        (unsigned long long)s_gsl_order_dropped,
	        (unsigned long long)s_gsl_census_result_lost,
	        s_gsl_census_pend_n, s_gsl_census_overflow_depth);
	for (uint32_t i = 0; i < s_gsl_order_n; i++) {
		const GslOrderEntry &e = s_gsl_order[i];
		if (e.have_result)
			fprintf(stderr,
			        "[GSL-ORDER]   #%u name=\"%s\" lr=%08x arch=%08x flags=%08x result=%d\n",
			        i + 1, e.name, e.lr, e.arch, e.flags, (int)e.result);
		else
			fprintf(stderr,
			        "[GSL-ORDER]   #%u name=\"%s\" lr=%08x arch=%08x flags=%08x RESULT NOT CAPTURED\n",
			        i + 1, e.name, e.lr, e.arch, e.flags);
	}
	// The #480 verdict line: name the driver fragment explicitly so the answer is
	// readable without cross-referencing the list by eye. A result is only ever
	// read out of a slot that actually captured one — an uncaptured result must
	// print as "RESULT NOT CAPTURED", never be inferred as success.
	int usb = 0;
	for (uint32_t i = 0; i < s_gsl_census_n; i++) {
		if (!strstr(s_gsl_census[i].name, "USB") && !strstr(s_gsl_census[i].name, "OHCI"))
			continue;
		usb = 1;
		if (s_gsl_census[i].results_n > 0)
			fprintf(stderr, "[GSL-CENSUS] #480 verdict: %s connect returned %d (%s).\n",
			        s_gsl_census[i].name, s_gsl_census[i].last_result,
			        s_gsl_census[i].last_result == 0 ? "SUCCESS" : "ERROR");
		else
			fprintf(stderr, "[GSL-CENSUS] #480 verdict: %s was requested but its RESULT WAS NOT CAPTURED"
			        " (attribution lost — see result_lost above; do NOT read this as success).\n",
			        s_gsl_census[i].name);
	}
	if (!usb)
		fprintf(stderr, "[GSL-CENSUS] #480 verdict: no USB/OHCI fragment was requested by name.%s\n",
		        s_gsl_census_calls
		            ? "  With calls>0 this IS a measured zero: nothing drives the USB Expert,"
		              " so registering the cfrg alone would not be consumed."
		            : "");
	fflush(stderr);
}

// Armed at startup (not lazily from inside the hook) so that "the hook never ran"
// still prints — a lazily-armed census is silent in exactly the case it must report.
void ns_m18_gsl_census_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_GSL_CENSUS");
	if (e && *e && strcmp(e, "0")) { armed = 1; atexit(ns_m18_gsl_census_dump); }
	else armed = 0;
}

static bool ns_m18_driver_install_readable(uint32_t ea, uint32_t n) {
	if (n == 0 || ea > 0xffffffffu - n) return false;
	const uint32_t end = ea + n;
	const uint64_t ram_end = (uint64_t)RAMBase + RAMSize;
	return (ea >= guest_min_valid_addr(RAMBase) && (uint64_t)end <= ram_end) ||
	       (ea >= 0x50000000u && end <= 0x50400000u);
}

bool ns_m18_ati_mode_read16(uint32_t ea, uint16_t *out) {
	if (!ns_m18_driver_install_readable(ea, 2)) return false;
	uint16_t raw;
	memcpy(&raw, (const void *)(uintptr_t)ns_m18_guest_host_addr(ea), sizeof(raw));
	*out = __builtin_bswap16(raw);
	return true;
}

bool ns_m18_ati_mode_read32(uint32_t ea, uint32_t *out) {
	if (!ns_m18_driver_install_readable(ea, 4)) return false;
	uint32_t raw;
	memcpy(&raw, (const void *)(uintptr_t)ns_m18_guest_host_addr(ea), sizeof(raw));
	*out = __builtin_bswap32(raw);
	return true;
}

NsIjit68kOwnerRuntime s_ijit_owner_runtime;
int s_ijit_owner_runtime_state = -1;

static bool ns_m18_ijit_owner_read32(void *, uint32_t ea, uint32_t *out)
{
	return ns_m18_ati_mode_read32(ea, out);
}

static void ns_m18_ijit_owner_dump()
{
	s_ijit_owner_runtime.terminate();
	const NsIjit68kOwnerRuntime::Counters &c=s_ijit_owner_runtime.counters();
	fprintf(stderr,"[IJIT-OWNER] SUMMARY verdict=%s pre=%llu post=%llu accepted=%llu "
		"rejected=%llu read_faults=%llu successor_faults=%llu receipts=%llu lost=%llu sealed=%llu "
		"abort_7782c=%llu abort_70234=%llu first_reject_pc=%08x first_reject_opcode=%08x first_reject_reason=%u "
		"pre_callbacks=%llu post_callbacks=%llu unmodeled_pre=%llu modeled_site_pre=%llu "
		"selector_compare=%llu selector12_candidate=%llu selector_non12_ignored=%llu "
		"pending_armed=%llu pending_post_matched=%llu pending_post_missing_or_wrong=%llu "
		"abort_none_7782c=%llu abort_none_70234=%llu "
		"site_d88c=%llu site_d900=%llu site_d938=%llu site_d58=%llu site_7005c=%llu "
		"site_70180=%llu site_701b8=%llu site_7018c=%llu site_701dc=%llu site_70208=%llu "
		"site_70228=%llu site_d70=%llu site_d74=%llu site_d8c=%llu site_7782c=%llu site_70234=%llu "
		"execution_authority=none semantic_ea=none instruction_fetch_valid=0\n",
		s_ijit_owner_runtime.summary(),(unsigned long long)c.pre,(unsigned long long)c.post,
		(unsigned long long)c.accepted,(unsigned long long)c.rejected,
		(unsigned long long)c.read_faults,(unsigned long long)c.successor_faults,
		(unsigned long long)c.receipts,(unsigned long long)c.lost,(unsigned long long)c.sealed,
		(unsigned long long)c.abort_7782c,(unsigned long long)c.abort_70234,
		c.first_reject_pc,c.first_reject_opcode,c.first_reject_reason,
		(unsigned long long)c.pre_callbacks,(unsigned long long)c.post_callbacks,
		(unsigned long long)c.unmodeled_pre,(unsigned long long)c.modeled_site_pre,
		(unsigned long long)c.selector_compare,(unsigned long long)c.selector12_candidate,
		(unsigned long long)c.selector_non12_ignored,(unsigned long long)c.pending_armed,
		(unsigned long long)c.pending_post_matched,(unsigned long long)c.pending_post_missing_or_wrong,
		(unsigned long long)c.abort_none_7782c,(unsigned long long)c.abort_none_70234,
		(unsigned long long)c.site_pre[0],(unsigned long long)c.site_pre[1],
		(unsigned long long)c.site_pre[2],(unsigned long long)c.site_pre[3],
		(unsigned long long)c.site_pre[4],(unsigned long long)c.site_pre[5],
		(unsigned long long)c.site_pre[6],(unsigned long long)c.site_pre[7],
		(unsigned long long)c.site_pre[8],(unsigned long long)c.site_pre[9],
		(unsigned long long)c.site_pre[10],(unsigned long long)c.site_pre[11],
		(unsigned long long)c.site_pre[12],(unsigned long long)c.site_pre[13],
		(unsigned long long)c.site_pre[14],(unsigned long long)c.site_pre[15]);
}

bool ns_m18_ijit_owner_armed()
{
	if (s_ijit_owner_runtime_state < 0) {
		s_ijit_owner_runtime_state=0;
		if (ns_m18_ijit_owner_requested() && RomCompatIsV0227()) {
			s_ijit_owner_runtime.configure(true,true); s_ijit_owner_runtime_state=1;
			NS_EXIT_DUMP(ns_m18_ijit_owner_dump);
			fprintf(stderr,"[IJIT-OWNER] ARM mode=calibrate ranges=4 execution_authority=none\n");
		}
	}
	return s_ijit_owner_runtime_state==1 && s_ijit_owner_runtime.armed();
}

static NsIjitOwnerCpuView ns_m18_ijit_owner_view(powerpc_registers *r)
{
	NsIjitOwnerCpuView v={}; memcpy(v.gpr,r->gpr,sizeof v.gpr); v.cr=r->cr.get(); return v;
}

void ns_m18_ijit_owner_pre(powerpc_registers *r,uint32_t pc,uint32_t opcode)
{
	if (!ns_m18_ijit_owner_armed()) return;
	const NsIjitOwnerCpuView v=ns_m18_ijit_owner_view(r);
	s_ijit_owner_runtime.pre(pc,opcode,v,ns_m18_ijit_owner_read32,0);
}

void ns_m18_ijit_owner_post(powerpc_registers *r,uint32_t prior,uint32_t successor)
{
	if (!ns_m18_ijit_owner_armed()) return;
	const NsIjitOwnerCpuView v=ns_m18_ijit_owner_view(r);
	s_ijit_owner_runtime.post(prior,successor,v,ns_m18_ijit_owner_read32,0);
}


// [DRIVER-IRQ-CENSUS] (#331) Read every call to the ROM DriverServices APIs
// that retrieve or replace an interrupt member's handler tuple.  The earlier
// NS_PROBE_PC result reported only visits 1/10/100, so it could identify the
// OHCI caller without excluding an ATI call hidden between sampled visits.
//
// These are public export entries in the 9.0.1 DriverServicesLib PEF:
//   0x50184b18  InstallInterruptFunctions
//   0x50184c84  GetInterruptFunctions
// A bctrl call enters each export through the dispatcher even when direct JIT
// block chaining is enabled.  Nevertheless, evidence runs keep
// NS_JIT_NO_CHAIN=1 so this census and their positive-control probe share the
// investigation's conservative block-entry contract.  Registers are copied
// only at API entry; no pointers are dereferenced and no guest state changes.
enum { DRIVER_IRQ_CENSUS_MAX = 128 };
struct DriverIrqCensusEntry {
	uint32_t api;
	uint32_t lr;
	uint32_t gpr[10];
};
static DriverIrqCensusEntry s_driver_irq_census[DRIVER_IRQ_CENSUS_MAX];
static uint32_t s_driver_irq_census_n = 0;
static uint64_t s_driver_irq_install_calls = 0;
static uint64_t s_driver_irq_get_calls = 0;
static uint64_t s_driver_irq_census_dropped = 0;
static uint64_t s_driver_vsl_new_calls = 0;   /* VSLNewInterruptService */
static uint64_t s_driver_vsl_do_calls = 0;    /* VSLDoInterruptService  */
static uint64_t s_driver_vsl_cursor_gate_calls = 0;
static uint64_t s_driver_vsl_cursor_gate_equal = 0;
static uint64_t s_driver_vsl_cursor_gate_mismatch = 0;
static uint32_t s_driver_vsl_queue_first = 0, s_driver_vsl_queue_last = 0;
static uint32_t s_driver_vsl_scrn_first = 0, s_driver_vsl_scrn_last = 0;

static inline bool ns_m18_driver_vsl_new_pc(uint32_t pc) {
	return pc == 0x50195f40u || /* 9.2.1 System */
	       pc == 0x5019f110u || /* 9.0.4 System */
	       pc == 0x501a18f0u;   /* 9.1 System */
}
static inline bool ns_m18_driver_vsl_do_pc(uint32_t pc) {
	return pc == 0x50195fc8u || /* 9.2.1 System */
	       pc == 0x5019f198u || /* 9.0.4 System */
	       pc == 0x501a1978u;   /* 9.1 System */
}
static inline bool ns_m18_driver_vsl_cursor_gate_pc(uint32_t pc) {
	/* The compare block is +0x50 from VSLDoInterruptService in all three live
	 * System-library images; each entry was independently read from the NDRV's
	 * resolved import TVector before adding its relocation here. */
	return pc == 0x50196018u || pc == 0x5019f1e8u || pc == 0x501a19c8u;
}

static void ns_m18_driver_irq_census_dump(void) {
	const uint64_t total = s_driver_irq_install_calls + s_driver_irq_get_calls +
	                       s_driver_vsl_new_calls + s_driver_vsl_do_calls;
	fprintf(stderr, "[DRIVER-IRQ-CENSUS] InstallInterruptFunctions calls=%llu "
	        "GetInterruptFunctions calls=%llu VSLNewInterruptService calls=%llu "
	        "VSLDoInterruptService calls=%llu kept=%u dropped=%llu%s\n",
	        (unsigned long long)s_driver_irq_install_calls,
	        (unsigned long long)s_driver_irq_get_calls,
	        (unsigned long long)s_driver_vsl_new_calls,
	        (unsigned long long)s_driver_vsl_do_calls,
	        s_driver_irq_census_n,
	        (unsigned long long)s_driver_irq_census_dropped,
	        total ? "" : "   <<< CENSUS NEVER FIRED -- rows below are meaningless");
	fprintf(stderr, "[DRIVER-IRQ-CENSUS] VSL cursor gate (family relocation) calls=%llu "
	        "equal=%llu mismatch=%llu service_queue=%08x->%08x "
	        "ScrnVBLPtr[$d10]=%08x->%08x%s\n",
	        (unsigned long long)s_driver_vsl_cursor_gate_calls,
	        (unsigned long long)s_driver_vsl_cursor_gate_equal,
	        (unsigned long long)s_driver_vsl_cursor_gate_mismatch,
	        s_driver_vsl_queue_first, s_driver_vsl_queue_last,
	        s_driver_vsl_scrn_first, s_driver_vsl_scrn_last,
	        s_driver_vsl_cursor_gate_calls ? "" :
	        "   <<< GATE NEVER OBSERVED -- equality is UNMEASURED");
	for (uint32_t i = 0; i < s_driver_irq_census_n; i++) {
		const DriverIrqCensusEntry &e = s_driver_irq_census[i];
		fprintf(stderr, "[DRIVER-IRQ-CENSUS]   #%u api=%-11s entry=%08x lr=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x\n",
		        i + 1,
		        e.api == 0x50184b18u ? "Install" :
		        e.api == 0x50184c84u ? "Get" :
		        ns_m18_driver_vsl_new_pc(e.api) ? "VSLNew" : "VSLDo", e.api, e.lr,
		        e.gpr[0], e.gpr[1], e.gpr[2], e.gpr[3], e.gpr[4],
		        e.gpr[5], e.gpr[6], e.gpr[7], e.gpr[8], e.gpr[9]);
	}
	if (s_driver_irq_census_dropped)
		fprintf(stderr, "[DRIVER-IRQ-CENSUS] #331 verdict input: capture overflowed; caller absence is UNDETERMINED.\n");
	else if (total)
		fprintf(stderr, "[DRIVER-IRQ-CENSUS] #331 verdict input: rows above are every observed handler-tuple API entry in this controlled run.\n");
	fflush(stderr);
}

void ns_m18_driver_irq_census_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_DRIVER_IRQ_CENSUS");
	if (e && *e && strcmp(e, "0")) {
		armed = 1;
		atexit(ns_m18_driver_irq_census_dump);
		fprintf(stderr, "[DRIVER-IRQ-CENSUS] armed DriverServices=50184b18,50184c84 "
		        "VSL-family={50195f40/50195fc8/50196018,"
		        "5019f110/5019f198/5019f1e8,501a18f0/501a1978/501a19c8} "
		        "capacity=%u read-only\n",
		        (unsigned)DRIVER_IRQ_CENSUS_MAX);
	} else {
		armed = 0;
	}
}

void ns_m18_driver_irq_census(uint32_t block_pc, powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) {
		const char *e = getenv("NS_M18_DRIVER_IRQ_CENSUS");
		gate = (e && *e && *e != '0') ? 1 : 0;
	}
	/* #988 caller-side gate inside VSLDoInterruptService.  Exact PEF disassembly
	 * shows r30+0x10 is this service's embedded VBL queue header and $0d10 is
	 * ScrnVBLPtr; equality causes the direct CallUniversalProc($08ee).  Count the
	 * decision itself so an empty VBL task queue cannot be mistaken for a missing
	 * cursor task.  NS_JIT_NO_CHAIN=1 remains required for negative evidence. */
	if (gate == 1 && ns_m18_driver_vsl_cursor_gate_pc(block_pc)) {
		const uint32_t service_queue = r->gpr[30] + 0x10u;
		const uint32_t scrn = __builtin_bswap32(
		    *(volatile uint32_t *)(uintptr_t)ns_m18_guest_host_addr(0x0d10u));
		s_driver_vsl_cursor_gate_calls++;
		if (service_queue == scrn) s_driver_vsl_cursor_gate_equal++;
		else s_driver_vsl_cursor_gate_mismatch++;
		if (!s_driver_vsl_queue_first) s_driver_vsl_queue_first = service_queue;
		if (!s_driver_vsl_scrn_first) s_driver_vsl_scrn_first = scrn;
		s_driver_vsl_queue_last = service_queue;
		s_driver_vsl_scrn_last = scrn;
		return;
	}

	/* #681 Step 0: VideoServicesLib entries alongside the DriverServicesLib
	 * pair.  #988 corrected the original control-only assumption: these System
	 * library exports relocate between 9.0.4, 9.1 and 9.2.1 even though each is
	 * stable within its arm.  The family tables above come from each arm's live
	 * [VIDEO-NDRV] import-TVector readback.
	 *   VSLNewInterruptService  -- did the driver REGISTER a service?
	 *   VSLDoInterruptService   -- does the driver drive that service? */
	if (gate != 1 ||
	    (block_pc != 0x50184b18u && block_pc != 0x50184c84u &&
	     !ns_m18_driver_vsl_new_pc(block_pc) &&
	     !ns_m18_driver_vsl_do_pc(block_pc))) return;
	if (block_pc == 0x50184b18u) s_driver_irq_install_calls++;
	else if (block_pc == 0x50184c84u) s_driver_irq_get_calls++;
	else if (ns_m18_driver_vsl_new_pc(block_pc)) s_driver_vsl_new_calls++;
	else s_driver_vsl_do_calls++;
	if (s_driver_irq_census_n >= DRIVER_IRQ_CENSUS_MAX) {
		s_driver_irq_census_dropped++;
		return;
	}
	DriverIrqCensusEntry &e = s_driver_irq_census[s_driver_irq_census_n++];
	e.api = block_pc;
	e.lr = r->lr;
	for (int i = 0; i < 10; i++) e.gpr[i] = r->gpr[3 + i];
	/* #681 Round 72: dump the installed ISR's code so it can be disassembled
	 * offline. InstallInterruptFunctions(set, member, refCon, handler, enabler,
	 * disabler) puts the handler in r6, and it is a CFM TVector {code, RTOC} --
	 * confirmed by the trace ring, which bctr'd to [TVector] during the storm.
	 *
	 * Only for THIRD-PARTY callers (LR outside ROM) with a nonzero handler, and
	 * bounded to two dumps, so this cannot flood or perturb. Read-only: the
	 * guarded zone reader, no guest state touched. */
	/* ⚠ The first cut tested `lr >= 0x10000000`, which is ALSO true of every ROM
	 * address (0x50xxxxxx) -- so it dumped ROM-internal callers and missed the
	 * driver entirely. Third-party fragments live in the guest heap BELOW the ROM
	 * window; bound it on both sides. */
	if (block_pc == 0x50184b18u &&
	    r->lr >= guest_min_valid_addr(RAMBase) && r->lr < 0x50000000u && r->gpr[6]) {   // #1173: guest_ptr_bounds.h floor
		/* Bumped from 2: the first two third-party installs are members 1 and 2
		 * of another driver, and the ATI handler (member 4, caller 0x102dxxxx)
		 * comes later. Still bounded. */
		static int dumps = 0;
		if (dumps < 10) {
			dumps++;
			const uint32_t tv = r->gpr[6];
			const uint32_t code = ns_m18_zone_rdword(tv);
			const uint32_t rtoc = ns_m18_zone_rdword(tv + 4u);
			fprintf(stderr, "[ISR-DUMP] handler TVector=%08x -> code=%08x "
			        "rtoc=%08x  (set=%08x member=%u lr=%08x)\n",
			        tv, code, rtoc, r->gpr[3], (unsigned)r->gpr[4], r->lr);
			if (code && code < 0x20000000u) {
				/* 64 words stopped SIX SHORT of the once-only guard's branch
				 * target (handler+0x114 = the actual service body). Both my
				 * analysis and Fable's independently identified that body as the
				 * decision point, and neither of us had a single instruction of
				 * it. 256 words covers it comfortably. */
				for (int w = 0; w < 256; w += 8) {
					fprintf(stderr, "[ISR-DUMP] %08x:", code + (uint32_t)w * 4u);
					for (int k = 0; k < 8; k++)
						fprintf(stderr, " %08x",
						        ns_m18_zone_rdword(code + (uint32_t)(w + k) * 4u));
					fprintf(stderr, "\n");
				}
			}
			fflush(stderr);
		}
	}
}


void ns_m18_gsl_census(uint32_t block_pc, powerpc_registers *r) {
	static int gate = -1;
	if (gate < 0) { const char *o = getenv("NS_M18_GSL_CENSUS");
		gate = (o && *o && *o != '0' && ns_m18_natmem_emu_base) ? 1 : 0; }
	if (gate != 1) return;
	if (block_pc != 0x500df890u && block_pc != 0x500df964u &&
	    block_pc != 0x500df968u) return;

	if (block_pc == 0x500df964u || block_pc == 0x500df968u) {
		// Return-address leader (the instruction right after `bl 0x500e9d2c`
		// at 0x500df960): r3 is this call's OSErr, untouched since the resolver
		// returned. The alternate 0x500df968 case is reached only when an earlier
		// error branch makes it a block leader; successful fallthrough remains
		// probe-blind there (see the WHY comment above the struct).
		// An over-depth recursive call returns before every retained parent. Consume
		// it explicitly; popping here would silently attach its result to the wrong
		// library, which is worse than reporting attribution loss.
		if (s_gsl_census_overflow_depth) {
			s_gsl_census_overflow_depth--;
			s_gsl_census_result_lost++;
			return;
		}
		if (s_gsl_census_pend_n <= 0) { s_gsl_census_result_lost++; return; }
		const GslPendingEntry p = s_gsl_census_pend[--s_gsl_census_pend_n];
		if (p.census_idx >= 0 && (uint32_t)p.census_idx < s_gsl_census_n) {
			s_gsl_census[p.census_idx].last_result = (int32_t)r->gpr[3];
			s_gsl_census[p.census_idx].results_n++;
		}
		if (p.order_idx >= 0 && (uint32_t)p.order_idx < s_gsl_order_n) {
			s_gsl_order[p.order_idx].result = (int32_t)r->gpr[3];
			s_gsl_order[p.order_idx].have_result = true;
		}
		return;
	}

	// block_pc == 0x500df890: call entry — census the name, then remember which
	// table slot this call belongs to so the epilogue hook can attribute its r3.
	s_gsl_census_calls++;
	unsigned char *p = (unsigned char *)ns_m18_guest_host_addr(r->gpr[3]);
	if (!p) {
		s_gsl_census_dropped++;
		// This unnamed call still returns before any retained parent. Mark one
		// unmatched depth so its result cannot be assigned to that parent.
		s_gsl_census_overflow_depth++;
		return;
	}
	char nm[40];
	int L = p[0]; if (L > (int)sizeof(nm) - 1) L = (int)sizeof(nm) - 1;
	for (int i = 0; i < L; i++) { unsigned char c = p[1 + i]; nm[i] = (c >= 32 && c < 127) ? (char)c : '.'; }
	nm[L] = 0;

	int idx = -1;
	for (uint32_t i = 0; i < s_gsl_census_n; i++)
		if (!strcmp(s_gsl_census[i].name, nm)) { s_gsl_census[i].hits++; idx = (int)i; break; }
	if (idx < 0) {
		if (s_gsl_census_n >= GSL_CENSUS_MAX) {
			s_gsl_census_dropped++;
		} else {
			idx = (int)s_gsl_census_n;
			strcpy(s_gsl_census[idx].name, nm);
			s_gsl_census[idx].hits = 1;
			s_gsl_census[idx].results_n = 0;
			s_gsl_census[idx].last_result = 0;
			s_gsl_census_n++;
		}
	}
	int order_idx = -1;
	if (s_gsl_order_n < GSL_ORDER_MAX) {
		order_idx = (int)s_gsl_order_n++;
		GslOrderEntry &e = s_gsl_order[order_idx];
		strcpy(e.name, nm);
		e.lr = r->lr;
		e.arch = r->gpr[4];
		e.flags = r->gpr[5];
		e.result = 0;
		e.have_result = false;
	} else {
		s_gsl_order_dropped++;
	}
	if (s_gsl_census_pend_n < GSL_CENSUS_PEND_MAX) {
		s_gsl_census_pend[s_gsl_census_pend_n].census_idx = idx;
		s_gsl_census_pend[s_gsl_census_pend_n].order_idx = order_idx;
		s_gsl_census_pend_n++;
	} else {
		// Preserve every older pending attribution. This newest recursive call must
		// return first, so a depth counter can consume exactly its unmatched result.
		s_gsl_census_overflow_depth++;
	}
}

// atexit summary for NS_PROBE_68K (instrument-observability, #101 tooling).
// The EXIT=139 crash fix (ns_dr_r24_live gate, e80489563) makes an armed probe
// that never matches a live 68k r24 a SILENT no-op — indistinguishable at a
// glance from the old "probe is broken" crash. This makes the no-op observable:
// on a clean/SIGTERM exit it reports hit count, and on ZERO hits it flags that
// the target was never a live DR r24 and steers to the right instrument. The
// most common cause of zero hits is arming NS_PROBE_68K with a PPC address
// (NK 0x503xxxxx, or a MixedMode/CFM ROM routine like 0x50181a50 / 0x500dfa98)
// — those are NOT 68k instruction PCs and must be probed with NS_PROBE_PC.
// Non-perturbing; only registered when the probe is actually armed.
static void probe68k_summary_atexit(void) {
	if (s_probe68k_pc == 0)
		return;
	if (s_probe68k_hits > 0) {
		fprintf(stderr, "[PROBE68K] summary: target 0x%08x matched %u time(s) (cap %u)\n",
		        s_probe68k_pc, s_probe68k_hits, s_probe68k_max);
	} else {
		fprintf(stderr,
		        "[PROBE68K] summary: target 0x%08x NEVER matched a live DR 68k r24 (0 hits).\n"
		        "  This is NOT a crash (the EXIT=139 stale-r24 fault is fixed). Likely causes:\n"
		        "  (a) the target is a PPC address (NK 0x503xxxxx / MixedMode-CFM ROM e.g.\n"
		        "      0x50181a50, 0x500dfa98) — use NS_PROBE_PC, not NS_PROBE_68K; or\n"
		        "  (b) the 68k PC path this run never reached it (per-boot host-IRQ timing).\n",
		        s_probe68k_pc);
	}
	fflush(stderr);
}

// ===========================================================================
// #216 Part B — NS_M18_NR_DEMAND: NameRegistry $abe9 demand-audit (READ-ONLY).
//
// WHY THIS EXISTS (the meta-lesson): HEAVY runs the REAL Mac OS ROM, so a boot
// wall is almost always OUR environment being incomplete (a missing NameRegistry
// node / device-tree property), not the ROM's logic. The ROM's own queries are
// therefore the SPEC for the environment we must provide. This observer logs
// EVERY NameRegistry lookup the ROM issues via the $ABE9 A-trap plus HEAVY's
// answer, and flags the NOT-FOUND ones. It is exactly the instrument that would
// have short-circuited the #201 arc: on boot 1 it prints that the driver-loader
// (0x500014e0) looks up device-tree properties (AAPL,CodeRegister etc.) that
// resolve NOT-FOUND — the missing environment, named at the point of demand.
//
// MECHANISM: the DR emulator dispatches 68k at block granularity with the 68k PC
// in gpr[24] (r24). 68k register file mapping (see probe68k_check dump): d0..d7 =
// gpr[8..15], a0..a6 = gpr[16..22], a7(SP) = gpr[1]. An $ABE9 is a block-ending
// A-trap; when the block carrying it is entered, d0 holds the NameRegistry
// selector and the args are on the 68k stack. We detect the opcode word 0xABE9
// at/near r24, snapshot {selector, arg-strings, SP, return-PC}, then read the
// OSErr result (d0) when execution returns just past the trap. FOUND iff d0==0.
//
// FAITHFULNESS: strict observer. It only READS guest memory/regs (never writes),
// registers only an atexit summary, and self-gates on NS_M18_NR_DEMAND — so
// gate-OFF it is byte-identical (the enable flag starts -1, first call parses env
// to 0, and a 0 flag returns immediately). NewWorld-only in practice: it keys on
// the DR arena (ns_dr_r24_live), which only exists on the HEAVY/NewWorld path.
// It must NEVER change dispatch behavior — a demand-audit that perturbs the boot
// it audits is worse than useless (cf. the NS_PROBE_68K event-gate regression).
// ===========================================================================
static int      s_nrd_state    = -1;       // -1 unparsed, 0 off, 1 on
static FILE    *s_nrd_fp        = NULL;     // optional capture file (offline replay)
static uint64_t s_nrd_calls     = 0;        // unique $abe9 demands observed
static uint64_t s_nrd_notfound  = 0;        // of those, NOT-FOUND (registry could not serve)
static uint32_t s_nrd_last_r24  = 0xffffffffu;

// Demand de-dup table. The DR re-enters the same $abe9 block many times (retry
// loops, prefetch re-fetches); we report each unique (abe9_pc, path) ONCE so the
// log is a clean demand list, not a firehose. Keyed by abe9_pc + a cheap hash of
// the first arg string.
struct nrd_seen { uint32_t abe9_pc; uint32_t s0hash; };
#define NRD_SEEN_MAX 128
static nrd_seen s_nrd_seen[NRD_SEEN_MAX];
static int      s_nrd_seen_n = 0;


// Read one big-endian byte from guest EA (ns_m18_zone_rdword returns the aligned
// BE word as a host-native uint32, so byte offset k lives in bits [24-8k]).
static inline uint8_t ns_nrd_rdbyte(uint32_t ea) {
	uint32_t w = ns_m18_zone_rdword(ea & ~3u);
	return (uint8_t)(w >> (24 - 8 * (ea & 3u)));
}
// Read a 16-bit big-endian word (for opcode detection).
static inline uint16_t ns_nrd_rdword16(uint32_t ea) {
	uint32_t w = ns_m18_zone_rdword(ea & ~3u);
	return (ea & 2u) ? (uint16_t)(w & 0xffff) : (uint16_t)(w >> 16);
}
// True if EA is a plausible guest data pointer (low RAM, main RAM, or ROM).
static inline bool ns_nrd_plausible_ptr(uint32_t ea) {
	if (ea >= 0x00001000u && ea < 0x00040000u) return true;               // low-mem/system
	if (guest_range_ok(ea, RAMBase, RAMSize)) return true;             // main RAM (#1173: guest_ptr_bounds.h)
	if (ea >= 0x50000000u && ea < 0x50400000u) return true;              // ROM image
	return false;
}
// Copy a guest C-string into dst iff it looks like a readable ASCII path/name
// (>=2 printable chars, NUL-terminated within the cap). Returns length, 0 if not
// string-like. Read-only; bounded.
static int ns_nrd_read_cstr(uint32_t ea, char *dst, int cap) {
	if (!ns_nrd_plausible_ptr(ea)) return 0;
	int n = 0, printable = 0;
	for (; n < cap - 1; n++) {
		uint8_t b = ns_nrd_rdbyte(ea + n);
		if (b == 0) break;
		if (b < 0x20 || b > 0x7e) return 0;   // non-printable => not a C-string arg
		dst[n] = (char)b;
		if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z')) printable++;
	}
	dst[n] = 0;
	return (n >= 2 && printable >= 1) ? n : 0;
}
static void ns_nrd_emit(const char *line) {
	fputs(line, stderr);
	if (s_nrd_fp) { fputs(line, s_nrd_fp); fflush(s_nrd_fp); }
}
static uint32_t ns_nrd_hash(const char *s) {
	uint32_t h = 2166136261u;                 // FNV-1a
	for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
	return h;
}
// $abe9-service state, read from low-mem [0x1da4] (the NameRegistry A-trap RD
// install cell). Uninstalled => the ROM's stub (a ROM address, >= 0x50000000,
// e.g. 0x5000e12e); installed => a live RAM RoutineDescriptor (e.g. 0x000c677c,
// < 0x50000000). This answers "is the $abe9 DISPATCH wired" — coarse, but stable.
// Returns 1 = serviced, 0 = UNSERVICED (stub), -1 = unreadable.
static int ns_nrd_abe9_serviced(void) {
	/* #2588: also read by the atexit summary, after Quit() released guest RAM; the
	 * refusing reader returns the sentinel, which already means "unmeasured" (-1). */
	uint32_t cell = ns_m18_diag_read32(0x1da4);
	if (cell == 0xffffffffu || cell == 0) return -1;
	return (cell < 0x50000000u) ? 1 : 0;      // RAM RD = serviced; ROM stub = not
}
// AUTHORITATIVE per-PATH answer for the device-tree namespace: is HEAVY's OF
// device-tree registry actually POPULATED? DeviceTreeBase lives at NKHWInfo
// ('Hnfo') + 0x04. On HEAVY the forge NKHWInfo is at 0x68ff4f00 and the ROM's
// importer (0x500444d6) reads [Hnfo+0x04]; the #112 finding is that it is NIL, so
// the device-tree has ZERO nodes and EVERY "Devices:device-tree:<prop>" lookup is
// structurally NOT-FOUND — the exact #201 gate. This is the Truth-Protocol-clean
// signal: timing-independent, read from the same cell the ROM's walker reads,
// unlike a per-call d0 (which at DR block granularity is inseparable from the
// selector — proven: it returned d0==selector). Returns 1 = populated, 0 = empty
// (DeviceTreeBase NIL), -1 = unreadable (base not mapped this run).
#define NRD_HNFO_FORGE 0x68ff4f00u
static int ns_nrd_devtree_populated(void) {
	// Prefer the live NKHWInfo ptr slot ([0x68ffefd0]) if it resolves; else the
	// forge base. Both are HEAVY-path constants (see ADDRESS-CODEX / glue seeder).
	uint32_t hnfo = ns_m18_zone_rdword(0x68ffefd0u);
	if (hnfo < 0x3000u || hnfo == 0xffffffffu) hnfo = NRD_HNFO_FORGE;
	uint32_t sig = ns_m18_zone_rdword(hnfo + 0x70);    // 'Hnfo' tag = 0x486e666f
	if (sig != 0x486e666fu) hnfo = NRD_HNFO_FORGE;     // fall back to the forge base
	uint32_t dtb = ns_m18_zone_rdword(hnfo + 0x04);    // DeviceTreeBase
	if (dtb == 0xffffffffu) return -1;
	return (dtb != 0) ? 1 : 0;
}
static void ns_nrd_summary_atexit(void) {
	char buf[192];
	int svc = ns_nrd_abe9_serviced();
	snprintf(buf, sizeof(buf),
		"[NR-DEMAND] summary: %llu unique $abe9 NameRegistry demand(s), %llu NOT-FOUND. "
		"$abe9 dispatch [0x1da4]=%s. NOT-FOUND rows are the missing ENVIRONMENT (the "
		"spec HEAVY must satisfy).\n",
		(unsigned long long)s_nrd_calls, (unsigned long long)s_nrd_notfound,
		svc == 1 ? "SERVICED" : svc == 0 ? "UNSERVICED(stub)" : "unreadable");
	ns_nrd_emit(buf);
	if (s_nrd_fp) { fclose(s_nrd_fp); s_nrd_fp = NULL; }
}
// The per-DR-dispatch observer. r24 = current 68k PC, bpc = PPC block PC. Emits
// each unique NameRegistry demand ONCE, at the point the ROM issues it, with the
// selector (statically decoded from the moveq that precedes the trap), the
// argument path/property strings, and the AUTHORITATIVE serviced/NOT-FOUND answer
// from the $abe9 install cell. Read-only; never perturbs the boot.
void ns_m18_nr_demand_check(uint32_t r24, powerpc_registers *r, uint32_t bpc) {
	if (__builtin_expect(s_nrd_state < 0, false)) {
		s_nrd_state = 0;
		const char *e = getenv("NS_M18_NR_DEMAND");
		if (e && *e && strcmp(e, "0") != 0) {
			s_nrd_state = 1;
			// A '/'-containing value is a capture-file path (offline replay); else
			// just stderr. This keeps the audit offline-replayable per Part B2.
			if (strchr(e, '/')) {
				s_nrd_fp = fopen(e, "w");
				if (s_nrd_fp)
					fprintf(stderr, "[NR-DEMAND] armed: also capturing to %s\n", e);
			}
			s_nrd_seen_n = 0;
			atexit(ns_nrd_summary_atexit);
			fprintf(stderr,
				"[NR-DEMAND] armed (NS_M18_NR_DEMAND=%s): READ-ONLY $abe9 NameRegistry "
				"demand-audit — logs each ROM NameRegistry lookup + HEAVY's answer, "
				"flags NOT-FOUND (the missing environment).\n", e);
		}
	}
	if (!s_nrd_state) return;
	if (!ns_dr_r24_live(bpc)) return;         // only genuine DR-arena 68k PCs
	if (r24 == s_nrd_last_r24) return;        // dedup: DR runs many PPC blocks/68k insn
	s_nrd_last_r24 = r24;

	// Is an $abe9 about to execute at/near r24? r24 carries a prefetch skew, so the
	// opcode word sits at r24 or r24-2. (Opcode match is the reliable half.)
	uint16_t op_here = ns_nrd_rdword16(r24);
	uint32_t abe9_pc = 0;
	if (op_here == 0xabe9u)                        abe9_pc = r24;
	else if (ns_nrd_rdword16(r24 - 2) == 0xabe9u)  abe9_pc = r24 - 2;
	if (!abe9_pc) return;

	// Capture the argument surface — the top 68k stack words and a0..a2 — for
	// pointers to readable ASCII strings (the device-tree path and/or property
	// name). ABI-agnostic: NameRegistry selectors order args differently, but the
	// path/name pointer is always among the top args.
	char s0[64] = {0}, s1[64] = {0};
	int got = 0;
	uint32_t sp = r->gpr[1];
	uint32_t cands[14 + 3];
	int nc = 0;
	for (uint32_t off = 0; off <= 0x28 && nc < 14; off += 4) cands[nc++] = ns_m18_zone_rdword(sp + off);
	cands[nc++] = r->gpr[16];                 // a0
	cands[nc++] = r->gpr[17];                 // a1
	cands[nc++] = r->gpr[18];                 // a2
	for (int i = 0; i < nc && got < 2; i++) {
		char tmp[64];
		if (ns_nrd_read_cstr(cands[i], tmp, sizeof(tmp))) {
			if (got == 0) { strncpy(s0, tmp, sizeof(s0) - 1); got++; }
			else if (strcmp(s0, tmp) != 0) { strncpy(s1, tmp, sizeof(s1) - 1); got++; }
		}
	}

	// De-dup: track each (abe9_pc, path) demand once so the retry loop doesn't
	// firehose the log.
	uint32_t h = ns_nrd_hash(s0);
	for (int i = 0; i < s_nrd_seen_n; i++)
		if (s_nrd_seen[i].abe9_pc == abe9_pc && s_nrd_seen[i].s0hash == h)
			return;
	if (s_nrd_seen_n < NRD_SEEN_MAX) {
		s_nrd_seen[s_nrd_seen_n].abe9_pc = abe9_pc;
		s_nrd_seen[s_nrd_seen_n].s0hash  = h;
		s_nrd_seen_n++;
	}

	// Selector: statically decode the `moveq #sel,d0` (0x70NN) the ROM emits
	// immediately before `dc.w $abe9` — reads the ACTUAL selector from the
	// instruction stream regardless of the DR's block-entry register skew (a live
	// gpr[8] here is the pre-moveq stale value). Fall back to gpr[8] otherwise.
	uint16_t prev_op = ns_nrd_rdword16(abe9_pc - 2);
	uint32_t sel = ((prev_op & 0xff00u) == 0x7000u) ? (prev_op & 0x00ffu) : (r->gpr[8] & 0xffffffffu);

	// ANSWER. For device-tree-namespace lookups (the #201 surface) use the
	// AUTHORITATIVE, timing-independent DeviceTreeBase-population signal: if HEAVY's
	// device-tree has no nodes, the path is structurally NOT-FOUND. For other
	// lookups, fall back to the coarse $abe9-dispatch service state. We deliberately
	// do NOT read a per-call OSErr (d0): at DR block granularity it is inseparable
	// from the selector (measured: it returned d0==selector), so reporting it would
	// be a false-certainty answer — the exact anti-pattern this whole issue guards.
	const char *answer;
	bool is_devtree = (strstr(s0, "device-tree") != NULL) || (strstr(s1, "device-tree") != NULL);
	bool notfound;
	if (is_devtree) {
		int pop = ns_nrd_devtree_populated();
		notfound = (pop == 0);                // empty tree => structurally NOT-FOUND
		answer = (pop == 0) ? "NOT-FOUND (device-tree empty: [Hnfo+0x04]=NIL)"
		       : (pop == 1) ? "device-tree populated"
		       :              "device-tree state unreadable";
	} else {
		int svc = ns_nrd_abe9_serviced();
		notfound = (svc == 0);
		answer = (svc == 1) ? "$abe9 serviced"
		       : (svc == 0) ? "NOT-FOUND ($abe9 dispatch unserviced)"
		       :              "$abe9 service unreadable";
	}
	if (notfound) s_nrd_notfound++;
	s_nrd_calls++;

	char line[340];
	snprintf(line, sizeof(line),
		"[NR-DEMAND] $abe9 d0=0x%x @0x%08x lookup \"%s\"%s%s -> %s\n",
		sel, abe9_pc, s0[0] ? s0 : "(no string arg)",
		s1[0] ? " / " : "", s1, answer);
	ns_nrd_emit(line);
}

/* ---- NS_M18_SYSTRAJ: loaded-System 68k FIRST-VISIT trajectory recorder ------
 * (#974) The rung-5->6 differential's instrument.
 *
 * WHY a media-keyed range and not RomCompatIsV0213(): so that nothing here
 * encodes a per-family constant. The operator supplies the loaded-System range
 * from the media; the observer knows no ROM identity.
 *
 * ⚠ THE PREMISE THIS WAS BUILT ON IS REFUTED -- BY THIS INSTRUMENT (VERIFIED
 * 2026-08-13, 6 runs). It was built expecting that two arms booting the SAME
 * System file off the SAME disk and differing ONLY in ROM family --
 *   heavy-finder                  = v02.27 ROM + iso-921 + disk-ata-921  (reaches Finder)
 *   heavy-ata-aim-addbus-v0213    = v02.13 ROM + iso-921 + disk-ata-921  (stops at rung 5)
 * -- would execute that System's 68k code at the SAME guest addresses, making a
 * loaded-System PC comparable between them. MEASURED: they share NOT ONE address
 * (0.0% overlap over 65,536 vs up to 3,151 PCs) against a 99.8-99.9% within-arm
 * diagonal. The ROM family, not the System file, determines where the System's
 * code lands. So a cross-FAMILY instruction-level first divergence cannot exist,
 * and ss-systraj-diff.py returns STRUCTURALLY UNABLE with that reason instead of
 * an index. The instrument remains sound WITHIN a family (same ROM, same
 * System), which is where its noise floor and any index must be read.
 * Full record: docs/planning/newsheep/2026-08-13-974-rung5-boundary.md.
 *
 * WHAT it records: the ORDER in which distinct r24 (68k PC) values inside
 * [LO,HI) are FIRST reached. Diffing two runs' sequences gives the first index
 * at which the two trajectories part. Within-arm reproducibility (same profile
 * twice) is the instrument's own positive control and must be established
 * before any index is read as a divergence -- MEASURED: ordering reproduces
 * only to ~55 entries, so a deeper ordered index is not evidence on its own;
 * the SET results are order-independent.
 *
 * SAFETY: register-only. It reads r->gpr[24] and nothing else -- no guest memory
 * deref, so it cannot fault the boot it exists to observe (#639). The r24
 * liveness gate is the same one NS_PROBE_68K uses.
 *
 * env NS_M18_SYSTRAJ=LO:HI[:CAP]   (LO/HI hex, CAP decimal, default 4096)
 * Default-off; zero cost unset.
 */
#define NS_SYSTRAJ_MAXCAP 65536u
#define NS_SYSTRAJ_HASHSZ 262144u          /* power of two, >= 4x MAXCAP */
int      s_systraj_armed = -1;      /* -1 unparsed, 0 off, 1 armed */
static uint32_t s_systraj_lo = 0, s_systraj_hi = 0, s_systraj_cap = 0;
static uint32_t *s_systraj_seq = NULL;
static uint32_t *s_systraj_hash = NULL;    /* open addressed; stores pc+1, 0 = empty */
static uint32_t s_systraj_n = 0;
static uint64_t s_systraj_visits = 0;
static uint32_t s_systraj_prev = 0;
static int      s_systraj_truncated = 0;

static void ns_systraj_dump(void) {
	if (s_systraj_armed != 1) return;
	/* Self-report shape FIRST: a truncated or zero-length sequence is a result
	 * about the OBSERVER, and must never be read as a result about the guest. */
	fprintf(stderr, "[SYSTRAJ] range=%08x-%08x cap=%u distinct=%u in-range-edges=%llu%s\n",
	        (unsigned)s_systraj_lo, (unsigned)s_systraj_hi, (unsigned)s_systraj_cap,
	        (unsigned)s_systraj_n, (unsigned long long)s_systraj_visits,
	        s_systraj_truncated ? "  CAP-REACHED: sequence TRUNCATED, a later index is not a measured absence"
	                            : "");
	for (uint32_t i = 0; i < s_systraj_n; i++) {
		if ((i % 8u) == 0u) fprintf(stderr, "[SYSTRAJ] %5u:", (unsigned)i);
		fprintf(stderr, " %08x", (unsigned)s_systraj_seq[i]);
		if ((i % 8u) == 7u || i + 1u == s_systraj_n) fprintf(stderr, "\n");
	}
	fflush(stderr);
}

static void ns_systraj_arm(void) {
	if (s_systraj_armed >= 0) return;
	s_systraj_armed = 0;
	const char *e = getenv("NS_M18_SYSTRAJ");
	if (!e || !*e) return;
	char *end = NULL;
	unsigned long lo = strtoul(e, &end, 16);
	unsigned long hi = 0, cap = 4096;
	if (end && *end == ':') hi = strtoul(end + 1, &end, 16);
	if (end && *end == ':') cap = strtoul(end + 1, NULL, 10);
	if (!lo || hi <= lo) {
		fprintf(stderr, "[SYSTRAJ] NOT ARMED: NS_M18_SYSTRAJ=\"%s\" does not parse as "
		        "LO:HI[:CAP] (hex range, decimal cap). No trajectory was recorded.\n", e);
		return;
	}
	if (cap == 0 || cap > NS_SYSTRAJ_MAXCAP) cap = NS_SYSTRAJ_MAXCAP;
	s_systraj_seq  = (uint32_t *)calloc(cap, sizeof(uint32_t));
	s_systraj_hash = (uint32_t *)calloc(NS_SYSTRAJ_HASHSZ, sizeof(uint32_t));
	if (!s_systraj_seq || !s_systraj_hash) {
		free(s_systraj_seq); free(s_systraj_hash);
		s_systraj_seq = NULL; s_systraj_hash = NULL;
		fprintf(stderr, "[SYSTRAJ] NOT ARMED: allocation failed.\n");
		return;
	}
	s_systraj_lo = (uint32_t)lo; s_systraj_hi = (uint32_t)hi; s_systraj_cap = (uint32_t)cap;
	s_systraj_armed = 1;
	atexit(ns_systraj_dump);
	fprintf(stderr, "[SYSTRAJ] ARMED range=%08x-%08x cap=%u — first-visit order of distinct 68k "
	        "PCs (r24) in range, dumped atexit; absence of a [SYSTRAJ] atexit line means the "
	        "process did not run its atexit handlers, not an empty trajectory\n",
	        (unsigned)s_systraj_lo, (unsigned)s_systraj_hi, (unsigned)s_systraj_cap);
}

void ns_systraj_record(uint32_t r24) {
	if (r24 < s_systraj_lo || r24 >= s_systraj_hi) return;
	if (r24 == s_systraj_prev) return;
	s_systraj_prev = r24;
	s_systraj_visits++;
	uint32_t h = (uint32_t)(r24 * 2654435761u) & (NS_SYSTRAJ_HASHSZ - 1u);
	while (s_systraj_hash[h]) {
		if (s_systraj_hash[h] == r24 + 1u) return;      /* already first-visited */
		h = (h + 1u) & (NS_SYSTRAJ_HASHSZ - 1u);
	}
	if (s_systraj_n >= s_systraj_cap) { s_systraj_truncated = 1; return; }
	s_systraj_hash[h] = r24 + 1u;
	s_systraj_seq[s_systraj_n++] = r24;
}

/* ⚠ WHICH 68k ENGINE DOES r24 BELONG TO?  This hook, NS_PROBE_68K, the
 * NS_DR_R24_* rings/streams and NS_M18_REACH all read guest r24 at the DR
 * dispatch seam, which is the ROM's 68k INTERPRETER convention (its PC is
 * prefetch+2 — the executing instruction is at r24-2).  The Mac ROM contains a
 * SECOND 68k engine, a dynamic recompiler that emits translated 68k into a RAM
 * code cache; once a call site is linked, control runs cache-to-cache and never
 * re-enters the fixed ROM dispatcher, so none of these instruments observe its
 * steady state.  Whether the recompiler is armed on a given boot is a
 * MEASUREMENT (a fresh heavy-finder calibration found it NOT armed), so a
 * silent r24 instrument is only a true negative once you have established which
 * engine was live.  Background + the exact signatures/templates:
 * docs/planning/newsheep/2026-08-22-1086-two-68k-engines.md and its #1088
 * calibration correction. */
uint64_t ns_loader_read_host_addr(uint32_t ea)
{
	if (ns_m18_vm_shadow_active_flag) {
		const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
		if (NsVmShadowSubpageBodyContains(g, 0x10u, ea, 2u))
			return (uint64_t)NATMEM_OFFSET + ea + (g.pa - g.ea);
		if (NsVmShadowSubpageTailContains(g, 0x10u, ea, 2u))
			return g.tail_host_base + (ea - (g.ea + g.size));
	}
	return ns_m18_natmem_emu_base + ea;
}

/* ---- NS_NM_TRACE (default OFF): Notification Manager install/remove receipts ----------
 *
 * WHY (technical): a Notification Manager alert (2026-11-01: "An error occurred while trying
 * to start up your AppleTalk connection..." on native-NVRAM 9.2.2 boots) floats in a window
 * layer the UIDUMP walker (LowMem WindowList $9D6) does not list, and it never becomes the
 * front window, so neither UIDUMP nor the [APP] printer sees it; the Finder pixel matcher then
 * scored a boot with an error on screen as PASS. _NMInstall ($A05E) is the one place every
 * such alert passes: its OS trap-table cell [0x400 + 0x5E*4] = [0x578] holds the live handler
 * (68k code in the System heap on 9.2.2, measured 0x001f9da0), entered with A0 = the NMRec.
 * Inside Macintosh: Processes, Notification Manager: NMRec qType (+0x04) = nmType (8), nmStr
 * (+0x18) = Pascal string, NIL for a notification without an alert box.
 * WHY (plain): the guest tells us when it posts an alert; print that, so a test can see it.
 *
 * HOW. At the DR dispatch hook (beside NS_PROBE_68K, both execute sites) compare r24 with
 * [0x578]+2 and [0x57c]+2 (_NMRemove), the DR's leader+2 convention NS_PROBE_68K documents,
 * edge-triggered. The handler cell is re-read every dispatch, so a later SetOSTrapAddress
 * patch is followed. READ-ONLY: guest RAM reads are range-checked and MMIO-refused; it never
 * writes guest state. One line per install or remove; text is bounded to 160 bytes and every
 * byte outside printable ASCII is escaped, so guest text cannot forge another log line.
 *
 * WHY GATED, not unconditional: the receipt line is small and rare, but finding it costs a
 * check on every DR dispatch, which no default product boot should pay. The e2e harness arms
 * it explicitly (`newworld-e2e-v0228` profile env; `run_installed_target_check` --env).
 *
 * LIMITS. Blind wherever the DR dispatch hook is (the documented VM-on post-publish lane, and
 * a 68k path that does not reach these execute sites); the atexit summary's installs= count
 * is the in-band liveness witness, and a lane with installs=0 has not measured "no alert".
 * It reports the call, not what was drawn or whether a user dismissed it; a removal is
 * matched to its install only by NMRec address. */
int s_nm_trace_state = -1;      /* -1 unparsed, 0 off, 1 armed */
static uint32_t s_nm_trace_prev = 0;
static unsigned long long s_nm_trace_installs = 0, s_nm_trace_alerts = 0,
	s_nm_trace_removes = 0, s_nm_trace_refused = 0;

static void ns_nm_trace_summary(void)
{
	fprintf(stderr, "[NM-TRACE] summary installs=%llu alerts=%llu removes=%llu refused=%llu\n",
	        s_nm_trace_installs, s_nm_trace_alerts, s_nm_trace_removes, s_nm_trace_refused);
	fflush(stderr);
}

static void ns_nm_trace_arm(void)
{
	const char *e = getenv("NS_NM_TRACE");
	s_nm_trace_state = (e && *e && strcmp(e, "0")) ? 1 : 0;
	if (s_nm_trace_state == 1) {
		atexit(ns_nm_trace_summary);
		fprintf(stderr, "[NM-TRACE] armed: _NMInstall/_NMRemove receipts via OS trap cells "
		        "[0x578]/[0x57c] at the DR dispatch hook (read-only)\n");
	}
}

static bool ns_nm_trace_ram(uint32_t addr, uint32_t len)
{
	return len && addr <= 0xffffffffu - (len - 1u) && guest_range_ok(addr, RAMBase, RAMSize) &&
	       guest_range_ok(addr + len - 1u, RAMBase, RAMSize) && !vm_is_mmio(addr);
}

void ns_nm_trace_check(powerpc_registers *r, uint32_t bpc)
{
	(void)bpc;
	if (__builtin_expect(s_nm_trace_state < 0, false)) ns_nm_trace_arm();
	if (s_nm_trace_state != 1) return;
	const uint32_t r24 = (uint32_t)r->gpr[24];
	const uint32_t prev = s_nm_trace_prev;
	s_nm_trace_prev = r24;
	if (r24 == prev || !ns_r24_plausible_68k(r24)) return;
	const uint32_t install = vm_read_memory_4(0x578u), remove = vm_read_memory_4(0x57cu);
	const bool is_install = install && r24 == install + 2u;
	const bool is_remove = remove && r24 == remove + 2u;
	if (!is_install && !is_remove) return;
	const uint32_t rec = (uint32_t)r->gpr[16];   /* 68k A0 (A0-A6 = gpr[16..22]) */
	if (!ns_nm_trace_ram(rec, 0x24u)) {
		s_nm_trace_refused++;
		fprintf(stderr, "[NM-TRACE] %s rec=%08x refused=unreadable\n",
		        is_install ? "install" : "remove", rec);
		fflush(stderr);
		return;
	}
	const uint32_t qtype = vm_read_memory_4(rec + 4u) >> 16;
	if (is_remove) {
		s_nm_trace_removes++;
		fprintf(stderr, "[NM-TRACE] remove rec=%08x qtype=%u\n", rec, qtype);
		fflush(stderr);
		return;
	}
	s_nm_trace_installs++;
	const uint32_t str = vm_read_memory_4(rec + 0x18u);
	if (!str) {
		fprintf(stderr, "[NM-TRACE] install rec=%08x qtype=%u alert=0\n", rec, qtype);
		fflush(stderr);
		return;
	}
	s_nm_trace_alerts++;
	if (!ns_nm_trace_ram(str, 1u)) {
		fprintf(stderr, "[NM-TRACE] install rec=%08x qtype=%u alert=1 str=%08x text=<unreadable>\n",
		        rec, qtype, str);
		fflush(stderr);
		return;
	}
	enum { NM_TEXT_MAX = 160 };
	const uint32_t len = vm_read_memory_1(str);
	const uint32_t take = len < NM_TEXT_MAX ? len : NM_TEXT_MAX;
	char text[NM_TEXT_MAX * 4 + 1];
	size_t o = 0;
	bool readable = take == 0 || ns_nm_trace_ram(str + 1u, take);
	for (uint32_t i = 0; readable && i < take; i++) {
		const unsigned c = vm_read_memory_1(str + 1u + i);
		if (c >= 0x20u && c < 0x7fu && c != '"' && c != '\\') text[o++] = (char)c;
		else o += (size_t)snprintf(text + o, sizeof(text) - o, "\\x%02x", c);
	}
	text[o] = 0;
	fprintf(stderr, "[NM-TRACE] install rec=%08x qtype=%u alert=1 len=%u%s text=\"%s\"\n",
	        rec, qtype, len, take < len ? " truncated=1" : "",
	        readable ? text : "<unreadable>");
	fflush(stderr);
}

/* #2848: exit-time receipt for a run (generation) whose hooks never saw a DR arena
 * block. The [NW-PROG dr68k] summary prints dr68k=0 in that case; this line says
 * what that zero does and does not mean, so it is not read as "68k never ran". */
static void ns_dr68k_not_seen_report(void) {
	if (s_dr68k_first_seen)
		return;
	fprintf(stderr,
	        "[DR68K] NON-MEASUREMENT: no block-entry hook saw a block inside the DR "
	        "emulator arena [0x%08x,0x%08x), so no first 68k dispatch was recorded. "
	        "This is NOT proof that 68k code never ran: the hooks live only in the "
	        "legacy-JIT block-entry lane (see [PROGRESS hwm]) and see only the NewWorld DR arena\n",
	        NS_DR_ARENA_LO, NS_DR_ARENA_HI);
}

/* #2848: the one-shot "[DR68K] first instruction" marker, moved out of
 * probe68k_check(). That function's first call happens at the first JIT block of
 * ANY run (the hook sits on every block entry), so the marker used to print for
 * the NanoKernel cold entry (research-flat: r24=0 ppc_block=0x50310000) and on
 * NewWorld for a non-DR block (r24=1 ppc_block=0x015a02e0). It now prints only
 * when the running block is inside the DR emulator arena: the same
 * ns_dr_r24_live() discriminator [PROGRESS hwm] and NS_PROBE_68K already use, so
 * r24 is a live 68k PC here. Callers test !s_dr68k_first_seen && ns_dr_r24_live()
 * inline, so this is a call only once per boot generation and a profile that never
 * enters the arena pays a flag test and a range compare per block, not a call. */
void __attribute__((noinline)) ns_dr68k_first_check(powerpc_registers *r, uint32_t bpc) {
	s_dr68k_first_seen = true;
	// If this line never appears, look upstream in PPC world (NS_PROBE_PC on NK
	// Start68k, e.g. 0x503244d4, or check PROGRAM#5 in jit_diag.log), and read the
	// exit-time NON-MEASUREMENT line for what its absence does not establish.
	fprintf(stderr, "[DR68K] first instruction: r24=0x%08x ppc_block=0x%08x"
	        " — 68k DR emulator started\n",
	        (unsigned)r->gpr[24], bpc);
	ns_boot_phase_mark("dr68k_first_instruction");
	// #201-class detector: snapshot the milestone "68k-world-start". MEASURED
	// 2026-07-11: at this point the System zone is NOT yet built (SysZone[0x2a6]==0,
	// InitZone runs LATER in 68k StartInit) — so this snapshot documents the pre-zone
	// baseline; the diff tool treats an unbuilt zone as UNCOMPARABLE. The earliest
	// COMPARABLE zone state is captured by ns_bootstate_poll ("zone-built") below.
	// No-op unless NS_M18_BOOTSTATE is armed. (#2848: the 2026-07-11 measurement was
	// taken when this ran at the first JIT block; the arena dispatch is later, so
	// the zone may already be built on some arms.)
	ns_bootstate_capture("dr68k-start", ns_m18_zone_rdword, NULL);
}

void probe68k_check(powerpc_registers *r, uint32_t bpc) {
	if (__builtin_expect(s_probe68k_state < 0, false)) {
		// One-shot NS_PROBE_68K parse on the first block-entry call. The
		// "[DR68K] first instruction" marker moved to ns_dr68k_first_check() (#2848).
		// Register its exit-time NON-MEASUREMENT receipt here: this branch runs on
		// the first block of every boot generation, so the hosting lane is live.
		static bool dr68k_exit_report_registered = false;
		if (!dr68k_exit_report_registered) {
			dr68k_exit_report_registered = true;
			atexit(ns_dr68k_not_seen_report);
		}
		const char *e = getenv("NS_PROBE_68K");
		s_probe68k_state = 0;
		/* #974: the loaded-System trajectory recorder shares this DR dispatch
		 * hook. The call sites gate on s_probe68k_state != 0, so arming the
		 * recorder must also keep the hook live; it does NOT set a probe PC, so
		 * no [PROBE68K] match can fire from it. */
		ns_systraj_arm();
		if (s_systraj_armed == 1)
			s_probe68k_state = 1;
		if (e && *e) {
			s_probe68k_pc = (uint32_t)strtoul(e, NULL, 16);
			const char *colon = strchr(e, ':');
			const char *at = strchr(e, '@');
			// ':N' is a pure decimal cap; strtoul reads its digits and stops at
			// '@'. Only honor a ':' that precedes any '@' field list.
			if (colon && (!at || colon < at)) {
				unsigned long nmax = strtoul(colon + 1, NULL, 0);
				if (nmax) s_probe68k_max = (uint32_t)nmax;
			}
			// '@field,...' optional focused dump list (see block comment above).
			if (at)
				s_probe68k_nfields = probe68k_parse_fields(at + 1);
			// NS_PROBE_68K_ALLBANDS=1: widen the gate from arena-only to any
			// PLAUSIBLE 68k PC band (see ns_r24_plausible_68k). Needed once the DR
			// emulates 68k out-of-arena (milestone-5 iRAM); default off = the
			// proven-safe arena-only path (byte-identical to prior behavior).
			{ const char *ab = getenv("NS_PROBE_68K_ALLBANDS");
			  s_probe68k_allbands = (ab && *ab && *ab != '0') ? 1 : 0; }
			if (s_probe68k_pc) {
				s_probe68k_state = 1;
				atexit(probe68k_summary_atexit);
				fprintf(stderr, "[PROBE68K] armed: r24=0x%08x, first %u matches (linear, edge-triggered)%s%s\n",
				        s_probe68k_pc, s_probe68k_max,
				        s_probe68k_nfields ? " [field-dump]" : "",
				        s_probe68k_allbands ? " [ALLBANDS: out-of-arena 68k, r24-plausibility gated]" : "");
				/* #216 Part A - probe-split blind-spot warning. NS_PROBE_68K matches the
				 * DR's 68k logical PC (r24), which lives in low ROM (0x5000xxxx). If armed
				 * on a clearly-PPC PC - NK dispatcher 0x5031xxxx or the DR translation
				 * cache 0x68xxxxxx - it will NEVER fire: those are PowerPC block PCs, the
				 * blind opposite of what this hook sees. Warn at arm time so the user
				 * doesn't misread a silent probe as "code never ran" (the #201 trap in
				 * reverse). Use NS_PROBE_PC for PPC PCs. */
				if ((s_probe68k_pc >= 0x50300000u && s_probe68k_pc < 0x50400000u) ||
				    (s_probe68k_pc >= 0x68000000u && s_probe68k_pc < 0x69000000u)) {
					fprintf(stderr,
						"[PROBE68K] \xe2\x9a\xa0 0x%08x looks like a PPC PC (NK 0x5031xxxx / DR-cache "
						"0x68xxxxxx), NOT a 68k logical PC. NS_PROBE_68K matches the DR's r24 68k PC "
						"and is BLIND to PowerPC blocks - this probe will never fire. Use NS_PROBE_PC "
						"for PowerPC addresses.\n",
						s_probe68k_pc);
				}
			}
		}
	}
	// S62c event-gate REMOVED from the probe path (2026-07-02, #101 tooling fix).
	// This block used to flip g_dr_past_early_init (which gates the main_unix host
	// 60Hz VIA-EXT injection) once the DR's r24 advanced past early ROM init. The
	// fatal design flaw: probe68k_check only runs on EVERY DR dispatch when the probe
	// is ARMED (s_probe68k_state==1). On an unarmed boot it runs ONCE (state -1 ->
	// parse -> 0) and never again, so g_dr_past_early_init stays false and the default
	// HEAVY boot reaches program_max=8 WITHOUT the host-IRQ VIA injection (the DEC /
	// EE-edge / synthetic-PIC sources carry it). Arming NS_PROBE_68K, however, made
	// this flip fire — opening the host-IRQ VIA flood mid-boot and REGRESSING HEAVY
	// 8 -> 3 (measured). So the "read-only" 68k probe silently perturbed the very boot
	// it was meant to observe (and the disturbed control flow then double-faulted the
	// disassembler — see read_mem guard in sheepshaver_glue.cpp). The probe is now a
	// strict no-op on boot state. If a future host-IRQ-only config needs an early-init
	// event gate, give it its own per-DR-dispatch hook (independent of the probe) with
	// its own env opt-in — do NOT couple it to a diagnostic. SheepDRPastEarlyInit()
	// therefore stays at its default (0), matching the healthy unarmed-boot path; the
	// documented NS_NW_HOSTIRQ_NO_EVENT_GATE=1 fallback still forces host injection.
	/* #974 loaded-System first-visit trajectory recorder. Runs independently of
	 * the NS_PROBE_68K probe's own arm/exhaust state (both share this hook), and
	 * uses the same r24 liveness discriminator. Register-only — no deref. */
	if (__builtin_expect(s_systraj_armed == 1, false)) {
		uint32_t sr24 = r->gpr[24];
		if (ns_dr_r24_live(bpc) || ns_r24_plausible_68k(sr24))
			ns_systraj_record(sr24);
	}
	if (s_probe68k_state != 1)
		return;
	// Fail-safe (the NS_PROBE_68K EXIT=139 fix): only treat r24 as a live 68k PC
	// when the running PPC block is in the DR emulator arena. Off-arena the DR
	// dispatch hook is really an NK RESUME of a non-DR context — r24 is a STALE
	// register, and matching the armed target there both (a) fired the probe on a
	// bogus PC and (b) drove the downstream disassembler/register walk off garbage
	// state, which SIGSEGV'd the boot in System-RAM (reproduced 3x). Same in-arena
	// discriminator NS_M18_REACH / NS_M18_TRACE_68K use. bpc is jit_block_start_pc.
	uint32_t r24 = r->gpr[24];
	if (!ns_dr_r24_live(bpc)) {
		// Off-arena: default = arena-only (proven-safe, EXIT=139 fix). With
		// NS_PROBE_68K_ALLBANDS=1, follow out-of-arena 68k execution (milestone-5
		// iRAM) but only when r24 is a plausible 68k PC, so a stale r24 during a
		// non-DR NK resume still can't drive the match/dump off garbage state.
		if (s_probe68k_allbands != 1)
			return;
		if (!ns_r24_plausible_68k(r24))
			return;
	}
	uint32_t prev = s_probe68k_prev;
	s_probe68k_prev = r24;
	/* s_probe68k_pc==0 means only the #974 trajectory recorder armed this hook —
	 * never let that degenerate into a match on a zero r24. */
	bool probe_match = s_probe68k_pc && r24 == s_probe68k_pc && prev != s_probe68k_pc;
	if (probe_match) {
		s_probe68k_hits++;
		// @field-dump mode: emit a focused header + only the requested fields,
		// instead of the legacy full D0-D7/A0-A7 register block.
		if (s_probe68k_nfields) {
			fprintf(stderr, "[PROBE68K 0x%08x match=%u/%u]",
			        s_probe68k_pc, s_probe68k_hits, s_probe68k_max);
			probe68k_emit_fields(r);
		} else
		fprintf(stderr, "[PROBE68K 0x%08x match=%u/%u]\n"
	        "  d0=%08x d1=%08x d2=%08x d3=%08x d4=%08x d5=%08x d6=%08x d7=%08x\n"
	        "  a0=%08x a1=%08x a2=%08x a3=%08x a4=%08x a5=%08x a6=%08x a7=%08x\n"
	        "  ppc: block=0x%08x r24=%08x r27=%08x r29=%08x lr=%08x ctr=%08x cr=%08x\n"
	        "  dr-tmp: r0=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x r30=%08x\n",
	        s_probe68k_pc, s_probe68k_hits, s_probe68k_max,
	        r->gpr[8],  r->gpr[9],  r->gpr[10], r->gpr[11],
	        r->gpr[12], r->gpr[13], r->gpr[14], r->gpr[15],
	        r->gpr[16], r->gpr[17], r->gpr[18], r->gpr[19],
	        r->gpr[20], r->gpr[21], r->gpr[22], r->gpr[1],
	        bpc, r24, r->gpr[27], r->gpr[29],
	        r->lr, r->ctr, r->cr.get(),
	        /* desync-task0 (F7-class capture extension): the DR's EA/operand
	         * pipeline temps — r3=EA, r4=loaded operand, r5=index/resolver
	         * scratch, r6/r7=d8/extension scratch, r30=DR resolver-table base.
	         * Capture-only; zero cost when the probe is unset. */
		        r->gpr[0], r->gpr[3], r->gpr[4], r->gpr[5],
		        r->gpr[6], r->gpr[7], r->gpr[30]);
	}
	if (!probe_match) return;
	/* live-vs-forge KDP reconcile AT the probed 68k site (resolves the trampoline-
	 * time-SDR1 vs site-SDR1 conflict). KDP = (SDR1 HTAB) - 0x2000; 0x68ffe000 is the
	 * forge/dead base. Capture-only; only emitted when NS_PROBE_68K is armed. */
	{
		uint32_t sdr1 = r->sdr1;
		uint32_t htab = sdr1 & 0xFFFF0000u;
		uint32_t kdp  = htab ? (htab - 0x2000u) : 0x68ffe000u;
		fprintf(stderr, "  kdp-reconcile: sdr1=%08x derived_kdp=%08x %s\n",
		        sdr1, kdp, (kdp == 0x68ffe000u) ? "(FORGE/dead)" : "(LIVE-loaded-NK)");
	}
	fflush(stderr);
	if (s_probe68k_hits >= s_probe68k_max) {
		s_probe68k_state = 2;
		fprintf(stderr, "[PROBE68K] cap reached (%u) — disarmed\n", s_probe68k_max);
	}
}

/* #536 whole-boot semantic timeline. These are ROM-owned 68k transitions, so
 * their logical PCs do not move when System-heap fragments relocate. The DR's
 * r24 is sampled only while bpc proves that the real 68k dispatcher is running;
 * otherwise r24 can be stale during an unrelated Nanokernel resume.
 *
 * The names deliberately distinguish StartLib's read REQUEST from completion
 * in dev_ata's synchronous backend. A timestamp here proves guest progression,
 * not that the intervening time was disk I/O. The following mount continuation
 * is what brackets the guest-visible operation without inventing a completion.
 *
 * Keep this separate from NS_PROBE_68K: that probe stops calling its hook when
 * unarmed. This observer is launch-gated, one-shot, and disarms after the last
 * boundary so ordinary boots pay only the cached unlikely branch below. */
int s_boot_phase_68k_state = -1;
static uint32_t s_boot_phase_68k_seen = 0;

bool ns_boot_phase_68k_armed(void)
{
	if (__builtin_expect(s_boot_phase_68k_state < 0, false)) {
		const char *value = getenv("NS_BOOT_PHASES");
		s_boot_phase_68k_state = value && *value && strcmp(value, "0") != 0;
	}
	return s_boot_phase_68k_state != 0;
}

void ns_boot_phase_68k_check(powerpc_registers *r, uint32_t bpc)
{
	if (!ns_dr_r24_live(bpc))
		return;
	const uint32_t r24 = (uint32_t)r->gpr[24];
	struct phase_pc { uint32_t pc, bit; const char *name; };
	static const phase_pc phases[] = {
		/* ATADisk's real $AAF1 ATA Manager GetDevConfig helper. Entry is
		 * intentional: this says the guest called it, not that it succeeded. */
		/* r24 is the DR's prefetched logical PC (+2), so the helper entry
		 * documented at 0x5019cdfa is observed here as raw r24 0x5019cdfc. */
		{ 0x5019cdfcu, 1u << 0, "atadisk_getdevconfig_call" },
		/* StartLib accepts the bootpath-matched primary Drive Queue entry. */
		{ 0x50003adau, 1u << 1, "startlib_primary_acceptance" },
		/* StartLib issues the selected boot-volume read, then continues only
		 * after the guest driver has completed the operation. */
		{ 0x500039d6u, 1u << 2, "boot_volume_read_request" },
		{ 0x50003b56u, 1u << 3, "boot_volume_mount_continuation" },
	};
	for (unsigned i = 0; i < sizeof(phases) / sizeof(phases[0]); i++) {
		if (r24 == phases[i].pc && !(s_boot_phase_68k_seen & phases[i].bit)) {
			s_boot_phase_68k_seen |= phases[i].bit;
			ns_boot_phase_mark(phases[i].name);
			break;
		}
	}
	if (s_boot_phase_68k_seen == 0x0fu)
		s_boot_phase_68k_state = 0;
}

// NS_INTERP_RING=1 (or =/path.bin): capture-only telemetry (M6a Wave 2 recon,
// MPLibrary-bail diagnosis). Records EVERY interpreted-PPC instruction executed
// through the decode-cache block loop: {pc, opcode, ea, val} where ea is the
// effective address for D-form / common X-form loads+stores (0 otherwise) and
// val is the 32-bit guest word at ea&~3 BEFORE execution (0 if MMIO/absent).
// Ring of 1M entries (16 MB), binary atexit dump (pairs with NS_TERM_DUMP=1).
// Zero cost when unset (same -1 parse-once pattern as the r24 ring). The
// rationale: the 'pwpc' parcel PPC code (MPLibrary init) runs interpreted-only
// (jRAM=0), so NS_PROBE_PC (JIT block entry) cannot see it; this names the
// exact loads feeding its bail decision.
struct iring_ent { uint32_t pc, op, ea, val; };
#define IRING_SIZE (1u<<20)
static iring_ent *s_iring = NULL;
static uint64_t s_iring_idx = 0;
int s_iring_enabled = -1;
static int s_iring_mode = 1;
static const char *s_iring_path = "/tmp/ns_interp_ring.bin";

static void iring_dump_atexit(void) {
	if (!s_iring) return;
	uint64_t n = s_iring_idx < IRING_SIZE ? s_iring_idx : IRING_SIZE;
	uint64_t start = s_iring_idx < IRING_SIZE ? 0 : s_iring_idx % IRING_SIZE;
	FILE *f = fopen(s_iring_path, "wb");
	if (!f) return;
	// Linearize oldest-first so offline analysis is a straight read.
	if (start)
		fwrite(s_iring + start, sizeof(iring_ent), IRING_SIZE - start, f);
	fwrite(s_iring, sizeof(iring_ent), start ? start : n, f);
	fclose(f);
	fprintf(stderr, "[IRING] %llu interpreted insns recorded (last %llu dumped to %s, oldest first)\n",
	        (unsigned long long)s_iring_idx, (unsigned long long)n, s_iring_path);
	fflush(stderr);
}

void __attribute__((noinline)) iring_init_once(void) {
	if (s_iring_enabled >= 0) return;
	const char *e = getenv("NS_INTERP_RING");
	s_iring_enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	if (s_iring_enabled) {
		if (e[0] == '/') s_iring_path = strdup(e);
		else s_iring_mode = atoi(e);
		s_iring = (iring_ent *)calloc(IRING_SIZE, sizeof(iring_ent));
		if (s_iring) atexit(iring_dump_atexit);
		else s_iring_enabled = 0;
		fprintf(stderr, "[IRING] insn/block capture %s -> %s\n",
		        s_iring_enabled ? "ON" : "alloc FAILED", s_iring_path);
	}
}

// JIT-block-entry capture: the parcel PPC code in guest RAM is JIT-compiled
// (RAM is in the compilable domain), so the interpreter ring alone misses it.
// Record block entries whose PC is below the ROM window (RAM/MixedMode area),
// plus the FIRST ROM-range block after each RAM run (the return/bail target).
// Marker records: op=0xffffffff, ea=r24 (68k PC if DR), val=LR.
// Mode 2 (NS_INTERP_RING=2): record EVERY JIT block entry (pc, r24, lr) and
// FREEZE the ring at the first r24 transition to the ROM reset entry
// (0x5000002c) once at least half the ring is filled — so the dump ends
// exactly at the reboot-loop bail with one full cycle of lead-up. Use with
// NS_JIT_NO_CHAIN=1 so chained blocks cannot bypass the dispatcher hook.
/* #3161: block-PC tracking (ns_jit_last_block_pc / ns_jit_track_block_pc) was
 * retired; device diagnostics now read exact access-time guest PC via
 * ns_device_access_guest_pc() (mmio_access_pc.h) without arming any dispatch
 * observer bit. */

static uint32_t s_iring_prev_was_ram = 0;
static int s_iring_frozen = 0;
static uint32_t s_iring_last_r24 = 0;
void iring_jit_block(powerpc_cpu *cpu, uint32_t bpc, uint32_t lrval) {
	if (!s_iring || s_iring_frozen) return;
	uint32_t r24 = cpu->gpr(24);
	if (s_iring_mode >= 2) {
		if (r24 == 0x5000002c && s_iring_last_r24 != 0x5000002c &&
		    s_iring_idx >= IRING_SIZE / 2) {
			s_iring_frozen = 1;
			fprintf(stderr, "[IRING] frozen at reset transition (idx=%llu)\n",
			        (unsigned long long)s_iring_idx);
			return;
		}
		s_iring_last_r24 = r24;
	} else {
		uint32_t ram = bpc < 0x50000000;
		if (!ram && !s_iring_prev_was_ram) return;
		s_iring_prev_was_ram = ram;
	}
	iring_ent *e = &s_iring[s_iring_idx % IRING_SIZE];
	e->pc = bpc; e->op = 0xffffffff;
	e->ea = r24; e->val = lrval;
	s_iring_idx++;
}

// NS_ITRACE_LO / NS_ITRACE_HI (hex): optional PC-WINDOW filter on the interp ring
// (dr68k QEMU-differential, 2026-06-16). When BOTH are set, iring_record only
// captures instructions whose pc is in [LO,HI) — so the 1M ring holds ONLY the
// NK-init window (0x00f10000..) and cannot be overwritten by post-init idle. Pair
// with NS_USE_JIT=0 (force every instruction through the interpreter so the window
// is fully captured, the reviewer's force-interp refinement) + NS_INTERP_RING=1.
// Default (unset) => no filter, byte-identical to the prior capture-all behavior.
static uint32_t s_itrace_lo = 0, s_itrace_hi = 0;
static int s_itrace_parsed = -1;
static inline void iring_window_parse(void) {
	if (__builtin_expect(s_itrace_parsed < 0, false)) {
		s_itrace_parsed = 0;
		const char *lo = getenv("NS_ITRACE_LO"), *hi = getenv("NS_ITRACE_HI");
		if (lo && *lo && hi && *hi) {
			s_itrace_lo = (uint32_t)strtoul(lo, NULL, 16);
			s_itrace_hi = (uint32_t)strtoul(hi, NULL, 16);
			fprintf(stderr, "[ITRACE] interp-ring PC window = [0x%08x,0x%08x)\n",
			        s_itrace_lo, s_itrace_hi);
		}
	}
}

static uint32_t s_itrace_dump_pc = 0;
static int s_itrace_dump_parsed = -1;
void iring_record(powerpc_cpu *cpu, uint32_t ipc, uint32_t op) {
	iring_window_parse();
	if (__builtin_expect(s_itrace_dump_parsed < 0, false)) {
		s_itrace_dump_parsed = 0;
		const char *e = getenv("NS_ITRACE_DUMP_PC");
		if (e && *e) s_itrace_dump_pc = (uint32_t)strtoul(e, NULL, 16);
	}
	if (__builtin_expect(s_itrace_dump_pc && ipc == s_itrace_dump_pc, false)) {
		// dr68k seed probe: dump GPRs at a specific PC (e.g. 0x00f106a4 run-queue seed)
		fprintf(stderr, "[ITRACE-DUMP] pc=%08x op=%08x r1=%08x r3=%08x r5=%08x "
		        "r7=%08x r9=%08x r11=%08x r23=%08x\n", ipc, op,
		        cpu->gpr(1), cpu->gpr(3), cpu->gpr(5), cpu->gpr(7),
		        cpu->gpr(9), cpu->gpr(11), cpu->gpr(23));
	}
	if (s_itrace_lo != s_itrace_hi && (ipc < s_itrace_lo || ipc >= s_itrace_hi))
		return;
	uint32_t primary = op >> 26;
	uint32_t ea = 0;
	bool has_ea = false;
	if (primary >= 32 && primary <= 55) {           // D-form load/store family
		uint32_t ra = (op >> 16) & 31;
		ea = (ra ? cpu->gpr(ra) : 0) + (int32_t)(int16_t)(op & 0xffff);
		has_ea = true;
	} else if (primary == 31) {                     // X-form indexed load/store
		switch ((op >> 1) & 0x3ff) {
		case 20: case 23: case 55: case 87: case 119: case 279: case 311:
		case 343: case 375: case 151: case 183: case 215: case 247:
		case 407: case 439: case 150: case 534: case 662: case 790: case 918: {
			uint32_t ra = (op >> 16) & 31, rb = (op >> 11) & 31;
			ea = (ra ? cpu->gpr(ra) : 0) + cpu->gpr(rb);
			has_ea = true;
			break; }
		}
	}
	uint32_t val = 0;
	if (has_ea && !vm_is_mmio(ea & ~3u))
		val = vm_read_memory_4(ea & ~3u);   // pre-exec value; == load result for loads
	// NS_ITRACE_WATCH_EA=<hex> (dr68k EXT-vector probe 2026-06-16): log EVERY access
	// to a target EA with pc/op/pre-val + (for stores) the source-register value being
	// written — captures the NK's PPC publish of KDP+0x374 (does it transition 0->nonzero,
	// at what PC/base). Default-OFF (no PC window needed: set WATCH_EA alone). Stores are
	// primary 36/37 (stw/stwu), 31/X-form (stwx...); src reg rS = (op>>21)&31.
	{
		static uint32_t s_watch_ea = 0; static int s_watch_ea_parsed = -1;
		if (__builtin_expect(s_watch_ea_parsed < 0, false)) {
			s_watch_ea_parsed = 0; const char *e = getenv("NS_ITRACE_WATCH_EA");
			if (e && *e) s_watch_ea = (uint32_t)strtoul(e, NULL, 16);
		}
		if (__builtin_expect(s_watch_ea && has_ea && (ea & ~3u) == (s_watch_ea & ~3u), false)) {
			uint32_t rS = (op >> 21) & 31;
			uint32_t prim = op >> 26;
			if (prim >= 52 && prim <= 55) {   // stfs/stfsu/stfd/stfdu — FP store
				uint64_t bits = cpu->fpr_dw(rS);
				// stfd writes the 8-byte double big-endian; [ea] = high word; for
				// stfs the stored single is the converted form, but the high word of
				// the double bit-pattern is the relevant probe for our copy case.
				fprintf(stderr, "[ITRACE-EA] pc=%08x op=%08x ea=%08x preval=%08x "
				        "FPstore f%u bits=%016llx -> [ea]=%08x\n", ipc, op, ea, val,
				        rS, (unsigned long long)bits, (uint32_t)(bits >> 32));
			} else
				fprintf(stderr, "[ITRACE-EA] pc=%08x op=%08x ea=%08x preval=%08x storeSrc(r%u)=%08x\n",
				        ipc, op, ea, val, rS, cpu->gpr(rS));
		}
	}
	iring_ent *e = &s_iring[s_iring_idx % IRING_SIZE];
	e->pc = ipc; e->op = op; e->ea = has_ea ? ea : 0; e->val = val;
	s_iring_idx++;
}

bool probe_should_log(uint64_t v) {
	// NS_PROBE_LINEAR=1 (instrument-batch item 3): fire on EVERY visit up to a
	// cap (default 32, NS_PROBE_CAP=N, decimal or 0x-hex) instead of the
	// logarithmic default — visit counts and sequences become readable.
	// Parse-once, zero cost difference when unset.
	static int s_linear = -1;
	static uint64_t s_cap = 32;
	if (__builtin_expect(s_linear < 0, false)) {
		const char *e = getenv("NS_PROBE_LINEAR");
		s_linear = (e && atoi(e)) ? 1 : 0;
		const char *c = getenv("NS_PROBE_CAP");
		if (c && *c) {
			uint64_t n = strtoull(c, NULL, 0);
			if (n) s_cap = n;
		}
		if (s_linear)
			fprintf(stderr, "[PROBE] linear sampling: every visit up to %llu (NS_PROBE_LINEAR)\n",
			        (unsigned long long)s_cap);
	}
	if (v == 0) return false;
	if (s_linear) return v <= s_cap;
	// Log at powers of 10: 1, 10, 100, 1000, ...
	uint64_t p = 1;
	while (p <= v) {
		if (v == p) return true;
		p *= 10;
	}
	return false;
}

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static int parse_probes(const char *env) {
	if (!env || !*env) return 0;
	char *buf = strdup(env);
	int count = 0;
	// Split on ';' for multiple probes
	char *saveptr1 = NULL;
	char *tok = strtok_r(buf, ";", &saveptr1);
	while (tok && count < PROBE_MAX) {
		probe_entry *p = &s_probes[count];
		p->visits = 0;
		p->n_fields = 0;
		p->dump_all = true;
		p->gate_reg = -1;       // ungated by default
		p->gate_lr = false;
		p->gate_always = false;
		p->gate_val = 0;
		p->gate_hits = 0;
		{ const char *gs = getenv("NS_PROBE_GATE_SKIP"); p->gate_skip = gs ? (uint32_t)strtoul(gs, NULL, 0) : 0; }
		{ const char *gc = getenv("NS_PROBE_GATE_CAP"); p->gate_cap = gc ? (uint32_t)strtoul(gc, NULL, 0) : 8; }
		// Split on ':' — first part is PC[@gate], optional second part is field list
		char *colon = strchr(tok, ':');
		if (colon) {
			*colon = '\0';
			p->dump_all = false;
			// Optional gate: 0xPC@rN=0xVAL, 0xPC@lr=0xVAL, or 0xPC@always.
			char *at = strchr(tok, '@');
			if (at) {
				*at = '\0';
				char *gspec = at + 1;
				char gate_name[64];
				strncpy(gate_name, gspec, sizeof(gate_name) - 1);
				gate_name[sizeof(gate_name) - 1] = '\0';
				bool gate_parsed = false;
				if ((gspec[0] == 'r' || gspec[0] == 'R')) {
					char *eq = strchr(gspec, '=');
					if (eq) {
						*eq = '\0';
						char *reg_end = NULL;
						long gr = strtol(gspec + 1, &reg_end, 10);
						char *value_end = NULL;
						unsigned long gate_value = strtoul(eq + 1, &value_end, 16);
						if (reg_end != gspec + 1 && *reg_end == '\0' && gr >= 0 && gr <= 31 &&
						    value_end != eq + 1 && *value_end == '\0') {
							p->gate_reg = (int)gr;
							p->gate_val = (uint32_t)gate_value;
							gate_parsed = true;
						}
					}
				} else if (strncmp(gspec, "lr=", 3) == 0 || strncmp(gspec, "LR=", 3) == 0) {
					char *value_end = NULL;
					unsigned long gate_value = strtoul(gspec + 3, &value_end, 16);
					if (value_end != gspec + 3 && *value_end == '\0') {
						p->gate_lr = true;
						p->gate_val = (uint32_t)gate_value;
						gate_parsed = true;
					}
				} else if (strcmp(gspec, "always") == 0 || strcmp(gspec, "ALWAYS") == 0) {
					/* Bounded every-visit logging is the positive-control alternative when
					 * every useful selector is a run-local guest pointer. */
					p->gate_always = true;
					gate_parsed = true;
				}
				if (!gate_parsed)
					fprintf(stderr, "[PROBE] unknown or malformed gate '%s' ignored\n", gate_name);
			}
			p->pc = (uint32_t)strtoul(tok, NULL, 16);
			// Parse comma-separated fields
			char *saveptr2 = NULL;
			char *field = strtok_r(colon + 1, ",", &saveptr2);
			while (field && p->n_fields < 16) {
				// Skip leading whitespace
				while (*field == ' ') field++;
				char *field_end = field + strlen(field);
				while (field_end > field && field_end[-1] == ' ') *--field_end = '\0';
				char field_name[96];
				strncpy(field_name, field, sizeof(field_name) - 1);
				field_name[sizeof(field_name) - 1] = '\0';
				bool parsed = false;
				if (strcmp(field, "cr") == 0) {
					p->fields[p->n_fields].type = PROBE_CR;
					p->n_fields++;
					parsed = true;
				} else if (strcmp(field, "xer") == 0) {
					p->fields[p->n_fields].type = PROBE_XER;
					p->n_fields++;
					parsed = true;
				} else if (strcmp(field, "lr") == 0) {
					p->fields[p->n_fields].type = PROBE_LR;
					p->n_fields++;
					parsed = true;
				} else if (strcmp(field, "bt") == 0) {
					p->fields[p->n_fields].type = PROBE_BT;
					p->n_fields++;
					parsed = true;
				} else if (field[0] == 'r' && field[1] >= '0' && field[1] <= '9') {
					// GPR: r0..r31
					p->fields[p->n_fields].type = PROBE_GPR;
					p->fields[p->n_fields].value = (uint32_t)atoi(field + 1);
					if (p->fields[p->n_fields].value <= 31) {
						p->n_fields++;
						parsed = true;
					}
				} else if (field[0] == '[') {
					// Memory: [0xADDR] or register-indirect range [rN:SIZE]
					char *inner = field + 1;
					char *bracket = strchr(inner, ']');
					if (bracket) *bracket = '\0';
					// Detect [rN:SIZE] vs [0xADDR]
					if ((inner[0] == 'r' || inner[0] == 'R') &&
					    inner[1] >= '0' && inner[1] <= '9') {
						// Register-indirect memory range: [rN:SIZE]
						char *colon2 = strchr(inner, ':');
						if (colon2) {
							*colon2 = '\0';
							uint32_t regnum = (uint32_t)atoi(inner + 1);
							uint32_t sz = (uint32_t)strtoul(colon2 + 1, NULL, 16);
							if (sz > 0x1000) sz = 0x1000;  // clamp to 4KB
							if (sz == 0) sz = 4;             // minimum one word
							if (regnum <= 31) {
								p->fields[p->n_fields].type  = PROBE_MEM_REG;
								p->fields[p->n_fields].value = regnum;
								p->fields[p->n_fields].size  = sz;
								p->n_fields++;
								parsed = true;
							}
						}
					} else {
						// Absolute guest address: [0xADDR]
						p->fields[p->n_fields].type  = PROBE_MEM;
						p->fields[p->n_fields].value = (uint32_t)strtoul(inner, NULL, 16);
						p->fields[p->n_fields].size  = 0;
						p->n_fields++;
						parsed = true;
					}
				}
				if (!parsed)
					fprintf(stderr, "[PROBE] 0x%08x unknown or malformed field '%s' ignored\n",
					        p->pc, field_name);
				field = strtok_r(NULL, ",", &saveptr2);
			}
			if (field)
				fprintf(stderr, "[PROBE] 0x%08x field cap (16) reached; remaining fields ignored\n",
				        p->pc);
		} else {
			p->pc = (uint32_t)strtoul(tok, NULL, 16);
		}
		if (p->gate_always)
			fprintf(stderr, "[PROBE] 0x%08x gated on every visit "
			        "(skip %u cap %u), %d field(s)\n",
			        p->pc, p->gate_skip, p->gate_cap, p->n_fields);
		else if (p->gate_lr)
			fprintf(stderr, "[PROBE] 0x%08x gated on lr==0x%08x "
			        "(skip %u cap %u), %d field(s)\n",
			        p->pc, p->gate_val, p->gate_skip, p->gate_cap, p->n_fields);
		else if (p->gate_reg >= 0)
			fprintf(stderr, "[PROBE] 0x%08x gated on r%d==0x%08x "
			        "(skip %u cap %u), %d field(s)\n",
			        p->pc, p->gate_reg, p->gate_val, p->gate_skip,
			        p->gate_cap, p->n_fields);
		/* #216 Part A - probe-split blind-spot warning. NS_PROBE_PC fires at PowerPC
		 * JIT block-entry. If armed on a 68k LOGICAL PC, it will NEVER fire: that code
		 * is DR-emulated 68k, not a PowerPC block - the blind opposite of what this
		 * hook sees. This is the exact mismatch that made the #201 arc misread a silent
		 * probe as "code never runs". Warn at arm time and point at NS_PROBE_68K.
		 *
		 * BYTE-ACCURATE (2026-07-16): first read the opcode bytes at p->pc and classify
		 * 68k-vs-PPC by the same tells as tools/classify-probe-target.py. The address
		 * prefix is unreliable (0x5000f2b0 = 68k, but PPC is interspersed in the same
		 * 0x5000xxxx band) — the bytes are the truth. If the bytes say 68k we warn with
		 * certainty; if they say PPC we STAY SILENT even inside the 0x5000xxxx band
		 * (killing the old false-positive on interspersed PPC PCs). Only when the bytes
		 * give no strong tell do we fall back to the wide prefix heuristic below.
		 *
		 * PREFIX FALLBACK RANGE [0x50000000, 0x500d0000): the 68k Toolbox/boot band, per
		 * docs/newworld-boot/ADDRESS-CODEX.md - covers StartBoot/parcels (0x5000xxxx),
		 * the #201 font park 0x50035fd0, and the accl/font builders (0x5006xxxx);
		 * stops before the PPC CFM cluster at 0x500dxxxx (0x500d113c/0x500d3f14) and
		 * the NK at 0x5031xxxx. This HEURISTIC deliberately errs WIDE: a MISS (no
		 * warning on a real 68k PC) is the #201 trap (silent read as truth, HIGH harm);
		 * a false-positive on an interspersed PPC PC is LOW harm (probe just doesn't
		 * fire, user moves on). */
		{
			int world = ns_probe_world_from_bytes(p->pc);
			if (world == 1) {
				fprintf(stderr,
					"[PROBE] \xe2\x9a\xa0 0x%08x decodes as 68k (opcode bytes: link.w a6 / movem.l / "
					"bsr.l tell). NS_PROBE_PC fires at PowerPC JIT block-entry and is BLIND to "
					"DR-emulated 68k code - this probe will NEVER fire. Use NS_PROBE_68K, or the "
					"NS_DR_R24_STREAM 68k-PC stream, for 68k addresses.\n",
					p->pc);
			} else if (world == 0 && p->pc >= 0x50000000u && p->pc < 0x500d0000u) {
				fprintf(stderr,
					"[PROBE] \xe2\x9a\xa0 0x%08x is in the 68k Toolbox/boot band (0x5000xxxx) and its "
					"bytes gave no strong PPC tell. NS_PROBE_PC fires at PowerPC block-entry and is "
					"BLIND to DR-emulated 68k code - it may never fire. Confirm the world with "
					"tools/classify-probe-target.py; use NS_PROBE_68K for 68k addresses.\n",
					p->pc);
			}
		}
		count++;
		tok = strtok_r(NULL, ";", &saveptr1);
	}
	if (tok)
		fprintf(stderr, "[PROBE] probe cap (8) reached; remaining targets ignored\n");
	free(buf);
	if (count > 0 && !s_probe_summary_registered) {
		s_probe_summary_registered = true;
		atexit(ns_probe_summary_atexit);
	}
	return count;
}
#endif

// EAGER ARM (#1256). parse_probes() was called from exactly one place — inside the
// JIT block-entry hook — so on a run that never reaches that hook there was no
// "[PROBE] Parsed N probe(s)" receipt and no atexit(ns_probe_summary_atexit)
// registration: a dead lane produced the same total silence as an unset variable,
// and the [PROBE-SUM] rows that exist precisely to make a zero legible never
// printed. Arming here lets execute() parse at depth 1. Self-latching; when
// NS_PROBE_PC is unset this is one getenv at startup and nothing thereafter.
void ns_probe_pc_arm(void) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	// Report an armed-but-unreached runtime observer even on a blind CPU lane.
	ns_runtime_pc_enabled();
	if (s_probe_count >= 0) return;
	s_probe_count = parse_probes(getenv("NS_PROBE_PC"));
	if (s_probe_count > 0)
		fprintf(stderr, "[PROBE] Parsed %d probe(s) from NS_PROBE_PC\n", s_probe_count);
#else
	s_probe_count = 0;
#endif
}

// #1317: the SAME three arms, reachable from a lane that never calls execute().
//
// TECHNICAL. #1256 arms NS_M18_REACH, NS_M18_TRACE_68K and NS_PROBE_PC from the
// `execute_depth == 1` bank in powerpc_cpu::execute(). The NS_TEST_JIT=1 opcode
// harness (ns_test_run_vector() in sheepshaver_glue.cpp) does not go through
// execute() on its success path: it compiles each block itself and calls the
// entry thunk directly, so the depth-1 bank never runs, nothing arms, and no
// atexit dumper is registered. The harness calls this instead.
//
// PLAIN. Without it, arming an instrument under NS_TEST_JIT=1 produced TOTAL
// silence -- no armed receipt, no VOID line, nothing -- which is byte-identical
// to not arming it at all, in the one lane whose whole job is interpreter-vs-JIT
// differentials. An operator reads that silence as "measured, nothing there".
//
// This does NOT widen the observer bank (the #1317 "do not"): the hooks stay
// exactly where they are, and in this harness they genuinely do not run. The
// point is that the run now SAYS SO -- VOID -- rather than going quiet.
//
// Returns true iff at least one of the three actually armed, so the caller can
// print its harness-specific reason only when somebody is waiting on a number.
bool ns_block_observers_arm_for_harness(void) {
	ns_m18_reach_arm();
	ns_m18_t68k_arm();
	ns_probe_pc_arm();
	return s_reach_enabled == 1 || s_t68k_enabled == 1 || s_probe_count > 0;
}

// ---------------------------------------------------------------------------
// NS_SEED_MEM: no-recompile guest-memory poke knob (developer aid). Mirrors the
// NS_PROBE_PC style. Two forms:
//   NS_SEED_MEM=0xADDR=0xVAL[;...]         immediate: applied once at the
//                                          NW-trampoline-end "post-init" point
//                                          (ns_seed_mem_apply_immediate).
//   NS_SEED_MEM=0xPC:0xADDR=0xVAL[;...]    PC-triggered: applied at the FIRST
//                                          block-entry visit of 0xPC, paralleling
//                                          the NS_PROBE_PC block-entry hook.
//   NS_SEED_MEM=@SEC:0xADDR=0xVAL[;...]    TIME-DELAYED: applied at the first
//                                          periodic check at/after SEC elapsed
//                                          seconds (5 s granularity). Checked from
//                                          BOTH the JIT and interpreter heartbeat
//                                          sites, so — unlike the PC form — it is
//                                          NOT blind to decode-cache/interpreter
//                                          code. Use for LATE-boot injection (e.g.
//                                          after the desktop settles), which the PC
//                                          form cannot reach and the immediate form
//                                          fires too early for.
// Each seed is a single 32-bit write. MMIO-range addresses are refused (like the
// probe). Up to SEED_MAX entries. Born from the NK spike where a KDP field had to
// be re-seeded AFTER the nanokernel zeroed it — the PC form does that with no
// rebuild. NOTE: like NS_PROBE_PC, the block-entry hook lives only in the JIT
// dispatch path, so the PC-triggered form fires in JIT execution (boot + the
// NS_TEST_JIT harness loop), not in pure interpreter execution. The immediate form
// fires at NW-trampoline-end, which a boot reaches but the NS_TEST_HEX harness does
// not.
struct seed_entry {
	bool     has_pc;     // true => PC-triggered
	bool     has_delay;  // true => time-delayed (@SEC form)
	bool     has_watch;  // true => guest-state predicate (?WADDR~WVAL form)
	uint32_t pc;         // trigger PC (valid when has_pc)
	double   delay_s;    // fire when elapsed >= delay_s (valid when has_delay)
	uint32_t watch_addr; // guest word to poll   (valid when has_watch)
	uint32_t watch_val;  // fire when *watch_addr == watch_val (unless watch_nonzero)
	bool     watch_nonzero; // no ~VAL given => fire when *watch_addr != 0
	uint32_t addr;       // guest address to write
	uint32_t val;        // 32-bit value to write
	bool     fired;      // one-shot: applied already
};
#define SEED_MAX 16
static seed_entry s_seeds[SEED_MAX];
int s_seed_count = -1;   // -1 = not yet parsed

#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
static int parse_seeds(const char *env) {
	if (!env || !*env) return 0;
	char *buf = strdup(env);
	int count = 0;
	char *saveptr = NULL;
	char *tok = strtok_r(buf, ";", &saveptr);
	while (tok && count < SEED_MAX) {
		while (*tok == ' ') tok++;
		// Each token is "ADDR=VAL" or "PC:ADDR=VAL".
		char *eq = strchr(tok, '=');
		if (!eq) { tok = strtok_r(NULL, ";", &saveptr); continue; }
		*eq = '\0';
		const char *valstr = eq + 1;
		seed_entry *s = &s_seeds[count];
		s->fired = false;
		s->has_delay = false;
		s->has_watch = false;
		s->delay_s = 0.0;
		s->watch_addr = 0;
		s->watch_val = 0;
		s->watch_nonzero = false;
		s->val = (uint32_t)strtoul(valstr, NULL, 16);
		char *colon = strchr(tok, ':');
		if (tok[0] == '?' && strrchr(tok, ':')) {
			// "?WADDR~WVAL:ADDR=VAL" — GUEST-STATE predicate. Fires when the guest
			// word at WADDR reads WVAL, i.e. on what the guest has actually DONE,
			// not on wall-clock. Preferred over @SEC: a fixed delay silently fires
			// at the wrong boot phase whenever timing shifts (instrumented runs,
			// time-scaling, a faster/slower host) and yields a misleading result.
			char *lastcolon = strrchr(tok, ':');
			*lastcolon = '\0';
			s->has_pc = false;
			s->has_watch = true;
			s->pc = 0;
			char *tilde = strchr(tok + 1, '~');
			if (tilde) {
				*tilde = '\0';
				s->watch_val = (uint32_t)strtoul(tilde + 1, NULL, 16);
			} else {
				// No ~VAL: fire when the word becomes NON-ZERO. This is the form to
				// reach for -- most "the guest has done X" signals are pointers that
				// differ run to run (DefVCBPtr, queue heads), so equality on a literal
				// would be brittle in exactly the way a wall-clock delay is.
				s->watch_nonzero = true;
			}
			s->watch_addr = (uint32_t)strtoul(tok + 1, NULL, 16);
			s->addr = (uint32_t)strtoul(lastcolon + 1, NULL, 16);
		} else if (colon && tok[0] == '@') {
			// "@SEC:ADDR=VAL" — TIME-DELAYED: fire at the first periodic check at
			// or after SEC elapsed seconds. Checked from BOTH the JIT and the
			// interpreter 5-second heartbeat sites, so unlike the PC form it is
			// NOT blind to decode-cache/interpreter-resident code — which is why
			// it exists (#332: late-boot injection had no working trigger; the PC
			// form never fired for late System code and the immediate form landed
			// before Event Manager init wiped the target).
			*colon = '\0';
			s->has_pc = false;
			s->has_delay = true;
			s->pc = 0;
			s->delay_s = strtod(tok + 1, NULL);
			s->addr = (uint32_t)strtoul(colon + 1, NULL, 16);
		} else if (colon) {
			*colon = '\0';
			s->has_pc = true;
			s->pc   = (uint32_t)strtoul(tok, NULL, 16);
			s->addr = (uint32_t)strtoul(colon + 1, NULL, 16);
		} else {
			s->has_pc = false;
			s->pc   = 0;
			s->addr = (uint32_t)strtoul(tok, NULL, 16);
		}
		count++;
		tok = strtok_r(NULL, ";", &saveptr);
	}
	free(buf);
	return count;
}
#endif

static void seed_apply(seed_entry *s) {
	if (s->fired) return;
	s->fired = true;
	if (vm_is_mmio(s->addr)) {
		fprintf(stderr, "[SEED] addr=0x%08x val=0x%08x REFUSED (MMIO range)\n",
		        s->addr, s->val);
		fflush(stderr);
		return;
	}
	// The ROM area is vm_protect()ed READ|EXECUTE before the guest starts
	// (main_unix.cpp "write protect ROM"), so a plain write into it never lands: the
	// store faults, the memory-fault handler skips it, and the poke silently does
	// nothing. Grant write to the covering host pages for the duration of the store,
	// then restore. Without this, ROM seeds reported "applied" and changed nothing —
	// a 25-second boot-stall A/B was run twice against an unmodified ROM before the
	// read-back below caught it.
	const uint32_t kRomAreaSize = 0x500000u;   // ROM_AREA_SIZE (cpu_emulation.h)
	const bool     in_rom = ROMBaseHost && s->addr >= ROMBase &&
	                        s->addr - ROMBase < kRomAreaSize;
	host_page_span rom_span = { NULL, 0, false };
	if (in_rom)
		/* Unprotect the page the STORE actually targets. vm_write_memory_4() resolves
		 * through vm_do_get_real_address(), which need not equal ROMBaseHost+offset. */
		rom_span = ns_page_write_begin(vm_do_get_real_address(s->addr), 4);

	vm_write_memory_4(s->addr, s->val);
	// NewSheep (ns_m18): the seed targets NATMEM above, but the HEAVY 68k emulator reads
	// its low-mem [0..0x3000) from the PRIVATE NATMEM_EMU page (the NATMEM write above is
	// the PPC vector page, invisible to the 68k). For a low-mem seed, ALSO write the EMU
	// page so the poke reaches what the 68k actually reads. No-op unless NATMEM_EMU is
	// built (weak ns_m18_natmem_emu_base=0). Mirrors the EMU-aware probe-READ fix.
	bool emu_dup = false;
	if (ns_m18_natmem_emu_base && s->addr < 0x3000u) {
		*(volatile uint32_t *)(uintptr_t)ns_m18_guest_host_addr(s->addr) = __builtin_bswap32(s->val);
		emu_dup = true;
	}

	// Read back through the SAME path the probe/guest reads, and report what memory
	// actually holds — never what we asked it to hold. A diagnostic that claims a
	// write it did not make sends the reader to a confidently wrong conclusion.
	const uint32_t after  = vm_read_memory_4(s->addr);
	const bool     landed = (after == s->val);

	ns_page_write_end(rom_span);

	const char *note = emu_dup ? " (+EMU page)" : "";
	char trigger[96];
	if (s->has_pc)
		snprintf(trigger, sizeof trigger, "pc=0x%08x", s->pc);
	else if (s->has_watch)
		snprintf(trigger, sizeof trigger, "watch [0x%08x]%s", s->watch_addr,
		         s->watch_nonzero ? "!=0" : "==match");
	else if (s->has_delay)
		snprintf(trigger, sizeof trigger, "t=@%.0fs", s->delay_s);
	else
		snprintf(trigger, sizeof trigger, "pc=immediate");

	if (landed)
		fprintf(stderr, "[SEED] %s addr=0x%08x val=0x%08x applied%s\n",
		        trigger, s->addr, s->val, note);
	else
		fprintf(stderr, "[SEED] %s addr=0x%08x val=0x%08x FAILED — reads back 0x%08x "
		        "(write did not land; this seed tested NOTHING) host=%p unprotect=%s%s\n",
		        trigger, s->addr, s->val, after, vm_do_get_real_address(s->addr),
		        !in_rom ? "n/a" : (rom_span.granted ? "ok" : "REFUSED"), note);
	fflush(stderr);
}

static inline void ns_seed_mem_ensure_parsed() {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	if (__builtin_expect(s_seed_count < 0, false)) {
		s_seed_count = parse_seeds(getenv("NS_SEED_MEM"));
		if (s_seed_count > 0)
			fprintf(stderr, "[SEED] parsed %d seed(s) from NS_SEED_MEM\n", s_seed_count);
	}
#else
	s_seed_count = 0;
#endif
}

// Immediate seeds (no PC): apply once at the post-init point. Non-static: called
// from the NW-trampoline-end in sheepshaver_glue.cpp.
void ns_seed_mem_apply_immediate(void) {
	ns_seed_mem_ensure_parsed();
	if (s_seed_count <= 0) return;
	for (int i = 0; i < s_seed_count; i++)
		// NB: exclude has_delay — those belong to ns_seed_mem_check_time(), not here.
		if (!s_seeds[i].has_pc && !s_seeds[i].has_delay && !s_seeds[i].has_watch) seed_apply(&s_seeds[i]);
}

// Periodic seeds — the two forms that are polled rather than PC-hooked:
//   ?WADDR~WVAL  guest-STATE predicate: fires when the guest word at WADDR reads
//                WVAL. Timing-independent — PREFER THIS. A trigger keyed to guest
//                state stays correct when boot timing shifts; a wall-clock delay
//                does not (it fires at whatever phase happens to be running then,
//                producing a confidently wrong result).
//   @SEC         wall-clock fallback: fires once elapsed >= SEC. Use only when no
//                guest-observable predicate exists for the moment you want.
// Called from the 5-second heartbeat check on BOTH the JIT and interpreter dispatch
// paths, so these fire regardless of which path the code of interest runs on (the
// PC-triggered form is blind to decode-cache/interpreter-resident code).
// NOTE on the predicate read: ns_m18_zone_rdword() resolves low-mem (<0x3000) via
// the 68k-arena page and higher addresses via plain NATMEM — so low-mem globals
// (DefVCBPtr, DrvQHdr, ...) read correctly, but an arena-resident (NATMEM_EMU)
// structure address does NOT. Watch a low-mem global, not a heap pointer target.
void ns_seed_mem_check_periodic(double elapsed_s) {
	ns_seed_mem_ensure_parsed();
	if (__builtin_expect(s_seed_count <= 0, true)) return;
	for (int i = 0; i < s_seed_count; i++) {
		seed_entry *s = &s_seeds[i];
		if (s->fired) continue;
		if (s->has_watch) {
			uint32_t w = ns_m18_zone_rdword(s->watch_addr);
			if (w == 0xffffffffu) continue;   // unreadable/unmapped: not a match
			if (s->watch_nonzero ? (w != 0) : (w == s->watch_val)) seed_apply(s);
		} else if (s->has_delay && elapsed_s >= s->delay_s) {
			seed_apply(s);
		}
	}
}

// NS_M18_BOOT_LADDER=1 — read-only NewSheep twin of qemu-boot-ladder.py.
// This records portable low-memory landmark ORDER, never QEMU addresses, event
// ownership, or wall-clock causality. It deliberately reads the HEAVY 68k view:
// ns_m18_zone_rdword() resolves low memory through NATMEM_EMU rather than the
// PPC vector/identity page. The two unaligned longs are assembled bytewise so
// Ticks ($16a) and DefVCBPtr ($352) cannot accidentally borrow adjacent bytes.
int s_boot_ladder_state = -1;
static NsBootLadderState s_boot_ladder;
static double s_boot_ladder_last_elapsed = 0.0;

static void ns_boot_ladder_read_bytes(uint32_t ea, uint8_t *bytes, unsigned count)
{
	uint32_t aligned = 0xffffffffu;
	uint32_t word = 0;
	for (unsigned i = 0; i < count; ++i) {
		const uint32_t here = (ea + i) & ~3u;
		if (here != aligned) {
			aligned = here;
			word = ns_m18_zone_rdword(aligned);
		}
		bytes[i] = (uint8_t)(word >> (24u - 8u * ((ea + i) & 3u)));
	}
}

static uint32_t ns_boot_ladder_rd32(uint32_t ea)
{
	uint8_t bytes[4];
	ns_boot_ladder_read_bytes(ea, bytes, sizeof bytes);
	return ns_boot_ladder_be32(bytes);
}

/* ---------------------------------------------------------------------------
 * [BOMB-PC] — NS_M18_BOMB_PC (default-off, read-only): name the FAULTING 68k PC
 * behind the strict QMP-authored ON256 illegal-instruction System Error.
 *
 * WHY THIS EXISTS.  The authored ON256 arm reports DSErrCode $AF0 = 3, but
 * neither UI-auth samples nor FE06 selector counts identify the interrupted
 * 68k opcode.  The earlier #1151 instrument is a method precedent only.
 * This port recovers that evidence at the exception-delivery edge:
 *
 *   1. UI-auth samples DSErrCode thousands of 68k instructions AFTER the
 *      fault; by then the handler owns the machine.  This instrument is a true
 *      EDGE HOOK on the DR's own 68k PC (r24) entering the 68k exception-vector
 *      stub table, i.e. the first 68k instruction of exception delivery.  The
 *      last r24 recorded before that edge is the faulting instruction.
 *   2. A7 is gpr[1] on the DR reg map — disasm-confirmed at a7trace_record
 *      (#269) and matching probe68k_map_reg(). Reading gpr[23] in #1151 once
 *      produced a false "no frame" result. Both slots are printed and labelled.
 *
 * TRIGGER.  Default band [0x500049b4, 0x500049b8) — the 2-byte-spaced ROM stub
 * table the measured vector table at guest 0 points into (index 4 = ILLEGAL
 * 0x500049b4; DR r24 usually observes the leader at +2).  It is
 * deliberately NARROW: the handler locus 0x50004a14..0x50004aba that the prior
 * round found is ALSO ordinary early-ROM Toolbox-init territory (the boot is
 * known to sit at 0x50004ab0 during init), so a band covering it would burn
 * every fire before the bomb.  Override with NS_M18_BOMB_PC=lo-hi (hex).
 *
 * THE r24 +2 CONVENTION is NOT assumed away.  While the DR executes the 68k word
 * at X, r24 reads X+2 (DIAGNOSTICS.md).  Rather than silently subtracting 2, the
 * dump prints a guest-memory window spanning prev-0x20..prev+0x10 so the reader
 * can settle parity from the bytes themselves, and prints both prev and prev-2
 * as candidate fault PCs.
 *
 * RING.  1024 deduped r24 values with per-slot repeat counts, so the trajectory
 * INTO the fault is recoverable, not just its last step.  Independent of
 * NS_DR_R24_RING (that ring is 2M entries and atexit-dumped; this one must
 * survive being read at the edge, and must not require another env var).
 *
 * OBSERVER DISCIPLINE.  Reads guest registers and guest memory only; never
 * writes; refuses MMIO.  Cost when disarmed: one predicted-not-taken branch on a
 * cached int per DR dispatch.
 */
#define NS_BOMBPC_RING 1024u
int      s_bombpc_state = -1;     /* -1 unparsed, 0 off, 1 armed */
static uint32_t s_bombpc_lo    = 0x500049b4u;
static uint32_t s_bombpc_hi    = 0x500049b8u;
static uint32_t s_bombpc_max   = 1;
static uint32_t s_bombpc_fires = 0;
static uint32_t s_bombpc_ring[NS_BOMBPC_RING];
static uint32_t s_bombpc_cnt[NS_BOMBPC_RING];
static uint32_t s_bombpc_bpc[NS_BOMBPC_RING];
static uint32_t s_bombpc_idx  = 0;       /* monotonic; wraps modulo size at use */
/* Control-transfer log.  A ring of 68k PCs alone cannot answer "what was the last
 * SANE control transfer" once the guest is walking linearly through non-code: the
 * interesting rows are the few NON-sequential steps, and they are diluted by
 * hundreds of +2 steps.  This records only the discontinuities, with a code window
 * at each SOURCE, so the branch that launched the walk is readable. */
#define NS_BOMBPC_XFER 16u
static uint32_t s_bombpc_xf_from[NS_BOMBPC_XFER];
static uint32_t s_bombpc_xf_to[NS_BOMBPC_XFER];
static uint32_t s_bombpc_xf_bpc[NS_BOMBPC_XFER];
static uint32_t s_bombpc_xf_idx = 0;
static uint32_t s_bombpc_prev = 0;
static bool     s_bombpc_have_prev = false;
static bool     s_bombpc_prev_inband = false;

/* THIRD, INDEPENDENT recovery of the faulting PC, and a DUAL-VIEW read of the
 * low-memory cells it lives in.
 *
 * The SysError funnel at 0x50004970 pops the exception frame and saves the
 * faulting PC to low-mem [$C70] and the SR to [$C74] (ADDRESS-CODEX), while
 * [$AF0] carries the System Error ID the ROM derived from which stub table entry
 * was taken.  Reading those at exit is a method that shares NOTHING with either
 * the exception-frame decode or the r24 ring, so three-way agreement is real
 * corroboration rather than one measurement restated.
 *
 * LOW MEMORY [0, 0x3000) HAS TWO HOST VIEWS on the HEAVY path: the 68k arena's
 * private NATMEM_EMU overlay page, and plain flat NATMEM.  Different lanes can
 * resolve a store there differently, so BOTH are printed side by side and
 * labelled.  A disagreement is a finding in its own right, not a value to pick
 * between; this deliberately refuses to choose one. */
static uint32_t ns_bombpc_rd32(uint32_t ea);
static uint64_t s_bombpc_unreadable = 0;
static void ns_bombpc_lowmem_dual(const char *label, uint32_t ea)
{
	const uint32_t emu = ns_bombpc_rd32(ea);
	uint32_t flat_be = 0xffffffffu;
#if defined(__APPLE__) && defined(__MACH__)
	uint8_t b[4]; mach_vm_size_t copied = 0;
	if (mach_vm_read_overwrite(mach_task_self(),
	        (mach_vm_address_t)((uint64_t)NATMEM_OFFSET + ea), sizeof b,
	        (mach_vm_address_t)(uintptr_t)b, &copied) == KERN_SUCCESS && copied == sizeof b)
		flat_be = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
		          ((uint32_t)b[2] << 8) | b[3];
	else ++s_bombpc_unreadable;
#else
	++s_bombpc_unreadable;
#endif
	fprintf(stderr, "[BOMB-PC] lowmem %-9s [$%03x] emu_view=%08x flat_view=%08x %s\n",
	        label, ea, emu, flat_be,
	        emu == flat_be ? "(views AGREE)" : "(*** VIEWS DISAGREE ***)");
}

static void ns_bombpc_summary(void)
{
	if (s_bombpc_state != 1) return;
	fprintf(stderr, "[BOMB-PC] SUMMARY fires=%u ring_records=%u band=%08x-%08x\n",
	        s_bombpc_fires, s_bombpc_idx, s_bombpc_lo, s_bombpc_hi);
	ns_bombpc_lowmem_dual("DSErrCode", 0x0af0u);   /* System Error ID; 3 = illegal */
	ns_bombpc_lowmem_dual("faultPC", 0x0c70u);     /* popped from the exception frame */
	ns_bombpc_lowmem_dual("faultSR", 0x0c74u);
	fprintf(stderr, "[BOMB-PC] readable-status unreadable_reads=%llu (0xffffffff may be an unreadable sentinel)\n",
	        (unsigned long long)s_bombpc_unreadable);
	fflush(stderr);
}

static bool ns_bombpc_enabled(void)
{
	if (__builtin_expect(s_bombpc_state >= 0, true)) return s_bombpc_state == 1;
	const char *env = getenv("NS_M18_BOMB_PC");
	if (!env || !*env || !strcmp(env, "0")) { s_bombpc_state = 0; return false; }
	/* "lo-hi" (hex, 0x optional) overrides the default stub band. */
	const char *dash = strchr(env, '-');
	if (dash) {
		const uint32_t lo = (uint32_t)strtoul(env, NULL, 16);
		const uint32_t hi = (uint32_t)strtoul(dash + 1, NULL, 16);
		if (hi > lo) { s_bombpc_lo = lo; s_bombpc_hi = hi; }
	}
	const char *mx = getenv("NS_M18_BOMB_PC_MAX");
	if (mx && *mx) {
		unsigned long n = strtoul(mx, NULL, 0);
		if (n > 0 && n <= 8) s_bombpc_max = (uint32_t)n;
	}
	s_bombpc_state = 1;
	atexit(ns_bombpc_summary);
	fprintf(stderr, "[BOMB-PC] armed: 68k exception-stub band %08x-%08x, first %u entries, "
	        "ring=%u deduped r24\n", s_bombpc_lo, s_bombpc_hi, s_bombpc_max, NS_BOMBPC_RING);
	fflush(stderr);
	return true;
}

/* 32-bit diagnostic read using the boot ladder's historical mixed view:
 * low-mem < 0x3000 uses the arena page; higher addresses use FLAT NATMEM.
 * It does not identify the selected DR fetch after a SUBPAGE publication. */
static uint32_t ns_bombpc_rd32(uint32_t ea)
{
	if (vm_is_mmio(ea)) { ++s_bombpc_unreadable; return 0xffffffffu; }
#if defined(__APPLE__) && defined(__MACH__)
	uint8_t b[4];
	mach_vm_size_t copied = 0;
	const uint64_t host = ns_m18_guest_host_addr(ea);
	if (!host || mach_vm_read_overwrite(mach_task_self(),
	        (mach_vm_address_t)host, sizeof b,
	        (mach_vm_address_t)(uintptr_t)b, &copied) != KERN_SUCCESS ||
	    copied != sizeof b) {
		++s_bombpc_unreadable;
		return 0xffffffffu;
	}
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
	       ((uint32_t)b[2] << 8) | b[3];
#else
	(void)ea; ++s_bombpc_unreadable; return 0xffffffffu;
#endif
}

/* Compare the flat address with the 68k arena's SUBPAGE tail snapshot and its
 * physical companion. The exception frame names an interrupted PC, but a flat
 * NATMEM read does not prove which bytes the arena actually fetched (#1164). */
static void ns_bombpc_view_bytes(const char *view, uint32_t ea, uint64_t host)
{
	uint8_t b[16] = {};
	bool ok = false;
#if defined(__APPLE__) && defined(__MACH__)
	mach_vm_size_t copied = 0;
	ok = host && mach_vm_read_overwrite(mach_task_self(),
	        (mach_vm_address_t)host, sizeof b,
	        (mach_vm_address_t)(uintptr_t)b, &copied) == KERN_SUCCESS &&
	     copied == sizeof b;
#else
	(void)host;
#endif
	fprintf(stderr, "[BOMB-PC] view=%s ea=%08x host=%016llx status=%s bytes=",
	        view, ea, (unsigned long long)host, ok ? "READABLE" : "UNREADABLE");
	if (ok) for (unsigned i = 0; i < sizeof b; ++i) fprintf(stderr, "%02x", b[i]);
	fprintf(stderr, "\n");
}

static void ns_bombpc_views_at(uint32_t ea, uint32_t ppc_pc, uint32_t msr)
{
	const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
	const bool tail = ns_m18_vm_shadow_active_flag &&
	    g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE && g.pa >= g.ea &&
	    NsVmDirectRamContains(g.ea + g.size, g.pa - g.ea, ea, 16u);
	fprintf(stderr, "[BOMB-PC] view-context ea=%08x ppc_pc=%08x msr=%08x "
	        "shadow=%u mode=%u body=%08x..%08x tail=%08x..%08x route=%s\n",
	        ea, ppc_pc, msr, ns_m18_vm_shadow_active_flag, g.mode,
	        g.ea, g.ea + g.size, g.ea + g.size, g.union_end,
	        tail && NsVmArenaInstructionPc(ppc_pc) &&
	        NsVmShadowSubpageTailContains(g, msr, ea, 16u) ? "ARENA_TAIL_SNAPSHOT" :
	        "NO_ARENA_TAIL_PROOF");
	ns_bombpc_view_bytes("flat", ea, (uint64_t)NATMEM_OFFSET + ea);
	/* This is the PPC effective-address map, not the guest 68k VM page map.
	 * Printing both the result and this limit avoids treating a failed PPC
	 * translation as proof that the 68k target is unmapped. */
	uint32_t pml_pa = 0;
	pml_regime_t regime = {};
	const int pml_ok = pml_translate(pml_live(), ea, &pml_pa, &regime);
	fprintf(stderr, "[BOMB-PC] ppc-pml ea=%08x ok=%d pa=%08x regime=%u (not-68k-pte)\n",
	        ea, pml_ok, pml_pa, (unsigned)regime);
	if (!tail) return;
	const uint32_t offset = ea - (g.ea + g.size);
	ns_bombpc_view_bytes("tail_snapshot", ea, g.tail_host_base + offset);
	ns_bombpc_view_bytes("physical_companion", g.pa + g.size + offset,
	        (uint64_t)NATMEM_OFFSET + g.pa + g.size + offset);
}

static void ns_bombpc_mapping_at(uint32_t ea)
{
	/* This walk consults the live PPC SR/BAT/HTAB without mutating PTE R/C.
	 * The 68k VM manager's descriptor is a separate guest data structure; log
	 * its raw candidate cell, never call it a decoded mapping. */
	uint32_t pa = 0;
	const int ok = pml_live_translate_arch_data(ea, &pa);
	const NsVmShadowActiveGeometry g = ns_m18_vm_shadow_geometry;
	const uint32_t page = ea >> 12;
	const uint64_t cell = (uint64_t)g.pa + (uint64_t)page * 4u;
	fprintf(stderr, "[BOMB-PC] arch-data-walk ea=%08x ok=%d pa=%08x "
	        "candidate-68k-page=%08x candidate-array-cell=%08llx "
	        "(PPC walk; guest descriptor decoded separately below)\n",
	        ea, ok, pa, page, (unsigned long long)cell);
	if (ns_m18_vm_shadow_active_flag && g.mode == NS_VM_SHADOW_ACTIVE_SUBPAGE &&
	    cell >= g.pa && cell + 16u <= (uint64_t)g.pa + g.size) {
		ns_bombpc_view_bytes("candidate_page_descriptor", (uint32_t)cell,
		        (uint64_t)NATMEM_OFFSET + cell);
		const uint32_t value = ns_bombpc_rd32((uint32_t)cell);
		fprintf(stderr, "[BOMB-PC] candidate-descriptor page=%08x raw=%08x "
		        "inhtab_bit=%u (upper bits are HTAB index when set, not physical RPN)\n",
		        page, value, (value & 0x800u) ? 1u : 0u);
		if (!(value & 1u)) {
			fprintf(stderr, "[BOMB-PC] candidate-map status=NONRESIDENT\n");
		} else if (!(value & 0x800u)) {
			fprintf(stderr, "[BOMB-PC] candidate-map status=DIRECT frame=%08x\n",
			        value & 0xfffff000u);
		} else {
			/* Same guest descriptor decode as NsVmFlatPageDecode, with a
			 * live SDR1 and a bounded Mach read. An invalid PTE is a refusal. */
			const uint32_t sdr1 = pml_live_get_sdr1();
			const uint32_t htaborg = sdr1 & 0xffff0000u;
			const uint64_t bytes = (uint64_t)((sdr1 & 0x1ffu) + 1u) << 16;
			const uint64_t off = ((uint64_t)(value >> 12)) << 3;
			const uint64_t pte = (uint64_t)htaborg + off;
			const uint64_t ram_end = (uint64_t)RAMBase + RAMSize;
			if (!htaborg || bytes > 0x02000000u || off + 8u > bytes ||
			    pte < RAMBase || pte + 8u > ram_end) {
				fprintf(stderr, "[BOMB-PC] candidate-map status=REFUSED sdr1=%08x "
				        "pte=%08llx\n", sdr1, (unsigned long long)pte);
			} else {
				const uint64_t before = s_bombpc_unreadable;
				const uint32_t w0 = ns_bombpc_rd32((uint32_t)pte);
				const uint32_t w1 = ns_bombpc_rd32((uint32_t)pte + 4u);
				const bool valid = before == s_bombpc_unreadable && (w0 & 0x80000000u);
				fprintf(stderr, "[BOMB-PC] candidate-map status=%s sdr1=%08x "
				        "pte=%08llx words=%08x,%08x frame=%08x\n",
				        valid ? "INHTAB_VALID" : "REFUSED_INVALID_PTE", sdr1,
				        (unsigned long long)pte, w0, w1,
				        valid ? (w1 & 0xfffff000u) : 0u);
			}
		}
	}
}

static void ns_bombpc_fire(uint32_t r24, uint32_t bpc, powerpc_registers *r)
{
	const uint32_t n = ++s_bombpc_fires;
	const uint32_t prev = s_bombpc_prev;
	fprintf(stderr, "[BOMB-PC] fire=%u t=%.6f stub_r24=%08x prev_r24=%08x "
	        "(candidate fault PC: %08x, or %08x under the r24 prefetch+2 convention) "
	        "ppc_block=%08x r27=%08x msr=%08x\n",
	        n, fw_now(), r24, prev, prev, prev - 2u, bpc,
	        (uint32_t)r->gpr[27], (uint32_t)r->msr);

	/* Which vector was taken, read from the live 68k vector table at guest 0.
	 * Printed rather than asserted: if the table has moved (VBR), the reader
	 * sees that instead of a silently wrong vector name. */
	fprintf(stderr, "[BOMB-PC] vectab@0:");
	for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", ns_bombpc_rd32((uint32_t)i * 4u));
	fprintf(stderr, "\n");
	for (int i = 2; i < 16; i++)
		if (ns_bombpc_rd32((uint32_t)i * 4u) == r24 ||
		    ns_bombpc_rd32((uint32_t)i * 4u) + 2u == r24)
			fprintf(stderr, "[BOMB-PC] stub %08x == vector %d%s\n", r24, i,
			        i == 4 ? " (ILLEGAL INSTRUCTION)" :
			        i == 2 ? " (bus error)" : i == 3 ? " (address error)" : "");

	/* DR 68k register file.  D0-D7 = gpr[8..15], A0-A6 = gpr[16..22].  A7 is
	 * printed from BOTH candidate slots because the tree disagrees with itself:
	 * probe68k_map_reg() and a7trace_record say gpr[1] (disasm-confirmed),
	 * ns_m18_s90_stack_dump_now's comment says gpr[23]. */
	fprintf(stderr, "[BOMB-PC] regs");
	for (int g = 8; g < 16; g++)  fprintf(stderr, " D%d=%08x", g - 8, (uint32_t)r->gpr[g]);
	for (int g = 16; g < 23; g++) fprintf(stderr, " A%d=%08x", g - 16, (uint32_t)r->gpr[g]);
	fprintf(stderr, " A7(gpr1)=%08x A7alt(gpr23)=%08x\n",
	        (uint32_t)r->gpr[1], (uint32_t)r->gpr[23]);

	/* The 68k exception frame, read at DELIVERY (this hook) rather than at the
	 * DSErrCode poll.  A 68020 group-0/1 frame puts SR at +0, the PC at +2 and
	 * the format/vector word at +6. */
	const uint32_t a7 = (uint32_t)r->gpr[1];
	fprintf(stderr, "[BOMB-PC] frame@A7=%08x:", a7);
	for (int w = 0; w < 12; w++) fprintf(stderr, " %08x", ns_bombpc_rd32(a7 + (uint32_t)w * 4u));
	fprintf(stderr, "\n");

	/* Decode the 68020 group-1 exception frame the DR pushed: SR at +0, the
	 * FAULTING PC at +2, format/vector-offset at +6. Read at DELIVERY before
	 * the handler changes A7; compare the selected snapshot and live mapped
	 * bytes below, because a flat read at that PC is not the fetched opcode. */
	{
		const uint64_t unread_before = s_bombpc_unreadable;
		const uint32_t w0 = ns_bombpc_rd32(a7);          /* SR:hi  PC:hi-half */
		const uint32_t w1 = ns_bombpc_rd32(a7 + 4u);     /* PC:lo-half  fmt/vec */
		NsM18BombFrame frame = {};
		const uint32_t candidate_pc = (w0 << 16) | (w1 >> 16);
		const uint32_t fmtvec = w1 & 0xffffu;
		const bool frame_ok = (a7 & 1u) == 0 &&
		    ns_m18_bomb_frame_decode(w0, w1,
		        unread_before == s_bombpc_unreadable, &frame) &&
		    ns_r24_plausible_68k(frame.pc);
		fprintf(stderr, "[BOMB-PC] frame status=%s SR=%04x %s=%08x format=%u "
		        "vector_offset=%03x (vector %u) unreadable_delta=%llu\n",
		        frame_ok ? "VECTOR4_FRAME" : "REFUSED",
		        w0 >> 16, frame_ok ? "FAULT_PC" : "candidate_pc",
		        frame_ok ? frame.pc : candidate_pc,
		        fmtvec >> 12, fmtvec & 0x0fffu, (fmtvec & 0x0fffu) >> 2,
		        (unsigned long long)(s_bombpc_unreadable - unread_before));
		if (frame_ok) {
			ns_bombpc_views_at(frame.pc, bpc, (uint32_t)r->msr);
			ns_bombpc_mapping_at(frame.pc);
			/* A0 is a candidate branch target at delivery, not independent proof
			 * of its earlier producer. The transfer ring supplies that proof. */
			if (ns_r24_plausible_68k((uint32_t)r->gpr[16]))
				ns_bombpc_views_at((uint32_t)r->gpr[16], bpc, (uint32_t)r->msr);
			if (ns_r24_plausible_68k((uint32_t)r->gpr[16]))
				ns_bombpc_mapping_at((uint32_t)r->gpr[16]);
			fprintf(stderr, "[BOMB-PC] flat_window@%08x..%08x:",
			        frame.pc - 0x10u, frame.pc + 0x1cu);
			for (int w = 0; w < 12; w++)
				fprintf(stderr, " %08x", ns_bombpc_rd32(frame.pc - 0x10u + (uint32_t)w * 4u));
			fprintf(stderr, "\n");
		}
	}

	/* Historical flat-view window around the last pre-exception 68k PC. This
	 * aids ring parity but is not an opcode-fetch witness after publication. */
	const uint32_t win = prev - 0x20u;
	fprintf(stderr, "[BOMB-PC] flat_window@%08x..%08x:", win, prev + 0x10u);
	for (int w = 0; w < 13; w++) fprintf(stderr, " %08x", ns_bombpc_rd32(win + (uint32_t)w * 4u));
	fprintf(stderr, "\n");

	/* The discontinuities, oldest first, each with the guest words at the SOURCE so
	 * the branch instruction can be decoded rather than guessed. */
	{
		const uint32_t xhave = s_bombpc_xf_idx < NS_BOMBPC_XFER ? s_bombpc_xf_idx : NS_BOMBPC_XFER;
		fprintf(stderr, "[BOMB-PC] last %u control transfers (oldest first):\n", xhave);
		for (uint32_t k = xhave; k > 0; k--) {
			const uint32_t slot = (s_bombpc_xf_idx - k) % NS_BOMBPC_XFER;
			const uint32_t from = s_bombpc_xf_from[slot];
			fprintf(stderr, "[BOMB-PC]  xfer %08x -> %08x ppc_block=%08x",
			        from, s_bombpc_xf_to[slot], s_bombpc_xf_bpc[slot]);
			/* MEASURED THE HARD WAY: dumping the source window unconditionally
			 * SIGSEGV'd the boot (run bp-3-sup, from=0x220003f7).  A transfer
			 * endpoint can be a STALE r24 that only passed the arena gate, and
			 * ns_m18_guest_host_addr happily returns an in-range-but-unmapped host
			 * pointer.  Only dump inside the bands the boot actually executes 68k
			 * from -- an observer must never be able to kill its own run. */
			if (ns_r24_plausible_68k(from)) {
				fprintf(stderr, " src_flat@%08x:", from - 0x10u);
				for (int w = 0; w < 8; w++)
					fprintf(stderr, " %08x", ns_bombpc_rd32(from - 0x10u + (uint32_t)w * 4u));
			} else {
				fprintf(stderr, " src_flat=<implausible 68k PC, not dereferenced>");
			}
			fprintf(stderr, "\n");
		}
	}

	/* Trajectory into the fault: the ring, oldest first, "pc" or "pc*count". */
	const uint32_t have = s_bombpc_idx < NS_BOMBPC_RING ? s_bombpc_idx : NS_BOMBPC_RING;
	const uint32_t show = have < 400u ? have : 400u;
	fprintf(stderr, "[BOMB-PC] ring last %u of %u (oldest first, pc[*repeats] "
	        "[ppc_block on change]):\n", show, have);
	for (uint32_t k = show; k > 0; k--) {
		const uint32_t slot = (s_bombpc_idx - k) % NS_BOMBPC_RING;
		if ((show - k) % 8u == 0) fprintf(stderr, "[BOMB-PC]  ");
		if (s_bombpc_cnt[slot] > 1) fprintf(stderr, " %08x*%u", s_bombpc_ring[slot], s_bombpc_cnt[slot]);
		else                        fprintf(stderr, " %08x", s_bombpc_ring[slot]);
		fprintf(stderr, "@%08x", s_bombpc_bpc[slot]);
		if ((show - k) % 8u == 7u) fprintf(stderr, "\n");
	}
	fprintf(stderr, "\n");
	fflush(stderr);
}

/* Per-DR-dispatch hook.  Called from the same two dispatch sites as
 * ns_progress_hwm_record, which run unconditionally on both execute loops. */
void
ns_bombpc_record(uint32_t r24, uint32_t bpc, powerpc_registers *r)
{
	if (__builtin_expect(s_bombpc_state != 1, true)) {
		if (s_bombpc_state >= 0) return;
		if (!ns_bombpc_enabled()) return;
	}
	/* Same liveness discriminator every other r24 consumer uses: off-arena and
	 * implausible r24 values are STALE registers, not 68k PCs. */
	/* A plausible r24 outside the DR interpreter can be stale across a native
	 * excursion. Require the actual DR lane before treating a stub edge as live. */
	if (!ns_dr_r24_live(bpc)) return;
	/* Three bounded moments around the observed jump. A flat read alone cannot
	 * identify the arena fetch source; compare the detached tail before the
	 * transfer and at the exception. No guest state is changed. */
	static bool first_postpublish = false;
	static bool target_transfer = false;
	static unsigned target_stream = 0;
	if (!first_postpublish && ns_m18_vm_shadow_active_flag) {
		first_postpublish = true;
		fprintf(stderr, "[BOMB-PC] stage=first-postpublish-dr ppc=%08x r24=%08x r27=%08x msr=%08x\n",
		        bpc, r24, (uint32_t)r->gpr[27], (uint32_t)r->msr);
		ns_bombpc_views_at(0x0047930eu, bpc, (uint32_t)r->msr);
	}
	if (!target_transfer && ns_m18_vm_shadow_active_flag &&
	    (r24 == 0x004791e2u || r24 == 0x004791e4u)) {
		target_transfer = true;
		fprintf(stderr, "[BOMB-PC] stage=target-transfer ppc=%08x r24=%08x r27=%08x A0=%08x msr=%08x\n",
		        bpc, r24, (uint32_t)r->gpr[27], (uint32_t)r->gpr[16], (uint32_t)r->msr);
		ns_bombpc_views_at(0x004791e2u, bpc, (uint32_t)r->msr);
		ns_bombpc_mapping_at(0x004791e2u);
		ns_bombpc_views_at(0x0047930eu, bpc, (uint32_t)r->msr);
	}
	if (target_transfer && target_stream < 8u && r24 >= 0x004791e2u &&
	    r24 < 0x00479210u && (!s_bombpc_have_prev || r24 != s_bombpc_prev)) {
		++target_stream;
		fprintf(stderr, "[BOMB-PC] stage=target-stream index=%u ppc=%08x r24=%08x "
		        "r27=%08x msr=%08x (raw dispatch registers)\n",
		        target_stream, bpc, r24, (uint32_t)r->gpr[27], (uint32_t)r->msr);
		ns_bombpc_views_at(r24, bpc, (uint32_t)r->msr);
	}
	if (s_bombpc_have_prev && r24 == s_bombpc_prev) {
		if (s_bombpc_idx) s_bombpc_cnt[(s_bombpc_idx - 1u) % NS_BOMBPC_RING]++;
		return;
	}
	const bool inband = (r24 >= s_bombpc_lo && r24 < s_bombpc_hi);
	if (inband && s_bombpc_have_prev && !s_bombpc_prev_inband &&
	    s_bombpc_fires < s_bombpc_max)
		ns_bombpc_fire(r24, bpc, r);
	if (s_bombpc_have_prev) {
		const uint32_t d = r24 > s_bombpc_prev ? r24 - s_bombpc_prev : s_bombpc_prev - r24;
		if (d > 0x40u) {
			const uint32_t xs = s_bombpc_xf_idx % NS_BOMBPC_XFER;
			s_bombpc_xf_from[xs] = s_bombpc_prev;
			s_bombpc_xf_to[xs]   = r24;
			s_bombpc_xf_bpc[xs]  = bpc;
			s_bombpc_xf_idx++;
		}
	}
	const uint32_t slot = s_bombpc_idx % NS_BOMBPC_RING;
	s_bombpc_ring[slot] = r24;
	s_bombpc_cnt[slot]  = 1;
	s_bombpc_bpc[slot]  = bpc;
	s_bombpc_idx++;
	s_bombpc_prev = r24;
	s_bombpc_have_prev = true;
	s_bombpc_prev_inband = inband;
}


static uint16_t ns_boot_ladder_rd16(uint32_t ea)
{
	uint8_t bytes[2];
	ns_boot_ladder_read_bytes(ea, bytes, sizeof bytes);
	return ns_boot_ladder_be16(bytes);
}

static void ns_boot_ladder_summary(void)
{
	fprintf(stderr,
	        "[BOOT-LADDER] SUMMARY armed=1 elapsed=%.3f samples=%llu "
	        "changes=%llu emitted=%llu suppressed=%llu unreadable=%llu "
	        "readable=%s view=%s ticks=%08x "
	        "bootdrive=%04x defvcbptr=%08x vec64=%08x vbl6e4=%08x app=\"%s\"\n",
	        s_boot_ladder_last_elapsed,
	        (unsigned long long)s_boot_ladder.samples,
	        (unsigned long long)s_boot_ladder.changes,
	        (unsigned long long)s_boot_ladder.emitted,
	        (unsigned long long)s_boot_ladder.suppressed,
	        (unsigned long long)s_boot_ladder.unreadable,
	        s_boot_ladder.have_last ? "yes" : "no",
	        s_boot_ladder.have_last ? "MEASURED" : "INCONCLUSIVE",
	        s_boot_ladder.last.ticks, s_boot_ladder.last.boot_drive,
	        s_boot_ladder.last.def_vcb_ptr, s_boot_ladder.last.vector_64,
	        s_boot_ladder.last.vbl_6e4, s_boot_ladder.last.cur_ap_name);
}

bool ns_boot_ladder_enabled(void)
{
	if (s_boot_ladder_state < 0) {
		const char *env = getenv("NS_M18_BOOT_LADDER");
		const bool requested = env && *env && *env != '0';
		s_boot_ladder_state = requested && MachineProfileIsNewWorld() &&
		                      PagedMmuEnabled() ? 1 : 0;
		if (s_boot_ladder_state) {
			atexit(ns_boot_ladder_summary);
			fprintf(stderr,
			        "[BOOT-LADDER] ARMED view=68k-lowmem cadence=1s "
			        "fields=ticks,bootdrive,defvcbptr,vec64,vbl6e4,curapname\n");
		} else if (requested) {
			fprintf(stderr,
			        "[BOOT-LADDER] REFUSED requires=newworld+paged-mmu\n");
		}
	}
	return s_boot_ladder_state == 1;
}

void ns_boot_ladder_check_periodic(double elapsed_s)
{
	if (!ns_boot_ladder_enabled()) return;
	/* Both engines reach this function. One shared guard prevents a JIT/interp
	 * handoff from taking two samples in the same interval. */
	if (!s_boot_ladder.cadence_due(elapsed_s)) return;
	s_boot_ladder_last_elapsed = elapsed_s;
	/* Do not accept ns_m18_guest_host_addr()'s identity-NATMEM fallback here.
	 * Only a published private EMU base proves these are the 68k globals. */
	const bool readable = ns_m18_natmem_emu_base != 0;
	NsBootLadderSnapshot next = {};
	if (readable) {
		next.ticks = ns_boot_ladder_rd32(0x016au);
		next.boot_drive = ns_boot_ladder_rd16(0x0210u);
		next.def_vcb_ptr = ns_boot_ladder_rd32(0x0352u);
		next.vector_64 = ns_boot_ladder_rd32(0x0064u);
		next.vbl_6e4 = ns_boot_ladder_rd32(0x06e4u);
		uint8_t raw_name[32];
		ns_boot_ladder_read_bytes(0x0910u, raw_name, sizeof raw_name);
		ns_boot_ladder_sanitize_pascal(raw_name, next.cur_ap_name);
	}
	const bool baseline = readable && !s_boot_ladder.have_last;
	const uint32_t changed = s_boot_ladder.observe(next, readable);
	/* Like the QEMU ladder, Ticks is liveness carried on landmark rows, not a
	 * one-line-per-second landmark. This preserves the bounded budget for the
	 * semantic transitions a long boot is meant to compare. */
	/* NS_M18_BOOT_LADDER_TICKS=1 (default-off, #1151 68k-tail lane): keep the
	 * ticks-only rows too, i.e. one engine-blind Ticks sample per second. Needed
	 * to time-resolve a Ticks RATE change (the VM-on park runs ~110 Hz late vs
	 * 60 Hz early/healthy) which the landmark-only budget cannot show. */
	static int s_ladder_ticks_rows = -1;
	if (s_ladder_ticks_rows < 0) {
		const char *tk = getenv("NS_M18_BOOT_LADDER_TICKS");
		s_ladder_ticks_rows = (tk && *tk && *tk != '0') ? 1 : 0;
	}
	const uint32_t log_changed = (baseline || s_ladder_ticks_rows) ? changed :
	                             (changed & ~NS_BOOT_LADDER_TICKS);
	/* Ticks-only rows (opt-in above) bypass the landmark line cap: they are a
	 * clock, not a landmark, and must not starve the landmark budget. */
	const bool ticks_only_row = s_ladder_ticks_rows && log_changed == NS_BOOT_LADDER_TICKS;
	if (!ticks_only_row && !s_boot_ladder.admit_line(log_changed)) return;
	const bool tied = log_changed && (log_changed & (log_changed - 1u));
	fprintf(stderr,
	        "[BOOT-LADDER] t=%.3f sample=%llu changed=%02x order=%s ticks=%08x "
	        "bootdrive=%04x defvcbptr=%08x vec64=%08x vbl6e4=%08x app=\"%s\"",
	        elapsed_s, (unsigned long long)s_boot_ladder.samples, log_changed,
	        baseline ? "baseline" : (tied ? "tied" : "sampled"),
	        next.ticks, next.boot_drive, next.def_vcb_ptr, next.vector_64,
	        next.vbl_6e4, next.cur_ap_name);
	/* NS_M18_BOOT_LADDER_CELLS=0xADDR[,0xADDR...] (default-off, up to 8): append
	 * " cells=[ADDR]=VAL ..." to every emitted row - a per-second engine-blind read
	 * of arbitrary guest RAM words through the same private-EMU-page reader, so a
	 * wait predicate named from a disassembly can be watched over time without a
	 * probe boot per cell. Same readability guard as the fixed fields. */
	static int s_ladder_ncells = -1;
	static uint32_t s_ladder_cells[8];
	if (s_ladder_ncells < 0) {
		s_ladder_ncells = 0;
		const char *ce = getenv("NS_M18_BOOT_LADDER_CELLS");
		while (ce && *ce && s_ladder_ncells < 8) {
			char *end = NULL;
			unsigned long v = strtoul(ce, &end, 16);
			if (end == ce) break;
			s_ladder_cells[s_ladder_ncells++] = (uint32_t)v;
			ce = end;
			while (*ce == ',' || *ce == ' ') ce++;
		}
	}
	if (s_ladder_ncells > 0 && readable) {
		fputs(" cells=", stderr);
		for (int i = 0; i < s_ladder_ncells; i++)
			fprintf(stderr, "%s[%08x]=%08x", i ? " " : "", s_ladder_cells[i],
			        ns_boot_ladder_rd32(s_ladder_cells[i]));
	}
	fputc('\n', stderr);
}

// PC-triggered seeds: apply on the first block-entry visit of `pc`. Non-static:
// called from the JIT block-entry hooks here and the NS_TEST_JIT harness loop.
void ns_seed_mem_check_pc(uint32_t pc) {
	ns_seed_mem_ensure_parsed();
	if (__builtin_expect(s_seed_count <= 0, true)) return;
	for (int i = 0; i < s_seed_count; i++)
		if (s_seeds[i].has_pc && !s_seeds[i].fired && s_seeds[i].pc == pc)
			seed_apply(&s_seeds[i]);
}

// Instruction mix: aggregate execution counts by primary opcode

#endif /* __aarch64__ && USE_AARCH64_JIT */
