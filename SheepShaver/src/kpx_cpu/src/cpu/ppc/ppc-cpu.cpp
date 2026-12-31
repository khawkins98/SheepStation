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
CpuBootState g_cpu_boot_state;
#include "cpu/ppc/ppc-instructions.hpp"
#include "ns_wp3_bridge.h"
#include "ns_altivec_fallback_census.h"
#include "ns_jit_exit_census.h"
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" void ns_jit_exit_census_xlate_slow_dump(void);
#endif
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
extern int64 CPUClockSpeed; // Processor clock speed Hz (main_unix.cpp).
extern int64 TimebaseSpeed; // Timebase clock speed Hz (main_unix.cpp).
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
#include "cpu_pace.h"
#include "classic_watch.h"
#include "rpc_server.h"
extern volatile int host_shutdown_requested;

static std::atomic<powerpc_spcflags *> s_pace_spcflags(NULL);
static std::atomic<unsigned> s_pace_cpu_users(0);
static std::atomic<bool> s_cpu_pace_jit_flush_pending(false);

static pthread_mutex_t s_classic_watch_mtx = PTHREAD_MUTEX_INITIALIZER;
static ClassicWatchState s_classic_watch = {};

static uint64_t ns_classic_watch_monotonic_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void ns_classic_watch_mark_dec_delivered(void)
{
	pthread_mutex_lock(&s_classic_watch_mtx);
	classic_watch_note_dec_delivered(&s_classic_watch);
	pthread_mutex_unlock(&s_classic_watch_mtx);
}

extern "C" void ns_classic_watch_reset(const char *reason)
{
	pthread_mutex_lock(&s_classic_watch_mtx);
	const bool cleared = classic_watch_reset(&s_classic_watch);
	pthread_mutex_unlock(&s_classic_watch_mtx);
	if (cleared) {
		fprintf(stderr, "[CLASSIC-WATCH] hanging=0 cleared reason=%s\n",
		        reason ? reason : "reset");
		ns_rpc_emit_hang_state(false, reason ? reason : "reset");
	}
}

static void ns_classic_watch_poll_from_cpu(uint32_t msr, uint32_t cur_pc)
{
	static int s_dec_deliver_off = -1;
	if (__builtin_expect(s_dec_deliver_off < 0, 0))
		s_dec_deliver_off = MachineEnvFlag("NS_M18_DEC_DELIVER_OFF") ? 1 : 0;

	const bool suppressed = !MachineProfileIsNewWorld() ||
	                        !NkSupervisorEnabled() ||
	                        ns_vm_sleep_is_active() ||
	                        host_shutdown_requested != 0 ||
	                        s_dec_deliver_off != 0;
	if (suppressed) {
		pthread_mutex_lock(&s_classic_watch_mtx);
		const bool had_state = s_classic_watch.hanging ||
		                       s_classic_watch.stuck_start_ns != 0 ||
		                       s_classic_watch.last_sample_ns != 0 ||
		                       s_classic_watch.delivered_latch;
		const bool cleared = had_state ? classic_watch_reset(&s_classic_watch) : false;
		pthread_mutex_unlock(&s_classic_watch_mtx);
		if (cleared) {
			fprintf(stderr, "[CLASSIC-WATCH] hanging=0 suppressed pc=0x%08x\n",
			        (unsigned)cur_pc);
			ns_rpc_emit_hang_state(false, "suppressed");
		}
		return;
	}

	const bool masked_dec = VirtClockDECPending(&g_virt_clock) && ((msr & 0x8000u) == 0u);
	const uint64_t now_ns = ns_classic_watch_monotonic_ns();
	bool changed = false;
	pthread_mutex_lock(&s_classic_watch_mtx);
	const bool hanging = classic_watch_sample(&s_classic_watch, now_ns, masked_dec, &changed);
	pthread_mutex_unlock(&s_classic_watch_mtx);
	if (changed) {
		fprintf(stderr, "[CLASSIC-WATCH] hanging=%d reason=masked_dec_10s pc=0x%08x msr=0x%08x\n",
		        hanging ? 1 : 0, (unsigned)cur_pc, (unsigned)msr);
		ns_rpc_emit_hang_state(hanging, "masked_dec_10s");
	}
}

extern "C" void ns_cpu_pace_request_cpu_poll(void)
{
	s_pace_cpu_users.fetch_add(1, std::memory_order_seq_cst);
	powerpc_spcflags *flags = s_pace_spcflags.load(std::memory_order_seq_cst);
	if (flags)
		flags->set(SPCFLAG_CPU_PACE);
	s_pace_cpu_users.fetch_sub(1, std::memory_order_release);
}

extern "C" void ns_cpu_pace_arm_jit_flush_if_needed(void)
{
	s_cpu_pace_jit_flush_pending.store(true, std::memory_order_release);
}
#include "boot_ladder_state.h" /* read-only 68k low-memory sequence landmarks */
#include "ns_m18_bomb_frame.h" /* vector-4 frame, independent of SysError sampling */
struct M68kRegisters;
#include "emul_op.h" /* authenticated live ptch/420 range-adapter opcode */

bool PagedMmuEnabled(void);

#ifdef SHEEPSHAVER
/* #1516 keeps the receipt here because all engine lanes converge on these
 * interpreter-owned architectural handlers.  It deliberately has no memory
 * view: a row describes registers the CPU has actually committed, not a
 * reconstructed guest translation. */
static NsChrpTransitionReceipt g_ns_chrp_transition;
static bool g_ns_chrp_transition_resolved = false;
static bool g_ns_chrp_transition_requested = false;
static bool g_ns_chrp_transition_refused = false;
static bool g_ns_chrp_transition_off = false;

static void ns_chrp_transition_emit_final_packet()
{
	NsChrpTransitionWritePacket(g_ns_chrp_transition, stderr);
}

static void ns_chrp_transition_normal_exit()
{
	NsChrpTransitionFinalizeToStream(&g_ns_chrp_transition, stderr);
}

static NsChrpTransitionSnapshot ns_chrp_transition_snapshot(const powerpc_registers *r)
{
	NsChrpTransitionSnapshot s = {};
	if (!r)
		return s;
	s.pc = r->pc; s.msr = r->msr; s.srr0 = r->srr0; s.srr1 = r->srr1; s.sdr1 = r->sdr1;
	for (unsigned i = 0; i < 16; ++i)
		s.bat[i] = r->bat[i];
	return s;
}

static bool ns_chrp_transition_requested()
{
	const char *value = getenv("NS_CHRP_TRANSITION_RECEIPT");
	return value && strcmp(value, "1") == 0;
}

static void ns_chrp_transition_resolve(const powerpc_registers *r)
{
	if (!g_ns_chrp_transition_resolved) {
		g_ns_chrp_transition_resolved = true;
		const char *value = getenv("NS_CHRP_TRANSITION_RECEIPT");
		g_ns_chrp_transition_requested = ns_chrp_transition_requested();
		g_ns_chrp_transition_off = value && strcmp(value, "0") == 0;
		if (g_ns_chrp_transition_off) {
			fprintf(stderr, "[CHRP-TRANSITION] state=OFF direct-registers-only\n");
			fflush(stderr);
		}
	}
	if (!g_ns_chrp_transition_requested || g_ns_chrp_transition.armed ||
		g_ns_chrp_transition_refused || !r || r->pc != 0x0020f078u)
		return;
	const bool admitted = TrampolineLoaderRan() && TrampolineLoaderActiveRomIsExactV0227();
	g_ns_chrp_transition.reset(admitted);
	g_ns_chrp_transition_refused = !admitted;
	if (admitted)
		atexit(ns_chrp_transition_normal_exit);
	fprintf(stderr, "[CHRP-TRANSITION] state=%s entry=%08x direct-registers-only\n",
		admitted ? "ARMED" : "ARMED_OFF", r->pc);
	fflush(stderr);
}

extern "C" void ns_chrp_transition_entry_observe(const powerpc_registers *r)
{
	ns_chrp_transition_resolve(r);
	if (!g_ns_chrp_transition.armed)
		return;
	const NsChrpTransitionSnapshot s = ns_chrp_transition_snapshot(r);
	g_ns_chrp_transition.observe_entry(s);
}

extern "C" int ns_chrp_transition_is_armed_or_requested(void)
{
	return (g_ns_chrp_transition.armed || g_ns_chrp_transition_requested ||
	        ns_chrp_transition_requested()) ? 1 : 0;
}

extern "C" void ns_chrp_transition_rfi_pre_observe(const powerpc_registers *r)
{
	if (!g_ns_chrp_transition.armed)
		return;
	const NsChrpTransitionSnapshot s = ns_chrp_transition_snapshot(r);
	g_ns_chrp_transition.observe_rfi_pre(s);
}

extern "C" void ns_chrp_transition_rfi_post_observe(const powerpc_registers *r)
{
	if (!g_ns_chrp_transition.armed)
		return;
	const NsChrpTransitionSnapshot s = ns_chrp_transition_snapshot(r);
	g_ns_chrp_transition.observe_rfi_post(s);
}

extern "C" void ns_chrp_transition_bat_observe(const powerpc_registers *r,
	unsigned int spr, unsigned int value)
{
	if (!g_ns_chrp_transition.armed)
		return;
	const NsChrpTransitionSnapshot s = ns_chrp_transition_snapshot(r);
	g_ns_chrp_transition.observe_bat(s, spr, value);
}

extern "C" void ns_chrp_transition_later_observe(const powerpc_registers *r)
{
	if (g_ns_chrp_transition_off) {
		const NsChrpTransitionSnapshot s = ns_chrp_transition_snapshot(r);
		fprintf(stderr, "[CHRP-TRANSITION] state=OFF later={pc=%08x,msr=%08x,srr0=%08x,srr1=%08x,sdr1=%08x}\n",
			s.pc, s.msr, s.srr0, s.srr1, s.sdr1);
		fflush(stderr);
		g_ns_chrp_transition_off = false;
		return;
	}
	if (!g_ns_chrp_transition.armed || g_ns_chrp_transition.frozen)
		return;
	g_ns_chrp_transition.observe_later(ns_chrp_transition_snapshot(r));
	ns_chrp_transition_emit_final_packet();
}
#endif


/* Always-on trace record counter (investigation-tooling item 1). Advances at EXACTLY
 * the points jit_ring_idx does (jit_ring_record + ppc_jit_ring_record_emulop, BEFORE the
 * ring-allocation guard) so it equals the `rec#` the [WATCH]/[FREE-TRIG]/accl probes
 * print when NS_JIT_TRACE_RING=1, but keeps counting even with the ring off. Read by the
 * NS_M18_INTERP_WINDOW dispatch hook to trigger the fast-forward -> interpret switch. */
uint64_t g_ns_recno = 0;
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
#ifdef SHEEPSHAVER
#include "ns_2337_shutdown_history.h"
extern "C" volatile uint32 ns_dr_host_shutdown_phase;
extern "C" { uint8_t ns_m18_2337_history_on = 0; }
static ns2337::History s_ns2337_history;
static ns2337::Snapshot ns2337_snapshot(const powerpc_registers *r, int depth)
{
	ns2337::Snapshot s = {};
	s.cpu = reinterpret_cast<uintptr_t>(r);
	s.pc = r->pc; s.msr = r->msr; s.srr0 = r->srr0; s.srr1 = r->srr1;
	s.dar = r->dar; s.dsisr = r->dsisr; s.lr = r->lr; s.ctr = r->ctr;
	s.depth = depth;
	for (unsigned i = 0; i < 32; ++i) s.gpr[i] = r->gpr[i];
	return s;
}
static void ns2337_history_exit()
{
	s_ns2337_history.dump(stderr, "normal-exit");
}
extern "C" void ns_m18_2337_history_init(void)
{
	static bool resolved = false;
	if (resolved) return;
	resolved = true;
	const char *value = getenv("NS_M18_2337_SHUTDOWN_HISTORY");
	ns_m18_2337_history_on = ns2337::enabled(value);
	if (!ns_m18_2337_history_on) return;
	NSExitDumpRegisterNamed("ns2337_history_exit", ns2337_history_exit);
	fprintf(stderr, "[2337-HISTORY] ARMED cap=256 phase=host-shutdown "
	        "register-only; unhooked writers and overwritten rows UNMEASURED\n");
}
extern "C" void ns_m18_2337_history_note(unsigned event, const void *state,
	int depth, uint32_t source_pc, uint32_t opcode,
	uint32_t aux0, uint32_t aux1, uint32_t aux2)
{
	if (!ns_m18_2337_history_on || !state || event >= ns2337::Events) return;
	/* The phase is published before authentic ADB Power-down input. No guest
	 * values or clocks are polled to start this observer, and pre-shutdown work
	 * cannot fill its retained ring or pay for full register snapshots. */
	if (ns_dr_host_shutdown_phase < 2) {
		s_ns2337_history.note_before_shutdown();
		return;
	}
	const ns2337::Snapshot s = ns2337_snapshot(
		static_cast<const powerpc_registers *>(state), depth);
	s_ns2337_history.note(ns_dr_host_shutdown_phase, ns2337::Event(event), s,
	                     source_pc, opcode, aux0, aux1, aux2);
}
extern "C" void ns_m18_2337_history_fatal(const void *state, uint32_t pc,
	uint32_t opcode, uint32_t ea)
{
	if (!ns_m18_2337_history_on || !state) return;
	/* RSTATE is the actual faulting CPU's flushed register image, passed by
	 * the emitted fatal arm. Never substitute the last recorder's CPU owner. */
	const ns2337::Snapshot s = ns2337_snapshot(
		static_cast<const powerpc_registers *>(state), -1);
	s_ns2337_history.dump(stderr, "scalar-fatal", &s, pc, opcode, ea);
}
#endif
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

/*
 * #1166 call-site wrapper for the arena-lane work counter.
 *
 * WHY A WRAPPER FOR A ONE-LINE INLINE.  lane-visibility-audit.py derives an
 * instrument's lanes, hosts and gating from the functions DEFINED IN THIS FILE.
 * ns_arena_work::tick() is defined in a header, so the audit can neither
 * discover it nor derive its call sites -- a hand-written manifest row for it is
 * rejected as DECLARATION DRIFT ("derived sites are <none>"), which is the tool
 * behaving correctly.  Routing every site through a file-local symbol makes the
 * counter auditable by the one tool whose entire value is catching an instrument
 * that is not in the lane its consumers believe.  It inlines to nothing.
 */
static inline void ns_arena_work_site(ns_arena_work::Lane lane)
{
	ns_arena_work::tick(lane);
}
#include "../../../guest_data_mmu_live_platform.h" /* private live data-MMU CPU authority */
extern "C" void ns_nk_copy_entry_audit_init();
extern "C" void ns_nk_copy_entry_audit(powerpc_registers *, uint32);
#include "../../../guest_dsi_live.h" /* #1061: default-off precise scalar DSI dispatch */
#include "../../../guest_isi_live.h" /* #1070: default-off canonical one-step fetch */
#include "../../../guest_instruction_jit_live.h" /* #1071: sealed uncached A64 fetch */
#include "thunks.h"            /* NS_M18 #101 NR-PREPARE: SheepVar32 sentinel for nested PPC execute */
#include "cpu/ppc/store_tracedb.h" /* L3 HEAVY guest-store trace DB capture (NS_M18_TRACEDB, default-OFF) */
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

#ifdef SHEEPSHAVER
namespace {

/* Named-register source guards only: the authority snapshot must never depend
 * on, export, or append CPU-layout offsets. */
static_assert(sizeof(((powerpc_registers *)0)->sprg) / sizeof(uint32) == 4,
              "DSI authority requires the four architectural SPRGs");
static_assert(sizeof(((powerpc_registers *)0)->gpr) / sizeof(uint32) >= 2,
              "DSI authority requires architectural r1");

struct GuestDataMmuCpuExecutionTls {
	GuestDataMmuCpuExecutionTls()
		: registers(0), owner_cookie(0), scope_serial(1) {}
	powerpc_registers *registers;
	uintptr_t owner_cookie;
	uint64_t scope_serial;
};

static thread_local GuestDataMmuCpuExecutionTls s_guest_data_mmu_cpu_tls;

static void guest_data_mmu_advance_scope_serial()
{
    if(wp4_program_witness::active.load())wp4_program_witness::core().stop("execution-scope-change");
	++s_guest_data_mmu_cpu_tls.scope_serial;
	if (s_guest_data_mmu_cpu_tls.scope_serial == 0)
		++s_guest_data_mmu_cpu_tls.scope_serial;
}

class GuestDataMmuCpuExecutionScope {
public:
	GuestDataMmuCpuExecutionScope(const void *owner,
	                              powerpc_registers *registers)
		: prior_registers_(s_guest_data_mmu_cpu_tls.registers),
		  prior_owner_cookie_(s_guest_data_mmu_cpu_tls.owner_cookie)
	{
		guest_data_mmu_advance_scope_serial();
		s_guest_data_mmu_cpu_tls.registers = registers;
		s_guest_data_mmu_cpu_tls.owner_cookie =
			reinterpret_cast<uintptr_t>(owner);
	}

	~GuestDataMmuCpuExecutionScope()
	{
		/* Do not restore the serial. Entry and exit are both authority changes;
		 * in particular, a nested execute must invalidate an outer capture even
		 * when it restores the same owner and register pointer. */
		guest_data_mmu_advance_scope_serial();
		s_guest_data_mmu_cpu_tls.registers = prior_registers_;
		s_guest_data_mmu_cpu_tls.owner_cookie = prior_owner_cookie_;
	}

private:
	powerpc_registers *prior_registers_;
	uintptr_t prior_owner_cookie_;
};

} // anonymous namespace
namespace wp4_program_witness {
Identity identity(const powerpc_registers *r) {
    const auto &t=s_guest_data_mmu_cpu_tls;
    if(!t.owner_cookie || t.registers!=r || !t.scope_serial)return {};
    return {t.owner_cookie,uintptr_t(r),t.scope_serial,
        unsigned(reinterpret_cast<powerpc_cpu *>(t.owner_cookie)->current_execute_depth())};
}
}


// Native observers use live execution ownership, not a process-global CPU
// pointer whose lifetime could belong to another execute scope.
extern "C" unsigned ns_wp4_native_cpu_depth(const powerpc_registers *regs)
{
    const auto &tls=s_guest_data_mmu_cpu_tls;
    if (!tls.owner_cookie || tls.registers!=regs || !tls.scope_serial) return 0;
    return reinterpret_cast<powerpc_cpu *>(tls.owner_cookie)->current_execute_depth();
}

namespace wp4_dec_frame {
Identity identity(const powerpc_registers *r) {
    const auto &tls=s_guest_data_mmu_cpu_tls;
    if(!tls.owner_cookie || tls.registers!=r || !tls.scope_serial)return {};
    // Serial advances on BOTH scope entry and exit and is never restored;
    // nested execution cannot regain custody by restoring equal pointers.
    return {tls.owner_cookie,uintptr_t(r),tls.scope_serial,
        unsigned(reinterpret_cast<powerpc_cpu *>(tls.owner_cookie)->current_execute_depth())};
}
}

namespace newsheep {
namespace nkdr {
namespace internal {

bool guest_data_mmu_live_matches_registers(const void *registers,
	uintptr_t expected_owner, uint64_t expected_scope)
{
	return registers && expected_owner && expected_scope &&
		registers == s_guest_data_mmu_cpu_tls.registers &&
		expected_owner == s_guest_data_mmu_cpu_tls.owner_cookie &&
		expected_scope == s_guest_data_mmu_cpu_tls.scope_serial;
}

/* True only on a thread currently inside powerpc_cpu::execute (the execution
 * TLS scope is live).  Used to tell CPU-thread accesses from host-thread ones
 * (ppc-execute.cpp ns_xlate_resolve_mac_logical). */
extern "C" bool ns_cpu_execution_tls_active(void)
{
	return s_guest_data_mmu_cpu_tls.registers != 0;
}

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out_snapshot)
{
	if (!out_snapshot || !s_guest_data_mmu_cpu_tls.registers)
		return false;
	const powerpc_registers &registers =
		*s_guest_data_mmu_cpu_tls.registers;
	GuestDataMmuCpuSnapshot snapshot;
	for (unsigned i = 0; i < 16; ++i) {
		snapshot.state.sr[i] = registers.sr[i];
		snapshot.state.bat[i] = registers.bat[i];
	}
	snapshot.state.sdr1 = registers.sdr1;
	snapshot.state.msr = registers.msr;
	snapshot.sprg0 = registers.sprg[0];
	snapshot.sprg3 = registers.sprg[3];
	snapshot.gpr1 = registers.gpr[1];
	snapshot.link_register = registers.lr;
	snapshot.pc = registers.pc;
	/* PML owns the diagnostic generation. It is added only after the live
	 * facade proves exact register parity; it is never CPU-state authority. */
	snapshot.state.mapping_generation = 0;
	snapshot.owner_cookie = s_guest_data_mmu_cpu_tls.owner_cookie;
	snapshot.scope_serial = s_guest_data_mmu_cpu_tls.scope_serial;
	*out_snapshot = snapshot;
	return true;
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep

#ifdef SHEEPSHAVER
namespace {
static newsheep::copywindow::Model copy_call_model;
static newsheep::copywindow::Counters copy_call_counters[2][3];
static uint8_t copy_call_canonical[6038];
static unsigned copy_call_canonical_size=6022,copy_call_canonical_origin=0;
static uint64_t copy_call_nonce;
static unsigned copy_call_candidates, copy_call_matches, copy_call_refusals;
static uint64_t copy_call_visits;
static bool copy_call_capped;
static const char *copy_call_first_invalidation="none";
static newsheep::nkdr::CopyCallSnapshot copy_call_entry;
static void copy_call_summary() {
    fprintf(stderr,"[COPY-CALL] SUMMARY nonce=%016llx candidates=%u matched=%u refusals=%u phase=%u visits=%llu capped=%u first_invalidation=%s endpoint_only=1 mapping_ABA=UNMEASURED exclusivity=UNMEASURED writer=UNMEASURED backend_PA=UNMEASURED\n",
        (unsigned long long)copy_call_nonce,copy_call_candidates,copy_call_matches,copy_call_refusals,(unsigned)copy_call_model.phase,(unsigned long long)copy_call_visits,copy_call_capped?1u:0u,copy_call_first_invalidation);
    // Fixed six-cell summary only: phase is the actual publication flag at
    // callback entry, not inferred later from timestamps or aggregate totals.
    for(unsigned shadow=0;shadow<2;++shadow)for(unsigned lane=0;lane<3;++lane) {
        const auto &c=copy_call_counters[shadow][lane];
        fprintf(stderr,"[COPY-CALL] COUNTERS nonce=%016llx shadow=%u lane=%u visits=%llu cheap_small=%llu cheap_large=%llu cheap_overflow=%llu cheap_overlap=%llu eligible=%llu after_cap=%llu prefilter_attempts=%llu prefix_zero=%llu prefix_duplicate=%llu prefix_unique=%llu full_attempts=%llu custody=%llu model_refused=%llu matched=%llu site_auth_entry=%llu site_auth_endpoint=%llu endpoint_attempts=%llu endpoint_custody=%llu conserved=%u prefilter_status=",
            (unsigned long long)copy_call_nonce,shadow,lane,(unsigned long long)c.visits,(unsigned long long)c.cheap[0],
            (unsigned long long)c.cheap[1],(unsigned long long)c.cheap[2],(unsigned long long)c.cheap[3],
            (unsigned long long)c.eligible,(unsigned long long)c.after_cap,(unsigned long long)c.prefilter_attempts,
            (unsigned long long)c.prefix[0],(unsigned long long)c.prefix[1],(unsigned long long)c.prefix[2],
            (unsigned long long)c.full_attempts,(unsigned long long)c.custody,(unsigned long long)c.model_refused,
            (unsigned long long)c.matched,(unsigned long long)c.site_auth[0],(unsigned long long)c.site_auth[1],
            (unsigned long long)c.endpoint_attempts,(unsigned long long)c.endpoint_custody,c.conserved()?1u:0u);
        for(unsigned i=0;i<c.status_bins;++i)fprintf(stderr,"%llu,",(unsigned long long)c.prefilter_status[i]);
        fprintf(stderr," full_status=");
        for(unsigned i=0;i<c.status_bins;++i)fprintf(stderr,"%llu,",(unsigned long long)c.full_status[i]);
        fprintf(stderr," endpoint_status=");
        for(unsigned i=0;i<c.status_bins;++i)fprintf(stderr,"%llu,",(unsigned long long)c.endpoint_status[i]);
        fprintf(stderr,"\n");
    }

}
static void copy_call_print(const char *phase,uint32_t pc,uint32_t op,uint32_t lane,uint32_t cr,
    const newsheep::nkdr::CopyCallSnapshot &a) {
    fprintf(stderr,"[COPY-CALL] %s nonce=%016llx site=%08x op=%08x lane=%u cr=%08x register_pc=%08x owner=%016llx scope=%016llx depth=%u lr=%08x r1=%08x sprg0=%08x sprg3=%08x source=%08x destination=%08x count=%u sampled=%u offset=%d msr=%08x sdr1=%08x geometry=%016llx sr=",
        phase,(unsigned long long)copy_call_nonce,pc,op,lane,cr,a.register_pc,(unsigned long long)a.owner,
        (unsigned long long)a.scope,copy_call_model.owner.depth,a.lr,a.r1,a.sprg0,a.sprg3,
        copy_call_model.source,copy_call_model.destination,copy_call_model.count,a.size,
        copy_call_model.resource_offset,a.cpu.msr,a.cpu.sdr1,(unsigned long long)a.geometry);
    for(unsigned i=0;i<16;++i) fprintf(stderr,"%08x,",a.cpu.sr[i]);
    fprintf(stderr," bat=");for(unsigned i=0;i<16;++i) fprintf(stderr,"%08x,",a.cpu.bat[i]);
    fprintf(stderr," pml_generation=%016llx\n",(unsigned long long)a.pml.mapping_generation);
    for(unsigned i=0;i<a.walk_count;++i) {
        const auto &w=a.walks[i];
        fprintf(stderr,"[COPY-CALL] WALK phase=%s index=%u ea=%08x architectural_pa=%08x status=%u pte0a=%08x pte0=%08x pte1a=%08x pte1=%08x\n",phase,i,w.ea,w.pa,(unsigned)w.status,w.pte0_address,w.pte0,w.pte1_address,w.pte1);
    }
    const uint8_t *b[2]={a.source,a.destination};
    for(unsigned operand=0;operand<2;++operand) {
        fprintf(stderr,"[COPY-CALL] BYTES phase=%s operand=%s nonce=%016llx data=",phase,operand?"destination":"source",(unsigned long long)copy_call_nonce);
        for(unsigned i=0;i<a.size;++i) fprintf(stderr,"%02x",b[operand][i]);
        fprintf(stderr,"\n");
    }
    fflush(stderr);
}
}
extern "C" { int ns_copy_call_observer_on=0; }
extern "C" void ns_copy_call_observer_init() {
    static bool initialized=false;if(initialized)return;initialized=true;
    const char *gate=getenv("NS_COPY_CALL_OBSERVE");
    if(!gate || strcmp(gate,"1"))return;
    const char *path=getenv("NS_COPY_CALL_CANONICAL");
    const char *header=getenv("NS_COPY_CALL_HEADER16");
    if(header && !strcmp(header,"1")) { copy_call_canonical_size=6038;copy_call_canonical_origin=16; }
    FILE *f=path?fopen(path,"rb"):0;
    const bool valid=f && fread(copy_call_canonical,1,copy_call_canonical_size,f)==copy_call_canonical_size && fgetc(f)==EOF && !ferror(f);
    if(f)fclose(f);
    char hash[65]={};if(valid)rom_identity_sha256_hex(copy_call_canonical,copy_call_canonical_size,hash);
    if(!valid || strcmp(hash,copy_call_canonical_origin?"98c0b1a96f3b12f9165e5844b6c8ccd16474bf1ee96c0ed58274f0c79bf27a92":"d3b345499f0b370d4cf3f4b4edb6bc792396e76c5f1ced2898643a60ee14cdb0")) {
        fprintf(stderr,"[COPY-CALL] REFUSED canonical-hash-or-size\n");return;
    }
    struct timespec stamp={};clock_gettime(CLOCK_MONOTONIC,&stamp);
    copy_call_nonce=uint64_t(stamp.tv_sec)*1000000000u+stamp.tv_nsec;
    ns_copy_call_observer_on=1;atexit(copy_call_summary);
    fprintf(stderr,"[COPY-CALL] ARMED nonce=%016llx hash=%s candidates_cap=16384 size_cap=848 count=129..65536 selection=pinned-prefix64 header16-mode=%u arbitrary-page-prefix=UNMEASURED first-match-may-be-benign=1 endpoint-only=1\n",(unsigned long long)copy_call_nonce,hash,copy_call_canonical_origin?1u:0u);
}
extern "C" void ns_copy_call_observer_invalidate(const char *reason) {
    if(ns_copy_call_observer_on && copy_call_model.phase==newsheep::copywindow::pending) {
        copy_call_first_invalidation=reason;copy_call_model.invalidate();
        fprintf(stderr,"[COPY-CALL] INCOMPLETE reason=%s nonce=%016llx\n",reason,(unsigned long long)copy_call_nonce);
    }
}
// NS_COPY_CALL_COUNTER_TEST_BEGIN
extern "C" void ns_copy_call_observe(powerpc_registers *r,uint32_t pc,uint32_t op,uint32_t lane) {
    using namespace newsheep::nkdr;
    using namespace newsheep::copywindow;
    ns_copy_call_observer_init(); // Native-only entry can precede interpreter dispatch arming.
    const char *test=getenv("NS_TEST_COPY_CALL_HOOK"),*harness=getenv("NS_TEST_JIT");
    if(test && !strcmp(test,"1") && harness && (!strcmp(harness,"1") || !strcmp(harness,"0")) && (((pc==0x10004000u || pc==0x10012120u) && op==0x2c850080u) || ((pc==0x10004004u || pc==0x10012124u) && op==0x4d820020u) || ((pc==0x10004008u || pc==0x10012128u) && op==0x4e800020u))) {
        fprintf(stderr,"[COPY-CALL-HOOK-TEST] private=1 pc=%08x op=%08x lane=%u gpr3=%08x cr=%08x\n",pc,op,lane,r->gpr[3],r->cr.get());return;
    }
    if(!ns_copy_call_observer_on || !r)return;
    const bool entry=pc==0x500f4e20u && op==0x2c850080u;
    const bool endpoint=(pc==0x500f5080u && op==0x4d820020u) || (pc==0x500f5098u && op==0x4e800020u);
    if(!entry && !endpoint)return;
    if(copy_call_model.phase==pre_return || copy_call_model.phase==incomplete)return;
    auto &counts=copy_call_counters[ns_m18_vm_shadow_active_flag!=0][lane<2?lane:2];
    // Compiled site is explicit; register_pc may legitimately name block start.
    // ROM identity/word check authenticates stock code, not any guessed heap EA.
    if(!RomCompatIsV0227() || ROMBase!=0x50000000u || uint64_t(pc)+4>uint64_t(ROMBase)+ROM_SIZE || vm_phys_read_memory_4(pc)!=op) {
        ++counts.site_auth[entry?0:1];
        ++copy_call_refusals;ns_copy_call_observer_invalidate("site-or-endpoint-refused");return;
    }
    if(entry && copy_call_model.phase==pending) { ns_copy_call_observer_invalidate("nested-entry");return; }
    if(endpoint && copy_call_model.phase!=pending)return;
    if(endpoint && pc==0x500f5080u && !(r->cr.get()&0x20000000u))return;
    if(entry) {
        ++copy_call_visits; ++counts.visits;
        const uint64_t source_end=uint64_t(r->gpr[3])+r->gpr[5],destination_end=uint64_t(r->gpr[4])+r->gpr[5];
        if(r->gpr[5]<=128) { ++counts.cheap[0];return; }
        if(r->gpr[5]>65536) { ++counts.cheap[1];return; }
        if(source_end>UINT64_C(0x100000000) || destination_end>UINT64_C(0x100000000)) { ++counts.cheap[2];return; }
        if(!(source_end<=r->gpr[4] || destination_end<=r->gpr[3])) { ++counts.cheap[3];return; }
        ++counts.eligible;
        if(copy_call_candidates>=16384) {
            ++counts.after_cap;
            if(!copy_call_capped)fprintf(stderr,"[COPY-CALL] CAP eligible-probes=16384 visits=%llu selection=UNMEASURED\n",(unsigned long long)copy_call_visits);
            copy_call_capped=true;return;
        }
        ++copy_call_candidates; ++counts.prefilter_attempts;
    }
    const uint32_t source=entry?r->gpr[3]:copy_call_model.source;
    const uint32_t destination=entry?r->gpr[4]:copy_call_model.destination;
    const unsigned count=entry?r->gpr[5]:copy_call_model.count;
    CopyCallSnapshot a;
    if(entry) {
        const auto status=guest_data_mmu_live_copy_call_snapshot(source,destination,64,&a);
        ++counts.prefilter_status[Counters::status_index(unsigned(status))];
        if(status!=NativeCopyEntryDispositionStatus::ObservedConsistent) { ++copy_call_refusals;return; }
        const size_t hits=prefix_matches(a.source,copy_call_canonical,copy_call_canonical_size,0);
        ++counts.prefix[hits==0?0:hits==1?2:1];
        if(hits!=1)return;
        ++counts.full_attempts;
    }
    if(!entry)++counts.endpoint_attempts;
    const auto status=guest_data_mmu_live_copy_call_snapshot(source,destination,count<848?count:848,&a);
    ++(entry?counts.full_status:counts.endpoint_status)[Counters::status_index(unsigned(status))];
    if(status!=NativeCopyEntryDispositionStatus::ObservedConsistent) { ++copy_call_refusals;ns_copy_call_observer_invalidate("site-or-endpoint-refused");return; }
    if(!internal::guest_data_mmu_live_matches_registers(r,a.owner,a.scope)) {
        ++(entry?counts.custody:counts.endpoint_custody);
        ++copy_call_refusals;ns_copy_call_observer_invalidate("site-or-endpoint-refused");return;
    }
    const powerpc_cpu *cpu=reinterpret_cast<const powerpc_cpu *>(a.owner);
    Identity identity={copy_call_nonce,a.owner,a.scope,0,uint32_t(cpu->current_execute_depth()),a.lr,0,0};
    Capture c={identity,source,destination,count,a.source,a.destination,a.size,true};
    if(entry) {
        if(copy_call_model.enter(pc,op,c,copy_call_canonical,copy_call_canonical_size,true,copy_call_canonical_origin)) {
            ++counts.matched; ++copy_call_matches;copy_call_entry=a;copy_call_print("ENTRY",pc,op,lane,r->cr.get(),a);
        } else { ++counts.model_refused; ++copy_call_refusals; }
    } else {
        if(!newsheep::copywindow::same(copy_call_model.owner,identity)) {
            ns_copy_call_observer_invalidate("scope-owner-depth-or-lr-changed");return;
        }
        // Exact full endpoint-state comparison, no hash-as-authority. This does
        // not detect intervening mapping ABA or pure guest nonlocal branches.
        bool same=a.cpu.msr==copy_call_entry.cpu.msr && a.cpu.sdr1==copy_call_entry.cpu.sdr1 &&
            a.cpu.mapping_generation==copy_call_entry.cpu.mapping_generation &&
            a.pml.mapping_generation==copy_call_entry.pml.mapping_generation &&
            a.sprg0==copy_call_entry.sprg0 && a.sprg3==copy_call_entry.sprg3 && a.r1==copy_call_entry.r1 &&
            a.geometry==copy_call_entry.geometry;
        for(unsigned i=0;i<16;++i)same=same && a.cpu.sr[i]==copy_call_entry.cpu.sr[i] && a.cpu.bat[i]==copy_call_entry.cpu.bat[i];
        if(!same) { ns_copy_call_observer_invalidate("architectural-state-or-generation-changed");return; }
        if(copy_call_model.before_return(pc,op,r->cr.get(),c))copy_call_print("PRE_RETURN",pc,op,lane,r->cr.get(),a);
    }
}
// NS_COPY_CALL_COUNTER_TEST_END
#endif

namespace {

static bool guest_isi_completed_opcode(
	const newsheep::nkdr::internal::GuestIsiLiveOutcome &outcome,
	uint32_t fetch_ea,
	uint32_t *out_opcode)
{
	using namespace newsheep::nkdr;
	using namespace newsheep::nkdr::internal;
	if (!out_opcode ||
	    outcome.status() != GuestIsiLiveOutcomeStatus::Completed ||
	    outcome.reject_cause() != GuestIsiLiveRejectCause::None ||
	    !outcome.has_transaction_result() || outcome.has_delivery_plan())
		return false;
	const InstructionTransactionResult &result =
		outcome.transaction_result();
	const GuestAddress expected = GuestAddress::claim_effective(
		fetch_ea, AccessIntent::PpcFetch);
	if (result.status != InstructionTransactionStatus::Completed ||
	    result.fault != InstructionFaultCause::None ||
	    result.reject != InstructionRejectCause::None ||
	    result.fault_ea != fetch_ea || !result.candidate_present ||
	    result.candidate.common.source != expected ||
	    validate_translation_evidence_candidate(result.candidate) !=
	        WitnessValidation::StructurallyComplete ||
	    !result.witness.authenticated() ||
	    result.witness.source() != expected ||
	    !result.witness.untrusted_candidate_present() ||
	    result.witness.structural_validation() !=
	        WitnessValidation::StructurallyComplete)
		return false;
	*out_opcode = result.opcode;
	return true;
}

static bool guest_isi_fault_plan_valid(
	const newsheep::nkdr::internal::GuestIsiLiveOutcome &outcome,
	uint32_t fetch_pc, uint32_t fetch_ea)
{
	using namespace newsheep::nkdr;
	using namespace newsheep::nkdr::internal;
	if (outcome.status() != GuestIsiLiveOutcomeStatus::FaultPrepared ||
	    outcome.reject_cause() != GuestIsiLiveRejectCause::None ||
	    !outcome.has_transaction_result() || !outcome.has_delivery_plan())
		return false;
	const InstructionTransactionResult &result =
		outcome.transaction_result();
	const GuestIsiLiveDeliveryPlan &plan = outcome.delivery_plan();
	const GuestAddress expected = GuestAddress::claim_effective(
		fetch_ea, AccessIntent::PpcFetch);
	return plan.staged() &&
	       result.status == InstructionTransactionStatus::ArchitecturalFault &&
	       result.fault != InstructionFaultCause::None &&
	       result.reject == InstructionRejectCause::None &&
	       result.fault_ea == fetch_ea && result.opcode == 0 &&
	       !result.candidate_present &&
	       result.witness.state() == WitnessState::Unresolved &&
	       result.witness.source() == expected &&
	       !result.witness.untrusted_candidate_present() &&
	       result.witness.structural_validation() == WitnessValidation::NoEvidence &&
	       plan.srr0() == fetch_pc && plan.handler_pc() != EXC_PC_UNRESOLVED;
}

static void guest_isi_apply_plan(
	powerpc_cpu *cpu,
	const newsheep::nkdr::internal::GuestIsiLiveDeliveryPlan &plan)
{
	/* Synchronous exception publication is one same-thread transition. PC is
	 * deliberately last so no later fetch can observe a half-published ISI. */
	/* Foreign realm (guest_vec_route.h): the physical 0x400 stub saves r1/LR itself,
	 * so only the architectural SRR0/SRR1/MSR/PC are published. */
	if (plan.guest_vector()) {
		cpu->apply_exception_entry(ExcEntryPlan(
			{plan.srr0(), plan.srr1(), plan.msr(), plan.handler_pc()}),
			"HOST_ISI", "guest_isi_apply_plan");
		return;
	}
	cpu->apply_exception_entry(ExcEntryPlan::with_sprg_save(
		{plan.srr0(), plan.srr1(), plan.msr(), plan.handler_pc()}, plan.sprg1(), plan.sprg2()),
		"HOST_ISI", "guest_isi_apply_plan");
}

} // anonymous namespace
#include "fmc_lanes_hooks.h"   /* #1621 S0 (NS_M18_FLATMAP_CENSUS_LANES, default off) */
#include "ns_nk_memretry_q7_hooks.h"   /* #1621 Q7 (NS_NK_MEMRETRY_CENSUS, default off) */
#endif /* SHEEPSHAVER */

/* #2967: deferred JIT flush requests (contract in ns_jit_flush_latch.h).  The registry
 * holds each latch's address from its first request on; the pending test reads them all
 * (at most NS_JIT_LATCH_COUNT loads, and only while SPCFLAG_JIT_FLUSH_REQUEST is set). */
extern "C" void SheepJitFlushRequest(void);   /* sheepshaver_glue.cpp: raises the wake bit */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" int ppc_jit_aarch64_code_contains(const void *p);   /* ppc-jit.cpp */
#endif
static volatile uint32_t *volatile s_jit_flush_latch[NS_JIT_LATCH_COUNT];
static uint64_t s_jit_flush_latch_requests[NS_JIT_LATCH_COUNT];
static uint64_t s_jit_flush_latch_under_jit;     /* requests with generated code on the stack */
static uint64_t s_jit_flush_wake_seen;           /* check_spcflags calls that saw the wake bit */
static uint64_t s_jit_flush_wake_kept;           /* ... and kept it (a latch still pending) */
/* Was generated code on this thread's stack when the request was made?  The JIT prologue
 * saves x29/x30 but does not set up a frame record, so a C function called from generated
 * code (an EMUL_OP, the inline bridge, the DEC seam) has a frame whose saved return address
 * lies in the JIT code cache.  Walk at most 64 frame records along x29.  Called only on a
 * request (rare), never on a hot path.  What it does not establish: a request from another
 * thread (the MMIO hook) is never "under JIT", even if the CPU thread is running a block. */
static bool ns_jit_flush_request_under_jit(void)
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	const uintptr_t *fp = (const uintptr_t *)__builtin_frame_address(0);
	for (int i = 0; i < 64 && fp && ((uintptr_t)fp & 7u) == 0; ++i) {
		const uintptr_t ret = fp[1];
		if (ret && ppc_jit_aarch64_code_contains((const void *)ret))
			return true;
		const uintptr_t *next = (const uintptr_t *)fp[0];
		if (next <= fp)   /* frames grow toward higher addresses; stop on anything else */
			break;
		fp = next;
	}
#endif
	return false;
}
/* Summary bitmask of dispatcher-consumed flush latches (VM_SHADOW, VEC_GATE, NKS)
 * so the C dispatch hot path checks one word alongside ns_fl_tick_on instead of
 * four separate volatile globals across cache lines.  Bit id is set with release
 * AFTER *latch is stored in ns_jit_flush_latch_request(), and cleared with acq_rel
 * BEFORE reading *latch in the slow consumer so no concurrent request can be lost. */
static volatile uint32_t s_disp_flush_mask = 0;

extern "C" void ns_jit_flush_latch_request(volatile uint32_t *latch, uint32_t value, unsigned id)
{
	if (id >= NS_JIT_LATCH_COUNT)
		id = NS_JIT_LATCH_COUNT - 1;
	s_jit_flush_latch[id] = latch;
	__atomic_store_n(latch, value, __ATOMIC_RELEASE);
	if (value != 0 &&
	    (id == NS_JIT_LATCH_VM_SHADOW || id == NS_JIT_LATCH_VEC_GATE || id == NS_JIT_LATCH_NKS))
		__atomic_or_fetch(&s_disp_flush_mask, 1u << id, __ATOMIC_RELEASE);
	__atomic_add_fetch(&s_jit_flush_latch_requests[id], 1, __ATOMIC_RELAXED);
	if (ns_jit_flush_request_under_jit())
		__atomic_add_fetch(&s_jit_flush_latch_under_jit, 1, __ATOMIC_RELAXED);
	/* #2967 NS_JIT_FLUSH_GAP_CENSUS (default off: one byte test, never taken). */
	if (__builtin_expect(ns_jit_flush_gap_on, false))
		ns_jit_flush_gap_on_request(id);
	/* REQUIRED ORDER: latch store (release) BEFORE the raise.  check_spcflags clears the bit
	 * and then re-reads the latches; if the raise could become visible first, a clear in
	 * between would see no pending latch and drop the wake while the latch then lands with
	 * no bit to announce it.  Single-threaded fixtures cannot see this order; the fixture's
	 * two-thread stress case is a best-effort check. */
	SheepJitFlushRequest();
}
extern "C" uint32_t ns_jit_flush_latch_pending(void)
{
	uint32_t any = 0;
	for (unsigned i = 0; i < NS_JIT_LATCH_COUNT; ++i) {
		volatile uint32_t *l = s_jit_flush_latch[i];
		if (l)
			any |= __atomic_load_n(l, __ATOMIC_ACQUIRE);
	}
	return any;
}
/* Which latch ids are pending (bit i = id i): the receipt's pending_mask. */
static uint32_t ns_jit_flush_latch_pending_mask(void)
{
	uint32_t m = 0;
	for (unsigned i = 0; i < NS_JIT_LATCH_COUNT; ++i) {
		volatile uint32_t *l = s_jit_flush_latch[i];
		const uint32_t v = l ? __atomic_load_n(l, __ATOMIC_ACQUIRE) : 0;
		/* XL_ARM and XL_ALIAS share one latch; its value says which (1 = arm, 2 = alias). */
		if (v && !(i == NS_JIT_LATCH_XL_ARM && v != 1u) && !(i == NS_JIT_LATCH_XL_ALIAS && v != 2u))
			m |= 1u << i;
	}
	return m;
}
/* The physical-vector rejoin (execute(), after a closed RFI) may resume legacy JIT execution
 * only with no flag pending, but the #2967 wake bit is not a reason to stay in per-instruction
 * do_interpret: it is serviced by every JIT dispatch the rejoin returns to (check_spcflags
 * keeps or clears it there), and do_interpret never consumes the alias latch that can hold
 * it.  So bit 11 is masked out of that test.  Exported for the fixture. */
static inline bool ns_spcflags_quiet_for_rejoin(uint32 word)
{
	return (word & ~(uint32)SPCFLAG_JIT_FLUSH_REQUEST) == 0;
}
extern "C" int ns_spcflags_quiet_for_rejoin_test(uint32_t word)
{
	return ns_spcflags_quiet_for_rejoin(word) ? 1 : 0;
}
/* NS_TEST_JIT_FLUSH_WAKE only: the harness drives generated code with NS_USE_JIT=0, so it
 * forces the keep rule's "a JIT consumer lane exists" answer (1), or tests the JIT-off rule
 * with 0.  -1 (production): use jit_runtime_enabled(). */
static int s_jit_flush_test_jit_lane = -1;
extern "C" void ns_jit_flush_test_force_jit_lane(int on) { s_jit_flush_test_jit_lane = on; }
extern "C" void ns_jit_flush_latch_report(const char *when)
{
	const uint64_t *n = s_jit_flush_latch_requests;
	fprintf(stderr, "[JIT-FLUSH-WAKE] phase=%s requests{vm_shadow=%llu s1a=%llu xl_arm=%llu "
	        "xl_alias=%llu xl_mmio=%llu nks=%llu vec_gate=%llu fl=%llu} under_jit=%llu "
	        "wake_seen=%llu kept=%llu pending_mask=0x%02x\n", when,
	        (unsigned long long)n[NS_JIT_LATCH_VM_SHADOW], (unsigned long long)n[NS_JIT_LATCH_S1A],
	        (unsigned long long)n[NS_JIT_LATCH_XL_ARM], (unsigned long long)n[NS_JIT_LATCH_XL_ALIAS],
	        (unsigned long long)n[NS_JIT_LATCH_XL_MMIO], (unsigned long long)n[NS_JIT_LATCH_NKS],
	        (unsigned long long)n[NS_JIT_LATCH_VEC_GATE], (unsigned long long)n[NS_JIT_LATCH_FL],
	        (unsigned long long)s_jit_flush_latch_under_jit,
	        (unsigned long long)s_jit_flush_wake_seen, (unsigned long long)s_jit_flush_wake_kept,
	        ns_jit_flush_latch_pending_mask());
	if (__builtin_expect(ns_jit_flush_gap_on, false))
		ns_jit_flush_gap_report(when);   /* #2967 NS_JIT_FLUSH_GAP_CENSUS */
}
namespace {
struct NsJitFlushLatchExitReceipt {
	NsJitFlushLatchExitReceipt() { atexit([] { ns_jit_flush_latch_report("exit"); }); }
};
static NsJitFlushLatchExitReceipt s_jit_flush_latch_exit_receipt;
}

/* #2975: SPCFLAG_CPU_TERMINAL_UNWIND (host quit, Cuda POWERDOWN/RESET) is honoured only at
 * execute depth 1.  A deeper check_spcflags clears the bit and sets this park; the single
 * depth decrement in execute() re-raises the bit when depth returns to 1, so the outermost
 * loop's next poll unwinds.  CPU-thread only (set and read in check_spcflags and execute()).
 * Why park instead of keeping the bit set while deeper: a kept bit would make every polled
 * block entry and #2952 not-taken exit return to C, and do_interpret call check_spcflags
 * after every instruction, for the rest of the nested routine.  Parking costs one C
 * round trip at the first deeper poll and one predicted branch per execute() return.
 * Plain terms: a quit that arrives during a callback waits for the callback to finish. */
static bool s_terminal_unwind_parked = false;
static uint64_t s_terminal_unwind_parked_n = 0, s_terminal_unwind_reraised_n = 0,
                s_terminal_unwind_honoured_n = 0, s_terminal_unwind_escalated_n = 0;
/* NS_EXEC_DEPTH_RECEIPT=1 (default off): exposure of #2975, i.e. how often and how long the
 * CPU is inside a nested execute().  nested_entries counts execute() scopes entered at depth
 * >= 2; nested_ms is host time spent at depth >= 2 (depth 1 -> 2 to 2 -> 1; host time, so
 * load-sensitive), total_ms is host time since the first depth-1 entry; polls counts
 * check_spcflags calls (made only when some flag is set) and polls_nested those at depth > 1;
 * trigger_* counts the subset that found SPCFLAG_CPU_TRIGGER_INTERRUPT, the host-raised
 * 60 Hz wake, so trigger_polls_nested / trigger_polls estimates the chance that an
 * asynchronous request is first seen at depth > 1.  terminal{} counts the #2975 rule.
 * Printed at [READY] (JIT lane) and at exit.  Unarmed: no line, and two predicted branches
 * (execute() entry, check_spcflags entry).  Resolved once at the first depth-1 execute(). */
static int s_exec_depth_receipt = -1;
static uint64_t s_xd_nested_entries = 0, s_xd_polls = 0, s_xd_polls_nested = 0,
                s_xd_trigger_polls = 0, s_xd_trigger_polls_nested = 0;
static int s_xd_max_depth = 0;
static uint64_t s_xd_t0_ns = 0, s_xd_nested_since_ns = 0, s_xd_nested_ns = 0;
static uint64_t ns_xd_now_ns()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
extern "C" void ns_exec_depth_report(const char *when)
{
	if (s_exec_depth_receipt <= 0)
		return;
	const uint64_t now = ns_xd_now_ns();
	const uint64_t open = s_xd_nested_since_ns ? now - s_xd_nested_since_ns : 0;
	fprintf(stderr, "[EXEC-DEPTH] phase=%s nested_entries=%llu max_depth=%d nested_ms=%.1f "
	        "total_ms=%.1f polls=%llu polls_nested=%llu trigger_polls=%llu "
	        "trigger_polls_nested=%llu terminal{parked=%llu reraised=%llu honoured=%llu escalated=%llu}\n",
	        when, (unsigned long long)s_xd_nested_entries, s_xd_max_depth,
	        (double)(s_xd_nested_ns + open) / 1e6,
	        s_xd_t0_ns ? (double)(now - s_xd_t0_ns) / 1e6 : 0.0,
	        (unsigned long long)s_xd_polls, (unsigned long long)s_xd_polls_nested,
	        (unsigned long long)s_xd_trigger_polls, (unsigned long long)s_xd_trigger_polls_nested,
	        (unsigned long long)s_terminal_unwind_parked_n,
	        (unsigned long long)s_terminal_unwind_reraised_n,
	        (unsigned long long)s_terminal_unwind_honoured_n,
	        (unsigned long long)s_terminal_unwind_escalated_n);
}
static void ns_exec_depth_receipt_resolve()
{
	if (s_exec_depth_receipt >= 0)
		return;
	const char *e = getenv("NS_EXEC_DEPTH_RECEIPT");
	s_exec_depth_receipt = (e && strcmp(e, "1") == 0) ? 1 : 0;
	if (s_exec_depth_receipt > 0) {
		s_xd_t0_ns = ns_xd_now_ns();
		atexit([] { ns_exec_depth_report("exit"); });
		fprintf(stderr, "[EXEC-DEPTH] ARMED (NS_EXEC_DEPTH_RECEIPT=1)\n");
	}
}
/* #2975: one unconditional line when a stop request is parked below depth 1, and one when a
 * further request ends a nested level (review F1).  Rare (stop path only) and cheap, so a run
 * later ended by KILL still shows the stop was waiting for a nested routine.  A function of its
 * own so check_spcflags' observe-only capture region stays free of stdio (pinned by
 * tools/test_post_makeready_join_source.py). */
static void ns_terminal_unwind_note(int depth, bool escalated)
{
	if (escalated)
		fprintf(stderr, "[HOST-QUIT] further request ends nested level at depth %d "
		        "(request stays parked for depth 1)\n", depth);
	else
		fprintf(stderr, "[HOST-QUIT] request parked at depth %d until the nested routine "
		        "returns to depth 1\n", depth);
}
/* #2975 fixture: the terminal-unwind counters and park, read by NS_TEST_HOST_QUIT_DEPTH. */
extern "C" uint64_t ns_terminal_unwind_test_escalated(void) { return s_terminal_unwind_escalated_n; }
extern "C" void ns_terminal_unwind_test_state(uint64_t *parked, uint64_t *reraised,
                                              uint64_t *honoured, int *park)
{
	*parked = s_terminal_unwind_parked_n; *reraised = s_terminal_unwind_reraised_n;
	*honoured = s_terminal_unwind_honoured_n; *park = s_terminal_unwind_parked ? 1 : 0;
}

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern uint8 *RAMBaseHost;
extern uint32 RAMSize;
extern uint32 RAMBase;         // Base of Mac RAM (0x10000000); bounds-check for NS_M18_TRACE_68K watch
extern uint32 BootGlobsAddr;   // #88: RAMBase+RAMSize-0x1c (main.cpp); FW-handoff block base
// Boot-stall watchdog (emul_op.cpp): alarms when the guest wedges pre-idle. See call site below.
extern "C" void ns_boot_stall_check(double now_s, unsigned compiled, double rate_mhz);
extern uint32 ROMBase;
extern uint8 *ROMBaseHost;
#include "cpu/jit/aarch64/ppc-jit.h"

/* A decode-cache counter cannot observe the immediate-use canonical JIT lane
 * entered after selector 0 publishes the VM shadow.  This default-off receipt
 * is armed only by that exact EMUL_OP after its architectural PC advance.  It
 * records dispatch boundaries, not guessed retirements: a native block proves
 * its entry and post-call exit, and no record changes guest state. */
static int s_vm_postpublish_receipt_enabled = -1;
enum { NS_VM_RECEIPT_STATE = 1u, NS_VM_RECEIPT_ARM_IO = 2u,
	NS_VM_RECEIPT_CORE = 4u, NS_VM_RECEIPT_FULL = 8u,
	NS_VM_RECEIPT_HISTORY = 0x10u, NS_VM_RECEIPT_POST_IO = 0x20u,
	NS_VM_RECEIPT_GUARD = 0x40u, NS_VM_RECEIPT_EXTERNAL = 0x80u,
	NS_VM_RECEIPT_EXTERNAL_C5 = 0x100u,
	NS_VM_RECEIPT_EXTERNAL_OTHER = 0x200u };
static unsigned s_vm_postpublish_receipt_components;
static bool s_vm_postpublish_receipt_components_explicit;
static bool s_vm_postpublish_receipt_components_invalid;
static unsigned s_vm_postpublish_receipt_state;
static unsigned s_vm_postpublish_receipt_seq;
static unsigned s_vm_postpublish_receipt_dropped;
static uint32_t s_vm_postpublish_receipt_exit_pc;
static bool s_vm_postpublish_receipt_exit_owed;
static bool s_vm_postpublish_receipt_success_anchor_seen;
static unsigned s_vm_postpublish_continuation_seq;
static bool s_vm_postpublish_continuation_seen[9];
static bool s_vm_postpublish_scheduler_branch_owed;
static uint32_t s_vm_postpublish_scheduler_r1, s_vm_postpublish_scheduler_r7;
static uint32_t s_vm_postpublish_scheduler_r8, s_vm_postpublish_scheduler_r9;
static uint32_t s_vm_postpublish_scheduler_cr;
/* The reschedule byte has three exact set and three exact clear instructions.
 * Keep only a small pre-anchor ring, then match it to the guard's live KDP
 * address.  This proves the relevant last writer without observing arbitrary
 * memory or making guest scheduler state depend on the diagnostic. */
struct NsVmPostpublishSchedulerStore {
	uint32_t pc;
	uint32_t address;
	uint32_t value;
	uint32_t lr;
	uint32_t r26;
	uint32_t r29;
	uint32_t r31;
};
static const unsigned kVmPostpublishSchedulerStoreCap = 16;
static NsVmPostpublishSchedulerStore s_vm_postpublish_scheduler_stores[kVmPostpublishSchedulerStoreCap];
static unsigned s_vm_postpublish_scheduler_store_next;
static unsigned s_vm_postpublish_scheduler_store_count;
static unsigned s_vm_postpublish_guard_count;
static bool s_vm_postpublish_guard_history_available;
static const unsigned kVmPostpublishReceiptCap = 64;
struct NsVmPostpublishReceiptEdge {
	uint32_t entry_pc;
	uint32_t exit_pc;
	int n_insns;
	unsigned compile_status;
	unsigned stop_cause;
};
static NsVmPostpublishReceiptEdge s_vm_postpublish_receipt_edges[kVmPostpublishReceiptCap];

static bool ns_vm_postpublish_receipt_mode_valid(const char *text, unsigned *mode)
{
	if (!text || !*text || !mode) return false;
	if (!strcmp(text, "0x0")) *mode = 0u;
	else if (!strcmp(text, "0x1")) *mode = 1u;
	else if (!strcmp(text, "0x3")) *mode = 3u;
	else if (!strcmp(text, "0x5")) *mode = 5u;
	else if (!strcmp(text, "0xf")) *mode = 15u;
	else if (!strcmp(text, "0x7")) *mode = 0x07u;
	else if (!strcmp(text, "0x17")) *mode = 0x17u;
	else if (!strcmp(text, "0x27")) *mode = 0x27u;
	else if (!strcmp(text, "0x47")) *mode = 0x47u;
	else if (!strcmp(text, "0x57")) *mode = 0x57u;
	else if (!strcmp(text, "0x77")) *mode = 0x77u;
	else if (!strcmp(text, "0x87")) *mode = 0x87u;
	else if (!strcmp(text, "0xf7")) *mode = 0xf7u;
	else if (!strcmp(text, "0x107")) *mode = 0x107u;
	else if (!strcmp(text, "0x207")) *mode = 0x207u;
	else if (!strcmp(text, "0x307")) *mode = 0x307u;
	else return false;
	return true;
}

static inline bool ns_vm_postpublish_receipt_component(unsigned bit)
{
	return (s_vm_postpublish_receipt_components & bit) != 0;
}

static inline bool ns_vm_postpublish_receipt_legacy(void)
{
	return s_vm_postpublish_receipt_components == 0x0fu;
}

static inline bool ns_vm_postpublish_receipt_capability(unsigned bit)
{
	return ns_vm_postpublish_receipt_legacy() ||
	       ns_vm_postpublish_receipt_component(bit);
}
static const uint32_t kVmPostpublishContinuationPcs[9] = {
	0x00f2391cu, 0x00f132a4u, 0x00f12cb0u, 0x00f242a8u,
	0x00f242bcu, 0x00f242c0u, 0x00f244ccu, 0x00f24524u, 0x6806e8c0u
};

/* `00f18c28 -> 00f2391c` is a call edge, not a return receipt: the callee
 * restores r14-r31 and its `blr` at 00f23984 must still consume LR=00f18c2c.
 * Keep this diagnostic structurally cheaper than the receipt that exposed the
 * timing-sensitive path.  The live lane only performs scalar comparisons and
 * fixed-array stores; all formatting and interpretation wait until atexit.  A
 * crash therefore has no summary and remains UNMEASURED. */
enum NsVmReturnLedgerKind {
	NS_VM_RL_ANCHOR = 1,
	NS_VM_RL_RESTORE_ENTRY,
	NS_VM_RL_RESTORE_RESULT,
	NS_VM_RL_RETURN_CONTINUATION,
	NS_VM_RL_SUCCESS_CONTINUATION,
	NS_VM_RL_SCHEDULER_ENTRY
};

struct NsVmReturnLedgerRecord {
	uint32_t kind, pc, next, lr, r1, r6, r7, r8;
};

static const unsigned kVmReturnLedgerCap = 8;
static NsVmReturnLedgerRecord s_vm_return_ledger[kVmReturnLedgerCap];
static int s_vm_return_ledger_enabled = -1;
static unsigned s_vm_return_ledger_state;
static unsigned s_vm_return_ledger_count;
static unsigned s_vm_return_ledger_dropped;
static uint32_t s_vm_return_ledger_seen;

static void ns_vm_return_ledger_summary();

#if defined(__GNUC__) || defined(__clang__)
#define NS_VM_RL_ALWAYS_INLINE __attribute__((always_inline)) inline
#else
#define NS_VM_RL_ALWAYS_INLINE inline
#endif

static NS_VM_RL_ALWAYS_INLINE bool ns_vm_return_ledger_append(
	uint32_t kind, uint32_t pc, uint32_t next, const powerpc_registers *r)
{
	if (s_vm_return_ledger_count >= kVmReturnLedgerCap) {
		++s_vm_return_ledger_dropped;
		return false;
	}
	NsVmReturnLedgerRecord &row =
		s_vm_return_ledger[s_vm_return_ledger_count++];
	row.kind = kind;
	row.pc = pc;
	row.next = next;
	row.lr = (uint32_t)r->lr;
	row.r1 = (uint32_t)r->gpr[1];
	row.r6 = (uint32_t)r->gpr[6];
	row.r7 = (uint32_t)r->gpr[7];
	row.r8 = (uint32_t)r->gpr[8];
	return true;
}

static NS_VM_RL_ALWAYS_INLINE void ns_vm_return_ledger_entry(
	const powerpc_registers *r, uint32_t pc)
{
	if (__builtin_expect(s_vm_return_ledger_enabled != 1 ||
	                     s_vm_return_ledger_state != 2, true))
		return;

	uint32_t kind = 0;
	unsigned bit = 31;
	switch (pc) {
	case 0x00f2391cu: kind = NS_VM_RL_RESTORE_ENTRY;       bit = 0; break;
	case 0x00f18c2cu:
		if (!(s_vm_return_ledger_seen & (1u << 5))) return;
		kind = NS_VM_RL_RETURN_CONTINUATION; bit = 1; break;
	case 0x00f187bcu:
		if (!(s_vm_return_ledger_seen & (1u << 1))) return;
		kind = NS_VM_RL_SUCCESS_CONTINUATION; bit = 2; break;
	case 0x00f12cb0u:
		if (!(s_vm_return_ledger_seen & (1u << 2))) return;
		kind = NS_VM_RL_SCHEDULER_ENTRY; bit = 3; break;
	default:
		return;
	}
	if (s_vm_return_ledger_seen & (1u << bit))
		return;
	if (!ns_vm_return_ledger_append(kind, pc, 0, r))
		return;
	s_vm_return_ledger_seen |= 1u << bit;
	if (kind == NS_VM_RL_SCHEDULER_ENTRY)
		s_vm_return_ledger_state = 3;
}

static NS_VM_RL_ALWAYS_INLINE void ns_vm_return_ledger_post_block(
	const powerpc_registers *r, uint32_t entry_pc, uint32_t exit_pc,
	int n_insns)
{
	if (s_vm_return_ledger_enabled != 1)
		return;
	if (s_vm_return_ledger_state == 1) {
		if (entry_pc != 0x00f18c28u || exit_pc != 0x00f2391cu)
			return;
		s_vm_return_ledger_state = 2;
		ns_vm_return_ledger_append(NS_VM_RL_ANCHOR, entry_pc, exit_pc, r);
		return;
	}
	if (s_vm_return_ledger_state != 2 || n_insns <= 0)
		return;
	const uint64_t end = (uint64_t)entry_pc + (uint64_t)(unsigned)n_insns * 4u;
	if (!(s_vm_return_ledger_seen & (1u << 0)) ||
	    !(entry_pc <= 0x00f23984u && 0x00f23984ull < end) ||
	    (s_vm_return_ledger_seen & (1u << 4)))
		return;
	if (ns_vm_return_ledger_append(
	        NS_VM_RL_RESTORE_RESULT, entry_pc, exit_pc, r)) {
		s_vm_return_ledger_seen |= 1u << 4;
		/* A span containing BLR proves only that the native block ran.  The
		 * architectural return is owned only when both its actual next PC and
		 * still-live LR agree with the statically disassembled continuation. */
		if (exit_pc == 0x00f18c2cu && (uint32_t)r->lr == 0x00f18c2cu)
			s_vm_return_ledger_seen |= 1u << 5;
	}
}

#undef NS_VM_RL_ALWAYS_INLINE

static void ns_vm_postpublish_receipt_summary()
{
	fprintf(stderr, "[NW-VM-RECEIPT-MODE] resolved=0x%x source=%s invalid=%u "
	        "state=%u arm-io=%u core=%u legacy=%u history=%u post-io=%u "
	        "guard=%u external=%u ext-c5=%u ext-other=%u\n",
	        s_vm_postpublish_receipt_components,
	        s_vm_postpublish_receipt_components_explicit ? "components" : "legacy",
	        s_vm_postpublish_receipt_components_invalid ? 1u : 0u,
	        ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_STATE),
	        ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_ARM_IO),
	        ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_CORE),
	        ns_vm_postpublish_receipt_legacy() ? 1u : 0u,
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY),
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO),
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD),
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_EXTERNAL),
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_EXTERNAL) ||
	            ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_EXTERNAL_C5),
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_EXTERNAL) ||
	            ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_EXTERNAL_OTHER));
	/* Writing every edge at its canonical dispatch boundary perturbs the
	 * trajectory the receipt is meant to measure. FULL retains bounded distinct
	 * transitions; CORE retains bounded raw transitions. Both publish only after
	 * execution stops, with explicit overflow and dedup policy. */
	for (unsigned i = 0; i < s_vm_postpublish_receipt_seq; ++i) {
		const NsVmPostpublishReceiptEdge &edge = s_vm_postpublish_receipt_edges[i];
		fprintf(stderr,
		        "[NW-VM-RECEIPT] EDGE token=1 seq=%u entry=%08x exit=%08x n=%d compile=%u stop=%u dropped=%u\n",
		        i + 1, edge.entry_pc, edge.exit_pc, edge.n_insns,
		        edge.compile_status, edge.stop_cause, s_vm_postpublish_receipt_dropped);
	}
	fprintf(stderr,
	        "[NW-VM-RECEIPT] summary state=%u edges=%u dropped=%u anchor-reached=%u "
	        "external-postanchor=%u edge-policy=%s dedup=%u "
	        "guard-count=%u guard-history-available=%u\n",
	        s_vm_postpublish_receipt_state, s_vm_postpublish_receipt_seq,
	        s_vm_postpublish_receipt_dropped,
	        s_vm_postpublish_receipt_state == 3 ? 1u : 0u,
	        s_vm_postpublish_receipt_state == 3 &&
	            (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_EXTERNAL) ||
	             ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_EXTERNAL_OTHER)) ? 1u : 0u,
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY)
	            ? "distinct-full" : "raw-core",
	        ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY) ? 1u : 0u,
	        s_vm_postpublish_guard_count,
	        s_vm_postpublish_guard_history_available ? 1u : 0u);
	fflush(stderr);
}

static bool ns_vm_postpublish_receipt_enabled_now()
{
	if (s_vm_postpublish_receipt_enabled < 0) {
		const char *mode = getenv("NS_M18_VM_POSTPUBLISH_RECEIPT_COMPONENTS");
		s_vm_postpublish_receipt_components_explicit = mode != NULL;
		if (mode) {
			if (!ns_vm_postpublish_receipt_mode_valid(mode,
			        &s_vm_postpublish_receipt_components)) {
				s_vm_postpublish_receipt_components = 0;
				s_vm_postpublish_receipt_components_invalid = true;
				fprintf(stderr, "[NW-VM-RECEIPT-MODE] REFUSED value=%s "
				        "allowed=0x0,0x1,0x3,0x5,0x7,0xf,0x17,0x27,0x47,0x57,0x77,0x87,0xf7,0x107,0x207,0x307\n", mode);
			}
		} else {
			const char *e = getenv("NS_M18_VM_POSTPUBLISH_RECEIPT");
			if (e && strcmp(e, "1") == 0)
				s_vm_postpublish_receipt_components = 0xfu;
		}
		s_vm_postpublish_receipt_enabled =
			ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_STATE) ? 1 : 0;
		if (mode || s_vm_postpublish_receipt_enabled == 1)
			atexit(ns_vm_postpublish_receipt_summary);
	}
	return s_vm_postpublish_receipt_enabled == 1;
}

extern "C" bool ns_m18_vm_postpublish_receipt_postanchor_active(void)
{
	return ns_vm_postpublish_receipt_enabled_now() &&
	       (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_EXTERNAL) ||
	        ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_EXTERNAL_OTHER)) &&
	       s_vm_postpublish_receipt_state == 3;
}

static bool ns_vm_postpublish_scheduler_store(uint32_t pc, uint32_t r8, uint32_t r9,
	uint32_t r14, uint32_t r15, uint32_t r16, uint32_t r17, uint32_t r19,
	uint32_t *address, uint32_t *value)
{
	switch (pc) {
	case 0x00f148d4u: *address = r9  - 0x118u; *value = r8;  return true;
	case 0x00f23ed0u: *address = r17 - 0x118u; *value = r16; return true;
	case 0x00f24b90u: *address = r15 - 0x118u; *value = r16; return true;
	case 0x00f242e4u: *address = r14 - 0x118u; *value = r8;  return true;
	case 0x00f24624u: *address = r19 - 0x118u; *value = r8;  return true;
	case 0x00f24d2cu: *address = r14 - 0x118u; *value = r8;  return true;
	default: return false;
	}
}

/* The sealed immediate-use lane bypasses dtrace's decode-cache instruction hook.
 * Its producer receipt is emitted only at these six audited scheduler stores, then
 * consumed by the existing post-anchor guard.  This names a real guest write
 * without making the scheduler state depend on the observation. */
extern "C" void ns_m18_vm_postpublish_receipt_store_value(uint32_t pc,
	uint32_t address, uint32_t value)
{
	if (!ns_vm_postpublish_receipt_enabled_now() ||
	    !ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY) ||
	    s_vm_postpublish_receipt_state == 0)
		return;
	/* The QEMU occurrence receipt says which writer immediately precedes the
	 * successful anchor.  Name each NewSheep pre-anchor site once, rather than
	 * turning this hot scheduler byte into a trace. */
	if (s_vm_postpublish_receipt_state == 1 &&
	    ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO)) {
		static bool preanchor_seen[6];
		unsigned slot = 6;
		switch (pc) {
		case 0x00f148d4u: slot = 0; break;
		case 0x00f23ed0u: slot = 1; break;
		case 0x00f24b90u: slot = 2; break;
		case 0x00f242e4u: slot = 3; break;
		case 0x00f24624u: slot = 4; break;
		case 0x00f24d2cu: slot = 5; break;
		}
		if (slot < 6 && !preanchor_seen[slot]) {
			preanchor_seen[slot] = true;
			fprintf(stderr,
			        "[NW-VM-SCHED-PRODUCER] phase=preanchor pc=%08x addr=%08x value=%08x\n",
			        pc, address, value);
		}
	}
	NsVmPostpublishSchedulerStore &record =
		s_vm_postpublish_scheduler_stores[s_vm_postpublish_scheduler_store_next];
	record.pc = pc;
	record.address = address;
	record.value = value;
	record.lr = 0;
	record.r26 = 0;
	record.r29 = 0;
	record.r31 = 0;
	s_vm_postpublish_scheduler_store_next =
		(s_vm_postpublish_scheduler_store_next + 1) % kVmPostpublishSchedulerStoreCap;
	if (s_vm_postpublish_scheduler_store_count < kVmPostpublishSchedulerStoreCap)
		++s_vm_postpublish_scheduler_store_count;
}

extern "C" void ns_m18_vm_postpublish_receipt_store_history(uint32_t pc,
	uint32_t r8, uint32_t r9, uint32_t r14, uint32_t r15, uint32_t r16,
	uint32_t r17, uint32_t r19, uint32_t lr)
{
	/* Keep the fixed-size writer history after the success anchor too: the
	 * post-anchor scheduler guard consumes the same KDP byte, and otherwise a
	 * real producer immediately before that guard would be invisible. */
	if (!ns_vm_postpublish_receipt_enabled_now() ||
	    !ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY) ||
	    s_vm_postpublish_receipt_state == 0)
		return;
	uint32_t address, value;
	if (!ns_vm_postpublish_scheduler_store(pc, r8, r9, r14, r15, r16, r17, r19,
						      &address, &value))
		return;
	ns_m18_vm_postpublish_receipt_store_value(pc, address, value);
	const unsigned i = (s_vm_postpublish_scheduler_store_next +
		kVmPostpublishSchedulerStoreCap - 1) % kVmPostpublishSchedulerStoreCap;
	NsVmPostpublishSchedulerStore &record = s_vm_postpublish_scheduler_stores[i];
	record.lr = lr;
}

extern "C" void ns_m18_vm_postpublish_receipt_store_context(uint32_t pc,
	uint32_t r26, uint32_t r29, uint32_t r31)
{
	if (!ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY) ||
	    !s_vm_postpublish_scheduler_store_count)
		return;
	const unsigned i = (s_vm_postpublish_scheduler_store_next +
		kVmPostpublishSchedulerStoreCap - 1) % kVmPostpublishSchedulerStoreCap;
	NsVmPostpublishSchedulerStore &record = s_vm_postpublish_scheduler_stores[i];
	if (record.pc == pc) {
		record.r26 = r26;
		record.r29 = r29;
		record.r31 = r31;
	}
}

static bool ns_vm_postpublish_scheduler_read(uint32_t address, uint32_t *value)
{
	uint32_t pa = address;
	pml_regime_t regime = PML_IDENTITY;
	if (!pml_translate(pml_live(), address, &pa, &regime))
		return false;
	*value = vm_read_memory_4(address);
	return true;
}

static const char *ns_vm_return_ledger_kind_name(uint32_t kind)
{
	switch (kind) {
	case NS_VM_RL_ANCHOR: return "anchor";
	case NS_VM_RL_RESTORE_ENTRY: return "restore-entry";
	case NS_VM_RL_RESTORE_RESULT: return "restore-result";
	case NS_VM_RL_RETURN_CONTINUATION: return "return-continuation-entry";
	case NS_VM_RL_SUCCESS_CONTINUATION: return "success-continuation-entry";
	case NS_VM_RL_SCHEDULER_ENTRY: return "scheduler-entry-occurrence";
	default: return "unknown";
	}
}

static void ns_vm_return_ledger_summary()
{
	if (s_vm_return_ledger_enabled != 1)
		return;
	for (unsigned i = 0; i < s_vm_return_ledger_count; ++i) {
		const NsVmReturnLedgerRecord &row = s_vm_return_ledger[i];
		fprintf(stderr,
		        "[NW-VM-RETURN-LEDGER] seq=%u kind=%s pc=%08x next=%08x "
		        "lr=%08x r1=%08x r6=%08x r7=%08x r8=%08x "
		        "boundary=%s\n",
		        i + 1, ns_vm_return_ledger_kind_name(row.kind), row.pc,
		        row.next, row.lr, row.r1, row.r6, row.r7, row.r8,
		        row.kind == NS_VM_RL_RESTORE_RESULT ? "post-exec" : "pre-exec-entry");
	}
	fprintf(stderr,
	        "[NW-VM-RETURN-LEDGER] summary state=%u records=%u/%u dropped=%u "
	        "restore-entry-observed=%u restore-result-observed=%u "
	        "restore-return-proven=%u return-entry-observed=%u "
	        "success-entry-observed=%u scheduler-entry-observed=%u "
	        "entry-absence=INCONCLUSIVE(interior-or-not-reached) "
	        "observation=exit-time crash-without-summary=UNMEASURED\n",
	        s_vm_return_ledger_state, s_vm_return_ledger_count,
	        kVmReturnLedgerCap, s_vm_return_ledger_dropped,
	        !!(s_vm_return_ledger_seen & (1u << 0)),
	        !!(s_vm_return_ledger_seen & (1u << 4)),
	        !!(s_vm_return_ledger_seen & (1u << 5)),
	        !!(s_vm_return_ledger_seen & (1u << 1)),
	        !!(s_vm_return_ledger_seen & (1u << 2)),
	        !!(s_vm_return_ledger_seen & (1u << 3)));
	fflush(stderr);
}

extern "C" void ns_m18_vm_postpublish_scheduler_transition(uint32_t pc,
	uint32_t r1, uint32_t task, uint32_t lr, uint32_t cr)
{
	static int enabled = -1;
	static unsigned seen, unready_logged, ready_logged;
	if (enabled < 0) {
		const char *e = getenv("NS_M18_VM_POSTPUBLISH_SCHEDULER_RECEIPT");
		enabled = e && strcmp(e, "1") == 0 ? 1 : 0;
		if (enabled)
			fprintf(stderr, "[VM-SCHED-RECEIPT] ARMED read-only cap=16/direction; exact MakeUnready/MakeReady after receipt\n");
	}
	if (!enabled || !ns_m18_vm_postpublish_receipt_postanchor_active())
		return;
	const bool unready = pc == 0x00f23e4cu;
	unsigned *logged = unready ? &unready_logged : &ready_logged;
	const unsigned sequence = ++seen;
	/* A hot MakeUnready loop must not consume the evidence budget that would
	 * show its first MakeReady.  Retain event order in `seen`; cap each exact
	 * direction independently, without affecting guest queue semantics. */
	if (*logged >= 16)
		return;
	++*logged;
	/* The two entry ABIs prove r8 is the target TCB.  Every subordinate read is
	 * translated first and represented in `valid`, so a stale or noncanonical
	 * pointer becomes unavailable evidence rather than a fabricated task. */
	uint32_t tag = 0, name = 0, state = 0, flags = 0, wait = 0, dhi = 0, dlo = 0;
	uint32_t current = 0, tick = 0, seen_tick = 0;
	unsigned valid = 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x04u, &tag) ? 1u << 0 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x74u, &name) ? 1u << 1 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x18u, &state) ? 1u << 2 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x64u, &flags) ? 1u << 3 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0xa0u, &wait) ? 1u << 4 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x58u, &dhi) ? 1u << 5 : 0;
	valid |= ns_vm_postpublish_scheduler_read(task + 0x5cu, &dlo) ? 1u << 6 : 0;
	valid |= ns_vm_postpublish_scheduler_read(r1 - 8u, &current) ? 1u << 7 : 0;
	/* The timer wake producer owns these KDP cells.  Read them at the real
	 * queue transition, not from an exit-time task snapshot, so cadence remains
	 * a measured hypothesis rather than an inferred scheduler explanation. */
	valid |= ns_vm_postpublish_scheduler_read(r1 + 0xe80u, &tick) ? 1u << 8 : 0;
	valid |= ns_vm_postpublish_scheduler_read(r1 - 0x8e4u, &seen_tick) ? 1u << 9 : 0;
	fprintf(stderr,
	        "[VM-SCHED-RECEIPT] #%u dir=%s pc=%08x target=%08x current=%08x lr=%08x cr=%08x valid=%03x "
	        "tag=%08x name=%08x state=%08x flags=%08x wait=%08x deadline=%08x:%08x tick=%08x seen=%08x\n",
	        sequence, unready ? "unready" : "ready", pc, task, current,
	        lr, cr, valid, tag, name, state, flags, wait, dhi, dlo, tick, seen_tick);
	fflush(stderr);
}

extern "C" void ns_m18_vm_postpublish_receipt_arm(uint32_t next_pc)
{
	(void)next_pc;
	/* This cold call is already owned by selector 0 after it advances to the
	 * authenticated 00f18a4c continuation.  Arm the cheaper return ledger here
	 * without requiring or implicitly enabling the full edge receipt. */
	if (s_vm_return_ledger_enabled < 0) {
		const char *e = getenv("NS_M18_VM_RETURN_LEDGER");
		s_vm_return_ledger_enabled = e && strcmp(e, "1") == 0 ? 1 : 0;
		if (s_vm_return_ledger_enabled == 1)
			atexit(ns_vm_return_ledger_summary);
	}
	if (s_vm_return_ledger_enabled == 1 &&
	    s_vm_return_ledger_state == 0 && next_pc == 0x00f18a4cu &&
	    ns_m18_vm_shadow_active_flag != 0)
		s_vm_return_ledger_state = 1;

	if (!ns_vm_postpublish_receipt_enabled_now() || s_vm_postpublish_receipt_state != 0 ||
	    next_pc != 0x00f18a4cu || ns_m18_vm_shadow_active_flag == 0)
		return;
	s_vm_postpublish_receipt_state = 1;
	if (ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_ARM_IO))
		fprintf(stderr, "[NW-VM-RECEIPT] ARMED token=1 next=%08x geometry=%08x/%08x/%08x\n",
		        next_pc, ns_m18_vm_shadow_geometry.ea, ns_m18_vm_shadow_geometry.pa,
		        ns_m18_vm_shadow_geometry.size);
}

static void ns_vm_postpublish_receipt_guard(uint32_t pc, uint32_t r1)
{
	if (!ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD) ||
	    pc != 0x00f242a8u || s_vm_postpublish_guard_count != 0) return;
	++s_vm_postpublish_guard_count;
	const uint32_t guarded_address = r1 - 0x118u;
	s_vm_postpublish_guard_history_available =
		ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY) &&
		s_vm_postpublish_scheduler_store_count != 0;
	fprintf(stderr, "[NW-VM-SCHED-GUARD] pc=%08x kdp_byte=%08x value=%02x "
	        "pre_r1=%08x history_available=%u\n", pc, guarded_address,
	        vm_read_memory_1(guarded_address), r1,
	        s_vm_postpublish_guard_history_available ? 1u : 0u);
	if (!s_vm_postpublish_guard_history_available) return;
	for (unsigned n = 0; n < s_vm_postpublish_scheduler_store_count; ++n) {
		const unsigned i = (s_vm_postpublish_scheduler_store_next +
			kVmPostpublishSchedulerStoreCap - s_vm_postpublish_scheduler_store_count + n) %
			kVmPostpublishSchedulerStoreCap;
		const NsVmPostpublishSchedulerStore &record = s_vm_postpublish_scheduler_stores[i];
		if (record.address == guarded_address)
			fprintf(stderr, "[NW-VM-SCHED-PRODUCER] pc=%08x addr=%08x value=%08x "
			        "lr=%08x r26=%08x r29=%08x r31=%08x\n", record.pc,
			        record.address, record.value, record.lr, record.r26,
			        record.r29, record.r31);
	}
}

extern "C" void ns_m18_vm_postpublish_receipt_entry(const char *lane, uint32_t pc,
	uint32_t r1, uint32_t r7, uint32_t r8, uint32_t r9, uint32_t r14,
	uint32_t r15, uint32_t r16, uint32_t r17, uint32_t r19, uint32_t lr, uint32_t cr)
{
	if (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY))
		ns_m18_vm_postpublish_receipt_store_history(pc, r8, r9, r14, r15, r16, r17, r19, lr);
	if (s_vm_postpublish_receipt_state == 3 &&
	    ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO)) {
		for (unsigned i = 0; i < sizeof(kVmPostpublishContinuationPcs) / sizeof(kVmPostpublishContinuationPcs[0]); ++i) {
			if (pc != kVmPostpublishContinuationPcs[i] || s_vm_postpublish_continuation_seen[i])
				continue;
			s_vm_postpublish_continuation_seen[i] = true;
			fprintf(stderr, "[NW-VM-POSTANCHOR] seq=%u lane=%s pc=%08x\n",
			        ++s_vm_postpublish_continuation_seq, lane, pc);
			if (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD))
				ns_vm_postpublish_receipt_guard(pc, r1);
			if (pc == 0x00f242bcu) {
				s_vm_postpublish_scheduler_branch_owed = true;
				s_vm_postpublish_scheduler_r1 = r1;
				s_vm_postpublish_scheduler_r7 = r7;
				s_vm_postpublish_scheduler_r8 = r8;
				s_vm_postpublish_scheduler_r9 = r9;
				s_vm_postpublish_scheduler_cr = cr;
			}
			return;
		}
		return;
	}
	if (s_vm_postpublish_receipt_state == 3 &&
	    ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_GUARD))
		ns_vm_postpublish_receipt_guard(pc, r1);
	if (s_vm_postpublish_receipt_state == 0) return;
	if (!ns_vm_postpublish_receipt_component(NS_VM_RECEIPT_CORE)) {
		if (pc == 0x00f18c28u) {
			s_vm_postpublish_receipt_exit_pc = pc;
			s_vm_postpublish_receipt_exit_owed = true;
		}
		return;
	}
	if (pc < 0x00f18a4cu || pc >= 0x00f18c2cu)
		return;
	s_vm_postpublish_receipt_exit_pc = pc;
	s_vm_postpublish_receipt_exit_owed = true;
	(void)lane;
}

extern "C" void ns_m18_vm_postpublish_receipt_exit(uint32_t entry_pc, uint32_t exit_pc,
	int n_insns, unsigned compile_status, unsigned stop_cause)
{
	if (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO) &&
	    s_vm_postpublish_receipt_state == 3 && s_vm_postpublish_scheduler_branch_owed &&
	    entry_pc == 0x00f242bcu) {
		s_vm_postpublish_scheduler_branch_owed = false;
		fprintf(stderr, "[NW-VM-SCHED-BRANCH] pc=%08x next=%08x r1=%08x r7=%08x r8=%08x r9=%08x cr=%08x\n",
		        entry_pc, exit_pc, s_vm_postpublish_scheduler_r1,
		        s_vm_postpublish_scheduler_r7, s_vm_postpublish_scheduler_r8,
		        s_vm_postpublish_scheduler_r9, s_vm_postpublish_scheduler_cr);
		return;
	}
	if (!s_vm_postpublish_receipt_exit_owed ||
	    entry_pc != s_vm_postpublish_receipt_exit_pc)
		return;
	s_vm_postpublish_receipt_exit_owed = false;
	if (entry_pc == 0x00f18c28u && exit_pc == 0x00f2391cu) {
		s_vm_postpublish_receipt_state = 3;
		if (ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_POST_IO))
			fprintf(stderr, "[NW-VM-POSTANCHOR] ARMED token=1 exit=%08x\n", exit_pc);
		return;
	}
	if (!ns_vm_postpublish_receipt_capability(NS_VM_RECEIPT_HISTORY)) {
		if (s_vm_postpublish_receipt_seq < kVmPostpublishReceiptCap) {
			NsVmPostpublishReceiptEdge &edge =
				s_vm_postpublish_receipt_edges[s_vm_postpublish_receipt_seq++];
			edge.entry_pc = entry_pc; edge.exit_pc = exit_pc;
			edge.n_insns = n_insns; edge.compile_status = compile_status;
			edge.stop_cause = stop_cause;
		} else ++s_vm_postpublish_receipt_dropped;
		return;
	}
	for (unsigned i = 0; i < s_vm_postpublish_receipt_seq; ++i) {
		if (s_vm_postpublish_receipt_edges[i].entry_pc == entry_pc &&
		    s_vm_postpublish_receipt_edges[i].exit_pc == exit_pc)
			return;
	}
	/* `f18c28` is the next QEMU-proven successful lookup return after this
	 * bounded ledger.  Retain this one exact landmark after the cap so a hot
	 * initializer cannot turn its absence into a false frontier. */
	if (entry_pc == 0x00f18c28u && !s_vm_postpublish_receipt_success_anchor_seen) {
		s_vm_postpublish_receipt_success_anchor_seen = true;
		fprintf(stderr, "[NW-VM-RECEIPT] ANCHOR token=1 pc=%08x exit=%08x n=%d compile=%u stop=%u\n",
		        entry_pc, exit_pc, n_insns, compile_status, stop_cause);
		return;
	}
	if (s_vm_postpublish_receipt_seq == kVmPostpublishReceiptCap) {
		++s_vm_postpublish_receipt_dropped;
		return;
	}
	/* Keep distinct native transitions, not the hot loop's repeated entries.  That
	 * preserves the finite receipt's forward frontier without making it a trace. */
	NsVmPostpublishReceiptEdge &edge =
		s_vm_postpublish_receipt_edges[s_vm_postpublish_receipt_seq++];
	edge.entry_pc = entry_pc;
	edge.exit_pc = exit_pc;
	edge.n_insns = n_insns;
	edge.compile_status = compile_status;
	edge.stop_cause = stop_cause;
}

/* #1286: raised by execute_vec_gated when an unrecognised NK disarms a gate unit. */
volatile uint32_t ns_vec_gate_jit_flush_pending = 0;
/* #2967: the vec/fp gate's flush request (shared request, wake bit). */
extern "C" void ns_vec_gate_request_jit_flush(void)
{
	ns_jit_flush_latch_request(&ns_vec_gate_jit_flush_pending, 1u, NS_JIT_LATCH_VEC_GATE);
}
static void ns_ijit_shadow_flush_note();
/* Cold out-of-line consumer for dispatcher-owned JIT flush latches.
 * Split from the always_inline fast-path check below because clang -O2
 * otherwise declines to inline the large fprintf/flush body into execute().
 * s_disp_flush_mask (VM_SHADOW / VEC_GATE / NKS) is a correctness latch and
 * MUST stay active in release builds (NS_ENABLE_DIAGNOSTICS=0); only the
 * diagnostic flatmap-census tick/flush (ns_fl_tick_on / ns_fl_jit_flush_pending)
 * is gated out, paired with ppc-execute.cpp ns_fl_arm() refusing arming in
 * release so those latches remain 0 and never strand SPCFLAG_JIT_FLUSH_REQUEST. */
static __attribute__((noinline, cold)) void ns_m18_vm_shadow_consume_jit_flush_slow(void)
{
#if NS_ENABLE_DIAGNOSTICS
	/* #1621 S0: the emitted JIT lane has no C call of its own, so the dispatcher
	 * drives the census clock; and blocks translated before the lane armed carry
	 * no counters, so they are discarded here (the #1882 [NK-SPLIT] pattern). */
	if (__builtin_expect(ns_fl_tick_on != 0, false)) {
		if (__builtin_expect(ns_fl_jit_flush_pending != 0, false)) {
			ns_fl_jit_flush_pending = 0;
			ppc_jit_aarch64_flush();
			if (__builtin_expect(ns_jit_flush_gap_on, false)) ns_jit_flush_gap_on_consume(NS_JIT_LATCH_FL, NS_FGAP_CH_FLUSH, 0);   /* #2967 census */
			fprintf(stderr, "[FLATMAP-CENSUS] JIT-FLUSH boundary=dispatcher (blocks translated "
			        "before the jit lane armed are discarded)\n");
		}
		ns_fl_dispatch_tick();
	}
#endif
	if (__builtin_expect(__atomic_load_n(&s_disp_flush_mask, __ATOMIC_RELAXED) != 0, false)) {
		__atomic_and_fetch(&s_disp_flush_mask,
		                   ~((1u << NS_JIT_LATCH_VM_SHADOW) |
		                     (1u << NS_JIT_LATCH_VEC_GATE) |
		                     (1u << NS_JIT_LATCH_NKS)),
		                   __ATOMIC_ACQ_REL);
		if (__builtin_expect(ns_m18_vm_shadow_jit_flush_pending != 0, false)) {
			ns_m18_vm_shadow_jit_flush_pending = 0;
			ppc_jit_aarch64_flush();
			if (__builtin_expect(ns_jit_flush_gap_on, false)) ns_jit_flush_gap_on_consume(NS_JIT_LATCH_VM_SHADOW, NS_FGAP_CH_FLUSH, 0);   /* #2967 census */
			ns_ijit_shadow_flush_note();
			fprintf(stderr, "[NW-VM-SHADOW] JIT-FLUSH boundary=dispatcher\n");
		}
		if (__builtin_expect(ns_vec_gate_jit_flush_pending != 0, false)) {
			ns_vec_gate_jit_flush_pending = 0;
			ppc_jit_aarch64_flush();
			if (__builtin_expect(ns_jit_flush_gap_on, false)) ns_jit_flush_gap_on_consume(NS_JIT_LATCH_VEC_GATE, NS_FGAP_CH_FLUSH, 0);   /* #2967 census */
			fprintf(stderr, "[VEC-GATE] JIT-FLUSH boundary=dispatcher (a unit was disarmed; blocks "
			        "compiled with its MSR test are retranslated without it)\n");
		}
	}
}
static inline __attribute__((always_inline)) void ns_m18_vm_shadow_consume_jit_flush(void)
{
#if NS_ENABLE_DIAGNOSTICS
	if (__builtin_expect((ns_fl_tick_on | __atomic_load_n(&s_disp_flush_mask, __ATOMIC_RELAXED)) == 0, true))
		return;
#else
	if (__builtin_expect(__atomic_load_n(&s_disp_flush_mask, __ATOMIC_RELAXED) == 0, true))
		return;
#endif
	ns_m18_vm_shadow_consume_jit_flush_slow();
}
/* #2967 NS_TEST_JIT_FLUSH_WAKE fixture: the dispatcher's own latch consumer, as both JIT
 * dispatch sites run it at their boundary (no other caller). */
extern "C" void ns_jit_flush_consume_dispatcher_latches(void)
{
	ns_m18_vm_shadow_consume_jit_flush();
}
#include "cpu/jit/aarch64/jit-heartbeat.hpp"
#include "ns_tick_live.h"        /* #2604: Ticks-liveness suffix on [HB] */
/* #2604: defined in main_unix.cpp beside g_tick_thread_wakes. */
extern "C" void SheepTickLiveSample(uint32_t *ticks, uint64_t *wakes, uint64_t *bumps,
                                    int *owner_guest, int *inhibited);
/* #2604: defined in main_unix.cpp beside nw_ata_irq_edge (contract: ns_ata_hb.h). */
extern "C" size_t SheepAtaHbFormat(char *buf, size_t buflen);

#include <unordered_map>
#include <vector>
#include <mutex>
#include <algorithm>
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <mach/mach.h>
#endif
#include "cpu/ppc/ppc-cpu-observers.hpp"

template<class BlockInfo>
static void jit_phase_record_interpreter(const BlockInfo *bi)
{
	const uint32_t block_pc = (uint32_t)bi->pc;
	uint32_t slot = jit_phase_hash(block_pc) & (JIT_PHASE_INTERP_SLOTS - 1);
	for (unsigned probe = 0; probe < JIT_PHASE_INTERP_SLOTS; probe++) {
		jit_phase_interp_slot& s = jit_phase_interpreter[slot];
		if (!s.occupied) {
			s.pc = block_pc; s.count = 1; s.occupied = true;
			s.words_captured = std::min((unsigned)bi->size,
			                            (unsigned)JIT_PHASE_CAPTURE_WORDS);
			s.words_truncated = (unsigned)bi->size > JIT_PHASE_CAPTURE_WORDS;
			for (unsigned i = 0; i < s.words_captured; i++) s.words[i] = bi->di[i].opcode;
			return;
		}
		if (s.pc == block_pc) { s.count++; return; }
		slot = (slot + 1) & (JIT_PHASE_INTERP_SLOTS - 1);
	}
	jit_phase_interpreter_overflow++;
}

static bool jit_profile_enabled = false;
static bool jit_profile_checked = false;
static std::unordered_map<uint32_t, uint64_t> jit_profile_counts;
static uint64_t jit_profile_total = 0;

// Fallback trace: per-PC fallback counts (blocks that went to interpreter instead of JIT)
static std::unordered_map<uint32_t, uint64_t> jit_fallback_counts;
static uint64_t jit_fallback_total = 0;

// P3 flame chart: per-PC cumulative execution time in host monotonic ticks.
static std::unordered_map<uint32_t, uint64_t> jit_profile_time;
#if defined(__APPLE__) && defined(__MACH__)
static mach_timebase_info_data_t jit_timebase = {0, 0};
#endif

/* Keep diagnostics on a monotonic host clock without making the ARM64 JIT a
 * Mach-only build. Linux ticks are already nanoseconds; Darwin retains its
 * native timebase so existing profiler measurements remain comparable. */
static uint64_t jit_profile_now()
{
#if defined(__APPLE__) && defined(__MACH__)
	return mach_absolute_time();
#else
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}


static double jit_ticks_to_ns(uint64_t ticks) {
#if defined(__APPLE__) && defined(__MACH__)
	if (jit_timebase.denom == 0) mach_timebase_info(&jit_timebase);
	return (double)ticks * jit_timebase.numer / jit_timebase.denom;
#else
	return (double)ticks;
#endif
}


volatile powerpc_registers *s_active_regs = NULL;

#if NS_ENABLE_DIAGNOSTICS
#define NS_PROGHWM_CAP  (1u << 20)          /* 1,048,576 slots -> 4MB, load factor tiny */
#define NS_PROGHWM_EMPTY 0xffffffffu
static uint32_t *s_proghwm_tbl   = NULL;    // lazily allocated hash set
static uint32_t  s_proghwm_count = 0;       // the high-water mark (distinct r24)
static uint32_t  s_proghwm_last  = NS_PROGHWM_EMPTY;  // dedup consecutive r24
static int       s_proghwm_state = -1;      // -1 unparsed, 0 off, 1 on
static bool      s_proghwm_full  = false;   // table saturated -> stop inserting
#endif
/* Guest 60.15 Hz Ticks producer latch: stays active in release builds too because
 * it publishes guest Ticks ownership (ticks_guest60) and releases NS_DOBS_GUEST_TICKS. */
static bool      s_guest_ticks_unseen = true; // process-lifetime authentic-producer reach latch
static uint32_t  s_guest_ticks_fires = 0;     // times the latch fired (exactly 1 expected; fixture reads it)
static bool      s_guest_ticks_route_abandoned = false; // route bit given up after the bound (#2927 C4 3a follow-up)

#if NS_ENABLE_DIAGNOSTICS
// POSITIVE CONTROL (retrofit 2026-09-02, #1151) -- see
// SheepShaver/src/include/ns_instrument_guard.h for the convention and
// SheepShaver/tools/lane-visibility-audit.py for the lane facts this encodes.
//
// This counter is hosted ONLY at the two legacy-JIT block-entry seams. After the VM
// shadow publishes, the legacy JIT compiles nothing, so hwm stops accumulating: it
// then measures WHICH LANE IS RUNNING, not guest progress. #1151 used it as the
// session's progress score and read hwm=0 against a guest that had reached
// program_max=8 with 619 syscalls. The number is not wrong -- the CLAIM attached to
// it was. So the dump now states its own two preconditions instead of leaving them
// to a reader's memory:
//   * control: did the hosting lane ever deliver a live 68k dispatch at all?
//     (s_proghwm_last is only ever set past the ns_dr_r24_live() gate.) If not, the
//     printed value is VOID -- not a measured zero.
//   * scope: did the run cross [NW-VM-SHADOW] INSTALLED? If so the value is a
//     high-water mark AS OF THE PUBLISH, and says so.
// Both signals are already-maintained state; this adds nothing to the hot path.
static void ns_progress_hwm_dump(void) {
	const bool control_fired = (s_proghwm_last != NS_PROGHWM_EMPTY) ||
	                            s_proghwm_count != 0;
	const bool published = ns_m18_vm_shadow_active_flag != 0;
	if (!control_fired) {
		fprintf(stderr,
		        "[PROGRESS hwm] VOID: positive control \"any live 68k DR dispatch at a "
		        "legacy-JIT block entry\" never fired -- this is NOT a measurement of 0 "
		        "(the instrument is hosted only in the legacy-JIT lane; see "
		        "SheepShaver/tools/lane-visibility.json)\n");
		return;
	}
	fprintf(stderr, "[PROGRESS hwm=%u]%s (distinct 68k instruction PCs retired; "
	        "plumbing-immune guest-progress high-water mark)%s\n",
	        s_proghwm_count, s_proghwm_full ? " (table saturated)" : "",
	        published
	          ? "  [SCOPE: this run crossed [NW-VM-SHADOW] INSTALLED. The counter is "
	            "legacy-JIT-lane-only, so this is the mark AS OF THE PUBLISH and does "
	            "NOT track progress after it -- a flat or low value here is lane "
	            "routing, not a stalled guest.]"
	          : "");
}

static bool ns_progress_hwm_init(void) {
	const char *e = getenv("NS_M18_PROGRESS_HWM");
	s_proghwm_state = (e && e[0] == '0') ? 0 : 1;   // default ON
	if (s_proghwm_state) {
		s_proghwm_tbl = (uint32_t *)malloc((size_t)NS_PROGHWM_CAP * sizeof(uint32_t));
		if (s_proghwm_tbl) {
			memset(s_proghwm_tbl, 0xff, (size_t)NS_PROGHWM_CAP * sizeof(uint32_t));
			atexit(ns_progress_hwm_dump);
		} else {
			s_proghwm_state = 0;   // OOM -> disable rather than crash
		}
	}
	return s_proghwm_state != 0;
}

static inline __attribute__((always_inline)) bool ns_progress_hwm_enabled(void) {
	if (__builtin_expect(s_proghwm_state < 0, false))
		return ns_progress_hwm_init();
	return s_proghwm_state != 0;
}
#endif /* NS_ENABLE_DIAGNOSTICS */

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* Defined further down (the dispatch mask and region counters live there); declared here only
 * for ns_guest_ticks_fire, which the inline latch below calls. */
uint64_t ns_dispatch_observe_settle(void);
unsigned long long ns_jit_c_dispatches_completed(void);
double jit_elapsed_s(void);
#endif
/* The Ticks producer latch fired (ns_guest_ticks_record): publish producer reach for the
 * tick thread's handoff sampler (main_unix.cpp guest_clock_trace_sample, which still needs two
 * 60.15 Hz residual intervals before [GUEST-CLOCK] OWNER=guest), close the latch, and release
 * the NS_DOBS_GUEST_TICKS route bit through the ordinary settle (peek now reads it off).
 * Runs once per process on the CPU thread, inside the dispatcher, before the block runs, so
 * the clear is ordered before any later generated-code read of the mask on this thread.
 * [GUEST-CLOCK] producer-reached is the in-band receipt of WHEN (C dispatches completed
 * before this one, JIT seconds) and WHERE (bpc: the block whose entry saw the target); it is
 * not a clock-rate measurement. */
static __attribute__((noinline, cold)) void ns_guest_ticks_fire(uint32_t r24, uint32_t bpc)
{
	__atomic_store_n(&g_exc_consume_stats.ticks_guest60, 1u, __ATOMIC_RELAXED);
	s_guest_ticks_unseen = false;
	++s_guest_ticks_fires;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	const unsigned long long before = ns_jit_c_dispatches_completed();
	const uint64_t left = ns_dispatch_observe_settle();
	fprintf(stderr, "[GUEST-CLOCK] producer-reached r24=%08x bpc=%08x c_dispatches=%llu "
	        "jit_s=%.2f route_bit=%s (latch only; the tick thread claims ownership after two 60.15Hz intervals)\n",
	        r24, bpc, before, jit_elapsed_s(),
	        /* abandoned-earlier: the bound had already given the bit up, so probes were hiding
	         * entries and this C dispatch was the first one to reach the producer */
	        s_guest_ticks_route_abandoned ? "abandoned-earlier"
	          : ((left & NS_DOBS_GUEST_TICKS) ? "KEPT" : "released"));
	fflush(stderr);
#else
	(void)r24; (void)bpc;
#endif
}


static inline __attribute__((always_inline)) void
ns_guest_ticks_record(uint32_t r24, uint32_t bpc) {
	if (__builtin_expect(!s_guest_ticks_unseen, true)) return;
	const uint32_t target = g_guest_ticks_instruction_r24;
	if (__builtin_expect(target == 0 || r24 != target, true)) return;
	/* #483 reduced #390's translated-boundary counter to producer reach: cadence
	 * comes from low-memory Ticks minus named host writers. Validate and publish
	 * only the first exact target instead of census-taking every DR transition.
	 * Classic can run the same genuine 68k stream outside the NewWorld DR arena.
	 * Note: every published target is a low-ROM 68k PC, so ns_r24_plausible_68k
	 * holds for it and this guard admits ANY block entry (ROM, RAM, NK, arena)
	 * whose r24 equals the target; the latch observes C dispatches, not regions. */
	if (!(ns_dr_r24_live(bpc) || ns_r24_plausible_68k(r24))) return;
	ns_guest_ticks_fire(r24, bpc);
}

#if NS_ENABLE_DIAGNOSTICS
/* Caller (ns_progress_hwm_record) already checked ns_dr_r24_live(bpc) and r24 != s_proghwm_last. */
static __attribute__((noinline)) void ns_progress_hwm_record_armed(uint32_t r24) {
	s_proghwm_last = r24;
	if (s_proghwm_full) return;
	uint32_t mask = NS_PROGHWM_CAP - 1;
	uint32_t i = (r24 * 2654435761u) & mask; // Knuth multiplicative hash
	for (uint32_t probes = 0; probes < NS_PROGHWM_CAP; probes++) {
		uint32_t v = s_proghwm_tbl[i];
		if (v == NS_PROGHWM_EMPTY) { s_proghwm_tbl[i] = r24; s_proghwm_count++; return; }
		if (v == r24) return;                // already counted
		i = (i + 1) & mask;
	}
	s_proghwm_full = true;                   // full (never expected) -- freeze, stay monotonic
}
#endif /* NS_ENABLE_DIAGNOSTICS */

static inline __attribute__((always_inline)) void
ns_progress_hwm_record(uint32_t r24, uint32_t bpc) {
	ns_guest_ticks_record(r24, bpc);
#if NS_ENABLE_DIAGNOSTICS
	if (__builtin_expect(ns_dr_r24_live(bpc) && r24 != s_proghwm_last &&
	                     ns_progress_hwm_enabled(), false))
		ns_progress_hwm_record_armed(r24);
#endif
}

extern "C" void jit_profile_opcode_mix_json(char *buf, int bufsz) {
	if (!jit_profile_enabled || jit_profile_counts.empty()) {
		snprintf(buf, bufsz, "{\"enabled\":false,\"opcodes\":[]}");
		return;
	}
	// Aggregate counts by primary opcode (bits 0-5 of the PPC instruction)
	uint64_t opc_counts[64] = {0};
	for (const auto &p : jit_profile_counts) {
		uint32_t pc_addr = p.first;
		uint32_t opc = 0;
		if (pc_addr < RAMSize) {
			opc = ntohl(*(uint32_t*)(RAMBaseHost + pc_addr));
		} else if (pc_addr >= ROMBase && pc_addr < ROMBase + 0x500000 && ROMBaseHost) {
			opc = ntohl(*(uint32_t*)(ROMBaseHost + (pc_addr - ROMBase)));
		}
		int primary = (opc >> 26) & 0x3F;
		opc_counts[primary] += p.second;
	}

	// Sort by count descending
	struct OpcEntry { int opc; uint64_t count; };
	std::vector<OpcEntry> sorted;
	for (int i = 0; i < 64; i++) {
		if (opc_counts[i] > 0) sorted.push_back({i, opc_counts[i]});
	}
	std::sort(sorted.begin(), sorted.end(), [](const OpcEntry &a, const OpcEntry &b) { return a.count > b.count; });

	int pos = 0;
	pos += snprintf(buf + pos, bufsz - pos, "{\"enabled\":true,\"total\":%llu,\"opcodes\":[",
	                (unsigned long long)jit_profile_total);
	for (size_t i = 0; i < sorted.size() && pos < bufsz - 100; i++) {
		if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
		double pct = jit_profile_total > 0 ? (100.0 * sorted[i].count / jit_profile_total) : 0;
		// PPC primary opcode names (common ones)
		const char *name = "?";
		switch (sorted[i].opc) {
			case 14: name = "addi"; break;
			case 15: name = "addis"; break;
			case 16: name = "bc"; break;
			case 18: name = "b"; break;
			case 19: name = "cr/bclr/bcctr"; break;
			case 21: name = "rlwinm"; break;
			case 24: name = "ori"; break;
			case 28: name = "andi."; break;
			case 31: name = "alu/xo"; break;
			case 32: name = "lwz"; break;
			case 33: name = "lwzu"; break;
			case 34: name = "lbz"; break;
			case 36: name = "stw"; break;
			case 37: name = "stwu"; break;
			case 38: name = "stb"; break;
			case 40: name = "lhz"; break;
			case 42: name = "lha"; break;
			case 44: name = "sth"; break;
			case 46: name = "lmw"; break;
			case 47: name = "stmw"; break;
			case 48: name = "lfs"; break;
			case 50: name = "lfd"; break;
			case 52: name = "stfs"; break;
			case 54: name = "stfd"; break;
			case 59: name = "fp-single"; break;
			case 63: name = "fp-double"; break;
			case 4:  name = "altivec"; break;
			default: break;
		}
		pos += snprintf(buf + pos, bufsz - pos,
			"{\"opc\":%d,\"name\":\"%s\",\"count\":%llu,\"pct\":%.2f}",
			sorted[i].opc, name, (unsigned long long)sorted[i].count, pct);
	}
	pos += snprintf(buf + pos, bufsz - pos, "]}");
}

// Heat map: aggregate execution counts by 64K region
extern "C" void jit_profile_heatmap_json(char *buf, int bufsz) {
	if (!jit_profile_enabled || jit_profile_counts.empty()) {
		snprintf(buf, bufsz, "{\"enabled\":false,\"regions\":[]}");
		return;
	}
	std::unordered_map<uint32_t, uint64_t> region_counts;
	for (const auto &p : jit_profile_counts) {
		uint32_t region = p.first & 0xFFFF0000; // 64K alignment
		region_counts[region] += p.second;
	}
	std::vector<std::pair<uint32_t, uint64_t>> sorted(region_counts.begin(), region_counts.end());
	std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second > b.second; });

	int pos = 0;
	pos += snprintf(buf + pos, bufsz - pos, "{\"enabled\":true,\"total\":%llu,\"regions\":[",
	                (unsigned long long)jit_profile_total);
	for (size_t i = 0; i < sorted.size() && i < 50 && pos < bufsz - 100; i++) {
		if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
		double pct = jit_profile_total > 0 ? (100.0 * sorted[i].second / jit_profile_total) : 0;
		const char *label = "RAM";
		if (sorted[i].first >= ROMBase && sorted[i].first < ROMBase + 0x500000) label = "ROM";
		else if (sorted[i].first >= 0x50460000 && sorted[i].first < 0x50500000) label = "DR";
		pos += snprintf(buf + pos, bufsz - pos,
			"{\"base\":\"0x%08x\",\"count\":%llu,\"pct\":%.2f,\"label\":\"%s\"}",
			sorted[i].first, (unsigned long long)sorted[i].second, pct, label);
	}
	pos += snprintf(buf + pos, bufsz - pos, "]}");
}

// Returns top N blocks by time as JSON
extern "C" void jit_profile_time_get_json(char *buf, int bufsz, int top_n) {
	if (!jit_profile_enabled || jit_profile_time.empty()) {
		snprintf(buf, bufsz, "{\"enabled\":false,\"blocks\":[]}");
		return;
	}
	std::vector<std::pair<uint32_t, uint64_t>> sorted(jit_profile_time.begin(), jit_profile_time.end());
	std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
	if (top_n > (int)sorted.size()) top_n = sorted.size();
	if (top_n > 100) top_n = 100;

	uint64_t total_time = 0;
	for (const auto &p : jit_profile_time) total_time += p.second;

	int pos = 0;
	pos += snprintf(buf + pos, bufsz - pos,
		"{\"enabled\":true,\"totalTimeNs\":%.0f,\"blocks\":[", jit_ticks_to_ns(total_time));
	for (int i = 0; i < top_n && pos < bufsz - 200; i++) {
		if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
		double ns = jit_ticks_to_ns(sorted[i].second);
		double pct = total_time > 0 ? (100.0 * sorted[i].second / total_time) : 0;
		uint64_t count = jit_profile_counts.count(sorted[i].first) ? jit_profile_counts[sorted[i].first] : 0;
		double avg_ns = count > 0 ? ns / count : 0;
		pos += snprintf(buf + pos, bufsz - pos,
			"{\"pc\":\"0x%08x\",\"timeNs\":%.0f,\"pct\":%.2f,\"count\":%llu,\"avgNs\":%.1f}",
			sorted[i].first, ns, pct, (unsigned long long)count, avg_ns);
	}
	pos += snprintf(buf + pos, bufsz - pos, "]}");
}

extern "C" void jit_fallback_get_json(char *buf, int bufsz, int top_n) {
	if (!jit_profile_enabled || jit_fallback_counts.empty()) {
		snprintf(buf, bufsz, "{\"enabled\":false,\"total\":0,\"blocks\":[]}");
		return;
	}
	std::vector<std::pair<uint32_t, uint64_t>> sorted(jit_fallback_counts.begin(), jit_fallback_counts.end());
	std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
	if (top_n > (int)sorted.size()) top_n = sorted.size();
	if (top_n > 100) top_n = 100;

	int pos = 0;
	pos += snprintf(buf + pos, bufsz - pos, "{\"enabled\":true,\"total\":%llu,\"uniqueBlocks\":%zu,\"blocks\":[",
	                (unsigned long long)jit_fallback_total, jit_fallback_counts.size());
	for (int i = 0; i < top_n && pos < bufsz - 200; i++) {
		if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
		// Read the opcode at this PC for identification
		uint32_t opc = 0;
		uint32_t pc_addr = sorted[i].first;
		if (pc_addr < RAMSize) {
			opc = ntohl(*(uint32_t*)(RAMBaseHost + pc_addr));
		} else if (pc_addr >= ROMBase && pc_addr < ROMBase + 0x500000 && ROMBaseHost) {
			opc = ntohl(*(uint32_t*)(ROMBaseHost + (pc_addr - ROMBase)));
		}
		int primary = (opc >> 26) & 0x3F;
		int xo = (opc >> 1) & 0x3FF;
		pos += snprintf(buf + pos, bufsz - pos,
			"{\"pc\":\"0x%08x\",\"count\":%llu,\"opcode\":\"0x%08x\",\"primary\":%d,\"xo\":%d}",
			pc_addr, (unsigned long long)sorted[i].second, opc, primary, xo);
	}
	pos += snprintf(buf + pos, bufsz - pos, "]}");
}

// Returns the top N hot blocks as a JSON string for the Inspector
extern "C" void jit_profile_get_json(char *buf, int bufsz, int top_n) {
	if (!jit_profile_enabled || jit_profile_counts.empty()) {
		snprintf(buf, bufsz, "{\"enabled\":false,\"total\":0,\"blocks\":[]}");
		return;
	}
	// Sort by count descending
	std::vector<std::pair<uint32_t, uint64_t>> sorted(jit_profile_counts.begin(), jit_profile_counts.end());
	std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
	if (top_n > (int)sorted.size()) top_n = sorted.size();
	if (top_n > 100) top_n = 100;

	int pos = 0;
	pos += snprintf(buf + pos, bufsz - pos, "{\"enabled\":true,\"total\":%llu,\"uniqueBlocks\":%zu,\"blocks\":[",
	                (unsigned long long)jit_profile_total, jit_profile_counts.size());
	for (int i = 0; i < top_n && pos < bufsz - 100; i++) {
		if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
		double pct = jit_profile_total > 0 ? (100.0 * sorted[i].second / jit_profile_total) : 0;
		pos += snprintf(buf + pos, bufsz - pos,
			"{\"pc\":\"0x%08x\",\"count\":%llu,\"pct\":%.2f}",
			sorted[i].first, (unsigned long long)sorted[i].second, pct);
	}
	pos += snprintf(buf + pos, bufsz - pos, "]}");
}
/* Compile-time verification of the spcflags mask offset used by the JIT's
 * block-entry interrupt poll.  PPCR_SPCFLAGS in ppc-jit.cpp must match.
 * basic_spcflags has `uint32 mask` as its FIRST member, so
 * &spcflags == &spcflags.mask; the poll reads a W-word at this offset. */
static_assert(offsetof(powerpc_registers, spcflags) == 1056,
              "spcflags offset changed — update PPCR_SPCFLAGS in ppc-jit.cpp");
/* #3249: the AArch64 JIT reads and writes the XER fields as bytes at PPCR_XER_SO..CMP. */
static_assert(offsetof(powerpc_registers, xer) == 1028,
              "xer offset changed - update PPCR_XER_* in ppc-jit.cpp");
static_assert(sizeof(powerpc_xer_register) == 8,
              "XER layout changed - update PPCR_XER_* in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, xer) + powerpc_xer_register::compare_byte_offset() == 1032,
              "XER compare byte moved - update PPCR_XER_CMP in ppc-jit.cpp");
/* VRSAVE is directly loaded/stored by the AArch64 mfspr/mtspr codegen. */
static_assert(offsetof(powerpc_registers, vrsave) == 1036,
              "vrsave offset changed — update PPCR_VRSAVE in ppc-jit.cpp");
/* lwarx/stwcx. reservation fields, addressed by the JIT (P3a) via RSTATE+offset.
 * PPCR_RESERVE_VALID / PPCR_RESERVE_ADDR in ppc-jit.cpp must match. Checked for every
 * KPX_MAX_CPUS (#334): test_vcpu_register_layout.py compiles counts 1 and 2 against the
 * JIT's own constants. */
static_assert(offsetof(powerpc_registers, reserve_valid) == 1060,
              "reserve_valid offset changed — update PPCR_RESERVE_VALID in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, reserve_addr) == 1064,
              "reserve_addr offset changed — update PPCR_RESERVE_ADDR in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, msr) == 1224,
              "msr offset changed — update PPCR_MSR in ppc-jit.cpp");
/* #2337: the canonical scalar fatal arm reads these saved exception registers.
 * Pin their offsets so a layout edit cannot turn its diagnostic into garbage. */
static_assert(offsetof(powerpc_registers, gpr) == 0,
              "gpr offset changed - update PPCR_GPR in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, lr) == 1044,
              "lr offset changed - update PPCR_LR in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, ctr) == 1048,
              "ctr offset changed - update PPCR_CTR in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, pc) == 1052,
              "pc offset changed - update PPCR_PC in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, srr0) == 1152,
              "srr0 offset changed — update PPCR_SRR0 in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, srr1) == 1156,
              "srr1 offset changed — update PPCR_SRR1 in ppc-jit.cpp");
/* #2927 WP5 C2: the native SPRG and mfsr/mfsrin emitters address sprg[]/sr[] directly. */
static_assert(offsetof(powerpc_registers, sprg) == 1068,
              "sprg offset changed - update PPCR_SPRG0 in ppc-jit.cpp");
static_assert(offsetof(powerpc_registers, sr) == 1160,
              "sr offset changed - update PPCR_SR0 in ppc-jit.cpp");
/* Keep all later architectural state after the JIT-addressed prefix. */
static_assert(offsetof(powerpc_registers, high_bat) == offsetof(powerpc_registers, msr) + sizeof(uint32),
              "high_bat must remain immediately after msr");
static_assert(offsetof(powerpc_registers, dsisr) == offsetof(powerpc_registers, high_bat) + sizeof(uint32) * 16,
              "DSISR/DAR must follow every JIT-addressed field");
static_assert(offsetof(powerpc_registers, dar) == offsetof(powerpc_registers, dsisr) + sizeof(uint32),
              "DAR must remain adjacent to DSISR in the non-JIT tail");
static_assert(offsetof(powerpc_registers, hid0) == offsetof(powerpc_registers, dar) + sizeof(uint32),
              "HID0 must stay in the non-JIT tail (the JIT bridges SPR 1008 to the interpreter)");
/* #3239: native saturating AltiVec emitters set sticky VSCR[SAT] directly at PPCR_VSCR. */
static_assert(offsetof(powerpc_registers, vscr) == 1304,
              "vscr offset changed - update PPCR_VSCR in ppc-jit.cpp");
static_assert(sizeof(powerpc_vscr) == 4,
              "powerpc_vscr layout changed - update PPCR_VSCR accesses in ppc-jit.cpp");
/* #36 GO #3: Host RAS software ring offsets in RSTATE (zero SP drift). */
static_assert(offsetof(powerpc_registers, ras_top) == 1308,
              "ras_top offset changed - update PPC_JIT_PPCR_RAS_TOP in ppc-jit.h");
static_assert(offsetof(powerpc_registers, ras_ring) == 1312,
              "ras_ring offset changed - update PPC_JIT_PPCR_RAS_RING in ppc-jit.h");
static_assert(sizeof(powerpc_registers::jit_ras_entry) == 32 &&
              offsetof(powerpc_registers::jit_ras_entry, guest_ret_pc) == 0 &&
              offsetof(powerpc_registers::jit_ras_entry, host_x30) == 8 &&
              offsetof(powerpc_registers::jit_ras_entry, xl_epoch_mode) == 16,
              "jit_ras_entry layout changed - update emit_host_ras_* in ppc-jit.cpp");

#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/ucontext.h>
double jit_elapsed_s(void) {
	static struct timespec t0 = {0,0};
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	if (t0.tv_sec == 0) t0 = t;
	return (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) * 1e-9;
}
/* #1404 TIMED RAM BINDING BEGIN -- extracted by the focused source fixture. */
#include "timed_ram_dump.h"
static NsTimedRamDump s_timed_ram;
static pthread_mutex_t s_timed_ram_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_t s_timed_ram_owner;
static unsigned s_timed_ram_pending;
static void ns_timed_ram_arm(void) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
    pthread_mutex_lock(&s_timed_ram_lock);
    if(!s_timed_ram.configured) {
        s_timed_ram_owner=pthread_self();
        s_timed_ram.arm(getenv("NS_JIT_MEMDUMP_AT"),getenv("NS_JIT_MEMDUMP_PATH"));
        __atomic_store_n(&s_timed_ram_pending,s_timed_ram.pending,__ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&s_timed_ram_lock);
#endif
}
static void ns_timed_ram_check(unsigned lane,double elapsed) {
    if(!__atomic_load_n(&s_timed_ram_pending,__ATOMIC_ACQUIRE))return;
    pthread_mutex_lock(&s_timed_ram_lock);
    if(!pthread_equal(s_timed_ram_owner,pthread_self())) {
        if(s_timed_ram.pending)fprintf(stderr,"[TIMED-RAM] UNMEASURED reason=non-owner-thread no-file-attempt=1\n");
        s_timed_ram.pending=false;
    } else s_timed_ram.check(lane,elapsed,RAMBaseHost,RAMSize);
    __atomic_store_n(&s_timed_ram_pending,s_timed_ram.pending,__ATOMIC_RELEASE);
    pthread_mutex_unlock(&s_timed_ram_lock);
}
/* #1404 TIMED RAM BINDING END */
/* One cached engine decision shared by native dispatch and interpreter fallback.
 * Duplicating or block-scoping this check previously put #722's heartbeat guard
 * on the wrong site while leaving the intended site unable to inspect it. */
static bool jit_runtime_enabled(void)
{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	static const char *jit_env = getenv("NS_USE_JIT");
	static const bool enabled =
	    !(jit_env && jit_env[0] == '0' && jit_env[1] == '\0');
	return enabled;
#else
	return true;
#endif
}
static bool jit_heartbeat_enabled(void)
{
	/* Cache one exact process-wide decision so JIT and interpreter fallback
	 * cannot disagree about whether periodic observability is intentionally off. */
	static const char *quiet_env = getenv("NS_JIT_NO_HEARTBEAT");
	static const bool enabled = hb_output_enabled_from_quiet_env(quiet_env);
	return enabled;
}
static FILE *jit_log_file = nullptr;
/* Open the diagnostic log.
 *
 * Path resolution:
 *   - NS_JIT_DIAG_LOG, if set and non-empty, is used verbatim (no symlink touched).
 *   - Otherwise a per-instance file /tmp/jit_diag.<YYYYMMDD-HHMMSS>.<pid>.log is
 *     created and the stable alias /tmp/jit_diag.log is re-pointed (symlink) at it.
 *
 * WHY per-instance files: the default used to be a single shared /tmp/jit_diag.log
 * opened with "w", so ANY concurrent SheepShaver process reaching a heartbeat would
 * truncate another instance's log mid-run — silently corrupting a concurrent
 * boot-time measurement.  Timestamp+pid naming makes each run's log unique; the
 * symlink keeps `tail -f /tmp/jit_diag.log` and jit-analyze.py defaults working.
 * Note: harness test vectors (NS_TEST_HEX) exit in milliseconds and never reach
 * the first 5s heartbeat, so they never create log files. */
static void jit_diag_log_open(void) {
	if (jit_log_file) return;
	const char *path = getenv("NS_JIT_DIAG_LOG");
	char ts_path[128];
	bool make_link = false;
	if (!path || !*path) {
		time_t now = time(NULL);
		struct tm tmv;
		localtime_r(&now, &tmv);
		snprintf(ts_path, sizeof(ts_path), "/tmp/jit_diag.%04d%02d%02d-%02d%02d%02d.%d.log",
		         tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
		         tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)getpid());
		path = ts_path;
		make_link = true;
	}
	jit_log_file = fopen(path, "w");
	fprintf(stderr, "[JIT] diagnostic log: %s\n", path);
	if (jit_log_file && make_link) {
		/* Refresh the latest-run alias.  unlink() also replaces a stale regular
		 * file left behind by a pre-symlink build.  Failure is non-fatal: the
		 * real log still works, only the convenience alias is lost. */
		unlink("/tmp/jit_diag.log");
		if (symlink(path, "/tmp/jit_diag.log") != 0)
			fprintf(stderr, "[JIT] warning: could not update /tmp/jit_diag.log symlink: %s\n",
			        strerror(errno));
	}
}
/* Notable events (init, interrupts, stuck, flush) → stderr */
#define JIT_LOG(fmt, ...) fprintf(stderr, "[JIT %.2fs] " fmt "\n", jit_elapsed_s(), ##__VA_ARGS__)
/* Verbose events (heartbeat, per-interrupt detail) → file only */
#define JIT_FLOG(fmt, ...) do { if (jit_log_file) { fprintf(jit_log_file, "[JIT %.2fs] " fmt "\n", jit_elapsed_s(), ##__VA_ARGS__); } } while(0)
#endif

#if PPC_PROFILE_GENERIC_CALLS
uint32 powerpc_cpu::generic_calls_count[PPC_I(MAX)];
static int generic_calls_ids[PPC_I(MAX)];
const int generic_calls_top_ten = 20;

int generic_calls_compare(const void *e1, const void *e2)
{
	const int id1 = *(const int *)e1;
	const int id2 = *(const int *)e2;
	return powerpc_cpu::generic_calls_count[id2] - powerpc_cpu::generic_calls_count[id1];
}
#endif

#if PPC_PROFILE_REGS_USE
int register_info_compare(const void *e1, const void *e2)
{
	const powerpc_cpu::register_info *ri1 = (powerpc_cpu::register_info *)e1;
	const powerpc_cpu::register_info *ri2 = (powerpc_cpu::register_info *)e2;
	return ri2->count - ri1->count;
}
#endif

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* Inline interpreter-call bridge for the AArch64 JIT (dyngen do_generic
 * equivalent).
 *
 * When the JIT hits an opcode it cannot compile natively (compile_one returns
 * false), instead of marking the block incomplete it emits an inline call to
 * this function for that one instruction.  The bridge decodes and executes the
 * single PPC instruction through the *same* interpreter handler the interpreter
 * loop uses (decode()->execute()), keeping the block "complete" and avoiding the
 * mixed JIT/interpreter execution of the same PC that corrupts the ROM's 68k
 * emulator.  See docs/superpowers/research/2026-06-02-dyngen-mechanisms.md GAP 3.
 *
 * s_active_cpu is set at the top of powerpc_cpu::execute(): the JIT only ever
 * runs from inside execute(), single-threaded, on one cpu object across nested
 * execute_depth calls, so it is always valid when the bridge fires.  The JIT
 * passes the regs pointer (RSTATE/x20), not the cpu object, and regs_ptr() has
 * no back-pointer to the cpu, so we recover the cpu this way rather than from
 * the regs pointer. */
static powerpc_cpu *s_active_cpu = NULL;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
extern "C" const void *ns_ppc_active_cache_range_ptr = NULL;
#endif

/* ---- #1151 NS_M18_ATA_CALLER: architectural register snapshot -------------
 *
 * The ATA MMIO write handler in main_unix.cpp runs synchronously on the guest
 * execution thread, so s_active_cpu is the cpu that issued the store.  This
 * shim copies the ARCHITECTURAL register file (the same powerpc_registers both
 * engines write back to), which makes it engine-blind: it is not a JIT-only
 * observation site.  It is read-only and returns 0 rather than dereferencing a
 * torn-down cpu, so a caller can distinguish "no data" from "zeros".
 *
 * CAVEAT the consumer must honour: the AArch64 JIT has a register allocator, so
 * inside a block a GPR may live only in a host register and the architectural
 * copy can be STALE.  The consumer therefore carries an intrinsic per-record
 * positive control (r28 == the taskfile base, r0 low byte == the command byte)
 * and refuses to read any record that fails it. */
void powerpc_cpu::ns_m18_arch_snapshot(uint32 *gprs_out, uint32 *lr_out,
                                       uint32 *ctr_out, uint32 *pc_out) const
{
	const powerpc_registers &r = regs();
	if (gprs_out) for (int i = 0; i < 32; i++) gprs_out[i] = r.gpr[i];
	if (lr_out)  *lr_out  = r.lr;
	if (ctr_out) *ctr_out = r.ctr;
	if (pc_out)  *pc_out  = r.pc;
}

extern "C" int ns_m18_active_arch_snapshot(uint32_t *gprs_out, uint32_t *lr_out,
                                           uint32_t *ctr_out, uint32_t *pc_out)
{
	if (s_active_cpu == NULL) return 0;
	s_active_cpu->ns_m18_arch_snapshot((uint32 *)gprs_out, (uint32 *)lr_out,
	                                   (uint32 *)ctr_out, (uint32 *)pc_out);
	return 1;
}

/* ---- In-memory execution trace ring (NS_JIT_TRACE_RING=1) -----------------
 *
 * Zero-I/O execution history for crash diagnosis.  Every JIT block execution,
 * interpreter block entry, and inline interpreter call is recorded into a
 * fixed-size ring (~20 stores per record — boot speed is essentially
 * unaffected, unlike NS_JIT_TRACE's fprintf+fflush per block).  The SIGSEGV
 * crash handler (sheepshaver_glue.cpp) calls ppc_jit_dump_trace_ring() to
 * write the ring to /tmp/ns_jit_ring.txt, giving the exact block-execution
 * history leading up to a deterministic crash.
 *
 * Record types:
 *   'J' — JIT block executed; from_pc/to_pc = block entry/exit, registers AFTER
 *   'I' — interpreter block entered; from_pc = entry PC, registers BEFORE
 *   'C' — inline interpreter call; from_pc = instruction PC, registers BEFORE
 *
 * Register fields use the ROM 68k (DR) emulator's conventions:
 *   r24 = 68k PC, r27 = opcode, r29 = handler address,
 *   a[0..7] = PPC r16..r23 = 68k A0..A7 (a7 = 68k stack pointer). */
struct jit_ring_rec {
	uint32 from_pc, to_pc;
	uint32 r1;  /* 68k A7 (stack pointer) in the DR emulator convention */
	uint32 r24, r27, r29, lr, ctr, cr;
	uint32 a[8];
	uint32 d[8];  /* 68k D0-D7 = PPC r8-r15 in the DR emulator */
	uint32 opcode;
	char   type;
};
/* Default 256K records. NS_RING_WINDOW=0xN (instrument-batch item 1) overrides
 * the ring CAPACITY (records; rounded up to a power of two, clamped to
 * [0x1000, 0x800000]). Retention math: the dump shows the last min(idx, size)
 * records, so a record #R is retained at crash record #C iff C - R < size.
 * The DSAT-wall boot crashes at idx ~4.48M with the desync window at ~3.39M —
 * a lookback of ~1.09M records: the default 0x40000 (256K) misses by ~830K,
 * 0x100000 (1M) still misses by ~40K, 0x200000 (2M) is the smallest power of
 * two that retains it (~1.0M margin). Memory: sizeof(jit_ring_rec)=108 B/record
 * (0x200000 ~= 226 MB, 0x400000 ~= 453 MB) — pair big windows with
 * NS_RING_DUMP_FROM to keep the dump file readable. */
#define JIT_RING_SIZE_DEFAULT 0x40000  /* 256K records; power of 2 */
static uint32 jit_ring_size = JIT_RING_SIZE_DEFAULT;
static uint32 jit_ring_mask = JIT_RING_SIZE_DEFAULT - 1;
static jit_ring_rec *jit_ring = NULL;
static uint32 jit_ring_idx = 0;

extern "C" void ppc_jit_dump_trace_ring(void); /* defined below; used by the trigger */

/* ---- Boot-time region profiling ----
 *
 * WHY: JIT boot takes 10-22+ min vs ~10s for the interpreter, yet the JIT executes
 * blocks faster per-block.  That means either (a) the guest executes far more
 * instructions under JIT, or (b) per-block/transition overhead dominates.  The DR
 * (68k) emulator at ROM+0x460000..+0x500000 is NOT JIT-compilable, so JIT-mode boot
 * ping-pongs between JIT code (nanokernel/RAM) and interpreted code (DR emulator).
 * These counters measure the work split and the transition rate in BOTH modes so
 * the two can be compared directly.
 *
 * Logged by the heartbeat every ~5s as:
 *   [JIT ...]    jNK=n jDR=n jRAM=n | iNK=n iDR=n iRAM=n | j2i=n i2j=n
 *   [INTERP ...] iNK=n iDR=n iRAM=n        (pure interpreter mode, NS_USE_JIT=0)
 *
 * Region key: NK = nanokernel+toolbox ROM (JIT-compilable), DR = 68k DR emulator
 * (interpreter-only, STATIC ROM window only -- see ARN below), RAM = guest RAM
 * (JIT-compilable), ARN = the HEAVY/LLE relocated 68k-DR arena (0x68000000-
 * 0x68100000; see ARN note below), OTH = everything else (wild/unexpected PCs;
 * the OTH-region anomaly check in jit-heartbeat.hpp keys off this bucket, so it
 * must stay the "unexpected" catch-all, not a home for expected-but-uncategorized
 * execution).
 *
 * ARN note (diagnostics hygiene, #324 side quest): on HEAVY, the DR emulator does
 * NOT run at the static ROM window above -- it runs RELOCATED to the arena
 * 0x68000000-0x68100000. Before this fix that relocated execution fell through to
 * the OTH catch-all, so jDR was ALWAYS 0 on HEAVY (misleadingly reading as "the DR
 * emulator never ran") and the OTH-region anomaly check fired constantly on
 * ordinary boots (100% of the DR emulator's legitimate execution miscounted as
 * "wild PC"). Giving the arena its own bucket fixes both: jDR keeps its ORIGINAL
 * meaning (static-window DR execution, still 0 on HEAVY -- that's correct, HEAVY
 * doesn't use that window), and jARN carries the HEAVY DR-arena liveness signal
 * the DR execution actually reachable from OTH is no longer conflated with genuine
 * wild-PC excursions. */
enum { RGN_NK = 0, RGN_DR = 1, RGN_RAM = 2, RGN_OTH = 3, RGN_ARN = 4 };
static uint64 rgn_jit_blocks[5];     /* JIT-executed blocks, by block entry PC */
/* #2927 C4 3a: C dispatches completed so far (the [READY-WORK] blocks= sum), for the one-shot
 * [GUEST-CLOCK] producer-reached receipt. */
unsigned long long ns_jit_c_dispatches_completed(void)
{
	unsigned long long n = 0;
	for (unsigned i = 0; i < sizeof rgn_jit_blocks / sizeof rgn_jit_blocks[0]; ++i)
		n += rgn_jit_blocks[i];
	return n;
}
static uint64 rgn_interp_blocks[5];  /* interpreter-executed blocks, by block entry PC */
/* #2847 PK-0: the newclassic halt prints these as a final heartbeat, because
 * a halt inside the first 5 s would otherwise leave no heartbeat line at all. */
extern "C" void ns_jit_region_block_counts(uint64_t out[5], uint32_t *hwm)
{
	for (int i = 0; i < 5; i++)
		out[i] = __atomic_load_n(&rgn_jit_blocks[i], __ATOMIC_RELAXED);
#if NS_ENABLE_DIAGNOSTICS
	if (hwm) *hwm = s_proghwm_count;
#else
	if (hwm) *hwm = 0;
#endif
}
static uint64 rgn_jit_to_interp;     /* JIT dispatch fell through to interpreter */
/* #2871 NS_READY_CPU: set by emul_op.cpp at [READY]; the dispatch loop prints [READY-WORK]. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* #2871 perf2 NS_JIT_COMPILE_CENSUS (ppc-jit.cpp): invalidation-source tag and READY report. */
extern "C" { extern unsigned g_jit_census_inval_src; void ppc_jit_compile_census_report(const char *when); }
extern "C" void ppc_jit_aarch64_indirect_lookup_report(const char *when);   /* #2927 C4 stage 2 */
extern "C" int ppc_jit_aarch64_indirect_lookup_hb(char *buf, size_t n);  /* #2927 C4 stage 2 */
extern "C" int ppc_jit_aarch64_fastpath_hb(char *buf, size_t n);          /* #3110 [JIT-FASTPATH] */
#endif
extern "C" { volatile int g_ready_work_pending = 0; }
static uint64 rgn_interp_to_jit;     /* interpreter loop handed off to JIT */

/*
 * #1151 RATE CHANNEL accessor.  The host 60 Hz tick thread samples this once a
 * second to publish "guest blocks retired per HOST second" beside the tick-delivery
 * lateness receipt, because those are two DIFFERENT coupling channels between host
 * load and the guest (see docs/newworld-boot/I1151-TIMING-DONOR-STUDY.md sec 4.2):
 * jitter moves WHEN the guest is interrupted; rate moves HOW MUCH guest work happens
 * between two interrupts.  A dropped-tick counter can read a comfortable zero while
 * the guest is being starved on the rate channel.
 *
 * DOMAIN, stated so it cannot be widened: this is the count of PPC block dispatches
 * seen by the DIAG REGION PROFILER -- both the JIT and the interpreter lanes, summed
 * over all five regions.  It is NOT an instruction count and it is NOT a claim to
 * cover every execution lane in the process.  Its purpose is a RATIO between two
 * arms of the same binary, not an absolute.
 *
 * Read cross-thread with relaxed atomics: these are ordinary counters incremented on
 * the CPU thread, so a sample can miss a concurrent increment.  For a per-second rate
 * over millions of blocks that is noise far below the effect being measured, and no
 * lock is taken on the hot path -- deliberately, since adding one would be exactly the
 * observer perturbation this instrument exists to avoid.
 */
/* #1621 S0 reconciliation reads (ppc-execute.cpp ns_fl_report): the always-on
 * counters the fetch census is placed beside. */
extern "C" uint64_t ns_fl_interp_blocks_total(void)
{
	uint64_t t = 0;
	for (int i = 0; i < 5; i++)
		t += __atomic_load_n(&rgn_interp_blocks[i], __ATOMIC_RELAXED);
	return t;
}
extern "C" uint64_t ns_fl_arena_work_interp_insn(void)
{
	return ns_arena_work::counters()[ns_arena_work::LANE_INTERP_INSN];
}
extern "C" uint64_t ns_fl_arena_work_ijit(void)
{
	return ns_arena_work::counters()[ns_arena_work::LANE_IJIT];
}
extern "C" uint64_t SheepGuestWorkBlocks(void)
{
	uint64_t t = 0;
	for (int i = 0; i < 5; i++) {
		t += __atomic_load_n(&rgn_jit_blocks[i], __ATOMIC_RELAXED);
		t += __atomic_load_n(&rgn_interp_blocks[i], __ATOMIC_RELAXED);
	}
	return t;
}

/*
 * #1938 Stage A: the NS_DETLOG ordinal source (contract: ns_detlog.h "THE ORDINAL").
 *
 * WHY (technical): a determinism diff must key its records by something that advances with
 * the executed guest path, not with wall time.  These four counters already exist and are
 * written only on the CPU thread: the diag-region profiler's legacy-JIT and cached-interpreter
 * block counts (summed over regions, as SheepGuestWorkBlocks does) and ns_arena_work's
 * do_instruction_jit and do_interpret counts.  Reading them adds no hot-path work.
 * WHY (plain): if the key were a clock, two runs that executed the same instructions at
 * different speeds would never line up.
 *
 * NOT established: that these counters are a pure function of the guest path.  The legacy
 * count is dispatcher RETURNS, and an asynchronous spcflags bit forces a chained block back
 * to the dispatcher, so a host-timed flag can move it without the guest seeing anything; the
 * diff tool keys on (kind, pc) and treats the ordinal as an annotation.  Called from other threads it is an approximate,
 * relaxed read.
 */
extern "C" void ns_detlog_read_cpu_ordinals(uint64_t out[NS_DETLOG_NORD])
{
	uint64_t jit = 0, cached = 0;
	for (int i = 0; i < 5; i++) {
		jit += __atomic_load_n(&rgn_jit_blocks[i], __ATOMIC_RELAXED);
		cached += __atomic_load_n(&rgn_interp_blocks[i], __ATOMIC_RELAXED);
	}
	uint64_t aw[ns_arena_work::LANE_N];
	ns_arena_work::snapshot(aw);
	out[0] = jit;
	out[1] = cached;
	out[2] = aw[ns_arena_work::LANE_IJIT];
	out[3] = aw[ns_arena_work::LANE_INTERP_INSN];
}

/* ---- NS_INTERP_PCHIST (default-OFF, #421): top interpreted block-entry PCs ----
 *
 * The 5s [INTERP] heartbeat prints ONE sampled PC. That cannot tell a region
 * that is merely EXECUTING from one that is SPINNING -- and ADDRESS-CODEX warns
 * exactly this about the 0x00f2xxxx NK band ("sampling this PC only means the
 * scheduler is running, true in MANY states"). A histogram over every dispatched
 * block can, and turns "the NK band is hot" into a named loop with a share.
 *
 * Open-addressed PC -> count table; ties to the interpreter dispatch site so it
 * counts dispatches, not samples. Off = one predicted-not-taken branch. */
#define IPCH_SLOTS 4096
static uint32 ipch_pc[IPCH_SLOTS];
static uint64 ipch_n[IPCH_SLOTS];
static uint64 ipch_total, ipch_missed;
static int    ipch_on = -1;

/* NS_INTERP_PCHIST_WATCH=hexpc[,hexpc...] -- report these PCs' counts regardless of
 * rank. A decision leg executed once per ~10M spin iterations never reaches the top
 * 20, but its count is exactly what says WHICH branch the guest took. */
static void ipch_dump_watch(void)
{
	const char *w = getenv("NS_INTERP_PCHIST_WATCH");
	if (!w || !w[0])
		return;
	char buf[512];
	strncpy(buf, w, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = 0;
	for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
		uint32 pc = (uint32)strtoul(tok, NULL, 16);
		uint64 n = 0;
		uint32 h = ((pc >> 2) * 2654435761u) >> 20;
		for (int probe = 0; probe < 8; probe++) {
			uint32 i = (h + probe) & (IPCH_SLOTS - 1);
			if (ipch_n[i] && ipch_pc[i] == pc) { n = ipch_n[i]; break; }
			if (ipch_n[i] == 0) break;
		}
		fprintf(stderr, "[INTERP-PCHIST] watch pc=%08x %llu\n",
		        pc, (unsigned long long)n);
	}
}

/* ---- NS_IDLE_R31 (default-OFF, #421): watch a GPR at one interpreted PC ----
 *
 * The idle task's countdown runs 519M times with its only reload never firing,
 * which says r31 holds a value it should not. This measures that value AT THE
 * SITE THAT DECREMENTS IT rather than inferring it from the iteration count:
 * first samples, range, and -- the discriminating one -- how often the value
 * goes UP, which can only mean a write from outside the loop.
 *
 *   NS_IDLE_R31=<hexpc>[:<gpr>]     default gpr 31 */
#define IR31_MAX 6
static int      ir31_on = -1;
static int      ir31_n;
static uint32   ir31_pc[IR31_MAX];
static int      ir31_reg = 31;
static uint64   ir31_hits[IR31_MAX], ir31_rises[IR31_MAX];
static uint32   ir31_first[IR31_MAX][8];
static int      ir31_nfirst[IR31_MAX];
static uint32   ir31_min[IR31_MAX], ir31_max[IR31_MAX], ir31_last[IR31_MAX];
static bool     ir31_have_last[IR31_MAX];

/* ---- NS_IDLE_MEM (default-OFF, #421): guest word at gpr+off, at a block entry ----
 *
 * Discriminates the two live explanations for the idle task's lost r31:
 *   (C) the NK's restore `lwz r31,0x1fc(r6)` does not take effect, so r31 keeps
 *       the SPRG3 value the power service parked in it; versus
 *   (F) the interrupt taken during the nap re-snapshots live registers into the
 *       task's save area, so the slot legitimately HOLDS the pointer and the
 *       restore faithfully reloads it.
 * Reading the slot AT the restore's block entry separates them: slot==0 with a
 * pointer arriving back in the idle task means (C); slot==pointer means (F).
 *
 * Reads guest memory on the interpreter dispatch path, so unlike
 * NS_JIT_WATCH_ADDR it has no ring-recorder blind spot (that blindness made an
 * earlier attempt report zero writes from a store that demonstrably runs).
 *
 *   NS_IDLE_MEM=<hexpc>:r<N>+<hexoff>[;...]      up to 4 specs
 */
#define IMEM_MAX 4
static int    imem_on = -1, imem_n;
static uint32 imem_pc[IMEM_MAX], imem_off[IMEM_MAX];
static int    imem_reg[IMEM_MAX];
static uint64 imem_hits[IMEM_MAX], imem_zero[IMEM_MAX], imem_mmio[IMEM_MAX];
static uint32 imem_first[IMEM_MAX][8], imem_addr0[IMEM_MAX], imem_last[IMEM_MAX];
static int    imem_nfirst[IMEM_MAX];

static void imem_dump(void)
{
	if (imem_on <= 0)
		return;
	for (int k = 0; k < imem_n; k++) {
		fprintf(stderr, "[IDLE-MEM] pc=%08x [r%d+0x%x] hits=%llu zero=%llu nonzero=%llu "
		        "mmio_refused=%llu addr0=0x%08x last=0x%08x\n",
		        imem_pc[k], imem_reg[k], imem_off[k],
		        (unsigned long long)imem_hits[k], (unsigned long long)imem_zero[k],
		        (unsigned long long)(imem_hits[k] - imem_zero[k] - imem_mmio[k]),
		        (unsigned long long)imem_mmio[k], imem_addr0[k], imem_last[k]);
		fprintf(stderr, "[IDLE-MEM]   first:");
		for (int i = 0; i < imem_nfirst[k]; i++)
			fprintf(stderr, " 0x%08x", imem_first[k][i]);
		fprintf(stderr, "\n");
	}
}

static void ir31_dump(void)
{
	if (ir31_on <= 0)
		return;
	for (int k = 0; k < ir31_n; k++) {
		if (!ir31_hits[k]) {
			fprintf(stderr, "[IDLE-R31] pc=%08x r%d hits=0\n", ir31_pc[k], ir31_reg);
			continue;
		}
		fprintf(stderr, "[IDLE-R31] pc=%08x r%d hits=%llu rises=%llu "
		        "min=0x%08x max=0x%08x last=0x%08x\n",
		        ir31_pc[k], ir31_reg, (unsigned long long)ir31_hits[k],
		        (unsigned long long)ir31_rises[k], ir31_min[k], ir31_max[k], ir31_last[k]);
		fprintf(stderr, "[IDLE-R31]   first:");
		for (int i = 0; i < ir31_nfirst[k]; i++)
			fprintf(stderr, " 0x%08x", ir31_first[k][i]);
		fprintf(stderr, "\n");
	}
}

static void ipch_dump(void)
{
	if (ipch_on <= 0 || !ipch_total)
		return;
	ipch_dump_watch();
	/* Top 20 by count -- selection sort over a 4K table, once, at exit. */
	fprintf(stderr, "[INTERP-PCHIST] dispatches=%llu uncounted=%llu (table full)\n",
	        (unsigned long long)ipch_total, (unsigned long long)ipch_missed);
	bool used[IPCH_SLOTS] = { false };
	for (int rank = 0; rank < 20; rank++) {
		int best = -1;
		for (int i = 0; i < IPCH_SLOTS; i++)
			if (ipch_n[i] && !used[i] && (best < 0 || ipch_n[i] > ipch_n[best]))
				best = i;
		if (best < 0)
			break;
		used[best] = true;
		fprintf(stderr, "[INTERP-PCHIST] #%-2d pc=%08x %12llu (%5.2f%%)\n",
		        rank + 1, ipch_pc[best], (unsigned long long)ipch_n[best],
		        100.0 * (double)ipch_n[best] / (double)ipch_total);
	}
}

static inline void ipch_record(uint32 pc)
{
	uint32 h = ((pc >> 2) * 2654435761u) >> 20;
	for (int probe = 0; probe < 8; probe++) {
		uint32 i = (h + probe) & (IPCH_SLOTS - 1);
		if (ipch_n[i] == 0) {          /* free slot: claim it */
			ipch_pc[i] = pc;
			ipch_n[i] = 1;
			ipch_total++;
			return;
		}
		if (ipch_pc[i] == pc) {
			ipch_n[i]++;
			ipch_total++;
			return;
		}
	}
	ipch_missed++;                     /* report rather than silently truncate */
	ipch_total++;
}

static inline int rgn_classify(uint32 pc) {
	/* ROMBase is 0x50000000 on this port; DR emulator at ROM+0x460000..+0x500000
	 * (static window; paravirtual profile / any non-relocated boot). HEAVY/LLE
	 * relocates the DR emulator to the arena 0x68000000-0x68100000 (see ARN note
	 * above) -- classify that window as ARN, not OTH, BEFORE the OTH catch-all. */
	if (pc < 0x50000000) return RGN_RAM;
	if (pc < 0x50460000) return RGN_NK;
	if (pc < 0x50500000) return RGN_DR;
	if (pc >= 0x68000000 && pc < 0x68100000) return RGN_ARN;
	return RGN_OTH;
}

static void jit_ring_init_once(void) {
	static bool done = false;
	if (done) return;
	done = true;
	const char *e = getenv("NS_JIT_TRACE_RING");
	if (e && *e == '1') {
		// NS_RING_WINDOW=0xN: ring-capacity override (see retention math above).
		const char *w = getenv("NS_RING_WINDOW");
		if (w && *w) {
			uint32 req = (uint32)strtoul(w, NULL, 0);
			if (req) {
				uint32 sz = 0x1000;            // min 4K records
				while (sz < req && sz < 0x800000) sz <<= 1;  // pow2, max 8M records
				jit_ring_size = sz;
				jit_ring_mask = sz - 1;
				fprintf(stderr, "[RING] NS_RING_WINDOW=%s: trace ring %u records (%u MB)\n",
				        w, jit_ring_size,
				        (uint32)(((uint64)jit_ring_size * sizeof(jit_ring_rec)) >> 20));
			}
		}
		jit_ring = (jit_ring_rec *)calloc(jit_ring_size, sizeof(jit_ring_rec));
	}
}

// Test startup only: reuse the real ring/C recorder without adding a second
// production observer callback or per-bridge test branch.
extern "C" void ns_test_copy_call_ring_init() {
    const char *test=getenv("NS_TEST_COPY_CALL_HOOK");
    const char *harness=getenv("NS_TEST_JIT");
    if(test && !strcmp(test,"1") && harness &&
       (!strcmp(harness,"0") || !strcmp(harness,"1"))) jit_ring_init_once();
}

/* WP5 C1: file scope (was function-static) so ns_dispatch_observe_peek() can
 * read it without resolving it; the latch below is unchanged. */
static int s_m18_block_observers_state = -1;
bool ns_m18_block_observers_armed(void) {
	int &state = s_m18_block_observers_state;
	if (__builtin_expect(state < 0, false)) {
		static const char *const gates[] = {
			"NS_M18_EXIT_TO_SHELL_TRACE",
			"NS_DR_R24_RING", "NS_DR_R24_STREAM", "NS_DR_R24_OPCODE_STREAM",
			"NS_DR_R24_ALLOC_SNAPSHOT",
			"NS_DR_A7_TRACE", "NS_M18_REACH",
			"NS_M18_VM_POSTPUBLISH_CONTINUATION_TUPLE",
			"NS_M18_POST_SWEEP_CALLER",
			"NS_M18_SELECTOR12_NORMALIZE",
			"NS_M18_NR_DUMP", "NS_M18_WILDTRAP",
			"NS_M18_EXC_TRAP", "NS_M18_NULLTARGET",
			"NS_M18_NDRV_TRACE", "NS_M18_NR_TRAP", "NS_M18_CFM_CONNECT",
			"NS_M18_NRLIB_PEF_FINALIZE",
			"NS_M18_GSL_CENSUS",        // #480: by-name GetSharedLibrary census
			"NS_M18_DRIVER_IRQ_CENSUS", // #331: DriverServices handler-tuple API calls
			"NS_M18_V0213_INTERRUPT_ATTACH",
			"NS_M18_SNAP68K",
			"NS_M18_TRACE_68K",
			"NS_M18_NR_DEMAND", "NS_M18_PROBE68K_MEM", "NS_M18_BOOTSTATE",
			"NS_M18_DECODE_TRACE", "NS_M18_STEP_TRACE",
		};
		state = 0;
		for (unsigned i = 0; i < sizeof(gates) / sizeof(gates[0]); i++) {
			const char *value = getenv(gates[i]);
			if (value && *value) {
				state = 1;
				break;
			}
		}
	}
	return state != 0;
}

/* #2927 C4 stage 1: compile-time query for ppc-jit.cpp.  True when an observer that keys on
 * the C dispatcher's block entries in the 68k emulator is armed: the block-observer bank
 * above (NS_DR_R24_RING and friends), NS_PROBE_68K, NS_M18_JSR_LEDGER and NS_M18_SYSTRAJ.  The JIT then
 * keeps the old dispatcher exit on not-taken conditional bclr/bcctr, so these observers see
 * the gate block entered from the dispatcher once per 68k fetch, as before.
 * All four are parsed from the environment only (non-empty = armed, a superset of each
 * one's own parse), so the answer cannot change during a run and a block compiled before
 * the first dispatch is still right.  It does not cover observers armed by other means. */
extern "C" int ns_dispatch_68k_observers_armed(void)
{
	static int state = -1;
	if (__builtin_expect(state < 0, false)) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
		const char *p = getenv("NS_PROBE_68K"), *j = getenv("NS_M18_JSR_LEDGER");
		const char *t = getenv("NS_M18_SYSTRAJ");
		state = (ns_m18_block_observers_armed() || (p && *p) || (j && *j) || (t && *t)) ? 1 : 0;
#else
		state = ns_m18_block_observers_armed() ? 1 : 0;
#endif
	}
	return state;
}

/* Capture-only discriminator for a game that leaves a frozen final frame while
 * Finder becomes foreground.  _ExitToShell is a 68k A-trap ($A9F4), so PPC-PC
 * probes cannot see it.  Count every readable A-line dispatch as the positive
 * control: exit_hits=0 is evidence only when live/readable/aline are nonzero.
 * The bounded trail names the caller neighborhood without changing guest state. */
static int s_exit_shell_trace_state = -1;
static std::atomic<bool> s_exit_exception_capture_armed{false};
static std::atomic<bool> s_exit_exception_cpu_dump_requested{false};
static uint64_t s_exit_shell_live = 0, s_exit_shell_readable = 0;
static uint64_t s_exit_shell_aline = 0, s_exit_shell_hits = 0;
static uint64_t s_exit_shell_dm_calls = 0, s_exit_shell_dm_returns = 0;
static uint64_t s_exit_shell_dm_lost = 0, s_exit_shell_exceptions = 0;
static uint64_t s_exit_shell_exception_dropped = 0;
enum { NS_EXIT_EXCEPTION_TRAIL_CAP = 32, NS_EXIT_EXCEPTION_EXIT_DUMPS = 8 };
struct NSExitExceptionContext {
	uint64_t seq;
	uint32_t app0, app1, vector, fault_pc, a7, r6, r7, bpc;
};
struct NSExitExceptionAtomicContext {
	std::atomic<uint64_t> seq{0};
	std::atomic<uint32_t> app0{0}, app1{0}, vector{0}, fault_pc{0}, a7{0}, r6{0}, r7{0}, bpc{0};
};
static NSExitExceptionAtomicContext s_exit_exception_trail[NS_EXIT_EXCEPTION_TRAIL_CAP];
static std::atomic<uint64_t> s_exit_exception_epoch{0}, s_exit_exception_total{0};
static std::atomic<uint64_t> s_exit_exception_exit_requests{0}, s_exit_exception_snapshot_misses{0};
static std::atomic<uint64_t> s_exit_exception_dump_id{0};
static bool s_exit_shell_dm_pending = false;
static uint32_t s_exit_shell_dm_resume = 0, s_exit_shell_dm_app0 = 0;
static uint32_t s_exit_shell_dm_app1 = 0, s_exit_shell_dm_selector = 0;
static uint64_t s_exit_shell_postevent = 0, s_exit_shell_key_postevent = 0;
static uint64_t s_exit_shell_deus_key_postevent = 0;
static unsigned s_exit_shell_key_postevent_lines = 0;
static uint64_t s_exit_shell_eventq_snapshots = 0;
static uint64_t s_exit_shell_deus_key_eventq = 0;
static uint64_t s_exit_shell_deus_key_departures = 0;
static unsigned s_exit_shell_eventq_lines = 0;
static uint64_t s_exit_shell_eventq_previous = ~0ull;
static bool s_exit_shell_eventq_key_pending = false;
static uint32_t s_exit_shell_eventq_key_head = 0;
static uint64_t s_exit_shell_eventq_key_identity = 0;
static uint32_t s_exit_shell_eventq_key_message = 0;
static uint64_t s_exit_shell_event_calls = 0, s_exit_shell_event_returns = 0;
static uint64_t s_exit_shell_deus_key_returns = 0;
static unsigned s_exit_shell_event_return_lines = 0;
static bool s_exit_shell_event_pending = false;
static uint16_t s_exit_shell_event_trap = 0;
static uint32_t s_exit_shell_event_resume = 0, s_exit_shell_event_record = 0;
static uint32_t s_exit_shell_event_mask = 0;
static unsigned s_exit_shell_event_follow_left = 0;
static unsigned s_exit_shell_event_follow_lines = 0;
static uint32_t s_exit_shell_event_follow_previous = 0xffffffffu;
static uint32_t s_exit_shell_trail[16] = {};
static unsigned s_exit_shell_trail_next = 0, s_exit_shell_trail_count = 0;
enum { NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL = 32 };
/* Keep the CPU core independent of SheepShaver's broad main.h ABI mirrors.
 * This private POD is the exact layout exported there; the C boundary is
 * intentionally opaque so including main.h cannot redefine CPU-local mirrors. */
struct NSM18ExitToShellTraceSnapshotLocal {
	uint32_t abi_version, struct_size, valid, count;
	uint64_t deus_dispatch_seq;
	uint32_t pc[NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL];
	uint16_t opcode[NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL];
};
static std::atomic<uint64_t> s_exit_shell_deus_live{0};
static uint64_t s_exit_shell_finder_live = 0;
static std::atomic<uint32_t>
	s_exit_shell_deus_pc[NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL] = {};
static std::atomic<uint16_t>
	s_exit_shell_deus_op[NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL] = {};
static std::atomic<unsigned> s_exit_shell_deus_next{0};
static std::atomic<unsigned> s_exit_shell_deus_count{0};
/* Odd while the sole CPU-thread writer changes the chronological ring. The
 * VNC worker reads atomic cells between equal even epochs, avoiding both a data
 * race and a tail assembled from two dispatch transitions. */
static std::atomic<uint64_t> s_exit_shell_deus_epoch{0};
static uint32_t s_exit_shell_deus_prev = 0xffffffffu;

enum { NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL = 32 };
struct NSM18MixedModeResumeSnapshotLocal {
	uint32_t abi_version, struct_size, valid, count;
	uint64_t joined_seq;
	uint64_t pair_seq[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL];
	uint32_t resume_lr[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL];
	uint32_t resume_mmcbfc[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL];
	uint32_t r24[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL];
	uint16_t opcode[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL];
};
/* Pending state has one CPU-thread producer and consumer. The published ring is
 * atomic because the VNC worker snapshots it concurrently at an RFB cut. */
static bool s_mixedmode_resume_pending = false;
static uint64_t s_mixedmode_resume_pending_pair_seq = 0;
static uint32_t s_mixedmode_resume_pending_lr = 0;
static uint32_t s_mixedmode_resume_pending_mmcbfc = 0;
static std::atomic<uint64_t> s_mixedmode_resume_joined_seq{0};
static std::atomic<uint64_t> s_mixedmode_resume_epoch{0};
static std::atomic<uint64_t>
	s_mixedmode_resume_pair_seq[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL] = {};
static std::atomic<uint32_t>
	s_mixedmode_resume_lr[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL] = {},
	s_mixedmode_resume_mmcbfc[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL] = {},
	s_mixedmode_resume_r24[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL] = {};
static std::atomic<uint16_t>
	s_mixedmode_resume_opcode[NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL] = {};
static std::atomic<unsigned> s_mixedmode_resume_next{0};
static std::atomic<unsigned> s_mixedmode_resume_count{0};

static inline bool ns_m18_current_app_is_deus_ex(void);

extern "C" void NSM18MixedModeResumePublish(uint64_t pair_seq,
	uint32_t resume_lr, uint32_t resume_mmcbfc)
{
	/* Called only by the existing NS_M18_XCUR_TRACE slot-0 pairing arm. These
	 * values name the native resume continuation, not its original call site. */
	s_mixedmode_resume_pending_pair_seq = pair_seq;
	s_mixedmode_resume_pending_lr = resume_lr;
	s_mixedmode_resume_pending_mmcbfc = resume_mmcbfc;
	s_mixedmode_resume_pending = true;
	ns_dispatch_observe_arm(NS_DOBS_MIXEDMODE);   /* WP5 C1: the dispatcher joins it next */
}

static inline void ns_m18_mixedmode_resume_join(powerpc_registers *r,
	uint32_t bpc)
{
	if (!s_mixedmode_resume_pending || !ns_dr_r24_live(bpc)) return;
	/* XCUR also fires throughout Finder startup. Publishing every one of those
	 * returns adds probe work outside the measured frontier and can perturb the
	 * desktop gate. Retain only the Deus Ex task so an empty Desktop cannot be
	 * mistaken for a game/GPU wall manufactured by this observer. */
	if (!ns_m18_current_app_is_deus_ex()) {
		s_mixedmode_resume_pending = false;
		return;
	}
	uint16_t opcode = 0;
	if (!ns_m18_ati_mode_read16(r->gpr[24], &opcode)) return;

	/* Consume exactly once at the first genuine arena dispatch. Later DR blocks
	 * may overwrite LR, so only the slot-0 values latched above are retained. */
	s_mixedmode_resume_pending = false;
	s_mixedmode_resume_epoch.fetch_add(1u, std::memory_order_acq_rel);
	const unsigned next = s_mixedmode_resume_next.load(std::memory_order_relaxed);
	s_mixedmode_resume_pair_seq[next].store(
	    s_mixedmode_resume_pending_pair_seq, std::memory_order_relaxed);
	s_mixedmode_resume_lr[next].store(
	    s_mixedmode_resume_pending_lr, std::memory_order_relaxed);
	s_mixedmode_resume_mmcbfc[next].store(
	    s_mixedmode_resume_pending_mmcbfc, std::memory_order_relaxed);
	s_mixedmode_resume_r24[next].store(r->gpr[24], std::memory_order_relaxed);
	s_mixedmode_resume_opcode[next].store(opcode, std::memory_order_relaxed);
	s_mixedmode_resume_next.store(
	    (next + 1u) % NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL,
	    std::memory_order_relaxed);
	const unsigned count = s_mixedmode_resume_count.load(std::memory_order_relaxed);
	if (count < NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL)
		s_mixedmode_resume_count.store(count + 1u, std::memory_order_relaxed);
	s_mixedmode_resume_joined_seq.fetch_add(1u, std::memory_order_relaxed);
	s_mixedmode_resume_epoch.fetch_add(1u, std::memory_order_release);
}

extern "C" void NSM18XcurFirst68kJoin(uint32_t r24, uint16_t opcode,
	uint32_t d0, uint32_t d1, uint32_t a0, uint32_t a1, uint32_t a7);
extern "C" bool NSM18XcurFirst68kPending(void);

static int s_m18_xcur_join_armed = -1;   /* WP5 C1: file scope for the settle step */
static inline void ns_m18_xcur_first_68k_join(powerpc_registers *r, uint32_t bpc)
{
	/* r24 is only a 68k PC while the PPC block is executing in the DR arena.
	 * This guard is the difference between a caller join and the stale r24=0
	 * already measured at the native slot-0 boundary. */
	int &armed = s_m18_xcur_join_armed;
	if (__builtin_expect(armed < 0, false)) {
		const char *gate = getenv("NS_M18_XCUR_TRACE");
		armed = gate && *gate && strcmp(gate, "0") != 0 && MachineProfileIsNewWorld();
	}
	/* Avoid an out-of-line cross-TU pending check on every guest block when the
	 * observer is off.  A read-only diagnostic must not tax the supported path
	 * merely because its join hook exists in both mirrored dispatch seams. */
	if (!armed || !NSM18XcurFirst68kPending() || !ns_dr_r24_live(bpc)) return;
	/* The DR publishes r24 after fetching the current 68k word.  Read r24-2 so
	 * the retained opcode and displayed source PC describe the instruction that
	 * actually resumed; reading r24 itself turned the measured FE02 descriptor
	 * call into the following zero data word and hid the retry mechanism. */
	if (r->gpr[24] < 2u) return;
	uint16_t opcode = 0;
	if (!ns_m18_ati_mode_read16(r->gpr[24] - 2u, &opcode)) return;
	NSM18XcurFirst68kJoin(r->gpr[24], opcode, r->gpr[8], r->gpr[9],
		r->gpr[16], r->gpr[17], r->gpr[1]);
}

extern "C" bool NSM18MixedModeResumeSnapshotRead(void *opaque_snapshot)
{
	if (opaque_snapshot == NULL) return false;
	NSM18MixedModeResumeSnapshotLocal *snapshot =
	    static_cast<NSM18MixedModeResumeSnapshotLocal *>(opaque_snapshot);
	*snapshot = {};
	snapshot->abi_version = 1u;
	snapshot->struct_size = sizeof(*snapshot);
	/* This diagnostic exists only under the established XCUR gate. */
	const char *gate = getenv("NS_M18_XCUR_TRACE");
	if (gate == NULL || *gate == '\0' || *gate == '0') return false;

	for (unsigned attempt = 0; attempt < 16u; ++attempt) {
		const uint64_t before = s_mixedmode_resume_epoch.load(
		    std::memory_order_acquire);
		if (before & 1u) continue;
		const unsigned next = s_mixedmode_resume_next.load(
		    std::memory_order_relaxed);
		const unsigned count = s_mixedmode_resume_count.load(
		    std::memory_order_relaxed);
		const unsigned start =
		    (next + NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL - count) %
		    NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL;
		for (unsigned i = 0; i < count; ++i) {
			const unsigned slot =
			    (start + i) % NS_M18_MIXEDMODE_RESUME_TRAIL_LOCAL;
			snapshot->pair_seq[i] = s_mixedmode_resume_pair_seq[slot].load(
			    std::memory_order_relaxed);
			snapshot->resume_lr[i] = s_mixedmode_resume_lr[slot].load(
			    std::memory_order_relaxed);
			snapshot->resume_mmcbfc[i] =
			    s_mixedmode_resume_mmcbfc[slot].load(std::memory_order_relaxed);
			snapshot->r24[i] = s_mixedmode_resume_r24[slot].load(
			    std::memory_order_relaxed);
			snapshot->opcode[i] = s_mixedmode_resume_opcode[slot].load(
			    std::memory_order_relaxed);
		}
		snapshot->joined_seq = s_mixedmode_resume_joined_seq.load(
		    std::memory_order_relaxed);
		const uint64_t after = s_mixedmode_resume_epoch.load(
		    std::memory_order_acquire);
		if (before == after && !(after & 1u)) {
			snapshot->count = count;
			snapshot->valid = 1u;
			return true;
		}
	}
	return false;
}

extern "C" bool NSM18ExitToShellTraceSnapshotRead(void *opaque_snapshot)
{
	if (opaque_snapshot == NULL)
		return false;
	NSM18ExitToShellTraceSnapshotLocal *snapshot =
	    static_cast<NSM18ExitToShellTraceSnapshotLocal *>(opaque_snapshot);
	*snapshot = {};
	snapshot->abi_version = 1u;
	snapshot->struct_size = sizeof(*snapshot);
	if (s_exit_shell_trace_state != 1)
		return false;

	for (unsigned attempt = 0; attempt < 16u; ++attempt) {
		const uint64_t before = s_exit_shell_deus_epoch.load(
		    std::memory_order_acquire);
		if (before & 1u)
			continue;
		const unsigned next = s_exit_shell_deus_next.load(
		    std::memory_order_relaxed);
		const unsigned count = s_exit_shell_deus_count.load(
		    std::memory_order_relaxed);
		const unsigned start =
		    (next + NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL - count) %
		    NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL;
		for (unsigned i = 0; i < count; ++i) {
			const unsigned slot =
			    (start + i) % NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL;
			snapshot->pc[i] = s_exit_shell_deus_pc[slot].load(
			    std::memory_order_relaxed);
			snapshot->opcode[i] = s_exit_shell_deus_op[slot].load(
			    std::memory_order_relaxed);
		}
		snapshot->deus_dispatch_seq = s_exit_shell_deus_live.load(
		    std::memory_order_relaxed);
		const uint64_t after = s_exit_shell_deus_epoch.load(
		    std::memory_order_acquire);
		if (before == after && !(after & 1u)) {
			snapshot->count = count;
			snapshot->valid = 1u;
			return true;
		}
	}
	return false;
}

static inline bool ns_m18_current_app_is_deus_ex(void)
{
	/* CurApName is a Pascal Str31 at low-memory $910. Read guest-order words,
	 * not host bytes: the HEAVY private low-memory page can be word-swapped on
	 * little-endian hosts even though the 68k-visible value is correct. */
	return ns_m18_zone_rdword(0x910u) == 0x07446575u &&
	       ns_m18_zone_rdword(0x914u) == 0x73204578u;
}

static inline bool ns_m18_is_terminal_exception_vector(uint32_t format_vector)
{
	/* At the admitted d7cc prepush boundary r6 already owns the format/vector
	 * word. The DR only computes r7 = r6 & 0xffc at d7d4, AFTER this hook.
	 * Using r7 here selected stale scratch values, not exception vectors. */
	const uint32_t vector_offset = format_vector & 0xffcu;
	/* The DR frame builder also carries ordinary A-line and F-line dispatch
	 * through vectors 10/11. Those are instruction classes, not evidence that
	 * an application terminated; admitting them makes DisplayDispatch and the
	 * A-line ExitToShell trap themselves look like crashes. Keep this observer
	 * bounded to the remaining synchronous exception vectors. */
	return vector_offset >= 8u && vector_offset <= 36u &&
	       (vector_offset & 3u) == 0u;
}

/* A first-128 printer alone cannot retain a later event of interest. Keep the
 * last 32 admitted frame-builder contexts independently. Earlier R7-based
 * selection also admitted ordinary A-lines; those old counts are not a census.
 * One CPU writer; atomic cells and a sequentially consistent odd/even epoch
 * let final-summary readers refuse a changing snapshot rather than mix records.
 * This is context capture, not proof that an exception terminated an app.
 * CurApName words are hints only: every record's Process Manager ownership is
 * UNKNOWN. No guest calls, writes, exception clearing, or new observer lane. */
static void ns_m18_exit_exception_record(uint64_t seq, powerpc_registers *r, uint32_t bpc)
{
	if (s_exit_shell_trace_state != 1 || !ns_dr_r24_live(bpc) ||
	    bpc != 0x6806d7ccu || !ns_m18_is_terminal_exception_vector(r->gpr[6])) return;
	const uint32_t app0 = ns_m18_zone_rdword(0x910u), app1 = ns_m18_zone_rdword(0x914u);
	s_exit_exception_epoch.fetch_add(1);
	const uint64_t total = s_exit_exception_total.load() + 1;
	NSExitExceptionAtomicContext &out = s_exit_exception_trail[(total - 1) % NS_EXIT_EXCEPTION_TRAIL_CAP];
	out.seq.store(seq); out.app0.store(app0); out.app1.store(app1);
	out.vector.store((r->gpr[6] & 0xffcu) / 4u); out.fault_pc.store(r->gpr[24]);
	out.a7.store(r->gpr[1]); out.r6.store(r->gpr[6]); out.r7.store(r->gpr[7]); out.bpc.store(bpc);
	s_exit_exception_total.store(total);
	s_exit_exception_epoch.fetch_add(1);
}

static bool ns_m18_exit_exception_snapshot(NSExitExceptionContext *out, uint64_t &total)
{
	for (unsigned attempt = 0; attempt < 4; attempt++) {
		const uint64_t before = s_exit_exception_epoch.load();
		if (before & 1u) continue;
		total = s_exit_exception_total.load();
		for (unsigned i = 0; i < NS_EXIT_EXCEPTION_TRAIL_CAP; i++) {
			const NSExitExceptionAtomicContext &in = s_exit_exception_trail[i];
			out[i] = {in.seq.load(), in.app0.load(), in.app1.load(), in.vector.load(),
			          in.fault_pc.load(), in.a7.load(), in.r6.load(), in.r7.load(), in.bpc.load()};
		}
		if (before == s_exit_exception_epoch.load()) return true;
	}
	return false;
}

static void ns_m18_exit_exception_dump(bool final_summary, bool explicit_cpu = false)
{
	if (s_exit_shell_trace_state != 1) return;
	// Existing A9F4 output is unchanged. Additional context output is bounded
	// to eight exit-triggered snapshots, one explicit CPU request, and the single
	// registered atexit summary. The explicit request has its own one-shot guard.
	if (!final_summary && !explicit_cpu && s_exit_exception_exit_requests.fetch_add(1) >= NS_EXIT_EXCEPTION_EXIT_DUMPS) return;
	const uint64_t dump_id = s_exit_exception_dump_id.fetch_add(1) + 1;
	const uint64_t requests = s_exit_exception_exit_requests.load();
	const uint64_t dump_dropped = requests > NS_EXIT_EXCEPTION_EXIT_DUMPS ? requests - NS_EXIT_EXCEPTION_EXIT_DUMPS : 0;
	const char *trigger = explicit_cpu ? "cpu-snapshot" : final_summary ? "summary" : "a9f4";
	NSExitExceptionContext records[NS_EXIT_EXCEPTION_TRAIL_CAP] = {};
	uint64_t total = 0;
	if (!ns_m18_exit_exception_snapshot(records, total)) {
		s_exit_exception_snapshot_misses.fetch_add(1);
		fprintf(stderr, "[APP-EXCEPTION-TRAIL] dump_id=%llu trigger=%s snapshot=UNAVAILABLE reason=writer-active "
		        "exit_dump_dropped=%llu snapshot_misses=%llu\n", (unsigned long long)dump_id, trigger,
		        (unsigned long long)dump_dropped, (unsigned long long)s_exit_exception_snapshot_misses.load());
		return;
	}
	const unsigned count = total < NS_EXIT_EXCEPTION_TRAIL_CAP ? (unsigned)total : NS_EXIT_EXCEPTION_TRAIL_CAP;
	const uint64_t wrapped = total - count;
	fprintf(stderr, "[APP-EXCEPTION-TRAIL] dump_id=%llu trigger=%s snapshot=CONSISTENT capacity=%u entries=%u "
	        "total=%llu wrapped=%llu capture_dropped=0 exit_dump_dropped=%llu snapshot_misses=%llu "
	        "ordering=oldest-to-newest ownership=UNKNOWN unknown_ownership=%u lane=admitted-dr-frame-builder "
	        "vector_source=r6-format-vector-prepush\n",
	        (unsigned long long)dump_id, trigger, NS_EXIT_EXCEPTION_TRAIL_CAP, count, (unsigned long long)total,
	        (unsigned long long)wrapped, (unsigned long long)dump_dropped,
	        (unsigned long long)s_exit_exception_snapshot_misses.load(), count);
	for (unsigned i = 0; i < count; i++) {
		const NSExitExceptionContext &r = records[(wrapped + i) % NS_EXIT_EXCEPTION_TRAIL_CAP];
		const char *hint = r.app0 == 0x0646696eu && (r.app1 & 0xffffff00u) == 0x64657200u ? "Finder-name" : "unqualified";
		fprintf(stderr, "[APP-EXCEPTION-CONTEXT] dump_id=%llu trigger=%s index=%u seq=%llu app0=%08x app1=%08x "
		        "vector=%u vector_source=r6-format-vector-prepush fault_pc=%08x a7=%08x a7_source=frame-builder-r1-prepush r6=%08x r7=%08x bpc=%08x "
		        "ownership=UNKNOWN name_hint=%s\n", (unsigned long long)dump_id, trigger, i, (unsigned long long)r.seq, r.app0, r.app1,
		        r.vector, r.fault_pc, r.a7, r.r6, r.r7, r.bpc, hint);
	}
}

static void ns_m18_exit_exception_cpu_snapshot_request(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_M18_EXIT_EXCEPTION_ON_CPU_SNAPSHOT");
		return value && strcmp(value, "1") == 0;
	}();
	if (!enabled || !s_exit_exception_capture_armed.load(std::memory_order_acquire)) return;
	// An explicit RPC44 request can preserve already-captured contexts even when
	// no later A9F4 or atexit occurs. This separate process-wide one-shot consumes
	// its allowance even on a busy refusal; it never retries or reads guest memory.
	// Acquire also publishes the CPU's immutable trace-state initialization before
	// the RPC reader enters the existing dump. No capture lane or RPC reply changes.
	if (s_exit_exception_cpu_dump_requested.exchange(true)) return;
	ns_m18_exit_exception_dump(false, true);
}

static void ns_m18_exit_shell_summary(void)
{
	if (s_exit_shell_trace_state != 1) return;
	if (s_exit_shell_dm_pending) {
		s_exit_shell_dm_lost++;
		s_exit_shell_dm_pending = false;
	}
	fprintf(stderr,
	        "[EXIT-TO-SHELL-SUMMARY] armed=1 live=%llu readable=%llu "
	        "aline=%llu exit_hits=%llu postevent=%llu key_postevent=%llu "
	        "dm_calls=%llu dm_returns=%llu dm_lost=%llu exceptions=%llu exception_dropped=%llu "
	        "deus_key_postevent=%llu eventq=%llu deus_key_eventq=%llu "
	        "deus_key_departures=%llu "
	        "event_calls=%llu event_returns=%llu deus_key_returns=%llu "
	        "finder_live=%llu deus_live=%llu "
	        "positive_control=%s vector_source=r6-format-vector-prepush\n",
	        (unsigned long long)s_exit_shell_live,
	        (unsigned long long)s_exit_shell_readable,
	        (unsigned long long)s_exit_shell_aline,
	        (unsigned long long)s_exit_shell_hits,
	        (unsigned long long)s_exit_shell_postevent,
	        (unsigned long long)s_exit_shell_key_postevent,
	        (unsigned long long)s_exit_shell_dm_calls,
	        (unsigned long long)s_exit_shell_dm_returns,
	        (unsigned long long)s_exit_shell_dm_lost,
	        (unsigned long long)s_exit_shell_exceptions,
	        (unsigned long long)s_exit_shell_exception_dropped,
	        (unsigned long long)s_exit_shell_deus_key_postevent,
	        (unsigned long long)s_exit_shell_eventq_snapshots,
	        (unsigned long long)s_exit_shell_deus_key_eventq,
	        (unsigned long long)s_exit_shell_deus_key_departures,
	        (unsigned long long)s_exit_shell_event_calls,
	        (unsigned long long)s_exit_shell_event_returns,
	        (unsigned long long)s_exit_shell_deus_key_returns,
	        (unsigned long long)s_exit_shell_finder_live,
	        (unsigned long long)s_exit_shell_deus_live.load(
	            std::memory_order_relaxed),
	        (s_exit_shell_live && s_exit_shell_readable && s_exit_shell_aline)
	            ? "PASS" : "FAIL");
	const unsigned deus_count = s_exit_shell_deus_count.load(
	    std::memory_order_relaxed);
	const unsigned deus_next = s_exit_shell_deus_next.load(
	    std::memory_order_relaxed);
	fprintf(stderr, "[EXIT-TO-SHELL-DEUS-TRAIL] entries=%u trail=", deus_count);
	const unsigned deus_start =
	    (deus_next + NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL - deus_count) %
	    NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL;
	for (unsigned i = 0; i < deus_count; i++) {
		const unsigned slot =
		    (deus_start + i) % NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL;
		fprintf(stderr, "%s%08x/%04x", i ? "," : "",
		        s_exit_shell_deus_pc[slot].load(std::memory_order_relaxed),
		        s_exit_shell_deus_op[slot].load(std::memory_order_relaxed));
	}
	fputc('\n', stderr);
	ns_m18_exit_exception_dump(true);
}

static inline void ns_m18_exit_shell_check(powerpc_registers *r, uint32_t bpc)
{
	if (__builtin_expect(s_exit_shell_trace_state < 0, false)) {
		const char *e = getenv("NS_M18_EXIT_TO_SHELL_TRACE");
		s_exit_shell_trace_state = (e && *e && *e != '0') ? 1 : 0;
		if (s_exit_shell_trace_state == 1) {
			s_exit_exception_capture_armed.store(true, std::memory_order_release);
			atexit(ns_m18_exit_shell_summary);
			fprintf(stderr,
			        "[EXIT-TO-SHELL] armed trap=$a9f4 trail=16 "
			        "(capture-only; requires nonzero A-line positive control)\n");
		}
	}
	if (s_exit_shell_trace_state != 1 || !ns_dr_r24_live(bpc)) return;

	const uint32_t pc = r->gpr[24];
	/* The admitted DR's prepush frame-builder precedes both r7's derivation
	 * at d7d4 and r24's replacement by the vector target at d7d8. */
	if (bpc == 0x6806d7ccu &&
	    ns_m18_is_terminal_exception_vector(r->gpr[6])) {
		const uint64_t seq = ++s_exit_shell_exceptions;
		ns_m18_exit_exception_record(seq, r, bpc);
		if (seq > 128u) {
			s_exit_shell_exception_dropped++;
		} else {
		fprintf(stderr,
		        "[APP-TERMINAL-EXCEPTION] seq=%llu app0=%08x app1=%08x "
		        "vector=%u vector_source=r6-format-vector-prepush fault_pc=%08x a7=%08x r6=%08x r7=%08x bpc=%08x\n",
		        (unsigned long long)seq,
		        ns_m18_zone_rdword(0x910u), ns_m18_zone_rdword(0x914u),
		        (r->gpr[6] & 0xffcu) / 4u, pc, r->gpr[1], r->gpr[6], r->gpr[7], bpc);
		}
	}
	s_exit_shell_live++;
	/* _DisplayDispatch is a two-byte A-line call. Join its authentic return at
	 * pc+2 and retain the caller's D0 selector plus returned D0. The observer
	 * does not interpret a selector-specific PB and never changes the result. */
	if (s_exit_shell_dm_pending && pc == s_exit_shell_dm_resume) {
		s_exit_shell_dm_pending = false;
		s_exit_shell_dm_returns++;
		fprintf(stderr,
		        "[APP-DISPLAY-RESULT] seq=%llu app0=%08x app1=%08x "
		        "selector=%08x result=%08x pc=%08x\n",
		        (unsigned long long)s_exit_shell_dm_returns,
		        s_exit_shell_dm_app0, s_exit_shell_dm_app1,
		        s_exit_shell_dm_selector, r->gpr[8], pc);
	}
	if (s_exit_shell_event_follow_left != 0u &&
	    pc != s_exit_shell_event_follow_previous) {
		s_exit_shell_event_follow_previous = pc;
		uint16_t follow_opcode = 0;
		if (ns_m18_ati_mode_read16(pc, &follow_opcode)) {
			s_exit_shell_event_follow_left--;
			if (s_exit_shell_event_follow_lines < 128u) {
				s_exit_shell_event_follow_lines++;
				fprintf(stderr,
				        "[DEUS-EVENT-FOLLOW] seq=%u trap=%04x pc=%08x "
				        "opcode=%04x bpc=%08x remaining=%u\n",
				        s_exit_shell_event_follow_lines,
				        s_exit_shell_event_trap, pc, follow_opcode, bpc,
				        s_exit_shell_event_follow_left);
			}
		}
	}
	/* Join the application-side event call at its exact 68k continuation. This
	 * distinguishes "a key was linked" from "the game dequeued that key" without
	 * changing the queue or return registers. EventRecord is 16 bytes:
	 * what:2, message:4, when:4, where:4, modifiers:2. */
	if (s_exit_shell_event_pending && pc == s_exit_shell_event_resume) {
		s_exit_shell_event_pending = false;
		s_exit_shell_event_returns++;
		uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
		if (ns_m18_ati_mode_read32(s_exit_shell_event_record, &w0) &&
		    ns_m18_ati_mode_read32(s_exit_shell_event_record + 4u, &w1) &&
		    ns_m18_ati_mode_read32(s_exit_shell_event_record + 8u, &w2) &&
		    ns_m18_ati_mode_read32(s_exit_shell_event_record + 12u, &w3)) {
			const uint32_t what = w0 >> 16;
			const uint32_t message = (w0 << 16) | (w1 >> 16);
			const uint32_t when = (w1 << 16) | (w2 >> 16);
			const uint32_t where = (w2 << 16) | (w3 >> 16);
			const uint32_t modifiers = w3 & 0xffffu;
			if (what == 3u || what == 4u || what == 5u)
				s_exit_shell_deus_key_returns++;
			if (s_exit_shell_event_return_lines < 128u) {
				s_exit_shell_event_return_lines++;
				fprintf(stderr,
				        "[DEUS-EVENT-RETURN] seq=%u trap=%04x result=%08x "
				        "mask=%08x record=%08x what=%u message=%08x "
				        "when=%08x where=%08x modifiers=%04x pc=%08x\n",
				        s_exit_shell_event_return_lines,
				        s_exit_shell_event_trap, r->gpr[8],
				        s_exit_shell_event_mask, s_exit_shell_event_record,
				        what, message, when, where, modifiers, pc);
			}
		}
	}
	s_exit_shell_trail[s_exit_shell_trail_next] = pc;
	s_exit_shell_trail_next = (s_exit_shell_trail_next + 1u) % 16u;
	if (s_exit_shell_trail_count < 16u) s_exit_shell_trail_count++;

	uint16_t opcode = 0;
	if (!ns_m18_ati_mode_read16(pc, &opcode)) return;
	s_exit_shell_readable++;
	const uint32_t app0 = ns_m18_zone_rdword(0x910u);
	const uint32_t app1 = ns_m18_zone_rdword(0x914u);
	if (app0 == 0x0646696eu && (app1 & 0xffffff00u) == 0x64657200u)
		s_exit_shell_finder_live++;
	/* Keyboard and disk drivers can link EvQEl records directly instead of
	 * calling _PostEvent. Sample the authentic EventQueue head and decode only a
	 * valid RAM element. Deduplicate the complete event identity; merely seeing
	 * qHead change is not enough because the producer links a prebuilt record and
	 * Event Manager may dequeue it on the following 68k instruction. */
	const bool deus_foreground = ns_m18_current_app_is_deus_ex();
	/* Queue reads are intentionally game-scoped. Sampling five guest words on
	 * every Finder-era DR dispatch perturbed the very launch path this observer
	 * is meant to diagnose; CurApName is the cheaper, exact ownership gate. */
	const uint32_t event_head = deus_foreground
	    ? ns_m18_zone_rdword(0x14cu) : 0u;
	/* Event Manager appends at qTail, so a captured key no longer being the
	 * qHead identity proves that the authentic queue advanced past it. This is
	 * deliberately called a departure, not an application dispatch: the read-
	 * only observation cannot distinguish GetNextEvent from another guest-owned
	 * dequeue path, and must not manufacture a successful game response. */
	if (s_exit_shell_eventq_key_pending) {
		uint32_t current_type_what = 0, current_message = 0, current_when = 0;
		uint64_t current_identity = ~0ull;
		if (guest_range_ok(event_head, RAMBase, 0x10000000u) &&   // #1173: guest_ptr_bounds.h
		    ns_m18_ati_mode_read32(event_head + 4u, &current_type_what) &&
		    ns_m18_ati_mode_read32(event_head + 8u, &current_message) &&
		    ns_m18_ati_mode_read32(event_head + 12u, &current_when)) {
			current_identity = ((uint64_t)event_head << 32) ^
			    ((uint64_t)(current_type_what & 0xffffu) << 16) ^
			    current_message ^ ((uint64_t)current_when << 1);
		}
		if (event_head != s_exit_shell_eventq_key_head ||
		    current_identity != s_exit_shell_eventq_key_identity) {
			s_exit_shell_eventq_key_pending = false;
			s_exit_shell_deus_key_departures++;
			fprintf(stderr,
			        "[EVENTQ-DEPART] seq=%llu head=%08x message=%08x "
			        "next=%08x pc=%08x bpc=%08x\n",
			        (unsigned long long)s_exit_shell_deus_key_departures,
			        s_exit_shell_eventq_key_head,
			        s_exit_shell_eventq_key_message, event_head, pc, bpc);
		}
	}
	if (guest_range_ok(event_head, RAMBase, 0x10000000u)) {   // #1173: guest_ptr_bounds.h
		uint32_t type_what = 0, message = 0, when = 0, where = 0;
		uint32_t modifiers_word = 0;
		if (ns_m18_ati_mode_read32(event_head + 4u, &type_what) &&
		    ns_m18_ati_mode_read32(event_head + 8u, &message) &&
		    ns_m18_ati_mode_read32(event_head + 12u, &when) &&
		    ns_m18_ati_mode_read32(event_head + 16u, &where) &&
		    ns_m18_ati_mode_read32(event_head + 20u, &modifiers_word)) {
			const uint32_t what = type_what & 0xffffu;
			const uint64_t identity = ((uint64_t)event_head << 32) ^
			    ((uint64_t)what << 16) ^ message ^ ((uint64_t)when << 1);
			if (identity != s_exit_shell_eventq_previous) {
				s_exit_shell_eventq_previous = identity;
				s_exit_shell_eventq_snapshots++;
				const bool deus = deus_foreground;
				if (deus && (what == 3u || what == 4u || what == 5u)) {
					s_exit_shell_deus_key_eventq++;
					s_exit_shell_eventq_key_pending = true;
					s_exit_shell_eventq_key_head = event_head;
					s_exit_shell_eventq_key_identity = identity;
					s_exit_shell_eventq_key_message = message;
				}
				if (s_exit_shell_eventq_lines < 128u) {
					s_exit_shell_eventq_lines++;
					fprintf(stderr,
					        "[EVENTQ] seq=%u app=%s head=%08x type=%u what=%u "
					        "message=%08x when=%08x where=%08x modifiers=%04x "
					        "pc=%08x bpc=%08x\n",
					        s_exit_shell_eventq_lines,
					        deus ? "deus-ex" : "other", event_head,
					        type_what >> 16, what, message, when, where,
					        modifiers_word >> 16, pc, bpc);
				}
			}
		}
	}
	if (deus_foreground) {
		if (pc != s_exit_shell_deus_prev) {
			s_exit_shell_deus_epoch.fetch_add(1u, std::memory_order_acq_rel);
			s_exit_shell_deus_prev = pc;
			const unsigned next = s_exit_shell_deus_next.load(
			    std::memory_order_relaxed);
			s_exit_shell_deus_pc[next].store(pc, std::memory_order_relaxed);
			s_exit_shell_deus_op[next].store(opcode, std::memory_order_relaxed);
			s_exit_shell_deus_next.store(
			    (next + 1u) % NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL,
			    std::memory_order_relaxed);
			const unsigned count = s_exit_shell_deus_count.load(
			    std::memory_order_relaxed);
			if (count < NS_M18_EXIT_SHELL_DEUS_TRAIL_LOCAL)
				s_exit_shell_deus_count.store(count + 1u,
				    std::memory_order_relaxed);
			s_exit_shell_deus_live.fetch_add(1u, std::memory_order_relaxed);
			s_exit_shell_deus_epoch.fetch_add(1u, std::memory_order_release);
		} else {
			s_exit_shell_deus_live.fetch_add(1u, std::memory_order_relaxed);
		}
	}
	if ((opcode & 0xf000u) != 0xa000u) return;
	s_exit_shell_aline++;
	if (opcode == 0xaadbu) {
		if (s_exit_shell_dm_pending) s_exit_shell_dm_lost++;
		s_exit_shell_dm_pending = true;
		s_exit_shell_dm_resume = pc + 2u;
		s_exit_shell_dm_app0 = app0;
		s_exit_shell_dm_app1 = app1;
		s_exit_shell_dm_selector = r->gpr[8];
		s_exit_shell_dm_calls++;
		fprintf(stderr,
		        "[APP-DISPLAY-REQUEST] seq=%llu app0=%08x app1=%08x "
		        "selector=%08x d1=%08x a0=%08x a1=%08x a7=%08x pc=%08x\n",
		        (unsigned long long)s_exit_shell_dm_calls, app0, app1,
		        r->gpr[8], r->gpr[9], r->gpr[16], r->gpr[17], r->gpr[1], pc);
	}
	/* GetOSEvent, WaitNextEvent, GetNextEvent, and EventAvail all return to the
	 * instruction immediately following their two-byte A-line word. One pending
	 * call is sufficient because the 68k task cannot enter a second event trap
	 * before the first returns. */
	if (deus_foreground &&
	    (opcode == 0xa031u || opcode == 0xa860u ||
	     opcode == 0xa970u || opcode == 0xa971u)) {
		s_exit_shell_event_calls++;
		s_exit_shell_event_pending = true;
		s_exit_shell_event_trap = opcode;
		s_exit_shell_event_resume = pc + 2u;
		s_exit_shell_event_record = r->gpr[16];
		s_exit_shell_event_mask = r->gpr[8];
		s_exit_shell_event_follow_left = 12u;
		s_exit_shell_event_follow_previous = pc;
		fprintf(stderr,
		        "[DEUS-EVENT-CALL] seq=%llu trap=%04x pc=%08x bpc=%08x "
		        "mask=%08x record=%08x a7=%08x\n",
		        (unsigned long long)s_exit_shell_event_calls, opcode, pc, bpc,
		        s_exit_shell_event_mask, s_exit_shell_event_record, r->gpr[23]);
	}
	/* The NewWorld ADB bridge only establishes delivery to the guest keyboard
	 * driver. Observe the driver's authentic Event Manager producer next. A0 is
	 * PostEvent.what and D0 is PostEvent.message under the 68k trap ABI used by
	 * the existing disk/CD producers. Never create or edit an EventRecord here:
	 * doing so would turn a missing producer into a forged application result. */
	if (opcode == 0xa02fu) {
		s_exit_shell_postevent++;
		const uint32_t what = r->gpr[16];
		if (what == 3u || what == 4u || what == 5u) {
			s_exit_shell_key_postevent++;
			const bool deus = ns_m18_current_app_is_deus_ex();
			if (deus) s_exit_shell_deus_key_postevent++;
			if (s_exit_shell_key_postevent_lines < 64u) {
				s_exit_shell_key_postevent_lines++;
				fprintf(stderr,
				        "[KEY-POSTEVENT] seq=%u app=%s what=%u message=%08x "
				        "pc=%08x bpc=%08x d1=%08x a1=%08x a7=%08x\n",
				        s_exit_shell_key_postevent_lines,
				        deus ? "deus-ex" : "other", what, r->gpr[8], pc,
				        bpc, r->gpr[9], r->gpr[17], r->gpr[23]);
			}
		}
	}
	if (opcode != 0xa9f4u) return;

	s_exit_shell_hits++;
	uint32_t stack0 = 0;
	const bool stack_ok = ns_m18_ati_mode_read32(r->gpr[23], &stack0);
	fprintf(stderr,
	        "[EXIT-TO-SHELL] hit=%llu app0=%08x app1=%08x pc=%08x bpc=%08x d0=%08x d1=%08x "
	        "a0=%08x a1=%08x a7=%08x stack0=%s%08x trail=",
	        (unsigned long long)s_exit_shell_hits, app0, app1, pc, bpc,
	        r->gpr[8], r->gpr[9], r->gpr[16], r->gpr[17], r->gpr[23],
	        stack_ok ? "" : "unsafe:", stack0);
	const unsigned start = (s_exit_shell_trail_next + 16u -
	                        s_exit_shell_trail_count) % 16u;
	for (unsigned i = 0; i < s_exit_shell_trail_count; i++)
		fprintf(stderr, "%s%08x", i ? "," : "",
		        s_exit_shell_trail[(start + i) % 16u]);
	fputc('\n', stderr);
	ns_m18_exit_exception_dump(false);
}

/* The CPU core deliberately does not depend on the Unix frontend's main.h.
 * Keep this C-linkage diagnostic ABI POD-only so the read-only join does not
 * pull platform UI headers into JIT code. */
struct NSATIRepaintLedgerState {
	uint64 action_id, jit_store_next, jit_store_capacity, jit_store_overflow;
	uint64 jit_store_generation, close_action_id, refresh_generation, mode_generation;
	uint32 watch_offsets[4];
	bool enabled, boot_store_control, direct_window_started, direct_covered;
};
extern "C" bool NSATIRepaintLedgerGetState(NSATIRepaintLedgerState *state);
extern "C" bool NSATIRepaintLedgerGenerationState(uint64 generation,
	uint32 decoded_xrgb[4]);
enum {
	NS_ATI_WATCH_ADAPTER_R100_QD_LOCAL = 2u,
	NS_ATI_WATCH_PIXEL_RGB555_BE_LOCAL = 1u,
	NS_ATI_WATCH_PIXEL_XRGB8888_BE_LOCAL = 2u
};
struct NSATIWatchEntry {
	uint32 host_x, host_y, source_x, source_y;
	uint32 pixel_addr, pixel_bytes, aligned_cell_addr, cell_lane;
	uint32 raw_guest_cell, normalized_xrgb;
};
struct NSATIWatchManifest {
	uint32 abi_version, struct_size, adapter, pixel_format;
	uint32 vendor_id, device_id;
	char of_name[32];
	uint32 aperture_base, aperture_bytes, scanout_base, scanout_extent_bytes;
	uint32 pixmap_base, row_bytes;
	uint32 guest_width, guest_height, host_width, host_height;
	uint64 mode_generation, refresh_generation, close_action, run_nonce;
	uint64 screenshot_hash_fnv1a64;
	char screenshot_path[512];
	uint32 valid_mask;
	NSATIWatchEntry entries[4];
};
struct NSATIWatchEvidence {
	uint64 refresh_generation, mode_generation, close_action;
	uint64 close_chord_start_action, close_chord_end_action;
	uint64 jit_trace_generation, jit_trace_head;
};
extern "C" bool NSATIWatchManifestSnapshot(NSATIWatchManifest *manifest);
extern "C" bool NSATIWatchEvidenceSnapshot(NSATIWatchEvidence *evidence);
extern "C" bool NSATIWatchCausalSnapshot(NSATIWatchManifest *manifest,
	NSATIWatchEvidence *evidence);
extern "C" bool ppc_jit_tracedb_match(uint64 begin, uint64 end,
	uint32 pc, uint32 address, uint32 value, uint32 size,
	uint64 *first_sequence, uint32 *matches);
extern "C" bool ppc_jit_tracedb_range_count(uint64 begin, uint64 end,
	uint32 address, uint32 bytes, uint64 *last_sequence,
	uint32 *last_pc, uint32 *last_value, uint32 *matches);

/* The loader observer compares the architectural diagnostic view with the
 * DR's original serving view and refuses disagreement. Neither read authorizes
 * an access or changes PTE R/C bits; equality is not allocation authority. */
static bool ns_loader_read_family()
{
 return MachineProfileIsNewWorld() && PagedMmuEnabled() && RomCompatIsV0228();
}
static bool ns_loader_read_context(powerpc_registers *r,uintptr_t *owner,
 uint64_t *scope,unsigned *depth)
{
 const auto &tls=s_guest_data_mmu_cpu_tls;
 if (!tls.owner_cookie || tls.registers!=r || !tls.scope_serial) return false;
 *owner=tls.owner_cookie; *scope=tls.scope_serial;
 *depth=reinterpret_cast<powerpc_cpu *>(tls.owner_cookie)->current_execute_depth();
 return *depth>0;
}
static bool ns_loader_read_host16(uint32_t pa,uint16_t *out)
{
 if (pa==0xffffffffu || vm_is_mmio(pa) ||
     !((guest_range_ok(pa,RAMBase,RAMSize) && guest_range_ok(pa+1,RAMBase,RAMSize)) ||
       ((pa-ROMBase)<ROM_SIZE && (pa+1-ROMBase)<ROM_SIZE))) return false;
 return ns_m18_host_read16((uint64_t)NATMEM_OFFSET+pa,out);
}
static bool ns_loader_read_data16(uint32_t ea,uint16_t *out)
{
 uint32_t pa=0,last=0; uint16_t arch=0,served=0;
 if (!ns_m18_natmem_emu_base || ea==0xffffffffu ||
     !pml_live_translate_arch_data(ea,&pa) ||
     !pml_live_translate_arch_data(ea+1,&last) || pa==0xffffffffu || last!=pa+1 ||
     !ns_loader_read_host16(pa,&arch) ||
     !ns_m18_host_read16(ns_loader_read_host_addr(ea),&served) || arch!=served) return false;
 *out=served; return true;
}
static bool ns_loader_read_ifetch32(uint32_t ea,uint32_t *out)
{
 uint32_t pa=0,last=0; uint16_t hi=0,lo=0;
 if (ea>0xfffffffbu || !pml_live_translate_arch_instruction(ea,&pa) ||
     !pml_live_translate_arch_instruction(ea+3,&last) ||
     pa>0xfffffffbu || last!=pa+3 ||
     !ns_loader_read_host16(pa,&hi) || !ns_loader_read_host16(pa+2,&lo)) return false;
 *out=(uint32_t(hi)<<16)|lo; return true;
}
static uint64_t ns_loader_read_generation() { return pml_live_get_mutation_generation(); }
#include "ppc-loader-read-observer.inc"
/* Asset-free native barrier control only. The emitter requires one literal
 * NS_TEST_HEX/NS_TEST_JIT program; the real observer sees an unqualified context.
 * Clobber ABI-volatile caches after the actual callback to expose missed spills
 * or stale allocator entries without modifying any architectural register. */
extern "C" void ns_loader_read_native_fixture(powerpc_registers *r,uint32_t pc,
 uint32_t op,uint32_t lane)
{
 ns_loader_read_instruction(r,pc,op,lane);
 fprintf(stderr,"[LOADER-READ-NATIVE-FIXTURE] SYNTHETIC callback=production clobber=volatile\n");
#if defined(__aarch64__)
 asm volatile(
  "mov x0,#37\n mov x1,#37\n mov x2,#37\n mov x3,#37\n"
  "mov x4,#37\n mov x5,#37\n mov x6,#37\n mov x7,#37\n"
  "mov x8,#37\n mov x9,#37\n mov x10,#37\n mov x11,#37\n"
  "mov x12,#37\n mov x13,#37\n mov x14,#37\n mov x15,#37\n"
  "mov x16,#37\n mov x17,#37\n cmp x0,x1\n"
  "movi v0.16b,#37\n movi v1.16b,#37\n movi v2.16b,#37\n movi v3.16b,#37\n"
  "movi v4.16b,#37\n movi v5.16b,#37\n movi v6.16b,#37\n movi v7.16b,#37\n"
  "movi v16.16b,#37\n movi v17.16b,#37\n movi v18.16b,#37\n movi v19.16b,#37\n"
  "movi v20.16b,#37\n movi v21.16b,#37\n movi v22.16b,#37\n movi v23.16b,#37\n"
  "movi v24.16b,#37\n movi v25.16b,#37\n movi v26.16b,#37\n movi v27.16b,#37\n"
  "movi v28.16b,#37\n movi v29.16b,#37\n movi v30.16b,#37\n movi v31.16b,#37\n"
  :::"x0","x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11",
  "x12","x13","x14","x15","x16","x17","v0","v1","v2","v3","v4","v5","v6","v7",
  "v16","v17","v18","v19","v20","v21","v22","v23","v24","v25","v26","v27","v28","v29","v30","v31","cc");
#endif
}



static void jit_ring_record_armed(powerpc_registers *r, char type,
                                  uint32 from_pc, uint32 to_pc, uint32 opcode) {
	jit_ring_rec *rec = &jit_ring[jit_ring_idx & jit_ring_mask];
	jit_ring_idx++;
	rec->type = type; rec->from_pc = from_pc; rec->to_pc = to_pc; rec->opcode = opcode;
	rec->r1 = r->gpr[1];
	rec->r24 = r->gpr[24]; rec->r27 = r->gpr[27]; rec->r29 = r->gpr[29];
	rec->lr = r->lr; rec->ctr = r->ctr; rec->cr = r->cr.get();
	for (int i = 0; i < 8; i++) rec->a[i] = r->gpr[16 + i];
	for (int i = 0; i < 8; i++) rec->d[i] = r->gpr[8 + i];  /* 68k D0-D7 */
	/* NS_M18_PC68K_SAMPLE=<stride>  (#240, DIAGNOSTIC-ONLY, default-OFF) — an ENGINE-INDEPENDENT
	 * 68k-PC sampler for the DR interp-vs-JIT divergence adjudication. The pre-existing HOT-68K
	 * sampler fires only on the JIT block-entry path, so under a sustained NS_M18_INTERP_WINDOW it
	 * goes silent — which the tooling doc mis-read as "the 68k PC went elsewhere". This prints the
	 * emulated 68k PC (rec->r24 = gpr[24]) + the PPC block PC (from_pc) + engine type ('J'/'C'/'I')
	 * every <stride> ring records, from BOTH engines, so the JIT-park r24 and the interp-window r24
	 * can be compared directly (same r24 => same spin bucketed differently, NOT a real divergence).
	 * Rare (stride ~1M => ~100 lines / 100M-record park), so a direct fprintf is not VBL-toxic.
	 * Read-only; requires NS_JIT_TRACE_RING=1 (rides the ring record). */
	{
		static int64_t pcs_stride = -1;   // -1 unparsed, 0 off, >0 stride
		static uint64_t pcs_next = 0;
		if (pcs_stride < 0) {
			const char *e = getenv("NS_M18_PC68K_SAMPLE");
			pcs_stride = (e && *e) ? (int64_t)strtoull(e, NULL, 0) : 0;
			if (pcs_stride < 0) pcs_stride = 0;
			if (pcs_stride > 0) {
				pcs_next = (uint64_t)pcs_stride;
				fprintf(stderr, "[PC68K-SAMPLE] armed stride=%lld (engine-independent 68k-PC r24 sampler; #240)\n",
				        (long long)pcs_stride);
			}
		}
		if (pcs_stride > 0 && g_ns_recno >= pcs_next) {
			pcs_next = g_ns_recno + (uint64_t)pcs_stride;
			/* #284: ALSO sample the 68k SR. DERIVED from the DR's own exception-frame
			 * builder (arena 0x6806d280-0x6806d294, disassembled):
			 *     rlwinm r4, r25, 8, 16, 23   ; r4 = (r25 rotl 8) & 0x0000ff00 = the SR
			 *     sthu   r4, -8(r1)           ;   pushed as the frame's SR word
			 *     stw    r24, 2(r1)           ;   pushed as the frame's PC longword
			 * so r25 is a PACKED SR (its low byte = SR>>8, hence mask = r25 & 7) and
			 * r24 is the 68k PC. This prints the (68k PC, IPL) pair for EVERY sampled
			 * 68k instruction -- the interrupt-delivery-independent joint distribution. */
			const uint32 sr25  = r->gpr[25];
			const uint32 sr68k = ((sr25 << 8) | (sr25 >> 24)) & 0x0000ff00u;
			fprintf(stderr, "[PC68K-SAMPLE] g_recno=%llu ring=%u type=%c r24(68kPC)=%08x ppc_blk(from_pc)=%08x lr=%08x r25=%08x SR=%04x IPL=%u\n",
			        (unsigned long long)g_ns_recno, jit_ring_idx, type, rec->r24, from_pc, rec->lr,
			        sr25, sr68k, (unsigned)(sr25 & 7u));
			fflush(stderr);
		}
	}

	/* NS_JIT_WATCH_ADDR=<hex>[:<lenhex>][,<hex>[:<lenhex>]...]: generic software
	 * watchpoints on up to 8 guest words.  After every recorded event, read each
	 * (4-aligned) word and report every change, identifying the block/event that
	 * made it.
	 * Span form (instr-hardening item 1): ADDR:LEN (both hex, no 0x; LEN in
	 * bytes, capped at 0x10) expands to one watch entry PER WORD — so
	 * `168:8` watches 0x168 AND 0x16c (the Ticks long: its LSB lives in 0x16c,
	 * the word that was historically watch-blind). A span consumes one of the
	 * 8 slots per word; excess words are dropped with a stderr note.  The cap
	 * was raised 4 -> 8 because the per-record cost is one vm_is_mmio + one
	 * vm_read_memory_4 + compare per slot — trivial next to the ~30-field ring
	 * record this rides on, and the recorder only runs under NS_JIT_TRACE_RING=1.
	 * Periodic sampling (same item): ONE shared record-observation counter
	 * drives logarithmic sample points (1, 10, 100, ...); at each sample
	 * point a [WATCH-SAMPLE] line is emitted for every watched word,
	 * independent of change edges, so "frozen vs moving" is provable
	 * even in a value-identical-store (e.g. zero-over-zero) regime where the
	 * change detector below is structurally blind.
	 * NS_JIT_WATCH_DUMPS=<n> (default 3): how many of the first changes also
	 * dump the trace ring (set 0 when watching busy locations like stack slots).
	 * NS_JIT_WATCH_DUMP_MATCH=ADDR:OLD:NEW (hex, no 0x; OLD may be *): spend that budget only
	 * on the exact word transition. #2043 needs a late descriptor binding's
	 * predecessor ring; earlier setup writes otherwise consume every dump.
	 * This filters dumps only, not [WATCH], baselines, samples, or FOLLOW.
	 * A malformed filter, including an empty one, refuses all dumps instead of widening capture.
	 * NS_JIT_WATCH_FOLLOW=<pc>:rN[@<addr>=<value>]: on the first matching
	 * watched change, add the word address held in rN to this watch set.  The
	 * optional watched-address/new-value predicate makes a busy shared scratch
	 * usable as a trigger without accidentally following an earlier operation.
	 * NS_JIT_WATCH_FOLLOW_SKIP=<n> skips n exact trigger transitions first;
	 * this selects a later repeat without weakening the trigger predicate.
	 * Used for the bug-#2 hunt: watch the CD-ROM DrvSts flags word and the
	 * Device Manager argument slot simultaneously. */
	{
		enum { AWATCH_MAX = 8 };
		static int      awatch_state = -1;   /* -1 unread, 0 off, N = count */
		static uint32   awatch_addr[AWATCH_MAX];
		static uint32   awatch_last[AWATCH_MAX];
		static bool     awatch_have_last[AWATCH_MAX];
		static uint64   awatch_obs = 0;      /* records observed since watch init */
		static int      awatch_dumps = 0;
		static int      awatch_dump_budget = 3;
		static bool     awatch_dump_match_set = false;
		static bool     awatch_dump_match_valid = false;
		static bool     awatch_dump_match_any_old = false;
		static uint32   awatch_dump_match_addr = 0;
		static uint32   awatch_dump_match_old = 0;
		static uint32   awatch_dump_match_new = 0;
		static bool     awatch_regs = false;
		static bool     awatch_follow_enabled = false;
		static bool     awatch_follow_done = false;
		static int      awatch_follow_reg = -1;
		static uint32   awatch_follow_pc = 0;
		static bool     awatch_follow_has_match = false;
		static uint32   awatch_follow_match_addr = 0;
		static uint32   awatch_follow_match_value = 0;
		static uint64   awatch_follow_skip = 0;
		static uint64   awatch_follow_matches = 0;
		if (awatch_state < 0) {
			const char *e = getenv("NS_JIT_WATCH_ADDR");
			awatch_state = 0;
			if (e && *e) {
				char buf[128]; strncpy(buf, e, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
				char *save = NULL;
				for (char *tok = strtok_r(buf, ",", &save); tok && awatch_state < AWATCH_MAX;
				     tok = strtok_r(NULL, ",", &save)) {
					uint32 addr = (uint32)strtoul(tok, NULL, 16) & ~3u;
					uint32 len = 4;
					const char *colon = strchr(tok, ':');
					if (colon) {
						len = (uint32)strtoul(colon + 1, NULL, 16);
						if (len < 4) len = 4;
						if (len > 0x10) {
							fprintf(stderr, "[WATCH] span %08x:%x clamped to 0x10 bytes\n", addr, len);
							len = 0x10;
						}
						len = (len + 3) & ~3u;
					}
					uint32 added = 0;
					for (uint32 off = 0; off < len; off += 4) {
						if (awatch_state >= AWATCH_MAX) {
							fprintf(stderr, "[WATCH] slot cap (%d words) reached — %08x.. dropped\n",
							        AWATCH_MAX, addr + off);
							break;
						}
						awatch_addr[awatch_state++] = addr + off;
						added++;
					}
					if (colon && len > 4)
						fprintf(stderr, "[WATCH] span %08x:%x -> %u word slot(s)\n",
						        addr, len, added);
				}
			}
			const char *d = getenv("NS_JIT_WATCH_DUMPS");
			if (d) awatch_dump_budget = atoi(d);
			const char *dm = getenv("NS_JIT_WATCH_DUMP_MATCH");
			if (dm) {
				awatch_dump_match_set = true;
				uint32 value[3] = {0, 0, 0};
				const char *p = dm;
				awatch_dump_match_valid = true;
				for (int field = 0; field < 3 && awatch_dump_match_valid; field++) {
					if (field == 1 && p[0] == '*' && p[1] == ':') {
						awatch_dump_match_any_old = true;
						p += 2;
						continue;
					}
					int digits = 0;
					while (*p && *p != ':') {
						unsigned nibble;
						if (*p >= '0' && *p <= '9') nibble = (unsigned)(*p - '0');
						else if (*p >= 'a' && *p <= 'f') nibble = (unsigned)(*p - 'a' + 10);
						else if (*p >= 'A' && *p <= 'F') nibble = (unsigned)(*p - 'A' + 10);
						else { awatch_dump_match_valid = false; break; }
						if (++digits > 8) { awatch_dump_match_valid = false; break; }
						value[field] = (value[field] << 4) | nibble;
						p++;
					}
					if (!digits || (field < 2 ? *p != ':' : *p != 0))
						awatch_dump_match_valid = false;
					else if (field < 2) p++;
				}
				if (awatch_dump_match_valid && !(value[0] & 3u)) {
					awatch_dump_match_addr = value[0];
					awatch_dump_match_old = value[1];
					awatch_dump_match_new = value[2];
					if (awatch_dump_match_any_old)
						fprintf(stderr, "[WATCH-DUMP-MATCH] armed addr=%08x old=* new=%08x\n",
						        value[0], value[2]);
					else
						fprintf(stderr, "[WATCH-DUMP-MATCH] armed addr=%08x old=%08x new=%08x\n",
						        value[0], value[1], value[2]);
				} else {
					awatch_dump_match_valid = false;
					fprintf(stderr, "[WATCH-DUMP-MATCH] invalid spec '%s' (expected aligned ADDR:OLD:NEW hex, OLD may be *); dumps disabled\n", dm);
				}
			}
			const char *wr = getenv("NS_JIT_WATCH_REGS");
			awatch_regs = wr && *wr && atoi(wr) != 0;
			const char *wf = getenv("NS_JIT_WATCH_FOLLOW");
			if (wf && *wf) {
				char buf[96];
				strncpy(buf, wf, sizeof(buf) - 1);
				buf[sizeof(buf) - 1] = 0;
				char *colon = strchr(buf, ':');
				char *at = colon ? strchr(colon + 1, '@') : NULL;
				if (at) *at = 0;
				if (colon) {
					*colon = 0;
					char *reg = colon + 1;
					if (*reg == 'r' || *reg == 'R') reg++;
					char *reg_end = NULL;
					long regno = strtol(reg, &reg_end, 10);
					awatch_follow_pc = (uint32)strtoul(buf, NULL, 16);
					if (reg_end != reg && *reg_end == 0 && regno >= 0 && regno < 32) {
						awatch_follow_reg = (int)regno;
						awatch_follow_enabled = true;
					}
				}
				if (awatch_follow_enabled && at) {
					char *match = at + 1;
					char *equals = strchr(match, '=');
					if (equals) {
						*equals = 0;
						awatch_follow_match_addr = (uint32)strtoul(match, NULL, 16) & ~3u;
						awatch_follow_match_value = (uint32)strtoul(equals + 1, NULL, 16);
						awatch_follow_has_match = true;
					} else {
						awatch_follow_enabled = false;
					}
				}
				const char *wfs = getenv("NS_JIT_WATCH_FOLLOW_SKIP");
				if (wfs && *wfs)
					awatch_follow_skip = (uint64)strtoull(wfs, NULL, 0);
				if (awatch_follow_enabled)
					fprintf(stderr, "[WATCH-FOLLOW] armed pc=%08x r%d%s skip=%llu\n",
					        awatch_follow_pc, awatch_follow_reg,
					        awatch_follow_has_match ? " with exact watched addr/value predicate" : "",
					        (unsigned long long)awatch_follow_skip);
				else
					fprintf(stderr, "[WATCH-FOLLOW] invalid spec '%s' (expected PC:rN[@ADDR=VALUE])\n", wf);
			}
		}
		if (awatch_state > 0) {
			awatch_obs++;
			/* Logarithmic sample point? (1, 10, 100, ...) */
			bool sample = false;
			for (uint64 p = 1; p <= awatch_obs; p *= 10)
				if (awatch_obs == p) { sample = true; break; }
			for (int w = 0; w < awatch_state; w++) {
				// M1: device reads are side-effecting; tools must never touch them (§2b).
				if (vm_is_mmio(awatch_addr[w])) continue;
				uint32 now = vm_read_memory_4(awatch_addr[w]);
				if (sample) {
					/* Edge-independent value sample: NOT a change report. Proves
					 * frozen-vs-moving even when stores are value-identical. */
					fprintf(stderr, "[WATCH-SAMPLE addr=%08x value=%08x obs=%llu record=#%u pc=%08x]\n",
					        awatch_addr[w], now, (unsigned long long)awatch_obs,
					        jit_ring_idx, from_pc);
				}
				if (awatch_have_last[w] && now != awatch_last[w]) {
					fprintf(stderr, "[WATCH] pc=%08x addr=%08x value=%08x  (was %08x record #%u type=%c block %08x->%08x sp=%08x r24=%08x)\n",
					        from_pc, awatch_addr[w], now, awatch_last[w], jit_ring_idx, type, from_pc, to_pc,
					        rec->r1, rec->r24);
					/* A block label names the observation boundary, not necessarily the
					 * instruction that stored the watched word.  Opt-in operand snapshots
					 * let a no-chain positive control identify a producer's real source
					 * pointer instead of turning the boundary PC into a false dataflow claim. */
					if (awatch_regs)
						fprintf(stderr,
						        "[WATCH-REGS] pc=%08x r3=%08x r4=%08x r5=%08x r6=%08x "
						        "r7=%08x r8=%08x r11=%08x r12=%08x r17=%08x r30=%08x lr=%08x\n",
						        from_pc, r->gpr[3], r->gpr[4], r->gpr[5], r->gpr[6],
						        r->gpr[7], r->gpr[8], r->gpr[11], r->gpr[12],
						        r->gpr[17], r->gpr[30], rec->lr);
					if (awatch_follow_enabled && !awatch_follow_done &&
					    from_pc == awatch_follow_pc &&
					    (!awatch_follow_has_match ||
					     (awatch_addr[w] == awatch_follow_match_addr &&
					      now == awatch_follow_match_value))) {
						awatch_follow_matches++;
						if (awatch_follow_matches <= awatch_follow_skip) {
							fprintf(stderr, "[WATCH-FOLLOW] skipped trigger %llu/%llu pc=%08x addr=%08x value=%08x\n",
							        (unsigned long long)awatch_follow_matches,
							        (unsigned long long)awatch_follow_skip,
							        from_pc, awatch_addr[w], now);
						} else {
							/* Arm from the register snapshot at this exact observation boundary.
							 * Reading MMIO here could acknowledge a device, and starting without
							 * a baseline would falsely blame the next block for the old value. */
							uint32 raw = r->gpr[awatch_follow_reg];
							uint32 addr = raw & ~3u;
							awatch_follow_done = true;
							if (vm_is_mmio(addr)) {
								fprintf(stderr, "[WATCH-FOLLOW] rejected MMIO r%d=%08x at pc=%08x\n",
								        awatch_follow_reg, raw, from_pc);
							} else {
							int duplicate = -1;
							for (int i = 0; i < awatch_state; i++)
								if (awatch_addr[i] == addr) { duplicate = i; break; }
							if (duplicate >= 0) {
								fprintf(stderr, "[WATCH-FOLLOW] r%d=%08x already watched in slot %d\n",
								        awatch_follow_reg, raw, duplicate);
							} else if (awatch_state >= AWATCH_MAX) {
								fprintf(stderr, "[WATCH-FOLLOW] slot cap (%d words) reached; r%d=%08x not followed\n",
								        AWATCH_MAX, awatch_follow_reg, raw);
							} else {
								int slot = awatch_state++;
								awatch_addr[slot] = addr;
								awatch_last[slot] = vm_read_memory_4(addr);
								awatch_have_last[slot] = true;
								fprintf(stderr,
								        "[WATCH-FOLLOW] pc=%08x r%d=%08x addr=%08x value=%08x slot=%d\n",
								        from_pc, awatch_follow_reg, raw, addr,
								        awatch_last[slot], slot);
							}
							}
						}
					}
					fflush(stderr);
					/* A descriptor's late target transition needs the predecessor ring.
					 * Only the dump budget is filtered: every change still updates the
					 * baseline and can trigger FOLLOW. Invalid filters fail closed. */
					if (awatch_dumps < awatch_dump_budget &&
					    (!awatch_dump_match_set ||
					     (awatch_dump_match_valid && awatch_addr[w] == awatch_dump_match_addr &&
					      (awatch_dump_match_any_old || awatch_last[w] == awatch_dump_match_old) &&
					      now == awatch_dump_match_new))) {
						awatch_dumps++;
						ppc_jit_dump_trace_ring();
					}
				}
				awatch_last[w] = now;
				awatch_have_last[w] = true;
			}
			if (sample) fflush(stderr);
		}
	}

	/* NS_M18_RANGE_WATCH=<addr_hex>:<len_hex> (#1208 Task-0, diagnosis-only) — bulk
	 * write-chronology tracker for a bounded guest address range, riding the same
	 * ring-record observation cadence as NS_JIT_WATCH_ADDR above (requires
	 * NS_JIT_TRACE_RING=1). Built for the Photoshop e2e host SIGSEGV (#1208): the
	 * fault range 0x00f14000-0x00f15000 is too big for AWATCH_MAX's 8-word cap, and
	 * the crash dump's post-mortem re-read of guest memory (sheepshaver_glue.cpp's
	 * dump_disassembly()) cannot distinguish "this is what was here at fault time"
	 * from "this changed after the fault" — see I1208-PHOTOSHOP-JIT-SIGSEGV-ROOT-CAUSE.md.
	 * This snapshots the WHOLE range once at arm time, then diffs it word-by-word at
	 * every ring-record boundary and reports every changed word with old/new value,
	 * the observing block's from_pc/to_pc/type, sp, r24 -- exactly like NS_JIT_WATCH_ADDR,
	 * just at range scale (up to 0x1000 bytes = 1024 words) instead of 8 slots.
	 * Same caveat as NS_JIT_WATCH_ADDR applies: this identifies the BLOCK BOUNDARY at
	 * which a change became visible, not necessarily the exact instruction that wrote
	 * it (two writes to the same word inside one block, or between two observations,
	 * collapse to one reported transition) -- a real limitation, not a claim of
	 * per-instruction interception. It is intentionally read-only (vm_read_memory_4
	 * only) so it cannot itself perturb the race it is trying to observe.
	 * A companion hook in invalidate_cache_range() (this file, below) reports any
	 * icbi/isync-driven invalidation whose range overlaps the watched range, so a
	 * write immediately followed (or NOT followed) by an invalidation call is
	 * directly visible in the same log stream. */
	{
		enum { RWATCH_MAX_WORDS = 0x1000 / 4 };
		static int      rwatch_state = -1;    // -1 unparsed, 0 off, 1 armed
		static uint32   rwatch_lo = 0, rwatch_hi = 0; // [lo, hi) byte range, 4-aligned
		static uint32  *rwatch_snap = NULL;    // last-seen word values
		static bool     rwatch_have_snap = false;
		static uint64   rwatch_changes = 0;
		static const uint64 RWATCH_LOG_BUDGET = 2000; // avoid runaway logging on a hot word
		if (rwatch_state < 0) {
			const char *e = getenv("NS_M18_RANGE_WATCH");
			rwatch_state = 0;
			if (e && *e) {
				char buf[64]; strncpy(buf, e, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
				char *colon = strchr(buf, ':');
				uint32 addr = (uint32)strtoul(buf, NULL, 16) & ~3u;
				uint32 len = colon ? (uint32)strtoul(colon + 1, NULL, 16) : 0x1000;
				if (len == 0) len = 0x1000;
				if (len > 0x1000) {
					fprintf(stderr, "[RANGE-WATCH] len %#x clamped to 0x1000\n", len);
					len = 0x1000;
				}
				len = (len + 3) & ~3u;
				rwatch_lo = addr;
				rwatch_hi = addr + len;
				rwatch_snap = (uint32 *)malloc((len / 4) * sizeof(uint32));
				rwatch_state = rwatch_snap ? 1 : 0;
				if (rwatch_state)
					fprintf(stderr, "[RANGE-WATCH] armed [%08x, %08x) (%u words), budget=%llu (#1208)\n",
					        rwatch_lo, rwatch_hi, len / 4, (unsigned long long)RWATCH_LOG_BUDGET);
				else
					fprintf(stderr, "[RANGE-WATCH] malloc failed, disabled\n");
			}
		}
		if (rwatch_state == 1) {
			uint32 nwords = (rwatch_hi - rwatch_lo) / 4;
			for (uint32 i = 0; i < nwords; i++) {
				uint32 addr = rwatch_lo + i * 4;
				if (vm_is_mmio(addr)) continue; // M1 side-effect rule (§2b)
				uint32 now = vm_read_memory_4(addr);
				if (rwatch_have_snap && now != rwatch_snap[i]) {
					rwatch_changes++;
					if (rwatch_changes <= RWATCH_LOG_BUDGET) {
						fprintf(stderr,
						        "[RANGE-WATCH] #%llu pc=%08x addr=%08x value=%08x (was %08x) "
						        "record=#%u type=%c block %08x->%08x sp=%08x r24=%08x lr=%08x\n",
						        (unsigned long long)rwatch_changes, from_pc, addr, now, rwatch_snap[i],
						        jit_ring_idx, type, from_pc, to_pc, rec->r1, rec->r24, rec->lr);
					} else if (rwatch_changes == RWATCH_LOG_BUDGET + 1) {
						fprintf(stderr, "[RANGE-WATCH] log budget (%llu) exhausted; still counting silently\n",
						        (unsigned long long)RWATCH_LOG_BUDGET);
					}
				}
				rwatch_snap[i] = now;
			}
			rwatch_have_snap = true;
		}
	}

	/* NS_M18_HANDLE_HDR_WATCH=<masterptr_hex> (#201, diagnosis-only) — RELOCATION-FOLLOWING
	 * block-header watch. A relocatable Mac handle's block MOVES, so a fixed-address watch
	 * misses writes to its header. This follows the master pointer at <masterptr> to the
	 * current block DATA base, then watches the MemMgr header words that precede it — for
	 * this tree-MemMgr the master pointer points to blockbase+0xc, so the tag+logical-size
	 * word is at base-0x8 and the physical-size word at base-0x4 (verified vs the #201 park
	 * block 0x10013290: masterptr 0x1001329c, [-8]=0xab00000a, [-4]=0x20). We report:
	 *   - RELOC: the master pointer changed (block relocated) + the new header words, and
	 *   - IN-PLACE: a header word changed while the block stayed put (the direct writer),
	 * each with the writing JIT block pc + 68k r24 + ring idx. Used to name the 0xfc->0xa
	 * logical-size corruption's writer. Read-only; no-op unless the env is set. */
	{
		static int    hw_state = -1;      // -1 unparsed, 0 off, 1 on
		static uint32 hw_master = 0;      // the master-pointer cell (env)
		static uint32 hw_base = 0;        // last observed block DATA base
		static uint32 hw_hdr[4];          // last header words at base + {-0xc,-8,-4,0}
		static bool   hw_have = false;
		if (hw_state < 0) {
			const char *e = getenv("NS_M18_HANDLE_HDR_WATCH");
			if (e && *e && strcmp(e, "0")) {
				hw_master = (uint32)strtoul(e, NULL, 16); hw_state = 1;
				fprintf(stderr, "[HDR-WATCH] armed master=%08x (watch header at base-0xc..base+0)\n", hw_master);
			} else hw_state = 0;
		}
		if (hw_state == 1 && !vm_is_mmio(hw_master)) {
			uint32 base = vm_read_memory_4(hw_master);
			if (guest_range_ok(base, RAMBase, 0x10000000u)) {   // a sane System-heap data ptr (#1173: guest_ptr_bounds.h)
				static const int off[4] = { -0xc, -8, -4, 0 };
				bool reloc = hw_have && (base != hw_base);
				uint32 cur[4];
				for (int k = 0; k < 4; k++) cur[k] = vm_read_memory_4(base + (uint32)off[k]);
				if (reloc) {
					fprintf(stderr, "[HDR-WATCH] RELOC master*=%08x->%08x pc=%08x r24=%08x rec#%u hdr[-c,-8,-4,0]= %08x %08x %08x %08x\n",
					        hw_base, base, from_pc, rec->r24, jit_ring_idx, cur[0], cur[1], cur[2], cur[3]);
					// #201 fix Task-0: probe the free-block tree for the LIVE master-pointer
					// cell (hw_master) at a HEALTHY moment (mp points to a valid high block),
					// and again at the CLOBBER (mp reverts to a low self-adjacent value). If
					// the mp cell is inside a free node while healthy => the tree presents the
					// live mp-block region as free (setup-fault); if only at/after the clobber
					// => a later free/re-insert (runtime-fault).
					static bool tp_healthy = false, tp_clobber = false;
					if (!tp_healthy && base >= 0x10040000u) {
						tp_healthy = true;
						ns_m18_free_tree_probe("HEALTHY", hw_master);
					}
					if (!tp_clobber && base < 0x10010000u && hw_base >= 0x10040000u) {
						tp_clobber = true;
						ns_m18_free_tree_probe("CLOBBER", hw_master);
					}
				} else if (hw_have) {
					for (int k = 0; k < 4; k++)
						if (cur[k] != hw_hdr[k])
							fprintf(stderr, "[HDR-WATCH] IN-PLACE [%08x]=%08x (was %08x, base%+d) pc=%08x r24=%08x rec#%u\n",
							        base + (uint32)off[k], cur[k], hw_hdr[k], off[k], from_pc, rec->r24, jit_ring_idx);
				}
				for (int k = 0; k < 4; k++) hw_hdr[k] = cur[k];
				hw_base = base; hw_have = true;
			}
		}
	}

	/* NS_M18_FREE_TRIGGER=1 (#201, diagnosis-only) — catch the free-block-tree INSERT
	 * (0x50037d74 routine; loop 0x50037d88) at the moment it inserts the master-pointer
	 * block region that holds the LIVE accl handle 0x10003404, and dump the 68k CALL CHAIN
	 * (a6-frame return-address links) that led to the free. Discriminates the #201 fix
	 * lever: (X) allocator pressure-purge/GrowZone, (Y) an explicit accl DisposeHandle
	 * cadence, or (Z) an ordinary block-free wrongly reclaiming the permanent mp-block.
	 * The insert reads the freed block from [a6+8]; a6=gpr[22], a3=gpr[19] on the DR68K
	 * map. One-shot. Read-only; gated. */
	{
		static int ft_state = -1;
		if (ft_state < 0) {
			const char *e = getenv("NS_M18_FREE_TRIGGER");
			ft_state = (e && *e && strcmp(e, "0")) ? 1 : 0;
			if (ft_state) fprintf(stderr, "[FREE-TRIG] armed (watch tree-insert 0x50037d74 for the mp-block 0x100033xx free)\n");
		}
		if (ft_state == 1) {
			uint32 r24 = rec->r24;
			// Trigger on the clobbering MoreMasters init loop (0x50036fb6-0x50036fbc:
			// move.l a2,(a4)+; addq #4,a2; cmpa.l a4,a3; bhi) when the write cursor A4
			// (gpr[20]) is about to hit the live accl master pointer 0x10003404 — so we
			// catch the exact re-alloc with the 68k call chain ABOVE MoreMasters.
			uint32 a4 = r->gpr[20];   // write cursor (start at block entry)
			uint32 a3 = r->gpr[19];   // loop end
			// Only the CREATION (1st) and the CLOBBER (2nd) MoreMasters straddle the region
			// covering the accl master pointer 0x10003404. Capture BOTH (labelled), with the
			// call chain. The 68k DR stack (a6/a7) lives ~0x0027xxxx / 0x17ffxxxx, not 0x1000xxxx.
			static int ft_hits = 0;
			static uint32 ft_last_rec = 0;
			if (r24 >= 0x50036fb0u && r24 <= 0x50036fbeu &&
			    a4 <= 0x10003404u && a3 > 0x10003404u && a3 < 0x10010000u &&
			    jit_ring_idx > 2000000u &&                                   // skip the creation (~rec 1.08M)
			    (ft_last_rec == 0 || jit_ring_idx > ft_last_rec + 100u)) {   // dedup consecutive same-loop dispatches
				uint32 a6 = r->gpr[22];
				ft_hits++;
				ft_last_rec = jit_ring_idx;
				fprintf(stderr, "[FREE-TRIG] *** CLOBBER MoreMasters re-inits region [%08x,%08x) over LIVE mp 0x10003404: r24=%08x A6=%08x sp=%08x rec#%u g_recno=%llu type=%c\n",
				        a4, a3, r24, a6, rec->r1, jit_ring_idx, (unsigned long long)g_ns_recno, type);
				uint32 fp = a6;
				for (int i = 0; i < 10 && fp >= 0x1000u && fp < 0x40000000u; i++) {
					uint32 saved = vm_read_memory_4(fp), ret = vm_read_memory_4(fp + 4);
					fprintf(stderr, "[FREE-TRIG]   frame[%d] a6=%08x saved_a6=%08x return=%08x\n", i, fp, saved, ret);
					if (saved <= fp || saved == 0xffffffffu) break;
					fp = saved;
				}
				// The about-to-be-clobbered mp-block header + free-list membership: is it
				// tagged nonrelocatable/permanent (=> allocator wrongly reused a permanent
				// block) or free/ordinary (=> it was freed / never marked permanent)?
				fprintf(stderr, "[FREE-TRIG]   mp-block hdr 0x100031f0..0x10003214:");
				for (uint32 aa = 0x100031f0u; aa <= 0x10003214u; aa += 4)
					fprintf(stderr, " [%03x]=%08x", aa & 0xfff, vm_read_memory_4(aa));
				fprintf(stderr, "\n[FREE-TRIG]   zone hFstFree[0x10000008]=%08x zcbFree[0x1000000c]=%08x SysZone[0x2a6]=%08x\n",
				        vm_read_memory_4(0x10000008), vm_read_memory_4(0x1000000c), vm_read_memory_4(0x2a6));
				fflush(stderr);
				if (ft_hits >= 1) { ft_state = 2; ppc_jit_dump_trace_ring(); }   // one clobber capture is enough
			}
		}
	}

	/* NS_M18_COALESCE_TRIG=1  (#201, DIAGNOSTIC-ONLY, default-OFF, ledgered) — the single
	 * owed direct measurement of the "faithful interior-coalesce gap" verdict, PORTED onto
	 * feat/226 for the DR interp-vs-JIT divergence adjudication (issue #240 / PR this-branch;
	 * origin diagnostic on feat/coalesce-trig-confirm, docs 2026-07-11-lastgood-spiraltrigger-C).
	 *
	 * WHAT it confirms: catches the physSize->merged-span write on the suspect Figment mp-block
	 * (default 0x10003200, cell +8 = 0x10003208) and, AT THAT MOMENT, reports whether the grown
	 * extent [base, base+physSize) covers a LIVE master-pointer cell — in particular accl
	 * 0x10003404. Fires inside jit_ring_record, so it observes BOTH the JIT ('J'/'C') and the
	 * interpreter ('I') block-entry paths — exactly what the interp-window adjudication needs
	 * (rec->r24 = emulated 68k PC under both engines). Read-only, gate-off zero-cost. */
	{
		static int    co_state = -1;      // -1 unparsed, 0 off, 1 armed
		static uint32 co_base  = 0x10003200u;  // suspect Figment mp-block header base (env-overridable)
		static uint32 co_last  = 0;       // last observed physSize (cell base+8)
		static bool   co_have  = false;
		static int    co_fires = 0;       // fire budget (bounds output)
		static uint32 co_last_rec = 0;    // dedup consecutive same-write dispatches
		if (co_state < 0) {
			const char *e = getenv("NS_M18_COALESCE_TRIG");
			if (e && *e && strcmp(e, "0")) {
				uint32 v = (uint32)strtoul(e, NULL, 16);
				if (v > 1u) co_base = v;
				co_state = 1;
				fprintf(stderr, "[COALESCE-TRIG] armed base=%08x (watch physSize cell %08x for a merged span covering a live mp cell; #201/#240 confirm)\n",
				        co_base, co_base + 8u);
			} else co_state = 0;
		}
		if (co_state == 1 && !vm_is_mmio(co_base)) {
			uint32 new_phys = vm_read_memory_4(co_base + 8u);
			uint32 r24 = rec->r24;
			bool memmgr = (r24 >= 0x50036000u && r24 < 0x50037000u);
			if (co_have && new_phys != co_last && new_phys > co_last && new_phys >= 0x400u &&
			    new_phys < 0x4000u && memmgr && co_fires < 16 &&
			    (co_last_rec == 0 || jit_ring_idx > co_last_rec + 50u)) {
				co_fires++; co_last_rec = jit_ring_idx;
				uint32 zonebase = vm_read_memory_4(0x2a6u);       // SysZone
				if (zonebase < RAMBase || zonebase >= RAMBase + 0x10000000u) zonebase = RAMBase;   // #1179: RAM-relative, matches the sibling ns_m18_zone_dump() clamp (same 0x2a6 cell)
				uint32 span_lo = co_base, span_hi = co_base + new_phys;
				uint32 a3 = r->gpr[19], d6 = r->gpr[14], a6 = r->gpr[22];
				fprintf(stderr, "[COALESCE-TRIG] rec#%u g_recno=%llu r24=%08x block=%08x physSize %08x->%08x span=[%08x,%08x) reg(a3=%08x d6=%08x a6=%08x) type=%c\n",
				        jit_ring_idx, (unsigned long long)g_ns_recno, r24, co_base, co_last, new_phys, span_lo, span_hi, a3, d6, a6, type);
				int n_live = 0; bool accl = false;
				uint32 hits_c[6], hits_v[6]; int nh = 0;
				uint32 cap = span_hi; if (cap > co_base + 0x2000u) cap = co_base + 0x2000u;
				for (uint32 C = co_base + 0x10u; C < cap; C += 4u) {
					uint32 V = vm_read_memory_4(C);
					if (V < zonebase + 0x1000u || V >= zonebase + 0x10000000u) continue;
					uint32 rel = vm_read_memory_4(V - 4u);   // relHandle at data-4
					if (rel == C || rel == (C - zonebase)) {
						n_live++;
						if (C == 0x10003404u) accl = true;
						if (nh < 6) { hits_c[nh] = C; hits_v[nh] = V; nh++; }
					}
				}
				fprintf(stderr, "[COALESCE-TRIG]   LIVE-MP-IN-SPAN: n=%d accl(0x10003404)=%s  cells:",
				        n_live, accl ? "YES" : "no");
				for (int i = 0; i < nh; i++) fprintf(stderr, " [%08x=%08x]", hits_c[i], hits_v[i]);
				fprintf(stderr, "\n");
				uint32 accl_v = vm_read_memory_4(0x10003404u);
				bool accl_pts = (accl_v >= zonebase + 0x1000u && accl_v < zonebase + 0x10000000u);
				uint32 accl_rel = accl_pts ? vm_read_memory_4(accl_v - 4u) : 0;
				fprintf(stderr, "[COALESCE-TRIG]   accl-cell *(0x10003404)=%08x %s relHandle[-4]=%08x (in-span=%s)\n",
				        accl_v, accl_pts ? "->blk" : "(not-a-blkptr)", accl_rel,
				        (0x10003404u >= span_lo && 0x10003404u < span_hi) ? "YES" : "no");
				fflush(stderr);
			}
			co_last = new_phys; co_have = true;
		}
	}

	/* NS_JIT_WATCH_STUB=1: software watchpoint on the Mixed Mode switch-back
	 * stub.  ROM block 0x5010bb90 writes 0xFE020000 (the Mixed Mode F-line
	 * trap) at [r1 - 0x70]; the 68k routine called via Mixed Mode later
	 * RTSes to that stub.  The deterministic boot crash is that the stub
	 * reads back as 00000000.  This watchpoint:
	 *   - arms after every execution of block 0x5010bb90 (stub freshly written),
	 *   - verifies the write actually landed,
	 *   - after every subsequent block, checks the stub still holds 0xFE020000,
	 *   - on the first change, prints the culprit block + disarms.
	 * In a healthy flow the first change happens only after the 68k has
	 * consumed the stub (r24 reaches the stub address). */
	{
		static int   watch_enabled = -1;
		static uint32 watch_addr = 0;
		static uint32 watch_arm_idx = 0;
		if (watch_enabled < 0) {
			const char *e = getenv("NS_JIT_WATCH_STUB");
			watch_enabled = (e && *e == '1') ? 1 : 0;
		}
		if (watch_enabled == 1) {
			if (watch_addr != 0) {
				uint32 now = vm_read_memory_4(watch_addr);
				if (now != 0xFE020000) {
					fprintf(stderr, "STUB-WATCH: [%08x] changed FE020000 -> %08x\n"
					        "  culprit record #%u: type=%c block %08x -> %08x sp=%08x r24=%08x\n"
					        "  (armed at record #%u)\n",
					        watch_addr, now, jit_ring_idx, type, from_pc, to_pc,
					        rec->r1, rec->r24, watch_arm_idx);
					fflush(stderr);
					watch_addr = 0; /* disarm; next 5010bb90 re-arms */
				}
			}
			if (from_pc == 0x5010bb90) {
				watch_addr = r->gpr[1] - 0x70;
				watch_arm_idx = jit_ring_idx;
				uint32 v = vm_read_memory_4(watch_addr);
				if (v != 0xFE020000) {
					fprintf(stderr, "STUB-WATCH: ARM FAILED — [%08x] = %08x right after stub-writer block (write itself broken)\n",
					        watch_addr, v);
					fflush(stderr);
					watch_addr = 0;
				}
			}
		}
	}

	/* NS_JIT_RING_DUMP_TRIGGER=1: dump the ring shortly after the ROM's 68k
	 * (DR) emulator starts executing 68k code located in the guest STACK
	 * region (Mixed Mode switch-back stubs live there).  ROM-anchored
	 * condition: the executing block is in the DR emulator range AND the 68k
	 * PC (r24) is in the stack region.  A countdown delays the dump so the
	 * records show what the stub execution actually does.  Used to capture
	 * what a WORKING (interpreter) run executes at a stack stub, vs the
	 * zeros a broken JIT run finds there. Fires once. */
	{
		static int trigger_state = -1;     /* -1 unread, 0 off, 1 armed, 2 counting, 3 done */
		static int trigger_countdown = 0;
		if (trigger_state < 0) {
			const char *e = getenv("NS_JIT_RING_DUMP_TRIGGER");
			trigger_state = (e && *e == '1') ? 1 : 0;
		}
		if (trigger_state == 1 &&
		    from_pc >= 0x50460000 && from_pc < 0x50500000 &&
		    rec->r24 >= 0x103f0000 && rec->r24 < 0x10400000) {
			trigger_state = 2;
			trigger_countdown = 100;
			fprintf(stderr, "RING TRIGGER: DR emulator executing stack code, r24=%08x sp=%08x (dump in 100 records)\n",
			        rec->r24, rec->r1);
		}
		if (trigger_state == 2 && --trigger_countdown <= 0) {
			trigger_state = 3;
			ppc_jit_dump_trace_ring();
			fprintf(stderr, "RING TRIGGER: dump complete\n");
		}
	}

	/* NS_JIT_RING_68K_MONITOR: detect changes to guest $28 (A-line vector)
	 * and trigger ring dump when corruption is detected.
	 * Fires once, dumps ring + exits — use with NS_JIT_TRACE_RING=1.
	 *
	 * History: built to diagnose the 9.2.1-on-1.1-ROM post-splash stall.
	 * Root cause (2026-06-10): 9.2.1's Memory Manager heap block-split
	 * routine writes through a corrupt free-list backward-link (0x1F),
	 * clobbering $28's LSB (0x50015570 -> 0x50015500). All A-line traps
	 * then dispatch to Name Registry ASCII data -> illegal insn -> ROM
	 * serial debug monitor -> SCC poll forever. Confirmed NOT a JIT bug
	 * (interpreter reproduces). Guest/ROM-vintage mismatch only — does not
	 * occur on 8.6, and won't occur on 9.0.1 ROM (Machine Layer path).
	 * See SYSTEM-BOOT-GATES.md §5 for full write-up. */
	{
		static int mon_state = -1;
		static uint32 last_28 = 0;
		if (mon_state < 0) {
			const char *e = getenv("NS_JIT_RING_68K_MONITOR");
			mon_state = (e && *e == '1') ? 1 : 0;
		}
		if (mon_state >= 1) {
			uint32 cur_28 = vm_read_memory_4(0x28);
			if (cur_28 != last_28) {
				fprintf(stderr, "[$28-CHG] %08x -> %08x  from_pc=%08x r24=%08x r1=%08x\n",
				        last_28, cur_28, from_pc, rec->r24, rec->r1);
				if (last_28 == 0x50015570 && cur_28 != 0x50015570
			    && vm_read_memory_4(0x1DAC) != 0xFFFFFFFF) {
					fprintf(stderr, "[$28-CHG] CORRUPTION DETECTED — dumping ring\n");
					fprintf(stderr, "  ALL GPRs:");
					for (int gi = 0; gi < 32; gi++)
						fprintf(stderr, " r%d=%08x", gi, r->gpr[gi]);
					fprintf(stderr, "\n");
					fprintf(stderr, "  MEM[$28]=%08x  [$1DAC]=%08x [$0E00]=%08x\n",
					        cur_28, vm_read_memory_4(0x1DAC), vm_read_memory_4(0x0E00));
					ppc_jit_dump_trace_ring();
					fprintf(stderr, "[$28-CHG] dump complete — exiting\n");
					fflush(stderr);
					kill(getpid(), SIGTERM);
				}
				last_28 = cur_28;
			}
		}
	}

	/* NS_JIT_RING_DUMP_AT_PC=<hex>: dump the ring shortly after the first
	 * block with from_pc == <hex> is recorded.  A countdown of 200 records
	 * after the trigger ensures the ring contains both the anchor block and
	 * ~200 subsequent blocks (enough for branch-divergence analysis).
	 * Works identically in interpreter and JIT modes.  Fires once, then
	 * sends SIGTERM to self so the process exits cleanly. */
	{
		static int atpc_state = -1;  /* -1 unread, 0 off, 1 armed, 2 counting, 3 done */
		static uint32 atpc_target = 0;
		static int atpc_countdown = 0;
		if (atpc_state < 0) {
			const char *e = getenv("NS_JIT_RING_DUMP_AT_PC");
			atpc_state = 0;
			if (e && *e) {
				atpc_target = (uint32)strtoul(e, NULL, 16);
				if (atpc_target) atpc_state = 1;
			}
		}
		if (atpc_state == 1 && from_pc == atpc_target) {
			atpc_state = 2;
			const char *cd = getenv("NS_JIT_RING_DUMP_AT_PC_DELAY");
			atpc_countdown = (cd && *cd) ? atoi(cd) : 200;
			fprintf(stderr, "RING AT-PC TRIGGER: from_pc=%08x matched (dump in 200 records)\n", from_pc);
		}
		if (atpc_state == 2 && --atpc_countdown <= 0) {
			atpc_state = 3;
			ppc_jit_dump_trace_ring();
			/* Dump expanded ROM (0x50000000..0x50500000) to file for disassembly */
			{
				FILE *rf = fopen("/tmp/ns_rom_dump.bin", "wb");
				if (rf && ROMBaseHost) {
					fwrite(ROMBaseHost, 1, 0x500000, rf);
					fclose(rf);
					fprintf(stderr, "RING AT-PC TRIGGER: ROM dump to /tmp/ns_rom_dump.bin (5MB from ROMBase)\n");
				}
			}
			fprintf(stderr, "RING AT-PC TRIGGER: dump complete — exiting\n");
			fflush(stderr);
			kill(getpid(), SIGTERM);
		}
	}
}

/* Keep the always-on record sequence exact, but do not enter the very large
 * diagnostic recorder when NS_JIT_TRACE_RING is unarmed.  Keeping that cold
 * body out of the wrapper lets the compiler inline the normal launch path as
 * one increment plus one correctly-predicted pointer test. */
static inline __attribute__((always_inline)) void
jit_ring_record(powerpc_registers *r, char type,
                uint32 from_pc, uint32 to_pc, uint32 opcode) {
	g_ns_recno++;   /* investigation-tooling item 1: always-on rec# (before the ring guard) */
	if (__builtin_expect(jit_ring != NULL, false))
		jit_ring_record_armed(r, type, from_pc, to_pc, opcode);
}

/* A translation-time gated callback can see the exact pre-store state even
 * when canonical VM-on IJIT compiles the PPC stw natively. It logs through the
 * same bounded observer as interpreter ring entries; no guest memory is changed. */
/* EMUL_OP entry/return recorder — called from sheepshaver_glue.cpp's
 * execute_emul_op() in BOTH interpreter and JIT mode.  Record layout reuse:
 *   from_pc = 68k PC, to_pc = opcode = EMUL_OP number,
 *   r27 field = 68k D0, r29 field = 68k D1, r1 = sp, a[] = A0-A7.
 * Type 'E' = before EmulOp (inputs), 'R' = after (results; D0 = result code). */
extern "C" void ppc_jit_ring_record_emulop(char type, uint32 pc68k, uint32 op,
                                           uint32 d0, uint32 d1, uint32 sp, const uint32 *a_regs) {
	g_ns_recno++;   /* investigation-tooling item 1: always-on rec# (before the ring guard) */
	if (!jit_ring) return;
	jit_ring_rec *rec = &jit_ring[jit_ring_idx & jit_ring_mask];
	jit_ring_idx++;
	rec->type = type; rec->from_pc = pc68k; rec->to_pc = op; rec->opcode = op;
	rec->r1 = sp;
	rec->r24 = pc68k; rec->r27 = d0; rec->r29 = d1;
	rec->lr = 0; rec->ctr = 0; rec->cr = 0;
	for (int i = 0; i < 8; i++) rec->a[i] = a_regs[i];
	/* Driver EMUL_OPs (SONY/DISK/CDROM OPEN/PRIME/CONTROL/STATUS, ops 10-21):
	 * A0 = IOParam pointer.  Capture the request so working-vs-broken boots can
	 * be compared at the I/O-request level (A3-corruption / spurious CD-eject):
	 *   lr field  = ioBuffer   [a0+0x20]
	 *   ctr field = ioReqCount [a0+0x24]   ('R' records: ioActCount [a0+0x28])
	 *   cr field  = ioPosOffset[a0+0x2e]   ('R' records: ioResult   [a0+0x10])
	 * Only for driver ops — a0 is not a pointer for other EMUL_OPs. */
	if (op >= 10 && op <= 21) {
		uint32 a0 = a_regs[0];
		if (type == 'E') {
			rec->lr  = vm_read_memory_4(a0 + 0x20);
			rec->ctr = vm_read_memory_4(a0 + 0x24);
			rec->cr  = vm_read_memory_4(a0 + 0x2e);
		} else {
			rec->lr  = vm_read_memory_4(a0 + 0x28);
			rec->ctr = vm_read_memory_4(a0 + 0x10);
			rec->cr  = vm_read_memory_4(a0 + 0x2e);
		}
	}
}

extern "C" void ppc_jit_dump_trace_ring(void) {
	// NOTE (instr-hardening item 3): this dump no longer flushes the r24 ring —
	// mid-run trace dumps (watch/stall/trigger) were consuming the crash
	// once-shot. The SIGSEGV handler now calls ppc_jit_r24ring_crash_flush()
	// directly (early, before the re-fault-prone register/disasm dumps).
	if (!jit_ring || jit_ring_idx == 0) return;
	uint32 n = jit_ring_idx < jit_ring_size ? jit_ring_idx : jit_ring_size;
	uint32 start = jit_ring_idx - n;          /* oldest retained record # */
	/* NS_RING_DUMP_FROM=0xSTART[:0xEND] (instrument-batch item 1): clip the dump
	 * to ABSOLUTE record numbers (the #N anchors in [WATCH]/recon notes; decimal
	 * or 0x-hex, END exclusive, default END = newest). Records older than the
	 * retained window are gone regardless (see the retention math at
	 * JIT_RING_SIZE_DEFAULT) — the clip start is clamped to the oldest retained
	 * record, and the stderr summary says when that happened. Useful with big
	 * NS_RING_WINDOW values (a 2M-record dump is ~700 MB unclipped). */
	uint32 clip_lo = start, clip_hi = jit_ring_idx;
	{
		static int df_state = -1;
		static uint32 df_start = 0, df_end = 0xffffffff;
		if (df_state < 0) {
			df_state = 0;
			const char *e = getenv("NS_RING_DUMP_FROM");
			if (e && *e) {
				df_start = (uint32)strtoul(e, NULL, 0);
				const char *c = strchr(e, ':');
				if (c) df_end = (uint32)strtoul(c + 1, NULL, 0);
				df_state = 1;
			}
		}
		if (df_state == 1) {
			if (df_start > clip_lo) clip_lo = df_start;
			if (df_end < clip_hi) clip_hi = df_end;
			if (clip_lo >= clip_hi) {
				fprintf(stderr, "JIT trace ring: NS_RING_DUMP_FROM range #%u..#%u not retained "
				        "(retained #%u..#%u of %u total) — dumping full retained window\n",
				        df_start, df_end, start, jit_ring_idx - 1, jit_ring_idx);
				clip_lo = start; clip_hi = jit_ring_idx;
			} else if (clip_lo > df_start) {
				fprintf(stderr, "JIT trace ring: NS_RING_DUMP_FROM start #%u already evicted "
				        "(oldest retained #%u) — clipped\n", df_start, clip_lo);
			}
		}
	}
	/* #3499: allow callers (and ss-slot-boot.sh's per-run RUNDIR) to direct the
	 * trace ring to a private path so concurrent shared-host boots do not clobber
	 * each other's /tmp/ns_jit_ring.txt. Falls back to /tmp/ns_jit_ring.txt when
	 * unset or empty. */
	const char *ring_path_env = getenv("NS_JIT_RING_DUMP_PATH");
	const char *ring_path = (ring_path_env && *ring_path_env) ? ring_path_env : "/tmp/ns_jit_ring.txt";
	FILE *f = fopen(ring_path, "w");
	if (!f) {
		fprintf(stderr, "JIT trace ring: FAILED to open %s (%s)\n", ring_path, strerror(errno));
		return;
	}
	/* Header line ('#'-prefixed, ignored by jit-analyze.py): absolute record
	 * numbers so line K of the dump = record #(first + K - 1). */
	fprintf(f, "# records #%u..#%u (of %u total; ring %u records, oldest retained #%u)\n",
	        clip_lo, clip_hi - 1, jit_ring_idx, jit_ring_size, start);
	n = clip_hi - clip_lo;
	start = clip_lo;
	for (uint32 i = 0; i < n; i++) {
		const jit_ring_rec *rec = &jit_ring[(start + i) & jit_ring_mask];
		fprintf(f, "%c %08x %08x op=%08x sp=%08x r24=%08x r27=%08x r29=%08x lr=%08x ctr=%08x cr=%08x "
		           "a0=%08x a1=%08x a2=%08x a3=%08x a4=%08x a5=%08x a6=%08x a7=%08x "
		           "d0=%08x d1=%08x d2=%08x d3=%08x d4=%08x d5=%08x d6=%08x d7=%08x\n",
		        rec->type, rec->from_pc, rec->to_pc, rec->opcode, rec->r1,
		        rec->r24, rec->r27, rec->r29, rec->lr, rec->ctr, rec->cr,
		        rec->a[0], rec->a[1], rec->a[2], rec->a[3],
		        rec->a[4], rec->a[5], rec->a[6], rec->a[7],
		        rec->d[0], rec->d[1], rec->d[2], rec->d[3],
		        rec->d[4], rec->d[5], rec->d[6], rec->d[7]);
	}
	fclose(f);
	fprintf(stderr, "JIT trace ring: %u records (#%u..#%u of %u total) dumped to %s\n",
	        n, start, start + n - 1, jit_ring_idx, ring_path);
}

/* #2107: first indirect transfer into the unbacked VM-off gap. This records
 * the branch boundary, not the instruction that wrote LR or a guest/JIT cause.
 * A single receipt prevents the 0x55590000 sequential fetch slide from
 * obscuring the first bad target. The range is deliberately narrow: it is
 * not a general address-validity oracle for VM-on or BAT-translated code. */
extern "C" { int ns_jit_gap_target_state = -1; } /* -1 unknown, 0 off, 1 armed, 2 observed */

extern "C" int ns_jit_gap_target_armed(void)
{
	if (ns_jit_gap_target_state < 0) {
		const char *e = getenv("NS_JIT_GAP_TARGET_ONCE");
		ns_jit_gap_target_state = e && strcmp(e, "1") == 0 ? 1 : 0;
		if (ns_jit_gap_target_state == 1)
			fprintf(stderr, "[JIT-GAP-TARGET] ARMED range=[51000000,68000000) first=1\n");
	}
	return ns_jit_gap_target_state == 1;
}

extern "C" void ns_jit_gap_target_observe(uint32_t site_pc, uint32_t opcode,
	uint32_t raw_lr, uint32_t ctr, uint32_t target, int taken, const char *lane)
{
	if (!ns_jit_gap_target_armed() || !taken || target < 0x51000000u ||
	    target >= 0x68000000u) return;
	ns_jit_gap_target_state = 2;
	fprintf(stderr, "[JIT-GAP-TARGET] OBSERVED lane=%s pc=%08x op=%08x "
	        "raw_lr=%08x ctr=%08x target=%08x taken=1\n",
	        lane, site_pc, opcode, raw_lr, ctr, target);
	fflush(stderr);
}

/* Called after native bclr has published its next PC but before LK can
 * overwrite LR. CTR is already decremented if BO requires it. Reconstruct
 * the BO decision from architectural CR/CTR so this does not rely on the
 * possibly ambiguous next-PC==PC+4 test. */
extern "C" void ns_jit_gap_target_observe_native(uint32_t site_pc, uint32_t opcode)
{
	if (!ns_jit_gap_target_armed()) return;
	powerpc_registers *r = const_cast<powerpc_registers *>(s_active_regs);
	if (!r) return;
	const unsigned bo = (opcode >> 21) & 31u;
	const unsigned bi = (opcode >> 16) & 31u;
	const bool ctr_ok = (bo & 4u) || (((r->ctr == 0) ? 1u : 0u) == ((bo & 2u) ? 1u : 0u));
	const bool cond_ok = (bo & 16u) || ((((r->cr.get() >> (31u - bi)) & 1u) != 0) == ((bo & 8u) != 0));
	const uint32_t raw_lr = r->lr;
	const uint32_t target = raw_lr & ~3u;
	/* The interpreter owns LR-bit-0 Mixed Mode requests; this native hook
	 * sees only bclr instructions that passed that guard. */
	ns_jit_gap_target_observe(site_pc, opcode, raw_lr, r->ctr, target,
	                          ctr_ok && cond_ok && r->pc == target, "native-bclr");
}

/* Passive branch hooks are called from emitted native code, not translation.
 * Begin is before LR/CTR mutation; complete is after the actual next-PC store.
 * The serial prevents a nested execute from borrowing an outer saved LR even
 * if it restores the same register values. None of these tokens grants memory
 * ownership or changes branch/fallback/chaining decisions. */
#ifdef SHEEPSHAVER
extern "C" void ns_passive_caller_native_record(uint32_t,uint32_t,uint32_t,uint32_t,int,int,void *);
namespace {
struct PassiveNativePending {
    powerpc_registers *registers=nullptr;
    uintptr_t owner=0;
    uint64_t scope=0;
    uint32_t site=0, opcode=0, old_lr=0;
};
static thread_local PassiveNativePending passive_native_pending;
}
extern "C" void ns_passive_caller_native_begin(uint32_t site,uint32_t opcode)
{
    const int saved_errno=errno;
    const auto &tls=s_guest_data_mmu_cpu_tls;
    passive_native_pending={tls.registers,tls.owner_cookie,tls.scope_serial,
        site,opcode,tls.registers ? tls.registers->lr : 0};
    errno=saved_errno;
}
extern "C" void ns_passive_caller_native_complete(uint32_t site,uint32_t opcode,
    uint32_t target,int taken,int pc_published)
{
    const int saved_errno=errno;
    const auto pending=passive_native_pending;
    passive_native_pending={};
    if (!newsheep::nkdr::internal::guest_data_mmu_live_matches_registers(
            pending.registers,pending.owner,pending.scope) ||
        pending.site!=site || pending.opcode!=opcode) {
        // Invalid opcode makes the record seam refuse this missing/stale begin;
        // absence must not look like an unobserved but complete branch window.
        ns_passive_caller_native_record(site,0,0,0,0,0,s_guest_data_mmu_cpu_tls.registers);
        errno=saved_errno; return;
    }
    ns_passive_caller_native_record(site,opcode,pending.old_lr,target,taken,pc_published,pending.registers);
    errno=saved_errno;
}
#endif

/* ---- NS_JIT_INDIRECT_PROFILE — exact-PC indirect-branch observer -----------
 *
 * Characterises what an indirect branch ACTUALLY does at one or more exact PCs,
 * instead of inferring direction from a downstream dispatcher. Default-off; the
 * state test is always-inlined and the env parse lives in a cold one-shot.
 *
 *   NS_JIT_INDIRECT_PROFILE=0x68067f7c,0x68067f80    (up to NS_JIP_MAX_SITES)
 *
 * TWO OBSERVATION PATHS, one report (#374 S1):
 *
 *   "bridge"  — opcodes that fall back to ppc_jit_interp_one (today: bcctr).
 *               Recorded inside jit_interp_one() around ii->execute().
 *   "native"  — opcodes the JIT compiles itself (today: bclr and its whole
 *               conditional family). These NEVER reach the bridge, so the
 *               bridge-side recorder is structurally BLIND to them — which is
 *               why #374's "classify the conditional bclr families" needed a
 *               new instrument, not a wider env var. For these the block
 *               compiler emits a call to ns_jit_indirect_observe() at the
 *               terminator, gated at COMPILE time on this site table: an
 *               unarmed build emits literally nothing, and an armed run
 *               instruments only the one block.
 *
 * Both paths record the same fields, so shapes are directly comparable. */
#define NS_JIP_TARGET_SLOTS (1u << 12)
#define NS_JIP_MAX_SITES 8

/* Flags passed by the codegen-emitted observer. */
#define NS_JIP_F_MIXED_MODE 0x1u   /* bclr bailed out on LR bit 0 (68k pointer) */

struct ns_jip_site {
	uint32 pc;
	uint32 opcode;
	const char *shape;              /* "bridge" | "native" */
	uint64 hits;
	uint64 opcode_mismatch;
	uint64 pc_changed;
	uint64 fallthrough;
	uint64 same_target_ambiguous;
	uint64 mixed_mode_bail;
	uint64 ctr_low[4];
	uint64 lr_low[4];
	uint32 target_count;
	uint64 target_overflow;
	uint32 target[NS_JIP_TARGET_SLOTS];
	uint64 target_hits[NS_JIP_TARGET_SLOTS];
	uint8  target_valid[NS_JIP_TARGET_SLOTS];
};

static struct ns_jip_site s_jip_sites[NS_JIP_MAX_SITES];
static int s_jip_n_sites = -1;            /* -1 = unparsed; 0 = disabled */
static uint32 s_jip_pc = 0xffffffffu;     /* first armed pc (fast reject) */
static bool s_jip_atexit_registered = false;

static void ns_jit_indirect_profile_dump(void)
{
	if (s_jip_n_sites <= 0) return;
	for (int si = 0; si < s_jip_n_sites; si++) {
		struct ns_jip_site *s = &s_jip_sites[si];
		fprintf(stderr,
		        "[JIT-INDIRECT-PROFILE] pc=%08x shape=%s opcode=%08x hits=%llu "
		        "opcode_mismatch=%llu pc_changed=%llu fallthrough=%llu same_target_ambiguous=%llu "
		        "mixed_mode_bail=%llu ctr_low=%llu/%llu/%llu/%llu lr_low=%llu/%llu/%llu/%llu "
		        "distinct_changed_targets=%u overflow=%llu\n",
		        s->pc, s->shape ? s->shape : "unseen", s->opcode,
		        (unsigned long long)s->hits,
		        (unsigned long long)s->opcode_mismatch,
		        (unsigned long long)s->pc_changed,
		        (unsigned long long)s->fallthrough,
		        (unsigned long long)s->same_target_ambiguous,
		        (unsigned long long)s->mixed_mode_bail,
		        (unsigned long long)s->ctr_low[0], (unsigned long long)s->ctr_low[1],
		        (unsigned long long)s->ctr_low[2], (unsigned long long)s->ctr_low[3],
		        (unsigned long long)s->lr_low[0], (unsigned long long)s->lr_low[1],
		        (unsigned long long)s->lr_low[2], (unsigned long long)s->lr_low[3],
		        s->target_count, (unsigned long long)s->target_overflow);

		for (int rank = 0; rank < 8; rank++) {
			uint64 best_hits = 0;
			uint32 best_slot = 0;
			for (uint32 i = 0; i < NS_JIP_TARGET_SLOTS; i++) {
				if (!s->target_valid[i]) continue;
				if (s->target_hits[i] > best_hits) {
					best_hits = s->target_hits[i];
					best_slot = i;
				}
			}
			if (best_hits == 0) break;
			fprintf(stderr, "[JIT-INDIRECT-TARGET] pc=%08x rank=%d target=%08x hits=%llu\n",
			        s->pc, rank + 1, s->target[best_slot], (unsigned long long)best_hits);
			s->target_hits[best_slot] = 0;
		}
	}
}

static __attribute__((noinline)) void ns_jit_indirect_profile_init_once(void)
{
	if (s_jip_n_sites >= 0) return;
	s_jip_n_sites = 0;
	s_jip_pc = 0;
	const char *e = getenv("NS_JIT_INDIRECT_PROFILE");
	if (!e || !*e || strcmp(e, "0") == 0) return;
	const char *p = e;
	while (*p && s_jip_n_sites < NS_JIP_MAX_SITES) {
		while (*p == ',' || *p == ' ') p++;
		if (!*p) break;
		char *stop = NULL;
		unsigned long v = strtoul(p, &stop, 0);
		if (stop == p) break;
		s_jip_sites[s_jip_n_sites].pc = (uint32)v;
		s_jip_n_sites++;
		p = stop;
	}
	if (s_jip_n_sites > 0) {
		s_jip_pc = s_jip_sites[0].pc;
		if (!s_jip_atexit_registered) {
			s_jip_atexit_registered = true;
			atexit(ns_jit_indirect_profile_dump);
		}
		fprintf(stderr, "[JIT-INDIRECT-PROFILE] armed %d site(s):", s_jip_n_sites);
		for (int i = 0; i < s_jip_n_sites; i++)
			fprintf(stderr, " %08x", s_jip_sites[i].pc);
		fprintf(stderr, "\n");
	}
}

/* Site lookup. NO getenv here: the cold one-shot above owns the parse, so the
 * armed-check stays a compare against parsed state on the hot path. */
static inline __attribute__((always_inline)) struct ns_jip_site *
ns_jit_indirect_site(uint32 pc_val)
{
	if (__builtin_expect(s_jip_n_sites < 0, false))
		ns_jit_indirect_profile_init_once();
	if (__builtin_expect(s_jip_n_sites == 0, true))
		return NULL;
	if (__builtin_expect(s_jip_pc == pc_val, false))
		return &s_jip_sites[0];
	for (int i = 1; i < s_jip_n_sites; i++)
		if (s_jip_sites[i].pc == pc_val)
			return &s_jip_sites[i];
	return NULL;
}

static inline __attribute__((always_inline)) bool
ns_jit_indirect_profile_enabled(uint32 pc_val)
{
	return ns_jit_indirect_site(pc_val) != NULL;
}

/* Compile-time query for the block compiler (ppc-jit.cpp). Returns non-zero if
 * this exact terminator PC should be instrumented. Called during compilation
 * only, so an unarmed build emits no observer code at all. */
extern "C" int ns_jit_indirect_site_armed(uint32_t pc_val)
{
	return ns_jit_indirect_site((uint32)pc_val) != NULL ? 1 : 0;
}

/* Shared recorder for both observation paths.
 *   pc_val    — the terminator's own PC
 *   pc_after  — the architectural next PC (post-handler / post-decision)
 *   ctr/lr    — architectural CTR and LR at the decision point
 *   opcode    — 0 when the caller does not have the word (native path) */
static void ns_jit_indirect_profile_record_site(struct ns_jip_site *s, const char *shape,
                                                uint32 opcode, uint32 pc_val,
                                                uint32 ctr_val, uint32 lr_val,
                                                uint32 pc_after, uint32 flags)
{
	s->hits++;
	if (!s->shape) s->shape = shape;
	if (opcode) {
		if (s->opcode == 0) s->opcode = opcode;
		else if (s->opcode != opcode) s->opcode_mismatch++;
	}
	s->ctr_low[ctr_val & 3]++;
	s->lr_low[lr_val & 3]++;
	if (flags & NS_JIP_F_MIXED_MODE) {
		s->mixed_mode_bail++;
		return;   /* no architectural branch happened on this path */
	}
	const uint32 fallthrough = pc_val + 4;
	if ((ctr_val & ~3u) == fallthrough)
		s->same_target_ambiguous++;
	if (pc_after == fallthrough) {
		s->fallthrough++;
		return;
	}
	s->pc_changed++;
	uint32 slot = ((pc_after >> 2) * 2654435761u) & (NS_JIP_TARGET_SLOTS - 1);
	for (uint32 probe = 0; probe < NS_JIP_TARGET_SLOTS; probe++) {
		if (!s->target_valid[slot]) {
			s->target_valid[slot] = 1;
			s->target[slot] = pc_after;
			s->target_hits[slot] = 1;
			s->target_count++;
			return;
		}
		if (s->target[slot] == pc_after) {
			s->target_hits[slot]++;
			return;
		}
		slot = (slot + 1) & (NS_JIP_TARGET_SLOTS - 1);
	}
	s->target_overflow++;
}

/* ---- #1951 NS_ICOUNT_EXACT=verify: single-step oracle for the JIT's exit charges ----------
 *
 * WHY (technical): the JIT charges each block exit a compile-time constant (ppc-jit.cpp
 * emit_icount_exit).  The constant is right only if the compiler's idea of "how many words
 * ran before this exit" matches what executed.  The oracle checks that independently of the
 * compiler: it replays the same words through the interpreter's handlers from the block's
 * pre-state and asks after how many steps the registers equal the JIT's post-state.
 * WHY (plain): run the block twice, once natively and once one instruction at a time, and
 * check that the native count names the step where the two agree.
 *
 * DELIBERATE LIMITS (do not widen without re-deriving safety):
 *   - Replay re-executes instructions, so only words with no effect outside the registers are
 *     admitted: integer ALU/compare/rotate, CR logic, branches, mfspr/mtspr of XER/LR/CTR and
 *     loads.  Stores, FP, AltiVec, sc/rfi/tw, cache/sync, mtmsr/SPR writes and every other
 *     word make the block ineligible (skip_words).  A load is replayed only when its EA lies
 *     in guest RAM and outside every MMIO range, and replay stops (unsafe) otherwise.  A
 *     bclr/bcctr whose target has bit 0 set (a Mixed Mode request) is never replayed.
 *   - VM shadow live: ineligible (skip_scope); the flat load replay is not the paged view.
 *   - One block per dispatcher call is assumed: verify mode turns chaining and the BTB
 *     fast path off at compile time (ppc-jit.cpp).
 *   - A step count that matches the post-state is not proof the replay was semantically
 *     identical, only that the registers agree; DIVERGED (no step matches) is reported
 *     separately and is not a count mismatch.  KNOWN, EXPECTED DIVERGED: the arena EmulOp
 *     F-line raise block (mtlr r5; li r6,0x2c; blrl on v02.27, 0x6806d760) -- the JIT's
 *     bridge exits to the dispatch loop top BEFORE `li r6` (charged 1), which no plain
 *     handler replay reproduces (measured 2026-09-24, 25-30 per boot, jit=1 each time).
 *   - Registers compared: GPRs, CR, XER, LR, CTR, PC.  The run always continues from the
 *     JIT's own post-state; spcflags (written by host threads) are never restored. */
static bool ns_icount_replay_safe_op(uint32 op, int *load_width)
{
	*load_width = 0;
	switch (op >> 26) {
	case 7: case 8: case 10: case 11: case 12: case 13: case 14: case 15:
	case 16: case 18: case 20: case 21: case 23:
	case 24: case 25: case 26: case 27: case 28: case 29:
		return true;
	case 32: case 33: *load_width = 4; return true;               /* lwz, lwzu */
	case 34: case 35: *load_width = 1; return true;               /* lbz, lbzu */
	case 40: case 41: case 42: case 43: *load_width = 2; return true; /* lhz[u], lha[u] */
	case 19:
		switch ((op >> 1) & 0x3ff) {
		case 0: case 16: case 528:                                    /* mcrf, bclr, bcctr */
		case 33: case 129: case 193: case 225: case 257: case 289: case 417: case 449:
			return true;
		default:
			return false;
		}
	case 31: {
		const uint32 xo = (op >> 1) & 0x3ff;
		switch (xo) {
		case 23: case 55: case 534: *load_width = 4; return true;     /* lwzx, lwzux, lwbrx */
		case 87: case 119: *load_width = 1; return true;              /* lbzx, lbzux */
		case 279: case 311: case 343: case 375: case 790:             /* lhzx/ux, lhax/ux, lhbrx */
			*load_width = 2; return true;
		case 339: case 467: {                                         /* mfspr, mtspr */
			const uint32 spr = ((op >> 16) & 0x1f) | (((op >> 11) & 0x1f) << 5);
			return spr == 1 || spr == 8 || spr == 9;
		}
		case 0: case 32: case 19: case 144:                           /* cmp, cmpl, mfcr, mtcrf */
		case 24: case 26: case 28: case 60: case 124: case 284: case 316:
		case 412: case 444: case 476: case 536: case 792: case 824: case 922: case 954:
			return true;
		default:
			break;
		}
		switch (xo & 0x1ff) {    /* XO-form arithmetic, with or without OE */
		case 8: case 10: case 11: case 40: case 75: case 104: case 136: case 138:
		case 200: case 202: case 232: case 234: case 235: case 266: case 459: case 491:
			return true;
		default:
			return false;
		}
	}
	default:
		return false;
	}
}

static bool ns_icount_replay_load_ok(uint32 op, const powerpc_registers *r, int width)
{
	const uint32 ra = (op >> 16) & 31, rb = (op >> 11) & 31;
	const uint32 base = ra ? r->gpr[ra] : 0u;
	const uint32 ea = (op >> 26) == 31 ? base + r->gpr[rb]
	                                   : base + (uint32)(int32)(int16)(op & 0xffffu);
	if (ea < RAMBase || ea - RAMBase > RAMSize - (uint32)width)
		return false;
	return !vm_is_mmio(ea) && !vm_is_mmio(ea + (uint32)width - 1u);
}

static bool ns_icount_regs_equal(const powerpc_registers *a, const powerpc_registers *b)
{
	return memcmp(a->gpr, b->gpr, sizeof a->gpr) == 0 &&
	       memcmp(&a->cr, &b->cr, sizeof a->cr) == 0 &&
	       memcmp(&a->xer, &b->xer, sizeof a->xer) == 0 &&
	       a->lr == b->lr && a->ctr == b->ctr && a->pc == b->pc;
}

/* Copy every register field EXCEPT spcflags: host threads set spcflags bits asynchronously,
 * and restoring a snapshot of them would drop a pending interrupt. */
static void ns_icount_regs_restore(powerpc_registers *dst, const powerpc_registers *src)
{
	char *d = (char *)dst;
	const char *s = (const char *)src;
	const size_t off = (size_t)((char *)&dst->spcflags - d);
	const size_t len = sizeof dst->spcflags;
	memcpy(d, s, off);
	memcpy(d + off + len, s + off + len, sizeof *dst - off - len);
}

/* Run one legacy JIT block through `fn`, checking its charge when this dispatch is sampled.
 * The block length comes from the block cache (a fresh compile is inserted before it runs);
 * an untracked length is skip_scope.  `step(op, pc)` executes one instruction through the
 * interpreter's handler without counting it. */
template <class Step>
static void ns_icount_verify_dispatch(ppc_jit_entry_fn fn, powerpc_registers *r,
                                      uint32 start, Step step)
{
	ns_icount_rt *s = ns_icount_state();
	static uint64_t seen = 0;
	if ((++seen % s->v_stride) != 0 || (s->v_budget && s->v_checked >= s->v_budget)) {
		ppc_jit_invoke(fn, (void *)r);
		return;
	}
	s->v_eligible++;
	const int n_insns = ppc_jit_aarch64_lookup_n_insns(start);
	if (ns_m18_vm_shadow_active_flag != 0 || n_insns <= 0 ||
	    n_insns > (int)PPC_JIT_AARCH64_MAX_BLOCK_INSNS) {
		s->v_skip_scope++;
		ppc_jit_invoke(fn, (void *)r);
		return;
	}
	for (int k = 0; k < n_insns; k++) {
		int w;
		if (!ns_icount_replay_safe_op(vm_read_memory_4(start + 4u * (uint32)k), &w)) {
			s->v_skip_words++;
			ppc_jit_invoke(fn, (void *)r);
			return;
		}
	}
	static powerpc_registers pre, post;   /* CPU thread only; ~1.3 KiB each, kept off the stack */
	memcpy(&pre, r, sizeof pre);
	const uint64_t t0 = s->total;
	ppc_jit_invoke(fn, (void *)r);
	const uint64_t jit_n = s->total - t0;
	memcpy(&post, r, sizeof post);
	ns_icount_regs_restore(r, &pre);

	int first = -1, matches = 0;
	bool hit = false, unsafe = false;
	for (int k = 0; ; k++) {
		if (ns_icount_regs_equal(r, &post)) {
			if (first < 0)
				first = k;
			matches++;
			if ((uint64_t)k == jit_n)
				hit = true;
		}
		if (k >= n_insns)
			break;
		const uint32 ipc = r->pc;
		if (ipc - start >= 4u * (uint32)n_insns)
			break;                                  /* replay left the block */
		const uint32 op = vm_read_memory_4(ipc);
		int w;
		if (!ns_icount_replay_safe_op(op, &w)) {
			unsafe = true;
			break;
		}
		if (w && !ns_icount_replay_load_ok(op, r, w)) {
			unsafe = true;
			break;
		}
		const uint32 xo = (op >> 1) & 0x3ff;
		if ((op >> 26) == 19 && ((xo == 16 && (r->lr & 1u)) || (xo == 528 && (r->ctr & 1u)))) {
			unsafe = true;                          /* Mixed Mode request: never replayed */
			break;
		}
		step(op, ipc);
	}
	ns_icount_regs_restore(r, &post);

	s->v_checked++;
	if (hit) {
		s->v_matched++;
		s->v_insns += jit_n;
		if (matches > 1)
			s->v_ambiguous++;
		return;
	}
	const char *verdict;
	if (first >= 0) {
		s->v_mismatch++;
		verdict = "MISMATCH";
	} else if (unsafe) {
		s->v_unsafe++;
		return;
	} else {
		s->v_diverged++;
		verdict = "DIVERGED";
	}
	static unsigned printed = 0;
	if (printed < 32) {
		printed++;
		fprintf(stderr, "[ICOUNT] %s pc=%08x n_insns=%d jit=%llu oracle=%d post_pc=%08x "
		        "check=%llu words:", verdict, start, n_insns, (unsigned long long)jit_n, first,
		        (unsigned)post.pc, (unsigned long long)s->v_checked);
		for (int k = 0; k < n_insns && k < 12; k++)
			fprintf(stderr, " %08x", (unsigned)vm_read_memory_4(start + 4u * (uint32)k));
		fprintf(stderr, "\n");
		fflush(stderr);
	}
}

/* Bridge path (bcctr and every other interpreter-fallback indirect opcode). */
static void ns_jit_indirect_profile_record(uint32 opcode, uint32 pc_val,
	                                        uint32 ctr_before, uint32 lr_before,
	                                        uint32 pc_after)
{
	struct ns_jip_site *s = ns_jit_indirect_site(pc_val);
	if (!s) return;
	ns_jit_indirect_profile_record_site(s, "bridge", opcode, pc_val,
	                                    ctr_before, lr_before, pc_after, 0);
}

namespace ns_altivec_census {

bool enabled;

namespace {
struct NsAltivecFallbackCensus state;
bool exit_emitted;

static void emit_snapshot(const char *phase, uint64_t epoch)
{
	struct timespec cpu_time;
	const bool cpu_time_valid = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_time) == 0;
	const uint64_t cpu_ns = cpu_time_valid ?
		uint64_t(cpu_time.tv_sec) * UINT64_C(1000000000) + uint64_t(cpu_time.tv_nsec) : 0;
	uint64_t ri_insns = 0;
	int ri_valid = 0;
#ifdef __APPLE__
	struct rusage_info_v4 ri;
	memset(&ri, 0, sizeof(ri));
	if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0) {
		ri_insns = ri.ri_instructions;
		ri_valid = 1;
	}
#endif
	ns_altivec_fallback_census_dump(&state, stderr, phase, epoch,
	                                cpu_ns, cpu_time_valid ? 1 : 0,
	                                ri_insns, ri_valid,
	                                NS_ALTIVEC_CENSUS_DEFAULT_TOP_N);
}

static void exit_dump_cb(void)
{
	if (!enabled || exit_emitted)
		return;
	exit_emitted = true;
	emit_snapshot(NSExitDumpInFatalRescue() ? "fatal" : "exit", 0);
}
} // namespace

void init_from_env()
{
	const char *value = getenv("NS_ALTIVEC_FALLBACK_CENSUS");
	enabled = value && strcmp(value, "1") == 0;
	if (!enabled)
		return;
	ns_altivec_fallback_census_reset(&state);
	exit_emitted = false;
	fprintf(stderr, "[ALTIVEC-CENSUS] armed version=1 pid=%ld\n", long(getpid()));
	NS_EXIT_DUMP(exit_dump_cb);
}

static inline void ns_altivec_fallback_record(uint32_t opcode, uint32_t pc_val)
{
	ns_altivec_fallback_census_note(&state, opcode, pc_val);
}

void emit(ns_wp3_bridge::Event event)
{
	if (!enabled)
		return;
	const char *phase = "opcode-test";
	switch (event) {
	case ns_wp3_bridge::Event::ready: phase = "ready"; break;
	case ns_wp3_bridge::Event::shutdown_request: phase = "shutdown-request"; break;
	case ns_wp3_bridge::Event::exit:
		phase = "exit";
		exit_emitted = true;
		break;
	case ns_wp3_bridge::Event::opcode_test:
		exit_emitted = true;
		break;
	}
	emit_snapshot(phase, 0);
}

void emit_phase(bool stop, uint64_t epoch)
{
	if (!enabled)
		return;
	emit_snapshot(stop ? "profile-stop" : "profile-start", epoch);
}

} // namespace ns_altivec_census

namespace ns_wp3_bridge {

bool enabled;

namespace {
struct ClassCount {
	uint64_t count;
	uint64_t vector_record_count;
	char name[16];
};

// The base decoder's mnemonic IDs are dense. SheepShaver adds "sheep" at MAX.
// Count by decode identity so operand and flag encodings cannot inflate the
// set of classes or cause a busy site to crowd out a rare instruction.
ClassCount classes[PPC_I(MAX) + 1];
uint64_t total;
unsigned seq;
}

void init_from_env()
{
	ns_altivec_census::init_from_env();
	const char *value = getenv("NS_WP3_BRIDGE_COUNTS");
	enabled = value && strcmp(value, "1") == 0;
	if (enabled)
		fprintf(stderr, "[WP3-BRIDGE] armed version=1 pid=%ld\n", long(getpid()));
}

template <size_t N>
static void ns_wp3_bridge_record(unsigned id, const char (&name)[N], bool vector_record)
{
	static_assert(N <= sizeof(ClassCount::name), "bridge class label must fit");
	if (id > PPC_I(MAX) || (id == PPC_I(MAX) && strcmp(name, "sheep") != 0))
		id = PPC_I(INVALID);
	ClassCount &entry = classes[id];
	// Two decoder names share the DST mnemonic. Give the combined bucket a
	// fixed label so its identity does not depend on which opcode ran first.
	if (entry.count == 0 && id != PPC_I(INVALID))
		snprintf(entry.name, sizeof(entry.name), "%s", id == PPC_I(DST) ? "dst" : name);
	++entry.count;
	entry.vector_record_count += vector_record;
	++total;
}

// The existing mnemonic receipt deliberately merges Rc variants. Publish the
// VXR subset independently so consumers can split forms without changing that
// receipt or counting operand encodings as separate instructions.
static void emit_forms(const char *phase, uint64_t epoch)
{
	struct timespec cpu_time;
	const bool cpu_time_valid = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_time) == 0;
	uint64_t thread_id = 0;
#ifdef __APPLE__
	if (pthread_threadid_np(nullptr, &thread_id) != 0)
		thread_id = 0;
#endif
	const uint64_t cpu_ns = cpu_time_valid ?
		uint64_t(cpu_time.tv_sec) * UINT64_C(1000000000) + uint64_t(cpu_time.tv_nsec) : 0;
	std::string counts;
	for (const ClassCount &entry : classes) {
		if (!entry.vector_record_count) continue;
		if (!counts.empty()) counts += ',';
		counts += entry.name;
		counts += ".:";
		counts += std::to_string(entry.vector_record_count);
	}
	fprintf(stderr, "[JIT-BRIDGE-FORMS] pid=%ld thread=%llu phase=%s epoch=%llu cpu_ns=%llu"
	        " cpu_time_valid=%u vector_record=%s\n", long(getpid()),
	        (unsigned long long)thread_id, phase, (unsigned long long)epoch,
	        (unsigned long long)cpu_ns,
	        unsigned(cpu_time_valid), counts.empty() ? "-" : counts.c_str());
}

static void emit_counts(const char *phase)
{
	uint64_t sum = 0;
	std::string counts;
	for (unsigned id = 0; id <= PPC_I(MAX); ++id) {
		const ClassCount &entry = classes[id];
		sum += entry.count;
		if (entry.count == 0 && id != PPC_I(INVALID)) continue;
		if (!counts.empty()) counts += ',';
		counts += id == PPC_I(INVALID) ? "other" : entry.name;
		counts += ':';
		counts += std::to_string(entry.count);
	}
	fprintf(stderr, "[WP3-BRIDGE] version=1 pid=%ld seq=%u phase=%s total=%llu class_sum=%llu classes=%s\n",
	        long(getpid()), ++seq, phase, (unsigned long long)total, (unsigned long long)sum,
	        counts.c_str());
	fflush(stderr);
}

void emit(Event event)
{
	ns_altivec_census::emit(event);
	if (!enabled) return;
	const char *phase = "opcode-test";
	switch (event) {
	case Event::ready: phase = "ready"; break;
	case Event::shutdown_request: phase = "shutdown-request"; break;
	case Event::exit: phase = "exit"; break;
	case Event::opcode_test: break;
	}
	if (event == Event::ready || event == Event::opcode_test)
		emit_forms(phase, 0);
	emit_counts(phase);
}

void emit_phase(bool stop, uint64_t epoch)
{
	ns_altivec_census::emit_phase(stop, epoch);
	if (!enabled) return;
	const char *phase = stop ? "profile-stop" : "profile-start";
	emit_forms(phase, epoch);
	emit_counts(phase);
}

void reset_for_test()
{
	ns_altivec_fallback_census_reset(&ns_altivec_census::state);
	ns_altivec_census::exit_emitted = false;
	memset(classes, 0, sizeof(classes));
	total = 0;
	seq = 0;
}

} // namespace ns_wp3_bridge

void powerpc_cpu::jit_interp_one(uint32 opcode, uint32 pc_val)
{
    if (__builtin_expect(pragmatic_bridge_counter_for_test != nullptr, false))
        ++*pragmatic_bridge_counter_for_test;
	if (__builtin_expect(jit_phase_cpu_active, false)) {
		jit_phase_record_inline(pc_val, opcode);
		jit_phase_inline_total++;
		jit_phase_jit_to_interpreter++;
	}
	/* NS_JIT_INDIRECT_PROFILE=0xPC: characterize one interpreter-fallback
	 * indirect branch before attempting native JIT codegen. The default-off
	 * state test is inlined; allocation-free recording lives below. */
	const bool indirect_profile = ns_jit_indirect_profile_enabled(pc_val);
	const uint32 indirect_ctr = indirect_profile ? (uint32)ctr() : 0;
	const uint32 indirect_lr  = indirect_profile ? (uint32)lr()  : 0;
	/* The bridge owns the guest PC: set it so the handler observes the correct
	 * PC, then let the handler advance it (increment_pc or branch semantics). */
	pc() = pc_val;
	jit_ring_record(regs_ptr(), 'C', pc_val, 0, opcode);
	const instr_info_t *ii = decode(opcode);
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (__builtin_expect(ns_jit_exit_census_armed(), 0)) {
		/* #15 why_before census: consume block exit tag and capture pre-execution
		 * FPSCR/VSCR/MSR/FP-operand class before execute() mutates anything. */
		const uint8_t cause = (ns_jit_exit_why_pc == pc_val)
			? ns_jit_exit_why_tag : (uint8_t)JIT_EXIT_WHY_UNKNOWN;
		ns_jit_exit_why_tag = JIT_EXIT_WHY_UNKNOWN;
		ns_jit_exit_why_pc = 0;

		const uint32_t op_hi = opcode >> 26;
		uint8_t fp_in_class = JIT_FP_IN_NORM;
		if (op_hi == 59u || op_hi == 63u) {
			const uint8_t ra = (uint8_t)((opcode >> 16) & 31u);
			const uint8_t rb = (uint8_t)((opcode >> 11) & 31u);
			const uint8_t rc = (uint8_t)((opcode >> 6) & 31u);
			const uint8_t ridxs[3] = { ra, rb, rc };
			for (int k = 0; k < 3; k++) {
				const double v = fpr(ridxs[k]);
				const int cls = fpclassify(v);
				uint8_t c = JIT_FP_IN_NORM;
				if (cls == FP_NAN) c = JIT_FP_IN_NAN;
				else if (cls == FP_INFINITE) c = JIT_FP_IN_INF;
				else if (cls == FP_SUBNORMAL) c = JIT_FP_IN_DENORM;
				else if (cls == FP_ZERO) c = JIT_FP_IN_ZERO;
				if (c > fp_in_class) fp_in_class = c;
			}
		}
		const bool is_rc = (op_hi == 59u || op_hi == 63u) ? ((opcode & 1u) != 0u)
			: (ii->format == VXR_form && (opcode & 0x400u) != 0u);
		const uint32_t why_sig = ns_jit_exit_pack_why(
			(uint32_t)fpscr(), (uint32_t)vscr().get(), (uint32_t)regs().msr,
			fp_in_class, is_rc, ns_dr_r24_live(pc_val));
		ns_jit_exit_census_note_exit(cause, ii->name, opcode, pc_val, why_sig);
	}
#endif
	// JIT, nested execution and the host opcode fixture call synchronously
	// on the CPU owner. Count before execute(), which can deliver or re-enter.
	if (__builtin_expect(ns_wp3_bridge::enabled, false))
		ns_wp3_bridge::ns_wp3_bridge_record(ii->mnemo, ii->name,
		                                   ii->format == VXR_form && (opcode & 0x400u));
	if (__builtin_expect(ns_altivec_census::enabled, false))
		ns_altivec_census::ns_altivec_fallback_record(opcode, pc_val);
	wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),pc());
	ii->execute(this, opcode);
	if (indirect_profile)
		ns_jit_indirect_profile_record(opcode, pc_val, indirect_ctr, indirect_lr,
		                               (uint32)pc());
}

void powerpc_cpu::jit_set_active()
{
	s_active_cpu = this;
	s_active_regs = regs_ptr();   /* NS_M18_PC_PROF: SIGPROF handler reads pc()/gpr[24] from here */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	gs_regs_ptr = regs_ptr();
	ns_ppc_active_cache_range_ptr = cache_range_addr();
#endif
}

extern "C" void ppc_jit_interp_one(uint32_t opcode, uint32_t pc_val)
{
	/* s_active_cpu is set by execute() and by jit_set_active() (test harness).
	 * A NULL here means the JIT was driven without registering a cpu — a bug. */
	assert(s_active_cpu != NULL);
	s_active_cpu->jit_interp_one(opcode, pc_val);
}

/* Native path (#374 S1): codegen-emitted observer for indirect terminators the
 * JIT compiles ITSELF — today the bclr family, which never reaches the bridge
 * above and is therefore invisible to the bridge-side recorder.
 *
 * Emitted by ppc-jit.cpp only when ns_jit_indirect_site_armed(site_pc) is true
 * at COMPILE time, so an unarmed build carries no call and no gate.
 *
 * Contract: called at the block's terminator boundary, where the runtime
 * contract already guarantees every architectural value is materialised — so
 * pc/lr/ctr are read straight from the register struct. `flags` carries
 * NS_JIP_F_MIXED_MODE for the LR-bit-0 bailout, which exits before any
 * architectural branch is resolved. */
extern "C" void ns_jit_indirect_observe(uint32_t site_pc, uint32_t flags)
{
	struct ns_jip_site *s = ns_jit_indirect_site((uint32)site_pc);
	if (!s) return;   /* defensive: armed set changed after compile */
	/* Same register handle the SIGPROF sampler uses; execute() publishes it. */
	volatile powerpc_registers *r = s_active_regs;
	if (!r) return;
	ns_jit_indirect_profile_record_site(s, "native", 0, (uint32)site_pc,
	                                    (uint32)r->ctr, (uint32)r->lr,
	                                    (uint32)r->pc, (uint32)flags);
}
#endif

static int ppc_refcount = 0;

#ifdef DO_CONVENTION_CALL_STATICS
template<> bool nv_mem_fun1_t<void, powerpc_cpu, uint32>::do_convention_call_init_done = false;
template<> int nv_mem_fun1_t<void, powerpc_cpu, uint32>::do_convention_call_code_len = 0;
template<> int nv_mem_fun1_t<void, powerpc_cpu, uint32>::do_convention_call_pf_offset = 0;
#endif

void powerpc_cpu::set_register(int id, any_register const & value)
{
	if (id >= powerpc_registers::GPR(0) && id <= powerpc_registers::GPR(31)) {
		gpr(id - powerpc_registers::GPR_BASE) = value.i;
		return;
	}
	if (id >= powerpc_registers::FPR(0) && id <= powerpc_registers::FPR(31)) {
		fpr(id - powerpc_registers::FPR_BASE) = value.d;
		return;
	}
	switch (id) {
	case powerpc_registers::CR:			cr().set(value.i);		break;
	case powerpc_registers::FPSCR:		fpscr() = value.i;		break;
	case powerpc_registers::XER:		xer().set(value.i);		break;
	case powerpc_registers::LR:			lr() = value.i;			break;
	case powerpc_registers::CTR:		ctr() = value.i;		break;
	case basic_registers::PC:
	case powerpc_registers::PC:			pc() = value.i;			break;
	case basic_registers::SP:
	case powerpc_registers::SP:			gpr(1)= value.i;		break;
	default:							abort();				break;
	}
}

any_register powerpc_cpu::get_register(int id)
{
	any_register value;
	if (id >= powerpc_registers::GPR(0) && id <= powerpc_registers::GPR(31)) {
		value.i = gpr(id - powerpc_registers::GPR_BASE);
		return value;
	}
	if (id >= powerpc_registers::FPR(0) && id <= powerpc_registers::FPR(31)) {
		value.d = fpr(id - powerpc_registers::FPR_BASE);
		return value;
	}
	switch (id) {
	case powerpc_registers::CR:			value.i = cr().get();	break;
	case powerpc_registers::FPSCR:		value.i = fpscr();		break;
	case powerpc_registers::XER:		value.i = xer().get();	break;
	case powerpc_registers::LR:			value.i = lr();			break;
	case powerpc_registers::CTR:		value.i = ctr();		break;
	case basic_registers::PC:
	case powerpc_registers::PC:			value.i = pc();			break;
	case basic_registers::SP:
	case powerpc_registers::SP:			value.i = gpr(1);		break;
	default:							abort();				break;
	}
	return value;
}

void powerpc_cpu::init_registers()
{
	assert((((uintptr)&vr(0)) % 16) == 0);
	for (int i = 0; i < 32; i++) {
		gpr(i) = 0;
		fpr(i) = 0;
	}
	cr().set(0);
	fpscr() = 0;
	xer().set(0);
	lr() = 0;
	ctr() = 0;
	pc() = 0;
	for (int i = 0; i < 4; i++) regs().sprg[i] = 0;	// SPRG0-3 must start clean (uninit -> divergence)
	// Wave 0: zero the pre-existing uninitialized trailing supervisor fields (malloc-
	// garbage cold-state bug — the regs struct comes from raw operator new). Also
	// initialize the new sr[16]/msr fields appended last.
	regs().sdr1 = 0;
	for (int i = 0; i < 16; i++) regs().bat[i] = 0;
	regs().srr0 = 0;
	regs().srr1 = 0;
	for (int i = 0; i < 16; i++) regs().sr[i] = 0;
	regs().msr = 0xf072;	// Cold value: byte-identical to old mfmsr hardcode (0xf072).
	regs().dsisr = 0;
	regs().dar = 0;
	regs().ras_top = 0;
	memset(regs().ras_ring, 0, sizeof(regs().ras_ring));
	// HID0 reset 0: the value every read returned before HID0 was stored (#2927), so a read
	// before the guest's first write is unchanged. Not a claim about Apple firmware's hand-off.
	regs().hid0 = 0;
#if KPX_MAX_CPUS != 1
	// These were zero-filled statics; the registers now come from malloc (operator new). The
	// one-CPU build has never cleared them: a separate change, because it alters shipped code.
	regs().reserve_valid = 0;
	regs().reserve_addr = 0;
#endif
#ifdef SHEEPSHAVER
	tau_reset();
	ns_m18_2337_history_init();
#else
	regs().thrm1 = 0;
	regs().thrm2 = 0;
	regs().thrm3 = 0;
	regs().tau_pad0 = 0;
	regs().tau_sample_start_tb[0] = 0;
	regs().tau_sample_start_tb[1] = 0;
	regs().tau_sample_armed[0] = 0;
	regs().tau_sample_armed[1] = 0;
	regs().tau_irq_pending = 0;
	memset(regs().tau_pad1, 0, sizeof(regs().tau_pad1));
#endif
}

void powerpc_cpu::init_flight_recorder()
{
#if PPC_FLIGHT_RECORDER
	log_ptr = 0;
	log_ptr_wrapped = false;
#endif
}

void powerpc_cpu::do_record_step(uint32 pc, uint32 opcode)
{
#if PPC_FLIGHT_RECORDER
	log[log_ptr].pc = pc;
	log[log_ptr].opcode = opcode;
#ifdef SHEEPSHAVER
	log[log_ptr].sp = gpr(1);
	log[log_ptr].r24 = gpr(24);
#endif
#if PPC_FLIGHT_RECORDER >= 2
	for (int i = 0; i < 32; i++) {
		log[log_ptr].r[i] = gpr(i);
		log[log_ptr].fr[i] = fpr(i);
	}
	log[log_ptr].lr = lr();
	log[log_ptr].ctr = ctr();
	log[log_ptr].cr = cr().get();
	log[log_ptr].xer = xer().get();
	log[log_ptr].fpscr = fpscr();
#endif
	log_ptr++;
	if (log_ptr == LOG_SIZE) {
		log_ptr = 0;
		log_ptr_wrapped = true;
	}
#endif
}

#if PPC_FLIGHT_RECORDER
void powerpc_cpu::start_log()
{
	logging = true;
	invalidate_cache();
}

void powerpc_cpu::stop_log()
{
	logging = false;
	invalidate_cache();
}

void powerpc_cpu::dump_log(const char *filename)
{
	if (filename == NULL)
		filename = "ppc.log";

	FILE *f = fopen(filename, "w");
	if (f == NULL)
		return;

	int start_ptr = 0;
	int log_size = log_ptr;
	if (log_ptr_wrapped) {
		start_ptr = log_ptr;
		log_size = LOG_SIZE;
	}

	for (int i = 0; i < log_size; i++) {
		int j = (i + start_ptr) % LOG_SIZE;
#if PPC_FLIGHT_RECORDER >= 2
		fprintf(f, " pc %08x  lr %08x ctr %08x  cr %08x xer %08x ", log[j].pc, log[j].lr, log[j].ctr, log[j].cr, log[j].xer);
		fprintf(f, " r0 %08x  r1 %08x  r2 %08x  r3 %08x ", log[j].r[0], log[j].r[1], log[j].r[2], log[j].r[3]);
		fprintf(f, " r4 %08x  r5 %08x  r6 %08x  r7 %08x ", log[j].r[4], log[j].r[5], log[j].r[6], log[j].r[7]);
		fprintf(f, " r8 %08x  r9 %08x r10 %08x r11 %08x ", log[j].r[8], log[j].r[9], log[j].r[10], log[j].r[11]);
		fprintf(f, "r12 %08x r13 %08x r14 %08x r15 %08x ", log[j].r[12], log[j].r[13], log[j].r[14], log[j].r[15]);
		fprintf(f, "r16 %08x r17 %08x r18 %08x r19 %08x ", log[j].r[16], log[j].r[17], log[j].r[18], log[j].r[19]);
		fprintf(f, "r20 %08x r21 %08x r22 %08x r23 %08x ", log[j].r[20], log[j].r[21], log[j].r[22], log[j].r[23]);
		fprintf(f, "r24 %08x r25 %08x r26 %08x r27 %08x ", log[j].r[24], log[j].r[25], log[j].r[26], log[j].r[27]);
		fprintf(f, "r28 %08x r29 %08x r30 %08x r31 %08x\n", log[j].r[28], log[j].r[29], log[j].r[30], log[j].r[31]);
		fprintf(f, "opcode %08x\n", log[j].opcode);
#else
		fprintf(f, " pc %08x opc %08x", log[j].pc, log[j].opcode);
#ifdef SHEEPSHAVER
		fprintf(f, " sp %08x r24 %08x", log[j].sp, log[j].r24);
#endif
		fprintf(f, "| ");
#if !ENABLE_MON
		fprintf(f, "\n");
#endif
#endif
#if ENABLE_MON
		disass_ppc(f, log[j].pc, log[j].opcode);
#endif
	}
	fclose(f);
}
#endif

#if ENABLE_MON
static uint32 mon_read_byte_ppc(uintptr addr)
{
	return *((uint8 *)addr);
}

static void mon_write_byte_ppc(uintptr addr, uint32 b)
{
	uint8 *m = (uint8 *)addr;
	*m = b;
}
#endif

#ifdef SHEEPSHAVER
/* Defined below (beside NkSupervisorEnabled); forward-declared for the gated
 * phys-reader install in initialize(). */
bool PagedMmuEnabled(void);
static uint32_t ns_pml_phys_read32(uint32_t pa, void *opaque);
/* The paged-MMU reader API supplies one opaque pointer.  Use the address of a
 * named tag to select the flat implementation; the callback never dereferences
 * it.  This avoids hiding the mode switch behind a magic non-NULL pointer. */
static char s_pml_flat_phys_reader_tag;
static void s1_bench_vmaccess(void);
#endif

void powerpc_cpu::initialize()
{
#ifdef SHEEPSHAVER
	printf("PowerPC CPU emulator by Gwenole Beauchesne\n");
	/* #1451 receipt is registered HERE, outside the arena lane it measures, so a
	 * boot that never reaches a depth-1 raise still prints NON-MEASUREMENT rather
	 * than nothing (ns_instrument_guard.h, Arming rule 3). Registers once. */
	NS_EXIT_DUMP(ns_m18_interp_emulop_depth1_summary);
#endif

#if PPC_PROFILE_REGS_USE
	reginfo = new register_info[32];
	for (int i = 0; i < 32; i++) {
		reginfo[i].id = i;
		reginfo[i].count = 0;
	}
#endif

	init_flight_recorder();
	init_decoder();
	init_registers();
	init_decode_cache();
	execute_depth = 0;

	// Initialize block lookup table
#if PPC_DECODE_CACHE || PPC_ENABLE_JIT
	my_block_cache.initialize();
#endif

	// Init cache range invalidate recorder
	cache_range.start = cache_range.end = 0;

	// Init syscalls handler
	execute_do_syscall = NULL;

	// Init field2mask
	for (int i = 0; i < 256; i++) {
		uint32 mask = 0;
		if (i & 0x01) mask |= 0x0000000f;
		if (i & 0x02) mask |= 0x000000f0;
		if (i & 0x04) mask |= 0x00000f00;
		if (i & 0x08) mask |= 0x0000f000;
		if (i & 0x10) mask |= 0x000f0000;
		if (i & 0x20) mask |= 0x00f00000;
		if (i & 0x40) mask |= 0x0f000000;
		if (i & 0x80) mask |= 0xf0000000;
		field2mask[i] = mask;
	}

#if ENABLE_MON
	mon_init();
	mon_read_byte = mon_read_byte_ppc;
	mon_write_byte = mon_write_byte_ppc;
#endif

#if PPC_PROFILE_COMPILE_TIME
	compile_count = 0;
	compile_time = 0;
	emul_start_time = clock();
#endif

#ifdef SHEEPSHAVER
	/* NS_M18 S1 T2: install the live guest-physical PTE reader for the softmmu
	 * HTAB walk. Gated (PagedMmuEnabled() => NS_M18_PAGED_MMU ∧ NK-supervisor ∧
	 * newworld); inert when the gate is off (reader stays NULL, paged_mmu_translate's
	 * HTAB path is never reached because the consult itself is gated off). */
	if (PagedMmuEnabled() ||
	    newsheep::nkdr::internal::guest_isi_live_route_requested()) {
		const char *flat_env = getenv("NS_M18_PML_FLAT_PHYS_READER");
		/* Flat is the verified production behavior.  Exact "0" deliberately keeps
		 * the old recursively translated reader as a same-binary rollback/A-B arm;
		 * unset, empty, and every other value select production. */
		const bool flat_phys_reader =
			!(flat_env && *flat_env && strcmp(flat_env, "0") == 0);
		const char *identity_cache_env = getenv("NS_M18_PML_IDENTITY_PAGE_CACHE");
		/* The memo is the production candidate, so exact "0" is its rollback/A-B
		 * arm.  It caches only the classifier's V=P proof, never translation data;
		 * the live shadow's mutation generation makes a stale proof unmatchable. */
		const bool identity_page_cache =
			!(identity_cache_env && *identity_cache_env && strcmp(identity_cache_env, "0") == 0);
		const char *identity_profile_env = getenv("NS_M18_PML_IDENTITY_PAGE_PROFILE");
		/* Keep evidence collection out of the treatment being timed.  Profiling is
		 * opt-in and gates the hot-path counter writes independently of the memo. */
		const bool identity_page_profile =
			identity_profile_env && *identity_profile_env &&
			strcmp(identity_profile_env, "0") != 0;
		/* These reader selectors are one invariant, expressed at both sides of the
		 * callback boundary.  Only a reader that consumes the walker's already-
		 * physical PTEG address may let pml_live_consult_ea() bypass its legacy TLS
		 * recursion guard.  The opaque tag selects that reader and carries no data. */
		pml_set_phys_reader_flat(flat_phys_reader ? 1 : 0);
		pml_set_identity_page_cache(identity_page_cache ? 1 : 0);
		pml_set_identity_page_profile(identity_page_profile ? 1 : 0);
		paged_mmu_set_phys_reader(
			ns_pml_phys_read32,
			flat_phys_reader ? &s_pml_flat_phys_reader_tag : NULL);
		/* Pre-create the consult singleton HERE (gate-on init, before guest execution),
		 * so the per-access consult never lazy-creates it on the hot path — closes the
		 * unsynchronized-lazy-create race the T4a audit flagged (a timer/IRQ thread can
		 * reach vm_do_get_real_address outside NK bringup). [audit m2 at-T4-entry] */
		(void)pml_live();
		/* init_registers() established the cold architectural MSR before the
		 * singleton existed. Publish it now so these phase-independent APIs do
		 * not mistake DR/IR for disabled until the guest's first mtmsr. */
		pml_live_notify_msr(regs().msr);
		/* ★B2 live R-PW1 proof (audit#1 m1): NS_PML_VERIFY_IDENTITY=1 arms the
		 * IDENTITY-arm cross-check on the live singleton so the G4 boot PROVES no
		 * IDENTITY EA secretly remaps (a [PML-VERIFY] line fires if R-PW1 breaks),
		 * instead of assuming it. Off by default (the cross-check walks the HTAB per
		 * IDENTITY access — diagnostic only). */
		if (getenv("NS_PML_VERIFY_IDENTITY")) {
			pml_set_identity_verify(pml_live(), 1);
			/* The Unix launch path pre-registers the exact standalone receipt before
			 * [DUMP-DONE]'s barrier. Retain this idempotent fallback for non-Unix
			 * callers; it never determines whether the verify lane is enabled. */
			ns_vm_verify_register_standalone();
		}
		fprintf(stderr, "[PAGED-MMU] live %sphys-reader + identity-page memo %s + consult singleton armed%s%s\n",
		        flat_phys_reader ? "flat " : "legacy ",
		        identity_page_cache ? "ON" : "OFF",
		        getenv("NS_PML_VERIFY_IDENTITY") ? " (identity-verify ON)" : "",
		        identity_page_profile ? " (memo-profile ON)" : "");
	}
	s1_bench_vmaccess();   /* ★B8 interp-path microbench; inert unless NS_S1_BENCH_VMACCESS set */
#endif
}

#if PPC_ENABLE_JIT
void powerpc_cpu::enable_jit(uint32 cache_size)
{
	use_jit = true;
	if (cache_size)
		codegen.set_cache_size(cache_size);
	codegen.initialize();
}
#endif

// Memory allocator returning powerpc_cpu objects aligned on 16-byte boundaries
// FORMAT: [ alignment ] magic identifier, offset to malloc'ed data, powerpc_cpu data
void *powerpc_cpu::operator new(size_t size)
{
	const int ALIGN = 16;

	// Allocate enough space for powerpc_cpu data + signature + align pad
	uint8 *ptr = (uint8 *)malloc(size + ALIGN * 2);
	if (ptr == NULL)
		throw std::bad_alloc();

	// Align memory
	int ofs = 0;
	while ((((uintptr)ptr) % ALIGN) != 0)
		ofs++, ptr++;

	// Insert signature and offset
	struct aligned_block_t {
		uint32 pad[(ALIGN - 8) / 4];
		uint32 signature;
		uint32 offset;
		uint8  data[sizeof(powerpc_cpu)];
	};
	aligned_block_t *blk = (aligned_block_t *)ptr;
	blk->signature = 0x53435055;		/* 'SCPU' */
	blk->offset = ofs + (&blk->data[0] - (uint8 *)blk);
	assert((((uintptr)&blk->data) % ALIGN) == 0);
	return &blk->data[0];
}

void powerpc_cpu::operator delete(void *p)
{
	uint32 *blk = (uint32 *)p;
	assert(blk[-2] == 0x53435055);		/* 'SCPU' */
	void *ptr = (void *)(((uintptr)p) - blk[-1]);
	free(ptr);
}

#ifdef SHEEPSHAVER
/* ---- #1286/#2053 prototype: NS_VEC_GATE / NS_FP_GATE (default off) --------
 * The MSR[VEC] / MSR[FP] checks and their NK deliveries. Contract and limits
 * live in vec_unavailable_nk.h; this is only the CPU-side application.
 *
 * Receipts, per kind ([VEC-GATE] / [FP-GATE]): the first 16 deliveries, the
 * first 8 refusals, and one exit summary. For AltiVec, `vsave=00000000` on a
 * shared-entry delivery means the NK will take its no-save-area path (ROM
 * 0x5031421c: an exception to the task, code 4), which real hardware would
 * also do for that context; it is counted, not suppressed. FP state lives
 * inline in the context (ctx+0x200), so FP has no such path.
 *
 * The context pointer can name the MixedMode context in the kernel-data
 * window (0x68fff400), which is not main RAM; ns_vec_gate_diag_read32 below
 * reads that window's host view (the #1620 EDP redirect's view on VM-on). A
 * word it still cannot read prints `vsave=unread` and counts as ctx_unread,
 * never as no_save_area. (PR #2052 comment 5838820788: an unread 0 was once
 * misread as "no save area".) */
extern uint32 RAMBase;
extern uint32 RAMSize;
struct NsUnavailStats {
	uint64 delivered[4];     /* by ns_vec_gate::Handler */
	uint64 refused[5];       /* by ns_vec_gate::Outcome */
	uint64 no_save_area;     /* save-area word READ and 0 (AltiVec only) */
	uint64 ctx_unread;       /* save-area word could not be read: not a zero */
	uint64 nested;           /* delivered with execute_depth > 1 */
	/* The NK's own restore counter for this kind ([KDP+0xed4] AltiVec, ROM
	 * 0x503141cc; [KDP+0xe88] FP, ROM 0x50313db8). It is sampled before the
	 * first counted delivery under the current KDP (SPRG0), and re-sampled if
	 * KDP moves (the Trampoline boots the NK at 0x68ffe000 before relocation),
	 * so the exit line compares like with like. */
	uint32 kdp;              /* SPRG0 at the latest counted delivery; 0 = none */
	uint32 nk_counter_first; /* counter before the first delivery under kdp */
	bool nk_counter_first_read;
	uint32 nk_counter_last;  /* counter before the latest delivery under kdp */
	bool nk_counter_last_read;
	uint64 since_kdp;        /* counted deliveries under kdp */
};
static NsUnavailStats s_vec_gate_stats, s_fp_gate_stats;
/* #1286/#2053 native JIT form: MSR tests emitted at compile time, [0] AltiVec,
 * [1] FP (ppc-jit.cpp pjit_unavail_gate_emit_check). A compile-time count, not
 * an execution count; 0 in a JIT run that executed gated words would mean the
 * native form never ran. */
uint64_t ns_vec_gate_jit_sites[2];

/* Reset per-process unavailability receipt counters, caps, and overrides
 * between NS_TEST_HEX_FILE batch vectors so vectors #9+ / #17+ never get
 * silenced and per-vector vec_gate=/fp_gate= directives stay isolated. */
void ns_unavail_gate_reset_for_test(int vec_override, int fp_override)
{
	s_vec_gate_stats = NsUnavailStats{};
	s_fp_gate_stats = NsUnavailStats{};
	ns_vec_gate_jit_sites[0] = 0;
	ns_vec_gate_jit_sites[1] = 0;
	ns_vec_gate::disarm_bits() = 0;
	ns_vec_gate::vec_override_for_test() = vec_override;
	ns_vec_gate::fp_override_for_test() = fp_override;
}

#include "nk_phys_read.h"
/* Guest-physical main-RAM word, or false. The tables, handler prefixes, the
 * KDP context word and the save-area pointer all live in main RAM on the
 * NewWorld arm (KDP 0x0fdfe000, handlers 0x00f1xxxx in the i1608a2 image), so a
 * miss here is a refusal, never a host fault. Uses vm_phys_read_memory_4 (raw
 * physical NATMEM, never vm_read_memory_4 translation) because the 0x800/0xF20
 * stubs run with translation off. CPU thread only. */
static NkPhysPageCache s_vec_gate_ok_pages;

static bool ns_vec_gate_read32(uint32_t a, uint32_t *out, void *)
{
	return nk_phys_checked_read32(
		a, out, NkPhysScope::MainRamOnly, (uint32_t)RAMBase, (uint32_t)RAMSize,
		[](uint32_t addr) { return vm_is_mmio(addr); },
		[](uint32_t addr) { return (uintptr_t)(VMBaseDiff + vm_wrap_address(addr)); },
		[](uintptr_t host, size_t len) { return ns_host_span_readable(host, len); },
		&s_vec_gate_ok_pages,
		[](uint32_t addr) { return (uint32_t)vm_phys_read_memory_4(addr); });
}

/* Diagnostic-only reader for the receipt's ctx/vsave fields. The NK's MixedMode
 * context (0x68fff400) lives in the kernel-data window, outside main RAM, so the plan
 * reader above refuses it and the receipt printed `ctx=unread:68fff400 vsave=00000000`
 * (#1858): the 0 was a placeholder, not a measurement. This reader also accepts
 * [KERNEL_DATA_BASE, +KERNEL_AREA_SIZE), which is host-mapped for the whole run. It
 * returns the host view (on VM-on the EDP redirect's view), which is what the NK's
 * real-mode load at ROM 0x50314190 reads on this arm; it is not used for delivery. */
static bool ns_vec_gate_diag_read32(uint32_t a, uint32_t *out)
{
	if (ns_vec_gate_read32(a, out, NULL))
		return true;
	const uint32_t kd = 0x68ffe000u, kd_size = 0x2000u;   /* KERNEL_DATA_BASE/AREA_SIZE */
	if ((a & 3u) || a < kd || a - kd > kd_size - 4u)
		return false;
	*out = vm_read_memory_4(a);
	return true;
}

static void ns_unavail_summary_one(const char *tag, const NsUnavailStats &st, bool fp)
{
	fprintf(stderr, "%s summary delivered_shared=%llu delivered_probe=%llu delivered_fp=%llu "
	        "no_save_area=%llu ctx_unread=%llu nested=%llu refused_msr=%llu refused_no_table=%llu "
	        "refused_no_handler=%llu refused_unknown_handler=%llu jit_msr_tests=%llu "
	        "(refusals executed permissively, as without the gate)\n", tag,
	        (unsigned long long)st.delivered[1], (unsigned long long)st.delivered[2],
	        (unsigned long long)st.delivered[3], (unsigned long long)st.no_save_area,
	        (unsigned long long)st.ctx_unread,
	        (unsigned long long)st.nested, (unsigned long long)st.refused[1],
	        (unsigned long long)st.refused[2], (unsigned long long)st.refused[3],
	        (unsigned long long)st.refused[4],
	        (unsigned long long)ns_vec_gate_jit_sites[fp ? 1 : 0]);
	/* The NK's own restore counter against our deliveries. Probe-entry
	 * deliveries (NK init) do not increment [KDP+0xed4], so compare it with
	 * delivered_shared; FP compares with delivered_fp. A delta below the
	 * delivered count means the NK took a delivery and did not restore. */
	/* Read ONLY at delivery time, never here: exit dumps can run after guest
	 * RAM is unmapped (the NS_TEST_HEX harness SIGSEGVs on such a read). The
	 * counter sampled before the latest delivery covers every earlier one, so
	 * the comparison is over deliveries 1..N-1 under this KDP; the last
	 * delivery's own restore is not covered. */
	const uint32 off = fp ? 0xe88u : 0xed4u;
	if (!st.kdp || !st.nk_counter_first_read || !st.nk_counter_last_read) {
		fprintf(stderr, "%s nk_counter [KDP+0x%x] unread (no delivery reached a readable KDP)\n",
		        tag, off);
	} else {
		const unsigned long long want = (unsigned long long)(st.since_kdp - 1u);
		const uint32 delta = st.nk_counter_last - st.nk_counter_first;
		fprintf(stderr, "%s nk_counter [KDP+0x%x] kdp=%08x first=%u at_last_delivery=%u delta=%u "
		        "vs delivered_%s_before_last=%llu%s (last delivery not covered)\n", tag, off,
		        st.kdp, st.nk_counter_first, st.nk_counter_last, delta, fp ? "fp" : "shared",
		        want, (unsigned long long)delta == want ? " (equal)" : " (DIFFER)");
	}
}

static void ns_vec_gate_summary(void)
{
	/* armed_at_start, not enabled(): a unit disarmed mid-run by an unrecognised NK still
	 * owes its summary (the refusal that disarmed it is in there). */
	if (ns_vec_gate::armed_at_start()) ns_unavail_summary_one("[VEC-GATE]", s_vec_gate_stats, false);
	if (ns_vec_gate::fp_armed_at_start()) ns_unavail_summary_one("[FP-GATE]", s_fp_gate_stats, true);
}

/* Registered once when a gate arms (init_decoder), so an armed run always
 * prints its summary, including the zero-delivery and nk_counter lines. */
void ns_vec_gate_register_summary(void)
{
	static bool s_registered = false;
	if (s_registered)
		return;
	s_registered = true;
	NS_EXIT_DUMP(ns_vec_gate_summary);
}

void powerpc_cpu::execute_vec_gated(uint32 opcode)
{
	const instr_info_t *ii = decode(opcode);
	const size_t idx = size_t(ii - &ii_table[0]);
	/* Which enable this word needs. A word can be wrapped only because its own
	 * gate is armed (init_decoder_entry asks is_gated()), and the FP and AltiVec
	 * opcode sets are disjoint. */
	const bool fp = ns_vec_gate::is_gated_fp(opcode);
	const uint32 bit = fp ? ns_vec_gate::kMsrFp : ns_vec_gate::kMsrVec;
	/* Enabled: the architected fast path, the original handler, unchanged. */
	if (__builtin_expect((regs().msr & bit) != 0, 1)) {
		vec_gate_real[idx](this, opcode);
		return;
	}
	/* Disarmed by an unrecognised NK or turned off for this batch vector:
	 * run the original handler. */
	if (__builtin_expect(ns_vec_gate::disarmed(fp) ||
	                     !(fp ? ns_vec_gate::fp_enabled() : ns_vec_gate::enabled()), 0)) {
		vec_gate_real[idx](this, opcode);
		return;
	}
	/* Foreign supervisor realm (guest_vec_route.h): the CPU raises FP/AltiVec
	 * Unavailable architecturally and the foreign system's own 0x800/0xF20 stub
	 * dispatches it. None of the NanoKernel admission below runs, so a foreign handler
	 * can neither be "refused" here nor disarm this unit (ns_vec_gate::disarm), which
	 * would switch lazy-FP/AltiVec gating off for Mac OS for the rest of the process.
	 * The NK-handler counters and nk_counter sampling are Mac OS-only and untouched. */
	if (__builtin_expect(guest_vector_foreign(), 0)) {
		ExcEntryTable none = {};
		NS_EXC_RING_HINT(fp ? 0x800u : 0xf20u);
		guest_vector_enter(fp ? ns_guest_vec::kFpUnavail : ns_guest_vec::kVecUnavail,
		                   ExcEnter(uint32(pc()), uint32(regs().msr), EXC_VECTOR_UNAVAILABLE, &none),
		                   fp ? "fp_unavailable" : "altivec_unavailable");
		return;
	}
	ns_vec_gate_register_summary();
	const char *tag = fp ? "[FP-GATE]" : "[VEC-GATE]";
	NsUnavailStats &st = fp ? s_fp_gate_stats : s_vec_gate_stats;
	const uint32 cur_pc = uint32(pc());
	const ns_vec_gate::Plan plan = ns_vec_gate::prepare(
		fp ? ns_vec_gate::Kind::Fp : ns_vec_gate::Kind::Vector,
		cur_pc, uint32(regs().msr), uint32(gpr(1)), uint32(lr()),
		sprg_reg(3), ns_vec_gate_read32, NULL);
	if (plan.outcome != ns_vec_gate::Outcome::Resolved) {
		const uint64 n = ++st.refused[unsigned(plan.outcome) % 5u];
		if (n <= 8)
			fprintf(stderr, "%s UNRESOLVED #%llu outcome=%u pc=%08x op=%08x "
			        "msr=%08x sprg3=%08x slot=%08x handler=%08x -> executed permissively\n",
			        tag, (unsigned long long)n, unsigned(plan.outcome), cur_pc, opcode,
			        uint32(regs().msr), sprg_reg(3), plan.table_slot, plan.handler);
		if (plan.outcome == ns_vec_gate::Outcome::UnknownHandler) {
			ns_vec_gate::disarm(fp);
			ns_vec_gate_request_jit_flush();
			fprintf(stderr, "%s DISARMED: [SPRG3+slot] names an unrecognised NK handler "
			        "(handler=%08x pc=%08x); this unit runs the old behaviour for the rest of "
			        "the process, JIT flush requested (#1286)\n", tag, plan.handler, cur_pc);
		}
		vec_gate_real[idx](this, opcode);
		return;
	}
	/* Diagnostic reads only, before any state changes: which context the NK
	 * will restore into. SPRG0 is KDP on this arm; [KDP-0x14] is the running
	 * context (ROM 0x5031418c / 0x50313dd0) and +0xd8 its vector save area. */
	uint32_t ctx = 0, vsave = 0;
	const bool have_ctx_ptr = ns_vec_gate_diag_read32(sprg_reg(0) - 0x14u, &ctx);
	const bool have_ctx = have_ctx_ptr && ns_vec_gate_diag_read32(ctx + 0xd8u, &vsave);
	/* Only deliveries the NK counts: FPUnavailInt, or the shared F20 entry
	 * (the NK-init probe handler does not touch [KDP+0xed4]). */
	if (plan.handler_kind == ns_vec_gate::Handler::SharedEntry ||
	    plan.handler_kind == ns_vec_gate::Handler::FpUnavail) {
		const uint32 kdp = sprg_reg(0);
		if (kdp != st.kdp || !st.nk_counter_first_read) {
			st.kdp = kdp;
			st.since_kdp = 0;
			st.nk_counter_first_read =
				ns_vec_gate_diag_read32(kdp + (fp ? 0xe88u : 0xed4u), &st.nk_counter_first);
		}
		st.nk_counter_last_read =
			ns_vec_gate_diag_read32(kdp + (fp ? 0xe88u : 0xed4u), &st.nk_counter_last);
		++st.since_kdp;
	}
	++st.delivered[unsigned(plan.handler_kind) % 4u];
	if (plan.handler_kind == ns_vec_gate::Handler::SharedEntry) {
		if (!have_ctx)
			++st.ctx_unread;
		else if (vsave == 0)
			++st.no_save_area;
	}
	if (execute_depth > 1)
		++st.nested;
	const uint64 total = st.delivered[1] + st.delivered[2] + st.delivered[3];
	if (total <= 16) {
		char vsave_txt[12];
		snprintf(vsave_txt, sizeof(vsave_txt), "%08x", vsave);
		fprintf(stderr, "%s %s #%llu kind=%s pc=%08x op=%08x msr=%08x sprg3=%08x "
		        "handler=%08x depth=%d ctx=%s%08x vsave=%s\n",
		        tag, fp ? "F800" : "F20", (unsigned long long)total,
		        plan.handler_kind == ns_vec_gate::Handler::SharedEntry ? "shared" :
		        plan.handler_kind == ns_vec_gate::Handler::ProbeEntry ? "probe" : "fp",
		        cur_pc, opcode, uint32(regs().msr), sprg_reg(3), plan.handler,
		        execute_depth, have_ctx_ptr ? "" : "unread:", ctx,
		        fp ? "n/a" : have_ctx ? vsave_txt : "unread");
	}
	/* One same-thread transition, PC last (the guest_isi_apply_plan order).
	 * No increment_pc: SRR0 is this instruction, which the handler's rfi
	 * re-executes with the enable bit set. */
	auto entry = ExcEntryPlan::with_sprg_save(
		{plan.srr0, plan.srr1, plan.msr, plan.handler}, plan.sprg1, plan.sprg2);
	entry.writes |= ExcEntryPlan::WriteStubR1Lr;
	entry.r1 = plan.gpr1;
	entry.lr = plan.lr;
	NS_EXC_RING_HINT(fp ? 0x800u : 0xf20u);   /* this applier call passes no srr_kind */
	apply_exception_entry(entry);
}

/* PPC-LE: the LE model (ppc-le-mode.inc) defers an FP/AltiVec memory word to its
 * decoded handler when an armed unavailable gate would act on it, so the gate's
 * delivery (or its documented permissive fallback) is decided in one place. */
bool powerpc_cpu::le_unavailable_gate_owns(uint32 opcode)
{
	if (!ns_vec_gate::is_gated(opcode))
		return false;
	const bool fp = ns_vec_gate::is_gated_fp(opcode);
	const uint32 bit = fp ? ns_vec_gate::kMsrFp : ns_vec_gate::kMsrVec;
	return (regs().msr & bit) == 0;
}

powerpc_cpu::powerpc_cpu()
#if PPC_ENABLE_JIT
	: codegen(this)
#endif
#else
powerpc_cpu::powerpc_cpu(task_struct *parent_task)
	: basic_cpu(parent_task)
#if PPC_ENABLE_JIT
	, codegen(this)
#endif
#endif
{
#if PPC_ENABLE_JIT
	use_jit = false;
#endif
	spcflags().init();
#ifdef SHEEPSHAVER
	/* Both the opcode harness and guest boot resolve PVR before creating
	 * the CPU. A process constructor runs too early to distinguish G3. */
	extern void ppc_le_model_arm(uint32 pvr);
	if (ppc_refcount == 0)
		ppc_le_model_arm(PVR);
#endif
	++ppc_refcount;
	initialize();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ns_ppc_active_cache_range_ptr = cache_range_addr();
#endif
#ifdef SHEEPSHAVER
	s_pace_spcflags.store(&spcflags(), std::memory_order_seq_cst);
#endif
}

#ifdef SHEEPSHAVER
static void ns_m18_paged_read_cpu_teardown(void);
#endif

powerpc_cpu::~powerpc_cpu()
{
#ifdef SHEEPSHAVER
	{
		powerpc_spcflags *expected = &spcflags();
		if (s_pace_spcflags.compare_exchange_strong(expected, NULL, std::memory_order_seq_cst)) {
			const uint64_t t0 = ns_classic_watch_monotonic_ns();
			while (s_pace_cpu_users.load(std::memory_order_seq_cst) != 0) {
				if (ns_classic_watch_monotonic_ns() - t0 >= 500000000ull)
					break;
				struct timespec ts = { 0, 50000 };
				nanosleep(&ts, NULL);
			}
		}
	}
	/* NS_M18_PAGED_READ needs live vm_read_memory_* plumbing. An atexit handler
	 * registered before this CPU was destroyed used to run afterward and turn a
	 * diagnostic shutdown into EXIT=139. Capture the final view while the CPU is
	 * still valid; the later atexit handler becomes a report-only fallback. */
	ns_m18_paged_read_cpu_teardown();
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (ns_ppc_active_cache_range_ptr == cache_range_addr())
		ns_ppc_active_cache_range_ptr = NULL;
#endif
	--ppc_refcount;
#if PPC_PROFILE_COMPILE_TIME
	clock_t emul_end_time = clock();

	const char *type = NULL;
#if PPC_ENABLE_JIT
	if (use_jit)
		type = "compile";
#endif
#if PPC_DECODE_CACHE
	if (!type)
		type = "predecode";
#endif
	if (type) {
		printf("### Statistics for block %s\n", type);
		printf("Total block %s count : %d\n", type, compile_count);
		uint32 emul_time = emul_end_time - emul_start_time;
		printf("Total emulation time : %.1f sec\n",
			   double(emul_time) / double(CLOCKS_PER_SEC));
		printf("Total %s time : %.1f sec (%.1f%%)\n", type,
			   double(compile_time) / double(CLOCKS_PER_SEC),
			   100.0 * double(compile_time) / double(emul_time));
		printf("\n");
	}
#endif

#if PPC_PROFILE_GENERIC_CALLS
	if (use_jit && ppc_refcount == 0) {
		uint64 total_generic_calls_count = 0;
		for (int i = 0; i < PPC_I(MAX); i++) {
			generic_calls_ids[i] = i;
			total_generic_calls_count += generic_calls_count[i];
		}
		qsort(generic_calls_ids, PPC_I(MAX), sizeof(int), generic_calls_compare);
		printf("Rank      Count Ratio Name\n");
		for (int i = 0; i < generic_calls_top_ten; i++) {
			uint32 mnemo = generic_calls_ids[i];
			uint32 count = generic_calls_count[mnemo];
			const instr_info_t *ii = powerpc_ii_table;
			while (ii->mnemo != mnemo)
				ii++;
			printf("%03d: %10lu %2.1f%% %s\n", i, count, 100.0*double(count)/double(total_generic_calls_count), ii->name);
		}
	}
#endif

#if PPC_PROFILE_REGS_USE
	printf("\n### Statistics for register usage\n");
	uint64 tot_reg_count = 0;
	for (int i = 0; i < 32; i++)
		tot_reg_count += reginfo[i].count;
	qsort(reginfo, 32, sizeof(register_info), register_info_compare);
	uint64 cum_reg_count = 0;
	for (int i = 0; i < 32; i++) {
		cum_reg_count += reginfo[i].count;
	    printf("r%-2d : %16llu %2.1f%% [%3.1f%%]\n",
			   reginfo[i].id, reginfo[i].count,
			   100.0*double(reginfo[i].count)/double(tot_reg_count),
			   100.0*double(cum_reg_count)/double(tot_reg_count));
	}
	delete[] reginfo;
#endif

	kill_decode_cache();

#if ENABLE_MON
	mon_exit();
#endif
}

void powerpc_cpu::dump_registers()
{
	fprintf(stderr, " r0 %08x   r1 %08x   r2 %08x   r3 %08x\n", gpr(0), gpr(1), gpr(2), gpr(3));
	fprintf(stderr, " r4 %08x   r5 %08x   r6 %08x   r7 %08x\n", gpr(4), gpr(5), gpr(6), gpr(7));
	fprintf(stderr, " r8 %08x   r9 %08x  r10 %08x  r11 %08x\n", gpr(8), gpr(9), gpr(10), gpr(11));
	fprintf(stderr, "r12 %08x  r13 %08x  r14 %08x  r15 %08x\n", gpr(12), gpr(13), gpr(14), gpr(15));
	fprintf(stderr, "r16 %08x  r17 %08x  r18 %08x  r19 %08x\n", gpr(16), gpr(17), gpr(18), gpr(19));
	fprintf(stderr, "r20 %08x  r21 %08x  r22 %08x  r23 %08x\n", gpr(20), gpr(21), gpr(22), gpr(23));
	fprintf(stderr, "r24 %08x  r25 %08x  r26 %08x  r27 %08x\n", gpr(24), gpr(25), gpr(26), gpr(27));
	fprintf(stderr, "r28 %08x  r29 %08x  r30 %08x  r31 %08x\n", gpr(28), gpr(29), gpr(30), gpr(31));
	fprintf(stderr, " f0 %02.5f   f1 %02.5f   f2 %02.5f   f3 %02.5f\n", fpr(0), fpr(1), fpr(2), fpr(3));
	fprintf(stderr, " f4 %02.5f   f5 %02.5f   f6 %02.5f   f7 %02.5f\n", fpr(4), fpr(5), fpr(6), fpr(7));
	fprintf(stderr, " f8 %02.5f   f9 %02.5f  f10 %02.5f  f11 %02.5f\n", fpr(8), fpr(9), fpr(10), fpr(11));
	fprintf(stderr, "f12 %02.5f  f13 %02.5f  f14 %02.5f  f15 %02.5f\n", fpr(12), fpr(13), fpr(14), fpr(15));
	fprintf(stderr, "f16 %02.5f  f17 %02.5f  f18 %02.5f  f19 %02.5f\n", fpr(16), fpr(17), fpr(18), fpr(19));
	fprintf(stderr, "f20 %02.5f  f21 %02.5f  f22 %02.5f  f23 %02.5f\n", fpr(20), fpr(21), fpr(22), fpr(23));
	fprintf(stderr, "f24 %02.5f  f25 %02.5f  f26 %02.5f  f27 %02.5f\n", fpr(24), fpr(25), fpr(26), fpr(27));
	fprintf(stderr, "f28 %02.5f  f29 %02.5f  f30 %02.5f  f31 %02.5f\n", fpr(28), fpr(29), fpr(30), fpr(31));
	fprintf(stderr, " lr %08x  ctr %08x   cr %08x  xer %08x\n", lr(), ctr(), cr().get(), xer().get());
	fprintf(stderr, " pc %08x fpscr %08x\n", pc(), fpscr());
	fflush(stderr);
}

void powerpc_cpu::dump_instruction(uint32 opcode)
{
	fprintf(stderr, "[%08x]-> %08x\n", pc(), opcode);
}

void powerpc_cpu::fake_dump_registers(uint32)
{
	dump_registers();
}

void powerpc_registers::interrupt_copy(powerpc_registers &oregs, powerpc_registers const &iregs)
{
	for (int i = 0; i < 32; i++) {
		oregs.gpr[i] = iregs.gpr[i];
		oregs.fpr[i] = iregs.fpr[i];
	}
	oregs.cr	= iregs.cr;
	oregs.fpscr	= iregs.fpscr;
	oregs.xer	= iregs.xer;
	oregs.lr	= iregs.lr;
	oregs.ctr	= iregs.ctr;
	oregs.pc	= iregs.pc;

	uint32 vrsave = iregs.vrsave;
	oregs.vrsave  = vrsave;
	if (vrsave) {
		for (int i = 31; i >= 0; i--) {
			if (vrsave & 1)
				oregs.vr[i] = iregs.vr[i];
			vrsave >>= 1;
		}
	}
}

#ifdef SHEEPSHAVER
/* M8 slot-4 consumption Task A — the deferred-EE-edge latch + telemetry
 * (rfi-atomicity emulation; design + windows: exc_core.h block comment,
 * single-source fill in rom_patches.cpp). Set ONLY by execute_mtmsr's EE
 * 0->1 edge inside the riser stub window, gate- and riser-conditional there;
 * consumed below in check_spcflags' newworld HANDLE arm. Single-threaded
 * CPU — plain globals, declared in exc_core.h (the g_exc_entry_table
 * pattern). */
uint32_t g_exc_deferred_ee_edge = 0;
ExcConsumeStats g_exc_consume_stats = { 0, 0, 0, 0, 0, 0, 0 };

static void exc_consume_atexit_dump(void)
{
	/* Telemetry note (Task-C P2): `fired` can legitimately EXCEED `deferred` —
	 * a suppressed in-window poll sets the latch via the held++ path WITHOUT
	 * a deferred++ (execute_mtmsr's edge is not the only latch setter), and
	 * each such latch episode still ends in one fire. Harmless; do not treat
	 * fired>deferred as an accounting bug. */
	fprintf(stderr, "[IRQ-CONSUME] deferred=%u held=%u fired=%u latch=%u "
	        "ticks_keepset=%u ticks_unix60=%u ticks_guest60=%u owner=%u\n",
	        g_exc_consume_stats.deferred, g_exc_consume_stats.held,
	        g_exc_consume_stats.fired, g_exc_deferred_ee_edge,
	        __atomic_load_n(&g_exc_consume_stats.ticks_keepset, __ATOMIC_RELAXED),
	        __atomic_load_n(&g_exc_consume_stats.ticks_unix60, __ATOMIC_RELAXED),
	        __atomic_load_n(&g_exc_consume_stats.ticks_guest60, __ATOMIC_RELAXED),
	        __atomic_load_n(&g_exc_consume_stats.ticks_guest_owner, __ATOMIC_RELAXED));
}

int ExcIrqConsumeEnabled(void)
{
	static int v = -1;
	if (v < 0) {
		const char *e = getenv("NS_NW_IRQ_CONSUME");
		v = (e && e[0] && e[0] != '0') ? 1 : 0;   /* default OFF (NS_NW_PIC polarity; flip-last at Task C) */
		if (v)
			atexit(exc_consume_atexit_dump);
	}
	return v;
}

/* NS_M18 S3 (Operation NewSheep) T1 — the master gate for the
 * two-supervisor restructure (REPLACE + EXT-injection shim). Resolved ONCE at
 * boot: env NS_M18_NK_SUPERVISOR, which is DEFAULT-ON for NewWorld
 * (MachineFrontierGate; "0" opts out) — so on a NewWorld profile this is on unless asked.
 * Boot-time mode-select ONLY — mirrors the newworld arm below (line ~1991);
 * MUST NOT become a per-block/per-access branch. MachineConfig is fixed at
 * MachineConfigInit() time, so the first call reads the resolved boolean.
 * Default OFF (env unset) => structurally inert: the gated body at the spcflag
 * poll (below) is reachable-but-empty, paravirtual byte-identical. T2/T3 land
 * the EXT-injection poll / synthetic-supervisor retirement behind this gate. */
static int g_nk_supervisor = -1;
bool NkSupervisorEnabled(void)
{
	if (g_nk_supervisor < 0) {
		// Frontier gate: default-ON for NewWorld (HEAVY trajectory); explicit env (incl. =0) wins; NS_M18_HEAVY_68K=0 = LIGHT contingency.
		g_nk_supervisor = MachineFrontierGate("NS_M18_NK_SUPERVISOR") ? 1 : 0;
	}
	return g_nk_supervisor != 0;
}

/* NS_M18 S1 (Operation NewSheep) T2 — the live paged-MMU gate. Resolved ONCE:
 * env NS_M18_PAGED_MMU (DEFAULT-ON for NewWorld via
 * MachineFrontierGate; "0" opts out) AND NkSupervisorEnabled() (★B6 co-gate — the
 * SR/BAT/SDR1 shadow is only meaningful once the NK supervisor lets those writes
 * STICK in regs(); NkSupervisorEnabled() already folds in MachineProfileIsNewWorld()).
 * Boot-time mode-select ONLY; MUST NOT become a per-block/per-access branch. Default
 * OFF (env unset) => structurally inert: the phys-reader is never installed, the
 * consult (T4) compiles out, paravirtual byte-identical. */
static int g_paged_mmu = -1;
/* ★B8 hot-path mirror: vm_do_get_real_address (vm.hpp) reads THIS global directly
 * (a plain load + predicted-not-taken branch) instead of calling PagedMmuEnabled()
 * per access — a per-access function call would not be within-noise for interpreted
 * paravirtual code. Default false; set true ONLY when the gate latches true (the
 * gated newworld path, which calls PagedMmuEnabled() in initialize() before any guest
 * execution). Paravirtual never sets it → the OFF path is one global load + branch. */
bool g_paged_mmu_active = false;
bool PagedMmuEnabled(void)
{
	if (g_paged_mmu < 0) {
		// Frontier gate (co-gated on NkSupervisorEnabled, which folds in NewWorld): default-ON for
		// NewWorld (HEAVY trajectory); explicit env (incl. =0) wins; NS_M18_HEAVY_68K=0 = LIGHT contingency.
		g_paged_mmu = (MachineFrontierGate("NS_M18_PAGED_MMU") && NkSupervisorEnabled()) ? 1 : 0;
		g_paged_mmu_active = (g_paged_mmu != 0);
	}
	return g_paged_mmu != 0;
}

/* NS_M18 S1 T2 — live guest-physical PTE reader for the softmmu HTAB walk
 * (paged_mmu_translate scans PTEGs through this). PTEG addresses are already
 * guest-physical RAM addresses. The production path uses the existing flat,
 * endian-correct helper; NS_M18_PML_FLAT_PHYS_READER=0 retains the recursive
 * callback and TLS guard as a rollback/A-B control. Installed only under the gate. */
static uint32_t ns_pml_phys_read32(uint32_t pa, void *opaque)
{
	/* opaque is only the mode tag installed above.  The walker has already
	 * translated this PTEG address, so the flat arm must not send it back through
	 * vm_do_get_real_address(); doing so caused the recursion that required TLS. */
	if (opaque)
		return vm_phys_read_memory_4(pa);
	return vm_read_memory_4(pa);
}

/* NS_M18_PAGED_READ=0xADDR[:len][;0xADDR2[:len2]...] — gated, read-ONLY, paged-MMU-aware
 * live-memory reader (diagnostic; PM tooling-turn 2026-06-17). Composes the live MMU state
 * the NK uses — paged_mmu_translate(SR/BAT/SDR1, ea) -> real phys -> vm_read_memory_4 —
 * to read live GUEST-VIRTUAL memory under the three-gate paged-MMU config, which NO
 * other tool reaches (NS_DUMP_ROM = ROM only; snapshot = direct RAM only; lldb =
 * host/direct mem, can't follow the paged redirect). Default-OFF, byte-identical.
 * Cell-identity on the inputs: the SR/BAT/SDR1 are MEASURED from the live regs at
 * the call site (slot-0 seam, SDR1=live). SELF-VALIDATE (read a known cell, confirm
 * it matches) before trusting any output. One-shot.
 *
 * Multiple ';'-separated clusters (2026-06-17 dr68k System-context Task-0): lets ONE boot
 * self-validate a known cell AND read a distant cluster (e.g. KDP+0x374 self-validate +
 * KDP+0x654 context block, which the 64-word per-cluster cap can't span in a single range). */
/* Did any dump actually emit cell lines? (fail-loud self-report — a silent
 * instrument is NOT a measurement; truth-protocol tri-state retrofit 2026-06-18.) */
static bool s_paged_read_ran = false;
static bool s_paged_read_final_ran = false;
/* Sequence orders diagnostic emissions only. It is not a guest instruction
 * count or an atomic/coherent memory snapshot, including at atexit. */
static uint64_t s_paged_read_sequence = 0;

/* Core emitter: reads the requested cells from the CURRENT pml_live shadow state.
 * TRI-STATE per cell — MEASURED (IDENTITY/SOFTMMU, pa+val) vs TRANSLATE-FAIL
 * (non-identity EA the live HTAB walk can't resolve → NO bogus val). `where` tags
 * the firing site (@twi-trap early vs @atexit final). sdr1/msr are for the header
 * only; pml_translate uses the live SHADOW (pml_notify_* state), so the read works
 * even when no regs are available (e.g. atexit with s_active_cpu set late). */
extern "C" uint64_t ns_m18_natmem_emu_base;  /* B2 step 4 (impl: main_unix.cpp); 0 unless HEAVY built it */

static void ns_m18_paged_read_emit(uint32_t sdr1, uint32_t msr, const char *where)
{
	const char *e = getenv("NS_M18_PAGED_READ");
	if (!e || !*e) return;
	s_paged_read_ran = true;
	const unsigned long long sequence = __atomic_add_fetch(&s_paged_read_sequence, 1, __ATOMIC_RELAXED);
	fprintf(stderr, "[PAGED-READ] %s SDR1=0x%08x MSR=0x%08x spec=%s phase=%s dump_seq=%llu\n", where, sdr1, msr, e, where, sequence);
	const char *p = e;
	while (p && *p) {
		uint32_t ea = (uint32_t)strtoul(p, NULL, 16);
		int len = 1;
		const char *colon = strchr(p, ':');
		const char *semi  = strchr(p, ';');
		if (colon && (!semi || colon < semi)) len = atoi(colon + 1);
		/* len is in WORDS (decimal atoi). Raised 64->1024 (=4KB, matching the
		 * NS_PROBE_PC clamp) so a single dump can cover a whole 68k routine/loop
		 * body; earlier the 64-word cap silently truncated larger requests. */
		if (len < 1) len = 1; if (len > 1024) len = 1024;
		fprintf(stderr, "[PAGED-READ] ea=0x%08x len=%d phase=%s dump_seq=%llu\n", ea, len, where, sequence);
		for (int i = 0; i < len; i++) {
			uint32_t va = ea + (uint32_t)i * 4;
			/* Tri-state: pml_translate returns ok(1/0) + regime. ok==0 (SOFTMMU
			 * non-identity EA with no mapping) => TRANSLATE-FAIL, print NO val.
			 * ok==1 => MEASURED (IDENTITY pa=ea, or SOFTMMU pa=resolved). vm_read_memory_4
			 * itself consults again for the actual read, so pass va (not pa). */
			uint32_t pa = va;
			pml_regime_t regime = PML_IDENTITY;
			int ok = pml_translate(pml_live(), va, &pa, &regime);
			if (!ok) {
				fprintf(stderr, "  [0x%08x] -> TRANSLATE-FAIL (non-identity EA, no live mapping) phase=%s dump_seq=%llu\n", va, where, sequence);
				continue;
			}
			uint32_t w = vm_read_memory_4(va);
			fprintf(stderr, "  [0x%08x] -> pa=0x%08x val=0x%08x  MEASURED(%s) phase=%s dump_seq=%llu\n",
			        va, pa, w, regime == PML_SOFTMMU ? "SOFTMMU" : "IDENTITY", where, sequence);
			/* B2 step 6 instrument fix: low-mem [0..0x3000] is the 68k emulator's PRIVATE
			 * NATMEM_EMU page (distinct from the PPC vector page at phys 0 that NATMEM/the
			 * read above sees). The 68k's real low-mem globals (e.g. 0x2b6) live on the EMU
			 * page, invisible to the NATMEM read. When NATMEM_EMU is built, ALSO dump the
			 * EMU-page value for low-mem EAs so we read what the 68k actually reads. */
			if (ns_m18_natmem_emu_base && va < 0x3000u) {
				uint32_t hostw = *(volatile uint32_t *)(uintptr_t)(ns_m18_natmem_emu_base + va);
				uint32_t emu = __builtin_bswap32(hostw);   // host LE -> guest BE
				fprintf(stderr, "  [0x%08x] -> EMU-PAGE val=0x%08x  (68k private low-mem; NATMEM above = PPC vector page) phase=%s dump_seq=%llu\n",
				        va, emu, where, sequence);
			}
		}
		p = semi ? semi + 1 : NULL;     // next cluster, or done
	}
}

static void ns_m18_paged_read_cpu_teardown(void)
{
	const char *e = getenv("NS_M18_PAGED_READ");
	if (e && *e && !s_paged_read_final_ran) {
		ns_m18_paged_read_emit(pml_live_get_sdr1(), pml_live_get_msr(),
		        "@cpu-teardown");
		s_paged_read_final_ran = true;
	}
	/* The inline interpreter bridge uses this pointer only while execute() is
	 * live. Null it now so a late diagnostic cannot mistake freed CPU state for
	 * a usable reader. */
	s_active_cpu = NULL;
}

/* Optional early one-shot; a final teardown/atexit emission may follow it.
 * Neither is guaranteed: abort/_Exit bypass atexit. Only emitted row phases
 * identify when a value was sampled, never an arming banner. */
extern "C" void ns_m18_paged_read_dump(powerpc_registers *r)
{
	static int s_trap_done = -1;
	if (s_trap_done == 0) return;
	const char *e = getenv("NS_M18_PAGED_READ");
	if (!e || !*e) { s_trap_done = 0; return; }
	s_trap_done = 0;  // one-shot for the trap path
	ns_m18_paged_read_emit(r->sdr1, r->msr, "@twi-trap");
}

/* Conditional fallback if CPU teardown did not emit. The shutdown drain may
 * run while the CPU is alive: this phase is not proof of settled/coherent state.
 * abort/_Exit skip this callback entirely. */
static void ns_m18_paged_read_atexit(void)
{
	const char *e = getenv("NS_M18_PAGED_READ");
	if (!e || !*e) return;
	if (s_paged_read_final_ran)
		return;
	if (s_active_cpu == NULL) {
		fprintf(stderr, "[PAGED-READ] INVALID final read missed CPU teardown; "
		        "refusing to dereference destroyed emulator state phase=@atexit dump_seq=%llu\n",
		        (unsigned long long)__atomic_add_fetch(&s_paged_read_sequence, 1, __ATOMIC_RELAXED));
		return;
	}
	/* SDR1/MSR from the pml_live SHADOW — the exact state pml_translate uses (no
	 * powerpc_cpu handle needed; regs() is private to the free atexit function). */
	ns_m18_paged_read_emit(pml_live_get_sdr1(), pml_live_get_msr(), "@atexit");
	s_paged_read_final_ran = true;
	if (!s_paged_read_ran)
		fprintf(stderr, "[PAGED-READ] INSTRUMENT: requested but never fired "
		        "(no trap AND atexit emit produced nothing — check the spec) phase=@atexit dump_seq=%llu\n",
		        (unsigned long long)__atomic_load_n(&s_paged_read_sequence, __ATOMIC_RELAXED));
}

/* NS_M18_BLUE_CTX (S3 milestone-5, default-OFF, NewWorld-only, READ-ONLY, atexit).
 * =============================================================================
 * Consolidated authoritative dump of the blue 68k System task's exit-time
 * scheduler state, resolving the muddled §4e/§4h record (which disagreed on
 * blue's ContextBlock address and whether the saved resume was warm or cold).
 *
 * WHAT IT ANSWERS: at the instant the process exits, is blue (a) blocked on an NK
 * scheduler wait-object (QLinks non-zero, linked on some queue), (b) cleanly
 * context-switched-OUT awaiting its RunAlternateContext alt-context to switch
 * back (state byte +0x18 == 2, QLinks == 0), or (c) something else? And WHERE
 * is its alt-context suspended? This is deliberately a structural snapshot,
 * not a root-cause verdict: a controlled Finder-reaching boot has the same
 * unready/linked/selector-0x37 shape at an arbitrary SIGTERM boundary. A timed
 * wait has an expiry/service path, not necessarily an object "signaller".
 *
 * It follows the TCB+0x88 ContextBlock indirection that NS_M18_PAGED_READ (which
 * takes only STATIC EAs) cannot, and dumps the CB's saved GPR/PC/MSR image plus
 * the named park-chain fields (r7=NameRegistry UPP, r18=ADB mgr, r24=$FE01+2 —
 * §4h). It also attempts the arena MMCB 0x68fff400 read; a TRANSLATE-FAIL there
 * is itself informative (the alt-context save area is not in the live paged view).
 *
 * blue TCB layout (disasm-confirmed, MakeUnready 0x50323e4c / MakeReady 0x50323ed8):
 *   +0x04 'TASK' tag   +0x08 RDYQ container   +0x10/+0x14 object-wait QLinks
 *   +0x18 state byte (0=unready 1=ready 2=switched-out)   +0x19 prio   +0x1c weight
 *   +0x24 owner tag ('time')   +0x74 per-task name ('blue')   +0x88 ContextBlock ptr
 * ContextBlock (CB) saved image (§4e Agent A / §4h): +0x84 FaultSrcPC, +0xa4 MSR,
 *   +0xfc saved PC, +0x13c r7, +0x194 r18, +0x1c4 r24.
 * Blue TCB address is the stable 0x1fdfbb40 for the later measured family. Override
 * with a bare hex address, or use NS_M18_BLUE_CTX=auto to require exactly one
 * self-identifying TASK/blue object in the live KDP's bounded 64-KiB allocation
 * window. This avoids carrying a family-specific allocator offset into v02.13. */
static bool ns_blue_ctx_rd(uint32_t va, uint32_t *out)
{
	/* Quit() invalidates the guest mappings before atexit callbacks run.  Honor
	 * the shared diagnostic teardown latch here so a requested snapshot reports
	 * unavailable data instead of turning a clean POWERDOWN into SIGSEGV. */
	if (s_ns_guest_mem_gone) return false;
	uint32_t pa = va; pml_regime_t regime = PML_IDENTITY;
	if (!pml_translate(pml_live(), va, &pa, &regime)) return false;
	/* pml_translate validates the paging map but NOT that the effective address is
	 * host-backed.  A stale/default TCB (the pre-phys-zero 0x1fdfbb40 vs the real
	 * phys-zero 0x0fdfbb40) lands in the RAM->ROM gap; under IDENTITY regime that
	 * translates cleanly yet vm_read_memory_4 then SIGSEGVs the atexit read (a
	 * diagnostic crashing its own teardown).  Bounds-check to configured RAM so an
	 * out-of-range read reports unavailable instead of faulting. */
	if (va < RAMBase || (uint64_t)va + 4u > (uint64_t)RAMBase + RAMSize) return false;
	*out = vm_read_memory_4(va);
	return true;
}
static void ns_m18_blue_ctx_atexit(void)
{
	const char *e = getenv("NS_M18_BLUE_CTX");
	if (!e || !*e || (e[0] == '0' && e[1] == '\0')) return;
	if (s_ns_guest_mem_gone) {
		fprintf(stderr, "[BLUE-CTX] SKIP: guest memory unavailable during teardown\n");
		return;
	}
	uint32_t tcb = 0x1fdfbb40u;
	const bool auto_mode = strcmp(e, "auto") == 0;
	if (auto_mode) {
		const uint32_t kdp = ns_nk_live_kdp_base(pml_live_get_sdr1());
		const uint32_t lo = kdp & 0xffff0000u;
		uint32_t found = 0;
		unsigned matches = 0;
		for (uint32_t offset = 0x74u; offset < 0x10000u; offset += 4u) {
			uint32_t name = 0, tag = 0;
			const uint32_t name_cell = lo + offset;
			const uint32_t candidate = name_cell - 0x74u;
			if (ns_blue_ctx_rd(name_cell, &name) && name == 0x626c7565u &&
			    ns_blue_ctx_rd(candidate + 0x04u, &tag) && tag == 0x5441534bu) {
				found = candidate;
				matches++;
			}
		}
		if (matches != 1) {
			fprintf(stderr, "[BLUE-CTX] AUTO-RESOLVE FAIL: live KDP=%08x window=%08x-%08x "
			        "TASK/blue matches=%u — no TCB selected\n",
			        kdp, lo, lo + 0xffffu, matches);
			return;
		}
		tcb = found;
		fprintf(stderr, "[BLUE-CTX] AUTO-RESOLVE PASS: live KDP=%08x TASK/blue TCB=%08x "
		        "(exactly one bounded match)\n", kdp, tcb);
	} else if (e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) {
		tcb = (uint32_t)strtoul(e, NULL, 16);
	}

	fprintf(stderr, "[BLUE-CTX] ===== blue exit-state snapshot (atexit, read-only) TCB=0x%08x =====\n", tcb);
	uint32_t tag=0, name=0, w18=0, ql0=0, ql1=0, cb=0, wt=0;
	ns_blue_ctx_rd(tcb + 0x04, &tag);
	ns_blue_ctx_rd(tcb + 0x74, &name);
	ns_blue_ctx_rd(tcb + 0x18, &w18);
	ns_blue_ctx_rd(tcb + 0x10, &ql0);
	ns_blue_ctx_rd(tcb + 0x14, &ql1);
	ns_blue_ctx_rd(tcb + 0x1c, &wt);
	const uint32_t state = (w18 >> 24) & 0xff, prio = (w18 >> 16) & 0xff;
	if (auto_mode) {
		uint32_t id=0, node0=0, queue_tag=0, timer_hi=0, timer_lo=0;
		uint32_t flags=0, service=0, wait_object=0;
		ns_blue_ctx_rd(tcb + 0x00, &id);
		ns_blue_ctx_rd(tcb + 0x08, &node0);
		const bool queue_tag_ok = ql0 && ns_blue_ctx_rd(ql0 + 0x04, &queue_tag);
		ns_blue_ctx_rd(tcb + 0x58, &timer_hi);
		ns_blue_ctx_rd(tcb + 0x5c, &timer_lo);
		ns_blue_ctx_rd(tcb + 0x64, &flags);
		ns_blue_ctx_rd(tcb + 0x9c, &service);
		ns_blue_ctx_rd(tcb + 0xa0, &wait_object);
		fprintf(stderr, "[BLUE-CTX] AUTO-RAW: ID=%08x tag=%08x name=%08x state=%u prio=%u "
		        "weight=%08x\n[BLUE-CTX]   node[+0x08]=%08x QLinks[+0x10/+0x14]=%08x/%08x "
		        "queue-tag[link+4]=%08x%s timer-cells[+0x58/+0x5c]=%08x/%08x\n"
		        "[BLUE-CTX]   flags[+0x64]=%08x service[+0x9c]=%08x wait-object[+0xa0]=%08x\n",
		        id, tag, name, state, prio, wt, node0, ql0, ql1, queue_tag,
		        queue_tag_ok ? "" : " (UNRESOLVED)", timer_hi, timer_lo,
		        flags, service, wait_object);
		const char *classification =
		    (state == 0 && queue_tag == 0x444c5951u) ? "UNREADY on DLYQ"
		  : (state == 1 && queue_tag == 0x52445951u) ? "READY on RDYQ"
		  : "UNKNOWN — retain raw fields";
		fprintf(stderr, "[BLUE-CTX] AUTO-CLASSIFY: %s\n", classification);
		/* The auto resolver deliberately proves only identity and scheduler linkage.
		 * Later-family +0x88/arena layouts are not contracts for v02.13; following
		 * them here manufactured a plausible but false ContextBlock diagnosis. */
		return;
	}
	const bool ok = ns_blue_ctx_rd(tcb + 0x88, &cb);
	fprintf(stderr, "[BLUE-CTX] TCB +0x04(tag)=%08x +0x74(name)=%08x  state[+0x18]=%u prio[+0x19]=%u "
	        "weight[+0x1c]=%08x\n[BLUE-CTX]   QLinks +0x10=%08x +0x14=%08x  CBptr[+0x88]=%08x%s\n",
	        tag, name, state, prio, wt, ql0, ql1, cb, ok ? "" : " (CBptr TRANSLATE-FAIL)");
	const bool is_blue = (name == 0x626c7565u);     /* 'blue' */
	const bool unqueued = (ql0 == 0 && ql1 == 0);
	const char *shape =
	    (state == 0 && !unqueued)
	      ? "WAITING — state=unready(0) + LINKED on an NK wait/timer queue (normal at some exit boundaries)"
	    : (state == 2 && unqueued)
	      ? "SWITCHED-OUT(2) + unqueued — transient mid-context-switch"
	    : "unexpected shape — re-examine";
	fprintf(stderr, "[BLUE-CTX] CLASSIFY: name=%s  %s  %s => %s\n",
	        is_blue ? "blue(OK)" : "NOT-blue(!)",
	        unqueued ? "NOT on any object wait-queue (QLinks 0/0)"
	                 : "LINKED on a wait/timer queue",
	        state == 2 ? "state=switched-OUT(2)" : (state == 0 ? "state=unready(0)" : "state=ready(1)"),
	        shape);
	if (!unqueued)
		fprintf(stderr, "[BLUE-CTX]   wait/timer-queue link = 0x%08x (QLink fwd/bwd; the queue "
		        "blue is enqueued on) — compare expiry/service progress before assigning causality\n", ql0);

	/* Follow the CB pointer (the indirection PAGED_READ can't): dump the saved image.
	 * Blue's live CB is the ARENA MixedMode context (MMCB 0x68fff400) while blue is IN
	 * its RunAlternateContext excursion, so accept both the NK-data range and the arena
	 * mirror range (both resolve through the live paged view at atexit). */
	const bool cb_is_arena = (cb >= 0x68000000u && cb < 0x69000000u);
	/* phys-zero family: same NK-reserved top-of-RAM window as the pre-phys-zero
	 * 0x1fd00000-0x20000000 range, shifted by the family's -0x10000000 rebase.
	 * Evidence 2026-09-05: observed CBptr=0x0fdff100 alongside TCB=0x0fdfbb40 (both
	 * inside the documented NK top-of-RAM reservation, live KDP=0x0fdfe000,
	 * UsableMemorySize=0x0fd7f000..PhysicalMemorySize=0x0fffc000 — ADDRESS-CODEX.md). */
	const bool cb_is_physzero = (cb >= 0x0fd00000u && cb < 0x10000000u);
	if ((cb >= 0x1fd00000u && cb < 0x20000000u) || cb_is_physzero || cb_is_arena) {
		uint32_t pc=0, msr=0;
		ns_blue_ctx_rd(cb + 0xfc, &pc);
		ns_blue_ctx_rd(cb + 0xa4, &msr);
		if (cb_is_arena) {
			/* Arena MMCB (native MixedMode alt-context) layout — MEASURED this session:
			 * +0xfc saved PC, +0xa4 MSR, +0x104 r0 (NK syscall selector), +0x10c SP,
			 * +0x114 r2/TOC. The park is blue's excursion suspended in an MP-Services
			 * syscall stub (li r0,<sel>; sc; blr @0x500d66xx). */
			uint32_t r0=0, sp=0, toc=0;
			ns_blue_ctx_rd(cb + 0x104, &r0);
			ns_blue_ctx_rd(cb + 0x10c, &sp);
			ns_blue_ctx_rd(cb + 0x114, &toc);
			fprintf(stderr, "[BLUE-CTX] CB=0x%08x = ARENA MMCB (native alt-context). PC[+0xfc]=%08x "
			        "MSR[+0xa4]=%08x (EE=%u PR=%u)\n[BLUE-CTX]   r0[+0x104]=%08x (NK sc selector: "
			        "0x37=MPDelayUntil) SP[+0x10c]=%08x TOC[+0x114]=%08x  => blue's excursion is "
			        "parked in an MP-Services timed-wait syscall\n",
			        cb, pc, msr, (msr >> 15) & 1, (msr >> 14) & 1, r0, sp, toc);
		} else {
			/* NK ContextBlock layout (§4e Agent A / §4h): the 68k-side park chain. */
			uint32_t fsp=0, r7=0, r18=0, r24=0;
			ns_blue_ctx_rd(cb + 0x84, &fsp);
			ns_blue_ctx_rd(cb + 0x13c, &r7);
			ns_blue_ctx_rd(cb + 0x194, &r18);
			ns_blue_ctx_rd(cb + 0x1c4, &r24);
			fprintf(stderr, "[BLUE-CTX] CB=0x%08x = NK ContextBlock. PC[+0xfc]=%08x FaultSrcPC[+0x84]=%08x "
			        "MSR[+0xa4]=%08x (EE=%u PR=%u)\n[BLUE-CTX]   r7[+0x13c]=%08x r18[+0x194]=%08x "
			        "r24[+0x1c4]=%08x  (park-chain: r7=NameRegistry-UPP, r18=ADB-mgr, r24=$FE01+2)\n",
			        cb, pc, fsp, msr, (msr >> 15) & 1, (msr >> 14) & 1, r7, r18, r24);
		}
		fprintf(stderr, "[BLUE-CTX]   CB rows +0x80.. :");
		for (uint32_t off = 0x80; off < 0x200; off += 4) {
			if ((off & 0x1f) == 0) fprintf(stderr, "\n[BLUE-CTX]   +%03x:", off);
			uint32_t v = 0; ns_blue_ctx_rd(cb + off, &v);
			fprintf(stderr, " %08x", v);
		}
		fprintf(stderr, "\n");
	}

	/* Attempt the arena MMCB (native alt-context save area); non-identity — a
	 * TRANSLATE-FAIL is the expected, informative result (not in the live paged view). */
	uint32_t mmcb_pc = 0;
	if (ns_blue_ctx_rd(0x68fff400u + 0xfc, &mmcb_pc))
		fprintf(stderr, "[BLUE-CTX] MMCB 0x68fff400 saved PC[+0xfc]=%08x (alt-context poll site)\n", mmcb_pc);
	else
		fprintf(stderr, "[BLUE-CTX] MMCB 0x68fff400: TRANSLATE-FAIL (arena save area not in live paged view — expected)\n");
	(void)is_blue;
}
static void ns_m18_blue_ctx_arm(void)
{
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_BLUE_CTX");
	armed = (e && *e && !(e[0] == '0' && e[1] == '\0')
	         && MachineProfileIsNewWorld() && PagedMmuEnabled()) ? 1 : 0;
	if (armed) {
		atexit(ns_m18_blue_ctx_atexit);
		fprintf(stderr, "[BLUE-CTX] armed (atexit, read-only): dumps blue scheduler state; "
		        "auto is layout-neutral, explicit/default addresses include family-specific CB/MMCB — spec=%s\n", e);
	}
}


/* Arm the reliable atexit trigger ONCE at execute() entry (mirrors the DECODE_TRACE
 * eager-arm idiom). Guarantees the requested cells are read at exit even when the
 * twi trap never fires. Default-OFF byte-identical (cached; one predicted-not-taken
 * branch when the env is unset). */
/* ---- NS_VM_PAGE_CENSUS (#1151 FABLE-D, DEFAULT-OFF, READ-ONLY, atexit) ------
 *
 * Wires the portable census in src/machine/vm_page_census.cpp, which had a public
 * arm() declaration and NO definition, so its HTAB / FlatPageList walkers were
 * unreachable from a live boot.  Answers the two acceptance questions the
 * NS_M18_HTAB_FAULT levels cannot answer from their own counters:
 *   1. does valid_ptes track (HashTableCreateCount - HashTableDeleteCount)?
 *   2. does the FlatPageList window read the same with the VM shadow disabled?
 *
 * KDP is derived from SDR1 as htaborg - 0x2000 (the documented HTAB-vs-KDP base
 * relation, tools/kdp-layout.py), and every read goes through the same physical
 * reader the softmmu walker uses, failing closed rather than fabricating a row. */
/* ---- NS_VM_PAGE_CENSUS_TOUCH (#1151, DEFAULT-OFF) --------------------------
 *
 * Rescued from `agent/1151-phasematch` (51a4d4971), which the 18b4a4060 salvage pass
 * left behind, WITH the sizing defect fixed. The original sized its bitmap RAMSize>>12
 * and based it at RAMBase, so every logical page index at or above RAMSize/4096 was
 * structurally ineligible: its published "touched = 8 of 197,853" was a measurement of
 * 1,612 rows, not 197,853 (this is the motivating example in ns_instrument_guard.h
 * "Coverage"). Here the bitmap spans the WHOLE 32-bit guest page space -- 2^20 pages,
 * 128 KiB, allocated only when armed -- so the claim and the capacity coincide, and the
 * atexit report runs its own ns_instrument::Coverage so a future narrowing cannot go
 * unannounced. The marks counter is the positive control: a zero intersection with zero
 * marks is a NON-MEASUREMENT, not "the guest touched no non-resident page".
 *
 * Written from vm_do_get_real_address (vm.hpp), i.e. the INTERPRETER address path only.
 * A JIT block's inline NATMEM load never passes through it. A hit here is real; a zero
 * here is not proof of no access. */
extern "C" unsigned char *ns_vm_touch_bitmap = 0;
/* #1959 NS_LOWMEM_WRITE_OBS: vm.hpp's host-write hook (vm_lmwo_note_write).  Defined here, not
 * in the observer, for the same reason as the touch bitmap above: vm.hpp is inline in every
 * main-binary TU and needs exactly one definition.  NULL = off; ns_lmwo_arm_from_env sets it. */
ns_lmwo_hook_fn ns_lmwo_hook_vm = 0;
extern "C" uint32_t ns_vm_touch_pages = 0;
extern "C" uint32_t ns_vm_touch_base = 0;
extern "C" unsigned long long ns_vm_touch_marks = 0;
enum { NS_VM_TOUCH_PAGES_ALL = 0x100000u };   /* 4 GiB / 4 KiB */

static void ns_vm_census_touch_arm(void)
{
	const char *e = getenv("NS_VM_PAGE_CENSUS_TOUCH");
	if (!e || !*e || strcmp(e, "0") == 0)
		return;
	unsigned char *bm = (unsigned char *)calloc(NS_VM_TOUCH_PAGES_ALL / 8u, 1);
	if (!bm) {
		fprintf(stderr, "[VM-CENSUS TOUCH] INSTRUMENT: bitmap allocation FAILED - "
		        "the non-resident/accessed intersection will NOT be measured\n");
		return;
	}
	ns_vm_touch_base = 0u;
	ns_vm_touch_pages = NS_VM_TOUCH_PAGES_ALL;
	ns_vm_touch_bitmap = bm;   /* published LAST: the reader tests this pointer */
	fprintf(stderr, "[VM-CENSUS TOUCH] armed base=%08x pages=%u (whole 32-bit page "
	        "space; interpreter path only)\n", ns_vm_touch_base, ns_vm_touch_pages);
}

/* #2588: the census walks FlatPageList rows whose base (KDP+0x6b0) and count (KDP+0x6a8)
 * are guest data, and its contract is "a read that fails is counted in read_failures".
 * The raw vm_phys_read_memory_4() could never fail: a wild base faulted instead, and on the
 * Quit() path (guest memory already released) every read faulted. Refuse instead: guest
 * memory gone, or the host page behind VMBaseDiff+pa not mapped (probed outside RAM only,
 * so the in-RAM walk costs one compare per row). Same value for every readable address. */
static int ns_vm_census_read32(uint32_t pa, uint32_t *out, void *ctx)
{
	(void)ctx;
	if (!out) return -1;
	if (s_ns_guest_mem_gone) { s_ns_diag_refused++; return -1; }
	const uintptr_t host = (uintptr_t)(VMBaseDiff + vm_wrap_address(pa));
	if (!((uint64_t)pa >= RAMBase && (uint64_t)pa + 4 <= (uint64_t)RAMBase + RAMSize) &&
	    !ns_host_span_readable(host, 4)) {
		s_ns_diag_refused++;
		return -1;
	}
	*out = vm_phys_read_memory_4(pa);
	return 0;
}
/* The census's own direct KDP cells, through the same refusal; 0xffffffff on refusal. */
static uint32_t ns_vm_census_cell(uint32_t pa)
{
	uint32_t v = 0xffffffffu;
	return ns_vm_census_read32(pa, &v, NULL) == 0 ? v : 0xffffffffu;
}

/* #1151: cross the census's NON-RESIDENT FlatPageList rows against pages the guest
 * actually touched. Every number goes through ns_instrument::Coverage, so a bitmap that
 * cannot represent part of the claimed population says so instead of quoting a hit count
 * against a denominator it never covered. */
static void ns_vm_census_touch_report(uint32_t flat, uint32_t entries, uint32_t nonresident)
{
	if (!ns_vm_touch_bitmap) {
		fprintf(stderr, "[VM-CENSUS TOUCH] NOT ARMED - the non-resident/accessed "
		                "intersection was NOT measured (this is not a zero)\n");
		return;
	}
	if (!ns_vm_touch_marks) {
		fprintf(stderr, "[VM-CENSUS TOUCH] VOID: positive control \"any DR=1 interpreter "
		                "access\" never fired (marks=0) -- the bitmap is empty because "
		                "NOTHING WAS RECORDED, not because nothing was touched\n");
		return;
	}
	ns_instrument::Coverage cov(0, (uint64_t)entries,
	                            (uint64_t)ns_vm_touch_base >> 12,
	                            ((uint64_t)ns_vm_touch_base >> 12) + ns_vm_touch_pages);
	uint32_t hits = 0, shown = 0;
	for (uint32_t i = 0; i < entries; i++) {
		uint32_t desc = 0;
		if (ns_vm_census_read32(flat + i * 4u, &desc, NULL) != 0 || (desc & 1u))
			continue;   /* unreadable, or RESIDENT (bit 0) -- not our population */
		/* The row index is a LOGICAL page; probe both plausible bases rather than
		 * assuming one, and say which matched. RAMBase==0 makes the two candidates the
		 * SAME address -- the inherited version then counted such a row TWICE, which is
		 * how a 4-row result renders as "8". Count each ROW at most once, and say which
		 * base(s) matched. */
		const uint32_t cand[2] = { i << 12, (uint32_t)RAMBase + (i << 12) };
		const int ncand = (cand[1] == cand[0]) ? 1 : 2;
		int matched = 0;
		for (int k = 0; k < ncand; k++) {
			const uint32_t pg = cand[k] >> 12;
			if (!cov.observe(pg))
				continue;
			if (!(ns_vm_touch_bitmap[pg >> 3] & (1u << (pg & 7))))
				continue;
			if (matched++)
				continue;   /* same ROW, other base: already counted */
			hits++;
			if (shown++ < 16)
				fprintf(stderr, "[VM-NONRES-ACCESS] row=%u desc=%08x ea=%08x "
				                "(base=%s%s) TOUCHED while non-resident\n",
				        i, desc, cand[k], k ? "RAMBase" : "0",
				        ncand == 1 ? "==RAMBase" : "");
		}
	}
	/* Two DIFFERENT denominators, printed separately on purpose. The result is over the
	 * NON-RESIDENT population; the Coverage line is over the ROW-INDEX space and says
	 * whether the bitmap could represent it at all. Collapsing them is exactly how
	 * "touched = 8 of 197,853" got published when 196,241 of those rows were never
	 * eligible (ns_instrument_guard.h "Coverage"). */
	fprintf(stderr, "[VM-CENSUS TOUCH] touched %u of %u NON-RESIDENT rows "
	        "(marks=%llu; interpreter path only, so a hit is real but a zero is NOT "
	        "proof of no access)\n", hits, nonresident, ns_vm_touch_marks);
	cov.report(stderr, "[VM-CENSUS TOUCH] row-index representability: hits", hits);
}

/* #1151: the four-way NS_PML_VERIFY_IDENTITY split. Rescued from 51a4d4971; the
 * 18b4a4060 salvage left it behind and this branch has been running the PRE-SPLIT
 * single counter, whose zero is ambiguous three ways. See docs/newworld-boot/
 * I1151-GUEST-PAGE-TABLE-CENSUS.md "Decoding [VM-CENSUS VERIFY]" for the mapping.
 * Path-dependent (interpreter accesses only) and labelled as such. */
static void ns_vm_verify_report(void)
{
	struct pml_verify_counts vc;
	pml_identity_verify_counts(pml_live(), &vc);
	fprintf(stderr,
	        "[VM-CENSUS VERIFY] checked=%llu identity_ok=%llu REMAPPED=%llu "
	        "unmapped=%llu dr1_seen=%llu dr0_seen=%llu "
	        "forced_dr1{identity=%llu REMAPPED=%llu unmapped=%llu}\n",
	        vc.checked, vc.identity_ok, vc.violations, vc.unmapped,
	        vc.dr1_seen, vc.dr0_seen, vc.dr1_forced_identity,
	        vc.dr1_forced_remapped, vc.dr1_forced_unmapped);
	if (!vc.checked)
		fprintf(stderr, "[VM-CENSUS VERIFY] NOT ARMED (or the IDENTITY branch never ran) "
		                "- this arm measured NOTHING; do not read its zeros as a result. "
		                "Arm NS_PML_VERIFY_IDENTITY=1 and check the paravirtual gate.\n");
}

/* #1605 cross-flag printer. Set once the NS_VM_PAGE_CENSUS dump (which prints the
 * VERIFY split first) is registered, so the standalone printer never duplicates it. */
static bool s_vm_page_census_dump_registered = false;
static void ns_vm_verify_standalone_atexit(void)
{
	if (s_vm_page_census_dump_registered) return;
	ns_vm_verify_report();
	fflush(stderr);
}
static int ns_vm_verify_register_standalone_once(void)
{
	static bool registered = false;
	if (registered) return 0;
	const int rc = NS_EXIT_DUMP(ns_vm_verify_standalone_atexit);
	if (rc == 0)
		registered = true;
	return rc;
}

extern "C" void ns_vm_verify_register_standalone(void)
{
	(void)ns_vm_verify_register_standalone_once();
}

extern "C" void ns_vm_verify_expect_and_register_standalone(void)
{
	/* The exit-dump contract may only compare the immutable prefix below its
	 * barrier. This call lives in main_unix.cpp after SDL setup and before that
	 * barrier, so it can state a truthful absence if a future registration edit
	 * disappears. It does not create pml_live() or enable the measured lane. */
	static bool expected = false;
	if (expected) return;
	if (NS_EXIT_DUMP_EXPECT(ns_vm_verify_standalone_atexit) != 0)
		return;
	/* Keep retry possible if the paired registration itself fails: an expectation
	 * without its registration must stay an explicit UNMEASURED receipt, never a
	 * locally remembered success. */
	if (ns_vm_verify_register_standalone_once() == 0)
		expected = true;
}

static void ns_vm_page_census_atexit_body(void);
/* #2588: registered name; reports refused guest reads (counted as read_failures above). */
static void ns_vm_page_census_atexit(void)
{
	const uint64_t before = s_ns_diag_refused;
	ns_vm_page_census_atexit_body();
	ns_m18_diag_refusal_note("[VM-CENSUS]", before);
}
static void ns_vm_page_census_atexit_body(void)
{
	/* Print the per-access split FIRST: every refusal path below returns early, and a
	 * silently dropped VERIFY line reads as "the arm does not exist" -- the exact
	 * failure this rescue is undoing. */
	ns_vm_verify_report();
	const uint32_t sdr1 = pml_live_get_sdr1();
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	if (!htaborg) {
		fprintf(stderr, "[VM-CENSUS] INSTRUMENT: SDR1=0x%08x describes no HTAB - "
		        "nothing walked (this is a refusal, not a zero)\n", sdr1);
		return;
	}
	NsVmHtabCensus h;
	if (NsVmHtabCensusRun(sdr1, ns_vm_census_read32, NULL, 0u, &h) != 0) {
		fprintf(stderr, "[VM-CENSUS] INSTRUMENT: HTAB walk refused for SDR1=0x%08x\n", sdr1);
		return;
	}
	fprintf(stderr, "[VM-CENSUS HTAB] sdr1=0x%08x htaborg=0x%08x bytes=%u ptegs=%u "
	        "valid_ptes=%u vsid0=%u secondary=%u distinct_frames=%u min_frame=0x%08x "
	        "max_frame=0x%08x read_failures=%u\n", sdr1, h.htaborg, h.htab_bytes,
	        h.ptegs, h.valid_ptes, h.valid_ptes_v0, h.secondary_ptes,
	        h.distinct_frames_sampled, h.min_frame, h.max_frame, h.read_failures);
	/* KDP.NKInfo cells, read physically, so the census line is self-contained:
	 * +0xe94 HashTableCreateCount, +0xe98 HashTableDeleteCount. */
	const uint32_t kdp = htaborg - 0x2000u;
	const uint32_t created = ns_vm_census_cell(kdp + 0xe94u);
	const uint32_t deleted = ns_vm_census_cell(kdp + 0xe98u);
	fprintf(stderr, "[VM-CENSUS HTAB] kdp=0x%08x created=%u deleted=%u "
	        "created_minus_deleted=%d valid_ptes=%u match=%s\n", kdp, created, deleted,
	        (int)created - (int)deleted, h.valid_ptes,
	        ((int)created - (int)deleted) == (int)h.valid_ptes ? "YES" : "NO");
	NsVmFlatPageCensus f;
	const uint32_t flat_ptr = ns_vm_census_cell(kdp + 0x6b0u);
	const uint32_t entries  = ns_vm_census_cell(kdp + 0x6a8u);
	if (NsVmFlatPageCensusRun(flat_ptr, entries, htaborg, h.htab_bytes, RAMBase,
	                          ns_vm_census_read32, NULL, &f) != 0) {
		fprintf(stderr, "[VM-CENSUS FPL] INSTRUMENT: not walkable "
		        "(flat_ptr=0x%08x entries=%u) - refusal, not a zero\n", flat_ptr, entries);
		if (ns_vm_touch_bitmap)
			fprintf(stderr, "[VM-CENSUS TOUCH] NOT MEASURED: the FlatPageList refused, so "
			                "there are no non-resident rows to intersect (marks=%llu)\n",
			        ns_vm_touch_marks);
		return;
	}
	fprintf(stderr, "[VM-CENSUS FPL] flat_ptr=0x%08x entries=%u resident=%u nonresident=%u "
	        "nonres_inited=%u inhtab=%u direct=%u decoded=%u modal_delta=0x%08x/%u "
	        "nonidentity_modal=%u nid_base0=%u nid_rambase=%u read_failures=%u\n",
	        flat_ptr, f.entries, f.resident, f.nonresident, f.nonresident_inited,
	        f.inhtab, f.direct, f.decoded, f.modal_delta, f.modal_delta_count,
	        f.nonidentity_modal, f.nonidentity_base0, f.nonidentity_rambase,
	        f.read_failures);
	for (uint32_t i = 0; i < f.topk_count && i < NS_VM_FLATPAGE_TOPK; i++)
		fprintf(stderr, "[VM-CENSUS FPL] topk[%u] delta=0x%08x hits=%u\n",
		        i, f.topk_delta[i], f.topk_hits[i]);
	ns_vm_census_touch_report(flat_ptr, f.entries, f.nonresident);
	fflush(stderr);
}

extern "C" void ns_vm_page_census_arm(void)
{
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_VM_PAGE_CENSUS");
	armed = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	if (armed) {
		s_vm_page_census_dump_registered = true;
		atexit(ns_vm_page_census_atexit);
		fprintf(stderr, "[VM-CENSUS] armed (atexit): walks the live HTAB and the "
		        "NanoKernel FlatPageList, read-only, and fails closed per row\n");
		ns_vm_census_touch_arm();   /* #1151 NS_VM_PAGE_CENSUS_TOUCH, default-OFF */
	}
}

static void ns_m18_paged_read_arm(void)
{
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_PAGED_READ");
	armed = (e && *e) ? 1 : 0;
	if (armed) {
		atexit(ns_m18_paged_read_atexit);
		fprintf(stderr, "[PAGED-READ] armed: spec=%s triggers=optional-twi-trap+conditional-cpu-teardown-or-atexit "
		        "row-phase=authoritative dump_seq=emission-order-only "
		        "final-not-guaranteed=abort/_Exit/missing-CPU no-coherent-snapshot\n", e);
	}
}

/* ---- NS_JIT_INVALIDATION_PROFILE — Q4 range observer (default-OFF) ---------
 *
 * Every guest icbi sequence is coalesced until isync, then funnels through
 * powerpc_cpu::invalidate_cache_range().  Count intersections there so the
 * question "was any arena page invalidated?" is answered at the authoritative
 * request seam, before either the decode cache or AArch64 JIT consumes it.
 *
 * The same report carries a positive control: intersections with the configured
 * guest-RAM window plus the first such range.  An armed report with arena_hits=0
 * and ram_hits>0 is therefore a measured negative, not a dead instrument. */
static int s_jit_inv_profile_armed = -1;
static JitInvalidationProfile s_jit_inv_profile;

static void ns_jit_invalidation_profile_dump(void)
{
	if (s_jit_inv_profile_armed != 1) return;
	const uint64_t ram_lo = (uint64_t)RAMBase;
	const uint64_t ram_hi = ram_lo + (uint64_t)RAMSize;
	char report[512];
	s_jit_inv_profile.format_report(report, sizeof(report), ram_lo, ram_hi);
	fputs(report, stderr);
}

static void ns_jit_invalidation_profile_init_once(void)
{
	if (s_jit_inv_profile_armed >= 0) return;
	const char *e = getenv("NS_JIT_INVALIDATION_PROFILE");
	s_jit_inv_profile_armed = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	if (s_jit_inv_profile_armed) {
		atexit(ns_jit_invalidation_profile_dump);
		fprintf(stderr,
		        "[JIT-INVALIDATION-PROFILE] armed: arena=[68000000..68100000), "
		        "positive-control=guest-RAM\n");
	}
}

static inline __attribute__((always_inline)) void
ns_jit_invalidation_profile_record(uintptr start_value, uintptr end_value)
{
	if (__builtin_expect(s_jit_inv_profile_armed != 1, true)) return;
	const uint64_t ram_lo = (uint64_t)RAMBase;
	const uint64_t ram_hi = ram_lo + (uint64_t)RAMSize;
	s_jit_inv_profile.record((uint64_t)start_value, (uint64_t)end_value,
	                         ram_lo, ram_hi);
}

/* ★B8 interp-path microbench (env NS_S1_BENCH_VMACCESS). Measures the gate-OFF
 * per-access cost the T4a consult adds to vm_do_get_real_address vs the pre-T4
 * baseline (bare VMBaseDiff+EA), in the SAME run/optimizer for an apples-to-apples
 * delta. Within-noise = ★B8 satisfied (test-jit byte-identity can't see the branch).
 * Inert unless the env is set. The EA value is irrelevant at gate-OFF (the consult is
 * never entered), so identity RAM EAs suffice. */
static void s1_bench_vmaccess(void)
{
	if (!getenv("NS_S1_BENCH_VMACCESS"))
		return;
	const uint32_t base = 0x10000000;          /* RAMBase; identity hot-path EAs */
	const uint32_t mask = 0x000FFFFF;          /* 1 MB span, cheap AND-stride */
	const int N = 80000000;
	volatile uintptr sink = 0;

	uint64_t t0 = jit_profile_now();
	for (int i = 0; i < N; i++) {
		uint32_t ea = base + (((uint32_t)i * 64u) & mask);
		sink += (uintptr)(uint8 *)(VMBaseDiff + vm_wrap_address(ea));   /* pre-T4 baseline */
	}
	uint64_t t1 = jit_profile_now();
	for (int i = 0; i < N; i++) {
		uint32_t ea = base + (((uint32_t)i * 64u) & mask);
		sink += (uintptr)vm_do_get_real_address(ea);                    /* shipped (consulted, gate OFF) */
	}
	uint64_t t2 = jit_profile_now();

	double base_ns = jit_ticks_to_ns(t1 - t0) / N;
	double cons_ns = jit_ticks_to_ns(t2 - t1) / N;
	fprintf(stderr, "[S1-BENCH vmaccess] gate=%s N=%d baseline=%.4f ns/acc consulted=%.4f ns/acc "
	        "delta=%+.4f ns/acc (sink=%lu)\n", g_paged_mmu_active ? "ON" : "OFF", N,
	        base_ns, cons_ns, cons_ns - base_ns, (unsigned long)sink);
}
#endif

#if defined(SHEEPSHAVER) && defined(USE_SDL_VIDEO) && defined(USE_SDL3)
extern "C" void video_pump_host_events(void);   /* shared/SDL/video_sdl3.cpp (#428) */
extern "C" int8_t g_video_host_pump_active;     /* shared/SDL/video_sdl3.cpp */
#endif

#ifdef SHEEPSHAVER
static_assert(SPCFLAG_CPU_STATE_SNAPSHOT == (1u << 10), "native snapshot wake bit");
static ns_cpu_snapshot::Mailbox s_cpu_state_snapshot;
extern "C" int ns_cpu_state_snapshot_enabled(void)
{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
    static const bool armed = ns_cpu_snapshot::enabled(getenv("NS_M18_2337_CPU_SNAPSHOT"));
    return armed;
#else
    return 0;
#endif
}
extern "C" int ns_request_cpu_state_snapshot(void);
static bool ns_cpu_state_snapshot_now(uint64_t *ns)
{
    struct timespec t = {};
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0) return false;
    *ns = uint64_t(t.tv_sec) * 1000000000ULL + uint64_t(t.tv_nsec);
    return true;
}
static ns_cpu_snapshot::TickView ns_cpu_state_ticks(uint64_t base)
{
    ns_cpu_snapshot::TickView v = {};
#if defined(__APPLE__) && defined(__MACH__)
    // Checked host copies of two named views; never a guest load, MMIO call,
    // or assertion that the current PPC/68k translation serves either view.
    mach_vm_size_t copied = 0;
    v.first_ok = mach_vm_read_overwrite(mach_task_self(), base + 0x16a, 4,
        (mach_vm_address_t)(uintptr_t)&v.first, &copied) == KERN_SUCCESS && copied == 4;
    copied = 0;
    v.second_ok = mach_vm_read_overwrite(mach_task_self(), base + 0x16a, 4,
        (mach_vm_address_t)(uintptr_t)&v.second, &copied) == KERN_SUCCESS && copied == 4;
    v.first = __builtin_bswap32(v.first);
    v.second = __builtin_bswap32(v.second);
#else
    (void)base;
#endif
    return v;
}
static void ns_cpu_state_snapshot_poll(const powerpc_registers *r, void *cpu, int depth)
{
    if (!s_cpu_state_snapshot.claim()) return;
    ns_cpu_snapshot::Value &v = s_cpu_state_snapshot.writer_value();
    v.cpu = (uint64_t)(uintptr_t)cpu; v.depth = depth;
    v.clock_ok = ns_cpu_state_snapshot_now(&v.ns);
    v.pc = r->pc; v.msr = r->msr; v.srr0 = r->srr0; v.srr1 = r->srr1;
    v.dar = r->dar; v.dsisr = r->dsisr; v.lr = r->lr; v.ctr = r->ctr;
    for (unsigned i = 0; i < 32; ++i) v.gpr[i] = r->gpr[i];
    v.shadow = ns_m18_vm_shadow_active_flag != 0;
    v.primary_ticks = ns_cpu_state_ticks(NATMEM_OFFSET);
    v.emulator_ticks = ns_cpu_state_ticks(ns_m18_natmem_emu_base);
    s_cpu_state_snapshot.complete();
}
extern "C" void ns_cpu_state_snapshot_json(char *buf, int size)
{
    ns_m18_exit_exception_cpu_snapshot_request();
    if (!ns_cpu_state_snapshot_enabled()) {
        snprintf(buf, size, "{\"status\":\"DISABLED\"}"); return;
    }
    uint64_t start = 0;
    if (!ns_cpu_state_snapshot_now(&start)) {
        snprintf(buf, size, "{\"status\":\"UNAVAILABLE\",\"reason\":\"clock-failed\"}"); return;
    }
    const uint64_t request = s_cpu_state_snapshot.request();
    if (!request) {
        snprintf(buf, size, "{\"status\":\"UNAVAILABLE\",\"reason\":\"busy\"}"); return;
    }
    const char *failure = "timeout";
    ns_cpu_snapshot::Value v = {};
    bool received = false;
    if (!ns_request_cpu_state_snapshot()) failure = "cpu-not-initialized";
    else for (;;) {
        uint64_t now = 0;
        if (!ns_cpu_state_snapshot_now(&now) || now < start) { failure = "clock-failed"; break; }
        if (now - start >= 250000000ULL) break;
        if (s_cpu_state_snapshot.take(v)) { received = true; break; }
        struct timespec pause = {0, 1000000}; nanosleep(&pause, NULL);
    }
    if (!received) {
        s_cpu_state_snapshot.cancel();
        snprintf(buf, size, "{\"status\":\"UNAVAILABLE\",\"reason\":\"%s\",\"request\":%llu,\"bound_ms\":250,\"no_live_fallback\":true}",
                 failure, (unsigned long long)request); return;
    }
    if (!v.clock_ok || v.ns < start || v.ns - start >= 250000000ULL) {
        snprintf(buf, size, "{\"status\":\"UNAVAILABLE\",\"reason\":\"cpu-capture-clock-or-bound\",\"request\":%llu,\"no_live_fallback\":true}",
                 (unsigned long long)request); return;
    }
    // Format a reader-local copy. A new request cannot change this response.
    int n = snprintf(buf, size,
        "{\"status\":\"CAPTURED\",\"request\":%llu,\"cpu\":\"%llx\",\"depth\":%d,\"ns\":%llu,\"clock_ok\":%s,\"shadow\":%s,"
        "\"scope\":\"CPU-owned special-flag boundary; next PC, not sampled native instruction; raw Tick views, not MMU ownership\","
        "\"pc\":\"%08x\",\"msr\":\"%08x\",\"srr0\":\"%08x\",\"srr1\":\"%08x\",\"dar\":\"%08x\",\"dsisr\":\"%08x\",\"lr\":\"%08x\",\"ctr\":\"%08x\",\"gpr\":[",
        (unsigned long long)v.request, (unsigned long long)v.cpu, v.depth,
        (unsigned long long)v.ns, v.clock_ok ? "true" : "false", v.shadow ? "true" : "false",
        v.pc, v.msr, v.srr0, v.srr1, v.dar, v.dsisr, v.lr, v.ctr);
    for (unsigned i = 0; i < 32 && n >= 0 && n < size; ++i)
        n += snprintf(buf + n, size - n, "%s\"%08x\"", i ? "," : "", v.gpr[i]);
    const ns_cpu_snapshot::TickView views[] = {v.primary_ticks, v.emulator_ticks};
    const char *names[] = {"primary_ticks", "emulator_ticks"};
    if (n >= 0 && n < size) n += snprintf(buf + n, size - n, "]");
    for (unsigned i = 0; i < 2 && n >= 0 && n < size; ++i) {
        const ns_cpu_snapshot::TickView &t = views[i];
        n += snprintf(buf + n, size - n, ",\"%s\":{\"first\":\"%08x\",\"second\":\"%08x\",\"first_ok\":%s,\"second_ok\":%s,\"consistent\":%s}",
            names[i], t.first, t.second, t.first_ok ? "true" : "false", t.second_ok ? "true" : "false",
            t.first_ok && t.second_ok && t.first == t.second ? "true" : "false");
    }
    if (n >= 0 && n < size) n += snprintf(buf + n, size - n, "}");
    if (n < 0 || n >= size)
        snprintf(buf, size, "{\"status\":\"UNAVAILABLE\",\"reason\":\"response-too-small\"}");
}
#endif

#ifdef SHEEPSHAVER
static inline bool wp3_line_exact_interpreter()
{
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	return !jit_runtime_enabled();
#else
	return true;
#endif
}

bool powerpc_cpu::wp3_line_exact_irq_boundary() const
{
	return execute_depth == 1 && wp3_line_exact_interpreter();
}

// Publish only after both architectural registers have committed. Keep a
// competing TRIGGER in the word: only the normal poll may acknowledge it.
//
// #3258 (from the #3225 review): this sets HANDLE directly, so the edge never
// passes check_spcflags' TRIGGER-gated observers. That bypass is deliberate.
// Each of the three is diagnostic and writes no guest state:
//  - ns_ui_auth_service (NS_UI_AUTH=1): a time-strided ($AF0/ROM) sampler and
//    exit-snapshot publisher. It is an extra service point for the JIT arena,
//    whose inline hits skip the C dispatcher. The forced interpreter calls
//    ns_ui_auth_observe per instruction in the armed arena band. Outside it,
//    the 60 Hz tick still posts TRIGGER while an interrupt is pending.
//  - the NS_M18_ASYNC_DELIVERY_CAPTURE PROMOTION row: this edge has no
//    TRIGGER->HANDLE promotion, so none is recorded; its ARBITRATION row at
//    the consuming poll still is.
//  - the #2975 NS_EXEC_DEPTH_RECEIPT trigger_polls counts: they count polls
//    that saw the host wake, which this edge is not.
// At depth 1 the interpreter uses wp3_line_exact_irq_boundary. The JIT
// lane still posts TRIGGER in represent_msr_irq and reaches the observers.
// Does NOT establish: that those three readings are unchanged on an
// NS_USE_JIT=0 run. trigger_polls drops by the exact-edge count there, and a
// PROMOTION-before-ARBITRATION pairing cannot be assumed for these
// deliveries. Plain terms: the forced interpreter's diagnostic counters see
// fewer host wakes, while the guest sees the same delivery.
void powerpc_cpu::present_exact_msr_irq()
{
	wp3_exact_msr_poll_pending = true;
	spcflags().set(SPCFLAG_CPU_HANDLE_INTERRUPT);
	ns_wp3_line_witness::line_post("msr-handle", execute_depth);
}

// --- #323: Experimental MPC7400 Thermal Assist Unit (TAU), default OFF ---
// References: MPC7400 RISC Microprocessor User's Manual (MPC7400UM):
//   - Section 2.1.5.4 (Tables 2-12..2-14): THRM1 (SPR 1020), THRM2 (SPR 1021),
//     THRM3 (SPR 1022) bit definitions (TIN, TIV, THRESHOLD, TID, TIE, V, SITV, E).
//   - Section 4.5.16: Thermal Management Interrupt (vector 0x01700, IP prefix).
//   - Section 10.5.1-10.5.2: TAU operation, SITV settling interval, and TIV/TIN
//     latching/clearing on mtspr THRMn / mtspr THRM3.
static inline uint64 tau_now_tb_ticks(void)
{
	if (VirtClockReady(&g_virt_clock))
		return VirtClockRawTB(&g_virt_clock);
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	const uint64 ns = (uint64)ts.tv_sec * 1000000000ull + (uint64)ts.tv_nsec;
	const uint64 tb_hz = (TimebaseSpeed > 0) ? (uint64)TimebaseSpeed : 25000000ull;
	return (uint64)(((unsigned __int128)ns * tb_hz) / 1000000000ull);
}

static inline uint64 tau_interval_tb_ticks(uint32 thrm3)
{
	const uint32 sitv = (thrm3 & powerpc_registers::TAU_THRM3_SITV_MASK) >>
	                    powerpc_registers::TAU_THRM3_SITV_SHIFT;
	if (sitv == 0u)
		return 0ull;
	// MPC7400UM Section 10.5.1/10.5.2: SITV counts processor clock cycles;
	// convert to guest timebase ticks (ceiling so any nonzero SITV >= 1 TB tick).
	const uint64 tb_hz = VirtClockReady(&g_virt_clock)
		? (uint64)g_virt_clock.tb_freq_hz
		: (TimebaseSpeed > 0 ? (uint64)TimebaseSpeed : 25000000ull);
	const uint64 cpu_hz = (CPUClockSpeed > 0) ? (uint64)CPUClockSpeed : (tb_hz * 36ull);
	return ((uint64)sitv * tb_hz + cpu_hz - 1ull) / cpu_hz;
}

static inline bool tau_compare_temp(uint32 thrm_val, uint8 temp_c)
{
	const uint32 threshold = (thrm_val & powerpc_registers::TAU_THRM_THRESH_MASK) >>
	                         powerpc_registers::TAU_THRM_THRESH_SHIFT;
	// MPC7400UM Section 2.1.5.4 & 10.5.1:
	//   TID == 0: TIN set when sensor output > threshold
	//   TID == 1: TIN set when sensor output < threshold
	if (thrm_val & powerpc_registers::TAU_THRM_TID)
		return (uint32)temp_c < threshold;
	return (uint32)temp_c > threshold;
}

void powerpc_cpu::tau_reset()
{
	regs().thrm1 = 0;
	regs().thrm2 = 0;
	regs().thrm3 = 0;
	regs().tau_pad0 = 0;
	regs().tau_sample_start_tb[0] = 0;
	regs().tau_sample_start_tb[1] = 0;
	regs().tau_sample_armed[0] = 0;
	regs().tau_sample_armed[1] = 0;
	regs().tau_irq_pending = 0;
	memset(regs().tau_pad1, 0, sizeof(regs().tau_pad1));
}

void powerpc_cpu::tau_update()
{
	const MachineConfig &cfg = CurrentMachineConfig();
	if (!cfg.experimental_tau)
		return;
	const uint32 thrm3 = regs().thrm3;
	if ((thrm3 & powerpc_registers::TAU_THRM3_E) == 0u) {
		regs().thrm1 &= ~(powerpc_registers::TAU_THRM_TIN | powerpc_registers::TAU_THRM_TIV);
		regs().thrm2 &= ~(powerpc_registers::TAU_THRM_TIN | powerpc_registers::TAU_THRM_TIV);
		regs().tau_sample_armed[0] = 0;
		regs().tau_sample_armed[1] = 0;
		regs().tau_irq_pending = 0;
		return;
	}
	const bool any_armed = (regs().tau_sample_armed[0] != 0u) || (regs().tau_sample_armed[1] != 0u);
	if (any_armed) {
		const uint64 now_tb = tau_now_tb_ticks();
		const uint64 interval_tb = tau_interval_tb_ticks(thrm3);
		const uint8 temp_c = cfg.experimental_tau_temp_c;
		uint32 *ch[2] = { &regs().thrm1, &regs().thrm2 };
		for (int i = 0; i < 2; i++) {
			if ((*ch[i] & powerpc_registers::TAU_THRM_V) == 0u) {
				*ch[i] &= ~(powerpc_registers::TAU_THRM_TIN | powerpc_registers::TAU_THRM_TIV);
				regs().tau_sample_armed[i] = 0;
				continue;
			}
			if (regs().tau_sample_armed[i] &&
			    (uint64)(now_tb - regs().tau_sample_start_tb[i]) >= interval_tb) {
				regs().tau_sample_armed[i] = 0;
				*ch[i] |= powerpc_registers::TAU_THRM_TIV;
				if (tau_compare_temp(*ch[i], temp_c))
					*ch[i] |= powerpc_registers::TAU_THRM_TIN;
				else
					*ch[i] &= ~powerpc_registers::TAU_THRM_TIN;
			}
		}
	}
	const uint32 irq_bits = powerpc_registers::TAU_THRM_V |
	                        powerpc_registers::TAU_THRM_TIE |
	                        powerpc_registers::TAU_THRM_TIV |
	                        powerpc_registers::TAU_THRM_TIN;
	const bool irq_now = ((regs().thrm1 & irq_bits) == irq_bits) ||
	                     ((regs().thrm2 & irq_bits) == irq_bits);
	const bool was_pending = (regs().tau_irq_pending != 0u);
	regs().tau_irq_pending = irq_now ? 1u : 0u;
	if (irq_now && !was_pending &&
	    MachineProfileIsNewWorld() &&
	    execute_depth == 1 &&
	    (regs().msr & 0x8000u) != 0u) {
		spcflags().set(SPCFLAG_CPU_HANDLE_INTERRUPT);
	}
}

uint32 powerpc_cpu::tau_read_thrm(int idx)
{
	tau_update();
	return (idx == 0) ? regs().thrm1 : regs().thrm2;
}

void powerpc_cpu::tau_write_thrm(int idx, uint32 val)
{
	// MPC7400UM Section 10.5.2: mtspr THRMn clears TIV (and TIN) for THRMn
	// and restarts sampling if THRM3[E] and THRMn[V] are both set.
	uint32 &reg = (idx == 0) ? regs().thrm1 : regs().thrm2;
	const uint32 written = val & powerpc_registers::TAU_THRM_RW_MASK;
	reg = written;
	if ((regs().thrm3 & powerpc_registers::TAU_THRM3_E) != 0u &&
	    (written & powerpc_registers::TAU_THRM_V) != 0u) {
		regs().tau_sample_start_tb[idx] = tau_now_tb_ticks();
		regs().tau_sample_armed[idx] = 1u;
	} else {
		regs().tau_sample_armed[idx] = 0u;
	}
	const uint32 irq_bits = powerpc_registers::TAU_THRM_V |
	                        powerpc_registers::TAU_THRM_TIE |
	                        powerpc_registers::TAU_THRM_TIV |
	                        powerpc_registers::TAU_THRM_TIN;
	regs().tau_irq_pending = (((regs().thrm1 & irq_bits) == irq_bits) ||
	                          ((regs().thrm2 & irq_bits) == irq_bits)) ? 1u : 0u;
}

void powerpc_cpu::tau_write_thrm3(uint32 val)
{
	// MPC7400UM Section 10.5.2: mtspr THRM3 clears TIV (and TIN) of BOTH
	// THRM1 and THRM2 and restarts comparison for valid channels if E == 1.
	const uint32 written = val & powerpc_registers::TAU_THRM3_RW_MASK;
	regs().thrm3 = written;
	regs().thrm1 &= ~(powerpc_registers::TAU_THRM_TIN | powerpc_registers::TAU_THRM_TIV);
	regs().thrm2 &= ~(powerpc_registers::TAU_THRM_TIN | powerpc_registers::TAU_THRM_TIV);
	regs().tau_irq_pending = 0u;
	if ((written & powerpc_registers::TAU_THRM3_E) != 0u) {
		const bool v1 = (regs().thrm1 & powerpc_registers::TAU_THRM_V) != 0u;
		const bool v2 = (regs().thrm2 & powerpc_registers::TAU_THRM_V) != 0u;
		if (v1 || v2) {
			const uint64 now_tb = tau_now_tb_ticks();
			if (v1) {
				regs().tau_sample_start_tb[0] = now_tb;
				regs().tau_sample_armed[0] = 1u;
			} else {
				regs().tau_sample_armed[0] = 0u;
			}
			if (v2) {
				regs().tau_sample_start_tb[1] = now_tb;
				regs().tau_sample_armed[1] = 1u;
			} else {
				regs().tau_sample_armed[1] = 0u;
			}
			return;
		}
	}
	regs().tau_sample_armed[0] = 0u;
	regs().tau_sample_armed[1] = 0u;
}

bool powerpc_cpu::tau_async_pending()
{
	if (!CurrentMachineConfig().experimental_tau)
		return false;
	tau_update();
	return regs().tau_irq_pending != 0u;
}

void powerpc_cpu::deliver_thermal_interrupt()
{
	// MPC7400UM Section 4.5.16: Thermal Management Interrupt enters vector 0x01700
	// (or 0xFFF01700 when MSR[IP]=1) with SRR0 = next instruction PC, SRR1 = masked
	// MSR, and handler MSR = interrupted MSR & ~EXC_MSR_CLEAR_MASK (LE <- ILE).
	ExcEntryTable table = {};
	table.interrupt_entry = ((regs().msr & 0x40u) ? 0xFFF00000u : 0x00000000u) + 0x01700u;
	const ExcTransition t = ExcEnter(pc(), regs().msr, EXC_DECREMENTER, &table);
	NS_EXC_RING_HINT(0x1700u);
	apply_exception_entry(ExcEntryPlan(t), "HOST_THERMAL", "tau_0x1700");
}
#endif

/* Fast-path guard before calling check_spcflags(): SPCFLAG_JIT_EXEC_RETURN stays
 * set on almost every C dispatch, so !spcflags().empty() is almost always true
 * even when no actionable flag or diagnostic hook is armed.  When only
 * JIT_EXEC_RETURN (or 0) is present and none of the three default-off hooks
 * (s_exec_depth_receipt, s_async_delivery_capture, NS_HOST_PUMP_HZ after its
 * first-call init) is active, check_spcflags() is a guaranteed no-op returning
 * true; skipping it avoids the out-of-line call, four load-acquire barriers, ten
 * relaxed loads, and the cross-TU video_pump_host_events() call on ~200M C
 * dispatches per install.  Any actionable bit returns true so the caller invokes
 * check_spcflags() directly with its exact acquire ordering. */
inline bool powerpc_cpu::spcflags_needs_check() const
{
	const uint32 flags = spcflags().get();
	return !((flags & ~(uint32)SPCFLAG_JIT_EXEC_RETURN) == 0 &&
#ifdef SHEEPSHAVER
	         !regs().tau_needs_poll(regs().msr, execute_depth) &&
#endif
	         s_exec_depth_receipt <= 0
#if defined(SHEEPSHAVER) && defined(USE_SDL_VIDEO) && defined(USE_SDL3)
	         && g_video_host_pump_active == 0
#endif
	         );
}

#ifdef SHEEPSHAVER
static powerpc_cpu::bank_turn_hook_t s_bank_turn_hook = NULL;   /* #334: see swap_register_bank */
#endif

bool powerpc_cpu::check_spcflags()
{
	ScopedHostFpRoundingGuard fp_round_guard(*this);
	if (__builtin_expect(s_exec_depth_receipt > 0, 0)) {   /* #2975 receipt, default off */
		const bool nested = execute_depth > 1;
		++s_xd_polls; s_xd_polls_nested += nested;
		if (spcflags().test(SPCFLAG_CPU_TRIGGER_INTERRUPT)) {
			++s_xd_trigger_polls; s_xd_trigger_polls_nested += nested;
		}
	}
#ifdef SHEEPSHAVER
    /* Copy before servicing interrupt/timer flags at this boundary. Native
     * entry returns materialize RSTATE before check_spcflags; unserviced code
     * (including a stuck native intra-block loop) must time out, not look idle.
     * This host-only wake can change scheduling and is not timing-neutral. */
    if (spcflags().test_acquire(SPCFLAG_CPU_STATE_SNAPSHOT)) {
        spcflags().clear(SPCFLAG_CPU_STATE_SNAPSHOT);
        ns_cpu_state_snapshot_poll(regs_ptr(), this, execute_depth);
    }
    /* #2927 C4 stage 3b: UI-AUTH's CPU-side service point (ns_ui_auth_service), at every
     * interrupt trigger: the tick thread raises it at 60 Hz while an interrupt is pending, and
     * every jump-cache probe and C dispatch reaches check_spcflags for it.  Gated on the trigger
     * bit, not on every call: check_spcflags runs on almost every C dispatch (JIT_EXEC_RETURN is
     * never cleared), and an ungated clock read there cost ~50G host instructions to READY under
     * NS_UI_AUTH=1 (MEASURED, stage 3b PR, ARENA=0 arm).  Read-only for the guest.  No spcflag
     * is raised for it (a request bit from an earlier candidate was removed; see ns_ui_auth_service). */
    if (spcflags().test(SPCFLAG_CPU_TRIGGER_INTERRUPT)) {
        ns_ui_auth_service(regs_ptr(), (uint32_t)pc());
        /* #3537: service live RPC UI-snapshot mailbox safely on the CPU thread.
         * Gated on trigger interrupt + execute_depth <= 1 + live data translation so idle
         * cost is zero and guest walks never run when MMU data translation is off. */
        if (execute_depth <= 1 && ns_ui_snapshot_mailbox_pending() &&
            (!g_paged_mmu_active || pml_live_data_translation_on())) {
            // Enter XLATE HLE scope for the guest's current MSR[DR] so ui_read_span() and
            // guest_ptr_ok() resolve logical >= RAMSize pointers rather than falling back flat.
            const uint32_t xl_scope = ns_xlate_hle_scope_enter((uint32_t)regs().msr);
            ns_ui_snapshot_mailbox_service();
            ns_xlate_hle_scope_leave(xl_scope);
        }
        /* Layer 1 host VM suspend: park at the depth-1 safe point without touching JIT/ROM. */
        if (__builtin_expect(ns_vm_sleep_is_requested(), 0) && execute_depth <= 1 &&
            !spcflags().test(SPCFLAG_CPU_TERMINAL_UNWIND)) {
            ns_vm_sleep_cpu_park_if_requested();
        }
    }
    if (execute_depth <= 1 &&
        __builtin_expect(s_cpu_pace_jit_flush_pending.load(std::memory_order_relaxed), 0)) {
        if (s_cpu_pace_jit_flush_pending.exchange(false, std::memory_order_acq_rel)) {
            invalidate_cache();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
            ppc_jit_aarch64_flush();
#endif
        }
    }
    if (spcflags().test(SPCFLAG_CPU_PACE)) {
        spcflags().clear(SPCFLAG_CPU_PACE);
        const bool term_unwind = spcflags().test(SPCFLAG_CPU_TERMINAL_UNWIND);
        const bool vm_sleep_req = ns_vm_sleep_is_requested();
        const bool allow_sleep = (execute_depth <= 1) && !term_unwind && !vm_sleep_req;
        ns_cpu_pace_service_boundary(allow_sleep, term_unwind, vm_sleep_req);
    }

	/* #1981 NS_GUEST_CLOCK=cpu: a host thread asked for a clock checkpoint.  The paced clock
	 * has one writer, this thread, so crediting its CPU time happens here, at the first
	 * block boundary after the request (every lane reaches this function when any spcflag
	 * is set; the JIT's entry poll returns for this bit only when armed).  First, ahead of
	 * the virtual tick below, so a tick body that reads the clock sees the fresh credit; and
	 * ahead of the observe-only NS_M18_ASYNC_DELIVERY_CAPTURE region.  It writes no guest
	 * state: it moves the value later clock reads return.  Unarmed, the bit is never set. */
	if (spcflags().test(SPCFLAG_CPU_CLOCK_CHECKPOINT)) {
		spcflags().clear(SPCFLAG_CPU_CLOCK_CHECKPOINT);
		ns_guest_clock_cpu_checkpoint();
	}
	/* #2967: wake-only bit; the dispatcher consumes the flush latches itself.  Cleared only
	 * when no latch is pending (ns_jit_flush_latch.h): a latch this boundary cannot consume
	 * (S1a below execute depth 1, the XLATE alias re-check at IR=0) keeps it set, so the
	 * stage-1 not-taken exits keep returning here instead of running a block translated
	 * before the flush.  Bound: until the consuming boundary; meanwhile those exits cost a
	 * C round trip each.  Plain terms: the "flush me" signal stays up until the flush ran. */
	if (spcflags().test_acquire(SPCFLAG_JIT_FLUSH_REQUEST)) {
		++s_jit_flush_wake_seen;
		/* Order matters (lost-wake race): a request may come from another thread (the
		 * MMIO-registry hook) between our test and our clear.  So clear FIRST, then fence,
		 * then re-read the latches and re-raise if any is pending.  A request that lands
		 * before the clear has stored its latch before its raise (release), so the
		 * re-check sees it; one that lands after the clear leaves its own raise standing.
		 * Without a JIT lane (NS_USE_JIT=0) nothing consumes the XLATE latches and nothing
		 * tests the bit, so it is never kept there (else it would stay set for the run and
		 * every interpreted block would pay this call). */
		spcflags().clear(SPCFLAG_JIT_FLUSH_REQUEST);
		std::atomic_thread_fence(std::memory_order_seq_cst);
		const bool jit_lane = s_jit_flush_test_jit_lane >= 0 ? s_jit_flush_test_jit_lane != 0
		                                                     : jit_runtime_enabled();
		if (jit_lane && ns_jit_flush_latch_pending() != 0) {
			spcflags().set(SPCFLAG_JIT_FLUSH_REQUEST);
			++s_jit_flush_wake_kept;
		}
	}
	/* #1950 NS_VIRT_TICK=icount: the CPU thread's 60 Hz tick.  Only the CPU thread sets this
	 * bit, at the unit that reached the deadline, so THIS poll is the first boundary after
	 * that unit on every run of the same guest path.  The tick body (Unix/main_unix.cpp
	 * tick60_* pieces) raises the interrupt the host thread used to raise; its
	 * TriggerInterrupt sets TRIGGER, which the arm below promotes to HANDLE exactly as it
	 * does for an asynchronous host kick (raise now, deliver at a later poll).  Placed
	 * first, ahead of the NS_M18_ASYNC_DELIVERY_CAPTURE hook, because that hook's region is
	 * contractually observe-only (test_post_makeready_join_source.py forbids spcflags().set
	 * and guest writes in it); this block is behaviour.  Catch-up is one deadline per poll.
	 * Unarmed, the bit is never set. */
	if (spcflags().test(SPCFLAG_CPU_VIRT_TICK)) {
		spcflags().clear(SPCFLAG_CPU_VIRT_TICK);
		if (__builtin_expect(s_bank_turn_hook != NULL, 0))
			s_bank_turn_hook(this);   /* #334: the deadline ends a turn (harness only) */
		else if (ns_virt_tick_cpu_poll((uint32_t)pc(), regs().gpr))
			spcflags().set(SPCFLAG_CPU_VIRT_TICK);
	}
	/* #1999/#2000 NS_VIRT_EVENTS=cpu: host threads queued guest-visible writes (interrupt
	 * flags with their 0x3f00/IRP/PIC side effects, Ticks, Time, the tick's PIC pieces) and/or
	 * asked for scheduler service.  Applied HERE, on the CPU thread, so each write lands
	 * between two guest instructions of this thread instead of at an arbitrary point of a
	 * host thread's timeline.  After the virtual tick (a tick body's own SetInterruptFlag is
	 * CPU-direct and does not go through the ring) and BEFORE the HANDLE arm and the
	 * TRIGGER->HANDLE promotion below: an applied SetInterruptFlag raises its kick, and the
	 * interrupt it made pending must be visible to this very poll's delivery decision, as it
	 * was when the host thread wrote before kicking.  The flag is cleared before the drain,
	 * so a push racing the drain re-raises it (ns_ve_ring contract).  acquire: the bit is the
	 * wake edge for ring payload.  Unarmed, the bit is never set. */
	if (spcflags().test_acquire(SPCFLAG_CPU_VIRT_EVENTS)) {
		spcflags().clear(SPCFLAG_CPU_VIRT_EVENTS);
		ns_virt_events_cpu_poll((uint32_t)pc(), regs().gpr);
	}
#endif
	/* #428: optionally harvest Cocoa's event queue from the MAIN thread. On macOS only the
	 * main thread may do that, and here the main thread IS this emulation thread --
	 * it never returns to a run loop, so nothing pumped Cocoa at all once the legacy
	 * SIGUSR2 handler (which did exactly this) was retired on the fidelity profile.
	 * Measured consequence: host input arrived ~3ms stale with >100ms outliers even
	 * though our own dequeue was healthy (98.8% of polls within 2ms).
	 *
	 * Sited here because check_spcflags() is THE periodic emulation-thread point.
	 * #1148 then proved the former default 1000 Hz pump changes NewWorld boot scheduling:
	 * an exact VNC-to-SDL presentation A/B parked before Window Manager only with the
	 * pump active. The callee therefore defaults off; NS_HOST_PUMP_HZ=N>0 opts into
	 * the input-latency experiment and self-rate-limits on the host clock. */
#if defined(SHEEPSHAVER) && defined(USE_SDL_VIDEO) && defined(USE_SDL3)
	video_pump_host_events();
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (spcflags().test(SPCFLAG_CPU_PROFILE_PHASE)) {
		spcflags().clear(SPCFLAG_CPU_PROFILE_PHASE);
		ppc_jit_aarch64_profile_phase_apply_pending();
	}
#endif
#ifdef SHEEPSHAVER
	if (spcflags().test_acquire(SPCFLAG_CPU_SFX_CAPSULE)) {
		spcflags().clear(SPCFLAG_CPU_SFX_CAPSULE);
		SheepSfxCapsuleApplyPending(regs());
	}
#endif
	/* #2975: terminal unwind (host quit, Cuda POWERDOWN/RESET) ends only the outermost
	 * execute().  Deeper, the nested routine (an EmulOp's Execute68k / CallMacOS) must run to
	 * its own EXEC_RETURN, so the request is parked and execute() re-raises it at its depth
	 * decrement when depth returns to 1 (s_terminal_unwind_parked).  Clearing before parking
	 * is race-free: a request landing between the test and the clear coalesces with this one
	 * (same intent); one landing after it raises the bit again.  Before EXEC_RETURN, so a
	 * depth-1 poll that sees both still returns once.  Plain terms: finish the callback,
	 * then quit. */
	if (spcflags().test(SPCFLAG_CPU_TERMINAL_UNWIND)) {
		spcflags().clear(SPCFLAG_CPU_TERMINAL_UNWIND);
		if (execute_depth <= 1) {
			s_terminal_unwind_parked = false;
			++s_terminal_unwind_honoured_n;
			return false;
		}
		/* #2975 review M1: a FURTHER request while one is already parked ends this nested
		 * level now (return false, park kept).  Why: a nested routine that never returns (it
		 * spins waiting for something that will not come) would otherwise park every later
		 * stop as well, leaving only the launcher's KILL, which loses PRAM written since the
		 * last periodic save.  On main the first request already ended the level; here the
		 * first one waits and each later one ends one more level, and the re-raise at the
		 * 2 -> 1 decrement still hands the parked request to the outermost loop.  Cost, said
		 * plainly: the level ended this way returns exactly as on main (its routine cut short,
		 * the EmulOp caller sees half-finished registers and an r1 restored by arithmetic).
		 * That is accepted because it takes an explicit second stop from the user, a harness
		 * or a fatal path, and the alternative is KILL.  Not established: that the caller of
		 * the truncated routine then reaches depth 1 without faulting (main had the same
		 * exposure on the FIRST request).  A request racing the clear above coalesces with
		 * this one and ends no extra level. */
		if (s_terminal_unwind_parked) {
			++s_terminal_unwind_escalated_n;
			ns_terminal_unwind_note(execute_depth, true);
			return false;
		}
		s_terminal_unwind_parked = true;
		++s_terminal_unwind_parked_n;
		ns_terminal_unwind_note(execute_depth, false);
	}
	if (spcflags().test(SPCFLAG_CPU_EXEC_RETURN)) {
		spcflags().clear(SPCFLAG_CPU_EXEC_RETURN);
		return false;
	}
#ifdef SHEEPSHAVER
	if (__builtin_expect(CurrentMachineConfig().experimental_tau, 0)) {
		tau_update();
		if (MachineProfileIsNewWorld() &&
		    regs().tau_irq_pending &&
		    execute_depth == 1 &&
		    (regs().msr & 0x8000u) != 0u &&
		    !spcflags().test(SPCFLAG_CPU_HANDLE_INTERRUPT) &&
		    !spcflags().test(SPCFLAG_CPU_TRIGGER_INTERRUPT)) {
			spcflags().set(SPCFLAG_CPU_HANDLE_INTERRUPT);
		}
	}
	if (spcflags().test(SPCFLAG_CPU_HANDLE_INTERRUPT)) {
		/* #1938 Stage A (NS_DETLOG, default off): this is the CONSUMING poll -- the one
		 * point where a pending interrupt meets a guest instruction boundary.  Host threads
		 * decide when TRIGGER is set; this record shows at which boundary the CPU took it,
		 * which is the first thing expected to differ between two quiet runs.  Recorded
		 * before any delivery decision, so it says "pending here", not "delivered here".
		 * A HANDLE re-armed by the DEFER_NATIVE arm below is recorded again at each poll. */
		if (__builtin_expect(ns_detlog_armed(), 0)) {
			uint64_t ord[NS_DETLOG_NORD];
			ns_detlog_read_cpu_ordinals(ord);
			const uint32_t pend = (VirtClockDECPending(&g_virt_clock) ? 1u : 0u) |
			                      (SheepExcExtPending() ? 2u : 0u) |
			                      (SheepExcHostIrqPending() ? 4u : 0u);
			ns_detlog_cpu(NS_DETLOG_K_IRQ_POLL, (uint32_t)pc(),
			              ((uint64_t)InterruptFlags << 32) | (uint64_t)spcflags().get(),
			              pend, ns_detlog_reghash(regs().gpr), ord);
		}
		const uint32_t async_pc_before = (uint32_t)pc();
		spcflags().clear(SPCFLAG_CPU_HANDLE_INTERRUPT);
		/* M3a Task 4: real DEC exception delivery (newworld profile ONLY —
		 * the gate sits BEFORE any new side effect; paravirtual takes the legacy
		 * path below byte-identically). The hook consumes only the VirtClock DEC
		 * latch (rev 2 M3: InterruptFlags/VIA stays with HandleInterrupt until
		 * M3b's PIC). Delivered: live regs mutated in place; return true — the
		 * dispatcher re-derives the next block from pc(); never fall through to
		 * HandleInterrupt in the same call (rev 2 F3). Not pending, or deferred
		 * (EE off / execute_depth > 1, latch left SET): the hook returns false
		 * and we fall through to the legacy path exactly as before. The HANDLE
		 * flag is cleared exactly once above, common to both paths. */
		if (MachineProfileIsNewWorld()) {
			/* #317 s422 fork-picker (NS_M18_SPCFLAG_CTX_LOG, default-OFF): log the
			 * live 68k PC (gpr 24) + PPC pc at every newworld HANDLE-arm entry, so we
			 * can see whether interrupt delivery EVER runs while the boot-screen park
			 * (r24=0x50004d6x) owns the CPU, vs only native/other contexts. */
			{
				static int s_ctxlog = -1, s_park = 0, s_other = 0;
				if (__builtin_expect(s_ctxlog < 0, false)) {
					const char *e = getenv("NS_M18_SPCFLAG_CTX_LOG");
					s_ctxlog = (e && *e && *e != '0') ? 1 : 0;
				}
				if (s_ctxlog) {
					const uint32 r24 = (uint32)gpr(24);
					if ((r24 & 0xffffff00u) == 0x50004d00u) {
						/* park-context delivery: log EVERY one + the pending EXT / host-IRQ
						 * state, so we know whether an EXT (the VBL) is pending when the
						 * park breaks (fork b: nothing pending) vs pending-but-not-delivered
						 * (fork c: cr2 lands wrong). */
						if (s_park++ < 40)
							fprintf(stderr, "[SPCFLAG-CTX] PARK delivery #%d: pc=%08x r24=%08x "
							        "ExtPending=%d HostIrqPending=%d\n",
							        s_park, (uint32)pc(), r24,
							        SheepExcExtPending(), SheepExcHostIrqPending());
					} else if (s_other++ % 2000 == 0) {
						/* sparse non-park sample so the atexit total is visible */
						fprintf(stderr, "[SPCFLAG-CTX] non-park #%d: r24=%08x\n", s_other, r24);
					}
				}
			}
			/* M8 slot-4 consumption Task A (re-pin 2026-06-12, one-iteration
			 * rule — plan addendum): the deferred-EE-edge SUPPRESS/FIRE
			 * (rfi-atomicity emulation, NS_NW_IRQ_CONSUME). Gate-on, NO
			 * delivery may happen at a block boundary inside the riser
			 * stub/reload windows (mid world-restore: the resume PC sits in
			 * CTR, not yet real — Task-0 Q-C1; a delivery here saves the torn
			 * ctx, r10/r11 images = 0x9040 scratch, the 0x3244e4<->0x3244e8
			 * self-loop). In-window poll => suppress this delivery attempt,
			 * latch it, and return with NO flags re-armed so the guest RUNS
			 * (the original HANDLE re-arm hold starved the guest: the JIT
			 * exits on non-empty spcflags before executing the block — boot
			 * s4ta-b1r froze at 0x318018, held=1.12e9 fired=0). The latched
			 * edge fires at the next natural kick's poll (DEC cadence / host
			 * edge) once the entry PC is outside the windows — delivery then
			 * proceeds below with a REAL restart PC. Pending sources are
			 * level-held (EXT) or latched (DEC), so a suppressed kick loses
			 * nothing but latency (bounded by the DEC metronome). */
			if (ExcIrqConsumeEnabled() && g_exc_riser_window.armed) {
				/* #2927: in-band witness for irq.held_riser_window -- the hold test ran. */
				ns_ct_hit(NS_CT_IRQ_RISER_CHECKED, (uint32)pc());
				if (!ExcDeferredEdgeFire(pc(),
				                         g_exc_riser_window.stub_base,
				                         g_exc_riser_window.stub_end,
				                         g_exc_riser_window.reload_start,
				                         g_exc_riser_window.reload_end)) {
					/* in-window boundary: suppress; do NOT re-arm */
					g_exc_deferred_ee_edge = 1;
					g_exc_consume_stats.held++;
					ns_ct_hit(NS_CT_IRQ_HELD_RISER, (uint32)pc());   /* #2927: count-only */
					return true;
				}
				if (g_exc_deferred_ee_edge) {
					g_exc_deferred_ee_edge = 0;
					if (g_exc_consume_stats.fired++ < 4)
						fprintf(stderr, "[IRQ-CONSUME] deferred edge fired at pc=%08x (held=%u)\n",
						        (uint32)pc(), g_exc_consume_stats.held);
				}
			}
			/* NS_M18 S3 T1 scaffold (inert, default OFF). When the master
			 * gate is ON the EXT-injection poll (T2) and the synthetic-
			 * supervisor retirement (T3) land here, replacing the
			 * SheepExcDeliverPending() path below. Empty body for T1: gated
			 * ON or OFF, control falls through to the legacy poll unchanged,
			 * so paravirtual (and gated-OFF newworld) stay byte-identical.
			 * We are already inside MachineProfileIsNewWorld(); NkSupervisorEnabled()
			 * additionally AND-s the env flag, resolved once at boot. */
			if (NkSupervisorEnabled()) {
				/* T2 (LOAD-BEARING): the host->NK EXT-injection shim — the
				 * async device-IRQ -> NK-EXT seam. Poll the KEPT host-IRQ
				 * pending flag, resolve the NK's real EXT vector from the live
				 * KDP table, inject via ExcEnter re-pointed at the NK vector
				 * (NOT g_exc_entry_table). On a real install this delivers and
				 * returns; pre-S2b (no install) it hits the sentinel STOP and
				 * returns false, falling through to the legacy path below — T3
				 * retires that legacy path under this same gate. Default OFF =>
				 * NkSupervisorEnabled() is false and none of this is reached
				 * (paravirtual byte-identical). */
				/* #2927 WP2: where does async delivery land (arena 0x68000000+1M vs
				 * elsewhere; the ROM DR emulator range is NOT split out)?  This NK-supervisor
				 * injection seam only.  pc() is captured before delivery rewrites it; with
				 * the flag off this is one not-taken branch and the row is never formed. */
				const uint32 ns_ct_irq_pc = ns_ct_on() ? (uint32)pc() : 0u;
#define NS_CT_IRQ_ROW (ns_ct_irq_pc - 0x68000000u < 0x00100000u \
	? NS_CT_IRQ_DELIVERED_ARENA_PC : NS_CT_IRQ_DELIVERED_OTHER_PC)
				if (SheepExcDeliverExtInjection()) {
					ns_ct_hit(NS_CT_IRQ_ROW, ns_ct_irq_pc);
					return true;
				}
				/* NS_M18 S3 (reviewer MSG-40): DEC delivery under the gate. T3
				 * retired the legacy DEC delivery on the assumption the NK never
				 * gets its DEC interrupt; now the re-enabled async on_dec_write
				 * one-shot sets the DEC latch, and this DEC-only seam delivers it
				 * to the NK's current SPRG3-selected DEC vector (+0x24). Guarded DEC-only (skips
				 * if EXT pending, handled above) so it never touches the nulled
				 * EXT vector. Gated (NkSupervisorEnabled); opt-out via
				 * NS_M18_DEC_DELIVER_OFF leaves the latch unset so this no-ops. */
				if (SheepExcDeliverDecInjection()) {
					ns_classic_watch_mark_dec_delivered();
					ns_ct_hit(NS_CT_IRQ_ROW, ns_ct_irq_pc);
					wp4_ext_trial::note_dec(async_pc_before);   /* #3117 arena-poll trial: count-only */
#undef NS_CT_IRQ_ROW
					return true;
				}
				/* NS_M18 S3 T3: synthetic-supervisor RETIREMENT under the gate.
				 * The legacy SheepExcDeliverPending() delivered BOTH the synthetic
				 * DEC exception (the VirtClock DEC latch -> forged g_exc_entry_table
				 * DEC vector) AND the legacy host-IRQ/PIC EXT path (via
				 * g_exc_entry_table.external_entry). Under the NK supervisor both are
				 * retired: the NK owns DEC via its own handler 0x50313200 (it
				 * self-re-arms with mtspr 0x16@0x50313234), and the async
				 * host-IRQ->NK-EXT seam is T2's injection above — which OR-composes
				 * the SAME two sources (SheepExcHostIrqPending|SheepExcExtPending)
				 * the legacy EXT path consumed, re-pointed at the NK's live KDP
				 * vector. So we do NOT fall through to the legacy synthetic delivery.
				 * (VirtClockDECPending is now advisory-only: the only delivery-gate
				 * that consulted it was SheepExcDeliverPending, bypassed here.) */
			} else {
				/* Gate OFF (paravirtual is outside this MachineProfileIsNewWorld()
				 * block entirely; gated-OFF newworld lands here): the EXACT legacy
				 * order — byte-identical. */
				const bool dec_pending_before = VirtClockDECPending(&g_virt_clock);
				if (SheepExcDeliverPending()) {
					if (dec_pending_before && !VirtClockDECPending(&g_virt_clock))
						ns_classic_watch_mark_dec_delivered();
					return true;
				}
			}
			/* M7 item 2 / W2-4 item 1b (INTERRUPT-INJECTION-RECON.md Q4): on
			 * EXC_DECIDE_DEFER_NATIVE the delivery hook RE-ARMS the HANDLE flag
			 * so this poll repeats at the next block boundary (the post-deferral
			 * wake-up edge — without it the latched DEC slept forever once the
			 * one HANDLE event was consumed inside a transient native window).
			 * Skip the legacy fall-through on that path: re-polling HandleInterrupt
			 * per block boundary for the length of a native window would storm
			 * SDL_PumpEvents and the (unfenced) MODE_EMUL_OP Execute68k injection
			 * arm. Only the hook's DEFER_NATIVE arm ever re-sets HANDLE here (it
			 * was cleared above; TriggerInterrupt sets TRIGGER, not HANDLE), so
			 * the test is unambiguous. All other outcomes (NONE, DEFER_EE,
			 * DEFER_DEPTH) keep today's single legacy fall-through. Paravirtual
			 * path byte-identical (outer profile gate). */
			if (spcflags().test(SPCFLAG_CPU_HANDLE_INTERRUPT)) {
				return true;
			}
			if (__builtin_expect(CurrentMachineConfig().experimental_tau, 0) &&
			    regs().tau_irq_pending &&
			    execute_depth == 1 &&
			    (regs().msr & 0x8000u) != 0u) {
				deliver_thermal_interrupt();
				return true;
			}
		}
		static bool processing_interrupt = false;
		if (!processing_interrupt) {
			processing_interrupt = true;
			powerpc_registers r;
			powerpc_registers::interrupt_copy(r, regs());
			HandleInterrupt(&r);
			powerpc_registers::interrupt_copy(regs(), r);
			processing_interrupt = false;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			/*
			 * Exact per-interrupt logging used to be implicit whenever the slot
			 * wrapper selected a JIT diagnostic file. A normal NewWorld boot
			 * delivers thousands of interrupts, so keep heartbeats and terminal
			 * device counters cheap by default and opt into this event stream
			 * only for hot-PC/interrupt-sequence investigations.
			 */
			static int log_interrupt_deliveries = -1;
			if (log_interrupt_deliveries < 0) {
				const char *e = getenv("NS_JIT_INTERRUPT_LOG");
				log_interrupt_deliveries = e && *e && strcmp(e, "0") != 0;
			}
			if (log_interrupt_deliveries)
				JIT_FLOG("interrupt delivered, pc=%08x", (uint32_t)pc());
#endif
		}
	}
	if (spcflags().test(SPCFLAG_CPU_TRIGGER_INTERRUPT)) {
		spcflags().clear(SPCFLAG_CPU_TRIGGER_INTERRUPT);
		spcflags().set(SPCFLAG_CPU_HANDLE_INTERRUPT);
	}
	ns_classic_watch_poll_from_cpu((uint32_t)regs().msr, (uint32_t)pc());
#endif
	if (spcflags().test(SPCFLAG_CPU_ENTER_MON)) {
		spcflags().clear(SPCFLAG_CPU_ENTER_MON);
#if ENABLE_MON
		// Start up mon in real-mode
		const char *arg[] = {
			"mon",
#ifdef SHEEPSHAVER
			"-m",
#endif
			"-r",
			NULL
		};
		mon(sizeof(arg)/sizeof(arg[0]) - 1, arg);
#endif
	}
	return true;
}

#if DYNGEN_DIRECT_BLOCK_CHAINING
void * powerpc_cpu::call_compile_chain_block(powerpc_cpu * the_cpu, block_info *sbi)
{
	return the_cpu->compile_chain_block(sbi);
}

void * PF_CONVENTION powerpc_cpu::compile_chain_block(block_info *sbi)
{
	// Block index is stuffed into the source basic block pointer,
	// which is aligned at least on 4-byte boundaries
	const int n = ((uintptr)sbi) & 3;
	sbi = (block_info *)(((uintptr)sbi) & ~3L);

	const uint32 tpc = sbi->li[n].jmp_pc;
	block_info *tbi = my_block_cache.find(tpc);
	if (tbi == NULL)
		tbi = compile_block(tpc);
	assert(tbi && tbi->pc == tpc);

	dg_set_jmp_target(sbi->li[n].jmp_addr, tbi->entry_point);
	return tbi->entry_point;
}
#endif

#ifdef SHEEPSHAVER
/* ---------------------------------------------------------------------------
 * NS_M18_COLDINIT_KDP_TRACE — cold-init KDP base tracer (default-OFF, PROSPECTIVE)
 *
 * Sub-step 1 of the M1 single-live-KDP fix. Spec:
 *   docs/archive/2026-06/newsheep-dr68k/2026-06-17-m1-live-kdp-task0.md  (§7 sub-step 1)
 *   docs/archive/2026-06/newsheep-dr68k/2026-06-17-blue-task-decider.md  (verdict A3)
 * Cards: m1_live_kdp_repoint, blue_task_decider_a3,
 *        initemu_gate_coldinit_blue, kdp_context_model.
 *
 * WHY this instrument exists: cold-init runs INTERPRETED, so NS_PROBE_PC
 * (JIT block-entry) is blind here. This hook lives in the interpreter
 * per-instruction dispatch path and logs SPRG0 / SDR1 / r1 (+ r31 & the
 * [KDP-8] effective address) at the establishment and blue->idle PCs so the
 * PM can PIN the residual "third base" where blue's stw r31,-8(r1) lands.
 *
 * OBSERVABILITY ONLY (Stop-rule #6): reads + logs guest state, NEVER writes
 * guest memory. No forge.
 *
 * Address forms: the spec gives STATIC ROM guest PCs (base 0x50000000). The
 * NK cold-init may execute either from the static ROM image OR from the
 * relocated live arena (reloc: addr - 0x50300000 + 0x00f00000, i.e.
 * addr - 0x4f400000). We match BOTH forms so the trace fires regardless of
 * which image cold-init runs in.
 *
 * Default-OFF discipline: the enable flag is parsed ONCE (function-local
 * static) — no per-instruction getenv. Gate-OFF cost is a single predicted-
 * not-taken branch on a cached bool.
 * ------------------------------------------------------------------------- */
#define CIKDP_RELOC(x) ((x) - 0x4f400000u)
static const uint32 s_cikdp_static_pcs[] = {
	0x50310604u,  /* first SDR1 set (seed HTAB)                 */
	0x50310618u,  /* mtspr SPRG0,r1 — the ONLY SPRG0 latch      */
	0x50310c68u,  /* SDR1 reprogram #2 (HTAB sizing)            */
	0x50310d48u,  /* FINAL SDR1 = RAM-sized live HTAB           */
	0x50311d18u,  /* CreateTask blue                            */
	0x50311d38u,  /* stw r31,-8(r1) — THE blue [KDP-8] write    */
	0x50311e90u,  /* MakeReady blue (uses SPRG0)                */
	0x50311eacu,  /* CreateTask idle (contrast)                 */
	0x50311f9cu,  /* idle MakeReady (contrast)                  */
};
static inline bool ns_cikdp_enabled() {
	static const bool on = []{
		const char *e = getenv("NS_M18_COLDINIT_KDP_TRACE");
		return e && *e && *e != '0';
	}();
	return on;
}
/* Slow path: only called once the gate is known ON. Matches pc() (already
 * computed by the caller) against the fixed static/reloc PC set and emits a
 * [CIKDP] line per hit. The stw r31,-8(r1) site additionally logs r31, the
 * effective address (r1-8) and the post-context value at that EA. */
void powerpc_cpu::cikdp_trace_check(uint32 cur_pc)
{
	for (unsigned i = 0; i < sizeof(s_cikdp_static_pcs)/sizeof(s_cikdp_static_pcs[0]); i++) {
		const uint32 st = s_cikdp_static_pcs[i];
		if (cur_pc != st && cur_pc != CIKDP_RELOC(st))
			continue;
		const uint32 sprg0 = regs().sprg[0];
		const uint32 sdr1  = regs().sdr1;
		const uint32 r1    = gpr(1);
		if (st == 0x50311d38u) {
			const uint32 r31 = gpr(31);
			const uint32 ea  = r1 - 8;
			const uint32 atea = vm_read_memory_4(ea);
			fprintf(stderr,
				"[CIKDP] pc=%08x(static=%08x) SPRG0=%08x SDR1=%08x r1=%08x "
				"r31=%08x EA=r1-8=%08x [EA]=%08x  (blue [KDP-8] store)\n",
				cur_pc, st, sprg0, sdr1, r1, r31, ea, atea);
		} else {
			fprintf(stderr,
				"[CIKDP] pc=%08x(static=%08x) SPRG0=%08x SDR1=%08x r1=%08x\n",
				cur_pc, st, sprg0, sdr1, r1);
		}
		break;
	}
}

/* ===========================================================================
 * NS_M18_DECODE_TRACE — GENERAL decode-cache PC tracer (default-OFF, FAIL-LOUD)
 *
 * WHY THIS EXISTS (the lesson, banked the hard way): NK cold-init runs in the
 * PPC_DECODE_CACHE interpreter loop (the `bi->di[k].execute()` block loop in
 * powerpc_cpu::execute). That loop is INVISIBLE to BOTH instruments people
 * reach for first:
 *   - NS_PROBE_PC fires only at JIT block-entry (and only when the target IS a
 *     block START), and
 *   - the do_interpret cikdp hook only runs on the pure-interpreter fallback
 *     path, NOT the decode-cache fast loop.
 * Multiple probes returned silent here and were MISREAD as "cold-init doesn't
 * run" — false negatives banked as facts. See DIAGNOSTICS.md "Which engine runs
 * your code — probe blindness". This instrument is the permanent, general
 * replacement for the throwaway decode-cache probes hand-rebuilt ~5x.
 *
 * V2 counts anchors/targets separately by observation unit and address form.
 * Shutdown loads atomics individually: no coherent final snapshot is claimed,
 * and neither liveness nor a complete row set certifies a zero. Raw vector
 * fetch successes use a trace-only seam, not the unrelated decode callbacks.
 *
 * INTERFACE (mirrors NS_PROBE_PC ergonomics):
 *   NS_M18_DECODE_TRACE=0xPC[:rN,[0xADDR],...][;0xPC2[:...]]
 *   - up to DTRACE_MAX_PCS target PCs, up to DTRACE_MAX_FIELDS fields each.
 *   - distinct decode pre-handler, legacy JIT leader/containment, ISI-attempt
 *     and vector successful-fetch units; none asserts retirement.
 *   - BOTH static (0x5031xxxx) and reloc (0x00f1xxxx) forms match (reloc =
 *     static - 0x4f400000); give either, the other is matched automatically.
 *   - field `rN` dumps GPR N; `[0xADDR]` dumps the 32-bit word at ADDR.
 *     (No fields => default dump of r1 + LR.) Logarithmic sampling per target.
 *
 * OBSERVABILITY ONLY (Stop-rule #6): reads + logs guest state, never writes.
 * Default-OFF: gate parsed ONCE (function-local static); the decode-cache loop's
 * gate-off cost is a single predicted-not-taken branch on a cached bool — the
 * anchors only track when the gate is ON.
 * =========================================================================== */
#define DTRACE_MAX_PCS      16
#define DTRACE_MAX_FIELDS    8
#define DTRACE_RELOC_DELTA  0x4f400000u   /* static_pc = reloc_pc + delta */

struct dtrace_field { uint8 is_mem; uint8 reg; uint32 addr; };
struct dtrace_target {
	uint32 pc;        /* form as given by the user */
	uint32 alt;       /* the OTHER (static<->reloc) form, matched too */
	uint8  nfields;
	dtrace_field fields[DTRACE_MAX_FIELDS];
	uint64 hits;
};
static dtrace_target s_dtrace_targets[DTRACE_MAX_PCS];
static int s_dtrace_ntargets = 0;

/* NS_M18_STEP_TRACE=LO-HI (hex static PCs): per-instruction CAUSAL trace through
 * the INTERPRETED handler (reuses the decode-cache insn-by-insn path that calls
 * dtrace_probe_instr). Logs PC + the ble-chain regs (r3/r8/r9/r23/r6/r27/r31) +
 * CR at EVERY instruction in range — the causal sequence block-entry probes can't
 * show (resolves the S3 MixedMode wall: which mid-block value diverges, and IS the
 * disposing event the same as our r3 capture?). Run WITH NS_JIT_INTERP_RANGE over
 * the same (relocated) range so the handler interprets. Matches the user-given
 * range AND its static<->reloc alt form; logs normalized to the static PC. */
static uint32 s_step_lo = 0, s_step_hi = 0;          /* user form */
static uint32 s_step_lo_alt = 0, s_step_hi_alt = 0;  /* the other (static<->reloc) form */
static uint64 s_step_matches = 0;
static uint64 s_step_hits = 0;
static const uint64 s_step_budget = 200000;          /* safety cap on log volume */

/* Built-in LIVENESS anchors: PCs known to execute every three-gate boot. These
 * make a silent target falsifiable. (Verify the reloc forms still fire — the
 * decode-cache, not the JIT, runs them; the atexit summary reports the counts.) */
struct dtrace_anchor { uint32 stat; uint32 reloc; const char *label; uint64 hits; };
static dtrace_anchor s_dtrace_anchors[] = {
	{ 0x503230dcu, 0x00f230dcu, "DEC-write handler",            0 },
	/* Family-specific values are replaced from g_exc_riser_window in dtrace_init. */
	{ 0x50324524u, 0x00f24524u, "family ExternalInt6 epilogue", 0 },
	{ 0x5032753cu, 0x00f2753cu, "steady-state spin",            0 },
};
#define DTRACE_NANCHORS (sizeof(s_dtrace_anchors)/sizeof(s_dtrace_anchors[0]))

static inline uint32 dtrace_alt_form(uint32 pc) {
	return (pc >= 0x50000000u) ? (pc - DTRACE_RELOC_DELTA) : (pc + DTRACE_RELOC_DELTA);
}

static void dtrace_parse(const char *s) {
	while (*s && s_dtrace_ntargets < DTRACE_MAX_PCS) {
		char *end;
		uint32 pc = (uint32)strtoul(s, &end, 16);
		if (end == s) break;                 /* not a number — stop */
		dtrace_target *t = &s_dtrace_targets[s_dtrace_ntargets++];
		t->pc = pc; t->alt = dtrace_alt_form(pc); t->nfields = 0; t->hits = 0;
		s = end;
		if (*s == ':') {
			s++;
			while (*s && *s != ';' && t->nfields < DTRACE_MAX_FIELDS) {
				if (*s == 'r' || *s == 'R') {
					s++;
					uint32 rn = (uint32)strtoul(s, &end, 10);
					if (end != s && rn < 32) {
						t->fields[t->nfields].is_mem = 0;
						t->fields[t->nfields].reg   = (uint8)rn;
						t->nfields++;
					}
					s = end;
				} else if (*s == 'c' || *s == 'C') {
					/* #50: 'cr' field — dump the full CR (cr0..cr7) at the trace PC */
					s++;
					if (*s == 'r' || *s == 'R') s++;
					t->fields[t->nfields].is_mem = 2;
					t->nfields++;
				} else if (*s == '[') {
					s++;
					uint32 addr = (uint32)strtoul(s, &end, 16);
					if (end != s) {
						t->fields[t->nfields].is_mem = 1;
						t->fields[t->nfields].addr   = addr;
						t->nfields++;
					}
					s = end;
					if (*s == ']') s++;
				} else {
					s++;                     /* skip unknown char */
				}
				if (*s == ',') s++;
			}
		}
		if (*s == ';') s++;
	}
}

static NsDtraceReceipt s_dtrace_receipt;
static_assert(DTRACE_MAX_PCS == NsDtraceReceipt::MAX_TARGETS, "trace target bounds");
static_assert(DTRACE_NANCHORS == NsDtraceReceipt::MAX_ANCHORS, "trace anchor bounds");
static void dtrace_summary_atexit(void) {
    uint32_t targets[DTRACE_MAX_PCS][2] = {}, anchors[DTRACE_NANCHORS][2] = {};
    for(int i=0;i<s_dtrace_ntargets;i++) {
        targets[i][0]=s_dtrace_targets[i].pc;targets[i][1]=s_dtrace_targets[i].alt;
    }
    for(unsigned i=0;i<DTRACE_NANCHORS;i++) {
        anchors[i][0]=s_dtrace_anchors[i].stat;anchors[i][1]=s_dtrace_anchors[i].reloc;
    }
    s_dtrace_receipt.report(stderr,unsigned(s_dtrace_ntargets),targets,DTRACE_NANCHORS,anchors);
    fprintf(stderr,"[DECODE-TRACE V2] LIMITS zeros=UNMEASURED canonical-A64=UNOBSERVED raw-arena=UNOBSERVED host-writes=UNOBSERVED chained-blocks=PARTIAL target-rows=SAMPLED memory-fields-on-vector=UNMEASURED\n");
    if(s_step_hi!=0)
        fprintf(stderr,"[STEP-TRACE] LIVENESS: range matched %llu pre-handler observations; emitted %llu/%llu lines; vector-lane=UNOBSERVED retirement=UNMEASURED\n",(unsigned long long)s_step_matches,(unsigned long long)s_step_hits,(unsigned long long)s_step_budget);
}

// NS_M18_CFM_PROGRESS=1 — #101 CFM state snapshot (tooling, corrected 2026-07-13). One-line,
// self-reporting, READ-ONLY atexit snapshot that makes every candidate fix's outcome instantly
// comparable (the recurring churn was ambiguous RED results). Reuses the CFMREG walk helpers
// (ns_m18_diag_read32, ns_m18_cfm_pascal; #2588) — writes NO guest state. These are parallel observations,
// not a causal ladder: aggregate worker hits and settled locator lists are not NRLib-specific, and
// the 'ntrb' pass installs the $ABE9 RD before NRLib's deferred NR_Init runs.
// Cells (verified vs docs/archive/2026-07/planning/newsheep/2026-07-01-cfm-publish-contract.md D2/D3):
//   NRT     record+8 = 0x1004f1c8 (resolver result for NameRegistryTraps)
//   NRLib   record+8 = 0x1004f2a0 (resolver result for NameRegistryLib)
//   ProcMgr record+8 = 0x1004e3e0 (record 0x1004e3d8+8) — SAME-RUN POSITIVE CONTROL (0->0x10059bc0)
//   +0x1c resolver head = 0x1004d0dc — the store the connect resolver walks (EMPTY today)
//   node+8 = the +0x1c NameRegistry resolver node's body cell (walked live; 0 if node absent)
//   [0x1da4] = $ABE9 RD install cell (stub 0x5000e12e or RAM RD installed by the 'ntrb' pass)
//   parkPC = s_active_regs->gpr[24] at exit (last 68k PC; current terminal is 0x500047b0)
// Aggregate worker hits: read from the DECODE_TRACE target table if a caller paired
// NS_M18_DECODE_TRACE=0x500e1434 (else reported -1 = "not armed"; pair the two env vars).
static void ns_m18_cfm_progress_body(void) {
	// --- aggregate worker hit count: harvest from DECODE_TRACE (no own counter) ---
	long long worker_hits = -1;   // -1 = DECODE_TRACE not armed for 0x500e1434
	for (int i = 0; i < s_dtrace_ntargets; i++) {
		if (s_dtrace_targets[i].pc == 0x500e1434u || s_dtrace_targets[i].alt == 0x500e1434u) {
			worker_hits = (long long)s_dtrace_targets[i].hits;
			break;
		}
	}

	// --- static record+8 cells (fixed guest addresses; direct read) ---
	uint32_t nrt_rec8 = ns_m18_diag_read32(0x1004f1c8);
	uint32_t nrlib_rec8 = ns_m18_diag_read32(0x1004f2a0);
	uint32_t procmgr_rec8 = ns_m18_diag_read32(0x1004e3e0);  // ProcMgr positive control (-> 0x10059bc0)

	// --- +0x1c resolver store: walk for the NameRegistry node, report its node+8 (prepared body) ---
	uint32_t p1c_head = ns_m18_diag_read32(0x1004d0dc);
	uint32_t nr_node8 = 0;
	{
		uint32_t node = p1c_head;
		for (uint32_t i = 0; node && node != 0xffffffffu && i < 64; i++) {
			char nm[72]; ns_m18_cfm_pascal(node + 0x20, nm, sizeof(nm));   // Str63 name @ node+0x20
			if (strstr(nm, "NameRegistr") || strstr(nm, "nameregistr")) {
				nr_node8 = ns_m18_diag_read32(node + 8);
				break;
			}
			node = ns_m18_diag_read32(node + 0);   // next
		}
	}

	// --- $ABE9 install cell + park PC (last live 68k PC) ---
	uint32_t abe9 = ns_m18_diag_read32(0x1da4);
	uint32_t park_pc = 0;
	{
		volatile powerpc_registers *r = s_active_regs;
		if (r) park_pc = r->gpr[24];
	}

	uint16_t ds_alert_id = 0;
	uint32_t fault_pc = 0;
	/* #2588: these were raw loads of NATMEM+ea; on the Quit() path that page is already
	 * released. The high half of the big-endian word at 0xaf0 is the 16-bit DSErrCode. */
	ds_alert_id = (uint16_t)(ns_m18_diag_read32(0xaf0) >> 16);
	fault_pc = ns_m18_diag_read32(0xc70);

	fprintf(stderr,
	        "[CFM-PROGRESS] aggregate-worker0x500e1434=%lld NRT.record+8[0x1004f1c8]=0x%08x "
	        "NRLib.record+8[0x1004f2a0]=0x%08x "
	        "ProcMgr.record+8[0x1004e3e0]=0x%08x(posctl) node+8=0x%08x [0x1da4]=0x%08x "
	        "parkPC=0x%08x +0x1c_head[0x1004d0dc]=0x%08x DSAlertId=%d faultPC=0x%08x\n",
	        worker_hits, nrt_rec8, nrlib_rec8, procmgr_rec8, nr_node8, abe9, park_pc, p1c_head,
	        ds_alert_id, fault_pc);
	fflush(stderr);
}
/* #2588: the registered name. The body's guest links go through ns_m18_diag_read32(),
 * and a refused read is reported here instead of faulting; healthy output is unchanged. */
static void ns_m18_cfm_progress(void) {
	const uint64_t before = s_ns_diag_refused;
	ns_m18_cfm_progress_body();
	ns_m18_diag_refusal_note("[CFM-PROGRESS]", before);
}
static void ns_m18_cfm_progress_arm(void) {
	static int armed = -1;
	if (armed != -1) return;
	const char *e = getenv("NS_M18_CFM_PROGRESS");
	if (e && *e && strcmp(e, "0")) {
		armed = 1;
		atexit(ns_m18_cfm_progress);
		fprintf(stderr, "[CFM-PROGRESS] armed (NS_M18_CFM_PROGRESS=%s): read-only atexit CFM state "
		        "snapshot (worker/records/node/[0x1da4]/parkPC). Pair NS_M18_DECODE_TRACE=0x500e1434 "
		        "for the aggregate worker hit count (not NRLib-specific).\n", e);
	} else {
		armed = 0;
	}
}

/* Parse-once init: returns enabled, prints the self-documenting enable banner,
 * and registers the fail-loud atexit summary. Called only via ns_dtrace_enabled(). */
static bool dtrace_init(void) {
	/* Keep the liveness anchor on the active exact ROM family.  v02.24's
	 * published reload window ends earlier than v02.27/v02.28's. */
	const uint32 family_rfi =
		ExcRelocatedNkRfiPC(g_exc_riser_window.reload_end);
	if (family_rfi) {
		s_dtrace_anchors[1].reloc = family_rfi;
		s_dtrace_anchors[1].stat = family_rfi + DTRACE_RELOC_DELTA;
	}
	const char *e = getenv("NS_M18_DECODE_TRACE");
	/* OFF iff unset, empty, or the literal "0". NOTE: must NOT use the usual
	 * `*e == '0'` shorthand here — the value is a hex PC list ("0x00f2..."),
	 * which starts with '0'; that shorthand silently disabled the whole probe. */
	bool dt_on = e && *e && !(e[0] == '0' && e[1] == '\0');
	if (dt_on)
		dtrace_parse(e);

	/* NS_M18_STEP_TRACE=LO-HI (hex): per-instruction step-trace range. Shares the
	 * decode-cache insn-by-insn machinery; enables the probe on its own. */
	const char *st = getenv("NS_M18_STEP_TRACE");
	if (st && *st) {
		unsigned lo = 0, hi = 0;
		if (sscanf(st, "%x-%x", &lo, &hi) == 2 && hi > lo) {
			s_step_lo = lo; s_step_hi = hi;
			s_step_lo_alt = dtrace_alt_form(lo); s_step_hi_alt = dtrace_alt_form(hi);
			fprintf(stderr, "[STEP-TRACE] enabled: [%08x..%08x) alt [%08x..%08x) "
			        "(run WITH NS_JIT_INTERP_RANGE over the same reloc range)\n",
			        s_step_lo, s_step_hi, s_step_lo_alt, s_step_hi_alt);
		} else {
			fprintf(stderr, "[STEP-TRACE] bad NS_M18_STEP_TRACE='%s' (want LO-HI hex)\n", st);
		}
	}

	if (!dt_on && s_step_hi == 0)
		return false;                       /* neither sub-probe enabled */

	if (dt_on) {
	fprintf(stderr, "[DECODE-TRACE] enabled — watching PCs:");
	if (s_dtrace_ntargets == 0)
		fprintf(stderr, " (none parsed — check syntax 0xPC[:rN,[0xADDR]][;...])");
	for (int i = 0; i < s_dtrace_ntargets; i++)
		fprintf(stderr, " %08x(alt=%08x)", s_dtrace_targets[i].pc, s_dtrace_targets[i].alt);
	fprintf(stderr, "; liveness anchors:");
	for (unsigned i = 0; i < DTRACE_NANCHORS; i++)
		fprintf(stderr, " %08x", s_dtrace_anchors[i].reloc);
	fprintf(stderr, ".\n"
		"[DECODE-TRACE]   NK cold-init runs in PPC_DECODE_CACHE (NS_PROBE_PC + "
		"interp do_interpret hooks are BLIND here).\n"
		"[DECODE-TRACE]   Counts hook observations, not retirement; zeros UNMEASURED. BLIND to HOST writes "
		"(memcpy/WriteMacInt*); for \"what writes 0xADDR?\" use a memory WATCH, not a PC scan.\n"
		"[DECODE-TRACE]   Doc: SheepShaver/docs/DIAGNOSTICS.md \"probe blindness\". "
		"Reminder: confirm NK_SUPERVISOR gate=1 and SPACE-separated --env.\n");
	}
	atexit(dtrace_summary_atexit);
	return true;
}

static inline bool ns_dtrace_enabled(void) {
	static const bool on = dtrace_init();
	return on;
}

/* Cheap per-block gate: does decode-cache block [start, start+size*4) carry any
 * target OR anchor PC? Short-circuits on the cached gate-off bool. */
bool powerpc_cpu::dtrace_block_has_target(uint32 start, int size)
{
	if (!ns_dtrace_enabled())
		return false;
	const uint32 end = start + (uint32)size * 4u;   /* exclusive */
	/* NS_M18_STEP_TRACE: a block overlapping the step range must run insn-by-insn
	 * so dtrace_probe_instr() logs every instruction (not just block entries). */
	if (s_step_hi != 0 &&
	    ((start < s_step_hi && end > s_step_lo) ||
	     (start < s_step_hi_alt && end > s_step_lo_alt)))
		return true;
	for (int i = 0; i < s_dtrace_ntargets; i++) {
		const dtrace_target *t = &s_dtrace_targets[i];
		if ((t->pc  >= start && t->pc  < end) ||
		    (t->alt >= start && t->alt < end))
			return true;
	}
	for (unsigned i = 0; i < DTRACE_NANCHORS; i++) {
		if ((s_dtrace_anchors[i].stat  >= start && s_dtrace_anchors[i].stat  < end) ||
		    (s_dtrace_anchors[i].reloc >= start && s_dtrace_anchors[i].reloc < end))
			return true;
	}
	return false;
}

/* Sampled detail names the actual observed PC and unit. Vector fetches skip
 * memory fields and older PC-specific translation probes to avoid new reads.
 * #2210: NS_DT_VECTOR_FETCH has no producer since the research vector route
 * (dtrace_vector_fetch_observation) was retired; its branches below are kept so
 * the receipt schema and other lanes' cadence stay byte-identical. */
void powerpc_cpu::dtrace_log_target(int idx, uint32 cur_pc, unsigned unit, uint32 fetched_opcode)
{
	dtrace_target *t = &s_dtrace_targets[idx];
	// Preserve other lanes' sampling cadence when vector tracing is enabled.
    if(unit != NS_DT_VECTOR_FETCH) t->hits++;
    const unsigned form = cur_pc == t->alt ? 1u : 0u;
    const uint64 lane_hits = NsDtraceReceipt::count(s_dtrace_receipt.targets[unit][idx][form]);
    const bool vector_fetch = unit == NS_DT_VECTOR_FETCH;
    const bool block_entry = unit == NS_DT_JIT_LEADER || unit == NS_DT_JIT_CONTAINS;
	const bool high_ea = !vector_fetch && cur_pc == 0x100952b0u && (uint32)gpr(4) >= 0x20000000u;
	if (!((vector_fetch ? lane_hits : t->hits) <= 4 || probe_should_log(vector_fetch ? lane_hits : t->hits) || high_ea))
		return;
	// Eight configured fields (including eight full CR renderings) fit here.
	char buf[1024];
	int o = 0;
	o += snprintf(buf + o, sizeof(buf) - o, "[DECODE-TRACE V2 hit#%llu] pc=%08x unit=%s%s",
		(unsigned long long)lane_hits, cur_pc, ns_dtrace_unit(unit), block_entry ? " (block-entry)" : "");
	if (vector_fetch) o += snprintf(buf+o,sizeof(buf)-o," fetched_opcode=%08x",fetched_opcode);
	if (t->nfields == 0) {
		o += snprintf(buf + o, sizeof(buf) - o, " r1=%08x LR=%08x", gpr(1), (uint32)lr());
	} else {
		for (int fld = 0; fld < t->nfields && o < (int)sizeof(buf) - 24; fld++) {
			if (t->fields[fld].is_mem == 2) {
				/* #50: full CR. Decode cr1.GT (bit5) and cr2.LT (bit8) inline —
				 * the two flags the arena dispatch 0x68067dbc tests
				 * (bgtctr cr1 -> CTR=r23; bgelr cr2 -> handler). */
				uint32 crv = cr().get();
				o += snprintf(buf + o, sizeof(buf) - o,
					" CR=%08x cr1.GT=%u cr2.LT=%u cr1=%x cr2=%x",
					crv, (crv >> (31 - 5)) & 1, (crv >> (31 - 8)) & 1,
					(crv >> (31 - 7)) & 0xf, (crv >> (31 - 11)) & 0xf);
			} else if (t->fields[fld].is_mem) {
				uint32 a = t->fields[fld].addr;
				if(vector_fetch) o += snprintf(buf + o, sizeof(buf) - o, " [%08x]=UNMEASURED",a);
                else o += snprintf(buf + o, sizeof(buf) - o, " [%08x]=%08x", a, vm_read_memory_4(a));
			} else {
				uint8 rn = t->fields[fld].reg;
				o += snprintf(buf + o, sizeof(buf) - o, " r%u=%08x", rn, gpr(rn));
			}
		}
	}
	fprintf(stderr, "%s\n", buf);
	/* #1148: the first organic VM consumer is a five-instruction PPC copy
	 * block whose r4 may be a pageable high EA.  A PAGED_READ dereferences the
	 * result and therefore faults before it can report a miss; at this exact,
	 * explicitly requested DECODE_TRACE target, retain the translation decision
	 * without touching guest memory. */
	if (high_ea) {
		const uint32 first = (uint32)gpr(4);
		const uint32 last = first + ((uint32)gpr(5) ? (uint32)gpr(5) - 1u : 0u);
		uint32 first_pa = 0xffffffffu, last_pa = 0xffffffffu;
		uint32 first_arch_pa = 0xffffffffu, last_arch_pa = 0xffffffffu;
		pml_regime_t first_regime = PML_IDENTITY, last_regime = PML_IDENTITY;
		const int first_ok = pml_translate(pml_live(), first, &first_pa, &first_regime);
		const int last_ok = last >= first
		        ? pml_translate(pml_live(), last, &last_pa, &last_regime) : 0;
		const int first_arch_ok = pml_live_translate_arch_data(first, &first_arch_pa);
		const int last_arch_ok = last >= first
		        ? pml_live_translate_arch_data(last, &last_arch_pa) : 0;
		fprintf(stderr,
		        "[VM-HIGH-EA] pc=%08x msr=%08x dr=%u ea=%08x..%08x "
		        "first=%s/%s/%08x arch=%s/%08x "
		        "last=%s/%s/%08x arch=%s/%08x\n",
		        cur_pc, (uint32)regs().msr, (regs().msr & 0x10u) ? 1u : 0u,
		        first, last, first_ok ? "OK" : "MISS",
		        first_regime == PML_SOFTMMU ? "SOFT" : "IDENT", first_pa,
		        first_arch_ok ? "OK" : "MISS", first_arch_pa,
		        last_ok ? "OK" : "MISS",
		        last_regime == PML_SOFTMMU ? "SOFT" : "IDENT", last_pa,
		        last_arch_ok ? "OK" : "MISS", last_arch_pa);
	}
	/* #1148 post-activation frontier: exact ROM `lbz r12,2(r30)` which is
	 * otherwise rejected before its data transaction. Compare classifier and
	 * architectural walk without dereferencing either result. */
	if (!vector_fetch && cur_pc == 0x500ebc00u) {
		const uint32 ea = (uint32)gpr(30) + 2u;
		uint32 fast_pa = 0xffffffffu, arch_pa = 0xffffffffu;
		pml_regime_t regime = PML_IDENTITY;
		const int fast_ok = pml_translate(pml_live(), ea, &fast_pa, &regime);
		const int arch_ok = pml_live_translate_arch_data(ea, &arch_pa);
		fprintf(stderr,
		        "[VM-ROM-LBZ] pc=%08x msr=%08x dr=%u ea=%08x "
		        "fast=%s/%s/%08x arch=%s/%08x\n",
		        cur_pc, (uint32)regs().msr, (regs().msr & 0x10u) ? 1u : 0u, ea,
		        fast_ok ? "OK" : "MISS",
		        regime == PML_SOFTMMU ? "SOFT" : "IDENT", fast_pa,
		        arch_ok ? "OK" : "MISS", arch_pa);
	}
	if (!vector_fetch && cur_pc == 0x500ebc60u) {
		const uint32 ea = (uint32)gpr(31) + 0x38u;
		uint32 fast_pa = 0xffffffffu, arch_pa = 0xffffffffu;
		pml_regime_t regime = PML_IDENTITY;
		const int fast_ok = pml_translate(pml_live(), ea, &fast_pa, &regime);
		const int arch_ok = pml_live_translate_arch_data(ea, &arch_pa);
		fprintf(stderr,
		        "[VM-ROM-LWZ] pc=%08x msr=%08x dr=%u ea=%08x "
		        "fast=%s/%s/%08x arch=%s/%08x\n",
		        cur_pc, (uint32)regs().msr, (regs().msr & 0x10u) ? 1u : 0u, ea,
		        fast_ok ? "OK" : "MISS",
		        regime == PML_SOFTMMU ? "SOFT" : "IDENT", fast_pa,
		        arch_ok ? "OK" : "MISS", arch_pa);
	}
}

/* Anchors witness only their named unit and address form, not absent targets. */
void powerpc_cpu::dtrace_count_anchor(uint32 cur_pc, unsigned unit)
{
    for(unsigned i=0;i<DTRACE_NANCHORS;i++) {
        const unsigned form=cur_pc==s_dtrace_anchors[i].reloc?1u:0u;
        if(cur_pc==s_dtrace_anchors[i].stat||cur_pc==s_dtrace_anchors[i].reloc)
            NsDtraceReceipt::count(s_dtrace_receipt.anchors[unit][i][form]);
    }
}

// Trace-only path: vector fetches must not activate the VM/C5/STEP observers
// hosted by dtrace_probe_instr, or add data reads to the physical fetch route.
void powerpc_cpu::dtrace_exact_observation(uint32 cur_pc,unsigned unit,uint32 opcode)
{
    NsDtraceReceipt::count(s_dtrace_receipt.events[unit]);
    dtrace_count_anchor(cur_pc,unit);
    for(int i=0;i<s_dtrace_ntargets;i++)
        if(cur_pc==s_dtrace_targets[i].pc||cur_pc==s_dtrace_targets[i].alt)
            dtrace_log_target(i,cur_pc,unit,opcode);
}

static inline bool ns_step_backed_address(uint32 ea)
{
	return ea < 0x00040000u
	        || guest_range_ok(ea, RAMBase, RAMSize)   // #1173: guest_ptr_bounds.h
	        || (ea >= 0x50000000u && ea < 0x50400000u);
}

struct ns_step_vector_history {
	uint32 pc, insn, ea, memword;
	uint8 vd, va, vb, vc;
	uint32 field[4], a[4], b[4], c[4];
	uint32 v2[4], v3[4], v7[4], v8[4];
};

static ns_step_vector_history s_step_vector_ring[40];
static unsigned s_step_vector_next = 0;
static unsigned s_step_vector_count = 0;

struct ns_step_ace_call {
	uint32 pc, lr, ctr, sp, base, r23, r24, r25, r26, r27;
	uint32 word[8];
};

static ns_step_ace_call s_step_ace_call_ring[16];
static unsigned s_step_ace_call_next = 0;
static unsigned s_step_ace_call_count = 0;
static uint32 s_step_vector_last_pc = 0;

/* Exact-PC per-instruction probe (decode-cache interpreter path — the engine
 * the relocated NK cold-init can run in; blind to NS_PROBE_PC + do_interpret). */
void powerpc_cpu::dtrace_probe_instr(uint32 cur_pc, bool isi_attempt)
{
	/* The KDP producer precedes selector-0 publication in the decode-cache
	 * lane.  Feed only the bounded six-store history here; the normal receipt
	 * entry/exit protocol belongs to canonical post-publication execution. */
	ns_m18_vm_postpublish_receipt_store_history(cur_pc, gpr(8), gpr(9),
	        gpr(14), gpr(15), gpr(16), gpr(17), gpr(19), (uint32_t)lr());
	if (cur_pc == 0x00f23ed0u)
		ns_m18_vm_postpublish_receipt_store_context(cur_pc, gpr(26), gpr(29), gpr(31));
    if(ns_dtrace_enabled())
        dtrace_exact_observation(cur_pc,isi_attempt?NS_DT_ISI_ATTEMPT:NS_DT_DECODE,0);
	/* NS_M18_STEP_TRACE: per-instruction causal trace over the range. Logs the
	 * ble-chain registers at EVERY instruction (normalized to the static PC for
	 * line-by-line diff against the QEMU real-boot reference). cr() is accessible
	 * here (member fn). Pre-execution state (this fires before di[k].execute). */
	if (__builtin_expect(s_step_hi != 0, false)) {
		if ((cur_pc >= s_step_lo && cur_pc < s_step_hi) ||
		    (cur_pc >= s_step_lo_alt && cur_pc < s_step_hi_alt)) {
			s_step_matches++;
			if (s_step_hits >= s_step_budget)
				return;
			uint32 stat = (cur_pc < 0x10000000u) ? cur_pc + DTRACE_RELOC_DELTA : cur_pc;
			const uint32 sp = (uint32)gpr(1);
			const bool stack_ok = sp >= guest_min_valid_addr(RAMBase) && sp <= RAMBase + 0x0fffff80u;   // #1173: guest_ptr_bounds.h floor
			const uint32 s50 = stack_ok ? vm_read_memory_4(sp + 0x50) : 0xffffffffu;
			const uint32 s54 = stack_ok ? vm_read_memory_4(sp + 0x54) : 0xffffffffu;
			const uint32 s58 = stack_ok ? vm_read_memory_4(sp + 0x58) : 0xffffffffu;
			const uint32 s5c = stack_ok ? vm_read_memory_4(sp + 0x5c) : 0xffffffffu;
			static int bad_only = -1;
			if (bad_only < 0) {
				const char *e = getenv("NS_M18_STEP_ADDR_BAD");
				bad_only = e && e[0] == '1' && e[1] == '\0';
			}
			/* The stack words are scratch storage and are legitimately reused after
			 * their values reach GPRs.  Measure the real fault observable instead:
			 * decode every lvewx in this bounded ACE window, compute its EA from the
			 * live GPRs, and ask the live MMU whether that EA is mapped.  This covers
			 * the instruction-scheduled variants reproduced at 2d94/2e4c/2e54
			 * without treating legitimate zero/low-memory vector loads as corrupt. */
			const uint32 insn = vm_read_memory_4(cur_pc);
			const uint32 primary = insn >> 26;
			const uint32 xo = (insn >> 1) & 0x3ffu;
			const bool is_lvewx = primary == 31u && xo == 71u;
			const bool is_stvx = primary == 31u && xo == 231u;
			const bool is_vector_x = primary == 31u
			        && (xo == 6u || xo == 7u || xo == 38u || xo == 39u
			        || xo == 71u || xo == 103u || xo == 135u || xo == 167u
			        || xo == 199u || xo == 231u || xo == 359u || xo == 487u);
			const uint32 vd_vs = (insn >> 21) & 31u;
			const uint32 ra = (insn >> 16) & 31u;
			const uint32 rb = (insn >> 11) & 31u;
			const uint32 ea = is_vector_x
			        ? (ra ? (uint32)gpr(ra) : 0u) + (uint32)gpr(rb) : 0u;
			uint32 pa = ea;
			pml_regime_t regime = PML_IDENTITY;
			const bool translated = !is_lvewx
			        || pml_translate(pml_live(), ea, &pa, &regime);
			/* Preserve a bounded pre-execution history of vector arithmetic.  When
			 * the bad-address selector fires, this names the producer chain without
			 * spending the trace budget on millions of healthy loop iterations. */
			if (bad_only && (primary == 4u || is_vector_x)) {
				/* ACE repeatedly walks this vector window from its high PCs back to
				 * 0x1f2a2dxx.  At that wrap, retain the live input base and its eight
				 * 16-byte-spaced element words.  Following r3 avoids a fixed heap
				 * watchpoint (the buffer moves between launches), while retaining LR
				 * and the argument registers names the upstream call boundary. */
				if (!s_step_vector_last_pc || stat + 0x100u < s_step_vector_last_pc) {
					ns_step_ace_call &call = s_step_ace_call_ring[s_step_ace_call_next];
					call.pc = stat;
					call.lr = (uint32)lr();
					call.ctr = (uint32)ctr();
					call.sp = sp;
					call.base = (uint32)gpr(3);
					call.r23 = (uint32)gpr(23);
					call.r24 = (uint32)gpr(24);
					call.r25 = (uint32)gpr(25);
					call.r26 = (uint32)gpr(26);
					call.r27 = (uint32)gpr(27);
					for (unsigned n = 0; n < 8; ++n) {
						const uint32 addr = call.base + n * 0x10u;
						call.word[n] = ns_step_backed_address(addr)
						        ? vm_read_memory_4(addr) : 0xffffffffu;
					}
					s_step_ace_call_next = (s_step_ace_call_next + 1u)
					        % (sizeof(s_step_ace_call_ring) / sizeof(s_step_ace_call_ring[0]));
					if (s_step_ace_call_count
					        < sizeof(s_step_ace_call_ring) / sizeof(s_step_ace_call_ring[0]))
						s_step_ace_call_count++;
				}
				s_step_vector_last_pc = stat;
				ns_step_vector_history &h = s_step_vector_ring[s_step_vector_next];
				h.pc = stat;
				h.insn = insn;
				h.ea = ea;
				h.memword = is_lvewx && translated && ns_step_backed_address(ea)
				        ? vm_read_memory_4(ea & ~3u) : 0xffffffffu;
				h.vd = vd_vs;
				h.va = (insn >> 16) & 31u;
				h.vb = (insn >> 11) & 31u;
				h.vc = (insn >> 6) & 31u;
				for (unsigned lane = 0; lane < 4; ++lane) {
					h.field[lane] = vr(h.vd).w[lane];
					h.a[lane] = vr(h.va).w[lane];
					h.b[lane] = vr(h.vb).w[lane];
					h.c[lane] = vr(h.vc).w[lane];
					h.v2[lane] = vr(2).w[lane];
					h.v3[lane] = vr(3).w[lane];
					h.v7[lane] = vr(7).w[lane];
					h.v8[lane] = vr(8).w[lane];
				}
				s_step_vector_next = (s_step_vector_next + 1u)
				        % (sizeof(s_step_vector_ring) / sizeof(s_step_vector_ring[0]));
				if (s_step_vector_count < sizeof(s_step_vector_ring) / sizeof(s_step_vector_ring[0]))
					s_step_vector_count++;
			}
			/* Identity translation alone is not proof of physical backing.  ACE's
			 * vector reads legitimately use low memory (including zero), main RAM,
			 * and occasionally ROM; reject everything outside those actual maps. */
			const bool load_address_bad = is_lvewx
			        && (!translated || !ns_step_backed_address(ea));
			/* ACE materializes its four computed lookup addresses with stvx into
			 * the stack quartet later loaded by r6/r25/r26/r27.  Select that store
			 * by its destination rather than a schedule-dependent PC. */
			const bool lookup_store = is_stvx && ea >= sp + 0x50u && ea <= sp + 0x5cu;
			const bool store_value_bad = lookup_store
			        && (!ns_step_backed_address(vr(vd_vs).w[0])
			        || !ns_step_backed_address(vr(vd_vs).w[1])
			        || !ns_step_backed_address(vr(vd_vs).w[2])
			        || !ns_step_backed_address(vr(vd_vs).w[3]));
			const bool address_bad = load_address_bad || store_value_bad;
			if (!bad_only || address_bad) {
				if (bad_only && store_value_bad) {
					const unsigned call_capacity = sizeof(s_step_ace_call_ring)
					        / sizeof(s_step_ace_call_ring[0]);
					const unsigned call_oldest = (s_step_ace_call_next + call_capacity
					        - s_step_ace_call_count) % call_capacity;
					fprintf(stderr, "[STEP-CALLS] %u ACE loop entries before bad stvx\n",
					        s_step_ace_call_count);
					for (unsigned n = 0; n < s_step_ace_call_count; ++n) {
						const ns_step_ace_call &call = s_step_ace_call_ring[
						        (call_oldest + n) % call_capacity];
						fprintf(stderr,
						        "[STEP-CALL %08x] lr=%08x ctr=%08x sp=%08x base=%08x "
						        "r23=%08x r24=%08x r25=%08x r26=%08x r27=%08x "
						        "words=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
						        call.pc, call.lr, call.ctr, call.sp, call.base,
						        call.r23, call.r24, call.r25, call.r26, call.r27,
						        call.word[0], call.word[1], call.word[2], call.word[3],
						        call.word[4], call.word[5], call.word[6], call.word[7]);
					}
					const unsigned capacity = sizeof(s_step_vector_ring) / sizeof(s_step_vector_ring[0]);
					const unsigned oldest = (s_step_vector_next + capacity - s_step_vector_count) % capacity;
					fprintf(stderr, "[STEP-VHIST] %u vector instructions before bad stvx\n",
					        s_step_vector_count);
					for (unsigned n = 0; n < s_step_vector_count; ++n) {
						const ns_step_vector_history &h = s_step_vector_ring[(oldest + n) % capacity];
						fprintf(stderr,
						        "[STEP-VHIST %08x] insn=%08x ea=%08x memword=%08x "
						        "vd=%u va=%u vb=%u vc=%u "
						        "field=%08x,%08x,%08x,%08x "
						        "a=%08x,%08x,%08x,%08x b=%08x,%08x,%08x,%08x "
						        "c=%08x,%08x,%08x,%08x v2=%08x,%08x,%08x,%08x "
						        "v3=%08x,%08x,%08x,%08x v7=%08x,%08x,%08x,%08x "
						        "v8=%08x,%08x,%08x,%08x\n",
						        h.pc, h.insn, h.ea, h.memword, h.vd, h.va, h.vb, h.vc,
						        h.field[0], h.field[1], h.field[2], h.field[3],
						        h.a[0], h.a[1], h.a[2], h.a[3],
						        h.b[0], h.b[1], h.b[2], h.b[3],
						        h.c[0], h.c[1], h.c[2], h.c[3],
						        h.v2[0], h.v2[1], h.v2[2], h.v2[3],
						        h.v3[0], h.v3[1], h.v3[2], h.v3[3],
						        h.v7[0], h.v7[1], h.v7[2], h.v7[3],
						        h.v8[0], h.v8[1], h.v8[2], h.v8[3]);
					}
				}
				s_step_hits++;
				fprintf(stderr, "[STEP %08x] ea=%08x r1=%08x r3=%08x r6=%08x r8=%08x r9=%08x "
				        "r23=%08x r25=%08x r26=%08x r27=%08x r31=%08x "
				        "sp50=%08x sp54=%08x sp58=%08x sp5c=%08x CR=%08x%s "
				        "vfield=%08x,%08x,%08x,%08x "
				        "v3=%08x,%08x,%08x,%08x v7=%08x,%08x,%08x,%08x "
				        "v8=%08x,%08x,%08x,%08x "
				        "v9=%08x,%08x,%08x,%08x v10=%08x,%08x,%08x,%08x\n",
				        stat, ea, sp, (uint32)gpr(3), (uint32)gpr(6), (uint32)gpr(8),
				        (uint32)gpr(9), (uint32)gpr(23), (uint32)gpr(25),
				        (uint32)gpr(26), (uint32)gpr(27), (uint32)gpr(31),
				        s50, s54, s58, s5c, cr().get(),
				        address_bad ? " ADDR_BAD" : "",
				        vr(vd_vs).w[0], vr(vd_vs).w[1], vr(vd_vs).w[2], vr(vd_vs).w[3],
				        vr(3).w[0], vr(3).w[1], vr(3).w[2], vr(3).w[3],
				        vr(7).w[0], vr(7).w[1], vr(7).w[2], vr(7).w[3],
				        vr(8).w[0], vr(8).w[1], vr(8).w[2], vr(8).w[3],
				        vr(9).w[0], vr(9).w[1], vr(9).w[2], vr(9).w[3],
				        vr(10).w[0], vr(10).w[1], vr(10).w[2], vr(10).w[3]);
			}
		}
	}
}

/* JIT block-entry containment probe: fires when a JIT block whose PC RANGE
 * [start, start+n_insns*4) CONTAINS a target/anchor executes. Most NK code runs
 * JIT-compiled, so WITHOUT this the anchors would falsely read 0 and the
 * fail-loud summary would cry DEAD when the instrument is fine. State is
 * block-entry granularity (not the exact mid-block PC). */
void powerpc_cpu::dtrace_block_entry_check(uint32 block_start_pc)
{
	if (!ns_dtrace_enabled())
		return;
    NsDtraceReceipt::count(s_dtrace_receipt.events[NS_DT_JIT_LEADER]);
    NsDtraceReceipt::count(s_dtrace_receipt.events[NS_DT_JIT_CONTAINS]);
    dtrace_count_anchor(block_start_pc,NS_DT_JIT_LEADER);
	int n = ppc_jit_aarch64_lookup_n_insns(block_start_pc);
	const uint32 span = (n > 0 ? (uint32)n : 1u) * 4u;
	const uint32 end = block_start_pc + span;   /* exclusive */
	for (unsigned i = 0; i < DTRACE_NANCHORS; i++) {
		const uint32 st = s_dtrace_anchors[i].stat, rl = s_dtrace_anchors[i].reloc;
        if(st>=block_start_pc&&st<end) NsDtraceReceipt::count(s_dtrace_receipt.anchors[NS_DT_JIT_CONTAINS][i][0]);
        if(rl>=block_start_pc&&rl<end) NsDtraceReceipt::count(s_dtrace_receipt.anchors[NS_DT_JIT_CONTAINS][i][1]);
	}
	for (int i = 0; i < s_dtrace_ntargets; i++) {
		const uint32 p = s_dtrace_targets[i].pc, a = s_dtrace_targets[i].alt;
        if(p>=block_start_pc&&p<end) NsDtraceReceipt::count(s_dtrace_receipt.targets[NS_DT_JIT_CONTAINS][i][0]);
        if(a>=block_start_pc&&a<end) NsDtraceReceipt::count(s_dtrace_receipt.targets[NS_DT_JIT_CONTAINS][i][1]);
        if(p==block_start_pc||a==block_start_pc)
            dtrace_log_target(i,block_start_pc,NS_DT_JIT_LEADER,0);
	}
}

/* #436: v02.13 observer targets may be inside a compiled block, while the glue
 * callback deliberately accepts only exact measured entry PCs. Convert block
 * containment to the exact target at both mirrored JIT seams. */
static inline void ns_m18_v0213_interrupt_attach_block(uint32_t block_start_pc)
{
	const int n = ppc_jit_aarch64_lookup_n_insns(block_start_pc);
	const uint32_t end = block_start_pc +
	    (n > 0 ? (uint32_t)n : 1u) * 4u;
	/* Pass the complete compiled range. The exact-family closure still resolves
	 * its fixed ROM landmarks in glue, while the read-only ATA ledger can also
	 * recognize heap-relocated handler PCs learned at runtime. Pinning those PCs
	 * to a previous run would turn guest allocation variance into false absence. */
	ns_m18_v0213_interrupt_attach(block_start_pc, end);
}

/* #316 acceptance observer. The host AddBus scheduler is gone; this watches the
 * guest's real ATAManager TVector entry and accepts the measured version-2
 * kATAMgrAddATABus selector. Default-off and one predicted branch per JIT block
 * when disabled; no guest state is changed. */
static bool s_m18_ata_accept_seen_addbus = false;
struct ns_m18_ata_selector_observation {
	uint8 version;
	uint8 selector;
	uint32 pb;
	uint64 hits;
};
static ns_m18_ata_selector_observation s_m18_ata_selectors[32];
static unsigned s_m18_ata_selector_count = 0;
static uint64 s_m18_ata_selector_overflow = 0;
/* Bounded, read-only call/return chronology for the first post-AddBus manager
 * traffic.  The aggregate census above proves which selectors occurred, but it
 * cannot identify the first failed transition.  ATA.h's packed ataPBHeader
 * places result at +16, selector at +18 and device ID at +24; selector payloads
 * start at +48.  Capture both sides of the synchronous NativeATAMgr call so a
 * working-ROM control can be compared without inferring success from traffic. */
struct ns_m18_ata_call_observation {
	uint8 version;
	uint8 selector;
	uint16 result_before;
	uint16 result_after;
	uint32 pb;
	uint32 return_pc;
	uint32 emul_pc;
	uint32 emul_opcode;
	uint32 stack;
	uint32 ctr;
	uint32 ticks_before;
	uint32 device_id;
	uint32 r3_after;
	uint32 pb_before[32];
	uint32 payload_before[8];
	uint32 payload_after[8];
	bool returned;
};
static ns_m18_ata_call_observation s_m18_ata_calls[128];
static unsigned s_m18_ata_call_count = 0;
static uint64 s_m18_ata_call_overflow = 0;
static unsigned s_m18_ata_active[16];
static unsigned s_m18_ata_active_count = 0;
static void ns_m18_ata_accept_summary(void)
{
	fprintf(stderr, "[ATA-ACCEPT] NativeATAMgr selectors:");
	for (unsigned i = 0; i < s_m18_ata_selector_count; ++i)
		fprintf(stderr, " v%u/0x%02x@%08x x%llu",
		        (unsigned)s_m18_ata_selectors[i].version,
		        (unsigned)s_m18_ata_selectors[i].selector,
		        s_m18_ata_selectors[i].pb,
		        (unsigned long long)s_m18_ata_selectors[i].hits);
	if (s_m18_ata_selector_overflow)
		fprintf(stderr, " (+%llu unclassified calls after 32 distinct pairs)",
		        (unsigned long long)s_m18_ata_selector_overflow);
	fprintf(stderr, "\n");
	fprintf(stderr, "[ATA-ACCEPT] NativeATAMgr chronology (%u calls):\n",
	        s_m18_ata_call_count);
	for (unsigned i = 0; i < s_m18_ata_call_count; ++i) {
		const ns_m18_ata_call_observation &call = s_m18_ata_calls[i];
		fprintf(stderr,
		        "[ATA-ACCEPT-CALL] #%u v%u/0x%02x pb=%08x dev=%08x "
		        "lr=%08x r24=%08x op=%08x r1=%08x ctr=%08x ticks=%08x "
		        "before=%d returned=%u after=%d r3=%d "
		        "payload-before=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x "
		        "payload-after=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
		        i + 1u, (unsigned)call.version, (unsigned)call.selector,
		        call.pb, call.device_id, call.return_pc,
		        call.emul_pc, call.emul_opcode, call.stack, call.ctr,
		        call.ticks_before,
		        (int16)call.result_before, call.returned ? 1u : 0u,
		        (int16)call.result_after, (int32)call.r3_after,
		        call.payload_before[0], call.payload_before[1],
		        call.payload_before[2], call.payload_before[3],
		        call.payload_before[4], call.payload_before[5],
		        call.payload_before[6], call.payload_before[7],
		        call.payload_after[0], call.payload_after[1],
		        call.payload_after[2], call.payload_after[3],
		        call.payload_after[4], call.payload_after[5],
		        call.payload_after[6], call.payload_after[7]);
		if ((i >= 84u && i < 96u) || call.selector == 0x98u) {
			fprintf(stderr, "[ATA-ACCEPT-PB] #%u +00..+7c=", i + 1u);
			for (unsigned word = 0; word < 32u; ++word)
				fprintf(stderr, "%s%08x", word ? "," : "",
				        call.pb_before[word]);
			fprintf(stderr, "\n");
		}
	}
	if (s_m18_ata_call_overflow)
		fprintf(stderr,
		        "[ATA-ACCEPT] chronology truncated after 128 calls (+%llu)\n",
		        (unsigned long long)s_m18_ata_call_overflow);
	if (s_m18_ata_active_count)
		fprintf(stderr,
		        "[ATA-ACCEPT] chronology has %u call(s) without an observed return\n",
		        s_m18_ata_active_count);
	fprintf(stderr, "[ATA-ACCEPT] summary native_addbus=%s\n",
	        s_m18_ata_accept_seen_addbus ? "PASS" : "FAIL");
}

static int s_m18_ata_accept_state = -1;   /* WP5 C1: file scope for the settle step */
static inline bool ns_m18_ata_accept_enabled(void)
{
	int &enabled = s_m18_ata_accept_state;
	if (enabled < 0) {
		const char *e = getenv("NS_M18_ATA_ACCEPT");
		enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		if (enabled)
			atexit(ns_m18_ata_accept_summary);
	}
	return enabled != 0;
}

static inline void ns_m18_ata_accept_block(powerpc_cpu *cpu, uint32 block_pc)
{
	/* Resolve synchronous returns before considering a new dispatcher entry.
	 * LR may land inside (rather than at the start of) a compiled caller block. */
	const int n = ppc_jit_aarch64_lookup_n_insns(block_pc);
	const uint32 block_end = block_pc + (n > 0 ? (uint32)n : 1u) * 4u;
	for (unsigned active = s_m18_ata_active_count; active > 0; --active) {
		const unsigned index = s_m18_ata_active[active - 1u];
		ns_m18_ata_call_observation &call = s_m18_ata_calls[index];
		if (block_pc <= call.return_pc && call.return_pc < block_end) {
			call.result_after = vm_read_memory_2(call.pb + 16u);
			call.r3_after = (uint32)cpu->gpr(3);
			for (unsigned word = 0; word < 8u; ++word)
				call.payload_after[word] =
				    vm_read_memory_4(call.pb + 48u + word * 4u);
			call.returned = true;
			for (unsigned move = active; move < s_m18_ata_active_count; ++move)
				s_m18_ata_active[move - 1u] = s_m18_ata_active[move];
			--s_m18_ata_active_count;
			break;
		}
	}

	/* Exact ROM-resident NativeATAMgr export TVectors.  The PEF loader records
	 * the v02.27 code offset 0x1ea0 at decoded PEF 0x1d2a20, the v02.13
	 * code offset 0x1fb0 at decoded PEF 0x1e1910, and the byte-identity-mapped
	 * v02.21 entry at 0x501e0310.  Omitting a versioned entry makes a zero-call
	 * census an instrument miss, not a sound absence claim.  This remains
	 * read-only acceptance telemetry. */
	if (block_pc != 0x501d4940u && block_pc != 0x501e3940u &&
	    block_pc != 0x501e0310u)
		return;
	const uint32 pb = (uint32)cpu->gpr(3);
	const uint8 version = (uint8)vm_read_memory_1(pb + 6);
	const uint8 selector = (uint8)vm_read_memory_1(pb + 18);
	if (s_m18_ata_call_count <
	    sizeof s_m18_ata_calls / sizeof s_m18_ata_calls[0]) {
		const unsigned index = s_m18_ata_call_count++;
		ns_m18_ata_call_observation &call = s_m18_ata_calls[index];
		memset(&call, 0, sizeof call);
		call.version = version;
		call.selector = selector;
		call.result_before = vm_read_memory_2(pb + 16u);
		call.result_after = call.result_before;
		call.pb = pb;
		call.return_pc =
		    (uint32)cpu->get_register(powerpc_registers::LR).i;
		call.emul_pc = (uint32)cpu->gpr(24);
		call.emul_opcode = (uint32)cpu->gpr(27);
		call.stack = (uint32)cpu->gpr(1);
		call.ctr =
		    (uint32)cpu->get_register(powerpc_registers::CTR).i;
		call.ticks_before = vm_read_memory_4(0x16au);
		/* Selector 0x98's version-3 private load PB keeps the target device at
		 * +116; +24 is zero and falsely labels a real device-1 load as master. */
		call.device_id =
		    (version == 3u && selector == 0x98u)
		        ? vm_read_memory_4(pb + 116u)
		        : vm_read_memory_4(pb + 24u);
		for (unsigned word = 0; word < 32u; ++word)
			call.pb_before[word] = vm_read_memory_4(pb + word * 4u);
		for (unsigned word = 0; word < 8u; ++word) {
			call.payload_before[word] =
			    vm_read_memory_4(pb + 48u + word * 4u);
			call.payload_after[word] = call.payload_before[word];
		}
		if (s_m18_ata_active_count <
		    sizeof s_m18_ata_active / sizeof s_m18_ata_active[0])
			s_m18_ata_active[s_m18_ata_active_count++] = index;
	} else {
		++s_m18_ata_call_overflow;
	}
	unsigned i;
	for (i = 0; i < s_m18_ata_selector_count; ++i) {
		if (s_m18_ata_selectors[i].version == version &&
		    s_m18_ata_selectors[i].selector == selector) {
			++s_m18_ata_selectors[i].hits;
			break;
		}
	}
	if (i == s_m18_ata_selector_count) {
		if (i < sizeof s_m18_ata_selectors / sizeof s_m18_ata_selectors[0]) {
			s_m18_ata_selectors[i].version = version;
			s_m18_ata_selectors[i].selector = selector;
			s_m18_ata_selectors[i].pb = pb;
			s_m18_ata_selectors[i].hits = 1;
			++s_m18_ata_selector_count;
		} else {
			++s_m18_ata_selector_overflow;
		}
	}
	if (version == 2 && selector == 0x93 && !s_m18_ata_accept_seen_addbus) {
		s_m18_ata_accept_seen_addbus = true;
		fprintf(stderr,
		        "[ATA-ACCEPT] NativeATAMgr(AddATABus) guest call pc=%08x "
		        "pb=%08x version=%u selector=0x%02x ticks=%08x\n",
		        block_pc, pb, (unsigned)version, (unsigned)selector,
		        vm_read_memory_4(0x16au));
	}
}
#endif /* SHEEPSHAVER */

static inline bool ns_m18_instruction_arena_pc(uint32 value)
{
	return value >= 0x68000000u && value < 0x68100000u;
}

static inline bool ns_m18_arena_jit_postpublish_enabled(void)
{
	static int enabled = -1;
	if (__builtin_expect(enabled < 0, false)) {
		/* Default ON since 2026-09-30 (maintainer: flip on, investigate after;
		 * #2162). Pre-registered off/on matrix on Photoshop VM-on: READY
		 * 205.9-210.7 s vs 274.4-280.8 s (6/6). KNOWN RISK, not fixed here: both
		 * routes then run into #2043's post-READY wild 68k PC. Off shows it as
		 * error 10 (5/5); on as a guest address/bus error (4/6) or a host SIGSEGV
		 * when the wild fetch lands past RAM end (2/6). The literal 0 restores
		 * the interpreted arena. */
		const char *e = getenv("NS_JIT_ARENA_POSTPUBLISH");
		enabled = (e && e[0] == '0') ? 0 : 1;
		if (enabled) {
			fprintf(stderr, "[ARENA-JIT] post-publish arena execution routed to legacy JIT compiler\n");
			fflush(stderr);
		} else {
			fprintf(stderr, "[ARENA-JIT] post-publish arena JIT route disabled (NS_JIT_ARENA_POSTPUBLISH=0)\n");
			fflush(stderr);
		}
	}
	return enabled == 1;
}

/* ---- #1937/#1959 NS_FP_TBSTORE_WATCH, do_interpret side (contract: ns_fp_tbstore_watch.h) ----
 * WHY (technical): the interpreter's FP handler cannot tell whether do_interpret or a
 * decode-cache block called it, and #1959's wild 68k transfer (r24 -> 0, then the vector
 * table executed as code up to chk.w at 0x0e) runs in do_interpret's arena lane after the
 * VM shadow publishes.  This one per-instruction call, made only while armed, tags the
 * lane for the FP note and confirms T2 only when the DR emulator's 68k PC (r24) advances
 * from the vector table entry through the CHK at r24=0x10.  A healthy VM-on boot logged
 * 776696 high-to-low r24 edges, so an edge alone spends the only image at startup (#2040).
 * WHY (plain): say which engine ran a clock-shaped store, and freeze the machine the moment
 * the 68k emulator reaches the low-memory CHK, before its handler overwrites the evidence.
 * NOT covered: arena instructions the legacy JIT runs (pre-publish), so a T2 zero on a run
 * whose t2_arena_insns_checked is 0 is UNMEASURED.  ns_fptb_hook_t2 doubles as the armed
 * flag; off cost is the one pointer load at the call site. */
ns_fptb_t2_fn ns_fptb_hook_t2;
uint64_t ns_fptb_t2_arena_insns;
void ns_fptb_fill_snap(ns_fptb_cpu_snap *s, const powerpc_registers *r);   /* ppc-execute.cpp */
static uint32_t s_fptb_prev_r24;                  /* 0 initially; first high->low is only a candidate */
static uint32_t s_fptb_low_entry = NS_FPTB_R24_LOW; /* no pending vector-table entry */
static uint32_t s_fptb_r24_hist[NS_FPTB_R24_HIST];
static unsigned s_fptb_r24_hist_n;                /* total pushed; ring index = n % size */

static void ns_fptb_interp_observe(const powerpc_registers *r, uint32 pc)
{
	ns_fptb_lane_tag = ((uint64_t)NS_FPTB_LANE_INTERP << 32) | pc;
	if (!ns_m18_instruction_arena_pc(pc))
		return;
	++ns_fptb_t2_arena_insns;
	const uint32 r24 = r->gpr[24];
	const uint32 prev = s_fptb_prev_r24;
	if (r24 == prev)
		return;   /* the DR runs several PPC instructions per 68k word */
	if (ns_fptb_t2_match(prev, r24, &s_fptb_low_entry)) {
		uint32_t hist[NS_FPTB_R24_HIST];
		const unsigned n = s_fptb_r24_hist_n < NS_FPTB_R24_HIST ? s_fptb_r24_hist_n : NS_FPTB_R24_HIST;
		for (unsigned i = 0; i < n; ++i)
			hist[i] = s_fptb_r24_hist[(s_fptb_r24_hist_n - n + i) % NS_FPTB_R24_HIST];
		ns_fptb_cpu_snap snap;
		ns_fptb_fill_snap(&snap, r);
		ns_fptb_hook_t2(r24, prev, hist, n, &snap);
	}
	s_fptb_r24_hist[s_fptb_r24_hist_n++ % NS_FPTB_R24_HIST] = r24;
	s_fptb_prev_r24 = r24;
}


#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* ---------------------------------------------------------------------------
 * NS_IJIT_STATS - observational cost/composition instrument for the #1071
 * canonical immediate-use instruction lane. Default OFF; when off
 * every hook below costs one predictable branch on a cached int.
 *
 * It reports THREAD CPU time, not wall time. The per-dispatch clock reads
 * themselves can cost enough to perturb a hot cache-hit loop; sample them
 * with NS_IJIT_TIMING_SAMPLE_LOG2 while retaining exact count witnesses.
 * Counts (dispatches, words, repeat rate, all-ROM fraction) are contention-
 * immune outright.
 *
 * Lane declaration (hand-derived; lane-visibility-audit.py cannot see this):
 * hosted in powerpc_cpu::execute()'s do_instruction_jit loop only, gated on
 * getenv("NS_IJIT_STATS")=="1", never on ns_m18_block_observers_armed().  It
 * observes only; nothing it computes feeds any authority predicate.
 * ------------------------------------------------------------------------ */
/* NS_IJIT_CACHE_VERIFY=1 (default off, requires NS_IJIT_CACHE=1): on EVERY cache
 * hit, still run the full uncached session and byte-compare the freshly emitted
 * block against the retained one, aborting loudly on any mismatch.  In verify
 * mode the FRESH block is the one executed, so the arm is behaviourally the
 * uncached lane; it buys no speed and exists only to substantiate the claim that
 * a hit returns exactly what a fresh compile would produce. */
static int ns_ijit_cache_verify_armed(void)
{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	static int armed = -1;
	if (__builtin_expect(armed < 0, 0)) {
		const char *v = getenv("NS_IJIT_CACHE_VERIFY");
		armed = v && strcmp(v, "1") == 0 ? 1 : 0;
	}
	return armed;
#else
	return 0;
#endif
}

static uint64_t ns_ijit_verify_checked = 0;

static int ns_ijit_stats_armed(void)
{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
	static int armed = -1;
	if (__builtin_expect(armed < 0, 0)) {
		const char *v = getenv("NS_IJIT_STATS");
		armed = v && strcmp(v, "1") == 0 ? 1 : 0;
	}
	return armed;
#else
	return 0;
#endif
}

/* #1164: retain exact dispatch counters while sampling the expensive CPU clock.
 * A fixed-seed xorshift avoids a 1-in-N ordinal's alias with a guest loop.
 * The choice is made before the timed span; rejected samples read no clock. */
static unsigned ns_ijit_timing_sample_log2(void)
{
	static int log2 = -1;
	if (__builtin_expect(log2 < 0, 0)) {
		log2 = 0;
		const char *v = getenv("NS_IJIT_TIMING_SAMPLE_LOG2");
		if (v && *v) {
			char *end = NULL;
			const long parsed = strtol(v, &end, 10);
			if (!end || *end || parsed < 0 || parsed > 16) {
				fprintf(stderr, "[IJIT-PHASE] FATAL invalid NS_IJIT_TIMING_SAMPLE_LOG2=%s\n", v);
				abort();
			}
			log2 = (int)parsed;
		}
	}
	return (unsigned)log2;
}

static uint32_t ns_ijit_timing_sample_state = 0x495a31a5u;
static inline bool ns_ijit_timing_sample_pick(unsigned log2)
{
	if (!log2)
		return true;
	uint32_t x = ns_ijit_timing_sample_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	ns_ijit_timing_sample_state = x;
	return (x & ((1u << log2) - 1u)) == 0;
}

static inline uint64_t ns_ijit_cpu_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
		return 0;
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* 64K-entry direct-mapped witness of "have I dispatched this entry PC before".
 * A collision can only under-report repeats, so the reported repeat rate is a
 * LOWER bound on what a PC-keyed cache could reach. */
static uint32_t ns_ijit_pc_witness[1u << 16];
static uint64_t ns_ijit_stat_dispatches = 0;
static uint64_t ns_ijit_stat_repeats = 0;
static uint64_t ns_ijit_stat_words = 0;
static uint64_t ns_ijit_stat_all_rom = 0;
static uint64_t ns_ijit_stat_cache_hits = 0;
/* Compiled guest instructions retired, counted on BOTH the hit and the miss
 * path (ns_ijit_stat_words is probed records and is MISS-PATH ONLY). */
static uint64_t ns_ijit_stat_insns = 0;
static uint64_t ns_ijit_ns_begin = 0;
static uint64_t ns_ijit_ns_compile = 0;
static uint64_t ns_ijit_ns_finalize = 0;
static uint64_t ns_ijit_ns_execute = 0;
static uint64_t ns_ijit_ns_total = 0;

/* The VM shadow is a one-way publication. Keep the IJIT lane's cost in the
 * window where it actually ran: a boot-global total would let pre-publish
 * traffic certify a post-publish zero (#1300). This is IJIT only; the DR arena
 * and raw interpreter are deliberately outside this instrument. */
struct NsIjitPhaseCost {
	uint64_t dispatches, hits, lookup_attempts, bypasses, verify_hits;
	uint64_t fresh_paths, compile_attempts, compiled, entry_faults, completed;
	uint64_t selected_dispatches, transition_dropped;
	uint64_t timed_hits, timed_misses, timed_bypasses;
	uint64_t timed_verify_hits, timed_fresh, timed_faults, timed_completed;
	uint64_t begin_ns, lookup_ns, compile_ns, finalize_ns, execute_ns, total_ns;
};
static inline void ns_ijit_timing_sample_accept(
	NsIjitPhaseCost &s, bool cache_lookup_enabled, bool cache_hit,
	bool verify_hit, bool completed, uint64_t total_ns,
	uint64_t lookup_ns, uint64_t begin_ns, uint64_t compile_ns,
	uint64_t finalize_ns, uint64_t execute_ns)
{
	/* A selected dispatch becomes a timing denominator only after its
	 * terminal phase check. A crossing publish must not contaminate either
	 * phase's CPU buckets or outcome mix. */
	if (completed) ++s.timed_completed;
	else ++s.timed_faults;
	if (cache_hit) ++s.timed_hits;
	else {
		++s.timed_fresh;
		if (!cache_lookup_enabled) ++s.timed_bypasses;
		else if (verify_hit) ++s.timed_verify_hits;
		else ++s.timed_misses;
	}
	s.total_ns += total_ns;
	s.lookup_ns += lookup_ns;
	s.begin_ns += begin_ns;
	s.compile_ns += compile_ns;
	s.finalize_ns += finalize_ns;
	s.execute_ns += execute_ns;
}
static NsIjitPhaseCost ns_ijit_phase[2];
static uint64_t ns_ijit_shadow_flushes = 0;
static void ns_ijit_shadow_flush_note()
{
	if (__builtin_expect(ns_ijit_stats_armed() != 0, 0))
		++ns_ijit_shadow_flushes;
}

static void ns_ijit_phase_report(const char *why)
{
	const bool published = ns_m18_vm_shadow_active_flag != 0;
	for (unsigned phase = 0; phase != 2; ++phase) {
		const NsIjitPhaseCost &s = ns_ijit_phase[phase];
		if (s.dispatches == 0 || (phase == 1 && !published)) {
			fprintf(stderr, "[IJIT-PHASE] %s phase=%s NON-MEASUREMENT reason=%s "
			        "shadow_flushes_total=%llu\n", why,
			        phase ? "POST" : "PRE",
			phase == 1 && !published ? "no-shadow-publish" : "no-ijit-dispatch",
			        (unsigned long long)ns_ijit_shadow_flushes);
			continue;
		}
		const unsigned sample_log2 = ns_ijit_timing_sample_log2();
		if (sample_log2) {
			/* These sums are observations of selected dispatches, never phase
			 * totals. Keep exact counts and sampled denominators in one receipt. */
			const uint64_t resolved = s.timed_completed + s.timed_faults +
				s.transition_dropped;
			if (resolved > s.selected_dispatches) {
				fprintf(stderr, "[IJIT-PHASE] FATAL invalid sample accounting phase=%s\n",
				        phase ? "POST" : "PRE");
				abort();
			}
			const uint64_t accounted = s.begin_ns + s.lookup_ns + s.compile_ns +
				s.finalize_ns + s.execute_ns;
			fprintf(stderr, "[IJIT-PHASE] %s phase=%s dispatches=%llu hits=%llu "
			        "lookup_attempts=%llu lookup_misses=%llu bypasses=%llu "
			        "verify_hits=%llu fresh_paths=%llu compile_attempts=%llu "
			        "compiled=%llu entry_faults=%llu completed=%llu "
			        "cache_armed=%u verify_armed=%u shadow_flushes_total=%llu "
			        "timing_mode=sampled sample_log2=%u selected_dispatches=%llu "
			        "transition_dropped=%llu selected_unhandled=%llu "
			        "sampled_hits=%llu sampled_misses=%llu sampled_bypasses=%llu "
			        "sampled_verify_hits=%llu sampled_fresh=%llu "
			        "sampled_faults=%llu sampled_completed=%llu "
			        "sampled_handled_cpu_ns=%llu sampled_begin_ns=%llu "
			        "sampled_lookup_ns=%llu sampled_compile_ns=%llu "
			        "sampled_finalize_ns=%llu sampled_execute_ns=%llu "
			        "sampled_unattributed_ns=%llu "
			        "scope=ijit-only%s\n",
			        why, phase ? "POST" : "PRE",
			        (unsigned long long)s.dispatches, (unsigned long long)s.hits,
			        (unsigned long long)s.lookup_attempts,
			        (unsigned long long)(s.lookup_attempts - s.hits - s.verify_hits),
			        (unsigned long long)s.bypasses,
			        (unsigned long long)s.verify_hits,
			        (unsigned long long)s.fresh_paths,
			        (unsigned long long)s.compile_attempts,
			        (unsigned long long)s.compiled,
			        (unsigned long long)s.entry_faults,
			        (unsigned long long)s.completed,
			        (unsigned)newsheep::nkdr::internal::guest_instruction_jit_live_cache_enabled(),
			        (unsigned)ns_ijit_cache_verify_armed(),
			        (unsigned long long)ns_ijit_shadow_flushes, sample_log2,
			        (unsigned long long)s.selected_dispatches,
			        (unsigned long long)s.transition_dropped,
			        (unsigned long long)(s.selected_dispatches - resolved),
			        (unsigned long long)s.timed_hits,
			        (unsigned long long)s.timed_misses,
			        (unsigned long long)s.timed_bypasses,
			        (unsigned long long)s.timed_verify_hits,
			        (unsigned long long)s.timed_fresh,
			        (unsigned long long)s.timed_faults,
			        (unsigned long long)s.timed_completed,
			        (unsigned long long)s.total_ns,
			        (unsigned long long)s.begin_ns,
			        (unsigned long long)s.lookup_ns,
			        (unsigned long long)s.compile_ns,
			        (unsigned long long)s.finalize_ns,
			        (unsigned long long)s.execute_ns,
			        (unsigned long long)(s.total_ns > accounted ? s.total_ns - accounted : 0),
			        s.timed_completed || s.timed_faults ? "" :
			            " NON-MEASUREMENT reason=no-handled-timing-sample");
			continue;
		}
		const uint64_t accounted = s.begin_ns + s.lookup_ns + s.compile_ns +
			s.finalize_ns + s.execute_ns;
		fprintf(stderr, "[IJIT-PHASE] %s phase=%s dispatches=%llu hits=%llu "
		        "lookup_attempts=%llu lookup_misses=%llu bypasses=%llu verify_hits=%llu "
		        "fresh_paths=%llu compile_attempts=%llu compiled=%llu entry_faults=%llu "
		        "completed=%llu cache_armed=%u verify_armed=%u "
		        "shadow_flushes_total=%llu handled_cpu_ns=%llu begin_ns=%llu lookup_ns=%llu "
		        "compile_ns=%llu finalize_ns=%llu execute_ns=%llu "
		        "unattributed_ns=%llu scope=ijit-only\n",
		        why, phase ? "POST" : "PRE",
		        (unsigned long long)s.dispatches,
		        (unsigned long long)s.hits,
		        (unsigned long long)s.lookup_attempts,
		        (unsigned long long)(s.lookup_attempts - s.hits - s.verify_hits),
		        (unsigned long long)s.bypasses,
		        (unsigned long long)s.verify_hits,
		        (unsigned long long)s.fresh_paths,
		        (unsigned long long)s.compile_attempts,
		        (unsigned long long)s.compiled,
		        (unsigned long long)s.entry_faults,
		        (unsigned long long)s.completed,
		        (unsigned)newsheep::nkdr::internal::guest_instruction_jit_live_cache_enabled(),
		        (unsigned)ns_ijit_cache_verify_armed(),
		        (unsigned long long)ns_ijit_shadow_flushes,
		        (unsigned long long)s.total_ns,
		        (unsigned long long)s.begin_ns,
		        (unsigned long long)s.lookup_ns,
		        (unsigned long long)s.compile_ns,
		        (unsigned long long)s.finalize_ns,
		        (unsigned long long)s.execute_ns,
		        (unsigned long long)(s.total_ns > accounted ? s.total_ns - accounted : 0));
	}
	fflush(stderr);
}

static void ns_ijit_stats_report(const char *why)
{
	const uint64_t d = ns_ijit_stat_dispatches;
	if (!d)
		return;
	const uint64_t acct = ns_ijit_ns_begin + ns_ijit_ns_compile +
		ns_ijit_ns_finalize + ns_ijit_ns_execute;
	fprintf(stderr,
	        "[IJIT-STATS] %s dispatches=%llu repeats=%llu (%.2f%%) words=%llu "
	        "words_per_disp=%.2f all_rom_blocks=%llu (%.2f%%) insns=%llu insns_per_disp=%.2f\n",
	        why, (unsigned long long)d,
	        (unsigned long long)ns_ijit_stat_repeats,
	        100.0 * (double)ns_ijit_stat_repeats / (double)d,
	        (unsigned long long)ns_ijit_stat_words,
	        (double)ns_ijit_stat_words / (double)d,
	        (unsigned long long)ns_ijit_stat_all_rom,
	        100.0 * (double)ns_ijit_stat_all_rom / (double)d,
	        (unsigned long long)ns_ijit_stat_insns,
	        (double)ns_ijit_stat_insns / (double)d);
	{
		uint64_t chits = 0, cmiss = 0, cstale = 0;
		newsheep::nkdr::internal::guest_instruction_jit_live_cache_counters(
			&chits, &cmiss, &cstale);
		fprintf(stderr,
		        "[IJIT-STATS] %s cache hits=%llu (%.2f%%) misses=%llu stale=%llu "
		        "verify_checked=%llu\n",
		        why, (unsigned long long)ns_ijit_stat_cache_hits,
		        100.0 * (double)ns_ijit_stat_cache_hits / (double)d,
		        (unsigned long long)cmiss, (unsigned long long)cstale,
		        (unsigned long long)ns_ijit_verify_checked);
	}
	if (ns_ijit_timing_sample_log2()) {
		fprintf(stderr, "[IJIT-STATS] %s cpu_ns_per_disp=NON-MEASUREMENT "
		        "reason=sampled-timing see=IJIT-PHASE\n", why);
		fflush(stderr);
		return;
	}
	fprintf(stderr,
	        "[IJIT-STATS] %s cpu_ns_per_disp total=%.0f begin=%.0f compile=%.0f "
	        "finalize=%.0f execute=%.0f accounted=%.1f%%\n",
	        why,
	        (double)ns_ijit_ns_total / (double)d,
	        (double)ns_ijit_ns_begin / (double)d,
	        (double)ns_ijit_ns_compile / (double)d,
	        (double)ns_ijit_ns_finalize / (double)d,
	        (double)ns_ijit_ns_execute / (double)d,
	        ns_ijit_ns_total ? 100.0 * (double)acct / (double)ns_ijit_ns_total : 0.0);
	fflush(stderr);
}

static void ns_ijit_stats_atexit(void)
{
	ns_ijit_stats_report("atexit");
	ns_ijit_phase_report("atexit");
}
#endif

#ifdef SHEEPSHAVER
/* #1621 S1a (NS_M18_BLUE_VIEW=low, default off): the instruction-fetch half of
 * the static low-memory alias (rules: s1_lowmem_view.h).  IR=1 code below
 * 0x00c00000 is fetched through the alias (NATMEM_EMU) and may be cached (the
 * decode cache and the legacy JIT then hold ONLY IR=1 translations of low PCs);
 * IR=0 code there -- the PPC exception vectors, the Trampoline before the NK --
 * names the physical bytes of the same PCs, so it runs uncached in
 * do_interpret with a physical fetch.  Unarmed: one load of a zero flag per
 * dispatch, per decoded word and per uncached instruction. */
#include "s1_lowmem_view.h"
extern "C" volatile uint32_t ns_s1_low_armed;
extern "C" volatile uint32_t ns_xlate_static_low_end;
extern "C" volatile uint32_t ns_s1_cache_flush_pending;
static uint64_t s_s1_fetch_diverts, s_s1_fetch_alias_words, s_s1_flushes;
static inline bool ns_s1_fetch_phys_low(uint32 pc, uint32 msr)
{
	return __builtin_expect(ns_s1_low_armed != 0, 0) && s1::fetch_bypasses_cache(pc, msr);
}
/* One instruction word for a cache fill or a raw fetch, by the rule above.  A
 * caller that has already diverted IR=0 low PCs passes IR=1's msr bit, so the
 * fill of a low block always comes through the alias. */
static inline uint32 ns_s1_fetch_word(uint32 pc, uint32 msr)
{
	if (__builtin_expect(ns_s1_low_armed != 0, 0) && pc < s1::LOW_END) {
		if (msr & s1::MSR_IR) {
			++s_s1_fetch_alias_words;
			return __builtin_bswap32(*(volatile uint32 *)(uintptr_t)(ns_m18_natmem_emu_base + pc));
		}
		return vm_phys_read_memory_4(pc);
	}
	return vm_read_memory_4(pc);
}
/* PPC-LE (NS_PPC_LE_MODEL; docs/PPC-LE-MODE.md).  MSR[LE]=1 code runs ONLY in the
 * uncached do_interpret loop: it fetches at PC^4 there, and no PC-keyed cache (decode
 * cache, legacy JIT, canonical A64 lane, ijit translation cache) is keyed by LE, so
 * none of them may run or record LE code.  Every dispatcher edge that can reach a
 * cache or the JIT tests the bit first and diverts, reusing the S1 divert/rejoin flag
 * (the rejoin at the end of do_interpret waits for LE=0).  Compiled JIT code cannot
 * cross an LE transition: no compiled instruction writes MSR mid-block (mtmsr, rfi,
 * sc and taken traps all exit, ppc-jit.cpp "MSR hoist"), so a chained block always
 * runs under the MSR it was entered with, and every entry passes one of these tests.
 * Cost with LE=0: one bit test of the MSR per dispatch edge. */
extern "C" uint32 ns_ppc_le_fetch_pc;              /* ppc-le-mode.inc */
extern "C" volatile uint32 ns_ppc_le_munge;        /* ppc-le-mode.inc */
extern "C" void ns_ppc_le_fetch_stop(uint32 pc, uint32 msr) __attribute__((noreturn));
extern "C" void ns_ppc_le_fetch_note(uint32 pc, uint32 msr, uint32 opcode);
extern "C" uint64_t ns_ppc_le_diverts;              /* ppc-le-mode.inc (SUMMARY) */
#define NS_PPC_LE_DIVERT() do {                                                       \
	if (__builtin_expect((regs().msr & 1u) != 0, 0)) {                                \
		++ns_ppc_le_diverts;                                                          \
		s1_phys_interp = true;                                                        \
		goto do_interpret;                                                            \
	}                                                                                 \
} while (0)
/* #1621 S3 (NS_M18_XLATE=1, default off): the translation-safe decode cache.
 * WHY (technical).  The decode cache (my_block_cache) is keyed by EA alone, so on its own
 * it cannot tell an IR=1 block from an IR=0 block at the same PC, nor follow a PTE, BAT or
 * SR change that moves an IR=1 EA to another frame.  PR1 first sent every IR=1 instruction
 * to the uncached do_interpret loop instead; measured 2026-10-03 (#1621 pair 3) that lane
 * runs ~18.6 M PPC instructions/s and never reached the acceptance witness inside 360 s,
 * while the cached control reaches it at ~115 s.  So when XLATE is armed:
 *  1. every block records the translation it was decoded under (block_info xl_mode/xl_pa:
 *     IR=0 -> pa = ea; IR=1 -> the frame the ITLB names, or pa = ea in an aperture);
 *  2. every reuse of a block re-translates the current PC through the ITLB fast path
 *     (guest_xlate_fetch_pa) and compares (mode, pa): a mismatch drops that block and
 *     redecodes; a translation fault or an unserved frame runs the instruction uncached,
 *     where the existing canonical ISI branch delivers it exactly as before;
 *  3. an IR=1 block never crosses a 4 KiB page, so the one check at block entry covers
 *     every word in it (all words share one translation);
 *  4. a block also ends right after any instruction that can change the translation of
 *     the NEXT fetch (mtmsr, mtsr, mtsrin, mtspr SDR1/BAT; tlbie/tlbia already end blocks
 *     as CFLOW_TRAP), so a decoded tail never runs under a translation it was not fetched
 *     under -- the uncached lane re-translates every instruction, and this keeps parity;
 *  5. a guest/host mapping change (ns_xlate_flush, tlbia, tlbie) sets
 *     ns_xlate_dcache_flush_pending, and the next gate consults it BEFORE any check and
 *     invalidates the whole decode cache (invalidate_cache(), the path decode-cache
 *     overflow and S1a activation use).  Whole-cache for tlbie too: a tlbie names a TLB
 *     congruence class, not one EA, and the per-lookup pa check above is what makes reuse
 *     exact; the invalidation only bounds how long stale blocks stay resident.
 * WHY (plain).  Run cached code again only if it would be read from the same physical
 * page under the same translation mode; otherwise decode it again or fall back.
 * Self-modifying code: icbi invalidates by EA (invalidate_cache_range) and, while armed, also
 * clears the same frame's other names (physical, arena alias) so a block cached under another
 * alias cannot outlive the icbi (#1621 S3 review gap 4, closed on the B-prime branch).
 * Deliberate limits: only the decode cache's depth-1 sites are covered (the legacy JIT,
 * compile_chain_block and the AArch64/ijit lanes are refused by the XLATE interlock and
 * are not made translation-safe here).  Unarmed (NS_M18_XLATE unset): each site costs one
 * load of ns_xlate_requested, and block_info's two extra fields are written and never
 * read. */
#include "guest_xlate.h"
#include "ns_restart_xlate_receipt.h"

extern "C" volatile uint32_t g_ns_boot_generation;
bool ns_newworld_restart_enabled();
static NsRestartXlateReceipt s_restart_xlate_receipt;

/* Sample the latches and both SDR1 owners without fetching guest memory. PML
 * remains independent evidence: CPU SDR1 alone cannot show what the walk saw. */
static void ns_restart_xlate_note(uint32_t generation, uint32_t msr,
                                  uint32_t cpu_sdr1, bool scope_isi)
{
	using namespace newsheep::nkdr::internal;
	paged_mmu_arch_state_t pml = {};
	const bool pml_present = pml_live_try_arch_state(&pml) != 0;
	const auto isi = guest_isi_live_admission_snapshot();
	fprintf(stderr, "[RESTART-XLATE] pid=%ld gen=%u site=scope-entry pc=%08x msr=%08x "
	        "cpu_sdr1=%08x pml_present=%u pml_sdr1=%08x xlate_requested=%u xlate_armed=%u "
	        "adapter_ready=%u s1_active=%u isi_scope=%u isi_xlate=%u isi_rom=%u "
	        "pre_sdr1_defers=%llu\n",
	        long(getpid()), generation, NsRestartXlateReceipt::trampoline_pc,
	        msr, cpu_sdr1, unsigned(pml_present), pml.sdr1, unsigned(ns_xlate_requested != 0),
	        unsigned(ns_xlate_armed != 0), unsigned(guest_xlate_adapter_ready()),
	        unsigned(ns_s1_low_armed != 0), unsigned(scope_isi), unsigned(isi.xlate_admitted),
	        unsigned(isi.rom_authorized), (unsigned long long)ns_xlate_pre_sdr1_defer_count());
	fflush(stderr);
}
enum {
	NS_XL_UNRECORDED = 0,   /* decoded while XLATE was not armed: never reused once armed */
	NS_XL_IR0 = 1,          /* MSR[IR]=0: pa = ea */
	NS_XL_IR1_MAPPED = 2,   /* MSR[IR]=1, translated by the guest's map: pa from the ITLB */
	NS_XL_IR1_APERTURE = 3  /* MSR[IR]=1 inside a design §2.4 aperture: served flat, pa = ea */
};
extern "C" uint32_t ns_xlate_dcache_flush_pending;   /* ppc-execute.cpp: bit0 flush_all, bit1 tlbie, bit2 icbi */
extern "C" void guest_xlate_pa_index_record(uint32_t pa_page, uint32_t ea_page);
extern "C" uint64_t ns_xlate_dcache_icbi_invalidations(void);
static uint64_t s_xl_dc_ir1_hits, s_xl_dc_ir0_hits, s_xl_dc_ir1_decoded, s_xl_dc_mismatch,
                s_xl_dc_uncached, s_xl_dc_page_ends, s_xl_dc_insn_ends, s_xl_dc_empty,
                s_xl_dc_inval, s_xl_dc_inval_flush, s_xl_dc_inval_tlbie,
                s_xl_dc_inval_icbi;
extern "C" uint64_t ns_xlate_dcache_icbi_invalidations(void) { return s_xl_dc_inval_icbi; }
extern "C" void ns_xlate_dcache_counts(uint64_t out[11])
{
	out[0] = s_xl_dc_ir1_hits;    out[1] = s_xl_dc_ir0_hits;   out[2] = s_xl_dc_ir1_decoded;
	out[3] = s_xl_dc_mismatch;    out[4] = s_xl_dc_uncached;   out[5] = s_xl_dc_page_ends;
	out[6] = s_xl_dc_insn_ends;   out[7] = s_xl_dc_empty;      out[8] = s_xl_dc_inval;
	out[9] = s_xl_dc_inval_flush; out[10] = s_xl_dc_inval_tlbie;
}
/* Rule 4 above: true for an instruction after which the next fetch may translate
 * differently.  Decoded from the raw word (primary 31; xo 146 mtmsr, 210 mtsr, 242 mtsrin,
 * 467 mtspr with SPR 25 = SDR1 or 528..543 = IBAT0U..DBAT3L), so it does not depend on the
 * decode table.  isync is not listed: by itself it changes no translation. */
static inline bool ns_xl_ends_block(uint32 op)
{
	if ((op >> 26) != 31u)
		return false;
	const uint32 xo = (op >> 1) & 0x3ffu;
	if (xo == 146u || xo == 210u || xo == 242u)
		return true;
	if (xo != 467u)
		return false;
	const uint32 spr = ((op >> 16) & 0x1fu) | ((op >> 6) & 0x3e0u);
	return spr == 25u || (spr >= 528u && spr <= 543u);
}
/* The (mode, pa) a block at `pc` must carry to run under `msr`.  False: this PC must run
 * uncached (the ITLB faulted or names a frame we cannot fetch from); do_interpret's
 * guest_xlate_fetch then reaches the canonical ISI branch, or the arena fail-stop. */
static inline bool ns_xl_expected_key(uint32 pc, uint32 msr, uint8 *mode, uint32 *pa)
{
	if ((msr & 0x20u) == 0) {
		if (ns_xl_is_ram_pc(pc) && pc >= 0x3000u && !(pc >= 0x00eff000u && pc < 0x01000000u))
			guest_xlate_pa_index_record(pc, pc);
		*mode = NS_XL_IR0;
		*pa = pc;
		return true;
	}
	uint32 xpa = 0;
	switch (guest_xlate_fetch_pa(pc, msr, &xpa)) {
	case GUEST_XLATE_OK:
		*mode = NS_XL_IR1_MAPPED;
		*pa = xpa;
		return true;
	case GUEST_XLATE_APERTURE:
		*mode = NS_XL_IR1_APERTURE;
		*pa = pc;
		return true;
	default:
		++s_xl_dc_uncached;
		return false;
	}
}
/* The gate every depth-1 decode-cache site calls while XLATE is requested.  With bi
 * non-NULL (a block about to be reused): 1 = run it, 0 = it was dropped (stale) and the
 * caller must redecode, -1 = run uncached.  With bi NULL (about to decode): 1 = decode
 * under the returned mode and pa, -1 = run uncached.  Requested but not yet armed
 * (pre-SDR1, #1621 Q9): IR=1 runs on today's cache, unchecked and recorded
 * NS_XL_UNRECORDED, exactly as PR1 served it; the first IR=1 dispatch here runs the
 * runtime interlock. */
int powerpc_cpu::ns_xlate_dcache_gate(block_info *bi, uint8 *mode, uint32 *pa)
{
	const uint32 cur_pc = (uint32)pc();
	const uint32 msr = (uint32)regs().msr;
	*mode = NS_XL_UNRECORDED;
	*pa = 0;
	if (!ns_xlate_armed &&
	    ((msr & 0x20u) == 0 || !ns_xlate_try_arm(msr, cur_pc, "fetch-dispatch")))
		return 1;
	if (__builtin_expect(ns_xlate_dcache_flush_pending != 0, 0)) {
		/* Several flushes between two dispatches coalesce into one invalidation; the
		 * per-cause counters say which kinds were pending, the TLB report says how many
		 * flushes there were. */
		const uint32 why = ns_xlate_dcache_flush_pending;
		ns_xlate_dcache_flush_pending = 0;
		++s_xl_dc_inval;
		if (why & 1u) ++s_xl_dc_inval_flush;
		if (why & 2u) ++s_xl_dc_inval_tlbie;
		if (why & 4u) ++s_xl_dc_inval_icbi;   /* review gap 4: icbi cross-alias */
		invalidate_cache();
		if (bi)
			return 0;   /* bi was just released with the rest of the cache */
	}
	if (!ns_xl_expected_key(cur_pc, msr, mode, pa))
		return -1;
	if (!bi)
		return 1;
	if (bi->xl_mode == *mode && bi->xl_pa == *pa) {
		if (*mode == NS_XL_IR0) ++s_xl_dc_ir0_hits; else ++s_xl_dc_ir1_hits;
		return 1;
	}
	/* Stale: decoded under another IR bit, another frame, or before arming.  Drop it so the
	 * redecode below is the only block for this EA (find() returns the first match).  The
	 * lazy allocator keeps a released block's fields readable, which the executor relies on
	 * for icbi's self-invalidation too. */
	++s_xl_dc_mismatch;
	my_block_cache.remove_from_lists(bi);
	my_block_cache.delete_blockinfo(bi);
	return 0;
}
/* ---- #3008 NS_DECODE_CACHE_STALE_CENSUS (default off) -----------------------------------
 * WHAT: at every decode-cache block entry (the top of the cached executor's block loop,
 * which both the decode/lookup edge and the block-to-block edge reach), compare each word
 * the block was decoded from with the word now in guest memory, read the way the decoder
 * read it.  A block with any differing word is a stale entry, classified by its first
 * differing word:
 *   after_flush  a committed invalidation (isync, a discontiguous icbi, a host range such as
 *                MakeExecutable, an XLATE alias page) covered that word after the block was
 *                decoded, yet the block is still cached: the #3008 defect class;
 *   pending_icbi the guest has icbi'd the word but not yet committed it (no isync yet):
 *                architecturally allowed to run old code;
 *   no_icbi      nothing invalidated the word since the block was decoded: the guest wrote
 *                code without flushing it (guest behaviour, not this defect);
 *   unknown      more than DCS_RING committed ranges since the block was decoded.
 * Also counts the invalidation cost: committed ranges by source kind, blocks examined by
 * block_cache::clear_range (its return value), the largest single call, and decoded blocks
 * cut at DECODE_MAX_INSNS (when the tree has that cap).
 * WHY: #3008 found decode-cache blocks that end inside an icbi'd line surviving it (#3006,
 * recompiler armed).  Whether that ever bit the supported product arm was unmeasured.
 * Plain terms: count how often cached code no longer matches memory, and why.
 * COST: off, one predicted-not-taken test of a static bool per block entry, per decoded
 * block and per committed range; read once, in init_decode_cache.  On, every word of every
 * block entry is re-read: a diagnostic, not a timing run.  Changes no execution.
 * NOT ESTABLISHED: divergence (a stale word can compute the same result); blocks run by
 * paths other than this loop (do_interpret is uncached; the JIT has its own range kill);
 * blocks whose decoded array holds extra entries (flight recorder, dump state) are counted
 * unmeasured, not checked. */
static bool s_dcs_on = false;
static uint64_t s_dcs_entries, s_dcs_words, s_dcs_unmeasured, s_dcs_stale,
                s_dcs_after_flush, s_dcs_pending_icbi, s_dcs_no_icbi, s_dcs_unknown;
static uint64_t s_dcs_ranges, s_dcs_range_kind[3], s_dcs_visits, s_dcs_visits_max;
static uint64_t s_dc_span_capped;   /* blocks cut at DECODE_MAX_INSNS (#3008), counted always */
static uint32 s_dcs_seq;
enum { DCS_RING = 4096, DCS_DETAIL = 8 };
static struct { uint32 lo, hi, seq; } s_dcs_ring[DCS_RING];

static void ns_dcs_report(void)
{
	/* Printed when armed, and also if anything was counted while unarmed: a census that
	 * counts when off then shows armed=0 instead of hiding it. */
	if (!s_dcs_on && !s_dcs_entries && !s_dcs_ranges)
		return;
	fprintf(stderr, "[DCACHE-STALE-CENSUS] armed=%d block_entries=%llu words_checked=%llu "
	        "unmeasured=%llu stale_entries=%llu stale_after_flush=%llu stale_pending_icbi=%llu "
	        "stale_no_icbi=%llu stale_unknown=%llu ranges=%llu ranges_isync=%llu "
	        "ranges_icbi=%llu ranges_host=%llu clear_range_visits=%llu clear_range_max=%llu "
	        "capped_blocks=%llu\n",
	        s_dcs_on ? 1 : 0, (unsigned long long)s_dcs_entries,
	        (unsigned long long)s_dcs_words, (unsigned long long)s_dcs_unmeasured,
	        (unsigned long long)s_dcs_stale, (unsigned long long)s_dcs_after_flush,
	        (unsigned long long)s_dcs_pending_icbi, (unsigned long long)s_dcs_no_icbi,
	        (unsigned long long)s_dcs_unknown, (unsigned long long)s_dcs_ranges,
	        (unsigned long long)s_dcs_range_kind[1], (unsigned long long)s_dcs_range_kind[2],
	        (unsigned long long)s_dcs_range_kind[0], (unsigned long long)s_dcs_visits,
	        (unsigned long long)s_dcs_visits_max, (unsigned long long)s_dc_span_capped);
	fflush(stderr);
}

/* A committed range (source_kind: 0 host, 1 isync, 2 discontiguous icbi) and what
 * clear_range examined for it. */
static void ns_dcs_note_range(uint32 lo, uint32 hi, uint32 kind, uint32 visits)
{
	++s_dcs_seq;
	s_dcs_ring[s_dcs_seq % DCS_RING].lo = lo;
	s_dcs_ring[s_dcs_seq % DCS_RING].hi = hi;
	s_dcs_ring[s_dcs_seq % DCS_RING].seq = s_dcs_seq;
	++s_dcs_ranges;
	++s_dcs_range_kind[kind < 3 ? kind : 0];
	s_dcs_visits += visits;
	if (visits > s_dcs_visits_max)
		s_dcs_visits_max = visits;
}

/* The word at `addr` as the decoder read it for this block (fill comment at the decode
 * loop): through the frame for an XLATE IR=1 mapped block, else ns_s1_fetch_word's rule
 * without its alias counter. */
static inline uint32 ns_dcs_word(const powerpc_block_info *bi, uint32 addr)
{
	if (bi->xl_mode == NS_XL_IR1_MAPPED)
		return vm_phys_read_memory_4(bi->xl_pa + (addr - (uint32)bi->pc));
	if (__builtin_expect(ns_s1_low_armed != 0, 0) && addr < s1::LOW_END)
		return __builtin_bswap32(*(volatile uint32 *)(uintptr_t)(ns_m18_natmem_emu_base + addr));
	return vm_read_memory_4(addr);
}

static void ns_dcs_check(const powerpc_block_info *bi, uint32 pend_lo, uint32 pend_hi)
{
	++s_dcs_entries;
	const uint32 n = (uint32)(bi->end_pc - bi->pc) / 4u + 1u;
	if ((uint32)bi->size != n) {
		++s_dcs_unmeasured;
		return;
	}
	for (uint32 k = 0; k < n; ++k) {
		const uint32 addr = (uint32)bi->pc + 4u * k;
		const uint32 now = ns_dcs_word(bi, addr);
		++s_dcs_words;
		if (now == bi->di[k].opcode)
			continue;
		++s_dcs_stale;
		const char *cls = "no_icbi";
		const uint32 oldest = s_dcs_seq >= DCS_RING ? s_dcs_seq - DCS_RING + 1 : 1;
		bool found = false;
		for (uint32 s = s_dcs_seq; s > bi->census_seq && s >= oldest; --s) {
			if (addr >= s_dcs_ring[s % DCS_RING].lo && addr < s_dcs_ring[s % DCS_RING].hi) {
				found = true;
				break;
			}
		}
		if (found) {
			++s_dcs_after_flush; cls = "after_flush";
		} else if (bi->census_seq + 1 < oldest) {
			++s_dcs_unknown; cls = "unknown";
		} else if (addr >= pend_lo && addr < pend_hi) {
			++s_dcs_pending_icbi; cls = "pending_icbi";
		} else {
			++s_dcs_no_icbi;
		}
		if (s_dcs_stale <= DCS_DETAIL)
			fprintf(stderr, "[DCACHE-STALE-CENSUS] stale #%llu block=%08x-%08x word=%08x "
			        "decoded=%08x memory=%08x class=%s xl_mode=%u decoded_seq=%u seq=%u "
			        "entries=%llu\n", (unsigned long long)s_dcs_stale, (uint32)bi->pc,
			        (uint32)bi->end_pc, addr, bi->di[k].opcode, now, cls, (unsigned)bi->xl_mode,
			        bi->census_seq, s_dcs_seq, (unsigned long long)s_dcs_entries);
		return;   /* one classification per stale entry: its first differing word */
	}
}

extern "C" void ns_s1_fetch_report(uint64_t *diverts, uint64_t *alias_words)
{
	*diverts = s_s1_fetch_diverts;
	*alias_words = s_s1_fetch_alias_words;
}
#endif
/* ---- WP5 C1 (#2927): dispatch observer mask -------------------------------
 * The contract (what a bit means, who sets and who clears it, how to add an
 * observer) is in ns_dispatch_observe.h.  Every bit starts set, so the first
 * dispatches run the original observer code, which resolves each lazy latch
 * exactly where it always did; the settle step then clears the bits whose
 * latches resolved off.  A product boot with no observer requested therefore
 * reaches mask zero within its first few dispatches (the [DISPATCH-OBSERVE]
 * line at [READY] reports the value and how many dispatches went cold). */
extern "C" volatile uint64_t g_dispatch_observe_mask = NS_DOBS_INITIAL;
extern "C" void ns_dispatch_observe_arm(uint64_t bits)
{
	__atomic_fetch_or(&g_dispatch_observe_mask, bits, __ATOMIC_SEQ_CST);
}
/* #2927 C4 stage 2: read-only export of the word's address for the JIT's inline indirect
 * lookup (ppc-jit.cpp emit_indirect_lookup).  Its generated code loads the word on every
 * probe, so an observer armed after a block was compiled still makes that block's indirect
 * exits return here.  Nothing outside this file writes the word. */
extern "C" const volatile uint64_t *ns_dispatch_observe_mask_addr(void)
{
	return &g_dispatch_observe_mask;
}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* Latches that were function-statics inside the dispatch sites; moved to file
 * scope unchanged (-1 = not yet resolved) so the settle step can read them.
 * Index 0 is site 1, index 1 the block-to-block fast edge: each site keeps
 * its own latch, as before. */
static int s_dobs_iwin[2] = { -1, -1 };
static int s_dobs_snap[2] = { -1, -1 };
static bool s_dobs_chain_log_enabled = false;
static bool s_dobs_chain_log_checked = false;
static int jit_verify_enabled = -1;
static uint64_t s_dispatch_observe_cold = 0;   /* dispatches that took the cold path */
/* NS_DISPATCH_OBSERVE_FORCE=1 (default off): keep the cold path on every
 * dispatch, whatever the observers' states, so a forced run can be compared
 * with a normal one (same guest counters expected; more host instructions).
 * Read at static init so the switch is decided before the first dispatch and
 * the settle step itself never parses the environment. */
static int s_dispatch_observe_forced = 0;
namespace {
struct NsDispatchObserveStaticInit {
	NsDispatchObserveStaticInit() {
		const char *e = getenv("NS_DISPATCH_OBSERVE_FORCE");
		s_dispatch_observe_forced = e && strcmp(e, "1") == 0;
		if (s_dispatch_observe_forced)
			fprintf(stderr, "[DISPATCH-OBSERVE] FORCED: NS_DISPATCH_OBSERVE_FORCE=1, the cold "
			        "observer path runs on every JIT block dispatch (self-check, not a speed arm)\n");
		else if (e && *e && strcmp(e, "0") != 0)
			fprintf(stderr, "[DISPATCH-OBSERVE] NOT-FORCED: unrecognised NS_DISPATCH_OBSERVE_FORCE='%s' "
			        "(expected 1)\n", e);
	}
};
static NsDispatchObserveStaticInit s_dispatch_observe_static_init;
}

// Observe native state at the C dispatch boundary while a trial entry is pending.
static inline void ns_wp4_ext_observe_native(const powerpc_registers *regs, uint32 pc, int depth)
{
	if (wp4_ext_trial::active)
		wp4_ext_trial::instruction(regs, pc, depth, "native");
}

/* Which observers could act now: one side-effect-free read per bit of the
 * same state its inline test read before WP5 C1.  "Could act" includes a
 * latch that has not resolved yet (-1), so evaluation timing is unchanged.
 * Deliberately conservative: an observer whose env gate is set keeps its bit
 * for the whole run even while its own runtime condition is false (for
 * example POST-MR waiting for ROM admission, or a probe whose cap is spent),
 * because only the original code knows when that condition changes.  It does
 * NOT call any gate function: calling one could resolve a latch earlier than
 * the original code did. */
static uint64_t ns_dispatch_observe_peek(void)
{
	uint64_t m = 0;
	if (s_ijit_owner_runtime_state != 0) m |= NS_DOBS_IJIT;
	if (s_dobs_iwin[0] != 0 || s_dobs_iwin[1] != 0) m |= NS_DOBS_IWIN;
	if (jit_verify_enabled != 0) m |= NS_DOBS_JIT_VERIFY;
	if (ns_fl_fetch_on != 0) m |= NS_DOBS_FL_FETCH;
	if (ns_q7_on != 0) m |= NS_DOBS_Q7;
	if (!s_dobs_chain_log_checked || s_dobs_chain_log_enabled) m |= NS_DOBS_CHAIN_LOG;
	if (s_seed_count != 0) m |= NS_DOBS_SEED;
	if (s_dobs_snap[0] != 0 || s_dobs_snap[1] != 0) m |= NS_DOBS_SNAPSHOT;
	if (s_m18_block_observers_state != 0) m |= NS_DOBS_BLOCK_OBS;
	if (g_pk_block_hook_state != 0) m |= NS_DOBS_PK;
	if (s_bombpc_state != 0) m |= NS_DOBS_BOMBPC;
	if (s_mixedmode_resume_pending) m |= NS_DOBS_MIXEDMODE;
	if (s_m18_xcur_join_armed != 0) m |= NS_DOBS_XCUR;
	if (s_probe68k_state != 0) m |= NS_DOBS_PROBE68K;
	if (s_nm_trace_state != 0) m |= NS_DOBS_NM_TRACE;
	if (s_jsrl_state != 0) m |= NS_DOBS_JSRL;
	if (s_fw_state != 0) m |= NS_DOBS_FW;
	if (s_dw_state != 0) m |= NS_DOBS_DW;
	if (s_vh_state != 0) m |= NS_DOBS_VH;
	if (s_vmcs_state != 0) m |= NS_DOBS_VMCS;
	if (s_boot_phase_68k_state != 0) m |= NS_DOBS_BOOT_PHASE;
	if (s_iring_enabled != 0) m |= NS_DOBS_IRING;
	if (s_m18_ata_accept_state != 0) m |= NS_DOBS_ATA_ACCEPT;
	if (s_runtime_pc_enabled_state != 0) m |= NS_DOBS_RUNTIME_PC;
	if (s_probe_count != 0) m |= NS_DOBS_PROBE_PC;
	if (wp4_ext_trial::active) m |= NS_DOBS_WP4_EXT;
	if (wp4_dec_frame::pending_boundary) m |= NS_DOBS_WP4_DEC_FRAME;
    if (wp4_program_witness::active) m |= NS_DOBS_WP4_PROGRAM;
	if (jit_profile_enabled) m |= NS_DOBS_JIT_PROFILE;
	if (ns_icount_verify()) m |= NS_DOBS_ICOUNT_VERIFY;
	if (s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0 && !s_guest_ticks_route_abandoned) m |= NS_DOBS_GUEST_TICKS;
	if (s_dispatch_observe_forced) m |= NS_DOBS_FORCED;
	return m;
}

/* Clear the bits whose observers cannot act, at the end of a cold dispatch.
 * Clear first, then read again and restore anything that turned on in
 * between: with arming sites writing their state before setting their bit,
 * this order cannot drop an arm made on another thread.  Returns the mask it
 * left, so it is not a void dispatcher callee (lane-visibility-audit.py
 * classifies those as instruments). */
uint64_t ns_dispatch_observe_settle(void)
{
	const uint64_t on = ns_dispatch_observe_peek();
	__atomic_fetch_and(&g_dispatch_observe_mask, on, __ATOMIC_SEQ_CST);
	const uint64_t again = ns_dispatch_observe_peek();
	if (again & ~on)
		__atomic_fetch_or(&g_dispatch_observe_mask, again, __ATOMIC_SEQ_CST);
	return again;
}

/* The settle step costs about 40 loads and two atomic read-modify-writes.  On a
 * run with an observer armed every dispatch is cold, so settling each time made
 * armed runs dearer than before the mask (MEASURED: 1828 vs 1376 host
 * instructions per dispatch, L1-after vs L2-before, #2927).  Settle on the first
 * 256 cold dispatches, where lazy latches resolve, then on every 4096th.  Safe
 * because a late clear only costs speed: arming never waits for a settle. */
static uint64_t ns_dispatch_observe_settle_cold(void)
{
	const uint64_t n = s_dispatch_observe_cold;
	if (n > 256 && (n & 0xFFFu) != 0)
		return 0;
	return ns_dispatch_observe_settle();
}

/* #2927 C4 step 3a: does this dispatch take the cold observer path?  Every bit but one
 * means "an observer could act" and sends the dispatcher cold, as before.  The exception is
 * NS_DOBS_GUEST_TICKS alone while the latch still wants it: that bit asks GENERATED code to
 * return here (so the Ticks producer latch, which runs inline on the fast path below, sees
 * every block entry until it fires); the C path is already the latch's path, so going cold
 * would add the observer copy (~310 host instructions per dispatch, #2951) for nothing.
 * WHY this shape: post-latch the mask is zero and the first test short-circuits, so the hot
 * path keeps one compare-and-branch; the second test runs only while the mask is non-zero.
 * A STALE ticks bit (set by a publication after the latch already fired, e.g. an in-process
 * restart re-running the ROM patch) fails the second test, goes cold, and the cold path's
 * settle clears it.  Plain terms: the bit can never get stuck and turn the jump cache off
 * for the rest of the run.  What it does NOT establish: anything about observers; with any
 * other bit set the dispatch is cold exactly as before. */
static inline __attribute__((always_inline)) bool ns_dispatch_observe_cold(uint64_t dobs)
{
	return __builtin_expect(dobs != 0, false) &&
	       !(dobs == NS_DOBS_GUEST_TICKS && s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0 &&
	         !s_guest_ticks_route_abandoned);
}

/* #2927 C4 3a follow-up: an arm whose published producer is never reached.
 *
 * WHY (technical): while the latch is unseen the route bit keeps every mask-reading probe
 * missing.  If the producer is published but never reached, that is the whole run: today the
 * jump cache is off (MEASURED by the reviewer: about +19.7% C dispatches, +8.1% host
 * instructions), and after stage 3b the whole arena saving would be lost.  Nothing said so.
 * WHY (plain): a boot that never hands the clock to the guest must not also run slowly and
 * silently.
 *
 * The bound: after NS_GUEST_TICKS_ROUTE_BOUND C dispatches with the latch unseen, the route
 * bit is abandoned (settle clears it, a WARN receipt says so).  The latch itself stays armed:
 * a later C-dispatched entry at the producer still fires it.
 * Under stage 3b (the arena jump cache, ppc-jit.cpp emit_indirect_lookup_arena), while the bit
 * is held every arena probe misses (reason mask), so every arena entry is a C dispatch exactly
 * as on main and the latch fires at main's point, counted in the same C dispatches.  Once the
 * bit is abandoned, arena entries become probe hits and the latch sees only the ~10% of arena
 * entries that still reach C: it is effectively DEAD, Ticks stay host-owned for the rest of
 * the run and the WARN is the only sign.  Abandoning changes nothing about the clock itself:
 * until the latch fires the unix60/mode68k host writers own Ticks.
 * Why 100M, re-justified for 3b: the bound is reached only by an arm whose producer is never
 * reached at all, and 3b does not move the latch point (the bit holds the arena on the C path
 * until it fires).  Observed latch points: 1.29M (OldWorld), 7.2-7.9M (9.2.1 heavy-finder,
 * 9.2.2 e2e lanes), 9.6-9.8M C dispatches (9.2.2 installed target), re-measured on every 3b
 * arm (the stage 3b PR); 100M is >10x the latest, and costs such an arm at most about a third
 * of a 9.2.2 boot's pre-3b C dispatches at the old rate before the jump cache resumes.
 * What it does NOT do: it does not release the bit at READY (a harness marker that not every
 * run has), it does not stop the latch, and it does not change any verdict.  NewClassic and
 * guest VM on are unmeasured.
 * Where the WARN prints: once when the bit is given up; at exit (registered by the first
 * 4096-dispatch check, so a run with fewer C dispatches has none, and it does not print on
 * _exit paths, which skip atexit); and at READY ONLY with NS_READY_CPU=1, because it rides the
 * [READY-WORK] receipt, which only that switch requests (emul_op.cpp ns_ready_cpu_receipt). */
#define NS_GUEST_TICKS_ROUTE_BOUND 100000000ull
extern "C" uint64_t ppc_jit_aarch64_ilk_miss_mask(void);   /* ppc-jit.cpp: probe misses, reason mask */
static __attribute__((noinline, cold)) void ns_guest_ticks_unfired_warn(const char *when, unsigned long long c)
{
	fprintf(stderr, "[GUEST-CLOCK] WARN latch-unfired when=%s producer_r24=%08x c_dispatches=%llu "
	        "probe_miss_mask=%llu route_bit=%s bound=%llu (producer published, never reached at a "
	        "C dispatch; the unix60/mode68k host writers still own Ticks)\n",
	        when, (unsigned)g_guest_ticks_instruction_r24, c,
	        (unsigned long long)ppc_jit_aarch64_ilk_miss_mask(),
	        s_guest_ticks_route_abandoned ? "abandoned"
	          : ((ns_dispatch_observe_load() & NS_DOBS_GUEST_TICKS) ? "held" : "clear"),
	        (unsigned long long)NS_GUEST_TICKS_ROUTE_BOUND);
	fflush(stderr);
}
static bool s_guest_ticks_exit_registered = false;
static void ns_guest_ticks_exit_report(void)
{
	if (s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0)
		ns_guest_ticks_unfired_warn("exit", ns_jit_c_dispatches_completed());
}
/* #2927 C4 stage 3b: how far apart in wall time the 4096-C-dispatch checks fall.
 * WHY (technical): the boot ladder, native_wire_poll, the timed RAM check and [READY-WORK] run
 * every 4096 C dispatches; the arena jump cache removes ~70% of C dispatches, so the same 4096
 * take longer.  This measures that spacing on the boot instead of assuming it stays under the
 * 100 ms those checks were written against (the audit's estimate: about 3.5x coarser).
 * WHY (plain): a check that runs "every so many dispatches" must still run often enough.
 * One clock read per 4096 C dispatches (the cadence's own guard reads it again; not shared, so
 * test_timed_ram_dump's extracted guard is untouched).  What it does NOT establish: the gaps
 * include time the CPU thread spends blocked or idle (disk waits, the guest idle loop), which
 * no dispatch rate changes; compare arms, not the absolute maximum.
 * WHY NO TIME FLOOR (decided in the stage 3b PR): every consumer of that check is a diagnostic
 * or a receipt -- the boot ladder (read-only, env-armed), and every >=5 s native_wire_poll
 * (nvram_native_wire.cpp: a diagnostics-only report), the timed RAM dump, NS_SEED_MEM, the stall
 * ring dump, the heartbeat, ns_boot_stall_check and HOT-PC sampling; beside it [READY-WORK], the
 * Ticks route bound and this receipt.  None writes guest state or completes device, NVRAM or stop
 * work (interrupts and device completions reach the CPU through spcflags, which every jump-cache
 * probe tests).  Measured with the arena probe on: worst spacing 99-117 ms while booting (load-
 * dependent; 111.5 ms on a review census boot), 43-52 ms in an idle Finder.  A future consumer with guest-visible effect must not rely on this cadence:
 * it needs a time-based trigger.  The READY line of this receipt prints the worst spacing so far. */
static double s_dclk_last = -1, s_dclk_max_gap = 0;
static uint64_t s_dclk_checks = 0, s_dclk_over_100ms = 0, s_dclk_over_1s = 0;
static bool s_dclk_exit_registered = false;
static void ns_dispatch_clock_report(const char *when)
{
	fprintf(stderr, "[DISPATCH-CLOCK] %s checks=%llu max_gap_ms=%.1f gaps_over_100ms=%llu gaps_over_1s=%llu "
	        "(wall time between consecutive 4096-C-dispatch checks; includes blocked/idle CPU-thread time)\n",
	        when, (unsigned long long)s_dclk_checks, s_dclk_max_gap * 1000.0,
	        (unsigned long long)s_dclk_over_100ms, (unsigned long long)s_dclk_over_1s);
}
static void ns_dispatch_clock_exit_report(void) { ns_dispatch_clock_report("exit"); }
/* Returns the largest gap so far (not a void dispatcher callee). */
static __attribute__((noinline)) double ns_dispatch_clock_note(double now)
{
	if (__builtin_expect(!s_dclk_exit_registered, 0)) {
		s_dclk_exit_registered = true;
		atexit(ns_dispatch_clock_exit_report);
	}
	if (s_dclk_last >= 0 && now >= s_dclk_last) {
		const double gap = now - s_dclk_last;
		if (gap > s_dclk_max_gap) s_dclk_max_gap = gap;
		s_dclk_over_100ms += gap > 0.1;
		s_dclk_over_1s += gap > 1.0;
	}
	s_dclk_last = now;
	++s_dclk_checks;
	return s_dclk_max_gap;
}
/* Every 4096 C dispatches while the latch is unseen (execute(), beside [READY-WORK]).
 * Returns the mask it left (not a void dispatcher callee). */
static __attribute__((noinline, cold)) uint64_t ns_guest_ticks_route_check(unsigned long long c)
{
	if (!s_guest_ticks_exit_registered) {
		s_guest_ticks_exit_registered = true;
		atexit(ns_guest_ticks_exit_report);
	}
	if (!s_guest_ticks_unseen || g_guest_ticks_instruction_r24 == 0 || s_guest_ticks_route_abandoned ||
	    c < NS_GUEST_TICKS_ROUTE_BOUND)
		return ns_dispatch_observe_load();
	s_guest_ticks_route_abandoned = true;
	const uint64_t left = ns_dispatch_observe_settle();
	ns_guest_ticks_unfired_warn("route-abandoned", c);
	return left;
}
#endif

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
/* NS_TEST_JIT_GUEST_CLOCK_LATCH fixture hooks (ppc-jit guest-clock-latch-fixture.inc).  No
 * dispatcher runs in that fixture, so these expose the real latch, the real settle and the real
 * cold-path predicate; nothing in production calls them. */
extern "C" void ns_test_guest_ticks_publish(uint32_t target, int reset)
{
	if (reset) {
		s_guest_ticks_unseen = true;
		s_guest_ticks_route_abandoned = false;
		s_guest_ticks_fires = 0;
		__atomic_store_n(&g_exc_consume_stats.ticks_guest60, 0u, __ATOMIC_RELAXED);
	}
	ns_publish_guest_ticks_producer(target);   /* the production publication (rom_patches.cpp) */
}
extern "C" void ns_test_guest_ticks_dispatch(uint32_t r24, uint32_t bpc)
{
	/* The latch the dispatcher reaches through ns_progress_hwm_record on both paths (that call
	 * itself is pinned by test_dispatch_observe_mask_source.py); called directly so the
	 * PROGRESS-HWM instrument keeps only its dispatcher call sites. */
	ns_guest_ticks_record(r24, bpc);
}
extern "C" uint64_t ns_test_dispatch_observe_settle(void) { return ns_dispatch_observe_settle(); }
extern "C" int ns_test_dispatch_observe_cold(uint64_t dobs) { return ns_dispatch_observe_cold(dobs); }
extern "C" void ns_test_guest_ticks_state(uint32_t *fires, uint32_t *guest60, int *unseen)
{
	*fires = s_guest_ticks_fires;
	*guest60 = __atomic_load_n(&g_exc_consume_stats.ticks_guest60, __ATOMIC_RELAXED);
	*unseen = s_guest_ticks_unseen;
}
extern "C" uint32_t ns_test_guest_ticks_target(void) { return g_guest_ticks_instruction_r24; }
/* the bound, as the dispatcher's 4096-dispatch check calls it; the fixture passes the count */
extern "C" uint64_t ns_test_guest_ticks_route_check(unsigned long long c) { return ns_guest_ticks_route_check(c); }
extern "C" unsigned long long ns_test_guest_ticks_route_bound(void) { return NS_GUEST_TICKS_ROUTE_BOUND; }
/* the exit report, called directly (atexit would run it only after the fixture restored state) */
extern "C" int ns_test_guest_ticks_exit_report(void)
{
	ns_guest_ticks_exit_report();
	return s_guest_ticks_exit_registered;
}
extern "C" int ns_test_guest_ticks_route_abandoned(int set)
{
	const int was = s_guest_ticks_route_abandoned;
	if (set >= 0) s_guest_ticks_route_abandoned = set != 0;
	return was;
}
extern "C" void ns_test_guest_ticks_restore(uint32_t target, int unseen, uint32_t guest60, uint32_t fires)
{
	s_guest_ticks_unseen = unseen != 0;
	s_guest_ticks_fires = fires;
	__atomic_store_n(&g_exc_consume_stats.ticks_guest60, guest60, __ATOMIC_RELAXED);
	ns_publish_guest_ticks_producer(target);   /* settle clears the bit again if unwanted */
}
#endif
void powerpc_cpu::execute(uint32 entry)
{
#ifdef SHEEPSHAVER
	const bool legacy_irq_return_hook = ns_wp3_line_witness::take_legacy_return();
#endif
	bool invalidated_cache = false;
#if PPC_DECODE_CACHE
	block_info *bi = NULL;
#endif
#ifdef SHEEPSHAVER
	/* #1621 S1a: true while this execute scope runs IR=0 low code uncached in
	 * do_interpret; the loop rejoins the cached dispatcher when the PC leaves
	 * that state (the #1882 nks_blue_interp pattern). */
	bool s1_phys_interp = false;
	bool emulop_stub_interp = false;   /* #2336: one F-line raise-stub slot diverted to do_interpret */
	/* #1621 S3: the translation key of the block being decoded or checked (see
	 * ns_xlate_dcache_gate).  Function scope so the gotos into pdi_execute and
	 * pdi_decode_entry cross no initialisation; written only while XLATE is requested. */
	uint8 xl_mode = 0;
	uint32 xl_pa = 0;
#endif
#ifdef SHEEPSHAVER
	/* #1621 S0 HLE lane: nested guest execution is not the handler's host work,
	 * so its accesses are not HLE accesses (same rule as the #1882 scope above).
	 * Unarmed: one load of a zero flag. */
	const uint32 fl_hle_scope_saved =
		__builtin_expect(ns_fl_hle_scope != 0, 0) ? ns_fl_hle_scope_suspend() : 0u;
	/* #1621 S3 PR1: likewise the NS_M18_XLATE HLE scope -- nested guest execution's
	 * accesses are the interpreter's own (translated by MSR), not the handler's. */
	const uint32 xl_hle_scope_saved =
		__builtin_expect(ns_xlate_hle_scope != 0, 0) ? ns_xlate_hle_scope_suspend() : 0u;
#endif
#ifdef SHEEPSHAVER
	/* NS_NESTED_STUCK_MS (sheepshaver_glue.cpp): record each nested level's
	 * caller PC, entry and start time so a DEFER_DEPTH poll can name a nested
	 * call that never returns.  Must run before pc() is overwritten, because
	 * the caller's PC is not saved anywhere this function can see.  Unarmed:
	 * one load of a zero word. */
	if (__builtin_expect(ns_nested_stuck_ms != 0, 0) && execute_depth >= 1)
		ns_nested_stuck_enter(execute_depth + 1, pc(), entry, gpr(24));
#endif
	pc() = entry;
	ScopedHostFpRoundingGuard fp_round_guard(*this, ScopedHostFpRoundingGuard::GuestEntry{});
#ifdef SHEEPSHAVER
	/* This is the committed hand-off PC, before either engine mutates state.
	 * Capturing earlier would confuse the caller's launch request with CPU state. */
	ns_chrp_transition_entry_observe(regs_ptr());
#endif
#ifdef SHEEPSHAVER
	/* The request-only live MMU facade may authenticate CPU state only while a
	 * concrete execute() scope owns it. This stack guard adds no CPU fields and
	 * makes re-entrant guest execution observable through a changing serial. */
	GuestDataMmuCpuExecutionScope guest_data_mmu_cpu_scope(this, regs_ptr());
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Make this cpu reachable from the JIT inline-interpreter-call bridge
	 * (ppc_jit_interp_one).  Single-threaded; nested execute() calls share the
	 * same cpu object, so re-assigning here is harmless. */
    // Arm before engine selection; unsupported canonical entry must not be silent.
    ns_timed_ram_arm();
	s_active_cpu = this;
	s_active_regs = regs_ptr();   /* NS_M18_PC_PROF: SIGPROF handler reads pc()/gpr[24] from here */
	gs_regs_ptr = regs_ptr();
	ns_ppc_active_cache_range_ptr = cache_range_addr();
	FILE *jit_trace_fp_for_cpu = NULL; /* set by trace block at pdi_execute, read by JIT gate */
#endif
	bool handoff_deferred_dcache = false;
	bool deferred_dcache = false;
#if PPC_EXECUTE_DUMP_STATE
	const bool dump_state = true;
#endif
	execute_depth++;
#ifdef SHEEPSHAVER
	if (__builtin_expect(execute_depth > 1 && wp4_ext_trial::active, false))
		wp4_ext_trial::context_nested();
#endif
	if (__builtin_expect(execute_depth == 1, true))
		ns_exec_depth_receipt_resolve();   /* #2975, NS_EXEC_DEPTH_RECEIPT (default off) */
	else if (__builtin_expect(s_exec_depth_receipt > 0, 0)) {
		++s_xd_nested_entries;
		if (execute_depth > s_xd_max_depth) s_xd_max_depth = execute_depth;
		if (execute_depth == 2) s_xd_nested_since_ns = ns_xd_now_ns();
	}
	/* #2967 NS_JIT_FLUSH_GAP_CENSUS (default off): this depth's frame record, so a request can
	 * tell generated code of the innermost execute() from code below a nested one. */
	if (__builtin_expect(ns_jit_flush_gap_on, false))
		ns_jit_flush_gap_note_execute(this, execute_depth, __builtin_frame_address(0));
#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Register before engine selection: no IJIT dispatch after a real publish
	 * must print NON-MEASUREMENT rather than leave an absent summary. */
	if (execute_depth == 1 && ns_ijit_stats_armed()) {
		static bool ijit_atexit_installed = false;
		if (!ijit_atexit_installed) {
			atexit(ns_ijit_stats_atexit);
			ijit_atexit_installed = true;
		}
	}
#endif
#ifdef SHEEPSHAVER
	/* Immutable for this execute scope; gate-off loops pay one predicted branch,
	 * never an observer call or environment lookup per guest boundary. */
	const bool nk_integrity_armed = ns_nk_integrity_enabled();
	/* Resolve receipt policy before any execution lane. Hot receipt hooks only
	 * consult this immutable mask and never inspect the environment. */
	if (__builtin_expect(execute_depth == 1, true))
		(void)ns_vm_postpublish_receipt_enabled_now();
	/* Parse and announce the boot-ladder selector even when a short run ends
	 * before its first one-second sample. No guest memory is read here. */
	if (__builtin_expect(execute_depth == 1, true))
		(void)ns_boot_ladder_enabled();
	/* Arm the interpreter store database before engine selection.  VM
	 * publication can later route the DR arena through the uncached interpreter
	 * loop, bypassing the decode-cache arming seam entirely. */
	if (__builtin_expect(execute_depth == 1, true))
		(void)store_tracedb_armed();
	if (__builtin_expect(execute_depth == 1, true))
		ns_nk_copy_entry_audit_init();
		ns_copy_call_observer_init();
	// Launch-latched even across repeated execute scopes; an unset value uses
	// an empty sentinel so init does not perform its optional getenv fallback.
	static const char * const ns_loader_read_setting=getenv("NS_LOADER_READ_OBSERVE");
	ns_loader_read_init(ns_loader_read_setting?ns_loader_read_setting:"");
	/* Pin the dispatch choice for this execute scope.  Intent is cached, but
	 * authority is sampled only after the CPU TLS owner exists.  Once admitted,
	 * every later uncertainty is a fatal canonical-fetch outcome rather than a
	 * downgrade to raw host memory. */
	const bool guest_isi_fetch_route =
		newsheep::nkdr::internal::guest_isi_live_route_enabled();
	if (execute_depth == 1 && entry == NsRestartXlateReceipt::trampoline_pc &&
	    ns_newworld_restart_enabled()) {
		const uint32_t gen = __atomic_load_n(&g_ns_boot_generation, __ATOMIC_ACQUIRE);
		if (s_restart_xlate_receipt.begin(gen, entry))
			ns_restart_xlate_note(gen, regs().msr, regs().sdr1, guest_isi_fetch_route);
	}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	const bool guest_instruction_jit_route =
		newsheep::nkdr::internal::guest_instruction_jit_live_route_enabled();
	if (__builtin_expect(execute_depth == 1, true) && guest_instruction_jit_route &&
	    classify_ijit_when_jit_disabled(jit_runtime_enabled(),
	        ns_m18_vm_shadow_active_flag != 0) == IjitUseJitAction::StartupRefusal) {
		fprintf(stderr,
		        "[GUEST-IJIT] REFUSED startup canonical route requested while NS_USE_JIT=0\n");
		fflush(stderr);
		exit(1);
	}
	if (__builtin_expect(execute_depth == 1, true))
		ns_chrp_relocated_entry_arm(guest_instruction_jit_route ? 1 : 0);
#else
	if (__builtin_expect(execute_depth == 1, true))
		ns_chrp_relocated_entry_arm(0);
#endif

	// NS_M18_DECODE_TRACE: force the parse-once init EAGERLY at startup so the
	// self-documenting enable banner prints and the fail-loud atexit LIVENESS
	// summary is registered EVEN IF no hook site ever executes (e.g. every target
	// runs JIT-compiled+chained via codegen.execute, blind to the block-entry and
	// decode-cache hooks). Without this, such a config yields TOTAL silence — the
	// exact misread ("marker-absent == measured-0") this instrument exists to make
	// impossible. With it, that config instead emits the loud "anchors 0× — DEAD
	// or wrong config" warning at exit. Zero cost when the gate is unset (cached
	// bool, single predicted-not-taken branch). See DIAGNOSTICS.md "probe blindness".
	if (__builtin_expect(execute_depth == 1, true))
		(void)ns_dtrace_enabled();
	// NS_M18_PAGED_READ: register the conditional atexit reader at startup — the twi
	// trap-seam trigger (ppc-execute.cpp:250) can be CLEARED by the [KDP+0x648]/CB
	// fixes, so without this the requested cells would be silently never read (the
	// "silent != measurement" misread this retrofit exists to kill). Zero cost when
	// the env is unset (cached bool, single predicted-not-taken branch).
	if (__builtin_expect(execute_depth == 1, true)) {
		ns_m18_paged_read_arm();
		// #1151: this WAS a dangling second statement under the `if` above -- harmless
		// only because arm() self-latches, but it ran at every execute() depth. Braced.
		ns_vm_page_census_arm();
		// #1300: eager-arm the per-selector $FE06 census so an armed run emits its
		// ARMED receipt and its VOID/NON-MEASUREMENT verdict even when the arena
		// block-entry lane never runs. Silence is never success.
		ns_vm_selector_census_arm();
		// #1300: NS_IJIT_FAULT_CLOCK. MUST follow the census arm -- it deliberately
		// owns no clock and refuses to arm unless the census has already zeroed one,
		// so that its t_ms and [VM-SEL-CENSUS]'s are the same clock in one boot.
		ns_ijit_fault_clock_arm();
	}
	// #1256: the same eager-arm retrofit for the three block-entry observers whose
	// parse AND atexit registration lived inside their own hook — NS_M18_REACH,
	// NS_M18_TRACE_68K and NS_PROBE_PC. All three are hosted in the JIT
	// block-entry observer bank; when that bank does not run (interpreter lane,
	// chained JIT, post-publish seams that stop compiling), they used to print
	// NOTHING: no arming receipt, no summary, no VOID line. "Target not reached",
	// "never armed" and "lane is dead" were one silence, and NS_M18_REACH's own
	// VOID positive control was hosted in the lane it exists to indict. Arming here
	// makes those three outcomes three different logs. Zero cost when unset (one
	// getenv apiece at depth 1, then a latched branch).
	if (__builtin_expect(execute_depth == 1, true)) {
		ns_m18_reach_arm();
		ns_m18_t68k_arm();
		ns_probe_pc_arm();
		/* #1951 NS_ICOUNT_EXACT: the interpreter lanes count from here; the JIT reads the
		 * same switch in ppc_jit_aarch64_init (idempotent), before its first compile. */
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ns_icount_arm_once(ppc_jit_aarch64_blocks_compiled());
		/* WP5 C1: the sampled verify wrapper sits on the dispatcher's cold path.
		 * Both arm calls run before the first dispatch today (initial mask is
		 * all set); arming here keeps a later arm visible.  Not in ns_icount.h:
		 * fixtures link that header without ppc-cpu.cpp's mask. */
		if (ns_icount_verify())
			ns_dispatch_observe_arm(NS_DOBS_ICOUNT_VERIFY);
#else
		ns_icount_arm_once(0);
#endif
	}
	// #374 S3/Q4: eager-arm the invalidation range observer so an armed run emits
	// a report even when no invalidation occurs. The report's RAM intersection is
	// the mandatory same-run positive control for any zero arena result.
	if (__builtin_expect(execute_depth == 1, true))
		ns_jit_invalidation_profile_init_once();
		// NS_M18_BLUE_CTX: arm the atexit blue-terminal-state dumper (S3 milestone-5).
		// Reliable (atexit + paged reader), read-only, default-OFF byte-identical.
		if (__builtin_expect(execute_depth == 1, true))
			ns_m18_blue_ctx_arm();
	// NS_M18_PC_SAMPLE: arm the atexit histogram dumper EAGERLY at startup so the
	// enable banner prints and the fail-loud "0 samples == BLIND, not measured-0"
	// summary is registered even if the hook never fires. Zero cost when unset.
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_pc_sample_arm();
	// NS_M18_PC_PROF: arm the ITIMER_PROF/SIGPROF time-based PC profiler (catches the
	// intra-block/interp/spin terminal state the block-entry sampler is blind to).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_prof_arm();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (__builtin_expect(execute_depth == 1, true) && ns_jit_exit_census_armed()) {
		static int s_exit_census_dump_reg = 0;
		if (!__atomic_exchange_n(&s_exit_census_dump_reg, 1, __ATOMIC_RELAXED)) {
			const char *e = getenv("NS_JIT_EXIT_CENSUS");
			NS_EXIT_DUMP(ns_jit_exit_census_dump);
			NS_EXIT_DUMP(ns_jit_exit_census_xlate_slow_dump);
			fprintf(stderr, "[JIT-EXIT-CENSUS] armed (NS_JIT_EXIT_CENSUS=%s): "
			        "why_before exit causes + FP slow + whole-block fallback census\n",
			        e ? e : "1");
		}
	}
#endif
	// NS_M18_ZONE_DUMP: arm the NON-PERTURBING atexit system-zone/free-block-tree dump
	// (#82). Reads the SETTLED zone after the boot loop, so unlike paged-read/trace-ring
	// it does not perturb the racy heap build. Zero cost when unset.
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_zone_dump_arm();
	// NS_M18_RD_DUMP: arm the atexit MixedMode-RoutineDescriptor walker (#101 tooling).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_rd_dump_arm();
	// NS_M18_NDRV_TRACE: arm the atexit by-name 'ndrv' loader branch census (#480).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_s40_branch_arm();
		ns_m18_gsl_census_arm();   // #480: by-name GetSharedLibrary census (NS_M18_GSL_CENSUS)
		ns_m18_driver_irq_census_arm(); // #331: DriverServices interrupt-handler census
	// NS_M18_CFMREG_DUMP: arm the atexit CFM global search-order locator-registry walker (#101).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_cfmreg_dump_arm();
	// NS_M18_CFM_PROGRESS: arm the atexit CFM-prepare PROGRESS LADDER (#101 tooling, read-only).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_cfm_progress_arm();
	// NS_M18_MEM_SCAN: arm the atexit generic guest-RAM 4-char-tag scanner (#101 tooling).
	if (__builtin_expect(execute_depth == 1, true))
		ns_m18_mem_scan_arm();
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	// NS_M18 S1 checkpoint RESTORE (one-shot, outermost execution only): overwrite
	// guest RAM+registers from a snapshot and run from the restored PC, skipping
	// OF/BootX/Trampoline. Done HERE (before the dispatch loops engage) so execution
	// starts cleanly at the restored pc with no mid-loop block-cache surgery — and so
	// it covers both the interpreter and JIT paths (the NK + early boot run interpreted).
	if (__builtin_expect(execute_depth == 1, true)) {
		int &restore_pending = g_cpu_boot_state.restore_pending;
		if (__builtin_expect(restore_pending != 0, false)) {
			if (restore_pending < 0) restore_pending = ns_checkpoint_restore_armed();
			if (restore_pending == 1) {
				ns_checkpoint_maybe_restore(regs_ptr(), (uint32_t)sizeof(powerpc_registers),
				        RAMBaseHost, RAMSize);   // sets pc() to the snapshot PC on success
				restore_pending = 0;             // attempt exactly once
			}
		}
	}
#endif
#ifdef SHEEPSHAVER
	/* Rejoin point for the interpreter loop's one-shot diverts (raise-stub slot,
	 * S1/XLATE per-PC divert, NKS blue gap).  The label keeps its historical name:
	 * it was first the exit of the retired NS_M18_VECTOR_LANE physical-F20 route
	 * (#2210), whose `if (ns_vector_route) goto do_interpret;` sat here. */
  vector_rfi_dispatch:
	NS_PPC_LE_DIVERT();   /* before any cache, JIT or canonical-A64 route */
	#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (guest_instruction_jit_route && jit_runtime_enabled() &&
	    !ns_m18_instruction_arena_pc((uint32)pc()))
		goto do_instruction_jit;
	if (ns_m18_vm_shadow_active_flag != 0 && execute_depth == 1 &&
	    jit_runtime_enabled() &&
	    !ns_nk_copy_access_active(regs_ptr()) &&
	    ns_m18_arena_jit_postpublish_enabled() &&
	    ns_m18_instruction_arena_pc((uint32)pc()))
		goto pdi_decode_entry;
	#endif
	if (guest_isi_fetch_route || ns_m18_vm_shadow_active_flag != 0)
		goto do_interpret;
	/* #1621 S1a activation: discard every cached block (decode cache and JIT),
	 * translated before the S1 rule, at this top-of-dispatch boundary. */
	if (__builtin_expect(ns_s1_cache_flush_pending != 0, 0) && execute_depth == 1) {
		/* Only at the outermost execute: a nested scope may be running inside a
		 * JIT block's callback, whose code must not be discarded under it. */
		ns_s1_cache_flush_pending = 0;
		++s_s1_flushes;
		if (__builtin_expect(ns_jit_flush_gap_on, false))   /* #2967 census, default off */
			ns_jit_flush_gap_on_consume(NS_JIT_LATCH_S1A, NS_FGAP_CH_FLUSH, (uint32_t)pc());
		invalidate_cache();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
		ppc_jit_aarch64_flush();
#endif
		fprintf(stderr, "[S1-LOWMEM] CACHE-FLUSH boundary=vector_rfi_dispatch (decode cache + JIT)\n");
	}
	/* #1621 S1a: IR=0 low code never enters a PC-keyed cache (see ns_s1_fetch_phys_low). */
	if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr)) {
		++s_s1_fetch_diverts;
		s1_phys_interp = true;
		goto do_interpret;
	}
	/* #1621 S3: no blanket IR=1 divert here any more.  Every decode-cache reuse and decode
	 * below passes ns_xlate_dcache_gate, which keys blocks by translation (helper comment
	 * above ns_xl_expected_key); the legacy JIT branch next is refused by the interlock. */
#endif
#if PPC_DECODE_CACHE || PPC_ENABLE_JIT
	if (execute_depth == 1 || (PPC_ENABLE_JIT && PPC_REENTRANT_JIT)) {
#ifdef SHEEPSHAVER
        if (__builtin_expect(ns_process_census_fault_diag_active, 0))
            ns_process_census_diag_route(uint32(pc()), execute_depth);
#endif
#if PPC_ENABLE_JIT
		if (use_jit) {
			block_info *bi = my_block_cache.find(pc());
			if (bi == NULL)
				bi = compile_block(pc());
			for (;;) {
				// Execute all cached blocks
				for (;;) {
					if (__builtin_expect(nk_integrity_armed, false))
						ns_nk_integrity_safe_boundary();
					codegen.execute(bi->entry_point);

					if (!spcflags().empty()) {
						if (!check_spcflags())
							goto return_site;

						// Force redecoding if cache was invalidated
						if (spcflags().test(SPCFLAG_JIT_EXEC_RETURN)) {
							spcflags().clear(SPCFLAG_JIT_EXEC_RETURN);
							invalidated_cache = true;
							break;
						}
					}

					// Don't check for backward branches here as this
					// is now done by generated code. Besides, we will
					// get here if the fast cache lookup failed too.
					if ((bi = my_block_cache.find(pc())) == NULL)
						break;
				}

				// Compile new block
#ifdef SHEEPSHAVER
				if (__builtin_expect(ns_m18_vm_shadow_active_flag != 0, 0))
					goto do_interpret;
#endif
				bi = compile_block(pc());
			}
		}
#endif
#if PPC_DECODE_CACHE
	  pdi_decode_entry:
		handoff_deferred_dcache = false;
		deferred_dcache = false;
		bi = my_block_cache.find(pc());
		if (bi != NULL)
			goto pdi_execute;
		for (;;) {
			deferred_dcache = false;
#ifdef SHEEPSHAVER
			/* #1621 S1a: this loop decodes the next block without passing
			 * vector_rfi_dispatch, so it repeats the IR=0 low divert before any
			 * word of a block is decoded into the PC-keyed cache. */
			NS_PPC_LE_DIVERT();
			if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr)) {
				++s_s1_fetch_diverts;
				s1_phys_interp = true;
				goto do_interpret;
			}
			/* #1621 S3: the translation this block is decoded under (gate comment above
			 * ns_xlate_dcache_gate).  Assigned, not initialised, because pdi_execute
			 * below is entered by goto from outside this loop body. */
			xl_mode = NS_XL_UNRECORDED;
			xl_pa = 0;
			if (__builtin_expect(ns_xlate_requested != 0, 0) &&
			    ns_xlate_dcache_gate(NULL, &xl_mode, &xl_pa) < 0) {
				s1_phys_interp = true;
				goto do_interpret;
			}
#endif
#if PPC_PROFILE_COMPILE_TIME
			compile_count++;
			clock_t start_time;
			start_time = clock();
#endif
			bi = my_block_cache.new_blockinfo();
			bi->init(pc());
#ifdef SHEEPSHAVER
			bi->xl_mode = xl_mode;
			bi->xl_pa = xl_pa;
			if (__builtin_expect(s_dcs_on, 0))   /* #3008 census, default off */
				bi->census_seq = s_dcs_seq;
			if (__builtin_expect(xl_mode == NS_XL_IR1_MAPPED, 0))
				++s_xl_dc_ir1_decoded;
#endif

			// Predecode a new block
			block_info::decode_info *di;
			const instr_info_t *ii;
			uint32 dpc;
			di = bi->di = decode_cache_p;
			dpc = pc() - 4;
			do {
#ifdef SHEEPSHAVER
				uint32 opcode;
				if (__builtin_expect(xl_mode == NS_XL_IR1_MAPPED, 0)) {
					/* #1621 S3: an IR=1 block's words come from the frame the guest's
					 * map names, read exactly as the uncached lane reads them
					 * (guest_xlate_fetch).  Rule 3 keeps every word in the first word's
					 * page, so each must sit at xl_pa + offset; a word that cannot be
					 * read (an MMIO hole inside the page) ends the block before it, and
					 * the uncached lane then meets it on its own. */
					uint32 wpa = 0;
					if (guest_xlate_fetch(dpc + 4, (uint32)regs().msr, &opcode, &wpa) !=
					        GUEST_XLATE_OK ||
					    wpa != xl_pa + (dpc + 4 - (uint32)pc()))
						break;
					dpc += 4;
				} else {
					/* #1621 S1a: an IR=0 low PC was diverted above, so a low block here
					 * is an IR=1 block and is filled through the alias; the IR bit is
					 * forced so a block that starts high and never runs low is unchanged. */
					opcode = ns_s1_fetch_word(dpc += 4, (uint32)regs().msr | s1::MSR_IR);
				}
#else
				uint32 opcode = vm_read_memory_4(dpc += 4);
#endif
				ii = decode(opcode);
#if PPC_EXECUTE_DUMP_STATE
				if (dump_state) {
					di->opcode = opcode;
					di->execute = nv_mem_fun(&powerpc_cpu::dump_instruction);
					di++;
				}
#endif
#if PPC_FLIGHT_RECORDER
				if (is_logging()) {
					di->opcode = opcode;
					di->execute = nv_mem_fun(&powerpc_cpu::record_step);
					di++;
				}
#endif
				di->opcode = opcode;
				di->execute = ii->execute;
				di++;
#if PPC_EXECUTE_DUMP_STATE
				if (dump_state) {
					di->opcode = 0;
					di->execute = nv_mem_fun(&powerpc_cpu::fake_dump_registers);
					di++;
				}
#endif
				if (di >= decode_cache_end_p) {
					// Invalidate cache and move current code to start
					invalidate_cache();
					const int blocklen = di - bi->di;
					memmove(decode_cache_p, bi->di, blocklen * sizeof(*di));
					bi->di = decode_cache_p;
					di = bi->di + blocklen;
				}
#ifdef SHEEPSHAVER
				/* #1621 S3 rules 3 and 4 (helper comment above ns_xl_ends_block).  Ending
				 * a block without a control-flow instruction is safe: execution resumes
				 * at the next PC through the ordinary lookup, which re-translates it.
				 * Unarmed: xl_mode is NS_XL_UNRECORDED, one compare per DECODED word. */
				if (__builtin_expect(xl_mode != NS_XL_UNRECORDED, 0) &&
				    (ii->cflow & CFLOW_END_BLOCK) == 0) {
					if (ns_xl_ends_block(opcode)) {
						++s_xl_dc_insn_ends;
						break;
					}
					if (xl_mode >= NS_XL_IR1_MAPPED && ((dpc + 4) & 0xfffu) == 0) {
						++s_xl_dc_page_ends;
						break;
					}
				}
				/* An mtmsr (including decoder aliases) may change the next
				 * fetch from PC to PC^4. Keep these blocks out of the unrolled
				 * loop on every profile. Stop dynamically on LE entry, since
				 * ending the block here would move the terminal poll even on
				 * ordinary BE writes (WP3 empty-msr-keeps-terminal-poll-boundary). */
				if (ii->mnemo == PPC_I(MTMSR))
					bi->wp3_has_mtmsr = true;
#endif
				/* #3008: no block longer than DECODE_MAX_INSNS words, because
				 * block_cache::clear_range finds the blocks overlapping an invalidated range
				 * by looking that far back from its start (comment there).  Ending a block
				 * without a control-flow instruction is safe (rules above): execution
				 * resumes at the next PC through the ordinary lookup.  Plain terms: a very
				 * long straight run becomes two blocks so an icbi can always find both. */
				if ((ii->cflow & CFLOW_END_BLOCK) == 0 &&
				    dpc + 4 - (uint32)pc() >= block_info::DECODE_MAX_BYTES) {
#ifdef SHEEPSHAVER
					++s_dc_span_capped;
#endif
					break;
				}
			} while ((ii->cflow & CFLOW_END_BLOCK) == 0);
#ifdef SHEEPSHAVER
			/* #1621 S3: the first word itself could not be read through the map (the fetch
			 * TLB entry named a frame that stopped being readable).  Nothing was decoded:
			 * release the unlisted block and let the uncached lane deliver the fetch. */
			if (__builtin_expect(xl_mode == NS_XL_IR1_MAPPED && di == bi->di, 0)) {
				++s_xl_dc_empty;
				my_block_cache.delete_blockinfo(bi);
				s1_phys_interp = true;
				goto do_interpret;
			}
#endif
			bi->end_pc = dpc;
			/* #3008: the invariant clear_range's bounded search rests on, checked for every
			 * block created (one compare per decoded block).  A violation means a decode
			 * path above lost the cap; continuing would let an icbi miss this block, so
			 * stop rather than run stale code. */
			if (__builtin_expect(dpc - (uint32)bi->pc >= block_info::DECODE_MAX_BYTES, 0)) {
				fprintf(stderr, "[DCACHE-SPAN] FATAL block %08x-%08x exceeds DECODE_MAX_INSNS=%u\n",
				        (uint32)bi->pc, dpc, (unsigned)block_info::DECODE_MAX_INSNS);
				abort();
			}
			/* Historical extent fields populated with [bi->pc, dpc]; intersect()
			 * and active range checks use [pc, end_pc] directly. */
			bi->min_pc = bi->pc;
			bi->max_pc = dpc;
			bi->size = di - bi->di;
			my_block_cache.add_to_cl_list(bi);
			my_block_cache.add_to_active_list(bi);
			decode_cache_p += bi->size;
#if PPC_PROFILE_COMPILE_TIME
			compile_time += (clock() - start_time);
#endif

			// Execute all cached blocks
		  pdi_execute:
			deferred_dcache = handoff_deferred_dcache;
			handoff_deferred_dcache = false;
#ifdef SHEEPSHAVER
			/* VM publication can occur inside this long-lived execute() scope.  Its
			 * full JIT flush returns here, so re-sample the immutable one-way latch
			 * before any cached lookup or raw instruction fetch.  The correctness
			 * tier is deliberately uncached: every later fetch uses the sealed live
			 * instruction transaction until process teardown. */
			if (__builtin_expect(
			        jit_runtime_enabled() &&
			        newsheep::nkdr::internal::
			            guest_instruction_jit_live_route_enabled() &&
			        !ns_m18_instruction_arena_pc((uint32)pc()), 0))
				goto do_instruction_jit;
			/* #1621 S1a: a cached low block is an IR=1 translation; IR=0 code at the
			 * same PC must not run it.  A pending activation flush sends this PC
			 * through do_interpret, which rejoins vector_rfi_dispatch (where the
			 * flush is consumed) on its next instruction. */
			NS_PPC_LE_DIVERT();
			if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr) ||
			    __builtin_expect(ns_s1_cache_flush_pending != 0, 0)) {
				++s_s1_fetch_diverts;
				s1_phys_interp = true;
				goto do_interpret;
			}
			/* #1621 S3: reuse this block only under the translation it was decoded under;
			 * a stale block is dropped and the loop top redecodes this PC.  Direct
			 * skip_jit -> pdi_execute JIT handoffs defer this decode-cache check unless
			 * Site 1 declines back into skip_jit, so native JIT entries pay zero extra
			 * guest_xlate_fetch_pa walks or phantom ir1_hits. */
			if (!deferred_dcache && __builtin_expect(ns_xlate_requested != 0, 0)) {
				const int xl_gate = ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa);
				if (xl_gate < 0) {
					s1_phys_interp = true;
					goto do_interpret;
				}
				if (xl_gate == 0)
					continue;
			}
			/* #1148 read-only frontier: after VM activation this EA is executable
			 * only through the guest's live instruction PTE.  Ask the architectural
			 * walker before any raw/JIT fetch so a host fault cannot erase the
			 * translation evidence. */
			if ((uint32)pc() == 0x3f944684u) {
				bool &logged = g_cpu_boot_state.high_ifetch_logged;
				if (!logged) {
					logged = true;
					uint32 pa = 0xffffffffu;
					const int ok = pml_live_translate_arch_instruction((uint32)pc(), &pa);
					fprintf(stderr,
					        "[VM-HIGH-IFETCH] pc=%08x msr=%08x ir=%u arch=%s/%08x\n",
					        (uint32)pc(), (uint32)regs().msr,
					        (regs().msr & 0x20u) ? 1u : 0u,
					        ok ? "OK" : "MISS", pa);
				}
			}
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			/* PC trace: log block-start PCs for differential JIT vs interpreter debugging.
			 * NS_JIT_TRACE=/path → each line is: "I <pc>" (interpreter block entry)
			 * or "J <from_pc> <to_pc> <r1> <r3>" (JIT block execution, logged post-run). */
			{
				static FILE *jit_trace_fp = (FILE *)(uintptr_t)1;
				if (jit_trace_fp == (FILE *)(uintptr_t)1) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
					const char *path = getenv("NS_JIT_TRACE");
					jit_trace_fp = path ? fopen(path, "w") : NULL;
					jit_ring_init_once(); /* NS_JIT_TRACE_RING=1: in-memory ring */
#else
					jit_trace_fp = NULL;
#endif
				}
				if (jit_trace_fp) { fprintf(jit_trace_fp, "I %08x\n", pc()); fflush(jit_trace_fp); }
				jit_trace_fp_for_cpu = jit_trace_fp; /* share with JIT gate below */
				jit_ring_record(regs_ptr(), 'I', pc(), 0, 0);
#ifdef SHEEPSHAVER
				/* S3 decider probe (gated NS_NK_REGPROBE_PC=hex[,hex]): at a block-entry PC,
				 * dump the regs that split the KDP-base fork — r1(KDP), [r1+0x64c](relocbase),
				 * install-EA r1+0x37c. Shape A (EA!=0x68ffe37c) / B (EA==, MMU mis-route) / C
				 * (never reached). Inert unless set. */
				{
					static uint32 s_probe[4] = {0,0,0,0}; static int s_pn = -1;
					if (s_pn < 0) { s_pn = 0; const char *e = getenv("NS_NK_REGPROBE_PC");
						while (e && *e && s_pn < 4) { s_probe[s_pn++] = (uint32)strtoul(e,(char**)&e,0); if (*e==',') e++; } }
					for (int pi = 0; pi < s_pn; pi++) if (pc() == s_probe[pi]) {
						/* #1 fix-decider: translate the resolver's KDP 0x68ffe000 + the NK's KDP
						 * 0x1fdfe000 through the LIVE shadow. Same phys → one KDP, two views
						 * (fix=resolver must translate); different phys → two real KDPs (fix=A1
						 * follow the NK / A2 reconcile placement). msr_dr from regs().msr. */
						uint32 ph_resolver = pml_live_consult_ea(0x68ffe000u);
						uint32 ph_nk       = pml_live_consult_ea(0x1fdfe000u);
						fprintf(stderr, "[NK-REGPROBE] pc=%08x r1(KDP)=%08x [r1+0x64c](relocbase)=%08x "
						        "install-EA(r1+0x37c)=%08x SPRG0=%08x SPRG3=%08x msr=%08x | "
						        "LIVE-XLATE 0x68ffe000->phys %08x  0x1fdfe000->phys %08x  %s\n",
						        pc(), gpr(1), vm_read_memory_4(gpr(1)+0x64c), gpr(1)+0x37c,
						        regs().sprg[0], regs().sprg[3], regs().msr, ph_resolver, ph_nk,
						        ph_resolver == ph_nk ? "SAME-PHYS(one-KDP-two-views)" : "DIFFERENT-PHYS(two-KDPs)");
						/* dr68k decider (reviewer MSG-48): the NK-entry variant #1 rfi's to r3+0x40.
						 * Is r3 the NK base (→ r3+0x40 = cold-init/seed 0x10040), and is MSR[DR]
						 * (bit 0x1b) set (→ the beql 0x104a8 fires, diverting)? */
						fprintf(stderr, "[NK-REGPROBE-DR68K] pc=%08x r3=%08x r3+0x40=%08x r4=%08x r5=%08x "
						        "MSR[DR](0x10)=%u MSR[IR](0x20)=%u\n",
						        pc(), gpr(3), gpr(3)+0x40, gpr(4), gpr(5),
						        (regs().msr & 0x10) ? 1 : 0, (regs().msr & 0x20) ? 1 : 0);
						/* dr68k boot-args trace (reviewer MSG-48 Stop-rule#6 confirm): at the
						 * launch stub (r3=r21=boot-args ptr) the stub computes the NK's r3 =
						 * [[r21+0xc]+0xc]. Dump that chain + the entry it jumps to ([r21+0x18])
						 * to find where r3=0x3000 comes from / what the legit r3 should be. */
						{
							uint32 ba = gpr(3);
							uint32 p_c = vm_read_memory_4(ba + 0xc);
							fprintf(stderr, "[NK-BOOTARGS] r21(boot-args)=%08x [+0xc]=%08x [[+0xc]+0xc](->NK r3)=%08x "
							        "[+0x18](entry)=%08x [+0x0]=%08x [+0x4]=%08x [+0x8]=%08x [+0x10]=%08x\n",
							        ba, p_c, vm_read_memory_4(p_c + 0xc), vm_read_memory_4(ba + 0x18),
							        vm_read_memory_4(ba + 0x0), vm_read_memory_4(ba + 0x4),
							        vm_read_memory_4(ba + 0x8), vm_read_memory_4(ba + 0x10));
						}
						/* dr68k (a'): dump the LIVE code window around the matched PC (at the
						 * regprobe hit = EARLY, guest RAM not yet reused) so the Trampoline's r3
						 * computation can be disassembled offline. */
						fprintf(stderr, "[PROBE-CODE] @%08x:", pc() - 0x40);
						for (uint32 a = pc() - 0x40; a < pc() + 0x40; a += 4)
							fprintf(stderr, " %08x", vm_read_memory_4(a));
						fprintf(stderr, "\n");
					}
				}
				/* NS_M18_BLUE_ABORT_TRACE (#760, default-OFF, NewWorld-only, READ-ONLY).
				 * Exact v02.13 dispatch-table and NKTasks source alignment identify
				 * 0x00f1bbf4 as ThrowTaskToDebugger and 0x00f1b6cc as the selector-9
				 * MPTerminateTask abort continuation. Record only the self-identifying
				 * blue task and raw exception/queue operands; this prevents a terminated
				 * task on DLYQ from being mislabeled as a timer wait. */
				{
					static int bat = -1;
					static unsigned long bat_hits = 0;
					if (bat < 0) {
						const char *e = getenv("NS_M18_BLUE_ABORT_TRACE");
						bat = (e && *e && !(e[0] == '0' && e[1] == '\0') &&
						       MachineProfileIsNewWorld() && PagedMmuEnabled()) ? 1 : 0;
						if (bat) {
							fprintf(stderr, "[BLUE-ABORT] ARMED (read-only, cap=16): "
							        "v02.13 ThrowTaskToDebugger/selector-9 abort operands\n");
							fflush(stderr);
						}
					}
					if (bat && bat_hits < 16 &&
					    (pc() == 0x00f1bbf4u || pc() == 0x00f1b6ccu)) {
						const uint32 task = gpr(31);
						if (vm_read_memory_4(task + 0x04) == 0x5441534bu &&
						    vm_read_memory_4(task + 0x74) == 0x626c7565u) {
							const uint32 cb = vm_read_memory_4(task + 0x8c);
							uint32 cb40 = 0, cb74 = 0;
							/* #1179: same phys-zero family as [BLUE-CTX]'s cb_is_physzero (28224) —
							 * the pre-phys-zero 0x1f000000-0x20000000 top-of-RAM window shifted by
							 * the family's -0x10000000 rebase. [BLUE-ABORT] never got this clause
							 * when [BLUE-CTX] was updated (commit 4a8af3a28); apply the same shape. */
							const bool cb_is_physzero = (cb >= 0x0f000000u && cb < 0x10000000u);
							if ((cb >= 0x1f000000u && cb < 0x20000000u) || cb_is_physzero) {
								cb40 = vm_read_memory_4(cb + 0x40);
								cb74 = vm_read_memory_4(cb + 0x74);
							}
							bat_hits++;
							fprintf(stderr, "[BLUE-ABORT] #%lu stage=%s pc=%08x blue=%08x "
							        "r3=%08x r4=%08x r7=%08x flags[+64]=%08x state[+18]=%08x "
							        "wait[+a0]=%08x dbg-id[+f4]=%08x sys-dbg-id[kdp-728]=%08x "
							        "cb[+8c]=%08x cb[+40/+74]=%08x/%08x\n",
							        bat_hits, pc() == 0x00f1bbf4u ? "throw" : "abort",
							        pc(), task, gpr(3), gpr(4), gpr(7),
							        vm_read_memory_4(task + 0x64), vm_read_memory_4(task + 0x18),
							        vm_read_memory_4(task + 0xa0), vm_read_memory_4(task + 0xf4),
							        vm_read_memory_4(gpr(1) - 0x728), cb, cb40, cb74);
							fflush(stderr);
						}
					}
				}
				/* NS_M18_EVNT_SIGNAL (S3 milestone-5 causal-validation, default-OFF, NewWorld-only).
				 * ==================== DIAGNOSTIC POKE — NOT A FAITHFUL FIX ====================
				 * Root hypothesis (s408 terminal-wait recon): the blue NK task blocks FOREVER in the
				 * NK MP-services "wait on EVNT" primitive (syscall selector 0x34, handler 0x5031d504)
				 * on a type-9 EVNT object whose pending flag [EVNT+0x10] is never set (no producer
				 * signals it). Block-entry pc 0x00f1d52c (reloc of ROM 0x5031d52c = `mr r31,r8`, right
				 * AFTER the object resolve 0x50325380 + the `cmpwi r9,9` type-9 check) has r8 = the
				 * resolved EVNT and r1 = the live KDP. The subsequent `lwz r16,0x10(r31); cmpwi r16,0;
				 * beq 0x5031d5c4` blocks iff [EVNT+0x10]==0. This hook, when the wait WOULD block, sets
				 * [EVNT+0x10]:=1 so the handler takes the already-signaled CONSUME path and the task is
				 * NOT unreadied — a causality probe to test whether releasing this wait MOVES THE PARK.
				 * It is a LIE (fakes a signal the real producer owes); the faithful fix is the missing
				 * EVNT-signal producer. NEVER LAND THIS.
				 *   NS_M18_EVNT_SIGNAL="probe"/"0" -> READ-ONLY census (logs would-block waits, no write).
				 *   NS_M18_EVNT_SIGNAL=<N>         -> INTERVENE up to N times (N=1 = release exactly one). */
				{
					static int es = -1; static long es_cap = 0, es_fires = 0; static bool es_ro = false;
					if (es < 0) {
						const char *e = getenv("NS_M18_EVNT_SIGNAL");
						es = (e && *e && MachineProfileIsNewWorld() && PagedMmuEnabled()) ? 1 : 0;
						if (es) {
							es_ro = (strcmp(e, "probe") == 0 || strcmp(e, "0") == 0);
							es_cap = es_ro ? 40 : strtol(e, NULL, 0);
							if (!es_ro && es_cap <= 0) es_cap = 1;
							fprintf(stderr, "[EVNT-SIGNAL] ARMED mode=%s cap=%ld — DIAGNOSTIC POKE "
							        "(selector-0x34 EVNT wait); NOT A FAITHFUL FIX (fakes a missing EVNT signal)\n",
							        es_ro ? "READ-ONLY-PROBE" : "INTERVENE", es_cap);
							fflush(stderr);
						}
					}
					if (es && pc() == 0x00f1d52cu && es_fires < es_cap) {
						const uint32 evnt = gpr(8);
						const uint32 pend = vm_read_memory_4(evnt + 0x10);
						if (pend == 0) {           /* only would-block waits (consume-path waits have pend!=0) */
							const uint32 kdp = gpr(1);            /* r1 == live KDP at the NK handler ABI */
							const uint32 cur = vm_read_memory_4(kdp - 8);   /* [live_kdp-8] = current task TCB */
							fprintf(stderr, "[EVNT-SIGNAL] %s #%ld @0x5031d52c EVNT=%08x [+0x10]=%08x(pend) "
							        "[+0x0c]=%08x(wq.bwd) [+0x1c]=%08x(waiters) [+0x04]=%08x(tag) "
							        "cur_task[kdp-8]=%08x [cur+0x04]=%08x(tag) [cur+0x19]=%02x(prio) kdp=%08x\n",
							        es_ro ? "PROBE" : "SIGNAL", es_fires + 1, evnt, pend,
							        vm_read_memory_4(evnt + 0x0c), vm_read_memory_4(evnt + 0x1c),
							        vm_read_memory_4(evnt + 0x04), cur, vm_read_memory_4(cur + 0x04),
							        vm_read_memory_4(cur + 0x19) & 0xff, kdp);
							if (!es_ro) vm_write_memory_4(evnt + 0x10, 1);   /* fake the signal */
							es_fires++;
							fflush(stderr);
						}
					}
				}
				/* NS_M18_VM_POSTPUBLISH_BLUE_LEDGER is deliberately narrower than the
				 * older boot-global censuses.  A SIGTERM snapshot can catch blue switched
				 * out between unrelated operations, so record only exact MakeUnready /
				 * MakeReady entries after the authenticated f18c28->f2391c receipt.  This
				 * pairs a real consumer transition with its scheduler-side producer LR
				 * without treating a hot PC or an arbitrary exit-time queue as the wait. */
				{
					static int bl = -1;
					static unsigned long bl_events = 0;
					if (bl < 0) {
						const char *e = getenv("NS_M18_VM_POSTPUBLISH_BLUE_LEDGER");
						bl = (e && strcmp(e, "1") == 0 && MachineProfileIsNewWorld() &&
						      PagedMmuEnabled()) ? 1 : 0;
						if (bl) {
							fprintf(stderr, "[VM-BLUE-LEDGER] ARMED read-only cap=16; awaiting authenticated postpublish receipt\n");
							fflush(stderr);
						}
					}
					if (bl && bl_events < 16 && ns_m18_vm_postpublish_receipt_postanchor_active() &&
					    (pc() == 0x00f23e4cu || pc() == 0x00f23ed8u)) {
						const uint32 task = gpr(8); /* MakeUnready/MakeReady ABI: target TCB. */
						uint32 tag = 0, name = 0;
						if (ns_blue_ctx_rd(task + 0x04u, &tag) &&
						    ns_blue_ctx_rd(task + 0x74u, &name) &&
						    tag == 0x5441534bu && name == 0x626c7565u) {
							uint32 state_prio = 0, flags = 0, qnext = 0, qprev = 0;
							uint32 qtag = 0, deadline_hi = 0, deadline_lo = 0, wait_object = 0;
							(void)ns_blue_ctx_rd(task + 0x18u, &state_prio);
							(void)ns_blue_ctx_rd(task + 0x64u, &flags);
							(void)ns_blue_ctx_rd(task + 0x10u, &qnext);
							(void)ns_blue_ctx_rd(task + 0x14u, &qprev);
							const bool qtag_ok = qnext && ns_blue_ctx_rd(qnext + 0x04u, &qtag);
							(void)ns_blue_ctx_rd(task + 0x58u, &deadline_hi);
							(void)ns_blue_ctx_rd(task + 0x5cu, &deadline_lo);
							(void)ns_blue_ctx_rd(task + 0xa0u, &wait_object);
							const uint32 current = vm_read_memory_4(gpr(1) - 8);
							const uint32 ready_mask = vm_read_memory_4(gpr(1) - 0x970);
							fprintf(stderr, "[VM-BLUE-LEDGER] #%lu dir=%s pc=%08x blue=%08x current=%08x "
							        "lr=%08x cr=%08x state=%u flags=%08x qlinks=%08x/%08x qtag=%08x%s "
							        "deadline=%08x:%08x wait=%08x ready-mask=%08x\\n",
							        ++bl_events, pc() == 0x00f23e4cu ? "unready" : "ready",
							        pc(), task, current, lr(), cr().get(), (state_prio >> 24) & 0xff,
							        flags, qnext, qprev, qtag, qtag_ok ? "" : "(unresolved)",
							        deadline_hi, deadline_lo, wait_object, ready_mask);
							fflush(stderr);
						}
					}
				}
#endif
			}
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			/* AArch64 direct-codegen JIT: try to execute block natively.
			 *
			 * Gates in this block — see SheepShaver/docs/AARCH64_JIT_RUNTIME_CONTRACT.md:
			 *
			 * GATE 1 (NS_USE_JIT=0): OVERRIDE — JIT enabled by default; set NS_USE_JIT=0
			 *   to force interpreter execution for diagnostics or regressions.
			 *
			 * GATE 2 (jblk.complete): CONTAINMENT — only execute fully compiled blocks.
			 *   Status: overcautious; partial blocks are safe (truncation epilogue writes
			 *   valid PPCR_PC and interpreter can resume from there). Candidate for removal.
			 *   Expiry: remove when parity harness confirms partial-block execution is correct.
			 *
			 * GATE 3 (PC range check): DIAGNOSTIC — detects JIT compiler bugs that produce
			 *   out-of-range PCs.  Should log before skipping, not silently continue.
			 */
			{
				static bool jit_init_done = false;
				/* The firmware handoff belongs to the first genuine DR dispatch, not
				 * to either execution engine. NS_JIT_INTERP_RANGE keeps JIT globally
				 * enabled while declining selected blocks; seeding inside either the
				 * native call or the NS_USE_JIT=0 arm therefore left that diagnostic
				 * path with different guest input. Do this before engine selection so
				 * every engine sees the same post-NK-clear BootGlobs producer. */
				const uint32_t dispatch_pc = (uint32_t)pc();
				if (__builtin_expect(!s_fw_handoff_done &&
				    ns_dr_r24_live(dispatch_pc), false))
					ns_m18_seed_fw_handoff_block();
				/* #1170 Task-1 (S2.4): while a copy-access custody frame is open
				 * for this CPU, force the interpreted/precise path -- a cached
				 * native JIT block must never execute past an admitted site
				 * while the fault chain's classification state is live (design
				 * doc S2.4's own note that this specific piece "needs no
				 * correction, only generalization" from #1171: same mechanism,
				 * reused here against the corrected custody model). A true
				 * no-op whenever NS_M18_NK_COPY_ACCESS is off. */
				const bool jit_enabled = jit_runtime_enabled() &&
					!ns_nk_copy_access_active(regs_ptr());
				if (!jit_enabled) {
					if (__builtin_expect(ns_jit_exit_census_armed(), 0)) {
						ns_jit_exit_census_note_block_fallback(
							ns_nk_copy_access_active(regs_ptr())
							? (uint8_t)JIT_BLK_FB_VM_SHADOW
							: (uint8_t)JIT_BLK_FB_INTERP_ONLY);
					}
					goto skip_jit; /* GATE 1: NS_USE_JIT=0 diagnostic override (or #1170 custody-open force) */
				}
				if (__builtin_expect(!jit_profile_checked, false)) {
					jit_profile_checked = true;
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
					const char *e = getenv("NS_JIT_PROFILE");
					jit_profile_enabled = (e && e[0] && e[0] != '0');
					if (jit_profile_enabled) {
						ns_dispatch_observe_arm(NS_DOBS_JIT_PROFILE);   /* WP5 C1 */
						fprintf(stderr, "[PROFILE] B1 execution profiler ENABLED — per-block hit counts active\n");
					}
#else
					jit_profile_enabled = false;
#endif
				}
				if (!jit_init_done) {
					/* Code cache size: default 256 MB.  MAP_JIT memory is virtual
					 * — no physical cost until touched.  Override via
					 * jitcachesize pref (in KB) or NS_JIT_CACHE_KB env var.
					 * 64 MB caused 2+ full flushes per boot; 256 MB eliminates
					 * most flush churn during normal use. */
					{
						uint32 cache_kb = 262144; /* 256 MB default */
						const char *env = getenv("NS_JIT_CACHE_KB");
						if (env && *env) cache_kb = strtoul(env, NULL, 0);
						ppc_jit_aarch64_init(cache_kb);
					}
					/* Register the Mac ROM as a JIT-compilable range.  ROM is
					 * write-protected after patching (main_unix.cpp), so compiled
					 * ROM blocks are permanently valid.  The range stops at
					 * +0x460000 to EXCLUDE the ROM's built-in 68k (DR) emulator.
					 * Session 7 proved entry-poll suppression alone is insufficient:
					 * the C dispatcher's between-block spcflags check also fires
					 * mid-dispatch-cycle (between DR dispatch and toolbox handler),
					 * setting CR2.LT before bclr 5,8 can evaluate it. Fully deferring
					 * spcflags starves interrupts (jNK goes flat). The fix needs
					 * per-instruction spcflags delivery that matches interpreter timing.
					 * NS_JIT_NO_ROM=1: bisect switch — keep ROM interpreter-only. */
					{
						const char *no_rom = getenv("NS_JIT_NO_ROM");
						if (!(no_rom && *no_rom == '1')) {
							/* NS_JIT_ROM_SIZE: override ROM JIT range (hex).
							 * Binary-search between 0x460000 (safe) and 0x500000
							 * (broken) to locate DR emulator hang region. */
							uint32_t rom_jit_size = 0x500000;
							const char *rom_size_env = getenv("NS_JIT_ROM_SIZE");
							if (rom_size_env) {
								rom_jit_size = (uint32_t)strtoul(rom_size_env, NULL, 16);
								if (rom_jit_size < 0x100000) rom_jit_size = 0x100000;
								if (rom_jit_size > 0x500000) rom_jit_size = 0x500000;
							}
							fprintf(stderr, "[JIT] ROM JIT range: [%08x..%08x] (size=0x%x%s)\n",
								ROMBase, ROMBase + rom_jit_size, rom_jit_size,
								rom_size_env ? ", NS_JIT_ROM_SIZE override" : "");
							ppc_jit_aarch64_set_rom_range(ROMBase, rom_jit_size, ROMBaseHost);
						}
					}
					jit_init_done = true;
					JIT_LOG("JIT initialized");
					ns_boot_phase_mark("jit_initialized");
				}
				ppc_jit_block jblk;
				/* GATE 2: execute only complete native blocks. Incomplete blocks are
				 * compile-time probes only; skip_jit lets the interpreter execute the
				 * first uncompiled/fallback-only instruction at the original PC.
				 *
				 * Two-tier dispatch: ppc_jit_aarch64_lookup_fast() is a hash-lookup-only
				 * fast path (tiny stack frame, no compile machinery) covering the
				 * overwhelmingly common already-compiled case; the full compile() runs
				 * only on lookup miss. */
				uint32 jit_block_start_pc = pc(); /* block entry PC, for trace + GATE3 */
				ns_m18_vm_shadow_consume_jit_flush();
				/* #1621 S1a: the JIT's cache holds only IR=1 low blocks; a pending
				 * activation flush leaves the JIT (consumed at vector_rfi_dispatch). */
				NS_PPC_LE_DIVERT();
				if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr) ||
				    __builtin_expect(ns_s1_cache_flush_pending != 0, 0)) {
					++s_s1_fetch_diverts;
					s1_phys_interp = true;
					goto do_interpret;
				}
				/* B-prime (#2847 E1): XLATE's JIT fetch class (ppc-execute.cpp
				 * ns_xlate_jit_fetch_class).  1 = run this PC on the translation-safe decode
				 * cache (treated like ijit_owner_exact: no lookup, no compile); 2 = a RAM-PC
				 * block keyed by (PA, IR): validated before the lookup, compiled from the frame,
				 * recorded after.  Unarmed: one load of a zero flag. */
				uint32_t xl_key = 0;
				const uint8_t *xl_host = NULL;
				const int xl_class = __builtin_expect(ns_xlate_requested != 0, 0)
					? ns_xlate_jit_fetch_class((uint32_t)pc(), (uint32_t)regs().msr, &xl_key, &xl_host) : 0;
				/* WP5 C1 (#2927): the observer mask is read here for the forced-exact owner
				 * route, which must decide before lookup and compile, and read again after them
				 * for the cold observer path below.  Both reads are one load; see
				 * ns_dispatch_observe.h for the invariant. */
				uint64_t dobs = ns_dispatch_observe_load();
				/* #2927 C4 3a follow-up: the cold-path decision, taken once per dispatch right after
				 * the second mask load and reused after the block.  Re-evaluating it after the block
				 * would see the Ticks latch flip s_guest_ticks_unseen inside this same dispatch and
				 * run dobs_verify_post for a dispatch whose cold path never ran. */
				bool dobs_cold = false;
				const bool ijit_owner_exact = (__builtin_expect((dobs & NS_DOBS_IJIT) != 0, false) &&
					ns_m18_ijit_owner_armed() &&
					s_ijit_owner_runtime.force_exact((uint32_t)pc(),1)) || xl_class == 1;
				/* P1: a keyed RAM-PC hit takes one probe (ppc-jit.cpp ppc_jit_aarch64_xlate_lookup);
				 * a miss there has already done prepare() and continues as before. */
				ppc_jit_entry_fn fn = 0;
				bool xl_hit = false;
				if (xl_class == 2 && !ijit_owner_exact) {
					fn = (ppc_jit_entry_fn)ppc_jit_aarch64_xlate_lookup((uint32_t)pc(), xl_key, xl_host);
					xl_hit = fn != 0;
				} else if (xl_class == 2) {
					ppc_jit_aarch64_xlate_prepare((uint32_t)pc(), xl_key, xl_host);
				}
				if (!xl_hit)
					fn = ijit_owner_exact ? 0 : ppc_jit_aarch64_lookup_fast(pc());
				/* #3218 shadow verify (default off; ns_ilk_verify.h): grade the RAM stub's pending
				 * prediction against what this dispatch is about to do.  Off: one load of a zero word. */
				if (__builtin_expect(ns_ilk_verify.arm != 0, 0))
					ppc_jit_aarch64_ilk_verify_note((uint32_t)pc(), NS_ILKV_DISPATCH, (const void *)fn, xl_class, xl_key,
					                                ijit_owner_exact ? 1 : 0, (uint32_t)regs().msr);
				if (!ijit_owner_exact && !fn && ppc_jit_aarch64_compile(pc(), RAMBaseHost, RAMSize, &jblk) && jblk.complete) {
					fn = (ppc_jit_entry_fn)(void*)jblk.code;
					/* #1621 S0 fetch lane: an IR=1 legacy compile, keyed by PC (flat fetch). */
					if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(4, (uint32_t)pc(), (uint32_t)regs().msr);
					if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(4, (uint32_t)pc());   /* #1621 Q7 */
				}
				if (xl_class == 2 && !xl_hit)
					ppc_jit_aarch64_xlate_done((uint32_t)pc(), xl_key);
				/* ---- WP5 C1 (#2927): the default-off observers, out of line ----
				 * Why: with every observer off, testing each one inline cost about 310 host
				 * instructions per block dispatch (23.4% of host instructions retired to
				 * READY, MEASURED n=2 per arm, #2927 WP5 pre-measurements).  The three
				 * lambdas below hold the original observer code of dispatch site 1, of the
				 * block-to-block fast edge (site 2) and of the post-flush NS_JIT_VERIFY
				 * compare, moved here unchanged and in the original order, including the
				 * default-on items that sit between observers.  The inline paths run only
				 * when g_dispatch_observe_mask is zero; they keep the default-on items
				 * (MemRetry token, selector census, PROGRESS-HWM, first-DR-68k marker, the
				 * PC-keyed NK copy audit) in the same order and then call the block.
				 * Invariant: a mask bit is set whenever its observer could act, so a
				 * non-zero mask runs exactly the code that ran before.  What this does NOT
				 * establish: that the inline copies of the default-on items match the cold
				 * ones -- tools test_dispatch_observe_mask_source.py pins that text; nor that
				 * an observer which skips its own ARMED receipt is live.  Adding an observer
				 * here: see the recipe in ns_dispatch_observe.h.  Defined as lambdas so the
				 * bodies keep powerpc_cpu access and stay lexically in the legacy-jit lane
				 * (lane-visibility-audit.py derives lanes from position in execute()). */
				auto dobs_site1 = [this](ppc_jit_entry_fn fn,
				        uint32 jit_block_start_pc, ppc_jit_block &jblk,
				        powerpc_registers &jit_verify_pre_state, int &jit_verify_n_insns)
				        __attribute__((noinline, cold)) -> bool {
					++s_dispatch_observe_cold;
				/* NS_M18_INTERP_WINDOW (investigation-tooling item 1): while the record
				 * window is OPEN, null the dispatch fn so this block interprets — covers
				 * already-cached blocks and the 0x680xxxxx DR MemMgr (unlike the static
				 * NS_JIT_INTERP_RANGE, which only blocks compilation). Latched cheap guard. */
				{
					int &iwin = s_dobs_iwin[0];   /* WP5 C1: file scope so the settle step can read it */
					if (__builtin_expect(iwin < 0, false)) iwin = ns_iwindow_armed();
						if (__builtin_expect(iwin > 0 && fn != NULL, false) &&
						    ns_iwindow_force_interp(g_ns_recno, (uint32_t)jit_block_start_pc))
							fn = NULL;
				}

				/* NS_JIT_VERIFY: differential state comparison — run every JIT block
				 * through the interpreter and compare results.  EXTREMELY SLOW.
				 * Gate: NS_JIT_VERIFY=1 env var; zero overhead when disabled. */
				if (jit_verify_enabled < 0) {
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
					const char *env = getenv("NS_JIT_VERIFY");
					jit_verify_enabled = (env && *env == '1') ? 1 : 0;
					if (jit_verify_enabled)
						fprintf(stderr, "[VERIFY] JIT verification mode ENABLED — every block runs twice\n");
						if (!getenv("NS_JIT_NO_CHAIN") || getenv("NS_JIT_NO_CHAIN")[0] != '1')
							fprintf(stderr, "[VERIFY] WARNING: NS_JIT_NO_CHAIN=1 is not set; chained blocks "
							        "will report as ARTIFACT-PC (jit_state is end-of-chain). Set it for clean results.\n");
#else
					jit_verify_enabled = 0;
#endif
				}
					if (!fn) {
						ns_dispatch_observe_settle_cold();
						return false;
					}
					/* The uncached arena loop used to close a MemRetry token at its
					 * first resumed instruction. Native dispatch must do so before
					 * running that block; otherwise a later leaf access can inherit
					 * a token from an earlier fault. This is a block entry, not a
					 * count of interpreted arena instructions. */
					if (ns_m18_instruction_arena_pc(jit_block_start_pc)) {
						if (__builtin_expect(ns_mrt_token.live, 0))
							ns_mrt_arena_resume(jit_block_start_pc);
						if (__builtin_expect(ns_mrt_track_flag != 0, 0) &&
						    jit_block_start_pc == 0x6806d7e0u)
							ns_mrt_vec_dispatch(regs_ptr());
					}
					/* #1621 S0 fetch lane: a legacy native block about to run, fetched
					 * flat by PC when it was compiled.  Off: one load. */
					if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(3, (uint32_t)jit_block_start_pc, (uint32_t)regs().msr);
					if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(3, (uint32_t)jit_block_start_pc);   /* #1621 Q7 */
					/* ---- Dispatch call-chain ring (NS_JIT_CHAIN_LOG=1) ----
					 * Records last 8 block-entry PCs into a ring buffer.
					 * When the target address is hit, dumps the ring to stderr.
					 * TEMPORARY diagnostic — remove after boot-hang investigation. */
					{
						bool &chain_log_enabled = s_dobs_chain_log_enabled;   /* WP5 C1: file scope */
						bool &chain_log_checked = s_dobs_chain_log_checked;
						uint32_t (&dispatch_ring)[8] = g_cpu_boot_state.dispatch_ring;
						int &dispatch_ring_idx = g_cpu_boot_state.dispatch_ring_idx;
						if (__builtin_expect(!chain_log_checked, false)) {
							chain_log_checked = true;
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
							chain_log_enabled = (getenv("NS_JIT_CHAIN_LOG") && atoi(getenv("NS_JIT_CHAIN_LOG")));
#else
							chain_log_enabled = false;
#endif
						}
						if (__builtin_expect(chain_log_enabled, false)) {
							dispatch_ring[dispatch_ring_idx & 7] = jit_block_start_pc;
							dispatch_ring_idx++;
						}
						if (__builtin_expect(jit_verify_enabled, false)) {
								memcpy(&jit_verify_pre_state, regs_ptr(), sizeof(powerpc_registers));
								jit_verify_n_insns = ppc_jit_aarch64_lookup_n_insns(jit_block_start_pc);
								if (jit_verify_n_insns == 0)
									jit_verify_n_insns = jblk.n_insns; /* freshly compiled */
							}
						// NS_SEED_MEM (PC-triggered): apply seeds at this block entry.
						// Inline-guarded like NS_PROBE_PC so it is ~0 cost on the hot
						// dispatch path when no seeds are set (-1 -> parse once -> 0 forever).
						if (__builtin_expect(s_seed_count != 0, false))
							ns_seed_mem_check_pc((uint32_t)jit_block_start_pc);
						// NS_M18_SNAPSHOT_AT: snapshot guest RAM+registers at the configured
						// block-entry PC (e.g. NK entry ~0xF10000). Latched -1->parse->0/1; the
						// snapshot itself is one-shot (self-disarms after the target visit).
						{
							int &snap_armed = s_dobs_snap[0];   /* WP5 C1: file scope for the settle step */
							if (__builtin_expect(snap_armed != 0, false)) {
								if (snap_armed < 0) snap_armed = ns_checkpoint_snapshot_armed();
								if (snap_armed)
									ns_checkpoint_maybe_snapshot((uint32_t)jit_block_start_pc,
									        regs_ptr(), (uint32_t)sizeof(powerpc_registers),
									        RAMBaseHost, RAMSize);
							}
						}
						// #1300: per-selector census at the arena $FE06 VMDispatch bridge
						// (NS_VM_SELECTOR_CENSUS, default-OFF). Deliberately OUTSIDE the
						// ns_m18_block_observers_armed() bank: that bank is blind after the
						// VM shadow publishes, which is exactly the window the VM selectors
						// are called in.
						if (__builtin_expect(s_dr_arena_hook_armed != 0, false))
							ns_vm_selector_census_observe(regs_ptr(), (uint32_t)jit_block_start_pc);
						const bool block_observers = ns_m18_block_observers_armed();
						if (__builtin_expect(block_observers, false)) {
						// NS_DR_R24_RING: capture-only 68k-PC transition ring (M6a Wave 2 recon).
						r24ring_record((uint32_t)gpr(24), (uint32_t)gpr(27),
						                 (uint32_t)jit_block_start_pc);
						psc_record((uint32_t)gpr(24), regs_ptr());
						sel12_record((uint32_t)gpr(24), regs_ptr());
						ns_dr_r24_alloc_snapshot((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);
						}
						// [PROGRESS-HWM]: un-foolable distinct-68k-PC guest-progress high-water mark.
						ns_progress_hwm_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
						// #2847 PK: NS_PK_REF_DUMP reference capture + newclassic witnesses.
						// One predictable branch when neither is armed (state latches to 0).
						if (__builtin_expect(g_pk_block_hook_state != 0, false))
							PkBlockHook(regs_ptr(), (uint32_t)jit_block_start_pc);
						if (__builtin_expect(s_bombpc_state != 0, false))
							ns_bombpc_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc, regs_ptr());
						if (__builtin_expect(block_observers, false)) {
						// #269 SP-tooling: 68k A7 (=gpr(1), disasm-confirmed) trajectory trace.
						a7trace_record((uint32_t)gpr(24), (uint32_t)gpr(1), (uint32_t)jit_block_start_pc);
						// NS_M18_REACH: non-perturbing 68k-PC reach latch (reachability only,
						// or with optional register snapshot gated on an in-arena DR dispatch —
						// see NS_M18_REACH above; bpc lets it reject stale-r24 A-trap excursions).
						reach_latch_record((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);
						ns_vm_postpublish_continuation_tuple(regs_ptr(), (uint32_t)gpr(24),
						                                      (uint32_t)jit_block_start_pc);
						ns_m18_nr_dump(regs_ptr());        // S48 FM-1: loader-walk node dump
						ns_m18_wildtrap(regs_ptr());      // S48 #48-Y: latch first wild-RAM entry
							ns_m18_excentry(regs_ptr(), (uint32_t)jit_block_start_pc);      // #63/#1253: raw exception-range/r24 sample
							ns_m18_nulltarget(regs_ptr(), (uint32_t)jit_block_start_pc);  // #63: null control-transfer catcher
						ns_m18_ndrv_walk_trace(regs_ptr());// S48 FM-1: GetNamedResource query trace
							ns_m18_nr_trap(regs_ptr());       // #76: install the real $ABE9 NameRegistry trap handler
						ns_m18_cfm_connect(regs_ptr());   // #101: drive ConnectLibrary for NRLib -> real $ABE9 RD
						ns_m18_nrlib_pef_finalize((uint32_t)jit_block_start_pc); // #101: FAITHFUL FIX (gated NS_M18_NRLIB_PEF_FINALIZE, default-off) live-CFM GetSharedLibrary @ prepare#2
						ns_m18_gsl_census((uint32_t)jit_block_start_pc, regs_ptr()); // #480: NON-SAMPLING by-name GetSharedLibrary census @0x500df890 (gated NS_M18_GSL_CENSUS, default-off)
						ns_m18_driver_irq_census((uint32_t)jit_block_start_pc, regs_ptr()); // #331: every DriverServices handler-tuple call
						ns_m18_v0213_interrupt_attach_block((uint32_t)jit_block_start_pc); // #436 v02.13 DIAGNOSTIC: guest-API interrupt attachment before ATA AddBus
						snap68k_check((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
						t68k_trace((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);  // NS_M18_TRACE_68K: robust 68k-RAM window tracer
						ns_m18_nr_demand_check((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);  // #216 Part B: READ-ONLY $abe9 NameRegistry demand-audit (NS_M18_NR_DEMAND, default-off)
						ns_m18_exit_shell_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_M18_PROBE68K_MEM: 68k reg/low-mem snapshot at a 68k r24 PC.
						probe68k_state(regs_ptr(), (uint32_t)jit_block_start_pc);
						}
						ns_m18_mixedmode_resume_join(regs_ptr(), (uint32_t)jit_block_start_pc);
						ns_m18_xcur_first_68k_join(regs_ptr(), (uint32_t)jit_block_start_pc);
						// #2848: one-shot first real DR 68k dispatch marker (arena-gated).
						if (__builtin_expect(!s_dr68k_first_seen, false) &&
						    ns_dr_r24_live((uint32_t)jit_block_start_pc))
							ns_dr68k_first_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_PROBE_68K: 68k-PC probe at the same DR dispatch hook.
						if (__builtin_expect(s_probe68k_state != 0, false))
							probe68k_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_NM_TRACE: Notification Manager receipts, self-gated beside the probe.
						if (__builtin_expect(s_nm_trace_state != 0, false))
							ns_nm_trace_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_M18_JSR_LEDGER (#1151): ordered single-event ledger for one
						// 68k window. Self-gated, OUTSIDE the block-observers banks.
						if (__builtin_expect(s_jsrl_state != 0, false))
							jsrl_record((uint32_t)gpr(24), (uint32_t)gpr(1),
							            (uint32_t)jit_block_start_pc);
						// NS_M18_FRAME_WATCH (#1151): stack-side frame watcher,
						// same lane/gating discipline as the ledger above.
						if (__builtin_expect(s_fw_state != 0, false))
							fw_record((uint32_t)gpr(24), (uint32_t)gpr(1),
							          (uint32_t)jit_block_start_pc);
						// NS_M18_DWELL_WORK (#1166): same lane, same gating.
						if (__builtin_expect(s_dw_state == 1, false))
							dw_record((uint32_t)gpr(24));
						// NS_M18_VECTOR_HIST (#1166): same lane, same gating.
						if (__builtin_expect(s_vh_state == 1, false))
							vh_record((uint32_t)gpr(24));
						if (__builtin_expect(s_vmcs_state == 1, false))
							vmcs_record((uint32_t)gpr(24), (uint32_t)gpr(1));
						if (__builtin_expect(ns_boot_phase_68k_armed(), false))
							ns_boot_phase_68k_check(regs_ptr(), (uint32_t)jit_block_start_pc);
							// #201-class detector: poll for the "zone-built" milestone (the
							// earliest COMPARABLE zone state - SysZone!=0 after 68k InitZone).
							// Self-gated (armed + one-shot latch): zero cost when unset.
							if (__builtin_expect(block_observers, false))
								ns_bootstate_poll(ns_m18_zone_rdword);
						// NS_INTERP_RING: RAM-block JIT entry capture (see iring_jit_block).
						if (__builtin_expect(iring_check_enabled() > 0, false))
							iring_jit_block(this, (uint32_t)jit_block_start_pc, (uint32_t)lr());
						// NS_M18_DECODE_TRACE: JIT block-entry containment hook (default-OFF).
						if (__builtin_expect(block_observers, false))
							dtrace_block_entry_check((uint32)jit_block_start_pc);
						if (__builtin_expect(ns_m18_ata_accept_enabled(), false))
							ns_m18_ata_accept_block(this, (uint32)jit_block_start_pc);
						// NS_PROBE_PC: dump registers/memory at specified block-entry PCs.
						// This site sees native entry, not chained native instructions.
						ns_runtime_pc_observe(regs_ptr(), (uint32_t)jit_block_start_pc, RPC_NATIVE);
						// Parsed once; up to PROBE_MAX compares per block when active.
						{
							// Normally already armed eagerly in execute() at depth 1 (#1256);
							// kept as a self-latching fallback for any entry that bypasses it.
							if (__builtin_expect(s_probe_count < 0, false))
								ns_probe_pc_arm();
							if (__builtin_expect(s_probe_count > 0, false)) {
								s_probe_lane_obs++;   // liveness: this lane executed (see [PROBE-SUM])
								uint32_t bpc = (uint32_t)jit_block_start_pc;
								for (int pi = 0; pi < s_probe_count; pi++) {
									if (s_probes[pi].pc == bpc) {
										probe_entry *pe = &s_probes[pi];
										pe->visits++;
										bool fire;
										if (pe->gate_always || pe->gate_lr || pe->gate_reg >= 0) {
											// Register-gated: only the matching visits, every
											// one up to the cap (no logarithmic thinning).
											// LR is sampled at block entry, before this block can
											// overwrite the direct-caller identity it selects.
											if (!pe->gate_always) {
												uint32_t gate_actual = pe->gate_lr
													? (uint32_t)lr()
													: (uint32_t)gpr(pe->gate_reg);
												if (gate_actual != pe->gate_val)
													continue;
											}
											/* Skip a measured hot prefix before applying the cap. This
											 * keeps a later transition observable without unbounded logs
											 * or changing JIT chaining to reach it. */
											fire = pe->gate_hits >= pe->gate_skip &&
											    pe->gate_hits - pe->gate_skip < pe->gate_cap;
											pe->gate_hits++;
										} else {
											fire = probe_should_log(pe->visits);
										}
										if (fire) {
											fprintf(stderr, "[PROBE 0x%08x visit=%llu]",
											        bpc, (unsigned long long)pe->visits);
											if (pe->dump_all) {
												fprintf(stderr, "\n");
												for (int ri = 0; ri < 32; ri++) {
													fprintf(stderr, "  r%-2d = 0x%08x", ri, (uint32_t)gpr(ri));
													if ((ri & 3) == 3) fprintf(stderr, "\n");
												}
												fprintf(stderr, "  CR  = 0x%08x  LR  = 0x%08x  CTR = 0x%08x\n",
												        cr().get(), (uint32_t)lr(), (uint32_t)ctr());
											} else {
												for (int fi = 0; fi < pe->n_fields; fi++)
													ns_m18_probe_emit_field(pe->fields[fi], this);
												fprintf(stderr, "\n");
											}
											fflush(stderr);
										}
									}
								}
							}
						}
						/* The C ABI owns materialized registers immediately before native
						 * entry; observing after fn would see advanced copy pointers. */
						if (__builtin_expect(jit_block_start_pc == 0x500f4e40u ||
						                     jit_block_start_pc == 0x500f4f44u, false))
							ns_nk_copy_entry_audit(regs_ptr(), jit_block_start_pc);
						ns_wp4_ext_observe_native(regs_ptr(), jit_block_start_pc, execute_depth);
						wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),jit_block_start_pc);
                        const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),jit_block_start_pc,0,true);
						// B1 profiler: count block executions + timing (guarded, ~0 cost when off)
						if (__builtin_expect(jit_profile_enabled, false)) {
							jit_profile_counts[jit_block_start_pc]++;
							jit_profile_total++;
							uint64_t t0 = jit_profile_now();
							ppc_jit_invoke(fn, (void*)regs_ptr());
							jit_profile_time[jit_block_start_pc] += jit_profile_now() - t0;
						} else if (__builtin_expect(ns_icount_verify(), false)) {
							/* #1951 NS_ICOUNT_EXACT=verify (sampled; see ns_icount_verify_dispatch) */
							ns_icount_verify_dispatch(fn, regs_ptr(), (uint32)jit_block_start_pc,
								[this](uint32 op, uint32 ipc) { pc() = ipc; decode(op)->execute(this, op); });
						} else {
							ppc_jit_invoke(fn, (void*)regs_ptr());
						}
						wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),true);
						if (__builtin_expect(chain_log_enabled && jit_block_start_pc == 0x50132ec8, false)) {
							int &chain_log_budget = g_cpu_boot_state.chain_log_budget;
							if (chain_log_budget > 0) {
								chain_log_budget--;
								uint32 exit_pc = pc();
								fprintf(stderr, "[CHAIN] exit=%08x ring:", exit_pc);
								for (int i = 0; i < 8; i++)
									fprintf(stderr, " %08x", dispatch_ring[(dispatch_ring_idx - 8 + i) & 7]);
								fprintf(stderr, "\n");
							}
						}
					}
					ns_dispatch_observe_settle_cold();
					return true;
				};
				/* Site 2 (block-to-block fast edge) differs from site 1 by design and is kept
				 * as it was: no chain-log ring, no RUNTIME-PC observe or late probe arm, no
				 * B1 profiler, its own probe output format and its own latches. */
				auto dobs_site2 = [this](ppc_jit_entry_fn fn,
				        uint32 jit_block_start_pc,
				        powerpc_registers &jit_verify_pre_state, int &jit_verify_n_insns)
				        __attribute__((noinline, cold)) -> bool {
					++s_dispatch_observe_cold;
					/* NS_M18_INTERP_WINDOW (item 1): fast-dispatch mirror of the site-1 hook.
					 * The DR MemMgr reaches its blocks via this block-to-block fast path, so the
					 * force-interp gate MUST be checked here too. */
					{
						int &iwin2 = s_dobs_iwin[1];   /* WP5 C1: file scope for the settle step */
						if (__builtin_expect(iwin2 < 0, false)) iwin2 = ns_iwindow_armed();
						if (__builtin_expect(iwin2 > 0 && fn != NULL, false) &&
						    ns_iwindow_force_interp(g_ns_recno, (uint32_t)jit_block_start_pc))
							fn = NULL;
					}
					if (!fn) {
						ns_dispatch_observe_settle_cold();
						return false;
					}
						/* Fast dispatch bypasses the ordinary native-entry site.
						 * Preserve the same first-resume token boundary here. */
						if (ns_m18_instruction_arena_pc(jit_block_start_pc)) {
							if (__builtin_expect(ns_mrt_token.live, 0))
								ns_mrt_arena_resume(jit_block_start_pc);
							if (__builtin_expect(ns_mrt_track_flag != 0, 0) &&
							    jit_block_start_pc == 0x6806d7e0u)
								ns_mrt_vec_dispatch(regs_ptr());
						}
						if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(3, (uint32_t)jit_block_start_pc, (uint32_t)regs().msr);   /* #1621 S0 */
						if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(3, (uint32_t)jit_block_start_pc);   /* #1621 Q7 */
						if (__builtin_expect(jit_verify_enabled, false)) {
							memcpy(&jit_verify_pre_state, regs_ptr(), sizeof(powerpc_registers));
							jit_verify_n_insns = ppc_jit_aarch64_lookup_n_insns(jit_block_start_pc);
						}
						// NS_SEED_MEM (PC-triggered): apply seeds at this block entry.
						// Inline-guarded like NS_PROBE_PC so it is ~0 cost on the hot
						// dispatch path when no seeds are set (-1 -> parse once -> 0 forever).
						if (__builtin_expect(s_seed_count != 0, false))
							ns_seed_mem_check_pc((uint32_t)jit_block_start_pc);
						// NS_M18_SNAPSHOT_AT (fast-dispatch site): mirror of the site-1 snapshot
						// hook. The NK reaches its block (e.g. 0xF10000) via this fast block-to-block
						// path, which bypasses site 1 — so the snapshot MUST be checked here too.
						{
							int &snap_armed2 = s_dobs_snap[1];   /* WP5 C1: file scope for the settle step */
							if (__builtin_expect(snap_armed2 != 0, false)) {
								if (snap_armed2 < 0) snap_armed2 = ns_checkpoint_snapshot_armed();
								if (snap_armed2)
									ns_checkpoint_maybe_snapshot((uint32_t)jit_block_start_pc,
									        regs_ptr(), (uint32_t)sizeof(powerpc_registers),
									        RAMBaseHost, RAMSize);
							}
						}
						// #1300: per-selector census at the arena $FE06 VMDispatch bridge
						// (NS_VM_SELECTOR_CENSUS, default-OFF). Deliberately OUTSIDE the
						// ns_m18_block_observers_armed() bank: that bank is blind after the
						// VM shadow publishes, which is exactly the window the VM selectors
						// are called in.
						if (__builtin_expect(s_dr_arena_hook_armed != 0, false))
							ns_vm_selector_census_observe(regs_ptr(), (uint32_t)jit_block_start_pc);
						const bool block_observers = ns_m18_block_observers_armed();
						if (__builtin_expect(block_observers, false)) {
						// NS_DR_R24_RING: capture-only 68k-PC transition ring (M6a Wave 2 recon).
						r24ring_record((uint32_t)gpr(24), (uint32_t)gpr(27),
						                 (uint32_t)jit_block_start_pc);
						psc_record((uint32_t)gpr(24), regs_ptr());
						sel12_record((uint32_t)gpr(24), regs_ptr());
						ns_dr_r24_alloc_snapshot((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);
						}
						// [PROGRESS-HWM]: un-foolable distinct-68k-PC guest-progress high-water mark.
						ns_progress_hwm_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
						// #2847 PK: NS_PK_REF_DUMP reference capture + newclassic witnesses.
						// One predictable branch when neither is armed (state latches to 0).
						if (__builtin_expect(g_pk_block_hook_state != 0, false))
							PkBlockHook(regs_ptr(), (uint32_t)jit_block_start_pc);
						if (__builtin_expect(s_bombpc_state != 0, false))
							ns_bombpc_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc, regs_ptr());
						if (__builtin_expect(block_observers, false)) {
						// #269 SP-tooling: 68k A7 (=gpr(1), disasm-confirmed) trajectory trace.
						a7trace_record((uint32_t)gpr(24), (uint32_t)gpr(1), (uint32_t)jit_block_start_pc);
						// NS_M18_REACH: non-perturbing 68k-PC reach latch (reachability only,
						// or with optional register snapshot gated on an in-arena DR dispatch —
						// see NS_M18_REACH above; bpc lets it reject stale-r24 A-trap excursions).
						reach_latch_record((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);
						ns_vm_postpublish_continuation_tuple(regs_ptr(), (uint32_t)gpr(24),
						                                      (uint32_t)jit_block_start_pc);
						ns_m18_nr_dump(regs_ptr());        // S48 FM-1: loader-walk node dump
						ns_m18_wildtrap(regs_ptr());      // S48 #48-Y: latch first wild-RAM entry
							ns_m18_excentry(regs_ptr(), (uint32_t)jit_block_start_pc);      // #63/#1253: raw exception-range/r24 sample
							ns_m18_nulltarget(regs_ptr(), (uint32_t)jit_block_start_pc);  // #63: null control-transfer catcher
						ns_m18_ndrv_walk_trace(regs_ptr());// S48 FM-1: GetNamedResource query trace
							ns_m18_nr_trap(regs_ptr());       // #76: install the real $ABE9 NameRegistry trap handler
						ns_m18_cfm_connect(regs_ptr());   // #101: drive ConnectLibrary for NRLib -> real $ABE9 RD
						ns_m18_nrlib_pef_finalize((uint32_t)jit_block_start_pc); // #101: FAITHFUL FIX (gated NS_M18_NRLIB_PEF_FINALIZE, default-off) live-CFM GetSharedLibrary @ prepare#2
						ns_m18_gsl_census((uint32_t)jit_block_start_pc, regs_ptr()); // #480: NON-SAMPLING by-name GetSharedLibrary census @0x500df890 (gated NS_M18_GSL_CENSUS, default-off)
						ns_m18_driver_irq_census((uint32_t)jit_block_start_pc, regs_ptr()); // #331: every DriverServices handler-tuple call
						ns_m18_v0213_interrupt_attach_block((uint32_t)jit_block_start_pc); // #436 v02.13 DIAGNOSTIC: guest-API interrupt attachment before ATA AddBus
						snap68k_check((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
						t68k_trace((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);  // NS_M18_TRACE_68K: robust 68k-RAM window tracer
						ns_m18_nr_demand_check((uint32_t)gpr(24), regs_ptr(), (uint32_t)jit_block_start_pc);  // #216 Part B: READ-ONLY $abe9 NameRegistry demand-audit (NS_M18_NR_DEMAND, default-off)
						ns_m18_exit_shell_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_M18_PROBE68K_MEM: 68k reg/low-mem snapshot at a 68k r24 PC.
						probe68k_state(regs_ptr(), (uint32_t)jit_block_start_pc);
						}
						ns_m18_mixedmode_resume_join(regs_ptr(), (uint32_t)jit_block_start_pc);
						ns_m18_xcur_first_68k_join(regs_ptr(), (uint32_t)jit_block_start_pc);
						// #2848: one-shot first real DR 68k dispatch marker (arena-gated).
						if (__builtin_expect(!s_dr68k_first_seen, false) &&
						    ns_dr_r24_live((uint32_t)jit_block_start_pc))
							ns_dr68k_first_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_PROBE_68K: 68k-PC probe at the same DR dispatch hook.
						if (__builtin_expect(s_probe68k_state != 0, false))
							probe68k_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_NM_TRACE: Notification Manager receipts, self-gated beside the probe.
						if (__builtin_expect(s_nm_trace_state != 0, false))
							ns_nm_trace_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						// NS_M18_JSR_LEDGER (#1151): ordered single-event ledger for one
						// 68k window. Self-gated, OUTSIDE the block-observers banks.
						if (__builtin_expect(s_jsrl_state != 0, false))
							jsrl_record((uint32_t)gpr(24), (uint32_t)gpr(1),
							            (uint32_t)jit_block_start_pc);
						// NS_M18_FRAME_WATCH (#1151): stack-side frame watcher,
						// same lane/gating discipline as the ledger above.
						if (__builtin_expect(s_fw_state != 0, false))
							fw_record((uint32_t)gpr(24), (uint32_t)gpr(1),
							          (uint32_t)jit_block_start_pc);
						// NS_M18_DWELL_WORK (#1166): same lane, same gating.
						if (__builtin_expect(s_dw_state == 1, false))
							dw_record((uint32_t)gpr(24));
						// NS_M18_VECTOR_HIST (#1166): same lane, same gating.
						if (__builtin_expect(s_vh_state == 1, false))
							vh_record((uint32_t)gpr(24));
						if (__builtin_expect(s_vmcs_state == 1, false))
							vmcs_record((uint32_t)gpr(24), (uint32_t)gpr(1));
						if (__builtin_expect(ns_boot_phase_68k_armed(), false))
							ns_boot_phase_68k_check(regs_ptr(), (uint32_t)jit_block_start_pc);
							// #201-class detector: poll for the "zone-built" milestone (the
							// earliest COMPARABLE zone state - SysZone!=0 after 68k InitZone).
							// Self-gated (armed + one-shot latch): zero cost when unset.
							if (__builtin_expect(block_observers, false))
								ns_bootstate_poll(ns_m18_zone_rdword);
						// NS_INTERP_RING: RAM-block JIT entry capture (see iring_jit_block).
						if (__builtin_expect(iring_check_enabled() > 0, false))
							iring_jit_block(this, (uint32_t)jit_block_start_pc, (uint32_t)lr());
						// NS_M18_DECODE_TRACE: JIT block-entry containment hook (default-OFF).
						if (__builtin_expect(block_observers, false))
							dtrace_block_entry_check((uint32)jit_block_start_pc);
						if (__builtin_expect(ns_m18_ata_accept_enabled(), false))
							ns_m18_ata_accept_block(this, (uint32)jit_block_start_pc);
						if (__builtin_expect(s_probe_count > 0, false)) {
							s_probe_lane_obs++;   // liveness: this lane executed (see [PROBE-SUM])
							uint32_t bpc = (uint32_t)jit_block_start_pc;
							for (int pi = 0; pi < s_probe_count; pi++) {
								if (s_probes[pi].pc == bpc) {
									probe_entry *pe = &s_probes[pi];
									pe->visits++;
									bool fire;
								if (pe->gate_always || pe->gate_lr || pe->gate_reg >= 0) {
										// Keep interpreter and JIT probe selection identical:
										// architectural LR names the direct caller at entry.
									if (!pe->gate_always) {
										uint32_t gate_actual = pe->gate_lr
											? (uint32_t)lr()
											: (uint32_t)gpr(pe->gate_reg);
										if (gate_actual != pe->gate_val)
											continue;
									}
										fire = pe->gate_hits >= pe->gate_skip &&
										    pe->gate_hits - pe->gate_skip < pe->gate_cap;
										pe->gate_hits++;
									} else {
										fire = probe_should_log(pe->visits);
									}
									if (fire) {
										fprintf(stderr, "[PROBE 0x%08x visit=%llu]", bpc, (unsigned long long)pe->visits);
										if (pe->dump_all) {
											fprintf(stderr, "\n");
											for (int ri = 0; ri < 32; ri++) {
												fprintf(stderr, "  r%-2d = 0x%08x", ri, (uint32_t)gpr(ri));
												if ((ri & 3) == 3) fprintf(stderr, "\n");
											}
											fprintf(stderr, "  CR=0x%08x LR=0x%08x CTR=0x%08x\n",
											        (uint32_t)cr().get(), (uint32_t)lr(), (uint32_t)ctr());
										}
										for (int fi = 0; fi < pe->n_fields; fi++)
											ns_m18_probe_emit_field(pe->fields[fi], this);
										fprintf(stderr, "\n");
									}
									fflush(stderr);
								}
							}
						}
						/* The C ABI owns materialized registers immediately before native
						 * entry; observing after fn would see advanced copy pointers. */
						if (__builtin_expect(jit_block_start_pc == 0x500f4e40u ||
						                     jit_block_start_pc == 0x500f4f44u, false))
							ns_nk_copy_entry_audit(regs_ptr(), jit_block_start_pc);
						ns_wp4_ext_observe_native(regs_ptr(), jit_block_start_pc, execute_depth);
						wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),jit_block_start_pc);
                        const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),jit_block_start_pc,0,true);
						if (__builtin_expect(ns_icount_verify(), false))   /* #1951, as at site 1 */
							ns_icount_verify_dispatch(fn, regs_ptr(), (uint32)jit_block_start_pc,
								[this](uint32 op, uint32 ipc) { pc() = ipc; decode(op)->execute(this, op); });
						else
							ppc_jit_invoke(fn, (void*)regs_ptr());
						wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),true);
					ns_dispatch_observe_settle_cold();
					return true;
				};
				auto dobs_verify_post = [this](uint32 jit_block_start_pc,
				        powerpc_registers &jit_verify_pre_state, int jit_verify_n_insns)
				        __attribute__((noinline, cold)) {
					/* ---- NS_JIT_VERIFY: compare JIT output against interpreter ---- */
					if (__builtin_expect(jit_verify_enabled && jit_verify_n_insns > 0, false)) {
						/* Report budget: once it hits 0 the oracle stops checking EVERY
						 * subsequent block for the rest of the boot (entry-gated below), so a
						 * low budget makes verify go dark early — covering only the front of
						 * boot, not the eviction-heavy later workload. Default 20 (quiet);
						 * override with NS_JIT_VERIFY_BUDGET=N for whole-boot coverage. */
						int &verify_divergence_budget = g_cpu_boot_state.verify_divergence_budget;
						if (verify_divergence_budget < 0) {
							const char *b = getenv("NS_JIT_VERIFY_BUDGET");
							verify_divergence_budget = (b && atoi(b) > 0) ? atoi(b) : 20;
							fprintf(stderr, "[VERIFY] divergence report budget = %d%s\n",
							        verify_divergence_budget, (b && atoi(b) > 0) ? " (NS_JIT_VERIFY_BUDGET)" : " (default)");
						}
						/* NS_JIT_VERIFY_PC=LO:HI (hex): targeted-PC verify — restrict the
						 * oracle to blocks whose start PC is in [LO,HI). Lets you re-check one
						 * suspect range without the whole-boot interp-replay slowdown (the
						 * budget/timing trap, OPTIMIZATION-PLAN 0b-extra4). Unset = all in-range. */
						uint32_t &verify_pc_lo = g_cpu_boot_state.verify_pc_lo;
						uint32_t &verify_pc_hi = g_cpu_boot_state.verify_pc_hi;
						int &verify_pc_checked = g_cpu_boot_state.verify_pc_checked;
						if (!verify_pc_checked) {
							verify_pc_checked = 1;
							const char *p = getenv("NS_JIT_VERIFY_PC");
							unsigned lo = 0, hi = 0;
							if (p && *p && sscanf(p, "%x:%x", &lo, &hi) == 2 && hi > lo) {
								verify_pc_lo = lo; verify_pc_hi = hi;
								fprintf(stderr, "[VERIFY] PC scope = [%08x,%08x) (NS_JIT_VERIFY_PC)\n", lo, hi);
							}
						}
						/* After a divergence, skip the next few in-range blocks before
						 * re-checking so a single bug doesn't cascade into a wall of false
						 * divergences. Counts DOWN to 0 (was a latching bool that, once set,
						 * gated its own clearing branch and silenced verify for the whole run). */
						int &verify_suppress_blocks = g_cpu_boot_state.verify_suppress_blocks;
						/* blocks, insns, srr, msr/sr, sprg, clean (#2927 coverage line below) */
						uint64_t (&verify_cov)[6] = g_cpu_boot_state.verify_cov;
						/* Skip blocks that end with bl/bctrl to the Mixed Mode dispatch
						 * area (0x10100000-0x10110000) or any callee — these produce
						 * cascading false divergences because the interpreter follows
						 * the call through a different dispatch path.  Also skip if a
						 * prior divergence poisoned the register state (suppress until
						 * we see a clean block). */
						bool has_link_call = false;
						{
							uint32 last_op = vm_read_memory_4(jit_block_start_pc + (jit_verify_n_insns - 1) * 4);
							uint32 pri = last_op >> 26;
							bool lk = last_op & 1;
							if (lk && (pri == 18 || pri == 16 ||
							           (pri == 19 && (((last_op >> 1) & 0x3FF) == 16 ||
							                         ((last_op >> 1) & 0x3FF) == 528))))
								has_link_call = true;
						}
						/* NS_JIT_VERIFY_PC override: when an explicit PC scope is set, honor it for ANY
						 * range (incl. the relocated NK 0x00f1xxxx) — the default RAM-only gate
						 * (RAMBase..RAMBase+0x10000000) otherwise excludes the NK handler we want to
						 * verify (S3 MixedMode-wall: is the JIT mis-compiling RunAlternateContext
						 * 0x00f143xx?). #1163: the default was hardcoded 0x10000000..0x20000000, stale
						 * on the NewWorld phys-zero profile where RAMBase==0 (commit db4be3e0d). */
						if (verify_divergence_budget > 0 && !has_link_call && verify_suppress_blocks == 0 &&
						    (verify_pc_hi != 0
						       ? (jit_block_start_pc >= verify_pc_lo && jit_block_start_pc < verify_pc_hi)
						       : guest_range_ok(jit_block_start_pc, RAMBase, 0x10000000))) {   // #1173: guest_ptr_bounds.h
							/* Save post-JIT state */
							powerpc_registers jit_state;
							memcpy(&jit_state, regs_ptr(), sizeof(powerpc_registers));

							/* No-op skip (X1): if fn() changed nothing (e.g. it bailed at the entry
							 * spcflags poll, storing block_start to PC and returning), there is nothing
							 * to verify and re-running the interpreter would falsely 'execute' the block.
							 * memcmp covers all of powerpc_registers (incl. CR/XER/FPSCR/PC); both are
							 * memcpy copies of the same struct so padding matches. A legit loop-to-start
							 * is NOT skipped - its iteration changed registers. */
							bool jit_changed = (memcmp(&jit_state, &jit_verify_pre_state, sizeof(powerpc_registers)) != 0);
							if (jit_changed) {

							/* Restore pre-block state and re-run the interpreter, mirroring the JIT
							 * block's single-block control flow (X1 fix i). A JIT block runs LINEARLY
							 * until the first conditional branch (bc, opcode 16 - BOTH arms epilogue to
							 * the dispatcher, taken or not) or an unconditional terminator/taken branch.
							 * Execute each insn, then stop when PC left the sequential path (pc != cur+4:
							 * a taken branch/terminator) OR the insn was a bc (its not-taken arm leaves
							 * pc=cur+4 yet still ends the block; dead code the compiler emits past it
							 * inflates jit_verify_n_insns, so the cap alone won't stop here). The OLD
							 * 'stop when pc leaves [start,end)' rule re-iterated loops, followed blr
							 * returns, and ran into post-bc dead code - false-positive classes 2/4/5
							 * (OPTIMIZATION-PLAN 0b-extra4). Requires NS_JIT_NO_CHAIN=1 (else jit_state is
							 * end-of-chain). Cleans the control-structural classes; memory-dependent
							 * blocks correctly stay SUSPECT until fix (ii). */
							memcpy(regs_ptr(), &jit_verify_pre_state, sizeof(powerpc_registers));
							for (int vi = 0; vi < jit_verify_n_insns; vi++) {
								uint32 cur_pc_v = pc();
								uint32 opcode = vm_read_memory_4(cur_pc_v);
								const instr_info_t *ii = decode(opcode);
								/* #2927 in-band coverage: count replayed words by class. */
								++verify_cov[1];
								if ((opcode >> 26) == 31) {
									const uint32 vxo = (opcode >> 1) & 0x3ff;
									const uint32 vspr = ((opcode >> 16) & 0x1f) | ((opcode >> 6) & 0x3e0);
									if (vxo == 83 || vxo == 595 || vxo == 659) ++verify_cov[3];
									else if ((vxo == 339 || vxo == 467) && (vspr == 26 || vspr == 27)) ++verify_cov[2];
									else if ((vxo == 339 || vxo == 467) && vspr >= 272 && vspr <= 275) ++verify_cov[4];
								}
								wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),pc());
								ii->execute(this, opcode);
								if (pc() != cur_pc_v + 4 || (opcode >> 26) == 16)
									break; /* JIT block exited here (taken branch/terminator, or bc either arm) */
							}

							/* Compare post-interpreter state against post-JIT state */
							bool match = true;
							for (int i = 0; i < 32; i++) {
								if (gpr(i) != jit_state.gpr[i]) {
									fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: GPR%d interp=0x%08x jit=0x%08x\n",
									        jit_block_start_pc, i, gpr(i), jit_state.gpr[i]);
									match = false;
								}
							}
							if (cr().get() != jit_state.cr.get()) {
								fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: CR interp=0x%08x jit=0x%08x\n",
								        jit_block_start_pc, cr().get(), jit_state.cr.get());
								match = false;
							}
							if (lr() != jit_state.lr) {
								fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: LR interp=0x%08x jit=0x%08x\n",
								        jit_block_start_pc, (uint32)lr(), (uint32)jit_state.lr);
								match = false;
							}
							if (ctr() != jit_state.ctr) {
								fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: CTR interp=0x%08x jit=0x%08x\n",
								        jit_block_start_pc, (uint32)ctr(), (uint32)jit_state.ctr);
								match = false;
							}
							if (xer().get_ca() != jit_state.xer.get_ca() ||
							    xer().get_ov() != jit_state.xer.get_ov() ||
							    xer().get_so() != jit_state.xer.get_so()) {
								fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: XER interp=so%d,ov%d,ca%d jit=so%d,ov%d,ca%d\n",
								        jit_block_start_pc,
								        xer().get_so(), xer().get_ov(), xer().get_ca(),
								        jit_state.xer.get_so(), jit_state.xer.get_ov(), jit_state.xer.get_ca());
								match = false;
							}
							if (pc() != jit_state.pc) {
								fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: PC interp=0x%08x jit=0x%08x\n",
								        jit_block_start_pc, (uint32)pc(), (uint32)jit_state.pc);
								match = false;
							}
							/* #2927: the JIT stores SRR0/SRR1 natively (SPRG0-3 stay bridged); compare all six. */
							for (int i = 0; i < 6; i++) {
								const uint32 iv = i < 4 ? regs().sprg[i] : (i == 4 ? regs().srr0 : regs().srr1);
								const uint32 jv = i < 4 ? jit_state.sprg[i] : (i == 4 ? jit_state.srr0 : jit_state.srr1);
								if (iv != jv) {
									fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: SPR%s%d interp=0x%08x jit=0x%08x\n",
									        jit_block_start_pc, i < 4 ? "G" : "SRR", i < 4 ? i : i - 4, iv, jv);
									match = false;
								}
							}
							/* FPR + VR: the boot-time oracle now also catches floating-point and
							 * AltiVec divergence (e.g. the ev_mixed bugs in real software), not just
							 * GPR/CR/flags. Bit-exact compare; jit_state already snapshots the full
							 * register file. (Mirrors the harness REGDUMP FPR/VR addition.) */
							for (int i = 0; i < 32; i++) {
								uint64 ib; double id = fpr(i); memcpy(&ib, &id, sizeof(ib));
								if (ib != jit_state.fpr[i].j) {
									fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: FPR%d interp=%016llx jit=%016llx\n",
									        jit_block_start_pc, i, (unsigned long long)ib, (unsigned long long)jit_state.fpr[i].j);
									match = false;
								}
							}
							for (int i = 0; i < 32; i++) {
								if (vr(i).j[0] != jit_state.vr[i].j[0] || vr(i).j[1] != jit_state.vr[i].j[1]) {
									fprintf(stderr, "[VERIFY] DIVERGENCE block %08x: VR%d interp=%016llx%016llx jit=%016llx%016llx\n",
									        jit_block_start_pc, i,
									        (unsigned long long)vr(i).j[1], (unsigned long long)vr(i).j[0],
									        (unsigned long long)jit_state.vr[i].j[1], (unsigned long long)jit_state.vr[i].j[0]);
									match = false;
								}
							}

							/* #2927 in-band coverage.  The oracle printed only divergences, so a clean
							 * run could not be told apart from one that compared nothing (budget
							 * spent, PC window missed).  Cumulative line after each of the first 64
							 * compared blocks, then every 2^18; read the LAST one.  Classes: SRR0/1
							 * moves and mfmsr/mfsr/mfsrin (native since #2927) and SPRG0-3 moves. */
							++verify_cov[0];
							if (match) ++verify_cov[5];
							if (verify_cov[0] <= 64 || (verify_cov[0] & 0x3ffff) == 0)
								fprintf(stderr, "[VERIFY-COVERAGE] compared_blocks=%llu clean=%llu diverged=%llu "
								        "replayed_insns=%llu srr_moves=%llu mfmsr_mfsr=%llu sprg_moves=%llu\n",
								        (unsigned long long)verify_cov[0], (unsigned long long)verify_cov[5],
								        (unsigned long long)(verify_cov[0] - verify_cov[5]),
								        (unsigned long long)verify_cov[1], (unsigned long long)verify_cov[2],
								        (unsigned long long)verify_cov[3], (unsigned long long)verify_cov[4]);
							if (!match) {
								/* Per-block report dedup (X1): a block that diverges on EVERY visit (e.g. a
								 * memory-RMW counter like 100fd0e0) would otherwise consume the whole report
								 * budget and blind the oracle to the rest of boot. Report each distinct block
								 * PC once, then suppress further reports so the budget covers many distinct
								 * blocks. (Per-process; reset only by restart.) */
								uint32_t (&reported_pcs)[1024] = g_cpu_boot_state.reported_pcs;
								int &reported_n = g_cpu_boot_state.reported_n;
								bool already_reported = false;
								for (int k = 0; k < reported_n; k++)
									if (reported_pcs[k] == jit_block_start_pc) { already_reported = true; break; }
								if (!already_reported) {
									if (reported_n < 1024) reported_pcs[reported_n++] = jit_block_start_pc;

								/* Classify the record so the log is triagable instead of a wall
								 * of noise (OPTIMIZATION-PLAN 0b-extra4). If interp and JIT agree
								 * on the exit PC, they took the SAME control flow, so a register
								 * divergence is a real-bug CANDIDATE -> SUSPECT. If the exit PC
								 * differs, they took different paths (chaining / blr-return /
								 * intra-block loop / conditional arm) and the whole record is a
								 * structural ARTIFACT of the differential oracle, not a codegen
								 * bug. CAVEAT: a memory read-modify-write block (load X; op; store
								 * X) also lands in SUSPECT, because the replay restores registers
								 * but not guest memory — disambiguate by the value stepping by 2
								 * across visits (JIT store + replay store), not 1. Triage:
								 * `grep '\[VERIFY\] SUSPECT'`. */
								bool pc_match = (pc() == jit_state.pc);
								fprintf(stderr, "[VERIFY] %s block %08x (exit PC %s)\n",
								        pc_match ? "SUSPECT" : "ARTIFACT-PC", jit_block_start_pc,
								        pc_match ? "matches: real-bug candidate (memory-RMW also lands here — check value steps by 2, not 1)"
								                 : "differs: structural artifact, not a codegen bug");
								verify_divergence_budget--;
								/* TUNABLE: cascade-suppression window (in-range blocks skipped
								 * after a divergence). 2 is a guess — line 1387 restores full
								 * jit_state and the next block recaptures pre_state from it, so
								 * interp and JIT start each block identically and cross-block
								 * poisoning shouldn't actually occur; this is belt-and-suspenders.
								 * If it ever needs adjustment, the symptoms are:
								 *   too LOW  -> [VERIFY] DIVERGENCE lines arrive in tight bursts
								 *               (a real bug echoing across consecutive blocks),
								 *               and verify_divergence_budget(20) drains fast.
								 *   too HIGH -> genuine, independent divergences get swallowed;
								 *               you see one report then suspicious silence even
								 *               though the JIT is still wrong downstream. */
								verify_suppress_blocks = 2;
								/* Dump the block's opcodes */
								fprintf(stderr, "[VERIFY] Block %08x (%d insns):", jit_block_start_pc, jit_verify_n_insns);
								for (int vi = 0; vi < jit_verify_n_insns; vi++) {
									uint32 op = vm_read_memory_4(jit_block_start_pc + vi * 4);
									fprintf(stderr, " %08x", op);
								}
								fprintf(stderr, "\n");
								if (verify_divergence_budget == 0)
									fprintf(stderr, "[VERIFY] Budget exhausted — further divergences suppressed\n");
							}

								}
							}
							/* Restore JIT state so execution continues correctly */
							memcpy(regs_ptr(), &jit_state, sizeof(powerpc_registers));
						} else if (verify_suppress_blocks > 0 &&
						           guest_range_ok(jit_block_start_pc, RAMBase, 0x10000000)) {   // #1173: guest_ptr_bounds.h
							/* Counting down a post-divergence cascade window. Only in-range
							 * blocks count — execution is overwhelmingly ROM (0x50xxxxxx), so
							 * decrementing on every block would drain this before any RAM block
							 * is skipped, making suppression a no-op. */
							verify_suppress_blocks--;
						}
					}
				};

				powerpc_registers jit_verify_pre_state;
				int jit_verify_n_insns = 0;
				dobs = ns_dispatch_observe_load();
				dobs_cold = ns_dispatch_observe_cold(dobs);   /* #2927 C4 3a: the ticks route bit alone stays hot */
				if (dobs_cold) {
					if (dobs_site1(fn, jit_block_start_pc, jblk, jit_verify_pre_state, jit_verify_n_insns))
						goto pdi_jit_post;
					fn = NULL;   /* an observer forced this block to interpret */
				}

				if (fn) {
					/* The uncached arena loop used to close a MemRetry token at its
					 * first resumed instruction. Native dispatch must do so before
					 * running that block; otherwise a later leaf access can inherit
					 * a token from an earlier fault. This is a block entry, not a
					 * count of interpreted arena instructions. */
					if (ns_m18_instruction_arena_pc(jit_block_start_pc)) {
						if (__builtin_expect(ns_mrt_token.live, 0))
							ns_mrt_arena_resume(jit_block_start_pc);
						if (__builtin_expect(ns_mrt_track_flag != 0, 0) &&
						    jit_block_start_pc == 0x6806d7e0u)
							ns_mrt_vec_dispatch(regs_ptr());
					}
					// #1300: per-selector census at the arena $FE06 VMDispatch bridge
					// (NS_VM_SELECTOR_CENSUS, default-OFF). Deliberately OUTSIDE the
					// ns_m18_block_observers_armed() bank: that bank is blind after the
					// VM shadow publishes, which is exactly the window the VM selectors
					// are called in.
					if (__builtin_expect(s_dr_arena_hook_armed != 0, false))
						ns_vm_selector_census_observe(regs_ptr(), (uint32_t)jit_block_start_pc);
					// [PROGRESS-HWM]: un-foolable distinct-68k-PC guest-progress high-water mark.
					ns_progress_hwm_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
					// #2848: one-shot first real DR 68k dispatch marker (arena-gated).
					if (__builtin_expect(!s_dr68k_first_seen, false) &&
					    ns_dr_r24_live((uint32_t)jit_block_start_pc))
					ns_dr68k_first_check(regs_ptr(), (uint32_t)jit_block_start_pc);
					/* The C ABI owns materialized registers immediately before native
					 * entry; observing after fn would see advanced copy pointers. */
					if (__builtin_expect(jit_block_start_pc == 0x500f4e40u ||
					                     jit_block_start_pc == 0x500f4f44u, false))
					ns_nk_copy_entry_audit(regs_ptr(), jit_block_start_pc);
					ppc_jit_invoke(fn, (void*)regs_ptr());
				  pdi_jit_post:
					deferred_dcache = false;
					/* Publication runs inside generated code.  Flushing there would unmap
					 * the instructions whose epilogue still has to return; this is the
					 * first dispatcher-owned safe boundary after the EMUL_OP. */
					ns_m18_vm_shadow_consume_jit_flush();
					if (dobs_cold)
						dobs_verify_post(jit_block_start_pc, jit_verify_pre_state, jit_verify_n_insns);
					/* Time-based heartbeat — file only, no stderr spam */
					{
						uint64_t &jit_block_count = g_cpu_boot_state.jit_block_count;
						double &last_t = g_cpu_boot_state.last_t;
						uint32_t &last_pc = g_cpu_boot_state.last_pc;
						int &stuck_count = g_cpu_boot_state.stuck_count;
						jit_block_count++;
						/* NS_LOG_FIRST_BLOCKS=N: dump the first N block-entry PCs to stderr — the
						 * boot path. Only ~27 blocks run before the parcels nanokernel deadlock, so a
						 * few hundred capture the whole init->fault->spinlock sequence. Off by default. */
						{
							static int fb = -1;
							if (fb < 0) { const char *e = getenv("NS_LOG_FIRST_BLOCKS"); fb = e ? atoi(e) : 0; }
							if (fb > 0 && jit_block_count <= (uint64_t)fb) {
								fprintf(stderr, "[FB %llu] pc=%08x\n",
								        (unsigned long long)jit_block_count, (uint32_t)jit_block_start_pc);
								if (jit_block_count == (uint64_t)fb) fflush(stderr);
							}
							/* Ad-hoc diagnostic probes replaced by NS_PROBE_PC env var
							 * (parsed at JIT init, checked pre-dispatch). See CLAUDE.md. */
						}
						/* Region profiling: classify by block ENTRY pc (jit_block_start_pc),
						 * since the exit pc may be in a different region. */
						rgn_jit_blocks[rgn_classify(jit_block_start_pc)]++;
						/* #2871 NS_READY_CPU: [READY-WORK], the JIT work counters at [READY]
						 * (<= 4096 blocks late; JIT lane only).  Kept OUTSIDE the 4096-block guard
						 * below: test_timed_ram_dump extracts that guard up to ns_timed_ram_check
						 * and pins its brace ancestry (as on khawkins98/classic-pk12 232ff6b32). */
						/* #2927 C4 3a follow-up: bound the Ticks route bit on an arm whose producer
						 * is never reached (ns_guest_ticks_route_check); one predictable test per
						 * 4096 C dispatches, and none once the latch has fired. */
						if ((jit_block_count & 0xFFF) == 0 && __builtin_expect(s_guest_ticks_unseen, false))
							(void)ns_guest_ticks_route_check(jit_block_count);
						/* #2927 C4 stage 3b: the wall-clock spacing of the 4096-C-dispatch cadence the
						 * boot ladder, native_wire_poll and timed checks below ride on (one clock read
						 * per 4096 C dispatches; [DISPATCH-CLOCK] at READY and exit). */
						if (__builtin_expect((jit_block_count & 0xFFFu) == 0, 0)) {
							(void)ns_dispatch_clock_note(jit_elapsed_s());
							ns_exc_rate_sample();   /* #3218 review: NS_EXC_RATE_SAMPLE, default off */
						}
						if ((jit_block_count & 0xFFF) == 0 && __builtin_expect(g_ready_work_pending != 0, 0)) {
							g_ready_work_pending = 0;
							fprintf(stderr, "[READY-WORK] blocks=%llu comp=%u jNK=%llu jDR=%llu jRAM=%llu jARN=%llu j2i=%llu\n",
							        (unsigned long long)jit_block_count, ppc_jit_aarch64_blocks_compiled(),
							        (unsigned long long)rgn_jit_blocks[RGN_NK], (unsigned long long)rgn_jit_blocks[RGN_DR],
							        (unsigned long long)rgn_jit_blocks[RGN_RAM], (unsigned long long)rgn_jit_blocks[RGN_ARN],
							        (unsigned long long)rgn_jit_to_interp);
							ppc_jit_compile_census_report("ready");   /* default off */
							ns_jit_flush_latch_report("ready");       /* #2967 */
							ns_exec_depth_report("ready");            /* #2975, default off */
							/* #2927 C4 stage 2: inline-lookup hits are not in blocks= above. */
							ppc_jit_aarch64_indirect_lookup_report("ready");
							/* WP5 C1 in-band witness: mask zero means the inline fast path
							 * was live; cold_dispatches counts the ones that ran observers. */
							fprintf(stderr, "[DISPATCH-OBSERVE] ready mask=0x%016llx forced=%d cold_dispatches=%llu\n",
							        (unsigned long long)ns_dispatch_observe_load(), s_dispatch_observe_forced,
							        (unsigned long long)s_dispatch_observe_cold);
							/* #2927 C4 3a follow-up: say so when the Ticks latch never fired */
							if (s_guest_ticks_unseen && g_guest_ticks_instruction_r24 != 0)
								ns_guest_ticks_unfired_warn("ready", jit_block_count);
							ns_dispatch_clock_report("ready");   /* #2927 C4 stage 3b */
							fflush(stderr);
						}
						// #2847 PK-0 newclassic witness, at the jARN count site.
						if (__builtin_expect(g_pk_count_hook_state != 0, false))
							PkCountHook(regs_ptr(), (uint32_t)jit_block_start_pc);
						/* Heartbeat: check the clock only every 4096 blocks — clock_gettime
						 * per block (~25M/s) would itself cost ~0.5s/s of wall time. */
						if ((jit_block_count & 0xFFF) == 0) {
						double now = jit_elapsed_s();
						ns_boot_ladder_check_periodic(now);
						if (now - last_t >= 5.0) {
                                ns_nvram::native_wire_poll(); // Fault callbacks only latch; CPU does stdio.
                            ns_timed_ram_check(0,now); /* #1404 actual scheduled boundary */
							/* Polled NS_SEED_MEM (?WADDR~WVAL predicate / @SEC): checked here
							 * so it fires on the JIT path too. Default-off => no-op. */
							ns_seed_mem_check_periodic(now);
							const bool heartbeat_enabled = jit_heartbeat_enabled();
							uint32_t cur_pc = (uint32_t)pc();
							uint64_t &prev_block_count = g_cpu_boot_state.prev_block_count;
							uint64 delta = jit_block_count - prev_block_count;
							double dt = now - last_t;
							double rate = (dt > 0) ? delta / dt / 1e6 : 0;
							prev_block_count = jit_block_count;
							uint32_t compiled = ppc_jit_aarch64_blocks_compiled();
							/* NS_JIT_RING_DUMP_ON_STALL=<n>: dump the trace ring once when the
							 * compiled-block count stops increasing for n consecutive heartbeats
							 * while execution is still fast (>1M blocks/s). This captures tight
							 * hang loops where the same already-compiled blocks repeat forever
							 * (e.g. extension-loading hang), without relying on stable PCs.
							 * Requires NS_JIT_TRACE_RING=1 to have a ring to dump. */
							{
#if !defined(NS_ENABLE_DIAGNOSTICS) || NS_ENABLE_DIAGNOSTICS
								static int stall_n = -1;
								uint32_t &stall_last_compiled = g_cpu_boot_state.stall_last_compiled;
								int &stall_count = g_cpu_boot_state.stall_count;
								if (stall_n < 0) {
									const char *e = getenv("NS_JIT_RING_DUMP_ON_STALL");
									stall_n = (e && *e) ? atoi(e) : 0;
								}
								if (stall_n > 0) {
									if (compiled == stall_last_compiled && rate > 1.0) {
										stall_count++;
										if (stall_count >= stall_n) {
											fprintf(stderr, "[JIT %.1fs] STALL: comp=%u unchanged for %d heartbeats at %.0fM/s — dumping trace ring\n",
											        now, compiled, stall_count, rate);
											ppc_jit_dump_trace_ring();
											/* NS_JIT_MEMDUMP=1: dump guest RAM for diff against interpreter.
											 * #1621 B'-4: the dump covers ALL of RAM (it used to stop at
											 * 16 MiB). Why: the real NanoKernel keeps its KDP, its
											 * debugger save area (KDP+0x700..0x904) and its log near the
											 * top of RAM (KDP 0x0fdfe000 on a 256 MiB guest), so a
											 * 16 MiB dump cannot say why the NK entered its debugger.
											 * Default-off and one-shot as before; the write is
											 * RAMSize bytes (256 MiB on the product profiles).
											 * NS_JIT_MEMDUMP_PATH, when set, names the file, so
											 * concurrent agents on a shared host need not share
											 * /tmp/ns_memdump.bin. */
											{
												const char *md_env = getenv("NS_JIT_MEMDUMP");
												if (md_env && *md_env == '1') {
													const char *md_path = getenv("NS_JIT_MEMDUMP_PATH");
													const char *path = (md_path && *md_path) ? md_path : "/tmp/ns_memdump.bin";
													FILE *mf = fopen(path, "wb");
													if (mf) {
														size_t wrote = fwrite(RAMBaseHost, 1, RAMSize, mf);
														fclose(mf);
														fprintf(stderr, "[JIT] Memory dump: %s (%zu of %u bytes from guest 0x00000000)\n",
														        path, wrote, (unsigned)RAMSize);
													}
												}
											}
											stall_n = 0; /* one-shot */
										}
									} else {
										stall_count = 0;
										stall_last_compiled = compiled;
									}
								}
#endif
							}
							if (heartbeat_enabled) {
								jit_diag_log_open();
								if (jit_log_file) {
									fprintf(jit_log_file, "[JIT %.1fs] blocks=%llu pc=%08x %.0fM/s comp=%u | jNK=%llu jDR=%llu jRAM=%llu jARN=%llu | iDR=%llu | j2i=%llu\n",
									        now, (unsigned long long)jit_block_count, cur_pc, rate, compiled,
									        (unsigned long long)rgn_jit_blocks[RGN_NK], (unsigned long long)rgn_jit_blocks[RGN_DR],
									        (unsigned long long)rgn_jit_blocks[RGN_RAM], (unsigned long long)rgn_jit_blocks[RGN_ARN],
									        (unsigned long long)rgn_interp_blocks[RGN_DR],
									        (unsigned long long)rgn_jit_to_interp);
									fflush(jit_log_file);
								}
							}
							/* Terminal heartbeat (stderr + log): 10s cadence for the
							 * first minute, then every 60s.  See jit-heartbeat.hpp. */
							if (heartbeat_enabled && hb_engine_is_authoritative(true, jit_enabled)) {
								static hb_state hb;
								/* M3a Task 4: [EXC] DEC-delivery counters ride the heartbeat
								 * (rev 2 M5: SIGALRM boot-killers skip atexit dumps). Newworld
								 * only — paravirtual heartbeat lines stay byte-identical.
								 * M6a Wave 1: + MMIO region read counts (memo §5.5a).
								 * NK-syscall-surface Task A: 5th field = delivered_sc (P-M4).
								 * FE1F-service-surface Task A: 6th field = delivered_program. */
								char excbuf[480]; excbuf[0] = 0;   /* #2604: +ticks= and ata= suffixes; #2601: +jcc= */
								if (MachineProfileIsNewWorld()) {
									uint64_t exc[7];
									SheepExcStats(exc);
									/* W2-3: 7th field (delivered_ext) appends only when the EXT
									 * source is configured (NS_NW_PIC bring-up) - gated-off
									 * heartbeat lines stay byte-identical to the 6-field baseline.
									 * The pic= brief (OpenPICFormatBriefRegistered) rides the same
									 * rule: 0 chars unless the diag instance was registered. */
									if (SheepExcExtConfigured())
										snprintf(excbuf, sizeof excbuf, " | exc=%llu/%llu/%llu/%llu/%llu/%llu/%llu",
										         (unsigned long long)exc[0], (unsigned long long)exc[1],
										         (unsigned long long)exc[2], (unsigned long long)exc[3],
										         (unsigned long long)exc[4], (unsigned long long)exc[5],
										         (unsigned long long)exc[6]);
									else
										snprintf(excbuf, sizeof excbuf, " | exc=%llu/%llu/%llu/%llu/%llu/%llu",
										         (unsigned long long)exc[0], (unsigned long long)exc[1],
										         (unsigned long long)exc[2], (unsigned long long)exc[3],
										         (unsigned long long)exc[4], (unsigned long long)exc[5]);
									{
										size_t hb_n = strlen(excbuf);
										if (hb_n < sizeof excbuf)
											OpenPICFormatBriefRegistered(excbuf + hb_n, sizeof excbuf - hb_n);
									}
									hb_append_mmio_suffix(excbuf, sizeof excbuf);
									{   /* #2927 C4: hits are not in blocks= (empty when the switch is off) */
										size_t hb_i = strlen(excbuf);
										if (hb_i < sizeof excbuf)
											ppc_jit_aarch64_indirect_lookup_hb(excbuf + hb_i, sizeof excbuf - hb_i);
										hb_i = strlen(excbuf);   /* #3110: " fastpath=OFF(<bits>)" when an observer holds it off */
										if (hb_i < sizeof excbuf)
											ppc_jit_aarch64_fastpath_hb(excbuf + hb_i, sizeof excbuf - hb_i);
									}
#if NS_ENABLE_DIAGNOSTICS
									/* [PROGRESS-HWM]: distinct-68k-PC guest-progress high-water mark.
									 * Plumbing (NK blocks / dec_expiries) cannot raise it; only the
									 * guest executing NEW 68k code does. Newworld-only suffix. */
									{
										size_t hb_p = strlen(excbuf);
										if (hb_p < sizeof excbuf)
											snprintf(excbuf + hb_p, sizeof excbuf - hb_p,
											         " [PROGRESS hwm=%u]", s_proghwm_count);
									}
#endif
									{
										/* #2601: live code-arena use / capacity (KiB) and the
										 * session peak. JIT lane only; observation only. */
										size_t cc_peak = 0, cc_used = 0, cc_cap = 0;
										ppc_jit_aarch64_code_cache_occupancy(&cc_peak, &cc_used, &cc_cap, NULL, NULL);
										size_t hb_c = strlen(excbuf);
										if (hb_c < sizeof excbuf)
											snprintf(excbuf + hb_c, sizeof excbuf - hb_c,
											         " jcc=%zuK/%zuK peak=%zuK",
											         cc_used / 1024, cc_cap / 1024, cc_peak / 1024);
									}
									SheepAtaHbFormat(excbuf, sizeof excbuf);   /* #2604 */
									static ns_tick_live::Monitor tick_live;   /* #2604 */
									if (hb_due(&hb, now))   /* window = one printed HB, not one 5 s pass */
										hb_append_tick_live(&tick_live, jit_block_count, excbuf, sizeof excbuf);
								}
								hb_tick(&hb, jit_log_file, true, now, jit_block_count,
								        compiled, rgn_jit_blocks, rgn_jit_to_interp,
								        excbuf[0] ? excbuf : NULL);
							}
							/* Boot-stall probe: until the guest reaches Process-Manager idle,
							 * read the front modal screen and log a [STALL] line each heartbeat.
							 * Surfaces EARLY-boot modal alerts (e.g. the model-rejection screen)
							 * that never reach the idle hook and so emit nothing. Auto-silences
							 * post-idle. Defined in emul_op.cpp. */
							if (heartbeat_enabled) {
								ns_boot_stall_check(now, compiled, rate);
								/* NOTE: "same PC at consecutive heartbeats" is a SAMPLING HINT, not
								 * proof of a hang — hot dispatch PCs (e.g. the nanokernel exception
								 * dispatcher at 0x50313d34) recur by chance.  Do not treat
								 * repeated sampling as proof of a hang without corroboration. */
								if (cur_pc == last_pc) {
									stuck_count++;
									if (stuck_count >= 2) {
										fprintf(stderr, "[JIT %.1fs] HOT-PC pc=%08x sampled %d consecutive heartbeats (may be sampling artifact)\n",
										        now, cur_pc, stuck_count + 1);
										fprintf(stderr, "  r1=%08x r9=%08x r10=%08x r11=%08x r12=%08x cr=%08x\n",
										        gpr(1), gpr(9), gpr(10), gpr(11), gpr(12), cr().get());
									}
								} else {
									stuck_count = 0;
									last_pc = cur_pc;
								}
								/* 68k hot-loop sampler (2026-07-07, MemMgr 0x50035fd0 spin): a tight
								 * 68k loop spans SEVERAL DR blocks, so cur_pc ALTERNATES and the
								 * HOT-PC same-PC test above never trips (the 0x50035fd0 park emitted
								 * NO HOT-PC line at all). Key on r24 (the DR emulator's 68k PC) at
								 * PAGE granularity instead: same r24 page across consecutive
								 * heartbeats => dump the 68k register file (DR convention, same as
								 * the trace-ring 'J' line: r24=68k PC, r8-r15=D0-D7, r16-r23=A0-A7).
								 * Replaces NS_PROBE_68K (live crash) / lldb (VBL hazard) for 68k
								 * spins. Heartbeat-only diagnostic path — no new hot-path cost.
								 * Like HOT-PC, a repeat is a SAMPLING HINT, not proof of a hang. */
								{
									uint32_t &last_r24_page = g_cpu_boot_state.last_r24_page;
									int &r24_stuck = g_cpu_boot_state.r24_stuck;
									uint32 r24_page = gpr(24) & 0xffffff00u;
									if (r24_page && r24_page == last_r24_page) {
										if (++r24_stuck >= 2) {
											fprintf(stderr, "[JIT %.1fs] HOT-68K r24 page %08x sampled %d consecutive heartbeats (sampling hint)\n",
											        now, r24_page, r24_stuck + 1);
											fprintf(stderr, "  [DR68K] 68kPC(r24)=%08x d0-d7=%08x %08x %08x %08x %08x %08x %08x %08x\n",
											        gpr(24), gpr(8), gpr(9), gpr(10), gpr(11), gpr(12), gpr(13), gpr(14), gpr(15));
											fprintf(stderr, "  [DR68K] a0-a7=%08x %08x %08x %08x %08x %08x %08x %08x\n",
											        gpr(16), gpr(17), gpr(18), gpr(19), gpr(20), gpr(21), gpr(22), gpr(23));
										}
									} else {
										r24_stuck = 0;
										last_r24_page = r24_page;
									}
								}
							}
							last_t = now;
						}
						}
					}
					jit_ring_record(regs_ptr(), 'J', jit_block_start_pc, pc(), 0);
					/* Log JIT block: from, to, then the 68k-emulator-relevant state
					 * (r24=68k PC, r27=68k opcode, r29=handler addr, LR, CR, XER).
					 * fflush so the final entries survive a crash. */
					if (jit_trace_fp_for_cpu) {
						/* In the ROM 68k (DR) emulator's register convention:
						 * r24 = 68k PC, r27 = opcode, r29 = handler address,
						 * r8-r15 = 68k D0-D7, r16-r23 = 68k A0-A7.
						 * a7 (r23) is the 68k stack pointer — the register whose
						 * corruption (a7=0) is the deterministic boot-crash signature. */
						fprintf(jit_trace_fp_for_cpu, "J %08x %08x r24=%08x r27=%08x r29=%08x cr=%08x so=%d ov=%d ca=%d a0=%08x a1=%08x a2=%08x a3=%08x a4=%08x a5=%08x a6=%08x a7=%08x\n",
						        jit_block_start_pc, pc(), gpr(24), gpr(27), gpr(29), cr().get(),
						        xer().get_so(), xer().get_ov(), xer().get_ca(),
						        gpr(16), gpr(17), gpr(18), gpr(19), gpr(20), gpr(21), gpr(22), gpr(23));
						fflush(jit_trace_fp_for_cpu);
					}
					/* GATE 3: PC range diagnostic (log-only, rate-limited).
					 * A result PC outside RAM/ROM/SheepMem is either a legitimate
					 * branch into other Mac OS space (kernel data, DR emulator —
					 * the interpreter handles those natively) or a JIT bug.  Either
					 * way the fast-dispatch fallback below routes it correctly:
					 * compile() refuses non-compilable PCs, so execution falls back
					 * to the interpreter block cache for that PC.
					 * Do NOT evict the source block: legitimate out-of-range
					 * branches are normal control flow, and evicting forces a
					 * pointless recompile on the block's next visit. */
					uint32 jit_pc = pc();
					if (jit_pc >= (uint32)(uintptr_t)RAMBaseHost + RAMSize &&
					    !(jit_pc >= (uint32)ROMBase && jit_pc < (uint32)ROMBase + 0x600000)) {
						if (g_gate3_log_budget > 0) {
							g_gate3_log_budget--;
							fprintf(stderr, "PPC-JIT-A64: GATE3: out-of-range PC 0x%08x after block at 0x%08x — interpreter dispatch%s\n",
							        jit_pc, jit_block_start_pc,
							        g_gate3_log_budget == 0 ? " (further messages suppressed)" : "");
						}
					}
					if (__builtin_expect(spcflags_needs_check(), 0)) {
						if (!check_spcflags()) goto return_site;
					}
					/* Fast dispatch: if next PC is already in JIT cache, stay in the
					 * JIT loop without touching the interpreter block cache.
					 * This eliminates my_block_cache.find() + pdi_execute overhead for
					 * hot block-to-block transitions where both blocks are JIT-compiled. */
					jit_block_start_pc = pc();
					ns_m18_vm_shadow_consume_jit_flush();
#ifdef SHEEPSHAVER
					/* Selector 0 can publish the immutable instruction route while a
					 * legacy A64 block is running.  The flush returns to this direct
					 * block-to-block dispatcher, so re-sample the one-way latch before
					 * any PC-keyed lookup or compile; otherwise the first postpublish
					 * edge silently remains on stale legacy fetch authority.  The DR
					 * arena is host-emulator code and keeps its ordinary interpreter
					 * route, matching the cached-dispatch handoff above. */
					if (__builtin_expect(
					        newsheep::nkdr::internal::
					            guest_instruction_jit_live_route_enabled() &&
					        !ns_m18_instruction_arena_pc((uint32)pc()), 0))
						goto do_instruction_jit;
#endif
					/* #1621 S1a: the block-to-block fast edge, same rule. */
					NS_PPC_LE_DIVERT();
					if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr) ||
					    __builtin_expect(ns_s1_cache_flush_pending != 0, 0)) {
						++s_s1_fetch_diverts;
						s1_phys_interp = true;
						goto do_interpret;
					}
					/* B-prime: the same XLATE JIT fetch class as site 1. */
					uint32_t xl_key2 = 0;
					const uint8_t *xl_host2 = NULL;
					const int xl_class2 = __builtin_expect(ns_xlate_requested != 0, 0)
						? ns_xlate_jit_fetch_class((uint32_t)pc(), (uint32_t)regs().msr, &xl_key2, &xl_host2) : 0;
					dobs = ns_dispatch_observe_load();   /* WP5 C1: as at site 1 */
					const bool ijit_owner_exact = (__builtin_expect((dobs & NS_DOBS_IJIT) != 0, false) &&
						ns_m18_ijit_owner_armed() &&
						s_ijit_owner_runtime.force_exact((uint32_t)pc(),1)) || xl_class2 == 1;
					/* P1: one-probe keyed hit as at site 1.  (Until #2210 this also excluded
					 * the retired research vector route, which could not be open here.) */
					bool xl_hit2 = false;
					if (xl_class2 == 2 && !ijit_owner_exact) {
						fn = (ppc_jit_entry_fn)ppc_jit_aarch64_xlate_lookup((uint32_t)pc(), xl_key2, xl_host2);
						xl_hit2 = fn != 0;
					} else if (xl_class2 == 2) {
						ppc_jit_aarch64_xlate_prepare((uint32_t)pc(), xl_key2, xl_host2);
					}
					if (!xl_hit2)
						fn = ijit_owner_exact ? 0 : ppc_jit_aarch64_lookup_fast(pc());
					/* #3218 shadow verify, as at site 1 (default off: one load of a zero word). */
					if (__builtin_expect(ns_ilk_verify.arm != 0, 0))
						ppc_jit_aarch64_ilk_verify_note((uint32_t)pc(), NS_ILKV_DISPATCH, (const void *)fn, xl_class2,
						                                xl_key2, ijit_owner_exact ? 1 : 0, (uint32_t)regs().msr);
					bool compiled_here = false;
					if (!ijit_owner_exact && !fn && ppc_jit_aarch64_compile(pc(), RAMBaseHost, RAMSize, &jblk) && jblk.complete) {
						fn = (ppc_jit_entry_fn)(void*)jblk.code;
						compiled_here = true;
						/* #1621 S0 fetch lane: an IR=1 legacy compile, keyed by PC (flat fetch). */
						if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(4, (uint32_t)pc(), (uint32_t)regs().msr);
						if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(4, (uint32_t)pc());   /* #1621 Q7 */
					}
					if (xl_class2 == 2 && !xl_hit2)
						ppc_jit_aarch64_xlate_done((uint32_t)pc(), xl_key2);
					if (__builtin_expect(compiled_here, 0))
						dobs = ns_dispatch_observe_load();
					dobs_cold = ns_dispatch_observe_cold(dobs);   /* as at site 1 (#2927 C4 3a) */
					if (dobs_cold) {
						if (dobs_site2(fn, jit_block_start_pc, jit_verify_pre_state, jit_verify_n_insns))
							goto pdi_jit_post;
					} else if (fn) {
						/* Fast dispatch bypasses the ordinary native-entry site.
						 * Preserve the same first-resume token boundary here. */
						if (ns_m18_instruction_arena_pc(jit_block_start_pc)) {
							if (__builtin_expect(ns_mrt_token.live, 0))
								ns_mrt_arena_resume(jit_block_start_pc);
							if (__builtin_expect(ns_mrt_track_flag != 0, 0) &&
							    jit_block_start_pc == 0x6806d7e0u)
								ns_mrt_vec_dispatch(regs_ptr());
						}
						// #1300: per-selector census at the arena $FE06 VMDispatch bridge
						// (NS_VM_SELECTOR_CENSUS, default-OFF). Deliberately OUTSIDE the
						// ns_m18_block_observers_armed() bank: that bank is blind after the
						// VM shadow publishes, which is exactly the window the VM selectors
						// are called in.
						if (__builtin_expect(s_dr_arena_hook_armed != 0, false))
							ns_vm_selector_census_observe(regs_ptr(), (uint32_t)jit_block_start_pc);
						// [PROGRESS-HWM]: un-foolable distinct-68k-PC guest-progress high-water mark.
						ns_progress_hwm_record((uint32_t)gpr(24), (uint32_t)jit_block_start_pc);
						// #2848: one-shot first real DR 68k dispatch marker (arena-gated).
						if (__builtin_expect(!s_dr68k_first_seen, false) &&
						    ns_dr_r24_live((uint32_t)jit_block_start_pc))
						ns_dr68k_first_check(regs_ptr(), (uint32_t)jit_block_start_pc);
						/* The C ABI owns materialized registers immediately before native
						 * entry; observing after fn would see advanced copy pointers. */
						if (__builtin_expect(jit_block_start_pc == 0x500f4e40u ||
						                     jit_block_start_pc == 0x500f4f44u, false))
						ns_nk_copy_entry_audit(regs_ptr(), jit_block_start_pc);
						ppc_jit_invoke(fn, (void*)regs_ptr());
						goto pdi_jit_post;
					}
					/* Region profiling: JIT dispatch could not handle this PC (typically
					 * the DR emulator range) — falling through to the interpreter. */
					rgn_jit_to_interp++;
					if (__builtin_expect(ns_jit_exit_census_armed(), 0)) {
						const uint32_t cur = (uint32_t)pc();
						ns_jit_exit_census_note_block_fallback(
							ns_dr_r24_live(cur) ? (uint8_t)JIT_BLK_FB_DR_ARENA
							: (uint8_t)JIT_BLK_FB_OTHER);
					}
					bi = my_block_cache.find(pc());
					if (bi) {
						if (__builtin_expect(jit_phase_cpu_active, false))
							jit_phase_jit_to_interpreter++;
						goto pdi_execute;
					}
					continue;
				}
			}
#endif
		  skip_jit:
			if (__builtin_expect(deferred_dcache, false)) {
				deferred_dcache = false;
				bi = my_block_cache.find(pc());
				if (!bi)
					continue;
#ifdef SHEEPSHAVER
				if (__builtin_expect(ns_xlate_requested != 0, 0)) {
					const int xl_gate = ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa);
					if (xl_gate < 0) {
						s1_phys_interp = true;
						goto do_interpret;
					}
					if (xl_gate == 0)
						continue;
				}
#endif
			}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
			/* #3218 shadow verify: GATE 1 (NS_USE_JIT=0 or #1170 NK copy-access custody) or another skip. */
			if (__builtin_expect(ns_ilk_verify.arm != 0, 0))
				ppc_jit_aarch64_ilk_verify_note((uint32_t)pc(),
				                                ns_nk_copy_access_active(regs_ptr()) ? NS_ILKV_NKCOPY : NS_ILKV_INTERP,
				                                NULL, 0, 0, 0, (uint32_t)regs().msr);
#endif
			// B1 fallback trace: count interpreter fallbacks by PC
			if (__builtin_expect(jit_profile_enabled, false)) {
				jit_fallback_counts[pc()]++;
				jit_fallback_total++;
			}
			for (;;) {
				if (__builtin_expect(nk_integrity_armed, false))
					ns_nk_integrity_safe_boundary();
#ifdef SHEEPSHAVER
				/* #3008 NS_DECODE_CACHE_STALE_CENSUS (default off): every cached block entry. */
				if (__builtin_expect(s_dcs_on, 0))
					ns_dcs_check(bi, (uint32)cache_range.start, (uint32)cache_range.end);
				/* #2336: with NS_USE_JIT=0 the depth-1 68k stream runs in this cached
				 * decode-block loop, which has no EmulOp F-line bridge.  The bridge lives in
				 * do_interpret and the JIT codegen hook, both keyed on the exact raise-stub
				 * PC.  That PC (li r6,0x2c at 0x6806d764 on v02.27) sits INSIDE a decoded
				 * block: the dispatcher enters the 16-byte handler slot at 0x6806d760
				 * (mtlr r5), so a block-entry test can never see it (measured: the first
				 * attempt here never fired).  Unbridged, our own CHECKLOAD trampoline word
				 * fe73 at 0x502fcf08 became a genuine F-line -> DSErrCode 000a -> the
				 * 0x500047ae SysError spin about 10 s into every VM-off boot.  So, JIT off
				 * only: run just the block holding the raise stub through do_interpret,
				 * whose per-instruction bridge fires there, then rejoin this cached lane
				 * once the PC leaves the slot (see the rejoin at the end of do_interpret).
				 * Plain terms: interpreter-only mode crashed on SheepShaver's own patch
				 * opcode; this hands that one tiny stub to the loop that knows how to
				 * handle it.  JIT-on runs never take this branch. */
				if (__builtin_expect(ns_m18_natmem_emu_base != 0 &&
				                     (uint32)bi->pc >= 0x6806d700u &&
				                     (uint32)bi->pc < 0x6806d800u, 0) &&
				    !jit_runtime_enabled() && ns_m18_interp_emulop_bridge_enabled() &&
				    s_interp_emulop_raise_pc - (uint32)bi->pc < (uint32)bi->size * 4u) {
					emulop_stub_interp = true;
					goto do_interpret;
				}
				/* #1950 NS_VIRT_TICK=icount, cached-interpreter lane: one unit per decoded
				 * block dispatched here (the rgn_interp_blocks[] site below).  The crossing
				 * flag is consumed by the spcflags check after this block runs, a boundary the
				 * guest path fixes.  Unarmed: one predicted-not-taken load and branch. */
				if (ns_virt_tick_counting() &&
				    ns_virt_tick_add(NS_VIRT_TICK_LANE_CACHED, 1))
					spcflags().set(SPCFLAG_CPU_VIRT_TICK);
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
				/* Region profiling: count interpreted blocks by entry PC, and emit a
				 * heartbeat in pure-interpreter mode (NS_USE_JIT=0) where the JIT-side
				 * heartbeat never runs.  Clock checked every 4096 blocks to keep the
				 * per-block cost to one increment + one branch. */
				{
					uint64_t &interp_block_count = g_cpu_boot_state.interp_block_count;
					double &interp_last_t = g_cpu_boot_state.interp_last_t;
					rgn_interp_blocks[rgn_classify(bi->pc)]++;
					if (__builtin_expect(g_pk_count_hook_state != 0, false))
						PkCountHook(regs_ptr(), (uint32_t)bi->pc);
					/* #1621 S0 fetch lane: a decode-cache block, fetched flat by PC.  Beside
					 * the rgn_interp_blocks increment so the census total must equal it. */
					if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(0, (uint32_t)bi->pc, (uint32_t)regs().msr);
					if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(0, (uint32_t)bi->pc);   /* #1621 Q7 */
					if (__builtin_expect(jit_phase_cpu_active, false)) {
						jit_phase_record_interpreter(bi);
						jit_phase_interpreter_total++;
					}
					if (__builtin_expect(ipch_on < 0, false)) {
						const char *e = getenv("NS_INTERP_PCHIST");
						ipch_on = (e && e[0] && e[0] != '0') ? 1 : 0;
						if (ipch_on) {
							atexit(ipch_dump);
							fprintf(stderr, "[INTERP-PCHIST] interpreted block-entry PC "
							        "histogram ENABLED (diagnostic only)\n");
						}
					}
					if (__builtin_expect(ipch_on > 0, false))
						ipch_record((uint32)bi->pc);
					if (__builtin_expect(ir31_on < 0, false)) {
						const char *e = getenv("NS_IDLE_R31");
						ir31_on = (e && e[0]) ? 1 : 0;
						if (ir31_on) {
							/* NS_IDLE_R31=pc[,pc...][:gpr] */
							char buf[256];
							strncpy(buf, e, sizeof(buf) - 1);
							buf[sizeof(buf) - 1] = 0;
							char *colon = strchr(buf, ':');
							if (colon) { *colon = 0; ir31_reg = atoi(colon + 1); }
							for (char *t = strtok(buf, ","); t && ir31_n < IR31_MAX;
							     t = strtok(NULL, ",")) {
								ir31_min[ir31_n] = 0xffffffffu;
								ir31_pc[ir31_n++] = (uint32)strtoul(t, NULL, 16);
							}
							atexit(ir31_dump);
							fprintf(stderr, "[IDLE-R31] watching r%d at %d pc(s)\n",
							        ir31_reg, ir31_n);
						}
					}
					if (__builtin_expect(imem_on < 0, false)) {
						const char *e = getenv("NS_IDLE_MEM");
						imem_on = (e && e[0]) ? 1 : 0;
						if (imem_on) {
							char buf[256];
							strncpy(buf, e, sizeof(buf) - 1);
							buf[sizeof(buf) - 1] = 0;
							for (char *t = strtok(buf, ";"); t && imem_n < IMEM_MAX;
							     t = strtok(NULL, ";")) {
								/* pc:rN+off */
								unsigned pcv = 0, rn = 0, ov = 0;
								if (sscanf(t, "%x:r%u+%x", &pcv, &rn, &ov) == 3) {
									imem_pc[imem_n] = pcv;
									imem_reg[imem_n] = (int)rn;
									imem_off[imem_n] = ov;
									imem_n++;
								} else
									fprintf(stderr, "[IDLE-MEM] BAD spec '%s' "
									        "(want pc:rN+off, all hex)\n", t);
							}
							atexit(imem_dump);
							fprintf(stderr, "[IDLE-MEM] watching %d spec(s)\n", imem_n);
						}
					}
					if (__builtin_expect(imem_on > 0, false)) {
						for (int k = 0; k < imem_n; k++) {
							if ((uint32)bi->pc != imem_pc[k])
								continue;
							uint32 addr = (uint32)gpr(imem_reg[k]) + imem_off[k];
							imem_hits[k]++;
							if (imem_hits[k] == 1)
								imem_addr0[k] = addr;
							if (vm_is_mmio(addr)) {   /* never side-effect a device read */
								imem_mmio[k]++;
								break;
							}
							uint32 v = vm_read_memory_4(addr);
							if (v == 0) imem_zero[k]++;
							if (imem_nfirst[k] < 8) imem_first[k][imem_nfirst[k]++] = v;
							imem_last[k] = v;
							break;
						}
					}
					if (__builtin_expect(ir31_on > 0, false)) {
						for (int k = 0; k < ir31_n; k++) {
							if ((uint32)bi->pc != ir31_pc[k])
								continue;
							uint32 v = (uint32)gpr(ir31_reg);
							ir31_hits[k]++;
							if (ir31_nfirst[k] < 8) ir31_first[k][ir31_nfirst[k]++] = v;
							if (ir31_have_last[k] && v > ir31_last[k]) ir31_rises[k]++;
							ir31_last[k] = v; ir31_have_last[k] = true;
							if (v < ir31_min[k]) ir31_min[k] = v;
							if (v > ir31_max[k]) ir31_max[k] = v;
							break;
						}
					}
					static int idle_r31_restore_on = -1;
					if (__builtin_expect(idle_r31_restore_on < 0, false)) {
						/* #421 remains an explicit intervention control. Do not
						 * inherit the NewWorld default-on frontier polarity. */
						idle_r31_restore_on = MachineEnvFlag("NS_M18_IDLE_R31_RESTORE") ? 1 : 0;
					}
					if (__builtin_expect(idle_r31_restore_on > 0, false)) {
						uint32 low_pc = (uint32)bi->pc & 0x00FFFFFF;
						if (low_pc == 0x00f19e08 || low_pc == 0x00f24fe0 || low_pc == 0x00f24fe8 || low_pc == 0x00f24ff0) {
							/* #1179: resolved (was left ambiguous by #1163) — this whole block is
							 * NewWorld-only: the PC constants above are the relocated live NK
							 * addresses 0x00fXXXXX (see docs/newworld-boot/ADDRESS-CODEX.md's
							 * 0x50319e44 entry), which exist only on the NewWorld boot path. The
							 * literal 0x10000000 "does r31 look like a real RAM pointer" threshold
							 * is therefore RAMBase-relative like every sibling check in this file,
							 * not an OldWorld-scoped constant. In practice NS_M18_IDLE_R31_RESTORE
							 * is default-off and superseded by the structural #421 fix (DEC now
							 * resolves through current SPRG3+0x24), so this branch is dead-by-design
							 * on any boot that doesn't explicitly re-arm it — fixed for consistency
							 * with the rest of #1163/#1173, not because it is load-bearing. */
							if ((uint32)gpr(31) >= RAMBase) {
								gpr(31) = 0;
							}
						}
					}
					interp_block_count++;
					if ((interp_block_count & 0xFFF) == 0) {
						double now = jit_elapsed_s();
						ns_boot_ladder_check_periodic(now);
						if (now - interp_last_t >= 5.0) {
                            ns_timed_ram_check(1,now); /* #1404 actual scheduled boundary */
							/* Polled NS_SEED_MEM (?WADDR~WVAL predicate / @SEC): the
							 * interpreter/decode-cache path the PC form is blind to. */
							ns_seed_mem_check_periodic(now);
							const bool heartbeat_enabled = jit_heartbeat_enabled();
							if (heartbeat_enabled) {
								jit_diag_log_open();
								if (jit_log_file) {
									fprintf(jit_log_file, "[INTERP %.1fs] blocks=%llu pc=%08x | iNK=%llu iDR=%llu iRAM=%llu iARN=%llu iOTH=%llu | j2i=%llu i2j=%llu\n",
									        now, (unsigned long long)interp_block_count, (uint32)bi->pc,
									        (unsigned long long)rgn_interp_blocks[RGN_NK], (unsigned long long)rgn_interp_blocks[RGN_DR],
									        (unsigned long long)rgn_interp_blocks[RGN_RAM], (unsigned long long)rgn_interp_blocks[RGN_ARN],
									        (unsigned long long)rgn_interp_blocks[RGN_OTH],
									        (unsigned long long)rgn_jit_to_interp, (unsigned long long)rgn_interp_to_jit);
									fflush(jit_log_file);
								}
							}
							/* Terminal heartbeat (stderr + log): 10s cadence for the
							 * first minute, then every 60s.  See jit-heartbeat.hpp. */
							/* Fallback blocks still need the [INTERP] accounting above, but
							 * their terminal line is not a second liveness authority. */
							if (heartbeat_enabled && hb_engine_is_authoritative(false, jit_runtime_enabled())) {
								static hb_state hb;
								/* M3a Task 4: [EXC] counters on the heartbeat (see JIT-mode
								 * call site above). Newworld only.
								 * M6a Wave 1: + MMIO region read counts (memo §5.5a).
								 * NK-syscall-surface Task A: 5th field = delivered_sc (P-M4).
								 * FE1F-service-surface Task A: 6th field = delivered_program. */
								char excbuf[448]; excbuf[0] = 0;   /* #2604: +ticks= and ata= suffixes */
								if (MachineProfileIsNewWorld()) {
									uint64_t exc[7];
									SheepExcStats(exc);
									/* W2-3: 7th field (delivered_ext) appends only when the EXT
									 * source is configured (NS_NW_PIC bring-up) - gated-off
									 * heartbeat lines stay byte-identical to the 6-field baseline.
									 * The pic= brief (OpenPICFormatBriefRegistered) rides the same
									 * rule: 0 chars unless the diag instance was registered. */
									if (SheepExcExtConfigured())
										snprintf(excbuf, sizeof excbuf, " | exc=%llu/%llu/%llu/%llu/%llu/%llu/%llu",
										         (unsigned long long)exc[0], (unsigned long long)exc[1],
										         (unsigned long long)exc[2], (unsigned long long)exc[3],
										         (unsigned long long)exc[4], (unsigned long long)exc[5],
										         (unsigned long long)exc[6]);
									else
										snprintf(excbuf, sizeof excbuf, " | exc=%llu/%llu/%llu/%llu/%llu/%llu",
										         (unsigned long long)exc[0], (unsigned long long)exc[1],
										         (unsigned long long)exc[2], (unsigned long long)exc[3],
										         (unsigned long long)exc[4], (unsigned long long)exc[5]);
									{
										size_t hb_n = strlen(excbuf);
										if (hb_n < sizeof excbuf)
											OpenPICFormatBriefRegistered(excbuf + hb_n, sizeof excbuf - hb_n);
									}
									hb_append_mmio_suffix(excbuf, sizeof excbuf);
									{   /* #2927 C4: hits are not in blocks= (empty when the switch is off) */
										size_t hb_i = strlen(excbuf);
										if (hb_i < sizeof excbuf)
											ppc_jit_aarch64_indirect_lookup_hb(excbuf + hb_i, sizeof excbuf - hb_i);
										hb_i = strlen(excbuf);   /* #3110: " fastpath=OFF(<bits>)" when an observer holds it off */
										if (hb_i < sizeof excbuf)
											ppc_jit_aarch64_fastpath_hb(excbuf + hb_i, sizeof excbuf - hb_i);
									}
#if NS_ENABLE_DIAGNOSTICS
									/* [PROGRESS-HWM]: distinct-68k-PC guest-progress high-water mark.
									 * Plumbing (NK blocks / dec_expiries) cannot raise it; only the
									 * guest executing NEW 68k code does. Newworld-only suffix. */
									{
										size_t hb_p = strlen(excbuf);
										if (hb_p < sizeof excbuf)
											snprintf(excbuf + hb_p, sizeof excbuf - hb_p,
											         " [PROGRESS hwm=%u]", s_proghwm_count);
									}
#endif
									SheepAtaHbFormat(excbuf, sizeof excbuf);   /* #2604 */
									static ns_tick_live::Monitor tick_live;   /* #2604 */
									if (hb_due(&hb, now))   /* window = one printed HB, not one 5 s pass */
										hb_append_tick_live(&tick_live, interp_block_count, excbuf, sizeof excbuf);
								}
								hb_tick(&hb, jit_log_file, false, now, interp_block_count,
								        0, rgn_interp_blocks, rgn_interp_to_jit,
								        excbuf[0] ? excbuf : NULL);
							}
							interp_last_t = now;
						}
					}
				}
#endif
				if (__builtin_expect(wp4_ext_trial::active, false))
					wp4_ext_trial::instruction(regs_ptr(), bi->pc, execute_depth, "decode", bi->di[0].opcode);
				ns_chrp_relocated_entry_observe((uint32_t)bi->pc,
				        (uint32_t)gpr(4), (uint32_t)gpr(9),
				        NS_CHRP_RELOCATED_CACHED_INTERPRETER);
				/* The Trampoline passes its completed ProcessorInfo and NKHWInfo
				 * records to NKBuiltinInit in r4/r9. Capture those producer-owned
				 * pointers before the entry block can reuse them.
				 * This is deliberately outside the
				 * diagnostic observer bank: v02.13 takes its RTAS-present Hnfo copy,
				 * while the existing DT/UIT publication still consumes the original
				 * producer record. The values are machine compatibility, not
				 * instrumentation. The callee exact-matches the staged NK entry
				 * and validates each record; every other block is a no-op. */
				ns_m18_capture_trampoline_hwinfo((uint32_t)bi->pc,
				        (uint32_t)gpr(3), (uint32_t)gpr(4),
				        (uint32_t)gpr(5), (uint32_t)gpr(9));
				// NS_M18_SNAPSHOT_AT (INTERPRETER block-entry): the NK + early boot run
				// INTERPRETED (incomplete JIT blocks fall back here; the NK MMU writes go
				// through execute_mtsr/mtspr in the interpreter), so the snapshot MUST be
				// checked on this path too — the JIT-dispatch hooks never see the NK block.
				// regs().pc == bi->pc at block entry (the block executes from bi->pc).
				{
					static int snap_armed_i = -1;
					if (__builtin_expect(snap_armed_i != 0, false)) {
						if (snap_armed_i < 0) snap_armed_i = ns_checkpoint_snapshot_armed();
						if (snap_armed_i)
							ns_checkpoint_maybe_snapshot((uint32_t)bi->pc, regs_ptr(),
							        (uint32_t)sizeof(powerpc_registers), RAMBaseHost, RAMSize);
					}
				}
				// NS_M18 S2 EARLY LIGHT resume-PC redirect (newworld + NS_M18_LIVE_KDP).
				// The NK CB-init runs INTERPRETED through this decode-cache block path; when a
				// block spans the CB-init seam (0x503109ec / reloc 0x00f109ec) we call the
				// existing ECB republish BEFORE the NK scheduler reads the launch PC from
				// [KDP+0x648] (lwz r10,0x648 @0x503113fc) — so the arena->static redirect of
				// that cell wins the race and the first 68k launch never traps into the
				// un-relocated arena vector 0x6806e8c0. Cached-armed like snap_armed_i:
				// gate-OFF cost is one predicted-not-taken branch (false for paravirtual 8.6
				// + the opcode harness).
				{
					static int light_armed_i = -1;
					if (__builtin_expect(light_armed_i != 0, false)) {
						if (light_armed_i < 0) light_armed_i = ns_m18_light_early_armed();
						if (light_armed_i)
							ns_m18_light_early_redirect((uint32_t)bi->pc, bi->size,
							        (uint32_t)regs().sdr1);
					}
				}
				// #436: v02.13 MotherBoardHAL's CreateInterruptTree return runs
				// through PPC_DECODE_CACHE, outside both JIT-dispatch observer seams.
				// Its return block begins exactly at bi->pc, so one pre-exec block
				// observation captures the live tree identities without changing the
				// interpreter's instruction order.
				static int v0213_attach_armed_i = -1;
				if (__builtin_expect(v0213_attach_armed_i != 0, false)) {
					if (v0213_attach_armed_i < 0) {
						const char *gate = getenv("NS_M18_V0213_INTERRUPT_ATTACH");
						v0213_attach_armed_i = gate && gate[0] && gate[0] != '0';
					}
					if (v0213_attach_armed_i) {
						const uint32_t block_lo = (uint32_t)bi->pc;
						const uint32_t block_hi = block_lo + (uint32_t)bi->size * 4u;
						const uint32_t tree_return = 0x5019cab8u;
						ns_m18_v0213_interrupt_attach(
						    block_lo <= tree_return && tree_return < block_hi
						        ? tree_return : block_lo, block_hi);
					}
				}
				// NS_INTERP_RING: parse once, then per-insn capture path (capture-only;
				// identical execution order to the duff device below, just unrolled 1x).
				const bool wp3_msr_block = bi->wp3_has_mtmsr;
				if (__builtin_expect(wp3_msr_block, false))
					wp3_exact_msr_poll_pending = false;
				const bool iring_enabled = iring_check_enabled() > 0;
					const bool stack_transition_observer =
						ns_dr_stack_transition_observe_enabled() != 0 &&
						ns_dr_stack_transition_block_has_site((uint32_t)bi->pc,
						                                           (uint32_t)bi->size);
					const bool ijit_owner_exact_block = ns_m18_ijit_owner_armed() &&
						s_ijit_owner_runtime.force_exact((uint32_t)bi->pc,(unsigned)bi->size);
					const uint32 block_pc = (uint32)bi->pc;
					if (__builtin_expect(iring_enabled ||
					                        stack_transition_observer || ijit_owner_exact_block, false)) {
					uint32 ipc = bi->pc;
					for (int k = 0; k < bi->size; k++, ipc += 4) {
						if (ijit_owner_exact_block)
							ns_m18_ijit_owner_pre(regs_ptr(),ipc,bi->di[k].opcode);
						if (iring_enabled)
							iring_record(this, ipc, bi->di[k].opcode);
						if (stack_transition_observer) {
							int ra = -1, rb = -1, rc = -1;
							ns_dr_stack_transition_operands(ipc, bi->di[k].opcode,
							                                &ra, &rb, &rc);
							ns_dr_stack_transition_instruction(
								NS_DR_STACK_ENGINE_INTERP, ipc, bi->di[k].opcode,
								ra >= 0 ? (uint32)gpr(ra) : 0,
								rb >= 0 ? (uint32)gpr(rb) : 0,
									rc >= 0 ? (uint32)gpr(rc) : 0);
						}
						if (__builtin_expect(ns_copy_call_observer_on, false)) ns_copy_call_observe(regs_ptr(),ipc,bi->di[k].opcode,1);
						if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),ipc,bi->di[k].opcode,1);
						wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),ipc);
						const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),ipc,bi->di[k].opcode,false);
                        bi->di[k].execute(this, bi->di[k].opcode);
                        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);
						/* #1951: one handler call, one instruction (this exact loop may stop early). */
						if (ns_icount_armed())
							ns_icount_add(NS_VIRT_TICK_LANE_CACHED, 1);
						if (ijit_owner_exact_block)
							ns_m18_ijit_owner_post(regs_ptr(),ipc,(uint32_t)pc());
						/* Observer-on must stop a cached tail after every fault/branch,
						 * even when the data-MMU route is off, or a later decoded word
						 * can falsely satisfy a staged successor. */
						if ((wp3_msr_block && (wp3_exact_msr_poll_pending || (regs().msr & 1u))) ||
						    ((stack_transition_observer || ijit_owner_exact_block ||
						     newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
						     ns_xlate_armed != 0 ||   /* #1621 S3: see the precise loop below */
						     ns_vec_gate::any_enabled() ||
						     ns_wp4_program_exc_any()) &&   /* #3117: see the precise loop below */
						    pc() != ipc + 4))
							break;
					}
					} else if (__builtin_expect((ns_dtrace_enabled() && dtrace_block_has_target(bi->pc, bi->size))
					        || store_tracedb_armed(), false)) {
						/* NS_M18_DECODE_TRACE: this decode-cache block carries a target/liveness-anchor
						 * PC, so run it instruction-by-instruction and observe live state at the exact
						 * target (NK code is JIT-blind; this is the only seam that sees it). */
						uint32 ipc = bi->pc;
						for (int k = 0; k < bi->size; k++, ipc += 4) {
							dtrace_probe_instr(ipc);
							store_tracedb_observe(regs_ptr(), ipc, bi->di[k].opcode);  // L3 store-trace DB (pre-exec, read-only)
							// Observe only an already-selected exact loop. Arming this
							// probe must not select it or alter cached dispatch; other
							// cached loops and native chaining remain outside coverage.
							ns_runtime_pc_observe(regs_ptr(), ipc, RPC_CACHED_EXACT);
							if (__builtin_expect(ns_copy_call_observer_on, false)) ns_copy_call_observe(regs_ptr(),ipc,bi->di[k].opcode,1);
						if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),ipc,bi->di[k].opcode,1);
						wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),ipc);
						const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),ipc,bi->di[k].opcode,false);
                        bi->di[k].execute(this, bi->di[k].opcode);
                        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);
							if (ns_icount_armed())   /* #1951: per handler call */
								ns_icount_add(NS_VIRT_TICK_LANE_CACHED, 1);
							/* Always stop after the exact rfi changes PC, including
							 * when pre-rfi authentication refused. A fail-closed
							 * observer must never execute a stale decoded tail. */
							if ((wp3_msr_block && (wp3_exact_msr_poll_pending || (regs().msr & 1u))) || (ipc == 0x00f24524u && pc() != ipc + 4u))
								break;
							if ((newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
							     ns_xlate_armed != 0 ||   /* #1621 S3: see the precise loop below */
							     ns_vec_gate::any_enabled() ||
							     ns_wp4_program_exc_any()) &&   /* #3117: see the precise loop below */
							    pc() != ipc + 4)
								break;
						}
				} else if (__builtin_expect(
				               newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
                               ns_copy_call_observer_on ||
				               /* #1621 S3: an armed XLATE data access can deliver a
				                * precise DSI (pc = handler) at any load/store, with or
				                * without NS_GUEST_DATA_MMU, and IR=1 blocks now run from
				                * this cache.  The Duff loop below would then run the
				                * decoded tail at the handler's PC; this loop stops at the
				                * faulting instruction.  Plain terms: after a page fault,
				                * do not keep running the rest of the cached block. */
				               ns_xlate_armed != 0 ||
				               /* #1286 NS_VEC_GATE: any gated AltiVec word can now
				                * change PC (an F20 entry), so no cached block may run
				                * its decoded tail blind. Default off: no cost unarmed. */
				               ns_vec_gate::any_enabled() ||
				               /* #3117 NS_WP4_PROGRAM_EXC: an armed illegal or
				                * privileged cause enters the program vector from an
				                * ordinary word (mfspr, mfmsr, mtsr, an undecoded word),
				                * none of which ends a decoded block. Without this the
				                * Duff loop would run the block's remaining words at the
				                * handler PC. Default off: no cost unarmed. */
				               ns_wp4_program_exc_any() ||
				               (bi->pc <= 0x500f50f4u && bi->end_pc >= 0x500f50f4u) ||
				               (bi->pc <= 0x500f5108u && bi->end_pc >= 0x500f5108u) ||
				               (bi->pc <= 0x50318230u && bi->end_pc >= 0x50318230u),
				               false)) {
					/* The legacy Duff loop assumes every non-control instruction
					 * advances sequentially and therefore executes the whole decoded
					 * block without observing PC. A precise canonical DSI changes PC
					 * at an ordinary lwz/stw; stop at that instruction so a decoded
					 * tail cannot overwrite the handler PC before dispatch. */
					uint32 ipc = bi->pc;
					const int block_size = bi->size;
					block_info::decode_info *const block_di = bi->di;
					for (int k = 0; k < block_size; ++k, ipc += 4) {
						if (__builtin_expect(ns_copy_call_observer_on, false)) ns_copy_call_observe(regs_ptr(),ipc,block_di[k].opcode,1);
						if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),ipc,block_di[k].opcode,1);
						wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),ipc);
						const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),ipc,block_di[k].opcode,false);
                        block_di[k].execute(this, block_di[k].opcode);
                        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);
						if (ns_icount_armed())   /* #1951: per handler call */
							ns_icount_add(NS_VIRT_TICK_LANE_CACHED, 1);
						if ((wp3_msr_block && (wp3_exact_msr_poll_pending || (regs().msr & 1u))) || pc() != ipc + 4)
							break;
					}
				} else if (__builtin_expect(wp3_msr_block, false)) {
					const int block_size = bi->size;
					block_info::decode_info *const block_di = bi->di;
					int retired = 0;
					for (; retired < block_size; ) {
						const auto &insn = block_di[retired++];
						if (__builtin_expect(ns_loader_read_on, false))
							ns_loader_read_instruction(regs_ptr(), block_pc + (retired - 1) * 4u, insn.opcode, 1);
						insn.execute(this, insn.opcode);
						if (wp3_exact_msr_poll_pending || (regs().msr & 1u))
							break;
					}
					if (ns_icount_armed())
						ns_icount_add(NS_VIRT_TICK_LANE_CACHED, retired);
				} else {
				const int r = bi->size % 4;
				const int block_size = bi->size;
				block_info::decode_info *const block_di = bi->di;
				di = block_di + r;
				int n = (block_size + 3) / 4;
				switch (r) {
				case 0: do {
						di += 4;
						if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),block_pc+uint32(di-4-block_di)*4u,di[-4].opcode,1); di[-4].execute(this, di[-4].opcode);
				case 3: if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),block_pc+uint32(di-3-block_di)*4u,di[-3].opcode,1); di[-3].execute(this, di[-3].opcode);
				case 2: if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),block_pc+uint32(di-2-block_di)*4u,di[-2].opcode,1); di[-2].execute(this, di[-2].opcode);
				case 1: if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),block_pc+uint32(di-1-block_di)*4u,di[-1].opcode,1); di[-1].execute(this, di[-1].opcode);
					} while (--n > 0);
				}
				/* #1951: this unrolled loop calls every one of the block_size handlers with no
				 * early exit, so the block's size IS the instruction count (snapshotted before
				 * execution in case icbi invalidates bi mid-block). */
				if (ns_icount_armed())
					ns_icount_add(NS_VIRT_TICK_LANE_CACHED, (uint64_t)block_size);
				}

				/* check_spcflags() may re-enter execute() and consume SPCFLAG_JIT_EXEC_RETURN
				 * or invalidate my_block_cache, freeing bi; re-validate bi below whenever it runs. */
				bool spcflags_ran = false;
				if (!spcflags().empty()) {
					spcflags_ran = true;
					if (!check_spcflags())
						goto return_site;

					// Force redecoding if cache was invalidated
					if (spcflags().test(SPCFLAG_JIT_EXEC_RETURN)) {
						spcflags().clear(SPCFLAG_JIT_EXEC_RETURN);
						invalidated_cache = true;
						break;
					}
				}

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
				/* JIT handoff: exit the interpreter loop when the next PC is in the
				 * JIT's compilable domain (RAM / registered ROM, or under Coherent
				 * Memory a mapped high-VA code page < 0x50000000 whose live memo
				 * entry resolves to a guest RAM frame), so the outer dispatch
				 * compiles and runs it natively.  When XLATE handoff is active, jump
				 * straight to pdi_execute with deferred decode-cache gating instead of
				 * breaking into the outer decode loop below pdi_decode_entry, which
				 * would otherwise allocate a duplicate block_info on every transition. */
				if (block_pc != pc() &&
				    ppc_jit_aarch64_is_compilable_at((uint32)pc(), (uint32)regs().msr)) {
					if (__builtin_expect(jit_phase_cpu_active, false))
						jit_phase_interpreter_to_jit++;
					if (ppc_jit_aarch64_xlate_handoff_active()) {
						handoff_deferred_dcache = true;
						ppc_jit_aarch64_note_dcache_handoff_reuse();
						goto pdi_execute;
					}
					break;
				}
#endif
				/* #1621 S1a: the same edge, the IR=0 low rule (and a pending flush). */
				NS_PPC_LE_DIVERT();
				if (ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr) ||
				    __builtin_expect(ns_s1_cache_flush_pending != 0, 0)) {
					++s_s1_fetch_diverts;
					s1_phys_interp = true;
					goto do_interpret;
				}

				if ((block_pc != pc() || spcflags_ran) && ((bi = my_block_cache.find(pc())) == NULL))
					break;
#ifdef SHEEPSHAVER
				/* #1621 S3: this edge reuses the next block (or re-runs bi itself on a
				 * self-loop) without passing pdi_execute, so it makes the same check.
				 * A dropped block breaks to the loop top, which redecodes this PC. */
				if (__builtin_expect(ns_xlate_requested != 0, 0)) {
					const int xl_gate = ns_xlate_dcache_gate(bi, &xl_mode, &xl_pa);
					if (xl_gate < 0) {
						s1_phys_interp = true;
						goto do_interpret;
					}
					if (xl_gate == 0)
						break;
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
					/* Cold/evicted fetch-memo companion to ppc_jit_aarch64_is_compilable_at:
					 * ns_xlate_dcache_gate() just validated bi against the live guest map
					 * (xl_mode, xl_pa) with zero extra TLB walk.  If this already-decoded
					 * block is a mapped RAM-backed VA < 0x50000000 (e.g. a high-VA CFM page
					 * whose s_xl_fc slot was cold or evicted), hand off to pdi_execute so
					 * the JIT dispatcher refreshes s_xl_fc and runs the native block. */
					if (block_pc != pc() && xl_mode == NS_XL_IR1_MAPPED &&
					    ppc_jit_aarch64_is_xlate_mapped_compilable(
					        (uint32)pc(), (uint32)regs().msr, xl_pa)) {
						if (__builtin_expect(jit_phase_cpu_active, false))
							jit_phase_interpreter_to_jit++;
						handoff_deferred_dcache = true;
						ppc_jit_aarch64_note_dcache_handoff_reuse();
						goto pdi_execute;
					}
#endif
				}
#endif
			}
		}
#else
		goto do_interpret;
#endif
	}
#endif

	/* The ordinary engine used to fall through directly to do_interpret.  #1080
	 * inserted the canonical label between those paths, so a completed nested
	 * execute() entered the default-off route at the 68k host boundary and
	 * aborted at 0x680d0200.  Preserve the old edge explicitly; only the pinned
	 * gate-on dispatch above may enter the canonical lane. */
	goto do_interpret;

#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
  do_instruction_jit:
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	if (__builtin_expect(ns_ilk_verify.arm != 0, 0))   /* #3218 shadow verify */
		ppc_jit_aarch64_ilk_verify_note((uint32_t)pc(), NS_ILKV_OTHER_ROUTE, NULL, 0, 0, 0, (uint32_t)regs().msr);
#endif
    if (__builtin_expect(ns_process_census_fault_diag_active, 0))
        ns_process_census_diag_route(uint32(pc()), execute_depth);
	static const bool real_chain_census =
		newsheep::nkdr::internal::
		guest_instruction_jit_live_real_chain_census_enabled();
    /* #1404: legacy periodic RAM access has no reviewed canonical snapshot
     * contract. Report the lane gap before it can masquerade as missing RAM. */
    ns_timed_ram_check(2,0); // Unsupported receipt needs no clock read.
	/* #1071 correctness lane: each dispatch creates one sealed live-fetch
	 * session, emits an immediate-use unregistered block, closes every retained
	 * word again, and executes it once.  It deliberately never rejoins either
	 * PC-only cache or any direct-chain table. */
	if (!jit_runtime_enabled()) {
		if (!g_cpu_boot_state.ijit_disabled_logged) {
			g_cpu_boot_state.ijit_disabled_logged = true;
			fprintf(stderr,
			        "[GUEST-IJIT] deferred canonical route to interpreter while NS_USE_JIT=0\n");
			fflush(stderr);
		}
		goto do_interpret;
	}
	{
		static bool canonical_jit_initialized = false;
		if (!canonical_jit_initialized) {
			uint32 cache_kb = 262144;
			const char *env = getenv("NS_JIT_CACHE_KB");
			if (env && *env)
				cache_kb = strtoul(env, NULL, 0);
			if (!ppc_jit_aarch64_init(cache_kb)) {
				fprintf(stderr,
				        "[GUEST-IJIT] FATAL native code cache unavailable\n");
				fflush(stderr);
				abort();
			}
			canonical_jit_initialized = true;
		}
	}
	for (;;) {
		if (__builtin_expect(nk_integrity_armed, false))
			ns_nk_integrity_safe_boundary();
		/* VM publication leaves both legacy heartbeat sites and enters this
		 * sealed immediate-use lane.  Keep the portable ladder live here too;
		 * the shared cadence guard coalesces engine handoffs, while checking the
		 * clock only every 4096 dispatches preserves the established hot-path
		 * bound used by the legacy JIT/interpreter loops. */
		++g_cpu_boot_state.canonical_dispatch_count;
		/* #1166 arena-lane work counter.  This loop is where the guest goes
		 * when selector 0 publishes the instruction route (see the comment
		 * directly above), and NOTHING here touches a diag-region counter --
		 * which is why [RATE-HEALTH]'s blocks froze at ~5s while the guest ran
		 * flat out.  One relaxed increment; unit = SESSIONS, not instructions.
		 * See SheepShaver/src/include/ns_arena_work.h's DOMAIN block. */
		ns_arena_work_site(ns_arena_work::LANE_IJIT);
		/* #1950 NS_VIRT_TICK=icount, ijit lane: one unit per session.  VM-on only.  Counted
		 * so an armed VM-on run is not left without ticks; NOT validated in this increment
		 * (whether a session's extent is a function of the guest path is unexamined). */
		if (ns_virt_tick_counting() &&
		    ns_virt_tick_add(NS_VIRT_TICK_LANE_IJIT, 1))
			spcflags().set(SPCFLAG_CPU_VIRT_TICK);
		/* #1300 NS_IJIT_FAULT_CLOCK in-band witness + heartbeat. Registered HERE,
		 * at the top of the loop that hosts the FaultAtEntry branch below, so the
		 * liveness fact and the thing counted share a lane; a witness outside this
		 * loop would report success by being absent. */
		ns_ijit_fault_clock_dispatch();
		if (g_cpu_boot_state.canonical_dispatch_count == 1u ||
		    (g_cpu_boot_state.canonical_dispatch_count & 0xfffu) == 0u)
			ns_boot_ladder_check_periodic(jit_elapsed_s());
		const int ijit_stats = ns_ijit_stats_armed();
		const unsigned ijit_sample_log2 = ijit_stats ? ns_ijit_timing_sample_log2() : 0;
		/* Keep #2121 full-timing's start point. Sampled timing starts only
		 * after the DR arena is excluded, so every selection is eligible IJIT. */
		uint64_t ijit_full_t0 = 0;
		if (__builtin_expect(ijit_stats != 0 && ijit_sample_log2 == 0, 0))
			ijit_full_t0 = ns_ijit_cpu_ns();
		using namespace newsheep::nkdr::internal;
		/* PPC-LE: the canonical lane compiles and runs PC-keyed native code; LE code
		 * leaves it for do_interpret before any lookup or session. */
		NS_PPC_LE_DIVERT();
		const uint32 fetch_pc = (uint32)pc();
		if (__builtin_expect(real_chain_census, 0))
			guest_instruction_jit_live_real_chain_entry(fetch_pc);
		/* The DR arena is an authenticated host-emulator instruction realm, not
		 * guest paged code.  Leave it through the ordinary interpreter; pdi_execute
		 * dynamically re-enters this lane as soon as the arena returns to guest PPC. */
		if (ns_m18_instruction_arena_pc(fetch_pc)) {
			ns_vm_return_ledger_entry(regs_ptr(), fetch_pc);
			ns_m18_vm_postpublish_receipt_entry("arena-interp", fetch_pc, gpr(1), gpr(7),
			        gpr(8), gpr(9), gpr(14), gpr(15), gpr(16), gpr(17), gpr(19), (uint32_t)lr(), cr().get());
			if (ns_m18_vm_shadow_active_flag != 0 &&
			    execute_depth == 1 && jit_runtime_enabled() &&
			    !ns_nk_copy_access_active(regs_ptr()) &&
			    ns_m18_arena_jit_postpublish_enabled())
				goto pdi_decode_entry;
			else
				goto do_interpret;
		}
		/* The flag is the one-way shadow-publish witness. A sampled dispatch
		 * crossing that boundary is discarded at its terminal below. */
		const unsigned ijit_phase = ns_m18_vm_shadow_active_flag != 0 ? 1u : 0u;
		const bool ijit_sampled = ijit_stats && ijit_sample_log2 != 0 &&
			ns_ijit_timing_sample_pick(ijit_sample_log2);
		const bool ijit_timing = ijit_stats && (ijit_sample_log2 == 0 || ijit_sampled);
		uint64_t ijit_t0 = ijit_full_t0, ijit_t1 = 0;
		if (__builtin_expect(ijit_sampled, 0))
			ijit_t0 = ns_ijit_cpu_ns();
		uint64_t sample_lookup_ns = 0, sample_begin_ns = 0;
		uint64_t sample_compile_ns = 0, sample_finalize_ns = 0;
		NsIjitPhaseCost &phase_cost = ns_ijit_phase[ijit_phase];
		if (__builtin_expect(ijit_stats != 0, 0))
			++phase_cost.dispatches;
		if (__builtin_expect(ijit_sampled, 0))
			++phase_cost.selected_dispatches;
		ns_vm_return_ledger_entry(regs_ptr(), fetch_pc);
		/* One native dispatch ATTEMPT before either cached or fresh execution. */
		ns_m18_vm_postpublish_receipt_entry("ijit", fetch_pc, gpr(1), gpr(7),
		        gpr(8), gpr(9), gpr(14), gpr(15), gpr(16), gpr(17), gpr(19), (uint32_t)lr(), cr().get());
		/* #1151 translation cache (NS_IJIT_CACHE=1, default off).  A hit has
		 * already re-run the lane's exact per-word certification against a
		 * retained record set, so it carries the same authority as a fresh
		 * session; it simply skips re-establishing and re-compiling what did not
		 * change.  Refused whenever the post-MR observer is armed, because an
		 * observer stop changes the emitted block's shape.  A hit joins the SAME
		 * post-block tail as a fresh compile - it must not grow a second
		 * scheduler-poll or receipt seam. */
		bool ijit_cache_hit = false;
		uint64_t ijit_execution_token = 0;
		bool ijit_verify_pending = false;
		/* #2184: ijit_verify_hit is deliberately left uninitialised. It is read
		 * only under ijit_verify_pending, and that flag is set only on the line
		 * that copies `hit` into it. If a new reader is added outside that
		 * guard, zero it again, or it will read stack garbage.
		 * `compiled` needs no memset because its constructor already
		 * value-initialises status and block. The cache-hit path then assigns
		 * every ppc_jit_block field, including code_size, which the old memset
		 * left at 0 on hits. */
		newsheep::nkdr::internal::GuestInstructionJitLiveCachedBlock
			ijit_verify_hit;
		ppc_jit_aarch64_canonical_compile_result compiled;
		GuestInstructionJitLiveStopCause cached_stop_cause =
			GuestInstructionJitLiveStopCause::None;
		uint64_t ijit_t_lookup0 = 0;
		if (__builtin_expect(ijit_timing, 0))
			ijit_t_lookup0 = ns_ijit_cpu_ns();
		const bool cache_lookup_enabled =
			newsheep::nkdr::internal::guest_instruction_jit_live_cache_enabled();
		if (__builtin_expect(ijit_stats != 0, 0)) {
			if (cache_lookup_enabled) ++phase_cost.lookup_attempts;
			else ++phase_cost.bypasses;
		}
		if (__builtin_expect(cache_lookup_enabled, 0)) {
			newsheep::nkdr::internal::GuestInstructionJitLiveCachedBlock hit;
			if (newsheep::nkdr::internal::guest_instruction_jit_live_cache_lookup(
			        fetch_pc, ppc_jit_aarch64_canonical_shape_epoch(), &hit)) {
				if (__builtin_expect(ns_ijit_cache_verify_armed() != 0, 0)) {
					if (__builtin_expect(ijit_stats != 0, 0))
						++phase_cost.verify_hits;
					ijit_verify_pending = true;
					ijit_verify_hit = hit;
					goto ijit_slow_path;
				}
				compiled.status =
					(PpcJitAarch64CanonicalCompileStatus)hit.compile_status;
				compiled.block.code = (uint32_t *)hit.code;
				compiled.block.chain_code = NULL;
				compiled.block.code_size = hit.code_size;
				compiled.block.ppc_start_pc = fetch_pc;
				compiled.block.ppc_end_pc = hit.ppc_end_pc;
				compiled.block.n_insns = hit.n_insns;
				compiled.block.complete = true;
				cached_stop_cause =
					(GuestInstructionJitLiveStopCause)hit.stop_cause;
				ijit_cache_hit = true;
				ijit_execution_token = hit.execution_token;
				if (__builtin_expect(ijit_stats != 0, 0)) {
					++phase_cost.hits;
					ns_ijit_stat_dispatches++;
					ns_ijit_stat_cache_hits++;
					ns_ijit_stat_insns += (uint64_t)hit.n_insns;
					const uint32_t slot = (fetch_pc >> 2) & 0xffffu;
					if (ns_ijit_pc_witness[slot] == fetch_pc)
						ns_ijit_stat_repeats++;
					else
						ns_ijit_pc_witness[slot] = fetch_pc;
				}
			}
		}
		ijit_slow_path:
		/* Ordinary hits fall through here; verification hits jump here. Both
		 * pay the live translation-certification lookup and must be timed.
		 * #2184: retain lookup end timestamp so cache hits do not pay an extra
		 * clock_gettime syscall before block execution. */
		uint64_t ijit_t_lookup1 = 0;
		if (__builtin_expect(ijit_timing, 0)) {
			ijit_t_lookup1 = ns_ijit_cpu_ns();
			const uint64_t elapsed = ijit_t_lookup1 - ijit_t_lookup0;
			if (ijit_sampled) sample_lookup_ns = elapsed;
			else phase_cost.lookup_ns += elapsed;
		}
		if (ppc_jit_routing_bound_canonical && ijit_cache_hit) _exit(4);
		if (!ijit_cache_hit) {
		if (__builtin_expect(ijit_stats != 0, 0))
			++phase_cost.fresh_paths;
		uint64_t ijit_t_begin0 = 0;
		if (__builtin_expect(ijit_timing, 0))
			ijit_t_begin0 = ns_ijit_cpu_ns();
		if (__builtin_expect(ijit_stats != 0, 0)) {
			ns_ijit_stat_dispatches++;
			const uint32_t slot = (fetch_pc >> 2) & 0xffffu;
			if (ns_ijit_pc_witness[slot] == fetch_pc)
				ns_ijit_stat_repeats++;
			else
				ns_ijit_pc_witness[slot] = fetch_pc;
		}
		GuestInstructionJitLiveSession session =
			guest_instruction_jit_live_begin();
		if (__builtin_expect(ijit_timing, 0)) {
			const uint64_t elapsed = ns_ijit_cpu_ns() - ijit_t_begin0;
			if (ijit_sampled) sample_begin_ns = elapsed;
			else {
				ns_ijit_ns_begin += elapsed;
				phase_cost.begin_ns += elapsed;
			}
		}

		if (session.entry_status() ==
		    GuestInstructionJitLiveEntryStatus::FaultAtEntry) {
			if (__builtin_expect(ijit_stats != 0, 0))
				++phase_cost.entry_faults;
			const GuestIsiLiveOutcome outcome = session.entry_outcome();
			guest_instruction_jit_live_discard(&session);
			if (!guest_isi_fault_plan_valid(outcome, fetch_pc, fetch_pc)) {
				fprintf(stderr,
				        "[GUEST-IJIT] FATAL malformed entry fault pc=%08x\n",
				        fetch_pc);
				fflush(stderr);
				abort();
			}
			fprintf(stderr,
			        "[GUEST-IJIT] pc=%08x status=ArchitecturalFaultAtEntry "
			        "n=0 end=%08x stop=None\n",
			        fetch_pc, fetch_pc);
			/* Preserve the legacy line for exact-match consumers. Report the
			 * validated fault before delivery changes the CPU's MSR/PC. */
			guest_instruction_jit_live_report_entry_fault(
				stderr, fetch_pc, regs().msr, outcome);
			/* #1300: the legacy status line above is ungated, unchanged and parsed by existing
			 * tooling; the timestamp goes on a line of its own. */
			ns_ijit_fault_clock_fault(fetch_pc);
			guest_isi_apply_plan(this, outcome.delivery_plan());
			/* Fault delivery is a handled IJIT dispatch, even though no native
			 * block executes. Keep its CPU time in the phase total so begin/lookup
			 * time cannot appear without a matching denominator. */
			if (__builtin_expect(ijit_timing, 0)) {
				if (ijit_sampled &&
				    (ns_m18_vm_shadow_active_flag != 0) != (ijit_phase != 0))
					++phase_cost.transition_dropped;
				else {
					const uint64_t elapsed = ns_ijit_cpu_ns() - ijit_t0;
					if (ijit_sampled)
						ns_ijit_timing_sample_accept(phase_cost,
							cache_lookup_enabled, ijit_cache_hit,
							ijit_verify_pending, false, elapsed,
							sample_lookup_ns, sample_begin_ns, 0, 0, 0);
					else phase_cost.total_ns += elapsed;
				}
			}
			continue;
		}
		if (session.entry_status() !=
		    GuestInstructionJitLiveEntryStatus::EntryCompleted) {
			const unsigned entry_status = (unsigned)session.entry_status();
			guest_instruction_jit_live_discard(&session);
			fprintf(stderr,
			        "[GUEST-IJIT] FATAL begin pc=%08x status=%u\n",
			        fetch_pc, entry_status);
			fflush(stderr);
			abort();
		}

		uint64_t ijit_t_comp0 = 0;
		if (__builtin_expect(ijit_timing, 0))
			ijit_t_comp0 = ns_ijit_cpu_ns();
		if (__builtin_expect(ijit_stats != 0, 0))
			++phase_cost.compile_attempts;
		if (ppc_jit_routing_bound_canonical) {
			ppc_jit_routing_bound_run(fetch_pc,NULL,0,&session);
			_exit(4);
		}
		compiled = ppc_jit_aarch64_compile_canonical(fetch_pc, &session);
		if (__builtin_expect(ijit_timing, 0)) {
			const uint64_t elapsed = ns_ijit_cpu_ns() - ijit_t_comp0;
			if (ijit_sampled) sample_compile_ns = elapsed;
			else {
				ns_ijit_ns_compile += elapsed;
				phase_cost.compile_ns += elapsed;
			}
		}
		if (compiled.status !=
		        PpcJitAarch64CanonicalCompileStatus::Complete &&
		    compiled.status !=
		        PpcJitAarch64CanonicalCompileStatus::AuthenticatedPrefix) {
			guest_instruction_jit_live_discard(&session);
			fprintf(stderr,
			        "[GUEST-IJIT] FATAL compile pc=%08x status=%u\n",
			        fetch_pc, (unsigned)compiled.status);
			fflush(stderr);
			abort();
		}
		if (__builtin_expect(ijit_stats != 0, 0) && compiled.block.code &&
		    compiled.block.n_insns > 0)
			++phase_cost.compiled;

		cached_stop_cause = session.stop_cause();
		uint64_t ijit_t_fin0 = 0;
		if (__builtin_expect(ijit_timing, 0))
			ijit_t_fin0 = ns_ijit_cpu_ns();
		const GuestInstructionJitLiveFinalizeStatus finalized =
			guest_instruction_jit_live_finalize(&session);
		if (__builtin_expect(ijit_timing, 0)) {
			const uint64_t elapsed = ns_ijit_cpu_ns() - ijit_t_fin0;
			if (ijit_sampled) sample_finalize_ns = elapsed;
			else {
				ns_ijit_ns_finalize += elapsed;
				phase_cost.finalize_ns += elapsed;
			}
		}
		if (__builtin_expect(ijit_stats != 0, 0)) {
			unsigned all_rom = 0;
			const unsigned n = newsheep::nkdr::internal::
				guest_instruction_jit_live_last_composition(&all_rom);
			ns_ijit_stat_words += n;
			ns_ijit_stat_all_rom += all_rom;
		}
		if (finalized != GuestInstructionJitLiveFinalizeStatus::Ready ||
		    !compiled.block.code || compiled.block.n_insns <= 0 ||
		    compiled.block.ppc_start_pc != fetch_pc ||
		    compiled.block.chain_code != NULL) {
			fprintf(stderr,
			        "[GUEST-IJIT] FATAL finalize pc=%08x compile=%u "
			        "finalize=%u code=%p n=%d chain=%p\n",
			        fetch_pc, (unsigned)compiled.status,
			        (unsigned)finalized, (void *)compiled.block.code,
			        compiled.block.n_insns,
			        (void *)compiled.block.chain_code);
			fflush(stderr);
			abort();
		}
		/* Bind the certified fresh clone only after validating the emitted block,
		 * and before cache_commit consumes its separate pending record copy. */
		ijit_execution_token =
			guest_instruction_jit_live_execution_bind_fresh(
				fetch_pc, compiled.block.code,
				ppc_jit_aarch64_canonical_shape_epoch());

		const char *status_name = compiled.status ==
			PpcJitAarch64CanonicalCompileStatus::Complete
			? "Complete" : "AuthenticatedPrefix";
		const char *stop_name = "None";
		switch (cached_stop_cause) {
		case GuestInstructionJitLiveStopCause::BoundaryResolved:
			stop_name = "BoundaryResolved"; break;
		case GuestInstructionJitLiveStopCause::BoundaryNeedsReferenced:
			stop_name = "BoundaryNeedsReferenced"; break;
		case GuestInstructionJitLiveStopCause::BoundaryFault:
			stop_name = "BoundaryFault"; break;
		case GuestInstructionJitLiveStopCause::ObserverTarget:
			stop_name = "ObserverTarget"; break;
		case GuestInstructionJitLiveStopCause::None:
			break;
		}
		static int trace_success = -1;
		static uint32 trace_pcs[32];
		static uint64 trace_pc_hits[32];
		static unsigned trace_pc_count = 0;
		if (trace_success < 0) {
			const char *value = getenv("NS_GUEST_INSTRUCTION_A64_TRACE");
			trace_success = value && strcmp(value, "1") == 0 ? 1 : 0;
			/* A full success trace can be extremely noisy in the post-VM loop.
			 * Keep the existing all-PC switch, but let trajectory capture request
			 * a bounded semicolon-separated set of authentic entry PCs. */
			const char *cursor = getenv("NS_GUEST_INSTRUCTION_A64_TRACE_PCS");
			while (!trace_success && cursor && *cursor && trace_pc_count < 32) {
				char *end = NULL;
				unsigned long parsed = strtoul(cursor, &end, 0);
				if (end == cursor || (end && *end && *end != ';'))
					break;
				trace_pcs[trace_pc_count++] = (uint32)parsed;
				cursor = end && *end == ';' ? end + 1 : end;
			}
		}
		bool trace_this = trace_success != 0;
		for (unsigned i = 0; !trace_this && i < trace_pc_count; ++i) {
			/* A selected instruction can be an interior word of a sealed
			 * immediate-use block (for example a compare followed by its
			 * branch).  Matching entry alone would manufacture a false
			 * negative.  The final sealed end is the authority for coverage. */
			if (fetch_pc <= trace_pcs[i] &&
			    trace_pcs[i] < compiled.block.ppc_end_pc)
				trace_this = trace_pc_hits[i]++ == 0;
		}
		if (trace_this) {
			fprintf(stderr,
			        "[GUEST-IJIT] pc=%08x status=%s n=%d end=%08x stop=%s\n",
			        fetch_pc, status_name, compiled.block.n_insns,
			        compiled.block.ppc_end_pc, stop_name);
			fflush(stderr);
		}

		if (__builtin_expect(ijit_verify_pending, 0)) {
			/* Fail-closed differential: a retained block that is not exactly what
			 * a fresh certified session compiles is a correctness defect, not a
			 * performance one. */
			if (ijit_verify_hit.n_insns != compiled.block.n_insns ||
			    ijit_verify_hit.ppc_end_pc != compiled.block.ppc_end_pc ||
			    ijit_verify_hit.compile_status != (uint8_t)compiled.status ||
			    ijit_verify_hit.stop_cause != (uint8_t)cached_stop_cause ||
			    ijit_verify_hit.code_size != compiled.block.code_size ||
			    ijit_verify_hit.code == NULL ||
			    memcmp(ijit_verify_hit.code, compiled.block.code,
			           compiled.block.code_size) != 0) {
				fprintf(stderr,
				        "[IJIT-CACHE-VERIFY] FATAL mismatch pc=%08x "
				        "cached(n=%d end=%08x st=%u stop=%u sz=%zu) "
				        "fresh(n=%d end=%08x st=%u stop=%u sz=%zu) after=%llu\n",
				        fetch_pc, ijit_verify_hit.n_insns,
				        ijit_verify_hit.ppc_end_pc,
				        (unsigned)ijit_verify_hit.compile_status,
				        (unsigned)ijit_verify_hit.stop_cause,
				        ijit_verify_hit.code_size,
				        compiled.block.n_insns, compiled.block.ppc_end_pc,
				        (unsigned)compiled.status,
				        (unsigned)cached_stop_cause,
				        compiled.block.code_size,
				        (unsigned long long)ns_ijit_verify_checked);
				fflush(stderr);
				abort();
			}
			++ns_ijit_verify_checked;
		}
		if (__builtin_expect(
		        newsheep::nkdr::internal::
		            guest_instruction_jit_live_cache_enabled(), 0)) {
			newsheep::nkdr::internal::GuestInstructionJitLiveCachedBlock entry;
			entry.code = (void *)compiled.block.code;
			entry.code_size = compiled.block.code_size;
			entry.ppc_end_pc = compiled.block.ppc_end_pc;
			entry.n_insns = compiled.block.n_insns;
			entry.compile_status = (uint8_t)compiled.status;
			entry.stop_cause = (uint8_t)cached_stop_cause;
			entry.code_generation = ppc_jit_aarch64_canonical_shape_epoch();
			entry.execution_token = 0;
			newsheep::nkdr::internal::guest_instruction_jit_live_cache_commit(
				fetch_pc, &entry);
		}
		if (__builtin_expect(ijit_stats != 0, 0))
			ns_ijit_stat_insns += (uint64_t)compiled.block.n_insns;
		} /* !ijit_cache_hit */
		const GuestInstructionJitLiveStopCause stop_cause = cached_stop_cause;
		uint64_t ijit_t_exec0 = 0;
		if (__builtin_expect(ijit_timing, 0))
			ijit_t_exec0 = ijit_cache_hit ? ijit_t_lookup1 : ns_ijit_cpu_ns();
		/* The observer may refuse custody, but the canonical ABI call remains
		 * unconditional.  Leave precedes every post-block observer so no later
		 * event can be mistaken for part of this direct, unchained block. */
		/* #1603 fault hand-off ring, lane 0 = canonical ijit block entry (block, not
		 * instruction, granularity: a landmark mid-block is invisible here). */
		if (__builtin_expect(ns_fault_handoff_latched, 0))
			ns_fault_handoff_note_exec(0u, fetch_pc, regs_ptr());
		/* #1621 S0 fetch lane: an ijit block (fetched by its translated session). */
		if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(5, (uint32_t)fetch_pc, (uint32_t)regs().msr);
		if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(5, (uint32_t)fetch_pc);   /* #1621 Q7 */
		if (__builtin_expect(ns_process_census_native_diag_active, 0))
			ns_process_census_diag_block(fetch_pc, compiled.block.ppc_end_pc,
				compiled.block.n_insns, execute_depth, false);
		guest_instruction_jit_live_execute_block(
			ijit_execution_token, fetch_pc, compiled.block.code,
			ppc_jit_aarch64_canonical_shape_epoch(),
			(GuestInstructionJitLiveEntryFn)(void *)compiled.block.code,
			regs_ptr());
		if (__builtin_expect(ns_process_census_native_diag_active, 0))
			ns_process_census_diag_block(fetch_pc, compiled.block.ppc_end_pc,
				compiled.block.n_insns, execute_depth, true);
		/* This is deliberately after the direct ABI call and before every
		 * post-block observer.  It records stale authority only; it never
		 * changes the native result or dispatch route. */
		(void)guest_instruction_jit_live_execution_postblock_check();
		if (__builtin_expect(ijit_stats != 0, 0)) {
			++phase_cost.completed;
		}
		if (__builtin_expect(ijit_timing, 0)) {
			ijit_t1 = ns_ijit_cpu_ns();
			if (ijit_sampled) {
				if ((ns_m18_vm_shadow_active_flag != 0) != (ijit_phase != 0))
					++phase_cost.transition_dropped;
				else ns_ijit_timing_sample_accept(phase_cost,
						cache_lookup_enabled, ijit_cache_hit,
						ijit_verify_pending, true, ijit_t1 - ijit_t0,
						sample_lookup_ns, sample_begin_ns,
						sample_compile_ns, sample_finalize_ns,
						ijit_t1 - ijit_t_exec0);
			} else {
				ns_ijit_ns_execute += ijit_t1 - ijit_t_exec0;
				ns_ijit_ns_total += ijit_t1 - ijit_t0;
				phase_cost.execute_ns += ijit_t1 - ijit_t_exec0;
				phase_cost.total_ns += ijit_t1 - ijit_t0;
			}
		}
		if (__builtin_expect(ijit_stats != 0, 0) &&
		    (ns_ijit_stat_dispatches % 2000000ull) == 0ull) {
			ns_ijit_stats_report("periodic");
			ns_ijit_phase_report("periodic");
		}
		ns_vm_return_ledger_post_block(regs_ptr(), fetch_pc, (uint32)pc(),
		        compiled.block.n_insns);
		ns_m18_vm_postpublish_receipt_exit(fetch_pc, (uint32)pc(),
		        compiled.block.n_insns, (unsigned)compiled.status,
		        (unsigned)stop_cause);
		/* Track 3 census: the raw flags BEFORE service are what a native
		 * edge guard would test; service itself may change the next PC. */
		const uint32_t chain_spc_before = real_chain_census ? spcflags().get() : 0;
		if (!spcflags().empty() && !check_spcflags())
			goto return_site;
		/* A chain edge is only the next iteration of this exact canonical loop.
		 * Mark it after scheduler service, which may change the next PC. */
		if (__builtin_expect(real_chain_census, 0))
			guest_instruction_jit_live_real_chain_exit((uint32_t)pc(),
			                                           chain_spc_before);
	}
#endif

  do_interpret:
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* #3218 shadow verify: the interpreter takes this PC (tell the S1 divert apart for the
	 * receipt).  NS_ILKV_VECTOR is no longer produced: its source, the research
	 * NS_M18_VECTOR_LANE custody, was retired by #2210. */
	if (__builtin_expect(ns_ilk_verify.arm != 0, 0))
		ppc_jit_aarch64_ilk_verify_note((uint32_t)pc(), s1_phys_interp ? NS_ILKV_S1
		                                : NS_ILKV_INTERP, NULL, 0, 0, 0, (uint32_t)regs().msr);
#endif
	for (;;) {
		if (__builtin_expect(nk_integrity_armed, false))
			ns_nk_integrity_safe_boundary();
		uint32 opcode = 0;
#ifdef SHEEPSHAVER
		/* PPC-LE: this instruction is fetched little-endian (PC^4) and its data
		 * accesses go through the LE model.  `stop` refuses here, before the fetch:
		 * the engine used to read the BE word at PC and run garbage silently. */
		const bool le_insn = __builtin_expect((regs().msr & 1u) != 0, 0);
		if (__builtin_expect(le_insn, 0) && !ns_ppc_le_munge)
			ns_ppc_le_fetch_stop((uint32)pc(), (uint32)regs().msr);
		const uint32 le_fetch_xor = le_insn ? 4u : 0u;
#endif
		/* #1166 arena-lane work counter: ONE GUEST INSTRUCTION per iteration.
		 * The relocated 68k DR arena executes here (see the arena route test a
		 * few lines below), and this loop has no diag-region counter either, so
		 * this is the other half of the lane the old rate receipt was blind to. */
		ns_arena_work_site(ns_arena_work::LANE_INTERP_INSN);
#ifdef SHEEPSHAVER
		/* #1621 S0: every do_interpret iteration, beside LANE_INTERP_INSN, so the
		 * fetch census proves it saw the whole loop (exact reconciliation). */
		if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_interp_iter();
#endif
#ifdef SHEEPSHAVER
		/* #1950 NS_VIRT_TICK=icount, do_interpret lane: one unit per instruction, the same
		 * iteration LANE_INTERP_INSN counts.  Nested execute() (execute_depth > 1, e.g.
		 * Execute68k from HandleInterrupt) lands here too and shares the one counter. */
		if (ns_virt_tick_counting() &&
		    ns_virt_tick_add(NS_VIRT_TICK_LANE_INTERP, 1))
			spcflags().set(SPCFLAG_CPU_VIRT_TICK);
#endif
		/* #1603 fault hand-off ring: lane 2 = relocated 68k DR arena (the
		 * 0x68000000-0x68100000 window the arena route below uses), lane 1 =
		 * other interpreted PPC.  Off/unlatched cost: one byte load. */
		if (__builtin_expect(ns_fault_handoff_latched, 0))
			ns_fault_handoff_note_exec(((uint32)pc() - 0x68000000u) < 0x00100000u ? 2u : 1u,
			        (uint32)pc(), regs_ptr());
#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
		/* An RFI may resume directly in the sealed DR arena.  The route test below
		 * intentionally keeps that code interpreted, but the authenticated receipt
		 * must still be able to name this exact post-VM return target. */
		if (ns_m18_instruction_arena_pc((uint32)pc())) {
			/* #1166: the arena sub-lane, riding a predicate the dispatcher
			 * already evaluates -- no new test on the hot path. */
			ns_arena_work_site(ns_arena_work::LANE_ARENA_INSN);
			/* #1621 Option 1: the first interpreted arena instruction after a tracked arena DSI
			 * ends the token's scope and names the resume (same pc / pc+4 / other).  Off (no
			 * track, so no live token): one byte load.  The 6806d7e0 compare is the both-arms
			 * 68k bus-error receipt, taken only while tracking. */
			if (__builtin_expect(ns_mrt_token.live, 0))
				ns_mrt_arena_resume((uint32)pc());
			if (__builtin_expect(ns_mrt_track_flag != 0, 0) && (uint32)pc() == 0x6806d7e0u)
				ns_mrt_vec_dispatch(regs_ptr());
			ns_vm_return_ledger_entry(regs_ptr(), (uint32)pc());
			ns_m18_vm_postpublish_receipt_entry("arena-interp", (uint32)pc(), gpr(1), gpr(7),
			        gpr(8), gpr(9), gpr(14), gpr(15), gpr(16), gpr(17), gpr(19), (uint32_t)lr(), cr().get());
		}
		/* Arena execution may return directly to guest PPC without passing the
		 * outer cached dispatcher. Re-sample the mandatory one-way route before
		 * every raw fetch so that edge immediately rejoins canonical A64. */
		/* PPC-LE: neither re-route may take LE code back to a PC-keyed lane. */
		if ((regs().msr & 1u) == 0 &&
		    jit_runtime_enabled() &&
		    newsheep::nkdr::internal::
		        guest_instruction_jit_live_route_enabled() &&
		    !ns_m18_instruction_arena_pc((uint32)pc()))
			goto do_instruction_jit;
		if ((regs().msr & 1u) == 0 &&
		    ns_m18_vm_shadow_active_flag != 0 &&
		    execute_depth == 1 && jit_runtime_enabled() &&
		    !ns_nk_copy_access_active(regs_ptr()) && newsheep::nkdr::internal::
		        guest_instruction_jit_live_route_enabled() &&
		    ns_m18_arena_jit_postpublish_enabled() &&
		    ns_m18_instruction_arena_pc((uint32)pc()))
			goto pdi_decode_entry;
#endif
#ifdef SHEEPSHAVER
		/* #1621 S3 PR1 (NS_M18_XLATE=1, default off): an IR=1 fetch goes through the
		 * ITLB.  0 = not XLATE's fetch (unarmed, IR=0, or an aperture:
		 * the branches below are unchanged); 1 = served from the frame the guest's map
		 * names; 2 = a miss the map cannot satisfy (no PTE, no-execute, guarded, or a
		 * frame we do not host) -- the existing canonical ISI branch below delivers the
		 * guest's ISI, or completes the fetch through its own endpoint (ROM, MMIO).
		 * Unarmed: one load of a zero word. */
		int xlate_fetch = 0;
		if (__builtin_expect(ns_xlate_armed != 0, 0) &&
		    (regs().msr & 0x20u) != 0) {
			uint32 xpa = 0;
			/* PPC-LE: the word lives at PC^4; same page, so same status and frame. */
			const guest_xlate_status_t xs =
				guest_xlate_fetch((uint32)pc() ^ le_fetch_xor, (uint32)regs().msr, &opcode, &xpa);
			if (xs == GUEST_XLATE_OK) {
				xlate_fetch = 1;
				/* The fetch half of the host-view coupling (s1::xlate_low_consistent).
				 * Under Coherent VM-on, ns_xlate_static_low_end narrows the static host
				 * alias to wired low memory [0, 0x3000) while [0x3000, LOW_END) resolves
				 * dynamically through ns_xlate_host_tail. */
				const bool active_alias = ns_s1_low_armed != 0;
				if (__builtin_expect(!(active_alias && (uint32)pc() >= ns_xlate_static_low_end) &&
				                     !s1::xlate_low_consistent((uint32)pc() ^ le_fetch_xor, xpa, active_alias), 0))
					ns_xlate_low_disagree((uint32)pc() ^ le_fetch_xor, xpa, "interp-fetch");
			} else if (xs != GUEST_XLATE_APERTURE) {
				xlate_fetch = 2;
				/* The canonical ISI branch below excludes the 68k arena (emulator code
				 * that branch never fetches); an arena PC the ITLB cannot map would
				 * otherwise fall to the raw flat fetch, silently.  The guest's own
				 * DBAT/IBAT maps the arena (I1882 §3), so this is not expected. */
				if (ns_m18_instruction_arena_pc((uint32)pc()))
					ns_xlate_fail_stop("arena-fetch-not-translated");
			}
		}
		if (xlate_fetch == 1) {
			/* #1621 S0 fetch lane: a translated fetch (lane 2, the ISI-transaction lane's
			 * view: the frame the map names). */
			if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(2, (uint32_t)pc(), (uint32_t)regs().msr);
			if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(2, (uint32_t)pc());   /* #1621 Q7 */
		} else if ((guest_isi_fetch_route || ns_m18_vm_shadow_active_flag != 0 ||
		            xlate_fetch == 2) &&
		    !ns_m18_instruction_arena_pc((uint32)pc())) {
			using namespace newsheep::nkdr;
			using namespace newsheep::nkdr::internal;
			const uint32 fetch_pc = (uint32)pc();
			ns_vm_return_ledger_entry(regs_ptr(), fetch_pc);
			ns_m18_vm_postpublish_receipt_entry("isi-interp", fetch_pc, gpr(1), gpr(7),
			        gpr(8), gpr(9), gpr(14), gpr(15), gpr(16), gpr(17), gpr(19), (uint32_t)lr(), cr().get());
			/* Once selector 0 publishes its shadow, canonical fetch leaves the
			 * decode-cache lane.  Feed an explicitly armed trace here too; otherwise
			 * a zero decode-cache count would falsely claim that the immediate
			 * successor never executed.  The probe is observational and remains off
			 * unless NS_M18_DECODE_TRACE was accepted. */
			if (__builtin_expect(ns_dtrace_enabled(), false))
				dtrace_probe_instr(fetch_pc,true);
			/* The transaction witnesses the actual word read. Preserve the
			 * architectural PC for dispatch, diagnostics and the ISI retry. */
			const uint32 fetch_ea = fetch_pc ^ le_fetch_xor;
			InstructionFetchRequest request;
			request.source = GuestAddress::claim_effective(
				fetch_ea, AccessIntent::PpcFetch);
			request.kind = AccessKind::PpcInstructionFetch;
			request.width = 4;
			request.byte_order = GuestByteOrder::BigEndian;

			const GuestIsiLiveOutcome outcome =
				guest_isi_live_execute(request);
			if (outcome.status() == GuestIsiLiveOutcomeStatus::Completed) {
				/* #1621 S0 fetch lane: a translated (ISI-transaction) fetch. */
				if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(2, (uint32_t)fetch_pc, (uint32_t)regs().msr);
				if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(2, (uint32_t)fetch_pc);   /* #1621 Q7 */
				if (!guest_isi_completed_opcode(outcome, fetch_ea, &opcode)) {
					const InstructionTransactionResult &result =
						outcome.transaction_result();
					fprintf(stderr,
					        "[GUEST-ISI] malformed Completed pc=%08x "
					        "outcome=%u reject=%u transaction=%u fault=%u "
					        "treject=%u result=%u plan=%u\n",
					        fetch_pc, (unsigned)outcome.status(),
					        (unsigned)outcome.reject_cause(),
					        (unsigned)result.status, (unsigned)result.fault,
					        (unsigned)result.reject,
					        outcome.has_transaction_result() ? 1u : 0u,
					        outcome.has_delivery_plan() ? 1u : 0u);
					fflush(stderr);
					abort();
				}
			} else if (outcome.status() ==
			           GuestIsiLiveOutcomeStatus::FaultPrepared) {
				const InstructionTransactionResult &result =
					outcome.transaction_result();
				const GuestIsiLiveDeliveryPlan &plan =
					outcome.delivery_plan();
				if (!guest_isi_fault_plan_valid(outcome, fetch_pc, fetch_ea)) {
					fprintf(stderr,
					        "[GUEST-ISI] malformed FaultPrepared pc=%08x "
					        "outcome=%u reject=%u transaction=%u fault=%u "
					        "treject=%u result=%u plan=%u\n",
					        fetch_pc, (unsigned)outcome.status(),
					        (unsigned)outcome.reject_cause(),
					        (unsigned)result.status, (unsigned)result.fault,
					        (unsigned)result.reject,
					        outcome.has_transaction_result() ? 1u : 0u,
					        outcome.has_delivery_plan() ? 1u : 0u);
					fflush(stderr);
					abort();
				}

				guest_isi_apply_plan(this, plan);
				continue;
			} else {
				fprintf(stderr,
				        "[GUEST-ISI] canonical fetch failed pc=%08x "
				        "msr=%08x sprg0=%08x sprg3=%08x outcome=%u reject=%u "
				        "result=%u plan=%u\n",
				        fetch_pc, (unsigned)regs().msr, (unsigned)regs().sprg[0],
				        (unsigned)regs().sprg[3], (unsigned)outcome.status(),
				        (unsigned)outcome.reject_cause(),
				        outcome.has_transaction_result() ? 1u : 0u,
				        outcome.has_delivery_plan() ? 1u : 0u);
				fflush(stderr);
				abort();
			}
		} else
#endif
		{
#ifdef SHEEPSHAVER
			/* #1621 S1a: below 0x00c00000 the word is IR-keyed (alias for IR=1,
			 * physical for IR=0), so an armed low fetch reads ONLY through
			 * ns_s1_fetch_word.  It used to read vm_read_memory_4(pc) first and
			 * discard it; for an IR=0 PC in the alias tail [0x3000, 0x00c00000)
			 * that throwaway host read treated the PHYSICAL fetch address as a
			 * Mac OS logical address and asked the host-tail resolver, which
			 * fail-stops (host-access-to-alias-tail) when a foreign SDR1 is live
			 * (Virtual PC's sc hook at 00bdd510/514, IR=0).  The opcode is
			 * unchanged in every case; host_tail_accesses no longer counts these
			 * discarded reads.  Unarmed or >= LOW_END: the old single host read.
			 * Unarmed: one load of a zero flag. */
			/* PPC-LE: XOR 0 unless this is an LE fetch (PC^4, same page and the same
			 * side of LOW_END, which is 4 KiB-aligned). */
			const uint32 raw_fetch_ea = (uint32)pc() ^ le_fetch_xor;
			if (__builtin_expect(ns_s1_low_armed != 0, 0) && raw_fetch_ea < s1::LOW_END)
				opcode = ns_s1_fetch_word(raw_fetch_ea, (uint32)regs().msr);
			else
				opcode = vm_read_memory_4(raw_fetch_ea);
#else
			opcode = vm_read_memory_4(pc());
#endif
#ifdef SHEEPSHAVER
			/* #1621 S0 fetch lane: the raw flat fetch (arena, pre-publish, VM off). */
			if (__builtin_expect(ns_fl_fetch_on != 0, 0)) ns_fl_fetch_note(1, (uint32_t)pc(), (uint32_t)regs().msr);
			if (__builtin_expect(ns_q7_on != 0, 0)) ns_q7_pc_note(1, (uint32_t)pc());   /* #1621 Q7 */
#endif
		}
#ifdef SHEEPSHAVER
		/* #1300 interp-lane site for the $FE06 selector census -- THE LANE THAT
		 * SURVIVES THE PUBLISH. Its legacy-JIT sites go dark at [NW-VM-SHADOW]
		 * INSTALLED, and the first run of this instrument measured exactly that:
		 * a POST-publish witness of 0, i.e. UNMEASURED rather than "no selector
		 * was called". Placed OUTSIDE ns_dr_r24_live() on purpose: that predicate
		 * is itself a post-publish arming condition, and gating the census on it
		 * would reintroduce the same blindness one level down. Per-instruction
		 * and exact-PC here, so this site needs no chain break to be a true count. */
		if (__builtin_expect(s_dr_arena_hook_armed != 0, false))
			ns_vm_selector_census_observe(regs_ptr(), (uint32)pc());
#endif
#if defined(SHEEPSHAVER) && defined(__aarch64__) && defined(USE_AARCH64_JIT)
		/* The post-RFI DR emulator's live subrange stays in this interpreter loop,
		 * so the usual cached-block r24 observer cannot see its 68k transitions. Feed only
		 * the non-wrapping stream here after its authenticated #1148 receipt;
		 * recording it at generic interpreter sites would turn this bounded
		 * occurrence comparison into a boot-global trace. */
		if (ns_dr_r24_live((uint32)pc())) {
			if (s_r24stream_state == 1)
				r24stream_emit((uint32)gpr(24), (uint32)gpr(27), (uint32)pc());
			if (__builtin_expect(s_psc_state == 1, false))
				psc_record((uint32_t)gpr(24), regs_ptr());
			if (__builtin_expect(s_sel12_state == 1, false))
				sel12_record((uint32_t)gpr(24), regs_ptr());
			/* NS_M18_JSR_LEDGER (#1151) interp-lane site. The legacy-JIT sites
			 * alone go dark on the park arm; r24stream_emit is documented as the
			 * one 68k observer that survives the VM-shadow publish, so the ledger
			 * is placed beside it, on the same lane, with the same gating. */
			if (__builtin_expect(s_jsrl_state != 0, false))
				jsrl_record((uint32_t)gpr(24), (uint32_t)gpr(1), (uint32_t)pc());
			/* NS_M18_FRAME_WATCH (#1151) interp-lane site — the surviving lane. */
			if (__builtin_expect(s_fw_state != 0, false))
				fw_record((uint32_t)gpr(24), (uint32_t)gpr(1), (uint32_t)pc());
			/* NS_M18_DWELL_WORK (#1166) interp-lane site — the surviving lane. */
			if (__builtin_expect(s_dw_state == 1, false))
				dw_record((uint32_t)gpr(24));
			/* NS_M18_VECTOR_HIST (#1166) interp-lane site — the surviving lane. */
			if (__builtin_expect(s_vh_state == 1, false))
				vh_record((uint32_t)gpr(24));
			if (__builtin_expect(s_bombpc_state != 0, false))
				ns_bombpc_record((uint32_t)gpr(24), (uint32_t)pc(), regs_ptr());
			if (__builtin_expect(s_vmcs_state == 1, false))
				vmcs_record((uint32_t)gpr(24), (uint32_t)gpr(1));
			/* NS_M18_SYSTRAJ (#1166) interp-lane site — MEASURED BLIND SPOT, not a
			 * guess.  With only the two legacy-JIT sites the recorder logged 23,350
			 * distinct 68k PCs per run and NOT ONE inside 0x002d1800-0x002d18f0 —
			 * the ptch-420 StartVM worker band — in four runs, two of which COMPLETED
			 * StartVM and whose fw_record band ring recorded that same band up to
			 * 0x002d18ea in the same process.  fw_record differs from the recorder in
			 * exactly one thing: it also has this interp site.  So a trajectory
			 * set-difference taken without this line is structurally unable to say
			 * anything about the routine #1151/#1166 are about, and its "no A-only
			 * PCs" reads as a measured sameness when it is a blind spot.
			 * WHY here and not a new hook: same lane, same gating discipline, same
			 * dedup semantics as the ledger and the frame watch beside it; the
			 * recorder is register-only (reads gpr(24) and nothing else) so it cannot
			 * fault the boot it observes.  Default-off; zero cost unset.
			 * ALTERNATIVE REJECTED: arming a second recorder on the interp lane and
			 * merging offline — two sequences cannot be merged into one first-visit
			 * ORDER without a shared clock, and the order is half the instrument.
			 * BLOCKER this removes: docs/newworld-boot/I1166-TRAJECTORY-DIFF.md §3.
			 * Refs: #1166, #1151. */
			if (__builtin_expect(s_systraj_armed == 1, false))
				ns_systraj_record((uint32_t)gpr(24));
			const bool other_scope = ns_m18_vm_postpublish_receipt_postanchor_active();
			/* SNAP68K and REACH normally live at cached JIT entries too.  Pair
			 * them with the same receipt-gated interpreter sample so a consumer
			 * dump names this DR occurrence rather than an earlier boot visit. */
			if (other_scope) {
				snap68k_check((uint32)gpr(24), (uint32)pc());
				reach_latch_record((uint32)gpr(24), regs_ptr(), (uint32)pc());
				ns_vm_postpublish_continuation_tuple(regs_ptr(), (uint32)gpr(24),
				                                      (uint32)pc());
			}
		}
#endif
		/* Keep the default-off path out of every interpreter instruction: the
		 * cached environment gate is consulted only at the exact NK entry. */
		if (__builtin_expect((uint32_t)pc() == NS_NK_INTEGRITY_LIVE_BEGIN &&
		                     nk_integrity_armed, false))
			ns_nk_integrity_instruction((uint32_t)pc());
		const instr_info_t *ii = decode(opcode);
		if (__builtin_expect(jit_phase_cpu_active, false)) {
			jit_phase_record_uncached((uint32_t)pc(), opcode, (uint32_t)execute_depth);
			jit_phase_uncached_total++;
		}
#if PPC_EXECUTE_DUMP_STATE
		if (dump_state)
			dump_instruction(opcode);
#endif
#if PPC_FLIGHT_RECORDER
		if (is_logging())
			record_step(opcode);
#endif
#ifdef SHEEPSHAVER
		/* #50 EmulOp F-line bridge in the PURE-INTERPRETER engine (Operation NewSheep).
		 * A host-nested Execute68k runs powerpc_cpu::execute(entry) at execute_depth>1,
		 * where (PPC_REENTRANT_JIT==0) the JIT/decode-cache dispatch is skipped and the
		 * arena 68LC040 emulator is interpreted HERE. The JIT codegen bridge
		 * (emit_emulop_fline_bridge at the plan-derived arena site) is therefore
		 * absent on this path,
		 * so the arena's F-line raise for the EXEC_RETURN sentinel 0xfe41 (and any 68k
		 * EMUL_OP) flows into the frame-builder (blrl [EDP+0x808]) and becomes a genuine
		 * 68k F-line exception that never returns to the host. Install the SAME bridge
		 * check here: at the sealed-plan raise stub PC (li r6,0x2c, vector 11), before the
		 * blrl, call the bridge. Returns 1 => handled (0xfe41 sets SPCFLAG_CPU_EXEC_RETURN
		 * which exits this loop at the spcflags check below and unwinds execute() back to
		 * Execute68k; a real EMUL_OP is dispatched + gpr(24) advanced); 0 => genuine FPU
		 * F-line, fall through to interpret the instruction normally.
		 *
		 * DEPTH-1 PARITY (consult, #50): guarded execute_depth > 1 so this NEVER perturbs
		 * the depth-1 do_interpret loop used for NK cold-init — that path is the SAME engine
		 * and must stay byte-identical. The depth-1 main 68k stream gets its bridge from the
		 * JIT codegen hook ONLY WHILE IT RUNS UNDER THE JIT: once the VM shadow publishes,
		 * vector_rfi_dispatch / the compile-new-block seam route depth 1 into THIS loop
		 * (ns_m18_vm_shadow_active_flag != 0 -> goto do_interpret) and the JIT hook is no
		 * longer in the path, so depth 1 was unbridged for the rest of the boot (#1451;
		 * the 0x502fcf08 `fe73` dsLineFErr bomb).  NS_M18_INTERP_EMULOP_DEPTH1
		 * (default-ON since #1883, `=0` opts out; see ns_m18_interp_emulop_admit) admits depth 1 here in exactly
		 * that post-publish window, and (#2336) whenever the JIT is disabled, because then
		 * no JIT hook bridges depth 1 either.  Pre-publish depth 1 under the JIT is still
		 * never bridged here, so the NK cold-init path keeps its parity. The bridge's
		 * own range-check (try_fline_emulop_bridge: opc must be a SheepShaver sentinel/EMUL_OP)
		 * filters which opcodes it acts on — the PC==raise-stub check just localizes the call.
		 * HEAVY-only (ns_m18_natmem_emu_base != 0); opt-out NS_M18_NO_EMULOP_BRIDGE;
		 * paravirtual byte-identical (gate is 0 there). Mirrors the JIT hook ppc-jit.cpp. */
		/* Cost note: the only pre-publish difference from the original predicate is
		 * that, INSIDE the 0x100-byte arena window at depth 1, the cached gate int and
		 * the raise-PC compare are now consulted so pre-publish depth-1 arrivals can be
		 * counted; nothing is dispatched there and no guest state is touched. */
		if (__builtin_expect(ns_m18_natmem_emu_base != 0 &&
		                     pc() >= 0x6806d700u && pc() < 0x6806d800u, 0) &&
		    ns_m18_interp_emulop_bridge_enabled() &&
		    pc() == s_interp_emulop_raise_pc) {
			/* #2336: the pre-publish exclusion assumes the JIT codegen hook bridges depth 1.
			 * With NS_USE_JIT=0 there is no JIT hook at all, so a VM-off boot (which never
			 * publishes) left depth-1 EmulOps unbridged from the first one: our own CHECKLOAD
			 * trampoline word fe73 at 0x502fcf08 raised a genuine F-line -> DSErrCode 000a ->
			 * the 0x500047ae SysError dead-spin about 10 s in, on every VM-off arm.  Plain
			 * terms: with the JIT switched off, nothing handled SheepShaver's own patch
			 * opcodes, so the interpreter-only mode could never boot.  The rule is the same
			 * one #1451 states: bridge depth 1 here whenever the JIT hook is NOT in the path.
			 * With the JIT on and no shadow, this is byte-identical to before. */
			if (execute_depth == 1 && ns_m18_vm_shadow_active_flag == 0 && jit_runtime_enabled()) {
				s_interp_emulop_depth1_pre++;   /* pre-publish depth 1 under the JIT: the JIT hook bridges it */
			} else if (ns_m18_interp_emulop_admit((int)execute_depth, (uint32_t)gpr(24))) {
				const int handled = ns_m18_emulop_fline_bridge();
				if (handled) {
					if (execute_depth == 1) s_interp_emulop_depth1_measure.hit();
					/* Handled. For 0xfe41 the EXEC_RETURN spcflag is now set; for an EMUL_OP
					 * gpr(24) was advanced to the resume 68k PC. Resume the arena dispatch at
					 * its sealed-plan loop-top so the next 68k instruction runs, exactly as the
					 * JIT epilogue does. The
					 * spcflags check below catches EXEC_RETURN first and exits the loop. */
					pc() = s_interp_emulop_loop_top_pc;
					if (__builtin_expect(spcflags_needs_check(), 0) && !check_spcflags())
						goto return_site;
					continue;
				}
				/* Not handled: genuine F-line (outside the EMUL_OP/sentinel range), fall
				 * through to interpret the raise stub normally, as before. */
				if (execute_depth == 1) s_interp_emulop_depth1_unhandled++;
			}
		}
		/* NS_M18_COLDINIT_KDP_TRACE (default-OFF): gate parsed once; gate-OFF
		 * cost = one predicted-not-taken branch. Spec
		 * docs/archive/2026-06/newsheep-dr68k/2026-06-17-m1-live-kdp-task0.md §7. */
		if (__builtin_expect(ns_cikdp_enabled(), 0))
			cikdp_trace_check(pc());
#endif
#ifdef __MINGW32__
		assert(ii->execute.default_call_conv_ptr() != 0);
#else
		assert(ii->execute.ptr() != 0);
#endif
		/* Postpublication DR-arena execution lives in this uncached loop rather
		 * than the decode-cache loop that originally owned TraceDB.  Observe the
		 * same about-to-execute instruction here so a capture cannot silently end
		 * at VM publication.  The armer is eager above; gate-off is one cached,
		 * predicted-not-taken branch and performs no guest read or write. */
		if (__builtin_expect(s_stdb_state == 1, false))
			store_tracedb_observe(regs_ptr(), (uint32)pc(), opcode);
		// The observed quit stores reached this or the existing cached exact
		// seam, not necessarily native entry. Capture pre-execution registers
		// without forcing interpretation or changing the instruction's outcome.
		if (__builtin_expect(wp4_ext_trial::active, false))
			wp4_ext_trial::instruction(regs_ptr(), pc(), execute_depth,
				ns_s1_fetch_phys_low(pc(), regs().msr) ? "phys-interp" : "interp", opcode);
		ns_runtime_pc_observe(regs_ptr(), (uint32)pc(), RPC_UNCACHED);
		if (__builtin_expect(ns_copy_call_observer_on, false)) ns_copy_call_observe(regs_ptr(),pc(),opcode,1);
		/* #1937/#1959 NS_FP_TBSTORE_WATCH: lane tag + T2 on the about-to-execute instruction
		 * (see ns_fptb_interp_observe).  Kept outside the exact selection pairing below. */
		if (__builtin_expect(ns_fptb_hook_t2 != 0, 0))
			ns_fptb_interp_observe(regs_ptr(), (uint32)pc());
		const uint32_t ijit_owner_prior_pc=(uint32_t)pc();
		const bool ijit_owner_raw=ns_m18_ijit_owner_armed() &&
			s_ijit_owner_runtime.force_exact(ijit_owner_prior_pc,1);
		if (ijit_owner_raw) ns_m18_ijit_owner_pre(regs_ptr(),ijit_owner_prior_pc,opcode);
#ifdef SHEEPSHAVER
        if (__builtin_expect(ns_process_census_fault_diag_active, 0))
            ns_process_census_diag_instruction(ijit_owner_prior_pc, opcode, execute_depth, false);
#endif
		if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_instruction(regs_ptr(),pc(),opcode,2);
		wp4_dec_frame::ns_wp4_dec_boundary(regs_ptr(),pc());
        // Exact handler pairing: no observer sits between these pre/post calls
        // and execute. A nonlocal exit leaves PENDING, never an invented return.
		const uint64_t program_token=wp4_program_witness::ns_wp4_program_before(regs_ptr(),(uint32_t)pc(),opcode,false);
#ifdef SHEEPSHAVER
		/* PPC-LE: data-memory instructions fetched in LE run through the LE model
		 * (munged EA, alignment interrupt); everything else is byte-order neutral
		 * and runs its decoded handler.  ns_ppc_le_fetch_pc admits exactly this
		 * instruction to the stray-access check, and is cleared right after. */
		if (__builtin_expect(le_insn, 0)) {
			ns_ppc_le_fetch_note((uint32)pc(), (uint32)regs().msr, opcode);
			ns_ppc_le_fetch_pc = (uint32)pc();
			if (!execute_le_memory(opcode, ii->mnemo))
				ii->execute(this, opcode);
			ns_ppc_le_fetch_pc = 1u;
		} else
#endif
		ii->execute(this, opcode);
        wp4_program_witness::ns_wp4_program_after(program_token,regs_ptr(),false);
#ifdef SHEEPSHAVER
        if (__builtin_expect(ns_process_census_fault_diag_active, 0))
            ns_process_census_diag_instruction(ijit_owner_prior_pc, opcode, execute_depth, true);
#endif
		/* #1951 NS_ICOUNT_EXACT: counted at the handler call, not at the loop top where the
		 * work unit is -- the loop top also runs for an ISI at fetch and for the EmulOp
		 * bridge's `continue`, neither of which executes an instruction.  After, not before,
		 * the selection receipt: nothing may sit between its pre/post calls and execute. */
		if (ns_icount_armed())
			ns_icount_add(NS_VIRT_TICK_LANE_INTERP, 1);
		if (ijit_owner_raw) ns_m18_ijit_owner_post(regs_ptr(),ijit_owner_prior_pc,(uint32_t)pc());
#if PPC_EXECUTE_DUMP_STATE
		if (dump_state)
			dump_registers();
#endif
		if (__builtin_expect(spcflags_needs_check(), 0) && !check_spcflags())
			goto return_site;
#ifdef SHEEPSHAVER
		/* #1621 S1a: IR=0 low code was diverted here only because no cache may
		 * hold it; rejoin the cached dispatcher (which re-applies every route
		 * check) once the PC leaves that state. */
		/* #2336: the raise-stub slot diverted from the cached lane (JIT off).  Rejoin
		 * the cached dispatcher as soon as the PC leaves that 16-byte slot. */
		if (__builtin_expect(emulop_stub_interp, 0) &&
		    (((uint32)pc() ^ s_interp_emulop_raise_pc) & ~0xfu) != 0) {
			emulop_stub_interp = false;
			goto vector_rfi_dispatch;
		}
		/* #1621 S3: the same flag also carries XLATE's per-PC divert (an ITLB fault or an
		 * unserved frame at a decode-cache site).  That divert is about ONE fetch, so the
		 * loop rejoins after this instruction and the cached dispatcher re-translates the
		 * next PC; staying here while IR=1 was PR1's uncached lane (~18.6 M insn/s). */
		/* PPC-LE: stay here while MSR[LE]=1 (an LE divert also set the flag); a pending
		 * S1 flush only discards cached blocks, which LE code never uses, so it waits. */
		if (__builtin_expect(s1_phys_interp, 0) &&
		    (regs().msr & 1u) == 0 &&
		    (!ns_s1_fetch_phys_low((uint32)pc(), (uint32)regs().msr) ||
		     __builtin_expect(ns_s1_cache_flush_pending != 0, 0))) {
			s1_phys_interp = false;
			goto vector_rfi_dispatch;
		}
#endif
	}
  return_site:
	// Tell upper level we invalidated cache?
	if (invalidated_cache)
		spcflags().set(SPCFLAG_JIT_EXEC_RETURN);
#ifdef SHEEPSHAVER
	if (fl_hle_scope_saved)
		ns_fl_hle_scope_resume(fl_hle_scope_saved);
	if (xl_hle_scope_saved)
		ns_xlate_hle_scope_resume(xl_hle_scope_saved);
#endif
	if (__builtin_expect(ns_loader_read_on, false)) ns_loader_read_invalidate("execute-scope-exit",(uint32_t)pc());
	--execute_depth;
	/* #2975: the one place depth returns to 1.  A terminal unwind parked by a deeper
	 * check_spcflags is presented again here, so the outermost loop's next poll unwinds.
	 * Every execute() return passes this decrement (all exits goto return_site).  Only at
	 * depth 1: re-raising at 3 -> 2 would just be parked again.  Not established: that the
	 * caller between here and the next depth-1 poll (the rest of the EmulOp) is short. */
	if (__builtin_expect(s_terminal_unwind_parked, 0) && execute_depth == 1) {
		s_terminal_unwind_parked = false;
		++s_terminal_unwind_reraised_n;
		spcflags().set(SPCFLAG_CPU_TERMINAL_UNWIND);
	}
#ifdef SHEEPSHAVER
	/* The caller may still be restoring PC/LR/CTR/SP. Queue only the ordinary
	 * TRIGGER. Actual delivery stays in the existing poll, after restoration,
	 * and a parked terminal unwind posted above still wins.
	 * This covers every 2 -> 1 return with a source pending, including callers
	 * outside the legacy nested-return hooks in sheepshaver_glue.cpp. It posts
	 * one TRIGGER per return. With EE=0 the poll defers it, which can add HandleInterrupt
	 * passes, not extra deliveries (by reading, not counted; installed host work
	 * stayed within run-to-run spread, #3116). */
	if (execute_depth == 1 &&
	    MachineProfileIsNewWorld() && (ExcAsyncPending() || tau_async_pending())) {
		trigger_interrupt();
		ns_wp3_line_witness::line_post("depth-trigger", execute_depth);
	}
	if (__builtin_expect(ns_vm_sleep_is_requested(), 0) && execute_depth == 1) {
		trigger_interrupt();
	}
	if (__builtin_expect(ns_wp3_line_witness::enabled, false) && execute_depth == 1 &&
	    MachineProfileIsNewWorld())
		ns_wp3_line_witness::depth_return(legacy_irq_return_hook, ExcAsyncPending());
#endif
	if (__builtin_expect(s_exec_depth_receipt > 0, 0) && execute_depth == 1 && s_xd_nested_since_ns) {
		s_xd_nested_ns += ns_xd_now_ns() - s_xd_nested_since_ns;
		s_xd_nested_since_ns = 0;
	}
}

void powerpc_cpu::execute()
{
	execute(pc());
}

void powerpc_cpu::init_decode_cache()
{
#if PPC_DECODE_CACHE
	decode_cache = (block_info::decode_info *)vm_acquire(DECODE_CACHE_SIZE);
	if (decode_cache == VM_MAP_FAILED) {
		fprintf(stderr, "powerpc_cpu: Could not allocate decode cache\n");
		abort();
	}

	D(bug("powerpc_cpu: Allocated decode cache: %d KB at %p\n", DECODE_CACHE_SIZE / 1024, decode_cache));
	decode_cache_p = decode_cache;
	decode_cache_end_p = decode_cache + DECODE_CACHE_MAX_ENTRIES;
#ifdef SHEEPSHAVER
	/* #3008 NS_DECODE_CACHE_STALE_CENSUS: read once, before any block is decoded.  The
	 * report is registered whatever the switch says, so a census that counted while off
	 * would print (armed=0) instead of hiding it. */
	{
		static bool dcs_report_registered = false;
		const char *e = getenv("NS_DECODE_CACHE_STALE_CENSUS");
		s_dcs_on = e && strcmp(e, "1") == 0;
		if (!dcs_report_registered) {
			dcs_report_registered = true;
			atexit(ns_dcs_report);
		}
		if (s_dcs_on)
			fprintf(stderr, "[DCACHE-STALE-CENSUS] ARMED (read-only; every decode-cache block "
			        "entry re-reads its words; timing invalid)\n");
	}
#endif
#if FLIGHT_RECORDER
	// Leave enough room to last call to record_step()
	decode_cache_end_p -= 2;
#endif
#if PPC_EXECUTE_DUMP_STATE
	// Leave enough room to last calls to dump state functions
	decode_cache_end_p -= 2;
#endif
#endif
}

void powerpc_cpu::kill_decode_cache()
{
#if PPC_DECODE_CACHE
	vm_release(decode_cache, DECODE_CACHE_SIZE);
#endif
}

void powerpc_cpu::invalidate_cache()
{
	D(bug("Invalidate all cache blocks\n"));
#if PPC_DECODE_CACHE || PPC_ENABLE_JIT
	my_block_cache.clear();
	my_block_cache.initialize();
	spcflags().set(SPCFLAG_JIT_EXEC_RETURN);
#endif
#if PPC_ENABLE_JIT
	codegen.invalidate_cache();
#endif
#if PPC_DECODE_CACHE
	decode_cache_p = decode_cache;
#endif
}

void powerpc_block_info::invalidate()
{
#if PPC_DECODE_CACHE
	// Don't do anything if this is a predecoded block
	if (di)
		return;
#endif
#if DYNGEN_DIRECT_BLOCK_CHAINING
	for (int i = 0; i < MAX_TARGETS; i++) {
		link_info * const tli = &li[i];
		uint32 tpc = tli->jmp_pc;
		// For any jump within page boundaries, reset the jump address
		// to the target block resolver (trampoline)
		if (tpc != INVALID_PC && ((tpc ^ pc) >> 12) == 0)
			dg_set_jmp_target(tli->jmp_addr, tli->jmp_resolve_addr);
	}
#endif
}

void powerpc_cpu::invalidate_cache_range(uintptr start, uintptr end)
{
	invalidate_cache_range(start, end, 0, 0);
}

void powerpc_cpu::invalidate_cache_range(uintptr start, uintptr end,
	uint32 source_pc, uint32 source_kind)
{
	const uintptr requested_start = start;
	const uintptr requested_end = end;
	D(bug("Invalidate cache block [%08x - %08x]\n", start, end));
	/* #1208 Task-0 companion to NS_M18_RANGE_WATCH above: report any invalidation
	 * whose requested range overlaps the watched range, BEFORE the JIT eviction
	 * below runs, so a watched-range write followed (or NOT followed) by an
	 * invalidation call is visible in one log stream without cross-referencing a
	 * second instrument. source_kind: 0=unspecified/legacy caller, 1=isync commit,
	 * 2=discontiguous icbi (see execute_icbi/execute_isync above). */
	{
		static int  rwi_state = -1; // -1 unparsed, 0 off, 1 on
		static uint32 rwi_lo = 0, rwi_hi = 0;
		if (rwi_state < 0) {
			const char *e = getenv("NS_M18_RANGE_WATCH");
			rwi_state = 0;
			if (e && *e) {
				char buf[64]; strncpy(buf, e, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
				char *colon = strchr(buf, ':');
				uint32 addr = (uint32)strtoul(buf, NULL, 16) & ~3u;
				uint32 len = colon ? (uint32)strtoul(colon + 1, NULL, 16) : 0x1000;
				if (len == 0 || len > 0x1000) len = 0x1000;
				rwi_lo = addr; rwi_hi = addr + ((len + 3) & ~3u);
				rwi_state = 1;
			}
		}
		if (rwi_state == 1 && (uint32)requested_start < rwi_hi && (uint32)requested_end > rwi_lo) {
			fprintf(stderr,
			        "[RANGE-WATCH-INVAL] requested=[%08x,%08x) source_pc=%08x source_kind=%u\n",
			        (uint32)requested_start, (uint32)requested_end, source_pc, source_kind);
			fflush(stderr);
		}
	}
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ns_jit_invalidation_profile_record(start, end);
#endif
#if PPC_DECODE_CACHE || PPC_ENABLE_JIT
#if DYNGEN_DIRECT_BLOCK_CHAINING
	if (use_jit) {
		// Invalidate on page boundaries
		start &= -4096;
		end = (end + 4095) & -4096;
		D(bug("    at page boundaries [%08x - %08x]\n", start, end));
	}
#endif
	spcflags().set(SPCFLAG_JIT_EXEC_RETURN);
	{
		const uint32 visits = my_block_cache.clear_range(start, end);
#ifdef SHEEPSHAVER
		if (__builtin_expect(s_dcs_on, 0))   /* #3008 census, default off */
			ns_dcs_note_range((uint32)start, (uint32)end, source_kind, visits);
#else
		(void)visits;
#endif
	}
#endif
#ifdef SHEEPSHAVER
	/* #1621 S3 review gap 4 (B-prime, #2847): icbi across aliases.  WHY (technical): the decode
	 * cache and the JIT are keyed by EA, but a real icache is physically tagged.  Under XLATE
	 * one frame can sit under several EAs (blue logical, the NK's physical view, the arena's
	 * 0x68000000 BAT alias of 0x00f00000), so an icbi naming one of them must also drop code
	 * cached under the others.  clear_range above removes only the named EA range.  So every
	 * guest icbi/isync invalidation while armed also clears the decode cache and the JIT at the
	 * same code's other names (its physical frame and the arena alias; ppc-execute.cpp
	 * ns_xlate_icbi_cross_alias lists them and their limit).  Plain terms: when the Mac says "I
	 * changed code here", forget cached copies of that code under every name.  No PA index:
	 * correctness rests on naming the aliases a VM-off map can have.  source_kind 0 (host callers that
	 * already name the range they wrote) is unchanged. */
	if (__builtin_expect(ns_xlate_armed != 0, 0) && source_kind != 0) {
		uint32 alias_pages[64];
		const unsigned na = ns_xlate_icbi_cross_alias((uint32)requested_start,
		                                              (uint64_t)requested_end,
		                                              (uint32)regs().msr, alias_pages, 64);
		for (unsigned k = 0; k < na; ++k) {
			const uint32 visits = my_block_cache.clear_range(alias_pages[k],
			                                                 (uintptr)alias_pages[k] + 4096u);
			if (__builtin_expect(s_dcs_on, 0))   /* #3008 census, default off */
				ns_dcs_note_range(alias_pages[k], alias_pages[k] + 4096, source_kind, visits);
		}
		if (na >= 64 || (ns_xlate_dcache_flush_pending & 4u) != 0) {
			/* Alias overflow or >1 MiB icbi: clear all active blocks immediately (safe under
			 * lazy allocator, covers nested execute() too) and schedule full cache reset.
			 * Subtract 3 so block_cache::clear_range's `(end - first + 3) >> 2` never wraps. */
			my_block_cache.clear_range(0, ~(uintptr)0 - 3);
			ns_xlate_dcache_flush_pending |= 4u;
		}
	}
#endif
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	/* Evict aarch64 JIT blocks whose translated source span overlaps the range.
	 * Mac OS signals code modification via icbi/isync (the interpreter's
	 * execute_icbi/execute_isync funnel here); without this, blocks compiled
	 * from pre-write memory would keep executing stale translations forever.
	 * Relevant when guest code is written at runtime (extension loading,
	 * relocated stubs, self-modifying application code). */
	ppc_jit_invalidation_effect effect = {};
	g_jit_census_inval_src = source_kind != 0 ? 2u : 4u;   /* #2871 census: icbi : host */
	ppc_jit_aarch64_invalidate_range_profiled((uint32_t)start, (uint64_t)end, &effect);
	g_jit_census_inval_src = 0;
	jit_phase_record_invalidation(source_pc, source_kind,
	                              requested_start, requested_end, effect);
#endif
}

#ifdef SHEEPSHAVER
void powerpc_cpu::set_bank_turn_hook(bank_turn_hook_t hook)
{
	s_bank_turn_hook = hook;
}

static bool s_ss_snapshot_preexec_resave = false;

void powerpc_cpu::ss_snapshot_set_preexec_resave(bool active)
{
	s_ss_snapshot_preexec_resave = active;
}

bool powerpc_cpu::ss_snapshot_capture_cpu(SsPpcCpuSnapshot *out) const
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	/* Refuse capture outside the depth-1 park safe point: nested execute()
	 * frames (Execute68k/CallMacOS) carry live host C++ stack state that a
	 * fresh process cannot resume. During pre-exec park-and-resave, execute()
	 * has not yet been entered (depth == 0) and encodes canonical depth 1. */
	if (execute_depth != 1 && !(s_ss_snapshot_preexec_resave && execute_depth == 0))
		return false;
	const uint32 raw_spc = regs().spcflags.get();
	if ((raw_spc & (SPCFLAG_CPU_EXEC_RETURN | SPCFLAG_CPU_TERMINAL_UNWIND)) != 0)
		return false;

	const powerpc_registers &r = regs();
	for (int i = 0; i < 32; ++i) {
		out->gpr[i] = r.gpr[i];
		out->gpr_hi[i] = r.gpr_hi[i];
		out->fpr[i] = r.fpr[i].j;
		out->vr[i][0] = r.vr[i].j[0];
		out->vr[i][1] = r.vr[i].j[1];
	}
	out->fpscr = r.fpscr;
	out->vscr = r.vscr.get();
	out->vrsave = r.vrsave;
	out->cr = r.cr.get();
	out->lr = r.lr;
	out->ctr = r.ctr;
	out->xer = r.xer.get();
	out->pc = r.pc;
	out->msr = r.msr;
	out->sdr1 = r.sdr1;
	for (int i = 0; i < 16; ++i) {
		out->sr[i] = r.sr[i];
		out->high_bat[i] = r.high_bat[i];
	}
	for (int p = 0; p < 4; ++p) {
		out->ibat[p][0] = r.bat[p * 2];
		out->ibat[p][1] = r.bat[p * 2 + 1];
		out->dbat[p][0] = r.bat[8 + p * 2];
		out->dbat[p][1] = r.bat[8 + p * 2 + 1];
	}
	for (int i = 0; i < 4; ++i)
		out->sprg[i] = r.sprg[i];
	out->srr0 = r.srr0;
	out->srr1 = r.srr1;
	out->dsisr = r.dsisr;
	out->dar = r.dar;
	out->hid0 = r.hid0;
	out->reserve_valid = r.reserve_valid ? 1u : 0u;
	out->reserve_addr = r.reserve_addr;
	out->execute_depth = (s_ss_snapshot_preexec_resave && execute_depth == 0)
	    ? 1u
	    : (uint32_t)execute_depth;
	out->spcflags = raw_spc & SS_PPC_SPCFLAGS_RESUMABLE_MASK;
	out->exc.wp3_exact_msr_poll_pending = wp3_exact_msr_poll_pending ? 1u : 0u;
	return true;
}

bool powerpc_cpu::ss_snapshot_restore_cpu(const SsPpcCpuSnapshot *in)
{
	if (!in || !ss_snapshot_cpu_validate(in))
		return false;
	/* Permit restore either before execute() starts (depth 0 in a fresh
	 * process) or while parked at the depth-1 safe point; never mid-nested
	 * C++ callback (depth > 1). */
	if (execute_depth > 1)
		return false;

	powerpc_registers &r = regs();
	for (int i = 0; i < 32; ++i) {
		r.gpr[i] = in->gpr[i];
		r.gpr_hi[i] = in->gpr_hi[i];
		r.fpr[i].j = in->fpr[i];
		r.vr[i].j[0] = in->vr[i][0];
		r.vr[i].j[1] = in->vr[i][1];
	}
	r.fpscr = in->fpscr;
	r.vscr.set(in->vscr);
	r.vrsave = in->vrsave;
	/* #49 Host RAS ring is non-architectural JIT scratch holding host_x30
	 * return pointers; clear it on snapshot restore alongside the JIT cache. */
	r.ras_top = 0;
	memset(r.ras_ring, 0, sizeof(r.ras_ring));
	r.cr.set(in->cr);
	r.lr = in->lr;
	r.ctr = in->ctr;
	r.xer.set(in->xer);
	r.pc = in->pc;
	r.sdr1 = in->sdr1;
	for (int i = 0; i < 16; ++i) {
		r.sr[i] = in->sr[i];
		r.high_bat[i] = in->high_bat[i];
	}
	for (int p = 0; p < 4; ++p) {
		r.bat[p * 2]      = in->ibat[p][0];
		r.bat[p * 2 + 1]  = in->ibat[p][1];
		r.bat[8 + p * 2]     = in->dbat[p][0];
		r.bat[8 + p * 2 + 1] = in->dbat[p][1];
	}
	for (int i = 0; i < 4; ++i)
		r.sprg[i] = in->sprg[i];
	r.srr0 = in->srr0;
	r.srr1 = in->srr1;
	r.dsisr = in->dsisr;
	r.dar = in->dar;
	r.hid0 = in->hid0;
	r.reserve_valid = in->reserve_valid ? 1u : 0u;
	r.reserve_addr = in->reserve_addr;

	/* Publish MSR and MMU register shadow coherently. */
	set_msr_architectural(in->msr, "ss_snapshot_restore_cpu");
	if (PagedMmuEnabled()) {
		for (uint32_t i = 0; i < 16u; ++i)
			pml_live_notify_sr(i, r.sr[i]);
		for (uint32_t i = 0; i < 16u; ++i)
			pml_live_notify_bat(528u + i, r.bat[i]);
		pml_live_notify_sdr1(r.sdr1);
	}

	/* Discard pre-restore decoded/compiled code before restoring spcflags,
	 * because invalidate_cache() sets SPCFLAG_JIT_EXEC_RETURN. */
	invalidate_cache();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_flush();
#endif
	r.spcflags.init(in->spcflags & SS_PPC_SPCFLAGS_RESUMABLE_MASK);
	wp3_exact_msr_poll_pending = (in->exc.wp3_exact_msr_poll_pending != 0u);
	return true;
}
#endif
