/*
 *  main_unix.cpp - Emulation core, Unix implementation
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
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

/*
 *  NOTES:
 *
 *  See main_beos.cpp for a description of the three operating modes.
 *
 *  In addition to that, we have to handle the fact that the MacOS ABI
 *  is slightly different from the SysV ABI used by Linux:
 *    - Stack frames are different (e.g. LR is stored in 8(r1) under
 *      MacOS, but in 4(r1) under Linux)
 *    - There is a pointer to Thread Local Storage (TLS) under Linux with
 *      recent enough glibc. This is r2 in 32-bit mode and r13 in
 *      64-bit mode (PowerOpen/AIX ABI)
 *    - r13 is used as a small data pointer under Linux (but appearently
 *      it is not used this way? To be sure, we specify -msdata=none
 *      in the Makefile)
 *    - There are no TVECTs under Linux; function pointers point
 *      directly to the function code
 *  The Execute*() functions have to account for this. Additionally, we
 *  cannot simply call MacOS functions by getting their TVECT and jumping
 *  to it. Such calls are done via the call_macos*() functions in
 *  asm_linux.S that create a MacOS stack frame, load the TOC pointer
 *  and put the arguments into the right registers.
 *
 *  As on the BeOS, we have to specify an alternate signal stack because
 *  interrupts (and, under Linux, Low Memory accesses) may occur when r1
 *  is pointing to the Kernel Data or to Low Memory. There is one
 *  problem, however, due to the alternate signal stack being global to
 *  all signal handlers. Consider the following scenario:
 *    - The main thread is executing some native PPC MacOS code in
 *      MODE_NATIVE, running on the MacOS stack (somewhere in the Mac RAM).
 *    - A SIGUSR2 interrupt occurs. The kernel switches to the signal
 *      stack and starts executing the SIGUSR2 signal handler.
 *    - The signal handler sees the MODE_NATIVE and calls ppc_interrupt()
 *      to handle a native interrupt.
 *    - ppc_interrupt() sets r1 to point to the Kernel Data and jumps to
 *      the nanokernel.
 *    - The nanokernel accesses a Low Memory global (most likely one of
 *      the XLMs), a SIGSEGV occurs.
 *    - The kernel sees that r1 does not point to the signal stack and
 *      switches to the signal stack again, thus overwriting the data that
 *      the SIGUSR2 handler put there.
 *  The same problem arises when calling ExecutePPC() inside the MODE_EMUL_OP
 *  interrupt handler.
 *
 *  The solution is to set the signal stack to a second, "extra" stack
 *  inside the SIGUSR2 handler before entering the Nanokernel or calling
 *  ExecutePPC (or any function that might cause a mode switch). The signal
 *  stack is restored before exiting the SIGUSR2 handler.
 *
 *  Note that POSIX standard says you can't modify the alternate
 *  signal stack while the process is executing on it. There is a
 *  hackaround though: we install a trampoline SIGUSR2 handler that
 *  sets up an alternate stack itself and calls the real handler.
 *  Then, when we call sigaltstack() there, we no longer get an EPERM,
 *  i.e. it now works.
 *
 *  TODO:
 *    check if SIGSEGV handler works for all registers (including FP!)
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
#include "ns_sigpipe.h"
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
#include "ati_pm4_runtime.h"
#include "newworld_bus_wiring.h"
#include "machine_restart.h"
#include "unix_lifecycle.h"
// Constants
const char ROM_FILE_NAME[] = "ROM";
const char ROM_FILE_NAME2[] = "Mac OS ROM";

static constexpr uint32 guest_main_ram_base(bool newworld_profile)
{
	return newworld_profile ? (uint32)RAM_BASE : (uint32)PARAVIRTUAL_RAM_BASE;
}

static_assert(guest_main_ram_base(true) == 0,
	"the NewWorld machine exposes DRAM from physical page zero");
static_assert(guest_main_ram_base(false) == 0x10000000,
	"paravirtual keeps its historical logical-RAM window");

static constexpr uint32 guest_lowmem_aperture_size(uint32 ram_base,
	bool trampoline_boot, bool newworld)
{
	return ram_base == 0 ? 0
	     : (trampoline_boot ? ram_base : (newworld ? 0x2000000 : 0x800000));
}

static_assert(guest_lowmem_aperture_size(0, false, false) == 0,
	"physical-zero RAM contains the OldWorld low-memory aperture");
static_assert(guest_lowmem_aperture_size(0, true, true) == 0,
	"physical-zero RAM contains the Trampoline low-memory aperture");
static_assert(guest_lowmem_aperture_size(0x10000000, false, false) == 0x800000,
	"high-based OldWorld keeps its historical low-memory aperture");
static_assert(guest_lowmem_aperture_size(0x10000000, true, true) == 0x10000000,
	"high-based Trampoline keeps the full physical-zero window");


// Global variables (exported)
#if !EMULATED_PPC
void *TOC = NULL;		// Pointer to Thread Local Storage (r2)
void *R13 = NULL;		// Pointer to .sdata section (r13 under Linux)
#endif
uint32 RAMBase;			// Base address of Mac RAM
uint32 RAMSize;			// Size of Mac RAM
uint32 ROMBase;			// Base address of Mac ROM
uint32 KernelDataAddr;	// Address of Kernel Data
uint32 BootGlobsAddr;	// Address of BootGlobs structure at top of Mac RAM
uint32 DRCacheAddr;		// Address of DR Cache
uint32 PVR;				// Theoretical PVR
int64 CPUClockSpeed;	// Processor clock speed (Hz)
int64 BusClockSpeed;	// Bus clock speed (Hz)
int64 TimebaseSpeed;	// Timebase clock speed (Hz)
uint8 *RAMBaseHost;		// Base address of Mac RAM (host address space)
uint8 *ROMBaseHost;		// Base address of Mac ROM (host address space)
uint32 ROMEnd;

/* #1366 -- the emulator's own relocated R+X window, declared for the VM-on
 * instruction realm classifier (vm_instruction_realm.cpp).
 *
 * WHY: with MSR[IR]=1 the guest's BAT/SR/HTAB decide every fetch, and the guest
 * has no reason to map anything at 0x50xxxxxx -- the real machine keeps its ROM
 * at 0xffc00000 and has no SheepMem at all. Fetching a callback WE published
 * into that window therefore takes an architectural ISI (~580x per park run,
 * #1358/#1366) for a reason that is ours, not the guest's. Declaring the window
 * is what lets the fetch resolve against the host bytes instead.
 *
 * ZERO MEANS "NOT DECLARED", and the classifier then behaves exactly as it did
 * before #1366. These are published only from SheepMem::Init(), and only after
 * it has PROVED that ROMBaseHost-relative addressing actually reaches the
 * region -- the classifier hands back one ROM-relative offset, so a
 * non-linear host mapping must fail closed rather than read the wrong page. */
extern "C" {
uint32 ns_host_rom_area_size = 0;
uint32 ns_host_thunk_base = 0;
/* #1366 E2: the SheepMem window as ALLOCATED, published unconditionally and
 * separately from the seal declaration above.  They are the same numbers today
 * but not the same fact: NS_HOST_EXEC_SEAL_THUNK=0 withholds the declaration,
 * and a data-side census keyed on the declaration would go silently blind on
 * exactly the arms E1 runs -- a zero from an instrument that cannot see. */
uint32 ns_sheepmem_window_base = 0;
uint32 ns_sheepmem_window_size = 0;
uint32 ns_host_thunk_size = 0;
}
// vde switch variable
char* vde_sock;

#if defined(__APPLE__) && defined(__x86_64__) || defined(MEM_BULK)
uint8 gZeroPage[0x3000], gKernelData[0x2000];
#endif

// Global variables
#ifndef USE_SDL_VIDEO
char *x_display_name = NULL;				// X11 display name
Display *x_display = NULL;					// X11 display handle
#ifdef X11_LOCK_TYPE
X11_LOCK_TYPE x_display_lock = X11_LOCK_INIT; // X11 display lock
#endif
#endif

int zero_fd = 0;						// FD of /dev/zero
bool lm_area_mapped = false;			// Flag: Low Memory area mmap()ped
uint32_t guest_data_lowmem_size = 0;	// Actual separately acquired phys-0 extent
uintptr_t guest_data_lowmem_host_base = 0;	// Raw host coordinate; address zero is valid
static bool ns_wave1_dr_alias_mapped = false;	// Flag: 0xFF000000-0xFFFFFFFF Wave-1 DR alias acquired

uint32_t ns_rpc_guest_lowmem_aperture_size(void)
{
	return lm_area_mapped ? guest_data_lowmem_size : 0u;
}

bool ns_rpc_wave1_dr_alias_mapped(void)
{
	return ns_wave1_dr_alias_mapped;
}
bool rom_area_mapped = false;		// Flag: Mac ROM mmap()ped
bool ram_area_mapped = false;		// Flag: Mac RAM mmap()ped
bool dr_cache_area_mapped = false;	// Flag: Mac DR Cache mmap()ped
bool dr_emulator_area_mapped = false;// Flag: Mac DR Emulator mmap()ped
bool fb_aperture_mapped = false;			// Flag: M11 framebuffer aperture mmap()ped (quiet mode)
bool ns_m11_fb = false;						// Gate: NS_M11_FB=1 framebuffer aperture active
uint32_t fb_aperture_base = 0;				// Guest base of framebuffer aperture (0x81000000)
uint32_t fb_aperture_size = 0;				// Complete PCI BAR span, not merely visible pixels
uint32_t fb_scanout_base = 0;				// Guest address presented by SDL as the frame buffer
bool display_device_on = false;		// #336 coherent PCI display endpoint
bool ati_apertures_on = false;		// #331 real Rage128 BAR0/APER0/APER1 topology
bool ati_agp_topology_on = false;	// #331 separate UniNorth AGP root/config/IRQ
bool display_control_on = false;		// Synthetic NSDP BAR1 exists only outside ATI topology
bool fb_aperture_alias_views = false;	// Two 32 MiB VAs share one ATI VRAM object
KernelData *kernel_data;				// Pointer to Kernel Data
EmulatorData *emulator_data;

uint8 last_xpram[XPRAM_SIZE];		// Buffer for monitoring XPRAM changes

bool nvram_thread_active = false;	// Flag: NVRAM watchdog installed
std::atomic<bool> nvram_thread_cancel(false);	// Flag: Cancel NVRAM thread
pthread_mutex_t nvram_thread_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t nvram_thread_cv = PTHREAD_COND_INITIALIZER;
pthread_t nvram_thread;				// NVRAM watchdog
bool tick_thread_active = false;		// Flag: MacOS thread installed
std::atomic<bool> tick_thread_cancel(false);	// Flag: Cancel 60Hz thread
pthread_mutex_t tick_thread_mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t tick_thread_cv = PTHREAD_COND_INITIALIZER;
pthread_t tick_thread;				// 60Hz thread
std::atomic<bool> g_nw_irp_staged(false);	// One-shot per boot generation: live IRP cells staged
extern "C" int SheepDRPastEarlyInit(void);	// S62c: 68k DR advanced past early ROM init (event-gate for the host tick)
extern "C" int SheepNkExtVectorLive(void);	// #284: NK has published its EXT vector at the LIVE KDP (60Hz drive precondition)
/* #1653: the NS_EXIT_RAMDUMP writer (sheepshaver_glue.cpp), callable once from Quit() while guest
 * RAM is still mapped. Once-guarded; a no-op when the gate is unset or the image is already out. */
extern "C" void ns_exit_ramdump_now(void);
extern "C" void ns_power_receipt_at_exit(const char *why);  /* emul_op.cpp (#2502) */
extern "C" void ns_s1_report_before_release(void);  /* ppc-execute.cpp (#1621 S1a) */
extern "C" void SheepResetNewWorldBootLatches(void);
extern "C" void SheepResetDRBootLatches(void);
extern "C" uint32_t SheepGetLiveKDPBase(void);	// CGRP-INJECT-TEST: live SDR1-derived KDP base (0 until NK publishes its EXT vector)
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea);	// dual-page-aware (EMU-low-mem + NATMEM) guarded guest reader (0xffffffff sentinel)
extern "C" bool ns_m18_bootstate_write32(uint32_t ea, uint32_t val);	// RESEARCH-ONLY dual-page guest writer (#681 interventions)
extern "C" void ns_m18_mark_guest_mem_gone(void);	// teardown guard for the diagnostic readers
extern "C" void ns_pt_prof_snapshot_owners(void);	// #15 PT_PROF owner snapshot before unmap
pthread_t emul_thread;				// MacOS thread


extern "C" void ns_boot_phase_mark(const char *name)
{
	/* Keep the production path to one cached branch at the handful of existing
	 * semantic transitions. CLOCK_MONOTONIC is shared by every producer thread,
	 * so the harness can order phases without borrowing guest Ticks or inferring
	 * timestamps from nearby log lines. */
	static int enabled = -1;
	if (enabled < 0) {
		const char *value = getenv("NS_BOOT_PHASES");
		enabled = value && *value && strcmp(value, "0") != 0;
	}
	if (!enabled || !name || !*name)
		return;
	struct timespec now = {};
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return;
	const uint64_t monotonic_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000) +
	                              (uint64_t)now.tv_nsec;
	flockfile(stderr);
	fprintf(stderr, "[BOOT-PHASE] name=%s monotonic_ns=%llu\n", name,
	        (unsigned long long)monotonic_ns);
	fflush(stderr);
	funlockfile(stderr);
	/* Platform deltas are taken only at the two named semantic boundaries.
	 * Keeping this outside the stdio lock avoids nesting the ledger's own
	 * fail-closed output under the phase line. */
	ns_boot_phase_platform_mark(name);
}
static int use_gui = -1;   					// Override prefs and show gui

bool ready_for_signals = false;		// Handler installed, signals can be sent

#if EMULATED_PPC
uintptr sig_stack = 0;				// Stack for PowerPC interrupt routine
#else
struct sigaction sigusr2_action;		// Interrupt signal (of emulator thread)
struct sigaction sigsegv_action;		// Data access exception signal (of emulator thread)
struct sigaction sigill_action;		// Illegal instruction signal (of emulator thread)
stack_t sig_stack;					// Stack for signal handlers
stack_t extra_stack;					// Stack for SIGSEGV inside interrupt handler
bool emul_thread_fatal = false;		// Flag: MacOS thread crashed, tick thread shall dump debug output
sigregs sigsegv_regs;				// Register dump when crashed
const char *crash_reason = NULL;		// Reason of the crash (SIGSEGV, SIGBUS, SIGILL)
#endif

rpc_connection_t *gui_connection = NULL;	// RPC connection to the GUI
const char *gui_connection_path = NULL;	// GUI connection identifier

// Shutdown/restart flags (set by emul_op handlers, read by main loop)
bool power_off_requested = false;
bool restart_requested = false;

// E2E harness: host-requested clean guest shutdown. SIGUSR1 sets this
// (async-signal-safe — just a flag); the guest idle hook (OP_IDLE_TIME) injects the ADB Power
// key with dwell. SIGUSR1 is free here (SIGUSR2 is the nanokernel's interrupt mechanism).
volatile int host_shutdown_requested = 0;
volatile int host_restart_requested = 0;
static void sigusr1_handler(int)
{
	// The last request wins. A Restart can still be pending while a sleeping guest wakes
	// (power_request_waits_for_wake), and who then asks for Shut Down wants that. The other
	// way round needs nothing: with both flags set, e2e_check_host_shutdown restarts.
	// Clear before the set, so that a signal in between never leaves both flags clear.
	host_restart_requested = 0;
	host_shutdown_requested = 1;
}
static void sighup_handler(int)
{
	host_restart_requested = 1;
}

// NS_TERM_DUMP safe-drain (#101 tooling, #2974 CPU quiesce). Block SIGTERM
// process-wide (in main(), before any thread spawns, so all threads inherit the
// block) and drain it here from a dedicated thread via sigwait — i.e. NORMAL thread
// context, not a signal handler. On the non-native-wire NS_TERM_DUMP path, #2974
// requests a bounded CPU unwind (ns_request_cpu_exec_return -> SPCFLAG_CPU_TERMINAL_UNWIND
// via NsCpuRef) and waits up to 2000 ms for emul_func() to unwind before Quit()
// destroys guest RAM. When the CPU quiesces in time, the CPU/main thread itself
// emits the receipt and calls exit(1) so atexit dumps never race a live CPU. Only
// if the CPU was not started, already stopped, or fails to unwind within the bound
// does this thread fall back to off-thread exit(1) with a truthful receipt
// (cpu=quiesced|live-timeout|not-started|already-stopped). Native-wire also uses
// this sigwait thread, requesting normal Quit() teardown via RequestHostForceQuit.
// Other runs take SIGTERM on ns_term_route_thread (#2958, ns_term_route.h).
// g_ns_term_draining is set before quiesce so [DUMP-DONE] runs pre-barrier dumps
// and _exit(0)s without SDL_Quit, and [FB-DIRTY] skips its 16MB scan.
#if EMULATED_PPC
extern "C" void ns_request_cpu_exec_return(void);
#endif



volatile sig_atomic_t g_ns_term_draining = 0;

ns_term_drain::Controller &ns_term_dump_drain_controller(void)
{
	/* Immortal singleton: never destroyed by static destructors during exit(1)
	 * while a late-unwinding CPU thread may be parked in park_until_process_exit(). */
	static ns_term_drain::Controller *const instance =
	    new ns_term_drain::Controller();
	return *instance;
}

void ns_term_dump_emit_receipt(const ns_term_drain::Result &res)
{
	char receipt[160];
	ns_term_drain::format_receipt(res, receipt, sizeof(receipt));
	fprintf(stderr,
	        "[TERM-DUMP] SIGTERM received - draining atexit dumps from safe context\n"
	        "%s\n",
	        receipt);
	fflush(stderr);
}

static void *ns_term_dump_drain(void *)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	int sig = 0;
	while (sigwait(&set, &sig) != 0 || sig != SIGTERM) {}

	if (ns_nvram::native_wire_handle_sigterm()) {
		/* CPU unwind owns counters/teardown.  #2985: keep waiting; each further TERM is
		 * another unwind request (nvram_native_wire.cpp), never a raw kill. */
		ns_nvram::native_wire_further_sigterms(&set);
		return NULL;
	}
	ns_term_drain::Controller &ctrl = ns_term_dump_drain_controller();
	const ns_term_drain::Result res = ctrl.drain(
	    ns_term_drain::kDefaultQuiesceTimeoutMs,
	    [](bool cpu_running) {
		    g_ns_term_draining = 1;
		    /* Request only while the CPU is live so it performs the bounded guest-memory
		     * copy at a safe execution boundary. Timeout remains an explicit non-measurement. */
		    if (cpu_running)
			    (void)ns_nk_integrity_term_request_and_wait(250);
	    },
	    []() {
		    vm_sleep_abort_for_shutdown();
#if EMULATED_PPC
		    ns_request_cpu_exec_return();
		    ns_cpu_pace_wake_waiters();
#endif
	    },
	    [](const ns_term_drain::Result &r) {
		    ns_term_dump_emit_receipt(r);
		    exit(1);   // fallback off-thread exit if CPU was not started or timed out
	    });
	if (res.outcome == ns_term_drain::Outcome::AlreadyStopped) {
		char receipt[160];
		ns_term_drain::format_receipt(res, receipt, sizeof(receipt));
		fprintf(stderr, "%s\n", receipt);
		fflush(stderr);
	}
	return NULL;
}

static bool kernel_data_init(void);
static bool shm_map_address(int kernel_area, uint32 addr);


/*
 *  Memory management helpers
 */

uint8 *vm_mac_acquire(uint32 size)
{
	return (uint8 *)vm_acquire(size);
}

int vm_mac_acquire_fixed(uint32 addr, uint32 size)
{
	void *host = Mac2HostAddr(addr);
	newsheep::placement::history().before_replacement(host, size);
	return vm_acquire_fixed(host, size);
}

uint8 *vm_mac_raw_host(uint32 addr)
{
#if EMULATED_PPC
	return (uint8 *)(VMBaseDiff + vm_wrap_address(addr));
#else
	return (uint8 *)(uintptr)addr;
#endif
}

int vm_mac_release(uint32 addr, uint32 size)
{
	void *host = Mac2HostAddr(addr);
	newsheep::placement::history().before_replacement(host, size);
	return vm_release(host, size);
}

void report_framebuffer_dirty(void)
{
	if (!fb_aperture_mapped || !fb_scanout_base)
		return;
	const uint64_t visible_bytes64 =
	    (uint64_t)VModes[cur_mode].viRowBytes * VModes[cur_mode].viYsize;
	const uint64_t scanout_offset =
	    (uint64_t)fb_scanout_base - fb_aperture_base;
	if (visible_bytes64 == 0 || scanout_offset >= fb_aperture_size ||
	    visible_bytes64 > (uint64_t)fb_aperture_size - scanout_offset) {
		fprintf(stderr,
		        "[FB-DIRTY] invalid visible extent: base=0x%08x bytes=0x%llx "
		        "outside BAR0=0x%08x+0x%x\n", fb_scanout_base,
		        (unsigned long long)visible_bytes64, fb_aperture_base,
		        fb_aperture_size);
		return;
	}
	const uint8_t *bytes = (const uint8_t *)Mac2HostAddr(fb_scanout_base);
	const uint32_t *words = (const uint32_t *)bytes;
	const uint32_t visible_bytes = (uint32_t)visible_bytes64;
	uint64_t non_zero_words = 0;
	for (uint32_t i = 0; i < visible_bytes / 4; ++i)
		if (words[i])
			++non_zero_words;
	bool non_zero_tail = false;
	for (uint32_t i = visible_bytes & ~3u; i < visible_bytes; ++i)
		if (bytes[i])
			non_zero_tail = true;
	fprintf(stderr,
	        "[FB-DIRTY] base=0x%08x bytes=0x%x non_zero_words=%llu "
	        "non_zero_tail=%u\n", fb_scanout_base, visible_bytes,
	        (unsigned long long)non_zero_words, non_zero_tail ? 1u : 0u);
}


/*
 *  Main program
 */

static void usage(const char *prg_name)
{
	printf("Usage: %s [OPTION...]\n", prg_name);
	printf("\nUnix options:\n");
	printf("  --display STRING\n    X display to use\n");
	PrefsPrintUsage();
	exit(0);
}

static bool valid_vmdir(const char *path)
{
	const int suffix_len = sizeof(".sheepvm") - 1;
	int len = strlen(path);
	if (len && path[len - 1] == '/') // to support both ".sheepvm" and ".sheepvm/"
		len--;
	if (len > suffix_len && !strncmp(path + len - suffix_len, ".sheepvm", suffix_len)) {
		struct stat d;
		if (!stat(path, &d) && S_ISDIR(d.st_mode)) {
			return true;
		}
	}
	return false;
}

static NsCpuModelDecision ns_resolve_cpu_model_or_exit(void)
{
	const NsCpuModelDecision d = ns_cpu_model_resolve(getenv("NS_CPU_MODEL"));
	if (!d.valid) {
		fprintf(stderr,
		        "[CPU-MODEL] REFUSED value '%s' from NS_CPU_MODEL "
		        "(accepted: g4, 7400, g3, 750)\n",
		        d.raw ? d.raw : "");
		fflush(stderr);
		exit(2);
	}
	return d;
}

static void ns_emit_cpu_model_receipt(const NsCpuModelDecision &d, uint32 pvr)
{
	fprintf(stderr,
	        "[CPU-MODEL] model=%s pvr=0x%08x of_node=/cpus/%s source=%s\n",
	        ns_cpu_model_is_g3_pvr(pvr) ? "g3" : d.model,
	        (unsigned)pvr,
	        ns_cpu_model_of_node_name(pvr),
	        d.source);
	fflush(stderr);
}

static void get_system_info(void)
{
#if !EMULATED_PPC
	FILE *proc_file;
#endif

	PVR = 0x00040000;			// Default: 604
	CPUClockSpeed = 100000000;	// Default: 100MHz (non-emulated fallback)
	BusClockSpeed = 100000000;	// Default: 100MHz
	TimebaseSpeed =  25000000;	// Default:  25MHz

#if EMULATED_PPC
	// Default PowerMac3,1 G4 clock to 900 MHz while keeping the authentic
	// 100 MHz bus / 25 MHz timebase fixed. Reporting 100 MHz caused QuickTime
	// DV export to drop into a degraded horizontal-ringing mode; keeping bus
	// and timebase fixed preserves DEC and virtual-clock pacing across manual
	// --cpuclock overrides (clamped to [100, 2000] MHz so signed 32-bit Hz
	// Gestalt('pclk') comparisons never overflow).
	PVR = 0x000c0000;			// Default: 7400 (with AltiVec)
	CPUClockSpeed = 900000000;	// Default: 900MHz
	{
		int32 pref_cpu_clock = PrefsFindInt32("cpuclock");
		if (pref_cpu_clock > 0) {
			if (pref_cpu_clock < 100) pref_cpu_clock = 100;
			if (pref_cpu_clock > 2000) pref_cpu_clock = 2000;
			CPUClockSpeed = (int64)pref_cpu_clock * 1000000;
		}
	}
#elif defined(__APPLE__) && defined(__MACH__)
	{
		/* #2958: popen is posix_spawn-based (no atfork); keep SIGTERM unblocked in the child.
		 * Not built on macOS arm64: get_system_info() takes its EMULATED_PPC branch there and
		 * the binary does not import popen. Kept so the other branch stays correct. */
		NsTermRouteChildScope term_scope;
		proc_file = popen("ioreg -c IOPlatformDevice", "r");
	}
	if (proc_file) {
		char line[256];
		bool powerpc_node = false;
		while (fgets(line, sizeof(line) - 1, proc_file)) {
			// Read line
			int len = strlen(line);
			if (len == 0)
				continue;
			line[len - 1] = 0;

			// Parse line
			if (strstr(line, "o PowerPC,"))
				powerpc_node = true;
			else if (powerpc_node) {
				uint32 value;
				char head[256];
				if (sscanf(line, "%255[ |]\"cpu-version\" = <%x>", head, &value) == 2)
					PVR = value;
				else if (sscanf(line, "%255[ |]\"clock-frequency\" = <%x>", head, &value) == 2)
					CPUClockSpeed = value;
				else if (sscanf(line, "%255[ |]\"bus-frequency\" = <%x>", head, &value) == 2)
					BusClockSpeed = value;
				else if (sscanf(line, "%255[ |]\"timebase-frequency\" = <%x>", head, &value) == 2)
					TimebaseSpeed = value;
				else if (strchr(line, '}'))
					powerpc_node = false;
			}
		}
		fclose(proc_file);
	} else {
		char str[256];
		sprintf(str, GetString(STR_PROC_CPUINFO_WARN), strerror(errno));
		WarningAlert(str);
	}
#else
	proc_file = fopen("/proc/cpuinfo", "r");
	if (proc_file) {
		// CPU specs from Linux kernel
		// TODO: make it more generic with features (e.g. AltiVec) and
		// cache information and friends for NameRegistry
		static const struct {
			uint32 pvr_mask;
			uint32 pvr_value;
			const char *cpu_name;
		}
		cpu_specs[] = {
			{ 0xffff0000, 0x00010000, "601" },
			{ 0xffff0000, 0x00030000, "603" },
			{ 0xffff0000, 0x00060000, "603e" },
			{ 0xffff0000, 0x00070000, "603ev" },
			{ 0xffff0000, 0x00040000, "604" },
			{ 0xfffff000, 0x00090000, "604e" },
			{ 0xffff0000, 0x00090000, "604r" },
			{ 0xffff0000, 0x000a0000, "604ev" },
			{ 0xffffffff, 0x00084202, "740/750" },
			{ 0xfffff000, 0x00083000, "745/755" },
			{ 0xfffffff0, 0x00080100, "750CX" },
			{ 0xfffffff0, 0x00082200, "750CX" },
			{ 0xfffffff0, 0x00082210, "750CXe" },
			{ 0xffffff00, 0x70000100, "750FX" },
			{ 0xffffffff, 0x70000200, "750FX" },
			{ 0xffff0000, 0x70000000, "750FX" },
			{ 0xffff0000, 0x70020000, "750GX" },
			{ 0xffff0000, 0x00080000, "740/750" },
			{ 0xffffffff, 0x000c1101, "7400 (1.1)" },
			{ 0xffff0000, 0x000c0000, "7400" },
			{ 0xffff0000, 0x800c0000, "7410" },
			{ 0xffffffff, 0x80000200, "7450" },
			{ 0xffffffff, 0x80000201, "7450" },
			{ 0xffff0000, 0x80000000, "7450" },
			{ 0xffffff00, 0x80010100, "7455" },
			{ 0xffffffff, 0x80010200, "7455" },
			{ 0xffff0000, 0x80010000, "7455" },
			{ 0xffff0000, 0x80020000, "7457" },
			{ 0xffff0000, 0x80030000, "7447A" },
			{ 0xffff0000, 0x80040000, "7448" },
			{ 0x7fff0000, 0x00810000, "82xx" },
			{ 0x7fff0000, 0x00820000, "8280" },
			{ 0xffff0000, 0x00400000, "Power3 (630)" },
			{ 0xffff0000, 0x00410000, "Power3 (630+)" },
			{ 0xffff0000, 0x00360000, "I-star" },
			{ 0xffff0000, 0x00370000, "S-star" },
			{ 0xffff0000, 0x00350000, "Power4" },
			{ 0xffff0000, 0x00390000, "PPC970" },
			{ 0xffff0000, 0x003c0000, "PPC970FX" },
			{ 0xffff0000, 0x00440000, "PPC970MP" },
			{ 0xffff0000, 0x003a0000, "POWER5 (gr)" },
			{ 0xffff0000, 0x003b0000, "POWER5+ (gs)" },
			{ 0xffff0000, 0x003e0000, "POWER6" },
			{ 0xffff0000, 0x00700000, "Cell Broadband Engine" },
			{ 0x7fff0000, 0x00900000, "PA6T" },
			{ 0, 0, 0 }
		};

		char line[256];
		while(fgets(line, 255, proc_file)) {
			// Read line
			int len = strlen(line);
			if (len == 0)
				continue;
			line[len-1] = 0;

			// Parse line
			int i;
			float f;
			char value[256];
			if (sscanf(line, "cpu : %255[^,]", value) == 1) {
				// Search by name
				const char *cpu_name = NULL;
				for (int i = 0; cpu_specs[i].pvr_mask != 0; i++) {
					if (strcmp(cpu_specs[i].cpu_name, value) == 0) {
						cpu_name = cpu_specs[i].cpu_name;
						PVR = cpu_specs[i].pvr_value;
						break;
					}
				}
				if (cpu_name == NULL)
					printf("WARNING: Unknown CPU type '%s', assuming 604\n", value);
				else
					printf("Found a PowerPC %s processor\n", cpu_name);
			}
			if (sscanf(line, "clock : %fMHz", &f) == 1)
				CPUClockSpeed = BusClockSpeed = ((int64)f) * 1000000;
			else if (sscanf(line, "clock : %dMHz", &i) == 1)
				CPUClockSpeed = BusClockSpeed = i * 1000000;
		}
		fclose(proc_file);
	} else {
		char str[256];
		sprintf(str, GetString(STR_PROC_CPUINFO_WARN), strerror(errno));
		WarningAlert(str);
	}

	// Get actual bus frequency
	proc_file = fopen("/proc/device-tree/clock-frequency", "r");
	if (proc_file) {
		union { uint8 b[4]; uint32 l; } value;
		if (fread(value.b, sizeof(value), 1, proc_file) == 1)
			BusClockSpeed = value.l;
		fclose(proc_file);
	}

	// Get actual timebase frequency
	TimebaseSpeed = BusClockSpeed / 4;
	DIR *cpus_dir;
	if ((cpus_dir = opendir("/proc/device-tree/cpus")) != NULL) {
		struct dirent *cpu_entry;
		while ((cpu_entry = readdir(cpus_dir)) != NULL) {
			if (strstr(cpu_entry->d_name, "PowerPC,") == cpu_entry->d_name) {
				char timebase_freq_node[256];
				snprintf(timebase_freq_node, sizeof(timebase_freq_node), "/proc/device-tree/cpus/%s/timebase-frequency", cpu_entry->d_name);
				proc_file = fopen(timebase_freq_node, "r");
				if (proc_file) {
					union { uint8 b[4]; uint32 l; } value;
					if (fread(value.b, sizeof(value), 1, proc_file) == 1)
						TimebaseSpeed = value.l;
					fclose(proc_file);
				}
			}
		}
		closedir(cpus_dir);
	}
#endif

	// Remap any newer G4/G5 processor to plain G4 for compatibility
	switch (PVR >> 16) {
	case 0x8000:				// 7450
	case 0x8001:				// 7455
	case 0x8002:				// 7457
	case 0x8003:				// 7447A
	case 0x8004:				// 7448
	case 0x0039:				//  970
	case 0x003c:				//  970FX
	case 0x0044:				//  970MP
		PVR = 0x000c0000;		// 7400
		break;
	}
	{
		const NsCpuModelDecision cpu_model = ns_resolve_cpu_model_or_exit();
		if (cpu_model.explicit_set)
			PVR = cpu_model.pvr;
		ns_emit_cpu_model_receipt(cpu_model, PVR);
	}
	D(bug("PVR: %08x (assumed)\n", PVR));
}

static bool load_mac_rom(void)
{
	off_t rom_size;
	size_t actual;
	uint8 *rom_tmp;
	const char *rom_path = PrefsFindString("rom");
	int rom_fd = open(rom_path && *rom_path ? rom_path : ROM_FILE_NAME, O_RDONLY);
	if (rom_fd < 0) {
		rom_fd = open(ROM_FILE_NAME2, O_RDONLY);
		if (rom_fd < 0) {
			// Name what was actually tried and where the setting came from. The bare alert
			// alone left a fresh clone unable to tell "my prefs file has no rom line" from
			// "my rom path is wrong" — and on the prescribed --without-gtk build the alert
			// is just one more stderr line with no detail (#355).
			if (rom_path == NULL || *rom_path == '\0')
				fprintf(stderr,
					"\nNo `rom` line in the preferences file, and no ROM at either fallback "
					"path\n(%s, %s).\nRun `SheepShaver/tools/sheep doctor` — it reports which "
					"ROM it found and where.\n\n",
					ROM_FILE_NAME, ROM_FILE_NAME2);
			else
				fprintf(stderr,
					"\nCannot open the ROM named by the `rom` preference:\n  %s\n"
					"(fallbacks %s and %s also failed.)\n"
					"Run `SheepShaver/tools/sheep doctor` to check the path and the ROM's "
					"identity.\n\n",
					rom_path, ROM_FILE_NAME, ROM_FILE_NAME2);
			fflush(stderr);
			ErrorAlert(GetString(STR_NO_ROM_FILE_ERR));
			return false;
		}
	}
	printf("%s", GetString(STR_READING_ROM_FILE));
	rom_size = lseek(rom_fd, 0, SEEK_END);
	if (rom_size < 0)
		rom_size = 0;
	lseek(rom_fd, 0, SEEK_SET);
	rom_tmp = new uint8[ROM_SIZE];
	actual = 0;
	while (actual < ROM_SIZE) {
		ssize_t n = read(rom_fd, rom_tmp + actual, ROM_SIZE - actual);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		actual += n;
	}
	close(rom_fd);
	
	// Decode Mac ROM
	if (!DecodeROM(rom_tmp, (uint32)actual)) {
		if (rom_size != 4*1024*1024)
			ErrorAlert(GetString(STR_ROM_SIZE_ERR));
		else
			ErrorAlert(GetString(STR_ROM_FILE_READ_ERR));
		delete[] rom_tmp;
		return false;
	}
	ss_snapshot_record_raw_rom_digest(ROMBaseHost, ROM_SIZE);
	delete[] rom_tmp;
	return true;
}

static bool install_signal_handlers(void)
{
	char str[256];
#if !EMULATED_PPC
	// Create and install stacks for signal handlers
	sig_stack.ss_sp = malloc(SIG_STACK_SIZE);
	D(bug("Signal stack at %p\n", sig_stack.ss_sp));
	if (sig_stack.ss_sp == NULL) {
		ErrorAlert(GetString(STR_NOT_ENOUGH_MEMORY_ERR));
		return false;
	}
	sig_stack.ss_flags = 0;
	sig_stack.ss_size = SIG_STACK_SIZE;
	if (sigaltstack(&sig_stack, NULL) < 0) {
		sprintf(str, GetString(STR_SIGALTSTACK_ERR), strerror(errno));
		ErrorAlert(str);
		return false;
	}
	extra_stack.ss_sp = malloc(SIG_STACK_SIZE);
	D(bug("Extra stack at %p\n", extra_stack.ss_sp));
	if (extra_stack.ss_sp == NULL) {
		ErrorAlert(GetString(STR_NOT_ENOUGH_MEMORY_ERR));
		return false;
	}
	extra_stack.ss_flags = 0;
	extra_stack.ss_size = SIG_STACK_SIZE;

	// Install SIGSEGV and SIGBUS handlers
	sigemptyset(&sigsegv_action.sa_mask);	// Block interrupts during SEGV handling
	sigaddset(&sigsegv_action.sa_mask, SIGUSR2);
	sigsegv_action.sa_sigaction = sigsegv_handler;
	sigsegv_action.sa_flags = SA_ONSTACK | SA_SIGINFO;
#ifdef HAVE_SIGNAL_SA_RESTORER
	sigsegv_action.sa_restorer = NULL;
#endif
	if (sigaction(SIGSEGV, &sigsegv_action, NULL) < 0) {
		sprintf(str, GetString(STR_SIG_INSTALL_ERR), "SIGSEGV", strerror(errno));
		ErrorAlert(str);
		return false;
	}
	if (sigaction(SIGBUS, &sigsegv_action, NULL) < 0) {
		sprintf(str, GetString(STR_SIG_INSTALL_ERR), "SIGBUS", strerror(errno));
		ErrorAlert(str);
		return false;
	}
#else
	// Install SIGSEGV handler for CPU emulator
	if (!sigsegv_install_handler(sigsegv_handler)) {
		sprintf(str, GetString(STR_SIG_INSTALL_ERR), "SIGSEGV", strerror(errno));
		ErrorAlert(str);
		return false;
	}
#endif
	return true;
}

#ifdef USE_SDL

static std::string sdl_vmdir;

static bool init_sdl()
{
	int sdl_flags = 0;
#ifdef USE_SDL_VIDEO
	sdl_flags |= SDL_INIT_VIDEO;
#endif
#ifdef USE_SDL_AUDIO
	// Only init SDL audio if sound is actually wanted.
	// SDL 2.32+ introduced an ALSA device scan (controlC0..C31) that loops
	// indefinitely when no sound cards are present, hanging headless boots.
	// If nosound=true, set the dummy driver before SDL_Init to skip the scan.
	if (PrefsFindBool("nosound")) {
		setenv("SDL_AUDIODRIVER", "dummy", 0); /* don't override if already set */
	} else {
		sdl_flags |= SDL_INIT_AUDIO;
	}
#endif
	assert(sdl_flags != 0);

#ifdef USE_SDL_VIDEO
	// Backported from kanjitalk755/macemu 91d58b12 "Fix Wayland detection when there's no GTK".
	// PROSPECTIVE / UNVALIDATED: gated on REAL_ADDRESSING (32-bit ARM / native-PPC only), so this
	// compiles out on every 64-bit build — macOS and 64-bit Linux alike. Brought in for a future
	// 32-bit ARM / Wayland target; runtime behavior is not validated on this fork.
#if REAL_ADDRESSING && defined(__linux__)
	// Wayland's mmap usage conflicts with fixed low-address mappings; force XWayland.
	if (getenv("WAYLAND_DISPLAY") && !getenv("SDL_VIDEODRIVER"))
		setenv("SDL_VIDEODRIVER", "x11", 0);
#endif

	// Don't let SDL block the screensaver
	setenv("SDL_VIDEO_ALLOW_SCREENSAVER", "1", true);

	// Make SDL pass through command-clicks and option-clicks unaltered
	setenv("SDL_HAS3BUTTONMOUSE", "1", true);
#if SDL_VERSION_ATLEAST(3, 0, 0)
	{
		const char *hide_win = getenv("NS_SDL_HIDE_WINDOW");
		if (ns_console_is_native_sdl3_env(getenv("NS_CONSOLE_MANAGED")) &&
		    std::strcmp(hide_win ? hide_win : "0", "1") != 0) {
			const char *dock_name = getenv("NS_DOCK_NAME");
			const char *app_name = (dock_name && dock_name[0]) ? dock_name : "SheepStation";
			SDL_SetAppMetadata(app_name, PACKAGE_VERSION, "com.allaboutken.sheepstation");
			SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_TYPE_STRING, "application");
			SDL_SetHint(SDL_HINT_APP_NAME, app_name);
		}
	}
#endif
#endif

	// SDL3 changed SDL_Init's return type from int (0 = success, negative =
	// error) to bool (true = success). The old `== -1` test never matched a
	// bool, so an SDL3 init failure fell through silently and the emulator
	// carried on without video or audio. Test each API's own success value so
	// the --with-sdl2 build keeps working. Credit: asvitkine, kanjitalk755/macemu
	// 052ed9c02f (same polarity fix upstream); reimplemented here.
#if SDL_VERSION_ATLEAST(3, 0, 0)
	const bool sdl_init_ok = SDL_Init(sdl_flags);
#else
	const bool sdl_init_ok = SDL_Init(sdl_flags) == 0;
#endif
	if (!sdl_init_ok) {
		char str[256];
		sprintf(str, "Could not initialize SDL: %s.\n", SDL_GetError());
		ErrorAlert(str);
		return false;
	}
#if SDL_PLATFORM_MACOS
	// Apply the guest's OS Dock icon and VM display name immediately after SDL
	// initializes Cocoa so unbundled dev builds never flash a generic exec icon.
	ns_macosx_set_dock_identity(getenv("NS_DOCK_NAME"), getenv("NS_DOCK_OS"));
#endif
	// SDL_Quit is CENSUSED but never RESCUED. Its Cocoa window teardown is
	// main-thread-only and TRAPS from the NS_TERM_DUMP drain thread or the Mach
	// exception thread (#481) -- skipping it is the entire reason [DUMP-DONE]
	// _exit()s. Saying so here puts the skip in the [DUMP-REGISTRY] receipt by
	// name instead of leaving it an invisible consequence of atexit LIFO order.
	// (ns_exit_dumps also holds it automatically: its code is in the SDL dylib.)
	NSExitDumpRegisterNoRescue("SDL_Quit", "main-thread-only Cocoa teardown (#481)",
	                           SDL_Quit);

	// #681: arm the cursor-mover probe from a known-safe init context (never from
	// the sample path, which runs on the ADB Talk cadence).
	{
		const char *e = getenv("NS_M18_CURSOR_LOWMEM_TRACE");
		if (e && *e && strcmp(e, "0") != 0) {
			ns_cursor_lowmem_trace = true;
			// Registered PRE-BARRIER (init_sdl runs before ns_register_late_atexit_dumps),
			// so before the [DUMP-REGISTRY] rescue this handler was discarded outright by
			// [DUMP-DONE]'s _exit() on every NS_TERM_DUMP boot -- this probe's first run
			// lost its entire summary that way. Its exact expectation and registration are
			// both resolved here, outside the later sampling lane: an atexit census names a
			// future missing pair NOT-REGISTERED; a path that never reaches that census is
			// UNPRINTED, never a no-motion result. The report itself still refuses with NO
			// VALID SAMPLES when that lane never runs.
			NS_EXIT_DUMP_EXPECT(ns_m18_cursor_lowmem_report);
			NS_EXIT_DUMP(ns_m18_cursor_lowmem_report);
			fprintf(stderr, "[CURSOR-LM] tracing enabled (MTemp/RawMouse/CrsrNew/CrsrPin)\n");
		}
	}

#if SDL_VERSION_ATLEAST(2, 0, 0)
	const int SDL_EVENT_TIMEOUT = 100;
	for (int i = 0; i < SDL_EVENT_TIMEOUT; i++) {
		SDL_Event event;
		SDL_PollEvent(&event);
#if SDL_VERSION_ATLEAST(3, 0, 0)
		if (event.type == SDL_EVENT_DROP_FILE) {
			sdl_vmdir = event.drop.data;
			break;
		}
#else
		if (event.type == SDL_DROPFILE) {
			sdl_vmdir = event.drop.file;
			break;
		}
#endif
		SDL_Delay(1);
	}
#endif

	// Don't let SDL catch SIGINT and SIGTERM signals
	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);

	// M3b diagnostics: NS_TERM_DUMP=1 turns a timeout SIGTERM into exit(1) so the
	// atexit telemetry / #101 park dumps run on timeout(1)-killed diagnostic boots.
	// The teardown is driven from the dedicated ns_term_dump_drain() sigwait thread
	// (set up early in main(), before any threads spawn) — NOT from a signal handler
	// here — so the dump chain runs in a safe, async-signal-safe context and reaches
	// [DUMP-DONE] reliably. SIGTERM is process-blocked in that same setup, so leaving
	// the SIG_DFL disposition above is fine (it stays blocked/handled by the drain).

	// E2E harness: SIGUSR1 requests a clean guest shutdown, SIGHUP requests restart.
	// SA_RESTART so it doesn't EINTR blocking syscalls.
	{
		struct sigaction sa;
		sigemptyset(&sa.sa_mask);
		sa.sa_flags = SA_RESTART;
		sa.sa_handler = sigusr1_handler;
		sigaction(SIGUSR1, &sa, NULL);
		sa.sa_handler = sighup_handler;
		sigaction(SIGHUP, &sa, NULL);
	}
	return true;
}
#endif

#ifdef ENABLE_GTK
GtkWindow *win;

static void gui_startup (void)
{
#ifdef ENABLE_GTK_3_22
	color_scheme_set(APP_PREFERS_LIGHT);
#endif
	if (use_gui && !PrefsEditor())
		QuitEmulator();
#ifdef ENABLE_GTK_3_22
	else
		color_scheme_disconnect();
#endif
}

#ifdef ENABLE_GTK3
static void gui_activate (GtkApplication *app)
{
	g_assert (GTK_IS_APPLICATION (app));
	win = gtk_application_get_active_window (app);
	/* Ask the window manager/compositor to present the window. */
	if (win != NULL)
		gtk_window_present (win);
}
#endif
#endif

// Console device LEDs read these atomics from the RPC thread. The emulation
// thread publishes only real, successfully transferred ATA sectors/ATAPI
// blocks; the UI never probes media files or guesses activity from timing.

#include "guest_xlate.h"
#include "s1_lowmem_view.h"
/*
 *  #2871 Phase C: the system-architecture setting (pref `architecture`, env NS_ARCHITECTURE;
 *  pure choice in ns_architecture.h). Accepted values: `coherent` (the sole NewWorld
 *  architecture, default) and `newclassic` (experimental, #2851). The legacy `routed`
 *  architecture was retired in #2871 Phase C and is refused at startup (treated as unset).
 *  Three seams, because the facts arrive at different times:
 *
 *  0. ns_architecture_preflight(), right after MachineConfigInit: refuse `newclassic` when
 *     this build has no New Classic (the weak capability hook below), before any device or
 *     guest state exists. WHY (plain): a user who picks it must get a clear message, not a
 *     silent different machine.
 *  1. ns_architecture_select(), at the NATMEM_EMU seam just before ns_xlate_prepare: if the
 *     launch picks Coherent Memory, default unset/empty NS_M18_XLATE to "1" (an explicit
 *     non-"1" value is left for ns_xlate_prepare to refuse fail-closed).
 *  2. ns_architecture_finalize(), after InitAll (PatchROM has bound the ROM identity) and
 *     before the first guest instruction: resolve and publish the guest VM policy (#3451),
 *     refuse fail-closed (exit 78) if XLATE's startup interlock did not admit, and print the
 *     authoritative [ARCHITECTURE] receipt (v02.28 supports VM-off and VM-on; other NewWorld
 *     ROMs run Coherent Memory with VM off on a best-effort basis).
 *
 *  WHY (technical): XLATE must be requested where it prepares the S1a host alias (the
 *  NATMEM_EMU seam), while ROM identity and RAM size are bound only after PatchROM.
 *  Nothing is translated in between, and every policy consumer reads the published result
 *  lazily during guest execution. The final [ARCHITECTURE] line prints before any guest
 *  instruction runs.
 */
extern bool TrampolineLoaderActiveRomIsExactV0228(void);   /* machine/trampoline_loader.cpp */
/* Capability hook for the New Classic series (#2851): it supplies a strong definition
 * returning true when its host-reconstructed kernel is in the build, and then owns
 * everything `newclassic` does. This weak default says "absent", so selecting the value
 * refuses before guest execution. */
extern "C" __attribute__((weak)) bool ns_architecture_newclassic_available(void) { return false; }
static struct {
	bool selected;
	ns_architecture_choice choice;
	bool xlate_set;               /* we set NS_M18_XLATE=1 */
} s_arch;

static ns_architecture_env ns_architecture_read_env(void)
{
	ns_architecture_env e;
	e.env = getenv("NS_ARCHITECTURE");
	e.pref = PrefsFindString("architecture");
	e.vm_off = getenv("NS_M18_GUEST_VM_OFF");
	e.xlate = getenv("NS_M18_XLATE");
	return e;
}

static void ns_architecture_preflight(void)
{
	const ns_architecture_choice c = ns_architecture_choose(ns_architecture_read_env());
	if (c.arch != NS_ARCHITECTURE_NEWCLASSIC)
		return;
	if (ns_architecture_newclassic_available())
		return;   /* the New Classic series owns the rest */
	fprintf(stderr, "[ARCHITECTURE] REFUSED architecture=newclassic (source=%s): New Classic, the "
	        "experimental host-reconstructed kernel (#2851), is not in this build. Choose "
	        "coherent (the default). Exiting before the Mac starts.\n", c.source);
	fflush(stderr);
	exit(2);
}

void ns_architecture_select(void)
{
	const ns_architecture_env e = ns_architecture_read_env();
	s_arch.choice = ns_architecture_choose(e);
	s_arch.selected = true;
	if (s_arch.choice.refused_value)
		fprintf(stderr, "[ARCHITECTURE] REFUSED value '%s' from %s (accepted: coherent, newclassic) "
		        "-- treated as unset\n", s_arch.choice.value,
		        e.env && *e.env ? "NS_ARCHITECTURE" : "the architecture pref");
	if (s_arch.choice.arch != NS_ARCHITECTURE_COHERENT)
		return;
	if (e.xlate == NULL || *e.xlate == '\0') {
		setenv("NS_M18_XLATE", "1", 1);
		s_arch.xlate_set = true;
	}
	fprintf(stderr, "[ARCHITECTURE] SELECTING architecture=coherent source=%s -- XLATE requested at "
	        "the NATMEM_EMU seam; final once PatchROM binds the ROM identity\n", s_arch.choice.source);
}


// Producer capture must be intercepted at the real staged NK entry, regardless
// of the ordinary JIT path. A caller-provided different range would evade the
// mandatory stop, so refuse it instead of extending or replacing it silently.
static void ns_ram_producer_require_interpreter_entry(void)
{
	ns_ram_producer_require_interpreter_entry_impl(
	    NewWorldRamProducerProbeRequested(),
	    TrampolineRomVirtPlanned(),
	    [](const char *k, const char *v, int o) { return setenv(k, v, o); });
}

/* #3451: the one published guest VM policy (ns_guest_vm.h). Defined here because
 * ns_architecture_finalize() is its only writer; rsrc_patches.cpp (StartVM), ppc-execute.cpp
 * and ppc-wp4-dec-frame.inc (WP4 scope guards) read it. -1 until published. */
extern "C" {
volatile int ns_guest_vm_published = -1;
char ns_guest_vm_published_source[96] = "";
}

/* Gather the scope inputs, decide once, publish, and print the policy receipt. Runs at the
 * top of ns_architecture_finalize(): PatchROM has bound the ROM identity, RAMSize is final,
 * and XLATE's startup interlock has answered, so nothing the scope reads can change later.
 * The `arch` input is the choice BEFORE finalize's ROM-scope demotion; that is safe because
 * the demotion only fires off exact v02.28 (or when XLATE was refused), and both are already
 * out of scope here, so a demoted run can never take the guest-controlled default.
 * The receipt key is `policy=`, deliberately not `state=`: the state the guest actually ran
 * (hybrid can still fall back to switched-off or forced-zero inside CheckLoad) is printed by
 * rsrc_patches.cpp as `[VM-STATE] state=`, which SiliconSheep and the e2e lanes parse. */
static ns_guest_vm_decision ns_guest_vm_resolve_and_publish(void)
{
	static char scratch[24];
	ns_guest_vm_scope_inputs in;
	in.newworld = MachineProfileIsNewWorld();
	in.coherent_lane = s_arch.selected;
	in.arch = s_arch.selected ? s_arch.choice.arch : NS_ARCHITECTURE_COHERENT;
	in.xlate = ns_xlate_requested != 0;
	in.exact_v0228 = TrampolineLoaderActiveRomIsExactV0228();
	in.ram_base = RAMBase;
	in.ram_size = RAMSize;
	in.producer_only = NewWorldRamProducerProbeRequested();
	in.trampoline = MachineFrontierGate("NS_M18_TRAMPOLINE");
	in.nk_supervisor = MachineFrontierGate("NS_M18_NK_SUPERVISOR");
	in.edp_redirect = MachineEnvFlag("NS_M18_EDP_REDIRECT");
	const ns_guest_vm_decision d =
		ns_guest_vm_decide(getenv("NS_M18_GUEST_VM_OFF"), in, scratch, sizeof scratch);
	snprintf(ns_guest_vm_published_source, sizeof ns_guest_vm_published_source, "%s", d.source);
	__atomic_store_n(&ns_guest_vm_published, d.guest_controlled ? 1 : 0, __ATOMIC_RELEASE);
	if (d.explicit_value)
		fprintf(stderr, "[VM-STATE] policy=%s source=%s default_here=%s%s%s (#1897, #3451)\n",
		        d.guest_controlled ? "guest-controlled" : "hybrid", d.source,
		        d.out_of_scope ? "hybrid(out-of-scope: " : "guest-controlled",
		        d.out_of_scope ? d.out_of_scope : "", d.out_of_scope ? ")" : "");
	else
		fprintf(stderr, "[VM-STATE] policy=%s source=%s (#1897, #3451)\n",
		        d.guest_controlled ? "guest-controlled" : "hybrid", d.source);
	return d;
}

static void ns_architecture_finalize(void)
{
	/* #3451: every VM-on test below reads the published policy, never the env var, so the
	 * scoped default (unset NS_M18_GUEST_VM_OFF inside Coherent VM-on's scope) and an
	 * explicit NS_M18_GUEST_VM_OFF=0 take exactly the same path from here on. */
	const bool vm_on = ns_guest_vm_resolve_and_publish().guest_controlled;
	const bool stage6_ram_ok = vm_on
		? NewWorldRamCoherentVmOnCapacity(RAMSize)
		: (RAMSize == 0x10000000u);
	if (ns_wp3_edp_one_page() &&
	    (!MachineProfileIsNewWorld() || !s_arch.selected ||
	     s_arch.choice.arch != NS_ARCHITECTURE_COHERENT || !ns_xlate_requested ||
	     (!TrampolineLoaderActiveRomIsExactV0228() &&
	      !(vm_on && s_arch.choice.explicit_coherent)) ||
	     RAMBase != 0 || !stage6_ram_ok ||
	     !MachineFrontierGate("NS_M18_TRAMPOLINE") ||
	     !MachineFrontierGate("NS_M18_NK_SUPERVISOR"))) {
		fprintf(stderr, "[WP3-EDP] REFUSED: requires exact v02.28 (or explicit coherent VM-on), "
		        "Coherent Memory, guest VM off (256 MiB) or Coherent VM-on (128/256/512/768 MiB)\n");
		exit(78);
	}
	if (!MachineProfileIsNewWorld()) {
		if (NewWorldRamProducerProbeRequested()) {
			fprintf(stderr, "[RAM-PRODUCER] REFUSED: NewWorld profile required\n");
			exit(78);
		}
		return;   /* OldWorld/paravirtual has no NanoKernel memory to reconcile */
	}
	if (!s_arch.selected) {
		if (NewWorldRamProducerProbeRequested() || NewWorldRamRequiresGuestPageMap(RAMSize)) {
			fprintf(stderr, "[RAM-PRODUCER] REFUSED: no Coherent execution lane\n");
			exit(78);
		}
		fprintf(stderr, "[ARCHITECTURE] REFUSED architecture=coherent source=lane -- no NATMEM_EMU "
		        "seam on this launch (not the HEAVY NewWorld lane), so Coherent Memory cannot run\n");
		fflush(stderr);
		exit(78);
	}
	ns_architecture_choice &c = s_arch.choice;
	if ((NewWorldRamProducerProbeRequested() || NewWorldRamRequiresGuestPageMap(RAMSize)) &&
	    c.arch != NS_ARCHITECTURE_COHERENT) {
		fprintf(stderr, "[RAM-PRODUCER] REFUSED: Coherent architecture required\n");
		exit(78);
	}
	if (c.arch == NS_ARCHITECTURE_NEWCLASSIC)
		return;   /* preflight admitted it, so the New Classic series owns its receipt */
	const bool v28 = TrampolineLoaderActiveRomIsExactV0228();
	if (!ns_xlate_requested) {
		fprintf(stderr, "[ARCHITECTURE] REFUSED architecture=coherent source=xlate-refused -- "
		        "XLATE's startup interlock refused (see [XLATE] REFUSED above)\n");
		fflush(stderr);
		exit(78);
	}
	const char *rom = v28 ? "v02.28" : "other";
	if (NewWorldRamRequiresGuestPageMap(RAMSize) || NewWorldRamProducerProbeRequested()) {
        const char *legacy_pmdt = getenv("NS_M18_NW_128_PMDT_PROFILE");
        const char *legacy_alias = getenv("NS_M18_NW_128_ALIAS_PROBE");
        if ((NewWorldRamProducerProbeRequested() &&
             !NewWorldRamProducerProbeAllowedFor(RAMBase, RAMSize)) ||
            !NewWorldRamLegacyExperimentsOffFor(legacy_pmdt, legacy_alias)) {
            fprintf(stderr, "[RAM-PRODUCER] REFUSED: invalid capacity or historical 128 MiB experiment conflicts\n");
            exit(78);
        }
        // The captured common bank topology is for the default allocator only.
        // This also tightens the previously unqualified 512 MiB override case;
        // custom claim placement needs its own producer/layout qualification.
        if (!NewWorldRamDefaultClaimPolicyFor(MachineClaimBaseRaw(),
                                              MachineOfciClaimTopdownEnabled() ? "1" : NULL)) {
            fprintf(stderr, "[RAM-PRODUCER] REFUSED: default firmware claim policy required\n");
            exit(78);
        }
        const char *parcel = getenv("NS_M18_PARCEL_FILE");
        const ns_architecture_ram_scope scope = {
            RAMBase, RAMSize, c.arch, v28, ns_xlate_requested != 0,
            !vm_on,
            NewWorldNkConsistentTopEnabled(), MachineFrontierGate("NS_M18_NK_MEM_CARVE"),
            !parcel || !*parcel, TrampolineRomVirtPlanned() == TRAMP_ROM_VIRT_DEFAULT,
            MachineFrontierGate("NS_M18_TRAMPOLINE"), MachineFrontierGate("NS_M18_NK_SUPERVISOR")
        };
        if (const char *reason = ns_architecture_ram_refusal(scope, NewWorldRamProducerProbeRequested())) {
            fprintf(stderr, "[RAM] REFUSED: %s\n", reason);
			exit(78);
		}
        if (NewWorldRamProducerProbeRequested())
            fprintf(stderr, "[RAM-PRODUCER] scope=exact-v02.28/coherent/vm-off guest-owned PageMap; capacity=%08x producer-only=1\n", RAMSize);
        else
            fprintf(stderr, "[RAM] scope=exact-v02.28/coherent/%s guest-owned PageMap; capacity=%08x reserve=%08x\n",
                    vm_on ? "vm-on" : "vm-off",
                    RAMSize, NewWorldBootMemoryPlanFor(RAMBase, RAMSize).nk_reserve_bytes);
	}
	if (vm_on) {
		/* #2871 Stage 4 / Phase B: auto-arm WP3-K Stage 6 (edp-one-page) when
		 * finalized Coherent Memory runs with guest VM-on, removing the manual
		 * NS_WP3=...edp-one-page dependency while leaving VM-off Coherent
		 * (Stage 6 stays opt-in) unchanged. */
		if (RAMBase != 0 || !stage6_ram_ok ||
		    !MachineFrontierGate("NS_M18_TRAMPOLINE") ||
		    !MachineFrontierGate("NS_M18_NK_SUPERVISOR") ||
		    !ns_wp3_auto_arm_edp_one_page(MachineEnvFlag("NS_M18_EDP_REDIRECT"))) {
			fprintf(stderr, "[WP3-EDP] REFUSED: Coherent VM-on auto-arm requires base-zero 128/256/512/768 MiB "
			        "with real Trampoline/NK entry and no legacy EDP redirect\n");
			exit(78);
		}
		ns_coherent_vmon_active = true;
		ns_xlate_static_low_end = 0x00003000u;
	}
    if(wp4_program_witness::enabled)
        wp4_program_witness::core().scope_supported=c.arch==NS_ARCHITECTURE_COHERENT && v28 &&
            !vm_on;
	ns_ram_producer_require_interpreter_entry();
#if defined(__APPLE__) && defined(__aarch64__)
	WarnInactivePrefs(stderr, true, c.arch == NS_ARCHITECTURE_COHERENT, v28);
#endif
	fprintf(stderr, "[ARCHITECTURE] architecture=coherent source=%s rom=%s vm=%s xlate=requested -- "
	        "Coherent Memory (#2871): one software translation follows the guest's own page tables%s%s\n",
	        c.source, rom, vm_on ? "on" : "off",
	        v28 ? "" : " [best-effort outside exact v02.28]",
	        vm_on ? " [WP3-K Stage 6]" : "");
	fprintf(stderr, "[RESTART-POLICY] mode=same-pid source=default\n");
	fflush(stderr);
}

// M2: the single host time authority. GetTicks_usec() is the emulator's existing
// monotonic source; everything (TB, DEC, VIA ticks, scheduler deadlines) derives
// from it through the virtual clock so all guest-visible time is mutually consistent.
std::atomic<bool> g_snapshot_clock_frozen{false};
std::atomic<uint64_t> g_snapshot_frozen_host_ns{0};
bool g_snapshot_froze_gclk = false;

static uint64_t vclk_host_now_ns(void *)
{
	if (g_snapshot_clock_frozen.load(std::memory_order_acquire))
		return g_snapshot_frozen_host_ns.load(std::memory_order_acquire);
	return GetTicks_usec() * 1000ull;
}

/* ---- #1981 NS_GUEST_CLOCK=cpu: the host glue of the CPU-time-paced guest clock ----------
 * Contract, limits and what it does NOT fix: include/guest_clock.h.  Pieces here:
 *   - the wall reader (commpage CLOCK_UPTIME_RAW: GetTicks_usec is a Mach IPC per read,
 *     #1982, far too slow for a per-TB-read path; not changed here) and the CPU-thread CPU
 *     reader (thread_info THREAD_BASIC_INFO on the cached port of the CPU thread);
 *   - the owner identity: the main thread, which runs VirtClockInitHost and then emul_func
 *     (checked at the emul_thread assignment, refused if different);
 *   - vclk_gclk_now_ns, the now_ns injected into VirtClock at the one seam, so TB, DEC (lazy
 *     and the one-shot), VIA, the pump timers and Microseconds/0x20c inherit it and
 *     NS_TIME_SCALE still composes on top;
 *   - the checkpoint, nap-slice, MMIO idle-sleep and HLE Time Manager hooks;
 *   - the [GCLK] receipt.
 * Unset, none of this runs: VirtClock gets vclk_host_now_ns exactly as before.
 * mode=clamp (#1938 design (A)) reuses every piece except the CPU reader and the lane
 * counters: the owner's reads and checkpoints are clamp observations (guest_clock.h). */
/* #1981 round 2, NS_GUEST_CLOCK=work: default guest picoseconds per work unit, per lane
 * (index = ns_virt_tick lane: JIT body, cached block, ijit session, do_interpret insn).
 * CALIBRATION (2026-09-24, main 674cad1d0 + this change, quiet host, NS_GUEST_CLOCK=cpu with
 * NS_GUEST_CLOCK_CALIB_LOG; evidence /Users/Shared/macemu/dumps/i1981-work-calib-20260924 and
 * i1981-work-calib-vmon-20260924).  Model per ~100 ms window: owner-thread CPU delta =
 * sum(w_lane x lane-unit delta), non-negative least squares, no intercept.
 *   - jit, cached: VM-off vmoff-finder, 2 boots, 318 windows to [READY].  Fit 18.885 / 46.399
 *     ns.  The fit explains only 86% of the CPU to [READY] (the rest is unit-free: ~0.5 s of
 *     pre-JIT ROM start, JIT compile, device emulation), so both are scaled x1.161 to preserve
 *     the quiet CPU total -- i.e. a quiet VM-off boot earns about what mode=cpu would.
 *     Window residual rms ~33 ms per 100 ms: ns per JIT block varies ~2x between boot phases
 *     (block length), a fixed function of the guest path, not of load.
 *     Lane mix to [READY]: jit 95.6-96.7%, cached 3.2-4.4%, interp 0.04%, ijit 0.
 *   - ijit, interp: VM-on vmon-finder, 2 boots (both stopped before [SYSV]: a $AF0 0002 bomb and
 *     a 360 s cap, neither caused by the clock -- this is mode=cpu), windows after 30 s where
 *     only these two lanes run.  Fit 267.6 / 55.2 ns, explaining 98.3%; scaled x1.017 likewise.
 *     Per-boot fits differ (ijit 304 vs 256), so the ijit weight is +/-~10%.
 * Units: ps.  Override: NS_GUEST_CLOCK_NS_PER_UNIT. */
static const uint64_t GCLK_WORK_DEFAULT_PS[GUEST_CLOCK_GUEST_LANES] = {
	21923ull,    /* legacy-JIT block body */
	53863ull,    /* cached-interpreter block */
	272300ull,   /* ijit session */
	56166ull     /* do_interpret instruction */
};
static_assert((int)GUEST_CLOCK_GUEST_LANES == (int)NS_VIRT_TICK_LANE_N,
              "guest_clock guest lanes must be the ns_virt_tick lanes");
GuestClock g_gclk;
static std::atomic<pthread_t> g_gclk_owner{};
static uint64_t g_gclk_self_ckpts = 0;   /* owner-only writer; approximate read by reports */
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/thread_info.h>
static mach_port_t g_gclk_owner_port = MACH_PORT_NULL;
#endif

static inline uint64_t gclk_wall_ns(void)
{
	return ns_uptime_nsec();
}

/* Thread CPU time of the OWNER.  Called only on the owner thread.  On macOS, thread_info on
 * the port cached at arming (pthread_mach_thread_np adds no port reference, so nothing to
 * deallocate per call, unlike mach_thread_self()).  A SIGSTOPped or descheduled thread
 * accrues none of this, which is the whole point.  Resolution: microseconds. */
static inline uint64_t gclk_thread_cpu_ns(void)
{
#if defined(__APPLE__) && defined(__MACH__)
	thread_basic_info_data_t info;
	mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
	if (thread_info(g_gclk_owner_port, THREAD_BASIC_INFO, (thread_info_t)&info, &count)
	    != KERN_SUCCESS)
		return 0;   /* reads as "no CPU", i.e. credits nothing -- never over-credits */
	return ((uint64_t)info.user_time.seconds + (uint64_t)info.system_time.seconds)
	           * 1000000000ull +
	       ((uint64_t)info.user_time.microseconds + (uint64_t)info.system_time.microseconds)
	           * 1000ull;
#else
	struct timespec ts;
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static inline bool gclk_on_owner(void)
{
	return pthread_equal(pthread_self(), g_gclk_owner.load(std::memory_order_acquire)) != 0;
}

/* Rebind the paced guest clock's owner to the current thread (used when
 * emul_func() moves from thread 0 onto a dedicated PPC CPU worker thread).
 * Reset base/checkpoint CPU readings from the new thread so mode=cpu/work
 * never inherit thread 0's startup CPU time. */
static void gclk_rebind_owner_to_current_thread(void)
{
	if (!ns_guest_clock_armed())
		return;
	const pthread_t self = pthread_self();
	g_gclk_owner.store(self, std::memory_order_release);
#if defined(__APPLE__) && defined(__MACH__)
	g_gclk_owner_port = pthread_mach_thread_np(self);
#endif
	if (g_gclk.mode != GUEST_CLOCK_MODE_CLAMP) {
		const uint64_t cpu_ns = gclk_thread_cpu_ns();
		g_gclk.base_cpu_ns = cpu_ns;
		g_gclk.ckpt_cpu_ns = cpu_ns;
	}
}

/* #1981 round 2.  The #1950 lane counters, read on the owner (= the CPU thread that bumps
 * them, including the JIT's generated increments), so the values are exact.  They move only
 * when counting was enabled at arming (mode=work, or the calibration log in either mode);
 * mode=cpu's credit ignores them. */
static bool g_gclk_counting = false;   /* written once at arming, before any reader */
static uint64_t g_gclk_units_buf[GUEST_CLOCK_WORK_LANES];   /* owner-only scratch */
static uint64_t g_gclk_base_lane[GUEST_CLOCK_WORK_LANES];   /* counters at arming */
static inline const uint64_t *gclk_units(void)
{
	if (!g_gclk_counting)
		return NULL;
	const ns_virt_tick_rt *vs = ns_virt_tick_state();
	for (int l = 0; l < GUEST_CLOCK_GUEST_LANES; l++)
		g_gclk_units_buf[l] = vs->lane[l];
	g_gclk_units_buf[GUEST_CLOCK_WARP_SLOT] = vs->warp_units;
	return g_gclk_units_buf;
}

/* #1981 round 2 calibration log (NS_GUEST_CLOCK_CALIB_LOG=<path>, default off).  One row per
 * >=100 ms of wall at an owner checkpoint: cumulative-since-arming wall, owner-thread CPU,
 * nap and MMIO idle, guest ns, and the four lane counters.  Fitting per-lane weights is a
 * regression of CPU deltas on lane deltas across rows (the per-lane defaults above were
 * fitted that way on a quiet NS_GUEST_CLOCK=cpu boot).  Owner-only writer; flushed at exit. */
static FILE *g_gclk_calib = NULL;
static uint64_t g_gclk_calib_last_wall = 0;

static void gclk_calib_row(uint64_t wall, const char *tag)
{
	if (!g_gclk_calib)
		return;
	const ns_virt_tick_rt *vs = ns_virt_tick_state();
	fprintf(g_gclk_calib, "%s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n", tag,
	        (unsigned long long)(wall - g_gclk.base_wall_ns),
	        (unsigned long long)(g_gclk.ckpt_cpu_ns - g_gclk.base_cpu_ns),
	        (unsigned long long)g_gclk.idle_noted_ns[GUEST_CLOCK_IDLE_NAP].load(std::memory_order_relaxed),
	        (unsigned long long)g_gclk.idle_noted_ns[GUEST_CLOCK_IDLE_MMIO].load(std::memory_order_relaxed),
	        (unsigned long long)(g_gclk.credited_ns - g_gclk.base_guest_ns),
	        (unsigned long long)(vs->lane[0] - g_gclk_base_lane[0]),
	        (unsigned long long)(vs->lane[1] - g_gclk_base_lane[1]),
	        (unsigned long long)(vs->lane[2] - g_gclk_base_lane[2]),
	        (unsigned long long)(vs->lane[3] - g_gclk_base_lane[3]),
	        (unsigned long long)(vs->warp_units - g_gclk_base_lane[GUEST_CLOCK_WARP_SLOT]));
	g_gclk_calib_last_wall = wall;
}

/* OWNER ONLY: one checkpoint with every reading the active mode needs. */
static inline uint64_t gclk_checkpoint(uint64_t wall)
{
	/* mode=clamp ignores CPU time, so it skips the reader: thread_info is a Mach trap, and the
	 * clamp drive runs at ~2 kHz.  Its [GCLK] line prints cpu_s=unread, never a false 0. */
	const uint64_t cpu = g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns();
	const uint64_t v = GuestClockCheckpointAt(&g_gclk, wall, cpu, gclk_units());
	if (__builtin_expect(g_gclk_calib != NULL, 0) && wall - g_gclk_calib_last_wall >= 100000000ull)
		gclk_calib_row(wall, "W");
	return v;
}

/* The injected VirtClock now_ns (and the HLE Time Manager's clock) when armed.  Owner:
 * interpolated read (mode=cpu: by wall, capped 2 ms; mode=work: by the live lane counters,
 * never by wall), after an inline checkpoint when 2 ms of wall have passed since the last one
 * -- so idle notes drain and other threads see progress even if the tick thread that raises
 * checkpoints is starved.  Any other thread (pump, tick, Mach exception, timer): the
 * published value only. */
bool g_gclk_idle_relax = false;
static pthread_mutex_t gclk_hb_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gclk_hb_cv = PTHREAD_COND_INITIALIZER;
static std::atomic<bool> gclk_hb_parked{false};
static std::atomic<bool> gclk_hb_quit{false};

void gclk_hb_request_stop(void)
{
	pthread_mutex_lock(&gclk_hb_mtx);
	gclk_hb_quit.store(true, std::memory_order_release);
	pthread_cond_broadcast(&gclk_hb_cv);
	pthread_mutex_unlock(&gclk_hb_mtx);
}

static uint64_t gclk_now_ns(void)
{
	if (g_snapshot_clock_frozen.load(std::memory_order_acquire) ||
	    g_gclk.suspend_active.load(std::memory_order_acquire))
		return GuestClockReadPublished(&g_gclk);
	if (gclk_on_owner()) {
		const uint64_t wall = gclk_wall_ns();
		if (GuestClockOwnerCheckpointDue(&g_gclk, wall)) {
			gclk_checkpoint(wall);
			__atomic_store_n(&g_gclk_self_ckpts, g_gclk_self_ckpts + 1, __ATOMIC_RELAXED);
		}
		return GuestClockReadOwnerAt(&g_gclk, wall, gclk_units());
	}
	if (g_gclk_idle_relax && g_gclk.mode == GUEST_CLOCK_MODE_CLAMP)
		return GuestClockReadPublishedAt(&g_gclk, gclk_wall_ns());
	return GuestClockReadPublished(&g_gclk);
}

static uint64_t vclk_gclk_now_ns(void *)
{
	return gclk_now_ns();
}

extern "C" void ns_guest_clock_cpu_checkpoint(void)
{
	if (!ns_guest_clock_armed() || !gclk_on_owner())
		return;
	gclk_checkpoint(gclk_wall_ns());
}

extern "C" void ns_guest_clock_idle_begin(uint64_t max_sleep_ns)
{
	if (!ns_guest_clock_armed() || !g_gclk_idle_relax ||
	    g_gclk.mode != GUEST_CLOCK_MODE_CLAMP || !gclk_on_owner())
		return;
	GuestClockIdleBegin(&g_gclk, gclk_wall_ns(), max_sleep_ns);
}

extern "C" void ns_guest_clock_idle_end(void)
{
	if (!ns_guest_clock_armed() || !g_gclk_idle_relax ||
	    g_gclk.mode != GUEST_CLOCK_MODE_CLAMP || !gclk_on_owner())
		return;
	GuestClockIdleEnd(&g_gclk, gclk_wall_ns());
	/* Dekker seq_cst with gclk_heartbeat_main's gclk_hb_parked store: only acquire
	 * the mutex when the heartbeat thread actually parked during this nap. */
	if (gclk_hb_parked.load(std::memory_order_seq_cst)) {
		pthread_mutex_lock(&gclk_hb_mtx);
		pthread_cond_signal(&gclk_hb_cv);
		pthread_mutex_unlock(&gclk_hb_mtx);
	}
}

std::atomic<bool> g_battery_idle_throttle{false};

extern "C" void ns_guest_clock_nap_sleep(long slice_ns)
{
	if (g_battery_idle_throttle.load(std::memory_order_relaxed) &&
	    slice_ns < 2000000L)
		slice_ns = 2000000L;
	const uint64_t a = gclk_wall_ns();
	struct timespec ts = { 0, slice_ns };
	nanosleep(&ts, NULL);
	const uint64_t b = gclk_wall_ns();
	GuestClockNoteIdle(&g_gclk, GUEST_CLOCK_IDLE_NAP, b > a ? b - a : 0);
	if (gclk_on_owner())
		gclk_checkpoint(b);
}

/* MMIO idle-poll sleep (mmio_bus.cpp region_read).  May run on the Mach exception thread
 * with the CPU thread suspended at its load, so it only NOTES the idle (atomic mailbox) and
 * never checkpoints: the owner's next checkpoint credits it. */
static void gclk_mmio_idle_sleep(unsigned usec)
{
	const uint64_t a = gclk_wall_ns();
	usleep(usec);
	const uint64_t b = gclk_wall_ns();
	GuestClockNoteIdle(&g_gclk, GUEST_CLOCK_IDLE_MMIO, b > a ? b - a : 0);
}

static pthread_mutex_t vm_sleep_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vm_sleep_cv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t vm_sleep_state_cv = PTHREAD_COND_INITIALIZER;
static bool vm_sleep_abort = false;
std::atomic<bool> vm_sleep_resync_time_20c{false};
static char vm_sleep_reason[64] = "rpc";
static char vm_sleep_wake_reason[64] = "rpc";

static void vm_sleep_copy_reason(char (&dst)[64], const char *reason, const char *fallback)
{
	const char *src = (reason && reason[0]) ? reason : fallback;
	snprintf(dst, sizeof(dst), "%s", src);
}



static void vm_sleep_timespec_after_ms(struct timespec *ts, uint32_t ms)
{
	clock_gettime(CLOCK_REALTIME, ts);
	ts->tv_sec += (time_t)(ms / 1000u);
	ts->tv_nsec += (long)((ms % 1000u) * 1000000u);
	if (ts->tv_nsec >= 1000000000L) {
		ts->tv_sec += ts->tv_nsec / 1000000000L;
		ts->tv_nsec %= 1000000000L;
	}
}

static void vm_sleep_cpu_park(void)
{
	pthread_mutex_lock(&vm_sleep_mtx);
	if (vm_sleep_abort || !ns_vm_sleep_is_requested() || ns_vm_sleep_is_active()) {
		pthread_mutex_unlock(&vm_sleep_mtx);
		return;
	}
	ns_classic_watch_reset("vm_sleep_enter");
	const uint64_t suspend_cpu =
	    g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns();
	GuestClockSuspendBegin(&g_gclk, gclk_wall_ns(), suspend_cpu, gclk_units());
	PmuBacklightSetSleepBlackout(true);
	audio_set_vm_sleep_quiet(true);
	ns_vm_sleep_active_word().store(1, std::memory_order_release);
	pthread_cond_broadcast(&vm_sleep_state_cv);
	char enter_reason[64];
	snprintf(enter_reason, sizeof(enter_reason), "%s", vm_sleep_reason);
	pthread_mutex_unlock(&vm_sleep_mtx);

	fprintf(stderr, "[VM-SLEEP] entered reason=%s\n", enter_reason);
	ns_rpc_emit_sleep_state(true);

	pthread_mutex_lock(&vm_sleep_mtx);
	while (ns_vm_sleep_is_requested() && !vm_sleep_abort) {
		pthread_cond_wait(&vm_sleep_cv, &vm_sleep_mtx);
	}
	const uint64_t resume_cpu =
	    g_gclk.mode == GUEST_CLOCK_MODE_CLAMP ? 0 : gclk_thread_cpu_ns();
	GuestClockSuspendEnd(&g_gclk, gclk_wall_ns(), resume_cpu, gclk_units());
	ns_cpu_pace_vm_sleep_exit();
	ns_classic_watch_reset("vm_sleep_exit");
	PmuBacklightSetSleepBlackout(false);
	audio_set_vm_sleep_quiet(false);
	vm_sleep_resync_time_20c.store(true, std::memory_order_release);
	ns_vm_sleep_active_word().store(0, std::memory_order_release);
	ns_vm_sleep_requested_word().store(0, std::memory_order_release);
	char exit_reason[64];
	snprintf(exit_reason, sizeof(exit_reason), "%s",
	         vm_sleep_abort ? "shutdown" : vm_sleep_wake_reason);
	pthread_cond_broadcast(&vm_sleep_cv);
	pthread_cond_broadcast(&vm_sleep_state_cv);
	pthread_mutex_unlock(&vm_sleep_mtx);

	vm_sleep_pmu_resync_if_needed();
	fprintf(stderr, "[VM-SLEEP] exited reason=%s\n", exit_reason);
	ns_rpc_emit_sleep_state(false);
}

bool vm_sleep_set(bool sleeping, const char *reason, uint32_t timeout_ms)
{
	const uint32_t bound_ms = timeout_ms ? timeout_ms : 5000u;
	struct timespec deadline;
	vm_sleep_timespec_after_ms(&deadline, bound_ms);

	pthread_mutex_lock(&vm_sleep_mtx);
	if (sleeping) {
		if (vm_sleep_abort || !tick_thread_active) {
			pthread_mutex_unlock(&vm_sleep_mtx);
			return false;
		}
		if (ns_vm_sleep_is_active()) {
			pthread_mutex_unlock(&vm_sleep_mtx);
			return true;
		}
		vm_sleep_copy_reason(vm_sleep_reason, reason, "rpc");
		ns_vm_sleep_requested_word().store(1, std::memory_order_release);
		pthread_mutex_unlock(&vm_sleep_mtx);

		// Kick CPU out of tight blocks / OP_IDLE_TIME so it reaches check_spcflags().
		ns_cpu_pace_wake_waiters();
		TriggerInterrupt();
		idle_resume();

		pthread_mutex_lock(&vm_sleep_mtx);
		while (!ns_vm_sleep_is_active() && !vm_sleep_abort &&
		       ns_vm_sleep_is_requested()) {
			struct timespec step_dl;
			vm_sleep_timespec_after_ms(&step_dl, 50u);
			const bool at_limit = (step_dl.tv_sec > deadline.tv_sec) ||
			    (step_dl.tv_sec == deadline.tv_sec && step_dl.tv_nsec > deadline.tv_nsec);
			if (pthread_cond_timedwait(&vm_sleep_state_cv, &vm_sleep_mtx,
			                           at_limit ? &deadline : &step_dl) == ETIMEDOUT) {
				struct timespec now;
				clock_gettime(CLOCK_REALTIME, &now);
				if (now.tv_sec > deadline.tv_sec ||
				    (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec)) {
					break;
				}
				// Re-nudge in case the first TriggerInterrupt raced a nested depth > 1 return.
				pthread_mutex_unlock(&vm_sleep_mtx);
				TriggerInterrupt();
				idle_resume();
				pthread_mutex_lock(&vm_sleep_mtx);
			}
		}
		const bool active = ns_vm_sleep_is_active();
		if (!active) {
			ns_vm_sleep_requested_word().store(0, std::memory_order_release);
		}
		pthread_mutex_unlock(&vm_sleep_mtx);
		return active;
	}

	vm_sleep_copy_reason(vm_sleep_wake_reason, reason, "rpc");
	ns_vm_sleep_requested_word().store(0, std::memory_order_release);
	pthread_cond_broadcast(&vm_sleep_cv);
	while (ns_vm_sleep_is_active()) {
		if (pthread_cond_timedwait(&vm_sleep_state_cv, &vm_sleep_mtx, &deadline) == ETIMEDOUT) {
			break;
		}
	}
	const bool awake = !ns_vm_sleep_is_active();
	pthread_mutex_unlock(&vm_sleep_mtx);
	return awake;
}

static void vm_sleep_request_wake(const char *reason)
{
	pthread_mutex_lock(&vm_sleep_mtx);
	if (ns_vm_sleep_is_requested() || ns_vm_sleep_is_active()) {
		vm_sleep_copy_reason(vm_sleep_wake_reason, reason, "wake");
		ns_vm_sleep_requested_word().store(0, std::memory_order_release);
		pthread_cond_broadcast(&vm_sleep_cv);
	}
	pthread_mutex_unlock(&vm_sleep_mtx);
}

void vm_sleep_abort_for_shutdown(void)
{
	pthread_mutex_lock(&vm_sleep_mtx);
	vm_sleep_abort = true;
	vm_sleep_copy_reason(vm_sleep_wake_reason, "shutdown", "shutdown");
	ns_vm_sleep_requested_word().store(0, std::memory_order_release);
	pthread_cond_broadcast(&vm_sleep_cv);
	pthread_cond_broadcast(&vm_sleep_state_cv);
	pthread_mutex_unlock(&vm_sleep_mtx);
	gclk_hb_request_stop();
	ns_cpu_pace_wake_waiters();
}

/* ---- WB-2: 4 ms Duty-Cycle CPU Speed Governor (main_unix.cpp glue) ---- */
pthread_mutex_t g_cpu_pace_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cpu_pace_cv;
pthread_once_t g_cpu_pace_cv_once = PTHREAD_ONCE_INIT;
static CpuPaceState g_cpu_pace_state = {};
std::atomic<int> g_cpu_pace_pct{100};
static std::atomic<uint64_t> g_cpu_pace_wake_epoch{0};
static bool g_cpu_pace_in_idle_wait = false;
static bool g_cpu_pace_resting = false;
static bool g_cpu_pace_thread_started = false;
static bool g_cpu_pace_thread_quit = false;
static pthread_t g_cpu_pace_thread;

void cpu_pace_init_cv_once(void)
{
#if defined(__APPLE__)
	pthread_cond_init(&g_cpu_pace_cv, NULL);
#else
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&g_cpu_pace_cv, &attr);
	pthread_condattr_destroy(&attr);
#endif
}

static uint64_t cpu_pace_monotonic_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void cpu_pace_cond_timedwait_ns(pthread_cond_t *cv, pthread_mutex_t *mtx, uint64_t rel_ns)
{
#if defined(__APPLE__)
	struct timespec rel = {
		(time_t)(rel_ns / 1000000000ull),
		(long)(rel_ns % 1000000000ull),
	};
	pthread_cond_timedwait_relative_np(cv, mtx, &rel);
#else
	struct timespec abs_ts;
	clock_gettime(CLOCK_MONOTONIC, &abs_ts);
	const uint64_t total_ns = (uint64_t)abs_ts.tv_nsec + rel_ns;
	abs_ts.tv_sec += (time_t)(total_ns / 1000000000ull);
	abs_ts.tv_nsec = (long)(total_ns % 1000000000ull);
	pthread_cond_timedwait(cv, mtx, &abs_ts);
#endif
}

void ns_cpu_pace_wake_waiters(void)
{
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	g_cpu_pace_wake_epoch.fetch_add(1, std::memory_order_release);
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
}

static void *cpu_pace_thread_main(void *)
{
	pthread_mutex_lock(&g_cpu_pace_mtx);
	while (!g_cpu_pace_thread_quit) {
		const int pct = g_cpu_pace_pct.load(std::memory_order_acquire);
		if (pct >= 100 || pct < 1 || g_cpu_pace_in_idle_wait || g_cpu_pace_resting ||
		    ns_vm_sleep_is_active() || ns_vm_sleep_is_requested() || host_shutdown_requested) {
			pthread_cond_wait(&g_cpu_pace_cv, &g_cpu_pace_mtx);
			continue;
		}
		const uint64_t now_ns = cpu_pace_monotonic_ns();
		if (g_cpu_pace_state.deadline_ns == 0 && g_cpu_pace_state.resume_ns == 0) {
			g_cpu_pace_state.deadline_ns = now_ns + CPU_PACE_RUN_NS_PER_PCT * (uint64_t)pct;
		}
		if (g_cpu_pace_state.resume_ns != 0) {
			cpu_pace_cond_timedwait_ns(&g_cpu_pace_cv, &g_cpu_pace_mtx, 4000000ull);
			continue;
		}
		if (now_ns < g_cpu_pace_state.deadline_ns) {
			const uint64_t wait_ns = g_cpu_pace_state.deadline_ns - now_ns;
			cpu_pace_cond_timedwait_ns(&g_cpu_pace_cv, &g_cpu_pace_mtx, wait_ns);
			continue;
		}
		pthread_mutex_unlock(&g_cpu_pace_mtx);
		ns_cpu_pace_request_cpu_poll();
		pthread_mutex_lock(&g_cpu_pace_mtx);
		if (!g_cpu_pace_thread_quit && !g_cpu_pace_in_idle_wait && !g_cpu_pace_resting &&
		    g_cpu_pace_pct.load(std::memory_order_acquire) < 100) {
			cpu_pace_cond_timedwait_ns(&g_cpu_pace_cv, &g_cpu_pace_mtx, 2000000ull);
		}
	}
	pthread_mutex_unlock(&g_cpu_pace_mtx);
	return NULL;
}

void ns_cpu_pace_ensure_thread_started_locked(void)
{
	if (g_cpu_pace_thread_started || g_cpu_pace_thread_quit)
		return;
	if (pthread_create(&g_cpu_pace_thread, NULL, cpu_pace_thread_main, NULL) == 0) {
		g_cpu_pace_thread_started = true;
	}
}

void ns_cpu_pace_stop_thread(void)
{
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	const bool was_started = g_cpu_pace_thread_started;
	g_cpu_pace_thread_quit = true;
	g_cpu_pace_wake_epoch.fetch_add(1, std::memory_order_release);
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
	if (was_started) {
		pthread_join(g_cpu_pace_thread, NULL);
		pthread_mutex_lock(&g_cpu_pace_mtx);
		g_cpu_pace_thread_started = false;
		pthread_mutex_unlock(&g_cpu_pace_mtx);
	}
}

static int ns_cpu_pace_resolve_startup_percent(bool prefs_ready)
{
	const char *env = getenv("NS_CPU_SPEED");
	if (env && *env) {
		int pct = 100;
		if (!cpu_pace_parse_percent(env, &pct)) {
			fprintf(stderr,
			        "[CPU-PACE] REFUSED invalid NS_CPU_SPEED='%s' (expected integer 1..100)\n",
			        env);
			fflush(stderr);
			exit(2);
		}
		return pct;
	}
	if (prefs_ready) {
		const int32 pref_pct = PrefsFindInt32("cpuspeed");
		if (pref_pct >= 1 && pref_pct <= 100)
			return (int)pref_pct;
		if (pref_pct != 0)
			fprintf(stderr, "[CPU-PACE] invalid config cpuspeed %d; using 100 (valid 1..100)\n",
			        (int)pref_pct);
	}
	return 100;
}

extern "C" void ns_cpu_pace_service_boundary(bool allow_sleep, bool terminal_unwind, bool vm_sleep_requested)
{
	const int pct = g_cpu_pace_pct.load(std::memory_order_acquire);
	if (pct >= 100 || pct < 1)
		return;
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	for (;;) {
		const int cur_pct = g_cpu_pace_pct.load(std::memory_order_acquire);
		if (cur_pct >= 100 || cur_pct < 1 || !allow_sleep || terminal_unwind || vm_sleep_requested ||
		    g_cpu_pace_in_idle_wait || g_cpu_pace_thread_quit || host_shutdown_requested ||
		    ns_vm_sleep_is_requested()) {
			g_cpu_pace_resting = false;
			pthread_cond_broadcast(&g_cpu_pace_cv);
			pthread_mutex_unlock(&g_cpu_pace_mtx);
			return;
		}
		uint64_t rest_ns = 0;
		const uint64_t now_ns = cpu_pace_monotonic_ns();
		cpu_pace_step(&g_cpu_pace_state, cur_pct, now_ns, &rest_ns);
		if (rest_ns == 0) {
			g_cpu_pace_resting = false;
			pthread_cond_broadcast(&g_cpu_pace_cv);
			pthread_mutex_unlock(&g_cpu_pace_mtx);
			return;
		}
		const uint64_t wake_epoch = g_cpu_pace_wake_epoch.load(std::memory_order_acquire);
		g_cpu_pace_resting = true;
		pthread_cond_broadcast(&g_cpu_pace_cv);
		cpu_pace_cond_timedwait_ns(&g_cpu_pace_cv, &g_cpu_pace_mtx, rest_ns);
		if (g_cpu_pace_wake_epoch.load(std::memory_order_acquire) != wake_epoch) {
			cpu_pace_reset(&g_cpu_pace_state);
			g_cpu_pace_resting = false;
			pthread_cond_broadcast(&g_cpu_pace_cv);
			pthread_mutex_unlock(&g_cpu_pace_mtx);
			return;
		}
	}
}

extern "C" void ns_cpu_pace_idle_begin(void)
{
	if (g_cpu_pace_pct.load(std::memory_order_relaxed) >= 100 && !ns_cpu_pace_armed())
		return;
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	g_cpu_pace_in_idle_wait = true;
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
}

extern "C" void ns_cpu_pace_idle_end(void)
{
	if (g_cpu_pace_pct.load(std::memory_order_relaxed) >= 100 && !ns_cpu_pace_armed())
		return;
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	g_cpu_pace_in_idle_wait = false;
	cpu_pace_reset(&g_cpu_pace_state);
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
}

extern "C" void ns_cpu_pace_vm_sleep_exit(void)
{
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	g_cpu_pace_in_idle_wait = false;
	g_cpu_pace_resting = false;
	cpu_pace_reset(&g_cpu_pace_state);
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
}

extern "C" bool ns_cpu_pace_set_percent(int percent)
{
	if (percent < 1 || percent > 100)
		return false;
	pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
	pthread_mutex_lock(&g_cpu_pace_mtx);
	g_cpu_pace_pct.store(percent, std::memory_order_release);
	cpu_pace_reset(&g_cpu_pace_state);
	bool need_jit_flush = false;
	if (percent < 100) {
		if (__atomic_load_n(ns_cpu_pace_armed_word(), __ATOMIC_RELAXED) == 0) {
			__atomic_store_n(ns_cpu_pace_armed_word(), 1, __ATOMIC_RELEASE);
			need_jit_flush = true;
		}
		if (tick_thread_active)
			ns_cpu_pace_ensure_thread_started_locked();
	}
	g_cpu_pace_wake_epoch.fetch_add(1, std::memory_order_release);
	pthread_cond_broadcast(&g_cpu_pace_cv);
	pthread_mutex_unlock(&g_cpu_pace_mtx);
	if (need_jit_flush)
		ns_cpu_pace_arm_jit_flush_if_needed();
	if (percent < 100)
		ns_cpu_pace_request_cpu_poll();
	return true;
}

extern "C" int ns_cpu_pace_get_percent(void)
{
	return g_cpu_pace_pct.load(std::memory_order_acquire);
}

void vm_sleep_reset_for_restart(void)
{
	pthread_mutex_lock(&vm_sleep_mtx);
	if (!g_ns_term_draining) {
		vm_sleep_abort = false;
		ns_vm_sleep_requested_word().store(0, std::memory_order_release);
		ns_vm_sleep_active_word().store(0, std::memory_order_release);
		vm_sleep_resync_time_20c.store(false, std::memory_order_release);
	}
	pthread_mutex_unlock(&vm_sleep_mtx);
}

static void vm_sleep_wait_if_active_ms(uint32_t ms)
{
	if (!ns_vm_sleep_is_active())
		return;
	struct timespec ts;
	vm_sleep_timespec_after_ms(&ts, ms ? ms : 50u);
	pthread_mutex_lock(&vm_sleep_mtx);
	if (ns_vm_sleep_is_active() && !vm_sleep_abort) {
		pthread_cond_timedwait(&vm_sleep_cv, &vm_sleep_mtx, &ts);
	}
	pthread_mutex_unlock(&vm_sleep_mtx);
}

static void vm_sleep_wait_if_active_sched(void)
{
	if (ns_vm_sleep_is_active() && !vm_sleep_abort) {
		vm_sleep_wait_if_active_ms(200u);
	}
}

static const NsVmSleepOps k_vm_sleep_ops = {
	vm_sleep_set,
	vm_sleep_request_wake,
	vm_sleep_abort_for_shutdown,
	vm_sleep_cpu_park,
	vm_sleep_wait_if_active_sched,
	vm_sleep_wait_if_active_ms,
	ss_snapshot_save_to_bundle,
	ss_snapshot_get_restore_status,
};

/* mode=clamp freeze detector: stamps the host clock every ~0.5 ms while the CPU is
 * executing (guest_clock.h, THE RULE). USER_INTERACTIVE on macOS so the scheduler does not
 * deschedule it ALONE. When NS_GCLK_IDLE_RELAX=1 (default; tracker #36, census #394), the
 * heartbeat parks on gclk_hb_cv while the CPU thread is napping in pownap_wait/idle_wait
 * and wakes immediately on nap exit, eliminating ~2 kHz idle wakeups while preserving full
 * 500 us freeze detection during active execution and boot calibration. */
bool g_gclk_hb_started = false;
void *gclk_heartbeat_main(void *)
{
#if defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
	const struct timespec ts = { 0, (long)g_gclk.clamp_hb_period_ns };
	uint64_t active_beats = 0;
	for (;;) {
		if (gclk_hb_quit.load(std::memory_order_acquire))
			break;
		if (ns_vm_sleep_is_active()) {
			ns_vm_sleep_wait_if_active_ms(200u);
			continue;
		}
		if (g_gclk_idle_relax && GuestClockIsIdle(&g_gclk)) {
			pthread_mutex_lock(&gclk_hb_mtx);
			gclk_hb_parked.store(true, std::memory_order_seq_cst);
			bool parked_once = false;
			while (GuestClockIsIdle(&g_gclk) &&
			       !gclk_hb_quit.load(std::memory_order_acquire) &&
			       !ns_vm_sleep_is_active()) {
				if (!parked_once) {
					g_gclk.idle_relax_parks.fetch_add(1, std::memory_order_relaxed);
					parked_once = true;
				}
				pthread_cond_wait(&gclk_hb_cv, &gclk_hb_mtx);
			}
			gclk_hb_parked.store(false, std::memory_order_relaxed);
			pthread_mutex_unlock(&gclk_hb_mtx);
			active_beats = 0;
			if (gclk_hb_quit.load(std::memory_order_acquire))
				break;
			continue;
		}
		nanosleep(&ts, NULL);
		if (gclk_hb_quit.load(std::memory_order_acquire))
			break;
		if (ns_vm_sleep_is_active())
			continue;
		if (g_gclk_idle_relax && GuestClockIsIdle(&g_gclk))
			continue;
		GuestClockHeartbeat(&g_gclk, gclk_wall_ns());
		/* While CPU is active under NS_GCLK_IDLE_RELAX=1 after at least one nap
		 * (and only while the live 60 Hz tick thread is running, never during
		 * NS_TEST_HEX in-process JIT selftests where tick_thread_active==false),
		 * tick_sleep_paced_until may still be sleeping out its 16.625 ms idle tick.
		 * Driving ~1 kHz checkpoint requests on every 2nd active heartbeat (starting
		 * on beat 0) keeps published_ns advancing for EventScheduler/OHCI/Cuda/DEC
		 * timers immediately on early nap exit with zero extra host wakeups. */
		if (g_gclk_idle_relax && tick_thread_active &&
		    !tick_thread_cancel.load(std::memory_order_acquire) &&
		    g_gclk.idle_relax_entries.load(std::memory_order_relaxed) > 0 &&
		    (active_beats++ & 1ull) == 0)
			ns_request_cpu_clock_checkpoint();
	}
	return NULL;
}

static uint64 gclk_timer_now_ns(void)
{
	return gclk_now_ns();
}

void gclk_report(const char *when)
{
	if (!ns_guest_clock_armed())
		return;
	GuestClockReport r;
	GuestClockSnapshot(&g_gclk, gclk_wall_ns(), &r);
	/* Leading fields are the #1981 receipt in its registered order; the rest qualify it.
	 * ratio = wall/guest: ~1 on a quiet host, ~2 under a 50/50 SIGSTOP duty cycle.  The gap
	 * histogram separates starvation (many mid gaps) from a few long stops. */
	const bool clamp = r.mode == GUEST_CLOCK_MODE_CLAMP;
	char cpu_s[32];
	if (clamp)
		snprintf(cpu_s, sizeof cpu_s, "unread");   /* mode=clamp never reads thread CPU */
	else
		snprintf(cpu_s, sizeof cpu_s, "%.3f", r.cpu_s);
	fprintf(stderr, "[GCLK] guest_s=%.3f wall_s=%.3f cpu_s=%s nap_s=%.3f ratio=%.3f "
	        "max_checkpoint_gap_ms=%.1f checkpoints=%llu self_checkpoints=%llu "
	        "mmio_idle_s=%.3f clipped_s=%.3f interp_capped=%llu nap_notes=%llu "
	        "nap_ceiled=%llu mmio_notes=%llu mmio_ceiled=%llu "
	        "gap_hist=<2ms:%llu,<5ms:%llu,<20ms:%llu,<100ms:%llu,>=100ms:%llu when=%s\n",
	        r.guest_s, r.wall_s, cpu_s, r.nap_s, r.ratio, r.max_gap_ms,
	        (unsigned long long)r.checkpoints,
	        (unsigned long long)__atomic_load_n(&g_gclk_self_ckpts, __ATOMIC_RELAXED),
	        r.mmio_s, r.clipped_s, (unsigned long long)r.interp_capped,
	        (unsigned long long)r.nap_notes, (unsigned long long)r.nap_ceiled,
	        (unsigned long long)r.mmio_notes, (unsigned long long)r.mmio_ceiled,
	        (unsigned long long)r.gap_hist[0], (unsigned long long)r.gap_hist[1],
	        (unsigned long long)r.gap_hist[2], (unsigned long long)r.gap_hist[3],
	        (unsigned long long)r.gap_hist[4], when);
	if (clamp) {
		/* #1938 design (A) receipt.  wall_us is the HOST clock (commpage CLOCK_UPTIME_RAW since
		 * arming), never the paced one, so guest_per_wall is a host-side measurement: 1.000 on
		 * a quiet host, below 1 by exactly clipped_us under whole-process freezes.
		 *   clipped_us / clips  = time discarded (frozen span beyond max_step) / how often;
		 *   frozen_us / frozen_events = what the heartbeat recorded as frozen;
		 *   busy_gaps (busy_ckpt of them ended at a checkpoint, the rest at an owner clock read),
		 *   busy_us, busy_hist = CPU-thread gaps > max_step credited IN FULL because the
		 *   process was running (the quiet 2-20 ms gaps of the first acceptance land here);
		 *   max_gap_us = largest single gap between owner observations; hb_beats / hb_max_gap_us
		 *   = heartbeat liveness (hb_beats=0 means every long gap would read as frozen).
		 * NOTE: no "ratio=" token on this line -- ns-load-ab keys the main receipt on it. */
		const double guest_us = r.guest_s * 1e6, wall_us = r.wall_s * 1e6;
		fprintf(stderr, "[GCLK] mode=clamp max_step_us=%.0f guest_us=%.0f wall_us=%.0f "
		        "guest_per_wall=%.5f clipped_us=%.0f clips=%llu frozen_us=%.0f frozen_events=%llu "
		        "busy_gaps=%llu busy_ckpt=%llu busy_us=%.0f "
		        "busy_hist=<2ms:%llu,<5ms:%llu,<20ms:%llu,<100ms:%llu,>=100ms:%llu "
		        "max_gap_us=%.0f observations=%llu hb_beats=%llu hb_max_gap_us=%.0f "
		        "idle_relax=%d idle_relax_entries=%llu idle_relax_parks=%llu when=%s\n",
		        r.max_step_ms * 1e3, guest_us, wall_us,
		        wall_us > 0.0 ? guest_us / wall_us : 0.0, r.clipped_s * 1e6,
		        (unsigned long long)r.clamp_clips, r.frozen_ms * 1e3,
		        (unsigned long long)r.frozen_events, (unsigned long long)r.busy_gaps,
		        (unsigned long long)r.busy_gaps_ckpt, r.busy_ms * 1e3,
		        (unsigned long long)r.busy_hist[0], (unsigned long long)r.busy_hist[1],
		        (unsigned long long)r.busy_hist[2], (unsigned long long)r.busy_hist[3],
		        (unsigned long long)r.busy_hist[4], r.clamp_max_gap_ms * 1e3,
		        (unsigned long long)r.clamp_observations, (unsigned long long)r.hb_beats,
		        r.hb_max_gap_ms * 1e3, g_gclk_idle_relax ? 1 : 0,
		        (unsigned long long)r.idle_relax_entries,
		        (unsigned long long)r.idle_relax_parks, when);
	}
	if (g_gclk_counting) {
		/* #1981 round 2 receipt, printed whenever the lanes count (mode=work, or mode=cpu with
		 * the calibration log).  lanes = per-lane units since arming (nap warps excluded), the
		 * mix a per-lane weight is judged against.  work_s = credit from units (mode=work;
		 * guest_s - work_s is idle credit).  ceiling = shadow|enforced; ceiling_hits =
		 * checkpoints whose credit outran the 50 ms-slack wall bucket; lead_max_ms = the
		 * largest guest-ahead-of-wall lead.  Exact when printed on the owner (milestones);
		 * approximate from another thread (periodic, exit). */
		const ns_virt_tick_rt *vs = ns_virt_tick_state();
		uint64_t lanes[GUEST_CLOCK_GUEST_LANES], total = 0;
		for (int l = 0; l < GUEST_CLOCK_GUEST_LANES; l++) {
			lanes[l] = vs->lane[l] - g_gclk_base_lane[l];
			total += lanes[l];
		}
		fprintf(stderr, "[GCLK] mode=%s units=%llu ns_per_unit=jit:%.3f,cached:%.3f,ijit:%.3f,"
		        "interp:%.3f work_s=%.3f ceiling=%s ceiling_hits=%llu lead_max_ms=%.1f "
		        "units_per_cpu_s=%.0f lanes=jit-body:%llu,cached-blk:%llu,ijit:%llu,"
		        "interp-insn:%llu warp=%llu ns_per_warp=%.3f idle_credit=%s when=%s\n",
		        r.mode == GUEST_CLOCK_MODE_WORK ? "work" : "cpu", (unsigned long long)total,
		        r.ns_per_unit[0], r.ns_per_unit[1], r.ns_per_unit[2], r.ns_per_unit[3],
		        r.work_s, r.enforce_ceiling ? "enforced" : "shadow",
		        (unsigned long long)r.ceiling_hits, r.lead_max_ms,
		        r.cpu_s > 0.0 ? (double)total / r.cpu_s : 0.0,
		        (unsigned long long)lanes[0], (unsigned long long)lanes[1],
		        (unsigned long long)lanes[2], (unsigned long long)lanes[3],
		        (unsigned long long)(vs->warp_units - g_gclk_base_lane[GUEST_CLOCK_WARP_SLOT]),
		        r.ns_per_unit[GUEST_CLOCK_WARP_SLOT], g_gclk.credit_idle ? "wall" : "off", when);
		if (r.checkpoints > 0 && total == 0)
			fprintf(stderr, "[GCLK] WARNING the lanes are counting but the work counter never "
			        "moved: under mode=work guest time came from idle only\n");
	}
	if (r.checkpoints == 0)
		fprintf(stderr, "[GCLK] WARNING armed but NO checkpoint ran: guest time never "
		        "advanced past its origin (the CPU thread never reached check_spcflags or "
		        "a clock read)\n");
	fflush(stderr);
}

static void gclk_report_atexit(void)
{
	gclk_hb_request_stop();
	gclk_report("exit");
	if (g_gclk_calib) {
		fflush(g_gclk_calib);
		fclose(g_gclk_calib);
		g_gclk_calib = NULL;
	}
}

/* #1981 round 2: a [GCLK] receipt at [SYSV] and [READY] (emul_op.cpp, CPU thread), so the
 * harness scores cpu_s / units AT the milestone rather than at exit after a settle window.
 * Checkpoints first so the receipt is exact. */
extern "C" void ns_guest_clock_milestone(const char *name)
{
	ns_virt_tick_milestone(name);   /* prints nothing unless NS_VIRT_TICK=icount is armed */
	if (!ns_guest_clock_armed())
		return;
	if (gclk_on_owner()) {
		const uint64_t wall = gclk_wall_ns();
		gclk_checkpoint(wall);
		if (g_gclk_calib) {
			gclk_calib_row(wall, name);
			fflush(g_gclk_calib);
		}
	}
	gclk_report(name);
}

/* Resolve NS_GUEST_CLOCK once, on the main thread, before VirtClockInit.  Returns true when
 * armed.  A malformed value exits 2: running the host clock while the caller believes the
 * paced one ran would forge the very A/B this switch exists for.
 *
 * #1981 round 2 precedence.  NS_GUEST_CLOCK is ONE switch whose values are alternatives:
 * cpu and work cannot both be armed.  NS_VIRT_TICK=icount is a separate switch and composes
 * with either: it owns 60 Hz tick delivery, and under mode=work both read the same lane
 * counter (this clock excludes the nap warp units icount adds, because a nap already earns
 * its wall time as idle). */
static bool ns_guest_clock_init_from_env(bool hex_harness)
{
#if NS_ENABLE_DIAGNOSTICS
	const char *mode = getenv("NS_GUEST_CLOCK");
	const bool mode_explicit = mode && *mode;
	/* #1938 default flip: unset resolves to clamp unless a determinism switch is armed
	 * (guest_clock.h, GuestClockResolveMode, has the why and the limits).  Same determinism
	 * test as ns_rtc_clock_init_from_env below, so the two defaults cannot disagree. */
	const bool determinism = ns_virt_tick_armed() ||
	    ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) == NS_VIRT_TICK_ARMED;
#else
	const char *mode = NULL;
	const bool mode_explicit = false;
	const bool determinism = false;
#endif
	/* Opcode/conformance runs (NS_TEST_HEX / NS_TEST_HEX_FILE) execute in
	 * milliseconds without a guest OS boot, so defaulting unset NS_GUEST_CLOCK
	 * to host avoids spawning gclk_heartbeat_main thousands of times while
	 * still honoring an explicit NS_GUEST_CLOCK setting. */
	const GuestClockMode m = (hex_harness && !mode_explicit)
		? GUEST_CLOCK_MODE_HOST
		: GuestClockResolveMode(mode, determinism);
	if (m == GUEST_CLOCK_MODE_INVALID) {
		fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK=%s is not recognised (only 'cpu', "
		        "'work' or 'clamp'; 'host', '0', 'off', 'false' or 'no' mean the host clock; unset means "
		        "clamp) -- refusing to guess\n", mode);
		fflush(stderr);
		exit(2);
	}
#if NS_ENABLE_DIAGNOSTICS
	const char *npu_env = getenv("NS_GUEST_CLOCK_NS_PER_UNIT");
	const char *ceil_env = getenv("NS_GUEST_CLOCK_WORK_CEILING");
	const char *calib_env = getenv("NS_GUEST_CLOCK_CALIB_LOG");
	const char *step_env = getenv("NS_GUEST_CLOCK_MAX_STEP_US");
#else
	const char *npu_env = NULL;
	const char *ceil_env = NULL;
	const char *calib_env = NULL;
	const char *step_env = NULL;
#endif
	const bool npu_set = npu_env && *npu_env, ceil_set = ceil_env && *ceil_env;
	const bool step_set = step_env && *step_env;
	if (m != GUEST_CLOCK_MODE_CPU && m != GUEST_CLOCK_MODE_WORK && m != GUEST_CLOCK_MODE_CLAMP) {
		if (npu_set || ceil_set || (calib_env && *calib_env) || step_set)
			fprintf(stderr, "[GCLK] NOTE NS_GUEST_CLOCK_NS_PER_UNIT / _WORK_CEILING / _CALIB_LOG "
			        "/ _MAX_STEP_US set but the guest clock resolved to host: ignored\n");
		/* Say why an unset switch did not take the clamp default, so a determinism run's
		 * log shows which clock it ran without anyone reading this function. */
		if (!mode_explicit && !hex_harness)
			fprintf(stderr, "[GCLK] host clock: NS_GUEST_CLOCK unset and a determinism switch "
			        "(NS_VIRT_TICK/NS_VIRT_TB) is armed, so the clamp default is not applied\n");
		return false;
	}
	if (m == GUEST_CLOCK_MODE_CLAMP) {
		/* #1938 design (A).  Only NS_GUEST_CLOCK_MAX_STEP_US applies; the cpu/work parameters
		 * and the calibration log (which would switch the lane counters on and change codegen)
		 * are refused as notes, not silently half-applied. */
		const uint64_t step_ns = GuestClockParseMaxStepUs(step_env, GUEST_CLOCK_DEFAULT_MAX_STEP_NS);
		if (!step_ns) {
			fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK_MAX_STEP_US=%s is not a decimal integer "
			        "of microseconds in [%u, %u] -- refusing to guess\n", step_env,
			        (unsigned)(GUEST_CLOCK_MIN_MAX_STEP_NS / 1000u),
			        (unsigned)(GUEST_CLOCK_MAX_MAX_STEP_NS / 1000u));
			fflush(stderr);
			exit(2);
		}
		if (npu_set || ceil_set || (calib_env && *calib_env))
			fprintf(stderr, "[GCLK] NOTE NS_GUEST_CLOCK_NS_PER_UNIT / _WORK_CEILING / _CALIB_LOG "
			        "set but NS_GUEST_CLOCK is 'clamp': ignored\n");
		const pthread_t self = pthread_self();
		g_gclk_owner.store(self, std::memory_order_release);
#if defined(__APPLE__) && defined(__MACH__)
		g_gclk_owner_port = pthread_mach_thread_np(self);
#endif
		/* NS_GCLK_IDLE_RELAX (default ON; tracker #36, census #394): relax clamp heartbeat,
		 * tick_sleep_paced_until, and pownap_wait while the CPU is napping. 0/off/false/no
		 * restores the continuous 500 us heartbeat + 1 ms nap/tick slices. */
#if NS_ENABLE_DIAGNOSTICS
		const char *relax_env = getenv("NS_GCLK_IDLE_RELAX");
#else
		const char *relax_env = NULL;
#endif
		const bool relax_off = relax_env && (!strcmp(relax_env, "0") ||
		    !strcasecmp(relax_env, "off") || !strcasecmp(relax_env, "false") ||
		    !strcasecmp(relax_env, "no"));
		if (relax_env && *relax_env && !relax_off && strcmp(relax_env, "1") != 0 &&
		    strcasecmp(relax_env, "on") != 0 && strcasecmp(relax_env, "true") != 0 &&
		    strcasecmp(relax_env, "yes") != 0) {
			fprintf(stderr, "[GCLK] FATAL NS_GCLK_IDLE_RELAX=%s is not recognised "
			        "(want 1/on/true/yes or 0/off/false/no) -- refusing to guess\n",
			        relax_env);
			fflush(stderr);
			exit(2);
		}
		g_gclk_idle_relax = !relax_off;
		*ns_guest_clock_idle_relax_word() = g_gclk_idle_relax ? 1 : 0;
		gclk_hb_quit.store(false, std::memory_order_relaxed);
		gclk_hb_parked.store(false, std::memory_order_relaxed);
		/* Same origin as mode=cpu (host uptime at arming).  The CPU reading is unused. */
		GuestClockInit(&g_gclk, GetTicks_usec() * 1000ull, gclk_wall_ns(), 0, 0, 0);
		GuestClockConfigureClamp(&g_gclk, step_ns, 0, 0);
		/* The freeze detector (guest_clock.h, THE RULE).  Started before the armed word is
		 * set and before any guest code, so no owner gap can predate the heartbeat.  A thread
		 * that cannot start is refused: every long busy gap would then read as frozen.
		 * On snapshot restore, defer starting hb_thread until snapshot_start_post_restore_runtime()
		 * so hb_beats cannot increment during pre-resume restore/park-and-resave. */
		if (!ss_snapshot_is_restoring()) {
			pthread_t hb_thread;
			if (pthread_create(&hb_thread, NULL, gclk_heartbeat_main, NULL) != 0) {
				fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK=clamp cannot start its heartbeat "
				        "thread: %s\n", strerror(errno));
				fflush(stderr);
				exit(2);
			}
			pthread_detach(hb_thread);
			g_gclk_hb_started = true;
		}
		*ns_guest_clock_armed_word() = 1;
		MMIOBusSetIdleSleep(gclk_mmio_idle_sleep);
		TimerConfigurePacedClock(gclk_timer_now_ns);
		atexit(gclk_report_atexit);
		fprintf(stderr, "[GCLK] ARMED mode=clamp max_step_us=%llu (%s) hb_period_us=%llu "
		        "hb_threshold_us=%llu idle_relax=%d (%s) source=%s.  Guest time = wall, except that WHOLE-PROCESS frozen time "
		        "(heartbeat thread overslept > threshold) inside one gap between CPU-thread clock "
		        "observations contributes at most max_step (#1938 design (A), revised); busy or "
		        "blocked CPU-thread gaps are credited in full; nothing discarded is repaid.  "
		        "TB/DEC/VIA/pump timers/Microseconds, tick_func deadlines and the HLE Time "
		        "Manager follow it; other threads read the published value.  NOT determinism; "
		        "LOSES real time across process freezes by design; untested on VM-on.%s\n",
		        (unsigned long long)(step_ns / 1000ull),
		        step_set ? "NS_GUEST_CLOCK_MAX_STEP_US" : "default",
		        (unsigned long long)(g_gclk.clamp_hb_period_ns / 1000ull),
		        (unsigned long long)(g_gclk.clamp_hb_threshold_ns / 1000ull),
		        g_gclk_idle_relax ? 1 : 0,
		        (relax_env && *relax_env) ? "NS_GCLK_IDLE_RELAX" : "default",
		        mode_explicit ? "NS_GUEST_CLOCK" : "default; NS_GUEST_CLOCK=host opts out",
		        ns_virt_tick_armed() ? "  NS_VIRT_TICK=icount is also armed: it owns 60 Hz tick "
		                               "delivery; this clock paces tick_func's other duties." : "");
		fflush(stderr);
		return true;
	}
	if (step_set)
		fprintf(stderr, "[GCLK] NOTE NS_GUEST_CLOCK_MAX_STEP_US set but NS_GUEST_CLOCK is not "
		        "'clamp': ignored\n");
	uint64_t ps[GUEST_CLOCK_WORK_LANES];
	bool enforce = false, credit_idle = true, nominal = false;
	uint64_t nominal_ps = 0;
	if (m == GUEST_CLOCK_MODE_WORK) {
		if (!GuestClockParseLaneWeights(npu_env, GCLK_WORK_DEFAULT_PS, ps)) {
			fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK_NS_PER_UNIT=%s is not 1 or 4 "
			        "comma-separated decimal ns values in (0, 1000000] (order jit,cached,ijit,"
			        "interp; an empty field keeps that lane's default) -- refusing to guess\n",
			        npu_env);
			fflush(stderr);
			exit(2);
		}
		/* NS_VIRT_TB=icount composition (#1991).  That switch derives TB/DEC from the same work
		 * counter at a fixed NOMINAL rate: raw TB = floor(work x TimebaseSpeed x 1000 /
		 * (units_per_tick x 60150)), `work` including the nap warps.  VirtClockNowNS (VIA,
		 * the pump/EventScheduler timers, Microseconds) is this clock, so for TB and VIA time
		 * to advance at one rate this clock must be the same function of `work`: every lane AND
		 * the warp slot at the nominal weight 1e12 / (units_per_tick x 60150) ns, idle notes
		 * NOT credited (the warp is how a nap earns).  The calibrated per-lane weights are the
		 * load-fix configuration only, NS_VIRT_TB unset.  NS_VIRT_TB is resolved after this
		 * (after VirtClockInitHost), so read its env here; it refuses (exit 2) without
		 * NS_VIRT_TICK=icount, which is already resolved.  Residual: ps rounding, <= 0.5 ps per
		 * unit (~3 ppm at the default 166,251 ps), and the origins differ (TB starts at 0, this
		 * clock at host uptime) -- rates agree, absolute values do not. */
		if (ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) == NS_VIRT_TICK_ARMED &&
		    ns_virt_tick_armed() && ns_virt_tick_state()->units) {
			nominal_ps = GuestClockNominalPsPerUnit(ns_virt_tick_state()->units,
			                                        NS_VIRT_TICK_NOMINAL_HZ_MILLI);
			if (!nominal_ps) {
				fprintf(stderr, "[GCLK] FATAL NS_VIRT_TB nominal rate rounds to 0 ps per unit "
				        "(units_per_tick=%llu) -- refusing to guess\n",
				        (unsigned long long)ns_virt_tick_state()->units);
				fflush(stderr);
				exit(2);
			}
			for (int l = 0; l < GUEST_CLOCK_WORK_LANES; l++)
				ps[l] = nominal_ps;
			nominal = true;
			credit_idle = false;
			if (npu_set)
				fprintf(stderr, "[GCLK] NOTE NS_GUEST_CLOCK_NS_PER_UNIT is ignored under "
				        "NS_VIRT_TB=icount: the nominal rate is used so TB and VirtClockNowNS "
				        "agree\n");
		}
		if (ceil_set && strcmp(ceil_env, "1") == 0)
			enforce = true;
		else if (ceil_set && strcmp(ceil_env, "0") != 0) {
			fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK_WORK_CEILING=%s (only 1 = enforce, "
			        "0/unset = shadow) -- refusing to guess\n", ceil_env);
			fflush(stderr);
			exit(2);
		}
	} else if (npu_set || ceil_set) {
		fprintf(stderr, "[GCLK] NOTE NS_GUEST_CLOCK_NS_PER_UNIT / _WORK_CEILING set but "
		        "NS_GUEST_CLOCK is 'cpu': ignored\n");
	}
	const pthread_t self = pthread_self();
	g_gclk_owner.store(self, std::memory_order_release);
#if defined(__APPLE__) && defined(__MACH__)
	g_gclk_owner_port = pthread_mach_thread_np(self);
#endif
	/* Origin: the host clock's current value, so absolute guest-ns magnitudes match the
	 * unarmed domain (anything that anchored on host uptime keeps sane numbers). */
	GuestClockInit(&g_gclk, GetTicks_usec() * 1000ull, gclk_wall_ns(), gclk_thread_cpu_ns(),
	               0, 0);
	if (m == GUEST_CLOCK_MODE_WORK || (calib_env && *calib_env)) {
		/* Before the first compile (VirtClockInitHost's contract), so the JIT emits the lane-0
		 * increment into every block; the C lanes read the same flag at run time.  Under
		 * mode=cpu this happens only for the calibration log, and changes that arm's codegen
		 * by the counter increments -- the same increments a mode=work boot pays, which is
		 * why the weights are fitted with them in. */
		ns_virt_tick_enable_counting();
		const ns_virt_tick_rt *vs = ns_virt_tick_state();
		for (int l = 0; l < GUEST_CLOCK_GUEST_LANES; l++)
			g_gclk_base_lane[l] = vs->lane[l];
		g_gclk_base_lane[GUEST_CLOCK_WARP_SLOT] = vs->warp_units;
		g_gclk_counting = true;
	}
	if (m == GUEST_CLOCK_MODE_WORK)
		GuestClockConfigureWork(&g_gclk, g_gclk_base_lane, ps, 0, enforce, credit_idle);
	if (calib_env && *calib_env) {
		g_gclk_calib = fopen(calib_env, "w");
		if (!g_gclk_calib) {
			fprintf(stderr, "[GCLK] FATAL NS_GUEST_CLOCK_CALIB_LOG=%s cannot be opened: %s\n",
			        calib_env, strerror(errno));
			fflush(stderr);
			exit(2);
		}
		fprintf(g_gclk_calib, "# gclk-calib v1 mode=%s cols: tag wall_ns cpu_ns nap_ns mmio_ns "
		        "guest_ns lane_jit lane_cached lane_ijit lane_interp warp (cumulative since arming)\n",
		        m == GUEST_CLOCK_MODE_WORK ? "work" : "cpu");
		g_gclk_calib_last_wall = g_gclk.base_wall_ns;
	}
	*ns_guest_clock_armed_word() = 1;
	MMIOBusSetIdleSleep(gclk_mmio_idle_sleep);
	TimerConfigurePacedClock(gclk_timer_now_ns);
	atexit(gclk_report_atexit);
	if (m == GUEST_CLOCK_MODE_WORK) {
		fprintf(stderr, "[GCLK] ARMED mode=work ns_per_unit=jit:%.3f,cached:%.3f,ijit:%.3f,"
		        "interp:%.3f (%s) ceiling=%s ceiling_slack_ms=%.1f idle_ceiling_ms=%.1f "
		        "checkpoint=~1kHz (tick thread, SPCFLAG_CPU_CLOCK_CHECKPOINT bit 8) + inline every "
		        "2 ms of wall on owner reads.  Guest time = sum(lane units x ns_per_unit) + noted "
		        "nap/MMIO idle; owner reads interpolate by live work, never by wall.  NOT "
		        "determinism; host time outside guest code (JIT compile, blocked pread) earns "
		        "nothing.%s%s\n",
		        (double)ps[0] / 1000.0, (double)ps[1] / 1000.0, (double)ps[2] / 1000.0,
		        (double)ps[3] / 1000.0,
		        nominal ? "NOMINAL: NS_VIRT_TB=icount composition, nap warp at the same weight, "
		                  "idle not credited"
		        : npu_set ? "NS_GUEST_CLOCK_NS_PER_UNIT" : "defaults, #1981 quiet calibration",
		        enforce ? "enforced" : "shadow", (double)g_gclk.ceiling_slack_ns / 1e6,
		        (double)g_gclk.idle_ceiling_ns / 1e6,
		        ns_virt_tick_armed() ? "  NS_VIRT_TICK=icount is also armed: it owns 60 Hz tick "
		                               "delivery; both read the same lane counter." : "",
		        g_gclk_calib ? "  Calibration log ON." : "");
		fflush(stderr);
		return true;
	}
	fprintf(stderr, "[GCLK] ARMED mode=cpu interp_cap_ms=%.1f idle_ceiling_ms=%.1f "
	        "checkpoint=~1kHz (tick thread, SPCFLAG_CPU_CLOCK_CHECKPOINT bit 8) + inline at the "
	        "cap.  Guest time = min(CPU-thread CPU + noted nap/MMIO idle, wall) per checkpoint; "
	        "TB/DEC/VIA/pump timers/Microseconds/0x20c, tick_func deadlines and the HLE Time "
	        "Manager follow it.  NOT determinism; thermal/E-core/JIT-compile time is credited "
	        "as guest time; blocked CPU-thread time (pread, locks) is not.%s%s\n",
	        (double)g_gclk.interp_cap_ns / 1e6, (double)g_gclk.idle_ceiling_ns / 1e6,
	        ns_virt_tick_armed() ? "  NS_VIRT_TICK=icount is also armed: it owns 60 Hz tick "
	                               "delivery; this clock paces tick_func's other duties." : "",
	        g_gclk_calib ? "  Calibration log ON: the lanes count (codegen differs from a "
	                       "plain cpu arm by the counter increments)." : "");
	fflush(stderr);
	return true;
}
/* ---- #1998 NS_VIRT_CLOCK=icount (default off; epic #1997 sub-issue 1, #1938 Stage B) --------
 *
 *  WHY (technical): with NS_VIRT_TICK=icount + NS_VIRT_TB=icount the #1991 exploratory pair
 *  ran IDENTICAL over 800k records, but its first VALUE difference was VIA_TIME_READ
 *  pc=0020feec (T1CL 94 vs 41): the VIA counters, the EventScheduler device timers (VIA eager
 *  expiry, VBL, USB frame, ATI vblank, Cuda SR), Microseconds, the 0x20c value and the HLE Time
 *  Manager (timer_current_time) all read VirtClockNowNS, which was still host uptime.
 *  NS_GUEST_CLOCK=work in its NS_VIRT_TB nominal composition (#1994) runs the seam at the same
 *  RATE, but it is not a deterministic function of work, for three reasons read in source:
 *   (1) any non-owner read (the pump, the tick thread, and the Mach exception thread, which
 *       dispatches a faulting JIT MMIO load such as a VIA read) returns GuestClockReadPublished, the value
 *       at the last checkpoint, and checkpoints are raised on host time (~1 kHz tick thread,
 *       plus every 2 ms of wall on owner reads);
 *   (2) its origin is GetTicks_usec() at arming, host uptime, so the floor(ns x 783360 / 1e9)
 *       VIA tick sample, and Microseconds' absolute value, differ run to run;
 *   (3) the per-checkpoint ps carry makes owner reads differ by rounding with checkpoint timing.
 *  Armed, this switch makes the seam itself a pure function of the work counter:
 *      now_ns = floor(work x 1e12 / (units_per_tick x 60150))
 *  -- the same nominal rate, the same `work` (lanes + nap warps) and the same origin 0 as the
 *  #1991 TB, readable exactly from the CPU thread and from the Mach exception thread while the
 *  CPU thread is suspended at the faulting load (every lane stores the counter to memory
 *  before the block's guest code runs).  Other threads (the pump) read it approximately, and
 *  never AHEAD of the CPU thread, so an eager expiry can only come due after the work clock
 *  passed its deadline (VIASetExactEagerExpiry closes the sub-tick rounding gap).
 *  WHY (plain): a VIA counter, a device timer and Microseconds should say the same thing after
 *  the same amount of guest work in every run, just as the timebase already does.
 *
 *  A SIBLING SWITCH, NOT A NEW MEANING OF NS_VIRT_TB (the #1991 rule): the TB-only arm is the
 *  control whose first value difference is the VIA read; folding the seam into NS_VIRT_TB would
 *  make that arm unrunnable on any later binary.  REQUIRES NS_VIRT_TICK=icount and
 *  NS_VIRT_TB=icount (without the TB switch the seam and TB would run in different domains
 *  again).  REFUSED with NS_GUEST_CLOCK=cpu|work (both replace the same seam; there is no
 *  honest precedence) and with NS_TIME_SCALE>1 (it would scale the seam and not TB).
 *
 *  WHAT THIS DOES NOT DO: the pump still runs each device-timer callback (VIA eager expiry,
 *  VBL, USB frame, ATI vblank, Cuda SR) at a host-chosen instant after its work deadline,
 *  and the HLE Time Manager thread still raises INTFLAG_TIMER from its own thread; so the
 *  instruction at which such an interrupt is TAKEN is still host-timed (#1997 sub-issues 2/3).
 *  tick_func's remaining duties (ADB autopoll, deferred-EE backstop), audio, input and display
 *  stay on host time.  The pump and TM sleeps are sized in wall ns against a clock that runs
 *  ~7x wall on the tested host (#1994 smoke), so their callbacks fire LATER in guest time than
 *  their deadlines; they cannot fire early.  ADB/Cuda input latency is NOT re-measured here. */
bool g_virt_clock_work = false;   /* written once in VirtClockInitHost, before any reader */

static uint64_t vclk_work_now_ns(void *)
{
	const ns_virt_tick_rt *s = ns_virt_tick_state();
	/* Relaxed atomic: the CPU thread (and the JIT's generated code) store `work` with plain
	 * aligned 64-bit stores; the load only has to be untorn, which AArch64 guarantees. */
	return ns_virt_tick_units_to_nominal_ns(__atomic_load_n(&s->work, __ATOMIC_RELAXED), s->units);
}

static uint64 vclk_work_timer_now_ns(void)
{
	return VirtClockNowNS(&g_virt_clock);
}

/* Resolve NS_VIRT_CLOCK once, on the main thread, before VirtClockInit.  Every refusal exits
 * 2: a caller who asked for the work seam and silently got host time would score a
 * determinism pair on the wrong arm. */
static bool ns_virt_clock_init_from_env(void)
{
	const char *mode = getenv("NS_VIRT_CLOCK");
	const enum ns_virt_tick_parse_result m = ns_virt_tick_parse_mode(mode);
	if (m == NS_VIRT_TICK_INVALID) {
		fprintf(stderr, "[VIRT-CLOCK] FATAL NS_VIRT_CLOCK=%s is not recognised (only 'icount'; "
		        "unset, 'off' or '0' mean the host seam) -- refusing to guess\n", mode);
		fflush(stderr);
		exit(2);
	}
	if (m != NS_VIRT_TICK_ARMED)
		return false;
	if (!ns_virt_tick_armed() || !ns_virt_tick_state()->units) {
		fprintf(stderr, "[VIRT-CLOCK] FATAL NS_VIRT_CLOCK=icount needs NS_VIRT_TICK=icount (it "
		        "reads that switch's work counter) -- refusing\n");
		fflush(stderr);
		exit(2);
	}
	/* NS_VIRT_TB is resolved after VirtClockInitHost (it must see an unobserved clock), so
	 * its env is read here; its own init still validates and arms it. */
	if (ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) != NS_VIRT_TICK_ARMED) {
		fprintf(stderr, "[VIRT-CLOCK] FATAL NS_VIRT_CLOCK=icount needs NS_VIRT_TB=icount: "
		        "without it TB/DEC stay on the host clock while the seam runs on work, two "
		        "guest clocks at different rates -- refusing\n");
		fflush(stderr);
		exit(2);
	}
	const GuestClockMode gm = GuestClockParseMode(getenv("NS_GUEST_CLOCK"));
	if (gm != GUEST_CLOCK_MODE_HOST) {
		fprintf(stderr, "[VIRT-CLOCK] FATAL NS_VIRT_CLOCK=icount and NS_GUEST_CLOCK=%s both "
		        "replace VirtClock's now_ns -- the two cannot be combined\n",
		        getenv("NS_GUEST_CLOCK"));
		fflush(stderr);
		exit(2);
	}
	g_virt_clock_work = true;
	return true;
}

uint64_t vclk_guest_now_ns(void *)
{
	return VirtClockNowNS(&g_virt_clock);
}
static uint64_t vclk_guest_now_usec(void *)
{
	return VirtClockNowNS(&g_virt_clock) / 1000ull;
}
/* #2016 NS_RTC_CLOCK=host|vm (ns_rtc_clock.h has the contract and the skew it introduces).
 * Resolved in VirtClockInitHost after NS_GUEST_CLOCK and NS_VIRT_TICK are final and before the
 * RTC is seeded.  Determinism is detected from the switches themselves, not from a derived
 * "is the seam deterministic" bit.  ns_virt_tick_armed() is the anchor because NS_VIRT_TB and
 * NS_VIRT_CLOCK=icount (#2024) both REQUIRE NS_VIRT_TICK and exit 2 without it; NS_VIRT_TB is
 * also read directly (it is resolved after this point) so a combination refused later still
 * logs vm first.  A future determinism switch that does not require NS_VIRT_TICK must be added
 * here, or the load-fix default would put its RTC on host time. */
static void ns_rtc_clock_init_from_env(bool load_fix_armed)
{
	const char *e = getenv("NS_RTC_CLOCK");
	const enum ns_rtc_clock_request req = ns_rtc_clock_parse(e);
	if (req == NS_RTC_CLOCK_REQ_INVALID) {
		fprintf(stderr, "[RTC] FATAL NS_RTC_CLOCK='%s' (only host or vm) -- refusing to guess "
		        "which clock the guest calendar follows\n", e);
		fflush(stderr);
		exit(2);
	}
	const bool determinism = ns_virt_tick_armed() ||
	    ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) == NS_VIRT_TICK_ARMED;
	const char *why = NULL;
	const enum ns_rtc_clock_mode m = ns_rtc_clock_resolve(req, load_fix_armed, determinism, &why);
	/* Unset and unarmed passes no reason, so nothing is printed at init: the default boot's
	 * log is unchanged until the exit receipt. */
	const bool say = req != NS_RTC_CLOCK_REQ_UNSET || load_fix_armed || determinism;
	TimerConfigureRtcClock(m, say ? why : NULL);
	if (req == NS_RTC_CLOCK_REQ_HOST && determinism)
		fprintf(stderr, "[RTC] NOTE NS_RTC_CLOCK=host under a determinism switch: the RTC "
		        "(Cuda GET_TIME, 0x20c) now differs run to run with host timing\n");
}

/* Last low-mem Time (0x20c) value actually written, and the host-time reference at that write,
 * for the exit receipt.  With NS_VIRT_EVENTS=cpu, tick60_time_1hz only queues the value; the
 * write and this receipt occur later in ve_apply.  A queued value is not yet guest-visible.
 * Written on the tick thread (or CPU thread), read at exit;
 * relaxed atomics, and the pair can tear by one write, which moves the drift by <= 1 s. */
static uint32_t g_rtc_last_20c = 0;
static uint32_t g_rtc_last_20c_ref = 0;
static uint32_t g_rtc_20c_writes = 0;

void rtc_note_lowmem_write(uint32_t mac_time)
{
	uint32 ref = 0;
	if (TimerRtcSnapshot(NULL, NULL, &ref)) {
		__atomic_store_n(&g_rtc_last_20c, mac_time, __ATOMIC_RELAXED);
		__atomic_store_n(&g_rtc_last_20c_ref, ref, __ATOMIC_RELAXED);
		__atomic_fetch_add(&g_rtc_20c_writes, 1u, __ATOMIC_RELAXED);
	}
}

static void rtc_report_atexit(void)
{
	int mode = 0;
	uint32 mac = 0, ref = 0;
	if (!TimerRtcSnapshot(&mode, &mac, &ref))
		return;
	const uint32_t n = __atomic_load_n(&g_rtc_20c_writes, __ATOMIC_RELAXED);
	const uint32_t v = __atomic_load_n(&g_rtc_last_20c, __ATOMIC_RELAXED);
	const uint32_t vref = __atomic_load_n(&g_rtc_last_20c_ref, __ATOMIC_RELAXED);
	char lm[128];
	if (n)
		snprintf(lm, sizeof lm, "lowmem_20c=%u lowmem_20c_drift_s=%lld lowmem_20c_writes=%u",
		         (unsigned)v, (long long)v - (long long)vref, (unsigned)n);
	else
		snprintf(lm, sizeof lm, "lowmem_20c=unwritten");
	/* host_wall is the seed plus host real time elapsed since it: the RTC a real Mac would
	 * show.  Unpinned it equals TimeToMacTime(time(NULL)) up to a DST change; under
	 * NS_RTC_EPOCH it is pin + elapsed.  drift_s < 0 means the guest calendar is behind. */
	fprintf(stderr, "[RTC] clock=%s mac=%u host_wall=%u drift_s=%lld %s (Mac seconds; the "
	        "0x20c drift includes any guest SET_TIME delta)\n",
	        ns_rtc_clock_mode_name(mode), (unsigned)mac, (unsigned)ref,
	        (long long)mac - (long long)ref, lm);
	fflush(stderr);
}

uint32_t g_time_scale = 1;
GuestClockHandoffState g_guest_clock_handoff = {};
/* CONFIG-FP can also run on a pre-guest failure path, before the optional ATI
 * device is configured. Keep that state explicitly inactive rather than
 * inferring a renderer from a raw preference and falsely reporting host work. */
// Idempotent: callable from both the harness early path and normal init.
static void VirtClockInitHost(bool prefs_ready)
{
	if (!VirtClockReady(&g_virt_clock)) {
		/* #1981: THE seam.  Armed, the paced clock replaces host uptime as VirtClock's
		 * now_ns; every guest-visible clock below VirtClock follows, and the time scale set
		 * just after still multiplies it.  Resolved here, before the first JIT compile, so
		 * the armed-only checkpoint poll is emitted into every block. */
		/* #1998: NS_VIRT_CLOCK=icount replaces the same seam with the work counter; it refuses
		 * NS_GUEST_CLOCK, so at most one of the two is armed. */
		const bool hex_harness = !prefs_ready &&
			((getenv("NS_TEST_HEX") && *getenv("NS_TEST_HEX")) ||
			 (getenv("NS_TEST_HEX_FILE") && *getenv("NS_TEST_HEX_FILE")));
		const bool virt_now = ns_virt_clock_init_from_env();
		const bool paced = !virt_now && ns_guest_clock_init_from_env(hex_harness);
		VirtClockInit(&g_virt_clock, (uint32_t)TimebaseSpeed,
		              virt_now ? vclk_work_now_ns
		              : paced  ? vclk_gclk_now_ns : vclk_host_now_ns, NULL);
#if NS_ENABLE_DIAGNOSTICS
		const char *value = getenv("NS_TIME_SCALE");
#else
		const char *value = NULL;
#endif
		if (value && *value) {
			g_time_scale = VirtClockParseTimeScale(value);
		} else if (prefs_ready) {
			const int pref_scale = PrefsFindInt32("timescale");
			g_time_scale = (pref_scale >= 1 && pref_scale <= 16)
			             ? (uint32_t)pref_scale : 1;
			if (pref_scale != (int)g_time_scale)
				fprintf(stderr, "[TIME-SCALE] invalid config timescale %d; using 1 (valid 1..16)\n",
				        pref_scale);
		} else {
			g_time_scale = 1;
		}
		VirtClockSetTimeScale(&g_virt_clock, g_time_scale);
		if (g_time_scale > 1)
			fprintf(stderr, "[TIME-SCALE] diagnostic guest time x%u; not truth evidence\n",
			        g_time_scale);
		else if (value && *value && strcmp(value, "1") != 0)
			fprintf(stderr, "[TIME-SCALE] invalid '%s'; using 1 (valid 1..16)\n", value);
		if (virt_now) {
			if (g_time_scale > 1) {
				/* The scale multiplies the seam and never work TB/DEC (#1991), so it would
				 * split the one rate this switch exists to establish. */
				fprintf(stderr, "[VIRT-CLOCK] FATAL NS_VIRT_CLOCK=icount with time scale x%u: "
				        "the scale would apply to the seam and not to TB/DEC -- refusing\n",
				        g_time_scale);
				fflush(stderr);
				exit(2);
			}
			/* The HLE Time Manager reads timer_current_time, outside VirtClock: point it at
			 * the seam (its thread's sleep becomes the bounded re-check loop the paced clock
			 * already uses).  The VIA eager expiry is armed at the lazy boundary.  Both before
			 * any guest code, so no TM task or VIA timer was armed in the host domain. */
			TimerConfigurePacedClock(vclk_work_timer_now_ns);
			VIASetExactEagerExpiry(true);
			fprintf(stderr, "[VIRT-CLOCK] ARMED mode=icount now_ns = floor(work x 1e12 / (%llu "
			        "x 60150)), origin 0, the same work counter and nominal rate as NS_VIRT_TB.  "
			        "On it: VIA T1/T2 (eager expiry at the lazy boundary), pump device timers "
			        "(VBL, USB frame, ATI vblank, Cuda SR), Microseconds, the 0x20c value and the "
			        "HLE Time Manager clock.  STILL HOST-TIMED: the instant the pump and the TM "
			        "thread run a due callback (interrupt delivery point), tick_func's other "
			        "duties, ADB, audio, input, display.\n",
			        (unsigned long long)ns_virt_tick_state()->units);
			fflush(stderr);
		}
		if (prefs_ready) {
			ns_rtc_clock_init_from_env(paced);
			TimerConfigureGuestClock(vclk_guest_now_usec, NULL, g_time_scale);
			atexit(rtc_report_atexit);
		}
		{
			const int pace_pct = ns_cpu_pace_resolve_startup_percent(prefs_ready);
			g_cpu_pace_pct.store(pace_pct, std::memory_order_release);
			if (pace_pct < 100) {
				__atomic_store_n(ns_cpu_pace_armed_word(), 1, __ATOMIC_RELEASE);
				fprintf(stderr, "[CPU-PACE] ARMED speed=%d%% (4 ms duty cycle; VirtClock unscaled)\n",
				        pace_pct);
				fflush(stderr);
			}
		}
	}
}

// TRUTH-PROTOCOL CONFIG-FP mechanism (docs/TRUTH-PROTOCOL.md): emit one
// resolved configuration fingerprint for ordinary boots and pre-guest ROM
// parity verdicts alike.
static void emit_config_fingerprint(void)
{
	extern bool NkSupervisorEnabled(void);
	static const char *const k_gates[] = {
		"NS_M18_TRAMPOLINE", "NS_M18_NK_SUPERVISOR", "NS_M18_PAGED_MMU",
		"NS_M18_LIVE_KDP", "NS_M18_HEAVY_68K", "NS_M18_EARLY_ECB",
		"NS_NW_TRAMPOLINE", "NS_MMIO_BUS", "NS_M18_BAT_ARENA",
		"NS_NW_PIC", "NS_NW_HOST_IRQ", "NS_NW_IRQ_CONSUME",
		"NS_M18_DEV_USB", "NS_M18_USB_HID_MOUSE", "NS_M18_USB_MASS_STORAGE",
		"NS_M18_DEV_ATI",
		"NS_EXPERIMENTAL_ATI_R100_IDENTITY",
		"NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY",
		"NS_M18_ATI_APERTURES",
		"NS_M18_ATI_AGP_TOPOLOGY",
		"NS_M18_ATI_PPLL_REF_DIV_WRITEBACK",
		"NS_M18_ATI_VBLANK_STATUS",
		"NS_M18_ATI_VBLANK_IRQ",
		"NS_M18_ATI_PM4_TRACE",
		"NS_M18_ATI_PM4_2D",
	};
	char gates[256]; gates[0] = '\0'; bool first = true;
	for (size_t i = 0; i < sizeof(k_gates) / sizeof(k_gates[0]); i++) {
		if (!MachineEnvFlag(k_gates[i])) continue;
		const char *tag = k_gates[i] + (strncmp(k_gates[i], "NS_M18_", 7) == 0 ? 7 : 3);
		if (!first) strncat(gates, ",", sizeof(gates) - strlen(gates) - 1);
		strncat(gates, tag, sizeof(gates) - strlen(gates) - 1);
		first = false;
	}
	if (first) strncpy(gates, "(none)", sizeof(gates) - 1);
	char resolved[4096]; resolved[0] = '\0';
	for (unsigned i = 0; i < MachineGraduatedGateCount(); i++) {
		const char *name = MachineGraduatedGateName(i);
		const char *tag = name + (strncmp(name, "NS_M18_", 7) == 0 ? 7 :
		                         strncmp(name, "NS_NW_", 6) == 0 ? 6 : 3);
		char item[128];
		snprintf(item, sizeof(item), "%s%s=%d", i ? "," : "", tag,
		         MachineFrontierGate(name) ? 1 : 0);
		strncat(resolved, item, sizeof(resolved) - strlen(resolved) - 1);
	}
#if NS_ENABLE_DIAGNOSTICS
	const char *uj = getenv("NS_USE_JIT");
	const char *engine = (uj && strcmp(uj, "0") == 0) ? "interp" : "jit";
#else
	const char *engine = "jit";
#endif
	const bool nk = NkSupervisorEnabled();
	const char *kdp = nk ? "live" : "forge";
	const char *profile = MachineProfileName(CurrentMachineProfile());   // #2847: names newclassic too
	const char *path68k = "n/a";
	if (nk && MachineFrontierGate("NS_M18_LIVE_KDP"))
		path68k = MachineHeavy68kEnabled() ? "heavy" : "light";
	// Ask the initialized backend instead of parsing the preference twice. Apart
	// from drifting from the real grammar, that used to call `vdesktop` VDE and
	// report an unavailable VDE/slirp backend in builds compiled without it.
	const char *network = EtherBackendName();
	// Fingerprint the backend class, never the full VDE destination: vde:cmd may
	// contain SSH credentials, while resolved identity is enough to route a report.
	const char *host3d_requested = ati_pm4_host_route_applicable
	    ? AtiPM4HostBackendName(ati_pm4_host_backend) : "inactive";
	const char *host3d_platform = ati_pm4_host_route_applicable
	    ? AtiPM4HostPlatformName(ati_pm4_host_backend) : "none";
	const char *host3d_resolved = ati_pm4_host_route_applicable
	    ? AtiPM4HostBackendName(AtiPM4HostBackendResolve(ati_pm4_host_backend))
	    : "cpu";
	fprintf(stderr,
	        "CONFIG-FP: gates=%s resolved=%s engine=%s kdp=%s profile=%s "
	        "68k=%s network=%s timescale=%u host3d=%s/%s/%s lazygates=vec:%d,fp:%d\n",
	        gates, resolved, engine, kdp, profile, path68k, network, g_time_scale,
	        host3d_requested, host3d_platform, host3d_resolved,
	        /* #1286 default flip: the RESOLVED lazy-switch gates (coupled opt-out), so a
	         * fingerprint diff shows an opted-out arm.  Appended last: existing parsers
	         * that anchor on host3d= keep matching. */
	        ns_vec_gate::enabled() ? 1 : 0, ns_vec_gate::fp_enabled() ? 1 : 0);
}

// VIA clock: virtual-clock ns -> VIA ticks (783360 Hz). 128-bit: host-uptime-scale
// ns * 783360 overflows uint64.
uint64_t mmio_via_now_ticks(void *)
{
	return (uint64_t)((unsigned __int128)VirtClockNowNS(&g_virt_clock) * VIA_CLOCK_HZ
	                  / 1000000000u);
}

/* #1953 (NS_DETLOG, default off): observers installed only when the log is armed.
 *
 * VIA: the guest-visible consumers of mmio_via_now_ticks are T1C/T2C counter reads and the
 * IFR read (lazy timer poll); VIARead reports those.  CPU ring, because the read is part of
 * the guest's instruction stream: the dispatcher is either the CPU thread or the Mach
 * exception thread with the CPU thread suspended at this load (ns_detlog.h caller contract).
 * reghash 0: on the Mach path the live GPRs are in host registers, so the in-memory file
 * would be stale.  NOT recorded: VIA reads of non-time registers, and the host-side
 * now_ticks samples taken by timer_arm on writes (they set a deadline, not a guest value).
 *
 * Scheduler: every EventScheduler callback fire (VIA expiry, VBL, USB frame, ATI vblank,
 * Cuda SR byte, DEC expiry) on the pump thread.  Host ring, APPROXIMATE ordinal.  NOT
 * established: which device (id is registration order) or that the guest observed it. */
static void ns_detlog_via_time_read(unsigned reg, uint8_t value)
{
	ns_detlog_cpu_here(NS_DETLOG_K_VIA_TIME_READ, value, reg, 0);
}

void ns_detlog_sched_fire(uint32_t id, uint64_t interval_ns)
{
	uint64_t ord[NS_DETLOG_NORD];
	ns_detlog_read_cpu_ordinals(ord);
	ns_detlog_host(NS_DETLOG_K_HOST_SCHED_FIRE, interval_ns, id, ord);
}

// M2: event scheduler (MACHINE-LAYER-PLAN §2c) + its pump thread (§2g row 3:
// "Event-scheduler callbacks - tick/timer thread"). Started only when the machine
// layer is live (MachineUsesMMIOBus() for devices, or newworld for DEC expiry).
EventScheduler *g_event_sched = NULL;
std::atomic<unsigned> g_sched_callbacks_active(0);
void ns_scheduler_drain(void)
{
	while (g_sched_callbacks_active.load(std::memory_order_acquire) != 0)
		Delay_usec(1000);
}
pthread_t sched_pump_thread;
static pthread_mutex_t sched_pump_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  sched_pump_cv  = PTHREAD_COND_INITIALIZER;
static bool sched_pump_quit = false;     // guarded by sched_pump_mtx (rev 2 I3: not volatile-as-sync)
static bool sched_pump_kicked = false;   // condvar predicate (rev 2 I3: lost-wakeup guard)
bool sched_pump_started = false;

void sched_pump_kick(void)
{
	pthread_mutex_lock(&sched_pump_mtx);
	sched_pump_kicked = true;            // (rev 2 I3) a kick before the wait is never lost
	pthread_cond_signal(&sched_pump_cv);
	pthread_mutex_unlock(&sched_pump_mtx);
}

// NS_ESCHED_PUMPSTAT counters (diagnostic; see the gate in sched_pump_main).
static bool     pumpstat_on = false;
static uint64_t pumpstat_iters = 0, pumpstat_again = 0, pumpstat_hist[8];
static uint64_t pumpstat_t0_us = 0;

static void pumpstat_dump(void)
{
	if (!pumpstat_on || !pumpstat_iters)
		return;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint64_t now_us = (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
	double secs = pumpstat_t0_us ? (double)(now_us - pumpstat_t0_us) / 1e6 : 0.0;
	fprintf(stderr, "[ESCHED-PUMP] window=%.1fs wakeups=%llu (%.0f/s) due_again=%llu\n",
	        secs, (unsigned long long)pumpstat_iters,
	        secs > 0 ? pumpstat_iters / secs : 0.0,
	        (unsigned long long)pumpstat_again);
	fprintf(stderr, "[ESCHED-PUMP] slice_hist 0:%llu <10us:%llu <50us:%llu <200us:%llu "
	        "<1ms:%llu <5ms:%llu <10ms:%llu >=10ms:%llu\n",
	        (unsigned long long)pumpstat_hist[0], (unsigned long long)pumpstat_hist[1],
	        (unsigned long long)pumpstat_hist[2], (unsigned long long)pumpstat_hist[3],
	        (unsigned long long)pumpstat_hist[4], (unsigned long long)pumpstat_hist[5],
	        (unsigned long long)pumpstat_hist[6], (unsigned long long)pumpstat_hist[7]);
}

/* #2000 NS_VIRT_EVENTS=cpu: set at init when NS_VIRT_TICK=icount is also armed (constant
 * afterwards).  Then scheduler deadlines are work deadlines on the CPU thread and the pump
 * decides nothing; without it the pump still decides WHEN, on host time. */


/* #2000 NS_VIRT_EVENTS=cpu: the pump thread's whole job when armed.  It never calls
 * run_due_events, so no device callback (VBL, USB, ATI vblank, Cuda SR, VIA, the DEC one-shot)
 * runs on this thread.  It only sleeps until the next eligible deadline (peeked, nothing fired)
 * and then:
 *   - icount mode: idle_resume() -- wakes a 68k OP_IDLE_TIME idle_wait; the CPU takes the
 *     deadline itself when its work counter reaches it, and a POW nap is paced/warped to it
 *     (pownap_wait / ns_virt_tick_cpu_nap_warp), so this wake changes no guest state;
 *   - host-kicked mode: asks the CPU thread to service the heap (timer_service + bit 9), then
 *     waits for the CPU's post-service kick (or the 10 ms cap) before it re-peeks.
 * The legacy knobs (NS_ESCHED_PROMPT, NS_ESCHED_PUMPSTAT) describe the firing pump and are not
 * read here; NS_ESCHED_YIELD_SLICE has no firing pump left to shape. */
// Relative condvar wait for PTHREAD_COND_INITIALIZER condition variables.
// On Darwin uses pthread_cond_timedwait_relative_np so NTP/wall jumps cannot stall wakeups.
void cond_timedwait_rel_ns(pthread_cond_t *cv, pthread_mutex_t *mtx, uint64_t rel_ns)
{
#if defined(__APPLE__)
	struct timespec rel = {
		(time_t)(rel_ns / 1000000000ull),
		(long)(rel_ns % 1000000000ull),
	};
	pthread_cond_timedwait_relative_np(cv, mtx, &rel);
#else
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	const uint64_t total_ns = (uint64_t)ts.tv_nsec + rel_ns;
	ts.tv_sec += (time_t)(total_ns / 1000000000ull);
	ts.tv_nsec = (long)(total_ns % 1000000000ull);
	pthread_cond_timedwait(cv, mtx, &ts);
#endif
}

static bool sched_pump_wait_slice(uint64_t slice_ns)
{
	pthread_mutex_lock(&sched_pump_mtx);
	if (!sched_pump_quit && !sched_pump_kicked)
		cond_timedwait_rel_ns(&sched_pump_cv, &sched_pump_mtx, slice_ns);
	sched_pump_kicked = false;
	const bool quit = sched_pump_quit;
	pthread_mutex_unlock(&sched_pump_mtx);
	return quit;
}

static void sched_pump_armed_loop(void)
{
	const uint64_t CAP_NS = 10000000ull;   // the legacy pump's re-check cap
	ns_virt_events_rt *st = ns_virt_events_state();
	fprintf(stderr, "[ESCHED] pump ARMED-EVENTS (NS_VIRT_EVENTS=cpu): run_due_events runs on "
	        "the CPU thread; this thread only %s\n",
	        g_ve_icount ? "wakes a 68k idle wait at the next deadline (NS_VIRT_TICK=icount "
	                      "work deadlines decide when timers fire)"
	                    : "decides WHEN on host time and asks the CPU thread to fire");
	for (;;) {
		if (ns_vm_sleep_is_active()) {
			ns_vm_sleep_wait_if_active_sched();
			pthread_mutex_lock(&sched_pump_mtx);
			const bool quit = sched_pump_quit;
			pthread_mutex_unlock(&sched_pump_mtx);
			if (quit)
				break;
			continue;
		}
		uint64_t next = 0, now = 0;
		const bool any = g_event_sched->next_deadline(&next, &now);
		uint64_t slice = CAP_NS;
		if (any) {
			if (next <= now) {
				st->timer_service.store(1, std::memory_order_release);
				st->kick.store(1, std::memory_order_release);
				/* icount mode: NO spcflag.  A running CPU takes timers only at its work
				 * deadlines; the request is honoured only by a POW nap (pownap_wait ->
				 * ns_virt_events_nap_poll), i.e. "the pump only wakes naps".  WHY: on the
				 * host seam a device timer (VBL, USB frame, the DEC one-shot) is due by HOST
				 * time; a napping guest that is not told keeps sleeping to its tick ceiling,
				 * then spins its `b .` loop -- counted as work -- until the timer's work
				 * deadline comes round (#1999 follow-up, round 2: 7x the icount-only
				 * control's post-[READY] work).  On a seam that is itself the work counter
				 * (NS_GUEST_CLOCK=work nominal) the seam does not advance during a nap, so
				 * this never fires there and determinism is unaffected. */
				if (!g_ve_icount)
					ns_request_cpu_virt_events();
				idle_resume();
			} else {
				slice = ns_virt_events_host_slice(next - now, g_time_scale, CAP_NS);
			}
		}
		if (sched_pump_wait_slice(slice))
			break;
	}
}

void *sched_pump_main(void *)
{
	// (rev 2 I3) Residual latency note: a timer added between run_due_events()
	// returning and the predicate check below is caught by sched_pump_kicked.
	// (rev 3) The 10ms cap bounds the intended SLICE, not wall-clock-step
	// distortion: timedwait targets an absolute CLOCK_REALTIME deadline, so a
	// backward NTP step can stretch ONE wait by the step size; a kick or the
	// shifted timeout recovers. Also: run_due_events() samples time_now before
	// running callbacks, so the returned slice can overshoot the true next
	// deadline by the callbacks' duration - both bounded in practice by the cap
	// and by the lazy backstops (VIA timer_poll, VirtClockReadDEC).
	ns_thread_qos_apply("pump", NS_QOS_USER_INITIATED);   // #1990: one class below cpu; WHY in ns_thread_qos.h
	/* #2000: armed, this thread fires nothing (sched_pump_armed_loop).  Resolved in main()
	 * before this thread is created. */
	if (ns_virt_events_armed()) {
		sched_pump_armed_loop();
		return NULL;
	}
	const uint64_t CAP_NS = 10000000ull;   // 10 ms re-check cap (idle floor)
	// NS_ESCHED_PROMPT: honour the scheduler's "re-pump now" signal instead of
	// sleeping the idle cap on it. DEFAULT-OFF: the sentinel conflation it fixes
	// is a real latent bug (run_due_events returned 0 for both "idle" and
	// "due, re-pump now"), but a counterbalanced 3+3 A/B on the NewWorld mouse
	// path measured NO user-visible benefit -- ADB delivery 44.1% on vs 45.1%
	// off, Talk rate 23.3/s vs 23.2/s. It only shrank the idle-period outliers
	// (read_to_latch max 18-20s -> ~2s), which flattered the MEAN while the
	// >=10ms population that actually gates input was unchanged (867-889 vs
	// 879-895 samples). Set 1 to enable. See docs in event_sched.h.
	static int prompt = -1;
	if (prompt < 0) {
		const char *e = getenv("NS_ESCHED_PROMPT");
		prompt = (e && e[0] && e[0] != '0') ? 1 : 0;
		fprintf(stderr, "[ESCHED] due-timer re-pump: %s\n",
		        prompt ? "PROMPT (honours pump_again)" : "LEGACY (sleeps idle cap)");
	}
	// NS_ESCHED_YIELD_SLICE (default-ON, #416): while the scheduler is yielded,
	// sleep until the next fire-eligible deadline instead of the 10ms idle cap.
	// Set 0 for the pre-#416 behaviour (lower idle CPU, ~3.4x worse input latency).
	{
		const char *e = getenv("NS_ESCHED_YIELD_SLICE");
		const bool on = !(e && e[0] == '0');
		EventSchedulerSliceWhileYielded(on);
		fprintf(stderr, "[ESCHED] yielded slice: %s\n",
		        on ? "NEXT-ELIGIBLE-DEADLINE (#416)" : "IDLE-CAP (pre-#416 legacy)");
	}
	// NS_ESCHED_PUMPSTAT (default-OFF): wakeup-rate / slice histogram, to tell a
	// pump waking at genuine deadlines from one spinning on a near-zero slice.
	const char *pse = getenv("NS_ESCHED_PUMPSTAT");
	pumpstat_on = (pse && pse[0] && pse[0] != '0');
	if (pumpstat_on) {
		struct timespec t0;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		pumpstat_t0_us = (uint64_t)t0.tv_sec * 1000000ull + t0.tv_nsec / 1000;
		atexit(pumpstat_dump);
		fprintf(stderr, "[ESCHED] pump-stat instrument ENABLED (diagnostic only)\n");
	}
	for (;;) {
		if (ns_vm_sleep_is_active()) {
			ns_vm_sleep_wait_if_active_sched();
			pthread_mutex_lock(&sched_pump_mtx);
			const bool quit = sched_pump_quit;
			pthread_mutex_unlock(&sched_pump_mtx);
			if (quit)
				break;
			continue;
		}
		bool pump_again = false;
		g_sched_callbacks_active.fetch_add(1, std::memory_order_acq_rel);
		uint64_t slice = g_event_sched->run_due_events(&pump_again);
		g_sched_callbacks_active.fetch_sub(1, std::memory_order_release);
		if (pumpstat_on) {
			pumpstat_iters++;
			if (pump_again) pumpstat_again++;
			unsigned b = slice == 0        ? 0 :
			             slice < 10000     ? 1 :   // <10us
			             slice < 50000     ? 2 :   // <50us
			             slice < 200000    ? 3 :   // <200us
			             slice < 1000000   ? 4 :   // <1ms
			             slice < 5000000   ? 5 :   // <5ms
			             slice < 10000000  ? 6 : 7;
			pumpstat_hist[b]++;
		}
		if (prompt && pump_again) {
			// A deadline is already due; give the emulation thread a scheduling
			// point but do not sleep the idle cap.
			sched_yield();
			continue;
		}
		if (slice == 0 || slice > CAP_NS) slice = CAP_NS;
		if (sched_pump_wait_slice(slice))
			break;
	}
	return NULL;
}

void sched_pump_stop(void)   // atexit: stop callbacks before the [VCLK] dump
{
	// (rev 3) Hazard note: this can run from the sigsegv-handler crash path
	// (sheepshaver_glue enter_mon -> QuitEmulator -> exit). The join completes
	// because machine-layer locks are held only for bounded handler bodies; if a
	// third wedged thread ever held a region lock or the timer-queue mutex at
	// crash time, this join would hang the crash diagnostics - bounded-join
	// hardening is an M3 item.
	if (!sched_pump_started) return;
	vm_sleep_abort_for_shutdown();
	pthread_mutex_lock(&sched_pump_mtx);
	sched_pump_quit = true;
	pthread_cond_signal(&sched_pump_cv);
	pthread_mutex_unlock(&sched_pump_mtx);
	pthread_join(sched_pump_thread, NULL);
	/* Quit() stops the pump before releasing guest mappings; the atexit hook
	 * then reaches this function again.  Make that second call a no-op instead
	 * of attempting to join an already-joined pthread_t. */
	sched_pump_started = false;
}
// (rev 2 I6) Ordering caveat: M1's [MMIO] stats atexit registers at bus bring-up,
// i.e. AFTER this task's block -> by LIFO it dumps BEFORE the pump stops. Cosmetic
// only (stats counters are monotonic; M2 callbacks only latch IFR bits); the
// [VCLK] dump below IS ordered after the stop.

// DEC eager-expiry hook (VirtClock on_dec_write): one-shot that latches the
// condition. Generation-guarded inside VirtClockDECExpire - stale events no-op.
static void vclk_dec_arm(void *, uint64_t ns_until_expiry, uint32_t gen)
{
	/* NS_M18_DEC_60HZ (Operation NewSheep, DEFAULT-OFF, targeted faithful DEC).
	 *
	 * WHY: on the stable base (HEAVY-8 + UI_USB_FEATURE + DTBASE_PROPAGATE) the boot
	 * spins in the System-RAM NativePowerMgr MP-timer poll. MEASURED: the DEC path
	 * already works end-to-end -- DEC is delivered into the LIVE IntDecrementer
	 * (KDP+0x384=0x00f13200), which reaches TimerDispatch (0x50322eac, 53 hits) --
	 * but only ~1.3Hz, because in steady state the NK arms DEC = 0x7fffffff/0xffffffff
	 * (idle, ~85-171s; VirtClock dec_w_msb/mid buckets). The MP-timer poll needs the
	 * NK scheduler/TimerDispatch to run at the platform's ~60Hz cadence (the un-
	 * perturbing counterpart of NS_M18_EXT_VECTOR_GATE, which cures the spin only by
	 * driving the NK ~60Hz as a side effect while injecting ~2400 EXTERNAL interrupts
	 * that destabilize the interp CFM path into the d0=0x4e2b sink).
	 *
	 * WHAT: clamp the host one-shot so the REAL DEC exception fires at >=60Hz. Every
	 * fire is the guest's own IntDecrementer running its own TimerDispatch/scheduler
	 * -- NO fake timer, NO fake notification, NO external interrupt. This models a
	 * periodic ~60Hz decrementer floor (the platform tick a real NewWorld Mac
	 * provides); the NK re-arms DEC each fire and we re-clamp, giving a steady 60Hz
	 * without touching the EXT path. A/B knob only; default OFF => byte-identical. */
	{
		static int cap_ns = -1;   // CPU-thread-only (VirtClockWriteDEC context)
		if (cap_ns < 0) {
			const char *e = getenv("NS_M18_DEC_60HZ");
			cap_ns = (e && *e && *e != '0') ? 1 : 0;
		}
		if (cap_ns) {
			const uint64_t floor_ns = 16666666ull;   // 1/60 s
			if (ns_until_expiry > floor_ns)
				ns_until_expiry = floor_ns;
		}
	}
	/* Diagnostic configuration is immutable; DEC arm/fire are event hot paths. */
	static const bool s_dec_probe = getenv("NS_DEC_PROBE") != NULL;
	if (s_dec_probe) {
		static unsigned long s_arm = 0;
		++s_arm;
		if (s_arm <= 20 || (s_arm % 50) == 0)
			fprintf(stderr, "[DEC-ARM #%lu] ns_until_expiry=%llu (~%llums) gen=%u\n",
			        s_arm, (unsigned long long)ns_until_expiry,
			        (unsigned long long)(ns_until_expiry / 1000000), gen);
	}
	if (g_event_sched) {
		// (rev 3) Cancel the previous generation's one-shot first: the guest's
		// normal pattern is "rewrite DEC every interrupt", and without the cancel
		// every mtspr DEC leaks a dead queue entry until its deadline (heap churn
		// + a pointless pump wake each). The gen guard in VirtClockDECExpire makes
		// the scheduler's cancel/callback race (event_sched.h S10) harmless.
		// CPU-thread-only context (called from VirtClockWriteDEC), so the static
		// has a single writer.
		static uint32_t last_dec_timer = 0;
		if (last_dec_timer)
			g_event_sched->cancel_event(last_dec_timer);
		last_dec_timer = g_event_sched->schedule_in(ns_until_expiry,
		                                 [gen]() {
			static const bool s_dec_probe = getenv("NS_DEC_PROBE") != NULL;
			if (s_dec_probe)
				fprintf(stderr, "[DEC-FIRE] one-shot fired gen=%u pending=%d\n",
				        gen, VirtClockDECPending(&g_virt_clock));
			const bool dec_fired = VirtClockDECExpire(&g_virt_clock, gen);
			// M3a Task 4.1: kick the CPU thread so the block-boundary poll runs the
			// DEC delivery hook (sheepshaver_glue.cpp deliver_pending_dec_exception).
			// Gated on the latch actually being set: a stale-generation expire no-ops
			// inside VirtClockDECExpire and must not wake HandleInterrupt spuriously.
			// The newworld gate is belt-and-braces (this scheduler also runs on the
			// NS_MMIO_BUS=1 named third config, where the deprecated NS_SYNTH_DEC
			// override could force the virtual clock on - paravirtual stays inert).
			//
			// Lazy-latch note: VirtClockReadDEC can also latch dec_fire on the CPU
			// thread (virt_clock.cpp - pure module, deliberately not modified). That
			// path needs no kick seam of its own: the CPU thread is by definition
			// running, and the latch is picked up by the EE-edge re-raises
			// (mtmsr/rfi, Task 3) and by the next kick from this scheduler path.
			if (MachineProfileIsNewWorld() && VirtClockDECPending(&g_virt_clock)) {
				/* Preserve the authentic kick condition. Attribute it only when
				 * this exact callback won the generation CAS. TriggerInterrupt has
				 * no result value, so request/normal-return are all we record. */
				const bool owned_kick = dec_fired &&
				        VirtClockDECPendingGeneration(&g_virt_clock) == gen;
				if (owned_kick)
					VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, false);
				TriggerInterrupt();
				if (owned_kick)
					VirtClockDECLifecycleNoteKick(&g_virt_clock, gen, true);
			}
		},
		/* fire_while_yielded (NS_M18 S3, reviewer MSG-40): the DEC one-shot must
		 * fire even while the pump is yielded under the NK supervisor — it's the
		 * async expiry that beats the NK's re-arm (the lazy-on-read path can't).
		 * DEC-scoped: only this timer fires while yielded, not the whole pump. */
		true);
	}
}

void vclk_dump_stats_atexit(void) { VirtClockDumpStats(&g_virt_clock, stderr); }
/* The composition object owns storage; references keep the legacy frontend's
 * device callbacks mechanically unchanged while later S2 slices move those
 * callbacks and MMIO registrations behind the same owner. */

uint64_t gclk_wall_ns_pub(void) { return gclk_wall_ns(); }
uint64_t gclk_thread_cpu_ns_pub(void) { return gclk_thread_cpu_ns(); }
const uint64_t *gclk_units_pub(void) { return gclk_units(); }

bool ns_cursor_lowmem_trace = false;
/* #681 cursor-mover probe. RawMouse alone cannot tell "the guest never moved the
 * cursor" apart from "the guest moved it and our sensor is stale", because both
 * print a constant. The discriminator is MTemp: in classic Mac OS the mouse
 * interrupt only STAGES the new position in MTemp ($828) and sets CrsrNew ($8ce);
 * the retrace task for the main GDevice is what promotes MTemp -> RawMouse ($82c)
 * and repositions the cursor. So:
 *
 *   MTemp moves, RawMouse frozen, CrsrNew stuck at 1  => staged but never promoted,
 *                                                        i.e. the retrace task never
 *                                                        ran (missing display VBL).
 *   MTemp frozen too                                  => deltas never reach the OS
 *                                                        cursor layer at all; the
 *                                                        fault is upstream and the
 *                                                        VBL theory is dead.
 *
 * CrsrPin ($834) is read alongside to catch a degenerate clamp rect, which would
 * pin a cursor that IS being moved. Observation only -- never writes guest state.
 * Enabled by NS_M18_CURSOR_LOWMEM_TRACE=1; costs nothing when off. */
static uint64_t ns_clm_samples = 0, ns_clm_prints = 0;
static int32_t ns_clm_mt_x_min = INT32_MAX, ns_clm_mt_x_max = INT32_MIN;
static int32_t ns_clm_mt_y_min = INT32_MAX, ns_clm_mt_y_max = INT32_MIN;
static int32_t ns_clm_rm_x_min = INT32_MAX, ns_clm_rm_x_max = INT32_MIN;
static int32_t ns_clm_rm_y_min = INT32_MAX, ns_clm_rm_y_max = INT32_MIN;
static uint32_t ns_clm_crsrnew_seen = 0;   /* bitmask of observed CrsrNew values */
static uint32_t ns_clm_pin_first = 0xffffffffu, ns_clm_pin_last = 0xffffffffu;
static uint32_t ns_clm_pin_br_first = 0xffffffffu, ns_clm_pin_br_last = 0xffffffffu;
static uint32_t ns_clm_couple_seen = 0;    /* bitmask of observed CrsrCouple values */
/* A BITMASK OVER A WHOLE RUN CANNOT ANSWER A STEADY-STATE QUESTION.
 *
 * "CrsrCouple: both values seen" is true of every healthy boot -- the byte is 0
 * before the cursor is coupled and 1 afterwards -- so the aggregate says nothing
 * about the state during the sweep. That is the same first-sample trap that made
 * CrsrPin look degenerate at (0,0,0,0). What discriminates is WHEN it last
 * changed: a last transition at sample 40 of 300,000 means the steady state is
 * whatever followed it, while a transition late in the run means the display
 * reconfiguration decoupled the cursor and never recoupled. Counts + last value
 * + the index of the last change say that without needing to know when the
 * sweep began. CrsrNew carries the identical weakness and gets the same fix. */
static uint64_t ns_clm_couple_n[2] = {0, 0};
static uint32_t ns_clm_couple_last = 0xffffffffu;
static uint64_t ns_clm_couple_last_change = 0;
static uint64_t ns_clm_crsrnew_n[2] = {0, 0};
static uint64_t ns_clm_busy_n[2] = {0, 0};      /* CrsrBusy ($8cd) zero / non-zero */
static uint32_t ns_clm_busy_last = 0xffffffffu;
static uint64_t ns_clm_busy_last_change = 0;
static uint32_t ns_clm_busy_raw = 0;
static int32_t ns_clm_dev_x_min = INT32_MAX, ns_clm_dev_x_max = INT32_MIN;
static int32_t ns_clm_dev_y_min = INT32_MAX, ns_clm_dev_y_max = INT32_MIN;
static uint32_t ns_clm_crsrnew_last = 0xffffffffu;
static uint64_t ns_clm_crsrnew_last_change = 0;
static int32_t ns_clm_pm_x_min = INT32_MAX, ns_clm_pm_x_max = INT32_MIN;
static int32_t ns_clm_pm_y_min = INT32_MAX, ns_clm_pm_y_max = INT32_MIN;
static uint64_t ns_clm_pm_invalid = 0;     /* plain-view reads outside screen range */
static uint64_t ns_clm_unreadable = 0;
/* MBState ($0172) -- THE DISCRIMINATOR for "does the guest's ADB mouse service
 * routine run at all on the ATI arm?".  Buttons and motion ride the SAME two Talk
 * reply bytes (adb.cpp: reply[0] bit 7 / reply[1] bit 7 alongside the dy/dx
 * 7-bit fields), and MBState is written by that service routine when it parses
 * them.  So a button transition observed HERE proves the packet reached the
 * driver and was decoded -- which, set against the frozen CursorDevice
 * accumulators, splits the remaining question in two:
 *
 *   MBState toggles + accumulators frozen -> the routine RUNS and drops the
 *       motion half.  The fault is inside the driver's motion path / its
 *       CrsrDevMove call, below the packet decode.
 *   MBState never toggles                 -> the routine never runs for our
 *       reports; buttons that "work" arrive by some other route entirely, and
 *       the boundary moves UP above the Talk reply.
 *
 * Sampled on the same cadence as everything else in this function.  Counting
 * both values (not a bitmask) so a single spurious toggle cannot read the same
 * as sustained clicking -- the mistake made with the CrsrNew bitmask. */
static uint64_t ns_clm_mb_n[2] = {0, 0};       /* MBState 0x00 = DOWN, 0x80 = UP */
static uint32_t ns_clm_mb_last = 0xffffffffu;
static uint64_t ns_clm_mb_changes = 0;
static uint64_t ns_clm_mb_first_change = 0;
/* #681 Round 61. Round 44 attributed 16 of the 17 MBState transitions to clicks
 * injected DURING THE SWEEP, i.e. late in the run. Round 60 then measured that
 * the routine containing the MBState writers (0x500086a4 / 0x500086e4, reached
 * via the jump table at 0x50008644) STOPS executing around 45-50s, long before
 * the sweep. Both cannot be true. Recording the LAST change decides it:
 *   last ~= first (both early)  -> the injected clicks never landed, and Round
 *                                  44's attribution is WRONG
 *   last late                   -> the button path runs late while the motion
 *                                  path does not, and they are separable
 * Sample index is the axis already used by first_change, so the two compare
 * directly without a new clock. */
static uint64_t ns_clm_mb_last_change = 0;
/* Exposed so adb.cpp can stamp [ADB-BTN] on the SAME axis as MBState's
 * first/last-change. Round 61 needs to know whether the injected clicks land
 * before or after MBState stops changing, and comparing a sample index against
 * an estimated wall-clock position is exactly the kind of inference this
 * investigation keeps getting wrong. */
extern "C" unsigned long long ns_m18_cursor_sample_index(void);
extern "C" unsigned long long ns_m18_cursor_sample_index(void)
{
	return (unsigned long long)ns_clm_samples;
}
static uint64_t ns_clm_mb_unreadable = 0;
static uint64_t ns_clm_crsrvis_n[2] = {0, 0};        /* CrsrVis ($08cc) zero / nonzero */
static int32_t  ns_clm_crsrstate_last = 0;           /* CrsrState ($08d0) hide level */
static int32_t  ns_clm_crsrstate_min = INT32_MAX, ns_clm_crsrstate_max = INT32_MIN;
/* [dev+0x14] -- THE RESET FLAG, and the field Round 43 flagged as never measured
 * (the NS_JIT_WATCH_ADDR 0x10-byte span cap silently dropped it).  Disassembling
 * the CDM's device-walk loop gives it a meaning that makes it the prime suspect:
 *
 *   0x50008a0e  movea.l $4(a2), a4      ; a4 = the cursor record we watch
 *   0x50008a12  tst.b   $14(a4)
 *   0x50008a16  beq.b   $50008a36       ; ZERO -> normal accumulate path
 *   0x50008a18  clr.l   $70(a2)         ; NON-ZERO -> DISCARD the pending
 *   0x50008a1c  clr.l   $74(a2)         ;   per-device deltas outright and
 *   0x50008a20  clr.l   $78(a2)         ;   skip accumulation for this device
 *   0x50008a24  clr.l   $7c(a2)
 *   0x50008a32  bra.w   $50008b0a
 *
 * If this byte is nonzero on every pass, the CDM clears the deltas and never
 * accumulates -- producing EXACTLY the measured ATI signature (accumulators
 * frozen, position frozen, everything downstream correctly idle, buttons fine,
 * since the button path at 0x500086a4 never consults it).  It is cleared again
 * each pass at 0x50008b16, so a report-time spot read is blind to it; it has to
 * be sampled on the Talk cadence like everything else here.
 *
 * NOTE this is a DIFFERENT mechanism from the "self-sustaining resync loop"
 * refuted in Round 43 -- that was the absolute-set path at 0x500089c0.  This one
 * discards deltas rather than re-setting a constant, and nothing measured so far
 * bears on it. */
static uint64_t ns_clm_dev14_n[2] = {0, 0};     /* [dev+0x14] zero / non-zero */
static uint64_t ns_clm_dev14_unreadable = 0;
static uint32_t ns_clm_dev14_cached_rec = 0;    /* cursor record ptr, re-resolved on miss */
/* THE DEPOSIT FIELDS on the CDM device record a2 = [cursor_rec+4].
 *
 * The ROM disassembly puts the button dispatch and the motion accumulation in
 * the SAME pass over the SAME record:
 *
 *   0x50008654  btst.l d3, $1b(a2)   ; button bits  -> the MBState writers
 *   0x50008a36  tst.b  $84(a2)       ; "deltas pending" flag
 *   0x50008a48  move.l $78(a2), -(a7); pending dx
 *   0x50008a5c  move.l $7c(a2), -(a7); pending dy
 *
 * So the driver deposits button state and motion deltas into neighbouring fields
 * of one record, and we have measured that the button half arrives. If $78/$7c/
 * $84 never go nonzero on the ATI arm while they do on the control, the driver
 * deposits buttons but never motion -- the final localisation, and the question
 * becomes which driver write is missing rather than which gate is closed.
 *
 * Counting NONZERO OBSERVATIONS, not changes: these fields are consumed and
 * cleared within the same pass (0x50008a9a clears $78/$7c), so a sampler on the
 * Talk cadence will mostly catch them already drained. Any nonzero at all is the
 * signal; zero across both arms would mean the sampler is too slow to see them
 * and the reading is INCONCLUSIVE, not negative -- which is why the control's
 * count is the positive control and must be read first. */
static uint64_t ns_clm_dep_nonzero78 = 0, ns_clm_dep_nonzero7c = 0;
static uint64_t ns_clm_dep_nonzero84 = 0, ns_clm_dep_samples = 0;
static uint64_t ns_clm_dep_mismatch = 0;   /* node failed the [node+4]==rec identity check */

/* #988 caller-side census.  The native VideoServicesLib path does not install
 * JCrsrTask in either queue: it calls $08ee directly when the serviced display's
 * embedded VBL queue header equals ScrnVBLPtr ($0d10).  We still walk both the
 * system queue and that selected display queue because treating an empty queue
 * as a missing cursor task would repeat #334's legacy-path misdiagnosis.
 *
 * Sampling is bounded to every 100th cursor sample and traversal stops after 16
 * nodes.  A corrupt/cyclic list is reported as malformed, never followed into
 * arbitrary guest memory.  This observer only reads guest-owned state. */
enum { NS_CLM_VBL_TASK_MAX = 24, NS_CLM_VBL_WALK_MAX = 16 };
struct NsClmVblTask {
	uint32_t node, callback;
	uint16_t qtype, count, phase;
	uint64_t present, first_sample, last_sample;
};
struct NsClmVblQueue {
	const char *name;
	uint64_t samples, readable, empty, nonempty, malformed;
	uint32_t header_first, header_last, header_changes;
	uint32_t head_first, head_last, tail_first, tail_last;
	NsClmVblTask tasks[NS_CLM_VBL_TASK_MAX];
	uint32_t task_n, task_dropped;
};
static NsClmVblQueue ns_clm_vbl_system = { "system" };
static NsClmVblQueue ns_clm_vbl_selected = { "selected-display" };

static bool ns_clm_read16(uint32_t ea, uint16_t *out)
{
	const uint32_t word = ns_m18_bootstate_read32(ea & ~3u);
	if (word == 0xffffffffu)
		return false;
	const unsigned shift = 8u * (2u - (ea & 2u));
	*out = (uint16_t)((word >> shift) & 0xffffu);
	return true;
}

static bool ns_clm_vbl_ptr(uint32_t p)
{
	return p >= 0x100u && p < 0x50000000u && (p & 1u) == 0;
}

static void ns_clm_vbl_note_task(NsClmVblQueue *q, uint32_t node,
	uint32_t callback, uint16_t qtype, uint16_t count, uint16_t phase)
{
	for (uint32_t i = 0; i < q->task_n; ++i) {
		NsClmVblTask *t = &q->tasks[i];
		if (t->node == node && t->callback == callback) {
			t->qtype = qtype;
			t->count = count;
			t->phase = phase;
			t->present++;
			t->last_sample = ns_clm_samples;
			return;
		}
	}
	if (q->task_n >= NS_CLM_VBL_TASK_MAX) {
		q->task_dropped++;
		return;
	}
	NsClmVblTask *t = &q->tasks[q->task_n++];
	t->node = node;
	t->callback = callback;
	t->qtype = qtype;
	t->count = count;
	t->phase = phase;
	t->present = 1;
	t->first_sample = t->last_sample = ns_clm_samples;
}

static void ns_clm_vbl_sample_queue(NsClmVblQueue *q, uint32_t header)
{
	q->samples++;
	if (!ns_clm_vbl_ptr(header)) {
		q->malformed++;
		return;
	}
	if (!q->header_first)
		q->header_first = header;
	if (q->header_last && q->header_last != header)
		q->header_changes++;
	q->header_last = header;

	/* QHdr is {qFlags:2,qHead:4,qTail:4}; the pointer fields are deliberately
	 * unaligned.  ns_m18_bootstate_read32 supports those exact guest EAs. */
	const uint32_t head = ns_m18_bootstate_read32(header + 2u);
	const uint32_t tail = ns_m18_bootstate_read32(header + 6u);
	if (head == 0xffffffffu || tail == 0xffffffffu) {
		q->malformed++;
		return;
	}
	q->readable++;
	if (!q->head_first && head) q->head_first = head;
	if (!q->tail_first && tail) q->tail_first = tail;
	q->head_last = head;
	q->tail_last = tail;
	if (!head && !tail) {
		q->empty++;
		return;
	}
	if (!head || !tail || !ns_clm_vbl_ptr(head) || !ns_clm_vbl_ptr(tail)) {
		q->malformed++;
		return;
	}
	q->nonempty++;

	uint32_t node = head;
	uint32_t seen[NS_CLM_VBL_WALK_MAX] = {};
	unsigned nseen = 0;
	while (node && nseen < NS_CLM_VBL_WALK_MAX) {
		if (!ns_clm_vbl_ptr(node)) {
			q->malformed++;
			return;
		}
		for (unsigned i = 0; i < nseen; ++i)
			if (seen[i] == node) {
				q->malformed++;
				return;
			}
		seen[nseen++] = node;
		const uint32_t next = ns_m18_bootstate_read32(node);
		const uint32_t callback = ns_m18_bootstate_read32(node + 6u);
		uint16_t qtype = 0, count = 0, phase = 0;
		if (next == 0xffffffffu || callback == 0xffffffffu ||
		    !ns_clm_read16(node + 4u, &qtype) ||
		    !ns_clm_read16(node + 10u, &count) ||
		    !ns_clm_read16(node + 12u, &phase)) {
			q->malformed++;
			return;
		}
		ns_clm_vbl_note_task(q, node, callback, qtype, count, phase);
		node = next;
	}
	if (node)
		q->malformed++;
}

static void ns_clm_vbl_sample(void)
{
	if (ns_clm_samples != 1 && (ns_clm_samples % 100u) != 0u)
		return;
	ns_clm_vbl_sample_queue(&ns_clm_vbl_system, 0x0160u);
	const uint32_t selected = ns_m18_bootstate_read32(0x0d10u);
	ns_clm_vbl_sample_queue(&ns_clm_vbl_selected, selected);
}

static void ns_clm_vbl_report_queue(const NsClmVblQueue *q)
{
	fprintf(stderr,
	        "[CURSOR-VBL] %s samples=%llu readable=%llu empty=%llu nonempty=%llu "
	        "malformed=%llu header=%08x->%08x changes=%u "
	        "head=%08x->%08x tail=%08x->%08x tasks=%u dropped=%u\n",
	        q->name, (unsigned long long)q->samples,
	        (unsigned long long)q->readable, (unsigned long long)q->empty,
	        (unsigned long long)q->nonempty, (unsigned long long)q->malformed,
	        q->header_first, q->header_last, q->header_changes,
	        q->head_first, q->head_last, q->tail_first, q->tail_last,
	        q->task_n, q->task_dropped);
	for (uint32_t i = 0; i < q->task_n; ++i) {
		const NsClmVblTask *t = &q->tasks[i];
		fprintf(stderr,
		        "[CURSOR-VBL] %s task node=%08x callback=%08x qtype=%04x "
		        "count=%u phase=%u present=%llu first@%llu last@%llu\n",
		        q->name, t->node, t->callback, t->qtype,
		        (unsigned)t->count, (unsigned)t->phase,
		        (unsigned long long)t->present,
		        (unsigned long long)t->first_sample,
		        (unsigned long long)t->last_sample);
	}
}

void ns_m18_cursor_lowmem_sample(void)
{
	if (!ns_cursor_lowmem_trace)
		return;
	const uint32_t mtemp = ns_m18_bootstate_read32(0x0828u);
	const uint32_t raw   = ns_m18_bootstate_read32(0x082cu);
	if (mtemp == 0xffffffffu || raw == 0xffffffffu) {
		/* Not a measured zero: the view is unreadable here. Count it so the
		 * summary can never present "frozen" when it simply could not see. */
		ns_clm_unreadable++;
		return;
	}
	const int32_t mt_y = (int32_t)(int16_t)(mtemp >> 16), mt_x = (int32_t)(int16_t)(mtemp & 0xffffu);
	const int32_t rm_y = (int32_t)(int16_t)(raw >> 16),   rm_x = (int32_t)(int16_t)(raw & 0xffffu);

	/* RANGE GUARD. The 0xffffffff sentinel is NOT the only way this read fails:
	 * later in a run the view can return plausible-looking junk (measured: MTemp
	 * y=31784, CrsrPin=ded187a0). Aggregating that junk into min/max fabricated a
	 * "BOTH MOVED -- the cursor layer is live" verdict from a run whose every
	 * printed sample read (15,15). An instrument that turns noise into a
	 * conclusion is worse than one that reports nothing, so anything outside a
	 * generous screen-coordinate window is counted as unreadable, never as data. */
	static const int32_t CLM_LO = -64, CLM_HI = 4095;
	if (mt_x < CLM_LO || mt_x > CLM_HI || mt_y < CLM_LO || mt_y > CLM_HI ||
	    rm_x < CLM_LO || rm_x > CLM_HI || rm_y < CLM_LO || rm_y > CLM_HI) {
		ns_clm_unreadable++;
		return;
	}
	ns_clm_samples++;
	ns_clm_vbl_sample();
	if (mt_x < ns_clm_mt_x_min) ns_clm_mt_x_min = mt_x;
	if (mt_x > ns_clm_mt_x_max) ns_clm_mt_x_max = mt_x;
	if (mt_y < ns_clm_mt_y_min) ns_clm_mt_y_min = mt_y;
	if (mt_y > ns_clm_mt_y_max) ns_clm_mt_y_max = mt_y;
	if (rm_x < ns_clm_rm_x_min) ns_clm_rm_x_min = rm_x;
	if (rm_x > ns_clm_rm_x_max) ns_clm_rm_x_max = rm_x;
	if (rm_y < ns_clm_rm_y_min) ns_clm_rm_y_min = rm_y;
	if (rm_y > ns_clm_rm_y_max) ns_clm_rm_y_max = rm_y;

	/* MBState ($0172): byte 2 of the longword at $0170, same extraction shape as
	 * CrsrBusy/CrsrNew out of $08cc.  0xff is not a legal MBState value, so an
	 * unreadable view is counted rather than folded in as data. */
	{
		const uint32_t mb_word = ns_m18_bootstate_read32(0x0170u);
		if (mb_word == 0xffffffffu) {
			ns_clm_mb_unreadable++;
		} else {
			const uint32_t mb = (mb_word >> 8) & 0xffu;
			const uint32_t mb_idx = mb ? 1u : 0u;   /* 0 = DOWN, 1 = UP */
			ns_clm_mb_n[mb_idx]++;
			if (ns_clm_mb_last != 0xffffffffu && mb_idx != ns_clm_mb_last) {
				ns_clm_mb_changes++;
				if (!ns_clm_mb_first_change)
					ns_clm_mb_first_change = ns_clm_samples;
				ns_clm_mb_last_change = ns_clm_samples;
			}
			ns_clm_mb_last = mb_idx;
		}
	}

	/* #681 INTERVENTION, research only, default OFF (NS_M18_CURSOR_PIN_FIX=1).
	 *
	 * A competing hypothesis (PR #821, Round 50) holds that the ATI arm leaves
	 * CrsrPin ($834 top/left, $838 bottom/right) degenerate, and that the ROM
	 * therefore clamps every integrated position into a tiny box, freezing the
	 * cursor at (15,15). CrsrPin being degenerate on ATI is CHEAP TO CHECK and is
	 * worth checking; whether it CAUSES the freeze is a separate question that
	 * argument cannot settle. So poke it and look.
	 *
	 * This writes the pin rect ONCE, from the run's own CrsrPin-bottom/right being
	 * degenerate, to the screen bounds the CDM device already reports. If the
	 * clamp is the cause, the cursor unfreezes; the working control arm is the
	 * positive control for "correct CrsrPin + moving cursor".
	 *
	 * ⚠ This is an INTERVENTION, not a fix: it writes guest state from the host
	 * on a cadence the guest does not expect. It exists to answer one question and
	 * must not become a product path -- a real fix belongs wherever the ATI display
	 * setup fails to publish screen bounds. Poke-ledger discipline applies. */
	{
		static int pin_fix = -1;
		if (pin_fix < 0) {
			const char *e = getenv("NS_M18_CURSOR_PIN_FIX");
			pin_fix = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		}
		static bool pin_done = false;
		if (pin_fix == 1 && !pin_done) {
			const uint32_t br = ns_m18_bootstate_read32(0x0838u);
			/* Only act on a genuinely degenerate rect, and only once we have real
			 * bounds to write -- otherwise this would "fix" a healthy arm and make
			 * the comparison meaningless. */
			if (br == 0 && ns_clm_samples > 2000) {
				uint32_t w = 0, h = 0;
				const uint32_t em = ns_m18_bootstate_read32(0x02b6u);
				const uint32_t g = (em && em < 0x20000000u)
				                 ? ns_m18_bootstate_read32(em + 0x1e0u) : 0;
				const uint32_t cr = (g && g < 0x20000000u)
				                  ? ns_m18_bootstate_read32(g + 4u) : 0;
				const uint32_t hd = (cr && cr < 0x20000000u)
				                  ? ns_m18_bootstate_read32(cr + 4u) : 0;
				const uint32_t d0 = (hd && hd < 0x20000000u)
				                  ? ns_m18_bootstate_read32(hd + 8u) : 0;
				/* Same chain [CURSOR-RECT] walks for its bounds= column:
				 * dev -> [dev+0x38] -> [that] = GDevice, rect at +0x22/+0x26.
				 * (A first cut read d0+0x14 -- a guessed offset. Use the one
				 * already proven to print correct bounds on both arms.) */
				if (d0 && d0 < 0x20000000u) {
					const uint32_t pp = ns_m18_bootstate_read32(d0 + 0x38u);
					const uint32_t gd = (pp && pp < 0x20000000u)
					                  ? ns_m18_bootstate_read32(pp) : 0;
					if (gd && gd < 0x20000000u) {
						const uint32_t rbr = ns_m18_bootstate_read32(gd + 0x26u);
						h = (uint32_t)(int32_t)(int16_t)(rbr >> 16);
						w = (uint32_t)(int32_t)(int16_t)(rbr & 0xffffu);
					}
				}
				if (w > 64 && h > 64 && w < 4096 && h < 4096) {
					pin_done = true;
					const bool ok1 = ns_m18_bootstate_write32(0x0834u, 0);
					const bool ok2 = ns_m18_bootstate_write32(0x0838u, (h << 16) | w);
					fprintf(stderr, "[CURSOR-PIN-FIX] CrsrPin was (0,0,0,0); wrote "
					        "(0,0,%u,%u) at sample %llu  write=%s/%s  readback "
					        "tl=%08x br=%08x\n", h, w,
					        (unsigned long long)ns_clm_samples,
					        ok1 ? "ok" : "FAILED", ok2 ? "ok" : "FAILED",
					        ns_m18_bootstate_read32(0x0834u),
					        ns_m18_bootstate_read32(0x0838u));
					fflush(stderr);
				}
			}
		}
	}

	/* [dev+0x14] on the Talk cadence. Resolve [[[$2b6]+0x1e0]+4] (the same chain
	 * the ROM's own button path walks at 0x500086a8) and cache it; re-resolve
	 * whenever the cached pointer stops reading sanely rather than silently
	 * accumulating counts against a stale record. */
	{
		uint32_t rec = ns_clm_dev14_cached_rec;
		if (!rec) {
			const uint32_t em = ns_m18_bootstate_read32(0x02b6u);
			if (em && em < 0x20000000u) {
				const uint32_t g = ns_m18_bootstate_read32(em + 0x1e0u);
				if (g && g < 0x20000000u) {
					const uint32_t r = ns_m18_bootstate_read32(g + 4u);
					if (r && r < 0x20000000u)
						rec = ns_clm_dev14_cached_rec = r;
				}
			}
		}
		if (!rec) {
			ns_clm_dev14_unreadable++;
		} else {
			const uint32_t w = ns_m18_bootstate_read32((rec + 0x14u) & ~3u);
			if (w == 0xffffffffu) {
				ns_clm_dev14_unreadable++;
				ns_clm_dev14_cached_rec = 0;    /* force re-resolve next sample */
			} else {
				const unsigned sh = 8u * (3u - ((rec + 0x14u) & 3u));
				ns_clm_dev14_n[((w >> sh) & 0xffu) ? 1u : 0u]++;
			}
		}
		/* The deposit fields, on the CDM device node.
		 *
		 * LOCATED, not guessed. Two wrong addresses preceded this: [cursor_rec+4]
		 * (read "$84 nonzero" on 100%% of samples on BOTH arms -- not how a flag
		 * cleared every pass behaves) and [head+8] (rejected by the identity check
		 * on every sample). Rather than try a third offset, [CURSOR-MAP] scanned
		 * for an address satisfying the ROM's own invariant and found exactly one:
		 *
		 *   [CURSOR-MAP] candidate a2=100c31b0 (head-144) next=[a2]=00000000
		 *
		 * which is [[$2b6]+0x1e0] -- the head of the chain we already walk, and the
		 * same record the staging gate byte sits in at +0x10. So the ROM's
		 * `movea.l $4(a2),a4` is literally cursor_rec = [[[$2b6]+0x1e0]+4], and the
		 * deposit fields are at +0x70/+0x74/+0x78/+0x7c/+0x80/+0x84 of it.
		 *
		 * The identity assertion stays: it is what caught the second wrong address,
		 * and it costs one read. */
		if (rec) {
			uint32_t a2 = 0;
			{
				const uint32_t em = ns_m18_bootstate_read32(0x02b6u);
				const uint32_t g = (em && em < 0x20000000u)
				                 ? ns_m18_bootstate_read32(em + 0x1e0u) : 0;
				if (g && g < 0x20000000u &&
				    ns_m18_bootstate_read32(g + 4u) == rec)
					a2 = g;
				else
					ns_clm_dep_mismatch++;
			}
			if (a2 && a2 < 0x20000000u) {
				const uint32_t d78 = ns_m18_bootstate_read32(a2 + 0x78u);
				const uint32_t d7c = ns_m18_bootstate_read32(a2 + 0x7cu);
				const uint32_t w84 = ns_m18_bootstate_read32((a2 + 0x84u) & ~3u);
				if (d78 != 0xffffffffu && d7c != 0xffffffffu && w84 != 0xffffffffu) {
					const unsigned sh84 = 8u * (3u - ((a2 + 0x84u) & 3u));
					ns_clm_dep_samples++;
					if (d78) ns_clm_dep_nonzero78++;
					if (d7c) ns_clm_dep_nonzero7c++;
					if ((w84 >> sh84) & 0xffu) ns_clm_dep_nonzero84++;
				}
			}
		}
	}

	/* #681 Round 81, Fable's decision table for the PARKED hardware cursor.
	 * We already fetch the word at $08cc for CrsrNew/CrsrCouple/CrsrBusy; its TOP
	 * byte is CrsrVis ($08cc) and it cost nothing to extract. CrsrState ($08d0) is
	 * the hide LEVEL: 0 = should be visible, negative = something called
	 * HideCursor/ShieldCursor and did not balance it.
	 *
	 *   CrsrState < 0 (or CrsrVis == 0) while positions park -> QuickDraw is
	 *       ORDERING the hide; the ATI driver is innocent and the bug is an
	 *       unbalanced hide upstream.
	 *   CrsrState == 0 while positions park -> the driver is parking for its own
	 *       reason, and the setup/enable path is the place to look. */
	{
		const uint32_t st_word = ns_m18_bootstate_read32(0x08d0u);
		if (st_word != 0xffffffffu) {
			const int32_t crsr_state = (int32_t)(int16_t)(st_word >> 16);
			ns_clm_crsrstate_last = crsr_state;
			if (crsr_state < ns_clm_crsrstate_min) ns_clm_crsrstate_min = crsr_state;
			if (crsr_state > ns_clm_crsrstate_max) ns_clm_crsrstate_max = crsr_state;
		}
	}

	const uint32_t cn_word = ns_m18_bootstate_read32(0x08ccu);
	if (cn_word != 0xffffffffu) {
		const uint32_t vis = (cn_word >> 24) & 0xffu;   /* CrsrVis at $08cc */
		ns_clm_crsrvis_n[vis ? 1u : 0u]++;
	}
	if (cn_word != 0xffffffffu) {
		const uint32_t cn_bit = (cn_word >> 8) & 0x01u;         /* CrsrNew is the byte at $8ce */
		ns_clm_crsrnew_seen |= 1u << cn_bit;
		ns_clm_crsrnew_n[cn_bit]++;
		if (cn_bit != ns_clm_crsrnew_last) {
			ns_clm_crsrnew_last = cn_bit;
			ns_clm_crsrnew_last_change = ns_clm_samples;
		}
		/* CrsrCouple ($8cf) is the low byte of the same word, and was being
		 * fetched and thrown away every sample. Mac OS DECOUPLES the cursor from
		 * the mouse around display reconfiguration; the ATI NDRV performs a real
		 * mid-boot mode switch (see the two [ATI-MODE] lines). If the recouple
		 * never runs, motion is discarded at the FIRST branch after packet parse
		 * -- which fits a cursor stuck at the boot constant while buttons, which
		 * ride the same Talk reply, keep working. */
		/* CrsrBusy ($8cd) -- THE GATE ON THE STAGING CALL, and it has been inside
		 * this very word since Round 37 while only CrsrNew/CrsrCouple were read
		 * out of it. Disassembled caller at ROM 0x500920a6:
		 *
		 *   tst.b $8cd.w        ; CrsrBusy
		 *   bne.w $50092196     ; NON-ZERO -> skip the staging jsr entirely
		 *
		 * so a stuck-nonzero CrsrBusy means the stager is never called, MTemp
		 * keeps its boot value, and buttons (a different path) still work --
		 * exactly the measured shape. Reported with counts + last + last-change
		 * because a whole-run bitmask cannot answer a steady-state question. */
		const uint32_t cb_byte = (cn_word >> 16) & 0xffu;
		ns_clm_busy_n[cb_byte ? 1 : 0]++;
		if ((cb_byte != 0) != (ns_clm_busy_last == 1u)) {
			ns_clm_busy_last = cb_byte ? 1u : 0u;
			ns_clm_busy_last_change = ns_clm_samples;
		}
		ns_clm_busy_raw = cb_byte;

		const uint32_t cc_bit = (cn_word >> 0) & 0x01u;
		ns_clm_couple_seen |= 1u << cc_bit;
		ns_clm_couple_n[cc_bit]++;
		if (cc_bit != ns_clm_couple_last) {
			ns_clm_couple_last = cc_bit;
			ns_clm_couple_last_change = ns_clm_samples;
		}
	}

	/* ⚠ VIEW. ns_m18_bootstate_read32 forces the EMU page for ea < 0x3000
	 * (ppc-cpu.cpp ns_m18_guest_host_addr), and that page is PRIVATE backing, not
	 * an alias of plain NATMEM. So every reading above is "as the 68k world sees
	 * it". A NATIVE-PPC writer stores through plain NATMEM and is invisible there
	 * -- the I2 trap already documented at the ns_m18_emu_write16 comment, in this
	 * same global. The ATI path introduces the only substantial native-PPC driver
	 * in the system, so "MTemp frozen" must be qualified by WHICH VIEW until this
	 * second read says otherwise. Reading both is the whole point. */
	/* CrsrPin in BOTH views (#681, PR #821 Round 50 response). The competing
	 * hypothesis is that CrsrPin ($834/$838) stays degenerate on ATI and clamps
	 * the cursor. The dual-page read below shows it tracking the mode change
	 * (0 -> 01e00280 -> 02580320), which a stale view could not do -- but this
	 * investigation has been burned by view artifacts before, so read the PLAIN
	 * NATMEM view too and let the two be compared rather than asserted equal. */
	{
		static uint32_t last_plain_br = 0xdeadbeefu;
		const uint32_t plain_pin_br = ReadMacInt32(0x0838u);
		const uint32_t emu_pin_br = ns_m18_bootstate_read32(0x0838u);
		if (plain_pin_br != last_plain_br) {
			last_plain_br = plain_pin_br;
			fprintf(stderr, "[CURSOR-PIN-VIEW] CrsrPin br: plain=%08x emu=%08x -> %s\n",
			        plain_pin_br, emu_pin_br,
			        plain_pin_br == emu_pin_br ? "AGREE" : "**DISAGREE**");
			fflush(stderr);
		}
	}
	const uint32_t plain_mtemp = ReadMacInt32(0x0828u);
	const int32_t pm_y = (int32_t)(int16_t)(plain_mtemp >> 16);
	const int32_t pm_x = (int32_t)(int16_t)(plain_mtemp & 0xffffu);
	if (pm_x >= CLM_LO && pm_x <= CLM_HI && pm_y >= CLM_LO && pm_y <= CLM_HI) {
		if (pm_x < ns_clm_pm_x_min) ns_clm_pm_x_min = pm_x;
		if (pm_x > ns_clm_pm_x_max) ns_clm_pm_x_max = pm_x;
		if (pm_y < ns_clm_pm_y_min) ns_clm_pm_y_min = pm_y;
		if (pm_y > ns_clm_pm_y_max) ns_clm_pm_y_max = pm_y;
	} else {
		ns_clm_pm_invalid++;
	}

	/* CrsrPin is a full Rect: top,left at $834 and bottom,right at $838. Reading
	 * only the first word was useless -- top/left is (0,0) on a healthy screen AND
	 * on a degenerate one, so the half that discriminates is the SECOND word. */
	const uint32_t pin = ns_m18_bootstate_read32(0x0834u);      /* CrsrPin top/left */
	const uint32_t pin_br = ns_m18_bootstate_read32(0x0838u);   /* CrsrPin bottom/right */
	if (pin_br != 0xffffffffu) {
		const int32_t pin_b = (int32_t)(int16_t)(pin_br >> 16);
		const int32_t pin_r = (int32_t)(int16_t)(pin_br & 0xffffu);
		if (ns_clm_pin_br_first == 0xffffffffu) {
			ns_clm_pin_br_first = pin_br;
			fprintf(stderr, "[CURSOR-LM] CrsrPin rect first seen: bottom=%d right=%d "
			        "(a degenerate or origin-sized rect clamps every cursor move)\n",
			        pin_b, pin_r);
		}
		ns_clm_pin_br_last = pin_br;
	}
	if (pin != 0xffffffffu) {
		if (ns_clm_pin_first == 0xffffffffu) ns_clm_pin_first = pin;
		ns_clm_pin_last = pin;
	}

	/* Rate-limited trace so a 300s run yields a readable trail, not 30k lines. */
	if ((ns_clm_samples % 100u) == 0u && ns_clm_prints < 200u) {
		ns_clm_prints++;
		fprintf(stderr, "[CURSOR-LM] n=%llu MTemp=(%d,%d) RawMouse=(%d,%d) CrsrNew=%u "
		        "CrsrPin=%08x\n",
		        (unsigned long long)ns_clm_samples, mt_x, mt_y, rm_x, rm_y,
		        cn_word == 0xffffffffu ? 0xffffu : (unsigned)((cn_word >> 8) & 0x01u),
		        pin);
	}

	/* Emit the summary INLINE on a slow cadence as well as at exit.
	 *
	 * WHY: the [DUMP-DONE] atexit hook _exit(0)s to skip SDL_Quit (see its comment
	 * near the NW-PROG registration), so any handler registered before it in LIFO
	 * order never runs. This probe's first run lost its entire summary that way --
	 * the verdict survived only because the per-sample lines print inline. A
	 * diagnostic whose conclusion depends on reaching a specific exit path is a
	 * diagnostic that reports nothing on exactly the runs worth reading. */
	if ((ns_clm_samples % 5000u) == 0u)
		ns_m18_cursor_lowmem_report();
}

/* Read the CLAMP RECT the ROM's cursor-staging routine actually uses (#681).
 *
 * Disassembled from the decompressed ROM at 0x50091160 / 0x500921ba. The staging
 * store at 0x50092232/0x50092238 (RawMouse/MTemp) is UNCONDITIONAL; the only
 * branch decides whether the point is clamped first:
 *
 *   jsr 0x50091160        "which GDevice contains this point?"
 *   bne -> store UNCLAMPED          (a device was found)
 *   lea $10(a2),a4 ; clamp ; store  (none found -> clamp into a2+0x10)
 *
 * and 0x50091160 CACHES the matched device's rect into that very a2+0x10 on
 * success. So a2+0x10 is "the last screen the cursor was on", and a failed walk
 * clamps into whatever it last held. The clamp emits bound-1, so a cursor pinned
 * at 15 means a bound of 16 -- a 16x16 rect.
 *
 * The chain is pure low-memory pointer-following, identical to the ROM's:
 *   a0 = [$2b6]        (ExpandMem)
 *   a3 = [a0+0x1e0]
 *   a0 = [a3+4]
 *   a2 = [a0+4]        -> rect at a2+0x10, device-list head at [a2+8]
 *
 * Reports the rect and the device count. This is a READ of the same cells the
 * ROM branches on -- not a theory about them. */
static void ns_m18_cursor_clamp_rect_report(void)
{
	const uint32_t expandmem = ns_m18_bootstate_read32(0x02b6u);
	if (expandmem == 0xffffffffu || expandmem == 0 || expandmem >= 0x20000000u) {
		fprintf(stderr, "[CURSOR-RECT] ExpandMem [$2b6]=%08x unreadable -- no conclusion\n",
		        expandmem);
		return;
	}
	const uint32_t a3 = ns_m18_bootstate_read32(expandmem + 0x1e0u);
	if (a3 == 0xffffffffu || a3 == 0 || a3 >= 0x20000000u) {
		fprintf(stderr, "[CURSOR-RECT] [ExpandMem+0x1e0]=%08x unreadable -- no conclusion\n", a3);
		return;
	}
	/* THE GATE (ROM 0x500921b0):
	 *     moveq #2,d0 ; and.b $10(a3),d0 ; beq.w $5009230a
	 * where a3 = [[$2b6]+0x1e0] -- the same cell this function already walks.
	 * 0x5009230a is a bare movem/unlk/rtd, so with bit 1 CLEAR the staging
	 * routine is entered, stores nothing, never calls the device lookup, and
	 * returns. That is indistinguishable from "never called" by MTemp and the
	 * lookup cache alone -- which is exactly why this byte has to be read
	 * rather than inferred. */
	/* THE TICK SOURCE (#681 Round 48/49). JCrsrTask ($08EE) is the low-memory
	 * vector the vertical-retrace path calls; Round 48 identified its target as
	 * 0x50008992 from the ROM (prologue reads and clears CrsrNew $8ce) and from
	 * two denominators that rule out motion- and Talk-driven invocation. Read the
	 * vector so the identification is a measurement rather than an inference --
	 * if it does not point where the disassembly says, every rate argument built
	 * on it is void.
	 *
	 * #988: Round 48 disassembled ONE ROM (v02.27, the 9.0.1 ROM that the
	 * newworld-e2e/heavy-finder profiles boot). The cursor routines are compiled
	 * byte-for-byte identically in the v02.13 and v02.21 ROMs but the linker
	 * places the whole block at a different base, so a bare equality test against
	 * 0x50008992 printed "void" on 9.0.4 and 9.1 BY CONSTRUCTION -- an instrument
	 * that reported a failure it never measured. The per-family targets below
	 * were derived by offline disassembly (rom-inspect --dump + capstone m68k)
	 * and independently confirmed against this very probe's readings on live
	 * boots of all three arms. A target outside ROM entirely (a System-file patch
	 * relocating the task into RAM) stays a genuine void -- that is the case this
	 * check exists to catch, and it is NOT what the older arms were hitting. */
	{
		static const struct { uint32_t target; const char *family; } k_jcrsr[] = {
			{ 0x50008992u, "v02.27" },   /* 9.0.1 ROM (boots the 9.2.1 System) */
			{ 0x5000fc82u, "v02.13" },   /* 9.0.4 */
			{ 0x50009602u, "v02.21" },   /* 9.1   */
		};
		static uint32_t last_jcrsr = 0xdeadbeefu;
		const uint32_t jcrsr = ns_m18_bootstate_read32(0x08eeu);
		if (jcrsr != last_jcrsr) {
			const char *family = NULL;
			for (size_t i = 0; i < sizeof(k_jcrsr) / sizeof(k_jcrsr[0]); i++)
				if (jcrsr == k_jcrsr[i].target) { family = k_jcrsr[i].family; break; }
			last_jcrsr = jcrsr;
			if (family)
				fprintf(stderr, "[CURSOR-TICK] JCrsrTask [$08ee]=%08x == the %s "
				        "relocation of the routine Round 48 disassembled (CONFIRMED)\n",
				        jcrsr, family);
			else
				fprintf(stderr, "[CURSOR-TICK] JCrsrTask [$08ee]=%08x -- matches no known "
				        "per-family target; %s\n", jcrsr,
				        (jcrsr >> 24) == 0x50u
				          ? "in ROM but UNRECOGNISED (new ROM family? add it)"
				          : "OUTSIDE ROM -- task relocated into RAM, rate arguments are void");
			fflush(stderr);
		}
	}
	const uint32_t gate_word = ns_m18_bootstate_read32((a3 + 0x10u) & ~3u);
	if (gate_word != 0xffffffffu) {
		const unsigned shift = 8u * (3u - ((a3 + 0x10u) & 3u));
		const unsigned gate_byte = (gate_word >> shift) & 0xffu;
		fprintf(stderr, "[CURSOR-GATE] [%08x+0x10]=%02x bit1=%u -> staging %s\n",
		        a3, gate_byte, (gate_byte >> 1) & 1u,
		        (gate_byte & 2u) ? "RUNS" : "EARLY-OUTS (ROM 0x500921b6 taken)");
	} else {
		fprintf(stderr, "[CURSOR-GATE] [%08x+0x10] unreadable -- no conclusion\n", a3);
	}

	const uint32_t a0 = ns_m18_bootstate_read32(a3 + 4u);
	if (a0 == 0xffffffffu || a0 == 0 || a0 >= 0x20000000u) {
		fprintf(stderr, "[CURSOR-RECT] [+4]=%08x unreadable -- no conclusion\n", a0);
		return;
	}
	/* THE CALLER'S OWN EARLY-OUT (ROM 0x50092060, the routine that calls the
	 * stager). a0 here IS its a4 = [a3+4], the CursorDevice record:
	 *
	 *   move.l $10(a4),-$14(a6)   ; device position
	 *   move.l $830.w,-$18(a6)    ; MouseLoc
	 *   cmp.w / bne / cmp.w / beq $50092196    ; EQUAL -> return, stage nothing
	 *
	 * So a device position that never changes means the stager is never called,
	 * with CrsrBusy, CrsrCouple and the stager's own gate all perfectly healthy
	 * -- which is the state measured on the ATI arm. Read both operands. */
	const uint32_t devpos = ns_m18_bootstate_read32(a0 + 0x10u);
	const uint32_t mouseloc = ns_m18_bootstate_read32(0x0830u);
	/* ⚠ DO NOT report "EQUAL -> stager never called" from a spot read. Both arms
	 * read EQUAL at EVERY sample, including the arm whose cursor tracks: this
	 * probe samples on the ADB Talk cadence and always catches the settled state,
	 * never the transient in which the two differ. The discriminator is whether
	 * the device position MOVES over the run, so accumulate a range -- the same
	 * correction CrsrPin and CrsrCouple each needed. */
	{
		const int32_t dy = (int32_t)(int16_t)(devpos >> 16);
		const int32_t dx = (int32_t)(int16_t)(devpos & 0xffffu);
		if (dx >= -64 && dx <= 4095 && dy >= -64 && dy <= 4095) {
			if (dx < ns_clm_dev_x_min) ns_clm_dev_x_min = dx;
			if (dx > ns_clm_dev_x_max) ns_clm_dev_x_max = dx;
			if (dy < ns_clm_dev_y_min) ns_clm_dev_y_min = dy;
			if (dy > ns_clm_dev_y_max) ns_clm_dev_y_max = dy;
		}
		const bool dev_moved = (ns_clm_dev_x_max - ns_clm_dev_x_min) > 64 ||
		                       (ns_clm_dev_y_max - ns_clm_dev_y_min) > 64;
		fprintf(stderr, "[CURSOR-DEV] device@%08x pos[+0x10]=(%d,%d) MouseLoc[$830]=(%d,%d) | "
		        "device pos over run x=[%d..%d] y=[%d..%d] %s\n",
		        a0, dy, dx,
		        (int)(int16_t)(mouseloc >> 16), (int)(int16_t)(mouseloc & 0xffffu),
		        ns_clm_dev_x_min, ns_clm_dev_x_max, ns_clm_dev_y_min, ns_clm_dev_y_max,
		        dev_moved ? "MOVED -- the CursorDevice record is being driven"
		                  : "FROZEN -- nothing ever updates the CursorDevice record");
	}

	const uint32_t a2 = ns_m18_bootstate_read32(a0 + 4u);
	if (a2 == 0xffffffffu || a2 == 0 || a2 >= 0x20000000u) {
		fprintf(stderr, "[CURSOR-RECT] [+4+4]=%08x unreadable -- no conclusion\n", a2);
		return;
	}
	const uint32_t tl = ns_m18_bootstate_read32(a2 + 0x10u);   /* top,left */
	const uint32_t br = ns_m18_bootstate_read32(a2 + 0x14u);   /* bottom,right */
	const int32_t top = (int32_t)(int16_t)(tl >> 16), left = (int32_t)(int16_t)(tl & 0xffffu);
	const int32_t bot = (int32_t)(int16_t)(br >> 16), right = (int32_t)(int16_t)(br & 0xffffu);

	/* Walk the device list the ROM walks, so "no device" and "a device with the
	 * wrong rect" are distinguishable rather than both reading as silence. */
	unsigned ndev = 0;
	uint32_t dev = ns_m18_bootstate_read32(a2 + 8u);
	uint32_t dev0_tl = 0, dev0_br = 0;
	bool dev0_valid = false;
	while (dev && dev != 0xffffffffu && dev < 0x20000000u && ndev < 8) {
		const uint32_t p = ns_m18_bootstate_read32(dev + 0x38u);
		uint32_t gd = (p && p != 0xffffffffu && p < 0x20000000u)
		            ? ns_m18_bootstate_read32(p) : 0;
		if (gd && gd != 0xffffffffu && gd < 0x20000000u) {
			const uint32_t rtl = ns_m18_bootstate_read32(gd + 0x22u);
			const uint32_t rbr = ns_m18_bootstate_read32(gd + 0x26u);
			if (ndev == 0) { dev0_tl = rtl; dev0_br = rbr; dev0_valid = true; }
			fprintf(stderr, "[CURSOR-RECT]   device[%u]=%08x bounds=(%d,%d,%d,%d)\n",
			        ndev, dev,
			        (int)(int16_t)(rtl >> 16), (int)(int16_t)(rtl & 0xffffu),
			        (int)(int16_t)(rbr >> 16), (int)(int16_t)(rbr & 0xffffu));
		} else {
			fprintf(stderr, "[CURSOR-RECT]   device[%u]=%08x bounds UNREADABLE "
			        "([+0x38]=%08x -> %08x)\n", ndev, dev, p, gd);
		}
		ndev++;
		dev = ns_m18_bootstate_read32(dev);
	}

	/* #988 INTERVENTION, research only, default OFF (NS_M18_CURSOR_RECT_FIX=1).
	 *
	 * MEASURED (2026-08-14): this rect is degenerate (0,0,0,0) on both frozen
	 * arms (9.0.4/v02.13 and 9.1/v02.21) and correct (0,0,480,640) on the
	 * working 9.2.1 control, while device[0] reports correct bounds on all
	 * three. It is the only field that tracks the freeze across all arms.
	 *
	 * Per the ROM reading above, a2+0x10 is a CACHE that 0x50091160 fills on a
	 * successful "which GDevice contains this point?" match, and a failed match
	 * clamps into whatever it last held. So a degenerate rect is evidence that
	 * the match never succeeded -- this poke tests whether that clamp is what
	 * pins the cursor, and CANNOT be the fix. If the pointer unfreezes, the real
	 * defect is upstream in whatever makes the containment match fail; if it
	 * does not, the rect is another symptom below the quiet point.
	 *
	 * Writes once, only when genuinely degenerate, only from the device's own
	 * already-correct bounds. It must never "fix" a healthy arm, or the
	 * comparison against the 9.2.1 control becomes meaningless.
	 *
	 * WARNING: this writes guest state from the host on a cadence the guest does
	 * not expect. Poke-ledger discipline applies -- it answers one question and
	 * must not become a product path. */
	{
		static int rect_fix = -1;
		if (rect_fix < 0) {
			const char *e = getenv("NS_M18_CURSOR_RECT_FIX");
			rect_fix = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		}
		/* MEASURED: a one-shot poke is not enough. The record address itself
		 * moves during a run (poked @100aa010, a later report resolved
		 * @101757a0 degenerate again), so a single write fixes an instance the
		 * guest then replaces. Re-assert on every report instead, so the
		 * invariant "this rect is never degenerate" actually holds for the
		 * duration -- otherwise a negative result cannot be distinguished from
		 * a poke that was simply discarded. */
		static unsigned rect_pokes = 0;
		if (rect_fix == 1 && dev0_valid && bot == 0 && right == 0) {
			const int32_t dh = (int32_t)(int16_t)(dev0_br >> 16);
			const int32_t dw = (int32_t)(int16_t)(dev0_br & 0xffffu);
			if (dw > 64 && dh > 64 && dw < 4096 && dh < 4096) {
				const bool ok1 = ns_m18_bootstate_write32(a2 + 0x10u, dev0_tl);
				const bool ok2 = ns_m18_bootstate_write32(a2 + 0x14u, dev0_br);
				const uint32_t rb1 = ns_m18_bootstate_read32(a2 + 0x10u);
				const uint32_t rb2 = ns_m18_bootstate_read32(a2 + 0x14u);
				const bool landed = (rb1 == dev0_tl && rb2 == dev0_br);
				rect_pokes++;
				if (rect_pokes <= 3 || (rect_pokes % 50) == 0)
					fprintf(stderr,
					        "[CURSOR-RECT-FIX] DIAGNOSTIC POKE #%u: wrote clamp "
					        "rect @%08x+0x10 <- (%d,%d,%d,%d) from device[0] "
					        "bounds (ok=%d/%d readback=%08x/%08x %s)\n",
					        rect_pokes, a2, (int)(int16_t)(dev0_tl >> 16),
					        (int)(int16_t)(dev0_tl & 0xffffu), dh, dw,
					        (int)ok1, (int)ok2, rb1, rb2,
					        landed ? "LANDED" : "**DID NOT LAND**");
			}
		}
	}
	fprintf(stderr, "[CURSOR-RECT] clamp rect @%08x+0x10 = (top=%d left=%d bottom=%d right=%d)"
	        "  -> clamps to (%d,%d); devices=%u%s\n",
	        a2, top, left, bot, right, right - 1, bot - 1, ndev,
	        (bot == 16 && right == 16)
	          ? "  ** 16x16 -- THIS is the 15,15 pin **" : "");
}

/* #840 cross-check: WindowList ($09D6) through BOTH memory views.
 *
 * disk_repair.cpp walks the window list from ReadMacInt32(0x09D6) -- a PLAIN
 * NATMEM read. But 0x09D6 < 0x3000, and this branch established (Round 36) that
 * low memory below 0x3000 is served to the 68k world from a PRIVATE EMU page
 * that is NOT an alias of plain NATMEM. If the two disagree, the repair
 * detector is walking a stale window chain -- which is what its own
 * NS_REPAIR_DEBUG output shows (fw=00000000, fw=ffffffff, and a front window
 * whose windowKind != 2 while a dialog is plainly on screen).
 *
 * Printed as a comparison, not a claim: equal values refute the theory. */
static void ns_m18_windowlist_view_report(void)
{
	const uint32_t plain = ReadMacInt32(0x09d6u);
	const uint32_t emu   = ns_m18_bootstate_read32(0x09d6u);
	fprintf(stderr, "[WINDOWLIST-VIEW] $09D6 plain=%08x emu=%08x -> %s\n",
	        plain, emu,
	        (plain == emu) ? "AGREE (view is not the problem)"
	                       : "**DISAGREE -- disk_repair.cpp reads the wrong view**");
}

void ns_m18_cursor_lowmem_report(void)
{
	if (!ns_cursor_lowmem_trace)
		return;
	ns_m18_cursor_clamp_rect_report();
	ns_m18_windowlist_view_report();
	ns_clm_vbl_report_queue(&ns_clm_vbl_system);
	ns_clm_vbl_report_queue(&ns_clm_vbl_selected);
	if (ns_clm_samples == 0) {
		fprintf(stderr, "[CURSOR-LM] NO VALID SAMPLES (%llu unreadable reads) -- "
		        "low memory was never observable; no conclusion can be drawn\n",
		        (unsigned long long)ns_clm_unreadable);
		return;
	}
	/* "Moved" must mean TRACKED, not merely "changed once".
	 *
	 * The first version tested min != max, which the boot-time (0,0) -> (15,15)
	 * settle satisfies on every single run -- so it reported "BOTH MOVED -- the
	 * cursor layer is live" on runs whose cursor demonstrably never left the
	 * corner. A pointer sweep covers hundreds of pixels; require a span wider
	 * than any boot settle before calling it motion. */
	const int32_t CLM_MOVED_SPAN = 64;
	const bool mt_moved = (ns_clm_mt_x_max - ns_clm_mt_x_min) > CLM_MOVED_SPAN ||
	                      (ns_clm_mt_y_max - ns_clm_mt_y_min) > CLM_MOVED_SPAN;
	const bool rm_moved = (ns_clm_rm_x_max - ns_clm_rm_x_min) > CLM_MOVED_SPAN ||
	                      (ns_clm_rm_y_max - ns_clm_rm_y_min) > CLM_MOVED_SPAN;
	fprintf(stderr,
	        "[CURSOR-LM] samples=%llu unreadable=%llu MTemp x=[%d..%d] y=[%d..%d] %s | "
	        "RawMouse x=[%d..%d] y=[%d..%d] %s | CrsrNew values seen=%s%s | "
	        "CrsrPin tl=%08x/%08x br=%08x/%08x\n",
	        (unsigned long long)ns_clm_samples, (unsigned long long)ns_clm_unreadable,
	        ns_clm_mt_x_min, ns_clm_mt_x_max, ns_clm_mt_y_min, ns_clm_mt_y_max,
	        mt_moved ? "MOVED" : "FROZEN",
	        ns_clm_rm_x_min, ns_clm_rm_x_max, ns_clm_rm_y_min, ns_clm_rm_y_max,
	        rm_moved ? "MOVED" : "FROZEN",
	        (ns_clm_crsrnew_seen & 1u) ? "0" : "", (ns_clm_crsrnew_seen & 2u) ? "1" : "",
	        ns_clm_pin_first, ns_clm_pin_last, ns_clm_pin_br_first, ns_clm_pin_br_last);
	/* STEADY STATE, not an aggregate. `last=1 @0` reads "coupled since the first
	 * sample and never decoupled"; `last=0 @271843` reads "something decoupled the
	 * cursor deep into the run and nothing recoupled it" -- opposite conclusions
	 * that the old seen=01 bitmask printed identically. */
	fprintf(stderr, "[CURSOR-BUSY] CrsrBusy($8cd) zero=%llu nonzero=%llu last=%s raw=%02x "
	        "last-change@%llu -> staging call %s (ROM 0x500920aa)\n",
	        (unsigned long long)ns_clm_busy_n[0], (unsigned long long)ns_clm_busy_n[1],
	        ns_clm_busy_last == 0xffffffffu ? "?" : (ns_clm_busy_last ? "NONZERO" : "zero"),
	        ns_clm_busy_raw, (unsigned long long)ns_clm_busy_last_change,
	        ns_clm_busy_last == 1u ? "**SKIPPED**" : "made");
	fprintf(stderr, "[CURSOR-LM] CrsrCouple n0=%llu n1=%llu last=%u last-change@%llu | "
	        "CrsrNew n0=%llu n1=%llu last=%u last-change@%llu\n",
	        (unsigned long long)ns_clm_couple_n[0], (unsigned long long)ns_clm_couple_n[1],
	        ns_clm_couple_last == 0xffffffffu ? 9u : (unsigned)ns_clm_couple_last,
	        (unsigned long long)ns_clm_couple_last_change,
	        (unsigned long long)ns_clm_crsrnew_n[0], (unsigned long long)ns_clm_crsrnew_n[1],
	        ns_clm_crsrnew_last == 0xffffffffu ? 9u : (unsigned)ns_clm_crsrnew_last,
	        (unsigned long long)ns_clm_crsrnew_last_change);
	fprintf(stderr, "[CURSOR-LM] CrsrCouple seen=%s%s | PLAIN-view MTemp x=[%d..%d] y=[%d..%d] "
	        "%s (invalid=%llu)\n",
	        (ns_clm_couple_seen & 1u) ? "0" : "", (ns_clm_couple_seen & 2u) ? "1" : "",
	        ns_clm_pm_x_min, ns_clm_pm_x_max, ns_clm_pm_y_min, ns_clm_pm_y_max,
	        ((ns_clm_pm_x_max - ns_clm_pm_x_min) > CLM_MOVED_SPAN ||
	         (ns_clm_pm_y_max - ns_clm_pm_y_min) > CLM_MOVED_SPAN) ? "MOVED" : "FROZEN",
	        (unsigned long long)ns_clm_pm_invalid);
	/* [dev+0x14] verdict. A high nonzero fraction on the ATI arm against a low one
	 * on the control would mean the CDM is DISCARDING the deltas at 0x50008a18 on
	 * every pass -- a different root from "the deltas never arrive", and one that
	 * would move the question to WHO KEEPS SETTING this byte. Both arms low means
	 * the reset path is not taken and the deltas genuinely never arrive. */
	{
		const uint64_t tot = ns_clm_dev14_n[0] + ns_clm_dev14_n[1];
		fprintf(stderr, "[CURSOR-LM] [dev+0x14] reset flag: zero=%llu nonzero=%llu "
		        "(%.1f%% set) unreadable=%llu -> CDM delta-discard path (ROM 0x50008a18) %s\n",
		        (unsigned long long)ns_clm_dev14_n[0],
		        (unsigned long long)ns_clm_dev14_n[1],
		        tot ? 100.0 * (double)ns_clm_dev14_n[1] / (double)tot : 0.0,
		        (unsigned long long)ns_clm_dev14_unreadable,
		        !tot ? "NOT MEASURED (no readable sample)"
		             : (ns_clm_dev14_n[1] * 2 > tot ? "TAKEN on most passes"
		                                            : "rarely/never taken"));
	}
	/* Deposit fields. READ THE CONTROL FIRST: these are consumed and cleared in
	 * the same CDM pass that reads them, so an all-zero ATI reading only means
	 * something once the control has shown this sampler CAN catch them nonzero. */
	fprintf(stderr, "[CURSOR-LM] deposit fields on a2=[rec+4]: samples=%llu "
	        "$78 nonzero=%llu  $7c nonzero=%llu  $84 pending nonzero=%llu "
	        "| identity-mismatch=%llu %s\n",
	        (unsigned long long)ns_clm_dep_samples,
	        (unsigned long long)ns_clm_dep_nonzero78,
	        (unsigned long long)ns_clm_dep_nonzero7c,
	        (unsigned long long)ns_clm_dep_nonzero84,
	        (unsigned long long)ns_clm_dep_mismatch,
	        ns_clm_dep_samples ? "" : "-- NOT MEASURED, no node passed the identity check");
	/* MBState verdict. Read this line TOGETHER with [CURSOR-DEV]: changes>0 with
	 * a frozen CursorDevice record means the guest's ADB mouse service routine
	 * decodes our Talk replies and drops only the motion half.  changes=0 is NOT
	 * self-certifying -- it only means something if the harness actually clicked,
	 * so the click count is reported by the e2e side and both must be read
	 * together (a run with no clicks trivially shows 0). */
	fprintf(stderr, "[CURSOR-LM] MBState($0172) down=%llu up=%llu changes=%llu "
	        "first-change@%llu last-change@%llu (of %llu samples) unreadable=%llu "
	        "-> guest ADB mouse service routine %s\n",
	        (unsigned long long)ns_clm_mb_n[0], (unsigned long long)ns_clm_mb_n[1],
	        (unsigned long long)ns_clm_mb_changes,
	        (unsigned long long)ns_clm_mb_first_change,
	        (unsigned long long)ns_clm_mb_last_change,
	        (unsigned long long)ns_clm_samples,
	        (unsigned long long)ns_clm_mb_unreadable,
	        ns_clm_mb_changes ? "RUNS and decodes our reports (button half lands)"
	                          : "shows NO button transition (see click count)");
	fprintf(stderr, "[CURSOR-LM] CrsrVis($08cc) zero=%llu nonzero=%llu | "
	        "CrsrState($08d0) hide-level last=%d range=[%d..%d] -> %s\n",
	        (unsigned long long)ns_clm_crsrvis_n[0],
	        (unsigned long long)ns_clm_crsrvis_n[1],
	        (int)ns_clm_crsrstate_last,
	        ns_clm_crsrstate_min == INT32_MAX ? 0 : ns_clm_crsrstate_min,
	        ns_clm_crsrstate_max == INT32_MIN ? 0 : ns_clm_crsrstate_max,
	        (ns_clm_crsrstate_max < 0 || ns_clm_crsrvis_n[1] == 0)
	          ? "QuickDraw is ORDERING the hide (unbalanced Hide/ShieldCursor upstream)"
	          : "cursor SHOULD be visible -- the driver parks for its own reason");
	fprintf(stderr, "[CURSOR-LM] verdict: %s\n",
	        (mt_moved && !rm_moved)
	            ? "STAGED-NOT-PROMOTED (MTemp advances, RawMouse does not) -- "
	              "consistent with the main-screen retrace task never running"
	        : (!mt_moved)
	            ? "MTemp has not moved -- correlate delivered host motion with the "
	              "cursor-service census before assigning a cause"
	            : "BOTH MOVED -- the OS cursor layer is live; look elsewhere");
}

/* #2851 New Classic: the PseudoKernel's VBL-rail cursor service
 * (PkVblCursorService) is the only place that lane moves the cursor, and it
 * reaches none of the NewWorld Cuda/USB seams that feed these observers. Sample
 * here, right after the cursor task ran, so `--verify-pointer` (the census) and
 * the [MOTION] absolute receipt (the guest-cursor feed) measure New Classic
 * in-band instead of printing NO VALID SAMPLES / NEVER OBSERVED. Observation
 * only: ADBObserveGuestCursor cannot reach the absolute feedback loop. */
void NsCursorObserversSample(void)
{
	ns_m18_cursor_lowmem_sample();
	const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
	if (raw_mouse != 0xffffffffu)
		ADBObserveGuestCursor((int)(int16_t)(raw_mouse & 0xffffu),
		                      (int)(int16_t)(raw_mouse >> 16));
}

extern "C" uint32_t SheepExcMaxProgramSlot(void);
extern "C" int      SheepDR68KStarted(void);
extern "C" void     SheepExcStats(uint64_t out[7]);
extern "C" int      SheepExcExtConfigured(void);
extern "C" void     ns_ram_image_write(const char *path, const char *tag);
// ---

// Register the [NW-PROG]/[FB-DIRTY] boot-progress readout and the [DUMP-DONE]
// sentinel. Called AFTER init_sdl() so that, in the atexit LIFO order, both run
// BEFORE SDL's own SDL_Quit hook (registered during SDL_Init). This matters on the
// NS_TERM_DUMP drain path: SDL_Quit's Cocoa window teardown is main-thread-only and
// traps when run from the drain thread's exit(). All the #101 detail dumps
// (CFM-CENSUS / PAGED-READ / RD-DUMP / MMIO / VCLK ...) are registered later still
// (during InitAll/execute), so they LIFO-run before these two — i.e. the run order
// is: [detail dumps] -> [NW-PROG] -> [DUMP-DONE]. On the drain path [DUMP-DONE]
// then _exit(0)'s to skip SDL_Quit; on a normal quit it returns and SDL_Quit runs
// as usual on the main thread.
/* Is this the main thread? SDL_Quit's Cocoa teardown is main-thread-only and TRAPS
 * elsewhere, so any exit path that can run off the main thread must skip it. The codebase
 * already does this for the SIGTERM drain path; #481 showed the FATAL-FAULT path has the
 * same hazard and no bypass: a fatal guest fault reaches QuitEmulator() on the Mach
 * exception-handler thread, and SDL_Quit then dies in -[NSWindow _doOrderWindow:] with
 * "Must only be used from the main thread" (SIGTRAP), replacing a clean "the guest
 * faulted, shutting down" exit with an AppKit abort. */
static pthread_t g_main_thread;
static std::atomic<bool> g_main_thread_set{false};

static inline bool ns_on_main_thread(void)
{
#ifdef __APPLE__
	return pthread_main_np() != 0;
#else
	return !g_main_thread_set.load(std::memory_order_acquire) ||
	       pthread_equal(pthread_self(), g_main_thread) != 0;
#endif
}

/* The code Quit() intended to exit with, so an unsafe-teardown bypass can preserve it
 * instead of flattening every outcome to 0. */
volatile sig_atomic_t g_ns_intended_exit_code = 0;

/* Let a FATAL path declare a non-zero outcome before it unwinds into Quit().
 *
 * This exists because making the fatal path exit CLEANLY created a worse failure than the
 * crash it replaced: a fatal guest fault used to die with SIGTRAP/SIGSEGV, and after the
 * teardown bypass it exited 0 -- which a harness reads as SUCCESS. Converting a crash into
 * a silent pass is a false green, so the fatal path names its own code. */
extern "C" void NSSetFatalExitCode(int code)
{
	g_ns_intended_exit_code = (sig_atomic_t)code;
}

static void ns_register_late_atexit_dumps()
{
	// Mark the atexit LIFO BARRIER before registering [DUMP-DONE].
	//
	// Everything already registered at this instant -- i.e. every static-init hook, and
	// anything registered before init_sdl() returned -- sits BELOW the barrier, and used
	// to be discarded outright by the _exit() below. That silent discard manufactured
	// zeros at the exit path: an absent dump reads as "the instrumented point was never
	// reached". It cost this project real runs, and three separate instruments carry (or
	// carried) hand-rolled workarounds for it. NSExitDumpRunPreBarrier() now RUNS that
	// set by hand before the _exit, and NSExitDumpCensus() reports the counts either way,
	// so a drop cannot happen without the log saying so. Full contract:
	// SheepShaver/src/include/ns_exit_dumps.h.
	NSExitDumpBarrier();

	// [DUMP-DONE] sentinel — registered FIRST here so LIFO runs it DEAD LAST of our
	// hooks (after [NW-PROG] and every detail dump registered later still). The slot
	// wrapper polls boot.log for this line after SIGTERM before escalating to SIGKILL,
	// so the park-time dumps flush completely instead of being SIGKILL-starved. Only
	// meaningful when NS_TERM_DUMP is set (that env is what makes a killed boot run
	// atexit at all).
	// Registered UNCONDITIONALLY (the [DUMP-DONE] line itself stays gated on
	// NS_TERM_DUMP): the main-thread bypass below must protect every exit path, not only
	// the ones that asked for park-time dumps.
	atexit([]() {
        ns_nvram::native_wire_report(); // Also precedes the off-main-thread _exit barrier.
		extern volatile sig_atomic_t g_ns_term_draining;
		if (MachineEnvFlag("NS_TERM_DUMP")) {   /* "0" = off (#486 follow-up) */
			fprintf(stderr, "[DUMP-DONE] atexit dumps complete\n");
			fflush(stderr);
		}
		// Bypass the remaining atexit chain (notably SDL_Quit, whose Cocoa teardown is
		// main-thread-only and traps off it). Two cases, same hazard:
		//   - the SIGTERM drain path, which runs exit() from the drain thread;
		//   - ANY exit reached off the main thread -- in particular a fatal guest fault,
		//     which arrives via QuitEmulator() on the Mach exception-handler thread
		//     (#481). Without this, "the guest faulted, shutting down" became an AppKit
		//     abort with SIGTRAP, which reads as an emulator crash.
		// All our dumps have flushed by now, so _exit is a clean, faithful outcome --
		// and it preserves the code Quit() intended rather than flattening it to 0.
		if (g_ns_term_draining || !ns_on_main_thread()) {
			fflush(NULL);
			if (!g_ns_term_draining)
				fprintf(stderr, "[EXIT] skipping SDL teardown: exiting from a non-main "
				        "thread (main-thread-only Cocoa teardown would trap)\n");
			fflush(stderr);
			// The _exit below discards the rest of the atexit chain. Run the part of it
			// that is OURS first -- SDL_Quit is registered from inside the SDL dylib and
			// so is not in our table, which is what keeps this safe (that teardown is the
			// one thing the bypass must still skip). Then print the census, so the log
			// distinguishes "nothing was registered" (intercepted=0) from "the registry
			// never ran" (no [DUMP-REGISTRY] line at all).
			NSExitDumpRunPreBarrier(g_ns_term_draining ? "term-drain" : "off-main-thread");
			NSExitDumpCensus(g_ns_term_draining ? "term-drain" : "off-main-thread");
			fflush(NULL);
			_exit(g_ns_term_draining ? 0 : (int)g_ns_intended_exit_code);
		}
		// Normal main-thread quit: libc still owns the whole chain and will run every
		// pre-barrier handler itself, so we run nothing. The census still prints -- the
		// receipt is unconditional by design.
		NSExitDumpCensus("normal-exit");
	});

	// [SATURATION] — must be registered HERE, after [DUMP-DONE], not next to the
	// other unconditional atexit hooks: on the NS_TERM_DUMP drain path the
	// [DUMP-DONE] handler _exit(0)'s, so anything registered earlier (i.e. LIFO-later)
	// never runs at all. Registering after it puts [SATURATION] just before the
	// sentinel. Unconditional otherwise — the JIT caps it reports bind on OldWorld too.
	atexit(saturation_report_atexit);

	// [NW-PROG]/[FB-DIRTY] — registered AFTER [DUMP-DONE] so LIFO runs it just before
	// [DUMP-DONE]. Emits one summary line on every exit including a timeout SIGTERM.
	// M11: [FB-DIRTY] scans the framebuffer aperture (fb_aperture_mapped still true
	// on the SIGTERM path). The quit: path clears fb_aperture_mapped before release
	// so this is a no-op there (prevents double-scan on freed memory).
	atexit([]() {
		// Skip the 16MB framebuffer scan on the NS_TERM_DUMP drain path: the CPU
		// thread is still executing there (the drain runs on its own thread), and
		// scanning the aperture while the guest mutates/refreshes it is a wasteful
		// race. Normal quit paths (g_ns_term_draining==0) keep scanning as before.
		extern volatile sig_atomic_t g_ns_term_draining;
		if (fb_aperture_mapped && !g_ns_term_draining)
			report_framebuffer_dirty();
		// [NW-PROG …] — discrete, self-documenting boot-progress readout. Each signal
		// on its own greppable line with a coarse score word + inline threshold
		// context. Raw key=val tokens (program_max= / dr68k= / dec_expiries= /
		// irq_fired=) preserved so existing greps and "dec_expiries>=200" phrasing
		// still match. Format reference: SheepShaver/docs/DIAGNOSTICS.md.
		auto env_on = [](const char *k) {
			const char *v = getenv(k);
			return (v && v[0] && v[0] != '0') ? 1 : 0;
		};
		uint32_t nw_prog = SheepExcMaxProgramSlot();
		int      nw_dr   = SheepDR68KStarted();
		uint64_t nw_dexp = g_virt_clock.dec_expiries;
		uint64_t exc[7] = {}; SheepExcStats(exc);
		uint64_t nw_irq  = exc[6];  // exc_stat_delivered_ext (NS_NW_IRQ_CONSUME-independent)
		/* #1126/#1128: the same [EXC] counters the SIGSEGV path prints, emitted on a
		 * normal exit too. They were crash-path only, so a failing run reported
		 * deferred_ee and no passing run had a counterpart -- comparing them would
		 * have measured which arm happened to crash rather than which arm deferred
		 * interrupts. Identical format on both paths so the two are directly
		 * comparable. Counters are already collected; this only reports them. */
		{
			char extbuf[40];
			extbuf[0] = 0;
			if (SheepExcExtConfigured())
				snprintf(extbuf, sizeof extbuf, " delivered_ext=%llu",
				         (unsigned long long)exc[6]);
			fprintf(stderr, "[EXC] delivered_dec=%llu deferred_ee=%llu deferred_depth=%llu "
			        "deferred_native=%llu delivered_sc=%llu delivered_program=%llu%s\n",
			        (unsigned long long)exc[0], (unsigned long long)exc[1],
			        (unsigned long long)exc[2], (unsigned long long)exc[3],
			        (unsigned long long)exc[4], (unsigned long long)exc[5], extbuf);
		}
		fprintf(stderr,
		    "[NW-PROG config]   profile=%s  opt-in: PIC=%d CONSUME=%d  "
		        "(newworld cluster defaults implied)\n"
		    "[NW-PROG nk-stage] program_max=%u  %-4s  highest NK PROGRAM# delivered (j2i Start68k path)\n"
		    "[NW-PROG dr68k]    dr68k=%d  %-4s  68k DR emulator entered; 0=never started\n"
		    "[NW-PROG sched]    dec_expiries=%llu  %-4s  scheduler liveness: 5-6=long-park, >=40=baseline-healthy, >=200=milestone-done\n"
		    "[NW-PROG irq]      irq_fired=%llu  %-4s  EXT interrupts injected to NK; 0=none yet, >=1=delivery live\n",
		    MachineProfileIsNewWorld() ? "newworld" : "paravirtual",
		    env_on("NS_NW_PIC"), env_on("NS_NW_IRQ_CONSUME"),
		    nw_prog,                (nw_prog >= 8)  ? "OK"   : "LOW",
		    nw_dr,                  nw_dr           ? "OK"   : "NONE",
		    (unsigned long long)nw_dexp, (nw_dexp >= 200) ? "DONE" : (nw_dexp >= 40) ? "OK" : "PARK",
		    (unsigned long long)nw_irq,  (nw_irq >= 1)   ? "OK"   : "NONE");

		/* #447: on a same-PID restart every scalar above is PROCESS-CUMULATIVE, so
		 * generation 1 alone can carry all four to "OK" while generation 2 did
		 * essentially nothing. That is a false green, and it read as an acceptance
		 * signal on the first restart runs. Publish the current generation and the
		 * per-generation deltas next to it; the cumulative lines are unchanged so
		 * existing greps keep matching. program_max is a running MAX, not a
		 * counter, so it cannot be attributed to a generation at all -- say so
		 * rather than print a number that invites the wrong reading. */
		uint32_t gen = __atomic_load_n(&g_ns_boot_generation, __ATOMIC_ACQUIRE);
		if (gen > 1) {
			uint64_t d_dexp = nw_dexp - g_nw_prog_gen_base_dexp;
			uint64_t d_irq  = nw_irq  - g_nw_prog_gen_base_irq;
			fprintf(stderr,
			    "[NW-PROG gen]      generation=%u  WARN  the four lines above are PROCESS-CUMULATIVE across restarts, not this generation\n"
			    "[NW-PROG gen-d]    dec_expiries_delta=%llu  %-4s  scheduler liveness attributable to generation %u only\n"
			    "[NW-PROG gen-d]    irq_fired_delta=%llu  %-4s  EXT interrupts injected during generation %u only\n"
			    "[NW-PROG gen-d]    program_max_delta=n/a  ----  running max, not a counter: not attributable to a generation\n",
			    gen,
			    (unsigned long long)d_dexp, (d_dexp >= 200) ? "DONE" : (d_dexp >= 40) ? "OK" : "PARK", gen,
			    (unsigned long long)d_irq,  (d_irq  >= 1)   ? "OK"   : "NONE", gen);
		}

		// #201-class detector: capture the TERMINAL milestone (the park/steady state) with
		// full boot-stage scalars, then drain the whole differential vector to JSON. The
		// early "dr68k-start" milestone was captured during the run (ppc-cpu.cpp). The diff
		// tool (SheepShaver/tools/ss-bootstate-diff.py) reports the EARLIEST milestone whose
		// MEASURED cells diverge from the QEMU reference — the SOURCE, not this park symptom.
		// No-op unless NS_M18_BOOTSTATE is armed. Runs under the NS_TERM_DUMP drain so a
		// timeout-killed park still emits.
		if (ns_bootstate_armed()) {
			ns_bootstate_scalars sc;
			sc.program_max  = nw_prog;
			sc.dr68k        = nw_dr;
			sc.dec_expiries = nw_dexp;
			sc.irq_fired    = nw_irq;
			ns_bootstate_capture("terminal-park", ns_m18_bootstate_read32, &sc);
			ns_bootstate_drain();
		}
	});
}

extern "C" void ns_memretry_token_arm_value(const char *v);   // #1621 Option 1, ppc-execute.cpp

static const char *ns_time_mode_getenv(const char *n) { return getenv(n); }

static void run_ppc_cpu_on_current_thread(bool rebind_owners)
{
	if (rebind_owners) {
#if !EMULATED_PPC
		if (sig_stack.ss_sp)
			(void)sigaltstack(&sig_stack, NULL);
#endif
		if (!sigsegv_attach_current_thread()) {
			fprintf(stderr, "[SIGSEGV] FATAL failed to attach exception port on PPC CPU worker thread\n");
			fflush(stderr);
			abort();
		}
	}
	// Get my thread ID and execute MacOS thread function
	emul_thread = pthread_self();
	ns_wp3_phase::bind_cpu_owner();
	D(bug("MacOS thread is %ld\n", emul_thread));
	if (rebind_owners)
		ve_rebind_owner_to_current_thread();
	/* #1999/#2000: the ring's single consumer and the owner test (ve_on_cpu) are the thread that
	 * armed NS_VIRT_EVENTS.  If guest execution ever moved to another thread, every CPU-thread
	 * SetInterruptFlag would be queued to a consumer that never runs: refuse instead.  Records
	 * pushed before the CPU object existed raised no flag (ns_request_cpu_virt_events was a
	 * no-op), so raise it once now; icount mode also computes its first timer deadline at
	 * that first poll. */
	if (ns_virt_events_armed()) {
		if (!ve_on_cpu()) {
			fprintf(stderr, "[VIRT-EVENTS] FATAL the CPU thread is not the thread that armed "
			        "NS_VIRT_EVENTS=cpu; queued guest writes would never be applied\n");
			fflush(stderr);
			exit(2);
		}
		ns_virt_events_rt *st = ns_virt_events_state();
		if (g_ve_icount)
			st->timers_dirty.store(1, std::memory_order_release);
		st->kick.store(1, std::memory_order_release);
		ns_request_cpu_virt_events();
	}
	ns_thread_qos_apply("cpu", NS_QOS_USER_INTERACTIVE);  // #1990: the CPU thread; WHY in ns_thread_qos.h
	if (rebind_owners)
		gclk_rebind_owner_to_current_thread();
	/* #1981: the paced clock's single writer is the thread that armed it (VirtClockInitHost).
	 * If guest execution ever moved to another thread, no checkpoint would credit anything
	 * and guest time would sit at its origin: refuse rather than run a frozen clock. */
	if (ns_guest_clock_armed() && !gclk_on_owner()) {
		fprintf(stderr, "[GCLK] FATAL the CPU thread is not the thread that armed "
		        "NS_GUEST_CLOCK=cpu; the paced clock would never be credited\n");
		fflush(stderr);
		exit(2);
	}
	/* All host devices, guest memory, ROM policy, and service threads are now
	 * established; the next call begins guest execution. This is the authentic
	 * launch-side boundary for the #536 timeline, not a readiness surrogate. */
	ns_boot_phase_mark("machine_setup_complete");
	emul_func(NULL);
}

#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
struct PpcCpuThreadContext {
	std::atomic<bool> done{false};
};

static bool ppc_cpu_thread_is_done(void *ctx)
{
	return static_cast<const PpcCpuThreadContext *>(ctx)->done.load(std::memory_order_acquire);
}

static void *ppc_cpu_thread_entry(void *arg)
{
	PpcCpuThreadContext *ctx = static_cast<PpcCpuThreadContext *>(arg);
	run_ppc_cpu_on_current_thread(true);
	ctx->done.store(true, std::memory_order_release);
	SDLVideoWakeMainLoop();
	return NULL;
}
#endif


int main(int argc, char **argv)
{
	ns_sigpipe_ignore_install();	// a lost log reader must not end the guest
	const char *cli_restore_snapshot = NULL;
	g_main_thread = pthread_self();
	g_main_thread_set.store(true, std::memory_order_release);
	ns_vm_sleep_register_ops(&k_vm_sleep_ops);
	snapshot_register_runtime_host();
    if(!ns_nvram::native_wire_parse(argc,argv)) return 70;
	/* #2036: expand NS_TIME_MODE before ANY guest-time switch is read (all reads are later,
	 * inside init functions). A preset fills only unset variables; unknown values are fatal. */
	if (ns_time_mode_apply(ns_time_mode_getenv, ns_time_mode_setenv_if_unset, stderr) == NS_TIME_MODE_INVALID) {
		fflush(stderr);
		exit(2);
	}
	// A malformed follow request must be reported even without an EXT sample.
	wp4_ext_trial::init_follow_from_env();
	if (!ns_wp3_init_from_env(MachineEnvFlag("NS_M18_EDP_REDIRECT")))
		exit(2);
	/* Named exit dump: survives the NS_TERM_DUMP drain like ns_ct_report_exit. */
	NSExitDumpRegisterNamed("ns_wp3_apply_report_exit", ns_wp3_apply_report_exit);
	if (ns_wp3_trap_latch())
		NSExitDumpRegisterNamed("ns_wp3_trap_latch_report_exit", ns_wp3_trap_latch_report_exit);
	if (ns_wp3_rfi_latch())
		NSExitDumpRegisterNamed("ns_wp3_rfi_latch_report_exit", ns_wp3_rfi_latch_report_exit);
	/* #3117 WP4 step 4: resolved before the CPU or JIT starts; a bad value is fatal so a
	 * typo cannot silently run the stock lenient arm. */
	/* NS_NK_KDP_FROM_SDR1 selects which KDP every kernel-data consumer reads
	 * (nk_kdp_identity.h); refuse a typo before either lane runs rather than
	 * silently picking an arm.  Resolving here also prints the escape banner once. */
	if (ns_nk_kdp_from_sdr1_parse(getenv("NS_NK_KDP_FROM_SDR1")) < 0) {
		fprintf(stderr, "[NK-KDP] REFUSED NS_NK_KDP_FROM_SDR1=%s (accepted: 0, 1)\n",
		        getenv("NS_NK_KDP_FROM_SDR1"));
		return 2;
	}
	(void)ns_nk_kdp_mode(ns_nk_kdp_identity_state());
	wp4_dec_frame::init(); // Parse/refuse before either opcode fixtures or guest execution.
	if (!ns_wp4_program_exc_init(getenv("NS_WP4_PROGRAM_EXC")))
		exit(2);
	wp4_program_witness::init();
	if (ns_wp4_program_exc_state().illegal || ns_wp4_program_exc_state().privileged)
		NSExitDumpRegisterNamed("ns_wp4_program_exc_report_exit", ns_wp4_program_exc_report_exit);
	/* #2927 WP2: NS_CONTRACT_TRIPWIRE=1 arms the count-only contract table before any CPU
	 * runs; default off leaves its flag zero, so every hook stays a not-taken branch. */
	ns_wp3_line_witness::enabled = MachineEnvFlag("NS_WP3_LINE_WITNESS");
	ns_contract_tripwire_init();
	if (ns_ct_on())   /* named exit dump: the NS_TERM_DUMP drain runs it, a bare atexit may not */
		NSExitDumpRegisterNamed("ns_ct_report_exit", ns_ct_report_exit_atexit);
#if defined(__linux__) && defined(__aarch64__)
	/* Disable ASLR for this process so fixed-address Mac mappings and host-side
	 * JIT/cache debugging stay reproducible on AArch64 Linux. If ASLR is still
	 * active, set ADDR_NO_RANDOMIZE and re-exec ourselves once. */
	{
		int pers = personality(0xffffffff);
		if (pers != -1 && !(pers & ADDR_NO_RANDOMIZE)) {
			if (personality(pers | ADDR_NO_RANDOMIZE) != -1) {
				execvp(argv[0], argv);
				perror("execvp");
			}
		}
	}
#endif
	ns_wp3_bridge::init_from_env();
	/* Early opcode test mode: bypass all SheepShaver init for the opcode harness.
	 * NS_TEST_HEX = single vector; NS_TEST_HEX_FILE = batch (all vectors, one process). */
	if ((getenv("NS_TEST_HEX") && *getenv("NS_TEST_HEX")) ||
	    (getenv("NS_TEST_HEX_FILE") && *getenv("NS_TEST_HEX_FILE"))) {
		extern bool ns_run_opcode_test(void);
		{
			/* #3599: resolve NS_CPU_MODEL on the early opcode harness too so mfpvr
			 * honors g3/g4 and invalid values fail closed before execution. Emit
			 * [CPU-MODEL] only when explicitly set so unarmed harness logs stay
			 * byte-identical. */
			const NsCpuModelDecision cpu_model = ns_resolve_cpu_model_or_exit();
			PVR = cpu_model.pvr;
			if (cpu_model.explicit_set)
				ns_emit_cpu_model_receipt(cpu_model, PVR);
		}
		VirtClockInitHost(false); // harness path: preferences are not initialized yet
		// #1620 T1a: arm NS_M18_EDP_REDIRECT here too, so the JIT<->interpreter equivalence
		// harness run with the gate on really compiles every access with the W-J tail (the
		// normal arm site below is never reached on this path). The redirect never ACTIVATES
		// here (no NanoKernel), so this checks that the emitted tail preserves flags, scratch
		// and the selected base; it does not exercise a redirected access.
		ns_edp_redirect_arm_value(getenv("NS_M18_EDP_REDIRECT"));
		/* Harness only (jit-test/run-nk-kdp-identity.sh): declare a published live EDP
		 * frame so execute_mtspr(SDR1)'s wp3-edp-live-frame-changed stop is reachable
		 * without a NanoKernel; pair with NS_WP3=...,edp-one-page.  Exactly 8 hex digits. */
		if (const char *edp = getenv("NS_TEST_EDP_LIVE")) {
			char *end = NULL;
			const unsigned long v = strtoul(edp, &end, 16);
			if (strlen(edp) != 8 || !end || *end || v == 0) {
				fprintf(stderr, "[NK-KDP] REFUSED NS_TEST_EDP_LIVE=%s (8 hex digits, nonzero)\n", edp);
				return 2;
			}
			ns_edp_redirect_live_edp = (uint32_t)v;
			fprintf(stderr, "[NK-KDP] FIXTURE edp_live=%08x edp_one_page=%u\n",
			        ns_edp_redirect_live_edp, ns_wp3_edp_one_page() ? 1u : 0u);
		}
		/* #1621 S1a: with NS_M18_BLUE_VIEW=low the harness compiles every JIT data
		 * access WITH the S1 base-swap sequence (emission gate only: no alias is
		 * built and ns_s1_low_armed stays 0, so the harness's test RAM at
		 * 0x10000000 always takes the not-low branch).  This checks that the
		 * emitted sequence preserves flags, scratch and the selected base on the
		 * batch corpus, and gives the armed emission cost; it does not exercise an
		 * aliased access. */
		{
			const char *bv = getenv("NS_M18_BLUE_VIEW");
			if (bv && !strcmp(bv, "low")) {
				ns_s1_jit_mode = 1;
				fprintf(stderr, "[S1-LOWMEM] HARNESS emission armed (no alias; test RAM is above 0x00c00000)\n");
			}
		}
		/* #1937 NS_FP_TBSTORE_WATCH: arm here too so the opcode harness can prove each lane's
		 * note (test-jit-fptb-native).  No DSErrCode/TB reader and no trigger memory or image
		 * on this path: the harness has no guest low memory to read.  Called only when the
		 * variable is set, so the unarmed harness output stays byte-identical (no NOT-ARMED
		 * line in the equivalence gate's logs). */
		{
			const char *fptb = getenv("NS_FP_TBSTORE_WATCH");
			if (fptb && *fptb)
				ns_fptb_arm_from_env(NULL, NULL, NULL);
		}
		ns_run_opcode_test();
		const char *hex_file = getenv("NS_TEST_HEX_FILE");
		if (!(hex_file && *hex_file))
			ns_wp3_bridge::emit(ns_wp3_bridge::Event::opcode_test);
		return 0;
	}

	// SIGTERM safe-drain setup (#101 tooling) — MUST run before any thread
	// (SDL, tick, nvram, sched-pump) is created, so the SIGTERM block is inherited
	// process-wide and the timeout SIGTERM is delivered only to the drain thread's
	// sigwait (normal context). See ns_term_dump_drain() above for the rationale.
	// NS_TERM_DUMP or native-wire use this drain; every other run gets the #2958 route below.
	const NsTermRouteMode term_route = ns_term_route_parse(getenv("NS_TERM_ROUTE"));
	if (term_route == NS_TERM_ROUTE_INVALID) {
		fprintf(stderr, "[TERM-ROUTE] REFUSED NS_TERM_ROUTE must be 0 or 1\n");
		return 2;
	}
	/* #3599: fail closed on an invalid NS_CPU_MODEL before initializing SDL/VM/prefs;
	 * get_system_info() emits the [CPU-MODEL] startup receipt once PVR is final. */
	(void)ns_resolve_cpu_model_or_exit();
	(void)ns_cpu_pace_resolve_startup_percent(false);
	if (MachineEnvFlag("NS_TERM_DUMP") || ns_nvram::native_wire_enabled()) {
		(void)ns_term_dump_drain_controller();
		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, SIGTERM);
		pthread_sigmask(SIG_BLOCK, &set, NULL);
		pthread_t drain;
		if (pthread_create(&drain, NULL, ns_term_dump_drain, NULL) == 0) {
			pthread_detach(drain);
		} else {
            if(ns_nvram::native_wire_enabled()) {fprintf(stderr,"[NVRAM-NATIVE-WIRE] REFUSED SIGTERM sigwait thread\n");return 70;}
			// Fall back to the old (async-unsafe) behaviour rather than losing the
			// dump entirely if the thread can't be created: unblock (sigwait owns it
			// otherwise) and install the in-handler exit(1).
			pthread_sigmask(SIG_UNBLOCK, &set, NULL);
			signal(SIGTERM, [](int) { exit(1); });
		}
	} else if (term_route == NS_TERM_ROUTE_ON) {
		/* #2958: keep SIGTERM away from the CPU thread, which takes Mach-serviced faults; a
		 * default-action TERM delivered there can be recorded as SIGBUS. Same placement rule
		 * as the drain above: before any thread exists. The process still dies by SIGTERM,
		 * so exit status, dumps and persistence on a TERM are unchanged (ns_term_route.h). */
		if (!ns_term_route_install())
			fprintf(stderr, "[TERM-ROUTE] thread create failed; SIGTERM keeps the default action\n");
		else   /* one start-up receipt, so a log proves the route was installed (#2971) */
			fprintf(stderr, "[TERM-ROUTE] installed: SIGTERM is taken on a dedicated thread "
			        "(NS_TERM_ROUTE=0 restores the default action)\n");
	} else {
		/* NS_TERM_ROUTE=0: the historical default action, for A/B and rollback. Printed only
		 * when asked for, so a log names the arm it ran. */
		fprintf(stderr, "[TERM-ROUTE] legacy: SIGTERM keeps the default action (NS_TERM_ROUTE=0)\n");
	}

#ifdef ENABLE_GTK3
	GtkApplication *app = NULL;
	int ret;
#endif
	// [DUMP-DONE] + [NW-PROG]/[FB-DIRTY] atexit hooks are registered AFTER init_sdl()
	// (see ns_register_late_atexit_dumps() call below), NOT here. Rationale: SDL
	// registers SDL_Quit via atexit during SDL_Init, and its Cocoa window teardown
	// (SDL_DestroyWindow -> Cocoa_HideWindow -> AppKit) MUST run on the main thread —
	// on the NS_TERM_DUMP drain thread it traps (EXC_BREAKPOINT). atexit is LIFO, so
	// registering our sentinels AFTER SDL_Init makes them run BEFORE SDL_Quit; the
	// [DUMP-DONE] hook then _exit(0)'s on the drain path, bypassing SDL_Quit entirely.

	char str[256];
	bool memory_mapped_from_zero, ram_rom_areas_contiguous;
	const char *vmdir = NULL;

	// Initialize variables
	RAMBase = 0;
	tzset();

	// Print some info
	printf(GetString(STR_ABOUT_TEXT1), VERSION_MAJOR, VERSION_MINOR);
	printf(" %s\n", GetString(STR_ABOUT_TEXT2));

#if !EMULATED_PPC
#ifdef SYSTEM_CLOBBERS_R2
	// Get TOC pointer
	TOC = get_r2();
#endif
#ifdef SYSTEM_CLOBBERS_R13
	// Get r13 register
	R13 = get_r13();
#endif
#endif

#if SDL_PLATFORM_MACOS
	set_current_directory();
#endif
	
#ifdef USE_SDL
	// Initialize SDL system
	if (!init_sdl())
		goto quit;
	/* #1605: this gate's verifier counts from CPU initialisation, which is after
	 * the exit-dump barrier. Register its exact exit receipt here instead: this
	 * pre-barrier env decision is independent of the measured IDENTITY-access
	 * lane. On an SDL Unix exit that enters the atexit/DUMP-DONE chain, the
	 * receipt renders NOT ARMED if that lane never starts; _Exit paths remain
	 * explicitly UNPRINTED. */
#if NS_ENABLE_DIAGNOSTICS
	if (getenv("NS_PML_VERIFY_IDENTITY"))
		ns_vm_verify_expect_and_register_standalone();
#endif
	// Register [NW-PROG]/[DUMP-DONE] atexit hooks now (after SDL_Init) so LIFO runs
	// them before SDL_Quit — see ns_register_late_atexit_dumps() for the full why.
	ns_register_late_atexit_dumps();
	/* #1938 Stage A: NS_DETLOG (default off).  Armed here -- after the atexit barrier, so its
	 * exit flush lands in the rescued, post-barrier part of the chain, and before any emulator
	 * thread runs guest code, so ns_detlog_on is written once before any reader.  The budget
	 * stop reuses the existing clean CPU unwind (RequestHostForceQuit) rather than exiting
	 * from inside the JIT's call stack. */
	if (ns_detlog_init_from_env()) {
		ns_detlog_set_stop_hook(RequestHostForceQuit);
		/* #1953: VIA time-register reads and scheduler fires (see the observers' note).
		 * Unarmed, both stay NULL and the device/scheduler code pays one not-taken branch. */
		g_via_time_read_observer = ns_detlog_via_time_read;
		EventSchedulerSetFireObserver(ns_detlog_sched_fire);
	}
	/* #1950 NS_VIRT_TICK=icount (default off).  Armed here for the same reason as NS_DETLOG
	 * above: before the tick thread is created (tick_func reads the armed bit once) and
	 * before the first block is compiled (the JIT emits the work counter only when armed). */
	ns_virt_tick_init_from_env();
	/* #2003 NS_GUEST_CAP (default off).  Here, right after NS_VIRT_TICK is resolved, because a
	 * work cap needs icount's deadline poll, and before any guest code, so a refused request
	 * exits 2 before boot work.  (The NS_DETLOG work-budget check runs after VirtClockInitHost,
	 * where NS_GUEST_CLOCK=work may also turn the counter on.) */
	ns_guest_cap_init_from_env();
	/* #1999/#2000 NS_VIRT_EVENTS=cpu (default off).  After NS_DETLOG (it replaces the scheduler
	 * fire observer, and arms the write witness for an NS_DETLOG control) and after
	 * NS_VIRT_TICK (icount mode folds timer deadlines into that counter); before the tick,
	 * pump, audio and input threads exist (none may push before the ring is initialised) and
	 * before the first compile (the JIT's TBNZ #9 is emitted only when armed). */
	ns_virt_events_init_from_env();
	/* #1959 NS_LOWMEM_WRITE_OBS (default off).  Armed at the same point as NS_DETLOG and for the
	 * same reasons: after the atexit barrier (its report is rescued on every exit path) and before
	 * any guest code runs, so every hook pointer is set once before its first reader. */
	ns_lmwo_arm_from_env(lmwo_read_af0);
	/* #1959 step 2 NS_FP_TBSTORE_WATCH (default off).  Same arming point and reasons as above;
	 * additionally it must precede the first compiled block, because arming is what makes the
	 * AArch64 compiler decline double FP stores (ns_fptb_force_interp). */
	{
		/* #1937/#1959 step 3: trigger memory and the per-kind RAM image (only used when the
		 * extension's T1/T2 fire; NS_FP_TBSTORE_RAMDUMP names the image prefix). */
		static const ns_fptb_host_ops fptb_ops = { fptb_read_guest, ns_ram_image_write };
		ns_fptb_arm_from_env(lmwo_read_af0, fptb_read_tb, &fptb_ops);
	}
	// #1620 T1a: NS_M18_EDP_REDIRECT (default off). Resolved before any guest code is
	// translated, because the W-J redirect tail is emitted only when armed at translation
	// time; it refuses to start (exit 2) if a forge<->live EDP copier flag is also set.
	ns_edp_redirect_arm_value(getenv("NS_M18_EDP_REDIRECT"));
	// #1621 Option 1: NS_MEMRETRY_TOKEN_ROUTE (default ON, #1883). Resolved before guest code runs so
	// the refusal (exit 2 with NS_MINI_M3 or NS_M3_BAND set) happens before any boot work, and the
	// report is registered in both arms when the bank0 floor is armed (the control's receipt).
	ns_memretry_token_arm_value(getenv("NS_MEMRETRY_TOKEN_ROUTE"));
#if SDL_VERSION_ATLEAST(2,0,0)
	if (valid_vmdir(sdl_vmdir.c_str())) {
		vmdir = sdl_vmdir.c_str();
		printf("Using %s as vmdir.\n", vmdir);
		if (chdir(vmdir)) {
			printf("Failed to chdir to %s. Good bye.", vmdir);
			exit(1);
		}
	}
#endif
#endif
	
	// Parse command line arguments
	for (int i=1; i<argc; i++) {
		if (strcmp(argv[i], "-NSDocumentRevisionsDebugMode") == 0 || strncmp(argv[i], "-psn_", 5) == 0) {
			argv[i] = NULL;
		} else if (strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
#ifndef USE_SDL_VIDEO
		} else if (strcmp(argv[i], "--display") == 0) {
			i++;
			if (i < argc)
				x_display_name = strdup(argv[i]);
#endif
		} else if (strcmp(argv[i], "--gui-connection") == 0) {
			argv[i++] = NULL;
			if (i < argc) {
				gui_connection_path = argv[i];
				argv[i] = NULL;
			}
		} else if (strcmp(argv[i], "--config") == 0) {
			argv[i++] = NULL;
			if (i < argc) {
				extern std::string UserPrefsPath;
				UserPrefsPath = argv[i];
				argv[i] = NULL;
			}
		} else if (strcmp(argv[i], "--restore-snapshot") == 0) {
			argv[i++] = NULL;
			if (i < argc) {
				cli_restore_snapshot = argv[i];
				argv[i] = NULL;
			} else {
				fprintf(stderr, "[SNAPSHOT-RESTORE] status=refused reason=--restore-snapshot requires a directory path\n");
				fflush(stderr);
				return 2;
			}
		} else if (strcmp(argv[i], "--nogui") == 0) {
			// We intercept the --nogui commandline so that the settings
			// window can change the setting from the prefs file
			argv[i++] = NULL;
			if (i < argc) {
				if (strcmp(argv[i], "true") == 0) {
					use_gui = false;
					argv[i] = NULL;
				}
				else if (strcmp(argv[i], "false") == 0) {
					use_gui = true;
					argv[i] = NULL;
				}
			} else {
				use_gui = false;
			}
		} else if (strcmp(argv[i], "--gui") == 0 || strcmp(argv[i], "--settings") == 0) {
			// Alternative commands to enter the GUI
			use_gui = true;
			argv[i] = NULL;
		} else if (valid_vmdir(argv[i])) {
			vmdir = argv[i];
			argv[i] = NULL;
			printf("Using %s as vmdir.\n", vmdir);
			if (chdir(vmdir)) {
				printf("Failed to chdir to %s. Good bye.", vmdir);
				exit(1);
			}
			break;
		}
	}

	// Remove processed arguments
	for (int i=1; i<argc; i++) {
		int k;
		for (k=i; k<argc; k++)
			if (argv[k] != NULL)
				break;
		if (k > i) {
			k -= i;
			for (int j=i+k; j<argc; j++)
				argv[j-k] = argv[j];
			argc -= k;
		}
	}

	ss_snapshot_configure_from_cli_and_env(cli_restore_snapshot);
	if (ss_snapshot_is_restoring() && !ss_snapshot_prepare_restore_early()) {
		fflush(NULL);
		_Exit(2);
	}

	// Connect to the external GUI
	if (gui_connection_path) {
		if ((gui_connection = rpc_init_client(gui_connection_path)) == NULL) {
			fprintf(stderr, "Failed to initialize RPC client connection to the GUI\n");
			return 1;
		}
	}

	// Read preferences
	PrefsInit(vmdir, argc, argv);

	// Resolve the machine profile (MACHINE-LAYER-PLAN.md M0): pref + env,
	// before anything consults it (ROM patching, sigsegv policy, NW gates).
	MachineConfigInit();
	// --nvram-device can arm native NVRAM without NS_NVRAM_NATIVE_WIRE=1 in env;
	// force Core99 G4 off before architecture preflight, OF-CI DT creation, or MMIO bringup.
	if (MachineExperimentalCore99G4Enabled() && ns_nvram::native_wire_enabled())
		MachineConfigForceDisableCore99G4("NS_NVRAM_NATIVE_WIRE / --nvram-device (MMIO_MAX_SPARSE=4)");
	/* #2871: refuse a reserved architecture (newclassic) before anything is built. */
	ns_architecture_preflight();

	// Only use nogui preference if not passed as command line argument
	if (use_gui == -1)
		use_gui = !PrefsFindBool("nogui");

	// C2.0: start bidirectional RPC server for SiliconSheep launcher commands
	ns_rpc_init_server();

#if SDL_PLATFORM_MACOS && SDL_VERSION_ATLEAST(2,0,0)
	// On Mac OS X hosts, SDL2 will create its own menu bar.  This is mostly OK,
	// except that it will also install keyboard shortcuts, such as Command + Q,
	// which can interfere with keyboard shortcuts in the guest OS.
	//
	// HACK: disable these shortcuts, while leaving all other pieces of SDL2's
	// menu bar in-place.
	disable_SDL2_macosx_menu_bar_keyboard_shortcuts();
#endif
	
	// Any command line arguments left?
	for (int i=1; i<argc; i++) {
		if (argv[i][0] == '-') {
			fprintf(stderr, "Unrecognized option '%s'\n", argv[i]);
			usage(argv[0]);
		}
	}

#ifndef USE_SDL_VIDEO
	// Open display
	x_display = XOpenDisplay(x_display_name);
	if (x_display == NULL) {
		char str[256];
		sprintf(str, GetString(STR_NO_XSERVER_ERR), XDisplayName(x_display_name));
		ErrorAlert(str);
		goto quit;
	}

#if defined(ENABLE_XF86_DGA) && !defined(ENABLE_MON)
	// Fork out, so we can return from fullscreen mode when things get ugly
	XF86DGAForkApp(DefaultScreen(x_display));
#endif
#endif

#ifdef ENABLE_MON
	// Initialize mon
	mon_init();
#endif

  // Install signal handlers
	if (!install_signal_handlers())
		goto quit;

	// Initialize VM system
	vm_init();

	// Get system info
	get_system_info();

	// M2: virtual clock init. Must follow get_system_info() so TimebaseSpeed is final
	// (25 MHz on EMULATED_PPC; host-derived on native PowerPC builds).
	VirtClockInitHost(true);
	/* #1950 increment 2 NS_VIRT_TB=icount (default off).  After VirtClockInitHost (TimebaseSpeed
	 * is final and the clock exists) and after ns_virt_tick_init_from_env (it needs the armed
	 * counter), before the tick thread and before any guest code, so nothing has read the host
	 * TB when the timebase switches. */
	ns_virt_tb_init_from_env();
	/* #2003: the NS_DETLOG work budget needs the #1950 counter to COUNT.  Checked here, not
	 * beside NS_GUEST_CAP, because NS_GUEST_CLOCK=work (#1994) turns counting on inside
	 * VirtClockInitHost above, after NS_VIRT_TICK is resolved; both ways to count are final
	 * now, and no guest code has run.  (The work CAP needs icount itself, for its deadline
	 * poll, and is checked at its own init.) */
	ns_detlog_require_work_counter(ns_virt_tick_counting() ? 1 : 0);

	// Init system routines
	SysInit();

#ifdef ENABLE_GTK3
	if (!gui_connection) {
		// Init GTK
		app = gtk_application_new (GetString(STR_APP_ID), G_APPLICATION_FLAGS_NONE);
		g_set_prgname (GetString(STR_APP_DISPLAY_NAME));
		g_signal_connect (app, "activate", G_CALLBACK (gui_activate), NULL);
		g_signal_connect (app, "startup", G_CALLBACK (gui_startup), NULL);
		g_application_register (G_APPLICATION (app), NULL, NULL);
		ret = g_application_run (G_APPLICATION (app), argc, argv);
	}
#elif defined(ENABLE_GTK)
	if (!gui_connection) {
	// Init GTK
		gtk_set_locale();
		gtk_init(&argc, &argv);
		gui_startup();
	}
#endif

#if !EMULATED_PPC
	// Check some things
	paranoia_check();
#endif

	// Open /dev/zero
	zero_fd = open("/dev/zero", O_RDWR);
	if (zero_fd < 0) {
		sprintf(str, GetString(STR_NO_DEV_ZERO_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}

#if !(defined(__APPLE__) && defined(__x86_64__) || defined(MEM_BULK))
	// Create areas for Kernel Data
	if (!kernel_data_init())
		goto quit;
#endif
	kernel_data = (KernelData *)Mac2HostAddr(KERNEL_DATA_BASE);
	emulator_data = &kernel_data->ed;
	KernelDataAddr = KERNEL_DATA_BASE;
	D(bug("Kernel Data at %p (%08x)\n", kernel_data, KERNEL_DATA_BASE));
	D(bug("Emulator Data at %p (%08x)\n", emulator_data, KERNEL_DATA_BASE + offsetof(KernelData, ed)));
#if 0
	// Create area for DR Cache
	if (vm_mac_acquire_fixed(DR_EMULATOR_BASE, DR_EMULATOR_SIZE) < 0) {
		sprintf(str, GetString(STR_DR_EMULATOR_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
	dr_emulator_area_mapped = true;
	if (vm_mac_acquire_fixed(DR_CACHE_BASE, DR_CACHE_SIZE) < 0) {
		sprintf(str, GetString(STR_DR_CACHE_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
	dr_cache_area_mapped = true;
#if !EMULATED_PPC
	if (vm_protect((char *)DR_CACHE_BASE, DR_CACHE_SIZE, VM_PAGE_READ | VM_PAGE_WRITE | VM_PAGE_EXECUTE) < 0) {
		sprintf(str, GetString(STR_DR_CACHE_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
#endif
	DRCacheAddr = DR_CACHE_BASE;
	D(bug("DR Cache at %p\n", DRCacheAddr));
#endif
	
	// Create area for Mac RAM
	/*
	 * Behavioral oracle only (zero code imported): Ptolemy v1.0-gold
	 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
	 * product/InstallCore.swift:1190-1195) confirms retail Mac OS 9.2.2 runs
	 * >= 1024 MB and disables guest Virtual Memory at >= 1 GB.
	 */
	{
		bool small_ram_clamped = false;
		RAMSize = SheepShaverParseRamSizePref(PrefsFindInt32("ramsize"), &small_ram_clamped);
		if (small_ram_clamped) {
			WarningAlert(GetString(STR_SMALL_RAM_WARN));
		}
	}
	memory_mapped_from_zero = false;
	ram_rom_areas_contiguous = false;
#if REAL_ADDRESSING && HAVE_LINKER_SCRIPT
	if (vm_mac_acquire_fixed(0, RAMSize) == 0) {
		D(bug("Could allocate RAM from 0x0000\n"));
		RAMBase = 0;
		RAMBaseHost = Mac2HostAddr(RAMBase);
		memory_mapped_from_zero = true;
	}
#endif
	if (!memory_mapped_from_zero) {
		/* #2847 PK-2 item 5: newclassic places RAM at physical zero like the
		 * newworld product, so the PK's kernel-boundary trace and the product
		 * oracle compare by address (PK-1 diffed by value: 0x1000xxxx vs 0x000xxxxx),
		 * and so MPLibrary sees the same blue-area base it sees on the product
		 * (PK-1 run12's MPCreateArea r5=0x10000000 never occurs on the product). */
		const uint32 main_ram_base = guest_main_ram_base(MachineProfileIsNewWorld() ||
		                                                 MachineProfileIsNewClassic());
#if !defined(PAGEZERO_HACK) && !defined(MEM_BULK)
		// Create Low Memory area. Wave 0 (M5-MMU-SR-WALL-ANALYSIS §6): on the
		// newworld profile, extend it to cover the NK's low-physical descriptor
		// region (~0x200a0 lwbrx/stwx probes, second access at +0x200b0, and the
		// absolute lbz at 0x3f00) - real hardware backs this with the first 128KB
		// of DRAM. Paravirtual keeps the historical 0x3000 (ignoresegv ate these
		// accesses there; mapping them would change behavior). Single acquire:
		// page-aligned start, page-size-agnostic, no Mach overlap hazard.
		// Historical NewWorld builds needed a separate 32 MiB aperture for NK
		// descriptors and the 68k VMVectors structure. Physical-zero NewWorld RAM
		// now owns that range as part of its main allocation, so only profiles with
		// a nonzero logical RAM base acquire a separate low-memory mapping here.
		bool m18_tramp = MachineFrontierGate("NS_M18_TRAMPOLINE");   // default-ON for NewWorld (HEAVY)
		/* OldWorld loaders can leave the legacy logical-RAM window, disable DR, and
		 * use low physical RAM for both their continuation and bootstrap structures.
		 * Mapping only 0x3000 made those stores fault and get skipped, while an
		 * operand-only JIT trace misleadingly claimed the copy landed.  Keep this
		 * bounded to the first 8 MiB: it covers the measured code at 0x4000, control
		 * block at 0x408000, and stack at 0x4e0000 without importing NewWorld's much
		 * larger low-memory arena into paravirtual boots. */
		/* RAM based at physical zero already owns the low-memory aperture.  A
		 * second fixed acquire would target the same NATMEM host pages (and made
		 * the paravirtual OldWorld e2e fail before boot), even though the guest
		 * ranges are intentionally one containing the other. */
		const uint32 lowmem_size = guest_lowmem_aperture_size(
			main_ram_base, m18_tramp, MachineProfileIsNewWorld());
		if (lowmem_size != 0 && vm_mac_acquire_fixed(0, lowmem_size) < 0) {
			sprintf(str, GetString(STR_LOW_MEM_MMAP_ERR), strerror(errno));
			ErrorAlert(str);
			goto quit;
		}
		lm_area_mapped = lowmem_size != 0;
		guest_data_lowmem_size = lowmem_size;
		guest_data_lowmem_host_base =
			reinterpret_cast<uintptr_t>(vm_mac_raw_host(0));
		if (MachineProfileIsNewWorld()) {
			if (lowmem_size != 0)
				fprintf(stderr, "[WAVE0] separate low-memory aperture mapped 0x0-0x%x\n",
					lowmem_size);
			// M12: map 0xFF000000-0xFFFFFFFF so the DR emulator's sign-extended 16-bit
			// negative EAs (e.g. 0xFFFFEFD0 from 68k offset 0xEFD0) resolve to zero
			// instead of faulting. The 24-bit equivalent (0x00FFEFD0) is also zero at
			// boot time; this mapping gives the DR the same result without 24-bit aliasing.
			if (vm_mac_acquire_fixed(0xFF000000, 0x1000000) < 0)
				fprintf(stderr, "[WAVE1] WARNING: 24-bit alias map failed: %s\n", strerror(errno));
			else {
				ns_wave1_dr_alias_mapped = true;
				fprintf(stderr, "[WAVE1] 24-bit DR alias mapped 0xFF000000-0xFFFFFFFF (zero)\n");
                ns_nvram::native_wire_backing(vm_mac_raw_host(0xff000000u),0x1000000u,getpagesize());
				// All policy transitions run with execution stopped. Flush code,
				// direct entries, chains, content-reuse generation and MMIO patches.
				newsheep::core99::native_aperture().set_execution_barrier([]() -> bool {
					if (!newsheep::core99::native_engine_ownership().transition_allowed(
					        newsheep::core99::native_aperture().active())) {
						fprintf(stderr, "[CORE99-NATIVE-GUARD] policy transition refused: ownership/restoration unavailable\n");
						return false;
					}
#ifdef USE_AARCH64_JIT
					ppc_jit_aarch64_flush();
#endif
					return true;
				});
				// Attest only this successfully acquired compatibility reservation.
				// No device, protection change or enablement follows: a later explicit
				// integration must supply a chip owner and CPU-thread scalar route.
				if (!newsheep::core99::native_aperture().configure_backing(
				        reinterpret_cast<uintptr_t>(vm_mac_raw_host(0xFF000000u)),
				        0xFF000000u, 0x1000000u, getpagesize()))
					fprintf(stderr, "[CORE99] native bank backing unavailable\n");
			}
			// M62: map 0xCC000000-0xCFFFFFFF (64MB) as zero-filled anonymous so the DR
			// 68k emulator can access 68k-space slot/video addresses in this range
			// (e.g. 0xCC660000 from 9.0.1 ROM init color-table scan) without faulting.
			// On a real NewWorld Mac, this window is slot-card I/O / video aperture space;
			// zero-filled reads are safe for the portions not used by our virtual hw.
			if (vm_mac_acquire_fixed(0xCC000000, 0x4000000) < 0)
				fprintf(stderr, "[WAVE1] WARNING: 0xCC slot-space map failed: %s\n", strerror(errno));
			else
				fprintf(stderr, "[WAVE1] slot-space DR alias mapped 0xCC000000-0xCFFFFFFF (zero)\n");
		};
#endif
#if REAL_ADDRESSING
		// Allocate RAM at any address. Since ROM must be higher than RAM, allocate the RAM
		// and ROM areas contiguously, plus a little extra to allow for ROM address alignment.
		RAMBaseHost = vm_mac_acquire(RAMSize + ROM_AREA_SIZE + ROM_ALIGNMENT + SIG_STACK_SIZE);
		if (RAMBaseHost == VM_MAP_FAILED) {
			sprintf(str, GetString(STR_RAM_ROM_MMAP_ERR), strerror(errno));
			ErrorAlert(str);
			goto quit;
		}
		RAMBase = Host2MacAddr(RAMBaseHost);
		ROMBase = (RAMBase + RAMSize + ROM_ALIGNMENT -1) & -ROM_ALIGNMENT;
		ROMBaseHost = RAMBaseHost + ROMBase - RAMBase;
		ROMEnd = RAMBase + RAMSize + ROM_AREA_SIZE + ROM_ALIGNMENT;

		ram_rom_areas_contiguous = true;
#else
		if (ss_snapshot_is_restoring() &&
		    !ss_snapshot_check_ram_geometry(RAMSize, main_ram_base)) {
			ns_rpc_exit_server();
			fflush(NULL);
			_Exit(2);
		}
		if (newsheep::placement::acquire_main_ram(
		        main_ram_base, Mac2HostAddr(main_ram_base), RAMSize) < 0) {
			sprintf(str, GetString(STR_RAM_MMAP_ERR), strerror(errno));
			ErrorAlert(str);
			goto quit;
		}
		// Map a 64KB zero slop region immediately above RAM_BASE + RAMSize to absorb guest probe reads that touch the 512MB boundary (0x20000010/0x20000014) without host SIGSEGV
		vm_mac_acquire_fixed(main_ram_base + RAMSize, 0x10000);
		RAMBase = main_ram_base;
		RAMBaseHost = Mac2HostAddr(RAMBase);
		if (ss_snapshot_is_restoring() &&
		    !ss_snapshot_map_ram(RAMBaseHost, RAMSize)) {
			ns_rpc_exit_server();
			fflush(NULL);
			_Exit(2);
		}
#endif
	}
#if !EMULATED_PPC
	if (vm_protect(RAMBaseHost, RAMSize, VM_PAGE_READ | VM_PAGE_WRITE | VM_PAGE_EXECUTE) < 0) {
		sprintf(str, GetString(STR_RAM_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
#endif
	ram_area_mapped = true;
	D(bug("RAM area at %p (%08x)\n", RAMBaseHost, RAMBase));

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	/* #1151: publish the contiguous Mac OS logical view only after all physical
	 * RAM backing exists.  The view is mandatory for phys-zero Core99: falling
	 * back to physical identity would silently reintroduce the page-count/address
	 * conflation this layout is designed to remove. */
	if (MachineProfileIsNewWorld()) {
		if (!ns_m18_build_natmem_logical()) {
			fprintf(stderr, "[NW-LOGICAL] FATAL: required logical RAM alias unavailable\n");
			goto quit;
		}
	}

	// B2 HEAVY/arena step 1: alias the JIT's executable arena window over the
	// DBAT1 phys backing (lowmem 0x00f00000), so the relocated 68LC040 emulator
	// the NK writes there is host-executable via NATMEM|0x68000000.  Gated:
	// NS_M18_HEAVY_68K + newworld only — default/paravirtual/opcode-harness are
	// byte-identical (this branch is unreachable when the gate is off).
	if (MachineProfileIsNewWorld() && MachineHeavy68kEnabled()) {
		if (!ns_m18_map_arena_alias()) {
			fprintf(stderr, "[HEAVY-68K] arena alias not established — HEAVY 68k will SIGSEGV at the arena fetch\n");
		} else if (ss_snapshot_is_restoring() &&
		           !ss_snapshot_repair_arena_after_map(RAMBaseHost, RAMSize, 0x00f00000u, 0x00100000u)) {
			ns_rpc_exit_server();
			fflush(NULL);
			_Exit(2);
		}
	}
#endif

	if (RAMBase > KernelDataAddr) {
		ErrorAlert(GetString(STR_RAM_AREA_TOO_HIGH_ERR));
		goto quit;
	}
	
	// Create area for Mac ROM
	if (!ram_rom_areas_contiguous) {
		if (vm_mac_acquire_fixed(ROM_BASE, ROM_AREA_SIZE + SIG_STACK_SIZE) < 0) {
			sprintf(str, GetString(STR_ROM_MMAP_ERR), strerror(errno));
			ErrorAlert(str);
			goto quit;
		}
		ROMBase = ROM_BASE;
		ROMBaseHost = Mac2HostAddr(ROMBase);
		ROMEnd = ROMBase + ROM_AREA_SIZE;
	}
#if !EMULATED_PPC
	if (vm_protect(ROMBaseHost, ROM_AREA_SIZE, VM_PAGE_READ | VM_PAGE_WRITE | VM_PAGE_EXECUTE) < 0) {
		sprintf(str, GetString(STR_ROM_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
#endif
	rom_area_mapped = true;
	D(bug("ROM area at %p (%08x)\n", ROMBaseHost, ROMBase));

#if EMULATED_PPC
	/* The canonical data-MMU backend cannot infer physical backing from
	 * RAMBase: NewWorld owns a distinct low-physical mapping and a main-RAM
	 * mapping with a real gap between them. Register only successfully acquired
	 * extents, once, before CPU execution. A failed registration leaves the
	 * request-only facade unavailable; no production route calls it yet. */
	{
		using namespace newsheep::nkdr::internal;
		GuestDataMmuPhysicalGeometry geometry;
		if (guest_data_lowmem_size != 0) {
			geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
				0, guest_data_lowmem_size, guest_data_lowmem_host_base);
		}
		geometry.ram[geometry.ram_count++] = GuestDataMmuPhysicalExtent(
			RAMBase, RAMSize, reinterpret_cast<uintptr_t>(RAMBaseHost));
		geometry.rom = GuestDataMmuPhysicalExtent(
			ROMBase, ROM_AREA_SIZE, reinterpret_cast<uintptr_t>(ROMBaseHost));
		if (!guest_data_mmu_live_register_geometry(geometry))
			fprintf(stderr, "[DATA-MMU] physical geometry registration rejected; live facade disabled\n");
	}
#endif

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
	// B2 HEAVY/arena step 4 (W1): build NATMEM_EMU now that lowmem+KDP/EDP+arena+ROM
	// are all mapped — the emulator's data base whose [0..0x3000] is a 68k-low-mem page
	// distinct from the PPC vector page at phys 0 (resolves the illegal-instruction
	// storm).  Gated NS_M18_HEAVY_68K + newworld; default/paravirtual byte-identical.
	if (MachineProfileIsNewWorld() && MachineHeavy68kEnabled()) {
		if (!ns_m18_build_natmem_emu())
			fprintf(stderr, "[HEAVY-68K] NATMEM_EMU not built — HEAVY 68k low-mem will collide with the PPC vector page\n");
	}
#endif

	// M11: framebuffer aperture. The production NewSheep display retains its
	// 16 MiB fixed BAR0 at 0x81000000. The default-off ATI experiment instead
	// maps the measured Rage128 family: one 64 MiB BAR0 containing two 32 MiB
	// aliases of the same VRAM, with scanout at APER1+0x8000.
	// NewWorld profile only; gate NS_M11_FB=1 (default OFF) or the native display.
	//
	// Loud mode (NS_M11_FB_LOUD=1): skip vm_mac_acquire_fixed so the aperture
	// stays unmapped.  Guest accesses then fault into the MMIO_TRAPPED loud-stub
	// (registered in the MachineUsesMMIOBus block below) which logs [FB-TOUCH].
	// Quiet mode (NS_M11_FB alone): real RAM mapped here; SDL reads fb_host_ptr.
	{
		const char *env = getenv("NS_M11_FB");
		display_device_on = MachineProfileIsNewWorld() &&
		                    MachineNativeDisplayEnabled();
		ati_apertures_on = display_device_on && MachineAtiAperturesEnabled();
		ati_agp_topology_on = MachineProfileIsNewWorld() &&
		                      MachineAtiAgpTopologyEnabled();
		/* 0x82000000 is ATI APER1. Registering NSDP there would make one guest
		 * address claim to be both VRAM and a synthetic interrupt device. */
		display_control_on = display_device_on && !ati_apertures_on;
		/* #681 RESEARCH INTERVENTION, default OFF: NS_M18_NO_DISPLAY_VBL=1
		 * suppresses the synthetic NSDisplay 60Hz VBL on an arm that HAS one.
		 *
		 * Round 49 established the mechanism in code -- this very line is why the
		 * ATI arm has no display VBL timer -- and the rate matches (7495 ~ 60Hz on
		 * the control, 431 on ATI). But mechanism plus correlation is not
		 * causation. The clean test runs the REVERSE direction: take the tick away
		 * from the arm whose cursor works. If that cursor freezes, causality is
		 * proved without needing the ATI IRQ path (which currently breaks the
		 * boot) to work first.
		 *
		 * ⚠ Applied HERE, at the single point display_control_on is computed,
		 * because there are TWO timer-creation sites (the second one is what
		 * actually runs on this arm) -- a first attempt guarded only one of them
		 * and silently did nothing. The [DISPLAY-VBL] line is what caught it. */
		if (display_control_on && MachineEnvFlag("NS_M18_NO_DISPLAY_VBL")) {
			display_control_on = false;
			fprintf(stderr, "[DISPLAY-VBL] SUPPRESSED by NS_M18_NO_DISPLAY_VBL "
			        "(research: does removing the 60Hz tick freeze a working "
			        "cursor?)\n");
			fflush(stderr);
		}
		if (((env && env[0] && env[0] != '0') || display_device_on) &&
		    MachineProfileIsNewWorld()) {
			ns_m11_fb = true;
			fb_aperture_base = ati_apertures_on
			    ? PCI_ATI_DISPLAY_BAR0_BASE : PCI_DISPLAY_BAR0_BASE;
			fb_aperture_size = ati_apertures_on
			    ? (MachineAtiR100IdentityEnabled()
			       ? PCI_ATI_R100_BAR0_SIZE : PCI_ATI_DISPLAY_BAR0_SIZE)
			    : PCI_DISPLAY_BAR0_SIZE;
			fb_scanout_base = ati_apertures_on
			    ? (MachineAtiR100IdentityEnabled()
			       ? PCI_ATI_R100_SCREEN_BASE : PCI_ATI_DISPLAY_SCREEN_BASE)
			    : fb_aperture_base;
			const char *loud_env = getenv("NS_M11_FB_LOUD");
			bool loud = loud_env && loud_env[0] && loud_env[0] != '0';
			if (loud && ati_apertures_on) {
				fprintf(stderr,
				        "[ATI-APER] FATAL: NS_M11_FB_LOUD cannot provide the "
				        "shared VRAM aliases required by NS_M18_ATI_APERTURES\n");
				goto quit;
			}
			if (!loud) {
				bool mapped = false;
				if (ati_apertures_on) {
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
					mapped = ns_map_ati_framebuffer_aliases();
#else
					fprintf(stderr,
					        "[ATI-APER] FATAL: shared fixed aliases are not "
					        "implemented on this host\n");
#endif
					fb_aperture_alias_views = mapped;
				} else {
					mapped = vm_mac_acquire_fixed(
					    fb_aperture_base, fb_aperture_size) == 0;
				}
				if (!mapped) {
					if (!ati_apertures_on)
						fprintf(stderr, "[M11-FB] FATAL: cannot map framebuffer aperture at 0x%08x (%s)\n",
						        fb_aperture_base, strerror(errno));
					goto quit;
				}
				fb_aperture_mapped = true;
				if (ati_apertures_on)
					ati_display_bar0_host_base =
					    (uint8_t *)Mac2HostAddr(PCI_ATI_DISPLAY_BAR0_BASE);
#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
				// Only the Mach implementation can create and prove the two
				// shared-backing aperture aliases; other hosts reject this arm above.
				if (ati_apertures_on &&
				    !ns_verify_ati_framebuffer_aliases())
					goto quit;
				/*
				 * NATMEM_EMU is snapshotted before this late PCI aperture is
				 * mapped.  The 68k DR therefore needs the same shared-backing
				 * top-up as other post-snapshot regions; otherwise genuine
				 * QuickDraw/COFB writes fault in the emulator-only address view
				 * even though native PPC and SDL can see BAR0.
				 */
				uint64 mirrored;
				uint64 mirror_expected;
				if (ati_apertures_on &&
				    MachineAtiR100IdentityEnabled()) {
					/* QD's populated 32 MiB portions are non-contiguous:
					 * APER0 low and APER1 low. Mirror those two ranges rather
					 * than manufacturing backing for the empty upper halves. */
					mirrored = ns_m18_natmem_emu_topup(
					    PCI_ATI_DISPLAY_BAR0_BASE,
					    PCI_ATI_DISPLAY_BAR0_BASE + PCI_ATI_R100_VRAM_SIZE);
					mirrored += ns_m18_natmem_emu_topup(
					    PCI_ATI_R100_APER1_BASE,
					    PCI_ATI_R100_APER1_BASE + PCI_ATI_R100_VRAM_SIZE);
					mirror_expected = 2ull * PCI_ATI_R100_VRAM_SIZE;
				} else {
					mirrored = ns_m18_natmem_emu_topup(
					    fb_aperture_base,
					    fb_aperture_base + fb_aperture_size);
					mirror_expected = fb_aperture_size;
				}
				/* A partial direct-addressing mirror would let native PPC/SDL and
				 * the 68k emulator observe different VRAM. HEAVY is the only mode
				 * with NATMEM_EMU, so require its entire BAR0 or stop before boot. */
				if (ati_apertures_on && ns_m18_natmem_emu_base &&
				    mirrored != mirror_expected) {
					fprintf(stderr,
					        "[ATI-APER] FATAL: NATMEM_EMU mirrored 0x%llx "
					        "of populated aperture bytes 0x%llx\n",
					        (unsigned long long)mirrored,
					        (unsigned long long)mirror_expected);
					goto quit;
				}
#endif
				fprintf(stderr,
				        "[M11-FB] aperture mapped: BAR0=0x%08x+0x%x "
				        "scanout=0x%08x (%s, quiet)\n",
				        fb_aperture_base, fb_aperture_size,
				        fb_scanout_base,
				        ati_apertures_on ? "ATI shared APER0/APER1"
				                           : "NewSheep display");
			} else {
				fprintf(stderr, "[M11-FB] aperture NOT mapped (loud mode: faults -> [FB-TOUCH])\n");
			}
		}
	}

	// M2: event scheduler + pump. Needed by the VIA timers (any bus config) and by
	// the DEC eager-expiry (newworld). Paravirtual default: none of this starts.
	if (MachineUsesMMIOBus() || MachineProfileIsNewWorld()) {
		g_event_sched = new EventScheduler();
		g_event_sched->set_clock_source([]() { return VirtClockNowNS(&g_virt_clock); });
		g_event_sched->set_time_scale(g_time_scale);
		/* #2000: armed, a queue change must also reach the CPU thread, which owns the work
		 * deadline (icount mode); ve_sched_notify still kicks the pump. */
		if (ns_virt_events_armed())
			g_event_sched->set_queue_changed_hook(ve_sched_notify);
		else
			g_event_sched->set_queue_changed_hook(sched_pump_kick);
		g_virt_clock.on_dec_write = vclk_dec_arm;
		g_virt_clock.cb_opaque = NULL;
		if (!ss_snapshot_is_restoring()) {
			if (pthread_create(&sched_pump_thread, NULL, sched_pump_main, NULL) != 0) {
				fprintf(stderr, "[ESCHED] FATAL: cannot start scheduler pump thread\n");
				QuitEmulator();
			}
			sched_pump_started = true;
			atexit(vclk_dump_stats_atexit);   // registered BEFORE stop => runs AFTER it (LIFO)
			atexit(sched_pump_stop);
			fprintf(stderr, "[ESCHED] event scheduler pump running (cap 10ms)\n");
		}
	}

	// #2847 PK-1: newclassic registers no device model, only the receipted
	// mac-io latch region (machine/pseudo_kernel.cpp PkRegisterDevices).
	if (MachineProfileIsNewClassic() && !PkRegisterDevices())
		QuitEmulator();
	ns_newworld_bringup_bus(display_device_on, ati_apertures_on,
	                        ati_agp_topology_on, display_control_on);
	ns_newworld_post_bus_setup();

	if (RAMBase > ROMBase) {
		ErrorAlert(GetString(STR_RAM_HIGHER_THAN_ROM_ERR));
		goto quit;
	}

	// Create area for SheepShaver data
	if (!SheepMem::Init()) {
		sprintf(str, GetString(STR_SHEEP_MEM_MMAP_ERR), strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
	
	// Load Mac ROM
	if (!load_mac_rom())
		goto quit;

	// Initialize everything
	if (!InitAll(vmdir)) {
		const char *rom_compat_parity = getenv("NS_ROM_COMPAT_PARITY");
		if (rom_compat_parity != NULL && *rom_compat_parity != '\0') {
			emit_config_fingerprint();
			const RomCompatParityProbeStatus status =
				RomCompatParityProbeStatusValue();
			const char *verdict = "inconclusive";
			int exit_status = 4;
			if (status == ROM_COMPAT_PARITY_FAILED) {
				verdict = "failed";
				exit_status = 3;
			} else if (status == ROM_COMPAT_PARITY_REJECTED) {
				verdict = "rejected";
				exit_status = 5;
			}
			fprintf(stderr, "[ROM-COMPAT-PARITY] diagnostic %s; "
			        "exiting before guest execution\n",
			        verdict);
			/* A refused/failed pre-guest diagnostic has not established the
			 * lifecycle state assumed by the normal Quit()/atexit chain. Clean
			 * the already-live RPC endpoint, then use the Truth-Protocol status. */
			ns_rpc_exit_server();
			fflush(NULL);
			_Exit(exit_status);
		}
		if (RomCompatLaunchRefused()) {
			fprintf(stderr,
			        "[ROM-COMPAT-ADMISSION] research identity rejected; "
			        "exiting before guest execution\n");
			/* PatchROM refused before mutation and guest execution. The normal
			 * Quit()/atexit chain assumes a completed InitAll(), so use the same
			 * bounded pre-guest exit seam as the parity diagnostic. */
			ns_rpc_exit_server();
			fflush(NULL);
			_Exit(5);
		}
		goto quit;
	}
	D(bug("Initialization complete\n"));
	/* #2871: PatchROM has bound the ROM identity; settle the system architecture before
	 * the first guest instruction (see ns_architecture_finalize). */
	ns_architecture_finalize();
	if (ss_snapshot_is_restoring() && !ss_snapshot_verify_runtime_compat()) {
		ns_rpc_exit_server();
		fflush(NULL);
		_Exit(2);
	}
	if (ns_wp3_edp_one_page() && !ns_edp_redirect_arm_stage6())
		exit(78);
	emit_config_fingerprint();
	if (MachineEnvFlag("NS_TEST_VDE_RECONNECT")) {
		// Harness-only, before emul_func(): exercise the production VDE connection
		// owner without forging or attributing a single packet to the guest.
		const bool recovered = EtherVdeReconnectProbe(30000);
		EtherExit();
		ns_rpc_exit_server();
		fflush(NULL);
		_Exit(recovered ? 0 : 6);
	}
	if (RomCompatParityProbeCompleted()) {
		fprintf(stderr,
		        "[ROM-COMPAT-PARITY] diagnostic complete; exiting before guest execution\n");
		/* The normal Quit()/atexit chain assumes init_emul_ppc() and guest
		 * execution have happened. Clean the already-live RPC endpoint, flush
		 * the measured verdict, and skip only the inapplicable guest teardown. */
		ns_rpc_exit_server();
		fflush(NULL);
		_Exit(0);
	}

	// Clear caches (as we loaded and patched code) and write protect ROM
#if !EMULATED_PPC
	flush_icache_range(ROMBase, ROMBase + ROM_AREA_SIZE);
	vm_protect(ROMBaseHost, ROM_AREA_SIZE, VM_PAGE_READ | VM_PAGE_EXECUTE);
#else
	/* EMULATED_PPC reads guest ROM bytes as data only (compiled code executes
	 * from MAP_JIT). Hardened Runtime allow-jit-only SIGKILLs non-MAP_JIT
	 * VM_PAGE_EXECUTE pages on first fault (matches main_windows.cpp). */
	vm_protect(ROMBaseHost, ROM_AREA_SIZE, VM_PAGE_READ);
#endif

	if (!ss_snapshot_is_restoring()) {
		// Start 60Hz thread
		tick_thread_cancel.store(false, std::memory_order_release);
		/* #1151: register the tick-health receipt BEFORE the thread exists, so a run
		 * whose tick thread never woke still PRINTS -- as NON-MEASUREMENT, which is a
		 * different rendering from a healthy zero AND from a binary that predates the
		 * instrument (no line at all).  Three states, never two. */
		atexit(tick_health_atexit);
		tick_thread_active = (pthread_create(&tick_thread, NULL, tick_func, NULL) == 0);
		D(bug("Tick thread installed (%ld)\n", tick_thread));
		if (g_cpu_pace_pct.load(std::memory_order_acquire) < 100) {
			pthread_once(&g_cpu_pace_cv_once, cpu_pace_init_cv_once);
			pthread_mutex_lock(&g_cpu_pace_mtx);
			ns_cpu_pace_ensure_thread_started_locked();
			pthread_mutex_unlock(&g_cpu_pace_mtx);
		}

		// Start NVRAM watchdog thread
		memcpy(last_xpram, XPRAM, XPRAM_SIZE);
		nvram_thread_cancel.store(false, std::memory_order_release);
		nvram_thread_active = (pthread_create(&nvram_thread, NULL, nvram_func, NULL) == 0);
		D(bug("NVRAM thread installed (%ld)\n", nvram_thread));
	}

#if !EMULATED_PPC
	// Install SIGILL handler
	sigemptyset(&sigill_action.sa_mask);	// Block interrupts during ILL handling
	sigaddset(&sigill_action.sa_mask, SIGUSR2);
	sigill_action.sa_sigaction = sigill_handler;
	sigill_action.sa_flags = SA_ONSTACK | SA_SIGINFO;
#ifdef HAVE_SIGNAL_SA_RESTORER
	sigill_action.sa_restorer = NULL;
#endif
	if (sigaction(SIGILL, &sigill_action, NULL) < 0) {
		sprintf(str, GetString(STR_SIG_INSTALL_ERR), "SIGILL", strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
#endif

#if !EMULATED_PPC
	// Install interrupt signal handler
	sigemptyset(&sigusr2_action.sa_mask);
	sigusr2_action.sa_sigaction = sigusr2_handler_init;
	sigusr2_action.sa_flags = SA_ONSTACK | SA_RESTART | SA_SIGINFO;
#ifdef HAVE_SIGNAL_SA_RESTORER
	sigusr2_action.sa_restorer = NULL;
#endif
	if (sigaction(SIGUSR2, &sigusr2_action, NULL) < 0) {
		sprintf(str, GetString(STR_SIG_INSTALL_ERR), "SIGUSR2", strerror(errno));
		ErrorAlert(str);
		goto quit;
	}
#endif

#if defined(USE_SDL_VIDEO) && SDL_VERSION_ATLEAST(3, 0, 0)
	{
		// Keep thread 0 pumping Cocoa/SDL3 events + SDL_RunOnMainThread callbacks while
		// PPC guest execution runs on a dedicated worker thread with an 8 MiB stack
		// (macOS non-main threads default to 512 KiB).
		PpcCpuThreadContext cpu_ctx;
		pthread_attr_t cpu_attr;
		pthread_t cpu_thread;
		bool spawned = false;
		SDLVideoSetMainLoopActive(true);
		if (pthread_attr_init(&cpu_attr) == 0) {
			(void)pthread_attr_setstacksize(&cpu_attr, 8 * 1024 * 1024);
			spawned = (pthread_create(&cpu_thread, &cpu_attr, ppc_cpu_thread_entry, &cpu_ctx) == 0);
			pthread_attr_destroy(&cpu_attr);
		}
		if (spawned) {
			SDLVideoRunMainLoopUntil(ppc_cpu_thread_is_done, &cpu_ctx);
			if (!cpu_ctx.done.load(std::memory_order_acquire)) {
				// An off-thread QuitEmulator() / QuitEmulatorFatalFault() claimed
				// Quit() and aborted the main loop before VideoExit() / PrefsExit().
				// That thread owns exit(); park thread 0 so it neither enters Quit()
				// concurrently nor joins a fault-suspended PPC thread.
				SDLVideoSetMainLoopActive(false);
				ns_term_dump_drain_controller().park_until_process_exit();
				return 0;
			}
			pthread_join(cpu_thread, NULL);
			SDLVideoSetMainLoopActive(false);
		} else {
			fprintf(stderr, "[CPU-THREAD] WARNING pthread_create failed (%s); falling back to inline main thread\n",
			        strerror(errno));
			SDLVideoSetMainLoopActive(false);
			run_ppc_cpu_on_current_thread(false);
		}
	}
#else
	run_ppc_cpu_on_current_thread(false);
#endif

quit:
	Quit();
	return 0;
}


/*
 *  Cleanup and quit
 */


#if !defined(__APPLE__) || !defined(__x86_64__)
/*
 *  Initialize Kernel Data segments
 */

static bool kernel_data_init(void)
{
	int error_string = STR_KD_SHMGET_ERR;
	uint32 kernel_area_size = (KERNEL_AREA_SIZE + SHMLBA - 1) & -SHMLBA;
	int kernel_area = shmget(IPC_PRIVATE, kernel_area_size, 0600);
	if (kernel_area != -1) {
		/* #2847 PK-1: newclassic gives LA_InfoRecord (0x5fffe000) its OWN page.
		 * The shared alias is SheepShaver's patched-NK layout; with no NK the
		 * public InfoRecord page and the KDP are distinct records, and aliasing
		 * them made SystemInfo (IRP+0xdc0) collide with NanoKernelInfo
		 * (KDP+0xdc0) and HWInfo (IRP+0xf00) with ProcessorInfo (KDP+0xf20). */
		const bool pk_separate_irp = MachineProfileIsNewClassic();
		bool mapped =
			shm_map_address(kernel_area, KERNEL_DATA_BASE & -SHMLBA) &&
			(pk_separate_irp
			     ? vm_acquire_fixed(Mac2HostAddr(KERNEL_DATA2_BASE & -SHMLBA), kernel_area_size) == 0
			     : shm_map_address(kernel_area, KERNEL_DATA2_BASE & -SHMLBA));
		if (pk_separate_irp)
			fprintf(stderr, "[PK] InfoRecord page %08x mapped SEPARATELY from KDP %08x (no alias)\n",
			        (uint32)KERNEL_DATA2_BASE, (uint32)KERNEL_DATA_BASE);

		// Mark the shared memory segment for removal. This is safe to do
		// because the deletion is not performed while the memory is still
		// mapped and so will only be done once the process exits.
		shmctl(kernel_area, IPC_RMID, NULL);
		if (mapped)
			return true;

		error_string = STR_KD_SHMAT_ERR;
	}

	char str[256];
	sprintf(str, GetString(error_string), strerror(errno));
	ErrorAlert(str);
	return false;
}

/*
 *  Maps the memory identified by kernel_area at the specified addr
 */

static bool shm_map_address(int kernel_area, uint32 addr)
{
	void *kernel_addr = Mac2HostAddr(addr);
	return shmat(kernel_area, kernel_addr, 0) == kernel_addr;
}
#endif  // !defined(__APPLE__) || !defined(__x86_64__)

