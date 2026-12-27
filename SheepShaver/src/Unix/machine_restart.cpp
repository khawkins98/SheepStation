/*
 *  machine_restart.cpp - S1/HEAVY memory aliases, same-PID restart & snapshot host
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 */

#include "fresh_placement_history.hpp"
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <sys/param.h>
#include <signal.h>
#include <string>
#include <vector>
#include <atomic>
#include <new>
#include <stdexcept>

#include "sysdeps.h"
#include "ofci_claim_epoch_observer.h"
#include "nk_integrity_observer.h"
#include "ns_ram_handoff.h"
#include "ns_ram_producer.h"
#include "vm_shadow_map.h"
#include "ns_jit_flush_latch.h"   /* #2967: deferred JIT flush requests */
#include "main.h"
#include "host_force_quit.h"
#include "ns_term_route.h"
#include "ns_term_dump_drain.h"
#include "version.h"
#include "prefs.h"
#include "prefs_editor.h"
#include "machine_profile.h"
#include "newworld_ram_capacity.h"
#include "pseudo_kernel.h"
#include "paged_mmu_live.h"
#include "vm_page_census.h"
#include "core99_native_aperture.h"
#if EMULATED_PPC
#include "../kpx_cpu/guest_data_mmu_live_platform.h"
#endif
#include "exc_core.h"
#include "ns_bootstate.h"      /* #201-class detector: boot-state differential capture */
#include "ns_exit_dumps.h"
#include "ns_dispatch_observe.h"   /* #2927 WP5 C1: mask arm for MMIO PC attribution */
#include "ns_virt_tick.h" /* #1950 NS_VIRT_TICK=icount: CPU-thread 60 Hz tick */
#include "ns_guest_cap.h" /* #2003 NS_GUEST_CAP: stop at a guest-time point */
#include "ns_virt_events.h" /* #1999/#2000 NS_VIRT_EVENTS=cpu: host events applied on the CPU thread */
#include "ns_lowmem_write_obs.h" /* #1959: NS_LOWMEM_WRITE_OBS aliased low-memory writes */
#include "ns_fp_tbstore_watch.h" /* #1959 step 2: NS_FP_TBSTORE_WATCH timebase-double stores */
#include "ns_detlog.h"   /* #1938 Stage A: NS_DETLOG determinism event log */     /* [DUMP-REGISTRY]: nothing this exit path drops stays silent */
#include "ns_boot_phase.h"     /* #536: gated host-monotonic semantic timeline */
#include <sys/resource.h>
#include "ns_tick_health.h"    /* #1151: is the HOST 60Hz tick actually on time? */
#include "ns_arena_work.h"     /* #1166: guest-work counter live in the ARENA lane */
#include "phase_ledger_state.h"
#include "interrupt_flag_atomics.h"   /* atomic_add/and/or bodies (InterruptFlags) */
#include "cpu_emulation.h"
#include "emul_op.h"
#include "xlowmem.h"
#include "xpram.h"
#include "timer.h"
#include "adb.h"
#include "extfs.h"
#include "disk.h"
#include "ether.h"
#include "video.h"
#include "sys.h"
#include "macos_util.h"
#include "rom_patches.h"
#include "user_strings.h"
#include "vm_alloc.h"
#include "sigsegv.h"
#include "sigregs.h"
#include "rpc.h"
#include "rpc_server.h"
#include "audio.h"
#include "mmio_bus.h"
#include "nvram_bank_checkpoint.h"
#include "nvram_native_wire.h"
#include "trampoline_ofci_shim.h"
#include "dev_scc8530.h"
#include "dev_via6522.h"
#include "dev_cuda.h"
#include "adb_retire_gate.h"   // #2565 hold the next ADB report until the previous one retires
#include "dev_openpic.h"   // Wave-2 W2-3: OpenPIC bus wiring (NS_NW_PIC)
#include "ns_diagnostics_gate.h"
#include "dev_awacs.h"
#include "newworld_machine.h"
#include "openfirmware_ci.h"
#include "dev_ata.h"       // #194 S1: polled-PIO IDE/ATA transport (NS_M18_DEV_ATA)
#include "ns_ata_hb.h"     // #2604: [HB] ATA suffix formatter
#include "dev_atapi.h"     // #367: native PIO ATAPI transport (NS_M18_DEV_ATAPI)
#include "dev_dbdma.h"     // #194: KeyLargo ATA DBDMA channel register surface
#ifdef USE_AARCH64_JIT
#include "cpu/jit/aarch64/ppc-jit.h"
#endif
#include "dev_usb_ohci.h"  // #281/#480: PCI OHCI host controller (NS_M18_DEV_USB)
#include "../include/usb_hid_mouse.h" // #416/#480: OHCI HID mouse
/*
 * Closed-loop USB pointer convergence and button-edge synchronization.
 *
 * The convergence rules are adapted (Tier 3) from Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/devices.c & src/input.c, GPL-2.0-or-later):
 *   - Bounded button-edge queue holding transitions until guest Mouse matches
 *     edge target with <= 1 s stall timeout so clicks cannot deadlock;
 *   - Empirical gain16 scaling, 27 ms poll-visibility wait, 34 ms idle-axis nudge,
 *     and 1 ms step cadence replacing the +-1 px deadband freeze.
 * Rebuilt over SheepStation's UsbHidMouse / OHCI region lock,
 * leaving F5 relative capture, ADB hw_mouse_button_queue, and VNC trace intact.
 */
#include "../include/usb_hid_gamepad.h" // L11a: OHCI HID gamepad on port 2
#include "dev_pci_config.h" // #328: UniNorth PCI config-mechanism stub (NS_M18_PCI_SCAN)
#include "dev_gmac.h"       // #2670: Apple UniNorth GMAC Ethernet (NS_NW_GMAC, default off)
#include "dev_display.h"   // #336: display-owned VBL control BAR + INTA
#include "dev_ati_rage128_probe.h" // #331: ATI-only BAR2 traffic census
#include "ati_r128_raster.h"       // shared 8/16/32 bpp span fill helpers
#include "ati_pm4_host_renderer.h" // #888: optional decoded-PM4 host backend
#include "../disk_repair.h"        // src/ (not src/include/) — quoted include, no -I.. in this build
#include "../guest_ptr_bounds.h"   // #1179: guest_ptr_ok/guest_range_ok floor the RAMBase==0 null gap
#include "ns_diag_guest_span.h"   // #2582: exit diagnostics refuse unreadable guest pointers
#include "adb_stub.h"
#include "virt_clock.h"
#include "vec_unavailable_nk.h"      // #1286: CONFIG-FP lazygates= (resolved gate state)
#include "guest_clock.h"   /* #1981 NS_GUEST_CLOCK=cpu: CPU-time-paced guest clock */
#include "ns_rtc_clock.h"  /* #2016 NS_RTC_CLOCK=host|vm: which clock advances the RTC */
#include "ns_thread_qos.h" /* #1990 NS_THREAD_QOS: per-thread QoS class + [QOS] receipt */
#include "ns_time_mode.h" /* #2036 NS_TIME_MODE presets for the guest-time switches */
#include "ns_cpu_model.h" /* #3599 NS_CPU_MODEL env-only diagnostic G3/G4 PVR override */
#include "event_sched.h"
#include "dev_pmu.h"
#include "vm_sleep.h"
#include "vm_snapshot_runtime.h"
#include "webcam.h"
#include "cpu_pace.h"
#include "classic_watch.h"
#if defined(__linux__) && defined(__aarch64__)
#include <sys/personality.h>
#endif

#define DEBUG 0
#include "debug.h"


#ifdef HAVE_DIRENT_H
#include <dirent.h>
#endif

#ifdef USE_SDL
#include "my_sdl.h"
#include "../SDL/sdl3_managed_controls.h"
#if !SDL_VERSION_ATLEAST(3, 0, 0)
#define SDL_PLATFORM_MACOS      __MACOSX__
#endif
#endif

#ifndef USE_SDL_VIDEO
#include <X11/Xlib.h>
#endif

#if SDL_PLATFORM_MACOS
#include "utils_macosx.h"
#endif

#ifdef ENABLE_GTK
#include <gtk/gtk.h>
#include <gdk/gdk.h>
#if GTK_CHECK_VERSION(3, 14, 0)
#define ENABLE_GTK3
#endif
#if GTK_CHECK_VERSION(3, 22, 0)
#define ENABLE_GTK_3_22
#include "color_scheme.h"
#endif
#endif

#ifdef ENABLE_XF86_DGA
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xxf86dga.h>
#endif

#ifdef ENABLE_MON
#include "mon.h"
#endif


// Enable emulation of unaligned lmw/stmw?
#define EMULATE_UNALIGNED_LOADSTORE_MULTIPLE 1

// Enable Execute68k() safety checks?
#define SAFE_EXEC_68K 0

// Interrupts in EMUL_OP mode?
#define INTERRUPTS_IN_EMUL_OP_MODE 1

// Interrupts in native mode?
#define INTERRUPTS_IN_NATIVE_MODE 1


#include "ns_architecture.h"
#include "inactive_prefs.h"
#include "ns_guest_vm.h"	/* #3451: the one published guest VM policy */
#include "ns_kdp_inforec_alias.h"	/* #2871: ns_coherent_vmon_active gate */
#include "ns_contract_tripwire.h"	/* #2927 WP2: NS_CONTRACT_TRIPWIRE */
#include "ns_wp3_phase.h"
#include "ns_wp3_line_witness.h"
#include "wp4_ext_trial.h"
#include "ns_wp3_bridge.h"
#include "ns_wp3.h"	/* #2927 WP3: resolve default-off experiments before the CPU */
#include "wp4_dec_frame.h"
#include "wp4_program_witness.h"
#include "ns_wp4_program_exc.h"	/* #3117 WP4 step 4: opt-in program-exception causes */
#include "ns_wp3_trap_latch.h"	/* #3116/#3220 WP3: change-driven trap arm */
#include "ns_wp3_rfi_latch.h"	/* #3116/#3220 WP3: opt-in latched real-mode RFI fast path */
#include "nk_kdp_identity.h"	/* NS_NK_KDP_FROM_SDR1 startup refusal */
#include "machine_restart.h"
#include "ati_pm4_runtime.h"
#include "newworld_bus_wiring.h"
#include "unix_lifecycle.h"

extern "C" void SheepResetNewWorldBootLatches(void);
extern "C" void SheepResetDRBootLatches(void);
extern "C" void SheepExcStats(uint64_t out[7]);
extern "C" void SheepExcExtSetPending(int asserted);
extern "C" void SheepExcHostIrqDeassert(void);

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#include <mach/mach.h>
#include <mach/mach_vm.h>

/*
 *  B2 HEAVY/arena step 1 — make the JIT's direct-addressing arena window
 *  (host VA NATMEM|0x68000000) an EXECUTABLE alias of the SAME physical backing
 *  as the DBAT1 target phys 0x00f00000 (host VA NATMEM|0x00f00000, already in
 *  the m18-trampoline lowmem [0,RAM_BASE)).  Today only 0x00f00000 is backed, so
 *  HEAVY SIGSEGVs at ea=0x40006806e904 when the JIT fetches/executes arena code.
 *
 *  Geometry (DBAT1 0x68000000->0x00f00000): arena+off -> phys 0x00f00000+off.
 *  We alias a 1 MiB window arena [0x68000000,0x68100000) -> phys
 *  [0x00f00000,0x01000000), which covers the emulator entry/dispatch the JIT
 *  needs (0x6806e8b0/e8c0/f900 -> 0x00f6xxxx; LA_EmulatorCode 0x68060000 ->
 *  0x00f60000; DispatchTable 0x68080000 -> 0x00f80000).  Stays far below the
 *  forge KDP 0x68ffe000 / forge EDP 0x68fff000 (shmat-backed) and the 24-bit
 *  alias 0xFF000000 — no overlap.
 *
 *  Mechanism (proven by machine/test_arena_alias.cpp): name the EXISTING lowmem
 *  backing with mach_make_memory_entry_64 (NO MAP_MEM_NAMED_CREATE -> the
 *  `offset` arg is an address in this task, so the entry references the live VM
 *  object already mapped at NATMEM|0x00f00000), then mach_vm_map a second
 *  R|X view at NATMEM|0x68000000.  copy=FALSE => true alias (the NK's writes at
 *  phys 0x00f00000 are exactly what the JIT executes via the arena view).
 *  W^X is satisfied by construction: the NK writes through the original R|W
 *  lowmem view, the JIT executes through this R|X view — no per-page toggle.
 */
bool ns_m18_map_arena_alias(void)
{
	const uint32 ARENA_VA    = 0x68000000;   // guest virtual the JIT direct-addresses
	const uint32 PHYS_TARGET = 0x00f00000;   // DBAT1 phys target (backed lowmem)
	const mach_vm_size_t WIN = 0x00100000;   // 1 MiB window (covers entry+dispatch)

	// Factored real creator preserves both views and their original protections.
	int stage = 0, error = 0;
	if (!newsheep::placement::map_arena(Mac2HostAddr(PHYS_TARGET),
	        Mac2HostAddr(ARENA_VA), WIN, &stage, &error)) {
		fprintf(stderr, "[HEAVY-68K] arena alias FAILED: stage=%d kr=%d (%s)\n",
		        stage, error, mach_error_string(error));
		return false;
	}
	mach_vm_address_t dst = (mach_vm_address_t)Mac2HostAddr(ARENA_VA);
	// Report the granted protections (non-executable read-only data alias under allow-jit).
	mach_vm_address_t qa = dst; mach_vm_size_t qsz = 0;
	vm_region_basic_info_data_64_t info;
	mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t obj = MACH_PORT_NULL;
	unsigned cur = 0, max = 0;
	if (mach_vm_region(mach_task_self(), &qa, &qsz, VM_REGION_BASIC_INFO_64,
	                   (vm_region_info_t)&info, &cnt, &obj) == KERN_SUCCESS) {
		cur = info.protection; max = info.max_protection;
	}
	fprintf(stderr, "[HEAVY-68K] arena alias mapped: NATMEM|0x%08x -> phys 0x%08x "
	        "(1MiB, cur=%c%c%c max=%c%c%c) — JIT can now read arena code\n",
	        ARENA_VA, PHYS_TARGET,
	        (cur & VM_PROT_READ)?'r':'-', (cur & VM_PROT_WRITE)?'w':'-', (cur & VM_PROT_EXECUTE)?'x':'-',
	        (max & VM_PROT_READ)?'r':'-', (max & VM_PROT_WRITE)?'w':'-', (max & VM_PROT_EXECUTE)?'x':'-');
	return true;
}

/* ==========================================================================
 *  BAT shadow-arena — make the JIT honor the guest MMU with ZERO codegen change.
 *  Operation NewSheep, design issue #142 (full rationale + technique selection there).
 * ==========================================================================
 *
 *  WHAT THIS DOES
 *  --------------
 *  The aarch64 JIT direct-addresses guest memory as host = NATMEM_OFFSET + EA (a bare
 *  [RMEMBASE, EA] load/store, RMEMBASE = NATMEM loaded once per block). That is correct
 *  ONLY while the guest MMU is identity (V=P). When the NanoKernel programs a non-identity
 *  DBAT — e.g. DBAT1 0x68000000->0x00f00000, or DBAT0 0xffc00000->0x00c00000 — an access
 *  to the EA must read the *physical* (BRPN) bytes, not NATMEM+EA's identity bytes.
 *
 *  Instead of teaching the JIT to translate per access (hot-path cost, ~67 codegen sites),
 *  we make the HOST VM LAYOUT reproduce the BAT program: we alias the host pages under
 *  NATMEM+EA so they ARE the same physical bytes the BAT maps to (NATMEM+pa's backing).
 *  Then the JIT's unchanged [NATMEM+EA] load lands on the BAT-resolved physical content
 *  automatically. The correctness lives in the host page tables, not in emitted code.
 *
 *  WHY THE JIT STAYS UNTOUCHED (the whole thesis)
 *  ---------------------------------------------
 *  No per-access translate, no range-check, no backpatch, no fastmem. `make test-jit`
 *  stays byte-identical because not a single codegen site changes — we only rearrange
 *  which host page backs a guest EA. This is why #142 chose the shadow-arena over
 *  fastmem/softmmu: the measured non-identity set is two coarse, 16KB-clean BATs (see
 *  #142 / nk-faithful-oracle.log), so a one-time host re-alias covers 100% of it at zero
 *  steady-state cost.
 *
 *  WHY IT IS FAITHFUL (not a hack; does not confuse Mac OS)
 *  -------------------------------------------------------
 *  This is bit-identical to what real PowerPC BAT translation does: an EA inside a DBAT
 *  range accesses BRPN + offset. The guest PROGRAMMED the BAT expecting 0x68000000 to
 *  alias 0x00f00000 — and that is exactly, precisely what it gets. The guest never sees
 *  "an arena"; it sees NATMEM+EA holding the physical bytes its own BAT asked for.
 *  copy=FALSE makes the EA view and the PA view ONE backing, so a write via the EA and a
 *  read via the PA are coherent — exactly like hardware, where an EA and its translated
 *  PA are one physical cell. Nothing here is visible to, or surprising for, Mac OS.
 *
 *  COHERENCE INVARIANT (pin this)
 *  ------------------------------
 *  After every DBAT mtspr completes, for EVERY EA: NATMEM+EA reads what the live BAT
 *  program resolves — non-identity DBAT ranges aliased to their BRPN backing, every other
 *  EA identity (untouched). The hook lives at the DBAT mtspr interception
 *  (ppc-execute.cpp, beside pml_live_notify_bat): we re-alias synchronously, same-thread,
 *  BEFORE the next guest access, so a JIT load can never observe a stale window.
 *
 *  TEARDOWN IS DEFERRED (measured, not assumed)
 *  --------------------------------------------
 *  The live boot programs the DBATs ONCE during init (measured: nk-faithful-oracle.log =
 *  141 writes, a contiguous supervisor sequence, no later reprogram) and never invalidates
 *  them, so a restore-identity-on-unmap path is not yet needed. WHEN a reprogram is ever
 *  observed, teardown hooks HERE (this same notify): restore each previously-aliased EA
 *  window to identity before applying the new set — the dba_arena_update teardown-then-
 *  apply idiom (dolphin_bat_arena.cpp). The shadow below already tracks aliased EAs for
 *  exactly that.
 *
 *  SAFETY NET + CANARY (fail-safe-and-loud, never silent corruption)
 *  ----------------------------------------------------------------
 *  The arena only covers COARSE 16KB-clean BATs. Anything it cannot represent — a sub-16KB
 *  window, a non-identity 4KB PTE (Mac OS "Virtual Memory" ON; out-of-supported-config for
 *  DIRECT_ADDRESSING's flat V=P; the boot measured ZERO such PTEs) — must NOT be served
 *  wrong. Two backstops: (1) such an EA is classified non-identity by pml but left
 *  un-aliased, so the block is routed to the INTERPRETER, which consults pml
 *  authoritatively (vm.hpp) — correct, just slower; (2) NS_PML_VERIFY_IDENTITY walks the
 *  live HTAB per IDENTITY access and fires [PML-VERIFY] if any IDENTITY EA is secretly
 *  remapped (ppc-cpu.cpp). Arena covers coarse, interp covers the rest, verify catches a
 *  silent miss -> there is no silent-corruption path.
 *
 *  SCOPE / LIMITS / GATE
 *  ---------------------
 *  - Gate NS_M18_BAT_ARENA: DEFAULT-ON on the paged-MMU/HEAVY path (the faithful MMU
 *    foundation, graduated 2026-06-28); opt-out NS_M18_BAT_ARENA=0. Paravirtual/8.6 never
 *    reaches the caller (PagedMmuEnabled gate) -> that path stays byte-identical.
 *    Generalizes the proven HARDCODED DBAT1 alias (ns_m18_map_arena_alias, live in HEAVY,
 *    de-risked by test_arena_alias.cpp / test_emu_lowmem_alias.cpp) to be driven by the
 *    live DBAT program.
 *  - TWO host-alias mechanisms, by necessity:
 *      * HEAVY startup (ns_m18_map_arena_alias): NAMED_CREATE a fresh RWX backing and
 *        OVERWRITE the PA view while it is still EMPTY (the NK's later relocated-code
 *        writes then land in the shared backing) -> required for the EXECUTABLE arena view.
 *      * HERE, at live mtspr time, the PA content is ALREADY live (the NK is running from
 *        it), so NAMED_CREATE+OVERWRITE-PA would WIPE it. Instead we NAME the EXISTING PA
 *        backing (no NAMED_CREATE: the `offset` arg is a task VA referencing the live VM
 *        object) and map ONLY the EA view onto it, copy=FALSE, R|W (data honoring) —
 *        never touching PA content.
 *  - DBAT1 0x68000000 is OWNED by the HEAVY startup alias (executable R|X view; the 68k
 *    arena emulator runs from it). Re-aliasing it R|W here would drop execute and is
 *    unnecessary -> we SKIP it and log why. The genuinely-missing alias this slice adds is
 *    DBAT0 (0xffc00000->0x00c00000, the high mirror).
 *  - A BAT window's PA range can STRADDLE several host VM regions, because the host
 *    reservation is sparse per-region (no monolithic NATMEM block). Measured: DBAT0's
 *    PA 0x00c00000..0x01000000 is two host objects (3MB ending at 0x00f00000, then 1MB
 *    from 0x00f00000 = DBAT1's backing). ns_m18_bat_arena_alias_region WALKS the window
 *    in host-contiguous sub-ranges and aliases each, so the FULL window is covered with
 *    no clamp and no gap (see that fn's header for the why + mechanics).
 */
/* Alias ONE host-contiguous sub-range [ea_cur, ea_cur+step) of a BAT window onto its PA
 * backing at NATMEM|pa_cur. Names the EXISTING backing (no NAMED_CREATE) and maps the EA
 * view R|W copy=FALSE (true alias; PA content untouched). On success writes *out_step = the
 * sub-range length actually aliased (the host-contiguous run, possibly < `want`). Returns
 * KERN_SUCCESS or the failing kr. */
static kern_return_t ns_m18_bat_arena_alias_sub(int idx, int sub, uint32 ea_cur, uint32 pa_cur,
                                                uint32 want, uint32 *out_step)
{
	memory_object_size_t esz = (memory_object_size_t)want;
	mem_entry_name_port_t ent = MACH_PORT_NULL;
	kern_return_t kr = mach_make_memory_entry_64(
	    mach_task_self(), &esz,
	    (memory_object_offset_t)(uintptr_t)Mac2HostAddr(pa_cur),
	    VM_PROT_READ | VM_PROT_WRITE, &ent, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS || esz == 0) {
		fprintf(stderr, "[BAT-ARENA] DBAT%d sub%d ea=0x%08x pa=0x%08x rem=0x%08x "
		        "name-existing FAILED kr=%d (%s) esz=0x%llx\n",
		        idx, sub, ea_cur, pa_cur, want, kr, mach_error_string(kr),
		        (unsigned long long)esz);
		if (ent != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), ent);
		return (kr == KERN_SUCCESS) ? KERN_FAILURE : kr;
	}
	uint32 step = ((memory_object_size_t)want <= esz) ? want : (uint32)esz;
	mach_vm_address_t dst = (mach_vm_address_t)Mac2HostAddr(ea_cur);
	newsheep::placement::history().before_replacement((void *)dst, step);
	kr = mach_vm_map(mach_task_self(), &dst, step, /*mask=*/0,
	                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, ent, /*offset=*/0, /*copy=*/FALSE,
	                 VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
	                 VM_INHERIT_NONE);
	mach_port_deallocate(mach_task_self(), ent);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "[BAT-ARENA] DBAT%d sub%d ea=0x%08x pa=0x%08x size=0x%08x "
		        "EA-view map FAILED kr=%d (%s)\n",
		        idx, sub, ea_cur, pa_cur, step, kr, mach_error_string(kr));
		return kr;
	}
	// Non-vacuous alias-took proof: the bare host word at NATMEM|ea (what the JIT reads)
	// must now equal NATMEM|pa's word. Read-only, post-map (so ea is backed).
	uint32 wea = *(volatile uint32 *)(uintptr_t)Mac2HostAddr(ea_cur);
	uint32 wpa = *(volatile uint32 *)(uintptr_t)Mac2HostAddr(pa_cur);
	fprintf(stderr, "[BAT-ARENA] DBAT%d sub%d ea=0x%08x pa=0x%08x size=0x%08x aliased kr=0 "
	        "verify [ea]=0x%08x [pa]=0x%08x %s\n",
	        idx, sub, ea_cur, pa_cur, step, wea, wpa, (wea == wpa) ? "MATCH" : "DIFFER");
	*out_step = step;
	return KERN_SUCCESS;
}

/* Alias a full DBAT window [ea, ea+size) -> [pa, pa+size) onto its host backing.
 *
 * WHY THE WALK: a guest BAT maps a CONTIGUOUS EA range to a CONTIGUOUS PA range, but our
 * host reservation is SPARSE — Mac2HostAddr is a pure offset and committed regions are
 * independent mach_vm_maps (there is no single monolithic NATMEM block). So one BAT
 * window's PA range can STRADDLE several host VM regions: DBAT0 (0xffc00000->0x00c00000,
 * 4MB) crosses a host boundary at 0x00f00000 (the 0x00c00000 region ends there; the
 * 0x00f00000 region — DBAT1's PA backing — begins there), so its PA is 3MB + 1MB in two
 * host objects. mach_make_memory_entry_64 names only the contiguous run from a given VA,
 * so we WALK the window: name the contiguous run at NATMEM|pa_cur, alias the matching EA
 * sub-range, advance, repeat until the whole window is covered. Each sub-range is a
 * faithful EA->PA alias; together they reproduce the entire BAT mapping with NO clamp and
 * NO gap — exactly what the guest's BAT specifies, just assembled from the host's pieces. */
static bool ns_m18_bat_arena_alias_region(int idx, uint32 ea, uint32 pa, uint32 size)
{
	uint32 ea_cur = ea, pa_cur = pa, remaining = size;
	int sub = 0; bool any = false;
	while (remaining > 0) {
		uint32 step = 0;
		if (ns_m18_bat_arena_alias_sub(idx, sub, ea_cur, pa_cur, remaining, &step) != KERN_SUCCESS)
			return any;                       // partial coverage already logged per sub-range
		any = true;
		ea_cur += step; pa_cur += step; remaining -= step; sub++;
	}
	if (any)
		fprintf(stderr, "[BAT-ARENA] DBAT%d ea=0x%08x pa=0x%08x size=0x%08x FULLY aliased "
		        "in %d host-contiguous sub-range(s)\n", idx, ea, pa, size, sub);
	return any;
}

// Live BAT-write hook (called beside pml_live_notify_bat). Maintains a DBAT shadow and,
// when a DBAT pair's UPPER (valid-bit) register completes a non-identity mapping, aliases
// the EA window onto its PA backing. DEFAULT-ON on the paged-MMU/HEAVY path; opt-out NS_M18_BAT_ARENA=0.
extern "C" void ns_m18_bat_arena_notify_bat(uint32 spr, uint32 val)
{
	// Native policy translates on the CPU thread. A DBAT is a DATA map and
	// cannot replace same-number physical/IR0 instruction backing. Suppress
	// only this coarse writer; startup arena/EMU owners remain untouched.
	if (newsheep::core99::native_aperture().active()) return;
	/* DEFAULT-ON on the paged-MMU / NK-supervisor (HEAVY/NewWorld) path — the faithful MMU
	 * foundation is now the DEFAULT boot behaviour so every HEAVY boot/test exercises it
	 * (I 2026-06-28, graduated from gated default-OFF after PRs #143/#144: gate-ON proven
	 * same frontier as OFF + cross-config + bare-host AGREE, zero codegen). The CALLER gates
	 * on PagedMmuEnabled() (= NS_M18_PAGED_MMU ∧ NkSupervisorEnabled), so paravirtual/8.6
	 * never reaches here → that path stays byte-identical. Explicit opt-out: NS_M18_BAT_ARENA=0.
	 *
	 * ⚠ SAFETY ASSUMPTION (default-ON): the measured boot programs each DBAT ONCE during NK
	 * MMU init and does not reprogram them, so the no-teardown first slice is correct AT THE
	 * CURRENT FRONTIER (program_max=8). Teardown (restore-identity-on-unmap, #142) becomes
	 * REQUIRED before the boot advances to a phase that REPROGRAMS a DBAT — a stale alias would
	 * then serve wrong bytes. The NS_PML_VERIFY_IDENTITY canary catches an IDENTITY EA that
	 * secretly remaps; pair it with a frontier-advance to re-validate this assumption. */
	{ const char *e = getenv("NS_M18_BAT_ARENA"); if (e && *e && strcmp(e, "0") == 0) return; }
	if (spr < 528 || spr > 543) return;                     // not an IBAT/DBAT SPR
	static uint32 s_bat[16] = { 0 };
	static uint32 s_aliased_ea[4] = { 0 };
	static int    s_n_aliased = 0;
	s_bat[spr - 528] = val;

	if (spr < 536) return;                                  // IBAT — instruction side, not handled
	int  p        = (int)((spr - 536) / 2);                 // DBAT pair 0..3
	bool is_upper = (((spr - 536) % 2) == 0);
	if (!is_upper) return;                                  // wait for the UPPER (valid bit + BEPI)

	uint32 batu = s_bat[8 + 2 * p], batl = s_bat[8 + 2 * p + 1];
	if ((batu & 0x3u) == 0) return;                         // invalid pair
	uint32 size = (((batu >> 2) & 0x7FFu) + 1u) << 17;      // (BL+1) * 128KB
	uint32 ea   = batu & 0xFFFE0000u;                       // BEPI
	uint32 pa   = batl & 0xFFFE0000u;                       // BRPN
	if (ea == pa) return;                                   // identity BAT — nothing to alias

	// DBAT1 0x68000000 is owned by the HEAVY startup arena alias (executable R|X view);
	// re-aliasing it R|W here would drop execute and is unnecessary. The guest can
	// rewrite this same pair hundreds of times during a normal boot; retain the
	// first/power-of-two evidence without turning that into per-write log I/O.
	if (ea == 0x68000000u) {
		static uint64_t s_owned_arena_skips = 0;
		++s_owned_arena_skips;
		if (s_owned_arena_skips == 1 ||
		    (s_owned_arena_skips & (s_owned_arena_skips - 1)) == 0)
			fprintf(stderr, "[BAT-ARENA] DBAT%d ea=0x%08x owned by HEAVY startup arena "
			        "alias (executable R|X) — skip (count=%llu)\n", p, ea,
			        (unsigned long long)s_owned_arena_skips);
		return;
	}
	for (int i = 0; i < s_n_aliased; i++)
		if (s_aliased_ea[i] == ea) return;                  // already aliased this EA window

	// The helper can partially remap before failure, and has no reverse map.
	// An attempted takeover prevents later native activation without guessing
	// which physical owner still backs this address.
	newsheep::core99::native_engine_ownership().note_coarse_alias_attempt();
	if (ns_m18_bat_arena_alias_region(p, ea, pa, size) && s_n_aliased < 4)
		s_aliased_ea[s_n_aliased++] = ea;
}
/*
 *  B2 HEAVY/arena step 4 (W1) — build NATMEM_EMU: the 68k emulator's address base.
 *
 *  Why (recon + retro, docs/archive/2026-07/superpowers/plans/2026-06-19-ss-step4-68k-lowmem-regime.md):
 *  the aarch64 JIT direct-addresses guest memory as host = RMEMBASE + EA with
 *  RMEMBASE = NATMEM_OFFSET loaded once per block. The arena 68LC040 emulator's 68k
 *  low-mem accesses (vectors via VBR=0, globals via direct An) land identity ->
 *  NATMEM | [0..0x3000] = the SAME host region the PPC NanoKernel uses for its
 *  real-mode exception vector page (the 0x0159c3b8 copy -> dest 0). That collision is
 *  the illegal-instruction storm. The fix gives the emulator a SECOND base
 *  (NATMEM_EMU) that MIRRORS NATMEM everywhere EXCEPT the first 0x3000, which is
 *  re-backed by a dedicated 68k-low-mem page; the JIT prologue (W2) selects this base
 *  for arena-emulator blocks (PC in [0x68000000,0x68100000)). NK blocks keep NATMEM,
 *  so the PPC phys-0 vector page and real-mode HW exceptions are untouched.
 *
 *  Mechanism (de-risked by machine/test_emu_lowmem_alias.cpp PASS): there is NO
 *  monolithic NATMEM reservation (Mac2HostAddr is a pure offset); the guest space is
 *  sparse, so we mach_vm_remap(copy=FALSE) each COMMITTED region in the emulator's
 *  reach [0..EMU_SPAN) into NATMEM_EMU at the same guest offset (true alias -> runtime
 *  NK writes to the shared backing are visible via both bases), then OVERLAY
 *  [0..0x3000] of NATMEM_EMU with a fresh named-entry page (the step-1 idiom). Built
 *  AFTER lowmem+KDP/EDP+arena+ROM are all mapped; the emulator runs much later.
 *
 *  EMU base is a distinct high VA (NATMEM_OFFSET + 0x40000000000) well clear of the
 *  guest window [NATMEM_OFFSET, NATMEM_OFFSET+4GiB).
 */
extern "C" {
uint64 ns_m18_natmem_emu_base = 0;   // 0 => not built; read by the JIT (W2)
uint64 ns_m18_natmem_logical_base = 0;
/* Published by the later canonical scalar integration.  V1 owns only the
 * substrate, so this remains false and cannot authorize the packed route. */
volatile uint32 ns_m18_packed_translation_active = 0;
}

/* Build a sparse host alias for Mac OS logical RAM without changing NATMEM's
 * physical identity.  Core99 bank1 starts one MiB above its logical address;
 * the shared alias makes direct logical accesses coherent without exposing
 * the physical NanoKernel hole or high reserve as allocatable RAM. */
bool ns_m18_build_natmem_logical(void)
{
	const NewWorldBootMemoryPlan memory = NewWorldBootMemoryPlanFor(RAMBase, RAMSize);
	if (NewWorldRamProducerProbeRequested() &&
	    !NewWorldRamProducerProbeAllowedFor(RAMBase, RAMSize)) {
			fprintf(stderr, "[RAM-PRODUCER] REFUSED: requires base-zero bounded capacity; legacy flag is 512 MiB only\n");
			return false;
	}
	if (NewWorldRamProducerProbeRequested()) {
        fprintf(stderr, "[RAM-PRODUCER] no logical alias; mandatory stop before first NK instruction; capacity=%08x\n", RAMSize);
        return true;
    }
	if (memory.valid && !memory.legacy_logical_alias_required) {
		/* No nondefault packed-map geometry is invented. The only production
		 * logical-direct consumer is bounded to the existing 256 MiB tuple;
		 * Coherent's architectural translator follows the guest PageMap.
		 * Finalization MUST refuse every unsupported scope/demotion before the
		 * first instruction, so this is not a physical-identity fallback. */
        if (!NewWorldRamLegacyExperimentsOffFor(getenv("NS_M18_NW_128_PMDT_PROFILE"),
                                                getenv("NS_M18_NW_128_ALIAS_PROBE"))) {
            fprintf(stderr, "[RAM] REFUSED: historical 128 MiB experiments conflict with guest-owned PageMap\n");
            return false;
        }
        fprintf(stderr, "[RAM] no legacy logical alias; capacity=%08x exact Coherent scope pending finalization\n", RAMSize);
		return true;
	}
	NewWorldPhysicalGeometry geometry =
		NewWorldPhysicalGeometryFor(RAMBase, RAMSize);
	const char *probe_value = getenv("NS_M18_NW_128_ALIAS_PROBE");
	const bool probe_requested = probe_value && strcmp(probe_value, "1") == 0;
	const bool probe_tuple = RAMBase == 0 && RAMSize == 0x08000000u;
	const bool probe_geometry = !geometry.valid &&
		NewWorldExperimental128AliasProbeGeometryFor(probe_value, RAMBase, RAMSize,
		                                              &geometry);
	if (probe_geometry) {
		fprintf(stderr, "[NW-LOGICAL-PROBE] ARMED: SUSPECTED 128MiB host alias; "
		        "not a supported geometry or measured bank table\n");
	} else if (probe_requested && probe_tuple && geometry.valid) {
		/* A later production admission must not inherit this experiment's
		 * receipt vocabulary: no candidate was constructed on this run. */
		fprintf(stderr, "[NW-LOGICAL-PROBE] CANONICAL-VALID: supported geometry "
		        "selected; candidate NOT constructed and HOST-ALIAS PASS is "
		        "not a probe receipt\n");
	} else if (probe_requested && !probe_tuple) {
		if (!geometry.valid) {
			fprintf(stderr, "[NW-LOGICAL-PROBE] REFUSED: requires RAMBase=00000000 "
			        "RAMSize=08000000; unsupported geometry remains refused\n");
			return false;
		}
		/* Do not let a misplaced probe flag make a normal 256 MiB boot look
		 * like evidence.  The normal supported geometry remains selected. */
		fprintf(stderr, "[NW-LOGICAL-PROBE] NOT-APPLICABLE: requires RAMBase=00000000 "
		        "RAMSize=08000000; using supported geometry\n");
	} else if (!geometry.valid) {
		if (probe_requested)
			fprintf(stderr, "[NW-LOGICAL-PROBE] REFUSED: requires RAMBase=00000000 "
			        "RAMSize=08000000\n");
		return false;
	}
	const uint64 LOGICAL_BASE = NATMEM_OFFSET + 0x20000000000ULL;
	for (uint32 i = 0; i < geometry.bank_count; ++i) {
		const NewWorldPhysicalBank &bank = geometry.banks[i];
		mach_vm_address_t dst = LOGICAL_BASE + bank.logical_start;
		vm_prot_t cur = 0, max = 0;
		kern_return_t kr = mach_vm_remap(mach_task_self(), &dst, bank.size, 0,
			VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
			(mach_vm_address_t)(NATMEM_OFFSET + bank.physical_start), FALSE,
			&cur, &max, VM_INHERIT_NONE);
		if (kr != KERN_SUCCESS || dst != LOGICAL_BASE + bank.logical_start ||
		    !(cur & VM_PROT_READ) || !(cur & VM_PROT_WRITE)) {
			fprintf(stderr, "[NW-LOGICAL] FATAL alias bank%u logical=%08x physical=%08x "
			        "size=%08x kr=%d (%s)\n", i, bank.logical_start,
			        bank.physical_start, bank.size, kr, mach_error_string(kr));
			mach_vm_deallocate(mach_task_self(), LOGICAL_BASE,
				geometry.logical_size);
			return false;
		}
	}

	/* Positive coherence control at both sides of the discontinuity and the
	 * final usable word.  Restore every byte before publishing the view. */
	/* Test both edges of each selected bank rather than retaining 256 MiB
	 * literals.  This only proves host alias coherence for this process; it does
	 * not authenticate the candidate bank topology. */
	const uint32 probes[] = {
		geometry.banks[0].logical_start,
		geometry.banks[0].logical_start + geometry.banks[0].size - 4,
		geometry.banks[1].logical_start,
		geometry.banks[1].logical_start + geometry.banks[1].size - 4,
	};
	for (uint32 i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
		uint32 physical = 0;
		if (!NewWorldLogicalToPhysical(geometry, probes[i], 4, &physical)) {
			mach_vm_deallocate(mach_task_self(), LOGICAL_BASE,
				geometry.logical_size);
			return false;
		}
		volatile uint32 *logical_word = (volatile uint32 *)(uintptr_t)
			(LOGICAL_BASE + probes[i]);
		volatile uint32 *physical_word = (volatile uint32 *)(uintptr_t)
			(NATMEM_OFFSET + physical);
		const uint32 saved = *physical_word;
		const uint32 token = 0x11510000u ^ probes[i];
		*logical_word = token;
		const bool shared = *physical_word == token;
		*physical_word = saved;
		if (!shared || *logical_word != saved) {
			fprintf(stderr, "[NW-LOGICAL] FATAL coherence logical=%08x physical=%08x\n",
			        probes[i], physical);
			mach_vm_deallocate(mach_task_self(), LOGICAL_BASE,
				geometry.logical_size);
			return false;
		}
	}
	ns_m18_natmem_logical_base = LOGICAL_BASE;
	fprintf(stderr, "[NW-LOGICAL] PASS base=%016llx logical=%08x "
	        "banks={%08x+%08x,%08x+%08x} hole=%08x+%08x reserve=%08x+%08x\n",
	        (unsigned long long)LOGICAL_BASE, geometry.logical_size,
	        geometry.banks[0].physical_start, geometry.banks[0].size,
	        geometry.banks[1].physical_start, geometry.banks[1].size,
	        geometry.nk_hole_start, geometry.nk_hole_size,
	        geometry.nk_reserve_start, geometry.nk_reserve_size);
	if (probe_geometry)
		fprintf(stderr, "[NW-LOGICAL-PROBE] HOST-ALIAS PASS: candidate only; "
		        "edge coherence only, hole/reserve UNCHECKED; require guest "
		        "[SYSINFO-PUB] size prefix, bank topology UNMEASURED\n");
	return true;
}
extern "C" {
volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
uint32_t ns_m18_vm_shadow_publication_generation = 0;
volatile uint32_t ns_m18_vm_shadow_jit_flush_pending = 0;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};
}
/* #2927 C4 stage 1: kept for flush-wake/arena-lookup JIT test fixtures. */
extern "C" void SheepJitFlushRequest(void);
extern "C" void ns_m18_vm_shadow_request_jit_flush(void)
{
	/* #2967: the shared request sets the latch AND the wake bit (ns_jit_flush_latch.h). */
	ns_jit_flush_latch_request(&ns_m18_vm_shadow_jit_flush_pending, 1u, NS_JIT_LATCH_VM_SHADOW);
}

extern "C" bool ns_m18_vm_shadow_active_geometry(NsVmShadowActiveGeometry *out)
{
	(void)out;
	return false;
}

extern "C" void ns_s1_fail_stop(const char *why);      /* ppc-execute.cpp (#1621 S1a) */
extern "C" volatile uint32_t ns_s1_requested;          /* ppc-execute.cpp (#1621 S1a) */
#include "guest_xlate.h"                               /* #1621 S3 PR1 (NS_M18_XLATE) */
extern "C" bool ns_m18_vm_shadow_publish(uint32 ea, uint32 pa, uint32 size)
{
	/* #2871 Phase C: Routed Memory's host VM shadow is retired. On Coherent Memory
	 * with RAM at physical zero, PPC_OP_NW_VM_SHADOW_PUBLISH declines before calling
	 * here ([XLATE] VM-SHADOW DECLINED). Any call that reaches this seam fails closed. */
	if (__builtin_expect(ns_xlate_requested != 0, 0)) {
		fprintf(stderr, "[XLATE] INTERLOCK VM-shadow publish attempted ea=%08x pa=%08x size=%08x "
		        "while NS_M18_XLATE is requested\n", ea, pa, size);
		ns_xlate_fail_stop("vm-shadow-publish-while-requested");
	}
	if (__builtin_expect(ns_s1_low_armed != 0 || ns_s1_requested != 0, 0)) {
		fprintf(stderr, "[S1-LOWMEM] INTERLOCK VM-shadow publish attempted ea=%08x pa=%08x size=%08x "
		        "while the alias is armed (S1a is VM-off only)\n", ea, pa, size);
		ns_s1_fail_stop("vm-shadow-publish-while-armed");
	}
	fprintf(stderr, "[NW-VM-SHADOW] RETIRED ea=%08x pa=%08x size=%08x -- "
	        "Routed host VM shadow retired (#2871 Phase C)\n", ea, pa, size);
	return false;
}

// I2 (2026-07-23, #328 input milestone): the two-bases trap at the WRITE level. adb.cpp's
// absolute-mouse block writes MTemp/RawMouse/CrsrNew ($828/$82a/$82c/$82e/$8ce) via
// WriteMacInt16/8 -- the PLAIN NATMEM view -- but the DR/QuickDraw on the HEAVY path reads
// 68k low memory through this EMU-base private page (see ns_m18_build_natmem_emu above),
// so those writes are invisible to the guest: MTemp/RawMouse stay frozen (proven via REACH:
// froze at (15,15) regardless of any injected mouse motion, root-caused in the I1 report).
// Keys/clicks still work because their effects flow through the ADB packet -> PostEvent ->
// the SYSTEM-HEAP event queue, which is HIGH RAM shared between both views -- only LOW
// MEMORY is split. These two helpers let adb.cpp mirror its low-mem cursor writes into the
// EMU view too, in the SAME big-endian guest layout as ns_m18_build_natmem_emu's own
// emu_be32 lambda. No-op when ns_m18_natmem_emu_base==0 (EMU view not built -- i.e. HEAVY
// off), so this has zero effect on the classic/non-HEAVY path.
extern "C" void ns_m18_emu_write16(uint32 off, uint16 v)
{
	if (!ns_m18_natmem_emu_base) return;
	*(volatile uint16 *)(ns_m18_natmem_emu_base + off) = __builtin_bswap16(v);
}

extern "C" void ns_m18_emu_write8(uint32 off, uint8 v)
{
	if (!ns_m18_natmem_emu_base) return;
	*(volatile uint8 *)(ns_m18_natmem_emu_base + off) = v;
}

// #681 cursor-mover probe (defined below, armed in main): forward-declared so the
// arming site can reach it without moving the sampler above its dependencies.

static void ns_m18_emu_lowmem_read_atexit(void);   // #201 EMU-view low-mem reader (below)
extern "C" void ns_dr_boundary_report(void);       // authenticated NK/DR observer report

/*
 *  #1621 S1a -- the static low-memory alias (NS_M18_BLUE_VIEW, default OFF).
 *  Design: docs/newworld-boot/I1621-TRANSLATION-DESIGN.md §3.2 and §6 S1; the
 *  per-access rule, the fail-stop and the interlock are in s1_lowmem_view.h.
 *
 *  WHY (technical).  The NanoKernel builds guest-logical low memory from a bank
 *  table that starts at physical 0x4000, so logical [0, 0x00bfc000) lives on
 *  physical +0x4000 (VERIFIED: T13 PTE decode, the #1151 page-list census, the
 *  QEMU oracle).  We have served it flat on every lane (#1621 BLIND-REMAP).  The
 *  shift is one 16 KiB host page, so NATMEM_EMU's [0, 0x00bfc000) is remapped
 *  (copy=FALSE) onto NATMEM [0x4000, 0x00c00000) and its displaced tail
 *  [0x00bfc000, 0x00c00000) gets a private block; NATMEM_EMU above 0x00c00000
 *  stays the flat mirror.  Every lane then uses NATMEM_EMU for a DR=1 (IR=1)
 *  access below 0x00c00000 and physical NATMEM for DR=0 (IR=0).  NATMEM itself
 *  is untouched: it is the physical view.
 *  WHY HERE.  Built before any guest code, and before this function's own 68k
 *  vector and GDevice seeds (rows 1 and 2 of the #1621 Q5 table), which write
 *  through EMU_BASE and so land on the logical cells by construction; and before
 *  InitAll, whose Mac_memset and XLM_* writes go through the host accessor.
 *  WHY (plain).  Blue's low memory really lives 16 KiB higher than we have been
 *  putting it.  This moves it there for every lane at once, so no two lanes
 *  disagree about where one guest page lives.
 *
 *  Modes: "low" = the alias plus its receipts; "off" = receipts only (the
 *  control arm of a matched pair differs from the treatment by this one value);
 *  unset = nothing.  Any other value is refused, loudly, and nothing is armed.
 *
 *  NOT ESTABLISHED HERE: that the guest's map stays +0x4000 -- the periodic
 *  fail-stop (ppc-execute.cpp ns_s1_periodic) checks that once the NK's page
 *  list exists; that VM is off -- the VM shadow's publish fail-stops while the
 *  alias is armed (ns_m18_vm_shadow_publish).
 */
#include "s1_lowmem_view.h"
extern "C" volatile uint32_t ns_s1_low_armed;          /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_xlate_static_low_end;  /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_s1_receipts;           /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_s1_jit_mode;           /* ppc-jit.cpp: emission gate */
extern "C" void ns_s1_register_report(void);           /* ppc-execute.cpp */
extern "C" void ns_s1_fail_stop(const char *why);      /* ppc-execute.cpp */
extern "C" volatile uint32_t ns_s1_requested;          /* ppc-execute.cpp: "low" requested and admitted */
static const char *s_s1_mode_src = "unset";
static uint64 s_s1_emu_base;                          /* set when admitted; the alias is built at activation */
void ns_m18_seed_emu_lowmem(uint64 EMU_BASE);
/* 0 = unset, 1 = "off" (receipts only), 2 = "low" (alias + receipts), -1 = refused value */
static int ns_s1_requested_mode(void)
{
	const char *e = getenv("NS_M18_BLUE_VIEW");
	if (!e || !*e) return 0;
	s_s1_mode_src = "env NS_M18_BLUE_VIEW";
	if (!strcmp(e, "low")) return 2;
	if (!strcmp(e, "off")) return 1;
	fprintf(stderr, "[S1-LOWMEM] REFUSED value NS_M18_BLUE_VIEW='%s' (accepted: low, off) -- "
	        "nothing armed\n", e);
	return -1;
}
/* The interlock rows, evaluated from this run's configuration.  Each row names a
 * lane that can serve a DR=1/IR=1 access below 0x00c00000, and how it does so
 * once the alias is armed (s1::LaneState).  Sources are named so a reader can
 * check each claim against the code it cites. */
static unsigned ns_s1_interlock_rows(s1::LaneRow *rows, bool coherent)
{
	unsigned n = 0;
	const char *a64 = getenv("NS_GUEST_INSTRUCTION_A64");
	const bool ijit_fetch_forced = a64 && *a64 && strcmp(a64, "0") != 0;
	rows[n++] = { "interp-data", s1::LANE_TRANSLATES, "ppc-execute.cpp ppc_data_shadow_address S1 route (DR-keyed)" };
	rows[n++] = { "interp-fetch", s1::LANE_TRANSLATES, "ppc-cpu.cpp do_interpret raw fetch (IR-keyed)" };
	rows[n++] = { "decode-cache", s1::LANE_TRANSLATES, "IR=1 low blocks filled through the alias; IR=0 low runs uncached" };
	rows[n++] = { "legacy-jit-data", s1::LANE_TRANSLATES, "ppc-jit.cpp emit_shadow_base S1 base swap (armed at translation)" };
	rows[n++] = { "legacy-jit-fetch", s1::LANE_TRANSLATES, "jit_fetch_ptr via the alias; IR=0 low refused; chains into low only from low blocks" };
	rows[n++] = { "arena-emu-base", s1::LANE_TRANSLATES, "NATMEM_EMU's low range IS the alias (this remap)" };
	rows[n++] = { "ijit-data", s1::LANE_TRANSLATES, "ppc-jit.cpp ppc_jit_canonical_scalar_realm S1 verdict" };
	rows[n++] = { "ijit-fetch", ijit_fetch_forced ? s1::LANE_BLOCKS : s1::LANE_NOT_RUNNING,
	              ijit_fetch_forced ? "NS_GUEST_INSTRUCTION_A64 forces it on VM off, and its soft-miss serves RAM as identity"
	                                : "entered only after VM-shadow publication, which fail-stops while S1 is armed" };
	rows[n++] = { "isi-fetch-txn", s1::LANE_WALKS, "the guest ISI transaction (guest_isi_live.cpp) walks BAT/SR/HTAB; a miss is an ISI" };
	rows[n++] = { "canonical-data-txn", s1::LANE_WALKS, "CANONICAL_SLOW walks BAT/SR/HTAB; a miss is a DSI" };
	rows[n++] = { "host-accessor", s1::LANE_TRANSLATES, "vm.hpp vm_do_get_real_address_width S1 branch (ReadMacInt/WriteMacInt/Mac2HostAddr/vm_memcpy)" };
	rows[n++] = { "host-emu-raw", s1::LANE_TRANSLATES, "raw NATMEM_EMU writers (seeds, ADB mirror, memsize rebase) land on the alias" };
	rows[n++] = { "host-phys", s1::LANE_PHYSICAL, "vm_phys_*, ns_m18_lowmem_alias source, the OpenPIC 0x3f00 level poke's physical copy" };
	rows[n++] = { "vm-shadow", s1::LANE_NOT_RUNNING, "ns_m18_vm_shadow_publish fail-stops while S1 is armed" };
	rows[n++] = { "edp-redirect", s1::LANE_DISJOINT, "forge EDP page 0x68fff000" };
	rows[n++] = { "lowmem-coherent", coherent ? s1::LANE_TRANSLATES : s1::LANE_BLOCKS,
	              "unconditional share: the EMU low page is replaced by the alias" };
	return n;
}
extern "C" void NSSetFatalExitCode(int code);

static bool ns_s1_restore_flat_mirror(uint64 EMU_BASE)
{
	mach_vm_address_t dst = (mach_vm_address_t)EMU_BASE;
	vm_prot_t cur = 0, max = 0;
	const kern_return_t kr = mach_vm_remap(mach_task_self(), &dst, s1::LOW_END, 0,
	                                     VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
	                                     mach_task_self(), (mach_vm_address_t)NATMEM_OFFSET,
	                                     FALSE, &cur, &max, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS)
		fprintf(stderr, "[S1-LOWMEM] flat remap failed kr=%d (%s)\n", kr, mach_error_string(kr));
	return kr == KERN_SUCCESS;
}

void ns_s1_set_terminal_failure()
{
	/* A host remap failure is terminal, with the existing EX_SOFTWARE status. */
	NSSetFatalExitCode(70);
}

static bool ns_s1_rollback_alias(uint64 EMU_BASE)
{
	if (ns_s1_restore_flat_mirror(EMU_BASE))
		return false;
	/* Activation runs inside the CPU. With an unproven view there is no safe
	 * guest path to resume, and normal Quit would wait on the active CPU. */
	fprintf(stderr, "[S1-LOWMEM] FATAL: could not roll back the low memory alias\n");
	ns_s1_set_terminal_failure();
	QuitEmulatorFatalFault();
	return false;
}

/* Remap NATMEM_EMU's low range onto the alias and prove it before publishing.
 * Recoverable failure leaves the flat mirror in place and refuses to arm. */
bool ns_s1_build_alias(uint64 EMU_BASE)
{
	const mach_vm_address_t nat = (mach_vm_address_t)NATMEM_OFFSET;
	mach_vm_address_t dst = (mach_vm_address_t)EMU_BASE;
	vm_prot_t cur = 0, mx = 0;
	kern_return_t kr = mach_vm_remap(mach_task_self(), &dst, (mach_vm_size_t)s1::SHIFT_END, 0,
	                                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
	                                 nat + s1::SHIFT, FALSE /*copy*/, &cur, &mx, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "[S1-LOWMEM] alias remap FAILED kr=%d (%s)\n", kr, mach_error_string(kr));
		return false;
	}
	/* The displaced tail: private storage seeded with its current flat bytes, so
	 * nothing a host seed already wrote there is lost. */
	uint8 tail_seed[s1::LOW_END - s1::TAIL_LO];
	memcpy(tail_seed, (const void *)(uintptr_t)(nat + s1::TAIL_LO), sizeof tail_seed);
	mach_vm_address_t tail = (mach_vm_address_t)(EMU_BASE + s1::TAIL_LO);
	kr = mach_vm_allocate(mach_task_self(), &tail, sizeof tail_seed, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
	if (kr != KERN_SUCCESS) {
		fprintf(stderr, "[S1-LOWMEM] private tail allocation FAILED kr=%d (%s)\n", kr, mach_error_string(kr));
		return ns_s1_rollback_alias(EMU_BASE);
	}
	memcpy((void *)(uintptr_t)tail, tail_seed, sizeof tail_seed);
	/* Falsifier, in-process, before anything reads the view:
	 *  (1) a byte written through the alias at logical 0x10 is NATMEM physical 0x4010;
	 *  (2) it did NOT land on physical 0x10 (the PPC vector page);
	 *  (3) the last shifted word is NATMEM's last low word;
	 *  (4) the tail is private: a write there reaches neither 0x00bfc010 nor 0x00c00010;
	 *  (5) above LOW_END the view is still the flat mirror. */
	volatile uint32 *a0 = (volatile uint32 *)(EMU_BASE + 0x10);
	volatile uint32 *p4 = (volatile uint32 *)(NATMEM_OFFSET + 0x4010);
	volatile uint32 *p0 = (volatile uint32 *)(NATMEM_OFFSET + 0x10);
	const uint32 save_p4 = *p4, save_p0 = *p0;
	*a0 = 0x53314c4fu;   /* "S1LO" */
	const bool f1 = *p4 == 0x53314c4fu;
	const bool f2 = *p0 == save_p0;
	*p4 = save_p4;
	volatile uint32 *alast = (volatile uint32 *)(EMU_BASE + s1::SHIFT_END - 4);
	volatile uint32 *plast = (volatile uint32 *)(NATMEM_OFFSET + s1::LOW_END - 4);
	const uint32 save_plast = *plast;
	*plast = 0x53314c41u;
	const bool f3 = *alast == 0x53314c41u;
	*plast = save_plast;
	volatile uint32 *at = (volatile uint32 *)(EMU_BASE + s1::TAIL_LO + 0x10);
	volatile uint32 *pt = (volatile uint32 *)(NATMEM_OFFSET + s1::TAIL_LO + 0x10);
	volatile uint32 *pe = (volatile uint32 *)(NATMEM_OFFSET + s1::LOW_END + 0x10);
	const uint32 save_at = *at, save_pt = *pt, save_pe = *pe;
	*at = 0x53315441u;   /* "S1TA" */
	const bool f4 = *pt == save_pt && *pe == save_pe;
	*at = save_at;
	volatile uint32 *ah = (volatile uint32 *)(EMU_BASE + s1::LOW_END + 0x10);
	*pe = 0x53314849u;   /* "S1HI" */
	const bool f5 = *ah == 0x53314849u;
	*pe = save_pe;
	fprintf(stderr, "[S1-LOWMEM] alias built: emu[0,%08x)->natmem[%08x,%08x) copy=FALSE, "
	        "emu[%08x,%08x)=private, emu[%08x,..)=flat mirror; falsifier: alias->phys+0x4000=%d "
	        "vector-page-untouched=%d last-word=%d tail-private=%d above-flat=%d\n",
	        (unsigned)s1::SHIFT_END, (unsigned)s1::SHIFT, (unsigned)s1::LOW_END,
	        (unsigned)s1::TAIL_LO, (unsigned)s1::LOW_END, (unsigned)s1::LOW_END,
	        f1, f2, f3, f4, f5);
	if (f1 && f2 && f3 && f4 && f5)
		return true;
	/* Put the flat mirror back: a half-built alias must never be served. */
	fprintf(stderr, "[S1-LOWMEM] falsifier FAILED -- restoring flat mirror\n");
	return ns_s1_rollback_alias(EMU_BASE);
}
static void ns_s1_arm(uint64 EMU_BASE, bool coherent)
{
	const int mode = ns_s1_requested_mode();
	if (mode <= 0)
		return;
	/* Receipts (both modes).  The report is registered on the running path so an
	 * NS_TERM_DUMP exit cannot discard it (ns_exit_dumps.h). */
	ns_s1_receipts = 1;
	ns_s1_register_report();
	if (mode == 1) {
		fprintf(stderr, "[S1-LOWMEM] OFF source=%s value=off -- receipts only (control arm): "
		        "no alias, every lane unchanged\n", s_s1_mode_src);
		return;
	}
	s1::LaneRow rows[24];
	const unsigned n = ns_s1_interlock_rows(rows, coherent);
	int first_block = -1;
	const bool admits = s1::interlock_admits(rows, n, &first_block);
	fprintf(stderr, "[S1-LOWMEM] INTERLOCK lanes=%u verdict=%s", n, admits ? "ADMIT" : "REFUSE");
	for (unsigned i = 0; i < n; ++i)
		fprintf(stderr, " %s=%s", rows[i].name, s1::lane_state_name(rows[i].state));
	fprintf(stderr, "\n");
	for (unsigned i = 0; i < n; ++i)
		fprintf(stderr, "[S1-LOWMEM] INTERLOCK   lane=%s state=%s source: %s\n", rows[i].name,
		        s1::lane_state_name(rows[i].state), rows[i].why);
	if (!admits) {
		fprintf(stderr, "[S1-LOWMEM] REFUSED source=%s value=low: lane %s would still serve low memory "
		        "flat (%s) -- NOT armed\n", s_s1_mode_src,
		        first_block >= 0 ? rows[first_block].name : "(none listed)",
		        first_block >= 0 ? rows[first_block].why : "empty interlock list");
		return;
	}
	/* ACTIVATION IS DEFERRED to the first HEAVY 68k resume (ns_s1_activate_now).
	 * MEASURED 2026-09-24, #1621 Q4 run C1 (ROM 9.0.1 v02.27 x VM off x 9.2.1 ISO):
	 * the interpreter's first DR=1 access was ea=0020f080 at t=1132 ms with
	 * SDR1=00000000 -- the Trampoline runs with DR on BEFORE any page table exists,
	 * so its DR=1 low accesses are identity (BAT) and physical; an alias armed from
	 * process start would move them 16 KiB off.  The alias is correct only once the
	 * NanoKernel's page list is live and says +0x4000, which the activation checks. */
	s_s1_emu_base = EMU_BASE;
	ns_s1_requested = 1;
	fprintf(stderr, "[S1-LOWMEM] ARMED source=%s value=low range=[0,%08x) shift=+%x tail=[%08x,%08x) "
	        "rule=DR/IR=1->alias DR/IR=0->physical, VM-off only (VM-shadow publish fail-stops); "
	        "activation=PENDING until the first HEAVY 68k resume finds the NK page list at +0x4000\n",
	        s_s1_mode_src, (unsigned)s1::LOW_END, (unsigned)s1::SHIFT, (unsigned)s1::TAIL_LO,
	        (unsigned)s1::LOW_END);
}
/*
 *  #1621 S3 / #2871 Phase C -- NS_M18_XLATE=1 (requested by Coherent Memory on all
 *  NewWorld launches): the startup half of the arming interlock.
 *  Contract: guest_xlate.h; the runtime half (ROM family, PML, apertures) and the lanes
 *  are in ppc-execute.cpp ("#1621 S3 PR1").
 *
 *  WHY (technical).  XLATE translates the interpreter, legacy JIT, ijit (via DR=1 deopt)
 *  and the host HLE accessor inside DR=1 handlers through the guest's live map (design
 *  §6 S3).  Design §3.1: it may arm only if every competing partial translator is off
 *  (the legacy EDP redirect and standalone S1a, which owns the same low-memory alias).
 *  Host code OUTSIDE a handler cannot use the CPU-thread TLB; for low memory it keeps
 *  S1a's verified static view, so XLATE prepares S1a's alias machinery here (host half
 *  only) over the unconditional shared EMU low page.
 *  WHY (plain).  Translating in one lane while another serves flat puts one Mac page in
 *  two places, which is worse than flat.  So refuse unless competing translators are off.
 *
 *  NOT checked here (checked at the first translated access): the ROM family's DSI/ISI
 *  authority and the paged MMU.  With RAM at physical zero, Coherent Memory serves both
 *  VM-off and VM-on guests through the guest's own map; the PPC_OP_NW_VM_SHADOW_PUBLISH caller
 *  (sheepshaver_glue.cpp) declines quietly for base-zero RAM, while
 *  ns_m18_vm_shadow_publish() unconditionally fail-stops if reached while XLATE is
 *  requested.
 */
static const char *ns_xlate_env_refusal(bool coherent)
{
	const char *v = getenv("NS_M18_BLUE_VIEW");
	if (v && *v)
		return "s1a-blue-view-set (S1a and XLATE both own the low-memory alias)";
	v = getenv("NS_M18_EDP_REDIRECT");
	if (v && strcmp(v, "1") == 0)
		return "edp-redirect-requested (#1620 redirect is a competing partial translator)";
	if (!coherent)
		return "lowmem-coherent-off (the S1a alias replaces the shared EMU low page)";
	return NULL;
}
static void ns_xlate_prepare(uint64 EMU_BASE, bool coherent)
{
	const char *v = ns_xlate_env();
	if (!v)
		return;
	ns_xlate_register_report();
	if (strcmp(v, "1") != 0) {
		fprintf(stderr, "[XLATE] REFUSED value NS_M18_XLATE='%s' (accepted: 1) -- nothing armed\n", v);
		return;
	}
	const char *why = ns_xlate_env_refusal(coherent);
	if (why) {
		fprintf(stderr, "[XLATE] REFUSED reason=%s -- NOT armed; every lane unchanged\n", why);
		return;
	}
	/* The host half of S1a: activation (alias build, XLM migration, 68k re-seed, cache
	 * flush) happens at S1a's own seam (first HEAVY 68k resume) or at XLATE's first
	 * shifted low access, whichever comes first, and only after the NK's page list
	 * verifies at +0x4000.  ns_s1_low_armed stays 0 until then. */
	s_s1_emu_base = EMU_BASE;
	ns_s1_requested = 1;
	ns_s1_receipts = 1;
	ns_s1_register_report();
	ns_xlate_requested = 1;
	fprintf(stderr, "[XLATE] REQUESTED source=env NS_M18_XLATE=1 interlock(startup)=ADMIT "
	        "legacy_jit=translates ijit=translates(deopt) nk_split=off edp_redirect=off s1a=off "
	        "lowmem_coherent=on; "
	        "runtime interlock and ARMED at the first MSR[DR]=1/[IR]=1 access; host low memory "
	        "follows the S1a alias once the NK page list verifies\n");
	fflush(stderr);
}

/* Runs on the CPU thread from ns_s1_try_activate (ppc-execute.cpp), which has
 * just verified the NK's low map.  Builds the alias, migrates the host-owned
 * XLM_* block from its flat home to its logical home, re-runs the 68k low-memory
 * seeds through the alias, requests the JIT and decode-cache flushes (so no
 * block translated without the S1 rule survives), then publishes the flag. */
extern "C" volatile uint32_t ns_s1_cache_flush_pending;   /* ppc-execute.cpp */
/* #2967: the S1a flush request.  ns_s1_activate_now runs inside the resume EMUL_OP, i.e.
 * inside generated code, and the latch is consumed only by the dispatcher at execute depth 1,
 * so it goes through the shared request, which also raises SPCFLAG_JIT_FLUSH_REQUEST (kept
 * set until the depth-1 flush).  A function of its own so the NS_TEST_JIT_FLUSH_WAKE fixture
 * drives exactly this request. */
extern "C" void ns_s1_request_jit_flush(void)
{
	ns_jit_flush_latch_request(&ns_s1_cache_flush_pending, 1u, NS_JIT_LATCH_S1A);
}
extern "C" bool ns_s1_activate_now(void)
{
	if (!s_s1_emu_base || ns_s1_low_armed)
		return false;
	/* The XLM block (0x2800..0x28e0) is host-owned emulator state; carry the flat
	 * world's current bytes to the logical home so no host cell changes value at
	 * the switch.  The rest of low memory is NOT migrated: before activation it is
	 * the Trampoline's/NK's physical setup, which the alias already names. */
	uint8 xlm[0xe0];
	memcpy(xlm, (const void *)(uintptr_t)(NATMEM_OFFSET + 0x2800), sizeof xlm);
	if (!ns_s1_build_alias(s_s1_emu_base)) {
		fprintf(stderr, "[S1-LOWMEM] REFUSED at activation: the alias did not build -- NOT active\n");
		s_s1_emu_base = 0;
		return false;
	}
	memcpy((void *)(uintptr_t)(s_s1_emu_base + 0x2800), xlm, sizeof xlm);
	ns_m18_seed_emu_lowmem(s_s1_emu_base);
	ns_s1_jit_mode = 1;
	ns_s1_request_jit_flush();
	__atomic_store_n(&ns_s1_low_armed, 1u, __ATOMIC_RELEASE);
	return true;
}

/* S1 follows the NanoKernel's low-bank mapping. A same-process Restart
 * re-enters firmware with no page table, so its loader and OF accesses
 * must see the original physical mirror until the next alias admission. */
bool ns_s1_reset_boot()
{
	if (!ns_s1_low_armed)
		return true;

	/* Keep the host-owned XLM block in the active view, just as the forward
	 * remap does. Guest low memory stays on its existing physical backing. */
	uint8 xlm[0xe0];
	memcpy(xlm, (const void *)(uintptr_t)(s_s1_emu_base + 0x2800), sizeof xlm);
	if (!ns_s1_restore_flat_mirror(s_s1_emu_base))
		return false;
	memcpy((void *)(uintptr_t)(NATMEM_OFFSET + 0x2800), xlm, sizeof xlm);
	ns_s1_jit_mode = 0;
	ns_s1_cache_flush_pending = 0;
	__atomic_store_n(&ns_s1_low_armed, 0u, __ATOMIC_RELEASE);
	fprintf(stderr, "[S1-LOWMEM] Restart restored flat firmware mirror\n");
	return true;
}

/* The build-time seeds of the 68k low-memory page (W3 vectors, W4 GDevice), as a
 * function so #1621 S1a can re-run them through the alias when it activates:
 * the seeds name 68k LOGICAL cells, which then live 16 KiB higher. */
void ns_m18_seed_emu_lowmem(uint64 EMU_BASE)
{
	// W3: seed the EMU 68k-low-mem page with the producer's OWN 68k vector table
	// (the same values glue's NW-TRAMP path writes to NATMEM low-mem: glue ~3915-3937).
	// The emulator reads its vectors via NATMEM_EMU, so the producer's NATMEM seed is
	// invisible to it; re-establish those values on the EMU page here, ONCE, before the
	// 68k runs. Stored big-endian (guest byte order; the emulator's lwz/lha are BE).
	//
	// #### ⚠ STALE PREMISE, CORRECTED 2026-09-10 (#1277). ####
	// This comment used to continue: "The EMU page is never touched by the PPC vector
	// copy (0x0159c3b8 -> NATMEM phys 0), so this seed is stable (no re-seed-at-seam
	// fight)."  THAT IS FALSE IN THE DEFAULT CONFIGURATION.  NS_M18_LOWMEM_COHERENT is
	// default-ON for NewWorld and SKIPS the private overlay below, so EMU_BASE[0..LOW_WIN)
	// IS NATMEM|0 -- the same host bytes.  The PPC vector copy therefore does touch this
	// page, this seed is NOT stable, and there IS a seam fight.  PR #1267 measured it:
	//   [HEAVY-68K] 68k reset vectors re-seeded ... [0] 7c3143a6->00100000
	// where 7c3143a6 is the AltiVec-unavailable STUB PROLOGUE.  So we clobber the PPC
	// vector page from the HOST here, not only via the guest's 68k Toolbox trap table.
	// Do not reason about "the EMU page" and "phys 0" as distinct while coherent is on.
	// Background and the full graveyard: docs/newworld-boot/LOWMEM-ADDRESSING-GRAVEYARD.md
	// Faithful: producer-owned, ROMBase-derived values (Stop-rule #6).
	auto emu_be32 = [&](uint32 off, uint32 v) {
		*(volatile uint32 *)(EMU_BASE + off) = __builtin_bswap32(v);
	};
	const uint32 reset_pc  = (uint32)ROMBase + 0x2a;     // 68k reset PC  (vec 1 = [4])
	const uint32 reset_ssp = 0x00100000;                 // 68k reset SSP (vec 0 = [0])
	emu_be32(0, reset_ssp);
	emu_be32(4, reset_pc);
	/* B2 step 6a — CLEAN-HALT exception vectors (the diagnostic-harness fix both the
	 * step-6 recon and the approach review flagged). The prior seed pointed vec 2..63 at
	 * an `rte` stub and vec 4/10/11 at ROM stop stubs (ROMBase+0x429cXX) that are NOT
	 * planted in the NS_M18_TRAMPOLINE path (PatchROM_NW_trampoline is bypassed), so an
	 * exception did not halt — it spiraled into the SSP-draining illegal storm whose frame
	 * pushes corrupt the vector table. Instead: plant a 68k `bra.s *` self-loop (0x60FE) on
	 * the EMU page and point ALL of vec 2..63 at it. Any exception now PARKS cleanly (one
	 * frame, then spin) — no SSP drain, no vector-table corruption — and the dispatcher
	 * probe (NS_PROBE_PC=0x6806d7cc:r6,r24) reports the vector# + faulting 68k PC. This is
	 * a DIAGNOSTIC harness for the current phase (any 68k exception now is a bug, i.e. a
	 * missing producer/68k-init contract); once real handlers are needed they replace this.
	 * Opt-out NS_M18_HEAVY_VEC_HALT_OFF reverts to the rte/ROM-stop seed. */
	if (getenv("NS_M18_HEAVY_VEC_HALT_OFF")) {
		const uint32 rte_stub = (uint32)ROMBase + 0x3196;
		for (int vec = 2; vec < 64; vec++) emu_be32(vec * 4, rte_stub);
		emu_be32(0x10, (uint32)ROMBase + 0x429c00);
		emu_be32(0x28, (uint32)ROMBase + 0x429c10);
		emu_be32(0x2C, (uint32)ROMBase + 0x429c20);
		fprintf(stderr, "[HEAVY-68K] NATMEM_EMU 68k vectors: legacy rte/ROM-stop seed (HALT_OFF)\n");
	} else {
		const uint32 HALT_OFF = 0x3ffc;                   // top of the EMU page, clear of vectors/globals/stack
		*(volatile uint16 *)(EMU_BASE + HALT_OFF) = __builtin_bswap16(0x60FE);  // 68k bra.s * (self-loop)
		for (int vec = 2; vec < 64; vec++) emu_be32(vec * 4, HALT_OFF);   // all -> clean-halt stub
		fprintf(stderr, "[HEAVY-68K] NATMEM_EMU 68k vectors: CLEAN-HALT (vec2..63 -> bra.s* @[0x%04x]) "
		        "[0]=%08x(SSP) [4]=%08x(PC); exception# + PC via NS_PROBE_PC=0x6806d7cc:r6,r24\n",
		        HALT_OFF, reset_ssp, reset_pc);
	}

	// W4: pre-seed TheGDevice (0x0A50) in the EMU low-mem page so that the 68k
	// GDevice linked-list search at 0x50065f84 (called before the real GDevice init
	// at 0x500650a2) terminates with "not found" rather than spinning through
	// garbage RAM forever.
	//
	// Root: *(0x0A50)=0 at the stall (MEASURED @twi-trap); the search loads
	// a4=*(0x0A50)=0, dereferences *(0)=SSP=0x00100000, walks real RAM forever.
	// Real init at 0x500650a2 runs later and replaces *(0x0A50) with the actual
	// GDevice handle — so our fake handle stays as the tail sentinel in the chain.
	//
	// Layout in EMU page (68k addresses 0x3FD0-0x3FFB, clear of globals and below HALT_OFF):
	//   0x3FD0: fake GDevice record (24 bytes) — all fields 0 except marked
	//     +0x10 (0x3FE0): next-handle = 0 (end of chain)
	//     +0x14 (0x3FE4): device-key  = 0 (never matches any search key)
	//   0x3FEC: fake GDevice handle = 0x3FD0 (the record address)
	// TheGDevice (0x0A50) = 0x3FEC (the fake handle address in 68k space)
	//
	// When the real GDevice init at 0x500650a2 sees *(0x0A50) != 0, it takes the
	// "add to existing list" branch (0x500650d0) and links the real device in front
	// (stores old 0x0A54 into new device's +0x10, sets 0x0A50/0x0A54 to new handle).
	// Result: chain = real_device -> our_fake_tail, correctly terminated.
	//
	// [POKE-LEDGER s59-gdev-poke: Poke — retire when real video-driver GDevice init
	//  runs before the first search call, i.e., the video driver Open path is wired.]
	//
	// #276 T-18: opt-out NS_M18_NO_GDEVICE_SEED so the "does the real GDevice init at
	// 0x500650a2 now run BEFORE the first 0x50065f84 search (making this seed redundant)?"
	// question can be A/B'd from a single variable. Targeting is disasm-confirmed correct
	// (Phase-2 audit, docs/archive/2026-07/planning/newsheep/2026-07-13-poke-audit-phase2.md
	// §#18); only the redundancy is open. Default keeps the seed ON.
	const char *noGdev = getenv("NS_M18_NO_GDEVICE_SEED");
	if (noGdev && *noGdev && *noGdev != '0') {
		fprintf(stderr, "[HEAVY-68K] TheGDevice pre-seed SKIPPED (NS_M18_NO_GDEVICE_SEED): "
		        "68k GDevice search at 0x50065f84 runs against unseeded *(0x0A50)\n");
	} else {
		const uint32 FAKE_RECORD = 0x3FD0;   // GDevice record in 68k EMU space
		const uint32 FAKE_HANDLE = 0x3FEC;   // GDevice handle in 68k EMU space
		// Clear the fake record (offsets 0x00-0x17, 6 words = 24 bytes)
		for (uint32 off = FAKE_RECORD; off < FAKE_RECORD + 24; off += 4)
			emu_be32(off, 0);
		// +0x10 = next-handle = 0 (end of chain, already zero but explicit)
		// +0x14 = device-key  = 0 (no-match key, already zero but explicit)
		// Write the fake handle: *(0x3FEC) = 0x3FD0 (handle -> record)
		emu_be32(FAKE_HANDLE, FAKE_RECORD);
		// Write TheGDevice into low-mem: *(0x0A50) = FAKE_HANDLE
		// Note: 0x0A54 (TheGWorld) intentionally NOT seeded — leave it zero so the
		// real GDevice init at 0x500650d0 links its GDevice correctly without
		// corrupting the GWorld pointer.
		emu_be32(0x0A50, FAKE_HANDLE);
		fprintf(stderr, "[HEAVY-68K] TheGDevice pre-seeded: *(0x0A50)=0x%04x -> record=0x%04x "
		        "(s59-gdev-poke; retire when video-driver GDevice init is wired)\n",
		        FAKE_HANDLE, FAKE_RECORD);
	}

}

bool ns_m18_build_natmem_emu(void)
{
	const uint64 EMU_BASE  = NATMEM_OFFSET + 0x40000000000ULL;  // distinct high base
	const uint64 EMU_SPAN  = 0x69000000ULL;   // covers 68k RAM/ROM(0x5000xxxx)/arena/forge EDP(0x68fff000)
	const uint64 LOW_WIN   = 0x4000ULL;       // 68k low-mem page (>= the 0x3000 PPC vector extent, page-rounded)

	// 1) Mirror every committed region in [NATMEM|0, NATMEM|EMU_SPAN) into EMU_BASE.
	int mirrored = 0; uint64 bytes = 0;
	mach_vm_address_t addr = (mach_vm_address_t)NATMEM_OFFSET;
	const mach_vm_address_t end = (mach_vm_address_t)(NATMEM_OFFSET + EMU_SPAN);
	while (addr < end) {
		mach_vm_address_t ra = addr; mach_vm_size_t rsz = 0;
		vm_region_basic_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj = MACH_PORT_NULL;
		kern_return_t kr = mach_vm_region(mach_task_self(), &ra, &rsz, VM_REGION_BASIC_INFO_64,
		                                  (vm_region_info_t)&info, &cnt, &obj);
		if (kr != KERN_SUCCESS) break;            // no more regions
		if (ra >= end) break;                     // past our window
		// Clamp the region to our window.
		mach_vm_address_t rstart = ra;
		mach_vm_size_t    rlen   = rsz;
		if (rstart + rlen > end) rlen = end - rstart;
		// Remap (copy=FALSE => share backing) into EMU at the same guest offset.
		mach_vm_address_t dst = EMU_BASE + (rstart - (mach_vm_address_t)NATMEM_OFFSET);
		vm_prot_t cur = 0, mx = 0;
		kr = mach_vm_remap(mach_task_self(), &dst, rlen, 0,
		                   VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
		                   mach_task_self(), rstart, FALSE /*copy*/, &cur, &mx, VM_INHERIT_NONE);
		if (kr != KERN_SUCCESS) {
			fprintf(stderr, "[HEAVY-68K] NATMEM_EMU mirror FAILED at guest 0x%08llx len 0x%llx kr=%d (%s)\n",
			        (unsigned long long)(rstart - NATMEM_OFFSET), (unsigned long long)rlen, kr, mach_error_string(kr));
			return false;
		}
		mirrored++; bytes += rlen;
		addr = ra + rsz;                          // advance past the full region
	}

	// ROM high-shadow mirror: 68k Mac OS ROM code uses addresses 0xFFC00000-0xFFFFFFFF
	// (the 4MB ROM shadow in 32-bit mode) as well as the primary 0x50000000 view.
	// NATMEM_EMU's main mirror loop covers only [0..EMU_SPAN=0x69000000), leaving
	// 0xFFC00000 unmapped. Add the 4MB shadow alias here so the DR can compile/execute
	// 68k ROM code fetched via the high shadow without faulting.
	{
		const mach_vm_address_t rom_src = (mach_vm_address_t)(NATMEM_OFFSET + ROM_BASE);
		const mach_vm_address_t shadow  = EMU_BASE + 0xFFC00000ULL;
		const mach_vm_size_t    shadow_sz = 0x400000ULL;  // 4MB — standard Mac ROM shadow
		mach_vm_address_t dst = shadow;
		vm_prot_t cur = 0, mx = 0;
		kern_return_t kr = mach_vm_remap(mach_task_self(), &dst, shadow_sz, 0,
		                                 VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
		                                 mach_task_self(), rom_src, FALSE /*copy*/, &cur, &mx, VM_INHERIT_NONE);
		if (kr != KERN_SUCCESS) {
			fprintf(stderr, "[HEAVY-68K] NATMEM_EMU ROM shadow (0xFFC00000) remap FAILED kr=%d (%s)\n",
			        kr, mach_error_string(kr));
			// Non-fatal for now: some 68k boots may not reach the shadow.
		} else {
			fprintf(stderr, "[HEAVY-68K] NATMEM_EMU ROM shadow mapped: 0xFFC00000-0xFFFFFFFF -> ROM@0x50000000\n");
		}
	}

	// NATMEM_EMU [0..LOW_WIN) stays the copy=FALSE mirror of NATMEM|0 (shared);
	// XLATE's S1a low-memory alias replaces [0..LOW_END) with the logical view once
	// the NanoKernel's page list verifies.
	const bool coherent = true;

	// In-process falsifier: below-window and above-window must both be SHARED 68k<->PPC.
	volatile uint32 *nat_lo = (volatile uint32 *)(NATMEM_OFFSET + 0x10);
	volatile uint32 *emu_lo = (volatile uint32 *)(EMU_BASE + 0x10);
	volatile uint32 *nat_hi = (volatile uint32 *)(NATMEM_OFFSET + 0x68080000);
	volatile uint32 *emu_hi = (volatile uint32 *)(EMU_BASE + 0x68080000);
	{
		uint32 save_nat_lo = *nat_lo;
		*emu_lo = 0x12345678;                              // write via the 68k/EMU base...
		bool shared_lo = (*nat_lo == 0x12345678u);         // ...visible via the PPC/NATMEM base?
		bool shared_hi = (*nat_hi == *emu_hi);
		*nat_lo = save_nat_lo;                             // restore
		fprintf(stderr, "[HEAVY-68K] NATMEM_EMU built COHERENT: base=0x%llx mirrored=%d "
		        "(0x%llx bytes) falsifier: below-SHARED=%d above-SHARED=%d\n",
		        (unsigned long long)EMU_BASE, mirrored, (unsigned long long)bytes, shared_lo, shared_hi);
		if (!(shared_lo && shared_hi)) {
			fprintf(stderr, "[HEAVY-68K] NATMEM_EMU COHERENT falsifier FAILED — not publishing base\n");
			return false;
		}
	}

	// #1621 S1a (NS_M18_BLUE_VIEW, default off): remap the EMU low range onto the
	// alias BEFORE the seeds below, so they land on the logical cells (Q5 rows 1-2).
	ns_s1_arm(EMU_BASE, coherent);
	/* #2871: choose the system architecture first; a Coherent choice requests XLATE
	 * below (ns_architecture_select). */
	ns_architecture_select();
	/* #1621 S3 PR1 (NS_M18_XLATE=1): same seam, same reasons as S1a's. */
	ns_xlate_prepare(EMU_BASE, coherent);

	if (!ss_snapshot_is_restoring())
		ns_m18_seed_emu_lowmem(EMU_BASE);

	ns_m18_natmem_emu_base = EMU_BASE;   // publish for the JIT (W2)

	// #201: register the diagnosis-only EMU-view low-mem reader (no-op unless
	// NS_M18_EMU_LOWMEM_READ is set). Registered here (inside the guard, after the base
	// is published) so it links only on the HEAVY/Apple path and always has a live base.
	atexit(ns_m18_emu_lowmem_read_atexit);
	/* Authenticated NK/DR boundary census; silent when explicitly disabled. */
	atexit(ns_dr_boundary_report);
	return true;
}

/*
 *  B2 step 5 (W1 top-up) — mirror a region range into NATMEM_EMU that was mapped
 *  AFTER ns_m18_build_natmem_emu() ran. The NW-trampoline forge maps its KernelMemory
 *  (sub-KDP pool, page-descriptor block, the NKHWInfo 'Hnfo' record at 0x68ff4f70)
 *  during boot, after the early InitAll NATMEM_EMU snapshot — so the emulator (running
 *  with RMEMBASE=NATMEM_EMU) faults reading those forge structures. Call this once from
 *  the launch seam (after the forge maps exist, before the 68k reads Hnfo). Idempotent
 *  (VM_FLAGS_OVERWRITE); confined to [lo,hi) so it never disturbs the [0..0x4000] 68k
 *  page overlay. Gated implicitly: no-op unless NATMEM_EMU was built (HEAVY).
 */
extern "C" uint64 ns_m18_natmem_emu_topup(uint32 lo, uint32 hi)
{
	if (!ns_m18_natmem_emu_base) return 0;           // not built (HEAVY off)
	const uint64 EMU_BASE = ns_m18_natmem_emu_base;
	int mirrored = 0; uint64 bytes = 0;
	mach_vm_address_t addr = (mach_vm_address_t)(NATMEM_OFFSET + lo);
	const mach_vm_address_t end = (mach_vm_address_t)(NATMEM_OFFSET + hi);
	while (addr < end) {
		mach_vm_address_t ra = addr; mach_vm_size_t rsz = 0;
		vm_region_basic_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t obj = MACH_PORT_NULL;
		kern_return_t kr = mach_vm_region(mach_task_self(), &ra, &rsz, VM_REGION_BASIC_INFO_64,
		                                  (vm_region_info_t)&info, &cnt, &obj);
		if (kr != KERN_SUCCESS || ra >= end) break;
		mach_vm_address_t rstart = ra; mach_vm_size_t rlen = rsz;
		if (rstart < (mach_vm_address_t)(NATMEM_OFFSET + lo)) {   // region starts before lo: clamp front
			mach_vm_size_t skip = (mach_vm_address_t)(NATMEM_OFFSET + lo) - rstart;
			rstart += skip; rlen -= skip;
		}
		if (rstart + rlen > end) rlen = end - rstart;
		mach_vm_address_t dst = EMU_BASE + (rstart - (mach_vm_address_t)NATMEM_OFFSET);
		vm_prot_t cur = 0, mx = 0;
		kr = mach_vm_remap(mach_task_self(), &dst, rlen, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
		                   mach_task_self(), rstart, FALSE, &cur, &mx, VM_INHERIT_NONE);
		if (kr == KERN_SUCCESS) { mirrored++; bytes += rlen; }
		addr = ra + rsz;
	}
	fprintf(stderr, "[HEAVY-68K] NATMEM_EMU top-up [%08x..%08x): mirrored=%d region(s) (0x%llx bytes)\n",
	        lo, hi, mirrored, (unsigned long long)bytes);
	return bytes;
}

// #201 accl-lowmem-overlay diagnosis (DIAGNOSIS-ONLY, gated NS_M18_EMU_LOWMEM_READ).
// Reads 68k low-mem globals AS THE 68k accl-builder SEES THEM (the NATMEM_EMU overlay
// view, base ns_m18_natmem_emu_base + ea), not the PPC/phys-0 view that NS_M18_PAGED_READ
// reads. Needed because b9a/b9e live in [0..0x3000) which ppc-cpu.cpp routes to
// NATMEM_EMU for the 68k emulator, so a phys-0 reader TRANSLATE-FAILs / sees stale zero.
// Env is a comma-separated list of hex byte offsets (0x optional), each dumped as the
// containing 4-byte word (big-endian, matching the guest's view) plus the single byte.
// atexit-only => captures the value at the #201 park. Reversible: no-op unless the env is
// set AND NATMEM_EMU was built (HEAVY).
static void ns_m18_emu_lowmem_read_atexit(void)
{
	const char *e = getenv("NS_M18_EMU_LOWMEM_READ");
	if (!e || !*e || !strcmp(e, "0")) return;
	if (!ns_m18_natmem_emu_base) {
		fprintf(stderr, "[EMU-LOWMEM] NATMEM_EMU not built (HEAVY off) - nothing to read\n");
		return;
	}
	const uint64 EMU_BASE = ns_m18_natmem_emu_base;
	char buf[256]; strncpy(buf, e, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
	for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
		uint32 off = (uint32)strtoul(tok, NULL, 16);
		uint32 woff = off & ~3u;              // containing aligned word
		/* #2588: `off` is unbounded user input and this runs at exit, possibly after Quit()
		 * released guest memory; refuse an unbacked host page instead of faulting. */
		if (!ns_host_span_readable((uintptr_t)(EMU_BASE + woff), 4)) {
			fprintf(stderr, "[EMU-LOWMEM] [0x%03x] UNMEASURED: no host mapping at this exit; "
			        "not dereferenced (#2588)\n", off);
			continue;
		}
		volatile uint32 *wp = (volatile uint32 *)(uintptr_t)(EMU_BASE + woff);
		uint32 word_be = __builtin_bswap32(*wp);   // guest big-endian view
		uint32 byteval = (word_be >> (8 * (3 - (off & 3)))) & 0xff;
		fprintf(stderr, "[EMU-LOWMEM] [0x%03x] byte=0x%02x  (word[0x%03x]=0x%08x, EMU view)\n",
		        off, byteval, woff, word_be);
	}
	fflush(stderr);
}
#endif
#if !(defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__))
/* The HEAVY mirror is implemented with Mach VM aliases. Keep its public hooks
 * inert on other Unix hosts so shared input/JIT code can remain portable. */
extern "C" void ns_m18_bat_arena_notify_bat(uint32, uint32) { }
extern "C" {
uint64 ns_m18_natmem_emu_base = 0;
uint64 ns_m18_natmem_logical_base = 0;
volatile uint32 ns_m18_packed_translation_active = 0;
}
extern "C" bool ns_m18_vm_shadow_publish(uint32, uint32, uint32) { return false; }
extern "C" bool ns_m18_vm_shadow_active_geometry(NsVmShadowActiveGeometry *) { return false; }
extern "C" {
volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
uint32_t ns_m18_vm_shadow_publication_generation = 0;
volatile uint32_t ns_m18_vm_shadow_jit_flush_pending = 0;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};
}
extern "C" void ns_m18_vm_shadow_request_jit_flush(void)
{ ns_jit_flush_latch_request(&ns_m18_vm_shadow_jit_flush_pending, 1u, NS_JIT_LATCH_VM_SHADOW); }
extern "C" volatile uint32_t ns_s1_cache_flush_pending;
extern "C" void ns_s1_request_jit_flush(void)
{ ns_jit_flush_latch_request(&ns_s1_cache_flush_pending, 1u, NS_JIT_LATCH_S1A); }
extern "C" bool ns_s1_activate_now(void) { return false; }
extern "C" void ns_m18_emu_write16(uint32, uint16) { }
extern "C" void ns_m18_emu_write8(uint32, uint8) { }
extern "C" uint64 ns_m18_natmem_emu_topup(uint32, uint32) { return 0; }
#endif

bool ns_newworld_reset_machine(void)
{
	// Drop guest-owned registrations before a fresh driver generation can receive.
	if (of_ci_ethernet_driver() == OF_ETHER_PCI)
		EtherTrialPCIService(4, 0, 0, 0);
	tick_inhibit.store(true, std::memory_order_release);
	// OP_RESET also resets guest services during every ordinary boot, so it
	// cannot be the host transport boundary. Only a real machine-generation
	// restart retires a pending VDE owner and its live connection.
	EtherResetHostTransport();
	/* #447: advance the boot generation FIRST so every per-generation log budget
	 * re-opens before any reset-path diagnostic runs. */
	__atomic_add_fetch(&g_ns_boot_generation, 1u, __ATOMIC_ACQ_REL);
	{	/* #447: snapshot the cumulative boot-progress scalars so the atexit
		 * [NW-PROG gen-d] lines can attribute progress to this generation. */
		uint64_t exc_snap[7] = {}; SheepExcStats(exc_snap);
		g_nw_prog_gen_base_dexp = g_virt_clock.dec_expiries;
		g_nw_prog_gen_base_irq  = exc_snap[6];
	}
	if (g_event_sched) {
		g_event_sched->cancel_all_events();
		ns_scheduler_drain();
	}
	newworld_runtime_stop();
	// #3360: synchronously pause the 60 Hz SDL redraw thread BEFORE wiping
	// guest RAM or resetting video state so no in-flight scanout tick can
	// observe Gen-1 MainDevice (0x08A4) and re-latch diagnostic_ati_live.
	// The RAII guard resumes redraw_thread on both normal and fatal exits.
	VideoPauseForRestart();
	struct VideoRestartResumeGuard {
		~VideoRestartResumeGuard() { VideoResumeAfterRestart(); }
	} video_restart_resume_guard;
	// #3360: if native NVRAM is wired, drain/unbind its BankCheckpoint while
	// it is still last on MMIOBus and reopen DurableFlash to firmware phase
	// before firmware memory or device resets run. Fail closed (exit 70) on
	// any durability or reopen error rather than resuming a broken NVRAM.
	// Set exit 70 and return false (do not call QuitEmulator() here) so
	// VideoRestartResumeGuard unwinds before teardown and emul_func() exits
	// cleanly through main() -> Quit() with exit 70.
	if (ns_nvram::native_wire_enabled() && !ns_nvram::native_wire_reset_for_restart()) {
		fprintf(stderr, "[RESTART] FATAL: native NVRAM reset failed; refusing restart\n");
		NSSetFatalExitCode(70);
		return false;
	}
	/* The guest-owned clock handoff is a per-boot conclusion.  The CPU and PIC
	 * have just returned to power-on state, so retaining the first boot's
	 * one-way owner latch suppresses both host fallback writers before the
	 * second guest has re-established its authentic 60 Hz producer. */
	__atomic_store_n(&g_exc_consume_stats.ticks_guest_owner, 0u,
	                 __ATOMIC_RELEASE);
	memset(&g_guest_clock_handoff, 0, sizeof(g_guest_clock_handoff));
	g_exc_deferred_ee_edge = 0;
	SheepExcExtSetPending(0);
	SheepExcHostIrqDeassert();
	/* Device models are about to return to deasserted power-on state. Discard
	 * their old aggregate host pending rail as well; otherwise a generation-1
	 * bit can survive with no generation-2 0->1 producer edge to re-arm the
	 * host interrupt latch. */
	__atomic_store_n(&InterruptFlags, 0u, __ATOMIC_RELEASE);
	vm_sleep_reset_for_restart();
	ns_cpu_pace_vm_sleep_exit();
	ns_classic_watch_reset("restart");
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	if (!ns_s1_reset_boot()) {
		fprintf(stderr, "[RESTART] FATAL: could not restore the firmware memory view\n");
		ns_s1_set_terminal_failure();
		return false;
	}
#endif
	SheepResetNewWorldBootLatches();
	SheepResetDRBootLatches();
	/* The next Trampoline runs before the next Mac OS OP_RESET, so clear every
	 * guest-facing host service cache at this earlier machine boundary too. */
	ns_rpc_gesture_notify_restart();
	EmulOpResetGuestServices();
	ADBResetForRestart();
	ExtFSResetForRestart();
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	ns_xlate_reset_boot();
#endif
	pml_live_reset();

	// Return guest RAM to cold power-on state (#3355). Runs after
	// ns_s1_reset_boot(), ns_xlate_reset_boot(), and pml_live_reset() have
	// restored the flat NATMEM_EMU mirror and withdrawn runtime translation
	// state, so zeroing RAMBaseHost covers both NATMEM and coherent NATMEM_EMU
	// uniformly. Zero the [0, 0x4000) EMU page BEFORE InitializeLowMemory()
	// (so split mode clears its private overlay and coherent mode does not wipe
	// XLM_*), then run InitializeLowMemory(), and only then call
	// ns_m18_seed_emu_lowmem() so Mac_memset(0, 0, 0x3000) does not wipe the
	// coherent 68k vectors or TheGDevice seed.
	memset(RAMBaseHost, 0, RAMSize);
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	if (ns_m18_natmem_emu_base != 0)
		memset((void *)(uintptr_t)ns_m18_natmem_emu_base, 0, 0x4000);
#endif
	InitializeLowMemory();
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	if (ns_m18_natmem_emu_base != 0)
		ns_m18_seed_emu_lowmem(ns_m18_natmem_emu_base);
#endif
	InitializeBootGlobs();
	// #3360: clear Gen-1 video, Display Manager, ATI NDRV, and resize transaction
	// state AFTER guest RAM and NATMEM_EMU low-memory zeroing so the 60 Hz SDL
	// redraw thread cannot observe Gen-1 MainDevice (0x08A4) and re-latch
	// diagnostic_ati_live = true (never in OP_RESET / EmulOpResetGuestServices).
	VideoResetForRestart();
	webcam_reset();
	g_nw_irp_staged.store(false, std::memory_order_release);
	fprintf(stderr, "[RESTART] guest RAM cleared size=%08x xlm_sig=%08x xlm_irq=%08x\n",
	        (unsigned)RAMSize, ReadMacInt32(XLM_SIGNATURE), ReadMacInt32(XLM_IRQ_NEST));
	fprintf(stderr, "[RESTART] BootGlobs restored addr=%08x top=%08x bank=%08x size=%08x end=%08x "
	        "edisk_base=%08x edisk_size=%08x\n",
	        BootGlobsAddr, ReadMacInt32(BootGlobsAddr - 20), ReadMacInt32(BootGlobsAddr),
	        ReadMacInt32(BootGlobsAddr + 4), ReadMacInt32(BootGlobsAddr + 8),
	        ReadMacInt32(BootGlobsAddr - 0x4a), ReadMacInt32(BootGlobsAddr - 0x46));

	newworld_machine.ResetRuntimeForRestart();
	if (!newworld_bus_wiring_reset_for_restart()) {
		fprintf(stderr, "[RESTART] FATAL: USB routing reset failed\n");
		NSSetFatalExitCode(70);
		return false;
	}
	nw_pic_vwin_shadow_reset();
	nw_pic_vwin_epoch.fetch_add(1, std::memory_order_release);
	newworld_machine.BindRuntime();
	/* OpenPIC reset withdraws the reserved host source. Its cold construction
	 * occurs later, after diagnostic PIC policy is resolved, so keep this
	 * restart-only restoration outside the common device binding phase. */
	if (nw_pic_on)
		nw_host_irq_pic_configure();
	if (!newworld_machine.StartRuntime()) {
		// Record EX_SOFTWARE (70) before unwinding so teardown never exits 0
		// (false success) and VideoRestartResumeGuard resumes redraw_thread
		// before emul_func() hands off to main() -> Quit().
		fprintf(stderr, "[RESTART] FATAL: NewWorld producers failed to restart\n");
		NSSetFatalExitCode(70);
		return false;
	}
#ifdef USE_AARCH64_JIT
	ppc_jit_aarch64_flush();
#endif
	ns_reset_boot_observers();
	tick_inhibit.store(false, std::memory_order_release);
	fprintf(stderr, "[RESTART] machine reset/rebind complete; host resources preserved\n");
	fflush(stderr);
	return true;
}
// S3: synthetic 60Hz tick — raises OpenPIC source 0x19 (VIA_CUDA) directly.
// Bypasses the VIA IER gate (Enable60HzInts is skipped on NewWorld so T1 is
// never armed in IER). Runs under the PIC region lock (lock order safe: the
// 60Hz thread holds no device lock when it calls this). nw_pic_output_edge
// fires on the assert transition → SheepExcExtSetPending + TriggerInterrupt
// → NK 0x500 → IACK/EOI → 68k IRQ.
// [POKE-LEDGER #14: synthetic PIC input; retire-plan = real VIA IER + T1 free-run]

static void snapshot_clock_freeze_set(bool frozen)
{
	if (frozen) {
		if (ns_guest_clock_armed() && !g_gclk.suspend_active.load(std::memory_order_acquire)) {
			const uint64_t cpu =
			    g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns_pub();
			GuestClockSuspendBegin(&g_gclk, gclk_wall_ns_pub(), cpu, gclk_units_pub());
			g_snapshot_froze_gclk = true;
		}
		g_snapshot_frozen_host_ns.store(GetTicks_usec() * 1000ull, std::memory_order_release);
		g_snapshot_clock_frozen.store(true, std::memory_order_release);
	} else {
		g_snapshot_clock_frozen.store(false, std::memory_order_release);
		if (g_snapshot_froze_gclk) {
			g_snapshot_froze_gclk = false;
			if (ns_guest_clock_armed() && g_gclk.suspend_active.load(std::memory_order_acquire)) {
				const uint64_t cpu =
				    g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns_pub();
				GuestClockSuspendEnd(&g_gclk, gclk_wall_ns_pub(), cpu, gclk_units_pub());
			}
		}
	}
}

static void snapshot_guest_clock_unsuspend_after_restore(void)
{
	if (ns_guest_clock_armed() && g_gclk.suspend_active.load(std::memory_order_acquire)) {
		const uint64_t cpu =
		    g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns_pub();
		GuestClockSuspendEnd(&g_gclk, gclk_wall_ns_pub(), cpu, gclk_units_pub());
	}
}

static uint64_t snapshot_guest_clock_cpu_ns(void)
{
	return g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns_pub();
}

static void *snapshot_mac_raw_host(uint32_t guest_addr)
{
	return vm_mac_raw_host(guest_addr);
}

static uint64_t snapshot_vclk_raw_now_ns(void)
{
	return g_virt_clock.now_ns ? g_virt_clock.now_ns(g_virt_clock.opaque) : 0;
}

static uint64_t snapshot_vclk_guest_now_ns(void)
{
	return vclk_guest_now_ns(NULL);
}

static EventScheduler *snapshot_event_scheduler(void)
{
	return g_event_sched;
}

static bool snapshot_emu_lowmem_is_coherent(void)
{
	return true;
}

static uint64_t snapshot_emu_lowmem_base(void)
{
	return ns_m18_natmem_emu_base;
}

static bool snapshot_s1_low_armed(void)
{
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	return __atomic_load_n(&ns_s1_low_armed, __ATOMIC_ACQUIRE) != 0;
#else
	return false;
#endif
}

static bool snapshot_s1_restore_alias(void)
{
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	if (!s_s1_emu_base)
		return false;
	if (__atomic_load_n(&ns_s1_low_armed, __ATOMIC_ACQUIRE) != 0)
		return true;
	if (!ns_s1_build_alias(s_s1_emu_base))
		return false;
	ns_s1_jit_mode = 1;
	ns_s1_request_jit_flush();
	__atomic_store_n(&ns_s1_low_armed, 1u, __ATOMIC_RELEASE);
	return true;
#else
	return false;
#endif
}

static bool snapshot_start_post_restore_runtime(void)
{
#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	// A snapshot can resume directly in the driver's 32-bit mode. Require
	// saved guest CRTC programming and a live VBL enable before asking the
	// redraw thread to consider the restored PixMap for native presentation.
	if (newworld_machine.ati_enabled() && newworld_machine.ati_rage128_probe().crtc_gen_cntl_seen &&
	    newworld_machine.ati_rage128_probe().vblank_irq_registers &&
	    (newworld_machine.ati_rage128_probe().gen_int_cntl & ATI_RAGE128_CRTC_VBLANK_INT))
		VideoRestoreAtiScanout();
#endif
	// Defer unit-table reads to the CPU's first eligible idle after restore.
	ns_disk_classic_snapshot_restored();
	// The ADB device state survives a snapshot, but the HLE enumeration
	// latch is process-local. Without it the first key goes to the legacy
	// interrupt route instead of the guest's already configured autopoll.
	if (MachineProfileIsNewWorld() && nw_adb_hle_bridge_enabled() &&
	    newworld_machine.HasEnumeratedAdbBridge()) {
		ADBRestoreHardwareInputBridge(newworld_machine.adb().kbd_addr, newworld_machine.adb().mouse_addr);
		nw_adb_bridge_service(true, false, true);
	}
	if (g_gclk.mode == GUEST_CLOCK_MODE_CLAMP && !g_gclk_hb_started) {
		pthread_t hb_thread;
		if (pthread_create(&hb_thread, NULL, gclk_heartbeat_main, NULL) != 0)
			return false;
		pthread_detach(hb_thread);
		g_gclk_hb_started = true;
	}
	if (g_event_sched && !sched_pump_started) {
		if (pthread_create(&sched_pump_thread, NULL, sched_pump_main, NULL) != 0)
			return false;
		sched_pump_started = true;
		atexit(vclk_dump_stats_atexit);
		atexit(sched_pump_stop);
	}
	if (MachineUsesMMIOBus()) {
		if (!newworld_machine.ResumeRestoredRuntime())
			return false;
		if (newworld_machine.ati_enabled() && ati_pm4_runtime_vblank_timer_enabled())
			atexit(ati_vblank_report);
	}
	if (!tick_thread_active) {
		/* Seed pic_vwin_sync_locked()'s delta-tracking baseline from restored RAM
		 * without replaying stale early-boot MASKED shadow bytes over restored OpenPIC. */
		nw_pic_vwin_seed_baseline.store(true, std::memory_order_release);
		tick_thread_cancel.store(false, std::memory_order_release);
		atexit(tick_health_atexit);
		tick_thread_active = (pthread_create(&tick_thread, NULL, tick_func, NULL) == 0);
		if (!tick_thread_active)
			return false;
	}
	if (g_cpu_pace_pct.load(std::memory_order_acquire) < 100) {
		pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
		pthread_mutex_lock(&g_cpu_pace_mtx);
		ns_cpu_pace_ensure_thread_started_locked();
		pthread_mutex_unlock(&g_cpu_pace_mtx);
	}
	if (!nvram_thread_active) {
		memcpy(last_xpram, XPRAM, XPRAM_SIZE);
		nvram_thread_cancel.store(false, std::memory_order_release);
		nvram_thread_active = (pthread_create(&nvram_thread, NULL, nvram_func, NULL) == 0);
		if (!nvram_thread_active)
			return false;
	}
	return true;
}

void snapshot_register_runtime_host(void)
{
	SsSnapshotRuntimeHost host = {};
	host.newworld_machine = &newworld_machine;
	host.virt_clock = &g_virt_clock;
	host.guest_clock = &g_gclk;
	host.guest_clock_armed = ns_guest_clock_armed;
	host.guest_clock_wall_ns = gclk_wall_ns_pub;
	host.guest_clock_cpu_ns = snapshot_guest_clock_cpu_ns;
	host.guest_clock_work_units = gclk_units_pub;
	host.virt_clock_raw_now_ns = snapshot_vclk_raw_now_ns;
	host.virt_clock_guest_now_ns = snapshot_vclk_guest_now_ns;
	host.clock_freeze_set = snapshot_clock_freeze_set;
	host.guest_clock_unsuspend_after_restore = snapshot_guest_clock_unsuspend_after_restore;
	host.event_scheduler = snapshot_event_scheduler;
	host.scheduler_drain = ns_scheduler_drain;
	host.fb_aperture_mapped = &fb_aperture_mapped;
	host.fb_aperture_alias_views = &fb_aperture_alias_views;
	host.fb_aperture_base = &fb_aperture_base;
	host.fb_aperture_size = &fb_aperture_size;
	host.fb_scanout_base = &fb_scanout_base;
	host.mac_raw_host = snapshot_mac_raw_host;
	host.emu_lowmem_is_coherent = snapshot_emu_lowmem_is_coherent;
	host.emu_lowmem_base = snapshot_emu_lowmem_base;
	host.s1_low_armed = snapshot_s1_low_armed;
	host.s1_restore_alias = snapshot_s1_restore_alias;
	host.last_xpram = last_xpram;
	host.last_xpram_size = sizeof(last_xpram);
	host.vm_sleep_set = vm_sleep_set;
	host.start_post_restore_runtime = snapshot_start_post_restore_runtime;
	host.rpc_exit_server = ns_rpc_exit_server;
	ss_snapshot_register_host(&host);
}

