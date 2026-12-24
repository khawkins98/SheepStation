/*
 *  unix_lifecycle.cpp - Emulation lifecycle, tick/NVRAM/signal threads, SheepMem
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
#include "unix_lifecycle.h"
#include "ati_pm4_runtime.h"
#include "newworld_bus_wiring.h"
bool g_ve_icount = false;
#include "machine_restart.h"

extern "C" void ns_exit_ramdump_now(void);
extern "C" void ns_power_receipt_at_exit(const char *why);
extern "C" void ns_s1_report_before_release(void);
extern "C" void ns_m18_mark_guest_mem_gone(void);
extern "C" void ns_pt_prof_snapshot_owners(void);
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea);
extern "C" void ns_request_cpu_exec_return(void);
extern "C" void ns_ui_auth_owner_final(void);
extern "C" int SheepDRPastEarlyInit(void);
extern "C" int SheepNkExtVectorLive(void);
extern "C" uint32_t SheepGetLiveKDPBase(void);
extern "C" uint32_t SheepGetLiveIRPBase(void);
extern "C" int SheepExcHostIrqAssert(void);
extern "C" void SheepExcHostIrqDeassert(void);
extern "C" volatile uint32_t ns_s1_low_armed;
extern "C" uint32_t SheepExcMaxProgramSlot(void);
extern "C" int SheepDR68KStarted(void);
extern "C" void SheepExcStats(uint64_t out[7]);
extern "C" uint64_t SheepGuestWorkBlocks(void);
extern void emul_ppc(uint32 start);
extern void init_emul_ppc(void);
extern void exit_emul_ppc(void);
extern void exit_emul_ppc_fatal(void);
extern "C" void quit_emulator(void);
extern "C" void execute_68k(uint32 pc, M68kRegisters *r);

uint32  SheepMem::page_size;				// Size of a native page
uintptr SheepMem::zero_page = 0;			// Address of ro page filled in with zeros
uintptr SheepMem::base = 0x60000000;		// Address of SheepShaver data
uintptr SheepMem::proc;						// Bottom address of SheepShave procedures
uintptr SheepMem::data;						// Top of SheepShaver data (stack like storage)


// Prototypes

static ns_tick_health::TickHealth g_tick_health(16625);
static ns_tick_health::RateHealth  g_rate_health;
static ns_arena_work::ArenaWork    g_arena_work;
static ns_tick_health::LateInjector g_tick_inject;
static uint64_t g_tick_thread_wakes = 0;
static std::atomic<bool> s_quit_fatal_fault(false);

static uint64 tick_health_cpu_usec(void)
{
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return 0;
	return (uint64)ru.ru_utime.tv_sec * 1000000ull + (uint64)ru.ru_utime.tv_usec +
	       (uint64)ru.ru_stime.tv_sec * 1000000ull + (uint64)ru.ru_stime.tv_usec;
}

void tick_health_atexit(void)
{
	g_tick_health.report(stderr, "tick60");
	g_rate_health.report(stderr);
	g_arena_work.report(stderr);        /* #1166: per-lane work + its coverage */
	g_tick_inject.receipt(stderr);      /* ARMED / NOT-REQUESTED / UNARMABLE */
	g_tick_inject.report(stderr);
	{
		const NsInterruptFlagAtomicsStats stats = ns_interrupt_flag_atomics_stats_snapshot();
		const uint64_t total_retries = stats.retries_add + stats.retries_and + stats.retries_or;
		fprintf(stderr,
		        "[INTERRUPT-FLAG-ATOMICS] retries_add=%llu retries_and=%llu "
		        "retries_or=%llu total_retries=%llu\n",
		        (unsigned long long)stats.retries_add,
		        (unsigned long long)stats.retries_and,
		        (unsigned long long)stats.retries_or,
		        (unsigned long long)total_retries);
	}
	fflush(stderr);
}



#if EMULATED_PPC
/*
 *  Return signal stack base
 */

uintptr SignalStackBase(void)
{
	return sig_stack + SIG_STACK_SIZE;
}


/*
 *  Atomic operations (bodies in interrupt_flag_atomics.h, host-tested by
 *  src/interrupt_flag_atomics_test.cpp)
 */

int atomic_add(int *var, int v)
{
	return ns_atomic_fetch_add_int(var, v);
}

int atomic_and(int *var, int v)
{
	return ns_atomic_fetch_and_int(var, v);
}

int atomic_or(int *var, int v)
{
	return ns_atomic_fetch_or_int(var, v);
}
#endif


bool ns_nvram_clean_exit_permitted(void)
{
    // Drain regardless of the OF latch, so neither failure can hide the other
    // adapter's pending work. Only the combined result can authorize exit75.
    const bool checkpoint_ok=ns_nvram::bank_checkpoint_drain_for_exit();
    return checkpoint_ok && !tramp_ofci_legacy_nvram_failed() && !ns_nvram::native_wire_failed();
}

void Quit(void)
{
	/* #2974: arbitrate teardown ownership with ns_term_dump_drain(). If the drain
	 * already claimed exit, park here so Quit() never unmaps RAM or calls exit()
	 * concurrently with the drain's atexit chain. Otherwise claim QuitOwnsExit so
	 * a late SIGTERM yields to Quit() and preserves g_ns_intended_exit_code. */
	if (!ns_term_dump_drain_controller().enter_quit()) {
		ns_term_dump_drain_controller().park_until_process_exit();
		return;
	}

#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	// Stop thread 0's SDL_PumpEvents() loop before VideoExit() / PrefsExit()
	// tear down locks, event filters, and prefs (no-op if Quit() already runs
	// on thread 0 or the main loop is inactive).
	SDLVideoAbortMainLoopFromOffThread();
#endif

	// C2.0: clean up RPC server
	ns_rpc_exit_server();
	vm_sleep_abort_for_shutdown();
	ns_cpu_pace_stop_thread();

	/* Device timers can DMA into guest RAM (notably the OHCI frame tick).  The
	 * historical atexit-only stop ran after Quit() had released RAM, leaving a
	 * window for a scheduler callback to use the unmapped backing.  Join the
	 * pump before any subsystem teardown; the atexit registration remains the
	 * fallback for early exit() paths that never enter Quit(). */
	sched_pump_stop();
	ns_ct_report_exit();	/* #2927 WP2: counters only; atexit is the fallback */
    // CPU is unwound; both default-off adapters must permit a clean exit.
    if (!ns_nvram_clean_exit_permitted()) {
        g_ns_intended_exit_code=70;
    }

	// Stop video first — the redraw thread accesses guest memory and will
	// segfault if we tear down the CPU or unmap RAM before it exits.
	VideoExit();

	/* NS_M18_CURSOR_LOWMEM_TRACE includes two deliberate plain-NATMEM
	 * cross-checks. Emit its final snapshot while the CPU and low-memory maps
	 * still exist, then disarm the atexit fallback. Authentic guest shutdown
	 * otherwise reaches the fallback after exit_emul_ppc()/vm_mac_release() and
	 * turns a successful POWERDOWN into a host SIGSEGV. Early exit paths that do
	 * not enter Quit() retain the fallback. */
	if (ns_cursor_lowmem_trace) {
		ns_m18_cursor_lowmem_report();
		ns_cursor_lowmem_trace = false;
	}

#if EMULATED_PPC
	// Exit PowerPC emulation (#3018 item 1: fatal guest faults unpublish the CPU
	// without waiting or deleting across threads; normal teardown stays unchanged)
	if (s_quit_fatal_fault.load(std::memory_order_acquire))
		exit_emul_ppc_fatal();
	else
		exit_emul_ppc();
	/* The CPU is now quiescent while RAM/ROM remain mapped. The registered exit
	 * dump only reports this frozen snapshot; it never races guest execution. */
	ns_nk_integrity_quiesced_exit();
#endif

	// Stop 60Hz thread cooperatively (avoid pthread_cancel mid-fprintf/MMIO-lock)
	if (tick_thread_active) {
		pthread_mutex_lock(&tick_thread_mtx);
		tick_thread_cancel.store(true, std::memory_order_release);
		pthread_cond_broadcast(&tick_thread_cv);
		pthread_mutex_unlock(&tick_thread_mtx);
		pthread_join(tick_thread, NULL);
		tick_thread_active = false;
	}

	/* Stop every machine-owned display/USB producer before guest memory/devices. */
	newworld_runtime_stop();
	ati_pm4_runtime_shutdown();

	// Stop NVRAM watchdog thread cooperatively (avoid pthread_cancel mid-SaveXPRAM)
	if (nvram_thread_active) {
		pthread_mutex_lock(&nvram_thread_mtx);
		nvram_thread_cancel.store(true, std::memory_order_release);
		pthread_cond_broadcast(&nvram_thread_cv);
		pthread_mutex_unlock(&nvram_thread_mtx);
		pthread_join(nvram_thread, NULL);
		nvram_thread_active = false;
	}

	/* #2582: the RAM image (and the power receipt that describes the same state) go
	 * FIRST, ahead of the guest-reading diagnostics below. Those diagnostics follow
	 * pointers out of guest data; on 2026-10-20 (#2565 trial T-8) [HWINFO-VEC] faulted
	 * on a garbage NKHWInfo pointer and the SIGSEGV killed the process before this
	 * image was written, so the one run that most needed its memory picture lost it.
	 * The CPU is already quiesced (exit_emul_ppc above) and the NVRAM thread joined,
	 * and the diagnostics below only read, so moving the image earlier does not change
	 * what it captures. It does not protect the atexit summaries that follow Quit();
	 * those still depend on no handler faulting. */
	/* #2502: an unacknowledged host Power request prints its final [POWER-RECEIPT] here,
	 * while low memory is still mapped, and before the RAM image so both describe one state.
	 * Silent after an acknowledged POWERDOWN/RESET; once-guarded against its atexit twin. */
	ns_power_receipt_at_exit("quit");

	/* #1653: NS_EXIT_RAMDUMP reads ALL of guest physical RAM, so it belongs here for the
	 * same reason as the diagnostics below -- Quit() calls vm_mac_release(RAMBase, RAMSize)
	 * a few dozen lines below and then exit(), so by the time libc runs the atexit chain the
	 * whole NATMEM RAM view is gone and every byte of it faults.  Measured 2026-09-17: on a
	 * run that died by host SIGSEGV (which reaches exit() through QuitEmulator()/Quit(), not
	 * through the NS_TERM_DUMP drain that calls exit() directly) the atexit-time dump reported
	 * unreadable=268435456 from pa=00000000 with errno=14, i.e. one hole covering the entire
	 * image.  Before the instrument counted holes that showed up only as `wrote=0 SHORT-WRITE`
	 * and a 0-byte file, which read as "the dump never ran" -- it did, against freed memory.
	 * The call is once-guarded, so the later atexit registration is a no-op and cannot
	 * overwrite this good image with a post-release empty one. */
	ns_exit_ramdump_now();

	// Several MMIO diagnostics read guest low memory. On a normal self-exit they
	// must run before ExitAll()/vm_mac_release. The native NDRV's registered
	// telemetry likewise reads its guest data section. Both functions are
	// idempotent, so their later atexit registrations safely do nothing.
	VideoNativeDriverPrepareShutdown();
	if (mmio_bus_active)
		mmio_dump_stats_atexit();

#if EMULATED_PPC
	/* #1621 S1a: its exit report reads vector 0xf20 and re-verifies the alias against
	 * guest memory; it must run before the release below, for the same reason. */
	ns_s1_report_before_release();
#endif

#if !EMULATED_PPC
	// Uninstall SIGSEGV and SIGBUS handlers
	sigemptyset(&sigsegv_action.sa_mask);
	sigsegv_action.sa_handler = SIG_DFL;
	sigsegv_action.sa_flags = 0;
	sigaction(SIGSEGV, &sigsegv_action, NULL);
	sigaction(SIGBUS, &sigsegv_action, NULL);

	// Uninstall SIGILL handler
	sigemptyset(&sigill_action.sa_mask);
	sigill_action.sa_handler = SIG_DFL;
	sigill_action.sa_flags = 0;
	sigaction(SIGILL, &sigill_action, NULL);

	// Delete stacks for signal handlers
	if (sig_stack.ss_sp)
		free(sig_stack.ss_sp);
	if (extra_stack.ss_sp)
		free(extra_stack.ss_sp);
#endif

	/* #15 PT_PROF: capture live PEF/68k owner ranges & JIT host->guest PC map
	 * before guest RAM/ROM mappings are torn down. */
	ns_pt_prof_snapshot_owners();
	/* #681: diagnostic readers must learn that guest memory is going away
	 * before teardown starts. Their atexit handlers run after Quit(), and a
	 * late plain-NATMEM read otherwise dereferences an unmapped low-memory page. */
	ns_m18_mark_guest_mem_gone();
	// CPU execution has stopped. Failed restoration retains callback ownership;
	// never free that owner/backing after pretending the aperture was disabled.
	if (!ns_nvram::bank_checkpoint_teardown()) {
        fprintf(stderr,"[NVRAM-CHECKPOINT] mapping teardown failed\n"); abort();
    }
    if(ns_nvram::native_wire_enabled()) {
        ns_ofci_shim_bind(NULL,NULL);ns_nvram::native_wire_close();
    }
	newsheep::placement::history().retire();
	newsheep::core99::native_engine_ownership().begin_teardown();
	if (!newsheep::core99::native_aperture().reset())
		abort();
#if EMULATED_PPC
	newsheep::nkdr::internal::guest_data_mmu_live_reset_geometry();
#endif

	// Deinitialize everything
	ExitAll();

	// Delete SheepShaver globals
	SheepMem::Exit();

	// Delete RAM area
	if (ram_area_mapped)
		vm_mac_release(RAMBase, RAMSize);

	// Delete ROM area
	if (rom_area_mapped)
		vm_mac_release(ROMBase, ROM_AREA_SIZE);

	// Delete DR cache areas
	if (dr_emulator_area_mapped)
		vm_mac_release(DR_EMULATOR_BASE, DR_EMULATOR_SIZE);
	if (dr_cache_area_mapped)
		vm_mac_release(DR_CACHE_BASE, DR_CACHE_SIZE);
	if (fb_aperture_mapped) {
		// Scan before release — atexit guard is fb_aperture_mapped; clearing it here
		// prevents the atexit lambda from accessing freed memory (use-after-free fix).
		report_framebuffer_dirty();
		fb_aperture_mapped = false;   // prevent atexit re-scan of freed memory
		ati_display_bar0_host_base = NULL;
		if (fb_aperture_alias_views) {
			/* BAR0 describes the complete 64 MiB family, but the host owns two
			 * separate 32 MiB mappings of one object, so each VA must be removed. */
			vm_mac_release(PCI_ATI_DISPLAY_BAR0_BASE,
			               PCI_ATI_DISPLAY_APER_SIZE);
			vm_mac_release(MachineAtiR100IdentityEnabled()
			                   ? PCI_ATI_R100_APER1_BASE
			                   : PCI_ATI_DISPLAY_APER1_BASE,
			               PCI_ATI_DISPLAY_APER_SIZE);
			fb_aperture_alias_views = false;
		} else {
			vm_mac_release(fb_aperture_base, fb_aperture_size);
		}
	}

	/* Delete the complete separately acquired low-physical extent through the
	 * raw host base captured at allocation time. The old 0x3000 release leaked
	 * the remainder of NewWorld's 32/256 MiB mapping, and a translated
	 * Mac2HostAddr lookup is no longer authoritative during teardown. */
	if (lm_area_mapped && guest_data_lowmem_size != 0)
		vm_release(reinterpret_cast<void *>(guest_data_lowmem_host_base),
		           guest_data_lowmem_size);
	guest_data_lowmem_size = 0;
	guest_data_lowmem_host_base = 0;

	// Close /dev/zero
	if (zero_fd > 0)
		close(zero_fd);

	// Exit system routines
	SysExit();

	// Exit preferences
	PrefsExit();

#ifdef ENABLE_MON
	// Exit mon
	mon_exit();
#endif

	// Close X11 server connection
#ifndef USE_SDL_VIDEO
	if (x_display)
		XCloseDisplay(x_display);
#endif

	// Notify GUI we are about to leave
	if (gui_connection) {
		if (rpc_method_invoke(gui_connection, RPC_METHOD_EXIT, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR)
			rpc_method_wait_for_reply(gui_connection, RPC_TYPE_INVALID);
	}

	/* Keep whatever a fatal path already declared (0 if none did). */
	exit((int)g_ns_intended_exit_code);
}

/*
 *  Jump into Mac ROM, start 680x0 emulator
 */

#if EMULATED_PPC
void jump_to_rom(uint32 entry)
{
	ns_ram_jump_to_rom_impl(
	    entry,
	    []() { init_emul_ppc(); },
	    []() -> bool { return host_force_quit_request.requested(); },
	    []() -> bool { return ns_term_dump_drain_controller().stop_requested(); },
	    [](uint32 e) { emul_ppc(e); });
}
#endif


/*
 *  Emulator thread function
 */

void *emul_func(void *arg)
{
	// We're now ready to receive signals
	ready_for_signals = true;

	// Decrease priority, so more time-critical things like audio will work better
	nice(1);

#if EMULATED_PPC
	ns_term_drain::Controller &term_drain = ns_term_dump_drain_controller();
	if (!term_drain.cpu_enter()) {
		/* NS_TERM_DUMP drain already claimed off-thread exit(1) before guest
		 * execution began. Park here so main() does not start the CPU or enter
		 * Quit() while the drain thread runs atexit dumps. */
		ready_for_signals = false;
		term_drain.park_until_process_exit();
		return NULL;
	}
#endif

	for (;;) {
		// Jump to ROM boot routine
		D(bug("Jumping to ROM\n"));
#if EMULATED_PPC
		jump_to_rom(ROMBase + 0x310000);
#else
		jump_to_rom(ROMBase + 0x310000, (uint32)emulator_data);
#endif
		D(bug("Returned from ROM\n"));

#if EMULATED_PPC
		const ns_term_drain::CpuAction drain_action =
		    term_drain.cpu_on_unwind([](const ns_term_drain::Result &res) {
			    ns_ui_auth_owner_final();
			    ready_for_signals = false;
			    ns_term_dump_emit_receipt(res);
			    exit(1);   // CPU quiesced before Quit() destroys RAM; atexit runs on CPU thread
		    });
		if (drain_action != ns_term_drain::CpuAction::Continue) {
			/* Either cpu_on_unwind already exited, or drain hit its timeout bound
			 * and owns fallback exit(1). Do not run SaveXPRAM()/Quit() here. */
			ready_for_signals = false;
			term_drain.park_until_process_exit();
			return NULL;
		}
#endif

		const uint8 cuda_request =
		    cuda_system_control_request.exchange(0, std::memory_order_acquire);
		const bool host_force_quit = host_force_quit_request.consume();
		if (host_force_quit) {
			/* The redraw thread may request a destructive host exit, but it cannot
			 * tear down the JIT or guest mappings while execute() still owns them.
			 * Reaching this marker proves the CPU returned before the main thread is
			 * allowed to enter Quit(). This is deliberately distinct from an
			 * authentic guest POWERDOWN. */
			fprintf(stderr,
			        "[HOST-QUIT] force request consumed after CPU unwind; "
			        "main-thread teardown authorized\n");
		}
		/* Persist PRAM at the authentic lifecycle EVENT, not on a timer.
		 *
		 * XPRAM had exactly two save points: XPRAMExit() on clean teardown, and a
		 * watchdog thread that polls every 60 seconds and writes only if the bytes
		 * changed. A user who changes a setting -- mouse tracking is the one that
		 * prompted this -- and restarts within that minute silently loses it. Lowering
		 * the poll interval narrows the window but cannot close it: any interval loses
		 * a change made in the interval before a restart. Saving when the guest tells
		 * us it is going down closes it by construction.
		 *
		 * Placed on the CONSUMER side of the Cuda request rather than in
		 * cuda_system_control_adapter(): that adapter can run on the Mach
		 * exception-handler thread under the bus region lock, where file I/O has no
		 * business. Here we are on the emulation thread with execute() unwound.
		 *
		 * Covers both terminal intents. POWERDOWN and the #460 relaunch-exit already
		 * reach XPRAMExit() through normal teardown, so for them this is belt-and-
		 * braces; the in-process warm restart (#443/#447) does NOT tear down, and that
		 * is the path that actually loses data today. */
		if (cuda_request == CUDA_CMD_POWERDOWN || cuda_request == CUDA_CMD_RESET_SYSTEM) {
			if (SaveXPRAM()) {
				/* Keep the watchdog's shadow in step so it does not immediately rewrite
				 * the same bytes. */
				memcpy(last_xpram, XPRAM, XPRAM_SIZE);
				fprintf(stderr, "[NVRAM] saved at guest %s (PRAM settings preserved)\n",
				        cuda_request == CUDA_CMD_POWERDOWN ? "POWERDOWN" : "RESET");
			} else {
				/* No marker and no shadow update: the watchdog and XPRAMExit()
				 * still see the bytes as unsaved and try again. */
				fprintf(stderr, "[NVRAM] save FAILED at guest %s (settings file not updated)\n",
				        cuda_request == CUDA_CMD_POWERDOWN ? "POWERDOWN" : "RESET");
			}
		}
		const char *ctrl_tag = newworld_machine.use_pmu() ? "[PMU]" : "[CUDA]";
		if (cuda_request == CUDA_CMD_POWERDOWN) {
			power_off_requested = true;
			fprintf(stderr,
			        "%s authentic guest POWERDOWN acknowledged; "
			        "Shutdown complete.\n", ctrl_tag);
		}
		if (cuda_request == CUDA_CMD_RESET_SYSTEM) {
            if (!ns_nvram_clean_exit_permitted()) {
                restart_requested=false;
                g_ns_intended_exit_code=70;power_off_requested=true;
            } else if (ns_nvram::bank_checkpoint_bound() && !ns_nvram::native_wire_enabled()) {
                // Standalone bank checkpoint without native-wire lifecycle cannot
                // reopen firmware phase in-process; fail closed (#3360 Stage 3).
                restart_requested=false;
                g_ns_intended_exit_code=70;power_off_requested=true;
                fprintf(stderr,"%s authentic guest RESET refused: standalone bank checkpoint without native wire cannot reset in-process\n", ctrl_tag);
            } else if (MachineProfileIsNewWorld()) {
				// #3360 Stage 3: same-PID Restart is unconditional on NewWorld profiles.
				// When native NVRAM is wired, ns_newworld_reset_machine() drains/unbinds
				// BankCheckpoint and reopens firmware phase in-process, failing closed
				// (exit 70) if durability or reopen fails.
				restart_requested = true;
				fprintf(stderr, "%s authentic guest RESET acknowledged; unwinding CPU\n", ctrl_tag);
				exit_emul_ppc();
				if (!ns_newworld_reset_machine()) {
					restart_requested = false;
					g_ns_intended_exit_code = 70;
					power_off_requested = true;
				}
			} else {
				power_off_requested = true;
				fprintf(stderr,
				        "%s authentic guest RESET acknowledged on non-NewWorld profile; "
				        "stopping cleanly.\n", ctrl_tag);
			}
		}

		if (restart_requested && !host_force_quit) {
			D(bug("Restart requested — re-entering ROM\n"));
			restart_requested = false;
			continue;
		}
		// The guest requested power-off and the CPU has unwound. Quit/atexit can
		// also run after faults or a forced exit, so they cannot close this window.
		if (power_off_requested && !host_force_quit && cuda_request != CUDA_CMD_RESET_SYSTEM) {
			ns_wp3_phase::emit(ns_wp3_phase::Event::exit);
			ns_wp3_line_witness::emit("exit");
#if EMULATED_PPC
			wp4_ext_trial::phase(wp4_ext_trial::Phase::exit);
#endif
			ns_wp3_bridge::emit(ns_wp3_bridge::Event::exit);
		}
		break;
	}

	/* #2851 PK-8 + SDL3 worker thread: the CPU loop has ended (guest POWERDOWN,
	 * or a host quit); publish the final UI-AUTH snapshot now, from the owner
	 * thread, because on SDL3 builds (where emul_func runs on a dedicated CPU
	 * worker thread joined by thread 0) and on New Classic, the atexit reporter
	 * runs on thread 0 after this thread stops polling and would otherwise
	 * time out with SNAPSHOT UNAVAILABLE. No-op unless NS_UI_AUTH=1. */
#if EMULATED_PPC
	ns_ui_auth_owner_final();
#endif

	// We're no longer ready to receive signals
	ready_for_signals = false;

#if EMULATED_PPC
	if (term_drain.cpu_leave([](const ns_term_drain::Result &res) {
		    ns_term_dump_emit_receipt(res);
		    exit(1);
	    }) != ns_term_drain::CpuAction::Continue) {
		term_drain.park_until_process_exit();
		return NULL;
	}
#endif
	return NULL;
}


#if !EMULATED_PPC
/*
 *  Execute 68k subroutine (must be ended with RTS)
 *  This must only be called by the emul_thread when in EMUL_OP mode
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68k(uint32 pc, M68kRegisters *r)
{
#if SAFE_EXEC_68K
	if (ReadMacInt32(XLM_RUN_MODE) != MODE_EMUL_OP)
		printf("FATAL: Execute68k() not called from EMUL_OP mode\n");
	if (!pthread_equal(pthread_self(), emul_thread))
		printf("FATAL: Execute68k() not called from emul_thread\n");
#endif
	execute_68k(pc, r);
}


/*
 *  Execute 68k A-Trap from EMUL_OP routine
 *  r->a[7] is unused, the routine runs on the caller's stack
 */

void Execute68kTrap(uint16 trap, M68kRegisters *r)
{
	uint16 proc[2] = {trap, M68K_RTS};
	Execute68k((uint32)proc, r);
}
#endif


/*
 *  Quit emulator (cause return from jump_to_rom)
 */

void QuitEmulator(void)
{
#if EMULATED_PPC
	Quit();
#else
	quit_emulator();
#endif
}

/*
 *  Fatal guest-fault teardown from sigsegv_handler (crash-handling thread).
 *  Preserves exit dumps, exit code, and SIGTERM-drain arbitration while
 *  unpublishing the CPU without a cross-thread quiesce wait or delete.
 */

void QuitEmulatorFatalFault(void)
{
#if EMULATED_PPC
	s_quit_fatal_fault.store(true, std::memory_order_release);
	Quit();
#else
	quit_emulator();
#endif
}

/*
 *  Request a destructive host exit from a non-owning UI thread.
 */

void RequestHostForceQuit(void)
{
#if EMULATED_PPC
	/* Publication must precede the unwind request: execute() may return as soon
	 * as its special flag is observed, and the main thread must never miss the
	 * lifecycle reason and accidentally honor a simultaneous restart. */
	host_force_quit_request.request();
	vm_sleep_abort_for_shutdown();
	fprintf(stderr,
	        "[HOST-QUIT] force request published; waiting for CPU unwind\n");
	ns_request_cpu_exec_return();
	ns_cpu_pace_wake_waiters();
#else
	/* Native PPC has no cross-thread CPU-return primitive. The assembly quit
	 * trampoline is NOT one: it loads the emulation thread's return procedure into the
	 * CALLING thread's LR, so invoking it from SDL's redraw thread corrupts that
	 * thread. Fail closed as an explicitly unsupported destructive route instead
	 * of hanging or borrowing the emulation stack. Native guest POWERDOWN and
	 * main-thread QuitEmulator() retain their historical teardown paths. */
	host_force_quit_request.request();
	fprintf(stderr,
	        "[HOST-QUIT] native-PPC cross-thread force quit is unsupported; "
	        "terminating without guest-shutdown or clean-teardown claims\n");
	fflush(NULL);
	_Exit(1);
#endif
}


/*
 *  Dump 68k registers
 */

void Dump68kRegs(M68kRegisters *r)
{
	// Display 68k registers
	for (int i=0; i<8; i++) {
		printf("d%d: %08x", i, r->d[i]);
		if (i == 3 || i == 7)
			printf("\n");
		else
			printf(", ");
	}
	for (int i=0; i<8; i++) {
		printf("a%d: %08x", i, r->a[i]);
		if (i == 3 || i == 7)
			printf("\n");
		else
			printf(", ");
	}
}


/*
 *  Make code executable
 */

void MakeExecutable(int dummy, uint32 start, uint32 length)
{
	if ((start >= ROMBase) && (start < (ROMBase + ROM_SIZE)))
		return;
#if EMULATED_PPC
	FlushCodeCache(start, start + length);
#else
	flush_icache_range(start, start + length);
#endif
}


/*
 *  NVRAM watchdog thread (saves NVRAM every minute)
 */

static void nvram_watchdog(void)
{
	if (memcmp(last_xpram, XPRAM, XPRAM_SIZE)) {
		memcpy(last_xpram, XPRAM, XPRAM_SIZE);
		// The shadow is updated first so a change made during the save is
		// seen on the next tick.  If the save failed, spoil the shadow:
		// otherwise it would claim these bytes are on disk and the watchdog
		// would never retry them.
		if (!SaveXPRAM())
			last_xpram[0] = (uint8)~XPRAM[0];
	}
}

void *nvram_func(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&nvram_thread_mtx);
	while (!nvram_thread_cancel.load(std::memory_order_acquire)) {
		cond_timedwait_rel_ns(&nvram_thread_cv, &nvram_thread_mtx, UINT64_C(60000000000));
		if (nvram_thread_cancel.load(std::memory_order_acquire))
			break;
		pthread_mutex_unlock(&nvram_thread_mtx);
		nvram_watchdog();
		pthread_mutex_lock(&nvram_thread_mtx);
	}
	pthread_mutex_unlock(&nvram_thread_mtx);
	return NULL;
}


/* ============================================================================
 *  CGRP-INJECT-TEST diagnostic  (NS_M18_CGRP_INJECT_TEST, DEFAULT-OFF)
 * ----------------------------------------------------------------------------
 *  ⚠⚠ DIAGNOSTIC ONLY — MUST NEVER LAND DEFAULT-ON. ⚠⚠
 *
 *  Decisively tests whether 68k level-1 interrupt DELIVERY is the lever for the
 *  NewWorld boot wall, or whether the wall (an under-built CFM closure that
 *  SysErrors at StartBoot's CFM "validate PowerPC environment" CHECK4,
 *  0x500047b0) is UPSTREAM of interrupts.
 *
 *  The recon hypothesis under test: the NK EXT handler ExtIntHandlerTNT
 *  (guest 0x50314880 / arena 0x00f14880) receives every interrupt but returns
 *  WITHOUT posting a 68k level-1 because a "computation group ready count" is
 *  < 2. Its disasm:
 *      lwz r9,-0x338(r8)   ; r9 = CGRP base = *(r8 - 0x338)  (r8 = KDP base)
 *      lwz r9,0x20(r9)     ; r9 = CGRP+0x20 = the ready count
 *      cmpwi r9,2
 *      blt  <plain return> ; count < 2 => DO NOT post a 68k level-1
 *  (Memory note s4_ext_to_68k_level1_break_cgrp_gate: CGRP+0x20 is really
 *  CoherenceGroup.CpuCount, hardcoded 1 on a UP machine, and the blt is the UP
 *  fast-path to PIH — so the competing theory predicts CGRP is pinned at 1 and
 *  this trigger is NEVER satisfied. This diagnostic MEASURES that prediction.)
 *
 *  Policy (implemented EXACTLY as codex-specified):
 *   - Continuously observe (cheap, read-only): (a) real 68k level-1 autovector
 *     installed at guest [0x64], and (b) CGRP+0x20 == 1 (live).
 *   - The FIRST time BOTH hold: log a BEFORE snapshot, then inject EXACTLY ONE
 *     pending 68k level-1 (reuse the existing host-IRQ EXT/PIC drive via
 *     SetInterruptFlag(INTFLAG_VIA) -> SheepExcHostIrqAssert -> PIC -> EXT).
 *   - Inject ONCE only. Auto-STOP (never inject again) if CGRP+0x20 >= 2.
 *   - Log an AFTER snapshot at the next park / atexit.
 *   - DECISIVE-NEGATIVE (first-class): if the trigger is NEVER satisfied by
 *     exit, that IS a decisive outcome (68k parked upstream of CGRP =>
 *     interrupts are not the constructor).
 *
 *  [POKE-LEDGER: Faithful-diagnostic. Writes NO guest state other than the ONE
 *  level-1 pending injection the experiment requires (no Ticks fabrication, no
 *  [0x16a], no [0x64] write). Retire after the experiment concludes.]
 * ==========================================================================*/
struct CgrpInjectState {
	bool     enabled;          // gate parsed once
	bool     injected;         // the single injection has fired
	bool     stopped_ge2;      // auto-stopped because CGRP+0x20 reached >= 2
	bool     after_logged;     // AFTER snapshot already emitted
	uint32_t max_cgrp20;       // highest CGRP+0x20 ever observed (decisive-negative)
	bool     vector_seen;      // level-1 autovector was ever seen installed
	uint32_t inject_tick;      // tick# at injection (to schedule the AFTER snapshot)
};
static CgrpInjectState g_cgrp_inject = { false, false, false, false, 0, false, 0 };

// Read CGRP+0x20 (the CoherenceGroup ready-count / CpuCount) LIVE, plus the
// companion CGRP+0x38 pending word. Returns false if the live KDP / CGRP base
// is not yet resolvable or is out of a plausible RAM range (so we never
// dereference a garbage pointer). All reads go through the dual-page-aware
// guarded reader (0xffffffff sentinel on unmapped), mirroring ns_m18_zone_rdword.
static bool cgrp_read_live(uint32_t *out_count, uint32_t *out_pending, uint32_t *out_cgrp_base)
{
	uint32_t live_kdp = SheepGetLiveKDPBase();
	if (!live_kdp || live_kdp == 0xffffffffu)
		return false;
	uint32_t cgrp = ns_m18_bootstate_read32(live_kdp - 0x338);   // r8 = KDP; *(r8 - 0x338) = CGRP base
	if (cgrp < 0x1000u || cgrp >= 0x40000000u)                    // reject unmapped/garbage before deref
		return false;
	uint32_t count   = ns_m18_bootstate_read32(cgrp + 0x20);
	uint32_t pending = ns_m18_bootstate_read32(cgrp + 0x38);
	if (out_count)     *out_count     = count;
	if (out_pending)   *out_pending   = pending;
	if (out_cgrp_base) *out_cgrp_base = cgrp;
	return true;
}

// True iff the real 68k level-1 interrupt autovector is installed at guest
// [0x64] (68k vector 25). Real ROM installs 0x5000ed08 there; the power-on
// default is not a ROM code address. Read through the EMU-low-mem-aware reader.
static bool cgrp_level1_vector_installed(uint32_t *out_vec)
{
	uint32_t v = ns_m18_bootstate_read32(0x64);
	if (out_vec) *out_vec = v;
	return v != 0 && v != 0xffffffffu && (v >> 24) == 0x50;  // ROM/arena code addr (e.g. 0x5000ed08)
}

static void cgrp_inject_snapshot(const char *phase)
{
	uint32_t count = 0, pending = 0, cgrp = 0, vec = 0;
	bool have = cgrp_read_live(&count, &pending, &cgrp);
	bool vinst = cgrp_level1_vector_installed(&vec);
	char cbuf[16] = "UNAVAIL", pbuf[16] = "UNAVAIL";
	if (have) {
		snprintf(cbuf, sizeof cbuf, "%u", count);
		snprintf(pbuf, sizeof pbuf, "%u", pending);
	}
	// frag_count / tv_dispatch_count: no clean cross-thread source (the CFM
	// conn-ctx pointer is not reachable here, and there is no $AAFE dispatch
	// counter) — logged UNAVAIL rather than faked, per codex.
	fprintf(stderr, "[CGRP-INJECT] %s: CGRP+0x20(count)=%s CGRP+0x38(pending)=%s "
	        "level1_vec[0x64]=%08x(installed=%d) cgrp_base=%08x frag_count=UNAVAIL tv_dispatch_count=UNAVAIL\n",
	        phase, cbuf, pbuf, vec, (int)vinst, cgrp);
	fflush(stderr);
}

// atexit: the DECISIVE-NEGATIVE path is FIRST-CLASS. "CGRP never reached 1 /
// vector never installed" is a decisive outcome (68k parked upstream of CGRP).
static void cgrp_inject_atexit(void)
{
	if (!g_cgrp_inject.enabled) return;
	if (!g_cgrp_inject.injected) {
		fprintf(stderr, "[CGRP-INJECT] TRIGGER NEVER SATISFIED: max CGRP+0x20 seen=%d, "
		        "level1-vector-installed=%d  => 68k parked UPSTREAM of CGRP; interrupt delivery "
		        "is NOT the lever for this wall (OUTCOME 3).\n",
		        (int)g_cgrp_inject.max_cgrp20, (int)g_cgrp_inject.vector_seen);
	} else if (!g_cgrp_inject.after_logged) {
		cgrp_inject_snapshot("AFTER(atexit)");
		g_cgrp_inject.after_logged = true;
	}
	fflush(stderr);
}


/*
 *  60Hz thread (really 60.15Hz)
 */

std::atomic<bool> tick_inhibit(false);

static bool guest_clock_trace_enabled(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_GUEST_CLOCK_TRACE");
		const bool on = value && *value && *value != '0';
		if (on) {
			fprintf(stderr, "[GUEST-CLOCK] armed cadence=60.15Hz sample_period=60ticks "
			        "timescale=%u (read-only paired observer)\n", g_time_scale);
			fflush(stderr);
		}
		return on;
	}();
	return enabled;
}

static void guest_clock_trace_sample(uint64_t host_usec)
{
	const uint32 ticks = ReadMacInt32(0x16a);
	const uint32 unix60 = __atomic_load_n(&g_exc_consume_stats.ticks_unix60,
	                                      __ATOMIC_RELAXED);
	const uint32 mode68k = __atomic_load_n(&g_exc_consume_stats.ticks_keepset,
	                                       __ATOMIC_RELAXED);
	const uint32 guest60 = __atomic_load_n(&g_exc_consume_stats.ticks_guest60,
	                                       __ATOMIC_RELAXED);
	static const bool handoff_enabled = [] {
		const char *value = getenv("NS_NW_TICK_HANDOFF");
		return !(value && *value == '0');
	}();

	/* #1608: this used to run only at NS_TIME_SCALE=1, because its 60.15 Hz
	 * window was judged in host time and a x4 guest producer reads as 240 Hz.
	 * Skipping it left the host rider (+S per host tick) permanently on top of
	 * the authentic guest writer once that came up, so Ticks ran about 2x guest
	 * time. The scaled observer judges cadence in guest time instead; at scale 1
	 * it is the unscaled function exactly. It does NOT make every clock coherent:
	 * the tick thread's synthetic PIC/VIA 60 Hz sources still run in host time
	 * (see the #1608 time-scale design issue). Boot-unvalidated at scale > 1. */
	if (handoff_enabled) {
		static const bool renew_live_writer = []() {
			const char *value = getenv("NS_GUEST_CLOCK_RENEW_LIVE");
			const bool enabled = !(value && strcmp(value, "0") == 0);
			fprintf(stderr, "[GUEST-CLOCK] renewal_policy=%s\n",
			        enabled ? "live-writer" : "legacy-cadence");
			return enabled;
		}();
		const uint32 owner = __atomic_load_n(
		    &g_exc_consume_stats.ticks_guest_owner, __ATOMIC_ACQUIRE);
		const GuestClockHandoffResult result = GuestClockHandoffObserveScaled(
		    &g_guest_clock_handoff, host_usec, ticks, unix60, mode68k, guest60,
		    owner != 0u, g_time_scale, renew_live_writer);
		if (!owner && result == GUEST_CLOCK_CLAIM) {
			__atomic_store_n(&g_exc_consume_stats.ticks_guest_owner, 1u,
			                 __ATOMIC_RELEASE);
			fprintf(stderr, "[GUEST-CLOCK] OWNER=guest evidence=producer-reached+2x60.15Hz-residual; "
			        "retiring unix60+mode68k host writers\n");
			fflush(stderr);
		} else if (owner && result == GUEST_CLOCK_RELEASE) {
			__atomic_store_n(&g_exc_consume_stats.ticks_guest_owner, 0u,
			                 __ATOMIC_RELEASE);
			fprintf(stderr, "[GUEST-CLOCK] OWNER=hardware evidence=%s; "
			        "resuming the independent 60.15Hz rider\n",
			        renew_live_writer ? "2 stopped guest-writer intervals" :
			                            "2 missed guest-cadence intervals (legacy renewal)");
			fflush(stderr);
		}
	}

	if (!guest_clock_trace_enabled())
		return;
	/* #1938 un-circularising, mode=clamp only: host_usec above is the PACED clock when
	 * NS_GUEST_CLOCK is armed (the handoff observer must judge cadence in the domain ticks are
	 * delivered in), so printing it as host_us made this receipt measure the clock with itself.
	 * Under clamp, host_us is the real host clock and the paced value is appended as paced_us.
	 * mode=cpu|work keep their existing line byte-for-byte (host_us = paced there, as before). */
	const bool clamp_real = ns_guest_clock_armed() && g_gclk.mode == GUEST_CLOCK_MODE_CLAMP;
	char paced_tail[40] = "";
	if (clamp_real)
		snprintf(paced_tail, sizeof paced_tail, " paced_us=%llu", (unsigned long long)host_usec);
	fprintf(stderr,
	        "[GUEST-CLOCK] host_us=%llu ticks=%u unix60=%u mode68k=%u guest60=%u "
	        "owner=%s dec=%llu%s\n",
	        (unsigned long long)(clamp_real ? GetTicks_usec() : host_usec),
	        (unsigned)ticks, (unsigned)unix60, (unsigned)mode68k,
	        (unsigned)guest60,
	        __atomic_load_n(&g_exc_consume_stats.ticks_guest_owner,
	                        __ATOMIC_ACQUIRE) ? "guest" : "host",
	        (unsigned long long)__atomic_load_n(&g_virt_clock.dec_expiries,
	                                            __ATOMIC_RELAXED),
	        paced_tail);
	fflush(stderr);
}

/* #2565 bridge-side tail witness. It reads guest memory and device counters and
 * never writes either. Since the #2565 fix, ONE decision reads its state: the
 * retire gate (adb_retire_gate.h) holds the next poll while adb_tail_pre_arm()
 * reports the previous post outstanding, and is armed by its first "retired".
 * The counters below are unchanged by that, so they stay comparable with the
 * pre-fix witness runs; with the gate on, dequeue_before_retire should read 0
 * except for counted retire_timeouts releases.
 *
 * WHY: the bridge re-arms the ROM's one-shot receive request (G+0x34 = G+0x18)
 * and then lets CudaAutopollTick dequeue the next ring edge, but nothing ties
 * that dequeue to the guest having FINISHED the previous packet. The ROM retires
 * the request (G+0x34 back to the anchor G+0x30) and runs our pure-68k adapter,
 * which rewrites buffer[2] (G+0x1a) to 0x02, only after its post-transaction SR
 * read. A dequeue before that point can lose the new packet (#2565 L2/L3): it is
 * counted "delivered" by the ring yet never reaches KeyMap, which would strand a
 * modifier after its key-up was "delivered".
 *
 * Counted at each poll tick, per post: whether the previous post was retired
 * (G+0x34 seen back at the anchor) before this one, and whether a retired packet
 * was dispatched (G+0x1a == 0x02). checked= is the number of posts examined, so
 * a zero is a measured zero.
 *
 * What this does NOT establish: the retire site itself (0x5000a3ba is a static
 * guess) -- if G+0x34 never returns to the anchor, every post reads as
 * before-retire, which arm_retired=0 exposes; that G+0x1a still holds THIS
 * packet's buffer when read (a later receive could have refilled it); or that a
 * dispatched packet changed KeyMap. Arm sampling is per 11 ms tick, so a packet
 * retired and re-posted within one tick is invisible here (the device-side
 * [CUDA-TAIL] counters cover that sub-tick window). */

static std::atomic<pthread_t> g_ve_owner{}; /* the thread that runs the CPU */
static std::atomic<bool> g_ve_owner_set{false};
static bool g_ve_witness_on = false;    /* armed, or NS_DETLOG armed (a control arm) */

bool ve_on_cpu(void)
{
	return g_ve_owner_set.load(std::memory_order_acquire) &&
	       pthread_equal(pthread_self(), g_ve_owner.load(std::memory_order_acquire)) != 0;
}

void ve_rebind_owner_to_current_thread(void)
{
	g_ve_owner.store(pthread_self(), std::memory_order_release);
	g_ve_owner_set.store(true, std::memory_order_release);
}

/* The write witness: at each HOST-SIDE writer of 0x16a, 0x20c, 0x3f00+vector and the IRP
 * cells, count the write as made on the CPU thread or on any other thread.  WHY (technical):
 * #1999's acceptance is "100% of these writes come from the CPU thread when armed"; these are
 * the only host-code writers of those cells (guest instructions writing them are not counted,
 * they are CPU-thread by definition), so other=0 with cpu>0 is that claim, and other>0 on an
 * unarmed NS_DETLOG run is its positive control (the counter can see a host-thread write).
 * WHY (plain): a claim that the host stopped writing needs a counter that would have seen it
 * write.  Counted only when armed or NS_DETLOG is armed; the default path pays one branch. */
enum { VE_WIT_16A = 0, VE_WIT_20C, VE_WIT_3F00, VE_WIT_IRP, VE_WIT_N };
static std::atomic<uint64_t> g_ve_wit[VE_WIT_N][2];   /* [site][0 = CPU thread, 1 = other] */

static inline void ve_witness(int site)
{
	if (__builtin_expect(g_ve_witness_on, 0))
		g_ve_wit[site][ve_on_cpu() ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
}

/* Push one host event and kick the CPU thread.  The push never drops (a full ring coalesces
 * and counts, ns_ve_ring::fold_overflow); the kick comes AFTER the push, which is what makes
 * a claimed-but-unpublished slot safe (ns_ve_ring contract).  idle_resume wakes a 68k
 * OP_IDLE_TIME idle_wait so the poll happens; it touches no guest state.  `kick` ends a POW
 * nap early (pownap_wait) for the same reason. */
static void ve_push(uint8_t kind, uint64_t payload)
{
	ns_virt_events_rt *st = ns_virt_events_state();
	if (!st->ring.push(kind, payload) &&
	    st->ring.overflow_warned.exchange(1, std::memory_order_relaxed) == 0) {
		fprintf(stderr, "[VIRT-EVENTS] WARNING ring full (%u records, kind %u): coalescing "
		        "instead of dropping -- the effect is kept, its order is not; counted as "
		        "overflowed= in the exit REPORT\n", (unsigned)NS_VE_RING_CAP, (unsigned)kind);
	}
	st->kick.store(1, std::memory_order_release);
	ns_request_cpu_virt_events();
	idle_resume();
}

/* SetInterruptFlag's guest-visible body, split out so the CPU thread can run it (defined
 * beside SetInterruptFlag).  Returns bit0 when 0x3f00+vector was written, bit1 when the
 * host-IRQ assert edge was taken.  cpu_log: write no HOST_* NS_DETLOG record (the caller
 * writes a CPU-ring VEVENT instead). */
static uint32_t set_interrupt_flag_apply(uint32 flag, bool cpu_log);

/*
 * #1950: the GUEST-VISIBLE half of one 60 Hz tick, split out of tick_func so the same code
 * can run on either thread.  Unarmed (NS_VIRT_TICK unset) tick_func calls these pieces in
 * its original order and nothing else calls them, so the default launch executes the same
 * statements in the same order as before the split.  With NS_VIRT_TICK=icount tick_func
 * skips them and ns_virt_tick_cpu_poll() calls them on the CPU thread, at a work-counter
 * deadline.  `on_cpu` only suppresses the NS_DETLOG HOST records these writes used to
 * leave; the CPU-thread caller writes one VTICK CPU record instead.  What stays on the host
 * thread (ADB, PIC vwin replay, disk repair, DEC/deferred-EE backstop kicks, receipts) is
 * listed in ns_virt_tick.h.
 */
	// #269 DIAGNOSTIC rate knob (panel injection-rate scaling test):
	// NS_NW_IRQ_DIV=N delivers the synthetic EXT sources (host 60Hz latch +
	// NS_NW_PIC VIA-T1 tick) only every Nth tick (60/N Hz). The guest Ticks
	// bump [0x16a] and the DEC path are NOT divided, so guest-time progress
	// (Delay loops etc.) is unconfounded — only the EXT injection cadence
	// scales. Default 1 (byte-identical behavior). Read-mostly instrument;
	// not a fix. Tracked #269.
static long tick60_irq_div(void)
{
	static const long s_irq_div = []{
		const char *e = getenv("NS_NW_IRQ_DIV");
		long v = e ? atol(e) : 1L;
		if (v < 1) v = 1;
		if (e) fprintf(stderr, "[269-DIV] NS_NW_IRQ_DIV=%ld (synthetic EXT at %.2f Hz)\n",
		               v, 60.15 / v);
		return v;
	}();
	return s_irq_div;
}

struct Pmu1HzArgs {
	const HostBatterySnapshot *snap;
	bool has_snap;
	bool resync_rtc;
};

static bool battery_throttle_env_allow(void)
{
	static const bool s_allow = []{
		const char *e = getenv("NS_BATTERY_THROTTLE");
		return !(e && strcmp(e, "0") == 0);
	}();
	return s_allow;
}

static void pmu_1hz_via_locked(void *opaque)
{
	const Pmu1HzArgs *args = static_cast<const Pmu1HzArgs *>(opaque);
	if (args->resync_rtc)
		PmuResyncRTC(&newworld_machine.pmu());
	if (args->has_snap)
		PmuNotifyBatteryChange(&newworld_machine.pmu(), *args->snap);
	PmuOneSecTick(&newworld_machine.pmu());
}

// Pseudo Mac 1Hz interrupt, update local time. Returns true when a 0x20c write was made or queued.
static bool tick60_time_1hz(int *tick_counter_p, bool on_cpu)
{
	bool wrote = false;
	int &tick_counter = *tick_counter_p;
	const bool wake_resync =
	    !on_cpu && vm_sleep_resync_time_20c.exchange(false, std::memory_order_acq_rel);
	if (++tick_counter > 60 || wake_resync) {
		tick_counter = 0;
		if (newworld_machine.use_pmu()) {
			struct timespec ws = { 0, 0 }, us = { 0, 0 };
			clock_gettime(CLOCK_REALTIME, &ws);
#if defined(__APPLE__)
			clock_gettime(CLOCK_UPTIME_RAW, &us);
#else
			clock_gettime(CLOCK_MONOTONIC, &us);
#endif
			static int64_t s_prev_wall_s = 0, s_prev_uptime_s = 0;
			const bool resync_rtc = HostBatteryDetectSleepWakeJump(
			    s_prev_wall_s, (int64_t)ws.tv_sec,
			    s_prev_uptime_s, (int64_t)us.tv_sec) || wake_resync;
			s_prev_wall_s = (int64_t)ws.tv_sec;
			s_prev_uptime_s = (int64_t)us.tv_sec;

			/* Under NS_VIRT_TICK=icount (on_cpu), HostBatteryRefresh runs on the host timer
			 * thread so fopen/IOKit never executes inside the CPU retirement loop (§2g). */
			if (!on_cpu)
				HostBatteryRefresh(HostBatteryGlobalStore());
			HostBatterySnapshot snap;
			const bool has_snap = HostBatteryGlobalStore()->Read(&snap);
			g_battery_idle_throttle.store(
			    has_snap && HostBatteryShouldThrottleIdle(
			        true, snap, g_time_scale, battery_throttle_env_allow()),
			    std::memory_order_relaxed);
			Pmu1HzArgs args = { &snap, has_snap, resync_rtc };
			MMIOBusWithRegion(newworld_machine.via().base, pmu_1hz_via_locked, &args);
		}
		const uint32 mac_time = MachineProfileIsNewWorld()
		                      ? (newworld_machine.use_pmu()
		                             ? PmuCurrentMacTime(&newworld_machine.pmu())
		                             : CudaCurrentMacTime(&newworld_machine.cuda()))
		                      : TimerDateTime();
		wrote = true;
		/* #1999 NS_VIRT_EVENTS=cpu: the tick thread queues the write; the CPU thread applies
		 * it (ve_apply) and records it as a CPU-ring VEVENT.  The VALUE is still sampled here,
		 * on host time. */
		if (!on_cpu && ns_virt_events_armed()) {
			ve_push(NS_VE_TIME_20C, mac_time);
			return wrote;
		}
		WriteMacInt32(0x20c, mac_time);
		rtc_note_lowmem_write(mac_time);
		ve_witness(VE_WIT_20C);
		/* #1938 Stage A: host-thread write of low-mem Time (see the 0x16a note). */
		if (!on_cpu && __builtin_expect(ns_detlog_armed(), 0)) {
			uint64_t ord[NS_DETLOG_NORD];
			ns_detlog_read_cpu_ordinals(ord);
			ns_detlog_host(NS_DETLOG_K_HOST_TIME, mac_time, 0, ord);
		}
	}
	return wrote;
}

// Trigger 60Hz interrupt.  Returns true when SetInterruptFlag(INTFLAG_VIA) was called.
static bool tick60_raise_interrupt(bool irq_tick_due)
{
	bool raised = false;
	// M3a Task 5 (tick interplay; M3A-ENTRY-TABLE.md finding 3): on the
	// newworld diagnostic boot this gate reads NK-owned memory - the staged
	// nanokernel parks XLM_IRQ_NEST at 0xFFFFFFFF, so the test below is
	// permanently false and this trigger NEVER fires there. The 60 Hz
	// re-trigger safety net therefore does NOT exist on that boot; the live
	// DEC delivery sources are the EE-edge re-raises (mtmsr/rfi, Task 3) and
	// the scheduler expiry kick (vclk_dec_arm, Task 4.1). Where it DOES fire
	// (paravirtual), HandleInterrupt runs the legacy path unchanged; its
	// newworld keep-set is Ticks-only (Task 2 fences). No code change -
	// the gate is correct as-is for paravirtual.
	/* #284 NS_M18_EXT_VECTOR_GATE (default-OFF): hoisted so it covers BOTH arms.
	 *
	 * It MUST gate the paravirtual arm below too, not just the newworld one. On
	 * newworld, XLM_IRQ_NEST is 0 for the first couple of ticks (the NK only parks
	 * it at 0xFFFFFFFF after cold-init), so the paravirtual arm fires FIRST — and
	 * that is the edge that gets burned: it lands while sdr1==0, the resolver reads
	 * the FORGE KDP (all zeros), STOPs, and the once-per-edge latch never re-arms.
	 * Measured before this hoist: edge #1 at log line 118, "EXT vector is now LIVE"
	 * at line 244 — the drive rang the doorbell 126 lines before the house existed.
	 * Gating only the newworld arm left that early edge intact and changed nothing. */
	static const bool s_ext_vector_gate = []{
		const char *e = getenv("NS_M18_EXT_VECTOR_GATE");
		return e && *e && *e != '0';
	}();
	const bool ext_gate_blocks = s_ext_vector_gate && !SheepNkExtVectorLive();

	if (!ext_gate_blocks && ReadMacInt32(XLM_IRQ_NEST) == 0) {
		SetInterruptFlag(INTFLAG_VIA);
		raised = true;
		TriggerInterrupt();
	} else if (nw_host_irq_on) {
		// s57 fix: NewWorld HOST IRQ 60Hz tick — bypass XLM_IRQ_NEST gate.
		// The NK parks XLM_IRQ_NEST=0xFFFFFFFF permanently after cold-init so
		// the paravirtual gate above never fires, starving the HOST latch after
		// the two pre-cold-init ticks.  For newworld the NK owns EE/CTPR for
		// re-entrancy; XLM_IRQ_NEST is paravirtual-only and must not gate this
		// path.  SetInterruptFlag arms the once-per-edge HOST latch + raises the
		// HOST PIC input; the latch's exchange prevents double-arming when a
		// prior delivery is still pending.
		// [POKE-LEDGER: no new POKE — this is the missing faithful drive of the
		// HOST PIC source; retire when a real VIA T1 free-run is wired (#57).]
		//
		// S62c EVENT-GATE (primary): the host 60Hz edge's SetInterruptFlag side
		// effects perturb the VIA IFR bits the 68k ROM polls during early hardware
		// init (~0x50000560 / Toolbox loop 0x50004xxx), which assume no EXT has
		// arrived yet. Injecting from t=0 floods that window and derails the boot
		// (sticks at 0x50004ab0, program_max=0). So we DON'T inject until the 68k
		// DR has advanced PAST early init (SheepDRPastEarlyInit, set per DR dispatch
		// when r24 leaves the early-ROM region). This is an EVENT, not a wall-clock
		// delay — robust to host speed, and the gate always eventually opens (the
		// boot reaches the Toolbox loop on its own, DEC-driven). Measured: recovers
		// program_max 0 -> 8 with no SIGSEGV. The tick's purpose (wake the parked
		// blue task) only matters AFTER init anyway. NS_NW_HOSTIRQ_START_GATE=N adds
		// an OPTIONAL extra N-tick delay on top (default 0; debug/A-B knob); set
		// NS_NW_HOSTIRQ_NO_EVENT_GATE=1 to fall back to the old t=0 behavior.
		static const bool s_hostirq_no_event = []{
			const char *e = getenv("NS_NW_HOSTIRQ_NO_EVENT_GATE");
			return e && *e && *e != '0';
		}();
		static long s_hostirq_tick = 0;
		static const long s_hostirq_gate = []{
			const char *e = getenv("NS_NW_HOSTIRQ_START_GATE");
			return e ? atol(e) : 0L;
		}();
		/* #284 NS_M18_EXT_VECTOR_GATE (default-OFF): hold the 60Hz EXT drive
		 * until the NK's EXT vector is LIVE at the live KDP.
		 *
		 * MEASURED bug: every EXT edge today fires with sdr1==0, i.e. BEFORE the
		 * NK sets SDR1. The resolver therefore reads the FORGE KDP (0x68ffe000 —
		 * all zeros), calls the vector "uninstalled", and STOPs. The NK publishes
		 * the real vector later at the LIVE KDP (0x1fdfe374 = 0x00f14880) and
		 * NOBODY EVER LOOKS AGAIN: the once-per-edge latch only re-arms via
		 * ClearInterruptFlag(), which only OP_IRQ calls, which only runs if the
		 * EXT was delivered. Deadlock. Measured consequences: edges=1, eois=0,
		 * OP_IRQ reached 0 times, Ticks never incremented by the ROM (hence the
		 * host has to fake it — POKE #19).
		 *
		 * The gate is a REAL machine condition read from the NK's own published
		 * table ("the external-interrupt path is live"), not a forged value. It
		 * is the same shape as the existing SheepDRPastEarlyInit event-gate one
		 * line up — that one exists because injecting too EARLY derails the boot;
		 * this one exists because it still injects too early to be RECEIVED.
		 *
		 * [POKE-LEDGER: NOT a poke — this is the missing precondition on an
		 * existing drive. It is a step toward RETIRING #14/#19, not a new one.] */
		/* #284 diag (bounded, only under the gate): why is the drive not arming? */
		if (s_ext_vector_gate) {
			static int s_dg = 0;
			static bool s_armed_logged = false;
			const bool c_tick = irq_tick_due;
			const bool c_dr   = s_hostirq_no_event || SheepDRPastEarlyInit();
			const bool c_vec  = SheepNkExtVectorLive();
			if (c_tick && c_dr && c_vec && !s_armed_logged) {
				s_armed_logged = true;
				fprintf(stderr, "[EXT-GATE] 60Hz EXT drive ARMED (vector live, DR past early init)\n");
				fflush(stderr);
			} else if (c_tick && !(c_dr && c_vec) && s_dg++ < 6) {
				fprintf(stderr, "[EXT-GATE] drive HELD: dr_past_early=%d vector_live=%d\n",
				        (int)c_dr, (int)c_vec);
				fflush(stderr);
			}
		}
		/* #284: under the gate, the EXT-vector-live condition REPLACES the dead
		 * SheepDRPastEarlyInit() event gate.
		 *
		 * SheepDRPastEarlyInit() has returned a hard 0 since 2026-07-02: its setter
		 * was removed from the probe path (ppc-cpu.cpp:4063 — it only fired when
		 * NS_PROBE_68K was ARMED, so a *diagnostic* was silently gating a *boot*
		 * path). That comment closes with: "If a future host-IRQ-only config needs
		 * an early-init event gate, give it its own per-DR-dispatch hook
		 * (independent of the probe) with its own env opt-in." This is that hook.
		 *
		 * Consequence of the dead gate (MEASURED): this whole arm has been dead
		 * code — the NewWorld 60Hz EXT drive never fired at all. The only EXT edge
		 * in the entire boot is the early PARAVIRTUAL one (before the NK parks
		 * XLM_IRQ_NEST), which lands while sdr1==0 and is thrown away. So there is
		 * no 60Hz interrupt in this machine, and Ticks only advances because a host
		 * thread writes it (POKE #19).
		 *
		 * SheepNkExtVectorLive() is a strictly better condition than the one that
		 * was removed: not "the DR got somewhere" but "the NK has published its EXT
		 * vector", i.e. it can actually RECEIVE the interrupt. Read from the NK's
		 * own table — a machine condition, not a forged value. */
		if (irq_tick_due &&
		    (s_ext_vector_gate ? SheepNkExtVectorLive()
		                       : (s_hostirq_no_event || SheepDRPastEarlyInit())) &&
		    s_hostirq_tick++ >= s_hostirq_gate) {
			SetInterruptFlag(INTFLAG_VIA);
			raised = true;
		}
	}
	return raised;
}

	// S3: synthetic 60Hz VIA T1 tick for the NewWorld HEAVY boot (NS_NW_PIC).
	// The XLM_IRQ_NEST gate above is permanently false there (NK parks it at
	// 0xFFFFFFFF), so the paravirtual path never fires. Without this, the NK
	// spins in PwrIdle (irq_fired=0) because the blue task's MPWaitForEvent
	// never gets a device IRQ to wake it. Lock order: VIA → PIC (correct).
	// [POKE-LEDGER #14: synthetic PIC input; retire-plan = real VIA IER + T1 free-run]
	/* #314 IRP-unification discriminator: the direct source-0x19 drive is a
	 * documented poke (#14), not the VIA device's IRQ output.  Once the complete
	 * live Hnfo is visible, HardwareInit correctly unmasks the real level-sensitive
	 * source and this drive becomes a permanently-held line (no device owns a
	 * matching LowerInput), producing an IACK/EOI storm before ATA init.  Allow an
	 * A/B arm to retire ONLY this synthetic input while retaining the PIC and the
	 * real VIA->PIC edge callback.  Default/unset is byte-for-byte historical.
	 * A truthful permanent retirement still requires a real VIA T1 free-run. */
static bool tick60_synth_pic_enabled(void)
{
	static const bool s_synth_pic_tick = [] {
		const char *e = getenv("NS_M18_SYNTH_PIC_TICK");
		return !(e && *e && *e == '0');
	}();
	return s_synth_pic_tick;
}

// The synthetic PIC source-0x19 tick (poke #14).  Returns true when it was driven.
// #1999: on_cpu false (tick_func) with NS_VIRT_EVENTS=cpu queues the edge instead, so it is
// raised on the CPU thread in the same order as the tick's SetInterruptFlag it follows.
static bool tick60_synth_pic(bool irq_tick_due, bool on_cpu)
{
	if (nw_pic_on && tick60_synth_pic_enabled() && irq_tick_due) {
		if (!on_cpu && ns_virt_events_armed())
			ve_push(NS_VE_SYNTH_PIC, 0);
		else
			MMIOBusWithRegion(OPENPIC_CORE99_BASE, via_tick60_pic_locked, &newworld_machine.openpic());
		return true;
	}
	return false;
}

// Returns true when 0x16a was written.
static bool tick60_bump_ticks(bool on_cpu)
{
	bool bumped = false;
	// #62 NEWWORLD VBL Ticks early-boot fallback (default-ON newworld; opt-out
	// NS_NW_NO_TICK_BUMP=1). ROOT (confirmed by intervention): the boot stalls
	// at program_max=8 in ROM Delay(8) @0x5000b388, which polls the guest Ticks
	// global [0x16a] until it reaches Ticks_start+N. [0x16a] was FROZEN at 1
	// because the faithful VBL Ticks-increment (glue:5244) runs ONLY in the
	// MODE_68K HandleInterrupt case, which the newworld host-irq path bypasses.
	// Real HW increments Ticks on EVERY VBL regardless (glue comment 5238); this
	// is the same host keep-set as glue:5244, just on the newworld 60Hz tick path
	// that lacked it. MEASURED: with this, Delay(8) expires and the boot advances
	// PAST PwrIdle (iRAM 5275M->39M, INTERP pc 0x00f19df8 -> NK scheduler
	// 0x00f22xxx-0x00f24xxx) to a NEW wall (0x680b07f0 ALARM). #373 later
	// measured both host paths overlapping the authentic ROM writer. This and
	// glue's MODE_68K rider now retire together only after paired evidence proves
	// that signature-derived guest instruction is advancing Ticks at 60.15 Hz.
	// OldWorld/paravirtual is unaffected. This rider deliberately does not
	// depend on the synthetic host-IRQ source: exact v02.13 disables that
	// source, and tying the hardware clock to it made a stalled guest unable
	// to restart its own scheduler.
	if (MachineProfileIsNewWorld()) {
		static const bool s_no_tick_bump = []{
			const char *e = getenv("NS_NW_NO_TICK_BUMP");
			return e && *e && *e != '0';
		}();
		if (!s_no_tick_bump &&
		    !__atomic_load_n(&g_exc_consume_stats.ticks_guest_owner,
		                     __ATOMIC_ACQUIRE)) {
			bumped = true;
			/* #1999 NS_VIRT_EVENTS=cpu: queue the delta, not the write.  The tick thread's
			 * read-modify-write of 0x16a races any guest writer of Ticks (a lost update);
			 * applied on the CPU thread it is ordered with the guest's own accesses.
			 * ve_apply re-checks ticks_guest_owner, counts ticks_unix60 and logs a VEVENT. */
			if (!on_cpu && ns_virt_events_armed()) {
				ve_push(NS_VE_TICKS_16A, g_time_scale);
				return bumped;
			}
			// Keep the host 60 Hz IRQ/input loop real. Only the guest clock
			// count is dilated; this does not manufacture slot-VBL events.
			WriteMacInt32(0x16a, ReadMacInt32(0x16a) + g_time_scale);
			ve_witness(VE_WIT_16A);
			/* #1938 Stage A: a host-thread write into guest Ticks at a host-chosen
			 * instruction boundary; logged (value written, approximate CPU ordinal) so a
			 * divergence can be read against it.  Observe-only. */
			if (!on_cpu && __builtin_expect(ns_detlog_armed(), 0)) {
				uint64_t ord[NS_DETLOG_NORD];
				ns_detlog_read_cpu_ordinals(ord);
				ns_detlog_host(NS_DETLOG_K_HOST_TICKS, ReadMacInt32(0x16a), 0, ord);
			}
			__atomic_fetch_add(&g_exc_consume_stats.ticks_unix60,
			                   g_time_scale, __ATOMIC_RELAXED);
		}
	}
	return bumped;
}

/* #2604: see the declaration beside g_tick_thread_wakes.  Called on the CPU thread from the
 * [HB] heartbeat (every 10 s, then 60 s); every read is a plain load of a counter or flag
 * another thread owns, so the snapshot is not atomic as a whole -- a wake landing between
 * two reads shifts one field by one, which the classifier tolerates (it only asks "moved or
 * not" across a 10 s window). */
extern "C" void SheepTickLiveSample(uint32_t *ticks, uint64_t *wakes, uint64_t *bumps,
                                    int *owner_guest, int *inhibited)
{
	*ticks = ReadMacInt32(0x16a);
	*wakes = __atomic_load_n(&g_tick_thread_wakes, __ATOMIC_RELAXED);
	*bumps = __atomic_load_n(&g_exc_consume_stats.ticks_unix60, __ATOMIC_RELAXED);
	*owner_guest = __atomic_load_n(&g_exc_consume_stats.ticks_guest_owner, __ATOMIC_ACQUIRE) != 0;
	*inhibited = tick_inhibit.load(std::memory_order_acquire) ? 1 : 0;
}

/* ---- #1950 NS_VIRT_TICK=icount: the CPU-thread side ----------------------------------
 * Contract and blind spots: ns_virt_tick.h.  Everything below runs on the CPU thread,
 * except the init (main thread, before the tick thread and the CPU start) and the exit
 * report. */
static int vt_tick_counter_1hz = 0;   /* tick60_time_1hz's counter when the CPU owns the tick */
static int64 vt_ticks = 0;            /* delivered ticks, for NS_NW_IRQ_DIV like tick_func's `ticks` */

static uint64 vt_host_now_us(void)
{
	/* CLOCK_MONOTONIC, the clock pownap_wait reads, so its pacing ceiling compares like with
	 * like.  Used ONLY for that ceiling; nothing here feeds the counter. */
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64)ts.tv_sec * 1000000ull + (uint64)ts.tv_nsec / 1000ull;
}

/* ---- #2003 NS_GUEST_CAP: end the run at a guest-time point ------------------------------
 * Grammar, units and what each unit does NOT measure: ns_guest_cap.h.  Two check sites, one
 * per unit, each on the thread that owns the value it compares:
 *   ticks  tick_func (host tick thread), every wake, reads Ticks at 0x16a.  Resolution: one
 *          tick-thread wake (<= ~16.6 ms host, or ~1 ms when NS_GUEST_CLOCK paces the loop)
 *          plus the CPU unwind, so the guest may run a tick or two PAST the cap before it
 *          stops.  The REACHED line prints the value actually observed.
 *   work   ns_virt_tick_cpu_poll (CPU thread), at each NS_VIRT_TICK deadline poll, reads the
 *          counter it owns: the stop is at the first deadline poll with work >= cap, a point
 *          fixed by the executed path (so two arms that have not diverged stop at the same
 *          work value).  Needs NS_VIRT_TICK=icount; refused without it.
 * The stop is the existing clean CPU unwind (RequestHostForceQuit, the NS_DETLOG budget's
 * route), so atexit dumps (NS_EXIT_RAMDUMP, NS_DETLOG, [VIRT-TICK] REPORT) still run.
 * NOT a score and NOT a timeout: it only fixes WHERE the run ends.  A launcher's wall timeout
 * stays as the backstop, and a run it ends is still censored by that launcher's policy. */
static int g_gcap_kind = NS_GUEST_CAP_NONE;     /* set once on the main thread before threads */
static uint64 g_gcap_value = 0;
static int g_gcap_reached = 0;                  /* first reacher wins (CAS) */
static uint64 g_gcap_last_ticks = 0;            /* tick thread's last 0x16a read (report only) */

static void gcap_fire(const char *where, uint64 ticks, uint64 work, int work_counting)
{
	int expected = 0;
	if (!__atomic_compare_exchange_n(&g_gcap_reached, &expected, 1, false, __ATOMIC_ACQ_REL,
	                                 __ATOMIC_ACQUIRE))
		return;
	char workbuf[32];
	if (work_counting)
		snprintf(workbuf, sizeof workbuf, "%llu", (unsigned long long)work);
	else
		snprintf(workbuf, sizeof workbuf, "-");
	fprintf(stderr, "[GUEST-CAP] REACHED kind=%s cap=%llu ticks16a=%llu work=%s thread=%s; "
	        "requesting clean stop (this ends the run at a GUEST point; it is not a score)\n",
	        ns_guest_cap_kind_name(g_gcap_kind), (unsigned long long)g_gcap_value,
	        (unsigned long long)ticks, workbuf, where);
	fflush(stderr);
	RequestHostForceQuit();
}

/* tick_func, every wake.  One predicted branch when unarmed. */
static inline void ns_guest_cap_tick_check(void)
{
	if (__builtin_expect(g_gcap_kind != NS_GUEST_CAP_TICKS, 1))
		return;
	const uint64 t = ReadMacInt32(0x16a);
	__atomic_store_n(&g_gcap_last_ticks, t, __ATOMIC_RELAXED);
	if (!__atomic_load_n(&g_gcap_reached, __ATOMIC_RELAXED) &&
	    ns_guest_cap_reached(t, g_gcap_value)) {
		/* work here is a cross-thread read of a CPU-thread counter: approximate, report
		 * only (the ns_virt_tick_rt contract). */
		const ns_virt_tick_rt *s = ns_virt_tick_state();
		gcap_fire("tick", t, s->work, s->counting);
	}
}

static void ns_guest_cap_report(void)
{
	const ns_virt_tick_rt *s = ns_virt_tick_state();
	char workbuf[32], ticksbuf[32];
	if (s->counting)
		snprintf(workbuf, sizeof workbuf, "%llu", (unsigned long long)s->work);
	else
		snprintf(workbuf, sizeof workbuf, "-");
	/* No guest-memory read at exit (RAM may already be torn down): the tick thread's last
	 * observation, or "-" when the ticks check never ran. */
	if (g_gcap_kind == NS_GUEST_CAP_TICKS)
		snprintf(ticksbuf, sizeof ticksbuf, "%llu",
		         (unsigned long long)__atomic_load_n(&g_gcap_last_ticks, __ATOMIC_RELAXED));
	else
		snprintf(ticksbuf, sizeof ticksbuf, "-");
	/* reached=0 at exit means something ELSE ended the run (the guest, a fault, a launcher's
	 * wall SIGTERM with NS_TERM_DUMP): the cap did not decide this run's end. */
	fprintf(stderr, "[GUEST-CAP] REPORT kind=%s cap=%llu reached=%d last_ticks16a=%s "
	        "work=%s\n", ns_guest_cap_kind_name(g_gcap_kind),
	        (unsigned long long)g_gcap_value, __atomic_load_n(&g_gcap_reached, __ATOMIC_ACQUIRE),
	        ticksbuf, workbuf);
	fflush(stderr);
}

void ns_guest_cap_init_from_env(void)
{
	const char *env = getenv("NS_GUEST_CAP");
	int kind = NS_GUEST_CAP_NONE;
	uint64_t value = 0;
	const int r = ns_guest_cap_parse(env, NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_TICKS) |
	                                      NS_GUEST_CAP_ALLOW(NS_GUEST_CAP_WORK),
	                                 NS_GUEST_CAP_NONE, &kind, &value);
	if (r < 0) {
		fprintf(stderr, "[GUEST-CAP] FATAL NS_GUEST_CAP=%s is not ticks:<n> or work:<n> "
		        "(n a positive integer) -- refusing to guess\n", env);
		fflush(stderr);
		exit(2);
	}
	if (r == 0)
		return;
	if (kind == NS_GUEST_CAP_WORK && !ns_virt_tick_armed()) {
		fprintf(stderr, "[GUEST-CAP] FATAL NS_GUEST_CAP=%s needs the #1950 work counter, "
		        "which counts only under NS_VIRT_TICK=icount (#1978); it is not counting, so "
		        "the cap could never be reached -- refusing\n", env);
		fflush(stderr);
		exit(2);
	}
	g_gcap_kind = kind;
	g_gcap_value = value;
	atexit(ns_guest_cap_report);
	if (kind == NS_GUEST_CAP_WORK)
		fprintf(stderr, "[GUEST-CAP] ARMED kind=work cap=%llu (checked on the CPU thread at each "
		        "NS_VIRT_TICK deadline poll, units_per_tick=%llu: stops at the first poll with "
		        "work >= cap)\n", (unsigned long long)value,
		        (unsigned long long)ns_virt_tick_state()->units);
	else
		fprintf(stderr, "[GUEST-CAP] ARMED kind=ticks cap=%llu (Ticks at 0x16a, read by the tick "
		        "thread each wake; may overshoot by a tick or two; only as load-independent as "
		        "the clock driving Ticks)\n", (unsigned long long)value);
	fflush(stderr);
}

static void ns_virt_tick_report(void)
{
	const ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->armed)
		return;
	/* The in-band witness: the counter must equal the sum of its lanes plus warps (a lane
	 * that bypassed ns_virt_tick_add would break it), and a nonzero `delivered` shows the
	 * CPU-thread body actually ran.  delivered=0 on an armed run means NO TICK, not "quiet". */
	/* #1999 follow-up: on the timeout path this runs on the NS_TERM_DUMP drain thread while
	 * the CPU thread still executes, so read the counter with ns_virt_tick_stable_read (see its
	 * WHY: a single read can land between the JIT's lane and work stores and report a false
	 * +1).  sum_check=MISMATCH now means a STABLE read disagreed, i.e. a real accounting error;
	 * UNSTABLE means no quiescent read was obtained, which is NOT a mismatch. */
	uint64_t rd_work = 0, rd_sum = 0;
	unsigned rd_stable_disagree = 0;
	const unsigned RD_TRIES = 100000u;
	const unsigned rd_tries = ns_virt_tick_stable_read(s, RD_TRIES, &rd_work, &rd_sum,
	                                                   &rd_stable_disagree);
	const char *sum_verdict = rd_tries ? "OK"
	                        : rd_stable_disagree == RD_TRIES ? "MISMATCH" : "UNSTABLE";
	fprintf(stderr, "[VIRT-TICK] REPORT work=%llu units_per_tick=%llu deadlines=%llu "
	        "delivered=%llu inhibited=%llu spurious=%llu warps=%llu warp_units=%llu "
	        "lanes jit-body=%llu cached-blk=%llu ijit=%llu interp-insn=%llu sum_check=%s "
	        "read_tries=%u\n",
	        (unsigned long long)rd_work, (unsigned long long)s->units,
	        (unsigned long long)s->consumed, (unsigned long long)s->delivered,
	        (unsigned long long)s->inhibited, (unsigned long long)s->spurious,
	        (unsigned long long)s->warps, (unsigned long long)s->warp_units,
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_JIT],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_CACHED],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_IJIT],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_INTERP],
	        sum_verdict, rd_tries);
	if (s->delivered == 0)
		fprintf(stderr, "[VIRT-TICK] WARNING armed but NO tick was delivered on the CPU thread "
		        "(work=%llu): the host thread did not deliver them either, so this run had no "
		        "60 Hz tick from either source\n", (unsigned long long)s->work);
	fflush(stderr);
}

/* #1999 follow-up: the counter at a boot milestone ([SYSV], [READY]), printed on the CPU
 * thread (emul_op.cpp), so it is exact.  WHY: the exit REPORT covers the whole run, and a run
 * that idles for minutes after [READY] can differ from a control by 20x there while matching
 * it to [READY]; comparing work-to-[READY] needs a reading AT [READY].  Diagnostic only. */
void ns_virt_tick_milestone(const char *name)
{
	const ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->armed)
		return;
	const ns_virt_events_rt *st = ns_virt_events_state();
	fprintf(stderr, "[VIRT-TICK] when=%s work=%llu deadlines=%llu warps=%llu warp_units=%llu "
	        "jit-body=%llu cached-blk=%llu interp-insn=%llu timer_taken=%llu "
	        "ve_timer_fires=%llu ve_empty_services=%llu ve_nap_timer_steps=%llu\n", name,
	        (unsigned long long)s->work, (unsigned long long)s->consumed,
	        (unsigned long long)s->warps, (unsigned long long)s->warp_units,
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_JIT],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_CACHED],
	        (unsigned long long)s->lane[NS_VIRT_TICK_LANE_INTERP],
	        (unsigned long long)s->timer_taken, (unsigned long long)st->timer_fires,
	        (unsigned long long)st->timer_empty_services,
	        (unsigned long long)st->nap_timer_steps);
	fflush(stderr);
}

void ns_virt_tick_init_from_env(void)
{
	const char *mode = getenv("NS_VIRT_TICK");
	const char *units_env = getenv("NS_VIRT_TICK_UNITS");
	const enum ns_virt_tick_parse_result m = ns_virt_tick_parse_mode(mode);
	if (m == NS_VIRT_TICK_INVALID) {
		fprintf(stderr, "[VIRT-TICK] FATAL NS_VIRT_TICK=%s is not recognised (only 'icount'; "
		        "unset, 'off' or '0' mean the host tick thread) -- refusing to guess\n", mode);
		exit(2);
	}
	uint64_t units = ns_virt_tick_default_units();
	const enum ns_virt_tick_parse_result u = ns_virt_tick_parse_units(units_env, &units);
	if (u == NS_VIRT_TICK_INVALID) {
		fprintf(stderr, "[VIRT-TICK] FATAL NS_VIRT_TICK_UNITS=%s is not a whole number in "
		        "[1, %llu]\n", units_env, (unsigned long long)NS_VIRT_TICK_UNITS_MAX);
		exit(2);
	}
	if (m != NS_VIRT_TICK_ARMED) {
		if (u == NS_VIRT_TICK_ARMED)
			fprintf(stderr, "[VIRT-TICK] NOTE NS_VIRT_TICK_UNITS is set but NS_VIRT_TICK is "
			        "not 'icount': ignored, the host tick thread drives the tick\n");
		return;
	}
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->units = units;
	s->tick_deadline = ns_virt_tick_next_deadline(0, units);
	s->dec_deadline = UINT64_MAX;
	ns_virt_tick_rearm(s);
	s->armed = 1;
	s->counting = 1;   /* the lanes count; NS_GUEST_CLOCK=work may also read them (#1981) */
	atexit(ns_virt_tick_report);
	fprintf(stderr, "[VIRT-TICK] ARMED mode=icount units_per_tick=%llu (%s; nominal %.2f Hz "
	        "per %llu units = one NOMINAL GUEST SECOND, not wall time).  The CPU thread "
	        "delivers the 60 Hz interrupt raise, 0x16a, 0x20c and the synthetic PIC tick; "
	        "DEC/TB (unless NS_VIRT_TB=icount), pump timers, HLE Time Manager, ADB, audio and display stay host-paced.\n",
	        (unsigned long long)units, u == NS_VIRT_TICK_ARMED ? "NS_VIRT_TICK_UNITS" : "default",
	        (double)NS_VIRT_TICK_NOMINAL_HZ_MILLI / 1000.0,
	        (unsigned long long)(units * NS_VIRT_TICK_NOMINAL_HZ_MILLI / 1000ull));
	fflush(stderr);
}

/* #1950 increment 2: a DEC work deadline reached, on the CPU thread.  The same two steps the
 * pump's one-shot callback (vclk_dec_arm) performs -- latch through the generation CAS, then
 * kick the CPU if the condition is pending -- at the first poll after the unit that crossed
 * the deadline, instead of at a host-timed pump wake.  Returns what happened, for the record:
 * bit0 this call latched the condition, bit1 DEC pending after it, bit2 kicked. */
static uint32_t vt_dec_take(ns_virt_tick_rt *s)
{
	const uint32_t gen = s->dec_gen;
	s->dec_deadline = UINT64_MAX;   /* one-shot, like the host timer it replaces */
	s->dec_taken++;
	uint32_t what = 0;
	/* A lazy mfspr DEC read at or past the same work value may already have latched it (the
	 * read-side check and this deadline are the same predicate, see ns_virt_tick.h); then
	 * the CAS fails here, exactly as a late host one-shot's did. */
	const bool fired = VirtClockDECExpire(&g_virt_clock, gen);
	if (fired) { s->dec_fired++; what |= 1u; }
	if (MachineProfileIsNewWorld() && VirtClockDECPending(&g_virt_clock)) {
		what |= 2u;
		const bool owned_kick = fired &&
		        VirtClockDECPendingGeneration(&g_virt_clock) == gen;
		if (owned_kick)
			VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, false);
		TriggerInterrupt();
		if (owned_kick)
			VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, true);
		s->dec_kicks++;
		what |= 4u;
	}
	return what;
}

extern "C" int ns_virt_tick_cpu_poll(uint32_t pc, const uint32_t *gpr)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->armed)
		return 0;
	if (s->work < s->deadline) {
		/* The bit is set only at a crossing, so this should stay 0; counted rather than
		 * assumed. */
		s->spurious++;
		return 0;
	}
	/* #2003 NS_GUEST_CAP=work:N: compared here, on the counter's owning thread, at a poll the
	 * executed path decides (see the NS_GUEST_CAP block beside ns_virt_tick_report). */
	if (__builtin_expect(g_gcap_kind == NS_GUEST_CAP_WORK, 0) &&
	    !__atomic_load_n(&g_gcap_reached, __ATOMIC_RELAXED) &&
	    ns_guest_cap_reached(s->work, g_gcap_value))
		gcap_fire("cpu", ReadMacInt32(0x16a), s->work, 1);
	/* #2000 NS_VIRT_EVENTS=cpu: the scheduler deadline, ahead of DEC and tick in a fixed
	 * order (the tie is decided by the path, not by a host thread).  One-shot like the DEC:
	 * cleared, then ns_virt_events_cpu_timer_deadline services the heap and sets the next one
	 * strictly ahead of `work`, so this can never re-enter at the same poll.  Unarmed events,
	 * timer_armed is 0 and this is skipped. */
	if (s->timer_armed && s->work >= s->timer_deadline) {
		s->timer_deadline = UINT64_MAX;
		s->timer_taken++;
		ns_virt_tick_rearm(s);
		ns_virt_events_cpu_timer_deadline(pc, gpr);
	}
	/* #1950 increment 2: the DEC deadline first when both are due at one poll (a fixed order,
	 * so the tie is decided by the path, not by which host thread won).  Unarmed TB,
	 * dec_deadline stays UINT64_MAX and this is skipped. */
	if (s->tb_armed && s->work >= s->dec_deadline) {
		const uint32_t dwhat = vt_dec_take(s);
		if (__builtin_expect(ns_detlog_armed(), 0)) {
			uint64_t ord[NS_DETLOG_NORD];
			ns_detlog_read_cpu_ordinals(ord);
			ns_detlog_cpu(NS_DETLOG_K_VDEC, pc, s->work,
			              ((uint32_t)s->dec_taken & 0xffffffu) | (dwhat << 24),
			              ns_detlog_reghash(gpr), ord);
		}
		if (s->dec_taken <= 4) {
			fprintf(stderr, "[VIRT-TB] DEC deadline #%llu taken on CPU thread pc=%08x "
			        "work=%llu gen=%u latched=%u pending=%u kicked=%u\n",
			        (unsigned long long)s->dec_taken, (unsigned)pc,
			        (unsigned long long)s->work, (unsigned)s->dec_gen, dwhat & 1u,
			        (dwhat >> 1) & 1u, (dwhat >> 2) & 1u);
		}
		ns_virt_tick_rearm(s);
	}
	if (s->work < s->tick_deadline)
		return s->work >= s->deadline ? 1 : 0;
	s->consumed++;
	s->tick_deadline = ns_virt_tick_next_deadline(s->consumed, s->units);
	ns_virt_tick_rearm(s);
	/* #1950 increment 2: tick_func's #436 retry ("a DEC expiry is level-latched, but its kick
	 * runs once; if that poll lands with MSR[EE] clear the latch must be re-presented") runs
	 * here, at the tick DEADLINE, instead of at the host tick -- otherwise a host thread
	 * would still choose the boundary at which a held-off DEC is re-polled.  Same condition,
	 * same kick, same 60.15 Hz cadence, now in work time.  Unarmed TB: tick_func keeps it. */
	if (s->tb_armed && MachineProfileIsNewWorld() && VirtClockDECPending(&g_virt_clock)) {
		s->dec_backstop++;
		TriggerInterruptBackstop(NsWp3Backstop::icount_dec);
	}
	uint32_t what = 0;
	/* tick_func skips the whole body while tick_inhibit is set (it does not even count the
	 * tick).  Mirror that: the deadline is taken, so work does not pile up behind it, but no
	 * guest-visible write happens and the NS_NW_IRQ_DIV phase does not advance. */
	if (tick_inhibit.load(std::memory_order_acquire)) {
		s->inhibited++;
		what |= 1u << 4;
	} else {
		vt_ticks++;
		const bool irq_tick_due = (vt_ticks % tick60_irq_div()) == 0;
		/* Same four pieces, same relative order as tick_func's unarmed path. */
		if (tick60_time_1hz(&vt_tick_counter_1hz, true)) what |= 1u << 0;
		if (tick60_raise_interrupt(irq_tick_due))        what |= 1u << 1;
		if (tick60_synth_pic(irq_tick_due, true))        what |= 1u << 2;
		if (tick60_bump_ticks(true))                     what |= 1u << 3;
		s->delivered++;
		s->last_host_us = vt_host_now_us();
	}
	if (__builtin_expect(ns_detlog_armed(), 0)) {
		uint64_t ord[NS_DETLOG_NORD];
		ns_detlog_read_cpu_ordinals(ord);
		ns_detlog_cpu(NS_DETLOG_K_VTICK, pc, s->work,
		              ((uint32_t)s->consumed & 0xffffffu) | (what << 24),
		              ns_detlog_reghash(gpr), ord);
	}
	/* The first few deliveries are the in-band witness that this path ran on the CPU
	 * thread; bounded so a long run does not flood the log. */
	if (s->consumed <= 4) {
		fprintf(stderr, "[VIRT-TICK] deadline #%llu taken on CPU thread pc=%08x work=%llu "
		        "time20c=%u raise=%u synthpic=%u ticks16a=%u inhibited=%u\n",
		        (unsigned long long)s->consumed, (unsigned)pc, (unsigned long long)s->work,
		        what & 1u, (what >> 1) & 1u, (what >> 2) & 1u, (what >> 3) & 1u,
		        (what >> 4) & 1u);
	}
	return s->work >= s->deadline ? 1 : 0;
}

extern "C" int ns_virt_tick_cpu_nap_warp(void)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->armed)
		return 0;
	const uint64_t to = ns_virt_tick_warp_target(s->work, s->deadline);
	if (to != s->work) {
		s->warps++;
		/* #1950 increment 2: s->deadline is min(tick, DEC), so an idle guest waiting for its
		 * DEC is warped straight to the DEC deadline rather than to the next tick. */
		if (s->tb_armed && s->dec_deadline < s->tick_deadline)
			s->dec_warps++;
		s->warp_units += to - s->work;
		s->work = to;
	}
	return s->work >= s->deadline ? 1 : 0;
}

/* ---- #1950 increment 2: NS_VIRT_TB=icount, TB and DEC on the work counter ----------------
 * Contract, rate and rounding: ns_virt_tick.h ("increment 2") and virt_clock.h (work_src).
 * Pieces here: the VirtClock DEC-write hook that sets the work deadline (CPU thread, called
 * from VirtClockWriteDEC), the env/arming, and the [VIRT-TB] receipt. */
static void vt_dec_arm_work(void *, uint64_t work_deadline, uint32_t gen)
{
	/* CPU thread only (VirtClockWriteDEC runs there), the counter's single writer.  A new
	 * write replaces the pending deadline outright -- the work-time equivalent of the host
	 * path's cancel-then-arm; the old generation's CAS would fail anyway.  The deadline is
	 * strictly ahead of `work` (write TB + v + 1 > floor(work * num/den), rounded UP), so the
	 * crossing is always taken by a later unit's compare, in every lane. */
	ns_virt_tick_rt *s = ns_virt_tick_state();
	s->dec_deadline = work_deadline;
	s->dec_gen = gen;
	s->dec_arms++;
	ns_virt_tick_rearm(s);
}

static void ns_virt_tb_report(void)
{
	const ns_virt_tick_rt *s = ns_virt_tick_state();
	if (!s->tb_armed)
		return;
	/* In-band witnesses: dec_taken counts deadlines reached ON THE CPU THREAD (nonzero means
	 * the one-shot really was replaced, since the host one-shot is never armed here), and
	 * tb_reads says the guest observed the work timebase at all.  dec_taken=0 with
	 * dec_arms>0 means every DEC was overwritten before expiring, NOT that DEC never fired
	 * (a lazy read can also latch; see dec_expiries in [VCLK]). */
	fprintf(stderr, "[VIRT-TB] REPORT work=%llu raw_tb=%llu tb_reads=%llu dec_arms=%llu "
	        "dec_taken=%llu dec_fired=%llu dec_kicks=%llu dec_backstop=%llu dec_warps=%llu "
	        "pending_deadline=%s\n",
	        (unsigned long long)s->work,
	        (unsigned long long)ns_virt_tb_from_work(s->work, g_virt_clock.work_tb_num,
	                                                 g_virt_clock.work_tb_den),
	        (unsigned long long)g_virt_clock.tb_reads,
	        (unsigned long long)s->dec_arms, (unsigned long long)s->dec_taken,
	        (unsigned long long)s->dec_fired, (unsigned long long)s->dec_kicks,
	        (unsigned long long)s->dec_backstop, (unsigned long long)s->dec_warps,
	        s->dec_deadline == UINT64_MAX ? "none" : "armed");
	fflush(stderr);
}

void ns_virt_tb_init_from_env(void)
{
	const char *mode = getenv("NS_VIRT_TB");
	const enum ns_virt_tick_parse_result m = ns_virt_tb_parse_mode(mode);
	if (m == NS_VIRT_TICK_INVALID) {
		fprintf(stderr, "[VIRT-TB] FATAL NS_VIRT_TB=%s is not recognised (only 'icount'; "
		        "unset, 'off' or '0' mean the host timebase) -- refusing to guess\n", mode);
		exit(2);
	}
	if (m != NS_VIRT_TICK_ARMED)
		return;
	/* Each refusal below exits rather than running the host timebase: a caller who set
	 * NS_VIRT_TB=icount and got host TB/DEC would score a determinism pair on the wrong arm. */
	if (!ns_virt_tick_armed()) {
		fprintf(stderr, "[VIRT-TB] FATAL NS_VIRT_TB=icount needs NS_VIRT_TICK=icount (it uses "
		        "that switch's work counter, spcflag and nap warp) -- refusing\n");
		exit(2);
	}
	{
		const char *e = getenv("NS_M18_DEC_60HZ");
		if (e && *e && *e != '0') {
			/* That knob clamps the HOST one-shot, which this switch does not arm.
			 * Honouring neither silently would be a forged arm. */
			fprintf(stderr, "[VIRT-TB] FATAL NS_M18_DEC_60HZ clamps the host DEC one-shot, "
			        "which NS_VIRT_TB=icount replaces -- the two cannot be combined\n");
			exit(2);
		}
	}
	ns_virt_tick_rt *s = ns_virt_tick_state();
	uint64_t num = 0, den = 0;
	if (!ns_virt_tb_rate((uint64_t)TimebaseSpeed, s->units, &num, &den) ||
	    !VirtClockUseWorkTimebase(&g_virt_clock, &s->work, num, den, vt_dec_arm_work)) {
		fprintf(stderr, "[VIRT-TB] FATAL could not switch VirtClock to the work timebase "
		        "(TimebaseSpeed=%lld units_per_tick=%llu tb_reads=%llu mfspr_dec=%llu "
		        "mtspr_dec=%llu tb_writes=%llu): the clock was already observed or the rate "
		        "is zero\n", (long long)TimebaseSpeed, (unsigned long long)s->units,
		        (unsigned long long)g_virt_clock.tb_reads,
		        (unsigned long long)g_virt_clock.mfspr_dec_reads,
		        (unsigned long long)g_virt_clock.mtspr_dec_writes,
		        (unsigned long long)g_virt_clock.tb_writes);
		exit(2);
	}
	s->dec_deadline = UINT64_MAX;
	s->tb_armed = 1;
	ns_virt_tick_rearm(s);
	atexit(ns_virt_tb_report);
	fprintf(stderr, "[VIRT-TB] ARMED mode=icount TB = floor(work x %llu / %llu) + offset "
	        "(%.4f TB ticks per unit; %lld TB Hz per %llu units = one NOMINAL GUEST SECOND, not "
	        "wall time), TB origin 0.  DEC counts down on the raw work TB; its expiry is a work "
	        "deadline taken on the CPU thread (the host one-shot is not armed); naps warp to "
	        "min(tick, DEC) deadline.  STILL HOST-PACED: %s"
	        "tick_func's deferred-EE backstop, ADB, audio, display.%s%s\n",
	        (unsigned long long)num, (unsigned long long)den, (double)num / (double)den,
	        (long long)TimebaseSpeed, (unsigned long long)(s->units * NS_VIRT_TICK_NOMINAL_HZ_MILLI / 1000ull),
	        g_virt_clock_work
	            ? "(VirtClockNowNS is ON the work counter: NS_VIRT_CLOCK=icount, see [VIRT-CLOCK]) "
	            : "VirtClockNowNS and everything on it (VIA timers, pump device timers, "
	              "Microseconds, 0x20c value, HLE Time Manager), ",
	        !ns_guest_clock_armed() ? "" :
	        g_gclk.mode == GUEST_CLOCK_MODE_WORK
	            ? "  NS_GUEST_CLOCK=work is also armed, in its NOMINAL composition: VirtClockNowNS "
	              "is the same work counter at the same rate (every lane and the nap warp at one "
	              "weight, idle not credited), so VIA/pump/Microseconds/TM and TB/DEC advance "
	              "together (#1981)."
	            : g_gclk.mode == GUEST_CLOCK_MODE_CLAMP
	            ? "  NS_GUEST_CLOCK=clamp is also armed: it paces "
	              "VirtClockNowNS (VIA, pump timers, Microseconds, 0x20c, TM); "
	              "TB/DEC follow the work counter, not it."
	            : "  NS_GUEST_CLOCK=cpu is also armed: it paces "
	              "VirtClockNowNS (VIA, pump timers, Microseconds, 0x20c, TM); "
	              "TB/DEC follow the work counter, not it.",
	        g_time_scale > 1 ? "  NS_TIME_SCALE>1 applies to VirtClockNowNS only, NOT to the "
	                           "work TB/DEC." : "");
	fflush(stderr);
}

/* #1981 NS_GUEST_CLOCK=cpu: tick_func's clock.  Unarmed: host GetTicks_usec(), exactly as
 * before.  Armed: the paced guest clock's published value (unscaled, the same relationship to
 * NS_TIME_SCALE that the unarmed host tick has -- the scale still applies only below
 * VirtClock).  WHY: tick_func is the one guest-visible producer outside the VirtClock seam
 * (60 Hz interrupt, 0x16a, 0x20c cadence, ADB autopoll, the DEC/deferred-EE backstop kicks).
 * Left on host time it would keep delivering ticks through a host stall that the rest of
 * the guest's clocks no longer see. */
static inline uint64 tick_clock_us(bool paced)
{
	if (!paced)
		return GetTicks_usec();
	/* Under mode=clamp + NS_GCLK_IDLE_RELAX, read the idle-projected guest clock
	 * so tick_sleep_paced_until and 60 Hz pacing do not observe a stale published_ns
	 * while the heartbeat thread is parked and OHCI is quiet-batched. */
	const uint64_t ns = (g_gclk_idle_relax && g_gclk.mode == GUEST_CLOCK_MODE_CLAMP)
		? GuestClockReadPublishedAt(&g_gclk, gclk_wall_ns_pub())
		: GuestClockReadPublished(&g_gclk);
	return ns / 1000ull;
}

/* #1981: sleep until the paced guest clock reaches `target_us`.  Sleeps the wall remainder
 * in slices of at most 1 ms and re-checks guest time after each: guest time never runs
 * faster than wall, so a wall-length sleep can never overshoot a guest deadline by more than
 * one slice, while a stalled guest clock simply keeps this loop waiting.  Each slice also
 * raises SPCFLAG_CPU_CLOCK_CHECKPOINT: this loop IS the ~1 kHz checkpoint driver the design
 * asks for (the pump sleeps up to 10 ms, the tick itself is 60 Hz).  NOT a guarantee: if this
 * thread is starved, checkpoints are too (the CPU thread's inline checkpoint at the
 * interpolation cap is the backstop; [GCLK] max_checkpoint_gap_ms and gap_hist measure it). */
static void tick_sleep_interruptible_us(int64_t usec)
{
	if (usec <= 0)
		return;
	pthread_mutex_lock(&tick_thread_mtx);
	if (!tick_thread_cancel.load(std::memory_order_acquire))
		cond_timedwait_rel_ns(&tick_thread_cv, &tick_thread_mtx, (uint64_t)usec * 1000ull);
	pthread_mutex_unlock(&tick_thread_mtx);
}

static void tick_sleep_paced_until(uint64 target_us)
{
	const bool clamp_relax = g_gclk_idle_relax && g_gclk.mode == GUEST_CLOCK_MODE_CLAMP;
	for (;;) {
		if (ns_vm_sleep_is_active() || tick_thread_cancel.load(std::memory_order_acquire))
			return;
		const bool cpu_idle = clamp_relax && GuestClockIsIdle(&g_gclk);
		if (!cpu_idle)
			ns_request_cpu_clock_checkpoint();
		const uint64 now = tick_clock_us(true);
		if (now >= target_us || tick_thread_cancel.load(std::memory_order_acquire) ||
		    ns_vm_sleep_is_active())
			return;
		const uint64 d = target_us - now;
		const uint64 cap = cpu_idle ? 16625ull : 1000ull;
		tick_sleep_interruptible_us((int64_t)(d < cap ? d : cap));
	}
}

void *tick_func(void *arg)
{
	ns_thread_qos_apply("tick", NS_QOS_USER_INTERACTIVE); // #1990: wake latency is guest-visible; WHY in ns_thread_qos.h
	int tick_counter = 0;
	/* #1981: constant for the thread's life (armed in VirtClockInitHost, before this thread). */
	const bool gclk_paced = ns_guest_clock_armed();
	uint64 start = tick_clock_us(gclk_paced);
	int64 ticks = 0;
	uint64 next = start;
	/* #1938 clamp default: which clock the ADB autopoll deadline lives in.  Under clamp the
	 * guest clock IS wall time except across whole-process freezes, so the paced schedule
	 * bought nothing for ADB and cost latency: tick_sleep_paced_until() wakes on the CPU
	 * thread's PUBLISHED clock, in 1 ms slices, so every poll ran up to a slice plus the
	 * publish lag late.  Measured (PR #2073): mean TALK-R0 drain age 5.61/5.29 ms on the host
	 * clock vs 7.85/7.19 ms under clamp.  Real Cuda autopolls on its own crystal, not on
	 * guest CPU progress, so host time is the faithful domain for this device timer under a
	 * wall-based clock.  cpu/work keep the paced schedule on purpose: there guest time is
	 * NOT wall time, and ADB must slow with the guest.  Plain terms: the mouse is polled on
	 * the real clock whenever the guest's clock is the real clock. */
	const bool adb_host_clock = !gclk_paced || g_gclk.mode == GUEST_CLOCK_MODE_CLAMP;
	uint64 next_adb = (gclk_paced && adb_host_clock) ? GetTicks_usec() : start;  /* unarmed: start is host time already */   // independent ADB-poll deadline (2h)
	/* #1981 [GCLK] periodic receipt: NS_TICK_HEALTH_PERIOD when set, else every 30 host s. */
	uint64 gclk_next_report_us = GetTicks_usec() + 30000000ull;
	/* #2670: [GMAC] snapshot cadence (30 host s), because a boot the harness ends
	 * at its timeout never reaches the atexit summary. */
	uint64 gmac_next_report_us = GetTicks_usec() + 30000000ull;
	/* #1950: resolved before this thread is created (ns_virt_tick_init_from_env), so it is
	 * constant for the thread's life.  Armed: the four guest-visible tick pieces below run
	 * on the CPU thread instead; every other duty of this loop is unchanged.  With
	 * NS_GUEST_CLOCK=cpu also armed, VIRT_TICK still owns tick DELIVERY (work deadlines on
	 * the CPU thread); the paced clock only paces this loop's remaining duties. */
	const bool vt_armed = ns_virt_tick_armed();
	/* #1950 increment 2: resolved before this thread is created (ns_virt_tb_init_from_env). */
	const bool vt_tb_armed = vt_armed && ns_virt_tick_state()->tb_armed;

	/* Resolved once, on this thread, before the first wake-up: the injector's
	 * arming and the optional periodic-print cadence.  A default run parses three
	 * absent env vars and then never touches getenv again. */
	g_tick_inject.configure(getenv("NS_TICK_LATE_INJECT_US"),
	                        getenv("NS_TICK_LATE_INJECT_EVERY"),
	                        getenv("NS_TICK_LATE_INJECT_AFTER"));
	g_tick_inject.banner(stderr);
	/* #1938: name the clock [TICK-HEALTH]'s legacy (paced) lines are measured in.  A mode
	 * without a case here prints "armed"; the [GCLK] ARMED receipt names it exactly. */
	g_tick_health.set_clock(!gclk_paced ? "host"
	                        : g_gclk.mode == GUEST_CLOCK_MODE_CPU ? "cpu"
	                        : g_gclk.mode == GUEST_CLOCK_MODE_WORK ? "work"
	                        : g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? "clamp" : "armed");
	const char *th_period_env = getenv("NS_TICK_HEALTH_PERIOD");
	const uint64 th_period_s = th_period_env ? (uint64)strtoul(th_period_env, NULL, 0) : 0;
	uint64 th_next_print = start + th_period_s * 1000000ull;
	uint64 rate_next_sample_us = start;    /* first sample only anchors the window */

	while (!tick_thread_cancel.load(std::memory_order_acquire)) {
		if (ns_vm_sleep_is_active()) {
			while (!tick_thread_cancel.load(std::memory_order_acquire) &&
			       ns_vm_sleep_is_active()) {
				if (host_shutdown_requested) {
					ns_vm_sleep_request_wake("sigusr1-shutdown");
				} else if (host_restart_requested) {
					ns_vm_sleep_request_wake("sighup-restart");
				}
				ns_vm_sleep_wait_if_active_ms(50u);
			}
			if (tick_thread_cancel.load(std::memory_order_acquire))
				break;
			next = tick_clock_us(gclk_paced);
			next_adb = (gclk_paced && adb_host_clock) ? GetTicks_usec() : next;
			rate_next_sample_us = next;
			continue;
		}

		// Wait
		next += 16625;
		/* #1938: the same deadline projected onto the HOST clock, for [TICK-HEALTH]'s
		 * domain=host line (ns_tick_health.h LateDist).  Armed, `next` is paced guest time,
		 * and judging the wake-up only in that clock is circular: a paced clock that stops
		 * across a host stall reports its own tick as on time.  Unarmed, paced == host and
		 * this is `next` itself (no extra clock read, byte-identical schedule). */
		const uint64 host_deadline_us = gclk_paced
		        ? (uint64)((int64)GetTicks_usec() + (int64)(next - tick_clock_us(true)))
		        : next;
		// ADB sub-tick: real Cuda autopolls on its own ~11ms timer, not at the
		// VBL, so service every poll deadline that falls BEFORE the next VBL
		// before sleeping to it. Same thread as the 60Hz body -- only the cadence
		// is decoupled, not the execution context (2h).
		// NewWorld only: OldWorld services ADB from the HLE at the VBL, which IS
		// its authentic cadence, so its tick thread must keep waking exactly 60
		// times a second and this whole sub-tick is skipped (byte-identical).
		if (MachineProfileIsNewWorld()) {
			const uint32 adb_us = nw_adb_autopoll_period_us();
			/* Compare like with like: a host-clock ADB deadline against the tick's deadline
			 * projected onto the host clock (host_deadline_us is `next` itself unarmed). */
			const uint64 adb_horizon = adb_host_clock ? host_deadline_us : next;
			while (adb_us && !tick_thread_cancel.load(std::memory_order_acquire) &&
			       !tick_inhibit.load(std::memory_order_acquire) &&
			       !ns_vm_sleep_is_active() && (int64)(next_adb - adb_horizon) < 0) {
				if (!adb_host_clock) {
					tick_sleep_paced_until(next_adb);   // #1981: guest-time deadline (cpu/work)
				} else {
				const int64 d = (int64)(next_adb - GetTicks_usec());
				if (d > 0)
					tick_sleep_interruptible_us(d);
				}
				if (tick_thread_cancel.load(std::memory_order_acquire) ||
				    ns_vm_sleep_is_active())
					break;
				next_adb += adb_us;
				nw_adb_bridge_service(false, true);
			}
			if (tick_thread_cancel.load(std::memory_order_acquire))
				break;
			if (ns_vm_sleep_is_active())
				continue;
			const uint64 adb_now = adb_host_clock ? GetTicks_usec() : tick_clock_us(gclk_paced);
			if (adb_us && (int64)(next_adb - adb_now) < -(int64)adb_us)
				next_adb = adb_now;   // fell far behind: resync, no catch-up burst
		}
		const uint64 deadline_us = next;
		int64 delay = next - tick_clock_us(gclk_paced);
		if (delay > 0) {
			if (gclk_paced)
				tick_sleep_paced_until(next);   // #1981: sleep wall, re-check guest time
			else
				tick_sleep_interruptible_us(delay);
		} else if (delay < -16625) {
			// The loop ABANDONS its deadline schedule here after a stall longer
			// than one whole period.  Left uncounted, the resync makes the NEXT
			// interval look perfect and the stall disappears from the record --
			// exactly the "silently absorbing a late tick" shape #1151 asked
			// about.  Count it; report() warns when any occurred.
			g_tick_health.resync();
			next = tick_clock_us(gclk_paced);
		}
		if (tick_thread_cancel.load(std::memory_order_acquire))
			break;
		if (ns_vm_sleep_is_active())
			continue;
		/* #2604: one completed wake (see g_tick_thread_wakes). */
		__atomic_fetch_add(&g_tick_thread_wakes, 1, __ATOMIC_RELAXED);
		/* #1151 deliberate lateness injection (default-OFF).  Applied AFTER the
		 * normal sleep and BEFORE the body, and NOT folded into `next`, so the
		 * lateness it creates is real, is what the guest experiences, and is
		 * measured by the same receipt as organic lateness -- the injector cannot
		 * claim an effect the health line does not also show. */
		if (g_tick_inject.armed()) {
			const uint64 now_i = GetTicks_usec();
			const uint64 extra = g_tick_inject.extra_us(
			        (uint64)ticks + 1, (now_i - start) / 1000000ull);
			if (extra) {
				/* CHUNKED, AND MEASURED (#1151, 2026-09-04).  Delay_usec() is
				 * documented "<1 second" and its macOS USE_NANOSLEEP path packs
				 * the whole request into tv_nsec with tv_sec=0, so any value
				 * >= 1s is an INVALID timespec: nanosleep returns EINVAL and
				 * sleeps ZERO.  A single Delay_usec(3000000) therefore delivered
				 * NOTHING while this receipt reported 81s of injection -- the
				 * burst-preemption lane's B3 arm was a silent non-stimulus that
				 * only [TICK-HEALTH]'s independent lateness distribution caught.
				 * A BURST is exactly the shape the one surviving #1151 mechanism
				 * hypothesis needs, so the knob was unusable for its own headline
				 * purpose.  Fixed HERE rather than in Delay_usec(): that is shared
				 * code with many callers and a real regression surface, whereas
				 * this branch is DEFAULT-OFF and cannot affect a normal boot.
				 * The delivered time is MEASURED, never assumed, so a future lane
				 * cannot be handed a stimulus that did not happen. */
				const uint64 t_before = GetTicks_usec();
				uint64 remain = extra;
				while (remain && !tick_thread_cancel.load(std::memory_order_acquire)) {
					const uint64 chunk = remain > 500000ull ? 500000ull : remain;
					tick_sleep_interruptible_us((int64)chunk);
					remain -= chunk;
				}
				if (tick_thread_cancel.load(std::memory_order_acquire))
					break;
				const uint64 slept = GetTicks_usec() - t_before;
				g_tick_health.note_injected(slept);
				g_tick_inject.note_delivered(slept);
			}
		}
		{
			const uint64 now_us = GetTicks_usec();
			/* #1981: armed, the deadline is in paced guest time, so lateness is measured in
			 * the same domain (how late the guest saw the tick); the rate/print cadence
			 * below stays in host time.  #1938: the host pair feeds domain=host. */
			g_tick_health.deliver_dual(gclk_paced ? tick_clock_us(true) : now_us, deadline_us,
			                           now_us, host_deadline_us);
			if (gclk_paced && !th_period_s && now_us >= gclk_next_report_us) {
				gclk_next_report_us = now_us + 30000000ull;
				gclk_report("periodic");
			}
			if (gmac_on && now_us >= gmac_next_report_us) {
				gmac_next_report_us = now_us + 30000000ull;
				/* Under the GMAC region lock so the counters are a consistent cut. */
				MMIOBusWithRegion(PCI_GMAC_BAR0_BASE, ns_gmac_report_locked, NULL);
			}
			/* RATE channel, once a second: guest blocks retired per HOST second and
			 * the process's CPU-per-wall duty.  Two getrusage/counter reads per
			 * second, on this thread, off every hot path. */
			if (now_us >= rate_next_sample_us) {
				rate_next_sample_us = now_us + 1000000ull;
				const uint64_t legacy_blocks = SheepGuestWorkBlocks();
				g_rate_health.sample(now_us, legacy_blocks,
				                     tick_health_cpu_usec());
				/* #1166: the same window, over the lanes the guest is
				 * ACTUALLY in after the VM-shadow publish.  legacy-blocks is
				 * fed from the value above so the old field and the new ones
				 * are directly comparable in one receipt. */
				{
					uint64_t aw[ns_arena_work::LANE_N];
					ns_arena_work::snapshot(aw);
					aw[ns_arena_work::LANE_LEGACY_BLOCKS] = legacy_blocks;
					g_arena_work.sample(now_us, aw);
				}
			}
			if (th_period_s && now_us >= th_next_print) {
				th_next_print = now_us + th_period_s * 1000000ull;
				g_tick_health.report(stderr, "tick60 periodic");
				g_rate_health.report(stderr);
				g_arena_work.report(stderr);
				fflush(stderr);
				gclk_report("periodic");   /* #1981; prints nothing unless armed */
			}
		}
		/* #2003: before the inhibit skip, so an inhibited stretch still sees the cap. */
		ns_guest_cap_tick_check();
		if (tick_inhibit.load(std::memory_order_acquire)) { g_tick_health.inhibit(); continue; }
		ticks++;
		ns_irq_flight_poll();

		// Auto-confirm a COMPLETED Disk First Aid alert. Polled here, on the tick
		// HOST THREAD, precisely because Disk First Aid's modal loop starves OP_IDLE_TIME —
		// which is why the e2e harness needed a perceptual-hash VNC fallback. Detection is
		// pure guest-memory reading and needs no guest cooperation. ~4 Hz.
		if ((ticks % 15) == 0)
			disk_repair_service();

		// #269 NS_NW_IRQ_DIV: tick60_irq_div() (#1950 split; comment there).
		const bool irq_tick_due = (ticks % tick60_irq_div()) == 0;

#if !EMULATED_PPC
		// Did we crash?
		if (emul_thread_fatal) {

			// Yes, dump registers
			sigregs *r = &sigsegv_regs;
			if (crash_reason == NULL)
				crash_reason = "SIGSEGV";
			printf("%s\n"
				"   pc %08lx     lr %08lx    ctr %08lx    msr %08lx\n"
				"  xer %08lx     cr %08lx  \n"
				"   r0 %08lx     r1 %08lx     r2 %08lx     r3 %08lx\n"
				"   r4 %08lx     r5 %08lx     r6 %08lx     r7 %08lx\n"
				"   r8 %08lx     r9 %08lx    r10 %08lx    r11 %08lx\n"
				"  r12 %08lx    r13 %08lx    r14 %08lx    r15 %08lx\n"
				"  r16 %08lx    r17 %08lx    r18 %08lx    r19 %08lx\n"
				"  r20 %08lx    r21 %08lx    r22 %08lx    r23 %08lx\n"
				"  r24 %08lx    r25 %08lx    r26 %08lx    r27 %08lx\n"
				"  r28 %08lx    r29 %08lx    r30 %08lx    r31 %08lx\n",
				crash_reason,
				r->nip, r->link, r->ctr, r->msr,
				r->xer, r->ccr,
				r->gpr[0], r->gpr[1], r->gpr[2], r->gpr[3],
				r->gpr[4], r->gpr[5], r->gpr[6], r->gpr[7],
				r->gpr[8], r->gpr[9], r->gpr[10], r->gpr[11],
				r->gpr[12], r->gpr[13], r->gpr[14], r->gpr[15],
				r->gpr[16], r->gpr[17], r->gpr[18], r->gpr[19],
				r->gpr[20], r->gpr[21], r->gpr[22], r->gpr[23],
				r->gpr[24], r->gpr[25], r->gpr[26], r->gpr[27],
				r->gpr[28], r->gpr[29], r->gpr[30], r->gpr[31]);
			// Dump the system-zone/free-block-tree on the CRASH path too (SIGSEGV
			// skips atexit, so the spin-only NS_M18_ZONE_DUMP would otherwise miss the
			// dominant crash branch). No-op unless NS_M18_ZONE_DUMP is set; idempotent.
			ns_m18_zone_dump_now();
			VideoQuitFullScreen();

#ifdef ENABLE_MON
			// Start up mon in real-mode
			printf("Welcome to the sheep factory.\n");
			const char *arg[4] = {"mon", "-m", "-r", NULL};
			mon(3, arg);
#endif
			return NULL;
		}
#endif

		// Pseudo Mac 1Hz interrupt, update local time: tick60_time_1hz() (#1950).
		static int host_batt_tick = 0;
		if (!vt_armed) {
			tick60_time_1hz(&tick_counter, false);
		} else if (newworld_machine.use_pmu() && (++host_batt_tick > 60)) {
			host_batt_tick = 0;
			HostBatteryRefresh(HostBatteryGlobalStore());
		}

		// M8 Task B re-pin (one-iteration rule, plan addendum): the deferred-
		// EE-edge STARVATION BACKSTOP. Task A's passive latch relies on "the
		// next natural kick" (DEC cadence / host EXT edge) to poll delivery at
		// an out-of-window boundary — boot s4tb-b4 falsified that guarantee in
		// the slot-4 consumption cycle: the DEC's own expiry IS the latched
		// edge (VCLK pending=1, DEC nap-parked, no future mtspr kick) and the
		// host EXT edge is one-shot pre-WLSC (InterruptFlags never clears), so
		// the latch starved (deferred=1.43e6 fired=0, DR<->NK twi loop). The
		// backstop: while the latch is set, this 60 Hz thread re-kicks the CPU
		// thread (TriggerInterrupt — the existing DEC-expiry idiom; a poll
		// kick, NOT guest state: the fake-poke fence is untouched). Each kick
		// polls once; if the entry PC is still in-window the poll suppresses
		// again and the next tick retries — bounded 60 Hz retry, no dispatcher
		// spin (the b1r starvation shape needed a PERMANENTLY re-armed flag;
		// this is one poll per 16.7 ms). Gate: the latch can only be set
		// inside ExcIrqConsumeEnabled()+riser-armed code (newworld), so the
		// read of a zero global is the only paravirtual/default-boot effect.
		if (ExcIrqConsumeEnabled() && g_exc_deferred_ee_edge)
			TriggerInterruptBackstop(NsWp3Backstop::deferred_ee);

		// #436: a DEC expiry is level-latched, but its scheduler callback only
		// kicks the CPU once.  If that poll lands while MSR[EE] is clear or a
		// nested execute() is active, the delivery decision correctly retains the
		// latch; it must not also consume the only opportunity to present it.
		// Exact v02.13 demonstrated that failure as dec_expiries=744/pending=1,
		// followed by a permanently parked guest clock.  Retry at the independent
		// hardware tick cadence, as we do for the deferred EXT edge above.  This is
		// only a request for one CPU boundary poll every 16.6 ms: it neither edits
		// guest state nor permanently re-arms the CPU flag, so a closed EE window
		// cannot turn into the per-block interrupt storm seen with eager retries.
		/* #1950 increment 2: with NS_VIRT_TB=icount this retry runs on the CPU thread at each
		 * tick deadline instead (ns_virt_tick_cpu_poll); a host-timed kick here would re-pick
		 * the boundary at which a held-off DEC is re-polled. */
		if (!vt_tb_armed && MachineProfileIsNewWorld() && VirtClockDECPending(&g_virt_clock))
			TriggerInterruptBackstop(NsWp3Backstop::wall_dec);

		// Trigger 60Hz interrupt: tick60_raise_interrupt() (#1950 split; comments there).
		if (!vt_armed)
			tick60_raise_interrupt(irq_tick_due);
		// S3 synthetic 60Hz VIA T1 tick: moved into tick60_synth_pic() (#1950).
		// #137/#138: replay the guest's virtual-window PIC programming (which
		// DIRECT_ADDRESSING dropped into RAM) independently of the synthetic
		// source-0x19 tick.  Nesting this under s_synth_pic_tick made retiring poke
		// #14 also discard the guest's real IVPR/IDR writes for ATA and eSCC.  The
		// replay is transport repair, not an interrupt source: it copies only
		// guest-authored register bytes through the physical MMIO write path.
		/* #1999 NS_VIRT_EVENTS=cpu: queued, so the replay keeps its place between the tick's
		 * interrupt raise and its synthetic PIC edge, which are queued too. */
		if (nw_pic_vwin_on && irq_tick_due) {
			if (ns_virt_events_armed())
				ve_push(NS_VE_PIC_VWIN, 0);
			else
				MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_vwin_sync_locked, &newworld_machine.openpic());
		}
		if (!vt_armed)
			tick60_synth_pic(irq_tick_due, false);
		// #317/#334: poll the ADB bus at the system-VBL cadence after the classic
		// ADB HLE completes enumeration. The HLE owns the ROM dispatcher which
		// would otherwise send Cuda SET_DEVICE_LIST + AUTOPOLL, so its semantic
		// transition synchronizes those internal fields once per state/address
		// change. The mask comes from the HLE's live addresses. No guest command,
		// response, memory value, packet, or edge is fabricated.
		// Bridge STATE sync stays on the 60Hz tick (it is our bookkeeping, not a
		// device behaviour). The POLL runs from the sub-tick deadline above at the
		// device's own autopoll rate -- see nw_adb_bridge_service().
		if (irq_tick_due)
			nw_adb_bridge_service(true, false);

		/* #1950: the Ticks rider moved into tick60_bump_ticks(); see its comment. */
		if (!vt_armed)
			tick60_bump_ticks(false);

		// One paired sample per 60 host ticks (~0.998 s). This always runs so both
		// OldWorld and NewWorld can retire their early host fallback after positive
		// authentic-ROM ownership evidence. The trace knob controls output only.
		// Absolute monotonic timestamps make the derived rate independent of
		// scheduler jitter.
		/* #1981: armed, the handoff observer's 60.15 Hz windows are judged in paced guest time,
		 * the domain the ticks it compares against are now delivered in. */
		if ((ticks % 60) == 1)
			guest_clock_trace_sample(tick_clock_us(gclk_paced));

		/* CGRP-INJECT-TEST (NS_M18_CGRP_INJECT_TEST, DEFAULT-OFF). Gate parsed once;
		 * gate-off is a single predicted-not-taken branch and touches no guest state.
		 * See the block comment above tick_func for the full experiment policy. */
		{
			static const bool s_cgrp_inject_gate = []{
				const char *e = getenv("NS_M18_CGRP_INJECT_TEST");
				bool on = e && *e && *e != '0';
				if (on) {
					g_cgrp_inject.enabled = true;
					atexit(cgrp_inject_atexit);
					fprintf(stderr, "[CGRP-INJECT] ⚠ DIAGNOSTIC ARMED (NS_M18_CGRP_INJECT_TEST=1) — "
					        "one-shot 68k level-1 injector; observes CGRP+0x20 + [0x64]; MUST NEVER land default-ON.\n");
					fflush(stderr);
				}
				return on;
			}();
			if (s_cgrp_inject_gate) {
				uint32_t count = 0, pending = 0, cgrp = 0, vec = 0;
				bool have_cgrp = cgrp_read_live(&count, &pending, &cgrp);
				bool vinst = cgrp_level1_vector_installed(&vec);
				if (vinst) g_cgrp_inject.vector_seen = true;
				if (have_cgrp && count > g_cgrp_inject.max_cgrp20)
					g_cgrp_inject.max_cgrp20 = count;

				// Auto-STOP: if CGRP+0x20 ever reaches >= 2, never inject again.
				if (have_cgrp && count >= 2)
					g_cgrp_inject.stopped_ge2 = true;

				// The single injection: FIRST tick where BOTH preconditions hold.
				if (!g_cgrp_inject.injected && !g_cgrp_inject.stopped_ge2 &&
				    have_cgrp && count == 1 && vinst) {
					cgrp_inject_snapshot("BEFORE(inject)");
					fprintf(stderr, "[CGRP-INJECT] INJECTING exactly ONE pending 68k level-1 "
					        "(SetInterruptFlag(INTFLAG_VIA) -> host-IRQ EXT/PIC drive)\n");
					fflush(stderr);
					// Reuse the existing host-IRQ drive. On newworld this arms the
					// once-per-edge HOST latch + raises the reserved PIC input, then
					// TriggerInterrupt()s the CPU thread (see SetInterruptFlag). NOT a
					// loop — this runs exactly once (guarded by g_cgrp_inject.injected).
					SetInterruptFlag(INTFLAG_VIA);
					g_cgrp_inject.injected = true;
					g_cgrp_inject.inject_tick = (uint32_t)ticks;
				}

				// AFTER snapshot: a few ticks after injection, so the handler has run.
				if (g_cgrp_inject.injected && !g_cgrp_inject.after_logged &&
				    (uint32_t)ticks >= g_cgrp_inject.inject_tick + 4) {
					cgrp_inject_snapshot("AFTER(post-inject)");
					g_cgrp_inject.after_logged = true;
				}
			}
		}
	}

	D(uint64 end = GetTicks_usec());
	D(bug("%lld ticks in %lld usec = %f ticks/sec\n", ticks, end - start, ticks * 1000000.0 / (end - start)));
	return NULL;
}


/*
 *  Pthread configuration
 */

void Set_pthread_attr(pthread_attr_t *attr, int priority)
{
#ifdef HAVE_PTHREADS
	pthread_attr_init(attr);
#if defined(_POSIX_THREAD_PRIORITY_SCHEDULING)
	// Some of these only work for superuser
	if (geteuid() == 0) {
		pthread_attr_setinheritsched(attr, PTHREAD_EXPLICIT_SCHED);
		pthread_attr_setschedpolicy(attr, SCHED_FIFO);
		struct sched_param fifo_param;
		fifo_param.sched_priority = ((sched_get_priority_min(SCHED_FIFO) + 
					      sched_get_priority_max(SCHED_FIFO)) / 2 +
					     priority);
		pthread_attr_setschedparam(attr, &fifo_param);
	}
	if (pthread_attr_setscope(attr, PTHREAD_SCOPE_SYSTEM) != 0) {
#ifdef PTHREAD_SCOPE_BOUND_NP
	    // If system scope is not available (eg. we're not running
	    // with CAP_SCHED_MGT capability on an SGI box), try bound
	    // scope.  It exposes pthread scheduling to the kernel,
	    // without setting realtime priority.
	    pthread_attr_setscope(attr, PTHREAD_SCOPE_BOUND_NP);
#endif
	}
#endif
#endif
}


/*
 *  Mutexes
 */

#ifdef HAVE_PTHREADS

struct B2_mutex {
	B2_mutex() { 
	    pthread_mutexattr_t attr;
	    pthread_mutexattr_init(&attr);
	    // Initialize the mutex for priority inheritance --
	    // required for accurate timing.
#if defined(HAVE_PTHREAD_MUTEXATTR_SETPROTOCOL) && !defined(__CYGWIN__)
	    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
#endif
#if defined(HAVE_PTHREAD_MUTEXATTR_SETTYPE) && defined(PTHREAD_MUTEX_NORMAL)
	    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
#endif
#ifdef HAVE_PTHREAD_MUTEXATTR_SETPSHARED
	    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_PRIVATE);
#endif
	    pthread_mutex_init(&m, &attr);
	    pthread_mutexattr_destroy(&attr);
	}
	~B2_mutex() { 
	    pthread_mutex_trylock(&m); // Make sure it's locked before
	    pthread_mutex_unlock(&m);  // unlocking it.
	    pthread_mutex_destroy(&m);
	}
	pthread_mutex_t m;
};

B2_mutex *B2_create_mutex(void)
{
	return new B2_mutex;
}

void B2_lock_mutex(B2_mutex *mutex)
{
	pthread_mutex_lock(&mutex->m);
}

void B2_unlock_mutex(B2_mutex *mutex)
{
	pthread_mutex_unlock(&mutex->m);
}

void B2_delete_mutex(B2_mutex *mutex)
{
	delete mutex;
}

#else

struct B2_mutex {
	int dummy;
};

B2_mutex *B2_create_mutex(void)
{
	return new B2_mutex;
}

void B2_lock_mutex(B2_mutex *mutex)
{
}

void B2_unlock_mutex(B2_mutex *mutex)
{
}

void B2_delete_mutex(B2_mutex *mutex)
{
	delete mutex;
}

#endif


/*
 *  Trigger signal USR2 from another thread
 */

#if !EMULATED_PPC
void TriggerInterrupt(void)
{
	if (ready_for_signals) {
		idle_resume();
		pthread_kill(emul_thread, SIGUSR2);
	}
}

/* Native-PPC host build only (!EMULATED_PPC): it has no WP3 witness, so the backstop is
 * exactly TriggerInterrupt.  The tick-thread callers are shared with the emulated build,
 * whose real definition (sheepshaver_glue.cpp) also classifies the post; keep this stub so
 * those callers need no #if.  #3258 reviewed it: not a duplicate body, just the link name. */
void TriggerInterruptBackstop(NsWp3Backstop) { TriggerInterrupt(); }
#endif


/*
 *  Interrupt flags (must be handled atomically!)
 */

volatile uint32 InterruptFlags = 0;

/* #1999 NS_VIRT_EVENTS=cpu.  Unarmed: exactly the body below, on the caller's thread, as
 * before.  Armed: a caller on any other thread (tick, audio, ether, serial, redraw/ADB, Time
 * Manager) only queues (NS_VE_INTFLAG, flag) and kicks; the CPU thread runs the body at its
 * next check_spcflags poll (ns_virt_events_cpu_poll) and logs a CPU-ring VEVENT.  A caller
 * already on the CPU thread (the NS_VIRT_TICK body, ClearInterruptFlag's re-assert, HLE code)
 * applies directly -- queueing it would only delay a write that is already at a CPU-chosen
 * point -- and logs a VEVENT with the CPU-direct bit.  What moves: the InterruptFlags OR, the
 * 0x3f00+vector byte, the IRP cells, the host PIC input and the kick.  What does NOT: the
 * producer's own host-side state (audio/ether semaphores, serial buffers, ADB queues), and
 * WHEN the producer decided to raise. */
void SetInterruptFlag(uint32 flag)
{
	if (__builtin_expect(ns_virt_events_armed(), 0)) {
		if (!ve_on_cpu()) {
			ve_push(NS_VE_INTFLAG, flag);
			return;
		}
		const uint32_t b = set_interrupt_flag_apply(flag, true);
		if (__builtin_expect(ns_detlog_armed(), 0))
			ns_detlog_cpu_here(NS_DETLOG_K_VEVENT, flag,
			                   (uint32_t)NS_VE_INTFLAG | (1u << 8) |
			                   ((b & 1u) ? (1u << 10) : 0u) | ((b & 2u) ? (1u << 11) : 0u), 1);
		return;
	}
	(void)set_interrupt_flag_apply(flag, false);
}

static uint32_t set_interrupt_flag_apply(uint32 flag, bool cpu_log)
{
	uint32_t what = 0;
	atomic_or((int *)&InterruptFlags, flag);
	/* #1938 Stage A: every host producer of an interrupt source passes here (tick, audio,
	 * ether, serial, redraw, Time Manager threads).  Logged with an approximate CPU ordinal;
	 * the CPU-side record of when it was taken is the IRQ_POLL record in check_spcflags.
	 * #1999: skipped when cpu_log (armed NS_VIRT_EVENTS): the CPU thread writes a VEVENT. */
	if (!cpu_log && __builtin_expect(ns_detlog_armed(), 0)) {
		uint64_t ord[NS_DETLOG_NORD];
		ns_detlog_read_cpu_ordinals(ord);
		ns_detlog_host(NS_DETLOG_K_HOST_INTFLAG, flag, 0, ord);
	}
	// M7 Task A (NS_NW_HOST_IRQ): forward the level's assert edge through the
	// once-per-edge latch; kick the CPU thread on exactly the 0->1 edges (F5:
	// store-release inside Assert, then kick — spurious-safe, missed-unsafe).
	// Paravirtual is structurally inert here: nw_host_irq_on is set only
	// inside the MachineProfileIsNewWorld() bring-up block.
	if (nw_host_irq_on && SheepExcHostIrqAssert()) {
		what |= 2u;
		// M7 Task B-2 (sign-off shape (i)): on exactly the assert edges, the
		// host source also wiggles its reserved PIC input — the device-rail
		// analog of a line edge (event ENTRY, not pending/CR/per-delivery
		// state; constraint 2 holds — retirement is the guest's own IACK,
		// which consumes an edge source in the model, dev_openpic.cpp
		// do_iack). Under the PIC region lock from this (timer/tick/ADB)
		// thread — the documented device->pic direction, the nw_via_irq_edge
		// idiom; none of SetInterruptFlag's callers run on a signal handler
		// or hold a device lock here.  Raise precedes the kick so the IACK
		// cannot beat the raised bit.
		if (nw_host_irq_pic_on) {
			// Re-assert vector->level byte on every edge. A RAM init loop at
			// ~0x0159c37c zeros the first 64KB of lowmem after the trampoline
			// stages it -- the one-shot guard was too early. Idempotent write.
			// OPENPIC_HOST_VECTOR=1 (not OPENPIC_IRQ_HOST=0x3f): see S62.
			/* #1621 S1a: this level byte is read by the NK's real-mode EXT
			 * fallback, so it is physical; under the alias WriteMacInt8 would put
			 * it on the logical cell (physical 0x7f01).  Unarmed: unchanged. */
			if (ns_s1_low_armed)
				vm_phys_write_memory_1(0x3f00 + OPENPIC_HOST_VECTOR, 1);
			else
				WriteMacInt8(0x3f00 + OPENPIC_HOST_VECTOR, 1);
			what |= 1u;
			ve_witness(VE_WIT_3F00);   /* #1999 write witness */
			if (!cpu_log && __builtin_expect(ns_detlog_armed(), 0)) {   /* #1938 Stage A, see above */
				uint64_t ord[NS_DETLOG_NORD];
				ns_detlog_read_cpu_ordinals(ord);
				ns_detlog_host(NS_DETLOG_K_HOST_VEC3F00, 1, OPENPIC_HOST_VECTOR, ord);
			}

			// One-shot: re-stage IRP cells [+0xf18]/[+0xf88] to the LIVE IRP
			// address. The trampoline writes to irp_base=0x68FF4000 (forge, pre-
			// cold-init); NK cold-init allocates the real IRP (e.g. 0x1fdf4000)
			// and stores it in [KDP-0x20]. Read it dynamically here, well after
			// cold-init completes. [+0xf18] = PIC base (NK fallback IACK path);
			// [+0xf88] = expected IACK vector (EOI gate). (S3 irp_base fix)
			if (!g_nw_irp_staged.load(std::memory_order_acquire)) {
				uint32_t live_irp = SheepGetLiveIRPBase();
				if (live_irp && live_irp != 0x68FF4000u) {
					WriteMacInt32(live_irp + 0xf18, 0xF3040000u);
					WriteMacInt16(live_irp + 0xf88, OPENPIC_HOST_VECTOR);
					ve_witness(VE_WIT_IRP);   /* #1999 write witness */
					g_nw_irp_staged.store(true, std::memory_order_release);
					fprintf(stderr, "[PIC-HOST] live IRP=0x%08x: staged "
					        "[+0xf18]=0xF3040000 [+0xf88]=0x%02x (irp_base fix S62)\n",
					        live_irp, (unsigned)OPENPIC_HOST_VECTOR);
				}
			}

			nw_host_irq_raise_pic();
		}
		TriggerInterrupt();
	}
	return what;
}

void ClearInterruptFlag(uint32 flag)
{
	atomic_and((int *)&InterruptFlags, ~flag);
	// M7 Task A: deassert edge — the Q-I4(a) level predicate (InterruptFlags
	// != 0) went false; retire an un-delivered latch with it. The AND above
	// and SetInterruptFlag's OR are single seq_cst RMWs
	// (interrupt_flag_atomics.h), so neither can erase or revive the other's
	// bit. Until that header, macOS arm64 ran them as plain read-modify-writes
	// (sysdeps.h had no aarch64 testandset, so spin_lock was empty) and this
	// "benign" argument did not hold: a concurrent set could be wiped out
	// before its Assert. What remains racy is only the plain read of the
	// level below: a concurrent setter's OR precedes its Assert, so a
	// stale-zero read here is followed by that thread re-arming the latch,
	// and the re-check after Deassert covers the reverse order.
	// (Pre-warm-start this path never runs — OP_IRQ's
	// flag-consuming block is HasMacStarted()-gated, Task 0 Q-I4(a).)
	// Task B-2 note: NO PIC Lower here — the host input is EDGE-sensitive
	// (Lower is an oracle no-op, openpic_set_irq :388); a latched-but-retired
	// edge stays pending in the PIC until the next delivery's IACK, which only
	// happens after a NEW assert edge re-raised it anyway (benign by pairing).
	if (nw_host_irq_on && InterruptFlags == 0) {
		SheepExcHostIrqDeassert();
		// M7 Task C pre-flip item 3 (Task-A review P2): the lost-edge race
		// fix. Between this thread's zero-read above and the Deassert, a
		// concurrent SetInterruptFlag can or-in a fresh flag, take the assert
		// edge, and kick — the Deassert then retires that FRESH edge, and the
		// kick's delivery poll finds Pending()==0: one post silently lost
		// until the next post (pre-warm-start this path never runs, see
		// above; the fix closes the window for the warm-start regime the
		// default flip makes reachable). Re-check the level after the
		// Deassert; if it re-asserted, re-run the full assert-edge path —
		// SetInterruptFlag(0) is a flags no-op that takes exactly that path
		// (latch + PIC input edge + TriggerInterrupt kick). No recursion:
		// SetInterruptFlag never calls back into ClearInterruptFlag. If the
		// concurrent Set's own Assert won instead (it ran after our
		// Deassert), our re-Assert sees the latch already armed and is a
		// no-edge no-op — no double kick.
		if (InterruptFlags != 0)
			SetInterruptFlag(0);
	}
}


/* ---- #1999/#2000 NS_VIRT_EVENTS=cpu: the CPU-thread side -----------------------------------
 * Contract and blind spots: include/ns_virt_events.h.  Everything below runs on the CPU thread
 * except the init (main thread, which becomes the CPU thread, before any producer exists), the
 * notify callback (any thread that adds or cancels a timer), the fire observer's off-CPU arm
 * (counted, should stay 0) and the exit report. */
static std::atomic<uint64_t> g_ve_fires_offcpu(0);

static void ve_detlog(uint32_t pc, const uint32_t *gpr, uint64_t value, uint32_t aux)
{
	if (__builtin_expect(ns_detlog_armed(), 0)) {
		uint64_t ord[NS_DETLOG_NORD];
		ns_detlog_read_cpu_ordinals(ord);
		ns_detlog_cpu(NS_DETLOG_K_VEVENT, pc, value, aux, gpr ? ns_detlog_reghash(gpr) : 0, ord);
	}
}

/* Apply one drained record.  The same statements the host producer used to execute, in the
 * same per-kind shape; the differences are the thread and the two noted re-checks. */
static void ve_apply(uint8_t kind, uint64_t payload, bool coalesced, uint32_t pc,
                     const uint32_t *gpr)
{
	uint32_t aux = (uint32_t)kind | (coalesced ? (1u << 9) : 0u);
	uint64_t value = payload;
	switch (kind) {
	case NS_VE_INTFLAG: {
		const uint32_t b = set_interrupt_flag_apply((uint32)payload, true);
		if (b & 1u) aux |= 1u << 10;
		if (b & 2u) aux |= 1u << 11;
		break;
	}
	case NS_VE_TICKS_16A:
		/* Re-checked at apply: the guest may have taken Ticks ownership (the NS_NW_TICK_HANDOFF
		 * observer) between the tick thread's test and this poll.  The host rider must never
		 * write a guest-owned Ticks, so a late record is skipped and says so (aux bit12). */
		if (!__atomic_load_n(&g_exc_consume_stats.ticks_guest_owner, __ATOMIC_ACQUIRE)) {
			WriteMacInt32(0x16a, ReadMacInt32(0x16a) + (uint32)payload);
			ve_witness(VE_WIT_16A);
			__atomic_fetch_add(&g_exc_consume_stats.ticks_unix60, (uint32_t)payload,
			                   __ATOMIC_RELAXED);
			value = ReadMacInt32(0x16a);
		} else {
			aux |= 1u << 12;
		}
		break;
	case NS_VE_TIME_20C:
		WriteMacInt32(0x20c, (uint32)payload);
		rtc_note_lowmem_write((uint32)payload);
		ve_witness(VE_WIT_20C);
		break;
	case NS_VE_SYNTH_PIC:
		MMIOBusWithRegion(OPENPIC_CORE99_BASE, via_tick60_pic_locked, &newworld_machine.openpic());
		value = 0;
		break;
	case NS_VE_PIC_VWIN:
		MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_vwin_sync_locked, &newworld_machine.openpic());
		value = 0;
		break;
	default:
		return;
	}
	ve_detlog(pc, gpr, value, aux);
}

/* #2000: run run_due_events here, on the CPU thread.  now = the scheduler's injected clock
 * (VirtClockNowNS) read on this thread.  g_sched_callbacks_active brackets it exactly as the
 * pump brackets its own call, so ns_scheduler_drain keeps its meaning. */
static void ve_service_timers(void)
{
	ns_virt_events_state()->timer_services++;
	g_sched_callbacks_active.fetch_add(1, std::memory_order_acq_rel);
	(void)g_event_sched->run_due_events(nullptr);
	g_sched_callbacks_active.fetch_sub(1, std::memory_order_release);
}

/* #2000 icount mode: fold the next eligible scheduler deadline into the work counter's budget.
 * Always strictly ahead of `work` (ns_virt_events_timer_work_deadline), so the crossing is
 * taken by a later unit's compare in every lane and can never re-enter this poll.  The seam ns
 * -> units conversion is the NOMINAL rate: exact only when the seam itself advances at that
 * rate per unit; otherwise a timer found not yet due at its work deadline is simply re-armed
 * further on (never fired early -- run_due_events still compares against the seam). */
static void ve_timer_recompute(bool fired_any)
{
	ns_virt_tick_rt *s = ns_virt_tick_state();
	ns_virt_events_rt *st = ns_virt_events_state();
	uint64_t next = 0, now = 0;
	const bool any = g_event_sched->next_deadline(&next, &now);
	const uint64_t dl = ns_virt_events_timer_work_deadline(s->work, now, any ? 1 : 0, next,
	                                                       s->units);
	/* The floor applies only after a service that fired nothing (ns_virt_events.h WHY). */
	s->timer_deadline = ns_virt_events_rearm_floor(s->work, dl, fired_any ? 1 : 0, s->units);
	if (s->timer_deadline != dl)
		st->timer_floored++;
	ns_virt_tick_rearm(s);
	st->timer_recomputes++;
}

extern "C" void ns_virt_events_cpu_poll(uint32_t pc, const uint32_t *gpr)
{
	ns_virt_events_rt *st = ns_virt_events_state();
	if (!st->armed)
		return;
	st->polls++;
	/* check_spcflags cleared the bit with a release RMW, which may have read a producer's
	 * release set without synchronising with it; this fence makes every slot published
	 * before that set visible to the drain below (each slot's own acquire load covers the
	 * rest).  Cheap, and only on an armed poll. */
	std::atomic_thread_fence(std::memory_order_acquire);
	/* Cleared BEFORE the drain: a producer that pushes during it sets kick and the flag again,
	 * so its record is taken by the next poll rather than stranded. */
	st->kick.store(0, std::memory_order_release);
	/* icount mode: a seam-due timer request is for the NEXT nap (sched_pump_armed_loop), so
	 * keep its kick up past this running-CPU poll. */
	if (g_ve_icount && st->timer_service.load(std::memory_order_acquire))
		st->kick.store(1, std::memory_order_release);
	st->ring.drain([&](uint8_t k, uint64_t p, bool c) { ve_apply(k, p, c, pc, gpr); });
	if (!g_event_sched)
		return;
	if (g_ve_icount) {
		if (st->timers_dirty.exchange(0, std::memory_order_acq_rel))
			ve_timer_recompute(true);   /* a queue change, not an empty service: no floor */
	} else if (st->timer_service.exchange(0, std::memory_order_acq_rel)) {
		ve_service_timers();
		sched_pump_kick();   /* the pump re-peeks the queue this service just changed */
	}
}

/* pownap_wait's in-nap poll: the ring drain, plus -- in icount mode -- the pump's "a timer is
 * due by the seam" request, which a running CPU never honours (see sched_pump_armed_loop).
 * Outside icount mode ns_virt_events_cpu_poll already services it. */
extern "C" void ns_virt_events_nap_poll(uint32_t pc, const uint32_t *gpr)
{
	ns_virt_events_rt *st = ns_virt_events_state();
	ns_virt_events_cpu_poll(pc, gpr);
	if (st->armed && g_ve_icount && g_event_sched &&
	    st->timer_service.exchange(0, std::memory_order_acq_rel)) {
		st->nap_seam_services++;
		const uint64_t fires_before = st->timer_fires;
		ve_service_timers();
		const bool fired = st->timer_fires != fires_before;
		if (!fired)
			st->timer_empty_services++;
		st->timers_dirty.store(0, std::memory_order_release);
		ve_timer_recompute(fired);
	}
}

extern "C" void ns_virt_events_cpu_timer_deadline(uint32_t, const uint32_t *)
{
	ns_virt_events_rt *st = ns_virt_events_state();
	if (!st->armed || !g_event_sched)
		return;
	const uint64_t fires_before = st->timer_fires;
	ve_service_timers();
	const bool fired = st->timer_fires != fires_before;
	if (!fired)
		st->timer_empty_services++;
	st->timers_dirty.store(0, std::memory_order_release);
	ve_timer_recompute(fired);
}

extern "C" uint64_t ns_virt_events_nap_timer_step(uint32_t pc, const uint32_t *gpr)
{
	ns_virt_events_rt *st = ns_virt_events_state();
	ns_virt_tick_rt *s = ns_virt_tick_state();
	/* Every deadline of the budget -- scheduler timer, tick, and (NS_VIRT_TB) DEC -- is taken
	 * INSIDE the nap when its ceiling runs out, and the nap goes on unless that made a source
	 * pending (checked at the top of pownap_wait's loop).  This is QEMU's idle rule (warp to
	 * the next deadline, process it, repeat) and it is what the icount-only control gets for
	 * free from the pump: there a host-timed VBL/USB/DEC fire wakes the nap with an interrupt
	 * pending.  Round 2 of the #1999 follow-up stepped only timer deadlines, so a nap still
	 * ended at the TICK ceiling with nothing pending in 5,389 of 14,752 naps, and the guest
	 * then spun its `b .` loop -- counted as work, so guest time raced -- until a host-timed
	 * device interrupt: 6.7x the control's whole-run work.  Unarmed events: never called. */
	if (!st->armed || !g_ve_icount || s->deadline == UINT64_MAX)
		return 0;
	/* The same warp the nap's end would make, to the same target, counted the same way
	 * (warp_units keeps sum_check exact), then the same poll the next check_spcflags would run
	 * (fixed order: timer, DEC, tick; catch-up one deadline per call). */
	const uint64_t to = s->deadline;
	if (to > s->work) {
		s->warps++;
		s->warp_units += to - s->work;
		s->work = to;
	}
	const uint64_t ticks_before = s->consumed;
	st->nap_timer_steps++;
	while (ns_virt_tick_cpu_poll(pc, gpr))
		;
	if (s->consumed != ticks_before)
		st->nap_tick_steps++;
	if (s->deadline <= s->work)
		return 0;
	const uint64_t ns = ns_virt_tick_units_to_nominal_ns(s->deadline - s->work, s->units);
	return ns ? ns : 1;
}

/* The scheduler's queue changed (add/cancel, any thread).  The pump always re-peeks; in icount
 * mode the CPU must also recompute its work deadline, so mark it dirty and kick.  An add made
 * ON the CPU thread (a VIA register write, a DEC re-arm) thereby reaches a poll at a
 * path-determined point; an add made on a host thread reaches it at a host-chosen one. */
void ve_sched_notify(void)
{
	sched_pump_kick();
	if (g_ve_icount) {
		ns_virt_events_rt *st = ns_virt_events_state();
		st->timers_dirty.store(1, std::memory_order_release);
		/* `kick` ends-or-polls a POW nap.  Only a host-thread change needs it: a CPU-thread
		 * add/cancel happens while the CPU is running (or inside an in-nap timer step, which
		 * recomputes right after), and kicking there made every callback that re-arms a
		 * one-shot poll the nap again for nothing. */
		if (!ve_on_cpu())
			st->kick.store(1, std::memory_order_release);
		ns_request_cpu_virt_events();
	}
}

/* The scheduler fire observer when armed (replaces ns_detlog_sched_fire, which it forwards to
 * for an off-CPU fire).  On the CPU thread a fire is a CPU-ring SCHED_FIRE record with an exact
 * ordinal -- the CPU-ordinal-keyed HOST_SCHED_FIRE #2000 asks for.  Off the CPU thread it
 * should never run while armed; it is counted (timer_fires_offcpu) rather than assumed. */
static void ve_sched_fire_observer(uint32_t id, uint64_t interval_ns)
{
	if (ve_on_cpu()) {
		ns_virt_events_state()->timer_fires++;
		if (__builtin_expect(ns_detlog_armed(), 0))
			ns_detlog_cpu_here(NS_DETLOG_K_SCHED_FIRE, interval_ns, id, 1);
	} else {
		g_ve_fires_offcpu.fetch_add(1, std::memory_order_relaxed);
		if (__builtin_expect(ns_detlog_armed(), 0))
			ns_detlog_sched_fire(id, interval_ns);
	}
}

/* Exit receipt.  REPORT is the armed arm's in-band witness that the path ran (polls, applied
 * counts, timer services); WITNESS is the write witness, also printed on an unarmed NS_DETLOG
 * run so the same counter is shown to see host-thread writes (its positive control). */
static void ns_virt_events_report(void)
{
	const ns_virt_events_rt *st = ns_virt_events_state();
	if (st->armed) {
		const ns_ve_ring &r = st->ring;
		fprintf(stderr, "[VIRT-EVENTS] REPORT mode=cpu timers=%s polls=%llu "
		        "pushed intflag=%llu ticks16a=%llu time20c=%llu synthpic=%llu picvwin=%llu "
		        "applied intflag=%llu ticks16a=%llu time20c=%llu synthpic=%llu picvwin=%llu "
		        "overflowed=%llu coalesced_applied=%llu unapplied_at_exit=%llu "
		        "timer_services=%llu timer_fires=%llu timer_fires_offcpu=%llu "
		        "timer_recomputes=%llu timer_deadlines_taken=%llu timer_empty_services=%llu "
		        "timer_floored=%llu nap_steps=%llu nap_tick_steps=%llu nap_seam_services=%llu\n",
		        g_ve_icount ? "icount-work-deadline" : "pump-kicked",
		        (unsigned long long)st->polls,
		        (unsigned long long)r.pushed[NS_VE_INTFLAG].load(),
		        (unsigned long long)r.pushed[NS_VE_TICKS_16A].load(),
		        (unsigned long long)r.pushed[NS_VE_TIME_20C].load(),
		        (unsigned long long)r.pushed[NS_VE_SYNTH_PIC].load(),
		        (unsigned long long)r.pushed[NS_VE_PIC_VWIN].load(),
		        (unsigned long long)r.applied[NS_VE_INTFLAG],
		        (unsigned long long)r.applied[NS_VE_TICKS_16A],
		        (unsigned long long)r.applied[NS_VE_TIME_20C],
		        (unsigned long long)r.applied[NS_VE_SYNTH_PIC],
		        (unsigned long long)r.applied[NS_VE_PIC_VWIN],
		        (unsigned long long)r.total_overflowed(),
		        (unsigned long long)r.coalesced_applied,
		        (unsigned long long)(r.head.load() - r.tail),
		        (unsigned long long)st->timer_services, (unsigned long long)st->timer_fires,
		        (unsigned long long)g_ve_fires_offcpu.load(),
		        (unsigned long long)st->timer_recomputes,
		        (unsigned long long)ns_virt_tick_state()->timer_taken,
		        (unsigned long long)st->timer_empty_services,
		        (unsigned long long)st->timer_floored,
		        (unsigned long long)st->nap_timer_steps,
		        (unsigned long long)st->nap_tick_steps,
		        (unsigned long long)st->nap_seam_services);
		if (st->polls == 0)
			fprintf(stderr, "[VIRT-EVENTS] WARNING armed but the CPU thread never polled the "
			        "ring: no queued write was applied (NOT a quiet run)\n");
	}
	if (g_ve_witness_on) {
		uint64_t w[VE_WIT_N][2];
		uint64_t cpu = 0, other = 0;
		for (int i = 0; i < VE_WIT_N; i++) {
			w[i][0] = g_ve_wit[i][0].load();
			w[i][1] = g_ve_wit[i][1].load();
			cpu += w[i][0];
			other += w[i][1];
		}
		fprintf(stderr, "[VIRT-EVENTS] WITNESS host-code guest writes by thread (armed=%d): "
		        "0x16a cpu=%llu other=%llu  0x20c cpu=%llu other=%llu  0x3f00 cpu=%llu other=%llu  "
		        "irp cpu=%llu other=%llu  verdict=%s\n", st->armed,
		        (unsigned long long)w[VE_WIT_16A][0], (unsigned long long)w[VE_WIT_16A][1],
		        (unsigned long long)w[VE_WIT_20C][0], (unsigned long long)w[VE_WIT_20C][1],
		        (unsigned long long)w[VE_WIT_3F00][0], (unsigned long long)w[VE_WIT_3F00][1],
		        (unsigned long long)w[VE_WIT_IRP][0], (unsigned long long)w[VE_WIT_IRP][1],
		        (cpu + other) == 0 ? "NO-WRITES-SEEN (UNMEASURED, not CPU-only)"
		                           : other == 0 ? "CPU-THREAD-ONLY" : "HOST-THREAD-WRITES-SEEN");
	}
	fflush(stderr);
}

void ns_virt_events_init_from_env(void)
{
	/* The owner is recorded whether or not the switch is armed: the write witness classifies
	 * an unarmed NS_DETLOG control run against it too.  main() runs this on the thread that
	 * later becomes the CPU thread (checked at the emul_thread assignment when armed). */
	g_ve_owner.store(pthread_self(), std::memory_order_release);
	g_ve_owner_set.store(true, std::memory_order_release);
	const char *mode = getenv("NS_VIRT_EVENTS");
	const enum ns_virt_events_parse_result m = ns_virt_events_parse_mode(mode);
	if (m == NS_VIRT_EVENTS_INVALID) {
		fprintf(stderr, "[VIRT-EVENTS] FATAL NS_VIRT_EVENTS=%s is not recognised (only 'cpu'; "
		        "unset, 'off' or '0' mean host threads write directly) -- refusing to guess\n",
		        mode);
		exit(2);
	}
	if (m != NS_VIRT_EVENTS_ARMED) {
		if (ns_detlog_armed()) {
			g_ve_witness_on = true;   /* control arm: the witness runs, the ring does not */
			atexit(ns_virt_events_report);
		}
		return;
	}
	ns_virt_events_rt *st = ns_virt_events_state();
	st->ring.init();
	st->kick.store(0, std::memory_order_relaxed);
	st->timers_dirty.store(0, std::memory_order_relaxed);
	st->timer_service.store(0, std::memory_order_relaxed);
	if (ns_virt_tick_armed()) {
		/* #2000 budget: min(tick, DEC, next timer).  timer_deadline starts at "none"; the
		 * first CPU poll (raised at CPU start) computes it. */
		g_ve_icount = true;
		ns_virt_tick_rt *s = ns_virt_tick_state();
		s->timer_deadline = UINT64_MAX;
		s->timer_armed = 1;
		ns_virt_tick_rearm(s);
	}
	g_ve_witness_on = true;
	EventSchedulerSetFireObserver(ve_sched_fire_observer);
	std::atomic_thread_fence(std::memory_order_release);
	st->armed = 1;
	atexit(ns_virt_events_report);
	fprintf(stderr, "[VIRT-EVENTS] ARMED mode=cpu ring=%u records.  Host threads queue "
	        "SetInterruptFlag (flag OR, 0x3f00 vector byte, IRP cells, host PIC edge), tick_func's "
	        "0x16a/0x20c writes and PIC tick pieces; the CPU thread applies them in check_spcflags. "
	        "EventScheduler callbacks fire on the CPU thread: %s.  STILL ASYNCHRONOUS: when a host "
	        "event is produced (input stamping, audio drain, display, serial/ether data), the "
	        "tick thread's ADB service and backstop kicks.\n",
	        (unsigned)NS_VE_RING_CAP,
	        g_ve_icount ? "at NS_VIRT_TICK work deadlines, budget = min(tick, DEC, next timer); "
	                      "the pump only wakes idle waits"
	                    : "when the pump (host time) finds a deadline due -- NS_VIRT_TICK=icount "
	                      "is not armed, so WHEN is still host-chosen");
	fflush(stderr);
}

/*
 *  Disable interrupts
 */

void DisableInterrupt(void)
{
#if EMULATED_PPC
	WriteMacInt32(XLM_IRQ_NEST, int32(ReadMacInt32(XLM_IRQ_NEST)) + 1);
#else
	atomic_add((int *)XLM_IRQ_NEST, 1);
#endif
}


/*
 *  Enable interrupts
 */

void EnableInterrupt(void)
{
#if EMULATED_PPC
	WriteMacInt32(XLM_IRQ_NEST, int32(ReadMacInt32(XLM_IRQ_NEST)) - 1);
#else
	atomic_add((int *)XLM_IRQ_NEST, -1);
#endif
}


/*
 *  USR2 handler
 */

#if !EMULATED_PPC
void sigusr2_handler(int sig, siginfo_t *sip, void *scp)
{
	machine_regs *r = MACHINE_REGISTERS(scp);

#ifdef SYSTEM_CLOBBERS_R2
	// Restore pointer to Thread Local Storage
	set_r2(TOC);
#endif
#ifdef SYSTEM_CLOBBERS_R13
	// Restore pointer to .sdata section
	set_r13(R13);
#endif

#ifdef USE_SDL_VIDEO
	// We must fill in the events queue in the same thread that did call SDL_SetVideoMode()
	if (!SDLVideoMainLoopActive())
		SDL_PumpEvents();
#endif

	// Do nothing if interrupts are disabled
	if (*(int32 *)XLM_IRQ_NEST > 0)
		return;

	// Disable MacOS stack sniffer
	WriteMacInt32(0x110, 0);

	// Interrupt action depends on current run mode
	switch (ReadMacInt32(XLM_RUN_MODE)) {
		case MODE_68K:
			// 68k emulator active, trigger 68k interrupt level 1
			WriteMacInt16(ReadMacInt32(0x67c), 1);
			r->cr() |= ReadMacInt32(0x674);
			break;

#if INTERRUPTS_IN_NATIVE_MODE
		case MODE_NATIVE:
			// 68k emulator inactive, in nanokernel?
			if (r->gpr(1) != KernelDataAddr) {

				// Set extra stack for SIGSEGV handler
				sigaltstack(&extra_stack, NULL);
				
				// Prepare for 68k interrupt level 1
				WriteMacInt16(ReadMacInt32(0x67c), 1);
				WriteMacInt32(ReadMacInt32(0x658) + 0xdc, ReadMacInt32(ReadMacInt32(0x658) + 0xdc) | ReadMacInt32(0x674));

				// Execute nanokernel interrupt routine (this will activate the 68k emulator)
				DisableInterrupt();
				if (ROMType == ROMTYPE_NEWWORLD)
					ppc_interrupt(ROMBase + 0x312b1c, KernelDataAddr);
				else
					ppc_interrupt(ROMBase + 0x312a3c, KernelDataAddr);

				// Reset normal stack
				sigaltstack(&sig_stack, NULL);
			}
			break;
#endif

#if INTERRUPTS_IN_EMUL_OP_MODE
		case MODE_EMUL_OP:
			// 68k emulator active, within EMUL_OP routine, execute 68k interrupt routine directly when interrupt level is 0
			if ((ReadMacInt32(XLM_68K_R25) & 7) == 0) {

				// Set extra stack for SIGSEGV handler
				sigaltstack(&extra_stack, NULL);
#if 1
				// Execute full 68k interrupt routine
				M68kRegisters r;
				uint32 old_r25 = ReadMacInt32(XLM_68K_R25);	// Save interrupt level
				WriteMacInt32(XLM_68K_R25, 0x21);			// Execute with interrupt level 1
				static const uint16 proc[] = {
					0x3f3c, 0x0000,		// move.w	#$0000,-(sp)	(fake format word)
					0x487a, 0x000a,		// pea		@1(pc)			(return address)
					0x40e7,				// move		sr,-(sp)		(saved SR)
					0x2078, 0x0064,		// move.l	$64,a0
					0x4ed0,				// jmp		(a0)
					M68K_RTS			// @1
				};
				Execute68k((uint32)proc, &r);
				WriteMacInt32(XLM_68K_R25, old_r25);		// Restore interrupt level
#else
				// Only update cursor
				if (HasMacStarted()) {
					if (InterruptFlags & INTFLAG_VIA) {
						ClearInterruptFlag(INTFLAG_VIA);
						ADBInterrupt();
						ExecuteNative(NATIVE_VIDEO_VBL);
					}
				}
#endif
				// Reset normal stack
				sigaltstack(&sig_stack, NULL);
			}
			break;
#endif
	}
}
#endif


/*
 *  SIGSEGV handler
 */

#if !EMULATED_PPC
void sigsegv_handler(int sig, siginfo_t *sip, void *scp)
{
	machine_regs *r = MACHINE_REGISTERS(scp);

	// Get effective address
	uint32 addr = r->dar();
	
#ifdef SYSTEM_CLOBBERS_R2
	// Restore pointer to Thread Local Storage
	set_r2(TOC);
#endif
#ifdef SYSTEM_CLOBBERS_R13
	// Restore pointer to .sdata section
	set_r13(R13);
#endif

#if ENABLE_VOSF
	// Handle screen fault
#if SIGSEGV_CHECK_VERSION(1,0,0)
	sigsegv_info_t si;
	si.addr = (sigsegv_address_t)addr;
	si.pc = (sigsegv_address_t)r->pc();
#endif
	extern bool Screen_fault_handler(sigsegv_info_t *sip);
	if (Screen_fault_handler(&si))
		return;
#endif

	// Fault in Mac ROM or RAM or DR Cache?
	bool mac_fault = (r->pc() >= ROMBase) && (r->pc() < (ROMBase + ROM_AREA_SIZE)) || guest_range_ok(r->pc(), RAMBase, RAMSize) || (r->pc() >= DR_CACHE_BASE && r->pc() < (DR_CACHE_BASE + DR_CACHE_SIZE));   // #1173: guest_ptr_bounds.h
	if (mac_fault) {

		// Legacy PC-keyed skip hacks - PARAVIRTUAL ONLY (see sheepshaver_glue.cpp
		// sigsegv handler; MACHINE-LAYER-PLAN.md section 2b). Also disabled on
		// the NS_MMIO_BUS=1 named third config (MachineUsesMMIOBus()) to prevent
		// these hacks from eating MMIO faults before bus dispatch.
		// NOTE: this handler is #if !EMULATED_PPC and is dead code on macOS arm64
		// (EMULATED_PPC=1); this change keeps Linux non-EMULATED_PPC builds correct.
		if (!MachineUsesMMIOBus()) {
			// "VM settings" during MacOS 8 installation
			if (r->pc() == ROMBase + 0x488160 && r->gpr(20) == 0xf8000000) {
				r->pc() += 4;
				r->gpr(8) = 0;
				return;

			// MacOS 8.5 installation
			} else if (r->pc() == ROMBase + 0x488140 && r->gpr(16) == 0xf8000000) {
				r->pc() += 4;
				r->gpr(8) = 0;
				return;

			// MacOS 8 serial drivers on startup
			} else if (r->pc() == ROMBase + 0x48e080 && (r->gpr(8) == 0xf3012002 || r->gpr(8) == 0xf3012000)) {
				r->pc() += 4;
				r->gpr(8) = 0;
				return;

			// MacOS 8.1 serial drivers on startup
			} else if (r->pc() == ROMBase + 0x48c5e0 && (r->gpr(20) == 0xf3012002 || r->gpr(20) == 0xf3012000)) {
				r->pc() += 4;
				return;
			} else if (r->pc() == ROMBase + 0x4a10a0 && (r->gpr(20) == 0xf3012002 || r->gpr(20) == 0xf3012000)) {
				r->pc() += 4;
				return;

			// MacOS 8.6 serial drivers on startup (with DR Cache and OldWorld ROM)
			} else if ((r->pc() - DR_CACHE_BASE) < DR_CACHE_SIZE && (r->gpr(16) == 0xf3012002 || r->gpr(16) == 0xf3012000)) {
				r->pc() += 4;
				return;
			} else if ((r->pc() - DR_CACHE_BASE) < DR_CACHE_SIZE && (r->gpr(20) == 0xf3012002 || r->gpr(20) == 0xf3012000)) {
				r->pc() += 4;
				return;
			}
		}

		// Get opcode and divide into fields
		uint32 opcode = *((uint32 *)r->pc());
		uint32 primop = opcode >> 26;
		uint32 exop = (opcode >> 1) & 0x3ff;
		uint32 ra = (opcode >> 16) & 0x1f;
		uint32 rb = (opcode >> 11) & 0x1f;
		uint32 rd = (opcode >> 21) & 0x1f;
		int32 imm = (int16)(opcode & 0xffff);

		// Analyze opcode
		enum {
			TYPE_UNKNOWN,
			TYPE_LOAD,
			TYPE_STORE
		} transfer_type = TYPE_UNKNOWN;
		enum {
			SIZE_UNKNOWN,
			SIZE_BYTE,
			SIZE_HALFWORD,
			SIZE_WORD
		} transfer_size = SIZE_UNKNOWN;
		enum {
			MODE_UNKNOWN,
			MODE_NORM,
			MODE_U,
			MODE_X,
			MODE_UX
		} addr_mode = MODE_UNKNOWN;
		switch (primop) {
			case 31:
				switch (exop) {
					case 23:	// lwzx
						transfer_type = TYPE_LOAD; transfer_size = SIZE_WORD; addr_mode = MODE_X; break;
					case 55:	// lwzux
						transfer_type = TYPE_LOAD; transfer_size = SIZE_WORD; addr_mode = MODE_UX; break;
					case 87:	// lbzx
						transfer_type = TYPE_LOAD; transfer_size = SIZE_BYTE; addr_mode = MODE_X; break;
					case 119:	// lbzux
						transfer_type = TYPE_LOAD; transfer_size = SIZE_BYTE; addr_mode = MODE_UX; break;
					case 151:	// stwx
						transfer_type = TYPE_STORE; transfer_size = SIZE_WORD; addr_mode = MODE_X; break;
					case 183:	// stwux
						transfer_type = TYPE_STORE; transfer_size = SIZE_WORD; addr_mode = MODE_UX; break;
					case 215:	// stbx
						transfer_type = TYPE_STORE; transfer_size = SIZE_BYTE; addr_mode = MODE_X; break;
					case 247:	// stbux
						transfer_type = TYPE_STORE; transfer_size = SIZE_BYTE; addr_mode = MODE_UX; break;
					case 279:	// lhzx
						transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_X; break;
					case 311:	// lhzux
						transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_UX; break;
					case 343:	// lhax
						transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_X; break;
					case 375:	// lhaux
						transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_UX; break;
					case 407:	// sthx
						transfer_type = TYPE_STORE; transfer_size = SIZE_HALFWORD; addr_mode = MODE_X; break;
					case 439:	// sthux
						transfer_type = TYPE_STORE; transfer_size = SIZE_HALFWORD; addr_mode = MODE_UX; break;
				}
				break;
	
			case 32:	// lwz
				transfer_type = TYPE_LOAD; transfer_size = SIZE_WORD; addr_mode = MODE_NORM; break;
			case 33:	// lwzu
				transfer_type = TYPE_LOAD; transfer_size = SIZE_WORD; addr_mode = MODE_U; break;
			case 34:	// lbz
				transfer_type = TYPE_LOAD; transfer_size = SIZE_BYTE; addr_mode = MODE_NORM; break;
			case 35:	// lbzu
				transfer_type = TYPE_LOAD; transfer_size = SIZE_BYTE; addr_mode = MODE_U; break;
			case 36:	// stw
				transfer_type = TYPE_STORE; transfer_size = SIZE_WORD; addr_mode = MODE_NORM; break;
			case 37:	// stwu
				transfer_type = TYPE_STORE; transfer_size = SIZE_WORD; addr_mode = MODE_U; break;
			case 38:	// stb
				transfer_type = TYPE_STORE; transfer_size = SIZE_BYTE; addr_mode = MODE_NORM; break;
			case 39:	// stbu
				transfer_type = TYPE_STORE; transfer_size = SIZE_BYTE; addr_mode = MODE_U; break;
			case 40:	// lhz
				transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_NORM; break;
			case 41:	// lhzu
				transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_U; break;
			case 42:	// lha
				transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_NORM; break;
			case 43:	// lhau
				transfer_type = TYPE_LOAD; transfer_size = SIZE_HALFWORD; addr_mode = MODE_U; break;
			case 44:	// sth
				transfer_type = TYPE_STORE; transfer_size = SIZE_HALFWORD; addr_mode = MODE_NORM; break;
			case 45:	// sthu
				transfer_type = TYPE_STORE; transfer_size = SIZE_HALFWORD; addr_mode = MODE_U; break;
#if EMULATE_UNALIGNED_LOADSTORE_MULTIPLE
			case 46:	// lmw
				if ((addr % 4) != 0) {
					uint32 ea = addr;
					D(bug("WARNING: unaligned lmw to EA=%08x from IP=%08x\n", ea, r->pc()));
					for (int i = rd; i <= 31; i++) {
						r->gpr(i) = ReadMacInt32(ea);
						ea += 4;
					}
					r->pc() += 4;
					goto rti;
				}
				break;
			case 47:	// stmw
				if ((addr % 4) != 0) {
					uint32 ea = addr;
					D(bug("WARNING: unaligned stmw to EA=%08x from IP=%08x\n", ea, r->pc()));
					for (int i = rd; i <= 31; i++) {
						WriteMacInt32(ea, r->gpr(i));
						ea += 4;
					}
					r->pc() += 4;
					goto rti;
				}
				break;
#endif
		}
	
		// Ignore ROM writes (including to the zero page, which is read-only)
		if (transfer_type == TYPE_STORE &&
			((addr >= ROMBase && addr < ROMBase + ROM_SIZE) ||
			 (addr >= SheepMem::ZeroPage() && addr < SheepMem::ZeroPage() + SheepMem::PageSize()))) {
//			D(bug("WARNING: %s write access to ROM at %08lx, pc %08lx\n", transfer_size == SIZE_BYTE ? "Byte" : transfer_size == SIZE_HALFWORD ? "Halfword" : "Word", addr, r->pc()));
			if (addr_mode == MODE_U || addr_mode == MODE_UX)
				r->gpr(ra) = addr;
			r->pc() += 4;
			goto rti;
		}

		// Ignore illegal memory accesses? (paravirtual only - the newworld
		// profile and the NS_MMIO_BUS=1 third config must abort loudly on
		// unexpected faults so no device access is silently swallowed).
		// NOTE: dead code on macOS arm64 (EMULATED_PPC=1, #if !EMULATED_PPC).
		if (!MachineUsesMMIOBus() && PrefsFindBool("ignoresegv")) {
			if (addr_mode == MODE_U || addr_mode == MODE_UX)
				r->gpr(ra) = addr;
			if (transfer_type == TYPE_LOAD)
				r->gpr(rd) = 0;
			r->pc() += 4;
			goto rti;
		}

		// In GUI mode, show error alert
		if (use_gui) {
			char str[256];
			if (transfer_type == TYPE_LOAD || transfer_type == TYPE_STORE)
				sprintf(str, GetString(STR_MEM_ACCESS_ERR), transfer_size == SIZE_BYTE ? "byte" : transfer_size == SIZE_HALFWORD ? "halfword" : "word", transfer_type == TYPE_LOAD ? GetString(STR_MEM_ACCESS_READ) : GetString(STR_MEM_ACCESS_WRITE), addr, r->pc(), r->gpr(24), r->gpr(1));
			else
				sprintf(str, GetString(STR_UNKNOWN_SEGV_ERR), r->pc(), r->gpr(24), r->gpr(1), opcode);
			ErrorAlert(str);
			QuitEmulator();
			return;
		}
	}

	// For all other errors, jump into debugger (sort of...)
	crash_reason = (sig == SIGBUS) ? "SIGBUS" : "SIGSEGV";
	if (!ready_for_signals) {
		printf("%s\n", crash_reason);
		printf(" sigcontext %p, machine_regs %p\n", scp, r);
		printf(
			"   pc %08lx     lr %08lx    ctr %08lx    msr %08lx\n"
			"  xer %08lx     cr %08lx  \n"
			"   r0 %08lx     r1 %08lx     r2 %08lx     r3 %08lx\n"
			"   r4 %08lx     r5 %08lx     r6 %08lx     r7 %08lx\n"
			"   r8 %08lx     r9 %08lx    r10 %08lx    r11 %08lx\n"
			"  r12 %08lx    r13 %08lx    r14 %08lx    r15 %08lx\n"
			"  r16 %08lx    r17 %08lx    r18 %08lx    r19 %08lx\n"
			"  r20 %08lx    r21 %08lx    r22 %08lx    r23 %08lx\n"
			"  r24 %08lx    r25 %08lx    r26 %08lx    r27 %08lx\n"
			"  r28 %08lx    r29 %08lx    r30 %08lx    r31 %08lx\n",
			r->pc(), r->lr(), r->ctr(), r->msr(),
			r->xer(), r->cr(),
			r->gpr(0), r->gpr(1), r->gpr(2), r->gpr(3),
			r->gpr(4), r->gpr(5), r->gpr(6), r->gpr(7),
			r->gpr(8), r->gpr(9), r->gpr(10), r->gpr(11),
			r->gpr(12), r->gpr(13), r->gpr(14), r->gpr(15),
			r->gpr(16), r->gpr(17), r->gpr(18), r->gpr(19),
			r->gpr(20), r->gpr(21), r->gpr(22), r->gpr(23),
			r->gpr(24), r->gpr(25), r->gpr(26), r->gpr(27),
			r->gpr(28), r->gpr(29), r->gpr(30), r->gpr(31));
		exit(1);
		QuitEmulator();
		return;
	} else {
		// We crashed. Save registers, tell tick thread and loop forever
		build_sigregs(&sigsegv_regs, r);
		emul_thread_fatal = true;
		for (;;) ;
	}
rti:;
}


/*
 *  SIGILL handler
 */

void sigill_handler(int sig, siginfo_t *sip, void *scp)
{
	machine_regs *r = MACHINE_REGISTERS(scp);
	char str[256];

#ifdef SYSTEM_CLOBBERS_R2
	// Restore pointer to Thread Local Storage
	set_r2(TOC);
#endif
#ifdef SYSTEM_CLOBBERS_R13
	// Restore pointer to .sdata section
	set_r13(R13);
#endif

	// Fault in Mac ROM or RAM?
	bool mac_fault = (r->pc() >= ROMBase) && (r->pc() < (ROMBase + ROM_AREA_SIZE)) || guest_range_ok(r->pc(), RAMBase, RAMSize);   // #1173: guest_ptr_bounds.h
	if (mac_fault) {

		// Get opcode and divide into fields
		uint32 opcode = *((uint32 *)r->pc());
		uint32 primop = opcode >> 26;
		uint32 exop = (opcode >> 1) & 0x3ff;
		uint32 ra = (opcode >> 16) & 0x1f;
		uint32 rb = (opcode >> 11) & 0x1f;
		uint32 rd = (opcode >> 21) & 0x1f;
		int32 imm = (int16)(opcode & 0xffff);

		switch (primop) {
			case 9:		// POWER instructions
			case 22:
power_inst:		sprintf(str, GetString(STR_POWER_INSTRUCTION_ERR), r->pc(), r->gpr(1), opcode);
				ErrorAlert(str);
				QuitEmulator();
				return;

			case 31:
				switch (exop) {
					case 83:	// mfmsr
						r->gpr(rd) = 0xf072;
						r->pc() += 4;
						goto rti;

					case 210:	// mtsr
					case 242:	// mtsrin
					case 306:	// tlbie
						r->pc() += 4;
						goto rti;

					case 339: {	// mfspr
						int spr = ra | (rb << 5);
						switch (spr) {
							case 0:		// MQ
							case 22:	// DEC
							case 952:	// MMCR0
							case 953:	// PMC1
							case 954:	// PMC2
							case 955:	// SIA
							case 956:	// MMCR1
							case 957:	// PMC3
							case 958:	// PMC4
							case 959:	// SDA
								r->pc() += 4;
								goto rti;
							case 25:	// SDR1
								r->gpr(rd) = 0xdead001f;
								r->pc() += 4;
								goto rti;
							case 287:	// PVR
								r->gpr(rd) = PVR;
								r->pc() += 4;
								goto rti;
						}
						break;
					}

					case 467: {	// mtspr
						int spr = ra | (rb << 5);
						switch (spr) {
							case 0:		// MQ
							case 22:	// DEC
							case 275:	// SPRG3
							case 528:	// IBAT0U
							case 529:	// IBAT0L
							case 530:	// IBAT1U
							case 531:	// IBAT1L
							case 532:	// IBAT2U
							case 533:	// IBAT2L
							case 534:	// IBAT3U
							case 535:	// IBAT3L
							case 536:	// DBAT0U
							case 537:	// DBAT0L
							case 538:	// DBAT1U
							case 539:	// DBAT1L
							case 540:	// DBAT2U
							case 541:	// DBAT2L
							case 542:	// DBAT3U
							case 543:	// DBAT3L
							case 952:	// MMCR0
							case 953:	// PMC1
							case 954:	// PMC2
							case 955:	// SIA
							case 956:	// MMCR1
							case 957:	// PMC3
							case 958:	// PMC4
							case 959:	// SDA
								r->pc() += 4;
								goto rti;
						}
						break;
					}

					case 29: case 107: case 152: case 153:	// POWER instructions
					case 184: case 216: case 217: case 248:
					case 264: case 277: case 331: case 360:
					case 363: case 488: case 531: case 537:
					case 541: case 664: case 665: case 696:
					case 728: case 729: case 760: case 920:
					case 921: case 952:
						goto power_inst;
				}
		}

		// In GUI mode, show error alert
		if (use_gui) {
			sprintf(str, GetString(STR_UNKNOWN_SEGV_ERR), r->pc(), r->gpr(24), r->gpr(1), opcode);
			ErrorAlert(str);
			QuitEmulator();
			return;
		}
	}

	// For all other errors, jump into debugger (sort of...)
	crash_reason = "SIGILL";
	if (!ready_for_signals) {
		printf("%s\n", crash_reason);
		printf(" sigcontext %p, machine_regs %p\n", scp, r);
		printf(
			"   pc %08lx     lr %08lx    ctr %08lx    msr %08lx\n"
			"  xer %08lx     cr %08lx  \n"
			"   r0 %08lx     r1 %08lx     r2 %08lx     r3 %08lx\n"
			"   r4 %08lx     r5 %08lx     r6 %08lx     r7 %08lx\n"
			"   r8 %08lx     r9 %08lx    r10 %08lx    r11 %08lx\n"
			"  r12 %08lx    r13 %08lx    r14 %08lx    r15 %08lx\n"
			"  r16 %08lx    r17 %08lx    r18 %08lx    r19 %08lx\n"
			"  r20 %08lx    r21 %08lx    r22 %08lx    r23 %08lx\n"
			"  r24 %08lx    r25 %08lx    r26 %08lx    r27 %08lx\n"
			"  r28 %08lx    r29 %08lx    r30 %08lx    r31 %08lx\n",
			r->pc(), r->lr(), r->ctr(), r->msr(),
			r->xer(), r->cr(),
			r->gpr(0), r->gpr(1), r->gpr(2), r->gpr(3),
			r->gpr(4), r->gpr(5), r->gpr(6), r->gpr(7),
			r->gpr(8), r->gpr(9), r->gpr(10), r->gpr(11),
			r->gpr(12), r->gpr(13), r->gpr(14), r->gpr(15),
			r->gpr(16), r->gpr(17), r->gpr(18), r->gpr(19),
			r->gpr(20), r->gpr(21), r->gpr(22), r->gpr(23),
			r->gpr(24), r->gpr(25), r->gpr(26), r->gpr(27),
			r->gpr(28), r->gpr(29), r->gpr(30), r->gpr(31));
		exit(1);
		QuitEmulator();
		return;
	} else {
		// We crashed. Save registers, tell tick thread and loop forever
		build_sigregs(&sigsegv_regs, r);
		emul_thread_fatal = true;
		for (;;) ;
	}
rti:;
}
#endif

/*
 *  Helpers to share 32-bit addressable data with MacOS
 */

/* #2017: the SheepMem ALLOCATION itself ([base, base + size), without the signal
 * stack below it), published unconditionally for the DATA side: the HLE
 * guest-buffer resolver (vm_guest_buffer.cpp) admits it as host-backed.  It must
 * not key on ns_host_thunk_* -- that is the instruction-realm declaration,
 * withheld by NS_HOST_EXEC_SEAL_THUNK=0 or a failed [HOST-EXEC-WINDOW] layout
 * check, neither of which changes whether Mac2HostAddr reaches these bytes.
 * Zero until SheepMem::Init() runs.  Defined here, not with the #1366 globals at
 * the top of the file, so it does not move the line-pinned marker sources in
 * instruments.yaml. */
extern "C" {
uint32 ns_sheepmem_data_base = 0;
uint32 ns_sheepmem_data_size = 0;
}

bool SheepMem::Init(void)
{
	// Size of a native page
	page_size = getpagesize();

	// Allocate SheepShaver globals
#if defined(NATMEM_OFFSET) || defined(MEM_BULK)
	if (vm_mac_acquire_fixed(ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE, size) < 0)
		return false;
	uint8 *adr = Mac2HostAddr(ROM_BASE + ROM_AREA_SIZE + SIG_STACK_SIZE);
	if (vm_init_reserved(adr + size) < 0)
		return false;
#else
	uint8 *adr = vm_mac_acquire(size);
#endif
	if (adr == VM_MAP_FAILED)
		return false;
	proc = base = Host2MacAddr(adr);
	// Allocate page with all bits set to 0, right in the middle
	// This is also used to catch undesired overlaps between proc and data areas
	zero_page = proc + (size / 2);
	Mac_memset(zero_page, 0, page_size);
	if (vm_protect(Mac2HostAddr(zero_page), page_size, VM_PAGE_READ) < 0)
		return false;

#if EMULATED_PPC
	sig_stack = ROMEnd;
#endif

	data = base + size;
	/* #1366: declare the ROM area and this thunk region to the instruction
	 * realm classifier, but only while one ROM-relative host offset genuinely
	 * addresses both. The signal stack between them is deliberately left
	 * undeclared: it is a stack, so a fetch into it is a real wild-branch
	 * signal and must keep raising ISI. */
	/* #1366 E1 (EXPERIMENTAL SCAFFOLDING, default ON = ship behaviour):
	 * NS_HOST_EXEC_SEAL_THUNK=0 withholds ONLY the SheepMem declaration, so a
	 * run can measure what the VM-on video bridge does with the thunk region
	 * unsealed -- either the pre-#1369 broken state (the positive control that
	 * the gate really does disarm the seal) or, with the escape word inlined
	 * into the driver, a bridge that no longer needs the seal at all.  The ROM
	 * AREA declaration is deliberately NOT gated with it: that half fixes a
	 * different range and is not what E1 is about. */
	ns_sheepmem_window_base = (uint32)ROM_BASE + ROM_AREA_SIZE;
	ns_sheepmem_window_size =
		(uint32)((base + size) - ((uintptr)ROM_BASE + ROM_AREA_SIZE));
	ns_sheepmem_data_base = (uint32)base;
	ns_sheepmem_data_size = size;
	const char *seal_thunk_env = getenv("NS_HOST_EXEC_SEAL_THUNK");
	const bool declare_thunk =
		!(seal_thunk_env && strcmp(seal_thunk_env, "0") == 0);
	if (ROMBaseHost && Mac2HostAddr(ROM_BASE) == ROMBaseHost &&
	    base >= (uintptr)ROM_BASE + ROM_AREA_SIZE &&
	    Mac2HostAddr((uint32)base) == ROMBaseHost + (base - (uintptr)ROM_BASE)) {
		ns_host_rom_area_size = ROM_AREA_SIZE;
		if (declare_thunk) {
			ns_host_thunk_base = (uint32)base;
			ns_host_thunk_size = size;
		}
		fprintf(stderr, "[HOST-EXEC-WINDOW] rom_area=%08x+%08x thunk=%08x+%08x "
		        "declared_thunk=%d (NS_HOST_EXEC_SEAL_THUNK)\n",
		        (uint32)ROM_BASE, (uint32)ROM_AREA_SIZE, (uint32)base,
		        (uint32)size, declare_thunk ? 1 : 0);
	} else {
		fprintf(stderr, "[HOST-EXEC-WINDOW] NOT DECLARED: rom_host=%p "
		        "mac2host(rom)=%p base=%08x -- VM-on fetches into the ROM "
		        "patch area and SheepMem will keep taking an architectural ISI\n",
		        (void *)ROMBaseHost, (void *)Mac2HostAddr(ROM_BASE),
		        (uint32)base);
	}
	/* HEAVY snapshots its 68k NATMEM_EMU view before this late SheepMem
	 * allocation. Mirror the complete aperture once so generated 68k procedures
	 * and downward-growing temporaries share the bytes written through NATMEM;
	 * otherwise a valid callback thunk faults before its first instruction. */
	if (ns_m18_natmem_emu_base &&
	    ns_m18_natmem_emu_topup(base, base + size) != size) {
		fprintf(stderr, "[HEAVY-68K] SheepMem NATMEM_EMU top-up incomplete\n");
		return false;
	}
	return true;
}

void SheepMem::Exit(void)
{
	if (data) {
		// Delete SheepShaver globals
		vm_mac_release(base, size);

#if EMULATED_PPC
		// Delete alternate stack for PowerPC interrupt routine
		vm_mac_release(sig_stack, SIG_STACK_SIZE);
#endif
	}
}


/*
 *  Display alert
 */

#ifdef ENABLE_GTK
static GCallback dl_destroyed(GtkWidget *dialog)
{
	gtk_widget_destroy(dialog);
	gtk_main_quit();
	return NULL;
}

void display_alert(int title_id, int prefix_id, int button_id, const char *text)
{
	GtkWidget *dialog = gtk_message_dialog_new(NULL,
	                                           GTK_DIALOG_MODAL,
	                                           GTK_MESSAGE_WARNING,
	                                           GTK_BUTTONS_NONE,
	                                           GetString(title_id), NULL);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog), "%s", text);
	gtk_dialog_add_button(GTK_DIALOG(dialog), GetString(button_id), GTK_RESPONSE_CLOSE);
	g_signal_connect(dialog, "response", G_CALLBACK(dl_destroyed), NULL);
	gtk_widget_show(dialog);

	gtk_main();
}
#endif


/*
 *  Display error alert
 */

void ErrorAlert(const char *text)
{
	if (gui_connection) {
		if (rpc_method_invoke(gui_connection, RPC_METHOD_ERROR_ALERT, RPC_TYPE_STRING, text, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR &&
			rpc_method_wait_for_reply(gui_connection, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR)
			return;
	}
#ifdef ENABLE_GTK
#ifndef USE_SDL_VIDEO
	if (x_display == NULL) {
		printf(GetString(STR_SHELL_ERROR_PREFIX), text);
		return;
	}
#endif
	VideoQuitFullScreen();
	display_alert(STR_ERROR_ALERT_TITLE, STR_GUI_ERROR_PREFIX, STR_QUIT_BUTTON, text);
#else
	printf(GetString(STR_SHELL_ERROR_PREFIX), text);
#endif
}


/*
 *  Display warning alert
 */

void WarningAlert(const char *text)
{
	if (gui_connection) {
		if (rpc_method_invoke(gui_connection, RPC_METHOD_WARNING_ALERT, RPC_TYPE_STRING, text, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR &&
			rpc_method_wait_for_reply(gui_connection, RPC_TYPE_INVALID) == RPC_ERROR_NO_ERROR)
			return;
	}
#ifdef ENABLE_GTK
#ifndef USE_SDL_VIDEO
	if (x_display == NULL) {
		printf(GetString(STR_SHELL_WARNING_PREFIX), text);
		return;
	}
#endif
	display_alert(STR_WARNING_ALERT_TITLE, STR_GUI_WARNING_PREFIX, STR_OK_BUTTON, text);
#else
	printf(GetString(STR_SHELL_WARNING_PREFIX), text);
#endif
}


/*
 *  Display choice alert
 */

bool ChoiceAlert(const char *text, const char *pos, const char *neg)
{
	printf(GetString(STR_SHELL_WARNING_PREFIX), text);
	return false;	//!!
}
