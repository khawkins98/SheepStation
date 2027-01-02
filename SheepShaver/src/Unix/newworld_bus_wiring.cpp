/*
 *  newworld_bus_wiring.cpp - NewWorldMachine ownership, MMIO bus wiring & adapters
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
#include "ata_image_open.h"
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
#include "newworld_bus_wiring.h"
#include "ati_pm4_runtime.h"
#include "machine_restart.h"
#include "unix_lifecycle.h"

#include "vm_guest_buffer.h"
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea);
extern "C" bool ns_m18_bootstate_write32(uint32_t ea, uint32_t val);
extern "C" uint32_t SheepGetLiveKDPBase(void);
extern "C" void ns_request_cpu_exec_return(void);
extern bool NsIiBootDiskHleArmed(void);

static std::atomic<uint64_t> ns_console_system_reads{0};
static std::atomic<uint64_t> ns_console_system_writes{0};
static std::atomic<uint64_t> ns_console_exchange_reads{0};
static std::atomic<uint64_t> ns_console_exchange_writes{0};
static std::atomic<uint64_t> ns_console_shared_optical_reads{0};
static std::atomic<uint64_t> ns_console_standalone_optical_reads{0};
static std::atomic<uint64_t> ns_console_shared_guest_ejects{0};
static std::atomic<uint64_t> ns_console_standalone_guest_ejects{0};

void ns_console_get_stats_snapshot(NSConsoleStatsSnapshot *out) {
	if (!out) return;
	out->system_reads = ns_console_system_reads.load(std::memory_order_relaxed);
	out->system_writes = ns_console_system_writes.load(std::memory_order_relaxed);
	out->exchange_reads = ns_console_exchange_reads.load(std::memory_order_relaxed);
	out->exchange_writes = ns_console_exchange_writes.load(std::memory_order_relaxed);
	out->shared_optical_reads = ns_console_shared_optical_reads.load(std::memory_order_relaxed);
	out->standalone_optical_reads = ns_console_standalone_optical_reads.load(std::memory_order_relaxed);
	out->shared_guest_ejects = ns_console_shared_guest_ejects.load(std::memory_order_relaxed);
	out->standalone_guest_ejects = ns_console_standalone_guest_ejects.load(std::memory_order_relaxed);
}

extern "C" void ns_m18_zone_dump_now(void);   // #82: zone/tree dump on the fatal path

// --- Machine Layer M1: MMIO bus helpers (MACHINE-LAYER-PLAN.md §2b; CORE99 §4 fence) ---

// MacIO addresses with no device model yet (CORE99-MACHINE-DESCRIPTION §4 fence).
//
// M6a Wave 2 fence-policy change (2026-06-11): M1 shipped these as abort-loudly
// stubs to prevent silent drift. The fence has now served its purpose — the
// newworld 68k boot's device-init walk PROVABLY probes unmodeled sub-blocks
// (first observed: read8 of 0xF3018040, IDE at +0x18000 per the Core99 map) —
// so per the fence's own evidence-driven rule the minimal honest model is
// ABSENT-HARDWARE (open-bus) semantics:
//   reads  -> all-ones for the access width (0xFF/0xFFFF/0xFFFFFFFF — what an
//             empty IDE/SCSI bus reads back on real hardware);
//   writes -> ignored;
//   telemetry -> region stats count every access (unchanged); the FIRST touch
//             of each 0x1000-aligned sub-block logs one stderr line.
// NS_MMIO_STRICT=1 (resolved once at bus bring-up) restores the M1 abort-loudly
// contract as a knob. Decision made by the orchestrator under night
// authorization; recorded in CORE99-MACHINE-DESCRIPTION §4, pending user
// ratification. Modeled regions (SCC, VIA) are unaffected.
//
// §2g tension (documented, not resolved): these handlers can run on the Mach
// exception-handler thread, where §2g forbids stdio. The M1 stub already
// fprintf'd from that context (tolerable because it abort()ed immediately);
// the first-touch line keeps that existing pattern because it is strictly
// bounded (<=128 lines per process lifetime, in practice 1-2) — unlike the VIA
// Cuda warning there is no latch/drain seam here. If this ever deadlocks in
// practice, convert to the VIA latch pattern (drained in mmio_dump_stats_atexit).
static bool mmio_strict = false;   // set once in the bring-up block below

static void mmio_stub_first_touch(uint32_t addr, const char *what, unsigned size)
{
	// 128 sub-blocks of 0x1000 cover the 0x80000 MacIO container. Guarded by
	// the macio-stub region lock (device callbacks run under it), so plain
	// non-atomic words are race-free.
	static uint32_t touched[4];   // 128-bit once-per-sub-block bitmap
	uint32_t idx = (addr - 0xF3000000u) >> 12;
	if (idx >= 128) idx = 127;    // defensive clamp; the bus only routes the container
	if (touched[idx >> 5] & (1u << (idx & 31))) return;
	touched[idx >> 5] |= 1u << (idx & 31);
	fprintf(stderr, "[MMIO] macio-stub: first touch of unmodeled sub-block 0x%08x "
	        "(%s%u) - absent-device semantics (NS_MMIO_STRICT=1 restores abort)\n",
	        0xF3000000u + (idx << 12), what, size * 8);
}

static uint64_t mmio_stub_read(void *, uint32_t addr, unsigned size)
{
	if (mmio_strict) {
		fprintf(stderr, "[MMIO] FATAL: read%u from unmodeled MacIO address 0x%08x "
		        "(CORE99-MACHINE-DESCRIPTION §4 fence; NS_MMIO_STRICT=1)\n", size * 8, addr);
		abort();
	}
	mmio_stub_first_touch(addr, "read", size);
	// Open-bus/absent-device: all-ones for the access width.
	return (size >= 8) ? ~0ull : ((1ull << (size * 8)) - 1);
}
static void mmio_stub_write(void *, uint32_t addr, unsigned size, uint64_t v)
{
	if (mmio_strict) {
		fprintf(stderr, "[MMIO] FATAL: write%u of 0x%llx to unmodeled MacIO address 0x%08x "
		        "(CORE99-MACHINE-DESCRIPTION §4 fence; NS_MMIO_STRICT=1)\n",
		        size * 8, (unsigned long long)v, addr);
		abort();
	}
	mmio_stub_first_touch(addr, "write", size);
	// Absent device: write ignored (region stats still count it).
}

NewWorldMachine newworld_machine;

// Query the attached backend on the emulation thread. The configured image
// pathname can be stale and is never part of a guest response.
uint64_t ns_station_ata_capacity(bool *writable)
{
    const NewWorldBackendInfo disk = newworld_machine.AtaBackendInfo();
    *writable = disk.open && !disk.read_only;
    if (!disk.open || !disk.unit_bytes || disk.unit_count > UINT64_MAX / disk.unit_bytes)
        return 0;
    return disk.unit_count * disk.unit_bytes;
}

static void vm_sleep_pmu_resync_locked(void *)
{
	PmuResyncRTC(&newworld_machine.pmu());
}

void vm_sleep_pmu_resync_if_needed(void)
{
	if (MachineProfileIsNewWorld() && newworld_machine.use_pmu()) {
		MMIOBusWithRegion(newworld_machine.via().base, vm_sleep_pmu_resync_locked, NULL);
	}
}

// --- Wave-2 W2-3: OpenPIC bus wiring (env-gated NS_NW_PIC, default OFF) -------
// Plan: docs/archive/2026-06/superpowers/plans/2026-06-11-wave2-interrupt-chain.md Task W2-3.
bool nw_pic_on = false;        // resolved once at bus bring-up
bool nw_pic_force = false;     // [DIAG-FORCED] knob (NS_NW_PIC_FORCE=1)
bool nw_pic_vwin_on = false;   // #137/#138 vwin sync (NS_M18_PIC_VWIN=1, default OFF)
/* The virtual-window delta cache mirrors guest RAM into the OpenPIC model.
 * OpenPICReset clears the model but guest generation 2 may author the same
 * register values as generation 1, so value comparison alone cannot detect
 * that they must be replayed. */
std::atomic<uint32_t> nw_pic_vwin_epoch(0);
std::atomic<bool> nw_pic_vwin_seed_baseline(false);

/* #1128 stall snapshot for source 0x19. This is observation-only and may run
 * from the scheduler thread while the CPU owns the PIC; individual fields are
 * therefore a boundary sample, not a synchronized transaction. Packing keeps
 * the machine module independent of frontend storage and prevents a missing
 * CPU latch from being mistaken for a missing VIA->PIC assertion. */
extern "C" uint32_t ns_m18_pic_cuda_state(void)
{
	const unsigned n = OPENPIC_IRQ_VIA_CUDA;
	const uint32_t ivpr = newworld_machine.openpic().ivpr[n];
	return (newworld_machine.openpic().pending[n] ? 1u : 0u) |
	       ((newworld_machine.openpic().raised_bits >> n) & 1u) << 1 |
	       ((newworld_machine.openpic().servicing_bits >> n) & 1u) << 2 |
	       (newworld_machine.openpic().out_asserted ? 1u : 0u) << 3 |
	       ((ivpr & OPENPIC_IVPR_MASK) ? 1u : 0u) << 4 |
	       ((ivpr & OPENPIC_IVPR_ACTIVITY) ? 1u : 0u) << 5 |
	       ((newworld_machine.openpic().idr[n] & 1u) ? 1u : 0u) << 6 |
	       ((uint32_t)newworld_machine.openpic().ctpr & 0x0fu) << 8 |
	       ((ivpr & OPENPIC_IVPR_PRIO_MASK) >> OPENPIC_IVPR_PRIO_SHIFT) << 16;
}

extern "C" uint32_t ns_m18_pic_arb_state(void)
{
	auto highest = [](uint64_t bits, unsigned *irq_out, unsigned *prio_out) {
		unsigned best_irq = 0xffu, best_prio = 0u;
		for (unsigned n = 0; n < OPENPIC_NUM_SRC; ++n) {
			if (((bits >> n) & 1u) == 0)
				continue;
			const unsigned prio = (newworld_machine.openpic().ivpr[n] & OPENPIC_IVPR_PRIO_MASK) >>
			                      OPENPIC_IVPR_PRIO_SHIFT;
			if (best_irq == 0xffu || prio > best_prio) {
				best_irq = n;
				best_prio = prio;
			}
		}
		*irq_out = best_irq;
		*prio_out = best_prio;
	};
	unsigned raised_irq, raised_prio, service_irq, service_prio;
	highest(newworld_machine.openpic().raised_bits, &raised_irq, &raised_prio);
	highest(newworld_machine.openpic().servicing_bits, &service_irq, &service_prio);
	return (raised_irq & 0xffu) | ((raised_prio & 0x0fu) << 8) |
	       ((service_irq & 0xffu) << 16) | ((service_prio & 0x0fu) << 24);
}

// --- #194 S1: polled-PIO IDE/ATA transport (env-gated NS_M18_DEV_ATA, default OFF).
// Device-only slice: the model is placed on the bus at ATA_CORE99_BASE when armed,
// but nothing points the ROM/OF-CI at it yet (that boot-sequence coupling is S3).
// Gated OFF => a normal boot never registers the region and is byte-identical.
bool ata_on = false;           // resolved once at bus bring-up
bool awacs_on = false;         // resolved once at bus bring-up
/* #3218 review (the `sc` gap): NS_EXC_RATE_SAMPLE=1 (default off) prints, at most once per host
 * second, the cumulative delivered exceptions, ATA sectors written and guest-clock nap time with a
 * host time stamp, so a copy window can be cut exactly from the boot log instead of from heartbeats.
 * WHY (technical): [HB] lines carry no sector count and print every 10 s to 1 min, which cannot
 * resolve a 2% difference in `sc` per sector between two arms.  t_ns is clock_gettime_nsec_np(
 * CLOCK_UPTIME_RAW), the mach_absolute_time clock Python's time.monotonic_ns() reads on macOS, i.e.
 * the clock of the install runner's copy-phase startHostNs/endHostNs.  WHY (plain): write down the
 * counters every second so two runs can be compared over exactly the same stretch of work.
 * Called from the CPU thread's 4096-C-dispatch cadence (ppc-cpu.cpp), so the spacing is >= 1 s and
 * stretches when the CPU thread dispatches nothing; each line carries its own time.  Printing only:
 * no guest-visible effect.  What it does NOT establish: the counts inside a second. */
extern "C" void SheepExcDeliveredCounts(uint64_t out[4]);
extern "C" void ns_exc_rate_sample(void)
{
	static int armed = -1;
	static uint64_t last_ns = 0;
	if (__builtin_expect(armed < 0, 0)) {
		const char *e = getenv("NS_EXC_RATE_SAMPLE");
		armed = (e && strcmp(e, "1") == 0) ? 1 : 0;
		if (armed)
			fprintf(stderr, "[EXC-RATE] ARMED (NS_EXC_RATE_SAMPLE=1, #3218 review): cumulative "
			        "dec/sc/program/ext, sec_wr, nap_s at most once per host second; t_ns = CLOCK_UPTIME_RAW\n");
	}
	if (!armed)
		return;
	const uint64_t now = ns_uptime_nsec();
	if (last_ns && now - last_ns < 1000000000ull)
		return;
	last_ns = now;
	uint64_t c[4];
	SheepExcDeliveredCounts(c);
	double nap_s = -1.0, guest_s = -1.0;
	if (ns_guest_clock_armed()) {
		GuestClockReport r;
		GuestClockSnapshot(&g_gclk, gclk_wall_ns_pub(), &r);
		nap_s = r.nap_s;
		guest_s = r.guest_s;
	}
	fprintf(stderr, "[EXC-RATE] t_ns=%llu dec=%llu sc=%llu program=%llu ext=%llu sec_wr=%llu nap_s=%.3f guest_s=%.3f\n",
	        (unsigned long long)now, (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
	        (unsigned long long)c[3], (unsigned long long)newworld_machine.ata().sectors_written, nap_s, guest_s);
}
bool atapi_on = false;         // standalone topology; resolved with ATA

/* #536 phase-local semantic ledger. CPU time, KCall counts, and ATA telemetry
 * are cumulative and capture-only, so START snapshots them and STOP freezes
 * deltas at the exact same emulation-thread block boundaries as the JIT/CPU
 * ledgers. No command, sector, timing register, or guest-visible state is read
 * or changed by these hooks.
 * The JIT publishes its frozen state with release/acquire ordering before an RPC
 * or atexit reader consumes this plain snapshot. */
static NsPhasePlatformSnapshot ns_phase_ata_start;
static NsPhasePlatformSnapshot ns_phase_ata_frozen;
extern "C" void ns_m18_kcall_counts(uint64_t out[NS_PHASE_KCALL_SLOTS]);
extern "C" void ns_m18_resume_counts(uint64_t out[NS_PHASE_RESUME_COUNTERS]);

static void ns_phase_storage_capture_locked(void *opaque)
{
	NsPhasePlatformSnapshot *s = (NsPhasePlatformSnapshot *)opaque;
	const char *storage_profile = getenv("NS_STORAGE_IO_PROFILE");
	s->backend_observer_armed = storage_profile && storage_profile[0] &&
	                              strcmp(storage_profile, "0") != 0;
	s->reads = newworld_machine.ata().reads;
	s->writes = newworld_machine.ata().writes;
	s->identify_cmds = newworld_machine.ata().identify_cmds;
	s->init_params_cmds = newworld_machine.ata().init_params_cmds;
	s->read_cmds = newworld_machine.ata().read_cmds;
	s->write_cmds = newworld_machine.ata().write_cmds;
	s->sectors_read = newworld_machine.ata().sectors_read;
	s->sectors_written = newworld_machine.ata().sectors_written;
	s->timing_reads = newworld_machine.ata().timing_reads;
	s->timing_writes = newworld_machine.ata().timing_writes;
	const AtapiDevice *shared = &newworld_machine.ata().atapi;
	s->atapi_shared.mmio_reads = shared->reads;
	s->atapi_shared.mmio_writes = shared->writes;
	s->atapi_shared.packet_cmds = shared->packet_cmds;
	s->atapi_shared.identify_cmds = shared->identify_cmds;
	s->atapi_shared.read10_cmds = shared->read10_cmds;
	s->atapi_shared.read12_cmds = shared->read12_cmds;
	s->atapi_shared.blocks_read = shared->blocks_read;
	s->atapi_shared_media_generation = shared->media_generation;
	const AtapiDevice &standalone = newworld_machine.atapi();
	s->atapi_standalone.mmio_reads = standalone.reads;
	s->atapi_standalone.mmio_writes = standalone.writes;
	s->atapi_standalone.packet_cmds = standalone.packet_cmds;
	s->atapi_standalone.identify_cmds = standalone.identify_cmds;
	s->atapi_standalone.read10_cmds = standalone.read10_cmds;
	s->atapi_standalone.read12_cmds = standalone.read12_cmds;
	s->atapi_standalone.blocks_read = standalone.blocks_read;
	s->atapi_standalone_media_generation = standalone.media_generation;
	NewWorldStorageProfileSnapshot storage = {};
	newworld_machine.CaptureStorageProfile(&storage);
	ns_phase_platform_capture_newworld_generations(s, storage.generations);
	const bool expected[NS_PHASE_BACKEND_COUNT] = {
		newworld_machine.AtaBackendInfo().open,
		newworld_machine.AtaSlaveBackendInfo().open,
		newworld_machine.SharedAtapiBackendInfo().open,
		newworld_machine.StandaloneAtapiBackendInfo().open,
	};
	const bool qualified[NS_PHASE_BACKEND_COUNT] = {
		storage.ata_primary_qualified && storage.ata_primary.clock_valid,
		storage.ata_slave_qualified && storage.ata_slave.clock_valid,
		storage.atapi_shared_qualified && storage.atapi_shared.clock_valid,
		storage.atapi_standalone_qualified && storage.atapi_standalone.clock_valid,
		false,
	};
	for (unsigned i = 0; s->backend_observer_armed && i < NS_PHASE_BACKEND_COUNT; i++) {
		if (expected[i]) s->backend_expected_mask |= 1u << i;
		if (qualified[i]) s->backend_qualified_mask |= 1u << i;
	}
	#define NS_COPY_ATA_BACKEND(index, source) do { \
		s->backends[index].read_calls = source.read_calls; \
		s->backends[index].write_calls = source.write_calls; \
		s->backends[index].read_bytes = source.read_bytes; \
		s->backends[index].write_bytes = source.write_bytes; \
		s->backends[index].read_ns = source.read_ns; \
		s->backends[index].write_ns = source.write_ns; \
		s->backends[index].sequential_reads = source.sequential_reads; \
		s->backends[index].sequential_writes = source.sequential_writes; \
	} while (0)
	NS_COPY_ATA_BACKEND(NS_PHASE_BACKEND_ATA_PRIMARY, storage.ata_primary);
	NS_COPY_ATA_BACKEND(NS_PHASE_BACKEND_ATA_SLAVE, storage.ata_slave);
	#undef NS_COPY_ATA_BACKEND
	#define NS_COPY_ATAPI_BACKEND(index, source) do { \
		s->backends[index].read_calls = source.read_calls; \
		s->backends[index].read_bytes = source.read_bytes; \
		s->backends[index].read_ns = source.read_ns; \
		s->backends[index].sequential_reads = source.sequential_reads; \
	} while (0)
	NS_COPY_ATAPI_BACKEND(NS_PHASE_BACKEND_ATAPI_SHARED, storage.atapi_shared);
	NS_COPY_ATAPI_BACKEND(NS_PHASE_BACKEND_ATAPI_STANDALONE, storage.atapi_standalone);
	#undef NS_COPY_ATAPI_BACKEND
	/* OldWorld repair uses the classic .Disk Prime path, not Core99 ATA.  Fold
	 * that path into the same source array only on its owning machine topology;
	 * otherwise a dormant compatibility driver could make NewWorld coverage
	 * appear broader than the devices which actually serve the guest. */
	if (!MachineProfileIsNewWorld()) {
		DiskIoProfileSnapshot classic = {};
		DiskCaptureIoProfileSnapshot(&classic);
		const unsigned i = NS_PHASE_BACKEND_CLASSIC_DISK;
		s->backend_generations[i] = classic.generation;
		if (s->backend_observer_armed && classic.open_drives)
			s->backend_expected_mask |= 1u << i;
		/* disk.cpp currently maintains one cumulative counter set for the whole
		 * classic driver. It is source-exact for this canonical one-disk fixture,
		 * but two open images would be blended and therefore UNKNOWN by source.
		 * Keep the expected bit set while withholding qualification in that case;
		 * a consumer then fails loudly instead of accepting aggregate topology. */
		if (s->backend_observer_armed && classic.open_drives == 1 &&
		    classic.observer_armed && classic.clock_valid)
			s->backend_qualified_mask |= 1u << i;
		s->backends[i].read_calls = classic.read_calls;
		s->backends[i].write_calls = classic.write_calls;
		s->backends[i].read_bytes = classic.read_bytes;
		s->backends[i].write_bytes = classic.write_bytes;
		s->backends[i].read_ns = classic.read_ns;
		s->backends[i].write_ns = classic.write_ns;
		s->backends[i].sequential_reads = classic.sequential_reads;
		s->backends[i].sequential_writes = classic.sequential_writes;
	}
	struct timespec cpu_time = {};
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_time) == 0) {
		s->host_thread_cpu_clock_valid = true;
		s->host_thread_cpu_ns = (uint64_t)cpu_time.tv_sec * UINT64_C(1000000000) +
		                        (uint64_t)cpu_time.tv_nsec;
	}
	ns_m18_kcall_counts(s->kcall_slots);
	ns_m18_resume_counts(s->resume);
	/* Low-memory Ticks is the guest's own 60 Hz progress observable. Reading it
	 * here is capture-only; the existing interrupt producer remains authoritative. */
	s->guest_ticks = ReadMacInt32(0x16a);
}

static void ns_phase_ata_capture(NsPhasePlatformSnapshot *s)
{
	/* Runtime optical replacement adopts and later frees the same private
	 * backend object under the ATA region lock. Snapshot ownership, counters,
	 * device media generation, and identity epochs in that identical critical
	 * section; an unlocked observer could otherwise dereference retired media. */
	if (!MMIOBusWithRegion(ATA_CORE99_BASE, ns_phase_storage_capture_locked, s))
		ns_phase_storage_capture_locked(s);
}

extern "C" void ppc_jit_platform_profile_phase_start(void)
{
	memset(&ns_phase_ata_start, 0, sizeof(ns_phase_ata_start));
	/* The platform ledger covers either NewWorld storage topology. Requiring ATA
	 * alone made a valid standalone ATAPI interval look globally unqualified. */
	ns_phase_ata_start.qualified = ata_on || atapi_on || !MachineProfileIsNewWorld();
	ns_phase_ata_start.monotonic = true;
	ns_phase_ata_capture(&ns_phase_ata_start);
	memset(&ns_phase_ata_frozen, 0, sizeof(ns_phase_ata_frozen));
}

extern "C" void ppc_jit_platform_profile_phase_stop(void)
{
	NsPhasePlatformSnapshot end;
	memset(&end, 0, sizeof(end));
	ns_phase_ata_capture(&end);
	ns_phase_platform_build_delta(
		ns_phase_ata_start, end,
		ata_on || atapi_on || !MachineProfileIsNewWorld(), &ns_phase_ata_frozen);
}

extern "C" void ppc_jit_platform_profile_phase_get_json(char *buf, int bufsz)
{
	ns_phase_platform_format_json(ns_phase_ata_frozen, buf, bufsz);
}

/* #537 exact platform delta for #536's largest remaining coarse phase.
 * This is deliberately driven by the authentic one-shot phase producers, not
 * by a harness poll of their log lines: the latter can miss up to 200 ms and
 * would misassign early ATA traffic. It uses a private snapshot so an explicit
 * RPC/JIT phase profiler cannot overwrite or be overwritten by this ledger.
 *
 * The counters are cumulative observations already maintained by the device,
 * KCall, and resume paths. Capturing them adds no per-access work. The output
 * does not call a disk operation, complete an interrupt, or advance guest state.
 * NS_BOOT_PHASES remains default off and forbidden in timing A/B. */
static NsPhasePlatformSnapshot ns_boot_phase_ata_start;
static bool ns_boot_phase_ata_active = false;

void ns_boot_phase_platform_mark(const char *name)
{
	if (strcmp(name, "boot_volume_mount_continuation") == 0) {
		memset(&ns_boot_phase_ata_start, 0, sizeof(ns_boot_phase_ata_start));
		ns_boot_phase_ata_start.qualified = ata_on;
		ns_boot_phase_ata_start.monotonic = true;
		ns_phase_ata_capture(&ns_boot_phase_ata_start);
		ns_boot_phase_ata_active = true;
		return;
	}
	if (strcmp(name, "sysv_identified") != 0 || !ns_boot_phase_ata_active)
		return;
	NsPhasePlatformSnapshot end, delta;
	memset(&end, 0, sizeof(end));
	ns_phase_ata_capture(&end);
	ns_phase_platform_build_delta(ns_boot_phase_ata_start, end, ata_on, &delta);
	ns_boot_phase_ata_active = false;
	char json[4096];
	ns_phase_platform_format_json(delta, json, sizeof(json));
	flockfile(stderr);
	fprintf(stderr,
	        "[BOOT-PHASE-PLATFORM] start=boot_volume_mount_continuation "
	        "stop=sysv_identified json=%s\n", json);
	fflush(stderr);
	funlockfile(stderr);
}

// #449 exploration (NS_M18_ATA_DBDMA_BIND, default OFF): bind the DBDMA
// descriptor executor to real guest memory + dev_ata's Data port. Not yet
// validated against captured real-guest descriptor traffic -- see the bridge
// functions' own comment (ata_dbdma_transfer) for exactly what contract this
// does and does not claim. Gated off => byte-identical to every prior boot;
// today, ANY guest touch of DBDMA RUN with a live descriptor list hangs
// forever (dbdma_execute() no-ops while unbound), so this flag can only ever
// help a DBDMA-touching boot, never regress a non-DBDMA one.
static bool ata_dbdma_bind_on = false;
// #2524 (NS_M18_ATAPI_DMA default ON, =0 rolls back): the embedded CD advertises MWDMA and
// a DMA PACKET's data moves through the bound DBDMA engine (dev_ata.h).
static bool ata_atapi_dma_on = false;
// Fixed-disk Multiword DMA prototype (NS_M18_ATA_DISK_DMA, default OFF):
// fixed disks advertise MWDMA 0-2 and run READ/WRITE DMA through DBDMA.
static bool ata_disk_dma_on = false;

// #367: native PIO ATAPI transport (env-gated NS_M18_DEV_ATAPI, default OFF).
// Deliberately its OWN aperture/device for now rather than sharing dev_ata's bus
// position — see dev_atapi.h's file header for why (avoids conflicting with the
// in-flight dual-ATA-unit work, draft PR #449; final CD+disk bus-sharing wiring is
// a follow-up integration decision). Gated OFF => a normal boot never registers the
// region and is byte-identical.

static void ns_console_publish_shared_ata_activity()
{
	// All source fields are owned by the emulation thread. Publish a coherent
	// enough monotonic snapshot for cosmetic LEDs; no guest behavior consumes it.
	const uint64_t slave_reads = newworld_machine.ata().present_slave_sectors_read;
	const uint64_t slave_writes = newworld_machine.ata().present_slave_sectors_written;
	const uint64_t system_reads = newworld_machine.ata().sectors_read >= slave_reads ? newworld_machine.ata().sectors_read - slave_reads : 0;
	const uint64_t system_writes = newworld_machine.ata().sectors_written >= slave_writes ? newworld_machine.ata().sectors_written - slave_writes : 0;
	static uint64_t prior_system_reads, prior_system_writes;
	static uint64_t prior_slave_reads, prior_slave_writes, prior_optical_reads;
	static uint64_t prior_guest_ejects;
#define NS_CONSOLE_PUBLISH(counter, value, prior) do { \
	if ((value) != (prior)) { (prior) = (value); (counter).store((value), std::memory_order_relaxed); } \
} while (0)
	// Log only genuine upward guest_ejects increments; AtaReset() clears the
	// per-generation counter back to 0 on same-PID Restart, which must not
	// emit a spurious Gen-1 "count=0" line. NS_CONSOLE_PUBLISH below still
	// resets prior_guest_ejects to 0 so a new Gen-1 eject (0 -> 1) logs.
	if (newworld_machine.ata().atapi.guest_ejects > prior_guest_ejects) {
		fprintf(stderr, "[ATAPI-MEDIA] guest-ejected generation=%llu count=%llu\n",
		        (unsigned long long)newworld_machine.ata().atapi.media_generation,
		        (unsigned long long)newworld_machine.ata().atapi.guest_ejects);
	}
	NS_CONSOLE_PUBLISH(ns_console_system_reads, system_reads, prior_system_reads);
	NS_CONSOLE_PUBLISH(ns_console_system_writes, system_writes, prior_system_writes);
	NS_CONSOLE_PUBLISH(ns_console_exchange_reads, slave_reads, prior_slave_reads);
	NS_CONSOLE_PUBLISH(ns_console_exchange_writes, slave_writes, prior_slave_writes);
	NS_CONSOLE_PUBLISH(ns_console_shared_optical_reads, newworld_machine.ata().atapi.blocks_read, prior_optical_reads);
	NS_CONSOLE_PUBLISH(ns_console_shared_guest_ejects, newworld_machine.ata().atapi.guest_ejects, prior_guest_ejects);
#undef NS_CONSOLE_PUBLISH
}

static void ns_console_publish_standalone_atapi_activity()
{
	static uint64_t prior_optical_reads;
	if (newworld_machine.atapi().blocks_read != prior_optical_reads) {
		prior_optical_reads = newworld_machine.atapi().blocks_read;
		ns_console_standalone_optical_reads.store(newworld_machine.atapi().blocks_read, std::memory_order_relaxed);
	}
	static uint64_t prior_guest_ejects;
	if (newworld_machine.atapi().guest_ejects != prior_guest_ejects) {
		prior_guest_ejects = newworld_machine.atapi().guest_ejects;
		ns_console_standalone_guest_ejects.store(newworld_machine.atapi().guest_ejects, std::memory_order_relaxed);
	}
}

struct NsRuntimeOpticalSwap {
	AtapiBackend next;
	AtapiBackend prior;
	const char *incoming_path;
	bool insert;
	bool require_empty;
	bool occupied;
	bool applied;
	uint64_t generation;
};

static void ns_runtime_optical_swap_locked(void *opaque)
{
	NsRuntimeOpticalSwap *swap = (NsRuntimeOpticalSwap *)opaque;
	swap->applied = newworld_machine.ExchangeSharedAtapiMedia(
	    &swap->next, swap->insert, swap->require_empty, &swap->prior,
	    &swap->occupied, &swap->generation, swap->incoming_path);
}

// Read the live attachment under the same lock as optical changes. Never
// retain that lock while entering Mac OS, which needs the ATA channel.
bool ns_os93_initial_cd_present()
{
	bool present = false;
	return MMIOBusWithRegion(ATA_CORE99_BASE, [](void *result) {
		*static_cast<bool *>(result) = newworld_machine.InitialSharedCdPresent(
		    getenv(ATA_ENV_ATAPI_IMAGE));
	}, &present) && present;
}

int ns_runtime_optical_insert(const char *path, char *status, size_t status_size)
{
	NsRuntimeOpticalSwap swap = {};
	if (!path || !path[0] || AtapiBackendOpenFile(path, &swap.next) != 0) {
		snprintf(status, status_size,
		         "{\"ok\":false,\"error\":\"Optical image must be a readable, non-empty multiple of 512 bytes\"}");
		return -1;
	}
	swap.incoming_path = path;
	swap.insert = true;
	swap.require_empty = true;
	if (!MMIOBusWithRegion(ATA_CORE99_BASE, ns_runtime_optical_swap_locked, &swap) ||
	    !swap.applied) {
		AtapiBackendCloseFile(&swap.next);
		if (swap.occupied) {
			snprintf(status, status_size,
			         "{\"ok\":false,\"error\":\"Eject the current disc inside Mac OS before inserting another disc\"}");
			return -1;
		}
		snprintf(status, status_size,
		         "{\"ok\":false,\"error\":\"No runtime ATAPI drive is available\"}");
		return -1;
	}
	if (swap.prior.opaque)
		AtapiBackendCloseFile(&swap.prior);
	fprintf(stderr, "[ATAPI-MEDIA] inserted '%s' generation=%llu\n", path,
	        (unsigned long long)swap.generation);
	snprintf(status, status_size,
	         "{\"ok\":true,\"present\":true,\"generation\":%llu}",
	         (unsigned long long)swap.generation);
	return 0;
}

int ns_runtime_optical_eject(char *status, size_t status_size)
{
	NsRuntimeOpticalSwap swap = {};
	if (!MMIOBusWithRegion(ATA_CORE99_BASE, ns_runtime_optical_swap_locked, &swap) ||
	    !swap.applied) {
		snprintf(status, status_size,
		         "{\"ok\":false,\"error\":\"No runtime ATAPI drive is available\"}");
		return -1;
	}
	if (swap.prior.opaque)
		AtapiBackendCloseFile(&swap.prior);
	fprintf(stderr, "[ATAPI-MEDIA] ejected generation=%llu\n",
	        (unsigned long long)swap.generation);
	snprintf(status, status_size,
	         "{\"ok\":true,\"present\":false,\"generation\":%llu}",
	         (unsigned long long)swap.generation);
	return 0;
}

// #281/#480: OHCI USB host controller with a reset-empty root hub; the accepted
// NewWorld HID path hotplugs only after the ROM UIM completes USBAddBus. ExtValid1
// bit 58 = USB-PRESENT (PROVEN: MacOS.elf HandleSpecialNode case 19
// keys on an OF node {name='usb', device_type='usb'}); the ROM installs the
// ExpandMem+0x294 callback only when it is set, then calls it unconditionally -- so a
// machine with no USB takes CallUniversalProc(0) -> dsChkErr=5 -> the 0x500047ae park.
// The Core99/PowerMac3,1 we claim to be HAS an OHCI, so modelling it is the faithful
// fix; publishing an OF node for absent hardware was the (now retired) diagnostic poke.
// The NewWorld machine frontier defaults it on after live acceptance; explicit `0`
// retains the region-absent recovery control, and paravirtual profiles remain off.
/* The frontend borrows these aliases for input policy and diagnostics; the
 * instances themselves live in NewWorldMachine so cold construction and
 * Restart cannot accidentally address different controller state. */
bool usb_on = false;           // resolved once at bus bring-up
bool usb_hid_mouse_on = false; // delayed physical attach + real ED/TD transport
bool usb_hid_gamepad_on = false; // port 2 HID gamepad (physical SDL3 or NS_M18_USB_HID_GAMEPAD=1)
static bool usb_hid_gamepad_virtual_on = false;
static bool usb_hid_gamepad_configured_logged = false;
static bool usb_mass_storage_on = false; // #456 default-off Bulk-Only removable disk

/* #2670 B2: the Apple GMAC function at 00:0d.0, default OFF (NS_NW_GMAC=1 opts in).
 * B2 wires registers, PCI config, OF node and INTA only: no host network backend
 * is bound, so frames the guest transmits are counted and dropped and nothing is
 * ever received (a NIC with link but a silent wire). B3 binds ether_unix. */
bool gmac_on = false;          // resolved once at bus bring-up

/* #574 USB discriminators. Identity and speed remain default-off diagnostics;
 * the attach override defaults to the qualified product value below.
 *
 * The wall under investigation is that the guest reads our device descriptor and
 * then never asks for the config descriptor. "Nothing claimed the device" and
 * "the device was rejected" are indistinguishable from the trace alone, so these
 * exist to vary the three inputs a Mac OS 9 driver match actually consults --
 * identity, bus speed, and when the device shows up relative to driver
 * registration -- one at a time. Identity remains a measurement-only poke; it
 * does not license shipping a forged vendor. See #574.
 */
static bool usb_hid_low_speed = false;       /* NS_M18_USB_LOW_SPEED=1 */
/* #574: attach while USB Expert still accepts a newly present device. Three
 * counterbalanced q314 controls at the old 5 s default stopped after one
 * descriptor prefix; three fresh-disk 3 s treatments repeated after exactly
 * 256 frames and configured. Later attachment does not provide more settling
 * time here -- it misses the guest's claim-registration phase. */
static uint32_t usb_hid_attach_ticks = 30;   /* NS_M18_USB_ATTACH_TICKS=N (100ms each) */
/* #574 claim watchdog: 1 kHz frame counter + one-shot latch. */
static uint32_t usb_hid_claim_frames = 0;
static bool usb_hid_claim_warned = false;

/* Applied once at startup, before any guest USB activity. Loud on purpose: a
 * boot log that does not say this fired is a boot that measured the default. */
static void usb_hid_apply_diagnostic_identity(void)
{
	const char *vid = getenv("NS_M18_USB_FAKE_APPLE_ID");
	if (vid && *vid && strcmp(vid, "0") != 0) {
		/* Apple Optical USB Mouse (05ac:0304) -- an identity Apple's own match
		 * tables carry, chosen because it is a plain HID boot mouse like ours. */
		uhm_device_descriptor[8]  = 0xac; uhm_device_descriptor[9]  = 0x05;
		uhm_device_descriptor[10] = 0x04; uhm_device_descriptor[11] = 0x03;
		fprintf(stderr,
		        "[USB-HID] *** DIAGNOSTIC POKE: forging idVendor=0x05AC "
		        "idProduct=0x0304 (Apple). This is a MEASUREMENT for #574, NOT a "
		        "fix -- it lies about who we are and must never be default-on. ***\n");
	}
	const char *ls = getenv("NS_M18_USB_LOW_SPEED");
	if (ls && *ls && strcmp(ls, "0") != 0) {
		usb_hid_low_speed = true;
		fprintf(stderr, "[USB-HID] DIAGNOSTIC: attaching as LOW-speed "
		                "(a real Apple USB mouse is low-speed; we default to full)\n");
	}
	const char *at = getenv("NS_M18_USB_ATTACH_TICKS");
	if (at && *at) {
		const long n = strtol(at, NULL, 0);
		if (n > 0 && n < 100000) {
			usb_hid_attach_ticks = (uint32_t)n;
			fprintf(stderr, "[USB-HID] DIAGNOSTIC: hotplug attach after %ld ticks "
			                "(~%.1fs post-OPERATIONAL; default 30)\n", n, n / 10.0);
		}
	}
}
#include "../include/native_pointer_trace.h"
static NsPointerTrace ns_native_pointer_trace = {};
static MMIOPinnedRegionLock ns_native_pointer_lock;
static std::atomic<bool> ns_native_pointer_trace_on{false};

struct UsbHostMouseRoute {
	uint8_t buttons;
	bool relative;
	bool absolute_valid;
	int absolute_x, absolute_y;
	bool guest_valid;
	int guest_x, guest_y;
	uint64_t motion_events, button_events, lock_failures;
};
static UsbHostMouseRoute usb_host_mouse_route;
bool usb_mouse_selected = false;
static bool usb_mouse_auto = false;
static bool usb_mouse_initial_selection = false;

enum UsbHostMouseOp { USB_HOST_MOTION, USB_HOST_BUTTON, USB_HOST_MODE };
struct UsbHostMouseButtonTrace {
	bool captured = false, refreshed = false, relative = false;
	bool target_valid = false, guest_valid = false;
	int target_x = 0, target_y = 0, guest_x = 0, guest_y = 0;
	int32_t pending_x = 0, pending_y = 0;
	uint8_t buttons = 0;
	uint64_t motion_events = 0;
};
struct UsbHostMouseCall {
	UsbHostMouseRoute *route;
	UsbHostMouseOp op;
	int x, y, button;
	bool relative, down, fallback;
	UsbHostMouseButtonTrace *trace = nullptr;
	bool already_on_adb = false;
};

static unsigned usb_host_mouse_button_trace_take(void)
{
	static const bool enabled = [] {
		const char *value = getenv("NS_HOST_INPUT_TRACE");
		return value && value[0] && value[0] != '0';
	}();
	if (!enabled)
		return 0;
	// Calls may come from SDL or authenticated RPC threads. Saturate rather than
	// wrapping, and claim the single truncation receipt with the same atomic.
	static std::atomic<unsigned> records{0};
	unsigned count = records.load(std::memory_order_relaxed);
	while (count <= 16) {
		if (records.compare_exchange_strong(count, count + 1, std::memory_order_relaxed)) {
			if (count == 16)
				fprintf(stderr, "[USB-HOST-BUTTON] truncated cap=16 independent-of-SDL-lane\n");
			return count < 16 ? count + 1 : 0;
		}
	}
	return 0;
}

static void usb_host_mouse_select_fallback_locked(UsbHostMouseCall *call)
{
	// Keep the cold binding stable across generations. RPC can still send
	// input during a restart, so route changes belong under the OHCI lock.
	if (!usb_mouse_selected) {
		call->already_on_adb = call->fallback = true;
		return;
	}
	/* WHY passive absolute motion is not a capability verdict: noVNC reports the
	 * pointer when it enters/focuses the Console, including during guest boot.
	 * Treating that hover as "USB failed" made mousebus=auto abandon a healthy
	 * HID device before Mac OS had time to enumerate it.  Retain the latest
	 * absolute target in the USB route; a button or relative/captured motion is
	 * deliberate input that still needs a live transport immediately and may
	 * therefore select the documented ADB fallback. */
	const bool delivery_required_now =
	    call->op != USB_HOST_MOTION || call->relative;
	if (!usb_hid_mouse_auto_fallback_needed(&newworld_machine.usb_hid_mouse(),
	                                        usb_mouse_auto,
	                                        usb_mouse_selected,
	                                        delivery_required_now))
		return;
	/* Hardware presence is not guest capability (#565). If the first real host
	 * input arrives before the guest has configured HID, auto must not strand it
	 * on an inert transport. Explicit mousebus=usb deliberately never comes here. */
	usb_mouse_selected = false;
	usb_host_mouse_route.absolute_valid = false;
	usb_host_mouse_route.guest_valid = false;
	if (newworld_machine.usb_hid_mouse().conv.reported_buttons != 0)
		usb_hid_mouse_buttons(&newworld_machine.usb_hid_mouse(), 0);
	usb_ptr_conv_reset(&newworld_machine.usb_hid_mouse().conv, 0);
	usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
	if (newworld_machine.usb_hid_mouse().pointer_trace)
		ns_pointer_trace_invalidate(newworld_machine.usb_hid_mouse().pointer_trace, NS_PTR_FALLBACK,
			(uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
	call->relative = usb_host_mouse_route.relative;
	call->fallback = true;
}

static void usb_host_mouse_finish_fallback(const UsbHostMouseCall &call)
{
	if (call.already_on_adb)
		return;
	ADBSetRelMouseMode(call.relative);
	fprintf(stderr,
	        "[input] mouse transport: adb (mousebus=auto fallback; "
	        "USB HID not configured when host input arrived)\n");
}

/*
 * Clean-room Phase 2 Guest Tools CursorDeviceMoveTo pointer suppression & poll bridge.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * GPL-2.0-or-later):
 *   - guest/tools-classic/agent.c (agent_pointer, agent_init, L777-816): 60 Hz
 *     CursorDeviceMoveTo placement querying host coordinates
 *   - src/devices.c & src/input.c: 100 ms suppression of USB relative deltas
 *     while direct placement is active, CrsrState/CrsrCouple visibility bypass,
 *     and button-edge gating on guest cursor arrival.
 * Implemented independently over SheepStation's UsbHostMouseRoute / OHCI
 * region lock and OP_DEBUG_STR (0xfe67).
 */
static bool usb_host_mouse_guest_cursor_visible(void)
{
	const uint32_t st_word = ns_m18_bootstate_read32(0x08d0u);
	const uint32_t cn_word = ns_m18_bootstate_read32(0x08ccu);
	return usb_ptr_conv_guest_cursor_visible(st_word, cn_word);
}

static bool usb_host_mouse_cdm_active_locked(const UsbHostMouseRoute *r,
                                             uint64_t now_ns)
{
	if (!usb_mouse_selected || !r || r->relative || !r->absolute_valid)
		return false;
	if (!usb_ptr_conv_cdm_window_active(&newworld_machine.usb_hid_mouse().conv, now_ns))
		return false;
	return usb_host_mouse_guest_cursor_visible();
}

struct UsbGuestPointerPoll {
	uint32_t active;
	int32_t x;
	int32_t y;
};

static void usb_host_mouse_guest_poll_locked(void *opaque)
{
	UsbGuestPointerPoll *out = (UsbGuestPointerPoll *)opaque;
	out->active = 0;
	out->x = 0;
	out->y = 0;

	UsbHostMouseRoute *r = &usb_host_mouse_route;
	if (!usb_mouse_selected || r->relative || !r->absolute_valid ||
	    !usb_host_mouse_guest_cursor_visible()) {
		usb_ptr_conv_clear_cdm_placed(&newworld_machine.usb_hid_mouse().conv);
		return;
	}

	const int live_x = newworld_machine.usb_hid_mouse().conv.live_target_valid
		? newworld_machine.usb_hid_mouse().conv.live_target_x : r->absolute_x;
	const int live_y = newworld_machine.usb_hid_mouse().conv.live_target_valid
		? newworld_machine.usb_hid_mouse().conv.live_target_y : r->absolute_y;
	int target_x = live_x;
	int target_y = live_y;
	usb_ptr_conv_active_target(&newworld_machine.usb_hid_mouse().conv, live_x, live_y,
	                           &target_x, &target_y);

	usb_ptr_conv_note_cdm_placed(&newworld_machine.usb_hid_mouse().conv, usb_ptr_conv_now_ns());
	if (newworld_machine.usb_hid_mouse().dx != 0 || newworld_machine.usb_hid_mouse().dy != 0)
		usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);

	out->active = 1;
	out->x = (int32_t)target_x;
	out->y = (int32_t)target_y;
}

bool ns_usb_pointer_guest_poll(uint32_t *out_active, int32_t *out_x, int32_t *out_y)
{
	UsbGuestPointerPoll poll = { 0, 0, 0 };
	if (!MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_mouse_guest_poll_locked, &poll)) {
		if (out_active) *out_active = 0;
		if (out_x) *out_x = 0;
		if (out_y) *out_y = 0;
		return false;
	}
	if (out_active) *out_active = poll.active;
	if (out_x) *out_x = poll.x;
	if (out_y) *out_y = poll.y;
	return true;
}

struct UsbGestureObsSnap {
	bool usb_configured;
	uint64_t reports_sent;
	bool has_pending;
	bool direct_pointer_active;
};

static void usb_gesture_obs_locked(void *opaque)
{
	UsbGestureObsSnap *s = (UsbGestureObsSnap *)opaque;
	const UsbHidMouse &m = newworld_machine.usb_hid_mouse();
	s->usb_configured = (usb_mouse_selected && m.configured != 0);
	s->reports_sent = m.reports_sent;
	s->has_pending = usb_hid_mouse_has_pending(&m) || (m.conv.count > 0);
	s->direct_pointer_active = usb_host_mouse_cdm_active_locked(
		&usb_host_mouse_route, usb_ptr_conv_now_ns());
}

static void ns_usb_gesture_obs_cb(bool *usb_configured,
                                  uint64_t *reports_sent,
                                  bool *has_pending,
                                  bool *direct_pointer_active)
{
	UsbGestureObsSnap snap = { false, 0, false, false };
	if (usb_on && usb_hid_mouse_on)
		(void)MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_gesture_obs_locked, &snap);
	if (usb_configured) *usb_configured = snap.usb_configured;
	if (reports_sent) *reports_sent = snap.reports_sent;
	if (has_pending) *has_pending = snap.has_pending;
	if (direct_pointer_active) *direct_pointer_active = snap.direct_pointer_active;
}

static bool usb_host_mouse_refresh_absolute(UsbHostMouseRoute *r)
{
	ns_m18_cursor_lowmem_sample();
	if (r->relative || !r->absolute_valid)
		return false;
	const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
	if (raw_mouse == 0xffffffffu) {
		if (newworld_machine.usb_hid_mouse().pointer_trace)
			ns_pointer_trace_sample(newworld_machine.usb_hid_mouse().pointer_trace, false, 0, 0,
				newworld_machine.usb_hid_mouse().dx, newworld_machine.usb_hid_mouse().dy, (uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
		return false;
	}
	const int guest_y = (int)(int16_t)(raw_mouse >> 16);
	const int guest_x = (int)(int16_t)(raw_mouse & 0xffffu);
	/* Publish the already-read RawMouse to the transport-independent observer,
	 * including an unchanged position: a stationary cursor still proves the feed
	 * is live. This records the guest cursor, not delivery of the host target or
	 * visible cursor rendering, and must not run ADB absolute-input feedback.
	 * Absolute frame refresh can add mouse_lock contention at ~1kHz plus host
	 * events (relative sampling is ~100Hz); its cost is unmeasured. */
	ADBObserveGuestCursor(guest_x, guest_y);
	if (r->guest_valid && guest_x == r->guest_x && guest_y == r->guest_y) {
		if (newworld_machine.usb_hid_mouse().pointer_trace)
			ns_pointer_trace_sample(newworld_machine.usb_hid_mouse().pointer_trace, true, guest_x, guest_y,
				newworld_machine.usb_hid_mouse().dx, newworld_machine.usb_hid_mouse().dy, (uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
		return true;
	}
	r->guest_x = guest_x;
	r->guest_y = guest_y;
	r->guest_valid = true;
	if (usb_host_mouse_cdm_active_locked(r, usb_ptr_conv_now_ns())) {
		if (newworld_machine.usb_hid_mouse().dx != 0 || newworld_machine.usb_hid_mouse().dy != 0)
			usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
	} else {
		usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(),
		                             usb_hid_mouse_absolute_correction(
		                                 r->absolute_x - guest_x),
		                             usb_hid_mouse_absolute_correction(
		                                 r->absolute_y - guest_y));
	}
	if (newworld_machine.usb_hid_mouse().pointer_trace)
		ns_pointer_trace_sample(newworld_machine.usb_hid_mouse().pointer_trace, true, guest_x, guest_y,
			newworld_machine.usb_hid_mouse().dx, newworld_machine.usb_hid_mouse().dy, (uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
	return true;
}

static bool usb_quiet_is_captured(void *)
{
	return usb_host_mouse_route.relative;
}

static bool usb_ohci_quiet_on = false;

static void usb_host_mouse_locked(void *opaque)
{
	UsbHostMouseCall *c = (UsbHostMouseCall *)opaque;
	UsbHostMouseRoute *r = c->route;
	if (c->op != USB_HOST_MODE) {
		usb_host_mouse_select_fallback_locked(c);
		if (c->fallback)
			return;
	}
	if (c->op == USB_HOST_MODE) {
		if (!usb_mouse_selected) {
			r->relative = c->relative;
			c->fallback = true;
			return;
		}
		if (newworld_machine.usb_hid_mouse().pointer_trace)
			ns_pointer_trace_invalidate(newworld_machine.usb_hid_mouse().pointer_trace, NS_PTR_MODE,
				(uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
		r->relative = c->relative;
		r->absolute_valid = false;
		r->guest_valid = false;
		r->buttons = 0;
		if (newworld_machine.usb_hid_mouse().conv.reported_buttons != 0)
			usb_hid_mouse_buttons(&newworld_machine.usb_hid_mouse(), 0);
		usb_ptr_conv_reset(&newworld_machine.usb_hid_mouse().conv, 0);
		usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
		newworld_machine.WakeUSBFrameTimerLocked();
		return;
	}
	if (c->op == USB_HOST_BUTTON) {
		if (c->button < 0 || c->button >= 3)
			return;
		const uint8_t before_buttons = r->buttons;
		const uint8_t bit = (uint8_t)(1u << c->button);
		if (c->down) r->buttons |= bit;
		else         r->buttons &= (uint8_t)~bit;
		const bool refreshed = usb_host_mouse_refresh_absolute(r);
		if (!r->relative && r->absolute_valid && newworld_machine.usb_hid_mouse().configured) {
			if (r->buttons != before_buttons) {
				const int target_x = newworld_machine.usb_hid_mouse().conv.live_target_valid
					? newworld_machine.usb_hid_mouse().conv.live_target_x : r->absolute_x;
				const int target_y = newworld_machine.usb_hid_mouse().conv.live_target_valid
					? newworld_machine.usb_hid_mouse().conv.live_target_y : r->absolute_y;
				const uint64_t now_ns = usb_ptr_conv_now_ns();
				const bool was_empty = (newworld_machine.usb_hid_mouse().conv.count == 0);
				usb_ptr_conv_enqueue_button(&newworld_machine.usb_hid_mouse().conv, target_x, target_y,
				                            r->buttons, now_ns);
				if (was_empty && r->guest_valid &&
				    r->guest_x == target_x && r->guest_y == target_y) {
					uint8_t btn = 0;
					bool emit_btn = false, emit_mot = false, keep_awake = false;
					int dx = 0, dy = 0;
					const bool cdm_active = usb_host_mouse_cdm_active_locked(r, now_ns);
					usb_ptr_conv_step_ex(&newworld_machine.usb_hid_mouse().conv, true, r->guest_x, r->guest_y,
					                     target_x, target_y, cdm_active, now_ns,
					                     &dx, &dy, &emit_mot, &btn, &emit_btn, &keep_awake);
					if (emit_btn) {
						usb_hid_mouse_buttons(&newworld_machine.usb_hid_mouse(), btn);
						if (newworld_machine.usb_hid_mouse().dx != 0 || newworld_machine.usb_hid_mouse().dy != 0)
							usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
					}
				}
				usb_ptr_conv_active_target(&newworld_machine.usb_hid_mouse().conv, target_x, target_y,
				                           &r->absolute_x, &r->absolute_y);
			}
		} else {
			usb_hid_mouse_buttons(&newworld_machine.usb_hid_mouse(), r->buttons);
			newworld_machine.usb_hid_mouse().conv.reported_buttons = (uint8_t)(r->buttons & 7u);
		}
		/* Only a new device input may request USB resume. Replayed held states
		 * must not wake an idle guest; permission and HCFS live in the device. */
		if (r->buttons != before_buttons) UsbOhciHidMouseWakeup(&newworld_machine.usb_ohci());
		newworld_machine.WakeUSBFrameTimerLocked();
		r->button_events++;
		if (c->trace) {
			// Copy only state the normal button path already refreshed, under its
			// existing region lock. No observer guest read or nested mouse_lock.
			*c->trace = { true, refreshed, r->relative, r->absolute_valid, r->guest_valid,
			              r->absolute_x, r->absolute_y, r->guest_x, r->guest_y,
			              newworld_machine.usb_hid_mouse().dx, newworld_machine.usb_hid_mouse().dy, r->buttons, r->motion_events };
		}
		return;
	}

	if (newworld_machine.usb_hid_mouse().pointer_trace) {
		if (c->relative) {
			ns_pointer_trace_invalidate(newworld_machine.usb_hid_mouse().pointer_trace, NS_PTR_MODE,
				(uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
		} else {
			NsNativePointerToken token = {};
			const bool native = ns_native_pointer_take(&token);
			ns_pointer_trace_target(newworld_machine.usb_hid_mouse().pointer_trace, native ? &token : NULL,
				c->x, c->y, newworld_machine.usb_hid_mouse().configured != 0,
				(uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
		}
	}
	if (!c->relative) {
		/* VNC/ungrabbed coordinates are a TARGET, while USB HID reports relative
		 * motion and Mac OS applies its own tracking curve. Measure each event from
		 * the guest's live cursor rather than integrating host-coordinate changes;
		 * the latter makes the first event an arbitrary permanent origin and cannot
		 * converge after guest acceleration. This is the USB counterpart of #473's
		 * ADB absolute-input feedback. */
		const bool was_valid = r->absolute_valid;
		const int prior_x = r->absolute_x;
		const int prior_y = r->absolute_y;
		newworld_machine.usb_hid_mouse().conv.live_target_x = c->x;
		newworld_machine.usb_hid_mouse().conv.live_target_y = c->y;
		newworld_machine.usb_hid_mouse().conv.live_target_valid = true;
		int active_x = c->x;
		int active_y = c->y;
		if (newworld_machine.usb_hid_mouse().configured)
			usb_ptr_conv_active_target(&newworld_machine.usb_hid_mouse().conv, c->x, c->y, &active_x, &active_y);
		const bool target_changed = !was_valid || active_x != prior_x || active_y != prior_y;
		r->absolute_x = active_x;
		r->absolute_y = active_y;
		r->absolute_valid = true;
		if (target_changed) {
			r->guest_valid = false;
			if (was_valid) UsbOhciHidMouseWakeup(&newworld_machine.usb_ohci());
			newworld_machine.WakeUSBFrameTimerLocked();
		}
		if (usb_host_mouse_refresh_absolute(r)) {
			r->motion_events++;
			return;
		}
		if (!was_valid) {
			return; /* establish an origin; never synthesize a startup jump */
		}
		/* Low memory is unavailable only before the guest view exists. Retain
		 * the historical host-delta fallback for that unobservable interval. */
		if (!usb_host_mouse_cdm_active_locked(r, usb_ptr_conv_now_ns())) {
			const int dx = c->x - prior_x;
			const int dy = c->y - prior_y;
			if (dx || dy) {
				usb_hid_mouse_motion(&newworld_machine.usb_hid_mouse(), dx, dy);
				newworld_machine.WakeUSBFrameTimerLocked();
				r->motion_events++;
			}
		}
		return;
	}
	/* #430: publish the guest cursor on the motion path as well.
	 *
	 * The LIVENESS guarantee is the ~100Hz sampler in usb_frame_prepare; this one
	 * exists for LATENCY. Motion is the moment the edge gesture is about to be
	 * evaluated, and a sample taken now is worth up to 10ms fresher than waiting
	 * for the next frame tick -- which matters because the consumer compares the
	 * cursor against a screen edge and acts on the result immediately.
	 *
	 * Strictly observation: ADBObserveGuestCursor records the position and cannot
	 * reach the absolute feedback loop. That distinction is load-bearing here --
	 * calling ADBSetHardwareInputGuestPosition instead would run that loop, since
	 * it gates on adb.cpp's own relative_mouse flag, which a bound host-mouse
	 * backend never updates, and fabricate ADB deltas from a boot-time origin the
	 * USB route never touches. */
	const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
	if (raw_mouse != 0xffffffffu)
		ADBObserveGuestCursor((int)(int16_t)(raw_mouse & 0xffffu),
		                      (int)(int16_t)(raw_mouse >> 16));

	const int dx = c->x, dy = c->y;
	if (dx || dy) {
		UsbOhciHidMouseWakeup(&newworld_machine.usb_ohci());
		usb_hid_mouse_motion(&newworld_machine.usb_hid_mouse(), dx, dy);
		newworld_machine.WakeUSBFrameTimerLocked();
		r->motion_events++;
	}
}

static void usb_host_mouse_motion(void *opaque, int x, int y, bool relative)
{
	UsbHostMouseCall c = { (UsbHostMouseRoute *)opaque, USB_HOST_MOTION,
	                       x, y, 0, relative, false, false };
	if (!MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_mouse_locked, &c))
		c.route->lock_failures++;
	else if (c.fallback) {
		usb_host_mouse_finish_fallback(c);
		ADBMouseMoved(x, y);
	}
}

struct UsbWakeGuestCall { uint64_t settle_ns; bool awake; };
static void usb_wake_guest_locked(void *opaque)
{
	UsbWakeGuestCall *c = (UsbWakeGuestCall *)opaque;
	c->awake = UsbOhciAwakeFor(&newworld_machine.usb_ohci(), c->settle_ns);
	if (!c->awake)
		UsbOhciHidMouseWakeup(&newworld_machine.usb_ohci()); /* no effect once it resumes */
}

bool newworld_wake_guest(uint64_t settle_ns)
{
	UsbWakeGuestCall c = { settle_ns, true };
	MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_wake_guest_locked, &c);
	return c.awake;
}

static void usb_host_mouse_button(void *opaque, int button, bool down)
{
	const unsigned trace_record = usb_host_mouse_button_trace_take();
	UsbHostMouseButtonTrace trace;
	UsbHostMouseCall c = { (UsbHostMouseRoute *)opaque, USB_HOST_BUTTON,
	                       0, 0, button, false, down, false };
	if (trace_record)
		c.trace = &trace;
	const bool locked = MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_mouse_locked, &c);
	if (!locked)
		c.route->lock_failures++;
	else if (c.fallback) {
		usb_host_mouse_finish_fallback(c);
		if (down) ADBMouseDown(button);
		else      ADBMouseUp(button);
	}
	if (trace_record) {
		struct timespec now = {};
		const bool clock_valid = clock_gettime(CLOCK_MONOTONIC, &now) == 0;
		const uint64_t monotonic_ns = (uint64_t)now.tv_sec * UINT64_C(1000000000) +
		                              (uint64_t)now.tv_nsec;
		// Printing happens after the region lock and any normal fallback delivery.
		// route_motion_events is a USB counter, NOT SDL's native motion sequence.
		fprintf(stderr, "[USB-HOST-BUTTON] lane_seq=%u clock_valid=%d monotonic_ns=%llu "
		        "button=%d down=%d lock_acquired=%d fallback=%d snapshot_valid=%d "
		        "relative=%d target_valid=%d target=(%d,%d) guest_valid=%d guest=(%d,%d) guest_refreshed=%d "
		        "buttons=%u pending_motion=(%d,%d) correction_pending=%d pending_kind=%s route_motion_events=%llu guest_age=unmeasured\n",
		        trace_record, clock_valid ? 1 : 0, (unsigned long long)monotonic_ns,
		        button, down ? 1 : 0, locked ? 1 : 0, c.fallback ? 1 : 0, trace.captured ? 1 : 0,
		        trace.relative ? 1 : 0, trace.target_valid ? 1 : 0, trace.target_x, trace.target_y,
		        trace.guest_valid ? 1 : 0, trace.guest_x, trace.guest_y, trace.refreshed ? 1 : 0,
		        (unsigned)trace.buttons, (int)trace.pending_x, (int)trace.pending_y,
		        trace.captured && !trace.relative && trace.target_valid && trace.refreshed && trace.guest_valid
		            ? ((trace.pending_x || trace.pending_y) ? 1 : 0) : -1,
		        !trace.captured ? "unmeasured" : trace.relative ? "relative-delta" :
		            (trace.refreshed && trace.guest_valid ? "absolute-correction" : "unclassified"),
		        (unsigned long long)trace.motion_events);
	}
}

static void usb_host_mouse_mode(void *opaque, bool relative)
{
	UsbHostMouseCall c = { (UsbHostMouseRoute *)opaque, USB_HOST_MODE,
	                       0, 0, 0, relative, false, false };
	if (!MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_mouse_locked, &c))
		c.route->lock_failures++;
	else if (c.fallback)
		ADBSetRelMouseMode(relative);
}

struct UsbHostGamepadConnectCall {
	bool connected;
};

static void usb_host_gamepad_connect_locked(void *opaque)
{
	UsbHostGamepadConnectCall *c = (UsbHostGamepadConnectCall *)opaque;
	newworld_machine.SetUSBGamepadHostPresentLocked(c->connected);
}

static void usb_host_gamepad_connect(void *opaque, bool connected, const char *name)
{
	(void)opaque;
	UsbHostGamepadConnectCall c = { connected };
	MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_gamepad_connect_locked, &c);
	fprintf(stderr, "[OHCI-GAMEPAD] host %s%s%s\n",
	        connected ? "connected" : "disconnected",
	        (connected && name && name[0]) ? ": " : "",
	        (connected && name && name[0]) ? name : "");
}

struct UsbHostGamepadStateCall {
	int8_t axes[4];
	uint8_t triggers[2];
	uint8_t hat;
	uint16_t buttons;
};

static void usb_host_gamepad_state_locked(void *opaque)
{
	UsbHostGamepadStateCall *c = (UsbHostGamepadStateCall *)opaque;
	newworld_machine.SetUSBGamepadStateLocked(c->axes, c->triggers, c->hat, c->buttons);
}

static void usb_host_gamepad_state(void *opaque, const int8_t axes[4],
                                   const uint8_t triggers[2], uint8_t hat,
                                   uint16_t buttons)
{
	(void)opaque;
	UsbHostGamepadStateCall c = {};
	if (axes) memcpy(c.axes, axes, sizeof(c.axes));
	if (triggers) memcpy(c.triggers, triggers, sizeof(c.triggers));
	c.hat = hat;
	c.buttons = buttons;
	MMIOBusWithRegion(USB_OHCI_CORE99_BASE, usb_host_gamepad_state_locked, &c);
}

/* PCI OHCI registers are little-endian. The device model stores natural OHCI
 * values, while MMIOBus callbacks exchange architectural values with the
 * big-endian PPC guest. The first bound-UIM run measured the unswapped failure:
 * HCCA/list values and IntEnable landed byte-reversed and HCFS stayed RESET. */
static uint64_t usb_ohci_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	uint64_t value = UsbOhciRead(opaque, addr, size);
	if (size == 4)
		return (uint64_t)__builtin_bswap32((uint32_t)value);
	if (size == 2)
		return (uint64_t)__builtin_bswap16((uint16_t)value);
	return value;
}

static void usb_ohci_bus_write(void *opaque, uint32_t addr,
	                           unsigned size, uint64_t value)
{
	if (size == 4)
		value = (uint64_t)__builtin_bswap32((uint32_t)value);
	else if (size == 2)
		value = (uint64_t)__builtin_bswap16((uint16_t)value);
	UsbOhciWrite(opaque, addr, size, value);
}

/* #2670 B2: GMAC MMIO boundary. Like OHCI, the registers are little-endian PCI
 * registers and dev_gmac stores natural values, so swap here.
 *
 * RECEIPT ([GMAC] lines): the first GMAC_ACCESS_LOG_CAP accesses are printed with
 * the block-relative offset and the device-natural value, in the same terms as
 * QEMU's sungem_mmio_* trace events, so the two sequences can be diffed line by
 * line (oracle: dumps/i2670-b2-qemu-sungem-trace/trace.log). This is the in-band
 * proof that the ROM's gmac lanLib attached and ran its Initialize: nothing else
 * in the guest touches this BAR. Printing from the MMIO path follows the bounded
 * [PCI-CONF] precedent (dev_pci_config.h): a fixed cap, never per access for the
 * whole run, so §2g's no-stdio rule is relaxed only for a bounded prefix. The
 * cap (512) covers the ~240 accesses QEMU logs through a 150 s 9.2.2 boot. */
#define GMAC_ACCESS_LOG_CAP 512u
static uint32_t gmac_access_logged;   // guarded by the GMAC region lock

static const char *gmac_block(uint32_t off, uint32_t *rel)
{
	static const struct { uint32_t base, size; const char *name; } blocks[] = {
		{ GMAC_GREG_BASE,  GMAC_GREG_SIZE,  "greg" },
		{ GMAC_TXDMA_BASE, GMAC_TXDMA_SIZE, "txdma" },
		{ GMAC_WOL_BASE,   GMAC_WOL_SIZE,   "wol" },
		{ GMAC_RXDMA_BASE, GMAC_RXDMA_SIZE, "rxdma" },
		{ GMAC_MAC_BASE,   GMAC_MAC_SIZE,   "mac" },
		{ GMAC_MIF_BASE,   GMAC_MIF_SIZE,   "mif" },
		{ GMAC_PCS_BASE,   GMAC_PCS_SIZE,   "pcs" },
	};
	for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
		if (off - blocks[i].base < blocks[i].size) {
			*rel = off - blocks[i].base;
			return blocks[i].name;
		}
	*rel = off;
	return "unmapped";
}

static void gmac_log_access(bool write, uint32_t addr, unsigned size, uint64_t natural)
{
	if (gmac_access_logged >= GMAC_ACCESS_LOG_CAP)
		return;
	const uint32_t n = ++gmac_access_logged;
	uint32_t rel = 0;
	const char *blk = gmac_block(addr - PCI_GMAC_BAR0_BASE, &rel);
	fprintf(stderr, "[GMAC] #%u %s %s+0x%x size=%u val=0x%llx%s\n", n,
	        write ? "W" : "R", blk, rel, size, (unsigned long long)natural,
	        n == GMAC_ACCESS_LOG_CAP ? " [cap reached; totals at exit]" : "");
}

static uint64_t gmac_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	uint64_t value = GmacRead(opaque, addr, size);
	gmac_log_access(false, addr, size, value);
	if (size == 4)
		return (uint64_t)__builtin_bswap32((uint32_t)value);
	if (size == 2)
		return (uint64_t)__builtin_bswap16((uint16_t)value);
	return value;
}

static void gmac_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	if (size == 4)
		value = (uint64_t)__builtin_bswap32((uint32_t)value);
	else if (size == 2)
		value = (uint64_t)__builtin_bswap16((uint16_t)value);
	gmac_log_access(true, addr, size, value);
	GmacWrite(opaque, addr, size, value);
}

/* #2670 B2: master-abort backing for the main UniNorth bridge's PCI I/O window
 * (0xF2000000 + 8 MiB, the `ranges` I/O row). No modelled main-bus function
 * decodes I/O space, so every cycle there is a PCI master abort: reads return
 * all-ones and writes are dropped -- exactly QEMU uninorth.c's
 * "unin-pci-isa-mmio" region (unassigned_io_ops, system/ioport.c).
 * WHY IT IS NEEDED: the ROM gmac lanLib's Initialize looks up the FIRST node with
 * compatible="uni-north", takes reg[0] as the UniNorth register base and tests
 * bit 1 (GMAC cell clock enable) of base+0x20; it fails Initialize when the bit
 * is clear. That first node is pci@f2000000 (as on QEMU's OpenBIOS), so the read
 * lands at 0xF2000020 in this I/O window. Unbacked, it aborted the emulator
 * ([MMIO] FATAL, dumps/i2670-b2-on1, -diag1..3: guest pc 0x00111330 in the
 * lanLib); on QEMU it reads all-ones and Initialize proceeds.
 * LIMITS: gated with NS_NW_GMAC so the gate-off machine is unchanged. It models
 * no I/O device and no UniNorth register file; a contained, more specific region
 * (the ATI BAR1 I/O alias) still wins. It does not establish what real UniNorth
 * clock-control hardware would return, only the PCI-bus answer QEMU gives. */
static uint64_t pci_io_abort_reads, pci_io_abort_writes;
static void pci_io_abort_log(bool write, uint32_t addr, unsigned size, uint64_t v)
{
	const uint64_t n = pci_io_abort_reads + pci_io_abort_writes;
	if (n <= 16)
		fprintf(stderr, "[PCI-IO] master-abort %s 0x%08x size=%u %s0x%llx%s\n",
		        write ? "write" : "read", addr, size, write ? "value=" : "-> ",
		        (unsigned long long)v, n == 16 ? " [cap reached; totals at exit]" : "");
}
static uint64_t pci_io_abort_read(void *, uint32_t addr, unsigned size)
{
	const uint64_t v = size >= 8 ? ~0ULL : ((1ULL << (8 * size)) - 1);
	++pci_io_abort_reads;
	pci_io_abort_log(false, addr, size, v);
	return v;
}
static void pci_io_abort_write(void *, uint32_t addr, unsigned size, uint64_t value)
{
	++pci_io_abort_writes;
	pci_io_abort_log(true, addr, size, value);
}

static void ns_gmac_report(void);
void ns_gmac_report_locked(void *) { ns_gmac_report(); }

/* Exit summary: zero reads AND zero writes with the gate on means no guest driver
 * touched the controller on this boot -- the lanLib did not attach. */
static void ns_gmac_report(void)
{
	if (MachineEnvFlag("NS_2853_GUEST_IMPORTS"))
		fprintf(stderr, "[ETHER-NDRV] sample ether-flag=%u\n",
		        !!(__atomic_load_n(&InterruptFlags, __ATOMIC_RELAXED) & INTFLAG_ETHER));
	const Gmac &g = newworld_machine.gmac();
	fprintf(stderr, "[GMAC] summary: reads=%llu writes=%llu sw-resets=%u "
	        "mif={frames=%llu phy-reads=%llu phy-writes=%llu} "
	        "tx={kicks=%llu descs=%llu frames=%llu no-sink=%llu} "
	        "rx={frames=%llu disabled=%llu ring-full=%llu} "
	        "dma-failures=%llu irq-raises=%llu rx-irq-raises=%llu unmapped=%llu odd-size=%llu "
	        "rxmac-en=%u txmac-en=%u rxdma-en=%u txdma-en=%u imask=0x%08x [%s]\n",
	        (unsigned long long)g.reads, (unsigned long long)g.writes, g.sw_resets,
	        (unsigned long long)g.mif_frames, (unsigned long long)g.mif_phy_reads,
	        (unsigned long long)g.mif_phy_writes,
	        (unsigned long long)g.tx_kicks, (unsigned long long)g.tx_descs,
	        (unsigned long long)g.tx_frames, (unsigned long long)g.tx_dropped_no_sink,
	        (unsigned long long)g.rx_frames, (unsigned long long)g.rx_dropped_disabled,
	        (unsigned long long)g.rx_ring_full,
	        (unsigned long long)g.dma_failures, (unsigned long long)g.irq_raises,
	        (unsigned long long)g.rx_irq_raises,
	        (unsigned long long)g.unmapped_accesses, (unsigned long long)g.odd_size_accesses,
	        (unsigned)(g.macregs[MAC_RXCFG >> 2] & MAC_RXCFG_ENAB),
	        (unsigned)(g.macregs[MAC_TXCFG >> 2] & MAC_TXCFG_ENAB),
	        (unsigned)(g.rxdma[RXDMA_CFG >> 2] & RXDMA_CFG_ENABLE),
	        (unsigned)(g.txdma[TXDMA_CFG >> 2] & TXDMA_CFG_ENABLE),
	        g.gregs[GREG_IMASK >> 2], GMAC_ENV_GATE);
	/* INTA delivery witness: raises reach the PIC model; iacks mean the guest took
	 * the vector. ivpr bit 31 set = masked (e.g. the VWIN replay never ran). */
	fprintf(stderr, "[GMAC] pic src=0x%02x ivpr=0x%08x raises=%llu iacks=%llu eois=%llu\n",
	        OPENPIC_IRQ_GMAC, newworld_machine.openpic().ivpr[OPENPIC_IRQ_GMAC],
	        (unsigned long long)newworld_machine.openpic().raises[OPENPIC_IRQ_GMAC],
	        (unsigned long long)newworld_machine.openpic().iacks[OPENPIC_IRQ_GMAC],
	        (unsigned long long)newworld_machine.openpic().eois[OPENPIC_IRQ_GMAC]);
	fprintf(stderr, "[PCI-IO] summary: master-abort reads=%llu writes=%llu [%s]\n",
	        (unsigned long long)pci_io_abort_reads,
	        (unsigned long long)pci_io_abort_writes, GMAC_ENV_GATE);
	/* #2670 B3: host-bridge counters and the frame-sequence receipts (first 64
	 * per direction, printed once each) used for the QEMU sungem differential. */
	EtherBridgeReport();
}

// #416 Route 3 reachability gate. Prints the OHCI access counters at exit so the
// question "does anything in the guest actually operate this controller?" has an
// answer instead of an assumption. A USB HID mouse is the only route that REMOVES
// the ADB +/-63 ceiling rather than raising it (and is what a real NewWorld Mac
// used -- the 1998 iMac had no ADB port at all), but it is only worth building if
// a driver is there to enumerate it.
struct NsNativePointerDrain {
	NsPointerTraceRecord records[32];
	unsigned count, targets, dropped_targets, total;
	bool finish;
};

static void ns_native_pointer_drain_locked(void *opaque)
{
	NsNativePointerDrain *d = (NsNativePointerDrain *)opaque;
	if (d->finish)
		ns_pointer_trace_finish(&ns_native_pointer_trace, NS_PTR_SHUTDOWN,
			(uint16_t)UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
	while (d->count < 32 && ns_native_pointer_trace.drained < ns_native_pointer_trace.used)
		d->records[d->count++] = ns_native_pointer_trace.rows[ns_native_pointer_trace.drained++];
	d->targets = ns_native_pointer_trace.targets;
	d->dropped_targets = ns_native_pointer_trace.dropped_targets;
	d->total = ns_native_pointer_trace.used;
}

static void ns_native_pointer_print(const NsNativePointerDrain &d)
{
	static const char *kind[] = { "target", "sample", "commit", "duplicate", "final" };
	static const char *reason[] = { "window", "superseded", "untagged", "mode", "fallback", "reset", "port", "shutdown", "reset-unavailable" };
	for (unsigned i = 0; i < d.count; ++i) {
		const NsPointerTraceRecord &r = d.records[i];
		char bytes[16];
		const bool wide = r.report_length == 5;
		if (wide)
			snprintf(bytes, sizeof bytes, "%02x,%02x,%02x,%02x,%02x", r.buttons, r.dx_byte, r.dx_hi, r.dy_byte, r.dy_hi);
		else
			snprintf(bytes, sizeof bytes, "%02x,%02x,%02x", r.buttons, r.dx_byte, r.dy_byte);
		fprintf(stderr, "[NATIVE-POINTER] kind=%s order=%llu target_seq=%llu native_seq=%llu "
			"event_ns=%llu window=%u device=%u transport_generation=%u frame=%u elapsed=%u "
			"target=%d,%d raw_valid=%d raw=%d,%d observation=%llu post_commit=%d post_motion=%d "
			"report=%llu motion_report=%llu length=%u bytes=%s dx=%d dy=%d "
			"pending=%d,%d remaining=%d,%d reason=%s dropped_commits=%u dropped_motion=%u dropped_other=%u dropped_samples=%u duplicates=%u\n",
			kind[r.kind], (unsigned long long)r.order, (unsigned long long)r.target_sequence,
			(unsigned long long)r.native_sequence, (unsigned long long)r.event_ns,
			r.window, r.device, r.generation, r.frame, r.elapsed, r.target_x, r.target_y,
			(int)r.raw_valid, r.raw_x, r.raw_y, (unsigned long long)r.observation,
			(int)r.post_commit, (int)r.post_motion, (unsigned long long)r.report, (unsigned long long)r.motion_report,
			r.report_length, bytes, wide ? (int16_t)(r.dx_byte | r.dx_hi << 8) : (int8_t)r.dx_byte,
			wide ? (int16_t)(r.dy_byte | r.dy_hi << 8) : (int8_t)r.dy_byte, r.pending_x, r.pending_y, r.remaining_x, r.remaining_y,
			r.kind == NS_PTR_FINAL ? reason[r.reason] : "-", r.dropped_commits,
			r.dropped_motion, r.dropped_other, r.dropped_samples, r.duplicates);
	}
}

void NsNativePointerTraceDrain(void)
{
	if (!ns_native_pointer_trace_on) return;
	NsNativePointerDrain drain = {};
	if (MMIOBusTryPinnedRegion(ns_native_pointer_lock, ns_native_pointer_drain_locked, &drain))
		ns_native_pointer_print(drain);
}

static void ns_native_pointer_trace_finish(void)
{
	if (!ns_native_pointer_trace_on) return;
	NsNativePointerDrain drain = {};
	// Exit needs no following host event. Each snapshot is protected; printing
	// happens only after releasing the bus lock, never on a DMA/exception path.
	for (unsigned batch = 0; batch <= NS_PTR_ROWS / 32; ++batch) {
		drain = {}; drain.finish = true;
		if (!MMIOBusTryPinnedRegion(ns_native_pointer_lock, ns_native_pointer_drain_locked, &drain)) {
			fprintf(stderr, "[NATIVE-POINTER] UNMEASURED exit-snapshot-lock-unavailable\n");
			return;
		}
		ns_native_pointer_print(drain);
		if (drain.count < 32) break;
	}
	fprintf(stderr, "[NATIVE-POINTER] summary targets=%u target_cap=%u records=%u cap=%u "
		"dropped_targets=%u no-guest-health-or-causation-verdict\n",
		drain.targets, NS_PTR_TARGETS, drain.total, NS_PTR_ROWS, drain.dropped_targets);
}

static void ns_usb_ohci_report(void)
{
	ns_native_pointer_trace_finish();
	static const char *hcfs_name[4] = { "RESET", "RESUME", "OPERATIONAL", "SUSPEND" };
	const uint32_t hcfs = (newworld_machine.usb_ohci().last_hcfs >> 6) & 3u;
	fprintf(stderr, "[USB-GATE] OHCI accesses: reads=%llu writes=%llu resets=%u "
	        "doorbells=%llu port-resets=%llu port-enables=%llu remote-wakes=%llu "
	        "hcca-frame={writes=%llu failures=%llu} "
	        "schedule={eds=%llu tds=%llu naks=%llu stalls=%llu "
	        "done-wb=%llu deferred=%llu dma-failures=%llu "
	        "malformed=%llu} quiet={on=%d entries=%llu quiet-ticks=%llu "
	        "active-ticks=%llu wakes=%llu hid-retired=%d}\n",
	        (unsigned long long)newworld_machine.usb_ohci().reads, (unsigned long long)newworld_machine.usb_ohci().writes,
	        newworld_machine.usb_ohci().resets, (unsigned long long)newworld_machine.usb_ohci().doorbells,
	        (unsigned long long)newworld_machine.usb_ohci().port_resets,
	        (unsigned long long)newworld_machine.usb_ohci().port_enables,
	        (unsigned long long)newworld_machine.usb_ohci().remote_wakeups,
	        (unsigned long long)newworld_machine.usb_ohci().hcca_frame_writes,
	        (unsigned long long)newworld_machine.usb_ohci().hcca_frame_failures,
	        (unsigned long long)newworld_machine.usb_ohci().eds_visited,
	        (unsigned long long)newworld_machine.usb_ohci().tds_completed,
	        (unsigned long long)newworld_machine.usb_ohci().td_naks,
	        (unsigned long long)newworld_machine.usb_ohci().td_stalls,
	        (unsigned long long)newworld_machine.usb_ohci().done_writebacks,
	        (unsigned long long)newworld_machine.usb_ohci().done_write_deferrals,
	        (unsigned long long)newworld_machine.usb_ohci().dma_failures,
	        (unsigned long long)newworld_machine.usb_ohci().malformed_lists,
	        usb_ohci_quiet_on ? 1 : 0,
	        (unsigned long long)newworld_machine.usb_quiet_entries(),
	        (unsigned long long)newworld_machine.usb_quiet_ticks(),
	        (unsigned long long)newworld_machine.usb_active_ticks(),
	        (unsigned long long)newworld_machine.usb_ohci().quiet_wake_events,
	        newworld_machine.usb_hid_timer_retired() ? 1 : 0);
	if (usb_hid_mouse_on)
		fprintf(stderr, "[USB-HID] address=%u configured=%u protocol=%s "
		        "reports=%llu units={in=%llu out=%llu superseded=%llu} clamped=%llu td_len=%u "
		        "button-transitions={in=%llu out=%llu coalesced=%llu overflow=%llu} "
		        "host={selected=%u motion=%llu buttons=%llu lock-failures=%llu}\n",
		        (unsigned)newworld_machine.usb_hid_mouse().address,
		        (unsigned)newworld_machine.usb_hid_mouse().configured,
		        newworld_machine.usb_hid_mouse().protocol ? "report" : "boot",
		        (unsigned long long)newworld_machine.usb_hid_mouse().reports_sent,
		        (unsigned long long)newworld_machine.usb_hid_mouse().units_in,
		        (unsigned long long)newworld_machine.usb_hid_mouse().units_out,
		        (unsigned long long)newworld_machine.usb_hid_mouse().units_superseded,
		        (unsigned long long)newworld_machine.usb_hid_mouse().clamped_reports,
		        newworld_machine.usb_hid_mouse().last_td_len,
		        (unsigned long long)newworld_machine.usb_hid_mouse().button_queue.transitions_in,
		        (unsigned long long)newworld_machine.usb_hid_mouse().button_queue.transitions_out,
		        (unsigned long long)newworld_machine.usb_hid_mouse().button_queue.duplicates_coalesced,
		        (unsigned long long)newworld_machine.usb_hid_mouse().button_queue.overflow_dropped,
		        usb_mouse_selected ? 1u : 0u,
		        (unsigned long long)usb_host_mouse_route.motion_events,
		        (unsigned long long)usb_host_mouse_route.button_events,
		        (unsigned long long)usb_host_mouse_route.lock_failures);
	if (usb_hid_gamepad_on)
		fprintf(stderr, "[OHCI-GAMEPAD] address=%u configured=%u protocol=%s "
		        "reports=%llu state-updates=%llu virtual=%u port2=%08x\n",
		        (unsigned)newworld_machine.usb_hid_gamepad().address,
		        (unsigned)newworld_machine.usb_hid_gamepad().configured,
		        newworld_machine.usb_hid_gamepad().protocol ? "report" : "boot",
		        (unsigned long long)newworld_machine.usb_hid_gamepad().reports_sent,
		        (unsigned long long)newworld_machine.usb_hid_gamepad().state_updates,
		        usb_hid_gamepad_virtual_on ? 1u : 0u,
		        newworld_machine.usb_ohci().portstatus[1]);
	if (usb_mass_storage_on)
		fprintf(stderr, "[USB-MSD] address=%u configured=%u phase=%u "
		        "wrappers={cbw=%llu csw=%llu malformed=%llu failed=%llu} "
		        "blocks={read=%llu written=%llu} backend-errors=%llu "
		        "sense=%u/%02x/%02x port2=%08x\n",
		        (unsigned)newworld_machine.usb_mass_storage().address,
		        (unsigned)newworld_machine.usb_mass_storage().configured,
		        (unsigned)newworld_machine.usb_mass_storage().phase,
		        (unsigned long long)newworld_machine.usb_mass_storage().cbws,
		        (unsigned long long)newworld_machine.usb_mass_storage().csws,
		        (unsigned long long)newworld_machine.usb_mass_storage().malformed_cbws,
		        (unsigned long long)newworld_machine.usb_mass_storage().command_failures,
		        (unsigned long long)newworld_machine.usb_mass_storage().blocks_read,
		        (unsigned long long)newworld_machine.usb_mass_storage().blocks_written,
		        (unsigned long long)newworld_machine.usb_mass_storage().backend_errors,
		        (unsigned)newworld_machine.usb_mass_storage().sense_key,
		        (unsigned)newworld_machine.usb_mass_storage().sense_asc,
		        (unsigned)newworld_machine.usb_mass_storage().sense_ascq,
		        newworld_machine.usb_ohci().portstatus[1]);
	if (newworld_machine.usb_ohci().setup_trace_count) {
		uint32_t prefix_frames[32];
		const unsigned prefixes = UsbOhciEnumerationPrefixes(
		    &newworld_machine.usb_ohci(), prefix_frames, sizeof prefix_frames / sizeof prefix_frames[0]);
		fprintf(stderr, "[USB-HID] enumeration prefixes: count=%u repeats=%u starts=",
		        prefixes, prefixes ? prefixes - 1u : 0u);
		if (prefixes == 0)
			fprintf(stderr, "none");
		for (unsigned i = 0; i < prefixes; i++) {
			fprintf(stderr, "%sf%u", i ? "," : "", prefix_frames[i]);
			if (i > 0)
				fprintf(stderr, "(+%u)", prefix_frames[i] - prefix_frames[i - 1]);
		}
		fprintf(stderr, "\n");
		fprintf(stderr, "[USB-HID] setup trace:");
		for (unsigned i = 0; i < newworld_machine.usb_ohci().setup_trace_count; i++) {
			const uint8_t *s = newworld_machine.usb_ohci().setup_trace[i];
			fprintf(stderr, " f%u:%02x/%02x/%02x%02x/%02x%02x/%02x%02x",
			        newworld_machine.usb_ohci().setup_trace_frame[i],
			        s[0], s[1], s[3], s[2], s[5], s[4], s[7], s[6]);
		}
		fprintf(stderr, "\n");
	}
	if (newworld_machine.usb_ohci().port_trace_count) {
		fprintf(stderr, "[USB-HID] root-port trace:");
		for (unsigned i = 0; i < newworld_machine.usb_ohci().port_trace_count; i++)
			fprintf(stderr, " f%u:%c%u=%08x",
			        newworld_machine.usb_ohci().port_trace_frame[i],
			        newworld_machine.usb_ohci().port_trace_write[i] ? 'W' : 'R',
			        (unsigned)newworld_machine.usb_ohci().port_trace_port[i] + 1u,
			        newworld_machine.usb_ohci().port_trace_value[i]);
		fprintf(stderr, "\n");
	}
	if (newworld_machine.usb_ohci().control_trace_count) {
		fprintf(stderr, "[USB-HID] control-schedule trace:");
		for (unsigned i = 0; i < newworld_machine.usb_ohci().control_trace_count; i++) {
			const uint32_t *t = newworld_machine.usb_ohci().control_trace[i];
			fprintf(stderr, " head=%08x current=%08x ed=%08x/%08x/%08x/%08x",
			        t[0], t[1], t[2], t[3], t[4], t[5]);
		}
		fprintf(stderr, "\n");
	}
	if (newworld_machine.usb_ohci().cmd_trace_count) {
		fprintf(stderr, "[USB-HID] command-status trace:");
		for (unsigned i = 0; i < newworld_machine.usb_ohci().cmd_trace_count; i++) {
			const uint32_t *t = newworld_machine.usb_ohci().cmd_trace[i];
			fprintf(stderr, " f%u:v%08x:%08x>%08x:c%08x:h%08x:u%08x",
			        t[0], t[1], t[2], t[3], t[4], t[5], t[6]);
		}
		fprintf(stderr, "\n");
		if (newworld_machine.usb_ohci().producer_trace_enabled) {
			fprintf(stderr, "[USB-HID] control-producer trace:");
			for (unsigned i = 0; i < newworld_machine.usb_ohci().cmd_trace_count; i++) {
				const uint32_t *t = newworld_machine.usb_ohci().cmd_trace[i];
				if ((t[1] & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF)) == 0)
					continue;
				fprintf(stderr, " f%u:ppc=%08x:lr=%08x:r8=%08x:r9=%08x:"
				        "r16=%08x:r17=%08x:r22=%08x:r24=%08x:sp=%08x:stk=",
				        t[0], t[8], t[9], t[10], t[11], t[12], t[13], t[14], t[7], t[15]);
				for (unsigned j = 0; j < 8; j++)
					fprintf(stderr, "%s%08x", j ? "/" : "", t[16 + j]);
				if (t[24]) {
					fprintf(stderr, ":abi-frames=");
					for (unsigned j = 0; j < 16 && t[24 + j * 4]; j++) {
						const unsigned column = 24 + j * 4;
						fprintf(stderr, "%ssp=%08x,ret=%08x,call=%08x:%08x",
						        j ? "/" : "", t[column], t[column + 1],
						        t[column + 1] ? t[column + 1] - 4u : 0u,
						        t[column + 2]);
						if (t[column + 3])
							fprintf(stderr, "->%08x", t[column + 3]);
					}
				}
			}
			fprintf(stderr, "\n");
		}
	}
	if (newworld_machine.usb_ohci().control_chain_trace_count) {
		fprintf(stderr, "[USB-HID] latest control ED chain:");
		for (unsigned i = 0; i < newworld_machine.usb_ohci().control_chain_trace_count; i++) {
			const uint32_t *t = newworld_machine.usb_ohci().control_chain_trace[i];
			fprintf(stderr, " @%08x=%08x/%08x/%08x/%08x td=%08x/%08x/%08x/%08x",
			        t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8]);
		}
		fprintf(stderr, "\n");
	}
	fprintf(stderr, "[USB-GATE] HCFS=%s(%u) HCCA=0x%08x ctrl_head_ED=0x%08x "
	        "intstatus=0x%08x intenable=0x%08x port1=0x%08x frame=%u\n",
	        hcfs_name[hcfs], hcfs, newworld_machine.usb_ohci().hcca, newworld_machine.usb_ohci().ctrl_head_ed,
	        newworld_machine.usb_ohci().intstatus, newworld_machine.usb_ohci().intenable, newworld_machine.usb_ohci().portstatus[0],
	        UsbOhciFrameNumber(&newworld_machine.usb_ohci()));
	fprintf(stderr, "[USB-GATE] register reads:");
	for (unsigned i = 0; i < 64; i++)
		if (newworld_machine.usb_ohci().reg_reads[i])
			fprintf(stderr, " +%02x=%llu", i * 4,
			        (unsigned long long)newworld_machine.usb_ohci().reg_reads[i]);
	fprintf(stderr, "\n[USB-GATE] write trace:");
	for (unsigned i = 0; i < newworld_machine.usb_ohci().write_trace_count; i++)
		fprintf(stderr, " +%02x=%08x", newworld_machine.usb_ohci().write_trace_off[i],
		        newworld_machine.usb_ohci().write_trace_value[i]);
	fprintf(stderr, "\n");
	// State the verdict rather than leaving the counters to be read to suit a prior.
	const bool operational = (hcfs == 2);
	const bool lists = (newworld_machine.usb_ohci().hcca != 0);
	fprintf(stderr, "[USB-GATE] verdict: %s\n",
	        newworld_machine.usb_ohci().writes == 0
	          ? "NO driver touched the controller -- no USB stack on this boot; a HID "
	            "device would be invisible and Route 3 is BLOCKED here"
	          : (operational && lists
	             ? "a driver OWNS the controller (operational + HCCA set) -- it would "
	               "enumerate an attached device: Route 3 is LIVE"
	             : (operational
	                ? "operational but HCCA==0 -- driver started the controller without a "
	                  "periodic list; enumeration path incomplete"
	                : "poked but never made operational -- probably OF/ROM probing, not a "
	                  "driver taking ownership")));
}

// #328: UniNorth PCI config-mechanism stub (NS_M18_PCI_SCAN, default OFF). See
// dev_pci_config.h for the full WHY (the funnel disasm + the watchpoint-crash
// proof this is unbacked today). Gated OFF => a normal boot never registers
// these regions and is byte-identical.

/* #416/#480 PCI census. Apple's USB stack on the 9.2.1 CD ("USB Device
 * Extension", type ndrv/usbd) contains BOTH the host-controller driver (OHCIUIM) and
 * the mouse driver (USBHIDDriver) -- verified by reading the CD's own Extensions
 * folder. Its strings show it is PCI-based ("UIM - PCI PMC") and that it looks for
 * compatible="Keylargo", which our mac-io already publishes correctly (#212/#213).
 *
 * #480 now exposes OHCI coherently in both the OF tree and config space. Retain this
 * census because it distinguishes OF-described discovery from config cycles. */
static void ns_pci_cfg_report(void)
{
	const uint64_t total = newworld_machine.pci_config().addr_reads + newworld_machine.pci_config().addr_writes +
	                       newworld_machine.pci_config().data_reads + newworld_machine.pci_config().data_writes;
	fprintf(stderr, "[PCI-GATE] config-mechanism accesses: addr r/w=%llu/%llu "
	        "data r/w=%llu/%llu iack r/w=%llu/%llu\n",
	        (unsigned long long)newworld_machine.pci_config().addr_reads,
	        (unsigned long long)newworld_machine.pci_config().addr_writes,
	        (unsigned long long)newworld_machine.pci_config().data_reads,
	        (unsigned long long)newworld_machine.pci_config().data_writes,
	        (unsigned long long)newworld_machine.pci_config().iack_reads,
	        (unsigned long long)newworld_machine.pci_config().iack_writes);
	fprintf(stderr, "[PCI-GATE] verdict: %s\n",
	        total == 0
	          ? "the guest NEVER uses the PCI config mechanism -- exposing the OHCI as a "
	            "PCI function would not make it discoverable; Route 3 needs a different "
	            "binding channel"
	          : (usb_on
	             ? "the guest uses the PCI host mechanism; OHCI is also exposed as "
	               "00:1a.0 (driver ownership is decided by USB-GATE)"
	             : "the guest DOES walk PCI config space -- endpoint census is live"));
	if (ati_agp_topology_on) {
		fprintf(stderr, "[PCI-AGP-GATE] config-mechanism accesses: addr r/w=%llu/%llu "
		        "data r/w=%llu/%llu (UniNorth 00:0b.0 + ATI 00:10.0; "
		        "independent latch)\n",
		        (unsigned long long)newworld_machine.pci_agp_config().addr_reads,
		        (unsigned long long)newworld_machine.pci_agp_config().addr_writes,
		        (unsigned long long)newworld_machine.pci_agp_config().data_reads,
		        (unsigned long long)newworld_machine.pci_agp_config().data_writes);
	}
}

bool pci_scan_on = false;      // resolved once at bus bring-up

// #336: the display's BAR1 device and scheduler-owned 60.15 Hz producer.
// BAR0 remains direct-mapped scanout memory and owns no interrupt behavior.


// The EXT pending flag + configure seam live in sheepshaver_glue.cpp (declared
// in ppc-cpu.hpp, which this file does not include — file-scope externs by the
// established TriggerInterrupt/main.h pattern, not function-scope ones).
extern "C" uint32_t SheepExcMaxProgramSlot(void);  // [PROGRESS] max NK slot# delivered
extern "C" int      SheepDR68KStarted(void);        // [PROGRESS] 68k DR emulator fired
extern "C" void     SheepExcStats(uint64_t out[7]); // exc counters; out[6]=delivered_ext
/* #1126/#1128: gate for the delivered_ext field, so the normal-exit [EXC] line
 * matches the crash-path one exactly (glue: sheepshaver_glue.cpp). */
extern "C" int      SheepExcExtConfigured(void);
extern "C" uint32_t ns_m18_bootstate_read32(uint32_t ea); // #201-class detector: dual-page guest reader
extern "C" uint32_t SheepGetLiveIRPBase(void);      // [KDP-0x20] post-NK-cold-init (0 if not NW)
extern "C" void SheepExcExtSetPending(int asserted);
extern "C" void SheepExcExtConfigure(void);
// M7 Task A: the host once-per-assert-edge latch (NS_NW_HOST_IRQ; glue owns it).
extern "C" int SheepExcHostIrqAssert(void);
extern "C" void SheepExcHostIrqDeassert(void);
extern "C" void SheepExcHostIrqConfigure(void);
extern "C" int SheepExcHostIrqFormatStats(char *buf, int len);
// Resolved once at the newworld bring-up (default OFF; flip is Task C's LAST
// step). volatile-free plain bool: written once single-threaded before the
// timer/tick threads start, read-only afterwards.
bool nw_host_irq_on = false;
// M7 Task B-2 (sign-off shape (i)): the host source joins the PIC rail —
// resolved true only when BOTH NS_NW_HOST_IRQ and NS_NW_PIC are on (the
// staging is structurally tied to the PIC being registered: the fallback's
// IACK has no model to read otherwise — binding constraint 3, stated).
// Same write-once-single-threaded discipline as nw_host_irq_on.
bool nw_host_irq_pic_on = false;

// Byte-lane trampolines — the F16 DECISION ([STATIC-oracle]: LE VALUE-SWAP).
// QEMU maps KeyLargo's MPIC with the little-endian ops table; the model speaks
// NATURAL register values; the bus speaks ARCHITECTURAL values (what the BE
// guest's lwz yields). A BE lwz of an LE-mapped natural-value register yields
// bswap32(value) — so 32-bit accesses are value-swapped in BOTH directions.
// FALSIFIER (documented per rev 2 F16 — the guest has never read the PIC, so
// the oracle decides until live evidence exists): the FIRST live guest FRR
// read must observe 0x02003F00 (= bswap32(0x003F0002)); observing 0x003F0002
// falsifies the swap — guest evidence wins, flip to natural pass-through and
// record in EE-CHAIN-RECON.md. The first FRR read and first CTPR write are
// logged loud below (bounded-once lines; the macio-stub first-touch fprintf
// precedent for fault-reachable paths, §2g tension documented there).
static bool pic_trace_on();                     /* #290: defined below (write hook) */

extern "C" { volatile uint32_t g_ns_boot_generation = 1; }

/* #447 EOI-gate discriminator (default-ON, bounded, observation-only).
 *
 * The generation-2 wedge signature is `src 0x19 iacks=1 eois=0` with the
 * in-service bit held, which starves 267 later raises (svc_masked). The NK's PIH
 * emits EOI only when the IACK'd vector equals the halfword at [live IRP+0xf88]
 * -- the host EOI gate we stage once per PROCESS (irp_staged, below). Two
 * candidate roots produce the identical counter picture and this trace separates
 * them:
 *
 *   (a) STALE IRP -- generation 2 runs against generation 1's captured IRP, so
 *       the gate cell it reads is not the one the generation-2 NK built.
 *   (b) ORDERING -- the gate is correct and generation 1's vector-0x02 IACKs were
 *       EOI'd by the booted Mac OS PIH; generation 2 delivers a vector-0x02 raise
 *       during the cold window before that handler exists.
 *
 * (a) predicts a changed/zero gate or a live-IRP base that no longer matches the
 * generation-2 NK. (b) predicts a correct, unchanged gate with generation 1
 * showing the same un-gated vector and EOIs arriving from a guest instruction that
 * is NOT the NK PIH. Either way the discriminator is the pair (IACK vector, gate)
 * at the FIRST few IACKs of EACH generation, plus whether an EOI follows.
 *
 * This reads guest cells and prints; it changes no emulation state. */
/* Defined further down (with the rationale for why every fixed-address diagnostic
 * read needs it); declared here because this trace runs earlier in the file. */
static inline bool ns_guest_ram_readable(uint32 addr, uint32 len);

static void ns_pic_eoigate_trace(const char *what, uint32_t vec)
{
	static uint32_t traced_gen = 0;
	static int      budget     = 0;
	uint32_t gen = __atomic_load_n(&g_ns_boot_generation, __ATOMIC_ACQUIRE);
	if (gen != traced_gen) { traced_gen = gen; budget = 12; }
	if (budget <= 0)
		return;
	budget--;
	uint32_t live_irp = SheepGetLiveIRPBase();
	/* A NON-ZERO live IRP is not the same as a MAPPED one: on a LIGHT/OldWorld profile
	 * this resolves to the HEAVY forge base (0x68FF4000), whose page does not exist, and
	 * the reads below then fault. MEASURED: a bare `ss-slot-boot.sh` died with SIGSEGV at
	 * 0x400068ff4f18 = 0x68FF4000+0xf18 -- this exact expression. Same class as the note
	 * on ns_guest_ram_readable(); a trace must never crash the boot it is tracing. */
	const bool irp_ok = live_irp && ns_guest_ram_readable(live_irp + 0xf88, 4) &&
	                                ns_guest_ram_readable(live_irp + 0xf18, 4);
	uint32_t gate = irp_ok ? (uint32_t)ReadMacInt16(live_irp + 0xf88) : 0xffffu;
	uint32_t picbase = irp_ok ? ReadMacInt32(live_irp + 0xf18) : 0u;
	const char *pc_kind = "none";
	const uint32_t pc = ns_device_access_guest_pc(&pc_kind);
	fprintf(stderr, "[PIC-EOIGATE] gen=%u %-4s vec=0x%02x  live-IRP=0x%08x "
	        "[+0xf88] gate=0x%04x  [+0xf18] picbase=0x%08x  %s  "
	        "pc=0x%08x (%s)%s\n",
	        gen, what, vec, live_irp, gate, picbase,
	        (gate == vec) ? "MATCH->EOI-expected" : "MISMATCH->NK-PIH-will-skip-EOI",
	        pc, pc_kind, budget == 0 ? " (window exhausted)" : "");
}

static uint64_t openpic_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	uint64_t v = OpenPICRead(opaque, addr, size);
	if (size == 4) {
		v = (uint64_t)__builtin_bswap32((uint32_t)v);
		uint32_t off = addr - newworld_machine.openpic().base;
		if (off == 0xa0u || off == 0x200a0u)
			ns_pic_eoigate_trace("IACK", (uint32_t)v & 0xffu);
		// F16 falsifier observable: the first guest FRR read (glb+0x1000).
		/* #290/#3161: log PIC read-back values with exact access-time guest PC. */
		if (pic_trace_on()) {
			char what[32];
			if (off >= 0x10000u && off < 0x20000u)
				snprintf(what, sizeof what, "%s(src=0x%02x)",
				         ((off & 0x1fu) == 0x10u) ? "IDR" : "IVPR",
				         (unsigned)((off - 0x10000u) >> 5));
			else if (off == 0x1000u)                  snprintf(what, sizeof what, "FRR");
			else if (off == 0x80u || off == 0x20080u) snprintf(what, sizeof what, "CTPR");
			else if (off == 0xa0u || off == 0x200a0u) snprintf(what, sizeof what, "IACK");
			else snprintf(what, sizeof what, "?");
			const char *pc_kind = "none";
			const uint32_t pc = ns_device_access_guest_pc(&pc_kind);
			fprintf(stderr, "[PIC-TRACE] R off=0x%05x -> 0x%08x size=%u  %-16s "
			        "pc=0x%08x (%s)\n",
			        off, (uint32_t)v, size, what, pc, pc_kind);
		}
		static bool frr_logged = false;
		if (!frr_logged && (addr - newworld_machine.openpic().base) == 0x1000u) {
			frr_logged = true;
			fprintf(stderr, "[PIC] FIRST guest FRR read -> 0x%08x "
			        "(F16 falsifier: LE value-swap predicts 0x02003F00; "
			        "0x003F0002 falsifies the swap)\n", (uint32_t)v);
		}
	}
	return v;
}
/* #284/#3161 (NS_PIC_TRACE=1, default-OFF): log guest PIC register accesses
 * with exact access-time guest PC from ns_device_access_guest_pc() (no dispatch
 * observer bit armed; JIT jump cache stays LIVE). */
static bool pic_trace_on()
{
	static int cached = -1;
	if (cached < 0) {
		const char *e = getenv("NS_PIC_TRACE");
		cached = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		if (cached) ns_device_access_pc_16b_consumer_acquire();
	}
	return cached != 0;
}
static void openpic_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	if (size == 4)
		value = __builtin_bswap32((uint32_t)value);
	// CTPR reset-15 gate observable: distinguishes "guest hasn't initialized
	// the PIC" from "wiring broken" (W2-3 observability requirement).
	uint32_t off = addr - newworld_machine.openpic().base;
	if (pic_trace_on()) {
		char what[32];
		if (off >= 0x10000u && off < 0x20000u)
			snprintf(what, sizeof what, "%s(src=0x%02x)",
			         ((off & 0x1fu) == 0x10u) ? "IDR" : "IVPR",
			         (unsigned)((off - 0x10000u) >> 5));
		else if (off == 0x80u || off == 0x20080u) snprintf(what, sizeof what, "CTPR");
		else if (off == 0xb0u || off == 0x200b0u) snprintf(what, sizeof what, "EOI");
		else snprintf(what, sizeof what, "?");
		const char *pc_kind = "none";
		const uint32_t pc = ns_device_access_guest_pc(&pc_kind);
		fprintf(stderr, "[PIC-TRACE] W off=0x%05x val=0x%08x size=%u  %-16s "
		        "pc=0x%08x (%s)\n",
		        off, (uint32_t)value, size, what, pc, pc_kind);
	}
	if (off == 0xb0u || off == 0x200b0u)
		ns_pic_eoigate_trace("EOI", (uint32_t)value & 0xffu);
	if (off == 0x80u || off == 0x20080u) {
		static bool ctpr_logged = false;
		if (!ctpr_logged) {
			ctpr_logged = true;
			fprintf(stderr, "[PIC] FIRST guest CTPR write: 0x%08x "
			        "(reset gate 15 %s)\n", (uint32_t)value,
			        ((uint32_t)value & 0xFu) < 15u ? "OPENS" : "still closed");
		}
	}
	OpenPICWrite(opaque, addr, size, value);
}

/* #194/#3161 (NS_M18_ATA_TRACE=N, default-OFF): bounded taskfile/DBDMA
 * transaction stream with exact access-time guest instruction PC attribution
 * (ns_device_access_guest_pc, holding no dispatch observer bit). This is
 * deliberately observation-only: the wrappers call the same model entry points
 * once and return their exact values. As with NS_PIC_TRACE, fprintf is
 * diagnostic-only on the fault path; never enable it for an acceptance run. */
// #3493: split cached check from cold env parse so hot ATA PIO data words
// inline the steady-state check without an out-of-line call per word.
static unsigned ata_trace_limit_cached = ~0u;

static __attribute__((noinline)) unsigned ata_trace_limit_parse_cold()
{
	const char *e = getenv("NS_M18_ATA_TRACE");
	unsigned v = (e && *e && strcmp(e, "0") != 0) ? (unsigned)strtoul(e, NULL, 0) : 0u;
	if (v == 1u) v = 256u;
	if (v) ns_device_access_pc_16b_consumer_acquire();
	ata_trace_limit_cached = v;
	return v;
}

static inline unsigned ata_trace_limit()
{
	const unsigned v = ata_trace_limit_cached;
	if (__builtin_expect(v != ~0u, 1))
		return v;
	return ata_trace_limit_parse_cold();
}

static bool ata_trace_take(unsigned *ordinal)
{
	static unsigned count = 0;
	const unsigned limit = ata_trace_limit();
	if (!limit || count >= limit) return false;
	*ordinal = ++count;
	return true;
}

/* #336/#3161 shutdown frontier (NS_M18_ATA_CMD_RING=N, default-OFF): retain only
 * command-register writes, including their taskfile inputs, exact issuing PPC
 * instruction PC (ns_device_access_guest_pc, holding no dispatch observer bit),
 * and status/error result. The ordinary ATA trace above is transaction-complete,
 * so it exhausts a bounded budget during boot long before Shutdown Manager
 * flushes the disk. This ring stays silent on the bus path and dumps at exit; it
 * changes no taskfile value, command, IRQ, or return. */
struct AtaCmdRingRecord {
	uint64_t ordinal;
	uint32_t pc;
	uint8_t command;
	uint8_t features;
	uint8_t seccount;
	uint8_t lba_low;
	uint8_t lba_mid;
	uint8_t lba_high;
	uint8_t device;
	uint8_t status_before;
	uint8_t error_before;
	uint8_t status_after;
	uint8_t error_after;
};

enum { ATA_CMD_RING_CAP = 256 };
static AtaCmdRingRecord ata_cmd_ring[ATA_CMD_RING_CAP];
static uint64_t ata_cmd_ring_total;
static uint64_t ata_boot_command_total;
extern "C" void ns_ofci_ata_epoch_reset(void);
static unsigned ata_cmd_ring_limit;
static bool ata_cmd_ring_parsed;

/* #1151: command 856 is an 18-sector PIO WRITE.  Its command-register write
 * only opens the first FIFO; it is not the transaction boundary.  Preserve
 * the issuing taskfile tuple until dev_ata closes the final sector so the OF-CI
 * epoch cannot be attributed to command acceptance or an intermediate drain. */
struct AtaEpochPendingWrite {
	bool armed;
	uint64_t ordinal;
	uint8_t command;
	uint8_t seccount;
	uint32_t lba;
};

static AtaEpochPendingWrite ata_epoch_pending_write;
extern "C" void ns_ofci_ata_epoch_reset(void)
{
	ata_boot_command_total = 0;
	ata_epoch_pending_write = {};
}

static void ata_cmd_ring_dump()
{
	const uint64_t shown64 = ata_cmd_ring_total < ata_cmd_ring_limit
	                       ? ata_cmd_ring_total : ata_cmd_ring_limit;
	const unsigned shown = (unsigned)shown64;
	const uint64_t first = ata_cmd_ring_total - shown64;
	fprintf(stderr, "[ATA-CMD-RING] writes=%llu showing_last=%u\n",
	        (unsigned long long)ata_cmd_ring_total, shown);
	for (unsigned i = 0; i < shown; i++) {
		const AtaCmdRingRecord &r =
			ata_cmd_ring[(unsigned)((first + i) % ata_cmd_ring_limit)];
		fprintf(stderr,
		        "[ATA-CMD] #%llu cmd=%02x feat=%02x sc=%02x "
		        "lba=%02x:%02x:%02x dev=%02x pc=%08x "
		        "before=%02x/%02x after=%02x/%02x\n",
		        (unsigned long long)r.ordinal, (unsigned)r.command,
		        (unsigned)r.features, (unsigned)r.seccount,
		        (unsigned)r.lba_high, (unsigned)r.lba_mid,
		        (unsigned)r.lba_low, (unsigned)r.device, r.pc,
		        (unsigned)r.status_before, (unsigned)r.error_before,
		        (unsigned)r.status_after, (unsigned)r.error_after);
	}
}

static bool ata_cmd_ring_enabled()
{
	if (!ata_cmd_ring_parsed) {
		ata_cmd_ring_parsed = true;
		const char *e = getenv("NS_M18_ATA_CMD_RING");
		if (e && *e && strcmp(e, "0") != 0) {
			unsigned n = (unsigned)strtoul(e, NULL, 0);
			if (n == 1u) n = 64u;
			if (n > ATA_CMD_RING_CAP) n = ATA_CMD_RING_CAP;
			ata_cmd_ring_limit = n;
			if (ata_cmd_ring_limit) {
				ns_device_access_pc_16b_consumer_acquire();
				atexit(ata_cmd_ring_dump);
			}
		}
	}
	return ata_cmd_ring_limit != 0;
}

/* #436 v02.13 frontier (NS_M18_ATA_ACCESS_RING=N, default-OFF): retain the
 * final taskfile accesses and the device state on both sides of each access.
 * The ordinary bounded trace is consumed during enumeration, before the older
 * ROM's last in-service PIO READ.  An exit-only ring answers whether that guest
 * handler is polling Status/AltStatus, acknowledging INTRQ, or draining Data;
 * it does not print, change a register, or retire an interrupt on the bus path. */
struct AtaAccessRingRecord {
	uint64_t first_ordinal;
	uint64_t last_ordinal;
	uint64_t repeats;
	uint64_t value;
	uint32_t pc;
	uint16_t off;
	uint8_t size;
	uint8_t write;
	uint8_t status_before;
	uint8_t status_after;
	uint8_t command_before;
	uint8_t command_after;
	uint8_t irq_pending_before;
	uint8_t irq_pending_after;
	uint8_t irq_asserted_before;
	uint8_t irq_asserted_after;
	uint16_t data_idx_before;
	uint16_t data_idx_after;
	uint16_t data_len_before;
	uint16_t data_len_after;
};

enum { ATA_ACCESS_RING_CAP = 256 };
static AtaAccessRingRecord ata_access_ring[ATA_ACCESS_RING_CAP];
static uint64_t ata_access_ring_total;
static uint64_t ata_access_ring_entries;
static unsigned ata_access_ring_limit;
static bool ata_access_ring_parsed;
static pthread_mutex_t ata_access_ring_mutex = PTHREAD_MUTEX_INITIALIZER;

static bool ata_access_ring_same(const AtaAccessRingRecord &a,
	                             const AtaAccessRingRecord &b)
{
	return a.value == b.value && a.pc == b.pc && a.off == b.off &&
	       a.size == b.size && a.write == b.write &&
	       a.status_before == b.status_before && a.status_after == b.status_after &&
	       a.command_before == b.command_before && a.command_after == b.command_after &&
	       a.irq_pending_before == b.irq_pending_before &&
	       a.irq_pending_after == b.irq_pending_after &&
	       a.irq_asserted_before == b.irq_asserted_before &&
	       a.irq_asserted_after == b.irq_asserted_after &&
	       a.data_idx_before == b.data_idx_before && a.data_idx_after == b.data_idx_after &&
	       a.data_len_before == b.data_len_before && a.data_len_after == b.data_len_after;
}

static void ata_access_ring_dump()
{
	/* SIGTERM teardown can begin atexit before the emulation thread has fully
	 * stopped. The observer-only lock makes this a coherent snapshot instead of
	 * printing slots while that thread overwrites them. */
	pthread_mutex_lock(&ata_access_ring_mutex);
	const uint64_t shown64 = ata_access_ring_entries < ata_access_ring_limit
	                       ? ata_access_ring_entries : ata_access_ring_limit;
	const unsigned shown = (unsigned)shown64;
	const uint64_t first = ata_access_ring_entries - shown64;
	/* #3161: pc= is the exact access-time guest PC (ns_device_access_guest_pc)
	 * with zero dispatch-observer cost; no separate PC-tracking switch needed. */
	fprintf(stderr, "[ATA-ACCESS-RING] accesses=%llu runs=%llu showing_last=%u pc_source=access\n",
	        (unsigned long long)ata_access_ring_total,
	        (unsigned long long)ata_access_ring_entries, shown);
	for (unsigned i = 0; i < shown; i++) {
		const AtaAccessRingRecord &r =
			ata_access_ring[(unsigned)((first + i) % ata_access_ring_limit)];
		fprintf(stderr,
		        "[ATA-ACCESS] #%llu..%llu x%llu %c task+%03x size=%u value=%08llx "
		        "pc=%08x status=%02x->%02x cmd=%02x->%02x "
		        "irq=%u/%u->%u/%u fifo=%u/%u->%u/%u\n",
		        (unsigned long long)r.first_ordinal,
		        (unsigned long long)r.last_ordinal,
		        (unsigned long long)r.repeats, r.write ? 'W' : 'R',
		        (unsigned)r.off, (unsigned)r.size,
		        (unsigned long long)r.value, r.pc,
		        (unsigned)r.status_before, (unsigned)r.status_after,
		        (unsigned)r.command_before, (unsigned)r.command_after,
		        (unsigned)r.irq_pending_before, (unsigned)r.irq_asserted_before,
		        (unsigned)r.irq_pending_after, (unsigned)r.irq_asserted_after,
		        (unsigned)r.data_idx_before, (unsigned)r.data_len_before,
		        (unsigned)r.data_idx_after, (unsigned)r.data_len_after);
	}
	pthread_mutex_unlock(&ata_access_ring_mutex);
}

// #3493: split cached check from cold env parse so hot ATA PIO data words
// inline the steady-state check without an out-of-line call per word.
static __attribute__((noinline)) bool ata_access_ring_parse_cold()
{
	ata_access_ring_parsed = true;
	const char *e = getenv("NS_M18_ATA_ACCESS_RING");
	if (e && *e && strcmp(e, "0") != 0) {
		unsigned n = (unsigned)strtoul(e, NULL, 0);
		if (n == 1u) n = 64u;
		if (n > ATA_ACCESS_RING_CAP) n = ATA_ACCESS_RING_CAP;
		ata_access_ring_limit = n;
		if (ata_access_ring_limit) {
			ns_device_access_pc_16b_consumer_acquire();
			atexit(ata_access_ring_dump);
		}
	}
	// Report the effective limit on the first taskfile callback. An absent
	// exit dump alone cannot distinguish recording off from a lost drain.
	if (e)
		fprintf(stderr, "[ATA-ACCESS-RING-CONFIG] limit=%u\n", ata_access_ring_limit);
	return ata_access_ring_limit != 0;
}

static inline bool ata_access_ring_enabled()
{
	if (__builtin_expect(ata_access_ring_parsed, 1))
		return ata_access_ring_limit != 0;
	return ata_access_ring_parse_cold();
}

static AtaAccessRingRecord ata_access_ring_begin(uint32_t off, unsigned size,
	                                              bool write, uint64_t value)
{
	AtaAccessRingRecord record = {};
	record.value = value;
	record.pc = ns_device_access_guest_pc(NULL);
	record.off = (uint16_t)off;
	record.size = (uint8_t)size;
	record.write = write ? 1 : 0;
	record.status_before = newworld_machine.ata().status;
	record.command_before = newworld_machine.ata().cur_cmd;
	record.irq_pending_before = newworld_machine.ata().irq_pending;
	record.irq_asserted_before = newworld_machine.ata().irq_asserted;
	record.data_idx_before = (uint16_t)newworld_machine.ata().data_idx;
	record.data_len_before = (uint16_t)newworld_machine.ata().data_len;
	return record;
}

static void ata_access_ring_finish(AtaAccessRingRecord &record, uint64_t value)
{
	record.value = value;
	record.status_after = newworld_machine.ata().status;
	record.command_after = newworld_machine.ata().cur_cmd;
	record.irq_pending_after = newworld_machine.ata().irq_pending;
	record.irq_asserted_after = newworld_machine.ata().irq_asserted;
	record.data_idx_after = (uint16_t)newworld_machine.ata().data_idx;
	record.data_len_after = (uint16_t)newworld_machine.ata().data_len;
	pthread_mutex_lock(&ata_access_ring_mutex);
	const uint64_t ordinal = ata_access_ring_total + 1;
	if (ata_access_ring_entries != 0) {
		AtaAccessRingRecord &last = ata_access_ring[
			(unsigned)((ata_access_ring_entries - 1) % ata_access_ring_limit)];
		if (ata_access_ring_same(last, record)) {
			last.last_ordinal = ordinal;
			last.repeats++;
			ata_access_ring_total++;
			pthread_mutex_unlock(&ata_access_ring_mutex);
			return;
		}
	}
	record.first_ordinal = record.last_ordinal = ordinal;
	record.repeats = 1;
	ata_access_ring[ata_access_ring_entries % ata_access_ring_limit] = record;
	ata_access_ring_entries++;
	ata_access_ring_total++;
	pthread_mutex_unlock(&ata_access_ring_mutex);
}

/* QEMU's Core99 MacIO IDE aperture declares DEVICE_LITTLE_ENDIAN. AtaRead and
 * AtaWrite deliberately speak natural ATA word values (the same values emitted
 * by QEMU's ide_data_readw trace); MMIOBus callbacks speak architectural values
 * as observed by the big-endian PPC guest. Convert only the multi-byte Data port.
 * Taskfile/control registers are byte accesses and are unchanged. The transform
 * is involutive, so the same helper covers PIO reads and writes. */
static uint64_t ata_pmac_bus_value(uint32_t addr, unsigned size, uint64_t value)
{
	if (addr - ATA_CORE99_BASE != ATA_REG_DATA)
		return value;
	if (size == 2)
		return (uint64_t)__builtin_bswap16((uint16_t)value);
	if (size == 4)
		return (uint64_t)__builtin_bswap32((uint32_t)value);
	return value;
}

static __attribute__((noinline)) uint64_t ata_bus_read_slow(
	void *opaque, uint32_t addr, unsigned size, uint32_t off, bool record_access)
{
	AtaAccessRingRecord access;
	if (record_access)
		access = ata_access_ring_begin(off, size, false, 0);
	const uint64_t prev_act = newworld_machine.ata().sectors_read + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects;
	const uint64_t value = ata_pmac_bus_value(addr, size, AtaRead(opaque, addr, size));
	if (record_access)
		ata_access_ring_finish(access, value);
	if (off == ATA_REG_DATA &&
	    (newworld_machine.ata().sectors_read + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects) != prev_act)
		ns_console_publish_shared_ata_activity();
	unsigned n;
	if (__builtin_expect(ata_trace_take(&n), 0))
		fprintf(stderr, "[ATA-TRACE] #%u R task+%03x size=%u -> %08llx "
		        "pc=%08x status=%02x cmd=%02x fifo=%u/%u\n",
		        n, addr - ATA_CORE99_BASE, size, (unsigned long long)value,
		        ns_device_access_guest_pc(NULL), (unsigned)newworld_machine.ata().status, (unsigned)newworld_machine.ata().cur_cmd,
		        newworld_machine.ata().data_idx, newworld_machine.ata().data_len);
	return value;
}

static uint64_t ata_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	const uint32_t off = addr - ATA_CORE99_BASE;
	const bool record_access = ata_access_ring_enabled();
	// #3242: fast path for PIO Data-port reads when diagnostics are inactive;
	// cold path is noinline so steady-state 16-bit PIO avoids a 224B stack frame.
	if (__builtin_expect(off == ATA_REG_DATA && !record_access && !ata_trace_limit(), 1)) {
		const uint64_t prev_act = newworld_machine.ata().sectors_read + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects;
		const uint64_t raw = AtaRead(opaque, addr, size);
		const uint64_t value = (size == 2) ? (uint64_t)__builtin_bswap16((uint16_t)raw)
		                     : (size == 4) ? (uint64_t)__builtin_bswap32((uint32_t)raw)
		                                   : raw;
		if (__builtin_expect((newworld_machine.ata().sectors_read + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects) != prev_act, 0))
			ns_console_publish_shared_ata_activity();
		return value;
	}
	return ata_bus_read_slow(opaque, addr, size, off, record_access);
}

/* ============================================================================
 * #1151 NS_M18_ATA_CALLER=N (default-OFF, read-only, exit-only)
 *
 * WHY.  `I1151-ATA-859-COMPLETION.md` proved the disk park is ABOVE the KeyLargo
 * driver: command #859 completes cleanly, its INTRQ is raised AND acknowledged,
 * and the driver then performs zero device accesses for ~150 s.  What survives is
 * "the request that would become #860 is never SUBMITTED".  That question is about
 * the driver's CLIENT, and when #1151 was written every existing PC field was the
 * retired block-entry tracker (`ns_jit_last_block_pc`); #3161 replaced those with
 * exact access-time instruction PCs (`ns_device_access_guest_pc`), while this
 * observer continues to walk the full PowerPC + 68k caller stack.
 *
 * WHAT.  At each ATA command-register write we take an architectural register
 * snapshot (engine-blind: the shared powerpc_registers file, not a JIT-only hook)
 * and walk the PowerPC stack back chain from r1 — frame = [r1], return address =
 * [frame + 8] — to recover the CALL STACK of whoever submitted the command.  The
 * records go into a ring and are printed at exit.  Nothing is written to guest
 * memory, no taskfile value, command, IRQ or return is changed, and the bus path
 * only stores into the ring.
 *
 * POSITIVE CONTROL, intrinsic and per record.  The AArch64 JIT has a register
 * allocator, so the architectural GPR copy can be stale inside a block.  Every
 * record therefore carries two checks taken from the driver's own disassembled
 * issue routine (`stb r0,0x70(r28)` at 0x000b4240):
 *     ok_base : r28 == the taskfile base this write landed on
 *     ok_cmd  : (r0 & 0xff) == the command byte actually written
 * A record whose checks fail is printed with `CTL=BAD` and must NOT be read.  A
 * run whose records are all BAD is an INCONCLUSIVE run, not a measured zero.
 * ==========================================================================*/
extern "C" int ns_m18_active_arch_snapshot(uint32_t *gprs_out, uint32_t *lr_out,
                                           uint32_t *ctr_out, uint32_t *pc_out);

enum { ATA_CALLER_FRAMES = 20, ATA_CALLER_RING_CAP = 320, K68_FRAMES = 12, K68_CODE_FRAMES = 12,
       K68_ABOVE_WORDS = 384, K68_ABOVE_CODE = 24, K68_PB_WORDS = 24 };

struct AtaCallerRecord {
	uint64_t ordinal;
	uint32_t command;
	uint32_t lba28;
	uint32_t seccount;
	uint32_t lr;
	uint32_t r1, r0, r2, r3, r4, r5, r24, r27, r28, r29, r30, r31;
	uint32_t frame_ra[ATA_CALLER_FRAMES];
	uint32_t outer_frame;      /* the last frame the PPC back chain reached */
	uint32_t stop_next;        /* the back-chain word that ended the walk */
	uint32_t outer_words[24];  /* that frame's contents, captured live */
	/* #1151 switch-frame decode (this lane).  The walk stops because stop_next
	 * is ODD in every record on both arms - the Mixed Mode Manager's 68k<->PPC
	 * switch-frame marker.  Under the standard convention the marked word is the
	 * saved 68k A7, so sf_ptr = stop_next & ~1 and sf_words is a bounded read of
	 * the 68k stack at that point.  BOTH of those are hypotheses; the fields are
	 * captured RAW so a distribution can accept or reject them.  Nothing here is
	 * interpreted in the emulator. */
	uint32_t sf_ptr;           /* stop_next & ~1u - candidate saved 68k A7 */
	uint32_t sf_words[16];     /* memory at sf_ptr .. sf_ptr+0x3c */
	/* 68k A6 link-chain walk from sf_ptr: frame = [frame], ra = [frame+4].
	 * Bounded to K68_FRAMES, read-only, never fabricates - a frame that fails
	 * the (even, nonzero, in-RAM, strictly increasing) test truncates the walk. */
	uint32_t k68_ra[K68_FRAMES];
	uint32_t k68_fp[K68_FRAMES];
	uint8_t  k68_frames;
	/* 64 bytes of 68k code centred on the innermost two return addresses, so
	 * the CALL SITE and the instruction the routine returns to can be
	 * disassembled offline.  code0 covers k68_ra[0]-0x20 .. +0x1c. */
	uint32_t code0[16], code1[16];
	uint32_t code0_at, code1_at;
	/* 64 bytes of 68k code centred on EACH frame's return address, so the whole
	 * 68k call stack can be disassembled offline.  kcode_at[f] = 0 means the
	 * address failed the plausibility test and nothing was read. */
	uint32_t kcode[K68_CODE_FRAMES][16];
	uint32_t kcode_at[K68_CODE_FRAMES];
	/* ---- #1151 ABOVE the A6 chain: the CLIENT of the Device Manager ---------
	 * The A6 link chain dies at the 68k disk driver's entry, which is not
	 * A6-linked (it cleans up with `lea $10(a7),a7`).  Everything above the
	 * outermost A6 frame is still the same 68k stack, just A7-relative, so it is
	 * captured RAW here and decoded offline - the emulator interprets nothing.
	 *
	 * The innermost six longwords have a layout that the frame-10 disassembly
	 * fixes exactly (`move.l #err,-(a7) / move.l #enable,-(a7) / move.l d1,-(a7)
	 * / move.l a0,-(a7) / bsr.w`):
	 *     above_words[0] = saved A6      [1] = return address into the entry
	 *     [2] = a0  (the driver-entry argument)   [3] = d1
	 *     [4] = dReadEnable/dWriteEnable          [5] = readErr/writErr
	 * so `pb_ptr = above_words[2]` and pb_words is a bounded read of the block
	 * it points at.  Both are captured, never assumed. */
	uint32_t above_at;
	uint32_t above_words[K68_ABOVE_WORDS];
	uint32_t pb_ptr;
	uint8_t  pb_ok;
	uint32_t pb_words[K68_PB_WORDS];
	/* 64 bytes of 68k code centred on each stack word above the argument block
	 * that could be a return address (even, in mapped RAM/ROM).  ab_off[] is the
	 * word index it came from, so a candidate can be tied to its stack slot. */
	uint32_t ab_code[K68_ABOVE_CODE][16];
	uint32_t ab_code_at[K68_ABOVE_CODE];
	uint8_t  ab_off[K68_ABOVE_CODE];
	uint8_t  ab_codes;
	uint32_t below_words[8];   /* outer_frame-0x20 .. outer_frame-4 */
	uint8_t  sf_ok;            /* sf_ptr was a plausible guest RAM pointer */
	uint32_t elapsed_ms;
	uint8_t  frames;
	uint8_t  have_regs;
	uint8_t  ok_base;
	uint8_t  ok_cmd;
};

static AtaCallerRecord ata_caller_ring[ATA_CALLER_RING_CAP];
static uint64_t ata_caller_seen;      /* every command-register write */
static uint64_t ata_caller_total;     /* records actually retained */
static unsigned ata_caller_limit;
static bool ata_caller_parsed;
static uint64_t ata_caller_ok_records;
/* NS_M18_ATA_CALLER_FROM=N: retain the WINDOW [N, N+limit) instead of the last
 * `limit` commands.  The park arm stops at 859 so the tail ring already covers
 * its divergence, but the matched-media control issues ~4,240 and its first
 * divergence is at #794 - a tail ring would miss it entirely. */
static uint64_t ata_caller_from;

static void ata_caller_dump()
{
	const uint64_t shown64 = ata_caller_total < ata_caller_limit
	                       ? ata_caller_total : ata_caller_limit;
	const unsigned shown = (unsigned)shown64;
	const uint64_t first = ata_caller_total - shown64;
	fprintf(stderr, "[ATA-CALLER] commands=%llu retained=%llu showing=%u "
	        "window_from=%llu control_ok=%llu\n",
	        (unsigned long long)ata_caller_seen,
	        (unsigned long long)ata_caller_total, shown,
	        (unsigned long long)ata_caller_from,
	        (unsigned long long)ata_caller_ok_records);
	if (ata_caller_total && ata_caller_ok_records == 0)
		fprintf(stderr, "[ATA-CALLER] INCONCLUSIVE: every record failed its "
		        "intrinsic control (stale architectural GPRs) - do not read them\n");
	for (unsigned i = 0; i < shown; i++) {
		const AtaCallerRecord &r =
			ata_caller_ring[(unsigned)((first + i) % ata_caller_limit)];
		fprintf(stderr,
		        "[ATA-CALLER] #%llu cmd=%02x sc=%02x lba=%07x CTL=%s%s regs=%u "
		        "lr=%08x r1=%08x r0=%08x r2=%08x r3=%08x r4=%08x r5=%08x "
		        "r24=%08x r27=%08x r28=%08x r29=%08x r30=%08x r31=%08x stack=",
		        (unsigned long long)r.ordinal, r.command, r.seccount, r.lba28,
		        r.ok_base ? "OK" : "BAD", r.ok_cmd ? " r0hit" : "",
		        (unsigned)r.have_regs, r.lr, r.r1, r.r0, r.r2, r.r3, r.r4, r.r5,
		        r.r24, r.r27, r.r28, r.r29, r.r30, r.r31);
		for (unsigned f = 0; f < r.frames; f++)
			fprintf(stderr, "%s%08x", f ? "," : "", r.frame_ra[f]);
		fprintf(stderr, "%s t=%u.%03us outer=%08x stop_next=%08x outer_words=",
		        r.frames ? "" : "(none)", r.elapsed_ms / 1000u,
		        r.elapsed_ms % 1000u, r.outer_frame, r.stop_next);
		for (unsigned w = 0; w < 24; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.outer_words[w]);
		fprintf(stderr, " below=");
		for (unsigned w = 0; w < 8; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.below_words[w]);
		fprintf(stderr, " sf_ptr=%08x sf_ok=%u sf_words=", r.sf_ptr,
		        (unsigned)r.sf_ok);
		for (unsigned w = 0; w < 16; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.sf_words[w]);
		fprintf(stderr, " k68=%u k68_ra=", (unsigned)r.k68_frames);
		for (unsigned f = 0; f < r.k68_frames; f++)
			fprintf(stderr, "%s%08x@%08x", f ? "," : "", r.k68_ra[f], r.k68_fp[f]);
		fprintf(stderr, "%s code0_at=%08x code0=", r.k68_frames ? "" : "(none)",
		        r.code0_at);
		for (unsigned w = 0; w < 16; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.code0[w]);
		fprintf(stderr, " code1_at=%08x code1=", r.code1_at);
		for (unsigned w = 0; w < 16; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.code1[w]);
		for (unsigned f = 0; f < K68_CODE_FRAMES; f++) {
			if (!r.kcode_at[f]) continue;
			fprintf(stderr, " kc%u_at=%08x kc%u=", f, r.kcode_at[f], f);
			for (unsigned w = 0; w < 16; w++)
				fprintf(stderr, "%s%08x", w ? "," : "", r.kcode[f][w]);
		}
		fprintf(stderr, " above_at=%08x above=", r.above_at);
		for (unsigned w = 0; w < K68_ABOVE_WORDS; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.above_words[w]);
		fprintf(stderr, " pb_ptr=%08x pb_ok=%u pb=", r.pb_ptr, (unsigned)r.pb_ok);
		for (unsigned w = 0; w < K68_PB_WORDS; w++)
			fprintf(stderr, "%s%08x", w ? "," : "", r.pb_words[w]);
		for (unsigned c = 0; c < r.ab_codes; c++) {
			fprintf(stderr, " ab%u_off=%u ab%u_at=%08x ab%u=",
			        c, (unsigned)r.ab_off[c], c, r.ab_code_at[c], c);
			for (unsigned w = 0; w < 16; w++)
				fprintf(stderr, "%s%08x", w ? "," : "", r.ab_code[c][w]);
		}
		fprintf(stderr, "\n");
	}
}

static bool ata_caller_enabled()
{
	if (!ata_caller_parsed) {
		ata_caller_parsed = true;
		const char *f = getenv("NS_M18_ATA_CALLER_FROM");
		if (f && *f) ata_caller_from = strtoull(f, NULL, 0);
		const char *e = getenv("NS_M18_ATA_CALLER");
		if (e && *e && strcmp(e, "0") != 0) {
			unsigned n = (unsigned)strtoul(e, NULL, 0);
			if (n == 1u) n = 64u;
			if (n > ATA_CALLER_RING_CAP) n = ATA_CALLER_RING_CAP;
			ata_caller_limit = n;
			if (ata_caller_limit)
				atexit(ata_caller_dump);
		}
	}
	return ata_caller_limit != 0;
}

/* Plausible guest RAM pointer for a PowerPC stack frame.  Deliberately loose:
 * a rejected frame truncates the walk (visible as a short stack), it never
 * fabricates one. */
static inline bool ata_caller_plausible_frame(uint32_t p)
{
	return p != 0 && (p & 3u) == 0 && p < 0x70000000u;
}

/* #1151: is [a, a+len) safely readable guest memory?
 *
 * WHY THIS EXISTS.  The first version of the 68k walk below used the same loose
 * `< 0x70000000` bound as the PowerPC frame test and read 12 code windows per
 * record off recovered return addresses.  A recovered address that is garbage is
 * expected - the walk is heuristic - but a garbage address between RAMSize and
 * 0x70000000 is UNMAPPED, and ReadMacInt32 there SIGSEGVs the emulator.  It did:
 * two park runs died at ATA command 47 with SIGSEGV and had to be discarded.  An
 * observation site must never be able to kill the run it is observing, so every
 * read the walk makes is now bounded by the actual mapped RAM and ROM windows. */
static inline bool ata_caller_readable(uint32_t a, uint32_t len)
{
	if (len == 0 || a + len < a) return false;
	if (a + len <= RAMSize) return true;
	return a >= (uint32_t)ROM_BASE &&
	       a + len <= (uint32_t)ROM_BASE + (uint32_t)ROM_AREA_SIZE;
}

static void ata_caller_record(uint32_t base, uint8_t command)
{
	const uint64_t ordinal = ++ata_caller_seen;
	if (ata_caller_from) {
		if (ordinal < ata_caller_from) return;
		if (ata_caller_total >= ata_caller_limit) return;   /* window filled */
	}
	AtaCallerRecord r = {};
	r.ordinal = ordinal;
	r.command = command;
	r.seccount = newworld_machine.ata().seccount;
	r.lba28 = ((uint32_t)(newworld_machine.ata().device & 0x0f) << 24) |
	          ((uint32_t)newworld_machine.ata().lba_high << 16) |
	          ((uint32_t)newworld_machine.ata().lba_mid << 8) | (uint32_t)newworld_machine.ata().lba_low;

	uint32_t g[32], lr = 0, ctr = 0, pc = 0;
	r.have_regs = (uint8_t)ns_m18_active_arch_snapshot(g, &lr, &ctr, &pc);
	if (r.have_regs) {
		r.lr = lr;
		r.r0 = g[0]; r.r1 = g[1]; r.r2 = g[2]; r.r3 = g[3]; r.r4 = g[4];
		r.r5 = g[5]; r.r24 = g[24]; r.r27 = g[27];
		r.r28 = g[28]; r.r29 = g[29]; r.r30 = g[30]; r.r31 = g[31];
		/* THE control is r28: the driver loaded it from memory well before the
		 * store (lwz r28,0xc(r30)), so a live architectural copy proves the
		 * long-lived registers the stack walk depends on are coherent.
		 * r0 is NOT a control - lbz r0,0x27(r31) / stb r0,0x70(r28) are adjacent,
		 * so the register allocator keeps r0 in a host register and never spills
		 * it; its mismatch is EXPECTED and is reported, not counted. */
		r.ok_base = (uint8_t)(g[28] == base && lr == 0x000b4234u);
		r.ok_cmd  = (uint8_t)((g[0] & 0xffu) == command);
		if (r.ok_base) ata_caller_ok_records++;

		uint32_t frame = g[1];
		for (unsigned i = 0; i < ATA_CALLER_FRAMES; i++) {
			if (!ata_caller_plausible_frame(frame)) break;
			const uint32_t next = ReadMacInt32(frame);
			r.outer_frame = frame;
			r.stop_next = next;
			if (!ata_caller_plausible_frame(next) || next <= frame) break;
			r.frame_ra[r.frames++] = ReadMacInt32(next + 8);
			frame = next;
		}
		/* The outermost frame is where the PPC back chain dies.  Its contents are
		 * the evidence for WHAT it dies into (a 68k switch frame, a zero
		 * terminator, a bogus pointer), which is the whole question of who the
		 * ATA Manager's client is. */
		if (r.outer_frame) {
			for (unsigned w = 0; w < 24; w++)
				r.outer_words[w] = ReadMacInt32(r.outer_frame + w * 4);
			if (r.outer_frame >= 0x20u)
				for (unsigned w = 0; w < 8; w++)
					r.below_words[w] =
						ReadMacInt32(r.outer_frame - 0x20u + w * 4);
		}
		/* Candidate saved 68k A7.  A 68k stack pointer is only 2-byte aligned,
		 * so the plausibility test is deliberately weaker than the PowerPC frame
		 * test above: nonzero, even, inside the guest RAM window.  A rejected
		 * pointer leaves sf_ok=0 and sf_words all zero - it never fabricates. */
		r.sf_ptr = r.stop_next & ~1u;
		if (r.sf_ptr != 0 && (r.sf_ptr & 1u) == 0 &&
		    ata_caller_readable(r.sf_ptr, 0x40u)) {
			r.sf_ok = 1;
			for (unsigned w = 0; w < 16; w++)
				r.sf_words[w] = ReadMacInt32(r.sf_ptr + w * 4);
			uint32_t fp = r.sf_ptr;
			for (unsigned f = 0; f < K68_FRAMES; f++) {
				if (fp == 0 || (fp & 1u) != 0 ||
				    !ata_caller_readable(fp, 8u)) break;
				const uint32_t next = ReadMacInt32(fp);
				r.k68_fp[r.k68_frames] = fp;
				r.k68_ra[r.k68_frames] = ReadMacInt32(fp + 4);
				r.k68_frames++;
				if (next <= fp) break;   /* 68k stacks grow down: outer > inner */
				fp = next;
			}
			/* Code windows.  A 68k return address is even and in the guest RAM
			 * or ROM window; anything else is refused rather than read. */
			const uint32_t cand[2] = { r.k68_frames > 0 ? r.k68_ra[0] : 0u,
			                           ReadMacInt32(r.sf_ptr + 8) };
			uint32_t *dst[2] = { r.code0, r.code1 };
			uint32_t *at[2] = { &r.code0_at, &r.code1_at };
			for (unsigned f = 0; f < K68_CODE_FRAMES && f < r.k68_frames; f++) {
				const uint32_t a = r.k68_ra[f];
				if (a < 0x40u || (a & 1u) != 0 ||
				    !ata_caller_readable(a - 0x20u, 0x40u)) continue;
				r.kcode_at[f] = a - 0x20u;
				for (unsigned w = 0; w < 16; w++)
					r.kcode[f][w] = ReadMacInt32(a - 0x20u + w * 4);
			}
			for (unsigned c = 0; c < 2; c++) {
				const uint32_t a = cand[c];
				if (a < 0x40u || (a & 1u) != 0 ||
				    !ata_caller_readable(a - 0x20u, 0x40u)) continue;
				*at[c] = a - 0x20u;
				for (unsigned w = 0; w < 16; w++)
					dst[c][w] = ReadMacInt32(a - 0x20u + w * 4);
			}
			/* ---- #1151: the stack ABOVE the outermost A6 frame ---------------
			 * Read-only, bounded by ata_caller_readable exactly like the walk
			 * above, and it never fabricates: a slot that is not readable stays
			 * zero and is reported as zero. */
			if (r.k68_frames) {
				const uint32_t top = r.k68_fp[r.k68_frames - 1];
				if (top && (top & 1u) == 0) {
					r.above_at = top;
					for (unsigned w = 0; w < K68_ABOVE_WORDS; w++)
						if (ata_caller_readable(top + w * 4, 4u))
							r.above_words[w] = ReadMacInt32(top + w * 4);
					/* The frame-10 call sequence fixes above_words[2] as the
					 * driver-entry's a0 argument. */
					const uint32_t pb = r.above_words[2];
					if (pb && (pb & 1u) == 0 &&
					    ata_caller_readable(pb, K68_PB_WORDS * 4)) {
						r.pb_ok = 1;
						for (unsigned w = 0; w < K68_PB_WORDS; w++)
							r.pb_words[w] = ReadMacInt32(pb + w * 4);
					}
					r.pb_ptr = pb;
					/* Candidate return addresses above the six-longword
					 * argument block.  Offline disassembly decides which are
					 * real; capturing more than one is the honest form. */
					for (unsigned w = 6;
					     w < K68_ABOVE_WORDS && r.ab_codes < K68_ABOVE_CODE; w++) {
						const uint32_t a = r.above_words[w];
						if (a < 0x40u || (a & 1u) != 0) continue;
						if (!ata_caller_readable(a - 0x20u, 0x40u)) continue;
						const unsigned k = r.ab_codes++;
						r.ab_off[k] = (uint8_t)w;
						r.ab_code_at[k] = a - 0x20u;
						for (unsigned q = 0; q < 16; q++)
							r.ab_code[k][q] = ReadMacInt32(a - 0x20u + q * 4);
					}
				}
			}
		}
		{
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			static uint64_t t0;
			const uint64_t now = (uint64_t)ts.tv_sec * 1000u + ts.tv_nsec / 1000000u;
			if (!t0) t0 = now;
			r.elapsed_ms = (uint32_t)(now - t0);
		}
	}
	ata_caller_ring[ata_caller_total % ata_caller_limit] = r;
	ata_caller_total++;
}

static __attribute__((noinline)) void ata_bus_write_slow(
	void *opaque, uint32_t addr, unsigned size, uint64_t value, uint32_t off, bool record_access)
{
	uint64_t command_ordinal = 0;
	uint8_t command_seccount = 0;
	uint32_t command_lba = 0;
	if (__builtin_expect(off == ATA_REG_COMMAND, 0)) {
		command_ordinal = ++ata_boot_command_total;
		command_seccount = newworld_machine.ata().seccount;
		command_lba = (uint32_t)newworld_machine.ata().lba_low |
		    ((uint32_t)newworld_machine.ata().lba_mid << 8) | ((uint32_t)newworld_machine.ata().lba_high << 16);
		ata_epoch_pending_write.armed =
		    command_ordinal == 856 && (uint8_t)value == ATA_CMD_WRITE_SECTORS;
		if (ata_epoch_pending_write.armed) {
			ata_epoch_pending_write.ordinal = command_ordinal;
			ata_epoch_pending_write.command = (uint8_t)value;
			ata_epoch_pending_write.seccount = command_seccount;
			ata_epoch_pending_write.lba = command_lba;
		}
	}
	AtaAccessRingRecord access;
	if (record_access)
		access = ata_access_ring_begin(off, size, true, value);
	const bool record_command =
		off == ATA_REG_COMMAND && ata_cmd_ring_enabled();
	/* #1151: taken BEFORE AtaWrite so the guest's registers still describe the
	 * issuing instruction (the device model can re-enter nothing here, but the
	 * ordering is the honest one). */
	if (__builtin_expect(off == ATA_REG_COMMAND && ata_caller_enabled(), 0))
		ata_caller_record(ATA_CORE99_BASE, (uint8_t)value);
	AtaCmdRingRecord record;
	if (__builtin_expect(record_command, 0)) {
		record = {};
		record.ordinal = ata_cmd_ring_total + 1;
		record.pc = ns_device_access_guest_pc(NULL);
		record.command = (uint8_t)value;
		record.features = newworld_machine.ata().features;
		record.seccount = newworld_machine.ata().seccount;
		record.lba_low = newworld_machine.ata().lba_low;
		record.lba_mid = newworld_machine.ata().lba_mid;
		record.lba_high = newworld_machine.ata().lba_high;
		record.device = newworld_machine.ata().device;
		record.status_before = newworld_machine.ata().status;
		record.error_before = newworld_machine.ata().error;
	}
	/* The final DATA write enters flush_write_sector with no sectors queued
	 * behind the buffered one.  Snapshot that condition before AtaWrite, then
	 * require dev_ata's successful terminal state afterward.  A backend error
	 * also clears cur_cmd, but leaves ERR set and therefore cannot forge ATA856. */
	const bool pending_final_sector = ata_epoch_pending_write.armed &&
	    off == ATA_REG_DATA && newworld_machine.ata().cur_cmd == ATA_CMD_WRITE_SECTORS &&
	    newworld_machine.ata().sectors_left == 0 && newworld_machine.ata().data_len != 0 &&
	    newworld_machine.ata().data_idx + size >= newworld_machine.ata().data_len;
	const uint64_t prev_act = newworld_machine.ata().sectors_written + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects;
	AtaWrite(opaque, addr, size, ata_pmac_bus_value(addr, size, value));
	if (__builtin_expect(pending_final_sector, 0)) {
		if (newworld_machine.ata().cur_cmd == 0 &&
		    (newworld_machine.ata().status & (ATA_SR_BSY | ATA_SR_DRQ | ATA_SR_ERR)) == 0) {
			ns_nk_integrity_ata_terminal(ata_epoch_pending_write.ordinal,
			    ata_epoch_pending_write.command,
			    ata_epoch_pending_write.seccount,
			    ata_epoch_pending_write.lba, newworld_machine.ata().status, newworld_machine.ata().error);
			ofci_claim_epoch_ata_terminal(ata_epoch_pending_write.ordinal,
			    ata_epoch_pending_write.command,
			    ata_epoch_pending_write.seccount,
			    ata_epoch_pending_write.lba, newworld_machine.ata().status, newworld_machine.ata().error);
		}
		ata_epoch_pending_write.armed = false;
	}
	if (record_access)
		ata_access_ring_finish(access, value);
	if (off == ATA_REG_COMMAND ||
	    (off == ATA_REG_DATA &&
	     (newworld_machine.ata().sectors_written + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects) != prev_act))
		ns_console_publish_shared_ata_activity();
	if (__builtin_expect(record_command, 0)) {
		record.status_after = newworld_machine.ata().status;
		record.error_after = newworld_machine.ata().error;
		ata_cmd_ring[ata_cmd_ring_total % ata_cmd_ring_limit] = record;
		ata_cmd_ring_total++;
	}
	unsigned n;
	if (__builtin_expect(ata_trace_take(&n), 0))
		fprintf(stderr, "[ATA-TRACE] #%u W task+%03x size=%u val=%08llx "
		        "pc=%08x status=%02x cmd=%02x fifo=%u/%u\n",
		        n, addr - ATA_CORE99_BASE, size, (unsigned long long)value,
		        ns_device_access_guest_pc(NULL), (unsigned)newworld_machine.ata().status, (unsigned)newworld_machine.ata().cur_cmd,
		        newworld_machine.ata().data_idx, newworld_machine.ata().data_len);
}

static void ata_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	const uint32_t off = addr - ATA_CORE99_BASE;
	const bool record_access = ata_access_ring_enabled();
	// #3242: fast path for PIO Data-port writes when diagnostics are inactive;
	// cold path is noinline so steady-state 16-bit PIO avoids a large stack frame.
	if (__builtin_expect(off == ATA_REG_DATA && !record_access &&
	                     !ata_epoch_pending_write.armed && !ata_trace_limit(), 1)) {
		const uint64_t prev_act = newworld_machine.ata().sectors_written + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects;
		const uint64_t swapped = (size == 2) ? (uint64_t)__builtin_bswap16((uint16_t)value)
		                       : (size == 4) ? (uint64_t)__builtin_bswap32((uint32_t)value)
		                                     : value;
		AtaWrite(opaque, addr, size, swapped);
		if (__builtin_expect((newworld_machine.ata().sectors_written + newworld_machine.ata().atapi.blocks_read + newworld_machine.ata().atapi.guest_ejects) != prev_act, 0))
			ns_console_publish_shared_ata_activity();
		return;
	}
	ata_bus_write_slow(opaque, addr, size, value, off, record_access);
}

// Same MacIO IDE aperture byte-order contract as ata_pmac_bus_value (see its
// comment) — the multi-byte Data port needs the architectural byte-swap; taskfile
// registers are byte accesses and are unchanged. Keyed off the DEVICE's own base
// (not a fixed macro) since NS_M18_ATAPI_BASE_OVERRIDE can relocate it at runtime.
static uint64_t atapi_pmac_bus_value(uint32_t base, uint32_t addr, unsigned size, uint64_t value)
{
	if (addr - base != ATAPI_REG_DATA)
		return value;
	if (size == 2)
		return (uint64_t)__builtin_bswap16((uint16_t)value);
	if (size == 4)
		return (uint64_t)__builtin_bswap32((uint32_t)value);
	return value;
}

/* #367 RE (NS_M18_ATAPI_TRACE=N, default-OFF): bounded register-access trace for
 * the native ATAPI device, mirroring NS_M18_ATA_TRACE above exactly (same bounded
 * counter idiom, same observation-only contract — the wrappers call the model
 * entry point once and log its exact value; fprintf is diagnostic-only, never
 * enable for an acceptance run). Added to discriminate whether the ROM's ATA
 * Manager ever issues a real probe/command against this device or stalls before
 * one is attempted. */
static unsigned atapi_trace_limit()
{
	static unsigned cached = ~0u;
	if (cached == ~0u) {
		const char *e = getenv("NS_M18_ATAPI_TRACE");
		cached = (e && *e && strcmp(e, "0") != 0) ? (unsigned)strtoul(e, NULL, 0) : 0u;
		if (cached == 1u) cached = 256u;
		if (cached) ns_device_access_pc_16b_consumer_acquire();
	}
	return cached;
}

static bool atapi_trace_take(unsigned *ordinal)
{
	static unsigned count = 0;
	const unsigned limit = atapi_trace_limit();
	if (!limit || count >= limit) return false;
	*ordinal = ++count;
	return true;
}

static uint64_t atapi_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	const AtapiDevice *d = (const AtapiDevice *)opaque;
	const uint64_t value = atapi_pmac_bus_value(d->base, addr, size, AtapiRead(opaque, addr, size));
	if (addr - d->base == ATAPI_REG_DATA)
		ns_console_publish_standalone_atapi_activity();
	unsigned n;
	if (atapi_trace_take(&n))
		fprintf(stderr, "[ATAPI-TRACE] #%u R task+%03x size=%u -> %08llx "
		        "pc=%08x status=%02x error=%02x dev=%02x\n",
		        n, addr - d->base, size, (unsigned long long)value,
		        ns_device_access_guest_pc(NULL), (unsigned)d->status, (unsigned)d->error,
		        (unsigned)d->device);
	return value;
}

static void atapi_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AtapiDevice *d = (AtapiDevice *)opaque;
	AtapiWrite(opaque, addr, size, atapi_pmac_bus_value(d->base, addr, size, value));
	const uint32_t off = addr - d->base;
	if (off == ATAPI_REG_DATA || off == ATAPI_REG_COMMAND)
		ns_console_publish_standalone_atapi_activity();
	unsigned n;
	if (atapi_trace_take(&n))
		fprintf(stderr, "[ATAPI-TRACE] #%u W task+%03x size=%u val=%08llx "
		        "pc=%08x status=%02x error=%02x dev=%02x\n",
		        n, addr - d->base, size, (unsigned long long)value,
		        ns_device_access_guest_pc(NULL), (unsigned)d->status, (unsigned)d->error,
		        (unsigned)d->device);
}

// #449 exploration: bind the DBDMA descriptor executor to real guest memory and
// to dev_ata's PIO FIFO. dev_ata already completes a command's data SYNCHRONOUSLY
// on the Command-register write (load_read_sector/cmd_write_sectors), so by the
// time a guest driver programs a descriptor list and sets RUN, d->buf already
// holds (or is ready to receive) the sector bytes for the CURRENT sector; each
// full 512-byte drain auto-advances dev_ata to the next sector (data_read/
// data_write in dev_ata.cpp) exactly as a polled PIO driver draining the Data
// port would. So the bridge below just drives the Data port programmatically
// instead of via a CPU MMIO access, and moves the bytes to/from guest RAM via
// the DBDMA-bound memory callback. This is model-level plumbing, NOT a captured
// real descriptor-traffic contract (no live guest DBDMA program has been
// measured yet -- see docs/newworld-boot/BOOT-MEDIA-FORMATS.md's "Native ATAPI
// census" section for the state of that measurement work).
/* #1959: DSErrCode for NS_LOWMEM_WRITE_OBS's pre/post-bomb split.  Read straight from the flat
 * host view (big-endian), NOT through ReadMacInt16: the observer is called from inside the
 * data-MMU transaction and the vm.hpp write path, and a host read here must not re-enter the
 * paged-MMU consult.  The flat view is where the running system keeps $0AF0 (#1959 decode). */
uint16_t lmwo_read_af0(void)
{
	const uint8_t *p = (const uint8_t *)(VMBaseDiff + 0xaf0);
	return (uint16_t)((p[0] << 8) | p[1]);
}

/* #1959 step 2: the guest timebase at a matched NS_FP_TBSTORE_WATCH store, so the stream file
 * can show how old the stored "now" was.  VirtClockTB is what mftb returns on this arm when the
 * virtual clock is active (it bumps a CPU-thread read counter, nothing else); before the clock
 * is initialised this returns 0, which the report prints as tb_now_s=0. */
uint64_t fptb_read_tb(void)
{
	return VirtClockReady(&g_virt_clock) ? VirtClockTB(&g_virt_clock) : 0;
}

/* #1937/#1959 step-3 NS_FP_TBSTORE_WATCH extension: host services for a T1/T2 capture.  The
 * recorder reads guest memory only at a trigger, on the CPU thread, while RAM is mapped: a
 * bounded copy from the flat NATMEM view (guest physical, the same view NS_EXIT_RAMDUMP writes),
 * refusing anything outside RAM instead of faulting.  The RAM image reuses NS_EXIT_RAMDUMP's
 * chunked writer (sheepshaver_glue.cpp). */
extern "C" void ns_ram_image_write(const char *path, const char *tag);
int fptb_read_guest(uint32_t pa, void *dst, uint32_t n)
{
	if (RAMBaseHost == NULL || pa < RAMBase || (uint64_t)(pa - RAMBase) + n > (uint64_t)RAMSize)
		return -1;
	memcpy(dst, RAMBaseHost + (pa - RAMBase), n);
	return 0;
}

static int ata_dbdma_memory(void *opaque, uint32_t guest_addr, void *buf, size_t len, int write)
{
	(void)opaque;
	if (len == 0 || len > 65536)
		return -1;
	const uint32_t end = guest_addr + (uint32_t)len;
	if (end < guest_addr)
		return -1;   // overflow
	// Guest DMA targets are ordinary RAM buffers (driver-allocated staging
	// areas); unlike the diagnostic mem_search helper this bridge does not
	// need to also cover ROM/kernel-data, since nothing legitimately DMAs
	// disk data into those regions.
	if (guest_addr < RAMBase || end > RAMBase + RAMSize)
		return -1;
	// DBDMA supplies a bus physical address, not a CPU effective address.
	// An EA accessor can remap an already-resolved descriptor/payload through
	// the current CPU map; use the owned RAM backing, as the OHCI DMA path does.
	// Otherwise DMA can read or overwrite a different RAM page.
	uint8_t *host = RAMBaseHost + (guest_addr - RAMBase);
	if (write) {
		/* #1959: a bus-master write addresses PHYSICAL memory (the descriptor carries a bus
		 * address the guest driver computed), so it is reported to the aliased-write observer. */
		ns_lmwo_note(NS_LMWO_AGENT_DMA, guest_addr,
		             (uint32_t)((uintptr)host - (uintptr)VMBaseDiff), (uint32_t)len, 0);
		memcpy(host, buf, len);
	} else {
		memcpy(buf, host, len);
	}
	return 0;
}

static int usb_ohci_memory(void *opaque, uint32_t physical_addr,
                           void *buf, size_t len, int write)
{
	(void)opaque;
	if (len == 0)
		return -1;
	const uint32_t end = physical_addr + (uint32_t)len;
	if (end < physical_addr || physical_addr < RAMBase ||
	    end > RAMBase + RAMSize)
		return -1;
	/* OHCI addresses are physical bus-master addresses. Do not pass them
	 * through the CPU's effective-address translation. */
	uint8_t *host = RAMBaseHost + (physical_addr - RAMBase);
	if (write) {
		ns_lmwo_note(NS_LMWO_AGENT_DMA, physical_addr, physical_addr, (uint32_t)len, 0); /* #1959 */
		memcpy(host, buf, len);
	} else {
		memcpy(buf, host, len);
	}
	return 0;
}

/* #2670: GMAC descriptor rings and frame buffers are bus-master DMA at guest-
 * physical addresses, exactly like OHCI's lists: no CPU translation, RAM only.
 * Anything outside RAM fails the transfer and dev_gmac counts it (dma_failures)
 * rather than touching host memory. */
static int gmac_memory(void *opaque, uint32_t physical_addr,
                       void *buf, size_t len, int write)
{
	(void)opaque;
	if (len == 0)
		return -1;
	const uint32_t end = physical_addr + (uint32_t)len;
	if (end < physical_addr || physical_addr < RAMBase ||
	    end > RAMBase + RAMSize)
		return -1;
	uint8_t *host = RAMBaseHost + (physical_addr - RAMBase);
	if (write) {
		ns_lmwo_note(NS_LMWO_AGENT_DMA, physical_addr, physical_addr, (uint32_t)len, 0);
		memcpy(host, buf, len);
	} else {
		memcpy(buf, host, len);
	}
	return 0;
}

static void nw_ata_dma_kick(void *);
static std::atomic<uint64_t> g_atapi_pacing_pending_deadline{0};

static uint64_t nw_atapi_pacing_clock(void *)
{
	return VirtClockNowNS(&g_virt_clock);
}

static int ata_dbdma_transfer(DbdmaChannel *chan, void *opaque, int output,
                               uint32_t guest_addr, uint32_t request,
                               int is_last, uint32_t *residual)
{
	(void)is_last;
	AtaDevice *dev = (AtaDevice *)opaque;
	if (ata_atapi_dma_on || ata_disk_dma_on) {
		/* #2524 + fixed-disk MWDMA prototype: move active DMA phase in bulk
		 * through ata_dbdma_memory (preserving the NK split-gap coherence
		 * route). When neither fixed-disk nor packet DMA has an active data
		 * phase, return NOT_READY so the channel stays ACTIVE until the device
		 * kicks it. The older PIO bridge below runs only with NS_M18_ATA_DBDMA_BIND. */
		static uint8_t dma_local[65536];
		if (ata_disk_dma_on && AtaDiskDmaActive(dev)) {
			if (request > sizeof(dma_local))
				return -1;
			uint32_t moved = 0;
			int rc;
			if (output) {
				if (AtaDiskDmaActive(dev) != 2)
					return -1;
				if (DbdmaReadGuest(chan, guest_addr, dma_local, request))
					return -1;
				rc = AtaDiskDmaWrite(dev, dma_local, request, &moved);
			} else {
				rc = AtaDiskDmaRead(dev, dma_local, request, &moved);
				if (rc == ATA_DMA_OK && moved &&
				    DbdmaWriteGuest(chan, guest_addr, dma_local, moved))
					return -1;
			}
			if (rc == ATA_DMA_OK) {
				*residual = request - moved;
				ns_console_publish_shared_ata_activity();
				return DBDMA_XFER_OK;
			}
			if (rc == ATA_DMA_NOT_READY)
				return DBDMA_XFER_NOT_READY;
			return -1;
		}
		if (ata_atapi_dma_on && !output) {
			if (request > sizeof(dma_local))
				return -1;
			uint32_t moved = 0;
			const int rc = AtaAtapiDmaRead(dev, dma_local, request, &moved);
			if (rc == ATA_DMA_OK) {
				if (moved && DbdmaWriteGuest(chan, guest_addr, dma_local, moved))
					return -1;
				*residual = request - moved;
				ns_console_publish_shared_ata_activity();
				return DBDMA_XFER_OK;
			}
			if (rc != ATA_DMA_NOT_READY)
				return -1;
			const uint64_t deadline = AtapiPacingDeadlineNs(&dev->atapi);
			if (deadline != 0 && g_event_sched) {
				uint64_t prev = g_atapi_pacing_pending_deadline.load(std::memory_order_acquire);
				if (prev != deadline &&
				    g_atapi_pacing_pending_deadline.compare_exchange_strong(
				        prev, deadline, std::memory_order_acq_rel)) {
					g_event_sched->schedule_at(deadline, 0, [dev, deadline]() {
						struct WakeCtx { AtaDevice *d; uint64_t fired_deadline; } ctx = { dev, deadline };
						MMIOBusWithRegion(DBDMA_ATA_CORE99_BASE, [](void *p) {
							MMIOBusWithRegion(ATA_CORE99_BASE, [](void *q) {
								WakeCtx *wc = (WakeCtx *)q;
								uint64_t expected = wc->fired_deadline;
								g_atapi_pacing_pending_deadline.compare_exchange_strong(
								    expected, 0, std::memory_order_acq_rel);
								if (AtapiServicePacing(&wc->d->atapi))
									nw_ata_dma_kick(NULL);
							}, p);
						}, &ctx);
					}, true);
				}
				return DBDMA_XFER_NOT_READY;
			}
			if (AtaAtapiDmaActive(dev))
				return DBDMA_XFER_NOT_READY;
		} else if (ata_disk_dma_on) {
			uint32_t moved = 0;
			(void)(output ? AtaDiskDmaWrite(dev, NULL, 0, &moved)
			              : AtaDiskDmaRead(dev, NULL, 0, &moved));
		}
		if (!ata_dbdma_bind_on)
			return DBDMA_XFER_NOT_READY;
	}
	if (request == 0 || (request & 1) || request > sizeof(dev->buf)) {
		// Real KeyLargo ATA DMA moves whole 16-bit words; an odd or
		// over-sized single-descriptor request is outside the modeled
		// contract. Report full residual rather than guessing.
		*residual = request;
		return -1;
	}

	uint8_t local[ATA_SECTOR_SIZE];
	if (output) {
		// OUTPUT descriptor: memory -> device (e.g. WRITE SECTORS payload).
		if (DbdmaReadGuest(chan, guest_addr, local, request))
			return -1;
		for (uint32_t i = 0; i < request; i += 2) {
			uint16_t word = (uint16_t)local[i] | ((uint16_t)local[i + 1] << 8);
			AtaWrite(dev, ATA_CORE99_BASE + ATA_REG_DATA, 2, word);
		}
		ns_console_publish_shared_ata_activity();
	} else {
		// INPUT descriptor: device -> memory (e.g. READ SECTORS payload).
		for (uint32_t i = 0; i < request; i += 2) {
			const uint32_t word = (uint32_t)AtaRead(dev, ATA_CORE99_BASE + ATA_REG_DATA, 2);
			local[i] = (uint8_t)word;
			local[i + 1] = (uint8_t)(word >> 8);
		}
		ns_console_publish_shared_ata_activity();
		if (DbdmaWriteGuest(chan, guest_addr, local, request))
			return -1;
	}
	*residual = 0;
	return 0;
}

struct AtaDbdmaLockedOp {
	void *opaque;
	uint32_t addr;
	unsigned size;
	uint64_t value;
	bool write;
};

static void ata_dbdma_under_ata_lock(void *ctx)
{
	AtaDbdmaLockedOp *op = (AtaDbdmaLockedOp *)ctx;
	if (op->write)
		DbdmaWrite(op->opaque, op->addr, op->size, op->value);
	else
		op->value = DbdmaRead(op->opaque, op->addr, op->size);
}

static uint64_t ata_dbdma_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	/* Serialize DBDMA register/transfer activity with ATA_CORE99_BASE so RPC
	 * optical swaps, phase capture, and taskfile writes (which invoke
	 * nw_ata_dma_kick under ATA_CORE99_BASE) cannot race ata_dbdma_transfer.
	 * Global lock order is strictly DBDMA_ATA_CORE99_BASE -> ATA_CORE99_BASE
	 * -> OPENPIC_CORE99_BASE; ATA_CORE99_BASE holders never lock DBDMA. */
	AtaDbdmaLockedOp op = { opaque, addr, size, 0, false };
	if (!ata_on || !MMIOBusWithRegion(ATA_CORE99_BASE, ata_dbdma_under_ata_lock, &op))
		op.value = DbdmaRead(opaque, addr, size);
	const uint64_t value = op.value;
	unsigned n;
	if (ata_trace_take(&n))
		fprintf(stderr, "[ATA-TRACE] #%u R dbdma+%02x size=%u -> %08llx pc=%08x\n",
		        n, addr - DBDMA_ATA_CORE99_BASE, size,
		        (unsigned long long)value, ns_device_access_guest_pc(NULL));
	return value;
}

static void ata_dbdma_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AtaDbdmaLockedOp op = { opaque, addr, size, value, true };
	if (!ata_on || !MMIOBusWithRegion(ATA_CORE99_BASE, ata_dbdma_under_ata_lock, &op))
		DbdmaWrite(opaque, addr, size, value);
	unsigned n;
	if (ata_trace_take(&n))
		fprintf(stderr, "[ATA-TRACE] #%u W dbdma+%02x size=%u val=%08llx pc=%08x\n",
		        n, addr - DBDMA_ATA_CORE99_BASE, size,
		        (unsigned long long)value, ns_device_access_guest_pc(NULL));
}

// PIC output -> the CPU-side EXT pending flag + kick (rev 2 F5). Runs under
// the PIC region lock on whatever thread mutated the PIC (CPU thread via
// guest MMIO fault, or the scheduler-pump thread via NS_SCC_RX_INJECT ->
// SCC lock -> PIC lock). Must touch NO device locks (the pic->device
// direction is forbidden by the documented lock order); it only writes the
// single-copy-atomic flag and kicks the CPU thread on the ASSERT edge
// (TriggerInterrupt — the DEC-expiry idiom; pthread_kill is async-safe).
static void nw_pic_output_edge(void *, bool asserted)
{
	SheepExcExtSetPending(asserted ? 1 : 0);
	if (asserted)
		TriggerInterrupt();
}

// Device -> PIC input edges. Both callbacks fire under the OWNING DEVICE's
// region lock (SCC or VIA) and take the PIC region lock via MMIOBusWithRegion
// — the documented cross-region order: device -> pic, never pic -> device.
struct PICInputCtx { unsigned input; bool asserted; };
static void pic_input_locked(void *opaque)
{
	PICInputCtx *c = (PICInputCtx *)opaque;
	if (c->asserted)
		OpenPICRaiseInput(&newworld_machine.openpic(), c->input);
	else
		OpenPICLowerInput(&newworld_machine.openpic(), c->input);
}
static void nw_scc_irq_edge(void *, int ch, bool asserted)
{
	// Q8 input map: ESCC ch A = 0x25, ch B = 0x24 (dev_openpic.h).
	PICInputCtx c = { (ch == SCC_CH_A) ? (unsigned)OPENPIC_IRQ_ESCC_A
	                                   : (unsigned)OPENPIC_IRQ_ESCC_B, asserted };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}
static void nw_via_irq_edge(void *, bool asserted)
{
	PICInputCtx c = { OPENPIC_IRQ_VIA_CUDA, asserted };   // 0x19
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}
static void nw_gpio_irq_edge(void *, bool asserted)
{
	PICInputCtx c = { OPENPIC_IRQ_EXTINT_GPIO1, asserted };   // 0x2F
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}
static bool ns_diag_guest_readable(uint32_t addr, uint32_t len);   /* #2582; defined below */
/* #2604: the [HB] ATA suffix (contract and limits: ns_ata_hb.h).  Called on the CPU thread
 * by the heartbeat; appends nothing unless the ATA model is on the bus (NS_M18_DEV_ATA), so
 * boots without it keep a byte-identical line.  Read-only: plain loads of capture-only
 * counters, no device or guest state touched. */
extern "C" size_t SheepAtaHbFormat(char *buf, size_t buflen)
{
	if (!ata_on)
		return 0;
	ns_ata_hb::Counts c;
	c.identify = newworld_machine.ata().identify_cmds;
	c.reads = newworld_machine.ata().read_cmds;
	c.sectors = newworld_machine.ata().sectors_read;
	c.packets = newworld_machine.ata().packet_cmds;
	c.irq_raises = newworld_machine.ata().irq_raises;
	c.irq_pending = newworld_machine.ata().irq_pending != 0;
	c.irq_asserted = newworld_machine.ata().irq_asserted != 0;
	c.nien = (newworld_machine.ata().devctrl & ATA_DC_NIEN) != 0;
	c.pic_raises = c.pic_iacks = c.pic_eois = 0;
	c.have_pic = OpenPICSourceCountsRegistered(OPENPIC_IRQ_IDE0, &c.pic_raises,
	                                           &c.pic_iacks, &c.pic_eois);
	AtaErrReceiptCounters err = {};
	AtaErrReceiptSnapshot(&err);
	c.irq_cleared_before_iack = err.irq_cleared_before_iack;
	size_t added = ns_ata_hb::format(c, buf, buflen);
	/* PIC queue state and the NK/arena IPL cells (WHY: ns_ata_hb.h, format_pic).  Unlocked
	 * plain loads, like the counters above.  The IPL cells are read only after the NK has
	 * published its live KDP (g_nw_live_kdp, set at the DEC seam) and only through the #2582
	 * guest-view readability check (the forge cell sits in the HEAVY arena above RAMSize), so
	 * an early heartbeat or a profile without the arena prints no ipl= field rather than
	 * faulting. */
	ns_ata_hb::PicState s = {};
	s.have_pic = nw_pic_on;
	if (s.have_pic) {
		s.ctpr = (uint32_t)newworld_machine.openpic().ctpr;
		s.raised_bits = newworld_machine.openpic().raised_bits;
		s.servicing_bits = newworld_machine.openpic().servicing_bits;
		s.src0d_masked = (newworld_machine.openpic().ivpr[OPENPIC_IRQ_IDE0] & OPENPIC_IVPR_MASK) != 0;
	}
	const uint32_t live_kdp = SheepGetLiveKDPBase();
	const uint32_t live_cell = live_kdp + 0x1070u;
	const uint32_t forge_cell = KernelDataAddr + 0x1070u;
	if (live_kdp && ns_diag_guest_readable(live_cell, 2) && ns_diag_guest_readable(forge_cell, 2)) {
		s.have_ipl = true;
		s.ipl_live = (uint16_t)ReadMacInt16(live_cell);
		s.ipl_forge = (uint16_t)ReadMacInt16(forge_cell);
	}
	return added + ns_ata_hb::format_pic(s, buf, buflen);
}

/* #2604/#2524 irq-cleared-before-iack probe (contract: AtaSetIRQAckProbe in dev_ata.h).
 * Called from the ATA bus path under the ATA region lock; reads the registered PIC's IDE0
 * counters with the same unlocked-load contract as the [HB] suffix and never takes the PIC
 * lock, so it adds no lock-order edge. */
extern "C" uint32_t ns_m18_guest_pc_ppc(void);   /* sheepshaver_glue.cpp: architectural PC */
static bool nw_ata_irq_ack_probe(uint64_t *raises, uint64_t *iacks, uint32_t *pc,
                                 const char **pc_kind)
{
	uint64_t eois = 0;
	if (!OpenPICSourceCountsRegistered(OPENPIC_IRQ_IDE0, raises, iacks, &eois))
		return false;
	/* #3161: prefer exact access-time guest PC from the active MMIO dispatch scope;
	 * fall back to architectural PC only when invoked outside an MMIO dispatch. */
	const char *kind = "none";
	const uint32_t access_pc = ns_device_access_guest_pc(&kind);
	if (kind && strcmp(kind, "none") != 0) {
		*pc = access_pc;
		*pc_kind = kind;
	} else {
		*pc = ns_m18_guest_pc_ppc();
		*pc_kind = "arch";
	}
	return true;
}

/* #3161 native selftest hook (NS_MMIO_THUNK_SELFTEST=access_pc only): genuinely
 * parse and exercise ALL FIVE production device diagnostics (NS_PIC_TRACE,
 * NS_M18_ATA_TRACE, NS_M18_ATA_CMD_RING, NS_M18_ATA_ACCESS_RING, NS_VIA_TRACE)
 * through their real bus callbacks before the JIT dispatcher settles
 * g_dispatch_observe_mask, making the [JIT-FASTPATH] state=LIVE assertion
 * non-vacuous (if any of the five still armed NS_DOBS_TRACK_PC, LIVE fails). */
extern "C" void ns_test_exercise_all_device_diagnostics(uint32_t load_pc,
                                                        uint32_t store_pc,
                                                        const char *kind)
{
	OpenPICReset(&newworld_machine.openpic(), OPENPIC_CORE99_BASE);
	AtaReset(&newworld_machine.ata(), ATA_CORE99_BASE, NULL);
	VIA6522 local_via;
	auto zero_ticks = [](void *) -> uint64_t { return 0; };
	VIAReset(&local_via, 0xF3050000u, zero_ticks, NULL);
	{
		MMIOAccessPCScope apc(load_pc, kind);
		(void)openpic_bus_read(&newworld_machine.openpic(), newworld_machine.openpic().base + 0x1000u, 4);
		(void)ata_bus_read(&newworld_machine.ata(), ATA_CORE99_BASE + ATA_REG_STATUS, 1);
	}
	{
		MMIOAccessPCScope apc(store_pc, kind);
		openpic_bus_write(&newworld_machine.openpic(), newworld_machine.openpic().base + 0x80u, 4, 0u);
		ata_bus_write(&newworld_machine.ata(), ATA_CORE99_BASE + ATA_REG_COMMAND, 1, 0x00u);
		VIAWrite(&local_via, 0xF3050000u + (0xEu << 9), 1u, 0xC0u);
	}
	fprintf(stderr,
	        "ACCESS-PC-SELFTEST: diag-armed pic=%d ata_trace=%u ata_cmd_ring=%u "
	        "ata_access_ring=%u\n",
	        pic_trace_on() ? 1 : 0, ata_trace_limit(),
	        ata_cmd_ring_limit, ata_access_ring_limit);
}

static void nw_ata_irq_edge(void *, bool asserted)
{
	// QEMU/OF Core99 wiring: ata-3 primary taskfile INTRQ -> OpenPIC source 0x0d.
	PICInputCtx c = { OPENPIC_IRQ_IDE0, asserted };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}
static void nw_atapi_irq_edge(void *, bool asserted)
{
	// Same physical INTRQ line as dev_ata (real Core99: CD master + disk slave share
	// one cable's interrupt line) — shared here at the OpenPIC-source level even
	// though the two devices don't yet share one taskfile aperture (see dev_atapi.h).
	// ⚠ KNOWN LIMITATION: with BOTH NS_M18_DEV_ATA and NS_M18_DEV_ATAPI enabled at
	// once, each device calls Raise/LowerInput independently from its own
	// irq_pending state — there's no wire-OR merge point yet, so one device's Lower
	// can incorrectly deassert the line while the other still wants it asserted.
	// Not exercised by this session's boot test (ATAPI replaces the ATA-as-CD
	// wrapper, not layered alongside it); needs a real merge once #449's shared-bus
	// work lands and both devices are meant to coexist on one line.
	PICInputCtx c = { OPENPIC_IRQ_IDE0, asserted };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}
// #2524: dev_ata entered a DMA data phase; restart a channel waiting for it.
static void nw_ata_dma_kick(void *)
{
	DbdmaKick(&newworld_machine.ata_dbdma());
}
// #2524: a DBDMA descriptor interrupt. The ata-3 node advertises it as source
// 0x0e (openfirmware_ci.cpp IRQ_IDE2). Real KeyLargo declares the DMA IRQ edge-
// sensed and QEMU only ever raises it, so deliver one edge (raise, then lower).
// DELIBERATE LIMIT: a guest that programs 0x0e level-sensed sees nothing latch;
// the [ATA-DBDMA] irqs= counter shows whether any descriptor asked at all.
static void nw_ata_dbdma_irq(void *)
{
	PICInputCtx c = { OPENPIC_IRQ_IDE1, true };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
	c.asserted = false;
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}

static void nw_awacs_codec_irq(void *, bool asserted)
{
	PICInputCtx c = { OPENPIC_IRQ_AWACS, asserted };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}

static void nw_awacs_tx_dbdma_irq(void *)
{
	PICInputCtx c = { OPENPIC_IRQ_AWACS_TX, true };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
	c.asserted = false;
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}

static void nw_awacs_rx_dbdma_irq(void *)
{
	PICInputCtx c = { OPENPIC_IRQ_AWACS_RX, true };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
	c.asserted = false;
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}

static void awacs_host_push_pcm(void *, const int16_t *samples, size_t frames, int rate_hz)
{
	audio_enqueue_awacs_pcm(samples, frames, rate_hz);
}

static int awacs_host_queued_ms(void *)
{
	return audio_awacs_queued_ms();
}

static void awacs_host_clear_stream(void *)
{
	audio_clear_awacs_stream();
}

struct AwacsDbdmaLockedOp {
	void *opaque;
	uint32_t addr;
	unsigned size;
	uint64_t value;
	bool write;
	bool is_tx;
};

static int awacs_dbdma_memory(void *opaque, uint32_t guest_addr, void *buf, size_t len, int write)
{
	// KEY_SYSTEM LOAD_WORD/STORE_WORD descriptors may target davbus codec MMIO
	// (e.g. 0xF3014050 frame counter). Callers already hold AWACS_CORE99_BASE.
	if (len == 4u && guest_addr >= AWACS_CORE99_BASE &&
	    guest_addr <= AWACS_CORE99_BASE + AWACS_REGION_SPAN - 4u &&
	    ((guest_addr - AWACS_CORE99_BASE) & 3u) == 0) {
		uint8_t *p = (uint8_t *)buf;
		if (write) {
			const uint32_t be32 = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
			                      ((uint32_t)p[2] << 8) | (uint32_t)p[3];
			DevAwacsWrite(&newworld_machine.awacs(), guest_addr, 4, be32);
		} else {
			const uint32_t be32 = (uint32_t)DevAwacsRead(&newworld_machine.awacs(), guest_addr, 4);
			p[0] = (uint8_t)(be32 >> 24);
			p[1] = (uint8_t)(be32 >> 16);
			p[2] = (uint8_t)(be32 >> 8);
			p[3] = (uint8_t)be32;
		}
		return 0;
	}
	return ata_dbdma_memory(opaque, guest_addr, buf, len, write);
}

void pic_vwin_sync_locked(void *opaque);

static void awacs_dbdma_under_awacs_lock(void *ctx)
{
	AwacsDbdmaLockedOp *op = (AwacsDbdmaLockedOp *)ctx;
	DbdmaChannel *chan = (DbdmaChannel *)op->opaque;
	if (!op->write) {
		op->value = DbdmaRead(op->opaque, op->addr, op->size);
		return;
	}
	if ((op->addr - chan->base) == DBDMA_REG_CONTROL && nw_pic_vwin_on && nw_pic_on)
		MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_vwin_sync_locked, &newworld_machine.openpic());
	const uint32_t st_before = chan->regs[DBDMA_REG_STATUS >> 2];
	const bool was_running = (st_before & DBDMA_RUN) != 0 && !(st_before & DBDMA_PAUSE);
	DbdmaWrite(op->opaque, op->addr, op->size, op->value);
	if (op->is_tx) {
		const uint32_t st_after = chan->regs[DBDMA_REG_STATUS >> 2];
		const bool now_running = (st_after & DBDMA_RUN) != 0 && !(st_after & DBDMA_PAUSE);
		if (was_running && !now_running)
			DevAwacsOnTxStopped(&newworld_machine.awacs());
	}
}

static uint64_t awacs_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	return DevAwacsRead(opaque, addr, size);
}

static void awacs_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	if ((addr - AWACS_CORE99_BASE) == AWACS_REG_SOUND_CTRL && nw_pic_vwin_on && nw_pic_on)
		MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_vwin_sync_locked, &newworld_machine.openpic());
	DevAwacsWrite(opaque, addr, size, value);
}

static uint64_t awacs_tx_dbdma_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	AwacsDbdmaLockedOp op = { opaque, addr, size, 0, false, true };
	if (!MMIOBusWithRegion(AWACS_CORE99_BASE, awacs_dbdma_under_awacs_lock, &op))
		op.value = DbdmaRead(opaque, addr, size);
	return op.value;
}

static void awacs_tx_dbdma_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AwacsDbdmaLockedOp op = { opaque, addr, size, value, true, true };
	if (!MMIOBusWithRegion(AWACS_CORE99_BASE, awacs_dbdma_under_awacs_lock, &op))
		awacs_dbdma_under_awacs_lock(&op);
}

static uint64_t awacs_rx_dbdma_bus_read(void *opaque, uint32_t addr, unsigned size)
{
	AwacsDbdmaLockedOp op = { opaque, addr, size, 0, false, false };
	if (!MMIOBusWithRegion(AWACS_CORE99_BASE, awacs_dbdma_under_awacs_lock, &op))
		op.value = DbdmaRead(opaque, addr, size);
	return op.value;
}

static void awacs_rx_dbdma_bus_write(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AwacsDbdmaLockedOp op = { opaque, addr, size, value, true, false };
	if (!MMIOBusWithRegion(AWACS_CORE99_BASE, awacs_dbdma_under_awacs_lock, &op))
		awacs_dbdma_under_awacs_lock(&op);
}

extern "C" uint32_t ns_m18_pci_inta2_state(void)
{
	return newworld_machine.PciSharedInta2State();
}

static pthread_mutex_t ether_trial_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8 ether_trial_frame[1518];
static size_t ether_trial_len;
static bool ether_trial_accepting;
static bool ether_trial_dispatching;
static unsigned ether_trial_ack;

static bool ether_trial_rx(void *, const uint8 *frame, size_t len)
{
	pthread_mutex_lock(&ether_trial_lock);
	const bool accept = ether_trial_accepting && !ether_trial_dispatching &&
	                    !ether_trial_len && len <= sizeof(ether_trial_frame);
	if (accept) {
		memcpy(ether_trial_frame, frame, len);
		ether_trial_len = len;
		newworld_machine.SetGmacIRQEdge(true);
		if (ether_trial_ack < 4)
			fprintf(stderr, "[ETHER-PCI] asserted bytes=%zu\n", len);
	}
	pthread_mutex_unlock(&ether_trial_lock);
	return accept;
}

uint32 EtherTrialPCIService(uint32 cmd, uint32 arg, uint32 next, uint32 last)
{
	if (cmd == 1) {
		fprintf(stderr, "[ETHER-PCI] driver-ist status=%d set=%08x member=%u\n", (int32)arg, next, last);
		return 0;
	}
	pthread_mutex_lock(&ether_trial_lock);
	uint32 result = 0;
	if (cmd == 2 && ether_trial_len) {
		uint8 *dst = vm_guest_buffer_host_access_ex(arg, ether_trial_len, VMGB_ACCESS_WRITE, NULL, NULL, NULL);
		if (dst) {
			result = ether_trial_len;
			memcpy(dst, ether_trial_frame, result);
			ether_trial_dispatching = true;
		} else {
			fprintf(stderr, "[ETHER-PCI] refused guest receive buffer=%08x bytes=%zu\n",
			        arg, ether_trial_len);
		}
		ether_trial_len = 0;
		newworld_machine.SetGmacIRQEdge(false);
	} else if (cmd == 3 && ether_trial_dispatching) {
		ether_trial_dispatching = false;
		if (++ether_trial_ack <= 8)
			fprintf(stderr, "[ETHER-PCI] guest dispatch and OT bracket returned n=%u\n", ether_trial_ack);
	} else if (cmd == 4) {
		ether_trial_accepting = false;
		ether_trial_dispatching = false;
		ether_trial_len = 0;
		newworld_machine.SetGmacIRQEdge(false);
	} else if (cmd == 5) {
		ether_trial_accepting = true;
		fprintf(stderr, "[ETHER-PCI] interrupt handler armed\n");
	}
	pthread_mutex_unlock(&ether_trial_lock);
	return result;
}

/* #2670 B3: the GMAC's wire side is the host network backend (ether_unix.cpp
 * frame bridge: slirp, or VDE when configured), as QEMU wires sungem to a netdev.
 *
 * TX: dev_gmac calls the sink under the GMAC region lock when a frame's EOF
 * descriptor completes; EtherHostSendFrame never blocks (it queues for the slirp
 * thread or does one VDE datagram send), so the lock is never held across a wait.
 *
 * RX: the bridge's host thread offers each frame here and we take the GMAC region
 * lock for it, exactly as a guest MMIO access would (GMAC -> PIC lock order holds
 * for the INTA edge GmacReceive may raise). The contract mirrors QEMU's
 * sungem_can_receive: when the receiver is disabled or the ring is full the frame
 * is HELD (return false) and the bridge retries it later, rather than dropped.
 * Once the NIC can receive, the frame is consumed even if GmacReceive drops it
 * (size, address filter) or a DMA fails, because those are per-frame outcomes the
 * model already counts and retrying them would block every later frame.
 *
 * LIMITS: RX DMA lands in guest RAM from a host thread through the same gap-routed
 * gmac_memory as TX; nothing here invalidates JIT translations, which is safe only
 * because receive buffers are driver data, never code. */
struct GmacRxCtx { const uint8_t *frame; size_t len; bool consumed; };
static void gmac_rx_locked(void *opaque)
{
	GmacRxCtx *c = (GmacRxCtx *)opaque;
	if (!GmacCanReceive(&newworld_machine.gmac())) {
		c->consumed = false;
		return;
	}
	(void)GmacReceive(&newworld_machine.gmac(), c->frame, c->len);
	c->consumed = true;
}
static bool gmac_host_rx(void *, const uint8 *frame, size_t len)
{
	GmacRxCtx c = { frame, len, false };
	MMIOBusWithRegion(PCI_GMAC_BAR0_BASE, gmac_rx_locked, &c);
	return c.consumed;
}
static void gmac_host_tx(void *, const uint8_t *frame, size_t len)
{
	(void)EtherHostSendFrame(frame, len);   /* drops are counted in [GMAC-NET] */
}


static void usb_hid_claim_watchdog_locked(uint32_t elapsed_ms)
{
	if (usb_hid_claim_warned || !usb_hid_mouse_on)
		return;
	/* Driven from the OHCI frame timer (1 ms active, 10/16 ms quiet) so it still
	 * runs under shape (a), which never reaches the hotplug tick's attach path.
	 * Round 2 lands ~20 s after attach on a healthy volume; wait well past that
	 * so a slow-but-working enumeration is never mislabelled. */
	usb_hid_claim_frames += elapsed_ms ? elapsed_ms : 1u;
	if (usb_hid_claim_frames < 60000)
		return;
	usb_hid_claim_warned = true;
	if (newworld_machine.usb_hid_mouse().configured)
		return;			/* claimed in time -- nothing to report */

	const bool touched = newworld_machine.usb_ohci().reads || newworld_machine.usb_ohci().writes;
	fprintf(stderr,
	        "[WARN] usb-mouse: no working USB pointer 60s in (configured=0). %s "
	        "The failing boot-volume signature is one device-descriptor pass; "
	        "working volumes repeat that pass before SET_CONFIGURATION, for a "
	        "reason that remains unknown. Inspect the frame-stamped setup trace. %s\n",
	        touched
	            ? "The guest initialised the controller but did not configure the device."
	            : "The guest never initialised the USB controller (no UIM loaded).",
	        usb_mouse_auto
	            ? "mousebus=auto will switch to ADB on your first mouse movement, so "
	              "the pointer will work."
	            : "mousebus=usb is set explicitly, so no fallback will happen and the "
	              "pointer will stay dead -- use mousebus=auto or adb on this volume.");
}

static void usb_host_mouse_converge_locked(UsbHostMouseRoute *r)
{
	if (r->relative || !r->absolute_valid || !newworld_machine.usb_hid_mouse().configured)
		return;
	const int live_x = newworld_machine.usb_hid_mouse().conv.live_target_valid
		? newworld_machine.usb_hid_mouse().conv.live_target_x : r->absolute_x;
	const int live_y = newworld_machine.usb_hid_mouse().conv.live_target_valid
		? newworld_machine.usb_hid_mouse().conv.live_target_y : r->absolute_y;
	const uint64_t now_ns = usb_ptr_conv_now_ns();
	const bool cdm_active = usb_host_mouse_cdm_active_locked(r, now_ns);
	int dx = 0, dy = 0;
	uint8_t buttons = 0;
	bool emit_motion = false, emit_buttons = false, keep_awake = false;
	usb_ptr_conv_step_ex(&newworld_machine.usb_hid_mouse().conv,
	                     r->guest_valid, r->guest_x, r->guest_y,
	                     live_x, live_y, cdm_active, now_ns,
	                     &dx, &dy, &emit_motion,
	                     &buttons, &emit_buttons, &keep_awake);
	usb_ptr_conv_active_target(&newworld_machine.usb_hid_mouse().conv, live_x, live_y,
	                           &r->absolute_x, &r->absolute_y);
	if (emit_buttons) {
		const uint8_t prev = newworld_machine.usb_hid_mouse().buttons;
		usb_hid_mouse_buttons(&newworld_machine.usb_hid_mouse(), buttons);
		if (buttons != prev)
			UsbOhciHidMouseWakeup(&newworld_machine.usb_ohci());
	}
	const bool btn_pending =
		mouse_button_queue_pending(&newworld_machine.usb_hid_mouse().button_queue, newworld_machine.usb_hid_mouse().last_buttons);
	if (emit_motion && !emit_buttons && !btn_pending) {
		if (newworld_machine.usb_hid_mouse().dx != dx || newworld_machine.usb_hid_mouse().dy != dy)
			usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), dx, dy);
	} else if ((emit_buttons || btn_pending || r->guest_valid || cdm_active) &&
	           (newworld_machine.usb_hid_mouse().dx != 0 || newworld_machine.usb_hid_mouse().dy != 0)) {
		usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
	}
	if (keep_awake || btn_pending)
		newworld_machine.WakeUSBFrameTimerLocked();
}

static void usb_frame_prepare(void *opaque)
{
	const uint32_t elapsed_ms = newworld_machine.usb_frame_elapsed_ms();
	usb_hid_claim_watchdog_locked(elapsed_ms);	/* #574 one-shot notice */
	if (usb_hid_gamepad_on) {
		if (newworld_machine.usb_hid_gamepad().configured && !usb_hid_gamepad_configured_logged) {
			usb_hid_gamepad_configured_logged = true;
			fprintf(stderr, "[OHCI-GAMEPAD] configured=1 address=%u reports=%llu\n",
			        (unsigned)newworld_machine.usb_hid_gamepad().address,
			        (unsigned long long)newworld_machine.usb_hid_gamepad().reports_sent);
		} else if (!newworld_machine.usb_hid_gamepad().configured) {
			usb_hid_gamepad_configured_logged = false;
		}
	}
	/* Absolute input is closed-loop. Queue at most one correction for each new
	 * guest cursor observation, emit one authentic HID report, then retire any
	 * clamped tail and wait for RawMouse to show what Mac OS actually did. */
	usb_host_mouse_refresh_absolute(&usb_host_mouse_route);
	usb_host_mouse_converge_locked(&usb_host_mouse_route);

	/* CAPTURED/relative mode gets its own guest-cursor observation here, because
	 * refresh_absolute above returns early when relative and would otherwise
	 * leave this mode with no periodic reader at all (#430/#574).
	 *
	 * Why it has to be periodic rather than event-driven: the host-side edge
	 * gesture treats the guest cursor as the authority for "is the pointer at an
	 * edge", and expires that authority when samples stop arriving -- otherwise
	 * it would steer by a frozen position. The obvious place to publish is the
	 * motion path, but that is reached only via HostMouseMoved, which the video
	 * layer calls only when the accumulated delta is a whole unit. Slow movement
	 * is mostly sub-pixel, so the feed would starve exactly when the user is
	 * easing the pointer against an edge -- and starvation drops the gesture back
	 * to integrating host deltas, the model that races ahead of the visible
	 * cursor. The ADB route does not have this problem because its publisher
	 * hangs off the ~91Hz Talk poll, which runs whether or not the host moves.
	 *
	 * Sampled at ~100Hz in both 1 kHz active mode and 10 ms captured quiet mode
	 * (accumulating elapsed_ms rather than raw callback count) so the consumer
	 * always stays well inside its 500ms staleness window. */
	if (usb_host_mouse_route.relative) {
		static uint32_t cursor_sample_ms = 0;
		cursor_sample_ms += elapsed_ms;
		if (cursor_sample_ms >= 10) {
			cursor_sample_ms = 0;
			const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
			if (raw_mouse != 0xffffffffu)
				ADBObserveGuestCursor((int)(int16_t)(raw_mouse & 0xffffu),
				                      (int)(int16_t)(raw_mouse >> 16));
		}
	}
	(void)opaque;
}

static void usb_frame_complete(void *opaque, bool report_sent)
{
	(void)opaque;
	if (!usb_host_mouse_route.relative && usb_host_mouse_route.absolute_valid &&
	    report_sent) {
		if (newworld_machine.usb_hid_mouse().configured &&
		    newworld_machine.usb_hid_mouse().reports_sent != newworld_machine.usb_hid_mouse().conv.last_reports_sent) {
			newworld_machine.usb_hid_mouse().conv.last_reports_sent = newworld_machine.usb_hid_mouse().reports_sent;
			usb_ptr_conv_on_report_sent(&newworld_machine.usb_hid_mouse().conv,
			                            newworld_machine.usb_hid_mouse().last_report_dx,
			                            newworld_machine.usb_hid_mouse().last_report_dy,
			                            usb_ptr_conv_now_ns());
		}
		usb_hid_mouse_replace_motion(&newworld_machine.usb_hid_mouse(), 0, 0);
	}
}


void newworld_runtime_stop(void)
{
	newworld_machine.StopRuntime();
}

void nw_host_irq_raise_pic(void)
{
	PICInputCtx c = { OPENPIC_IRQ_HOST, true };
	MMIOBusWithRegion(OPENPIC_CORE99_BASE, pic_input_locked, &c);
}

extern std::atomic<bool> tick_inhibit;
static uint32_t cuda_now_mac(void *);
static int cuda_adb_adapter(void *, uint8_t, const uint8_t *, int,
                            uint8_t *, int);
static void cuda_system_control_adapter(void *, uint8);
static void cuda_sr_schedule_adapter(void *, uint64_t, void (*)(void *), void *);
static void cuda_sr_latch_adapter(void *, uint8_t);
static int cuda_sr_ier_ready_adapter(void *);
bool nw_adb_hle_bridge_enabled(void);

/* Host interrupt source 0x3f is emulator-owned rather than guest virtual-window
 * state. OpenPICReset clears it, so construction and same-process restart must
 * both restore the identical routing contract. */
void nw_host_irq_pic_configure(void)
{
	if (!nw_host_irq_on || !nw_pic_on)
		return;
	const uint32_t ivpr =
	    (8u << OPENPIC_IVPR_PRIO_SHIFT) | OPENPIC_HOST_VECTOR;
	OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x10000 +
	             (OPENPIC_IRQ_HOST << 5), 4, ivpr);
	OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x10000 +
	             (OPENPIC_IRQ_HOST << 5) + 0x10, 4, 1u);
	OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x20080, 4, 0);
	nw_host_irq_pic_on = true;
}

/* DIRECT_ADDRESSING leaves the guest's virtual OpenPIC window backed by RAM;
 * pic_vwin_sync_locked treats these words as surrogate MMIO registers. They
 * are therefore device state, not preserved guest memory. The surrogate addresses
 * below own physical RAM, so an S1 logical-view switch must not redirect their
 * reset into unrelated logical low memory. Restore the same
 * zero-filled surrogate image a fresh process starts with so generation 2
 * authors its own transitions instead of replaying generation 1's routes
 * before the ROM has initialized its interrupt manager. */
void nw_pic_vwin_shadow_reset(void)
{
	if (!nw_pic_vwin_on)
		return;
	/* #2670: GMAC's source 0x1c is LAST and counted only with NS_NW_GMAC on, so
	 * the gate-off replay set (and every gate-off PIC state) is unchanged. */
	static const unsigned wired[] = { OPENPIC_IRQ_VIA_CUDA,
	                                  OPENPIC_IRQ_ESCC_B, OPENPIC_IRQ_ESCC_A,
	                                  OPENPIC_IRQ_IDE0, OPENPIC_IRQ_IDE1,
	                                  OPENPIC_IRQ_AGP_DISPLAY,
	                                  OPENPIC_IRQ_DISPLAY, OPENPIC_IRQ_GMAC };
	const unsigned n_wired = (unsigned)(sizeof wired / sizeof wired[0]) - (gmac_on ? 0u : 1u);
	const uint32_t vbase = 0x00010000u;
	vm_phys_write_memory_4(vbase + 0x20080u, 0);
	for (unsigned i = 0; i < n_wired; ++i) {
		const uint32_t ioff = 0x10000u + ((uint32_t)wired[i] << 5);
		vm_phys_write_memory_4(vbase + ioff, 0);
		vm_phys_write_memory_4(vbase + ioff + 0x10u, 0);
	}
	if (MachineIsLaptop()) {
		const uint32_t ioff = 0x10000u + ((uint32_t)OPENPIC_IRQ_EXTINT_GPIO1 << 5);
		vm_phys_write_memory_4(vbase + ioff, 0);
		vm_phys_write_memory_4(vbase + ioff + 0x10u, 0);
	}
	if (awacs_on) {
		static const unsigned awacs_srcs[3] = {
			OPENPIC_IRQ_AWACS, OPENPIC_IRQ_AWACS_TX, OPENPIC_IRQ_AWACS_RX
		};
		for (unsigned j = 0; j < 3; ++j) {
			const uint32_t ioff = 0x10000u + ((uint32_t)awacs_srcs[j] << 5);
			vm_phys_write_memory_4(vbase + ioff, 0);
			vm_phys_write_memory_4(vbase + ioff + 0x10u, 0);
		}
	}
}

static std::atomic<uint8_t> g_pmu_backlight_level{100};
static std::atomic<bool> g_pmu_backlight_on{true};
static std::atomic<uint64_t> g_pmu_backlight_updates{0};

/* Called under via.base lock on CPU/fault or timer thread: atomic stores only (§2g). */
static void pmu_backlight_cb(void *, uint8_t level, bool on)
{
	g_pmu_backlight_level.store(level, std::memory_order_relaxed);
	g_pmu_backlight_on.store(on, std::memory_order_relaxed);
	const uint64_t updates =
	    g_pmu_backlight_updates.fetch_add(1, std::memory_order_relaxed) + 1u;
	PmuBacklightPublishHostMod(PmuBacklightColorMod(level, on, updates));
}

static void ns_newworld_configure_core(bool sr_timer_on, bool hle_bridge)
{
	NewWorldCoreConfig bindings = {};
	bindings.openpic_enabled = nw_pic_on;
	bindings.via_now_ticks = mmio_via_now_ticks;
	bindings.cuda_now_mac = cuda_now_mac;
	bindings.scheduler = g_event_sched;
	bindings.locked_call = MMIOBusWithRegion;
	bindings.cuda_adb = cuda_adb_adapter;
	bindings.cuda_adb_opaque = &newworld_machine.adb();
	bindings.cuda_system_control = cuda_system_control_adapter;
	bindings.cuda_timer_delivery_enabled = sr_timer_on || hle_bridge;
	bindings.cuda_timer_delivery_passive = !sr_timer_on;
	bindings.cuda_schedule = cuda_sr_schedule_adapter;
	bindings.cuda_schedule_opaque = g_event_sched;
	bindings.cuda_latch = cuda_sr_latch_adapter;
	bindings.cuda_latch_opaque = &newworld_machine.via();
	bindings.cuda_ier_ready = cuda_sr_ier_ready_adapter;
	bindings.openpic_output = nw_pic_output_edge;
	bindings.scc_irq_output = nw_scc_irq_edge;
	bindings.via_irq_output = nw_via_irq_edge;
	bindings.use_pmu = MachineIsLaptop();
	if (bindings.use_pmu) {
		HostBatteryRefresh(HostBatteryGlobalStore());
		bindings.pmu_battery_store = HostBatteryGlobalStore();
		bindings.pmu_backlight = pmu_backlight_cb;
		bindings.pmu_backlight_opaque = NULL;
		bindings.gpio_irq_output = nw_gpio_irq_edge;
	} else {
		PmuBacklightPublishHostMod(255u);
	}
	if (!newworld_machine.ConfigureCore(bindings)) {
		fprintf(stderr, "[MMIO] FATAL: NewWorld core configured more than once\n");
		QuitEmulator();
	}
	if (bindings.use_pmu)
		PmuRegisterDiagInstance(&newworld_machine.pmu());
}

static void ns_newworld_configure_storage(bool shared_atapi_requested,
	                                      bool shared_atapi_slave,
	                                      bool shared_atapi_zip,
	                                      bool ata_slave_removable,
	                                      uint32_t standalone_atapi_base)
{
	NewWorldStorageConfig config = {};
	config.ata_enabled = ata_on;
	config.ata_slave_removable = ata_slave_removable;
	config.shared_atapi_requested = shared_atapi_requested;
	config.shared_atapi_slave = shared_atapi_slave;
	config.shared_atapi_zip = shared_atapi_zip;
	config.standalone_atapi_enabled = atapi_on;
	config.standalone_atapi_base = standalone_atapi_base;
	config.dbdma_enabled = ata_on || atapi_on;
	config.dbdma_bind_enabled = ata_dbdma_bind_on || ata_atapi_dma_on || ata_disk_dma_on;
	if (ata_atapi_dma_on || ata_disk_dma_on) {
		config.ata_dma_kick = nw_ata_dma_kick;
		config.dbdma_irq = nw_ata_dbdma_irq;
	}
	config.atapi_pacing_clock = nw_atapi_pacing_clock;
	config.atapi_pacing_clock_opaque = NULL;
	config.dbdma_memory = ata_dbdma_memory;
	config.dbdma_transfer = ata_dbdma_transfer;
	config.dbdma_transfer_opaque = &newworld_machine.ata();
	config.irq_enabled = nw_pic_on;
	config.ata_irq_output = nw_ata_irq_edge;
	if (nw_pic_on)
		AtaSetIRQAckProbe(nw_ata_irq_ack_probe);   // observation only (#2604/#2524)
	config.atapi_irq_output = nw_atapi_irq_edge;
	if (!newworld_machine.ConfigureStorage(config)) {
		fprintf(stderr, "[MMIO] FATAL: NewWorld storage configured more than once\n");
		QuitEmulator();
	}
}


/* Report live Core99 ata-3 unit placement (master=0, slave=1) for Open
 * Firmware NVRAM boot-device translation.  Runs on the emulator thread right
 * before Trampoline builds /chosen/bootpath (both cold boot and after
 * ns_newworld_reset_machine() has run ResetStorage()). */
void NSQueryNewWorldAtaBusTopology(of_ata_bus_topology *out)
{
	if (!out)
		return;
	out->unit[0] = OF_ATA_DEV_NONE;
	out->unit[1] = OF_ATA_DEV_NONE;
	if (!ata_on)
		return;
	if (newworld_machine.ata().atapi_present && newworld_machine.ata().atapi.present) {
		const unsigned atapi_unit = (newworld_machine.ata().atapi_device == ATA_DEV_DRV) ? 1u : 0u;
		out->unit[atapi_unit] = OF_ATA_DEV_ATAPI;
	}
	if (newworld_machine.AtaBackendInfo().open &&
	    out->unit[0] == OF_ATA_DEV_NONE)
		out->unit[0] = OF_ATA_DEV_DISK;
	if (newworld_machine.AtaSlaveBackendInfo().open &&
	    out->unit[1] == OF_ATA_DEV_NONE)
		out->unit[1] = OF_ATA_DEV_DISK;
}

/* #447 boot generation: 1 for the first Trampoline, incremented at each authentic
 * same-PID guest RESET. Diagnostics that budget their output per PROCESS are
 * blind to generation 2 (all slots consumed by generation 1), which turns every
 * generation-2 absence into "marker-absent" rather than "measured-zero". Log
 * budgets key off this so each generation gets its own window. Observation-only:
 * nothing in the emulation path branches on it. */

/* #447: generation baselines for the [NW-PROG] readout, captured at each restart
 * boundary so the atexit dump can report per-generation deltas alongside the
 * process-cumulative scalars. Diagnostic only. */
uint64_t g_nw_prog_gen_base_dexp = 0;
uint64_t g_nw_prog_gen_base_irq  = 0;

/* Restart boundary: this runs only on the emulator thread, after the PPC
 * executor has unwound.  Host-owned mappings, media, and scheduler threads
 * stay alive; only guest/device state is returned to power-on state. */

void via_tick60_pic_locked(void *opaque)
{
	OpenPICRaiseInput((OpenPICDevice *)opaque, OPENPIC_IRQ_VIA_CUDA);
}

struct CudaADBBridgeTick {
	CudaDevice *cuda;
	ADBStub *adb;
	uint8_t keyboard_addr;
	uint8_t mouse_addr;
	bool sync;
	bool enabled;
	bool poll;
	bool retire_hold;       // #2565 in: withhold this poll (previous report unretired)
	bool retire_deferred;   // #2565 out: the device actually withheld it (idle transport)
};

// #334 A/B and recovery lever. The bridge is the NewWorld default; an explicit
// zero restores the pre-bridge device construction for falsification runs.
bool nw_adb_hle_bridge_enabled(void)
{
	static const bool enabled =
		MachineFrontierGate("NS_M18_ADB_HLE_BRIDGE");
	return enabled;
}

// #317/#334: consume an HLE-enumeration state change and/or run one Cuda ADB
// poll opportunity UNDER THE VIA REGION LOCK
// (MMIOBusWithRegion(via.base, ...)). Synchronization changes only internal
// device state: it queues no pseudo-command response and raises no edge. A
// later positive-length hardware report uses the normal Cuda RX path, whose
// latch calls via_update_irq -> nw_via_irq_edge -> the PIC (VIA -> PIC lock
// order, held correctly here). An idle bus emits no packet or interrupt.
static void cuda_autopoll60_via_locked(void *opaque)
{
	CudaADBBridgeTick *tick = (CudaADBBridgeTick *)opaque;
	if (tick->sync) {
		tick->adb->kbd_addr = tick->keyboard_addr;
		tick->adb->mouse_addr = tick->mouse_addr;
		const uint16_t mask = (uint16_t)((1u << tick->keyboard_addr) |
		                                 (1u << tick->mouse_addr));
		if (newworld_machine.use_pmu())
			PmuSyncADBFromHLE(&newworld_machine.pmu(), tick->enabled ? 1 : 0, mask);
		else
			CudaSyncADBFromHLE(tick->cuda, tick->enabled ? 1 : 0, mask);
	}
	if (tick->poll) {
		if (newworld_machine.use_pmu()) {
			tick->retire_deferred =
			    PmuAutopollTickGated(&newworld_machine.pmu(), tick->retire_hold ? 1 : 0) != 0;
		} else {
			tick->retire_deferred =
			    CudaAutopollTickGated(tick->cuda, tick->retire_hold ? 1 : 0) != 0;
		}
	}
}

/* #137/#138 (NS_M18_PIC_VWIN, default-OFF): route the guest's OpenPIC virtual-window
 * programming into our model.
 *
 * ROOT: the guest's OF page table maps virt 0x00010000 -> phys 0xF3040000 (the OpenPIC,
 * [S2B-MMU-MAP]), so the ROM programs the PIC through that VIRTUAL window. But our
 * DIRECT_ADDRESSING JIT-MMU does not honor per-page remaps: a store to virt 0x10000
 * decodes as guest-physical 0x10000 (ordinary RAM) and never faults into the SIGSEGV MMIO
 * trap (sheepshaver_glue.cpp) that services the DIRECT phys hull 0xF3xxxxxx. The write lands
 * silently in a RAM SHADOW of the register file -- [PIC-VMAP] (main_unix.cpp) confirmed the
 * guest's IVPR/IDR sitting in that RAM at virt 0x10000. Consequence: our model keeps src 0x19
 * at reset (masked/prio-0), so every 60Hz raise gates away (measured raises>>1, iacks=0).
 *
 * FIX (faithful, not forge): the shadow RAM already holds the guest's OWN register bytes, in
 * the SAME little-endian byte-lane the guest used to store them (proven: shadow IDR[0x19]
 * reads 0x01000000 via a BE physical read; byte-swapped = 0x00000001 = CPU0, exactly
 * what write_idr expects). We replay each register through openpic_bus_write() -- the very
 * function the physical MMIO fault path uses (it applies the identical __builtin_bswap32
 * byte-lane, then OpenPICWrite -> src_write/write_ivpr/write_idr). So this is byte-identical
 * to the guest having faulted on the MMIO directly; we invent no vector/priority. We sync only
 * the WIRED sources our machine can actually deliver (0x19 VIA/Cuda, 0x24/0x25 eSCC,
 * 0x0d ATA taskfile, 0x0e ATA DBDMA, 0x1b AGP display INTA,
 * 0x1d main-bus display/USB INTA, and with NS_NW_GMAC 0x1c GMAC INTA) plus
 * the CPU-bank CTPR, so untouched sources keep their reset state.
 *
 * The surrogate addresses are PHYSICAL RAM device state, despite being derived
 * from a virtual-window base. Replay and diagnostics must keep reading that backing
 * when S1 switches logical low-memory accessors to physical +0x4000; otherwise a
 * reader-induced change replays unrelated RAM and clears the guest's PIC routes.
 * This does not translate later guest virtual-window writes or establish their
 * producer contract. Proper per-page MMIO routing is still needed to retire the
 * surrogate, including its polling and identical-value-write limits.
 *
 * Runs under the PIC region lock (called via MMIOBusWithRegion), immediately BEFORE the 60Hz
 * raise, so the raise sees the guest's live priority/mask/target. */
void pic_vwin_sync_locked(void *opaque)
{
	OpenPICDevice *p = (OpenPICDevice *)opaque;
	const uint32_t VBASE = 0x00010000u;                    /* guest virtual window base */
	/* #2670: GMAC's source 0x1c is LAST and counted only with NS_NW_GMAC on, so
	 * the gate-off replay set (and every gate-off PIC state) is unchanged. */
	static const unsigned wired[] = { OPENPIC_IRQ_VIA_CUDA,
	                                  OPENPIC_IRQ_ESCC_B, OPENPIC_IRQ_ESCC_A,
	                                  OPENPIC_IRQ_IDE0, OPENPIC_IRQ_IDE1,
	                                  OPENPIC_IRQ_AGP_DISPLAY,
	                                  OPENPIC_IRQ_DISPLAY, OPENPIC_IRQ_GMAC };
	const unsigned n_wired = (unsigned)(sizeof wired / sizeof wired[0]) - (gmac_on ? 0u : 1u);
	/* Replay only transitions in the guest-owned RAM shadow. Replaying every sampled
	 * value was order-incorrect: a later direct physical DefaultInterruptEnabler write
	 * unmasked IDE0 in the model, then the next tick replayed the older unchanged
	 * shadow IVPR and masked it again. On real hardware the virtual and physical
	 * windows alias one device and the later write wins. Delta replay preserves that
	 * order. (As a polling bridge it still cannot observe an identical-value rewrite;
	 * retirement remains proper per-page JIT-MMU routing.) */
	static uint32_t seen_epoch = ~0u;
	static uint32_t last_ctpr_raw;
	static uint32_t last_ivpr_raw[sizeof wired / sizeof wired[0]];
	static uint32_t last_idr_raw[sizeof wired / sizeof wired[0]];
	static uint32_t last_extint_ivpr_raw;
	static uint32_t last_extint_idr_raw;
	static uint32_t last_awacs_ivpr_raw[3];
	static uint32_t last_awacs_idr_raw[3];
	const uint32_t epoch = nw_pic_vwin_epoch.load(std::memory_order_acquire);
	const bool full_replay = seen_epoch != epoch;
	if (full_replay && nw_pic_vwin_seed_baseline.exchange(false, std::memory_order_acq_rel)) {
		last_ctpr_raw = vm_phys_read_memory_4(VBASE + 0x20080u);
		for (unsigned i = 0; i < n_wired; ++i) {
			const uint32_t ioff = 0x10000u + ((uint32_t)wired[i] << 5);
			last_ivpr_raw[i] = vm_phys_read_memory_4(VBASE + ioff);
			last_idr_raw[i] = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
		}
		if (MachineIsLaptop()) {
			const uint32_t ioff = 0x10000u + ((uint32_t)OPENPIC_IRQ_EXTINT_GPIO1 << 5);
			last_extint_ivpr_raw = vm_phys_read_memory_4(VBASE + ioff);
			last_extint_idr_raw = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
		}
		if (awacs_on) {
			static const unsigned awacs_srcs[3] = {
				OPENPIC_IRQ_AWACS, OPENPIC_IRQ_AWACS_TX, OPENPIC_IRQ_AWACS_RX
			};
			for (unsigned j = 0; j < 3; ++j) {
				const uint32_t ioff = 0x10000u + ((uint32_t)awacs_srcs[j] << 5);
				last_awacs_ivpr_raw[j] = vm_phys_read_memory_4(VBASE + ioff);
				last_awacs_idr_raw[j] = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
			}
		}
		seen_epoch = epoch;
		return;
	}
	if (full_replay) {
		last_ctpr_raw = ~0u;
		for (unsigned i = 0; i < n_wired; ++i) {
			last_ivpr_raw[i] = ~0u;
			last_idr_raw[i] = ~0u;
		}
		last_extint_ivpr_raw = ~0u;
		last_extint_idr_raw = ~0u;
		for (unsigned j = 0; j < 3; ++j) {
			last_awacs_ivpr_raw[j] = ~0u;
			last_awacs_idr_raw[j] = ~0u;
		}
		seen_epoch = epoch;
	}

	/* CTPR (region off 0x20080): opens the task-priority gate. During a full
	 * restore, defer it until every source has a CPU target and IVPR. */
	const uint32_t ctpr_raw = vm_phys_read_memory_4(VBASE + 0x20080u);
	if (!full_replay && ctpr_raw != last_ctpr_raw) {
		last_ctpr_raw = ctpr_raw;
		openpic_bus_write(p, OPENPIC_CORE99_BASE + 0x20080u, 4, ctpr_raw);
	}
	for (unsigned i = 0; i < n_wired; i++) {
		uint32_t ioff = 0x10000u + ((uint32_t)wired[i] << 5);   /* IVPR(n) */
		const uint32_t ivpr_raw = vm_phys_read_memory_4(VBASE + ioff);
		const uint32_t idr_raw = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
		/* A full-generation restore must install IDR first: the oracle-exact
		 * IDR write does not reevaluate a pending input, while IVPR does. */
		if (full_replay && idr_raw != last_idr_raw[i]) {
			last_idr_raw[i] = idr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
		}
		if (ivpr_raw != last_ivpr_raw[i]) {
			last_ivpr_raw[i] = ivpr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff, 4, ivpr_raw);
		}
		if (!full_replay && idr_raw != last_idr_raw[i]) {
			last_idr_raw[i] = idr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
		}
	}
	if (MachineIsLaptop()) {
		const uint32_t ioff = 0x10000u + ((uint32_t)OPENPIC_IRQ_EXTINT_GPIO1 << 5);
		const uint32_t ivpr_raw = vm_phys_read_memory_4(VBASE + ioff);
		const uint32_t idr_raw = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
		if (full_replay && idr_raw != last_extint_idr_raw) {
			last_extint_idr_raw = idr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
		}
		if (ivpr_raw != last_extint_ivpr_raw) {
			last_extint_ivpr_raw = ivpr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff, 4, ivpr_raw);
		}
		if (!full_replay && idr_raw != last_extint_idr_raw) {
			last_extint_idr_raw = idr_raw;
			openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
		}
	}
	if (awacs_on) {
		static const unsigned awacs_srcs[3] = {
			OPENPIC_IRQ_AWACS, OPENPIC_IRQ_AWACS_TX, OPENPIC_IRQ_AWACS_RX
		};
		for (unsigned j = 0; j < 3; ++j) {
			const uint32_t ioff = 0x10000u + ((uint32_t)awacs_srcs[j] << 5);
			const uint32_t ivpr_raw = vm_phys_read_memory_4(VBASE + ioff);
			const uint32_t idr_raw = vm_phys_read_memory_4(VBASE + ioff + 0x10u);
			if (full_replay && idr_raw != last_awacs_idr_raw[j]) {
				last_awacs_idr_raw[j] = idr_raw;
				openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
			}
			if (ivpr_raw != last_awacs_ivpr_raw[j]) {
				last_awacs_ivpr_raw[j] = ivpr_raw;
				openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff, 4, ivpr_raw);
			}
			if (!full_replay && idr_raw != last_awacs_idr_raw[j]) {
				last_awacs_idr_raw[j] = idr_raw;
				openpic_bus_write(p, OPENPIC_CORE99_BASE + ioff + 0x10u, 4, idr_raw);
			}
		}
	}
	if (full_replay) {
		last_ctpr_raw = ctpr_raw;
		openpic_bus_write(p, OPENPIC_CORE99_BASE + 0x20080u, 4, ctpr_raw);
	}
	/* ATA frontier diagnostic: record each guest-authored IDE0 IVPR/IDR change.
	 * This observes the RAM shadow before/after the faithful replay above; it does
	 * not invent an enable, vector, priority, or target. */
	static uint32_t last_ide_ivpr_raw = ~0u;
	static uint32_t last_ide_idr_raw = ~0u;
	static uint32_t ide_diag_epoch = ~0u;
	if (ide_diag_epoch != epoch) {
		last_ide_ivpr_raw = ~0u;
		last_ide_idr_raw = ~0u;
		ide_diag_epoch = epoch;
	}
	const uint32_t ide_ivpr_raw = vm_phys_read_memory_4(VBASE + 0x10000u +
	                                               (OPENPIC_IRQ_IDE0 << 5));
	const uint32_t ide_idr_raw = vm_phys_read_memory_4(VBASE + 0x10000u +
	                                             (OPENPIC_IRQ_IDE0 << 5) + 0x10u);
	if (ide_ivpr_raw != last_ide_ivpr_raw || ide_idr_raw != last_ide_idr_raw) {
		last_ide_ivpr_raw = ide_ivpr_raw;
		last_ide_idr_raw = ide_idr_raw;
		const uint32_t ide_ivpr = p->ivpr[OPENPIC_IRQ_IDE0];
		fprintf(stderr,
		        "[PIC-VWIN] guest src 0x0d changed: raw ivpr=%08x idr=%08x -> "
		        "ivpr=%08x %s prio=%u vec=%02x idr=%u\n",
		        ide_ivpr_raw, ide_idr_raw, ide_ivpr,
		        (ide_ivpr & OPENPIC_IVPR_MASK) ? "MASKED" : "enabled",
		        (unsigned)((ide_ivpr & OPENPIC_IVPR_PRIO_MASK) >>
		                   OPENPIC_IVPR_PRIO_SHIFT),
		        (unsigned)(ide_ivpr & OPENPIC_VECTOR_MASK),
		        (unsigned)p->idr[OPENPIC_IRQ_IDE0]);
	}
	/* One-shot decoded trace of the delivered-into-model state for src 0x19. */
	static uint32_t traced_epoch = ~0u;
	const bool traced = traced_epoch == epoch;
	if (!traced) {
		traced_epoch = epoch;
		uint32_t ivpr = p->ivpr[OPENPIC_IRQ_VIA_CUDA];
		fprintf(stderr, "[PIC-VWIN] synced src 0x19: ivpr=0x%08x %s prio=%u vec=0x%02x "
		        "idr=%u ctpr=%u  (shadow ivpr-raw=0x%08x idr-raw=0x%08x ctpr-raw=0x%08x)\n",
		        (unsigned)ivpr,
		        (ivpr & OPENPIC_IVPR_MASK) ? "MASKED" : "enabled",
		        (unsigned)((ivpr & OPENPIC_IVPR_PRIO_MASK) >> OPENPIC_IVPR_PRIO_SHIFT),
		        (unsigned)(ivpr & OPENPIC_VECTOR_MASK),
		        (unsigned)p->idr[OPENPIC_IRQ_VIA_CUDA], (unsigned)p->ctpr,
		        (unsigned)vm_phys_read_memory_4(VBASE + 0x10000u + (0x19u << 5)),
		        (unsigned)vm_phys_read_memory_4(VBASE + 0x10000u + (0x19u << 5) + 0x10u),
		        (unsigned)vm_phys_read_memory_4(VBASE + 0x20080u));
		const uint32_t ide_ivpr = p->ivpr[OPENPIC_IRQ_IDE0];
		fprintf(stderr, "[PIC-VWIN] synced src 0x0d: ivpr=0x%08x %s prio=%u vec=0x%02x "
		        "idr=%u (shadow ivpr-raw=0x%08x idr-raw=0x%08x)\n",
		        (unsigned)ide_ivpr,
		        (ide_ivpr & OPENPIC_IVPR_MASK) ? "MASKED" : "enabled",
		        (unsigned)((ide_ivpr & OPENPIC_IVPR_PRIO_MASK) >> OPENPIC_IVPR_PRIO_SHIFT),
		        (unsigned)(ide_ivpr & OPENPIC_VECTOR_MASK),
		        (unsigned)p->idr[OPENPIC_IRQ_IDE0],
		        (unsigned)vm_phys_read_memory_4(VBASE + 0x10000u + (OPENPIC_IRQ_IDE0 << 5)),
		        (unsigned)vm_phys_read_memory_4(VBASE + 0x10000u + (OPENPIC_IRQ_IDE0 << 5) + 0x10u));
		fflush(stderr);
	}
}
// TimerConfigureGuestClock samples local Mac wall time once at bring-up.
// TimerDateTime is thereafter pure scaled-clock arithmetic and safe under the
// Cuda bus-region lock.
static uint32_t cuda_now_mac(void *)
{
	return TimerDateTime();
}
// #2565 bridge-side tail witness state; the full WHY is above adb_tail_pre_arm().
struct ADBTailWitness {
	uint64 checked;                  // posts examined
	uint64 arm_retired;              // arms that saw the previous post retired
	uint64 arm_outstanding;          // arms that saw it still armed (not yet retired)
	uint64 dequeue_before_retire;    // posts made while the previous post was outstanding
	uint64 retired_without_dispatch; // retired without transport-specific length marker
	uint64 in_tail_posts;            // posts the device counted inside the RX tail
	bool outstanding;                // a post has not yet been seen retired
	uint64 out_pkt;                  // its Cuda autopoll packet ordinal
	bool out_kbd;                    // it was a keyboard (vs mouse) report
	uint8 out_code;                  // keyboard code (bit 7 = up)
	unsigned out_seq;                // its [ADB-KEY] phase=deliver seq, 0 = unprinted
	unsigned lines;                  // event lines printed (capped)
};
static bool bridge_known = false;
static bool bridge_was_ready = false;
static uint8_t bridge_keyboard_addr = 0;
static uint8_t bridge_mouse_addr = 0;
static ADBTailWitness g_adb_tail;
// #2565 retire gate (adb_retire_gate.h owns the WHY). Tick-thread only. Initialised
// on first use from NS_ADB_RETIRE_GATE (default on; =0 restores the pre-gate
// dequeue-on-idle behaviour for rollback or A/B).
static ADBRetireGate g_adb_retire_gate;
static bool g_adb_retire_gate_init = false;
static void reset_usb_route_locked(void *)
{
	// Capture mode belongs to the host. Targets and button state belonged
	// to the guest whose RAM was just discarded.
	const bool relative = usb_host_mouse_route.relative;
	usb_host_mouse_route = {};
	usb_host_mouse_route.relative = relative;
	usb_mouse_selected = usb_mouse_initial_selection;
	usb_hid_claim_frames = 0;
	usb_hid_claim_warned = false;
	usb_hid_gamepad_configured_logged = false;
}

bool newworld_bus_wiring_reset_for_restart(void)
{
	// The tick thread is stopped and scheduler events have been drained.
	g_atapi_pacing_pending_deadline.store(0, std::memory_order_release);
	g_adb_tail = {};
	g_adb_retire_gate = {};
	g_adb_retire_gate_init = false;
	bridge_known = bridge_was_ready = false;
	bridge_keyboard_addr = bridge_mouse_addr = 0;
	return !usb_on || MMIOBusWithRegion(USB_OHCI_CORE99_BASE, reset_usb_route_locked, nullptr);
}

static ADBRetireGate *adb_retire_gate(void)
{
	if (!g_adb_retire_gate_init) {
		const char *e = getenv("NS_ADB_RETIRE_GATE");
		adb_retire_gate_init(&g_adb_retire_gate, !(e && strcmp(e, "0") == 0),
		                     ADB_RETIRE_GATE_BOUND);
		g_adb_retire_gate_init = true;
	}
	return &g_adb_retire_gate;
}

// Thin adapter onto the Task 2 ADB stub (signatures match by design).
static int cuda_adb_adapter(void *opaque, uint8_t cmd, const uint8_t *listen_data,
                            int listen_len, uint8_t *reply, int reply_max)
{
	ADBStub *bus = (ADBStub *)opaque;
	int len = ADBStubCommand(bus, cmd, listen_data, listen_len, reply, reply_max);
	if (len != 0 || (cmd & 0x0f) != 0x0c)
		return len;

	const uint8_t addr = cmd >> 4;
	if (addr == bus->mouse_addr) {
		/* The ADB bridge still owns the keyboard when the native USB mouse is
		 * selected, but it must not also close the absolute-pointer feedback loop.
		 * Its saved ADB target is the boot cursor position; feeding later USB-owned
		 * RawMouse positions back through that target actively pulls the cursor to
		 * the corner. Keep the enumerated legacy mouse idle while USB owns host
		 * motion/buttons. Explicit mousebus=adb retains the complete old path. */
		/* Sample before the USB early-return so the probe covers both arms:
		 * the Talk cadence is the guest asking for input, which is exactly when
		 * MTemp would advance if anything were staging it. */
		ns_m18_cursor_lowmem_sample();
		if (usb_mouse_selected) {
			static bool reported = false;
			if (!reported) {
				reported = true;
				fprintf(stderr, "[ADB-BRIDGE] legacy mouse idle; native USB owns pointer input\n");
			}
			return 0;
		}
		const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
		if (raw_mouse != 0xffffffffu)
			ADBSetHardwareInputGuestPosition(
			    (int)(int16_t)(raw_mouse & 0xffffu),
			    (int)(int16_t)(raw_mouse >> 16));
		return ADBHardwareInputTalk(true, reply, reply_max, bus->mouse_handler);
	}
	if (addr == bus->kbd_addr) {
		/* #1126: record the command byte the guest will actually see.
		 *
		 * The pure-68k completion adapter (rom_patches.cpp:5556-5586) dispatches on
		 * buffer[2] against a HARDCODED 0x2c (kbd@2) / 0x3c (mouse@3) and `rts` -- fail
		 * closed, no counter, no trace -- on anything else. The ADB stub honours Listen-R3
		 * address moves unconditionally, and this handler follows bus->kbd_addr
		 * dynamically, so after a readdress the [ADB-KEY] deliver trace keeps firing while
		 * every keyboard packet is silently dropped one layer down. That drop sits AFTER
		 * every measurement taken on this bug so far, which is why it has stayed invisible.
		 *
		 * Log the byte once, and again whenever it changes. If it is ever != 0x2c the
		 * adapter is dropping; if it is always 0x2c that whole candidate is dead. */
		static uint8 last_cmd = 0xff;
		if ((uint8)cmd != last_cmd) {
			last_cmd = (uint8)cmd;
			fprintf(stderr, "[ADB-KBD-CMD] keyboard Talk cmd=%02x (adapter matches 0x2c; "
			        "%s)\n", (unsigned)cmd,
			        ((uint8)cmd == 0x2c) ? "dispatch OK"
			                        : "MISMATCH -> pure-68k adapter will fail-closed rts");
			fflush(stderr);
		}
		return ADBHardwareInputTalk(false, reply, reply_max);
	}
	return len;
}

// #334 HLE/native callback registration. Replacing _ADBOp means the classic HLE
// owns enumeration and the native ROM ADB manager never leaves a receive request
// registered with Cuda. Use the ROM's own request/completion mechanism instead of
// patching its ISR: its own RX buffer doubles as the empty request record. A
// guarded pure-68k completion reads the ROM-drained Cuda RX buffer and tail-calls
// the HLE-owned per-device callback directly. The original callback is
// deliberately displaced: it tail-dispatches into the native ADB manager that
// HLE replaced, so invoking both managers sends a real Power report into
// SysError.
//
// G+0x30 is the native request-list anchor and G+0x34 the current request. Arm
// only when the list is otherwise empty; never replace a real native request.
// The ROM consumes this one-shot, so the 60 Hz bridge re-arms it before polling.
/* #1126/#1128: name WHY this refused.
 *
 * Every `return false` below makes the caller clear tick.poll, so that tick delivers no
 * autopoll input at all -- and until now all five refusal paths were SILENT while only the
 * success path traced. A gate that suppresses input without saying so is indistinguishable
 * downstream from a guest that ignored the input, which is precisely the ambiguity #1126 and
 * #1128 have been stuck in. Rate-limited (first, then powers of ten, plus every change of
 * reason) and gated by the existing NS_M18_ADB_HLE_TRACE, so it costs nothing when off. */
static void cuda_arm_refused(const char *why)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_M18_ADB_HLE_TRACE");
		on = (e && *e && *e != '0') ? 1 : 0;
	}
	if (!on)
		return;
	static unsigned long long n = 0, next = 1;
	static const char *last = NULL;
	const bool changed = (last != why);
	n++;
	if (n != next && !changed)
		return;
	if (n == next)
		next *= 10;
	last = why;
	fprintf(stderr, "[ADB-HLE-TRACE] arm REFUSED #%llu reason=%s -- autopoll suppressed "
	        "this tick%s\n", (unsigned long long)n, why,
	        changed ? "  <-- reason changed" : "");
	fflush(stderr);
}

static bool cuda_hle_native_request_arm(uint8 keyboard_addr, uint8 mouse_addr)
{
	const uint32 globals = ReadMacInt32(0x0de0);
	if (globals < guest_min_valid_addr(RAMBase) || globals > RAMBase + RAMSize - 0x40)   // #1173: guest_ptr_bounds.h floor
		return (cuda_arm_refused("globals-out-of-range"), false);
	const uint32 anchor = ReadMacInt32(globals + 0x30);
	const uint32 current = ReadMacInt32(globals + 0x34);
	// The ROM's RX buffer at G+0x18 is also a valid minimal request for this
	// packet class: its native completion slot is G+0x28 == request+0x10.
	// Type 0x40 takes the direct completion path and does not consume any of
	// the other request fields. Reuse those real fields instead of inventing
	// an out-of-band descriptor address.
	const uint32 request = globals + 0x18;
	const uint32 callback_slot = ReadMacInt32(globals + 0x28);
	const uint32 rom_callback = ADBNativeCompletionProc();
	const uint32 callback_proc = ADBHLECompletionProc();
	if (anchor == 0 || (current != anchor && current != request))
		return (cuda_arm_refused(anchor == 0 ? "anchor-empty"
		                                     : "guest-request-in-flight"), false);
	// The compact pure-68k adapter has immutable command bytes for the verified
	// HLE layout. A collision-driven readdress must not be misdelivered.
	if (keyboard_addr != 2 || mouse_addr != 3)
		return (cuda_arm_refused("readdressed-devices"), false);
	if (rom_callback == 0 || callback_proc == 0 ||
	    (callback_slot != rom_callback && callback_slot != callback_proc))
		return (cuda_arm_refused(callback_proc == 0 ? "hle-completion-not-installed"
		                         : (rom_callback == 0 ? "rom-completion-unknown"
		                                              : "callback-slot-foreign")), false);
	if (callback_slot != callback_proc)
		WriteMacInt32(globals + 0x28, callback_proc);
	if (current == anchor) {
		WriteMacInt32(globals + 0x34, request);
		const char *trace = getenv("NS_M18_ADB_HLE_TRACE");
		static unsigned trace_count = 0;
		if (trace && *trace && *trace != '0' && trace_count++ < 24)
			fprintf(stderr, "[ADB-HLE-TRACE] armed native request=%08x "
			        "callback=%08x (pure-68k native RX -> HLE) "
			        "G=%08x anchor=%08x\n",
			        (unsigned)request, (unsigned)callback_proc,
			        (unsigned)globals, (unsigned)anchor);
	}
	return true;
}

// --- S4 Cuda timer-delayed SR-int delivery adapters (NS_CUDA_SR_TIMER) ----------
// Prod wiring for the dev_cuda timer seam (CudaBindTimerDelivery).  The scheduling
// adapter posts a one-shot on g_event_sched; when it fires it runs the Cuda callback
// UNDER the VIA region lock (MMIOBusWithRegion) — the same lock contract the VIA's
// own timer_arm uses, so VIALatchIFRBits / any reschedule mutate VIA state safely.
// Mark it fire_while_yielded: NS_M18_NK_SUPERVISOR yields ordinary host timers,
// but the live NK now owns this real device completion. Suppressing it lets the
// ROM consume byte 0 of an RX packet and then wait forever for byte 1 (#334).
// The callback pointer/opaque are captured by value into the lambda (the Cuda passes
// the SAME cb each time; heap-free).  See dev_cuda.h S4 seam contract + M14-FINDINGS.
static void cuda_sr_schedule_adapter(void *sched_opaque, uint64_t delay_ns,
                                     void (*cb)(void *), void *cb_opaque)
{
	EventScheduler *sched = (EventScheduler *)sched_opaque;
	uint32_t via_base = newworld_machine.via().base;
	sched->schedule_in(delay_ns, [cb, cb_opaque, via_base]() {
		MMIOBusWithRegion(via_base, cb, cb_opaque);   // run under the VIA region lock
	}, true);
}
static void cuda_sr_latch_adapter(void *via_opaque, uint8_t ifr_bits)
{
	VIALatchIFRBits((VIA6522 *)via_opaque, ifr_bits);
}
static int cuda_sr_ier_ready_adapter(void *via_opaque)
{
	return VIAIERHasSR((VIA6522 *)via_opaque);
}

// A valid native Cuda POWERDOWN command is a terminal hardware event. This
// callback runs under the VIA region lock: only latch intent and request a
// CPU-loop unwind here. RESET_SYSTEM remains ACKed/counted by the device but is
// deliberately not wired to the legacy, separately unvalidated restart loop.
// The normal emulation thread performs logging and teardown after execute()
// returns.
std::atomic<uint8> cuda_system_control_request(0);
HostForceQuitLatch host_force_quit_request;
bool ns_newworld_restart_enabled()
{
	// #3360 Stage 3: same-PID Restart is unconditional for NewWorld profiles;
	// NS_NEWWORLD_RESTART and #460 exit-75 relaunch are retired.
	return MachineProfileIsNewWorld();
}
static void cuda_system_control_adapter(void *, uint8 command)
{
	uint8 canonical = command;
	if (newworld_machine.use_pmu()) {
		if (command == PMU_SHUTDOWN)
			canonical = CUDA_CMD_POWERDOWN;
		else if (command == PMU_RESET)
			canonical = CUDA_CMD_RESET_SYSTEM;
	}
	if (canonical != CUDA_CMD_POWERDOWN && canonical != CUDA_CMD_RESET_SYSTEM)
		return;
	// MMIO may run on the Mach exception-handler thread. Publish only the
	// terminal intent here; the emulation thread consumes it after execute()
	// unwinds and remains the sole writer of the legacy main-loop booleans.
	cuda_system_control_request.store(canonical, std::memory_order_release);
	ns_request_cpu_exec_return();
}

/* #2851 PK-8: newclassic has no Cuda device model; its Egret veneer EMUL_OP
 * (emul_op.cpp OP_POWEROFF, veneer arm) forwards a guest-authored PSEUDO/POWERDOWN
 * here so the same terminal intent and the same emul_func receipt follow as on
 * the product. CPU thread, inside an EMUL_OP: no bus lock is held. */
void ns_pk_cuda_system_control(uint8 command)
{
	cuda_system_control_adapter(NULL, command);
}

// End-of-session capacity report. Several subsystems here are bounded by fixed
// caps that degrade QUIETLY when reached: the JIT stops chaining, an ADB report
// carries motion over to the next poll, Cuda drops bytes that overran its input
// buffer. None of that raises an error, so a session can be measurably worse
// than it should be with nothing in the log saying so. This prints one table at
// exit answering "did any cap bind?", so a perf finding can be qualified (or
// dismissed) without re-running under a diagnostic gate.
//
// BOUND means the cap was reached at least once. High-water marks survive JIT
// cache flushes, which reset the live pools -- a session that saturated and then
// recycled still reports BOUND, because the degradation really happened.
void saturation_report_atexit(void)
{
	static bool dumped = false;
	if (dumped)
		return;
	dumped = true;

	// Declared locally, matching the ppc_jit_aarch64_get_stats idiom above (the
	// JIT header is not on this TU's include path).
	extern void ppc_jit_aarch64_saturation(int *, int *, unsigned long long *,
	                                       int *, int *, unsigned long long *);
	int chain_hw = 0, chain_lim = 0, bc_hw = 0, bc_lim = 0, adb_peak = 0, adb_retained = 0;
	unsigned long long chain_dropped = 0, flushes = 0;
	uint64 adb_clamped = 0;
	ppc_jit_aarch64_saturation(&chain_hw, &chain_lim, &chain_dropped,
	                           &bc_hw, &bc_lim, &flushes);
	extern void ppc_jit_aarch64_code_cache_occupancy(size_t *, size_t *, size_t *,
	                                                 unsigned long long *,
	                                                 unsigned long long *);
	extern unsigned long long ppc_jit_aarch64_thrash_warnings(void);
	size_t cc_peak = 0, cc_used = 0, cc_cap = 0;
	unsigned long long cc_forced = 0, bc_pool_full = 0;
	ppc_jit_aarch64_code_cache_occupancy(&cc_peak, &cc_used, &cc_cap, &cc_forced, &bc_pool_full);
	ADBGetSaturation(&adb_clamped, &adb_peak, &adb_retained);

	const bool chain_bound = chain_lim > 0 && chain_hw >= chain_lim;
	const bool bc_bound    = bc_lim > 0 && bc_hw >= bc_lim;
	// BOUND on the RETAINED figure: clamping alone is normal on a fast flick, but
	// motion still queued after a report is deferred and shows up as cursor drift.
	const bool adb_bound   = adb_retained > 0;
	const bool cuda_bound  = newworld_machine.cuda().in_overflows > 0;
	const int  n_bound = (chain_bound ? 1 : 0) + (bc_bound ? 1 : 0) +
	                     (adb_bound ? 1 : 0) + (cuda_bound ? 1 : 0);

	fprintf(stderr, "[SATURATION] session capacity report "
	        "(BOUND = cap reached at least once)\n");
	fprintf(stderr, "[SATURATION]   jit-chain-sites   high_water=%d/%d dropped=%llu   %s\n",
	        chain_hw, chain_lim, chain_dropped,
	        chain_bound ? "** BOUND **" : "ok");
	fprintf(stderr, "[SATURATION]   jit-block-cache   high_water=%d/%d flushes=%llu   %s\n",
	        bc_hw, bc_lim, flushes, bc_bound ? "** BOUND **" : "ok");
	// #2601: informational, NOT one of the 4 BOUND caps. A full code arena is
	// recycled by design (forced_flushes), so counting it here would change the
	// verdict line existing parsers read; the receipt answers "how full did it
	// get" and "how often did it refill". pool_full_flushes names the block-pool
	// cap events that the jit-block-cache line above only implies.
	fprintf(stderr, "[SATURATION]   jit-code-cache    peak_used=%zu/%zu used_at_exit=%zu "
	        "peak_pct=%.1f forced_flushes=%llu pool_full_flushes=%llu block_pool_hw=%d/%d "
	        "thrash_warnings=%llu\n",
	        cc_peak, cc_cap, cc_used, cc_cap ? 100.0 * (double)cc_peak / (double)cc_cap : 0.0,
	        cc_forced, bc_pool_full, bc_hw, bc_lim, ppc_jit_aarch64_thrash_warnings());
	fprintf(stderr, "[SATURATION]   adb-input-report  clamped_talks=%llu peak_arrival=%d "
	        "peak_retained=%d units   %s\n",
	        (unsigned long long)adb_clamped, adb_peak, adb_retained,
	        adb_bound ? "** BOUND **" : "ok");
	fprintf(stderr, "[SATURATION]   cuda-sr-input     overflows=%llu   %s\n",
	        (unsigned long long)newworld_machine.cuda().in_overflows, cuda_bound ? "** BOUND **" : "ok");
	if (n_bound == 0)
		fprintf(stderr, "[SATURATION] verdict: no cap bound this session\n");
	else
		fprintf(stderr, "[SATURATION] verdict: %d of 4 caps BOUND - perf findings from this "
		        "session are qualified; see docs/DIAGNOSTICS.md \"saturation report\"\n", n_bound);
}

/* NS_M18_IRQ_FLIGHT_DUMP=1 -- one-boot interrupt-tree flight recorder for the
 * exact-ROM bring-up path.  The level-1 primary record is heap-relative: a
 * literal address from an earlier run silently watches the wrong allocation on
 * the next one.  Re-derive MotherBoardHAL globals from the guest-owned
 * ExpandMem chain each sample, retain only value transitions, and print the
 * structures needed to interpret the transition together.  The 60 Hz sampler
 * can miss a write that changes and reverts between samples; pair it with
 * NS_JIT_TRACE_RING/NS_JIT_WATCH_ADDR for block-boundary writer context. */
struct NSIrqFlightEvent {
	uint64_t seq;
	uint64_t host_us;
	uint32_t ticks;
	uint32_t globals;
	uint32_t old_value;
	uint32_t new_value;
};

static bool ns_irq_flight_enabled()
{
	static const bool enabled = MachineEnvFlag("NS_M18_IRQ_FLIGHT_DUMP");
	return enabled;
}

static uint32_t ns_irq_flight_globals()
{
	const uint32_t expandmem = ns_m18_bootstate_read32(0x02b6u);
	if (!guest_range_ok(expandmem, RAMBase, 0x0f000000u))   // #1173: guest_ptr_bounds.h floors the RAMBase==0 null gap
		return 0;
	const uint32_t globals = ns_m18_bootstate_read32(expandmem + 0x210u);
	return guest_range_ok(globals, RAMBase, 0x0f000000u) ? globals : 0;   // #1173: guest_ptr_bounds.h
}

static uint16_t ns_irq_flight_read16(uint32_t addr)
{
	const uint32_t word = ns_m18_bootstate_read32(addr & ~3u);
	const unsigned shift = (addr & 2u) ? 0u : 16u;
	return (uint16_t)((word >> shift) & 0xffffu);
}

static void ns_irq_flight_snapshot(const char *where, uint32_t globals)
{
	if (!globals) {
		fprintf(stderr, "[IRQ-FLIGHT] %s globals=UNRESOLVED via [[$2b6]+0x210]\n", where);
		return;
	}
	fprintf(stderr,
	        "[IRQ-FLIGHT] %s globals=%08x vectors={L0:%08x/%08x "
	        "L1:%08x/%08x L2:%08x/%08x} lowmem64=%08x\n",
	        where, globals,
	        ns_m18_bootstate_read32(globals + 0x08u),
	        ns_m18_bootstate_read32(globals + 0x0cu),
	        ns_m18_bootstate_read32(globals + 0x28u),
	        ns_m18_bootstate_read32(globals + 0x2cu),
	        ns_m18_bootstate_read32(globals + 0x48u),
	        ns_m18_bootstate_read32(globals + 0x4cu),
	        ns_m18_bootstate_read32(0x64u));

	/* MotherBoardHAL's category-1 primary selects a row using this current
	 * vector.  A bounded node read explains whether the row still names the
	 * Cuda member when the dispatcher record disappears. */
	const uint32_t slot = ns_m18_bootstate_read32(globals + 0xa0cu);
	if (slot < 64u) {
		const uint32_t row = globals + 0xa28u + slot * 20u;
		const uint32_t node4 = ns_m18_bootstate_read32(row + 4u);
		const uint32_t node12 = ns_m18_bootstate_read32(row + 12u);
		fprintf(stderr,
		        "[IRQ-FLIGHT] %s category1 slot=%u row=%08x "
		        "words={%08x,%08x,%08x,%08x,%08x} half18=%04x\n",
		        where, slot, row,
		        ns_m18_bootstate_read32(row + 0u), node4,
		        ns_m18_bootstate_read32(row + 8u), node12,
		        ns_m18_bootstate_read32(row + 16u),
		        ns_irq_flight_read16(row + 18u));
		const uint32_t nodes[2] = {node4, node12};
		for (unsigned i = 0; i < 2; ++i) {
			const uint32_t node = nodes[i];
			if (node >= guest_min_valid_addr(RAMBase) && (uint64_t)node + 12u <= (uint64_t)RAMBase + 0x0f000000u)   // #1173: guest_ptr_bounds.h floor
				fprintf(stderr,
				        "[IRQ-FLIGHT] %s node%u=%08x "
				        "words={%08x,%08x,%08x}\n",
				        where, i, node,
				        ns_m18_bootstate_read32(node + 0u),
				        ns_m18_bootstate_read32(node + 4u),
				        ns_m18_bootstate_read32(node + 8u));
		}
	} else {
		fprintf(stderr, "[IRQ-FLIGHT] %s category1 slot=%08x INVALID\n", where, slot);
	}

	const uint32_t table = ns_m18_bootstate_read32(globals + 0x1068u);
	fprintf(stderr, "[IRQ-FLIGHT] %s closure-table=%08x\n", where, table);
	if (guest_range_ok(table, RAMBase, 0x0f000000u)) {   // #1173: guest_ptr_bounds.h
		for (unsigned i = 0; i < 8; ++i) {
			const uint32_t record = table + i * 10u;
			const uint16_t vector = ns_irq_flight_read16(record + 8u);
			fprintf(stderr,
			        "[IRQ-FLIGHT] %s route[%u]=set:%08x member:%08x vector:%04x%s\n",
			        where, i, ns_m18_bootstate_read32(record),
			        ns_m18_bootstate_read32(record + 4u), vector,
			        vector == 0x0800u ? " SENTINEL" : "");
			if (vector == 0x0800u)
				break;
		}
	}

	/* The current investigation called this “0xde0 state” without yet proving
	 * whether it meant absolute 68k low memory or a globals-relative field.  Read
	 * both and keep their identities explicit; do not collapse them into one fact. */
	fprintf(stderr,
	        "[IRQ-FLIGHT] %s de0-identity-unresolved absolute[00000de0]=%08x "
	        "globals-relative[%08x]=%08x\n",
	        where, ns_m18_bootstate_read32(0x0de0u), globals + 0xde0u,
	        ns_m18_bootstate_read32(globals + 0xde0u));
	fprintf(stderr,
	        "[IRQ-FLIGHT] %s device-state follows in ordinary [VIA]/[CUDA]/[PIC] "
	        "term-dump lines; this recorder does not duplicate or reinterpret those counters\n",
	        where);
	fflush(stderr);
}

static NSIrqFlightEvent s_irq_flight_events[64];
static uint64_t s_irq_flight_seq = 0;
static uint32_t s_irq_flight_last = 0;
static bool s_irq_flight_have_last = false;
static bool s_irq_flight_first_zero = false;

void ns_irq_flight_poll(void)
{
	if (!ns_irq_flight_enabled())
		return;
	const uint32_t globals = ns_irq_flight_globals();
	if (!globals)
		return;
	const uint32_t value = ns_m18_bootstate_read32(globals + 0x28u);
	if (s_irq_flight_have_last && value != s_irq_flight_last) {
		NSIrqFlightEvent &event = s_irq_flight_events[s_irq_flight_seq % 64u];
		event.seq = s_irq_flight_seq++;
		event.host_us = GetTicks_usec();
		event.ticks = ns_m18_bootstate_read32(0x016au);
		event.globals = globals;
		event.old_value = s_irq_flight_last;
		event.new_value = value;
		if (s_irq_flight_last != 0u && value == 0u && !s_irq_flight_first_zero) {
			s_irq_flight_first_zero = true;
			fprintf(stderr,
			        "[IRQ-FLIGHT] FIRST nonzero->zero seq=%llu host_us=%llu "
			        "Ticks=%08x record=%08x %08x->%08x "
			        "guest-context=pair-with-[WATCH]/[WATCH-REGS]\n",
			        (unsigned long long)event.seq,
			        (unsigned long long)event.host_us, event.ticks,
			        globals + 0x28u, event.old_value, event.new_value);
			ns_irq_flight_snapshot("first-zero", globals);
		}
	}
	s_irq_flight_last = value;
	s_irq_flight_have_last = true;
}

void ns_irq_flight_dump_atexit(void)
{
	if (!ns_irq_flight_enabled())
		return;
	const uint64_t retained = s_irq_flight_seq < 64u ? s_irq_flight_seq : 64u;
	const uint64_t oldest = s_irq_flight_seq - retained;
	fprintf(stderr,
	        "[IRQ-FLIGHT] summary samples-live=%u transitions=%llu retained=%llu "
	        "dropped=%llu first-nonzero-zero=%u sampler=host-60Hz\n",
	        s_irq_flight_have_last ? 1u : 0u,
	        (unsigned long long)s_irq_flight_seq,
	        (unsigned long long)retained,
	        (unsigned long long)(s_irq_flight_seq - retained),
	        s_irq_flight_first_zero ? 1u : 0u);
	for (uint64_t i = 0; i < retained; ++i) {
		const NSIrqFlightEvent &event = s_irq_flight_events[(oldest + i) % 64u];
		fprintf(stderr,
		        "[IRQ-FLIGHT #%llu] host_us=%llu Ticks=%08x globals=%08x "
		        "record=%08x %08x->%08x\n",
		        (unsigned long long)event.seq,
		        (unsigned long long)event.host_us, event.ticks, event.globals,
		        event.globals + 0x28u, event.old_value, event.new_value);
	}
	ns_irq_flight_snapshot("exit", ns_irq_flight_globals());
}

/* Is a guest address actually backed by mapped RAM? Diagnostics that read FIXED
 * NewWorld/HEAVY addresses must ask, because those addresses are only mapped on that
 * machine profile. Reading one on an OldWorld boot faults -- and when it happens in an
 * ATEXIT dump the process dies during Quit(), which reads as "the emulator crashed on
 * shutdown" rather than "a diagnostic read an address that does not exist here".
 * MEASURED: `sheep boot --profile oracle-86-cfm-watch` died with SIGSEGV at
 * 0x400068ff4f18 = guest 0x68ff4000+0xf18, the forge-IRP probe below. */
static inline bool ns_guest_ram_readable(uint32 addr, uint32 len)
{
	if (RAMBase == 0 && RAMSize == 0)
		return false;
	if (addr < guest_min_valid_addr(RAMBase))   // #1173: guest_ptr_bounds.h floor
		return false;
	const uint64_t end = (uint64_t)addr + len;
	return end <= (uint64_t)RAMBase + RAMSize;
}

/* #2582: the guest->host view ReadMacInt*() would actually load from, for the
 * ns_diag_guest_span.h predicate. vm_do_get_real_address() applies the same paged-MMU
 * consult as the read; vm_is_mmio() marks device windows the predicate refuses. */
#if EMULATED_PPC
static uint8_t *ns_diag_resolve_guest(uint32_t a) { return (uint8_t *)vm_do_get_real_address(a); }
static bool ns_diag_is_device(uint32_t a) { return vm_is_mmio(a); }
#else
static uint8_t *ns_diag_resolve_guest(uint32_t a) { return (uint8_t *)Mac2HostAddr(a); }
static bool ns_diag_is_device(uint32_t) { return false; }
#endif
static bool ns_diag_guest_readable(uint32_t addr, uint32_t len)
{
	return ns_diag_guest_span_readable(addr, len, ns_diag_resolve_guest, ns_diag_is_device);
}
static uint32_t ns_diag_read16(uint32_t a) { return (uint32_t)ReadMacInt16(a); }
static uint32_t ns_diag_read32(uint32_t a) { return (uint32_t)ReadMacInt32(a); }
static NsDiagGuestReader ns_diag_guest_reader(void)
{
	NsDiagGuestReader r = { ns_diag_read16, ns_diag_read32, ns_diag_guest_readable };
	return r;
}

void mmio_dump_stats_atexit(void)
{
	// Normal guest shutdown returns through Quit(), which releases guest mappings
	// before C atexit handlers run. Dump once while those mappings are still live;
	// the registered atexit invocation then becomes a no-op. The SIGTERM diagnostic
	// drain still reaches this function directly through exit() as before.
	static bool dumped = false;
	if (dumped)
		return;
	dumped = true;

	MMIOBusDumpStats(stderr);
	// #3174: what happened to every JIT fault behind those jit_faults= counts
	// (patched, warming, or refused and why).
	MMIOMachFaultReport(stderr, "exit");
	// Emit the VIA's one-shot Cuda warning here (the device latches it on the
	// fault-reachable path where stdio is forbidden; §2g).
	const char *cuda_warn = VIATakePendingWarning(&newworld_machine.via());
	if (cuda_warn)
		fprintf(stderr, "[MMIO] via6522: Cuda-protocol register touched (%s) - "
		        "loud stub only until M3 (MACHINE-LAYER-PLAN M3)\n", cuda_warn);
	// M6a Wave 2 #4: per-register VIA read histogram — identifies WHICH register
	// a guest poll loop hammers (the heartbeat's mmio=V: count is per-region only).
	char via_hist[256];
	if (VIAFormatReadHistogram(&newworld_machine.via(), via_hist, sizeof(via_hist)))
		fprintf(stderr, "[VIA] reads: %s\n", via_hist);
	// A level OpenPIC source can be acknowledged indefinitely while its VIA
	// input remains asserted.  Keep the final IFR/IER pair beside the read
	// histogram so an interrupt storm cannot masquerade as useful guest work.
	if (VIAFormatState(&newworld_machine.via(), via_hist, sizeof(via_hist)))
		fprintf(stderr, "[VIA] state: %s\n", via_hist);
	// M3b C3 polarity forensics: ORB write-value transitions (the 68k handshake
	// engines are PPC-probe-invisible; the written bit pattern is the evidence).
	if (VIAFormatOrbTrace(&newworld_machine.via(), via_hist, sizeof(via_hist)))
		fprintf(stderr, "[VIA] orb: %s\n", via_hist);
	char via_sr_order[32768];
	if (VIAFormatSROrderTrace(&newworld_machine.via(), via_sr_order, sizeof(via_sr_order)))
		fprintf(stderr, "[VIA-SR-ORDER] %s\n", via_sr_order);
	// M3b Task 3: drain the Cuda's latched warning (same pattern as the VIA's —
	// latched on fault-reachable paths where stdio is forbidden, §2g) and dump
	// the protocol counters. This atexit only registers inside the bus gate,
	// so paravirtual output is untouched.
	const char *cuda_pending = CudaTakePendingWarning(&newworld_machine.cuda());
	if (cuda_pending)
		fprintf(stderr, "[CUDA] warning: %s\n", cuda_pending);
	if (newworld_machine.cuda().orb_writes || newworld_machine.cuda().sr_reads || newworld_machine.cuda().sr_writes) {
		char cuda_stats[1024];   // #421: grew past 512 when the autopoll skip-reason split was added
		if (CudaFormatStats(&newworld_machine.cuda(), cuda_stats, sizeof(cuda_stats)))
			fprintf(stderr, "[CUDA] %s\n", cuda_stats);
		// #2565 tail witness, device then bridge half (both always counted;
		// see the ADBTailWitness comment for what they do not establish).
		if (CudaFormatTailWitness(&newworld_machine.cuda(), cuda_stats, sizeof(cuda_stats)))
			fprintf(stderr, "[CUDA-TAIL] %s\n", cuda_stats);
		fprintf(stderr, "[ADB-TAIL] summary checked=%llu dequeue_before_retire=%llu "
		        "retired_without_dispatch=%llu in_tail_posts=%llu arm=retired:%llu/"
		        "outstanding:%llu outstanding_now=%d last_pkt=%llu gate=%s deferred=%llu "
		        "deferred_pending=%llu retire_timeouts=%llu max_streak=%u\n",
		        (unsigned long long)g_adb_tail.checked,
		        (unsigned long long)g_adb_tail.dequeue_before_retire,
		        (unsigned long long)g_adb_tail.retired_without_dispatch,
		        (unsigned long long)g_adb_tail.in_tail_posts,
		        (unsigned long long)g_adb_tail.arm_retired,
		        (unsigned long long)g_adb_tail.arm_outstanding,
		        g_adb_tail.outstanding ? 1 : 0,
		        (unsigned long long)g_adb_tail.out_pkt,
		        !adb_retire_gate()->enabled ? "off"
		            : (adb_retire_gate()->armed ? "on" : "on-unarmed"),
		        (unsigned long long)adb_retire_gate()->deferred,
		        (unsigned long long)adb_retire_gate()->deferred_pending,
		        (unsigned long long)adb_retire_gate()->timeouts,
		        adb_retire_gate()->max_streak);
	}
	CudaDumpPacketTrace(stderr);   // no-op unless NS_CUDA_TRACE=1
	if (newworld_machine.use_pmu()) {
		const char *pmu_pending = PmuTakePendingWarning(&newworld_machine.pmu());
		if (pmu_pending)
			fprintf(stderr, "[PMU] warning: %s\n", pmu_pending);
		char pmu_stats[512];
		if (PmuFormatStats(&newworld_machine.pmu(), pmu_stats, sizeof(pmu_stats)))
			fprintf(stderr, "[PMU] %s\n", pmu_stats);
		fprintf(stderr, "[PMU-BACKLIGHT] level=%u on=%u updates=%llu mod=%u\n",
		        (unsigned)g_pmu_backlight_level.load(std::memory_order_relaxed),
		        g_pmu_backlight_on.load(std::memory_order_relaxed) ? 1u : 0u,
		        (unsigned long long)g_pmu_backlight_updates.load(std::memory_order_relaxed),
		        (unsigned)PmuBacklightHostColorMod());
		PmuDumpPacketTrace(stderr);
	}
	// Wave-2 W2-3: OpenPIC counters + warning latch + the Q8 first-IACK record
	// (term-dump path: NS_TERM_DUMP=1 turns SIGTERM into exit(1), so this
	// atexit IS the slot-boot capture). Silent unless NS_NW_PIC registered it.
	if (nw_pic_on) {
		const char *pic_warn = OpenPICTakePendingWarning(&newworld_machine.openpic());
		if (pic_warn)
			fprintf(stderr, "[PIC] warning: %s\n", pic_warn);
		char pic_stats[512];
		if (OpenPICFormatStats(&newworld_machine.openpic(), pic_stats, sizeof(pic_stats)))
			fprintf(stderr, "[PIC] %s\n", pic_stats);
		if (OpenPICFormatFirstIACKs(&newworld_machine.openpic(), pic_stats, sizeof(pic_stats)))
			fprintf(stderr, "[PIC] first-iacks: %s\n", pic_stats);
		// 8KB: all 64 sources at ~110 chars/row is ~7KB (unit-test pinned).
		char pic_src[8192];           // #284: per-source state (see dev_openpic.h)
		if (OpenPICFormatSources(&newworld_machine.openpic(), pic_src, sizeof(pic_src)))
			fprintf(stderr, "[PIC] %s\n", pic_src);
		if (display_control_on)
			fprintf(stderr,
			        "[DISPLAY-IRQ] ticks=%llu latches=%llu assertions=%llu "
			        "deassertions=%llu mmio={reads=%llu writes=%llu invalid=%llu} "
			        "status=0x%08x mask=0x%08x enabled=%u\n",
			        (unsigned long long)newworld_machine.display().vbl_ticks,
			        (unsigned long long)newworld_machine.display().vbl_latches,
			        (unsigned long long)newworld_machine.display().irq_assertions,
			        (unsigned long long)newworld_machine.display().irq_deassertions,
			        (unsigned long long)newworld_machine.display().reads,
			        (unsigned long long)newworld_machine.display().writes,
			        (unsigned long long)newworld_machine.display().invalid_accesses,
			        (unsigned)newworld_machine.display().irq_status,
			        (unsigned)newworld_machine.display().irq_mask,
			        (unsigned)((newworld_machine.display().control &
			                    NS_DISPLAY_CONTROL_ENABLE) != 0));
		/* #290: THE RECORD THE BUILDER ACTUALLY BUILDS.
		 * MEASURED (NS_M18_DECODE_TRACE + NS_JIT_INTERP_RANGE, the mid-block-safe pair):
		 *     pc=00205aa8  r26=01183000  r3=68feff80   -> stw r3,0x10(r26)
		 *     pc=00205ae8  r25=01183000  r3=68feff40   -> stw r3,0x14(r25)
		 * The Trampoline builds NKHWInfo at 0x01183000 (claimed low memory -- the boot's
		 * OF `claim` calls return 0x01184000/0x01584000/0x01585000, the same region).
		 * EVERY probe we had pointed at this problem read 0x68ff4f00 instead, so every
		 * "the field is ZERO" claim was reading a record the builder never touches.
		 * NKHWInfo field map (powermac-rom Internal/InfoRecords.a:428):
		 *   +0x00 MacROM_Base   +0x04 DeviceTreeBase        +0x08 UniversalInfoTableBase
		 *   +0x0c ConfigInfoTableBase                       +0x10 VectorLookupTable
		 *   +0x14 VectorMaskTable                           +0x18 OpenPICBaseAddr
		 *   +0x1c/0x20/0x24 ISA 8259 (n/a)                  +0x28 PendingInts (2 words)
		 *   +0x30 ADB_Base      +0x34 SCSI_DMA_Base         +0x38 RTAS_PrivDataArea
		 * If +0x18 is populated here, the producer is COMPLETE and #284 is a PUBLICATION
		 * bug (the record never reaches the IRP the NanoKernel reads at IRP+0xf00), not a
		 * missing producer. Override the base with NS_M18_HWINFO_AT if it moves.
		 *
		 * ⚠ NEWWORLD-ONLY. Every address in this block is fixed HEAVY/NewWorld geometry
		 * (0x01183000, the 0x68ff4xxx forge IRP, the vector tables). None of it is mapped
		 * on an OldWorld boot, so reading it there faults -- and because this runs from an
		 * ATEXIT dump the process dies inside Quit(), which reads as "the emulator crashed
		 * on shutdown" rather than "a diagnostic read an address that does not exist here".
		 * MEASURED: `sheep boot --profile oracle-86-cfm-watch` died with SIGSEGV at
		 * 0x400068ff4f18. Skip the whole block unless the arena is actually mapped -- one
		 * gate, rather than a bounds check per read, because more reads can be added here
		 * and each one would be another latent crash. */
		if (!MachineProfileIsNewWorld()) {
			/* ISOLATION, not a bounds check per read (#481). Every diagnostic from here to
			 * the end of this function is NewWorld/HEAVY-specific: it reads fixed geometry
			 * (0x01183000, the 0x68ff4xxx forge IRP, the low-memory vector tables) that
			 * simply does not exist on another machine profile.
			 *
			 * Gating on the PROFILE rather than on whether an address happens to be mapped
			 * is the honest predicate: these probes are meaningless off NewWorld even when
			 * the address is readable, and an address-readability test would silently start
			 * running them again if RAM geometry changed. It also stops this being
			 * whack-a-mole -- an earlier fix guarded three reads individually and the very
			 * next boot faulted on a fourth ([PIC-IRP-FORGE]).
			 *
			 * MEASURED: on an OldWorld boot these reads faulted inside an ATEXIT dump, so
			 * the process died in Quit() and read as "the emulator crashed on shutdown". */
			fprintf(stderr, "[MMIO] NewWorld-only diagnostics skipped: machine profile is "
			        "not NewWorld (their fixed addresses do not exist here)\n");
			return;
		}
		uint32_t hwinfo_rec = 0x01183000u;
		{
			const char *e = getenv("NS_M18_HWINFO_AT");
			if (e && *e) hwinfo_rec = (uint32_t)strtoul(e, NULL, 0);
		}
		/* #2582: the record itself is read through 0x78 bytes below (fields, +0x70 tag,
		 * +0x76 id). Its default base is in guest RAM, but NS_M18_HWINFO_AT can point it
		 * anywhere, and a fault here would cost the run its exit RAM image. */
		if (!ns_diag_guest_readable(hwinfo_rec, 0x78))
			fprintf(stderr, "[HWINFO] record @0x%08x unreadable (no host mapping or device "
			        "window); [HWINFO]/[HWINFO-VEC]/[HWINFO-PUB]/[HWINFO-TAG] skipped, "
			        "UNMEASURED (#2582)\n", hwinfo_rec);
		else {
			const uint32_t rec = hwinfo_rec;
			static const char *fld[] = {
				"MacROM_Base", "DeviceTreeBase", "UniversalInfoTableBase",
				"ConfigInfoTableBase", "VectorLookupTable", "VectorMaskTable",
				"OpenPICBaseAddr", "ISAMaster8259", "ISASlave8259",
				"InterruptAck8259", "PendingInts.hi", "PendingInts.lo",
				"ADB_Base", "SCSI_DMA_Base", "RTAS_PrivDataArea"
			};
			fprintf(stderr, "[HWINFO] the record the Trampoline ACTUALLY built @0x%08x "
			        "(#290; we used to read 0x68ff4f00):\n", rec);
			int nonzero = 0;
			for (unsigned i = 0; i < sizeof(fld)/sizeof(fld[0]); i++) {
				uint32_t v = (uint32_t)ReadMacInt32(rec + i * 4);
				if (v) nonzero++;
				fprintf(stderr, "[HWINFO]   +0x%02x  %-22s = 0x%08x%s\n",
				        i * 4, fld[i], v,
				        (i * 4 == 0x18 && v) ? "   <== OpenPICBaseAddr IS POPULATED" : "");
			}
			/* #290: the guest's PIC init loop programs ONLY source 0 and never reads FRR,
			 * (⚠ RETRACTED: I attributed these writes to "the NK's PIC init loop walking the
			 * vector tables". That is UNPROVEN -- 0x68066240 is an arena-emulator PPC PC, which
			 * does NOT establish that the NanoKernel performed them, and the NK does not program
			 * IVPR/IDR/CTPR at all. External audit 2026-07-14.) Dump the tables anyway: NKHWInfo +0x10 = VectorLookupTable
			 * (short *), +0x14 = VectorMaskTable (long *) -- InfoRecords.a:428. If these
			 * are EMPTY, the loop has nothing to iterate and stops after source 0, which
			 * is exactly what we measure. The POINTERS are published; the CONTENTS may
			 * not be. */
			{
				/* #2582: +0x10/+0x14 are guest DATA, followed as pointers. T-8 (2026-10-20)
				 * read 0xaa715b4d here and faulted inside Quit(), losing the RAM image and
				 * every later exit summary. The printer refuses any pointer whose host page
				 * is not mapped (see ns_diag_guest_span.h for why a RAM bound is wrong). */
				const uint32_t vlt = (uint32_t)ReadMacInt32(rec + 0x10);
				const uint32_t vmt = (uint32_t)ReadMacInt32(rec + 0x14);
				/* #2588: 0x01183000 is where the Trampoline BUILT the record at boot; the NK
				 * reads its copy at IRP+0xf00, so nothing keeps the build page intact after
				 * boot. In #2565 T-8 (1 of 16 runs) the 60 bytes printed above were
				 * installer-ISO data (byte-identical to ISO offset 0x20488200); which writer put
				 * them there is not established (#2588). A record without its 'Hnfo' tag is
				 * not this structure, so its +0x10/+0x14 are not table pointers: say so and
				 * do not follow them. The tag is the same word [HWINFO-TAG] prints below. */
				const uint32_t tag = (uint32_t)ReadMacInt32(rec + 0x70);
				if (tag != 0x486e666fu)
					fprintf(stderr, "[HWINFO-VEC] record @0x%08x +0x70 = 0x%08x is not 'Hnfo' "
					        "(0x486e666f): not an NKHWInfo record at exit (reused memory?), so "
					        "+0x10/+0x14 are not followed; tables UNMEASURED (#2588)\n", rec, tag);
				else
					ns_diag_dump_hwinfo_vectors(stderr, vlt, vmt, ns_diag_guest_reader());
			}

			/* #290: the Trampoline's vector-table builder COPIES ITS SOURCE DATA from two
			 * guest LOW-MEMORY tables (disasm 0x00205aec+, args measured by DECODE_TRACE):
			 *     helper(dst=0x01587000, len=0x204, src=0x3cfc)   <- 0x204 bytes @ 0x3cfc
			 *     helper(dst=0x01589000, len=0x040, src=0x3f00)   <- 0x40  bytes @ 0x3f00
			 * If those source tables are EMPTY, the VectorLookupTable/VectorMaskTable it
			 * builds are empty too -- which is exactly what we measure ([HWINFO-VEC] 0/64,
			 * 0/32). (⚠ RETRACTED: "...and why the NK's PIC init loop programs source 0 and
			 * stops." The four IVPR[0] writes are NOT attributed to the NK, and the NK does not
			 * program PIC sources. External audit 2026-07-14.)
			 * NB 0x3f00 is the interrupt LEVEL table -- the same region one of OUR pokes
			 * writes (WriteMacInt8(0x3f00 + OPENPIC_HOST_VECTOR, 1)). Dump both. */
			{
				int nz1 = 0, nz2 = 0;
				for (int i = 0; i < 0x204; i++) if (ReadMacInt8(0x3cfcu + i)) nz1++;
				for (int i = 0; i < 0x40;  i++) if (ReadMacInt8(0x3f00u + i)) nz2++;
				fprintf(stderr, "[HWINFO-SRC] builder's SOURCE tables: "
				        "@0x3cfc (0x204 B) %d non-zero | @0x3f00 (0x40 B) %d non-zero => %s\n",
				        nz1, nz2, (nz1 || nz2) ? "have data" : "BOTH EMPTY (builder has nothing to copy)");
				fprintf(stderr, "[HWINFO-SRC] @0x3f00: ");
				for (int i = 0; i < 32; i++) fprintf(stderr, "%02x ", (unsigned)ReadMacInt8(0x3f00u + i));
				/* #290: THE TABLES LIVE IN LOW MEMORY. Disasm 0x00205a6c-0x00205ae8: the
				 * builder copies each table, then REPOINTS NKHWInfo at a logical alias:
				 *     0x3f80 <-> 0x68feff80   (VectorLookupTable)
				 *     0x3f40 <-> 0x68feff40   (VectorMaskTable)
				 *     0x3cfc <-> 0x68fefcfc
				 * -- all differing by exactly 0x68fec000. So 0x68fefxxx is the NK's LOGICAL
				 * VIEW of guest low memory, and every [HWINFO-VEC] dump so far read the VIEW.
				 * If low mem has data and the view is zero, the tables ARE built and our alias
				 * is broken -- a coherence bug of ours, not a producer gap. */
				{
					int lo_lk = 0, lo_mk = 0;
					for (int i = 0; i < 64; i++) if (ReadMacInt16(0x3f80u + i * 2)) lo_lk++;
					for (int i = 0; i < 16; i++) if (ReadMacInt32(0x3f40u + i * 4)) lo_mk++;
					fprintf(stderr, "[HWINFO-LOW] REAL tables in low memory: lookup @0x3f80 "
					        "%d/64 non-zero | mask @0x3f40 %d/16 non-zero\n", lo_lk, lo_mk);
					fprintf(stderr, "[HWINFO-LOW] @0x3f80: ");
					for (int i = 0; i < 16; i++)
						fprintf(stderr, "%04x ", (unsigned)ReadMacInt16(0x3f80u + i * 2));
					fprintf(stderr, "\n[HWINFO-LOW] @0x3f40: ");
					for (int i = 0; i < 8; i++)
						fprintf(stderr, "%08x ", (unsigned)ReadMacInt32(0x3f40u + i * 4));
					fprintf(stderr, "\n[HWINFO-LOW] => %s\n", (lo_lk || lo_mk)
					        ? "TABLES ARE BUILT in low mem -- the 0x68fefxxx alias is OURS to fix"
					        : "low mem ALSO empty -- the builder truly never filled them");
				}

				fprintf(stderr, "\n[HWINFO-SRC] @0x3cfc: ");
				for (int i = 0; i < 32; i++) fprintf(stderr, "%02x ", (unsigned)ReadMacInt8(0x3cfcu + i));
				fprintf(stderr, "\n");
			}

			fprintf(stderr, "[HWINFO] %d/%u fields non-zero => producer %s\n",
			        nonzero, (unsigned)(sizeof(fld)/sizeof(fld[0])),
			        nonzero ? "RAN AND PRODUCED" : "did not produce here (wrong base?)");

			/* #290 PUBLICATION CHECK: the guest built the record above. The NanoKernel
			 * reads NKHWInfo at IRP+0xf00 (fields +0x00..+0x38 -> irp+0xf00..0xf38).
			 * Compare the three candidate homes for the SAME record. Whichever the NK
			 * actually reads must carry the guest's values -- if it does not, the record
			 * was never PUBLISHED, and that (not a missing producer) is the bug. */
			const uint32_t forge_irp = 0x68FF4000u;
			const uint32_t live_irp  = SheepGetLiveIRPBase();
			fprintf(stderr, "[HWINFO-PUB] OpenPICBaseAddr (+0x18) as seen at each home:\n");
			/* Unguarded: same false-negative as the [HWINFO-TAG] note below. This line
			 * used to print "<not mapped>" for +0x18 in the very same boot where the
			 * [HWINFO] field loop above had just dumped that exact offset -- self-
			 * contradictory output that invites chasing a phantom mapping bug. */
			fprintf(stderr, "[HWINFO-PUB]   guest record 0x%08x+0x18 = 0x%08x   <- the PRODUCER's\n",
			        rec, (unsigned)ReadMacInt32(rec + 0x18));
			if (ns_guest_ram_readable(forge_irp + 0xf18, 4))
				fprintf(stderr, "[HWINFO-PUB]   forge IRP    0x%08x+0xf18 = 0x%08x\n",
				        forge_irp, (unsigned)ReadMacInt32(forge_irp + 0xf18));
			else
				fprintf(stderr, "[HWINFO-PUB]   forge IRP    0x%08x+0xf18 = <not mapped on "
				        "this machine profile>\n", forge_irp);
			if (live_irp && ns_guest_ram_readable(live_irp + 0xf18, 4))
				fprintf(stderr, "[HWINFO-PUB]   live  IRP    0x%08x+0xf18 = 0x%08x   <- what the NK READS\n",
				        live_irp, (unsigned)ReadMacInt32(live_irp + 0xf18));
			else if (live_irp)
				fprintf(stderr, "[HWINFO-PUB]   live  IRP    0x%08x+0xf18 = <not mapped>\n", live_irp);
			else
				fprintf(stderr, "[HWINFO-PUB]   live  IRP    = 0 (NK has not published one)\n");
			/* #290: is the GUEST's record the SAME KIND of record as our forge?
			 * Our forge (glue.cpp ~7842) seeds only +0x08 scratch, +0x70 'Hnfo' tag,
			 * +0x76 machine id -- everything else ZERO -- and publishes IT at
			 * [KDP+0xfd0] (= NKHWInfoPtr, InfoRecords.a:416). If the guest's record
			 * carries the same tag/id, then it is the SAME record and our forge is
			 * simply SHADOWING it: the fix is to publish the guest's pointer and
			 * delete the forge. If it does NOT, they are two different records and the
			 * forge may still be load-bearing for the 68k machine-detect. MEASURE. */
			/* Every read below must be ns_guest_ram_readable()-guarded, exactly like the
			 * three [HWINFO-PUB] lines above. The forge IRP page (0x68FF4000) exists only
			 * on the HEAVY machine profile, so on a LIGHT/default boot these dereference
			 * unmapped guest memory and take a SIGSEGV that kills the whole run before any
			 * atexit dump -- while the line immediately above has already PRINTED "<not
			 * mapped on this machine profile>" for the very same page. A diagnostic must
			 * never be able to crash the boot it is diagnosing. */
			/* NOT guarded, deliberately: `rec` is the guest's own record and is read
			 * unguarded (and successfully) by the [HWINFO] field loop and [HWINFO-VEC]
			 * above. ns_guest_ram_readable() only accepts addr >= RAMBase, so it returns
			 * a FALSE NEGATIVE for a low guest address like 0x01183000 -- guarding here
			 * printed "<not mapped>" in the same boot where the loop above had just
			 * dumped all 15 fields from that address. Only the HEAVY-only forge/live IRP
			 * page below genuinely needs the guard. */
			fprintf(stderr, "[HWINFO-TAG] guest record +0x70 = 0x%08x ('Hnfo' = 0x486e666f), "
			        "+0x76 = 0x%04x (machine id, forge uses 0x3035), +0x08 = 0x%08x\n",
			        (unsigned)ReadMacInt32(rec + 0x70),
			        (unsigned)ReadMacInt16(rec + 0x76),
			        (unsigned)ReadMacInt32(rec + 0x08));
			if (ns_guest_ram_readable(forge_irp + 0xf00 + 0x70, 4))
				fprintf(stderr, "[HWINFO-TAG] forge record +0x70 = 0x%08x, +0x76 = 0x%04x\n",
				        (unsigned)ReadMacInt32(forge_irp + 0xf00 + 0x70),
				        (unsigned)ReadMacInt16(forge_irp + 0xf00 + 0x76));
			else
				fprintf(stderr, "[HWINFO-TAG] forge record 0x%08x+0xf70 = <not mapped on "
				        "this machine profile>\n", forge_irp);
			{
				/* Guest `rec` unguarded for the same reason as above; only the forge/live
				 * IRP pages can be genuinely absent on this profile. */
				const bool f_ok = ns_guest_ram_readable(forge_irp + 0xf14, 4);
				const bool l_ok = live_irp && ns_guest_ram_readable(live_irp + 0xf14, 4);
				fprintf(stderr, "[HWINFO-PUB]   VectorMaskTable (+0x14): guest=0x%08x",
				        (unsigned)ReadMacInt32(rec + 0x14));
				fprintf(stderr, " forge=");
				if (f_ok) fprintf(stderr, "0x%08x", (unsigned)ReadMacInt32(forge_irp + 0xf14));
				else      fprintf(stderr, "<unmapped>");
				fprintf(stderr, " live=");
				if (l_ok) fprintf(stderr, "0x%08x\n", (unsigned)ReadMacInt32(live_irp + 0xf14));
				else      fprintf(stderr, "%s\n", live_irp ? "<unmapped>" : "0");
			}
		}

		/* #284: WHO TOLD THE NANOKERNEL WHERE THE PIC IS?
		 * Per the RE'd NK (powermac-rom Internal/InfoRecords.a:428, and
		 * NKPrimaryIntHandlers.s:857 NewWorldPIH -> `lwz r22,0x0f18(r20)`), the NK
		 * reads the OpenPIC base from OpenPICBaseAddr = IRP+0xf18, and the EOI gate
		 * from IRP+0xf88. It is HANDED both -- the PIH only SERVICES the PIC, it never
		 * initializes it. So if these cells are wrong/zero the NK will IACK and EOI a
		 * PIC that is not ours, which is exactly the observed 1 iack / 0 eois.
		 * The real producer is the Trampoline (it builds the InfoRecord from the OF
		 * device tree). Our host also stages them -- but ONLY under nw_host_irq_on
		 * (:4291), so a clean NS_NW_HOST_IRQ=0 boot leaves them unstaged. Print them
		 * so the producer question is a MEASUREMENT, not an argument. */
		/* #284 FALSIFIER: is "[PIC] reads=0 writes=0" a FALSE ZERO?
		 * The guest asks OF to map the OpenPIC NON-IDENTITY at virt 0x00010000
		 * ([S2B-MMU-MAP] map virt=0x00010000 -> phys=0xf3040000). Our MMIO dispatch is
		 * a SIGSEGV trap on the DIRECT guest address (sheepshaver_glue.cpp:6743, hull
		 * ~0xF3xxxxxx), so under DIRECT_ADDRESSING an access to virt 0x10000 hits
		 * MAPPED RAM: it never faults, never reaches the MMIO bus, and the write lands
		 * silently in RAM. If so, the guest HAS been programming its PIC all along and
		 * we have been throwing the writes away -- an MMU/MMIO ROUTING bug, ours.
		 * Read the RAM cells the guest's PIC registers would occupy through that
		 * mapping. Non-zero here = the guest programmed the PIC and we dropped it. */
		{
			const uint32_t VBASE = 0x00010000;                  /* the guest's mapping */
			const uint32_t ivpr19 = VBASE + 0x10000 + (0x19u << 5);   /* IVPR src 0x19 */
			const uint32_t idr19  = ivpr19 + 0x10;                    /* IDR  src 0x19 */
			const uint32_t ctpr   = VBASE + 0x20080;                  /* CTPR          */
			uint32_t a = ReadMacInt32(ivpr19), b = ReadMacInt32(idr19), c = ReadMacInt32(ctpr);
			uint32_t nz = 0;
			for (uint32_t off = 0; off < 0x30000; off += 4)
				if (ReadMacInt32(VBASE + off)) nz++;
			fprintf(stderr, "[PIC-VMAP] guest PIC window @virt 0x%08x: IVPR[0x19]=0x%08x "
			        "IDR[0x19]=0x%08x CTPR=0x%08x  nonzero_words=%u/%u  => %s\n",
			        VBASE, a, b, c, nz, 0x30000u / 4,
			        (a || c) ? "GUEST PROGRAMMED THE PIC INTO RAM (false zero CONFIRMED)"
			                 : "no PIC config in RAM (false-zero NOT confirmed)");
		}

		/* #284: the FORGE IRP (0x68FF4000) is where the Trampoline builds the
		 * InfoRecord before NK cold-init relocates it. Read its OpenPICBaseAddr
		 * (+0xf18) and EOI-gate (+0xf88) as VALUES -- a live [WATCH] write-watch on
		 * this window is BLIND (it reported 0 even on cells the QEMU rig documents as
		 * must-be-set, i.e. the ring recorder cannot see writes in the arena view).
		 * Non-zero here = SOMETHING produced the PIC base; zero = nobody did. */
		{
			const uint32_t FORGE_IRP = 0x68FF4000u;
			/* This page exists only on the HEAVY machine profile; unguarded it takes a
			 * SIGSEGV that kills a LIGHT/default boot outright. */
			if (ns_guest_ram_readable(FORGE_IRP + 0xf18, 4))
				fprintf(stderr, "[PIC-IRP-FORGE] 0x%08x: [+0xf18] PIC base=0x%08x  "
				        "[+0xf88] EOI-gate=0x%04x  [+0xf14] src-table=0x%08x\n",
				        FORGE_IRP, (unsigned)ReadMacInt32(FORGE_IRP + 0xf18),
				        (unsigned)ReadMacInt16(FORGE_IRP + 0xf88),
				        (unsigned)ReadMacInt32(FORGE_IRP + 0xf14));
			else
				fprintf(stderr, "[PIC-IRP-FORGE] 0x%08x = <not mapped on this machine "
				        "profile>\n", FORGE_IRP);
		}

		{
			uint32_t irp = SheepGetLiveIRPBase();
			/* Non-zero is not mapped: on a LIGHT profile this resolves to the forge base. */
			if (irp && ns_guest_ram_readable(irp + 0xf18, 4))
				fprintf(stderr, "[PIC-IRP] live IRP=0x%08x  [+0xf18] PIC base=0x%08x  "
				        "[+0xf88] EOI-gate vector=0x%04x  (ours would be 0xF3040000)\n",
				        irp, (unsigned)ReadMacInt32(irp + 0xf18),
				        (unsigned)ReadMacInt16(irp + 0xf88));
			else if (irp)
				fprintf(stderr, "[PIC-IRP] live IRP=0x%08x = <not mapped on this machine "
				        "profile>\n", irp);
			else
				fprintf(stderr, "[PIC-IRP] live IRP = 0 (NK cold-init has not published it)\n");
		}
	}
	/*
	 * BAR2 is deliberately independent of OpenPIC: the census cannot raise an
	 * interrupt. Keep its detailed evidence outside nw_pic_on so a valid ATI
	 * A/B with NS_NW_PIC=0 cannot silently lose the offsets and first accesses.
	 */
	if (newworld_machine.ati_enabled()) {
		/* The aggregate line carries optional rings and may exceed its fixed
		 * diagnostic buffer. Keep the harness's PM4 liveness/conservation fields
		 * on a bounded line so added evidence cannot manufacture MISSING results. */
		char ati_pm4_census[768];
		if (AtiRage128ProbeFormatPM4Census(
		        &newworld_machine.ati_rage128_probe(), ati_pm4_census,
		        sizeof(ati_pm4_census)))
			fprintf(stderr, "[ATI-PM4] %s\n", ati_pm4_census);
		else
			fprintf(stderr,
			        "[ATI-PM4] FORMAT-FAILED capacity=%zu evidence-not-emitted=1\n",
			        sizeof(ati_pm4_census));
		/* #2509: printed only when armed. An armed run without this line is
		 * UNMEASURED, never a zero, so a format failure says so explicitly. */
		if (newworld_machine.ati_rage128_probe().pm4_overrun_map_enabled) {
			static char ati_pm4_overrun[4096];
			if (AtiRage128ProbeFormatPM4OverrunMap(
			        &newworld_machine.ati_rage128_probe(), ati_pm4_overrun,
			        sizeof(ati_pm4_overrun)))
				fprintf(stderr, "[ATI-PM4-OVERRUN] %s live_gap2=retired\n",
				        ati_pm4_overrun);
			else
				fprintf(stderr,
				        "[ATI-PM4-OVERRUN] FORMAT-FAILED capacity=%zu "
				        "evidence-not-emitted=1\n",
				        sizeof(ati_pm4_overrun));
		}
		/* #2660: 2D reject ledger. Always printed while BAR2 is modelled;
		 * total=0 with paint/copy acc>0 is a measured zero, not a blind lane. */
		static char ati_2d_rejects[8192];
		if (AtiRage128ProbeFormat2DRejects(&newworld_machine.ati_rage128_probe(),
		        ati_2d_rejects, sizeof(ati_2d_rejects)))
			fprintf(stderr, "[ATI-2D-REJECTS] %s\n", ati_2d_rejects);
		else
			fprintf(stderr, "[ATI-2D-REJECTS] FORMAT-FAILED capacity=%zu\n",
			        sizeof(ati_2d_rejects));
		char ati_stats[16384];
		if (AtiRage128ProbeFormatStats(
		        &newworld_machine.ati_rage128_probe(), ati_stats, sizeof(ati_stats)))
			fprintf(stderr, "[ATI-BAR2] %s\n", ati_stats);
		else
			fprintf(stderr,
			        "[ATI-BAR2] FORMAT-FAILED capacity=%zu evidence-not-emitted=1\n",
			        sizeof(ati_stats));
		/* Complete 42/138 packet bytes cannot safely share the 16-KiB aggregate.
		 * A dedicated fixed-cap line stays all-or-nothing, preventing truncated raw
		 * evidence from being mistaken for a complete HOSTDATA grammar. */
		static char lower_hostdata_stats[
		    ATI_RAGE128_LOWER_HOSTDATA_FORMAT_CAP];
		if (AtiRage128ProbeFormatLowerHostdata(
		        &newworld_machine.ati_rage128_probe(), lower_hostdata_stats,
		        sizeof(lower_hostdata_stats)))
			fprintf(stderr, "[ATI-LOWER94] %s\n", lower_hostdata_stats);
		/* Rage128 and R100 use different 0x91 grammars. Keep the generic Rage128
		 * decision evidence separate so R100 traffic cannot evict the reject that
		 * explains a Rage128 Finder close. */
		static char rage128_paint_stats[
		    ATI_RAGE128_PM4_PAINT_DECISION_FORMAT_CAP];
		if (AtiRage128ProbeFormatPM4PaintDecisionTimeline(
		        &newworld_machine.ati_rage128_probe(), rage128_paint_stats,
		        sizeof(rage128_paint_stats)))
			fprintf(stderr, "[RAGE128-PAINT-DECISIONS] %s\n",
			        rage128_paint_stats);
		char r100_fence_stats[32768];
		if (AtiRage128ProbeFormatR100FenceTimeline(
		        &newworld_machine.ati_rage128_probe(), r100_fence_stats,
		        sizeof(r100_fence_stats)))
			fprintf(stderr, "[R100-FENCE-TIMELINE] %s\n", r100_fence_stats);
		/* This separate line cannot be displaced by the 16-KiB aggregate stats
		 * payload; it is intentionally controlled by the same explicit timeline
		 * flag because both instruments answer one chronology question. */
		/* Static storage avoids placing the complete three-ring ledger on the
		 * teardown stack. The formatter rejects smaller buffers rather than
		 * returning a plausible-looking truncated chronology. */
		static char r100_decision_stats[ATI_R100_DECISION_TIMELINE_FORMAT_CAP];
		if (AtiRage128ProbeFormatR100DecisionTimeline(
		        &newworld_machine.ati_rage128_probe(), r100_decision_stats,
		        sizeof(r100_decision_stats)))
			fprintf(stderr, "[R100-DECISIONS] %s\n", r100_decision_stats);
		else
			fprintf(stderr,
			        "[R100-DECISIONS] FORMAT-FAILED capacity=%u evidence-not-emitted=1\n",
			        ATI_R100_DECISION_TIMELINE_FORMAT_CAP);
		/* Size-20 restore candidates need their own capacity: cursor traffic must
		 * not turn a fired close-repaint observer into an apparently empty one. */
		static char r100_size20_stats[ATI_R100_SIZE20_TIMELINE_FORMAT_CAP];
		if (AtiRage128ProbeFormatR100Size20Timeline(
		        &newworld_machine.ati_rage128_probe(), r100_size20_stats,
		        sizeof(r100_size20_stats)))
			fprintf(stderr, "[R100-SIZE20] %s\n", r100_size20_stats);
		else
			fprintf(stderr,
			        "[R100-SIZE20] FORMAT-FAILED capacity=%u evidence-not-emitted=1\n",
			        ATI_R100_SIZE20_TIMELINE_FORMAT_CAP);
	}
	// #194 S1: dev_ata warning latch + telemetry (silent unless NS_M18_DEV_ATA
	// registered it; gated-off boots byte-identical). Same drain idiom as the VIA/PIC.
	if (ata_on) {
		const char *ata_warn = AtaTakePendingWarning(&newworld_machine.ata());
		if (ata_warn)
			fprintf(stderr, "[ATA] warning: %s\n", ata_warn);
		// Keep the complete command ledger in one line. A truncated teardown record
		// can turn a real MEDIA EJECT into an apparent zero and invalidate the only
		// post-shutdown proof available to packaged acceptance.
		char ata_stats[2048];   // ~930 B with 10-digit I/O counters (2026-10-24, #2524 pm_* fields); a short buffer truncates the tail fields
		if (AtaFormatStats(&newworld_machine.ata(), ata_stats, sizeof(ata_stats)))
			fprintf(stderr, "[ATA] %s\n", ata_stats);
		// #464 disposition: the integrated shared-taskfile topology keeps its
		// packet device inside AtaDevice.  The standalone dev_atapi summary below
		// cannot see it, which previously turned "no [ATAPI] line" into an
		// ambiguous absence.  Report the real embedded device counters whenever
		// it is present; this is read-only teardown telemetry.
		if (newworld_machine.ata().atapi_present) {
			const char *atapi_warn = AtapiTakePendingWarning(&newworld_machine.ata().atapi);
			if (atapi_warn)
				fprintf(stderr, "[ATAPI-SHARED] warning: %s\n", atapi_warn);
			char atapi_stats[768];   // #2524: room for the appended error counters
			if (AtapiFormatStats(&newworld_machine.ata().atapi, atapi_stats, sizeof(atapi_stats)))
				fprintf(stderr, "[ATAPI-SHARED] %s\n", atapi_stats);
		}
		ns_m18_disk_dump_boot_vcb_acceptance();
		const char *dbdma_warn = DbdmaTakePendingWarning(&newworld_machine.ata_dbdma());
		if (dbdma_warn)
			fprintf(stderr, "[ATA-DBDMA] warning: %s\n", dbdma_warn);
		char dbdma_stats[384];   // #2524: room for the descriptor-engine counters
		if (DbdmaFormatStats(&newworld_machine.ata_dbdma(), dbdma_stats, sizeof(dbdma_stats)))
			fprintf(stderr, "[ATA-DBDMA] %s\n", dbdma_stats);
	}
	if (awacs_on) {
		const char *awacs_warn = DevAwacsTakePendingWarning(&newworld_machine.awacs());
		if (awacs_warn)
			fprintf(stderr, "[AWACS] warning: %s\n", awacs_warn);
		char awacs_stats[384];
		if (DevAwacsFormatStats(&newworld_machine.awacs(), awacs_stats, sizeof(awacs_stats)))
			fprintf(stderr, "%s\n", awacs_stats);
		char tx_stats[384];
		const char *tx_warn = DbdmaTakePendingWarning(&newworld_machine.awacs_tx_dbdma());
		if (tx_warn)
			fprintf(stderr, "[AWACS-TX-DBDMA] warning: %s\n", tx_warn);
		if (DbdmaFormatStats(&newworld_machine.awacs_tx_dbdma(), tx_stats, sizeof(tx_stats)))
			fprintf(stderr, "[AWACS-TX-DBDMA] %s\n", tx_stats);
		char rx_stats[384];
		const char *rx_warn = DbdmaTakePendingWarning(&newworld_machine.awacs_rx_dbdma());
		if (rx_warn)
			fprintf(stderr, "[AWACS-RX-DBDMA] warning: %s\n", rx_warn);
		if (DbdmaFormatStats(&newworld_machine.awacs_rx_dbdma(), rx_stats, sizeof(rx_stats)))
			fprintf(stderr, "[AWACS-RX-DBDMA] %s\n", rx_stats);
	}
	// #367: dev_atapi warning latch + telemetry (silent unless NS_M18_DEV_ATAPI
	// registered it; gated-off boots byte-identical). Same drain idiom as dev_ata.
	if (atapi_on) {
		const char *atapi_warn = AtapiTakePendingWarning(&newworld_machine.atapi());
		if (atapi_warn)
			fprintf(stderr, "[ATAPI] warning: %s\n", atapi_warn);
		char atapi_stats[768];   // #2524: room for the appended error counters
		if (AtapiFormatStats(&newworld_machine.atapi(), atapi_stats, sizeof(atapi_stats)))
			fprintf(stderr, "[ATAPI] %s\n", atapi_stats);
	}
	/* Storage host resources have one owner and one idempotent stop boundary.
	 * Keeping close out of the per-device telemetry branches prevents an ATA-only
	 * or ATAPI-only gate combination from retaining (or double-closing) media. */
	newworld_machine.StopStorage();
	// M7 Task A: host-irq latch telemetry (edges vs consumed = the
	// exactly-once-per-assert-edge acceptance evidence). Formatter returns 0
	// unless NS_NW_HOST_IRQ armed the source — gated-off boots byte-identical.
	{
		char hirq_stats[160];
		if (SheepExcHostIrqFormatStats(hirq_stats, sizeof(hirq_stats)))
			fprintf(stderr, "[EXC] host-irq: %s\n", hirq_stats);
	}
}


/* (ADBTailWitness and g_adb_tail are defined above cuda_adb_adapter so the
 * exit summary can print them.) */

static bool adb_tail_trace_enabled(void)
{
	static int on = -1;
	if (on < 0) {
		const char *e = getenv("NS_ADB_KEY_TRACE");
		on = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return on != 0;
}

static void adb_tail_event(const char *what, uint64 pkt, bool kbd, uint8 code,
                           unsigned seq, const char *extra)
{
	if (!adb_tail_trace_enabled() || g_adb_tail.lines >= 64)
		return;
	g_adb_tail.lines++;
	if (kbd)
		fprintf(stderr, "[ADB-TAIL] event=%s pkt=%llu dev=kbd code=%02x edge=%s "
		        "key_seq=%u%s\n", what, (unsigned long long)pkt,
		        (unsigned)(code & 0x7f), (code & 0x80) ? "up" : "down", seq, extra);
	else
		fprintf(stderr, "[ADB-TAIL] event=%s pkt=%llu dev=mouse%s\n", what,
		        (unsigned long long)pkt, extra);
	fflush(stderr);
}

/* Before the arm: classify the previous post from G+0x34. Returns true when that
 * post is still armed (outstanding), i.e. a post this tick would be before-retire. */
static bool adb_tail_pre_arm(void)
{
	if (!g_adb_tail.outstanding)
		return false;
	const uint32 globals = ReadMacInt32(0x0de0);
	if (globals < guest_min_valid_addr(RAMBase) || globals > RAMBase + RAMSize - 0x40)
		return false;
	const uint32 anchor = ReadMacInt32(globals + 0x30);
	const uint32 current = ReadMacInt32(globals + 0x34);
	if (anchor != 0 && current == anchor) {
		g_adb_tail.arm_retired++;
		g_adb_tail.outstanding = false;
		adb_retire_gate_note_retired(adb_retire_gate());
		// The same actual bound-active predicate that owns CudaSRRead's
		// edge-latched receive selects the marker byte. Only this existing
		// one-byte observation moves; anchor retirement/admission is unchanged.
		const bool active_rx = newworld_machine.cuda().sr_schedule && !newworld_machine.cuda().sr_timer_passive;
		const uint32 marker_offset = active_rx ? 0x1b : 0x1a;
		const uint8 b2 = ReadMacInt8(globals + marker_offset);
		if (b2 != 0x02) {
			g_adb_tail.retired_without_dispatch++;
			char extra[48];
			snprintf(extra, sizeof extra, " marker=G+%02x value=%02x", (unsigned)marker_offset, (unsigned)b2);
			adb_tail_event("retired-without-dispatch", g_adb_tail.out_pkt,
			               g_adb_tail.out_kbd, g_adb_tail.out_code,
			               g_adb_tail.out_seq, extra);
		}
		return false;
	}
	if (current == globals + 0x18) {
		g_adb_tail.arm_outstanding++;
		return true;
	}
	return false;   // a foreign native request is in flight; the arm will refuse
}

/* After the poll: if the device posted, record it and attribute the window. */
static void adb_tail_post(uint64 pkts_before, uint64 in_tail_before,
                          uint64 kbd_before, bool was_outstanding)
{
	if (newworld_machine.cuda().autopoll_pkts == pkts_before)
		return;
	g_adb_tail.checked++;
	uint64 kbd_ordinal = 0;
	uint8 code = 0;
	unsigned seq = 0;
	const bool kbd = ADBHardwareKeyLastDelivery(&kbd_ordinal, &code, &seq) &&
	                 kbd_ordinal != kbd_before;
	const bool in_tail = newworld_machine.cuda().apoll_dequeue_in_tail != in_tail_before;
	if (in_tail)
		g_adb_tail.in_tail_posts++;
	if (was_outstanding)
		g_adb_tail.dequeue_before_retire++;
	if (in_tail || was_outstanding) {
		char extra[96];
		snprintf(extra, sizeof extra, " in_tail=%d before_retire=%d prev_pkt=%llu",
		         in_tail ? 1 : 0, was_outstanding ? 1 : 0,
		         (unsigned long long)g_adb_tail.out_pkt);
		adb_tail_event("post", newworld_machine.cuda().autopoll_pkts, kbd, code, seq, extra);
	}
	g_adb_tail.outstanding = true;
	adb_retire_gate_note_post(adb_retire_gate());
	g_adb_tail.out_pkt = newworld_machine.cuda().autopoll_pkts;
	g_adb_tail.out_kbd = kbd;
	g_adb_tail.out_code = kbd ? code : 0;
	g_adb_tail.out_seq = kbd ? seq : 0;
}

// #421/MACHINE-LAYER-PLAN 2h: service the NewWorld ADB bridge. Split into a
// STATE-SYNC half and a POLL half because they belong on different clocks:
//
//   do_sync -- our own bookkeeping (has the classic ADB HLE finished enumerating,
//              and at which addresses). Driven by the 60Hz tick; nothing about it
//              is a hardware cadence.
//   do_poll -- the Cuda autopoll itself, which on real hardware runs off Cuda's
//              own ~11ms timer, NOT the VBL. Driven by the sub-tick deadline in
//              tick_func at CudaAutopollRateUS().
//
// Both halves stay on the TICK THREAD deliberately. The poll path calls
// cuda_hle_native_request_arm(), which writes guest memory every poll
// (WriteMacInt32 at globals+0x34/+0x28), so moving it to the event-scheduler pump
// would introduce a new class of cross-thread guest-memory mutation into the
// interrupt/Cuda complex (see MACHINE-LAYER-PLAN 2g's context table, which tracks
// only device state). Decoupling the CADENCE without changing the THREAD is the
// whole point of the split.
void nw_adb_bridge_service(bool do_sync, bool do_poll, bool restoring)
{
	uint8_t keyboard_addr = 0, mouse_addr = 0;
	const bool bridge_ready =
	    MachineProfileIsNewWorld() &&
	    nw_adb_hle_bridge_enabled() &&
	    ADBGetHardwareInputBridge(&keyboard_addr, &mouse_addr);
	const bool bridge_changed =
	    !bridge_known || bridge_ready != bridge_was_ready ||
	    keyboard_addr != bridge_keyboard_addr ||
	    mouse_addr != bridge_mouse_addr;

	// CudaReset + ADBStubReset already represent initial power-on state;
	// do not count/log an artificial disabled sync on the first tick.
	const bool sync = do_sync && bridge_changed && (bridge_known || bridge_ready);
	if (sync) {
		/* RawMouse is y@0x82c, x@0x82e. Read the pair through the
		 * dual-page-aware accessor: on HEAVY the DR owns the EMU low-memory
		 * view, while plain ReadMacInt32 can observe a stale twin. */
		const uint32_t raw_mouse = ns_m18_bootstate_read32(0x082cu);
		const int cursor_y = raw_mouse == 0xffffffffu
		    ? 0 : (int)(int16_t)(raw_mouse >> 16);
		const int cursor_x = raw_mouse == 0xffffffffu
		    ? 0 : (int)(int16_t)(raw_mouse & 0xffffu);
		ADBSetHardwareInputModeAtPosition(bridge_ready, cursor_x, cursor_y);
		if (bridge_ready)
			fprintf(stderr, "[ADB-BRIDGE] absolute origin guest=(%d,%d) source=RawMouse\n",
			        cursor_x, cursor_y);
	}

	CudaADBBridgeTick tick = {
		// Restored Cuda/PMU already has the mask and poll position.
		// Replaying a device sync would reset the poll index.
		&newworld_machine.cuda(), &newworld_machine.adb(), keyboard_addr, mouse_addr, sync && !restoring, bridge_ready,
		do_poll && bridge_ready
	};
	// #2565 witness: snapshot before the arm/poll.
	const bool tail_was_outstanding = !newworld_machine.use_pmu() && tick.poll && adb_tail_pre_arm();
	const uint64 tail_pkts_before = newworld_machine.use_pmu()
	    ? newworld_machine.pmu().autopoll_pkts : newworld_machine.cuda().autopoll_pkts;
	const uint64 tail_in_tail_before = newworld_machine.cuda().apoll_dequeue_in_tail;
	uint64 tail_kbd_before = 0;
	ADBHardwareKeyLastDelivery(&tail_kbd_before, NULL, NULL);
	if (tick.poll && !newworld_machine.use_pmu() &&
	    !cuda_hle_native_request_arm(keyboard_addr, mouse_addr))
		tick.poll = false;
	// #2565 fix: while the previous report's request is still armed (the guest has
	// not retired it), ask the device to withhold this poll rather than dequeue the
	// next edge into the ROM's post-transaction tail. The full WHY, the bound and
	// what this does not establish are in adb_retire_gate.h. A RELEASE is the
	// bounded escape: it posts anyway (the pre-gate behaviour) and says so loudly
	// once, so a retirement this bridge can never observe slows input visibly
	// instead of stopping it silently.
	if (tick.poll && !newworld_machine.use_pmu()) {
		ADBRetireGate *gate = adb_retire_gate();
		const int decision = adb_retire_gate_decide(gate, tail_was_outstanding);
		tick.retire_hold = decision == ADB_RETIRE_GATE_HOLD;
		if (decision == ADB_RETIRE_GATE_RELEASE && gate->timeouts == 1) {
			fprintf(stderr, "[ADB-BRIDGE] retire-timeout: previous ADB report pkt=%llu "
			        "still unretired (G+0x34 still our request) after %u idle polls; "
			        "posting the next report anyway, which can lose it (#2565 L2/L3). "
			        "Further timeouts are counted on [ADB-TAIL] summary retire_timeouts= "
			        "only.\n", (unsigned long long)g_adb_tail.out_pkt, gate->bound);
			fflush(stderr);
		}
	}
	if (tick.sync || tick.poll)
		MMIOBusWithRegion(newworld_machine.via().base, cuda_autopoll60_via_locked, &tick);
	if (tick.poll && !newworld_machine.use_pmu()) {
		adb_retire_gate_after(adb_retire_gate(), tick.retire_deferred,
		                      tick.retire_deferred && ADBHardwareKeyPending() > 0);
		adb_tail_post(tail_pkts_before, tail_in_tail_before, tail_kbd_before,
		              tail_was_outstanding);
	}

	if (sync) {
		fprintf(stderr,
		        "[ADB-BRIDGE] HLE input %s: keyboard@%u mouse@%u "
		        "mask=%04x (device-state %s; no guest command/packet)\n",
		        bridge_ready ? "enabled" : "disabled",
		        (unsigned)keyboard_addr, (unsigned)mouse_addr,
		        bridge_ready
		            ? (unsigned)((1u << keyboard_addr) |
		                         (1u << mouse_addr))
		            : 0xffffu, restoring ? "restore" : "sync");
	}
	if (do_sync) {
		bridge_known = true;
		bridge_was_ready = bridge_ready;
		bridge_keyboard_addr = keyboard_addr;
		bridge_mouse_addr = mouse_addr;
	}
}


// Effective ADB autopoll period in microseconds, or 0 to disable polling.
//
// The DEVICE's rate is authoritative: real Cuda autopolls off its own timer at
// CudaDevice::autopoll_rate (11ms default) rather than at the VBL, so the poll
// cadence is read from the device model, not from a host constant.
// NS_ADB_POLL_HZ remains a diagnostic OVERRIDE that can only slow it down or
// switch it off -- it is clamped to the device rate, so it can never be used to
// overclock the bus (R4/#124). See MACHINE-LAYER-PLAN 2h.
uint32 nw_adb_autopoll_period_us(void)
{
	static uint32 cached = 0xffffffffu;
	if (cached != 0xffffffffu)
		return cached;
	const uint32 dev_us = (uint32)newworld_machine.cuda().autopoll_rate * 1000u;   // device rate
	uint32 period = dev_us ? dev_us : 16625u;
	// Resolution order: NS_ADB_POLL_HZ (diagnostic) overrides the `adbpollhz` pref,
	// which overrides the device rate. `adbpollhz` 0 means "use the device rate",
	// which is the default and the authentic cadence.
	const char *e = getenv("NS_ADB_POLL_HZ");
	long want_hz = 0;
	const char *src = "device model";
	if (e && *e) {
		want_hz = strtol(e, NULL, 0);
		src = "NS_ADB_POLL_HZ";
	} else {
		want_hz = (long)PrefsFindInt32("adbpollhz");
		if (want_hz != 0)
			src = "adbpollhz pref";
	}
	if (want_hz != 0) {
		if (want_hz < 0) {
			period = 0;                       // polling disabled
		} else {
			const uint32 want_us = (uint32)(1000000L / want_hz);
			// Slower ONLY. Requesting faster than the device is silently clamped:
			// outrunning the device model would overclock the emulated bus (R4/#124).
			period = want_us > period ? want_us : period;
		}
	}
	if (want_hz == 0 && e && *e)
		period = 0;                           // explicit NS_ADB_POLL_HZ=0 disables
	if (period == 0)
		fprintf(stderr, "[ADB-POLL] polling DISABLED (%s) -- DIAGNOSTIC\n", src);
	else
		fprintf(stderr, "[ADB-POLL] autopoll period %uus (%.1fHz) from the %s "
		        "(device autopoll_rate=%ums)%s\n", period, 1000000.0 / (double)period,
		        src, (unsigned)newworld_machine.cuda().autopoll_rate,
		        (period != dev_us) ? " -- slower than the device, degrades input" : "");
	cached = period;
	return cached;
}

/* ---- #1999/#2000 NS_VIRT_EVENTS=cpu: producer side and write witness ------------------------
 * Contract, what stays asynchronous, and the overflow rule: include/ns_virt_events.h.  Pieces
 * here: the owner identity, the push helper every host producer calls, and the in-band
 * WRITE WITNESS.  The consumer (ns_virt_events_cpu_poll), the scheduler service and the
 * receipts sit beside SetInterruptFlag and the pump below. */

void ns_newworld_bringup_bus(bool display_device_on,
                             bool ati_apertures_on,
                             bool ati_agp_topology_on,
                             bool display_control_on)
{
	// Machine Layer M1: MMIO bus + device models (MACHINE-LAYER-PLAN.md §2b; CORE99 §1).
	// Active on the newworld profile or the named third config NS_MMIO_BUS=1.
	if (MachineUsesMMIOBus()) {
		// Resolve the strict-fence knob ONCE here (getenv is not safe on the Mach
		// handler thread where the stub handlers can run; §2g).
		{
			const char *strict_env = getenv("NS_MMIO_STRICT");
			mmio_strict = (strict_env && strcmp(strict_env, "1") == 0);
		}
		// Claim the MacIO container so no later mapping can land there. The region
		// stays PROT_NONE forever: every access must Mach-fault into the bus.
		void *want = (void *)(uintptr_t)(NATMEM_OFFSET + 0xF3000000ull);
		void *got = mmap(want, 0x80000, PROT_NONE,
		                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		if (got != want) {
			fprintf(stderr, "[MMIO] FATAL: cannot reserve MacIO container at %p (got %p)\n",
			        want, got);
			QuitEmulator();
		}

		// Wave-2 W2-3: NS_NW_PIC gate (default OFF; flip-LAST per the plan —
		// the flip is held pending acceptance, stop-rule 3).
		{
			const char *pic_env = getenv("NS_NW_PIC");
			/* A display that advertises INTA without its interrupt controller
			 * would be internally contradictory, so #336 implies the PIC. */
			nw_pic_on = display_device_on ||
			            (pic_env && pic_env[0] && pic_env[0] != '0');
			// #137/#138 vwin sync gate (default OFF; only meaningful with the PIC on).
			const char *vwin_env = getenv("NS_M18_PIC_VWIN");
			nw_pic_vwin_on = nw_pic_on && vwin_env && vwin_env[0] && vwin_env[0] != '0';
			if (nw_pic_vwin_on)
				fprintf(stderr, "[PIC-VWIN] enabled: replaying guest virt-0x10000 OpenPIC "
				        "shadow (wired src 0x19/0x24/0x25/0x0d/0x0e/0x1d + CTPR) "
				        "into the model each 60Hz tick\n");
		}
		/* Reset before registration so no fault can observe stale model state;
		 * BindCore below is deliberately delayed until every region is active. */
		const bool sr_timer_on = MachineFrontierGate("NS_CUDA_SR_TIMER");
		const bool hle_bridge =
		    MachineProfileIsNewWorld() && nw_adb_hle_bridge_enabled();
		ADBSetInputPolled(hle_bridge);
		ns_newworld_configure_core(sr_timer_on, hle_bridge);
		{
			const char *trace = getenv("NS_M18_VIA_SR_ORDER");
			VIAEnableSROrderTrace(&newworld_machine.via(),
			    trace && trace[0] && strcmp(trace, "0") != 0);
			if (newworld_machine.via().sr_order_enabled)
				fprintf(stderr, "[VIA-SR-ORDER] armed: rolling last 128 "
				        "IFR.SR latch/read events (observation only)\n");
		}

		NewWorldCoreMMIOConfig core_mmio = {};
		core_mmio.register_region = MMIOBusRegister;
		core_mmio.macio_read = mmio_stub_read;
		core_mmio.macio_write = mmio_stub_write;
		/* OpenPIC is little-endian on the Core99 bus. These frontend wrappers
		 * retain the measured byte-lane conversion and its diagnostic traces;
		 * NewWorldMachine owns only descriptor identity and board placement. */
		core_mmio.openpic_read = openpic_bus_read;
		core_mmio.openpic_write = openpic_bus_write;
		bool ok = newworld_machine.RegisterCoreMMIO(core_mmio);
		NewWorldDisplayConfig display = {};
		display.enabled = display_control_on;
		if (!newworld_machine.ConfigureDisplay(display)) {
			fprintf(stderr, "[MMIO] FATAL: NewWorld display configured more than once\n");
			QuitEmulator();
		}
		if (ok) {
			ok = newworld_machine.RegisterDisplayMMIO(MMIOBusRegister);
			if (ok && display_control_on)
				fprintf(stderr,
				        "[DISPLAY-IRQ] BAR1 registered: 0x%08x+0x%x, "
				        "slot 00:0e.0 INTA -> OpenPIC source 0x%02x\n",
				        NS_DISPLAY_BAR1_BASE, NS_DISPLAY_BAR1_SIZE,
				        OPENPIC_IRQ_DISPLAY);
		}
		if (ok) {
			NewWorldAtiConfig ati_cfg = {};
			ati_pm4_runtime_configure(&ati_cfg, display_device_on, ati_apertures_on,
			                           ati_agp_topology_on);
			if (!newworld_machine.ConfigureAti(ati_cfg)) {
				fprintf(stderr, "[MMIO] FATAL: NewWorld ATI configured more than once\n");
				QuitEmulator();
			}
			NewWorldAtiMMIOConfig ati_mmio = {};
			ati_mmio.register_region = MMIOBusRegister;
			ati_mmio.read = AtiRage128ProbeRead;
			ati_mmio.write = AtiRage128ProbeWrite;
			ok = newworld_machine.RegisterAtiMMIO(ati_mmio);
			ati_pm4_runtime_log_registered(ok, ati_apertures_on, ati_agp_topology_on);
		}
		// Contained inside the macio stub (0xF3020000+0x200 subset 0xF3000000+0x80000)
		// — most-specific wins, the scc/via idiom (mmio_bus.h). AtaRead/AtaWrite
		// already match the MMIODevice trampoline signature; no byte-lane wrapper (the
		// 16-bit Data FIFO is served LE by the model per its Rule-0 caveat). Register
		// BEFORE MMIOBusActivate, like every sibling device.
		{
			ata_on = MachineDevAtaEnabled();
			atapi_on = MachineDevAtapiEnabled();
			const char *dbdma_bind_env = getenv("NS_M18_ATA_DBDMA_BIND");
			ata_dbdma_bind_on = dbdma_bind_env && dbdma_bind_env[0] && dbdma_bind_env[0] != '0';
			ata_atapi_dma_on = ata_on && AtaAtapiDmaRequested();   // #2524
			ata_disk_dma_on = ata_on && AtaDiskDmaRequested();
		}
		/* Diagnostic-only override for the standalone model's temporary private
		 * aperture. It may target the shared ata-3 address only when dev_ata is off. */
		uint32_t standalone_atapi_base = ATAPI_CORE99_BASE;
		const char *base_override = getenv("NS_M18_ATAPI_BASE_OVERRIDE");
		if (base_override && base_override[0])
			standalone_atapi_base = (uint32_t)strtoul(base_override, NULL, 0);
		if (atapi_on) {
			const char *img = getenv(ATAPI_ENV_IMAGE);
			if (img && img[0]) {
				if (newworld_machine.OpenStandaloneAtapiBackend(img)) {
					const NewWorldBackendInfo info =
					    newworld_machine.StandaloneAtapiBackendInfo();
					fprintf(stderr, "[ATAPI] backend: %s (%llu blocks x %u bytes)\n", img,
					        (unsigned long long)info.unit_count,
					        info.unit_bytes);
				} else {
					fprintf(stderr, "[ATAPI] WARNING: cannot open image '%s' - "
					        "device present but backend empty (NOT READY)\n", img);
				}
			} else {
				fprintf(stderr, "[ATAPI] no NS_M18_ATAPI_IMAGE - device present, no medium "
				        "(NOT READY until backed)\n");
			}
		}
		bool shared_atapi_requested = false;
		bool shared_atapi_slave = false;
		bool shared_atapi_zip = false;
		if (ok && ata_on) {
			const char *img = getenv(ATA_ENV_IMAGE);      // "NS_M18_ATA_IMAGE"
			/* #2847 option (ii) D0: NS_II_BOOT_DISK_HLE hands the boot disk to the classic
			 * .Disk HLE (rom_patches.cpp, NsIiBootDiskInstall) instead of this ATA model.
			 * WHY here: exactly one owner may open a writable image (README-slots: never
			 * share a writable image), and every product launcher (`sheep boot --system`,
			 * the installed-target runner) already delivers the disk as NS_M18_ATA_IMAGE.
			 * Reassigning it keeps those launchers unchanged.  The ATA device itself stays
			 * registered, with no medium, so D0 still has the ATA model present; D1 removes
			 * it with NS_M18_DEV_ATA=0.  Default OFF: unset, this branch is never taken and
			 * the product opens the ATA backend exactly as before. */
			if (img && img[0] && NsIiBootDiskHleArmed()) {
				fprintf(stderr, "[II-DISK] NS_M18_ATA_IMAGE '%s' handed to the boot-time "
				        ".Disk HLE (NS_II_BOOT_DISK_HLE=1); ATA device present, no medium\n",
				        img);
				img = NULL;
			} else if (img && img[0]) {
				if (AtaImageOpenOrQuit(newworld_machine, ATA_DRIVE_MASTER, img)) {
					const NewWorldBackendInfo info =
					    newworld_machine.AtaBackendInfo();
					fprintf(stderr, "[ATA] backend: %s (%llu sectors, %s)\n", img,
					        (unsigned long long)info.unit_count,
					        info.read_only ? "read-only" : "read-write");
					/* #574: make the volume's pmPartStatus AUDITABLE.
					 *
					 * The emulator does not parse the Apple Partition Map on the live
					 * path at all -- src/machine/disk_partmap.cpp exists but is built
					 * only for the portable unit suite, not linked into SheepShaver --
					 * so before this reporter the WRITABLE bit had no host-side readout.
					 * The guest's own APM parse is the behavioral consumer: it derives
					 * DQE write-protect and vcbAtrb from these bytes.
					 *
					 * Consequence, measured 2026-08-02: testing write-protect as a
					 * cause of #574 gave an uncontrolled result, because the only
					 * "evidence" available was this image's FILENAME on the line above.
					 * That is not a control. Read the map here and say what it holds.
					 *
					 * Reporting only: deliberately does NOT act on the bit. #317
					 * depends on the current presentation (bit5 CLEAR is what makes the
					 * 9.2.1 System skip its anti-copy check), so changing behaviour
					 * needs its own measured decision. */
					{
						unsigned char blk[512];
						if (newworld_machine.ReadAtaBackendSector(1, blk) &&
						    blk[0] == 'P' && blk[1] == 'M') {
							const uint32_t npart =
							    ((uint32_t)blk[4] << 24) | ((uint32_t)blk[5] << 16) |
							    ((uint32_t)blk[6] << 8)  | (uint32_t)blk[7];
							for (uint32_t i = 0; i < npart && i < 16; i++) {
								if (!newworld_machine.ReadAtaBackendSector(1 + i, blk))
									break;
								if (blk[0] != 'P' || blk[1] != 'M')
									continue;
								char type[33];
								memcpy(type, blk + 0x30, 32); type[32] = '\0';
								if (strncmp(type, "Apple_HFS", 9) != 0)
									continue;
								const uint32_t st =
								    ((uint32_t)blk[0x58] << 24) | ((uint32_t)blk[0x59] << 16) |
								    ((uint32_t)blk[0x5a] << 8)  | (uint32_t)blk[0x5b];
								fprintf(stderr,
								        "[ATA] APM part %u '%s': pmPartStatus=0x%08x "
								        "[%s%s%s]\n",
								        (unsigned)(i + 1), type, (unsigned)st,
								        (st & 0x08u) ? "bootable " : "",
								        (st & 0x10u) ? "readable " : "",
								        (st & 0x20u) ? "WRITABLE" : "write-protected");
								break;
							}
						}
					}
				} else {
					fprintf(stderr, "[ATA] WARNING: cannot open image '%s' - "
					        "device present but backend empty (IDENTIFY/READ abort)\n", img);
				}
			} else {
				fprintf(stderr, "[ATA] no NS_M18_ATA_IMAGE - device present, no medium "
				        "(IDENTIFY/READ abort until backed)\n");
			}
			const char *atapi_img = getenv(ATA_ENV_ATAPI_IMAGE);
			const char *atapi_kind = getenv("NS_M18_ATAPI_KIND");
			shared_atapi_zip = atapi_kind && strcmp(atapi_kind, "zip") == 0;
			const char *atapi_device_env = getenv("NS_M18_ATAPI_DEVICE");
			if (shared_atapi_zip && (!atapi_device_env || atapi_device_env[0] != '1')) {
				fprintf(stderr, "[ATAPI] WARNING: NS_M18_ATAPI_KIND=zip requires "
				        "NS_M18_ATAPI_DEVICE=1 (real PowerBook6,4 topology); "
				        "Zip attachment disabled\n");
				shared_atapi_zip = false;
				atapi_img = NULL;
			}
			const bool atapi_drive_requested =
				(atapi_img && atapi_img[0]) || (atapi_device_env && atapi_device_env[0]);
			bool atapi_backend_open = false;
			if (atapi_img && atapi_img[0]) {
				/* #958 stays default-off and explicit. A Zip image is opened R/W
				 * because presenting writable media over a read-only host fd would
				 * falsely pass discovery and fail only when Finder first mutates it. */
				const bool opened = shared_atapi_zip
					? newworld_machine.OpenSharedAtapiZipBackend(atapi_img, true)
					: newworld_machine.OpenSharedAtapiBackend(atapi_img);
				if (opened) {
					atapi_backend_open = true;
					const NewWorldBackendInfo info =
					    newworld_machine.SharedAtapiBackendInfo();
					fprintf(stderr, "[ATAPI] backend: %s (%llu blocks x %u bytes, %s, %s)\n", atapi_img,
					        (unsigned long long)info.unit_count, info.unit_bytes,
					        info.read_only ? "read-only" : "read-write",
					        shared_atapi_zip ? "direct-access Zip diagnostic" : "CD-ROM");
				} else {
					fprintf(stderr, "[ATAPI] WARNING: cannot open image '%s' - device 0 remains ATA\n", atapi_img);
				}
			}
			if (atapi_drive_requested) {
				shared_atapi_requested = true;
				shared_atapi_slave = atapi_device_env && atapi_device_env[0] == '1';
				if (!atapi_backend_open)
					fprintf(stderr, "[ATAPI] empty removable drive at device %u\n",
					        shared_atapi_slave ? 1u : 0u);
			}
			const char *slave_img = getenv(ATA_ENV_SLAVE_IMAGE);
			if (slave_img && slave_img[0]) {
				if (AtaImageOpenOrQuit(newworld_machine, ATA_DRIVE_SLAVE, slave_img)) {
					const NewWorldBackendInfo info =
					    newworld_machine.AtaSlaveBackendInfo();
					fprintf(stderr, "[ATA] slave backend: %s (%llu sectors, %s)\n", slave_img,
					        (unsigned long long)info.unit_count,
					        info.read_only ? "read-only" : "read-write");
				} else {
					fprintf(stderr, "[ATA] WARNING: cannot open slave image '%s' - "
					        "device 1 remains absent\n", slave_img);
				}
			}
			const char *slave_removable_env = getenv(ATA_ENV_SLAVE_REMOVABLE);
			const bool slave_removable = slave_removable_env && slave_removable_env[0] == '1';
			ns_newworld_configure_storage(shared_atapi_requested,
			                              shared_atapi_slave,
			                              shared_atapi_zip,
			                              slave_removable,
			                              standalone_atapi_base);
		}
		/* ATA configuration above also covers the shared packet device. In the
		 * standalone-ATAPI-only topology there is no ATA registration block, but
		 * storage still needs the same reset/bind contract before MMIO exposure. */
		if (!ata_on)
			ns_newworld_configure_storage(false, false, false, false, standalone_atapi_base);
		// The real ata-3 node exposes its KeyLargo DBDMA channel as a second reg
		// tuple (mac-io+0x8800, length 0x100) regardless of which device answers the
		// taskfile — it's a property of the shared controller, not of dev_ata or
		// dev_atapi specifically. #367 recon (2026-07-28) found the guest's boot-time
		// bus-enumeration code touches this channel right after taskfile device-select
		// scanning, BEFORE issuing IDENTIFY/PACKET; with only dev_ata gating this
		// registration, an ATAPI-only boot (NS_M18_DEV_ATA=0) left it unmapped and the
		// enumeration stalled here. Gate on EITHER device being present.
		if (ok && ata_atapi_dma_on)
			fprintf(stderr, "[ATA-DBDMA] bound for packet DMA [NS_M18_ATAPI_DMA on] "
			        "(#2524; descriptor interrupt -> OpenPIC 0x%02x)\n", OPENPIC_IRQ_IDE1);
		if (ok && ata_disk_dma_on)
			fprintf(stderr, "[ATA-DBDMA] bound for fixed-disk DMA [NS_M18_ATA_DISK_DMA on] "
			        "(descriptor interrupt -> OpenPIC 0x%02x)\n", OPENPIC_IRQ_IDE1);
		if (ok && (ata_on || atapi_on) && ata_dbdma_bind_on)
			fprintf(stderr, "[ATA-DBDMA] bound to guest RAM + dev_ata Data port "
			        "[NS_M18_ATA_DBDMA_BIND] (#449 exploration, unmeasured "
			        "descriptor contract)\n");
		if (ok) {
			NewWorldStorageMMIOConfig storage_mmio = {};
			storage_mmio.register_region = MMIOBusRegister;
			storage_mmio.ata_read = ata_bus_read;
			storage_mmio.ata_write = ata_bus_write;
			storage_mmio.dbdma_read = ata_dbdma_bus_read;
			storage_mmio.dbdma_write = ata_dbdma_bus_write;
			storage_mmio.atapi_read = atapi_bus_read;
			storage_mmio.atapi_write = atapi_bus_write;
			ok = newworld_machine.RegisterStorageMMIO(storage_mmio);
		}
		if (ok && ata_on)
			fprintf(stderr, "[ATA] registered: taskfile 0x%08x+0x%x "
			        "[NS_M18_DEV_ATA]\n", ATA_CORE99_BASE, ATA_REGION_SPAN);
		if (ok && (ata_on || atapi_on))
			fprintf(stderr, "[ATA] DBDMA registered: 0x%08x+0x%x (descriptor "
			        "execution not yet modeled)\n",
			        DBDMA_ATA_CORE99_BASE, DBDMA_ATA_REGION_SPAN);
		if (ok && atapi_on)
			fprintf(stderr, "[ATAPI] registered: taskfile 0x%08x+0x%x [NS_M18_DEV_ATAPI]\n",
			        standalone_atapi_base, ATAPI_REGION_SPAN);
		// #281/#480: dev_usb_ohci registration. USB and its HID mouse are graduated
		// NewWorld defaults; explicit NS_M18_DEV_USB=0 / NS_M18_USB_HID_MOUSE=0 retain
		// independent recovery and differential arms. Contained inside the macio stub (0xF3030000+0x1000
		// subset 0xF3000000+0x80000, in the free gap between dev_ata and the OpenPIC) --
		// most-specific wins, the scc/via/ata idiom (mmio_bus.h). Reset BEFORE
		// registration so no fault can observe pre-reset state (the dev_openpic ordering
		// contract). The virtual clock drives the 1 kHz frame counter, so a driver that
		// waits for frames to advance sees real progress rather than a frozen register.
		usb_on = MachineFrontierGate("NS_M18_DEV_USB");
		usb_hid_mouse_on = MachineFrontierGate("NS_M18_USB_HID_MOUSE");
		const char *usb_storage_image = getenv("NS_M18_USB_MASS_STORAGE_IMAGE");
		usb_mass_storage_on = usb_on && MachineEnvFlag("NS_M18_USB_MASS_STORAGE") &&
		                      usb_storage_image && *usb_storage_image;
		const bool gamepad_opt_out =
		    getenv("NS_M18_USB_HID_GAMEPAD") != NULL &&
		    strcmp(getenv("NS_M18_USB_HID_GAMEPAD"), "0") == 0;
		usb_hid_gamepad_virtual_on =
		    usb_on && !usb_mass_storage_on &&
		    MachineEnvFlag("NS_M18_USB_HID_GAMEPAD");
		usb_hid_gamepad_on =
		    usb_on && !usb_mass_storage_on && !gamepad_opt_out &&
		    (PrefsFindBool("gamepad") || usb_hid_gamepad_virtual_on);
		if (usb_on && usb_hid_mouse_on) {
			// Prime the process latch before publishing OHCI. Transfer callbacks
			// run under the region lock and must never initialize it or log.
			const bool wide = usb_hid_mouse_wide(PrefsFindBool("usbmouse16bit"));
			fprintf(stderr, "[USB-HID] hid16=%d (NS_USB_HID_16BIT)\n", wide);
			usb_hid_apply_diagnostic_identity();
		}
		{
			const char *producer_trace = getenv("NS_M18_USB_PRODUCER_TRACE");
			NewWorldUSBConfig usb = {};
			usb.enabled = usb_on;
			usb.hid_mouse_enabled = usb_hid_mouse_on;
			usb.hid_gamepad_enabled = usb_hid_gamepad_on;
			usb.hid_gamepad_virtual_attach = usb_hid_gamepad_virtual_on;
			usb.mass_storage_enabled = usb_mass_storage_on;
			usb.mass_storage_writable =
				MachineEnvFlag("NS_M18_USB_MASS_STORAGE_WRITABLE");
			usb.producer_trace_enabled =
				producer_trace != NULL && producer_trace[0] != '0';
			const char *pointer_trace = getenv("NS_NATIVE_POINTER_TRACE");
			ns_native_pointer_trace_on = ns_native_pointer_trace_enabled(pointer_trace);
			usb.pointer_trace = ns_native_pointer_trace_on ? &ns_native_pointer_trace : NULL;
			if (ns_native_pointer_trace_on)
				fprintf(stderr, "[NATIVE-POINTER] armed target_cap=%u frame_window=%u record_cap=%u literal-1-only\n",
					NS_PTR_TARGETS, NS_PTR_WINDOW_FRAMES, NS_PTR_ROWS);
			usb.hid_low_speed = usb_hid_low_speed;
			usb.hid_attach_ticks = usb_hid_attach_ticks;
			usb.mass_storage_attach_ticks = 10;
			usb.now_ns = vclk_guest_now_ns;
			usb.memory = usb_ohci_memory;
			/* NS_USB_OHCI_QUIET (default ON; tracker #36, census #394; inspired by
			 * Ptolemy dadanobel/ptolemy pt_ohci_quiet, GPL-2.0, reimplemented to spec).
			 * 0/off/false/no restores continuous 1 kHz OHCI frame ticks and 10 Hz hotplug. */
			const char *ohci_quiet_env = getenv("NS_USB_OHCI_QUIET");
			const bool ohci_quiet_off = ohci_quiet_env && (!strcmp(ohci_quiet_env, "0") ||
			    !strcasecmp(ohci_quiet_env, "off") || !strcasecmp(ohci_quiet_env, "false") ||
			    !strcasecmp(ohci_quiet_env, "no"));
			if (ohci_quiet_env && *ohci_quiet_env && !ohci_quiet_off &&
			    strcmp(ohci_quiet_env, "1") != 0 && strcasecmp(ohci_quiet_env, "on") != 0 &&
			    strcasecmp(ohci_quiet_env, "true") != 0 && strcasecmp(ohci_quiet_env, "yes") != 0) {
				fprintf(stderr, "[USB] FATAL NS_USB_OHCI_QUIET=%s is not recognised "
				        "(want 1/on/true/yes or 0/off/false/no) -- refusing to guess\n",
				        ohci_quiet_env);
				fflush(stderr);
				exit(2);
			}
			const bool usb_quiet_det_inert = ns_virt_tick_armed() || ns_virt_events_armed() ||
			    ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) == NS_VIRT_TICK_ARMED;
			usb_ohci_quiet_on = usb_on && !ohci_quiet_off && !usb_quiet_det_inert;
			usb.quiet_enabled = usb_ohci_quiet_on;
			usb.quiet_captured = usb_quiet_is_captured;
			if (!newworld_machine.ConfigureUSB(usb)) {
				fprintf(stderr, "[MMIO] FATAL: NewWorld USB configured more than once\n");
				QuitEmulator();
			}
			if (usb_mass_storage_on &&
			    !newworld_machine.OpenUSBMassStorageBackend(usb_storage_image)) {
				fprintf(stderr, "[USB-MSD] FATAL: cannot open 512-byte-aligned %s backend: %s\n",
				        usb.mass_storage_writable ? "writable" : "read-only",
				        usb_storage_image);
				QuitEmulator();
			}
		}
		if (ok) {
			NewWorldUSBMMIOConfig usb_mmio = {};
			usb_mmio.register_region = MMIOBusRegister;
			usb_mmio.read = usb_ohci_bus_read;
			usb_mmio.write = usb_ohci_bus_write;
			ok = newworld_machine.RegisterUSBMMIO(usb_mmio);
		}
		if (ok && usb_on && ns_native_pointer_trace_on) {
			// Capture only after exact OHCI registration, before HostMouseBind/SDL.
			// OHCI is never unregistered; appended NVRAM regions may come and go
			// while these observers retain its stable lock through exit drain.
			if (!MMIOBusPinRegionLock(USB_OHCI_CORE99_BASE, USB_OHCI_REGION_SPAN,
			                         &ns_native_pointer_lock))
				fprintf(stderr, "[NATIVE-POINTER] UNMEASURED cold-lock-pin-unavailable\n");
		}
		if (ok && usb_on) {
			fprintf(stderr, "[USB] registered: OHCI region 0x%08x+0x%x, root hub with "
				        "%u ports, %s [NS_M18_DEV_USB%s]\n",
				        USB_OHCI_CORE99_BASE, USB_OHCI_REGION_SPAN, USB_OHCI_NDP,
				        usb_hid_mouse_on
				          ? "full-speed HID mouse hotplug queued on port 1"
				          : "nothing attached (input stays on ADB)",
				        usb_hid_mouse_on ? "+NS_M18_USB_HID_MOUSE" : "");
			if (usb_mass_storage_on)
				fprintf(stderr, "[USB-MSD] generic Bulk-Only removable disk queued on port 2; "
				        "backend=%s mode=%s [DEFAULT-OFF diagnostic]\n",
				        usb_storage_image,
				        MachineEnvFlag("NS_M18_USB_MASS_STORAGE_WRITABLE")
				          ? "writable" : "read-only");
			if (usb_hid_gamepad_on)
				fprintf(stderr, "[OHCI-GAMEPAD] port 2 HID gamepad enabled (%s)\n",
				        usb_hid_gamepad_virtual_on
				          ? "virtual attach forced by NS_M18_USB_HID_GAMEPAD=1"
				          : "awaiting physical SDL3 gamepad");
				/* #416 Route 3 gate: does the guest's USB stack actually DRIVE this
				 * controller? The device has counted reads/writes/resets/doorbells since
				 * #281 and nobody ever printed them, so the question was never answered.
				 * It decides whether a USB HID mouse is reachable at all -- attaching a
				 * device to a controller no driver operates would be invisible, and no
				 * amount of descriptor work would help.
				 *
				 * Read it as: HCFS=OPERATIONAL(2) plus a nonzero HCCA means a real driver
				 * took ownership and is walking lists, so Route 3 is live. Writes but
				 * never OPERATIONAL means something poked it and stopped. Zero writes
				 * means no USB driver on this boot and the ADB ceiling stands. */
			atexit(ns_usb_ohci_report);
		}
		// #328: dev_pci_config registration (NS_M18_PCI_SCAN, default OFF). Three
		// GENEROUS page-sized ports at pci@f2000000 + {0x800000, 0xC00000, 0xE00000}
		gmac_on = MachineProfileIsNewWorld() && MachineEnvFlag(GMAC_ENV_GATE);
		{
			static const uint8_t mac[6] = GMAC_DEFAULT_MAC_INIT;
			NewWorldGmacConfig gmac_cfg = {};
			gmac_cfg.enabled = gmac_on;
			memcpy(gmac_cfg.mac, mac, sizeof(mac));
			gmac_cfg.memory = gmac_memory;
			gmac_cfg.tx_fn = gmac_host_tx;
			gmac_cfg.pci_io_abort_enabled = true;
			gmac_cfg.pci_io_abort_read = pci_io_abort_read;
			gmac_cfg.pci_io_abort_write = pci_io_abort_write;
			if (!newworld_machine.ConfigureGmac(gmac_cfg)) {
				fprintf(stderr, "[MMIO] FATAL: NewWorld GMAC configured more than once\n");
				QuitEmulator();
			}
			if (gmac_on) {
				if (of_ci_ethernet_driver() == OF_ETHER_PCI)
					EtherAttachFrameConsumer(ether_trial_rx, NULL);
				else if (of_ci_ethernet_driver() == OF_ETHER_GMAC)
					EtherAttachFrameConsumer(gmac_host_rx, NULL);
			}
			if (ok) {
				NewWorldGmacMMIOConfig gmac_mmio = {};
				gmac_mmio.register_region = MMIOBusRegister;
				gmac_mmio.read = gmac_bus_read;
				gmac_mmio.write = gmac_bus_write;
				ok = newworld_machine.RegisterGmacMMIO(gmac_mmio);
				if (!ok && gmac_on) {
					fprintf(stderr, "[GMAC] FATAL: cannot register GMAC/PCI I/O window [%s]\n",
					        GMAC_ENV_GATE);
					QuitEmulator();
				}
			}
			if (ok && gmac_on) {
				fprintf(stderr, "[GMAC] registered: BAR0 0x%08x+0x%x PCI 00:0d.0 106b:0021 "
				        "INTA->OpenPIC 0x%02x%s mac=%02x:%02x:%02x:%02x:%02x:%02x "
				        "host-bridge=%s (backend in [GMAC-NET]) [%s]\n",
				        PCI_GMAC_BAR0_BASE, PCI_GMAC_BAR0_SIZE, OPENPIC_IRQ_GMAC,
				        nw_pic_on ? "" : " (PIC model off: INTA not delivered)",
				        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
				        of_ci_ethernet_driver() != OF_ETHER_GMAC ? "ot-trial" : "attached", GMAC_ENV_GATE);
				atexit(ns_gmac_report);
			}
		}
		{
			const char *pci_env = getenv("NS_M18_PCI_SCAN");
			pci_scan_on = display_device_on || usb_on || gmac_on ||
			              (pci_env && pci_env[0] && pci_env[0] != '0');
			const bool pci_main_display = display_device_on && !ati_agp_topology_on;
			NewWorldPciConfig pci_cfg = {};
			pci_cfg.scan_enabled = pci_scan_on;
			pci_cfg.main_display_enabled = pci_main_display;
			pci_cfg.main_display_ati_identity =
			    MachineAtiDisplayProbeEnabled() && pci_main_display;
			pci_cfg.display_ati_device_id =
			    MachineAtiR100IdentityEnabled()
			        ? PCI_ATI_R100_DISPLAY_DEVICE_ID
			        : (MachineAtiRage128PsIdentityEnabled()
			           ? PCI_ATI_RAGE128PF_DISPLAY_DEVICE_ID : PCI_ATI_DISPLAY_DEVICE_ID);
			pci_cfg.main_display_ati_apertures = ati_apertures_on && pci_main_display;
			pci_cfg.usb_enabled = usb_on;
			pci_cfg.gmac_enabled = gmac_on;
			pci_cfg.agp_topology_enabled = ati_agp_topology_on;
			pci_cfg.agp_display_ati_apertures = ati_apertures_on;
			if (!newworld_machine.ConfigurePci(pci_cfg)) {
				fprintf(stderr, "[MMIO] FATAL: NewWorld PCI configured more than once\n");
				QuitEmulator();
			}
			if (ok) {
				NewWorldPciMMIOConfig pci_mmio = {};
				pci_mmio.register_region = MMIOBusRegister;
				ok = newworld_machine.RegisterPciMMIO(pci_mmio);
			}
			if (ok && pci_scan_on) {
				fprintf(stderr, "[PCI-CONF] registered: iack=0x%08x+0x%x addr=0x%08x+0x%x "
				        "data=0x%08x+0x%x (%s) [%s]\n",
				        0xF2800000u, 0x1000u,
				        0xF2C00000u, 0x1000u,
				        0xF2E00000u, 0x1000u,
				        pci_main_display && usb_on
				          ? "display 00:0e.0 + usb-ohci 00:1a.0"
				          : (pci_main_display
				             ? "display 00:0e.0, BAR0=0x81000000"
				             : (usb_on ? "usb-ohci 00:1a.0, BAR0=0xf3030000"
				                       : "empty bus, all-ones no-device reads")),
				        pci_main_display ? "NS_M18_DISPLAY_DEVICE"
				                          : (usb_on ? USB_OHCI_ENV_GATE : "NS_M18_PCI_SCAN"));
				if (ati_agp_topology_on)
					fprintf(stderr, "[PCI-AGP] registered: addr=0x%08x+0x%x "
					        "data=0x%08x+0x%x UniNorth 00:0b.0 + ATI 00:10.0; "
					        "main USB remains 00:1a.0 [NS_M18_ATI_AGP_TOPOLOGY]\n",
					        0xF0800000u, 0x1000u, 0xF0C00000u, 0x1000u);
				atexit(ns_pci_cfg_report);
			}
		}
		awacs_on = MachineDevAwacsEnabled();
		{
			NewWorldAwacsConfig awacs_cfg = {};
			awacs_cfg.enabled = awacs_on;
			awacs_cfg.host_sink = AwacsHostSink{
				awacs_host_push_pcm, awacs_host_queued_ms, awacs_host_clear_stream, NULL
			};
			awacs_cfg.dbdma_memory = awacs_dbdma_memory;
			awacs_cfg.codec_irq = nw_awacs_codec_irq;
			awacs_cfg.tx_irq = nw_awacs_tx_dbdma_irq;
			awacs_cfg.rx_irq = nw_awacs_rx_dbdma_irq;
			if (!newworld_machine.ConfigureAwacs(awacs_cfg)) {
				fprintf(stderr, "[MMIO] FATAL: NewWorld AWACS configured more than once\n");
				QuitEmulator();
			}
		}
		if (ok) {
			NewWorldAwacsMMIOConfig awacs_mmio = {};
			awacs_mmio.register_region = MMIOBusRegister;
			awacs_mmio.codec_read = awacs_bus_read;
			awacs_mmio.codec_write = awacs_bus_write;
			awacs_mmio.tx_dbdma_read = awacs_tx_dbdma_bus_read;
			awacs_mmio.tx_dbdma_write = awacs_tx_dbdma_bus_write;
			awacs_mmio.rx_dbdma_read = awacs_rx_dbdma_bus_read;
			awacs_mmio.rx_dbdma_write = awacs_rx_dbdma_bus_write;
			ok = newworld_machine.RegisterAwacsMMIO(awacs_mmio);
			if (ok && awacs_on)
				fprintf(stderr, "[AWACS] registered: codec 0x%08x+0x%x, tx_dbdma 0x%08x+0x%x, "
				        "rx_dbdma 0x%08x+0x%x [NS_M18_DEV_AWACS]\n",
				        AWACS_CORE99_BASE, AWACS_REGION_SPAN,
				        DBDMA_AWACS_TX_CORE99_BASE, DBDMA_REGION_SPAN,
				        DBDMA_AWACS_RX_CORE99_BASE, DBDMA_REGION_SPAN);
		}
		if (ok && ns_nvram::native_wire_enabled()) {
			ok = ns_nvram::bank_checkpoint_reserve_mmio();
			if (!ok)
				fprintf(stderr, "[NVRAM-NATIVE-WIRE] FATAL: failed to reserve NVRAM MMIO slot\n");
		}
		if (!ok) { fprintf(stderr, "[MMIO] FATAL: region registration failed\n"); QuitEmulator(); }
		// M11: register framebuffer aperture in the non-hull aperture registry before
		// MMIOBusActivate(). The MMIO_TRAPPED loud-stub approach is NOT used for
		// 0x81000000 — registering a MMIO_TRAPPED region there expands the hull to
		// [0x81000000, 0xF3080000), covering 1.8 GB of address space with no handlers,
		// causing fatal dispatches to unregistered addresses. Instead, [FB-DIRTY] is
		// emitted at atexit by scanning the aperture host memory for non-zero pixels.
		if (ns_m11_fb) {
			static const MMIODevice fb_aperture_dev = { "fb-aperture", 0,
				[](void *, uint32_t, unsigned) -> uint64_t { return 0; },
				[](void *, uint32_t, unsigned, uint64_t) {},
				nullptr };
			if (!MMIOBusRegister(fb_aperture_base, fb_aperture_size,
			                     MMIO_APERTURE, &fb_aperture_dev))
				fprintf(stderr, "[M11-FB] warning: aperture registry full\n");
			else {
				fprintf(stderr, "[M11-FB] aperture registered: 0x%08x+0x%x (non-hull)\n",
				        fb_aperture_base, fb_aperture_size);
				/* #1620 T8: attest which aperture bytes are plain host memory, so
				 * the canonical DR=1 data transaction (NS_M18_DATA_TXN_HOST_APERTURE)
				 * can back a load/store there. Only the NewSheep display mapping
				 * qualifies: it is one anonymous vm_mac_acquire_fixed() of the whole
				 * BAR. Loud mode leaves the BAR unmapped, and the ATI arm maps a
				 * shared object over only the populated part of a larger BAR, so
				 * neither is attested (the gate then keeps rejecting them). The
				 * attestation is inert metadata: nothing reads it with the gate off. */
				if (fb_aperture_mapped && !ati_apertures_on) {
					const bool attested = MMIOApertureSetHostBacking(
					    fb_aperture_base, fb_aperture_size,
					    Mac2HostAddr(fb_aperture_base));
					fprintf(stderr, "[M11-FB] aperture host backing attested=%d "
					        "0x%08x+0x%x\n", attested ? 1 : 0,
					        fb_aperture_base, fb_aperture_size);
				}
			}
		}
		MMIOBusActivate();
		const char *cuda_transport_mode = sr_timer_on
		    ? "scheduled SR completion"
		    : (hle_bridge
		       ? "passive HLE RX scheduling; lazy solicited fallback"
		       : "lazy IFR fallback");
		NewWorldRuntimeConfig runtime = {};
		if (!newworld_machine.ConfigureRuntime(runtime)) {
			fprintf(stderr, "[MMIO] FATAL: NewWorld runtime configured more than once\n");
			QuitEmulator();
		}
		/* Scheduler and device->PIC callbacks may enter MMIO region locks, so the
		 * shared cold/Restart binding phase cannot precede MMIOBusActivate. */
		newworld_machine.BindRuntime();
		if (sr_timer_on || hle_bridge) {
			fprintf(stderr, "[CUDA] SR-int TIMER delivery BOUND "
			        "(%s; %uns delay, reschedule-until-IER.SR)\n",
			        sr_timer_on ? "resolved policy" :
			        "NewWorld HLE input bridge, passive",
			        CUDA_SR_DELAY_NS);
		}
		if (nw_pic_on) {
			OpenPICRegisterDiagInstance(&newworld_machine.openpic());   // heartbeat + crash-path stats
			SheepExcExtConfigure();                  // exc= tuple gains the 7th field
			fprintf(stderr, "[PIC] openpic wired: region 0xF3040000+0x40000, "
			        "inputs scc-a=0x25 scc-b=0x24 via=0x19, byte-lane=LE-value-swap "
			        "[STATIC-oracle], CTPR reset 15 (silent until guest init)\n");
			// [DIAG-FORCED] (rev 2 tension 1, sanctioned): NS_NW_PIC_FORCE=1
			// host-forces the unmask path the guest has not yet programmed —
			// CTPR=0 + IVPR unmask/level/prio for the three wired sources.
			// DIAGNOSTIC ONLY, NEVER ACCEPTANCE: it distinguishes wiring-broken
			// from guest-hasn't-initialized, which CTPR logging alone cannot.
			// Runs single-threaded at bring-up (before emulation), so direct
			// model calls (natural values, no byte-lane wrapper) are safe.
			const char *force_env = getenv("NS_NW_PIC_FORCE");
			nw_pic_force = force_env && force_env[0] && force_env[0] != '0';
			if (nw_pic_force) {
				static const unsigned forced[3] = { OPENPIC_IRQ_ESCC_A,
					OPENPIC_IRQ_ESCC_B, OPENPIC_IRQ_VIA_CUDA };
				for (int i = 0; i < 3; i++) {
					// unmasked, LEVEL sense (the devices hold level
					// conditions), priority 8, vector = input number
					// Direct MODEL calls (natural values — deliberately NOT the
					// byte-lane wrapper; this is the host, not the BE guest).
					uint32_t ivpr = OPENPIC_IVPR_SENSE |
					                (8u << OPENPIC_IVPR_PRIO_SHIFT) | forced[i];
					OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x10000 +
					             (forced[i] << 5), 4, ivpr);
					OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x10000 +
					             (forced[i] << 5) + 0x10, 4, 1u);
				}
				OpenPICWrite(&newworld_machine.openpic(), OPENPIC_CORE99_BASE + 0x20080, 4, 0);  // CTPR=0
				// SCC enables (WR1 Rx-int / WR9 MIE) are NOT forced here: the
				// guest's own SCC init (WR9=0xC0 force-hw-reset, the STM table)
				// would clear them mid-boot. They are re-applied at INJECTION
				// time instead (the NS_SCC_RX_INJECT one-shot below, under the
				// SCC region lock) so the injected byte traverses the full
				// chain mechanically.
				fprintf(stderr, "[PIC] [DIAG-FORCED] host-forced unmask: CTPR=0, "
				        "IVPR(0x25/0x24/0x19) unmasked level prio=8; SCC int-enables "
				        "re-applied at inject time - DIAGNOSTIC, NOT ACCEPTANCE "
				        "(rev 2 tension 1)\n");
			}
		}
		if (display_control_on) {
			fprintf(stderr,
			        "[DISPLAY-IRQ] scheduler armed: 16625000ns periodic, "
			        "fire-while-yielded; device remains disabled/masked "
			        "until the guest opens it\n");
		}
		if (!ss_snapshot_is_restoring() && newworld_machine.ati_enabled() &&
		    ati_pm4_runtime_vblank_timer_enabled()) {
			atexit(ati_vblank_report);
			fprintf(stderr,
			        "[ATI-IRQ] scheduler armed: 16625000ns periodic, "
			        "fire-while-yielded; GEN_INT_STATUS bit 0 latches each "
			        "VBLANK; source 0x%02x output=%s\n",
			        MachineAtiAgpTopologyEnabled()
			          ? OPENPIC_IRQ_AGP_DISPLAY : OPENPIC_IRQ_DISPLAY,
			        newworld_machine.ati_rage128_probe().vblank_irq_registers ? "on" : "off");
		}
		if (usb_on && usb_hid_mouse_on) {
			fprintf(stderr,
			        "[USB-HID] post-USBAddBus hotplug armed: port 1, %s, "
			        "%.1fs after OPERATIONAL+RHSC-enabled\n",
			        usb_hid_low_speed ? "low-speed" : "full-speed",
			        usb_hid_attach_ticks / 10.0);
		}
		if (usb_on) {
			const bool det_inert = ns_virt_tick_armed() || ns_virt_events_armed() ||
			    ns_virt_tb_parse_mode(getenv("NS_VIRT_TB")) == NS_VIRT_TICK_ARMED;
			fprintf(stderr, "[USB] OHCI 1kHz frame source armed (quiet-batching=%s [NS_USB_OHCI_QUIET])\n",
			        usb_ohci_quiet_on ? "on: 10ms captured / 16ms uncaptured"
			                          : (det_inert ? "inert: determinism armed" : "off: fixed 1kHz"));
		}
		NewWorldProducerConfig producers = {};
		producers.scheduler = g_event_sched;
		producers.now_ns = vclk_guest_now_ns;
		producers.locked_call = MMIOBusWithRegion;
		producers.before_usb_frame = usb_frame_prepare;
		producers.after_usb_frame = usb_frame_complete;
		if (!newworld_machine.ConfigureProducers(producers) ||
		    (!ss_snapshot_is_restoring() && !newworld_machine.StartRuntime())) {
			fprintf(stderr, "[MMIO] FATAL: NewWorld producers failed to start\n");
			QuitEmulator();
		}
		/* #1938 NS_VIA_TIMER_POSTEXPIRY (DEFAULT ON since the 2026-09-26 defaults flip;
		 * '0'/'off'/'false'/'no', any case, opts out): one-shot T1/T2 keep counting down
		 * through 0xFFFF after time-out instead of reading 0 (contract and limits at
		 * VIASetPostExpiryCount in dev_via6522.h).  Set here, during MMIO bring-up and
		 * before the CPU runs any guest code, so no read ever sees the other model.  Why:
		 * real 6522 fidelity (MAME 6522via.cpp).  NOT the #1938 SIGSTOP wedge fix: that
		 * was a time-jump resonance fixed by the guest-clock clamp (#2048), and the stuck
		 * 0 is how the 0x20fea0 calibration loop escapes, not where it hangs.  What the
		 * flip does NOT establish: #2066 (does BusClockRateHz or any boot outcome change)
		 * is unmeasured; if a timing oddity appears, the opt-out is the first A/B. */
		{
			const char *pe = getenv("NS_VIA_TIMER_POSTEXPIRY");
			const bool pe_off = pe && (!strcmp(pe, "0") || !strcasecmp(pe, "off") ||
			                           !strcasecmp(pe, "false") || !strcasecmp(pe, "no"));
			if (!pe_off) {
				VIASetPostExpiryCount(true);
				fprintf(stderr, "[VIA-POSTEXPIRY] ARMED (%s): one-shot T1 (ACR6=0) and timed T2 "
				        "(ACR5=0) read back 0xFFFF, 0xFFFE, ... after time-out (6522 wrap) "
				        "instead of 0; IFR still latches once, no re-fire; free-run T1 and "
				        "pulse-count T2 unchanged.  Fidelity only; not the #1938 wedge fix.\n",
				        (pe && pe[0]) ? "env" : "default");
			} else {
				fprintf(stderr, "[VIA-POSTEXPIRY] OFF (opt-out NS_VIA_TIMER_POSTEXPIRY=%s): "
				        "expired one-shot T1/T2 read 0\n", pe);
			}
		}
		// M6a Wave 2 #4: alarm-killed boots skip atexit, so the heartbeat carries
		// the top-2 read registers too (hb_append_mmio_suffix -> VIAFormatTopReads).
		VIARegisterDiagInstance(&newworld_machine.via());
		CudaRegisterDiagInstance(&newworld_machine.cuda());   // crash-path stats (sheepshaver_glue)
		fprintf(stderr,
		        "[CUDA] model bound to via6522 SR/ORB seam "
		        "(transport=%s; ADB stub kbd@2 mouse@3)\n",
		        cuda_transport_mode);
		atexit(mmio_dump_stats_atexit);
		/* This LIFO hook snapshots guest structures while mappings are live, then
		 * leaves VIA/Cuda/PIC ownership to the existing device dump below it. */
		if (ns_irq_flight_enabled()) {
			atexit(ns_irq_flight_dump_atexit);
			fprintf(stderr,
			        "[IRQ-FLIGHT] armed dynamic record=[[[0x2b6]+0x210]+0x28] "
			        "poll=60Hz ring=64; pair with NS_JIT_TRACE_RING=1 "
			        "NS_JIT_WATCH_ADDR=<announced-record> NS_JIT_WATCH_REGS=1\n");
		}
		/* Register after the stats hook: atexit is LIFO, so producer cancellation
		 * and display quiesce run first and the dump observes stable counters. */
		atexit(newworld_runtime_stop);
		fprintf(stderr, "[MMIO] bus active: macio 0xF3000000+0x80000 (%s), scc 0xF3012000, via 0xF3016000%s\n",
		        mmio_strict ? "strict fence: abort on unmodeled" : "absent-device stub",
		        nw_pic_on ? ", pic 0xF3040000" : "");

		// NS_SCC_RX_INJECT=DELAY_S:HEXBYTES — debug/demo Rx injection into SCC ch A.
		// Format: unsigned decimal seconds, colon, then hex byte pairs (no separator).
		// Example: NS_SCC_RX_INJECT=10:0D  (inject CR after 10 s)
		// Example: NS_SCC_RX_INJECT=5:77 20  (inject 'w' ' ' after 5 s — spaces ignored)
		// Bytes are injected under the SCC region lock (same contract as SCCRead/SCCWrite).
		// Runs only inside MachineUsesMMIOBus() — paravirtual builds never reach this block.
		{
			const char *inject_env = getenv("NS_SCC_RX_INJECT");
			if (inject_env && inject_env[0]) {
				// Parse DELAY_S:HEXBYTES
				char *colon = const_cast<char *>(strchr(inject_env, ':'));
				if (colon && colon != inject_env) {
					unsigned delay_s = (unsigned)strtoul(inject_env, NULL, 10);
					// Parse hex bytes (skip whitespace/colons after the first colon)
					std::vector<uint8_t> inject_bytes;
					const char *p = colon + 1;
					while (*p) {
						while (*p == ' ' || *p == '\t') p++; // skip whitespace
						if (!*p) break;
						// expect two hex digits
						char hi = *p++, lo = 0;
						while (*p == ' ' || *p == '\t') p++;
						if (*p) lo = *p++;
						else lo = '0';
						auto hexval = [](char c) -> int {
							if (c >= '0' && c <= '9') return c - '0';
							if (c >= 'a' && c <= 'f') return c - 'a' + 10;
							if (c >= 'A' && c <= 'F') return c - 'A' + 10;
							return 0;
						};
						inject_bytes.push_back((uint8_t)((hexval(hi) << 4) | hexval(lo)));
					}
					if (!inject_bytes.empty()) {
						// Capture bytes by value into the lambda; g_event_sched is stable.
						struct InjCtx { SCC8530 *scc; uint8_t byte; };
						static auto inject_one = [](void *opaque) {
							InjCtx *ctx = (InjCtx *)opaque;
							SCCInjectRx(ctx->scc, SCC_CH_A, ctx->byte);
						};
						// [DIAG-FORCED] (W2-3, rev 2 tension 1): re-apply the SCC
						// interrupt enables right before injecting — the guest's own
						// SCC init (WR9 force-hw-reset) cleared any bring-up forcing.
						// Runs under the SCC region lock like the injection itself.
						static auto force_enables = [](void *opaque) {
							SCC8530 *s = (SCC8530 *)opaque;
							SCCWrite(s, 0xF3012002, 1, 1);     // ch A WR0: point WR1
							SCCWrite(s, 0xF3012002, 1, 0x10);  // WR1: Rx-int-on-all
							SCCWrite(s, 0xF3012002, 1, 9);     // WR0: point WR9
							SCCWrite(s, 0xF3012002, 1, 0x08);  // WR9: MIE
						};
						size_t n = inject_bytes.size();
						uint64_t delay_ns = (uint64_t)delay_s * 1000000000ull;
						// Shared mutable state captured by the lambda must outlive the timer.
						// Allocate on heap; the lambda owns it (one-shot, no cancel needed).
						std::vector<uint8_t> *bytes_heap = new std::vector<uint8_t>(inject_bytes);
						SCC8530 *scc_ptr = &newworld_machine.scc();
						g_event_sched->schedule_in(delay_ns, [scc_ptr, bytes_heap]() {
							InjCtx ctx;
							ctx.scc = scc_ptr;
							if (nw_pic_force) {
								MMIOBusWithRegion(0xF3012002, force_enables, scc_ptr);
								fprintf(stderr, "[PIC] [DIAG-FORCED] SCC WR1=0x10 WR9=MIE "
								        "re-applied at inject time\n");
							}
							for (uint8_t b : *bytes_heap) {
								ctx.byte = b;
								MMIOBusWithRegion(0xF3012002, inject_one, &ctx);
							}
							fprintf(stderr, "[SCC-INJECT] %zu byte(s) injected into ch A Rx\n",
							        bytes_heap->size());
							delete bytes_heap;
						});
						fprintf(stderr, "[SCC-INJECT] armed: %zu byte(s) at T+%us\n", n, delay_s);
					} else {
						fprintf(stderr, "[SCC-INJECT] warning: no bytes parsed from NS_SCC_RX_INJECT='%s'\n",
						        inject_env);
					}
				} else {
					fprintf(stderr, "[SCC-INJECT] warning: NS_SCC_RX_INJECT format must be DELAY_S:HEXBYTES (got '%s')\n",
					        inject_env);
				}
			}
		}

		// M11 framebuffer aperture already registered before MMIOBusActivate().

		// #3161: PIC/ATA/ATAPI/VIA diagnostics read exact access-time guest PC via
		// ns_device_access_guest_pc() (mmio_access_pc.h) without arming any dispatch
		// observer bit, keeping the JIT inline jump cache LIVE. Prime all env-gated
		// 16-bit PC consumers before the CPU starts so the very first 16-bit direct
		// MMIO access pushes access PC when any trace/ring is armed.
		(void)pic_trace_on();
		(void)ata_trace_limit();
		(void)ata_cmd_ring_enabled();
		(void)ata_access_ring_enabled();
		(void)atapi_trace_limit();

		// NS_JIT_VERIFY replays blocks; device reads are side-effecting (clear-on-read,
		// FIFO-pop) and must never be double-executed (MACHINE-LAYER-PLAN §2b). Hard incompat.
		const char *verify = getenv("NS_JIT_VERIFY");
		if (verify && verify[0] && verify[0] != '0') {
			fprintf(stderr, "[MMIO] FATAL: NS_JIT_VERIFY is incompatible with the MMIO bus "
			        "(side-effecting device reads must not be replayed)\n");
			QuitEmulator();
		}
	}
}

void ns_newworld_post_bus_setup(void)
{

	/* Select the host mouse transport once, before InitAll/VideoInit can start an
	 * SDL, VNC, X11, or evdev input producer. "auto" follows available hardware:
	 * legacy/explicitly-disabled configurations remain exactly ADB, while a complete NewWorld
	 * OHCI+HID machine uses USB without a second user preference. */
	{
		const char *requested = PrefsFindString("mousebus");
		if (requested == NULL || requested[0] == 0)
			requested = "auto";
		const bool usb_available = MachineProfileIsNewWorld() &&
		                           usb_on && usb_hid_mouse_on;
		usb_mouse_auto = strcmp(requested, "auto") == 0;
		if (strcmp(requested, "usb") == 0)
			usb_mouse_selected = usb_available;
		else if (strcmp(requested, "adb") == 0)
			usb_mouse_selected = false;
		else if (strcmp(requested, "auto") == 0)
			usb_mouse_selected = usb_available;
		else {
			fprintf(stderr, "[input] WARNING: unknown mousebus '%s'; using adb\n",
			        requested);
			usb_mouse_selected = false;
		}
		if (strcmp(requested, "usb") == 0 && !usb_available)
			fprintf(stderr, "[input] WARNING: mousebus=usb requested without a "
			        "NewWorld OHCI HID mouse; using adb\n");
		usb_mouse_initial_selection = usb_mouse_selected;
		if (usb_mouse_selected)
			HostMouseBind(usb_host_mouse_motion, usb_host_mouse_button,
			              usb_host_mouse_mode, &usb_host_mouse_route);
		ns_rpc_register_usb_gesture_obs_hook(ns_usb_gesture_obs_cb);
		if (usb_hid_gamepad_on)
			HostGamepadBind(usb_host_gamepad_connect, usb_host_gamepad_state, NULL);
		fprintf(stderr, "[input] mouse transport: %s (mousebus=%s%s)\n",
		        usb_mouse_selected ? "usb" : "adb", requested,
		        (strcmp(requested, "auto") == 0)
		          ? (usb_available ? ", USB hardware available" : ", USB unavailable")
		          : "");
	}

	// M7 Task A (interrupt-injection plan, Task 0 Q-I4): NS_NW_HOST_IRQ gate
	// — NEWWORLD DEFAULT since the M7 Task C cluster flip (with NS_NW_EE_RISER
	// + NS_NW_DEC_PUBLISHED; battery green pre/post-flip); opt-out with
	// NS_NW_HOST_IRQ=0 (explicit-"0"-only, the NS_NW_SC_SURFACE polarity).
	// When on: host interrupt posts (SetInterruptFlag — the
	// InterruptFlags!=0 level, Q-I4(a)) are forwarded through the dedicated
	// deliver-once-per-assert-edge latch in sheepshaver_glue (NOT the PIC's
	// level-held seam — A5: the sources OR-compose at the poll site) +
	// TriggerInterrupt kick on each 0->1 edge (F5: store-release then kick).
	// Newworld-profile-gated explicitly: MachineUsesMMIOBus() also admits the
	// named third config (NS_MMIO_BUS=1 on paravirtual), which must NOT arm it.
	if (MachineProfileIsNewWorld()) {
		nw_host_irq_on = MachineFrontierGate("NS_NW_HOST_IRQ");
		if (nw_host_irq_on) {
			SheepExcHostIrqConfigure();   // + the EXT seam: exc= tuple's 7th field
			fprintf(stderr, "[EXC] host-irq source armed (NS_NW_HOST_IRQ): "
			        "InterruptFlags!=0 -> once-per-assert-edge EXT latch "
			        "(deliver-once-per-edge; PIC level-held semantics untouched)\n");
		}
		/* M7 Task B-2 (interrupt-injection plan, "Coordinator sign-off: the
		 * level-source staging", shape (i)): the host source joins the PIC
		 * rail.  Init-time PIC source configuration for the reserved host
		 * input — the exact registers Mac OS's native MPIC init writes for
		 * each source it uses (config, not event state; the per-interrupt
		 * EVENT path stays fully guest-traversed: assert -> EXT delivery ->
		 * NK fallback IACK lwbrx [STATIC rom901.bin 0x50326068] -> vector ->
		 * lbz [0x3f00+vector] level [0x503260a4] -> post 0x3254e0).
		 *
		 * Staged words, each justified as "what the real init writes":
		 *   IVPR[0x3F] = prio8 | vector 0x3F, UNMASKED, EDGE sense — the real
		 *     init unmasks + assigns vector/priority per source (QEMU
		 *     write_IRQreg_ivpr semantics, openpic.c:503 @ de5d8bfd…).  EDGE
		 *     (SENSE=0) deliberately, vs the [DIAG-FORCED] level choice for
		 *     devices that hold level conditions: the host latch is
		 *     deliver-once-per-assert-edge (Task A) and the oracle consumes
		 *     edge sources at IACK (openpic_iack :1056 -> dev_openpic.cpp
		 *     do_iack) — retirement is guest-side IACK, zero host writes per
		 *     event.  Vector 0x3F = identity with the input (the bring-up
		 *     convention; < 0x40 keeps the fallback's in-range IACK leg).
		 *   IDR[0x3F] = 1 — route to CPU0 (the only CPU; write_IRQreg_idr
		 *     :445, masked to bit 0).
		 *   CTPR = 0 — lowered from reset-15 (openpic_reset :1254 resets to
		 *     15 = nothing deliverable; the real init lowers it when it
		 *     enables interrupts; same value the [DIAG-FORCED] knob uses).
		 * Direct MODEL calls, natural values (the [DIAG-FORCED] precedent:
		 * single-threaded bring-up, the byte-lane swap is for the BE guest).
		 * The guest-memory half of the staging ([IRP+0xf18] PIC base +
		 * [0x3f00+vector] level byte) lives in the NW trampoline block
		 * (sheepshaver_glue.cpp), gated on the same env pair. */
		if (nw_host_irq_on && nw_pic_on) {
			// S62: vector in IVPR low byte must be ≤7; NK EXT fallback stores it
			// as 68k interrupt identity at KDP+0x912, then shifts into PC[31:24].
			// OPENPIC_IRQ_HOST (0x3f) = input line; OPENPIC_HOST_VECTOR (1) = IACK.
			nw_host_irq_pic_configure();
			fprintf(stderr, "[PIC-HOST] host source joined the PIC rail "
			        "(NS_NW_HOST_IRQ+NS_NW_PIC, sign-off shape (i)): input 0x%02x "
			        "IVPR=edge prio=8 vec=0x%02x(level-1) IDR=cpu0 CTPR=0; "
			        "level from lowmem [0x%04x]; every event guest-traversed via IACK\n",
			        (unsigned)OPENPIC_IRQ_HOST, (unsigned)OPENPIC_HOST_VECTOR,
			        0x3f00 + (unsigned)OPENPIC_HOST_VECTOR);
		}
	}
}
